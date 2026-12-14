// SPDX-License-Identifier: MIT
// Fix 233 (tools/source-1.0.2/fixes/233-resolve-slots.patch): resolve readback slots sized by a
// key's passes a frame (xenia/gpu/vulkan/resolve_slot_count.h on top of fix 35/91's
// readback_slots.h). The simulation of research/halo-perf (the real ChooseWrite/ChooseRead,
// called in IssueCopy's order) is the basis:
//  (a) with fix 35/91's four slots, a key resolved four or more times a frame misses its pass's
//      previous-frame copy at every resolve (Halo: Reach's 1FC1C000 and 1FC28000, four passes),
//      and with fewer passes never;
//  (b) "auto": every pass of 1 to 7 passes a frame gets the previous frame's copy of its own pass
//      after the first frame (Halo's 4 passes: 5 slots; its 6-pass 02D08000: 7 slots); a key of
//      up to three passes makes exactly the old choices (writes and reads) with four slots;
//  (c) the extra buffers stay in the budget (all or nothing per key; a key that does not fit
//      keeps four slots and is counted), and are given back;
//  (d) the live switch: "auto" -> "4" -> "auto" in one run: the misses come back with "4" and
//      go again within a frame of "auto"; no copy of another pass or an older frame is handed
//      out, also after the slots above the ones in use were emptied;
//  (e) resolve-slots.txt's words; the miss reason;
//  (f) the assembled command processor: slot arrays of kMaxCount, the choices over the slots in
//      use, the switch file, the grant and give-back, the log lines;
//  (g) review of fix 233: the GPU running late (its copies made 0, 1 or 2 frames after the
//      resolve's frame, a wait draining it): a key over four slots whose earlier copy is not made
//      yet takes its own copy, as with four slots, so the guest gets every resolve's data as
//      before (without that rule a 4-pass key with 5 slots got none of it 1-2 frames behind), and
//      waits less; keys of up to three passes deliver exactly as with four slots;
//  (h) a key whose previous frame had 8 or more passes is not raised (8 slots could not help:
//      The Sims 3's 11-pass keys), and the bytes granted are given back exactly.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). A tree without fix 233
// (assemble.py --skip-fix 233) is skipped, unless its SOURCES.json lists fix 233.
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xenia/gpu/vulkan/resolve_slot_count.h")
#include "xenia/gpu/vulkan/resolve_slot_count.h"
#define HAVE_FIX_233 1
#else
#define HAVE_FIX_233 0
#endif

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

#if HAVE_FIX_233
namespace rs = xe::gpu::vulkan::readback_slots;
constexpr uint32_t kLength = 49152;

// "auto" as fix 233 made it, at most 8 slots a key: since fix 299 (cap 32, check-resolve-slots-32)
// that is "max 8" in resolve-slots.txt, choice for choice.
rs::SlotSwitch Auto233() {
  rs::SlotSwitch s;
#if defined(XBOX360PS5_FIX299_RESOLVE_SLOTS_32)
  s.cap = rs::kLegacyMaxCount;
#endif
  return s;
}

// One key's state, as ReadbackBuffer keeps it (fix 35/91/233 fields).
struct Key {
  uint64_t submissions[rs::kMaxCount] = {};
  uint32_t valid[rs::kMaxCount] = {};
  uint32_t passes[rs::kMaxCount] = {};
  uint64_t frames[rs::kMaxCount] = {};
  uint64_t pass_frame = 0;
  uint32_t pass = 0, most_passes = 1, last_passes = 0;
  uint32_t limit = rs::kCount, in_use = rs::kCount;
  uint64_t slot_bytes = kLength;
  uint64_t slot_reserved = 0;  // the bytes granted to it (IssueCopy: rb.slot_reserved)
  bool refused = false;
  uint64_t last_frame_of_pass[16] = {};  // the harness's own record: the newest copy per pass
};

struct Stats {
  uint32_t resolves = 0, hits = 0, misses = 0, slots_short = 0, first_of_pass = 0, refused = 0;
  uint32_t max_in_use = 0, not_previous_frame = 0;
  std::vector<int> writes, reads;  // every choice, for comparisons
};

