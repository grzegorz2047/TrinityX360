// SPDX-License-Identifier: MIT
// Host check of TEST patch 203 (tools/source-1.0.2/fixes/203-rest-resume-diag.patch), a diagnostic
// for a test image only: the rest-mode and exit trail. Drives include/xbox360ps5/rest_diag.hpp (the
// switch file; the rest rule on steady_clock with a heartbeat and the focus poll, with no rest at
// the first observation or during a long load; the focus trail's dedupe and caps; eventNum; the
// hang-watch retention with HANG files; the shader dumps' unique names and their cap; the lines)
// and fix 49's GpuBusy with a counter that goes back (include/xbox360ps5/frame_cost.hpp). Then,
// run from the assembled tree's root, checks that src/canary_game_main.cpp and
// platform/ps5/crash_report.cpp wire it: the poll's hook, the events looked up and never imported,
// the heartbeat, the probe on a thread of its own with a 500 ms fence wait, the exit steps on the
// ways out and in the LoadExec wrapper, the signal line, the retention, the dump names, and fsync.
// No __has_include fallback: a tree without the header fails to build this check, and a build that
// leaves fix 203 out skips it in run-fix-checks.sh (fix_of).
#include "xbox360ps5/rest_diag.hpp"
#include "xbox360ps5/frame_cost.hpp"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace rd = xbox360ps5::rest_diag;

int failures = 0;
void Expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}
bool Contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

void CheckSwitch() {
  using M = rd::Mode;
  Expect(rd::kDefaultMode == M::kProbe, "the test patch is on by default, with the probe");
  Expect(rd::On() && rd::ProbeOn(), "and on at the start");
  Expect(rd::ParseSwitch("off") == M::kOff, "\"off\" turns it off");
  Expect(rd::ParseSwitch("  OFF \r\n") == M::kOff, "in any case, with spaces and a line end");
  Expect(rd::ParseSwitch("0\n") == M::kOff, "\"0\" turns it off");
  Expect(rd::ParseSwitch("trail\n") == M::kTrail && rd::ParseSwitch(" Trail\r\n") == M::kTrail,
         "\"trail\": the trail without the probes (the A/B run)");
  Expect(rd::ParseSwitch("probe") == M::kProbe && rd::ParseSwitch("PROBE \n") == M::kProbe, "\"probe\": all of it");
  Expect(rd::ParseSwitch("on") == rd::kDefaultMode, "\"on\" leaves the default");
  Expect(rd::ParseSwitch("") == rd::kDefaultMode, "an empty line leaves it as the default");
  Expect(rd::ParseSwitch("offf") == rd::kDefaultMode, "a longer word is not \"off\"");
  Expect(rd::ParseSwitch("trails") == rd::kDefaultMode, "nor \"trail\"");
  // The modes as the app reads them.
  rd::mode.store(int(M::kTrail));
  Expect(rd::On() && !rd::ProbeOn(), "trail: on, no probe");
  Expect(!rd::QuietProbes(), "trail before any rest: the hang watch probes and dumps as usual");
  rd::rested.store(true);
  Expect(rd::QuietProbes(), "trail after a rest: no thread probes or shader dumps");
  rd::mode.store(int(M::kProbe));
  Expect(!rd::QuietProbes(), "probe mode after a rest: all of it");
  rd::mode.store(int(M::kOff));
  Expect(!rd::On() && !rd::ProbeOn() && !rd::QuietProbes(), "off: nothing (the hang watch as without the patch)");
  rd::rested.store(false);
  rd::mode.store(int(rd::kDefaultMode));
  Expect(!rd::QuietAfterRest(M::kTrail, false) && rd::QuietAfterRest(M::kTrail, true) &&
             !rd::QuietAfterRest(M::kProbe, true) && !rd::QuietAfterRest(M::kOff, true),
         "QuietAfterRest: trail mode after a rest only");
}

