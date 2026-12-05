// SPDX-License-Identifier: MIT
// Fix 280 (TEST ONLY, xbox360ps5/memexport_marker_probe.hpp): how far behind the GPU is when the
// guest touches a deferred memexport period. Checked here:
//  (a) memexport-marker-probe.txt: on/off/1/0, comments, CR LF, any case, unknown words; absent
//      means off;
//  (b) the marker compare across the sequence wrap; the 0-2 / 2-8 / 8+ ms buckets' edges;
//  (c) a waited touch's accounting: no marker, complete already, not submitted, completed during
//      the wait (bucket and average), not seen before the end; the whole wait's buckets;
//  (d) the 30 s line word for word, and the counters start over;
//  (e) the label guard refuses candidate and release labels (the header's static_assert);
//  (f) the assembled tree: the marker after fix 235's pre-copy barrier and before transfer ->
//      host, recorded at a deferral with new exports; the touch reads the marker before its wait
//      and polls it in the wait; the GPU thread sees markers at its serve points (the proof that
//      the host sees the word at all); the switch read once a second at a submission's end.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 280, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_marker_probe.hpp")
#include "xbox360ps5/memexport_marker_probe.hpp"
#define HAVE_FIX280 1
#else
#define HAVE_FIX280 0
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

#if HAVE_FIX280
namespace mp = xbox360ps5::marker_probe;

mp::Settings P(const std::string& t) { return mp::Parse(t.data(), t.size()); }

void CheckParse() {
  Expect(!P("").on && P("on").on && P("ON\r\n").on && P("1").on && !P("on off").on &&
             !P("0").on,
         "(a) on/off/1/0, the last wins, any case, CR LF");
  const mp::Settings s = P("on # off\nfast");
  Expect(s.on && s.not_understood == 1, "(a) a comment, an unknown word");
  std::string from;
  Expect(!mp::LoadSwitch("no-such-dir-280/memexport-marker-probe.txt", &from).on &&
             from == "the default (no file)",
         "(a) no file: off");
}

void CheckMath() {
  Expect(mp::Reached(5, 5) && mp::Reached(6, 5) && !mp::Reached(4, 5) &&
             mp::Reached(2, 0xFFFFFFFEu) && !mp::Reached(0xFFFFFFFEu, 2),
         "(b) markers compare across the wrap");
  Expect(mp::Bucket(0) == 0 && mp::Bucket(1999999) == 0 && mp::Bucket(2000000) == 1 &&
             mp::Bucket(7999999) == 1 && mp::Bucket(8000000) == 2,
         "(b) 0-2 / 2-8 / 8+ ms");
}

void CheckLine() {
  mp::State s;
  const uint64_t ms = 1000000;
  s.recorded = 1800;
  s.seen_complete = 1790;
  mp::NoteTouch(s, false, false, false, UINT64_MAX, 1 * ms);   // no marker
  mp::NoteTouch(s, true, true, true, UINT64_MAX, 3 * ms);      // complete already
  mp::NoteTouch(s, true, false, false, 1 * ms, 10 * ms);       // not submitted, done at 1 ms
  mp::NoteTouch(s, true, false, true, 5 * ms, 12 * ms);        // done at 5 ms
  mp::NoteTouch(s, true, false, true, 9 * ms, 16 * ms);        // done at 9 ms
  mp::NoteTouch(s, true, false, true, UINT64_MAX, 15 * ms);    // never seen
  const std::string line = mp::Line(s, 30.0);
  Expect(line ==
             "Memexport marker probe (fix 280, TEST ONLY), last 30 s: markers recorded 1800, "
             "seen complete later by the GPU thread 1790; waited touches 6: no marker in the "
             "deferral 1, marker A already complete 1, A's submission not handed to the queue yet "
             "1; A completed during the wait after 0-2 ms 1, 2-8 ms 1, 8+ ms 1 (5.00 ms on "
             "average), not seen before the wait ended 1; the whole wait took 0-2 ms 1, 2-8 ms 1, "
             "8+ ms 4 (9.50 ms on average)",
         "(c, d) the line: " + line);
  Expect(s.touches == 0 && s.recorded == 0 && s.close_took[2] == 0,
         "(d) the counters start over");
}

