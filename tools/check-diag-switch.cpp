// SPDX-License-Identifier: MIT
// Fix 273 (xbox360ps5/diag_switch.hpp): runtime diagnostics, diag.txt and diag-<TITLEID>.txt.
//  (a) the grammar: comments, CR LF, any case, sections ([4d53085b], [*], a bad header ignores its
//      lines), unknown names, lines over 512 characters, files over 16 KiB, alias text as written;
//  (b) the resolver: precedence over the levels per name, several lines joined in order, numbers
//      clamped and malformed numbers kept at the default, "all off" per level (A/B spared),
//      "for" counted from the file's mtime;
//  (c) the engine on a temporary data root: Load/Poll/SetTitle, the change lines ("Diag:",
//      "Diag A/B:"), leftovers that must not fire (snap, mark, log effective) and new values that
//      fire once, a file created during play, an Intrusive probe left in a file (expired, not
//      armed), the effective-table line with the leftover switch files, the title's own file;
//  (d) the log budget: lines per window, per minute, 2,000 per process, the drop report, the
//      1,000-character cut, the "gen N" suffix; Due() ends a window early at a change; Stop();
//  (e) the registry: unique names, defaults off, no A/B kind among the probes.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 273, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <sys/stat.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/diag_switch.hpp")
#include "xbox360ps5/diag_switch.hpp"
#define HAVE_FIX273 1
#else
#define HAVE_FIX273 0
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

#if HAVE_FIX273
namespace diag = xbox360ps5::diag;
namespace fs = std::filesystem;

std::vector<std::string> logged;
void Sink(const char* line) { logged.push_back(line); }
size_t Count(const std::string& part) {
  size_t n = 0;
  for (const std::string& l : logged) n += l.find(part) != std::string::npos;
  return n;
}
std::string Find(const std::string& part) {
  for (const std::string& l : logged)
    if (l.find(part) != std::string::npos) return l;
  return std::string();
}

fs::path root;
int64_t clock_wall = 0;
uint64_t clock_mono = 1000000000ull;
diag::Clock Tick(double seconds = 1.0) {
  clock_mono += uint64_t(seconds * 1e9);
  clock_wall += int64_t(seconds);
  diag::Clock c;
  c.mono_ns = clock_mono;
  c.wall_s = clock_wall;
  return c;
}
// Writes a file and moves its mtime `age` seconds before the fake wall clock (a distinct mtime
// per write, as two real edits are), so the engine sees a change.
int64_t write_serial = 0;
void Write(const std::string& name, const std::string& text, int64_t age = 0) {
  {
    std::ofstream out(root / name, std::ios::binary | std::ios::trunc);
    out << text;
  }
  ++write_serial;
  struct stat info;
  ::stat((root / name).string().c_str(), &info);
  const int64_t want = clock_wall - age - (write_serial % 2);  // never the same as the last write
  const auto now = fs::last_write_time(root / name);
  fs::last_write_time(root / name, now + std::chrono::seconds(want - int64_t(info.st_mtime)));
}
void Remove(const std::string& name) {
  std::error_code e;
  fs::remove(root / name, e);
}
void Fresh() {
  diag::testing::Reset();
  logged.clear();
  diag::SetSink(&Sink);
  std::error_code e;
  fs::remove_all(root, e);
  fs::create_directories(root);
  struct stat info;
  std::ofstream(root / "probe-time") << "x";
  ::stat((root / "probe-time").string().c_str(), &info);
  clock_wall = int64_t(info.st_mtime) + 10;
}

const diag::Parsed P(const std::string& text) { return diag::Parse(text, "diag.txt"); }

