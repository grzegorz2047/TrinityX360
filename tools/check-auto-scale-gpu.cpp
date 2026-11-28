// SPDX-License-Identifier: MIT
// Fix 209 (tools/source-1.0.2/fixes/209-auto-scale-cpu-bound.patch): Automatic resolution scale's
// speed rule (fix 163) says 1x only when the host GPU is the limit at 2x. The Sims 3 (454108E2) got
// "1x speed: median 27.9" on 1.0.8 although 1x was no faster: the GPU command thread's own CPU work
// set its frame and the host GPU was busy about 45% of the time at 2x.
//  (a) include/xbox360ps5/auto_scale.hpp's watch fed every second with the swaps and the GPU (busy
//      share, the GPU thread's wait share for the GPU, the readback and query part of it): The Sims
//      3's verdict windows (28.5 27.9 28.0 27.7 28.5 27.7) at its 2x busy share (run 1 of
//      research/sims3-perf-108: 445-461 ms/s) and no GPU waits keep 2x, with the reason once; Red
//      Dead Redemption's 20 a second at 40% too; a GPU-bound game (GTA IV's 2x busy share, 85%)
//      under 28 gets the verdict, so does a GPU thread waiting for frames in flight, and one waiting
//      for resolve readbacks while the GPU is busy only 40%; the limits just above and under 70%,
//      40% and 25%; no GPU timestamps, too few windows with them or a window measured in exactly half
//      of its seconds: fix 163's rule; a GPU sample covers one second only; after a hold the watch
//      goes on (a later GPU-bound stretch decides, a memory floor still decides); a game at 30 is not
//      held back; a speed verdict saved by fix 163's rule before fix 209 is no verdict (2x again),
//      one saved by fix 209 and a memory verdict are;
//  (b) the tree: canary_game_main.cpp feeds the GPU's second (fix 49's busy time, samples and waits
//      for the GPU by cause, with the timestamps flag) before the swaps, logs the hold once and
//      marks an old speed verdict on the start line; the launcher's start option goes through
//      SaysOneX.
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

// Feeds `seconds` seconds from `from` of `swaps` a second, each with its GPU second (`waits`: the GPU
// thread waiting for the GPU, `sync` the readback and query part of it); returns the trigger at the end.
as::Trigger Feed(as::Watch& w, int from, int seconds, double swaps, double busy, double waits = 0,
                 bool measured = true, double sync = 0) {
  as::Trigger t = as::Trigger::none;
  for (int s = from; s < from + seconds; ++s) {
    w.Gpu(measured, busy, waits, sync);
    t = w.Second(s, swaps);
  }
  return t;
}
// Feeds the first minute, then one window of 30 s for each of `windows`; returns the next second.
int FeedWindows(as::Watch& w, const std::vector<double>& windows, double busy, double waits = 0, bool measured = true,
                double sync = 0) {
  Feed(w, 0, as::kWarmupSeconds, 30, 0.2);
  int at = as::kWarmupSeconds;
  for (double swaps : windows) {
    Feed(w, at, as::kWindowSeconds, swaps, busy, waits, measured, sync);
    at += as::kWindowSeconds;
  }
  return at;
}
const std::vector<double> kSims = {28.5, 27.9, 28.0, 27.7, 28.5, 27.7};  // its verdict on 1.0.8

