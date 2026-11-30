// SPDX-License-Identifier: MIT
// Host check of fix 238 (tools/source-1.0.2/fixes/238-rest-mode-guard.patch, issue #96): the rest
// guard. Drives the real include/xbox360ps5/rest_guard.hpp (the switch, the packed reading, the
// Tracker's suspend gap, away and grace rules (the long grace after a rest mode, the short one
// after the home screen, steady progress), the breaks, the gates (Stopped at the wake), the exit's
// hold (only a refusal releases it, or 15 s), PlanExit, SampleSecond, the log lines),
// fix 238's parts of hang_watch.hpp (Watcher::Rebase), frame_watch.hpp (FrameWatch::Rebase) and
// frame_cost.hpp (GpuBusy after the GPU's counter restarted), then reads the assembled tree (run
// from its root) for the wiring: every LoadExec quiesces first, the window paints nothing while
// held, the only SIGUSR2 senders are gated, the GPU thread holds and drains without a wait of its
// own, the exit checkpoint asks PlanExit, the pad poll publishes, the monitor never submits, its
// tick never writes or idles a queue (a slow sync read as a rest mode), the queues are idled only
// at an exit, and the Vulkan device is held for the emulator's whole scope (the return to the
// menu's LoadExec too).
// A tree without fix 238 (assemble.py --skip-fix 238) has no rest_guard.hpp: nothing to check,
// unless its SOURCES.json lists fix 238 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/rest_guard.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"tools/source-1.0.2/fixes/238-rest-mode-guard.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 238 as applied, but the tree has no xbox360ps5/rest_guard.hpp\n");
    return 1;
  }
  std::printf("skip check-rest-guard (fix 238 left out of this tree)\n");
  return 0;
}
#else
#include "xbox360ps5/rest_guard.hpp"
#include "xbox360ps5/frame_cost.hpp"
#include "xbox360ps5/frame_watch.hpp"
#include "xbox360ps5/hang_watch.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace rg = xbox360ps5::rest_guard;
namespace hw = xbox360ps5::hang_watch;
namespace fc = xbox360ps5::frame_cost;
using T = rg::Transition;

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

rg::Reading OnTop() {
  rg::Reading r;
  r.valid = true;
  return r;
}
rg::Reading Background(int32_t events = 0) {
  rg::Reading r;
  r.valid = true;
  r.background = true;
  r.events = events;
  return r;
}
rg::Reading Overlaid() {
  rg::Reading r;
  r.valid = true;
  r.overlaid = true;
  return r;
}
rg::Reading Failed() { return rg::Reading(); }

void CheckSwitch() {
  Expect(rg::ParseSwitch("off") == rg::kOff && rg::ParseSwitch(" OFF\r\n") == rg::kOff &&
             rg::ParseSwitch("0\n") == rg::kOff,
         "off and 0, any case, trimmed, turn it off");
  Expect(rg::ParseSwitch("no-hold") == rg::kNoHold && rg::ParseSwitch("  No-Hold\n") == rg::kNoHold,
         "no-hold keeps all but the hold");
  Expect(rg::ParseSwitch("") == rg::kOn && rg::ParseSwitch("on") == rg::kOn && rg::ParseSwitch("offf") == rg::kOn &&
             rg::ParseSwitch("1") == rg::kOn,
         "anything else is on");
}

void CheckPacking() {
  rg::Reading r = Background(-7);
  r.overlaid = true;
  rg::Reading back;
  Expect(rg::UnpackReading(rg::PackReading(r), &back) && back.valid && back.overlaid && back.background &&
             back.events == -7,
         "a reading packs and unpacks");
  Expect(!rg::UnpackReading(0, &back), "nothing published is no reading");
  rg::Reading failed;
  Expect(rg::UnpackReading(rg::PackReading(failed), &back) && !back.valid, "a failed reading stays failed");
  uint8_t record[8] = {0x05, 0, 0, 0, 1, 0, 0, 0};
  xbox360ps5::focus_gate::Status status;
  status.valid = true;
  status.overlaid = true;
  const rg::Reading from = rg::FromStatus(status, record);
  Expect(from.valid && from.overlaid && !from.background && from.events == 5, "eventNum is the record's first int32");
  rg::published.store(0);
  rg::published_ms.store(0);
  rg::Reading fresh;
  Expect(!rg::FreshReading(1000, &fresh), "no published reading: none fresh");
  rg::Publish(1000, Background());
  Expect(rg::FreshReading(1000 + rg::kStaleMs, &fresh) && fresh.background, "a reading 150 ms old is fresh");
  Expect(!rg::FreshReading(1001 + rg::kStaleMs, &fresh), "older is stale (the monitor reads itself)");
  rg::published.store(0);
  rg::published_ms.store(0);
}

void CheckDetector() {
  rg::Tracker t;
  Expect(t.Tick(10000) == 0, "the first tick is no gap");
  Expect(t.Tick(10100) == 0 && t.Tick(10100 + 4999) == 0, "a stop of 4999 ms is no suspend");
  Expect(!t.resumed() && !t.Quiet(), "nothing changed");
  const uint64_t at = 10100 + 4999 + 5000;
  Expect(t.Tick(at) == 5000, "a stop of 5000 ms is a suspend");
  Expect(t.resumed() && t.state() == rg::State::kGrace && t.grace_start() == at,
         "resumed; on top (or unknown) the grace starts at once");
  // A second stop during the grace starts it again (the 20-30 s pause after a wake).
  Expect(t.Tick(at + 8000) == 8000 && t.grace_start() == at + 8000, "a stop during the grace restarts it");
  Expect(t.resumes() == 2, "both stops counted");
  Expect(t.breaks() == 2 && t.grace_after_rest() && t.grace_min_ms() == rg::kGraceMinMs,
         "each resume is a break; the long grace");
  // Ticks from two threads under one lock, in either order: an earlier one is no gap.
  Expect(t.Tick(at + 8000 - 50) == 0 && t.Tick(at + 8100) == 0, "an earlier tick is no gap, nor the next");

  // A gap while away: resumed, still away; the grace starts when the app is back on top.
  rg::Tracker a;
  a.Tick(0);
  a.Read(0, OnTop());
  a.Read(100, Background());
  Expect(a.Read(400, Background()) == T::kAway && a.Away(), "away after 300 ms of background");
  Expect(a.Tick(4628200) == 4628200 && a.resumed() && a.Away(), "a suspend while away: resumed, still away");
  Expect(a.Read(4628300, OnTop()) == T::kBackOnTop && a.state() == rg::State::kGrace &&
             a.grace_start() == 4628300,
         "back on top: the grace starts");
  Expect(a.away_ms() == 4628300 - 100, "away from the first background reading");
  Expect(a.grace_after_rest() && a.grace_min_ms() == 15000 && a.grace_settle_ms() == 5000,
         "a rest mode fell into the away: the long grace");
  Expect(a.breaks() == 3, "away, the resume, back: three breaks");
  // resumed is sticky.
  for (uint64_t now = 4628400; now < 4628400 + 200000; now += 100) a.Advance(now, rg::Progress());
  Expect(a.state() == rg::State::kPresent && a.resumed(), "the grace ends; resumed stays");
}