void CheckParse() {
  diag::Parsed p = P("# comment\r\n  TOUCH On  # trailing\r\n\r\nfence-wait Spin  # as written\n");
  Expect(p.entries.size() == 2 && p.notes.empty(), "(a) two entries, no notes");
  Expect(p.entries[0].name == "touch" && p.entries[0].words.size() == 1 && p.entries[0].words[0] == "on",
         "(a) names and words lowercase, comment dropped");
  Expect(p.entries[0].line == 2 && p.entries[1].line == 4, "(a) line numbers count every line");
  Expect(p.entries[1].raw == "Spin  # as written", "(a) alias text as written (case, comment), CR dropped");
  p = P("[4d53085b]  # Halo\ntouch on\n[*]\nmark 1\n[4D5308]\ntouch off\n[545408A7]\ntouch sample 2\n");
  Expect(p.entries.size() == 3, "(a) the bad section's lines are ignored");
  Expect(p.entries[0].section == "4D53085B" && p.entries[1].section.empty() &&
             p.entries[2].section == "545408A7",
         "(a) sections uppercase, [*] back to every title");
  Expect(p.notes.size() == 1 && p.notes[0].find("line 5: bad section") != std::string::npos,
         "(a) a bad section is named with its line");
  p = P("cohr on\ntouch on\n");
  Expect(p.entries.size() == 1 && p.notes.size() == 1 &&
             p.notes[0] == "diag.txt line 1: unknown name 'cohr' (ignored)",
         "(a) unknown name logged and ignored");
  p = P("touch on " + std::string(600, 'x') + "\ntouch off\n");
  Expect(p.entries.size() == 1 && p.entries[0].line == 2 && p.notes.size() == 1 &&
             p.notes[0].find("longer than 512") != std::string::npos,
         "(a) a line over 512 characters is ignored and named");
  p = diag::Parse("touch on\n", "diag.txt", true);
  Expect(p.notes.size() == 1 && p.notes[0].find("16384") != std::string::npos, "(a) a cut file is named");
}

diag::FileView View(const diag::Parsed& p, const char* label, int64_t mtime = 0) {
  diag::FileView v;
  v.parsed = &p;
  v.label = label;
  v.mtime = mtime;
  return v;
}

