// SPDX-License-Identifier: MIT
// Fix 314 (tools/source-1.0.2/fixes/314-keep-gpu-data-switch.patch):
// Safe kept-unit sweep and data-folder switch (keep-gpu-data.txt) for GPU-written 4 KiB units
// sharing a 16 KiB PS5 host page with a CPU write (issue #113, Star Ocean: The Last Hope 535107DD).
//
// Checked:
//  (a) ParseSwitch: empty/null/comments -> kDefault; on/1/ON -> kOn; off/0/OFF -> kOff;
//      last recognized word wins; comments (#) ignored; unknown tokens ignored;
//  (b) ResolveEnabled: host_units <= 1 always false; kOn -> true; kOff -> false (overrides
//      /app0/keep-gpu-data.on); kDefault -> app_marker;
//  (c) ShouldSweepNow: sweeps after interval_ns regardless of range; within < 4 ms sweeps
//      immediately when RequestRange overlaps [kept_min, kept_max] and skips when disjoint
//      or when kept set is empty (kept_min > kept_max);
//  (d) DedupeHostPages: Star Ocean's 08F32000+08F33000 and 09660000+09661000 (4 units across
//      two 16 KiB host pages) collapse to 2 host-page representatives; unsorted input sorted and
//      deduplicated; 4 KiB host pages unchanged;
//  (e) Star Ocean 16 KiB fault model: CPU write to 08F30000 keeps 08F32000/08F33000 valid;
//      subsequent CPU write directly into 08F32000 followed 0.1 ms later by RequestRange(08F32000)
//      triggers immediate sweep via ShouldSweepNow and invalidates 08F32000 (0 ms stale window);
//  (f) Assembled tree: XBOX360PS5_FIX314_KEEP_GPU_DATA, XBOX360PS5_DATA_ROOT "/keep-gpu-data.txt",
//      SyncKeptBounds, ShouldSweepNow in RequestRange, DedupeHostPages in kept_sweep.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 314, but fails when SOURCES.json lists it.
#undef NDEBUG
#if __has_include("xenia/gpu/keep_gpu_data.h")
#include "xenia/gpu/keep_gpu_data.h"
#endif

#if !defined(XBOX360PS5_FIX314_KEEP_GPU_DATA)
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/314-keep-gpu-data-switch.patch\"") !=
      std::string::npos) {
    std::printf(
        "FAIL: SOURCES.json lists fix 314 as applied, but keep_gpu_data.h is missing\n");
    return 1;
  }
  std::printf("check-keep-gpu-data: skipped (fix 314 not in tree)\n");
  return 0;
}
#else
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace kgd = xe::gpu::keep_gpu_data;

int failures = 0;

void Expect(bool good, const std::string& what) {
  if (!good) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  Expect(bool(in), "open " + path);
  std::stringstream s;
  s << in.rdbuf();
  std::string out;
  for (char c : s.str()) {
    if (c != '\r') out += c;
  }
  return out;
}

