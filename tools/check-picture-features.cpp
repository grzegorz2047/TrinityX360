// SPDX-License-Identifier: MIT
// Fix 213 (issue #54): integer scaling and post-scaling CRT scanlines.
//  (a) xbox360ps5/picture_features.hpp: exact whole-number scaling rects (720p->4K 3x, 720p->1080p
//      1x centered, 4:3 480p->1080p 2x, 4:3 480p->4K 4x, graceful fallback when source > screen),
//      keeping the display aspect ratio (widescreen 640x480 -> 4x3 factors, 2560x1440 on 4K, and
//      no integer rect on 1080p; a 4% off shape falls back; unknown aspect = square pixels),
//      scanline strengths (Off / Subtle / Medium), integer-aligned & fixed-period cadence (no
//      fractional moire), and 16-byte push constant layout;
//  (b) Core presenter & VulkanPresenter wiring: GuestOutputPaintConfig integer_scaling & scanlines,
//      live repaint detection, kNearest/kNearestDither path skipping CAS/FSR, post-scale blended
//      scanlines before UI, and cleanup;
//  (c) Shaders: guest_output_nearest.ps.glsl, guest_output_nearest_dither.ps.glsl, and
//      guest_output_scanlines.ps.glsl;
//  (d) Launcher, option_groups, canary_game_main (off at a resolution scale above 1x), and all
//      16 language files;
//  (e) the nearest shader modules are optional (OpenGL through glvk never stops on them), and
//      fix 213's patch leaves the final pass's swapchain pipeline as it was (that present-path
//      change is fix 218 of its own).
#undef NDEBUG
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/option_groups.hpp"
#include "xbox360ps5/picture_features.hpp"

