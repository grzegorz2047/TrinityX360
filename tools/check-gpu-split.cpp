// SPDX-License-Identifier: MIT
// Fix 286 (test images only, never in a candidate): the gpu-thread split probe
// (xbox360ps5/gpu_split.hpp). Measure-only; gpu-split.txt switches it on. Checked here:
//  (a) the switch: on/1/off/0, the last wins, comments and CRLF, other words counted; no file is
//      off "from the default (no file)"; the line names the source;
//  (b) dormant by default: On() is false until the refresh stores the switch; the counters move
//      only through the Note functions; Take returns a window and clears it;
//  (c) the hand-off ring: the previous submission's state per submission, done or running;
//  (d) the lines: known windows give the numbers they must (rates, averages, maxima), three lines;
//  (e) threads: the GPU thread, the worker and the presenter noting at once lose nothing, maxima
//      hold;
//  (f) the self-test: ns per call from the callables, its line;
//  (g) the tree: every measuring place is behind the switch (one branch when off: every probe
//      call sits in `if (gs_on)`, `gs_on ? ... : 0` or after `if (...gpu_split::On())`), in the
//      hand-off, the worker, the draw prologue, EndSubmission and the presenter; the switch is
//      stored in one place (the refresh, at a submission's end); fix 134's counters unchanged.
// Fix 286b (the same probe, test images only): rdtsc times, the queue lock by place. Checked:
//  (h) the clock: calibrated against steady_clock, Now() then reads rdtsc and agrees with it;
//  (i) the places: SiteScope sets and restores this thread's place only while on;
//  (j) the lock: LockMark (as VulkanDevice::Queue::Acquisition uses it) notes the wait, the
//      holder when the wait began (another place, the same thread's outer hold, or nobody) and
//      the hold, from real threads on a real recursive mutex; a moved mark notes once;
//  (k) AcquireFenceAndSubmit's split by place; the worker's previous job at its submit: done,
//      running, none, and a fence already given back counts as done whatever its status says;
//      only the tracked timeline's given-back fences count, and only forward;
//  (l) the three lines for a known window;
//  (m) the tree: the lock's wait and hold around lock() in Acquisition, the mark after the lock;
//      the timeline's split and given-back fences behind the switch; the worker reads its
//      previous job's fence after the lock and before vkQueueSubmit; each place has its
//      SiteScope; the refresh calibrates before the switch is stored and writes the lines.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 286, but fails when SOURCES.json lists it (286b likewise).
#undef NDEBUG
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/gpu_split.hpp")
#include "xbox360ps5/gpu_split.hpp"
#endif

#if defined(XBOX360PS5_FIX286_GPU_SPLIT)
#define HAVE_FIX286 1
#else
#define HAVE_FIX286 0
#endif
#if defined(XBOX360PS5_FIX286B_GPU_SPLIT_LOCKS)
#define HAVE_FIX286B 1
#else
#define HAVE_FIX286B 0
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
  std::string out;
  for (char c : s.str())
    if (c != '\r') out += c;
  return out;
}

#if HAVE_FIX286
namespace gs = xbox360ps5::gpu_split;

gs::Settings P(const char* t) { return gs::Parse(t, std::strlen(t)); }

void CheckSwitch() {
  Expect(!P("").on && P("").not_understood == 0, "(a) empty: off");
  Expect(P("on").on && P("1").on && P(" on\r\n").on, "(a) on, 1, CRLF");
  Expect(!P("on off").on && P("off on").on && !P("1 0").on, "(a) the last wins");
  Expect(!P("# on\n").on && P("off # comment\non\n").on, "(a) comments");
  Expect(P("on fast 7").not_understood == 2 && P("on fast 7").on, "(a) other words counted");
  std::string from;
  const gs::Settings none = gs::LoadSwitch("no/such/dir/gpu-split.txt", &from);
  Expect(!none.on && from == "the default (no file)", "(a) no file: off");
  Expect(gs::Describe(P("on"), "/x/gpu-split.txt") ==
             "GPU-thread split probe (fix 286, test only): on (a line every 30 s); 0 words not "
             "understood; from /x/gpu-split.txt",
         "(a) the switch line");
  Expect(gs::Describe(none, from).find("off; 0 words not understood; from the default (no file)") !=
             std::string::npos,
         "(a) the line without a file");
  Expect(P("on") == P("1") && P("on") != P("off"), "(a) settings compare");
}

