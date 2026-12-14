// SPDX-License-Identifier: MIT
// Fix 281 (xbox360ps5/memexport_hazard_upload.hpp): fix 235's pre-flight CPU-write close
// resolved by an upload around the exported bytes. Checked here:
//  (a) the word on fix 278's switch: `hazard upload|close`, default close, part of the
//      settings' equality;
//  (b) a unit split into the parts inside and outside the period's pieces (pieces over the
//      unit's edges, several, none, all);
//  (c) the decision: no snapshot, another read watch (fix 91), a special unit, in that order;
//      a unit whose bytes inside the pieces equal the snapshot resolves, one with a CPU byte
//      inside the exports does not; the snapshot refresh for a later export's new piece;
//  (d) a model of guest memory, the GPU copy and the console's own memory (CPU writes and GPU
//      exports in their order): today's flow (fix 235 closes at the hazard) and fix 281's
//      (uploads around the pieces, closes on any refusal) both keep every draw's GPU view and
//      the final guest memory equal to the console's, over random sequences of exports, CPU
//      writes outside and inside the pending bytes, writes the GPU thread cannot see (an
//      unprotected page), refused units and draws; 281 closes less. Explicit cases: equal and
//      unequal snapshots, a CPU byte inside the exports (closes), no snapshot, a fix 91 unit,
//      an upload and then a later export over the CPU's byte (the export wins) and a CPU write
//      after the last export (the CPU wins, no export lost);
//  (e) the 30 s line word for word, counters starting over;
//  (f) the assembled tree: the pre-flight asks 281 before closing; the unit made valid and
//      watched before its bytes are copied and compared; the refusal path invalidates; the
//      resolved bits cleared by CPU writes, held-back requests and the period's end; the
//      refresh at an export only after a resolve; the switch word and line.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 281, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_hazard_upload.hpp")
#include "xbox360ps5/memexport_hazard_upload.hpp"
#include "xbox360ps5/memexport_wait_touch.hpp"
#define HAVE_FIX281 1
#else
#define HAVE_FIX281 0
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

#if HAVE_FIX281
namespace hu = xbox360ps5::hazard_upload;
namespace mb = xbox360ps5::memexport_batch;
namespace wt = xbox360ps5::wait_on_touch;

void CheckWord() {
  auto p = [](const char* t) { return wt::Parse(t, std::strlen(t)); };
  Expect(!p("on").hazard_upload && p("on hazard upload").hazard_upload &&
             !p("hazard upload hazard close").hazard_upload &&
             p("HAZARD Upload\r\n").hazard_upload && p("hazard upload").not_understood == 0,
         "(a) hazard upload|close, the last wins, any case");
  Expect(p("hazard").not_understood == 1 && p("hazard maybe").not_understood == 2,
         "(a) a malformed word is not understood");
  Expect(p("on") != p("on hazard upload"), "(a) the word is part of the settings' equality");
}

std::string Spans(const std::vector<hu::Span>& v) {
  std::string s;
  for (const hu::Span& x : v) s += std::to_string(x.offset) + "+" + std::to_string(x.length) + " ";
  return s;
}
void CheckSplit() {
  std::vector<hu::Span> in, out;
  std::vector<mb::Piece> pieces = {{0x0F00, 0x200, 0}, {0x1100, 0x10, 0}, {0x1200, 0x100, 0},
                                   {0x1F80, 0x100, 0}};
  hu::SplitUnit(0x1000, 0x1000, pieces, in, out);
  Expect(Spans(in) == "0+256 256+16 512+256 3968+128 ",
         "(b) inside: pieces over the edges and between: " + Spans(in));
  Expect(Spans(out) == "272+240 768+3200 ",
         "(b) outside: the gaps: " + Spans(out));
  hu::SplitUnit(0x3000, 0x1000, pieces, in, out);
  Expect(in.empty() && Spans(out) == "0+4096 ", "(b) no piece: all outside");
  std::vector<mb::Piece> all = {{0x0000, 0x4000, 0}};
  hu::SplitUnit(0x1000, 0x1000, all, in, out);
  Expect(out.empty() && Spans(in) == "0+4096 ", "(b) all inside");
}

