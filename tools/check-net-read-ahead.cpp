// SPDX-License-Identifier: MIT
// Host check for TrinityX360 fix 250 (issue #89): NetFs's block pool and read-ahead
// (include/xbox360ps5/net_fs.hpp), driven over a fake link with set latency, failures and
// helper restarts. Build: c++ -std=c++20 -I<tree>/include tools/check-net-read-ahead.cpp -pthread
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <queue>
#include <random>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/net_fs.hpp")
#include "xbox360ps5/net_fs.hpp"
#else
#error "fix 250 is not in this tree (include/xbox360ps5/net_fs.hpp missing)"
#endif

using namespace xbox360ps5;
using net_fs::Clock;

static int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

static uint8_t Byte(uint64_t file_id, uint64_t offset) {
  uint64_t x = offset * 0x9E3779B97F4A7C15ull + file_id * 0xC2B2AE3D27D4EB4Full;
  x ^= x >> 29;
  return uint8_t(x);
}

// Serves files of set sizes after `latency`, from its own thread, in due-time order.
class FakeLink : public net_fs::Link {
 public:
  struct FileSpec {
    uint64_t size;
    uint64_t mtime;
  };
  std::map<std::string, FileSpec> files;
  std::chrono::microseconds latency{2000};
  std::atomic<int> mounts{0}, stats{0}, lists{0}, opens{0}, closes{0}, reads{0};
  std::atomic<uint64_t> read_bytes{0};
  std::atomic<int> in_flight{0}, max_in_flight{0};
  std::atomic<uint32_t> max_request{0};
  std::atomic<int> fail_next_reads{0};   // the next N reads fail with TXSM_EIO
  std::atomic<bool> silent{false};       // reads never answered
  std::atomic<bool> refuse_mount{false};
  std::atomic<bool> unreachable{false};               // fix 254f: MOUNT answers TXSM_EHOST
  std::atomic<int32_t> fail_status{TXSM_EIO};         // fix 254f: what the failed reads answer
  std::atomic<int> lose_next_reads{0};   // the next N reads are never answered (fix 254b)
  std::atomic<int> urgent_reads{0};      // fix 254e: reads marked urgent (a guest read waits)
  std::atomic<double> bandwidth{0};      // fix 254e: bytes per second, answers one at a time (0: no limit)
  std::atomic<uint64_t> bytes_in_flight{0}, max_bytes_in_flight{0};
  // Fix 254h: answers urgent reads first among those due, as the helper sends them (off: due order).
  std::atomic<bool> helper_priority{false};
  std::atomic<int> promotes{0};          // Promote calls
  std::atomic<int> promoted_jobs{0};     // queued read-ahead reads they made urgent
  std::atomic<uint64_t> jumped{0};       // older reads still queued when a promoted one was answered
  std::map<uint64_t, int> reads_per_offset;
  std::mutex offsets_mutex;

  FakeLink() {
    worker_ = std::thread([this] { Run(); });
  }
  ~FakeLink() override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
    }
    cv_.notify_all();
    worker_.join();
  }
  // A helper restart: every handle from before is void.
  void Restart() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    handles_.clear();
  }
  uint64_t Generation() const override { return generation_.load(); }

  int32_t Mount(uint32_t, const net_share::Share&, std::string* message) override {
    ++mounts;
    if (unreachable) return TXSM_EHOST;  // fix 254f
    if (refuse_mount) {
      if (message) *message = "logon failure";
      return TXSM_EAUTH;
    }
    return TXSM_OK;
  }
  int32_t Stat(uint32_t, const std::string& path, net_fs::EntryInfo* info) override {
    ++stats;
    auto found = files.find(path);
    if (found == files.end()) {
      if (path == "dir") {
        info->directory = true;
        return TXSM_OK;
      }
      return TXSM_ENOENT;
    }
    info->size = found->second.size;
    info->mtime = found->second.mtime;
    info->directory = false;
    return TXSM_OK;
  }
  int32_t List(uint32_t, const std::string& path, std::vector<net_fs::EntryInfo>* entries, bool* truncated) override {
    ++lists;
    *truncated = false;
    if (path != "dir" && !path.empty()) return TXSM_ENOTDIR;
    for (const auto& [name, spec] : files) entries->push_back({name, false, spec.size, spec.mtime});
    return TXSM_OK;
  }
  int32_t Open(uint32_t, const std::string& path, uint32_t* handle, uint64_t* size, uint64_t* mtime) override {
    ++opens;
    auto found = files.find(path);
    if (found == files.end()) return TXSM_ENOENT;
    std::lock_guard<std::mutex> lock(mutex_);
    *handle = ++last_handle_;
    handles_[*handle] = path;
    *size = found->second.size;
    *mtime = found->second.mtime;
    return TXSM_OK;
  }
  void Close(uint32_t handle) override {
    ++closes;
    std::lock_guard<std::mutex> lock(mutex_);
    handles_.erase(handle);
  }
  void Read(uint32_t handle, uint64_t offset, uint32_t length, bool urgent, ReadDone done) override {
    ++reads;
    if (urgent) ++urgent_reads;
    const uint64_t bytes = bytes_in_flight += length;
    for (uint64_t seen = max_bytes_in_flight.load(); bytes > seen && !max_bytes_in_flight.compare_exchange_weak(seen, bytes);) {
    }
    done = [this, length, inner = std::move(done)](int32_t status, std::vector<uint8_t>&& data) mutable {
      bytes_in_flight -= length;
      inner(status, std::move(data));
    };
    if (length > max_request) max_request = length;
    const int now = ++in_flight;
    for (int seen = max_in_flight.load(); now > seen && !max_in_flight.compare_exchange_weak(seen, now);) {
    }
    {
      std::lock_guard<std::mutex> lock(offsets_mutex);
      ++reads_per_offset[offset];
    }
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(Job{Clock::now() + latency, ++order_, handle, offset, length, std::move(done), urgent});
    cv_.notify_all();
  }
