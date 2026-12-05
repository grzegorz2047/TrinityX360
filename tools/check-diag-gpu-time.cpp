// SPDX-License-Identifier: MIT
// Fix 273d: the `gpu-time` probe (xbox360ps5/gpu_time.hpp, its timestamps recorded into the
// deferred command buffer, the hooks in vulkan_command_processor.cc, vulkan_shared_memory.cc and
// vulkan_texture_cache.cc).
//  (a) the Recorder: a slot's first query, a timestamp only when what the GPU does changes, the
//      budget (the last query kept for the end, the rest "truncated"), a slot reused only once its
//      submission has completed (oldest first), no free slot = skipped, a submission that never
//      ended forgotten, the serial a scope checks;
//  (b) the Window: each interval to the category open before it, pass keys, the valid bits'
//      wrap-around, a bad interval drops the submission, a truncated submission's rest is
//      "other", frames counted once, the line word for word, then a new window;
//  (c) the probe's bytes left out of fix 134's chunk size keep every submission's end where it
//      is without the probe (async_submit::ChunkDue);
//  (d) diag.txt: `gpu-time on` samples 1 frame in 8 by default, `sample N` changes it; Intrusive,
//      off 600 s after the file's time;
//  (e) the tree: the deferred command buffer records the timestamps and counts their bytes (reset,
//      swap with the worker's buffer, replay); the chunk test without them; a sampled
//      submission's reset and first timestamp right after the stream's reset, its last one before
//      the hand-off to the worker or the inline replay; the frame's close reads, reports and
//      samples; results read without waiting; the pool destroyed after the worker stopped and
//      the queue drained; the category hooks; the probe never touches gpu_diag::enabled.
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273d, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <sys/stat.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/gpu_time.hpp")
#include "xbox360ps5/diag_switch.hpp"
#include "xbox360ps5/gpu_time.hpp"
#include "xenia/gpu/vulkan/async_submit.h"
#define HAVE_FIX273D 1
#else
#define HAVE_FIX273D 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      std::printf("  (not found in order: \"%s\")\n", p.c_str());
      return false;
    }
    at = next + p.size();
  }
  return true;
}
std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
// A member function defined in its class (indented by two).
std::string Member(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n  }\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}

#if HAVE_FIX273D
namespace gt = xbox360ps5::gpu_time;
namespace diag = xbox360ps5::diag;
namespace fs = std::filesystem;

void CheckRecorder() {
  gt::Recorder r;
  Expect(!r.recording() && r.Mark(gt::kPass, 1) == -1 && r.End(5) == -1, "(a) nothing while not recording");
  const uint64_t serial = r.serial();
  const int first = r.Begin(1);
  Expect(first == 0 && r.recording() && r.serial() == serial + 1 && r.open() == gt::kOther,
         "(a) the first slot's first query; it opens with 'other'");
  Expect(r.Mark(gt::kOther, 0) == -1, "(a) the same category and key: no timestamp");
  Expect(r.Mark(gt::kPass, 7) == 1 && r.Mark(gt::kPass, 7) == -1 && r.Mark(gt::kPass, 8) == 2,
         "(a) a new pass key is a new timestamp");
  Expect(r.open() == gt::kPass && r.open_mark().key == 8, "(a) the open category and key");
  Expect(r.End(10) == 3 && !r.recording() && r.pending() == 1, "(a) the end's query; the slot waits");
  // Slots: one per submission until each has completed and was read.
  for (uint32_t i = 1; i < gt::kSlots; ++i) {
    const int q = r.Begin(1);
    Expect(q == int(i * gt::kBudget), "(a) the next free slot");
    r.End(10 + i);
  }
  Expect(r.Begin(2) == -1 && !r.recording(), "(a) no free slot: skipped");
  std::vector<uint64_t> read;
  r.Completed(12, [&](uint32_t q, const gt::Slot& s) {
    read.push_back(s.submission);
    Expect(q == (s.submission - 10) * gt::kBudget, "(a) the slot's first query is passed");
  });
  Expect(read == std::vector<uint64_t>({10, 11, 12}) && r.pending() == gt::kSlots - 3,
         "(a) completed slots oldest first, then free");
  Expect(r.Begin(3) == 0, "(a) a read slot is used again");
  // A submission that never ended (device lost) is forgotten at the next Begin.
  Expect(r.Begin(3) == 0, "(a) a slot left recording is forgotten");
  r.End(40);
  // Budget: the last query is kept for the end.
  gt::Recorder b;
  b.Begin(1);
  int last = 0, writes = 0;
  for (int i = 0; i < 400; ++i) {
    const int q = b.Mark(i % 2 ? gt::kPass : gt::kResolve, 0);
    if (q >= 0) {
      last = q;
      ++writes;
    }
  }
  Expect(writes == int(gt::kBudget) - 2 && last == int(gt::kBudget) - 2,
         "(a) marks until one query is left (" + std::to_string(writes) + ")");
  const int end = b.End(50);
  Expect(end == int(gt::kBudget) - 1, "(a) the end gets the last query");
  b.Completed(50, [&](uint32_t, const gt::Slot& s) {
    Expect(s.truncated && s.used == gt::kBudget, "(a) the submission is truncated");
  });
  b.Reset();
  Expect(b.pending() == 0 && !b.recording(), "(a) Reset forgets everything");
}

