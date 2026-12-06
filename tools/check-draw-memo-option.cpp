// SPDX-License-Identifier: MIT
// Fix 292: the draw memo (fixes 268-271) as a player option, "Draw shortcuts" on the Emulation
// (advanced) page, general and per game (xbox360ps5/draw_memo.hpp, src/launcher.cpp). Choices:
// Automatic (the default: the title's preset when it has one, fixes 284 and 291, else off), Off,
// On (recommended parts) = "state targets noop", never fix 269's texture bindings (a net loss in
// GTA IV). Order: draw-memo.txt (the test switch), then the player's choice, then the title's
// preset, then off. Checked here:
//  (a) the three choices: their pieces, the names the log line gives the source ("the game's
//      setting (Off)", "the general setting (On, recommended parts)"), unknown values as
//      Automatic, the choice and "the game's own" packed into one word and back;
//  (b) the precedence, through draw_memo::Choose, for every combination of file / choice /
//      title (GTA IV, Halo: Reach, another game, no title yet), and the switch file's parsing
//      still deciding alone when it is present ("0", "all", comments, CRLF, unknown words);
//  (c) a live model of DrawMemoRefresh (once a second: a line at a change of the pieces or of the
//      source alone): the player's change while a game runs is picked up and logged;
//  (d) the tree: DrawMemoRefresh tests the file, then the player's choice, then the preset; the
//      option's row (key, live, per game, the exact labels), Settings::Load refusing unknown
//      values, Settings::Apply storing the choice, ForGame marking the game's own value, the
//      Emulation (advanced) page's group, row and brief;
//  (e) with the language folder as argument: every language translates the four texts, and the
//      Polish ones are exact.
// Fix 292b (the console run of 1.0.10-work-fix292 in GTA IV):
//  (f) the guide's "Changed for this game" banner never covers the focused row: over the list's
//      bottom as before, over its top when the focused row (the last of a page, as "Draw
//      shortcuts" at 14/14 was) would be under it; with the old placement the last row was covered;
//  (g) a game's own value changed in the guide while the game runs (no ForGame on that path) is
//      named "the game's setting": the tree marks draw_memo_own there, a model of that path logs
//      "the game's setting (Off)" where the console logged "the general setting (Off)".
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 292, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/draw_memo.hpp"
#include "xbox360ps5/option_groups.hpp"

#if defined(XBOX360PS5_FIX292_DRAW_MEMO_OPTION)
#define HAVE_FIX292 1
#else
#define HAVE_FIX292 0
#endif
#if HAVE_FIX292 && defined(XBOX360PS5_FIX292B_GUIDE)
#define HAVE_FIX292B 1
#else
#define HAVE_FIX292B 0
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

#if HAVE_FIX292
namespace dm = xbox360ps5::draw_memo;

constexpr uint32_t kGta = 0x545407F2;
constexpr uint32_t kHalo = 0x4D53085B;
constexpr uint32_t kOther = 0x415607E6;
const char* const kPath = "/data/homebrew/PPSA83600/draw-memo.txt";
const char* const kDefault = "the default (no file)";
dm::Settings DP(const char* t) { return dm::Parse(t, std::strlen(t)); }
dm::PlayerSetting P(int choice, bool own) {
  dm::PlayerSetting p;
  p.choice = choice;
  p.own = own;
  return p;
}
std::string Name(const dm::PlayerSetting& p) {
  const char* n = dm::PlayerSourceName(p);
  return n ? n : "";
}

