// SPDX-License-Identifier: MIT
// Host check for fix 288 (xenia/gpu/vulkan/async_submit.h RoomGate, Worker::Pending and
// SetMaxPending; the chunk end in vulkan_command_processor.cc's IssueDraw; frame_cost.hpp's line).
//
// Fix 134's chunk ends a submission at the first draw past the chunk size and hands it to the
// submit worker. At Halo: Reach's heavy spot (64 KiB chunks, about 9.4 a frame) the worker's
// queue (2 jobs) was full about 28 times a second and the GPU thread waited for room 8.5 ms each
// time. With "room on" (idle) in async-submit.txt the chunk ends there only while the worker is
// idle ("free": while its queue has room), else the submission keeps recording until a later
// draw finds room or the stream reaches the cap; "pending 2-4" sets the queue's depth. Off (no
// "room" line) everything is as before.
//
// Checks: (a) the words: room off/on/idle/free/0/1/2, cap 16-65536, pending 2-4, what the file
// set, fix 134's words unchanged; (b) the gate's truth table; (c) a real Worker on a thread:
// Pending across enqueue, run and drain, the depth clamped and in force; (d) a model of a frame
// (draws recorded on the GPU thread, jobs on the worker, the swap after a drain): off exactly as
// fix 134 alone, idle and free never wait for room, chunks bounded by the cap, every byte
// submitted once, a deeper queue waits less; (e) the 30 s line's text; (f) the tree.
#undef NDEBUG
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "xenia/gpu/vulkan/async_submit.h"
#if defined(XBOX360PS5_FIX288_ROOM_GATE)
#include "xbox360ps5/frame_cost.hpp"
#define HAVE_FIX288 1
#else
#define HAVE_FIX288 0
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
size_t Count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
  return n;
}
// Each part found after the previous one.
bool InOrder(const std::string& text, const std::vector<std::string>& parts, size_t from = 0) {
  size_t at = from;
  for (const std::string& part : parts) {
    at = text.find(part, at);
    if (at == std::string::npos) return false;
    at += part.size();
  }
  return true;
}
// The body of a function from its signature to the first "\n}\n".
std::string Body(const std::string& text, const std::string& signature) {
  const size_t start = text.find(signature);
  if (start == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", start);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

#if HAVE_FIX288
namespace as = xe::gpu::async_submit;

void CheckWords() {
  as::Settings s;
  Expect(s.room == as::kRoomOff && s.cap_kib == 256 && s.pending == 2 && as::kDefaultCapKib == 256 &&
             as::kDefaultPending == 2 && as::kMaxPendingLimit == 4,
         "the defaults: room off, cap 256 KiB, queue 2 (as before)");
  const char* const on_words[] = {"on", "1", "idle"};
  for (const char* word : on_words) {
    as::Settings t;
    Expect(as::Parse(std::string("room ") + word + "\n", t) == 0 && t.room == as::kRoomIdle,
           std::string("room ") + word + ": idle");
  }
  const char* const free_words[] = {"free", "2"};
  for (const char* word : free_words) {
    as::Settings t;
    Expect(as::Parse(std::string("room ") + word + "\n", t) == 0 && t.room == as::kRoomFree,
           std::string("room ") + word + ": free");
  }
  as::Settings t;
  t.room = as::kRoomIdle;
  Expect(as::Parse("room off\n", t) == 0 && t.room == as::kRoomOff, "room off");
  t.room = as::kRoomFree;
  Expect(as::Parse("room 0 # off again\r\n", t) == 0 && t.room == as::kRoomOff, "room 0, a comment, CRLF");
  as::Settings u;
  Expect(as::Parse("room yes\nroom 3\nroom\nroom on off\nROOM on\n", u) == 5 && u.room == as::kRoomOff,
         "room words not understood: counted, nothing set");
  as::Settings c;
  Expect(as::Parse("cap 512\n", c) == 0 && c.cap_kib == 512, "cap 512");
  Expect(as::Parse("cap 16\n", c) == 0 && c.cap_kib == 16 && as::Parse("cap 65536\n", c) == 0 &&
             c.cap_kib == 65536,
         "cap at its bounds");
  Expect(as::Parse("cap 15\ncap 65537\ncap big\ncap -1\ncap 1.5\n", c) == 5 && c.cap_kib == 65536,
         "cap out of bounds or not a number: not understood");
  as::Settings p;
  Expect(as::Parse("pending 3\n", p) == 0 && p.pending == 3 && as::Parse("pending 4\n", p) == 0 &&
             p.pending == 4 && as::Parse("pending 2\n", p) == 0 && p.pending == 2,
         "pending 2, 3, 4");
  Expect(as::Parse("pending 1\npending 5\npending on\n", p) == 3 && p.pending == 2, "pending 1, 5, on: not understood");
  // Fix 134's words exactly as before.
  as::Settings m;
  Expect(as::Parse("mode 1\nchunk 128\nresolves 0\n", m) == 0 && m.mode == 1 && m.chunk_kib == 128 && m.resolves == 0 &&
             m.room == as::kRoomOff,
         "fix 134's words unchanged, the gate untouched");
  as::Settings n;
  n.mode = 2;
  n.chunk_kib = 512;
  Expect(as::Parse("mode 3\nchunk 4\nchunk 70000\nmode\nmode 1 2\nspeed 5\nmode 2 # chunks only\r\n", n) == 6 &&
             n.mode == 2 && n.chunk_kib == 512,
         "fix 134's lines not understood, as before");
  as::Settings q;
  Expect(as::Parse("mode +1\nmode 1x\nmode on\n", q) == 2 && q.mode == 1, "a sign is a number, a suffix is not");
  // What the file set, for the switch line.
  Expect(as::RoomWordsSeen("mode 1\nchunk 64\n") == 0, "seen: none");
  Expect(as::RoomWordsSeen("room on\n") == as::kSeenRoom, "seen: room");
  Expect(as::RoomWordsSeen("room on\ncap 512\npending 3\n") == (as::kSeenRoom | as::kSeenCap | as::kSeenPending),
         "seen: all three");
  Expect(as::RoomWordsSeen("room maybe\ncap 2\npending 9\n") == 0, "seen: only words understood");
  // operator== notices the new words (the settings line is logged on any change).
  as::Settings a, b;
  b.room = as::kRoomIdle;
  as::Settings d;
  d.cap_kib = 512;
  as::Settings e;
  e.pending = 3;
  Expect(a == as::Settings() && !(a == b) && !(a == d) && !(a == e), "a change of room, cap or pending is a change");
  Expect(std::string(as::RoomName(0)) == "off" && std::string(as::RoomName(1)) == "idle" &&
             std::string(as::RoomName(2)) == "free" && std::string(as::RoomName(7)) == "?",
         "the room's names");
}

void CheckGate() {
  const size_t k = 1024;
  // Off or outside mode 1: as before.
  for (uint32_t pending = 0; pending <= 4; ++pending) {
    Expect(as::RoomGate(as::kWorker, as::kRoomOff, 64 * k, 64, 256, pending, 2) == as::kGateEnd, "off: ends");
    Expect(as::RoomGate(as::kChunkOnly, as::kRoomIdle, 64 * k, 64, 256, pending, 2) == as::kGateEnd,
           "mode 2: ends (no worker)");
    Expect(as::RoomGate(as::kOff, as::kRoomFree, 64 * k, 64, 256, pending, 2) == as::kGateEnd, "mode 0: ends");
  }
  Expect(as::RoomGate(as::kWorker, 9, 64 * k, 64, 256, 2, 2) == as::kGateEnd, "an unknown room: ends");
  // Idle.
  Expect(as::RoomGate(as::kWorker, as::kRoomIdle, 64 * k, 64, 256, 0, 2) == as::kGateRoom, "idle, worker idle: ends");
  Expect(as::RoomGate(as::kWorker, as::kRoomIdle, 64 * k, 64, 256, 1, 2) == as::kGateHold, "idle, one job: held");
  Expect(as::RoomGate(as::kWorker, as::kRoomIdle, 255 * k + 1023, 64, 256, 2, 2) == as::kGateHold,
         "idle, busy, below the cap: held");
  Expect(as::RoomGate(as::kWorker, as::kRoomIdle, 256 * k, 64, 256, 2, 2) == as::kGateCap,
         "idle, busy, at the cap: ends at the cap");
  Expect(as::RoomGate(as::kWorker, as::kRoomIdle, 300 * k, 64, 256, 1, 4) == as::kGateCap, "past the cap: ends");
  // The cap never below the chunk.
  Expect(as::RoomGate(as::kWorker, as::kRoomIdle, 256 * k, 512, 256, 1, 2) == as::kGateHold &&
             as::RoomGate(as::kWorker, as::kRoomIdle, 512 * k, 512, 256, 1, 2) == as::kGateCap,
         "a cap below the chunk counts as the chunk");
  // Free.
  Expect(as::RoomGate(as::kWorker, as::kRoomFree, 64 * k, 64, 256, 1, 2) == as::kGateRoom, "free, 1 of 2: ends");
  Expect(as::RoomGate(as::kWorker, as::kRoomFree, 64 * k, 64, 256, 2, 2) == as::kGateHold, "free, 2 of 2: held");
  Expect(as::RoomGate(as::kWorker, as::kRoomFree, 64 * k, 64, 256, 2, 3) == as::kGateRoom &&
             as::RoomGate(as::kWorker, as::kRoomFree, 64 * k, 64, 256, 3, 3) == as::kGateHold,
         "free follows the queue's depth");
  // Every combination: an answer of the four, kGateRoom only with room, kGateCap only at the cap.
  bool sane = true;
  for (uint32_t room = 0; room < as::kRooms; ++room)
    for (uint32_t pending = 0; pending <= 5; ++pending)
      for (uint32_t maxp = 2; maxp <= 4; ++maxp)
        for (size_t kib = 64; kib <= 1024; kib += 8) {
          const uint32_t g = as::RoomGate(as::kWorker, room, kib * k, 64, 256, pending, maxp);
          const bool has_room = room == as::kRoomIdle ? pending == 0 : pending < maxp;
          sane &= g < as::kGates;
          sane &= room == as::kRoomOff ? g == as::kGateEnd : g != as::kGateEnd;
          if (room != as::kRoomOff) {
            sane &= (g == as::kGateRoom) == has_room;
            sane &= !has_room ? (g == as::kGateCap) == (kib >= 256) : true;
          }
        }
  Expect(sane, "the gate over every room, depth, queue and size");
}

// (c) A real worker on its own thread; job n runs until `release` reaches n.
void CheckWorker() {
  as::Worker<int> worker;
  Expect(worker.Pending() == 0 && worker.max_pending() == 2, "a new worker: nothing pending, depth 2");
  std::atomic<int> release{0}, started{0};
  std::thread thread([&] {
    worker.Loop([&](int& job) {
      started.store(job);
      while (release.load() < job) std::this_thread::yield();
    });
  });
  auto wait_for = [](const std::function<bool()>& ready) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready() && std::chrono::steady_clock::now() < give_up) std::this_thread::yield();
    return ready();
  };
  Expect(!worker.Enqueue(1), "the first job: no wait");
  Expect(wait_for([&] { return started.load() == 1; }) && worker.Pending() == 1, "running: 1 pending");
  Expect(!worker.Enqueue(2) && worker.Pending() == 2, "queued behind it: 2 pending");
  worker.SetMaxPending(3);
  Expect(worker.max_pending() == 3, "depth 3");
  Expect(!worker.Enqueue(3) && worker.Pending() == 3, "depth 3: a third job without waiting");
  // A fourth waits for room until job 1 completes.
  std::atomic<bool> fourth_waited{false}, fourth_done{false};
  std::thread producer([&] {
    fourth_waited.store(worker.Enqueue(4));
    fourth_done.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  Expect(!fourth_done.load(), "the fourth waits while 3 of 3 are pending");
  release.store(1);
  producer.join();
  Expect(fourth_done.load() && fourth_waited.load(), "the fourth went in after a job completed, and says it waited");
  Expect(wait_for([&] { return started.load() == 2; }) && worker.Pending() == 3, "jobs 2, 3, 4 pending");
  release.store(4);
  worker.Drain();
  Expect(worker.Pending() == 0 && worker.done() == 4 && worker.enqueued() == 4, "drained: nothing pending");
  worker.SetMaxPending(1);
  Expect(worker.max_pending() == 2, "depth below 2: 2");
  worker.SetMaxPending(9);
  Expect(worker.max_pending() == 4, "depth above 4: 4");
  worker.Stop();
  thread.join();
}

// (d) A model frame. Draws of `draw_kib` recorded on the GPU thread, `record_us` each; at a draw
// past the chunk the gate decides; a hand-off waits while the queue is full; a job takes
// `job_base_us` (its queue submit) plus `job_per_kib_us` a KiB; the swap drains the worker and
// submits the rest on the GPU thread. `use_gate` false: fix 134 alone (the reference).
struct Model {
  uint32_t room = as::kRoomOff, chunk = 64, cap = 256, maxp = 2;
  uint32_t draw_kib = 8, draws = 75, frames = 60;
  double record_us = 400, job_base_us = 3000, job_per_kib_us = 20;
  bool use_gate = true;
};
struct Outcome {
  uint64_t handoffs = 0, room_ends = 0, cap_ends = 0, held_subs = 0, held_draws = 0, room_waits = 0;
  uint64_t bytes_in = 0, bytes_out = 0, bad_idle_ends = 0;
  uint32_t largest_kib = 0;
  double frame_ms = 0;
  std::vector<uint32_t> ends;  // the draw index of every hand-off
};
Outcome Run(const Model& m) {
  Outcome o;
  double t = 0;
  std::deque<double> finishes;  // the worker's jobs, in order
  auto pending = [&](double at) {
    while (!finishes.empty() && finishes.front() <= at) finishes.pop_front();
    return uint32_t(finishes.size());
  };
  uint32_t stream = 0;  // KiB recorded in the open submission
  bool held_this = false;
  uint32_t index = 0;
  for (uint32_t frame = 0; frame < m.frames; ++frame) {
    for (uint32_t draw = 0; draw < m.draws; ++draw, ++index) {
      if (as::ChunkDue(as::kWorker, size_t(stream) * 1024, m.chunk)) {
        const uint32_t now_pending = pending(t);
        const uint32_t gate = m.use_gate ? as::RoomGate(as::kWorker, m.room, size_t(stream) * 1024, m.chunk, m.cap,
                                                        now_pending, m.maxp)
                                         : as::kGateEnd;
        if (gate == as::kGateHold) {
          ++o.held_draws;
          if (!held_this) ++o.held_subs;
          held_this = true;
        } else {
          if (gate == as::kGateRoom) {
            ++o.room_ends;
            if (m.room == as::kRoomIdle && now_pending != 0) ++o.bad_idle_ends;
          }
          if (gate == as::kGateCap) ++o.cap_ends;
          if (pending(t) >= m.maxp) {
            ++o.room_waits;
            while (pending(t) >= m.maxp) t = finishes.front();
          }
          const double start = std::max(t, finishes.empty() ? t : finishes.back());
          finishes.push_back(start + m.job_base_us + m.job_per_kib_us * stream);
          ++o.handoffs;
          o.ends.push_back(index);
          o.bytes_out += stream;
          o.largest_kib = std::max(o.largest_kib, stream);
          stream = 0;
          held_this = false;
        }
      }
      stream += m.draw_kib;
      o.bytes_in += m.draw_kib;
      t += m.record_us;
    }
    // The swap: drain, then its own submission on the GPU thread.
    if (!finishes.empty()) t = std::max(t, finishes.back());
    finishes.clear();
    t += m.job_base_us + m.job_per_kib_us * stream;
    o.bytes_out += stream;
    stream = 0;
    held_this = false;
  }
  o.frame_ms = t / 1000.0 / m.frames;
  return o;
}

void CheckModel() {
  Model reference;
  reference.use_gate = false;
  const Outcome before = Run(reference);
  Model off;
  const Outcome gate_off = Run(off);
  Expect(gate_off.ends == before.ends && gate_off.room_waits == before.room_waits && gate_off.frame_ms == before.frame_ms,
         "off: the same chunk ends, waits and time as fix 134 alone");
  Expect(before.room_waits > 0, "the model's heavy spot: fix 134 alone waits for room (" +
                                    std::to_string(before.room_waits) + ")");
  Model idle;
  idle.room = as::kRoomIdle;
  const Outcome on = Run(idle);
  Model free_room;
  free_room.room = as::kRoomFree;
  const Outcome free_out = Run(free_room);
  Model deeper;
  deeper.maxp = 3;
  const Outcome deep = Run(deeper);
  std::printf("model (64 KiB chunks, 600 KiB a frame, 60 frames): fix 134 alone %.2f chunks/frame, %.2f room waits/frame, "
              "%.2f ms/frame; idle %.2f chunks/frame (%.2f held, %.2f at the cap), %.2f room waits, %.2f ms; free %.2f "
              "chunks, %.2f waits, %.2f ms; off with depth 3 %.2f waits, %.2f ms\n",
              double(before.handoffs) / 60, double(before.room_waits) / 60, before.frame_ms, double(on.handoffs) / 60,
              double(on.held_subs) / 60, double(on.cap_ends) / 60, double(on.room_waits) / 60, on.frame_ms,
              double(free_out.handoffs) / 60, double(free_out.room_waits) / 60, free_out.frame_ms,
              double(deep.room_waits) / 60, deep.frame_ms);
  for (const Outcome* o : {&on, &free_out}) {
    Expect(o->room_waits == 0, "with the gate a chunk never waits for room");
    Expect(o->bytes_out == o->bytes_in, "every recorded KiB submitted once");
    Expect(o->largest_kib <= 256 + 8, "no chunk past the cap and one draw");
    Expect(o->held_subs > 0 && o->held_draws >= o->held_subs, "submissions held back, each at one draw or more");
  }
  Expect(on.bad_idle_ends == 0, "idle: every early end with the worker idle");
  Expect(on.handoffs < before.handoffs, "idle: fewer, larger chunks than fix 134 alone");
  Expect(on.frame_ms <= before.frame_ms, "idle: the model's frame no slower than fix 134 alone");
  Expect(deep.room_waits < before.room_waits, "depth 3: fewer waits for room than 2");
  Expect(gate_off.bytes_out == gate_off.bytes_in, "off: every KiB submitted once");
  // A worker that is never idle: every chunk ends at the cap.
  Model slow;
  slow.room = as::kRoomIdle;
  slow.job_base_us = 40000;
  const Outcome capped = Run(slow);
  Expect(capped.cap_ends > 0 && capped.largest_kib <= 256 + 8 && capped.bytes_out == capped.bytes_in,
         "a worker never idle: the chunks end at the cap, no larger");
  // An idle worker everywhere (quick jobs): the chunks are fix 134's.
  Model quick;
  quick.room = as::kRoomIdle;
  quick.job_base_us = 100;
  quick.job_per_kib_us = 1;
  Model quick_ref = quick;
  quick_ref.use_gate = false;
  Expect(Run(quick).ends == Run(quick_ref).ends, "a worker always idle: the same small chunks as before");
}

// (e) The 30 s line's added part.
void CheckLine() {
  namespace fc = xbox360ps5::frame_cost;
  fc::AsyncSubmitReporter reporter;
  reporter.Line(1.0, 30);  // the baseline
  const std::string off_line = reporter.Line(30.0, 600);
  Expect(!Has(off_line, "room gate"), "off with depth 2: the line as before");
  fc::async_room_now.store(1);
  fc::async_cap_kib_now.store(256);
  fc::async_pending_now.store(2);
  fc::async_chunks_room.fetch_add(1800);
  fc::async_chunks_cap.fetch_add(600);
  fc::async_chunks_held.fetch_add(1200);
  fc::async_held_draws.fetch_add(12000);
  const std::string on_line = reporter.Line(30.0, 600);
  const std::string want =
      "; room gate (fix 288: room idle, cap 256 KiB, worker queue 2) per frame: chunks ended early (worker idle) 3.00, "
      "ended at the cap 1.00, held back for room 2.00 (at 20.0 draws)";
  Expect(on_line.size() > want.size() && on_line.substr(on_line.size() - want.size()) == want,
         "the line's room part: " + on_line.substr(on_line.find("; room gate") == std::string::npos
                                                       ? 0
                                                       : on_line.find("; room gate")));
  fc::async_room_now.store(0);
  fc::async_pending_now.store(3);
  const std::string deep_line = reporter.Line(30.0, 600);
  Expect(Has(deep_line, "; room gate (fix 288: room off, cap 256 KiB, worker queue 3) per frame: chunks ended early "
                        "(gate off) 0.00, ended at the cap 0.00, held back for room 0.00 (at 0.0 draws)"),
         "depth 3 alone: the part, since the last line");
  fc::async_room_now.store(2);
  fc::async_pending_now.store(2);
  Expect(Has(reporter.Line(30.0, 600), "(fix 288: room free, cap 256 KiB, worker queue 2) per frame: chunks ended early "
                                       "(worker had room)"),
         "free: named");
  fc::async_room_now.store(0);
  fc::async_pending_now.store(2);
}

// (f) The tree.
void CheckTree() {
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  const std::string game_main = ReadText("src/canary_game_main.cpp");
  Expect(!vk.empty() && !vh.empty(), "the tree's processor");
  // The draw's chunk end, gated between the chunk test and CanEndSubmissionImmediately.
  const size_t draw = vk.find("bool VulkanCommandProcessor::IssueDraw(xenos::PrimitiveType prim_type,");
  const size_t inner = vk.find("IssueDrawInner(prim_type, index_count, index_buffer_info,", draw);
  Expect(draw != std::string::npos &&
             InOrder(vk,
                     {"async_submit::ChunkDue(async_settings_.mode,", "AsyncChunkRoom() &&",
                      "CanEndSubmissionImmediately()) {",
                      "xbox360ps5::frame_cost::async_chunks.fetch_add(1, std::memory_order_relaxed);",
                      "if (async_gate_last_ == async_submit::kGateRoom) {  // fix 288",
                      "async_chunks_room.fetch_add(1, std::memory_order_relaxed);",
                      "} else if (async_gate_last_ == async_submit::kGateCap) {",
                      "async_chunks_cap.fetch_add(1, std::memory_order_relaxed);", "EndSubmission(false);"},
                     draw) &&
             vk.find("EndSubmission(false);", draw) < inner,
         "the chunk end before the draw: the gate, then the counts by answer");
  // Only that chunk end is gated: the swap, the drains and every other EndSubmission as before.
  Expect(Count(vk, "AsyncChunkRoom()") == 2 && Count(vh, "bool AsyncChunkRoom();  // fix 288") == 1,
         "AsyncChunkRoom: defined once, called only at the draw's chunk end");
  const std::string gate = Body(vk, "bool VulkanCommandProcessor::AsyncChunkRoom() {");
  Expect(InOrder(gate, {"if (async_settings_.room == async_submit::kRoomOff ||",
                        "async_settings_.mode != async_submit::kWorker) {", "async_gate_last_ = async_submit::kGateEnd;",
                        "return true;", "const uint32_t pending = async_worker_ ? async_worker_->Pending() : 0;",
                        "async_submit::RoomGate(", "async_settings_.cap_kib, pending, async_settings_.pending);",
                        "if (async_gate_last_ != async_submit::kGateHold) {", "return true;",
                        "async_held_draws.fetch_add(1, std::memory_order_relaxed);",
                        "if (async_held_submission_ != submission) {",
                        "async_chunks_held.fetch_add(1, std::memory_order_relaxed);", "return false;"}),
         "the gate: off at once, the pending count without a lock, held counted once a submission");
  Expect(!Has(gate, "Busy()") && !Has(gate, "steady_clock") && !Has(gate, "mutex") && !Has(gate, "XELOG"),
         "the gate takes no lock, reads no clock and logs nothing");
  // The depth and the pool.
  const std::string hand = Body(vk, "bool VulkanCommandProcessor::HandOffSubmission() {");
  Expect(InOrder(hand, {"XELOGW(\"Async submit (fix 134): the submit worker thread started\");",
                        "if (async_pending_applied_ != async_settings_.pending) {",
                        "while (async_command_buffers_.size() < size_t(async_settings_.pending) + 1) {",
                        "async_free_command_buffers_.push_back(async_command_buffers_.back().get());",
                        "async_worker_->SetMaxPending(async_settings_.pending);",
                        "async_pending_applied_ = async_settings_.pending;", "async_free_command_buffers_.pop_back();",
                        "async_worker_->Enqueue(std::move(job));"}),
         "the pool grows to the depth plus one before the depth is raised, before the job takes a buffer");
  Expect(Has(vh, "uint32_t async_pending_applied_ = async_submit::kDefaultPending;"), "the depth applied starts at 2");
  // The settings and the switch line.
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::RefreshAsyncSubmitSettings() {");
  Expect(InOrder(refresh, {"uint32_t room_seen = 0;  // fix 288", "not_understood = async_submit::Parse(text, next);",
                           "room_seen = async_submit::RoomWordsSeen(text);  // fix 288",
                           "if (async_settings_logged_ && next == async_settings_) {",
                           "async_room_now.store(next.room, std::memory_order_relaxed);  // fix 288",
                           "async_cap_kib_now.store(next.cap_kib, std::memory_order_relaxed);",
                           "async_pending_now.store(next.pending, std::memory_order_relaxed);",
                           "XELOGW(\"Async submit (fix 134): mode {} ({}), chunk {} KiB",
                           "XELOGW(\"Async submit room gate (fix 288): room {} ({}; from {}), cap {} KiB (from {}), "
                           "worker \"\n         \"queue {} (from {}){}\",",
                           "\"a chunk ends early only while the submit worker is idle, else at a later draw or \"",
                           "\"chunks end at the chunk size, as before\"", "from(async_submit::kSeenRoom)",
                           "from(async_submit::kSeenCap)", "from(async_submit::kSeenPending)",
                           "\"; not in force: only mode 1 has the worker\""}),
         "the settings: the gate's words from the file, its state for the line, its switch line after fix 134's");
  Expect(Has(refresh, "return (room_seen & bit) ? \"async-submit.txt\" : \"the default\";"),
         "the switch line says where each word came from");
  // The worker's pending count stored under its lock at every change.
  const std::string ash = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/async_submit.h");
  Expect(Count(ash, "pending_.store(uint32_t(Count()), std::memory_order_relaxed);  // fix 288") == 2 &&
             InOrder(ash, {"queue_.push_back(std::move(job));", "pending_.store(uint32_t(Count())", "running_ = false;",
                           "pending_.store(uint32_t(Count())"}),
         "the pending count stored after the push and after a job");
  // The 30 s line still follows fix 130's.
  Expect(game_main.find("static xbox360ps5::frame_cost::AsyncSubmitReporter frame_cost_async_submit;") != std::string::npos,
         "the async submit line is still written");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX288
  CheckWords();
  CheckGate();
  CheckWorker();
  CheckModel();
  CheckLine();
  CheckTree();
  if (failures) {
    std::printf("check-async-room-gate: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: room-gated chunk end (fix 288)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("288-room-gated-chunk") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 288 but async_submit.h has no room gate\n");
    return 1;
  }
  std::printf("skipped: fix 288 not in this tree\n");
  return 0;
#endif
}
