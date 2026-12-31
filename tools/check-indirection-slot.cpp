// SPDX-License-Identifier: MIT
// Fix 219 (tools/source-1.0.2/fixes/219-indirection-slot-guard.patch, issue #82, after fix 191):
// Charlie Murder (58410B83, XNA) closed the whole app on 1.0.7. Fix 191 translates guest code no
// module claims (physical memory at 0xA0000000+, user-mode addresses), and the code cache then
// stored the function's indirection slot at indirection_table_base_ + (guest - 0x80000000) with no
// bound: for guest 0xBE3500C0 that was host 0x8E3500C0 on the PS5, unmapped, a SIGSEGV in the
// emulator's own code. Now IndirectionSlot() returns null for an address without a slot, the
// writers (AddIndirection, which X64Assembler::Assemble calls, and PlaceGuestCode's fix-up) store
// only through CommittedIndirectionSlot(), which also commits a reserved slot page on demand,
// CommitExecutableRange clamps its range to the slot range, HasIndirectionSlot and the
// CallIndirect check the emitter emits share indirection_slot_span(), and enabling dynamic code
// first commits every slot page (CommitAllIndirectionSlots), for CallIndirect's slot reads.
//
// The check builds the REAL CodeCacheBase from the assembled tree (code_cache_base.h, with the
// global critical region from mutex.cc) over a host table laid out like the real one: the table's
// 512 MiB (the real kIndirectionTableSize) sit in the middle of a 4 GiB no-access reservation, so
// every out-of-range slot address the old code computed (table - 0x4FC00000 for 0x30400000,
// table + 0x3E3500C0 for 0xBE3500C0, ...) is a guard page, and only the pages the code cache
// commits through xe::memory::AllocFixed become writable (as on the PS5, where the reserved table
// has no access). A stray store faults, and the fault handler reports it as a failure.
//  (a) through the API fix 191 already had (AddIndirection, PlaceGuestCode, CommitExecutableRange,
//      HasIndirectionSlot): out-of-range stores and commits touch nothing, in-range ones land in
//      their slot, a slot page CommitExecutableRange did not commit is committed on demand and
//      filled with the default entry, concurrent stores into one fresh page all survive,
//      CommitExecutableRange is clamped to the slot range (0x9FFFFFFC is no longer filled);
//  (b) the fix's API: IndirectionSlot for in-range and out-of-range addresses, HasIndirectionSlot,
//      IndirectionSlot and the CallIndirect check (sub base; cmp indirection_slot_span(); jae)
//      agree on every address tried, no table means no slot, a failed commit skips the store;
//  (b2) CommitAllIndirectionSlots, which X64Backend::PrepareForDynamicCode runs before dynamic code
//      is enabled: every slot page gets committed, slots already stored keep their values, every
//      slot read in the slot range then finds an entry, a second run and later stores commit
//      nothing, a failed commit reports false;
//  (c) the assembled tree: the one table-address computation, both writers through
//      CommittedIndirectionSlot, the clamp, the emitter's CallIndirect constant and Call's commit,
//      Processor::EnableDynamicCode's whole-table commit before it enables dynamic code,
//      X64Assembler::Assemble through AddIndirection, no other table arithmetic in the backends.
// A tree without fix 219's API is skipped, unless its SOURCES.json lists fix 219 as applied (then
// it fails); "--run-without-fix" runs (a) there anyway, which shows the old stores: it ends in a
// fault at issue #82's store (table + 0x3E3500C0).
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef FMT_HEADER_ONLY
#define FMT_HEADER_ONLY  // UCL's core logs from the header under test; the check links no fmt
#endif
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"  // cvar.h's MSVC pragmas
#endif
#include "xenia/cpu/backend/code_cache_base.h"
// PlaceGuestCode takes the global critical region; its mutex lives here.
#include "xenia/base/mutex.cc"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#if __has_include("xenia/cpu/ppc/ppc_estimates.cc")
// UCL's core (docs/UCL-CORE.md): ResetGuestCode logs, and nothing is logged here.
namespace xe::logging {
bool ShouldLog(LogLevel, uint32_t) { return false; }
namespace internal {
std::pair<char*, size_t> GetThreadBuffer() { return {nullptr, 0}; }
void AppendLogLine(LogLevel, const char, size_t) {}
}  // namespace internal
}  // namespace xe::logging
#endif

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Hex(uint64_t v) {
  char text[32];
  std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(v));
  return text;
}

// --- Host memory: a no-access reservation, pages made writable on commit ------------------------
constexpr size_t kHostPage = 0x1000;
constexpr uint64_t kGuardEachSide = 0x80000000ull;   // 2 GiB of no-access pages around the table
constexpr size_t kTableReserve = 0x20000000;         // kIndirectionTableSize rounded to pages
constexpr size_t kCodeReserve = 32u << 20;           // EnsureCommitted commits 16 MiB at a time

