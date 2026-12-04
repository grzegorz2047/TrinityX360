// SPDX-License-Identifier: MIT
// Host check for TrinityX360 fix 255 (issue #89): the network shares' file, network-shares.txt (it
// holds their passwords), never leaves the console through the app's archives or downloads, wherever
// it lies, and forgetting a share on the TV asks for a second Triangle.
//   (a) log_zip::Writer leaves it out of any archive (bug report, logs), at any path;
//   (b) bug_report::Files never lists it, also when it is named as a log or a boot log;
//   (c) saves_zip's walk of a save folder skips it at any depth;
//   (d) the settings page's LogName (web_settings.cpp: the log list, downloads and logs.zip)
//       refuses it, and the launcher's Triangle on a /smb row waits for a second press (source);
//   (e) the new text is in every language file.
//   check-net-private-files <english/lang dir>   (run from the assembled tree's root)
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/net_share_store.hpp")
#include "xbox360ps5/bug_report.hpp"
#include "xbox360ps5/log_zip.hpp"
#include "xbox360ps5/saves_zip.hpp"
#else
#error "fix 250 is not in this tree (include/xbox360ps5/net_share_store.hpp missing)"
#endif

namespace fs = std::filesystem;
using namespace xbox360ps5;

static int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

static const char kSecret[] = "password=Sup3rSecretPw";

static void Plant(const fs::path& file) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << "[share]\nname=pc\nserver=192.168.1.201\nshare=gry\n" << kSecret << "\n";
}

static std::string Read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static void Archives() {
  std::string bytes;
  log_zip::Writer zip([&bytes](const std::string& piece) {
    bytes += piece;
    return true;
  });
  CHECK(zip.Add("Game-Halo-20261203-UTC-0.log", "a log line\n", 0));
  CHECK(zip.Add("network-shares.txt", kSecret, 0));               // left out, the archive goes on
  CHECK(zip.Add("logs/network-shares.txt", kSecret, 0));          // at any path
  CHECK(zip.Add("internal\\network-shares.txt.tmp", kSecret, 0)); // and its temporary
  CHECK(zip.Add("boot.log", "boot\n", 0));
  CHECK(zip.Finish());
  CHECK(zip.Count() == 2);
  CHECK(zip.PrivateLeftOut() == 3);
  CHECK(bytes.find("network-shares") == std::string::npos);
  CHECK(bytes.find("Sup3rSecretPw") == std::string::npos);
}

static void BugReport(const fs::path& root) {
  const fs::path logs = root / "logs";
  fs::create_directories(logs);
  std::ofstream(logs / "Game-GTA-C44362B3-20261203-081702-UTC-0.log") << "log\n";
  Plant(logs / "network-shares.txt");
  Plant(root / "network-shares.txt");
  bug_report::State state;
  state.phase = bug_report::Phase::ready;
  state.title = "545407F2";
  state.started = 1;
  state.logs = {(logs / "Game-GTA-C44362B3-20261203-081702-UTC-0.log").string(), (logs / "network-shares.txt").string()};
  const auto files = bug_report::Files(state, {root / "network-shares.txt", logs / "boot.log"});
  bool leaked = false, log = false;
  for (const auto& file : files) {
    leaked = leaked || net_share::IsPrivateFile(file.path.filename().string());
    log = log || file.path.filename() == "Game-GTA-C44362B3-20261203-081702-UTC-0.log";
  }
  CHECK(log);      // the session's log is still there
  CHECK(!leaked);  // the shares' file is not, as a log nor as the boot log
}

static void Saves(const fs::path& root) {
  const fs::path title = root / "saves" / "0000000000000000" / "545407F2";
  std::ofstream((fs::create_directories(title / "00000001"), title / "00000001" / "SAVE0001")) << "save\n";
  Plant(title / "network-shares.txt");
  Plant(title / "00000001" / "network-shares.txt");
  saves_zip::Collection out;
  saves_zip::detail::Walk(title, "internal/0000000000000000/545407F2", "545407F2", 0, false, saves_zip::Limits{}, out);
  bool save = false, leaked = false;
  for (const auto& file : out.files) {
    save = save || file.host_path.filename() == "SAVE0001";
    leaked = leaked || net_share::IsPrivateFile(file.host_path.filename().string());
  }
  for (const auto& skipped : out.skipped) leaked = leaked || skipped.archive_path.find("network-shares") != std::string::npos;
  CHECK(save);
  CHECK(!leaked);
}

static void Sources() {
  const std::string web = Read("platform/ps5/web_settings.cpp");
  CHECK(web.find("if (net_share::IsPrivateFile(name)) return false;  // fix 255") != std::string::npos);
  const size_t log_name = web.find("bool LogName(const std::string& name) {");
  CHECK(log_name != std::string::npos && web.find("IsPrivateFile", log_name) < web.find("bool ArchiveName", log_name));
  const std::string launcher = Read("src/launcher.cpp");
  CHECK(launcher.find("if (forget_pending_ != focused || time_ > forget_until_) {") != std::string::npos);
  CHECK(launcher.find("forget_until_ = time_ + 3.0f;") != std::string::npos);
  CHECK(launcher.find("Tr(\"Press Triangle again within 3 s to forget this network share") != std::string::npos);
  // The share is saved without it only after the second press: the waiting branch ends the key.
  const size_t ask = launcher.find("if (forget_pending_ != focused");
  const size_t save = launcher.find("net_share_web::Save(shares)", ask);
  CHECK(ask != std::string::npos && save != std::string::npos && launcher.find("break;", ask) < save);
}

static void Languages(const fs::path& lang) {
  const std::string key = "Press\\sTriangle\\sagain\\swithin\\s3\\ss\\sto\\sforget\\sthis\\snetwork\\sshare\\s(its\\saddress,"
                          "\\suser\\sand\\spassword).\\sNothing\\son\\sthe\\sshare\\sis\\sdeleted. = ";
  int files = 0;
  for (const char* code : {"pt-BR", "pt", "es", "es-419", "de", "fr", "it", "ja", "ko", "nl", "pl", "ru", "tr",
                           "zh-Hans", "zh-Hant"}) {
    const std::string text = "\n" + Read(lang / (std::string(code) + ".txt"));
    if (text.size() < 2) continue;
    ++files;
    if (text.find("\n" + key) == std::string::npos) {
      std::printf("  %s.txt lacks the fix 255 text\n", code);
      ++failures;
    }
  }
  CHECK(files == 15);
}

int main(int argc, char** argv) {
  std::printf("check-net-private-files (fix 255)\n");
  if (argc < 2) {
    std::printf("usage: %s <english/lang dir>\n", argv[0]);
    return 2;
  }
  const fs::path root = fs::temp_directory_path() / ("check-net-private-" + std::to_string(std::random_device{}()));
  std::error_code ignored;
  fs::remove_all(root, ignored);
  Archives();
  BugReport(root);
  Saves(root);
  Sources();
  Languages(argv[1]);
  fs::remove_all(root, ignored);
  if (failures) {
    std::printf("check-net-private-files: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-net-private-files: OK\n");
  return 0;
}
