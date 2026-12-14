// SPDX-License-Identifier: MIT
// Fix 246: Halo: Reach (4D53085B) gets the console-tested F1 by default: fix 235's memexport
// batching on with fix 243's kick gate (memexport_batch.hpp PresetFor/Choose) and fix 134's
// submit worker (async_submit.h PresetMode, mode 1). Every other title keeps today's defaults.
//  (a) memexport batching: Halo without a file is on with kick-idle, from "the preset for Halo:
//      Reach (4D53085B)"; Grand Theft Auto IV, Battlefield 3, The Sims 3, Red Dead Redemption and
//      no title (0) are off "from the default (no file)"; a file decides alone for every title
//      (Halo with "off" or an empty file: off; another game with "on": on, no kick gate);
//  (b) the switch line names the preset, and a latched run says "latched off" whatever the source;
//  (c) fix 134: Halo's preset is mode 1 (the worker) and ModeFor says it is the preset's; GTA IV,
//      RDR and The Sims 3 keep theirs; Battlefield 3 and others stay at 0; a cvar or the file's
//      "mode" wins;
//  (d) the assembled tree: MemexportBatchRefresh chooses with the running title's id, the file
//      first; every batched decision still checks fix 235's latch; fix 134's refresh still takes
//      ModeFor with the title and lets the file win.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 246, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_batch.hpp")
#include "xbox360ps5/memexport_batch.hpp"
#endif
#if defined(XBOX360PS5_FIX246_HALO_PRESET) && __has_include("xenia/gpu/vulkan/async_submit.h")
#include "xenia/gpu/vulkan/async_submit.h"
#define HAVE_FIX246 1
#else
#define HAVE_FIX246 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string ReadText(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

#if HAVE_FIX246
namespace mb = xbox360ps5::memexport_batch;
namespace as = xe::gpu::async_submit;

constexpr uint32_t kHalo = 0x4D53085B, kGta4 = 0x545407F2, kBf3 = 0x45410950, kSims3 = 0x454108E2,
                   kRdr = 0x5454082B;
const char* const kPath = "/data/homebrew/PPSA83600/memexport-batch.txt";

mb::Settings ChooseFile(const char* text, uint32_t title, std::string& from) {
  return mb::Choose(text, std::string(text).size(), kPath, title, from);
}
mb::Settings ChooseNoFile(uint32_t title, std::string& from) {
  return mb::Choose(nullptr, 0, kPath, title, from);
}

void CheckMemexport() {
  std::string from;
  const mb::Settings halo = ChooseNoFile(kHalo, from);
  Expect(halo.on && halo.kick_idle && halo.verify == 0 && halo.zpd == false && halo.kick == 16 &&
             halo.kick_us == 500 && halo.ring_part,
         "(a) Halo without a file: 235 on, 243 kick-idle on, the rest fix 235's defaults");
  Expect(from == "the preset for Halo: Reach (4D53085B)", "(a) Halo's source: " + from);
  for (const uint32_t title : {kGta4, kBf3, kSims3, kRdr, 0u, 0x4D5308C9u}) {
    const mb::Settings other = ChooseNoFile(title, from);
    char what[96];
    std::snprintf(what, sizeof(what), "(a) title %08X without a file: off, from the default", title);
    Expect(!other.on && !other.kick_idle && from == "the default (no file)" &&
               other == mb::Settings(),
           what);
  }
  const mb::Settings halo_off = ChooseFile("off\n", kHalo, from);
  Expect(!halo_off.on && from == kPath, "(a) Halo with the file \"off\": off, from the file");
  const mb::Settings halo_empty = ChooseFile("", kHalo, from);
  Expect(!halo_empty.on && !halo_empty.kick_idle && from == kPath,
         "(a) Halo with an empty file: the file decides (off)");
  const mb::Settings halo_plain = ChooseFile("on\n", kHalo, from);
  Expect(halo_plain.on && !halo_plain.kick_idle, "(a) Halo with \"on\": the file's words only (no kick gate)");
  const mb::Settings bf3_on = ChooseFile("on kick-idle on\n", kBf3, from);
  Expect(bf3_on.on && bf3_on.kick_idle && from == kPath, "(a) another game with the file: the file's words");
  Expect(mb::PresetFor(kHalo) == halo && mb::PresetFor(kBf3) == mb::Settings(),
         "(a) PresetFor matches Choose");
  Expect(mb::PresetName(kHalo) && !mb::PresetName(kGta4) && !mb::PresetName(0), "(a) PresetName");

  const std::string line = mb::Describe(halo, "the preset for Halo: Reach (4D53085B)", 3.0, false);
  Expect(line.find("Memexport batching (fix 235): on; ") == 0 &&
             line.find("only once the GPU ran the earlier submissions (fix 243)") != std::string::npos &&
             line.find("from the preset for Halo: Reach (4D53085B) at +3.0 s") != std::string::npos,
         "(b) the switch line names the preset: " + line);
  const std::string latched = mb::Describe(halo, "the preset for Halo: Reach (4D53085B)", 9.0, true);
  Expect(latched.find("on but latched off for this run") != std::string::npos,
         "(b) a latched run says so, preset or not: " + latched);
}

