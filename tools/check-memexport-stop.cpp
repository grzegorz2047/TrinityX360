// SPDX-License-Identifier: MIT
// Fix 282: no deferral and no watch hook left at exit or at a title switch, now that Halo: Reach
// runs fix 278 without a switch file (xbox360ps5/memexport_wait_touch.hpp, the Vulkan command
// processor). Checked here:
//  (a) exit: ShutdownContext stops 278 (MemexportWaitTouchStop) before the submit worker stops,
//      the queue drains and fix 235's buffer goes; Stop takes the pass hook away first, ends a
//      period still open as a lifecycle close (its bytes delivered, the waiting threads let go),
//      ends a deferral left open with the device lost, then takes the touch hook and the pass
//      hook's pointers away; the pass hook and the JIT guard refuse once those are gone;
//  (b) title switch: the switch is read with the running title once a second; a title without
//      the preset gets 278 off, the pass hook goes, and the next draw closes the deferral still
//      open as a lifecycle close; both close paths (delivered or failed) let the waiters go;
//  (c) a model of the refresh, sync points, draws, closes, title switches, device loss and Stop
//      (random runs): at Stop and after a title switch and a draw, nothing is deferred, nothing
//      pending, no pass hook; nothing defers while 278 is off;
//  (d) real threads: a thread waiting on a deferred page is let go by Stop's close and by Stop
//      with the device lost, well before its timeout; after Stop a touch does not wait.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 282, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "xbox360ps5/memexport_batch.hpp"
#if __has_include("xbox360ps5/memexport_wait_touch.hpp")
#include "xbox360ps5/memexport_wait_touch.hpp"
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
  std::string out;
  for (char c : s.str())
    if (c != '\r') out += c;
  return out;
}

#if HAVE_FIX282
namespace wt = xbox360ps5::wait_on_touch;
namespace mb = xbox360ps5::memexport_batch;

