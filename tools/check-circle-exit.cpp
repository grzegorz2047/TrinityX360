// SPDX-License-Identifier: MIT
// Fix 240: Circle twice on the library's main screen closes the app, checked on the assembled tree:
//  (a) xbox360ps5/circle_exit.hpp with fake times and keys: the first Circle on the main screen arms
//      (the hint), a second one within 3 s confirms; at 3 s and later the hint is gone and the next
//      Circle arms again; another key, or another pad button (one without a launcher key too),
//      cancels; a held Circle (pad reports it down, a repeated key) never confirms, and confirms
//      once let go; a Circle with something open (a sheet, a dialog) never arms, also the one that
//      closes a sheet and lands on the main screen, and it drops a pending exit; a clock that goes
//      back drops the hint; three Circles in a row exit on the second;
//  (b) the wiring: Launcher::Press asks MainScreen() before any handler (the bug report, Kinect,
//      install notice, DLC removal, confirmation, search, profiles and group handlers), arms and
//      confirms through circle_exit::Press (not while a DLC or an update copies in the background:
//      the wait message the library's launch gives instead), logs the exit line and sets the flag
//      TakeExit reads;
//      MainScreen() is the shelf with every overlay closed and no game behind the library; Draw
//      shows the hint while Pending, and the classic shelf's message (and Garden Warfare) line gives
//      way to it; the classic shelf's legend and the Kinect-era home's legend
//      show Circle "Exit" only without a game behind; canary_game_main.cpp's library loop feeds
//      ExitPad before the keys, leaves on TakeExit, dismisses the library and takes the guide's
//      "Exit emulator" way out (close_title: the closing notice, the shaders, the drive, LoadExec
//      "exit"), which the guide's quit now calls too; the library over a running game never arms;
//  (c) with the language folder as argument: each of the 16 language files has the hint (with its
//      %s) and Exit; Polish "Naciśnij kółko jeszcze raz, aby zamknąć %s" and "Zamknij".
// A tree without fix 240 (assemble.py --skip-fix 240) has no circle_exit.hpp: nothing to check,
// unless its SOURCES.json lists fix 240 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/circle_exit.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  // An applied fix is a "patch": entry; fixes_skipped lists the bare path.
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/240-circle-exit.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 240 as applied, but the tree has no xbox360ps5/circle_exit.hpp\n");
    return 1;
  }
  std::printf("skip check-circle-exit (fix 240 left out of this tree)\n");
  return 0;
}
#else
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/circle_exit.hpp"

namespace {
namespace fs = std::filesystem;
namespace ce = xbox360ps5::circle_exit;
using R = ce::Result;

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
  // The drop's files are CRLF; compare as LF.
  std::string out;
  out.reserve(text.size());
  for (size_t n = 0; n < text.size(); ++n)
    if (!(text[n] == '\r' && n + 1 < text.size() && text[n + 1] == '\n')) out += text[n];
  return out;
}

bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

// A pad frame as canary_game_main.cpp's library loop gives it: Circle's state, another button
// pressed; then the key, as Launcher::Press gives it.
struct Pad {
  ce::State state;
  R Frame(bool circle_down, bool other_pressed = false) { return ce::Pad(state, circle_down, other_pressed); }
  R Circle(double now, bool main_screen = true) {
    Frame(true);
    return ce::Press(state, true, now, main_screen);
  }
  // Another key: the frame's Pad call cancels first, the key itself would too (Press with no Pad).
  R Other(double now, bool main_screen = true) {
    ce::State alone = state;
    const R by_key = ce::Press(alone, false, now, main_screen);
    const R by_pad = Frame(false, true);
    const R after = ce::Press(state, false, now, main_screen);
    Expect(by_key == by_pad && after == R::ignored && !alone.armed && !state.armed,
           "(a) another key cancels through Pad and through Press alike");
    return by_pad;
  }
  void Release() { Frame(false); }
};

