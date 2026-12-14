// SPDX-License-Identifier: MIT
// Fix 235 (xbox360ps5/memexport_batch.hpp): learned memory exports batched per sync period,
// switched by memexport-batch.txt (off by default).
//  (a) the switch file's words: absent or empty = off, CRLF, comments, junk counted, clamps;
//  (b) the period's pieces: only bytes not pending yet get a "before" copy, disjoint, sorted,
//      aligned offsets; overlap tests; caps;
//  (c) MergeExports is today's memexport_merge::ApplyExports bit for bit (through fix 234's
//      ApplyExportsFast); CPU-wins only in dirty units (MergePiece), byte by byte against the
//      unit's snapshot (a CPU byte store into a dword the GPU changed keeps the GPU's other
//      bytes); the CPU's bytes inside exported bytes are found per dirty unit (touchy ranges);
//  (d) the equivalence replay: today's per-export merges against the batched model (hazard
//      closes at the next draw, hold-back of pending units, dirty units invalidated after the
//      close) on random memory, exports and CPU writes of 1, 2 and 4 bytes, guest memory and the
//      GPU copy compared after the next upload; the ABA residual (a CPU store of exactly a byte's
//      snapshot value) is counted apart, and byte stores into dwords the GPU changed must occur;
//  (e) the touchy rule (inside the exported bytes, not a header sharing the unit);
//  (f) ShippingLabel; the kick and the age cap; the latch trips once;
//  (g) verify's replay equals sequential ApplyExports;
//  (h) the assembled tree: every hook before its access (scratch registers before the register
//      file holds the value), the resolve's close before Resolve() records it and a submission
//      begun after any later close, the pre-flight before the submission loop, the kick guard,
//      the hold-back before fix 48's NoteUpload, the invalidation callback's dirty bits, the
//      snapshot room reserved before units become pending, fix 234's merge and stores, the
//      switch file, today's synchronous path kept.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_batch.hpp")
#include "xbox360ps5/memexport_batch.hpp"
#include "xenia/gpu/memexport_merge.h"
#define HAVE_FIX235 1
#endif

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

#if HAVE_FIX235
namespace mb = xbox360ps5::memexport_batch;

mb::Settings P(const char* text) { return mb::Parse(text, std::strlen(text)); }

void CheckParse() {
  const mb::Settings d = P("");
  Expect(!d.on && d.kick == 16 && d.kick_us == 500 && d.max_kib == 8192 &&
             d.max_exports == 256 && d.max_age_ms == 0 && d.ring_part && !d.zpd &&
             d.verify == 0 && d.not_understood == 0,
         "(a) empty file: the defaults, off");
  Expect(!mb::Settings().on, "(a) off by default");
  Expect(P("on").on && P("1").on && !P("on off").on && !P("0").on, "(a) on/off words");
  const mb::Settings s = P("on\r\nkick 4 # comment kick 99\r\nkick-us 9999\r\nmax-kib 1\r\n"
                           "max-exports 9000\r\nmax-age-ms 7\r\nring-part off\r\nzpd on\r\n"
                           "verify 8\r\nprobe reads on\r\nkick x\r\n");
  Expect(s.on && s.kick == 4 && s.kick_us == 5000 && s.max_kib == 512 &&
             s.max_exports == 4096 && s.max_age_ms == 7 && !s.ring_part && s.zpd &&
             s.verify == 8,
         "(a) CRLF, comments, clamps");
  // "probe", "reads", "on"(consumed as on) -> probe, reads unknown; "kick x" -> 1 unknown
  // (x is then read as an unknown word too).
  Expect(s.not_understood == 4, "(a) junk and test-only words are not understood (" +
                                    std::to_string(s.not_understood) + ")");
  Expect(P("kick 0").kick == 0 && P("kick 300").kick == 256, "(a) kick range");
  Expect(P("on") != P("off") && P("on") == P("on # x"), "(a) settings compare");
  Expect(mb::Describe(P("on"), "f", 1.0, false).find("kick every 16 exports") != std::string::npos,
         "(a) the switch line");
  Expect(mb::Describe(P(""), "f", 1.0, false).find(": off") != std::string::npos,
         "(a) the off line");
  Expect(mb::AlwaysCloses(mb::kCpWrite, d) && mb::AlwaysCloses(mb::kIdle, d) &&
             mb::AlwaysCloses(mb::kGuestWait, d) && mb::AlwaysCloses(mb::kInterrupt, d) &&
             mb::AlwaysCloses(mb::kRingPart, d) && !mb::AlwaysCloses(mb::kZpd, d) &&
             !mb::AlwaysCloses(mb::kCpRead, d) && !mb::AlwaysCloses(mb::kResolve, d),
         "(a) default close kinds (ZPD no, reads by overlap)");
  Expect(!mb::AlwaysCloses(mb::kRingPart, P("ring-part off")) &&
             mb::AlwaysCloses(mb::kIdle, P("ring-part off")) &&
             mb::AlwaysCloses(mb::kZpd, P("zpd on")),
         "(a) ring-part off keeps the idle close; zpd on");
}

