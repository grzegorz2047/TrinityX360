// SPDX-License-Identifier: MIT
// Fix 282: one model of fix 235's batched periods, fix 278's deferral (its read and write
// passes, budgets and hot pages, the touches that wait) and fix 281's uploads together, as Halo:
// Reach's preset runs them (xbox360ps5/memexport_batch.hpp, memexport_wait_touch.hpp,
// memexport_hazard_upload.hpp). Each part has its own model in its own check; this one runs them
// in one world, with the parts' real decisions (wt::PassRead, wt::PassWrite, wt::HotRefuse,
// wt::BudgetOver, the snapshot of the pending pieces, 235's merge, 281's split and refusal):
//  - guest memory, the GPU's copy and the console's own memory (exports and CPU writes in their
//    order); 4 KiB units (the shared memory's), 8 KiB host pages (the watches');
//  - random exports, sync points (the guest learns of the GPU's progress; 278 defers when it can,
//    else 235 closes), guest reads and writes of 1, 2, 4 or 8 bytes through the JIT's forms (the
//    decoder's address and bytes), outside and inside the pending bytes, across a page now and
//    then, CPU reads and resolves by the GPU over pending bytes, draws (235's pre-flight with
//    281's upload or the hazard close; each unit's view);
//  - asserted: every guest read the guest may rely on (bytes whose last export came before the
//    last sync point) returns the console's bytes, also when 278 lets it through; every draw's
//    view of a valid unit equals the console's; each close leaves nothing behind (no deferral,
//    no pending, dirty, resolved or snapshot unit, guest memory equal to the console's); 278 never
//    defers while off; the preset closes less than 235 alone, and a write 278 let through is
//    followed by 281's upload in the same deferral.
//  - one race is the game's own, as on the console: a CPU write into bytes exported after the
//    last sync point (278 arms a period's pieces at sync points only, MemexportDefer, so such a
//    byte is not watched yet). There either value is right (the CPU's, or the export's: 235's
//    merge keeps the CPU's byte when it differs from the unit's snapshot); the model accepts
//    either for those bytes alone and counts them.
// Modes: 235 alone (278 off), 278's defaults (`on`), the preset's words, the preset's words with
// `hazard close` (278 without 281).
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 282, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/memexport_batch.hpp"
#if __has_include("xbox360ps5/memexport_wait_touch.hpp")
#include "xbox360ps5/memexport_wait_touch.hpp"
#endif
#if __has_include("xbox360ps5/memexport_hazard_upload.hpp")
#include "xbox360ps5/memexport_hazard_upload.hpp"
#endif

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
  return s.str();
}

#if HAVE_FIX282
namespace hu = xbox360ps5::hazard_upload;
namespace mb = xbox360ps5::memexport_batch;
namespace wt = xbox360ps5::wait_on_touch;

constexpr uint32_t kLog2 = 12, kUnit = 1u << kLog2, kUnits = 8, kSize = kUnits * kUnit;
constexpr uint32_t kPageLog2 = 13, kPage = 1u << kPageLog2;  // a watch covers two units

enum Mode { k235, k278, kPreset, kPresetHazardClose, kModes };
const char* ModeName(int m) {
  switch (m) {
    case k235: return "235 alone";
    case k278: return "278 `on`";
    case kPreset: return "the preset";
    default: return "the preset with hazard close";
  }
}

// The JIT's guest loads and stores of each size (movbe for 2-8 bytes, mov for 1), with the
// address in rax over membase rdi (0 here) and the stored value in rcx.
const std::vector<uint8_t>& LoadBytes(uint32_t size) {
  static const std::vector<uint8_t> k1 = {0x8A, 0x04, 0x07}, k2 = {0x66, 0x0F, 0x38, 0xF0, 0x04, 0x07},
                                    k4 = {0x0F, 0x38, 0xF0, 0x04, 0x07},
                                    k8 = {0x48, 0x0F, 0x38, 0xF0, 0x04, 0x07};
  return size == 1 ? k1 : size == 2 ? k2 : size == 4 ? k4 : k8;
}
const std::vector<uint8_t>& StoreBytesOf(uint32_t size) {
  static const std::vector<uint8_t> k1 = {0x88, 0x0C, 0x07}, k2 = {0x66, 0x0F, 0x38, 0xF1, 0x0C, 0x07},
                                    k4 = {0x0F, 0x38, 0xF1, 0x0C, 0x07},
                                    k8 = {0x48, 0x0F, 0x38, 0xF1, 0x0C, 0x07};
  return size == 1 ? k1 : size == 2 ? k2 : size == 4 ? k4 : k8;
}
wt::Access Decode(const std::vector<uint8_t>& code) {
  uint8_t buf[16];
  std::memset(buf, 0x90, sizeof(buf));
  std::memcpy(buf, code.data(), code.size());
  wt::Access a;
  const bool ok = wt::DecodeAccess(buf, &a);
  Expect(ok, "the JIT's access decodes");
  return a;
}

