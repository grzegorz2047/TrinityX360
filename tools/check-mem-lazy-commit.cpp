// SPDX-License-Identifier: MIT
// Fix 264 (tools/source-1.0.2/fixes/264-mem-lazy-commit.patch): the console's memory layer
// (platform/ps5/memory_ps5.cpp) gives an object the emulator only reserves (a file mapping made
// without commit, an AllocFixed(kReserve)) direct memory as commits reach it, in 1 MiB units.
//
// Builds the tree's real platform/ps5/memory_ps5.cpp against fakes of the sce calls (direct
// memory is a memfd, so views really share pages; Linux x86-64 only). Checks:
//  1. memory.cc's guest mapping (0x11FFFFFFF, without commit) and its nine views back nothing;
//     the start-up commits (physical memory from 16 MiB, the GPU writeback heap at 0x7F000000),
//     a 16 MiB guest allocation and one 16 KiB page (through Protect, as AllocateHostRange opens
//     4 KiB pages) back 496 + 13 + 16 + 1 MiB, not 2800 (fix 263: every view backs what it
//     reaches). New memory reads zero on fake memory that starts dirty.
//  2. Aliasing: user views (fix 191's MapUserViews) mapped before a commit get the new memory
//     and views mapped after see the data; few kernel mappings (one per piece and view).
//  3. A page used before a commit (the other ports map views whole): the fault transport's
//     BackOnFault backs it and the access is retried, with a line; a page whose recorded access
//     forbids the access (a reservation's uncommitted page) is not backed, and the fault stays.
//  4. The JIT indirection table (AllocFixed(kReserve), commits per range) and code cache (a
//     mapping without commit, two views, commits growing from the base): memory per commit only.
//  5. Decommit zeroes what has memory and backs nothing; a re-commit reads zero.
//  6. A commit with no direct memory left fails (AllocFixed returns null), says so in a line,
//     and leaves the page's access as it was; a later commit works.
//  7. A mapping made with commit is backed per view, as fix 263 does.

#undef NDEBUG
#include <atomic>
#include <cassert>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#if defined(__linux__) && defined(__x86_64__)
#include <fcntl.h>
#include <linux/falloc.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include "../platform/ps5/memory_ps5.cpp"

namespace fake {
constexpr int64_t kPool = 0xC0000000;  // 3 GiB of fake direct memory.
int memfd = -1;
std::map<int64_t, size_t> free_ranges{{0, size_t(kPool)}};
std::map<int64_t, size_t> allocated;  // Live blocks.
uint64_t allocated_total = 0, live = 0, map_calls = 0;
bool dirty = true;     // New blocks start with 0xA5 bytes, as reused memory may.
bool refuse = false;   // Every allocation fails.
std::string staged;    // Lines given to StageLight.

void Init() {
  memfd = static_cast<int>(syscall(SYS_memfd_create, "fake-direct-memory", 0));
  if (memfd < 0 || ftruncate(memfd, kPool)) {
    std::perror("memfd");
    std::exit(1);
  }
}
bool Live(int64_t start, size_t bytes) {
  auto i = allocated.upper_bound(start);
  if (i == allocated.begin()) return false;
  --i;
  return start >= i->first && start + int64_t(bytes) <= i->first + int64_t(i->second);
}
}  // namespace fake

