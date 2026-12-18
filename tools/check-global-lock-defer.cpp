// SPDX-License-Identifier: MIT
// Fix 315 (tools/source-1.0.2/fixes/315-global-lock-defer-suspend.patch):
// Zero-syscall suspension deferral for xe_global_mutex (global_critical_region_).
//
// In issue #113 (Star Ocean: The Last Hope, session 20261218-034540-UTC), NtSuspendThread on a
// freshly started guest thread (F8000038) delivered kThreadSuspend while that thread held
// xe_global_mutex, freezing it inside WaitSuspended() and deadlocking every other thread
// (including ReportStall -> ObjectTable::GetObjectsByType -> xe_global_mutex::lock).
//
// Checked:
//  (a) global_lock_defer::State state machine: Enter/Leave nesting (depth 1..3), signal outside
//      lock suspends immediately, signal inside lock defers until outermost Leave, multiple
//      signals inside one hold collapse cleanly, unbalanced Leave at depth 0 is safe;
//  (b) Real POSIX SIGUSR1 multi-threaded stress test: worker repeatedly locks/unlocks a recursive
//      mutex while another thread suspends and resumes it via pthread_kill(SIGUSR1) + sem_wait/post,
//      and a third thread acquires the same mutex to prove the lock is NEVER held across suspension;
//  (c) Assembled tree: XBOX360PS5_FIX315_GLOBAL_LOCK_DEFER, declarations in threading.h,
//      PosixThread::global_lock_defer_ and signal_handler check in threading_posix.cc, and
//      EnterGlobalLockDefer/LeaveGlobalLockDefer on every path of xe_global_mutex in mutex.cc.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 315, but fails when SOURCES.json lists it.
#undef NDEBUG
#if __has_include("xenia/base/global_lock_defer.h")
#include "xenia/base/global_lock_defer.h"
#endif

#if !defined(XBOX360PS5_FIX315_GLOBAL_LOCK_DEFER)
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/315-global-lock-defer-suspend.patch\"") !=
      std::string::npos) {
    std::printf(
        "FAIL: SOURCES.json lists fix 315 as applied, but global_lock_defer.h is missing\n");
    return 1;
  }
  std::printf("check-global-lock-defer: skipped (fix 315 not in tree)\n");
  return 0;
}
#else
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

