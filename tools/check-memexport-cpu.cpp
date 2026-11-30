// SPDX-License-Identifier: MIT
// Fix 234 (tools/source-1.0.2/fixes/234-memexport-cpu.patch): the CPU's part of a memexport
// readback made cheaper (xenia/gpu/memexport_cpu.h) with the same bytes reaching guest memory.
//  (a) ApplyExportsFast against fix 30's ApplyExports (memexport_merge.h) on random and edge
//      inputs: sizes 0 to 534 KiB with tails, no change, one changed byte, every dword changed,
//      changes at block edges and in the tail, guest memory equal or not to the copy before,
//      unaligned guest memory, the recorded changes with every limit: the same guest bytes, the
//      same counts and the same changes in the same order;
//  (b) the reduced work: a Halo-shaped readback (534 KiB, a few blocks written) looks at the
//      dwords of the changed blocks only, and an unchanged one at none; times printed;
//  (c) the mapping over a run of readbacks on a fake device whose non-coherent memory shows the
//      GPU's bytes only after an invalidation: the old path maps, invalidates all and unmaps at
//      every readback; the new one maps once and invalidates only the bytes read (Vulkan's atom
//      rules kept), nothing on coherent memory; the guest gets the same bytes as with the old
//      path, also across live switches new -> old -> new and a buffer replaced; never mapped
//      twice, nothing left mapped after Release; failures leave nothing mapped (old);
//  (d) the memory type, memexport-cpu.txt's words, the 30 s line;
//  (e) the assembled command processor: the switch file, both merges behind the switch, the
//      mapping kept and released before the memory is freed, the type switch where the GPU
//      uses nothing, the log lines.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). A tree without fix 234
// (assemble.py --skip-fix 234) is skipped, unless its SOURCES.json lists fix 234.
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xenia/gpu/memexport_cpu.h")
#include "xenia/gpu/memexport_cpu.h"
#define HAVE_FIX_234 1
#else
#define HAVE_FIX_234 0
#endif

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}
std::string Read(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  std::string out;
  for (char c : text.str())
    if (c != '\r') out += c;
  return out;
}

#if HAVE_FIX_234
namespace mc = xbox360ps5::memexport_cpu;
namespace mm = xbox360ps5::memexport_merge;

uint64_t rng_state = 0x9E3779B97F4A7C15ull;
uint64_t Next() {
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 7;
  rng_state ^= rng_state << 17;
  return rng_state;
}
uint32_t Below(uint32_t n) { return n ? uint32_t(Next() % n) : 0; }

bool SameChanges(const std::vector<mm::Change>& a, const std::vector<mm::Change>& b) {
  if (a.size() != b.size()) return false;
  for (size_t n = 0; n < a.size(); ++n)
    if (a[n].offset != b[n].offset || a[n].before != b[n].before || a[n].after != b[n].after ||
        a[n].guest != b[n].guest)
      return false;
  return true;
}

// One merge both ways on the same input; guest memory at `misalign` bytes into its buffer.
bool Compare(const std::vector<uint8_t>& guest0, const std::vector<uint8_t>& before,
             const std::vector<uint8_t>& after, size_t misalign, bool record, size_t limit,
             mc::Work* work = nullptr) {
  const size_t size = before.size();
  std::vector<uint8_t> a(size + 8), b(size + 8);
  std::copy(guest0.begin(), guest0.end(), a.begin() + misalign);
  std::copy(guest0.begin(), guest0.end(), b.begin() + misalign);
  std::vector<mm::Change> ca, cb;
  const mm::Merged ma = mm::ApplyExports(a.data() + misalign, before.data(), after.data(), size,
                                         record ? &ca : nullptr, limit);
  const mm::Merged mb = mc::ApplyExportsFast(b.data() + misalign, before.data(), after.data(),
                                             size, record ? &cb : nullptr, limit, work);
  return a == b && ma.written == mb.written && ma.differed == mb.differed && SameChanges(ca, cb);
}

