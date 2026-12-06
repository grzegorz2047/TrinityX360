// SPDX-License-Identifier: MIT
// Fix 293: memory-export draws without a render pass break each (xbox360ps5/export_passes.hpp).
// Checked here:
//  (a) the words of export-passes.txt and the switch line;
//  (b) the range sets (merge, touch, overlap edges, the cap);
//  (c) the draw-to-draw rule: every refusal on its own case, then a model: random draws and
//      other uses of one buffer; the draws a barrier window holds run in reverse (the GPU may
//      overlap them) and the result must equal running everything in order. Wrong skips show;
//  (d) the "before" copies ahead: periods by number after the swap, last frame's ranges;
//  (e) the counters' lines, exact;
//  (f) the tree: fix 235's batch takes ranges ahead without counting an export; the shared
//      memory's merge (UseForDraw, the whole-buffer barrier for any other use); the processor's
//      draw path, the period's opening, the passes counted, the switch read and the frame.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 293, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/export_passes.hpp")
#include "xbox360ps5/export_passes.hpp"
#endif

#if defined(XBOX360PS5_FIX293_EXPORT_PASSES)
#define HAVE_FIX293 1
#else
#define HAVE_FIX293 0
#endif
// Fix 294 (check-export-in-pass.cpp) adds a line and changes a few strings in the tree; this check
// takes either tree.
#if defined(XBOX360PS5_FIX294_EXPORT_IN_PASS)
constexpr size_t k294Lines = 1;
#define WITH_294(with, without) with
#else
constexpr size_t k294Lines = 0;
#define WITH_294(with, without) without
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
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

#if HAVE_FIX293
namespace ep = xbox360ps5::export_passes;

ep::Settings P(const char* t) { return ep::Parse(t, std::strlen(t)); }

void CheckWords() {
  const ep::Settings d = P("");
  Expect(!d.merge && !d.ahead && !d.count && d.period_s == 30 && !d.lines(), "(a) defaults: all off");
  Expect(P("on").merge && P("on").ahead && P("1").merge && !P("on off").merge && !P("on 0").ahead,
         "(a) on/off set and clear both");
  Expect(P("barriers merge").merge && !P("barriers merge").ahead && !P("barriers merge barriers each").merge,
         "(a) barriers merge|each");
  Expect(P("BEFORE Ahead").ahead && !P("before ahead before each").ahead, "(a) before ahead|each, any case");
  Expect(P("count on").count && P("count on").lines() && !P("count on count 0").count, "(a) count");
  Expect(P("period 1").period_s == 5 && P("period 9999").period_s == 600 && P("period 45").period_s == 45,
         "(a) period clamped 5-600");
  Expect(P("barriers maybe # merge\nfoo").not_understood == 3 && !P("barriers maybe # merge\nfoo").merge,
         "(a) words not understood, comments");
  Expect(P("on") != P("") && P("on") == P("barriers merge before ahead"), "(a) equality");
  Expect(ep::SwitchLine(P(""), "no export-passes.txt (off)") ==
             "Export passes (fix 293): barriers each (as before), before copies each (as before); 0 words "
             "not understood; from no export-passes.txt (off)",
         "(a) the line, off: " + ep::SwitchLine(P(""), "no export-passes.txt (off)"));
  Expect(ep::SwitchLine(P("on period 60"), "/x/export-passes.txt") ==
             "Export passes (fix 293): barriers merge (none between draws that cannot see each other's "
             "bytes), before copies ahead (at a period's start, for the ranges its number exported last "
             "frame), lines every 60 s; 0 words not understood; from /x/export-passes.txt",
         "(a) the line, on: " + ep::SwitchLine(P("on period 60"), "/x/export-passes.txt"));
  Expect(ep::LoadSwitch("no-such-dir/export-passes.txt", nullptr) == ep::Settings(), "(a) no file: off");
}

