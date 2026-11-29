// SPDX-License-Identifier: MIT
// Fixes 225, 225b and 225c (tools/source-1.0.2/fixes/225-kernel-upstream-small.patch,
// 225b-qword-result-64bit.patch, 225c-xma-block-while-in-use.patch): small kernel corrections
// ported from Xenia Canary (canary_experimental; Xenia authors, BSD-3-Clause):
//   e1d024bac1 ExReleaseReadWriteLock wakes the waiting writer when an exclusive owner releases;
//   48d364e7fd NtRemoveIoCompletion keeps its 64-bit timeout, null waits forever, bad handle fails;
//   3cd22b4f4a a timer due at a time that has passed fires at once (fix 156b's GuestDueTime);
//   5fce020fa6 stack arguments past r10 read from their doubleword's low bytes, first float in f1;
//   892064b92b qword_result_t exports return all 64 bits (fix 225b);
//   391816907b KeDelayExecutionThread waits until an absolute time;
//   4b544a5594 KeResumeThread returns the previous suspend count;
//   802341310d / b666d9c7fb KTHREAD apc_disable_count and KAPC type are big-endian;
//   ad0d1875e4 an overlapped request with a completion routine leaves its event alone;
//   e8f4be2c86 NtAllocateEncryptedMemory / NtFreeEncryptedMemory by region type, free by value;
//   057f66e57d XMABlockWhileInUse waits on the context's lock (the 4D5307D2 hang; fix 225c).
//
//   check-kernel-upstream-small        run from an assembled tree's root
//
//  (a) the REAL ExReleaseReadWriteLock decision (xbox360ps5/kernel_upstream_small.hpp) over a
//      lock with the X_ERWLOCK members (big-endian, as in guest memory), with the tree's two
//      acquire paths (their statements are checked against xboxkrnl_threading.cc): a writer
//      handing the lock to a waiting writer, to waiting readers, the last reader handing it to
//      a writer, readers still holding; then 20000 random steps of 6 guest threads with
//      invariants (lock_count = holders + waiters - 1, one writer or readers, nobody waits on a
//      free lock). The same steps through the old release (kept here) must break an invariant,
//      which proves the simulation sees the hang;
//  (b) the REAL AbsoluteDelayMs (KeDelayExecutionThread), EncryptedRegionFor / Contains
//      (NtAllocateEncryptedMemory, NtFreeEncryptedMemory) and SignalOverlappedEvent;
//  (c) NtRemoveIoCompletion's timeout: XObject::TimeoutTicksToMs as in the tree (its body is
//      compared with the copy here), the old 32-bit cut (50 ms -> about 49 days) and the new
//      full value;
//  (d) shim_utils.h's changed expressions (get_arg_stack_ptr<T>, the float ordinal; the tree
//      must have exactly these, see (e)) on a guest stack of doublewords: 8/16/32/64-bit
//      arguments 9+ read their own bytes, 32-bit ones keep their address, the old address
//      misread them; floats start at f1. (shim_utils.h itself cannot be linked into a host
//      check: kernel_state.h's headers define globals that need the whole core);
//  (e) the tree: every changed line in the 10 core files of fix 225 (and the old lines gone);
//  (f) fix 225b: ResultBase::Store's expression (the tree must have exactly it): 64-bit results
//      keep their high half (KeQueryInterruptTime, the Kinect session id), 32-bit results stay
//      sign-extended; the tree's four qword_result_t exports are the ones the patch names;
//  (g) fix 225c: XMABlockWhileInUse calls BlockOnContext(context, false) and the old polling
//      loop is gone; BlockOnContext checks the context id before it indexes contexts_ and no
//      longer asserts on it.
// Fix 225's parts are skipped on a tree without its header, 225b's and 225c's on a tree
// without their lines; each fails instead when SOURCES.json lists that fix as applied. Each
// part runs whether or not the other two fixes are applied.
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "xenia/base/byte_order.h"

#if __has_include("xbox360ps5/kernel_upstream_small.hpp")
#define HAVE_FIX225 1
#include "xbox360ps5/kernel_upstream_small.hpp"
#else
#define HAVE_FIX225 0
#endif


namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}


#if HAVE_FIX225
namespace ks = xbox360ps5::kernel_small;

// --- (a) the read/write lock -----------------------------------------------------------------
// The X_ERWLOCK members the release and acquire paths use, big-endian as in guest memory.
struct Lock {
  xe::be<int32_t> lock_count;
  xe::be<uint32_t> writers_waiting_count;
  xe::be<uint32_t> readers_waiting_count;
  xe::be<uint32_t> readers_entry_count;
};

void Init(Lock& lock) {  // ExInitializeReadWriteLock
  lock.lock_count = -1;
  lock.writers_waiting_count = 0;
  lock.readers_waiting_count = 0;
  lock.readers_entry_count = 0;
}