void CheckResumeRule() {
  {
    rd::ResumeDetector d;
    Expect(d.Beat(100000) == 0, "the first beat is no gap");
    Expect(d.Poll(100005) == 0, "the first poll is no gap");
    uint64_t t = 100000;
    bool any = false;
    for (int n = 0; n < 60; ++n) {
      t += rd::kBeatMs;
      any = any || d.Beat(t) != 0 || d.Poll(t + 8) != 0;
    }
    Expect(!any, "a minute of beats and polls is no rest");
  }
  {
    // The first poll long after the start (a game that read no pad for minutes) is no rest.
    rd::ResumeDetector d;
    for (uint64_t t = 0; t <= 300000; t += 1000) d.Beat(t);
    Expect(d.Poll(300100) == 0, "the first poll, however late, is no rest");
  }
  {
    // A long load: the pad is not read for 40 s while the heartbeat goes on.
    rd::ResumeDetector d;
    d.Beat(0);
    d.Poll(10);
    uint64_t found = 0;
    for (uint64_t t = 1000; t <= 40000; t += 1000) found += d.Beat(t);
    found += d.Poll(40500);
    Expect(found == 0, "a 40 s load with the heartbeat running is no rest");
    Expect(d.resumes() == 0, "nothing counted");
  }
  {
    // A rest seen first by the heartbeat: 4628 s frozen (the report's stall), then the poll.
    rd::ResumeDetector d;
    for (uint64_t t = 0; t <= 10000; t += 1000) {
      d.Beat(t);
      d.Poll(t + 16);
    }
    const uint64_t woke = 10000 + 4628200;
    const uint64_t gap = d.Beat(woke);
    Expect(gap == 4628200, "the heartbeat reports the stop's length");
    Expect(d.Poll(woke + 20) == 0, "the poll after it does not report the same stop again");
    Expect(d.Beat(woke + 1000) == 0 && d.Poll(woke + 1016) == 0, "nor the next beat and poll");
    Expect(d.resumes() == 1, "one rest");
  }
  {
    // The same rest seen first by the poll (the pad thread woke first).
    rd::ResumeDetector d;
    for (uint64_t t = 0; t <= 10000; t += 1000) {
      d.Beat(t);
      d.Poll(t + 500);
    }
    const uint64_t woke = 10500 + 600000;
    Expect(d.Poll(woke) == 600000, "the poll reports a stop the heartbeat also slept through");
    Expect(d.Beat(woke + 300) == 0, "the heartbeat's late beat is the same stop");
    Expect(d.resumes() == 1, "one rest");
    // A second rest later is a rest of its own.
    for (uint64_t t = woke + 1300; t <= woke + 20300; t += 1000) {
      d.Beat(t);
      d.Poll(t + 5);
    }
    Expect(d.Beat(woke + 20300 + 90000) == 90000, "a second rest later is reported too");
    Expect(d.resumes() == 2, "two rests");
  }
  {
    rd::ResumeDetector d;
    d.Beat(0);
    Expect(d.Beat(rd::kResumeGapMs) == 0, "a gap of exactly 5 s is no rest");
    Expect(d.Beat(2 * rd::kResumeGapMs + 1) == rd::kResumeGapMs + 1, "over 5 s is a rest");
  }
  {
    // A beat that lands between the poll's clock read and its call (the poll's status call and
    // focus lines come first): a 41 s load with the heartbeat running is still no rest.
    rd::ResumeDetector d;
    d.Beat(0);
    d.Poll(10);
    for (uint64_t t = 1000; t <= 41000; t += 1000) d.Beat(t);
    Expect(d.Poll(40999) == 0, "a beat newer than the poll is recent: no rest");
    Expect(d.resumes() == 0, "nothing counted");
    // And a real rest after it is still seen.
    Expect(d.Beat(41000 + 600000) == 600000, "a rest after that is reported");
  }
  {
    // The heartbeat's own work after a beat (lines fsync'd, the probe's 2 s wait): Rebase.
    rd::ResumeDetector d;
    for (uint64_t t = 600000; t <= 610000; t += 1000) d.Beat(t);
    rd::ResumeDetector without = d;
    Expect(without.Beat(615200) == 5200, "(without Rebase, 4.2 s of its own work and a 1 s sleep read as a rest)");
    d.Rebase(614200);
    Expect(d.Beat(615200) == 0, "a beat delayed by its own probe and lines is no rest");
    Expect(d.Poll(615300) == 0, "nor the poll after it");
    Expect(d.resumes() == 0, "nothing counted");
    Expect(d.Beat(616200 + 90000) == 91000, "a real rest after it is still reported");
    rd::ResumeDetector fresh;
    fresh.Rebase(5000);
    Expect(fresh.Beat(9000000) == 0, "Rebase before the first beat starts nothing");
  }
  {
    // Without a heartbeat (it could not start) the poll's rule stands alone.
    rd::ResumeDetector d;
    d.Poll(0);
    Expect(d.Poll(3000) == 0, "3 s between polls is no rest");
    Expect(d.Poll(9500) == 6500, "6.5 s between polls is, without a heartbeat");
  }
}

void CheckCounterWatch() {
  using S = rd::CounterWatch::Step;
  rd::CounterWatch w;
  Expect(w.Check(0, 5, 0) == S::kIdle, "idle until a rest");
  // The incident: armed right after the wake, nothing completes until the game draws ~37 s later.
  w.Arm(1000, 9000000, 0);
  Expect(w.Check(1000, 9000000, 0) == S::kWait && w.Check(30000, 9000000, 0) == S::kWait, "no new end: waits");
  Expect(w.Check(38000, 1200, 1) == S::kChanged, "the first new end after the rest (it went back) is logged");
  Expect(w.Check(39000, 1300, 1) == S::kIdle, "once");
  w.Arm(1000, 9000000, 0);
  Expect(w.Check(2000, 9000000, 1) == S::kChanged, "a grown went-back count alone counts");
  w.Arm(1000, 9000000, 0);
  Expect(w.Check(1000 + rd::kCounterWatchMs - 1, 9000000, 0) == S::kWait, "waits up to the cap");
  Expect(w.Check(1000 + rd::kCounterWatchMs, 9000000, 0) == S::kTimedOut, "then one line says nothing changed");
  Expect(w.Check(1000 + rd::kCounterWatchMs + 5000, 9000000, 0) == S::kIdle, "once");
  rd::Held before;
  before.gpu_end_tick = 9000000;
  before.timestamps = true;
  Expect(Contains(rd::CounterTimeoutLine(before, 9000000, 0), "unchanged 120 s after the rest"), "the timeout line");
  Expect(Contains(rd::CounterLine(before, true, 1200, 1, "at its first change after it"),
                  "before the rest 9000000, at its first change after it 1200: went back"),
         "the change line names its moment");
}