void CheckAsyncSubmit() {
  Expect(as::PresetMode(kHalo) == as::kWorker, "(c) Halo: mode 1 (the submit worker)");
  Expect(as::PresetMode(kGta4) == as::kWorker && as::PresetMode(kRdr) == as::kWorker &&
             as::PresetMode(kSims3) == as::kWorker,
         "(c) GTA IV, RDR and The Sims 3 keep their presets");
  Expect(as::PresetMode(kBf3) == as::kOff && as::PresetMode(0) == as::kOff &&
             as::PresetMode(0x4D5308C9) == as::kOff,
         "(c) Battlefield 3, no title and other titles: 0");
  bool from_preset = false;
  Expect(as::ModeFor(0, kHalo, &from_preset) == as::kWorker && from_preset,
         "(c) ModeFor: Halo's mode 1 from the preset");
  Expect(as::ModeFor(2, kHalo, &from_preset) == as::kChunkOnly && !from_preset,
         "(c) a cvar wins over the preset");
  as::Settings s;
  s.mode = as::ModeFor(0, kHalo, &from_preset);
  Expect(as::Parse("mode 0\n", s) == 0 && s.mode == as::kOff, "(c) the file's mode line wins");
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts, const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(d) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!vk.empty(), "(d) the assembled tree's vulkan_command_processor.cc");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::MemexportBatchRefresh() {");
  InOrder(refresh,
          {"const uint32_t mb_title = kernel_state_ ? kernel_state_->title_id() : 0;",
           "if (FILE* file = std::fopen(path, \"rb\")) {", "next = mb::Choose(text, got, path, mb_title, from",  // fix 297 may add its verdict
           "} else {", "next = mb::Choose(nullptr, 0, path, mb_title, from", "mb::Describe(mb_settings_",
           "mb_latch_.set.load"},
          "the switch file first, else the running title's preset, logged with the latch");
  Expect(refresh.find("mb::Parse(") == std::string::npos, "(d) no second way to the settings");
  size_t latch_checks = 0;
  for (size_t at = vk.find("mb_settings_.on"); at != std::string::npos;
       at = vk.find("mb_settings_.on", at + 1)) {
    const std::string near = vk.substr(at, 200);
    if (near.find("mb_latch_.set.load") != std::string::npos) ++latch_checks;
  }
  Expect(latch_checks >= 2, "(d) the batched decisions still check fix 235's latch (" +
                                std::to_string(latch_checks) + ")");
  const std::string async = Body(vk, "void VulkanCommandProcessor::RefreshAsyncSubmitSettings() {");
  InOrder(async, {"ModeFor(", "async-submit.txt", "async_submit::Parse(text, next)"},
          "fix 134: the preset through ModeFor, then the file's lines");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX246
  CheckMemexport();
  CheckAsyncSubmit();
  CheckTree();
  if (failures) {
    std::printf("check-halo-preset: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: Halo: Reach preset (fix 246)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("246-halo-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 246 but memexport_batch.hpp has no Halo preset\n");
    return 1;
  }
  std::printf("check-halo-preset: fix 246 left out, nothing to check\n");
  return 0;
#endif
}
