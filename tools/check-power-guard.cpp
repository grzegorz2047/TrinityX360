// SPDX-License-Identifier: MIT
// Fix 242 (tools/source-1.0.2/fixes/242-power-guard.patch, issue #96): the power guard and the wake
// notice, checked on the assembled tree:
//  (a) xbox360ps5/power_guard.hpp with a fake clock: the wake detector (no wake for a stop under
//      5 s: 1 s ticks, a 4.999 s stop, a starved thread; a stop of 5 s or more is one wake, with
//      its gap, and the ticks after it are none; a clock that goes back is none; Rebase after the
//      guard's calls keeps a slow call from reading as a wake); the scheduler (the first tick
//      calls, then every 30 s; nothing with the setting off or no function found; on again or
//      after a wake: at once); the thread's Loop over an hour with two rest modes (one notice per
//      wake, the calls' count); CallAll never calls a null function (none found, only one found,
//      both); the log lines (the start line names the functions found, or says none was; the first
//      call's results; "Rest mode (fix 242): resumed after N s; notice shown");
//  (b) the setting's key round trip: SettingLine and SettingFrom (keep_awake=1/0, absent: on,
//      a value out of range clamped as Settings::Load does, CRLF lines, another key that ends in
//      keep_awake), and the launcher: Settings has keep_awake = 1, Options() has the System (4),
//      live, recommended-on, global-only Off/On row with the English label and hint, its group
//      and its short text, and Settings::Load/Save read and write every option by its key;
//  (c) the wiring in canary_game_main.cpp: the two functions looked up with
//      sceKernelLoadStartModule + sceKernelDlsym (never declared as imports: 1.0.2 imports
//      neither), the thread's Loop, CallAll only on tick.call, Rebase after it (Called), the notice
//      through xbox360ps5::Notify with its Tr text, the resumed line, Start after the logs are up
//      with the loaded setting, the general setting (global) stored from the launcher's and the
//      game's loops (the library over a game changes only global);
//  (d) with the language folder as argument: the label, the hint, the short text and the notice in
//      each of the 16 language files, translated outside English (the label and the notice keep
//      the app's name); Polish "Nie usypiaj konsoli, gdy TrinityX360 jest otwarty".
// A tree without fix 242 (assemble.py --skip-fix 242) has no power_guard.hpp: nothing to check,
// unless its SOURCES.json lists fix 242 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/power_guard.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  // An applied fix is a "patch": entry; fixes_skipped lists the bare path.
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/242-power-guard.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 242 as applied, but the tree has no xbox360ps5/power_guard.hpp\n");
    return 1;
  }
  std::printf("skip check-power-guard (fix 242 left out of this tree)\n");
  return 0;
}
#else
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/power_guard.hpp"

namespace {
namespace fs = std::filesystem;
namespace pg = xbox360ps5::power_guard;
constexpr size_t npos = std::string::npos;

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  std::string text = s.str();
  // Some of the drop's files are CRLF; compare as LF.
  std::string out;
  out.reserve(text.size());
  for (size_t n = 0; n < text.size(); ++n)
    if (!(text[n] == '\r' && n + 1 < text.size() && text[n + 1] == '\n')) out += text[n];
  return out;
}
bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != npos; }
size_t Find(const std::string& text, const std::string& needle, size_t from = 0) {
  return from == npos ? npos : text.find(needle, from);
}

// Fake system functions: how often each was called.
int tick_calls = 0, reset_calls = 0;
int FakeTick() { ++tick_calls; return 0; }
int FakeReset() { ++reset_calls; return int(0x80020002u); }

