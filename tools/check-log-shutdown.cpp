// SPDX-License-Identifier: MIT
// Fix 266 (tools/source-1.0.2/fixes/266-log-shutdown-guard.patch): the core log can be shut down
// while other threads still log, and a line the network shim repeats over and over no longer
// floods the log.
//
// 2026-12-04, 1.0.10-work-fix263, GTA V in System Link: one guest thread logged
// "NetDll_WSAGetLastError: 10009" and "Unsupported X_WSA_ERROR: 10009" about 115,000 times a second
// (13.7 million lines; the rotating game log kept only the last seconds). Leaving the game through
// the guide, the process ended inside ShutdownLogging on the restart path, before its LoadExec
// line: ShutdownLogging cleared the logger's plain global and freed the logger while that thread,
// past its null check, went on to use it (the title is not terminated before LoadExec).
// Checked:
//  (a) the old way (a plain pointer tested, then read again and used): a thread past the test
//      finds the logger gone once the shutdown has run (what fix 266 removes);
//  (b) log_slot::Slot: Take waits for a thread inside its Use and returns only after it left;
//      with too few pauses it says the object is still in use (not to be destroyed); after Take
//      no Enter gets the object, a second Take finds the slot empty;
//  (c) many threads logging through the slot while it is taken and the object poisoned: none
//      ever touches the poisoned object, lines after the close are counted, every Use ends;
//  (d) log_repeat::Gate on a simulated clock: GTA V's pair of lines at 115,000 a second for 12 s
//      becomes a few lines per site (the first 4, then one note every 5 s), and every call is
//      accounted for (written + counted in notes + still pending); a different line writes the
//      previous run's count with that run's text first; a line repeated less often than every
//      5 s is always written; four threads at one gate lose no count;
//  (e) the assembled tree: logging.cc keeps the logger in the slot, its producers (both
//      AppendLogLine, FlushLog, WriteRecentLines, AddLogSink) enter it and count lines after the
//      close, ShutdownLogging takes it and destroys the logger only when every thread left;
//      xam_net.cc and xsocket.cc send their error, warning and info lines through a gate per call
//      site (net_log_repeat.h), WSAGetLastError's and the unsupported-error line among them;
//      canary_game_main.cpp writes how many lines came after the close before LoadExec.
// A tree without fix 266 (assemble.py --skip-fix 266) has no log_slot.hpp: nothing to check,
// unless its SOURCES.json lists fix 266 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/log_slot.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/266-log-shutdown-guard.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 266 as applied, but the tree has no xbox360ps5/log_slot.hpp\n");
    return 1;
  }
  std::printf("skip check-log-shutdown (fix 266 left out of this tree)\n");
  return 0;
}
#else
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "xbox360ps5/log_repeat.hpp"
#include "xbox360ps5/log_slot.hpp"

namespace {
namespace ls = xbox360ps5::log_slot;
namespace lr = xbox360ps5::log_repeat;
constexpr size_t npos = std::string::npos;

int failures = 0;

void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

bool Has(const std::string& text, const std::string& what) { return text.find(what) != npos; }

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
  size_t at = 0;
  for (const char* part : parts) {
    at = text.find(part, at);
    if (at == npos) return false;
    at += std::string(part).size();
  }
  return true;
}

// From `begin` up to the first `end` after it (empty when either is missing).
std::string Between(const std::string& text, const std::string& begin, const std::string& end) {
  const size_t a = text.find(begin);
  if (a == npos) return {};
  const size_t b = text.find(end, a + begin.size());
  if (b == npos) return {};
  return text.substr(a, b + end.size() - a);
}

constexpr uint64_t kAlive = 0xA11CEA11CEA11CEull;
constexpr uint64_t kDead = 0xDEADDEADDEADDEADull;

struct FakeLogger {
  std::atomic<uint64_t> canary{kAlive};
  std::atomic<uint64_t> lines{0};
  std::atomic<uint64_t> after_death{0};
  void AppendLine() {
    if (canary.load(std::memory_order_acquire) != kAlive) after_death.fetch_add(1);
    lines.fetch_add(1, std::memory_order_relaxed);
  }
};

