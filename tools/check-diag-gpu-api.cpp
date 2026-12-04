// SPDX-License-Identifier: MIT
// Fix 273b: `gpu-api` and `measure` in diag.txt (xbox360ps5/diag_switch.hpp,
// xbox360ps5/gpu_diagnostics.hpp).
//  (a) a probe's key words: Word() bit k for the k-th word of Info::keys, set and cleared as the
//      line changes, unknown words noted and ignored;
//  (b) gpu_diag::Timed() is enabled (memory_boost) or `gpu-api on`; Stages() is stages_enabled or
//      `gpu-api on stages`; neither ever sets gpu_diag::enabled or stages_enabled; Scope times
//      only under Timed() and Stages(), Call() under Timed();
//  (c) `measure snap N`: a snap written during play fires once (no `on` needed), one left in the
//      file at start does not, a new value fires again, `all off` holds it;
//  (d) the tree: every gpu_diag::enabled use is classified (behaviour sites keep it, measurement
//      sites use Timed()), the stage lines use Stages(), and the UI loop takes a MEASURE for a
//      snap (started at SnapValue, next to the guide's measure_at).
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273b, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <sys/stat.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/thread_census.hpp") && __has_include("xbox360ps5/gpu_diagnostics.hpp")
#include "xbox360ps5/diag_switch.hpp"
#include "xbox360ps5/gpu_diagnostics.hpp"
#define HAVE_FIX273B 1
#else
#define HAVE_FIX273B 0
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
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) return false;
    at = next + p.size();
  }
  return true;
}
size_t Count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++n;
  return n;
}

#if HAVE_FIX273B
namespace diag = xbox360ps5::diag;
namespace gd = xbox360ps5::gpu_diag;
namespace fs = std::filesystem;

std::vector<std::string> logged;
void Sink(const char* line) { logged.push_back(line); }
fs::path root;
diag::Clock clock_now;
int serial = 0;
void Write(const std::string& text) {
  {
    std::ofstream out(root / "diag.txt", std::ios::binary | std::ios::trunc);
    out << text;
  }
  // A distinct mtime per write, so the engine sees each change.
  ++serial;
  struct stat info;
  ::stat((root / "diag.txt").string().c_str(), &info);
  const auto now = fs::last_write_time(root / "diag.txt");
  fs::last_write_time(root / "diag.txt",
                      now + std::chrono::seconds(clock_now.wall_s - 100 + serial - int64_t(info.st_mtime)));
}
void Poll() {
  clock_now.mono_ns += 1000000000ull;
  clock_now.wall_s += 1;
  diag::Poll(clock_now);
}
void Start(const std::string& text) {
  diag::testing::Reset();
  logged.clear();
  diag::SetSink(&Sink);
  std::error_code e;
  fs::remove_all(root, e);
  fs::create_directories(root);
  clock_now.mono_ns = 1000000000ull;
  clock_now.wall_s = int64_t(::time(nullptr));
  if (!text.empty()) Write(text);
  diag::Load(root.string().c_str(), "", clock_now);
}

void CheckWords() {
  const diag::Info& info = diag::kProbes[size_t(diag::Id::kGpuApi)];
  Expect(std::string(info.keys) == "stages", "(a) gpu-api's key words are 'stages'");
  Expect(diag::detail::WordBits(info, "stages") == 1u && diag::detail::WordBits(info, "") == 0u &&
             diag::detail::WordBits(info, "stage") == 0u,
         "(a) WordBits: bit 0 for 'stages' only");
  diag::Info two = info;
  two.keys = "alpha beta";
  Expect(diag::detail::WordBits(two, "beta") == 2u && diag::detail::WordBits(two, "beta alpha") == 3u,
         "(a) WordBits: the k-th key is bit k");
  Start("gpu-api on stages\n");
  Expect(diag::Enabled(diag::Id::kGpuApi) && diag::Word(diag::Id::kGpuApi, 0), "(a) gpu-api on stages: on, word set");
  Write("gpu-api on\n");
  Poll();
  Expect(diag::Enabled(diag::Id::kGpuApi) && !diag::Word(diag::Id::kGpuApi, 0), "(a) the word cleared with the line");
  Write("gpu-api on fast\nthread-census on extra\n");
  Poll();
  bool noted_fast = false, noted_extra = false;
  for (const std::string& l : logged) {
    noted_fast |= Has(l, "gpu-api: unknown word 'fast'");
    noted_extra |= Has(l, "thread-census: unknown word 'extra'");
  }
  Expect(noted_fast && noted_extra && diag::Enabled(diag::Id::kThreadCensus),
         "(a) unknown words are noted and ignored; the probe stays on");
}

