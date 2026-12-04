// SPDX-License-Identifier: MIT
// Fix 267 (TEST ONLY, xbox360ps5/memexport_coher_probe.hpp): counts what each COHER_STATUS_HOST
// handshake names against fix 235's pending exported bytes, without changing anything.
//  (a) the size buckets (0, <=4 KiB, 4-64 KiB, 64 KiB-1 MiB, 1-16 MiB, >16 MiB, whole memory
//      from 511 MiB and 0xFFFFFFFF) and the two readings of base/size (bytes, 256-byte units),
//      clamped to 512 MiB of physical memory;
//  (b) Note with fix 235's real Batch::Overlaps: handshakes, those with bytes pending (= the
//      closes today), overlap as bytes and as units, the closes an overlap filter would skip,
//      the action bits, the top (base, size) pairs and the rest; nothing pending counts no close;
//  (c) the 30 s line word for word;
//  (d) ShippingLabel refuses candidate and release labels (the header's static_assert);
//  (e) the assembled tree: MakeCoherent passes the range and action bits to OnCoherProbe right
//      before fix 235's close at COHER (which still closes as before), the GPU thread counts with
//      the same "pending" test as the close (batch not empty, no close running) and fix 235's
//      Overlaps, and logs the line in the 30 s summary and starts over, with no other effect.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 267, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_coher_probe.hpp")
#include "xbox360ps5/memexport_coher_probe.hpp"
#define HAVE_FIX267 1
#else
#define HAVE_FIX267 0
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

#if HAVE_FIX267
namespace cp = xbox360ps5::coher_probe;
namespace mb = xbox360ps5::memexport_batch;

void CheckBuckets() {
  Expect(cp::BucketOf(0) == cp::kZero && cp::BucketOf(1) == cp::kUpTo4K &&
             cp::BucketOf(4096) == cp::kUpTo4K && cp::BucketOf(4097) == cp::kUpTo64K &&
             cp::BucketOf(65536) == cp::kUpTo64K && cp::BucketOf(65537) == cp::kUpTo1M &&
             cp::BucketOf(1u << 20) == cp::kUpTo1M && cp::BucketOf((1u << 20) + 1) == cp::kUpTo16M &&
             cp::BucketOf(16u << 20) == cp::kUpTo16M && cp::BucketOf((16u << 20) + 1) == cp::kOver16M &&
             cp::BucketOf((511u << 20) - 1) == cp::kOver16M && cp::BucketOf(511u << 20) == cp::kWhole &&
             cp::BucketOf(0xFFFFFFFFu) == cp::kWhole,
         "(a) the size buckets");
  const cp::Range b = cp::AsBytes(0x03A44380, 573440);
  Expect(b.start == 0x03A44380 && b.length == 573440, "(a) bytes: Halo's export range as is");
  const cp::Range m = cp::AsBytes(0xA3A44380, 0x100);
  Expect(m.start == 0x03A44380 && m.length == 0x100, "(a) a mirror address folds into 512 MiB");
  const cp::Range w = cp::AsBytes(0, 0xFFFFFFFF);
  Expect(w.start == 0 && w.length == (1u << 29), "(a) whole memory clamps to 512 MiB");
  const cp::Range u = cp::As256(0x0003A443, 0x00000890);
  Expect(u.start == 0x03A44300 && u.length == 0x89000, "(a) 256-byte units");
  const cp::Range e = cp::AsBytes(0x1FFFF000, 0x10000);
  Expect(e.start == 0x1FFFF000 && e.length == 0x1000, "(a) a range past the end clamps");
}

void CheckNote() {
  mb::Batch batch;
  const mb::Range range{0x03A44380, 573440};
  std::vector<mb::Piece> fresh;
  batch.Add(&range, 1, 1, &fresh);
  auto overlaps = [&](uint32_t start, uint32_t length) { return batch.Overlaps(start, length); };
  Expect(batch.Overlaps(0x03A44380, 4) && !batch.Overlaps(0x00100000, 4096),
         "(b) the batch holds Halo's range");
  cp::Stats s;
  cp::Note(s, 0, 0xFFFFFFFF, cp::kVcTc, true, overlaps);             // whole memory: meets
  cp::Note(s, 0x00100000, 0x1000, cp::kTc, true, overlaps);          // elsewhere: no overlap
  cp::Note(s, 0x03A50000, 0x100, cp::kVc, true, overlaps);           // inside as bytes only
  cp::Note(s, 0x0003A500, 0x00000001, cp::kTc, true, overlaps);      // inside only as units
  cp::Note(s, 0x00100000, 0x1000, cp::kTc, false, overlaps);         // nothing pending
  Expect(s.cohers == 5 && s.with_pending == 4, "(b) handshakes and those with bytes pending");
  Expect(s.meet_bytes == 2 && s.meet_256 == 2,
         "(b) overlap as bytes (" + std::to_string(s.meet_bytes) + ") and as units (" +
             std::to_string(s.meet_256) + ")");
  Expect(s.SkipBytes() == 2 && s.Skip256() == 2, "(b) closes a filter would skip");
  Expect(s.buckets[cp::kWhole] == 1 && s.buckets[cp::kUpTo4K] == 4, "(b) sizes");
  Expect(s.actions[cp::kTc] == 3 && s.actions[cp::kVc] == 1 && s.actions[cp::kVcTc] == 1 &&
             s.actions[cp::kNone] == 0,
         "(b) actions");
  Expect(s.tops[1].base == 0x00100000 && s.tops[1].count == 2 && s.other_ranges == 0,
         "(b) the same (base, size) counts in one slot");
  for (uint32_t i = 0; i < 10; ++i) cp::Note(s, 0x01000000 + i * 0x1000, 0x1000, cp::kTc, false, overlaps);
  Expect(s.other_ranges == 8, "(b) past six pairs, the rest is counted apart (" +
                                  std::to_string(s.other_ranges) + ")");
}

