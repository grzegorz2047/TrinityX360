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
//      and the line is formatted only then; the cached width is measured again only after a new
//      text or at another font size;
//  (c) the wiring: IssueSwap notes the front buffer and swap texture sizes after RequestSwapTexture
//      found a texture; CreateDisplaySurface notes the chosen mode once the surface was made; the
//      overlay looks at the line only while "Show FPS in game" is on, looks the words up
//      (Tr("Render"), Tr("Output")) only when it is stale, before the panels draw, grows its box to
//      FpsBoxBottom, draws the line under the two FPS lines, and moves the motion panel and the
//      music keys panel down by LeftPanelDrop when they are at the top left;
//  (d) with the language folder as argument: each of the 16 language files has both words;
//  (e) the geometry: the FPS box (with and without the third line, or hidden) never overlaps the
//      panels at the top left (phone_qr_panel.hpp's kQrPanel moved by kQrPanelLeftShift: the motion
//      panel and the music keys panel), and MoveDrawnDown on a fake ImGui draw list moves the
//      panel's vertices and the clips it pushed, and nothing drawn before it.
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
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <vector>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/phone_qr_panel.hpp"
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

  // The width is kept with the text: measured after a new text or at another size only.
  int measured = 0;
  const auto measure = [&](const char* text) {
    ++measured;
    return 11.0f * float(std::strlen(text));
  };
  const float wide = cache.Width(22, measure);
  Expect(measured == 1 && wide == 11.0f * float(cache.length()), "(b) the first Width measures the text");
  for (int frame = 0; frame < 100; ++frame) cache.Width(22, measure);
  Expect(measured == 1 && cache.measures() == 1, "(b) 100 frames with the same text measure nothing again");
  cache.Width(44, measure);
  Expect(measured == 2, "(b) another font size (a 4K screen) measures again");
  rl::NoteSwap(fresh, 1280, 720, 2560, 1440);
  if (cache.Stale(fresh, 1, 11)) cache.Update("Renderowanie", "Wyj\xc5\x9b" "cie");
  Expect(cache.Width(44, measure) == 11.0f * float(cache.length()) && measured == 3,
         "(b) a new text is measured again");
  rl::Cache none;
  rl::State nothing;
  if (none.Stale(nothing, 1, 1)) none.Update("Render", "Output");
  Expect(none.Width(22, measure) == 0 && measured == 3, "(b) an empty line has no width and is not measured");
}

// (e) A fake ImGui draw list: ImVector-like buffers, and PushClipRect/PopClipRect that add, reuse
// or merge commands the way ImDrawList::_OnChangedClipRect does.
struct FakeVec2 { float x = 0, y = 0; };
struct FakeVec4 { float x = 0, y = 0, z = 0, w = 0; };
bool Same(const FakeVec4& a, const FakeVec4& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }
struct FakeVert { FakeVec2 pos; };
struct FakeCmd { FakeVec4 ClipRect; int ElemCount = 0; };
template <class T>
struct FakeVector {
  std::vector<T> items;
  int Size = 0;
  T& operator[](int n) { return items[size_t(n)]; }
  const T& operator[](int n) const { return items[size_t(n)]; }
  void push_back(const T& value) { items.push_back(value); Size = int(items.size()); }
  void pop_back() { items.pop_back(); Size = int(items.size()); }
  T& back() { return items.back(); }
};
struct FakeDrawList {
  FakeVector<FakeVert> VtxBuffer;
  FakeVector<FakeCmd> CmdBuffer;
  std::vector<FakeVec4> clips;
  explicit FakeDrawList(FakeVec4 screen) {
    clips.push_back(screen);
    CmdBuffer.push_back(FakeCmd{screen, 0});
  }
  FakeVec2 GetClipRectMin() const { return {clips.back().x, clips.back().y}; }
  FakeVec2 GetClipRectMax() const { return {clips.back().z, clips.back().w}; }
  void ChangedClip() {
    FakeCmd& current = CmdBuffer.back();
    if (current.ElemCount && !Same(current.ClipRect, clips.back())) {
      CmdBuffer.push_back(FakeCmd{clips.back(), 0});
      return;
    }
    if (!current.ElemCount && CmdBuffer.Size > 1 && Same(CmdBuffer[CmdBuffer.Size - 2].ClipRect, clips.back())) {
      CmdBuffer.pop_back();
      return;
    }
    current.ClipRect = clips.back();
  }
  void PushClipRect(FakeVec4 clip) {
    const FakeVec4 outer = clips.back();
    clips.push_back({std::max(clip.x, outer.x), std::max(clip.y, outer.y), std::min(clip.z, outer.z),
                     std::min(clip.w, outer.w)});
    ChangedClip();
  }
  void PopClipRect() {
    clips.pop_back();
    ChangedClip();
  }
  void AddRect(float x1, float y1, float x2, float y2) {  // 4 vertices, 6 indices
    for (const FakeVec2 p : {FakeVec2{x1, y1}, FakeVec2{x2, y1}, FakeVec2{x2, y2}, FakeVec2{x1, y2}})
      VtxBuffer.push_back(FakeVert{p});
    CmdBuffer.back().ElemCount += 6;
  }
  float Top(int from, int to) const {
    float top = 1e9f;
    for (int n = from; n < to; ++n) top = std::min(top, VtxBuffer[n].pos.y);
    return top;
  }
  float Bottom(int from, int to) const {
    float bottom = -1e9f;
    for (int n = from; n < to; ++n) bottom = std::max(bottom, VtxBuffer[n].pos.y);
    return bottom;
  }
};

