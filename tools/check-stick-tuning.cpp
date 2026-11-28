// SPDX-License-Identifier: MIT
// Fix 208 (tools/source-1.0.2/fixes/208-dualsense-aim-tuning.patch, GitHub issue #42):
// Per-game DualSense aiming & trigger tuning (scaled radial deadzone, right-stick
// anti-deadzone, right-stick response curve, L1/R1 <-> L2/R2 swap, hair triggers).
//
// Verifies:
//  1. Default Config is an exact bit-for-bit no-op on sticks, triggers, and buttons;
//  2. Pack/Unpack and atomic Set/Current round-trip and clamp out-of-range values;
//  3. Scaled radial deadzone zeroes tilts inside dz, smoothly rescales just outside dz
//     to near-zero (no jump), and reaches full deflection at max tilt;
//  4. Response curves (1.3 / 1.6) soften mid-deflection strictly monotonically while
//     preserving exact 0 at center and exact 32767 at full tilt;
//  5. Right-stick anti-deadzone keeps (0, 0) at rest, lifts tiny intentional tilts
//     immediately past the configured threshold, and stays <= 32767 at full tilt; with a 0% dead
//     zone a pad resting a step off centre (+-256, +-258) still gives (0, 0) (the old code
//     drifted 5.7%-25.6%), and the 4% rest zone is where lifting starts;
//  5b. A diagonal at full tilt still reaches the corners with a dead zone (the old code gave
//     (23170, 23170) at 10%), and a straight push stays straight;
//  6. Hair triggers ignore resting noise (<12) and reach full 255 at 20% press (51);
//  7. L1/R1 <-> L2/R2 swap exchanges bumpers and triggers cleanly without disturbing other buttons;
//  8. Assembled tree wiring (launcher.hpp, launcher.cpp, option_groups.hpp, dualsense_input.cpp)
//     and all language files translate the new UI keys.

#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "xbox360ps5/stick_tuning.hpp"

