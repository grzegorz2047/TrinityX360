// SPDX-License-Identifier: MIT
// Fix 299: resolve readback slots up to 32 a key (xenia/gpu/vulkan/resolve_slot_count.h, was 8 by
// fix 233), ChooseWrite's kept array to match (readback_slots.h, was 16), "max N" in
// resolve-slots.txt ("auto" under a lower cap: "max 8" is fix 233), and each key's use in the 30 s
// line. Halo 4 at 1x resolves 02B22000/36864 up to 22 times a frame and 03B12000/49152 8 times;
// with 8 slots both missed every time (research/halo4/test1x.log: 94% of the resolve waits "slots
// short"). Checked here, driving the real headers through IssueCopy's order (the pass, the slots at
// a key's first resolve of a frame, ChooseWrite, ChooseRead, the stamp):
//  (a) the constants;
//  (b) ChooseWrite above 16 slots: an unused slot past 16 is taken, a superseded copy past 16 is
//      overwritten before any kept one (the old kept[16] could not);
//  (c) Halo 4's two keys interleaved: from the third frame no resolve waits for slots, 23 and 9
//      slots, the bytes reserved; with "max 8" (fix 233) every resolve is short, as on the console;
//      passes that vary (22 and 6 a frame): no miss, the passes the previous frame lacked hit
//      older copies (counted, the newest of their pass);
//  (d) 1 to 31 passes a frame: passes + 1 slots, no miss from the third frame; 32: not raised;
//  (e) the budget: The Sims 3's 11-pass keys now raised (12 slots), the 32 MiB kept, first come
//      first served (a later small key still fits after a refused big one);
//  (f) the GPU running late (fix 233's rule): every resolve's data delivered, at most one wait a
//      frame, none when the GPU keeps up;
//  (g) the parser ("max N", "auto" resets the cap, the last word decides) and Wanted under "max 8"
//      equal to fix 233's formula for every input;
//  (h) the per-key item of the 30 s line, the listed keys and their order;
//  (i) the tree: readback_slots.h's kept[kChooseMax], ReadbackBuffer's use and previous frame,
//      IssueCopy's per-key counts, the reset and the line, the cap in the switch's line.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 299, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xenia/gpu/vulkan/resolve_slot_count.h")
#include "xenia/gpu/vulkan/resolve_slot_count.h"
#endif
#if defined(XBOX360PS5_FIX299_RESOLVE_SLOTS_32)
#define HAVE_FIX299 1
#else
#define HAVE_FIX299 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  std::string out;
  for (char c : s.str())
    if (c != '\r') out += c;
  return out;
}
bool Has(const std::string& text, const std::string& what) {
  return text.find(what) != std::string::npos;
}

#if HAVE_FIX299
namespace rs = xe::gpu::vulkan::readback_slots;
constexpr uint32_t kLength = 36864;
constexpr uint64_t kSlotBytes = 256 << 10;  // AlignReadbackBufferSize's least

struct Key {
  uint64_t submissions[rs::kMaxCount] = {};
  uint32_t valid[rs::kMaxCount] = {};
  uint32_t passes[rs::kMaxCount] = {};
  uint64_t frames[rs::kMaxCount] = {};
  uint64_t pass_frame = 0, previous_pass_frame = 0;
  uint32_t pass = 0, most_passes = 1, last_passes = 0;
  uint32_t limit = rs::kCount, in_use = rs::kCount, max_in_use = 0;
  uint64_t slot_bytes = kSlotBytes, slot_reserved = 0;
  bool refused = false;
  uint64_t newest_of_pass[rs::kMaxCount + 8] = {};  // the harness's record: frame of the newest copy
};
struct Stats {
  uint32_t resolves = 0, hits = 0, misses = 0, slots_short = 0, older = 0, wrong = 0;
};