void CheckAway() {
  rg::Tracker t;
  t.Read(0, OnTop());
  t.Read(100, Background());
  Expect(t.Read(399, Background()) == T::kNone && !t.Quiet(), "299 ms of background: not yet");
  Expect(t.Read(400, Background()) == T::kAway && t.Quiet() && t.away_start() == 100, "300 ms: away");
  Expect(t.Read(500, Background()) == T::kNone, "away only once");

  rg::Tracker flap;
  flap.Read(0, OnTop());
  flap.Read(100, Background());
  flap.Read(116, OnTop());
  Expect(flap.Read(500, Background()) == T::kNone && flap.Read(700, Background()) == T::kNone && !flap.Quiet(),
         "a one-reading flap does nothing; the 300 ms count again from the next background");
  Expect(flap.Read(800, Background()) == T::kAway, "then away after 300 ms");

  rg::Tracker never_on_top;
  for (uint64_t now = 0; now < 2000; now += 16)
    Expect(never_on_top.Read(now, Background()) == T::kNone, "no away before a reading said on top (fail-open)");
  Expect(!never_on_top.Quiet(), "fail-open: never quiet");

  rg::Tracker overlay;
  overlay.Read(0, OnTop());
  for (uint64_t now = 0; now < 2000; now += 16) overlay.Read(now, Overlaid());
  Expect(!overlay.Quiet(), "the control center over the app without a rest: not away (fix 190 rests the pad)");
  overlay.Read(2000, OnTop());
  overlay.Tick(2000);
  overlay.Tick(9000);  // a rest mode
  Expect(overlay.resumed(), "resumed");
  overlay.Read(9000, Overlaid());
  Expect(overlay.Read(9300, Overlaid()) == T::kAway, "after a rest, the overlay is away (PS button > Close)");

  rg::Tracker failing;
  failing.Read(0, OnTop());
  failing.Read(100, Background());
  failing.Read(400, Background());
  Expect(failing.Away(), "away");
  for (int n = 1; n < rg::kMaxFailures; ++n)
    Expect(failing.Read(400 + n, Failed()) == T::kNone && failing.Away(), "a failed reading is no reading");
  Expect(failing.Read(500, Failed()) == T::kBackOnTop && !failing.Away() && failing.unknown(),
         "8 failures in a row: the status is unknown, never away");
  for (uint64_t now = 600; now < 3000; now += 100) failing.Read(now, Failed());
  Expect(!failing.Away(), "unknown stays not away");

  rg::Tracker confirm;
  confirm.Read(0, OnTop());
  Expect(confirm.Confirm(50, Background(3)) == T::kAway && confirm.Away() && confirm.Quiet(),
         "Confirm marks away at once (no 300 ms wait)");
  Expect(confirm.last().events == 3, "the reading kept for the line");
  rg::Tracker confirm_on_top;
  confirm_on_top.Read(0, OnTop());
  Expect(confirm_on_top.Confirm(50, OnTop()) == T::kNone && !confirm_on_top.Quiet(), "Confirm on top: not quiet");
  Expect(confirm_on_top.Confirm(60, Failed()) == T::kNone && !confirm_on_top.Quiet(),
         "Confirm with a failed call: not quiet");
  rg::Tracker confirm_fresh;
  Expect(confirm_fresh.Confirm(50, Background()) == T::kNone, "Confirm keeps fail-open too");
}

// Steps the grace with a tick every 100 ms from `from` to `to`; the UI loop stands still from
// still_from to still_to (inclusive); the GPU thread moves every gpu_every-th tick (0: never).
T StepGrace(rg::Tracker& t, uint64_t from, uint64_t to, uint64_t still_from = UINT64_MAX, bool gpu_moves = true,
            uint64_t* ended = nullptr, uint64_t still_to = 0, uint64_t gpu_every = 1) {
  if (still_to < still_from) still_to = still_from;
  for (uint64_t now = from; now <= to; now += 100) {
    rg::Progress p;
    p.gpu_moved = gpu_moves && gpu_every && (now / 100) % gpu_every == 0;
    if (now >= still_from && now <= still_to) p.ui_moved = false;
    const T step = t.Advance(now, p);
    if (step != T::kNone) {
      if (ended) *ended = now;
      return step;
    }
  }
  return T::kNone;
}

