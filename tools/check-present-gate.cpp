// SPDX-License-Identifier: MIT
// Fix 287: present on demand (xbox360ps5/present_gate.hpp). In a game, the UI thread no longer
// paints, submits and presents a repeat of the picture on the screen while the game makes
// pictures and the UI is quiet; present-on-demand.txt switches it on. Checked here:
//  (a) Decide's truth table: off, not the game loop's paint, a new picture, a repeat with the UI
//      quiet and the game active (the only skip), the game idle past `active`, the UI busy, a
//      limit of 30/40/60, frame generation, a surface to reconnect, a forced paint;
//  (b) a simulated game at 20 FPS on a 60 Hz output: 20 paints a second (every new picture, at
//      once), the repeats skipped, the loop's pace kept by the timed wait, no gap over a refresh;
//      the same with paints that block until the next refresh (FIFO) and with quick ones;
//  (c) 120 Hz: the same pictures, the loop at the faster refresh;
//  (d) the refresh: 59.94 Hz when the display mode is not known (0, or out of 30-240 Hz);
//  (e) the timed wait's end: never in the past, never more than one refresh away;
//  (f) the wait: slices of at most 2 ms (no spin), a new picture mid-wait ends it at once, the
//      deadline ends it without one, pending UI functions run in every slice;
//  (g) the UI's quiet: busy now, the loop's first 15 s, 2 s after any UI;
//  (h) the switch: on/1/off/0 (the last wins), active <ms> clamped to 34-500, comments and CRLF,
//      words not understood named; its reload at most once a second, silent without a file, a
//      line when it changes;
//  (i) the lines' format: the switch line and the 30 s summary, with the numbers they must have;
//  (j) the tree: the presenter asks the gate only for the armed paint, after the request flag
//      is cleared and before it paints; every real paint records its pictures; the reload rides
//      on the new picture (the GPU thread); the game loop alone arms it, waits with TickUntil
//      (WaitForPicture) and writes the line; off, the loop is as before; a paint request wakes
//      the wait only while on; present_limit's getters and the drawer's counts exist.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 287, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/present_gate.hpp")
#include "xbox360ps5/present_gate.hpp"
#include "xbox360ps5/present_limit.hpp"
#endif

#if defined(XBOX360PS5_FIX287_PRESENT_GATE)
#define HAVE_FIX287 1
#else
#define HAVE_FIX287 0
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
bool Has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}
size_t Count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
  return n;
}
std::string F(double v) {
  char t[64];
  std::snprintf(t, sizeof(t), "%.2f", v);
  return t;
}

#if HAVE_FIX287
namespace pg = xbox360ps5::present_gate;
namespace pl = xbox360ps5::present_limit;

constexpr int64_t kMs = 1000000;