void CheckLogic() {
  {  // Two presses, let go between them, 1 s apart: exit.
    Pad p;
    Expect(!ce::Pending(p.state, 100.0), "(a) nothing pending at first");
    Expect(p.Circle(100.0) == R::armed, "(a) the first Circle arms");
    Expect(ce::Pending(p.state, 100.0) && ce::Pending(p.state, 102.9), "(a) the hint shows for 3 s");
    p.Release();
    Expect(p.Circle(101.0) == R::confirmed, "(a) the second Circle within 3 s exits");
    Expect(!ce::Pending(p.state, 101.0), "(a) nothing pending after the exit");
  }
  {  // The window: 2.999 s confirms, 3 s and later starts over.
    Pad p;
    p.Circle(10.0);
    p.Release();
    Expect(p.Circle(12.999) == R::confirmed, "(a) a second Circle 2.999 s later exits");
    Pad q;
    q.Circle(10.0);
    q.Release();
    Expect(!ce::Pending(q.state, 13.0), "(a) the hint is gone at 3 s");
    Expect(q.Circle(13.0) == R::armed, "(a) a Circle at 3 s arms again, no exit");
    q.Release();
    Expect(q.Circle(14.5) == R::confirmed, "(a) and the next one within 3 s of it exits");
    Pad r;
    r.Circle(10.0);
    r.Release();
    Expect(r.Circle(60.0) == R::armed, "(a) a Circle long after arms again");
  }
  {  // Another key cancels.
    Pad p;
    p.Circle(5.0);
    p.Release();
    Expect(p.Other(5.5) == R::cancelled, "(a) another key cancels the pending exit");
    Expect(!ce::Pending(p.state, 5.6), "(a) no hint after another key");
    p.Release();
    Expect(p.Circle(6.0) == R::armed, "(a) the next Circle arms again");
    Pad fresh;
    Expect(fresh.Other(9.5) == R::ignored && !ce::Pending(fresh.state, 9.5),
           "(a) another key with nothing armed changes nothing");
  }
  {  // Another pad button (no launcher key: touchpad, L3) cancels through Pad.
    Pad p;
    p.Circle(5.0);
    p.Release();
    Expect(p.Frame(false, true) == R::cancelled, "(a) another pad button cancels");
    Expect(p.Circle(5.5) == R::armed, "(a) the Circle after it arms, no exit");
    Expect(p.Frame(true, false) == R::ignored, "(a) Circle held alone changes nothing");
  }
  {  // Held Circle: one press, however long and however often the key repeats.
    Pad p;
    p.Circle(1.0);
    for (double t = 1.1; t < 3.9; t += 0.11) {
      p.Frame(true);
      Expect(ce::Press(p.state, true, t, true) != R::confirmed, "(a) a held Circle repeating never exits");
    }
    p.Release();
    Expect(p.Circle(3.95) == R::confirmed, "(a) let go and pressed again within 3 s: exit");
  }
  {  // Held past the window: the repeat arms again (the hint stays), still no exit until let go.
    Pad p;
    p.Circle(1.0);
    p.Frame(true);
    Expect(ce::Press(p.state, true, 4.5, true) == R::armed, "(a) a Circle still held after 3 s arms again");
    p.Frame(true);
    Expect(ce::Press(p.state, true, 5.0, true) == R::ignored, "(a) and its repeats do nothing");
    p.Release();
    Expect(p.Circle(5.5) == R::confirmed, "(a) let go and pressed: exit");
  }
  {  // The Circle that closes a sheet or a dialog never counts.
    Pad p;
    Expect(p.Circle(1.0, false) == R::ignored, "(a) Circle with a sheet open does not arm");
    Expect(!ce::Pending(p.state, 1.0), "(a) no hint after Circle closed a sheet");
    p.Release();
    // That press landed on the main screen: the next Circle is the first one.
    Expect(p.Circle(1.5) == R::armed, "(a) the next Circle on the main screen arms (the closing one did not count)");
    p.Release();
    Expect(p.Circle(2.0) == R::confirmed, "(a) and the one after it exits");
  }
  {  // Armed, then something opens (another key opened it, or by itself): Circle there closes it.
    Pad p;
    p.Circle(1.0);
    p.Release();
    Expect(p.Circle(1.5, false) == R::cancelled, "(a) Circle with something open drops the pending exit");
    p.Release();
    Expect(p.Circle(2.0) == R::armed, "(a) back on the main screen Circle arms again");
  }
  {  // Square opens the settings (cancels), Circle closes them (not main), Circle arms.
    Pad p;
    p.Circle(1.0);
    p.Release();
    Expect(p.Other(1.2) == R::cancelled, "(a) Square cancels");
    p.Release();
    Expect(p.Circle(1.4, false) == R::ignored, "(a) the Circle closing the settings does not arm");
    p.Release();
    Expect(p.Circle(1.6) == R::armed, "(a) the next one arms");
  }
  {  // Three in a row: exit on the second.
    Pad p;
    Expect(p.Circle(1.0) == R::armed, "(a) 1st arms");
    p.Release();
    Expect(p.Circle(1.3) == R::confirmed, "(a) 2nd exits");
    p.Release();
    Expect(p.Circle(1.6) == R::armed, "(a) a 3rd (the app would be gone) starts over");
  }
  {  // A clock that went back drops the hint.
    Pad p;
    p.Circle(50.0);
    p.Release();
    Expect(!ce::Pending(p.state, 49.0), "(a) no hint when the clock is earlier than the first press");
    Expect(p.Circle(49.0) == R::armed, "(a) and Circle arms again instead of exiting");
  }
  Expect(ce::kWindowSeconds == 3.0, "(a) the window is 3 s");
}