void CheckGrace() {
  const auto fresh = [] {
    rg::Tracker t;
    t.Tick(0);
    t.Tick(6000);  // a suspend: grace from 6000
    return t;
  };
  {
    rg::Tracker t = fresh();
    uint64_t ended = 0;
    Expect(StepGrace(t, 6100, 6000 + 14900) == T::kNone && t.Quiet(), "not over before 15 s, even with progress");
    Expect(StepGrace(t, 6000 + 15000, 6000 + 16000, UINT64_MAX, true, &ended) == T::kGraceOver &&
               ended == 6000 + 15000,
           "over at 15 s after 5 s of steady progress");
    Expect(!t.Quiet() && t.epoch() == 1 && t.grace_ms() == 15000, "the epoch moves once; 15 s of grace");
  }
  {
    rg::Tracker t = fresh();
    uint64_t ended = 0;
    Expect(StepGrace(t, 6100, 6000 + 30000, 6000 + 14000, true, &ended) == T::kGraceOver && ended == 6000 + 15000,
           "one unmoved tick (a frame bound by its fences) is still steady");
  }
  {
    // The UI loop stands 13.0-14.5 s (last moved at 12.9 s): unsteady from 14.0 s to 14.5 s.
    rg::Tracker t = fresh();
    uint64_t ended = 0;
    Expect(StepGrace(t, 6100, 6000 + 30000, 6000 + 13000, true, &ended, 6000 + 14500) == T::kGraceOver &&
               ended == 6000 + 19500,
           "a stand of over 1 s moves the end 5 s past it");
  }
  {
    // 1.0 s exactly between two moves is steady; the GPU thread moves once a second.
    rg::Tracker t = fresh();
    uint64_t ended = 0;
    Expect(StepGrace(t, 6100, 6000 + 30000, UINT64_MAX, true, &ended, 0, 10) == T::kGraceOver &&
               ended == 6000 + 15000,
           "a GPU thread that moves once a second is steady");
    rg::Tracker slow = fresh();
    Expect(StepGrace(slow, 6100, 6000 + 130000, UINT64_MAX, true, &ended, 0, 12) == T::kGraceCapped,
           "one that moves every 1.2 s is not: the cap");
  }
  {
    rg::Tracker t = fresh();
    uint64_t ended = 0;
    Expect(StepGrace(t, 6100, 6000 + 130000, UINT64_MAX, false, &ended) == T::kGraceCapped &&
               ended == 6000 + 120000,
           "without progress the grace ends at the 120 s cap");
    Expect(t.epoch() == 1 && t.grace_ticks() > 1000 && t.gpu_moved_ticks() == 0 && t.ui_moved_ticks() == t.grace_ticks(),
           "the cap's counts");
    Expect(t.Advance(6000 + 130100, rg::Progress()) == T::kNone && t.epoch() == 1, "no grace: Advance does nothing");
  }
  {
    // The no-game-loop case: Progress's defaults (moved) end the grace at 15 s.
    rg::Tracker t = fresh();
    uint64_t ended = 0;
    Expect(StepGrace(t, 6100, 6000 + 20000, UINT64_MAX, true, &ended) == T::kGraceOver && ended == 6000 + 15000,
           "no game loop counts as moving");
  }
  {
    // A second rest during the grace starts it again; one epoch for both.
    rg::Tracker t = fresh();
    StepGrace(t, 6100, 6000 + 10000);
    t.Tick(6000 + 10000);
    t.Tick(6000 + 40000);  // 30 s pause after the wake
    uint64_t ended = 0;
    Expect(StepGrace(t, 6000 + 40100, 6000 + 80000, UINT64_MAX, true, &ended) == T::kGraceOver &&
               ended == 6000 + 55000,
           "a stop in the grace starts it again");
    Expect(t.epoch() == 1, "one epoch");
  }
  {
    // The home screen without a rest mode: the short grace, 3 s and 2 s of steady progress.
    rg::Tracker t;
    t.Tick(0);
    t.Read(0, OnTop());
    t.Read(100, Background());
    Expect(t.Read(400, Background()) == T::kAway && t.breaks() == 1, "away: a break");
    for (uint64_t now = 100; now <= 30000; now += 100) t.Tick(now);
    Expect(t.Read(30000, OnTop()) == T::kBackOnTop && !t.grace_after_rest() && t.grace_min_ms() == 3000 &&
               t.grace_settle_ms() == 2000 && t.breaks() == 2,
           "back without a rest: the short grace, a break");
    uint64_t ended = 0;
    Expect(StepGrace(t, 30100, 40000, UINT64_MAX, true, &ended) == T::kGraceOver && ended == 33000,
           "over at 3 s with steady progress");
    Expect(t.epoch() == 1 && !t.Quiet(), "the epoch moves");
  }
  {
    // A short grace that a rest mode interrupts becomes the long one.
    rg::Tracker t;
    t.Tick(0);
    t.Read(0, OnTop());
    t.Read(100, Background());
    t.Read(400, Background());
    t.Tick(1000);
    Expect(t.Read(1000, OnTop()) == T::kBackOnTop && !t.grace_after_rest(), "short");
    t.Tick(2000);
    Expect(t.Tick(9000) == 7000 && t.grace_after_rest() && t.grace_start() == 9000, "a rest in it: long, from the wake");
    uint64_t ended = 0;
    Expect(StepGrace(t, 9100, 40000, UINT64_MAX, true, &ended) == T::kGraceOver && ended == 9000 + 15000,
           "and it ends at 15 s");
    // An away after the rest, without a new one: the short grace again.
    t.Read(50000, Background());
    t.Read(50300, Background());
    Expect(t.Away(), "away");
    Expect(t.Read(51000, OnTop()) == T::kBackOnTop && !t.grace_after_rest(), "back: short (no rest in this away)");
  }
}

