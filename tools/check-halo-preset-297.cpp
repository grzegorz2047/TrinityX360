// SPDX-License-Identifier: MIT
// Fix 297: Halo 4 (4D530919) gets Halo: Reach's preset (xbox360ps5/halo_preset.hpp). Without
// switch files, Halo 4 now gets in each of the five switches what Halo: Reach gets from fixes 246,
// 282 and 284: async submission mode 1 with 64 KiB chunks (async_submit.h), the memexport batch
// on with the idle kick gate (memexport_batch.hpp), wait-on-touch with the tested words
// (memexport_wait_touch.hpp), readback "occasional off" (readback_keys.hpp) and the draw memo's
// state, targets and noop (draw_memo.hpp). Tested on the console with the five files: 2x 17-19 ->
// 26.9 fps, 1x 16.8 -> 26.4 fps, clean picture at 1x. Checked here:
//  (a) the shared test: Applies() holds for both Halo titles only (not 0, neighbours, Halo 3);
//  (b) in each switch, Halo 4's preset equals Halo: Reach's, and its name says "Halo 4" or
//      "4D530919" with "fix 297"; Reach's names are unchanged;
//  (c) a file still decides alone: with a file, each switch gives the file's settings for Halo 4
//      too (an empty file, "off", "0", "occasional own", "mode 0", "chunk 256");
//  (d) every other title keeps its old preset (GTA IV, Red Dead, Sims 3) or none;
//  (e) the tree: the title ID 0x4D530919 is written only in halo_preset.hpp; each switch header
//      includes it and tests Applies(); the resolution scale has no Halo 4 entry (unchanged; with
//      fix 302 only its 1280x1 frame class); the
//      command processor still reaches every switch through the preset paths.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 297, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/halo_preset.hpp")
#include "xbox360ps5/halo_preset.hpp"
#endif
#if defined(XBOX360PS5_FIX297_HALO4_PRESET)
#include "xbox360ps5/draw_memo.hpp"
#include "xbox360ps5/memexport_batch.hpp"
#include "xbox360ps5/memexport_wait_touch.hpp"
#include "xbox360ps5/readback_keys.hpp"
#include "xenia/gpu/vulkan/async_submit.h"
#define HAVE_FIX297 1
#else
#define HAVE_FIX297 0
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
bool Has(const std::string& text, const char* what) {
  return text.find(what) != std::string::npos;
}
std::string Hex(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof(b), "%08X", v);
  return b;
}

#if HAVE_FIX297
namespace hp = xbox360ps5::halo_preset;
namespace mb = xbox360ps5::memexport_batch;
namespace wt = xbox360ps5::wait_on_touch;
namespace rk = xbox360ps5::readback_keys;
namespace dm = xbox360ps5::draw_memo;
namespace as = xe::gpu::async_submit;

constexpr uint32_t kReach = 0x4D53085B;
constexpr uint32_t kHalo4 = 0x4D530919;
constexpr uint32_t kGtaIv = 0x545407F2;
constexpr uint32_t kRdr = 0x5454082B;
constexpr uint32_t kSims3 = 0x454108E2;
const uint32_t kNotHalo[] = {0,          kHalo4 - 1, kHalo4 + 1, kReach + 1, kReach - 1,
                             0x4D5307E6, 0x4D530919 ^ 0x00010000, 0x4D53091A, 0xFFFFFFFF};

bool SameRules(const rk::Rules& a, const rk::Rules& b) {
  if (a.default_mode != b.default_mode || a.keys.size() != b.keys.size() ||
      a.not_understood != b.not_understood || a.watch != b.watch ||
      a.occasional_own != b.occasional_own || a.nocopy != b.nocopy ||
      a.nocopy_unread != b.nocopy_unread)
    return false;
  for (size_t i = 0; i < a.keys.size(); ++i) {
    if (a.keys[i].address != b.keys[i].address || a.keys[i].length != b.keys[i].length ||
        a.keys[i].mode != b.keys[i].mode)
      return false;
  }
  return true;
}
std::string NameOr(const char* name) { return name ? name : "(none)"; }

