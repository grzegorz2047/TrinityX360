// SPDX-License-Identifier: MIT
// Fix 243 (xbox360ps5/memexport_batch.hpp, "kick-idle on" in memexport-batch.txt): fix 235's
// kick ends the open submission only once the GPU has run every earlier submission.
//  (a) the switch word: "kick-idle on|off" (default off) and its "on" never switches fix 235
//      itself; the switch line names it; a change of it alone is a change of the settings;
//  (b) the gate: no kick due = nothing; without kick-idle a due kick ends the submission at
//      once; with it the draw prologue asks the completion timeline at most every 100 us and
//      kicks only when the newest completed submission is the one before the open one; the
//      waiting time and the counters; a submission ended for another reason starts it over;
//  (c) a model of a heavy Halo: Reach frame (draws that add GPU work, a kick every 16
//      exports, sync point closes that wait for the GPU) with vkQueueSubmit blocking while
//      earlier work runs, as fix 130's "queue submit" line measured on the console: with the
//      gate no kick is submitted behind running work, every waiting kick goes out within one
//      poll interval and one draw of the GPU going idle, the GPU runs the same work, and the
//      thread's time is not longer than with today's kick;
//  (d) the assembled tree: the gate in MemexportBatchBeforeDraw after fix 235's KickDue and
//      CanEndSubmissionImmediately guard and before EndSubmission, the completion timeline
//      asked only on a poll step, the reset where EndSubmission notes the end, the 30 s line,
//      the member.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 243, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_batch.hpp")
#include "xbox360ps5/memexport_batch.hpp"
#endif
#if defined(XBOX360PS5_FIX243_KICK_IDLE)
#define HAVE_FIX243 1
#else
#define HAVE_FIX243 0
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

#if HAVE_FIX243
namespace mb = xbox360ps5::memexport_batch;

mb::Settings P(const std::string& text) { return mb::Parse(text.data(), text.size()); }

void CheckWords() {
  Expect(!mb::Settings().kick_idle, "(a) kick-idle is off by default");
  const mb::Settings a = P("on kick-idle on\r\n");
  Expect(a.on && a.kick_idle && a.not_understood == 0, "(a) \"on kick-idle on\"");
  const mb::Settings b = P("off kick-idle on");
  Expect(!b.on && b.kick_idle && b.not_understood == 0,
         "(a) the \"on\" after kick-idle does not switch fix 235 on");
  const mb::Settings c = P("on kick-idle off");
  Expect(c.on && !c.kick_idle, "(a) \"kick-idle off\"");
  const mb::Settings d = P("on kick-idle");
  Expect(d.on && !d.kick_idle && d.not_understood == 1, "(a) kick-idle without on/off is not understood");
  const mb::Settings e = P("on kick-idle maybe");
  Expect(e.on && !e.kick_idle && e.not_understood >= 1, "(a) kick-idle with junk is not understood");
  Expect(P("on") != P("on kick-idle on"), "(a) a change of kick-idle alone is a change");
  Expect(P("on kick 4 kick-idle on").kick == 4, "(a) other words still parsed with it");
  const std::string with = mb::Describe(P("on kick-idle on"), "f", 1.0, false);
  const std::string without = mb::Describe(P("on"), "f", 1.0, false);
  Expect(with.find("only once the GPU ran the earlier submissions (fix 243)") != std::string::npos,
         "(a) the switch line names the gate: " + with);
  Expect(with.find("kick every 16 exports or 500 us") != std::string::npos,
         "(a) the switch line keeps fix 235's kick words");
  Expect(without.find("fix 243") == std::string::npos, "(a) no gate words without kick-idle");
}

