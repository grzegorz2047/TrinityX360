// SPDX-License-Identifier: MIT
// Fix 204 (tools/source-1.0.2/fixes/204-log-rotation.patch, GitHub issue #30):
// automatic pruning of old Game-*.log sessions and trimming of boot.log at startup.
//
// Verifies:
//  1. ParseGameLogName on standard SessionLog names, rolling .part1/.part2/.part3
//     segments, multi-digit serial ordering (serial 10 > serial 2), and rejection of
//     non-Game files (boot.log, hang-watch-*.txt, BugReport-*.zip, recent-calls-*.txt);
//  2. PruneGameLogs on a real temporary directory: under-limit no-op, over-limit pruning
//     keeping the newest 30 sessions together with all their .partN.log files, deleting
//     older sessions and their .partN.log files, protecting active/bug-report logs even
//     when oldest, preserving boot.log/hang-watch/BugReport/subfolders, and mtime fallback
//     for non-standard Game-*.log names;
//  3. TrimBootLog on a real temporary directory: under-threshold no-op, over-threshold
//     atomic trim with clean line alignment and banner, no .trim.new leftover, single-line
//     file without newlines, and invalid argument guards;
//  4. Assembled tree wiring in platform/ps5/crash_report.cpp and src/canary_game_main.cpp.

#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/log_rotation.hpp"