#ifdef XBOX360PS5_NETFS_PROMOTE
  void Promote(uint32_t handle, uint64_t offset, uint32_t length) override {  // fix 254h
    ++promotes;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& job : queue_)
      if (job.handle == handle && !job.urgent && job.offset < offset + length && offset < job.offset + job.length) {
        job.urgent = true;
        job.promoted = true;
        ++promoted_jobs;
      }
    cv_.notify_all();
  }
#endif

 private:
  struct Job {
    Clock::time_point due;
    uint64_t order;
    uint32_t handle;
    uint64_t offset;
    uint32_t length;
    ReadDone done;
    bool urgent = false;
    bool promoted = false;  // fix 254h
  };
  // mutex_ held. The job to answer now, or queue_.size() (then *next is when the first is due).
  size_t PickLocked(Clock::time_point now, Clock::time_point* next) const {
    size_t pick = queue_.size();
    *next = Clock::time_point::max();
    for (size_t i = 0; i < queue_.size(); ++i) {
      const Job& j = queue_[i];
      *next = std::min(*next, j.due);
      if (j.due > now) continue;
      if (pick == queue_.size()) {
        pick = i;
        continue;
      }
      const Job& p = queue_[pick];
      const bool better = helper_priority ? (j.urgent != p.urgent ? j.urgent : j.order < p.order)
                                          : (j.due != p.due ? j.due < p.due : j.order < p.order);
      if (better) pick = i;
    }
    return pick;
  }
  void Run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      if (stop_) break;
      if (queue_.empty() || silent) {
        cv_.wait_for(lock, std::chrono::milliseconds(5));
        continue;
      }
      Clock::time_point next;
      const size_t pick = PickLocked(Clock::now(), &next);
      if (pick == queue_.size()) {
        cv_.wait_until(lock, next);
        continue;
      }
      Job job = std::move(queue_[pick]);
      queue_.erase(queue_.begin() + std::ptrdiff_t(pick));
      if (job.promoted)  // fix 254h: how many reads asked for before it it went ahead of
        for (const auto& other : queue_)
          if (other.order < job.order) ++jumped;
      // An answer that never comes (a helper that dropped a stuck session, a lost connection).
      if (lose_next_reads > 0) {
        --lose_next_reads;
        --in_flight;
        lost_.push_back(std::move(job));  // answered only at teardown
        continue;
      }
      if (bandwidth.load() > 0) {  // fix 254e: a link of limited bandwidth sends one answer at a time
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::duration<double>(double(job.length) / bandwidth.load()));
        lock.lock();
      }
      auto found = handles_.find(job.handle);
      int32_t status = TXSM_OK;
      std::vector<uint8_t> data;
      if (found == handles_.end()) {
        status = TXSM_EBADHANDLE;
      } else if (fail_next_reads > 0) {
        --fail_next_reads;
        status = fail_status.load();
      } else {
        const auto& spec = files[found->second];
        const uint64_t end = std::min<uint64_t>(spec.size, job.offset + job.length);
        const uint64_t id = std::hash<std::string>()(found->second);
        for (uint64_t at = job.offset; at < end; ++at) data.push_back(Byte(id, at));
        read_bytes += data.size();
      }
      lock.unlock();
      --in_flight;
      job.done(status, std::move(data));
      lock.lock();
    }
    // Answer what is left so nothing waits forever.
    while (!queue_.empty()) {
      Job job = std::move(queue_.front());
      queue_.erase(queue_.begin());
      lock.unlock();
      job.done(TXSM_EIO, {});
      lock.lock();
    }
    for (auto& job : lost_) {  // the lost answers, finally
      lock.unlock();
      job.done(TXSM_EIO, {});
      lock.lock();
    }
    lost_.clear();
  }
  std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<Job> queue_;
  std::vector<Job> lost_;
  std::map<uint32_t, std::string> handles_;
  uint32_t last_handle_ = 0;
  uint64_t order_ = 0;
  bool stop_ = false;
  std::atomic<uint64_t> generation_{1};
  std::thread worker_;
};

static net_share::Share TestShare() {
  net_share::Share s;
  s.name = "nas";
  s.server = "192.168.1.10";
  s.share = "Games";
  s.password = "hunter22";
  return s;
}

static bool Verify(const std::string& relative, uint64_t offset, const std::vector<uint8_t>& data, size_t count) {
  const uint64_t id = std::hash<std::string>()(relative);
  for (size_t i = 0; i < count; ++i)
    if (data[i] != Byte(id, offset + i)) return false;
  return true;
}

struct Rig {
  std::shared_ptr<FakeLink> link = std::make_shared<FakeLink>();
  std::unique_ptr<net_fs::NetFs> fs;
  std::vector<std::string> log;
  std::mutex log_mutex;
  explicit Rig(net_fs::Config config = {}) {
    fs = std::make_unique<net_fs::NetFs>(link, config);
    fs->SetLog([this](const std::string& line) {
      std::lock_guard<std::mutex> lock(log_mutex);
      log.push_back(line);
    });
    fs->SetShares({TestShare()});
  }
  bool Logged(const char* text) {
    std::lock_guard<std::mutex> lock(log_mutex);
    for (const auto& line : log)
      if (line.find(text) != std::string::npos) return true;
    return false;
  }
};

