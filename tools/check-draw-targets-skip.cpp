// SPDX-License-Identifier: MIT
// Fix 270 (xbox360ps5/draw_memo.hpp, the word "targets" in draw-memo.txt): the render-target
// cache's Update is skipped for a draw whose draw-state generation and other Update inputs equal
// the last Update's, while nothing else changed the render targets' state.
//  (a) eligibility: only the host render-target path, only with clipping on (with
//      PA_CL_CLIP_CNTL.clip_disable the extent estimator may run the vertex shader on the CPU);
//  (b) a model: random register writes, resolves, trims, submission ends and completions and
//      draws; the render targets' state with the skip equals the state with every Update run
//      (a register change, a resolve and a submission boundary each force the Update again), and
//      without the forgetting it would not;
//  (c) the switch word and the 30 s line's part;
//  (d) the assembled tree: the key fields, the skip only after Find, a failed Update forgets, the
//      ineligible draw forgets, and the resolve, the completed submission, the submission's end,
//      the trim and the cleared caches forget.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 270, but fails when SOURCES.json lists it.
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
#endif
#if defined(XBOX360PS5_DRAW_MEMO_TARGETS)
#define HAVE_FIX270 1
#else
#define HAVE_FIX270 0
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

#if HAVE_FIX270
namespace dm = xbox360ps5::draw_memo;

void CheckEligible() {
  Expect(dm::TargetsUpdateSkippable(true, false), "(a) host render targets, clipping on");
  Expect(!dm::TargetsUpdateSkippable(true, true), "(a) not with clip_disable");
  Expect(!dm::TargetsUpdateSkippable(false, false), "(a) not on the interlock path");
}

// (b): the render-target cache as a state machine. Update(state) makes the targets match the
// draw state; a resolve or a submission's end may change what the targets hold (a transfer
// needed again, a layout changed), modelled as a "dirty" counter Update must clear.
struct Targets {
  uint64_t configured_for = 0;  // the draw state the last Update set up
  bool clean = false;           // nothing else touched them since
  uint64_t updates = 0;
  void Update(uint64_t state) {
    configured_for = state;
    clean = true;
    ++updates;
  }
  bool Good(uint64_t state) const { return configured_for == state && clean; }
};

uint64_t RunModel(bool forget, uint64_t* skipped_out) {
  std::mt19937 rng(270);
  dm::Generation gen;
  struct Key {
    uint64_t generation;
    uint32_t color_mask;
    uint32_t window;
  };
  dm::Memo<Key, bool> memo;
  Targets targets;
  uint32_t state_reg = 0;
  uint64_t bad = 0, skipped = 0;
  for (int step = 0; step < 100000; ++step) {
    const uint32_t op = rng() % 100;
    if (op < 6) {
      const uint32_t v = rng() % 3;
      gen.OnWrite(0x2001, state_reg, v);  // RB_SURFACE_INFO
      state_reg = v;
    } else if (op < 25) {
      gen.OnWrite(0x4000 + rng() % 0x800, 1, 2);  // constants: no move
    } else if (op < 27) {
      targets.clean = false;  // a resolve
      if (forget) memo.Reset();
    } else if (op < 29) {
      targets.clean = false;  // the submission ends (render pass ended, transfers next time)
      if (forget) memo.Reset();
    } else if (op < 30) {
      targets.clean = false;  // a trim destroyed render targets
      if (forget) memo.Reset();
    } else {
      const uint32_t color_mask = rng() % 2;
      const uint64_t state = (uint64_t(state_reg) << 8) | color_mask;
      Key key = dm::ZeroKey<Key>();
      key.generation = gen.value;
      key.color_mask = color_mask;
      bool same = false;
      if (memo.Find(key, same)) {
        ++skipped;
      } else {
        targets.Update(state);
        memo.Store(key, true);
      }
      bad += !targets.Good(state);
    }
  }
  *skipped_out = skipped;
  return bad;
}