namespace {

namespace gld = xe::threading::global_lock_defer;

int failures = 0;

void Expect(bool good, const std::string& what) {
  if (!good) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  Expect(bool(in), "open " + path);
  std::stringstream s;
  s << in.rdbuf();
  std::string out;
  for (char c : s.str()) {
    if (c != '\r') out += c;
  }
  return out;
}

bool Has(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

void CheckStateMachine() {
  gld::State s;
  Expect(!gld::OnSuspendSignal(s), "signal outside lock suspends immediately");
  Expect(!gld::Leave(s), "Leave at depth 0 is a safe no-op");

  gld::Enter(s);
  Expect(s.depth == 1, "Enter raises depth to 1");
  Expect(!gld::Leave(s), "Leave without signal does not suspend");
  Expect(s.depth == 0, "depth back to 0");

  // Signal during nested lock: only outermost Leave triggers deferred wait.
  gld::Enter(s);
  gld::Enter(s);
  Expect(gld::OnSuspendSignal(s), "signal at depth 2 is deferred");
  Expect(gld::OnSuspendSignal(s), "second signal at depth 2 stays deferred");
  Expect(!gld::Leave(s), "inner Leave (2 -> 1) does not suspend yet");
  Expect(s.depth == 1 && s.deferred, "deferred flag preserved at depth 1");
  Expect(gld::Leave(s), "outermost Leave (1 -> 0) triggers deferred suspend");
  Expect(s.depth == 0 && !s.deferred, "state clean after deferred suspend");
  Expect(!gld::OnSuspendSignal(s), "signal after unlock suspends immediately");
}

// Real POSIX signal stress test mirroring PosixThread + xe_global_mutex.
struct SignalHarness {
  std::recursive_mutex mtx;
  gld::State state;
  std::atomic<uint32_t> suspend_count{0};
  sem_t sem;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> deferred_suspends{0};
  std::atomic<uint32_t> direct_suspends{0};
  std::atomic<uint32_t> observer_acquires{0};
};

SignalHarness* g_harness = nullptr;

void WaitSuspended(SignalHarness* h) {
  while (h->suspend_count.load(std::memory_order_acquire) > 0) {
    int rc;
    do {
      rc = sem_wait(&h->sem);
    } while (rc == -1 && errno == EINTR);
  }
}

void Usr1Handler(int) {
  SignalHarness* h = g_harness;
  if (!h) return;
  if (gld::OnSuspendSignal(h->state)) {
    h->deferred_suspends.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  h->direct_suspends.fetch_add(1, std::memory_order_relaxed);
  WaitSuspended(h);
}

void CheckPosixSignalStress() {
  SignalHarness h;
  sem_init(&h.sem, 0, 0);
  g_harness = &h;

  struct sigaction sa = {}, old_sa = {};
  sa.sa_handler = Usr1Handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  Expect(sigaction(SIGUSR1, &sa, &old_sa) == 0, "install SIGUSR1 handler");

  std::atomic<pthread_t> worker_tid{0};
  std::atomic<bool> ready{false};

  std::thread worker([&] {
    worker_tid.store(pthread_self(), std::memory_order_release);
    ready.store(true, std::memory_order_release);
    while (!h.stop.load(std::memory_order_relaxed)) {
      gld::Enter(h.state);
      h.mtx.lock();
      // Recursive inner lock + brief busy work to maximize signal overlap inside lock.
      gld::Enter(h.state);
      h.mtx.lock();
      for (volatile int spin = 0; spin < 200; ++spin) {
      }
      h.mtx.unlock();
      if (gld::Leave(h.state)) WaitSuspended(&h);
      h.mtx.unlock();
      if (gld::Leave(h.state)) WaitSuspended(&h);
    }
  });

  while (!ready.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  const pthread_t tid = worker_tid.load(std::memory_order_acquire);

  // Suspend/resume worker 200 times while acquiring h.mtx on each suspension.
  // Without Fix 315 this deadlocks immediately whenever SIGUSR1 lands inside h.mtx.
  for (int i = 0; i < 200; ++i) {
    h.suspend_count.fetch_add(1, std::memory_order_release);
    pthread_kill(tid, SIGUSR1);
    {
      std::lock_guard<std::recursive_mutex> lk(h.mtx);
      h.observer_acquires.fetch_add(1, std::memory_order_relaxed);
    }
    h.suspend_count.fetch_sub(1, std::memory_order_release);
    sem_post(&h.sem);
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }

  h.stop.store(true, std::memory_order_relaxed);
  worker.join();
  sigaction(SIGUSR1, &old_sa, nullptr);
  g_harness = nullptr;
  sem_destroy(&h.sem);

  Expect(h.observer_acquires.load() == 200,
         "observer acquired mutex 200/200 times while worker was suspended (no deadlock)");
  std::printf("  signal stress: 200 rounds ok (deferred=%u, direct=%u)\n",
              h.deferred_suspends.load(), h.direct_suspends.load());
}

void CheckTree() {
  const std::string h = Read(".deps/xenia-canary/src/xenia/base/global_lock_defer.h");
  Expect(Has(h, "#define XBOX360PS5_FIX315_GLOBAL_LOCK_DEFER 1"),
         "global_lock_defer.h defines macro");

  const std::string th = Read(".deps/xenia-canary/src/xenia/base/threading.h");
  Expect(Has(th, "void EnterGlobalLockDefer();") && Has(th, "void LeaveGlobalLockDefer();"),
         "threading.h declares EnterGlobalLockDefer and LeaveGlobalLockDefer");

  const std::string tp = Read(".deps/xenia-canary/src/xenia/base/threading_posix.cc");
  Expect(Has(tp, "#include \"xenia/base/global_lock_defer.h\""),
         "threading_posix.cc includes global_lock_defer.h");
  Expect(Has(tp, "global_lock_defer::State global_lock_defer_;"),
         "PosixThread carries global_lock_defer_");
  Expect(Has(tp, "global_lock_defer::OnSuspendSignal("),
         "signal_handler checks OnSuspendSignal before WaitSuspended");
  Expect(Has(tp, "void EnterGlobalLockDefer()") && Has(tp, "void LeaveGlobalLockDefer()"),
         "threading_posix.cc defines EnterGlobalLockDefer and LeaveGlobalLockDefer");

  const std::string mc = Read(".deps/xenia-canary/src/xenia/base/mutex.cc");
  const size_t ps5 = mc.find("std::atomic<bool> ps5_spin_mutexes{false};");
  const size_t lock = mc.find("void xe_global_mutex::lock() {", ps5);
  const size_t unlock = mc.find("void xe_global_mutex::unlock() {", ps5);
  const size_t try_lock = mc.find("bool xe_global_mutex::try_lock() {", ps5);
  const size_t fast = mc.find("void xe_fast_mutex::lock() {", try_lock);
  Expect(ps5 != std::string::npos && lock != std::string::npos && unlock != std::string::npos &&
             try_lock != std::string::npos && fast != std::string::npos,
         "PS5 xe_global_mutex methods located in mutex.cc");
  if (lock != std::string::npos && unlock != std::string::npos &&
      try_lock != std::string::npos && fast != std::string::npos) {
    const std::string lock_body = mc.substr(lock, unlock - lock);
    const std::string unlock_body = mc.substr(unlock, try_lock - unlock);
    const std::string try_body = mc.substr(try_lock, fast - try_lock);
    Expect(Has(lock_body, "xe::threading::EnterGlobalLockDefer();"),
           "xe_global_mutex::lock enters deferral");
    const size_t b_unl = unlock_body.find("blocking_.unlock();");
    const size_t l1 = unlock_body.find("xe::threading::LeaveGlobalLockDefer();", b_unl);
    const size_t s_unl = unlock_body.find("state_.store(0, std::memory_order_release);");
    const size_t l2 = unlock_body.find("xe::threading::LeaveGlobalLockDefer();", s_unl);
    Expect(b_unl != std::string::npos && l1 != std::string::npos &&
               s_unl != std::string::npos && l2 != std::string::npos,
           "xe_global_mutex::unlock leaves deferral after releasing both blocking and spin locks");
    Expect(Has(try_body, "xe::threading::EnterGlobalLockDefer();") &&
               try_body.find("xe::threading::LeaveGlobalLockDefer();") !=
                   try_body.rfind("xe::threading::LeaveGlobalLockDefer();"),
           "xe_global_mutex::try_lock enters deferral and leaves it on both failure paths");
  }
}

}  // namespace

int main() {
  CheckStateMachine();
  CheckPosixSignalStress();
  CheckTree();
  if (failures) {
    std::printf("check-global-lock-defer: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-global-lock-defer: ok\n");
  return 0;
}
#endif