// The tree's ExAcquireReadWriteLockExclusive / ExAcquireReadWriteLockShared, statement for
// statement (CheckTree compares them with xboxkrnl_threading.cc). true: the caller owns the
// lock now; false: it waits (writer_event / reader_semaphore).
bool AcquireExclusive(Lock& lock) {
  int32_t lock_count = ++lock.lock_count;
  if (!lock_count) {
    return true;
  }
  lock.writers_waiting_count++;
  return false;
}
bool AcquireShared(Lock& lock) {
  int32_t lock_count = ++lock.lock_count;
  if (!lock_count || (lock.readers_entry_count && !lock.writers_waiting_count)) {
    lock.readers_entry_count++;
    return true;
  }
  lock.readers_waiting_count++;
  return false;
}

// The release before fix 225 (canary before e1d024bac1), for the simulation's own proof.
ks::RwLockRelease OldRelease(Lock& lock, uint32_t* readers_to_wake) {
  *readers_to_wake = 0;
  int32_t lock_count = --lock.lock_count;
  if (lock_count < 0) {
    lock.readers_entry_count = 0;
    return ks::RwLockRelease::kNoWaiters;
  }
  if (!lock.readers_entry_count) {
    uint32_t readers_waiting_count = lock.readers_waiting_count;
    if (readers_waiting_count) {
      lock.readers_waiting_count = 0;
      lock.readers_entry_count = readers_waiting_count;
      *readers_to_wake = readers_waiting_count;
      return ks::RwLockRelease::kWakeReaders;
    }
  }
  uint32_t readers_entry_count = --lock.readers_entry_count;
  if (readers_entry_count) {
    return ks::RwLockRelease::kStillShared;
  }
  lock.writers_waiting_count--;
  return ks::RwLockRelease::kWakeWriter;
}

ks::RwLockRelease NewRelease(Lock& lock, uint32_t* readers_to_wake) {
  return ks::ReleaseReadWriteLock(lock, readers_to_wake);
}

void CheckLockCases() {
  uint32_t readers = 99;
  {  // writer -> waiting writer (the case canary e1d024bac1 fixes)
    Lock lock;
    Init(lock);
    Expect(AcquireExclusive(lock), "rw: first writer owns a free lock");
    Expect(!AcquireExclusive(lock), "rw: second writer waits");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kWakeWriter,
           "rw: an exclusive release with a waiting writer wakes it");
    Expect(readers == 0 && int32_t(lock.lock_count) == 0 &&
               uint32_t(lock.writers_waiting_count) == 0 &&
               uint32_t(lock.readers_entry_count) == 0,
           "rw: the woken writer owns the lock (count 0, no waiter, no reader)");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kNoWaiters &&
               int32_t(lock.lock_count) == -1,
           "rw: the second writer's release frees the lock");
    // The old release on the same steps: nobody is woken, a phantom reader is left.
    Lock old;
    Init(old);
    AcquireExclusive(old);
    AcquireExclusive(old);
    Expect(OldRelease(old, &readers) == ks::RwLockRelease::kStillShared &&
               uint32_t(old.readers_entry_count) == 0xFFFFFFFFu,
           "rw: (old release) the waiting writer is never woken; readers_entry_count 0xFFFFFFFF");
  }
  {  // writer -> waiting readers
    Lock lock;
    Init(lock);
    AcquireExclusive(lock);
    Expect(!AcquireShared(lock) && !AcquireShared(lock) && !AcquireShared(lock),
           "rw: readers wait for a writer");
    Expect(!AcquireExclusive(lock), "rw: a writer waits behind them");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kWakeReaders && readers == 3 &&
               uint32_t(lock.readers_entry_count) == 3 &&
               uint32_t(lock.readers_waiting_count) == 0,
           "rw: an exclusive release hands the lock to the 3 waiting readers first");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kStillShared,
           "rw: a reader's release while others hold it wakes nobody");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kStillShared,
           "rw: the second reader's release wakes nobody");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kWakeWriter &&
               uint32_t(lock.writers_waiting_count) == 0 && int32_t(lock.lock_count) == 0,
           "rw: the last reader hands the lock to the waiting writer");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kNoWaiters,
           "rw: the writer's release frees it");
  }
  {  // shared holders, no waiters
    Lock lock;
    Init(lock);
    Expect(AcquireShared(lock) && AcquireShared(lock), "rw: readers share a free lock");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kStillShared &&
               uint32_t(lock.readers_entry_count) == 1,
           "rw: one reader left");
    Expect(NewRelease(lock, &readers) == ks::RwLockRelease::kNoWaiters &&
               uint32_t(lock.readers_entry_count) == 0 && int32_t(lock.lock_count) == -1,
           "rw: the lock is free again");
  }
}

