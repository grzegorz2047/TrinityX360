// SPDX-License-Identifier: MIT
// Fix 301: Call of Duty: Modern Warfare 3 (415608CB) gets "Optimized video memory" (memory_boost)
// by the launcher's built-in presets, as fix 95 gave it to Modern Warfare 2 (the same engine:
// 26.5 frames a second without it, 30.9 to 33.5 with it and fix 87). Without it MW3's GPU thread
// re-protects the vertex and index data the game rewrites every frame: with no switch files
// (2026-12-07, 2x, research/mw3/mw3.log) 210-260 ms/s marking valid, 5,400-6,700 protections a
// second, 111-127 ms/s waiting for the global lock. With it the
// existing memory paths apply: units rewritten every frame compared by content once per part of
// the ring (fixes 36, 87, 102, 111) and a write invalidating 16 KiB around it, not 256 KiB.
// The assembled tree (run from its root by run-fix-checks.sh):
//  (a) GamePreset's built-in table gives MW3 exactly memory_boost=1, and its presets.txt values
//      (memexport, readback, no promotion) are read after the table, so they still apply on top;
//      Modern Warfare 2's row is unchanged;
//  (b) the player's own choice for the game still wins (presets below own), memory_boost may be
//      set per game, and it is a start option, so a game launched from the launcher with the
//      general setting off starts again with it (StartOptionsDiffer, called by the game's start
//      after its own settings are worked out);
//  (c) memory_boost switches the memory paths (gpu_diag::enabled), and those paths are in the
//      tree: the window under gpu_diag::enabled, 16 KiB by default ("Memory update window"
//      defaults to its first choice), the unwatched units under it with "Optimize dynamic
//      buffers" on by default, and fix 87's once-per-part check.
#undef NDEBUG
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}
std::string Read(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  std::string out;
  for (char c : text.str())
    if (c != '\r') out += c;
  return out;
}
bool Has(const std::string& text, const std::string& what) {
  return text.find(what) != std::string::npos;
}

std::string GamePresetBody(const std::string& launcher) {
  const size_t fn = launcher.find("GameOverrides GamePreset(const std::string& title_id) {");
  if (fn == std::string::npos) return std::string();
  const size_t end = launcher.find("\n}\n", fn);
  return launcher.substr(fn, end == std::string::npos ? std::string::npos : end - fn);
}

// The built-in table's rows: title ID -> its values as written ("{"key", n}, ...").
std::map<std::string, std::string> PresetRows(const std::string& body) {
  std::map<std::string, std::string> rows;
  const size_t start = body.find("built_in[] = {");
  const size_t end = body.find("\n  };", start);
  if (start == std::string::npos || end == std::string::npos) return rows;
  const std::string table = body.substr(start, end - start);
  const std::regex row(R"re(\{"([0-9A-Fa-f]{8})", \{(\{[^}]*\}(?:, \{[^}]*\})*)\}\})re");
  for (std::sregex_iterator it(table.begin(), table.end(), row), done; it != done; ++it)
    rows[(*it)[1].str()] = (*it)[2].str();
  return rows;
}

// (a)
void CheckPreset(const std::string& launcher) {
  const std::string body = GamePresetBody(launcher);
  Expect(!body.empty(), "(a) GamePreset in the tree");
  const auto rows = PresetRows(body);
  const auto value = [&rows](const char* id) {
    const auto it = rows.find(id);
    return it == rows.end() ? std::string("(none)") : it->second;
  };
  Expect(value("415608CB") == R"({"memory_boost", 1})",
         "(a) Modern Warfare 3 is recommended Optimized video memory alone (" + value("415608CB") + ")");
  Expect(value("41560817") == R"({"memory_boost", 1})",
         "(a) Modern Warfare 2's row unchanged (" + value("41560817") + ")");
  size_t ids = 0;
  for (size_t at = body.find("\"415608CB\""); at != std::string::npos; at = body.find("\"415608CB\"", at + 1))
    ++ids;
  Expect(ids == 1, "(a) one row for Modern Warfare 3 (" + std::to_string(ids) + ")");
  const size_t table_loop =
      body.find("for (const auto& [id, values] : built_in) if (Lower(title_id) == Lower(id)) preset = values;");
  const size_t file_loop = body.find(
      "for (const auto& [key, value] : Checked(ReadValues(\"/app0/assets/presets.txt\", title_id))) "
      "preset[key] = value;");
  Expect(table_loop != std::string::npos && file_loop != std::string::npos && table_loop < file_loop,
         "(a) presets.txt's values are read after the table, key by key, so MW3's still apply");
}