void CheckChoices() {
  Expect(dm::kPlayerAutomatic == 0 && dm::kPlayerOff == 1 && dm::kPlayerOn == 2,
         "(a) the choices' values: 0 Automatic, 1 Off, 2 On (the option's order)");
  Expect(dm::kRecommendedPieces == DP("state targets noop").pieces &&
             !(dm::kRecommendedPieces & dm::kTextures),
         "(a) the recommended parts are \"state targets noop\", without texture bindings (269)");
  Expect(dm::PlayerPieces(P(dm::kPlayerOn, true)).pieces == dm::kRecommendedPieces &&
             dm::PlayerPieces(P(dm::kPlayerOn, false)).pieces == dm::kRecommendedPieces,
         "(a) On gives the recommended parts");
  Expect(dm::PlayerPieces(P(dm::kPlayerOff, true)).pieces == 0 &&
             dm::PlayerPieces(P(dm::kPlayerAutomatic, false)).pieces == 0,
         "(a) Off and Automatic give no pieces of their own");
  Expect(Name(P(dm::kPlayerOff, true)) == "the game's setting (Off)" &&
             Name(P(dm::kPlayerOff, false)) == "the general setting (Off)" &&
             Name(P(dm::kPlayerOn, true)) == "the game's setting (On, recommended parts)" &&
             Name(P(dm::kPlayerOn, false)) == "the general setting (On, recommended parts)",
         "(a) the names of the player's sources");
  Expect(!dm::PlayerSourceName(P(dm::kPlayerAutomatic, true)) &&
             !dm::PlayerSourceName(P(dm::kPlayerAutomatic, false)),
         "(a) Automatic names no source of its own (the preset decides)");
  for (int bad : {3, 7, 200, -1})
    Expect(!dm::PlayerSourceName(P(bad, true)) && dm::PlayerPieces(P(bad, false)).pieces == 0,
           "(a) an unknown choice (" + std::to_string(bad) + ") counts as Automatic");
  for (int choice = 0; choice <= 2; ++choice)
    for (bool own : {false, true}) {
      const dm::PlayerSetting u = dm::UnpackPlayer(dm::PackPlayer(choice, own));
      Expect(u.choice == choice && u.own == own, "(a) the choice and its scope packed and back");
      dm::StorePlayer(choice, own);
      const dm::PlayerSetting l = dm::LoadPlayer();
      Expect(l.choice == choice && l.own == own, "(a) StorePlayer / LoadPlayer");
    }
  dm::StorePlayer(dm::kPlayerAutomatic, false);
  Expect(dm::LoadPlayer().choice == dm::kPlayerAutomatic, "(a) back to Automatic");
}

struct Case {
  const char* file;  // nullptr: no draw-memo.txt
  int choice;
  bool own;
  uint32_t title;
};

void CheckPrecedence() {
  const char* files[] = {nullptr, "0\n", "all\n", "state\r\n# targets\nnoop", "", "fast state"};
  const uint32_t titles[] = {kGta, kHalo, kOther, 0};
  for (const char* file : files)
    for (int choice = 0; choice <= 3; ++choice)
      for (bool own : {false, true})
        for (uint32_t title : titles) {
          const char* from = nullptr;
          const dm::Settings got =
              dm::Choose(file != nullptr, file ? file : "", file ? std::strlen(file) : 0, kPath,
                         P(choice, own), title, &from);
          char what[160];
          std::snprintf(what, sizeof(what), "(b) file %s, choice %d%s, title %08X",
                        file ? "present" : "absent", choice, own ? " (game)" : " (general)",
                        unsigned(title));
          if (file) {
            Expect(from == kPath && got == DP(file) &&
                       got.not_understood == DP(file).not_understood,
                   std::string(what) + ": the file decides alone");
          } else if (choice == dm::kPlayerOff || choice == dm::kPlayerOn) {
            Expect(from == dm::PlayerSourceName(P(choice, own)) &&
                       got.pieces == (choice == dm::kPlayerOn ? dm::kRecommendedPieces : 0u),
                   std::string(what) + ": the player's choice beats the preset");
          } else if (dm::PresetName(title)) {
            Expect(from == dm::PresetName(title) && got == dm::PresetFor(title),
                   std::string(what) + ": Automatic is the title's preset");
          } else {
            Expect(std::string(from) == kDefault && got.pieces == 0,
                   std::string(what) + ": Automatic without a preset is off");
          }
        }
  // The switch file's words, as fix 268 reads them, still decide when the file is present.
  Expect(DP("0").pieces == 0 && DP("off").pieces == 0, "(b) \"0\"/\"off\" in the file: off");
  Expect(DP("all").on(dm::kTextures) && DP("1") == DP("all"), "(b) \"all\" in the file: textures too");
  Expect(DP("state\r\n# targets\nnoop") == DP("state noop"), "(b) comments and CRLF in the file");
  Expect(DP("fast state").not_understood == 1 && DP("fast state") == DP("state"),
         "(b) an unknown word in the file is counted, the rest read");
  // The named cases of the task.
  const char* from = nullptr;
  Expect(dm::Choose(false, "", 0, kPath, P(dm::kPlayerOff, true), kGta, &from).pieces == 0 &&
             std::string(from) == "the game's setting (Off)",
         "(b) GTA IV with its own Off: off despite its preset");
  Expect(dm::Choose(false, "", 0, kPath, P(dm::kPlayerOn, true), kOther, &from).pieces ==
                 dm::kRecommendedPieces &&
             std::string(from) == "the game's setting (On, recommended parts)",
         "(b) a game without a preset, its own On: state targets noop");
  Expect(dm::Choose(true, "all", 3, kPath, P(dm::kPlayerOff, true), kGta, &from).on(dm::kTextures) &&
             from == kPath,
         "(b) draw-memo.txt beats the game's Off");
  Expect(dm::Choose(false, "", 0, kPath, P(dm::kPlayerAutomatic, true), kHalo, &from) ==
                 dm::PresetFor(kHalo) &&
             from == dm::PresetName(kHalo),
         "(b) Halo: Reach on Automatic: its preset (fix 284)");
}

