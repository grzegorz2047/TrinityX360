// SPDX-License-Identifier: MIT
// Fix 273c: the `thread-cpu` probe (xbox360ps5/thread_cpu.hpp, platform/ps5/crash_report.cpp,
// src/canary_game_main.cpp's ThreadCpuSampler).
//  (a) the accounting: CPU time per thread from the deltas of its own clock across rounds (none
//      before its first answer), a thread gone between rounds kept as "(ended)" for its window,
//      names that change, the top 16 by ms/s and the rest counted, idle threads, the process
//      clock's unaccounted rest, skipped rounds and missed answers, the fallback's busy share;
//  (b) one sampler at a time: a blocking sampler (MEASURE's SampleThread) and a try_lock sampler
//      (TrySampleThreadCpu) share the real sample_ticket::Ticket and SamplerMutex against a fake
//      handler thread; every request ends (none waits forever), the try_lock side skips rounds;
//  (c) on a POSIX host, CLOCK_THREAD_CPUTIME_ID read in a SIGUSR2 handler is the signalled
//      thread's own clock (a busy thread's grows, an idle one's does not); skipped on Windows;
//  (d) the tree: the handler reads the clock only for TrySampleThreadCpu and no longer returns
//      after a sample (a merged WHERE request is answered); SampleThread and ProbeThread take the
//      sampler mutex, TrySampleThreadCpu only tries it; main's sampler is declared after the
//      emulator, starts only when the probe is on, pauses around MEASURE and stops before the
//      title restarts; the probe is Intrusive with a default `for`.
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273c, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/thread_cpu.hpp")
#include "xbox360ps5/diag_switch.hpp"
#include "xbox360ps5/sample_ticket.hpp"
#include "xbox360ps5/thread_cpu.hpp"
#define HAVE_FIX273C 1
#else
#define HAVE_FIX273C 0
#endif

#if HAVE_FIX273C && !defined(_WIN32)
#include <pthread.h>
#include <signal.h>
#include <time.h>
#define POSIX_CLOCK_CHECK 1
#else
#define POSIX_CLOCK_CHECK 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) return false;
    at = next + p.size();
  }
  return true;
}
std::string Between(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return std::string();
  const size_t b = text.find(to, a + from.size());
  return b == std::string::npos ? std::string() : text.substr(a, b - a);
}

#if HAVE_FIX273C
namespace tc = xbox360ps5::thread_cpu;
namespace diag = xbox360ps5::diag;

tc::Seen Answer(uint64_t key, const std::string& name, int64_t cpu_ms, int cpu, bool busy = false) {
  tc::Seen s;
  s.key = key;
  s.name = name;
  s.answered = true;
  s.cpu_ns = cpu_ms * 1000000;
  s.cpu = cpu;
  s.busy = busy;
  return s;
}
tc::Seen Missed(uint64_t key, const std::string& name) {
  tc::Seen s;
  s.key = key;
  s.name = name;
  return s;
}

