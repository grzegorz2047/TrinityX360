// SPDX-License-Identifier: MIT
// TEST ONLY (fix 265, tools/source-1.0.2/fixes/265-heap-probe.patch): the heap probe that finds who
// owns the large heap blocks after the emulator's setup. Never in a candidate or a release.
//
// Checks the real include/xbox360ps5/heap_probe.hpp of the assembled tree:
//  1. The label guard: work labels pass; candidate and release labels do not.
//  2. Which allocations get a line (32 MiB or more, the first 64).
//  3. The "HEAP new" line word for word: title offsets as eboot+0x..., other addresses as they
//     are, "(no return address)", and no write past a short buffer.
//  4. Return addresses picked from a stack: the caller first, then code addresses only, no repeats,
//     at most eight.
//  5. The memory map's difference: new and gone regions of 16 MiB or more word for word, small and
//     unchanged ones left out, at most 80 lines and a line with how many more.
//  6. The stage line word for word.
//  7. The tree's src/canary_game_main.cpp: the probe's operator new and new[] (and the matching
//     deletes), the label guard, and the five stage points in the setup's order (before Setup, the
//     audio, graphics and input factories, after Setup before the platform memory report).

#undef NDEBUG
#include "../include/xbox360ps5/heap_probe.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {
int failures = 0;
void Expect(bool good, const char* what) {
  if (!good) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}
void ExpectText(const std::string& got, const std::string& want, const char* what) {
  if (got != want) {
    ++failures;
    std::printf("FAIL %s\n  got:  %s\n  want: %s\n", what, got.c_str(), want.c_str());
  }
}
namespace hp = xbox360ps5::heap_probe;

static_assert(hp::IsWorkLabel("1.0.10-work-fix265-probe"));
static_assert(!hp::IsWorkLabel("1.0.10_candidate_1"));

void CheckLabel() {
  Expect(hp::IsWorkLabel("1.0.10-work-fix265-probe"), "a work label passes the guard");
  Expect(hp::IsWorkLabel("1.0.11-work-x"), "another work label passes the guard");
  Expect(!hp::IsWorkLabel("1.0.10_candidate_1"), "a candidate label fails the guard");
  Expect(!hp::IsWorkLabel("1.0.10"), "a release label fails the guard");
  Expect(!hp::IsWorkLabel("1.0.10-workfix"), "a label without -work- fails the guard");
  Expect(!hp::IsWorkLabel(""), "an empty label fails the guard");
}

void CheckShouldLog() {
  Expect(!hp::ShouldLog((size_t(32) << 20) - 1, 0), "below 32 MiB: no line");
  Expect(hp::ShouldLog(size_t(32) << 20, 0), "32 MiB: a line");
  Expect(hp::ShouldLog(size_t(416) << 20, 63), "the 64th line is written");
  Expect(!hp::ShouldLog(size_t(416) << 20, 64), "no 65th line");
}

void CheckFormatNew() {
  const uintptr_t code_start = 0x400000, code_end = 0x1560000;
  char text[200];
  const uintptr_t frames[] = {0x401234, 0x2000000000ull, 0x155ffff};
  hp::FormatNew(text, sizeof(text), (size_t(416) << 20) + (128 << 10), reinterpret_cast<const void*>(0x2003000000ull),
                frames, 3, code_start, code_end);
  ExpectText(text, "HEAP new 416 MiB 128 KiB at 2003000000 from eboot+0x1234 0x2000000000 eboot+0x115ffff",
             "the line of a large allocation");
  hp::FormatNew(text, sizeof(text), size_t(208) << 20, reinterpret_cast<const void*>(0x2021000000ull), frames, 0,
                code_start, code_end);
  ExpectText(text, "HEAP new 208 MiB 0 KiB at 2021000000 from (no return address)", "a line without return addresses");
  // A short buffer: cut, terminated, nothing written past it.
  char small[48 + 16];
  std::memset(small, 'Z', sizeof(small));
  const uintptr_t many[8] = {0x401000, 0x402000, 0x403000, 0x404000, 0x405000, 0x406000, 0x407000, 0x408000};
  hp::FormatNew(small, 48, size_t(64) << 20, reinterpret_cast<const void*>(0x2003000000ull), many, 8, code_start,
                code_end);
  Expect(std::strlen(small) == 47, "a short buffer holds a cut, terminated line");
  bool untouched = true;
  for (size_t n = 48; n < sizeof(small); ++n) untouched = untouched && small[n] == 'Z';
  Expect(untouched, "nothing is written past a short buffer");
  // Eight frames fit the probe's own buffer (StageLight writes up to 197 characters).
  const uintptr_t far[8] = {0x155f000, 0x155e000, 0x155d000, 0x155c000, 0x155b000, 0x155a000, 0x1559000, 0x1558000};
  hp::FormatNew(text, sizeof(text), size_t(1023) << 20, reinterpret_cast<const void*>(0x7fffffff0000ull), far, 8,
                code_start, code_end);
  Expect(std::strlen(text) < 197 && std::strstr(text, " eboot+0x1158000") != nullptr,
         "eight frames fit one StageLight line");
}

