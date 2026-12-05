// SPDX-License-Identifier: MIT
// Fix 273d: the `coher` probe (xbox360ps5/diag_coher.hpp, a port of fix 267's test-only COHER
// probe to fix 273's diag.txt): what each COHER_STATUS_HOST handshake names, against fix 235's
// pending exported bytes, without changing anything.
//  (a) the size buckets (0, <=4 KiB, 4-64 KiB, 64 KiB-1 MiB, 1-16 MiB, >16 MiB, whole memory
//      from 511 MiB and 0xFFFFFFFF) and the two readings of base/size (bytes, 256-byte units),
//      clamped to 512 MiB of physical memory;
//  (b) Note with fix 235's real Batch::Overlaps: handshakes, those with bytes pending (= the
//      closes today), overlap as bytes and as units, the closes an overlap filter would skip,
//      the action bits, the top (base, size) pairs and the rest; nothing pending counts no close;
//  (c) the window's line word for word;
//  (d) diag.txt: `coher` is a Measure probe, off unless named;
//  (e) the assembled tree: MakeCoherent passes the range and action bits to OnCoherDiag only while
//      the probe is on, right before fix 235's close at COHER (which still closes as before); the
//      GPU thread counts with the same "pending" test as the close and fix 235's Overlaps; the
//      line once a window from MemexportBatchRefresh (diag::Due, diag::Line), then the counters
//      start over; no test-only guard is left from fix 267.
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273d, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/diag_coher.hpp")
#include "xbox360ps5/diag_coher.hpp"
#include "xbox360ps5/diag_switch.hpp"
#include "xbox360ps5/memexport_batch.hpp"
#define HAVE_FIX273D 1
#else
#define HAVE_FIX273D 0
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

#if HAVE_FIX273D
namespace dc = xbox360ps5::diag_coher;
namespace mb = xbox360ps5::memexport_batch;
namespace diag = xbox360ps5::diag;

void CheckBuckets() {
  Expect(dc::BucketOf(0) == dc::kZero && dc::BucketOf(1) == dc::kUpTo4K &&
             dc::BucketOf(4096) == dc::kUpTo4K && dc::BucketOf(4097) == dc::kUpTo64K &&
             dc::BucketOf(65536) == dc::kUpTo64K && dc::BucketOf(65537) == dc::kUpTo1M &&
             dc::BucketOf(1u << 20) == dc::kUpTo1M && dc::BucketOf((1u << 20) + 1) == dc::kUpTo16M &&
             dc::BucketOf(16u << 20) == dc::kUpTo16M && dc::BucketOf((16u << 20) + 1) == dc::kOver16M &&
             dc::BucketOf((511u << 20) - 1) == dc::kOver16M && dc::BucketOf(511u << 20) == dc::kWhole &&
             dc::BucketOf(0xFFFFFFFFu) == dc::kWhole,
         "(a) the size buckets");
  const dc::Range b = dc::AsBytes(0x03A44380, 573440);
  Expect(b.start == 0x03A44380 && b.length == 573440, "(a) bytes: Halo's export range as is");
  const dc::Range m = dc::AsBytes(0xA3A44380, 0x100);
  Expect(m.start == 0x03A44380 && m.length == 0x100, "(a) a mirror address folds into 512 MiB");
  const dc::Range w = dc::AsBytes(0, 0xFFFFFFFF);
  Expect(w.start == 0 && w.length == (1u << 29), "(a) whole memory clamps to 512 MiB");
  const dc::Range u = dc::As256(0x0003A443, 0x00000890);
  Expect(u.start == 0x03A44300 && u.length == 0x89000, "(a) 256-byte units");
  const dc::Range e = dc::AsBytes(0x1FFFF000, 0x10000);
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
  dc::Stats s;
  dc::Note(s, 0, 0xFFFFFFFF, dc::kVcTc, true, overlaps);             // whole memory: meets
  dc::Note(s, 0x00100000, 0x1000, dc::kTc, true, overlaps);          // elsewhere: no overlap
  dc::Note(s, 0x03A50000, 0x100, dc::kVc, true, overlaps);           // inside as bytes only
  dc::Note(s, 0x0003A500, 0x00000001, dc::kTc, true, overlaps);      // inside only as units
  dc::Note(s, 0x00100000, 0x1000, dc::kTc, false, overlaps);         // nothing pending
  Expect(s.cohers == 5 && s.with_pending == 4, "(b) handshakes and those with bytes pending");
  Expect(s.meet_bytes == 2 && s.meet_256 == 2,
         "(b) overlap as bytes (" + std::to_string(s.meet_bytes) + ") and as units (" +
             std::to_string(s.meet_256) + ")");
  Expect(s.SkipBytes() == 2 && s.Skip256() == 2, "(b) closes a filter would skip");
  Expect(s.buckets[dc::kWhole] == 1 && s.buckets[dc::kUpTo4K] == 4, "(b) sizes");
  Expect(s.actions[dc::kTc] == 3 && s.actions[dc::kVc] == 1 && s.actions[dc::kVcTc] == 1 &&
             s.actions[dc::kNone] == 0,
         "(b) actions");
  Expect(s.tops[1].base == 0x00100000 && s.tops[1].count == 2 && s.other_ranges == 0,
         "(b) the same (base, size) counts in one slot");
  for (uint32_t i = 0; i < 10; ++i) dc::Note(s, 0x01000000 + i * 0x1000, 0x1000, dc::kTc, false, overlaps);
  Expect(s.other_ranges == 8, "(b) past six pairs, the rest is counted apart (" +
                                  std::to_string(s.other_ranges) + ")");
}