void CheckTimed() {
  gd::enabled = false;
  gd::stages_enabled = false;
  Start("");
  Expect(!gd::Timed() && !gd::Stages(), "(b) off without memory_boost and without diag");
  gd::Reset();
  { gd::Scope s(gd::Kind::pipeline); }
  gd::Call(gd::Kind::submit, [] { return 0; });
  Expect(gd::counters[unsigned(gd::Kind::pipeline)].calls == 0 && gd::counters[unsigned(gd::Kind::submit)].calls == 0,
         "(b) nothing timed while off");
  Write("gpu-api on\n");
  Poll();
  Expect(gd::Timed() && !gd::Stages(), "(b) gpu-api on: Timed, not Stages");
  Expect(!gd::enabled && !gd::stages_enabled, "(b) gpu-api never sets gpu_diag::enabled or stages_enabled");
  { gd::Scope s(gd::Kind::pipeline); }
  gd::Call(gd::Kind::submit, [] { return 0; });
  Expect(gd::counters[unsigned(gd::Kind::pipeline)].calls == 0, "(b) a stage Scope needs Stages()");
  Expect(gd::counters[unsigned(gd::Kind::submit)].calls == 1, "(b) Call() times under Timed()");
  Write("gpu-api on stages\n");
  Poll();
  { gd::Scope s(gd::Kind::pipeline); }
  Expect(gd::Stages() && gd::counters[unsigned(gd::Kind::pipeline)].calls == 1, "(b) gpu-api on stages: Scope times");
  Write("gpu-api off stages\n");
  Poll();
  Expect(!gd::Timed() && !gd::Stages(), "(b) the word alone does not turn the stages on");
  gd::enabled = true;
  Expect(gd::Timed() && !gd::Stages(), "(b) memory_boost alone: Timed");
  gd::stages_enabled = true;
  Expect(gd::Stages(), "(b) stages_enabled (bug report) still works");
  gd::enabled = false;
  gd::stages_enabled = false;
  gd::Reset();
}

void CheckMeasureSnap() {
  Start("measure snap 1\n");  // left in the file: the baseline
  uint32_t seen = diag::SnapValue(diag::Id::kMeasure);
  Expect(!diag::Snapped(diag::Id::kMeasure, seen), "(c) a snap left in the file does not fire at start");
  Write("measure snap 2\n");
  Poll();
  Expect(diag::Snapped(diag::Id::kMeasure, seen), "(c) a new snap fires, without 'on'");
  Expect(!diag::Snapped(diag::Id::kMeasure, seen), "(c) ... once");
  Write("measure snap 2\n# edited\n");
  Poll();
  Expect(!diag::Snapped(diag::Id::kMeasure, seen), "(c) the same value again does not fire");
  Write("measure snap 3\nall off\n");
  Poll();
  Expect(!diag::Snapped(diag::Id::kMeasure, seen), "(c) all off holds a snap");
  Write("measure snap 4\n");
  Poll();
  Expect(diag::Snapped(diag::Id::kMeasure, seen), "(c) the next value fires again");
  bool logged_snap = false;
  for (const std::string& l : logged) logged_snap |= Has(l, "Diag: measure snap at +");
  Expect(logged_snap, "(c) the snap is logged");
  diag::Stop();
}
#endif