void CheckRanges() {
  ep::RangeSet s;
  s.Add(100, 10);
  s.Add(200, 10);
  s.Add(110, 5);  // touches the first: merged
  Expect(s.size() == 2 && s.spans()[0] == std::make_pair(uint64_t(100), uint64_t(115)), "(b) touching ranges merge");
  Expect(s.Overlaps(114, 1) && !s.Overlaps(115, 85) && s.Overlaps(199, 2) && !s.Overlaps(210, 5) &&
             !s.Overlaps(0, 100) && s.Overlaps(0, 101) && !s.Overlaps(105, 0),
         "(b) overlap edges (half-open), empty ranges");
  s.Add(90, 200);  // covers both
  Expect(s.size() == 1 && s.spans()[0] == std::make_pair(uint64_t(90), uint64_t(290)), "(b) a range over several");
  s.Add(0xFFFFFFF0u, 0x10);
  Expect(s.Overlaps(0xFFFFFFFFu, 1), "(b) the top of the address space");
  ep::RangeSet t;
  t.Add(200, 10);
  t.Add(190, 10);  // ends where the stored one starts: merged
  Expect(t.size() == 1 && t.spans()[0] == std::make_pair(uint64_t(190), uint64_t(210)),
         "(b) a range ending at a stored one's start merges");
  ep::RangeSet many;
  for (uint32_t i = 0; i < ep::RangeSet::kMax; ++i) many.Add(i * 16, 4);
  Expect(many.full() && many.size() == ep::RangeSet::kMax, "(b) the cap");
}

ep::Range R(uint32_t s, uint32_t l) { return {s, l}; }

void CheckRule() {
  {
    ep::DrawBarriers b;  // nothing known of earlier reads: an export keeps its barrier
    const ep::Range w = R(0, 64);
    Expect(b.TrySkip(&w, 1, nullptr, 0, false, true) == ep::kForeignRead, "(c) the first export after the start");
    b.AfterBarrier();
    b.Record(&w, 1, nullptr, 0, false);
    const ep::Range w2 = R(64, 64), r2 = R(1000, 16);
    Expect(b.TrySkip(&w2, 1, &r2, 1, false, true) == ep::kSkipped, "(c) a second export, disjoint: skipped");
    const ep::Range r3 = R(60, 8);
    Expect(b.TrySkip(nullptr, 0, &r3, 1, false, true) == ep::kReadAfterWrite, "(c) read after write");
    const ep::Range w4 = R(100, 4);
    Expect(b.TrySkip(&w4, 1, nullptr, 0, false, true) == ep::kWriteAfterWrite, "(c) write after write");
    const ep::Range w5 = R(1008, 4);
    Expect(b.TrySkip(&w5, 1, nullptr, 0, false, true) == ep::kWriteAfterRead, "(c) write after read");
    const ep::Range r6 = R(5000, 4);
    Expect(b.TrySkip(nullptr, 0, &r6, 1, true, true) == ep::kUnknownReads, "(c) unknown reads");
    Expect(b.TrySkip(nullptr, 0, &r6, 1, false, false) == ep::kNotAfterDraw, "(c) after another use");
    Expect(b.TrySkip(nullptr, 0, &r6, 1, false, true) == ep::kSkipped, "(c) a read elsewhere: skipped");
    b.NoteForeignRead();
    const ep::Range w7 = R(9000, 4);
    Expect(b.TrySkip(&w7, 1, nullptr, 0, false, true) == ep::kForeignRead &&
               b.TrySkip(nullptr, 0, &r6, 1, false, true) == ep::kSkipped,
           "(c) after a copy's read: a write keeps its barrier, a read does not");
    Expect(b.has_writes(), "(c) writes deferred");
    b.AfterBarrier();
    Expect(!b.has_writes() && b.read().empty() && !b.foreign_read(), "(c) the barrier clears all");
    const ep::Range r8 = R(7000, 4);
    b.Record(nullptr, 0, &r8, 1, true);  // a kept draw whose pixel shader reads the buffer
    const ep::Range w8 = R(9100, 4);
    Expect(b.TrySkip(&w8, 1, nullptr, 0, false, true) == ep::kForeignRead,
           "(c) after a draw with unknown reads: a write keeps its barrier");
  }
  {
    ep::DrawBarriers b;
    b.AfterBarrier();
    for (uint32_t i = 0; i < ep::RangeSet::kMax; ++i) {
      const ep::Range r = R(i * 16, 4);
      Expect(b.TrySkip(nullptr, 0, &r, 1, false, true) == ep::kSkipped, "(c) reads fill the set");
    }
    const ep::Range r = R(1 << 20, 4);
    Expect(b.TrySkip(nullptr, 0, &r, 1, false, true) == ep::kFull, "(c) a full set keeps the barrier");
  }
  for (uint32_t n = 0; n < ep::kRefusals; ++n) Expect(std::string(ep::RefusalName(n)) != "?", "(c) names");
}