uint8_t* ReserveNoAccess(uint64_t bytes) {
#if defined(_WIN32)
  return static_cast<uint8_t*>(
      VirtualAlloc(nullptr, static_cast<SIZE_T>(bytes), MEM_RESERVE, PAGE_NOACCESS));
#else
  void* p = mmap(nullptr, static_cast<size_t>(bytes), PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
}

bool MakeWritable(uint8_t* address, size_t length) {
  const uintptr_t first = reinterpret_cast<uintptr_t>(address) & ~uintptr_t(kHostPage - 1);
  const uintptr_t end = (reinterpret_cast<uintptr_t>(address) + length + kHostPage - 1) &
                        ~uintptr_t(kHostPage - 1);
#if defined(_WIN32)
  return VirtualAlloc(reinterpret_cast<void*>(first), end - first, MEM_COMMIT, PAGE_READWRITE) !=
         nullptr;
#else
  return mprotect(reinterpret_cast<void*>(first), end - first, PROT_READ | PROT_WRITE) == 0;
#endif
}

uint8_t* g_table = nullptr;  // host address of guest 0x80000000's slot
uint8_t* g_code = nullptr;   // generated code (execute == write)
bool g_fail_commits = false;
struct Commit {
  uintptr_t address;
  size_t length;
};
std::vector<Commit> g_table_commits;
int g_commits_outside = 0;

bool InTable(uintptr_t address, size_t length) {
  const uintptr_t table = reinterpret_cast<uintptr_t>(g_table);
  return address >= table && length <= kTableReserve && address - table <= kTableReserve - length;
}

#if defined(_WIN32)
LONG CALLBACK FaultHandler(EXCEPTION_POINTERS* info) {
  if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
    const uintptr_t address = info->ExceptionRecord->ExceptionInformation[1];
    std::fprintf(stdout,
                 "FAIL: access violation at %s (table+%s): a store outside the indirection "
                 "table's committed pages\n",
                 Hex(address).c_str(), Hex(address - reinterpret_cast<uintptr_t>(g_table)).c_str());
    std::fflush(stdout);
    ExitProcess(1);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
void InstallFaultHandler() { AddVectoredExceptionHandler(1, FaultHandler); }
#else
void FaultHandler(int signal_number, siginfo_t* info, void*) {
  char text[200];
  const uintptr_t address = reinterpret_cast<uintptr_t>(info->si_addr);
  const int n = std::snprintf(text, sizeof(text),
                              "FAIL: signal %d at 0x%llX (table%+lld): a store outside the "
                              "indirection table's committed pages\n",
                              signal_number, static_cast<unsigned long long>(address),
                              static_cast<long long>(address - reinterpret_cast<uintptr_t>(g_table)));
  if (n > 0) {
    ssize_t ignored = write(1, text, static_cast<size_t>(n));
    (void)ignored;
  }
  _exit(1);
}
void InstallFaultHandler() {
  struct sigaction action {};
  action.sa_sigaction = FaultHandler;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  sigaction(SIGSEGV, &action, nullptr);
  sigaction(SIGBUS, &action, nullptr);
}
#endif

}  // namespace

// The memory functions code_cache_base.h uses (the platform's own live in memory_*.cc).
namespace xe {
namespace memory {
void* AllocFixed(void* base_address, size_t length, AllocationType allocation_type,
                 PageAccess /*access*/) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(base_address);
  if (allocation_type != AllocationType::kCommit || !base_address || !length) {
    return nullptr;
  }
  const uintptr_t code = reinterpret_cast<uintptr_t>(g_code);
  if (at >= code && length <= kCodeReserve && at - code <= kCodeReserve - length) {
    return MakeWritable(static_cast<uint8_t*>(base_address), length) ? base_address : nullptr;
  }
  if (!InTable(at, length)) {
    // The PS5's commit fails outside a view; a store after it faults.
    ++g_commits_outside;
    return nullptr;
  }
  if (g_fail_commits) {
    return nullptr;
  }
  g_table_commits.push_back({at, length});
  return MakeWritable(static_cast<uint8_t*>(base_address), length) ? base_address : nullptr;
}
bool DeallocFixed(void*, size_t, DeallocationType) { return true; }
bool UnmapFileView(FileMappingHandle, void*, size_t) { return true; }
void CloseFileMappingHandle(FileMappingHandle, const std::filesystem::path&) {}
}  // namespace memory
}  // namespace xe