void CheckDormant() {
  Expect(!gs::On(), "(b) off until the refresh stores the switch");
  const gs::Snapshot z = gs::Take();
  Expect(z.handoffs == 0 && z.draws_pending == 0 && z.presents == 0 && z.worker_submits[0] == 0,
         "(b) nothing counted while nothing noted");
  gs::NoteDraw(true);
  gs::NoteDraw(false);
  gs::NoteRoom(5000, false);
  gs::NoteRoom(7000000, true);
  gs::NoteKeptSubmit(gs::kSwap, 3000000);
  gs::NoteKeptSubmit(gs::kSync, 1000000);
  gs::NoteHandOff(41, true);
  gs::NoteWorkerSubmit(41, 100, 200000);
  gs::NoteHandOff(42, false);
  gs::NoteWorkerSubmit(42, 300, 9000000);
  gs::NotePresent(400, 500000);
  gs::NotePaintSubmit(600000);
  const gs::Snapshot s = gs::Take();
  Expect(s.draws_pending == 2 && s.draws_clock == 1, "(b) draws");
  Expect(s.enqueue_ns == 7005000 && s.room_waits == 1 && s.room_wait_ns == 7000000 &&
             s.room_wait_max_ns == 7000000,
         "(b) the enqueue and its room waits");
  Expect(s.submits[gs::kSwap] == 1 && s.submit_ns[gs::kSwap] == 3000000 &&
             s.submits[gs::kSync] == 1 && s.submit_max_ns[gs::kSync] == 1000000,
         "(b) submissions kept off the worker");
  Expect(s.worker_submits[gs::kPrevDone] == 1 && s.worker_submit_ns[gs::kPrevDone] == 200000 &&
             s.worker_submits[gs::kPrevRunning] == 1 &&
             s.worker_submit_max_ns[gs::kPrevRunning] == 9000000 && s.worker_lock_ns == 400 &&
             s.worker_lock_max_ns == 300,
         "(b) the worker, split by the previous submission");
  Expect(s.presents == 1 && s.present_lock_ns == 400 && s.present_ns == 500000 &&
             s.paint_submits == 1 && s.paint_submit_max_ns == 600000,
         "(b) the presenter");
  const gs::Snapshot after = gs::Take();
  Expect(after.draws_pending == 0 && after.enqueue_ns == 0 && after.room_wait_max_ns == 0 &&
             after.worker_submit_max_ns[1] == 0,
         "(b) Take clears the window");
  Expect(!gs::On(), "(b) still off: the Note functions never switch it on");
}

void CheckRing() {
  gs::NoteHandOff(1000, true);
  gs::NoteHandOff(1001, false);
  Expect(gs::PrevAt(1000) == gs::kPrevDone && gs::PrevAt(1001) == gs::kPrevRunning,
         "(c) the state per submission");
  gs::NoteHandOff(1000 + gs::kRing, false);
  Expect(gs::PrevAt(1000) == gs::kPrevRunning, "(c) a ring of kRing submissions");
  Expect(gs::kRing >= 64, "(c) the ring outlasts the worker's queue (3 command buffers)");
}

void CheckLines() {
  gs::Counters c;
  for (int i = 0; i < 300; ++i) {  // 30 s: 10 hand-offs/s
    gs::Add(c.handoffs, 1);
    gs::Add(c.handoff_ns, 2000000);
    gs::Add(c.fence_ns, 100000);
    gs::Add(c.enqueue_ns, 1500000);
  }
  for (int i = 0; i < 30; ++i) {  // one room wait a second, 10 ms each
    gs::Add(c.room_waits, 1);
    gs::Add(c.room_wait_ns, 10000000);
  }
  gs::Max(c.room_wait_max_ns, 12000000);
  gs::Max(c.room_wait_max_ns, 3000000);
  for (int i = 0; i < 900; ++i) {  // 30 swaps a second, 20 ms each
    gs::Add(c.submits[gs::kSwap], 1);
    gs::Add(c.submit_ns[gs::kSwap], 20000000 / 30);
  }
  gs::Add(c.draws_pending, 5400 * 30 * 30);
  gs::Add(c.draws_clock, 1000 * 30);
  const std::array<std::string, 3> l = gs::SummaryLines(gs::Take(c), 30.0);
  Expect(l[0].find("last 30 s, GPU thread: 10.0 hand-offs/s, 20.00 ms/s in all: fence 1.00, "
                   "timestamps 0.00, enqueue 15.00 ms/s (1.0 room waits/s, 10.00 ms each, max "
                   "12.00)") != std::string::npos,
         "(d) the GPU thread's line: " + l[0]);
  Expect(l[1].find("swap 30.0/s: drain 0.00 ms/s, submit 20.00 ms/s (0.67 ms each, max 0.00)") !=
             std::string::npos,
         "(d) the kept line: " + l[1]);
  Expect(l[2].find("draws with a memexport batch pending 162000/s, 1000/s read the clock") !=
             std::string::npos,
         "(d) the draws: " + l[2]);
  Expect(l[2].find("after a completed previous 0.0/s, 0.000 ms each") != std::string::npos,
         "(d) no division by zero");
  Expect(c.handoffs.load() == 0 && c.draws_pending.load() == 0, "(d) Take cleared the counters");
}