// Random steps of guest threads over one lock. Returns the first broken invariant, or "".
enum class Actor { kIdle, kWaitShared, kWaitExclusive, kShared, kExclusive };

std::string Simulate(ks::RwLockRelease (*release)(Lock&, uint32_t*), uint32_t seed, int steps) {
  Lock lock;
  Init(lock);
  std::vector<Actor> actors(6, Actor::kIdle);
  std::mt19937 rng(seed);
  for (int step = 0; step < steps; ++step) {
    const size_t i = rng() % actors.size();
    Actor& a = actors[i];
    if (a == Actor::kIdle) {
      if (rng() % 2) {
        a = AcquireExclusive(lock) ? Actor::kExclusive : Actor::kWaitExclusive;
      } else {
        a = AcquireShared(lock) ? Actor::kShared : Actor::kWaitShared;
      }
    } else if (a == Actor::kShared || a == Actor::kExclusive) {
      a = Actor::kIdle;
      uint32_t readers = 0;
      switch (release(lock, &readers)) {
        case ks::RwLockRelease::kWakeReaders: {
          uint32_t woken = 0;
          for (Actor& w : actors) {
            if (w == Actor::kWaitShared && woken < readers) {
              w = Actor::kShared;
              ++woken;
            }
          }
          if (woken != readers) return "the reader semaphore released more readers than wait";
          break;
        }
        case ks::RwLockRelease::kWakeWriter: {  // writer_event: a synchronization event
          bool woken = false;
          for (Actor& w : actors) {
            if (w == Actor::kWaitExclusive) {
              w = Actor::kExclusive;
              woken = true;
              break;
            }
          }
          if (!woken) return "the writer event was set with no writer waiting";
          break;
        }
        default:
          break;
      }
    } else {
      continue;  // a waiting thread cannot act
    }
    int holders = 0, writers = 0, readers = 0, waiters = 0;
    for (Actor w : actors) {
      if (w == Actor::kShared) ++readers, ++holders;
      if (w == Actor::kExclusive) ++writers, ++holders;
      if (w == Actor::kWaitShared || w == Actor::kWaitExclusive) ++waiters;
    }
    if (int32_t(lock.lock_count) != holders + waiters - 1)
      return "lock_count is not holders + waiters - 1";
    if (writers > 1 || (writers && readers)) return "a writer shares the lock";
    if (!holders && waiters) return "threads wait on a lock nobody holds (hang)";
    if (!writers && uint32_t(lock.readers_entry_count) != uint32_t(readers))
      return "readers_entry_count is not the readers holding the lock";
  }
  return std::string();
}

void CheckLockSimulation() {
  for (uint32_t seed = 1; seed <= 20; ++seed) {
    const std::string broken = Simulate(NewRelease, seed, 1000);
    Expect(broken.empty(), "rw simulation seed " + std::to_string(seed) + ": " + broken);
  }
  bool old_broke = false;
  for (uint32_t seed = 1; seed <= 20 && !old_broke; ++seed) {
    old_broke = !Simulate(OldRelease, seed, 1000).empty();
  }
  Expect(old_broke, "rw simulation: the old release breaks an invariant (the simulation sees it)");
  std::puts("read/write lock: ok");
}

// --- (b) delay, encrypted memory, overlapped ---------------------------------------------------
void CheckHelpers() {
  const uint64_t now = 0x01DB000000000000ull;  // a FILETIME in the 2020s
  Expect(ks::AbsoluteDelayMs(now + 500000, now) == 50, "delay: 50 ms ahead waits 50 ms");
  Expect(ks::AbsoluteDelayMs(now + 9999, now) == 0, "delay: under 1 ms ahead waits 0 ms");
  Expect(ks::AbsoluteDelayMs(now, now) == 0, "delay: now returns at once");
  Expect(ks::AbsoluteDelayMs(now - 1, now) == 0, "delay: a passed time returns at once");
  Expect(ks::AbsoluteDelayMs(1, now) == 0, "delay: 1601 returns at once");
  Expect(ks::AbsoluteDelayMs(now + 36000000000ull, now) == 3600000, "delay: an hour ahead");

  const auto& title = ks::kTitleEncryptedMemoryRegion;
  const auto& system = ks::kSystemEncryptedMemoryRegion;
  Expect(title.base == 0x8D000000u && title.size == 0x03000000u, "encrypted: title region");
  Expect(system.base == 0x8C000000u && system.size == 0x01000000u, "encrypted: system region");
  Expect(&ks::EncryptedRegionFor(0, ks::kProcessTypeTitle) == &title,
         "encrypted: type 0 from a title is the title's region");
  Expect(&ks::EncryptedRegionFor(0, ks::kProcessTypeSystem) == &system,
         "encrypted: type 0 from the system is the system's region");
  Expect(&ks::EncryptedRegionFor(ks::kProcessTypeTitle, ks::kProcessTypeSystem) == &title,
         "encrypted: type 1 is the title's region");
  Expect(&ks::EncryptedRegionFor(ks::kProcessTypeSystem, ks::kProcessTypeTitle) == &system,
         "encrypted: type 2 is the system's region");
  Expect(title.Contains(0x8D000000u) && title.Contains(0x8FFFFFFFu) &&
             !title.Contains(0x8CFFFFFFu) && !title.Contains(0x90000000u) &&
             !title.Contains(0u),
         "encrypted: the title region's edges");
  Expect(system.Contains(0x8C000000u) && system.Contains(0x8CFFFFFFu) &&
             !system.Contains(0x8D000000u) && !system.Contains(0x8BFFFFFFu),
         "encrypted: the system region's edges");

  Expect(ks::SignalOverlappedEvent(0x1234, false), "overlapped: no APC: the event is set");
  Expect(!ks::SignalOverlappedEvent(0x1234, true),
         "overlapped: a queued completion routine leaves the event alone");
  Expect(!ks::SignalOverlappedEvent(0, false), "overlapped: no event, nothing to set");
  std::puts("delay / encrypted memory / overlapped helpers: ok");
}
#endif  // HAVE_FIX225