extern "C" {
int32_t sceKernelAllocateDirectMemory(int64_t, int64_t, size_t bytes, size_t align, int, int64_t* out) {
  if (fake::refuse || !bytes || bytes % 0x4000) return int32_t(0x80020016);
  for (auto i = fake::free_ranges.begin(); i != fake::free_ranges.end(); ++i) {
    const int64_t start = (i->first + int64_t(align) - 1) / int64_t(align) * int64_t(align);
    const int64_t end = i->first + int64_t(i->second);
    if (start + int64_t(bytes) > end) continue;
    const int64_t head = i->first;
    fake::free_ranges.erase(i);
    if (start > head) fake::free_ranges.emplace(head, size_t(start - head));
    if (start + int64_t(bytes) < end) fake::free_ranges.emplace(start + bytes, size_t(end - start - bytes));
    fake::allocated.emplace(start, bytes);
    fake::allocated_total += bytes;
    fake::live += bytes;
    if (fake::dirty) {
      void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fake::memfd, start);
      assert(p != MAP_FAILED);
      std::memset(p, 0xA5, bytes);
      munmap(p, bytes);
    }
    *out = start;
    return 0;
  }
  return int32_t(0x8002000C);
}
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t bytes) {
  auto i = fake::allocated.find(start);
  if (i == fake::allocated.end() || i->second != bytes) {
    std::fprintf(stderr, "FAIL: release of %llx+%zx, not an allocated block\n", (unsigned long long)start, bytes);
    std::exit(1);
  }
  fake::allocated.erase(i);
  fake::live -= bytes;
  fallocate(fake::memfd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, start, int64_t(bytes));
  fake::free_ranges.emplace(start, bytes);  // Not merged: enough for these checks.
  return 0;
}
int32_t sceKernelMapDirectMemory(void** address, size_t bytes, int protection, int flags, int64_t start, size_t) {
  if (!fake::Live(start, bytes)) {
    std::fprintf(stderr, "FAIL: map of direct memory %llx+%zx that is not allocated\n", (unsigned long long)start, bytes);
    std::exit(1);
  }
  ++fake::map_calls;
  void* at = mmap(*address, bytes, protection & 7, MAP_SHARED | ((flags & 0x10) ? MAP_FIXED : 0), fake::memfd, start);
  if (at == MAP_FAILED) return int32_t(0x8002000C);
  *address = at;
  return 0;
}
int64_t sceKernelGetDirectMemorySize() { return fake::kPool; }
int32_t sceKernelAvailableDirectMemorySize(int64_t, int64_t, size_t, int64_t* at, size_t* bytes) {
  *at = 0;
  *bytes = fake::refuse ? 0 : size_t(fake::kPool) - fake::live;
  return 0;
}
int32_t sceKernelMprotect(const void* address, size_t bytes, int protection) {
  return mprotect(const_cast<void*>(address), bytes, protection & 7) ? int32_t(0x80020016) : 0;
}
int32_t sceKernelReserveVirtualRange(void** address, size_t bytes, int flags, size_t) {
  const int base = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
  void* at = MAP_FAILED;
  if (*address) at = mmap(*address, bytes, PROT_NONE, base | MAP_FIXED_NOREPLACE, -1, 0);
  if (at == MAP_FAILED && !(flags & 0x10)) at = mmap(*address, bytes, PROT_NONE, base, -1, 0);
  if (at == MAP_FAILED) return int32_t(0x8002000C);
  *address = at;
  return 0;
}
int32_t sceKernelMunmap(void* address, size_t bytes) { return munmap(address, bytes) ? int32_t(0x80020016) : 0; }
int32_t sceKernelVirtualQuery(const void*, int, void*, size_t) { return int32_t(0x80020016); }
int sceKernelDebugOutText(int, const char* text) {
  std::fputs(text, stdout);
  return 0;
}
}
namespace xbox360ps5 {
void StageLight(const char* text) {
  const std::string line = std::string("[X360] ") + text + "\n";
  fake::staged += line;
  std::printf("staged: %s", line.c_str());
}
}  // namespace xbox360ps5