namespace {

namespace fs = std::filesystem;
namespace lr = xbox360ps5::log_rotation;

int failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

void WriteText(const fs::path& p, const std::string& content) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  assert(bool(out));
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.flush();
  assert(bool(out));
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

fs::path MakeTempDir(const char* tag) {
  const fs::path base =
      fs::temp_directory_path() / (std::string("ps5x360-logrot-") + tag + "-" +
                                   std::to_string(std::rand()));
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  assert(!ec);
  return base;
}

void CheckParsing() {
  std::string stem, key, stem2, key2;
  Expect(lr::ParseGameLogName("Game-Launcher-12345678-20261128-120000-UTC-0.log",
                              &stem, &key),
         "(a) parses standard Launcher log");
  Expect(stem == "Game-Launcher-12345678-20261128-120000-UTC-0",
         "(a) base stem matches");
  Expect(!key.empty(), "(a) sort key extracted");

  Expect(lr::ParseGameLogName(
             "Game-Launcher-12345678-20261128-120000-UTC-0.part2.log", &stem2,
             &key2),
         "(a) parses rolling .part2.log segment");
  Expect(stem2 == stem && key2 == key,
         "(a) .part2.log groups into same session stem and sort key");

  std::string k2, k10;
  Expect(lr::ParseGameLogName("Game-GTA-ABCD1234-20261128-120000-UTC-2.log",
                              nullptr, &k2),
         "(a) parses serial 2");
  Expect(lr::ParseGameLogName("Game-GTA-ABCD1234-20261128-120000-UTC-10.log",
                              nullptr, &k10),
         "(a) parses serial 10");
  Expect(k10 > k2, "(a) zero-padded serial 10 sorts newer than serial 2");

  std::string nonstd_stem, nonstd_key;
  Expect(lr::ParseGameLogName("Game-Custom.log", &nonstd_stem, &nonstd_key),
         "(a) non-standard Game-*.log still recognized");
  Expect(nonstd_stem == "Game-Custom" && nonstd_key.empty(),
         "(a) non-standard Game-*.log uses empty stamp key for mtime fallback");

  Expect(!lr::ParseGameLogName("boot.log"), "(a) rejects boot.log");
  Expect(!lr::ParseGameLogName("hang-watch-545407F2-20261128-120000-UTC.txt"),
         "(a) rejects hang-watch");
  Expect(!lr::ParseGameLogName("BugReport-GTA-20261128-120000-UTC.zip"),
         "(a) rejects BugReport archive");
  Expect(!lr::ParseGameLogName("recent-calls-545407F2-20261128-120000-UTC.txt"),
         "(a) rejects recent-calls");
  Expect(!lr::ParseGameLogName("Game-.log"), "(a) rejects empty Game-.log");
  Expect(!lr::ParseGameLogName("Game-x.txt"), "(a) rejects non-.log suffix");
}

void CheckPruning() {
  const fs::path dir = MakeTempDir("prune");

  // Non-Game files and directories that must NEVER be touched.
  WriteText(dir / "boot.log", "boot line\n");
  WriteText(dir / "hang-watch-545407F2-20261128-120000-UTC.txt", "beat\n");
  WriteText(dir / "recent-calls-545407F2-20261128-120000-UTC.txt", "call\n");
  WriteText(dir / "BugReport-GTA-20261128-120000-UTC.zip", "PK\x05\x06");
  WriteText(dir / "hang-deadbeef-vs.ucode", "ucode");
  fs::create_directories(dir / "dump");
  WriteText(dir / "dump" / "Game-Nested-12345678-20200101-000000-UTC-0.log",
            "nested");

  // Create 38 sessions (01..38). Session 01 is oldest; session 38 is newest.
  // Give several sessions rolling .part1/.part2/.part3 segments.
  std::vector<fs::path> main_logs;
  for (int i = 1; i <= 38; ++i) {
    char name[128];
    std::snprintf(name, sizeof(name),
                  "Game-Title-11223344-202611%02d-1200%02d-UTC-%d.log",
                  1 + (i / 24), i % 60, i);
    const fs::path p = dir / name;
    WriteText(p, std::string(128, 'A'));
    main_logs.push_back(p);
    if (i == 2 || i == 3 || i == 35) {
      const std::string base = p.stem().string();
      WriteText(dir / (base + ".part1.log"), std::string(64, 'B'));
      WriteText(dir / (base + ".part2.log"), std::string(64, 'C'));
    }
  }

  // First: keep = 50 -> nothing removed.
  const auto noop = lr::PruneGameLogs(dir, 50);
  Expect(noop.sessions_found == 38 && noop.sessions_kept == 38 &&
             noop.removed_sessions == 0 && noop.removed_files == 0,
         "(b) under limit leaves all 38 sessions untouched");

  // Protect session #2 (oldest with .part1/.part2) and session #38 (current).
  const std::vector<fs::path> protected_logs = {main_logs[1], main_logs[37]};
  const auto pruned = lr::PruneGameLogs(dir, 30, protected_logs);
  // 38 sessions total: top 30 (#9..#38) kept + protected #2 spared = 31 kept, 7 removed.
  // Removed: #1, #3 (+part1 +part2), #4, #5, #6, #7, #8 -> 7 sessions, 9 files.
  Expect(pruned.sessions_found == 38, "(b) found 38 sessions");
  Expect(pruned.sessions_kept == 31, "(b) kept 30 newest + 1 older protected");
  Expect(pruned.removed_sessions == 7, "(b) removed 7 unprotected old sessions");
  Expect(pruned.removed_files == 9,
         "(b) removed 7 main logs + 2 rolling parts of session #3");
  Expect(pruned.removed_bytes == 7 * 128 + 2 * 64,
         "(b) removed byte count matches");

  // Protected old session #2 and its rolling segments MUST still exist.
  Expect(fs::exists(main_logs[1]), "(b) protected old session #2 kept");
  Expect(fs::exists(dir / (main_logs[1].stem().string() + ".part1.log")),
         "(b) protected old session #2 .part1.log kept");
  Expect(fs::exists(dir / (main_logs[1].stem().string() + ".part2.log")),
         "(b) protected old session #2 .part2.log kept");

  // Unprotected old session #3 and its rolling segments MUST be gone.
  Expect(!fs::exists(main_logs[2]), "(b) old session #3 deleted");
  Expect(!fs::exists(dir / (main_logs[2].stem().string() + ".part1.log")),
         "(b) old session #3 .part1.log deleted");
  Expect(!fs::exists(dir / (main_logs[2].stem().string() + ".part2.log")),
         "(b) old session #3 .part2.log deleted");

  // Newest 30 sessions (#9..#38) and #35's parts MUST exist.
  for (int i = 8; i < 38; ++i) {
    Expect(fs::exists(main_logs[i]), "(b) newest 30 sessions preserved");
  }
  Expect(fs::exists(dir / (main_logs[34].stem().string() + ".part1.log")),
         "(b) kept session #35 .part1.log preserved");

  // Non-Game files and nested directories MUST still exist.
  Expect(fs::exists(dir / "boot.log"), "(b) boot.log untouched");
  Expect(fs::exists(dir / "hang-watch-545407F2-20261128-120000-UTC.txt"),
         "(b) hang-watch untouched");
  Expect(fs::exists(dir / "recent-calls-545407F2-20261128-120000-UTC.txt"),
         "(b) recent-calls untouched");
  Expect(fs::exists(dir / "BugReport-GTA-20261128-120000-UTC.zip"),
         "(b) BugReport zip untouched");
  Expect(fs::exists(dir / "hang-deadbeef-vs.ucode"), "(b) ucode untouched");
  Expect(fs::exists(dir / "dump" /
                    "Game-Nested-12345678-20200101-000000-UTC-0.log"),
         "(b) subdirectory untouched");

  // Missing directory does not fail.
  const auto missing = lr::PruneGameLogs(dir / "does-not-exist", 30);
  Expect(missing.sessions_found == 0 && missing.removed_files == 0,
         "(b) missing directory is a clean no-op");

  std::error_code ec;
  fs::remove_all(dir, ec);
}

void CheckBootLogTrim() {
  const fs::path dir = MakeTempDir("boot");
  const fs::path boot = dir / "boot.log";

  // Missing file -> no-op.
  const auto missing = lr::TrimBootLog(boot, 4096, 2048);
  Expect(!missing.trimmed && missing.before_bytes == 0,
         "(c) missing boot.log is a no-op");

  // Under threshold -> untouched.
  const std::string small = "line 1\nline 2\n";
  WriteText(boot, small);
  const auto under = lr::TrimBootLog(boot, 4096, 2048);
  Expect(!under.trimmed && under.before_bytes == small.size() &&
             under.after_bytes == small.size(),
         "(c) boot.log under threshold not rewritten");
  Expect(ReadText(boot) == small, "(c) boot.log content unchanged");

  // Over threshold -> atomically trimmed on line boundary with banner.
  std::string big;
  for (int i = 0; i < 400; ++i) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "[X360] BOOT line %04d padding-abcdef\n", i);
    big += buf;
  }
  const std::string last_line = "[X360] CRASH signal=11 rip=eboot+0x1234\n";
  big += last_line;
  WriteText(boot, big);
  Expect(big.size() > 4096, "(c) test boot.log exceeds max_bytes");

  const auto trimmed = lr::TrimBootLog(boot, 4096, 2048);
  Expect(trimmed.trimmed, "(c) oversized boot.log was trimmed");
  Expect(trimmed.before_bytes == big.size(), "(c) before_bytes recorded");
  Expect(trimmed.after_bytes <= 2048 + std::strlen(lr::kTrimBanner),
         "(c) after_bytes bounded by keep_bytes + banner");
  Expect(!fs::exists(boot.string() + ".trim.new"),
         "(c) no .trim.new temporary left behind");

  const std::string after = ReadText(boot);
  Expect(after.rfind(lr::kTrimBanner, 0) == 0,
         "(c) trimmed boot.log begins with trim banner");
  Expect(after.find(last_line) != std::string::npos,
         "(c) latest crash line preserved at end");
  Expect(after.find("[X360] BOOT line 0000") == std::string::npos,
         "(c) oldest boot lines dropped");
  // Verify clean line boundary immediately after banner.
  const std::string after_banner = after.substr(std::strlen(lr::kTrimBanner));
  Expect(after_banner.rfind("[X360] BOOT line ", 0) == 0,
         "(c) cut aligns cleanly to a whole line boundary");

  // Second run immediately after trim must be a no-op (hysteresis).
  const auto again = lr::TrimBootLog(boot, 4096, 2048);
  Expect(!again.trimmed, "(c) hysteresis prevents re-trimming on next boot");

  // Single giant line with no newline still trims cleanly.
  const std::string no_nl(5000, 'Z');
  WriteText(boot, no_nl);
  const auto trimmed_nonl = lr::TrimBootLog(boot, 4096, 1024);
  Expect(trimmed_nonl.trimmed &&
             ReadText(boot) == std::string(lr::kTrimBanner) + std::string(1024, 'Z'),
         "(c) single line without newline trims cleanly");

  // Invalid parameters -> no-op.
  Expect(!lr::TrimBootLog(boot, 1024, 2048).trimmed,
         "(c) keep_bytes > max_bytes is rejected");
  Expect(!lr::TrimBootLog(fs::path{}, 4096, 2048).trimmed,
         "(c) empty path is rejected");

  std::error_code ec;
  fs::remove_all(dir, ec);
}

