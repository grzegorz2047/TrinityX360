// SPDX-License-Identifier: MIT
// Fix 313 (tools/source-1.0.2/fixes/313-readback-presence-while-off.patch):
// Keep resolve readback key and family presence warm while resolve readback is Off
// (ReadbackResolveMode::kDisabled), without allocating GPU/Vulkan readback slots.
//
// In issue #113 (Star Ocean: The Last Hope, 535107DD), toggling Readback from Off -> Fast
// while the game was already running in its menu triggered ~589 synchronous own_copy stalls
// (~5 FPS for ~52 s): targets > 512 KiB skipped the presence update under Off, so all 10 large
// keys entered Fast at presence 0.0 and needed ~260 consecutive frames to reach SteadyPresence
// (>= 0.4). Updating key (readback_buffers_) and family (readback_families_) presence on
// non-zero resolves while Off eliminates that live-switch warmup stall while leaving occasional
// targets cold and zero-length resolves uncounted.
//
// Checked:
//  (a) AdvanceUseHistory: exact parity with Occasional, Streak and Presence on first use,
//      within-frame repeats, consecutive frames, sparse gaps and frame counter wrap/reset;
//  (b) Live Off -> Fast switch simulation (Star Ocean's >512 KiB steady keys + multi-pass
//      key + moving-start family): cold start needs ~260 frames of own_copy waits; warming
//      presence in Off gives 0 own_copy warmup stalls from the first frame of Fast;
//  (c) Occasional target guard: a key resolved every 25 frames in Off remains below
//      SteadyPresence and still receives own_copy == true when switched to Fast;
//  (d) Assembled tree: XBOX360PS5_FIX313_PRESENCE_WHILE_OFF macro, declaration in
//      vulkan_command_processor.h, guarded call inside IssueCopy()'s kDisabled branch, and
//      NoteDisabledResolvePresence defined after IssueCopy() without allocating buffers/slots.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 313, but fails when SOURCES.json lists it.
#undef NDEBUG
#if __has_include("xenia/gpu/vulkan/readback_slots.h")
#include "xenia/gpu/vulkan/readback_slots.h"
#endif
#if __has_include("xenia/gpu/vulkan/readback_batching.h")
#include "xenia/gpu/vulkan/readback_batching.h"
#endif

#if !defined(XBOX360PS5_FIX313_PRESENCE_WHILE_OFF)
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/313-readback-presence-while-off.patch\"") !=
      std::string::npos) {
    std::printf(
        "FAIL: SOURCES.json lists fix 313 as applied, but readback_slots.h has no "
        "XBOX360PS5_FIX313_PRESENCE_WHILE_OFF\n");
    return 1;
  }
  std::printf("check-readback-presence-off: skipped (fix 313 not in tree)\n");
  return 0;
}
#else
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

namespace rs = xe::gpu::vulkan::readback_slots;
namespace rb = xe::gpu::readback_batching;

int failures = 0;

void Expect(bool good, const std::string& what) {
  if (!good) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  Expect(bool(in), "open " + path);
  std::stringstream s;
  s << in.rdbuf();
  std::string out;
  for (char c : s.str()) {
    if (c != '\r') out += c;
  }
  return out;
}

