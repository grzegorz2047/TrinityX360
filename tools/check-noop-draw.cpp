// SPDX-License-Identifier: MIT
// Fix 271 (xbox360ps5/draw_memo.hpp, the word "noop" in draw-memo.txt): a draw that writes no
// colour, depth or stencil, exports nothing to memory and is counted by no query is not
// recorded.
//  (a) IsNoOpDraw over every combination of the six outputs: only the draw with none is a no-op;
//  (b) the switch word and the 30 s line's part;
//  (c) the assembled tree: the check comes after the vertex and pixel shaders' memory exports and
//      the VIZ survey bookkeeping and before the submission, the primitive processing and the
//      render-target update; it uses the normalized colour mask and depth control, any open
//      query segment and PA_SC_VIZ_QUERY; the draw counts as done.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 271, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/draw_memo.hpp")
#include "xbox360ps5/draw_memo.hpp"
#endif
#if defined(XBOX360PS5_DRAW_MEMO_NOOP)
#define HAVE_FIX271 1
#else
#define HAVE_FIX271 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string ReadText(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

#if HAVE_FIX271
namespace dm = xbox360ps5::draw_memo;

void CheckPredicate() {
  uint32_t noops = 0;
  for (uint32_t bits = 0; bits < 64; ++bits) {
    dm::DrawOutputs d;
    d.color_mask = (bits & 1) ? 0x1 : 0;
    d.depth_write = (bits & 2) != 0;
    d.stencil = (bits & 4) != 0;
    d.memory_export = (bits & 8) != 0;
    d.occlusion_query = (bits & 16) != 0;
    d.viz_query = (bits & 32) != 0;
    const bool noop = dm::IsNoOpDraw(d);
    noops += noop;
    Expect(noop == (bits == 0), "(a) outputs " + std::to_string(bits));
  }
  Expect(noops == 1, "(a) exactly one combination is a no-op");
  dm::DrawOutputs only_alpha{0x8000, false, false, false, false, false};
  Expect(!dm::IsNoOpDraw(only_alpha), "(a) any colour bit counts");
}

void CheckSwitch() {
  const std::string t = "noop";
  const dm::Settings s = dm::Parse(t.data(), t.size());
  Expect(s.on(dm::kNoop) && s.pieces == dm::kNoop && s.not_understood == 0, "(b) the word noop");
  Expect((dm::KnownPieces() & dm::kNoop) != 0, "(b) all includes noop");
  dm::Stats st;
  st.noop_checked = 1000;
  st.noop_skipped = 25;
  const std::string line = dm::SummaryLine(st, s, 30.0);
  Expect(line.find("fix 271, noop on") != std::string::npos &&
             line.find("no-op draws: 25 of 1000 checked not recorded (2.5%)") !=
                 std::string::npos,
         "(b) the 30 s line: " + line);
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(c) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!vk.empty(), "(c) the assembled tree's file");
  InOrder(Body(vk, "bool VulkanCommandProcessor::IssueDrawInner("),
          {"draw_util::AddMemExportRanges(regs, *vertex_shader, memexport_ranges_);",
           "draw_util::AddMemExportRanges(regs, *pixel_shader, memexport_ranges_);",
           "OnVIZSurveyDraw(false);",
           "draw_memo_settings_.on(xbox360ps5::draw_memo::kNoop)",
           "++draw_memo_stats_.noop_checked;", "draw_util::GetNormalizedDepthControl(regs);",
           "draw_util::GetNormalizedColorMask(", "pixel_shader->writes_color_targets())",
           "outputs.depth_write = noop_depth_control.z_write_enable != 0;",
           "outputs.stencil = noop_depth_control.stencil_enable != 0;",
           "outputs.memory_export = !memexport_ranges_.empty();",
           "active_segment_.report_measuring() ||", "active_segment_.segment_active;",
           "viz_survey || regs.Get<reg::PA_SC_VIZ_QUERY>().viz_query_ena != 0;",
           "if (xbox360ps5::draw_memo::IsNoOpDraw(outputs)) {",
           "++draw_memo_stats_.noop_skipped;", "return true;", "BeginSubmission(true)",
           "primitive_processor_->Process(", "render_target_cache_->Update("},
          "the check after the exports and the VIZ bookkeeping, before anything is recorded");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX271
  CheckPredicate();
  CheckSwitch();
  CheckTree();
  if (failures) {
    std::printf("check-noop-draw: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: no-op draw skip (fix 271)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("271-noop-draw-skip") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 271 but draw_memo.hpp has no noop piece\n");
    return 1;
  }
  std::printf("check-noop-draw: fix 271 left out, nothing to check\n");
  return 0;
#endif
}