void CheckBatch() {
  mb::Batch b;
  std::vector<mb::Piece> fresh;
  const mb::Range r1{0x1000, 0x100};
  b.Add(&r1, 1, 5, &fresh);
  Expect(fresh.size() == 1 && fresh[0].start == 0x1000 && fresh[0].length == 0x100 &&
             fresh[0].offset == 0,
         "(b) first piece");
  fresh.clear();
  b.Add(&r1, 1, 6, &fresh);
  Expect(fresh.empty() && b.exports() == 2 && b.bytes() == 0x100, "(b) pending bytes copy nothing");
  const mb::Range r2{0x1080, 0x100};  // overlaps the tail
  fresh.clear();
  b.Add(&r2, 1, 7, &fresh);
  Expect(fresh.size() == 1 && fresh[0].start == 0x1100 && fresh[0].length == 0x80 &&
             fresh[0].offset == 0x100,
         "(b) only the new part");
  const mb::Range r3{0x0F00, 0x400};  // covers everything and more, both sides
  fresh.clear();
  b.Add(&r3, 1, 8, &fresh);
  Expect(fresh.size() == 2 && fresh[0].start == 0x0F00 && fresh[0].length == 0x100 &&
             fresh[1].start == 0x1180 && fresh[1].length == 0x180,
         "(b) nested and both sides");
  Expect(b.bytes() == 0x400 && b.first_ns() == 5, "(b) union bytes, first export time");
  uint32_t prev_end = 0;
  bool sorted = true, aligned = true;
  for (const mb::Piece& p : b.pieces()) {
    sorted = sorted && p.start >= prev_end;
    prev_end = p.start + p.length;
    aligned = aligned && (p.offset % mb::Batch::kAlign) == 0;
  }
  Expect(sorted && aligned, "(b) disjoint, sorted, aligned");
  // Offsets do not overlap.
  bool disjoint_offsets = true;
  for (size_t i = 0; i < b.pieces().size(); ++i)
    for (size_t j = i + 1; j < b.pieces().size(); ++j) {
      const mb::Piece& a = b.pieces()[i];
      const mb::Piece& c = b.pieces()[j];
      disjoint_offsets = disjoint_offsets && (a.offset + a.length <= c.offset ||
                                              c.offset + c.length <= a.offset);
    }
  Expect(disjoint_offsets, "(b) offsets disjoint");
  Expect(b.Overlaps(0x0F00, 1) && b.Overlaps(0x12FF, 1) && !b.Overlaps(0x1300, 4) &&
             !b.Overlaps(0x0E00, 0x100) && b.Overlaps(0x0E00, 0x101) && !b.Overlaps(0x1000, 0),
         "(b) overlap");
  const mb::Range big{0x100000, 0x10000};
  Expect(b.WouldExceed(&big, 1, 0x10000, 256) && !b.WouldExceed(&big, 1, 0x20000, 256),
         "(b) size cap");
  Expect(b.WouldExceed(&r1, 1, 0x20000, 4) && !b.WouldExceed(&r1, 1, 0x20000, 5),
         "(b) export cap");
  b.Reset();
  Expect(b.empty() && b.used() == 0 && b.exports() == 0, "(b) reset");
}

void CheckMerge() {
  std::mt19937 rng(235);
  for (int round = 0; round < 2000; ++round) {
    const size_t size = 4 + rng() % 300;
    std::vector<uint8_t> before(size), after(size), guest(size);
    for (size_t i = 0; i < size; ++i) {
      before[i] = uint8_t(rng() % 4);
      after[i] = rng() % 3 ? before[i] : uint8_t(rng() % 4);
      guest[i] = rng() % 4 ? before[i] : uint8_t(rng() % 4);
    }
    std::vector<uint8_t> g1 = guest, g2 = guest;
    const auto merged = xbox360ps5::memexport_merge::ApplyExports(g1.data(), before.data(),
                                                                  after.data(), size);
    mb::MergeCounts counts;
    mb::MergeExports(g2.data(), before.data(), after.data(), size, counts);
    if (g1 != g2 || merged.written != counts.written || merged.differed != counts.differed) {
      Expect(false, "(c) MergeExports == ApplyExports");
      break;
    }
    // Keep-CPU, byte by byte: in a dword the GPU changed, a byte the CPU changed since the
    // snapshot stays, every other byte takes the GPU's value; other dwords stay as they are.
    std::vector<uint8_t> snapshot(size);
    for (size_t i = 0; i < size; ++i) snapshot[i] = rng() % 3 ? guest[i] : uint8_t(rng() % 4);
    std::vector<uint8_t> g3 = guest;
    mb::MergeCounts kc;
    mb::MergeKeepCpu(g3.data(), snapshot.data(), before.data(), after.data(), size, 0x5000, kc);
    bool ok = true;
    size_t at = 0;
    uint64_t cpu_bytes = 0;
    uint32_t first_cpu = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
      if (guest[i] != snapshot[i]) {
        ++cpu_bytes;
        if (first_cpu == UINT32_MAX) first_cpu = 0x5000 + uint32_t(i);
      }
    }
    for (; at + 4 <= size; at += 4) {
      const bool changed = std::memcmp(&before[at], &after[at], 4) != 0;
      for (size_t b = at; b < at + 4; ++b) {
        const bool cpu = guest[b] != snapshot[b];
        ok = ok && g3[b] == (changed && !cpu ? after[b] : guest[b]);
      }
    }
    for (; at < size; ++at) {
      const bool changed = before[at] != after[at];
      const bool cpu = guest[at] != snapshot[at];
      ok = ok && g3[at] == (changed && !cpu ? after[at] : guest[at]);
    }
    ok = ok && kc.cpu_bytes == cpu_bytes &&
         (cpu_bytes ? kc.cpu_at_count == 1 && kc.cpu_at[0] == first_cpu : kc.cpu_at_count == 0);
    if (!ok) {
      Expect(false, "(c) MergeKeepCpu, byte by byte");
      break;
    }
    // Without a snapshot, "before" stands in for it (and it is counted).
    std::vector<uint8_t> g4 = guest, g5 = guest;
    mb::MergeCounts c4, c5;
    mb::MergeKeepCpu(g4.data(), nullptr, before.data(), after.data(), size, 0, c4);
    mb::MergeKeepCpu(g5.data(), before.data(), before.data(), after.data(), size, 0, c5);
    if (g4 != g5 || c4.no_snapshot != 1 || c5.no_snapshot != 0) {
      Expect(false, "(c) MergeKeepCpu without a snapshot");
      break;
    }
  }
  {
    // Today: the export's merge stores the whole dword 11223344 -> AABBCCDD, then the CPU stores
    // one byte (EE at +1). Batched: the CPU's byte store came first; the close must leave
    // AA EE CC DD, not the CPU's whole old dword (the dword-wide rule kept 11 EE 33 44).
    const uint8_t before[4] = {0x11, 0x22, 0x33, 0x44}, after[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    const uint8_t snapshot[4] = {0x11, 0x22, 0x33, 0x44};
    uint8_t guest[4] = {0x11, 0xEE, 0x33, 0x44};
    mb::MergeCounts c;
    mb::MergeKeepCpu(guest, snapshot, before, after, 4, 0x100, c);
    Expect(guest[0] == 0xAA && guest[1] == 0xEE && guest[2] == 0xCC && guest[3] == 0xDD &&
               c.kept_cpu == 1 && c.written == 1 && c.cpu_bytes == 1 && c.cpu_at_count == 1 &&
               c.cpu_at[0] == 0x101,
           "(c) a CPU byte store keeps the GPU's other bytes of the dword");
  }
  {
    // Long buffers: whole equal 64-byte blocks are skipped, the result is unchanged.
    std::vector<uint8_t> before(4096, 7), after(4096, 7), guest(4096, 7), snapshot(4096, 7);
    after[100] = 1;
    after[4000] = 2;
    guest[101] = 9;   // CPU byte next to the GPU's change
    guest[2048] = 5;  // CPU byte in an unchanged block
    mb::MergeCounts c;
    mb::MergeKeepCpu(guest.data(), snapshot.data(), before.data(), after.data(), 4096, 0, c);
    Expect(guest[100] == 1 && guest[101] == 9 && guest[2048] == 5 && guest[4000] == 2 &&
               c.cpu_bytes == 2 && c.cpu_at_count == 1 && c.cpu_at[0] == 101,
           "(c) MergeKeepCpu over skipped blocks");
  }
  // MergePiece: dirty units keep the CPU's writes, clean ones are today's.
  std::vector<uint8_t> before(256, 0), after(256, 0), guest(256, 0), snap(64, 0);
  for (int i = 0; i < 256; i += 4) after[i] = 1;    // GPU changed every dword
  guest[0] = 9;                                      // CPU wrote unit 0's first dword
  guest[128] = 9;                                    // and unit 2's (64-byte units below)
  mb::MergeCounts counts;
  mb::MergePiece(guest.data(), before.data(), after.data(), 0x1000, 256, 6,
                 [&](uint32_t unit) {
                   mb::UnitState u;
                   u.dirty = unit == (0x1000 >> 6);
                   u.snapshot = u.dirty ? snap.data() : nullptr;
                   return u;
                 },
                 counts);
  Expect(guest[0] == 9 && guest[4] == 1 && guest[128] == 1 && counts.kept_cpu == 1 &&
             counts.cpu_at_count == 1 && counts.cpu_at[0] == 0x1000,
         "(c) CPU wins only in the dirty unit");
  // A clean run spanning several units is one merge with today's result.
  {
    std::vector<uint8_t> b2(512), a2(512), g2(512), g3;
    std::mt19937 r2(7);
    for (size_t i = 0; i < 512; ++i) {
      b2[i] = uint8_t(r2() % 3);
      a2[i] = r2() % 2 ? b2[i] : uint8_t(r2() % 3);
      g2[i] = uint8_t(r2() % 3);
    }
    g3 = g2;
    xbox360ps5::memexport_merge::ApplyExports(g3.data(), b2.data(), a2.data(), 512);
    mb::MergeCounts c;
    mb::MergePiece(g2.data(), b2.data(), a2.data(), 0x2004, 512, 6,
                   [](uint32_t) { return mb::UnitState(); }, c);
    Expect(g2 == g3, "(c) clean units merge as today");
  }
}

