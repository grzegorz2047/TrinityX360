// SPDX-License-Identifier: MIT
// Fix 232: the FPS overlay's resolution line ("Render 1280x720 x2 -> 2560x1440 | Output
// 3840x2160@59.94"), checked on the assembled tree:
//  (a) xbox360ps5/resolution_line.hpp's Format: 2x with the scaled swap picture, 1x without the
//      arrow, a swap picture that is not scaled at 2x, a 1x picture of another size, odd sizes, a
//      missing display mode (no "| Output"), a mode without a refresh, refresh texts (59.94, 60,
//      119.88, 59.9, 50), no line before the first swap, translated words, a scale of 0, and a
//      buffer too small (cut, never past its end);
//  (b) the packed state and the overlay's Cache: the values round-trip, NoteSwap/NoteDisplay keep
//      the newest values, Stale() says true only when the sizes, the scale or the language changed,
//      and the line is formatted only then;
//  (c) the wiring: IssueSwap notes the front buffer and swap texture sizes after RequestSwapTexture
//      found a texture; CreateDisplaySurface notes the chosen mode once the surface was made; the
//      overlay draws the line under the two FPS lines only while "Show FPS in game" is on, looks
//      the words up (Tr("Render"), Tr("Output")) only when the line is stale, and grows its box;
//  (d) with the language folder as argument: each of the 16 language files has both words.
// A tree without fix 232 (assemble.py --skip-fix 232) has no resolution_line.hpp: nothing to check,
// unless its SOURCES.json lists fix 232 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/resolution_line.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"tools/source-1.0.2/fixes/232-fps-resolution-line.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 232 as applied, but the tree has no xbox360ps5/resolution_line.hpp\n");
    return 1;
  }
  std::printf("skip check-fps-resolution (fix 232 left out of this tree)\n");
  return 0;
}
#else
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/resolution_line.hpp"