// The model: one buffer of kCells cells. A draw reads some ranges and writes some (each written
// cell becomes a mix of its draw number and the values it read). Other uses (a copy reading,
// an upload writing) behave as VulkanSharedMemory::Use with the merge: a barrier over all when
// draws wrote, a foreign read noted. The "GPU" runs each barrier window's draws in reverse.
constexpr uint32_t kCells = 96;
struct Op {
  bool draw = true;
  bool upload = false;  // not a draw: true = writes (an upload), false = reads (a copy)
  std::vector<ep::Range> reads, writes;
  std::vector<ep::Range> hidden;  // reads the rule is not told of (a pixel shader's fetches)
  uint32_t id = 0;
};
uint32_t Mix(uint32_t a, uint32_t b) { return (a * 2654435761u) ^ (b + 0x9E3779B9u + (a << 6) + (a >> 2)); }
void Run(const Op& op, std::vector<uint32_t>& mem, std::vector<uint32_t>& copied) {
  uint32_t acc = op.id;
  for (const ep::Range& r : op.reads)
    for (uint32_t c = r.start; c < r.start + r.length; ++c) acc = Mix(acc, mem[c]);
  for (const ep::Range& r : op.hidden)
    for (uint32_t c = r.start; c < r.start + r.length; ++c) acc = Mix(acc, mem[c]);
  if (!op.draw && !op.upload) {
    copied.push_back(Mix(acc, op.id));  // sorted before the comparison: copies may overlap
    return;
  }
  for (const ep::Range& w : op.writes)
    for (uint32_t c = w.start; c < w.start + w.length; ++c) mem[c] = Mix(acc, c);
}
ep::Range RandomRange(std::mt19937& rng) {
  const uint32_t len = 1 + rng() % 6, start = rng() % (kCells - len);
  return {start, len};
}

void CheckModel() {
  std::mt19937 rng(293);
  uint64_t skipped = 0, kept = 0, ops_total = 0;
  for (int run = 0; run < 3000; ++run) {
    std::vector<Op> ops;
    const int n = 4 + int(rng() % 24);
    for (int i = 0; i < n; ++i) {
      Op op;
      op.id = uint32_t(i + 1);
      const uint32_t kind = rng() % 10;
      if (kind == 0) {
        op.draw = false;
        op.upload = true;
        op.writes.push_back(RandomRange(rng));
      } else if (kind == 1) {
        op.draw = false;
        op.reads.push_back(RandomRange(rng));
      } else {
        const uint32_t reads = rng() % 3, writes = rng() % 3;
        for (uint32_t k = 0; k < reads; ++k) op.reads.push_back(RandomRange(rng));
        for (uint32_t k = 0; k < writes; ++k) op.writes.push_back(RandomRange(rng));
        if (rng() % 8 == 0) op.hidden.push_back(RandomRange(rng));
      }
      ops.push_back(op);
    }
    std::vector<uint32_t> mem_in_order(kCells), copied_in_order;
    for (uint32_t c = 0; c < kCells; ++c) mem_in_order[c] = c * 7 + 1;
    std::vector<uint32_t> mem_gpu = mem_in_order, copied_gpu;
    for (const Op& op : ops) Run(op, mem_in_order, copied_in_order);
    // The merge's decisions, in order; windows of draws between barriers run in reverse.
    ep::DrawBarriers b;
    bool last_draw = false;  // the buffer's last use: a draw or another use
    std::vector<const Op*> window;
    auto flush = [&]() {
      for (auto it = window.rbegin(); it != window.rend(); ++it) Run(**it, mem_gpu, copied_gpu);
      window.clear();
    };
    for (const Op& op : ops) {
      ++ops_total;
      if (!op.draw) {
        // Use(): a barrier when draws wrote (or reads mixed with a write); copies are ordered
        // after it. Without draw writes, a copy's read is unordered with later draws (noted).
        if (b.has_writes() || op.upload || !b.read().empty()) {
          flush();
          b.AfterBarrier();
          Run(op, mem_gpu, copied_gpu);
        } else {
          window.push_back(&op);  // no barrier: unordered with the draws after it
        }
        if (!op.upload) b.NoteForeignRead();
        last_draw = false;
        continue;
      }
      const bool unknown = !op.hidden.empty();
      const ep::Refusal r = b.TrySkip(op.writes.data(), op.writes.size(), op.reads.data(),
                                      op.reads.size(), unknown, last_draw);
      if (r != ep::kSkipped) {
        flush();
        b.AfterBarrier();
        b.Record(op.writes.data(), op.writes.size(), op.reads.data(), op.reads.size(), unknown);
        ++kept;
      } else {
        ++skipped;
      }
      window.push_back(&op);
      last_draw = true;
    }
    flush();
    std::sort(copied_gpu.begin(), copied_gpu.end());
    std::sort(copied_in_order.begin(), copied_in_order.end());
    Expect(mem_gpu == mem_in_order && copied_gpu == copied_in_order,
           "(c) model run " + std::to_string(run) + ": a skipped barrier changed the result");
    if (failures > 5) return;
  }
  Expect(skipped > ops_total / 10 && kept > ops_total / 10, "(c) the model skips some and keeps some");
  std::printf("  model: %llu operations, %llu barriers left out, %llu kept\n", (unsigned long long)ops_total,
              (unsigned long long)skipped, (unsigned long long)kept);
}

