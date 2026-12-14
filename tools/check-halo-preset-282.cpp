// SPDX-License-Identifier: MIT
// Fix 282: Halo: Reach's preset (xbox360ps5/memexport_wait_touch.hpp and
// xenia/gpu/vulkan/async_submit.h). Without memexport-wait-touch.txt, Halo: Reach (4D53085B) gets
// fix 278's words `on write-pass all hot pass pass-limit 100000 page-limit 100000 hazard upload`
// (fix 281's upload included); without a "chunk" line in async-submit.txt, fix 134's chunk is
// 64 KiB while fix 278 defers. Every other title, and no title yet (0), stays as before: 278 off,
// 256 KiB. A file, when present, decides alone. Checked here:
//  (a) the 278 preset: Halo's settings word for word (the console-tested line) and nothing else
//      changed; every other title and 0 get the defaults (off); 278's own defaults for a file
//      that says only `on` unchanged (pass-limit 64, page-limit 32, hot wait, write-pass off,
//      hazard close);
//  (b) Choose and LoadSwitchFor: a file wins (an empty file and `off` switch off, other words
//      as written), no file gives the preset, else the defaults; the source named in the line;
//  (c) the chunk: 64 KiB for Halo only while 278 defers, 256 otherwise, a cvar away from its
//      default wins, the file's "chunk" line wins over both; a 64 KiB chunk ends at 64 KiB;
//  (d) the whole Halo preset is present together: fix 235's (fix 246, kick-idle on) and fix
//      134e's (mode 1) for the same title;
//  (e) the tree: the refresh reads the switch with the running title, the chunk follows
//      wt_on_ (278 on and not switched off for the run) and the line names the preset.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 282, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/memexport_batch.hpp"
#if __has_include("xbox360ps5/memexport_wait_touch.hpp")
#include "xbox360ps5/memexport_wait_touch.hpp"
#endif
#include "xenia/gpu/vulkan/async_submit.h"

#if defined(XBOX360PS5_FIX282_HALO_PRESET)
#define HAVE_FIX282 1
#else
#define HAVE_FIX282 0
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
  std::string out;
  for (char c : s.str())
    if (c != '\r') out += c;
  return out;
}

#if HAVE_FIX282
namespace wt = xbox360ps5::wait_on_touch;
namespace mb = xbox360ps5::memexport_batch;
namespace as = xe::gpu::async_submit;

constexpr uint32_t kHalo = 0x4D53085B;
// The line on the console (1.0.10-work-fix281, async-chunk-2: 22 -> 30 fps with 64 KiB chunks).
constexpr const char kTested[] =
    "on write-pass all hot pass pass-limit 100000 page-limit 100000 hazard upload";
const uint32_t kOthers[] = {0, kHalo + 1, kHalo - 1, kHalo ^ 0x00010000, 0x545407F2, 0x5454082B,
                            0x454108E2, 0x4D5307E6, 0xFFFFFFFF};

wt::Settings P(const char* t) { return wt::Parse(t, std::strlen(t)); }

void CheckPreset() {
  const wt::Settings h = wt::PresetFor(kHalo);
  Expect(h == P(kTested) && std::strcmp(wt::kHaloReachWords, kTested) == 0,
         "(a) Halo's preset is the console-tested line, word for word");
  Expect(h.on && h.write_pass && h.write_all && !h.hot_wait && h.pass && h.pass_limit == 100000 &&
             h.page_limit == 100000 && h.hazard_upload && h.not_understood == 0,
         "(a) on, write-pass all, hot pass, both limits 100000, hazard upload, all understood");
  const wt::Settings d;
  Expect(h.exports == d.exports && h.lazy == d.lazy && h.timeout_ms == d.timeout_ms &&
             h.places == d.places,
         "(a) the export cap, lazy close, timeout and places stay at 278's defaults");
  for (uint32_t t : kOthers) {
    Expect(wt::PresetFor(t) == wt::Settings() && !wt::PresetFor(t).on &&
               wt::PresetWords(t) == nullptr && wt::PresetName(t) == nullptr,
           "(a) no preset for title " + std::to_string(t));
  }
  const wt::Settings on = P("on");
  Expect(on.on && on.pass && on.pass_limit == 64 && on.page_limit == 32 && on.hot_wait &&
             !on.write_pass && !on.write_all && !on.hazard_upload && on.exports == 4096 &&
             on.lazy && on.timeout_ms == 1000,
         "(a) 278's own defaults for a file that says only `on` are unchanged");
  Expect(!d.on, "(a) no file, no preset: off");
}