// (d) The equivalence replay. Memory of kUnits units of kUnitBytes, protected in pages of
// kPageUnits units (the console's 16 KiB pages over 4 KiB units): a write faults while any unit
// of its page is valid (watched), and the fault invalidates the whole page; later writes into
// the page go unnoticed until a unit of it is uploaded (protected) again.
constexpr uint32_t kUnitLog2 = 6, kUnitBytes = 1u << kUnitLog2, kUnits = 16, kPageUnits = 2,
                   kBytes = kUnits * kUnitBytes;

struct World {
  std::vector<uint8_t> guest = std::vector<uint8_t>(kBytes), copy = std::vector<uint8_t>(kBytes);
  std::vector<bool> valid = std::vector<bool>(kUnits, true);
  void Upload(uint32_t first, uint32_t last) {
    for (uint32_t u = first; u <= last; ++u)
      if (!valid[u]) {
        std::memcpy(&copy[u * kUnitBytes], &guest[u * kUnitBytes], kUnitBytes);
        valid[u] = true;
      }
  }
  // A CPU write's protection: returns the page's first unit when it faulted (the callbacks run
  // before the store), else -1.
  int Fault(uint32_t address) {
    const uint32_t page = (address >> kUnitLog2) / kPageUnits * kPageUnits;
    bool watched = false;
    for (uint32_t u = page; u < page + kPageUnits; ++u) watched = watched || valid[u];
    if (watched)
      for (uint32_t u = page; u < page + kPageUnits; ++u) valid[u] = false;
    return watched ? int(page) : -1;
  }
  void Store(uint32_t address, uint32_t value, uint32_t size) {
    std::memcpy(&guest[address], &value, size);  // 1, 2 or 4 bytes (little end of value)
  }
};

struct Export {
  uint32_t start, length;
  std::vector<std::pair<uint32_t, uint32_t>> writes;  // dword offset in range, value
};
struct Event {
  enum Kind { kExport, kCpuWrite, kSync } kind;
  Export e;
  uint32_t address = 0, value = 0, size = 4;
};

// Today: each export uploads its invalid units, the shader writes, the merge stores its changes.
World Today(const World& start, const std::vector<Event>& events) {
  World w = start;
  for (const Event& ev : events) {
    if (ev.kind == Event::kCpuWrite) {
      w.Fault(ev.address);
      w.Store(ev.address, ev.value, ev.size);
    } else if (ev.kind == Event::kExport) {
      const uint32_t first = ev.e.start >> kUnitLog2,
                     last = (ev.e.start + ev.e.length - 1) >> kUnitLog2;
      w.Upload(first, last);
      std::vector<uint8_t> before(w.copy.begin() + ev.e.start,
                                  w.copy.begin() + ev.e.start + ev.e.length);
      for (const auto& wr : ev.e.writes) std::memcpy(&w.copy[ev.e.start + wr.first * 4], &wr.second, 4);
      for (uint32_t u = first; u <= last; ++u) w.valid[u] = true;  // RangeWrittenByGpu
      xbox360ps5::memexport_merge::ApplyExports(&w.guest[ev.e.start], before.data(),
                                                &w.copy[ev.e.start], ev.e.length);
    }
  }
  return w;
}