// One resolve of `key` in `frame`, in IssueCopy's order: the pass, most_passes, the slots at the
// key's first resolve of the frame (fix 233; without a switch kCount as before), ChooseWrite,
// ChooseRead (the fast mode: done or not), the stamp. `counted`: in the statistics.
void Resolve(Key& k, uint64_t frame, uint64_t& submission, const rs::SlotSwitch* sw,
             uint64_t& reserved, uint64_t budget, bool counted, Stats& st) {
  if (k.pass_frame != frame) {
    k.pass_frame = frame;
    k.last_passes = k.pass;
    k.pass = 0;
  }
  const uint32_t pass = ++k.pass;
  if (pass > k.most_passes) k.most_passes = pass;
  uint32_t count = rs::kCount;
  if (sw) {
    if (pass == 1) {
      bool refused = false;
      const uint64_t before = reserved;
      const uint32_t in_use = rs::SlotsForFrame(*sw, k.most_passes, k.slot_bytes, reserved,
                                                budget, k.limit, refused, k.last_passes, k.in_use);
      k.slot_reserved += reserved - before;
      if (refused) k.refused = true;
      if (rs::Lowered(k.in_use, in_use)) {  // lowered: every slot emptied (rs::Empty)
        rs::Empty(k.valid, k.passes, k.frames);
        for (auto& f : k.last_frame_of_pass) f = 0;
      }
      k.in_use = in_use;
    }
    count = k.in_use;
  }
  const uint32_t w = rs::ChooseWrite(k.submissions, k.valid, k.passes, count, kLength);
  assert(w < count);
  const int r = rs::ChooseRead(k.submissions, k.valid, k.passes, k.frames, count, int(w), kLength,
                               pass, frame, submission, false);
  if (r >= 0) {
    // Always the newest earlier copy of the same pass, never another pass's or an older one.
    Expect(k.passes[r] == pass && k.frames[r] < frame && k.frames[r] == k.last_frame_of_pass[pass],
           "a resolve gets the newest earlier copy of its own pass");
  }
  if (counted) {
    ++st.resolves;
    st.writes.push_back(int(w));
    st.reads.push_back(r);
    st.max_in_use = std::max(st.max_in_use, count);
    if (r >= 0) {
      ++st.hits;
      if (k.frames[r] + 1 != frame) ++st.not_previous_frame;
    } else {
      ++st.misses;
      ++(rs::MissReason(k.most_passes, count) == rs::Miss::kSlotsShort ? st.slots_short
                                                                         : st.first_of_pass);
    }
  }
  k.submissions[w] = ++submission;
  k.valid[w] = kLength;
  k.passes[w] = pass;
  k.frames[w] = frame;
  k.last_frame_of_pass[pass] = frame;
}

// `keys` keys with `passes` passes a frame each, interleaved as a frame draws them (key 0 pass 1,
// key 1 pass 1, key 0 pass 2, ...), for `frames` frames; the first `warm` frames not counted.
Stats Run(uint32_t keys, uint32_t passes, const rs::SlotSwitch* sw, uint64_t frames = 200,
          uint64_t warm = 1, uint64_t budget = rs::kExtraBudget, uint64_t slot_bytes = kLength,
          uint64_t* reserved_out = nullptr) {
  std::vector<Key> k(keys);
  for (auto& key : k) key.slot_bytes = slot_bytes;
  uint64_t submission = 0, reserved = 0;
  Stats st;
  for (uint64_t f = 1; f <= frames; ++f)
    for (uint32_t p = 1; p <= passes; ++p)
      for (auto& key : k) Resolve(key, f, submission, sw, reserved, budget, f > warm, st);
  uint64_t granted = 0;
  for (auto& key : k) {
    st.refused += key.refused;
    granted += key.slot_reserved;
  }
  Expect(reserved <= budget, "the extra buffers stay in the budget");
  Expect(granted == reserved, "the keys' granted bytes add up to what is reserved");
  if (reserved_out) *reserved_out = reserved;
  return st;
}