void CheckDecision() {
  Expect(hu::Precheck(false, true, true) == hu::kNoSnapshot &&
             hu::Precheck(true, true, true) == hu::kReadWatch &&
             hu::Precheck(true, false, true) == hu::kSpecial &&
             hu::Precheck(true, false, false) == hu::kResolved,
         "(c) no snapshot, then another read watch, then a special unit");
  std::vector<uint8_t> unit(4096, 7), snap(4096, 7);
  std::vector<hu::Span> inside = {{16, 32}, {1000, 8}};
  unit[100] = 9;  // a CPU byte outside the pieces
  Expect(hu::InsideUnchanged(unit.data(), snap.data(), inside), "(c) equal inside: resolves");
  unit[1003] = 9;  // a CPU byte inside the exports
  Expect(!hu::InsideUnchanged(unit.data(), snap.data(), inside),
         "(c) a CPU byte inside the exports: refused");
  std::vector<uint8_t> s2(4096, 1), g2(4096, 2);
  hu::RefreshSnapshot(s2.data(), g2.data(), 0x2000, 0x1000, 0x1FF0, 0x20);
  Expect(s2[0] == 2 && s2[15] == 2 && s2[16] == 1, "(c) refresh over the piece's part in the unit");
}

// ---- (d) the model --------------------------------------------------------------------------
constexpr uint32_t kLog2 = 12, kUnit = 1u << kLog2, kUnits = 6, kSize = kUnits * kUnit;
struct World {
  bool upload = false;
  std::vector<uint8_t> guest, gpu, truth, before, after;
  std::vector<bool> valid, pending, dirty, resolved, has_snap, read_watch, special, no_room;
  std::vector<std::vector<uint8_t>> snap;
  bool hazard = false, resolved_any = false;
  mb::Batch batch;
  uint64_t closes = 0, hazard_closes = 0, resolves = 0, view_errors = 0, held_back_reads = 0;
  uint64_t refused[hu::kRefusalCount] = {};
  explicit World(bool up, uint32_t seed) : upload(up) {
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
  }
  bool InPieces(uint32_t a) const { return batch.Overlaps(a, 1); }
  void MarkDirty(uint32_t u) {
    if (!dirty[u]) {
      dirty[u] = true;
      has_snap[u] = !no_room[u];
      if (has_snap[u]) std::memcpy(snap[u].data(), guest.data() + u * kUnit, kUnit);
    }
    resolved[u] = false;
  }
  void Close() {
    if (batch.empty()) return;
    ++closes;
    mb::MergeCounts counts;
    for (const mb::Piece& p : batch.pieces()) {
      std::memcpy(after.data() + p.offset, gpu.data() + p.start, p.length);
      mb::MergePiece(guest.data() + p.start, before.data() + p.offset, after.data() + p.offset,
                     p.start, p.length, kLog2,
                     [this](uint32_t u) {
                       mb::UnitState s;
                       s.dirty = dirty[u];
                       s.snapshot = dirty[u] && has_snap[u] ? snap[u].data() : nullptr;
                       return s;
                     },
                     counts);
    }
    for (uint32_t u = 0; u < kUnits; ++u) {
      if (dirty[u] && pending[u]) valid[u] = false;  // EndBatchPeriod
      pending[u] = dirty[u] = resolved[u] = has_snap[u] = false;
    }
    batch.Reset();
    hazard = resolved_any = false;
  }
  // A CPU store the GPU thread hears (a write fault, or fix 278's pass path).
  void CpuWrite(uint32_t a, uint8_t v) {
    const uint32_t u = a >> kLog2;
    if (InPieces(a)) Close();  // fix 278 waits for the close (inside the pending bytes)
    if (pending[u]) {
      MarkDirty(u);
      hazard = true;
    }
    valid[u] = false;
    guest[a] = v;
    truth[a] = v;
  }
  // A store into a page a write fault already opened (dirty, not resolved: not watched again).
  bool CpuWriteUnseen(uint32_t a, uint8_t v) {
    const uint32_t u = a >> kLog2;
    if (!dirty[u] || resolved[u] || !pending[u]) return false;
    guest[a] = v;
    truth[a] = v;
    return true;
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
      valid[u] = true;  // MakeRangeValid: watched again
      hu::SplitUnit(u * kUnit, kUnit, batch.pieces(), in, out);
      const uint8_t* copy = guest.data() + u * kUnit;
      if (!hu::InsideUnchanged(copy, snap[u].data(), in)) {
        valid[u] = false;
        ++refused[hu::kCpuInside];
        return false;
      }
      for (const hu::Span& s : out) std::memcpy(gpu.data() + u * kUnit + s.offset, copy + s.offset, s.length);
      resolved[u] = true;
      resolved_any = true;
      ++resolves;
    }
    return true;
  }
  void Preflight() {
    if (batch.empty() || !hazard) return;
    hazard = false;
    if (upload && Resolve()) return;
    ++hazard_closes;
    Close();
  }
  void Request(uint32_t u) {
    if (valid[u]) return;
    if (pending[u]) {  // HoldBackPending
      MarkDirty(u);
      hazard = true;
      ++held_back_reads;
      return;
    }
    std::memcpy(gpu.data() + u * kUnit, guest.data() + u * kUnit, kUnit);
    valid[u] = true;
  }
  void Draw() {
    Preflight();
    for (uint32_t u = 0; u < kUnits; ++u) {
      Request(u);
      if (valid[u] && std::memcmp(gpu.data() + u * kUnit, truth.data() + u * kUnit, kUnit))
        ++view_errors;
    }
  }
  void Export(uint32_t start, uint32_t length, std::mt19937& r) {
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
    }
    for (uint32_t u = start >> kLog2; u <= (start + length - 1) >> kLog2; ++u) valid[u] = true;
  }
};