void CheckMergeEdges() {
  const size_t sizes[] = {0, 1, 2, 3, 4, 5, 7, 8, 60, 63, 64, 65, 66, 67, 68, 124, 127, 128, 129,
                          130, 131, 192, 1000, 4096, 4097, 4098, 4099};
  int cases = 0;
  for (size_t size : sizes) {
    for (int pattern = 0; pattern < 9; ++pattern) {
      std::vector<uint8_t> before(size), after, guest(size);
      for (auto& v : before) v = uint8_t(Next());
      after = before;
      switch (pattern) {
        case 0: break;                                        // nothing written
        case 1: if (size) after[size - 1] ^= 0x01; break;    // the last byte (tail or dword)
        case 2: if (size) after[0] ^= 0x80; break;           // the first byte
        case 3: for (auto& v : after) v = uint8_t(~v); break;  // every byte
        case 4:                                               // the edges of each block
          for (size_t at = 0; at < size; at += 64) {
            after[at] ^= 1;
            if (at + 63 < size) after[at + 63] ^= 2;
          }
          break;
        case 5:                                               // one byte inside some dwords
          for (size_t at = 2; at < size; at += 37) after[at] ^= 0x10;
          break;
        case 6:                                               // the tail only
          for (size_t at = size & ~size_t(3); at < size; ++at) after[at] ^= 0x55;
          break;
        case 7:                                               // dwords changed and back (equal)
          break;
        case 8:                                               // the block before the tail
          if (size >= 68) after[(size & ~size_t(63)) - 4] ^= 0xFF;
          break;
      }
      for (int g = 0; g < 3; ++g) {
        // guest: as before; random; as after (a value the shader then writes again)
        if (g == 0) guest = before;
        else if (g == 1) for (auto& v : guest) v = uint8_t(Next());
        else guest = after;
        for (size_t misalign = 0; misalign < 4; ++misalign) {
          for (size_t limit : {size_t(0), size_t(1), size_t(65), size_t(1) << 30}) {
            Expect(Compare(guest, before, after, misalign, true, limit),
                   "edge merge size " + std::to_string(size) + " pattern " +
                       std::to_string(pattern) + " guest " + std::to_string(g) + " misalign " +
                       std::to_string(misalign) + " limit " + std::to_string(limit));
            ++cases;
          }
          Expect(Compare(guest, before, after, misalign, false, 0), "edge merge, no record");
        }
      }
    }
  }
  std::printf("edge merges: %d cases identical to ApplyExports\n", cases);
}

void CheckMergeRandom() {
  int cases = 0;
  for (int trial = 0; trial < 3000; ++trial) {
    const size_t size = trial % 10 == 0 ? Below(70000) : Below(5000);
    std::vector<uint8_t> before(size), after, guest(size);
    for (auto& v : before) v = uint8_t(Next());
    after = before;
    // density of written dwords: none, rare, some, half, all
    const uint32_t per_mille[] = {0, 1, 30, 500, 1000};
    const uint32_t density = per_mille[trial % 5];
    for (size_t at = 0; at < size; at += 4) {
      if (Below(1000) < density) {
        const size_t n = std::min<size_t>(4, size - at);
        const uint32_t mode = Below(3);
        for (size_t k = 0; k < n; ++k) {
          if (mode == 0) after[at + k] = uint8_t(Next());
          else if (mode == 1 && k == 0) after[at] ^= 1;  // one byte of the dword
          else if (mode == 2) after[at + k] = before[at + k];  // a write of the same value
        }
      }
    }
    for (size_t at = 0; at < size; ++at) guest[at] = Below(4) ? before[at] : uint8_t(Next());
    Expect(Compare(guest, before, after, Below(4), trial % 2 == 0, Below(200)),
           "random merge " + std::to_string(trial));
    ++cases;
  }
  std::printf("random merges: %d cases identical to ApplyExports\n", cases);
}

// Halo: Reach's learned exports: about 534 KiB a readback (research/halo-perf).
constexpr size_t kHaloBytes = 534 * 1024;

void CheckWork() {
  std::vector<uint8_t> before(kHaloBytes), after, guest;
  for (auto& v : before) v = uint8_t(Next());
  after = before;
  // 3% of the blocks written, a few dwords each.
  size_t changed_blocks = 0;
  for (size_t block = 0; block < kHaloBytes / 64; ++block) {
    if (Below(100) < 3) {
      ++changed_blocks;
      after[block * 64 + 4 * Below(16)] ^= 0x5A;
    }
  }
  guest = before;
  mc::Work work;
  Expect(Compare(guest, before, after, 0, false, 0, &work), "Halo-shaped merge identical");
  const uint64_t old_dwords = kHaloBytes / 4;
  std::printf("Halo-shaped readback: %llu blocks, %llu skipped; dwords compared one by one %llu "
              "(fix 30's merge: %llu)\n",
              (unsigned long long)work.blocks, (unsigned long long)work.blocks_skipped,
              (unsigned long long)work.dwords_examined, (unsigned long long)old_dwords);
  Expect(work.blocks == kHaloBytes / 64, "every 64-byte block counted");
  Expect(work.blocks - work.blocks_skipped == changed_blocks, "only the changed blocks examined");
  Expect(work.dwords_examined == changed_blocks * 16, "16 dwords per changed block");
  Expect(work.dwords_examined * 10 < old_dwords, "a tenth of the dword compares or fewer");
  mc::Work none;
  Expect(Compare(before, before, before, 0, false, 0, &none), "unchanged readback identical");
  Expect(none.dwords_examined == 0 && none.blocks_skipped == none.blocks,
         "an unchanged readback looks at no dword");

  // Times (printed only; host timings vary).
  std::vector<uint8_t> g1 = guest, g2 = guest;
  auto time = [&](bool fast) {
    const auto start = std::chrono::steady_clock::now();
    for (int n = 0; n < 40; ++n) {
      if (fast) mc::ApplyExportsFast(g2.data(), before.data(), after.data(), kHaloBytes);
      else mm::ApplyExports(g1.data(), before.data(), after.data(), kHaloBytes);
    }
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start)
               .count() / 40.0;
  };
  const double t_old = time(false), t_new = time(true);
  std::printf("merge of 534 KiB with 3%% of the blocks written: fix 30 %.1f us, fix 234 %.1f us\n",
              t_old, t_new);
  Expect(g1 == g2, "timed merges leave the same guest bytes");
}

