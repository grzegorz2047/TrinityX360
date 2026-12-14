// SPDX-License-Identifier: MIT
// Fix 297: the measured memexport profile (xbox360ps5/memexport_auto.hpp), a first heuristic. A
// title whose learned memexport readbacks and the waits for them stay at the Halo pattern for three
// 10 s windows in a row gets memexport batching with kick-idle (fixes 235, 243) and async submit
// mode 1 (fix 134) live, where no switch file and no title preset decides and the player's "Video
// data batching" is not Off. Checked here:
//  (a) the detector with the measured rates of real games (research/halo4/heuristic-data.md):
//      Halo 4 and Halo: Reach (their lowest heavy windows too) turn it on after exactly three
//      windows; Fable II, Battlefield 3, Kinect Adventures, Black Ops 2, GTA IV and Minecraft never
//      do in ten minutes, nor Halo's menus or Halo batched; the thresholds' edges; a light window
//      breaks the streak; the verdict holds once on; a title change starts over; no title, no
//      measuring; uneven sampling; counters that go back;
//  (b) memexport_batch::Choose's order: the file alone, then the title's preset, then the measured
//      profile (on with kick-idle, named), then off; the old five-argument calls unchanged;
//  (c) async_submit::MeasuredMode: only when ModeFor gave off (no cvar, no preset), and the file's
//      "mode" line still wins;
//  (d) the player's choice: Automatic by default, Off stored and read, unknown values Automatic;
//  (e) the log lines: the verdict with its windows and the thresholds, applied or not;
//  (f) the tree: MemexportBatchRefresh feeds the detector with the learned readbacks and the
//      memexport wait time, both Choose calls pass the verdict, the async refresh takes
//      MeasuredMode after ModeFor and a file clears it, the processor's test includes the player's
//      Off; the launcher's option row (key, label, Automatic/Off, per game, live), its Load guard,
//      Apply storing the choice, and its group, place and brief in option_groups.hpp;
//  (g) with the language folder as argument: every language translates the label, the help and the
//      brief; the Polish label is "Grupowanie danych wideo".
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without the
// measured profile, but fails when SOURCES.json lists fix 297.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_auto.hpp")
#include "xbox360ps5/memexport_auto.hpp"
#endif
#if defined(XBOX360PS5_FIX297_MEMEXPORT_AUTO)
#include "xbox360ps5/memexport_batch.hpp"
#include "xenia/gpu/vulkan/async_submit.h"
#define HAVE_FIX297 1
#else
#define HAVE_FIX297 0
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
  std::string out;
  for (char c : s.str())
    if (c != '\r') out += c;
  return out;
}
bool Has(const std::string& text, const std::string& what) {
  return text.find(what) != std::string::npos;
}

#if HAVE_FIX297
namespace ma = xbox360ps5::memexport_auto;
namespace mb = xbox360ps5::memexport_batch;
namespace as = xe::gpu::async_submit;

const char* const kLabel = "Video data batching";
const char* const kBrief = "Groups reads of data made by video when a game waits on them a lot.";

// A game's steady rates, fed once a second (the refresh's pace) for `seconds`. Returns the second
// at which the detector turned on, or -1.
struct Game {
  const char* name;
  double readbacks_per_s;
  double wait_ms_per_s;
};
double Run(ma::Detector& d, uint32_t title, const Game& g, double seconds, ma::Counters& c,
           double& t, double step = 1.0) {
  for (double end = t + seconds; t < end;) {
    t += step;
    c.readbacks += uint64_t(g.readbacks_per_s * step + 0.5);
    c.wait_ns += uint64_t(g.wait_ms_per_s * 1e6 * step + 0.5);
    if (d.Feed(title, c, t) == ma::Detector::kOn) return t;
  }
  return -1;
}

