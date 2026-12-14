// SPDX-License-Identifier: MIT
// Fix 268 (xbox360ps5/draw_memo.hpp, draw-memo.txt in the title folder): IssueDrawInner reuses
// the last draw's shader modifications and translations, pipeline and host viewport while the
// draw-state generation and every other input are the same.
//  (a) the switch file: absent/empty = off, "state", "all"/"on"/"1" = every piece of the build,
//      "off"/"0" clears, read in order, comments, CRLF, junk counted; the switch line;
//  (b) the generation: a changed register outside the float, fetch and bool/loop constants and
//      the per-draw vertex range (VGT_MAX/MIN_VTX_INDX, VGT_INDX_OFFSET, FLUSH_FETCH) moves it;
//      an equal value, a constant or a per-draw register does not; VGT_DRAW_INITIATOR's key bits;
//  (c) Memo: equal keys (bytes, padding zeroed) hit, any key field changed misses, Reset;
//  (d) a model: random register writes (state, constants, per-draw, the initiator written
//      straight into the register file) and draws; a function of the state registers and the
//      initiator's low bits, remembered per generation, always equals working it out again;
//      without the generation (only the other inputs as key) it does not;
//  (e) the 30 s line;
//  (f) the assembled tree: WriteRegister moves the generation before the base write, the ranges
//      are checked against register_table.inc, the three memos sit around
//      GetCurrent*ShaderModification / EnsureShadersTranslated, ConfigurePipeline and
//      GetHostViewportInfo, the key fields, the refresh at the end of a submission (once a
//      second, logged at a change, a change forgets every memo), and the cleared caches forget.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 268, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/draw_memo.hpp")
#include "xbox360ps5/draw_memo.hpp"
#define HAVE_FIX268 1
#else
#define HAVE_FIX268 0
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

#if HAVE_FIX268
namespace dm = xbox360ps5::draw_memo;

dm::Settings P(const std::string& text) { return dm::Parse(text.data(), text.size()); }

void CheckParse() {
  Expect(P("").pieces == 0 && P("").not_understood == 0 && dm::Settings().pieces == 0,
         "(a) empty or no file = every piece off");
  Expect(P("state\r\n").on(dm::kState) && P("state").pieces == dm::kState, "(a) state");
  Expect(P("all").pieces == dm::KnownPieces() && P("on").pieces == dm::KnownPieces() &&
             P("1").pieces == dm::KnownPieces(),
         "(a) all, on, 1 = every piece of the build");
  Expect((dm::KnownPieces() & dm::kState) != 0, "(a) the build knows state");
  Expect(P("state off").pieces == 0 && P("off state").pieces == dm::kState &&
             P("all 0").pieces == 0,
         "(a) read in order, off clears");
  const dm::Settings j = P("state # textures\nwhat ever");
  Expect(j.pieces == dm::kState && j.not_understood == 2,
         "(a) comments and junk counted (" + std::to_string(j.not_understood) + ")");
  Expect(P("state") == P("on state") || dm::KnownPieces() != dm::kState, "(a) equality");
  Expect(P("state") != P(""), "(a) inequality");
  const std::string on = dm::Describe(P("state"), "/data/homebrew/PPSA83600/draw-memo.txt", 3.5);
  Expect(on.find("Draw memo (fix 268): on: draw state (268); off: ") == 0 &&
             on.find("0 words not understood; from /data/homebrew/PPSA83600/draw-memo.txt at "
                     "+3.5 s") != std::string::npos,
         "(a) the switch line (state): " + on);
  const std::string off = dm::Describe(P(""), "the default (no file)", 1.0);
  Expect(off.find("Draw memo (fix 268): on: nothing; off: draw state (268)") == 0 &&
             off.find("from the default (no file) at +1.0 s") != std::string::npos,
         "(a) the switch line (off): " + off);
}