// A fake device memory: the GPU's bytes (`device`), and, when not coherent, the CPU's view of the
// mapping (`host`), which shows the GPU's bytes only once a range is invalidated.
struct FakeMemory {
  std::vector<uint8_t> device, host;
  uint64_t atom = 256;
  bool coherent = false;
  bool mapped = false, fail_map = false, null_map = false, fail_invalidate = false;
  int maps = 0, unmaps = 0, invalidations = 0, misuse = 0;
  uint64_t invalidated = 0;
  explicit FakeMemory(size_t allocation) : device(allocation), host(allocation, 0xCD) {}
  uint8_t* view() { return coherent ? device.data() : host.data(); }
};
struct FakeApi {
  FakeMemory* memory;
  bool Map(void** data) {
    if (memory->mapped) ++memory->misuse;  // mapped twice
    ++memory->maps;
    if (memory->fail_map) return false;
    memory->mapped = true;
    *data = memory->null_map ? nullptr : memory->view();
    return true;
  }
  void Unmap() {
    if (!memory->mapped) ++memory->misuse;
    memory->mapped = false;
    ++memory->unmaps;
  }
  bool Invalidate(uint64_t size) {
    if (!memory->mapped) ++memory->misuse;
    const uint64_t allocation = memory->device.size();
    if (size != mc::kWhole && (size % memory->atom != 0 || size > allocation)) ++memory->misuse;
    ++memory->invalidations;
    if (memory->fail_invalidate) return false;
    const uint64_t bytes = size == mc::kWhole ? allocation : size;
    memory->invalidated += bytes;
    std::memcpy(memory->host.data(), memory->device.data(), bytes);
    return true;
  }
  uint64_t Id() const { return uint64_t(uintptr_t(memory)); }
};

// One readback as the tree does it: Begin, the merge of each range, the old path's unmap.
// Returns false when the mapping failed (nothing merged).
bool Readback(mc::Mapping& mapping, FakeMemory& memory, bool fast, uint8_t* guest,
              const std::vector<uint32_t>& ranges, uint32_t before_offset, mc::Window& window) {
  uint32_t total = 0;
  for (uint32_t r : ranges) total += r;
  FakeApi api{&memory};
  const uint8_t* bytes = mapping.Begin(api, fast, memory.coherent, uint64_t(before_offset) + total,
                                       memory.atom, memory.device.size(), window);
  if (!bytes) return false;
  const uint8_t* after = bytes;
  const uint8_t* before = bytes + before_offset;
  uint32_t at = 0;
  for (uint32_t r : ranges) {
    if (fast) mc::ApplyExportsFast(guest + at, before, after, r);
    else mm::ApplyExports(guest + at, before, after, r);
    after += r;
    before += r;
    at += r;
  }
  if (mapping.UnmapsAfter(fast)) api.Unmap();
  return true;
}

// The GPU's side of a readback: the copy before the draw at before_offset, the copy after at 0;
// the rest of the buffer keeps whatever an earlier, larger readback left.
void GpuCopies(FakeMemory& memory, const std::vector<uint8_t>& gpu_before,
               const std::vector<uint8_t>& gpu_after, uint32_t before_offset) {
  std::memcpy(memory.device.data(), gpu_after.data(), gpu_after.size());
  std::memcpy(memory.device.data() + before_offset, gpu_before.data(), gpu_before.size());
}

