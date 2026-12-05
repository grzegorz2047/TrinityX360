// SPDX-License-Identifier: MIT
// Fix 273c: the `heap-map` probe (xbox360ps5/heap_map.hpp, the snap hook in
// xbox360ps5/diag_switch.hpp, src/canary_game_main.cpp's setup points).
//  (a) the map's difference: regions of 16 MiB or more that appeared or went (same start, end,
//      protection and type), small ones ignored, at most 24 lines and a count of the rest;
//  (b) the stage line (direct free, regions, the large ones) and the Mapper: the first point of a
//      process gives the summary only, the next ones the difference with the last;
//  (c) SetSnapper: the diag thread calls the snapper once for each new snap value, with or without
//      `on`, not for a value left in the file at start, and never under `all off`;
//  (d) the tree: the five setup points (before Setup; the audio, graphics and input factories;
//      after Setup) call HeapMapStage only while the probe is on, the snapper is set before Load,
//      main replaces no operator new, and the test-only marker exists only under
//      XBOX360PS5_DIAG_HEAP_NEW.
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273c, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <sys/stat.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/heap_map.hpp")
#include "xbox360ps5/diag_switch.hpp"
#include "xbox360ps5/heap_map.hpp"
#define HAVE_FIX273C 1
#else
#define HAVE_FIX273C 0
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

#if HAVE_FIX273C
namespace hm = xbox360ps5::heap_map;
namespace diag = xbox360ps5::diag;
namespace fs = std::filesystem;
constexpr uint64_t MiB = uint64_t(1) << 20;

void CheckDifference() {
  const std::vector<hm::Region> before = {
      {0x2000000000ull, 0x2000000000ull + 32 * MiB, 3, 1},   // stays
      {0x2100000000ull, 0x2100000000ull + 64 * MiB, 3, 1},   // goes
      {0x2200000000ull, 0x2200000000ull + 4 * MiB, 3, 1},    // small: never written
      {0x2300000000ull, 0x2300000000ull + 16 * MiB, 1, 1},   // protection changes
  };
  const std::vector<hm::Region> after = {
      {0x2000000000ull, 0x2000000000ull + 32 * MiB, 3, 1},
      {0x2003000000ull, 0x2003000000ull + 416 * MiB, 3, 0}, // new
      {0x2300000000ull, 0x2300000000ull + 16 * MiB, 3, 1},
  };
  const std::vector<std::string> lines = hm::MapDifference("after setup", before, after);
  Expect(lines.size() == 4, "(a) two new and two gone: " + std::to_string(lines.size()));
  Expect(lines.size() == 4 && lines[0] == "Diag heap-map after setup: new 002003000000-00201d000000 416 MiB prot=3 type=0",
         "(a) the new line: " + (lines.empty() ? std::string() : lines[0]));
  Expect(lines.size() == 4 && lines[1] == "Diag heap-map after setup: new 002300000000-002301000000 16 MiB prot=3 type=1" &&
             lines[2] == "Diag heap-map after setup: gone 002100000000-002104000000 64 MiB prot=3 type=1" &&
             lines[3] == "Diag heap-map after setup: gone 002300000000-002301000000 16 MiB prot=1 type=1",
         "(a) a protection change is gone and new; small regions are left out");
  std::vector<hm::Region> many;
  for (uint64_t i = 0; i < 30; ++i) many.push_back({0x3000000000ull + i * 32 * MiB, 0x3000000000ull + (i + 1) * 32 * MiB, 3, 1});
  const std::vector<std::string> capped = hm::MapDifference("snap 1", {}, many);
  Expect(capped.size() == hm::kLinesPerStage + 1 && capped.back() == "Diag heap-map snap 1: 6 more changed regions not written",
         "(a) at most 24 lines and the rest counted");
}

void CheckStages() {
  const std::vector<hm::Region> map = {{0x1000, 0x2000, 1, 1}, {0x2000000000ull, 0x2000000000ull + 32 * MiB, 3, 1},
                                       {0x2100000000ull, 0x2100000000ull + 208 * MiB, 3, 1}};
  Expect(hm::StageLine("before setup", int64_t(5787) * int64_t(MiB), map, false) ==
             "Diag heap-map before setup: direct free 5787 MiB; map 3 regions, 2 of 16 MiB or more holding 240 MiB",
         "(b) the stage line: " + hm::StageLine("before setup", int64_t(5787) * int64_t(MiB), map, false));
  Expect(hm::StageLine("snap 2", -1, {}, true) ==
             "Diag heap-map snap 2: direct free not known; map 0 regions (walk cut there), 0 of 16 MiB or more holding 0 MiB",
         "(b) unknown free memory and a cut walk are said");
  hm::Mapper mapper;
  std::vector<std::string> lines = mapper.Stage("before setup", map, 0, false);
  Expect(lines.size() == 1, "(b) the first point of a process: the summary only");
  std::vector<hm::Region> next = map;
  next.push_back({0x2200000000ull, 0x2200000000ull + 416 * MiB, 3, 1});
  lines = mapper.Stage("audio factory (memory and processor made)", next, 0, false);
  Expect(lines.size() == 2 && Has(lines[1], "Diag heap-map audio factory (memory and processor made): new 002200000000-"),
         "(b) the next point: the summary and what changed");
  lines = mapper.Stage("graphics factory (audio system made)", next, 0, false);
  Expect(lines.size() == 1, "(b) nothing changed: the summary only");
}