bool Has(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

struct SimKey {
  uint64_t last_used_frame = 0;
  float gap_average = 0.0f;
  uint32_t streak = 0;
  float presence = 0.0f;
};

void CheckAdvanceHistoryParity() {
  struct Step {
    uint64_t frame;
    int passes;
  };
  const Step script[] = {
      {10, 1}, {11, 3}, {12, 2}, {15, 1}, {40, 1}, {41, 4}, {39, 1}, {40, 2},
  };
  SimKey helper;
  SimKey direct;
  for (const Step& st : script) {
    for (int p = 0; p < st.passes; ++p) {
      const bool got_occ = rs::AdvanceUseHistory(
          st.frame, helper.last_used_frame, helper.gap_average, helper.streak,
          helper.presence);
      const uint64_t prev = direct.last_used_frame;
      direct.last_used_frame = st.frame;
      const bool exp_occ = rs::Occasional(prev, st.frame, direct.gap_average);
      direct.streak = rs::Streak(prev, st.frame, direct.streak);
      direct.presence = rs::Presence(prev, st.frame, direct.presence);
      Expect(got_occ == exp_occ, "AdvanceUseHistory matches Occasional");
      Expect(helper.last_used_frame == direct.last_used_frame,
             "AdvanceUseHistory matches last_used_frame");
      Expect(helper.gap_average == direct.gap_average,
             "AdvanceUseHistory matches gap_average");
      Expect(helper.streak == direct.streak, "AdvanceUseHistory matches streak");
      Expect(helper.presence == direct.presence,
             "AdvanceUseHistory matches presence");
    }
  }
}

void CheckLiveSwitchWarmup() {
  struct Target {
    uint32_t addr;
    uint32_t len;
    int passes;
  };
  // Representative large >512 KiB targets observed in Star Ocean (#113) plus a rare target.
  const std::vector<Target> steady_targets = {
      {0x06BF3000u, 1966080u, 4},
      {0x063E3000u, 4194304u, 1},
      {0x05FE3000u, 4194304u, 1},
      {0x199D2000u, 7536640u, 1},
      {0x19606000u, 3686400u, 1},
  };
  const Target occasional_target = {0x0F05C000u, 1048576u, 1};

  // Control: 300 frames in Off WITHOUT updating presence, then 300 frames in Fast.
  uint32_t cold_own_copies = 0;
  {
    std::unordered_map<uint64_t, SimKey> keys;
    std::unordered_map<uint64_t, rb::Family> families;
    for (uint64_t frame = 301; frame <= 600; ++frame) {
      for (const Target& t : steady_targets) {
        const uint64_t k = (uint64_t(t.addr) << 32) | t.len;
        const uint64_t fk = rb::FamilyKey(t.addr, t.len);
        for (int p = 0; p < t.passes; ++p) {
          SimKey& rb_key = keys[k];
          rs::AdvanceUseHistory(frame, rb_key.last_used_frame,
                                rb_key.gap_average, rb_key.streak,
                                rb_key.presence);
          rb::Family& fam = families[fk];
          const uint64_t prev_f = fam.last_used_frame;
          fam.last_used_frame = frame;
          fam.presence = rs::Presence(prev_f, frame, fam.presence);
          if (rb::OwnCopy(rs::SteadyPresence(rb_key.presence),
                          rs::SteadyPresence(fam.presence), false, true)) {
            ++cold_own_copies;
          }
        }
      }
    }
    Expect(cold_own_copies > 500,
           "cold Off->Fast transition reproduces multi-hundred own-copy warmup stalls");
  }

  // Fix 313: 300 frames in Off updating key & family presence, then 300 frames in Fast.
  uint32_t warm_own_copies = 0;
  uint32_t occasional_own_copies = 0;
  {
    std::unordered_map<uint64_t, SimKey> keys;
    std::unordered_map<uint64_t, rb::Family> families;

    auto touch = [&](uint64_t frame, uint32_t addr, uint32_t len) {
      const uint64_t k = (uint64_t(addr) << 32) | len;
      const uint64_t fk = rb::FamilyKey(addr, len);
      SimKey& rb_key = keys[k];
      rs::AdvanceUseHistory(frame, rb_key.last_used_frame, rb_key.gap_average,
                            rb_key.streak, rb_key.presence);
      rb::Family& fam = families[fk];
      const uint64_t prev_f = fam.last_used_frame;
      fam.last_used_frame = frame;
      fam.presence = rs::Presence(prev_f, frame, fam.presence);
      return std::pair<bool, bool>(rs::SteadyPresence(rb_key.presence),
                                   rs::SteadyPresence(fam.presence));
    };

    // 300 frames with readback Off.
    for (uint64_t frame = 1; frame <= 300; ++frame) {
      for (const Target& t : steady_targets) {
        for (int p = 0; p < t.passes; ++p) touch(frame, t.addr, t.len);
      }
      if (frame % 25 == 0) {
        touch(frame, occasional_target.addr, occasional_target.len);
      }
      // Moving-start family ending at 0x1ED1E000 also stays warm while Off.
      const uint32_t offset = uint32_t((frame % 8) * 0x4000u);
      touch(frame, 0x1E91E000u + offset, 0x00400000u - offset);
    }

    // Switch live to Fast on frame 301.
    for (uint64_t frame = 301; frame <= 600; ++frame) {
      for (const Target& t : steady_targets) {
        for (int p = 0; p < t.passes; ++p) {
          const auto [ks, fs] = touch(frame, t.addr, t.len);
          if (rb::OwnCopy(ks, fs, false, true)) ++warm_own_copies;
        }
      }
      if (frame % 25 == 0) {
        const auto [ks, fs] =
            touch(frame, occasional_target.addr, occasional_target.len);
        if (rb::OwnCopy(ks, fs, false, true)) ++occasional_own_copies;
      }
      if (frame == 301) {
        // Fresh unseen start in a warmed moving-start family is already covered by family presence.
        const auto [ks, fs] = touch(frame, 0x1E93E000u, 0x003E0000u);
        Expect(!ks && fs && !rb::OwnCopy(ks, fs, false, true),
               "moving-start family warmed while Off avoids own_copy immediately in Fast");
      }
    }
    Expect(warm_own_copies == 0,
           "steady keys warmed while Off have 0 own-copy warmup stalls after switching to Fast");
    Expect(occasional_own_copies == 12,
           "occasional key every 25 frames stays cold in Off and still gets own_copy in Fast");
  }
}

void CheckTree() {
  const std::string slots_h =
      Read(".deps/xenia-canary/src/xenia/gpu/vulkan/readback_slots.h");
  Expect(Has(slots_h, "#define XBOX360PS5_FIX313_PRESENCE_WHILE_OFF 1"),
         "readback_slots.h defines XBOX360PS5_FIX313_PRESENCE_WHILE_OFF");
  Expect(Has(slots_h, "inline bool AdvanceUseHistory("),
         "readback_slots.h defines AdvanceUseHistory");

  const std::string cp_h =
      Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(Has(cp_h, "void NoteDisabledResolvePresence(uint32_t written_address, uint32_t written_length);"),
         "vulkan_command_processor.h declares NoteDisabledResolvePresence");

  const std::string cp_cc =
      Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const size_t issue_pos = cp_cc.find("bool VulkanCommandProcessor::IssueCopy()");
  const size_t disabled_pos =
      cp_cc.find("if (readback_mode == ReadbackResolveMode::kDisabled || !written_length)", issue_pos);
  const size_t disabled_end = cp_cc.find("return true;", disabled_pos);
  const size_t helper_pos = cp_cc.find("void VulkanCommandProcessor::NoteDisabledResolvePresence(");
  const size_t early_read_pos = cp_cc.find("bool VulkanCommandProcessor::Fix142iEarlyRead(");

  Expect(issue_pos != std::string::npos && disabled_pos != std::string::npos &&
             disabled_end != std::string::npos && helper_pos != std::string::npos &&
             early_read_pos != std::string::npos,
         "IssueCopy kDisabled branch and NoteDisabledResolvePresence located");
  if (disabled_pos != std::string::npos && disabled_end != std::string::npos) {
    const std::string branch = cp_cc.substr(disabled_pos, disabled_end - disabled_pos);
    Expect(Has(branch, "if (written_length)") &&
               Has(branch, "NoteDisabledResolvePresence(written_address, written_length);"),
           "kDisabled branch calls NoteDisabledResolvePresence only when written_length != 0");
  }
  Expect(disabled_end < helper_pos && helper_pos < early_read_pos,
         "NoteDisabledResolvePresence sits outside IssueCopy() and before Fix142iEarlyRead");
  if (helper_pos != std::string::npos && early_read_pos != std::string::npos) {
    const std::string body = cp_cc.substr(helper_pos, early_read_pos - helper_pos);
    Expect(Has(body, "MakeReadbackResolveKey(written_address, written_length)"),
           "NoteDisabledResolvePresence keys on MakeReadbackResolveKey");
    Expect(Has(body, "readback_slots::AdvanceUseHistory("),
           "NoteDisabledResolvePresence updates ReadbackBuffer via AdvanceUseHistory");
    Expect(Has(body, "readback_families_[readback_batching::FamilyKey(written_address,") &&
               Has(body, "readback_slots::Presence("),
           "NoteDisabledResolvePresence updates readback_families_ via FamilyKey + Presence");
    Expect(!Has(body, "vkCreateBuffer") && !Has(body, "slots_in_use") &&
               !Has(body, "most_passes"),
           "NoteDisabledResolvePresence does not allocate Vulkan buffers or mutate slot counts");
  }
}

}  // namespace

int main() {
  CheckAdvanceHistoryParity();
  CheckLiveSwitchWarmup();
  CheckTree();
  if (failures) {
    std::printf("check-readback-presence-off: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-readback-presence-off: ok\n");
  return 0;
}
#endif