void CheckThreads() {
  gs::Take();
  constexpr int kEach = 200000;
  std::thread gpu([] {
    for (int i = 0; i < kEach; ++i) {
      gs::NoteRoom(10, (i & 7) == 0);
      gs::NoteDraw(i & 1);
    }
  });
  std::thread worker([] {
    for (int i = 0; i < kEach; ++i) gs::NoteWorkerSubmit(uint64_t(i), 1, uint64_t(i % 1000));
  });
  std::thread presenter([] {
    for (int i = 0; i < kEach; ++i) gs::NotePresent(2, uint64_t(i == 777 ? 99999 : 3));
  });
  gpu.join();
  worker.join();
  presenter.join();
  const gs::Snapshot s = gs::Take();
  Expect(s.enqueue_ns == 10ull * kEach && s.room_waits == kEach / 8 && s.draws_pending == kEach &&
             s.draws_clock == kEach / 2,
         "(e) the GPU thread's counts");
  Expect(s.worker_submits[0] + s.worker_submits[1] == kEach && s.worker_lock_ns == kEach &&
             std::max(s.worker_submit_max_ns[0], s.worker_submit_max_ns[1]) == 999,
         "(e) the worker's counts and maximum");
  Expect(s.presents == kEach && s.present_lock_ns == 2ull * kEach && s.present_lock_max_ns == 2,
         "(e) the presenter's counts");
}

void CheckSelfTest() {
  uint64_t n = 0;
  const double per = gs::NsPerCall([&] { return ++n; }, 10000);
  Expect(n == 10000 && per >= 0.0 && std::isfinite(per), "(f) n calls, a finite cost");
  Expect(gs::NsPerCall([] { return 1; }, 0) == 0.0, "(f) no calls: 0");
  Expect(gs::SelfTestLine(1012.5, 9.25, 3.0, 10000) ==
             "GPU-thread split (fix 286) self-test, 10000 calls each: steady_clock::now 1012.5 ns, "
             "rdtsc 9.2 ns, pthread_self 3.0 ns per call" ||
             gs::SelfTestLine(1012.5, 9.25, 3.0, 10000) ==
                 "GPU-thread split (fix 286) self-test, 10000 calls each: steady_clock::now 1012.5 "
                 "ns, rdtsc 9.3 ns, pthread_self 3.0 ns per call",
         "(f) the self-test line");
}

std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(g) " + what + ": missing or out of order: " + p);
      return;
    }
    at = next + p.size();
  }
}

