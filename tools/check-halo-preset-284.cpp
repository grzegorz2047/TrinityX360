// SPDX-License-Identifier: MIT
// Fix 284: Halo: Reach's preset, extended (xbox360ps5/readback_keys.hpp, xbox360ps5/draw_memo.hpp).
// Without readback-keys.txt, Halo: Reach (4D53085B) gets "occasional off" (fix 91i's rule: an
// occasional key gets its own copy only when the CPU is seen reading it); without draw-memo.txt,
// it gets the draw memo's "state targets noop" (not textures). Both were tested on the console
// with files on 1.0.10-work-fix282 (the fight from about 20 to 27-30 fps; about +1 fps at the
// heavy spot). Every other title, and no title yet (0), stays as before. A file, when present,
// decides alone. Checked here:
//  (a) the presets: Halo's rules are exactly what the tested file line parses to ("occasional
//      off"), its draw-memo pieces exactly "state targets noop"; every other title and 0 get the
//      defaults (occasional own, memo off); the names say "the preset for title 4D53085B (fix 284)";
//  (b) a file wins: any file text (empty, "occasional own", "0", keys) gives the file's rules, the
//      preset only without a file;
//  (c) the readback-keys reload, modelled with the tree's order: a title change reads the rules
//      again only when a preset is involved (no new lines for other games), a file change as
//      before; switching Halo -> another title drops the preset, a file appearing wins at once;
//  (d) the tree: the diagnostic gets the running title at the call, chooses through Choose, the
//      title test before the file test, the line names the preset; DrawMemoRefresh reads the
//      file first, then the preset, and logs a change of the source alone.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 284, but fails when SOURCES.json lists it.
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

#if defined(XBOX360PS5_FIX284_READBACK_PRESET) && defined(XBOX360PS5_FIX284_DRAW_MEMO_PRESET)
#define HAVE_FIX284 1
#else
#define HAVE_FIX284 0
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

#if HAVE_FIX284
namespace rk = xbox360ps5::readback_keys;
namespace dm = xbox360ps5::draw_memo;

constexpr uint32_t kHalo = 0x4D53085B;
const uint32_t kOthers[] = {0, kHalo + 1, kHalo - 1, kHalo ^ 0x00010000, 0x545407F2, 0x5454082B,
                            0x454108E2, 0x4D5307E6, 0xFFFFFFFF};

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
dm::Settings DP(const char* t) { return dm::Parse(t, std::strlen(t)); }
const std::string kName = "the preset for title 4D53085B (fix 284)";

void CheckPresets() {
  // (a) Halo: the tested lines, nothing else.
  Expect(SameRules(rk::PresetFor(kHalo), rk::Parse("occasional off\n")),
         "(a) Halo's readback rules are the tested file's \"occasional off\"");
  Expect(!rk::PresetFor(kHalo).occasional_own && rk::PresetFor(kHalo).keys.empty() &&
             rk::PresetFor(kHalo).default_mode == rk::Mode::kAsSet &&
             !rk::PresetFor(kHalo).nocopy_unread && rk::PresetFor(kHalo).watch.empty(),
         "(a) the readback preset changes the occasional rule only");
  Expect(dm::PresetFor(kHalo) == DP("state targets noop") &&
             dm::PresetFor(kHalo).on(dm::kState) && dm::PresetFor(kHalo).on(dm::kTargets) &&
             dm::PresetFor(kHalo).on(dm::kNoop) && !dm::PresetFor(kHalo).on(dm::kTextures) &&
             dm::PresetFor(kHalo).not_understood == 0,
         "(a) Halo's draw memo is the tested \"state targets noop\", not textures");
  Expect(rk::PresetName(kHalo) && kName == rk::PresetName(kHalo) && dm::PresetName(kHalo) &&
             kName == dm::PresetName(kHalo),
         "(a) both lines name \"the preset for title 4D53085B (fix 284)\"");
  Expect(dm::Describe(dm::PresetFor(kHalo), dm::PresetName(kHalo), 2.0)
                 .find("on: draw state (268), render-target updates (270), no-op draws (271); "
                       "off: texture bindings (269); 0 words not understood; from the preset "
                       "for title 4D53085B (fix 284) at +2.0 s") != std::string::npos,
         "(a) the draw memo line on the console");
  for (uint32_t t : kOthers) {
    Expect(SameRules(rk::PresetFor(t), rk::Rules()) && rk::PresetFor(t).occasional_own &&
               !rk::PresetName(t),
           "(a) another title (or 0): the readback defaults, no preset");
#if defined(XBOX360PS5_FIX291_GTA4_MEMO_PRESET)
    if (t == dm::kGtaIvTitle) continue;  // fix 291 gives GTA IV a memo preset (check-gta4-memo-preset)
#endif
    Expect(dm::PresetFor(t) == dm::Settings() && dm::PresetFor(t).pieces == 0 && !dm::PresetName(t),
           "(a) another title (or 0): the draw memo off, no preset");
  }
}