void CheckMappingRun(bool coherent) {
  constexpr size_t kAllocation = 2 * 1024 * 1024;  // grown once by a larger export
  FakeMemory old_memory(kAllocation), new_memory(kAllocation);
  old_memory.coherent = new_memory.coherent = coherent;
  for (auto& v : old_memory.device) v = uint8_t(Next());
  new_memory.device = old_memory.device;
  std::vector<uint8_t> guest_old(kHaloBytes * 2), guest_new;
  for (auto& v : guest_old) v = uint8_t(Next());
  guest_new = guest_old;
  mc::Mapping old_mapping, new_mapping;
  mc::Window old_window, new_window;
  const int kReadbacks = 120;
  for (int n = 0; n < kReadbacks; ++n) {
    // One or two ranges, Halo-sized or smaller.
    std::vector<uint32_t> ranges = {uint32_t(kHaloBytes) - 4 * Below(2000)};
    if (n % 7 == 0) ranges.push_back(4096 + 4 * Below(300));
    uint32_t total = 0;
    for (uint32_t r : ranges) total += r;
    const uint32_t before_offset = mm::BeforeOffset(total);
    std::vector<uint8_t> gpu_before(total), gpu_after;
    for (size_t at = 0; at < total; ++at) gpu_before[at] = guest_old[at] ^ (Below(8) == 0 ? 1 : 0);
    gpu_after = gpu_before;
    for (size_t at = 0; at < total; at += 4)
      if (Below(50) == 0) gpu_after[at] = uint8_t(Next());
    GpuCopies(old_memory, gpu_before, gpu_after, before_offset);
    GpuCopies(new_memory, gpu_before, gpu_after, before_offset);
    Expect(Readback(old_mapping, old_memory, false, guest_old.data(), ranges, before_offset,
                    old_window),
           "old readback mapped");
    Expect(Readback(new_mapping, new_memory, true, guest_new.data(), ranges, before_offset,
                    new_window),
           "new readback mapped");
    if (guest_old != guest_new) {
      Expect(false, "the guest bytes after readback " + std::to_string(n) +
                        (coherent ? " (coherent)" : " (not coherent)"));
      break;
    }
    // CPU writes between readbacks
    for (int k = 0; k < 50; ++k) {
      const size_t at = Below(uint32_t(guest_old.size()));
      guest_old[at] = guest_new[at] = uint8_t(Next());
    }
  }
  const char* what = coherent ? " (coherent)" : " (not coherent)";
  Expect(old_memory.misuse == 0 && new_memory.misuse == 0, std::string("no mapping misuse") + what);
  Expect(old_memory.maps == kReadbacks && old_memory.unmaps == kReadbacks,
         std::string("old path: a map and an unmap per readback") + what);
  Expect(old_memory.invalidations == (coherent ? 0 : kReadbacks) &&
             old_memory.invalidated == (coherent ? 0 : uint64_t(kReadbacks) * kAllocation),
         std::string("old path: the whole allocation invalidated per readback") + what);
  Expect(new_memory.maps == 1 && new_memory.unmaps == 0 && new_memory.mapped,
         std::string("new path: mapped once and kept") + what);
  Expect(new_memory.invalidations == (coherent ? 0 : kReadbacks),
         std::string("new path: one invalidation per readback, none on coherent memory") + what);
  if (!coherent) {
    Expect(new_memory.invalidated * 10 < old_memory.invalidated * 6,
           "new path: only the bytes read invalidated (a little over half of a 2 MiB buffer)");
  }
  Expect(old_window.maps == uint64_t(old_memory.maps) &&
             new_window.invalidations == uint64_t(new_memory.invalidations),
         "the window counts the calls");
  std::printf("mapping%s, %d readbacks: old %d maps, %d unmaps, %.1f MiB invalidated; new %d "
              "maps, %d unmaps, %.1f MiB invalidated\n",
              what, kReadbacks, old_memory.maps, old_memory.unmaps,
              double(old_memory.invalidated) / 1048576.0, new_memory.maps, new_memory.unmaps,
              double(new_memory.invalidated) / 1048576.0);
  FakeApi api{&new_memory};
  new_mapping.Release(api);
  Expect(!new_memory.mapped && !new_mapping.mapped() && new_memory.misuse == 0,
         "Release leaves nothing mapped");
}