size_t Find(const std::string& text, const std::string& needle, size_t from = 0) { return text.find(needle, from); }
constexpr size_t npos = std::string::npos;

void CheckWiring() {
  const std::string lc = Read("src/launcher.cpp");
  const std::string lh = Read("include/xbox360ps5/launcher.hpp");
  const std::string gm = Read("src/canary_game_main.cpp");
  const std::string ks = Read("port/kinect_shelf.inc");
  Expect(!lc.empty() && !lh.empty() && !gm.empty() && !ks.empty(), "(b) the wired files are read (run from the tree's root)");

  // The header.
  Expect(Has(lh, "#include \"xbox360ps5/circle_exit.hpp\"  // fix 240\n"), "(b) launcher.hpp includes the header");
  Expect(Has(lh, "  bool TakeExit() { const bool value = exit_; exit_ = false; return value; }\n"), "(b) TakeExit reads the flag once");
  Expect(Has(lh, "  void ExitPad(bool circle_down, bool other_pressed);\n"), "(b) ExitPad is declared");
  Expect(Has(lh, "  bool MainScreen() const;\n  circle_exit::State circle_exit_;"), "(b) MainScreen and the state are members");

  // MainScreen: the shelf, every overlay closed, no game behind the library.
  const size_t main = Find(lc, "bool Launcher::MainScreen() const {\n");
  const size_t main_end = Find(lc, "\n}\n", main);
  Expect(main != npos && main_end != npos, "(b) MainScreen is defined");
  const std::string body = main == npos ? std::string() : lc.substr(main, main_end - main);
  for (const char* part : {"mode_ == Mode::shelf", "loading_.empty()", "g_running_path.empty()", "g_group.empty()",
                           "!home_library_open", "!home_profiles_open", "!g_report_open", "!g_kinect_open",
                           "!g_install_notice_open", "!g_dlc_remove_open", "!g_confirm_open", "!g_search_open"})
    Expect(Has(body, part), std::string("(b) MainScreen needs ") + part);
  Expect(Has(lc, "void Launcher::ExitPad(bool circle_down, bool other_pressed) {\n"
                 "  circle_exit::Pad(circle_exit_, circle_down, other_pressed);\n}\n"),
         "(b) ExitPad feeds circle_exit::Pad");

  // Press: the main screen asked before any handler.
  const size_t press = Find(lc, "void Launcher::Press(Key key) {\n");
  const size_t asked = Find(lc, "  const bool main_screen = MainScreen();\n", press);
  const size_t helper = Find(lc, "  switch (circle_exit::Press(circle_exit_, key == Key::circle, CircleExitNow(), main_screen)) {\n", press);
  const size_t armed = Find(lc, "    case circle_exit::Result::armed:\n      message_.clear();  // the hint takes its line\n      return;\n", press);
  // Not while a DLC or an update copies in the background (the library's launch waits the same way).
  const size_t confirmed = Find(lc, "    case circle_exit::Result::confirmed:\n"
                                    "      // Not while a DLC or an update copies in the background: closing would cut the copy short\n"
                                    "      // (a game started from the library waits for it the same way).\n"
                                    "      if ((dlc_hooks_.status && dlc_hooks_.status().busy) || dlc2::copier().Busy()) {\n"
                                    "        message_ = Tr(\"Wait until DLC installation finishes.\");\n"
                                    "        return;\n      }\n"
                                    "      if (tu::copier().Busy()) {\n"
                                    "        message_ = Tr(\"Wait for the update to finish installing.\");\n"
                                    "        return;\n      }\n"
                                    "      XELOGW(\"LAUNCHER exit: Circle pressed twice on the main screen (fix 240)\");\n"
                                    "      exit_ = true;\n      return;\n", press);
  const size_t other = Find(lc, "      if (key == Key::circle && main_screen) return;\n", press);
  Expect(press != npos && asked != npos && helper != npos && armed != npos && confirmed != npos && other != npos &&
             press < asked && asked < helper && helper < armed && armed < confirmed && confirmed < other,
         "(b) Press asks MainScreen, then arms, confirms (not during a DLC or update copy; with the log line) "
         "or lets the key through");
  // The library's own launch waits for the same copies with the same words.
  Expect(Has(lc, "if ((dlc_hooks_.status && dlc_hooks_.status().busy) || dlc2::copier().Busy()) { message_ = "
                 "Tr(\"Wait until DLC installation finishes.\"); break; }\n"
                 "          if (tu::copier().Busy()) { message_ = Tr(\"Wait for the update to finish installing.\"); break; }\n"),
         "(b) the library's launch waits for a DLC or update copy the same way");
  for (const char* handler : {"  if (g_report_open) {\n", "  if (g_kinect_open) {\n", "  if (!loading_.empty()) return;\n",
                              "  if (g_install_notice_open) {\n", "  if (g_dlc_remove_open) {\n", "  if (g_confirm_open) {\n",
                              "  if (g_search_open) {\n", "  if (mode_ == Mode::profiles && home_profiles_open && key == Key::circle) {\n",
                              "  if (mode_ == Mode::shelf && key == Key::circle && !g_group.empty()) {\n",
                              "  if (mode_ == Mode::shelf && home_library_open && key == Key::circle) {\n",
                              "  switch (mode_) {\n"}) {
    const size_t at = Find(lc, handler, press);
    Expect(at != npos && other < at, std::string("(b) the main screen is asked before: ") + handler);
  }
  Expect(lc.find("XELOGW(\"LAUNCHER exit: Circle pressed twice") == lc.rfind("XELOGW(\"LAUNCHER exit: Circle pressed twice"),
         "(b) one exit log line");
  Expect(lc.find("exit_ = true;") == lc.rfind("exit_ = true;"), "(b) the exit flag is set in one place");

  // The hint and the legends.
  const size_t draw = Find(lc, "void Launcher::Draw(ImGuiIO& io) {\n");
  const size_t hint = Find(lc, "  if (circle_exit::Pending(circle_exit_, CircleExitNow()) && MainScreen()) {\n"
                               "    char exit_hint[192];\n"
                               "    std::snprintf(exit_hint, sizeof(exit_hint), Tr(\"Press Circle again to exit %s\"), XBOX360PS5_PRODUCT_NAME);\n"
                               "    c.Chip(exit_hint, NxeUi() ? 216.0f : 96.0f, NxeUi() ? 884.0f : 908.0f, kWarning);\n  }\n"
                               "  draw_version();\n", draw);
  Expect(draw != npos && hint != npos, "(b) Draw shows the hint while it is pending, on the main screen");
  // The classic shelf's message line (and the Garden Warfare notice there) gives way to the hint.
  const size_t shelf = Find(lc, "void Launcher::DrawShelf(Canvas& c) {\n");
  const size_t line = Find(lc, "  // Fix 240: while the exit hint (Draw) shows, it has this line to itself.\n"
                               "  const bool exit_hint = circle_exit::Pending(circle_exit_, CircleExitNow()) && MainScreen();\n"
                               "  if (!exit_hint && !message_.empty()) c.Text(message_, 96, 916, 24, kWarning, 1.0f, 0, 1700);\n"
                               "  else if(!exit_hint && Selected() && Lower(Selected()->name).find(\"garden warfare\")!=std::string::npos)\n",
                           shelf);
  Expect(shelf != npos && line != npos, "(b) the shelf's message and Garden Warfare lines give way to the hint");
  Expect(lc.find("c.Text(message_, 96, 916,") == lc.rfind("c.Text(message_, 96, 916,"), "(b) one shelf message line");
  Expect(Has(lc, "  if (NxeUi() || !g_group.empty()) x = c.Hint('o', Tr(\"Back\"), x, 990);  // fix 112: out of the group\n"
                 "  else if (g_running_path.empty()) x = c.Hint('o', Tr(\"Exit\"), x, 990);"),
         "(b) the classic shelf's legend: Circle Exit, only without a game behind");
  Expect(Has(ks, "    x = KinectLegend(c, 's', Tr(\"Settings\"), x, 957);\n"
                 "    if (g_running_path.empty()) KinectLegend(c, 'o', Tr(\"Exit\"), x, 957);"),
         "(b) the Kinect-era home's legend: Circle Exit, only without a game behind");

  // canary_game_main.cpp: the library before a game.
  const size_t close = Find(gm, "      const auto close_title = [&](const char* why) {\n");
  const size_t close_end = Find(gm, "        sceSystemServiceLoadExec(\"exit\", nullptr);\n        for (;;) usleep(100000);\n      };\n", close);
  const size_t flag = Find(gm, "      bool exit_from_library = false;  // fix 240\n", close);
  const size_t loop = Find(gm, "      while (!launched && !restart && !context.HasQuitFromUIThread()) {\n", close);
  Expect(close != npos && close_end != npos && flag != npos && loop != npos && close < close_end && close_end < flag && flag < loop,
         "(b) close_title and the flag come before the launch loop");
  const std::string way = close == npos || close_end == npos ? std::string() : gm.substr(close, close_end - close);
  size_t step = 0;
  for (const char* part : {"leaving::Show(leaving::Kind::closing);", "leaving::ShowStep(leaving::Step::shaders);",
                           "CheckpointExitCache(exit_cache);", "leaving::ShowStep(leaving::Step::writing);",
                           "FlushWritesBeforeRestart(why);", "XELOGW(\"Menu: closing the title\");", "xe::FlushLog();",
                           "xbox360ps5::DrainNetLog();"}) {
    const size_t at = way.find(part, step);
    Expect(at != npos, std::string("(b) close_title, in order: ") + part);
    if (at != npos) step = at;
  }
  const size_t take_restart = Find(gm, "            if (launcher.TakeRestart()) { restart = true; break; }\n"
                                       "            if (launcher.TakeExit()) { exit_from_library = true; break; }  // fix 240\n", loop);
  const size_t pad = Find(gm, "            held = buttons;\n", loop);
  const size_t feed = Find(gm, "            launcher.ExitPad((buttons & 0x2000) != 0, (pressed & ~0x2000u) != 0);\n", loop);
  const size_t keys = Find(gm, "            for (const auto& [button, key] : keys) if (pressed & button) launcher.Press(key);\n", loop);
  const size_t dismiss = Find(gm, "          if (restart || exit_from_library || context.HasQuitFromUIThread()) { dialog->Dismiss(); break; }\n", loop);
  const size_t leave = Find(gm, "      if (exit_from_library) {\n", loop);
  const size_t overlay = Find(gm, "        new LeavingNoticeOverlay(&drawer);\n        close_title(\"exit from the library\");\n      }\n", leave);
  const size_t launched = Find(gm, "      if (launched) {\n", loop);
  Expect(take_restart != npos && pad != npos && feed != npos && keys != npos && take_restart < pad && pad < feed && feed < keys,
         "(b) the library loop leaves on TakeExit and feeds ExitPad before the keys");
  Expect(dismiss != npos && keys < dismiss && dismiss < leave && leave != npos && overlay != npos && overlay < launched,
         "(b) the library is dismissed, then the closing notice and close_title, before a game would run");
  Expect(gm.find("ExitPad(") == gm.rfind("ExitPad("), "(b) ExitPad only in the library before a game (not over a running game)");
  Expect(gm.find("TakeExit()") == gm.rfind("TakeExit()"), "(b) TakeExit only in the library before a game");
  // The guide's "Exit emulator" takes the same way out.
  const size_t quit = Find(gm, "        if (quit) {\n", launched);
  const size_t quit_close = Find(gm, "          close_title(\"exit emulator\");\n        }\n", quit);
  Expect(quit != npos && quit_close != npos && quit_close - quit < 300, "(b) the guide's Exit emulator calls close_title");
  Expect(gm.find("sceSystemServiceLoadExec(\"exit\", nullptr);\n        for (;;) usleep(100000);\n      };") != npos &&
             gm.find("FlushWritesBeforeRestart(\"exit emulator\")") == npos,
         "(b) one copy of the way out (the guide's old copy is gone)");
  // The library over a running game: Circle on the shelf goes back to the game (not through Press).
  Expect(Has(gm, "            if ((pressed & 0x2000) && on_shelf) {\n              close_library = true;\n"),
         "(b) the library over a game still closes with Circle");
}