namespace {
using xe::memory::AllocationType;
using xe::memory::PageAccess;
int failures = 0;
void Expect(bool good, const char* what) {
  if (!good) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}
bool Zero(const uint8_t* p, size_t bytes) {
  for (size_t i = 0; i < bytes; ++i)
    if (p[i]) return false;
  return true;
}
uint64_t Load(const volatile uint8_t* p) { return *reinterpret_cast<const volatile uint64_t*>(p); }
void Store(volatile uint8_t* p, uint64_t v) { *reinterpret_cast<volatile uint64_t*>(p) = v; }
constexpr uint64_t kMiB = 0x100000;

// The fault transport, as platform/ps5/exception_handler.cpp: what BackOnFault takes is retried,
// the rest jumps back to the check.
sigjmp_buf recover;
std::atomic<int> faults{0}, untaken{0};  // lock-free: safe in the handler
void OnFault(int, siginfo_t* info, void* raw) {
  ++faults;
  const auto* context = static_cast<ucontext_t*>(raw);
  const bool write = context->uc_mcontext.gregs[REG_ERR] & 2;
  if (xe::memory::BackOnFault(info->si_addr, write)) return;
  ++untaken;
  siglongjmp(recover, 1);
}
void InstallFaults() {
  struct sigaction action{};
  action.sa_sigaction = OnFault;
  action.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigemptyset(&action.sa_mask);
  sigaction(SIGSEGV, &action, nullptr);
}

// memory.cc's map_info (start, end, target).
constexpr struct { uint64_t start, end, target; } kMapInfo[] = {
    {0x00000000, 0x3FFFFFFF, 0x000000000}, {0x40000000, 0x7EFFFFFF, 0x040000000},
    {0x7F000000, 0x7FFFFFFF, 0x100000000}, {0x80000000, 0x8FFFFFFF, 0x080000000},
    {0x90000000, 0x9FFFFFFF, 0x080000000}, {0xA0000000, 0xBFFFFFFF, 0x100000000},
    {0xC0000000, 0xDFFFFFFF, 0x100000000}, {0xE0000000, 0xFFFFFFFF, 0x100001000},
    {0x100000000, 0x11FFFFFFF, 0x100000000},
};
constexpr size_t kViews = sizeof(kMapInfo) / sizeof(kMapInfo[0]);
bool MapViews(xe::memory::FileMappingHandle handle, uint8_t* base, uint8_t* views[kViews]) {
  for (size_t n = 0; n < kViews; ++n) {
    views[n] = static_cast<uint8_t*>(xe::memory::MapFileView(handle, base + kMapInfo[n].start,
        kMapInfo[n].end - kMapInfo[n].start + 1, PageAccess::kReadWrite, kMapInfo[n].target & ~uint64_t(0x3FFF)));
    if (views[n] != base + kMapInfo[n].start) {
      std::printf("FAIL: view %zu not mapped\n", n);
      return false;
    }
  }
  return true;
}
void UnmapViews(xe::memory::FileMappingHandle handle, uint8_t* views[kViews]) {
  for (size_t n = 0; n < kViews; ++n)
    if (views[n]) xe::memory::UnmapFileView(handle, views[n], kMapInfo[n].end - kMapInfo[n].start + 1);
}

void CheckGuestMemory() {
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  const auto backed = [&] { return fake::allocated_total - total0; };
  const auto handle = xe::memory::CreateFileMappingHandle("guest", 0x11FFFFFFF, PageAccess::kReadWrite, false);
  Expect(handle != xe::memory::kFileMappingHandleInvalid, "the guest mapping");
  uint8_t* views[kViews] = {};
  uint8_t* const base = reinterpret_cast<uint8_t*>(0x10000000000ull);
  if (!MapViews(handle, base, views)) { ++failures; return; }
  std::printf("guest views mapped: %llu MiB backed (0 expected; fix 263: 2800)\n", (unsigned long long)(backed() >> 20));
  Expect(backed() == 0, "the nine views of a mapping made without commit back nothing");
  // XNA user views (fix 191), mapped before any commit: the virtual 4K and 64K views again.
  uint8_t* const user = reinterpret_cast<uint8_t*>(0x30000000000ull);
  auto* user0 = static_cast<uint8_t*>(xe::memory::MapFileView(handle, user, 0x40000000, PageAccess::kReadWrite, 0));
  auto* user1 = static_cast<uint8_t*>(xe::memory::MapFileView(handle, user + 0x40000000, 0x3F000000,
                                                              PageAccess::kReadWrite, 0x40000000));
  Expect(user0 == user && user1 == user + 0x40000000 && backed() == 0, "user views back nothing either");

  // memory.cc's start-up commits: physical memory from 16 MiB (16 overlapping 256 MiB commits on
  // the raw physical view), the GPU writeback heap (0x7F000000, 0xC80000).
  uint8_t* const physical = views[8];
  for (size_t i = 1; i <= 16; ++i)
    Expect(xe::memory::AllocFixed(physical + (i << 24), 0x10000000, AllocationType::kCommit,
                                  PageAccess::kReadWrite) != nullptr,
           "a physical start-up commit");
  Expect(xe::memory::AllocFixed(views[2], 0xC80000, AllocationType::kCommit, PageAccess::kReadWrite) == views[2],
         "the GPU writeback heap commits");
  Expect(backed() == 496 * kMiB + 13 * kMiB, "start-up commits back physical 16-512 MiB and 13 MiB at 0x7F000000");
  // A guest allocation of 16 MiB in the 64K heap, and one 16 KiB page of the 4K heap opened by Protect.
  uint8_t* const alloc = views[1] + 0x00100000;  // guest 0x40100000
  Expect(xe::memory::AllocFixed(alloc, 0x1000000, AllocationType::kCommit, PageAccess::kReadWrite) == alloc,
         "a 16 MiB guest commit");
  uint8_t* const small = views[0] + 0x00234000;  // guest 0x00234000
  Expect(xe::memory::Protect(small, 0x4000, PageAccess::kReadWrite, nullptr), "a 16 KiB page opened by Protect");
  std::printf("guest memory after start-up and two allocations: %llu MiB backed (526 expected)\n",
              (unsigned long long)(backed() >> 20));
  Expect(backed() == 526 * kMiB, "526 MiB backed, not 2800");
  Expect(Zero(alloc, 0x1000000) && Zero(small, 0x4000) && Zero(views[2], 0xC80000) && Zero(physical + 0x1000000, 4096),
         "new memory reads zero (fake memory starts dirty)");
  // Aliasing: the user views got the new memory; the physical views share it.
  Store(alloc + 0x10, 0x1122334455667788ull);
  Expect(Load(user1 + 0x100010) == 0x1122334455667788ull, "a user view mapped before the commit sees the data");
  Store(user0 + 0x234008, 0x99ull);
  Expect(Load(small + 8) == 0x99ull, "a write through the user 4K view is seen through the main one");
  Store(views[5] + 0x2000000, 0xA0A0ull);
  Expect(Load(views[6] + 0x2000000) == 0xA0A0ull && Load(physical + 0x2000000) == 0xA0A0ull,
         "the physical views share their memory");
  // Few kernel mappings: 256 commits of 16 KiB in one 4 MiB stretch (as many small allocations).
  const uint64_t maps0 = fake::map_calls, backed0 = backed();
  for (size_t n = 0; n < 256; ++n)
    xe::memory::Protect(views[0] + 0x01000000 + n * 0x4000, 0x4000, PageAccess::kReadWrite, nullptr);
  std::printf("256 commits of 16 KiB: %llu MiB backed, %llu kernel mappings\n",
              (unsigned long long)((backed() - backed0) >> 20), (unsigned long long)(fake::map_calls - maps0));
  Expect(backed() - backed0 == 4 * kMiB, "4 MiB backed for 4 MiB of commits");
  Expect(fake::map_calls - maps0 <= 4 * 3, "one zeroing mapping and one per view (main, user) for each 1 MiB piece");
  // A second set of views (Memory::MapViews' retry, MapUserViews later) maps what has memory.
  uint8_t* again[kViews] = {};
  const uint64_t backed1 = backed();
  if (MapViews(handle, reinterpret_cast<uint8_t*>(0x20000000000ull), again)) {
    Expect(backed() == backed1 && Load(again[1] + 0x100010) == 0x1122334455667788ull,
           "views mapped after the commits see the data and back nothing");
    UnmapViews(handle, again);
  } else {
    ++failures;
  }

  // 3. A use before a commit: backed by the fault transport and retried, with a line.
  uint8_t* const untouched = views[0] + 0x08000000;  // guest 0x08000000, never committed
  faults = 0;
  if (!sigsetjmp(recover, 1)) {
    Store(untouched, 0x5555ull);
    Expect(Load(untouched) == 0x5555ull && faults == 1, "a write before a commit is backed and retried");
  } else {
    Expect(false, "a write before a commit was not taken");
  }
  Expect(fake::staged.find("used before a commit: backed, retried") != std::string::npos,
         "the use before a commit is written");
  Expect(Load(user0 + 0x08000000) == 0x5555ull, "the page backed on a fault is in the user view too");

  UnmapViews(handle, views);
  xe::memory::UnmapFileView(handle, user0, 0x40000000);
  xe::memory::UnmapFileView(handle, user1, 0x3F000000);
  xe::memory::CloseFileMappingHandle(handle, "guest");
  Expect(fake::live == live0, "closing gives every piece back");
}

void CheckJitTables() {
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  const auto backed = [&] { return fake::allocated_total - total0; };
  // The indirection table: AllocFixed(kReserve) of 512 MiB, committed per range.
  auto* table = static_cast<uint8_t*>(xe::memory::AllocFixed(nullptr, 0x1FFFFFFF, AllocationType::kReserve,
                                                            PageAccess::kReadWrite));
  Expect(table && backed() == 0, "the indirection table reservation backs nothing");
  if (!table) return;
  Expect(xe::memory::AllocFixed(table + 0x2010000, 0x30000, AllocationType::kCommit, PageAccess::kReadWrite) ==
             table + 0x2010000,
         "a table range commits");
  Expect(backed() == kMiB && Zero(table + 0x2010000, 0x30000), "one 1 MiB piece, zero");
  std::memset(table + 0x2010000, 0x5A, 0x30000);
  // An uncommitted table page: its recorded access is none, so a touch is a real fault.
  faults = 0;
  untaken = 0;
  const uint64_t before = backed();
  if (!sigsetjmp(recover, 1)) {
    (void)Load(table + 0x8000000);
    Expect(false, "a read of an uncommitted reservation page did not fault");
  }
  Expect(untaken == 1 && backed() == before, "a read of an uncommitted reservation page stays a fault, backs nothing");
  Expect(xe::memory::DeallocFixed(table, 0, xe::memory::DeallocationType::kRelease) && fake::live == live0,
         "releasing the table gives its pieces back");

  // The code cache: a mapping without commit, two views, commits growing from the base by 16 MiB.
  const uint64_t total1 = fake::allocated_total;
  const auto handle = xe::memory::CreateFileMappingHandle("code", 0x0FFFFFFF, PageAccess::kExecuteReadWrite, false);
  auto* execute = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x0FFFFFFF,
                                                               PageAccess::kExecuteReadOnly, 0));
  auto* write = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x0FFFFFFF, PageAccess::kReadWrite, 0));
  Expect(execute && write && fake::allocated_total == total1, "the code cache's views back nothing");
  if (!execute || !write) return;
  for (size_t mark = 16 * kMiB; mark <= 32 * kMiB; mark += 16 * kMiB) {
    Expect(xe::memory::AllocFixed(execute, mark, AllocationType::kCommit, PageAccess::kExecuteReadOnly) == execute &&
               xe::memory::AllocFixed(write, mark, AllocationType::kCommit, PageAccess::kReadWrite) == write,
           "EnsureCommitted's commits");
  }
  Expect(fake::allocated_total - total1 == 32 * kMiB, "32 MiB backed for a 32 MiB commit mark");
  write[0x1234] = 0xC3;
  write[0x1FFFFFF] = 0x90;
  Expect(execute[0x1234] == 0xC3 && execute[0x1FFFFFF] == 0x90, "code written through one view is in the other");
  xe::memory::UnmapFileView(handle, execute, 0x0FFFFFFF);
  xe::memory::UnmapFileView(handle, write, 0x0FFFFFFF);
  xe::memory::CloseFileMappingHandle(handle, "code");
  Expect(fake::live == live0, "closing the code cache gives its pieces back");
}