void WaitFor(const std::atomic<bool>& flag) {
  while (!flag.load(std::memory_order_acquire)) std::this_thread::yield();
}

// (a) 1.0.10's AppendLogLine: `if (!logger_) return;` ... `logger_->AppendLine(...)`, and
// ShutdownLogging: `logger_ = nullptr;` then the logger destroyed. A thread between the two reads
// when the shutdown runs finds no logger (null: on the console, a write through a null `this`).
void CheckOldWay() {
  FakeLogger logger;
  std::atomic<FakeLogger*> old_global{&logger};
  std::atomic<bool> past_check{false}, shut{false}, saw_gone{false};
  std::thread producer([&] {
    if (!old_global.load()) return;  // the test
    past_check = true;
    WaitFor(shut);
    FakeLogger* again = old_global.load();  // the use
    if (!again || again->canary.load() != kAlive) saw_gone = true;
  });
  WaitFor(past_check);
  old_global.store(nullptr);  // ShutdownLogging
  logger.canary = kDead;      // ~Logger, AlignedFree
  shut = true;
  producer.join();
  Expect(saw_gone.load(), "old way: a thread past the null check finds the logger gone after the shutdown (the race)");
}

// (b) Take waits for a thread inside its Use.
void CheckTakeWaits() {
  FakeLogger logger;
  ls::Slot<FakeLogger> slot;
  slot.Set(&logger);
  std::atomic<bool> inside{false}, release{false}, used_alive{false};
  std::thread producer([&] {
    auto use = slot.Enter();
    if (!use) return;
    inside = true;
    WaitFor(release);
    used_alive = use->canary.load() == kAlive;
    use->AppendLine();
  });
  WaitFor(inside);
  int pauses = 0;
  bool drained = false;
  FakeLogger* taken = slot.Take(
      100000,
      [&] {
        if (++pauses == 5) release = true;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      },
      &drained);
  Expect(taken == &logger, "slot: Take returns the object");
  Expect(drained, "slot: Take reports every thread gone once the one inside left");
  Expect(pauses >= 5, "slot: Take waited while a thread was inside (" + std::to_string(pauses) + " pauses)");
  Expect(slot.users() == 0, "slot: no thread inside after Take");
  logger.canary = kDead;  // destroyed only now
  producer.join();
  Expect(used_alive.load() && logger.after_death == 0, "slot: the thread inside used the object while it was alive");
  Expect(!slot.Enter(), "slot: no Enter after Take gets the object");
  bool drained2 = false;
  Expect(slot.Take(10, [] {}, &drained2) == nullptr && drained2, "slot: a second Take finds it empty (a second shutdown is harmless)");

  // Too few pauses: the caller is told not to destroy the object.
  FakeLogger kept;
  ls::Slot<FakeLogger> slot2;
  slot2.Set(&kept);
  std::atomic<bool> inside2{false}, release2{false};
  std::thread stuck([&] {
    auto use = slot2.Enter();
    inside2 = true;
    WaitFor(release2);
    use->AppendLine();
  });
  WaitFor(inside2);
  bool drained3 = true;
  int pauses3 = 0;
  Expect(slot2.Take(3, [&] { ++pauses3; }, &drained3) == &kept, "slot: Take with a thread stuck inside still empties the slot");
  Expect(!drained3 && pauses3 == 3, "slot: with a thread still inside after the last pause, Take says the object is in use");
  release2 = true;
  stuck.join();
  Expect(kept.after_death == 0 && kept.lines == 1, "slot: the object left alive served the thread inside");
}