namespace {

using xe::cpu::backend::CodeCacheBase;
using xe::cpu::backend::EmitFunctionInfo;

class TestCache : public CodeCacheBase<TestCache> {
 public:
  void* LookupUnwindInfo(uint64_t) override { return nullptr; }
  void FillCode(void*, size_t) {}
  void FlushCodeRange(void*, size_t) {}
  void ResetGuestUnwind() {}  // UCL's core asks for it when a title is unloaded
  UnwindReservation RequestUnwindReservation(uint8_t*) { return {}; }
  void PlaceCode(uint32_t, void*, const EmitFunctionInfo&, void*, UnwindReservation) {}

  // What Initialize() maps, laid out by the check instead.
  void Attach(uint8_t* table, uint8_t* code) {
    indirection_table_base_ = table;
    generated_code_execute_base_ = code;
    generated_code_write_base_ = code;
  }
  // ~CodeCacheBase releases the table; the check owns it.
  ~TestCache() override {
    indirection_table_base_ = nullptr;
    generated_code_execute_base_ = nullptr;
    generated_code_write_base_ = nullptr;
  }
  static constexpr size_t table_size() { return kIndirectionTableSize; }
  static constexpr uint64_t table_guest_base() { return kIndirectionTableBase; }
};

constexpr uint32_t kDefault = 0x0DEF0001u;  // the default (resolve thunk) entry

uint32_t Raw(uint32_t guest) {  // the table's dword for a guest address in 0x80000000-0x9FFFFFFF
  uint32_t value;
  std::memcpy(&value, g_table + (guest - 0x80000000u), 4);
  return value;
}

bool CommittedTable(uint32_t guest_low, uint32_t guest_high) {  // a recorded commit covers it
  const uintptr_t low = reinterpret_cast<uintptr_t>(g_table) + (guest_low - 0x80000000u);
  const uintptr_t high = reinterpret_cast<uintptr_t>(g_table) + (guest_high - 0x80000000u);
  for (const Commit& c : g_table_commits) {
    if (c.address <= low && c.address + c.length >= high) return true;
  }
  return false;
}

// The guest addresses without a slot that the check stores to.
constexpr uint32_t kNoSlot[] = {0x9FFFFFFCu, 0x9FFFFFFDu, 0xA0000000u, 0xBE3500C0u, 0xBFFFFFFCu,
                                0xC0000000u, 0xFFFFFFFCu, 0x20000000u, 0x30400000u, 0x3E3500C0u,
                                0x70000000u, 0x7FFFFFFCu, 0x00010000u};

// --- (a) the stores, through the API fix 191 already had ---------------------------------------
void CheckStores(TestCache& cache) {
  Expect(TestCache::table_size() == 0x1FFFFFFF && TestCache::table_guest_base() == 0x80000000u,
         "the real table: 0x1FFFFFFF bytes of slots for guest 0x80000000");
  cache.set_indirection_default(kDefault);

  // CommitExecutableRange: a module's code range is committed and filled.
  cache.CommitExecutableRange(0x82000000u, 0x82010000u);
  Expect(CommittedTable(0x82000000u, 0x82010000u), "the code range 0x82000000-0x82010000 committed");
  bool filled = true;
  for (uint32_t a = 0x82000000u; a < 0x82010000u; a += 4) filled = filled && Raw(a) == kDefault;
  Expect(filled, "every slot of 0x82000000-0x82010000 holds the default entry");

  // Issue #82's stores, first (so that without the fix the check ends at them): the function at
  // 0xBE3500C0, in physical memory, which has no slot. The old code stored at table + 0x3E3500C0.
  uint8_t machine_code[32];
  for (size_t i = 0; i < sizeof(machine_code); ++i) machine_code[i] = uint8_t(0xC0 + i);
  EmitFunctionInfo info{};
  info.code_size.body = info.code_size.total = sizeof(machine_code);
  void* execute = nullptr;
  void* write = nullptr;
  cache.AddIndirection(0xBE3500C0u, 0x40000F00u);  // X64Assembler::Assemble's install
  cache.PlaceGuestCode(0xBE3500C0u, machine_code, info, nullptr, execute, write);
  Expect(execute && write && std::memcmp(write, machine_code, sizeof(machine_code)) == 0,
         "PlaceGuestCode(0xBE3500C0) places the code (issue #82's function)");

  // The backend's special range: filled up to the last slot, 0x9FFFFFF8.
  cache.CommitExecutableRange(0x9FFF0000u, 0x9FFFFFFFu);
  Expect(Raw(0x9FFF0000u) == kDefault && Raw(0x9FFFFFF8u) == kDefault,
         "0x9FFF0000-0x9FFFFFF8 hold the default entry");
  Expect(Raw(0x9FFFFFFCu) == 0,
         "the dword of 0x9FFFFFFC (no slot) is not filled (it was " + Hex(Raw(0x9FFFFFFCu)) + ")");

  // Ranges outside or across the slot range commit and fill only their slot part.
  const size_t commits_before = g_table_commits.size();
  cache.CommitExecutableRange(0xA0000000u, 0xA0100000u);
  cache.CommitExecutableRange(0xBE350000u, 0xBF350000u);
  cache.CommitExecutableRange(0x30000000u, 0x30010000u);
  cache.CommitExecutableRange(0xFFFFFFFFu, 0u);  // a module without code sections
  Expect(g_table_commits.size() == commits_before,
         "CommitExecutableRange commits nothing for a range without slots");
  cache.CommitExecutableRange(0x9FFFF000u, 0xA0010000u);
  cache.CommitExecutableRange(0x7FFF0000u, 0x80001000u);
  Expect(CommittedTable(0x80000000u, 0x80001000u) && Raw(0x80000000u) == kDefault &&
             Raw(0x80000FFCu) == kDefault,
         "a range from below the table is clamped to 0x80000000");
  Expect(g_commits_outside == 0, "no commit outside the table (" +
                                     std::to_string(g_commits_outside) + ")");
  for (const Commit& c : g_table_commits) {
    Expect(InTable(c.address, c.length), "commit " + Hex(c.address) + "+" + Hex(c.length) +
                                             " inside the table");
  }

  // From here on every in-range store below goes to a page CommitExecutableRange committed: none
  // of them may commit or fill a page again (a regular game's stores are all of this kind).
  const size_t commits_ranges = g_table_commits.size();

  // AddIndirection (X64Assembler::Assemble's "install into indirection table", guest trampolines).
  for (uint32_t guest : kNoSlot) {
    cache.AddIndirection(guest, 0x40001000u);  // a store outside the table faults
  }
  Expect(Raw(0x9FFFFFFCu) == 0, "AddIndirection(0x9FFFFFFC) stores nothing");
  cache.AddIndirection(0x82000100u, 0x40001100u);
  Expect(Raw(0x82000100u) == 0x40001100u && Raw(0x820000FCu) == kDefault &&
             Raw(0x82000104u) == kDefault,
         "AddIndirection(0x82000100) stores its slot and only it");
  cache.AddIndirection(0x9FFFFFF8u, 0x40001200u);
  Expect(Raw(0x9FFFFFF8u) == 0x40001200u, "AddIndirection(0x9FFFFFF8), the last slot");
  cache.AddIndirection(0x80000000u, 0x40001300u);
  Expect(Raw(0x80000000u) == 0x40001300u, "AddIndirection(0x80000000), the first slot");
  Expect(g_table_commits.size() == commits_ranges,
         "stores into CommitExecutableRange's ranges commit nothing again (" +
             std::to_string(g_table_commits.size() - commits_ranges) + " commits)");

  // A slot page no CommitExecutableRange committed (dynamic code in a module's data pages).
  cache.AddIndirection(0x88000010u, 0x40002000u);
  Expect(CommittedTable(0x88000000u, 0x88001000u), "the slot page of 0x88000010 committed on demand");
  Expect(Raw(0x88000010u) == 0x40002000u, "AddIndirection(0x88000010) stored after the commit");
  Expect(Raw(0x88000000u) == kDefault && Raw(0x8800000Cu) == kDefault &&
             Raw(0x88000FFCu) == kDefault,
         "the rest of the page committed on demand holds the default entry");
  const size_t commits_page = g_table_commits.size();
  cache.AddIndirection(0x88000020u, 0x40002100u);
  Expect(g_table_commits.size() == commits_page && Raw(0x88000020u) == 0x40002100u &&
             Raw(0x88000010u) == 0x40002000u,
         "a second store to that page does not commit or fill it again");

  // PlaceGuestCode's "fix up indirection table". UCL's core (docs/UCL-CORE.md) leaves the slot to
  // X64Assembler::Assemble's AddIndirection, once the code is relocated: the check does the same.
  const auto place_in_slot = [&](uint32_t guest) {
    cache.PlaceGuestCode(guest, machine_code, info, nullptr, execute, write);
#if __has_include("xenia/cpu/ppc/ppc_estimates.cc")
    cache.AddIndirection(guest, uint32_t(reinterpret_cast<uintptr_t>(execute)));
#endif
  };
  for (uint32_t guest : kNoSlot) {
    cache.PlaceGuestCode(guest, machine_code, info, nullptr, execute, write);
  }
  Expect(Raw(0x9FFFFFFCu) == 0, "PlaceGuestCode(0x9FFFFFFC) stores no slot");
  const size_t commits_place = g_table_commits.size();  // after the on-demand page above
  place_in_slot(0x82000200u);
  Expect(Raw(0x82000200u) == uint32_t(reinterpret_cast<uintptr_t>(execute)),
         "PlaceGuestCode(0x82000200) stores its code address in the slot");
  Expect(g_table_commits.size() == commits_place && Raw(0x82000100u) == 0x40001100u,
         "PlaceGuestCode(0x82000200) neither commits nor refills its committed page (the slot of "
         "0x82000100 in it is " + Hex(Raw(0x82000100u)) + ")");
  place_in_slot(0x8C000400u);
  Expect(CommittedTable(0x8C000000u, 0x8C001000u) &&
             Raw(0x8C000400u) == uint32_t(reinterpret_cast<uintptr_t>(execute)) &&
             Raw(0x8C000000u) == kDefault,
         "PlaceGuestCode(0x8C000400) commits its slot page on demand and stores");
  void* host_execute = nullptr;
  cache.PlaceHostCode(0, machine_code, info, host_execute, write);
  Expect(host_execute != nullptr && Raw(0x80000000u) == 0x40001300u,
         "PlaceHostCode (guest address 0) stores no slot");

  // Threads storing into one fresh page: each slot keeps its value (one commit and fill).
  constexpr uint32_t kPage = 0x8A000000u;
  constexpr int kThreads = 8, kPerThread = 128;
  std::vector<std::thread> threads;
  std::atomic<int> ready{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&cache, &ready, t] {
      ready.fetch_add(1);
      while (ready.load() < kThreads) {
      }
      for (int k = 0; k < kPerThread; ++k) {
        const uint32_t guest = kPage + uint32_t(k * kThreads + t) * 4;
        cache.AddIndirection(guest, 0x50000000u + guest);
      }
    });
  }
  for (auto& thread : threads) thread.join();
  int lost = 0;
  for (uint32_t i = 0; i < kThreads * kPerThread; ++i) {
    const uint32_t guest = kPage + i * 4;
    lost += Raw(guest) != 0x50000000u + guest;
  }
  Expect(lost == 0, "concurrent stores into a fresh page: " + std::to_string(lost) + " lost");

  // HasIndirectionSlot (fix 191's predicate) at the edges.
  Expect(TestCache::HasIndirectionSlot(0x80000000u) && TestCache::HasIndirectionSlot(0x82000000u) &&
             TestCache::HasIndirectionSlot(0x9FFFFFF8u) &&
             TestCache::HasIndirectionSlot(0x9FFFFFFBu),
         "HasIndirectionSlot: 0x80000000, 0x82000000, 0x9FFFFFF8, 0x9FFFFFFB");
  for (uint32_t guest : kNoSlot) {
    Expect(!TestCache::HasIndirectionSlot(guest), "HasIndirectionSlot(" + Hex(guest) + ") false");
  }
  std::puts("slot stores, on-demand commits and clamped commits: ok");
}