void CheckWake() {
  pg::WakeDetector wake;
  Expect(wake.Tick(10000) == 0, "(a) the first tick is no wake");
  uint64_t now = 10000;
  int wakes = 0;
  for (int n = 0; n < 100; ++n) wakes += wake.Tick(now += 1000) != 0;
  Expect(wakes == 0, "(a) 1 s ticks: no wake");
  Expect(wake.Tick(now += 4999) == 0, "(a) a stop of 4.999 s is no wake");
  Expect(wake.Tick(now += 3000) == 0 && wake.Tick(now += 4000) == 0, "(a) a starved thread (3 s, 4 s) is no wake");
  Expect(wake.Tick(now += 5000) == 5000, "(a) a stop of 5 s is a wake, with its gap");
  Expect(wake.Tick(now += 1000) == 0 && wake.Tick(now += 1000) == 0, "(a) the ticks after a wake are none");
  Expect(wake.Tick(now += 3600000) == 3600000, "(a) an hour of rest mode is one wake");
  Expect(wake.wakes() == 2, "(a) two wakes counted");
  Expect(wake.Tick(now - 20000) == 0 && wake.Tick(now + 1000) == 0, "(a) a clock that goes back is no wake");
  now += 1000;
  // A call that took 6 s: Rebase after it, and the next tick is no wake.
  wake.Rebase(now + 6000);
  Expect(wake.Tick(now + 7000) == 0, "(a) a slow call is no wake (Rebase after it)");
  Expect(wake.wakes() == 2, "(a) still two wakes");
}

void CheckScheduler() {
  pg::Scheduler s;
  Expect(s.Due(1000, true, true), "(a) the first tick calls");
  Expect(!s.Due(2000, true, true) && !s.Due(30999, true, true), "(a) not again within 30 s");
  Expect(s.Due(31000, true, true), "(a) again after 30 s");
  Expect(!s.Due(32000, false, true) && !s.Due(100000, false, true), "(a) the setting off: no call");
  Expect(s.Due(100001, true, true), "(a) the setting on again: at once");
  Expect(!s.Due(200000, true, false) && !s.Due(400000, true, false), "(a) no function found: no call");
  Expect(s.Due(400001, true, true), "(a) found again (a new scheduler state): at once");
  Expect(!s.Due(401000, true, true), "(a) then not within 30 s");
  s.Woke();
  Expect(s.Due(402000, true, true), "(a) after a wake: at once");
  Expect(s.calls() == 5, "(a) five calls counted");
}

void CheckLoop() {
  // An hour of 1 s ticks with two rest modes (20 min and 3 s short of 5 s, then 2 h).
  pg::Loop loop;
  uint64_t now = 50000;
  loop.Start(now);
  int notices = 0, calls = 0;
  const auto run = [&](int seconds, bool enabled, bool have_call) {
    for (int n = 0; n < seconds; ++n) {
      now += 1000;
      const pg::Tick tick = loop.OnTick(now, enabled, have_call);
      notices += tick.wake_gap_ms != 0;
      if (tick.call) {
        ++calls;
        loop.Called(now + 5);  // the call's few ms
      }
    }
  };
  run(600, true, true);  // 10 min: calls at 1, 31, ... 571 s: 20
  Expect(notices == 0 && calls == 20, "(a) 10 min awake: no notice, a call every 30 s (" + std::to_string(calls) + ")");
  now += 1200000;  // 20 min of rest mode
  run(1, true, true);
  Expect(notices == 1 && calls == 21, "(a) the wake: one notice and a call at once");
  run(120, true, true);
  Expect(notices == 1 && calls == 25, "(a) after the wake: no second notice, every 30 s again");
  now += 3999;  // the thread starved 4 s: no wake
  run(1, true, true);
  Expect(notices == 1, "(a) a stop under 5 s: no notice");
  run(60, false, true);
  const int off_calls = calls;
  now += 7200000;  // 2 h of rest mode with the setting off: the notice still comes
  run(30, false, true);
  Expect(notices == 2 && calls == off_calls, "(a) the setting off: the notice, no call");
  run(30, true, false);
  Expect(calls == off_calls, "(a) no function found: no call");
  Expect(loop.wakes() == 2 && loop.calls() == uint64_t(calls), "(a) the loop's counts");
}