void CheckDecide() {
  static_assert(pg::kLimitAutomatic == pl::kAutomatic && pg::kLimitNone == pl::kNoLimit,
                "the gate's limit choices are fix 146's");
  pg::Input skip;
  skip.on = true;
  skip.armed = true;
  skip.ui_quiet = true;
  skip.now_ns = 1000 * kMs;
  skip.last_picture_ns = 1000 * kMs - 40 * kMs;  // 40 ms ago
  Expect(pg::Decide(skip) == pg::kSkipRepeat, "(a) a repeat, the UI quiet, the game active: skipped");
  pg::Input no_limit = skip;
  no_limit.limit_choice = pl::kNoLimit;
  Expect(pg::Decide(no_limit) == pg::kSkipRepeat, "(a) No limit: skipped too");
  struct Row {
    const char* what;
    std::function<void(pg::Input&)> change;
    pg::Reason expected;
  };
  const Row rows[] = {
      {"off", [](pg::Input& i) { i.on = false; }, pg::kPaintOff},
      {"not the game loop's paint", [](pg::Input& i) { i.armed = false; }, pg::kPaintOff},
      {"a new picture", [](pg::Input& i) { i.new_picture = true; }, pg::kPaintNewPicture},
      {"a new picture with the UI busy", [](pg::Input& i) { i.new_picture = true; i.ui_quiet = false; },
       pg::kPaintNewPicture},
      {"the UI busy", [](pg::Input& i) { i.ui_quiet = false; }, pg::kPaintUiBusy},
      {"30 FPS chosen", [](pg::Input& i) { i.limit_choice = pl::k30; }, pg::kPaintLimitFramegen},
      {"40 FPS chosen", [](pg::Input& i) { i.limit_choice = pl::k40; }, pg::kPaintLimitFramegen},
      {"60 FPS chosen", [](pg::Input& i) { i.limit_choice = pl::k60; }, pg::kPaintLimitFramegen},
      {"frame generation", [](pg::Input& i) { i.framegen = true; }, pg::kPaintLimitFramegen},
      {"the game idle 101 ms", [](pg::Input& i) { i.last_picture_ns = i.now_ns - 101 * kMs; },
       pg::kPaintGameIdle},
      {"no picture yet", [](pg::Input& i) { i.last_picture_ns = 0; }, pg::kPaintGameIdle},
      {"the game idle under a longer active",
       [](pg::Input& i) { i.last_picture_ns = i.now_ns - 101 * kMs; i.active_ns = 200 * kMs; },
       pg::kSkipRepeat},
      {"a surface to reconnect", [](pg::Input& i) { i.reconnect = true; }, pg::kPaintReconnect},
      {"a surface to reconnect with a new picture",
       [](pg::Input& i) { i.reconnect = true; i.new_picture = true; }, pg::kPaintReconnect},
      {"a forced paint", [](pg::Input& i) { i.force = true; }, pg::kPaintReconnect},
  };
  for (const Row& row : rows) {
    pg::Input in = skip;
    row.change(in);
    Expect(pg::Decide(in) == row.expected, std::string("(a) ") + row.what);
  }
  // Exactly at `active`: still active.
  pg::Input edge = skip;
  edge.last_picture_ns = edge.now_ns - 100 * kMs;
  Expect(pg::Decide(edge) == pg::kSkipRepeat, "(a) a picture exactly `active` ago: still active");
}

// A model of the game loop (canary_game_main.cpp) over the gate and fix 146's counter.
struct Sim {
  double hz = 59.94;
  double game_fps = 20.0;
  double phase_ms = 7.0;     // the first picture's time
  bool fifo_blocks = true;   // a paint returns at the next refresh (else after 3 ms)
  bool on = true;
  double seconds = 1.0;
  double warm_s = 0.5;       // counted after this

  uint64_t paints = 0, skips = 0, passes = 0, pictures = 0, shown_new = 0, slices = 0;
  int64_t longest_gap = 0, longest_unshown = 0, worst_wake_to_paint = 0;
  std::string line;