// --- (b) the fix's helpers and the CallIndirect check --------------------------------------------
// The dynamic-code check CallIndirect emits: mov eax, ebx; sub eax, base; cmp eax, span; jae lookup.
template <class Cache>
bool CallIndirectUsesSlot(uint32_t target) {
  const uint32_t eax = target - Cache::indirection_guest_base();
  return !(eax >= Cache::indirection_slot_span());  // jae: unsigned above or equal
}

template <class Cache>
void CheckHelpers(Cache& cache) {
  Expect(Cache::indirection_guest_base() == 0x80000000u, "indirection_guest_base 0x80000000");
  Expect(Cache::indirection_slot_span() == 0x1FFFFFFCu,
         "indirection_slot_span 0x1FFFFFFC (" + Hex(Cache::indirection_slot_span()) + ")");
  Expect(cache.IndirectionSlot(0x82000000u) == reinterpret_cast<uint32_t*>(g_table + 0x02000000),
         "IndirectionSlot(0x82000000) = table + 0x2000000");
  Expect(cache.IndirectionSlot(0x9FFFFFF8u) == reinterpret_cast<uint32_t*>(g_table + 0x1FFFFFF8),
         "IndirectionSlot(0x9FFFFFF8) = table + 0x1FFFFFF8");
  Expect(cache.IndirectionSlot(0x80000000u) == reinterpret_cast<uint32_t*>(g_table),
         "IndirectionSlot(0x80000000) = table");
  for (uint32_t guest : kNoSlot) {
    Expect(cache.IndirectionSlot(guest) == nullptr, "IndirectionSlot(" + Hex(guest) + ") null");
    Expect(cache.CommittedIndirectionSlot(guest) == nullptr,
           "CommittedIndirectionSlot(" + Hex(guest) + ") null");
  }

  // One predicate: HasIndirectionSlot, IndirectionSlot and the emitted check agree everywhere tried.
  int disagree = 0;
  auto agree = [&](uint32_t a) {
    const bool has = Cache::HasIndirectionSlot(a);
    if (has != (cache.IndirectionSlot(a) != nullptr) || has != CallIndirectUsesSlot<Cache>(a)) {
      if (++disagree <= 5) std::printf("  disagree at %s\n", Hex(a).c_str());
    }
  };
  const uint32_t edges[] = {0x00000000u, 0x7FFFFFF8u, 0x80000000u, 0x9FFFFFF0u, 0xA0000000u,
                            0xBE350000u, 0xFFFFFFF0u, 0x20000000u, 0x3FFFFFF0u};
  for (uint32_t edge : edges) {
    for (uint32_t d = 0; d < 0x20; ++d) agree(edge - 0x10 + d);
  }
  uint32_t x = 0x12345678u;
  for (int i = 0; i < 1000000; ++i) {
    x = x * 1664525u + 1013904223u;
    agree(x);
  }
  Expect(disagree == 0, "HasIndirectionSlot, IndirectionSlot and the CallIndirect check disagree at " +
                            std::to_string(disagree) + " addresses");
  Expect(CallIndirectUsesSlot<Cache>(0x9FFFFFF8u) && !CallIndirectUsesSlot<Cache>(0x9FFFFFFCu) &&
             !CallIndirectUsesSlot<Cache>(0xA0000000u),
         "CallIndirect: 0x9FFFFFF8 through its slot, 0x9FFFFFFC and 0xA0000000 through the cache");

  // A failed commit skips the store and leaves the page uncommitted.
  g_fail_commits = true;
  Expect(cache.CommittedIndirectionSlot(0x8E000000u) == nullptr,
         "CommittedIndirectionSlot is null when the commit fails");
  cache.AddIndirection(0x8E000000u, 0x40003000u);  // a store to the no-access page faults
  g_fail_commits = false;
  uint32_t* slot = cache.CommittedIndirectionSlot(0x8E000000u);
  Expect(slot == cache.IndirectionSlot(0x8E000000u) && slot && *slot == kDefault,
         "after a failed commit the page is committed and filled on the next store");
  Expect(cache.IndirectionSlot(0x8E000000u) != nullptr, "IndirectionSlot ignores the commit state");

  // No table: no slot, nothing stored.
  Cache bare;
  Expect(!bare.has_indirection_table() && bare.IndirectionSlot(0x82000000u) == nullptr &&
             bare.CommittedIndirectionSlot(0x82000000u) == nullptr,
         "without a table no address has a slot");
  bare.AddIndirection(0x82000000u, 1);
  bare.CommitExecutableRange(0x82000000u, 0x82010000u);
  std::puts("IndirectionSlot, CommittedIndirectionSlot and the CallIndirect span: ok");
}