// Every gpu_diag::enabled use in the tree, by file: behaviour (kept) or the switch itself.
void CheckTree() {
  const std::map<std::string, size_t> enabled_uses = {
      {"platform/ps5/memory_ps5.cpp", 1},                         // :240 bridging pages (behaviour)
      {".deps/xenia-canary/src/xenia/gpu/shared_memory.cc", 5},  // unwatched, pinning, cache, window
      {".deps/xenia-canary/src/xenia/memory.cc", 1},             // a protection skipped
      {"src/canary_game_main.cpp", 3},  // set from memory_boost; experimental summary; auto-MEASURE
  };
  const std::map<std::string, size_t> timed_uses = {
      {"platform/ps5/memory_ps5.cpp", 1},
      {".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc", 2},
      {".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_pipeline_cache.cc", 2},
      {".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_shared_memory.cc", 1},
      {"src/canary_game_main.cpp", 2},
  };
  const std::regex use(R"(gpu_diag::enabled\b)");
  std::map<std::string, size_t> found;
  for (const char* dir : {"src", "platform", "port", "include", "reconstructed", ".deps/xenia-canary/src"}) {
    std::error_code e;
    if (!std::filesystem::is_directory(dir, e)) continue;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, e);
         it != std::filesystem::recursive_directory_iterator(); it.increment(e)) {
      if (e || !it->is_regular_file()) continue;
      const std::string ext = it->path().extension().string();
      if (ext != ".cc" && ext != ".cpp" && ext != ".h" && ext != ".hpp" && ext != ".inc") continue;
      const std::string path = it->path().generic_string();
      if (path == "include/xbox360ps5/gpu_diagnostics.hpp") continue;
      const std::string text = ReadText(path);
      const size_t n = size_t(std::distance(std::sregex_iterator(text.begin(), text.end(), use), std::sregex_iterator()));
      if (n) found[path] = n;
    }
  }
  for (const auto& [path, n] : found) {
    const auto want = enabled_uses.find(path);
    Expect(want != enabled_uses.end() && want->second == n,
           "(d) " + path + ": " + std::to_string(n) + " gpu_diag::enabled use(s) not classified by fix 273b "
           "(a measurement site uses gpu_diag::Timed(); a behaviour site goes into this check's list)");
  }
  for (const auto& [path, n] : enabled_uses)
    Expect(found.count(path) && found[path] == n, "(d) " + path + ": expected " + std::to_string(n) +
                                                      " behaviour use(s) of gpu_diag::enabled");
  for (const auto& [path, n] : timed_uses)
    Expect(Count(ReadText(path), "xbox360ps5::gpu_diag::Timed()") == n,
           "(d) " + path + ": expected " + std::to_string(n) + " gpu_diag::Timed() site(s)");
  const std::string mem = ReadText("platform/ps5/memory_ps5.cpp");
  Expect(InOrder(mem, {"if (xbox360ps5::gpu_diag::enabled.load(std::memory_order_relaxed)) {",
                       "Already-correct pages do not split",
                       "const bool timed = xbox360ps5::gpu_diag::Timed();", "if (timed) clock_gettime("}),
         "(d) memory_ps5.cpp: the page bridging stays on enabled, the clock reads follow Timed()");
  const std::string h = ReadText("include/xbox360ps5/gpu_diagnostics.hpp");
  Expect(InOrder(h, {"inline bool Timed() {", "enabled.load(std::memory_order_relaxed) || diag::Enabled(diag::Id::kGpuApi)",
                     "inline bool Stages() {", "stages_enabled.load(std::memory_order_relaxed) ||",
                     "diag::Enabled(diag::Id::kGpuApi) && diag::Word(diag::Id::kGpuApi, 0)",
                     "active_(Timed() && Stages())", "if (!Timed()) return fn(std::forward<Args>(args)...);"}),
         "(d) gpu_diagnostics.hpp: Timed(), Stages(), Scope and Call");
  const std::string m = ReadText("src/canary_game_main.cpp");
  Expect(Count(m, "!xbox360ps5::gpu_diag::Stages()) continue;") == 2 && !Has(m, "!xbox360ps5::gpu_diag::stages_enabled"),
         "(d) the startup and periodic stage lines use Stages()");
  Expect(Has(m, "xbox360ps5::gpu_diag::enabled = settings.memory_boost != 0;"), "(d) memory_boost still sets enabled");
  Expect(InOrder(m, {"auto measure_at = std::chrono::steady_clock::time_point::max();",
                     "uint32_t measure_snap_seen = xbox360ps5::diag::SnapValue(xbox360ps5::diag::Id::kMeasure);",
                     "if (xbox360ps5::diag::Snapped(xbox360ps5::diag::Id::kMeasure, measure_snap_seen)) {",
                     "measure_at = std::chrono::steady_clock::now();",
                     "if (std::chrono::steady_clock::now() >= measure_at) {", "MeasurePerformance(emulator, fps);"}),
         "(d) the UI loop: a measure snap starts the guide's MEASURE");
  Expect(InOrder(m, {"if (xbox360ps5::gpu_diag::enabled && !auto_measured && sample_when_slow) {"}),
         "(d) the automatic MEASURE stays on enabled (gpu-api never freezes the picture)");
}

}  // namespace

int main() {
#if HAVE_FIX273B
  root = std::filesystem::temp_directory_path() / ("check-diag-gpu-api-" + std::to_string(::time(nullptr)));
  CheckWords();
  CheckTimed();
  CheckMeasureSnap();
  std::error_code e;
  std::filesystem::remove_all(root, e);
  if (!ReadText("src/canary_game_main.cpp").empty()) CheckTree();
#else
  if (ReadText("SOURCES.json").find("273b-diag-web-census") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273b, but its headers are missing\n");
    return 1;
  }
  std::printf("check-diag-gpu-api: skipped (fix 273b left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-gpu-api: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-gpu-api: all checks passed\n");
  return 0;
}