void CheckResolve() {
  const size_t touch = size_t(diag::Id::kTouch);
  const int fw = diag::AliasIndex("fence-wait");
  const int rk = diag::AliasIndex("readback-keys");
  diag::Parsed g = P("touch on sample 4\nfence-wait off\n[4D53085B]\nfence-wait spin\nfence-wait cap-ms 5\n"
                     "readback-keys default fast\n[*]\nreadback-keys 0E338000 full\n");
  diag::Parsed none;
  diag::Resolved r = diag::Resolve(View(g, "diag.txt", 100), View(none, ""), "", 100);
  Expect(r.probes[touch].on && r.probes[touch].sample == 4 && r.probes[touch].level == 1,
         "(b) a global line in the launcher");
  Expect(r.aliases[fw].line && r.aliases[fw].text == "off" && r.aliases[fw].from == "diag.txt line 2",
         "(b) a global alias line");
  r = diag::Resolve(View(g, "diag.txt", 100), View(none, ""), "4D53085B", 100);
  Expect(r.aliases[fw].text == "spin\ncap-ms 5" && r.aliases[fw].level == 2 &&
             r.aliases[fw].from == "diag.txt [4D53085B] line 4 (+1 more)",
         "(b) the title's section wins and supplies all its lines, joined in order");
  Expect(r.aliases[rk].text == "default fast" && r.aliases[rk].level == 2,
         "(b) precedence is per name, not per line (the global readback-keys line is not added)");
  diag::Parsed own = P("touch off\nfence-wait on\n[545408A7]\nfence-wait off\n");
  r = diag::Resolve(View(g, "diag.txt", 100), View(own, "diag-4D53085B.txt", 100), "4D53085B", 100);
  Expect(!r.probes[touch].on && r.probes[touch].level == 3 &&
             r.probes[touch].from == "diag-4D53085B.txt line 1",
         "(b) diag-<ID>.txt wins over diag.txt");
  Expect(r.aliases[fw].text == "on", "(b) another title's section in the own file is ignored");
  // Numbers.
  diag::Parsed n = P("touch on sample 0 period 9999 lines 0 for 99999999\n");
  r = diag::Resolve(View(n, "diag.txt", 100), View(none, ""), "", 100);
  Expect(r.probes[touch].sample == 1 && r.probes[touch].period_s == 600 && r.probes[touch].lines == 1 &&
             r.probes[touch].for_s == 86400,
         "(b) numbers clamped");
  n = P("touch on sample x lines\n");
  r = diag::Resolve(View(n, "diag.txt", 100), View(none, ""), "", 100);
  Expect(r.probes[touch].on && r.probes[touch].sample == 1 && r.probes[touch].lines == 8 && r.notes.size() == 2,
         "(b) malformed numbers keep the default and are named");
  // all off.
  diag::Parsed ao = P("all off\ntouch on\nfence-wait spin\n");
  r = diag::Resolve(View(ao, "diag.txt", 100), View(none, ""), "", 100);
  Expect(!r.probes[touch].on && r.probes[touch].all_off && r.aliases[fw].text == "spin",
         "(b) all off at its own level; A/B switches untouched");
  diag::Parsed own_on = P("touch on\n");
  r = diag::Resolve(View(ao, "diag.txt", 100), View(own_on, "diag-4D53085B.txt", 100), "4D53085B", 100);
  Expect(r.probes[touch].on && !r.probes[touch].all_off, "(b) a higher level still wins over a global all off");
  diag::Parsed own_ao = P("all off\n");
  diag::Parsed g_on = P("[4D53085B]\ntouch on\n");
  r = diag::Resolve(View(g_on, "diag.txt", 100), View(own_ao, "diag-4D53085B.txt", 100), "4D53085B", 100);
  Expect(!r.probes[touch].on, "(b) all off in diag-<ID>.txt turns off lower levels");
  // for: from the file's mtime; Intrusive default.
  diag::Parsed f = P("touch on\n");
  r = diag::Resolve(View(f, "diag.txt", 1000), View(none, ""), "", 1000 + 599);
  Expect(r.probes[touch].on && r.probes[touch].for_s == 600 && r.probes[touch].deadline == 1600,
         "(b) an Intrusive probe gets its default for, counted from the file's mtime");
  r = diag::Resolve(View(f, "diag.txt", 1000), View(none, ""), "", 1600);
  Expect(!r.probes[touch].on && r.probes[touch].expired, "(b) for ran out: off, expired");
  diag::Parsed f0 = P("touch on for 0\n");
  r = diag::Resolve(View(f0, "diag.txt", 1000), View(none, ""), "", 99999);
  Expect(r.probes[touch].on && !r.probes[touch].expired, "(b) for 0 = no limit");
  // Reserved words.
  diag::Parsed lg = P("log lines-per-min 5\nlog lines-per-min 99999\n");
  r = diag::Resolve(View(lg, "diag.txt", 0), View(none, ""), "", 0);
  Expect(r.lines_per_min == 2000, "(b) lines-per-min clamped to 30-2000, the last line wins");
  diag::Parsed bad = P("all on\nmark\nlog verbose\n");
  r = diag::Resolve(View(bad, "diag.txt", 0), View(none, ""), "", 0);
  Expect(r.notes.size() == 3 && !r.all_off_level, "(b) malformed reserved lines are named and ignored");
}