// (a)
void CheckApplies() {
  Expect(hp::kHaloReach == kReach, "halo_preset: Halo: Reach is 4D53085B");
  Expect(hp::kHalo4 == kHalo4, "halo_preset: Halo 4 is 4D530919");
  Expect(hp::Applies(kReach), "halo_preset: applies to Halo: Reach");
  Expect(hp::Applies(kHalo4), "halo_preset: applies to Halo 4");
  for (uint32_t t : kNotHalo)
    Expect(!hp::Applies(t), "halo_preset: does not apply to " + Hex(t));
  for (uint32_t t : {kGtaIv, kRdr, kSims3})
    Expect(!hp::Applies(t), "halo_preset: does not apply to " + Hex(t));
  static_assert(hp::Applies(0x4D530919) && hp::Applies(0x4D53085B) && !hp::Applies(0),
                "Applies is constexpr");
}

// (b) + (d) memexport batch (fix 246 for Reach)
void CheckMemexportBatch() {
  const mb::Settings reach = mb::PresetFor(kReach);
  const mb::Settings h4 = mb::PresetFor(kHalo4);
  Expect(reach.on && reach.kick_idle, "batch: Reach's preset is on with kick-idle");
  Expect(h4 == reach, "batch: Halo 4's preset equals Reach's");
  Expect(h4.on && h4.kick_idle, "batch: Halo 4's preset is on with kick-idle");
  mb::Settings tested = mb::Parse("on\nkick-idle on\n", std::strlen("on\nkick-idle on\n"));
  Expect(h4 == tested, "batch: Halo 4's preset equals the tested file (on, kick-idle on)");
  Expect(NameOr(mb::PresetName(kReach)) == "the preset for Halo: Reach (4D53085B)",
         "batch: Reach's name unchanged, got " + NameOr(mb::PresetName(kReach)));
  Expect(NameOr(mb::PresetName(kHalo4)) == "the preset for Halo 4 (4D530919, fix 297)",
         "batch: Halo 4's name, got " + NameOr(mb::PresetName(kHalo4)));
  std::string from;
  mb::Settings got = mb::Choose(nullptr, 0, "memexport-batch.txt", kHalo4, from);
  Expect(got == reach && from == "the preset for Halo 4 (4D530919, fix 297)",
         "batch: Choose without a file gives Halo 4's preset, from " + from);
  // (c) a file decides alone
  for (const char* text : {"", "off", "0", "# nothing\n", "on kick 4"}) {
    got = mb::Choose(text, std::strlen(text), "memexport-batch.txt", kHalo4, from);
    Expect(got == mb::Parse(text, std::strlen(text)) && from == "memexport-batch.txt",
           std::string("batch: the file wins for Halo 4: \"") + text + "\"");
  }
  got = mb::Choose("", 0, "memexport-batch.txt", kHalo4, from);
  Expect(!got.on, "batch: an empty file switches Halo 4's batch off");
  // (d)
  for (uint32_t t : kNotHalo) {
    got = mb::Choose(nullptr, 0, "memexport-batch.txt", t, from);
    Expect(got == mb::Settings() && from == "the default (no file)" && !mb::PresetName(t),
           "batch: no preset for " + Hex(t));
  }
}

// (b) + (d) wait-on-touch (fix 282 for Reach)
void CheckWaitTouch() {
  const char* const words = "on write-pass all hot pass pass-limit 100000 page-limit 100000 "
                            "hazard upload";
  Expect(wt::PresetWords(kReach) && std::strcmp(wt::PresetWords(kReach), words) == 0,
         "wait-touch: Reach's words unchanged");
  Expect(wt::PresetWords(kHalo4) == wt::PresetWords(kReach),
         "wait-touch: Halo 4 gets Reach's words");
  const wt::Settings h4 = wt::PresetFor(kHalo4);
  Expect(h4 == wt::PresetFor(kReach), "wait-touch: Halo 4's preset equals Reach's");
  Expect(h4 == wt::Parse(words, std::strlen(words)),
         "wait-touch: Halo 4's preset equals the tested file");
  Expect(h4.on && h4.write_pass && h4.write_all && !h4.hot_wait && h4.pass &&
             h4.pass_limit == 100000 && h4.page_limit == 100000 && h4.hazard_upload &&
             h4.not_understood == 0,
         "wait-touch: Halo 4's preset fields");
  Expect(NameOr(wt::PresetName(kReach)) == "the preset for Halo: Reach (4D53085B, fix 282)",
         "wait-touch: Reach's name unchanged");
  Expect(NameOr(wt::PresetName(kHalo4)) == "the preset for Halo 4 (4D530919, fix 297)",
         "wait-touch: Halo 4's name, got " + NameOr(wt::PresetName(kHalo4)));
  std::string from;
  wt::Settings got = wt::Choose(false, nullptr, 0, "wt.txt", kHalo4, &from);
  Expect(got == h4 && from == "the preset for Halo 4 (4D530919, fix 297)",
         "wait-touch: Choose without a file gives Halo 4's preset, from " + from);
  for (const char* text : {"", "off", "on", "on hazard close"}) {
    got = wt::Choose(true, text, std::strlen(text), "wt.txt", kHalo4, &from);
    Expect(got == wt::Parse(text, std::strlen(text)) && from == "wt.txt",
           std::string("wait-touch: the file wins for Halo 4: \"") + text + "\"");
  }
  got = wt::Choose(true, "", 0, "wt.txt", kHalo4, &from);
  Expect(!got.on, "wait-touch: an empty file switches Halo 4's wait off");
  for (uint32_t t : kNotHalo) {
    got = wt::Choose(false, nullptr, 0, "wt.txt", t, &from);
    Expect(got == wt::Settings() && from == "the default (no file)" && !wt::PresetWords(t) &&
               !wt::PresetName(t),
           "wait-touch: no preset for " + Hex(t));
  }
}