static void SequentialReadsAreAhead() {
  Rig rig;
  rig.link->files["game.iso"] = {48ull << 20, 100};
  auto file = rig.fs->Open("/smb/nas/game.iso");
  CHECK(file != nullptr);
  if (!file) return;
  CHECK(file->size() == (48ull << 20));
  std::vector<uint8_t> buffer(64 * 1024);
  bool all_ok = true;
  for (uint64_t offset = 0; offset < file->size(); offset += buffer.size()) {
    size_t got = 0;
    // A game does some work between reads; the network keeps reading ahead meanwhile.
    std::this_thread::sleep_for(std::chrono::microseconds(300));
    if (!file->Read(offset, buffer.data(), buffer.size(), &got) || got != buffer.size() ||
        !Verify("game.iso", offset, buffer, got))
      all_ok = false;
  }
  CHECK(all_ok);
  const auto stats = rig.fs->PeekStats();
  const uint64_t reads = file->size() / buffer.size();
  std::printf("  sequential: %llu reads, %llu waited, %d requests, max in flight %d, largest request %u\n",
              (unsigned long long)reads, (unsigned long long)stats.waits, rig.link->reads.load(),
              rig.link->max_in_flight.load(), rig.link->max_request.load());
  CHECK(stats.waits * 10 < reads);                       // at most 10% of reads wait
  CHECK(rig.link->max_in_flight.load() >= 2);            // several requests in flight
  CHECK(rig.link->max_request.load() <= TXSM_MAX_READ);  // merged up to 1 MiB, never more
  CHECK(rig.link->max_request.load() > 256 * 1024);      // and really merged
  CHECK(rig.link->read_bytes.load() <= file->size() + (16ull << 20));
  CHECK(rig.fs->PoolBytes() <= rig.fs->config().budget + 4 * rig.fs->config().block);
  // Each block was asked for once.
  bool once = true;
  for (const auto& [offset, count] : rig.link->reads_per_offset) once = once && count == 1;
  CHECK(once);
}

static void RandomReadsDoNotReadAhead() {
  Rig rig;
  rig.link->files["data.bin"] = {256ull << 20, 5};
  auto file = rig.fs->Open("/smb/nas/data.bin");
  CHECK(file != nullptr);
  if (!file) return;
  std::mt19937_64 random(7);
  std::vector<uint8_t> buffer(16 * 1024);
  bool all_ok = true;
  for (int i = 0; i < 200; ++i) {
    const uint64_t offset = (random() % (file->size() - buffer.size())) & ~uint64_t(2047);
    size_t got = 0;
    if (!file->Read(offset, buffer.data(), buffer.size(), &got) || got != buffer.size() ||
        !Verify("data.bin", offset, buffer, got))
      all_ok = false;
  }
  CHECK(all_ok);
  // 200 reads of 16 KiB touch at most 400 blocks of 256 KiB; nothing is read ahead.
  CHECK(rig.link->read_bytes.load() <= 400ull * 256 * 1024);
  // Every read waits (nothing was there ahead of it) unless an earlier read brought its block.
  CHECK(rig.fs->PeekStats().waits >= 150 && rig.fs->PeekStats().waits <= 200);
  CHECK(rig.fs->PeekStats().unused_bytes == 0);
#ifdef XBOX360PS5_NETFS_PEAK_RATE
  CHECK(rig.fs->PeekStats().cold_waits == rig.fs->PeekStats().waits);  // fix 254f: each asked for its own block
#endif
}

static void ConcurrentReadersShareARequest() {
  net_fs::Config config;
  Rig rig(config);
  rig.link->latency = std::chrono::milliseconds(30);
  rig.link->files["god.data"] = {8ull << 20, 1};
  auto file = rig.fs->Open("/smb/nas/god.data");
  CHECK(file != nullptr);
  if (!file) return;
  std::atomic<int> ok{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      std::vector<uint8_t> buffer(4096);
      size_t got = 0;
      if (file->Read(1000 + t * 512, buffer.data(), buffer.size(), &got) && got == buffer.size() &&
          Verify("god.data", 1000 + t * 512, buffer, got))
        ++ok;
    });
  for (auto& t : threads) t.join();
  CHECK(ok == 4);
  // One request for the block the four reads share (the reads after the first continue its
  // stream, so read-ahead asks for the blocks after it, never for block 0 again).
  CHECK(rig.link->reads_per_offset[0] == 1);
}

static void BudgetHolds() {
  net_fs::Config config;
  config.budget = 4ull << 20;
  config.max_window = 8ull << 20;
  Rig rig(config);
  rig.link->files["big.iso"] = {64ull << 20, 9};
  auto file = rig.fs->Open("/smb/nas/big.iso");
  CHECK(file != nullptr);
  if (!file) return;
  std::vector<uint8_t> buffer(128 * 1024);
  size_t peak = 0;
  bool all_ok = true;
  for (uint64_t offset = 0; offset < file->size(); offset += buffer.size()) {
    size_t got = 0;
    if (!file->Read(offset, buffer.data(), buffer.size(), &got) || !Verify("big.iso", offset, buffer, got)) all_ok = false;
    peak = std::max(peak, rig.fs->PoolBytes());
  }
  CHECK(all_ok);
  std::printf("  budget 4 MiB: peak pool %zu KiB\n", peak / 1024);
  CHECK(peak <= config.budget + 2 * config.block);
}

static void InterleavedStreams() {
  Rig rig;
  rig.link->files["gta.iso"] = {512ull << 20, 3};
  auto file = rig.fs->Open("/smb/nas/gta.iso");
  CHECK(file != nullptr);
  if (!file) return;
  // Four regions read in turn, as a streaming game reads several archives of one disc.
  const uint64_t starts[4] = {10ull << 20, 120ull << 20, 300ull << 20, 450ull << 20};
  uint64_t at[4] = {starts[0], starts[1], starts[2], starts[3]};
  std::vector<uint8_t> buffer(32 * 1024);
  bool all_ok = true;
  int reads = 0;
  for (int round = 0; round < 300; ++round)
    for (int s = 0; s < 4; ++s) {
      size_t got = 0;
      std::this_thread::sleep_for(std::chrono::microseconds(150));
      if (!file->Read(at[s], buffer.data(), buffer.size(), &got) || !Verify("gta.iso", at[s], buffer, got))
        all_ok = false;
      at[s] += buffer.size();
      ++reads;
    }
  CHECK(all_ok);
  const auto stats = rig.fs->PeekStats();
  std::printf("  4 streams: %d reads, %llu waited\n", reads, (unsigned long long)stats.waits);
  CHECK(stats.waits * 10 < uint64_t(reads));
}