void CheckGate() {
  const mb::Settings off = P("on");
  const mb::Settings on = P("on kick-idle on");
  mb::KickGate g;
  Expect(mb::KickGateStep(on, g, false, 5) == mb::KickStep::kNone, "(b) no kick due: nothing");
  Expect(mb::KickGateStep(off, g, false, 5) == mb::KickStep::kNone, "(b) no kick due, gate off");
  Expect(mb::KickGateStep(off, g, true, 5) == mb::KickStep::kKick, "(b) gate off: kick at once");
  Expect(mb::KickGateStep(on, g, true, 5) == mb::KickStep::kPoll, "(b) gate on: first a poll");
  // The GPU still runs submission 9 of 10 (open: 11).
  Expect(!mb::KickPolled(g, 8, 11, 1000), "(b) earlier work running: no kick");
  Expect(g.deferred == 1 && g.polls == 1 && g.kicks == 0 && g.waiting_since_ns == 1000,
         "(b) the deferral is counted and its start kept");
  Expect(mb::KickGateStep(on, g, true, 1000 + mb::kKickIdlePollNs - 1) == mb::KickStep::kWait,
         "(b) no poll within 100 us");
  Expect(mb::KickGateStep(on, g, true, 1000 + mb::kKickIdlePollNs) == mb::KickStep::kPoll,
         "(b) a poll after 100 us");
  Expect(!mb::KickPolled(g, 9, 11, 101000), "(b) submission 10 still running: no kick");
  Expect(mb::KickPolled(g, 10, 11, 201000), "(b) all earlier ones done: kick");
  Expect(g.kicks == 1 && g.deferred == 2 && g.polls == 3 && g.waiting_since_ns == 0 &&
             g.kicked_waiting_ns == 200000,
         "(b) the counters and the waiting time");
  Expect(mb::KickPolled(g, 20, 20, 400000), "(b) completed past the open one's predecessor: kick");
  mb::KickGate r;
  mb::KickPolled(r, 1, 5, 7000);
  mb::KickGateReset(r);
  Expect(r.waiting_since_ns == 0 && r.next_poll_ns == 0 &&
             mb::KickGateStep(on, r, true, 7001) == mb::KickStep::kPoll,
         "(b) a submission ended for another reason starts the gate over");
  const std::string line = mb::KickGateLine(g, true, 30.0);
  Expect(line.find("Memexport kick gate, last 30 s (fix 243, on): 2 kicks after the GPU ran the "
                   "earlier submissions, 2 polls found it still running; a waiting kick waited "
                   "0.10 ms on average") != std::string::npos,
         "(b) the 30 s line: " + line);
}

// (c) The model. Times in ns. The thread records draws one after another; each adds GPU work.
// A submission ended behind running GPU work blocks the thread until that work is done (the
// console's vkQueueSubmit with the kick: about 0.62 ms each against 0.02-0.04 ms when idle).
struct ModelResult {
  uint64_t thread_ns = 0, gpu_busy_ns = 0, submissions = 0, kicks = 0;
  uint64_t kicks_behind_work = 0;  // kicks ended while earlier work ran (closes wait anyway)
  uint64_t max_idle_to_kick_ns = 0;  // GPU idle with a kick waiting, until that kick
  uint64_t blocked_ns = 0;
};

ModelResult RunModel(const mb::Settings& s, uint64_t draw_cpu_ns, uint64_t draw_gpu_ns,
                     uint32_t draws, uint32_t close_every) {
  ModelResult r;
  uint64_t now = 0;
  uint64_t gpu_free_at = 0;   // when the GPU finishes everything submitted
  uint64_t open_gpu_ns = 0;   // work in the open submission
  uint32_t exports_in_submission = 0;
  uint64_t submission_end_ns = 0;
  uint64_t submitted = 0, completed_marker = 0;  // submission numbers
  std::vector<std::pair<uint64_t, uint64_t>> done_at;  // (submission, its end time)
  mb::KickGate gate;
  const uint64_t submit_ns = 30000;  // 0.03 ms when nothing runs
  auto completed = [&](uint64_t t) {
    uint64_t c = completed_marker;
    for (const auto& d : done_at)
      if (d.second <= t) c = std::max(c, d.first);
    return c;
  };
  auto submit = [&](bool kick) {
    if (now < gpu_free_at) {
      if (kick) ++r.kicks_behind_work;
      r.blocked_ns += gpu_free_at - now;
      now = gpu_free_at;  // blocks until the earlier work ran
    }
    now += submit_ns;
    const uint64_t start = std::max(now, gpu_free_at);
    gpu_free_at = start + open_gpu_ns;
    r.gpu_busy_ns += open_gpu_ns;
    ++submitted;
    done_at.emplace_back(submitted, gpu_free_at);
    open_gpu_ns = 0;
    exports_in_submission = 0;
    submission_end_ns = now;
    mb::KickGateReset(gate);
    ++r.submissions;
    if (kick) ++r.kicks;
  };
  uint64_t idle_with_waiting_kick_since = 0;
  for (uint32_t i = 1; i <= draws; ++i) {
    // The draw prologue: fix 235's kick, through the gate.
    const bool due = mb::KickDue(s, true, exports_in_submission, now - submission_end_ns);
    bool kick = false;
    switch (mb::KickGateStep(s, gate, due, now)) {
      case mb::KickStep::kNone:
      case mb::KickStep::kWait:
        break;
      case mb::KickStep::kKick:
        kick = true;
        break;
      case mb::KickStep::kPoll:
        kick = mb::KickPolled(gate, completed(now), submitted + 1, now);
        break;
    }
    if (due && !kick && now >= gpu_free_at && !idle_with_waiting_kick_since)
      idle_with_waiting_kick_since = std::max(gpu_free_at, gate.waiting_since_ns);
    if (kick) {
      if (idle_with_waiting_kick_since)
        r.max_idle_to_kick_ns = std::max(r.max_idle_to_kick_ns, now - idle_with_waiting_kick_since);
      idle_with_waiting_kick_since = 0;
      submit(true);
    }
    // The draw.
    now += draw_cpu_ns;
    open_gpu_ns += draw_gpu_ns;
    ++exports_in_submission;
    // A sync point close: submit and wait for everything.
    if (i % close_every == 0) {
      submit(false);
      now = std::max(now, gpu_free_at);
      idle_with_waiting_kick_since = 0;
    }
  }
  submit(false);
  now = std::max(now, gpu_free_at);
  r.thread_ns = now;
  return r;
}