void CheckCalls() {
  tick_calls = reset_calls = 0;
  pg::Calls none;
  Expect(!pg::Any(none), "(a) none found: Any is false");
  const pg::Results r0 = pg::CallAll(none);  // must not call address 0
  Expect(!r0.tick_called && !r0.reset_called, "(a) none found: nothing called");
  pg::Calls only_reset;
  only_reset.reset = &FakeReset;
  const pg::Results r1 = pg::CallAll(only_reset);
  Expect(pg::Any(only_reset) && !r1.tick_called && r1.reset_called && reset_calls == 1 && tick_calls == 0,
         "(a) only the reset found: only it is called");
  pg::Calls both;
  both.tick = &FakeTick;
  both.reset = &FakeReset;
  const pg::Results r2 = pg::CallAll(both);
  Expect(r2.tick_called && r2.reset_called && tick_calls == 1 && reset_calls == 2 && r2.tick == 0 &&
             unsigned(r2.reset) == 0x80020002u,
         "(a) both found: each called once, results kept");
  // The lines.
  Expect(Has(pg::StartLine(none, true), "neither sceSystemServicePowerTick nor sceShellCoreUtilResetAutoPowerDownTimer was found"),
         "(a) the start line without a function");
  Expect(pg::StartLine(both, true) ==
             "Power guard (fix 242): sceSystemServicePowerTick and sceShellCoreUtilResetAutoPowerDownTimer every 30 s "
             "while the app is open (setting on); a stop of 5 s or more on a 1 s tick is a wake from rest mode",
         "(a) the start line names both functions: " + pg::StartLine(both, true));
  Expect(Has(pg::StartLine(only_reset, false), ": sceShellCoreUtilResetAutoPowerDownTimer every 30 s") &&
             Has(pg::StartLine(only_reset, false), "(setting off)"),
         "(a) the start line with one function, setting off");
  Expect(pg::FirstResultLine(r2) ==
             "Power guard (fix 242): first call: sceSystemServicePowerTick gave 00000000, "
             "sceShellCoreUtilResetAutoPowerDownTimer gave 80020002",
         "(a) the first call's line: " + pg::FirstResultLine(r2));
  Expect(pg::FirstResultLine(r1) == "Power guard (fix 242): first call: sceShellCoreUtilResetAutoPowerDownTimer gave 80020002",
         "(a) the first call's line with one function");
  Expect(pg::ResumedLine(1200000) == "Rest mode (fix 242): resumed after 1200.0 s; notice shown", "(a) the resumed line");
  Expect(Has(pg::SettingChangedLine(false), "off (setting)") && Has(pg::SettingChangedLine(true), "on (setting)"),
         "(a) the setting's lines");
}

void CheckSetting() {
  Expect(std::string(pg::kSettingKey) == "keep_awake", "(b) the key");
  Expect(pg::SettingLine(true) == "keep_awake=1" && pg::SettingLine(false) == "keep_awake=0", "(b) the line Save writes");
  Expect(pg::SettingFrom(pg::SettingLine(true)) && !pg::SettingFrom(pg::SettingLine(false)), "(b) the round trip");
  Expect(pg::SettingFrom("language=0\nweb_page=1\n"), "(b) absent: on (the recommended value)");
  Expect(!pg::SettingFrom("language=0\r\nkeep_awake=0\r\nweb_page=1\r\n"), "(b) off among other keys, CRLF");
  Expect(pg::SettingFrom("keep_awake=7") && !pg::SettingFrom("keep_awake=-3"), "(b) out of range: clamped to 0-1");
  Expect(pg::SettingFrom("not_keep_awake=0\n"), "(b) only the exact key");
  Expect(pg::keep_awake.load(), "(b) the live value starts on");

  const std::string hpp = Read("include/xbox360ps5/launcher.hpp");
  const std::string cpp = Read("src/launcher.cpp");
  const std::string groups = Read("include/xbox360ps5/option_groups.hpp");
  Expect(Has(hpp, "\n  int keep_awake = 1;\n"), "(b) Settings has keep_awake, on by default");
  Expect(Has(cpp, "      {\"keep_awake\", &S::keep_awake, 4, W::live, 1, false, \"Keep the console awake while TrinityX360 is open\",\n"
                  "       \"Rest mode with the app open can freeze the PS5 when the app is closed afterwards.\", off_on},\n"),
         "(b) Options(): System (4), live, recommended on, global-only, the label and hint, Off/On");
  Expect(Has(groups, "    {\"keep_awake\", Group::other, nullptr, nullptr},") &&
             Has(groups, "    {\"keep_awake\", \"Stops the console from going to rest mode by itself while the app is open.\"},"),
         "(b) its group and its short text");
  Expect(Has(cpp, "    else if (const Option* option = FindOption(key))\n      this->*option->field = std::clamp(value, 0, int(option->choices.size()) - 1);"),
         "(b) Settings::Load reads every option by its key (clamped)");
  Expect(Has(cpp, "  for (const auto& option : Options()) output << option.key << \"=\" << this->*option.field << \"\\n\";"),
         "(b) Settings::Save writes every option as key=value");
}