// --- (c) NtRemoveIoCompletion's timeout ---------------------------------------------------------
// XObject::TimeoutTicksToMs (xobject.cc), compared with the tree in CheckTree.
const char kTimeoutTicksToMsBody[] =
    "uint32_t XObject::TimeoutTicksToMs(int64_t timeout_ticks) {\n"
    "  if (timeout_ticks > 0) {\n"
    "    // NetDll_WSAWaitForMultipleEvents provides timeout in form of MS.\n"
    "    return (uint32_t)timeout_ticks;\n"
    "  } else if (timeout_ticks < 0) {\n"
    "    // Relative time.\n"
    "    return (uint32_t)(-timeout_ticks / 10000);  // Ticks -> MS\n"
    "  } else {\n"
    "    return 0;\n"
    "  }\n"
    "}\n";
uint32_t TimeoutTicksToMs(int64_t timeout_ticks) {
  if (timeout_ticks > 0) {
    return (uint32_t)timeout_ticks;
  } else if (timeout_ticks < 0) {
    return (uint32_t)(-timeout_ticks / 10000);
  } else {
    return 0;
  }
}

void CheckIoTimeout() {
  const int64_t relative_50ms = -500000;
  // Old: static_cast<uint32_t>(*timeout) into a uint64_t, then TimeoutTicksToMs(int64_t).
  const uint64_t old_ticks = static_cast<uint32_t>(relative_50ms);
  const uint32_t old_ms = TimeoutTicksToMs(static_cast<int64_t>(old_ticks));
  Expect(old_ms == 0xFFF85EE0u, "io: (old) a relative 50 ms became 0xFFF85EE0 ms");
  Expect(old_ms / 86400000u == 49, "io: (old) that is about 49 days");
  // New: the whole 64 bits.
  const uint64_t new_ticks = static_cast<uint64_t>(relative_50ms);
  Expect(TimeoutTicksToMs(static_cast<int64_t>(new_ticks)) == 50, "io: a relative 50 ms is 50 ms");
  Expect(TimeoutTicksToMs(0) == 0, "io: a zero timeout polls");
  std::puts("io completion timeout: ok");
}

// --- (d) shim_utils.h's argument addresses and results ---------------------------------------
// shim_utils.h cannot be built into a host check (kernel_state.h's headers define globals that
// need the whole core), so its three expressions are here, and CheckTree requires the tree's
// shim_utils.h to have exactly these: get_arg_stack_ptr<T>, the float ordinal, ResultBase::Store.
template <typename T>
uint32_t StackArgAddress(uint32_t r1, uint8_t index) {  // the fix's get_arg_stack_ptr<T>
  static_assert(sizeof(T) <= 8);
  return r1 + 0x50 + index * 8 + (8 - sizeof(T));
}
uint32_t OldStackArgAddress(uint32_t r1, uint8_t index) { return r1 + 0x54 + index * 8; }

template <typename T>
T LoadBE(const uint8_t* p) {
  T v = 0;
  for (size_t i = 0; i < sizeof(T); ++i) v = T((uint64_t(v) << 8) | p[i]);
  return v;
}

template <typename T>
uint64_t StoreResult(T value) {  // the fix's ResultBase<T>::Store
  if constexpr (sizeof(T) == sizeof(uint64_t)) {
    return uint64_t(value);
  } else {
    return uint64_t(int32_t(value));
  }
}