// (c) DrawMemoRefresh's choice and logging, in the tree's order (see CheckTree).
struct Refresh {
  dm::Settings settings;
  bool logged = false;
  const char* from_seen = nullptr;
  std::vector<std::string> lines;
  void Second(uint32_t title_id, const char* file) {
    dm::Settings next;
    const char* from = kDefault;
    const dm::PlayerSetting player = dm::LoadPlayer();
    if (file) {
      next = dm::Parse(file, std::strlen(file));
      from = kPath;
    } else if (const char* chosen = dm::PlayerSourceName(player)) {
      next = dm::PlayerPieces(player);
      from = chosen;
    } else if (const char* preset = dm::PresetName(title_id)) {
      next = dm::PresetFor(title_id);
      from = preset;
    }
    if (!logged || next != settings || from != from_seen) {
      from_seen = from;
      lines.push_back(dm::Describe(next, from, 0.0));
      settings = next;
      logged = true;
    }
  }
};
bool From(const std::string& line, const std::string& from) {
  return line.find("; from " + from + " at ") != std::string::npos;
}

void CheckLive() {
  dm::StorePlayer(dm::kPlayerAutomatic, false);
  Refresh r;
  r.Second(kGta, nullptr);
  r.Second(kGta, nullptr);
  Expect(r.lines.size() == 1 && From(r.lines[0], "the preset for title 545407F2 (fix 291)"),
         "(c) GTA IV on Automatic: its preset, one line");
  dm::StorePlayer(dm::kPlayerOff, true);  // the guide: the game's own Off
  r.Second(kGta, nullptr);
  Expect(r.lines.size() == 2 && r.settings.pieces == 0 &&
             From(r.lines[1], "the game's setting (Off)") &&
             r.lines[1].find("on: nothing;") != std::string::npos,
         "(c) Off chosen while GTA IV runs: logged, off");
  dm::StorePlayer(dm::kPlayerOn, true);
  r.Second(kGta, nullptr);
  Expect(r.lines.size() == 3 && r.settings.pieces == dm::kRecommendedPieces &&
             From(r.lines[2], "the game's setting (On, recommended parts)") &&
             r.lines[2].find("off: texture bindings (269);") != std::string::npos,
         "(c) On chosen: the same pieces as the preset, logged as a change of the source");
  r.Second(kGta, "0\n");
  Expect(r.lines.size() == 4 && r.settings.pieces == 0 && From(r.lines[3], kPath),
         "(c) draw-memo.txt appears: it wins");
  r.Second(kGta, nullptr);
  Expect(r.lines.size() == 5 && From(r.lines[4], "the game's setting (On, recommended parts)"),
         "(c) the file deleted: the player's choice again");
  dm::StorePlayer(dm::kPlayerAutomatic, false);
  r.Second(kGta, nullptr);
  Expect(r.lines.size() == 6 && From(r.lines[5], "the preset for title 545407F2 (fix 291)"),
         "(c) back to Automatic: the preset again");
  dm::StorePlayer(dm::kPlayerOn, false);
  r.Second(kOther, nullptr);
  Expect(r.lines.size() == 7 && r.settings.pieces == dm::kRecommendedPieces &&
             From(r.lines[6], "the general setting (On, recommended parts)"),
         "(c) another game with the general On");
  dm::StorePlayer(dm::kPlayerAutomatic, false);
  r.Second(kOther, nullptr);
  Expect(r.lines.size() == 8 && r.settings.pieces == 0 && From(r.lines[7], kDefault),
         "(c) another game on Automatic: off");
}

