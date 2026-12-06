// SPDX-License-Identifier: MIT
// Fix 285: fix 235's per-draw decisions read the clock only when they depend on it
// (xbox360ps5/memexport_batch.hpp: AgeDueLazy, KickDue with a clock, GateNeedsClock). While a
// memexport batch is pending, the pre-flight's age test and the draw prologue's kick test and
// gate (fix 243) used to read steady_clock on every draw first. No behaviour change: checked here
//  (a) AgeDueLazy equals AgeDue for every setting, period start and time, and reads the clock
//      only with an age cap and an open period (never with "max-age-ms 0", the default and
//      Halo: Reach's preset);
//  (b) the draw prologue as the tree writes it (KickDue with a clock, the gate's reading, the
//      poll with that reading) against the old one (one reading first), over every combination of
//      kick, kick-us, kick-idle, exports in the submission, whether the submission can end, the
//      gate's state and the completion timeline: the same step, the same kick, the same gate
//      state after; the clock read at most once, and only when the kick's time test or the gate
//      needs it (no exports yet in the submission: no reading);
//  (c) a run of draws with time moving on and submissions ending: the old and new prologue keep
//      identical gates and kick at the same draws, while the new one reads the clock on fewer
//      draws;
//  (d) the tree: the pre-flight uses AgeDueLazy, the prologue reads the clock through the lazy
//      reader and passes the same `now` to the gate and the poll, and no prologue reads it first.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 285, but fails when SOURCES.json lists it.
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

#if defined(XBOX360PS5_FIX285_LAZY_CLOCK)
#define HAVE_FIX285 1
#else
#define HAVE_FIX285 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    if (failures < 20) std::printf("FAIL: %s\n", what.c_str());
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

#if HAVE_FIX285
namespace mb = xbox360ps5::memexport_batch;

bool SameGate(const mb::KickGate& a, const mb::KickGate& b) {
  return a.next_poll_ns == b.next_poll_ns && a.deferred == b.deferred && a.polls == b.polls &&
         a.kicks == b.kicks && a.kicked_waiting_ns == b.kicked_waiting_ns &&
         a.waiting_since_ns == b.waiting_since_ns;
}

void CheckAge() {
  const uint64_t firsts[] = {0, 1, 1000, 5000000, 123456789};
  const uint64_t deltas[] = {0, 1, 999999, 1000000, 1999999, 2000000, 2000001, 100000000, 100000001};
  uint64_t cases = 0;
  for (uint32_t age : {0u, 1u, 2u, 50u, 100u}) {
    mb::Settings s;
    s.on = true;
    s.max_age_ms = age;
    for (uint64_t first : firsts) {
      for (uint64_t d : deltas) {
        const uint64_t now = first + d;
        int reads = 0;
        const bool lazy = mb::AgeDueLazy(s, first, [&] {
          ++reads;
          return now;
        });
        Expect(lazy == mb::AgeDue(s, first, now), "(a) AgeDueLazy == AgeDue");
        Expect(reads == ((age && first) ? 1 : 0), "(a) the clock only with a cap and a period");
        ++cases;
      }
    }
  }
  // The default, and Halo: Reach's preset (fix 246): no age cap, so never a reading.
  Expect(mb::Settings().max_age_ms == 0 && mb::PresetFor(mb::kHaloReachTitle).max_age_ms == 0,
         "(a) no age cap by default nor in Halo's preset");
  std::printf("  (a) %llu age cases\n", (unsigned long long)cases);
}

struct Outcome {
  mb::KickStep step = mb::KickStep::kNone;
  bool kick = false;
  mb::KickGate gate;
  int reads = 0;
};

// The prologue before fix 285 (one reading first).
Outcome Old(const mb::Settings& s, mb::KickGate gate, uint32_t exports, uint64_t end_ns,
            bool can_end, uint64_t completed, uint64_t current, uint64_t clock_ns) {
  Outcome o;
  const uint64_t now = clock_ns;
  ++o.reads;
  const bool kick_due = mb::KickDue(s, true, exports, now - end_ns) && can_end;
  o.step = mb::KickGateStep(s, gate, kick_due, now);
  switch (o.step) {
    case mb::KickStep::kNone:
    case mb::KickStep::kWait:
      break;
    case mb::KickStep::kPoll:
      o.kick = mb::KickPolled(gate, completed, current, now);
      break;
    case mb::KickStep::kKick:
      o.kick = true;
      break;
  }
  o.gate = gate;
  return o;
}

