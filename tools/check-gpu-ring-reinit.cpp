// SPDX-License-Identifier: MIT
// Fix 274 (tools/source-1.0.2/fixes/274-gpu-ring-reinit.patch): VdInitializeRingBuffer ->
// CommandProcessor::InitializeRingBuffer holds the GPU worker and puts both ring pointers back
// at 0 (Xenia Edge bc33e74f3e5, BSD-3-Clause).
//
//   check-gpu-ring-reinit        run from an assembled tree's root
//
//  (a) the REAL xbox360ps5::ring_reinit::Reinitialize with a model of the worker that uses the
//      REAL WorkerWaits test: a title that initializes its ring again while the worker is idle
//      (read == write == X) leaves the worker idle (it does not execute the cleared ring), also
//      when the worker looks in while the ring is being cleared (held by kHoldWorker); the
//      title's next write pointer N makes it execute 0..N, in step with the title. The first
//      initialization (write pointer 0 from the constructor) ends as it started. The old
//      sequence (only the read pointer reset, kept here) makes the worker execute 0..X of a
//      cleared ring, which proves the model sees the bug;
//  (b) the tree: InitializeRingBuffer calls ring_reinit::Reinitialize with write_ptr_index_ and
//      read_ptr_index_, the old bare reset is gone, and the worker loop still tests the same
//      sentinel (0xBAADF00D == kHoldWorker) at both of its places.
// Skipped on a tree without xbox360ps5/ring_reinit.hpp; fails instead when SOURCES.json lists
// fix 274 as applied.
#undef NDEBUG
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/ring_reinit.hpp")
#define HAVE_FIX274 1
#include "xbox360ps5/ring_reinit.hpp"
#else
#define HAVE_FIX274 0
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

size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
  return n;
}

#if HAVE_FIX274
namespace rr = xbox360ps5::ring_reinit;

// The command processor's pointers and its ring (one dword per index), as the worker sees them.
struct Gpu {
  std::atomic<uint32_t> write_ptr_index{0};  // the constructor's 0
  uint32_t read_ptr_index = 0;
  std::vector<uint32_t> ring;
  uint32_t executed = 0;          // dwords the worker executed
  uint32_t executed_cleared = 0;  // of them, dwords of a cleared ring (0)

  // One turn of WorkerThreadMain: wait, or execute read..write and catch up.
  bool WorkerTurn() {
    const uint32_t write = write_ptr_index.load();
    if (rr::WorkerWaits(read_ptr_index, write)) return false;
    for (uint32_t i = read_ptr_index; i != write; i = (i + 1) % uint32_t(ring.size())) {
      ++executed;
      if (!ring[i]) ++executed_cleared;
    }
    read_ptr_index = write;
    return true;
  }
  // The title's commands: dwords at write..write+n, then CP_RB_WPTR (WriteRegister).
  void TitleWrites(uint32_t n) {
    uint32_t write = write_ptr_index.load();
    for (uint32_t i = 0; i < n; ++i) ring[(write + i) % ring.size()] = 0xC0DE0000u | i;
    write_ptr_index = (write + n) % uint32_t(ring.size());
  }
  // InitializeRingBuffer with fix 274; `peek` runs a worker turn while the ring is cleared.
  void Initialize(uint32_t size, bool peek) {
    rr::Reinitialize(write_ptr_index, read_ptr_index, [&] {
      if (peek) Expect(!WorkerTurn(), "the worker executed while the ring was being set up");
      ring.assign(size, 0);
      if (peek) Expect(!WorkerTurn(), "the worker executed right after the ring was cleared");
    });
  }
  // 1.0.10's InitializeRingBuffer: only the read pointer.
  void InitializeOld(uint32_t size) {
    read_ptr_index = 0;
    ring.assign(size, 0);
  }
};

