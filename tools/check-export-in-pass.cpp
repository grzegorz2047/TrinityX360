// SPDX-License-Identifier: MIT
// Fix 294: the in-pass export barrier (xbox360ps5/export_passes.hpp, on fix 293). Checked here:
//  (a) the words (`barriers in-pass` is the merge and more; `merge`, `each`, `on`, `off` clear it)
//      and the switch line;
//  (b) the overlap in bytes of a range set;
//  (c) what a read after write met and whether a barrier inside the pass covers it, case by case:
//      written by vertex or pixel shaders, read by vertex fetch, as indices or in a later stage,
//      the reader's own exports; the published bytes after an in-pass barrier;
//  (d) a model at the level of pipeline stages: random draws (index reads, vertex fetches in the
//      vertex shader or a later stage, hidden reads, vertex or pixel shader exports), copies and
//      uploads on one buffer, the barriers the merge with in-pass gives them; the GPU runs the
//      events in any order the barriers allow (a whole barrier orders everything; the in-pass
//      one orders the reads of the stages up to the vertex shader before the later draws' stages
//      from the vertex shader on, and makes vertex shader writes visible to the vertex shader
//      only), two adversarial schedules; the memory, the copies and every draw's reads must equal
//      running everything in order (MODEL_RUNS sets the number of sequences, default 3000);
//  (e) the counts and the line, exact;
//  (f) the tree: the render target cache declares the dependency only with export-passes.txt at
//      the start; the shared memory's in-pass answer and counting shadow; the processor's export
//      and read kinds, the barrier at the pass entry (inside or after the end), the switch.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 294, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/export_passes.hpp")
#include "xbox360ps5/export_passes.hpp"
#endif

#if defined(XBOX360PS5_FIX294_EXPORT_IN_PASS)
#define HAVE_FIX294 1
#else
#define HAVE_FIX294 0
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

#if HAVE_FIX294
namespace ep = xbox360ps5::export_passes;

ep::Settings P(const char* t) { return ep::Parse(t, std::strlen(t)); }

void CheckWords() {
  const ep::Settings ip = P("barriers in-pass");
  Expect(ip.merge && ip.in_pass && !ip.ahead && ip.lines(), "(a) in-pass is the merge and more");
  Expect(!P("barriers in-pass barriers merge").in_pass && P("barriers in-pass barriers merge").merge,
         "(a) merge clears in-pass");
  Expect(!P("barriers in-pass barriers each").merge && !P("barriers in-pass barriers each").in_pass,
         "(a) each clears both");
  Expect(!P("barriers in-pass on").in_pass && P("barriers in-pass on").ahead && !P("barriers in-pass off").merge,
         "(a) on and off clear in-pass");
  Expect(P("BARRIERS In-Pass").in_pass && P("barriers merge barriers in-pass count on").in_pass &&
             P("barriers merge barriers in-pass count on").count,
         "(a) any case; the A/B's words");
  Expect(P("barriers in-pass") != P("barriers merge"), "(a) equality sees in-pass");
  Expect(P("barriers inpass").not_understood == 2 && !P("barriers inpass").merge, "(a) a misspelling");
  Expect(ep::SwitchLine(ip, "/x/export-passes.txt") ==
             "Export passes (fix 293): barriers in-pass (the merge, and a read after write of vertex "
             "shader exports by vertex fetch keeps the render pass open: fix 294), before copies each "
             "(as before), lines every 30 s; 0 words not understood; from /x/export-passes.txt",
         "(a) the line: " + ep::SwitchLine(ip, "/x/export-passes.txt"));
  Expect(!ep::FilePresent("no-such-dir/export-passes.txt"), "(a) no file");
}

void CheckOverlap() {
  ep::RangeSet s;
  s.Add(100, 10);
  s.Add(200, 50);
  Expect(s.OverlapBytes(0, 100) == 0 && s.OverlapBytes(0, 101) == 1 && s.OverlapBytes(105, 100) == 5 + 5 &&
             s.OverlapBytes(95, 200) == 10 + 50 && s.OverlapBytes(249, 10) == 1 && s.OverlapBytes(250, 10) == 0 &&
             s.OverlapBytes(105, 0) == 0,
         "(b) overlap bytes");
}

ep::Range W(uint32_t s, uint32_t l, bool pixel = false) { return {s, l, uint8_t(pixel ? ep::kByPixelShader : 0)}; }
ep::Range Rd(uint32_t s, uint32_t l, uint8_t kind = 0) { return {s, l, kind}; }