void CheckProbeGate() {
  using S = rd::ProbeGate::Step;
  rd::ProbeGate g;
  Expect(g.Check(0, true, true, 1) == S::kIdle, "idle until a rest in probe mode");
  // The incident: the wake at 0, the shell in front (app in the background), no swaps until 37 s.
  g.Arm(1000, 500);
  Expect(g.Check(1000, true, false, 500) == S::kWait, "not at the first beat after the wake");
  Expect(g.Check(5000, true, false, 501) == S::kWait, "not while the system is on top, though the game swapped");
  Expect(g.Check(30000, true, true, 500) == S::kWait, "not on top without a new swap");
  Expect(g.Check(37000, true, true, 502) == S::kRun, "on top and swapping again: the probe runs");
  Expect(g.Check(38000, true, true, 503) == S::kIdle, "once");
  // No focus reading (the status call failed or is missing): the swaps alone decide.
  g.Arm(0, 10);
  Expect(g.Check(1000, false, false, 10) == S::kWait && g.Check(2000, false, false, 11) == S::kRun,
         "without a focus reading the game's swaps decide");
  // Never back on top within the cap: dropped, not run.
  g.Arm(0, 10);
  Expect(g.Check(rd::kProbeWaitCapMs - 1, true, false, 99) == S::kWait, "waits up to the cap");
  Expect(g.Check(rd::kProbeWaitCapMs, true, false, 99) == S::kDrop, "then the probe is dropped");
  Expect(!g.armed(), "and the gate is idle");
}

void CheckEventCount() {
  const uint8_t raw[8] = {0x02, 0x00, 0x00, 0x00, 1, 0, 0, 0};
  Expect(rd::EventCount(0, raw, sizeof(raw)) == 2, "eventNum is the first int32, little-endian");
  const uint8_t big[4] = {0x01, 0x02, 0x00, 0x00};
  Expect(rd::EventCount(0, big, 4) == 0x201, "all four bytes");
  Expect(rd::EventCount(int(0x80A10001), raw, sizeof(raw)) == -1, "a failed call has none");
  Expect(rd::EventCount(0, raw, 3) == -1, "nor a short record");
  Expect(rd::EventCount(0, nullptr, 8) == -1, "nor no record");
}

rd::Reading Read(bool valid, bool overlaid, bool background, int32_t events = 0) {
  rd::Reading r;
  r.valid = valid;
  r.overlaid = overlaid;
  r.background = background;
  r.events = valid ? events : -1;
  return r;
}

void CheckFocusTrail() {
  rd::FocusTrail trail;
  auto lines = trail.Observe(Read(true, false, false), 1000);
  Expect(lines.size() == 2, "the first reading: its status and its eventNum");
  Expect(!lines.empty() && Contains(lines[0], "first reading") && Contains(lines[0], "the app is on top"),
         "the first line says the app is on top");
  Expect(trail.Observe(Read(true, false, false), 1016).empty(), "the same status again writes nothing");
  for (int n = 0; n < 100; ++n) Expect(trail.Observe(Read(true, false, false), 1032 + n).empty(), "nor a hundred times");
  lines = trail.Observe(Read(true, true, false), 2000);
  Expect(lines.size() == 1 && Contains(lines[0], "overlaid 1, background 0") && Contains(lines[0], "the system is on top"),
         "the guide or quick menu on top: one line");
  Expect(trail.Observe(Read(true, true, false), 2016).empty(), "once");
  lines = trail.Observe(Read(true, true, true), 2032);
  Expect(lines.size() == 1 && Contains(lines[0], "background 1"), "the app in the background: one line");
  lines = trail.Observe(Read(false, false, false), 2048);
  Expect(lines.size() == 1 && Contains(lines[0], "no reading"), "a failed reading: one line");
  Expect(trail.Observe(Read(false, true, true), 2064).empty(), "failed readings are one status, whatever their bytes");
  lines = trail.Observe(Read(true, false, false, 0), 3000);
  Expect(lines.size() == 1 && Contains(lines[0], "the app is on top"), "back on top: one line (eventNum unchanged)");
  lines = trail.Observe(Read(true, false, false, 3), 3016);
  Expect(lines.size() == 1 && Contains(lines[0], "eventNum 3 (was 0)"), "eventNum's change: one line");
  Expect(trail.Observe(Read(true, false, false, 3), 3032).empty(), "eventNum unchanged: nothing");

  // A status that flaps is capped, with one line that says so.
  rd::FocusTrail flapping;
  size_t total = 0, further = 0;
  for (unsigned n = 0; n < 2 * rd::kMaxFocusLines; ++n) {
    for (const auto& line : flapping.Observe(Read(true, n % 2 == 1, false, 0), n)) {
      ++total;
      if (Contains(line, "further focus changes are not logged")) ++further;
    }
  }
  Expect(further == 1, "past the cap one line says so, once");
  Expect(total == rd::kMaxFocusLines + 1 + 1, "the cap's lines, the note and the first eventNum line");
}