namespace {

namespace fs = std::filesystem;
namespace st = xbox360ps5::stick_tuning;

int failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

void CheckDefaultAndPacking() {
  st::Config def{};
  Expect(def.IsDefault(), "(a) default Config reports IsDefault()");
  uint16_t btns = 0x1234;
  uint8_t lt = 42, rt = 199;
  int16_t lx = 1234, ly = -5678, rx = 321, ry = -32768;
  st::Transform(btns, lt, rt, lx, ly, rx, ry, def);
  Expect(btns == 0x1234 && lt == 42 && rt == 199 &&
             lx == 1234 && ly == -5678 && rx == 321 && ry == -32768,
         "(a) default Transform is an exact no-op");

  st::Config cfg{3, 2, 4, 2, true, true};
  st::Set(cfg);
  const st::Config back = st::Current();
  Expect(back.deadzone_left == 3 && back.deadzone_right == 2 &&
             back.right_anti_deadzone == 4 && back.right_response_curve == 2 &&
             back.swap_bumpers_triggers && back.hair_triggers,
         "(a) atomic Set/Current round-trips all fields");

  // Clamping out-of-range inputs
  st::Config wild{99, -5, 12, 7, false, true};
  const st::Config clamped = st::Unpack(st::Pack(wild));
  Expect(clamped.deadzone_left == 5 && clamped.deadzone_right == 0 &&
             clamped.right_anti_deadzone == 5 && clamped.right_response_curve == 2,
         "(a) Pack/Unpack clamps out-of-range values safely");
  st::Set(st::Config{});
}

void CheckStickMath() {
  // 1. Scaled radial deadzone (20% = choice 4)
  {
    int16_t x = 6000, y = 0;  // ~18.3% < 20%
    st::TuneStick(x, y, 0.20f, 1.0f, 0.0f);
    Expect(x == 0 && y == 0, "(b) tilt inside 20% deadzone zeroes to 0");

    x = 7200; y = 0;  // ~22.0%, just past 20% -> smoothly rescaled (~2.5%, NOT jumped to 22%!)
    st::TuneStick(x, y, 0.20f, 1.0f, 0.0f);
    Expect(x > 500 && x < 1200 && y == 0, "(b) scaled deadzone starts smoothly near zero past edge");

    x = 32767; y = 0;
    st::TuneStick(x, y, 0.20f, 1.0f, 0.0f);
    Expect(x == 32767 && y == 0, "(b) full deflection still reaches 32767");

    x = -32768; y = 0;
    st::TuneStick(x, y, 0.20f, 1.0f, 0.0f);
    Expect(x == -32768 && y == 0, "(b) full negative deflection reaches -32768");
  }

  // 2. Response curve (1.0 vs 1.3 vs 1.6 at 50% deflection)
  {
    int16_t x10 = 16384, y10 = 0;
    int16_t x13 = 16384, y13 = 0;
    int16_t x16 = 16384, y16 = 0;
    st::TuneStick(x10, y10, 0.0f, st::CurveExponent(0), 0.0f);
    st::TuneStick(x13, y13, 0.0f, st::CurveExponent(1), 0.0f);
    st::TuneStick(x16, y16, 0.0f, st::CurveExponent(2), 0.0f);
    Expect(x10 > x13 && x13 > x16 && x16 > 0,
           "(b) Precise (1.3) and Extra precise (1.6) soften mid-stick monotonically");

    int16_t max_x = 32767, max_y = 0;
    st::TuneStick(max_x, max_y, 0.0f, st::CurveExponent(2), 0.0f);
    Expect(max_x == 32767, "(b) Extra precise still reaches 32767 at full tilt");
  }

  // 3. Anti-deadzone (20% with 5% deadzone)
  {
    int16_t rest_x = 1000, rest_y = 0;  // ~3% < 5% deadzone -> MUST stay 0 (no drift!)
    st::TuneStick(rest_x, rest_y, 0.05f, 1.0f, 0.20f);
    Expect(rest_x == 0 && rest_y == 0, "(b) anti-deadzone keeps exact zero inside deadzone");

    int16_t tiny_x = 2000, tiny_y = 0;  // ~6.1%, just outside 5% deadzone -> immediately lifted > 20%
    st::TuneStick(tiny_x, tiny_y, 0.05f, 1.0f, 0.20f);
    Expect(tiny_x >= 6553 && tiny_x < 8000 && tiny_y == 0,
           "(b) anti-deadzone lifts small tilt immediately past 20% threshold");

    int16_t full_x = 32767, full_y = 0;
    st::TuneStick(full_x, full_y, 0.05f, 1.0f, 0.20f);
    Expect(full_x == 32767 && full_y == 0, "(b) anti-deadzone preserves full deflection");
  }

  // 4. Anti-deadzone with a 0% dead zone: a pad at rest a step off centre stays at rest.
  {
    st::Config anti{};
    anti.right_anti_deadzone = 4;  // 20%
    const int16_t rest[][2] = {{-256, 0}, {258, 0}, {0, -256}, {0, 258}, {258, 258}, {-256, 258}, {-256, -256}};
    for (const auto& r : rest) {
      uint16_t btns = 0;
      uint8_t lt = 0, rt = 0;
      int16_t lx = 0, ly = 0, rx = r[0], ry = r[1];
      st::Transform(btns, lt, rt, lx, ly, rx, ry, anti);
      if (rx != 0 || ry != 0) {
        std::fprintf(stderr, "FAIL: (b) rest (%d, %d) with dead zone 0 and anti-deadzone 20%% gave (%d, %d)\n",
                     r[0], r[1], rx, ry);
        ++failures;
      }
    }
    for (int a = 1; a <= 5; ++a) {
      int16_t x = -256, y = 0;
      st::TuneStick(x, y, 0.0f, 1.0f, a * 0.05f);
      Expect(x == 0 && y == 0, "(b) every anti-deadzone keeps a resting pad at 0 with a 0% dead zone");
    }
    int16_t x = 1200, y = 0;  // 3.7%: inside the 4% rest zone
    st::TuneStick(x, y, 0.0f, 1.0f, 0.20f);
    Expect(x == 0 && y == 0, "(b) a tilt inside the 4% rest zone stays 0");
    x = 1500; y = 0;  // 4.6%: lifted past 20% at once
    st::TuneStick(x, y, 0.0f, 1.0f, 0.20f);
    Expect(x >= 6553 && x < 7000 && y == 0, "(b) a tilt past the rest zone is lifted to the anti-deadzone");
  }

  // 5. Diagonals keep the corners; a straight push stays straight.
  {
    st::Config dz{};
    dz.deadzone_left = 2;  // 10%
    dz.deadzone_right = 2;
    uint16_t btns = 0;
    uint8_t lt = 0, rt = 0;
    int16_t lx = 32767, ly = 32767, rx = -32768, ry = -32768;
    st::Transform(btns, lt, rt, lx, ly, rx, ry, dz);
    Expect(lx == 32767 && ly == 32767, "(b) a full diagonal reaches (32767, 32767) with a 10% dead zone");
    Expect(rx == -32768 && ry == -32768, "(b) a full negative diagonal reaches (-32768, -32768)");
    lx = 0; ly = 20000;
    rx = 0; ry = 0;
    st::Transform(btns, lt, rt, lx, ly, rx, ry, dz);
    Expect(lx == 0 && ly > 16000 && ly < 20000, "(b) a straight push stays straight, rescaled past the edge");
    int16_t cx = 23170, cy = 23170;  // a full circular-gate diagonal (radius 1)
    st::TuneStick(cx, cy, 0.0f, st::CurveExponent(2), 0.0f);
    Expect(cx >= 23160 && cy >= 23160, "(b) the curve keeps full tilt on a diagonal");
  }
}

void CheckTriggersAndSwap() {
  // Hair triggers
  Expect(st::ApplyHairTrigger(0) == 0, "(c) hair trigger 0 -> 0");
  Expect(st::ApplyHairTrigger(11) == 0, "(c) hair trigger ignores resting noise <12");
  Expect(st::ApplyHairTrigger(31) > 100 && st::ApplyHairTrigger(31) < 160,
         "(c) hair trigger ramps smoothly mid-pull");
  Expect(st::ApplyHairTrigger(51) == 255, "(c) hair trigger hits 255 at 20% press (51)");
  Expect(st::ApplyHairTrigger(255) == 255, "(c) hair trigger stays 255 at full pull");

  // L1/R1 <-> L2/R2 swap
  {
    st::Config swap{};
    swap.swap_bumpers_triggers = true;
    uint16_t btns = 0x1000u | st::kLeftShoulderMask;  // A + L1 held; R1 released
    uint8_t lt = 0, rt = 200;                         // L2 released; R2 pressed
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    st::Transform(btns, lt, rt, lx, ly, rx, ry, swap);
    Expect((btns & 0x1000u) != 0, "(c) swap preserves non-shoulder buttons");
    Expect((btns & st::kLeftShoulderMask) == 0 && (btns & st::kRightShoulderMask) != 0,
           "(c) swap maps L2->LB (off) and R2->RB (on)");
    Expect(lt == 255 && rt == 0, "(c) swap maps L1->LT (255) and R1->RT (0)");
  }
}

void CheckAssembledTree(const char* lang_dir) {
  const std::string hpp = ReadText("include/xbox360ps5/launcher.hpp");
  const std::string og = ReadText("include/xbox360ps5/option_groups.hpp");
  const std::string launcher = ReadText("src/launcher.cpp");
  const std::string pad = ReadText("platform/ps5/dualsense_input.cpp");

  for (const char* field : {"right_anti_deadzone", "right_response_curve",
                            "swap_bumpers_triggers", "hair_triggers"}) {
    Expect(hpp.find(field) != std::string::npos, "(d) launcher.hpp defines Settings field");
    Expect(og.find(field) != std::string::npos, "(d) option_groups.hpp classifies option");
    Expect(launcher.find(field) != std::string::npos, "(d) launcher.cpp exposes option");
  }
  Expect(launcher.find("#include \"xbox360ps5/stick_tuning.hpp\"") != std::string::npos &&
             launcher.find("stick_tuning::Set(") != std::string::npos,
         "(d) Settings::Apply updates stick_tuning::Set");
  Expect(pad.find("#include \"xbox360ps5/stick_tuning.hpp\"") != std::string::npos &&
             pad.find("stick_tuning::Transform(") != std::string::npos,
         "(d) DualSenseInput::Submit applies stick_tuning::Transform");

  if (lang_dir && *lang_dir) {
    int files = 0;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(lang_dir, ec)) {
      if (item.path().extension() != ".txt") continue;
      ++files;
      const std::string lang = ReadText(item.path());
      if (lang.find("Right\\sstick\\santi-deadzone = ") == std::string::npos ||
          lang.find("Right\\sstick\\sresponse\\scurve = ") == std::string::npos ||
          lang.find("Swap\\sL1/R1\\sand\\sL2/R2 = ") == std::string::npos ||
          lang.find("Hair\\striggers\\s(L2/R2) = ") == std::string::npos) {
        std::fprintf(stderr, "FAIL: (d) %s lacks one of the 4 new Controls options\n",
                     item.path().filename().string().c_str());
        ++failures;
      }
    }
    Expect(files == 16, "(d) all 16 language files read");
    // Polish: the Controls page says "galka" for a stick (Martwa strefa prawej galki), not "drazek".
    const std::string pl = ReadText(fs::path(lang_dir) / "pl.txt");
    Expect(pl.find("Right\\sstick\\santi-deadzone = Anty-martwa\\sstrefa\\sprawej\\sga\xc5\x82ki") != std::string::npos &&
               pl.find("Right\\sstick\\sresponse\\scurve = Krzywa\\sreakcji\\sprawej\\sga\xc5\x82ki") !=
                   std::string::npos &&
               pl.find("dr\xc4\x85\xc5\xbck") == std::string::npos,
           "(d) Polish calls the stick 'ga\xc5\x82ka' as the Controls page does");
  }
}

}  // namespace

int main(int argc, char** argv) {
  CheckDefaultAndPacking();
  CheckStickMath();
  CheckTriggersAndSwap();
  CheckAssembledTree(argc > 1 ? argv[1] : nullptr);
  if (failures) {
    std::fprintf(stderr, "FAIL: check-stick-tuning (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-stick-tuning");
  return 0;
}
