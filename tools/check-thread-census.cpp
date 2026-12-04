// SPDX-License-Identifier: MIT
// Fix 273b (xbox360ps5/thread_census.hpp): the thread census.
//  (a) always on: guest made / ended / alive / peak and host started / left / cancelled / failed
//      count with the probe off, and the probe's table is not touched while it is off;
//  (b) with the probe on: entry points with their creator, made and ended in the window, average
//      and longest lifetime, the lifetime buckets, the top 8 and "+N more", the 64-entry table
//      ("other entries"), threads made before the probe was on (ended, no lifetime), the live map's
//      cap (untracked), the window starting again after each line, a fresh table after off and on;
//  (c) a guest thread create that failed gives one line at once, probe on or off, with the status
//      and the totals, through fix 273's budget; the reporter only runs while the probe is on;
//  (d) four threads making and ending threads against the reporter (no lost count);
//  (e) the tree: threading_posix.cc counts a started host thread after pthread_create succeeded and
//      a failed one, the three ways a thread leaves (routine returned, pthread_exit on itself,
//      already finished); xthread.cc counts guest threads made (after the host thread exists,
//      guest threads only, the creator's start address) and ended (exit and terminate, next to
//      fix 24's line); ExCreateThread's failure gives the line; main registers the reporter
//      before Load.
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273b, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/thread_census.hpp")
#include "xbox360ps5/thread_census.hpp"
#define HAVE_FIX273B 1
#else
#define HAVE_FIX273B 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string ReadText(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
// `parts` in this order in `text`.
bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) return false;
    at = next + p.size();
  }
  return true;
}
// The body of the function that starts with `head` (to its closing brace at column 0).
std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  size_t end = text.find("\n}\n", at);
  if (end == std::string::npos) end = text.find("\r\n}\r\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

#if HAVE_FIX273B
namespace diag = xbox360ps5::diag;
namespace census = xbox360ps5::thread_census;

std::vector<std::string> logged;
void Sink(const char* line) { logged.push_back(line); }

constexpr uint64_t kMs = 1000000ull;
void On(uint32_t value) { diag::state[size_t(diag::Id::kThreadCensus)].on.store(value); }
void Fresh() {
  diag::testing::Reset();
  logged.clear();
  diag::SetSink(&Sink);
  // The budget as Apply sets it from the registry at Load.
  const size_t i = size_t(diag::Id::kThreadCensus);
  diag::state[i].lines.store(diag::kProbes[i].lines);
  diag::state[i].period_s.store(diag::kProbes[i].period_s);
  census::counters.guest_made = 0;
  census::counters.guest_ended = 0;
  census::counters.guest_failed = 0;
  census::counters.guest_peak = 0;
  census::counters.guest_alive = 0;
  census::counters.host_started = 0;
  census::counters.host_failed = 0;
  census::counters.host_left = 0;
  census::counters.host_cancelled = 0;
  {
    census::Table& t = census::table();
    std::lock_guard<std::mutex> lock(t.mu);
    t.on_gen = 0;
    t.live.clear();
    census::detail::ResetWindow(t);
  }
}
int key_storage[20000];
const void* Key(int i) { return &key_storage[i]; }

void CheckAlwaysOn() {
  Fresh();
  for (int i = 0; i < 5; ++i) census::GuestMade(Key(i), 0x82000000u + i, 0x82100000u, i * kMs);
  census::GuestEnded(Key(0), 10 * kMs);
  census::GuestEnded(Key(1), 10 * kMs);
  census::HostStarted();
  census::HostStarted();
  census::HostStarted();
  census::HostLeft();
  census::HostCancelled();
  census::HostFailed();
  Expect(census::counters.guest_made == 5 && census::counters.guest_ended == 2 &&
             census::counters.guest_alive == 3 && census::counters.guest_peak == 5,
         "(a) guest counters with the probe off: made 5, ended 2, alive 3, peak 5");
  {
    census::Table& t = census::table();
    std::lock_guard<std::mutex> lock(t.mu);
    Expect(t.live.empty() && t.entries.empty() && t.made == 0, "(a) the table is untouched while the probe is off");
  }
  const std::string totals = census::Totals();
  Expect(Has(totals, "guest made 5, ended 2, alive 3 (peak 5), create failed 0") &&
             Has(totals, "host threads started 3, left 1, cancelled 1, create failed 1"),
         "(a) the totals: " + totals);
#ifdef XBOX360PS5_CENSUS_RECLAIM
  Expect(Has(totals, ", joined ") && Has(totals, ", detached ") && Has(totals, ", neither yet "),
         "(a) the totals carry fix 272's joined and detached counts: " + totals);
#endif
}

void CheckTable() {
  Fresh();
  // Made before the probe is on: counted, no lifetime when it ends later.
  census::GuestMade(Key(100), 0x82AAAAAAu, 0, 0);
  On(7);
  // Entry A: 10 threads by creator C1, lifetimes 1..10 ms; entry B: 3 threads, 2 s each.
  for (int i = 0; i < 10; ++i) census::GuestMade(Key(i), 0x8200000Au, 0x82C00001u, 1000 * kMs);
  for (int i = 0; i < 10; ++i) census::GuestEnded(Key(i), 1000 * kMs + uint64_t(i + 1) * kMs);
  for (int i = 10; i < 13; ++i) census::GuestMade(Key(i), 0x8200000Bu, 0, 1000 * kMs);
  for (int i = 10; i < 13; ++i) census::GuestEnded(Key(i), 3000 * kMs);
  census::GuestEnded(Key(100), 3000 * kMs);  // made before: counted, no lifetime
  std::string line = census::WindowLine(30.0);
  Expect(Has(line, "Diag thread-census over 30.0 s: made 13, ended 14 in the window"), "(b) window counts: " + line);
  Expect(Has(line, "8200000A x10 by 82C00001 (10 ended, avg 5.50 ms, max 10 ms)"),
         "(b) entry A with creator, average and longest lifetime: " + line);
  Expect(Has(line, "8200000B x3 by 00000000 (3 ended, avg 2000 ms, max 2000 ms)"),
         "(b) entry B made by a host thread (creator 0): " + line);
  Expect(InOrder(line, {"8200000A x10", "8200000B x3"}), "(b) entries by count, most first");
  Expect(Has(line, "lifetimes <10 ms 9, <100 ms 1, <1 s 0, <10 s 3, longer 0"), "(b) lifetime buckets: " + line);
  Expect(Has(line, "tracked alive 0") && !Has(line, "untracked"), "(b) nothing left alive in the table");
  // The window starts again.
  line = census::WindowLine(30.0);
  Expect(Has(line, "made 0, ended 0 in the window") && Has(line, "entries: none"), "(b) the next window is empty: " + line);
  // Twelve entry points: the top 8 and "+N more".
  for (int i = 0; i < 12; ++i)
    for (int k = 0; k <= i; ++k) census::GuestMade(Key(200 + i * 20 + k), 0x82100000u + i, 0, 0);
  line = census::WindowLine(30.0);
  Expect(Has(line, "8210000B x12") && Has(line, "82100004 x5") && !Has(line, "82100003 x4") && Has(line, "(+4 more)"),
         "(b) the top 8 entry points and +4 more: " + line);
  Expect(Has(line, "tracked alive 78"), "(b) the threads still alive are tracked: " + line);
  // More than 64 entry points: the rest pooled.
  for (int i = 0; i < 70; ++i) census::GuestMade(Key(1000 + i), 0x83000000u + i, 0, 0);
  line = census::WindowLine(30.0);
  Expect(Has(line, "other entries x6 (0 ended)"), "(b) entry points past 64 are pooled as other entries: " + line);
  // Off and on again: a fresh table (old live threads forgotten).
  On(0);
  census::GuestEnded(Key(1000), 0);
  On(9);
  census::GuestEnded(Key(1001), 0);
  line = census::WindowLine(30.0);
  Expect(Has(line, "made 0, ended 0 in the window") && Has(line, "tracked alive 0"),
         "(b) switched off and on: the table starts again: " + line);
  // The live map's cap.
  for (size_t i = 0; i < census::kLive + 5; ++i) census::GuestMade(Key(int(i % 20000)) , 0x84000000u, 0, 0);
  line = census::WindowLine(30.0);
  Expect(Has(line, "untracked 5"), "(b) threads past the live cap are counted untracked: " + line);
  On(0);
}

void CheckFailedAndReporter() {
  Fresh();
  census::CreateFailed(0xC0000017u);
  Expect(logged.size() == 1 && Has(logged[0], "Diag thread-census: a guest thread create failed (status C0000017)") &&
             Has(logged[0], "create failed 1") && Has(logged[0], "; gen "),
         "(c) a failed create gives a line at once with the probe off: " + (logged.empty() ? std::string() : logged[0]));
  for (int i = 0; i < 20; ++i) census::CreateFailed(0xC0000017u);
  // 6 lines per 30 s window (12 when the test straddles a window's end).
  Expect(logged.size() >= 6 && logged.size() <= 12,
         "(c) failed creates are budgeted (6 lines per window by default), got " + std::to_string(logged.size()));
  Expect(census::counters.guest_failed == 21, "(c) every failed create is counted");
  // The reporter only while on.
  Fresh();
  diag::SetReporter(diag::Id::kThreadCensus, &census::Report);
  diag::Clock clock;
  clock.mono_ns = 1000 * kMs;
  diag::core().loaded = false;  // Reports() directly, without files
  diag::detail::Reports(diag::core(), clock);
  clock.mono_ns += 40000 * kMs;
  diag::detail::Reports(diag::core(), clock);
  Expect(logged.empty(), "(c) no census line while the probe is off");
  On(3);
  clock.mono_ns += 1000 * kMs;
  diag::detail::Reports(diag::core(), clock);  // opens the window
  census::GuestMade(Key(1), 0x82000001u, 0, clock.mono_ns);
  clock.mono_ns += 30000 * kMs;
  diag::detail::Reports(diag::core(), clock);
  Expect(logged.size() == 1 && Has(logged[0], "Diag thread-census over 30.0 s: made 1"),
         "(c) one line per window while on: " + (logged.empty() ? std::string() : logged[0]));
  On(0);
}

void CheckThreads() {
  Fresh();
  On(4);
  std::atomic<bool> stop{false};
  std::thread reporter([&] {
    while (!stop.load()) census::WindowLine(1.0);
  });
  std::vector<std::thread> workers;
  for (int w = 0; w < 4; ++w) {
    workers.emplace_back([w] {
      for (int i = 0; i < 2000; ++i) {
        const void* key = Key(w * 4000 + i);
        census::GuestMade(key, 0x82000000u + uint32_t(w), 0, uint64_t(i) * kMs);
        census::GuestEnded(key, uint64_t(i + 1) * kMs);
      }
    });
  }
  for (std::thread& t : workers) t.join();
  stop.store(true);
  reporter.join();
  Expect(census::counters.guest_made == 8000 && census::counters.guest_ended == 8000 &&
             census::counters.guest_alive == 0,
         "(d) four threads against the reporter: 8000 made and ended, none alive");
  {
    census::Table& t = census::table();
    std::lock_guard<std::mutex> lock(t.mu);
    Expect(t.live.empty(), "(d) no thread left in the live map");
  }
  On(0);
}
#endif

void CheckTree() {
  const std::string posix = ReadText(".deps/xenia-canary/src/xenia/base/threading_posix.cc");
  Expect(Has(posix, "#include \"xbox360ps5/thread_census.hpp\""), "(e) threading_posix.cc includes thread_census.hpp");
  Expect(InOrder(posix, {"if (pthread_create(&thread_, &attr, ThreadStartRoutine, start_data) != 0) {",
                         "xbox360ps5::thread_census::HostFailed();", "return false;",
                         "xbox360ps5::thread_reclaim::Started(reclaim_);",
                         "xbox360ps5::thread_census::HostStarted();"}),
         "(e) a host thread is counted failed, or started after pthread_create succeeded");
  Expect(InOrder(posix, {"thread was already finished", "xbox360ps5::thread_census::HostLeft();",
                         "if (cleanup) cleanup();", "pthread_exit("}),
         "(e) a thread already finished counts itself as left before pthread_exit");
  Expect(InOrder(posix, {"if (is_current_thread) {", "xbox360ps5::thread_census::HostLeft();",
                         "if (cleanup) cleanup();", "pthread_exit("}),
         "(e) a thread that terminates itself counts itself as left before the cleanup");
  Expect(InOrder(posix, {"start_routine();", "xbox360ps5::thread_census::HostLeft();", "State::kFinished"}),
         "(e) a routine that returned counts as left");
  const std::string xt = ReadText(".deps/xenia-canary/src/xenia/kernel/xthread.cc");
  const std::string create = Body(xt, "X_STATUS XThread::Create() {");
  Expect(InOrder(create, {"XELOGE(\"CreateThread failed\");", "return X_STATUS_NO_MEMORY;", "if (is_guest_thread()) {",
                          "current_xthread_tls_", "xbox360ps5::thread_census::GuestMade(",
                          "this, creation_params_.start_address,",
                          "creator ? creator->creation_params()->start_address : 0,",
                          "thread_->Resume();"}),
         "(e) XThread::Create counts a guest thread once its host thread exists, with its creator");
  Expect(InOrder(Body(xt, "X_STATUS XThread::Exit(int exit_code) {"),
                 {"if (is_guest_thread()) {", "LogThreadEnd(\"exit\"", "xbox360ps5::thread_census::GuestEnded("}),
         "(e) XThread::Exit counts the end of a guest thread");
  Expect(InOrder(Body(xt, "X_STATUS XThread::Terminate(int exit_code) {"),
                 {"if (is_guest_thread()) {", "LogThreadEnd(\"terminated\"", "xbox360ps5::thread_census::GuestEnded("}),
         "(e) XThread::Terminate counts the end of a guest thread");
  const std::string k = ReadText(".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_threading.cc");
  Expect(InOrder(k, {"XELOGE(\"Thread creation failed: {:08X}\", result);",
                     "xbox360ps5::thread_census::CreateFailed(uint32_t(result));", "return result;"}),
         "(e) ExCreateThread's failure gives the census line");
  const std::string m = ReadText("src/canary_game_main.cpp");
  Expect(InOrder(m, {"xbox360ps5::diag::SetReporter(xbox360ps5::diag::Id::kThreadCensus,",
                     "&xbox360ps5::thread_census::Report);", "xbox360ps5::diag::Load(XBOX360PS5_DATA_ROOT, settings_title);"}),
         "(e) main registers the census reporter before diag::Load");
}

}  // namespace

int main() {
#if HAVE_FIX273B
  CheckAlwaysOn();
  CheckTable();
  CheckFailedAndReporter();
  CheckThreads();
  if (!ReadText("src/canary_game_main.cpp").empty()) CheckTree();
#else
  if (ReadText("SOURCES.json").find("273b-diag-web-census") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273b, but xbox360ps5/thread_census.hpp is missing\n");
    return 1;
  }
  std::printf("check-thread-census: skipped (fix 273b left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-thread-census: %d failures\n", failures);
    return 1;
  }
  std::printf("check-thread-census: all checks passed\n");
  return 0;
}