void CheckSimulation() {
  const rs::SlotSwitch automatic = Auto233();
  rs::SlotSwitch four;
  four.automatic = false;
  four.fixed = 4;
  std::printf("passes a frame: fix 35/91 (4 slots) misses | fix 233 auto misses (slots)\n");
  for (uint32_t p = 1; p <= 8; ++p) {
    const Stats old = Run(1, p, nullptr);
    const Stats fixed4 = Run(1, p, &four);
    const Stats now = Run(1, p, &automatic);
    std::printf("  %u: %4u of %4u | %4u of %4u (%u)\n", p, old.misses, old.resolves, now.misses,
                now.resolves, now.max_in_use);
    // (a) four slots: four or more passes miss every time, fewer never.
    Expect(old.misses == (p >= 4 ? old.resolves : 0),
           "4 slots: a key of " + std::to_string(p) + " passes misses " +
               (p >= 4 ? "every time" : "never"));
    if (p >= 4) Expect(old.slots_short == old.misses, "those misses are counted as slots short");
    // "4" in the switch file is the old behaviour, choice by choice.
    Expect(fixed4.writes == old.writes && fixed4.reads == old.reads,
           "\"4\" makes fix 35/91's choices (" + std::to_string(p) + " passes)");
    // (b) auto: every resolve after the first frame hits, up to 7 passes (8 slots).
    Expect(now.not_previous_frame == 0 && old.not_previous_frame == 0,
           "every hit is the previous frame's copy");
    if (p <= 7) {
      // The key's first frame had four slots, so a pass above 4 overwrote pass 1's copy and the
      // second frame misses that many once; after it, never.
      Expect(now.misses == (p > 4 ? p - 4 : 0),
             "auto: no miss after the second frame with " + std::to_string(p) + " passes a frame");
      Expect(Run(1, p, &automatic, 200, 2).misses == 0,
             "auto: no miss from the third frame on with " + std::to_string(p) + " passes");
      Expect(now.max_in_use == std::max<uint32_t>(4, p + 1), "auto: passes + 1 slots, at least 4");
    } else {
      // (h) 8 or more passes: 8 slots could not stop the misses, so the key is not raised.
      Expect(now.max_in_use == rs::kCount && now.misses == now.resolves,
             "auto: a key of " + std::to_string(p) + " passes keeps four slots");
      Expect(now.writes == old.writes && now.reads == old.reads,
             "auto: and makes fix 35/91's choices");
    }
    // A key of up to three passes: exactly the old choices.
    if (p <= 3)
      Expect(now.writes == old.writes && now.reads == old.reads,
             "auto keeps fix 35/91's choices for " + std::to_string(p) + " passes");
  }
  // Halo: Reach's heavy scene: 1FC1C000 and 1FC28000 four passes each, 02D08000 six.
  {
    const Stats old = Run(2, 4, nullptr, 300, 10);
    const Stats now = Run(2, 4, &automatic, 300, 10);
    std::printf("Halo's two 4-pass keys over 290 frames: 4 slots %u of %u miss, auto %u\n", old.misses,
                old.resolves, now.misses);
    Expect(old.misses == old.resolves && old.resolves == 290 * 8, "4 slots: 8 waits a frame");
    Expect(now.misses == 0 && now.hits == now.resolves, "auto: none");
    const Stats six = Run(1, 6, &automatic, 100, 2);
    Expect(six.misses == 0 && six.max_in_use == 7, "a 6-pass key: 7 slots, no miss");
  }
  // The first frame: every pass has no earlier copy (first of pass), with or without the fix.
  {
    const Stats first = Run(1, 4, &automatic, 1, 0);
    Expect(first.misses == 4 && first.first_of_pass + first.slots_short == 4,
           "the first frame's resolves wait for their own copy");
    const Stats second = Run(1, 4, &automatic, 2, 1);
    Expect(second.misses == 0, "from the second frame on, every pass hits");
  }
  // Passes that vary from frame to frame (3 or 4, 5 now and then): every hit is the newest
  // earlier copy of its pass (checked in Resolve), and only a pass's first frame misses.
  {
    Key k;
    uint64_t submission = 0, reserved = 0;
    Stats st;
    const uint32_t pattern[] = {4, 3, 4, 4, 5, 4, 3, 3, 4};
    uint32_t seen = 0, expected_misses = 0;
    for (uint64_t f = 1; f <= 900; ++f) {
      const uint32_t passes = pattern[f % 9];
      for (uint32_t p = 1; p <= passes; ++p) {
        if (f > 1 && p > seen) ++expected_misses;  // no earlier copy of this pass at all
        Resolve(k, f, submission, &automatic, reserved, rs::kExtraBudget, f > 1, st);
      }
      seen = std::max(seen, passes);
    }
    Expect(st.misses == expected_misses && expected_misses == 2,
           "varying passes: only a pass's first frame misses (" + std::to_string(st.misses) +
               " vs " + std::to_string(expected_misses) + ")");
    Expect(k.in_use == 6, "varying passes: the most passes + 1 slots");
    // The same with four slots: every frame with 4 or 5 passes misses throughout.
    Key o;
    Stats old;
    submission = reserved = 0;
    for (uint64_t f = 1; f <= 900; ++f)
      for (uint32_t p = 1; p <= pattern[f % 9]; ++p)
        Resolve(o, f, submission, nullptr, reserved, rs::kExtraBudget, f > 1, old);
    std::printf("varying 3-5 passes over 900 frames: 4 slots %u of %u miss, auto %u\n", old.misses,
                old.resolves, st.misses);
    Expect(old.misses > old.resolves / 2, "four slots: most resolves of 3-5 passes miss");
  }
}