void CheckClassify() {
  ep::DrawBarriers b;
  b.AfterBarrier();
  const ep::Range wv = W(0, 64), wp = W(1000, 64, true);
  b.Record(&wv, 1, nullptr, 0, false);
  b.Record(&wp, 1, nullptr, 0, false);
  {
    const ep::Range r[] = {Rd(32, 64), Rd(5000, 16)};
    Expect(b.TrySkip(nullptr, 0, r, 2, false, true) == ep::kReadAfterWrite, "(c) read after write");
    const ep::RawInfo i = b.ClassifyReadAfterWrite(nullptr, 0, r, 2);
    Expect(i.read_after_write && i.by_vertex && !i.by_pixel && i.as_fetch && !i.as_indices &&
               i.overlap_bytes == 32 && i.read_bytes == 80 && i.verdict == ep::kInPassPossible,
           "(c) vertex shader bytes by vertex fetch: possible");
  }
  {
    const ep::Range r[] = {Rd(1010, 4)};
    const ep::RawInfo i = b.ClassifyReadAfterWrite(nullptr, 0, r, 1);
    Expect(i.by_pixel && !i.by_vertex && i.verdict == ep::kInPassPixelExport, "(c) pixel shader bytes: not possible");
  }
  {
    const ep::Range r[] = {Rd(0, 8), Rd(1000, 8)};
    const ep::RawInfo i = b.ClassifyReadAfterWrite(nullptr, 0, r, 2);
    Expect(i.by_pixel && i.by_vertex && i.verdict == ep::kInPassPixelExport, "(c) both");
  }
  {
    const ep::Range r[] = {Rd(0, 8, ep::kAsIndices)};
    const ep::RawInfo i = b.ClassifyReadAfterWrite(nullptr, 0, r, 1);
    Expect(i.as_indices && !i.as_fetch && i.verdict == ep::kInPassIndexRead, "(c) as indices: not possible");
    const ep::Range t[] = {Rd(0, 8, ep::kInLaterStage)};
    Expect(b.ClassifyReadAfterWrite(nullptr, 0, t, 1).verdict == ep::kInPassIndexRead,
           "(c) in a later stage: not possible");
  }
  {
    const ep::Range r[] = {Rd(0, 8)};
    const ep::Range own_px = W(2000, 8, true), own_over_px = W(1004, 4), own_px_over_vs = W(8, 4, true),
                    own_vs = W(16, 4);
    Expect(b.ClassifyReadAfterWrite(&own_px, 1, r, 1).verdict == ep::kInPassPossible,
           "(c) the reader's own pixel export elsewhere: possible");
    Expect(b.ClassifyReadAfterWrite(&own_over_px, 1, r, 1).verdict == ep::kInPassOwnWrite,
           "(c) its export over deferred pixel shader bytes: not possible");
    Expect(b.ClassifyReadAfterWrite(&own_px_over_vs, 1, r, 1).verdict == ep::kInPassOwnWrite,
           "(c) its pixel export over vertex shader bytes: not possible");
    Expect(b.ClassifyReadAfterWrite(&own_vs, 1, r, 1).verdict == ep::kInPassPossible,
           "(c) its vertex export over vertex shader bytes: possible (the barrier orders the writes)");
  }
  // The in-pass barrier: the vertex shader bytes are published, the pixel shader's stay.
  const ep::Range rd_before = Rd(300, 8);
  b.Record(nullptr, 0, &rd_before, 1, false);
  b.InPassBarrier();
  Expect(b.written_by_vertex().empty() && b.published().size() == 1 && b.written_by_pixel().size() == 1 &&
             b.read().empty() && b.has_writes(),
         "(c) the in-pass barrier publishes the vertex shader's bytes");
  {
    const ep::Range fetch = Rd(0, 64), idx = Rd(0, 4, ep::kAsIndices), later = Rd(0, 4, ep::kInLaterStage);
    Expect(b.TrySkip(nullptr, 0, &fetch, 1, false, true) == ep::kSkipped, "(c) published bytes by vertex fetch");
    Expect(b.TrySkip(nullptr, 0, &idx, 1, false, true) == ep::kReadAfterWrite &&
               b.TrySkip(nullptr, 0, &later, 1, false, true) == ep::kReadAfterWrite,
           "(c) published bytes as indices or later: read after write");
    const ep::RawInfo i = b.ClassifyReadAfterWrite(nullptr, 0, &idx, 1);
    Expect(i.by_vertex && i.as_indices && i.overlap_bytes == 4, "(c) the published bytes counted");
    const ep::Range vs_over = W(8, 8);
    b.NoteForeignRead();
    Expect(b.TrySkip(&vs_over, 1, nullptr, 0, false, true) == ep::kForeignRead, "(c) foreign reads stay");
  }
  ep::DrawBarriers c;
  c.AfterBarrier();
  const ep::Range w0 = W(0, 64), r0 = Rd(500, 8);
  c.Record(&w0, 1, &r0, 1, false);
  c.InPassBarrier();
  Expect(c.has_writes() && c.written_by_vertex().empty() && c.written_by_pixel().empty(),
         "(c) published bytes alone are writes (another use needs the whole barrier)");
  {
    const ep::Range vs_over = W(8, 8), ps_over = W(40, 4, true), over_read = W(500, 4);
    Expect(c.TrySkip(&vs_over, 1, nullptr, 0, false, true) == ep::kSkipped,
           "(c) a vertex export over published bytes");
    Expect(c.TrySkip(&ps_over, 1, nullptr, 0, false, true) == ep::kWriteAfterWrite,
           "(c) a pixel export over published bytes: write after write");
    Expect(c.TrySkip(&over_read, 1, nullptr, 0, false, true) == ep::kSkipped,
           "(c) a write over bytes read before the barrier");
  }
  {
    // A read in a later stage is not in the in-pass barrier's first scope: it stays.
    ep::DrawBarriers e;
    e.AfterBarrier();
    const ep::Range late = Rd(700, 8, ep::kInLaterStage), idx = Rd(800, 8, ep::kAsIndices), w = W(0, 4);
    e.Record(&w, 1, &late, 1, false);
    e.Record(nullptr, 0, &idx, 1, false);
    e.InPassBarrier();
    const ep::Range over_late = W(704, 4), over_idx = W(800, 4, true);
    Expect(e.TrySkip(&over_late, 1, nullptr, 0, false, true) == ep::kWriteAfterRead &&
               e.TrySkip(&over_idx, 1, nullptr, 0, false, true) == ep::kSkipped,
           "(c) later-stage reads stay after the in-pass barrier, index reads do not");
    e.InPassBarrier();
    Expect(e.TrySkip(&over_late, 1, nullptr, 0, false, true) == ep::kWriteAfterRead,
           "(c) ... across several in-pass barriers");
    // (TrySkip recorded over_idx: skipped draws are recorded.)
    const ep::Range w2 = W(100, 4), rd = Rd(100, 4), px_elsewhere = W(900, 4, true);
    e.Record(&w2, 1, nullptr, 0, false);
    Expect(e.ClassifyReadAfterWrite(&over_late, 1, &rd, 1).verdict == ep::kInPassOwnWrite &&
               e.ClassifyReadAfterWrite(&px_elsewhere, 1, &rd, 1).verdict == ep::kInPassPossible,
           "(c) a reader exporting over a later-stage read: not possible");
    e.AfterBarrier();
    Expect(e.TrySkip(&over_late, 1, nullptr, 0, false, true) == ep::kSkipped, "(c) ... until the whole barrier");
    const ep::Range w3 = W(0, 4), other = W(704, 4);
    e.AfterBarrier();
    e.Record(&w3, 1, nullptr, 0, false);
    e.InPassBarrier();
    Expect(e.TrySkip(&other, 1, nullptr, 0, false, true) == ep::kSkipped,
           "(c) ... and the whole barrier forgets them (no later in-pass barrier brings them back)");
  }
  c.AfterBarrier();
  Expect(!c.has_writes() && c.published().empty(), "(c) the whole barrier clears the published bytes");
  ep::DrawBarriers d;
  d.AfterBarrier();
  for (uint32_t k = 0; k < ep::RangeSet::kMax; ++k) {
    const ep::Range w = W(k * 16, 4);
    d.Record(&w, 1, nullptr, 0, false);
    d.InPassBarrier();
  }
  const ep::Range far = Rd(1 << 24, 4);
  Expect(d.full() && d.TrySkip(nullptr, 0, &far, 1, false, true) == ep::kFull, "(c) a full published set");
}