  void Run() {
    pg::Gate gate;
    pg::Settings settings;
    settings.on = on;
    gate.SetSettings(settings);
    pl::Gate limit;
    limit.SetOutputHz(hz);
    const int64_t period = int64_t(1e9 / hz + 0.5);
    const int64_t frame = int64_t(1e9 / game_fps + 0.5);
    int64_t next_picture = int64_t(phase_ms * kMs);
    const int64_t end = int64_t(seconds * 1e9), warm = int64_t(warm_s * 1e9);
    int64_t t = 1;
    int64_t last_pass = 0;
    uint64_t shown_refreshes = 0;
    int64_t picture_at = 0;
    const int64_t loop_start = -20000 * kMs;  // the 15 s are over
    auto arrive_until = [&](int64_t now) {
      while (next_picture <= now) {
        limit.NoteRefresh(next_picture);
        picture_at = next_picture;
        if (next_picture >= warm && next_picture < end - frame) ++pictures;
        next_picture += frame;
      }
    };
    while (t < end) {
      arrive_until(t);
      const int64_t pass_start = t;
      if (pass_start >= warm) {
        ++passes;
        if (last_pass) longest_gap = std::max(longest_gap, pass_start - last_pass);
      }
      last_pass = pass_start;
      gate.NotePass(pass_start);
      gate.Arm(pg::UiQuiet(false, pass_start, loop_start, 0));
      const bool skip = gate.ShouldSkip(limit.refreshes(), limit.last_arrival(), limit.choice(),
                                        false, false, false, t);
      const bool skipped = gate.Disarm();
      Expect(skip == skipped, "(b) Disarm returns the presenter's answer");
      if (!skipped) {
        gate.Painted(limit.refreshes(), t);
        if (limit.refreshes() != shown_refreshes) {
          if (picture_at >= warm && picture_at < end - frame) ++shown_new;
          if (t >= warm) {
            worst_wake_to_paint = std::max(worst_wake_to_paint, t - picture_at);
          }
          shown_refreshes = limit.refreshes();
        }
        if (t >= warm) ++paints;
        // The paint: until the next refresh (FIFO acquire) or 3 ms.
        t = fifo_blocks ? (t / period + 1) * period : t + 3 * kMs;
      } else {
        if (t >= warm) ++skips;
        const int64_t deadline = pg::NextWakeNs(pass_start, t, pg::PeriodNs(limit.output_hz()));
        const bool woken = pg::WaitForPicture(
            deadline, [] {}, [&] { arrive_until(t); return gate.NewPicture(limit.refreshes()); },
            [&] { return t; },
            [&](int64_t until) {
              ++slices;
              // Sleep until `until` or until a picture arrives (the notify).
              const int64_t wake = std::min(until, next_picture);
              Expect(until > t && until - t <= pg::kSliceNs, "(f) a slice of at most 2 ms");
              t = std::max(t + 1, wake);
              arrive_until(t);
              return gate.NewPicture(limit.refreshes());
            });
        gate.NoteTimedWait(woken, t);
      }
      if (picture_at && limit.refreshes() != shown_refreshes)
        longest_unshown = std::max(longest_unshown, t - picture_at);
      t += 1000;  // 1 us of loop work
    }
    line = gate.Line(seconds - warm_s);
  }
};

void CheckSimulation() {
  for (bool fifo : {true, false}) {
    const std::string tag = fifo ? " (paints block to the refresh)" : " (quick paints)";
    Sim on;
    on.fifo_blocks = fifo;
    on.seconds = 10.5;
    on.warm_s = 0.5;
    on.Run();
    const double s = 10.0;
    const double paints = on.paints / s, skips = on.skips / s, passes = on.passes / s;
    std::printf("20 FPS at 59.94 Hz%s: %.1f paints/s, %.1f skipped/s, %.1f passes/s, longest gap %.1f ms\n",
                tag.c_str(), paints, skips, passes, on.longest_gap / 1e6);
    Expect(paints > 19.5 && paints < 20.5,
           "(b) 20 FPS at 60 Hz: 20 paints a second" + tag + ", got " + F(paints));
    Expect(on.shown_new == on.pictures, "(b) every new picture painted" + tag + " (" + std::to_string(on.shown_new) + " of " + std::to_string(on.pictures) + ")");
    Expect(skips >= 38 && skips <= 62, "(b) the repeats skipped" + tag + ": " + F(skips) + "/s");
    Expect(passes >= 58 && passes <= 82, "(b) the loop keeps its pace" + tag + ": " + F(passes) + "/s");
    Expect(on.longest_gap <= int64_t(1e9 / 59.94) + 4 * kMs,
           "(b) no loop gap over a refresh" + tag + ": " + F(on.longest_gap / 1e6) + " ms");
    Expect(on.worst_wake_to_paint <= 1 * kMs,
           "(b) a new picture is painted at once" + tag + ": " + F(on.worst_wake_to_paint / 1e6) + " ms");
    Expect(on.slices / s < 10 * 60, "(f) no spin: " + F(on.slices / s) + " slices/s");
    Sim off;
    off.fifo_blocks = true;
    off.on = false;
    off.seconds = 10.5;
    off.Run();
    Expect(off.skips == 0 && off.paints / s > 59 && off.paints / s < 61,
           "(b) off: every refresh painted as before (" + F(off.paints / s) + "/s)");
  }
  Sim fast;
  fast.hz = 119.88;
  fast.seconds = 10.5;
  fast.Run();
  const double s = 10.0;
  Expect(fast.paints / s > 19.5 && fast.paints / s < 20.5 && fast.shown_new == fast.pictures,
         "(c) 120 Hz: 20 paints a second, every picture");
  Expect(fast.passes / s >= 118 && fast.passes / s <= 142,
         "(c) 120 Hz: the loop at the faster refresh, " + F(fast.passes / s) + "/s");
  Expect(fast.longest_gap <= int64_t(1e9 / 119.88) + 4 * kMs, "(c) 120 Hz: no gap over a refresh");
}