// Batched: the shared memory's pending/dirty/hazard with snapshots, the hold-back, the close's
// merge and invalidation; a hazard closes at the next export's pre-flight; a sync event closes.
World Batched(const World& start, const std::vector<Event>& events, bool* aba,
              uint64_t* partial) {
  World w = start;
  mb::Batch batch;
  std::vector<uint8_t> before_half(kBytes * 2), pending(kUnits), dirty(kUnits);
  std::vector<std::vector<uint8_t>> snapshot(kUnits);
  std::vector<uint8_t> cpu_wrote(kBytes);  // bytes
  bool hazard = false;
  auto mark = [&](uint32_t u) {
    if (dirty[u]) return;
    dirty[u] = 1;
    snapshot[u].assign(w.guest.begin() + u * kUnitBytes, w.guest.begin() + (u + 1) * kUnitBytes);
  };
  auto close = [&]() {
    if (batch.empty()) return;
    // ABA: a byte the CPU wrote during the period that holds its snapshot value again, in a
    // dword the GPU changed, where the GPU's byte differs (the only case it changes the result).
    for (const mb::Piece& p : batch.pieces()) {
      for (uint32_t i = p.start; i < p.start + p.length; ++i) {
        const uint32_t u = i >> kUnitLog2;
        const uint32_t d = (i - p.start) & ~3u;
        if (cpu_wrote[i] && dirty[u] && w.guest[i] == snapshot[u][i % kUnitBytes] &&
            w.copy[i] != w.guest[i] &&
            std::memcmp(&before_half[p.offset + d], &w.copy[p.start + d], 4) != 0)
          *aba = true;
      }
    }
    // Byte stores into dwords the GPU changed (the case a dword-wide rule gets wrong).
    for (const mb::Piece& p : batch.pieces()) {
      for (uint32_t d = p.start & ~3u; d + 4 <= p.start + p.length; d += 4) {
        if (d < p.start || !dirty[d >> kUnitLog2]) continue;
        const uint8_t* snap = &snapshot[d >> kUnitLog2][d % kUnitBytes];
        int cpu = 0;
        for (uint32_t b = 0; b < 4; ++b) cpu += w.guest[d + b] != snap[b];
        if (cpu > 0 && cpu < 4 &&
            std::memcmp(&before_half[p.offset + (d - p.start)], &w.copy[d], 4) != 0)
          ++*partial;
      }
    }
    mb::MergeCounts counts;
    for (const mb::Piece& p : batch.pieces()) {
      mb::MergePiece(&w.guest[p.start], &before_half[p.offset], &w.copy[p.start], p.start,
                     p.length, kUnitLog2,
                     [&](uint32_t u) {
                       mb::UnitState state;
                       state.dirty = dirty[u] != 0;
                       state.snapshot = state.dirty ? snapshot[u].data() : nullptr;
                       return state;
                     },
                     counts);
    }
    for (uint32_t u = 0; u < kUnits; ++u)
      if (dirty[u] && pending[u]) w.valid[u] = false;  // EndBatchPeriod
    std::fill(pending.begin(), pending.end(), 0);
    std::fill(dirty.begin(), dirty.end(), 0);
    std::fill(cpu_wrote.begin(), cpu_wrote.end(), 0);
    hazard = false;
    batch.Reset();
  };
  for (const Event& ev : events) {
    if (ev.kind == Event::kCpuWrite) {
      const int page = w.Fault(ev.address);
      if (page >= 0) {
        // The invalidation callback, before the store: the page's pending units.
        for (uint32_t u = uint32_t(page); u < uint32_t(page) + kPageUnits; ++u)
          if (pending[u]) {
            mark(u);
            hazard = true;
          }
      }
      if (pending[ev.address >> kUnitLog2])
        for (uint32_t b = 0; b < ev.size; ++b) cpu_wrote[ev.address + b] = 1;
      w.Store(ev.address, ev.value, ev.size);
    } else if (ev.kind == Event::kSync) {
      close();
    } else {
      if (hazard) close();  // pre-flight
      const uint32_t first = ev.e.start >> kUnitLog2,
                     last = (ev.e.start + ev.e.length - 1) >> kUnitLog2;
      // RequestRange with the hold-back.
      for (uint32_t u = first; u <= last; ++u) {
        if (w.valid[u]) continue;
        if (pending[u]) {
          mark(u);
          hazard = true;
          continue;
        }
        w.Upload(u, u);
      }
      std::vector<mb::Piece> fresh;
      const mb::Range r{ev.e.start, ev.e.length};
      batch.Add(&r, 1, 1, &fresh);
      for (uint32_t u = first; u <= last; ++u) pending[u] = 1;
      for (const mb::Piece& p : fresh) std::memcpy(&before_half[p.offset], &w.copy[p.start], p.length);
      for (const auto& wr : ev.e.writes) std::memcpy(&w.copy[ev.e.start + wr.first * 4], &wr.second, 4);
      for (uint32_t u = first; u <= last; ++u) w.valid[u] = true;
    }
  }
  close();
  return w;
}