void CheckEngine() {
  const size_t touch = size_t(diag::Id::kTouch);
  // Leftovers: a file that already says snap/mark/log effective at the start fires nothing.
  Fresh();
  Write("diag.txt", "touch on snap 3 for 0\nmark 7\nlog effective\nfence-wait spin\n");
  Write("fence-wait.txt", "off\n");
  Write("write-bounce.on", "");
  diag::Load(root.string().c_str(), "", Tick(0));
  Expect(diag::Enabled(diag::Id::kTouch), "(c) Load: on from diag.txt");
  Expect(diag::state[touch].snap.load() == 0, "(c) a leftover snap does not fire at the start");
  Expect(Count("Diag mark") == 0, "(c) a leftover mark does not fire at the start");
  Expect(Count("Diag: effective") == 1, "(c) one effective-table line at Load");
  const std::string eff = Find("Diag: effective");
  Expect(eff.find("Diag: effective for the launcher at +0 s") == 0, "(c) effective line names the launcher: " + eff);
  Expect(eff.find("touch on (diag.txt line 1)") != std::string::npos &&
             eff.find("A/B fence-wait 'spin' (diag.txt line 4)") != std::string::npos,
         "(c) effective line: probes and A/B switches with their source: " + eff);
  Expect(eff.find("switch files in the data root: fence-wait.txt, write-bounce.on") != std::string::npos,
         "(c) effective line names the leftover switch files: " + eff);
  Expect(Find("Diag: touch on (diag.txt line 1) at +0.0 s; was off").size() > 0,
         "(c) the change line at Load");
  Expect(Find("Diag A/B: fence-wait from diag.txt line 4 at +0.0 s: 'spin'; was the old file or the default "
              "(fence-wait.txt present, not used)").size() > 0,
         "(c) the A/B change line names the unused old file");
  std::string text;
  const char* from = nullptr;
  uint32_t gen = 0;
  Expect(diag::AliasText("fence-wait", &text, &from, &gen) && text == "spin" &&
             std::string(from) == "diag.txt line 4",
         "(c) AliasText after Load");
  Expect(!diag::AliasText("resolve-slots", &text, &from, &gen), "(c) AliasText: no line for that name");
  // Nothing changed: no new line.
  size_t before = logged.size();
  diag::Poll(Tick());
  Expect(logged.size() == before, "(c) an unchanged file logs nothing");
  // A new snap value fires once; the same value again does nothing.
  Write("diag.txt", "touch on snap 4 for 0\nmark 7\nlog effective\nfence-wait spin\n");
  diag::Poll(Tick());
  Expect(diag::state[touch].snap.load() == 1, "(c) a new snap value fires");
  uint32_t seen = 0;
  Expect(diag::Snapped(diag::Id::kTouch, seen) && !diag::Snapped(diag::Id::kTouch, seen),
         "(c) Snapped: true once per new value");
  Write("diag.txt", "touch on snap 4 for 0 # same\nmark 7\nlog effective\nfence-wait spin\n");
  diag::Poll(Tick());
  Expect(diag::state[touch].snap.load() == 1, "(c) the same snap value does nothing");
  Write("diag.txt", "touch on snap 4 for 0\nmark 8\nlog effective 2\nfence-wait spin\n");
  diag::Poll(Tick());
  Expect(Count("Diag mark 8 (diag.txt line 2) at +") == 1, "(c) a new mark value is logged");
  Expect(Count("Diag: effective") == 2, "(c) a new 'log effective' value logs the table again");
  // Title: sections apply at SetTitle without I/O; diag-<ID>.txt at the next Poll, as baseline.
  Write("diag.txt", "fence-wait spin\n[4d53085b]\nfence-wait off\n");
  diag::Poll(Tick());
  Write("diag-4D53085B.txt", "touch on snap 9 for 0\n");
  diag::SetTitle("4d53085b");
  Expect(diag::AliasText("fence-wait", &text, &from, &gen) && text == "off",
         "(c) SetTitle: the title's section applies at once");
  Expect(!diag::Enabled(diag::Id::kTouch), "(c) SetTitle: diag-<ID>.txt not read in SetTitle");
  const uint32_t snaps = diag::state[touch].snap.load();
  diag::Poll(Tick());
  Expect(diag::Enabled(diag::Id::kTouch), "(c) the next Poll reads diag-<ID>.txt");
  Expect(diag::state[touch].snap.load() == snaps, "(c) diag-<ID>.txt's leftover snap does not fire");
  Expect(Find("Diag: effective for 4D53085B").find("touch on (diag-4D53085B.txt line 1)") != std::string::npos,
         "(c) an effective-table line at each game start");
  // A file made during play is not a leftover: its one-shot words fire.
  Write("diag.txt", "fence-wait spin\n[4d53085b]\nfence-wait off\nmark start\n");
  diag::Poll(Tick());
  Expect(Count("Diag mark start (diag.txt [4D53085B] line 4)") == 1, "(c) a mark added during play fires");
  // Back to the launcher title: the title's lines go away.
  diag::SetTitle("");
  diag::Poll(Tick());
  Expect(!diag::Enabled(diag::Id::kTouch), "(c) another title: diag-<ID>.txt no longer applies");
  Expect(diag::AliasText("fence-wait", &text, &from, &gen) && text == "spin", "(c) back to the global line");
  // Removing every line: AliasText false again.
  Remove("diag.txt");
  diag::Poll(Tick());
  Expect(!diag::AliasText("fence-wait", &text, &from, &gen) && diag::alias_mask.load() == 0,
         "(c) no diag line: AliasText false, mask 0");
  Expect(Count("Diag A/B: fence-wait back to fence-wait.txt or the default") == 1, "(c) the back-to-file line");

  // A file created during play fires its snap (the first look saw no file).
  Fresh();
  diag::Load(root.string().c_str(), "", Tick(0));
  Write("diag.txt", "touch on snap 1\n");
  diag::Poll(Tick());
  Expect(diag::state[touch].snap.load() == 1, "(c) a file created during play fires its snap");

  // An Intrusive line left in a file stays off once `for` has passed since its mtime.
  Fresh();
  Write("diag.txt", "touch on\n", 3600);
  diag::Load(root.string().c_str(), "", Tick(0));
  Expect(!diag::Enabled(diag::Id::kTouch), "(c) a stale Intrusive line is not armed");
  Expect(Find("expired, not armed: for 600 s from the file's time ran out").size() > 0,
         "(c) expired, not armed is logged: " + Find("Diag: touch"));
  Fresh();
  Write("diag.txt", "touch on for 30\n");
  diag::Load(root.string().c_str(), "", Tick(0));
  Expect(diag::Enabled(diag::Id::kTouch) && Find("intrusive, off 30 s after the file's time").size() > 0,
         "(c) Intrusive on: the line says when it goes off");
  for (int i = 0; i < 40; ++i) diag::Poll(Tick());
  Expect(!diag::Enabled(diag::Id::kTouch) && Find("; for 30 s from the file's time ran out").size() > 0,
         "(c) for ran out during play: off, logged");
  // Parse notes are logged once per change, not every second.
  Fresh();
  Write("diag.txt", "cohr on\ntouch on sample x\n");
  diag::Load(root.string().c_str(), "", Tick(0));
  for (int i = 0; i < 5; ++i) diag::Poll(Tick());
  Expect(Count("unknown name 'cohr'") == 1 && Count("'sample' wants a number") == 1,
         "(c) notes logged once, not every poll");
}