void CheckGeneration() {
  Expect(!dm::MovesGeneration(0x4000) && !dm::MovesGeneration(0x47FF) &&
             !dm::MovesGeneration(0x4800) && !dm::MovesGeneration(0x48BF) &&
             !dm::MovesGeneration(0x4900) && !dm::MovesGeneration(0x4927),
         "(b) float, fetch and bool/loop constants do not move it");
  Expect(!dm::MovesGeneration(0x2100) && !dm::MovesGeneration(0x2101) &&
             !dm::MovesGeneration(0x2102) && !dm::MovesGeneration(0x5000) &&
             !dm::MovesGeneration(0x5002),
         "(b) VGT_MAX/MIN_VTX_INDX, VGT_INDX_OFFSET and FLUSH_FETCH do not move it");
  Expect(dm::MovesGeneration(0x2001) /* RB_SURFACE_INFO */ &&
             dm::MovesGeneration(0x2200) /* RB_DEPTHCONTROL */ &&
             dm::MovesGeneration(0x2180) /* SQ_PROGRAM_CNTL */ &&
             dm::MovesGeneration(0x20FF) && dm::MovesGeneration(0x2103) &&
             dm::MovesGeneration(0x3FFF) && dm::MovesGeneration(0x4928) &&
             dm::MovesGeneration(0x48C0) && dm::MovesGeneration(0x5003),
         "(b) render state and the registers next to the excluded ranges move it");
  dm::Generation g;
  const uint64_t start = g.value;
  g.OnWrite(0x2200, 5, 5);
  Expect(g.value == start && g.moves == 0, "(b) an equal value does not move it");
  g.OnWrite(0x2200, 5, 6);
  Expect(g.value == start + 1 && g.moves == 1, "(b) a changed render register moves it");
  g.OnWrite(0x4000, 1, 2);
  g.OnWrite(0x2102, 100, 200);
  g.OnWrite(0x4800, 1, 2);
  Expect(g.value == start + 1, "(b) constants and the index offset do not");
  Expect(dm::InitiatorKeyBits(0x00120004) == 0x0004 && dm::InitiatorKeyBits(0xFFFF0000) == 0,
         "(b) the initiator's index count is not in the keys");
}

struct TestKey {
  uint64_t generation;
  const void* shader;
  uint32_t a;
  uint8_t b;  // padding follows
};

void CheckMemo() {
  dm::Memo<TestKey, int> memo;
  int out = 0;
  TestKey k = dm::ZeroKey<TestKey>();
  k.generation = 7;
  k.shader = &out;
  k.a = 3;
  k.b = 1;
  Expect(!memo.Find(k, out) && memo.misses == 1, "(c) empty misses");
  memo.Store(k, 42);
  TestKey same = dm::ZeroKey<TestKey>();
  same.generation = 7;
  same.shader = &out;
  same.a = 3;
  same.b = 1;
  Expect(memo.Find(same, out) && out == 42 && memo.hits == 1, "(c) an equal key hits");
  TestKey g = same;
  g.generation = 8;
  TestKey s = same;
  s.shader = &memo;
  TestKey a = same;
  a.a = 4;
  TestKey b = same;
  b.b = 2;
  Expect(!memo.Find(g, out) && !memo.Find(s, out) && !memo.Find(a, out) && !memo.Find(b, out),
         "(c) any field changed misses");
  memo.Reset();
  Expect(!memo.Find(same, out), "(c) Reset forgets");
  memo.ResetCounts();
  Expect(memo.hits == 0 && memo.misses == 0, "(c) ResetCounts");
}

// (d): a model of the register file and IssueDrawInner's memo.
uint64_t StateFunction(const std::vector<uint32_t>& regs, uint32_t shader) {
  // Reads render-state registers and the initiator's low bits, as the memoized functions do.
  uint64_t h = shader;
  for (uint32_t r : {0x2001u, 0x2104u, 0x2180u, 0x2200u, 0x2201u, 0x2280u}) {
    h = h * 1000003u ^ regs[r];
  }
  h = h * 1000003u ^ (regs[0x2284] & 0xFFFF);  // VGT_DRAW_INITIATOR's key bits
  return h;
}