// marks[i]: what timestamp i opened; the last one stands for the end (its category is unused).
gt::Slot MakeSlot(uint64_t frame, const std::vector<gt::Mark>& marks, bool truncated = false) {
  gt::Slot s;
  s.frame = frame;
  s.used = uint32_t(marks.size());
  s.truncated = truncated;
  for (size_t i = 0; i < marks.size(); ++i) s.marks[i] = marks[i];
  return s;
}

void CheckWindow() {
  const uint64_t key1 = gt::PassKey(0xABCD, 1280, 720), key2 = gt::PassKey(0x1234, 640, 360);
  gt::Window w;
  // ticks of 1 us: other 1.0 ms, pass key1 2.0, resolve 0.5, pass key2 1.0; the end mark unused.
  const gt::Slot s = MakeSlot(7, {{gt::kOther, 0}, {gt::kPass, key1}, {gt::kResolve, 0}, {gt::kPass, key2}, {gt::kOther, 0}});
  const uint64_t ticks[] = {0, 1000, 3000, 3500, 4500};
  w.Add(s, ticks, gt::Mask(64), 1000.0);
  w.Skipped();
  const std::string line = w.Line(30.0, 8);
  const std::string want =
      "Diag gpu-time over 30.0 s, 1 frames sampled 1 in 8 (1 submissions): GPU 4.5 ms/frame = pass 3.0 "
      "(key 0000ABCD 1280x720: 2.0, key 00001234 640x360: 1.0), resolve 0.5, memexport-draws 0.0, "
      "memexport-readback 0.0, upload 0.0, texture-load 0.0, swap 0.0, other 1.0; 0 truncated, 1 skipped, "
      "0 dropped";
  Expect(line == want, "(b) the line:\n  " + line);
  Expect(w.Line(30.0, 8) ==
             "Diag gpu-time over 30.0 s, 0 frames sampled 1 in 8 (0 submissions): no sampled frame read; "
             "0 truncated, 0 skipped, 0 dropped",
         "(b) a new window after the line");
  // Two submissions of one frame are one frame; the valid bits wrap.
  const uint64_t mask = gt::Mask(36);
  const gt::Slot a = MakeSlot(9, {{gt::kOther, 0}, {gt::kSwap, 0}, {gt::kOther, 0}});
  const uint64_t wrap[] = {mask - 999, 0, 1000};  // 1000 ticks across the wrap, then 1000
  w.Add(a, wrap, mask, 1000.0);
  w.Add(a, wrap, mask, 1000.0);
  std::string two = w.Line(10.0, 1);
  Expect(Has(two, "1 frames sampled 1 in 1 (2 submissions): GPU 4.0 ms/frame = pass 0.0, ") &&
             Has(two, "swap 2.0, other 2.0;"),
         "(b) one frame of two submissions; a wrapped tick:\n  " + two);
  // A bad interval drops the submission.
  const uint64_t bad[] = {0, 5000000000ull, 5000000001ull};
  w.Add(a, bad, gt::Mask(64), 1.0);
  w.Dropped();
  two = w.Line(10.0, 8);
  Expect(Has(two, "0 frames") && Has(two, "0 truncated, 0 skipped, 2 dropped"), "(b) bad intervals are dropped:\n  " + two);
  // A truncated submission's last interval is "other".
  const gt::Slot t = MakeSlot(3, {{gt::kOther, 0}, {gt::kResolve, 0}, {gt::kPass, 1}, {gt::kOther, 0}}, true);
  const uint64_t tt[] = {0, 1000, 2000, 5000};
  w.Add(t, tt, gt::Mask(64), 1000.0);
  two = w.Line(10.0, 8);
  Expect(Has(two, "pass 0.0, resolve 1.0,") && Has(two, "other 4.0; 1 truncated"), "(b) a truncated rest is other:\n  " + two);
  // More than 8 pass keys: the rest is counted.
  std::vector<gt::Mark> many = {{gt::kOther, 0}};
  std::vector<uint64_t> mt = {0};
  for (uint32_t k = 0; k < 10; ++k) {
    many.push_back({gt::kPass, gt::PassKey(k, 64, 64)});
    mt.push_back(mt.back() + 1000 * (k + 1));
  }
  many.push_back({gt::kOther, 0});
  mt.push_back(mt.back() + 1000);
  w.Add(MakeSlot(1, many), mt.data(), gt::Mask(64), 1000.0);
  two = w.Line(10.0, 8);
  Expect(Has(two, "(key 00000008 64x64: 10.0, ") && Has(two, ", 2 more), resolve"), "(b) the top 8 keys:\n  " + two);
}