void CheckGates() {
  Expect(!rg::Enabled() && rg::mode.load() == rg::kOff, "off until the title starts it");
  Expect(!rg::SignalsQuiet() && !rg::HoldGpu() && !rg::HoldFlips(), "off: every gate open");
  rg::BeforeExit("nothing set");  // no hook: nothing happens
  Expect(!rg::ReleaseExitHold(), "no exit hold to release");
  rg::quiet.store(true);
  Expect(rg::SignalsQuiet(), "quiet: no signals");
  rg::quiet.store(false);
  rg::resumed.store(true);
  Expect(rg::SignalsQuiet(), "after a rest: no signals for the rest of the process");
  rg::resumed.store(false);
  static int hooked = 0;
  rg::before_exit.store([](const char*) { ++hooked; });
  rg::BeforeExit("LoadExec");
  Expect(hooked == 1, "BeforeExit calls the title's hook");
  rg::before_exit.store(nullptr);
  rg::exit_hold.store(true);
  rg::hold_requested.store(true);
  Expect(rg::HoldGpu() && rg::HoldFlips(), "the exit's hold holds the GPU and the flips");
  Expect(rg::ReleaseExitHold() && !rg::HoldGpu() && !rg::exit_hold.load(), "a refused LoadExec releases it");
  // Only an error releases the exit's hold; the monitor lets go 15 s later.
  Expect(!rg::RefusedLoadExec(0) && rg::RefusedLoadExec(-2147352567) && rg::RefusedLoadExec(1),
         "LoadExec's 0 keeps the hold, an error releases it");
  Expect(!rg::ExitHoldExpired(1000, 0) && !rg::ExitHoldExpired(1000 + 14999, 1000) &&
             rg::ExitHoldExpired(1000 + 15000, 1000) && !rg::ExitHoldExpired(500, 1000),
         "the exit's hold expires 15 s after it was taken");
  // The wake: the monitor's last tick 5 s old or more is quiet, before it ran.
  rg::last_tick_ms.store(0);
  Expect(!rg::Stopped(1000000) && !rg::QuietAt(1000000), "no monitor: never stopped");
  rg::last_tick_ms.store(1000);
  Expect(!rg::Stopped(1000 + 4999) && rg::Stopped(1000 + 5000) && rg::QuietAt(1000 + 5000) && !rg::Stopped(900),
         "a tick 5 s old: stopped");
  rg::last_tick_ms.store(rg::SteadyMs() - 6000);
  Expect(rg::SignalsQuiet(), "stopped: no signals");
  rg::last_tick_ms.store(rg::SteadyMs());
  Expect(!rg::SignalsQuiet(), "ticking: signals as before");
  rg::last_tick_ms.store(0);
  Expect(rg::SteadyMs() >= hw::NowMs() - 1 && rg::SteadyMs() <= hw::NowMs() + 1000, "one clock with the hang watch");
  // The one-second sample.
  using K = rg::SampleKind;
  uint32_t seen = 0;
  Expect(rg::SampleSecond(false, false, false, 0, &seen) == K::kCount, "on top, no break: the second counts");
  Expect(rg::SampleSecond(true, true, false, 1, &seen) == K::kSkip && seen == 1, "away: skipped");
  Expect(rg::SampleSecond(true, true, false, 1, &seen) == K::kSkip, "still away: skipped");
  Expect(rg::SampleSecond(false, true, false, 2, &seen) == K::kSkip && seen == 2, "the second that spans the return: skipped");
  Expect(rg::SampleSecond(false, true, false, 2, &seen) == K::kNoVerdicts, "in the grace: counted, no verdicts");
  Expect(rg::SampleSecond(false, false, true, 2, &seen) == K::kSkip, "stopped (the wake before the tick): skipped");
  Expect(rg::SampleSecond(false, true, false, 3, &seen) == K::kSkip && seen == 3, "a resume while on top: skipped");
  Expect(rg::SampleSecond(false, false, false, 3, &seen) == K::kCount, "the grace over: counted as before");
}

void CheckExitPlan() {
  auto plan = rg::PlanExit(true, false, 9999, true, false);
  Expect(!plan.quiesce && plan.checkpoint, "no rest mode: no quiesce, the checkpoint as before");
  plan = rg::PlanExit(false, true, 9999, true, false);
  Expect(!plan.quiesce && plan.checkpoint, "off: nothing changes");
  plan = rg::PlanExit(true, true, 0, false, false);
  Expect(plan.quiesce && plan.checkpoint, "after a rest: quiesce; a moving GPU thread keeps the checkpoint");
  plan = rg::PlanExit(true, true, 1999, true, false);
  Expect(plan.checkpoint, "in a call for under 2 s: the checkpoint");
  plan = rg::PlanExit(true, true, 2000, false, false);
  Expect(plan.checkpoint, "unmoved but in no call: the checkpoint");
  plan = rg::PlanExit(true, true, 2000, true, false);
  Expect(!plan.checkpoint && std::string(plan.why).find("GPU thread") != std::string::npos,
         "after a rest, in a call and unmoved for 2 s: skipped");
  plan = rg::PlanExit(true, false, 0, false, true);
  Expect(!plan.checkpoint && !plan.quiesce, "a guest crash skips the checkpoint as before");
}

// A thread in a watched call that began long before (the main thread's slot).
void CheckWatcherRebase() {
  hw::NameThread("gpu");
  hw::Slot* slot = hw::ThisThread();
  Expect(slot != nullptr, "a slot for this thread");
  if (!slot) return;
  const uint64_t base = hw::NowMs() + 1000000;
  {
    hw::InCall call("fence");
    slot->since_ms.store(base - 100000);
    hw::Watcher watcher;
    hw::ui_loop.Mark(hw::kUiPaint);
    watcher.Observe(base - 50);
    watcher.Rebase(base);
    Expect(!watcher.hung(), "rebased: no episode");
    hw::ui_loop.Mark(hw::kUiPaint);
    Expect(watcher.Observe(base + 100).lines.empty(), "a call from before the rebase: 100 ms counted only");
    hw::ui_loop.Mark(hw::kUiPaint);
    auto step = watcher.Observe(base + 250);
    Expect(step.probe && !step.lines.empty(), "past 200 ms from the rebase: the report");
    bool ms_from_rebase = false;
    for (const auto& line : step.lines)
      if (line.find("in fence for 250 ms") != std::string::npos) ms_from_rebase = true;
    Expect(ms_from_rebase, "the call's age is measured from the rebase");
    // An episode in progress ends without a line.
    watcher.Rebase(base + 300);
    Expect(!watcher.hung(), "a rebase ends the episode");
    // No report while the caller skips Observe (it is quiet): nothing to check but that a later
    // Observe after a rebase starts again from it.
    watcher.Rebase(base + 60000);
    hw::ui_loop.Mark(hw::kUiPaint);
    Expect(watcher.Observe(base + 60100).lines.empty(), "a minute without Observe, then a rebase: nothing");
  }
  {
    // Without a rebase nothing changes: the age from the call's start.
    hw::InCall call("fence");
    slot->since_ms.store(base - 300);
    hw::Watcher watcher;
    hw::ui_loop.Mark(hw::kUiPaint);
    watcher.Observe(base - 1000);
    hw::ui_loop.Mark(hw::kUiPaint);
    auto step = watcher.Observe(base);
    bool same = false;
    for (const auto& line : step.lines)
      if (line.find("in fence for 300 ms") != std::string::npos) same = true;
    Expect(step.probe && same, "without a rebase a call's age is as before");
  }
  {
    // The UI loop's stop counts from the rebase too.
    hw::Watcher watcher;
    watcher.Observe(base);
    watcher.Rebase(base + 50000);
    Expect(watcher.Observe(base + 50900).lines.empty(), "0.9 s after the rebase: no UI stop");
    Expect(!watcher.Observe(base + 51100).lines.empty(), "1.1 s: the UI stop");
  }
}