static void FailedReadIsRetried() {
  Rig rig;
  rig.link->files["a.iso"] = {4ull << 20, 1};
  auto file = rig.fs->Open("/smb/nas/a.iso");
  CHECK(file != nullptr);
  if (!file) return;
  rig.link->fail_next_reads = 1;
  std::vector<uint8_t> buffer(8192);
  size_t got = 0;
  CHECK(file->Read(0, buffer.data(), buffer.size(), &got) && got == buffer.size());
  CHECK(Verify("a.iso", 0, buffer, got));
  CHECK(rig.fs->PeekStats().retries >= 1);
#ifdef XBOX360PS5_NETFS_PEAK_RATE
  // Fix 254f: errors that pass (a share away for a while: EIO, EHOST) are asked again a pause apart
  // until the read's time runs out; five in a row no longer fail the read.
  rig.link->fail_next_reads = 5;
  rig.link->fail_status = TXSM_EHOST;
  const auto started = Clock::now();
  CHECK(file->Read(3ull << 20, buffer.data(), buffer.size(), &got) && got == buffer.size());
  CHECK(Verify("a.iso", 3ull << 20, buffer, got));
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
  std::printf("  five failed tries, then the answer: %lld ms\n", (long long)took);
  CHECK(took >= 700 && took < 5000);  // the first retry at once, then 250 ms apart
  rig.link->fail_status = TXSM_EIO;
  // An error that will not pass still stops after max_retries.
  rig.link->fail_next_reads = 5;
  rig.link->fail_status = TXSM_ENOENT;
  errno = 0;
  CHECK(!file->Read(2ull << 20, buffer.data(), buffer.size(), &got));
  CHECK(errno == EIO);
  CHECK(rig.Logged("failed: not found"));
  rig.link->fail_next_reads = 0;
  rig.link->fail_status = TXSM_EIO;
  {
    // A share that keeps failing: the read fails when its time runs out, and says why.
    net_fs::Config quick;
    quick.read_timeout = std::chrono::milliseconds(1200);
    Rig short_rig(quick);
    short_rig.link->files["a.iso"] = {4ull << 20, 1};
    auto f = short_rig.fs->Open("/smb/nas/a.iso");
    CHECK(f != nullptr);
    if (f) {
      short_rig.link->fail_next_reads = 1000;
      errno = 0;
      CHECK(!f->Read(0, buffer.data(), buffer.size(), &got));
      CHECK(errno == EIO || errno == ETIMEDOUT);
      CHECK(short_rig.Logged("Network share: reading /smb/nas/a.iso failed"));
      short_rig.link->fail_next_reads = 0;
    }
  }
#else
  // More failures in a row than retries (fix 254b: 4): the read fails with EIO and says so.
  rig.link->fail_next_reads = 5;
  errno = 0;
  CHECK(!file->Read(3ull << 20, buffer.data(), buffer.size(), &got));
  CHECK(errno == EIO);
  CHECK(rig.Logged("failed: read failed"));
#endif
}

static void HelperRestartReopens() {
  Rig rig;
  rig.link->files["b.iso"] = {4ull << 20, 50};
  auto file = rig.fs->Open("/smb/nas/b.iso");
  CHECK(file != nullptr);
  if (!file) return;
  std::vector<uint8_t> buffer(4096);
  size_t got = 0;
  CHECK(file->Read(0, buffer.data(), buffer.size(), &got));
  const int mounts = rig.link->mounts, opens = rig.link->opens;
  rig.link->Restart();
  CHECK(file->Read(2ull << 20, buffer.data(), buffer.size(), &got) && got == buffer.size());
  CHECK(Verify("b.iso", 2ull << 20, buffer, got));
  CHECK(rig.link->mounts > mounts);  // mounted again on the new connection
  CHECK(rig.link->opens > opens);    // and the file opened again
  // The file changed on the share while the helper was away: it is not read any more.
  rig.link->files["b.iso"].size = 5ull << 20;
  rig.link->Restart();
  errno = 0;
  CHECK(!file->Read(3ull << 20, buffer.data(), buffer.size(), &got));
  CHECK(errno == EIO);
  CHECK(rig.Logged("changed on the share"));
}

static void SilentShareTimesOut() {
  net_fs::Config config;
  config.read_timeout = std::chrono::milliseconds(400);
  config.slow_notice = std::chrono::milliseconds(100);
  Rig rig(config);
  rig.link->files["c.iso"] = {4ull << 20, 1};
  auto file = rig.fs->Open("/smb/nas/c.iso");
  CHECK(file != nullptr);
  if (!file) return;
  rig.link->silent = true;
  std::vector<uint8_t> buffer(4096);
  size_t got = 0;
  const auto started = Clock::now();
  errno = 0;
  CHECK(!file->Read(0, buffer.data(), buffer.size(), &got));
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
  CHECK(errno == ETIMEDOUT);
  CHECK(took >= 350 && took < 3000);
  CHECK(rig.Logged("waiting for /smb/nas/c.iso"));
  CHECK(rig.fs->WaitingMs() == 0);
  rig.link->silent = false;
}

