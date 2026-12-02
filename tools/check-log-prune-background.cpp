// SPDX-License-Identifier: MIT
// Fix 204b (tools/source-1.0.2/fixes/204b-log-prune-background.patch, follows fix 204, issue #30):
// the startup prune of old Game-*.log sessions runs on a thread of its own once the window is up.
// On 1.0.8-work-pr-combo the first start after the update spent 11.6 s between "BOOT log stream"
// and "BOOT window" removing the backlog of old logs in main(), with a black screen.
//
// Verifies, with the real include/xbox360ps5/log_rotation.hpp on real temporary folders:
//  (a) the limits: 30 game sessions and 20 Launcher sessions (10 before 204b; every game start
//      uses one Launcher session), and a default-argument prune keeps exactly those;
//  (b) StartBackgroundPrune returns while its thread is still held before the scan (nothing is
//      removed before then), and the result arrives on that other thread;
//  (c) while the thread runs, a game session this start opens (written now, named as old as a
//      console clock set back makes it) is never removed, nor the current session or the bug
//      report's sessions (protected by name, even when old); the backlog beyond 30 + 20 is gone;
//  (d) spare_written_since spares only files written between that time and now: a file dated in
//      the future (written before the clock was set back) is ranked as before, and with the
//      option off the same session written now is removed;
//  (e) the assembled src/canary_game_main.cpp: no prune between "BOOT log stream" and
//      "BOOT window"; StartBackgroundPrune after the window opened and before a game's session
//      log begins, with the current session, the bug report's logs, spare_written_since and the
//      Launcher limit in its job.
// Needs fix 204 (log_rotation.hpp) and 204b; run-fix-checks.sh skips it when either is left out.

#undef NDEBUG
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <string>
#include <thread>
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
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

fs::path MakeTempDir(const char* tag) {
  const fs::path base = fs::temp_directory_path() /
                        (std::string("ps5x360-logprune-") + tag + "-" + std::to_string(std::rand()));
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  assert(!ec);
  return base;
}

std::string SessionName(const std::string& title_and_key, int day, int second, int serial) {
  char name[160];
  std::snprintf(name, sizeof(name), "Game-%s-202611%02d-1200%02d-UTC-%d.log", title_and_key.c_str(),
                day, second, serial);
  return name;
}

// Ages a file by whole hours (negative: dated in the future).
void SetAge(const fs::path& p, int hours_ago) {
  std::error_code ec;
  fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(hours_ago), ec);
  assert(!ec);
}

std::string LauncherKey() {
  const std::string prefix = lr::LauncherSessionPrefix();  // "Game-Launcher-<8 hex>-"
  return prefix.substr(5, prefix.size() - 6);
}

int64_t Now() { return int64_t(std::time(nullptr)); }

void CheckLimits() {
  Expect(lr::kGameSessionsKept == 30, "(a) 30 game sessions kept");
  Expect(lr::kLauncherSessionsKept == 20, "(a) 20 Launcher sessions kept (fix 204b; 10 before)");
  const fs::path dir = MakeTempDir("limits");
  const std::string launcher = LauncherKey();
  std::vector<fs::path> games, launchers;
  for (int i = 1; i <= 35; ++i) {
    const fs::path g = dir / SessionName("Title-11223344", 10, i, 0);
    WriteText(g, "g");
    SetAge(g, 200 - i);
    games.push_back(g);
  }
  for (int i = 1; i <= 25; ++i) {
    const fs::path l = dir / SessionName(launcher, 11, i, 0);
    WriteText(l, "l");
    SetAge(l, 100 - i);
    launchers.push_back(l);
  }
  const auto pruned = lr::PruneGameLogs(dir);
  Expect(pruned.sessions_found == 60 && pruned.launcher_sessions_found == 25,
         "(a) 35 game + 25 Launcher sessions found");
  Expect(pruned.removed_sessions == 10 && pruned.sessions_kept == 50,
         "(a) the defaults keep 30 game + 20 Launcher sessions");
  for (int i = 0; i < 35; ++i) Expect(fs::exists(games[i]) == (i >= 5), "(a) the newest 30 game sessions kept");
  for (int i = 0; i < 25; ++i)
    Expect(fs::exists(launchers[i]) == (i >= 5), "(a) the newest 20 Launcher sessions kept");
  std::error_code ec;
  fs::remove_all(dir, ec);
}