void CheckLiveSwitch() {
  constexpr size_t kAllocation = 1 << 20;
  FakeMemory reference(kAllocation), tested(kAllocation);
  for (auto& v : reference.device) v = uint8_t(Next());
  tested.device = reference.device;
  std::vector<uint8_t> guest_ref(64 * 1024), guest_test;
  for (auto& v : guest_ref) v = uint8_t(Next());
  guest_test = guest_ref;
  mc::Mapping ref_mapping, mapping;
  mc::Window window;
  // new x10, old x10, new x10, then the buffer replaced (Release, new memory), new x10, old x5
  const char* plan = "NNNNNNNNNNOOOOOOOOOONNNNNNNNNNRNNNNNNNNNNOOOOO";
  int maps_expected = 0;
  bool mapped_now = false;
  for (const char* step = plan; *step; ++step) {
    if (*step == 'R') {
      FakeApi api{&tested};
      mapping.Release(api);
      Expect(!tested.mapped, "Release before the memory is replaced");
      tested.device.assign(kAllocation, 0x77);
      tested.host.assign(kAllocation, 0xCD);
      reference.device.assign(kAllocation, 0x77);
      mapped_now = false;
      continue;
    }
    const bool fast = *step == 'N';
    const std::vector<uint32_t> ranges = {uint32_t(40000 + 4 * Below(4000))};
    const uint32_t before_offset = mm::BeforeOffset(ranges[0]);
    std::vector<uint8_t> gpu_before(ranges[0]), gpu_after;
    for (size_t at = 0; at < ranges[0]; ++at) gpu_before[at] = uint8_t(Next());
    gpu_after = gpu_before;
    for (size_t at = 0; at < ranges[0]; at += 4)
      if (Below(20) == 0) gpu_after[at] ^= 0xFF;
    GpuCopies(reference, gpu_before, gpu_after, before_offset);
    GpuCopies(tested, gpu_before, gpu_after, before_offset);
    mc::Window ref_window;
    Readback(ref_mapping, reference, false, guest_ref.data(), ranges, before_offset, ref_window);
    Readback(mapping, tested, fast, guest_test.data(), ranges, before_offset, window);
    if (fast && !mapped_now) ++maps_expected;
    if (!fast) ++maps_expected;
    mapped_now = fast;
    Expect(guest_ref == guest_test, std::string("live switch: same guest bytes at step ") + *step);
  }
  Expect(tested.misuse == 0, "live switch: never mapped twice, never unmapped when not mapped");
  Expect(tested.maps == maps_expected,
         "live switch: one map per new stretch, one per old readback (" +
             std::to_string(tested.maps) + " vs " + std::to_string(maps_expected) + ")");
  Expect(!tested.mapped, "live switch: the old path ends unmapped");
}

// Review N5: memory freed without Release (a future free path that forgets it): Begin never uses
// the stale pointer, maps the current memory, and Release never unmaps other memory.
void CheckStaleMapping() {
  constexpr size_t kAllocation = 1 << 16;
  FakeMemory first(kAllocation), second(kAllocation);
  for (auto& v : first.device) v = 0x11;
  for (auto& v : second.device) v = 0x22;
  mc::Mapping mapping;
  mc::Window window;
  std::vector<uint8_t> guest(1024, 0);
  Expect(Readback(mapping, first, true, guest.data(), {1024}, 1024, window) && mapping.mapped(),
         "stale: the first memory mapped");
  // "freed": the tree's vkFreeMemory unmaps it; here it simply stays as it is.
  FakeApi api{&second};
  const uint8_t* bytes = mapping.Begin(api, true, second.coherent, 2048, second.atom,
                                       second.device.size(), window);
  Expect(bytes == second.view() && second.maps == 1 && mapping.stale() == 1,
         "stale: the current memory mapped, the stale pointer dropped and counted");
  Expect(bytes && bytes[0] == 0x22, "stale: the current memory's bytes read");
  FakeApi first_api{&first};
  mapping.Release(first_api);
  Expect(second.mapped && first.unmaps == 0 && !mapping.mapped(),
         "stale: Release with other memory unmaps nothing of it");
  second.mapped = false;
  Expect(first.misuse == 0 && second.misuse == 0, "stale: nothing misused");
  std::puts("stale mapping: never used, the current memory mapped instead");
}

void CheckFailures() {
  for (bool fast : {false, true}) {
    for (int failure = 0; failure < 3; ++failure) {
      FakeMemory memory(1 << 16);
      memory.fail_map = failure == 0;
      memory.null_map = failure == 1;
      memory.fail_invalidate = failure == 2;
      mc::Mapping mapping;
      mc::Window window;
      std::vector<uint8_t> guest(1024, 0x11);
      const std::vector<uint8_t> copy = guest;
      const bool ok = Readback(mapping, memory, fast, guest.data(), {1024}, 1024, window);
      Expect(!ok && guest == copy, "a failed mapping merges nothing");
      Expect(memory.misuse == 0, "a failed mapping misuses nothing");
      if (!fast || failure != 2) {
        Expect(!memory.mapped, "a failed mapping leaves nothing mapped");
      } else {
        // The new path keeps a good mapping when only the invalidation failed, and Release
        // takes it away.
        Expect(memory.mapped && mapping.mapped(), "new path: the mapping kept");
        FakeApi api{&memory};
        mapping.Release(api);
        Expect(!memory.mapped, "Release after a failed invalidation");
      }
    }
  }
  std::puts("failures: nothing merged, nothing left mapped by the old path");
}

