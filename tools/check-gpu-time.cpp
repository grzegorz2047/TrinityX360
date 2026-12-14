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
//
// Fix 295 (the same header; dormant unless gpu-time.txt): (f) the words `gaps`, `draws`, `sample`, their
// switch line and the queue families' line; (g) draw groups: 512 places of their own (fix 290
// keeps its 512, the last the end's), refused ones counted apart and the rest of the submission's
// draws cut (not split), vertices on the last tag, the slot's submission, groups adding to their pass without
// a new entry, the shader pairs' exact lines (keys, top 15, 512 then "others", the export share
// and its pass, per sampled frame), a pass's end and a cut group (before a refused one) apart, a
// pass's longest with its groups; (h) the gaps: causes from waits over ends (only a wait for the
// last ended submission), recording to the next end or wait, pairs timed in either order,
// overlaps, a 32-bit wrap, untimed submissions, the ring
// matched by number, the exact lines, the window restarting with the rings kept, Clear keeping
// the clock, the frame_cost causes mapped; (i) a model of random submissions, waits and read
// orders against a direct sum; (j) the tree: every place the processor feeds them.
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
#if defined(XBOX360PS5_FIX295_GPU_GAPS)
#define HAVE_FIX295 1
#if __has_include("xbox360ps5/frame_cost.hpp")
#include "xbox360ps5/frame_cost.hpp"
#define HAVE_FRAME_COST 1
#else
#define HAVE_FRAME_COST 0
#endif
#else
#define HAVE_FIX295 0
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
#if HAVE_FIX295
  // Fix 295: fix 290's 512 places, the last the end mark's; no group cut, so nothing is cut.
  for (uint32_t n = 0; n < gt::kBaseMarks; ++n) full.Mark(s, T(gt::kPass, n), 1);
  Expect(full.used(s) == gt::kBaseMarks - 1 && full.TakeDropped() == 1 && full.Mark(s, T(gt::kEnd), 4) >= 0 &&
             full.Mark(s, T(gt::kEnd), 1) == -1 && full.TakeDropped() == 1 && full.used(s) == gt::kBaseMarks,
         "past 511 marks: dropped and counted; the end still fits");
  std::vector<gt::Tag> full_tags;
  full.Completed(5, [&](uint32_t, uint32_t count, const gt::Tag* tags) {
    full_tags.assign(tags, tags + count);
    return true;
  });
  Expect(full_tags.size() == gt::kBaseMarks && full_tags[gt::kBaseMarks - 2].draws == 5 &&
             full_tags[gt::kBaseMarks - 2].cut == 0 && full.TakeGroupsRefused() == 0,
         "the dropped marks' draws on the last segment, not cut without a refused group");
#else
  for (uint32_t n = 0; n < gt::kMarks; ++n) full.Mark(s, T(gt::kPass, n), 1);
  Expect(full.Mark(s, T(gt::kEnd), 4) == -1 && full.Mark(s, T(gt::kEnd), 1) == -1 && full.TakeDropped() == 2,
         "past 512 marks: dropped and counted");
