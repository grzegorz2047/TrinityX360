// SPDX-License-Identifier: MIT
// Fix 224 (tools/source-1.0.2/fixes/224-gpu-upstream-small.patch; part 2: issues #73 and #91):
// two small primitive processor fixes from upstream.
//  1. Xenia Canary 9c30b16e16: indexed, discrete-tessellated triangle strips (Halo: Reach 4D53085B,
//     the characters' faces in the campaign cinematics; no issue of ours) had no case in the
//     converted index buffer path, so PrimitiveProcessor::Process refused the draw
//     (assert_unhandled_case, return false) and the faces were never drawn. They now go through TriangleStripToList like fans,
//     line loops and quad lists, with 16-bit and 32-bit indices and primitive reset ranges.
//  2. Xenia Edge 4ad875acb: kMinRequiredConvertedIndexBufferSize was
//     4 * (0xFFFF - 2) * 3 * +16 (12 MiB) instead of 4 * (0xFFFF - 2) * 3 + 16 (768 KiB), so the
//     Vulkan backend's converted index pool allocated 12 MiB pages instead of its 2 MiB default (#73).
//
// The check includes the REAL primitive_processor.h from the assembled tree (its private and
// protected members opened to the check only) and drives:
//  (a) TriangleStripToList for 16-bit and 32-bit indices with every index transform the converter
//      is instantiated with (passthrough, 24-bit mask, 8-in-16, 8-in-32, 16-in-32 swaps), against
//      an independent Direct3D strip decomposition ((v0,v1,v2), (v2,v1,v3), (v2,v3,v4), ...), for
//      strips of 0 to 40 vertices; GetTriangleStripListIndexCount matches the output length;
//      every output triangle has the strip's winding (the same as the auto-indexed conversion the
//      tree already had for non-indexed tessellated strips);
//  (b) ConvertSinglePrimitiveRanges(kTriangleStrip) over primitive reset ranges (as
//      GetMultiPrimitiveHostIndexCountAndRanges produces them), including ranges too short to
//      make a triangle, and that the fan, line loop and quad list conversions are unchanged;
//  (c) the converted index page size: kMinRequiredConvertedIndexBufferSize is 786,412 bytes,
//      still holds every conversion's worst case (fan and strip of 0xFFFF 32-bit indices, line
//      loop, quad list) plus the SIMD co-alignment, and with the Vulkan pool's
//      max(this, GraphicsUploadBufferPool::kDefaultPageSize) the page is the 2 MiB default;
//  (d) the assembled tree: Process()'s converted index switch has the kTriangleStrip case with
//      GetTriangleStripListIndexCount, TriangleStripToList is explicitly instantiated, the
//      tessellation path still forces strips to lists, the auto-indexed strip conversion is still
//      there, the Vulkan pool still takes the max with the default page.
// A tree without fix 224 (no TriangleStripToList) is skipped, unless its SOURCES.json lists fix
// 224 as applied (then it fails); "--run-without-fix" runs (c) there, which fails on the 12 MiB.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#if defined(__x86_64__) || defined(_M_X64)
#include <tmmintrin.h>
#endif

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"  // cvar.h's MSVC pragmas
#pragma clang diagnostic ignored "-Wmissing-braces"   // shader.h
#pragma clang diagnostic ignored "-Wunused-private-field"  // ucode.h
#endif
// Everything primitive_processor.h includes comes first, so that only that header itself is
// opened to the check below.
#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/math.h"
#include "xenia/base/mutex.h"
#include "xenia/base/platform.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/shared_memory.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/gpu/xenos.h"
#include "xenia/memory.h"
#include "xenia/ui/graphics_upload_buffer_pool.h"
#define private public
#define protected public
#include "xenia/gpu/primitive_processor.h"
#undef protected
#undef private
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace {

using xe::gpu::PrimitiveProcessor;
using xe::gpu::xenos::PrimitiveType;

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

template <class P>
concept HasFix224 = requires(uint16_t* d, const uint16_t* s) {
  P::TriangleStripToList(d, s, 3u, typename P::PassthroughIndexTransform());
};

// --- (a) TriangleStripToList ---------------------------------------------------------------------
// Direct3D's strip: triangle k of a strip is (v[k], v[k+1], v[k+2]) for even k and
// (v[k+1], v[k], v[k+2]) for odd k, so that every triangle has the winding of the first.
template <typename Index>
std::vector<Index> ExpectedStripList(const std::vector<Index>& v) {
  std::vector<Index> out;
  for (size_t k = 0; k + 2 < v.size(); ++k) {
    if (k & 1) {
      out.insert(out.end(), {v[k + 1], v[k], v[k + 2]});
    } else {
      out.insert(out.end(), {v[k], v[k + 1], v[k + 2]});
    }
  }
  return out;
}

// The auto-indexed conversion Process() already had for non-indexed tessellated strips (copied
// from the tree; (d) checks the tree still has it): indexed strips must give the same triangles
// for the indices 0..n-1.
std::vector<uint16_t> AutoIndexedStripList(uint32_t guest_draw_vertex_count) {
  std::vector<uint16_t> out;
  for (uint32_t i = 2; i < guest_draw_vertex_count; ++i) {
    if ((i & 1) == 0) {
      out.insert(out.end(), {uint16_t(i - 2), uint16_t(i - 1), uint16_t(i)});
    } else {
      out.insert(out.end(), {uint16_t(i - 1), uint16_t(i - 2), uint16_t(i)});
    }
  }
  return out;
}

// Twice the signed area of a triangle of strip vertex indices placed the way a strip is laid
// out: vertex i at (i / 2, i & 1), alternating between two parallel lines. With the strip's
// winding every triangle has the sign of the first one.
double Winding(uint32_t a, uint32_t b, uint32_t c) {
  auto x = [](uint32_t i) { return double(i / 2); };
  auto y = [](uint32_t i) { return double(i & 1); };
  return (x(b) - x(a)) * (y(c) - y(a)) - (x(c) - x(a)) * (y(b) - y(a));
}

template <class P, typename Index, class Transform>
void CheckStripOne(const char* name, const std::vector<Index>& guest, const Transform& transform) {
  const uint32_t n = uint32_t(guest.size());
  const uint32_t host_count = P::GetTriangleStripListIndexCount(n);
  // A guard element past the end catches an overrun.
  std::vector<Index> dest(host_count + 1, Index(0x5A5A5A5A));
  P::TriangleStripToList(dest.data(), guest.data(), n, transform);
  std::vector<Index> transformed;
  for (Index i : guest) transformed.push_back(Index(transform(i)));
  const std::vector<Index> expected = ExpectedStripList(transformed);
  Expect(host_count == expected.size(),
         std::string(name) + ": GetTriangleStripListIndexCount(" + std::to_string(n) + ")");
  Expect(std::equal(expected.begin(), expected.end(), dest.begin()),
         std::string(name) + ": strip of " + std::to_string(n) + " as a list");
  Expect(dest[host_count] == Index(0x5A5A5A5A),
         std::string(name) + ": strip of " + std::to_string(n) + " wrote past its count");
}

template <class P>
void CheckStripToList() {
  using Pass = typename P::PassthroughIndexTransform;
  for (uint32_t n = 0; n <= 40; ++n) {
    std::vector<uint16_t> g16;
    std::vector<uint32_t> g32;
    for (uint32_t i = 0; i < n; ++i) {
      // Arbitrary distinct indices, also with the upper 8 bits set for the 24-bit transforms.
      g16.push_back(uint16_t(0x1234 + i * 0x0101));
      g32.push_back(0xAB000000u | (0x00102030u + i * 0x00010203u));
    }
    CheckStripOne<P>("16-bit passthrough", g16, Pass());
    CheckStripOne<P>("32-bit passthrough", g32, Pass());
    CheckStripOne<P>("32-bit to 24-bit", g32, typename P::To24NonSwappingIndexTransform());
    CheckStripOne<P>("32-bit 8-in-16 to 24-bit", g32, typename P::To24Swapping8In16IndexTransform());
    CheckStripOne<P>("32-bit 8-in-32 to 24-bit", g32, typename P::To24Swapping8In32IndexTransform());
    CheckStripOne<P>("32-bit 16-in-32 to 24-bit", g32,
                     typename P::To24Swapping16In32IndexTransform());

    // The same triangles as the auto-indexed path, and every triangle keeps the winding.
    std::vector<uint16_t> identity;
    for (uint32_t i = 0; i < n; ++i) identity.push_back(uint16_t(i));
    std::vector<uint16_t> dest(P::GetTriangleStripListIndexCount(n));
    P::TriangleStripToList(dest.data(), identity.data(), n, Pass());
    Expect(dest == AutoIndexedStripList(n),
           "indexed strip of " + std::to_string(n) + " matches the auto-indexed conversion");
    for (size_t t = 0; t + 2 < dest.size(); t += 3) {
      Expect(Winding(dest[t], dest[t + 1], dest[t + 2]) * Winding(0, 1, 2) > 0,
             "strip of " + std::to_string(n) + ": triangle " + std::to_string(t / 3) + " winding");
    }
  }
  // The largest strip a draw can have (VGT_DRAW_INITIATOR's 16-bit count).
  std::vector<uint32_t> big(0xFFFF);
  for (uint32_t i = 0; i < big.size(); ++i) big[i] = i * 7;
  CheckStripOne<P>("32-bit 0xFFFF-index strip", big, Pass());
  std::puts("strip to list: ok");
}

// --- (b) ConvertSinglePrimitiveRanges -------------------------------------------------------------
template <class P>
void CheckRanges() {
  using Pass = typename P::PassthroughIndexTransform;
  using Range = typename P::SinglePrimitiveRange;
  // Three strips separated by reset indices 0xFFFF: 5 vertices, 2 vertices (no triangle), 4.
  const std::vector<uint16_t> guest = {10, 11, 12, 13, 14, 0xFFFF, 20, 21, 0xFFFF, 30, 31, 32, 33};
  std::deque<Range> ranges;
  ranges.emplace_back(0, 5, P::GetTriangleStripListIndexCount(5));
  ranges.emplace_back(6, 2, P::GetTriangleStripListIndexCount(2));
  ranges.emplace_back(9, 4, P::GetTriangleStripListIndexCount(4));
  uint32_t host_count = 0;
  for (const Range& r : ranges) host_count += r.host_index_count;
  std::vector<uint16_t> dest(host_count + 1, 0xA5A5);
  P::ConvertSinglePrimitiveRanges(dest.data(), guest.data(), PrimitiveType::kTriangleStrip, Pass(),
                                  ranges.cbegin(), ranges.cend());
  std::vector<uint16_t> expected = ExpectedStripList<uint16_t>({10, 11, 12, 13, 14});
  const std::vector<uint16_t> third = ExpectedStripList<uint16_t>({30, 31, 32, 33});
  expected.insert(expected.end(), third.begin(), third.end());
  Expect(host_count == expected.size(), "reset ranges: host index count");
  Expect(std::equal(expected.begin(), expected.end(), dest.begin()),
         "reset ranges: each strip converted on its own");
  Expect(dest[host_count] == 0xA5A5, "reset ranges: no write past the count");

  // 32-bit indices with the 8-in-32 swap the backend uses for big-endian guest indices.
  const std::vector<uint32_t> g32 = {0x01000000u, 0x02000000u, 0x03000000u, 0x04000000u};
  std::deque<Range> one;
  one.emplace_back(0, 4, P::GetTriangleStripListIndexCount(4));
  std::vector<uint32_t> d32(6);
  P::ConvertSinglePrimitiveRanges(d32.data(), g32.data(), PrimitiveType::kTriangleStrip,
                                  typename P::To24Swapping8In32IndexTransform(), one.cbegin(),
                                  one.cend());
  Expect(d32 == std::vector<uint32_t>({1, 2, 3, 3, 2, 4}), "32-bit swapped strip ranges");

  // The other conversions are unchanged.
  const std::vector<uint16_t> five = {1, 2, 3, 4, 5};
  std::deque<Range> r5;
  r5.emplace_back(0, 5, P::GetTriangleFanListIndexCount(5));
  std::vector<uint16_t> fan(9);
  P::ConvertSinglePrimitiveRanges(fan.data(), five.data(), PrimitiveType::kTriangleFan, Pass(),
                                  r5.cbegin(), r5.cend());
  Expect(fan == std::vector<uint16_t>({2, 3, 1, 3, 4, 1, 4, 5, 1}), "fan to list unchanged");
  std::deque<Range> loop;
  loop.emplace_back(0, 5, P::GetLineLoopStripIndexCount(5));
  std::vector<uint32_t> loop_dest(6);
  const std::vector<uint32_t> five32 = {1, 2, 3, 4, 5};
  P::ConvertSinglePrimitiveRanges(loop_dest.data(), five32.data(), PrimitiveType::kLineLoop,
                                  typename P::To24NonSwappingIndexTransform(), loop.cbegin(),
                                  loop.cend());
  Expect(loop_dest == std::vector<uint32_t>({1, 2, 3, 4, 5, 1}), "line loop to strip unchanged");
  const std::vector<uint16_t> quad = {1, 2, 3, 4};
  std::deque<Range> rq;
  rq.emplace_back(0, 4, P::GetQuadListTriangleListIndexCount(4));
  std::vector<uint16_t> quad_dest(6);
  P::ConvertSinglePrimitiveRanges(quad_dest.data(), quad.data(), PrimitiveType::kQuadList, Pass(),
                                  rq.cbegin(), rq.cend());
  std::vector<uint16_t> quad_expected(6);
  P::QuadListToTriangleList(quad_expected.data(), quad.data(), 4, Pass());
  Expect(quad_dest == quad_expected, "quad list to triangle list unchanged");
  std::puts("primitive reset ranges: ok");
}

// --- (c) converted index page size ----------------------------------------------------------------
void CheckPageSize() {
  constexpr size_t kMin = PrimitiveProcessor::kMinRequiredConvertedIndexBufferSize;
  constexpr size_t kSimd = XE_GPU_PRIMITIVE_PROCESSOR_SIMD_SIZE;
  constexpr size_t kDefaultPage = xe::ui::GraphicsUploadBufferPool::kDefaultPageSize;
  Expect(kMin == sizeof(uint32_t) * (UINT16_MAX - 2) * 3 + kSimd,
         "kMinRequiredConvertedIndexBufferSize is 4 * (0xFFFF - 2) * 3 + SIMD padding, got " +
             std::to_string(kMin));
  // Every conversion's worst case (0xFFFF guest indices, 32-bit) still fits one page.
  const size_t worst[] = {
      PrimitiveProcessor::GetTriangleFanListIndexCount(UINT16_MAX),
      PrimitiveProcessor::GetTriangleStripListIndexCount(UINT16_MAX),
      PrimitiveProcessor::GetLineLoopStripIndexCount(UINT16_MAX),
      PrimitiveProcessor::GetQuadListTriangleListIndexCount(UINT16_MAX),
      UINT16_MAX,  // no conversion (reset index replacement)
  };
  for (size_t count : worst) {
    Expect(count * sizeof(uint32_t) + kSimd <= kMin,
           "a conversion of " + std::to_string(count) + " indices fits kMin");
  }
  // The Vulkan pool: std::max(size_t(kMinRequiredConvertedIndexBufferSize), kDefaultPageSize).
  const size_t vulkan_page = std::max(size_t(kMin), kDefaultPage);
  Expect(vulkan_page == kDefaultPage,
         "the converted index pool uses the 2 MiB default page, got " +
             std::to_string(vulkan_page) + " bytes");
  std::printf("converted index pages: %zu bytes (worst case %zu)\n", vulkan_page, kMin);
}

// --- (d) the assembled tree -----------------------------------------------------------------------
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    Expect(false, "missing file " + path);
    return {};
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void CheckAssembledTree() {
  const std::string gpu = ".deps/xenia-canary/src/xenia/gpu/";
  const std::string cc = ReadFile(gpu + "primitive_processor.cc");
  // Process()'s converted index switch, from the getter's declaration to its default case.
  const size_t getter = cc.find("std::function<uint32_t(uint32_t)> host_index_count_getter;");
  Expect(getter != std::string::npos, "Process() declares host_index_count_getter");
  const size_t getter_default =
      getter == std::string::npos ? std::string::npos : cc.find("default:", getter);
  const std::string getter_switch =
      getter_default == std::string::npos ? std::string() : cc.substr(getter, getter_default - getter);
  const size_t strip_case = getter_switch.find("case xenos::PrimitiveType::kTriangleStrip:");
  Expect(strip_case != std::string::npos,
         "the converted index switch has a kTriangleStrip case (Halo: Reach faces)");
  Expect(strip_case != std::string::npos &&
             getter_switch.find("host_index_count_getter = GetTriangleStripListIndexCount;",
                                strip_case) != std::string::npos,
         "indexed strips count GetTriangleStripListIndexCount");
  for (const char* other : {"GetTriangleFanListIndexCount;", "GetLineLoopStripIndexCount;",
                            "GetQuadListTriangleListIndexCount;"}) {
    Expect(getter_switch.find(std::string("host_index_count_getter = ") + other) !=
               std::string::npos,
           std::string("the converted index switch keeps ") + other);
  }
  Expect(cc.find("XE_GPU_PRIMITIVE_PROCESSOR_INSTANTIATE_CONVERSION(TriangleStripToList)") !=
             std::string::npos,
         "TriangleStripToList is instantiated for every index transform");
  // Strips are only converted when the tessellation path forced them to lists.
  Expect(cc.find("if (guest_primitive_type != xenos::PrimitiveType::kTriangleList) {\n"
                 "          host_primitive_type = xenos::PrimitiveType::kTriangleList;") !=
             std::string::npos,
         "the tessellation path still forces strips and fans to lists");
  Expect(cc.find("GetTriangleStripListIndexCount(cacheable.host_draw_vertex_count);") !=
                 std::string::npos &&
             cc.find("*(host_indices_write++) = uint16_t(i - 1);\n"
                     "                *(host_indices_write++) = uint16_t(i - 2);") !=
                 std::string::npos,
         "the auto-indexed strip conversion (the check's reference) is still in Process()");
  const std::string vk = ReadFile(gpu + "vulkan/vulkan_primitive_processor.cc");
  Expect(vk.find("std::max(size_t(kMinRequiredConvertedIndexBufferSize),\n"
                 "                   ui::GraphicsUploadBufferPool::kDefaultPageSize)") !=
             std::string::npos,
         "the Vulkan converted index pool's page is max(kMin, kDefaultPageSize)");
  const std::string h = ReadFile(gpu + "primitive_processor.h");
  Expect(h.find("* +XE_GPU_PRIMITIVE_PROCESSOR_SIMD_SIZE") == std::string::npos &&
             h.find("*\n      +XE_GPU_PRIMITIVE_PROCESSOR_SIMD_SIZE") == std::string::npos,
         "no '* +SIMD_SIZE' left in primitive_processor.h (#73)");
  std::puts("assembled tree: ok");
}

bool TreeListsFix224() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str().find("\"tools/source-1.0.2/fixes/224-gpu-upstream-small.patch\"") !=
         std::string::npos;
}

template <class P>
int Run(bool run_without_fix) {
  if constexpr (!HasFix224<P>) {
    if (!run_without_fix) {
      if (TreeListsFix224()) {
        std::printf("FAIL: SOURCES.json lists fix 224 as applied, but primitive_processor.h has "
                    "no TriangleStripToList\n");
        return 1;
      }
      std::printf("skip check-gpu-upstream-small (fix 224 left out of this tree)\n");
      return 0;
    }
  } else {
    CheckStripToList<P>();
    CheckRanges<P>();
  }
  CheckPageSize();
  if constexpr (HasFix224<P>) {
    CheckAssembledTree();
  }
  if (failures) {
    std::printf("FAIL: check-gpu-upstream-small (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-gpu-upstream-small");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool run_without_fix = argc > 1 && std::strcmp(argv[1], "--run-without-fix") == 0;
  return Run<PrimitiveProcessor>(run_without_fix);
}