void CheckInvalidateSize() {
  Expect(mc::InvalidateSize(1000, 256, 1 << 20) == 1024, "rounded up to the atom");
  Expect(mc::InvalidateSize(1024, 256, 1 << 20) == 1024, "a multiple stays");
  Expect(mc::InvalidateSize(1025, 64, 1 << 20) == 1088, "atom 64");
  Expect(mc::InvalidateSize(1000, 0, 1 << 20) == 1000, "atom 0 as 1");
  Expect(mc::InvalidateSize(1000, 1, 1 << 20) == 1000, "atom 1");
  Expect(mc::InvalidateSize(1000, 256, 1024) == mc::kWhole, "reaching the end: whole");
  Expect(mc::InvalidateSize(1000, 256, 1000) == mc::kWhole, "past the end: whole");
  Expect(mc::InvalidateSize(0, 256, 1 << 20) == mc::kWhole, "nothing read: whole (never size 0)");
  for (int n = 0; n < 2000; ++n) {
    const uint64_t atom = uint64_t(1) << Below(9);
    const uint64_t allocation = 4096 + Below(1 << 20);
    const uint64_t read_end = 1 + Below(uint32_t(allocation));
    const uint64_t size = mc::InvalidateSize(read_end, atom, allocation);
    Expect(size == mc::kWhole || (size >= read_end && size % atom == 0 && size < allocation &&
                                  size < read_end + atom),
           "invalidated range valid and covering what is read");
  }
}

void CheckMemoryType() {
  // 0: device local; 1: visible, coherent; 2: visible, cached; 3: visible, cached, coherent.
  const uint32_t visible = 0b1110, cached = 0b1100, coherent = 0b1010;
  Expect(mc::ReadbackMemoryType(0b1111, visible, cached, coherent, true, 2) == 3,
         "new: the cached and coherent type");
  Expect(mc::ReadbackMemoryType(0b1111, visible, cached, coherent, false, 2) == 2,
         "old: Xenia's choice");
  Expect(mc::ReadbackMemoryType(0b0111, visible, cached, coherent, true, 2) == 2,
         "new without a cached coherent type: Xenia's choice");
  Expect(mc::ReadbackMemoryType(0b1011, visible, cached, coherent, true, 1) == 3,
         "new: the cached and coherent type when Xenia would take an uncached one");
  Expect(mc::ReadbackMemoryType(0b0011, visible, cached, coherent, true, 1) == 1,
         "new: nothing cached and coherent among the buffer's types");
  Expect(mc::ReadbackMemoryType(1u << 31, 1u << 31, 1u << 31, 1u << 31, true, 31) == 31,
         "type 31");
}

void CheckParser() {
  mc::Switch s;
  Expect(mc::ParseSwitch("", s) == 0 && s.fast, "empty: new (default)");
  Expect(mc::ParseSwitch("old", s) == 0 && !s.fast, "old");
  Expect(mc::ParseSwitch("NEW\r\n", s) == 0 && s.fast, "NEW with CRLF");
  Expect(mc::ParseSwitch("# old\nold # new\n", s) == 0 && !s.fast, "comments");
  Expect(mc::ParseSwitch("new old", s) == 0 && !s.fast, "the last word decides");
  mc::Switch t;
  t.fast = false;
  Expect(mc::ParseSwitch("on fast 1", t) == 3 && !t.fast, "words not understood keep the value");
  Expect(mc::ParseSwitch("\xEF\xBB\xBFnew", t) == 1 && !t.fast, "a BOM'd word is not understood");
  Expect(mc::ParseSwitch(" \t old ;new,old ", t) == 0 && !t.fast, "separators");
  Expect(std::string(mc::ModeName(true)) == "new" && std::string(mc::ModeName(false)) == "old",
         "mode names");
}