void CheckModel(bool with_generation, uint64_t* wrong_out) {
  std::mt19937 rng(268);
  std::vector<uint32_t> regs(0x5003, 0);
  dm::Generation gen;
  struct Key {
    uint64_t generation;
    uint32_t shader;
    uint32_t initiator;
  };
  dm::Memo<Key, uint64_t> memo;
  const uint32_t state_regs[] = {0x2001, 0x2104, 0x2180, 0x2200, 0x2201, 0x2280};
  uint64_t wrong = 0, hits = 0;
  for (int step = 0; step < 200000; ++step) {
    const uint32_t op = rng() % 100;
    auto write = [&](uint32_t index, uint32_t value) {
      gen.OnWrite(index, regs[index], value);  // as VulkanCommandProcessor::WriteRegister
      regs[index] = value;
    };
    if (op < 8) {
      write(state_regs[rng() % 6], rng() % 3);
    } else if (op < 30) {
      write(0x4000 + rng() % 0x800, rng());  // float constants
    } else if (op < 40) {
      write(0x4800 + rng() % 0xC0, rng() % 4);  // fetch constants
    } else if (op < 50) {
      write(0x2100 + rng() % 3, rng());  // the per-draw vertex range
    } else if (op < 55) {
      write(0x5000 + rng() % 3, rng());
    } else if (op < 65) {
      // DRAW_INDX writes the initiator straight into the register file (no generation move).
      regs[0x2284] = (rng() % 4) | ((rng() % 5000) << 16);
    } else {
      const uint32_t shader = 1 + rng() % 3;
      Key key = dm::ZeroKey<Key>();
      key.generation = with_generation ? gen.value : 0;
      key.shader = shader;
      key.initiator = dm::InitiatorKeyBits(regs[0x2284]);
      uint64_t value = 0;
      const uint64_t fresh = StateFunction(regs, shader);
      if (memo.Find(key, value)) {
        ++hits;
        wrong += value != fresh;
      } else {
        memo.Store(key, fresh);
      }
    }
  }
  if (with_generation) {
    std::printf("  model: %llu hits, %llu wrong\n", (unsigned long long)hits,
                (unsigned long long)wrong);
    Expect(hits > 10000, "(d) the model hits often");
  }
  *wrong_out = wrong;
}

