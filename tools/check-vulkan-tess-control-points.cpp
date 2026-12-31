// SPDX-License-Identifier: MIT
// Fix 224b (tools/source-1.0.2/fixes/224b-vulkan-tess-control-points.patch): tessellated
// triangle and quad lists get 3 and 4 control points per patch on Vulkan, as on Direct3D 12.
// Before, VulkanPipelineCache made every discrete and continuous tessellated draw a patch list of
// 1 control point with the *_1cp hull shader, also for the control-point-indexed domain shaders
// (kTriangleDomainCPIndexed / kQuadDomainCPIndexed) that read 3 or 4 control point indices: two
// corners of every triangle were undefined (Halo: Reach 4D53085B: spikes on the characters' faces
// once fix 224 part 1 let their indexed tessellated strips through).
//
// The check includes the REAL xenia/gpu/vulkan/tessellation_control_points.h and drives:
//  (a) for every (tessellation mode, domain host vertex shader type) pair that
//      PrimitiveProcessor::Process produces: the Vulkan patch control point count equals Direct3D
//      12's patch list topology, the hull shader chosen from it (GetTessellationControlShader's
//      3cp/4cp/1cp choice) outputs exactly as many control points as the SPIR-V domain shader's
//      xe_in_control_point_index array holds, and it never reads past its input patch;
//  (b) a patch assembly model: a 9x12 grid drawn as an indexed strip with primitive resets,
//      converted to a list as fix 224 does, then cut into patches of the chosen size: the corners
//      the domain shaders see must be exactly the 176 mesh triangles (with 1 control point: 528
//      patches with undefined corners);
//  (c) the assembled tree (the current directory, or the path given after the options): the hull
//      shaders' layout(vertices = N), the domain shader's array sizes in
//      spirv_shader_translator.cc, Direct3D 12's 3 control point topology for triangle lists, and
//      in vulkan_pipeline_cache.cc the helper included and called at exactly the three sites (hull
//      shader at creation, for stored pipelines, patchControlPoints), each with the adaptive mode,
//      the quad patch type and the description's vertex shader modification, the 3cp/4cp hull
//      shaders still chosen by use_control_point_count, and no `patchControlPoints = 1;` or
//      adaptive-only hull shader choice left.
// A tree without fix 224b (no tessellation_control_points.h) is skipped, unless its SOURCES.json
// lists fix 224b as applied (then it fails); "--run-without-fix" runs (a)-(c) there with the old
// rule (1 control point unless adaptive), which fails.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#if __has_include("xenia/gpu/vulkan/tessellation_control_points.h")
#include "xenia/gpu/vulkan/tessellation_control_points.h"
#define CHECK_HAS_FIX224B 1
#else
#include "xenia/gpu/shader.h"
#define CHECK_HAS_FIX224B 0
#endif

using xe::gpu::Shader;
using HT = Shader::HostVertexShaderType;