void CheckShimModel() {
  static uint8_t stack[0x200];
  const uint32_t r1 = 0x100;  // stack[] is guest 0..0x1FF here
  const uint64_t values[3] = {0x1112131415161718ull, 0x2122232425262728ull,
                              0x3132333435363738ull};
  for (int n = 0; n < 3; ++n) {
    for (int b = 0; b < 8; ++b) stack[r1 + 0x50 + 8 * n + b] = uint8_t(values[n] >> (56 - 8 * b));
  }
  for (uint8_t n = 0; n < 3; ++n) {
    Expect(LoadBE<uint64_t>(stack + StackArgAddress<uint64_t>(r1, n)) == values[n],
           "shim: a 64-bit stack argument is its whole doubleword");
    Expect(LoadBE<uint32_t>(stack + StackArgAddress<uint32_t>(r1, n)) == uint32_t(values[n]),
           "shim: a 32-bit stack argument is the low word");
    Expect(LoadBE<uint16_t>(stack + StackArgAddress<uint16_t>(r1, n)) == uint16_t(values[n]),
           "shim: a 16-bit stack argument is the low half");
    Expect(LoadBE<uint8_t>(stack + StackArgAddress<uint8_t>(r1, n)) == uint8_t(values[n]),
           "shim: an 8-bit stack argument is the low byte");
    // 32-bit arguments (most exports' stack arguments) keep their old address.
    Expect(StackArgAddress<uint32_t>(r1, n) == OldStackArgAddress(r1, n),
           "shim: a 32-bit stack argument keeps its address");
  }
  // The old reads: a 64-bit argument straddled two doublewords, and the sprintf family's 32-bit
  // value (uint32_t(get_arg_64)) came from the next one.
  Expect(LoadBE<uint64_t>(stack + OldStackArgAddress(r1, 0)) == 0x1516171821222324ull,
         "shim: (old) a 64-bit stack argument read 4 bytes late");
  Expect(uint32_t(LoadBE<uint64_t>(stack + OldStackArgAddress(r1, 0))) == 0x21222324u,
         "shim: (old) sprintf's 9th argument came from the 10th");
  Expect(LoadBE<uint8_t>(stack + OldStackArgAddress(r1, 0)) == 0x15,
         "shim: (old) an 8-bit stack argument was the wrong byte");
  // Float parameters: float_ordinal starts at 0 (Param::Init {ctx, 0}); f[1 + ordinal++].
  double f[4] = {0.0, 1.5, 2.5, 3.5};
  int float_ordinal = 0;
  const double first = f[1 + float_ordinal++];
  const double second = f[1 + float_ordinal++];
  Expect(first == 1.5 && second == 2.5, "shim: float parameters start at f1");
  int old_ordinal = 0;
  Expect(f[1 + ++old_ordinal] == 2.5, "shim: (old) the first float parameter was f2");
  std::puts("shim_utils.h argument addresses: ok");
}

// --- (e) the tree ----------------------------------------------------------------------------
const std::string kCore = ".deps/xenia-canary/src/xenia/";

void Has(const std::string& text, const std::string& file, const std::string& needle) {
  Expect(text.find(needle) != std::string::npos, file + " has: " + needle);
}
void HasNot(const std::string& text, const std::string& file, const std::string& needle) {
  Expect(text.find(needle) == std::string::npos, file + " no longer has: " + needle);
}