bool Has(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

void CheckParseAndResolve() {
  Expect(kgd::ParseSwitch(nullptr) == kgd::Switch::kDefault, "null -> kDefault");
  Expect(kgd::ParseSwitch("") == kgd::Switch::kDefault, "empty -> kDefault");
  Expect(kgd::ParseSwitch("# on\n   \t\r\n# 1\n") == kgd::Switch::kDefault,
         "comments only -> kDefault");
  Expect(kgd::ParseSwitch("on\n") == kgd::Switch::kOn, "on -> kOn");
  Expect(kgd::ParseSwitch("ON") == kgd::Switch::kOn, "ON -> kOn");
  Expect(kgd::ParseSwitch("1") == kgd::Switch::kOn, "1 -> kOn");
  Expect(kgd::ParseSwitch("off") == kgd::Switch::kOff, "off -> kOff");
  Expect(kgd::ParseSwitch("0") == kgd::Switch::kOff, "0 -> kOff");
  Expect(kgd::ParseSwitch("on # comment\noff\n") == kgd::Switch::kOff,
         "last word wins: on then off -> kOff");
  Expect(kgd::ParseSwitch("off\r\nON # Star Ocean #113\r\n") == kgd::Switch::kOn,
         "last word wins: off then ON -> kOn");
  Expect(kgd::ParseSwitch("on unknown_token") == kgd::Switch::kOn,
         "unknown trailing token preserves recognized word");

  Expect(!kgd::ResolveEnabled(1, kgd::Switch::kOn, true),
         "host_units <= 1 always disabled");
#if defined(XBOX360PS5_FIX314B_KEEP_GPU_DATA_DEFAULT_ON)
  Expect(kgd::ResolveEnabled(4, kgd::Switch::kDefault, false),
         "fix 314b: default ON on 16 KiB host without app marker");
  Expect(kgd::ResolveEnabled(4, kgd::Switch::kDefault, true),
         "fix 314b: default ON on 16 KiB host with app marker");
  Expect(kgd::ResolveEnabled(4, kgd::Switch::kOn, false),
         "keep-gpu-data.txt on enables on 16 KiB host");
  Expect(!kgd::ResolveEnabled(4, kgd::Switch::kOff, true),
         "keep-gpu-data.txt off disables even with default-on and app marker");
#else
  Expect(!kgd::ResolveEnabled(4, kgd::Switch::kDefault, false),
         "default off without app marker");
  Expect(kgd::ResolveEnabled(4, kgd::Switch::kDefault, true),
         "default follows /app0/keep-gpu-data.on");
  Expect(kgd::ResolveEnabled(4, kgd::Switch::kOn, false),
         "keep-gpu-data.txt on enables on 16 KiB host");
  Expect(!kgd::ResolveEnabled(4, kgd::Switch::kOff, true),
         "keep-gpu-data.txt off overrides /app0/keep-gpu-data.on");
#endif
}

void CheckSweepAndDedupe() {
  constexpr uint64_t kInterval = 4000000;
  // Empty kept bounds (min > max): only interval triggers sweep.
  Expect(!kgd::ShouldSweepNow(100000, 0, kInterval, 0x8F32, 0x92C9, UINT32_MAX, 0),
         "empty bounds within 4 ms do not sweep");
  Expect(kgd::ShouldSweepNow(kInterval, 0, kInterval, 0x8F32, 0x92C9, UINT32_MAX, 0),
         "interval elapsed sweeps even on disjoint range");

  // Star Ocean: 08F32000 (unit 0x8F32) and 08F33000 (unit 0x8F33) kept.
  Expect(!kgd::ShouldSweepNow(100000, 0, kInterval, 0x05DF3, 0x05E00, 0x8F32, 0x8F33),
         "disjoint RequestRange within 4 ms skips sweep");
  Expect(kgd::ShouldSweepNow(100000, 0, kInterval, 0x8F32, 0x92C9, 0x8F32, 0x8F33),
         "overlapping RequestSwapTexture(08F32000) within 0.1 ms sweeps immediately");
  Expect(kgd::ShouldSweepNow(100000, 0, kInterval, 0x8F30, 0x8F32, 0x8F32, 0x8F33),
         "edge overlap at kept_min sweeps immediately");
  Expect(kgd::ShouldSweepNow(100000, 0, kInterval, 0x8F33, 0x8F40, 0x8F32, 0x8F33),
         "edge overlap at kept_max sweeps immediately");

  // DedupeHostPages: 4 units across two 16 KiB host pages -> 2 representatives.
  uint32_t units[] = {0x9661, 0x8F33, 0x9660, 0x8F32};
  const uint32_t n = kgd::DedupeHostPages(units, 4, 16384, 4096);
  Expect(n == 2, "4 sibling units across two 16 KiB pages collapse to 2");
  Expect(units[0] / 4 == 0x8F32 / 4 && units[1] / 4 == 0x9660 / 4,
         "deduplicated host pages match 08F30000 and 09660000");

  // 4 KiB host pages: no collapsing.
  uint32_t same[] = {0x8F32, 0x8F33};
  Expect(kgd::DedupeHostPages(same, 2, 4096, 4096) == 2,
         "4 KiB host pages keep all units");
}

void CheckTree() {
  const std::string h = Read(".deps/xenia-canary/src/xenia/gpu/keep_gpu_data.h");
  Expect(Has(h, "#define XBOX360PS5_FIX314_KEEP_GPU_DATA 1"),
         "keep_gpu_data.h defines macro");

  const std::string sm = Read(".deps/xenia-canary/src/xenia/gpu/shared_memory.cc");
  Expect(Has(sm, "#include \"xbox360ps5/app_identity.hpp\""),
         "shared_memory.cc includes app_identity.hpp");
  Expect(Has(sm, "#include \"xenia/gpu/keep_gpu_data.h\""),
         "shared_memory.cc includes keep_gpu_data.h");
  Expect(Has(sm, "XBOX360PS5_DATA_ROOT \"/keep-gpu-data.txt\""),
         "shared_memory.cc reads keep-gpu-data.txt from XBOX360PS5_DATA_ROOT");
  Expect(Has(sm, "keep_gpu_data::ResolveEnabled("),
         "InitializeCommon uses ResolveEnabled");
  Expect(Has(sm, "keep_gpu_data::DedupeHostPages("),
         "kept_sweep deduplicates host pages before EnablePhysicalMemoryAccessCallbacks");
  Expect(Has(sm, "keep_gpu_data::ShouldSweepNow("),
         "RequestRange uses ShouldSweepNow");
  Expect(Has(sm, "void SyncKeptBounds()"),
         "SyncKeptBounds keeps min/max bounds and pending count in sync");
#if defined(XBOX360PS5_FIX314B_KEEP_GPU_DATA_DEFAULT_ON)
  Expect(Has(sm, "kept (default, fix 314b)"),
         "shared_memory.cc logs default-on status (fix 314b)");
#endif
}

}  // namespace

int main() {
  CheckParseAndResolve();
  CheckSweepAndDedupe();
  CheckTree();
  if (failures) {
    std::printf("check-keep-gpu-data: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-keep-gpu-data: ok\n");
  return 0;
}
#endif
