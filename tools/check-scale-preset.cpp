// SPDX-License-Identifier: MIT
// Fix 304 (tools/source-1.0.2/fixes/304-scale-from-preset.patch and assets/presets.txt): a game's
// preset may give it 1x (draw_scale=0), and Halo 4 (4D530919) gets it. At 2x on 1.0.10 Halo 4's floor
// went black. The class list that fixed the floor (fix 302, dropped) broke the opening cutscene into
// blocks. Plain 2x lost textures there. The list that kept the cutscene clean left the picture at
// 1280x720, so 2x gained nothing. The player's own draw_scale for the game still wins; a general 2x or
// Automatic does not. The start line now says where the scale came from: the game's own setting, its
// preset, or the general setting. Before, a preset's choice was logged as the general one.
//  (a) auto_scale.hpp's ChosenScale: own, else the preset, else general, with the source's name, and
//      fix 163's Resolve then gives "1x chosen" for a preset 1x under a general Automatic or 2x;
//  (b) assets/presets.txt (argument 1, from the repository; else the tree's), read as the launcher
//      reads it: Halo 4's section gives draw_scale=0 and keeps no_promotion=1 and readback=1; no
//      section asks for 2x or Automatic;
//  (c) the tree's launcher: draw_scale may be set per game (so GamePreset's Checked keeps a preset's
//      value), GamePreset reads presets.txt, ForGame puts the preset under the game's own settings
//      before fix 163's Resolve, and the game's sheet and the web settings show preset values;
//  (d) the tree's start: the settings come from ForGame, and the fix 163 line takes its choice and its
//      source from ChosenScale with GamePreset (no own-or-general shortcut is left).
#undef NDEBUG
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>