void CheckBackground() {
  const fs::path dir = MakeTempDir("background");
  const std::string launcher = LauncherKey();
  // The backlog: 40 old game and 25 old Launcher sessions.
  std::vector<fs::path> games, launchers;
  for (int i = 1; i <= 40; ++i) {
    const fs::path g = dir / SessionName("Title-11223344", 10, i, 0);
    WriteText(g, std::string(100, 'G'));
    SetAge(g, 200 - i);
    games.push_back(g);
  }
  for (int i = 1; i <= 25; ++i) {
    const fs::path l = dir / SessionName(launcher, 12, i, 0);
    WriteText(l, std::string(100, 'L'));
    SetAge(l, 300 - i);
    launchers.push_back(l);
  }
  // The current (Launcher) session and the bug report's session, old by name and by date:
  // only their protection keeps them.
  const fs::path current = dir / SessionName(launcher, 1, 0, 7);
  WriteText(current, "current");
  SetAge(current, 400);
  const fs::path report = dir / SessionName("Title-11223344", 1, 1, 0);
  const fs::path report_part = dir / (report.stem().string() + ".part1.log");
  WriteText(report, "report");
  WriteText(report_part, "report part");
  SetAge(report, 500);
  SetAge(report_part, 500);
  // Files fix 204b must leave as fix 204 did.
  WriteText(dir / "boot.log", "boot\n");
  WriteText(dir / "BugReport-Title-20261101-120001-UTC.zip", "PK\x05\x06");

  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::atomic<bool> entered{false};
  std::promise<std::pair<lr::PruneResult, long long>> finished;
  auto result = finished.get_future();
  std::atomic<bool> done_called{false};
  const std::thread::id caller = std::this_thread::get_id();
  std::atomic<bool> other_thread{false};

  lr::PruneJob job;
  job.folder = dir;
  job.protected_logs = {current, report};
  job.spare_written_since = Now() - 2;
  job.before_scan = [&entered, released] {
    entered.store(true);
    released.wait();
  };
  const auto t0 = std::chrono::steady_clock::now();
  const bool started = lr::StartBackgroundPrune(
      std::move(job), [&](const lr::PruneResult& r, long long ms) {
        other_thread.store(std::this_thread::get_id() != caller);
        done_called.store(true);
        finished.set_value({r, ms});
      });
  const auto returned_after = std::chrono::steady_clock::now() - t0;
  Expect(started, "(b) the prune thread started");
  Expect(returned_after < std::chrono::seconds(2), "(b) StartBackgroundPrune returns at once");
  for (int n = 0; n < 2000 && !entered.load(); ++n) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  Expect(entered.load(), "(b) the thread runs the job");
  Expect(!done_called.load(), "(b) the caller went on while the thread was still held");
  bool all_there = true;
  for (const auto& g : games) all_there = all_there && fs::exists(g);
  for (const auto& l : launchers) all_there = all_there && fs::exists(l);
  Expect(all_there, "(b) nothing removed before the thread scans");

  // While the thread runs, this start opens a game's session: written now, its name as old as a
  // clock set back makes it (it sorts below every other game session), with a rolled part.
  const fs::path opened = dir / SessionName("Title-99887766", 1, 2, 0);
  const fs::path opened_part = dir / (opened.stem().string() + ".part1.log");
  WriteText(opened, "game started while the prune ran");
  WriteText(opened_part, "its rolled part");

  release.set_value();
  const bool in_time = result.wait_for(std::chrono::seconds(30)) == std::future_status::ready;
  Expect(in_time, "(b) the prune ended");
  if (!in_time) {
    std::fprintf(stderr, "FAIL: the prune thread did not end; giving up\n");
    std::exit(1);
  }
  const auto [pruned, ms] = result.get();
  Expect(other_thread.load(), "(b) the result arrives on the prune's own thread");
  Expect(ms >= 0, "(b) the time it took is given");

  Expect(fs::exists(opened) && fs::exists(opened_part),
         "(c) the session opened while the prune ran is kept, with its part");
  Expect(fs::exists(current), "(c) the current session is kept");
  Expect(fs::exists(report) && fs::exists(report_part), "(c) the bug report's session is kept, with its part");
  for (int i = 0; i < 40; ++i) Expect(fs::exists(games[i]) == (i >= 10), "(c) the newest 30 old game sessions kept");
  for (int i = 0; i < 25; ++i)
    Expect(fs::exists(launchers[i]) == (i >= 5), "(c) the newest 20 old Launcher sessions kept");
  Expect(pruned.sessions_found == 68 && pruned.launcher_sessions_found == 26,
         "(c) 40 + 25 old, the current, the report's and the new session found");
  Expect(pruned.removed_sessions == 15 && pruned.removed_files == 15 && pruned.sessions_kept == 53,
         "(c) only the 10 + 5 sessions beyond the limits removed");
  Expect(fs::exists(dir / "boot.log") && fs::exists(dir / "BugReport-Title-20261101-120001-UTC.zip"),
         "(c) boot.log and the bug report archive untouched");
  std::error_code ec;
  fs::remove_all(dir, ec);
}