std::vector<std::string> logged;
void Sink(const char* line) { logged.push_back(line); }
std::vector<uint32_t> snaps;
void Snapper(uint32_t snap) { snaps.push_back(snap); }
fs::path root;
diag::Clock clock_now;
int serial = 0;
void Write(const std::string& text) {
  {
    std::ofstream out(root / "diag.txt", std::ios::binary | std::ios::trunc);
    out << text;
  }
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
  snaps.clear();
  diag::SetSink(&Sink);
  std::error_code e;
  fs::remove_all(root, e);
  fs::create_directories(root);
  clock_now.mono_ns = 1000000000ull;
  clock_now.wall_s = int64_t(::time(nullptr));
  if (!text.empty()) Write(text);
  diag::SetSnapper(diag::Id::kHeapMap, &Snapper);
  diag::Load(root.string().c_str(), "", clock_now);
}

void CheckSnapper() {
  // A snap left in the file at start does not fire; `heap-map on` alone does not either.
  Start("heap-map on snap 1\n");
  Poll();
  Expect(snaps.empty() && diag::Enabled(diag::Id::kHeapMap), "(c) a snap left in the file at start does not fire");
  Write("heap-map on snap 2\n");
  Poll();
  Poll();
  Expect(snaps.size() == 1, "(c) a new snap value fires once");
  Write("heap-map snap 3\n");
  Poll();
  Expect(snaps.size() == 2 && !diag::Enabled(diag::Id::kHeapMap), "(c) a snap needs no `on`");
  Write("all off\nheap-map snap 4\n");
  Poll();
  Expect(snaps.size() == 2, "(c) `all off` holds the snap");
  Write("");
  Poll();
  Expect(snaps.size() == 2, "(c) a removed line fires nothing");
  // No file at start: a file written during play fires.
  Start("");
  Write("heap-map snap 1\n");
  Poll();
  Expect(snaps.size() == 1, "(c) a file created during play fires");
  diag::SetSnapper(diag::Id::kHeapMap, nullptr);
  Write("heap-map snap 2\n");
  Poll();
  Expect(snaps.size() == 1, "(c) no snapper, nothing called");
  const diag::Info& info = diag::kProbes[size_t(diag::Id::kHeapMap)];
  Expect(std::string(info.name) == "heap-map" && info.kind == diag::Kind::kMeasure && info.lines == 64,
         "(c) heap-map: Measure, 64 lines a window");
}

void CheckTree() {
  const std::string m = ReadText("src/canary_game_main.cpp");
  const std::string gate = "if (xbox360ps5::diag::Enabled(xbox360ps5::diag::Id::kHeapMap))";
  Expect(InOrder(m, {"Stage(\"BOOT emulator setup\");", gate + " HeapMapStage(\"before setup\");",
                     "auto status = emulator.Setup(", "[](xe::cpu::Processor* cpu) -> std::unique_ptr<xe::apu::AudioSystem> {",
                     gate, "HeapMapStage(\"audio factory (memory and processor made)\");",
                     "[&started]() -> std::unique_ptr<xe::gpu::GraphicsSystem> {", gate,
                     "HeapMapStage(\"graphics factory (audio system made)\");",
                     "[&input, &player_inputs, &pad](xe::ui::Window*) {", gate,
                     "HeapMapStage(\"input factory (graphics system made, not set up)\");",
                     "Stage(\"BOOT emulator setup returned\");", gate + " HeapMapStage(\"after setup\");"}),
         "(d) the five setup points, each only while heap-map is on");
  Expect(Count(m, "HeapMapStage(\"") == 6 && Has(m, "HeapMapStage(\"snap \" + std::to_string(snap));"),
         "(d) no other point than the five and the snap");
  Expect(InOrder(m, {"xbox360ps5::diag::SetSnapper(xbox360ps5::diag::Id::kHeapMap, &HeapMapSnap);",
                     "xbox360ps5::diag::Load(XBOX360PS5_DATA_ROOT, settings_title);"}),
         "(d) the snapper is set before Load (a snap left in the file is the baseline)");
  Expect(!Has(m, "void* operator new(") && !Has(m, "operator delete("), "(d) no operator new in main");
  const std::string header = ReadText("include/xbox360ps5/heap_map.hpp");
  const size_t marker = header.find("\"xbox360ps5-diag-test-only\"");
  const size_t guard = header.find("#if defined(XBOX360PS5_DIAG_HEAP_NEW)");
  const size_t guard_end = guard == std::string::npos ? std::string::npos : header.find("#endif", guard);
  Expect(marker != std::string::npos && guard < marker && marker < guard_end,
         "(d) the test-only marker exists only under XBOX360PS5_DIAG_HEAP_NEW");
  const std::string cr = ReadText("platform/ps5/crash_report.cpp");
  Expect(InOrder(cr, {"size_t MemoryRegions(MapRegion* out, size_t cap) {", "sceKernelVirtualQuery(", "long long DirectMemoryFree() {",
                      "sceKernelAvailableDirectMemorySize("}),
         "(d) the walk uses the crash report's imports");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX273C
  root = std::filesystem::temp_directory_path() / ("check-diag-heap-map-" + std::to_string(::time(nullptr)));
  CheckDifference();
  CheckStages();
  CheckSnapper();
  std::error_code e;
  std::filesystem::remove_all(root, e);
  if (!ReadText("src/canary_game_main.cpp").empty()) CheckTree();
#else
  if (ReadText("SOURCES.json").find("273c-diag-thread-cpu-heap-map") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273c, but its headers are missing\n");
    return 1;
  }
  std::printf("check-diag-heap-map: skipped (fix 273c left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-heap-map: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-heap-map: all checks passed\n");
  return 0;
}