void CheckGameIdle() {
  pg::Gate gate;
  pg::Settings settings;
  settings.on = true;
  gate.SetSettings(settings);
  pl::Gate limit;
  limit.NoteRefresh(1000 * kMs);
  gate.Painted(limit.refreshes(), 1000 * kMs);
  int skipped = 0, idle = 0;
  for (int64_t t = 1001 * kMs; t < 1400 * kMs; t += 16 * kMs) {
    gate.Arm(true);
    const bool skip = gate.ShouldSkip(limit.refreshes(), limit.last_arrival(), pl::kAutomatic, false,
                                      false, false, t);
    gate.Disarm();
    if (skip) {
      ++skipped;
      Expect(t - 1000 * kMs <= 100 * kMs, "(a) skipped only within `active` of the last picture");
    } else {
      ++idle;
      gate.Painted(limit.refreshes(), t);
    }
  }
  Expect(skipped == 7 && gate.reason_count(pg::kPaintGameIdle) == uint64_t(idle),
         "(a) a game that stopped: repeats for 100 ms, then every refresh (" +
             std::to_string(skipped) + " skipped)");
}

void CheckPeriod() {
  Expect(std::llabs(pg::PeriodNs(0) - 16683350) <= 1, "(d) no display mode known: 59.94 Hz");
  Expect(std::llabs(pg::PeriodNs(10) - 16683350) <= 1 && std::llabs(pg::PeriodNs(1000) - 16683350) <= 1,
         "(d) an out-of-range mode: 59.94 Hz");
  Expect(std::llabs(pg::PeriodNs(119.88) - 8341675) <= 1, "(d) 119.88 Hz");
  Expect(std::llabs(pg::PeriodNs(59.94) - 16683350) <= 1, "(d) 59.94 Hz");
  pl::Gate limit;
  Expect(limit.output_hz() == 0 && limit.refreshes() == 0 && limit.last_arrival() == 0,
         "(d) present_limit's getters start at 0");
}

void CheckDeadline() {
  const int64_t period = pg::PeriodNs(59.94);
  uint32_t seed = 12345;
  auto next = [&seed] {
    seed = seed * 1664525u + 1013904223u;
    return seed;
  };
  for (int n = 0; n < 100000; ++n) {
    const int64_t start = int64_t(next() % 1000000) * 1000;
    const int64_t now = start + int64_t(next() % 40000) * 1000 - 10 * kMs;  // also before start
    const int64_t wake = pg::NextWakeNs(start, now, period);
    if (wake < now || wake > now + period) {
      Expect(false, "(e) the deadline is never in the past nor more than a refresh away");
      break;
    }
    if (now <= start + period && now >= start && wake != start + period) {
      Expect(false, "(e) within the refresh: one refresh after the pass started");
      break;
    }
  }
}