namespace {
int failures = 0, checks = 0;
void Expect(bool ok, const std::string& what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

#if CHECK_HAS_FIX224B
uint32_t ControlPoints(bool adaptive, bool quad, HT type) {
  return xe::gpu::vulkan::GetTessellationPatchControlPointCount(adaptive, quad, type);
}
#else
// The tree before fix 224b: 1 control point unless adaptive (--run-without-fix).
uint32_t ControlPoints(bool adaptive, bool quad, HT) { return adaptive ? (quad ? 4 : 3) : 1; }
#endif

enum class Mode { kDiscrete, kContinuous, kAdaptive };
const char* ModeName(Mode m) {
  return m == Mode::kDiscrete ? "discrete" : m == Mode::kContinuous ? "continuous" : "adaptive";
}
const char* TypeName(HT t) {
  switch (t) {
    case HT::kTriangleDomainCPIndexed: return "TriangleDomainCPIndexed";
    case HT::kTriangleDomainPatchIndexed: return "TriangleDomainPatchIndexed";
    case HT::kQuadDomainCPIndexed: return "QuadDomainCPIndexed";
    case HT::kQuadDomainPatchIndexed: return "QuadDomainPatchIndexed";
    default: return "?";
  }
}
bool IsQuad(HT t) { return t == HT::kQuadDomainCPIndexed || t == HT::kQuadDomainPatchIndexed; }
bool IsCP(HT t) { return t == HT::kTriangleDomainCPIndexed || t == HT::kQuadDomainCPIndexed; }

// What PrimitiveProcessor::Process produces: CP-indexed for host triangle/quad lists in discrete
// and continuous mode only; patch-indexed for triangle/quad patches in every mode.
std::vector<std::pair<Mode, HT>> ProducedCombinations() {
  std::vector<std::pair<Mode, HT>> out;
  for (Mode m : {Mode::kDiscrete, Mode::kContinuous}) {
    out.push_back({m, HT::kTriangleDomainCPIndexed});
    out.push_back({m, HT::kQuadDomainCPIndexed});
  }
  for (Mode m : {Mode::kDiscrete, Mode::kContinuous, Mode::kAdaptive}) {
    out.push_back({m, HT::kTriangleDomainPatchIndexed});
    out.push_back({m, HT::kQuadDomainPatchIndexed});
  }
  return out;
}

// Direct3D 12: d3d12_command_processor.cc's patch list topology by host primitive type.
uint32_t D3D12ControlPoints(Mode m, HT t) {
  if (IsCP(t)) return IsQuad(t) ? 4 : 3;                   // kTriangleList / kQuadList
  return m == Mode::kAdaptive ? (IsQuad(t) ? 4 : 3) : 1;  // k*Patch
}
// spirv_shader_translator.cc StartVertexOrTessEvalShaderBeforeMain: xe_in_control_point_index.
uint32_t DomainShaderInputs(HT t) {
  if (t == HT::kTriangleDomainCPIndexed) return 3;
  if (t == HT::kQuadDomainCPIndexed) return 4;
  return 1;
}
// VulkanPipelineCache::GetTessellationControlShader's module and its layout(vertices = N) out
// (the passthrough ones read in_index[gl_InvocationID]; the adaptive ones every input corner).
struct HullShader {
  std::string name;
  uint32_t outputs;
};
HullShader ChooseHullShader(Mode m, bool quad, bool use_control_point_count) {
  if (m == Mode::kAdaptive) return {quad ? "adaptive_quad" : "adaptive_triangle", 1};
  std::string base = m == Mode::kDiscrete ? "discrete_" : "continuous_";
  base += quad ? "quad_" : "triangle_";
  if (use_control_point_count) return {base + (quad ? "4cp" : "3cp"), quad ? 4u : 3u};
  return {base + "1cp", 1};
}

void CheckDecisions() {
  for (auto [m, t] : ProducedCombinations()) {
    bool quad = IsQuad(t);
    uint32_t cp = ControlPoints(m == Mode::kAdaptive, quad, t);
    std::string where = std::string(ModeName(m)) + " " + TypeName(t);
    Expect(cp == D3D12ControlPoints(m, t),
           where + ": Vulkan " + std::to_string(cp) + " control points, Direct3D 12 " +
               std::to_string(D3D12ControlPoints(m, t)));
    HullShader hs = ChooseHullShader(m, quad, cp > 1);
    Expect(hs.outputs == DomainShaderInputs(t),
           where + ": hull shader " + hs.name + " outputs " + std::to_string(hs.outputs) +
               ", the domain shader reads " + std::to_string(DomainShaderInputs(t)));
    Expect(cp >= hs.outputs, where + ": hull shader " + hs.name + " reads past its patch");
  }
}

// (b) An indexed strip grid with primitive resets, converted to a list (Direct3D order), drawn as
// patches of `cp` control points; the triangles the domain shaders see, with -1 for a corner past
// the patch (undefined on the host).
std::vector<std::tuple<int, int, int>> Mesh(const std::vector<int>& list) {
  std::vector<std::tuple<int, int, int>> tris;
  for (size_t i = 0; i + 2 < list.size(); i += 3) tris.emplace_back(list[i], list[i + 1], list[i + 2]);
  return tris;
}
std::vector<std::tuple<int, int, int>> DomainCorners(const std::vector<int>& list, uint32_t cp,
                                                     uint32_t ds_inputs) {
  std::vector<std::tuple<int, int, int>> tris;
  for (size_t p = 0; p + cp <= list.size(); p += cp) {
    int c[3];
    for (uint32_t i = 0; i < 3; ++i) c[i] = (i < ds_inputs && i < cp) ? list[p + i] : -1;
    tris.emplace_back(c[0], c[1], c[2]);
  }
  return tris;
}
void CheckModel() {
  const int w = 9, h = 12;
  std::vector<int> list;  // fix 224: TriangleStripToList per reset range (one strip per row)
  for (int row = 0; row + 1 < h; ++row) {
    std::vector<int> strip;
    for (int col = 0; col < w; ++col) {
      strip.push_back(row * w + col);
      strip.push_back((row + 1) * w + col);
    }
    for (size_t i = 0; i + 2 < strip.size(); ++i) {
      if (i & 1) {
        list.insert(list.end(), {strip[i + 1], strip[i], strip[i + 2]});
      } else {
        list.insert(list.end(), {strip[i], strip[i + 1], strip[i + 2]});
      }
    }
  }
  auto mesh = Mesh(list);
  Expect(mesh.size() == size_t((w - 1) * 2 * (h - 1)), "model: the grid has 176 triangles");
  for (Mode m : {Mode::kDiscrete, Mode::kContinuous}) {
    HT t = HT::kTriangleDomainCPIndexed;
    uint32_t cp = ControlPoints(m == Mode::kAdaptive, false, t);
    auto seen = DomainCorners(list, cp, DomainShaderInputs(t));
    Expect(seen == mesh, std::string("model ") + ModeName(m) + ": " + std::to_string(seen.size()) +
                             " patches drawn with " + std::to_string(cp) +
                             " control points are not the 176 mesh triangles");
  }
  // The old behaviour (1 control point) must be caught by the same comparison.
  auto old = DomainCorners(list, 1, DomainShaderInputs(HT::kTriangleDomainCPIndexed));
  Expect(old != mesh && old.size() == 3 * mesh.size(),
         "model: 1 control point should give 528 patches with undefined corners");
}

std::string Slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
size_t Count(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
  return n;
}
// The argument lists of every call of `name(` in `src`, up to the matching parenthesis.
std::vector<std::string> CallArguments(const std::string& src, const std::string& name) {
  std::vector<std::string> out;
  const std::string open = name + "(";
  for (size_t p = src.find(open); p != std::string::npos; p = src.find(open, p + 1)) {
    size_t i = p + open.size();
    int depth = 1;
    size_t start = i;
    while (i < src.size() && depth > 0) {
      if (src[i] == '(') ++depth;
      if (src[i] == ')') --depth;
      ++i;
    }
    out.push_back(src.substr(start, i - start));
  }
  return out;
}

void CheckTree(const std::string& root) {
  const std::string gpu = root + "/.deps/xenia-canary/src/xenia/gpu/";
  // Hull shaders: layout(vertices = N) out.
  for (const char* m : {"discrete", "continuous"}) {
    for (auto [name, n] : std::vector<std::pair<std::string, int>>{
             {"triangle_1cp", 1}, {"triangle_3cp", 3}, {"quad_1cp", 1}, {"quad_4cp", 4}}) {
      std::string file = gpu + "shaders/" + m + "_" + name + ".hs.glsl";
      std::string src = Slurp(file);
      Expect(!src.empty(), "tree: " + file + " missing");
      Expect(src.find("layout(vertices = " + std::to_string(n) + ") out;") != std::string::npos,
             "tree: " + file + " does not output " + std::to_string(n) + " control points");
    }
  }
  // Domain shader array sizes.
  std::string tr = Slurp(gpu + "spirv_shader_translator.cc");
  Expect(std::regex_search(tr, std::regex(R"(kTriangleDomainCPIndexed:\s*control_point_count = 3;)")),
         "tree: the domain shader reads 3 control point indices for triangle lists");
  Expect(std::regex_search(tr, std::regex(R"(kQuadDomainCPIndexed:\s*control_point_count = 4;)")),
         "tree: the domain shader reads 4 control point indices for quad lists");
  // Direct3D 12 topology.
  std::string d3d = Slurp(gpu + "d3d12/d3d12_command_processor.cc");
  Expect(std::regex_search(d3d, std::regex(R"(case xenos::PrimitiveType::kTriangleList:\s*primitive_topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;)")),
         "tree: Direct3D 12 uses 3 control points for tessellated triangle lists");
  // Vulkan sites.
  std::string vk = Slurp(gpu + "vulkan/vulkan_pipeline_cache.cc");
  Expect(!vk.empty(), "tree: vulkan_pipeline_cache.cc missing");
  Expect(vk.find("#include \"xenia/gpu/vulkan/tessellation_control_points.h\"") != std::string::npos,
         "tree: vulkan_pipeline_cache.cc includes the helper");
  if (vk.find("bool VulkanPipelineCache::UsesPerCornerControlPoints(") != std::string::npos) {
    // UCL's core (docs/UCL-CORE.md) has upstream's own fix: one test for the three sites.
    Expect(std::regex_search(vk, std::regex(
               R"(UsesPerCornerControlPoints\(\s*const PipelineDescription& description\) \{\s*if \(description\.tessellation_mode == PipelineTessellationMode::kAdaptive\) \{\s*return true;)")),
           "tree: adaptive patches take every corner");
    Expect(std::regex_search(vk, std::regex(
               R"(return host_vertex_shader_type ==\s*Shader::HostVertexShaderType::kTriangleDomainCPIndexed \|\|\s*host_vertex_shader_type ==\s*Shader::HostVertexShaderType::kQuadDomainCPIndexed;)")),
           "tree: triangle and quad lists take every corner, patch-indexed draws do not");
    Expect(vk.find("description.tessellation_patch,\n        UsesPerCornerControlPoints(description));") != std::string::npos &&
               vk.find("pipeline_description.tessellation_patch,\n            UsesPerCornerControlPoints(pipeline_description));") !=
                   std::string::npos,
           "tree: both hull shader choices go by it");
    Expect(std::regex_search(vk, std::regex(
               R"(if \(UsesPerCornerControlPoints\(description\)\) \{\s*tessellation_state\.patchControlPoints =\s*\(description\.tessellation_patch ==\s*PipelineTessellationPatchType::kTriangle\)\s*\? 3\s*: 4;\s*\} else \{\s*tessellation_state\.patchControlPoints = 1;)")) &&
               Count(vk, "patchControlPoints =") == 2,
           "tree: patchControlPoints goes by it");
    for (const char* hs : {"discrete_triangle_3cp_hs_", "discrete_quad_4cp_hs_", "continuous_triangle_3cp_hs_",
                           "continuous_quad_4cp_hs_"})
      Expect(std::regex_search(vk, std::regex(std::string(R"(use_control_point_count\s*\? )") + hs)),
             std::string("tree: GetTessellationControlShader still has '") + hs + "'");
    return;
  }
  auto calls = CallArguments(vk, "GetTessellationPatchControlPointCount");
  Expect(calls.size() == 3,
         "tree: the helper is used at exactly the three sites (hull shader at creation, for stored "
         "pipelines, patchControlPoints), found " + std::to_string(calls.size()));
  for (const std::string& a : calls) {
    Expect(a.find("tessellation_mode ==") != std::string::npos &&
               a.find("PipelineTessellationMode::kAdaptive") != std::string::npos &&
               a.find("tessellation_patch ==") != std::string::npos &&
               a.find("PipelineTessellationPatchType::kQuad") != std::string::npos &&
               std::regex_search(a, std::regex(R"(SpirvShaderTranslator::Modification\(\s*(pipeline_)?description\.vertex_shader_modification\)\s*\.vertex\.host_vertex_shader_type)")),
           "tree: a helper call passes the adaptive mode, the quad patch type and the "
           "description's vertex shader modification's host vertex shader type");
  }
  Expect(Count(vk, "use_control_point_count =") == 2 &&
             std::regex_search(vk, std::regex(R"(use_control_point_count =\s*GetTessellationPatchControlPointCount\()")),
         "tree: both hull shader choices take use_control_point_count from the helper");
  Expect(vk.find("patchControlPoints = 1;") == std::string::npos,
         "tree: no unconditional patchControlPoints = 1 is left");
  Expect(!std::regex_search(vk, std::regex(R"(use_control_point_count\s*=\s*\(\s*(pipeline_)?description\.tessellation_mode\s*==\s*PipelineTessellationMode::kAdaptive\s*\);)")),
         "tree: no hull shader choice depends on adaptive mode only");
  Expect(std::regex_search(vk, std::regex(R"(patchControlPoints\s*=\s*GetTessellationPatchControlPointCount\()")),
         "tree: patchControlPoints comes from the helper");
  for (const char* hs : {"use_control_point_count ? discrete_triangle_3cp_hs_",
                         "use_control_point_count ? discrete_quad_4cp_hs_",
                         "use_control_point_count ? continuous_triangle_3cp_hs_",
                         "use_control_point_count ? continuous_quad_4cp_hs_"}) {
    Expect(vk.find(hs) != std::string::npos,
           std::string("tree: GetTessellationControlShader still has '") + hs + "'");
  }
}

bool TreeListsFix224b() {
  std::string s = Slurp("SOURCES.json");
  return s.find("\"tools/source-1.0.2/fixes/224b-vulkan-tess-control-points.patch\"") !=
         std::string::npos;
}
}  // namespace

int main(int argc, char** argv) {
  bool run_without_fix = false;
  std::string root = ".";
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--run-without-fix") == 0) {
      run_without_fix = true;
    } else {
      root = argv[i];
    }
  }
  if (!CHECK_HAS_FIX224B && !run_without_fix) {
    if (TreeListsFix224b()) {
      std::printf("FAIL: SOURCES.json lists fix 224b as applied, but there is no "
                  "xenia/gpu/vulkan/tessellation_control_points.h\n");
      return 1;
    }
    std::printf("skip check-vulkan-tess-control-points (fix 224b left out of this tree)\n");
    return 0;
  }
  CheckDecisions();
  CheckModel();
  CheckTree(root);
  std::printf("%s: check-vulkan-tess-control-points, %d checks, %d failures\n",
              failures ? "FAIL" : "PASS", checks, failures);
  return failures ? 1 : 0;
}