// (c) Producers on several threads while the slot is taken and the object poisoned.
void CheckConcurrentShutdown() {
  for (int round = 0; round < 20; ++round) {
    auto* logger = new FakeLogger;
    ls::Slot<FakeLogger> slot;
    slot.Set(logger);
    const uint64_t closed_before = ls::lines_after_close.load();
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> attempts{0}, used{0};
    std::vector<std::thread> producers;
    for (int t = 0; t < 4; ++t) {
      producers.emplace_back([&] {
        while (!stop.load(std::memory_order_relaxed)) {
          attempts.fetch_add(1, std::memory_order_relaxed);
          auto use = slot.Enter();
          if (!use) {
            ls::lines_after_close.fetch_add(1, std::memory_order_relaxed);
            continue;
          }
          use->AppendLine();
          used.fetch_add(1, std::memory_order_relaxed);
        }
      });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    bool drained = false;
    FakeLogger* taken = slot.Take(
        1000, [] { std::this_thread::sleep_for(std::chrono::microseconds(100)); }, &drained);
    Expect(taken == logger && drained, "concurrent: Take gets the object and every thread leaves");
    logger->canary = kDead;  // as ~Logger: anything after this is a use after the shutdown
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    stop = true;
    for (auto& t : producers) t.join();
    const uint64_t closed = ls::lines_after_close.load() - closed_before;
    Expect(logger->after_death == 0, "concurrent: no thread used the logger after the shutdown (round " +
                                         std::to_string(round) + ", " + std::to_string(logger->after_death.load()) + ")");
    Expect(closed > 0, "concurrent: lines after the close are counted, not written");
    Expect(used + closed == attempts, "concurrent: every line either went to the logger or was counted");
    Expect(slot.users() == 0, "concurrent: every Use ended");
    delete logger;
  }
}

uint64_t NoteCount(const std::string& note) {
  const size_t at = note.find("[the same line ");
  if (at == npos) return 0;
  return std::strtoull(note.c_str() + at + 15, nullptr, 10);
}

struct SiteOut {
  uint64_t lines = 0, notes = 0, noted = 0;
  std::vector<std::string> out;
};

void Feed(lr::Gate& gate, const std::string& line, int64_t now_ms, SiteOut* site) {
  std::string note;
  const bool write = gate.Check(line, now_ms, &note);
  if (!note.empty()) {
    ++site->notes;
    site->noted += NoteCount(note);
    site->out.push_back(note);
  }
  if (write) {
    ++site->lines;
    site->out.push_back(line);
  }
}

// (d) the gate on a simulated clock.
void CheckGate() {
  {
    // GTA V's pair: 115,000 calls a second for 12 s, two call sites.
    lr::Gate wsa, unsupported;
    SiteOut a, b;
    const uint64_t calls = 115000ull * 12;
    for (uint64_t i = 0; i < calls; ++i) {
      const int64_t now = int64_t(i * 12000 / calls);
      Feed(wsa, "NetDll_WSAGetLastError: 10009", now, &a);
      Feed(unsupported, "Unsupported X_WSA_ERROR: 10009", now, &b);
    }
    std::printf("flood: %llu calls a site -> %llu lines + %llu notes (WSAGetLastError), %llu + %llu (unsupported)\n",
                (unsigned long long)calls, (unsigned long long)a.lines, (unsigned long long)a.notes,
                (unsigned long long)b.lines, (unsigned long long)b.notes);
    Expect(a.lines == lr::kFirst && b.lines == lr::kFirst, "gate: the first 4 identical lines are written");
    Expect(a.notes >= 2 && a.notes <= 3 && b.notes >= 2 && b.notes <= 3, "gate: one note every 5 s (12 s: 2)");
    Expect(a.lines + a.noted + wsa.left_out() == calls, "gate: every WSAGetLastError call is written or counted");
    Expect(b.lines + b.noted + unsupported.left_out() == calls, "gate: every unsupported-error call is written or counted");
    Expect(a.out.size() > 4 && Has(a.out[4], "NetDll_WSAGetLastError: 10009 [the same line ") &&
               Has(a.out[4], " more times in 5.0 s, left out (fix 266)]"),
           "gate: the note keeps the line's text and says how many and over what time: " + (a.out.size() > 4 ? a.out[4] : ""));
  }
  {
    // A different line: the previous run's count first, with its text.
    lr::Gate gate;
    SiteOut s;
    for (int i = 0; i < 1000; ++i) Feed(gate, "NetDll_WSAGetLastError: 10009", i, &s);
    Feed(gate, "NetDll_WSAGetLastError: 10054", 1000, &s);
    Expect(s.lines == lr::kFirst + 1 && s.notes == 1, "gate: a new line is written after the previous run's note");
    Expect(s.out.size() == 6 && Has(s.out[4], "NetDll_WSAGetLastError: 10009 [the same line 996 more times") &&
               s.out[5] == "NetDll_WSAGetLastError: 10054",
           "gate: the note names the previous line and its count, then the new line");
  }
  {
    // Repeated less often than every 5 s: always written.
    lr::Gate gate;
    SiteOut s;
    for (int i = 0; i < 10; ++i) Feed(gate, "XSocket: socket 12 closed", int64_t(i) * 6000, &s);
    Expect(s.lines == 10 && s.notes == 0, "gate: a line every 6 s is always written");
  }
  {
    // Alternating lines at one site: none is collapsed.
    lr::Gate gate;
    SiteOut s;
    for (int i = 0; i < 100; ++i) Feed(gate, i % 2 ? "A" : "B", i, &s);
    Expect(s.lines == 100 && s.notes == 0, "gate: lines that differ from the previous one are all written");
  }
  {
    // A pause ends a run: its count is written before the line starts a new run.
    lr::Gate gate;
    SiteOut s;
    for (int i = 0; i < 50; ++i) Feed(gate, "X", i, &s);
    Feed(gate, "X", 60000, &s);
    Expect(s.lines == lr::kFirst + 1 && s.notes == 1 && s.noted == 50 - lr::kFirst,
           "gate: after a pause the count left out is written, then the line again");
  }
  {
    // Four threads at one gate (real clock): no count is lost.
    lr::Gate gate;
    std::atomic<uint64_t> lines{0}, noted{0};
    std::vector<std::thread> threads;
    constexpr int kPer = 100000;
    const auto start = std::chrono::steady_clock::now();
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&] {
        std::string note;
        for (int i = 0; i < kPer; ++i) {
          const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - start).count() * 100;  // 100x faster
          if (gate.Check("Unsupported X_WSA_ERROR: 10009", now, &note)) lines.fetch_add(1);
          if (!note.empty()) noted.fetch_add(NoteCount(note));
        }
      });
    }
    for (auto& t : threads) t.join();
    Expect(lines + noted + gate.left_out() == 4ull * kPer, "gate: four threads, every call written or counted");
    Expect(lines < 4ull * kPer / 100, "gate: four threads, the flood is collapsed");
  }
}

