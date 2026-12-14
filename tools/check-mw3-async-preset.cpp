// SPDX-License-Identifier: MIT
// Fix 300: Call of Duty: Modern Warfare 3 (415608CB) gets fix 134's mode 1 (chunks handed to the
// submit worker) with 64 KiB chunks by fix 134e's preset (xenia/gpu/vulkan/async_submit.h,
// PresetMode and PresetChunk). Its readbacks are presets.txt's memexport ones, which fix 297's
// measured profile never counts, so lowering that profile's thresholds could not reach it. On the
// console (2026-12-07, at 2x, one mission at 24-58 readbacks a second) mode 1 with 64 KiB chunks
// gave 29.2-29.7 frames a second against 26.9-27.6 without it at a like load, memexport waits
// 19-41 ms/s against 48-84.
//  (a) PresetMode: Modern Warfare 3 mode 1; Modern Warfare 2 (41560817), MW3's neighbouring ids
//      and a title without a preset 0; GTA IV, Red Dead, The Sims 3 and the Halo preset unchanged;
//  (b) PresetChunk and ChunkFor: MW3 64 KiB whether fix 278 defers or not, from the preset at the
//      cvar's default (256), the cvar away from it wins; Halo's 64 KiB still only while 278
//      defers; The Sims 3, GTA IV and a title without a preset no preset chunk; PresetChunkWhy;
//  (c) the order RefreshAsyncSubmitSettings applies: ModeFor, MeasuredMode (the preset wins over
//      fix 297's measured profile, which stays the same for other titles), ChunkFor, then
//      async-submit.txt ("mode 0" turns the preset off, "chunk 256" sets the chunk and the log
//      no longer names the preset's chunk); in MW3's mode 1 a chunk ends from 64 KiB on and is
//      handed off, never the swap's;
//  (d) the tree: MW3's case in PresetMode, PresetChunk's line, the refresh using ChunkFor before
//      the file and naming PresetChunkWhy in its line.
// run-fix-checks.sh runs it only when fix 300 is in the build (--skip-fix 300 leaves it out); a
// tree without the fix's macro says so and passes. The tree part runs from the assembled 1.0.2
// tree's root.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "xenia/gpu/vulkan/async_submit.h"

#ifndef XBOX360PS5_FIX300_MW3_ASYNC_PRESET
int main() {
  std::printf("check-mw3-async-preset: fix 300 left out, nothing to check\n");
  return 0;
}
#else