// (b) + (d) readback keys (fix 284 for Reach)
void CheckReadbackKeys() {
  const rk::Rules h4 = rk::PresetFor(kHalo4);
  Expect(SameRules(h4, rk::PresetFor(kReach)), "readback: Halo 4's preset equals Reach's");
  Expect(!h4.occasional_own, "readback: Halo 4 gets occasional off");
  Expect(SameRules(h4, rk::Parse("occasional off\n")),
         "readback: Halo 4's preset equals the tested file (occasional off)");
  Expect(NameOr(rk::PresetName(kReach)) == "the preset for title 4D53085B (fix 284)",
         "readback: Reach's name unchanged");
  Expect(NameOr(rk::PresetName(kHalo4)) == "the preset for title 4D530919 (fix 297)",
         "readback: Halo 4's name, got " + NameOr(rk::PresetName(kHalo4)));
  const char* preset = nullptr;
  rk::Rules got = rk::Choose(false, std::string(), kHalo4, &preset);
  Expect(SameRules(got, h4) && NameOr(preset) == "the preset for title 4D530919 (fix 297)",
         "readback: Choose without a file gives Halo 4's preset");
  for (const char* text : {"", "occasional own", "0", "occasional off\n1234 5"}) {
    got = rk::Choose(true, text, kHalo4, &preset);
    Expect(SameRules(got, rk::Parse(text)) && preset == nullptr,
           std::string("readback: the file wins for Halo 4: \"") + text + "\"");
  }
  got = rk::Choose(true, "", kHalo4, &preset);
  Expect(got.occasional_own, "readback: an empty file gives Halo 4 the default rule");
  // The reload on a title change: Halo 4 <-> anything else reads the rules again.
  Expect(rk::TitleChangeMatters(0, kHalo4), "readback: 0 -> Halo 4 reloads");
  Expect(rk::TitleChangeMatters(kHalo4, 0), "readback: Halo 4 -> 0 reloads");
  Expect(rk::TitleChangeMatters(kHalo4, kReach), "readback: Halo 4 -> Reach reloads");
  Expect(rk::TitleChangeMatters(kGtaIv, kHalo4), "readback: GTA IV -> Halo 4 reloads");
  Expect(!rk::TitleChangeMatters(kHalo4, kHalo4), "readback: Halo 4 -> Halo 4 does not");
  Expect(!rk::TitleChangeMatters(0, kGtaIv), "readback: 0 -> GTA IV still does not");
  for (uint32_t t : kNotHalo) {
    got = rk::Choose(false, std::string(), t, &preset);
    Expect(SameRules(got, rk::Rules()) && preset == nullptr, "readback: no preset for " + Hex(t));
  }
}