void Decisions() {
  Expect(as::kGpuLimitBusy == 0.70 && as::kGpuLimitWaits == 0.40 && as::kGpuLimitSync == 0.25,
         "(a) the limits: GPU busy 70%, waiting for the GPU 40%, for readbacks and queries 25%");

  as::Watch sims;
  sims.Begin(true);
  int at = FeedWindows(sims, kSims, 0.45);
  const as::Trigger sims_trigger = Feed(sims, at, 1, 28.0, 0.45);
  Expect(sims_trigger == as::Trigger::none && !sims.decided(),
         "(a) The Sims 3: median 27.9 with the GPU busy 45% and no GPU waits (fix 184): no verdict, 2x stays");
  const std::string held = sims.TakeHeld();
  Expect(held ==
             "the GPU is not the limit (busy 45%, waiting for the GPU 0%, for readbacks and queries 0%; under 70%, 40% "
             "and 25%); median 27.9 game swaps/s over 6 windows of 30 s (28.5 27.9 28.0 27.7 28.5 27.7), under 28",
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
             "the limit (busy 85%, waiting for the GPU 0%, for readbacks and queries 0%)",
         "(a) the verdict names the GPU: " + gpu_bound.numbers());
  Expect(as::SaysOneX(as::VerdictText(as::Trigger::speed, gpu_bound.numbers())),
         "(a) the verdict fix 209 saves says 1x at the next start");

  as::Watch in_flight;
  in_flight.Begin(true);
  at = FeedWindows(in_flight, {24, 24, 24, 24, 24, 24}, 0.55, 0.50);
  Feed(in_flight, at, 1, 24, 0.55, 0.50);
  Expect(in_flight.trigger() == as::Trigger::speed,
         "(a) the GPU thread waiting for frames in flight 50% of the time: the GPU is the limit, 1x");

  as::Watch readback;
  readback.Begin(true);
  at = FeedWindows(readback, {22, 22, 22, 22, 22, 22}, 0.40, 0.30, true, 0.30);
  Feed(readback, at, 1, 22, 0.40, 0.30, true, 0.30);
  Expect(readback.trigger() == as::Trigger::speed &&
             readback.numbers().find("the GPU is the limit (busy 40%, waiting for the GPU 30%, for readbacks and "
                                     "queries 30%)") != std::string::npos,
         "(a) busy 40% with 30% resolve readback waits (CPU and GPU work one after the other): 1x: " +
             readback.numbers());

  as::Watch other_waits;
  other_waits.Begin(true);
  at = FeedWindows(other_waits, {22, 22, 22, 22, 22, 22}, 0.45, 0.42, true, 0.10);
  Feed(other_waits, at, 1, 22, 0.45, 0.42, true, 0.10);
  Expect(other_waits.trigger() == as::Trigger::speed,
         "(a) waiting for the GPU 42% (fences and frames in flight, 10% readbacks) at 45% busy: 1x");

  as::Watch at_limit;
  at_limit.Begin(true);
  at = FeedWindows(at_limit, kSims, 0.71);
  Feed(at_limit, at, 1, 28.0, 0.71);
  as::Watch under_limit;
  under_limit.Begin(true);
  at = FeedWindows(under_limit, kSims, 0.69, 0.39, true, 0.24);
  Feed(under_limit, at, 1, 28.0, 0.69, 0.39, true, 0.24);
  as::Watch sync_limit;
  sync_limit.Begin(true);
  at = FeedWindows(sync_limit, kSims, 0.45, 0.26, true, 0.26);
  Feed(sync_limit, at, 1, 28.0, 0.45, 0.26, true, 0.26);
  Expect(at_limit.decided() && !under_limit.decided() && sync_limit.decided(),
         "(a) busy 71% decides, 69% (with 39% waits, 24% of them readbacks) does not, 26% readbacks decides");

  as::Watch unmeasured;
  unmeasured.Begin(true);
  at = FeedWindows(unmeasured, kSims, 0.45, 0, false);
  Feed(unmeasured, at, 1, 28.0, 0.45, 0, false);
  Expect(unmeasured.trigger() == as::Trigger::speed &&
             unmeasured.numbers().find("under 28; GPU busy not measured") != std::string::npos,
         "(a) no GPU timestamps: fix 163's rule, 1x: " + unmeasured.numbers());
  Expect(as::SaysOneX(as::VerdictText(as::Trigger::speed, unmeasured.numbers())),
         "(a) fix 209's verdict without GPU timestamps says 1x at the next start");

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

  as::Watch half_seconds;
  half_seconds.Begin(true);
  Feed(half_seconds, 0, as::kWarmupSeconds, 30, 0.2);
  at = as::kWarmupSeconds;
  for (double swaps : kSims) {
    for (int s = at; s < at + as::kWindowSeconds; ++s) {
      half_seconds.Gpu(s % 2 == 0, 0.45, 0);  // 15 of the window's 30 seconds
      half_seconds.Second(s, swaps);
    }
    at += as::kWindowSeconds;
  }
  half_seconds.Gpu(true, 0.45, 0);
  half_seconds.Second(at, 28.0);
  Expect(half_seconds.trigger() == as::Trigger::speed && half_seconds.gpu_busy().size() == as::kWindows &&
             half_seconds.gpu_busy()[0] < 0 && half_seconds.numbers().find("GPU busy not measured") != std::string::npos,
         "(a) a window with GPU timestamps in exactly half of its seconds is not measured (more than half needed)");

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

// The verdicts saved before fix 209 (the game-settings/<TITLE ID>.scale.txt a player already has).
void SavedVerdicts() {
  const std::string old_sims =
      "1x speed: median 27.9 game swaps/s over 6 windows of 30 s (28.5 27.9 28.0 27.7 28.5 27.7), under 28";
  Expect(as::OldSpeedVerdict(old_sims) && !as::SaysOneX(old_sims),
         "(a) The Sims 3's speed verdict by fix 163's rule is no verdict: it tries 2x again");
  Expect(as::Resolve(as::kAutomatic, "454108E2", as::SaysOneX(old_sims)).choice == 1,
         "(a) The Sims 3 with that verdict starts at 2x by Automatic");
  const std::string gpu_limit =
      "1x speed: median 25.0 game swaps/s over 6 windows of 30 s (25.0 25.0 25.0 25.0 25.0 25.0), under 28; the GPU is "
      "the limit (busy 85%, waiting for the GPU 0%, for readbacks and queries 0%)";
  Expect(!as::OldSpeedVerdict(gpu_limit) && as::SaysOneX(gpu_limit) &&
             as::Resolve(as::kAutomatic, "545407F2", as::SaysOneX(gpu_limit)).choice == 0,
         "(a) a speed verdict naming the GPU as the limit gives 1x");
  const std::string not_measured =
      "1x speed: median 27.9 game swaps/s over 6 windows of 30 s (27.9), under 28; GPU busy not measured";
  Expect(!as::OldSpeedVerdict(not_measured) && as::SaysOneX(not_measured),
         "(a) a speed verdict without GPU timestamps (fix 209's fallback) gives 1x");
  const std::string memory = "1x memory: render target classes kept at 1x 3";
  Expect(!as::OldSpeedVerdict(memory) && as::SaysOneX(memory) &&
             as::Resolve(as::kAutomatic, "4D5307E6", as::SaysOneX(memory)).choice == 0,
         "(a) a memory verdict (fix 163) still gives 1x");
  Expect(!as::SaysOneX("") && !as::SaysOneX("2x") && !as::OldSpeedVerdict(""), "(a) no verdict");
}

void Wiring() {
  const std::string main = Squeezed("src/canary_game_main.cpp");
  const size_t gpu = main.find(Squeeze("xbox360ps5::auto_scale::session().watch.Gpu(fc::timestamps.load() && "
                                       "gpu_samples_now != gpu_samples_seen,"));
  const size_t second = main.find(Squeeze("NoteAutoScaleVerdict(xbox360ps5::auto_scale::session().watch.Second("
                                          "std::chrono::duration<double>(at - watch_started).count(), swaps_this_second));"));
  const size_t block = main.rfind(Squeeze("namespace fc = xbox360ps5::frame_cost;"), gpu);
  const auto before_gpu = [&](const char* code) {
    const size_t at = main.find(Squeeze(code), block);
    return block != std::string::npos && at != std::string::npos && at < gpu;
  };
  Expect(gpu != std::string::npos && second != std::string::npos && gpu < second && block != std::string::npos &&
             before_gpu("fc::totals.gpu_busy_ns.load(std::memory_order_relaxed);") &&
             before_gpu("fc::totals.gpu_samples.load(std::memory_order_relaxed);"),
         "(b) every second, before the swaps: the GPU's busy time and its samples");
  Expect(before_gpu("const uint64_t gpu_sync_now = fc::totals.wait_ns[fc::kMemexport].load(std::memory_order_relaxed) + "
                    "fc::totals.wait_ns[fc::kResolve].load(std::memory_order_relaxed) + "
                    "fc::totals.wait_ns[fc::kQuery].load(std::memory_order_relaxed);") &&
             before_gpu("const uint64_t gpu_wait_now = gpu_sync_now + "
                        "fc::totals.wait_ns[fc::kOther].load(std::memory_order_relaxed) + "
                        "fc::totals.wait_ns[fc::kThrottle].load(std::memory_order_relaxed);"),
         "(b) the waits for the GPU: every cause but pipelines (fix 49's \"waiting for the GPU\"), readbacks and "
         "queries apart");
  Expect(gpu != std::string::npos &&
             main.find(Squeeze("double(gpu_busy_now - gpu_busy_seen) / second_ns,"), gpu) != std::string::npos &&
             main.find(Squeeze("double(gpu_wait_now - gpu_wait_seen) / second_ns,"), gpu) != std::string::npos &&
             main.find(Squeeze("double(gpu_sync_now - gpu_sync_seen) / second_ns);"), gpu) != std::string::npos &&
             main.find(Squeeze("gpu_wait_seen = gpu_wait_now;"), gpu) < second &&
             main.find(Squeeze("gpu_sync_seen = gpu_sync_now;"), gpu) < second,
         "(b) shares of the second since the last sample");
  const size_t held = main.find(Squeeze("if (const std::string held = xbox360ps5::auto_scale::session().watch.TakeHeld(); "
                                        "!held.empty())"),
                                second);
  Expect(held != std::string::npos &&
             main.find(Squeeze("XELOGW(\"Resolution scale (fix 209): {} stays at 2x, no speed verdict: {}\","), held) !=
                 std::string::npos,
         "(b) the hold logged once, after the swaps");
  const size_t start = main.find(Squeeze("const as::Start start = as::Resolve(chosen_scale, settings_title, "
                                         "as::SaysOneX(verdict));"));
  Expect(start != std::string::npos &&
             main.find(Squeeze("(as::OldSpeedVerdict(verdict) ? \" (fix 163's rule before fix 209: not used)\" : \"\")"),
                       start) != std::string::npos,
         "(b) the start line marks a speed verdict saved before fix 209 as not used");
  const std::string launcher = Squeezed("src/launcher.cpp");
  Expect(launcher.find(Squeeze("xbox360ps5::auto_scale::SaysOneX(ScaleVerdict(title_id))).choice;")) != std::string::npos,
         "(b) the launcher's start option reads the verdict through SaysOneX");
}
#endif
}  // namespace

int main() {
#if defined(XBOX360PS5_AUTO_SCALE_GPU_LIMIT)
  Decisions();
  SavedVerdicts();
  if (std::filesystem::exists("src/canary_game_main.cpp")) {
    Wiring();
  } else {
    Expect(false, "run from the assembled tree's root");
  }
#else
  Expect(false, "fix 209's auto_scale.hpp (XBOX360PS5_AUTO_SCALE_GPU_LIMIT)");
#endif
  if (failures) {
    std::printf("FAIL: %d\n", failures);
    return 1;
  }
  std::printf("PASS: Automatic's speed rule says 1x only when the host GPU is the limit at 2x\n");
  return 0;
}