#endif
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
  Expect(InOrder(vk,
                 HAVE_FIX295 ? std::vector<std::string>{"async_submit::ChunkDue(", "++draws_since_resolve_.reached_the_gpu;",
                                                        "++gt_draws_;  // fix 290: the draws in the segment"}
                             : std::vector<std::string>{"++gt_draws_;  // fix 290: the draws in the segment",
                                                        "async_submit::ChunkDue("},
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

#if HAVE_FIX290 && HAVE_FIX295
// ---- Fix 295 ----------------------------------------------------------------------------------
// (f) The words and the lines at the start.
void CheckWords295() {
  const gt::Settings d = P("");
  Expect(!d.gaps && !d.draws && d.sample == 60, "295 defaults: gaps and draws off, one frame in 60");
  const gt::Settings all = P("on\ngaps on\ndraws on\nsample 30\n");
  Expect(all.on && all.gaps && all.draws && all.sample == 30 && all.not_understood == 0, "295: the words");
  Expect(P("gaps 1").gaps && !P("gaps on gaps off").gaps && !P("gaps 0").gaps && P("DRAWS ON").draws &&
             P("draws 1").draws && !P("draws on draws 0").draws && !P("draws off").draws,
         "295: gaps and draws take on|off|1|0, any case, the last wins");
  Expect(P("gaps").not_understood == 1 && !P("gaps").gaps && P("gaps maybe").not_understood == 2 &&
             P("draws sample").not_understood == 2 && !P("draws sample").draws,
         "295: gaps or draws without on|off is not understood");
  Expect(!P("gaps on").on && !P("draws 1").on && P("gaps off on").on && !P("on gaps 0").gaps && P("on gaps 0").on,
         "295: the word after gaps or draws is theirs, not the probe's");
  Expect(P("sample 0").sample == 1 && P("sample 99999").sample == 3600 && P("sample 7").sample == 7 &&
             P("sample x").not_understood == 2 && P("sample x").sample == 60,
         "295: sample bounds");
  const gt::Settings a = P("on");
  gt::Settings b = a;
  b.gaps = true;
  Expect(a != b, "295: gaps is a change");
  b = a;
  b.draws = true;
  Expect(a != b, "295: draws is a change");
  b = a;
  b.sample = 7;
  Expect(a != b, "295: sample is a change");
  const std::string on_line = gt::GapsSwitchLine(P("on gaps on draws on sample 30"));
  Expect(on_line ==
             "GPU time probe (fix 295): gaps on (the GPU's idle time between submissions by what ended the "
             "earlier one, and the GPU thread's waits), draws on (GPU time by shader pair in one frame of every 30)",
         "295: the switch line: " + on_line);
  const std::string alone = gt::GapsSwitchLine(P("gaps on"));
  Expect(alone ==
             "GPU time probe (fix 295): gaps on (the GPU's idle time between submissions by what ended the "
             "earlier one, and the GPU thread's waits), draws off (GPU time by shader pair in one frame of every "
             "60); both need on",
         "295: the switch line without on: " + alone);
  Expect(Has(gt::GapsSwitchLine(P("draws on")), "draws on (") && Has(gt::GapsSwitchLine(P("draws on")), "; both need on") &&
             !Has(gt::GapsSwitchLine(P("")), "both need on") && !Has(gt::GapsSwitchLine(P("on")), "both need on"),
         "295: 'both need on' only when a word is set without on");
  std::vector<gt::QueueFamily> families(4);
  families[0].flags = 0x0F;
  families[0].count = 1;
  families[0].timestamp_bits = 64;
  families[1].flags = 0x02;
  families[1].count = 4;
  families[1].timestamp_bits = 64;
  families[2].flags = 0x1C;
  families[2].count = 2;
  families[3].flags = 0x20;  // not a flag the line names
  families[3].count = 1;
  const std::string queues = gt::QueueFamiliesLine(families, 0, 2);
  Expect(queues ==
             "GPU queues (fix 295): 4 families: 0: graphics compute transfer sparse binding, 1 queue, 64 timestamp "
             "bits; 1: compute, 4 queues, 64 timestamp bits; 2: transfer sparse binding protected, 2 queues, 0 "
             "timestamp bits; 3: no flags, 1 queue, 0 timestamp bits; used: family 0 (graphics and compute), sparse "
             "binds on family 2",
         "295: the queue families' line: " + queues);
}

gt::Tag Tail(uint32_t pass, uint32_t w = 1280, uint32_t h = 720) {
  gt::Tag t = T(gt::kPass, pass, w, h);
  t.group = gt::kGroupTail;
  return t;
}

gt::Tag G(uint32_t pass, uint32_t vs, uint32_t ps, bool exports, uint32_t draws, uint32_t vertices,
          uint32_t w = 1280, uint32_t h = 720) {
  gt::Tag t = T(gt::kPass, pass, w, h);
  t.group = uint8_t(gt::kGroupDraws | (exports ? gt::kGroupExport : 0));
  t.vs = vs;
  t.ps = ps;
  t.draws = draws;
  t.vertices = vertices;
  return t;
}

// (g) Draw groups in the slots and the aggregate.
void CheckGroups() {
  Expect(gt::FoldHash(0x1122334455667788ull) == (0x55667788u ^ 0x11223344u) && gt::FoldHash(0) == 0,
         "295: a hash folded to 32 bits");
  gt::Slots slots;
  uint32_t slot = 0;
  slots.AddVertices(0, 9);  // nothing marked yet: nothing
  Expect(slots.Begin(3, &slot) && slots.submission(slot) == 3, "295: the slot's submission");
  slots.AddVertices(slot, 7);  // no tag yet: nothing
  slots.Mark(slot, T(gt::kStart), 0);
  slots.AddVertices(slot, 5);
  slots.AddVertices(slot, 2);
  const gt::Tag group = G(0x18, 1, 2, false, 0, 0);
  bool groups_fit = true;
  for (uint32_t n = 0; n < gt::kGroupMarks; ++n) groups_fit &= slots.Mark(slot, group, 1) >= 0;
  Expect(groups_fit && gt::kBaseMarks == 512 && gt::kGroupMarks == 512 && gt::kMarks == 1024 &&
             slots.used(slot) == 1 + gt::kGroupMarks && slots.TakeGroupsRefused() == 0,
         "295: 512 group marks, apart from fix 290's 512");
  Expect(slots.Mark(slot, group, 2) == -1 && slots.Mark(slot, Tail(0x18), 3) == -1 &&
             slots.used(slot) == 1 + gt::kGroupMarks,
         "295: a group and a pass end past them refused");
  Expect(slots.Mark(slot, T(gt::kPass, 0x20, 640, 360), 0) >= 0, "295: a pass still fits after the groups' cut");
  bool others_fit = true;  // fix 290's places all left: start, pass, then 509 more, the last the end's
  for (uint32_t n = 2; n + 1 < gt::kBaseMarks; ++n) others_fit &= slots.Mark(slot, T(gt::kResolve), 0) >= 0;
  Expect(others_fit && slots.used(slot) == gt::kMarks - 1, "295: group marks never take fix 290's places");
  Expect(slots.Mark(slot, T(gt::kResolve), 4) == -1, "295: fix 290's marks stop one short of the end");
  Expect(slots.Mark(slot, T(gt::kEnd), 0) >= 0 && slots.used(slot) == gt::kMarks, "295: the end always fits");
  Expect(slots.Mark(slot, T(gt::kEnd), 0) == -1, "295: past the end, nothing");
  const uint64_t dropped = slots.TakeDropped(), refused = slots.TakeGroupsRefused();
  Expect(dropped == 2 && refused == 2,
         "295: refused groups counted apart from fix 290's dropped marks (" + std::to_string(dropped) + ", " +
             std::to_string(refused) + ")");
  std::vector<gt::Tag> seen;
  slots.Completed(3, [&](uint32_t, uint32_t count, const gt::Tag* tags) {
    seen.assign(tags, tags + count);
    return true;
  });
  const uint32_t last_group = gt::kGroupMarks;
  Expect(seen.size() == gt::kMarks && seen[0].vertices == 7 && seen[0].cut == 0 && seen[1].group == gt::kGroupDraws &&
             seen[1].vs == 1 && seen[1].ps == 2 && seen[1].draws == 1 && seen[last_group].draws == 5 &&
             seen[last_group].group == gt::kGroupDraws && seen[last_group].cut == 1 && seen[last_group - 1].cut == 0 &&
             seen[last_group + 1].kind == gt::kPass && seen[last_group + 1].group == 0 &&
             seen[last_group + 1].cut == 1 && seen[last_group + 2].kind == gt::kResolve &&
             seen[last_group + 2].cut == 0 && seen[gt::kMarks - 3].cut == 0 && seen[gt::kMarks - 2].kind == gt::kResolve &&
             seen[gt::kMarks - 2].cut == 1 && seen[gt::kMarks - 2].draws == 4 && seen.back().kind == gt::kEnd,
         "295: vertices on the last tag; the refused marks' draws and the cut on the segment open, later passes "
         "cut, and the segment a dropped mark's draws go to after the cut");
  Expect(slots.submission(slot) == 0, "295: a read slot holds no submission");
  uint32_t again = 0;  // the same slot, a new submission: not cut
  Expect(slots.Begin(3 + gt::kSlots, &again) && again == slot, "295: the slot again");
  slots.Mark(again, T(gt::kStart), 0);
  slots.Mark(again, T(gt::kPass, 0x18, 1280, 720), 0);
  Expect(slots.Mark(again, group, 0) >= 0, "295: a new submission's group marks start again");
  slots.Mark(again, T(gt::kEnd), 0);
  seen.clear();
  slots.Completed(3 + gt::kSlots, [&](uint32_t, uint32_t count, const gt::Tag* tags) {
    seen.assign(tags, tags + count);
    return true;
  });
  Expect(seen.size() == 4 && seen[1].kind == gt::kPass && seen[1].cut == 0 && seen[2].cut == 0 &&
             slots.TakeGroupsRefused() == 0,
         "295: a new submission's passes are not cut");

  // A sampled frame: pass 18 with two pairs (one exporting), pass 20 with one.
  gt::Aggregate agg;
  agg.SetClock(1000.0, 64);  // 1 us a tick
  const gt::Tag tags[] = {T(gt::kStart),
                          T(gt::kPass, 0x18, 1280, 720),
                          G(0x18, 0xA1, 0xB1, false, 10, 3000),
                          G(0x18, 0xA2, 0, true, 4, 400),
                          G(0x18, 0xA1, 0xB1, false, 6, 600),
                          Tail(0x18),
                          T(gt::kPass, 0x20, 640, 360),
                          G(0x20, 0xA1, 0xB1, false, 2, 6, 640, 360),
                          T(gt::kEnd)};
  const uint64_t ticks[] = {0, 100, 1100, 4100, 6100, 7100, 7600, 8100, 8600};
  agg.AddSubmission(tags, ticks, 9);
  agg.OnSwap();
  agg.OnSampledFrame();
  const auto lines = agg.Lines(30.0, 2);
  Expect(lines.size() == 4, "295: four lines with a sampled frame (" + std::to_string(lines.size()) + ")");
  if (lines.size() == 4) {
    Expect(Has(lines[0], "1 frames, 9.0 marks a submission; measured 8.60 ms a frame; by kind, ms a frame: passes 8.50,"),
           "295: groups are pass time: " + lines[0]);
    Expect(lines[1] ==
               "GPU time probe (fix 290), costliest, by GPU time a frame: 1) pass 00000018 1280x720: 7.50 ms a frame "
               "in 1.0 a frame (20 draws a frame), longest 7.50 ms; 2) pass 00000020 640x360: 1.00 ms a frame in 1.0 "
               "a frame (2 draws a frame), longest 1.00 ms",
           "295: a pass's entry holds its groups and its end, counted once, the longest with them: " + lines[1]);
    const std::string want2 =
        "GPU time probe (fix 295, draws), last 30 s: 1 frames sampled; draw groups 6.50 ms a frame in 4.0 groups a "
        "frame (22 draws, 4006 vertices a frame); exporting draws 4 a frame, 2.00 ms a frame (31% of the groups' "
        "time), most in pass 00000018 (2.00 ms a frame); pass ends and the work between passes 0.50 ms a frame "
        "(1.0 a frame); not split (a submission's group marks ran out) 0.00 ms a frame in 0.0 segments (0 draws), 0 "
        "group marks refused";
    Expect(lines[2] == want2, "295: the groups' line:\n  got  " + lines[2] + "\n  want " + want2);
    const std::string want3 =
        "GPU time probe (fix 295, draws), costliest shader pairs a sampled frame: 1) VS 000000A1 PS 000000B1 in "
        "pass 00000018: 4.00 ms a frame in 2.0 groups, 16 draws, 3600 vertices; 2) VS 000000A2 PS none exporting "
        "in pass 00000018: 2.00 ms a frame in 1.0 groups, 4 draws, 400 vertices; 3) VS 000000A1 PS 000000B1 in "
        "pass 00000020: 0.50 ms a frame in 1.0 groups, 2 draws, 6 vertices";
    Expect(lines[3] == want3, "295: the pairs' line:\n  got  " + lines[3] + "\n  want " + want3);
  }
  Expect(agg.Lines(30.0, 2).size() == 2, "295: the window starts again without the pairs");
  // Per sampled frame, not per frame; the export pass is the one with the most exporting time.
  agg.AddSubmission(tags, ticks, 9);
  agg.AddSubmission(tags, ticks, 9);
  const gt::Tag more[] = {G(0x30, 0xA2, 0, true, 2, 2), T(gt::kEnd)};
  const uint64_t more_ticks[] = {0, 5000};
  agg.AddSubmission(more, more_ticks, 2);
  for (int n = 0; n < 4; ++n) agg.OnSwap();
  agg.OnSampledFrame();
  agg.OnSampledFrame();
  const auto twice = agg.Lines(30.0, 2);
  Expect(twice.size() == 4 && Has(twice[2], ": 2 frames sampled; draw groups 9.00 ms a frame in 4.5 groups a frame "
                                            "(23 draws, 4007 vertices a frame); exporting draws 5 a frame, 4.50 ms "
                                            "a frame (50% of the groups' time), most in pass 00000030 (2.50 ms a frame)"),
         "295: per sampled frame; the export pass: " + (twice.size() == 4 ? twice[2] : std::string()));
  // Each of vs, ps, pass and exporting makes its own pair.
  gt::Aggregate keys;
  keys.SetClock(1.0, 64);
  const gt::Tag key_tags[] = {G(1, 1, 1, false, 1, 1), G(1, 2, 1, false, 1, 1), G(1, 1, 2, false, 1, 1),
                              G(2, 1, 1, false, 1, 1), G(1, 1, 1, true, 1, 1),  G(1, 1, 1, false, 1, 1),
                              T(gt::kEnd)};
  const uint64_t key_ticks[] = {0, 6000000, 11000000, 15000000, 18000000, 20000000, 21000000};
  keys.AddSubmission(key_tags, key_ticks, 7);
  keys.OnSampledFrame();
  const auto key_lines = keys.Lines(30.0, 2);
  Expect(key_lines.size() == 4 &&
             Has(key_lines[3], ": 1) VS 00000001 PS 00000001 in pass 00000001: 7.00 ms a frame in 2.0 groups, 2 draws, "
                               "2 vertices; 2) VS 00000002 PS 00000001 in pass 00000001: 5.00 ms a frame in 1.0 groups") &&
             Has(key_lines[3], "; 3) VS 00000001 PS 00000002 in pass 00000001: 4.00 ms") &&
             Has(key_lines[3], "; 4) VS 00000001 PS 00000001 in pass 00000002: 3.00 ms") &&
             Has(key_lines[3], "; 5) VS 00000001 PS 00000001 exporting in pass 00000001: 2.00 ms") &&
             !Has(key_lines[3], "6) "),
         "295: a pair is vs, ps, pass and exporting: " + (key_lines.size() == 4 ? key_lines[3] : std::string()));
  // The top 15; past 512 pairs, others.
  gt::Aggregate many;
  many.SetClock(1000000.0, 64);  // 1 ms a tick
  std::vector<gt::Tag> many_tags;
  std::vector<uint64_t> many_ticks;
  for (uint32_t n = 0; n < gt::Aggregate::kMaxPairs + 8; ++n) {
    many_tags.push_back(G(0x18, n, 0, false, 1, 3));
    many_ticks.push_back(n);
  }
  many_tags.push_back(T(gt::kEnd));
  many_ticks.push_back(many_tags.size() - 1);
  many.AddSubmission(many_tags.data(), many_ticks.data(), uint32_t(many_tags.size()));
  many.OnSampledFrame();
  const auto many_lines = many.Lines(30.0, 2);
  Expect(many_lines.size() == 4 && Has(many_lines[3], "; 15) VS 0000000E PS none in pass 00000018: 1.00 ms") &&
             !Has(many_lines[3], "16) ") &&
             Has(many_lines[3], "; others (over 512 pairs) 8.00 ms a frame in 8.0 groups") &&
             Has(many_lines[2], "draw groups 520.00 ms a frame in 520.0 groups a frame (520 draws, 1560 vertices"),
         "295: the top 15, then others past 512 pairs: " + (many_lines.size() == 4 ? many_lines[3] : std::string()));
  // Without a sampled frame or a group: 290's two lines only.
  gt::Aggregate plain;
  plain.SetClock(1.0, 64);
  const gt::Tag plain_tags[] = {T(gt::kPass, 1, 1, 1), T(gt::kEnd)};
  const uint64_t plain_ticks[] = {0, 10};
  plain.AddSubmission(plain_tags, plain_ticks, 2);
  plain.OnSwap();
  Expect(plain.Lines(30.0, 2).size() == 2 && plain.frames() == 0, "295: no pairs, no pair lines; frames restart");
  plain.OnSwap();
  plain.OnSwap();
  Expect(plain.frames() == 2, "295: the frames so far (for the gaps' lines)");
  gt::Aggregate unsampled;  // groups read after their frame's window: still listed
  unsampled.SetClock(1.0, 64);
  const gt::Tag one_group[] = {G(1, 1, 1, false, 1, 1), T(gt::kEnd)};
  unsampled.AddSubmission(one_group, plain_ticks, 2);
  const auto unsampled_lines = unsampled.Lines(30.0, 2);
  Expect(unsampled_lines.size() == 4 && Has(unsampled_lines[2], ": 0 frames sampled; draw groups 0.00 ms a frame in 1.0 "),
         "295: groups without a sampled frame in the window");
  // After the groups' cut: the group then open and later passes hold other pairs' draws: apart, not a pair's,
  // still their passes' time.
  gt::Aggregate overflow;
  overflow.SetClock(1000000.0, 64);  // 1 ms a tick
  gt::Tag cut = G(0x18, 7, 7, true, 5, 50);
  cut.cut = 1;
  gt::Tag cut_pass = T(gt::kPass, 0x20, 640, 360);
  cut_pass.cut = 1;
  cut_pass.draws = 3;
  const gt::Tag overflow_tags[] = {T(gt::kPass, 0x18, 1280, 720), G(0x18, 7, 7, false, 1, 1), cut, cut_pass,
                                   T(gt::kEnd)};
  const uint64_t overflow_ticks[] = {0, 1, 3, 7, 8};
  overflow.AddSubmission(overflow_tags, overflow_ticks, 5);
  overflow.AddGroupsRefused(4);
  overflow.AddDropped(1);
  overflow.OnSwap();
  overflow.OnSampledFrame();
  const auto overflow_lines = overflow.Lines(30.0, 2);
  Expect(overflow_lines.size() == 4 && Has(overflow_lines[0], "(0 skipped, 1 marks dropped,") &&
             Has(overflow_lines[0], "measured 8.00 ms a frame; by kind, ms a frame: passes 8.00,") &&
             Has(overflow_lines[1], "1) pass 00000018 1280x720: 7.00 ms a frame in 1.0 a frame (6 draws a frame), "
                                    "longest 7.00 ms; 2) pass 00000020 640x360: 1.00 ms a frame in 1.0 a frame (3 "
                                    "draws a frame), longest 1.00 ms") &&
             Has(overflow_lines[2], "draw groups 2.00 ms a frame in 1.0 groups a frame (1 draws, 1 vertices a frame); "
                                    "exporting draws 0 a frame, 0.00 ms a frame (0% of the groups' time)") &&
             Has(overflow_lines[2], "; not split (a submission's group marks ran out) 5.00 ms a frame in 2.0 segments "
                                    "(8 draws), 4 group marks refused") &&
             Has(overflow_lines[3], ": 1) VS 00000007 PS 00000007 in pass 00000018: 2.00 ms a frame in 1.0 groups") &&
             !Has(overflow_lines[3], "2) "),
         "295: cut segments apart: " + (overflow_lines.size() == 4 ? overflow_lines[2] : std::string()));
  gt::Aggregate refused_only;  // refused group marks alone still show the pairs' lines
  refused_only.AddGroupsRefused(1);
  Expect(refused_only.Lines(30.0, 2).size() == 4, "295: refused group marks are listed");
  // A wrapped segment ends the pass's running total.
  gt::Aggregate wrapped;
  wrapped.SetClock(1.0, 32);
  const gt::Tag wrapped_tags[] = {T(gt::kPass, 9, 1, 1), G(9, 1, 1, false, 1, 1, 1, 1), G(9, 2, 2, false, 1, 1, 1, 1),
                                  T(gt::kEnd)};
  const uint64_t wrapped_ticks[] = {1000000, 3000000, 2000000, 2500000};  // the group's end before its start
  wrapped.AddSubmission(wrapped_tags, wrapped_ticks, 4);
  wrapped.OnSwap();
  const std::string wrapped_line = wrapped.Lines(30.0, 2)[1];
  Expect(Has(wrapped_line, "1) pass 00000009 1x1: 2.50 ms a frame in 1.0 a frame (1 draws a frame), longest 2.00 ms"),
         "295: after a wrapped segment the pass's total starts again: " + wrapped_line);
  gt::Aggregate sampled_only;
  sampled_only.OnSampledFrame();
  const auto sampled_lines = sampled_only.Lines(30.0, 2);
  Expect(sampled_lines.size() == 4 && sampled_lines[3] == "GPU time probe (fix 295, draws), costliest shader pairs a "
                                                          "sampled frame: none",
         "295: a sampled frame without groups");
}

// Times a submission: start and end marks (an end mark, or `timed` false: no end mark).
void Time(gt::Gaps& g, uint64_t submission, uint64_t start, uint64_t end, bool timed = true) {
  const gt::Tag tags[] = {T(gt::kStart), T(gt::kPass, 1, 1, 1), T(timed ? gt::kEnd : gt::kResolve)};
  const uint64_t ticks[] = {start, start + (end - start) / 2, end};
  g.Timed(submission, tags, ticks, 3);
}

// (h) The gaps.
void CheckGaps() {
  Expect(std::string(gt::GapCauseName(gt::kGapSmallExport)) == "small export readbacks" &&
             std::string(gt::GapCauseName(gt::kGapPeriodClose)) == "period closes (fix 235)" &&
             std::string(gt::GapCauseName(gt::kGapOtherEnd)) == "other ends" &&
             std::string(gt::GapCauseName(gt::kGapCauses)) == "?" && gt::kGapWaits == gt::kGapChunk,
         "295: the causes' names");
  Expect(gt::GapWaitCause(1, false) == gt::kGapThrottle && gt::GapWaitCause(2, false) == gt::kGapSmallExport &&
             gt::GapWaitCause(2, true) == gt::kGapPeriodClose && gt::GapWaitCause(3, false) == gt::kGapResolve &&
             gt::GapWaitCause(3, true) == gt::kGapResolve && gt::GapWaitCause(4, false) == gt::kGapQuery &&
             gt::GapWaitCause(0, false) == gt::kGapOtherWait && gt::GapWaitCause(5, false) == gt::kGapOtherWait &&
             gt::GapWaitCause(0, true) == gt::kGapPeriodClose && gt::GapWaitCause(99, false) == gt::kGapOtherWait,
         "295: a wait's cause");
#if HAVE_FRAME_COST
  namespace fc = xbox360ps5::frame_cost;
  Expect(gt::GapWaitCause(fc::kThrottle, false) == gt::kGapThrottle &&
             gt::GapWaitCause(fc::kMemexport, false) == gt::kGapSmallExport &&
             gt::GapWaitCause(fc::kMemexport, true) == gt::kGapPeriodClose &&
             gt::GapWaitCause(fc::kResolve, false) == gt::kGapResolve &&
             gt::GapWaitCause(fc::kQuery, false) == gt::kGapQuery &&
             gt::GapWaitCause(fc::kOther, false) == gt::kGapOtherWait &&
             gt::GapWaitCause(fc::kPipeline, false) == gt::kGapOtherWait,
         "295: fix 49's causes mapped by their numbers");
#endif
  gt::Gaps g;
  g.SetClock(10.0, 32);  // 10 ns a tick, 32 valid bits
  const uint64_t wrap = uint64_t(1) << 32;
  g.SubmissionEnded(1, gt::kGapChunk, 1000);
  g.SubmissionEnded(2, gt::kGapOtherEnd, 2000);
  g.Waited(2, true, gt::kGapSmallExport, 300000, 700000, 3000000);  // the wait's cause over the end's
  g.SubmissionEnded(3, gt::kGapSwap, 3500000);                // recorded 0.5 ms after the wait
  g.SubmissionEnded(4, gt::kGapKick, 4000000);
  g.Waited(6, true, gt::kGapSwap, 0, 2000000, 5000000);  // not a wait's cause: another wait
  Time(g, 2, 51000, 60000);
  Time(g, 1, 0, 1000);                    // the pair 1-2: 50000 ticks after a chunk end
  Time(g, 3, 260000, 300000);             // the pair 2-3: 200000 ticks after the small export
  Time(g, 5, wrap + 9900, wrap + 20000);  // masked to 32 bits
  Time(g, 4, 299990, wrap - 100);         // 3-4 overlap; 4-5: 10000 ticks after a kick, past the wrap
  Time(g, 9, 0, 10, false);               // no end mark
  const gt::Tag one[] = {T(gt::kEnd)};
  const uint64_t one_tick[] = {5};
  g.Timed(7, one, one_tick, 1);  // one mark
  Time(g, 0, 0, 10);             // no submission
  const auto lines = g.Lines(30.0, 2);
  const std::string want0 =
      "GPU time probe (fix 295, gaps), last 30 s: the GPU idle between submissions 1.30 ms a frame in 1.5 gaps a "
      "frame (4 pairs timed, 1 overlapping, 3 submissions without an end mark); after, ms a frame (gaps a frame): "
      "small export readbacks 1.00 (0.5), period closes (fix 235) 0.00 (0.0), resolve readbacks 0.00 (0.0), query "
      "waits 0.00 (0.0), the frame throttle 0.00 (0.0), other waits 0.00 (0.0), chunk ends 0.25 (0.5), kicks 0.05 "
      "(0.5), swaps 0.00 (0.0), other ends 0.00 (0.0)";
  const std::string want1 =
      "GPU time probe (fix 295, gaps): the GPU thread's waits for the GPU a frame: small export readbacks 0.5: the "
      "worker 0.15 ms, the GPU 0.35 ms, then recording 0.25 ms to the next submission's end or wait; other waits 0.5: the "
      "worker 0.00 ms, the GPU 1.00 ms, then recording 0.00 ms to the next submission's end or wait";
  Expect(lines.size() == 2 && lines[0] == want0, "295: the gaps' line:\n  got  " + (lines.empty() ? "" : lines[0]) +
                                                     "\n  want " + want0);
  Expect(lines.size() == 2 && lines[1] == want1, "295: the waits' line:\n  got  " +
                                                     (lines.size() < 2 ? "" : lines[1]) + "\n  want " + want1);
  // The next window: the rings kept (5-6 pairs), 5's end unknown: other ends; waits gone.
  Time(g, 6, wrap + 30000, wrap + 40000);
  const auto next = g.Lines(30.0, 1);
  Expect(next.size() == 2 &&
             Has(next[0], "submissions 0.10 ms a frame in 1.0 gaps a frame (1 pairs timed, 0 overlapping, 0 "
                          "submissions without an end mark)") &&
             Has(next[0], ", other ends 0.10 (1.0)") && Has(next[0], "small export readbacks 0.00 (0.0)") &&
             next[1] == "GPU time probe (fix 295, gaps): the GPU thread's waits for the GPU a frame: none",
         "295: the window starts again, the rings kept: " + (next.empty() ? "" : next[0]));
  // The pending recording (after 6's wait) goes to the next end; a window keeps waits only if counted.
  g.SubmissionEnded(7, gt::kGapChunk, 6000000);
  Expect(g.Lines(30.0, 1)[1] == "GPU time probe (fix 295, gaps): the GPU thread's waits for the GPU a frame: none",
         "295: recording without its wait in the window: not listed");
  // An end's cause must be an end's.
  gt::Gaps ends;
  ends.SetClock(1000000.0, 64);  // 1 ms a tick
  ends.SubmissionEnded(1, gt::kGapResolve, 1);
  ends.SubmissionEnded(2, gt::kGapCauses + 3, 2);
  ends.SubmissionEnded(3, gt::kGapSwap, 3);
  Time(ends, 1, 0, 1);
  Time(ends, 2, 2, 3);
  Time(ends, 3, 5, 6);
  Time(ends, 4, 10, 11);
  const std::string ends_line = ends.Lines(1.0, 1)[0];
  Expect(Has(ends_line, "submissions 7.00 ms a frame in 3.0 gaps a frame (3 pairs timed") &&
             Has(ends_line, "swaps 4.00 (1.0), other ends 3.00 (2.0)") && Has(ends_line, "resolve readbacks 0.00 (0.0)"),
         "295: a wait's cause or a bad one at an end: other ends: " + ends_line);
  // Clear: rings and stats gone, the clock kept; the ring matched by number, not by place.
  ends.Clear();
  Time(ends, 5, 20, 21);  // 4 is forgotten: no pair
  Time(ends, 300, 0, 1);
  Time(ends, 300 + gt::Gaps::kRing + 1, 3, 4);  // 556's place before it holds 300: no pair
  Time(ends, 301, 2, 3);                        // 300-301: 1 tick = 1 ms
  const std::string cleared = ends.Lines(1.0, 1)[0];
  Expect(Has(cleared, "submissions 1.00 ms a frame in 1.0 gaps a frame (1 pairs timed, 0 overlapping, 0 submissions"),
         "295: Clear keeps the clock; the ring by number: " + cleared);
  // A late wait still takes the submission's gap; recording after the last wait only.
  gt::Gaps late;
  late.SetClock(1000000.0, 64);
  late.SubmissionEnded(1, gt::kGapChunk, 100);
  late.Waited(1, true, gt::kGapThrottle, 0, 0, 0);  // now 0 still opens the recording
  late.Waited(1, true, gt::kGapResolve, 1000000, 0, 1000000);
  late.SubmissionEnded(2, gt::kGapChunk, 3000000);
  Time(late, 1, 0, 1);
  Time(late, 2, 4, 5);
  const auto late_lines = late.Lines(1.0, 1);
  Expect(Has(late_lines[0], "resolve readbacks 3.00 (1.0)") && Has(late_lines[0], "the frame throttle 0.00 (0.0)") &&
             late_lines[1] ==
                 "GPU time probe (fix 295, gaps): the GPU thread's waits for the GPU a frame: resolve readbacks 1.0: "
                 "the worker 1.00 ms, the GPU 0.00 ms, then recording 2.00 ms to the next submission's end or wait; the frame "
                 "throttle 1.0: the worker 0.00 ms, the GPU 0.00 ms, then recording 0.00 ms to the next submission's end or wait",
         "295: the last wait takes the gap and the recording: " + late_lines[0] + " / " + late_lines[1]);
  // A wait ending at clock 0 still opens the recording; a cause in the ring is the submission's own.
  gt::Gaps zero;
  zero.SetClock(1000000.0, 64);
  zero.Waited(1, true, gt::kGapQuery, 0, 0, 0);
  zero.SubmissionEnded(2, gt::kGapChunk, 5000001);
  Expect(Has(zero.Lines(1.0, 1)[1], "query waits 1.0: the worker 0.00 ms, the GPU 0.00 ms, then recording 5.00 ms"),
         "295: a wait at clock 0 opens the recording");
  // A wait for an older submission (later ones queued): counted, but the gap after it is not its.
  gt::Gaps older;
  older.SetClock(1000000.0, 64);
  older.SubmissionEnded(1, gt::kGapSwap, 10);
  older.SubmissionEnded(2, gt::kGapChunk, 20);
  older.Waited(1, false, gt::kGapThrottle, 0, 3000000, 3000020);
  older.SubmissionEnded(3, gt::kGapChunk, 4000020);
  Time(older, 1, 0, 1);
  Time(older, 2, 3, 4);
  Time(older, 3, 4, 5);
  const auto older_lines = older.Lines(1.0, 1);
  Expect(Has(older_lines[0], "the frame throttle 0.00 (0.0), other waits 0.00 (0.0), chunk ends 0.00 (1.0), kicks 0.00 "
                             "(0.0), swaps 2.00 (1.0)") &&
             Has(older_lines[1], "the frame throttle 1.0: the worker 0.00 ms, the GPU 3.00 ms, then recording 1.00 ms"),
         "295: an older submission's wait: " + older_lines[0] + " / " + older_lines[1]);
  // A second wait closes the first one's recording where it began.
  gt::Gaps two;
  two.SetClock(1.0, 64);
  two.Waited(1, true, gt::kGapThrottle, 0, 0, 1000000);
  two.Waited(1, true, gt::kGapResolve, 500000, 500000, 4000000);  // began at 3000000
  two.SubmissionEnded(2, gt::kGapChunk, 4500000);
  Expect(Has(two.Lines(1.0, 1)[1], "resolve readbacks 1.0: the worker 0.50 ms, the GPU 0.50 ms, then recording 0.50 ms to "
                                    "the next submission's end or wait; the frame throttle 1.0: the worker 0.00 ms, the GPU "
                                    "0.00 ms, then recording 2.00 ms"),
         "295: the recording ends at the next wait's start");
  zero.SubmissionEnded(5, gt::kGapKick, 1);
  Time(zero, 5 + gt::Gaps::kRing, 0, 1);  // its cause's place holds 5's
  Time(zero, 6 + gt::Gaps::kRing, 3, 4);
  const std::string stale = zero.Lines(1.0, 1)[0];
  Expect(Has(stale, "kicks 0.00 (0.0), swaps 0.00 (0.0), other ends 2.00 (1.0)"),
         "295: another submission's cause in the ring is not taken: " + stale);
}

// (i) A model: random submissions (gaps, overlaps, a 32-bit wrap, no end marks), ends and waits,
// read in a shuffled order; the lines equal a direct sum.
void CheckGapsModel(int runs) {
  uint32_t seed = 295;
  auto rnd = [&](uint32_t n) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % n;
  };
  int bad = 0;
  for (int run = 0; run < runs && bad < 3; ++run) {
    gt::Gaps g;
    const bool narrow = run % 2 == 1;
    g.SetClock(10000.0, narrow ? 32 : 64);  // 0.01 ms a tick: the lines' sums exact
    const uint32_t n = 50 + rnd(400);
    std::vector<uint64_t> start(n + 2), end(n + 2);
    std::vector<uint8_t> cause(n + 2, gt::kGapOtherEnd);
    std::vector<bool> timed(n + 2, true);
    double want_ns[gt::kGapCauses] = {}, worker[gt::kGapCauses] = {}, gpu[gt::kGapCauses] = {},
           recorded[gt::kGapCauses] = {};
    uint64_t want_count[gt::kGapCauses] = {}, waits[gt::kGapCauses] = {};
    uint64_t pairs = 0, overlapping = 0, untimed = 0;
    uint64_t t = narrow ? (uint64_t(1) << 32) - 3000000 : 1000, now = 1;
    bool recording = false;
    uint8_t recording_cause = 0;
    uint64_t since = 0;
    uint32_t block = 1;  // read in blocks of 16 shuffled, a block after its last submission ended
    for (uint32_t s = 1; s <= n; ++s) {
      start[s] = s == 1 ? t : (rnd(8) == 0 ? end[s - 1] - 1 - rnd(50) : end[s - 1] + rnd(5000));
      end[s] = start[s] + 1 + rnd(20000);
      timed[s] = rnd(25) != 0;
      now += 1 + rnd(1000000);
      const uint8_t ends_with = uint8_t(gt::kGapChunk + rnd(4));
      g.SubmissionEnded(s, ends_with, now);
      if (recording) {
        recorded[recording_cause] += double(now - since);
        recording = false;
      }
      cause[s] = ends_with;
      while (rnd(3) == 0) {  // waits for this submission (the last one wins its gap) or an older one
        const uint8_t c = uint8_t(rnd(gt::kGapWaits));
        const uint64_t w = rnd(1000000), q = rnd(1000000);
        if (recording) recorded[recording_cause] += double(now - since);  // up to this wait's start
        now += w + q;
        const bool older = s > 3 && rnd(4) == 0;  // the throttle's: later submissions queued
        g.Waited(older ? s - 3 : s, !older, c, w, q, now);
        if (!older) cause[s] = c;
        ++waits[c];
        worker[c] += double(w);
        gpu[c] += double(q);
        recording = true;
        recording_cause = c;
        since = now;
      }
      if (s % 16 == 0 || s == n) {
        std::vector<uint32_t> order;
        for (uint32_t r = block; r <= s; ++r) order.push_back(r);
        for (size_t i = order.size() - 1; i > 0; --i) std::swap(order[i], order[rnd(uint32_t(i + 1))]);
        for (uint32_t r : order) Time(g, r, start[r], end[r], timed[r]);
        block = s + 1;
      }
    }
    for (uint32_t s = 1; s <= n; ++s) {
      if (!timed[s]) ++untimed;
      if (s == n || !timed[s] || !timed[s + 1]) continue;
      ++pairs;
      if (start[s + 1] < end[s]) {
        ++overlapping;
        continue;
      }
      want_ns[cause[s]] += double(start[s + 1] - end[s]) * 10000.0;
      ++want_count[cause[s]];
    }
    const auto lines = g.Lines(1.0, 1);
    double total = 0;
    uint64_t gaps = 0;
    for (uint32_t c = 0; c < gt::kGapCauses; ++c) {
      total += want_ns[c];
      gaps += want_count[c];
    }
    char head[256];
    std::snprintf(head, sizeof(head),
                  "submissions %.2f ms a frame in %.1f gaps a frame (%llu pairs timed, %llu overlapping, %llu "
                  "submissions without an end mark)",
                  total * 1e-6, double(gaps), (unsigned long long)pairs, (unsigned long long)overlapping,
                  (unsigned long long)untimed);
    bool ok = lines.size() == 2 && Has(lines[0], head);
    for (uint32_t c = 0; c < gt::kGapCauses && ok; ++c) {
      char item[256];
      std::snprintf(item, sizeof(item), " %s %.2f (%.1f)", gt::GapCauseName(c), want_ns[c] * 1e-6,
                    double(want_count[c]));
      ok = Has(lines[0], item);
      if (c < gt::kGapWaits && waits[c]) {
        std::snprintf(item, sizeof(item), "%s %.1f: the worker %.2f ms, the GPU %.2f ms, then recording %.2f ms to the next submission's end or wait",
                      gt::GapCauseName(c), double(waits[c]), worker[c] * 1e-6, gpu[c] * 1e-6, recorded[c] * 1e-6);
        ok = ok && Has(lines[1], item);
      } else if (c < gt::kGapWaits) {
        ok = ok && !Has(lines[1], std::string(gt::GapCauseName(c)) + " ");
      }
    }
    if (!ok) {
      ++bad;
      Expect(false, "295 model run " + std::to_string(run) + ": want " + head + "\n  got " +
                        (lines.empty() ? "" : lines[0]) + "\n  " + (lines.size() < 2 ? "" : lines[1]));
    }
  }
}

// (j) The tree: every place the processor feeds them.
void CheckTree295() {
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(Has(vh, "uint8_t gt_end_cause_ = xbox360ps5::gpu_time::kGapOtherEnd;") && Has(vh, "bool gt_gaps_on_ = false;") &&
             Has(vh, "bool gt_period_close_ = false;") && Has(vh, "bool gt_draw_frame_ = false;") &&
             Has(vh, "xbox360ps5::gpu_time::Gaps gt_gaps_;") && Has(vh, "uint64_t gt_sample_last_ = 0;") &&
             Has(vh, "void GpuTimePassEnd();") &&
             Has(vh, "void GpuTimeDraw(uint64_t vs_hash, uint64_t ps_hash, bool exports, uint32_t vertices);"),
         "295: the header: off");
  Expect(InOrder(vk, {"gt_valid_bits_ = valid_bits;", "\"{} ns a tick)\"",
                      "for (const VkQueueFamilyProperties& properties : families) {",
                      "listed_family.flags = uint32_t(properties.queueFlags);",
                      "listed_family.count = properties.queueCount;",
                      "listed_family.timestamp_bits = properties.timestampValidBits;",
                      "xbox360ps5::gpu_time::QueueFamiliesLine(",
                      "listed, family, vulkan_device->queue_family_sparse_binding()));"}),
         "295: the queue families once at the start");
  const std::string await = Body(vk, "bool VulkanCommandProcessor::AwaitSubmissionDrained(uint64_t submission) {");
  Expect(InOrder(await, {"const uint32_t cause = xbox360ps5::frame_cost::cause;", "#if XE_PLATFORM_PS5",
                         "const bool gaps_timed = XE_UNLIKELY(gt_gaps_on_) && submission &&",
                         "submission > completion_timeline_.UpdateAndGetCompletedSubmission();",
                         "const uint64_t gaps_start = gaps_timed ? xbox360ps5::frame_cost::NowNs() : 0;", "#endif",
                         "DrainAsyncSubmit(", "if (device_lost_) {", "#if XE_PLATFORM_PS5",
                         "const uint64_t drained = gaps_timed ? xbox360ps5::frame_cost::NowNs() : 0;", "#endif",
                         "const bool completed = completion_timeline_.AwaitSubmissionAndUpdateCompleted(submission);",
                         "#if XE_PLATFORM_PS5", "if (XE_UNLIKELY(gaps_timed)) {",
                         "const uint64_t now = xbox360ps5::frame_cost::NowNs();",
                         "gt_gaps_.Waited(submission, submission + 1 == GetCurrentSubmission(),",
                         "xbox360ps5::gpu_time::GapWaitCause(cause, gt_period_close_),",
                         "drained - gaps_start, now - drained, now);", "#endif", "return completed;"}) &&
             await.find("AwaitSubmissionAndUpdateCompleted(") == await.rfind("AwaitSubmissionAndUpdateCompleted("),
         "295: every wait for an incomplete submission: the drain, then the GPU");
  const size_t draw = vk.find("bool VulkanCommandProcessor::IssueDraw(");
  Expect(InOrder(vk, {"async_submit::ChunkDue(",
                      "gt_end_cause_ = xbox360ps5::gpu_time::kGapChunk;  // fix 295", "EndSubmission(false);",
                      "gt_end_cause_ = xbox360ps5::gpu_time::kGapOtherEnd;",
                      "++draws_since_resolve_.reached_the_gpu;\n#if XE_PLATFORM_PS5",
                      "if (XE_UNLIKELY(gt_active_)) {", "if (gt_draw_frame_) {",
                      "GpuTimeDraw(vertex_shader->ucode_data_hash(),",
                      "pixel_shader ? pixel_shader->ucode_data_hash() : 0, !memexport_ranges_.empty(),",
                      "primitive_processing_result.host_draw_vertex_count);",
                      "++gt_draws_;  // fix 290: the draws in the segment (fix 295: here, after the draw's marks)",
                      "xbox360ps5::hang_watch::RecordDraw("},
                 draw) &&
             vk.find("++gt_draws_;") == vk.rfind("++gt_draws_;"),
         "295: the chunk end's cause; the draw counted once, after its group mark and after any pass or chunk mark");
  Expect(InOrder(vk, {"deferred_command_buffer_.CmdVkEndRenderPass();", "current_framebuffer_ = nullptr;",
                      "#if XE_PLATFORM_PS5", "if (XE_UNLIKELY(gt_pair_open_) && gt_active_) {",
                      "GpuTimePassEnd();  // fix 295", "#endif", "RecordVIZPredicateCopies();"},
                 vk.find("void VulkanCommandProcessor::EndRenderPass() {")),
         "295: a group open at the pass's end gets the end's mark");
  const std::string pass_end = Body(vk, "void VulkanCommandProcessor::GpuTimePassEnd() {");
  Expect(InOrder(pass_end, {"xbox360ps5::gpu_time::Tag tag = gt_pass_tag_;", "tag.draws = 0;", "tag.vertices = 0;",
                            "tag.group = xbox360ps5::gpu_time::kGroupTail;",
                            "const int64_t query = gt_slots_.Mark(gt_slot_, tag, gt_draws_);", "gt_draws_ = 0;",
                            "gt_pair_open_ = false;", "if (query >= 0) {",
                            "deferred_command_buffer_.CmdVkWriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gt_pool_,"}),
         "295: the pass end's mark");
  Expect(InOrder(vk, {"++mb_stats_.kicks;\n  gt_end_cause_ = xbox360ps5::gpu_time::kGapKick;  // fix 295",
                      "EndSubmission(false);\n  gt_end_cause_ = xbox360ps5::gpu_time::kGapOtherEnd;"}),
         "295: the kick's cause");
  Expect(InOrder(vk, {"fc::CauseScope frame_cost_cause(fc::kMemexport);", "gt_period_close_ = true;",
                      "ok = AwaitAllQueueOperationsCompletion();", "gt_period_close_ = false;",
                      "const uint64_t mb_waited"}),
         "295: fix 235's period close says so around its wait");
  Expect(InOrder(vk, {"GpuTimeEnd();  // fix 290", "if (XE_UNLIKELY(gt_gaps_on_)) {  // fix 295",
                      "gt_gaps_.SubmissionEnded(GetCurrentSubmission(),",
                      "is_swap ? xbox360ps5::gpu_time::kGapSwap : gt_end_cause_,",
                      "xbox360ps5::frame_cost::NowNs());", "const bool async_hand_off = async_submit::HandOff("},
                 vk.find("bool VulkanCommandProcessor::EndSubmission(bool is_swap) {")),
         "295: each submission's end and its cause, before the hand-off");
  Expect(InOrder(vk, {"GpuTimeMark(xbox360ps5::gpu_time::kPass, framebuffer->render_pass_key.key,",
                      "gt_pass_tag_ = xbox360ps5::gpu_time::Tag();", "gt_pass_tag_.kind = xbox360ps5::gpu_time::kPass;",
                      "gt_pass_tag_.key = framebuffer->render_pass_key.key;",
                      "gt_pass_tag_.a = framebuffer->host_extent.width;",
                      "gt_pass_tag_.b = framebuffer->host_extent.height;", "current_render_pass_ = render_pass;"},
                 vk.find("void VulkanCommandProcessor::SubmitBarriersAndEnterRenderTargetCacheRenderPass(")),
         "295: the pass's tag kept for its groups");
  const std::string mark = Body(vk, "void VulkanCommandProcessor::GpuTimeMark(uint8_t kind, uint32_t key, uint32_t a, uint32_t b) {");
  Expect(InOrder(mark, {"gt_slots_.Mark(gt_slot_, tag, gt_draws_);", "gt_draws_ = 0;", "gt_pair_open_ = false;"}),
         "295: any other mark ends the group");
  const std::string group = Body(vk, "void VulkanCommandProcessor::GpuTimeDraw(uint64_t vs_hash, uint64_t ps_hash, bool exports,");
  Expect(InOrder(group, {"const uint32_t vs = gt::FoldHash(vs_hash);", "const uint32_t ps = ps_hash ? gt::FoldHash(ps_hash) : 0;",
                         "uint8_t(gt::kGroupDraws | (exports ? gt::kGroupExport : 0));",
                         "if (!gt_pair_open_ || vs != gt_last_vs_ || ps != gt_last_ps_ || group != gt_last_export_) {",
                         "gt::Tag tag = gt_pass_tag_;", "tag.draws = 0;", "tag.vertices = 0;", "tag.group = group;",
                         "tag.vs = vs;", "tag.ps = ps;", "gt_slots_.Mark(gt_slot_, tag, gt_draws_);",
                         "gt_draws_ = 0;", "if (query >= 0) {",
                         "deferred_command_buffer_.CmdVkWriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gt_pool_,",
                         "gt_pair_open_ = true;", "gt_last_vs_ = vs;", "gt_last_ps_ = ps;", "gt_last_export_ = group;",
                         "gt_slots_.AddVertices(gt_slot_, vertices);"}),
         "295: a group mark where the pair or exporting changes, its draws and vertices");
  const std::string read = Body(vk, "void VulkanCommandProcessor::GpuTimeReadCompleted() {");
  Expect(InOrder(read, {"gt_aggregate_.AddSubmission(tags, ticks, count);", "if (gt_gaps_on_) {",
                        "gt_gaps_.Timed(gt_slots_.submission(first / xbox360ps5::gpu_time::kMarks), tags, ticks,",
                        "return true;"}),
         "295: the read gives the gaps each submission's marks");
  Expect(InOrder(vk, {"gt_aggregate_.OnSwap();  // fix 290: a frame", "if (gt_draw_frame_) {", "gt_draw_frame_ = false;",
                      "gt_aggregate_.OnSampledFrame();", "gt_sample_last_ = GetCurrentSubmission() - 1;",
                      "if (gt_settings_.draws && ++gt_frames_since_sample_ >= gt_settings_.sample) {",
                      "gt_frames_since_sample_ = 0;", "gt_draw_frame_ = true;"}),
         "295: one frame in every sample marked");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::GpuTimeRefresh() {");
  Expect(InOrder(refresh, {"gt::SwitchLine(", "XELOGW(\"{}\", gt::GapsSwitchLine(gt_settings_));",
                           "if (gt_settings_.on && !was_on) {", "gt_since_ = now;", "gt_slots_.Clear();",
                           "if (gt_settings_.on) {", "gt_summary_ = now;", "gt_aggregate_ = gt::Aggregate();",
                           "gt_aggregate_.SetClock(gt_ns_per_tick_, gt_valid_bits_);", "gt_gaps_.Clear();",
                           "gt_gaps_.SetClock(gt_ns_per_tick_, gt_valid_bits_);", "gt_frames_since_sample_ = 0;",
                           "gt_draw_frame_ = false;",
                           "gt_slots_.TakeSkipped();  // fix 295: the earlier window's counts are not this one's",
                           "gt_slots_.TakeDropped();", "gt_slots_.TakeGroupsRefused();",
                           "gt_on_ = gt_settings_.on && gt_pool_ != VK_NULL_HANDLE;",
                           "gt_gaps_on_ = gt_on_ && gt_settings_.gaps;", "if (!gt_on_ || !gt_settings_.draws) {",
                           "gt_draw_frame_ = false;", "if (window < double(gt_settings_.period_s)) {",
                           "if ((gt_draw_frame_ || gt_sample_last_ > GetCompletedSubmission()) &&",
                           "window < double(gt_settings_.period_s) + 2.0) {", "return;",
                           "gt_aggregate_.AddDropped(gt_slots_.TakeDropped());",
                           "gt_aggregate_.AddGroupsRefused(gt_slots_.TakeGroupsRefused());  // fix 295",
                           "const uint64_t frames = gt_aggregate_.frames();",
                           "gt_aggregate_.Lines(window, gt_settings_.top)", "if (gt_gaps_on_) {",
                           "gt_gaps_.Lines(window, frames)"}),
         "295: the refresh: its line, a new window at each change (the slots' counts too), the refused group marks, the gaps' lines with the window's frames");
  Expect(InOrder(vk, {"vkDestroyQueryPool(GetVulkanDevice()->device(), gt_pool_,", "gt_slots_.Clear();",
                      "gt_gaps_on_ = false;  // fix 295", "gt_draw_frame_ = false;"}),
         "295: off with the pool");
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
#if HAVE_FIX295
  CheckWords295();
  CheckGroups();
  CheckGaps();
  CheckGapsModel(2000);
  CheckTree295();
#else
  if (ReadText("SOURCES.json").find("295-gpu-gaps-probe") != std::string::npos) {
    Expect(false, "SOURCES.json lists fix 295 but gpu_time.hpp has no gaps");
  }
#endif
  if (failures) {
    std::printf("check-gpu-time: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: GPU time probe (fix 290%s)\n", HAVE_FIX295 ? ", fix 295" : "");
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