// Every line that calls into the probe is behind the switch: the switch's own reading, a
// `gs_on ? ... : 0`, or inside a block opened by `if (gs_on)` / `if (...gpu_split::On())`.
// Returns the number of probe lines seen.
int Guarded(const std::string& body, const std::string& where) {
  std::istringstream lines(body);
  std::string line;
  int depth = 0, guarded_at = -1, seen = 0;
  while (std::getline(lines, line)) {
    std::string code = line;
    const size_t comment = code.find("//");
    if (comment != std::string::npos) code.resize(comment);
    const bool opens_guard =
        (code.find("if (gs_on)") != std::string::npos ||
         code.find("if (gs_on && ") != std::string::npos ||
         code.find("if (xbox360ps5::gpu_split::On())") != std::string::npos) &&
        code.find('{') != std::string::npos;
    const bool uses = code.find("gpu_split::") != std::string::npos ||
                      code.find("gs::") != std::string::npos;
    if (uses && !opens_guard) {
      ++seen;
      const bool ok = guarded_at >= 0 || code.find("gs_on ?") != std::string::npos ||
                      code.find("= gs::On();") != std::string::npos ||
                      code.find("= xbox360ps5::gpu_split::On();") != std::string::npos ||
                      code.find("namespace gs = xbox360ps5::gpu_split;") != std::string::npos ||
                      code.find("gpu_split::SiteScope gs_site(") != std::string::npos ||  // 286b
                      code.find("gpu_split::AtSubmit gs_at_submit =") != std::string::npos ||
                      (code.find("gs::") == std::string::npos &&
                       code.find("gpu_split::k") != std::string::npos);  // a constant
      Expect(ok, "(g) " + where + ": a probe call outside the switch: " + line);
    }
    if (opens_guard && guarded_at < 0) guarded_at = depth;
    for (char ch : code) {
      if (ch == '{') ++depth;
      if (ch == '}') --depth;
    }
    if (guarded_at >= 0 && depth <= guarded_at) guarded_at = -1;
  }
  return seen;
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string pr = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_presenter.cc");
  Expect(!vk.empty() && !pr.empty(), "(g) the tree's command processor and presenter");
  const std::string hand = Body(vk, "bool VulkanCommandProcessor::HandOffSubmission() {");
  InOrder(hand,
          {"const bool gs_on = gs::On();", "AcquireFenceForSubmission(&fence_result);",
           "gs::Add(gs::g.fence_ns,", "FrameCostReadCompleted();", "gs::g.timestamps_ns",
           "gs::NoteHandOff(job.submission, GetCompletedSubmission() + 1 >= job.submission);",
           "const bool room_waited = async_worker_->Enqueue(std::move(job));",
           "if (room_waited) {", "frame_cost::async_room_waits.fetch_add(1",
           "gs::NoteRoom(gs_end - gs_enqueue_start, room_waited);", "return true;"},
          "the hand-off's parts; fix 134's room-wait counter unchanged");
  const std::string worker = Body(vk, "void VulkanCommandProcessor::RunAsyncSubmitJob(");
  InOrder(worker,
          {"const bool gs_on = xbox360ps5::gpu_split::On();", "AcquireQueue(", "gs_submit_start",
           "dfn.vkQueueSubmit(", "gpu_split::NoteWorkerSubmit(job.submission,"},
          "the worker: the queue lock and vkQueueSubmit apart");
  const std::string kick = Body(vk, "void VulkanCommandProcessor::MemexportBatchBeforeDraw(");
  InOrder(kick, {"if (xbox360ps5::gpu_split::On()) {", "gpu_split::NoteDraw(now_read);",
                 "mb::KickGateStep("},
          "the draw prologue counts after fix 285's reading");
  const std::string end = Body(vk, "bool VulkanCommandProcessor::EndSubmission(bool is_swap) {");
  InOrder(end,
          {"DrawMemoRefresh();", "GpuSplitRefresh();  // fix 286", "kSubmitSparse);",
           "const bool gs_on = xbox360ps5::gpu_split::On();", "g.before_ns",
           "if (async_hand_off) {", "HandOffSubmission()",
           "DrainAsyncSubmit(is_swap ? async_submit::kDrainSwap : async_submit::kDrainSync);",
           "g.drain_ns[kind]", "gs_submit_start = gs_on ?",
           "completion_timeline_.AcquireFenceAndSubmit(", "kSubmitQueue);",
           "gpu_split::NoteKeptSubmit("},
          "EndSubmission: before the hand-off, the drain, the kept submit");
  const std::string refresh = Body(vk, "void GpuSplitRefresh() {");
  InOrder(refresh,
          {"std::chrono::seconds(1)", "gs::LoadSwitch(XBOX360PS5_DATA_ROOT \"/gpu-split.txt\", &from);",
           "gs::Describe(next, from)", "gs::Take();", "if (settings.on && !self_tested) {",
           "gs::NsPerCall(", "frame_cost::NowNs()", "frame_cost::Ticks()", "pthread_self()",
           "gs::SelfTestLine(", "gs::g_on.store(settings.on", "window >= 30.0",
           "gs::SummaryLines(gs::Take(), window)"},
          "the refresh: the switch once a second, the self-test once, the lines every 30 s");
  size_t stores = 0;
  for (const std::string* text : {&vk, &pr}) {
    for (size_t at = text->find("g_on.store("); at != std::string::npos;
         at = text->find("g_on.store(", at + 1))
      ++stores;
  }
  Expect(stores == 1, "(g) the switch is stored in one place");
  const int sites = Guarded(hand, "the hand-off") + Guarded(worker, "the worker") +
                    Guarded(kick, "the draw prologue") + Guarded(end, "EndSubmission") +
                    Guarded(pr, "the presenter");
  Expect(sites >= 20, "(g) the probe's places found (" + std::to_string(sites) + ")");
  InOrder(pr,
          {"#include \"xbox360ps5/gpu_split.hpp\"", "#define XBOX360PS5_GPU_SPLIT 1",
           "paint_context_.completion_timeline.AcquireFenceAndSubmit(",
           "gpu_split::NotePaintSubmit(", "AcquireQueue(paint_context_.present_queue_family, 0);",
           "gs_present_start", "dfn.vkQueuePresentKHR", "gpu_split::NotePresent("},
          "the presenter: its submit, its queue lock and the present");
}

