// SPDX-License-Identifier: MIT
// Fix 278 (xbox360ps5/memexport_wait_touch.hpp): fix 235's periods are not closed at the sync
// points the guest learns of progress from; the period's pages are read-watched and the first
// access waits for the close. Checked here:
//  (a) memexport-wait-touch.txt: on/off/1/0, exports, lazy, timeout-ms, clamps, comments,
//      CR LF, any case, unknown and malformed words, defaults off; LoadSwitch;
//  (b) which sync points defer (not interrupts, CP reads, resolves, sync readbacks, caps,
//      lifecycle, 278's own closes); the two new close causes and their names;
//  (c) who armed a read watch (fix 277's probes, someone else, both): fix 91 hears exactly what
//      it hears without the probes, the probes hear every page they armed, also shared ones;
//  (d) the gate: no deferral, a GPU-thread touch, a timeout, generation wrap;
//  (e) a model of the GPU thread and two guest threads, driven by a random scheduler through the
//      real BeginDeferral / Touch / Closed: no guest read ever sees bytes older than the last
//      sync point announced to it, in 3000 interleavings. Three broken protocols (no wait,
//      one wait without the second look, arming before the deferral starts) are caught by the
//      same model, which proves it can see a stale read;
//  (f) the same with real threads and the real Touch on a real mutex;
//  (g) the lines word for word;
//  (i) fix 278b: the pass words, the load decoder on real instruction bytes (MOVBE, MOV, MOVZX,
//      MOVSX, MOVSXD; what it refuses), the effective address, the loaded value (swap, zero and
//      sign extension, 16-bit merge), the pass decision, the snapshot's overflow, the limit, the
//      code table and the third line; the model above also lets reads of other data through
//      (and catches a pass that does not know the pending bytes);
//  (j) fix 278c: write-pass and places; the store decoder (the two MOVBE stores Halo: Reach
//      waited on, MOV, MOV m8 with AH-BH, immediates) and what it refuses (lock, xchg, RMW,
//      vector); the bytes a store writes; byte loads; PassWrite against a brute-force reading of
//      the rule in 200000 random cases (a passed store never meets a unit with pending bytes);
//      fix 235's real MergePiece fuzzed 3000 times: it never writes outside its piece;
//  (k) fix 278d: the forms 278c decoded wrongly are refused; only JIT code is decoded, read no
//      further than its function; no wait under a nested global lock; the crash report's step;
//  (l) fix 278d's trail: the line format, a long line cut, zero, the 64 MiB stop, the depth
//      scope; the tree's trail points;
//  (m) fix 278e: page counts per deferral (16 pages), the budgets (page first), the hard cap,
//      the host-fault table and its text; the tree: the early close request, the stat fix,
//      the trail compiled out, DescribeCodeAddress;
//  (n) fix 278f: write-pass all; the decision lets a store into a unit with pending bytes through,
//      never the bytes; fix 235's real MergePiece with that unit dirty and its snapshot from
//      before the store keeps the CPU's bytes and lands the exports, 2000 cases; the tree: the
//      same invalidation before the store, the hazard close in the draw prologue, 235's dirty
//      path from the invalidation callback;
//  (o) fix 278g: `hot wait|pass`; a page over page-limit waits at once (the model runs both);
//  (h) the assembled tree: the dispatch by owner bits, the coverage test in the four views, the
//      sync point deferring after the serve and before the close, the deferral order (start,
//      arm, check), the close releasing waiters only after the merge (and on a failed wait),
//      the hook waiting before fix 277's ring, the serve points, the refresh, the export cap.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 278, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/memexport_wait_touch.hpp") && \
    __has_include("xbox360ps5/memexport_touch_probe.hpp")
#include "xbox360ps5/memexport_touch_probe.hpp"
#include "xbox360ps5/memexport_wait_touch.hpp"
#define HAVE_FIX278 1
#else
#define HAVE_FIX278 0
#endif

namespace {

int failures = 0;
std::string summary;  // what the model and the threads did, for the "ok" line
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

#if HAVE_FIX278
namespace wt = xbox360ps5::wait_on_touch;
namespace mt = xbox360ps5::memexport_touch;
namespace mb = xbox360ps5::memexport_batch;

wt::Settings P(const std::string& t) { return wt::Parse(t.data(), t.size()); }

void CheckParse() {
  const wt::Settings d = P("");
  Expect(!d.on && d.exports == 4096 && d.lazy && d.timeout_ms == 1000 && d.not_understood == 0,
         "(a) defaults: off, exports 4096, lazy on, timeout 1000 ms");
  Expect(P("on").on && P("1").on && P("ON\r\n").on && !P("on off").on && !P("0").on,
         "(a) on/off/1/0, the last wins, any case, CR LF");
  const wt::Settings s = P("on exports 512 lazy off timeout-ms 200 # exports 9\nfast\n");
  Expect(s.on && s.exports == 512 && !s.lazy && s.timeout_ms == 200 && s.not_understood == 1,
         "(a) words, a comment, an unknown word");
  const wt::Settings c = P("on exports 1 timeout-ms 999999");
  Expect(c.exports == 64 && c.timeout_ms == 5000, "(a) clamps: exports >= 64, timeout <= 5000");
  const wt::Settings m = P("on exports x lazy maybe");
  Expect(m.on && m.exports == 4096 && m.lazy && m.not_understood == 4,
         "(a) malformed values keep the defaults and count");
  std::string from;
  Expect(!wt::LoadSwitch("no-such-dir-278/memexport-wait-touch.txt", &from).on &&
             from == "the default (no file)",
         "(a) no file: off");
  const char* path = "check-memexport-wait-touch-278.txt";
  if (FILE* f = std::fopen(path, "wb")) {
    std::fputs("on\r\nexports 1024\r\n", f);
    std::fclose(f);
    const wt::Settings r = wt::LoadSwitch(path, &from);
    Expect(r.on && r.exports == 1024 && from == path, "(a) the file is read");
    std::remove(path);
  }
}

void CheckCauses() {
  const uint32_t yes[] = {mb::kCpWrite, mb::kScratch,  mb::kEventExt,  mb::kCoher, mb::kSwap,
                          mb::kRingPart, mb::kIdle,    mb::kGuestWait, mb::kZpd};
  const uint32_t no[] = {mb::kInterrupt,    mb::kCpRead,         mb::kResolve,
                         mb::kSyncReadback, mb::kPreflightCpu,   mb::kPreflightIndex,
                         mb::kPreflightCap, mb::kLifecycle,      mb::kTouch,
                         mb::kGpuDone};
  for (uint32_t c : yes) Expect(wt::Deferrable(c), std::string("(b) defers: ") + mb::CauseName(c));
  for (uint32_t c : no) {
    Expect(!wt::Deferrable(c), std::string("(b) closes: ") + mb::CauseName(c));
  }
  Expect(std::string(mb::CauseName(mb::kTouch)) == "touches" &&
             std::string(mb::CauseName(mb::kGpuDone)) == "GPU done" &&
             mb::kGpuDone + 1 == mb::kCauseCount,
         "(b) the two new causes are named and last");
}

// Pages armed by fix 91 and by the probes in every order; a fault on each.
void CheckOwners() {
  struct Pages {
    std::vector<uint64_t> read = std::vector<uint64_t>(2, 0), probe = std::vector<uint64_t>(2, 0),
                          other = std::vector<uint64_t>(2, 0);
    void Arm(uint32_t page, bool by_probe) {
      const uint64_t bit = uint64_t(1) << (page & 63);
      uint64_t& r = read[page >> 6];
      uint64_t& p = probe[page >> 6];
      uint64_t& o = other[page >> 6];
      const mt::ArmedBits b = mt::BitsAfterArm((r & bit) != 0, (p & bit) != 0, (o & bit) != 0,
                                               by_probe);
      p = (p & ~bit) | (b.probe ? bit : 0);
      o = (o & ~bit) | (b.other ? bit : 0);
      r |= bit;
    }
    mt::Dispatch Fault(uint32_t page) {
      const mt::Owners ow = mt::Ownership2([&](uint32_t b) { return read[b]; },
                                           [&](uint32_t b) { return probe[b]; },
                                           [&](uint32_t b) { return other[b]; }, page, page);
      read[page >> 6] &= ~(uint64_t(1) << (page & 63));
      return mt::WhoHears(ow, true);
    }
  };
  Pages without, with;
  // Fix 91 arms 3, 70 and 100 (100 also before the bits existed: read only).
  without.Arm(3, false);
  without.Arm(70, false);
  without.read[1] |= uint64_t(1) << (100 - 64);
  with.read[1] |= uint64_t(1) << (100 - 64);
  with.Arm(3, false);
  with.Arm(3, true);
  with.Arm(5, true);
  with.Arm(70, true);
  with.Arm(70, false);
  with.Arm(90, true);
  with.Arm(100, true);
  const uint32_t pages[] = {3, 5, 70, 90, 100, 110};
  for (const uint32_t page : pages) {
    const mt::Dispatch a = without.Fault(page);
    const mt::Dispatch b = with.Fault(page);
    Expect(a.others == b.others,
           "(c) fix 91 hears page " + std::to_string(page) + " exactly as without the probes");
    const bool probe_armed = page == 3 || page == 5 || page == 70 || page == 90 || page == 100;
    Expect(b.probe == probe_armed,
           "(c) the probes hear page " + std::to_string(page) + " iff they armed it");
  }
  // A one-shot watch, armed again by the probe alone after it fired: the probe's alone.
  Pages again;
  again.Arm(7, false);
  again.Fault(7);
  again.Arm(7, true);
  const mt::Dispatch d = again.Fault(7);
  Expect(!d.others && d.probe, "(c) a fired watch forgets its old owner");
}

void CheckGate() {
  wt::Gate g;
  int unlocks = 0, locks = 0;
  uint64_t clock = 0;
  auto unlock = [&] { ++unlocks; };
  auto lock = [&] { ++locks; };
  auto now = [&] { return clock; };
  auto pause = [&](uint32_t) { clock += 1000; };
  Expect(wt::Touch(g, false, 1000000, unlock, lock, now, pause) == wt::TouchResult::kNotDeferred &&
             unlocks == 0,
         "(d) no deferral: no wait, the lock kept");
  wt::BeginDeferral(g);
  Expect(g.deferred && g.defer_gen == 1, "(d) a deferral starts");
  wt::BeginDeferral(g);
  Expect(g.defer_gen == 1, "(d) the same deferral at the next sync point");
  g.closing = true;
  Expect(wt::Touch(g, true, 1000000, unlock, lock, now, pause) == wt::TouchResult::kNotDeferred &&
             !g.latch && g.gpu_thread_touches == 0,
         "(d) the GPU thread's own triggers while it closes the period are fine");
  g.closing = false;
  Expect(wt::Touch(g, true, 1000000, unlock, lock, now, pause) == wt::TouchResult::kGpuThread &&
             g.latch && g.request && g.gpu_thread_touches == 1 && unlocks == 0,
         "(d) the GPU thread cannot wait for itself: 278 latches off, a close is asked for");
  g.latch = false;
  Expect(wt::Touch(g, false, 50000, unlock, lock, now, pause) == wt::TouchResult::kTimedOut &&
             g.latch && g.timeouts == 1 && unlocks == 1 && locks == 1,
         "(d) a waiter gives up after the timeout, the lock taken again, 278 latched off");
  g.closing = true;
  wt::Closed(g);
  Expect(!g.deferred && g.closed_gen == 1 && !g.request && !g.closing, "(d) the close releases");
  Expect(wt::GenReached(5, 5) && wt::GenReached(6, 5) && !wt::GenReached(4, 5) &&
             wt::GenReached(2, 0xFFFFFFFEu) && !wt::GenReached(0xFFFFFFFEu, 2),
         "(d) generations compare across the wrap");
}

// ---- (e) the model ---------------------------------------------------------------------------
// Two host pages, each with pending exported bytes in its upper half and other data in its lower
// half. gpu: the GPU's copy (version), mem: guest memory, announced: the newest version a sync
// point told the guest of. A guest read of pending bytes must never see mem < announced. Fix
// 278b: a read of the other half while deferred goes through the real PassRead (the watch stays).
enum class Flaw { kNone, kNoWait, kSingleWait, kArmBeforeBegin, kPassInside };

struct Model {
  Flaw flaw = Flaw::kNone;
  std::mt19937 rng;
  wt::Gate gate;
  bool locked = false;  // the global lock, held by a thread inside its hook
  bool watched[2] = {false, false};
  uint32_t gpu = 0, mem = 0, announced = 0;
  bool pending = false;
  int gpu_step = 0;  // a deferral in progress: 1 start, 2 arm, 3 announce
  bool gpu_was = false;
  uint32_t sync_version = 0;
  uint64_t clock = 0;
  uint64_t stale = 0, reads = 0, waits = 0, rounds_seen = 0, closes = 0, deferrals = 0;
  int depth = 0;  // the pause callback runs other actors; no nesting of waits
  enum State { kIdle, kRetry } state[2] = {kIdle, kIdle};
  int page_of[2] = {0, 0};
  bool inside_of[2] = {true, true};
  uint32_t limit = 512;
  uint64_t passed = 0, budget = 0, outside_reads = 0, hot = 0;
  bool hot_wait = false;  // fix 278g: half the runs
  wt::Snapshot snapshot;