void CheckDecommitAndRefusal() {
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  auto* region = static_cast<uint8_t*>(xe::memory::AllocFixed(nullptr, 0x400000, AllocationType::kReserve,
                                                             PageAccess::kNoAccess));
  if (!region) { Expect(false, "a 4 MiB reservation"); return; }
  Expect(xe::memory::AllocFixed(region, 0x8000, AllocationType::kCommit, PageAccess::kReadWrite) == region,
         "a commit");
  std::memset(region, 0x77, 0x8000);
  const uint64_t backed = fake::allocated_total - total0;
  // Decommit across memory and none: zeroes what has memory, backs nothing.
  Expect(xe::memory::DeallocFixed(region, 0x200000, xe::memory::DeallocationType::kDecommit),
         "a decommit over pages with and without memory");
  Expect(fake::allocated_total - total0 == backed, "a decommit backs nothing");
  Expect(xe::memory::AllocFixed(region, 0x8000, AllocationType::kCommit, PageAccess::kReadWrite) == region &&
             Zero(region, 0x8000),
         "a re-commit after a decommit reads zero");
  // No direct memory left: the commit fails, with a line, and the access stays.
  fake::refuse = true;
  Expect(!xe::memory::AllocFixed(region + 0x200000, 0x4000, AllocationType::kCommit, PageAccess::kReadWrite),
         "a commit with no direct memory fails");
  fake::refuse = false;
  size_t length = 0;
  PageAccess access = PageAccess::kReadWrite;
  Expect(xe::memory::QueryProtect(region + 0x200000, length, access) && access == PageAccess::kNoAccess,
         "the refused page keeps no access");
  Expect(fake::staged.find("MEMORY commit refused: no direct memory for 4000 bytes at ") != std::string::npos &&
             fake::staged.find("(0 MiB free); the allocation fails") != std::string::npos,
         "the refusal is written");
  Expect(xe::memory::AllocFixed(region + 0x200000, 0x4000, AllocationType::kCommit, PageAccess::kReadWrite) ==
             region + 0x200000 && Zero(region + 0x200000, 0x4000),
         "a later commit works");
  Expect(xe::memory::DeallocFixed(region, 0, xe::memory::DeallocationType::kRelease) && fake::live == live0,
         "released");
}

void CheckCommittedMapping() {
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  const auto handle = xe::memory::CreateFileMappingHandle("cache", 0x200000, PageAccess::kReadWrite, true);
  auto* view = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x200000, PageAccess::kReadWrite, 0));
  Expect(view && fake::allocated_total - total0 == 0x200000 && Zero(view, 0x200000),
         "a mapping made with commit is backed per view (fix 263), zeroed");
  if (view) {
    view[0x1FFFFF] = 1;  // No fault: mapped whole.
    xe::memory::UnmapFileView(handle, view, 0x200000);
  }
  xe::memory::CloseFileMappingHandle(handle, "cache");
  Expect(fake::live == live0, "closed");
}
}  // namespace

int main() {
  fake::Init();
  InstallFaults();
  CheckGuestMemory();
  CheckJitTables();
  CheckDecommitAndRefusal();
  CheckCommittedMapping();
  if (failures) {
    std::printf("check-mem-lazy-commit: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-mem-lazy-commit: reserved memory is backed as commits reach it (fix 264)\n");
  return 0;
}

#else
int main() {
  std::printf("skip check-mem-lazy-commit (needs a Linux x86-64 host for its memfd fakes)\n");
  return 0;
}
#endif