void CheckPickFrames() {
  const uintptr_t code_start = 0x400000, code_end = 0x1560000;
  const uintptr_t stack[] = {0, 0x7eeff9300, 0x401000, 0x401000, 0x1560000, 0x3fffff, 0x500000, 0x401111,
                             0x402000, 0x403000, 0x404000, 0x405000, 0x406000, 0x407000, 0x408000};
  uintptr_t frames[hp::kFrames];
  int count = hp::PickFrames(0x400500, stack, sizeof(stack) / sizeof(stack[0]), code_start, code_end, frames);
  Expect(count == 8, "at most eight return addresses");
  Expect(frames[0] == 0x400500 && frames[1] == 0x401000 && frames[2] == 0x500000 && frames[3] == 0x401111 &&
             frames[4] == 0x402000 && frames[7] == 0x405000,
         "the caller first, then code addresses in stack order without repeats");
  count = hp::PickFrames(0, stack, 4, code_start, code_end, frames);
  Expect(count == 1 && frames[0] == 0x401000, "no caller: the stack's code addresses only");
  count = hp::PickFrames(0x400500, nullptr, 0, code_start, code_end, frames);
  Expect(count == 1 && frames[0] == 0x400500, "an unreadable stack: the caller alone");
}

void CheckMapDifference() {
  const uint64_t MiB = uint64_t(1) << 20;
  const std::vector<hp::Region> before = {
      {0x2000000000ull, 0x2001000000ull, 3, 0xc},       // 16 MiB, kept
      {0x2001000000ull, 0x2001800000ull, 3, 0xc},       // 8 MiB, goes (too small to write)
      {0x2002000000ull, 0x2400000000ull, 0, 0},         // the free rest, changes
      {0x50054000ull, 0x50054000ull + 64 * MiB, 3, 0xc},  // goes
  };
  const std::vector<hp::Region> after = {
      {0x2000000000ull, 0x2001000000ull, 3, 0xc},
      {0x2003000000ull, 0x201d000000ull, 3, 0xc},  // 416 MiB, new
      {0x2021000000ull, 0x202e000000ull, 3, 0xc},  // 208 MiB, new
      {0x202e000000ull, 0x2400000000ull, 0, 0},    // the free rest, new extent
      {0x201d000000ull, 0x201d400000ull, 3, 0xc},  // 4 MiB, new (too small to write)
  };
  const auto lines = hp::MapDifference("after setup", before, after);
  const std::vector<std::string> want = {
      "HEAP map after setup: new 002003000000-00201d000000 416 MiB prot=3 type=c",
      "HEAP map after setup: new 002021000000-00202e000000 208 MiB prot=3 type=c",
      "HEAP map after setup: new 00202e000000-002400000000 15648 MiB prot=0 type=0",
      "HEAP map after setup: gone 002002000000-002400000000 16352 MiB prot=0 type=0",
      "HEAP map after setup: gone 000050054000-000054054000 64 MiB prot=3 type=c",
  };
  Expect(lines.size() == want.size(), "five map lines");
  for (size_t n = 0; n < want.size() && n < lines.size(); ++n) ExpectText(lines[n], want[n], "a map line");
  Expect(hp::MapDifference("x", after, after).empty(), "an unchanged map: no lines");
  // A protection change is a change.
  std::vector<hp::Region> changed = after;
  changed[1].protection = 0;
  const auto change = hp::MapDifference("x", after, changed);
  Expect(change.size() == 2 && change[0].find("new 002003000000") != std::string::npos &&
             change[1].find("gone 002003000000") != std::string::npos,
         "a region whose protection changed is new and gone");
  // The first point compares with nothing: every large region, at most 80 lines.
  std::vector<hp::Region> many;
  for (uint64_t n = 0; n < 100; ++n) many.push_back({0x100000000ull + n * 32 * MiB, 0x100000000ull + (n + 1) * 32 * MiB, 3, 0xc});
  const auto first = hp::MapDifference("before setup", {}, many);
  Expect(first.size() == 81, "80 lines and one more");
  ExpectText(first.back(), "HEAP map before setup: 20 more regions not written", "the line of regions not written");
}