std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(d) " + what + ": missing or out of order: " + p);
      return;
    }
    at = next + p.size();
  }
}
bool Has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

const char* const kLabel = "Draw shortcuts";
const char* const kAbout =
    "The video thread reuses its work from the previous draw while nothing has changed. It can "
    "give a few more frames in busy games (GTA IV: about 3 more at 2x). Automatic: on for the "
    "games it was tested with, off for the others. If a game shows flickering or missing "
    "objects, switch it off.";
const char* const kBrief = "Reuses video work between draws for a few more frames.";
const char* const kOn = "On (recommended parts)";

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!vk.empty(), "(d) the tree's vulkan_command_processor.cc");
  InOrder(Body(vk, "void VulkanCommandProcessor::DrawMemoRefresh() {"),
          {"const char* from = \"the default (no file)\";",
           "const dm::PlayerSetting player = dm::LoadPlayer();  // fix 292",
           "if (FILE* file = std::fopen(path, \"rb\")) {", "next = dm::Parse(text, got);",
           "from = path;", "} else if (const char* chosen = dm::PlayerSourceName(player)) {",
           "next = dm::PlayerPieces(player);", "from = chosen;",
           "} else if (const char* preset = dm::PresetName(title_id)) {",
           "next = dm::PresetFor(title_id);", "from = preset;",
           "if (!draw_memo_logged_ || next != draw_memo_settings_ || from != draw_memo_from) {",
           "dm::Describe(next, from, at_s)", "DrawMemoReset();"},
          "the draw memo: the file, then the player's choice, then the title's preset");

  const std::string launcher = ReadText("src/launcher.cpp");
  const std::string header = ReadText("include/xbox360ps5/launcher.hpp");
  const std::string groups = ReadText("include/xbox360ps5/option_groups.hpp");
  Expect(!launcher.empty() && !header.empty() && !groups.empty(), "(d) the launcher's files");
  Expect(Has(header, "  int draw_memo = 0;") && Has(header, "  int draw_memo_own = 0;"),
         "(d) Settings: draw_memo (Automatic by default) and draw_memo_own");
  InOrder(launcher,
          {"{\"draw_memo\", &S::draw_memo, 1, W::live, 0, true, \"Draw shortcuts\",",
           std::string("\"") + kAbout + "\",",
           "{\"Automatic\", \"Off||plural\", \"On (recommended parts)\"}},"},
          "the option: Emulation (advanced), live, Automatic recommended, per game, its texts");
  InOrder(Body(launcher, "void Settings::Load() {"),
          {"else if (key == \"draw_memo\" && (value < 0 || value > 2)) {}"},
          "Load: an unknown value stays Automatic");
  InOrder(Body(launcher, "void Settings::Apply() const {"),
          {"xbox360ps5::draw_memo::StorePlayer(draw_memo, draw_memo_own != 0);  // fix 292"},
          "Apply stores the choice for the GPU thread");
  InOrder(Body(launcher, "Settings ForGame(const Settings& general"),
          {"auto effective = WithOverrides(WithOverrides(general, GamePreset(title_id)), own);",
           "effective.draw_memo_own =",
           "own.count(\"draw_memo\") || GamePreset(title_id).count(\"draw_memo\") ? 1 : 0;"},
          "ForGame marks the game's own value");
  Expect(Has(launcher, "#include \"xbox360ps5/draw_memo.hpp\""), "(d) launcher.cpp includes draw_memo.hpp");
  Expect(Has(groups, "{\"draw_memo\", Group::emulation, nullptr, nullptr},  // fix 292"),
         "(d) option_groups: the Emulation (advanced) group");
  Expect(Has(groups, "{kShadersThreads, \"threaded_driver\"},\n    {kShadersThreads, \"draw_memo\"},"),
         "(d) option_groups: the row in Shaders and threads, after the video driver's thread");
  Expect(Has(groups, std::string("{\"draw_memo\", \"") + kBrief + "\"},"),
         "(d) option_groups: the brief");
}