void CheckWait() {
  // No picture: the deadline ends it; slices of at most 2 ms; pending functions in each.
  int64_t t = 0;
  int pending = 0, slices = 0;
  bool picture = false;
  const bool woken = pg::WaitForPicture(
      16683350, [&] { ++pending; }, [&] { return picture; }, [&] { return t; },
      [&](int64_t until) {
        ++slices;
        Expect(until - t <= pg::kSliceNs && until > t, "(f) a slice of at most 2 ms");
        t = until;
        return false;
      });
  Expect(!woken && t == 16683350 && slices == 9 && pending == 10,
         "(f) without a picture: the deadline, 9 slices, the pending functions each time (" +
             std::to_string(slices) + ", " + std::to_string(pending) + ")");
  // A picture mid-wait (at 5.3 ms): ends the wait then.
  t = 0;
  slices = 0;
  const bool mid = pg::WaitForPicture(
      16683350, [] {}, [&] { return t >= 5300000; }, [&] { return t; },
      [&](int64_t until) {
        ++slices;
        t = std::min(until, int64_t(5300000));
        return t >= 5300000;
      });
  Expect(mid && t == 5300000 && slices == 3, "(f) a picture mid-wait ends it at once");
  // A picture already there: no wait at all.
  t = 0;
  slices = 0;
  Expect(pg::WaitForPicture(16683350, [] {}, [] { return true; }, [&] { return t; },
                            [&](int64_t) { ++slices; return false; }) &&
             slices == 0,
         "(f) a picture before the wait: none");
  // A deadline already passed: no wait.
  t = 20000000;
  Expect(!pg::WaitForPicture(16683350, [] {}, [] { return false; }, [&] { return t; },
                             [&](int64_t) { ++slices; return false; }) &&
             slices == 0,
         "(f) a deadline already passed: no wait");
}

void CheckQuiet() {
  const int64_t s = 1000 * kMs;
  Expect(!pg::UiQuiet(true, 100 * s, 0, 100 * s), "(g) busy now: not quiet");
  Expect(!pg::UiQuiet(false, 10 * s, 0, 0), "(g) the loop's first 15 s: not quiet");
  Expect(!pg::UiQuiet(false, 15 * s, 0, 0), "(g) exactly 15 s: not quiet yet");
  Expect(pg::UiQuiet(false, 15 * s + 1, 0, 0), "(g) after 15 s: quiet");
  Expect(!pg::UiQuiet(false, 101 * s, 0, 100 * s), "(g) 1 s after a UI: not quiet");
  Expect(pg::UiQuiet(false, 102 * s + 1, 0, 100 * s), "(g) 2 s after a UI: quiet");
}

pg::Settings P(const char* text) { return pg::Parse(text, std::strlen(text)); }

void CheckSwitch() {
  Expect(!P("").on && P("").active_ms == 100 && P("").not_understood.empty(), "(h) empty: off, 100 ms");
  Expect(P("on").on && P("1").on && !P("off").on && !P("0").on, "(h) on/1/off/0");
  Expect(!P("on\r\noff\r\n").on && P("off on").on, "(h) the last wins, CRLF");
  Expect(P("on # off\n").on && !P("# on\noff").on, "(h) comments to the end of their line");
  Expect(P("on active 150").active_ms == 150, "(h) active 150");
  Expect(P("active 10").active_ms == 34 && P("active 1000").active_ms == 500,
         "(h) active clamped to 34-500");
  const pg::Settings bad = P("on active fast maybe");
  Expect(bad.on && bad.active_ms == 100 && bad.not_understood == "active fast maybe",
         "(h) words not understood named (" + bad.not_understood + ")");
  Expect(P("active").not_understood == "active", "(h) active without a number");
  Expect(P("on\tactive\t200\n").active_ms == 200, "(h) tabs");
  // The reload: at most once a second; silent without a file; a line when it changes.
  const char* path = "present-gate-check.tmp";
  std::remove(path);
  pg::Gate gate;
  pg::SwitchReload reload;
  Expect(reload.Refresh(path, 1 * 1000 * kMs, gate).empty() && !gate.on(), "(h) no file: silent, off");
  { std::ofstream(path) << "on\n"; }
  Expect(reload.Refresh(path, 1 * 1000 * kMs + 500 * kMs, gate).empty() && !gate.on(),
         "(h) read at most once a second");
  const std::string on_line = reload.Refresh(path, 2 * 1000 * kMs + 1, gate);
  Expect(gate.on() && Has(on_line, "Present on demand (fix 287): on, from present-on-demand.txt") &&
             Has(on_line, "a new one within 100 ms"),
         "(h) the file says on: the line (" + on_line + ")");
  Expect(reload.Refresh(path, 4 * 1000 * kMs, gate).empty(), "(h) unchanged: no line");
  { std::ofstream(path) << "on active 60 maybe\n"; }
  const std::string changed = reload.Refresh(path, 6 * 1000 * kMs, gate);
  Expect(gate.active_ns() == 60 * kMs && Has(changed, "within 60 ms") &&
             Has(changed, "; words not understood: maybe"),
         "(h) a change: the line with the new values (" + changed + ")");
  std::remove(path);
  const std::string gone = reload.Refresh(path, 8 * 1000 * kMs, gate);
  Expect(!gate.on() && gone == "Present on demand (fix 287): off, no present-on-demand.txt (the default)",
         "(h) the file removed: off, the line (" + gone + ")");
  { std::ofstream(path) << "off\n"; }
  const std::string off_file = reload.Refresh(path, 10 * 1000 * kMs, gate);
  Expect(off_file == "Present on demand (fix 287): off, from present-on-demand.txt",
         "(h) a file that says off: its line (" + off_file + ")");
  std::remove(path);
  pg::Gate gate2;
  pg::SwitchReload reload2;
  { std::ofstream(path) << "off\n"; }
  Expect(Has(reload2.Refresh(path, 1, gate2), "off, from present-on-demand.txt"),
         "(h) at the start, a file present: its line once");
  std::remove(path);
}