void CheckModel() {
  Expect(rr::kHoldWorker == 0xBAADF00Du, "kHoldWorker is 0xBAADF00D");
  Expect(rr::WorkerWaits(5, 5) && rr::WorkerWaits(0, rr::kHoldWorker) &&
             rr::WorkerWaits(7, rr::kHoldWorker) && !rr::WorkerWaits(0, 5),
         "WorkerWaits: waits on equal pointers and on the hold, not otherwise");

  // First initialization: nothing to execute before or after; the write pointer stays 0.
  {
    Gpu gpu;
    Expect(!gpu.WorkerTurn(), "a new command processor waits");
    gpu.Initialize(64, true);
    Expect(gpu.write_ptr_index.load() == 0 && gpu.read_ptr_index == 0,
           "first initialization leaves both pointers at 0");
    Expect(!gpu.WorkerTurn() && gpu.executed == 0, "first initialization executes nothing");
    gpu.TitleWrites(10);
    Expect(gpu.WorkerTurn() && gpu.executed == 10 && gpu.executed_cleared == 0 &&
               gpu.read_ptr_index == 10,
           "after the first initialization the title's 10 dwords run");
  }

  // Initialized again while idle (read == write == 40): with fix 274 nothing of the cleared
  // ring runs, and the title's next writes from 0 run in step.
  for (bool peek : {false, true}) {
    Gpu gpu;
    gpu.Initialize(64, false);
    gpu.TitleWrites(40);
    Expect(gpu.WorkerTurn() && gpu.read_ptr_index == 40, "40 dwords run before the re-init");
    Expect(!gpu.WorkerTurn(), "the worker is idle at 40");
    const uint32_t before = gpu.executed;
    gpu.Initialize(128, peek);
    Expect(gpu.write_ptr_index.load() == 0 && gpu.read_ptr_index == 0,
           "re-init puts both pointers at 0");
    Expect(!gpu.WorkerTurn() && gpu.executed == before && gpu.executed_cleared == 0,
           "re-init while idle executes nothing of the cleared ring");
    gpu.TitleWrites(12);
    Expect(gpu.WorkerTurn() && gpu.executed == before + 12 && gpu.executed_cleared == 0 &&
               gpu.read_ptr_index == 12 && gpu.read_ptr_index == gpu.write_ptr_index.load(),
           "after the re-init the title's 12 dwords run from 0, in step");
  }

  // The old sequence: the worker executes the cleared ring from 0 up to the old write pointer.
  {
    Gpu gpu;
    gpu.Initialize(64, false);
    gpu.TitleWrites(40);
    gpu.WorkerTurn();
    gpu.InitializeOld(128);
    Expect(gpu.WorkerTurn() && gpu.executed_cleared == 40,
           "the model must see 1.0.10's bug: 40 cleared dwords executed after the old re-init");
    gpu.TitleWrites(12);  // the title writes from 40 while it believes the ring starts at 0
    Expect(gpu.write_ptr_index.load() == 52, "the old re-init leaves the title's writes at 40+");
  }
  std::puts("model: ok");
}

void CheckTree() {
  const std::string path = ".deps/xenia-canary/src/xenia/gpu/command_processor.cc";
  const std::string cp = ReadFile(path);
  Expect(!cp.empty(), "no assembled tree here (" + path + ")");
  if (cp.empty()) return;
  const size_t init = cp.find("void CommandProcessor::InitializeRingBuffer(");
  Expect(init != std::string::npos, "InitializeRingBuffer not found");
  if (init == std::string::npos) return;
  const std::string body = cp.substr(init, cp.find("\n}\n", init) - init);
  Expect(body.find("xbox360ps5::ring_reinit::Reinitialize(write_ptr_index_, read_ptr_index_") !=
             std::string::npos,
         "InitializeRingBuffer calls ring_reinit::Reinitialize(write_ptr_index_, read_ptr_index_, ...)");
  Expect(body.find("\n  read_ptr_index_ = 0;") == std::string::npos,
         "InitializeRingBuffer no longer resets read_ptr_index_ by itself");
  Expect(body.find("std::memset(") != std::string::npos &&
             body.find("primary_buffer_size_ = uint32_t(1) << (size_log2 + 3);") !=
                 std::string::npos,
         "InitializeRingBuffer still sets the ring's size and clears it");
  Expect(cp.find("#include \"xbox360ps5/ring_reinit.hpp\"") != std::string::npos,
         "command_processor.cc includes xbox360ps5/ring_reinit.hpp");
  Expect(Count(cp, "write_ptr_index == 0xBAADF00D") == 2,
         "the worker loop tests the 0xBAADF00D hold at both of its places");
  std::puts("assembled tree: ok");
}
#endif

}  // namespace

int main() {
#if !HAVE_FIX274
  if (TreeApplied("274-gpu-ring-reinit.patch")) {
    std::puts("FAIL: SOURCES.json lists fix 274 as applied, but there is no "
              "xbox360ps5/ring_reinit.hpp");
    return 1;
  }
  std::puts("skip check-gpu-ring-reinit (fix 274 left out of this tree)");
  return 0;
#else
  CheckModel();
  CheckTree();
  if (failures) {
    std::printf("FAIL: check-gpu-ring-reinit (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-gpu-ring-reinit");
  return 0;
#endif
}
