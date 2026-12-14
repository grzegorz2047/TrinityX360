// SPDX-License-Identifier: MIT
// Fix 215: The Sims 3 (454108E2) gets fix 134's mode 1 (chunks handed to the submit worker) by
// fix 134e's preset (xenia/gpu/vulkan/async_submit.h, PresetMode), with the default chunk
// (256 KiB): on the console about 3.0 ms a frame less GPU-thread work at 1x and 2.7 ms at 2x
// (2026-11-28). Its own check, so a build that leaves fix 215 out (--skip-fix 215) still runs
// check-async-submit.cpp for fixes 134 to 134e.
//  (a) PresetMode: The Sims 3 mode 1, Grand Theft Auto IV and Red Dead Redemption still mode 1,
//      a title without a preset and The Sims 3's neighbouring ids 0;
//  (b) ModeFor and Parse as RefreshAsyncSubmitSettings uses them: the preset at the cvar 0, the
//      cvar's 1 and 2 and the file's "mode 0" over it, the chunk 256 KiB unless the file's
//      "chunk" line sets another; in The Sims 3's mode 1 a chunk ends from 256 KiB on and is
//      handed off (never the swap's), a title without a preset neither;
//  (c) the tree: The Sims 3's case in PresetMode, the chunk cvar's default 256 KiB, and
//      RefreshAsyncSubmitSettings setting the chunk from the cvar before it reads the file.
// The tree part runs from the assembled 1.0.2 tree's root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "xenia/gpu/vulkan/async_submit.h"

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

constexpr uint32_t kSims3 = 0x454108E2;
constexpr uint32_t kNoPreset = 0x4D5307E6;  // a title without a preset

void CheckPresetMode() {
  Expect(as::PresetMode(kSims3) == as::kWorker, "fix 215: The Sims 3 gets mode 1");
  Expect(as::PresetMode(0x545407F2) == as::kWorker && as::PresetMode(0x5454082B) == as::kWorker,
         "fix 215: Grand Theft Auto IV and Red Dead Redemption keep mode 1");
  Expect(as::PresetMode(kNoPreset) == as::kOff && as::PresetMode(kSims3 + 1) == as::kOff &&
             as::PresetMode(kSims3 ^ 0x00010000) == as::kOff,
         "fix 215: a title without a preset (and the neighbours of The Sims 3's id): 0");
}

void CheckModeFor() {
  bool from_preset = false;
  Expect(as::ModeFor(0, kSims3, &from_preset) == as::kWorker && from_preset,
         "fix 215: The Sims 3 with the cvar at 0: mode 1 from the preset");
  from_preset = true;
  Expect(as::ModeFor(0, kNoPreset, &from_preset) == as::kOff && !from_preset,
         "fix 215: a title without a preset with the cvar at 0: off, not from a preset");
  Expect(as::ModeFor(2, kSims3, &from_preset) == as::kChunkOnly && !from_preset,
         "fix 215: the cvar's 2 wins over The Sims 3's preset");
  Expect(as::ModeFor(1, kNoPreset, &from_preset) == as::kWorker && !from_preset,
         "fix 215: the cvar's 1 still works for a title without a preset");
  // RefreshAsyncSubmitSettings: the mode from ModeFor, the chunk from its cvar (256 by default,
  // the Settings default too), then the file.
  as::Settings s;
  s.mode = as::ModeFor(0, kSims3, &from_preset);
  Expect(s.mode == as::kWorker && s.chunk_kib == 256, "fix 215: The Sims 3's preset with the 256 KiB chunk");
  Expect(as::Parse("mode 0\n", s) == 0 && s.mode == as::kOff && s.chunk_kib == 256,
         "fix 215: async-submit.txt's mode 0 turns The Sims 3's preset off");
  as::Settings t;
  t.mode = as::ModeFor(0, kSims3, &from_preset);
  Expect(as::Parse("chunk 512\n", t) == 0 && t.mode == as::kWorker && t.chunk_kib == 512,
         "fix 215: a file's chunk line changes the chunk and keeps the preset's mode");
  as::Settings u;
  u.mode = as::ModeFor(0, kNoPreset, &from_preset);
  Expect(as::Parse("# nothing\n", u) == 0 && u.mode == as::kOff && u.chunk_kib == 256,
         "fix 215: a title without a preset stays off with a file that sets nothing");
  const uint32_t sims_mode = as::ModeFor(0, kSims3, &from_preset);
  const uint32_t other_mode = as::ModeFor(0, kNoPreset, &from_preset);
  Expect(as::ChunkDue(sims_mode, 256 * 1024, 256) && !as::ChunkDue(sims_mode, 255 * 1024, 256) &&
             as::HandOff(sims_mode, false, false, false) && !as::HandOff(sims_mode, true, false, false),
         "fix 215: in The Sims 3's mode 1 a chunk ends from 256 KiB on and is handed off (never the swap's)");
  Expect(!as::ChunkDue(other_mode, 64 << 20, 256) && !as::HandOff(other_mode, false, false, false),
         "fix 215: a title without a preset: no chunks, no hand-offs, as before");
}

void CheckTree() {
  const std::string ash = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/async_submit.h");
  Expect(ash.find("    case 0x454108E2:  // The Sims 3 (fix 215)\n      return kWorker;") != std::string::npos,
         "fix 215: The Sims 3 in PresetMode");
  const std::string vk = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const size_t refresh = vk.find("void VulkanCommandProcessor::RefreshAsyncSubmitSettings() {");
  const size_t refresh_end =
      refresh == std::string::npos ? std::string::npos : vk.find("\nbool VulkanCommandProcessor::", refresh + 1);
  const std::string refresh_body = refresh == std::string::npos ? std::string() : vk.substr(refresh, refresh_end - refresh);
  // Fix 282: ChunkFor gives the cvar's chunk (floor 16) to every title but Halo: Reach.
  size_t chunk_pos =
      refresh_body.find("next.chunk_kib = std::max<uint32_t>(cvars::gpu_async_submit_chunk_kib, 16);");
  if (chunk_pos == std::string::npos) {
    chunk_pos = refresh_body.find(
        "next.chunk_kib = async_submit::ChunkFor(cvars::gpu_async_submit_chunk_kib, title_id, wt_on_,");
  }
  const size_t parse_pos = refresh_body.find("not_understood = async_submit::Parse(text, next);");
  Expect(refresh != std::string::npos, "fix 215: RefreshAsyncSubmitSettings in the tree");
  Expect(vk.find("DEFINE_uint32(gpu_async_submit_chunk_kib, 256,") != std::string::npos,
         "fix 215: the chunk cvar's default is 256 KiB");
  Expect(chunk_pos != std::string::npos && parse_pos != std::string::npos && chunk_pos < parse_pos,
         "fix 215: the preset's chunk is the cvar's (256 KiB), the file's chunk line over it");
}

}  // namespace

int main(int argc, char** argv) {
  CheckPresetMode();
  CheckModeFor();
  if (!(argc > 1 && std::string(argv[1]) == "--model-only")) CheckTree();
  if (failures) {
    std::printf("check-sims-async-preset: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-sims-async-preset: ok\n");
  return 0;
}
