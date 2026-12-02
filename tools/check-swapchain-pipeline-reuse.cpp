// SPDX-License-Identifier: MIT
// Fix 218 (tools/source-1.0.2/fixes/218-swapchain-pipeline-reuse.patch, split out of fix 213's
// review, PR #106): VulkanPresenter::PaintAndPresentImpl keeps the final pass's swapchain pipeline
// per render-pass format (PaintContext::GuestOutputPaintPipeline::swapchain_format) and destroys it
// only when that format changes, after waiting for the last paint's submission. The 1.0.2 tree
// never assigned swapchain_format, so it stayed VK_FORMAT_UNDEFINED: every paint took the
// "format changed" branch, waited for the previous paint (fix 146e counts it under image waits),
// destroyed the pipeline and created it again.
// The check has two parts:
//  (a) a model of that branch, paint after paint, with and without the assignment: one creation
//      for a whole session at one format, one more per format change, and no wait at steady
//      state; without the assignment a wait, a destruction and a creation every paint;
//  (b) the assembled tree: the format check and its wait are still there, the assignment follows
//      the creation of the swapchain pipeline (before the null check, so a failed creation is
//      retried as before), and the field is the one the check compares.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace {

int failures = 0;
void Expect(bool cond, const char* what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

std::string Read(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  std::string raw = s.str(), out;
  out.reserve(raw.size());
  for (char c : raw)
    if (c != '\r') out += c;
  return out;
}

// The branch of PaintAndPresentImpl, as a model: `format` is the render pass's format this paint.
struct Model {
  bool assign;               // fix 218's line
  bool pipeline = false;     // swapchain_pipeline != VK_NULL_HANDLE
  int kept_format = 0;       // swapchain_format (0: VK_FORMAT_UNDEFINED)
  int waits = 0, destroys = 0, creates = 0;
  void Paint(int format, bool creation_fails = false) {
    if (pipeline && kept_format != format) {
      ++waits;     // AwaitSubmissionAndUpdateCompleted(guest_output_image_paint_last_submission)
      ++destroys;  // vkDestroyPipeline
      pipeline = false;
    }
    if (!pipeline) {
      ++creates;   // CreateGuestOutputPaintPipeline
      pipeline = !creation_fails;
      if (assign) kept_format = format;
    }
  }
};

void CheckModel() {
  const int kB8G8R8A8 = 44, kA2B10G10R10 = 64;
  Model old_tree{false};
  Model fixed{true};
  for (int paint = 0; paint < 600; ++paint) {
    old_tree.Paint(kB8G8R8A8);
    fixed.Paint(kB8G8R8A8);
  }
  Expect(old_tree.creates == 600 && old_tree.destroys == 599 && old_tree.waits == 599,
         "(a) without the assignment every paint waits, destroys and creates the pipeline");
  Expect(fixed.creates == 1 && fixed.destroys == 0 && fixed.waits == 0,
         "(a) with it, one creation for a session at one format and no wait");
  fixed.Paint(kA2B10G10R10);
  fixed.Paint(kA2B10G10R10);
  Expect(fixed.creates == 2 && fixed.destroys == 1 && fixed.waits == 1,
         "(a) a format change still waits, destroys and creates once");
  Model failing{true};
  failing.Paint(kB8G8R8A8, true);
  failing.Paint(kB8G8R8A8);
  Expect(failing.creates == 2 && failing.pipeline && failing.waits == 0,
         "(a) a failed creation is retried at the next paint");
}

void CheckTree() {
  const std::string vpc = Read(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_presenter.cc");
  const std::string vph = Read(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_presenter.h");
  Expect(!vpc.empty() && !vph.empty(), "(b) vulkan_presenter.cc and .h read");
  Expect(vph.find("VkFormat swapchain_format = VK_FORMAT_UNDEFINED;") != std::string::npos,
         "(b) GuestOutputPaintPipeline keeps the swapchain pipeline's format");
  const size_t check = vpc.find(
      "if (swapchain_effect_pipeline.swapchain_pipeline != VK_NULL_HANDLE &&\n"
      "            swapchain_effect_pipeline.swapchain_format !=\n"
      "                paint_context_.swapchain_render_pass_format) {");
  const size_t wait = vpc.find(
      "paint_context_.completion_timeline.AwaitSubmissionAndUpdateCompleted(\n"
      "              paint_context_.guest_output_image_paint_last_submission);",
      check == std::string::npos ? 0 : check);
  Expect(check != std::string::npos && wait != std::string::npos && wait - check < 600,
         "(b) a format change still waits for the last paint and destroys the pipeline");
  const size_t create = vpc.find(
      "swapchain_effect_pipeline.swapchain_pipeline =\n"
      "              CreateGuestOutputPaintPipeline(\n"
      "                  swapchain_effect, paint_context_.swapchain_render_pass);",
      check == std::string::npos ? 0 : check);
  const size_t assign = vpc.find(
      "swapchain_effect_pipeline.swapchain_format =\n"
      "              paint_context_.swapchain_render_pass_format;",
      create == std::string::npos ? 0 : create);
  const size_t null_check = vpc.find(
      "if (swapchain_effect_pipeline.swapchain_pipeline == VK_NULL_HANDLE) {\n"
      "            guest_output_flow.effect_count = 0;",
      create == std::string::npos ? 0 : create);
  Expect(create != std::string::npos && assign != std::string::npos && null_check != std::string::npos &&
             assign < null_check && assign - create < 600,
         "(b) the new swapchain pipeline's format is kept right after its creation");
  size_t count = 0;
  for (size_t at = vpc.find("swapchain_effect_pipeline.swapchain_format ="); at != std::string::npos;
       at = vpc.find("swapchain_effect_pipeline.swapchain_format =", at + 1))
    ++count;
  Expect(count == 1, "(b) the format is set in one place");
}

}  // namespace

int main() {
  CheckModel();
  CheckTree();
  if (failures) {
    std::printf("check-swapchain-pipeline-reuse: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-swapchain-pipeline-reuse: ok\n");
  return 0;
}