void CheckBudget() {
  const rs::SlotSwitch automatic = Auto233();
  // A 3.3 MiB key with 7 passes wants 4 extra slots (13 MiB): two fit in 32 MiB, the third not.
  const uint64_t big = 3391488;
  uint64_t reserved = 0;
  const Stats st = Run(3, 7, &automatic, 50, 1, rs::kExtraBudget, big, &reserved);
  Expect(reserved == 2 * 4 * big, "two big keys reserved their 4 extra slots each");
  Expect(st.refused == 1, "the third big key is refused (all or nothing) and counted");
  // The refused key keeps four slots, so its 7 passes miss as before; the others hit.
  // (and the other two in their second frame, for the passes above 4 of their first frame)
  Expect(st.misses == 49 * 7 + 2 * 3, "only the refused key's resolves miss after the second frame");
  // Grant and Reserved directly.
  uint64_t r = 0;
  bool refused = false;
  Expect(rs::Grant(4, 5, 100, r, 1000, refused) == 5 && r == 100 && !refused, "a raise in budget");
  Expect(rs::Grant(5, 5, 100, r, 1000, refused) == 5 && r == 100, "no raise when enough");
  Expect(rs::Grant(5, 8, 400, r, 1000, refused) == 5 && r == 100 && refused, "all or nothing");
  Expect(rs::Grant(5, 4, 100, r, 1000, refused) == 5 && r == 100 && !refused, "never shrinks");
  Expect(rs::Grant(4, rs::kMaxCount + 4, 1, r, 1000, refused) == rs::kMaxCount,
         "at most kMaxCount");
  Expect(rs::Reserved(5, 100) == 100 && rs::Reserved(4, 100) == 0 && rs::Reserved(8, 3) == 12,
         "the bytes given back with a key");
  Expect(rs::InUse(8, 5) == 5 && rs::InUse(5, 8) == 5 && rs::InUse(2, 4) == 4, "slots in use");
  // (h) The Sims 3: two 1 MiB keys of 11 passes and its 7-pass 04532000 (960 KiB): the 11-pass
  // keys are not raised (before this rule they took 8 MiB with no gain), the 7-pass one is.
  {
    Key k11a, k11b, k7;
    k11a.slot_bytes = k11b.slot_bytes = 1 << 20;
    k7.slot_bytes = 983040;
    uint64_t submission = 0, reserved = 0;
    Stats s11, s7;
    for (uint64_t f = 1; f <= 40; ++f) {
      for (uint32_t p = 1; p <= 11; ++p) {
        Resolve(k11a, f, submission, &automatic, reserved, rs::kExtraBudget, f > 2, s11);
        Resolve(k11b, f, submission, &automatic, reserved, rs::kExtraBudget, f > 2, s11);
        if (p <= 7) Resolve(k7, f, submission, &automatic, reserved, rs::kExtraBudget, f > 2, s7);
      }
    }
    Expect(k11a.in_use == rs::kCount && k11b.in_use == rs::kCount && k11a.slot_reserved == 0,
           "11-pass keys keep four slots and reserve nothing");
    Expect(k7.in_use == 8 && reserved == 4 * 983040 && k7.slot_reserved == reserved,
           "the 7-pass key gets 8 slots, the only bytes reserved");
    Expect(s7.misses == 0 && s11.misses == s11.resolves, "the 7-pass key hits; 11 passes miss as before");
    std::printf("The Sims 3's keys: 11 passes keep 4 slots (%u of %u miss as before), 7 passes 8 "
                "slots (%u misses); %llu KiB reserved\n",
                s11.misses, s11.resolves, s7.misses, (unsigned long long)(reserved >> 10));
    Expect(rs::Wanted(automatic, 20, 11, 4) == 4 && rs::Wanted(automatic, 9, 9, 6) == 6 &&
               rs::Wanted(automatic, 9, 5, 6) == 8,
           "Wanted: a previous frame of 8 or more passes keeps the slots in use");
  }
  // (N1 of the review) The bytes given back are those granted, also when the key's length (its
  // slot size) changed after the raise.
  {
    Key k;
    k.slot_bytes = 1000;
    uint64_t submission = 0, reserved = 0;
    Stats st;
    for (uint64_t f = 1; f <= 3; ++f)
      for (uint32_t p = 1; p <= 4; ++p)
        Resolve(k, f, submission, &automatic, reserved, rs::kExtraBudget, false, st);
    k.slot_bytes = 5000;  // the scaled path's tile-rounded length, say
    for (uint64_t f = 4; f <= 6; ++f)
      for (uint32_t p = 1; p <= 4; ++p)
        Resolve(k, f, submission, &automatic, reserved, rs::kExtraBudget, false, st);
    Expect(reserved == 1000 && k.slot_reserved == 1000,
           "a key's share is what was granted, not its current slot size");
    reserved -= std::min(reserved, k.slot_reserved);  // eviction, as in BeginSubmission
    Expect(reserved == 0, "eviction gives back exactly what was granted");
  }
}