namespace {

namespace as = xe::gpu::async_submit;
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
std::string Hex(uint32_t t) {
  char text[16];
  std::snprintf(text, sizeof(text), "%08X", t);
  return text;
}

constexpr uint32_t kMw3 = 0x415608CB;
constexpr uint32_t kMw2 = 0x41560817;
constexpr uint32_t kGtaIv = 0x545407F2;
constexpr uint32_t kRdr = 0x5454082B;
constexpr uint32_t kSims3 = 0x454108E2;
constexpr uint32_t kReach = 0x4D53085B;
constexpr uint32_t kHalo4 = 0x4D530919;
const uint32_t kNoPreset[] = {0,        kMw2,       kMw3 - 1,  kMw3 + 1, kMw3 ^ 0x00010000,
                              0x4D5307E6, 0x545408A7, 0xFFFFFFFF};

// (a)
void CheckMode() {
  Expect(as::kModernWarfare3 == kMw3, "(a) the preset's title is Modern Warfare 3, 415608CB");
  Expect(as::PresetMode(kMw3) == as::kWorker, "(a) Modern Warfare 3 gets mode 1");
  for (uint32_t t : kNoPreset)
    Expect(as::PresetMode(t) == as::kOff, "(a) no preset mode for " + Hex(t));
  Expect(as::PresetMode(kGtaIv) == as::kWorker && as::PresetMode(kRdr) == as::kWorker &&
             as::PresetMode(kSims3) == as::kWorker && as::PresetMode(kReach) == as::kWorker &&
             as::PresetMode(kHalo4) == as::kWorker,
         "(a) GTA IV, Red Dead, The Sims 3, Halo: Reach and Halo 4 keep mode 1");
  bool from_preset = false;
  Expect(as::ModeFor(0, kMw3, &from_preset) == as::kWorker && from_preset,
         "(a) the cvar at 0: mode 1 from the preset");
  Expect(as::ModeFor(2, kMw3, &from_preset) == as::kChunkOnly && !from_preset,
         "(a) the cvar's 2 wins over the preset");
  Expect(as::ModeFor(0, kMw2, &from_preset) == as::kOff && !from_preset,
         "(a) Modern Warfare 2 stays off");
}

// (b)
void CheckChunk() {
  Expect(as::PresetChunk(kMw3, false) == 64 && as::PresetChunk(kMw3, true) == 64,
         "(b) MW3's chunk 64 KiB whether fix 278 defers or not");
  Expect(as::PresetChunk(kReach, true) == 64 && as::PresetChunk(kReach, false) == 0 &&
             as::PresetChunk(kHalo4, true) == 64 && as::PresetChunk(kHalo4, false) == 0,
         "(b) the Halo chunk still only while fix 278 defers");
  for (uint32_t t : kNoPreset) {
    Expect(as::PresetChunk(t, true) == 0 && as::PresetChunk(t, false) == 0,
           "(b) no preset chunk for " + Hex(t));
  }
  Expect(as::PresetChunk(kSims3, true) == 0 && as::PresetChunk(kGtaIv, true) == 0 &&
             as::PresetChunk(kRdr, false) == 0,
         "(b) The Sims 3, GTA IV and Red Dead keep the cvar's chunk");
  bool from_preset = false;
  Expect(as::ChunkFor(as::kDefaultChunkKib, kMw3, false, &from_preset) == 64 && from_preset,
         "(b) the default cvar gives MW3 64 KiB from the preset");
  Expect(as::ChunkFor(128, kMw3, false, &from_preset) == 128 && !from_preset,
         "(b) a cvar away from its default wins over MW3's preset");
  Expect(as::ChunkFor(8, kMw3, false, &from_preset) == 16 && !from_preset,
         "(b) the cvar's floor of 16 KiB as before");
  Expect(as::ChunkFor(as::kDefaultChunkKib, kMw2, true, &from_preset) == as::kDefaultChunkKib &&
             !from_preset,
         "(b) MW2: the default chunk, not from a preset");
  Expect(std::strcmp(as::PresetChunkWhy(kMw3), "(fix 300)") == 0 &&
             std::strcmp(as::PresetChunkWhy(kReach), "while fix 278 defers (fix 282)") == 0 &&
             std::strcmp(as::PresetChunkWhy(kHalo4), "while fix 278 defers (fix 282)") == 0,
         "(b) the log names why the preset's chunk applies");
}

// (c) RefreshAsyncSubmitSettings' order on its own: the mode, the measured mode, the chunk, then
// the file. `measured` is fix 297's verdict for the title.
struct Refresh {
  as::Settings settings;
  bool from_preset = false, from_measured = false, chunk_from_preset = false;
};
Refresh Run(uint32_t title, bool measured, const char* file, bool deferring = false) {
  Refresh r;
  r.settings.mode = as::ModeFor(0, title, &r.from_preset);
  r.settings.mode = as::MeasuredMode(r.settings.mode, measured, &r.from_measured);
  r.settings.chunk_kib = as::ChunkFor(as::kDefaultChunkKib, title, deferring, &r.chunk_from_preset);
  const uint32_t before = r.settings.chunk_kib;
  if (file) {
    Expect(as::Parse(file, r.settings) == 0, std::string("(c) the file is understood: ") + file);
    r.from_preset = false;
    r.from_measured = false;
  }
  r.chunk_from_preset = r.chunk_from_preset && r.settings.chunk_kib == before;
  return r;
}

void CheckRefresh() {
  Refresh r = Run(kMw3, false, nullptr);
  Expect(r.settings.mode == as::kWorker && r.settings.chunk_kib == 64 && r.from_preset &&
             !r.from_measured && r.chunk_from_preset,
         "(c) MW3 without a file: mode 1, 64 KiB, both from the preset");
  r = Run(kMw3, true, nullptr);
  Expect(r.settings.mode == as::kWorker && r.from_preset && !r.from_measured,
         "(c) MW3 with fix 297's verdict: the preset decides, not the measured profile");
  r = Run(kMw3, false, "mode 0\n");
  Expect(r.settings.mode == as::kOff && !r.from_preset, "(c) the file's mode 0 turns MW3's preset off");
  r = Run(kMw3, false, "chunk 256\n");
  Expect(r.settings.mode == as::kWorker && r.settings.chunk_kib == 256 && !r.chunk_from_preset,
         "(c) the file's chunk line sets the chunk; the log no longer names the preset's");
  r = Run(kMw3, false, "# nothing\n");
  Expect(r.settings.mode == as::kWorker && r.settings.chunk_kib == 64 && r.chunk_from_preset,
         "(c) a file that sets nothing keeps the preset's mode and chunk");
  r = Run(kMw2, false, nullptr);
  Expect(r.settings.mode == as::kOff && r.settings.chunk_kib == as::kDefaultChunkKib &&
             !r.from_preset && !r.chunk_from_preset,
         "(c) MW2: off and 256 KiB, as before");
  r = Run(0x4D5307E6, true, nullptr);
  Expect(r.settings.mode == as::kWorker && r.from_measured && !r.from_preset &&
             r.settings.chunk_kib == as::kDefaultChunkKib,
         "(c) a title without a preset: fix 297's measured mode 1 at 256 KiB, as before");
  r = Run(kMw3, false, nullptr);
  Expect(as::ChunkDue(r.settings.mode, 64 * 1024, r.settings.chunk_kib) &&
             !as::ChunkDue(r.settings.mode, 64 * 1024 - 1, r.settings.chunk_kib) &&
             as::HandOff(r.settings.mode, false, false, false) &&
             !as::HandOff(r.settings.mode, true, false, false),
         "(c) in MW3's mode 1 a chunk ends from 64 KiB on and is handed off, never the swap's");
}

// (d)
std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
void CheckTree() {
  const std::string ash = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/async_submit.h");
  Expect(ash.find("    case kModernWarfare3:  // Call of Duty: Modern Warfare 3 (fix 300)\n"
                  "    case 0x454108E2:  // The Sims 3 (fix 215)\n"
                  "      return kWorker;") != std::string::npos,
         "(d) MW3 in PresetMode");
  Expect(ash.find("  return title_id == kModernWarfare3 ? 64 : 0;  // fix 300\n") != std::string::npos,
         "(d) MW3's chunk in PresetChunk");
  const std::string vk = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::RefreshAsyncSubmitSettings() {");
  const char* order[] = {
      "next.mode = async_submit::ModeFor(cvars::gpu_async_submit, title_id, &from_preset);",
      "async_submit::MeasuredMode(next.mode, MemexportAutoApplies(title_id), &from_measured);",
      "next.chunk_kib = async_submit::ChunkFor(cvars::gpu_async_submit_chunk_kib, title_id, wt_on_,",
      "not_understood = async_submit::Parse(text, next);",
      "  if (from_file) {\n    from_preset = false;  // fix 134e: the file's lines, if any, decide",
      "chunk_from_preset = chunk_from_preset && next.chunk_kib == chunk_before_file;",
      "? fmt::format(\"; chunk from the preset for title {:08X} {}\", title_id,\n"
      "                                async_submit::PresetChunkWhy(title_id))  // fix 300"};
  size_t at = 0;
  for (const char* step : order) {
    const size_t found = refresh.find(step, at);
    Expect(found != std::string::npos, std::string("(d) the refresh in order: ") + step);
    if (found != std::string::npos) at = found;
  }
  Expect(vk.find("DEFINE_uint32(gpu_async_submit_chunk_kib, 256,") != std::string::npos,
         "(d) the chunk cvar's default is still 256 KiB");
}

}  // namespace

int main(int argc, char** argv) {
  CheckMode();
  CheckChunk();
  CheckRefresh();
  if (!(argc > 1 && std::string(argv[1]) == "--model-only")) CheckTree();
  if (failures) {
    std::printf("check-mw3-async-preset: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-mw3-async-preset: ok\n");
  return 0;
}
#endif