void CheckFileWins() {
  const char* texts[] = {"", "occasional own\n", "occasional off\n", "# nothing\n",
                         "default full\n0E338000 fast\n", "nocopy unread\n", "rubbish\n"};
  for (uint32_t t : {kHalo, 0u, 0x545407F2u}) {
    for (const char* text : texts) {
      const char* preset = "x";
      const rk::Rules r = rk::Choose(true, text, t, &preset);
      Expect(SameRules(r, rk::Parse(text)) && preset == nullptr,
             std::string("(b) a readback-keys.txt decides alone: \"") + text + "\"");
    }
    const char* preset = "x";
    const rk::Rules r = rk::Choose(false, std::string(), t, &preset);
    Expect(SameRules(r, rk::PresetFor(t)) && preset == rk::PresetName(t),
           "(b) no file: the title's preset (or the defaults) and its name");
  }
  // Halo with a file: "occasional own" restores fix 91k's rule, an empty file the defaults.
  const char* p = nullptr;
  Expect(rk::Choose(true, "occasional own\n", kHalo, &p).occasional_own &&
             rk::Choose(true, "", kHalo, &p).occasional_own,
         "(b) Halo with a file: the file's occasional rule");
}

// (c) The diagnostic's reload, in the tree's order (checked once a second): the title test, then
// the file test; a reload chooses and logs one line.
struct Reload {
  std::string loaded_from;
  long long loaded_stamp = -1;
  uint32_t loaded_title = 0;
  rk::Rules rules;
  std::vector<std::string> lines;
  void Second(uint32_t title_id, const std::string& found, long long stamp,
              const std::string& text) {
    if (rk::TitleChangeMatters(loaded_title, title_id)) loaded_stamp = -2;
    loaded_title = title_id;
    if (found != loaded_from || stamp != loaded_stamp) {
      loaded_from = found;
      loaded_stamp = stamp;
      const char* preset = nullptr;
      rules = rk::Choose(!found.empty(), text, title_id, &preset);
      lines.push_back(!found.empty() ? found
                      : preset       ? std::string("no readback-keys.txt, from ") + preset
                                     : std::string("no readback-keys.txt"));
    }
  }
};