void CheckFrameWatch() {
  xbox360ps5::FrameWatch watch(100, 0);
  watch.Observe(101, 1);
  watch.Rebase(101, 4628);  // a 4628 s "second"
  Expect(watch.Observe(101, 4628 + 14) == xbox360ps5::FrameWatch::none, "14 s after the rebase: no capture");
  Expect(watch.Observe(101, 4628 + 15) == xbox360ps5::FrameWatch::capture, "15 s: the capture as before");
  watch.Rebase(101, 5000);
  Expect(watch.Observe(102, 5001) == xbox360ps5::FrameWatch::none, "a capture in progress is dropped");
  xbox360ps5::FrameWatch plain(100, 0);
  plain.Observe(101, 1);
  Expect(plain.Observe(101, 4628) == xbox360ps5::FrameWatch::capture, "without the rebase: the stale capture");
}

void CheckGpuBusy() {
  fc::totals.gpu_busy_ns = fc::totals.gpu_samples = fc::totals.submissions = 0;
  fc::gpu_counter_restarts.store(0);
  fc::GpuBusy busy;
  busy.SetPeriod(10.0, 64);  // 10 ns a tick: a second is 1e8 ticks
  const uint64_t high = 50000000000ull;
  Expect(busy.Add(high, high + 100) == 1000, "busy before the rest");
  // Going back by less than a second: an overlap, as before.
  Expect(busy.Add(high - 1000, high + 50) == 0 && fc::gpu_counter_restarts.load() == 0,
         "back by under a second: today's behaviour");
  // After a rest the counter restarted far lower.
  Expect(busy.Add(5000, 5100) == 1000, "a restarted counter is measured again at once");
  Expect(fc::gpu_counter_restarts.load() == 1, "the restart is counted");
  Expect(busy.Add(5200, 5300) == 1000 && fc::gpu_counter_restarts.load() == 1, "and on from there");
  fc::GpuBusy plain;
  plain.SetPeriod(1.0, 64);
  Expect(plain.Add(0, 100) == 100 && plain.Add(50, 150) == 50 && plain.Add(120, 140) == 0,
         "check-frame-cost's union is unchanged");
}

bool Fits(const std::string& line, size_t limit) { return !line.empty() && line.size() < limit; }

void CheckLines() {
  const std::vector<std::string> lines = {
      rg::StartLine(rg::kOn, true), rg::StartLine(rg::kOn, false), rg::StartLine(rg::kNoHold, true), rg::OffLine(),
      rg::AwayLine(123.4, Background(9), true), rg::AwayLine(1, Overlaid(), false), rg::ResumedLine(4628200),
      rg::BackOnTopLine(37000, true), rg::BackOnTopLine(37000, false), rg::GraceOverLine(15000, 5000, 4700.2),
      rg::GraceCappedLine(12, 0, 1200, 4800), rg::DrainedLine(12, 41000, 41000), rg::HeldNoGpuLine(),
      rg::NotDrainedLine(40998, 41000), rg::NotStoppedLine("submit", 2100),
      rg::NotStoppedLine(nullptr, 0), rg::ReleasedLine(37000, 2312), rg::ExitStillRunningLine(15000),
      rg::ExitQuiescedLine("PROCESS LoadExec(exit) from canary_game_main.cpp:5124", 0, true, 0, 0, -2, 3),
      rg::CounterRestartLine(1), rg::StallQuietLine(), rg::StallNoProbesLine(), rg::MeasureQuietLine(),
      rg::CheckpointSkippedLine(2400, "fence"), rg::CheckpointSkippedLine(2400, nullptr),
      rg::ExitQuiescedLine("PROCESS LoadExec(exit) from canary_game_main.cpp:5124", 40, true, 41000, 41000, 6, 52),
      rg::ExitNotQuiescedLine(false, false), rg::ExitRefusedLine(-2147352567)};
  for (const auto& line : lines) Expect(Fits(line, 399), "a line fits its buffer, uncut: " + line);
  const std::vector<std::string> hang = {rg::HangQuietLine(), rg::HangDueAwayLine(), rg::HangWatchingAgainLine(4712.5),
                                         rg::HangNoProbesLine()};
  for (const auto& line : hang)
    Expect(Fits(line, 380) && line.rfind("HANG watch (fix 238): ", 0) == 0, "a hang-watch line fits HangWatchRaw: " + line);
  Expect(rg::StartLine(rg::kOn, true) ==
             "Rest guard (fix 238): on; a tick every 100 ms, a stop of 5 s or more is a suspend; grace 15 s after a "
             "rest mode (3 s after the home screen), then 5 s (2 s) of steady progress, 120 s at most; GPU and picture "
             "held while away; status call found",
         "the start line");
  Expect(rg::AwayLine(123.4, Background(9), true) ==
             "Rest guard (fix 238): away at +123.4 s (the system is in front: background 1, overlaid 0, eventNum 9); "
             "GPU work and the picture are held",
         "the away line");
  Expect(rg::AwayLine(1, Overlaid(), false).find("; nothing held (no-hold)") != std::string::npos, "no-hold's away");
  Expect(rg::ResumedLine(4628200).find("resumed after 4628.2 s") != std::string::npos, "the resume's length");
  Expect(rg::BackOnTopLine(37000, true).find("back on top after 37.0 s away (a rest mode fell into it); watchdogs "
                                             "quiet for at least 15 s and until the game moves steadily for 5 s") !=
             std::string::npos,
         "back on top after a rest");
  Expect(rg::BackOnTopLine(37000, false).find("(no rest mode); watchdogs quiet for at least 3 s and until the game moves "
                                              "steadily for 2 s") != std::string::npos,
         "back on top from the home screen");
  Expect(rg::GraceOverLine(2000 + 1000, 2000, 4700.2).find("grace over after 3.0 s (UI loop and GPU thread moving for 2 s)") !=
                 std::string::npos &&
             rg::GraceOverLine(15000, 5000, 4700.2).find("measure from +4700.2 s") != std::string::npos,
         "the grace's end");
  Expect(rg::DrainedLine(12, 41000, 41000) ==
             "GPU hold (fix 238): the GPU thread stopped taking work; drained in 12 ms (submission 41000 of 41000 "
             "complete)",
         "the drain line: no queue idled while away");
  Expect(rg::ExitQuiescedLine("x", 0, true, 0, 0, -2, 3).find("no Vulkan device to idle (the graphics system is gone)") !=
             std::string::npos,
         "an exit after main returned says why there is no device");
  Expect(rg::ExitRefusedLine(-2147352567) == "Exit (fix 238): LoadExec refused (80020009); the hold is released",
         "the refusal's code");
  Expect(rg::NotStoppedLine("submit", 2100).find("(it is in submit for 2100 ms)") != std::string::npos, "stuck call");
  Expect(rg::ReleasedLine(37000, 2312).find("released after 37.0 s held; the picture resumes (2312 paints skipped)") !=
             std::string::npos,
         "the release");
  Expect(rg::ExitQuiescedLine("PROCESS LoadExec(exit) from canary_game_main.cpp:5124", 40, true, 41000, 41000, 6, 52)
                 .find("quiescing before PROCESS LoadExec(exit) from canary_game_main.cpp:5124: GPU thread stopped in "
                       "40 ms (drained: yes, submission 41000 of 41000), queues idle in 6 ms; quiesced in 52 ms") !=
             std::string::npos,
         "the exit line");
  Expect(rg::ExitNotQuiescedLine(true, false).find("not quiesced within 3000 ms (GPU thread stopped: yes, queues idle: "
                                                   "no); exiting anyway") != std::string::npos,
         "the exit's bound");
}

