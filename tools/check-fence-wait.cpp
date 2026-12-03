// SPDX-License-Identifier: MIT
// Fix 244 (xbox360ps5/fence_wait.hpp, fence-wait.txt in the title folder): the GPU emulation
// thread's waits for a submission poll the fence instead of sleeping in the driver.
//  (a) the switch file: absent/empty = off, "spin"/"on"/"1", "off"/"0" (the last word wins),
//      "cap-ms N" clamped to 1-1000, comments, CRLF, junk counted; the switch line's words;
//  (b) Poll with a fake fence and clock: ends at the first "signalled" (one ask when it is already
//      done), at an error, or after the cap (then the caller waits as before), pauses between
//      asks, counts the asks; Stats and the 30 s line;
//  (c) a model of the driver's wait (PS5_Mesa radv_ps5_queue_wait_seq: 1.5 ms of checks, then
//      1 ms sleeps that the kernel's tick can stretch) against the poll, for Halo's waits of
//      0.5-6 ms: the poll ends within one ask of the GPU's end, the driver up to a sleep later;
//  (d) the assembled tree: the timeline polls only when its owner allowed it and the file says
//      spin, under the hang watch, falls back to vkWaitForFences after the cap, keeps today's
//      wait otherwise, and the error path; only VulkanCommandProcessor allows it (not the
//      presenter); the file is read at most once a second and logged at each change.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 244, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/fence_wait.hpp")
#include "xbox360ps5/fence_wait.hpp"
#define HAVE_FIX244 1
#else
#define HAVE_FIX244 0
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

#if HAVE_FIX244
namespace fw = xbox360ps5::fence_wait;

fw::Settings P(const std::string& text) { return fw::Parse(text.data(), text.size()); }

void CheckParse() {
  const fw::Settings d = P("");
  Expect(!d.spin && d.cap_ms == 50 && d.not_understood == 0, "(a) empty = off, cap 50 ms");
  Expect(!fw::Settings().spin, "(a) the default is off");
  Expect(P("spin\r\n").spin && P("on").spin && P("1").spin, "(a) spin, on, 1");
  Expect(!P("spin off").spin && P("off spin").spin, "(a) the last word wins");
  Expect(P("spin cap-ms 20").cap_ms == 20, "(a) cap-ms");
  Expect(P("spin cap-ms 0").cap_ms == 1 && P("spin cap-ms 99999").cap_ms == 1000,
         "(a) cap-ms clamped to 1-1000");
  const fw::Settings j = P("spin # comment cap-ms 5\nwhat cap-ms x");
  Expect(j.spin && j.cap_ms == 50 && j.not_understood == 3,
         "(a) comments, junk and a bad number counted (" + std::to_string(j.not_understood) + ")");
  Expect(P("spin") != P("spin cap-ms 20") && P("spin") == P("on"), "(a) equality");
  const std::string on = fw::Describe(P("spin"), "/data/homebrew/PPSA83600/fence-wait.txt", 12.5);
  Expect(on == "Fence wait (fix 244): spin; the GPU thread polls its fences (vkGetFenceStatus) and "
               "after 50 ms waits in the driver as before; 0 words not understood; from "
               "/data/homebrew/PPSA83600/fence-wait.txt at +12.5 s",
         "(a) the switch line (spin): " + on);
  const std::string off = fw::Describe(P(""), "the default (no file)", 1.0);
  Expect(off == "Fence wait (fix 244): off; the GPU thread waits in the driver (vkWaitForFences); "
                "0 words not understood; from the default (no file) at +1.0 s",
         "(a) the switch line (off): " + off);
}

struct FakeFence {
  uint64_t now = 0, done_at = 0, ask_ns = 800, pause_ns = 40;
  int error_after = -1, asked = 0, paused = 0;
};
fw::Outcome PollFake(FakeFence& f, uint64_t cap_ns, uint64_t* asks) {
  return fw::Poll(
      [&]() {
        f.now += f.ask_ns;
        ++f.asked;
        if (f.error_after >= 0 && f.asked > f.error_after) return -1;
        return f.now >= f.done_at ? 1 : 0;
      },
      [&]() { return f.now; }, [&]() { f.now += f.pause_ns, ++f.paused; }, cap_ns, asks);
}

void CheckPoll() {
  uint64_t asks = 0;
  FakeFence done;
  Expect(PollFake(done, 50000000, &asks) == fw::Outcome::kPolled && asks == 1 && done.paused == 0,
         "(b) an already signalled fence: one ask, no pause");
  FakeFence later;
  later.done_at = 2000000;  // 2 ms
  asks = 0;
  Expect(PollFake(later, 50000000, &asks) == fw::Outcome::kPolled, "(b) signalled later: polled");
  Expect(later.now >= later.done_at && later.now - later.done_at <= later.ask_ns + later.pause_ns,
         "(b) the poll ends within one ask of the GPU's end");
  Expect(asks == uint64_t(later.asked) && later.paused == later.asked - 1, "(b) asks and pauses");
  FakeFence stuck;
  stuck.done_at = UINT64_MAX;
  asks = 0;
  Expect(PollFake(stuck, 50000000, &asks) == fw::Outcome::kFellBack && stuck.now >= 50000000 &&
             stuck.now < 50000000 + 2 * (stuck.ask_ns + stuck.pause_ns),
         "(b) a fence still busy after the cap: the caller waits as before");
  FakeFence lost;
  lost.done_at = UINT64_MAX;
  lost.error_after = 3;
  asks = 0;
  Expect(PollFake(lost, 50000000, &asks) == fw::Outcome::kError && asks == 4,
         "(b) an error (device lost) ends the poll at once");
  fw::Stats s;
  s.Note(fw::Outcome::kPolled, 2000000, 10);
  s.Note(fw::Outcome::kPolled, 4000000, 30);
  s.Note(fw::Outcome::kFellBack, 60000000, 2);
  s.Note(fw::Outcome::kError, 1000, 1);
  const std::string line = fw::SummaryLine(s, true, 30.0);
  Expect(line == "Fence wait, last 30 s (fix 244, spin): 4 waits, 2.2 ms/s, the longest 60.00 ms; "
                 "2 ended by polling, 1 waited in the driver after the cap, 1 errors; 11 asks a wait",
         "(b) the 30 s line: " + line);
}