void CheckLine() {
  dc::Stats s;
  auto none = [](uint32_t, uint32_t) { return false; };
  auto all = [](uint32_t, uint32_t) { return true; };
  for (int i = 0; i < 3; ++i) dc::Note(s, 0, 0xFFFFFFFF, dc::kVcTc, true, all);
  dc::Note(s, 0x00100000, 0x1000, dc::kTc, true, none);
  const std::string line = dc::Line(s, 30.0);
  const std::string want =
      "Diag coher over 30.0 s: 4 COHERs (0.1/s), 4 with fix 235 bytes pending (closes today); sizes "
      "as bytes: 0 0, <=4 KiB 1, 4-64 KiB 0, 64 KiB-1 MiB 0, 1-16 MiB 0, >16 MiB 0, whole memory 3; "
      "actions: none 0, TC 1, VC 0, VC|TC 3; meet pending bytes: 3 as bytes, 3 as 256-byte units; an "
      "overlap filter would skip 1 (bytes) / 1 (units) of the 4 closes; ranges (base/size): "
      "00000000/FFFFFFFF x3, 00100000/00001000 x1; 0 others";
  Expect(line == want, "(c) the line:\n  " + line);
  Expect(dc::Line(dc::Stats(), 30.0).find("Diag coher over 30.0 s: 0 COHERs (0.0/s)") == 0 &&
             dc::Line(dc::Stats(), 30.0).find("ranges (base/size): none; 0 others") != std::string::npos,
         "(c) a window without handshakes still has its line");
}