// ---- (d) the stage model ----------------------------------------------------------------------
constexpr uint32_t kCells = 96;
enum Stage : int { kVertexInput = 0, kVertexShader = 1, kLater = 2, kTransfer = 3 };
struct Op {
  bool draw = true, upload = false;
  std::vector<ep::Range> reads, writes, hidden;
  uint32_t id = 0;
};
struct Event {
  int op = 0;
  int stage = 0;
  bool write = false;
  ep::Range range;
  bool copy = false;  // a non-draw op's single event
};
uint32_t Mix(uint32_t a, uint32_t b) { return (a * 2654435761u) ^ (b + 0x9E3779B9u + (a << 6) + (a >> 2)); }
int ReadStage(const ep::Range& r) {
  return r.kind == ep::kAsIndices ? kVertexInput : r.kind == ep::kInLaterStage ? kLater : kVertexShader;
}
int WriteStage(const ep::Range& w) { return w.kind == ep::kByPixelShader ? kLater : kVertexShader; }

struct Exec {
  std::vector<uint32_t> mem;
  std::vector<uint32_t> acc;  // per op
  std::vector<uint32_t> copied;
};
void RunEvent(const std::vector<Op>& ops, const Event& e, Exec& x) {
  const Op& op = ops[e.op];
  if (e.copy) {
    if (op.upload) {
      for (const ep::Range& w : op.writes)
        for (uint32_t c = w.start; c < w.start + w.length; ++c) x.mem[c] = Mix(op.id, c);
    } else {
      uint32_t a = op.id;
      for (const ep::Range& r : op.reads)
        for (uint32_t c = r.start; c < r.start + r.length; ++c) a = Mix(a, x.mem[c]);
      x.copied.push_back(a);
    }
    return;
  }
  if (!e.write) {
    // A sum: the order of one draw's reads does not matter (the GPU may take them in any order).
    for (uint32_t c = e.range.start; c < e.range.start + e.range.length; ++c)
      x.acc[e.op] += Mix(c + 0x100u, x.mem[c]);
  } else {
    for (uint32_t c = e.range.start; c < e.range.start + e.range.length; ++c) x.mem[c] = Mix(x.acc[e.op], c);
  }
}
ep::Range RandomRange(std::mt19937& rng) {
  const uint32_t len = 1 + rng() % 6, start = rng() % (kCells - len);
  return {start, len, 0};
}

