// SPDX-License-Identifier: MIT
// Fix 263 (tools/source-1.0.2/fixes/263-mem-guest-offsets.patch): the console's file mappings
// (platform/ps5/memory_ps5.cpp) get direct memory only for the offsets their views reach.
//
// Builds the tree's real platform/ps5/memory_ps5.cpp against fakes of the sce calls it makes.
// The fake direct memory is a memfd, so two views of the same offsets really share pages and
// a mapping of released memory is caught. Checks:
//  1. The guest mapping as memory.cc makes it: CreateFileMappingHandle(0x11FFFFFFF) and the
//     nine map_info views (16 KiB granularity) back 2800 MiB of direct memory, not 4608: the
//     1808 MiB at offsets 0x7F000000-0x7FFFFFFF and 0x90000000-0xFFFFFFFF no view reaches cost
//     nothing. The fake pool is 3 GiB, so a layer that backs the whole length at once (1.0.10)
//     fails at CreateFileMappingHandle. Then the aliasing between the views: 0x80/0x90 (XEX),
//     0x7F, 0xA0, 0xC0, 0xE0 and the raw physical view, across the piece boundary at physical
//     16 MiB, and the two virtual views apart from the physical ones; new pages read zero; the
//     views mapped again at another base (Memory::MapViews' retry, fix 191's MapUserViews) back
//     nothing more and keep the data; closing gives everything back.
//  2. Pieces at unaligned offsets, on fake memory that starts dirty: a view inside a 64 KiB
//     unit backs that unit whole, zeroed; a later view over it and past it maps the old piece
//     and a new one (data shared, a write across the boundary seen through both); a whole-file
//     view backs the gaps only.
//  3. AllocFixed still backs its whole range at once (zeroed) and DeallocFixed gives it back.
//  4. A refused allocation fails the view and keeps nothing; the next view works.
//  5. Fix 263b (263b-mem-log-lines.patch, when SOURCES.json lists it): the MEMORY lines (the
//     pieces backed and Note's errors) go through xbox360ps5::StageLight, the crash report's
//     line writer (boot.log, then the game log), not only to the kernel log; checked line by
//     line through a fake StageLight. Without 263b the same lines are looked for in the kernel
//     log fake.
//  6. Fix 264 (264-mem-lazy-commit.patch, when SOURCES.json lists it): the guest mapping is made
//     without commit, as memory.cc makes it, so its views back nothing until a commit; the
//     layout check commits each view whole and finds the same 2800 MiB and the same lines. The
//     unaligned-piece and refused checks use mappings made with commit (backed per view, as 263).

#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#if defined(__linux__) && defined(__x86_64__)
#include <fcntl.h>
#include <linux/falloc.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "../platform/ps5/memory_ps5.cpp"

namespace fake {
constexpr int64_t kPool = 0xC0000000;  // 3 GiB of fake direct memory.
int memfd = -1;
std::map<int64_t, size_t> free_ranges{{0, size_t(kPool)}};
std::map<int64_t, size_t> allocated;  // Live blocks.
uint64_t allocated_total = 0, live = 0;
bool dirty = false;    // New blocks start with 0xA5 bytes, as reused memory may.
bool refuse = false;   // Every allocation fails.
std::string debug_text;
std::string staged;        // Lines given to the fake StageLight (fix 263b).
bool stage_lines = false;  // SOURCES.json lists fix 263b.
bool lazy = false;         // SOURCES.json lists fix 264.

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
  void* at = mmap(*address, bytes, protection & 7, MAP_SHARED | ((flags & 0x10) ? MAP_FIXED : 0), fake::memfd, start);
  if (at == MAP_FAILED) return int32_t(0x8002000C);
  *address = at;
  return 0;
}
int64_t sceKernelGetDirectMemorySize() { return fake::kPool; }
int32_t sceKernelAvailableDirectMemorySize(int64_t, int64_t, size_t, int64_t* at, size_t* bytes) {  // fix 264
  *at = 0;
  *bytes = size_t(fake::kPool) - fake::live;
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
  fake::debug_text += text;
  std::fputs(text, stdout);
  return 0;
}
}
// crash_report.cpp's StageLight: "[X360] " and the line, then a line break (fix 263b).
namespace xbox360ps5 {
void StageLight(const char* text) {
  const std::string line = std::string("[X360] ") + text + "\n";
  fake::staged += line;
  std::printf("staged: %s", line.c_str());
}
}  // namespace xbox360ps5