// (a)
void CheckDetector() {
  const Game halo4{"Halo 4", 2450, 380}, halo4_low{"Halo 4 (lowest)", 2417, 336},
      reach_low{"Halo: Reach (lowest)", 2179, 287}, reach_high{"Halo: Reach (highest)", 2499, 540};
  for (const Game& g : {halo4, halo4_low, reach_low, reach_high}) {
    ma::Detector d;
    ma::Counters c;
    double t = 0;
    Expect(d.Feed(0x4D530919, c, t) == ma::Detector::kStarted, std::string(g.name) + ": started");
    const double on = Run(d, 0x4D530919, g, 600, c, t);
    Expect(on >= 30 && on <= 31, std::string(g.name) + ": on after three 10 s windows (at " +
                                     std::to_string(on) + " s)");
    Expect(d.on() && d.OnFor(0x4D530919) && !d.OnFor(0x4D53091A) && !d.OnFor(0),
           std::string(g.name) + ": on for its title only");
    Expect(Run(d, 0x4D530919, g, 60, c, t) < 0 && d.on(),
           std::string(g.name) + ": once on, no second verdict (one line)");
  }
  // Two heavy windows are not enough.
  {
    ma::Detector d;
    ma::Counters c;
    double t = 0;
    d.Feed(0x12345678, c, t);
    Expect(Run(d, 0x12345678, halo4, 29, c, t) < 0 && !d.on() && d.streak() == 2,
           "two heavy windows: not on yet");
  }
  const Game others[] = {{"Fable II", 1004, 359},          {"Battlefield 3", 315, 310},
                         {"Kinect Adventures", 118, 189},  {"Black Ops 2", 115, 46},
                         {"GTA IV", 0, 0},                 {"Minecraft", 0, 0},
                         {"Halo 4 menus", 921, 203},       {"Halo batched", 60, 30},
                         {"Halo 4 1x files on", 27, 35}};
  for (const Game& g : others) {
    ma::Detector d;
    ma::Counters c;
    double t = 0;
    d.Feed(0x41560817, c, t);
    Expect(Run(d, 0x41560817, g, 600, c, t) < 0 && !d.on(),
           std::string(g.name) + ": never on in ten minutes");
  }
  // The thresholds' edges: both at least, either below is light.
  Expect(ma::Heavy({10, 1500, 200}), "edge: 1500/s and 200 ms/s are heavy");
  Expect(!ma::Heavy({10, 1499.9, 400}), "edge: 1499.9/s is light");
  Expect(!ma::Heavy({10, 3000, 199.9}), "edge: 199.9 ms/s is light");
  Expect(ma::kMinReadbacksPerSecond > 1004 * 1.3, "margin over Fable II's 1004/s");
  Expect(ma::kMinReadbacksPerSecond < 2179 * 0.8, "margin under Halo: Reach's lowest 2179/s");
  Expect(ma::kMinWaitMsPerSecond < 287 * 0.8, "margin under Halo: Reach's lowest 287 ms/s");
  // A light window breaks the streak.
  {
    ma::Detector d;
    ma::Counters c;
    double t = 0;
    d.Feed(1, c, t);
    Expect(Run(d, 1, halo4, 20, c, t) < 0 && d.streak() == 2, "streak: two heavy");
    Expect(Run(d, 1, {"light", 900, 300}, 10, c, t) < 0 && d.streak() == 0, "streak: broken");
    Expect(Run(d, 1, halo4, 20, c, t) < 0 && !d.on(), "streak: two again, not on");
    const double on = Run(d, 1, halo4, 10, c, t);
    Expect(on > 0 && d.on(), "streak: the third in a row turns it on");
    // Sticky: light windows (batching took the readbacks away) keep it on.
    Expect(Run(d, 1, {"batched", 27, 35}, 300, c, t) < 0 && d.on(), "sticky: stays on");
    // A title change starts over.
    Expect(d.Feed(2, c, t) == ma::Detector::kStarted && !d.on() && !d.OnFor(1) && !d.OnFor(2),
           "title change: off, measuring the new title");
    Expect(Run(d, 2, halo4, 30, c, t) > 0 && d.OnFor(2), "title change: the new title measured");
    Expect(d.Feed(0, c, t) == ma::Detector::kNone && !d.on() && d.title() == 0,
           "no title: off, nothing measured");
    Expect(Run(d, 0, halo4, 100, c, t) < 0 && !d.on(), "no title: never on");
  }
  // Uneven sampling: windows close at 10 s or more, rates over the real span.
  {
    ma::Detector d;
    ma::Counters c;
    double t = 0;
    d.Feed(3, c, t);
    Expect(Run(d, 3, halo4, 7.5, c, t, 2.5) < 0 && d.windows() == 0, "uneven: under 10 s no window");
    Expect(Run(d, 3, halo4, 2.5, c, t, 2.5) < 0 && d.windows() == 1 && d.last().seconds == 10,
           "uneven: one window at 10 s");
    Expect(Run(d, 3, halo4, 7.5, c, t, 3.75) < 0 && d.windows() == 1, "uneven: 7.5 s more, none");
    Expect(Run(d, 3, halo4, 3.75, c, t, 3.75) < 0 && d.windows() == 2 && d.last().seconds == 11.25,
           "uneven: a window of 11.25 s");
    Expect(d.last().readbacks_per_s > 2440 && d.last().readbacks_per_s < 2460,
           "uneven: the rate over the window's real span");
    // A long gap (no submissions: loading) is one window with its average.
    c.readbacks += 2450 * 10;
    c.wait_ns += uint64_t(380e6 * 10);
    t += 60;
    d.Feed(3, c, t);
    Expect(d.last().seconds == 60 && d.streak() == 0, "uneven: a 60 s gap averages to light");
  }
  // Counters that go back count as no change.
  {
    const ma::Window w = ma::Rates({1000, 5000000000ull}, {10, 10}, 10);
    Expect(w.readbacks_per_s == 0 && w.wait_ms_per_s == 0, "counters back: no change");
    Expect(ma::Rates({0, 0}, {100, 0}, 0).readbacks_per_s == 0, "zero span: no rate");
  }
}