#if HAVE_FIX286B
// ---- Fix 286b ----

void Busy(uint64_t ns) {
  const uint64_t until = gs::ClockNs() + ns;
  while (gs::ClockNs() < until) {
  }
}

void CheckClock() {
  const double f = gs::Calibrate();
  Expect(f > 0.01 && f < 10.0, "(h) calibrated: " + std::to_string(f) + " ns per tick");
  Expect(gs::g_ns_per_tick.load() == f, "(h) Now() reads rdtsc from here on");
  const uint64_t c0 = gs::ClockNs(), n0 = gs::Now();
  Busy(20000000);
  const uint64_t c1 = gs::ClockNs(), n1 = gs::Now();
  const double ratio = double(n1 - n0) / double(c1 - c0);
  Expect(ratio > 0.95 && ratio < 1.05, "(h) rdtsc's ns agree with steady_clock's: " + std::to_string(ratio));
  Expect(gs::CalibrationLine(0.25) ==
             "GPU-thread split (fix 286b): its times from rdtsc at 4.0000 GHz (calibrated over 2 ms "
             "against steady_clock)",
         "(h) the calibration line");
}

void CheckSites() {
  gs::g_on.store(false);
  {
    gs::SiteScope off(gs::kSitePaint);
    Expect(gs::t_site == gs::kSiteOther, "(i) off: the place is not set");
  }
  gs::g_on.store(true);
  {
    gs::SiteScope outer(gs::kSiteSwap);
    Expect(gs::t_site == gs::kSiteSwap, "(i) on: the place set");
    {
      gs::SiteScope inner(gs::kSiteRefresher);
      Expect(gs::t_site == gs::kSiteRefresher, "(i) an inner place");
    }
    Expect(gs::t_site == gs::kSiteSwap, "(i) the outer place restored");
  }
  Expect(gs::t_site == gs::kSiteOther, "(i) none after the scopes");
  Expect(std::string(gs::SiteName(gs::kSiteUiFence)) == "UI fence" &&
             std::string(gs::SiteName(gs::kHolderFree)) == "free" &&
             std::string(gs::SiteName(gs::kSiteSync)) == "synchronous",
         "(i) the places' names");
}

// As VulkanDevice::Queue::Acquisition does it.
struct FakeAcquisition {
  explicit FakeAcquisition(std::recursive_mutex& m) : lock_(m, std::defer_lock) {
    if (gs::On()) {
      mark_.Begin();
      lock_.lock();
      mark_.Locked();
      return;
    }
    lock_.lock();
  }
  std::unique_lock<std::recursive_mutex> lock_;
  gs::LockMark mark_;
};

void CheckLock() {
  gs::g_on.store(true);
  gs::TakeB();
  std::recursive_mutex queue;
  std::atomic<int> stage{0};
  std::thread painter([&] {
    gs::SiteScope site(gs::kSitePaint);
    FakeAcquisition hold(queue);
    stage.store(1);
    Busy(30000000);  // holds it 30 ms
  });
  while (stage.load() != 1) {
  }
  Busy(2000000);
  {
    gs::SiteScope site(gs::kSiteWorker);
    FakeAcquisition wait(queue);  // waits ~28 ms for the painter
    {
      FakeAcquisition again(queue);  // recursive: the holder is this thread's own place
    }
    Busy(1000000);
  }
  painter.join();
  Expect(gs::g_holder.load() == gs::kHolderFree, "(j) nobody holds it afterwards");
  const gs::SnapshotB d = gs::TakeB();
  const double waited = double(d.wait_by_holder_ns[gs::kSiteWorker][gs::kSitePaint]) / 1e6;
  Expect(waited > 20 && waited < 40, "(j) the worker waited for the paint: " + std::to_string(waited) + " ms");
  Expect(d.wait_by_holder_ns[gs::kSitePaint][gs::kHolderFree] == d.wait_ns[gs::kSitePaint],
         "(j) the paint found it free");
  Expect(d.acquisitions[gs::kSiteWorker] == 2 && d.acquisitions[gs::kSitePaint] == 1,
         "(j) acquisitions by place (the recursive one too)");
  Expect(d.wait_by_holder_ns[gs::kSiteWorker][gs::kSiteWorker] < 1000000,
         "(j) the recursive acquisition: its own place held it, no wait");
  const double held_paint = double(d.hold_ns[gs::kSitePaint]) / 1e6;
  const double held_worker = double(d.hold_max_ns[gs::kSiteWorker]) / 1e6;
  Expect(held_paint > 25 && held_paint < 45, "(j) the paint held it 30 ms: " + std::to_string(held_paint));
  Expect(held_worker > 0.5 && held_worker < 10, "(j) the worker held it ~1 ms: " + std::to_string(held_worker));
  // Off: nothing noted.
  gs::g_on.store(false);
  {
    FakeAcquisition quiet(queue);
  }
  const gs::SnapshotB none = gs::TakeB();
  uint64_t total = 0;
  for (uint32_t i = 0; i < gs::kSites; ++i) total += none.acquisitions[i] + none.hold_ns[i];
  Expect(total == 0, "(j) off: nothing noted");
  // A moved mark notes once.
  gs::g_on.store(true);
  {
    gs::LockMark a;
    a.Begin();
    a.Locked();
    gs::LockMark b(std::move(a));
  }
  const gs::SnapshotB moved = gs::TakeB();
  uint64_t holds = 0;
  for (uint32_t i = 0; i < gs::kSites; ++i) holds += moved.acquisitions[i];
  Expect(holds == 1 && gs::g_holder.load() == gs::kHolderFree, "(j) a moved mark: one acquisition, released once");
  gs::g_on.store(false);
}