void CheckRetention() {
  // 20 files a minute apart, newest last; files 2, 3, 5, 7, 8 and 9 hold a HANG report.
  const std::set<int> reports = {2, 3, 5, 7, 8, 9};
  std::vector<rd::LogFile> files;
  for (int n = 0; n < 20; ++n) {
    char name[64];
    std::snprintf(name, sizeof(name), "hang-watch-424107DD-20261128-%02d0000-UTC.txt", n);
    files.push_back({name, 1000 + 60 * n, reports.count(n) != 0});
  }
  auto remove = rd::HangWatchToRemove(files, 12, 4);
  std::set<std::string> gone(remove.begin(), remove.end());
  const auto name_of = [&](int n) { return files[size_t(n)].name; };
  for (int n = 8; n < 20; ++n) Expect(!gone.count(name_of(n)), "the newest 12 stay");
  // Older than the newest 12: 0..7; with reports 2, 3, 5, 7: all four kept.
  for (int n : {2, 3, 5, 7}) Expect(!gone.count(name_of(n)), "an older file with a HANG report stays (4 at most)");
  for (int n : {0, 1, 4, 6}) Expect(gone.count(name_of(n)) == 1, "an older file without a report goes");
  Expect(remove.size() == 4, "four removed");

  // A fifth older report: the oldest report goes, as a newer one exists.
  files[1].hang_report = true;
  remove = rd::HangWatchToRemove(files, 12, 4);
  gone = std::set<std::string>(remove.begin(), remove.end());
  Expect(gone.count(name_of(1)) == 1 && !gone.count(name_of(2)), "past 4 reports the oldest goes, the newer stay");

  // The session of the report: the only HANG file, the oldest of 13: it stays.
  std::vector<rd::LogFile> thirteen(files.begin() + 7, files.end());
  for (auto& f : thirteen) f.hang_report = false;
  thirteen.front().hang_report = true;
  Expect(rd::HangWatchToRemove(thirteen, 12, 4).empty(), "the oldest file is kept while it holds the only report");
  thirteen.front().hang_report = false;
  remove = rd::HangWatchToRemove(thirteen, 12, 4);
  Expect(remove.size() == 1 && remove[0] == thirteen.front().name, "without a report the 13th goes, as before");

  // Without any report: exactly the old rule (the newest `keep`), whatever order they come in.
  std::vector<rd::LogFile> plain;
  for (int n = 19; n >= 0; --n) plain.push_back({name_of(n), files[size_t(n)].mtime, false});
  remove = rd::HangWatchToRemove(plain, 11, 4);
  Expect(remove.size() == 9, "11 kept of 20, 9 removed");
  for (const auto& name : remove) Expect(name < name_of(9), "only the oldest are removed");
  // The same time of change: the name (its UTC time) decides.
  std::vector<rd::LogFile> ties = {{"hang-watch-a-20261128-000001-UTC.txt", 5, false},
                                   {"hang-watch-a-20261128-000002-UTC.txt", 5, false}};
  remove = rd::HangWatchToRemove(ties, 1, 0);
  Expect(remove.size() == 1 && remove[0] == ties[0].name, "a tie keeps the later name");
  Expect(rd::IsHangWatchName("hang-watch-424107DD-20261128-063504-UTC.txt") && rd::IsHangWatchName("hang-watch.txt"),
         "the hang-watch files");
  Expect(!rd::IsHangWatchName("hang-5F7E7BB14B975898-vs.txt"), "not a shader dump");

  rd::ReportScanner scanner;
  scanner.Feed("[X360] HANG watch started\n[X360] HANG rep", 41);
  Expect(!scanner.found(), "half a line is no report");
  scanner.Feed("ort: UI loop unchanged", 22);
  Expect(scanner.found(), "a report across two reads is found");
  rd::ReportScanner again;
  const std::string text = "[X360] HANG report again: UI loop unchanged\n";
  again.Feed(text.data(), text.size());
  Expect(again.found(), "\"HANG report again\" counts");
  rd::ReportScanner none;
  const std::string beats = "[X360] HANG still +5 s\n[X360] HANG over after 900 ms\n";
  none.Feed(beats.data(), beats.size());
  Expect(!none.found(), "beats and an ended stop are no report");
}