// One resolve, as IssueCopy makes it (fast mode, every copy made in time).
void Resolve(Key& k, uint64_t frame, uint64_t& submission, const rs::SlotSwitch& sw,
             uint64_t& reserved, bool counted, Stats& st) {
  if (k.pass_frame != frame) {
    k.previous_pass_frame = k.pass_frame;
    k.pass_frame = frame;
    k.last_passes = k.pass;
    k.pass = 0;
  }
  const uint32_t pass = ++k.pass;
  if (pass > k.most_passes) k.most_passes = pass;
  if (pass == 1) {
    bool refused = false;
    const uint64_t before = reserved;
    const uint32_t in_use = rs::SlotsForFrame(sw, k.most_passes, k.slot_bytes, reserved,
                                              rs::kExtraBudget, k.limit, refused, k.last_passes,
                                              k.in_use);
    k.slot_reserved += reserved - before;
    k.refused = k.refused || refused;
    if (rs::Lowered(k.in_use, in_use)) rs::Empty(k.valid, k.passes, k.frames);
    k.in_use = in_use;
    k.max_in_use = std::max(k.max_in_use, in_use);
  }
  const uint32_t w = rs::ChooseWrite(k.submissions, k.valid, k.passes, k.in_use, kLength);
  const int r = rs::ChooseRead(k.submissions, k.valid, k.passes, k.frames, k.in_use, int(w),
                               kLength, pass, frame, submission, false);
  if (counted) {
    ++st.resolves;
    if (r < 0) {
      ++st.misses;
      st.slots_short += rs::MissReason(k.most_passes, k.in_use) == rs::Miss::kSlotsShort;
    } else {
      ++st.hits;
      if (k.frames[r] < k.previous_pass_frame) ++st.older;
      if (k.passes[r] != pass || pass >= rs::kMaxCount + 8 ||
          k.frames[r] != k.newest_of_pass[pass])
        ++st.wrong;  // never another pass's copy, never an older one than the newest
    }
  }
  k.submissions[w] = ++submission;
  k.valid[w] = kLength;
  k.passes[w] = pass;
  k.frames[w] = frame;
  if (pass < rs::kMaxCount + 8) k.newest_of_pass[pass] = frame;
}

// (a)
void CheckConstants() {
  Expect(rs::kMaxCount == 32 && rs::kLegacyMaxCount == 8 && rs::kChooseMax >= rs::kMaxCount &&
             rs::kExtraBudget == (uint64_t(32) << 20),
         "(a) 32 slots a key at most, fix 233's 8 kept for \"max 8\", the 32 MiB budget");
}

// (b)
void CheckChooseWrite() {
  uint64_t sub[32] = {};
  uint32_t valid[32] = {}, pass[32] = {};
  for (uint32_t i = 0; i < 16; ++i) {
    sub[i] = 100 + i;
    valid[i] = kLength;
    pass[i] = i + 1;
  }
  Expect(rs::ChooseWrite(sub, valid, pass, 20, kLength) == 16,
         "(b) 20 slots, 16 kept copies: the unused slot 16 is written");
  for (uint32_t i = 0; i < 32; ++i) {
    sub[i] = 200 + i;
    valid[i] = kLength;
    pass[i] = i + 1;
  }
  pass[30] = 1;  // an older copy of pass 1 than slot 0's ...
  sub[30] = 150;  // ... and the oldest of all
  sub[0] = 260;
  Expect(rs::ChooseWrite(sub, valid, pass, 32, kLength) == 30,
         "(b) 32 slots: the superseded copy at 30 is overwritten, no kept one");
}

// Halo 4's keys interleaved as its frame draws them: 02B22000/36864 `a` passes, 03B12000/49152
// `b` passes. Returns the stats from frame `warm` + 1.
Stats Halo(const rs::SlotSwitch& sw, const std::vector<uint32_t>& a_pattern, uint32_t b,
           uint64_t frames, uint64_t warm, Key* ka_out = nullptr, Key* kb_out = nullptr,
           uint64_t* reserved_out = nullptr) {
  Key ka, kb;
  uint64_t submission = 0, reserved = 0;
  Stats st;
  for (uint64_t f = 1; f <= frames; ++f) {
    const uint32_t a = a_pattern[f % a_pattern.size()];
    for (uint32_t p = 1; p <= std::max(a, b); ++p) {
      if (p <= a) Resolve(ka, f, submission, sw, reserved, f > warm, st);
      if (p <= b) Resolve(kb, f, submission, sw, reserved, f > warm, st);
    }
  }
  if (ka_out) *ka_out = ka;
  if (kb_out) *kb_out = kb;
  if (reserved_out) *reserved_out = reserved;
  return st;
}

