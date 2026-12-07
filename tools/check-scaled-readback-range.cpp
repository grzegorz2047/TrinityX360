// SPDX-License-Identifier: MIT
// Fix 298: the readback of resolution-scaled resolves with sparse scaled resolve buffers
// (xenia/gpu/vulkan/scaled_resolve_range.h). The sparse path of
// VulkanTextureCache::MakeScaledResolveRangeCurrent chose the 2 GiB window but left the current
// range empty, so IssueCopy skipped every scaled resolve readback as "outside the current scaled
// range" (Halo 4's black patches at 2x; the PS5 always takes the sparse path). Checked here:
//  (a) Scale: the scaled range of an unscaled one, its length rounded to the alignment;
//  (b) Contains: an empty range contains nothing (the old behaviour), the edges, past the end,
//      before the start, and a length that would overflow;
//  (c) the resolve-then-readback flow: for Halo 4's and MW3's 2x keys (research/halo4/test.log,
//      research/mw3/test.log) and a sweep of addresses and lengths, at 2x1, 2x2 and 3x3, the range
//      the resolve made current ([dest base, extent end)) contains the extent read back (the
//      written extent, cut to whole 32x32 tiles), and with the old empty range none does;
//  (d) the 30 s line's text;
//  (e) the tree: MakeScaledResolveRangeCurrentSparse records the range next to the window it
//      chose, IssueCopy tests the extent with Contains (the old inline test is gone), opens the
//      window line before the first skip, and counts each skip reason, the downscale, fix 142i's
//      queue and the copy to guest memory.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without the
// header, but fails when SOURCES.json lists fix 298.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xenia/gpu/vulkan/scaled_resolve_range.h")
#include "xenia/gpu/vulkan/scaled_resolve_range.h"
#endif
#if defined(XBOX360PS5_FIX298_SCALED_READBACK_RANGE)
#define HAVE_FIX298 1
#else
#define HAVE_FIX298 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
bool Has(const std::string& text, const std::string& what) {
  return text.find(what) != std::string::npos;
}
std::string Section(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return std::string();
  const size_t b = text.find(to, a + from.size());
  return text.substr(a, b == std::string::npos ? std::string::npos : b - a);
}
std::string Hex(uint64_t v) {
  char text[32];
  std::snprintf(text, sizeof(text), "%llX", (unsigned long long)v);
  return text;
}

#if HAVE_FIX298
namespace srr = xe::gpu::vulkan::scaled_resolve_range;

// (a)
void CheckScale() {
  const srr::Range halo = srr::Scale(0x0327A000, 7536640, 4, 0);
  Expect(halo.start == 0x0C9E8000ull && halo.length == 30146560ull,
         "(a) Halo 4's key 0327A000/7536640 at 2x2: " + Hex(halo.start) + "/" +
             std::to_string(halo.length));
  const srr::Range three = srr::Scale(0x1F793000, 2490368, 9, 0);
  Expect(three.start == 0x1F793000ull * 9 && three.length == 2490368ull * 9,
         "(a) at 3x3 the start passes 4 GiB without wrapping");
  Expect(srr::Scale(0x1000, 100, 4, 8).length == 512, "(a) the length rounds up to 256");
  Expect(srr::Scale(0x1000, 128, 4, 8).length == 512, "(a) an aligned length stays");
  Expect(srr::Scale(0x1000, 100, 4, 0).length == 400, "(a) alignment 0 keeps the length");
}

// (b)
void CheckContains() {
  srr::Range r;
  Expect(!srr::Contains(r, 0, 0) && !srr::Contains(r, 0x1000, 0x100),
         "(b) an empty range (the sparse path before fix 298) contains nothing");
  r.start = 0x10000;
  r.length = 0x8000;
  Expect(srr::Contains(r, 0x10000, 0x8000), "(b) the whole range");
  Expect(srr::Contains(r, 0x10000, 0x100) && srr::Contains(r, 0x17F00, 0x100),
         "(b) the first and the last bytes");
  Expect(!srr::Contains(r, 0x17F00, 0x101), "(b) one byte past the end");
  Expect(!srr::Contains(r, 0xFFFF, 0x10), "(b) one byte before the start");
  Expect(!srr::Contains(r, 0x18001, 0), "(b) past the end, empty");
  Expect(!srr::Contains(r, 0x10000, ~uint64_t(0)), "(b) a length that would overflow");
  Expect(!srr::Contains(r, ~uint64_t(0) - 4, 0x10), "(b) a start that would overflow");
}