struct World {
  int mode;
  wt::Settings s;
  bool wt_on = false, hz_on = false;
  std::vector<uint8_t> guest, gpu, truth, before, after;
  std::vector<bool> valid, pending, dirty, resolved, has_snap, read_watch, special, no_room;
  std::vector<std::vector<uint8_t>> snap;
  std::vector<uint32_t> last_export;  // the sync count at each byte's last export (+1), 0: never
  std::vector<bool> racy;             // a CPU write raced an export the guest had not seen
  std::vector<uint8_t> alt;           // the export's byte for a racy one
  uint32_t syncs = 0;
  bool hazard = false, resolved_any = false;
  mb::Batch batch;
  wt::Gate gate;
  wt::Snapshot snapshot;
  std::vector<uint32_t> page_count;
  bool passed_write_this_deferral = false;
  // Counters.
  uint64_t closes = 0, hazard_closes = 0, resolves = 0, deferrals = 0, touch_closes = 0;
  uint64_t passed_reads = 0, passed_writes = 0, passed_writes_pending_unit = 0, waits = 0;
  uint64_t budget_closes = 0, hot_waits = 0, strict_reads = 0, read_errors = 0, view_errors = 0;
  uint64_t state_errors = 0, upload_after_pass = 0, defer_while_off = 0, cp_closes = 0, races = 0;
  uint64_t refused[hu::kRefusalCount] = {};

  World(int m, uint32_t seed) : mode(m) {
    const char* words = m == k235 ? "" : m == k278 ? "on"
                        : m == kPreset ? wt::kHaloReachWords
                                       : "on write-pass all hot pass pass-limit 100000 page-limit 100000 hazard close";
    s = wt::Parse(words, std::strlen(words));
    wt_on = s.on;
    hz_on = s.on && s.hazard_upload;  // as the refresh sets hz_on_
    guest.assign(kSize, 0);
    std::mt19937 r(seed);
    for (uint8_t& b : guest) b = uint8_t(r());
    gpu = guest;
    truth = guest;
    before.assign(kSize * 2, 0);
    after.assign(kSize * 2, 0);
    valid.assign(kUnits, true);
    pending.assign(kUnits, false);
    dirty = resolved = has_snap = read_watch = special = no_room = pending;
    snap.assign(kUnits, std::vector<uint8_t>(kUnit));
    last_export.assign(kSize, 0);
    racy.assign(kSize, false);
    alt.assign(kSize, 0);
    page_count.assign(kSize / kPage, 0);
  }
  uint32_t Limit() const { return s.pass ? s.pass_limit : 0; }
  bool InPieces(uint32_t a, uint32_t n = 1) const { return batch.Overlaps(a, n); }
  bool Watched(uint32_t a) const {
    if (!gate.deferred.load()) return false;
    const uint32_t page = a & ~(kPage - 1);
    return wt::Overlaps(snapshot, page, kPage);
  }
  bool Strict(uint32_t a) const { return last_export[a] == 0 || last_export[a] - 1 < syncs; }
  bool Right(uint32_t a, uint8_t v) const { return v == truth[a] || (racy[a] && v == alt[a]); }

