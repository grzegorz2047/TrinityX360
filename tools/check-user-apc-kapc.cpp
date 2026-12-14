// SPDX-License-Identifier: MIT
// Fix 275 (tools/source-1.0.2/fixes/275-user-apc-kapc.patch): xeProcessUserApcs hands the KAPC,
// not its list entry (KAPC + 8), to a user APC's kernel routine, and frees the KAPC (Xenia
// Canary PR #1358, BSD-3-Clause).
//
//   check-user-apc-kapc        run from an assembled tree's root
//
//  (a) the REAL xbox360ps5::user_apc::KapcFromListEntry on a big-endian KAPC laid out as XAPC
//      in a fake guest page, reached the way xeProcessUserApcs reaches it (the thread's user
//      APC list's flink): the kernel routine's first argument reads the KAPC's thread at +0x04
//      and its normal context at +0x1C; the old argument (the list entry) reads other fields;
//  (b) the REAL fix 79 tracker (xbox360ps5/system_heap_watch.hpp): NtQueueApcThread's block
//      (SystemHeapAlloc of the KAPC base) is seen freed when the dummy kernel routine's branch
//      frees KapcFromListEntry(flink); the old free of the list entry never matched it, so
//      every such APC stayed live in the "System heap" line (phantom growth);
//  (c) the tree: xboxkrnl_threading.cc asserts offsetof(XAPC, list_entry) == kListEntryOffset,
//      passes kapc_ptr as kernel_args[0] and frees kapc_ptr, the old apc_ptr argument and free
//      are gone, NtQueueApcThread still allocates the KAPC base, and memory.cc's SystemHeapFree
//      still notes the free of the address it is given (fix 79).
// Skipped on a tree without xbox360ps5/user_apc.hpp; fails instead when SOURCES.json lists
// fix 275 as applied.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#if __has_include("xbox360ps5/user_apc.hpp")
#define HAVE_FIX275 1
#include "xbox360ps5/system_heap_watch.hpp"
#include "xbox360ps5/user_apc.hpp"
#else
#define HAVE_FIX275 0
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

bool TreeApplied(const std::string& patch) {
  return ReadFile("SOURCES.json").find("\"patch\": \"tools/source-1.0.2/fixes/" + patch + "\"") !=
         std::string::npos;
}

#if HAVE_FIX275
namespace ua = xbox360ps5::user_apc;
namespace sh = xbox360ps5::system_heap;