  explicit Model(uint32_t seed, Flaw f) : flaw(f), rng(seed) {
    limit = R(3) ? 64 : 0;  // fix 278e: 0 is `pass off`, which waits (the budget only asks)
    hot_wait = R(2) != 0;
  }
  static uint32_t Address(int page, bool inside) {
    return uint32_t(page) * 0x4000u + (inside ? 0x2000u : 0x100u);
  }
  uint32_t R(uint32_t n) { return uint32_t(rng() % n); }

  void Close() {
    mem = gpu;
    pending = false;
    ++closes;
    wt::Closed(gate);
  }
  // One step of the GPU thread.
  void GpuStep() {
    // Steps 1 and 2: start the deferral, then arm (taking the global lock); the broken order
    // arms first.
    if (gpu_step == 1 || gpu_step == 2) {
      const bool arm_now = (gpu_step == 1) == (flaw == Flaw::kArmBeforeBegin);
      if (arm_now) {
        if (locked) return;
        if (!gpu_was) {
          const std::vector<mb::Range> pieces = {{0x2000, 0x2000}, {0x6000, 0x2000}};
          if (flaw == Flaw::kPassInside) {
            snapshot.Publish(std::vector<mb::Range>());  // broken: the pieces are not known
          } else {
            snapshot.Publish(pieces);
          }
          watched[0] = watched[1] = true;
        }
      } else {
        wt::BeginDeferral(gate);
      }
      ++gpu_step;
      return;
    }
    if (gpu_step == 3) {
      announced = sync_version;
      ++deferrals;
      gpu_step = 0;
      return;
    }
    switch (R(6)) {
      case 0:
      case 1:
        ++gpu;  // an export
        pending = true;
        break;
      case 2:  // a deferrable sync point
        if (pending) {
          gpu_was = gate.deferred.load();
          sync_version = gpu;
          gpu_step = 1;
        } else {
          announced = gpu;
        }
        break;
      case 3:  // a closing sync point (an interrupt, a cap)
        if (pending) {
          if (locked) return;
          Close();
        }
        announced = gpu;
        break;
      case 4:  // the serve: a waiter asked
        if (gate.deferred && gate.request) Close();
        break;
      case 5:  // the lazy close (GPU done), now and then
        if (gate.deferred && R(4) == 0) Close();
        break;
    }
  }
  // The other actors while a thread waits.
  void RunOthers(int waiting) {
    ++depth;
    const uint32_t n = 1 + R(8);
    for (uint32_t i = 0; i < n; ++i) {
      if (R(3)) {
        GpuStep();
      } else {
        GuestStep(1 - waiting, true);
      }
    }
    --depth;
  }
  // The hook (lock held): the real Touch, or a broken one.
  void Hook(int t) {
    if (flaw == Flaw::kNoWait) return;
    if (flaw == Flaw::kSingleWait) {
      if (!gate.deferred) return;
      const uint32_t gen = gate.defer_gen;
      gate.request = true;
      locked = false;
      while (!wt::GenReached(gate.closed_gen, gen)) RunOthers(t);
      locked = true;
      ++waits;
      return;
    }
    const uint64_t before = gate.rounds;
    const bool was = gate.deferred;
    wt::Touch(
        gate, false, ~uint64_t(0) >> 1, [&] { locked = false; }, [&] { locked = true; },
        [&] { return clock; },
        [&](uint32_t) {
          ++clock;
          RunOthers(t);
        });
    if (was) ++waits;
    rounds_seen += gate.rounds - before;
  }
  // One step of guest thread t. `nested`: called while the other waits (no wait of its own).
  void GuestStep(int t, bool nested) {
    if (locked) return;  // the global lock is held by the other thread's hook
    if (state[t] == kIdle) {
      page_of[t] = int(R(2));
      inside_of[t] = R(2) != 0;
    }
    const int p = page_of[t];
    if (watched[p]) {
      // Fix 278b: the fault handler offers the read first (the lock held, no wait).
      wt::Pass pass =
          wt::PassRead(gate.deferred, false, true, false, true, Address(p, inside_of[t]), 4,
                       snapshot, gate.deferral_passes, limit);
      if (pass == wt::Pass::kPassed &&
          wt::HotRefuse(hot_wait, wt::NotePage(gate, Address(p, inside_of[t])), 3)) {
        pass = wt::Pass::kHot;  // fix 278g: the page went hot: wait (below) at once
        ++hot;
      }
      if (pass == wt::Pass::kPassed) {
        ++passed;
        ++gate.deferral_passes;
        Read(t);
        return;
      }
      if (pass == wt::Pass::kBudget) ++budget;
      if (nested && gate.deferred) return;  // would wait: not inside another wait
      locked = true;
      Hook(t);
      watched[p] = false;  // TriggerCallbacks clears the one-shot watch after the callbacks
      locked = false;
      state[t] = kRetry;  // the access runs again after the handler returns
      return;
    }
    Read(t);
  }
  void Read(int t) {
    ++reads;
    if (inside_of[t]) {
      if (mem < announced) ++stale;
    } else {
      ++outside_reads;  // other data: not the exports
    }
    state[t] = kIdle;
  }
  void Run(int steps) {
    for (int i = 0; i < steps; ++i) {
      const uint32_t who = R(3);
      if (who == 0) {
        GpuStep();
      } else {
        GuestStep(int(who - 1), false);
      }
    }
  }
};

void CheckModel() {
  uint64_t stale = 0, reads = 0, waits = 0, rounds = 0, deferrals = 0, passed = 0, budget = 0,
           hot = 0;
  for (uint32_t seed = 1; seed <= 3000; ++seed) {
    Model m(seed, Flaw::kNone);
    m.Run(400);
    stale += m.stale;
    reads += m.reads;
    waits += m.waits;
    rounds += m.rounds_seen;
    deferrals += m.deferrals;
    passed += m.passed;
    budget += m.budget;
    hot += m.hot;
  }
  Expect(hot > 1000, "(e) fix 278g: hot pages wait at once in the model too (" +
                         std::to_string(hot) + "), still no stale read");
  Expect(passed > 10000 && budget > 100,
         "(e) fix 278b lets reads of the other data through, and the limit makes some wait "
         "(passed " + std::to_string(passed) + ", over the limit " + std::to_string(budget) + ")");
  Expect(stale == 0, "(e) no stale read in 3000 interleavings (saw " + std::to_string(stale) + ")");
  Expect(reads > 100000 && waits > 1000 && deferrals > 10000,
         "(e) the model reads, defers and waits a lot (reads " + std::to_string(reads) +
             ", waits " + std::to_string(waits) + ", deferrals " + std::to_string(deferrals) + ")");
  Expect(rounds > 0, "(e) some waiters met a newer deferral and waited again (" +
                         std::to_string(rounds) + ")");
  summary += "model: " + std::to_string(reads) + " reads, " + std::to_string(deferrals) +
             " deferrals, " + std::to_string(waits) + " waits, " + std::to_string(rounds) +
             " second looks, " + std::to_string(passed) + " reads let through";
  const Flaw flaws[] = {Flaw::kNoWait, Flaw::kSingleWait, Flaw::kArmBeforeBegin,
                        Flaw::kPassInside};
  const char* names[] = {"no wait", "one wait without the second look",
                         "arming before the deferral starts",
                         "letting reads through without knowing the pending bytes"};
  for (int f = 0; f < 4; ++f) {
    uint64_t bad = 0;
    for (uint32_t seed = 1; seed <= 3000 && !bad; ++seed) {
      Model m(seed, flaws[f]);
      m.Run(400);
      bad += m.stale;
    }
    Expect(bad > 0, std::string("(e) the model catches a broken protocol: ") + names[f]);
  }
}

// ---- (f) real threads ------------------------------------------------------------------------
void CheckThreads() {
  wt::Gate gate;
  std::recursive_mutex lock;
  std::atomic<bool> watched[2];
  watched[0] = false;
  watched[1] = false;
  std::atomic<uint32_t> gpu{0}, mem{0}, announced{0};
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> stale{0}, reads{0}, waits{0};
  std::thread gpu_thread([&] {
    std::mt19937 rng(7);
    bool pending = false;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < end) {
      switch (rng() % 5) {
        case 0:
        case 1:
          gpu.fetch_add(1);
          pending = true;
          break;
        case 2:
          if (pending) {
            const bool was = gate.deferred.load();
            const uint32_t version = gpu.load();
            wt::BeginDeferral(gate);
            {
              std::lock_guard<std::recursive_mutex> g(lock);
              if (!was) {
                watched[0] = true;
                watched[1] = true;
              }
            }
            announced.store(version);
          }
          break;
        case 3:
          if (gate.deferred.load() && gate.request.load()) {
            mem.store(gpu.load(), std::memory_order_release);
            pending = false;
            wt::Closed(gate);
          }
          break;
        case 4:
          if (gate.deferred.load() && rng() % 8 == 0) {
            mem.store(gpu.load(), std::memory_order_release);
            pending = false;
            wt::Closed(gate);
          }
          break;
      }
    }
    // Serve the last waiters.
    stop = true;
    for (int i = 0; i < 1000; ++i) {
      if (gate.deferred.load()) {
        mem.store(gpu.load(), std::memory_order_release);
        wt::Closed(gate);
      }
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
  });
  auto guest = [&](uint32_t seed) {
    std::mt19937 rng(seed);
    while (!stop) {
      const int p = int(rng() % 2);
      for (;;) {
        lock.lock();
        if (watched[p]) {
          const bool was = gate.deferred.load();
          wt::Touch(
              gate, false, 2000000000ull, [&] { lock.unlock(); }, [&] { lock.lock(); },
              [] {
                return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count());
              },
              [](uint32_t) { std::this_thread::yield(); });
          if (was) waits.fetch_add(1);
          watched[p] = false;
          lock.unlock();
          continue;  // the access runs again
        }
        const uint32_t a = announced.load();
        const uint32_t v = mem.load(std::memory_order_acquire);
        lock.unlock();
        reads.fetch_add(1);
        if (v < a) stale.fetch_add(1);
        break;
      }
    }
  };
  std::thread g1(guest, 11), g2(guest, 12);
  gpu_thread.join();
  g1.join();
  g2.join();
  Expect(stale == 0, "(f) real threads: no stale read (saw " + std::to_string(stale.load()) + ")");
  summary += "; threads: " + std::to_string(reads.load()) + " reads, " +
             std::to_string(waits.load()) + " waits";
  Expect(reads > 1000 && waits > 10 && gate.timeouts == 0,
         "(f) real threads read and wait, no waiter gave up (reads " +
             std::to_string(reads.load()) + ", waits " + std::to_string(waits.load()) + ")");
}