void CheckModel() {
  std::mt19937 rng(294);
  uint64_t in_pass = 0, whole = 0, skipped = 0;
  const int runs = std::getenv("MODEL_RUNS") ? std::atoi(std::getenv("MODEL_RUNS")) : 3000;
  for (int run = 0; run < runs && failures < 6; ++run) {
    std::vector<Op> ops;
    const int n = 4 + int(rng() % 24);
    for (int i = 0; i < n; ++i) {
      Op op;
      op.id = uint32_t(i + 1);
      const uint32_t kind = rng() % 12;
      if (kind == 0) {
        op.draw = false;
        op.upload = true;
        op.writes.push_back(RandomRange(rng));
      } else if (kind == 1) {
        op.draw = false;
        op.reads.push_back(RandomRange(rng));
      } else {
        const uint32_t reads = rng() % 3, writes = rng() % 3;
        for (uint32_t k = 0; k < reads; ++k) {
          ep::Range r = RandomRange(rng);
          const uint32_t t = rng() % 8;
          r.kind = t == 0 ? ep::kAsIndices : t == 1 ? ep::kInLaterStage : 0;
          op.reads.push_back(r);
        }
        for (uint32_t k = 0; k < writes; ++k) {
          ep::Range w = RandomRange(rng);
          w.kind = rng() % 4 == 0 ? ep::kByPixelShader : 0;
          op.writes.push_back(w);
        }
        if (rng() % 10 == 0) op.hidden.push_back(RandomRange(rng));
      }
      ops.push_back(op);
    }
    // The events, in order, and the barrier decisions (the shared memory's merge with in-pass).
    std::vector<Event> events;
    std::vector<int> segment_of_op(ops.size());
    std::vector<int> in_pass_before_op(ops.size(), -1);  // index of the latest in-pass barrier
    std::vector<int> barrier_at;                         // op index after an in-pass barrier
    std::vector<std::string> decided(ops.size());
    ep::DrawBarriers b;
    bool last_draw = false, last_upload = false;  // Use's rule: after a written range, a barrier
    int segment = 0;
    for (size_t i = 0; i < ops.size(); ++i) {
      const Op& op = ops[i];
      if (!op.draw) {
        if (b.has_writes() || op.upload || last_upload || !b.read().empty()) {
          ++segment;
          b.AfterBarrier();
          ++whole;
        }
        if (!op.upload) b.NoteForeignRead();
        last_draw = false;
        last_upload = op.upload;
      } else {
        const bool unknown = !op.hidden.empty();
        const ep::Refusal r = b.TrySkip(op.writes.data(), op.writes.size(), op.reads.data(),
                                        op.reads.size(), unknown, last_draw);
        decided[i] = ep::RefusalName(r);
        if (r == ep::kSkipped) {
          ++skipped;
        } else {
          ep::RawInfo info;
          if (r == ep::kReadAfterWrite)
            info = b.ClassifyReadAfterWrite(op.writes.data(), op.writes.size(), op.reads.data(), op.reads.size());
          if (info.read_after_write && info.verdict == ep::kInPassPossible) {
            b.InPassBarrier();
            barrier_at.push_back(int(i));
            ++in_pass;
          } else {
            b.AfterBarrier();
            ++segment;
            ++whole;
          }
          b.Record(op.writes.data(), op.writes.size(), op.reads.data(), op.reads.size(), unknown);
        }
        last_draw = true;
        last_upload = false;
      }
      segment_of_op[i] = segment;
      if (!op.draw) {
        Event e;
        e.op = int(i);
        e.stage = kTransfer;
        e.copy = true;
        events.push_back(e);
        continue;
      }
      for (const ep::Range& r : op.reads) events.push_back({int(i), ReadStage(r), false, r, false});
      for (const ep::Range& r : op.hidden) events.push_back({int(i), kLater, false, r, false});
      for (const ep::Range& w : op.writes) events.push_back({int(i), WriteStage(w), true, w, false});
    }
    // In order.
    Exec ordered;
    ordered.mem.resize(kCells);
    for (uint32_t c = 0; c < kCells; ++c) ordered.mem[c] = c * 7 + 1;
    ordered.acc.resize(ops.size());
    for (size_t i = 0; i < ops.size(); ++i) ordered.acc[i] = ops[i].id;
    Exec start = ordered;
    // Within a draw its events are ordered: reads by stage, then writes by stage.
    std::vector<std::pair<int, int>> sorted_events;
    for (size_t k = 0; k < events.size(); ++k) sorted_events.push_back({int(k), 0});
    auto intra_less = [&](int a, int c) {
      const Event &x = events[a], &y = events[c];
      if (x.write != y.write) return !x.write;
      return x.stage < y.stage;
    };
    {
      std::vector<int> order(events.size());
      for (size_t k = 0; k < order.size(); ++k) order[k] = int(k);
      std::stable_sort(order.begin(), order.end(), [&](int a, int c) {
        if (events[a].op != events[c].op) return events[a].op < events[c].op;
        return intra_less(a, c);
      });
      for (int k : order) RunEvent(ops, events[k], ordered);
    }
    // The GPU: predecessors of each event.
    const size_t m = events.size();
    std::vector<std::vector<int>> preds(m);
    for (size_t a = 0; a < m; ++a) {
      for (size_t c = 0; c < m; ++c) {
        if (a == c) continue;
        const Event &x = events[a], &y = events[c];
        if (x.op == y.op) {
          if (intra_less(int(a), int(c))) preds[c].push_back(int(a));
          continue;
        }
        if (x.op > y.op) continue;
        // x's op is earlier than y's op.
        if (segment_of_op[x.op] < segment_of_op[y.op]) {
          preds[c].push_back(int(a));  // a whole barrier between them
          continue;
        }
        // An in-pass barrier between them (just before an op in (x.op, y.op]).
        bool between = false;
        for (int at : barrier_at)
          if (at > x.op && at <= y.op) between = true;
        if (!between || x.copy || y.copy) continue;
        if (x.stage <= kVertexShader && y.stage >= kVertexShader) {
          if (!x.write || y.stage == kVertexShader) preds[c].push_back(int(a));
        }
      }
    }
    for (int schedule = 0; schedule < 2; ++schedule) {
      Exec gpu = start;
      std::vector<int> remaining(m);
      for (size_t k = 0; k < m; ++k) remaining[k] = int(preds[k].size());
      std::vector<std::vector<int>> succs(m);
      for (size_t k = 0; k < m; ++k)
        for (int p : preds[k]) succs[p].push_back(int(k));
      std::vector<uint32_t> prio(m);
      for (size_t k = 0; k < m; ++k)
        prio[k] = schedule == 0 ? uint32_t(events[k].op) * 16 + uint32_t(events[k].stage) : uint32_t(rng());
      std::vector<bool> done(m, false);
      for (size_t step = 0; step < m; ++step) {
        int pick = -1;
        for (size_t k = 0; k < m; ++k)
          if (!done[k] && remaining[k] == 0 && (pick < 0 || prio[k] > prio[pick])) pick = int(k);
        if (pick < 0) {
          Expect(false, "(d) a cycle in the model");
          return;
        }
        done[pick] = true;
        RunEvent(ops, events[pick], gpu);
        for (int s : succs[pick]) --remaining[s];
      }
      std::vector<uint32_t> a = gpu.copied, o = ordered.copied;
      std::sort(a.begin(), a.end());
      std::sort(o.begin(), o.end());
      // Every draw's reads are seen too (what it read, even when it writes nothing).
      const bool same = gpu.mem == ordered.mem && a == o && gpu.acc == ordered.acc;
      if (!same && failures == 0 && std::getenv("DUMP")) {
        for (size_t i = 0; i < ops.size(); ++i) {
          std::printf("op %zu seg %d %s%s:", i, segment_of_op[i], ops[i].draw ? "draw" : ops[i].upload ? "upload" : "copy",
                      std::find(barrier_at.begin(), barrier_at.end(), int(i)) != barrier_at.end() ? " [in-pass before]" : "");
          for (auto& x : ops[i].reads) std::printf(" R%u+%u/k%u", x.start, x.length, x.kind);
          for (auto& x : ops[i].hidden) std::printf(" H%u+%u", x.start, x.length);
          for (auto& x : ops[i].writes) std::printf(" W%u+%u/k%u", x.start, x.length, x.kind);
          std::printf("  (%s)\n", decided[i].c_str());
        }
        for (uint32_t c = 0; c < kCells; ++c)
          if (gpu.mem[c] != ordered.mem[c]) std::printf("cell %u differs\n", c);
        if (!(a == o)) std::printf("copies differ\n");
        for (size_t i = 0; i < ops.size(); ++i)
          if (gpu.acc[i] != ordered.acc[i]) std::printf("op %zu read otherwise\n", i);
      }
      Expect(same,
             "(d) run " + std::to_string(run) + " schedule " + std::to_string(schedule) +
                 ": a barrier left out or put inside the pass changed the result");
    }
  }
  Expect(in_pass > 1000 && whole > 1000 && skipped > 1000, "(d) the model meets every decision");
  std::printf("  model: %llu barriers inside the pass, %llu whole, %llu left out\n", (unsigned long long)in_pass,
              (unsigned long long)whole, (unsigned long long)skipped);
}