// (b)
void CheckPlayer(const std::string& launcher) {
  Expect(Has(launcher, "WithOverrides(WithOverrides(general, GamePreset(title_id)), own)"),
         "(b) the preset sits below the player's own choices for the game");
  const std::regex option(R"re(\{"memory_boost", &S::memory_boost, (\d+), W::(\w+), (\d+), (true|false),)re");
  std::smatch m;
  const bool found = std::regex_search(launcher, m, option);
  Expect(found && m[2] == "start" && m[3] == "0" && m[4] == "true",
         "(b) memory_boost: a start option, off by default, may be set per game");
  Expect(Has(launcher, "if (option.when == OptionWhen::start && a.*option.field != b.*option.field) return true;"),
         "(b) a start option that differs for the game starts the emulator again");
  const std::string game_main = Read("src/canary_game_main.cpp");
  const size_t own = game_main.find(
      "        overrides = xbox360ps5::LoadGameOverrides(settings_title);\n"
      "        settings = xbox360ps5::ForGame(global, settings_title, overrides);");
  const size_t differ = game_main.find(
      "        if (may_restart && xbox360ps5::StartOptionsDiffer(settings, started)) {", own);
  const size_t restart = game_main.find("          restart_into_game();", differ);
  Expect(own != std::string::npos && differ != std::string::npos && restart != std::string::npos &&
             restart - differ < 300,
         "(b) the game's start works out its settings with the preset, then restarts into it when a "
         "start option differs");
}

// (c)
void CheckPaths() {
  const std::string game_main = Read("src/canary_game_main.cpp");
  Expect(Has(game_main, "xbox360ps5::gpu_diag::enabled = settings.memory_boost != 0;"),
         "(c) memory_boost switches the memory paths");
  const std::string launcher = Read("src/launcher.cpp");
  Expect(Has(launcher, "static constexpr uint32_t kWindows[] = {0x4000, 0x10000, 0};") &&
             Has(launcher, "gpu_diag::invalidation_window = kWindows[memory_window % 3];"),
         "(c) the memory update window: its first choice is 16 KiB");
  std::smatch m;
  const std::regex window(R"re(\{"memory_window", &S::memory_window, (\d+), W::(\w+), (\d+), (true|false),)re");
  Expect(std::regex_search(launcher, m, window) && m[3] == "0",
         "(c) the memory update window defaults to its first choice, 16 KiB");
  const std::regex dynamic(R"re(\{"dynamic_buffers", &S::dynamic_buffers, (\d+), W::(\w+), (\d+), (true|false),)re");
  Expect(std::regex_search(launcher, m, dynamic) && m[3] == "1" &&
             Has(launcher, "gpu_diag::unwatched_pages = dynamic_buffers != 0;"),
         "(c) Optimize dynamic buffers is on by default and switches the unwatched units");
  const std::string sm = Read(".deps/xenia-canary/src/xenia/gpu/shared_memory.cc");
  const size_t gate = sm.find("    if (xbox360ps5::gpu_diag::enabled.load(std::memory_order_relaxed)) {\n"
                              "      // Limit speculative invalidation to a window around the actual write");
  Expect(gate != std::string::npos, "(c) the window around a write applies with memory_boost");
  Expect(Has(sm, "bool SharedMemory::UnwatchedPagesEnabled() const {\n"
                 "  return xbox360ps5::gpu_diag::enabled.load(std::memory_order_relaxed) &&\n"
                 "         xbox360ps5::gpu_diag::unwatched_pages.load(std::memory_order_relaxed);"),
         "(c) the unwatched units apply with memory_boost and dynamic buffers");
  Expect(Has(sm, "unit_chunk_[unit] == chunk"), "(c) fix 87's once-per-part check is in the tree");
  const std::string frame_cost = Read("include/xbox360ps5/frame_cost.hpp");
  Expect(Has(frame_cost, "inline uint32_t command_chunk_epoch = 1;"), "(c) fix 87's part stamp is in the tree");
}

}  // namespace

int main() {
  const std::string launcher = Read("src/launcher.cpp");
  CheckPreset(launcher);
  CheckPlayer(launcher);
  CheckPaths();
  if (failures) {
    std::printf("check-mw3-memory-preset: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-mw3-memory-preset: ok\n");
  return 0;
}