  void MarkDirty(uint32_t u) {
    if (!dirty[u]) {
      dirty[u] = true;
      has_snap[u] = !no_room[u];
      if (has_snap[u]) std::memcpy(snap[u].data(), guest.data() + u * kUnit, kUnit);
    }
    resolved[u] = false;
  }
  void Close() {
    if (batch.empty()) {
      if (gate.deferred.load()) wt::Closed(gate);
      return;
    }
    ++closes;
    mb::MergeCounts counts;
    for (const mb::Piece& p : batch.pieces()) {
      std::memcpy(after.data() + p.offset, gpu.data() + p.start, p.length);
      mb::MergePiece(guest.data() + p.start, before.data() + p.offset, after.data() + p.offset,
                     p.start, p.length, kLog2,
                     [this](uint32_t u) {
                       mb::UnitState st;
                       st.dirty = dirty[u];
                       st.snapshot = dirty[u] && has_snap[u] ? snap[u].data() : nullptr;
                       return st;
                     },
                     counts);
    }
    for (uint32_t u = 0; u < kUnits; ++u) {
      if (dirty[u] && pending[u]) valid[u] = false;  // EndBatchPeriod
      pending[u] = dirty[u] = resolved[u] = has_snap[u] = false;
    }
    batch.Reset();
    hazard = resolved_any = false;
    for (uint32_t a = 0; a < kSize; ++a) {
      if (!racy[a]) continue;
      if (!Right(a, guest[a])) ++state_errors;
      truth[a] = guest[a];  // the race decided
      racy[a] = false;
    }
    if (gate.deferred.load()) wt::Closed(gate);
    snapshot.count = 0;
    snapshot.overflow = false;
    for (uint32_t& c : page_count) c = 0;
    passed_write_this_deferral = false;
    // Nothing left behind: no deferral, no request, the guest's memory the console's.
    if (gate.deferred.load() || gate.request.load() || !batch.empty() || guest != truth) {
      ++state_errors;
    }
  }
  // A CPU store the GPU thread hears (a write fault, or 278's emulated store and its callbacks).
  void CpuWriteByte(uint32_t a, uint8_t v) {
    const uint32_t u = a >> kLog2;
    if (pending[u]) {
      MarkDirty(u);
      hazard = true;
    }
    if (InPieces(a) && !Strict(a) && !racy[a]) {
      racy[a] = true;
      alt[a] = truth[a];
      ++races;
    }
    valid[u] = false;
    guest[a] = v;
    truth[a] = v;
  }
  bool Resolve() {
    std::vector<hu::Span> in, out;
    for (uint32_t u = 0; u < kUnits; ++u) {
      if (!(dirty[u] && pending[u] && !resolved[u])) continue;
      const hu::Refusal pre = hu::Precheck(has_snap[u], read_watch[u], special[u]);
      if (pre != hu::kResolved) {
        ++refused[pre];
        return false;
      }
      valid[u] = true;
      hu::SplitUnit(u * kUnit, kUnit, batch.pieces(), in, out);
      const uint8_t* copy = guest.data() + u * kUnit;
      if (!hu::InsideUnchanged(copy, snap[u].data(), in)) {
        valid[u] = false;
        ++refused[hu::kCpuInside];
        return false;
      }
      for (const hu::Span& sp : out)
        std::memcpy(gpu.data() + u * kUnit + sp.offset, copy + sp.offset, sp.length);
      resolved[u] = true;
      resolved_any = true;
      ++resolves;
      if (gate.deferred.load() && passed_write_this_deferral) ++upload_after_pass;
    }
    return true;
  }
  void Preflight() {
    if (batch.empty() || !hazard) return;
    hazard = false;
    if (hz_on && Resolve()) return;
    ++hazard_closes;
    Close();
  }
  void Request(uint32_t u) {
    if (valid[u]) return;
    if (pending[u]) {  // HoldBackPending
      MarkDirty(u);
      hazard = true;
      return;
    }
    std::memcpy(gpu.data() + u * kUnit, guest.data() + u * kUnit, kUnit);
    valid[u] = true;
  }
  // 278's serve at the GPU thread's points: a waiter's (or the budget's) close.
  void Serve() {
    if (gate.deferred.load() && gate.request.load()) {
      ++budget_closes;
      Close();
    }
  }
  void Draw() {
    Serve();
    Preflight();
    for (uint32_t u = 0; u < kUnits; ++u) {
      Request(u);
      if (!valid[u]) continue;
      for (uint32_t a = u * kUnit; a < (u + 1) * kUnit; ++a) {
        if (!Right(a, gpu[a])) {
          ++view_errors;
          break;
        }
      }
    }
  }
  void Export(uint32_t start, uint32_t length, std::mt19937& r) {
    Serve();
    Preflight();
    for (uint32_t u = start >> kLog2; u <= (start + length - 1) >> kLog2; ++u) Request(u);
    std::vector<mb::Piece> fresh;
    mb::Range range{start, length};
    batch.Add(&range, 1, 1, &fresh);
    for (uint32_t u = start >> kLog2; u <= (start + length - 1) >> kLog2; ++u) pending[u] = true;
    for (const mb::Piece& p : fresh) {
      std::memcpy(before.data() + p.offset, gpu.data() + p.start, p.length);
      if (resolved_any) {
        for (uint32_t u = p.start >> kLog2; u <= (p.start + p.length - 1) >> kLog2; ++u)
          if (dirty[u] && has_snap[u])
            hu::RefreshSnapshot(snap[u].data(), guest.data() + u * kUnit, u * kUnit, kUnit,
                                p.start, p.length);
      }
    }
    for (uint32_t a = start; a < start + length; a += 4) {
      if (r() % 3 == 0) continue;  // a sparse export: some dwords stay
      const uint32_t v = r();
      std::memcpy(gpu.data() + a, &v, 4);
      std::memcpy(truth.data() + a, &v, 4);
      for (uint32_t i = 0; i < 4; ++i) {
        last_export[a + i] = syncs + 1;
        racy[a + i] = false;  // the export comes after (235's pre-flight ordered the CPU's bytes)
      }
    }
    for (uint32_t u = start >> kLog2; u <= (start + length - 1) >> kLog2; ++u) valid[u] = true;
  }
  // The guest learns of the GPU's progress (a fence, an interrupt's event, a CP write it polls).
  void SyncPoint(bool deferrable) {
    ++syncs;
    Serve();
    if (batch.empty()) return;
    if (wt_on && deferrable) {
      wt::BeginDeferral(gate);
      snapshot.Publish(batch.pieces());  // armed: every pending piece watched
      ++deferrals;
      return;
    }
    Close();
  }
  // The GPU reads guest memory (a CP read, a resolve's source) over pending bytes: 235 closes.
  void GpuRead(uint32_t a, uint32_t n) {
    if (InPieces(a, n)) {
      ++cp_closes;
      Close();
    }
  }
  // A touch that waits: the waiter asks, the GPU thread closes, the waiter goes on.
  void Wait() {
    ++waits;
    if (gate.deferred.load()) gate.request.store(true);
    ++touch_closes;
    Close();
  }
  // Counting an access 278 let through (fix 278e/g). False: the hot page waits instead.
  bool NotePass(uint32_t a) {
    const uint32_t page_after = ++page_count[a >> kPageLog2];
    if (wt::HotRefuse(s.hot_wait, page_after, s.page_limit)) {
      ++hot_waits;
      return false;
    }
    const uint32_t passes_after = gate.deferral_passes.fetch_add(1) + 1;
    if (wt::BudgetOver(passes_after, page_after, Limit(), s.page_limit)) gate.request.store(true);
    return true;
  }
  void GuestRead(uint32_t a, uint32_t size, bool probe_only) {
    const bool crosses = (a & (kPage - 1)) + size > kPage;
    const wt::Access load = Decode(LoadBytes(size));
    uint64_t regs[16] = {};
    regs[0] = a;  // rax: the guest address; rdi (membase) 0
    const uint32_t at = uint32_t(wt::EffectiveAddress(load, regs));
    if (at != a) ++read_errors;
    if (Watched(a) || (crosses && Watched(a + size - 1))) {
      const wt::Pass p = wt::PassRead(true, false, true, crosses, probe_only, a, size, snapshot,
                                      gate.deferral_passes.load(), Limit());
      if (p == wt::Pass::kPassed && NotePass(a)) {
        ++passed_reads;
      } else {
        Wait();
      }
    }
    bool strict = true;
    for (uint32_t i = 0; i < size; ++i) strict = strict && Strict(a + i);
    if (!strict) return;  // the guest has not learned of that export yet: either value is right
    ++strict_reads;
    const uint64_t old = 0x1122334455667788ull;
    if (wt::LoadResult(load, guest.data() + at, old) != wt::LoadResult(load, truth.data() + a, old)) {
      ++read_errors;
    }
  }
  void GuestWrite(uint32_t a, uint32_t size, uint64_t value, bool probe_only) {
    const bool crosses = (a & (kPage - 1)) + size > kPage;
    const wt::Access store = Decode(StoreBytesOf(size));
    uint64_t regs[16] = {};
    regs[0] = a;
    regs[1] = value;
    uint8_t bytes[8];
    wt::StoreBytes(store, regs, bytes);
    bool passed = false;
    if (Watched(a) || (crosses && Watched(a + size - 1))) {
      const wt::Pass p = wt::PassWrite(true, s.write_pass, true, crosses, probe_only, a, size,
                                       kLog2, snapshot, gate.deferral_passes.load(), Limit(),
                                       s.write_all);
      if (p == wt::Pass::kPassed && NotePass(a)) {
        passed = true;
        ++passed_writes;
        if (wt::UnitHasPending(snapshot, a, size, kLog2)) {
          ++passed_writes_pending_unit;
          passed_write_this_deferral = true;
        }
      } else {
        Wait();
      }
    } else if (InPieces(a, size)) {
      Wait();  // inside the pending bytes (a period not deferred: the race this model avoids)
    }
    (void)passed;
    const uint32_t at = uint32_t(wt::EffectiveAddress(store, regs));
    if (at != a) ++read_errors;
    for (uint32_t i = 0; i < size; ++i) CpuWriteByte(at + i, bytes[i]);
  }
};