// (g) The GPU running late. A resolve's own copy (none earlier, or LateTakesOwnCopy) is waited for
// (AwaitAllQueueOperationsCompletion: everything made, the guest gets exact data); an earlier copy
// already made goes to guest memory at once; one not made yet is left out (fix 59; fix 142i's
// queued copy would be dropped as superseded when the next pass overwrites its slot, which with
// passes + 1 slots happens before it is made). The GPU makes a frame's copies `lag` frames after
// it (0: by the next frame's start).
struct LagStats {
  uint32_t resolves = 0, delivered = 0, waits = 0, late_left = 0, late_own = 0;
};
LagStats RunLag(uint32_t passes, const rs::SlotSwitch* sw, uint32_t lag, bool rule,
                uint64_t frames = 120, uint64_t warm = 3) {
  Key k;
  uint64_t submission = 0, reserved = 0, completed = 0;
  std::vector<uint64_t> frame_end(frames + 1, 0);
  LagStats st;
  for (uint64_t f = 1; f <= frames; ++f) {
    if (f > 1 + lag) completed = std::max(completed, frame_end[f - 1 - lag]);
    for (uint32_t p = 1; p <= passes; ++p) {
      if (k.pass_frame != f) {
        k.pass_frame = f;
        k.last_passes = k.pass;
        k.pass = 0;
      }
      const uint32_t pass = ++k.pass;
      if (pass > k.most_passes) k.most_passes = pass;
      uint32_t count = rs::kCount;
      if (sw) {
        if (pass == 1) {
          bool refused = false;
          const uint32_t in_use = rs::SlotsForFrame(*sw, k.most_passes, k.slot_bytes, reserved,
                                                    rs::kExtraBudget, k.limit, refused,
                                                    k.last_passes, k.in_use);
          if (rs::Lowered(k.in_use, in_use)) rs::Empty(k.valid, k.passes, k.frames);
          k.in_use = in_use;
        }
        count = k.in_use;
      }
      const uint32_t w = rs::ChooseWrite(k.submissions, k.valid, k.passes, count, kLength);
      const int r = rs::ChooseRead(k.submissions, k.valid, k.passes, k.frames, count, int(w),
                                   kLength, pass, f, completed, false);
      bool own = r < 0;
      bool late_own = false;
      if (!own && rule && rs::LateTakesOwnCopy(k.most_passes, count) &&
          k.submissions[r] > completed) {
        own = late_own = true;
      }
      const bool counted = f > warm;
      k.submissions[w] = ++submission;
      k.valid[w] = kLength;
      k.passes[w] = pass;
      k.frames[w] = f;
      if (counted) ++st.resolves;
      if (own) {
        completed = submission;  // the wait drains the queue
        if (counted) {
          ++st.waits;
          ++st.delivered;
          st.late_own += late_own;
        }
      } else if (k.submissions[r] <= completed) {
        if (counted) ++st.delivered;
      } else if (counted) {
        ++st.late_left;
      }
    }
    frame_end[f] = submission;
  }
  return st;
}

void CheckLate() {
  const rs::SlotSwitch automatic = Auto233();
  rs::SlotSwitch four;
  four.automatic = false;
  four.fixed = 4;
  std::printf("GPU late: passes, frames behind: 4 slots delivered/waits | auto without the late "
              "rule delivered | auto delivered/waits\n");
  for (uint32_t p = 1; p <= 8; ++p) {
    for (uint32_t lag = 0; lag <= 2; ++lag) {
      const LagStats old = RunLag(p, nullptr, lag, true);
      const LagStats fixed4 = RunLag(p, &four, lag, true);
      const LagStats bare = RunLag(p, &automatic, lag, false);
      const LagStats now = RunLag(p, &automatic, lag, true);
      std::printf("  %u, %u: %4u/%4u of %4u | %4u | %4u/%4u (%u late, own copy)\n", p, lag,
                  old.delivered, old.waits, old.resolves, bare.delivered, now.delivered, now.waits,
                  now.late_own);
      const std::string what =
          " (" + std::to_string(p) + " passes, " + std::to_string(lag) + " frames behind)";
      Expect(fixed4.delivered == old.delivered && fixed4.waits == old.waits &&
                 fixed4.late_own == 0,
             "\"4\" is fix 35/91's behaviour with the GPU late too" + what);
      if (p <= 3 || p >= 8) {
        // Not raised: exactly as before, the late rule never applies.
        Expect(now.delivered == old.delivered && now.waits == old.waits && now.late_own == 0,
               "keys fix 233 does not raise deliver as before" + what);
      } else {
        // Raised: never less data than before (four slots: every resolve its own copy), never
        // more waits; with the GPU in time no wait at all.
        Expect(old.delivered == old.resolves && old.waits == old.resolves,
               "four slots: every resolve of 4-7 passes waits for its own copy" + what);
        Expect(now.delivered == now.resolves && now.late_left == 0,
               "auto: every resolve's data reaches the guest" + what);
        Expect(now.waits <= old.waits, "auto: never more waits than before" + what);
        if (lag == 0) Expect(now.waits == 0, "auto, GPU in time: no wait" + what);
        if (lag >= 1) {
          Expect(now.waits <= now.resolves / p, "auto, GPU late: one wait a frame at most" + what);
          Expect(bare.delivered < bare.resolves / 2,
                 "without the late rule most copies would never reach the guest" + what);
        }
      }
    }
  }
}