void CheckWiring() {
  const std::string gm = Read("src/canary_game_main.cpp");
  Expect(Has(gm, "#include \"xbox360ps5/power_guard.hpp\""), "(c) the header is included");
  // 1.0.2 imports neither function: they are never declared (an import the firmware leaves
  // unresolved is a call to address 0), only looked up by name.
  for (const char* name : {"sceSystemServicePowerTick", "sceShellCoreUtilResetAutoPowerDownTimer", "sceShellCoreUtilSignalUserInput"}) {
    Expect(!Has(gm, std::string("int ") + name + "("), std::string("(c) ") + name + " is not declared as an import");
  }
  const size_t ns = Find(gm, "namespace power242 {\n");
  const size_t ns_end = Find(gm, "}  // namespace power242\n", ns);
  Expect(ns != npos && ns_end != npos, "(c) power242's thread");
  const std::string code = ns == npos || ns_end == npos ? std::string() : gm.substr(ns, ns_end - ns);
  Expect(Has(code, "handle = sceKernelLoadStartModule(name, 0, nullptr, 0, nullptr, nullptr);") &&
             Has(code, "const int found = sceKernelDlsym(handle, symbol, &address);") &&
             Has(code, "return found >= 0 && address != nullptr ? reinterpret_cast<pg::PowerCall>(address) : nullptr;"),
         "(c) looked up at run time, null when refused");
  Expect(Has(code, "Find({\"libSceSystemService.sprx\", \"/system/common/lib/libSceSystemService.sprx\"},\n"
                   "                    \"sceSystemServicePowerTick\");") &&
             Has(code, "Find({\"libSceShellCoreUtil.sprx\", \"/system/common/lib/libSceShellCoreUtil.sprx\"},\n"
                       "                     \"sceShellCoreUtilResetAutoPowerDownTimer\");"),
         "(c) the two functions and their modules");
  const size_t start_line = Find(code, "XELOGW(\"{}\", pg::StartLine(calls, setting));");
  const size_t sleep = Find(code, "std::this_thread::sleep_for(std::chrono::milliseconds(pg::kTickMs));", start_line);
  const size_t tick = Find(code, "const pg::Tick tick = loop.OnTick(xbox360ps5::hang_watch::NowMs(), on, pg::Any(calls));", sleep);
  const size_t notice = Find(code, "if (tick.wake_gap_ms) {\n      xbox360ps5::Notify({XBOX360PS5_PRODUCT_NAME,\n"
                                   "                          xbox360ps5::Tr(\"The console was in rest mode with TrinityX360 open. Save your game now: "
                                   "closing the app or restarting the PS5 after rest mode can freeze the console.\"),\n", tick);
  const size_t resumed = Find(code, "XELOGW(\"{}\", pg::ResumedLine(tick.wake_gap_ms));", notice);
  const size_t call = Find(code, "if (tick.call) {\n      const pg::Results results = pg::CallAll(calls);", resumed);
  const size_t first = Find(code, "XELOGW(\"{}\", pg::FirstResultLine(results));", call);
  const size_t called = Find(code, "loop.Called(xbox360ps5::hang_watch::NowMs());", first);
  Expect(start_line != npos && sleep != npos && tick != npos && notice != npos && resumed != npos && call != npos &&
             first != npos && called != npos,
         "(c) in order: the start line, the 1 s sleep, the tick, the notice and its line, CallAll on tick.call, the first "
         "result, Called");
  Expect(code.find("CallAll(") == code.rfind("CallAll(") && !Has(code, "calls.tick(") && !Has(code, "calls.reset("),
         "(c) the functions are only called through CallAll");
  Expect(Has(code, "void Start(bool keep_awake) {\n  pg::keep_awake.store(keep_awake);\n  std::thread(Run).detach();\n}"),
         "(c) Start stores the setting and starts the thread");
  const size_t logs = Find(gm, "  if (log_ready) XELOGW(\"Logs: {}\", game_log->session.Path().string());\n"
                               "  power242::Start(global.keep_awake != 0);");
  const size_t load = Find(gm, "  xbox360ps5::Settings global;\n  global.Load();\n");
  Expect(logs != npos && load != npos && load < logs, "(c) started once the logs are up, with the loaded setting");
  Expect(gm.find("power242::Start(") == gm.rfind("power242::Start("), "(c) one thread");
  Expect(Has(gm, "            xbox360ps5::motion::picture_wanted.store(global.motion_picture != 0);  // fix 119\n"
                 "            xbox360ps5::power_guard::keep_awake.store(global.keep_awake != 0);  // fix 242\n"),
         "(c) the launcher's loop stores the setting");
  Expect(Has(gm, "          xbox360ps5::power_guard::keep_awake.store(global.keep_awake != 0);  // fix 242\n"
                 "          input->Submit(sample);\n"),
         "(c) the game's loop stores the general setting (the library over a game changes only global)");
}