// (b) + (d) draw memo (fix 284 for Reach, 291 for GTA IV)
void CheckDrawMemo() {
  const dm::Settings h4 = dm::PresetFor(kHalo4);
  Expect(h4 == dm::PresetFor(kReach), "memo: Halo 4's preset equals Reach's");
  Expect(h4.pieces == (dm::kState | dm::kTargets | dm::kNoop),
         "memo: Halo 4 gets state, targets and noop (not textures)");
  Expect(h4 == dm::Parse("state targets noop", std::strlen("state targets noop")),
         "memo: Halo 4's preset equals the tested file");
  Expect(NameOr(dm::PresetName(kReach)) == "the preset for title 4D53085B (fix 284)",
         "memo: Reach's name unchanged");
  Expect(NameOr(dm::PresetName(kHalo4)) == "the preset for title 4D530919 (fix 297)",
         "memo: Halo 4's name, got " + NameOr(dm::PresetName(kHalo4)));
  Expect(NameOr(dm::PresetName(kGtaIv)) == "the preset for title 545407F2 (fix 291)",
         "memo: GTA IV's name unchanged");
  Expect(dm::PresetFor(kGtaIv).pieces == dm::kGtaIvPieces, "memo: GTA IV's preset unchanged");
#if defined(XBOX360PS5_FIX292_DRAW_MEMO_OPTION)  // the player's choice and Choose come with fix 292
  const dm::PlayerSetting automatic;
  const char* from = nullptr;
  dm::Settings got = dm::Choose(false, nullptr, 0, "dm.txt", automatic, kHalo4, &from);
  Expect(got == h4 && NameOr(from) == "the preset for title 4D530919 (fix 297)",
         "memo: Choose without a file (Automatic) gives Halo 4's preset");
  for (const char* text : {"", "0", "textures", "state"}) {
    got = dm::Choose(true, text, std::strlen(text), "dm.txt", automatic, kHalo4, &from);
    Expect(got == dm::Parse(text, std::strlen(text)) && NameOr(from) == "dm.txt",
           std::string("memo: the file wins for Halo 4: \"") + text + "\"");
  }
  got = dm::Choose(true, "0", 1, "dm.txt", automatic, kHalo4, &from);
  Expect(got.pieces == 0, "memo: \"0\" switches Halo 4's memo off");
  dm::PlayerSetting off;
  off.choice = dm::kPlayerOff;
  got = dm::Choose(false, nullptr, 0, "dm.txt", off, kHalo4, &from);
  Expect(got.pieces == 0, "memo: the player's Off wins over Halo 4's preset");
  for (uint32_t t : kNotHalo) {
    got = dm::Choose(false, nullptr, 0, "dm.txt", automatic, t, &from);
    Expect(got.pieces == 0 && NameOr(from) == "the default (no file)",
           "memo: no preset for " + Hex(t));
  }
#else
  for (uint32_t t : kNotHalo)
    Expect(dm::PresetFor(t).pieces == 0 && !dm::PresetName(t), "memo: no preset for " + Hex(t));
#endif
}

// (b) + (d) async submission (fix 246 mode / 282 chunk for Reach)
void CheckAsyncSubmit() {
  Expect(as::PresetMode(kReach) == as::kWorker, "async: Reach's mode 1");
  Expect(as::PresetMode(kHalo4) == as::kWorker, "async: Halo 4's mode 1");
  Expect(as::PresetMode(kGtaIv) == as::kWorker && as::PresetMode(kRdr) == as::kWorker &&
             as::PresetMode(kSims3) == as::kWorker,
         "async: GTA IV, Red Dead and Sims 3 keep mode 1");
  for (uint32_t t : kNotHalo)
    Expect(as::PresetMode(t) == as::kOff, "async: no preset mode for " + Hex(t));
  bool from_preset = false;
  Expect(as::ModeFor(0, kHalo4, &from_preset) == as::kWorker && from_preset,
         "async: cvar 0 gives Halo 4 the preset's mode 1");
  Expect(as::ModeFor(2, kHalo4, &from_preset) == 2 && !from_preset,
         "async: the cvar's mode 2 wins for Halo 4");
  Expect(as::PresetChunk(kHalo4, true) == 64, "async: Halo 4's chunk 64 while 278 defers");
  Expect(as::PresetChunk(kHalo4, false) == 0, "async: no Halo 4 chunk while 278 does not defer");
  Expect(as::PresetChunk(kReach, true) == 64 && as::PresetChunk(kReach, false) == 0,
         "async: Reach's chunk unchanged");
  for (uint32_t t : kNotHalo)
    Expect(as::PresetChunk(t, true) == 0, "async: no preset chunk for " + Hex(t));
  Expect(as::PresetChunk(kGtaIv, true) == 0, "async: no preset chunk for GTA IV");
  Expect(as::ChunkFor(as::kDefaultChunkKib, kHalo4, true, &from_preset) == 64 && from_preset,
         "async: the default cvar gives Halo 4 64 KiB from the preset");
  Expect(as::ChunkFor(as::kDefaultChunkKib, kHalo4, false, &from_preset) ==
                 as::kDefaultChunkKib &&
             !from_preset,
         "async: without 278 Halo 4 keeps 256 KiB");
  Expect(as::ChunkFor(128, kHalo4, true, &from_preset) == 128 && !from_preset,
         "async: the cvar's 128 KiB wins for Halo 4");
  // (c) the file's lines come after (the processor parses async-submit.txt over the result).
  as::Settings s;
  s.mode = as::ModeFor(0, kHalo4, &from_preset);
  s.chunk_kib = as::ChunkFor(as::kDefaultChunkKib, kHalo4, true, &from_preset);
  Expect(as::Parse("mode 0\nchunk 256\n", s) == 0 && s.mode == as::kOff && s.chunk_kib == 256,
         "async: a file's \"mode 0\" and \"chunk 256\" win for Halo 4");
}