void CheckLine() {
  pg::Gate gate;
  pg::Settings settings;
  settings.on = true;
  gate.SetSettings(settings);
  const int64_t base = 1000 * 1000 * kMs;
  // 30 s: 60 passes a second, 20 paints of new pictures, 40 skips; 1 UI-busy paint, 2 game-idle,
  // 3 reconnect, 4 limit/framegen in all; 40 timed waits a second, 20 of them woken.
  int64_t t = base;
  gate.NotePass(t);  // starts the window
  for (int n = 0; n < 30 * 60 - 1; ++n) {
    t += 16683350;
    gate.NotePass(t);
  }
  auto decide = [&](bool new_picture, bool quiet, int limit_choice, bool reconnect, int64_t last) {
    gate.Arm(quiet);
    gate.ShouldSkip(new_picture ? gate.painted_refreshes() + 1 : gate.painted_refreshes(), last,
                    limit_choice, false, reconnect, false, t);
    if (!gate.Disarm()) gate.Painted(gate.painted_refreshes() + (new_picture ? 1 : 0), t);
  };
  for (int n = 0; n < 30 * 20; ++n) decide(true, true, 0, false, t);
  for (int n = 0; n < 30 * 40; ++n) decide(false, true, 0, false, t - 10 * kMs);
  decide(false, false, 0, false, t);
  for (int n = 0; n < 2; ++n) decide(false, true, 0, false, t - 500 * kMs);
  for (int n = 0; n < 3; ++n) decide(false, true, 0, true, t);
  for (int n = 0; n < 4; ++n) decide(false, true, pl::k30, false, t);
  for (int n = 0; n < 30 * 40; ++n) {
    const bool woken = n % 2 == 0;
    gate.NoteTimedWait(woken, t);
    if (woken) gate.Painted(gate.painted_refreshes() + 1, t + 300000);  // 0.3 ms to the paint
  }
  Expect(gate.Report(base + 29 * 1000 * kMs).empty(), "(i) no line before 30 s");
  const std::string line = gate.Report(base + 30 * 1000 * kMs);
  std::printf("%s\n", line.c_str());
  Expect(line ==
             "Present on demand (fix 287): 30 s: loop 60.0/s, paints 20.3/s (new picture 20.0, UI "
             "busy 0.0, limit/framegen 0.1, game idle 0.1, reconnect 0.1), repeats skipped 40.0/s, "
             "timed waits 40.0/s (longest loop gap 16.7 ms), woken by a picture 20.0/s, wake to "
             "paint median 0.30 ms",
         "(i) the 30 s line");
  Expect(gate.reason_count(pg::kPaintUiBusy) == 0 && gate.passes() == 0,
         "(i) the line starts a new window");
  Expect(gate.Report(base + 61 * 1000 * kMs).size() > 0, "(i) the next window's line after 30 s more");
  // Off: no line, the window ends.
  gate.SetSettings(pg::Settings());
  gate.NotePass(base + 62 * 1000 * kMs);
  Expect(gate.Report(base + 200 * 1000 * kMs).empty(), "(i) off: no line");
  Expect(pg::SwitchLine(pg::Settings(), false) ==
             "Present on demand (fix 287): off, no present-on-demand.txt (the default)",
         "(i) the switch line without a file");
  pg::Settings on;
  on.on = true;
  Expect(pg::SwitchLine(on, true) ==
             "Present on demand (fix 287): on, from present-on-demand.txt (repeats not presented "
             "while the game makes pictures: a new one within 100 ms; UI quiet, frame generation "
             "off, limit Automatic or No limit)",
         "(i) the switch line, on");
}