void CheckLanguages(const fs::path& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  const std::string key = "\nPress\\sCircle\\sagain\\sto\\sexit\\s%s = ";
  for (const char* lang : kLangs) {
    const std::string text = "\n" + Read(folder / (std::string(lang) + ".txt"));
    const size_t at = text.find(key);
    const size_t end = at == npos ? npos : text.find('\n', at + 1);
    const std::string value = at == npos || end == npos ? std::string() : text.substr(at + key.size(), end - at - key.size());
    Expect(!value.empty() && value.find("%s") != npos && value.find("%s") == value.rfind("%s") &&
               value.find('%') == value.rfind('%'),
           std::string("(c) language ") + lang + " has the hint with one %s");
    Expect(Has(text, "\nExit = "), std::string("(c) language ") + lang + " has Exit");
  }
  const std::string pl = "\n" + Read(folder / "pl.txt");
  Expect(Has(pl, "\nPress\\sCircle\\sagain\\sto\\sexit\\s%s = Naci\xc5\x9bnij\\sk\xc3\xb3\xc5\x82ko\\sjeszcze\\sraz,\\saby\\szamkn\xc4\x85\xc4\x87\\s%s\n") &&
             Has(pl, "\nExit = Zamknij\n"),
         "(c) Polish: Naciśnij kółko jeszcze raz, aby zamknąć %s; Zamknij");
  const std::string en = "\n" + Read(folder / "en.txt");
  Expect(Has(en, "\nPress\\sCircle\\sagain\\sto\\sexit\\s%s = Press\\sCircle\\sagain\\sto\\sexit\\s%s\n") && Has(en, "\nExit = Exit\n"),
         "(c) English keeps the texts");
}

}  // namespace

int main(int argc, char** argv) {
  CheckLogic();
  CheckWiring();
  if (argc > 1) CheckLanguages(argv[1]);
  if (failures) {
    std::printf("check-circle-exit: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-circle-exit: ok\n");
  return 0;
}
#endif