void CheckChoose() {
  std::string from;
  wt::Settings s = wt::Choose(false, nullptr, 0, "/x/memexport-wait-touch.txt", kHalo, &from);
  Expect(s == wt::PresetFor(kHalo) &&
             from == "the preset for Halo: Reach (4D53085B, fix 282)",
         "(b) no file: Halo's preset, named in the line: " + from);
  s = wt::Choose(false, nullptr, 0, "/x/memexport-wait-touch.txt", 0x545407F2, &from);
  Expect(s == wt::Settings() && from == "the default (no file)",
         "(b) no file, another title: off, the default");
  s = wt::Choose(false, nullptr, 0, "/x/memexport-wait-touch.txt", 0, &from);
  Expect(!s.on && from == "the default (no file)", "(b) no title yet: off");
  s = wt::Choose(true, "", 0, "/x/memexport-wait-touch.txt", kHalo, &from);
  Expect(!s.on && s == wt::Settings() && from == "/x/memexport-wait-touch.txt",
         "(b) an empty file switches Halo's preset off");
  s = wt::Choose(true, "off\r\n", 5, "/x/f", kHalo, &from);
  Expect(!s.on && from == "/x/f", "(b) `off` switches it off");
  s = wt::Choose(true, "on", 2, "/x/f", kHalo, &from);
  Expect(s == P("on") && s != wt::PresetFor(kHalo),
         "(b) a file decides alone: `on` gets 278's defaults, not the preset's words");
  s = wt::Choose(true, kTested, std::strlen(kTested), "/x/f", 0x545407F2, &from);
  Expect(s == wt::PresetFor(kHalo), "(b) the same words in a file work for any title");

  // LoadSwitchFor with a real file and a missing one.
  const char* const path = "check-halo-preset-282-switch.txt";
  std::remove(path);
  s = wt::LoadSwitchFor(path, kHalo, &from);
  Expect(s == wt::PresetFor(kHalo) && from.find("fix 282") != std::string::npos,
         "(b) LoadSwitchFor without the file: the preset");
  if (FILE* f = std::fopen(path, "wb")) {
    std::fputs("# switched off by the player\noff\n", f);
    std::fclose(f);
  }
  s = wt::LoadSwitchFor(path, kHalo, &from);
  Expect(!s.on && from == path && s.not_understood == 0,
         "(b) LoadSwitchFor with `off` in the file: off, from the file");
  std::remove(path);
  s = wt::LoadSwitchFor(path, 0x454108E2, &from);
  Expect(!s.on && from == "the default (no file)", "(b) LoadSwitchFor, another title: off");
}

void CheckChunk() {
  bool preset = false;
  Expect(as::ChunkFor(256, kHalo, true, &preset) == 64 && preset,
         "(c) Halo while 278 defers: 64 KiB from the preset");
  Expect(as::ChunkFor(256, kHalo, false, &preset) == 256 && !preset,
         "(c) Halo with 278 off (or switched off for the run): 256 KiB");
  for (uint32_t t : kOthers) {
    Expect(as::ChunkFor(256, t, true, &preset) == 256 && !preset && as::PresetChunk(t, true) == 0,
           "(c) no chunk preset for title " + std::to_string(t));
  }
  Expect(as::ChunkFor(128, kHalo, true, &preset) == 128 && !preset,
         "(c) a cvar away from its default wins over the preset");
  Expect(as::ChunkFor(8, 0, false, &preset) == 16 && as::ChunkFor(0, kHalo, true, &preset) == 16,
         "(c) the cvar's floor stays 16 KiB");
  as::Settings s;
  s.mode = as::kWorker;
  s.chunk_kib = as::ChunkFor(256, kHalo, true, &preset);
  Expect(as::Parse("chunk 256\n", s) == 0 && s.chunk_kib == 256,
         "(c) the file's \"chunk 256\" wins over the preset (the control step)");
  s.chunk_kib = as::ChunkFor(256, kHalo, true, &preset);
  Expect(as::Parse("mode 1\n", s) == 0 && s.chunk_kib == 64,
         "(c) a file without a chunk line keeps the preset's chunk (as 134e's mode)");
  Expect(!as::ChunkDue(as::kWorker, 64 * 1024 - 1, 64) && as::ChunkDue(as::kWorker, 64 * 1024, 64),
         "(c) a 64 KiB chunk ends from 64 KiB on");
  Expect(as::kDefaultChunkKib == 256 && as::Settings().chunk_kib == as::kDefaultChunkKib,
         "(c) the default chunk is 256 KiB");
}