std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  if (text.empty()) {
    Expect(false, what + ": the function is missing");
    return;
  }
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, what + ": missing or out of order: " + p);
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vh =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!vk.empty() && !vh.empty(), "the tree's vulkan_command_processor.cc and .h");
  Expect(vh.find("void MemexportWaitTouchStop();") != std::string::npos,
         "(a) MemexportWaitTouchStop is declared");
  // (a) exit.
  InOrder(Body(vk, "void VulkanCommandProcessor::ShutdownContext() {"),
          {"MemexportWaitTouchStop();", "StopAsyncSubmit();", "AwaitAllQueueOperationsCompletion();",
           "MemexportBatchFreeBuffer();"},
          "(a) ShutdownContext: 278 stops before the worker, the drain and 235's buffer");
  const std::string stop = Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchStop() {");
  InOrder(stop,
          {"mt::pass_hook.store(nullptr, std::memory_order_relaxed);", "wt_on_ = false;",
           "hz_on_ = false;", "if (!mb_batch_.empty() && !device_lost_) {",
           "FlushMemexportBatch(mb::kLifecycle);",
           "if (wt::Global().deferred.load(std::memory_order_seq_cst)) {",
           "wt::Closed(wt::Global());", "mt::hook.store(nullptr, std::memory_order_relaxed);",
           "wt_pass_memory = nullptr;", "wt_code_cache = nullptr;"},
          "(a) Stop: pass hook, off, the lifecycle close, a deferral left open, touch hook, pointers");
  InOrder(Body(vk, "bool VulkanCommandProcessor::MemexportPassHook("),
          {"xe::Memory* const memory = wt_pass_memory;",
           "if (!memory || !gate.deferred.load(std::memory_order_seq_cst)) {", "return false;"},
          "(a) the pass hook refuses without its memory or a deferral");
  InOrder(Body(vk, "static bool WtJitCode(uint64_t pc, uint8_t* out16) {"),
          {"xe::cpu::backend::CodeCache* const code_cache = wt_code_cache;",
           "if (!code_cache || !pc) {", "return false;"},
          "(a) the JIT guard refuses without the code cache");
  const std::string flush = Body(vk, "void VulkanCommandProcessor::FlushMemexportBatch(uint32_t cause) {");
  InOrder(flush,
          {"if (!xbox360ps5::frame_cost::OnGpuThread()) {", "MemexportBatchLatch(",
           "const bool wt_was_deferred =", "if (!ok) {", "if (wt_was_deferred) {",
           "xbox360ps5::wait_on_touch::Closed(xbox360ps5::wait_on_touch::Global());",
           "mb_batch_.Reset();", "return;"},
          "(b) a failed close lets the waiters go");
  size_t closes = 0;
  for (size_t at = flush.find("wait_on_touch::Closed("); at != std::string::npos;
       at = flush.find("wait_on_touch::Closed(", at + 1)) {
    ++closes;
  }
  Expect(closes >= 2, "(b) both close paths (delivered, failed) let the waiters go");
  // (b) title switch.
  const std::string refresh =
      Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchRefresh() {");
  InOrder(refresh,
          {"now - wt_checked_ < std::chrono::seconds(1)",
           "wt::LoadSwitchFor(XBOX360PS5_DATA_ROOT \"/memexport-wait-touch.txt\",",
           "kernel_state_ ? kernel_state_->title_id() : 0,", "bool on = wt_settings_.on;",
           "if (on) {", "mt::pass_hook.store(&VulkanCommandProcessor::MemexportPassHook,",
           "} else {", "mt::pass_hook.store(nullptr, std::memory_order_relaxed);", "wt_on_ = on;",
           "hz_on_ = on && wt_settings_.hazard_upload;"},
          "(b) the refresh: the running title once a second; off takes the pass hook away");
  InOrder(vk,
          {"if (XE_UNLIKELY(wt_on_ || xbox360ps5::wait_on_touch::Global().deferred.load(",
           "MemexportWaitTouchServe(false);"},
          "(b) a draw serves a deferral left open after the switch-off");
  InOrder(Body(vk, "void VulkanCommandProcessor::MemexportWaitTouchServe(bool idle_point) {"),
          {"if (!gate.deferred.load(std::memory_order_seq_cst)) {", "if (mb_batch_.empty()) {",
           "wt::Closed(gate);", "if (!wt_on_) {", "FlushMemexportBatch(mb::kLifecycle);"},
          "(b) serving with 278 off: a lifecycle close");
  InOrder(Body(vk, "void VulkanCommandProcessor::OnMemexportSyncPoint("),
          {"if (XE_UNLIKELY(wt_on_) && MemexportDefer(cause, address, length)) {",
           "FlushMemexportBatch(cause);"},
          "(c) a sync point defers only while 278 is on");
}

// (b) the switch for two titles in a row: the preset, then off.
void CheckSwitchModel() {
  std::string from;
  const wt::Settings halo = wt::Choose(false, nullptr, 0, "/f", 0x4D53085B, &from);
  const wt::Settings next = wt::Choose(false, nullptr, 0, "/f", 0x545407F2, &from);
  Expect(halo.on && !next.on && halo != next,
         "(b) Halo, then another title: on, then off (the refresh sees a change)");
  const wt::Settings back = wt::Choose(false, nullptr, 0, "/f", 0x4D53085B, &from);
  Expect(back == halo, "(b) back to Halo: the preset again");
}

// (c) The command processor's 278 state, as the tree's code above runs it.
struct Model {
  bool settings_on = false;  // wt_settings_.on
  bool latch = false;
  bool wt_on = false;
  bool pass_hook = false, touch_hook = false;
  bool device_lost = false;
  bool stopped = false;
  uint32_t pending = 0;  // mb_batch_'s pieces
  wt::Gate* gate = nullptr;
  uint64_t lifecycle_closes = 0, delivered = 0, failed = 0;

  void Close(bool lifecycle) {  // FlushMemexportBatch, on the GPU thread
    if (!pending) return;
    const bool was = gate->deferred.load();
    if (lifecycle) ++lifecycle_closes;
    pending = 0;
    if (device_lost) {
      ++failed;
    } else {
      ++delivered;
    }
    if (was) wt::Closed(*gate);
  }
  void Refresh(uint32_t title, int file) {  // file: -1 none, 0 "off", 1 "on"
    if (stopped) return;
    std::string from;
    const char* text = file == 0 ? "off" : "on";
    const wt::Settings s =
        wt::Choose(file >= 0, text, file >= 0 ? std::strlen(text) : 0, "/f", title, &from);
    if (s.on != settings_on) latch = false;
    settings_on = s.on;
    bool on = settings_on && !latch;
    touch_hook = touch_hook || on;
    pass_hook = on;
    wt_on = on;
  }
  void Serve() {  // MemexportWaitTouchServe
    if (!gate->deferred.load()) return;
    if (!pending) {
      wt::Closed(*gate);
      return;
    }
    if (!wt_on) {
      Close(true);
      return;
    }
    if (gate->request.load() || gate->latch.load()) Close(false);
  }
  void Draw() {
    if (stopped) return;
    if (wt_on || gate->deferred.load()) Serve();
  }
  void Export() {
    if (!stopped) ++pending;
  }
  void SyncPoint() {
    if (stopped) return;
    if (wt_on) Serve();
    if (!pending) return;
    if (wt_on) {
      wt::BeginDeferral(*gate);
      return;
    }
    Close(false);
  }
  void Stop() {  // MemexportWaitTouchStop
    pass_hook = false;
    wt_on = false;
    if (pending && !device_lost) Close(true);
    if (gate->deferred.load()) wt::Closed(*gate);
    touch_hook = false;
    stopped = true;
  }
};

void CheckModel() {
  uint64_t runs_deferred_at_stop = 0, title_switches = 0, lost_runs = 0;
  for (uint32_t seed = 1; seed <= 2000; ++seed) {
    std::mt19937 rng(seed);
    wt::Gate gate;
    Model m;
    m.gate = &gate;
    const uint32_t titles[] = {0x4D53085B, 0x545407F2, 0, 0x454108E2};
    uint32_t title = titles[rng() % 4];
    m.Refresh(title, -1);
    bool deferred_once = false;
    for (int step = 0; step < 300; ++step) {
      const uint32_t op = rng() % 20;
      if (op < 6) {
        m.Export();
      } else if (op < 10) {
        m.SyncPoint();
        if (gate.deferred.load()) {
          deferred_once = true;
          Expect(m.wt_on, "(c) a deferral starts only while 278 is on, seed " + std::to_string(seed));
        }
      } else if (op < 14) {
        m.Draw();
      } else if (op < 16) {
        gate.request.store(true);  // a waiting thread asks
        m.Draw();
        Expect(!gate.deferred.load() || !m.wt_on, "(c) an asked close ends the deferral");
      } else if (op < 18) {
        const uint32_t next = titles[rng() % 4];
        const bool switched = next != title;
        title = next;
        m.Refresh(title, rng() % 8 == 0 ? int(rng() % 2) : -1);
        if (switched && !m.wt_on) {
          ++title_switches;
          Expect(!m.pass_hook, "(b) a title without the preset: no pass hook");
          m.Draw();
          Expect(!gate.deferred.load() && (!m.pending || !gate.deferred.load()),
                 "(b) after the switch and a draw nothing is deferred, seed " +
                     std::to_string(seed));
        }
      } else if (op == 18) {
        if (rng() % 10 == 0) m.device_lost = true;
      } else {
        m.latch = m.latch || rng() % 4 == 0;  // a waiter gave up: the refresh switches off
        m.Refresh(title, -1);
      }
      Expect(!m.pass_hook || m.wt_on, "(c) a pass hook only while 278 is on");
    }
    if (gate.deferred.load()) ++runs_deferred_at_stop;
    if (m.device_lost) ++lost_runs;
    m.Stop();
    Expect(!gate.deferred.load() && !m.pass_hook && !m.touch_hook && !m.wt_on,
           "(a) after Stop: nothing deferred, no hooks, seed " + std::to_string(seed));
    Expect(m.device_lost || m.pending == 0,
           "(a) after Stop: nothing pending unless the device is lost, seed " +
               std::to_string(seed));
    Expect(gate.closed_gen.load() == gate.defer_gen.load(),
           "(a) after Stop: every deferral closed, seed " + std::to_string(seed));
    (void)deferred_once;
  }
  Expect(runs_deferred_at_stop > 100 && title_switches > 100 && lost_runs > 50,
         "(c) the runs reach Stop while deferred, title switches and device loss: " +
             std::to_string(runs_deferred_at_stop) + ", " + std::to_string(title_switches) +
             ", " + std::to_string(lost_runs));
}

// (d) real threads in wt::Touch, let go by Stop.
void CheckThreads() {
  for (int lost = 0; lost < 2; ++lost) {
    wt::Gate gate;
    Model m;
    m.gate = &gate;
    m.device_lost = lost != 0;
    m.Refresh(0x4D53085B, -1);
    m.Export();
    m.SyncPoint();
    Expect(gate.deferred.load(), "(d) Halo's preset defers");
    std::mutex global;
    std::atomic<int> result{-1};
    std::atomic<bool> started{false};
    const auto t0 = std::chrono::steady_clock::now();
    auto now = [&] {
      return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count());
    };
    std::thread waiter([&] {
      std::unique_lock<std::mutex> lock(global);
      started = true;
      const wt::TouchResult r = wt::Touch(
          gate, false, 5000000000ull, [&] { lock.unlock(); }, [&] { lock.lock(); }, now,
          [](uint32_t) { std::this_thread::yield(); });
      result = int(r);
    });
    while (!started.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Expect(result.load() == -1, "(d) the touch waits while deferred");
    {
      std::lock_guard<std::mutex> lock(global);
      m.Stop();
    }
    waiter.join();
    const uint64_t waited = now();
    Expect(result.load() == int(wt::TouchResult::kWaited) && gate.timeouts.load() == 0 &&
               !gate.latch.load(),
           std::string("(d) Stop lets the waiting thread go") + (lost ? " (device lost)" : ""));
    Expect(waited < 2000000000ull, "(d) well before the timeout");
    Expect(lost ? m.failed == 0 && m.pending == 1 : m.delivered == 1 && m.lifecycle_closes == 1,
           "(d) delivered by a lifecycle close, or nothing to deliver with the device lost");
    std::mutex g2;
    std::unique_lock<std::mutex> l2(g2);
    Expect(wt::Touch(gate, false, 1000000, [&] { l2.unlock(); }, [&] { l2.lock(); }, now,
                     [](uint32_t) {}) == wt::TouchResult::kNotDeferred,
           "(d) after Stop a touch does not wait");
  }
}
#endif

}  // namespace

int main() {
#if HAVE_FIX282
  CheckTree();
  CheckSwitchModel();
  CheckModel();
  CheckThreads();
  if (failures) {
    std::printf("check-memexport-stop: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: no deferral or watch hook left at exit or title switch (fix 282)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("282-halo-reach-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 282 but its preset is missing\n");
    return 1;
  }
  std::printf("check-memexport-stop: fix 282 left out, nothing to check\n");
  return 0;
#endif
}