// Rectangles (x1, y1, x2, y2) that share more than an edge.
bool Overlap(const FakeVec4& a, const FakeVec4& b) { return a.x < b.z && b.x < a.z && a.y < b.w && b.y < a.w; }

void CheckGeometry() {
  namespace motion = xbox360ps5::motion;
  const auto& panel = motion::kQrPanel;
  const float left = panel.left + motion::kQrPanelLeftShift, right = panel.right + motion::kQrPanelLeftShift;
  Expect(left == 24 && right == 374 && panel.top == 100, "(e) the panels at the top left are x 24-374 from y 100");
  Expect(rl::FpsBoxBottom(false) == 94 && rl::FpsBoxBottom(true) == 122 && rl::kFpsBoxTop == 24,
         "(e) the FPS box is y 24-94, 24-122 with the resolution line");
  // The resolution line (22 units at y 93) needs the taller box.
  Expect(93 + 22 <= rl::FpsBoxBottom(true) && 93 + 22 > rl::FpsBoxBottom(false), "(e) the line needs the taller box");
  // The FPS box starts at x 24 like the panels, so only their heights can keep them apart. Both
  // panels at the top left use kQrPanel's top (the motion panel's box and DrawKeysPanel).
  for (const bool fps : {false, true}) {
    for (const bool line : {false, true}) {
      const bool line_shown = fps && line;
      const float drop = rl::LeftPanelDrop(panel.top, fps, line_shown);
      const float top = panel.top + drop;
      const std::string what = std::string("(e) FPS box ") + (fps ? "shown" : "hidden") +
                               (line ? ", with the resolution line" : ", two lines");
      if (fps) {
        const float box_bottom = rl::FpsBoxBottom(line_shown);
        Expect(top >= box_bottom + rl::kPanelGap, what + ": the panels at the top left start under it, with the gap");
        // The box from x 24, as wide as its widest line (any width), against the panel's box.
        for (const float box_width : {150.0f, 700.0f, 1500.0f})
          Expect(!Overlap({24, rl::kFpsBoxTop, 24 + box_width, box_bottom}, {left, top, right, panel.bottom + drop}),
                 what + ": the box and the panels do not overlap");
      }
      Expect(drop == (line_shown ? 28.0f : 0.0f), what + ": the panels move by " + (line_shown ? "28" : "0"));
    }
  }
  // The old placement overlapped: the box with the line ends below the unmoved panels' top.
  Expect(Overlap({24, rl::kFpsBoxTop, 700, rl::FpsBoxBottom(true)}, {left, panel.top, right, panel.bottom}),
         "(e) without the move the taller box would overlap the panels");
  // Moved down by 28, the keys panel (120 taller) still ends above the notices at the foot.
  Expect(panel.bottom + 120 + rl::LeftPanelDrop(panel.top, true, true) < 1000,
         "(e) the moved keys panel ends above the notices at y 1000");

  // MoveDrawnDown on a fake list at 4K (scale 2): something drawn before the mark (the hint at the
  // foot of the screen), then the panel: its box, a text, the skeleton in a pushed clip, an empty
  // clip (merged away), and a last text after the pops.
  const float scale = 2, screen_w = 3840, screen_h = 2160;
  const FakeVec4 screen{0, 0, screen_w, screen_h};
  FakeDrawList list(screen);
  list.AddRect(800 * scale, 900 * scale, 1100 * scale, 980 * scale);  // DrawEmergencyHint
  const rl::DrawMark mark = rl::MarkDrawList(list);
  Expect(mark.vertices == 4 && mark.command == 0 && mark.clip[3] == screen_h, "(e) the mark keeps the list's place and clip");
  list.AddRect(left * scale, panel.top * scale, right * scale, panel.bottom * scale);
  list.AddRect(44 * scale, 115 * scale, 300 * scale, 135 * scale);
  list.PushClipRect({left * scale, 185 * scale, right * scale, 640 * scale});
  list.AddRect(100 * scale, 200 * scale, 200 * scale, 630 * scale);
  list.PopClipRect();
  list.PushClipRect({250 * scale, 185 * scale, 360 * scale, 500 * scale});
  list.PopClipRect();
  list.AddRect(44 * scale, 600 * scale, 300 * scale, 620 * scale);
  Expect(list.CmdBuffer.Size == 3, "(e) the fake list has the screen, the skeleton's clip and the screen again");
  const float drop = rl::LeftPanelDrop(panel.top, true, true);
  rl::MoveDrawnDown(list, mark, drop * scale);
  Expect(list.Top(0, 4) == 900 * scale && list.Bottom(0, 4) == 980 * scale, "(e) what was drawn before the mark stays");
  Expect(list.Top(4, list.VtxBuffer.Size) == (panel.top + drop) * scale &&
             list.Bottom(4, list.VtxBuffer.Size) == (panel.bottom + drop) * scale,
         "(e) the panel's vertices move down by the drop");
  Expect(list.Top(4, list.VtxBuffer.Size) >= (rl::FpsBoxBottom(true) + rl::kPanelGap) * scale,
         "(e) the moved panel starts under the box with the resolution line");
  Expect(Same(list.CmdBuffer[0].ClipRect, screen) && Same(list.CmdBuffer[2].ClipRect, screen),
         "(e) the screen's clip is not moved");
  Expect(Same(list.CmdBuffer[1].ClipRect, FakeVec4{left * scale, (185 + drop) * scale, right * scale, (640 + drop) * scale}),
         "(e) the skeleton's clip moves with it");
  // A clip set on the list's first, empty command (the panel first in the list) moves too.
  FakeDrawList empty(screen);
  const rl::DrawMark first = rl::MarkDrawList(empty);
  empty.PushClipRect({left * scale, 185 * scale, right * scale, 640 * scale});
  empty.AddRect(100 * scale, 200 * scale, 200 * scale, 630 * scale);
  empty.PopClipRect();
  rl::MoveDrawnDown(empty, first, drop * scale);
  Expect(empty.CmdBuffer.Size == 2 && empty.CmdBuffer[0].ClipRect.y == (185 + drop) * scale &&
             Same(empty.CmdBuffer[1].ClipRect, screen) && empty.Top(0, 4) == (200 + drop) * scale,
         "(e) a clip set on the list's first, empty command moves with the panel");
  // With two lines nothing moves.
  FakeDrawList still(screen);
  const rl::DrawMark plain = rl::MarkDrawList(still);
  still.AddRect(left * scale, panel.top * scale, right * scale, panel.bottom * scale);
  still.PushClipRect({left * scale, 185 * scale, right * scale, 640 * scale});
  still.AddRect(100 * scale, 200 * scale, 200 * scale, 630 * scale);
  still.PopClipRect();
  rl::MoveDrawnDown(still, plain, rl::LeftPanelDrop(panel.top, true, false) * scale);
  Expect(still.Top(0, 8) == panel.top * scale && still.CmdBuffer[1].ClipRect.y == 185 * scale,
         "(e) with two lines the panel stays at y 100");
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
  const size_t on_draw = Find(gm, "  void OnDraw(ImGuiIO& io) override {\n    namespace rl = xbox360ps5::resolution_line;\n", draw);
  const size_t shown = Find(gm, "    if(!shown_) return;\n", draw);
  const size_t stale = Find(gm, "    if (shown_ && resolution_line_.Stale(rl::state,\n"
                                "                                         xbox360ps5::resolution_scale::counters.scale.load(std::memory_order_relaxed),\n"
                                "                                         xbox360ps5::ui_language.load(std::memory_order_relaxed)))\n"
                                "      resolution_line_.Update(Tr(\"Render\"), Tr(\"Output\"));\n"
                                "    const bool resolution_shown = shown_ && !resolution_line_.empty();\n"
                                "    const float left_drop = rl::LeftPanelDrop(xbox360ps5::motion::kQrPanel.top, shown_ != 0, resolution_shown);\n", draw);
  const size_t keys = Find(gm, "        ImDrawList* keys_list = ImGui::GetForegroundDrawList();\n"
                               "        const rl::DrawMark keys_mark = rl::MarkDrawList(*keys_list);\n"
                               "        DrawKeysPanel(keys_list, keys_scale,\n"
                               "                      motion_panel_ == 1 ? 0.0f : xbox360ps5::motion::kQrPanelLeftShift);\n"
                               "        if (motion_panel_ != 1) rl::MoveDrawnDown(*keys_list, keys_mark, left_drop * keys_scale);\n", draw);
  const size_t hint = Find(gm, "      DrawEmergencyHint(scale, now);", draw);
  const size_t panel_mark = Find(gm, "      const rl::DrawMark panel_mark = rl::MarkDrawList(*draw);\n"
                                     "      // Fix 169: the panel's flips", draw);
  const size_t panel_box = Find(gm, "      if (phone_qr_.size && xbox360ps5::motion::ChoosePanelView(", draw);
  const size_t bars = Find(gm, "      if (hands.valid) DrawReachBars(draw, scale, hands);\n      }\n", draw);
  const size_t panel_move = Find(gm, "      if (shift_ != 0) rl::MoveDrawnDown(*draw, panel_mark, left_drop * scale);  // fix 232\n    }\n", draw);
  const size_t box = Find(gm, "ImVec2(24 * scale + width, rl::FpsBoxBottom(resolution_shown) * scale)", draw);
  const size_t width = Find(gm, "const float width = std::max(std::max(game_size.x, output_size.x), resolution_width) + 24 * scale;", draw);
  const size_t measured = Find(gm, "const float resolution_width = !resolution_shown ? 0.0f : resolution_line_.Width(22 * scale, [&](const char* line) {\n"
                                   "      return ImGui::GetFont()->CalcTextSizeA(22 * scale, 4096, 0, line).x;\n", draw);
  const size_t output_line = Find(gm, "ImVec2(36 * scale, 65 * scale), IM_COL32(220, 230, 240, 255), output_text);\n", draw);
  const size_t line = Find(gm, "    if (resolution_shown)  // fix 232\n"
                               "      list->AddText(ImGui::GetFont(), 22 * scale, ImVec2(36 * scale, 93 * scale), "
                               "IM_COL32(190, 205, 225, 255), resolution_line_.text());\n", draw);
  Expect(draw != std::string::npos && on_draw != std::string::npos && stale != std::string::npos &&
             shown != std::string::npos && on_draw < stale && stale < shown,
         "(c) the line is looked at first, only when \"Show FPS in game\" is on, the words only when stale");
  Expect(keys != std::string::npos && stale < keys,
         "(c) the music keys panel at the top left is moved down by LeftPanelDrop");
  Expect(hint != std::string::npos && panel_mark != std::string::npos && bars != std::string::npos &&
             panel_box != std::string::npos && panel_move != std::string::npos && hint < panel_mark &&
             panel_mark < panel_box && panel_box < bars && bars < panel_move && panel_move < shown,
         "(c) the motion panel (not the emergency hint) is moved down by LeftPanelDrop when at the top left");
  Expect(measured != std::string::npos && width != std::string::npos && box != std::string::npos &&
             shown < measured && measured < width && width < box,
         "(c) the box is as wide as the widest line (the cached width) and ends at FpsBoxBottom");
  Expect(gm.find("CalcTextSizeA(22 * scale, 4096, 0, resolution_line_.text())") == std::string::npos,
         "(c) the line's width is not measured on every draw");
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
  CheckGeometry();
  if (argc > 1) CheckLanguages(argv[1]);
  if (failures) {
    std::printf("check-fps-resolution: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-fps-resolution: ok\n");
  return 0;
}
#endif