std::string ReadFile(const char* path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  std::string s = text.str();
  std::string out;
  out.reserve(s.size());
  for (char c : s)
    if (c != '\r') out += c;
  return out;
}
size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
  return n;
}
// The text from `start` to the first `end` after it ("" when either is missing).
std::string Between(const std::string& text, const std::string& start, const std::string& end) {
  const size_t a = text.find(start);
  if (a == std::string::npos) return "";
  const size_t b = text.find(end, a + start.size());
  if (b == std::string::npos) return "";
  return text.substr(a, b - a);
}
bool Before(const std::string& text, const std::string& first, const std::string& second) {
  const size_t a = text.find(first), b = text.find(second);
  return a != std::string::npos && b != std::string::npos && a < b;
}

void CheckTreeWiring() {
  const std::string main_cpp = ReadFile("src/canary_game_main.cpp");
  const std::string crash = ReadFile("platform/ps5/crash_report.cpp");
  const std::string title_switch = ReadFile("src/title_switch.cpp");
  const std::string cp = ReadFile(".deps/xenia-canary/src/xenia/gpu/command_processor.cc");
  const std::string cp_h = ReadFile(".deps/xenia-canary/src/xenia/gpu/command_processor.h");
  const std::string vk = ReadFile(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  if (main_cpp.empty() || crash.empty() || title_switch.empty() || cp.empty() || cp_h.empty() || vk.empty()) {
    std::printf("FAIL: the tree's files not found (run from the assembled tree's root)\n");
    ++failures;
    return;
  }
  Expect(main_cpp.find("#include \"xbox360ps5/rest_guard.hpp\"") != std::string::npos, "the title includes the guard");

  // Every LoadExec of the title goes through LoadExecLogged, which quiesces first.
  const std::string loadexec = Between(main_cpp, "int LoadExecLogged(", "\n}\n");
  Expect(Before(loadexec, "xbox360ps5::rest_guard::BeforeExit(text);", "xbox360ps5::Stage(text);") &&
             Before(loadexec, "xbox360ps5::rest_guard::BeforeExit(text);", "(sceSystemServiceLoadExec)(path, argv)"),
         "LoadExecLogged calls BeforeExit before Stage and LoadExec");
  Expect(Before(loadexec, "(sceSystemServiceLoadExec)(path, argv)",
                "if (xbox360ps5::rest_guard::RefusedLoadExec(result) && xbox360ps5::rest_guard::ReleaseExitHold())") &&
             loadexec.find("~RefusedRelease") == std::string::npos,
         "only a refused LoadExec (an error) releases the hold, after it returned");
  Expect(main_cpp.find("#define sceSystemServiceLoadExec(path, argv) LoadExecLogged(path, argv, __LINE__)") !=
             std::string::npos,
         "every later LoadExec goes through the macro");
  Expect(Count(main_cpp, "(sceSystemServiceLoadExec)(") == 1, "no LoadExec bypasses the macro");
  Expect(Before(main_cpp, "namespace rest238 {", "int LoadExecLogged("), "the monitor comes before LoadExecLogged");

  // The monitor: no probe submission, no fence, no wait on one; started after the log is set up.
  const std::string monitor = Between(main_cpp, "namespace rest238 {", "}  // namespace rest238");
  Expect(!monitor.empty(), "namespace rest238 found");
  for (const char* banned : {"vkQueueSubmit", "vkCreateFence", "vkWaitForFences", "AwaitAllQueueOperationsCompletion"})
    Expect(monitor.find(banned) == std::string::npos, std::string("the monitor never calls ") + banned);
  Expect(monitor.find("vkQueueWaitIdle(") != std::string::npos, "the queues are idled with vkQueueWaitIdle");
  // The tick: decisions only (finding: a slow sync or an idle wait on it read as a rest mode).
  const std::string tick = Between(monitor, "void Monitor() {", "\n}\n");
  Expect(!tick.empty() && tick.find("TickLocked(now, lines);") != std::string::npos && tick.find("Queue(lines);") != std::string::npos,
         "the monitor ticks and queues its lines");
  for (const char* banned : {" Line(", " Lines(", "StageBlock(", "QueuesIdle(", "WatchHold(", "DeviceMutex()", "XELOG"})
    Expect(tick.find(banned) == std::string::npos, std::string("the monitor's tick never calls ") + banned);
  const std::string tick_locked = Between(monitor, "void TickLocked(", "\n}\n");
  Expect(tick_locked.find("tracker.Tick(now_ms)") != std::string::npos &&
             tick_locked.find("rg::last_tick_ms.store(now_ms") != std::string::npos,
         "TickLocked ticks and publishes the tick's time");
  const std::string confirm = Between(monitor, "bool Confirm() {", "\n}\n");
  Expect(Before(confirm, "TickLocked(now, lines);", "tracker.Confirm(now, ReadStatus())") &&
             confirm.find("Queue(lines);") != std::string::npos,
         "Confirm checks the gap first (the wake before the monitor's tick)");
  const std::string writer = Between(monitor, "void Writer() {", "\n}\n");
  Expect(writer.find("Lines(taken);") != std::string::npos && writer.find("WatchHold(NowMs());") != std::string::npos,
         "the writer writes the lines and watches the hold");
  Expect(monitor.find("std::thread(Writer).detach();") != std::string::npos, "the writer starts");
  const std::string watch_hold = Between(monitor, "void WatchHold(uint64_t now) {", "\n}\n");
  Expect(!watch_hold.empty() && watch_hold.find("QueuesIdle(") == std::string::npos,
         "while away no queue is idled (only the GPU thread's own drain)");
  const std::string quiesce = Between(monitor, "void QuiesceBeforeExit(const char* why) {", "\n}\n");
  Expect(quiesce.find("QueuesIdle(left)") != std::string::npos && quiesce.find("rg::exit_hold_ms.store(start);") != std::string::npos &&
             quiesce.find("FlushQueued();") != std::string::npos,
         "the exit's quiesce idles the queues, times its hold and writes the queued lines");
  Expect(Count(monitor, "QueuesIdle(") == 2, "QueuesIdle: its definition and the exit's call only");
  Expect(tick.find("rg::ExitHoldExpired(now, exit_since) && rg::ReleaseExitHold()") != std::string::npos,
         "the monitor lets go of an exit's hold 15 s on");
  Expect(monitor.find("XBOX360PS5_DATA_ROOT \"/rest-guard.txt\"") != std::string::npos, "the switch file");
  Expect(monitor.find("rg::before_exit.store(&QuiesceBeforeExit") != std::string::npos, "the exit hook is set");
  Expect(Before(main_cpp, "XELOGW(\"Logs: {}\", game_log->session.Path().string());", "rest238::Start();"),
         "the monitor starts after the Logs line");
  Expect(Count(main_cpp, "rest238::Holding rest_holding(") == 1, "the Vulkan device is held for it, once");
  Expect(Before(main_cpp, "XELOGI(\"ENGINE SETUP {:08X}\", status);", "rest238::Holding rest_holding(") &&
             Before(main_cpp, "rest238::Holding rest_holding(", "if (status) { recover_gl_initialization(); result = 4; }") &&
             Before(main_cpp, "rest238::Holding rest_holding(", "XELOGI(\"ENGINE RESTART\");"),
         "held in the emulator's scope, from its setup: the return to the menu's LoadExec comes before it ends");

  // Paint: nothing while held.
  const std::string paint = Between(main_cpp, "  void Paint() {", "\n  }\n");
  Expect(Before(paint, "xbox360ps5::rest_guard::HoldFlips()", "OnPaint();") && paint.find("usleep(16000);") != std::string::npos,
         "NativeWindow::Paint skips while held, a frame's time");

  // The pad: the status call and the reading.
  const std::string poll = Between(main_cpp, "void PollFocus(", "\n  }\n");
  Expect(Before(poll, "status_call_(record.data())", "rest238::Publish(now_ms, status, record.data());"),
         "PollFocus publishes its reading");
  Expect(main_cpp.find("rest238::SetStatusCall(status_call_);") != std::string::npos, "the monitor gets the status call");

  // The hang watch.
  const std::string run = Between(main_cpp, "  void Run() {\n    namespace hw = xbox360ps5::hang_watch;", "\n  }\n  // The command processor's ring");
  Expect(Before(run, "if (xbox360ps5::rest_guard::QuietAt(now)) {", "auto step = watcher.Observe(now);"),
         "the hang watch is quiet before it observes (at the wake too)");
  Expect(Before(run, "auto step = watcher.Observe(now);", "if (step.probe && rest238::Confirm())") &&
             Before(run, "if (step.probe && rest238::Confirm())", "HangWatchRawBatch(step.lines);"),
         "a due report is confirmed against the status first");
  Expect(run.find("watcher.Rebase(now);") != std::string::npos, "the watch rebases");
  Expect(run.find("if (rest_resumed) break;") != std::string::npos && run.find("if (!rest_resumed)") != std::string::npos,
         "after a rest no probes and no shader dumps");

  // The STALL report, the measurement, the frame watch, the sample.
  const std::string stall = Between(main_cpp, "void ReportStall(xe::Emulator& emulator, int pass) {", "\n}\n");
  Expect(Before(stall, "if (xbox360ps5::rest_guard::SignalsQuiet())", "xbox360ps5::ProbeThread("),
         "ReportStall probes no thread after a rest");
  const std::string measure = Between(main_cpp, "void MeasurePerformance(xe::Emulator& emulator, float fps) {", "\n}\n");
  Expect(Before(measure, "xbox360ps5::rest_guard::SignalsQuiet()", "xbox360ps5::SampleThread("),
         "MeasurePerformance samples no thread after a rest");
  Expect(Before(main_cpp, "case xbox360ps5::FrameWatch::capture:\n                if (rest238::Confirm())",
                "ReportStall(emulator, 1);"),
         "the STALL capture is confirmed first");
  Expect(main_cpp.find("rest_sample = rg::SampleSecond(") != std::string::npos &&
             main_cpp.find("rg::Stopped(rg::SteadyMs())") != std::string::npos &&
             main_cpp.find("frame_watch.Rebase(sampled_frames,") != std::string::npos,
         "the one-second sample skips the seconds of an away, a return or a rest and rebases the frame watch");
  Expect(main_cpp.find("if (rest_sample == xbox360ps5::rest_guard::SampleKind::kCount)  // fix 238: no verdict in the "
                           "grace\n                xbox360ps5::auto_scale::session().watch.Gpu(") != std::string::npos &&
             main_cpp.find("if (rest_sample == xbox360ps5::rest_guard::SampleKind::kCount)\n              "
                           "NoteAutoScaleVerdict(xbox360ps5::auto_scale::session().watch.Second(") != std::string::npos,
         "in the grace the frame rate counts but the automatic scale gets no verdict");

  // The exit checkpoint asks PlanExit after a rest.
  const std::string checkpoint = Between(main_cpp, "void CheckpointExitCache(", "RequestPipelineCacheSnapshot()");
  Expect(checkpoint.find("rg::PlanExit(") != std::string::npos && checkpoint.find("CheckpointSkippedLine(") != std::string::npos,
         "CheckpointExitCache calls PlanExit");

  // The only SIGUSR2 senders start with the gate.
  Expect(Count(crash, "pthread_kill(") == 2, "two SIGUSR2 senders in crash_report.cpp");
  Expect(crash.find("bool SampleThread(void* thread, ThreadSample* out) {\n  // Fix 238") != std::string::npos &&
             Before(Between(crash, "bool SampleThread(", "\n}\n"), "if (xbox360ps5::rest_guard::SignalsQuiet()) return false;",
                    "pthread_kill("),
         "SampleThread starts with the gate");
  Expect(crash.find("void ProbeThread(void* thread, const char* name) {\n  if (xbox360ps5::rest_guard::SignalsQuiet()) return;") !=
             std::string::npos,
         "ProbeThread starts with the gate");

  // The disc-read-failure relaunch.
  Expect(Before(title_switch, "xbox360ps5::rest_guard::BeforeExit(", "sceSystemServiceLoadExec(\"/app0/eboot.bin\", nullptr)"),
         "RelaunchInto quiesces before its LoadExec");
  Expect(title_switch.find("if (xbox360ps5::rest_guard::RefusedLoadExec(refused) && xbox360ps5::rest_guard::ReleaseExitHold())") !=
             std::string::npos,
         "RelaunchInto releases the hold only on an error");

  // The GPU thread.
  const std::string worker = Between(cp, "void CommandProcessor::WorkerThreadMain() {", "\n}\n");
  Expect(Before(worker, "while (worker_running_) {", "if (xbox360ps5::rest_guard::HoldGpu()) {\n      HoldWhileAway();"),
         "WorkerThreadMain holds at the top of its loop");
  Expect(worker.find("!xbox360ps5::rest_guard::HoldGpu());") != std::string::npos, "an idle GPU thread reaches the hold");
  Expect(worker.find("if (!worker_running_ || !pending_fns_.empty() ||\n          xbox360ps5::rest_guard::HoldGpu()) {") !=
             std::string::npos,
         "after the idle wait a hold goes back to the loop's top, not to the ring");
  const std::string hold = Between(cp, "void CommandProcessor::HoldWhileAway() {", "\n}\n");
  Expect(hold.find("DrainForRestHold(rg::kDrainMs,") != std::string::npos && hold.find("pending_fns_.pop();") != std::string::npos &&
             hold.find("gpu_thread.Mark(xbox360ps5::hang_watch::kGpuIdle);") != std::string::npos &&
             hold.find("rg::gpu_parked.store(true") != std::string::npos,
         "HoldWhileAway drains, parks, runs queued calls and keeps the beat");
  Expect(hold.find("ExecutePrimaryBuffer") == std::string::npos && hold.find("IssueSwap") == std::string::npos,
         "a parked thread takes no ring data");
  Expect(cp_h.find("virtual bool DrainForRestHold(uint64_t bound_ms, uint64_t* completed, uint64_t* target)") !=
             std::string::npos,
         "the drain's interface");
  const std::string drain = Between(vk, "bool VulkanCommandProcessor::DrainForRestHold(", "\n}\n");
  Expect(!drain.empty(), "VulkanCommandProcessor::DrainForRestHold found");
  for (const char* banned : {"AwaitAllQueueOperationsCompletion", "CheckSubmissionCompletion", "AwaitSubmissionDrained",
                             "vkWaitForFences", "vkQueueWaitIdle", "DrainAsyncSubmit", "BeginSubmission"})
    Expect(drain.find(banned) == std::string::npos, std::string("the drain never waits unbounded: no ") + banned);
  Expect(drain.find("PollCompletedSubmission();") != std::string::npos && drain.find("EndSubmission(false);") != std::string::npos &&
             drain.find("< until") != std::string::npos,
         "the drain ends the submission and polls within its bound");
}

}  // namespace

int main() {
  CheckSwitch();
  CheckPacking();
  CheckDetector();
  CheckAway();
  CheckGrace();
  CheckGates();
  CheckExitPlan();
  CheckWatcherRebase();
  CheckFrameWatch();
  CheckGpuBusy();
  CheckLines();
  CheckTreeWiring();
  if (failures) {
    std::printf("check-rest-guard: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("check-rest-guard: all checks passed");
  return 0;
}
#endif
