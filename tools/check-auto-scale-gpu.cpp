// SPDX-License-Identifier: MIT
// Fix 206 (tools/source-1.0.2/fixes/206-auto-scale-cpu-bound.patch): Automatic resolution scale's
// speed rule (fix 163) says 1x only when the host GPU is the limit at 2x. The Sims 3 (454108E2) got
// "1x speed: median 27.9" on 1.0.8 although 1x was no faster: the GPU command thread's own CPU work
// set its frame and the host GPU was busy about 45% of the time at 2x.
//  (a) include/xbox360ps5/auto_scale.hpp's watch fed every second with the swaps and the GPU (busy
//      share, frames-in-flight share): The Sims 3's verdict windows (28.5 27.9 28.0 27.7 28.5 27.7)
//      at its 2x busy share (run 1 of research/sims3-perf-108: 445-461 ms/s) keep 2x, with the reason
//      once; Red Dead Redemption's 20 a second at 40% too; a GPU-bound game (GTA IV's 2x busy share,
//      85%) under 28 gets the verdict, so does a GPU thread waiting for frames in flight; the limits
//      just above and under 70% and 40%; no GPU timestamps, or too few windows with them: fix 163's rule; a GPU sample
//      covers one second only; after a hold the watch goes on (a later GPU-bound stretch decides, a
//      memory floor still decides); a game at 30 is not held back;
//  (b) the tree: canary_game_main.cpp feeds the GPU's second (fix 49's busy time, samples and frames
//      in flight waits, with the timestamps flag) before the swaps, and logs the hold once.
// Run from the assembled tree's root.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/auto_scale.hpp"