// (c)
void CheckHalo() {
  const rs::SlotSwitch automatic;
  rs::SlotSwitch max8;
  max8.cap = rs::kLegacyMaxCount;
  Key ka, kb;
  uint64_t reserved = 0;
  const Stats now = Halo(automatic, {22}, 8, 300, 2, &ka, &kb, &reserved);
  std::printf("Halo 4's keys (22 and 8 passes), 298 frames: auto %u of %u miss, slots %u and %u, "
              "%llu KiB reserved\n",
              now.misses, now.resolves, ka.max_in_use, kb.max_in_use,
              (unsigned long long)(reserved >> 10));
  Expect(now.misses == 0 && now.hits == now.resolves && now.resolves == 298 * 30,
         "(c) auto: from the third frame no resolve of Halo 4's keys waits");
  Expect(ka.max_in_use == 23 && kb.max_in_use == 9, "(c) 23 and 9 slots");
  Expect(reserved == (19 + 5) * kSlotBytes && ka.slot_reserved + kb.slot_reserved == reserved,
         "(c) 24 extra slots of 256 KiB reserved");
  Expect(now.wrong == 0 && now.older == 0, "(c) every hit the previous frame's copy of its pass");
  const Stats old = Halo(max8, {22}, 8, 300, 2);
  Expect(old.misses == old.resolves && old.slots_short == old.resolves,
         "(c) \"max 8\" (fix 233): every resolve short, as on the console");
  // Varying passes: 22 and 6 a frame. Passes 7-22 of a 22-pass frame hit the copy of the last
  // 22-pass frame (two frames back): the newest of their pass, counted older.
  Key kv;
  const Stats vary = Halo(automatic, {22, 6}, 8, 300, 4, &kv);
  std::printf("varying 22/6 passes: %u of %u miss, %u older hits\n", vary.misses, vary.resolves,
              vary.older);
  Expect(vary.misses == 0 && vary.wrong == 0, "(c) varying passes: no miss, newest of each pass");
  Expect(vary.older == 148 * 16, "(c) varying passes: 16 older hits in each 22-pass frame");
  const Stats vary8 = Halo(max8, {22, 6}, 8, 300, 4);
  Expect(vary8.misses > vary8.resolves / 2, "(c) varying passes under \"max 8\": most miss");
}

// (d)
void CheckPasses() {
  const rs::SlotSwitch automatic;
  for (uint32_t p = 1; p <= 32; ++p) {
    Key k;
    uint64_t submission = 0, reserved = 0;
    Stats st;
    for (uint64_t f = 1; f <= 60; ++f)
      for (uint32_t i = 1; i <= p; ++i) Resolve(k, f, submission, automatic, reserved, f > 2, st);
    if (p < 32) {
      Expect(st.misses == 0 && k.max_in_use == std::max<uint32_t>(4, p + 1),
             "(d) " + std::to_string(p) + " passes: passes + 1 slots, no miss from the third frame");
    } else {
      Expect(k.max_in_use == rs::kCount && st.misses == st.resolves,
             "(d) 32 passes a frame: not raised (as many as the cap could not help)");
    }
  }
}