std::string Escaped(const char* text) {
  std::string out;
  for (const char* c = text; *c; ++c) out += *c == ' ' ? std::string("\\s") : std::string(1, *c);
  return out;
}
std::string Value(const std::string& file, const char* key) {
  const std::string k = "\n" + Escaped(key) + " = ";
  const size_t at = file.find(k);
  if (at == std::string::npos) return std::string();
  const size_t end = file.find('\n', at + 1);
  return file.substr(at + k.size(), end == std::string::npos ? std::string::npos : end - at - k.size());
}

void CheckLanguages(const std::string& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  for (const char* lang : kLangs) {
    const std::string file = "\n" + ReadText(folder + "/" + lang + ".txt");
    for (const char* key : {kLabel, kAbout, kBrief, kOn})
      Expect(!Value(file, key).empty(),
             std::string("(e) language ") + lang + " translates \"" + std::string(key).substr(0, 40) + "\"");
  }
  const std::string pl = "\n" + ReadText(folder + "/pl.txt");
  Expect(Value(pl, kLabel) == Escaped("Skróty rysowania"), "(e) Polish label: Skróty rysowania");
  Expect(Value(pl, kOn) == Escaped("Włączone (zalecane części)"),
         "(e) Polish choice: Włączone (zalecane części)");
  Expect(Value(pl, "Automatic") == "Automatycznie" && Value(pl, "Off||plural") == "Wyłączone",
         "(e) Polish: Automatycznie, Wyłączone");
}
#endif

#if HAVE_FIX292B
namespace og = xbox360ps5::option_groups;

// (f) The guide's list as canary_game_main.cpp lays it out: top 304 + the tab bar (64), bottom 778,
// kGuideRows (6) slots of 63; a few other tops too, so the rule does not hang on one layout.
void CheckBanner() {
  bool last_covered_before = false;
  for (float list_top : {368.0f, 340.0f, 380.0f, 398.0f}) {
    const float bottom = 778.0f;
    for (int slot = 0; slot < 6; ++slot) {
      const float focus_top = list_top + slot * 63.0f, focus_bottom = focus_top + 62.0f;
      const float b = og::ChangedBannerBottom(list_top, bottom, true, focus_top, focus_bottom);
      const float t = b - og::kChangedHeight;
      char what[96];
      std::snprintf(what, sizeof(what), "(f) list top %.0f, focused slot %d", list_top, slot + 1);
      Expect(!(t < focus_bottom && b > focus_top), std::string(what) + ": the banner leaves the row visible");
      Expect(t >= list_top && b <= bottom, std::string(what) + ": the banner stays inside the list");
      const bool under_old = focus_bottom > bottom - 70.0f && focus_top < bottom - 10.0f;
      if (under_old && list_top == 368.0f && slot == 5) last_covered_before = true;
      Expect(under_old ? b == list_top + 70.0f : b == bottom - 10.0f,
             std::string(what) + ": at the bottom as before, at the top only when the row is there");
      Expect(og::ChangedBannerBottom(list_top, bottom, false, focus_top, focus_bottom) == bottom - 10.0f,
             std::string(what) + ": no focused row (tab bar): at the bottom");
    }
  }
  Expect(last_covered_before, "(f) control: the old place covered the guide's last row (as on the console)");

  const std::string main = ReadText("src/canary_game_main.cpp");
  Expect(!main.empty(), "(f) the tree's canary_game_main.cpp");
  InOrder(main,
          {"state_.group_changed = xbox360ps5::option_groups::ChangedLeft(state_.group_changed, frame_time);",
           "const bool focus_listed = row_focus && state_.row >= first_row && state_.row < last_row;",
           "const float banner_bottom = xbox360ps5::option_groups::ChangedBannerBottom(",
           "list_top, bottom, focus_listed, focus_target, focus_target + 62);",
           "list->AddRectFilled(at(left + 24, banner_bottom - 60), at(right - 24, banner_bottom),",
           "list->AddRect(at(left + 24, banner_bottom - 60), at(right - 24, banner_bottom),",
           "at(left + 46, banner_bottom - 49)", "at(left + 78, banner_bottom - 47)"},
          "the banner placed by ChangedBannerBottom from the focused row");
  Expect(main.find("bottom - 70") == std::string::npos, "(f) no banner left at the old fixed place");
  InOrder(main, {"const float focus_target = list_top + std::max(0, state_.row - first_row) * 63.0f;",
                 "ChangedBannerBottom("},
          "the focused row's place is worked out before the banner");
}