void CheckCounts() {
  ep::Counters c;
  c.frames = 10;
  ep::RawInfo i;
  ep::CountReadAfterWrite(c, i);
  Expect(c.raw == 0, "(e) not a read after write: not counted");
  i.read_after_write = true;
  i.by_vertex = true;
  i.as_fetch = true;
  i.overlap_bytes = 1024;
  i.read_bytes = 4096;
  for (int k = 0; k < 10; ++k) ep::CountReadAfterWrite(c, i);
  i.by_pixel = true;
  i.as_indices = true;
  i.verdict = ep::kInPassPixelExport;
  ep::CountReadAfterWrite(c, i);
  i.by_vertex = false;
  i.as_fetch = false;
  i.verdict = ep::kInPassIndexRead;
  ep::CountReadAfterWrite(c, i);
  i.verdict = ep::kInPassOwnWrite;
  ep::CountReadAfterWrite(c, i);
  c.in_pass_inside = 70;
  c.in_pass_outside = 20;
  c.in_pass_off = 5;
  c.in_pass_no_dependency = 5;
  Expect(c.raw == 13 && c.by_vertex == 10 && c.by_both == 1 && c.by_pixel == 2 && c.as_fetch == 10 && c.as_both == 1 &&
             c.as_indices == 2 && c.not_pixel == 1 && c.not_indices == 1 && c.not_own_write == 1 &&
             c.overlap_bytes == 13 * 1024,
         "(e) the counts");
  const auto lines = ep::Lines(c, 30.0, P("count on"));
  Expect(lines.size() == 2 &&
             lines[1] ==
                 "Export passes (fix 294): read after write 1.3 a frame: written by vertex shaders 1.0, pixel "
                 "shaders 0.2, both 0.1; read by vertex fetch 1.0, as indices or tessellated 0.2, both 0.1; 1.3 "
                 "of 5.2 KiB read a frame met; barrier in the pass 7.0, outside (the pass ended anyway) 2.0, "
                 "possible with in-pass off 0.5, passes without the dependency 0.5; not possible: pixel shader "
                 "export 0.1, read as indices or tessellated 0.1, the reader's own export 0.1",
         "(e) the line: " + (lines.size() == 2 ? lines[1] : std::string()));
  const auto ip = ep::Lines(c, 30.0, P("barriers in-pass"));
  Expect(ip.size() == 3 && Has(ip[0], "(barriers in-pass, before copies each)"), "(e) the first line names in-pass");
}