// (e)
void CheckBudget() {
  const rs::SlotSwitch automatic;
  {
    Key a, b, c;
    a.slot_bytes = b.slot_bytes = 1 << 20;
    c.slot_bytes = 983040;
    uint64_t submission = 0, reserved = 0;
    Stats s;
    for (uint64_t f = 1; f <= 40; ++f)
      for (uint32_t p = 1; p <= 11; ++p) {
        Resolve(a, f, submission, automatic, reserved, f > 2, s);
        Resolve(b, f, submission, automatic, reserved, f > 2, s);
        if (p <= 7) Resolve(c, f, submission, automatic, reserved, f > 2, s);
      }
    Expect(a.max_in_use == 12 && b.max_in_use == 12 && c.max_in_use == 8 && s.misses == 0,
           "(e) The Sims 3: the 11-pass keys get 12 slots, the 7-pass one 8, none miss");
    Expect(reserved == 2 * 8 * (uint64_t(1) << 20) + 4 * 983040 && reserved <= rs::kExtraBudget,
           "(e) 2 x 8 MiB + 4 x 960 KiB reserved, in the budget");
  }
  {
    // Two 1 MiB keys of 20 passes: the first takes 17 MiB, the second does not fit (all or
    // nothing) and is counted; a later 7-pass key of 960 KiB still fits.
    Key a, b, c;
    a.slot_bytes = b.slot_bytes = 1 << 20;
    c.slot_bytes = 983040;
    uint64_t submission = 0, reserved = 0;
    Stats s;
    for (uint64_t f = 1; f <= 20; ++f)
      for (uint32_t p = 1; p <= 20; ++p) {
        Resolve(a, f, submission, automatic, reserved, false, s);
        Resolve(b, f, submission, automatic, reserved, false, s);
      }
    for (uint64_t f = 21; f <= 30; ++f)
      for (uint32_t p = 1; p <= 7; ++p) Resolve(c, f, submission, automatic, reserved, false, s);
    Expect(a.max_in_use == 21 && !a.refused && b.max_in_use == 4 && b.refused,
           "(e) first come first served: the second big key refused, all or nothing");
    Expect(c.max_in_use == 8 && reserved == 17 * (uint64_t(1) << 20) + 4 * 983040,
           "(e) a later small key still fits");
  }
}

// (f) fix 233's late rule with the GPU `lag` frames behind (as check-resolve-slots.cpp's RunLag).
void CheckLate() {
  const rs::SlotSwitch automatic;
  for (uint32_t lag = 0; lag <= 2; ++lag) {
    Key k;
    uint64_t submission = 0, reserved = 0, completed = 0;
    const uint32_t passes = 22;
    std::vector<uint64_t> frame_end(121, 0);
    uint32_t resolves = 0, delivered = 0, waits = 0;
    for (uint64_t f = 1; f <= 120; ++f) {
      if (f > 1 + lag) completed = std::max(completed, frame_end[f - 1 - lag]);
      for (uint32_t i = 1; i <= passes; ++i) {
        if (k.pass_frame != f) {
          k.pass_frame = f;
          k.last_passes = k.pass;
          k.pass = 0;
        }
        const uint32_t pass = ++k.pass;
        if (pass > k.most_passes) k.most_passes = pass;
        if (pass == 1) {
          bool refused = false;
          k.in_use = rs::SlotsForFrame(automatic, k.most_passes, k.slot_bytes, reserved,
                                       rs::kExtraBudget, k.limit, refused, k.last_passes, k.in_use);
        }
        const uint32_t w = rs::ChooseWrite(k.submissions, k.valid, k.passes, k.in_use, kLength);
        const int r = rs::ChooseRead(k.submissions, k.valid, k.passes, k.frames, k.in_use, int(w),
                                     kLength, pass, f, completed, false);
        const bool own = r < 0 || (rs::LateTakesOwnCopy(k.most_passes, k.in_use) &&
                                   k.submissions[r] > completed);
        const bool counted = f > 3;
        k.submissions[w] = ++submission;
        k.valid[w] = kLength;
        k.passes[w] = pass;
        k.frames[w] = f;
        if (counted) ++resolves;
        if (own) {
          completed = submission;
          if (counted) ++waits, ++delivered;
        } else if (k.submissions[r] <= completed && counted) {
          ++delivered;
        }
      }
      frame_end[f] = submission;
    }
    const std::string what = " (22 passes, " + std::to_string(lag) + " frames behind)";
    Expect(delivered == resolves, "(f) every resolve's data reaches the guest" + what);
    Expect(waits <= resolves / passes, "(f) at most one wait a frame" + what);
    if (!lag) Expect(waits == 0, "(f) the GPU in time: no wait" + what);
  }
}