void CheckWhole() {
  const mb::Settings b = mb::PresetFor(kHalo);
  Expect(b.on && b.kick_idle, "(d) fix 235's preset for Halo (fix 246): on, kick-idle on");
  Expect(as::PresetMode(kHalo) == as::kWorker, "(d) fix 134e's preset for Halo: mode 1");
  bool from_preset = false;
  Expect(as::ModeFor(0, kHalo, &from_preset) == as::kWorker && from_preset,
         "(d) mode 1 from the preset at the cvar's 0");
}

size_t Find(const std::string& text, const std::string& what, size_t from = 0) {
  return text.find(what, from);
}
std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(e) " + what + ": missing or out of order: " + p);
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!vk.empty(), "(e) the tree's vulkan_command_processor.cc");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchRefresh() {"),
          {"wt::LoadSwitchFor(XBOX360PS5_DATA_ROOT \"/memexport-wait-touch.txt\",",
           "kernel_state_ ? kernel_state_->title_id() : 0,", "&from);",
           "if (!wt_logged_ || next != wt_file_settings_) {", "words not understood; from {}",
           "wt_settings_.not_understood, from);"},
          "278's refresh: the switch with the running title, the source in the line");
  Expect(vk.find("wt::LoadSwitch(XBOX360PS5_DATA_ROOT") == std::string::npos,
         "(e) no refresh reads the switch without the title any more");
  InOrder(Body(vk, "void VulkanCommandProcessor::RefreshAsyncSubmitSettings() {"),
          {"next.mode = async_submit::ModeFor(cvars::gpu_async_submit, title_id, &from_preset);",
           "next.chunk_kib = async_submit::ChunkFor(cvars::gpu_async_submit_chunk_kib, title_id, wt_on_,",
           "const uint32_t chunk_before_file = next.chunk_kib;",
           "not_understood = async_submit::Parse(text, next);",
           "chunk_from_preset = chunk_from_preset && next.chunk_kib == chunk_before_file;",
           "if (async_settings_logged_ && next == async_settings_) {",
#ifdef XBOX360PS5_FIX300_MW3_ASYNC_PRESET  // fix 300: the reason comes from PresetChunkWhy
           "chunk from the preset for title {:08X} {}"},
#else
           "chunk from the preset for title {:08X} while fix 278 defers"},
#endif
          "the chunk: preset while 278 defers, before the file; the line names it");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchRefresh() {"),
          {"bool on = wt_settings_.on;", "gate.latch.load(", "on = false;", "wt_on_ = on;"},
          "wt_on_ is 278 on and not switched off for the run");
  Expect(vk.find("RefreshAsyncSubmitSettings();  // fix 134") != std::string::npos,
         "(e) the async settings are still refreshed at every submission's end");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX282
  CheckPreset();
  CheckChoose();
  CheckChunk();
  CheckWhole();
  CheckTree();
  if (failures) {
    std::printf("check-halo-preset-282: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: Halo: Reach preset (fix 282)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("282-halo-reach-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 282 but its preset is missing\n");
    return 1;
  }
  std::printf("check-halo-preset-282: fix 282 left out, nothing to check\n");
  return 0;
#endif
}
