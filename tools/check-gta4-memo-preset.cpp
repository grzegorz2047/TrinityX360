// SPDX-License-Identifier: MIT
// Fix 291: Grand Theft Auto IV's draw memo preset (xbox360ps5/draw_memo.hpp). Without
// draw-memo.txt, GTA IV (545407F2) gets the draw memo's "state targets noop", like Halo: Reach
// (fix 284), not textures (fix 269's lookup runs before fix 105's in-sync fast path and costs GTA
// IV more than it saves). Console evidence: 1.0.10-work-fix268-272, standing at 2x, memo off
// 40.2-41.8 fps, "all" 41.8-42.8, driving 46.5-48.9, no artefacts; confirmed with this preset on
// 1.0.10-work-fix291, standing: off 40.5-41 fps, the preset 45-46. Checked here:
//  (a) the preset: exactly what "state targets noop" parses to, the pieces in one constant, the
//      name "the preset for title 545407F2 (fix 291)", the console line's exact text;
//  (b) nothing else moves: Halo's preset as fix 284 made it, every other title (GTA IV's
//      neighbours, other games, 0) off without a name; no readback-keys preset for GTA IV;
//      "all"/"on"/"1" still every piece, textures too;
//  (c) a file wins, modelled with DrawMemoRefresh's order (once a second: the file, else the
//      title's preset; a line at a change of the pieces or of the source alone): GTA IV from
//      boot logs the preset once, "0" in a file switches it off, the file deleted brings the
//      preset back, "all" in a file gives textures too, another title drops the preset;
//  (d) the tree: DrawMemoRefresh reads the file first, then the running title's preset.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 291, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/draw_memo.hpp"
#include "xbox360ps5/readback_keys.hpp"

#if defined(XBOX360PS5_FIX291_GTA4_MEMO_PRESET)
#define HAVE_FIX291 1
#else
#define HAVE_FIX291 0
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

#if HAVE_FIX291
namespace dm = xbox360ps5::draw_memo;
namespace rk = xbox360ps5::readback_keys;

constexpr uint32_t kGta = 0x545407F2;
constexpr uint32_t kHalo = 0x4D53085B;
const std::string kName = "the preset for title 545407F2 (fix 291)";
dm::Settings DP(const char* t) { return dm::Parse(t, std::strlen(t)); }

void CheckPreset() {
  const dm::Settings p = dm::PresetFor(kGta);
  Expect(p == DP("state targets noop") && p.on(dm::kState) && p.on(dm::kTargets) &&
             p.on(dm::kNoop) && !p.on(dm::kTextures) && p.not_understood == 0,
         "(a) GTA IV's draw memo is \"state targets noop\", not textures");
  Expect(dm::kGtaIvTitle == kGta && dm::kGtaIvPieces == (dm::kState | dm::kTargets | dm::kNoop) &&
             p.pieces == dm::kGtaIvPieces,
         "(a) the title and its pieces in one constant each");
  Expect(dm::PresetName(kGta) && kName == dm::PresetName(kGta),
         "(a) the name \"the preset for title 545407F2 (fix 291)\"");
  const std::string line = dm::Describe(p, dm::PresetName(kGta), 3.5);
  Expect(line ==
             "Draw memo (fix 268): on: draw state (268), render-target updates (270), no-op draws "
             "(271); off: texture bindings (269); 0 words not understood; from the preset for title "
             "545407F2 (fix 291) at +3.5 s",
         "(a) the console line: " + line);
}

void CheckNothingElse() {
  Expect(dm::PresetFor(kHalo) == DP("state targets noop") && dm::PresetName(kHalo) &&
             std::string(dm::PresetName(kHalo)) == "the preset for title 4D53085B (fix 284)",
         "(b) Halo: Reach's preset as fix 284 made it");
  const uint32_t others[] = {0,          kGta + 1,   kGta - 1,   kGta ^ 0x00010000, kGta ^ 0x80000000,
                             0x5454082B, 0x545407E0, 0x545407F3, 0x454108E2,        0x4D5307E6,
                             kHalo + 1,  0xFFFFFFFF};
  for (uint32_t t : others) {
    char what[96];
    std::snprintf(what, sizeof(what), "(b) title %08X: the memo off, no preset", t);
    Expect(dm::PresetFor(t) == dm::Settings() && dm::PresetFor(t).pieces == 0 && !dm::PresetName(t),
           what);
  }
#if defined(XBOX360PS5_FIX284_READBACK_PRESET)
  Expect(!rk::PresetName(kGta) && rk::PresetFor(kGta).occasional_own,
         "(b) no readback-keys preset for GTA IV (291 is the draw memo only)");
#endif
  Expect(DP("all") == DP("state textures targets noop") && DP("on") == DP("all") &&
             DP("1") == DP("all") && DP("all").on(dm::kTextures),
         "(b) \"all\"/\"on\"/\"1\" still every piece, textures too");
}