std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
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
  const std::string rth = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_render_target_cache.h");
  const std::string rt = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_render_target_cache.cc");
  Expect(Has(rth, "bool in_pass_dependency() const { return ep_in_pass_dependency_; }") &&
             Has(rth, "bool ep_in_pass_dependency_ = false;  // fix 294"),
         "(f) the render target cache's flag, off by default");
  Expect(InOrder(Body(rt, "bool VulkanRenderTargetCache::Initialize("),
                 {"ep_in_pass_dependency_ =", "path_ == Path::kHostRenderTargets &&",
                  "xbox360ps5::export_passes::FilePresent(XBOX360PS5_DATA_ROOT \"/export-passes.txt\");",
                  "InitializeCommon();"}),
         "(f) the dependency only with the file at the start, host render targets only");
  Expect(InOrder(Body(rt, "VkRenderPass VulkanRenderTargetCache::GetHostRenderTargetsRenderPass("),
                 {"render_pass_create_info.pDependencies = subpass_dependencies;", "if (ep_in_pass_dependency_) {",
                  "if (key.depth_and_color_used) {", "ep_dependencies[count++] = subpass_dependencies[0];",
                  "ep_dependencies[count++] = subpass_dependencies[1];", "self.srcSubpass = 0;", "self.dstSubpass = 0;",
                  "self.srcStageMask = VulkanSharedMemory::kInPassStages;",
                  "self.dstStageMask = VulkanSharedMemory::kInPassStages;",
                  "self.srcAccessMask = VulkanSharedMemory::kInPassSrcAccess;",
                  "self.dstAccessMask = VulkanSharedMemory::kInPassDstAccess;", "self.dependencyFlags = 0;",
                  "render_pass_create_info.dependencyCount = count;",
                  "render_pass_create_info.pDependencies = ep_dependencies;", "dfn.vkCreateRenderPass("}),
         "(f) the self-dependency (vertex shader to vertex shader), the external ones kept");
  const std::string smh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_shared_memory.h");
  const std::string sm = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_shared_memory.cc");
  Expect(Has(smh, "static constexpr VkPipelineStageFlags kInPassStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;") &&
             Has(smh, "static constexpr VkAccessFlags kInPassSrcAccess = VK_ACCESS_SHADER_WRITE_BIT;") &&
             Has(smh, "VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;") &&
             Has(smh, "bool ep_in_pass_ = false, ep_shadow_ = false;"),
         "(f) the masks; in-pass and the shadow off by default");
  Expect(InOrder(Body(sm, "xbox360ps5::export_passes::Refusal VulkanSharedMemory::UseForDraw("),
                 {"*raw = ep::RawInfo();", "if (!ep_merge_) {", "if (XE_UNLIKELY(ep_shadow_)) {",
                  "ep_barriers_.TrySkip(", "*raw = ep_barriers_.ClassifyReadAfterWrite(",
                  "if (raw->read_after_write && raw->verdict == ep::kInPassPossible) {",
                  "ep_barriers_.InPassBarrier();", "ep_barriers_.AfterBarrier();", "ep_barriers_.Record(",
                  "ep_shadow_draw_ = true;", "Use(usage, written);", "ep_shadow_draw_ = false;",
                  "return ep::kMergeOff;", "if (refusal == ep::kSkipped) {", "if (refusal == ep::kReadAfterWrite) {",
                  "*raw = ep_barriers_.ClassifyReadAfterWrite(",
                  "if (ep_in_pass_ && raw->verdict == ep::kInPassPossible) {", "ep_barriers_.InPassBarrier();",
                  "ep_barriers_.Record(writes, write_count, reads, read_count, unknown_reads);",
                  "if (usage == Usage::kGuestDrawReadWrite) {", "last_usage_ = usage;", "return ep::kInPass;", "PushDrawMergeBarrier(usage);"}),
         "(f) UseForDraw: the counting shadow; the in-pass answer before the whole barrier");
  Expect(InOrder(Body(sm, "void VulkanSharedMemory::Use(Usage usage,"),
                 {"if (ep_merge_ && ep_barriers_.has_writes()) {", "if (XE_UNLIKELY(ep_shadow_) && !ep_shadow_draw_) {",
                  "ep_barriers_.AfterBarrier();", "ep_barriers_.NoteForeignRead();",
                  "if (last_usage_ != usage || last_written_range_.second) {"}),
         "(f) Use: other uses in the shadow");
  Expect(InOrder(Body(sm, "void VulkanSharedMemory::SetDrawInPass(bool in_pass, bool shadow) {"),
                 {"ep_in_pass_ = in_pass;", "if (ep_shadow_ != shadow) {", "if (!ep_merge_) {",
                  "ep_barriers_.AfterBarrier();", "ep_barriers_.NoteForeignRead();"}),
         "(f) the shadow starts knowing nothing");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(Has(vh, "bool ep_in_pass_pending_ = false;") && Has(vh, "void ExportInPassBarrier(bool keep_pass);"),
         "(f) the processor's header");
  const std::string draw = Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(");
  Expect(InOrder(draw, {"draw_util::AddMemExportRanges(regs, *vertex_shader, memexport_ranges_);",
                        "ep_vertex_exports_ = uint32_t(memexport_ranges_.size());",
                        "draw_util::AddMemExportRanges(regs, *pixel_shader, memexport_ranges_);",
                        "if (XE_UNLIKELY(ep_lines_)) {  // fixes 293, 294: what the draw reads",
                        "const uint8_t ep_vfetch_kind = primitive_processing_result.IsTessellated()",
                        "? xbox360ps5::export_passes::kInLaterStage", "ep_vfetch_kind});",
                        "if (XE_UNLIKELY(ep_lines_)) {  // fix 294: also while only counting (the shadow)",
                        "const bool ep_tessellated = primitive_processing_result.IsTessellated();",
                        "uint8_t(i < ep_vertex_exports_ && !ep_tessellated",
                        ": xbox360ps5::export_passes::kByPixelShader)});",
                        "xbox360ps5::export_passes::kAsIndices});", "std::make_pair(memexport_extent_start, memexport_extent_end), &ep_raw_);",
                        "if (ep_refusal == xbox360ps5::export_passes::kInPass) {", "ep_in_pass_pending_ = true;",
                        "xbox360ps5::export_passes::CountReadAfterWrite(ep_counters_, ep_raw_);",
                        "ep_settings_.in_pass && !render_target_cache_->in_pass_dependency()",
                        "? ep_counters_.in_pass_no_dependency", ": ep_counters_.in_pass_off);",
                        "SubmitBarriersAndEnterRenderTargetCacheRenderPass("}),
         "(f) the draw: export and read kinds, the in-pass answer, the counts");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::SubmitBarriersAndEnterRenderTargetCacheRenderPass("),
                 {"SubmitBarriers(false);", "if (XE_UNLIKELY(ep_in_pass_pending_)) {",
                  "ExportInPassBarrier(current_render_pass_ != VK_NULL_HANDLE &&",
                  "current_render_pass_ == render_pass &&", "current_framebuffer_ == framebuffer);",
                  "if (current_render_pass_ == render_pass &&", "return;", "EndRenderPass();",
                  "CmdVkBeginRenderPass("}),
         "(f) the barrier at the pass entry, before the pass is kept or ended");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::ExportInPassBarrier(bool keep_pass) {"),
                 {"ep_in_pass_pending_ = false;", "if (!keep_pass && current_render_pass_ != VK_NULL_HANDLE) {",
                  "EndRenderPass();", "barrier.srcAccessMask = VulkanSharedMemory::kInPassSrcAccess;",
                  "barrier.dstAccessMask = VulkanSharedMemory::kInPassDstAccess;",
                  "deferred_command_buffer_.CmdVkPipelineBarrier(VulkanSharedMemory::kInPassStages,",
                  "VulkanSharedMemory::kInPassStages, 0, 1, &barrier,", "0, nullptr, 0, nullptr);",
                  "++(keep_pass ? ep_counters_.in_pass_inside : ep_counters_.in_pass_outside);"}),
         "(f) a memory barrier only (no buffer barrier inside a pass), inside or after the end");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::ExportPassesRefresh() {"),
                 {"ep_lines_ = next.lines();", "const bool in_pass_ready = render_target_cache_->in_pass_dependency();",
                  "shared_memory_->SetDrawInPass(next.in_pass && in_pass_ready, ep_lines_ && !next.merge);",
                  "if (next.in_pass && !in_pass_ready) {", "Export passes (fix 294): in-pass refused"}),
         "(f) the switch: in-pass only with the dependency; counting alone runs the shadow");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX294
  CheckWords();
  CheckOverlap();
  CheckClassify();
  CheckModel();
  CheckCounts();
  CheckTree();
  if (failures) {
    std::printf("check-export-in-pass: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: export in-pass barrier (fix 294)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("294-export-in-pass-barrier") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 294 but export_passes.hpp has no fix 294\n");
    return 1;
  }
  std::printf("check-export-in-pass: fix 294 left out, nothing to check\n");
  return 0;
#endif
}