void CheckDiag() {
  const diag::Info& info = diag::kProbes[size_t(diag::Id::kCoher)];
  Expect(std::string(info.name) == "coher" && std::string(info.fix) == "273d" &&
             info.kind == diag::Kind::kMeasure && info.for_s == 0 && info.sample == 1,
         "(d) coher: Measure, no auto-off, every handshake");
  diag::testing::Reset();
  Expect(!diag::Enabled(diag::Id::kCoher), "(d) off by default");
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
  const std::string header = ReadText("include/xbox360ps5/diag_coher.hpp");
  Expect(!cpc.empty() && !cph.empty() && !vk.empty() && !vkh.empty() && !header.empty(),
         "(e) the assembled tree's files");
  const std::string coher = Body(cpc, "void CommandProcessor::MakeCoherent() {");
  InOrder(coher,
          {"uint32_t base_host = regs_volatile[XE_GPU_REG_COHER_BASE_HOST];",
           "uint32_t size_host = regs_volatile[XE_GPU_REG_COHER_SIZE_HOST];",
           "if (!status_host.status) {", "return;",
           "if (xbox360ps5::diag::Enabled(xbox360ps5::diag::Id::kCoher)) {",
           "OnCoherDiag(base_host, size_host,",
           "(status_host.tc_action_ena ? 1u : 0u) | (status_host.vc_action_ena ? 2u : 0u));", "}",
           "OnMemexportSyncPoint(xbox360ps5::memexport_batch::kCoher);",
           "regs_volatile[XE_GPU_REG_COHER_STATUS_HOST] = 0;"},
          "MakeCoherent: the probe only while on, right before fix 235's unchanged close");
  Expect(cpc.find("#include \"xbox360ps5/diag_switch.hpp\"") != std::string::npos &&
             cph.find("virtual void OnCoherDiag(uint32_t base, uint32_t size, uint32_t action) {}") !=
                 std::string::npos,
         "(e) the switch's header; the base class hook does nothing");
  const std::string probe =
      Body(vk, "void VulkanCommandProcessor::OnCoherDiag(uint32_t base, uint32_t size, uint32_t action) {");
  InOrder(probe,
          {"dc::Note(coher_diag_, base, size, dc::Action(action), !mb_batch_.empty() && !mb_closing_,",
           "return mb_batch_.Overlaps(start, length);"},
          "the GPU thread counts with the close's own pending test and Overlaps");
  Expect(!probe.empty() && probe.find("Flush") == std::string::npos &&
             probe.find("mb_settings_") == std::string::npos,
         "(e) the probe closes and switches nothing");
  const std::string sync = Body(vk, "void VulkanCommandProcessor::OnMemexportSyncPoint(uint32_t cause,");
  InOrder(sync,
          {"if (XE_LIKELY(mb_batch_.empty()) || mb_closing_) {", "mb::AlwaysCloses(cause, mb_settings_)",
           "FlushMemexportBatch(cause);"},
          "fix 235's close at COHER unchanged");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::MemexportBatchRefresh() {");
  InOrder(refresh,
          {"mb_checked_ = now;", "if (diag::Enabled(diag::Id::kCoher)) {", "if (!coher_diag_on_) {",
           "coher_diag_ = xbox360ps5::diag_coher::Stats();",
           "if (diag::Due(diag::Id::kCoher, coher_diag_due_, now_ns, &window_s)) {",
           "diag::Line(diag::Id::kCoher, xbox360ps5::diag_coher::Line(coher_diag_, window_s),",
           "coher_diag_ = xbox360ps5::diag_coher::Stats();", "coher_diag_on_ = false;",
           "// Fix 273: memexport-batch lines"},
          "the line once a window while on, then the counters start over");
  Expect(vkh.find("void OnCoherDiag(uint32_t base, uint32_t size, uint32_t action) override;") !=
                 std::string::npos &&
             vkh.find("xbox360ps5::diag_coher::Stats coher_diag_;") != std::string::npos,
         "(e) the override and the counters");
  Expect(header.find("TEST ONLY") == std::string::npos && header.find("static_assert") == std::string::npos &&
             header.find("ShippingLabel") == std::string::npos,
         "(e) no test-only guard from fix 267: the probe ships switched off");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX273D
  CheckBuckets();
  CheckNote();
  CheckLine();
  CheckDiag();
  if (!ReadText(".deps/xenia-canary/src/xenia/gpu/command_processor.cc").empty()) CheckTree();
  if (failures) {
    std::printf("check-diag-coher: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-coher: all checks passed\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("273d-diag-gpu-time-coher") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273d but diag_coher.hpp is missing\n");
    return 1;
  }
  std::printf("check-diag-coher: skipped (fix 273d left out)\n");
  return 0;
#endif
}