void CheckStageLine() {
  ExpectText(hp::StageLine("after setup", uint64_t(6062) << 20, 12, uint64_t(640) << 20),
             "HEAP stage after setup: direct free 6062 MiB; new: 12 blocks of 64 KiB or more, 640 MiB",
             "the stage line");
}

std::string ReadFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

void CheckTree() {
  const std::string main_code = ReadFile("src/canary_game_main.cpp");
  if (main_code.empty()) {
    std::printf("src/canary_game_main.cpp not found (run from the assembled tree); the hooks are not checked\n");
    ++failures;
    return;
  }
  for (const char* part : {
           "#include \"xbox360ps5/heap_probe.hpp\"",
           "static_assert(xbox360ps5::heap_probe::IsWorkLabel(XBOX360PS5_VERSION),",
           "void* operator new(size_t bytes) { return HeapProbeAllocate(bytes, false, __builtin_return_address(0)); }",
           "void* operator new[](size_t bytes) { return HeapProbeAllocate(bytes, false, __builtin_return_address(0)); }",
           "void* operator new(size_t bytes, const std::nothrow_t&) noexcept {",
           "void operator delete(void* at) noexcept { std::free(at); }",
           "void operator delete[](void* at) noexcept { std::free(at); }",
           "void operator delete(void* at, size_t) noexcept { std::free(at); }",
           "void* at = std::malloc(bytes);",
           "if (heap_probe_writing.exchange(true, std::memory_order_acquire)) return;",
       })
    Expect(main_code.find(part) != std::string::npos, part);
  // The five points in the setup's order.
  const size_t before = main_code.find("HeapProbeStage(\"before setup\");");
  const size_t setup = main_code.find("auto status = emulator.Setup(", before);
  const size_t audio = main_code.find("HeapProbeStage(\"audio factory (memory and processor made)\");", setup);
  const size_t audio_made = main_code.find("std::make_unique<xbox360ps5::CanaryAudioSystem>(cpu);", audio);
  const size_t graphics = main_code.find("HeapProbeStage(\"graphics factory (audio system made)\");", audio_made);
  const size_t graphics_made = main_code.find("std::make_unique<xe::gpu::vulkan::VulkanGraphicsSystem>();", graphics);
  const size_t input = main_code.find("HeapProbeStage(\"input factory (graphics system made, not set up)\");",
                                      graphics_made);
  const size_t returned = main_code.find("Stage(\"BOOT emulator setup returned\");", input);
  const size_t after = main_code.find("HeapProbeStage(\"after setup\");", returned);
  const size_t report = main_code.find("xbox360ps5::ReportPlatformMemory();", after);
  Expect(before != std::string::npos && setup != std::string::npos && audio != std::string::npos &&
             audio_made != std::string::npos && graphics != std::string::npos &&
             graphics_made != std::string::npos && input != std::string::npos && returned != std::string::npos &&
             after != std::string::npos && report != std::string::npos,
         "the five stage points in the setup's order");
  size_t points = 0;
  for (size_t at = main_code.find("HeapProbeStage(\""); at != std::string::npos;
       at = main_code.find("HeapProbeStage(\"", at + 1))
    ++points;
  Expect(points == 5, "five stage points, no others");
}
}  // namespace

int main() {
  CheckLabel();
  CheckShouldLog();
  CheckFormatNew();
  CheckPickFrames();
  CheckMapDifference();
  CheckStageLine();
  CheckTree();
  if (failures) {
    std::printf("check-heap-probe: %d failures\n", failures);
    return 1;
  }
  std::printf("check-heap-probe: PASS\n");
  return 0;
}