static void MetadataIsCached() {
  Rig rig;
  rig.link->files["x.iso"] = {1ull << 20, 1};
  rig.link->files["y.iso"] = {2ull << 20, 1};
  std::vector<net_fs::EntryInfo> entries;
  CHECK(rig.fs->List("/smb/nas", &entries) && entries.size() == 2);
  CHECK(rig.fs->List("/smb/nas", &entries) && entries.size() == 2);
  CHECK(rig.link->lists == 1);
  net_fs::EntryInfo info;
  CHECK(rig.fs->Stat("/smb/nas/y.iso", &info) && info.size == (2ull << 20));
  CHECK(rig.link->stats == 0);  // known from the listing
  CHECK(rig.fs->Stat("/smb/nas", &info) && info.directory);
  CHECK(!rig.fs->Stat("/smb/other/y.iso", &info));  // no such share
  CHECK(!rig.fs->Stat("/smb/nas/missing.iso", &info) && errno == ENOENT);
  CHECK(rig.link->stats == 0);  // absent from the listing: not asked
  CHECK(!rig.fs->Stat("/smb/nas/missing.png", &info) && rig.link->stats == 0);
  rig.fs->Refresh();
  CHECK(rig.fs->List("/smb/nas", &entries) && rig.link->lists == 2);
  CHECK(rig.link->mounts == 1);
}

static void RefusedMountIsRemembered() {
  Rig rig;
  rig.link->refuse_mount = true;
  rig.link->files["x.iso"] = {1ull << 20, 1};
  net_fs::EntryInfo info;
  int32_t status = 0;
  CHECK(!rig.fs->Stat("/smb/nas/x.iso", &info, &status) && status == TXSM_EAUTH);
  CHECK(!rig.fs->Stat("/smb/nas/x.iso", &info, &status) && status == TXSM_EAUTH);
  CHECK(rig.link->mounts == 1);  // not asked again within mount_retry
  std::string message;
  CHECK(rig.fs->Connect("nas", &message) == TXSM_EAUTH && message == "logon failure");
  CHECK(rig.link->mounts == 2);  // "Test connection" always asks
  // The log names the server but never the password.
  CHECK(rig.Logged("192.168.1.10"));
  CHECK(!rig.Logged("hunter22"));
}

static void ReportLine() {
  net_fs::Stats s;
  s.guest_bytes = 412ull << 20;
  s.ready_bytes = s.guest_bytes * 96 / 100;
  s.waits = 31;
  s.wait_ns = 31ull * 4100000;
  s.wait_max_ns = 38000000;
  s.net_bytes = 430ull << 20;
  const std::string line = net_fs::FormatReport(s, 17.3);
  std::printf("  %s\n", line.c_str());
  CHECK(line.find("Network share: read 412 MiB (96% without waiting)") == 0);
  CHECK(line.find("guest waits 31 (avg 4.1 ms, max 38 ms") != std::string::npos);
  CHECK(line.find("at 24.9 MiB/s") != std::string::npos);
#ifdef XBOX360PS5_NETFS_PROMOTE
  // Fix 254h: the waits of reads that asked for nothing themselves (they waited for read-ahead), their
  // longest, and how often a waiting read moved read-ahead up front.
  s.cold_waits = 11;
  s.ahead_wait_max_ns = 21000000;
  s.promotes = 7;
  const std::string promoted = net_fs::FormatReport(s, 17.3);
  CHECK(promoted.find("max 38 ms; 11 asked for their own blocks; 20 waited for read-ahead, max 21 ms; "
                      "read-ahead moved up front 7 times), network") != std::string::npos);
#endif
}