// (e)
void CheckTree() {
  const char* const headers[] = {
      "include/xbox360ps5/draw_memo.hpp", "include/xbox360ps5/memexport_batch.hpp",
      "include/xbox360ps5/memexport_wait_touch.hpp", "include/xbox360ps5/readback_keys.hpp",
      ".deps/xenia-canary/src/xenia/gpu/vulkan/async_submit.h"};
  const std::string shared = ReadText("include/xbox360ps5/halo_preset.hpp");
  Expect(Has(shared, "0x4D530919") && Has(shared, "0x4D53085B"),
         "tree: halo_preset.hpp holds both title IDs");
  for (const char* path : headers) {
    const std::string text = ReadText(path);
    Expect(!text.empty(), std::string("tree: read ") + path);
    Expect(Has(text, "#include \"xbox360ps5/halo_preset.hpp\""),
           std::string("tree: ") + path + " includes halo_preset.hpp");
    Expect(Has(text, "halo_preset::Applies(title_id)"),
           std::string("tree: ") + path + " tests halo_preset::Applies");
    Expect(!Has(text, "0x4D530919"),
           std::string("tree: ") + path + " does not write Halo 4's ID itself");
  }
  const std::string async = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/async_submit.h");
  Expect(!Has(async, "case 0x4D53085B"), "tree: async_submit.h has no Reach-only case left");
  const std::string scale = ReadText("include/xbox360ps5/resolution_scale.hpp");
  if (Has(scale, "#define XBOX360PS5_HALO4_FRAME_CLASS 1")) {
    // Fix 302: Halo 4's one entry is its 1280-pixel frame class at 1x (check-halo4-frame-class.cpp);
    // the preset itself does not touch the resolution scale.
    size_t ids = 0;
    for (size_t at = scale.find("4D530919"); at != std::string::npos; at = scale.find("4D530919", at + 1)) ++ids;
    Expect(ids == 1 && Has(scale, "  if (id == \"4D530919\") return ParseNativeClasses(\"1280x1\");"),
           "tree: the resolution scale's only Halo 4 entry is fix 302's frame class");
  } else {
    Expect(!scale.empty() && !Has(scale, "4D530919"),
           "tree: the resolution scale has no Halo 4 entry (unchanged)");
  }
  const std::string proc =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(Has(proc, "async_submit::ModeFor(cvars::gpu_async_submit, title_id"),
         "tree: the processor takes the async mode through ModeFor");
  Expect(Has(proc, "async_submit::ChunkFor(cvars::gpu_async_submit_chunk_kib, title_id"),
         "tree: the processor takes the async chunk through ChunkFor");
  Expect(Has(proc, "rk::Choose(!found.empty(), text, title_id, &preset)"),
         "tree: the readback rules go through rk::Choose");
  Expect(Has(proc, "mb::Choose(nullptr, 0, path, mb_title, from"),
         "tree: the batch without a file goes through mb::Choose");
  Expect(Has(proc, "wt::LoadSwitchFor(XBOX360PS5_DATA_ROOT \"/memexport-wait-touch.txt\""),
         "tree: wait-on-touch goes through LoadSwitchFor");
  Expect(Has(proc, "dm::PresetName(title_id)") && Has(proc, "dm::PresetFor(title_id)"),
         "tree: the draw memo falls back to its preset");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX297
  CheckApplies();
  CheckMemexportBatch();
  CheckWaitTouch();
  CheckReadbackKeys();
  CheckDrawMemo();
  CheckAsyncSubmit();
  CheckTree();
  if (failures) {
    std::printf("check-halo-preset-297: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: Halo 4 shares Halo: Reach's preset (fix 297)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("297-halo4-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 297 but its preset is missing\n");
    return 1;
  }
  std::printf("check-halo-preset-297: fix 297 left out, nothing to check\n");
  return 0;
#endif
}