void CheckDumpNames() {
  std::tm utc{};
  utc.tm_year = 2026 - 1900;
  utc.tm_mon = 10;
  utc.tm_mday = 28;
  utc.tm_hour = 9;
  utc.tm_min = 21;
  utc.tm_sec = 5;
  const std::string first = rd::DumpName(0x5F7E7BB14B975898ull, "vs", 1, utc);
  Expect(first == "hang-5F7E7BB14B975898-vs-e1-20261128-092105Z", "the hash, kind, episode and UTC time");
  const std::string second = rd::DumpName(0x5F7E7BB14B975898ull, "vs", 2, utc);
  Expect(first != second, "the same shader in the next episode gets a name of its own");
  std::tm later = utc;
  later.tm_hour = 7;
  later.tm_min = 52;
  later.tm_sec = 37;
  Expect(rd::DumpName(0x5F7E7BB14B975898ull, "vs", 1, later) != first,
         "and in another session (the rest's first episode at 07:52 against 09:21)");
  Expect(rd::IsUniqueDumpName(first + ".ucode") && rd::IsUniqueDumpName(first + ".txt"), "both files are dumps");
  Expect(rd::IsUniqueDumpName(rd::DumpName(0xDF137A7A0C2D9E7Full, "ps", 123, utc) + ".txt"), "a pixel shader too");
  Expect(!rd::IsUniqueDumpName("hang-5F7E7BB14B975898-vs.ucode"), "an old hash-only dump is never pruned");
  Expect(!rd::IsUniqueDumpName("hang-watch-424107DD-20261128-063504-UTC.txt"), "nor a hang-watch file");
  Expect(!rd::IsUniqueDumpName(first + ".log"), "nor another extension");
  Expect(!rd::IsUniqueDumpName("hang-5F7E7BB14B97589X-vs-e1-20261128-092105Z.txt"), "nor a bad hash");
  Expect(!rd::IsUniqueDumpName("hang-5F7E7BB14B975898-gs-e1-20261128-092105Z.txt"), "nor another kind");
  Expect(!rd::IsUniqueDumpName("hang-5F7E7BB14B975898-vs-e-20261128-092105Z.txt"), "nor no episode");

  std::vector<rd::LogFile> files;
  for (int n = 0; n < 120; ++n) {
    std::tm at = utc;
    at.tm_sec = n % 60;
    at.tm_min = 21 + n / 60;
    files.push_back({rd::DumpName(uint64_t(n), "ps", unsigned(n), at) + ".ucode", 5000 + n, false});
  }
  files.push_back({"hang-5F7E7BB14B975898-vs.ucode", 1, false});
  files.push_back({"Game-Culdcept.log", 2, false});
  const auto remove = rd::DumpsToRemove(files, rd::kKeepDumpFiles);
  Expect(remove.size() == 120 - rd::kKeepDumpFiles, "the newest 96 dumps stay");
  bool only_dumps = true, only_old = true;
  for (const auto& name : remove) {
    only_dumps = only_dumps && rd::IsUniqueDumpName(name);
    for (int n = 120 - int(rd::kKeepDumpFiles); n < 120; ++n) only_old = only_old && name != files[size_t(n)].name;
  }
  Expect(only_dumps, "nothing but the unique dumps is removed");
  Expect(only_old, "the oldest are removed");
}

void CheckLines() {
  rd::Held before;
  before.timestamps = true;
  before.gpu_end_tick = 9000000;
  before.vblanks = 4321;
  before.vblank_age_ms = 400;
  before.swaps = 99;
  before.device = true;
  before.presenter = true;
  before.wall_ms = 1000;
  const std::string resumed = rd::ResumeLine(4628200, "heartbeat", before, 1000 + 4628300);
  Expect(Contains(resumed, "Rest mode (fix 203): resumed after 4628.2 s"), "the rest's line and its length");
  Expect(Contains(resumed, "heartbeat") && Contains(resumed, "wall clock 4628.3 s"), "who saw it, and the wall clock");
  Expect(Contains(resumed, "end tick 9000000") && Contains(resumed, "vblank counter 4321") &&
             Contains(resumed, "Vulkan device held") && Contains(resumed, "presenter held"),
         "what the app held");
  Expect(rd::CompareCounter(9000000, 1200) == rd::Counter::kWentBack, "a lower end tick went back");
  Expect(rd::CompareCounter(9000000, 9100000) == rd::Counter::kMovedOn, "a higher one moved on");
  Expect(rd::CompareCounter(9000000, 9000000) == rd::Counter::kNoNew, "the same one: nothing new");
  Expect(Contains(rd::CounterLine(before, true, 1200, 300), "went back"), "the counter line says it went back");
  rd::Held off;
  Expect(Contains(rd::CounterLine(off, false, 0, 0), "not measured"), "without fix 49's timestamps it says so");
  rd::Probe probe;
  probe.answered = true;
  probe.create = probe.submit = probe.wait = 0;
  Expect(Contains(rd::ProbeLine(probe), "the queue drains"), "a fence signalled");
  probe.wait = 2;
  Expect(Contains(rd::ProbeLine(probe), "did not drain in 500 ms"), "VK_TIMEOUT");
  rd::Probe stuck;
  stuck.stage = rd::kSubmitting;
  Expect(Contains(rd::ProbeLine(stuck), "no answer") && Contains(rd::ProbeLine(stuck), "vkQueueSubmit"),
         "no answer: the call the helper is in");
  Expect(rd::ExitLine("guide: Exit emulator") == "Exit (fix 203): guide: Exit emulator", "the exit line");
  Expect(rd::kProbeFenceMs == 500 && rd::kProbeAnswerMs > rd::kProbeFenceMs, "the probe's limits");
}