void CheckChunks() {
  namespace as = xe::gpu::async_submit;
  // One submission's draws with and without the probe's commands: the chunk ends before the same draw.
  for (const uint32_t chunk_kib : {64u, 256u}) {
    size_t plain = 0, stream = 0, probe = 0;
    int plain_end = -1, probe_end = -1;
    stream += 48;  // the probe's reset and first timestamp
    probe += 48;
    for (int draw = 0; draw < 100000 && (plain_end < 0 || probe_end < 0); ++draw) {
      if (plain_end < 0 && as::ChunkDue(as::kWorker, plain, chunk_kib)) plain_end = draw;
      if (probe_end < 0 && as::ChunkDue(as::kWorker, stream - probe, chunk_kib)) probe_end = draw;
      const size_t bytes = 200 + size_t(draw % 7) * 64;
      plain += bytes;
      stream += bytes;
      if (draw % 3 == 0) {  // a timestamp at a pass change
        stream += 32;
        probe += 32;
      }
    }
    Expect(plain_end > 0 && plain_end == probe_end,
           "(c) the chunk ends before the same draw with the probe (" + std::to_string(plain_end) + ", " +
               std::to_string(probe_end) + ")");
    Expect(!as::ChunkDue(as::kWorker, stream - probe, chunk_kib) || as::ChunkDue(as::kWorker, plain, chunk_kib),
           "(c) never earlier than without the probe");
  }
}

fs::path root;
diag::Clock clock_now;
std::vector<std::string> logged;
void Sink(const char* line) { logged.push_back(line); }
void Start(const std::string& text) {
  diag::testing::Reset();
  logged.clear();
  diag::SetSink(&Sink);
  std::error_code e;
  fs::remove_all(root, e);
  fs::create_directories(root);
  clock_now.mono_ns = 1000000000ull;
  clock_now.wall_s = int64_t(::time(nullptr));
  {
    std::ofstream out(root / "diag.txt", std::ios::binary | std::ios::trunc);
    out << text;
  }
  diag::Load(root.string().c_str(), "", clock_now);
}
bool Logged(const std::string& part) {
  for (const std::string& l : logged)
    if (Has(l, part)) return true;
  return false;
}