void CheckBudget() {
  const size_t touch = size_t(diag::Id::kTouch);
  Fresh();
  Write("diag.txt", "touch on lines 3 period 10 for 0\nlog lines-per-min 30\n");
  diag::Load(root.string().c_str(), "", Tick(0));
  logged.clear();
  uint64_t now = 100ull * 1000000000ull;
  int ok = 0;
  for (int i = 0; i < 5; ++i) ok += diag::Line(diag::Id::kTouch, "Diag touch: x", -1, now);
  Expect(ok == 3 && logged.size() == 3, "(d) 3 lines per window");
  Expect(logged[0] == "Diag touch: x; gen " + std::to_string(diag::generation.load()), "(d) the gen suffix: " + logged[0]);
  now += 10ull * 1000000000ull;
  Expect(diag::Line(diag::Id::kTouch, "Diag touch: y", 5, now) && logged.back() == "Diag touch: y; gen 5",
         "(d) a new window; an explicit gen");
  // per minute: 30 lines a minute over every probe.
  logged.clear();
  uint64_t t = 1000ull * 60ull * 1000000000ull;
  diag::state[touch].lines.store(64);
  ok = 0;
  for (int w = 0; w < 6; ++w)
    for (int i = 0; i < 10; ++i) ok += diag::Line(diag::Id::kTouch, "z", -1, t + uint64_t(w) * 10000000000ull);
  Expect(ok == 30, "(d) the global budget per minute: " + std::to_string(ok));
  // cut at 1000 characters
  logged.clear();
  diag::Line(diag::Id::kTouch, std::string(1500, 'q'), 1, t + 120ull * 1000000000ull);
  Expect(logged.size() == 1 && logged[0].size() <= 1000 && logged[0].find("q [cut]; gen 1") == 975,
         "(d) a line is cut below 1,000 characters, with its gen kept");
  // drop report, once a minute, from Poll
  logged.clear();
  diag::Poll(Tick(61));
  Expect(Find("lines dropped in the last 60 s (touch ").size() > 0, "(d) the drop report");
  // process cap
  Fresh();
  Write("diag.txt", "touch on lines 64 for 0\nlog lines-per-min 2000\n");
  diag::Load(root.string().c_str(), "", Tick(0));
  logged.clear();
  ok = 0;
  for (int i = 0; i < 2100; ++i)
    ok += diag::Line(diag::Id::kTouch, "c", -1, (uint64_t(i / 60) * 60 + 7) * 1000000000ull + uint64_t(i));
  Expect(ok == 2000 && Count("reached 2000 lines in this process") == 1, "(d) 2,000 lines per probe per process");
  // Due: once per period, early at a change.
  diag::Window w;
  double s = 0;
  diag::state[touch].period_s.store(30);
  Expect(!diag::Due(diag::Id::kTouch, w, 1000000000ull, &s), "(d) Due: the first call opens the window");
  Expect(!diag::Due(diag::Id::kTouch, w, 20000000000ull, &s), "(d) Due: not before the period");
  Expect(diag::Due(diag::Id::kTouch, w, 31000000000ull, &s) && s == 30.0, "(d) Due: at the period");
  const uint32_t g0 = diag::generation.load();
  diag::generation.fetch_add(1);
  Expect(diag::Due(diag::Id::kTouch, w, 32000000000ull, &s) && s == 1.0 && w.closed_gen == g0,
         "(d) Due: a change ends the window early, with the old generation");
  // Stop: nothing written after it.
  logged.clear();
  diag::Stop();
  Expect(!diag::Line(diag::Id::kTouch, "late", -1, 99ull * 3600ull * 1000000000ull) && logged.empty(),
         "(d) Stop: no line after it");
}