// (c) The render target cache makes [dest base, extent start + extent length) current (alignment
// 0) and IssueCopy reads back [extent start, + the extent cut to whole tiles).
struct Key {
  uint32_t base, extent_start, extent_length, tile;  // tile: 32x32 texels at the format's size
};
bool ReadbackFits(const Key& k, uint32_t area, const srr::Range& made_current) {
  const uint32_t tiles = k.extent_length / k.tile;
  if (!tiles) return true;  // skipped before the range test ("under one tile")
  const uint64_t readback = uint64_t(tiles) * k.tile;
  return srr::Contains(made_current, uint64_t(k.extent_start) * area, readback * area);
}
void CheckFlow() {
  const std::vector<Key> keys = {
      // Halo 4 at 2x (research/halo4/test.log, Readback keys) and MW3 (research/mw3/test.log).
      {0x03B1E000, 0x03B1E000, 8192, 4096},       {0x03B12000, 0x03B12000, 49152, 4096},
      {0x02B22000, 0x02B22000, 1966080, 4096},    {0x0205A000, 0x0205A000, 3768320, 4096},
      {0x0327A000, 0x0327A000, 7536640, 4096},    {0x02EBA000, 0x02EBA000, 3440640, 4096},
      {0x1E6BB000, 0x1E6BB000, 4194304, 4096},    {0x1F793000, 0x1F793000, 2490368, 4096},
      // A destination base below the extent, a tail of less than a tile, 64 bpp tiles.
      {0x01000000, 0x01004000, 0x40000 + 100, 4096}, {0x00FF0000, 0x01000000, 0x80000, 8192},
  };
  const uint32_t areas[] = {2, 4, 9};
  int fits = 0, old_fits = 0, total = 0;
  for (uint32_t area : areas) {
    for (const Key& k : keys) {
      const srr::Range current =
          srr::Scale(k.base, k.extent_start - k.base + k.extent_length, area, 0);
      ++total;
      fits += ReadbackFits(k, area, current);
      old_fits += ReadbackFits(k, area, srr::Range());
    }
  }
  Expect(fits == total, "(c) every key's readback lies in the range its resolve made current (" +
                            std::to_string(fits) + " of " + std::to_string(total) + ")");
  Expect(old_fits == 0, "(c) with the old empty range none does");
  // A sweep: 4 KiB-aligned bases and extents over 0..512 MiB, lengths 4 KiB to 8 MiB, at 3x3 (the
  // scaled addresses pass 4 GiB).
  int sweep = 0, sweep_fits = 0;
  for (uint64_t base = 0; base < (512ull << 20); base += (7ull << 20) + 0x3000) {
    for (uint32_t gap = 0; gap <= 0x8000; gap += 0x4000) {
      for (uint32_t length = 0x1000; length <= (8u << 20); length = length * 3 + 0x1000) {
        const Key k{uint32_t(base), uint32_t(base) + gap, length, 4096};
        if (uint64_t(k.extent_start) + length > (512ull << 20)) continue;
        const srr::Range current = srr::Scale(k.base, gap + length, 9, 0);
        ++sweep;
        sweep_fits += ReadbackFits(k, 9, current);
      }
    }
  }
  Expect(sweep > 500 && sweep_fits == sweep,
         "(c) the sweep at 3x3: " + std::to_string(sweep_fits) + " of " + std::to_string(sweep));
}

// (d)
void CheckLine() {
  srr::Counts c;
  c.scaled = 812;
  c.downscaled = 790;
  c.delivered = 600;
  c.delivered_bytes = 12u << 20;
  c.queued = 150;
  c.skipped[srr::kWide] = 2;
  c.skipped[srr::kUnderTile] = 20;
  Expect(srr::Other(c) == 40, "(d) the rest: 812 - 22 skipped - 600 copied - 150 queued");
  const std::string line = srr::Line(2, 2, 30.4, c);
  Expect(line ==
             "Resolve readback at 2x2, last 30 s (fix 298): 812 scaled resolves to read back, 790 "
             "downscaled, 600 copied to guest memory (12.0 MiB at 1x), 150 queued, 40 other (not made "
             "yet, kept out or failed); skipped: 0 "
             "outside the current scaled range, 2 at 128 bpp, 0 unaligned, 20 under one tile, 0 "
             "without a buffer",
         "(d) the line: " + line);
  srr::Counts over;
  over.scaled = 10;
  over.delivered = 8;
  over.queued = 2;
  Expect(srr::Other(over) == 0, "(d) all accounted for: no other");
  over.skipped[srr::kNoBuffer] = 1;
  Expect(srr::Other(over) == 0, "(d) counts past the scaled ones: 0, not a wrap");
  over.skipped[srr::kNoBuffer] = 0;
  over.queued = 1;
  Expect(srr::Other(over) == 1, "(d) one left: other 1");
}