// A fake guest page at kBase: big-endian dwords, as guest memory holds them.
constexpr uint32_t kBase = 0x40010000u;
uint8_t page[0x1000];
void Store(uint32_t address, uint32_t value) {
  uint8_t* p = page + (address - kBase);
  p[0] = uint8_t(value >> 24);
  p[1] = uint8_t(value >> 16);
  p[2] = uint8_t(value >> 8);
  p[3] = uint8_t(value);
}
uint32_t Load(uint32_t address) {
  const uint8_t* p = page + (address - kBase);
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// XAPC (xthread.h): type +0, apc_mode +2, enqueued +3, thread_ptr +4, list_entry +8 (flink,
// blink), kernel_routine +16, rundown_routine +20, normal_routine +24, normal_context +28,
// arg1 +32, arg2 +36; 40 bytes.
constexpr uint32_t kThread = 0x40011000u, kNormalContext = 0x5EC0C0DEu;
constexpr uint32_t kListHead = kBase + 0x100;  // KTHREAD::apc_lists[1]
constexpr uint32_t kKapc = kBase + 0x200;      // NtQueueApcThread's SystemHeapAlloc

void QueueOneApc() {
  std::memset(page, 0, sizeof(page));
  Store(kKapc + 0x00, 0x00120100u);   // type 0x12, user mode, enqueued
  Store(kKapc + 0x04, kThread);
  Store(kKapc + 0x08, kListHead);     // flink -> the head
  Store(kKapc + 0x0C, kListHead);     // blink -> the head
  Store(kKapc + 0x10, 0x82001000u);   // a title's kernel routine
  Store(kKapc + 0x18, 0x82002000u);   // normal routine
  Store(kKapc + 0x1C, kNormalContext);
  Store(kListHead + 0, kKapc + ua::kListEntryOffset);  // the list links the entry, KAPC + 8
  Store(kListHead + 4, kKapc + ua::kListEntryOffset);
}

void CheckKernelRoutineArgument() {
  Expect(ua::kListEntryOffset == 8, "XAPC::list_entry sits at +8");
  Expect(ua::KapcFromListEntry(0x40010208u) == 0x40010200u, "KapcFromListEntry(x) == x - 8");
  QueueOneApc();
  const uint32_t flink = Load(kListHead);  // xeProcessUserApcs: apc_ptr = flink_ptr
  const uint32_t kapc = ua::KapcFromListEntry(flink);
  Expect(kapc == kKapc, "the kernel routine gets the KAPC NtQueueApcThread allocated");
  Expect(Load(kapc + 0x04) == kThread && Load(kapc + 0x1C) == kNormalContext,
         "through its argument the kernel routine reads the KAPC's thread (+0x04) and normal "
         "context (+0x1C)");
  Expect(Load(flink + 0x04) != kThread && Load(flink + 0x1C) != kNormalContext,
         "the model must see the old bug: the list entry's +0x04 and +0x1C are other fields");
  std::puts("kernel routine argument: ok");
}

uint64_t Live(const void* caller) {
  return sh::Get().callers[reinterpret_cast<uintptr_t>(caller)].live;
}

void CheckHeapAccounting() {
  static const char old_caller = 0, new_caller = 0;
  // 1.0.10: allocated as the KAPC, freed as KAPC + 8. Fix 79 never matches the free.
  sh::NoteAlloc(kKapc, 40, &old_caller);
  sh::NoteFree(kKapc + ua::kListEntryOffset);
  Expect(Live(&old_caller) == 1,
         "the model must see the old bug: freeing KAPC + 8 leaves the block live in fix 79's line");
  sh::NoteFree(kKapc);  // clean up for the next part
  Expect(Live(&old_caller) == 0, "freeing the KAPC itself releases the block");

  // Fix 275: the dummy kernel routine's branch frees KapcFromListEntry(flink).
  for (uint32_t i = 0; i < 100; ++i) {
    const uint32_t kapc = kKapc + i * 0x40;
    sh::NoteAlloc(kapc, 40, &new_caller);
    sh::NoteFree(ua::KapcFromListEntry(kapc + ua::kListEntryOffset));
  }
  const sh::Caller c = sh::Get().callers[reinterpret_cast<uintptr_t>(&new_caller)];
  Expect(c.live == 0 && c.live_bytes == 0 && c.allocations == 100 && c.frees == 100,
         "100 APCs queued and delivered: none left live in fix 79's tracker");
  std::puts("fix 79 accounting: ok");
}

void CheckTree() {
  const std::string core = ".deps/xenia-canary/src/xenia/";
  const std::string threading = ReadFile(core + "kernel/xboxkrnl/xboxkrnl_threading.cc");
  const std::string memory = ReadFile(core + "memory.cc");
  Expect(!threading.empty() && !memory.empty(), "no assembled tree here");
  if (threading.empty() || memory.empty()) return;
  Expect(threading.find("#include \"xbox360ps5/user_apc.hpp\"") != std::string::npos,
         "xboxkrnl_threading.cc includes xbox360ps5/user_apc.hpp");
  Expect(threading.find("static_assert(offsetof(XAPC, list_entry) ==\n"
                        "                  xbox360ps5::user_apc::kListEntryOffset") !=
             std::string::npos,
         "xboxkrnl_threading.cc asserts offsetof(XAPC, list_entry) == kListEntryOffset");
  const size_t start = threading.find("X_STATUS xeProcessUserApcs(PPCContext* ctx) {");
  Expect(start != std::string::npos, "xeProcessUserApcs not found");
  if (start == std::string::npos) return;
  const std::string body = threading.substr(start, threading.find("\n}\n", start) - start);
  Expect(body.find("const uint32_t kapc_ptr = xbox360ps5::user_apc::KapcFromListEntry(apc_ptr);") !=
             std::string::npos,
         "xeProcessUserApcs takes kapc_ptr = KapcFromListEntry(apc_ptr)");
  Expect(body.find("uint64_t kernel_args[] = {\n          kapc_ptr,\n") != std::string::npos,
         "the kernel routine's first argument is kapc_ptr");
  Expect(body.find("SystemHeapFree(kapc_ptr);") != std::string::npos,
         "the dummy kernel routine's branch frees kapc_ptr");
  Expect(body.find("          apc_ptr,\n") == std::string::npos &&
             body.find("SystemHeapFree(apc_ptr)") == std::string::npos,
         "the old list entry argument and free are gone");
  Expect(threading.find("uint32_t apc_ptr = memory->SystemHeapAlloc(XAPC::kSize);") !=
             std::string::npos,
         "NtQueueApcThread allocates the KAPC base (what the free must name)");
  const size_t free_at = memory.find("void Memory::SystemHeapFree(uint32_t address");
  Expect(free_at != std::string::npos &&
             memory.find("xbox360ps5::system_heap::NoteFree(address);", free_at) <
                 memory.find("\n}\n", free_at),
         "memory.cc's SystemHeapFree notes the free of its address (fix 79)");
  std::puts("assembled tree: ok");
}
#endif

}  // namespace

int main() {
#if !HAVE_FIX275
  if (TreeApplied("275-user-apc-kapc.patch")) {
    std::puts("FAIL: SOURCES.json lists fix 275 as applied, but there is no "
              "xbox360ps5/user_apc.hpp");
    return 1;
  }
  std::puts("skip check-user-apc-kapc (fix 275 left out of this tree)");
  return 0;
#else
  CheckKernelRoutineArgument();
  CheckHeapAccounting();
  CheckTree();
  if (failures) {
    std::printf("FAIL: check-user-apc-kapc (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-user-apc-kapc");
  return 0;
#endif
}