void CheckLines() {
  wt::Gate g;
  wt::Window w;
  w.deferred[mb::kCoher] = 1800;
  w.deferred[mb::kCpWrite] = 300;
  w.deferrals = 400;
  w.not_covered = 2;
  w.closes_touch = 50;
  w.closes_lazy = 300;
  w.closes_deferred_other = 50;
  w.other_by_cause[mb::kInterrupt] = 40;
  w.other_by_cause[mb::kPreflightCap] = 10;
  w.arm_ns = 30000000;
  w.arm_calls = 400;
  w.close_wait_ns = 3000000000ull;
  w.closes = 402;
  g.waits = 50;
  g.wait_ns = 100000000;
  g.wait_max_ns = 9000000;
  g.reads = 48;
  g.writes = 2;
  g.by_guest = 50;
  wt::NoteDeferredClose(w, mb::kTouch);
  Expect(w.closes_touch == 51, "(g) a touch close is counted");
  w.closes_touch = 50;
  const std::vector<std::string> l = wt::Lines(w, g, 30.0);
  Expect(l.size() == 2, "(g) two lines");
  if (l.size() == 2) {
    Expect(l[0] ==
               "Memexport wait on touch (fix 278), last 30 s: 2100 sync points did not wait (CP "
               "writes 300, COHER 1800) in 400 periods; not deferred: 2 not watched in full, 0 "
               "user views, 0 after the switch-off; deferred periods closed at a touch 50, GPU "
               "done 300, otherwise 50 (interrupts 40, pre-flight caps 10); arming 1.00 ms/s "
               "(400 calls)",
           "(g) line 1: " + l[0]);
    Expect(l[1] ==
               "Memexport wait on touch (fix 278), last 30 s: touches that waited 50 (inside the "
               "pending bytes 0, outside them on a watched page 0; reads 48, writes 2, not "
               "faults 0; guest 50, host 0), 3.33 ms/s in all, 2.00 ms on "
               "average, 9.00 ms at most, again for a newer deferral 0; gave up 0, GPU-thread "
               "touches 0; the GPU thread waited for the GPU at closes 100.00 ms/s (402 closes)",
           "(g) line 2: " + l[1]);
  }
  Expect(g.waits == 0 && g.wait_ns == 0, "(g) the gate's counters start over");
}

// ---- (i) fix 278b: the words, the decoder, the value, the decision ----------------------------
wt::Load D(std::vector<uint8_t> bytes, bool* ok) {
  bytes.resize(16, 0x90);
  wt::Load l;
  *ok = wt::DecodeLoad(bytes.data(), &l);
  return l;
}