// (e) the assembled tree.
void CheckTree() {
  const std::string logging = Read(".deps/xenia-canary/src/xenia/base/logging.cc");
  Expect(Has(logging, "#include \"xbox360ps5/log_slot.hpp\""), "logging.cc: includes log_slot.hpp");
  Expect(Has(logging, "xbox360ps5::log_slot::Slot<Logger> logger_slot_;"), "logging.cc: the logger lives in the slot");
  const std::string shutdown = Between(logging, "void ShutdownLogging() {", "\n}\n");
  Expect(InOrder(shutdown, {"logger_slot_.Take(", "if (!logger)", "if (!drained)", "return;", "logger->~Logger();",
                            "memory::AlignedFree(logger);"}),
         "logging.cc: ShutdownLogging takes the logger, returns for an empty slot, leaves it alive while a thread is "
         "inside, and destroys it only after every thread left");
  const std::string init = Between(logging, "void InitializeLogging(", "\n}\n");
  Expect(InOrder(init, {"AddLogSink(std::make_unique<FileLogSink>", "logger_slot_.Set(logger);"}),
         "logging.cc: InitializeLogging publishes the logger after its sinks are added");
  const std::string flush = Between(logging, "void FlushLog() {", "\n}\n");
  Expect(InOrder(flush, {"Sleep(10ms);", "logger_slot_.Enter();", "FlushAllSinks();"}),
         "logging.cc: FlushLog enters the slot after its 10 ms wait, around the flush");
  const std::string add = Between(logging, "void AddLogSink(std::unique_ptr<LogSink> sink) {", "\n}\n");
  Expect(Has(add, "logger_slot_.Enter();"), "logging.cc: AddLogSink enters the slot");
  const std::string recent = Between(logging, "void logging::WriteRecentLines() {", "\n}\n");
  Expect(Has(recent, "logger_slot_.Enter();"), "logging.cc: WriteRecentLines enters the slot");
  const std::string internal = Between(logging, "void logging::internal::AppendLogLine(", "\n}\n");
  Expect(InOrder(internal, {"logger_slot_.Enter();", "lines_after_close.fetch_add(", "->AppendLine("}),
         "logging.cc: internal::AppendLogLine enters the slot, counts a line after the close, then appends");
  const std::string append = Between(logging, "void logging::AppendLogLine(LogLevel log_level, const char prefix_char,\n"
                                              "                            const std::string_view str",
                                     "\n}\n");
  Expect(InOrder(append, {"logger_slot_.Enter();", "lines_after_close.fetch_add(", "->AppendLine("}),
         "logging.cc: AppendLogLine (text) enters the slot (1.0.10 did not even test for null), then appends");
  Expect(!Has(internal, "  logger_->AppendLine(") && !Has(append, "  logger_->AppendLine("),
         "logging.cc: no producer uses the plain global any more (PS5)");

  const std::string header = Read(".deps/xenia-canary/src/xenia/kernel/net_log_repeat.h");
  Expect(InOrder(header, {"#define XE_NET_LOG_COLLAPSED(", "ShouldLog(", "static ::xbox360ps5::log_repeat::Gate"}),
         "net_log_repeat.h: a gate of its own for each call site, only for a line that is logged");
  Expect(InOrder(header, {"SuspensionDeferral", ".Check(", "AppendLogLine(", "AppendLogLine("}),
         "net_log_repeat.h: the gate is asked with suspension deferred, then the note and the line are logged");

  for (const char* path : {".deps/xenia-canary/src/xenia/kernel/xam/xam_net.cc", ".deps/xenia-canary/src/xenia/kernel/xsocket.cc"}) {
    const std::string text = Read(path);
    const size_t include = text.find("#include \"xenia/kernel/net_log_repeat.h\"");
    const size_t define = text.find("#define XELOGE(...)");
    Expect(include != npos && define != npos && include < define, std::string(path) + ": includes net_log_repeat.h, then routes XELOGE through it");
    Expect(define != npos && text.rfind("#include ") < define, std::string(path) + ": the routing comes after the last #include");
    for (const char* name : {"XELOGE", "XELOGW", "XELOGI", "XELOGNET"}) {
      const size_t at = text.find(std::string("#define ") + name + "(...)");
      Expect(at != npos && text.substr(at, 160).find("XE_NET_LOG_COLLAPSED(") != npos,
             std::string(path) + ": " + name + " goes through XE_NET_LOG_COLLAPSED");
    }
    const char* flood = Has(std::string(path), "xam_net") ? "XELOGE(\"NetDll_WSAGetLastError: {}\", last_error);"
                                                           : "XELOGE(\"Unsupported X_WSA_ERROR: {}\"";
    size_t site = text.find(flood);
    // UCL's core (docs/UCL-CORE.md) turns an unknown error into a guest error without a line.
    const bool no_line = site == npos && Has(std::string(path), "xsocket") &&
                         Has(text, "transport_->") && !Has(text, "Unsupported X_WSA_ERROR: {}");
    if (no_line) site = define;
    Expect(define != npos && (no_line || (site != npos && site > define)), std::string(path) + ": the flooding line is routed through a gate: " + flood);
  }

  const std::string main_cpp = Read("src/canary_game_main.cpp");
  Expect(Has(main_cpp, "#include \"xbox360ps5/log_slot.hpp\""), "canary_game_main.cpp: includes log_slot.hpp");
  Expect(InOrder(main_cpp, {"Stage(\"BOOT restarting the title\");", "xe::ShutdownLogging();", "(fix 266)",
                            "lines_after_close", "Stage(closed);", "sceSystemServiceLoadExec(\"/app0/eboot.bin\""}),
         "canary_game_main.cpp: the restart writes how many lines came after the log's close, before LoadExec");
}

}  // namespace

int main(int argc, char** argv) {
  const bool tree = !(argc > 1 && std::string(argv[1]) == "--no-tree");
  CheckOldWay();
  CheckTakeWaits();
  CheckConcurrentShutdown();
  CheckGate();
  if (tree) CheckTree();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-log-shutdown: all passed\n");
  return 0;
}
#endif