void RunModel(World& w, uint32_t seed, int steps) {
  std::mt19937 r(seed);
  for (int i = 0; i < steps; ++i) {
    switch (r() % 10) {
      case 0: case 1: case 2: {
        const uint32_t start = (r() % (kSize / 4 - 64)) * 4;
        w.Export(start, 4 * (1 + r() % 64), r);
        break;
      }
      case 3: case 4: case 5: {
        // Outside the pending bytes, in a pending unit when one exists (the false sharing).
        uint32_t a = r() % kSize;
        for (int t = 0; t < 32 && (w.InPieces(a) || !w.pending[a >> kLog2]); ++t) a = r() % kSize;
        w.CpuWrite(a, uint8_t(r()));
        break;
      }
      case 6:
        if (r() % 4 == 0) w.CpuWrite(r() % kSize, uint8_t(r()));  // anywhere, inside too
        break;
      case 7:
        if (r() % 3 == 0) w.CpuWriteUnseen(r() % kSize, uint8_t(r()));
        break;
      default:
        w.Draw();
        break;
    }
  }
  w.Close();
}

void CheckModel() {
  uint64_t closes_today = 0, closes_281 = 0, resolves = 0, inside_refusals = 0;
  for (uint32_t seed = 1; seed <= 400; ++seed) {
    for (int mode = 0; mode < 2; ++mode) {
      World w(mode == 1, seed);
      std::mt19937 flags(seed * 7919);
      for (uint32_t u = 0; u < kUnits; ++u) {
        w.read_watch[u] = flags() % 23 == 0;
        w.special[u] = flags() % 29 == 0;
        w.no_room[u] = flags() % 31 == 0;
      }
      RunModel(w, seed, 300);
      if (w.view_errors || w.guest != w.truth) {
        Expect(false, std::string("(d) ") + (mode ? "fix 281" : "today") + ", seed " +
                          std::to_string(seed) + ": " + std::to_string(w.view_errors) +
                          " draws saw a stale byte, final memory " +
                          (w.guest == w.truth ? "right" : "WRONG"));
        return;
      }
      (mode ? closes_281 : closes_today) += w.hazard_closes;
      if (mode) {
        resolves += w.resolves;
        inside_refusals += w.refused[hu::kCpuInside];
      }
    }
  }
  Expect(resolves > 1000 && closes_281 * 2 < closes_today && inside_refusals > 0,
         "(d) 281 resolves, closes less than today, and still refuses CPU bytes inside: " +
             std::to_string(resolves) + " resolves, hazard closes " +
             std::to_string(closes_281) + " vs " + std::to_string(closes_today) +
             ", inside refusals " + std::to_string(inside_refusals));
  std::printf("model: 800 runs; hazard closes today %llu, with 281 %llu (%llu units uploaded, "
              "%llu refused for a CPU byte inside)\n",
              static_cast<unsigned long long>(closes_today),
              static_cast<unsigned long long>(closes_281),
              static_cast<unsigned long long>(resolves),
              static_cast<unsigned long long>(inside_refusals));
}