void CheckWrittenSince() {
  const fs::path dir = MakeTempDir("since");
  const fs::path newest = dir / SessionName("Title-11223344", 20, 0, 0);  // kept by rank
  const fs::path now_written = dir / SessionName("Title-11223344", 1, 3, 0);
  const fs::path future = dir / SessionName("Title-11223344", 1, 2, 0);
  const fs::path old = dir / SessionName("Title-11223344", 1, 1, 0);
  for (const auto& p : {newest, now_written, future, old}) WriteText(p, "s");
  SetAge(newest, 10);
  SetAge(future, -24);  // written before the clock was set back by a day
  SetAge(old, 30);
  const auto on = lr::PruneGameLogs(dir, 1, {}, 20, 0, Now() - 2);
  Expect(fs::exists(newest), "(d) the newest name kept by its rank");
  Expect(fs::exists(now_written), "(d) a session written since this start kept");
  Expect(!fs::exists(future), "(d) a session dated in the future is not spared for it");
  Expect(!fs::exists(old), "(d) an old session removed");
  Expect(on.removed_sessions == 2, "(d) two sessions removed");
  // Off (-1, fix 204's call): the same session written now is ranked by its name and removed.
  const auto off = lr::PruneGameLogs(dir, 1, {}, 20, 0, -1);
  Expect(!fs::exists(now_written) && off.removed_sessions == 1,
         "(d) without spare_written_since it would have been removed");
  std::error_code ec;
  fs::remove_all(dir, ec);
}

void CheckAssembledTree() {
  const std::string main_cc = ReadText("src/canary_game_main.cpp");
  if (main_cc.empty()) {
    std::fprintf(stderr, "FAIL: expected the assembled src/canary_game_main.cpp\n");
    ++failures;
    return;
  }
  const size_t npos = std::string::npos;
  const size_t stream = main_cc.find("\"BOOT log stream on TCP 9100\"");
  const size_t window = main_cc.find("Stage(\"BOOT window\")");
  const size_t opened = main_cc.find("window.Open()", window);
  const size_t start = main_cc.find("StartBackgroundPrune(");
  const size_t game_log = main_cc.find("game_log->session.Begin(log_root");
  Expect(stream != npos && window != npos && opened != npos && game_log != npos,
         "(e) the boot stages and the game's session log are found");
  const std::string before_window = main_cc.substr(stream, window - stream);
  Expect(before_window.find("PruneGameLogs(") == npos && before_window.find("StartBackgroundPrune(") == npos,
         "(e) nothing is pruned between \"BOOT log stream\" and \"BOOT window\"");
  Expect(main_cc.find("PruneGameLogs(") == npos, "(e) main() never prunes on its own thread");
  Expect(start != npos && start > opened && start < game_log,
         "(e) the prune thread starts after the window opened and before a game's session log");
  Expect(main_cc.find("StartBackgroundPrune(", start + 1) == npos, "(e) one prune per start");
  const size_t job = main_cc.rfind("PruneJob", start);
  Expect(job != npos && job > opened, "(e) the job is made after the window opened");
  const std::string made = job == npos ? std::string() : main_cc.substr(job, start - job);
  Expect(made.find("protected_logs.push_back(game_log->session.Path())") != npos,
         "(e) the job spares the current session");
  Expect(made.find("bug_report_state.logs") != npos, "(e) the job spares the bug report's sessions");
  Expect(made.find("spare_written_since") != npos, "(e) the job spares sessions written since this start");
  Expect(made.find("kLauncherSessionsKept") != npos && made.find("kGameSessionsKept") != npos,
         "(e) the job keeps the game and Launcher limits");
  const size_t archive = main_cc.find("report::WriteArchive(");
  Expect(archive != npos && archive < start,
         "(e) the bug report's archive files are chosen before the job is made (both use bug_report_state.logs)");
}

}  // namespace

int main() {
  CheckLimits();
  CheckBackground();
  CheckWrittenSince();
  CheckAssembledTree();
  if (failures) {
    std::fprintf(stderr, "FAIL: check-log-prune-background (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-log-prune-background");
  return 0;
}