// (b)
void CheckBatchChoose() {
  constexpr uint32_t kReach = 0x4D53085B, kGta = 0x545407F2, kFable = 0x4D5307F6;
  std::string from;
  mb::Settings s = mb::Choose(nullptr, 0, "f.txt", kFable, from, true);
  Expect(s == mb::MeasuredSettings() && s.on && s.kick_idle && from == mb::kMeasuredName &&
             from == "the measured profile (fix 297)",
         "batch: measured, no file, no preset: on with kick-idle, named");
  s = mb::Choose(nullptr, 0, "f.txt", kFable, from, false);
  Expect(s == mb::Settings() && from == "the default (no file)", "batch: not measured: off");
  s = mb::Choose(nullptr, 0, "f.txt", kFable, from);
  Expect(s == mb::Settings() && from == "the default (no file)",
         "batch: the five-argument call is not measured");
  s = mb::Choose(nullptr, 0, "f.txt", kReach, from, true);
  Expect(s == mb::PresetFor(kReach) && from == "the preset for Halo: Reach (4D53085B)",
         "batch: the title's preset before the measured profile");
  for (const char* text : {"", "off", "on kick 4", "0"}) {
    s = mb::Choose(text, std::strlen(text), "f.txt", kGta, from, true);
    Expect(s == mb::Parse(text, std::strlen(text)) && from == "f.txt",
           std::string("batch: the file alone, measured or not: \"") + text + "\"");
  }
  s = mb::Choose("", 0, "f.txt", kGta, from, true);
  Expect(!s.on, "batch: an empty file keeps a measured game off");
}

// (c)
void CheckAsyncMode() {
  bool from_measured = true, from_preset = false;
  // Fable II: cvar 0, no preset -> off; measured -> mode 1.
  uint32_t mode = as::ModeFor(0, 0x4D5307F6, &from_preset);
  Expect(mode == as::kOff && !from_preset, "async: Fable II has no preset");
  Expect(as::MeasuredMode(mode, true, &from_measured) == as::kWorker && from_measured,
         "async: measured gives mode 1");
  Expect(as::MeasuredMode(mode, false, &from_measured) == as::kOff && !from_measured,
         "async: not measured stays off");
  // GTA IV's preset mode 1 stays its preset's.
  mode = as::ModeFor(0, 0x545407F2, &from_preset);
  Expect(as::MeasuredMode(mode, true, &from_measured) == as::kWorker && !from_measured &&
             from_preset,
         "async: a preset's mode is not the measured one");
  // The cvar's mode 2 wins.
  mode = as::ModeFor(2, 0x4D5307F6, &from_preset);
  Expect(as::MeasuredMode(mode, true, &from_measured) == 2 && !from_measured,
         "async: the cvar's mode wins");
  // The file's "mode 0" after it wins.
  as::Settings s;
  s.mode = as::MeasuredMode(as::kOff, true, &from_measured);
  Expect(as::Parse("mode 0\n", s) == 0 && s.mode == as::kOff, "async: the file's mode 0 wins");
}