#include "xbox360ps5/auto_scale.hpp"

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}
std::string Read(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  std::string out;
  for (char c : text.str())
    if (c != '\r') out += c;
  return out;
}
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }
// Spaces and line breaks squeezed to one space, so wrapped code compares as written.
std::string Squeezed(const std::string& text) {
  std::string out;
  bool space = false;
  for (char c : text) {
    if (c == ' ' || c == '\n' || c == '\t') {
      space = true;
      continue;
    }
    if (space && !out.empty()) out += ' ';
    space = false;
    out += c;
  }
  return out;
}
std::string Lower(std::string text) {
  for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

using Values = std::map<std::string, int>;

#if defined(XBOX360PS5_SCALE_FROM_PRESET)
namespace as = xbox360ps5::auto_scale;

// (a)
void CheckChosen() {
  const Values none;
  const Values preset_1x = {{"readback", 1}, {"no_promotion", 1}, {"draw_scale", 0}};
  const Values own_2x = {{"draw_scale", 1}}, own_1x = {{"draw_scale", 0}}, own_auto = {{"draw_scale", 2}};
  const Values own_other = {{"vsync", 0}};
  const auto is = [](const as::Chosen& c, int choice, const std::string& from) {
    return c.choice == choice && from == c.from;
  };
  for (int general : {0, 1, as::kAutomatic}) {
    const std::string g = " (general " + std::to_string(general) + ")";
    Expect(is(as::ChosenScale(none, preset_1x, general), 0, "the game's preset"),
           "(a) a preset 1x wins over the general setting" + g);
    Expect(is(as::ChosenScale(own_other, preset_1x, general), 0, "the game's preset"),
           "(a) the game's other own options leave the preset's scale" + g);
    Expect(is(as::ChosenScale(own_2x, preset_1x, general), 1, "the game's own setting"),
           "(a) the game's own 2x wins over its preset 1x" + g);
    Expect(is(as::ChosenScale(own_auto, preset_1x, general), as::kAutomatic, "the game's own setting"),
           "(a) the game's own Automatic wins over its preset 1x" + g);
    Expect(is(as::ChosenScale(own_1x, none, general), 0, "the game's own setting"), "(a) own 1x, no preset" + g);
    Expect(is(as::ChosenScale(none, none, general), general, "the general setting"),
           "(a) no own value and no preset: the general setting" + g);
    Expect(is(as::ChosenScale(none, Values{{"readback", 1}}, general), general, "the general setting"),
           "(a) a preset without draw_scale: the general setting" + g);
  }
  // The console's state for the test: Halo 4's own draw_scale reset, the general setting Automatic.
  const as::Chosen halo = as::ChosenScale(none, preset_1x, as::kAutomatic);
  const as::Start start = as::Resolve(halo.choice, "4D530919", false);
  Expect(start.choice == 0 && start.why == "1x chosen", "(a) Resolve: the preset's 1x is \"1x chosen\" (" + start.why + ")");
  const std::string line = std::string("Resolution scale (fix 163): 4D530919 runs at 1x: ") + start.why + " (" + halo.from + ")";
  Expect(line == "Resolution scale (fix 163): 4D530919 runs at 1x: 1x chosen (the game's preset)", "(a) the start line: " + line);
  // Even a verdict of 2x-unsuitable does not matter: the preset's 1x is not Automatic.
  Expect(as::Resolve(as::ChosenScale(none, preset_1x, 1).choice, "4D530919", true).choice == 0, "(a) under a general 2x: 1x");
}

// The values of one [TITLE ID] section, as the launcher's ReadValues reads them.
Values Section(const std::string& text, const std::string& title) {
  Values values;
  std::istringstream lines(text);
  std::string line;
  bool inside = false;
  while (std::getline(lines, line)) {
    if (!line.empty() && line.front() == '[') {
      inside = Lower(line) == "[" + Lower(title) + "]";
      continue;
    }
    const size_t split = line.find('=');
    if (!inside || split == std::string::npos || line.front() == '#') continue;
    values[line.substr(0, split)] = std::atoi(line.c_str() + split + 1);
  }
  return values;
}

// (b)
void CheckPresets(const std::string& path) {
  const std::string presets = Read(path);
  Expect(!presets.empty(), "(b) presets.txt read (" + path + ")");
  const Values halo = Section(presets, "4D530919");
  const auto value = [&halo](const char* key) {
    const auto it = halo.find(key);
    return it == halo.end() ? -1 : it->second;
  };
  Expect(value("draw_scale") == 0, "(b) Halo 4's preset: draw_scale=0 (1x)");
  Expect(value("no_promotion") == 1 && value("readback") == 1, "(b) Halo 4's preset keeps no_promotion=1 and readback=1");
  // Every section: a preset may ask for 1x only.
  const std::regex header(R"re(\n\[([0-9A-Fa-f]{8})\])re");
  int sections = 0, one_x = 0;
  const std::string text = "\n" + presets;
  for (std::sregex_iterator it(text.begin(), text.end(), header), done; it != done; ++it) {
    ++sections;
    const Values values = Section(presets, (*it)[1].str());
    const auto scale = values.find("draw_scale");
    if (scale == values.end()) continue;
    ++one_x;
    Expect(scale->second == 0, "(b) " + (*it)[1].str() + "'s preset asks for draw_scale=" + std::to_string(scale->second));
  }
  Expect(sections > 20 && one_x >= 1, "(b) presets.txt's sections read (" + std::to_string(sections) + ")");
}

// (c)
void CheckLauncher() {
  const std::string launcher = Read("src/launcher.cpp");
  Expect(std::regex_search(launcher, std::regex(R"re(\{"draw_scale", &S::draw_scale, \d+, W::start, \d+, true, )re")),
         "(c) draw_scale may be set per game (GamePreset's Checked keeps a preset's value)");
  const std::string squeezed = Squeezed(launcher);
  const size_t preset = squeezed.find("GameOverrides GamePreset(const std::string& title_id) {");
  const size_t reads = squeezed.find("for (const auto& [key, value] : Checked(ReadValues(\"/app0/assets/presets.txt\", title_id))) "
                                     "preset[key] = value;",
                                     preset);
  Expect(preset != std::string::npos && reads != std::string::npos, "(c) GamePreset reads presets.txt");
  const size_t for_game = squeezed.find("Settings ForGame(const Settings& general, const std::string& title_id, const GameOverrides& own) {");
  const size_t order = squeezed.find("auto effective = WithOverrides(WithOverrides(general, GamePreset(title_id)), own);", for_game);
  const size_t resolve = squeezed.find("effective.draw_scale = xbox360ps5::auto_scale::Resolve(", for_game);
  Expect(for_game != std::string::npos && order != std::string::npos && resolve != std::string::npos && order < resolve,
         "(c) ForGame: the general setting, then the preset, then the game's own, before fix 163's Resolve");
  Expect(Has(squeezed, "const auto recommended = preset.find(option.key);"),
         "(c) the game's sheet lists a preset's values (\"recommended\")");
  const std::string main = Squeezed(Read("src/canary_game_main.cpp"));
  Expect(Has(main, "{\"preset\", xbox360ps5::GamePreset(id)}"), "(c) the web settings' state has each game's preset");
}

// (d)
void CheckStart() {
  const std::string main = Squeezed(Read("src/canary_game_main.cpp"));
  Expect(Has(main, "xbox360ps5::Settings settings = xbox360ps5::ForGame(global, settings_title, overrides);"),
         "(d) the game starts with ForGame's settings (the preset's scale)");
  const size_t launch = main.find("XELOGI(\"GAME LAUNCH {:08X}\", status);");
  const size_t chosen = main.find("const as::Chosen chosen = as::ChosenScale(overrides, xbox360ps5::GamePreset(settings_title), "
                                  "global.draw_scale);",
                                  launch);
  const size_t choice = main.find("const int chosen_scale = chosen.choice;", chosen);
  const size_t line = main.find("\"Resolution scale (fix 163): {} runs at {}x: {} ({}){}{}\",", choice);
  const size_t from = main.find("settings_title, running, start.why, chosen.from,", line);
  Expect(launch != std::string::npos && chosen != std::string::npos && choice != std::string::npos &&
             line != std::string::npos && from != std::string::npos,
         "(d) the fix 163 line: the choice and its source from ChosenScale with the game's preset");
  Expect(!Has(main, "own_draw"), "(d) no own-or-general shortcut is left in the start");
}
#endif

}  // namespace

int main(int argc, char** argv) {
#if !defined(XBOX360PS5_SCALE_FROM_PRESET)
  (void)argc;
  (void)argv;
  std::printf("FAIL: fix 304 is not in the tree (auto_scale.hpp has no XBOX360PS5_SCALE_FROM_PRESET)\n");
  return 1;
#else
  CheckChosen();
  CheckPresets(argc > 1 ? argv[1] : "assets/presets.txt");
  CheckLauncher();
  CheckStart();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-scale-preset: ok\n");
  return 0;
#endif
}