namespace {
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
uint64_t Load(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
void Store(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }
// Where the MEMORY lines go: StageLight with fix 263b, the kernel log before it.
const std::string& Logged() { return fake::stage_lines ? fake::staged : fake::debug_text; }

// memory.cc's map_info (start, end, target).
constexpr struct { uint64_t start, end, target; } kMapInfo[] = {
    {0x00000000, 0x3FFFFFFF, 0x000000000}, {0x40000000, 0x7EFFFFFF, 0x040000000},
    {0x7F000000, 0x7FFFFFFF, 0x100000000}, {0x80000000, 0x8FFFFFFF, 0x080000000},
    {0x90000000, 0x9FFFFFFF, 0x080000000}, {0xA0000000, 0xBFFFFFFF, 0x100000000},
    {0xC0000000, 0xDFFFFFFF, 0x100000000}, {0xE0000000, 0xFFFFFFFF, 0x100001000},
    {0x100000000, 0x11FFFFFFF, 0x100000000},
};
constexpr size_t kViews = sizeof(kMapInfo) / sizeof(kMapInfo[0]);
constexpr uint64_t kGranularityMask = ~uint64_t(0x4000 - 1);

bool MapViews(xe::memory::FileMappingHandle handle, uint8_t* base, uint8_t* views[kViews]) {
  for (size_t n = 0; n < kViews; ++n) {
    views[n] = static_cast<uint8_t*>(xe::memory::MapFileView(handle, base + kMapInfo[n].start,
        kMapInfo[n].end - kMapInfo[n].start + 1, PageAccess::kReadWrite,
        kMapInfo[n].target & kGranularityMask));
    if (views[n] != base + kMapInfo[n].start) {
      std::printf("FAIL: view %zu (guest %llx) not mapped at %p\n", n,
                  (unsigned long long)kMapInfo[n].start, static_cast<void*>(base + kMapInfo[n].start));
      return false;
    }
  }
  return true;
}
void UnmapViews(xe::memory::FileMappingHandle handle, uint8_t* views[kViews]) {
  for (size_t n = 0; n < kViews; ++n)
    if (views[n])
      Expect(xe::memory::UnmapFileView(handle, views[n], kMapInfo[n].end - kMapInfo[n].start + 1),
             "UnmapFileView of a guest view");
}

void CheckGuestLayout() {
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  const auto handle = xe::memory::CreateFileMappingHandle("xenia_memory_check", 0x11FFFFFFF,
                                                           PageAccess::kReadWrite, false);
  if (handle == xe::memory::kFileMappingHandleInvalid) {
    std::printf("FAIL: CreateFileMappingHandle(0x11FFFFFFF) failed with a 3 GiB pool: the layer backs "
                "the whole 4608 MiB at once (allocated %llu MiB)\n",
                (unsigned long long)((fake::allocated_total - total0) >> 20));
    ++failures;
    return;
  }
  Expect(fake::allocated_total == total0, "CreateFileMappingHandle allocates no direct memory");
  uint8_t* views[kViews] = {};
  uint8_t* const base = reinterpret_cast<uint8_t*>(0x10000000000ull);
  if (!MapViews(handle, base, views)) { ++failures; return; }
  if (fake::lazy) {
    // Fix 264: made without commit, the views back nothing; each committed whole backs what it reaches.
    Expect(fake::allocated_total == total0, "fix 264: views of a mapping made without commit back nothing");
    for (size_t n = 0; n < kViews; ++n)
      Expect(xe::memory::AllocFixed(views[n], kMapInfo[n].end - kMapInfo[n].start + 1,
                                    xe::memory::AllocationType::kCommit, PageAccess::kReadWrite) == views[n],
             "fix 264: a whole view commits");
  }
  const uint64_t backed = fake::allocated_total - total0;
  std::printf("guest mapping: %llu MiB backed (2800 expected; 1.0.10: 4608)\n", (unsigned long long)(backed >> 20));
  Expect(backed == 0xAF000000, "the nine views back 0x7F000000 + 0x10000000 + 0x20000000 bytes (2800 MiB)");
  Expect(fake::live - live0 == 0xAF000000, "2800 MiB live after the views");
  // The pieces, in the order the views reach them, each a line of its own (fix 263b: StageLight's).
  for (const char* line : {
           "[X360] MEMORY backed offsets 0-40000000 of a 120000000-byte file mapping (1024 MiB for file mappings)\n",
           "[X360] MEMORY backed offsets 40000000-7f000000 of a 120000000-byte file mapping (2032 MiB for file mappings)\n",
           "[X360] MEMORY backed offsets 100000000-101000000 of a 120000000-byte file mapping (2048 MiB for file mappings)\n",
           "[X360] MEMORY backed offsets 80000000-90000000 of a 120000000-byte file mapping (2304 MiB for file mappings)\n",
           "[X360] MEMORY backed offsets 101000000-120000000 of a 120000000-byte file mapping (2800 MiB for file mappings)\n"}) {
    if (Logged().find(line) == std::string::npos) {
      std::printf("FAIL: no line %s", line);
      ++failures;
    }
  }

  // New pages read zero (a sample of every 16 MiB in each view).
  bool zero = true;
  for (size_t n = 0; n < kViews; ++n)
    for (uint64_t at = 0; at <= kMapInfo[n].end - kMapInfo[n].start; at += 0x1000000)
      zero = zero && Zero(views[n] + at, 64) && Zero(views[n] + kMapInfo[n].end - kMapInfo[n].start + 1 - 64, 64);
  Expect(zero, "every view reads zero before a write");

  uint8_t* const v0 = views[0];  // virtual 4K
  uint8_t* const v40 = views[1]; // virtual 64K
  uint8_t* const v7f = views[2];
  uint8_t* const v80 = views[3];
  uint8_t* const v90 = views[4];
  uint8_t* const vA0 = views[5];
  uint8_t* const vC0 = views[6];
  uint8_t* const vE0 = views[7];
  uint8_t* const raw = views[8];
  // XEX: 0x80 and 0x90 share offsets 0x80000000-0x8FFFFFFF.
  Store(v80 + 0x123450, 0x1122334455667788ull);
  Expect(Load(v90 + 0x123450) == 0x1122334455667788ull, "a write through 0x80 is seen through 0x90");
  Store(v90 + 0xFFFFFF8, 0x0102030405060708ull);
  Expect(Load(v80 + 0xFFFFFF8) == 0x0102030405060708ull, "a write through 0x90 is seen through 0x80");
  // Physical: 0x7F (first 16 MiB), 0xA0, 0xC0, 0xE0 (same offset after the 16 KiB mask) and raw.
  Store(vA0 + 0x5000, 0xA0A0A0A0A0A0A0A0ull);
  Expect(Load(vC0 + 0x5000) == 0xA0A0A0A0A0A0A0A0ull && Load(vE0 + 0x5000) == 0xA0A0A0A0A0A0A0A0ull &&
             Load(raw + 0x5000) == 0xA0A0A0A0A0A0A0A0ull && Load(v7f + 0x5000) == 0xA0A0A0A0A0A0A0A0ull,
         "a write through 0xA0 is seen through 0xC0, 0xE0, raw and 0x7F");
  // Across physical 16 MiB, where the 0x7F view's piece ends and the next begins.
  const uint8_t across[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  std::memcpy(raw + 0xFFFFF8, across, sizeof(across));
  Expect(!std::memcmp(vA0 + 0xFFFFF8, across, 16) && !std::memcmp(vC0 + 0xFFFFF8, across, 16) &&
             !std::memcmp(vE0 + 0xFFFFF8, across, 16) && !std::memcmp(v7f + 0xFFFFF8, across, 8),
         "a write across physical 16 MiB is seen through every physical view");
  Store(vC0 + 0x1FFFFFF8, 0xC0C0C0C0C0C0C0C0ull);
  Expect(Load(raw + 0x1FFFFFF8) == 0xC0C0C0C0C0C0C0C0ull, "the last physical page is shared");
  // Virtual memory is its own: not the physical views', and the two virtual views apart.
  Store(v0 + 0x7000, 0x0BADBEEF0BADBEEFull);
  Expect(Load(raw + 0x7000) == 0 && Load(v40 + 0x7000) == 0 && Load(v80 + 0x7000) == 0,
         "a write to virtual memory is not seen in physical, XEX or the 64K heap");
  Store(v40 + 0x3EFFFFF8, 0x4040404040404040ull);
  Expect(Load(v0 + 0x3FFFFFF8) == 0 && Load(v40 + 0x3EFFFFF8) == 0x4040404040404040ull,
         "the 64K heap's last page is its own");
  Expect(Load(v80 + 0x5000) == 0 && Load(v0 + 0x5000) == 0, "physical writes stay out of XEX and virtual");

  // Mapped again at another base (Memory::MapViews' retry, MapUserViews): nothing new backed.
  uint8_t* again[kViews] = {};
  if (MapViews(handle, reinterpret_cast<uint8_t*>(0x20000000000ull), again)) {
    Expect(fake::allocated_total - total0 == 0xAF000000, "a second set of views backs nothing more");
    Expect(Load(again[4] + 0x123450) == 0x1122334455667788ull && Load(again[8] + 0x5000) == 0xA0A0A0A0A0A0A0A0ull &&
               Load(again[0] + 0x7000) == 0x0BADBEEF0BADBEEFull,
           "a second set of views sees the first set's data");
    Store(again[6] + 0x9000, 0x9999999999999999ull);
    Expect(Load(vA0 + 0x9000) == 0x9999999999999999ull, "a write through the second set is seen in the first");
    UnmapViews(handle, again);
  } else {
    ++failures;
  }
  UnmapViews(handle, views);
  // The pieces outlive the views while the handle is open.
  uint8_t* third[kViews] = {};
  if (MapViews(handle, base, third)) {
    Expect(Load(third[3] + 0xFFFFFF8) == 0x0102030405060708ull, "data outlives the views");
    UnmapViews(handle, third);
  } else {
    ++failures;
  }
  xe::memory::CloseFileMappingHandle(handle, "xenia_memory_check");
  Expect(fake::live == live0, "closing the guest mapping gives all its direct memory back");
}

void CheckUnalignedPieces() {
  fake::dirty = true;
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  const auto handle = xe::memory::CreateFileMappingHandle("pieces", 0x100000, PageAccess::kReadWrite, true);
  Expect(handle != xe::memory::kFileMappingHandleInvalid, "a 1 MiB file mapping");
  if (handle == xe::memory::kFileMappingHandleInvalid) { fake::dirty = false; return; }
  const auto backed = [&] { return fake::allocated_total - total0; };
  Expect(backed() == 0, "no direct memory before a view");
  // Offset 0x14000, 16 KiB: unit [0x10000, 0x20000) backed whole.
  auto* v1 = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x4000, PageAccess::kReadWrite, 0x14000));
  Expect(v1 && backed() == 0x10000, "a view inside a 64 KiB unit backs that unit");
  if (!v1) { fake::dirty = false; return; }
  Expect(Zero(v1, 0x4000), "the view reads zero on memory that started dirty");
  std::memset(v1, 'A', 0x4000);
  // The unit whole: the same piece, its head zeroed too.
  auto* v2 = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x10000, PageAccess::kReadWrite, 0x10000));
  Expect(v2 && backed() == 0x10000, "a view of the same unit backs nothing more");
  if (!v2) { fake::dirty = false; return; }
  Expect(Zero(v2, 0x4000) && v2[0x4000] == 'A' && v2[0x7FFF] == 'A' && Zero(v2 + 0x8000, 0x8000),
         "the unit's other pages were zeroed with it, the written ones shared");
  // [0x18000, 0x38000): the old piece's tail and a new piece [0x20000, 0x40000).
  auto* v3 = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x20000, PageAccess::kReadWrite, 0x18000));
  Expect(v3 && backed() == 0x30000, "a view past the piece backs only the units after it");
  if (!v3) { fake::dirty = false; return; }
  Expect(Zero(v3 + 0x8000, 0x18000), "the new piece reads zero");
  std::memcpy(v3 + 0x7FF8, "0123456789abcdef", 16);
  Expect(!std::memcmp(v2 + 0xFFF8, "01234567", 8), "a write across the pieces' boundary is seen in the old view");
  auto* v4 = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x100000, PageAccess::kReadWrite, 0));
  Expect(v4 && backed() == 0x100000, "a whole-file view backs the gaps only");
  if (!v4) { fake::dirty = false; return; }
  Expect(Zero(v4, 0x10000) && v4[0x14000] == 'A' && !std::memcmp(v4 + 0x1FFF8, "0123456789abcdef", 16) &&
             Zero(v4 + 0x40000, 0xC0000),
         "the whole-file view: zero gaps, the written bytes");
  Expect(!xe::memory::MapFileView(handle, nullptr, 0x8000, PageAccess::kReadWrite, 0xFC000),
         "a view past the end is refused");
  Expect(xe::memory::UnmapFileView(handle, v1, 0x4000) && xe::memory::UnmapFileView(handle, v2, 0x10000) &&
             xe::memory::UnmapFileView(handle, v3, 0x20000) && xe::memory::UnmapFileView(handle, v4, 0x100000),
         "the views unmap");
  xe::memory::CloseFileMappingHandle(handle, "pieces");
  Expect(fake::live == live0, "closing gives every piece back");
  Expect(xe::memory::CreateFileMappingHandle("empty", 0, PageAccess::kReadWrite, true) ==
             xe::memory::kFileMappingHandleInvalid,
         "a zero-length mapping is refused");
  fake::dirty = false;
}