void CheckLine() {
  cp::Stats s;
  auto none = [](uint32_t, uint32_t) { return false; };
  auto all = [](uint32_t, uint32_t) { return true; };
  for (int i = 0; i < 3; ++i) cp::Note(s, 0, 0xFFFFFFFF, cp::kVcTc, true, all);
  cp::Note(s, 0x00100000, 0x1000, cp::kTc, true, none);
  const std::string line = cp::Line(s, 30.0);
  const std::string want =
      "Memexport COHER probe (fix 267, TEST ONLY), last 30 s: 4 COHERs (0.1/s), 4 with fix 235 "
      "bytes pending (closes today); sizes as bytes: 0 0, <=4 KiB 1, 4-64 KiB 0, 64 KiB-1 MiB 0, "
      "1-16 MiB 0, >16 MiB 0, whole memory 3; actions: none 0, TC 1, VC 0, VC|TC 3; meet pending "
      "bytes: 3 as bytes, 3 as 256-byte units; an overlap filter would skip 1 (bytes) / 1 (units) "
      "of the 4 closes; ranges (base/size): 00000000/FFFFFFFF x3, 00100000/00001000 x1; 0 others";
  Expect(line == want, "(c) the 30 s line:\n  " + line);
}

void CheckLabels() {
  Expect(mb::ShippingLabel("1.0.10_candidate_1") && mb::ShippingLabel("1.0.10") &&
             !mb::ShippingLabel("1.0.10-work-fix267-probe"),
         "(d) the label guard refuses candidates and releases, allows this work label");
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
      Expect(false, "(e) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string cpc = ReadText(".deps/xenia-canary/src/xenia/gpu/command_processor.cc");
  const std::string cph = ReadText(".deps/xenia-canary/src/xenia/gpu/command_processor.h");
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vkh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!cpc.empty() && !cph.empty() && !vk.empty() && !vkh.empty(), "(e) the assembled tree's files");
  const std::string coher = Body(cpc, "void CommandProcessor::MakeCoherent() {");
  InOrder(coher,
          {"uint32_t base_host = regs_volatile[XE_GPU_REG_COHER_BASE_HOST];",
           "uint32_t size_host = regs_volatile[XE_GPU_REG_COHER_SIZE_HOST];",
           "if (!status_host.status) {", "return;", "OnCoherProbe(base_host, size_host,",
           "(status_host.tc_action_ena ? 1u : 0u) | (status_host.vc_action_ena ? 2u : 0u));",
           "OnMemexportSyncPoint(xbox360ps5::memexport_batch::kCoher);",
           "regs_volatile[XE_GPU_REG_COHER_STATUS_HOST] = 0;"},
          "MakeCoherent: the probe right before fix 235's unchanged close");
  Expect(cph.find("virtual void OnCoherProbe(uint32_t base, uint32_t size, uint32_t action) {}") !=
                 std::string::npos &&
             cph.find("#include \"xbox360ps5/memexport_coher_probe.hpp\"") != std::string::npos,
         "(e) the base class hook does nothing");
  const std::string probe = Body(vk, "void VulkanCommandProcessor::OnCoherProbe(uint32_t base, uint32_t size, uint32_t action) {");
  InOrder(probe,
          {"cp::Note(mb_coher_probe_, base, size, cp::Action(action), !mb_batch_.empty() && !mb_closing_,",
           "return mb_batch_.Overlaps(start, length);"},
          "the GPU thread counts with the close's own pending test and Overlaps");
  Expect(probe.find("Flush") == std::string::npos && probe.find("mb_settings_") == std::string::npos,
         "(e) the probe closes and switches nothing");
  const std::string sync = Body(vk, "void VulkanCommandProcessor::OnMemexportSyncPoint(uint32_t cause,");
  InOrder(sync,
          {"if (XE_LIKELY(mb_batch_.empty()) || mb_closing_) {", "mb::AlwaysCloses(cause, mb_settings_)",
           "FlushMemexportBatch(cause);"},
          "fix 235's close at COHER unchanged");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::MemexportBatchRefresh() {");
  InOrder(refresh,
          {"window >= 30.0", "if (mb_coher_probe_.cohers) {", "xbox360ps5::coher_probe::Line(mb_coher_probe_, window)",
           "mb_coher_probe_ = xbox360ps5::coher_probe::Stats();", "mb_summary_ = now;"},
          "the 30 s line while handshakes were seen, then the counters start over");
  Expect(vkh.find("void OnCoherProbe(uint32_t base, uint32_t size, uint32_t action) override;") !=
                 std::string::npos &&
             vkh.find("xbox360ps5::coher_probe::Stats mb_coher_probe_;") != std::string::npos,
         "(e) the override and the counters");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX267
  CheckBuckets();
  CheckNote();
  CheckLine();
  CheckLabels();
  CheckTree();
  if (failures) {
    std::printf("check-coher-probe: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: COHER probe (fix 267, TEST ONLY)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("267-coher-probe") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 267 but memexport_coher_probe.hpp is missing\n");
    return 1;
  }
  std::printf("check-coher-probe: fix 267 left out, nothing to check\n");
  return 0;
#endif
}