void CheckDiag() {
  const diag::Info& info = diag::kProbes[size_t(diag::Id::kGpuTime)];
  Expect(std::string(info.name) == "gpu-time" && std::string(info.fix) == "273d" &&
             info.kind == diag::Kind::kIntrusive && info.for_s == 600 && info.sample == 8 &&
             info.period_s == 30,
         "(d) gpu-time: Intrusive, 30 s windows, off 600 s after the file's time, 1 frame in 8");
  for (size_t i = 0; i < size_t(diag::Id::kCount); ++i) {
    if (i != size_t(diag::Id::kGpuTime)) Expect(diag::kProbes[i].sample == 1, "(d) other probes sample 1 in 1");
  }
  Start("gpu-time on\n");
  Expect(diag::Enabled(diag::Id::kGpuTime) &&
             diag::state[size_t(diag::Id::kGpuTime)].sample.load() == 8,
         "(d) `gpu-time on`: 1 frame in 8");
  Expect(Logged("gpu-time on (") && !Logged("gpu-time on sample 8"), "(d) the default is not repeated in the table");
  uint32_t counter = 0, sampled = 0;
  for (int frame = 0; frame < 80; ++frame) sampled += diag::OneIn(diag::Id::kGpuTime, counter) ? 1 : 0;
  Expect(sampled == 10, "(d) 10 of 80 frames sampled (" + std::to_string(sampled) + ")");
  Start("gpu-time on sample 2\n");
  Expect(diag::state[size_t(diag::Id::kGpuTime)].sample.load() == 2 && Logged("gpu-time on sample 2"),
         "(d) `sample 2` changes it");
  Start("thread-census on\n");
  Expect(!diag::Enabled(diag::Id::kGpuTime) && diag::state[size_t(diag::Id::kThreadCensus)].sample.load() == 1,
         "(d) off unless named; other probes keep 1");
}