void CheckTree() {
  const std::string threading_path = kCore + "kernel/xboxkrnl/xboxkrnl_threading.cc";
  const std::string threading = ReadFile(threading_path);
  Expect(!threading.empty(), "no assembled tree here (" + threading_path + ")");
  // The acquire paths the simulation copies.
  Has(threading, threading_path,
      "  int32_t lock_count = ++lock_ptr->lock_count;\n  if (!lock_count) {\n"
      "    xeKeKfReleaseSpinLock(ppc_context, &lock_ptr->spin_lock, old_irql);\n    return;\n"
      "  }\n\n  lock_ptr->writers_waiting_count++;\n");
  Has(threading, threading_path,
      "  if (!lock_count ||\n      (lock_ptr->readers_entry_count && !lock_ptr->writers_waiting_count)) {\n"
      "    lock_ptr->readers_entry_count++;\n");
  Has(threading, threading_path, "  lock_ptr->readers_waiting_count++;\n");
  Has(threading, threading_path, "  lock_ptr->lock_count = -1;\n");
  // The release through the header, then the wake-ups after the spin lock is released.
  Has(threading, threading_path, "ks::ReleaseReadWriteLock(*static_cast<X_ERWLOCK*>(lock_ptr),");
  Has(threading, threading_path,
      "  xeKeKfReleaseSpinLock(ppc_context, &lock_ptr->spin_lock, old_irql);\n  switch (release) {");
  Has(threading, threading_path,
      "xeKeReleaseSemaphore(&lock_ptr->reader_semaphore, 1, readers_to_wake,");
  Has(threading, threading_path, "      xeKeSetEvent(&lock_ptr->writer_event, 1, 0);");
  HasNot(threading, threading_path, "auto readers_entry_count = --lock_ptr->readers_entry_count;");
  Has(threading, threading_path,
      "    thread->Resume(&previous_suspend_count);\n  }\n\n  return previous_suspend_count;");
  HasNot(threading, threading_path, "    result = thread->Resume();\n");
  Has(threading, threading_path, "  apc->type = 18;");

  const std::string io_path = kCore + "kernel/xboxkrnl/xboxkrnl_io.cc";
  const std::string io = ReadFile(io_path);
  Has(io, io_path, "  if (!port) {\n    // Fix 225 (canary 48d364e7fd): an invalid handle went on to "
                   "wait on the null port.\n    return X_STATUS_INVALID_HANDLE;");
  Has(io, io_path, "uint64_t timeout_ticks = timeout ? static_cast<uint64_t>(*timeout) : 0;");
  Has(io, io_path, "port->WaitForNotification(timeout ? &timeout_ticks : nullptr,");
  HasNot(io, io_path, "timeout ? static_cast<uint32_t>(*timeout)");

  const std::string ioc_path = kCore + "kernel/xiocompletion.cc";
  const std::string ioc = ReadFile(ioc_path);
  Has(ioc, ioc_path, "bool XIOCompletion::WaitForNotification(const uint64_t* timeout,");
  Has(ioc, ioc_path, "auto ms = timeout ? std::chrono::milliseconds(TimeoutTicksToMs(*timeout))\n"
                     "                    : std::chrono::milliseconds::max();");
  Has(ReadFile(kCore + "kernel/xiocompletion.h"), "xiocompletion.h",
      "bool WaitForNotification(const uint64_t* timeout, IONotification* notify);");
  Has(ReadFile(kCore + "kernel/xobject.cc"), "xobject.cc", kTimeoutTicksToMsBody);
  // milliseconds::max() is the core's infinite wait (posix_conditions.h).
  Has(ReadFile(kCore + "base/posix_conditions.h"), "posix_conditions.h",
      "if (timeout == std::chrono::milliseconds::max()) {\n        cond_.wait(lock, predicate);");

  const std::string timer_path = kCore + "kernel/xtimer.cc";
  const std::string timer = ReadFile(timer_path);
  Has(timer, timer_path, "#include <algorithm>  // fix 225: std::max");
  Has(timer, timer_path, "  const auto due = XSystemClock::from_file_time(due_time);\n"
                         "  return date::clock_cast<WinSystemClock>(std::max(due, XSystemClock::now()));");
  Has(timer, timer_path, "GuestDueTime(due_time);  // fix 156b");  // NtSetTimerEx's path
  Has(timer, timer_path, "const auto due_tp = GuestDueTime(due_time);");  // KeSetTimerEx's path

  const std::string shim_path = kCore + "kernel/util/shim_utils.h";
  const std::string shim = ReadFile(shim_path);
  Has(shim, shim_path, "template <typename T>\ninline uint32_t get_arg_stack_ptr(PPCContext* ppc_context, uint8_t index) {\n"
                       "  static_assert(sizeof(T) <= 8);\n"
                       "  return uint32_t(ppc_context->r[1]) + 0x50 + index * 8 + (8 - sizeof(T));");
  for (const char* t : {"uint8_t", "uint16_t", "uint32_t", "uint64_t"}) {
    Has(shim, shim_path, std::string("      get_arg_stack_ptr<") + t + ">(ppc_context, index - 8);\n"
                         "  return xe::load_and_swap<" + t + ">(");
  }
  Has(shim, shim_path, "util::get_arg_stack_ptr<V>(init.ppc_context, ordinal_ - 8);");
  HasNot(shim, shim_path, "+ 0x54 + index * 8");
  HasNot(shim, shim_path, "+ 0x54 + (ordinal_ - 8) * 8");
  Has(shim, shim_path, "static_cast<float>(init.ppc_context->f[1 + init.float_ordinal++]);");
  Has(shim, shim_path, "*out_value = init.ppc_context->f[1 + init.float_ordinal++];");
  HasNot(shim, shim_path, "++init.float_ordinal");

  const std::string thread_cc_path = kCore + "kernel/xthread.cc";
  const std::string thread_cc = ReadFile(thread_cc_path);
  Has(thread_cc, thread_cc_path, "timeout_ms = xbox360ps5::kernel_small::AbsoluteDelayMs(\n"
                                 "        static_cast<uint64_t>(timeout_ticks), Clock::QueryGuestSystemTime());");
  Has(thread_cc, thread_cc_path, "guest_object<X_KTHREAD>()->apc_disable_count--;");
  Has(thread_cc, thread_cc_path, "*out_suspend_count = previous;");  // the POSIX Resume (fix 151)
  const std::string thread_h_path = kCore + "kernel/xthread.h";
  const std::string thread_h = ReadFile(thread_h_path);
  Has(thread_h, thread_h_path, "  xe::be<uint16_t> type;             // +0");
  Has(thread_h, thread_h_path, "  xe::be<int32_t> apc_disable_count;              // 0xB0");

  const std::string ks_path = kCore + "kernel/kernel_state.cc";
  const std::string kstate = ReadFile(ks_path);
  Has(kstate, ks_path, "  if (routine) {\n    X_HANDLE thread_handle = XOverlappedGetContext(ptr);\n"
                       "    thread = object_table()->LookupObject<XThread>(thread_handle);");
  Has(kstate, ks_path, "if (xbox360ps5::kernel_small::SignalOverlappedEvent(event_handle,\n"
                       "                                                      bool(thread))) {");
  Has(kstate, ks_path, "  if (thread) {\n    // Queue APC on the thread that requested the overlapped "
                       "operation.\n    thread->EnqueueApc(routine, result, length, overlapped_ptr);");

  const std::string mem_path = kCore + "kernel/xboxkrnl/xboxkrnl_memory.cc";
  const std::string mem = ReadFile(mem_path);
  Has(mem, mem_path, "dword_result_t NtFreeEncryptedMemory_entry(dword_t region_type,\n"
                     "                                           dword_t base_address,");
  Has(mem, mem_path, "      info.allocation_base != page_address) {");
  Has(mem, mem_path, "    return X_STATUS_FREE_VM_NOT_AT_BASE;");
  Has(mem, mem_path, "  heap->Release(page_address);");
  Has(mem, mem_path, "if (!region_size_adjusted || region_size_adjusted > region.size) {");
  HasNot(mem, mem_path, "heap->page_size() * (*base_address_ptr)");
  HasNot(mem, mem_path, "heap->AllocRange(0x8C000000, 0x8FFFFFFF");

  std::puts("assembled tree: ok");
}