// (g)
void CheckParser() {
  auto parse = [](const char* text, rs::SlotSwitch start, int* bad = nullptr) {
    const int n = rs::ParseSlotSwitch(text, start);
    if (bad) *bad = n;
    return start;
  };
  const rs::SlotSwitch def;
  int bad = 0;
  Expect(def.automatic && def.cap == rs::kMaxCount, "(g) auto, at most 32, by default");
  rs::SlotSwitch s = parse("max 8\n", def, &bad);
  Expect(s.automatic && s.cap == 8 && bad == 0, "(g) \"max 8\"");
  Expect(parse("auto max 8", def).cap == 8 && parse("max 8 auto", def).cap == rs::kMaxCount,
         "(g) the last word decides; \"auto\" resets the cap");
  Expect(parse("MAX 99", def).cap == rs::kMaxCount && parse("max 2", def).cap == rs::kCount,
         "(g) the cap clamped to 4..32, case does not matter");
  s = parse("max 8\n12", def);
  Expect(!s.automatic && s.fixed == 12, "(g) a number after \"max N\" is every key's slots");
  rs::SlotSwitch fixed6;
  fixed6.automatic = false;
  fixed6.fixed = 6;
  s = parse("6 max 10", def);
  Expect(s.automatic && s.cap == 10, "(g) \"max N\" is auto again");
  Expect(parse("max", fixed6, &bad) == fixed6 && bad == 1, "(g) \"max\" alone: not understood");
  Expect(parse("max x", fixed6, &bad) == fixed6 && bad == 2, "(g) \"max\" and a word: two");
  Expect(parse("max # 8", fixed6, &bad) == fixed6 && bad == 1, "(g) a comment is not its number");
  Expect(parse("max 8", def) != def && parse("max 32", def) == def, "(g) equality with the cap");
  rs::SlotSwitch a = def, b = def;
  a.fixed = 7;
  Expect(a == b, "(g) auto ignores the fixed number");
  rs::SlotSwitch max8;
  max8.cap = 8;
  bool same = true;
  for (uint32_t most = 1; most <= 40; ++most)
    for (uint32_t last = 0; last <= 40; ++last)
      for (uint32_t in_use = 4; in_use <= rs::kMaxCount; ++in_use) {
        const uint32_t fix233 = last >= 8 ? std::clamp<uint32_t>(in_use, 4, 8)
                                          : std::clamp<uint32_t>(most + 1, 4, 8);
        same = same && rs::Wanted(max8, most, last, in_use) == fix233;
      }
  Expect(same, "(g) Wanted under \"max 8\" is fix 233's for every input, slots in use to 32");
  Expect(rs::Wanted(max8, 22, 22, 23) == 8 && rs::Wanted(max8, 8, 8, 9) == 8,
         "(g) switched to \"max 8\" while running: a key auto raised past 8 drops to 8");
  Expect(rs::Wanted(def, 22, 22, 4) == 23 && rs::Wanted(def, 40, 32, 9) == 9 &&
             rs::Wanted(def, 40, 31, 9) == 32,
         "(g) Wanted under auto: passes + 1 up to 32; a frame of 32 or more keeps the slots");
}

// (h)
void CheckItem() {
  rs::KeyUse u;
  u.hits = 590;
  u.older = 3;
  u.slots_short = 1;
  u.first = 4;
  u.own = 26;
  u.late_own = 2;
  const std::string item = rs::KeyItem(0x02B22000, 36864, 23, 22, 21, false, u);
  Expect(item == "02B22000/36864 23 slots (22 passes, last 21): 590 hits (3 older), 1 short, 4 "
                 "first, 26 own, 2 late own",
         "(h) the key's item: " + item);
  Expect(Has(rs::KeyItem(0x0BA83000, 1048576, 4, 11, 11, true, u), "(11 passes, last 11, budget)"),
         "(h) a key its raise did not fit");
  rs::KeyUse none, short1;
  short1.slots_short = 1;
  Expect(!rs::Listed(4, none) && rs::Listed(5, none) && rs::Listed(4, short1),
         "(h) listed: over 4 slots, or short in the window");
  Expect(rs::ListedBefore(4, short1, 23, none) && !rs::ListedBefore(5, none, 23, none) &&
             rs::ListedBefore(23, none, 5, none),
         "(h) the most short first, then the most slots");
  rs::KeyUse big;
  big.hits = big.older = big.slots_short = big.first = big.own = big.late_own = 4294967295u;
  Expect(rs::KeyItem(0xFFFFFFFF, 4294967295u, 32, 4294967295u, 4294967295u, true, big).size() < 200,
         "(h) the largest item fits its buffer");
}