// --- (b2) the whole-table commit before dynamic code ---------------------------------------------
// X64Backend::PrepareForDynamicCode (from Processor::EnableDynamicCode) commits every slot page
// not committed yet, so that CallIndirect's slot read of any in-range target finds an entry, also
// for dynamic code outside the modules' code sections (a reserved page faults on the PS5, or reads
// 0 when a committed neighbour opened its 16 KiB kernel page, and the call jumps to host 0).
template <class Cache>
void CheckCommitAll(Cache& cache) {
  struct Kept {
    uint32_t guest, value;
  };
  std::vector<Kept> kept;
  for (uint32_t guest : {0x80000000u, 0x82000100u, 0x82000200u, 0x88000010u, 0x88000020u,
                         0x8A000000u, 0x8A000FFCu, 0x8C000400u, 0x8E000000u, 0x9FFFFFF8u}) {
    kept.push_back({guest, Raw(guest)});
  }

  g_fail_commits = true;
  Expect(!cache.CommitAllIndirectionSlots(), "CommitAllIndirectionSlots is false when a commit fails");
  g_fail_commits = false;

  const size_t commits_before = g_table_commits.size();
  Expect(cache.CommitAllIndirectionSlots(), "CommitAllIndirectionSlots commits the table");
  for (size_t i = commits_before; i < g_table_commits.size(); ++i) {
    const Commit& c = g_table_commits[i];
    Expect(InTable(c.address, c.length) && c.address % kHostPage == 0,
           "whole-table commit " + Hex(c.address) + "+" + Hex(c.length) + " inside the table");
  }
  Expect(CommittedTable(0x80001000u, 0x82000000u) && CommittedTable(0x90000000u, 0x9FFF0000u),
         "the pages between the committed ranges are committed");
  for (const Kept& k : kept) {
    Expect(Raw(k.guest) == k.value, "the slot of " + Hex(k.guest) + " keeps " + Hex(k.value) +
                                        " (it is " + Hex(Raw(k.guest)) + ")");
  }
  // Every slot now holds an entry (a store's value or the default), the read faults nowhere.
  uint64_t zero = 0, other = 0;
  for (uint32_t guest = 0x80000000u; guest < 0x9FFFFFFCu; guest += 4) {
    const uint32_t value = Raw(guest);
    zero += value == 0;
    other += value != kDefault;
  }
  Expect(zero == 0, "slots without an entry after the whole-table commit: " + std::to_string(zero));
  Expect(other < 4096, "slots other than the default entry: " + std::to_string(other) +
                           " (only the check's stores)");
  Expect(Raw(0x90000000u) == kDefault && Raw(0x80001000u) == kDefault &&
             Raw(0x9FFEFFFCu) == kDefault,
         "a slot page nothing committed before holds the default entry");

  const size_t commits_after = g_table_commits.size();
  Expect(cache.CommitAllIndirectionSlots() && g_table_commits.size() == commits_after,
         "a second CommitAllIndirectionSlots commits nothing");
  cache.AddIndirection(0x94000000u, 0x40004000u);
  Expect(g_table_commits.size() == commits_after && Raw(0x94000000u) == 0x40004000u &&
             Raw(0x94000004u) == kDefault,
         "after it a store commits nothing on demand");

  Cache bare;
  Expect(bare.CommitAllIndirectionSlots(), "without a table there is nothing to commit");
  std::puts("whole-table commit before dynamic code: ok");
}