void CheckPredictor() {
  ep::Predictor p;
  Expect(p.Ahead(0).empty(), "(d) nothing known at first");
  const ep::Range a[] = {R(0x1000, 0x100), R(0x2000, 0x40)};
  const ep::Range b[] = {R(0x8000, 0x200)};
  Expect(p.OnPeriodOpen() == 0, "(d) the first period after the start");
  p.OnExport(a, 2);
  p.OnExport(a, 1);  // again: merged
  Expect(p.OnPeriodOpen() == 1, "(d) the second");
  p.OnExport(b, 1);
  p.OnSwap();
  Expect(p.Ahead(0).size() == 2 && p.Ahead(0)[0].start == 0x1000 && p.Ahead(0)[0].length == 0x100 &&
             p.Ahead(0)[1].start == 0x2000 && p.Ahead(1).size() == 1 && p.Ahead(1)[0].length == 0x200 &&
             p.Ahead(2).empty(),
         "(d) last frame's ranges by period number");
  Expect(p.OnPeriodOpen() == 0 && p.Ahead(0).size() == 2, "(d) the next frame's period 0 gets them");
  p.OnExport(b, 1);
  p.OnSwap();  // period 1 did not open this frame: forgotten
  Expect(p.Ahead(0).size() == 1 && p.Ahead(0)[0].start == 0x8000 && p.Ahead(1).empty(),
         "(d) what the period exported this frame only");
  for (uint32_t i = 0; i < ep::Predictor::kPeriods + 2; ++i) p.OnPeriodOpen();
  p.OnExport(a, 2);  // past the last remembered period: not kept
  p.OnSwap();
  Expect(p.Ahead(ep::Predictor::kPeriods + 1).empty() && p.Ahead(0).empty(), "(d) periods past the table");
  p.Clear();
  Expect(p.Ahead(0).empty() && p.opened() == 0, "(d) clear");
}

void CheckLines() {
  ep::Counters c;
  c.frames = 600;
  c.passes = 600 * 270;
  c.passes_after_barriers = 600 * 262;
  c.export_draws = 600 * 260;
  c.before_copies = 600 * 250;
  c.barrier_draws = 600 * 355;
  c.refused[ep::kSkipped] = 600 * 300;
  c.refused[ep::kReadAfterWrite] = 600 * 50;
  c.refused[ep::kForeignRead] = 600 * 5;
  c.ahead_periods = 600 * 4;
  c.ahead_refused = 0;
  c.ahead_ranges = 600 * 240;
  c.ahead_bytes = 600 * 1024 * 512;
  const auto off = ep::Lines(c, 30.0, P("count on"));
  Expect(off.size() == 1 + k294Lines &&
             off[0] ==
                 "Export passes (fix 293), last 30 s (barriers each, before copies each): 600 frames; render "
                 "passes begun 270.0 a frame, 262.0 of them after barriers ended one; batched exports 260.0 a "
                 "frame, 250.0 with a \"before\" copy",
         "(e) the first line: " + (off.empty() ? std::string() : off[0]));
  const auto on = ep::Lines(c, 30.0, P("on"));
  Expect(on.size() == 3 + k294Lines &&
             on[1] == "Export passes (fix 293): draws a frame 355.0, barrier left out 300.0, kept 55.0 (read after "
                      "write 50.0, after a copy's read 5.0)" &&
             on[2] == "Export passes (fix 293): before copies ahead in 4.0 periods a frame (0.0 refused: no room), "
                      "240.0 ranges and 512.0 KiB a frame",
         "(e) the merge's and the ahead lines: " + (on.size() >= 3 ? on[1] + " | " + on[2] : std::string()));
  const auto none = ep::Lines(ep::Counters(), 30.0, P("barriers merge"));
  Expect(none.size() == 2 + k294Lines && Has(none[1], "kept 0.0 (none)"), "(e) nothing counted");
}