// The prologue as the tree writes it (fix 285).
Outcome New(const mb::Settings& s, mb::KickGate gate, uint32_t exports, uint64_t end_ns,
            bool can_end, uint64_t completed, uint64_t current, uint64_t clock_ns) {
  Outcome o;
  uint64_t now = 0;
  bool now_read = false;
  auto clock = [&]() -> uint64_t {
    if (!now_read) {
      now = clock_ns;
      now_read = true;
      ++o.reads;
    }
    return now;
  };
  auto can_end_now = [&] { return can_end; };  // CanEndSubmissionImmediately()
  const bool kick_due = mb::KickDue(s, true, exports, end_ns, clock) && can_end_now();
  if (mb::GateNeedsClock(s, kick_due)) {
    clock();
  }
  o.step = mb::KickGateStep(s, gate, kick_due, now);
  switch (o.step) {
    case mb::KickStep::kNone:
    case mb::KickStep::kWait:
      break;
    case mb::KickStep::kPoll:
      o.kick = mb::KickPolled(gate, completed, current, now);
      break;
    case mb::KickStep::kKick:
      o.kick = true;
      break;
  }
  o.gate = gate;
  return o;
}

void CheckPrologue() {
  uint64_t cases = 0, saved = 0;
  const uint64_t ends[] = {0, 1000, 499999, 1000000};
  const uint64_t clocks[] = {1000, 400000, 500999, 1001000, 1500000, 9000000};
  for (uint32_t kick : {0u, 1u, 16u, 256u}) {
    for (uint32_t kick_us : {0u, 1u, 500u, 5000u}) {
      for (bool idle : {false, true}) {
        mb::Settings s;
        s.on = true;
        s.kick = kick;
        s.kick_us = kick_us;
        s.kick_idle = idle;
        for (uint32_t exports : {0u, 1u, 15u, 16u, 17u, 255u, 256u, 300u}) {
          for (bool can_end : {false, true}) {
            for (uint64_t end_ns : ends) {
              for (uint64_t clock_ns : clocks) {
                if (clock_ns < end_ns) continue;  // time moves on
                for (uint64_t next_poll : {uint64_t(0), clock_ns, clock_ns + 1, clock_ns + 100000}) {
                  for (uint64_t waiting : {uint64_t(0), uint64_t(500)}) {
                    for (int timeline = 0; timeline < 3; ++timeline) {
                      mb::KickGate g;
                      g.next_poll_ns = next_poll;
                      g.waiting_since_ns = waiting;
                      g.polls = 3;
                      g.kicks = 2;
                      g.deferred = 1;
                      const uint64_t current = 20;
                      const uint64_t completed = timeline == 0 ? 10 : timeline == 1 ? 19 : 25;
                      const Outcome a = Old(s, g, exports, end_ns, can_end, completed, current, clock_ns);
                      const Outcome b = New(s, g, exports, end_ns, can_end, completed, current, clock_ns);
                      Expect(a.step == b.step && a.kick == b.kick && SameGate(a.gate, b.gate),
                             "(b) the same step, kick and gate");
                      Expect(b.reads <= 1, "(b) at most one reading a draw");
                      const bool needs =
                          mb::KickNeedsClock(s, true, exports) ||
                          mb::GateNeedsClock(s, mb::KickDue(s, true, exports, clock_ns - end_ns) && can_end);
                      Expect(b.reads == (needs ? 1 : 0), "(b) a reading exactly when needed");
                      if (exports == 0) Expect(b.reads == 0, "(b) no exports yet: no reading");
                      saved += uint64_t(a.reads - b.reads);
                      ++cases;
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  std::printf("  (b) %llu prologue cases, %llu readings saved\n", (unsigned long long)cases,
              (unsigned long long)saved);
}

// (c) A run: draws 2 us apart, exports now and then, the kick ending submissions (the end time
// noted as EndSubmission does), the GPU finishing submissions some time after they end.
void CheckRun() {
  std::mt19937 rng(285);
  uint64_t old_reads = 0, new_reads = 0, kicks = 0;
  for (int run = 0; run < 400; ++run) {
    mb::Settings s;
    s.on = true;
    s.kick = (run % 4 == 0) ? 0 : (run % 4 == 1) ? 1 : 16;
    s.kick_us = (run % 3 == 0) ? 0 : 500;
    s.kick_idle = (run % 2) == 0;
    if (run == 0) s = mb::PresetFor(mb::kHaloReachTitle);  // Halo's preset (fix 246)
    struct Side {
      mb::KickGate gate;
      uint32_t exports = 0;
      uint64_t end_ns = 0;
      uint64_t submission = 1;  // the open one
      std::vector<uint64_t> ends;  // when each ended submission finishes on the GPU
    } a, b;
    uint64_t now = 1000000;
    for (int draw = 0; draw < 3000; ++draw) {
      now += 2000 + rng() % 3000;
      const bool exports = rng() % 7 == 0;
      const bool can_end = rng() % 11 != 0;
      for (Side* side : {&a, &b}) {
        if (exports) ++side->exports;
        uint64_t completed = 0;
        for (size_t i = 0; i < side->ends.size(); ++i)
          if (side->ends[i] <= now) completed = i + 1;
        const Outcome o = side == &a ? Old(s, side->gate, side->exports, side->end_ns, can_end,
                                           completed, side->submission, now)
                                     : New(s, side->gate, side->exports, side->end_ns, can_end,
                                           completed, side->submission, now);
        (side == &a ? old_reads : new_reads) += uint64_t(o.reads);
        side->gate = o.gate;
        if (o.kick) {
          side->exports = 0;
          side->end_ns = now;
          mb::KickGateReset(side->gate);
          side->ends.push_back(now + 50000 + (uint64_t(side->submission) * 7919) % 300000);
          ++side->submission;
          if (side == &a) ++kicks;
        }
      }
      Expect(SameGate(a.gate, b.gate) && a.exports == b.exports && a.end_ns == b.end_ns &&
                 a.submission == b.submission,
             "(c) the same gate, kicks and submissions draw by draw");
    }
  }
  Expect(new_reads < old_reads, "(c) fewer readings");
  std::printf("  (c) 400 runs x 3000 draws: %llu kicks; clock readings %llu -> %llu\n",
              (unsigned long long)kicks, (unsigned long long)old_reads,
              (unsigned long long)new_reads);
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
  const std::string kick = Body(vk, "void VulkanCommandProcessor::MemexportBatchBeforeDraw(");
  InOrder(kick,
          {"if (mb_batch_.empty() || !submission_open_) {", "uint64_t now = 0;",
           "bool now_read = false;", "auto clock = [&]() -> uint64_t {", "if (!now_read) {",
           "now = xbox360ps5::frame_cost::NowNs();", "now_read = true;",
           "mb::KickDue(mb_settings_, true, mb_exports_in_submission_,",
           "mb_submission_end_ns_, clock)", "CanEndSubmissionImmediately()",
           "if (mb::GateNeedsClock(mb_settings_, kick_due)) {", "clock();",
           "mb::KickGateStep(mb_settings_, mb_kick_gate_, kick_due, now)",
           "GetCurrentSubmission(), now)", "EndSubmission(false);"},
          "the prologue: the lazy reading, one `now` for the gate and the poll");
  size_t reads = 0;
  for (size_t at = kick.find("NowNs()"); at != std::string::npos; at = kick.find("NowNs()", at + 1))
    ++reads;
  Expect(reads == 1, "(d) the prologue reads the clock in one place (the lazy reader)");
  Expect(kick.find("const uint64_t now = xbox360ps5::frame_cost::NowNs();") == std::string::npos,
         "(d) no reading first any more");
  const std::string inner = Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(");
  InOrder(inner,
          {"mb::AgeDueLazy(mb_settings_, mb_batch_.first_ns(),",
           "[] { return xbox360ps5::frame_cost::NowNs(); })) {", "preflight = mb::kPreflightCap;"},
          "the pre-flight's age test reads the clock only with a cap");
  Expect(inner.find("mb::AgeDue(mb_settings_") == std::string::npos,
         "(d) no eager age test left in the pre-flight");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX285
  CheckAge();
  CheckPrologue();
  CheckRun();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-lazy-clock: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: memexport lazy clock reads (fix 285)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("285-memexport-lazy-clock") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 285 but its lazy clock is missing\n");
    return 1;
  }
  std::printf("check-memexport-lazy-clock: fix 285 left out, nothing to check\n");
  return 0;
#endif
}
