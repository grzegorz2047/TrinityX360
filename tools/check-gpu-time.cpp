// SPDX-License-Identifier: MIT
// Host check for fix 290 (xbox360ps5/gpu_time.hpp, the deferred command buffer's timestamp
// command and the marks in xenia/gpu/vulkan/vulkan_command_processor.cc).
//
// Fix 49 gives the GPU's busy time per submission; Halo: Reach's heavy spot spends about 39 ms of
// GPU work a frame and nothing says on what. With `on` in gpu-time.txt each submission's stream
// gets BOTTOM_OF_PIPE timestamps at its start, before each render pass, around each resolve and
// memexport readback copy, at the swap and at its end; the segments between them are summed per
// frame by kind and by name.
//
// Checks: (a) the words and the switch line; (b) the slots: one per submission number, skipped
// while unread, query numbers, marks past the slot dropped, the draws given to the segment they
// fall in, a resolve's name set only on its own tag, read only once complete and ready; (c) the
// aggregate: segments from consecutive marks, the clock and its valid bits, a wrap skipped, the
// totals by kind, the costliest names in order with their exact text, names past the table under
// "others", the window starting again; (d) a model frame's sum; (e) the tree.
#undef NDEBUG
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/gpu_time.hpp")
#include "xbox360ps5/gpu_time.hpp"
#endif
#if defined(XBOX360PS5_FIX290_GPU_TIME)
#define HAVE_FIX290 1
#else
#define HAVE_FIX290 0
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
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool InOrder(const std::string& text, const std::vector<std::string>& parts, size_t from = 0) {
  size_t at = from;
  for (const std::string& part : parts) {
    at = text.find(part, at);
    if (at == std::string::npos) return false;
    at += part.size();
  }
  return true;
}
std::string Body(const std::string& text, const std::string& signature) {
  const size_t start = text.find(signature);
  if (start == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", start);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

#if HAVE_FIX290
namespace gt = xbox360ps5::gpu_time;
gt::Settings P(const std::string& t) { return gt::Parse(t.data(), t.size()); }

void CheckWords() {
  const gt::Settings d = P("");
  Expect(!d.on && d.top == 10 && d.period_s == 30 && d.for_s == 600 && d.not_understood == 0, "defaults: off");
  Expect(P("on").on && P("ON").on && P("1").on && !P("on off").on && !P("on\r\n0").on, "on/off, any case, last wins");
  Expect(P("top 0").top == 1 && P("top 99").top == 32 && P("top 5").top == 5 && P("period 1").period_s == 5 &&
             P("for 0").for_s == 0 && P("for 999999").for_s == 86400,
         "numbers clamped");
  Expect(P("on fast top x # top 3\n").not_understood == 3 && P("# on\n").not_understood == 0 && !P("# on").on,
         "words not understood, comments");
  std::string from;
  Expect(gt::LoadSwitch("no-such-dir/gpu-time.txt", &from) == gt::Settings() && from == "no gpu-time.txt (off)",
         "absent: off");
  Expect(gt::SwitchLine(P("on top 5"), "x/gpu-time.txt", true) ==
             "GPU time probe (fix 290): on (GPU timestamps between render passes, resolves and readback copies; top "
             "5, lines every 30 s, off by itself after 600 s); 0 words not understood; from x/gpu-time.txt",
         "the switch line");
  Expect(Has(gt::SwitchLine(P("on"), "x", false), "; no timestamps on this queue, nothing is measured"),
         "the switch line without timestamps");
}

gt::Tag T(uint8_t kind, uint32_t key = 0, uint32_t a = 0, uint32_t b = 0) {
  gt::Tag t;
  t.kind = kind;
  t.key = key;
  t.a = a;
  t.b = b;
  return t;
}

void CheckSlots() {
  gt::Slots slots;
  uint32_t slot = 99;
  Expect(slots.Begin(130, &slot) && slot == 130 % gt::kSlots, "a submission's slot is its number modulo 64");
  Expect(slots.Mark(slot, T(gt::kStart), 0) == int64_t(slot) * gt::kMarks, "the first mark: the slot's first query");
  Expect(slots.Mark(slot, T(gt::kPass, 0x1234, 1280, 720), 3) == int64_t(slot) * gt::kMarks + 1, "the next query");
  Expect(slots.Mark(slot, T(gt::kResolve), 7) == int64_t(slot) * gt::kMarks + 2, "a resolve");
  slots.SetLastResolve(slot, 0x02690000, 221184);
  Expect(slots.Mark(slot, T(gt::kAfterResolve), 0) >= 0, "after it");
  slots.SetLastResolve(slot, 0xDEAD0000, 1);  // the last tag is not a resolve: nothing
  Expect(slots.Mark(slot, T(gt::kEnd), 2) >= 0 && slots.used(slot) == 5, "the end: 5 marks");
  Expect(!slots.Begin(130 + gt::kSlots, &slot), "the same slot while unread: skipped");
  uint32_t other = 0;
  Expect(slots.Begin(131, &other) && other == 131 % gt::kSlots, "another slot");
  slots.Mark(other, T(gt::kStart), 0);
  slots.Mark(other, T(gt::kEnd), 0);
  // Completed: 131 not complete yet; 130 not ready the first time.
  int reads = 0;
  std::vector<gt::Tag> seen;
  bool ready = false;
  auto read = [&](uint32_t first, uint32_t count, const gt::Tag* tags) {
    ++reads;
    if (!ready) return false;
    Expect(first == (130 % gt::kSlots) * gt::kMarks && count == 5, "the read: the slot's queries, the marks used");
    seen.assign(tags, tags + count);
    return true;
  };
  slots.Completed(130, read);
  Expect(reads == 1 && seen.empty(), "not ready: kept");
  ready = true;
  slots.Completed(130, read);
  Expect(reads == 2 && seen.size() == 5, "ready: read once");
  if (seen.size() == 5) {
    Expect(seen[0].draws == 3 && seen[1].draws == 7 && seen[2].draws == 0 && seen[3].draws == 2,
           "draws go to the segment they were recorded in");
    Expect(seen[1].kind == gt::kPass && seen[1].key == 0x1234 && seen[1].a == 1280 && seen[1].b == 720,
           "the pass's name");
    Expect(seen[2].kind == gt::kResolve && seen[2].key == 0x02690000 && seen[2].a == 221184,
           "the resolve's destination set on its own tag only");
    Expect(seen[3].key == 0, "not on the tag after it");
  }
  slots.Completed(130, read);
  Expect(reads == 2, "a read slot is free");
  Expect(slots.Begin(130 + gt::kSlots, &slot), "and can be used again");
  Expect(slots.TakeSkipped() == 1 && slots.TakeSkipped() == 0, "skips counted, then taken");
  // A slot full: marks past kMarks dropped, their draws still counted on the last segment.
  gt::Slots full;
  uint32_t s = 0;
  full.Begin(5, &s);
  for (uint32_t n = 0; n < gt::kMarks; ++n) full.Mark(s, T(gt::kPass, n), 1);
  Expect(full.Mark(s, T(gt::kEnd), 4) == -1 && full.Mark(s, T(gt::kEnd), 1) == -1 && full.TakeDropped() == 2,
         "past 512 marks: dropped and counted");
  // A submission with fewer than 2 marks completes without a read.
  gt::Slots one;
  one.Begin(9, &s);
  one.Mark(s, T(gt::kStart), 0);
  int one_reads = 0;
  one.Completed(9, [&](uint32_t, uint32_t, const gt::Tag*) { return ++one_reads, true; });
  Expect(one_reads == 0 && one.Begin(9 + gt::kSlots, &s), "a single mark: nothing to read, freed");
  one.Clear();
}

void CheckAggregate() {
  gt::Aggregate agg;
  agg.SetClock(10.0, 32);  // 10 ns a tick
  // Submission 1: start 0.1 ms, pass A 2 ms (40 draws), resolve 0.5 ms, after 0.2 ms, pass B 1 ms.
  const gt::Tag tags1[] = {T(gt::kStart), T(gt::kPass, 0xA, 1280, 720), T(gt::kResolve, 0x02690000, 221184),
                           T(gt::kAfterResolve), T(gt::kPass, 0xB, 640, 360), T(gt::kEnd)};
  gt::Tag t1[6];
  for (int n = 0; n < 6; ++n) t1[n] = tags1[n];
  t1[1].draws = 40;
  const uint64_t ticks1[] = {1000, 1000 + 10000, 1000 + 210000, 1000 + 260000, 1000 + 280000, 1000 + 380000};
  agg.AddSubmission(t1, ticks1, 6);
  // Submission 2: pass A again 3 ms, an export copy 0.05 ms, after 0.05, swap 0.4 ms; the clock
  // past 32 bits (masked) and a wrapped pair skipped.
  const uint64_t base = (uint64_t(1) << 32) + 5000;
  gt::Tag t2[] = {T(gt::kPass, 0xA, 1280, 720), T(gt::kExportCopy, 0x0F4396B0, 27456), T(gt::kAfterCopy),
                  T(gt::kSwap), T(gt::kEnd)};
  t2[0].draws = 60;
  const uint64_t ticks2[] = {base, base + 300000, base + 305000, base + 310000, base + 350000};
  agg.AddSubmission(t2, ticks2, 5);
  const gt::Tag t3[] = {T(gt::kPass, 0xC, 1, 1), T(gt::kEnd)};
  const uint64_t ticks3[] = {(uint64_t(1) << 32) - 10, 5};  // wraps within the valid bits: skipped
  agg.AddSubmission(t3, ticks3, 2);
  agg.OnSwap();
  agg.OnSwap();  // two frames
  agg.AddSkipped(3);
  agg.AddDropped(1);
  // Totals: passes 2 + 1 + 3 = 6 ms, resolves 0.5, after resolves 0.2, copies 0.05, after 0.05,
  // swaps 0.4, starts 0.1: 7.3 ms in 2 frames.
  Expect(std::fabs(agg.total_ns() - 7.3e6) < 1, "the sum of the segments (" + std::to_string(agg.total_ns()) + ")");
  const auto lines = agg.Lines(30.0, 3);
  Expect(lines.size() == 2, "two lines");
  const std::string want0 =
      "GPU time probe (fix 290), last 30 s: 3 submissions timed (3 skipped, 1 marks dropped, 1 segments wrapped), 2 "
      "frames, 4.3 marks a submission; measured 3.65 ms a frame; by kind, ms a frame: passes 3.00, resolves 0.25, "
      "after resolves 0.10, export copies 0.02, after copies 0.02, swaps 0.20, submission starts 0.05";
  Expect(lines.size() == 2 && lines[0] == want0, "the first line:\n  got  " + (lines.empty() ? "" : lines[0]) +
                                                     "\n  want " + want0);
  const std::string want1 =
      "GPU time probe (fix 290), costliest, by GPU time a frame: 1) pass 0000000A 1280x720: 2.50 ms a frame in 1.0 a "
      "frame (50 draws a frame), longest 3.00 ms; 2) pass 0000000B 640x360: 0.50 ms a frame in 0.5 a frame (0 draws "
      "a frame), longest 1.00 ms; 3) resolve to 02690000, 221184 bytes: 0.25 ms a frame in 0.5 a frame (0 draws a "
      "frame), longest 0.50 ms";
  Expect(lines.size() == 2 && lines[1] == want1, "the costliest:\n  got  " + (lines.size() < 2 ? "" : lines[1]) +
                                                     "\n  want " + want1);
  const auto empty = agg.Lines(30.0, 3);
  Expect(Has(empty[0], ": 0 submissions timed (0 skipped, 0 marks dropped, 0 segments wrapped), 0 frames") &&
             empty[1] == "GPU time probe (fix 290), costliest, by GPU time a frame: none",
         "the window starts again (the clock kept)");
  // Bits above the valid ones are not the clock's: masked away, not a wrap.
  gt::Aggregate masked;
  masked.SetClock(10.0, 32);
  const gt::Tag t4[] = {T(gt::kPass, 0xD, 2, 2), T(gt::kEnd)};
  const uint64_t ticks4[] = {(uint64_t(1) << 40) | 100, 200};
  masked.AddSubmission(t4, ticks4, 2);
  Expect(std::fabs(masked.total_ns() - 1000) < 1e-6, "bits above the valid ones masked: 100 ticks of 10 ns (" +
                                                       std::to_string(masked.total_ns()) + ")");
  masked.OnSwap();
  Expect(Has(masked.Lines(30.0, 1)[0], "(0 skipped, 0 marks dropped, 0 segments wrapped), 1 frames"),
         "a masked pair is not a wrap");
  // One key at two sizes is two names; the longest is the longest, not the last.
  gt::Aggregate named;
  named.SetClock(1.0, 64);
  const gt::Tag t5[] = {T(gt::kPass, 0xE, 100, 100), T(gt::kPass, 0xE, 200, 200), T(gt::kPass, 0xF, 1, 1),
                        T(gt::kEnd)};
  const uint64_t ticks5[] = {0, 1000000, 3000000, 6000000};
  named.AddSubmission(t5, ticks5, 4);
  const gt::Tag t6[] = {T(gt::kPass, 0xF, 1, 1), T(gt::kEnd)};
  const uint64_t ticks6[] = {0, 1000000};
  named.AddSubmission(t6, ticks6, 2);
  named.OnSwap();
  const std::string named_line = named.Lines(30.0, 3)[1];
  Expect(Has(named_line, "1) pass 0000000F 1x1: 4.00 ms a frame in 2.0 a frame (0 draws a frame), longest 3.00 ms; "
                         "2) pass 0000000E 200x200: 2.00 ms a frame in 1.0 a frame (0 draws a frame), longest 2.00 ms; "
                         "3) pass 0000000E 100x100: 1.00 ms"),
         "names by key and size, the longest kept: " + named_line);
  agg.AddSubmission(t1, ticks1, 6);
  agg.OnSwap();
  Expect(Has(agg.Lines(30.0, 1)[1], "1) pass 0000000A 1280x720: 2.00 ms a frame in 1.0 a frame (40 draws a frame)"),
         "the clock kept after the window");
  // More names than the table holds.
  gt::Aggregate many;
  many.SetClock(1.0, 64);
  std::vector<gt::Tag> tags;
  std::vector<uint64_t> ticks;
  for (uint32_t n = 0; n < gt::Aggregate::kMaxEntries + 10; ++n) {
    tags.push_back(T(gt::kPass, n, 1, 1));
    ticks.push_back(uint64_t(n) * 1000);
  }
  tags.push_back(T(gt::kEnd));
  ticks.push_back(uint64_t(tags.size() - 1) * 1000);
  many.AddSubmission(tags.data(), ticks.data(), uint32_t(tags.size()));
  many.OnSwap();
  const auto many_lines = many.Lines(30.0, 2);
  Expect(Has(many_lines[1], "; others (over 256 names) 0.01 ms a frame in 10.0 a frame"),
         "names past the table under others: " + many_lines[1]);
  Expect(gt::Aggregate::Name(T(gt::kExportCopy, 0x0F4396B0, 27456)) == "export copy of 0F4396B0, 27456 bytes" &&
             gt::Aggregate::Name(T(gt::kAfterResolve)) == "after resolves" &&
             gt::Aggregate::Name(T(gt::kSwap)) == "swaps",
         "the names");
}

// (d) A model frame: 5 submissions, each a run of passes and resolves of known lengths; the
// measured time is their sum and the by-kind split adds up.
void CheckModel() {
  gt::Aggregate agg;
  agg.SetClock(1.0, 64);
  double want_pass = 0, want_resolve = 0;
  for (int frame = 0; frame < 20; ++frame) {
    for (int sub = 0; sub < 5; ++sub) {
      gt::Slots slots;
      uint32_t slot = 0;
      slots.Begin(1, &slot);
      std::vector<uint64_t> ticks;
      uint64_t t = 1000;
      slots.Mark(slot, T(gt::kStart), 0);
      ticks.push_back(t);
      t += 2000;
      for (int pass = 0; pass < 6; ++pass) {
        slots.Mark(slot, T(gt::kPass, uint32_t(pass), 1280, 720), 0);
        ticks.push_back(t);
        const uint64_t len = 100000 + 10000 * uint64_t(pass);
        t += len;
        want_pass += double(len);
        if (pass % 2) {
          slots.Mark(slot, T(gt::kResolve), 25);
          ticks.push_back(t);
          t += 30000;
          want_resolve += 30000;
          slots.Mark(slot, T(gt::kAfterResolve), 0);
          ticks.push_back(t);
          t += 1000;
        }
      }
      slots.Mark(slot, T(gt::kEnd), 0);
      ticks.push_back(t);
      slots.Completed(1, [&](uint32_t, uint32_t count, const gt::Tag* tags) {
        agg.AddSubmission(tags, ticks.data(), count);
        return count == ticks.size();
      });
    }
    agg.OnSwap();
  }
  const auto lines = agg.Lines(1.0, 6);
  char want[160];
  std::snprintf(want, sizeof(want), "passes %.2f, resolves %.2f,", want_pass / 20 * 1e-6, want_resolve / 20 * 1e-6);
  Expect(Has(lines[0], "100 submissions timed (0 skipped") && Has(lines[0], want) &&
             Has(lines[1], "1) pass 00000005 1280x720: 0.75 ms a frame in 5.0 a frame (125 draws a frame)"),
         "the model frame: " + lines[0] + " / " + lines[1]);
}

void CheckTree() {
  const std::string dh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/deferred_command_buffer.h");
  const std::string dc = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/deferred_command_buffer.cc");
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(InOrder(dh, {"void CmdVkWriteTimestamp(VkPipelineStageFlagBits pipeline_stage,",
                      "WriteCommand(Command::kVkWriteTimestamp, sizeof(ArgsVkWriteTimestamp)));",
                      "kVkWriteTimestamp,  // fix 290", "struct ArgsVkWriteTimestamp {  // fix 290"}) &&
             InOrder(dc, {"case Command::kVkWriteTimestamp: {  // fix 290",
                          "reinterpret_cast<const ArgsVkWriteTimestamp*>(stream);",
                          "dfn.vkCmdWriteTimestamp(command_buffer, args.pipeline_stage,",
                          "args.query_pool, args.query);", "} break;"}),
         "the deferred stream's timestamp: writer, command, arguments, replay");
  Expect(Has(vh, "#include \"xbox360ps5/gpu_time.hpp\"  // fix 290") && Has(vh, "bool gt_on_ = false;") &&
             Has(vh, "bool gt_active_ = false;") && Has(vh, "VkQueryPool gt_pool_ = VK_NULL_HANDLE;"),
         "the header: off, no pool");
  // The stream's start and end.
  Expect(InOrder(vk, {"if (!submission_open_) {", "submission_open_ = true;", "deferred_command_buffer_.Reset();",
                      "GpuTimeBegin();  // fix 290: the slot's reset and the first mark"},
                 vk.find("bool VulkanCommandProcessor::BeginSubmission(bool is_guest_command) {")),
         "the first mark right after the stream's reset");
  const size_t end = vk.find("bool VulkanCommandProcessor::EndSubmission(bool is_swap) {");
  Expect(InOrder(vk, {"GpuTimeRefresh();  // fix 290", "EndRenderPass();", "uniform_buffer_pool_->FlushWrites();",
                      "if (XE_UNLIKELY(gt_active_)) {", "GpuTimeEnd();  // fix 290",
                      "frame_cost_submit.Mark(xbox360ps5::frame_cost::kSubmitPrepare);",
                      "const bool async_hand_off = async_submit::HandOff("},
                 end),
         "the last mark after the pass ended, before the hand-off or the replay");
  const std::string begin = Body(vk, "void VulkanCommandProcessor::GpuTimeBegin() {");
  Expect(InOrder(begin, {"gt_active_ = false;", "if (!gt_on_ || gt_pool_ == VK_NULL_HANDLE) {",
                         "GpuTimeReadCompleted();", "if (!gt_slots_.Begin(GetCurrentSubmission(), &gt_slot_)) {",
                         "deferred_command_buffer_.CmdVkResetQueryPool(gt_pool_, gt_slot_ * xbox360ps5::gpu_time::kMarks,",
                         "xbox360ps5::gpu_time::kMarks);", "gt_active_ = true;",
                         "GpuTimeMark(xbox360ps5::gpu_time::kStart, 0, 0, 0);"}),
         "the start: free slot, the reset in the stream (no pass open), then the first mark");
  const std::string mark = Body(vk, "void VulkanCommandProcessor::GpuTimeMark(uint8_t kind, uint32_t key, uint32_t a, uint32_t b) {");
  Expect(InOrder(mark, {"gt_slots_.Mark(gt_slot_, tag, gt_draws_);", "gt_draws_ = 0;", "if (query >= 0) {",
                        "deferred_command_buffer_.CmdVkWriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gt_pool_,"}),
         "a mark: BOTTOM_OF_PIPE into the stream");
  const std::string read = Body(vk, "void VulkanCommandProcessor::GpuTimeReadCompleted() {");
  Expect(InOrder(read, {"gt_slots_.Completed(GetCompletedSubmission(),", "dfn.vkGetQueryPoolResults(",
                        "sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);", "gt_aggregate_.AddSubmission(tags, ticks, count);",
                        "return result != VK_NOT_READY;"}) &&
             !Has(read, "VK_QUERY_RESULT_WAIT_BIT"),
         "the read: completed submissions only, never waiting");
  // The marks.
  const size_t pass = vk.find("void VulkanCommandProcessor::SubmitBarriersAndEnterRenderTargetCacheRenderPass(");
  Expect(InOrder(vk, {"EndRenderPass();", "if (XE_UNLIKELY(gt_active_)) {  // fix 290: the pass's segment starts",
                      "GpuTimeMark(xbox360ps5::gpu_time::kPass, framebuffer->render_pass_key.key,",
                      "framebuffer->host_extent.width, framebuffer->host_extent.height);",
                      "current_render_pass_ = render_pass;", "deferred_command_buffer_.CmdVkBeginRenderPass("},
                 pass),
         "a pass's mark before it begins");
  const size_t copy = vk.find("bool VulkanCommandProcessor::IssueCopy() {");
  Expect(InOrder(vk, {"GpuTimeMark(xbox360ps5::gpu_time::kResolve, 0, 0, 0);  // fix 290",
                      "if (!render_target_cache_->Resolve(*memory_, *shared_memory_, *texture_cache_,",
                      "gt_slots_.SetLastResolve(gt_slot_, written_address, written_length);",
                      "GpuTimeMark(xbox360ps5::gpu_time::kAfterResolve, 0, 0, 0);"},
                 copy),
         "a resolve between its marks, named after");
  Expect(InOrder(vk, {"GpuTimeMark(xbox360ps5::gpu_time::kExportCopy,", "// Copy each memexport range to the readback buffer.",
                      "deferred_command_buffer_.CmdVkCopyBuffer(", "SubmitBarriers(true);",
                      "GpuTimeMark(xbox360ps5::gpu_time::kAfterCopy, 0, 0, 0);  // fix 290",
                      "// Wait for GPU to finish (SYNCHRONIZATION STALL)"}),
         "a readback copy between its marks, before the wait");
  Expect(InOrder(vk, {"if (!BeginSubmission(true)) {\n    return;\n  }",
                      "GpuTimeMark(xbox360ps5::gpu_time::kSwap, 0, 0, 0);  // fix 290"},
                 vk.find("void VulkanCommandProcessor::IssueSwap(")),
         "the swap's mark");
  Expect(InOrder(vk, {"++gt_draws_;  // fix 290: the draws in the segment", "async_submit::ChunkDue("},
                 vk.find("bool VulkanCommandProcessor::IssueDraw(")) &&
             InOrder(vk, {"closed_frame_submissions_[(frame_current_++) % kMaxFramesInFlight] =",
                          "gt_aggregate_.OnSwap();  // fix 290: a frame"}),
         "draws and frames counted");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::GpuTimeRefresh() {");
  Expect(InOrder(refresh, {"now - gt_checked_ < std::chrono::seconds(1)",
                           "gt::LoadSwitch(XBOX360PS5_DATA_ROOT \"/gpu-time.txt\", &from);",
                           "pool_info.queryType = VK_QUERY_TYPE_TIMESTAMP;",
                           "pool_info.queryCount = gt::kSlots * gt::kMarks;", "gt::SwitchLine(",
                           "gt_aggregate_.SetClock(gt_ns_per_tick_, gt_valid_bits_);",
                           "gt_on_ = gt_settings_.on && gt_pool_ != VK_NULL_HANDLE;",
                           "gt_aggregate_.AddSkipped(gt_slots_.TakeSkipped());",
                           "gt_aggregate_.Lines(window, gt_settings_.top)"}),
         "the refresh: the pool made when first on, the lines every period");
  Expect(InOrder(vk, {"gt_ns_per_tick_ = period;  // fix 290", "gt_valid_bits_ = valid_bits;",
                      "frame_cost_gpu_busy_.SetPeriod(period, valid_bits);"}) &&
             InOrder(vk, {"if (gt_pool_ != VK_NULL_HANDLE) {  // fix 290", "vkDestroyQueryPool(GetVulkanDevice()->device(), gt_pool_,"}),
         "fix 49's clock taken; the pool destroyed with fix 49's");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX290
  CheckWords();
  CheckSlots();
  CheckAggregate();
  CheckModel();
  CheckTree();
  if (failures) {
    std::printf("check-gpu-time: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: GPU time probe (fix 290)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("290-gpu-time-probe") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 290 but gpu_time.hpp is missing\n");
    return 1;
  }
  std::printf("skipped: fix 290 not in this tree\n");
  return 0;
#endif
}