// A language file: "key = value", spaces written as \s.
std::map<std::string, std::string> ReadLanguage(const fs::path& path) {
  std::map<std::string, std::string> out;
  std::istringstream in(Read(path));
  std::string line;
  const auto unescape = [](std::string s) {
    for (size_t at; (at = s.find("\\s")) != npos;) s.replace(at, 2, " ");
    return s;
  };
  while (std::getline(in, line)) {
    const size_t eq = line.find(" = ");
    if (eq == npos) continue;
    out[unescape(line.substr(0, eq))] = unescape(line.substr(eq + 3));
  }
  return out;
}

void CheckLanguages(const fs::path& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  const std::string label = "Keep the console awake while TrinityX360 is open";
  const std::string hint = "Rest mode with the app open can freeze the PS5 when the app is closed afterwards.";
  const std::string brief = "Stops the console from going to rest mode by itself while the app is open.";
  const std::string notice =
      "The console was in rest mode with TrinityX360 open. Save your game now: closing the app or restarting the PS5 "
      "after rest mode can freeze the console.";
  for (const char* lang : kLangs) {
    const auto texts = ReadLanguage(folder / (std::string(lang) + ".txt"));
    for (const std::string& key : {label, hint, brief, notice}) {
      const auto it = texts.find(key);
      const bool found = it != texts.end() && !it->second.empty();
      Expect(found, std::string("(d) ") + lang + " has \"" + key.substr(0, 40) + "...\"");
      if (!found) continue;
      if (std::string(lang) == "en")
        Expect(it->second == key, "(d) English keeps \"" + key.substr(0, 40) + "...\"");
      else
        Expect(it->second != key, std::string("(d) ") + lang + " translates \"" + key.substr(0, 40) + "...\"");
      if (key == label || key == notice)
        Expect(Has(it->second, "TrinityX360"), std::string("(d) ") + lang + " keeps the app's name");
    }
  }
  const auto pl = ReadLanguage(folder / "pl.txt");
  const auto at = pl.find(label);
  Expect(at != pl.end() && at->second == "Nie usypiaj konsoli, gdy TrinityX360 jest otwarty",
         "(d) Polish: Nie usypiaj konsoli, gdy TrinityX360 jest otwarty");
}

}  // namespace

int main(int argc, char** argv) {
  CheckWake();
  CheckScheduler();
  CheckLoop();
  CheckCalls();
  CheckSetting();
  CheckWiring();
  if (argc > 1) CheckLanguages(argv[1]);
  if (failures) {
    std::printf("check-power-guard: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-power-guard: OK\n");
  return 0;
}
#endif