void CheckGpuCounter() {
  namespace fc = xbox360ps5::frame_cost;
  fc::GpuBusy busy;
  busy.SetPeriod(1.0, 64);
  const uint64_t back_before = fc::gpu_went_back.load();
  busy.Add(1000, 2000);
  busy.Add(2100, 3000);
  Expect(fc::gpu_last_end_tick.load() == 3000, "the newest end tick is kept");
  Expect(fc::gpu_went_back.load() == back_before, "a counter that goes on is not counted");
  // After a rest the GPU's counter restarted lower: GPU busy then adds nothing.
  const uint64_t busy_before = fc::totals.gpu_busy_ns.load();
  busy.Add(10, 20);
  Expect(fc::gpu_last_end_tick.load() == 20, "the end tick after the rest is the new, lower one");
  Expect(fc::gpu_went_back.load() == back_before + 1, "and the counter going back is counted");
  Expect(fc::totals.gpu_busy_ns.load() == busy_before, "(GPU busy adds 0: the reading this diagnostic explains)");
}

std::string ReadFile(const char* path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

// The text between `from` and the next `to` (empty when not found).
std::string Between(const std::string& text, const char* from, const char* to) {
  const size_t start = text.find(from);
  if (start == std::string::npos) return {};
  const size_t end = text.find(to, start + 1);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

void CheckTreeWiring() {
  const std::string main_cpp = ReadFile("src/canary_game_main.cpp");
  const std::string report_cpp = ReadFile("platform/ps5/crash_report.cpp");
  const std::string report_hpp = ReadFile("include/xbox360ps5/crash_report.hpp");
  if (main_cpp.empty() || report_cpp.empty() || report_hpp.empty()) {
    std::printf("FAIL: src/canary_game_main.cpp or platform/ps5/crash_report.cpp not found (run from the tree's root)\n");
    ++failures;
    return;
  }
  const auto has = [&](const char* text) { return Contains(main_cpp, text); };
  Expect(has("#include \"xbox360ps5/rest_diag.hpp\""), "canary_game_main.cpp includes the diagnostic");
  Expect(has("XBOX360PS5_DATA_ROOT \"/rest-diag.txt\"") && has("rd::ParseSwitch(line)"), "the switch file");
  Expect(has("rest203::Start(log_root, log_ready);"), "started once the logs folder is known");
  Expect(main_cpp.find("rest203::Start(log_root, log_ready);") < main_cpp.find("  NativePad pad;"),
         "before the pad (which looks the event call up only while it is on)");
  Expect(has("std::thread(Heartbeat).detach();") && has("detector.Beat(now)"), "the heartbeat thread");
  Expect(has("log_root / \"rest-trail.txt\"") && has("xbox360ps5::SetTrailFile(fd);"), "the trail file");
  Expect(has("rd::mode.store(int(mode));") && has("rd::ModeName(rd::CurrentMode())"), "the mode is set and logged");
  // exit()/quick_exit(): through the handlers fix 47 registers at a game's start, none of its own
  // (no new at_quick_exit call in the launcher: the firmware 5.50 lead).
  const std::string start = Between(main_cpp, "void Start(const std::filesystem::path& log_root", "bool HasHangReport(");
  Expect(!start.empty() && !Contains(start, "std::atexit(") && !Contains(start, "std::at_quick_exit("),
         "Start registers no exit handler");
  Expect(!has("void AtExit()") && !has("void AtQuickExit()"), "and fix 203 has no handler of its own");
  Expect(Contains(Between(main_cpp, "void HangWatchAtExit() {", "void HangWatchAtQuickExit()"),
                  "rest203::ExitStep(\"exit() runs its atexit handlers\");"),
         "exit() leaves an exit step in fix 47's handler");
  Expect(Contains(Between(main_cpp, "void HangWatchAtQuickExit() {", "int LoadExecLogged("),
                  "rest203::ExitStep(\"quick_exit() runs its handlers\");"),
         "and quick_exit()");
  // The heartbeat's state outlives static destruction, and Holding sets and clears under its lock.
  Expect(has("static auto* const mutex = new std::mutex;") && !has("std::mutex mutex;  // everything below"),
         "the heartbeat's mutex is never destroyed");
  const std::string holding = Between(main_cpp, "struct Holding {", "// Under Mutex():");
  size_t locks = 0;
  for (size_t at = holding.find("std::lock_guard<std::mutex> lock(Mutex());"); at != std::string::npos;
       at = holding.find("std::lock_guard<std::mutex> lock(Mutex());", at + 1))
    ++locks;
  Expect(locks == 2, "Holding sets and clears the pointers under the heartbeat's lock");
  // A rest's lines are written after the unlock.
  const std::string polled = Between(main_cpp, "bool Polled(uint64_t now_ms", "struct ProbeState {");
  Expect(Contains(polled, "lines = Resumed(gap, \"focus poll\", last_held);") &&
             polled.rfind("Lines(lines);") != std::string::npos &&
             polled.rfind("Lines(lines);") > polled.find("detector.Poll(now_ms);"),
         "the poll writes the rest's lines after the unlock");
  const std::string resumed = Between(main_cpp, "std::vector<std::string> Resumed(", "rd::FocusTrail focus_trail;");
  Expect(Contains(resumed, "rd::rested.store(true);") && Contains(resumed, "if (!rd::ProbeOn())"),
         "a rest marks the process, and the GPU probe is for probe mode only");
  Expect(!Contains(resumed, "  Line(") && !Contains(resumed, "Lines("), "Resumed writes nothing under the lock");

  // The focus poll: fix 190's pace kept, the trail and the poll's gap, the events.
  const std::string poll = Between(main_cpp, "void PollFocus(", "static ReceiveCall FindReceiveCall()");
  Expect(Contains(poll, "rest203::Polled(now_ms, reading)"), "PollFocus feeds the rest rule and the focus trail");
  Expect(Contains(poll, "rest_diag::EventCount(result, record.data(), record.size())"), "with eventNum");
  Expect(Contains(poll, "DrainEvents(reading.events, resumed)"), "and drains the events");
  Expect(Contains(poll, "if (!focus_gate_.PollDue(now_ms) || status_call_ == nullptr) return;"),
         "fix 190's pace is kept");
  Expect(Contains(poll, "status_call_ != nullptr &&"), "the diagnostic's own poll never calls a null address");
  Expect(has("sceKernelDlsym(service_module_, \"sceSystemServiceReceiveEvent\", &address)"),
         "the event call is looked up in the module fix 190 loaded");
  Expect(!has("int sceSystemServiceReceiveEvent(") && !has("__attribute__((weak)) int sceSystemServiceReceiveEvent"),
         "and never imported");
  Expect(has("if (receive_call_ == nullptr || (!resumed && events <= 0)) return;"),
         "events are read only when some wait (or right after a rest), and never through a null call");

  // The probe: a helper thread, a 500 ms fence wait, nothing in the game waits.
  const std::string probe = Between(main_cpp, "void RunProbe(", "void Heartbeat()");
  Expect(Contains(probe, "std::thread([d, state]") && Contains(probe, ".detach();"), "the probe runs on a thread of its own");
  Expect(Contains(probe, "f.vkQueueSubmit(queue.queue(), 0, nullptr, fence)"), "an empty submission with a fence");
  Expect(Contains(probe, "f.vkWaitForFences(d->device(), 1, &fence, VK_TRUE, rd::kProbeFenceMs * 1000000ull)"),
         "a fence wait capped at 500 ms");
  Expect(Contains(probe, "NowMs() < until"), "the heartbeat waits for the answer a bounded time");
  Expect(Contains(probe, "rd::CounterLine(before,"), "the GPU counter before the rest against now");
  const std::string beat = Between(main_cpp, "void Heartbeat()", "void Start(const std::filesystem::path& log_root");
  Expect(Contains(beat, "if (probe) RunProbe(before);"), "the probe is run by the heartbeat, not by the game's threads");
  Expect(Contains(beat, "probe_gate.Arm(now, held.swaps);") &&
             Contains(beat, "probe_gate.Check(now, focus_known, app_on_top, held.swaps)"),
         "the probe waits for the app on top and a new swap");
  Expect(Contains(beat, "counter_watch.Arm(now, held.gpu_end_tick, held.gpu_went_back);") &&
             Contains(beat, "counter_watch.Check(now, held.gpu_end_tick, held.gpu_went_back)") &&
             Contains(beat, "rd::CounterTimeoutLine("),
         "the counter is logged right after the rest and once more when it changes");
  Expect(Contains(beat, "\"right after it\"") && Contains(beat, "\"at its first change after it\""),
         "both counter lines name their moment");
  const size_t rebase = beat.find("detector.Rebase(NowMs());");
  Expect(rebase != std::string::npos && rebase > beat.find("if (probe) RunProbe(before);"),
         "the beat's own work is rebased after the probe");
  // Trail mode after a rest: no thread probes and no shader dumps.
  const std::string run = Between(main_cpp, "  bool quiet_said_ = false;", "  void GpuState() {");
  Expect(Contains(run, "const bool quiet = xbox360ps5::rest_diag::QuietProbes();") && Contains(run, "if (quiet) break;") &&
             Contains(run, "if (!quiet)") && Contains(run, "trail mode after a rest"),
         "the hang watch makes no thread probes or dumps when quiet, and says so once");
  const std::string stall = Between(main_cpp, "void ReportStall(xe::Emulator& emulator, int pass) {", "namespace rest203 {");
  const size_t quiet_at = stall.find("if (xbox360ps5::rest_diag::QuietProbes())");
  Expect(quiet_at != std::string::npos && quiet_at < stall.find("xbox360ps5::ProbeThread(thread->thread()"),
         "the stall report makes no thread probes when quiet");

  // The exit trail.
  const std::string load_exec = Between(main_cpp, "int LoadExecLogged(", "#define sceSystemServiceLoadExec");
  const size_t step = load_exec.find("rest203::ExitStep(text);");
  const size_t call = load_exec.find("(sceSystemServiceLoadExec)(path, argv)");
  Expect(step != std::string::npos && call != std::string::npos && step < call,
         "every LoadExec is in the exit trail before it is made");
  for (const char* line : {"rest203::ExitStep(\"guide: Exit emulator\");",
                           "rest203::ExitStep(\"guide: Close the game and return to the menu\");",
                           "rest203::ExitStep(\"guide: Go to the library (the game stays open)\");",
                           "\"guide: Restart this game with logs\" : \"guide: Restart game\"",
                           "rest203::ExitStep(\"launcher: a restart (settings, library or menu)\");",
                           "rest203::ExitStep(\"the hang watch stopped\");",
                           "rest203::ExitStep(\"waiting for the guide's network change (25 s at most)\");",
                           "rest203::ExitStep(\"Exit emulator: cache checkpoint starts\");",
                           "rest203::ExitStep(\"Exit emulator: the writes are flushed\");",
                           "rest203::ExitStep(\"back to the menu: cache checkpoint starts\");",
                           "rest203::ExitStep(\"restart: the log's writer gets 3 s, then LoadExec(/app0/eboot.bin)\");",
                           "rest203::ExitStep(\"main ends (ENGINE EXIT)\");",
                           "rest203::ExitStep(\"main returned: LoadExec(exit)\");",
                           "rest203::ExitStep(\"the window's close was requested: the game loop ends\");"})
    Expect(has(line), line);
  Expect(has("if (rd::On()) xbox360ps5::Trail(rd::ExitLine(step).c_str());"), "exit steps only while it is on");

  // Retention and dump names.
  const std::string keep = Between(main_cpp, "void KeepNewestHangWatchFiles(", "class HangWatchThread {");
  Expect(Contains(keep, "rd::HangWatchToRemove(listed, keep, rd::kKeepHangReports)"), "the retention keeps HANG files");
  Expect(Contains(keep, "rest203::HasHangReport(folder / listed[n].name)"), "found by reading the older files");
  Expect(Contains(keep, "for (size_t n = keep; n < files.size(); ++n) ::unlink(files[n].second.c_str());"),
         "off: the old rule");
  Expect(has("rest203::KeepNewestDumps(folder_);"), "the unique dumps are capped");
  Expect(has("DumpShader(static_cast<const xe::gpu::Shader*>(object), watcher.reports())"), "dumps know their episode");
  Expect(has("xbox360ps5::rest_diag::DumpName(shader->ucode_data_hash(), kind, episode, utc)"), "and are named by it");

  // The fsync'd writer and the signal line.
  Expect(Contains(report_hpp, "void Trail(const char* text);") && Contains(report_hpp, "void SetTrailFile(int fd);"),
         "crash_report.hpp declares the trail");
  const std::string trail = Between(report_cpp, "void Trail(const char* text) {", "// Fix 153:");
  Expect(Contains(trail, "fsync(report);") && Contains(trail, "fsync(trail);") && Contains(trail, "Mirror(buffer, size);"),
         "Trail writes and syncs the report, the mirror and the trail file");
  const std::string ending = Between(report_cpp, "void HandleEnding(", "}  // namespace");
  Expect(Contains(ending, "Exit (fix 203): signal ") && Contains(ending, "fsync(trail);"),
         "an ending signal (SIGTERM, SIGHUP) leaves a synced exit line");
  Expect(Contains(ending, "trail >= 0 && number != SIGPIPE"), "only while the trail is on, and not for SIGPIPE");
}

}  // namespace

int main() {
  CheckSwitch();
  CheckResumeRule();
  CheckCounterWatch();
  CheckProbeGate();
  CheckEventCount();
  CheckFocusTrail();
  CheckRetention();
  CheckDumpNames();
  CheckLines();
  CheckGpuCounter();
  CheckTreeWiring();
  if (failures) {
    std::printf("check-rest-resume-diag: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("check-rest-resume-diag: all passed");
  return 0;
}