void CheckSubmitSplit() {
  gs::g_on.store(true);
  gs::TakeB();
  {
    gs::SiteScope site(gs::kSiteUiFence);
    gs::NoteSubmitSplit(1000, 2000000, 300000);
    gs::NoteSubmitSplit(1000, 0, 500000);
  }
  gs::NoteSubmitSplit(5, 6, 7);  // no place: other
  // The worker's previous job.
  Expect(gs::ClassifyAtSubmit(0, 0, false, 0) == gs::kAtSubmitFirst, "(k) no previous job");
  Expect(gs::ClassifyAtSubmit(10, 5, true, 5) == gs::kAtSubmitDone, "(k) its fence signalled: done");
  Expect(gs::ClassifyAtSubmit(10, 5, false, 5) == gs::kAtSubmitRunning, "(k) not signalled: running");
  Expect(gs::ClassifyAtSubmit(10, 10, false, 10) == gs::kAtSubmitDone,
         "(k) given back before the read (maybe reset since): done");
  Expect(gs::ClassifyAtSubmit(10, 9, false, 11) == gs::kAtSubmitDone,
         "(k) given back during the read: done");
  int tracked = 0;
  gs::g_tracked_timeline.store(&tracked);
  gs::g_freed_upto.store(0);
  int other = 0;
  gs::NoteFreed(&other, 50);
  Expect(gs::g_freed_upto.load() == 0, "(k) another timeline's fences do not count");
  gs::NoteFreed(&tracked, 12);
  gs::NoteFreed(&tracked, 9);
  Expect(gs::g_freed_upto.load() == 12, "(k) only forward");
  gs::NoteWorkerAtSubmit(gs::kAtSubmitDone, 40000);
  gs::NoteWorkerAtSubmit(gs::kAtSubmitRunning, 3000000);
  gs::NoteWorkerAtSubmit(gs::kAtSubmitRunning, 4000000);
  const gs::SnapshotB d = gs::TakeB();
  Expect(d.afs[gs::kSiteUiFence] == 2 && d.afs_lock_ns[gs::kSiteUiFence] == 2000000 &&
             d.afs_submit_max_ns[gs::kSiteUiFence] == 500000 && d.afs[gs::kSiteOther] == 1,
         "(k) the split by place");
  Expect(d.at_submit[gs::kAtSubmitRunning] == 2 && d.at_submit_ns[gs::kAtSubmitRunning] == 7000000 &&
             d.at_submit_max_ns[gs::kAtSubmitRunning] == 4000000 && d.at_submit[gs::kAtSubmitDone] == 1,
         "(k) the worker's submits by its previous job");
  gs::g_tracked_timeline.store(nullptr);
  gs::g_on.store(false);
}