// (i)
void CheckTree() {
  const std::string slots = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/readback_slots.h");
  Expect(Has(slots, "bool kept[kChooseMax] = {};") && !Has(slots, "kept[16]") &&
             !Has(slots, "i < 16"),
         "(i) ChooseWrite keeps kChooseMax, no limit of 16 left");
  const std::string h =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(Has(h, "    readback_slots::KeyUse use;\n    uint64_t previous_pass_frame = 0;\n  };"),
         "(i) ReadbackBuffer keeps the key's use and its previous frame with resolves");
  const std::string cp =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(Has(cp, "      rb.previous_pass_frame = rb.pass_frame;  // fix 299: for the hits older "
                 "than it\n      rb.pass_frame = frame_current_;"),
         "(i) the previous frame with resolves kept before the frame changes");
  const size_t counted = cp.find("      ++fix233::counts[fix233_reason];\n      switch (fix233_reason) "
                                 "{  // fix 299: per key, for the 30 s line");
  Expect(counted != std::string::npos, "(i) the key's use counted right after fix 233's count");
  if (counted != std::string::npos) {
    const std::string sw = cp.substr(counted, 700);
    Expect(Has(sw, "case fix233::kHit:\n          ++rb.use.hits;\n          if (rb.frames[read_index] "
                   "< rb.previous_pass_frame) ++rb.use.older;") &&
               Has(sw, "++rb.use.slots_short;") && Has(sw, "++rb.use.own;") &&
               Has(sw, "++rb.use.late_own;") && Has(sw, "++rb.use.first;"),
           "(i) each reason counted for the key, the older hits by their frame");
  }
  Expect(Has(cp, "if (readback_slots::Listed(buffer.slots_in_use, buffer.use)) listed.push_back(key);") &&
             Has(cp, "return readback_slots::ListedBefore(x.slots_in_use, x.use, y.slots_in_use, y.use);") &&
             Has(cp, "grown_keys += readback_slots::KeyItem(\n"
                     "              uint32_t(listed[n] >> 32), uint32_t(listed[n]), buffer.slots_in_use,\n"
                     "              buffer.most_passes, buffer.last_passes, buffer.slots_refused, "
                     "buffer.use);"),
         "(i) the 30 s line lists the keys with their use, in order");
  const size_t reset =
      cp.find("for (auto& [key, buffer] : readback_buffers_) buffer.use = readback_slots::KeyUse();");
  const size_t sum = cp.find("          short_in_all += buffer.use.slots_short;\n");
  const size_t more =
      cp.find("if (listed.size() > 8) grown_keys += \"; \" + std::to_string(listed.size() - 8) + \" more\";");
  const size_t line = cp.find("at most {} slots a key; {} keys over {} slots or short in the window ({}), {} "
                              "\"\n               \"slots short in the keys held (fix 299)\"");
  Expect(sum != std::string::npos && more != std::string::npos && reset != std::string::npos &&
             line != std::string::npos && sum < more && more < reset && reset < line,
         "(i) each key's use summed and listed, then reset with the window, then the line");
  Expect(Has(cp, "               f::window_slots.automatic ? f::window_slots.cap : f::window_slots.fixed,\n"
                 "               listed.size(), readback_slots::kCount, grown_keys.empty() ? \"none\" : "
                 "grown_keys,\n               short_in_all);"),
         "(i) the line's cap, listed count, list and short sum in order");
  Expect(Has(cp, "rs::kCount, next.cap,") && Has(cp, "\"auto, max \" + std::to_string(f::window_slots.cap)"),
         "(i) the switch's line and the window's setting show the cap");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX299
  CheckConstants();
  CheckChooseWrite();
  CheckHalo();
  CheckPasses();
  CheckBudget();
  CheckLate();
  CheckParser();
  CheckItem();
  CheckTree();
  if (failures) {
    std::printf("check-resolve-slots-32: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: resolve readback slots up to 32 a key (fix 299)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("299-resolve-slots-32") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 299 but resolve_slot_count.h has no 32-slot cap\n");
    return 1;
  }
  std::printf("check-resolve-slots-32: fix 299 left out, nothing to check\n");
  return 0;
#endif
}