// (d)
void CheckPlayer() {
  Expect(ma::LoadPlayer() == ma::kPlayerAutomatic, "player: Automatic by default");
  ma::StorePlayer(ma::kPlayerOff);
  Expect(ma::LoadPlayer() == ma::kPlayerOff, "player: Off stored");
  ma::StorePlayer(7);
  Expect(ma::LoadPlayer() == ma::kPlayerAutomatic, "player: an unknown value is Automatic");
  ma::StorePlayer(-1);
  Expect(ma::LoadPlayer() == ma::kPlayerAutomatic, "player: -1 is Automatic");
  ma::StorePlayer(ma::kPlayerAutomatic);
}

// (e)
void CheckLines() {
  ma::Detector d;
  ma::Counters c;
  double t = 0;
  d.Feed(0x4D5307F6, c, t);
  Expect(Has(d.StartLine(), "measuring title 4D5307F6") && Has(d.StartLine(), "1500") &&
             Has(d.StartLine(), "200 ms/s"),
         "lines: the start line names the title and thresholds: " + d.StartLine());
  Run(d, 0x4D5307F6, {"x", 2400, 350}, 30, c, t);
  const std::string on = d.VerdictLine(true), off = d.VerdictLine(false);
  Expect(Has(on, "Memexport auto profile (fix 297): title 4D5307F6") && Has(on, "2400, 2400, 2400") &&
             Has(on, "350, 350, 350 ms/s") && Has(on, "thresholds 1500/s and 200 ms/s") &&
             Has(on, "memexport batching with kick-idle and async submit mode 1"),
         "lines: the verdict: " + on);
  Expect(Has(off, "not applied") && Has(off, "\"Video data batching\" is Off"),
         "lines: the verdict when Off: " + off);
}

std::string Section(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return std::string();
  const size_t b = text.find(to, a + from.size());
  return text.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

// Collapses every run of spaces and newlines to one space, so a test does not depend on where
// the formatter breaks a line.
std::string Squash(const std::string& text) {
  std::string out;
  bool space = false;
  for (char c : text) {
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      space = true;
      continue;
    }
    if (space && !out.empty()) out += ' ';
    space = false;
    out += c;
  }
  return out;
}

// (f)
void CheckTree() {
  const std::string cc =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string h =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  const std::string refresh =
      Section(cc, "void VulkanCommandProcessor::MemexportBatchRefresh() {", "\n}\n");
  Expect(Has(refresh, "memexport_loss::counters.read_learned.load(") &&
             Has(refresh, "fc::totals.wait_ns[fc::kMemexport].load("),
         "tree: the refresh measures learned readbacks and memexport waits");
  Expect(Has(refresh, "mx_auto_.Feed(\n        mb_title, counters,"),
         "tree: the detector is fed with the running title");
  Expect(Has(refresh, "next = mb::Choose(text, got, path, mb_title, from, mb_measured);") &&
             Has(refresh, "next = mb::Choose(nullptr, 0, path, mb_title, from, mb_measured);"),
         "tree: both Choose calls pass the verdict");
  const size_t verdict = refresh.find("const bool mb_measured = MemexportAutoApplies(mb_title);");
  Expect(verdict != std::string::npos && verdict < refresh.find("mb::Choose("),
         "tree: the verdict the Choose calls get is MemexportAutoApplies (the player's Off counts)");
  Expect(refresh.find("mx_auto_.Feed(") < refresh.find("mb::Choose("),
         "tree: measured before choosing");
  Expect(Has(refresh, "mx_auto_.VerdictLine(ma::LoadPlayer() != ma::kPlayerOff)") &&
             Has(refresh, "mx_auto_.StartLine()") && Has(refresh, "if (!mb::PresetName(mb_title))"),
         "tree: the start and verdict lines, not for a title with a preset");
  const std::string async =
      Section(cc, "void VulkanCommandProcessor::RefreshAsyncSubmitSettings() {", "\n}\n");
  const size_t mode_for = async.find("async_submit::ModeFor(cvars::gpu_async_submit"),
               measured = async.find("async_submit::MeasuredMode(next.mode, MemexportAutoApplies(title_id)"),
               assigned = Squash(async).find(
                   "next.mode = async_submit::MeasuredMode(next.mode, MemexportAutoApplies(title_id), &from_measured);"),
               parse = async.find("async_submit::Parse(text, next)");
  Expect(mode_for != std::string::npos && measured != std::string::npos &&
             parse != std::string::npos && mode_for < measured && measured < parse,
         "tree: the async mode: ModeFor, then MeasuredMode, then the file");
  Expect(assigned != std::string::npos, "tree: the measured async mode is assigned to next.mode");
  Expect(Has(async, "from_measured = false;  // fix 297") &&
             Has(async, "xbox360ps5::memexport_batch::kMeasuredName"),
         "tree: a file clears the measured source; the line names it");
  Expect(Has(h, "#include \"xbox360ps5/memexport_auto.hpp\"") &&
             Has(h, "xbox360ps5::memexport_auto::Detector mx_auto_;") &&
             Has(Squash(h), "return mx_auto_.OnFor(title_id) && xbox360ps5::memexport_auto::LoadPlayer() != "
                            "xbox360ps5::memexport_auto::kPlayerOff; }"),
         "tree: the processor's detector and its test with the player's choice");
  const std::string launcher = ReadText("src/launcher.cpp");
  Expect(Has(launcher, "{\"export_batching\", &S::export_batching, 1, W::live, 0, true, \"Video data batching\","),
         "tree: the option row (Emulation (advanced), live, Automatic recommended, per game)");
  Expect(Has(Section(launcher, "{\"export_batching\"", "}},"), "{\"Automatic\", \"Off\""),
         "tree: the choices Automatic and Off");
  Expect(Has(launcher, "else if (key == \"export_batching\" && (value < 0 || value > 1)) {}"),
         "tree: Load keeps an unknown value Automatic");
  Expect(Has(launcher, "xbox360ps5::memexport_auto::StorePlayer(export_batching);"),
         "tree: Apply stores the choice for the GPU thread");
  Expect(Has(ReadText("include/xbox360ps5/launcher.hpp"), "int export_batching = 0;"),
         "tree: the setting, Automatic by default");
  const std::string groups = ReadText("include/xbox360ps5/option_groups.hpp");
  Expect(Has(groups, "{\"export_batching\", Group::emulation, nullptr, nullptr},") &&
             Has(groups, "{kShadersThreads, \"export_batching\"}") &&
             Has(groups, std::string("{\"export_batching\", \"") + kBrief + "\"}"),
         "tree: the option's group, place and brief");
}