void CheckAllocFixed() {
  fake::dirty = true;
  const uint64_t total0 = fake::allocated_total, live0 = fake::live;
  auto* p = static_cast<uint8_t*>(xe::memory::AllocFixed(nullptr, 0x6000, xe::memory::AllocationType::kReserveCommit,
                                                         PageAccess::kReadWrite));
  Expect(p && fake::allocated_total - total0 == 0x10000, "AllocFixed backs its whole range (one 64 KiB unit) at once");
  if (p) {
    Expect(Zero(p, 0x8000), "AllocFixed's pages read zero");
    p[0x7FFF] = 1;
    Expect(xe::memory::DeallocFixed(p, 0, xe::memory::DeallocationType::kRelease), "DeallocFixed releases");
  }
  Expect(fake::live == live0, "DeallocFixed gives the direct memory back");
  fake::dirty = false;
}

void CheckRefused() {
  const uint64_t live0 = fake::live;
  const auto handle = xe::memory::CreateFileMappingHandle("refused", 0x40000, PageAccess::kReadWrite, true);
  fake::refuse = true;
  Expect(!xe::memory::MapFileView(handle, nullptr, 0x40000, PageAccess::kReadWrite, 0),
         "a view whose memory is refused fails");
  fake::refuse = false;
  Expect(fake::live == live0, "a refused view keeps nothing");
  Expect(Logged().find("[X360] MEMORY allocate-direct address=0 bytes=40000 result=80020016\n") != std::string::npos,
         "the refused allocation's MEMORY line (Note)");
  auto* v = static_cast<uint8_t*>(xe::memory::MapFileView(handle, nullptr, 0x40000, PageAccess::kReadWrite, 0));
  Expect(v && Zero(v, 0x40000) && fake::live - live0 == 0x40000, "the next view works");
  if (v) xe::memory::UnmapFileView(handle, v, 0x40000);
  xe::memory::CloseFileMappingHandle(handle, "refused");
  Expect(fake::live == live0, "closed");
}
}  // namespace