void CheckModel() {
  uint64_t skipped = 0, skipped_broken = 0;
  const uint64_t bad = RunModel(true, &skipped);
  const uint64_t bad_broken = RunModel(false, &skipped_broken);
  std::printf("  model: %llu Updates skipped, %llu draws with wrong targets\n",
              (unsigned long long)skipped, (unsigned long long)bad);
  Expect(bad == 0, "(b) with the skip every draw finds its targets set up");
  Expect(skipped > 10000, "(b) the skip happens often");
  Expect(bad_broken > 0, "(b) without forgetting at resolves and submission ends it would not");
}

void CheckSwitch() {
  const std::string t = "targets";
  const dm::Settings s = dm::Parse(t.data(), t.size());
  Expect(s.on(dm::kTargets) && s.pieces == dm::kTargets && s.not_understood == 0,
         "(c) the word targets");
  Expect((dm::KnownPieces() & dm::kTargets) != 0, "(c) all includes targets");
  dm::Stats st;
  st.targets_skipped = 600;
  st.targets_updated = 400;
  st.targets_not_eligible = 20;
  st.targets_forgotten = 70;
  const std::string line = dm::SummaryLine(st, s, 30.0);
  Expect(line.find("fix 270, targets on") != std::string::npos &&
             line.find("render-target updates: 600 skipped, 400 run (60% skipped), 20 not "
                       "skippable (interlock or clipping off), 70 times forgotten") !=
                 std::string::npos,
         "(c) the 30 s line: " + line);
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
      Expect(false, "(d) " + what + ": \"" + p + "\" not found in order");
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
  Expect(!vk.empty() && !vkh.empty(), "(d) the assembled tree's files");
  InOrder(Body(vk, "bool VulkanCommandProcessor::IssueDrawInner("),
          {"render_target_cache_->GetWindowOffsetTiles(",
           "draw_memo_settings_.on(xbox360ps5::draw_memo::kTargets)",
           "TargetsUpdateSkippable(", "RenderTargetCache::Path::kHostRenderTargets",
           "regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable != 0",
           "++draw_memo_stats_.targets_not_eligible;",
           "targets_key.generation = draw_memo_generation_.value;",
           "targets_key.rasterization_done =", "targets_key.depth_control =",
           "targets_key.color_mask = normalized_color_mask;",
           "targets_key.window_offset_tiles = window_offset_tiles;",
           "if (targets_memo && draw_memo_targets_.Find(targets_key, targets_same)) {",
           "++draw_memo_stats_.targets_skipped;", "} else {", "render_target_cache_->Update(",
           "draw_memo_targets_.Reset();", "return false;",
           "draw_memo_targets_.Store(targets_key, true);", "++draw_memo_stats_.targets_updated;",
           "} else {", "draw_memo_targets_.Reset();", "}  // fix 270: the Update ran",
           "render_target_cache_->last_update_render_pass_key();"},
          "the skip around Update");
  InOrder(Body(vk, "bool VulkanCommandProcessor::IssueCopy("),
          {"DrawMemoForgetTargets();", "render_target_cache_->Resolve("},
          "a resolve forgets");
  InOrder(vk, {"render_target_cache_->CompletedSubmissionUpdated();", "DrawMemoForgetTargets();"},
          "a completed submission forgets");
  InOrder(vk, {"render_target_cache_->EndSubmission();", "DrawMemoForgetTargets();"},
          "the end of a submission forgets");
  InOrder(vk, {"DrawMemoForgetTargets();", "render_target_cache_->TrimUnusedRenderTargetsVulkan("},
          "a trim forgets");
  InOrder(vkh,
          {"struct DrawMemoTargetsKey {", "draw_memo_targets_;", "void DrawMemoForgetTargets() {",
           "draw_memo_targets_.Reset();", "++draw_memo_stats_.targets_forgotten;",
           "void DrawMemoReset() {", "draw_memo_targets_.Reset();  // fix 270"},
          "the members, the forgetting and the reset (cleared caches, switch changes)");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX270
  CheckEligible();
  CheckModel();
  CheckSwitch();
  CheckTree();
  if (failures) {
    std::printf("check-draw-targets-skip: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: render-target update skip (fix 270)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("270-draw-targets-skip") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 270 but draw_memo.hpp has no targets piece\n");
    return 1;
  }
  std::printf("check-draw-targets-skip: fix 270 left out, nothing to check\n");
  return 0;
#endif
}