uint32_t PickAddress(World& w, std::mt19937& r, uint32_t size, int where) {
  // where: 0 anywhere, 1 outside the pending bytes on a pending unit or page, 2 inside them.
  uint32_t a = (r() % (kSize - 8)) & ~(size - 1);
  if (r() % 8 == 0) a = (r() % (kSize - 8));  // unaligned now and then (a page crossing)
  for (int t = 0; t < 48 && where; ++t) {
    const bool inside = w.InPieces(a, size);
    const bool near = w.pending[a >> kLog2] || w.Watched(a);
    if ((where == 1 && !inside && near) || (where == 2 && inside)) break;
    a = (r() % (kSize - 8)) & ~(size - 1);
  }
  return a;
}

void RunModel(World& w, uint32_t seed, int steps) {
  std::mt19937 r(seed);
  const uint32_t sizes[] = {1, 2, 4, 8};
  for (int i = 0; i < steps; ++i) {
    const uint32_t op = r() % 20;
    if (op < 4) {
      const uint32_t start = (r() % (kSize / 4 - 64)) * 4;
      w.Export(start, 4 * (1 + r() % 64), r);
    } else if (op < 6) {
      w.SyncPoint(r() % 10 != 0);
    } else if (op < 11) {
      const uint32_t size = sizes[r() % 4];
      w.GuestRead(PickAddress(w, r, size, op < 9 ? 1 : op < 10 ? 2 : 0), size, r() % 16 != 0);
    } else if (op < 15) {
      const uint32_t size = sizes[r() % 4];
      const uint64_t v = (uint64_t(r()) << 32) | r();
      w.GuestWrite(PickAddress(w, r, size, op < 13 ? 1 : op < 14 ? 2 : 0), size, v, r() % 16 != 0);
    } else if (op == 15) {
      if (r() % 3 == 0) w.GpuRead(r() % (kSize - 64), 64);
    } else {
      w.Draw();
    }
    if (!w.wt_on && w.gate.deferred.load()) ++w.defer_while_off;
  }
  w.Close();
}