void CheckLabels() {
  namespace mb = xbox360ps5::memexport_batch;
  Expect(mb::ShippingLabel("1.0.10_candidate_2") && mb::ShippingLabel("1.0.10") &&
             !mb::ShippingLabel("1.0.10-work-fix280"),
         "(e) the label guard refuses candidates and releases, allows this work label");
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
  Expect(!vk.empty() && !vkh.empty(), "(f) the tree's files");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportDefer("),
          {"++wt_window_.deferred[", "if (XE_UNLIKELY(mp_on_)) {", "MarkerProbeRecord(!was);",
           "return true;"},
          "the marker at a deferral that succeeded");
  InOrder(Body(vk, "void VulkanCommandProcessor::MarkerProbeRecord(bool new_deferral) {"),
          {"if (new_deferral) {", "probe.marker.store(0", "mb_batch_.exports() == mp_last_exports_",
           "BeginSubmission(true)", "shared_memory_->Use(VulkanSharedMemory::Usage::kRead);",
           "SubmitBarriers(true);", "deferred_command_buffer_.CmdVkFillBuffer(mp_buffer_, 0, 4, mp_seq_);",
           "VK_PIPELINE_STAGE_TRANSFER_BIT,", "VK_PIPELINE_STAGE_HOST_BIT,", "SubmitBarriers(true);",
           "probe.marker_sub.store(GetCurrentSubmission()", "probe.marker.store(mp_seq_"},
          "the marker after the exports' barrier, then transfer -> host, A published last");
  const std::string hook = Body(vk, "void VulkanCommandProcessor::MemexportTouchHook(");
  InOrder(hook,
          {"const uint64_t wait_start =", "probe.marker.load(", "probe_complete = mprobe::Reached(*probe_word, probe_a);",
           "probe.upcoming.load(", "result = wt::Touch(", "[&](uint32_t round) {",
           "mprobe::Reached(*probe_word, probe_a)", "probe_done_ns = xbox360ps5::frame_cost::NowNs() - wait_start;",
           "mt::hook_step = 6;", "if (probe_on && result == wt::TouchResult::kWaited) {",
           "mprobe::NoteTouch(probe, probe_a != 0, probe_complete, probe_submitted, probe_done_ns,"},
          "the touch: before the wait, polled in the wait, noted after");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchServe(bool idle_point) {"),
          {"if (XE_UNLIKELY(mp_on_)) {", "MarkerProbeSee();", "if (!gate.deferred.load("},
          "the GPU thread sees markers at every serve point, deferred or not");
  InOrder(Body(vk, "void VulkanCommandProcessor::MarkerProbeSee() {"),
          {"probe.upcoming.store(GetCurrentSubmission()", "const uint32_t word = *mp_word_;",
           "probe.seen_complete.fetch_add(word - mp_seen_"},
          "markers seen complete are counted");
  InOrder(vk,
          {"MemexportWaitTouchRefresh();  // fix 278", "MarkerProbeRefresh();  // fix 280"},
          "the refresh at a submission's end");
  Expect(vk.find("XBOX360PS5_DATA_ROOT \"/memexport-marker-probe.txt\"") != std::string::npos &&
             vkh.find("bool mp_on_ = false;") != std::string::npos,
         "(f) the switch file, off by default");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX280
  CheckParse();
  CheckMath();
  CheckLine();
  CheckLabels();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-marker-probe: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: memexport marker probe (fix 280, TEST ONLY)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("280-memexport-marker-probe") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 280 but memexport_marker_probe.hpp is missing\n");
    return 1;
  }
  std::printf("check-memexport-marker-probe: fix 280 left out, nothing to check\n");
  return 0;
#endif
}
