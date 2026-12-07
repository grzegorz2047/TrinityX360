// SPDX-License-Identifier: MIT
// Fix 302 (tools/source-1.0.2/fixes/302-halo4-frame-class.patch): Halo 4 (4D530919) at 2x keeps its
// 1280-pixel 1xMSAA frame at 1x (fix 117k's compiled-in class list). Scaled, the resolves of that
// frame's lower rows came out empty and the floor of the ship's corridors was black; with the class at
// 1x (a resolution-scale file "1280x1" on 1.0.10-work-fix298b-299b) the floor was drawn.
//  (a) include/xbox360ps5/resolution_scale.hpp: CompiledNativeClasses gives Halo 4 (either case)
//      exactly 1280x1; Halo: Reach, Halo 3 and other titles get none; Red Dead Redemption and the
//      Kinect titles keep theirs;
//  (b) applied at 2x only, to pitch 16 tiles at 1xMSAA: not the 4xMSAA class of the same pitch
//      (640x4), not 2xMSAA, not the neighbouring pitches; the 117k line names it;
//  (c) the tree: the launch takes the compiled-in list when the console has no file of its own, at the
//      game's scale, and the render target cache asks IsNativeClass with the pitch at 32bpp and the
//      MSAA index.
// Run from the assembled tree's root.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/resolution_scale.hpp"

namespace {
namespace rs = xbox360ps5::resolution_scale;
int failures = 0;
void Expect(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++failures;
}
std::string Compact(const char* path) {
  std::ifstream input(path, std::ios::binary);
  std::stringstream buffer;
  buffer << input.rdbuf();
  std::string out;
  for (char c : buffer.str())
    if (c != ' ' && c != '\r' && c != '\n' && c != '\t') out += c;
  return out;
}
std::string Joined(const std::vector<rs::NativeClass>& classes) {
  std::string out;
  for (const rs::NativeClass& c : classes)
    out += (out.empty() ? "" : " ") + std::to_string(c.pitch_px) + "x" + std::to_string(c.samples);
  return out;
}

void Classes() {
#ifndef XBOX360PS5_HALO4_FRAME_CLASS
  Expect(false, "(a) fix 302's resolution_scale.hpp (XBOX360PS5_HALO4_FRAME_CLASS)");
#endif
  Expect(Joined(rs::CompiledNativeClasses("4D530919")) == "1280x1",
         "(a) Halo 4: exactly 1280x1 (" + Joined(rs::CompiledNativeClasses("4D530919")) + ")");
  Expect(Joined(rs::CompiledNativeClasses("4d530919")) == "1280x1", "(a) its title ID in either case");
  Expect(rs::CompiledNativeClasses("4D53085B").empty(), "(a) Halo: Reach: none (fix 197 starts it at 1x)");
  Expect(rs::CompiledNativeClasses("4D5307E6").empty(), "(a) Halo 3: none");
  Expect(rs::CompiledNativeClasses("4D530918").empty() && rs::CompiledNativeClasses("4D53091A").empty(),
         "(a) the neighbouring title IDs: none");
  Expect(rs::CompiledNativeClasses("415608CB").empty() && rs::CompiledNativeClasses("45410950").empty(),
         "(a) other games: none");
  Expect(rs::CompiledNativeClasses("5454082B").size() == 8 && rs::CompiledNativeClasses("4D5308C9").size() == 3,
         "(a) Red Dead Redemption and Kinect Sports keep their lists");

  const auto halo4 = rs::CompiledNativeClasses("4D530919");
  Expect(rs::SetNativeClasses(halo4, 1) == 0 && !rs::IsNativeClass(16, 0), "(b) at 1x nothing applies");
  Expect(rs::SetNativeClasses(halo4, 2) == 1, "(b) at 2x the one class applies");
  Expect(rs::IsNativeClass(16, 0), "(b) pitch 16 tiles at 1xMSAA (the 1280-pixel frame) is at 1x");
  Expect(!rs::IsNativeClass(16, 2), "(b) not the 4xMSAA class of 16 tiles (640x4)");
  Expect(!rs::IsNativeClass(16, 1), "(b) not 2xMSAA");
  Expect(!rs::IsNativeClass(15, 0) && !rs::IsNativeClass(17, 0) && !rs::IsNativeClass(8, 0) &&
             !rs::IsNativeClass(32, 0) && !rs::IsNativeClass(29, 0),
         "(b) not the neighbouring pitches, the half or double frame, or the 29-tile passes");
  Expect(rs::NativeClassesLine(halo4, "4D530919", "compiled-in") ==
             "Resolution scale (fix 117k): classes at 1x for 4D530919 (compiled-in): 1280x1",
         "(b) the 117k line: " + rs::NativeClassesLine(halo4, "4D530919", "compiled-in"));
  rs::SetNativeClasses({}, 1);
}

void Wiring() {
  const std::string main = Compact("src/canary_game_main.cpp");
  Expect(main.find("classes_text.empty()?xbox360ps5::resolution_scale::CompiledNativeClasses(settings_title)") !=
                 std::string::npos &&
             main.find("xbox360ps5::resolution_scale::SetNativeClasses(classes,xbox360ps5::resolution_scale::"
                       "ScaleForChoice(settings.draw_scale))") != std::string::npos,
         "(c) the launch takes the compiled-in list (no console file) and applies it at the game's scale");
  const std::string rtc = Compact(".deps/xenia-canary/src/xenia/gpu/render_target_cache.cc");
  Expect(rtc.find("xbox360ps5::resolution_scale::IsNativeClass(pitch_tiles_at_32bpp,uint32_t(msaa_samples))") !=
             std::string::npos,
         "(c) the render target cache asks for the class by pitch at 32bpp and MSAA");
}
}  // namespace

int main() {
  Classes();
  if (std::ifstream("src/canary_game_main.cpp")) {
    Wiring();
  } else {
    Expect(false, "run from the assembled tree's root");
  }
  if (failures) {
    std::printf("FAIL: %d\n", failures);
    return 1;
  }
  std::printf("PASS: Halo 4's 1280-pixel 1xMSAA frame at 1x at 2x\n");
  return 0;
}