void CheckLine() {
  dm::Stats s;
  s.draws = 3000;
  s.generation_moves = 700;
  s.modification_hits = 2000;
  s.modification_misses = 1000;
  s.pipeline_hits = 1500;
  s.pipeline_misses = 1500;
  s.viewport_hits = 2500;
  s.viewport_misses = 500;
  s.resets = 1;
  const std::string line = dm::SummaryLine(s, P("state"), 30.2);
  Expect(line.find("Draw memo, last 30 s (fix 268, state on") == 0 &&
             line.find("3000 draws, 700 generation moves; draw state: modifications 2000 hits / "
                       "1000 misses (67%), pipeline 1500 / 1500 (50%), viewport 2500 / 500 "
                       "(83%); 1 resets") != std::string::npos,
         "(e) the 30 s line: " + line);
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
      Expect(false, "(f) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vkh =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!vk.empty() && !vkh.empty(), "(f) the assembled tree's files");
  const std::string write = Body(vk, "void VulkanCommandProcessor::WriteRegister(");
  InOrder(write,
          {"const bool constant_bits_changed =", "register_file_->values[index] != value;",
           "if (constant_bits_changed && xbox360ps5::draw_memo::MovesGeneration(index)) {",
           "draw_memo_generation_.Move();", "CommandProcessor::WriteRegister(index, value);"},
          "WriteRegister moves the generation before the base write");
  InOrder(vk,
          {"draw_memo_ranges::kFloatFirst == XE_GPU_REG_SHADER_CONSTANT_000_X",
           "draw_memo_ranges::kVtxIndexLast == XE_GPU_REG_VGT_INDX_OFFSET",
           "draw_memo_ranges::kFlushFetchLast == XE_GPU_REG_SHADER_CONSTANT_FLUSH_FETCH_2",
           "\"fix 268: the register ranges of register_table.inc\""},
          "the ranges checked against register_table.inc");
  const std::string draw = Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(");
  InOrder(draw,
          {"zpd_hybrid = zpd_hybrid_supported_", "draw_memo_settings_.on(xbox360ps5::draw_memo::kState)",
           "modification_key.generation = draw_memo_generation_.value;",
           "modification_key.vertex_shader = vertex_shader;",
           "modification_key.pixel_shader = pixel_shader;",
           "InitiatorKeyBits(", "modification_key.host_vertex_shader_type =",
           "modification_key.interpolator_mask = interpolator_mask;",
           "modification_key.ps_param_gen_pos = ps_param_gen_pos;",
           "modification_key.depth_control = normalized_depth_control.value;",
           "modification_key.color_mask = normalized_color_mask;",
           "render_target_cache_->IsDrawScaleNative()",
           "draw_memo_modifications_.Find(modification_key, modification_memo)",
           "vertex_shader_translation = modification_memo.vertex_translation;",
           "} else {", "GetCurrentVertexShaderModification(", "GetCurrentPixelShaderModification(",
           "pixel_shader_modification.pixel.zpd_total = 1;", "GetOrCreateTranslation(",
           "EnsureShadersTranslated(", "return false;", "draw_memo_modifications_.Store(",
           "}  // fix 268: the modifications memo missed", "GetSamplerBindingsAfterTranslation()"},
          "the modifications memo (only translated shaders kept, samplers still per draw)");
  InOrder(draw,
          {"render_target_cache_->last_update_render_pass_key();",
           "pipeline_key.generation = draw_memo_generation_.value;",
           "pipeline_key.vertex_translation = vertex_shader_translation;",
           "pipeline_key.pixel_translation = pixel_shader_translation;", "InitiatorKeyBits(",
           "pipeline_key.host_primitive_type =", "pipeline_key.host_vertex_shader_type =",
           "pipeline_key.primitive_reset =", "pipeline_key.depth_control =",
           "pipeline_key.color_mask = normalized_color_mask;",
           "pipeline_key.render_pass_key = render_pass_key.key;",
           "(zpd_hybrid ? 1u : 0u) | (viz_survey ? 2u : 0u)",
           "!draw_memo_pipeline_.Find(pipeline_key, pipeline)", "ConfigurePipeline(",
           "return false;", "draw_memo_pipeline_.Store(pipeline_key, pipeline);",
           "pipeline->creation_failed.load("},
          "the pipeline memo (stored after a successful ConfigurePipeline, failure still checked)");
  InOrder(draw,
          {"viewport_key.generation = draw_memo_generation_.value;",
           "viewport_key.scale_x = draw_resolution_scale_x;",
           "viewport_key.scale_y = draw_resolution_scale_y;",
           "viewport_key.render_pass_key = render_pass_key.key;",
           "!draw_memo_viewport_.Find(viewport_key, viewport_info)",
           "draw_util::GetViewportInfoArgs gviargs{};", "gviargs.SetupRegisterValues(",
           "draw_util::GetHostViewportInfo(&gviargs, viewport_info);",
           "draw_memo_viewport_.Store(viewport_key, viewport_info);",
           "}  // fix 268: the viewport memo missed", "UpdateDynamicState(viewport_info"},
          "the viewport memo");
  const std::string end = Body(vk, "bool VulkanCommandProcessor::EndSubmission(");
  Expect(end.find("DrawMemoRefresh();  // fix 268") != std::string::npos,
         "(f) the switch and the line at the end of a submission");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::DrawMemoRefresh() {");
  InOrder(refresh,
          {"std::chrono::seconds(1)", "XBOX360PS5_DATA_ROOT \"/draw-memo.txt\"", "dm::Parse(",
           "next != draw_memo_settings_", "dm::Describe(", "DrawMemoReset();", "window >= 30.0",
           "draw_memo_generation_.moves", "dm::SummaryLine("},
          "the switch at most once a second, logged and forgetting at a change, the 30 s line");
  InOrder(vk, {"render_target_cache_->ClearCache();", "DrawMemoReset();"},
          "cleared caches forget the memos");
  InOrder(vkh,
          {"#include \"xbox360ps5/draw_memo.hpp\"  // fix 268", "struct DrawMemoModificationKey {",
           "struct DrawMemoPipelineKey {", "struct DrawMemoViewportKey {",
           "xbox360ps5::draw_memo::Settings draw_memo_settings_;",
           "xbox360ps5::draw_memo::Generation draw_memo_generation_;", "void DrawMemoReset() {",
           "draw_memo_modifications_.Reset();", "draw_memo_pipeline_.Reset();",
           "draw_memo_viewport_.Reset();", "draw_memo_generation_.Move();"},
          "the members and the reset");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX268
  CheckParse();
  CheckGeneration();
  CheckMemo();
  uint64_t wrong_with = 0, wrong_without = 0;
  CheckModel(true, &wrong_with);
  CheckModel(false, &wrong_without);
  Expect(wrong_with == 0, "(d) with the generation the memo always gives the fresh answer");
  Expect(wrong_without > 0, "(d) without it the memo would give stale answers (the model bites)");
  CheckLine();
  CheckTree();
  if (failures) {
    std::printf("check-draw-memo: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: draw-state memo (fix 268)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("268-draw-state-memo") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 268 but xbox360ps5/draw_memo.hpp is missing\n");
    return 1;
  }
  std::printf("check-draw-memo: fix 268 left out, nothing to check\n");
  return 0;
#endif
}