void CheckAssembledTree() {
  const std::string crash = ReadText("platform/ps5/crash_report.cpp");
  const std::string main_cc = ReadText("src/canary_game_main.cpp");
  if (crash.empty() || main_cc.empty()) {
    std::fprintf(stderr, "FAIL: expected assembled tree sources\n");
    ++failures;
    return;
  }

  Expect(crash.find("#include \"xbox360ps5/log_rotation.hpp\"") !=
             std::string::npos,
         "(d) crash_report.cpp includes log_rotation.hpp");
  const size_t icr = crash.find("void InstallCrashReport(");
  const size_t trim_pos = crash.find("TrimBootLog(", icr);
  const size_t open_pos = crash.find("open(path,", icr);
  Expect(icr != std::string::npos && trim_pos != std::string::npos &&
             open_pos != std::string::npos && trim_pos < open_pos,
         "(d) InstallCrashReport trims boot.log before opening it");

  Expect(main_cc.find("#include \"xbox360ps5/log_rotation.hpp\"") !=
             std::string::npos,
         "(d) canary_game_main.cpp includes log_rotation.hpp");
  const size_t begin_pos = main_cc.find("game_log->session.Begin(candidate");
  const size_t prune_pos = main_cc.find("PruneGameLogs(", begin_pos);
  const size_t loop_pos = main_cc.find("game_log->session.Begin(log_root");
  Expect(begin_pos != std::string::npos && prune_pos != std::string::npos &&
             loop_pos != std::string::npos && prune_pos < loop_pos,
         "(d) canary_game_main.cpp prunes old Game-*.log sessions once at startup");
  Expect(main_cc.find("bug_report_state.logs", begin_pos) < prune_pos,
         "(d) startup prune protects pending bug_report_state.logs");
}

}  // namespace

int main() {
  CheckParsing();
  CheckPruning();
  CheckBootLogTrim();
  CheckAssembledTree();
  if (failures) {
    std::fprintf(stderr, "FAIL: check-log-rotation (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-log-rotation");
  return 0;
}