void CheckAccounts() {
  tc::Accounts a;
  // Round 1: baselines only (what a thread did before its first answer is not counted).
  a.Round({Answer(1, "GPU Commands", 5000, 4), Answer(2, "XThread0007 (main)", 9000, 1), Answer(3, "idle one", 10, 2)},
          false, 20000ll * 1000000);
  // Round 2, a second later: GPU 800 ms, main 600 ms, idle 0; a new thread appears (baseline).
  a.Round({Answer(1, "GPU Commands", 5800, 4), Answer(2, "XThread0007 (main)", 9600, 3), Answer(3, "idle one", 10, 2),
           Answer(4, "late", 100, 5)},
          false, 21600ll * 1000000);
  // Round 3: the main thread is renamed, the late one goes (its window share stays), one answer missed.
  a.Round({Answer(1, "GPU Commands", 6600, 4), Answer(2, "main renamed", 10200, 1), Missed(3, "idle one")}, false,
          23300ll * 1000000);
  a.Skipped();
  std::string line = a.Line(2.0, false);
  Expect(Has(line, "Diag thread-cpu over 2.0 s (thread CPU clock, 3 rounds, 1 skipped while MEASURE or another sampler ran):"),
         "(a) the head: window, clock, rounds, skipped: " + line);
  Expect(InOrder(line, {" 'GPU Commands' 800 ms/s cpus 10;", " 'main renamed' 600 ms/s cpus A;"}),
         "(a) per thread ms/s from its clock's deltas, sorted, the newest name, the CPUs seen: " + line);
  Expect(!Has(line, "'late'") && !Has(line, "'idle one'"), "(a) idle and baseline-only threads are not listed: " + line);
  Expect(Has(line, " 3 threads, 1 idle (<1 ms/s), 1 ended, 1 answers missed"), "(a) threads, idle, ended, missed: " + line);
  // Process: 3300 ms over 2 s = 1650 ms/s; sampled 1400 ms/s; unaccounted 250 ms/s.
  Expect(Has(line, "; sampled 1400 ms/s, process 1650 ms/s, unaccounted 250 ms/s"), "(a) the process clock's rest: " + line);
  // The next window: the ended thread is gone, counters start again from the clocks' last values.
  Expect(a.size() == 3, "(a) the ended thread is forgotten after its line");
  a.Round({Answer(1, "GPU Commands", 7600, 4), Answer(2, "main renamed", 10200, 1), Answer(3, "idle one", 10, 2)}, false,
          24300ll * 1000000);
  line = a.Line(1.0, false);
  Expect(Has(line, "(thread CPU clock, 1 rounds):") && Has(line, " 'GPU Commands' 1000 ms/s cpus 10;") &&
             Has(line, " 3 threads, 2 idle (<1 ms/s), 0 ended;") && Has(line, "process 1000 ms/s, unaccounted 0 ms/s"),
         "(a) the second window starts from the last clocks: " + line);

  // A clock that goes back (a new thread at a reused key) is a new baseline, not a negative delta.
  tc::Accounts b;
  b.Round({Answer(9, "reused", 5000, 0)}, false, -1);
  b.Round({Answer(9, "reused", 20, 0)}, false, -1);
  b.Round({Answer(9, "reused", 520, 0)}, false, -1);
  line = b.Line(1.0, false);
  Expect(Has(line, " 'reused' 500 ms/s cpus 1;") && Has(line, "; no process CPU clock"),
         "(a) a clock that went back restarts the baseline; no process clock is said: " + line);

  // More than 16 busy threads: 16 listed, the rest counted with their sum.
  tc::Accounts c;
  std::vector<tc::Seen> first, second;
  for (int i = 0; i < 20; ++i) {
    first.push_back(Answer(100 + i, "t" + std::to_string(i), 0, 0));
    second.push_back(Answer(100 + i, "t" + std::to_string(i), 10 * (i + 1), 0));
  }
  c.Round(first, false, 0);
  c.Round(second, false, 2100ll * 1000000);
  line = c.Line(1.0, false);
  size_t listed = 0;
  for (size_t at = line.find(" ms/s cpus "); at != std::string::npos; at = line.find(" ms/s cpus ", at + 1)) ++listed;
  Expect(listed == tc::kListed && Has(line, " 't19' 200 ms/s") && !Has(line, "'t3'") &&
             Has(line, " 4 more threads 100 ms/s;"),
         "(a) the top 16 named, the rest counted: " + line);

  // Fallback: busy share from where the samples were.
  tc::Accounts d;
  for (int i = 0; i < 10; ++i)
    d.Round({Answer(1, "GPU Commands", -1, 4, i < 8), Answer(2, "waiter", -1, 2, false)}, true, int64_t(i) * 100000000);
  line = d.Line(1.0, true);
  Expect(Has(line, "(samples, no thread CPU clock, 10 rounds):") && Has(line, " 'GPU Commands' busy 80% of 10 samples cpus 10;") &&
             !Has(line, "'waiter'") && Has(line, " 2 threads, 1 idle (never busy), 0 ended; process 900 ms/s"),
         "(a) fallback: busy share, never-busy threads idle, process ms/s without unaccounted: " + line);
  Expect(tc::Busy(true, 0x1234) && tc::Busy(false, 0x40001000) && !tc::Busy(false, 0x50000000) &&
             !tc::Busy(false, 0x7ff0001000ull),
         "(a) busy: title or generated guest code");
  d.Reset();
  Expect(d.size() == 0, "(a) Reset forgets everything");
  Expect(tc::Key(reinterpret_cast<void*>(0x1000), 7) != tc::Key(reinterpret_cast<void*>(0x1000), 8) &&
             tc::Key(reinterpret_cast<void*>(0x1000), 7) != tc::Key(reinterpret_cast<void*>(0x2000), 7),
         "(a) the key tells handle and object apart");
}