void CheckModel() {
  const mb::Settings plain = P("on");
  const mb::Settings gated = P("on kick-idle on");
  // Halo's heavy frame on 1.0.8-work-halo-233-236 (C1/C3): about 120 closes a second (6 a
  // frame), 2,750 draws a frame, GPU work about 21.5 ms a frame. Draw recording and GPU work
  // in the ratio of the console's numbers (GPU-bound chunks) and the reverse.
  struct Case {
    uint64_t cpu, gpu;
    uint32_t close_every;
  } cases[] = {{4500, 7800, 460}, {7800, 4500, 460}, {6000, 6000, 160}, {3000, 9000, 2000}};
  for (const Case& c : cases) {
    const ModelResult a = RunModel(plain, c.cpu, c.gpu, 2760 * 3, c.close_every);
    const ModelResult b = RunModel(gated, c.cpu, c.gpu, 2760 * 3, c.close_every);
    char what[200];
    std::snprintf(what, sizeof(what), "draw %llu/%llu ns, close every %u: thread %.2f -> %.2f ms, "
                  "kicks %llu -> %llu, blocked %.2f -> %.2f ms",
                  (unsigned long long)c.cpu, (unsigned long long)c.gpu, c.close_every,
                  a.thread_ns / 1e6, b.thread_ns / 1e6, (unsigned long long)a.kicks,
                  (unsigned long long)b.kicks, a.blocked_ns / 1e6, b.blocked_ns / 1e6);
    std::printf("  model %s\n", what);
    Expect(b.kicks_behind_work == 0,
           std::string("(c) the gate never kicks behind running work: ") + what);
    Expect(b.gpu_busy_ns == a.gpu_busy_ns, std::string("(c) the GPU runs the same work: ") + what);
    Expect(b.max_idle_to_kick_ns <= mb::kKickIdlePollNs + c.cpu,
           std::string("(c) a waiting kick goes out within one poll and one draw of the GPU "
                       "going idle: ") + what);
    Expect(b.thread_ns <= a.thread_ns,
           std::string("(c) the thread is not slower than with today's kick: ") + what);
    if (c.gpu > c.cpu) {
      Expect(a.kicks_behind_work > 0, std::string("(c) today's kick does submit behind work "
                                                    "when the GPU is the slower side: ") + what);
      Expect(b.kicks > 0, std::string("(c) the gate still kicks: ") + what);
    }
  }
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts, const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(d) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vkh =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!vk.empty() && !vkh.empty(), "(d) the assembled tree's vulkan_command_processor");
  const std::string kick = Body(vk, "void VulkanCommandProcessor::MemexportBatchBeforeDraw(");
  InOrder(kick,
          {"mb::KickDue(mb_settings_", "CanEndSubmissionImmediately()",
           "mb::KickGateStep(mb_settings_, mb_kick_gate_, kick_due, now)",
           "case mb::KickStep::kWait:", "return;", "case mb::KickStep::kPoll:",
           "mb::KickPolled(mb_kick_gate_", "completion_timeline_.UpdateAndGetCompletedSubmission()",
           "GetCurrentSubmission(), now)", "return;", "++mb_stats_.kicks;", "EndSubmission(false);"},
          "the gate between fix 235's due test and the kick");
  Expect(kick.find("UpdateAndGetCompletedSubmission") ==
             kick.rfind("UpdateAndGetCompletedSubmission"),
         "(d) the completion timeline is asked in one place (the poll step)");
  const std::string end = Body(vk, "bool VulkanCommandProcessor::EndSubmission(bool is_swap) {");
  InOrder(end,
          {"mb_exports_in_submission_ = 0;", "mb_submission_end_ns_ = xbox360ps5::frame_cost::NowNs();",
           "KickGateReset(mb_kick_gate_);"},
          "EndSubmission starts the gate over where fix 235 notes the end");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::MemexportBatchRefresh() {");
  InOrder(refresh, {"mb::SummaryLine(", "mb::KickGateLine(mb_kick_gate_", "mb_stats_ = mb::Stats();"},
          "the gate's 30 s line after fix 235's");
  Expect(vkh.find("xbox360ps5::memexport_batch::KickGate mb_kick_gate_;") != std::string::npos,
         "(d) the member");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX243
  CheckWords();
  CheckGate();
  CheckModel();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-kick-idle: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: memexport kick gate (fix 243)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("243-memexport-kick-idle") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 243 but memexport_batch.hpp has no kick gate\n");
    return 1;
  }
  std::printf("check-memexport-kick-idle: fix 243 left out, nothing to check\n");
  return 0;
#endif
}