void CheckModel() {
  uint64_t closes[kModes] = {}, passed_r[kModes] = {}, passed_w[kModes] = {}, uploads[kModes] = {};
  uint64_t after_pass[kModes] = {}, deferrals[kModes] = {}, strict[kModes] = {}, waits[kModes] = {};
  uint64_t hot[kModes] = {}, budget[kModes] = {}, cp[kModes] = {}, races[kModes] = {};
  for (uint32_t seed = 1; seed <= 300; ++seed) {
    for (int mode = 0; mode < kModes; ++mode) {
      World w(mode, seed);
      std::mt19937 flags(seed * 7919);
      for (uint32_t u = 0; u < kUnits; ++u) {
        w.read_watch[u] = flags() % 23 == 0;
        w.special[u] = flags() % 29 == 0;
        w.no_room[u] = flags() % 31 == 0;
      }
      RunModel(w, seed, 500);
      if (w.read_errors || w.view_errors || w.state_errors || w.defer_while_off ||
          w.guest != w.truth) {
        Expect(false, std::string(ModeName(mode)) + ", seed " + std::to_string(seed) + ": " +
                          std::to_string(w.read_errors) + " reads wrong, " +
                          std::to_string(w.view_errors) + " views stale, " +
                          std::to_string(w.state_errors) + " closes left state, " +
                          std::to_string(w.defer_while_off) + " deferrals while off, final memory " +
                          (w.guest == w.truth ? "right" : "WRONG"));
        return;
      }
      closes[mode] += w.closes;
      passed_r[mode] += w.passed_reads;
      passed_w[mode] += w.passed_writes_pending_unit;
      uploads[mode] += w.resolves;
      after_pass[mode] += w.upload_after_pass;
      deferrals[mode] += w.deferrals;
      strict[mode] += w.strict_reads;
      waits[mode] += w.waits;
      hot[mode] += w.hot_waits;
      budget[mode] += w.budget_closes;
      cp[mode] += w.cp_closes;
      races[mode] += w.races;
    }
  }
  for (int mode = 0; mode < kModes; ++mode) {
    std::printf("model, %s: %llu closes, %llu deferrals, %llu reads checked, %llu reads and %llu "
                "writes into pending units let through, %llu waits (%llu hot), %llu budget closes, "
                "%llu CP closes, %llu uploads (%llu after a passed write), %llu races\n",
                ModeName(mode), (unsigned long long)closes[mode], (unsigned long long)deferrals[mode],
                (unsigned long long)strict[mode], (unsigned long long)passed_r[mode],
                (unsigned long long)passed_w[mode], (unsigned long long)waits[mode],
                (unsigned long long)hot[mode], (unsigned long long)budget[mode],
                (unsigned long long)cp[mode], (unsigned long long)uploads[mode],
                (unsigned long long)after_pass[mode], (unsigned long long)races[mode]);
  }
  Expect(deferrals[k235] == 0 && passed_r[k235] == 0 && uploads[k235] == 0,
         "235 alone: no deferral, no pass, no upload");
  Expect(deferrals[kPreset] > 1000 && passed_r[kPreset] > 1000 && passed_w[kPreset] > 1000,
         "the preset defers and lets reads and writes into pending units through");
  Expect(after_pass[kPreset] > 100, "the preset: 281 uploads after a passed write in one deferral");
  Expect(passed_w[k278] == 0, "278 `on`: no write into a pending unit let through");
  Expect(hot[kPreset] == 0 && budget[kPreset] == 0, "the preset: no hot wait, no budget close");
  Expect(uploads[kPresetHazardClose] == 0, "hazard close: no upload");
  Expect(closes[kPreset] * 10 < closes[k235] * 9,
         "the preset closes less than 235 alone: " + std::to_string(closes[kPreset]) + " vs " +
             std::to_string(closes[k235]));
  for (int mode = 0; mode < kModes; ++mode) {
    Expect(strict[mode] > 10000 && cp[mode] > 0, std::string("reads checked and CP reads: ") + ModeName(mode));
  }
}

