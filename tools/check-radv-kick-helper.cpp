// SPDX-License-Identifier: MIT
// Fix 245 (xbox360ps5/radv_kick_helper.hpp, radv-kick-helper.txt): a helper thread off the GPU
// command thread's core makes the first submission, so the PS5 RADV winsys's kick thread
// (sceAgcSuspendPoint) starts with the helper's CPUs instead of sharing the GPU thread's CPU.
//  (a) the file: absent = off on this image, "on"/"1", "off"/"0", the last wins, comments, CRLF,
//      junk counted; the start and helper lines word for word;
//  (b) the assembled tree: VulkanProvider::Create calls the helper right after the device is
//      chosen and before anything else is made with it; the helper reads the file, logs the
//      creating thread, returns when off, and otherwise runs one thread that places itself off
//      the GPU core (PlaceCallingThread(false)) before it submits an empty command buffer through
//      the device's queue lock, waits for its fence (5 s), cleans up, and is joined before the
//      provider goes on; only on the console (XE_PLATFORM_PS5).
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 245, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/radv_kick_helper.hpp")
#include "xbox360ps5/radv_kick_helper.hpp"
#define HAVE_FIX245 1
#else
#define HAVE_FIX245 0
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

#if HAVE_FIX245
namespace rk = xbox360ps5::radv_kick;
rk::Settings P(const std::string& text) { return rk::Parse(text.data(), text.size()); }

void CheckFile() {
  Expect(!rk::kDefaultOn && !rk::Settings().on, "(a) absent file: off on this image");
  Expect(!P("").on && P("").not_understood == 0, "(a) empty: off");
  Expect(P("on\r\n").on && P("1").on, "(a) on, 1");
  Expect(!P("on off").on && P("off on").on && !P("0").on, "(a) off, 0, the last wins");
  const rk::Settings j = P("on # off\nmaybe");
  Expect(j.on && j.not_understood == 1, "(a) comments and junk");
  const std::string start_on = rk::StartLine(P("on"), "/data/homebrew/PPSA83600/radv-kick-helper.txt",
                                             "cpu 5, priority 700, cpus 0x1ff3");
  Expect(start_on == "RADV kick thread (fix 245): on, a helper thread off the GPU core submits "
                     "first (from /data/homebrew/PPSA83600/radv-kick-helper.txt; 0 words not "
                     "understood); the Vulkan device was made on a thread with cpu 5, priority "
                     "700, cpus 0x1ff3",
         "(a) the start line (on): " + start_on);
  const std::string start_off = rk::StartLine(rk::Settings(), "the default (no file)", "cpu 0");
  Expect(start_off.find("RADV kick thread (fix 245): off, the first thread that submits makes it "
                        "(from the default (no file);") == 0,
         "(a) the start line (off): " + start_off);
  const std::string ok = rk::HelperLine(true, "cpu 7, priority 700, cpus 0x1ff3", "");
  Expect(ok == "RADV kick thread (fix 245): the helper submitted first from cpu 7, priority 700, "
               "cpus 0x1ff3; the driver's kick thread starts with those CPUs (unless the driver "
               "had submitted before)",
         "(a) the helper line: " + ok);
  Expect(rk::HelperLine(false, "?", "vkQueueSubmit").find("failed at vkQueueSubmit") != std::string::npos,
         "(a) the failure line names the step");
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts, const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(b) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string pv = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_provider.cc");
  Expect(!pv.empty(), "(b) the assembled tree's vulkan_provider.cc");
  const std::string helper = Body(pv, "void MakeRadvKickThreadOffGpuCore(VulkanDevice* const device) {");
  InOrder(helper,
          {"XBOX360PS5_DATA_ROOT \"/radv-kick-helper.txt\"", "rk::Parse(", "DescribeThread(creator",
           "rk::StartLine(", "if (!settings.on) {", "return;", "std::thread(", "PlaceCallingThread(false);",
           "DescribeThread(helper", "vkCreateCommandPool", "vkAllocateCommandBuffers",
           "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkCreateFence", "AcquireQueue(family, 0)",
           "vkQueueSubmit(queue.queue(), 1, &submit_info, fence)", "vkWaitForFences",
           "UINT64_C(5000000000)", "submitted = true;", "vkDestroyFence", "vkDestroyCommandPool",
           "}).join();", "rk::HelperLine("},
          "the helper: file, line, off returns, a placed thread submits once, waits, cleans up, joined");
  const std::string create = Body(pv, "std::unique_ptr<VulkanProvider> VulkanProvider::Create(");
  InOrder(create,
          {"VulkanDevice::CreateIfSupported(", "Couldn't choose a compatible Vulkan physical device",
           "#if XE_PLATFORM_PS5", "MakeRadvKickThreadOffGpuCore(provider->vulkan_device_.get());",
           "#endif", "UISamplers::Create(", "return provider;"},
          "the helper right after the device is chosen, before anything else uses it");
  const size_t guard = pv.find("#if XE_PLATFORM_PS5\nnamespace {\n// Fix 245");
  Expect(guard != std::string::npos && guard < pv.find("void MakeRadvKickThreadOffGpuCore"),
         "(b) the helper only on the console");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX245
  CheckFile();
  CheckTree();
  if (failures) {
    std::printf("check-radv-kick-helper: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: RADV kick thread helper (fix 245)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("245-radv-kick-helper") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 245 but radv_kick_helper.hpp is missing\n");
    return 1;
  }
  std::printf("check-radv-kick-helper: fix 245 left out, nothing to check\n");
  return 0;
#endif
}