// Explicit cases on one world (281 on unless said).
void CheckCases() {
  std::mt19937 r(5);
  {
    // Equal snapshot: an export, a CPU byte next to it in the same unit, a draw: no close; the
    // draw sees both; the final memory is the console's.
    World w(true, 11);
    w.Export(0x1100, 0x40, r);
    w.CpuWrite(0x1800, 0xAB);
    w.Draw();
    Expect(w.hazard_closes == 0 && w.resolves == 1 && w.view_errors == 0,
           "(d) equal snapshot: resolved, no close, the draw sees the CPU byte and the export");
    w.Close();
    Expect(w.guest == w.truth, "(d) equal snapshot: final memory");
  }
  {
    // A CPU byte inside the exports (an opened page, unseen): refused, closed; CPU wins.
    World w(true, 12);
    w.Export(0x1100, 0x40, r);
    w.CpuWrite(0x1800, 0x01);  // opens the page (dirty)
    Expect(w.CpuWriteUnseen(0x1104, 0x77), "(d) unseen write");
    w.Draw();
    Expect(w.refused[hu::kCpuInside] == 1 && w.hazard_closes == 1 && w.view_errors == 0 &&
               w.guest == w.truth && w.guest[0x1104] == 0x77,
           "(d) a CPU byte inside the exports: closes, the CPU's byte wins");
  }
  {
    World w(true, 13);
    w.no_room[1] = true;
    w.Export(0x1100, 0x40, r);
    w.CpuWrite(0x1800, 0x02);
    w.Draw();
    Expect(w.refused[hu::kNoSnapshot] == 1 && w.hazard_closes == 1 && w.view_errors == 0,
           "(d) no snapshot: closes as today");
  }
  {
    World w(true, 14);
    w.read_watch[1] = true;
    w.Export(0x1100, 0x40, r);
    w.CpuWrite(0x1800, 0x03);
    w.Draw();
    Expect(w.refused[hu::kReadWatch] == 1 && w.hazard_closes == 1 && w.view_errors == 0,
           "(d) a fix 91 unit: closes as today");
  }
  {
    // An upload, then a later export over the CPU's byte (the export wins: it came later), and
    // a CPU write after the last export elsewhere in the unit (the CPU wins); no export lost.
    World w(true, 15);
    std::mt19937 all(1);  // every dword exported (no sparse skip)
    w.Export(0x1100, 0x40, r);
    w.CpuWrite(0x1200, 0x55);
    w.Draw();  // resolved
    std::vector<uint8_t> export_value(4);
    w.Export(0x1200, 0x10, all);
    std::memcpy(export_value.data(), w.truth.data() + 0x1200, 4);
    w.CpuWrite(0x1300, 0x66);  // after the last export, outside
    w.Draw();
    w.Close();
    Expect(w.hazard_closes == 0 && w.resolves == 2 && w.view_errors == 0 &&
               w.guest == w.truth && std::memcmp(w.guest.data() + 0x1200, export_value.data(), 4) == 0 &&
               w.guest[0x1300] == 0x66,
           "(d) upload, later export over the CPU's byte wins, a later CPU byte wins, nothing "
           "lost");
  }
  {
    // Without the refresh, the later export would lose to the CPU's older byte: the model
    // without it shows the loss (guards the refresh).
    World w(true, 16);
    std::mt19937 all(3);
    w.Export(0x1100, 0x40, r);
    w.CpuWrite(0x1200, 0x55);
    w.Draw();
    w.resolved_any = false;  // as if the refresh were missing
    w.Export(0x1200, 0x10, all);
    w.Close();
    Expect(w.guest != w.truth, "(d) the refresh matters: without it a later export is lost");
  }
}

