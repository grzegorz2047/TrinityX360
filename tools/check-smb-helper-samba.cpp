// SPDX-License-Identifier: MIT
// Host check for TrinityX360 fixes 250-251 (issue #89), run by tools/check-smb-helper-samba.sh on
// Linux: the real smb-helper (built with build-smb-helper.sh --linux against the pinned libsmb2)
// against a real Samba server, read through the eboot's real NetFs and HelperLink.
//   check-smb-helper-samba <helper-binary> <server:port> <share> <user> <password> <share-root-dir>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/net_fs_link.hpp")
#include "xbox360ps5/net_fs_link.hpp"
#else
#error "fix 250 is not in this tree (include/xbox360ps5/net_fs_link.hpp missing)"
#endif

extern char** environ;
using namespace xbox360ps5;

static int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

static std::vector<uint8_t> Slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static pid_t StartHelper(const std::string& binary) {
  pid_t pid = 0;
  char* argv[] = {const_cast<char*>(binary.c_str()), nullptr};
  if (posix_spawn(&pid, binary.c_str(), nullptr, nullptr, argv, environ) != 0) return 0;
  // Wait for its port.
  for (int i = 0; i < 100; ++i) {
    const int fd = net_fs::link_detail::ConnectLoopback(TXSM_PORT, 100);
    if (fd >= 0) {
      ::close(fd);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return pid;
}

static void StopHelper(pid_t pid, int signal_number) {
  if (pid <= 0) return;
  ::kill(pid, signal_number);
  int status = 0;
  ::waitpid(pid, &status, 0);
}

int main(int argc, char** argv) {
  if (argc != 7) {
    std::printf("usage: %s <helper> <server:port> <share> <user> <password> <share-root>\n", argv[0]);
    return 2;
  }
  const std::string helper = argv[1], server = argv[2], share_name = argv[3], user = argv[4], password = argv[5],
                    root = argv[6];
  std::setvbuf(stdout, nullptr, _IOLBF, 0);  // every line reaches the CI log at once
  // Never hang the CI job: a stuck link or helper ends the check with a reason after 5 minutes.
  std::signal(SIGALRM, [](int) {
    static const char text[] = "FAIL check-smb-helper-samba: still running after 300 s (stuck)\n";
    (void)!::write(1, text, sizeof(text) - 1);
    ::_exit(1);
  });
  ::alarm(300);
  std::printf("check-smb-helper-samba (fixes 250-251)\n");

  std::vector<std::string> log;
  std::mutex log_mutex;
  auto sink = [&](const std::string& line) {
    std::lock_guard<std::mutex> lock(log_mutex);
    log.push_back(line);
    std::printf("  log: %s\n", line.c_str());
  };

  ::setenv("TXSM_STALL_SECONDS", "3", 1);  // fix 254b: the helper's stall time, short for this check
  ::setenv("TXSM_CONNECT_SECONDS", "2", 1);  // fix 254f: the helper's connect time, short for this check
  pid_t pid = StartHelper(helper);
  CHECK(pid > 0);

  net_fs::HelperOptions options;
  options.start_helper = false;  // this check starts and kills it itself
  options.client_build = "check-smb-helper-samba";
  options.log = sink;
  options.call_timeout = std::chrono::milliseconds(8000);
  options.mount_timeout = std::chrono::milliseconds(15000);
  auto link = std::make_shared<net_fs::HelperLink>(options);
  net_fs::Config config;
  config.read_timeout = std::chrono::milliseconds(20000);
  net_fs::NetFs fs(link, config);
  fs.SetLog(sink);

  net_share::Share good;
  good.name = "nas";
  good.server = server;
  good.share = share_name;
  good.user = user;
  good.password = password;
  net_share::Share wrong = good;
  wrong.name = "wrongpass";
  wrong.password = password + "-not";
  net_share::Share missing = good;
  missing.name = "noshare";
  missing.share = "no-such-share";
  net_share::Share nobody = good;
  nobody.name = "nobody";
  nobody.server = "127.0.0.1:1";  // nothing listens there
  net_share::Share silent = good;
  silent.name = "silent";
  silent.server = "192.0.2.1";  // TEST-NET-1: nothing answers, a connect just waits (fix 254f)
  CHECK(net_share::Validate(good).empty());
  fs.SetShares({good, wrong, missing, nobody, silent});
  net_share::Secrets::Get().Set({good, wrong});

  std::string message;
  CHECK(fs.Connect("nas", &message) == TXSM_OK);
  {
    // Fix 254g: the helper's build string carries the version label it was built with
    // (check-smb-helper-samba.sh builds it with SMB_HELPER_VERSION=9.9.9-check-254g).
    std::lock_guard<std::mutex> lock(log_mutex);
    bool labelled = false;
    for (const std::string& line : log)
      labelled = labelled || (line.find("Network share: helper connected (smb-helper libsmb2-") == 0 &&
                              line.find("(TrinityX360 v9.9.9-check-254g, fix 251)") != std::string::npos);
    std::printf("  helper build string with the version label: %s\n", labelled ? "yes" : "no");
    CHECK(labelled);
  }
  const int32_t wrong_status = fs.Connect("wrongpass", &message);
  std::printf("  wrong password: %s (%s)\n", txsm_status_text(wrong_status), message.c_str());
  CHECK(wrong_status == TXSM_EAUTH);
  const int32_t missing_status = fs.Connect("noshare", &message);
  std::printf("  no such share: %s (%s)\n", txsm_status_text(missing_status), message.c_str());
  CHECK(missing_status == TXSM_ESHARE || missing_status == TXSM_ENOENT);
  const int32_t nobody_status = fs.Connect("nobody", &message);
  std::printf("  no server: %s (%s)\n", txsm_status_text(nobody_status), message.c_str());
  CHECK(nobody_status == TXSM_EHOST);
  {
    // Fix 254f: a connect nobody answers (a Wi-Fi cut) is given up after TXSM_CONNECT_SECONDS (2 s
    // here), not left to the system's SYN retries.
    const auto started = std::chrono::steady_clock::now();
    const int32_t silent_status = fs.Connect("silent", &message);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("  silent server: %s after %.1f s (%s)\n", txsm_status_text(silent_status), seconds, message.c_str());
    CHECK(silent_status == TXSM_EHOST);
    CHECK(seconds < 8.0);
  }

  // Listing and stat.
  std::vector<net_fs::EntryInfo> entries;
  CHECK(fs.List("/smb/nas", &entries));
  bool iso = false, god = false, xex = false;
  for (const auto& e : entries) {
    iso = iso || (e.name == "game.iso" && !e.directory && e.size == (64ull << 20));
    god = god || (e.name == "God" && e.directory);
    xex = xex || (e.name == "Xex Game" && e.directory);
  }
  CHECK(iso && god && xex);
  net_fs::EntryInfo info;
  CHECK(fs.Stat("/smb/nas/Xex Game/default.xex", &info) && !info.directory && info.size == 4096);
  CHECK(!fs.Stat("/smb/nas/missing.iso", &info));
  std::vector<net_fs::EntryInfo> xex_entries;
  CHECK(fs.List("/smb/nas/Xex Game", &xex_entries) && xex_entries.size() == 1);

  // Whole image, sequentially, as a game streams it; compared with the file on the server.
  const auto expected = Slurp(root + "/game.iso");
  CHECK(expected.size() == (64ull << 20));
  auto file = fs.Open("/smb/nas/game.iso");
  CHECK(file != nullptr);
  if (file) {
    std::vector<uint8_t> buffer(64 * 1024);
    bool same = true;
    const auto started = std::chrono::steady_clock::now();
    pid_t replaced = 0;
    for (uint64_t offset = 0; offset < file->size(); offset += buffer.size()) {
      if (offset == (40ull << 20)) {
        // The helper dies halfway (a crash, or the app's next process with another helper): a new
        // one starts, and the read goes on through it.
        StopHelper(pid, SIGKILL);
        pid = 0;
        replaced = StartHelper(helper);
        CHECK(replaced > 0);
      }
      size_t got = 0;
      if (!file->Read(offset, buffer.data(), buffer.size(), &got) || got != buffer.size() ||
          std::memcmp(buffer.data(), expected.data() + offset, got) != 0) {
        same = false;
        std::printf("  mismatch or failure at %llu (got %zu)\n", static_cast<unsigned long long>(offset), got);
        break;
      }
    }
    pid = replaced;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const auto stats = fs.PeekStats();
    std::printf("  64 MiB in %.2f s (%.0f MiB/s), %llu of %llu reads waited, %llu retries\n", seconds, 64.0 / seconds,
                static_cast<unsigned long long>(stats.waits), static_cast<unsigned long long>(file->size() / buffer.size()),
                static_cast<unsigned long long>(stats.retries));
    CHECK(same);
    CHECK(link->Generation() >= 2);  // the second helper was connected

    // Random reads after the restart.
    std::mt19937_64 random(11);
    bool random_same = true;
    for (int i = 0; i < 100; ++i) {
      const uint64_t offset = random() % (expected.size() - 5000);
      std::vector<uint8_t> small(5000);
      size_t got = 0;
      if (!file->Read(offset, small.data(), small.size(), &got) || got != small.size() ||
          std::memcmp(small.data(), expected.data() + offset, got) != 0) {
        random_same = false;
        break;
      }
    }
    CHECK(random_same);
    // The end of the file: a short read, then nothing.
    size_t got = 0;
    std::vector<uint8_t> tail(8192);
    CHECK(file->Read(file->size() - 100, tail.data(), tail.size(), &got) && got == 100);
    CHECK(file->Read(file->size(), tail.data(), tail.size(), &got) && got == 0);
  }

  // A GOD-like data file in a nested folder.
  auto data = fs.Open("/smb/nas/God/4D5307E6/00007000/ABCDEF0123456789.data/Data0000");
  CHECK(data != nullptr);
  if (data) {
    const auto want = Slurp(root + "/God/4D5307E6/00007000/ABCDEF0123456789.data/Data0000");
    std::vector<uint8_t> all(data->size());
    size_t got = 0;
    CHECK(data->Read(0, all.data(), all.size(), &got) && got == want.size() && all == want);
  }

#ifdef XBOX360PS5_NETFS_READ_AHEAD_TUNED
  // Fix 254e: a read the game waits for (TXSM_FLAG_URGENT) goes before queued read-ahead. 40 reads
  // of 1 MiB without the flag, then one urgent read of 256 KiB: a helper that serves them in order
  // answers it last; ours answers it among the first half.
  {
    uint32_t handle = 0;
    uint64_t size = 0, mtime = 0;
    std::string mount_message;
    CHECK(link->Mount(99, good, &mount_message) == TXSM_OK);
    CHECK(link->Open(99, "game.iso", &handle, &size, &mtime) == TXSM_OK);
    std::mutex order_mutex;
    std::condition_variable order_cv;
    int answered = 0, urgent_at = -1, bad = 0;
    auto done = [&](bool urgent) {
      return [&, urgent](int32_t status, std::vector<uint8_t>&& data) {
        std::lock_guard<std::mutex> lock(order_mutex);
        if (status != TXSM_OK || data.empty()) ++bad;
        if (urgent) urgent_at = answered;
        ++answered;
        order_cv.notify_all();
      };
    };
    for (int i = 0; i < 40; ++i) link->Read(handle, uint64_t(i) << 20, 1u << 20, false, done(false));
    link->Read(handle, 50ull << 20, 256u * 1024, true, done(true));
    std::unique_lock<std::mutex> lock(order_mutex);
    order_cv.wait_for(lock, std::chrono::seconds(60), [&] { return answered == 41; });
    std::printf("  urgent read answered as %d of 41 (bad answers %d)\n", urgent_at + 1, bad);
    CHECK(answered == 41 && bad == 0);
    CHECK(urgent_at >= 0 && urgent_at < 20);
    lock.unlock();
    link->Close(handle);
  }
#endif

  // Fix 254h: a read-ahead read the game then waits for is moved up front with PROMOTE. 40 reads of
  // 1 MiB without the flag, then PROMOTE of 256 KiB inside the last one: a helper without it answers
  // that read last; ours answers it among the first half, with the right bytes.
#ifdef XBOX360PS5_NETFS_PROMOTE
  {
    uint32_t handle = 0;
    uint64_t size = 0, mtime = 0;
    std::string mount_message;
    CHECK(link->Mount(99, good, &mount_message) == TXSM_OK);
    CHECK(link->Open(99, "game.iso", &handle, &size, &mtime) == TXSM_OK);
    const auto want = Slurp(root + "/game.iso");
    std::mutex order_mutex;
    std::condition_variable order_cv;
    int answered = 0, promoted_at = -1, bad = 0;
    bool promoted_bytes_ok = false;
    for (int i = 0; i < 40; ++i) {
      const uint64_t offset = uint64_t(i) << 20;
      link->Read(handle, offset, 1u << 20, false, [&, i, offset](int32_t status, std::vector<uint8_t>&& data) {
        std::lock_guard<std::mutex> lock(order_mutex);
        if (status != TXSM_OK || data.size() != (1u << 20)) ++bad;
        if (i == 39) {
          promoted_at = answered;
          promoted_bytes_ok = data.size() == (1u << 20) && want.size() >= offset + data.size() &&
                              std::memcmp(data.data(), want.data() + offset, data.size()) == 0;
        }
        ++answered;
        order_cv.notify_all();
      });
    }
    link->Promote(handle, (39ull << 20) + 512 * 1024, 256u * 1024);
    std::unique_lock<std::mutex> lock(order_mutex);
    order_cv.wait_for(lock, std::chrono::seconds(60), [&] { return answered == 40; });
    std::printf("  promoted read answered as %d of 40 (bad answers %d, bytes %s)\n", promoted_at + 1, bad,
                promoted_bytes_ok ? "right" : "WRONG");
    CHECK(answered == 40 && bad == 0);
    CHECK(promoted_at >= 0 && promoted_at < 20);
    CHECK(promoted_bytes_ok);
    lock.unlock();
    link->Close(handle);
  }
#endif

  // Fix 254b (console test of 1.0.9-work-fix250: a Windows server stopped answering with the TCP
  // connection up, and every read timed out from then on): the server is frozen (SIGSTOP) during a
  // read of a file not read before. The helper drops the stuck session after its stall time (3 s
  // here), the read is asked again, the helper connects again once the server is back (6 s), and
  // the read completes with the right bytes.
#ifdef XBOX360PS5_NETFS_ASK_AGAIN
  if (std::system("sudo -n true 2>/dev/null") == 0) {
    auto stall = fs.Open("/smb/nas/stall.bin");
    CHECK(stall != nullptr);
    if (stall) {
      const auto want = Slurp(root + "/stall.bin");
      std::vector<uint8_t> part(256 * 1024);
      size_t got = 0;
      // Every smbd process: the one serving this session is a child whose name is not just "smbd".
      (void)!std::system("pgrep -a smbd | sed 's/^/  smbd process: /'");
      CHECK(std::system("sudo pkill -STOP smbd") == 0);
      std::thread thaw([] {
        std::this_thread::sleep_for(std::chrono::seconds(6));
        (void)!std::system("sudo pkill -CONT smbd");
      });
      const auto started = std::chrono::steady_clock::now();
      const bool ok = stall->Read(4ull << 20, part.data(), part.size(), &got) && got == part.size() &&
                      std::memcmp(part.data(), want.data() + (4ull << 20), part.size()) == 0;
      const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
      thaw.join();
      std::printf("  frozen server: read %s after %.1f s\n", ok ? "complete" : "FAILED", seconds);
      CHECK(ok);
      CHECK(seconds >= 5.0 && seconds < 19.0);
      std::lock_guard<std::mutex> lock(log_mutex);
      bool reset = false, waiting = false;
      for (const auto& line : log) {
        reset = reset || line.find("connecting again") != std::string::npos;
        waiting = waiting || line.find("reads out, ") != std::string::npos;
      }
      CHECK(reset);    // the helper said why it dropped the session
      CHECK(waiting);  // and what it was waiting for
    }
  } else {
    std::printf("  frozen server: skipped (no sudo)\n");
  }
#endif

  // Nothing logged holds the password.
  {
    std::lock_guard<std::mutex> lock(log_mutex);
    bool leaked = false;
    for (const auto& line : log) leaked = leaked || line.find(password) != std::string::npos;
    CHECK(!leaked);
    bool helper_spoke = false;
    for (const auto& line : log) helper_spoke = helper_spoke || line.find("Network share helper: ") == 0;
    CHECK(helper_spoke);
  }

  link->Shutdown();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  if (pid > 0) {
    int status = 0;
    const pid_t done = ::waitpid(pid, &status, WNOHANG);
    CHECK(done == pid);  // SHUTDOWN ended it
    if (done != pid) StopHelper(pid, SIGKILL);
  }
  if (failures) {
    std::printf("check-smb-helper-samba: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-smb-helper-samba: OK\n");
  return 0;
}