namespace {
namespace fs = std::filesystem;
namespace pf = xbox360ps5::picture_features;
namespace og = xbox360ps5::option_groups;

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

bool Has(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

void CheckMath() {
  // Integer scaling geometry.
  const pf::IntegerRect r720_4k = pf::ComputeIntegerRect(1280, 720, 16, 9, 3840, 2160);
  Expect(r720_4k.active && r720_4k.scale == 3 && r720_4k.x == 0 && r720_4k.y == 0 &&
             r720_4k.width == 3840 && r720_4k.height == 2160,
         "(a) 720p -> 4K: exact 3x full screen");

  const pf::IntegerRect r720_1080 = pf::ComputeIntegerRect(1280, 720, 16, 9, 1920, 1080);
  Expect(r720_1080.active && r720_1080.scale == 1 && r720_1080.x == 320 && r720_1080.y == 180 &&
             r720_1080.width == 1280 && r720_1080.height == 720,
         "(a) 720p -> 1080p: 1x centered with black border");

  const pf::IntegerRect r480_1080 = pf::ComputeIntegerRect(640, 480, 4, 3, 1920, 1080);
  Expect(r480_1080.active && r480_1080.scale == 2 && r480_1080.x == 320 && r480_1080.y == 60 &&
             r480_1080.width == 1280 && r480_1080.height == 960,
         "(a) 4:3 480p -> 1080p: 2x centered");

  const pf::IntegerRect r480_4k = pf::ComputeIntegerRect(640, 480, 4, 3, 3840, 2160);
  Expect(r480_4k.active && r480_4k.scale == 4 && r480_4k.x == 640 && r480_4k.y == 120 &&
             r480_4k.width == 2560 && r480_4k.height == 1920,
         "(a) 4:3 480p -> 4K: 4x centered");

  // A widescreen 640x480 frontbuffer ("Rozdzielczosc emulowanej konsoli" 480p since fix 140b):
  // its pixels are 4:3 wide, so the factors are 4 across and 3 down (the old code gave the
  // squashed 4:3 2560x1920 on 4K and 1280x960 on 1080p).
  const pf::IntegerRect w480_4k = pf::ComputeIntegerRect(640, 480, 16, 9, 3840, 2160);
  Expect(w480_4k.active && w480_4k.scale_x == 4 && w480_4k.scale == 3 && w480_4k.width == 2560 &&
             w480_4k.height == 1440 && w480_4k.x == 640 && w480_4k.y == 360,
         "(a) widescreen 480p -> 4K: 4x3 factors keep 16:9 (2560x1440)");
  Expect(!pf::ComputeIntegerRect(640, 480, 16, 9, 1920, 1080).active,
         "(a) widescreen 480p -> 1080p: no whole factors keep 16:9 -> as with the option off");
  Expect(!pf::ComputeIntegerRect(1024, 600, 16, 9, 3840, 2160).active,
         "(a) a 4% off shape (1024x600 at 16:9) falls back rather than distort");
  const pf::IntegerRect unknown = pf::ComputeIntegerRect(1280, 720, 0, 0, 3840, 2160);
  Expect(unknown.active && unknown.scale == 3 && unknown.scale_x == 3,
         "(a) an unknown aspect ratio is taken as square pixels");
  for (uint32_t w : {640u, 853u, 960u, 1024u, 1152u, 1280u, 1920u}) {
    for (uint32_t h : {360u, 480u, 576u, 600u, 640u, 720u, 1080u}) {
      for (uint32_t d : {1080u, 1440u, 2160u}) {
        const uint32_t dw = d * 16 / 9;
        const pf::IntegerRect r = pf::ComputeIntegerRect(w, h, 16, 9, dw, d);
        if (!r.active) continue;
        const double shape = double(r.width) / double(r.height);
        if (r.width > dw || r.height > d || r.x < 0 || r.y < 0 || r.width != w * r.scale_x ||
            r.height != h * r.scale || shape < 16.0 / 9.0 * 0.99 || shape > 16.0 / 9.0 * 1.01) {
          Expect(false, "(a) integer rect " + std::to_string(w) + "x" + std::to_string(h) + " on " +
                            std::to_string(dw) + "x" + std::to_string(d) + " fits, keeps 16:9 within 1%");
        }
      }
    }
  }

  const pf::IntegerRect r1440_1080 = pf::ComputeIntegerRect(2560, 1440, 16, 9, 1920, 1080);
  Expect(!r1440_1080.active, "(a) 1440p -> 1080p: does not fit -> falls back cleanly");

  Expect(!pf::ComputeIntegerRect(0, 720, 16, 9, 1920, 1080).active &&
             !pf::ComputeIntegerRect(1280, 720, 16, 9, 0, 1080).active,
         "(a) zero dimensions never divide by zero");

  // Scanlines modes & strengths.
  Expect(pf::ScanlinesFromSetting(0) == pf::ScanlinesMode::kOff &&
             pf::ScanlinesFromSetting(1) == pf::ScanlinesMode::kSubtle &&
             pf::ScanlinesFromSetting(2) == pf::ScanlinesMode::kMedium &&
             pf::ScanlinesFromSetting(-1) == pf::ScanlinesMode::kOff &&
             pf::ScanlinesFromSetting(99) == pf::ScanlinesMode::kOff,
         "(a) scanlines setting decoding clamps unknown to Off");

  const float s_off = pf::ScanlinesStrength(pf::ScanlinesMode::kOff);
  const float s_sub = pf::ScanlinesStrength(pf::ScanlinesMode::kSubtle);
  const float s_med = pf::ScanlinesStrength(pf::ScanlinesMode::kMedium);
  Expect(s_off == 0.0f && s_sub > 0.0f && s_med > s_sub && s_med < 0.5f,
         "(a) scanlines strength increases monotonically Off < Subtle < Medium < 0.5");

  // Scanlines pattern cadence.
  const pf::ScanlinePattern p_off = pf::MakeScanlinePattern(pf::ScanlinesMode::kOff, 1080, 720, false);
  Expect(p_off.strength == 0.0f && pf::ScanlineMultiplier(0, p_off) == 1.0f &&
             pf::ScanlineMultiplier(1, p_off) == 1.0f,
         "(a) Off scanlines leaves every row untouched");

  const pf::ScanlinePattern p_1080 = pf::MakeScanlinePattern(pf::ScanlinesMode::kSubtle, 1080, 720, false);
  Expect(p_1080.period == 2 && p_1080.dark_start == 1 &&
             pf::ScanlineMultiplier(0, p_1080) == 1.0f &&
             std::fabs(pf::ScanlineMultiplier(1, p_1080) - (1.0f - s_sub)) < 1e-6f,
         "(a) non-integer 1080p: 2-row alternating pattern");

  const pf::ScanlinePattern p_4k = pf::MakeScanlinePattern(pf::ScanlinesMode::kMedium, 2160, 720, false);
  Expect(p_4k.period == 4 && p_4k.dark_start == 2 &&
             pf::ScanlineMultiplier(0, p_4k) == 1.0f && pf::ScanlineMultiplier(1, p_4k) == 1.0f &&
             std::fabs(pf::ScanlineMultiplier(2, p_4k) - (1.0f - s_med)) < 1e-6f &&
             std::fabs(pf::ScanlineMultiplier(3, p_4k) - (1.0f - s_med)) < 1e-6f,
         "(a) non-integer 4K: 4-row pattern (2 bright, 2 dark) avoids moire");

  const pf::ScanlinePattern p_int3 = pf::MakeScanlinePattern(pf::ScanlinesMode::kMedium, 2160, 720, true);
  Expect(p_int3.period == 3 && p_int3.dark_start == 2 &&
             pf::ScanlineMultiplier(0, p_int3) == 1.0f && pf::ScanlineMultiplier(1, p_int3) == 1.0f &&
             std::fabs(pf::ScanlineMultiplier(2, p_int3) - (1.0f - s_med)) < 1e-6f,
         "(a) 720p @ 3x integer on 4K: aligns 1:1 with each source scanline");

  static_assert(sizeof(pf::ScanlinesPushConstants) == 16);
}

void CheckTree() {
  const std::string core = ".deps/xenia-canary/src/xenia/ui/";
  const std::string ph = Read(core + "presenter.h");
  const std::string pc = Read(core + "presenter.cc");
  const std::string vph = Read(core + "vulkan/vulkan_presenter.h");
  const std::string vpc = Read(core + "vulkan/vulkan_presenter.cc");

  Expect(Has(ph, "GetIntegerScaling()") && Has(ph, "GetScanlines()") &&
             Has(ph, "kNearest,") && Has(ph, "kNearestDither,") &&
             Has(ph, "bool integer_scaling_active;"),
         "(b) presenter.h defines integer scaling, scanlines, and nearest effects");
  Expect(Has(pc, "properties.display_aspect_ratio_x, properties.display_aspect_ratio_y,\n"
                    "            host_rt_width, host_rt_height);"),
         "(a) presenter.cc hands the display aspect ratio to ComputeIntegerRect");
  Expect(Has(pc, "ComputeIntegerRect(") && Has(pc, "GuestOutputPaintEffect::kNearest") &&
             Has(pc, "GetIntegerScaling() !=") && Has(pc, "GetScanlines() !="),
         "(b) presenter.cc applies integer rect, nearest effect, and live repaint");
  Expect(Has(vph, "CreateScanlinesPipeline") && Has(vph, "scanlines_pipeline = VK_NULL_HANDLE;") &&
             Has(vph, "scanlines_fs_ = VK_NULL_HANDLE;"),
         "(b) vulkan_presenter.h declares scanlines pipeline and shader module");
  Expect(Has(vpc, "guest_output_nearest_ps.h") && Has(vpc, "guest_output_nearest_dither_ps.h") &&
             Has(vpc, "guest_output_scanlines_ps.h") &&
             Has(vpc, "VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA") &&
             Has(vpc, "MakeScanlinePattern("),
         "(b) vulkan_presenter.cc binds nearest shaders and blends post-scale scanlines before UI");

  // (e) The nearest modules are optional; the flow falls back to bilinear without them.
  const size_t loop = vpc.find("case GuestOutputPaintEffect::kNearestDither:");
  const size_t fail = vpc.find("integer scaling draws with bilinear", loop == std::string::npos ? 0 : loop);
  const size_t fatal = vpc.find("return false;", fail == std::string::npos ? 0 : fail);
  Expect(loop != std::string::npos && fail != std::string::npos && fatal != std::string::npos &&
             vpc.find("continue;", fail) < fatal,
         "(e) a missing nearest shader module does not stop the presenter");
  Expect(Has(vpc, "guest_output_paint_fs_[size_t(effect)] == VK_NULL_HANDLE) {\n"
                  "        effect = effect == GuestOutputPaintEffect::kNearest\n"
                  "                     ? GuestOutputPaintEffect::kBilinear\n"
                  "                     : GuestOutputPaintEffect::kBilinearDither;"),
         "(e) without the nearest modules integer scaling draws with bilinear");

  // Shaders exist and declare expected entry/push constants.
  const std::string sh_n = Read(core + "shaders/guest_output_nearest.ps.glsl");
  const std::string sh_nd = Read(core + "shaders/guest_output_nearest_dither.ps.glsl");
  const std::string sh_s = Read(core + "shaders/guest_output_scanlines.ps.glsl");
  Expect(Has(sh_n, "texelFetch(xe_nearest_source") && Has(sh_nd, "texelFetch(xe_nearest_source") &&
             Has(sh_s, "layout(offset = 16) int output_y;") && Has(sh_s, "xe_scanlines_out = vec4(0.0, 0.0, 0.0, dim);"),
         "(c) nearest and scanlines GLSL shaders present");
  Expect(Has(sh_n, "#version 460\n// SPDX-License-Identifier: MIT\n") &&
             Has(sh_nd, "#version 460\n// SPDX-License-Identifier: MIT\n") &&
             Has(sh_s, "#version 460\n// SPDX-License-Identifier: MIT\n"),
         "(c) the new GLSL files carry the SPDX line");

  // Launcher & option groups.
  const std::string lh = Read("include/xbox360ps5/launcher.hpp");
  const std::string lc = Read("src/launcher.cpp");
  const std::string gm = Read("src/canary_game_main.cpp");
  Expect(Has(lh, "int integer_scaling = 0;") && Has(lh, "int scanlines = 0;"),
         "(d) Settings holds integer_scaling and scanlines");
  Expect(Has(lc, "{\"integer_scaling\", &S::integer_scaling, 0, W::live, 0, true, \"Integer scaling\",") &&
             Has(lc, "{\"scanlines\", &S::scanlines, 0, W::live, 0, true, \"Scanlines\",") &&
             Has(lc, "{\"Off\", \"Subtle\", \"Medium\"}"),
         "(d) Options() registers live per-game Integer scaling and Scanlines options");
  Expect(Has(gm, "config.SetIntegerScaling(") && Has(gm, "config.SetScanlines("),
         "(d) canary_game_main ApplyPicture passes both settings to Presenter");
  Expect(Has(gm, "const bool draw_scaled = cvars::draw_resolution_scale_x > 1 || cvars::draw_resolution_scale_y > 1;") &&
             Has(gm, "config.SetIntegerScaling(!opengl && !draw_scaled && settings.integer_scaling != 0);") &&
             Has(gm, "DECLARE_int32(draw_resolution_scale_x);"),
         "(d) integer scaling stays off at a resolution scale above 1x");
  Expect(Has(gm, "#include \"xbox360ps5/option_groups.hpp\"  // fix 149: the Emulation (advanced) page's notice\n"
                 "#include \"xbox360ps5/picture_features.hpp\"  // fix 213: integer scaling and scanlines"),
         "(d) canary_game_main's include comments say what each header is for");
  Expect(og::Find("integer_scaling") && og::Find("integer_scaling")->group == og::Group::picture &&
             og::Find("scanlines") && og::Find("scanlines")->group == og::Group::picture &&
             og::SectionOf("integer_scaling") == og::kColorsFit &&
             og::SectionOf("scanlines") == og::kColorsFit &&
             og::BriefOf("integer_scaling") != nullptr && og::BriefOf("scanlines") != nullptr,
         "(d) option_groups registers both under Picture / Colors and screen fit with guide briefs");
}

void CheckLanguages(const fs::path& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  for (const char* lang : kLangs) {
    const std::string text = Read(folder / (std::string(lang) + ".txt"));
    Expect(!text.empty() && Has(text, "\nInteger\\sscaling = ") && Has(text, "\nScanlines = ") &&
               Has(text, "\nSubtle = ") && Has(text, "\nMedium = ") &&
               Has(text, "\nScales\\sthe\\sgame's\\spicture\\sby\\san\\sexact\\swhole\\snumber\\s(1x,\\s2x,\\s3x)"
                         "\\swith\\sblack\\sborders\\sfor\\scrisp\\spixels;\\son\\sa\\s1080p\\sTV"),
           std::string("(d) language ") + lang + " has Integer scaling and Scanlines keys");
  }
}

// (e) Fix 213's patch leaves the final pass's swapchain pipeline as it was: whether that
// pipeline is kept between paints is fix 218's change, measured on its own.
void CheckPatch(const fs::path& lang_folder) {
  const fs::path patch = lang_folder.parent_path().parent_path() / "fixes" / "213-picture-scanlines-integer.patch";
  const std::string text = Read(patch);
  Expect(!text.empty(), "(e) fixes/213-picture-scanlines-integer.patch read");
  Expect(!Has(text, "\n+            swapchain_effect_pipeline.swapchain_format ="),
         "(e) fix 213 does not change the final pass's swapchain pipeline");
  Expect(!Has(text, "\ndiff --git b/"), "(e) every diff --git header is a/... b/...");
}

}  // namespace

int main(int argc, char** argv) {
  CheckMath();
  CheckTree();
  if (argc > 1) {
    CheckLanguages(argv[1]);
    CheckPatch(argv[1]);
  }
  if (failures) {
    std::printf("check-picture-features: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-picture-features: ok\n");
  return 0;
}