void CheckTree() {
  const std::string dir = ".deps/xenia-canary/src/xenia/gpu/vulkan/";
  const std::string dh = ReadText(dir + "deferred_command_buffer.h");
  const std::string dc = ReadText(dir + "deferred_command_buffer.cc");
  const std::string vk = ReadText(dir + "vulkan_command_processor.cc");
  const std::string vh = ReadText(dir + "vulkan_command_processor.h");
  const std::string sm = ReadText(dir + "vulkan_shared_memory.cc");
  const std::string tc = ReadText(dir + "vulkan_texture_cache.cc");
  Expect(!dh.empty() && !dc.empty() && !vk.empty() && !vh.empty() && !sm.empty() && !tc.empty(),
         "(e) the assembled tree's files");
  // The deferred command buffer.
  Expect(Has(dh, "size_t probe_bytes() const { return probe_bytes_; }") &&
             InOrder(Member(dh, "  void CmdVkWriteTimestamp("),
                     {"const size_t before = stream_bytes();", "Command::kVkWriteTimestamp",
                      "probe_bytes_ += stream_bytes() - before;"}) &&
             InOrder(Member(dh, "  void CmdVkResetQueryPool("),
                     {"bool probe = false", "if (probe) probe_bytes_ += stream_bytes() - before;"}),
         "(e) the timestamps and the probe's reset are counted");
  Expect(InOrder(dh, {"void SwapContents(DeferredCommandBuffer& other) {", "command_stream_.swap(other.command_stream_);",
                      "std::swap(probe_bytes_, other.probe_bytes_);", "}"}) &&
             InOrder(dc, {"void DeferredCommandBuffer::Reset() {", "command_stream_.clear();", "probe_bytes_ = 0;"}) &&
             InOrder(dc, {"case Command::kVkWriteTimestamp: {", "dfn.vkCmdWriteTimestamp(command_buffer, args.pipeline_stage,",
                          "args.query_pool, args.query);"}),
         "(e) the count goes with the commands to the worker, starts over at a reset; Execute replays them");
  Expect(Has(vk, "async_submit::ChunkDue(async_settings_.mode,\n"
                 "                             deferred_command_buffer_.stream_bytes() -\n"
                 "                                 deferred_command_buffer_.probe_bytes(),"),
         "(e) fix 134's chunk size without the probe's bytes");
  // A submission.
  const std::string begin = Body(vk, "bool VulkanCommandProcessor::BeginSubmission(bool is_guest_command) {");
  Expect(InOrder(begin, {"if (!submission_open_) {", "submission_open_ = true;", "deferred_command_buffer_.Reset();",
                         "GpuTimeBegin();"}),
         "(e) the probe's first commands right after the stream's reset");
  const std::string gbegin = Body(vk, "void VulkanCommandProcessor::GpuTimeBegin() {");
  Expect(InOrder(gbegin, {"if (!gpu_time_frame_) {", "return;", "GpuTimeRead();", "gpu_time_recorder_.Begin(",
                          "gpu_time_window_.Skipped();",
                          "deferred_command_buffer_.CmdVkResetQueryPool(gpu_time_pool_, uint32_t(first),",
                          "xbox360ps5::gpu_time::kBudget, true);",
                          "deferred_command_buffer_.CmdVkWriteTimestamp(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,"}),
         "(e) a sampled submission: the slot's reset and first timestamp, recorded");
  const std::string end = Body(vk, "bool VulkanCommandProcessor::EndSubmission(bool is_swap) {");
  Expect(InOrder(end, {"if (is_closing_frame) {", "primitive_processor_->EndFrame();", "GpuTimeFrame();",
                       "EndRenderPass();", "SubmitBarriers(true);", "GpuTimeEnd();",
                       "const bool async_hand_off = async_submit::HandOff(", "if (!HandOffSubmission()) {",
                       "deferred_command_buffer_.Execute(command_buffer.buffer);"}),
         "(e) the last timestamp before the hand-off to the worker and before the inline replay");
  Expect(InOrder(Body(vk, "bool VulkanCommandProcessor::HandOffSubmission() {"),
                 {"job.commands->SwapContents(deferred_command_buffer_);"}),
         "(e) the worker takes the stream with the probe's commands");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::GpuTimeEnd() {"),
                 {"gpu_time_recorder_.End(GetCurrentSubmission());",
                  "deferred_command_buffer_.CmdVkWriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,"}),
         "(e) the slot waits for this submission");
  const std::string frame = Body(vk, "void VulkanCommandProcessor::GpuTimeFrame() {");
  Expect(InOrder(frame, {"if (!diag::Enabled(diag::Id::kGpuTime)) {", "gpu_time_recorder_.Reset();", "return;",
                         "GpuTimeRead();", "diag::Due(diag::Id::kGpuTime, gpu_time_due_, now_ns, &window_s)",
                         "diag::Line(diag::Id::kGpuTime,", "gpu_time_frame_ = diag::OneIn(diag::Id::kGpuTime, gpu_time_counter_) && GpuTimePool();"}),
         "(e) the frame's close: off forgets; on reads, reports once a window, samples the next frame");
  const std::string read = Body(vk, "void VulkanCommandProcessor::GpuTimeRead() {");
  Expect(InOrder(read, {"gpu_time_recorder_.Completed(GetCompletedSubmission(),", "dfn.vkGetQueryPoolResults(",
                        "VK_QUERY_RESULT_64_BIT) == VK_SUCCESS", "gpu_time_window_.Add(", "gpu_time_window_.Dropped();"}) &&
             !Has(read, "VK_QUERY_RESULT_WAIT_BIT)") && !Has(read, "Await"),
         "(e) completed submissions read without waiting");
  Expect(InOrder(Body(vk, "bool VulkanCommandProcessor::GpuTimePool() {"),
                 {"if (gpu_time_pool_tried_) {", "if (!gpu_time_valid_bits_ || gpu_time_ns_per_tick_ <= 0.0) {",
                  "pool_info.queryType = VK_QUERY_TYPE_TIMESTAMP;", "pool_info.queryCount = gt::kQueries;"}),
         "(e) the pool made once, only where the queue has timestamps");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::ShutdownContext() {"),
                 {"StopAsyncSubmit();", "AwaitAllQueueOperationsCompletion();", "if (gpu_time_pool_ != VK_NULL_HANDLE) {",
                  "vkDestroyQueryPool(", "gpu_time_pool_ = VK_NULL_HANDLE;", "gpu_time_recorder_.Reset();"}),
         "(e) the pool goes after the worker stopped and the queue drained");
  // The categories.
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::IssueSwap("),
                 {"if (!BeginSubmission(true)) {", "GpuTimeMark(xbox360ps5::gpu_time::kSwap);"}),
         "(e) the swap");
  Expect(InOrder(Body(vk, "void VulkanCommandProcessor::SubmitBarriersAndEnterRenderTargetCacheRenderPass("),
                 {"deferred_command_buffer_.CmdVkBeginRenderPass(", "if (gpu_time_recorder_.recording()) {",
                  "gpu_time_pass_key_ = xbox360ps5::gpu_time::PassKey(framebuffer->render_pass_key.key,",
                  "GpuTimeWrite(xbox360ps5::gpu_time::kPass, gpu_time_pass_key_);"}) &&
             InOrder(Body(vk, "void VulkanCommandProcessor::EndRenderPass() {"),
                     {"deferred_command_buffer_.CmdVkEndRenderPass();", "gpu_time_recorder_.open();",
                      "GpuTimeWrite(xbox360ps5::gpu_time::kOther, 0);"}),
         "(e) a pass by its key, and its end");
  Expect(InOrder(vk, {"render_target_cache_->last_update_framebuffer());",
                      "GpuTimeMark(memexport_ranges_.empty() ? xbox360ps5::gpu_time::kPass",
                      ": xbox360ps5::gpu_time::kMemexportDraws,", "gpu_time_pass_key_);"}) &&
             InOrder(Body(vk, "bool VulkanCommandProcessor::IssueCopy() {"),
                     {"GpuTimeScope gpu_time_resolve(*this, xbox360ps5::gpu_time::kResolve);",
                      "render_target_cache_->Resolve("}) &&
             InOrder(Body(vk, "void VulkanCommandProcessor::FlushMemexportBatch(uint32_t cause) {"),
                     {"if (BeginSubmission(true)) {",
                      "GpuTimeScope gpu_time_readback(*this, xbox360ps5::gpu_time::kMemexportReadback);",
                      "deferred_command_buffer_.CmdVkCopyBuffer(shared_memory_->buffer(),"}) &&
             InOrder(Body(sm, "bool VulkanSharedMemory::UploadRanges("),
                     {"VulkanCommandProcessor::GpuTimeScope gpu_time_upload(command_processor_,",
                      "xbox360ps5::gpu_time::kUpload);", "CmdVkCopyBuffer("}) &&
             InOrder(Body(tc, "bool VulkanTextureCache::LoadTextureDataFromResidentMemoryImpl(Texture& texture,"),
                     {"VulkanCommandProcessor::GpuTimeScope gpu_time_load(command_processor_,",
                      "xbox360ps5::gpu_time::kTextureLoad);", "command_buffer.CmdVkDispatch("}),
         "(e) memory export draws, the resolve, fix 235's readback, uploads, texture loads");
  Expect(InOrder(vh, {"void GpuTimeMark(uint8_t category, uint64_t key = 0) {",
                      "if (gpu_time_recorder_.recording()) GpuTimeWrite(category, key);", "class GpuTimeScope {",
                      "processor_.gpu_time_recorder_.serial() == serial_"}),
         "(e) a mark is one compare while nothing records; a scope puts back only in its own submission");
  for (const char* name : {"GpuTimeFrame", "GpuTimeBegin", "GpuTimeRead", "GpuTimeEnd", "GpuTimePool"}) {
    const std::string b = Body(vk, std::string("VulkanCommandProcessor::") + name + "() {");
    Expect(!b.empty() && !Has(b, "gpu_diag::enabled") && !Has(b, "memory_boost"),
           std::string("(e) ") + name + " changes no other switch");
  }
}
#endif

}  // namespace

int main() {
#if HAVE_FIX273D
  root = std::filesystem::temp_directory_path() / ("check-diag-gpu-time-" + std::to_string(::time(nullptr)));
  CheckRecorder();
  CheckWindow();
  CheckChunks();
  CheckDiag();
  std::error_code e;
  std::filesystem::remove_all(root, e);
  if (!ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc").empty()) CheckTree();
#else
  if (ReadText("SOURCES.json").find("273d-diag-gpu-time-coher") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273d, but its headers are missing\n");
    return 1;
  }
  std::printf("check-diag-gpu-time: skipped (fix 273d left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-gpu-time: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-gpu-time: all checks passed\n");
  return 0;
}