void CheckLine() {
  mc::Window w;
  w.readbacks = 70860;
  w.bytes_compared = 70860ull * 2 * kHaloBytes;
  w.blocks = 100;
  w.blocks_skipped = 97;
  w.dwords_stored = 123456;
  w.map_ns = 30'000'000;
  w.invalidate_ns = 0;
  w.merge_ns = 3'000'000'000ull;
  w.unmap_ns = 30'000'000;
  w.maps = w.unmaps = 70860;
  w.wait_ns = 8'100'000'000ull;
  const std::string line = mc::WindowLine(w, 30.0, 477, false, 1179648, 3, true, true, false);
  std::printf("%s\n", line.c_str());
  for (const char* part :
       {"Memexport readback CPU, last 30 s (fix 234, old): 70860 readbacks (2362.0/s, 148.6 a "
        "frame at 15.9 frames/s)",
        "97.0% of the 64-byte blocks unchanged and skipped", "123456 dwords stored",
        "CPU 102.0 ms/s, 6.42 ms a frame (map 0.06, invalidate 0.00, compare and store 6.29, "
        "unmap 0.06 ms a frame; 70860 maps, 70860 unmaps",
        "waiting for the GPU 270.0 ms/s, 16.98 ms a frame", "buffer 1152 KiB, memory type 3 "
        "(cached, coherent), mapped at each readback"})
    Expect(line.find(part) != std::string::npos, std::string("the 30 s line has: ") + part);
  const std::string kept = mc::WindowLine(mc::Window(), 0, 0, true, 0, 2, false, false, true);
  Expect(kept.find("(fix 234, new)") != std::string::npos &&
             kept.find("(not cached, not coherent), kept mapped") != std::string::npos,
         "the new path's line");
}

size_t Find(const std::string& text, const std::string& part, size_t from = 0) {
  return text.find(part, from);
}