// (c) DrawMemoRefresh's choice and logging, in the tree's order.
struct Refresh {
  dm::Settings settings;
  bool logged = false;
  const char* from_seen = nullptr;
  std::vector<std::string> lines;
  void Second(uint32_t title_id, bool file, const char* text) {
    static const char* const kPath = "/data/draw-memo.txt";
    dm::Settings next;
    const char* from = "the default (no file)";
    if (file) {
      next = dm::Parse(text, std::strlen(text));
      from = kPath;
    } else if (const char* preset = dm::PresetName(title_id)) {
      next = dm::PresetFor(title_id);
      from = preset;
    }
    if (!logged || next != settings || from != from_seen) {
      from_seen = from;
      lines.push_back(dm::Describe(next, from, 0.0));
      settings = next;
      logged = true;
    }
  }
};

bool From(const std::string& line, const std::string& from) {
  return line.find("; from " + from + " at ") != std::string::npos;
}

void CheckFileWins() {
  Refresh r;
  r.Second(0, false, "");  // boot, no title yet: off, one line
  r.Second(kGta, false, "");
  r.Second(kGta, false, "");
  Expect(r.lines.size() == 2 && From(r.lines[1], kName) && r.settings == DP("state targets noop"),
         "(c) GTA IV without a file: the preset, one line naming it");
  r.Second(kGta, true, "0\n");
  Expect(r.lines.size() == 3 && From(r.lines[2], "/data/draw-memo.txt") && r.settings.pieces == 0 &&
             r.lines[2].find("on: nothing;") != std::string::npos,
         "(c) \"0\" in draw-memo.txt switches the memo off for GTA IV");
  r.Second(kGta, false, "");
  Expect(r.lines.size() == 4 && From(r.lines[3], kName) && r.settings == dm::PresetFor(kGta),
         "(c) the file deleted: the preset again");
  r.Second(kGta, true, "state targets noop\n");
  Expect(r.lines.size() == 5 && From(r.lines[4], "/data/draw-memo.txt") &&
             r.settings == dm::PresetFor(kGta),
         "(c) the same pieces from a file: logged as a change of the source");
  r.Second(kGta, true, "all\n");
  Expect(r.lines.size() == 6 && r.settings.on(dm::kTextures), "(c) \"all\" in a file: textures too");
  r.Second(kGta, true, "");
  Expect(r.lines.size() == 7 && r.settings.pieces == 0, "(c) an empty file: off");
  r.Second(kGta, false, "");
  r.Second(0x5454082B, false, "");
  Expect(r.lines.size() == 9 && From(r.lines[8], "the default (no file)") && r.settings.pieces == 0,
         "(c) another title: the preset dropped");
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
      Expect(false, "(d) " + what + ": missing or out of order: " + p);
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!vk.empty(), "(d) the tree's vulkan_command_processor.cc");
  InOrder(Body(vk, "void VulkanCommandProcessor::DrawMemoRefresh() {"),
          {"const uint32_t title_id = kernel_state_ ? kernel_state_->title_id() : 0;",
           "if (FILE* file = std::fopen(path, \"rb\")) {", "next = dm::Parse(text, got);",
           "from = path;", "} else if (const char* preset = dm::PresetName(title_id)) {",
           "next = dm::PresetFor(title_id);", "from = preset;",
           "if (!draw_memo_logged_ || next != draw_memo_settings_ || from != draw_memo_from) {",
           "dm::Describe(next, from, at_s)"},
          "the draw memo: the file first, then the running title's preset");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX291
  CheckPreset();
  CheckNothingElse();
  CheckFileWins();
  CheckTree();
  if (failures) {
    std::printf("check-gta4-memo-preset: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: GTA IV draw memo preset (fix 291)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("291-gta4-draw-memo-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 291 but its preset is missing\n");
    return 1;
  }
  std::printf("check-gta4-memo-preset: fix 291 left out, nothing to check\n");
  return 0;
#endif
}