// --- (c) the assembled tree -----------------------------------------------------------------------
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    Expect(false, "missing file " + path);
    return {};
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

size_t Count(const std::string& text, const std::string& needle) {
  size_t n = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
  return n;
}

// The text of a member function, from its declaration to the next line that is "  }".
std::string Body(const std::string& text, const std::string& declaration) {
  const size_t begin = text.find(declaration);
  if (begin == std::string::npos) return {};
  const size_t end = text.find("\n  }\n", begin);
  return text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

void CheckAssembledTree() {
  const std::string base_path = ".deps/xenia-canary/src/xenia/cpu/backend/";
  const std::string cache = ReadFile(base_path + "code_cache_base.h");
  Expect(Count(cache, "indirection_table_base_ +") == 1,
         "code_cache_base.h computes a table address in one place (" +
             std::to_string(Count(cache, "indirection_table_base_ +")) + ")");
  Expect(Count(cache, "- kIndirectionTableBase") == 0,
         "code_cache_base.h: no guest - kIndirectionTableBase left");
  Expect(Body(cache, "uint8_t* IndirectionTableAddress(").find("indirection_table_base_ +") !=
             std::string::npos,
         "the computation is IndirectionTableAddress");
  Expect(Body(cache, "void AddIndirection(").find("CommittedIndirectionSlot(guest_address)") !=
             std::string::npos,
         "AddIndirection stores through CommittedIndirectionSlot");
  const std::string place = Body(cache, "void PlaceGuestCode(");
  const size_t fixup = place.find("// Fix up indirection table");
  // UCL's core (docs/UCL-CORE.md): no fix-up there, X64Assembler::Assemble's AddIndirection does it.
  const bool by_assembler =
      fixup == std::string::npos && place.find("indirection_table") == std::string::npos &&
      place.find("// The assembler adds the indirection once the code is relocated.") != std::string::npos;
  Expect(by_assembler ||
             (fixup != std::string::npos &&
              place.find("CommittedIndirectionSlot(guest_address)", fixup) != std::string::npos),
         "PlaceGuestCode's fix-up stores through CommittedIndirectionSlot");
  const std::string commit = Body(cache, "void CommitExecutableRange(");
  Expect(commit.find("guest_low = slot_low;") != std::string::npos &&
             commit.find("guest_high = slot_high;") != std::string::npos &&
             commit.find("CommitIndirectionRange(guest_low, guest_high)") != std::string::npos,
         "CommitExecutableRange clamps to the slot range before it commits");
  Expect(Body(cache, "static constexpr bool HasIndirectionSlot(").find("indirection_slot_span()") !=
             std::string::npos,
         "HasIndirectionSlot uses indirection_slot_span");

  const std::string emitter = ReadFile(base_path + "x64/x64_emitter.cc");
  Expect(Count(emitter, "cmp(eax, code_cache_->indirection_slot_span());") == 1 &&
             Count(emitter, "cmp(eax, code_cache_->indirection_guest_size());") == 0,
         "CallIndirect's dynamic-code check compares against indirection_slot_span");
  Expect(emitter.find("code_cache_->HasIndirectionSlot(function->address()) &&\n"
                      "             (!processor()->dynamic_code_enabled() ||\n"
                      "              code_cache_->CommittedIndirectionSlot(function->address()))") !=
             std::string::npos,
         "Call commits the target's slot page first, with dynamic code only");
  Expect(Count(emitter, "X64CodeCache::kIndirectionTableHostDelta]") == 2,
         "the emitter's two slot loads (Call, CallIndirect) and no other");

  // The whole-table commit, before dynamic code is enabled.
  const std::string processor = ReadFile(".deps/xenia-canary/src/xenia/cpu/processor.cc");
  const size_t enable = processor.find("void Processor::EnableDynamicCode() {");
  const size_t prepare = processor.find("backend_->PrepareForDynamicCode();", enable);
  const size_t enabled = processor.find("dynamic_code_enabled_.store(true", enable);
  Expect(enable != std::string::npos && prepare != std::string::npos &&
             enabled != std::string::npos && prepare < enabled &&
             processor.find("\n}\n", enable) > enabled,
         "Processor::EnableDynamicCode has the backend prepare before it enables dynamic code");
  Expect(ReadFile(base_path + "backend.h").find("virtual void PrepareForDynamicCode() {}") !=
             std::string::npos,
         "Backend::PrepareForDynamicCode (a no-op by default)");
  Expect(ReadFile(base_path + "x64/x64_backend.h").find("void PrepareForDynamicCode() override;") !=
             std::string::npos,
         "X64Backend overrides PrepareForDynamicCode");
  const std::string backend = ReadFile(base_path + "x64/x64_backend.cc");
  const size_t x64_prepare = backend.find("void X64Backend::PrepareForDynamicCode() {");
  Expect(x64_prepare != std::string::npos &&
             backend.find("code_cache_->CommitAllIndirectionSlots()", x64_prepare) <
                 backend.find("\n}\n", x64_prepare),
         "X64Backend::PrepareForDynamicCode commits the whole indirection table");

  const std::string assembler = ReadFile(base_path + "x64/x64_assembler.cc");
  Expect(assembler.find("->AddIndirection(function->address(),") != std::string::npos,
         "X64Assembler::Assemble installs through AddIndirection");
  // No other code computes table addresses itself.
  for (const char* dir : {"x64", "a64"}) {
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(base_path + dir, error)) {
      const std::string text = ReadFile(entry.path().string());
      const std::string name = entry.path().filename().string();
      Expect(text.find("indirection_table_base_") == std::string::npos,
             name + " uses no indirection_table_base_");
      Expect(text.find("- kIndirectionTableBase") == std::string::npos &&
                 text.find("-kIndirectionTableBase") == std::string::npos,
             name + " computes no guest - kIndirectionTableBase");
    }
    Expect(!error, std::string("listed backend/") + dir);
  }
  std::puts("assembled tree wiring: ok");
}