void CheckEquivalence() {
  uint64_t runs = 0, compared = 0, residual = 0, partial = 0;
  bool all_equal = true;
  for (uint32_t seed = 0; seed < 100000; ++seed) {
    std::mt19937 rng(seed);
    World start;
    for (auto& b : start.guest) b = uint8_t(rng() % 3);
    start.copy = start.guest;
    for (uint32_t u = 0; u < kUnits; ++u) start.valid[u] = rng() % 4 != 0;
    // Some valid units hold GPU-only data (the GPU copy differs from guest memory).
    for (uint32_t u = 0; u < kUnits; ++u)
      if (start.valid[u] && rng() % 8 == 0) start.copy[u * kUnitBytes + 4 * (rng() % 16)] ^= 1;
    std::vector<Event> events;
    const int count = 1 + rng() % 12;
    for (int i = 0; i < count; ++i) {
      const uint32_t kind = rng() % 10;
      Event ev;
      if (kind < 5) {
        ev.kind = Event::kExport;
        const uint32_t base_unit = rng() % (kUnits - 3);
        ev.e.start = base_unit * kUnitBytes + 4 * (rng() % 8);
        ev.e.length = 4 * (1 + rng() % 40);
        const int nw = rng() % 6;
        for (int k = 0; k < nw; ++k)
          ev.e.writes.push_back({uint32_t(rng() % (ev.e.length / 4)), uint32_t(rng() % 3)});
      } else if (kind < 9) {
        ev.kind = Event::kCpuWrite;
        // A byte, a halfword or a word store, aligned (the guest's stb/sth/stw).
        ev.size = 1u << (rng() % 3);
        ev.address = ev.size * (rng() % (kBytes / ev.size));
        // Bytes like the memory's (0-2: stores of a value the bytes may already hold) or new
        // ones (3-202), so both the CPU-equals-before cases and plain stores are covered.
        ev.value = 0;
        for (uint32_t b = 0; b < 4; ++b)
          ev.value |= (rng() % 2 ? uint32_t(rng() % 3) : 3 + uint32_t(rng() % 200)) << (8 * b);
      } else {
        ev.kind = Event::kSync;
      }
      events.push_back(ev);
    }
    ++runs;
    bool aba = false;
    World a = Today(start, events);
    World b = Batched(start, events, &aba, &partial);
    // The next upload of everything.
    a.Upload(0, kUnits - 1);
    b.Upload(0, kUnits - 1);
    if (aba) {
      ++residual;
      continue;
    }
    ++compared;
    if (a.guest != b.guest || a.copy != b.copy) {
      if (all_equal) {
        std::printf("  first difference at seed %u\n", seed);
        if (std::getenv("CHECK_235_TRACE")) {
          for (const Event& ev : events) {
            if (ev.kind == Event::kExport) {
              std::printf("   export %04X/%u:", ev.e.start, ev.e.length);
              for (const auto& wr : ev.e.writes) std::printf(" +%X=%u", wr.first * 4, wr.second);
              std::printf("\n");
            } else if (ev.kind == Event::kCpuWrite) {
              std::printf("   cpu %04X=%u\n", ev.address, ev.value);
            } else {
              std::printf("   sync\n");
            }
          }
          for (uint32_t i = 0; i < kBytes; ++i)
            if (a.guest[i] != b.guest[i] || a.copy[i] != b.copy[i])
              std::printf("   at %04X: today guest %u copy %u, batched guest %u copy %u\n", i,
                          a.guest[i], a.copy[i], b.guest[i], b.copy[i]);
          for (uint32_t u = 0; u < kUnits; ++u) std::printf("%d", int(start.valid[u]));
          std::printf(" valid at start\n");
        }
      }
      all_equal = false;
    }
  }
  std::printf("  equivalence: %llu runs, %llu compared, %llu with the ABA residual, %llu byte "
              "stores into dwords the GPU changed\n",
              (unsigned long long)runs, (unsigned long long)compared,
              (unsigned long long)residual, (unsigned long long)partial);
  Expect(all_equal, "(d) batched == today's per-export merges (guest memory and the GPU copy)");
  Expect(residual < runs / 20, "(d) the ABA residual stays rare");
  Expect(partial > 100, "(d) the replay covers byte stores into dwords the GPU changed");
}

void CheckTouchyAndLabels() {
  // Halo: Reach: the CPU writes the header 03A44000-03A4437F; the range starts at 03A44380.
  Expect(mb::PlaceOf(0x03A44010, 0x03A44380, 573440) == mb::Place::kBefore &&
             mb::PlaceOf(0x03A44380, 0x03A44380, 573440) == mb::Place::kInside &&
             mb::PlaceOf(0x03A44380 + 573440, 0x03A44380, 573440) == mb::Place::kAfter,
         "(e) header writes are not inside the exported bytes");
  mb::TouchyList t;
  Expect(t.Add(1, 2) && !t.Add(1, 2) && t.Contains(1, 2) && !t.Contains(1, 3) && t.size() == 1,
         "(e) touchy list");
  static_assert(mb::ShippingLabel("1.0.8"));
  static_assert(mb::ShippingLabel("1.0.4.2"));
  static_assert(mb::ShippingLabel("1.0.8_candidate_9"));
  static_assert(!mb::ShippingLabel("1.0.8-work-halo-235"));
  static_assert(!mb::ShippingLabel("1.0.8-work-fix235-236"));
  static_assert(!mb::ShippingLabel("1.0"));
  static_assert(!mb::ShippingLabel(""));
  static_assert(!mb::ShippingLabel("1.0.8_candidate_"));
  static_assert(!mb::ShippingLabel("1.0.8-rc"));
  Expect(mb::ShippingLabel("1.0.7") && !mb::ShippingLabel("1.0.8-work-integration8"),
         "(f) shipping labels");
  mb::Settings s;
  Expect(mb::KickDue(s, true, 16, 0) && !mb::KickDue(s, true, 15, 499999) &&
             mb::KickDue(s, true, 1, 500000) && !mb::KickDue(s, false, 99, 999999999) &&
             !mb::KickDue(P("kick 0 kick-us 0"), true, 99, 999999999),
         "(f) the kick");
  Expect(!mb::AgeDue(s, 1, 999999999) && mb::AgeDue(P("max-age-ms 2"), 1, 2000001) &&
             !mb::AgeDue(P("max-age-ms 2"), 1, 1999999),
         "(f) the age cap");
  mb::Latch latch;
  Expect(latch.Trip("why", 0x10) && !latch.Trip("again", 0x20) &&
             std::string(latch.reason) == "why at 00000010",
         "(f) the latch trips once");
}