int main() {
  {
    std::ifstream in("SOURCES.json", std::ios::binary);
    std::stringstream sources;
    sources << in.rdbuf();
    fake::stage_lines =
        sources.str().find("\"patch\": \"tools/source-1.0.2/fixes/263b-mem-log-lines.patch\"") != std::string::npos;
    std::printf("MEMORY lines: %s\n", fake::stage_lines ? "StageLight (fix 263b)" : "kernel log only (no fix 263b)");
    fake::lazy =
        sources.str().find("\"patch\": \"tools/source-1.0.2/fixes/264-mem-lazy-commit.patch\"") != std::string::npos;
    std::printf("guest mapping: %s\n", fake::lazy ? "backed on commit (fix 264)" : "backed per view (fix 263)");
  }
  fake::Init();
  CheckUnalignedPieces();
  CheckAllocFixed();
  CheckRefused();
  CheckGuestLayout();
  if (fake::stage_lines) {
    Expect(fake::debug_text.find("MEMORY") == std::string::npos,
           "fix 263b: no MEMORY line goes to the kernel log alone (StageLight writes it there too)");
    Expect(fake::staged.find("[X360] [X360]") == std::string::npos, "fix 263b: the lines carry one [X360] prefix");
  }
  if (failures) {
    std::printf("check-mem-guest-offsets: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-mem-guest-offsets: file mappings back only the offsets views reach (fix 263)\n");
  return 0;
}

#else
int main() {
  std::printf("skip check-mem-guest-offsets (needs a Linux x86-64 host for its memfd fakes)\n");
  return 0;
}
#endif