// (e)
void CheckTree() {
  const std::string cache =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_texture_cache.cc");
  const std::string sparse =
      Section(cache, "bool VulkanTextureCache::MakeScaledResolveRangeCurrentSparse(", "\n}\n");
  const size_t index = sparse.find("scaled_resolve_current_buffer_index_ = chosen_buffer;");
  const size_t start = sparse.find("scaled_resolve_current_range_start_scaled_ = current.start;");
  const size_t length =
      sparse.find("scaled_resolve_current_range_length_scaled_ = current.length;");
  const size_t done = sparse.rfind("return true;");
  Expect(index != std::string::npos && start != std::string::npos &&
             length != std::string::npos && index < start && start < length && length < done,
         "(e) the sparse path records the range next to the window it chose");
  Expect(Has(sparse, "scaled_resolve_range::Scale(\n      start_unscaled, length_unscaled, "
                     "draw_resolution_scale_area, length_scaled_alignment_log2);"),
         "(e) the range is the request scaled as the window was chosen for");
  Expect(Has(cache, "#include \"xenia/gpu/vulkan/scaled_resolve_range.h\""),
         "(e) the texture cache includes the header");

  const std::string cp =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string copy = Section(cp, "bool VulkanCommandProcessor::IssueCopy() {", "\n}\n");
  Expect(!copy.empty(), "(e) IssueCopy found");
  Expect(Has(copy, "      current_range.start = texture_cache_->GetCurrentScaledResolveRangeStartScaled();\n"
                   "      current_range.length = "
                   "texture_cache_->GetCurrentScaledResolveRangeLengthScaled();\n"
                   "      if (!fix298::srr::Contains(current_range, scaled_start, scaled_length)) {"),
         "(e) IssueCopy reads the recorded range from the texture cache right before the test");
  Expect(Has(copy, "if (!fix298::srr::Contains(current_range, scaled_start, scaled_length)) {") &&
             !Has(copy, "if (!range_length_scaled ||"),
         "(e) IssueCopy tests the extent with Contains, the old inline test is gone");
  const std::string scaled = Section(copy, "    if (is_scaled) {\n      fix298::Window(",
                                     "      downscale_source_bind_offset =");
  Expect(!scaled.empty(), "(e) the window line opens at the top of the scaled block");
  const char* skips[] = {"fix298::Skip(fix298::srr::kWide);",
                         "fix298::Skip(fix298::srr::kUnaligned);",
                         "fix298::Skip(fix298::srr::kUnderTile);",
                         "fix298::Skip(fix298::srr::kOutside);",
                         "fix298::Skip(fix298::srr::kNoBuffer);"};
  size_t last = 0;
  for (const char* skip : skips) {
    const size_t at = scaled.find(skip);
    Expect(at != std::string::npos && at > last &&
               scaled.find(std::string(skip) + "  // fix 298\n        return true;") == at,
           std::string("(e) counted before its return, in order: ") + skip);
    if (at != std::string::npos) last = at;
  }
  Expect(Has(scaled, "++fix298::counts.scaled;"), "(e) each scaled resolve to read back counted");
  Expect(Has(copy, "done_tiles += chunk_tiles;\n      }\n      ++fix298::counts.downscaled;"),
         "(e) the downscale counted after its dispatches");
  Expect(Has(copy, "if (fix233_reason > fix233::kHit) ++fix233::queued;  // fix 233\n"
                   "        if (is_scaled) ++fix298::counts.queued;  // fix 298\n"),
         "(e) fix 142i's queued own copies counted");
  Expect(Has(copy, "          ++fix142i::deferred_late;\n"
                   "          if (is_scaled) ++fix298::counts.queued;  // fix 298"),
         "(e) fix 142i's queued late copies (fix 59) counted");
  Expect(Has(copy, "static_cast<uint8_t*>(mapped_data), readback_length);\n          if (is_scaled) "
                   "{  // fix 298\n            ++fix298::counts.delivered;\n            "
                   "fix298::counts.delivered_bytes += readback_length;"),
         "(e) the copy to guest memory counted with its bytes");
  const std::string ns = Section(cp, "namespace fix298 {", "}  // namespace fix298");
  Expect(Has(ns, "if (seconds < 30.0) return;") &&
             Has(ns, "if (counts.scaled) XELOGW(\"{}\", srr::Line(scale_x, scale_y, seconds, counts));"),
         "(e) the line every 30 s, when the window had scaled resolves");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX298
  CheckScale();
  CheckContains();
  CheckFlow();
  CheckLine();
  CheckTree();
  if (failures) {
    std::printf("check-scaled-readback-range: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: the scaled resolve readback range (fix 298)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("298-scaled-readback-sparse-range") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 298 but scaled_resolve_range.h is missing\n");
    return 1;
  }
  std::printf("check-scaled-readback-range: fix 298 left out, nothing to check\n");
  return 0;
#endif
}