void CheckLine() {
  hu::Counters c;
  c.hazards = 600;
  c.hazards_uploaded = 590;
  c.hazards_closed = 10;
  c.units_uploaded = 591;
  c.bytes_uploaded = 591 * 3584;
  c.regions = 1200;
  c.refused[hu::kCpuInside] = 4;
  c.refused[hu::kReadWatch] = 1;
  c.no_units = 5;
  c.refreshed = 7;
  const std::string line = hu::Line(c, 30.0);
  Expect(line ==
             "Memexport hazard upload (fix 281), last 30 s: pre-flight CPU-write hazards 600: "
             "uploaded instead of closing 590, closed 10; units uploaded 591 (2068.5 KiB in 1200 "
             "regions); closed because of: no snapshot 0, another read watch (fix 91) 1, an "
             "unwatched, checked or GPU-only unit 0, a CPU byte inside the exports 4, no upload "
             "buffer 0, too many units 0, no unit to resolve 5; snapshots refreshed for later "
             "exports 7",
         "(e) the line: " + line);
  Expect(c.hazards == 0 && c.refused[hu::kCpuInside] == 0, "(e) the counters start over");
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(f) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}
void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vsm = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_shared_memory.cc");
  const std::string sm = ReadText(".deps/xenia-canary/src/xenia/gpu/shared_memory.cc");
  const std::string mem = ReadText(".deps/xenia-canary/src/xenia/memory.cc");
  Expect(!vk.empty() && !vsm.empty() && !sm.empty() && !mem.empty(), "(f) the tree's files");
  InOrder(vk,
          {"} else if (shared_memory_->BatchHazard() && !MemexportHazardUpload()) {",
           "preflight = mb::kPreflightCpu;"},
          "the pre-flight asks 281 before closing");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportHazardUpload() {"),
          {"++hz_counters_.hazards;", "if (!hz_on_) {", "return false;", "BeginSubmission(true)",
           "shared_memory_->TakeBatchHazardUnits(hz_units_);", "if (hz_units_.empty()) {",
           "shared_memory_->SetBatchHazard();", "kMaxUnitsPerPreflight",
           "UploadBatchUnitAround(", "return refuse(why);", "++hz_counters_.hazards_uploaded;",
           "return true;"},
          "the resolve: switch, units, each unit, any refusal closes");
  InOrder(Body(vsm, "uint32_t VulkanSharedMemory::UploadBatchUnitAround("),
          {"hu::SplitUnit(", "Use(Usage::kTransferDestination", "SubmitBarriers(true);",
           "RequestPartial(", "return hu::kNoBuffer;", "xe::global_critical_region::Acquire();",
           "BatchUnitState(unit);", "hu::Precheck(", "PhysicalReadWatchedByOthers(",
           "BatchUnitSpecial(unit)", "return pre;", "MakeRangeValid(unit_start, unit_size, true);",
           "std::memcpy(mapping, memory().TranslatePhysical(unit_start), unit_size);",
           "hu::InsideUnchanged(mapping, state.snapshot, hazard_inside_)",
           "InvalidateBatchUnit(unit);", "return hu::kCpuInside;", "SetBatchResolved(unit);",
           "for (const hu::Span& span : hazard_outside_) {", "CmdVkCopyBuffer(", "return hu::kResolved;"},
          "valid and watched before the copy, compared, then only the outside spans go up");
  InOrder(Body(sm, "void SharedMemory::NoteBatchCpuWrite("),
          {"MarkBatchDirty(unit);", "ClearUnitBit(batch_resolved_bits_, unit);",
           "batch_hazard_.store(true"},
          "a CPU write clears the resolved bit");
  InOrder(Body(sm, "unsigned int SharedMemory::HoldBackPending("),
          {"MarkBatchDirty(unit);", "ClearUnitBit(batch_resolved_bits_, unit);"},
          "a held-back unit is not resolved");
  InOrder(Body(sm, "uint32_t SharedMemory::EndBatchPeriod("),
          {"ClearAll(batch_resolved_bits_);", "batch_resolved_any_.store(false"},
          "the period's end clears the resolved units");
  InOrder(Body(sm, "void SharedMemory::TakeBatchHazardUnits("),
          {"global_critical_region_.Acquire();", "batch_hazard_.store(false",
           "batch_dirty_bits_[i]", "batch_pending_bits_[i]", "~__atomic_load_n(&batch_resolved_bits_[i]"},
          "the hazard units: dirty, pending, not resolved; the hazard cleared first");
  InOrder(Body(sm, "bool SharedMemory::BatchUnitSpecial("),
          {"unwatched_bits_", "checked_bits_", "gpu_only_bits_"}, "special units");
  InOrder(vk,
          {"shared_memory_->SetBatchPending(range.start, range.length);",
           "if (shared_memory_->BatchResolvedAny()) {",
           "shared_memory_->RefreshBatchSnapshots(piece.start, piece.length);",
           "for (const mb::Piece& piece : mb_fresh_) {"},
          "the refresh at an export, only after a resolve, before the before copies");
  InOrder(Body(mem, "bool PhysicalHeap::ReadWatchedByOthers("),
          {"global_critical_region_.Acquire();", "flags.notify_on_read & flags.other_read & bit"},
          "fix 91's read watch is another read watch");
  Expect(vk.find("hz_on_ = on && wt_settings_.hazard_upload;") != std::string::npos &&
             vk.find("XELOGW(\"{}\", xbox360ps5::hazard_upload::Line(hz_counters_, window));") !=
                 std::string::npos &&
             vk.find("(fix 281) {}; {} words not understood") != std::string::npos,
         "(f) only while 278 is on; the line every 30 s; the switch line names the word");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX281
  CheckWord();
  CheckSplit();
  CheckDecision();
  CheckModel();
  CheckCases();
  CheckLine();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-hazard-upload: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: memexport hazard upload (fix 281)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("281-memexport-hazard-upload") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 281 but memexport_hazard_upload.hpp is missing\n");
    return 1;
  }
  std::printf("check-memexport-hazard-upload: fix 281 left out, nothing to check\n");
  return 0;
#endif
}