void CheckTree() {
  const std::string cp = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string h = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!cp.empty() && !h.empty(), "the command processor is in the tree");
  Expect(h.find("#include \"xenia/gpu/memexport_cpu.h\"") != std::string::npos,
         "the header includes memexport_cpu.h");
  Expect(h.find("xbox360ps5::memexport_cpu::Mapping memexport_readback_mapping_;") !=
             std::string::npos,
         "the mapping kept with the buffer");
  // The switch file and its parser, at most once a second.
  Expect(cp.find("XBOX360PS5_DATA_ROOT \"/memexport-cpu.txt\"") != std::string::npos,
         "memexport-cpu.txt in the title folder");
  Expect(cp.find("mc::ParseSwitch(std::string_view(text, got), next)") != std::string::npos,
         "the file's words parsed");
  Expect(cp.find("now - checked < std::chrono::seconds(1)") != std::string::npos,
         "read again at most once a second");
  // The readback: wait, switch, Begin, both merges behind the switch, the old path's unmap.
  const size_t block = cp.find("readback_memexport_batches_.Note(ReadbackSyncPoint());");
  Expect(block != std::string::npos, "the memexport readback block");
  const size_t await = Find(cp, "if (AwaitAllQueueOperationsCompletion()) {", block);
  const size_t refresh = Find(cp, "fix234::Refresh(frame_current_);", block);
  const size_t begin = Find(cp, "memexport_readback_mapping_.Begin(", block);
  const size_t fast = Find(cp, "mc::ApplyExportsFast(", block);
  const size_t old = Find(cp, "mm::ApplyExports(", block);
  const size_t unmaps_after = Find(cp, "if (memexport_readback_mapping_.UnmapsAfter(fix234_fast)) {", block);
  const size_t unmap = Find(cp, "dfn.vkUnmapMemory(device, memexport_readback_buffer_memory_);", block);
  const size_t report = Find(cp, "fix234::Report(false, frame_current_", block);
  const size_t release = Find(cp, "ReleaseMemexportReadbackBuffer();", block);
  const size_t block_end = Find(cp, "Failed to complete queue operations for", block);
  Expect(await < refresh && refresh < begin && begin < fast && fast < old && old < unmaps_after &&
             unmaps_after < unmap && unmap < report && report < release && release < block_end &&
             block_end != std::string::npos,
         "the readback in order: wait, switch, map, merge (new or old), old unmap, line, type");
  Expect(cp.find("fix234_fast\n                        ? mc::ApplyExportsFast(") != std::string::npos,
         "the merge chosen by the switch");
  Expect(Find(cp, "uint64_t(memexport_before_offset) + memexport_total_size", block) < fast,
         "the bytes read: both copies");
  Expect(Find(cp, "vulkan_device->properties().nonCoherentAtomSize", block) < fast,
         "the device's atom size");
  Expect(Find(cp, "MapReadbackMemory(memexport_readback_buffer_memory_") == std::string::npos,
         "no map per readback outside the old path");
  const size_t wait_end = Find(cp, "const uint64_t fix234_wait_end = mc::NowNs();", block);
  Expect(await < wait_end && wait_end < refresh &&
             Find(cp, "fix234_window.wait_ns += fix234_wait_end - fix234_wait_start;", block) < begin,
         "the wait timed, ending before the switch file is read");
  Expect(cp.find("uint64_t VulkanCommandProcessor::MemexportReadbackApi::Id() const {") !=
                 std::string::npos &&
             h.find("uint64_t Id() const;") != std::string::npos,
         "the mapping knows which memory it mapped");
  // The buffer: the type by path, the mapping released before its memory goes.
  const size_t request = cp.find("VkBuffer VulkanCommandProcessor::RequestReadbackBuffer(uint32_t size) {");
  Expect(request != std::string::npos &&
             Find(cp, "MemexportReadbackType(memory_requirements.memoryTypeBits, fix234_fast)",
                  request) != std::string::npos,
         "the memory type by path");
  Expect(Find(cp, "if (!fix234::logged) {\n      fix234::Refresh(frame_current_);", request) <
             Find(cp, "MemexportReadbackType(memory_requirements.memoryTypeBits, fix234_fast)",
                  request),
         "the file read before the first buffer's type is chosen");
  const size_t grow_release = Find(cp, "ReleaseMemexportReadbackMapping();  // fix 234: not freed while mapped", request);
  const size_t grow_free = Find(cp, "dfn.vkFreeMemory(device, memexport_readback_buffer_memory_, nullptr);", request);
  Expect(grow_release < grow_free && grow_free != std::string::npos,
         "a grown buffer's old memory unmapped before it is freed");
  const size_t shutdown = cp.find("readback_slot_reserved_ = 0;  // fix 233");
  const size_t shut_release = Find(cp, "ReleaseMemexportReadbackMapping();  // fix 234", shutdown);
  const size_t shut_free = Find(cp, "memexport_readback_buffer_memory_);", shut_release);
  Expect(shutdown != std::string::npos && shut_release < shut_free && shut_free != std::string::npos,
         "shutdown unmaps before it frees");
  const size_t rel = cp.find("void VulkanCommandProcessor::ReleaseMemexportReadbackBuffer() {");
  Expect(rel != std::string::npos &&
             Find(cp, "ReleaseMemexportReadbackMapping();", rel) <
                 Find(cp, "memexport_readback_buffer_memory_);", rel),
         "a replaced buffer unmapped before it is freed");
  // Every free of the memexport memory comes after a release of its mapping.
  size_t frees = 0;
  for (size_t at = cp.find("vkFreeMemory"); at != std::string::npos;
       at = cp.find("vkFreeMemory", at + 1)) {
    const size_t end = cp.find(';', at);
    if (cp.substr(at, end - at).find("memexport_readback_buffer_memory_") == std::string::npos)
      continue;
    ++frees;
    const size_t before = cp.rfind("ReleaseMemexportReadbackMapping();", at);
    Expect(before != std::string::npos && at - before < 600,
           "the memexport memory freed right after its mapping is released");
  }
  Expect(frees == 3, "three places free the memexport memory (" + std::to_string(frees) + ")");
  // The log lines.
  for (const char* part : {"Memexport readback CPU (fix 234): new, the readback buffer kept mapped",
                           "Memexport readback CPU (fix 234): old, as before fix 234",
                           "Memexport readback buffer (fix 234): {} KiB, memory type {}",
                           "mc::WindowLine(window, seconds, frame - window_frame, window_fast"})
    Expect(cp.find(part) != std::string::npos, std::string("the tree logs: ") + part);
  std::puts("assembled tree: fix 234's switch, mapping, merges and lines in place");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX_234
  CheckMergeEdges();
  CheckMergeRandom();
  CheckWork();
  CheckMappingRun(false);
  CheckMappingRun(true);
  CheckLiveSwitch();
  CheckStaleMapping();
  CheckFailures();
  CheckInvalidateSize();
  CheckMemoryType();
  CheckParser();
  CheckLine();
  CheckTree();
#else
  {
    const std::string sources = Read("SOURCES.json");
    if (sources.find("\"tools/source-1.0.2/fixes/234-memexport-cpu.patch\"") != std::string::npos) {
      std::printf("FAIL: SOURCES.json lists fix 234 as applied, but the tree has no "
                  "xenia/gpu/memexport_cpu.h\n");
      return 1;
    }
    std::printf("skip check-memexport-cpu (fix 234 left out of this tree)\n");
    return 0;
  }
#endif
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok: memexport readback CPU work (fix 234)\n");
  return 0;
}