void CheckLinesB() {
  gs::SnapshotB d{};
  d.acquisitions[gs::kSiteWorker] = 300;
  d.hold_ns[gs::kSiteWorker] = 30000000;      // 1 ms/s over 30 s
  d.hold_max_ns[gs::kSiteWorker] = 2500000;
  d.wait_ns[gs::kSiteWorker] = 6000000000;    // 200 ms/s
  d.wait_max_ns[gs::kSiteWorker] = 23000000;
  d.wait_by_holder_ns[gs::kSiteWorker][gs::kSitePaint] = 4500000000;  // 150 ms/s
  d.wait_by_holder_ns[gs::kSiteWorker][gs::kSiteUiFence] = 1500000000;  // 50 ms/s
  d.acquisitions[gs::kSitePaint] = 600;
  d.hold_ns[gs::kSitePaint] = 3000000000;     // 100 ms/s
  d.hold_max_ns[gs::kSitePaint] = 20000000;
  d.afs[gs::kSitePaint] = 600;
  d.afs_fence_ns[gs::kSitePaint] = 3000000;
  d.afs_lock_ns[gs::kSitePaint] = 60000000;
  d.afs_submit_ns[gs::kSitePaint] = 3000000000;
  d.afs_submit_max_ns[gs::kSitePaint] = 20000000;
  d.at_submit[gs::kAtSubmitDone] = 5430;
  d.at_submit_ns[gs::kAtSubmitDone] = 211770000;
  d.at_submit_max_ns[gs::kAtSubmitDone] = 200000;
  d.at_submit[gs::kAtSubmitRunning] = 3090;
  d.at_submit_ns[gs::kAtSubmitRunning] = 9888000000;
  d.at_submit_max_ns[gs::kAtSubmitRunning] = 9000000;
  const auto lines = gs::SummaryLinesB(d, 30.0);
  for (const std::string& line : lines) std::printf("%s\n", line.c_str());
  Expect(lines[0] ==
             "GPU-thread split (fix 286b), queue lock by place, ms/s: worker 10.0/s: held 1.00 "
             "(max 2.50), waited 200.00 (max 23.00); paint 20.0/s: held 100.00 (max 20.00), waited "
             "0.00 (max 0.00)",
         "(l) the lock by place");
  Expect(lines[1] ==
             "GPU-thread split (fix 286b), who held the queue lock while a place waited, ms/s: "
             "worker waited for paint 150.00, UI fence 50.00",
         "(l) who held it");
  Expect(lines[2] ==
             "GPU-thread split (fix 286b), AcquireFenceAndSubmit by place (fence / lock wait / "
             "vkQueueSubmit ms/s, vkQueueSubmit max ms): paint 20.0/s 0.10/2.00/100.00 (max "
             "20.00); the worker's vkQueueSubmit with its previous job completed 181.0/s, 0.039 ms "
             "each (max 0.20), still running 103.0/s, 3.200 ms each (max 9.00), no previous job "
             "0.0/s",
         "(l) the split and the worker's submits");
  const auto empty = gs::SummaryLinesB(gs::SnapshotB{}, 30.0);
  Expect(empty[0].find(" none") != std::string::npos && empty[1].find(" none") != std::string::npos,
         "(l) an empty window");
}