// (b) The real ticket and mutex, with crash_report.cpp's request shapes and a fake handler.
xbox360ps5::sample_ticket::Ticket ticket;
std::atomic<bool> handler_run{true};
std::atomic<uint64_t> answers{0};
void FakeHandler(uintptr_t self) {
  // A thread that answers whenever it is asked, with a short delay now and then.
  int n = 0;
  while (handler_run.load()) {
    uint64_t claimed = 0;
    if (ticket.Claim(self, claimed)) {
      if (++n % 7 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
      ticket.Done(claimed);
      answers.fetch_add(1);
    } else {
      std::this_thread::yield();
    }
  }
}
bool Request(uintptr_t target) {
  const uint64_t round = ticket.Ask(target);
  for (int wait = 0; wait < 400 && !ticket.Answered(round); ++wait)
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  return ticket.Finish(round);
}
bool BlockingSample(uintptr_t target) {  // SampleThread
  std::lock_guard<std::mutex> one(xbox360ps5::sample_ticket::SamplerMutex());
  return Request(target);
}
int TrySample(uintptr_t target) {  // TrySampleThreadCpu
  std::unique_lock<std::mutex> one(xbox360ps5::sample_ticket::SamplerMutex(), std::try_to_lock);
  if (!one.owns_lock()) return -1;
  return Request(target) ? 1 : 0;
}

void CheckOneSampler() {
  std::thread h1(FakeHandler, uintptr_t(1)), h2(FakeHandler, uintptr_t(2));
  std::atomic<int> blocking_done{0}, tried{0}, skipped{0}, answered{0};
  const auto started = std::chrono::steady_clock::now();
  std::thread measure([&] {
    for (int i = 0; i < 400; ++i) blocking_done += BlockingSample(uintptr_t(1 + i % 2)) ? 1 : 0;
  });
  std::thread cpu([&] {
    for (int i = 0; i < 400; ++i) {
      const int r = TrySample(uintptr_t(2 - i % 2));
      ++tried;
      if (r < 0) ++skipped;
      if (r > 0) ++answered;
    }
  });
  measure.join();
  cpu.join();
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  handler_run = false;
  h1.join();
  h2.join();
  Expect(blocking_done.load() == 400, "(b) every blocking request was answered (" + std::to_string(blocking_done.load()) + ")");
  Expect(tried.load() == 400 && answered.load() + skipped.load() == 400,
         "(b) every try either was answered or skipped (" + std::to_string(answered.load()) + " answered, " +
             std::to_string(skipped.load()) + " skipped)");
  Expect(seconds < 30.0, "(b) no request waited forever");
  Expect(&xbox360ps5::sample_ticket::SamplerMutex() == &xbox360ps5::sample_ticket::SamplerMutex(),
         "(b) one process-wide mutex");
}

#if POSIX_CLOCK_CHECK
std::atomic<long long> handler_ns{-1};
void ClockHandler(int) {
  struct timespec ts{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) handler_ns.store((long long)ts.tv_sec * 1000000000ll + ts.tv_nsec);
}
long long AskClock(pthread_t thread) {
  handler_ns.store(-1);
  pthread_kill(thread, SIGUSR2);
  for (int i = 0; i < 2000 && handler_ns.load() < 0; ++i) std::this_thread::sleep_for(std::chrono::microseconds(500));
  return handler_ns.load();
}
void CheckSignalClock() {
  struct sigaction action{};
  action.sa_handler = ClockHandler;
  sigemptyset(&action.sa_mask);
  action.sa_flags = SA_RESTART;
  sigaction(SIGUSR2, &action, nullptr);
  std::atomic<bool> run{true};
  std::atomic<unsigned long long> spin{0};
  std::thread busy([&] {
    while (run.load()) spin.fetch_add(1, std::memory_order_relaxed);
  });
  std::thread idle([&] {
    while (run.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const long long busy0 = AskClock(busy.native_handle()), idle0 = AskClock(idle.native_handle());
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const long long busy1 = AskClock(busy.native_handle()), idle1 = AskClock(idle.native_handle());
  run = false;
  busy.join();
  idle.join();
  Expect(busy0 >= 0 && idle0 >= 0 && busy1 >= 0 && idle1 >= 0, "(c) the clock reads in the handler");
  Expect(busy1 - busy0 > 100000000ll, "(c) the busy thread's own clock grew (" + std::to_string(busy1 - busy0) + " ns)");
  Expect(idle1 - idle0 < (busy1 - busy0) / 4, "(c) the idle thread's clock is its own (" + std::to_string(idle1 - idle0) + " ns)");
}
#endif

void CheckTree() {
  const std::string cr = ReadText("platform/ps5/crash_report.cpp");
  const std::string handler = Between(cr, "void Probe(int, siginfo_t*, void* context) {", "\nvoid InstallProbe() {");
  Expect(InOrder(handler, {"if (sample_ticket_.Claim(self, claimed)) {", "out->cpu_ns = -1;",
                           "if (sample_wants_cpu.load(std::memory_order_relaxed)) {", "const int saved_errno = errno;",
                           "clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)", "errno = saved_errno;",
                           "sample_ticket_.Done(claimed);",
                           "if (where_target.load() != self || !where_wanted.exchange(false)) return;"}),
         "(d) the handler reads the thread's clock only when asked, keeps errno, then looks for a WHERE request");
  Expect(!Has(handler, "sample_ticket_.Done(claimed);\n    return;"), "(d) no return right after a sample's answer");
  const std::string sample = Between(cr, "bool SampleThread(void* thread, ThreadSample* out) {", "\nint TrySampleThreadCpu(");
  Expect(InOrder(sample, {"std::lock_guard<std::mutex> one_sampler(sample_ticket::SamplerMutex());", "sample_ticket_.Ask("}),
         "(d) SampleThread takes the sampler mutex before its request");
  const std::string try_cpu = Between(cr, "int TrySampleThreadCpu(void* thread, ThreadSample* out) {", "\nvoid ProbeThread(");
  Expect(InOrder(try_cpu, {"std::unique_lock<std::mutex> one_sampler(sample_ticket::SamplerMutex(), std::try_to_lock);",
                           "if (!one_sampler.owns_lock()) return -1;", "sample_wants_cpu.store(true",
                           "sample_ticket_.Ask(", "sample_ticket_.Finish(round)", "*out = sample_slot;",
                           "sample_wants_cpu.store(false"}),
         "(d) TrySampleThreadCpu only tries the mutex and asks for the clock around its request");
  const std::string probe = Between(cr, "void ProbeThread(void* thread, const char* name) {", "\n}");
  Expect(InOrder(probe, {"std::lock_guard<std::mutex> one_sampler(sample_ticket::SamplerMutex());", "where_wanted = true;"}),
         "(d) ProbeThread takes the sampler mutex before its request");
  // No new import: the clock is clock_gettime, imported already (memory_ps5.cpp).
  Expect(!Has(cr, "pthread_getcpuclockid") && !Has(cr, "getrusage"), "(d) no new import in the sampler");

  const std::string m = ReadText("src/canary_game_main.cpp");
  Expect(InOrder(m, {"xe::Emulator emulator(\"\", storage, saves.root, core_cache);",
                     "ThreadCpuSampler thread_cpu_sampler(emulator);", "BootTiming(\"emulator made\");"}),
         "(d) the sampler is declared right after the emulator (joined before it goes)");
  const std::string poll = Between(m, "  void Poll() {", "\n  }");
  Expect(InOrder(poll, {"if (started_ || !xbox360ps5::diag::Enabled(xbox360ps5::diag::Id::kThreadCpu)) return;",
                        "thread_ = std::thread("}),
         "(d) no sampler thread until the probe is on");
  Expect(InOrder(m, {"thread_cpu_sampler.Pause(true);", "MeasurePerformance(emulator, fps);", "thread_cpu_sampler.Pause(false);"}),
         "(d) rounds are left out while MEASURE runs");
  Expect(InOrder(m, {"if (std::chrono::steady_clock::now() - sample_at >= std::chrono::seconds(1)) {",
                     "thread_cpu_sampler.Poll();"}),
         "(d) the UI loop looks once a second");
  Expect(InOrder(m, {"XELOGI(\"ENGINE RESTART\");", "thread_cpu_sampler.Stop();", "xbox360ps5::diag::Stop();",
                     "sceSystemServiceLoadExec(\"/app0/eboot.bin\", nullptr);"}),
         "(d) the sampler stops before the title restarts");
  const std::string run = Between(m, "  void Run() {", "\n  xe::Emulator& emulator_;");
  Expect(InOrder(run, {"while (Wait(round_ms)) {", "if (!diag::Enabled(diag::Id::kThreadCpu)) {",
                       "GetObjectsByType<xe::kernel::XThread>()", "xbox360ps5::TrySampleThreadCpu(",
                       "accounts.Round(seen, fallback, ReadClock(kProcessClock, nullptr));",
                       "diag::Due(diag::Id::kThreadCpu, window,"}),
         "(d) the sampler: on, XThreads with references held, the clock request, the process clock, the window");
  Expect(Has(run, "if (!thread->thread() || !thread->is_running()) continue;"), "(d) only running threads are signalled");

  const diag::Info& info = diag::kProbes[size_t(diag::Id::kThreadCpu)];
  Expect(std::string(info.name) == "thread-cpu" && info.kind == diag::Kind::kIntrusive && info.for_s == 600 &&
             info.period_s == 10,
         "(d) thread-cpu: Intrusive, period 10 s, off 600 s after the file's time by default");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX273C
  CheckAccounts();
  CheckOneSampler();
#if POSIX_CLOCK_CHECK
  CheckSignalClock();
#else
  std::printf("check-diag-thread-cpu: (c) the signal clock check is skipped on this host\n");
#endif
  if (!ReadText("src/canary_game_main.cpp").empty()) CheckTree();
#else
  if (ReadText("SOURCES.json").find("273c-diag-thread-cpu-heap-map") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273c, but its headers are missing\n");
    return 1;
  }
  std::printf("check-diag-thread-cpu: skipped (fix 273c left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-thread-cpu: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-thread-cpu: all checks passed\n");
  return 0;
}