namespace {
int failures = 0;
void Expect(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++failures;
}
std::string Squeezed(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::stringstream text;
  text << input.rdbuf();
  std::string out;
  for (char c : text.str())
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
  return out;
}
std::string Squeeze(const std::string& text) {
  std::string out;
  for (char c : text)
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
  return out;
}

#if defined(XBOX360PS5_AUTO_SCALE_GPU_LIMIT)
namespace as = xbox360ps5::auto_scale;

// Feeds `seconds` seconds from `from` of `swaps` a second, each with its GPU second; returns the
// trigger at the end.
as::Trigger Feed(as::Watch& w, int from, int seconds, double swaps, double busy, double waits = 0,
                 bool measured = true) {
  as::Trigger t = as::Trigger::none;
  for (int s = from; s < from + seconds; ++s) {
    w.Gpu(measured, busy, waits);
    t = w.Second(s, swaps);
  }
  return t;
}
// Feeds the first minute, then one window of 30 s for each of `windows`; returns the next second.
int FeedWindows(as::Watch& w, const std::vector<double>& windows, double busy, double waits = 0, bool measured = true) {
  Feed(w, 0, as::kWarmupSeconds, 30, 0.2);
  int at = as::kWarmupSeconds;
  for (double swaps : windows) {
    Feed(w, at, as::kWindowSeconds, swaps, busy, waits, measured);
    at += as::kWindowSeconds;
  }
  return at;
}
const std::vector<double> kSims = {28.5, 27.9, 28.0, 27.7, 28.5, 27.7};  // its verdict on 1.0.8

void Decisions() {
  Expect(as::kGpuLimitBusy == 0.70 && as::kGpuLimitWaits == 0.40, "(a) the limits: GPU busy 70%, frames in flight 40%");

  as::Watch sims;
  sims.Begin(true);
  int at = FeedWindows(sims, kSims, 0.45);
  const as::Trigger sims_trigger = Feed(sims, at, 1, 28.0, 0.45);
  Expect(sims_trigger == as::Trigger::none && !sims.decided(),
         "(a) The Sims 3: median 27.9 with the GPU busy 45%: no verdict, 2x stays");
  const std::string held = sims.TakeHeld();
  Expect(held ==
             "the GPU is not the limit (busy 45%, waiting for frames in flight 0%; under 70% and 40%); median 27.9 game "
             "swaps/s over 6 windows of 30 s (28.5 27.9 28.0 27.7 28.5 27.7), under 28",
         "(a) The Sims 3: the reason, for the log: " + held);
  Expect(sims.TakeHeld().empty(), "(a) the reason is logged once");
  Feed(sims, at + 1, 4 * as::kWindowSeconds, 27.0, 0.46);
  Expect(!sims.decided() && sims.TakeHeld().empty() && !sims.held().empty(),
         "(a) The Sims 3: more slow windows at 46% busy: still no verdict, nothing logged again");
  Expect(sims.Memory(true, "render target classes kept at 1x 1") == as::Trigger::memory,
         "(a) after a hold, a memory floor still decides 1x");

  as::Watch later;
  later.Begin(true);
  at = FeedWindows(later, kSims, 0.45);
  Feed(later, at, 1, 28.0, 0.45);
  Expect(!later.decided() && !later.TakeHeld().empty(), "(a) a hold first");
  Feed(later, at + 1, 6 * as::kWindowSeconds, 24.0, 0.90);
  Expect(later.trigger() == as::Trigger::speed,
         "(a) the watch goes on: a later GPU-bound stretch under 28 decides 1x");

  as::Watch rdr;
  rdr.Begin(true);
  at = FeedWindows(rdr, {20.0, 20.0, 20.3, 20.0, 22.5, 20.0}, 0.40);
  Feed(rdr, at, 1, 20.0, 0.40);
  Expect(!rdr.decided() && rdr.held().find("busy 40%") != std::string::npos,
         "(a) Red Dead Redemption's 20 a second at 40% busy (its GPU thread's own work): no verdict");

  as::Watch gpu_bound;
  gpu_bound.Begin(true);
  at = FeedWindows(gpu_bound, {25, 25, 25, 25, 25, 25}, 0.85);
  Feed(gpu_bound, at, 1, 25, 0.85);
  Expect(gpu_bound.trigger() == as::Trigger::speed && gpu_bound.held().empty(),
         "(a) GPU-bound (busy 85%, GTA IV's at 2x) under 28: 1x from the next start");
  Expect(gpu_bound.numbers() ==
             "median 25.0 game swaps/s over 6 windows of 30 s (25.0 25.0 25.0 25.0 25.0 25.0), under 28; the GPU is "
             "the limit (busy 85%, waiting for frames in flight 0%)",
         "(a) the verdict names the GPU: " + gpu_bound.numbers());

  as::Watch in_flight;
  in_flight.Begin(true);
  at = FeedWindows(in_flight, {24, 24, 24, 24, 24, 24}, 0.55, 0.50);
  Feed(in_flight, at, 1, 24, 0.55, 0.50);
  Expect(in_flight.trigger() == as::Trigger::speed,
         "(a) the GPU thread waiting for frames in flight 50% of the time: the GPU is the limit, 1x");

  as::Watch at_limit;
  at_limit.Begin(true);
  at = FeedWindows(at_limit, kSims, 0.71);
  Feed(at_limit, at, 1, 28.0, 0.71);
  as::Watch under_limit;
  under_limit.Begin(true);
  at = FeedWindows(under_limit, kSims, 0.69, 0.39);
  Feed(under_limit, at, 1, 28.0, 0.69, 0.39);
  Expect(at_limit.decided() && !under_limit.decided(), "(a) busy 71% decides, 69% (and 39% in flight) does not");

  as::Watch unmeasured;
  unmeasured.Begin(true);
  at = FeedWindows(unmeasured, kSims, 0.45, 0, false);
  Feed(unmeasured, at, 1, 28.0, 0.45, 0, false);
  Expect(unmeasured.trigger() == as::Trigger::speed &&
             unmeasured.numbers().find("under 28; GPU busy not measured") != std::string::npos,
         "(a) no GPU timestamps: fix 163's rule, 1x: " + unmeasured.numbers());

  as::Watch one_second;
  one_second.Begin(true);
  one_second.Gpu(true, 0.30, 0);
  Feed(one_second, 0, as::kWarmupSeconds, 30, 0, 0, false);
  at = as::kWarmupSeconds;
  for (double swaps : kSims) {
    one_second.Gpu(true, 0.30, 0);  // the window's first second only
    for (int s = at; s < at + as::kWindowSeconds; ++s) one_second.Second(s, swaps);
    at += as::kWindowSeconds;
  }
  one_second.Second(at, 28.0);
  Expect(one_second.trigger() == as::Trigger::speed && one_second.gpu_busy().size() == as::kWindows &&
             one_second.gpu_busy()[0] < 0,
         "(a) a GPU sample covers its second only: windows without it are not measured (fix 163's rule)");

  as::Watch half;
  half.Begin(true);
  Feed(half, 0, as::kWarmupSeconds, 30, 0.2);
  at = as::kWarmupSeconds;
  for (size_t i = 0; i < kSims.size(); ++i) {
    Feed(half, at, as::kWindowSeconds, kSims[i], 0.45, 0, i % 2 == 0);
    at += as::kWindowSeconds;
  }
  Feed(half, at, 1, 28.0, 0.45);
  Expect(half.trigger() == as::Trigger::speed && half.numbers().find("GPU busy not measured") != std::string::npos,
         "(a) GPU measured in only 3 of 6 windows: not known, fix 163's rule");

  as::Watch capped;
  capped.Begin(true);
  at = FeedWindows(capped, {29.5, 29.5, 29.5, 29.5, 29.5, 29.5}, 0.30);
  Feed(capped, at, 1, 29.5, 0.30);
  Expect(!capped.decided() && capped.held().empty() && capped.TakeHeld().empty(),
         "(a) a game held at 30 (29.5 a second): no verdict and nothing held");

  as::Watch idle;
  idle.Begin(false);
  FeedWindows(idle, kSims, 0.95);
  Expect(!idle.decided() && idle.held().empty(), "(a) not watching: neither a verdict nor a hold");
}

void Wiring() {
  const std::string main = Squeezed("src/canary_game_main.cpp");
  const size_t gpu = main.find(Squeeze("xbox360ps5::auto_scale::session().watch.Gpu(fc::timestamps.load() && "
                                       "gpu_samples_now != gpu_samples_seen,"));
  const size_t second = main.find(Squeeze("NoteAutoScaleVerdict(xbox360ps5::auto_scale::session().watch.Second("
                                          "std::chrono::duration<double>(at - watch_started).count(), swaps_this_second));"));
  const size_t block = main.rfind(Squeeze("namespace fc = xbox360ps5::frame_cost;"), gpu);
  Expect(gpu != std::string::npos && second != std::string::npos && gpu < second && block != std::string::npos &&
             main.find(Squeeze("fc::totals.gpu_busy_ns.load(std::memory_order_relaxed);"), block) < gpu &&
             main.find(Squeeze("fc::totals.gpu_samples.load(std::memory_order_relaxed);"), block) < gpu &&
             main.find(Squeeze("fc::totals.wait_ns[fc::kThrottle].load(std::memory_order_relaxed);"), block) < gpu,
         "(b) every second, before the swaps: the GPU's busy time, its samples and the frames in flight waits");
  Expect(main.find(Squeeze("double(gpu_busy_now - gpu_busy_seen) / second_ns,"), gpu) != std::string::npos &&
             main.find(Squeeze("double(gpu_throttle_now - gpu_throttle_seen) / second_ns);"), gpu) != std::string::npos,
         "(b) shares of the second since the last sample");
  const size_t held = main.find(Squeeze("if (const std::string held = xbox360ps5::auto_scale::session().watch.TakeHeld(); "
                                        "!held.empty())"),
                                second);
  Expect(held != std::string::npos &&
             main.find(Squeeze("XELOGW(\"Resolution scale (fix 206): {} stays at 2x, no speed verdict: {}\","), held) !=
                 std::string::npos,
         "(b) the hold logged once, after the swaps");
}
#endif
}  // namespace

int main() {
#if defined(XBOX360PS5_AUTO_SCALE_GPU_LIMIT)
  Decisions();
  if (std::filesystem::exists("src/canary_game_main.cpp")) {
    Wiring();
  } else {
    Expect(false, "run from the assembled tree's root");
  }
#else
  Expect(false, "fix 206's auto_scale.hpp (XBOX360PS5_AUTO_SCALE_GPU_LIMIT)");
#endif
  if (failures) {
    std::printf("FAIL: %d\n", failures);
    return 1;
  }
  std::printf("PASS: Automatic's speed rule says 1x only when the host GPU is the limit at 2x\n");
  return 0;
}