// (c) When the waiter learns of the GPU's end, from the wait's start, for a GPU end at t.
uint64_t DriverWaitEnd(uint64_t t, uint64_t sleep_ns) {
  const uint64_t spin = 1500000;
  if (t <= spin) return t;
  uint64_t at = spin;
  while (at < t) at += sleep_ns;  // each sleep at least 1 ms (the tick may make it longer)
  return at;
}
void CheckModel() {
  for (uint64_t sleep_ns : {uint64_t(1000000), uint64_t(2000000)}) {
    double late_driver = 0, late_poll = 0;
    int n = 0;
    for (uint64_t t = 500000; t <= 6000000; t += 37000, ++n) {
      late_driver += double(DriverWaitEnd(t, sleep_ns) - t);
      FakeFence f;
      f.done_at = t;
      uint64_t asks = 0;
      PollFake(f, 50000000, &asks);
      late_poll += double(f.now - t);
    }
    late_driver /= n;
    late_poll /= n;
    std::printf("  model: waits of 0.5-6 ms, driver sleep %.0f ms: %.3f ms late in the driver, "
                "%.4f ms late polling\n",
                sleep_ns / 1e6, late_driver / 1e6, late_poll / 1e6);
    Expect(late_poll < 0.001e6, "(c) polling ends within a microsecond of the GPU's end");
    Expect(late_driver > 0.25e6, "(c) the driver's sleeps end later than the GPU on average");
  }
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
      Expect(false, "(d) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string tl = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_gpu_completion_timeline.cc");
  const std::string tlh = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_gpu_completion_timeline.h");
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string pr = ReadText(".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_presenter.cc");
  Expect(!tl.empty() && !tlh.empty() && !vk.empty() && !pr.empty(), "(d) the assembled tree's files");
  const std::string await = Body(tl, "void VulkanGPUCompletionTimeline::AwaitSubmissionImpl(");
  InOrder(await,
          {"VkResult fence_wait_result = VK_NOT_READY;", "#if XE_PLATFORM_PS5",
           "if (fence_wait_spin_allowed_) {", "FenceWaitRefresh();", "if (fence_wait.spin) {",
           "hang_watch::InCall in_call(\"fence\");", "vkGetFenceStatus", "fw::Poll(",
           "if (status == VK_SUCCESS) return 1;", "if (status == VK_NOT_READY) return 0;",
           "fence_wait_result = status;", "__builtin_ia32_pause();",
           "uint64_t(fence_wait.cap_ms) * 1000000u", "if (outcome == fw::Outcome::kPolled) {",
           "fence_wait_result = VK_SUCCESS;", "if (outcome == fw::Outcome::kFellBack) {",
           "vkWaitForFences", "FenceWait().stats.Note(outcome", "#endif",
           "if (fence_wait_result == VK_NOT_READY) {", "vkWaitForFences",
           "frame_cost::AddFenceWait(", "if (fence_wait_result != VK_SUCCESS) {",
           "VK_ERROR_DEVICE_LOST", "SetLost();", "return;", "free_fences_.push_back("},
          "the poll, its fallback, today's wait and the error path in AwaitSubmissionImpl");
  const std::string refresh = Body(tl, "const xbox360ps5::fence_wait::Settings& FenceWaitRefresh() {");
  InOrder(refresh,
          {"std::chrono::seconds(1)", "XBOX360PS5_DATA_ROOT \"/fence-wait.txt\"", "fw::Parse(",
           "next != state.settings", "fw::Describe(", "window >= 30.0",
           "state.settings.spin || state.stats.waits", "fw::SummaryLine("},
          "the switch file at most once a second, logged at a change, the 30 s line");
  Expect(tlh.find("void set_fence_wait_spin_allowed(bool allowed) { fence_wait_spin_allowed_ = allowed; }") !=
                 std::string::npos &&
             tlh.find("bool fence_wait_spin_allowed_ = false;") != std::string::npos,
         "(d) the timeline's switch, off unless its owner allows it");
  const std::string ctor = Body(vk, "VulkanCommandProcessor::VulkanCommandProcessor(");
  Expect(ctor.find("completion_timeline_.set_fence_wait_spin_allowed(true);") != std::string::npos,
         "(d) the GPU emulation's timeline allows it");
  Expect(pr.find("set_fence_wait_spin_allowed") == std::string::npos,
         "(d) the presenter's timelines never poll");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX244
  CheckParse();
  CheckPoll();
  CheckModel();
  CheckTree();
  if (failures) {
    std::printf("check-fence-wait: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: fence wait by polling (fix 244)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("244-fence-wait-spin") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 244 but xbox360ps5/fence_wait.hpp is missing\n");
    return 1;
  }
  std::printf("check-fence-wait: fix 244 left out, nothing to check\n");
  return 0;
#endif
}