// Whether SOURCES.json lists `patch` as applied ("patch": entries; fixes_skipped lists bare
// paths).
bool TreeApplied(const std::string& patch) {
  return ReadFile("SOURCES.json").find("\"patch\": \"tools/source-1.0.2/fixes/" + patch + "\"") !=
         std::string::npos;
}

// --- (f) fix 225b: 64-bit results ---------------------------------------------------------------
void CheckResultStore() {
  const std::string shim_path = kCore + "kernel/util/shim_utils.h";
  const std::string shim = ReadFile(shim_path);
  Expect(!shim.empty(), "no assembled tree here (" + shim_path + ")");
  const std::string fixed =
      "    if constexpr (sizeof(T) == sizeof(uint64_t)) {\n"
      "      ppc_context->r[3] = uint64_t(value_);\n    } else {\n"
      "      ppc_context->r[3] = uint64_t(int32_t(value_));\n    }\n  }\n";
  if (shim.find(fixed) == std::string::npos) {
    Expect(!TreeApplied("225b-qword-result-64bit.patch"),
           "SOURCES.json lists fix 225b as applied, so shim_utils.h has: " + fixed);
    Has(shim, shim_path, "  void Store(PPCContext* ppc_context) {\n"
                         "    ppc_context->r[3] = uint64_t(int32_t(value_));\n  }\n");
    std::puts("skip the fix 225b part (fix 225b left out of this tree)");
    return;
  }
  Has(shim, shim_path, "using qword_result_t = shim::ResultBase<uint64_t>;");
  Expect(StoreResult<uint64_t>(0x123456789ABCDEF0ull) == 0x123456789ABCDEF0ull,
         "225b: a qword result keeps all 64 bits");
  Expect(StoreResult<uint64_t>(0xDEADF00DDEADF00Dull) == 0xDEADF00DDEADF00Dull,
         "225b: XamNuiIdentityGetSessionId's id keeps its high half");
  Expect(StoreResult<uint64_t>(uint64_t(uint32_t(0x80000001u))) == 0x80000001ull,
         "225b: a 32-bit tracking id returned as a qword is zero-extended");
  Expect(StoreResult<uint32_t>(0x80000000u) == 0xFFFFFFFF80000000ull,
         "225b: a dword result is sign-extended as before");
  Expect(StoreResult<int32_t>(-1) == ~0ull && StoreResult<uint16_t>(0xFFFF) == 0xFFFFull &&
             StoreResult<uint8_t>(0x80) == 0x80ull,
         "225b: narrower results are stored as before");
  Expect(uint64_t(int32_t(0x123456789ABCDEF0ull)) == 0xFFFFFFFF9ABCDEF0ull,
         "225b: (old) a qword result lost its high half");
  // The exports the patch header names are the tree's qword results (a new one would need a
  // look at what it returns).
  const char* const files[] = {"kernel/xboxkrnl/xboxkrnl_misc.cc", "kernel/xam/xam_nui.cc"};
  int exports = 0;
  for (const char* file : files) {
    const std::string text = ReadFile(kCore + file);
    for (size_t at = text.find("qword_result_t "); at != std::string::npos;
         at = text.find("qword_result_t ", at + 1)) {
      ++exports;
    }
  }
  Has(ReadFile(kCore + "kernel/xboxkrnl/xboxkrnl_misc.cc"), "xboxkrnl_misc.cc",
      "static qword_result_t KeQueryInterruptTime_entry(const ppc_context_t& ctx) {");
  const std::string nui = ReadFile(kCore + "kernel/xam/xam_nui.cc");
  Has(nui, "xam_nui.cc", "qword_result_t XamNuiHudGetEngagedTrackingID_entry() {");
  Has(nui, "xam_nui.cc", "qword_result_t XamNuiIdentityGetSessionId_entry() {");
  Has(nui, "xam_nui.cc", "qword_result_t XamNuiSkeletonGetBestSkeletonIndex_entry(int_t unk) {");
  Expect(exports == 4, "225b: the four qword_result_t exports (" + std::to_string(exports) + ")");
  std::puts("fix 225b (64-bit results): ok");
}