void CheckPass() {
  const wt::Settings d = P("on");
  Expect(d.pass && d.pass_limit == 64 && d.page_limit == 32,
         "(i) reads let through by default; fix 278e: an early close after 64 a deferral or 32 "
         "on one page");
  Expect(P("page-limit 5").page_limit == 5 && P("page-limit 0").page_limit == 1 &&
             P("page-limit 999999").page_limit == 100000,
         "(i) fix 278e: page-limit and its clamps");
  const wt::Settings s = P("on pass off pass-limit 7");
  Expect(!s.pass && s.pass_limit == 7 && s.not_understood == 0, "(i) pass off, pass-limit");
  Expect(P("pass-limit 0").pass_limit == 1 && P("pass-limit 999999").pass_limit == 100000 &&
             P("pass maybe").not_understood == 2,
         "(i) the limit's clamps, a malformed pass word");
  bool ok = false;
  wt::Load l = D({0x0F, 0x38, 0xF0, 0x0C, 0x02}, &ok);  // movbe ecx, [rdx+rax]
  Expect(ok && l.length == 5 && l.size == 4 && l.dest_bits == 32 && l.byte_swap && l.reg == 1 &&
             l.has_base && l.base == 2 && l.has_index && l.index == 0 && l.scale == 1 &&
             l.displacement == 0,
         "(i) movbe ecx, [rdx+rax] (the JIT's 32-bit guest load)");
  l = D({0x44, 0x0F, 0x38, 0xF0, 0x24, 0x02}, &ok);  // movbe r12d, [rdx+rax]
  Expect(ok && l.length == 6 && l.reg == 12 && l.size == 4, "(i) movbe r12d (REX.R)");
  l = D({0x48, 0x0F, 0x38, 0xF0, 0x0C, 0x02}, &ok);
  Expect(ok && l.size == 8 && l.dest_bits == 64, "(i) movbe rcx (REX.W)");
  l = D({0x66, 0x0F, 0x38, 0xF0, 0x0C, 0x02}, &ok);
  Expect(ok && l.size == 2 && l.dest_bits == 16 && l.length == 6, "(i) movbe cx (66)");
  l = D({0x8B, 0x4C, 0x02, 0x10}, &ok);  // mov ecx, [rdx+rax+0x10]
  Expect(ok && l.length == 4 && !l.byte_swap && l.displacement == 0x10, "(i) mov, disp8");
  l = D({0x8B, 0x8C, 0x02, 0x00, 0x01, 0x00, 0x00}, &ok);
  Expect(ok && l.length == 7 && l.displacement == 0x100, "(i) mov, disp32");
  l = D({0x8B, 0x4A, 0xF0}, &ok);  // mov ecx, [rdx-0x10]
  Expect(ok && l.length == 3 && l.has_base && l.base == 2 && !l.has_index &&
             l.displacement == -16,
         "(i) mov, base and a negative disp8, no SIB");
  l = D({0x8B, 0x0C, 0x85, 0x00, 0x10, 0x00, 0x00}, &ok);  // mov ecx, [rax*4+0x1000]
  Expect(ok && l.length == 7 && !l.has_base && l.has_index && l.index == 0 && l.scale == 4 &&
             l.displacement == 0x1000,
         "(i) SIB without a base, scale 4");
  l = D({0x41, 0x8B, 0x0C, 0x24}, &ok);  // mov ecx, [r12]
  Expect(ok && l.has_base && l.base == 12 && !l.has_index && l.length == 4,
         "(i) [r12] (SIB, no index)");
  l = D({0x0F, 0xB6, 0x0C, 0x02}, &ok);
  Expect(ok && l.size == 1 && !l.sign_extend && l.dest_bits == 32, "(i) movzx ecx, byte");
  l = D({0x48, 0x0F, 0xBF, 0x0C, 0x02}, &ok);
  Expect(ok && l.size == 2 && l.sign_extend && l.dest_bits == 64, "(i) movsx rcx, word");
  l = D({0x48, 0x63, 0x0C, 0x02}, &ok);
  Expect(ok && l.size == 4 && l.sign_extend && l.dest_bits == 64, "(i) movsxd rcx, dword");
  const std::vector<std::vector<uint8_t>> rejected = {
      {0x8B, 0x0D, 0, 0, 0, 0},              // RIP-relative
      {0x8B, 0xC8},                          // mov ecx, eax
      {0xC5, 0xFA, 0x6F, 0x04, 0x02},        // vmovdqu
      {0xF0, 0x8B, 0x0C, 0x02},              // lock
      {0x67, 0x8B, 0x0C, 0x02},              // address size
      {0x65, 0x8B, 0x0C, 0x02},              // gs:
      {0x8B, 0x24, 0x02},                    // mov esp, [...]
      {0x89, 0x0C, 0x02},                    // a store
      {0x0F, 0x38, 0xF1, 0x0C, 0x02},        // movbe store
      {0x63, 0x0C, 0x02},                    // movsxd without REX.W
      {0x66, 0x0F, 0xB6, 0x0C, 0x02},        // movzx with 66
  };
  for (size_t i = 0; i < rejected.size(); ++i) {
    D(rejected[i], &ok);
    Expect(!ok, "(i) not decoded: case " + std::to_string(i));
  }
  // The address and the value.
  uint64_t regs[16] = {};
  regs[2] = 0x1000;  // rdx: the membase
  regs[0] = 0x30;    // rax
  l = D({0x8B, 0x4C, 0x82, 0x08}, &ok);  // mov ecx, [rdx+rax*4+8]
  Expect(ok && wt::EffectiveAddress(l, regs) == 0x1000 + 0xC0 + 8, "(i) the effective address");
  const uint8_t mem[8] = {0x11, 0x22, 0x33, 0x84, 0x55, 0x66, 0x77, 0x88};
  l = D({0x0F, 0x38, 0xF0, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, mem, 0xFFFFFFFFFFFFFFFFull) == 0x11223384ull,
         "(i) movbe r32: swapped, the upper half cleared");
  l = D({0x8B, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, mem, 0) == 0x84332211ull, "(i) mov r32: as in memory");
  l = D({0x66, 0x0F, 0x38, 0xF0, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, mem, 0xAAAABBBBCCCCDDDDull) == 0xAAAABBBBCCCC1122ull,
         "(i) movbe r16: the upper 48 bits stay");
  l = D({0x48, 0x0F, 0x38, 0xF0, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, mem, 0) == 0x1122338455667788ull, "(i) movbe r64");
  l = D({0x48, 0x0F, 0xBE, 0x0C, 0x02}, &ok);
  const uint8_t neg[1] = {0x80};
  Expect(wt::LoadResult(l, neg, 0) == 0xFFFFFFFFFFFFFF80ull, "(i) movsx r64, m8: sign");
  l = D({0x0F, 0xBE, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, neg, 0xFFFFFFFF00000000ull) == 0xFFFFFF80ull,
         "(i) movsx r32, m8: sign to 32 bits, the upper half cleared");
  l = D({0x0F, 0xB7, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, mem + 2, 0xFFFFFFFFFFFFFFFFull) == 0x8433ull, "(i) movzx r32, m16");
  l = D({0x48, 0x63, 0x0C, 0x02}, &ok);
  Expect(wt::LoadResult(l, mem, 0) == 0xFFFFFFFF84332211ull, "(i) movsxd r64, m32");
  // The decision.
  wt::Snapshot snap;
  snap.Publish(std::vector<mb::Range>{{0x03A44380, 0x8C000}});
  Expect(wt::Overlaps(snap, 0x03A44380, 1) && !wt::Overlaps(snap, 0x03A44000, 0x380) &&
             wt::Overlaps(snap, 0x03A4437C, 8) && !wt::Overlaps(snap, 0x03AD0380, 4),
         "(i) the pending bytes, exactly");
  const uint32_t header = 0x03A44100;
  Expect(wt::PassRead(true, false, true, false, true, header, 4, snap, 0, 512) ==
             wt::Pass::kPassed,
         "(i) a read of the other data on the page goes through");
  Expect(wt::PassRead(true, false, true, false, true, 0x03A50000, 4, snap, 0, 512) ==
             wt::Pass::kInside &&
             wt::PassRead(true, false, true, false, true, 0x03A4437E, 4, snap, 0, 512) ==
                 wt::Pass::kInside,
         "(i) a read of the pending bytes, or touching them, waits");
  Expect(wt::PassRead(false, false, true, false, true, header, 4, snap, 0, 512) ==
                 wt::Pass::kNotDeferred &&
             wt::PassRead(true, true, true, false, true, header, 4, snap, 0, 512) ==
                 wt::Pass::kWriteOff &&
             wt::PassRead(true, false, false, false, true, header, 4, snap, 0, 512) ==
                 wt::Pass::kUndecodable &&
             wt::PassRead(true, false, true, true, true, header, 4, snap, 0, 512) ==
                 wt::Pass::kOther &&
             wt::PassRead(true, false, true, false, false, header, 4, snap, 0, 512) ==
                 wt::Pass::kOther &&
             wt::PassRead(true, false, true, false, true, header, 4, snap, 512, 512) ==
                 wt::Pass::kPassed &&
             wt::PassRead(true, false, true, false, true, header, 4, snap, 8191, 512) ==
                 wt::Pass::kPassed &&
             wt::PassRead(true, false, true, false, true, header, 4, snap, 8192, 512) ==
                 wt::Pass::kBudget &&
             wt::PassRead(true, false, true, false, true, header, 4, snap, 1024, 8) ==
                 wt::Pass::kBudget &&
             wt::PassRead(true, false, true, false, true, header, 4, snap, 0, 0) ==
                 wt::Pass::kBudget,
         "(i) no deferral, a write, not decoded, a crossing, a shared page, past the hard cap "
         "(fix 278e: 16 times the limit, at least 1024), pass off: not let through");
  wt::Snapshot many;
  std::vector<mb::Range> lots(wt::Snapshot::kMax + 1, mb::Range{0x100, 4});
  many.Publish(lots);
  Expect(many.overflow && wt::Overlaps(many, 0x10000000, 4),
         "(i) too many pieces: everything counts as pending");
  wt::Gate g;
  g.deferral_passes = 9;
  wt::BeginDeferral(g);
  Expect(g.deferral_passes == 0, "(i) a new deferral starts its own count");
  wt::PcTable t;
  const uint8_t code[12] = {0x0F, 0x38, 0xF0, 0x0C, 0x02, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
  for (uint64_t pc = 1; pc <= wt::PcTable::kSlots + 2; ++pc) t.Find(pc, code);
  ++t.Find(1, code)->passed_loads;
  ++t.Find(1, code)->passed_loads;
  ++t.Find(2, code)->waited_outside;
  ++t.Find(2, code)->waited_write_b;
  t.Find(3, code)->refused[size_t(wt::Pass::kUndecodable)] = 7;
  t.Find(3, code)->refused[size_t(wt::Pass::kUnitPending)] = 1;
  g.passed = 5;
  g.passed_stores = 1;
  g.not_passed_inside = 1;
  g.waits_write_b = 1;
  const std::vector<std::string> lines =
      wt::PassLines(g, t, 30.0, 3, [](uint64_t pc) { return "pc" + std::to_string(pc); },
                    "host code faults 0");
  Expect(lines.size() == 4, "(i) the third line and three places");
  if (lines.size() == 4) {
    Expect(lines[0] ==
               "Memexport wait on touch (fix 278e), last 30 s: let through without a wait: reads "
               "4, writes 1; not let through: inside the pending bytes 1, not an access it "
               "decodes 0, a page crossing or a shared page 0, over the limit 0, a write with "
               "write-pass off 0, a write into a unit with pending bytes 0; writes that waited: "
               "into a unit without pending bytes 0, into a unit with pending bytes 1; faults in "
               "host code (not decoded) 0; waits refused under a nested global lock 0; early "
               "closes asked by the budget: per deferral 0, per page 0; writes let through into "
               "units with pending bytes 0, fix 235's pre-flight closes after CPU writes 0; hot "
               "pages that waited at once 0; host code faults 0; 32 places, 2 more not kept",
           "(i) the third line: " + lines[0]);
    Expect(lines[1] ==
               "Memexport wait on touch (fix 278c), place 1: pc3: let through reads 0, writes 0; "
               "waited inside 0, outside 0 (writes into a unit without pending bytes 0, with 0); "
               "not let through: not decoded 7, unit with pending bytes 1; bytes 0F 38 F0 0C 02 "
               "90 90 90 90 90 90 90",
           "(i) the refused place comes first (most faults): " + lines[1]);
    Expect(lines[2].find("place 2: pc1: let through reads 2, writes 0;") != std::string::npos &&
               lines[3].find("place 3: pc2: let through reads 0, writes 0; waited inside 0, "
                             "outside 1 (writes into a unit without pending bytes 0, with 1); "
                             "not let through: none;") != std::string::npos,
           "(i) the other places: " + lines[2] + " | " + lines[3]);
  }
  Expect(t.used == 0 && g.passed == 0 && g.waits_write_b == 0, "(i) the counts start over");
}

// ---- (j) fix 278c: stores ------------------------------------------------------------------
wt::Access A(std::vector<uint8_t> bytes, bool store, bool* ok) {
  bytes.resize(16, 0x90);
  wt::Access a;
  *ok = store ? wt::DecodeStore(bytes.data(), &a) : wt::DecodeLoad(bytes.data(), &a);
  return a;
}

void CheckStores() {
  Expect(!P("on").write_pass && P("on write-pass on").write_pass && P("places 3").places == 3 &&
             P("places 99").places == 16 && P("on").places == 8,
         "(j) write-pass off by default, places 8 (0-16)");
  bool ok = false;
  // The two stores seen in Halo: Reach (278b console run).
  wt::Access a = A({0x44, 0x0F, 0x38, 0xF1, 0x24, 0x07}, true, &ok);  // movbe [rdi+rax], r12d
  Expect(ok && a.store && a.length == 6 && a.size == 4 && a.byte_swap && a.reg == 12 &&
             a.has_base && a.base == 7 && a.has_index && a.index == 0,
         "(j) 44 0F 38 F1 24 07: movbe [rdi+rax], r12d");
  a = A({0x44, 0x0F, 0x38, 0xF1, 0x2C, 0x07}, true, &ok);
  Expect(ok && a.reg == 13 && a.size == 4, "(j) 44 0F 38 F1 2C 07: movbe [rdi+rax], r13d");
  Expect(!A({0x44, 0x0F, 0x38, 0xF1, 0x24, 0x07}, false, &ok).store && !ok,
         "(j) a store is not a load");
  a = A({0x48, 0x0F, 0x38, 0xF1, 0x0C, 0x02}, true, &ok);
  Expect(ok && a.size == 8, "(j) movbe m64");
  a = A({0x66, 0x0F, 0x38, 0xF1, 0x0C, 0x02}, true, &ok);
  Expect(ok && a.size == 2, "(j) movbe m16");
  a = A({0x89, 0x0C, 0x02}, true, &ok);
  Expect(ok && a.size == 4 && !a.byte_swap && a.length == 3, "(j) mov m32, ecx");
  a = A({0x88, 0x0C, 0x02}, true, &ok);
  Expect(ok && a.size == 1 && a.reg == 1 && !a.high8, "(j) mov m8, cl");
  a = A({0x88, 0x24, 0x02}, true, &ok);
  Expect(ok && a.reg == 0 && a.high8, "(j) mov m8, ah (no REX)");
  a = A({0x40, 0x88, 0x34, 0x02}, true, &ok);
  Expect(ok && a.reg == 6 && !a.high8, "(j) mov m8, sil (REX)");
  a = A({0xC7, 0x04, 0x02, 0x78, 0x56, 0x34, 0x12}, true, &ok);
  Expect(ok && a.has_imm && a.imm == 0x12345678 && a.size == 4 && a.length == 7,
         "(j) mov m32, imm32");
  a = A({0x48, 0xC7, 0x04, 0x02, 0xFE, 0xFF, 0xFF, 0xFF}, true, &ok);
  Expect(ok && a.size == 8 && a.imm == 0xFFFFFFFFFFFFFFFEull && a.length == 8,
         "(j) mov m64, imm32 sign-extended");
  a = A({0x66, 0xC7, 0x44, 0x02, 0x10, 0x34, 0x12}, true, &ok);
  Expect(ok && a.size == 2 && a.imm == 0x1234 && a.length == 7 && a.displacement == 0x10,
         "(j) mov m16, imm16 with disp8");
  a = A({0xC6, 0x04, 0x02, 0xAB}, true, &ok);
  Expect(ok && a.size == 1 && a.imm == 0xAB && a.length == 4, "(j) mov m8, imm8");
  a = A({0x8A, 0x0C, 0x02}, false, &ok);
  Expect(ok && !a.store && a.size == 1 && a.dest_bits == 8 && a.reg == 1, "(j) mov cl, m8");
  a = A({0x8A, 0x3C, 0x02}, false, &ok);
  Expect(ok && a.reg == 3 && a.high8, "(j) mov bh, m8 (no REX)");
  const std::vector<std::vector<uint8_t>> refused = {
      {0xF0, 0x0F, 0xB1, 0x0C, 0x02},  // lock cmpxchg (the guest's stwcx)
      {0x87, 0x0C, 0x02},              // xchg (locked)
      {0xC7, 0x0C, 0x02, 0, 0, 0, 0},  // C7 /1: not a mov
      {0x01, 0x0C, 0x02},              // add m32, ecx (read-modify-write)
      {0xC5, 0xFA, 0x11, 0x04, 0x02},  // vmovss m32, xmm0
      {0xC5, 0xF9, 0x7F, 0x04, 0x02},  // vmovdqa m128, xmm0
      {0x66, 0x88, 0x0C, 0x02},        // 66 with an 8-bit store
      {0x89, 0xC1},                    // mov ecx, eax
      // Fix 278d: forms no JIT or compiler emits, which 278c decoded wrongly (found by a
      // differential test against capstone and unicorn).
      {0x66, 0x48, 0xC7, 0x03, 0xB3, 0x42, 0x85, 0x96},  // 66 + REX.W: REX.W wins, imm32
      {0x66, 0x48, 0x0F, 0x38, 0xF1, 0x0C, 0x02},        // 66 + REX.W movbe
      {0x44, 0xC6, 0x06, 0x08},                          // C6 with REX.R: invalid
      {0x4C, 0xC7, 0x03, 0xEB, 0xA5, 0x23, 0x34},        // C7 with REX.R: invalid
  };
  for (size_t i = 0; i < refused.size(); ++i) {
    A(refused[i], true, &ok);
    Expect(!ok, "(j) not a store it lets through: case " + std::to_string(i));
  }
  // The bytes a store writes.
  uint64_t regs[16] = {};
  regs[0] = 0x1122334455667788ull;  // rax
  regs[12] = 0xAABBCCDDull;
  uint8_t out[8] = {};
  a = A({0x44, 0x0F, 0x38, 0xF1, 0x24, 0x07}, true, &ok);
  wt::StoreBytes(a, regs, out);
  Expect(out[0] == 0xAA && out[1] == 0xBB && out[2] == 0xCC && out[3] == 0xDD,
         "(j) movbe m32, r12d: big-endian in memory");
  a = A({0x88, 0x24, 0x02}, true, &ok);  // mov m8, ah
  wt::StoreBytes(a, regs, out);
  Expect(out[0] == 0x77, "(j) mov m8, ah: bits 8-15");
  a = A({0x89, 0x0C, 0x02}, true, &ok);
  regs[1] = 0x12345678;
  wt::StoreBytes(a, regs, out);
  Expect(out[0] == 0x78 && out[3] == 0x12, "(j) mov m32, ecx: as the register");
  a = A({0x66, 0xC7, 0x44, 0x02, 0x10, 0x34, 0x12}, true, &ok);
  wt::StoreBytes(a, regs, out);
  Expect(out[0] == 0x34 && out[1] == 0x12, "(j) mov m16, imm16");
  a = A({0x8A, 0x3C, 0x02}, false, &ok);  // mov bh, m8
  const uint8_t b5[1] = {0x5A};
  Expect(wt::LoadResult(a, b5, 0xFFFFFFFFFFFFFFFFull) == 0xFFFFFFFFFFFF5AFFull,
         "(j) mov bh, m8: only bits 8-15 change");
  a = A({0x8A, 0x0C, 0x02}, false, &ok);
  Expect(wt::LoadResult(a, b5, 0xFFFFFFFFFFFFFFFFull) == 0xFFFFFFFFFFFFFF5Aull,
         "(j) mov cl, m8: only bits 0-7 change");
  // The decision, against a brute-force reading of the rule.
  wt::Snapshot snap;
  snap.Publish(std::vector<mb::Range>{{0x03A44380, 0x8C000}});
  Expect(wt::PassWrite(true, true, true, false, true, 0x03AD2000, 4, 12, snap, 0, 512) ==
                 wt::Pass::kPassed &&
             wt::PassWrite(true, true, true, false, true, 0x03AD0400, 4, 12, snap, 0, 512) ==
                 wt::Pass::kUnitPending &&
             wt::PassWrite(true, true, true, false, true, 0x03A44100, 4, 12, snap, 0, 512) ==
                 wt::Pass::kUnitPending &&
             wt::PassWrite(true, true, true, false, true, 0x03A50000, 4, 12, snap, 0, 512) ==
                 wt::Pass::kInside &&
             wt::PassWrite(true, false, true, false, true, 0x03AD2000, 4, 12, snap, 0, 512) ==
                 wt::Pass::kWriteOff &&
             wt::PassWrite(true, true, true, false, true, 0x03AD2000, 4, 12, snap, 512, 512) ==
                 wt::Pass::kPassed &&
             wt::PassWrite(true, true, true, false, true, 0x03AD2000, 4, 12, snap, 8192, 512) ==
                 wt::Pass::kBudget &&
             wt::PassWrite(false, true, true, false, true, 0x03AD2000, 4, 12, snap, 0, 512) ==
                 wt::Pass::kNotDeferred,
         "(j) Halo's piece: a free unit passes, the units at both ends wait, inside waits");
  std::mt19937 rng(278);
  uint64_t passed = 0, checked = 0;
  for (int n = 0; n < 200000; ++n) {
    wt::Snapshot s;
    std::vector<mb::Range> pieces;
    const uint32_t count = 1 + rng() % 4;
    for (uint32_t i = 0; i < count; ++i) {
      pieces.push_back({uint32_t(rng() % 0x40000), uint32_t(1 + rng() % 0x3000)});
    }
    s.Publish(pieces);
    const uint32_t size = 1u << (rng() % 4);
    const uint32_t address = uint32_t(rng() % 0x44000);
    const wt::Pass p = wt::PassWrite(true, true, true, false, true, address, size, 12, s, 0, 512);
    bool bytes_pending = false, unit_pending = false;
    const uint32_t ufirst = address & ~0xFFFu, ulast = ((address + size - 1) & ~0xFFFu) + 0x1000;
    for (const mb::Range& r : pieces) {
      if (address < r.start + r.length && r.start < address + size) bytes_pending = true;
      if (ufirst < r.start + r.length && r.start < ulast) unit_pending = true;
    }
    ++checked;
    if (p == wt::Pass::kPassed) {
      ++passed;
      Expect(!bytes_pending && !unit_pending, "(j) a passed store never meets a pending unit");
    }
    if (!unit_pending) {
      Expect(p == wt::Pass::kPassed, "(j) a store into a free unit passes");
    }
  }
  Expect(passed > 1000 && passed < checked, "(j) the fuzz covers both answers");
  // Fix 235's merge stores only inside its piece: fuzzed with the real MergePiece, clean and dirty
  // units, the bytes around the piece (in the same units) never change.
  uint64_t merges = 0;
  for (int n = 0; n < 3000; ++n) {
    const uint32_t unit_log2 = 12;
    std::vector<uint8_t> guest(0x4000), before(0x4000), after(0x4000), snapshot(0x4000);
    for (auto& b : guest) b = uint8_t(rng());
    const uint32_t start = 0x100 + (rng() % 0xF00) * 4 + (rng() % 2 ? 0 : rng() % 4);
    const uint32_t size = 1 + rng() % (0x4000 - start - 0x100);
    for (uint32_t i = 0; i < 0x4000; ++i) {
      before[i] = guest[i];
      after[i] = rng() % 3 ? before[i] : uint8_t(rng());
      snapshot[i] = rng() % 5 ? guest[i] : uint8_t(rng());
    }
    const std::vector<uint8_t> around = guest;
    const uint32_t dirty_mask = uint32_t(rng());
    mb::MergeCounts counts;
    mb::MergePiece(guest.data() + start, before.data() + start, after.data() + start, start, size,
                   unit_log2,
                   [&](uint32_t unit) {
                     mb::UnitState u;
                     u.dirty = (dirty_mask >> (unit & 31)) & 1;
                     u.snapshot = snapshot.data() + (size_t(unit) << unit_log2);
                     return u;
                   },
                   counts);
    for (uint32_t i = 0; i < 0x4000; ++i) {
      if (i >= start && i < start + size) continue;
      if (guest[i] != around[i]) {
        Expect(false, "(j) fix 235's merge wrote outside its piece at " + std::to_string(i));
        break;
      }
    }
    ++merges;
  }
  Expect(merges == 3000, "(j) 3000 merges fuzzed");
}

// ---- (n) fix 278f: `write-pass all` ------------------------------------------------------------
void CheckHot() {
  Expect(P("on").hot_wait && !P("on hot pass").hot_wait && P("on hot wait").hot_wait &&
             P("on hot maybe").not_understood == 2,
         "(o) hot wait by default (fix 278g), hot pass restores 278e/278f");
  Expect(wt::HotRefuse(true, 33, 32) && !wt::HotRefuse(true, 32, 32) &&
             !wt::HotRefuse(false, 1000, 32) && !wt::HotRefuse(true, 0, 32) &&
             !wt::HotRefuse(true, 100, 0),
         "(o) the 33rd access to a page waits at once; never with hot pass; 0 = untracked");
  Expect(std::string(wt::PassName(wt::Pass::kHot)) == "hot page, waits" &&
             size_t(wt::Pass::kHot) < wt::PcSlot().refused.size(),
         "(o) the new refusal is named and fits the place table");
  wt::Gate g;
  wt::BeginDeferral(g);
  uint32_t waited = 0;
  for (int i = 0; i < 40; ++i) {
    if (wt::HotRefuse(true, wt::NotePage(g, 0x03A44100), 32)) ++waited;
  }
  Expect(waited == 8, "(o) a loop of 40 reads on one page: 32 pass, then each waits");
}

void CheckWriteAll() {
  Expect(P("on write-pass all").write_pass && P("on write-pass all").write_all &&
             P("on write-pass on").write_pass && !P("on write-pass on").write_all &&
             !P("on write-pass off").write_pass && !P("on write-pass off").write_all &&
             P("on write-pass all").not_understood == 0,
         "(n) write-pass off|on|all");
  wt::Snapshot snap;
  snap.Publish(std::vector<mb::Range>{{0x03A44380, 0x8C000}});
  Expect(wt::PassWrite(true, true, true, false, true, 0x03AD0400, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kPassed &&
             wt::PassWrite(true, true, true, false, true, 0x03A44100, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kPassed &&
             wt::PassWrite(true, true, true, false, true, 0x03AD0400, 4, 12, snap, 0, 64, false) ==
                 wt::Pass::kUnitPending,
         "(n) `all` lets a store into a unit with pending bytes through, `on` does not");
  Expect(wt::PassWrite(true, true, true, false, true, 0x03A50000, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kInside &&
             wt::PassWrite(true, true, true, false, true, 0x03A4437E, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kInside &&
             wt::PassWrite(true, true, false, false, true, 0x03AD0400, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kUndecodable &&
             wt::PassWrite(true, true, true, true, true, 0x03AD0400, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kOther &&
             wt::PassWrite(true, false, true, false, true, 0x03AD0400, 4, 12, snap, 0, 64, true) ==
                 wt::Pass::kWriteOff,
         "(n) never the pending bytes, a refused instruction, a crossing, or with write-pass off");
  // Fix 235's own merge with the unit the store went into: the unit is dirty, its snapshot taken
  // before the store (SharedMemory::MarkBatchDirty, run by NoteBatchCpuWrite in the store's own
  // invalidation callback), the CPU's bytes next to the piece; the close (MergePiece, which takes
  // MergeKeepCpu for a dirty unit) keeps them, and the GPU's exports land around them.
  std::mt19937 rng(2781);
  uint64_t kept = 0, landed = 0;
  for (int n = 0; n < 2000; ++n) {
    const uint32_t unit_log2 = 12;
    std::vector<uint8_t> guest(0x3000), before(0x3000), after(0x3000), snapshot(0x3000);
    for (auto& b : guest) b = uint8_t(rng());
    // The piece starts inside the middle unit (0x1000-0x1FFF), dword-aligned, as exports are.
    const uint32_t start = 0x1000 + 4 * (1 + rng() % 0x300);
    const uint32_t size = 4 * (1 + rng() % ((0x2FF0 - start) / 4));
    for (uint32_t i = 0; i < 0x3000; ++i) {
      before[i] = guest[i];
      after[i] = (i >= start && i < start + size && rng() % 3 == 0) ? uint8_t(rng()) : guest[i];
    }
    snapshot = guest;  // the unit's bytes when the CPU first wrote it
    // The CPU's store: up to 8 bytes in the middle unit, before the piece (never its bytes).
    std::vector<std::pair<uint32_t, uint8_t>> cpu;
    if (start > 0x1000) {
      const uint32_t at = 0x1000 + rng() % (start - 0x1000);
      const uint32_t len = std::min<uint32_t>(1 + rng() % 8, start - at);
      for (uint32_t i = 0; i < len; ++i) {
        guest[at + i] = uint8_t(guest[at + i] + 1 + rng() % 254);
        cpu.push_back({at + i, guest[at + i]});
      }
    }
    mb::MergeCounts counts;
    mb::MergePiece(guest.data() + start, before.data() + start, after.data() + start, start, size,
                   unit_log2,
                   [&](uint32_t unit) {
                     mb::UnitState u;
                     u.dirty = unit == 1;  // the unit the CPU wrote
                     u.snapshot = snapshot.data() + (size_t(unit) << unit_log2);
                     return u;
                   },
                   counts);
    for (const auto& c : cpu) {
      if (guest[c.first] != c.second) {
        Expect(false, "(n) fix 235's merge lost a CPU byte at " + std::to_string(c.first));
        break;
      }
      ++kept;
    }
    for (uint32_t i = start; i < start + size; ++i) {
      if (guest[i] != after[i]) {
        Expect(false, "(n) an exported byte did not land at " + std::to_string(i));
        break;
      }
      ++landed;
    }
  }
  Expect(kept > 1000 && landed > 100000,
         "(n) CPU bytes kept " + std::to_string(kept) + ", exported bytes landed " +
             std::to_string(landed));
}

// ---- (m) fix 278e: the budgets ask for an early close; host faults --------------------------
void CheckBudgets() {
  wt::Gate g;
  wt::BeginDeferral(g);
  uint32_t last = 0;
  for (int i = 0; i < 5; ++i) last = wt::NotePage(g, 0x03A44100 + i * 4);
  Expect(last == 5, "(m) one host page counts every access");
  Expect(wt::NotePage(g, 0x03A48000) == 1, "(m) the next host page has its own count");
  for (uint32_t p = 0; p < 20; ++p) wt::NotePage(g, 0x10000000 + p * 0x4000);
  Expect(wt::NotePage(g, 0x18000000) == 0, "(m) 16 pages tracked; the rest count as 0");
  Expect(wt::NotePage(g, 0x03A44100) == 6, "(m) a tracked page keeps counting");
  g.deferral_passes = 7;
  g.early_requested = true;
  wt::Closed(g);
  wt::BeginDeferral(g);
  Expect(g.deferral_passes == 0 && !g.early_requested && wt::NotePage(g, 0x03A44100) == 1,
         "(m) a new deferral starts every count again");
  Expect(wt::BudgetOver(10, 5, 64, 32) == 0 && wt::BudgetOver(65, 5, 64, 32) == 1 &&
             wt::BudgetOver(10, 33, 64, 32) == 2 && wt::BudgetOver(65, 33, 64, 32) == 2 &&
             wt::BudgetOver(64, 32, 64, 32) == 0,
         "(m) over the deferral's budget, or the page's (the page wins)");
  Expect(wt::HardCap(64) == 1024 && wt::HardCap(512) == 8192 && wt::HardCap(1) == 1024,
         "(m) the hard cap: 16 times the limit, at least 1024");
  wt::HostFaults h;
  Expect(wt::HostFaultText(h, [](uint64_t) { return std::string("x"); }) == "host code faults 0",
         "(m) no host faults");
  h.Note(0x401234, 0xA3A44100, false, 0xAB);
  h.Note(0x401234, 0xA3A44104, false, 0xAB);
  h.Note(0x7000, 0xA3AD0400, true, 0xCD);
  for (uint64_t pc = 1; pc <= 3; ++pc) h.Note(pc, 0, false, 0);
  const std::string text = wt::HostFaultText(h, [](uint64_t pc) {
    char b[32];
    std::snprintf(b, sizeof(b), "eboot+0x%llx", static_cast<unsigned long long>(pc - 0x400000));
    return std::string(b);
  });
  Expect(text.rfind("host code faults 6: eboot+0x1234 aA3A44104 r tAB x2; ", 0) == 0 &&
             text.find("aA3AD0400 w tCD x1") != std::string::npos &&
             text.find("; 1 more") != std::string::npos,
         "(m) host faults: place, last address, r/w, thread, count; 4 kept: " + text);
}

// ---- (l) fix 278d: the trail -----------------------------------------------------------------
std::string trail_out;
long TrailWrite(int, const void* data, unsigned long size) {
  trail_out.append(static_cast<const char*>(data), size);
  return long(size);
}

void CheckTrail() {
  namespace tr = mt::trail;
  Expect(!tr::On(), "(l) the trail is off until fix 278 opens it");
  tr::Line off = tr::Begin(1000, 1, "X", 2);
  tr::Emit(off);  // no fd: nothing, no crash
  tr::writer = &TrailWrite;
  tr::start_ns = 1000000;
  tr::fd = 3;
  {
    mt::DepthScope a;
    mt::DepthScope b;
    tr::Line l = tr::Begin(3500000, 0xABC, "P", 0x7FFF1234);
    l.Str(" pc").Hex(0x2B0001234).Str(" a").Hex(0xA3A44100).Str(" r ").Str("passed");
    tr::Emit(l);
  }
  Expect(mt::fault_depth == 0, "(l) the depth scope unwinds");
  Expect(trail_out == "2500 tABC P d2 sp7FFF1234 pc2B0001234 aA3A44100 r passed\n",
         "(l) a trail line: " + trail_out);
  tr::Line big = tr::Begin(0, 0, "Z", 0);
  for (int i = 0; i < 100; ++i) big.Str("0123456789");
  Expect(big.n <= sizeof(big.buf) - 2, "(l) a long line is cut, never overflows");
  tr::Line zero = tr::Begin(0, 0, "Z", 0);
  zero.Hex(0).Dec(0);
  Expect(std::string(zero.buf, zero.n).find(" sp0") != std::string::npos,
         "(l) zero prints as 0");
  trail_out.clear();
  tr::bytes = tr::kCap - 10;
  tr::Line l2 = tr::Begin(0, 0, "Q", 0);
  tr::Emit(l2);
  Expect(trail_out.empty() && tr::dropped == 1, "(l) at 64 MiB the trail stops and counts");
  tr::fd = -1;
  tr::bytes = 0;
  tr::dropped = 0;
  tr::writer = nullptr;
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(h) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string mem = ReadText(".deps/xenia-canary/src/xenia/memory.cc");
  const std::string memh = ReadText(".deps/xenia-canary/src/xenia/memory.h");
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vkh =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!mem.empty() && !memh.empty() && !vk.empty() && !vkh.empty(), "(h) the tree's files");
  Expect(memh.find("uint64_t other_read = 0;") != std::string::npos &&
             memh.find("bool MemexportTouchCovered(uint32_t physical_address, uint32_t length);") !=
                 std::string::npos,
         "(h) the second owner bit and the coverage test");
  InOrder(mem,
          {"if constexpr (enable_data_providers) {", "xbox360ps5::memexport_touch::BitsAfterArm(",
           "xbox360ps5::memexport_touch::arming);", "page_flags_block.probe_read =",
           "page_flags_block.other_read ="},
          "arming records who armed");
  size_t n = 0;
  for (size_t at = mem.find("memexport_touch::Ownership2("); at != std::string::npos;
       at = mem.find("memexport_touch::Ownership2(", at + 1)) {
    ++n;
  }
  Expect(n == 2 && mem.find("memexport_touch::Ownership(") == std::string::npos,
         "(h) both fault paths dispatch by owner bits");
  InOrder(Body(mem, "bool Memory::MemexportTouchCovered("),
          {"heaps_.vA0000000.MemexportTouchCovered", "heaps_.vC0000000.MemexportTouchCovered",
           "heaps_.vE0000000.MemexportTouchCovered", "heaps_.v7F000000.MemexportTouchCovered"},
          "coverage in the four views");
  InOrder(Body(mem, "bool PhysicalHeap::MemexportTouchCovered("),
          {"SystemPageGuestAccess(i) != xe::memory::PageAccess::kNoAccess &&",
           "!(flags.notify_on_read & flags.probe_read & bit)", "return false;"},
          "a page the guest can access must be the probes' watch");
  InOrder(Body(vk, "void VulkanCommandProcessor::OnMemexportSyncPoint(uint32_t cause,"),
          {"if (XE_UNLIKELY(wt_on_)) {", "MemexportWaitTouchServe(",
           "if (XE_LIKELY(mb_batch_.empty()) || mb_closing_) {",
           "if (mb::AlwaysCloses(cause, mb_settings_) ||",
           "if (XE_UNLIKELY(wt_on_) && MemexportDefer(cause, address, length)) {", "return;",
           "FlushMemexportBatch(cause);"},
          "the sync point: serve, then defer instead of the close");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportDefer("),
          {"if (!wt::Deferrable(cause) || (length && mb_batch_.Overlaps(address, length))) {",
           "gate.latch.load(", "memory_->user_virtual_membase()", "wt::BeginDeferral(gate);",
           "xbox360ps5::memexport_touch::arming = true;",
           "memory_->EnablePhysicalMemoryAccessCallbacks(piece.start, piece.length, false, true);",
           "xbox360ps5::memexport_touch::arming = false;",
           "memory_->MemexportTouchCovered(piece.start, piece.length)", "if (!covered) {",
           "return false;", "return true;"},
          "the deferral: start, arm, check, else close");
  const std::string flush =
      Body(vk, "void VulkanCommandProcessor::FlushMemexportBatch(uint32_t cause) {");
  InOrder(flush,
          {"mb_closing_ = true;", "const bool wt_was_deferred =", "closing.store(true",
           "AwaitAllQueueOperationsCompletion",
           "if (wt_was_deferred) {", "wait_on_touch::Closed(", "shared_memory_->EndBatchPeriod(nullptr);",
           "mb::MergePiece(", "shared_memory_->EndBatchPeriod(&cpu_writes);",
           "if (XE_UNLIKELY(wt_was_deferred)) {", "NoteDeferredClose(wt_window_, cause);",
           "wait_on_touch::Closed(", "mb_batch_.Reset();"},
          "waiters go on only after the merge (or the failed wait)");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportTouchHook("),
          {"if (gate.deferred.load(std::memory_order_seq_cst)) {", "wt::Touch(",
           "xe::global_critical_region::mutex().unlock();",
           "xe::global_critical_region::mutex().lock();", "mt::GlobalRing().Push(e);"},
          "the hook waits before fix 277's ring");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchServe(bool idle_point) {"),
          {"if (mb_closing_) {", "if (!wt_on_) {", "FlushMemexportBatch(mb::kLifecycle);",
           "gate.request.load(", "FlushMemexportBatch(mb::kTouch);", "if (idle_point && wt_settings_.lazy) {",
           "UpdateAndGetCompletedSubmission() >= wt_last_export_submission_",
           "FlushMemexportBatch(mb::kGpuDone);"},
          "the serve: a waiter, the switch-off, the lazy close");
  InOrder(vk,
          {"if (reader_wait::ReaderWaiting(fix157::board)) Fix157Serve(true);  // fix 157",
           "MemexportWaitTouchServe(false);"},
          "the draw prologue serves");
  InOrder(Body(vk, "void VulkanCommandProcessor::PrepareForWait() {"),
          {"MemexportWaitTouchServe(true);"}, "PrepareForWait serves");
  InOrder(vk, {"MemexportTouchRefresh();  // fix 277", "MemexportWaitTouchRefresh();  // fix 278"},
          "the refresh");
  // Fix 282: read with the running title (the file, else Halo: Reach's preset), still in one place.
  size_t switch_reads = 0;
  for (size_t at = vk.find("\"/memexport-wait-touch.txt\""); at != std::string::npos;
       at = vk.find("\"/memexport-wait-touch.txt\"", at + 1)) {
    ++switch_reads;
  }
  Expect(switch_reads == 1 &&
             (vk.find("wt::LoadSwitch(XBOX360PS5_DATA_ROOT \"/memexport-wait-touch.txt\", &from)") !=
                  std::string::npos ||
              vk.find("wt::LoadSwitchFor(XBOX360PS5_DATA_ROOT \"/memexport-wait-touch.txt\",") !=
                  std::string::npos),
         "(h) the switch is read in one place");
  size_t caps = 0;
  for (size_t at = vk.find("MbMaxExports())"); at != std::string::npos;
       at = vk.find("MbMaxExports())", at + 1)) {
    ++caps;
  }
  // Fix 293's period opening (before copies ahead) checks the same cap for its ranges.
  const size_t caps_expected =
      vk.find("mb_batch_.WouldExceed(ep_all_.data(), ep_all_.size(), mb_half_,") != std::string::npos ? 3 : 2;
  Expect(caps == caps_expected && vkh.find("bool wt_on_ = false;") != std::string::npos,
         "(h) the export cap while deferring, off by default");
  // Fix 278b.
  const std::string mmio = ReadText(".deps/xenia-canary/src/xenia/cpu/mmio_handler.cc");
  InOrder(mmio,
          {"auto lock = global_critical_region_.Acquire();", "fault_host_pc.store(",
           "if (ex->fault_address() < uint64_t(physical_membase_)) {",
           "memexport_touch::pass_hook.load(",
           "if (pass(ex, fault_guest_virtual_address, is_write)) {", "return true;",
           "access_violation_callback_("},
          "fix 278b/c: a fault is offered to the pass hook first, under the lock");
  InOrder(Body(mem, "bool PhysicalHeap::MemexportProbeOnlyRead("),
          {"flags.notify_on_read & flags.probe_read & ~flags.other_read & bit",
           "*physical = GetPhysicalAddress(virtual_address);"},
          "fix 278b: only pages the probes watch alone");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"if (!memory || !gate.deferred.load(std::memory_order_seq_cst)) {",
           "is_write ? wt::DecodeStore(code, &access) : wt::DecodeLoad(code, &access);",
           "wt::EffectiveAddress(access, ex->thread_context()->int_registers);",
           "if (ea <= fault && fault - ea < access.size) {",
           "memory->MemexportProbeOnlyRead(first, &physical);", "wt::PassWrite(", "wt::PassRead(",
           "if (pass != wt::Pass::kPassed) {", "return false;", "if (is_write) {",
           "wt::StoreBytes(access, ex->thread_context()->int_registers, bytes);",
           "mt::emulating_store = true;",
           "memory->TriggerPhysicalMemoryCallbacks(xe::global_critical_region::Acquire(), first,",
           "access.size, true, true, false);", "mt::emulating_store = false;",
           "std::memcpy(memory->TranslatePhysical(physical), bytes, access.size);", "} else {",
           "ex->ModifyIntRegister(access.reg);", "wt::LoadResult(access, bytes, reg);",
           "ex->set_resume_pc(ex->pc() + access.length);", "return true;"},
          "fix 278b/c: decode, check, then emulate; a store's exact invalidation (without the "
          "hook, without unprotecting) before the store");
  // Fix 278d.
  InOrder(Body(vk, "static bool WtJitCode(uint64_t pc, uint8_t* out16) {"),
          {"code_cache->LookupFunction(pc);", "if (!function) {", "return false;",
           "function->machine_code()", "function->machine_code_length();",
           "if (!begin || pc < begin || pc - begin >= length) {",
           "std::min<size_t>(16, begin + length - pc);", "std::memset(out16, 0x90, 16);",
           "std::memcpy(out16, reinterpret_cast<const void*>(pc), n);"},
          "fix 278d: code bytes only from a JIT function, never past its end");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"mt::hook_step = 2;", "if (!WtJitCode(ex->pc(), code)) {", "gate.not_jit.fetch_add(",
           "return false;", "mt::hook_step = 3;", "wt::DecodeStore(code, &access)",
           "mt::hook_step = 4;"},
          "fix 278d: host code is never decoded; the decoder reads the bounded copy");
  Expect(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook(")
                 .find("reinterpret_cast<const uint8_t*>(ex->pc())") == std::string::npos,
         "(h) fix 278d: the pass hook never reads code at the PC directly");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportTouchHook("),
          {"mt::hook_step = 5;", "if (!gpu && xe::global_critical_region::mutex().depth_held() > 1) {",
           "gate.nested_lock.fetch_add(", "gate.latch.store(true", "} else {", "result = wt::Touch(",
           "mt::hook_step = 6;", "const bool jit = fault && WtJitCode(pc, code);",
           "wt::Pcs().Find(pc, jit ? code : nullptr)", "mt::hook_step = 7;",
           "mt::GlobalRing().Push(e);", "mt::hook_step = 0;"},
          "fix 278d: no wait under a nested global lock; place bytes only from JIT code");
  const std::string mutexh = ReadText(".deps/xenia-canary/src/xenia/base/mutex.h");
  Expect(mutexh.find("uint32_t depth_held() const { return holds_.depth; }") != std::string::npos,
         "(h) fix 278d: the global lock's depth (fix 128's count)");
  const std::string crash = ReadText("platform/ps5/crash_report.cpp");
  InOrder(crash,
          {"if (const uint8_t step = xbox360ps5::memexport_touch::hook_step) {",
           "CRASH inside the memexport wait-on-touch fault path (fix 278), step", "Decimal(step);"},
          "fix 278d: fix 61's report names the fault path's step");
  InOrder(mmio,
          {"xbox360ps5::memexport_touch::hook_step = 1;",
           "if (pass(ex, fault_guest_virtual_address, is_write)) {",
           "xbox360ps5::memexport_touch::hook_step = 0;", "return true;",
           "xbox360ps5::memexport_touch::hook_step = 0;"},
          "fix 278d: the step marker around the pass hook");
  // Fix 278d: the trail.
  InOrder(mmio,
          {"fault_host_pc.store(", "xbox360ps5::memexport_touch::DepthScope memexport_depth;",
           "xbox360ps5::memexport_touch::hook_step = 1;"},
          "fix 278d: the fault path's depth for the whole fault");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"if (mt::fault_depth >= mt::kMaxDepth) {", "\"nested 4, refused\"", "return false;",
           "if (!WtJitCode(ex->pc(), code)) {", "\"not JIT, refused\"", "return false;",
           "WtTrail(\"P\", ex->pc(), guest_virtual, is_write, wt::PassName(pass));"},
          "fix 278d: the pass hook's trail and nesting guard");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportTouchHook("),
          {"if (!gpu && mt::fault_depth >= mt::kMaxDepth) {", "\"nested 4, refused\"",
           "\"global lock held before, no wait\"", "gpu ? \"GPU thread\" : \"wait\"",
           "result = wt::Touch(", "\"w\",", "\" waited \"", "tr::Emit(l);"},
          "fix 278d: the touch hook's trail and nesting guard");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchRefresh() {"),
          {"if (on && !mt::trail::On()) {", "\"/memexport-trail-\"",
           "O_WRONLY | O_CREAT | O_APPEND", "mt::trail::fd.store(trail_fd", "\"H\"",
           "tr::Emit(l);"},
          "fix 278d: the trail opens with 278 on; the heartbeat");
  Expect(vk.find("\"D\",") != std::string::npos && vk.find("\"C\",") != std::string::npos &&
             vk.find("\"c\",") != std::string::npos,
         "(h) fix 278d: deferral, close and closed lines from the GPU thread");
  // Fix 278g.
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"wt::Pass pass =", "if (pass == wt::Pass::kPassed) {", "page_after = wt::NotePage(gate, physical);",
           "wt::HotRefuse(gate.hot_wait.load(", "pass = wt::Pass::kHot;", "if (pass != wt::Pass::kPassed) {",
           "case wt::Pass::kHot:", "return false;", "wt::BudgetOver(passes_after, page_after, limit,"},
          "fix 278g: the page counted once, before the decision; a hot page takes the wait path");
  Expect(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook(").find("const uint32_t page_after") ==
             std::string::npos,
         "(h) fix 278g: the page is not counted twice");
  // Fix 278f.
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"passes, limit, gate.write_all.load(std::memory_order_relaxed))", "if (is_write) {",
           "memory->TriggerPhysicalMemoryCallbacks(", "std::memcpy(memory->TranslatePhysical(physical), bytes, access.size);",
           "if (wt::UnitHasPending(wt::PendingSnapshot(), physical, access.size,",
           "gate.passed_stores_b.fetch_add("},
          "fix 278f: a store into a unit with pending bytes goes through the same invalidation "
          "(fix 235's NoteBatchCpuWrite) before the store, and is counted");
  InOrder(Body(vk, "void VulkanCommandProcessor::FlushMemexportBatch(uint32_t cause) {"),
          {"++mb_stats_.closes[", "if (XE_UNLIKELY(wt_on_) && cause == mb::kPreflightCpu) {",
           "hazard_closes.fetch_add("},
          "fix 278f: fix 235's pre-flight closes after CPU writes are counted");
  InOrder(vk,
          {"MemexportWaitTouchServe(false);  // fix 278: a waiting thread's close",
           "} else if (shared_memory_->BatchHazard()", "preflight = mb::kPreflightCpu;",  // 281: "&& !MemexportHazardUpload()"
           "FlushMemexportBatch(preflight);",
           "// Two iterations because a submission"},
          "fix 278f relies on it: fix 235's hazard close is still in the draw prologue, before "
          "anything of the draw is recorded");
  const std::string sm = ReadText(".deps/xenia-canary/src/xenia/gpu/shared_memory.cc");
  InOrder(sm,
          {"void SharedMemory::MarkBatchDirty(uint32_t unit) {", "std::memcpy(batch_snap_pool_",
           "memory().TranslatePhysical(unit << page_size_log2_)",
           "void SharedMemory::NoteBatchCpuWrite(", "MarkBatchDirty(unit);",
           "batch_hazard_.store(true", "NoteBatchCpuWrite(page_first, page_last, hit_address);"},
          "fix 278f relies on it: a CPU write into a pending unit snapshots it first, marks it "
          "dirty and sets the hazard, from the invalidation callback");
  InOrder(Body(sm, "uint32_t SharedMemory::EndBatchPeriod(std::vector<uint32_t>* cpu_writes) {"),
          {"batch_dirty_bits_[i]", "batch_pending_bits_[i]", "system_page_flags_valid_[unit >> 6], ~bit",
           "++invalidated;"},
          "fix 278f relies on it: after the merge, the GPU copy of every dirty pending unit is "
          "dropped, so its next use uploads the merged bytes with the CPU's write");
  // Fix 278e.
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"wt::HostFaultTable().Note(ex->pc(), guest_virtual, is_write,", "return false;",
           "gate.passed.fetch_add(1", "gate.deferral_passes.fetch_add(1",
           "wt::BudgetOver(passes_after, page_after, limit,",
           "if (over && !gate.early_requested.exchange(true", "gate.request.store(true",
           "return true;"},
          "fix 278e: host faults noted; past a budget the GPU thread is asked to close, the "
          "access still passes");
  Expect(vk.find("mb_stats_.wait_ns - wt_wait_before") == std::string::npos &&
             vk.find("wt_last_wait_ns_ = mb_waited;") != std::string::npos &&
             vk.find("wt_window_.close_wait_ns += wt_last_wait_ns_;") != std::string::npos,
         "(h) fix 278e: the close's own wait, not a difference of fix 235's resettable stats");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchRefresh() {"),
          {"gate.page_limit.store(wt_settings_.page_limit", "the first fault in host code",
           "#if defined(XBOX360PS5_MEMEXPORT_TRAIL)", "if (on && !mt::trail::On()) {",
           "#endif  // XBOX360PS5_MEMEXPORT_TRAIL", "host = wt::HostFaultTable();",
           "wt::PassLines(gate, pcs, window, wt_settings_.places, map_pc, host_text)"},
          "fix 278e: the trail only in test images; the page budget; host faults logged");
  Expect(ReadText("include/xbox360ps5/memexport_touch_probe.hpp")
                 .find("\n#define XBOX360PS5_MEMEXPORT_TRAIL") == std::string::npos,
         "(h) fix 278e: the trail is compiled out by default");
  InOrder(ReadText("platform/ps5/crash_report.cpp"),
          {"bool DescribeCodeAddress(uint64_t address, char* out, size_t capacity) {",
           "if (InCode(address)) {", "eboot+0x%llx", "sceKernelVirtualQuery("},
          "fix 278e: host code places by the eboot or the module");
  InOrder(Body(mem, "static void MemexportTouchNotify("),
          {"if (!owners.any_probe || xbox360ps5::memexport_touch::emulating_store) {"},
          "fix 278c: the emulated store's own callbacks do not reach the hook");
  InOrder(Body(mem, "bool PhysicalHeap::TriggerCallbacks("),
          {"if (caller_exact) {", "exact = exact_unwatch::Compute(", "for (auto invalidation_callback :",
           "if (caller_exact) {", "if (!exact.pages) {", "return true;"},
          "fix 278c relies on it: an exact range covering no whole page unprotects and unwatches "
          "nothing");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportDefer("),
          {"wt::BeginDeferral(gate);", "wt::PendingSnapshot().Publish(pieces);",
           "memory_->EnablePhysicalMemoryAccessCallbacks("},
          "fix 278b: the pieces published before the arming, under the lock");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchRefresh() {"),
          {"gate.pass_limit.store(wt_settings_.pass ? wt_settings_.pass_limit : 0,",
           "mt::pass_hook.store(&VulkanCommandProcessor::MemexportPassHook",
           "mt::pass_hook.store(nullptr", "wt::PassLines(gate, pcs, window, wt_settings_.places, map_pc, host_text)"},
          "fix 278b: the hook only while 278 is on, and its line");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX278
  CheckParse();
  CheckCauses();
  CheckOwners();
  CheckGate();
  CheckModel();
  CheckThreads();
  CheckLines();
  CheckPass();
  CheckStores();
  CheckTrail();
  CheckBudgets();
  CheckWriteAll();
  CheckHot();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-wait-touch: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: memexport wait on touch (fix 278); %s\n", summary.c_str());
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("278-memexport-wait-on-touch") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 278 but memexport_wait_touch.hpp is missing\n");
    return 1;
  }
  std::printf("check-memexport-wait-touch: fix 278 left out, nothing to check\n");
  return 0;
#endif
}