void CheckReload() {
  {
    Reload r;  // another game from boot: nothing new in the log, the defaults
    r.Second(0, "", -1, "");
    r.Second(0x545407F2, "", -1, "");
    r.Second(0x545407F2, "", -1, "");
    Expect(r.lines.empty() && r.rules.occasional_own, "(c) another title: no new line, defaults");
  }
  {
    Reload r;  // Halo from boot, no file
    r.Second(0, "", -1, "");
    r.Second(kHalo, "", -1, "");
    Expect(r.lines.size() == 1 && r.lines[0] == "no readback-keys.txt, from " + kName &&
               !r.rules.occasional_own,
           "(c) Halo without a file: the preset, one line naming it");
    r.Second(kHalo, "", -1, "");
    Expect(r.lines.size() == 1, "(c) read once, not every second");
    // A file appears: it wins at once.
    r.Second(kHalo, "/data/readback-keys.txt", 777, "occasional own\n");
    Expect(r.lines.size() == 2 && r.lines[1] == "/data/readback-keys.txt" &&
               r.rules.occasional_own,
           "(c) a file that appears wins");
    // It goes: the preset again.
    r.Second(kHalo, "", -1, "");
    Expect(r.lines.size() == 3 && r.lines[2] == "no readback-keys.txt, from " + kName &&
               !r.rules.occasional_own,
           "(c) the file deleted: the preset again");
    // Another title without a reboot: the preset goes.
    r.Second(0x545407F2, "", -1, "");
    Expect(r.lines.size() == 4 && r.lines[3] == "no readback-keys.txt" && r.rules.occasional_own,
           "(c) another title: the preset dropped, the defaults");
    r.Second(kHalo, "", -1, "");
    Expect(r.lines.size() == 5 && !r.rules.occasional_own, "(c) back to Halo: the preset again");
  }
  {
    Reload r;  // a file from boot: the title changes nothing but one re-read
    r.Second(0, "/data/readback-keys.txt", 5, "default full\n");
    r.Second(kHalo, "/data/readback-keys.txt", 5, "default full\n");
    Expect(SameRules(r.rules, rk::Parse("default full\n")) && r.rules.occasional_own &&
               r.lines.size() == 2 && r.lines[1] == "/data/readback-keys.txt",
           "(c) a file from boot: Halo keeps the file's rules");
  }
  Expect(!rk::TitleChangeMatters(0, 0) && !rk::TitleChangeMatters(1, 2) &&
             rk::TitleChangeMatters(0, kHalo) && rk::TitleChangeMatters(kHalo, 0) &&
             !rk::TitleChangeMatters(kHalo, kHalo),
         "(c) TitleChangeMatters");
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
  InOrder(Body(vk, "void ReadbackKeysDiagnostic("),
          {"bool automatic, ReadbackResolveMode& mode, uint32_t title_id) {",
           "static uint32_t loaded_title = 0;", "std::chrono::seconds(1)",
           "if (rk::TitleChangeMatters(loaded_title, title_id)) {", "loaded_stamp = -2;",
           "loaded_title = title_id;", "if (found != loaded_from || stamp != loaded_stamp) {",
           "rules = rk::Choose(!found.empty(), text, title_id, &preset);",
           "std::string(\"no readback-keys.txt, from \") + preset",
           "occasional off (fix 91i's rule"},
          "the readback diagnostic: the title's preset without a file, named in the line");
  Expect(vk.find("rules = rk::Parse(text);") == std::string::npos,
         "(d) the rules are chosen in one place (Choose)");
  InOrder(Body(vk, "bool VulkanCommandProcessor::IssueCopy() {"),
          {"ReadbackKeysDiagnostic(written_address, written_length,", "readback_mode,",
           "kernel_state_ ? kernel_state_->title_id() : 0);  // fix 284"},
          "the resolve passes the running title");
  InOrder(Body(vk, "void VulkanCommandProcessor::DrawMemoRefresh() {"),
          {"const char* from = \"the default (no file)\";",
           "const uint32_t title_id = kernel_state_ ? kernel_state_->title_id() : 0;",
           "if (FILE* file = std::fopen(path, \"rb\")) {", "next = dm::Parse(text, got);",
           "from = path;", "} else if (const char* preset = dm::PresetName(title_id)) {",
           "next = dm::PresetFor(title_id);", "from = preset;",
           "if (!draw_memo_logged_ || next != draw_memo_settings_ || from != draw_memo_from) {",
           "draw_memo_from = from;", "dm::Describe(next, from, at_s)", "DrawMemoReset();"},
          "the draw memo: the file first, then the title's preset; a source change logged");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX284
  CheckPresets();
  CheckFileWins();
  CheckReload();
  CheckTree();
  if (failures) {
    std::printf("check-halo-preset-284: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: Halo: Reach preset extension (fix 284)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("284-halo-readback-memo-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 284 but its preset is missing\n");
    return 1;
  }
  std::printf("check-halo-preset-284: fix 284 left out, nothing to check\n");
  return 0;
#endif
}