namespace {
namespace fs = std::filesystem;
namespace rl = xbox360ps5::resolution_line;

int failures = 0;
void Expect(bool cond, const std::string& what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  std::string raw = s.str(), out;
  out.reserve(raw.size());
  for (char c : raw)
    if (c != '\r') out += c;
  return out;
}
bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

rl::Values Make(uint32_t gw, uint32_t gh, uint32_t sw, uint32_t sh, uint32_t scale, uint32_t dw = 0,
                uint32_t dh = 0, uint32_t mhz = 0) {
  rl::Values v;
  v.guest_width = gw; v.guest_height = gh; v.swap_width = sw; v.swap_height = sh; v.scale = scale;
  v.display_width = dw; v.display_height = dh; v.display_millihz = mhz;
  return v;
}
std::string Line(const rl::Values& v, const char* render = "Render", const char* output = "Output") {
  char text[160];
  const size_t n = rl::Format(text, sizeof(text), v, render, output);
  Expect(n == std::strlen(text), std::string("(a) the length Format returns is the text's: ") + text);
  return text;
}
void ExpectLine(const rl::Values& v, const std::string& want, const char* render = "Render",
                const char* output = "Output") {
  const std::string got = Line(v, render, output);
  Expect(got == want, "(a) \"" + got + "\" should be \"" + want + "\"");
}

void CheckFormat() {
  // The example: a 720p game at 2x on the 4K mode.
  ExpectLine(Make(1280, 720, 2560, 1440, 2, 3840, 2160, 59940),
             "Render 1280x720 x2 -> 2560x1440 | Output 3840x2160@59.94");
  // 1x: no arrow while the swap picture is the front buffer.
  ExpectLine(Make(1280, 720, 1280, 720, 1, 1920, 1080, 60000), "Render 1280x720 x1 | Output 1920x1080@60");
  // 2x, but the front buffer is no scaled resolve: the arrow says the picture stayed 1x.
  ExpectLine(Make(1280, 720, 1280, 720, 2, 3840, 2160, 59940),
             "Render 1280x720 x2 -> 1280x720 | Output 3840x2160@59.94");
  // 1x with a swap texture of another size (a smaller texture than the packet's front buffer).
  ExpectLine(Make(1280, 720, 1024, 576, 1, 3840, 2160, 59940),
             "Render 1280x720 x1 -> 1024x576 | Output 3840x2160@59.94");
  // Odd sizes (sub-HD games), at 2x and 1x, and the 119.88 Hz mode.
  ExpectLine(Make(1152, 640, 2304, 1280, 2, 3840, 2160, 119880),
             "Render 1152x640 x2 -> 2304x1280 | Output 3840x2160@119.88");
  ExpectLine(Make(1263, 711, 1263, 711, 1, 2560, 1440, 59940), "Render 1263x711 x1 | Output 2560x1440@59.94");
  ExpectLine(Make(640, 480, 1280, 960, 2), "Render 640x480 x2 -> 1280x960");
  // No display mode (off the PS5, or before the surface): no "| Output".
  ExpectLine(Make(1280, 720, 2560, 1440, 2), "Render 1280x720 x2 -> 2560x1440");
  ExpectLine(Make(1280, 720, 2560, 1440, 2, 3840, 0, 59940), "Render 1280x720 x2 -> 2560x1440");
  // A mode without a refresh: the size alone.
  ExpectLine(Make(1280, 720, 1280, 720, 1, 3840, 2160, 0), "Render 1280x720 x1 | Output 3840x2160");
  // Refresh texts, cut like fix 146c's log.
  ExpectLine(Make(1280, 720, 1280, 720, 1, 1920, 1080, 59900), "Render 1280x720 x1 | Output 1920x1080@59.9");
  ExpectLine(Make(1280, 720, 1280, 720, 1, 1920, 1080, 50000), "Render 1280x720 x1 | Output 1920x1080@50");
  ExpectLine(Make(1280, 720, 1280, 720, 1, 1920, 1080, 59999), "Render 1280x720 x1 | Output 1920x1080@59.99");
  ExpectLine(Make(1280, 720, 1280, 720, 1, 1920, 1080, 23976), "Render 1280x720 x1 | Output 1920x1080@23.97");
  // No swap yet: no line at all.
  ExpectLine(Make(0, 0, 0, 0, 2, 3840, 2160, 59940), "");
  ExpectLine(Make(1280, 0, 2560, 1440, 2, 3840, 2160, 59940), "");
  // The swap texture unknown: no arrow.
  ExpectLine(Make(1280, 720, 0, 0, 2, 3840, 2160, 59940), "Render 1280x720 x2 | Output 3840x2160@59.94");
  // A scale of 0 is read as 1x (Unpack); Format shows what it gets.
  Expect(rl::Unpack(rl::Pack4(1280, 720, 1280, 720), 0, 0).scale == 1, "(a) Unpack reads scale 0 as 1x");
  // Translated words (UTF-8), as Tr gives them in Polish.
  ExpectLine(Make(1280, 720, 2560, 1440, 2, 3840, 2160, 59940),
             "Renderowanie 1280x720 x2 -> 2560x1440 | Wyj\xc5\x9b" "cie 3840x2160@59.94", "Renderowanie",
             "Wyj\xc5\x9b" "cie");
  ExpectLine(Make(1280, 720, 1280, 720, 1), "Render 1280x720 x1", "Render", nullptr);
  // A buffer too small: cut, terminated, never written past its end.
  char small[16];
  std::memset(small, 'Z', sizeof(small));
  const size_t n = rl::Format(small, 10, Make(1280, 720, 2560, 1440, 2, 3840, 2160, 59940), "Render", "Output");
  Expect(n == 9 && std::strcmp(small, "Render 12") == 0 && small[10] == 'Z',
         "(a) a 10-byte buffer gets \"Render 12\" and nothing past it");
  std::memset(small, 'Z', sizeof(small));
  const size_t cut = rl::Format(small, 40, Make(1280, 720, 2560, 1440, 2, 3840, 2160, 59940), "Render", "Output");
  Expect(cut == std::strlen(small) && cut == 39, "(a) a 40-byte buffer is cut at 39 characters");
  char one[1] = {'Z'};
  Expect(rl::Format(one, 1, Make(1280, 720, 2560, 1440, 2), "Render", "Output") == 0 && one[0] == '\0',
         "(a) a 1-byte buffer gets an empty text");
  Expect(rl::Format(nullptr, 0, Make(1280, 720, 2560, 1440, 2), "Render", "Output") == 0,
         "(a) no buffer: nothing written");
}

void CheckState() {
  // Packing: 16 bits per size, the largest 2x surface (8192 * 2) fits.
  const uint64_t packed = rl::Pack4(16384, 8192, 1280, 720);
  Expect(rl::Part(packed, 0) == 16384 && rl::Part(packed, 1) == 8192 && rl::Part(packed, 2) == 1280 &&
             rl::Part(packed, 3) == 720,
         "(b) Pack4/Part round-trip");
  rl::State s;
  rl::Values v = rl::Unpack(s.swap.load(), s.display.load(), 1);
  Expect(v.guest_width == 0 && v.display_width == 0, "(b) a new state has no sizes");
  rl::NoteSwap(s, 1280, 720, 2560, 1440);
  rl::NoteDisplay(s, 3840, 2160, 59940);
  v = rl::Unpack(s.swap.load(), s.display.load(), 2);
  Expect(v.guest_width == 1280 && v.guest_height == 720 && v.swap_width == 2560 && v.swap_height == 1440 &&
             v.display_width == 3840 && v.display_height == 2160 && v.display_millihz == 59940 && v.scale == 2,
         "(b) NoteSwap and NoteDisplay are read back by Unpack");
  rl::NoteSwap(s, 1280, 720, 2560, 1440);  // the same: stays
  rl::NoteDisplay(s, 3840, 2160, 119880);
  v = rl::Unpack(s.swap.load(), s.display.load(), 2);
  Expect(v.display_millihz == 119880, "(b) a new display mode replaces the old one");

  rl::Cache cache;
  Expect(cache.empty() && cache.text()[0] == '\0', "(b) a new Cache shows nothing");
  rl::State fresh;
  Expect(cache.Stale(fresh, 1, 1), "(b) the first look is stale");
  cache.Update("Render", "Output");
  Expect(cache.empty() && cache.formats() == 1, "(b) no swap yet: no line");
  Expect(!cache.Stale(fresh, 1, 1), "(b) nothing changed: not stale");
  rl::NoteSwap(fresh, 1280, 720, 2560, 1440);
  Expect(cache.Stale(fresh, 2, 1), "(b) the first swap makes it stale");
  cache.Update("Render", "Output");
  Expect(std::string(cache.text()) == "Render 1280x720 x2 -> 2560x1440" && cache.length() == 31,
         "(b) the line after the first swap");
  for (int frame = 0; frame < 100; ++frame) {
    rl::NoteSwap(fresh, 1280, 720, 2560, 1440);
    if (cache.Stale(fresh, 2, 1)) cache.Update("Render", "Output");
  }
  Expect(cache.formats() == 2, "(b) 100 frames with the same sizes format nothing again");
  rl::NoteDisplay(fresh, 3840, 2160, 59940);
  Expect(cache.Stale(fresh, 2, 1), "(b) a display mode makes it stale");
  cache.Update("Render", "Output");
  Expect(std::string(cache.text()) == "Render 1280x720 x2 -> 2560x1440 | Output 3840x2160@59.94",
         "(b) the line with the display mode");
  rl::NoteSwap(fresh, 1152, 640, 2304, 1280);
  Expect(cache.Stale(fresh, 2, 1), "(b) a new front buffer size makes it stale");
  cache.Update("Render", "Output");
  Expect(Has(cache.text(), "Render 1152x640 x2 -> 2304x1280"), "(b) the new size is shown");
  Expect(cache.Stale(fresh, 1, 1), "(b) a scale change makes it stale");
  cache.Update("Render", "Output");
  Expect(Has(cache.text(), " x1 -> 2304x1280"), "(b) the new scale is shown");
  Expect(cache.Stale(fresh, 1, 11), "(b) a language change makes it stale");
  cache.Update("Renderowanie", "Wyj\xc5\x9b" "cie");
  Expect(Has(cache.text(), "Renderowanie 1152x640") && Has(cache.text(), "| Wyj\xc5\x9b" "cie 3840x2160"),
         "(b) the words of the new language");
  Expect(!cache.Stale(fresh, 1, 11) && cache.formats() == 6, "(b) formatted once per change, 6 in all");
}

size_t Find(const std::string& text, const std::string& needle, size_t from = 0) {
  return text.find(needle, from);
}

void CheckWiring() {
  const std::string cp = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vp = Read("platform/ps5/vulkan_platform.cpp");
  const std::string gm = Read("src/canary_game_main.cpp");
  Expect(!cp.empty() && !vp.empty() && !gm.empty(), "(c) the three wired files are read (run from the tree's root)");

  // IssueSwap: after RequestSwapTexture and its null check, before the effects and the refresh.
  Expect(Has(cp, "#include \"xbox360ps5/resolution_line.hpp\"  // fix 232\n"), "(c) vulkan_command_processor.cc includes the header");
  const size_t swap = Find(cp, "void VulkanCommandProcessor::IssueSwap(");
  const size_t request = Find(cp, "texture_cache_->RequestSwapTexture(", swap);
  const size_t null_check = Find(cp, "if (swap_texture_view == VK_NULL_HANDLE) {\n    return;\n  }\n", request);
  const size_t note = Find(cp, "xbox360ps5::resolution_line::NoteSwap(frontbuffer_width, frontbuffer_height,\n"
                               "                                        frontbuffer_width_scaled,\n"
                               "                                        frontbuffer_height_scaled);", swap);
  const size_t refresh = Find(cp, "presenter->RefreshGuestOutput(", swap);
  Expect(swap != std::string::npos && request != std::string::npos && null_check != std::string::npos &&
             note != std::string::npos && request < null_check && null_check < note && note < refresh,
         "(c) IssueSwap notes the guest and swap texture sizes once a swap texture was found");
  Expect(cp.find("resolution_line::NoteSwap(") == cp.rfind("resolution_line::NoteSwap("),
         "(c) one NoteSwap call in the command processor");

  // CreateDisplaySurface: the chosen mode, once the surface exists.
  Expect(Has(vp, "#include \"xbox360ps5/resolution_line.hpp\"  // fix 232\n"), "(c) vulkan_platform.cpp includes the header");
  const size_t made = Find(vp, "surface_ = created_surface;");
  const size_t chosen = Find(vp, "refresh_ = chosen_refresh;", made);
  const size_t display = Find(vp, "xbox360ps5::resolution_line::NoteDisplay(extent_.width, extent_.height, chosen_refresh);", made);
  const size_t failed = Find(vp, "error_ = \"display surface creation failed: \"");
  Expect(made != std::string::npos && chosen != std::string::npos && display != std::string::npos &&
             failed < made && chosen < display,
         "(c) CreateDisplaySurface notes the chosen mode after the surface was made");

  // The overlay.
  Expect(Has(gm, "#include \"xbox360ps5/resolution_scale.hpp\"  // fix 117\n"
                 "#include \"xbox360ps5/resolution_line.hpp\"  // fix 232: the FPS overlay's resolution line\n"),
         "(c) canary_game_main.cpp includes the header");
  Expect(Has(gm, "  ps5x360::overlay::Rates output_rates_;\n  xbox360ps5::resolution_line::Cache resolution_line_;  // fix 232\n"),
         "(c) FpsOverlay keeps a Cache");
  const size_t draw = Find(gm, "class FpsOverlay final");
  const size_t shown = Find(gm, "    if(!shown_) return;\n", draw);
  const size_t stale = Find(gm, "if (resolution_line_.Stale(xbox360ps5::resolution_line::state,\n"
                                "                               xbox360ps5::resolution_scale::counters.scale.load(std::memory_order_relaxed),\n"
                                "                               xbox360ps5::ui_language.load(std::memory_order_relaxed)))\n"
                                "      resolution_line_.Update(Tr(\"Render\"), Tr(\"Output\"));\n", draw);
  const size_t box = Find(gm, "ImVec2(24 * scale + width, (resolution_shown ? 122 : 94) * scale)", draw);
  const size_t width = Find(gm, "const float width = std::max(std::max(game_size.x, output_size.x), resolution_size.x) + 24 * scale;", draw);
  const size_t output_line = Find(gm, "ImVec2(36 * scale, 65 * scale), IM_COL32(220, 230, 240, 255), output_text);\n", draw);
  const size_t line = Find(gm, "    if (resolution_shown)  // fix 232\n"
                               "      list->AddText(ImGui::GetFont(), 22 * scale, ImVec2(36 * scale, 93 * scale), "
                               "IM_COL32(190, 205, 225, 255), resolution_line_.text());\n", draw);
  Expect(draw != std::string::npos && shown != std::string::npos && stale != std::string::npos && shown < stale,
         "(c) the line is looked at only when \"Show FPS in game\" is on, the words only when stale");
  Expect(width != std::string::npos && box != std::string::npos && stale < width && width < box,
         "(c) the box is as wide as the widest line and grows by one line");
  Expect(output_line != std::string::npos && line != std::string::npos && output_line < line,
         "(c) the resolution line is drawn under the output line");
  Expect(gm.find("resolution_line_.Update(") == gm.rfind("resolution_line_.Update("),
         "(c) one Update call (no lookups per frame elsewhere)");
}

void CheckLanguages(const fs::path& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  for (const char* lang : kLangs) {
    const std::string text = "\n" + Read(folder / (std::string(lang) + ".txt"));
    Expect(text.size() > 1 && Has(text, "\nRender = ") && Has(text, "\nOutput = "),
           std::string("(d) language ") + lang + " has Render and Output");
  }
  const std::string pl = "\n" + Read(folder / "pl.txt");
  Expect(Has(pl, "\nRender = Renderowanie\n") && Has(pl, "\nOutput = Wyj\xc5\x9b" "cie\n"),
         "(d) Polish: Renderowanie, Wyjscie");
  const std::string en = "\n" + Read(folder / "en.txt");
  Expect(Has(en, "\nRender = Render\n") && Has(en, "\nOutput = Output\n"), "(d) English keeps the words");
}

}  // namespace

int main(int argc, char** argv) {
  CheckFormat();
  CheckState();
  CheckWiring();
  if (argc > 1) CheckLanguages(argv[1]);
  if (failures) {
    std::printf("check-fps-resolution: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-fps-resolution: ok\n");
  return 0;
}
#endif