void CheckVerify() {
  std::mt19937 rng(236);
  for (int round = 0; round < 500; ++round) {
    // Guest memory 0x2000 bytes from physical 0x10000; up to 5 exports over random ranges.
    const uint32_t base = 0x10000;
    std::vector<uint8_t> guest(0x2000), copy(0x2000);
    for (auto& b : guest) b = uint8_t(rng() % 3);
    copy = guest;
    std::vector<uint8_t> today = guest;
    mb::Batch batch;
    std::vector<uint8_t> before_half(0x4000);
    std::vector<mb::VerifyExport> exports;
    const int n = 1 + rng() % 5;
    for (int i = 0; i < n; ++i) {
      mb::Range r{base + 4 * uint32_t(rng() % 1000), 4 * uint32_t(1 + rng() % 400)};
      if (r.start + r.length > base + 0x2000) r.length = base + 0x2000 - r.start;
      std::vector<mb::Piece> fresh;
      batch.Add(&r, 1, 1, &fresh);
      for (const mb::Piece& p : fresh)
        std::memcpy(&before_half[p.offset], &copy[p.start - base], p.length);
      std::vector<uint8_t> before(copy.begin() + (r.start - base),
                                  copy.begin() + (r.start - base) + r.length);
      for (int k = 0; k < 8; ++k) copy[r.start - base + 4 * (rng() % (r.length / 4))] = uint8_t(rng() % 3);
      mb::VerifyExport v;
      v.ranges = {r};
      v.after.assign(copy.begin() + (r.start - base), copy.begin() + (r.start - base) + r.length);
      xbox360ps5::memexport_merge::ApplyExports(&today[r.start - base], before.data(),
                                                v.after.data(), r.length);
      exports.push_back(v);
    }
    // ReplayToday works on the piece layout: the snapshot is the guest at the period's start.
    std::vector<uint8_t> replayed(batch.used());
    for (const mb::Piece& p : batch.pieces())
      std::memcpy(&replayed[p.offset], &guest[p.start - base], p.length);
    mb::ReplayToday(batch.pieces(), before_half.data(), exports, replayed.data());
    bool ok = true;
    for (const mb::Piece& p : batch.pieces())
      ok = ok && std::memcmp(&replayed[p.offset], &today[p.start - base], p.length) == 0;
    if (!ok) {
      Expect(false, "(g) verify's replay == sequential ApplyExports");
      return;
    }
  }
  // VerifyExpected: dirty + CPU changed -> now; else GPU changed -> replayed; else now.
  // Dword 0: both changed; dword 1: the GPU only; dword 2: the CPU only; a 1-byte tail.
  const uint8_t snap[13] = {};
  const uint8_t now[13] = {7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7, 5};
  const uint8_t rep[13] = {1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
  uint8_t e[13];
  mb::VerifyExpected(snap, now, rep, 13, true, e);
  Expect(e[0] == 7 && e[4] == 1 && e[11] == 7 && e[12] == 5, "(g) expected bytes, dirty unit");
  mb::VerifyExpected(snap, now, rep, 13, false, e);
  Expect(e[0] == 1 && e[4] == 1 && e[11] == 7 && e[12] == 5, "(g) expected bytes, clean unit");
}

// (h) The assembled tree.
std::string Read(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  std::string out;
  for (char c : text.str())
    if (c != '\r') out += c;
  return out;
}
std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
bool Before(const std::string& text, const std::string& first, const std::string& second,
            const std::string& what) {
  const size_t a = text.find(first);
  const size_t b = a == std::string::npos ? std::string::npos : text.find(second, a);
  const bool ok = a != std::string::npos && b != std::string::npos;
  Expect(ok, "(h) " + what);
  return ok;
}

void CheckTree() {
  const std::string pm4 = Read(".deps/xenia-canary/src/xenia/gpu/pm4_command_processor_implement.h");
  const std::string cpc = Read(".deps/xenia-canary/src/xenia/gpu/command_processor.cc");
  const std::string cph = Read(".deps/xenia-canary/src/xenia/gpu/command_processor.h");
  const std::string smc = Read(".deps/xenia-canary/src/xenia/gpu/shared_memory.cc");
  const std::string mem = Read(".deps/xenia-canary/src/xenia/memory.cc");
  const std::string vk = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!pm4.empty() && !vk.empty(), "(h) the tree is there (run from its root)");
  Expect(cph.find("virtual void OnMemexportSyncPoint(") != std::string::npos,
         "(h) the hook in CommandProcessor");
  // Every PM4 handler that touches guest memory through TranslatePhysical is hooked, before.
  struct Handler {
    const char* name;
    const char* access;
  } const handlers[] = {
      {"ExecutePacketType3_INTERRUPT(", "DispatchInterruptCallback"},
      {"ExecutePacketType3_XE_SWAP(", "COMMAND_PROCESSOR::IssueSwap("},
      {"ExecutePacketType3_INDIRECT_BUFFER(", "ExecuteIndirectBuffer("},
      {"ExecutePacketType3_WAIT_REG_MEM(", "TranslatePhysical"},
      {"ExecutePacketType3_REG_TO_MEM(", "xe::store(memory_->TranslatePhysical"},
      {"ExecutePacketType3_MEM_WRITE(", "xe::store(memory_->TranslatePhysical"},
      {"ExecutePacketType3_COND_WRITE(", "xe::load<uint32_t>(memory_->TranslatePhysical"},
      {"ExecutePacketType3_EVENT_WRITE_SHD(", "xe::store(write_destination"},
      {"ExecutePacketType3_EVENT_WRITE_EXT(", "destination[i] = extents[i]"},
      {"ExecutePacketType3_EVENT_WRITE_ZPD(", "QueueZPDReport("},
      {"ExecutePacketType3_LOAD_ALU_CONSTANT(", "TranslatePhysical(address)"},
      {"ExecutePacketType3_IM_LOAD(", "TranslatePhysical<uint32_t*>(addr)"},
  };
  for (const Handler& h : handlers) {
    const std::string body = Body(pm4, std::string("bool COMMAND_PROCESSOR::") + h.name);
    Before(body, "OnMemexportSyncPoint(", h.access, std::string(h.name) + " hooked before its access");
  }
  {
    const std::string cond = Body(pm4, "bool COMMAND_PROCESSOR::ExecutePacketType3_COND_WRITE(");
    const size_t write = cond.find("xe::store(memory_->TranslatePhysical(write_reg_addr)");
    const size_t hook = cond.rfind("OnMemexportSyncPoint(", write);
    Expect(write != std::string::npos && hook != std::string::npos &&
               cond.find("kCpWrite", hook) < write,
           "(h) COND_WRITE's memory write hooked as a CP write");
  }
  // Handlers that touch TranslatePhysical and are not listed: a new one needs a hook.
  {
    size_t at = 0;
    int unlisted = 0;
    while ((at = pm4.find("bool COMMAND_PROCESSOR::ExecutePacketType3_", at)) != std::string::npos) {
      const size_t name_end = pm4.find('(', at);
      const std::string name = pm4.substr(at + 24, name_end - (at + 24) + 1);
      const std::string body = Body(pm4, pm4.substr(at, name_end - at + 1));
      if (body.find("TranslatePhysical") != std::string::npos ||
          body.find("WriteZPDReport") != std::string::npos) {
        bool listed = false;
        for (const Handler& h : handlers) listed = listed || name == h.name;
        if (!listed) {
          std::printf("  unhooked handler touching guest memory: %s\n", name.c_str());
          ++unlisted;
        }
      }
      at = name_end;
    }
    Expect(unlisted == 0, "(h) every PM4 handler touching guest memory is hooked");
  }
  {
    const std::string worker = Body(cpc, "void CommandProcessor::WorkerThreadMain()");
    Before(worker, "kIdle);", "PrepareForWait();", "the idle close before the wait");
    Before(worker, "ExecutePrimaryBuffer(read_ptr_index_", "kRingPart);", "the ring part after the part");
    Before(worker, "kRingPart);", "if (read_ptr_writeback_ptr_)", "the ring part before the read pointer write-back");
    // Scratch registers: the guest reads them from the register file (MMIO), so the close comes
    // before WriteRegister stores the value, and so before the write-back as well.
    const std::string write_register = Body(cpc, "void CommandProcessor::WriteRegister(");
    Before(write_register, "kScratch);", "register_file_->values[index] = value;",
           "scratch registers close before the register file holds the value");
    Expect(write_register.find("index - XE_GPU_REG_SCRATCH_REG0 < 8)) {") != std::string::npos,
           "(h) the scratch close only for SCRATCH_REG0-7");
    const std::string special = Body(cpc, "void CommandProcessor::HandleSpecialRegisterWrite(");
    Expect(special.find("OnMemexportSyncPoint(") == std::string::npos,
           "(h) no second scratch close after the value is visible");
    const std::string coher = Body(cpc, "void CommandProcessor::MakeCoherent()");
    Before(coher, "kCoher);", "regs_volatile[XE_GPU_REG_COHER_STATUS_HOST] = 0;", "the COHER handshake");
    const std::string wait = Body(cpc, "void CommandProcessor::PrepareForWait()");
    Expect(wait.find("kGuestWait);") != std::string::npos, "(h) guest waits close");
  }
  {
    const std::string request = Body(smc, "bool SharedMemory::RequestRange(");
    Before(request, "HoldBackPending(uploads, current_upload_range)", "memexport_loss::NoteUpload(",
           "the hold-back before fix 48's NoteUpload");
    Expect(request.find("!held_back) request_cache_.Remember") != std::string::npos,
           "(h) no request cache entry after a hold-back");
    const std::string inval = Body(smc, "std::pair<uint32_t, uint32_t> SharedMemory::MemoryInvalidationCallback(");
    Before(inval, "global_critical_region_.Acquire();", "NoteBatchCpuWrite(page_first, page_last, hit_address);",
           "the invalidation callback marks dirty units under the lock");
    const std::string note = Body(smc, "void SharedMemory::NoteBatchCpuWrite(");
    Expect(note.find("MarkBatchDirty(unit);") != std::string::npos &&
               note.find("batch_hazard_.store(true") != std::string::npos,
           "(h) dirty bits and the hazard");
    // The snapshot is taken before the dirty bit is set (the fault runs before the store).
    const std::string mark = Body(smc, "void SharedMemory::MarkBatchDirty(");
    Before(mark, "std::memcpy(batch_snap_pool_.data()", "SetBits(batch_dirty_bits_, unit, unit);",
           "dirty units keep a snapshot of their guest bytes");
    const std::string hold = Body(smc, "unsigned int SharedMemory::HoldBackPending(");
    Expect(hold.find("MarkBatchDirty(unit);") != std::string::npos,
           "(h) held-back units become dirty");
    const std::string end = Body(smc, "uint32_t SharedMemory::EndBatchPeriod(");
    Expect(end.find("FireWatches(unit, unit, false);") != std::string::npos &&
               end.find("system_page_flags_valid_[unit >> 6]") != std::string::npos &&
               end.find("ForgetKeptUnits(unit, unit);") != std::string::npos,
           "(h) dirty pending units invalidated exactly after the close");
    Expect(mem.find("xbox360ps5::fault_write_exact = written;") != std::string::npos,
           "(h) the exact faulting address");
    // The snapshot room: reserved per pending unit, grown under the global lock, used by the
    // faults up to its capacity (no fixed 128-unit pool).
    const std::string reserve = Body(smc, "bool SharedMemory::ReserveBatchSnapshots(");
    Before(reserve, "needed > kBatchSnapMaxUnits", "global_critical_region_.Acquire();",
           "the room is bounded");
    Before(reserve, "global_critical_region_.Acquire();", "batch_snap_pool_.resize(",
           "the room grows under the global lock");
    Expect(mark.find("count < batch_snap_capacity_") != std::string::npos &&
               smc.find("kBatchSnapUnits") == std::string::npos,
           "(h) the faults fill the reserved room");
    const std::string set_pending = Body(smc, "void SharedMemory::SetBatchPending(");
    Expect(set_pending.find("batch_pending_units_ +=") != std::string::npos,
           "(h) pending units counted for the room");
  }
  {
    const std::string draw = Body(vk, "bool VulkanCommandProcessor::IssueDraw(");
    Before(draw, "async_chunks.fetch_add", "MemexportBatchBeforeDraw(index_buffer_info);",
           "the kick after fix 134's chunk end");
    const std::string kick = Body(vk, "void VulkanCommandProcessor::MemexportBatchBeforeDraw(");
    Before(kick, "mb::KickDue(", "CanEndSubmissionImmediately()", "the kick's guard");
    const std::string inner = Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(");
    Before(inner, "FlushMemexportBatch(preflight);", "for (uint32_t i = 0; i < 2; ++i) {",
           "the pre-flight before the submission loop");
    Before(inner, "shared_memory_->BatchHazard()", "FlushMemexportBatch(preflight);",
           "the pre-flight on CPU writes");
    Before(inner, "index_buffer_info->guest_base", "FlushMemexportBatch(preflight);",
           "the pre-flight on indices");
    // Today's synchronous path is kept as it was.
    Before(inner, "readback_memexport_batches_.Note(ReadbackSyncPoint());  // fix 133",
           "if (AwaitAllQueueOperationsCompletion()) {", "today's synchronous readback");
    Expect(inner.find("const bool memexport_sync = memexport_readback && !memexport_batched;") !=
                   std::string::npos &&
               inner.find("if (memexport_sync && memexport_before_copied &&") != std::string::npos,
           "(h) only batched exports leave today's path");
    // memexport_readback keeps its meaning (guest memory gets the data), so fix 48 marks only
    // exports neither read back nor batched.
    Expect(inner.find("if (!memexport_readback) {\n      shared_memory_->MarkGpuOnly(") !=
               std::string::npos,
           "(h) batched exports are not marked GPU-only");
    Before(inner, "mb_batch_.Add(", "shared_memory_->SetBatchPending(", "pending units at the export");
    Before(inner, "shared_memory_->ReserveBatchSnapshots(", "memexport_batched = true;",
           "snapshot room reserved before an export is batched");
    Before(inner, "shared_memory_->BatchSnapshotsFit(", "preflight = mb::kPreflightCap;",
           "the pre-flight starts a new period when the room is short");
    // The close's merge is fix 234's: block skips, release stores, one fence.
    const std::string header = Read("include/xbox360ps5/memexport_batch.hpp");
    Expect(header.find("#include \"xenia/gpu/memexport_cpu.h\"") != std::string::npos &&
               header.find("memexport_cpu::ApplyExportsFast(") != std::string::npos &&
               header.find("memexport_cpu::StoreWordRelease(") != std::string::npos &&
               header.find("__ATOMIC_SEQ_CST") == std::string::npos,
           "(h) the batched merge uses fix 234's merge loop and stores");

    const std::string flush = Body(vk, "void VulkanCommandProcessor::FlushMemexportBatch(");
    Before(flush, "AwaitAllQueueOperationsCompletion()", "mb::MergePiece(", "merge after the wait");
    Before(flush, "mb::MergePiece(", "EndBatchPeriod(&cpu_writes)", "dirty units invalidated after the merge");
    // Touchy ranges also from the merge's own finding (a fault names only the first write).
    Before(flush, "EndBatchPeriod(&cpu_writes)", "cpu_writes.push_back(counts.cpu_at[i]);",
           "the merge's CPU bytes feed the touchy ranges");
    Expect(flush.find("readback_memexport_batches_.Note(ReadbackSyncPoint());") != std::string::npos,
           "(h) fix 133's accounting at the close");
    // A resolve over pending bytes closes before Resolve() records it (the close ends the
    // submission and its after copy must not hold the resolve's bytes), and every close after
    // Resolve() begins the submission again before anything else is recorded (fix 235's B1:
    // the readback copy and the downscale went into a submission that was never submitted).
    const std::string copy = Body(vk, "bool VulkanCommandProcessor::IssueCopy()");
    Before(copy, "draw_util::GetResolveInfo(", "FlushMemexportBatch(xbox360ps5::memexport_batch::kResolve)",
           "the resolve's destination foreseen");
    Before(copy, "FlushMemexportBatch(xbox360ps5::memexport_batch::kResolve)",
           "render_target_cache_->Resolve(", "a resolve over pending bytes closes before Resolve()");
    {
      const size_t resolve_at = copy.find("render_target_cache_->Resolve(");
      size_t at = resolve_at;
      int after_resolve = 0;
      bool all_begun = resolve_at != std::string::npos;
      while (at != std::string::npos &&
             (at = copy.find("FlushMemexportBatch(", at + 1)) != std::string::npos) {
        ++after_resolve;
        const size_t begin = copy.find("BeginSubmission(true)", at);
        const size_t record = copy.find("deferred_command_buffer_", at);
        const size_t readback = copy.find("RequestReadbackBuffer(", at);
        all_begun = all_begun && begin != std::string::npos &&
                    (record == std::string::npos || begin < record) &&
                    (readback == std::string::npos || begin < readback);
      }
      Expect(all_begun, "(h) every close after Resolve() begins the submission again (" +
                            std::to_string(after_resolve) + " closes)");
    }
    const std::string poll = Body(vk, "void VulkanCommandProcessor::GuestWaitPoll()");
    Expect(poll.find("kGuestWait") != std::string::npos, "(h) idle rounds close");
    const std::string end = Body(vk, "bool VulkanCommandProcessor::EndSubmission(");
    Expect(end.find("MemexportBatchRefresh();") != std::string::npos, "(h) the switch is re-read");
    const std::string refresh = Body(vk, "void VulkanCommandProcessor::MemexportBatchRefresh()");
    Expect(refresh.find("XBOX360PS5_DATA_ROOT \"/memexport-batch.txt\"") != std::string::npos &&
               refresh.find("std::chrono::seconds(1)") != std::string::npos &&
               refresh.find("window >= 30.0") != std::string::npos,
           "(h) memexport-batch.txt at most once a second, the 30 s line");
    // Shutdown: the worker loop closes before ShutdownContext (fix 134's StopAsyncSubmit stays
    // its first line), and the buffers go after the last wait.
    const std::string worker = Body(cpc, "void CommandProcessor::WorkerThreadMain()");
    Before(worker, "OnMemexportSyncPoint(xbox360ps5::memexport_batch::kLifecycle);",
           "ShutdownContext();", "shutdown closes first");
    const std::string shutdown = Body(vk, "void VulkanCommandProcessor::ShutdownContext()");
    // Fix 282 stops fix 278 first (a lifecycle close that may still submit), then fix 134's order.
    Expect((shutdown.find("{\n  StopAsyncSubmit();  // fix 134\n  AwaitAllQueueOperationsCompletion();") !=
                    std::string::npos ||
                shutdown.find("{\n#if XE_PLATFORM_PS5\n  MemexportWaitTouchStop();  // fix 282: before the "
                              "worker stops (the close may submit)\n#endif\n  StopAsyncSubmit();  // fix 134\n  "
                              "AwaitAllQueueOperationsCompletion();") != std::string::npos) &&
               shutdown.find("MemexportBatchFreeBuffer();") != std::string::npos,
           "(h) shutdown frees the buffers after fix 134's order");
    // Fix 49's count of the memexport readback wait stays one; the close is counted as one too.
    Expect(flush.find("fc::CauseScope frame_cost_cause(fc::kMemexport);") != std::string::npos,
           "(h) the close's wait counted as a memexport readback wait");
  }
}
#endif

}  // namespace

int main() {
#if HAVE_FIX235
  CheckParse();
  CheckBatch();
  CheckMerge();
  CheckEquivalence();
  CheckTouchyAndLabels();
  CheckVerify();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-batch: %d failures\n", failures);
    return 1;
  }
  std::printf("check-memexport-batch: ok\n");
#else
  std::printf("check-memexport-batch: fix 235 left out, nothing to check\n");
#endif
  return 0;
}