void CheckTreeB() {
  const std::string dev = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_device.h");
  const std::string tl = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_gpu_completion_timeline.cc");
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string pr = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_presenter.cc");
  InOrder(Body(dev, "class Acquisition {"),
          {": lock_(queue.mutex, std::defer_lock), queue_(queue.queue) {",
           "#if defined(XBOX360PS5_FIX286_GPU_SPLIT)", "if (xbox360ps5::gpu_split::On()) {",
           "mark_.Begin();", "lock_.lock();", "mark_.Locked();", "return;", "lock_.lock();",
           "std::unique_lock<std::recursive_mutex> lock_;", "VkQueue queue_;",
           "xbox360ps5::gpu_split::LockMark mark_;"},
          "(m) Acquisition: the wait and the hold around lock(), the mark after the lock");
  InOrder(Body(tl, "VkResult VulkanGPUCompletionTimeline::AcquireFenceAndSubmit("),
          {"const bool gs_on = xbox360ps5::gpu_split::On();", "AcquireFenceForSubmission(",
           "if (gs_on) gs_t1 = xbox360ps5::gpu_split::Now();", "AcquireQueue(queue_family_index",
           "if (gs_on) gs_t2 = xbox360ps5::gpu_split::Now();", "SubmitAndUpdateLost(",
           "if (gs_on) {", "NoteSubmitSplit(gs_t1 - gs_t0, gs_t2 - gs_t1,"},
          "(m) AcquireFenceAndSubmit: the fence, the lock wait, the submit");
  InOrder(Body(tl, "void VulkanGPUCompletionTimeline::UpdateCompletedSubmission() {"),
          {"SetCompletedSubmission(pending_submission_fences_.front().first);",
           "if (xbox360ps5::gpu_split::On()) {", "NoteFreed(this, pending_submission_fences_.front().first);",
           "free_fences_.push_back(pending_submission_fences_.front().second);"},
          "(m) a fence given back after it signalled (polled)");
  InOrder(Body(tl, "void VulkanGPUCompletionTimeline::AwaitSubmissionImpl("),
          {"if (xbox360ps5::gpu_split::On()) {", "NoteFreed(this, std::prev(submission_end_iterator)->first);",
           "free_fences_.push_back(free_fence_iterator->second);"},
          "(m) fences given back after a wait");
  InOrder(Body(vk, "bool VulkanCommandProcessor::HandOffSubmission() {"),
          {"gs::NoteHandOff(", "gs::g_tracked_timeline.store(&completion_timeline_,"},
          "(m) the hand-off names the timeline the worker submits for");
  InOrder(Body(vk, "void VulkanCommandProcessor::RunAsyncSubmitJob("),
          {"gpu_split::SiteScope gs_site(xbox360ps5::gpu_split::kSiteWorker);", "AcquireQueue(",
           "if (gs_on && gs_previous_fence != VK_NULL_HANDLE) {",
           "gs::g_freed_upto.load(std::memory_order_acquire);",
           "dfn.vkGetFenceStatus(device, gs_previous_fence) == VK_SUCCESS;",
           "gs::g_freed_upto.load(std::memory_order_acquire);", "gs::ClassifyAtSubmit(",
           "dfn.vkQueueSubmit(", "NoteWorkerAtSubmit(gs_at_submit, gs_submit_ns);",
           "gs_previous_submission = job.submission;",
           "gs_previous_fence = ok ? job.fence : VK_NULL_HANDLE;"},
          "(m) the worker: its previous job's fence read after the lock, before the submit");
  InOrder(Body(vk, "bool VulkanCommandProcessor::EndSubmission(bool is_swap) {"),
          {"gs_submit_start = gs_on ?", "gpu_split::SiteScope gs_site(",
           "is_swap ? xbox360ps5::gpu_split::kSiteSwap : xbox360ps5::gpu_split::kSiteSync);",
           "completion_timeline_.AcquireFenceAndSubmit("},
          "(m) the kept submits' place");
  InOrder(Body(vk, "void GpuSplitRefresh() {"),
          {"if (next.on && !settings.on) {", "gs::g_ns_per_tick.load(std::memory_order_relaxed) <= 0",
           "gs::CalibrationLine(gs::Calibrate())", "gs::Take();", "gs::TakeB();",
           "gs::g_on.store(settings.on", "gs::SummaryLines(gs::Take(), window)",
           "gs::SummaryLinesB(gs::TakeB(), window)"},
          "(m) the refresh: calibrated before the switch is stored; the lines");
  InOrder(pr,
          {"gpu_split::SiteScope gs_site(xbox360ps5::gpu_split::kSiteRefresher);",
           "guest_output_image_refresher_completion_timeline_.AcquireFenceAndSubmit(",
           "gpu_split::SiteScope gs_site(xbox360ps5::gpu_split::kSitePaint);",
           "paint_context_.completion_timeline.AcquireFenceAndSubmit(",
           "gpu_split::SiteScope gs_site(xbox360ps5::gpu_split::kSiteUiFence);",
           "ui_completion_timeline_.AcquireFenceAndSubmit(",
           "gpu_split::SiteScope gs_site(xbox360ps5::gpu_split::kSitePresent);",
           "AcquireQueue(paint_context_.present_queue_family, 0);", "dfn.vkQueuePresentKHR"},
          "(m) the presenter's places");
}
#endif
#endif

}  // namespace

int main() {
#if HAVE_FIX286
  CheckSwitch();
  CheckDormant();
  CheckRing();
  CheckLines();
  CheckThreads();
  CheckSelfTest();
  CheckTree();
#if HAVE_FIX286B
  CheckClock();
  CheckSites();
  CheckLock();
  CheckSubmitSplit();
  CheckLinesB();
  CheckTreeB();
#else
  if (ReadText("SOURCES.json").find("286b-gpu-split-locks") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 286b but its probe is missing\n");
    return 1;
  }
#endif
  if (failures) {
    std::printf("check-gpu-split: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: gpu-thread split probe (fix 286%s)\n", HAVE_FIX286B ? ", 286b" : "");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("286-gpu-split-probe") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 286 but its probe is missing\n");
    return 1;
  }
  std::printf("check-gpu-split: fix 286 left out, nothing to check\n");
  return 0;
#endif
}