void CheckLiveSwitch() {
  rs::SlotSwitch automatic = Auto233(), four;
  four.automatic = false;
  four.fixed = 4;
  Key a, b;
  uint64_t submission = 0, reserved = 0;
  Stats phase[3], change[2];
  for (uint64_t f = 1; f <= 300; ++f) {
    const int which = f <= 100 ? 0 : f <= 200 ? 1 : 2;
    const rs::SlotSwitch& sw = which == 1 ? four : automatic;
    // The frame of each change on its own: "4" empties the keys' slots (one frame of waits).
    Stats& st = f == 101 ? change[0] : f == 201 ? change[1] : phase[which];
    for (uint32_t p = 1; p <= 4; ++p) {
      Resolve(a, f, submission, &sw, reserved, rs::kExtraBudget, f > 1, st);
      Resolve(b, f, submission, &sw, reserved, rs::kExtraBudget, f > 1, st);
    }
  }
  std::printf("live switch, 2 keys x 4 passes: auto %u misses, \"4\" %u of %u, auto again %u\n",
              phase[0].misses, phase[1].misses, phase[1].resolves, phase[2].misses);
  Expect(phase[0].misses == 0, "auto: no misses");
  Expect(phase[1].misses == phase[1].resolves, "\"4\": every resolve misses, as before");
  Expect(change[0].misses == change[0].resolves, "the frame \"4\" comes: every slot emptied");
  Expect(change[1].misses == 0, "the frame auto comes back: the four slots' copies still serve");
  Expect(phase[2].misses == 0, "auto again: no misses (the slots kept their buffers)");
  Expect(reserved == 2 * kLength, "the extra slot was reserved once per key");
  Expect(a.limit == 5 && a.in_use == 5, "the key's limit and slots in use");
}

void CheckParser() {
  auto parse = [](const char* text, rs::SlotSwitch start, int* bad = nullptr) {
    const int n = rs::ParseSlotSwitch(text, start);
    if (bad) *bad = n;
    return start;
  };
  rs::SlotSwitch def;
  rs::SlotSwitch fixed6;
  fixed6.automatic = false;
  fixed6.fixed = 6;
  int bad = 0;
  Expect(def.automatic, "auto by default");
  Expect(!parse("4\n", def).automatic && parse("4\n", def).fixed == 4, "\"4\"");
  Expect(parse("4\r\n", def).fixed == 4 && parse("  6  ", def).fixed == 6, "CRLF and blanks");
  Expect(parse("auto", fixed6).automatic, "\"auto\"");
  Expect(parse("AUTO\r\n", fixed6).automatic, "case does not matter");
  Expect(parse("2", def).fixed == 4 && parse("99", def).fixed == rs::kMaxCount,
         "clamped to 4..kMaxCount");
  Expect(parse("# 4\nauto # was 4", fixed6).automatic, "comments");
  Expect(parse("5\nauto\n7", def).fixed == 7, "the last word decides");
  Expect(parse("", fixed6) == fixed6 && parse("# nothing\n", fixed6) == fixed6, "empty keeps");
  const rs::SlotSwitch odd = parse("slots=5 auto x", fixed6, &bad);
  Expect(odd.automatic && bad == 2, "words not understood are counted and skipped");
  Expect(parse("12345", fixed6, &bad) == fixed6 && bad == 1, "a long number is not understood");
  Expect(rs::Wanted(fixed6, 1) == 6 && rs::Wanted(def, 1) == 4 && rs::Wanted(def, 4) == 5 &&
             rs::Wanted(Auto233(), 20) == 8 &&
             rs::Wanted(def, 20) == std::min<uint32_t>(21, rs::kMaxCount),
         "Wanted");
  Expect(rs::MissReason(4, 4) == rs::Miss::kSlotsShort &&
             rs::MissReason(3, 4) == rs::Miss::kFirstOfPass &&
             rs::MissReason(4, 5) == rs::Miss::kFirstOfPass,
         "the miss reason");
}
#endif