// Fix 254b (console test of 1.0.9-work-fix250): an answer that never comes no longer holds the
// block (and every later read of it) until the read's time runs out: it is asked for again, and the
// bytes in flight come back to zero, so read-ahead goes on.
#ifdef XBOX360PS5_NETFS_ASK_AGAIN
static void LostAnswerIsAskedAgain() {
  net_fs::Config config;
  config.ask_again_after = std::chrono::milliseconds(300);
  config.read_timeout = std::chrono::milliseconds(5000);
  Rig rig(config);
  rig.link->files["gta.iso"] = {64ull << 20, 4};
  auto file = rig.fs->Open("/smb/nas/gta.iso");
  CHECK(file != nullptr);
  if (!file) return;
  rig.link->lose_next_reads = 1;
  std::vector<uint8_t> buffer(16384);
  size_t got = 0;
  const auto started = Clock::now();
  CHECK(file->Read(5ull << 20, buffer.data(), buffer.size(), &got) && got == buffer.size());
  CHECK(Verify("gta.iso", 5ull << 20, buffer, got));
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
  CHECK(took >= 250 && took < 3000);
  CHECK(rig.fs->PeekStats().asked_again >= 1);
  // Sequential reading goes on, read-ahead included (the lost request's bytes left the count).
  bool all_ok = true;
  for (uint64_t offset = 6ull << 20; offset < (20ull << 20); offset += buffer.size())
    all_ok = all_ok && file->Read(offset, buffer.data(), buffer.size(), &got) && Verify("gta.iso", offset, buffer, got);
  CHECK(all_ok);
  for (int i = 0; i < 100 && rig.fs->InFlightBytes(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(rig.fs->InFlightBytes() == 0);
  // A failure says where it stuck.
  net_fs::Config quick;
  quick.ask_again_after = std::chrono::milliseconds(200);
  quick.read_timeout = std::chrono::milliseconds(700);
  Rig stuck(quick);
  stuck.link->files["x.iso"] = {8ull << 20, 1};
  auto x = stuck.fs->Open("/smb/nas/x.iso");
  CHECK(x != nullptr);
  if (!x) return;
  stuck.link->lose_next_reads = 100;
  CHECK(!x->Read(0, buffer.data(), buffer.size(), &got) && errno == ETIMEDOUT);
  CHECK(stuck.Logged("failed: timed out (offset 0, 16384 bytes; 1 of 1 blocks still waiting"));
  stuck.link->lose_next_reads = 0;
}
#endif

#ifdef XBOX360PS5_NETFS_DEMAND_PIN
// Fix 254c (console test of 1.0.9-work-fix254b, GTA IV): a read across two blocks, the first in the
// pool, the second not, with the pool full. Making room for the second must not evict the first:
// it did, the read's pin then made an empty "waiting" block no request was ever sent for, and the
// read waited until its time ran out ("1 of 2 blocks still waiting, oldest asked 0.0 s ago").
static void ReadAcrossBlocksWithAFullPool() {
  net_fs::Config config;
  config.budget = 2 * config.block;  // room for two blocks only
  config.read_timeout = std::chrono::milliseconds(1500);
  Rig rig(config);
  rig.link->files["gta.iso"] = {16ull << 20, 7};
  auto file = rig.fs->Open("/smb/nas/gta.iso");
  CHECK(file != nullptr);
  if (!file) return;
  const uint64_t block = config.block;
  std::vector<uint8_t> small(4096), across(13518);
  size_t got = 0;
  // Block 1, then block 0: block 1 is the oldest in the full pool.
  CHECK(file->Read(1 * block + 100, small.data(), small.size(), &got) && Verify("gta.iso", 1 * block + 100, small, got));
  CHECK(file->Read(0 * block + 100, small.data(), small.size(), &got) && Verify("gta.iso", 100, small, got));
  // From the end of block 1 into block 2 (as GTA IV's 13518-byte read at 3746551808 did).
  const uint64_t at = 2 * block - 5000;
  const auto started = Clock::now();
  const bool ok = file->Read(at, across.data(), across.size(), &got) && got == across.size() && Verify("gta.iso", at, across, got);
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
  std::printf("  read across blocks with a full pool: %s in %lld ms\n", ok ? "ok" : "FAILED", static_cast<long long>(took));
  CHECK(ok);
  CHECK(took < 1000);  // no wait for a block nobody asked for
  CHECK(!rig.Logged("still waiting"));
}
#endif

static void LateAnswersAfterTeardown() {
  auto link = std::make_shared<FakeLink>();
  link->latency = std::chrono::milliseconds(50);
  link->files["d.iso"] = {64ull << 20, 1};
  {
    net_fs::NetFs fs(link);
    fs.SetShares({TestShare()});
    auto file = fs.Open("/smb/nas/d.iso");
    std::vector<uint8_t> buffer(65536);
    size_t got = 0;
    for (int i = 0; i < 4 && file; ++i) file->Read(uint64_t(i) * buffer.size(), buffer.data(), buffer.size(), &got);
    // NetFs goes away with read-ahead still in flight.
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  CHECK(true);  // no crash, no hang
}

#ifdef XBOX360PS5_NETFS_READ_AHEAD_TUNED
// Fix 254e (console test of 1.0.9-work-fix254c, GTA IV over Wi-Fi: the game read ~1.7 MiB/s, the
// network carried ~11 MiB/s, and 200-240 MiB per 30 s was read ahead and never read). A streaming
// game reads short runs at many places; a run's read-ahead now follows what the run has read,
// instead of 1 MiB doubled on every read.
static void ShortRunsReadLittleAhead() {
  Rig rig;
  rig.link->files["gta.iso"] = {2048ull << 20, 4};
  auto file = rig.fs->Open("/smb/nas/gta.iso");
  CHECK(file != nullptr);
  if (!file) return;
  std::mt19937_64 random(254);
  std::vector<uint8_t> buffer(64 * 1024);
  bool all_ok = true;
  uint64_t guest = 0;
  for (int run = 0; run < 120; ++run) {
    // Runs of 2-8 reads of 64 KiB (128-512 KiB) somewhere on the disc.
    uint64_t at = (random() % (file->size() - (16ull << 20))) & ~uint64_t(2047);
    const int reads = 2 + int(random() % 7);
    for (int i = 0; i < reads; ++i, at += buffer.size()) {
      size_t got = 0;
      if (!file->Read(at, buffer.data(), buffer.size(), &got) || got != buffer.size() || !Verify("gta.iso", at, buffer, got))
        all_ok = false;
      guest += buffer.size();
    }
  }
  // Let the read-ahead still in flight land before counting.
  for (int i = 0; i < 100 && rig.link->in_flight.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(all_ok);
  const uint64_t network = rig.link->read_bytes.load();
  const auto stats = rig.fs->PeekStats();
  std::printf("  short runs: guest %llu KiB, network %llu KiB (%.1fx), %llu streams\n",
              (unsigned long long)(guest >> 10), (unsigned long long)(network >> 10), double(network) / double(guest),
              (unsigned long long)stats.streams);
  // Each run costs its own blocks (whole 256 KiB blocks around 128-512 KiB of reads) and read-ahead
  // of at most what it read; before fix 254e a run of 8 reads fetched 1+2+4+8+16 MiB ahead.
  CHECK(network <= guest * 4);
  CHECK(stats.streams >= 100);  // every run of two reads or more was a stream
}

// Fix 254e: blocks a guest read waits for are asked for as urgent, read-ahead never is.
static void ReadsTheGuestWaitsForAreUrgent() {
  {
    Rig rig;
    rig.link->files["data.bin"] = {4096ull << 20, 5};  // big: no read lands next to an earlier one
    auto file = rig.fs->Open("/smb/nas/data.bin");
    CHECK(file != nullptr);
    if (!file) return;
    std::mt19937_64 random(9);
    std::vector<uint8_t> buffer(4096);
    for (int i = 0; i < 50; ++i) {
      size_t got = 0;
      file->Read((random() % (file->size() - buffer.size())) & ~uint64_t(4095), buffer.data(), buffer.size(), &got);
    }
    // Random reads: nothing read ahead, every request urgent.
    CHECK(rig.link->reads.load() > 0 && rig.link->urgent_reads.load() == rig.link->reads.load());
  }
  {
    Rig rig;
    rig.link->files["game.iso"] = {32ull << 20, 6};
    auto file = rig.fs->Open("/smb/nas/game.iso");
    CHECK(file != nullptr);
    if (!file) return;
    std::vector<uint8_t> buffer(64 * 1024);
    for (uint64_t offset = 0; offset < file->size(); offset += buffer.size()) {
      size_t got = 0;
      std::this_thread::sleep_for(std::chrono::microseconds(300));
      file->Read(offset, buffer.data(), buffer.size(), &got);
    }
    const int reads = rig.link->reads.load(), urgent = rig.link->urgent_reads.load();
    std::printf("  sequential 32 MiB: %d requests, %d urgent\n", reads, urgent);
    // A stream: the first blocks are waited for, the rest come as read-ahead.
    CHECK(urgent >= 1 && urgent * 5 < reads);
  }
}

// Fix 254e: read-ahead in flight stays near half a second of the measured rate (at least 2 MiB),
// so a game read of a block asked for as read-ahead does not wait behind seconds of it. Windows
// made large on purpose (4 s of data, up to 16 MiB) on a 16 MiB/s link: before, read-ahead stopped
// only at 24 MiB in flight (1.5 s of this link); now at about 8 MiB.
static void ReadAheadInFlightIsBounded() {
  net_fs::Config config;
  config.window_seconds = 4.0;
  config.ramp = 4.0;
  Rig rig(config);
  rig.link->latency = std::chrono::milliseconds(5);
  rig.link->bandwidth = 16.0 * 1048576.0;
  rig.link->files["big.iso"] = {256ull << 20, 8};
  auto file = rig.fs->Open("/smb/nas/big.iso");
  CHECK(file != nullptr);
  if (!file) return;
  std::vector<uint8_t> buffer(512 * 1024);
  bool all_ok = true;
  for (uint64_t offset = 0; offset < (40ull << 20); offset += buffer.size()) {
    size_t got = 0;
    if (!file->Read(offset, buffer.data(), buffer.size(), &got) || !Verify("big.iso", offset, buffer, got)) all_ok = false;
  }
  CHECK(all_ok);
  const uint64_t peak = rig.link->max_bytes_in_flight.load();
  std::printf("  bounded read-ahead: peak %llu KiB in flight, rate %.1f MiB/s\n", (unsigned long long)(peak >> 10),
              rig.fs->RateBytesPerSecond() / 1048576.0);
  // Half a second of 16 MiB/s, plus one request and one read's own blocks.
  CHECK(peak <= (8ull << 20) + (1ull << 20) + (1ull << 20));
  CHECK(peak >= (4ull << 20));  // and still well ahead
}
#endif

#ifdef XBOX360PS5_NETFS_PEAK_RATE
// Fix 254f (console test of 1.0.9-work-fix254e): the read-ahead limits followed the current rate,
// which with less read-ahead fell to what the game asked for, and long reads then crawled (GTA IV
// read 103-107 MiB per 30 s at the network's 3.4-3.6 MiB/s on a link that had carried 11 MiB/s).
// They now follow the highest recent rate. A 16 MiB/s link: a long read, then 4 s of sparse small
// reads, then another long read, which still goes near the link's speed.
static double quiet_rate = 0, quiet_peak = 0;
static double LongReadAfterQuiet(double peak_rate_decay) {
  net_fs::Config config;
  config.peak_rate_decay = peak_rate_decay;
  Rig rig(config);
  rig.link->latency = std::chrono::milliseconds(70);  // a 256 KiB demand read took ~70 ms on the console
  rig.link->bandwidth = 16.0 * 1048576.0;
  rig.link->files["gta.iso"] = {1024ull << 20, 2};
  auto file = rig.fs->Open("/smb/nas/gta.iso");
  if (!file) return 0;
  std::vector<uint8_t> buffer(256 * 1024);
  size_t got = 0;
  for (uint64_t at = 0; at < (24ull << 20); at += buffer.size()) file->Read(at, buffer.data(), buffer.size(), &got);
  std::mt19937_64 random(5);
  const auto quiet_until = Clock::now() + std::chrono::seconds(4);
  while (Clock::now() < quiet_until) {
    file->Read((512ull << 20) + ((random() % (256ull << 20)) & ~uint64_t(4095)), buffer.data(), 4096, &got);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
  quiet_rate = rig.fs->RateBytesPerSecond();
  quiet_peak = rig.fs->PeakRateBytesPerSecond();
  const auto started = Clock::now();
  bool all_ok = true;
  for (uint64_t at = 100ull << 20; at < (116ull << 20); at += buffer.size())
    if (!file->Read(at, buffer.data(), buffer.size(), &got) || !Verify("gta.iso", at, buffer, got)) all_ok = false;
  CHECK(all_ok);
  const double seconds = std::chrono::duration<double>(Clock::now() - started).count();
  std::printf("  long read after a quiet spell (decay %.3f): %.1f MiB/s, rate %.1f, peak %.1f MiB/s\n", peak_rate_decay,
              16.0 / seconds, rig.fs->RateBytesPerSecond() / 1048576.0, rig.fs->PeakRateBytesPerSecond() / 1048576.0);
  return 16.0 / seconds;
}

static void LongReadsKeepTheLinksSpeed() {
  const double speed = LongReadAfterQuiet(0.995);
  std::printf("  after the quiet spell: rate %.1f MiB/s, peak kept %.1f MiB/s\n", quiet_rate / 1048576.0, quiet_peak / 1048576.0);
  CHECK(quiet_rate < 10.0 * 1048576.0);   // the current rate fell with the game's demand
  CHECK(quiet_peak >= 12.0 * 1048576.0);  // what the link carried is remembered (limits follow it)
  CHECK(speed >= 8.0);                    // and the next long read goes near the link's 16 MiB/s
}

// Fix 254f: a share that could not be reached (EHOST: a Wi-Fi cut) is asked again after a second;
// a refused password still waits mount_retry (5 s).
static void UnreachableShareIsTriedAgainSoon() {
  Rig rig;
  rig.link->unreachable = true;
  rig.link->files["x.iso"] = {1ull << 20, 1};
  net_fs::EntryInfo info;
  int32_t status = 0;
  CHECK(!rig.fs->Stat("/smb/nas/x.iso", &info, &status) && status == TXSM_EHOST);
  CHECK(!rig.fs->Stat("/smb/nas/x.iso", &info, &status) && status == TXSM_EHOST);
  CHECK(rig.link->mounts == 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  rig.link->unreachable = false;
  CHECK(rig.fs->Stat("/smb/nas/x.iso", &info, &status) && info.size == (1ull << 20));
  CHECK(rig.link->mounts == 2);
}
#endif


#ifdef XBOX360PS5_NETFS_PROMOTE
// Fix 254h (console smoke test of 1.0.9_candidate_2): in GTA IV's long reads over Wi-Fi more than 90% of
// the waits were reads that joined a block already asked for as read-ahead, and they waited behind every
// read-ahead queued before it (up to 2.2 s). Such a read now moves that request up front. Four streams
// read faster than a 24 MiB/s link carries, so their reads keep joining read-ahead in flight.
struct JoinRun {
  int promotes = 0, promoted_jobs = 0;
  uint64_t jumped = 0, netfs_promotes = 0, waits = 0, cold = 0;
  double ahead_max_ms = 0;
  bool all_ok = true;
};
static JoinRun JoinedReadAhead(bool promote) {
  net_fs::Config config;
  config.promote_joined = promote;
  Rig rig(config);
  rig.link->latency = std::chrono::milliseconds(3);
  rig.link->bandwidth = 24.0 * 1048576.0;
  rig.link->helper_priority = true;
  rig.link->files["gta.iso"] = {512ull << 20, 4};
  JoinRun run;
  auto file = rig.fs->Open("/smb/nas/gta.iso");
  if (!file) {
    run.all_ok = false;
    return run;
  }
  const uint64_t starts[4] = {16ull << 20, 130ull << 20, 260ull << 20, 400ull << 20};
  uint64_t at[4] = {starts[0], starts[1], starts[2], starts[3]};
  std::vector<uint8_t> buffer(64 * 1024);
  for (int round = 0; round < 120; ++round)
    for (int s = 0; s < 4; ++s) {
      size_t got = 0;
      if (!file->Read(at[s], buffer.data(), buffer.size(), &got) || !Verify("gta.iso", at[s], buffer, got))
        run.all_ok = false;
      at[s] += buffer.size();
    }
  const auto stats = rig.fs->PeekStats();
  run.promotes = rig.link->promotes;
  run.promoted_jobs = rig.link->promoted_jobs;
  run.jumped = rig.link->jumped;
  run.netfs_promotes = stats.promotes;
  run.waits = stats.waits;
  run.cold = stats.cold_waits;
  run.ahead_max_ms = double(stats.ahead_wait_max_ns) / 1e6;
  std::printf("  joined read-ahead, %s: %llu waits (%llu asked for their own), longest wait for read-ahead %.0f ms; "
              "%d promotes made %d queued reads urgent, %llu older reads overtaken\n",
              promote ? "moved up front" : "not moved", (unsigned long long)run.waits, (unsigned long long)run.cold,
              run.ahead_max_ms, run.promotes, run.promoted_jobs, (unsigned long long)run.jumped);
  return run;
}

static void JoinedReadAheadMovesUpFront() {
  const JoinRun off = JoinedReadAhead(false);
  CHECK(off.all_ok);
  CHECK(off.promotes == 0 && off.netfs_promotes == 0);  // config.promote_joined = false: as 254f
  CHECK(off.waits > off.cold);                         // reads did wait for read-ahead in flight
  const JoinRun on = JoinedReadAhead(true);
  CHECK(on.all_ok);                                    // every byte still right
  CHECK(on.promotes > 0 && uint64_t(on.promotes) == on.netfs_promotes);
  CHECK(on.promoted_jobs > 0);                         // queued read-ahead became urgent
  CHECK(on.jumped > 0);                                // and went ahead of reads asked for before it
}
#endif

int main() {
  std::printf("check-net-read-ahead (fixes 250, 254b, 254c, 254e, 254f, 254h)\n");
  SequentialReadsAreAhead();
  RandomReadsDoNotReadAhead();
  ConcurrentReadersShareARequest();
  BudgetHolds();
  InterleavedStreams();
  FailedReadIsRetried();
  HelperRestartReopens();
  SilentShareTimesOut();
  MetadataIsCached();
  RefusedMountIsRemembered();
  ReportLine();
#ifdef XBOX360PS5_NETFS_ASK_AGAIN
  LostAnswerIsAskedAgain();
#else
  std::printf("  skip the lost-answer case (fix 254b left out of this build)\n");
#endif
#ifdef XBOX360PS5_NETFS_DEMAND_PIN
  ReadAcrossBlocksWithAFullPool();
#else
  std::printf("  skip the full-pool read across blocks (fix 254c left out of this build)\n");
#endif
#ifdef XBOX360PS5_NETFS_READ_AHEAD_TUNED
  ShortRunsReadLittleAhead();
  ReadsTheGuestWaitsForAreUrgent();
  ReadAheadInFlightIsBounded();
#else
  std::printf("  skip the read-ahead tuning cases (fix 254e left out of this build)\n");
#endif
#ifdef XBOX360PS5_NETFS_PEAK_RATE
  LongReadsKeepTheLinksSpeed();
  UnreachableShareIsTriedAgainSoon();
  if (std::getenv("NETFS_COMPARE_OLD_LIMITS")) LongReadAfterQuiet(0.0);  // the 254e behaviour, for comparison
#else
  std::printf("  skip the peak-rate cases (fix 254f left out of this build)\n");
#endif
#ifdef XBOX360PS5_NETFS_PROMOTE
  JoinedReadAheadMovesUpFront();
#else
  std::printf("  skip the joined read-ahead case (fix 254h left out of this build)\n");
#endif
  LateAnswersAfterTeardown();
  if (failures) {
    std::printf("check-net-read-ahead: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-net-read-ahead: OK\n");
  return 0;
}