void CheckRegistry() {
  std::vector<std::string> names = {"all", "log", "mark"};
  for (const diag::Info& i : diag::kProbes) {
    names.push_back(i.name);
    Expect(i.kind != diag::Kind::kAB, std::string("(e) no A/B kind among the probes: ") + i.name);
    Expect(i.period_s >= 5 && i.period_s <= 600 && i.lines >= 1 && i.lines <= 64,
           std::string("(e) window and lines in range: ") + i.name);
    Expect(i.kind != diag::Kind::kIntrusive || i.for_s > 0,
           std::string("(e) an Intrusive probe has a default for: ") + i.name);
  }
  for (const diag::Alias& a : diag::kAliases) names.push_back(a.name);
  for (size_t i = 0; i < names.size(); ++i)
    for (size_t k = i + 1; k < names.size(); ++k) Expect(names[i] != names[k], "(e) unique name " + names[i]);
  diag::testing::Reset();
  for (const diag::State& s : diag::state) Expect(s.on.load() == 0, "(e) every probe is off by default");
  Expect(diag::alias_mask.load() == 0, "(e) no alias line by default");
  std::string text;
  Expect(!diag::AliasText("fence-wait", &text, nullptr, nullptr), "(e) AliasText false without Load");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX273
  root = fs::temp_directory_path() / ("check-diag-switch-" + std::to_string(::time(nullptr)));
  CheckParse();
  CheckResolve();
  CheckEngine();
  CheckBudget();
  CheckRegistry();
  std::error_code e;
  fs::remove_all(root, e);
#else
  if (ReadText("SOURCES.json").find("273-runtime-diag") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273, but xbox360ps5/diag_switch.hpp is missing\n");
    return 1;
  }
  std::printf("check-diag-switch: skipped (fix 273 left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-switch: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-switch: all checks passed\n");
  return 0;
}