// (g)
std::string Escaped(const char* text) {
  std::string out;
  for (const char* c = text; *c; ++c) out += *c == ' ' ? std::string("\\s") : std::string(1, *c);
  return out;
}
std::string Value(const std::string& file, const char* key) {
  const std::string k = "\n" + Escaped(key) + " = ";
  const size_t at = file.find(k);
  if (at == std::string::npos) return std::string();
  const size_t start = at + k.size();
  return file.substr(start, file.find('\n', start) - start);
}
void CheckLanguages(const std::string& folder, const std::string& about) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  for (const char* lang : kLangs) {
    const std::string file = "\n" + ReadText(folder + "/" + lang + ".txt");
    for (const char* key : {kLabel, about.c_str(), kBrief})
      Expect(!Value(file, key).empty(), std::string("(g) language ") + lang + " translates \"" +
                                            std::string(key).substr(0, 40) + "\"");
  }
  const std::string pl = "\n" + ReadText(folder + "/pl.txt");
  Expect(Value(pl, kLabel) == Escaped("Grupowanie danych wideo"),
         "(g) Polish label: Grupowanie danych wideo");
  Expect(Value(pl, "Automatic") == "Automatycznie" && Value(pl, "Off") == "Wyłączone",
         "(g) Polish: Automatycznie, Wyłączone");
}
#endif

}  // namespace

int main(int argc, char** argv) {
#if HAVE_FIX297
  CheckDetector();
  CheckBatchChoose();
  CheckAsyncMode();
  CheckPlayer();
  CheckLines();
  CheckTree();
  if (argc > 1) {
    // The help text as the launcher writes it (one literal in the option row).
    const std::string row = ReadText("src/launcher.cpp");
    const size_t label = row.find("\"Video data batching\",\n       \"");
    std::string about;
    if (label != std::string::npos) {
      const size_t start = row.find('"', label + std::strlen("\"Video data batching\",")) + 1;
      about = row.substr(start, row.find('"', start) - start);
    }
    Expect(about.size() > 100, "(g) the help text is read from the option row");
    CheckLanguages(argv[1], about);
  }
  if (failures) {
    std::printf("check-memexport-auto: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: the measured memexport profile (fix 297)%s\n",
              argc > 1 ? ", with the languages" : "");
  return 0;
#else
  (void)argc;
  (void)argv;
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("297-halo4-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 297 but its measured profile is missing\n");
    return 1;
  }
  std::printf("check-memexport-auto: fix 297 left out, nothing to check\n");
  return 0;
#endif
}