// The text between `from` and the first `to` after it.
std::string Between(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return std::string();
  const size_t b = text.find(to, a + from.size());
  return text.substr(a, b == std::string::npos ? std::string::npos : b - a);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts, const std::string& what) {
  size_t at = 0;
  for (const std::string& part : parts) {
    const size_t found = text.find(part, at);
    if (found == std::string::npos) {
      Expect(false, "(j) " + what + ": missing or out of order: " + part);
      return;
    }
    at = found + part.size();
  }
}

void CheckTree() {
  const std::string pr = ReadText(".deps/xenia-canary/src/xenia/ui/presenter.cc");
  const std::string game = ReadText("src/canary_game_main.cpp");
  const std::string limit = ReadText("include/xbox360ps5/present_limit.hpp");
  const std::string drawer = ReadText(".deps/xenia-canary/src/xenia/ui/imgui_drawer.h");
  Expect(!pr.empty() && !game.empty() && !limit.empty() && !drawer.empty(), "(j) the tree's files");
  const std::string paint = Between(pr, "void Presenter::PaintFromUIThread(bool force_paint) {",
                                    "\n}\n");
  InOrder(paint,
          {"bool do_paint = force_paint || draw_ui;",
           "if (ui_thread_paint_requested_.exchange(false, std::memory_order_relaxed)) {",
           "#if XBOX360PS5_PRESENT_GATE", "if (present_gate.armed()) {",
           "paint_mode_ != PaintMode::kUIThreadOnRequest ||",
           "SurfacePaintConnectionState::kConnectedPaintable;",
           "present_gate.ShouldSkip(limit.refreshes(), limit.last_arrival(),",
           "cvars::ps5_frame_interpolation", "reconnect, force_paint, pg::NowNs())) {",
           "do_paint = false;", "PaintResult paint_result = PaintResult::kNotPresented;",
           "if (do_paint) {", "so it starts right).\n    xbox360ps5::present_gate::Instance().Painted(",
           "present_limit::Instance().refreshes()", "PaintAndPresent(draw_ui);"},
          "PaintFromUIThread: the gate after the request flag, before the paint; Painted at every paint");
  Expect(Count(pr, "ShouldSkip(") == 1 && Count(pr, ".Painted(") == 1,
         "(j) the presenter asks the gate in one place and records paints in one");
  const std::string refresh = Between(pr, "bool Presenter::RefreshGuestOutput(", "\n}\n");
  InOrder(refresh,
          {"present_limit::Instance().NoteRefresh(", "#if XBOX360PS5_PRESENT_GATE",
           "static xbox360ps5::present_gate::SwitchReload present_gate_switch;",
           "XBOX360PS5_DATA_ROOT \"/present-on-demand.txt\"", "XELOGW(\"{}\", present_gate_line);",
           "RequestPaintOrConnectionRecoveryViaWindow(true);"},
          "the switch reloads with the new picture (the GPU thread), before the paint request");
  InOrder(pr,
          {"#include \"xbox360ps5/present_limit.hpp\"", "#define XBOX360PS5_PRESENT_LIMIT 1",
           "#if __has_include(\"xbox360ps5/present_gate.hpp\") && XBOX360PS5_PRESENT_LIMIT",
           "#include \"xbox360ps5/app_identity.hpp\"", "#define XBOX360PS5_PRESENT_GATE 1",
           "DECLARE_bool(ps5_frame_interpolation);"},
          "the presenter's includes");
  // The game loop.
  Expect(Count(game, "gate.Arm(") == 1 && Count(game, ".Disarm()") == 1,
         "(j) one place arms the gate: the game loop");
  Expect(Count(game, "context.Tick(); window.Paint();") == 9,
         "(j) the other loops' paints unchanged (and the game loop's when off)");
  const std::string loop = Between(game, "namespace pg = xbox360ps5::present_gate;",
                                   "xbox360ps5::hang_watch::ui_loop.Mark(xbox360ps5::hang_watch::kUiSample);");
  InOrder(loop,
          {"const int64_t gate_loop_start = pg::NowNs();",
           "const size_t gate_base_dialogs = drawer.dialog_count();",
           "while (!context.HasQuitFromUIThread()) {",
           "xbox360ps5::hang_watch::ui_loop.Mark(xbox360ps5::hang_watch::kUiPaint);",
           "if (pg::Gate& gate = pg::Instance(); !gate.on()) {", "gate.NotePass(0);",
           "context.Tick(); window.Paint();", "} else {",
           "guide.open || library_open || swallow || keyboard_suppressed ||",
           "xe::ui::controller_keyboard::Active() || stalled_notice ||",
           "xbox360ps5::motion::enabled.load()", "xbox360ps5::harmonix_keys::needed.load()",
           "drawer.dialog_count() > gate_base_dialogs", "drawer.notification_count() != 0;",
           "context.Tick(!gate_woken);", "gate.NotePass(pass_start);",
           "gate.Arm(pg::UiQuiet(ui_busy, pass_start, gate_loop_start, gate_ui_busy_at));",
           "window.Paint();", "if (gate.Disarm()) {",
           "pg::NextWakeNs(pass_start, now, pg::PeriodNs(limit.output_hz()))",
           "gate.NewPicture(limit.refreshes())", "gate.NoteTimedWait(gate_woken, pg::NowNs());",
           "gate.Report(pg::NowNs())"},
          "the game loop: off as before; on, the UI's state, the armed paint, the timed wait, the line");
  InOrder(game,
          {"void Tick(bool wait = true) {", "if (!wait) return;",
           "wake_.wait_for(lock, std::chrono::milliseconds(2));", "bool TickUntil(int64_t deadline_ns",
           "xbox360ps5::present_gate::WaitForPicture(", "ExecutePendingFunctionsFromUIThread();",
           "wake_.wait_until(lock,", "void Wake() {", "{ std::lock_guard lock(mutex_); }",
           "wake_.notify_all();"},
          "NativeContext: Tick and TickUntil");
  InOrder(game,
          {"void RequestPaintImpl() override {",
           "if (xbox360ps5::present_gate::Instance().on()) context_.Wake();",
           "NativeContext& context_;  // fix 287"},
          "a paint request wakes the wait while on");
  Expect(Has(limit, "double output_hz() const { return output_hz_.load(std::memory_order_relaxed); }") &&
             Has(limit, "uint64_t refreshes() const { return refreshes_.load(std::memory_order_relaxed); }") &&
             Has(limit, "int64_t last_arrival() const { return last_arrival_.load(std::memory_order_relaxed); }"),
         "(j) present_limit's getters");
  Expect(Has(drawer, "size_t dialog_count() const { return dialogs_.size(); }") &&
             Has(drawer, "size_t notification_count() const { return notifications_.size(); }"),
         "(j) the drawer's counts");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX287
  CheckDecide();
  CheckSimulation();
  CheckGameIdle();
  CheckPeriod();
  CheckDeadline();
  CheckWait();
  CheckQuiet();
  CheckSwitch();
  CheckLine();
  CheckTree();
  if (failures) {
    std::printf("check-present-gate: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: present on demand (fix 287)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("287-present-on-demand") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 287 but present_gate.hpp is missing\n");
    return 1;
  }
  std::printf("skipped: fix 287 not in this tree\n");
  return 0;
#endif
}