// (g) The guide's per-game change: the value and the "game's own" mark set in place, then Apply.
struct GuideSettings {
  int draw_memo = dm::kPlayerAutomatic;
  int draw_memo_own = 0;  // ForGame at the game's start: no own value yet
  void Apply() const { dm::StorePlayer(draw_memo, draw_memo_own != 0); }
};
void CheckGuideOwn() {
  for (bool marked : {true, false}) {
    GuideSettings settings;
    settings.Apply();
    Refresh r;
    r.Second(0x545407F2, nullptr);
    settings.draw_memo = dm::kPlayerOff;  // Cross on "Draw shortcuts", kept for the game
    if (marked) settings.draw_memo_own = 1;  // fix 292b
    settings.Apply();
    r.Second(0x545407F2, nullptr);
    const bool game = r.lines.size() == 2 && From(r.lines[1], "the game's setting (Off)");
    const bool general = r.lines.size() == 2 && From(r.lines[1], "the general setting (Off)");
    if (marked)
      Expect(game && r.settings.pieces == 0, "(g) the game's Off from the guide: \"from the game's setting (Off)\"");
    else
      Expect(general, "(g) control: without the mark the line says the general setting (the console's line)");
  }
  dm::StorePlayer(dm::kPlayerAutomatic, false);

  const std::string main = ReadText("src/canary_game_main.cpp");
  const size_t from = main.find("case GuideAction::option: {");
  const size_t to = main.find("case GuideAction::capture:", from == std::string::npos ? 0 : from);
  const std::string option =
      from == std::string::npos || to == std::string::npos ? std::string() : main.substr(from, to - from);
  InOrder(option,
          {"int& value = settings.*option.field;", "if (for_game) {", "overrides[option.key] = value;",
           "xbox360ps5::SaveGameOverrides(settings_title, overrides);",
           "if (option.field == &xbox360ps5::Settings::draw_memo) settings.draw_memo_own = 1;",
           "} else {", "global.*option.field = value;"},
          "the guide marks a game's own draw memo choice before Apply");
  InOrder(main, {"case GuideAction::option: {", "if (changed) {", "settings.Apply();"},
          "the guide applies the change at once");
}
#endif

}  // namespace

int main(int argc, char** argv) {
#if HAVE_FIX292
  CheckChoices();
  CheckPrecedence();
  CheckLive();
  CheckTree();
  if (argc > 1) CheckLanguages(argv[1]);
#if HAVE_FIX292B
  CheckBanner();
  CheckGuideOwn();
#else
  if (ReadText("SOURCES.json").find("292b-") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 292b but its banner rule is missing\n");
    return 1;
  }
#endif
  if (failures) {
    std::printf("check-draw-memo-option: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: draw memo player option (fix 292%s)\n", HAVE_FIX292B ? ", 292b" : "");
  return 0;
#else
  (void)argc;
  (void)argv;
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("292-draw-memo-option") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 292 but its option is missing\n");
    return 1;
  }
  std::printf("check-draw-memo-option: fix 292 left out, nothing to check\n");
  return 0;
#endif
}