// Explicit cases on one world (the preset).
void CheckCases() {
  std::mt19937 r(9);
  {
    // A read outside the pending bytes on their page passes and sees the CPU's latest byte.
    World w(kPreset, 3);
    w.Export(0x1000, 0x40, r);
    w.GuestWrite(0x1100, 4, 0xAABBCCDD, true);  // before the sync point: an ordinary write
    w.SyncPoint(true);
    Expect(w.gate.deferred.load(), "case: the sync point defers");
    w.GuestRead(0x1100, 4, true);
    Expect(w.passed_reads == 1 && w.closes == 0 && w.read_errors == 0,
           "case: the read outside passes and reads the CPU's bytes");
    w.GuestRead(0x1010, 4, true);
    Expect(w.closes == 1 && !w.gate.deferred.load() && w.read_errors == 0,
           "case: the read inside waits for the close and reads the export");
  }
  {
    // A passed write into the pending unit, a draw: 281 uploads in the deferral; the close later
    // merges the export and keeps the CPU's byte.
    World w(kPreset, 4);
    w.Export(0x2000, 0x40, r);
    w.SyncPoint(true);
    w.GuestWrite(0x2800, 8, 0x0102030405060708ull, true);
    Expect(w.passed_writes_pending_unit == 1 && w.gate.deferred.load(),
           "case: the write into the pending unit passes (write-pass all)");
    w.Draw();
    Expect(w.resolves == 1 && w.upload_after_pass == 1 && w.closes == 0 && w.view_errors == 0,
           "case: 281 uploads around the export; the view is the console's");
    w.GuestRead(0x2800, 8, true);
    Expect(w.read_errors == 0 && w.closes == 0, "case: the CPU's bytes read back through the pass");
    w.SyncPoint(false);
    Expect(w.closes == 1 && w.state_errors == 0 && w.guest == w.truth,
           "case: the close merges both; nothing left behind");
  }
  {
    // The same with hazard close: the draw closes the deferral instead.
    World w(kPresetHazardClose, 4);
    w.Export(0x2000, 0x40, r);
    w.SyncPoint(true);
    w.GuestWrite(0x2800, 8, 0x0102030405060708ull, true);
    w.Draw();
    Expect(w.resolves == 0 && w.hazard_closes == 1 && !w.gate.deferred.load() && w.view_errors == 0,
           "case: hazard close ends the deferral at the draw");
  }
  {
    // 278 `on`: the write into a pending unit waits (write-pass off).
    World w(k278, 5);
    w.Export(0x3000, 0x40, r);
    w.SyncPoint(true);
    w.GuestWrite(0x3800, 4, 7, true);
    Expect(w.waits == 1 && w.closes == 1 && w.passed_writes == 0, "case: 278 `on` waits on writes");
  }
  {
    // A write inside the pending bytes waits, then wins over the export.
    World w(kPreset, 6);
    w.Export(0x4000, 0x40, r);
    w.SyncPoint(true);
    w.GuestWrite(0x4008, 4, 0x55555555, true);
    w.GuestRead(0x4008, 4, true);
    Expect(w.waits == 1 && w.read_errors == 0 && w.guest == w.truth,
           "case: a write inside waits for the close, then the CPU's bytes stay");
  }
  {
    // 278 `on` (hot wait, page-limit 32): the 33rd access on one page in a deferral waits.
    World w(k278, 8);
    w.Export(0x6000, 0x40, r);
    w.SyncPoint(true);
    for (int i = 0; i < 32; ++i) w.GuestRead(0x6100 + 4 * uint32_t(i), 4, true);
    Expect(w.passed_reads == 32 && w.closes == 0 && !w.gate.request.load(),
           "case: 32 reads on one page pass (page-limit 32)");
    w.GuestRead(0x6200, 4, true);
    Expect(w.hot_waits == 1 && w.closes == 1 && w.read_errors == 0 && !w.gate.deferred.load(),
           "case: the 33rd waits (hot page) and the close ends the deferral");
  }
  {
    // The preset (hot pass, both limits 100000): the same reads all pass, nothing asks.
    World w(kPreset, 8);
    w.Export(0x6000, 0x40, r);
    w.SyncPoint(true);
    for (int i = 0; i < 200; ++i) w.GuestRead(0x6100 + 4 * uint32_t(i % 64), 4, true);
    Expect(w.passed_reads == 200 && w.closes == 0 && !w.gate.request.load() && w.read_errors == 0,
           "case: the preset lets a guest loop over the page through without a close");
  }
  {
    // A budget: `on pass-limit 4 page-limit 100000`: past 4 passes the next GPU point closes early.
    World w(k278, 9);
    w.s = wt::Parse("on pass-limit 4 page-limit 100000", std::strlen("on pass-limit 4 page-limit 100000"));
    w.Export(0x7000, 0x40, r);
    w.SyncPoint(true);
    for (int i = 0; i < 5; ++i) w.GuestRead(0x7100 + 4 * uint32_t(i), 4, true);
    Expect(w.passed_reads == 5 && w.gate.request.load() && w.closes == 0,
           "case: the fifth pass asks for an early close");
    w.Draw();
    Expect(w.budget_closes == 1 && w.closes == 1 && !w.gate.deferred.load(),
           "case: the draw serves the early close");
  }
  {
    // A GPU read of the pending bytes closes the deferral (235's rule).
    World w(kPreset, 7);
    w.Export(0x5000, 0x40, r);
    w.SyncPoint(true);
    w.GpuRead(0x5020, 16);
    Expect(w.cp_closes == 1 && !w.gate.deferred.load(), "case: a CP read over pending bytes closes");
  }
}
#endif

}  // namespace

int main() {
#if HAVE_FIX282
  CheckCases();
  CheckModel();
  if (failures) {
    std::printf("check-memexport-combined: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: fixes 235, 278 and 281 in one model (fix 282)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("282-halo-reach-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 282 but its preset is missing\n");
    return 1;
  }
  std::printf("check-memexport-combined: fix 282 left out, nothing to check\n");
  return 0;
#endif
}