// --- (g) fix 225c: XMABlockWhileInUse -----------------------------------------------------------
void CheckXmaBlock() {
  const std::string xma_path = kCore + "kernel/xboxkrnl/xboxkrnl_audio_xma.cc";
  const std::string xma = ReadFile(xma_path);
  Expect(!xma.empty(), "no assembled tree here (" + xma_path + ")");
  const std::string fixed =
      "dword_result_t XMABlockWhileInUse_entry(lpvoid_t context_ptr) {\n"
      "  kernel_state()->emulator()->audio_system()->xma_decoder()->BlockOnContext(\n"
      "      context_ptr, false);\n  return 0;\n}";
  if (xma.find(fixed) == std::string::npos) {
    Expect(!TreeApplied("225c-xma-block-while-in-use.patch"),
           "SOURCES.json lists fix 225c as applied, so " + xma_path + " has: " + fixed);
    Has(xma, xma_path, "if (!context.input_buffer_0_valid && !context.input_buffer_1_valid) {");
    std::puts("skip the fix 225c part (fix 225c left out of this tree)");
    return;
  }
  HasNot(xma, xma_path, "if (!context.input_buffer_0_valid && !context.input_buffer_1_valid) {");
  const std::string dec_path = kCore + "apu/xma_decoder.cc";
  const std::string dec = ReadFile(dec_path);
  const size_t body = dec.find("bool XmaDecoder::BlockOnContext(uint32_t guest_ptr, bool poll) {");
  Expect(body != std::string::npos, dec_path + " has BlockOnContext");
  if (body != std::string::npos) {
    const std::string text = dec.substr(body, dec.find("\n}\n", body) - body);
    const size_t check = text.find("  if (context_id < 0) {");
    const size_t ret = text.find("    return true;\n  }", check == std::string::npos ? 0 : check);
    const size_t use = text.find("contexts_[context_id]");
    Expect(check != std::string::npos && ret != std::string::npos && use != std::string::npos &&
               check < ret && ret < use,
           "BlockOnContext returns for an unknown context before it indexes contexts_");
    Expect(text.find("assert_true(context_id >= 0);") == std::string::npos,
           "BlockOnContext no longer asserts on an address the guest passes");
  }
  // XmaContext::Block (the lock the decoder holds while it works) is what both exports wait on.
  Has(ReadFile(kCore + "apu/xma_context.h"), "xma_context.h",
      "std::unique_lock<xe_mutex> lock(lock_, std::try_to_lock);");
  Has(ReadFile(xma_path), xma_path,
      "kernel_state()->emulator()->audio_system()->xma_decoder()->BlockOnContext(");
  std::puts("fix 225c (XMABlockWhileInUse): ok");
}

}  // namespace

int main() {
#if !HAVE_FIX225
  if (TreeApplied("225-kernel-upstream-small.patch")) {
    std::printf("FAIL: SOURCES.json lists fix 225 as applied, but there is no "
                "xbox360ps5/kernel_upstream_small.hpp\n");
    return 1;
  }
  std::printf("skip the fix 225 parts (fix 225 left out of this tree)\n");
#else
  CheckLockCases();
  CheckLockSimulation();
  CheckHelpers();
  CheckIoTimeout();
  CheckShimModel();
  CheckTree();
#endif
  CheckResultStore();
  CheckXmaBlock();
  if (failures) {
    std::printf("FAIL: check-kernel-upstream-small (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-kernel-upstream-small");
  return 0;
}