template <class Cache>
constexpr bool kHasFix219 = requires(Cache& cache) {
  cache.IndirectionSlot(0u);
  cache.CommittedIndirectionSlot(0u);
  cache.CommitAllIndirectionSlots();
  Cache::indirection_slot_span();
};

// The tree lists fix 219 as applied (SOURCES.json, written by assemble.py), so that a tree with the
// fix whose API was renamed fails instead of being skipped.
bool TreeListsFix219() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str().find("\"tools/source-1.0.2/fixes/219-indirection-slot-guard.patch\"") !=
         std::string::npos;
}

template <class Cache>
int Run(bool run_without_fix) {
  if constexpr (!kHasFix219<Cache>) {
    if (!run_without_fix) {
      if (TreeListsFix219()) {
        std::printf("FAIL: SOURCES.json lists fix 219 as applied, but code_cache_base.h has no "
                    "IndirectionSlot / CommittedIndirectionSlot / CommitAllIndirectionSlots\n");
        return 1;
      }
      std::printf("skip check-indirection-slot (fix 219 left out of this tree)\n");
      return 0;
    }
  }
  InstallFaultHandler();
  uint8_t* region = ReserveNoAccess(kGuardEachSide + kTableReserve + kGuardEachSide);
  g_code = ReserveNoAccess(kCodeReserve);
  if (!region || !g_code) {
    std::printf("FAIL: could not reserve the check's address space\n");
    return 1;
  }
  g_table = region + kGuardEachSide;
  {
    Cache cache;
    cache.Attach(g_table, g_code);
    CheckStores(cache);
    if constexpr (kHasFix219<Cache>) {
      CheckHelpers(cache);
      CheckCommitAll(cache);
    }
  }
  if constexpr (kHasFix219<Cache>) {
    CheckAssembledTree();
  }
  if (failures) {
    std::printf("FAIL: check-indirection-slot (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-indirection-slot");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool run_without_fix = argc > 1 && std::strcmp(argv[1], "--run-without-fix") == 0;
  return Run<TestCache>(run_without_fix);
}