void CheckTree() {
  const std::string cp = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string h = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!cp.empty() && !h.empty(), "the command processor's sources are in the tree");
  Expect(h.find("#include \"xenia/gpu/vulkan/resolve_slot_count.h\"") != std::string::npos,
         "the header includes resolve_slot_count.h");
  for (const char* array :
       {"VkBuffer buffers[readback_slots::kMaxCount]", "VkDeviceMemory memories[readback_slots::kMaxCount]",
        "uint32_t sizes[readback_slots::kMaxCount]", "uint32_t valid_sizes[readback_slots::kMaxCount]",
        "uint64_t submissions[readback_slots::kMaxCount]", "bool host_coherent[readback_slots::kMaxCount]",
        "uint32_t passes[readback_slots::kMaxCount]", "uint64_t frames[readback_slots::kMaxCount]"}) {
    Expect(h.find(array) != std::string::npos, std::string("ReadbackBuffer has ") + array);
  }
  Expect(h.find("[readback_slots::kCount]") == std::string::npos,
         "no slot array of kCount is left in the header");
  Expect(h.find("uint32_t slot_limit = readback_slots::kCount;") != std::string::npos &&
             h.find("uint32_t slots_in_use = readback_slots::kCount;") != std::string::npos &&
             h.find("uint64_t readback_slot_reserved_ = 0;") != std::string::npos,
         "a key starts at kCount slots; the reserved bytes are kept");
  Expect(cp.find("rb.passes, readback_slots::kCount,") == std::string::npos &&
             cp.find("slot < readback_slots::kCount;") == std::string::npos,
         "no choice and no buffer loop over kCount slots is left");
  // Every slot's buffer destroyed at shutdown and at eviction (with the bytes given back).
  size_t loops = 0;
  for (size_t at = cp.find("slot < readback_slots::kMaxCount;"); at != std::string::npos;
       at = cp.find("slot < readback_slots::kMaxCount;", at + 1)) {
    ++loops;
  }
  Expect(loops == 3, "shutdown and eviction loop over kMaxCount slots (3 loops)");
  Expect(cp.find("readback_slot_reserved_ = 0;  // fix 233") != std::string::npos,
         "shutdown: nothing reserved any more");
  Expect(cp.find("readback_slot_reserved_ -= std::min(readback_slot_reserved_, "
                 "it->second.slot_reserved);") != std::string::npos,
         "eviction gives the key's reserved bytes back");
  Expect(cp.find("XBOX360PS5_DATA_ROOT \"/resolve-slots.txt\"") != std::string::npos,
         "the switch file resolve-slots.txt in the title folder");
  Expect(cp.find("rs::ParseSlotSwitch(std::string_view(text, got), next);") != std::string::npos,
         "its parser");
  // IssueCopy: the switch read before the pass (at most once a second, the window closed at a
  // change), the pass (and its previous frame's passes), then at its first resolve of a frame the
  // key's slots (grant, the bytes granted, empty when lowered), then ChooseWrite and ChooseRead
  // over the slots in use.
  const size_t refresh = cp.find("fix233::Refresh(frame_current_, readback_slot_reserved_);");
  const size_t closes = cp.find("if (seconds >= 30.0 || fix233::switched) {", refresh);
  const size_t last = cp.find("rb.last_passes = rb.pass;", refresh);
  const size_t pass = cp.find("const uint32_t pass = ++rb.pass;", refresh);
  const size_t first = cp.find("if (pass == 1) {", pass);
  const size_t sized = cp.find("readback_slots::SlotsForFrame(", pass);
  const size_t reserved = cp.find("rb.slot_reserved += readback_slot_reserved_ - reserved_before;", pass);
  const size_t empty = cp.find("readback_slots::Empty(rb.valid_sizes, rb.passes, rb.frames);", pass);
  const size_t in_use = cp.find("rb.slots_in_use = in_use;", pass);
  const size_t write = cp.find("readback_slots::ChooseWrite(\n        rb.submissions, rb.valid_sizes, "
                               "rb.passes, rb.slots_in_use,", pass);
  const size_t read = cp.find("rb.passes, rb.frames,\n                                         "
                              "rb.slots_in_use,", pass);
  const size_t order[] = {refresh, closes, last, pass, first, sized, reserved, empty, in_use, write, read};
  bool ordered = true;
  for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
    if (order[i] == std::string::npos || (i && order[i] < order[i - 1])) ordered = false;
  }
  Expect(ordered,
         "IssueCopy: the switch and the window, the pass (and the previous frame's), the key's "
         "slots at its first resolve of a frame (SlotsForFrame, the bytes granted, Empty when "
         "lowered), then ChooseWrite and ChooseRead over rb.slots_in_use");
  Expect(cp.find("rb.slot_reserved = readback_slots::Reserved(") == std::string::npos,
         "the key's share is the bytes granted, not recomputed from its current size");
  if (sized != std::string::npos) {
    const std::string call = cp.substr(sized, 260);
    Expect(call.find("fix233::slots, rb.most_passes, slot_bytes, readback_slot_reserved_,") !=
                   std::string::npos &&
               call.find("readback_slots::kExtraBudget, rb.slot_limit, refused, rb.last_passes,") !=
                   std::string::npos &&
               call.find("rb.slots_in_use);") != std::string::npos,
           "SlotsForFrame gets the switch, the key's most and last passes, its buffer size, the "
           "budget and its slots in use");
  }
  if (empty != std::string::npos) {
    const std::string before = cp.substr(empty - 240, 240);
    Expect(before.find("if (readback_slots::Lowered(rb.slots_in_use, in_use)) {") != std::string::npos,
           "the slots are emptied only when lowered");
  }
  // After fix 91k/133's own copy: the late rule (a raised key whose earlier copy is not made yet
  // takes its own copy), then the reason, the fallback wait timed and counted by reason.
  const size_t own = cp.find("readback_own_batches_.Note(ReadbackSyncPoint());  // fix 133");
  const size_t late_rule = cp.find("readback_slots::LateTakesOwnCopy(rb.most_passes, rb.slots_in_use)");
  const size_t reason = cp.find("fix233::Reason fix233_reason = fix233::kNone;");
  const size_t classify = cp.find("readback_slots::MissReason(rb.most_passes, rb.slots_in_use)");
  const size_t timed = cp.find("const bool fix233_awaited = AwaitAllQueueOperationsCompletion();");
  const size_t counted = cp.find("++fix233::waits[fix233_reason];");
  Expect(own != std::string::npos && late_rule != std::string::npos && own < late_rule &&
             reason != std::string::npos && late_rule < reason &&
             classify != std::string::npos && reason < classify && timed != std::string::npos &&
             classify < timed && counted != std::string::npos && timed < counted,
         "IssueCopy: the late rule after the own copy, the reason, the fallback wait timed and "
         "counted by reason");
  if (late_rule != std::string::npos) {
    const std::string rule = cp.substr(late_rule - 200, 600);
    Expect(rule.find("!auto_readback && !read_cache_miss &&") != std::string::npos &&
               rule.find("rb.submissions[read_index] > GetCompletedSubmission() &&") != std::string::npos &&
               rule.find("rb.submissions[read_index] > completion_timeline_.UpdateAndGetCompletedSubmission()") !=
                   std::string::npos &&
               rule.find("read_cache_miss = true;") != std::string::npos,
           "the late rule: fast mode, an earlier copy not made yet (checked fresh): own copy");
  }
  Expect(cp.find("if (fix233_reason > fix233::kHit) ++fix233::queued;  // fix 233") !=
             std::string::npos,
         "fix 142i's queued own copies are counted");
  const size_t late_count = cp.find("if (fix233_reason == fix233::kHit) ++fix233::late;");
  Expect(late_count != std::string::npos && late_count > timed &&
             cp.find("NoteLateReadback", late_count) != std::string::npos &&
             cp.find("NoteLateReadback", late_count) - late_count < 200,
         "fix 59's late copies of hits are counted");
  Expect(cp.find("Resolve readback slots (fix 233): auto, a key gets one slot more") !=
                 std::string::npos &&
             cp.find("Resolve readback slots (fix 233): {} for every key") != std::string::npos &&
             cp.find("if (logged) switched = true;") != std::string::npos,
         "the switch is logged when it changes, and closes the window");
  Expect(cp.find("Resolve readback slots, last {:.0f} s (fix 233, {}{}): {} fast resolves") !=
                 std::string::npos &&
             cp.find("frame at {:.1f} frames/s") != std::string::npos &&
             cp.find("{} of them not made yet") != std::string::npos &&
             cp.find("took their own copy ") != std::string::npos &&
             cp.find("Resolve readback slots, last {:.0f} s (fix 233): {} keys over {} slots") !=
                 std::string::npos,
         "the 30 s lines (waits per second and ms per frame, late copies; keys over 4 slots, "
         "the budget)");
}

}  // namespace

int main() {
#if HAVE_FIX_233
  CheckSimulation();
  CheckBudget();
  CheckLiveSwitch();
  CheckLate();
  CheckParser();
  CheckTree();
#else
  {
    const std::string sources = Read("SOURCES.json");
    if (sources.find("\"tools/source-1.0.2/fixes/233-resolve-slots.patch\"") != std::string::npos) {
      std::printf("FAIL: SOURCES.json lists fix 233 as applied, but the tree has no "
                  "xenia/gpu/vulkan/resolve_slot_count.h\n");
      return 1;
    }
    std::printf("skip check-resolve-slots (fix 233 left out of this tree)\n");
    return 0;
  }
#endif
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok: resolve readback slots sized by a key's passes (fix 233)\n");
  return 0;
}