std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
bool InOrder(const std::string& text, const std::vector<std::string>& parts, size_t from = 0) {
  size_t at = from;
  if (at == std::string::npos) return false;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      std::printf("  missing or out of order: %s\n", p.c_str());
      return false;
    }
    at = next + p.size();
  }
  return true;
}

void CheckTree() {
  const std::string mb = ReadText("include/xbox360ps5/memexport_batch.hpp");
  Expect(InOrder(Body(mb, "  void Add(const Range* ranges, size_t count, uint64_t now_ns,"),
                 {"bool is_export = true) {", "if (fresh) fresh->push_back(p);", "if (!is_export) return;",
                  "if (!exports_) first_ns_ = now_ns;", "++exports_;"}),
         "(f) fix 235's Add: ranges ahead are pending, not an export");
  const std::string smh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_shared_memory.h");
  const std::string sm = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_shared_memory.cc");
  Expect(Has(smh, "#include \"xbox360ps5/export_passes.hpp\"  // fix 293") &&
             Has(smh, "bool ep_merge_ = false;                                // fix 293"),
         "(f) the shared memory's header: merge off");
  Expect(InOrder(Body(sm, "void VulkanSharedMemory::Use(Usage usage,"),
                 {"if (ep_merge_ && ep_barriers_.has_writes()) {", "PushDrawMergeBarrier(usage);",
                  "ep_barriers_.NoteForeignRead();", "return;",
                  "if (ep_merge_ && (last_usage_ != usage || last_written_range_.second)) {",
                  "ep_barriers_.AfterBarrier();", "if (ep_merge_ && usage == Usage::kRead) {",
                  "ep_barriers_.NoteForeignRead();", "if (last_usage_ != usage || last_written_range_.second) {"}),
         "(f) Use: any other use waits for deferred draw writes, its reads noted");
  Expect(InOrder(Body(sm, "void VulkanSharedMemory::PushDrawMergeBarrier(Usage usage) {"),
                 {"GetUsageMasks(last_usage_,", "GetUsageMasks(Usage::kRead,", "GetUsageMasks(Usage::kGuestDrawReadWrite,",
                  "buffer_, 0, VK_WHOLE_SIZE, src_stage_mask | read_stage_mask | write_stage_mask,",
                  "ep_barriers_.AfterBarrier();"}),
         "(f) the merge's barrier: the whole buffer, from every draw access");
  Expect(InOrder(Body(sm, "xbox360ps5::export_passes::Refusal VulkanSharedMemory::UseForDraw("),
                 {"if (!ep_merge_) {", "Use(usage, written);", "return ep::kMergeOff;",
                  "ep_barriers_.TrySkip(writes, write_count, reads, read_count, unknown_reads, after_draw);",
                  "if (refusal == ep::kSkipped) {", "return refusal;",
                  "if (ep_barriers_.has_writes() || !ep_barriers_.read().empty()) {", "PushDrawMergeBarrier(usage);",
                  "ep_merge_ = false;", "Use(usage, written);", "ep_merge_ = true;",
                  "ep_barriers_.Record(writes, write_count, reads, read_count, unknown_reads);"}),
         "(f) UseForDraw: off as before; the skip; else the barrier, then the draw recorded");
  Expect(InOrder(Body(sm, "void VulkanSharedMemory::SetDrawMerge(bool on) {"),
                 {"PushDrawMergeBarrier(last_usage_);", "ep_merge_ = on;", "ep_barriers_.AfterBarrier();",
                  "ep_barriers_.NoteForeignRead();"}),
         "(f) leaving the merge gives the deferred draws their barrier");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(Has(vh, "#include \"xbox360ps5/export_passes.hpp\"  // fix 293") && Has(vh, "bool ep_lines_ = false;"),
         "(f) the processor's header");
  const std::string draw = Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(");
  Expect(InOrder(draw, {WITH_294("if (XE_UNLIKELY(ep_lines_)) {  // fixes 293, 294: what the draw reads",
                                 "if (XE_UNLIKELY(ep_settings_.merge)) {  // fix 293: what the draw reads"),
                        WITH_294("ep_reads_.push_back({vfetch_addresses[i] << 2, vfetch_sizes[i] << 2,",
                                 "ep_reads_.push_back({vfetch_addresses[i] << 2, vfetch_sizes[i] << 2});"),
                        "if (!shared_memory_->RequestRange(vfetch_addresses[i] << 2,",
                        "const bool ep_opens = mb_batch_.empty();", "if (XE_UNLIKELY(ep_settings_.ahead)) {",
                        "if (ep_opens) {", "ep_predictor_.OnPeriodOpen();", "mb_batch_.WouldExceed(ep_all_.data(),",
                        "!shared_memory_->ReserveBatchSnapshots(ep_all_.data(), ep_all_.size())",
                        "shared_memory_->RequestRange(ep_all_[i].start, ep_all_[i].length);",
                        "&mb_fresh_, false);", "shared_memory_->SetBatchPending(ep_all_[i].start, ep_all_[i].length);",
                        "ep_predictor_.OnExport(ranges.data(), ranges.size());",
                        "const size_t ep_fresh_before = mb_fresh_.size();",
                        "mb_batch_.Add(ranges.data(), ranges.size(), xbox360ps5::frame_cost::NowNs(),",
                        "for (const mb::Piece& piece : mb_fresh_) {", "SubmitBarriers(true);",
                        "shared_memory_->SetDrawMerge(ep_settings_.merge);",
                        WITH_294("ep_writes_.push_back({range.base_address_dwords << 2, range.size_bytes,",
                                 "ep_writes_.push_back({range.base_address_dwords << 2, range.size_bytes});"),
                        "PrimitiveProcessor::ProcessedIndexBufferType::kGuestDMA) {",
                        "primitive_processing_result.guest_index_base,",
                        "pixel_shader->constant_register_map().vertex_fetch_bitmap",
                        "ep_unknown = ep_unknown || bits != 0;",
                        "shared_memory_->UseForDraw(", "} else\n#endif\n  if (memexport_extent_start < memexport_extent_end) {",
                        "SubmitBarriersAndEnterRenderTargetCacheRenderPass("}),
         "(f) the draw: reads, the period's opening ahead, the export's own copy, the barrier");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::SubmitBarriersAndEnterRenderTargetCacheRenderPass("),
                 {"const bool ep_was_open = current_render_pass_ != VK_NULL_HANDLE;", "SubmitBarriers(false);",
                  "const bool ep_barriers_ended = ep_was_open && current_render_pass_ == VK_NULL_HANDLE;",
                  "if (current_render_pass_ == render_pass &&", "EndRenderPass();", "if (XE_UNLIKELY(ep_lines_)) {",
                  "++ep_counters_.passes;", "current_render_pass_ = render_pass;", "CmdVkBeginRenderPass("}),
         "(f) a pass begun counted, after barriers or not");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::ExportPassesRefresh() {"),
                 {"now - ep_checked_ < std::chrono::seconds(1)",
                  "ep::LoadSwitch(XBOX360PS5_DATA_ROOT \"/export-passes.txt\", &from);",
                  "XELOGW(\"{}\", ep::SwitchLine(next, from));", "ep_predictor_.Clear();", "ep_lines_ = next.lines();",
                  "ep_counters_ = ep::Counters();", "ep::Lines(ep_counters_, seconds, ep_settings_)"}),
         "(f) the switch once a second, the lines every period");
  Expect(InOrder(vk, {"GpuTimeRefresh();  // fix 290", "ExportPassesRefresh();  // fix 293"},
                 vk.find("bool VulkanCommandProcessor::EndSubmission(bool is_swap) {")) &&
             InOrder(vk, {"closed_frame_submissions_[(frame_current_++) % kMaxFramesInFlight] =",
                          "++ep_counters_.frames;  // fix 293", "ep_predictor_.OnSwap();"}),
         "(f) read at every submission end; the swap counts a frame and the periods");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX293
  CheckWords();
  CheckRanges();
  CheckRule();
  CheckModel();
  CheckPredictor();
  CheckLines();
  CheckTree();
  if (failures) {
    std::printf("check-export-passes: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: export passes (fix 293)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("293-export-pass-merge") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 293 but export_passes.hpp is missing\n");
    return 1;
  }
  std::printf("check-export-passes: fix 293 left out, nothing to check\n");
  return 0;
#endif
}
