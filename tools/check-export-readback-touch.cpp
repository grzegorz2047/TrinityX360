// SPDX-License-Identifier: MIT
// Host check for fix 289 (xbox360ps5/readback_touch.hpp and its use in
// xenia/gpu/vulkan/vulkan_command_processor.cc).
//
// Halo: Reach at its heavy spot drains the submit worker and waits for the GPU 4 times a frame:
// 3 small memory exports read back at once (fix 30) and the fix 235 period the first of them
// closes. Fix 289's probe (`probe on` in export-readback.txt) watches the bytes of each export
// read back at once and says whether the CPU touches them before the next swap; `small batch`
// lets a small export join fix 235's period (fix 278 then waits only at a touch).
//
// Checks: (a) the words and the switch line; (b) the rule for a small export joining the period;
// (c) the tracker: a touch before the swap, after it, none (at the place's next readback or after
// 8 swaps), its pages only, the delay buckets, the threads, the guest code, more places than
// slots, the window restarting with armed readbacks kept, the selftest; (d) the first line's
// exact text; (e) the tree.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if __has_include("xbox360ps5/readback_touch.hpp")
#include "xbox360ps5/readback_touch.hpp"
#endif
#if defined(XBOX360PS5_FIX289_READBACK_TOUCH)
#define HAVE_FIX289 1
#else
#define HAVE_FIX289 0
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
size_t Count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
  return n;
}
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

#if HAVE_FIX289
namespace rt = xbox360ps5::readback_touch;
namespace mt = xbox360ps5::memexport_touch;

rt::Settings P(const std::string& text) { return rt::Parse(text.data(), text.size()); }

void CheckWords() {
  const rt::Settings d = P("");
  Expect(!d.probe && !d.small_batch && d.for_s == 600 && d.period_s == 30 && d.selftest == 0 &&
             d.not_understood == 0,
         "no words: both off, 600 s, 30 s");
  Expect(P("probe on").probe && P("PROBE 1").probe && !P("probe on probe off").probe, "probe on/1/off, any case, last wins");
  Expect(P("small batch").small_batch && !P("small batch\r\nsmall sync").small_batch, "small batch, then sync");
  Expect(P("for 0").for_s == 0 && P("for 999999").for_s == 86400 && P("period 1").period_s == 5 &&
             P("period 9999").period_s == 600 && P("selftest 3").selftest == 3,
         "numbers clamped");
  const rt::Settings bad = P("probe maybe small fast speed 3 # probe on\nfor x");
  Expect(!bad.probe && !bad.small_batch && bad.not_understood == 8, "words not understood counted (" +
                                                                        std::to_string(bad.not_understood) + ")");
  Expect(P("probe on").not_understood == 0 && P("# only\n").not_understood == 0, "comments");
  std::string from;
  const rt::Settings absent = rt::LoadSwitch("no-such-dir/export-readback.txt", &from);
  Expect(absent == rt::Settings() && from == "no export-readback.txt (the defaults)", "absent file: the defaults");
  rt::Settings a = P("probe on"), b = P("probe on small batch");
  Expect(a != b && a == P("probe 1"), "a change of either is a change");
  Expect(rt::SwitchLine(P("probe on small batch selftest 2"), "x/export-readback.txt") ==
             "Export readback (fix 289): probe on (touches of exports read back at once; off by itself after 600 s, "
             "lines every 30 s, selftest 2); small exports join fix 235's period (batch); 0 words not understood; "
             "from x/export-readback.txt",
         "the switch line, on");
  Expect(rt::SwitchLine(rt::Settings(), "no export-readback.txt (the defaults)") ==
             "Export readback (fix 289): probe off (touches of exports read back at once; off by itself after 600 s, "
             "lines every 30 s, selftest 0); small exports read back at once (sync, as before); 0 words not "
             "understood; from no export-readback.txt (the defaults)",
         "the switch line, the defaults");
}

void CheckJoin() {
  const rt::Settings on = P("small batch"), off = P("");
  Expect(rt::SmallJoinsBatch(on, true, false, true, false), "small, batching, no overlap: joins");
  Expect(!rt::SmallJoinsBatch(off, true, false, true, false), "small sync (default): at once");
  Expect(!rt::SmallJoinsBatch(on, false, false, true, false), "not a small export: not this rule");
  Expect(!rt::SmallJoinsBatch(on, true, true, true, false), "the option asks for everything at once");
  Expect(!rt::SmallJoinsBatch(on, true, false, false, false), "fix 235 not batching (off or latched)");
  Expect(!rt::SmallJoinsBatch(on, true, false, true, true), "over pending bytes: at once");
}

mt::Event Ev(uint32_t address, uint64_t ns, uint8_t kind, bool write = false, uint64_t pc = 0) {
  mt::Event e;
  e.address = address;
  e.ns = ns;
  e.kind = kind;
  e.write = write ? 1 : 0;
  e.fault = 1;
  e.host_pc = pc;
  return e;
}
using Ranges = std::vector<std::pair<uint32_t, uint32_t>>;
const uint64_t kMs = 1000000;

void CheckTracker() {
  rt::Tracker t;
  const Ranges a = {{0x0F4396B0, 27456}};
  const Ranges b = {{0x1FC02000, 8192}};
  // Place A: touched by guest code 3 ms after, before the swap.
  t.OnReadback(0xE43930922B695042ull, a, rt::kSmall, 100 * kMs);
  t.OnEvent(Ev(0x0F4396B0 + 100, 103 * kMs, mt::kGuest, false, 0x1234));
  t.OnEvent(Ev(0x0F4396B0 + 200, 104 * kMs, mt::kGuest, false, 0x1234));  // second touch: not again
  // Place B: the swap first, then a host write.
  t.OnReadback(0x1BC4AD4E867A7972ull, b, rt::kOption, 101 * kMs);
  t.OnSwap(110 * kMs);
  t.OnEvent(Ev(0x1FC02000 + 8, 120 * kMs, mt::kHost, true, 0x99));
  // A again: its earlier readback was touched; this one is touched on its page only, then the
  // next readback of A retires it untouched.
  t.OnReadback(0xE43930922B695042ull, a, rt::kSmall, 130 * kMs);
  t.OnEvent(Ev(0x0F438000, 131 * kMs, mt::kGuest));  // the same 16 KiB page, before the bytes
  t.OnReadback(0xE43930922B695042ull, a, rt::kSmall, 140 * kMs);
  // ... and this one stays untouched for 8 swaps.
  for (int n = 0; n < 8; ++n) t.OnSwap((150 + n) * kMs);
  t.OnEvent(Ev(0x0F4396B0, 200 * kMs, mt::kGuest));  // after it retired: nobody
  // A learned place, touched on the GPU thread 60 ms later, before any swap.
  t.OnReadback(0x77ull, {{0x03A43B00, 4096}, {0x03B00000, 64}}, rt::kLearned, 300 * kMs);
  t.OnEvent(Ev(0x03B00000 + 4, 360 * kMs, mt::kGpu));
  t.AddDrops(5);
  t.NoteSmallBatched();
  t.NoteSmallBatched();
  t.NoteSmallKeptForOverlap();
  const auto lines = t.Lines(30.0, [](uint64_t pc) { return "pc" + std::to_string(pc); });
  Expect(lines.size() == 4, "one line, three places (" + std::to_string(lines.size()) + ")");
  const std::string want =
      "Export readback probe (fix 289), last 30 s: 5 read back at once (small 3, option 1, learned 1), 5 armed; the "
      "CPU inside their bytes: before the next swap 2, only after it 1, untouched until the place's next readback 2 "
      "(its 16 KiB pages only 1); first touch after the readback: <=50 us 0, 50-200 us 0, 0.2-1 ms 0, 1-4 ms 1, "
      "4-16 ms 0, 16-50 ms 1, >50 ms 1; reads guest 1 host 0 GPU 1, writes guest 0 host 1 GPU 0; small exports "
      "batched 2 (kept at once over pending bytes 1); ring drops 5";
  Expect(!lines.empty() && lines[0] == want, "the first line:\n  got  " + (lines.empty() ? "" : lines[0]) +
                                                "\n  want " + want);
  if (lines.size() == 4) {
    Expect(lines[1] ==
               "Export readback probe (fix 289), place: shader E43930922B695042 at 0F4396B0, 27456 bytes (small): "
               "0.1/s; before the next swap 1, only after it 0, untouched 2 (pages only 1); who touched inside: "
               "pc4660 r 1 w 0",
           "place A's line: " + lines[1]);
    Expect(Has(lines[2], "shader 1BC4AD4E867A7972 at 1FC02000, 8192 bytes (option): 0.0/s; before the next swap 0, "
                         "only after it 1, untouched 0 (pages only 0); who touched inside: pc153 r 0 w 1"),
           "place B's line: " + lines[2]);
    Expect(Has(lines[3], "shader 0000000000000077 at 03A43B00, 4096 bytes (learned)") &&
               Has(lines[3], "before the next swap 1") && Has(lines[3], "who touched inside: nobody"),
           "the learned place, its second range touched, no PC: " + lines[3]);
  }
  // The window restarts; the learned place's readback stays armed? It was touched: a new touch
  // does not count. A new readback of B, then a touch in the next window.
  t.OnReadback(0x1BC4AD4E867A7972ull, b, rt::kOption, 400 * kMs);
  t.OnEvent(Ev(0x1FC02000, 400 * kMs + 20000, mt::kGuest));
  const auto next = t.Lines(30.0, [](uint64_t) { return std::string("x"); });
  Expect(Has(next[0], ": 1 read back at once (small 0, option 1, learned 0), 1 armed;") &&
             Has(next[0], "before the next swap 1, only after it 0, untouched until the place's next readback 0") &&
             Has(next[0], "<=50 us 1,") && Has(next[0], "ring drops 0"),
         "the next window counts from zero: " + next[0]);
  // A readback armed in one window and touched in the next counts there.
  t.OnReadback(0x55ull, {{0x01000000, 256}}, rt::kSmall, 500 * kMs);
  (void)t.Lines(30.0, [](uint64_t) { return std::string("x"); });
  t.OnEvent(Ev(0x01000000 + 256, 501 * kMs, mt::kHost, true));  // one past the end: not inside
  t.OnEvent(Ev(0x01000000 + 255, 501 * kMs, mt::kGuest));          // the last byte: inside
  const auto carried = t.Lines(30.0, [](uint64_t) { return std::string("x"); });
  Expect(Has(carried[0], "before the next swap 1") &&
             Has(carried[0], "reads guest 1 host 0 GPU 0, writes guest 0 host 0 GPU 0"),
         "an armed readback carried into the next window, touched at its last byte, not one past: " + carried[0]);
  // More places than slots.
  rt::Tracker many;
  for (uint32_t n = 0; n < rt::kMaxSites + 3; ++n) {
    many.OnReadback(0x1000 + n, {{0x02000000 + n * 0x10000, 64}}, rt::kSmall, (n + 1) * kMs);
  }
  for (uint32_t n = 0; n < rt::kMaxSites + 3; ++n) {
    many.OnReadback(0x1000 + n, {{0x02000000 + n * 0x10000, 64}}, rt::kSmall, (100 + n) * kMs);
  }
  Expect(many.sites() == rt::kMaxSites, "at most 16 places kept");
  // The shared slot hears touches and swaps like a place: its armed readback touched before a swap.
  many.OnEvent(Ev(0x02000000 + (rt::kMaxSites + 2) * 0x10000 + 1, 200 * kMs, mt::kGuest));
  many.OnSwap(201 * kMs);
  const auto many_lines = many.Lines(30.0, [](uint64_t) { return std::string("x"); });
  Expect(many_lines.size() == 1 + 6 + 1 &&
             Has(many_lines.back(), "6 readbacks at more than 16 places: before the next swap 1, only after it 0, "
                                    "untouched 5") &&
             Has(many_lines[0], "38 read back at once (small 38"),
         "six places shown, the others in one line: " + many_lines.back());
  // The selftest: a host read inside the armed bytes.
  rt::Tracker st;
  st.OnReadback(0x9ull, {{0x0F000000, 4096}}, rt::kSmall, kMs);
  st.ArmSelftest(0x0F000800);
  Expect(st.TakeSelftestLine().empty() && st.selftest_pending(), "selftest: nothing seen yet");
  st.OnEvent(Ev(0x0F000800, 2 * kMs, mt::kGuest));
  Expect(st.TakeSelftestLine().empty(), "selftest: a guest read is not the selftest's");
  rt::Tracker st2;
  st2.OnReadback(0x9ull, {{0x0F000000, 4096}}, rt::kSmall, kMs);
  st2.ArmSelftest(0x0F000800);
  st2.OnEvent(Ev(0x0F000800, 2 * kMs, mt::kHost));
  Expect(st2.TakeSelftestLine() ==
             "Export readback probe (fix 289): selftest seen: a host read inside 0F000800, the detector works" &&
             !st2.selftest_pending(),
         "selftest seen once");
  Expect(rt::Bucket(50000) == 0 && rt::Bucket(50001) == 1 && rt::Bucket(200000) == 1 && rt::Bucket(1000000) == 2 &&
             rt::Bucket(4000000) == 3 && rt::Bucket(16000000) == 4 && rt::Bucket(50000000) == 5 &&
             rt::Bucket(50000001) == 6,
         "the delay buckets' edges");
}

void CheckTree() {
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!vk.empty() && !vh.empty(), "the tree's processor");
  Expect(Has(vh, "#include \"xbox360ps5/readback_touch.hpp\"  // fix 289") &&
             Has(vh, "xbox360ps5::readback_touch::Settings rp_file_settings_, rp_settings_;") &&
             Has(vh, "bool rp_on_ = false;"),
         "the header: include, settings (default off), probe off");
  // The decision: small exports join only through the rule, after the overlap test; the learned
  // path's "just learned" rule is not theirs; batched small exports counted.
  Expect(InOrder(vk, {"bool rp_small_joins = false;",
                      "if (memexport_fix30 && XE_UNLIKELY(rp_settings_.small_batch)) {",
                      "rp_overlaps = rp_overlaps || mb_batch_.Overlaps(range.base_address_dwords << 2,",
                      "rp_small_joins = xbox360ps5::readback_touch::SmallJoinsBatch(",
                      "rp_settings_, true, rp_option, true, rp_overlaps);",
                      "if (memexport_fix30 && !rp_small_joins) {", "mb_stats_.sync_small);",
                      "} else if (rp_small_joins ||",
                      "memexport_reason ==\n                   xbox360ps5::memexport_loss::Reason::kLearned) {",
                      "if (!rp_small_joins &&", "++mb_stats_.sync_just_learned;", "++mb_stats_.sync_touchy;",
                      "++mb_stats_.sync_big;", "ReserveBatchSnapshots(", "memexport_batched = true;",
                      "rp_tracker_.NoteSmallBatched();  // fix 289",
                      "const bool memexport_sync = memexport_readback && !memexport_batched;"}),
         "the decision: the rule, then fix 235's checks, then the batch");
  Expect(Count(vk, "rp_settings_.small_batch") == 1, "small batch read only at the decision");
  // The probe after the delivery of a readback done at once, before the period closes.
  const size_t report = vk.find("fix234::Report(false, frame_current_, memexport_readback_buffer_size_,");
  Expect(report != std::string::npos &&
             InOrder(vk, {"memexport_readback_type_fast_ = fix234_fast;", "#if XE_PLATFORM_PS5",
                          "if (XE_UNLIKELY(rp_on_)) {", "ExportReadbackAfterSync(", "vertex_shader->ucode_data_hash(),",
                          "!memexport_fix30 ? xbox360ps5::readback_touch::kLearned",
                          "? xbox360ps5::readback_touch::kOption", ": xbox360ps5::readback_touch::kSmall);",
                          "\"memexport readback\");", "if (memexport_sync && !mb_batch_.empty()) {"},
                     report),
         "the probe arms after the merge, only on its switch, before fix 235's overlap close");
  const std::string after = Body(vk, "void VulkanCommandProcessor::ExportReadbackAfterSync(uint64_t shader, uint8_t reason) {");
  Expect(InOrder(after, {"MemexportTouchDrain();", "mt::used.store(true, std::memory_order_relaxed);",
                         "mt::hook.store(&VulkanCommandProcessor::MemexportTouchHook", "global_critical_region::Acquire();",
                         "xbox360ps5::memexport_touch::arming = true;",
                         "memory_->EnablePhysicalMemoryAccessCallbacks(r.first, r.second, false, true);",
                         "xbox360ps5::memexport_touch::arming = false;", "rp_tracker_.OnReadback(shader, ranges, reason,",
                         "ExportReadbackSelftest("}),
         "the arming: fix 277's probe-only watches, then the tracker");
  Expect(InOrder(vk, {"if (XE_UNLIKELY(rp_on_)) {", "rp_tracker_.OnSwap(xbox360ps5::frame_cost::NowNs());  // fix 289"},
                 vk.find("closed_frame_submissions_[(frame_current_++) % kMaxFramesInFlight] =")),
         "the swap marks the frame's end");
  const std::string drain = Body(vk, "void VulkanCommandProcessor::MemexportTouchDrain() {");
  Expect(InOrder(drain, {"mt_tracker_.OnEvent(e);", "if (rp_on_) {", "rp_tracker_.OnEvent(e);  // fix 289",
                         "mt_tracker_.AddDrops(ring_drops);", "rp_tracker_.AddDrops(ring_drops);  // fix 289"}),
         "fix 277's ring feeds both");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::ExportReadbackRefresh() {");
  Expect(InOrder(refresh, {"now - rp_checked_ < std::chrono::seconds(1)",
                           "rt::LoadSwitch(XBOX360PS5_DATA_ROOT \"/export-readback.txt\", &from);",
                           "XELOGW(\"{}\", rt::SwitchLine(rp_settings_, from));", "rp_tracker_ = rt::Tracker();",
                           "\"Export readback probe (fix 289): off by itself after {} s (\\\"for\\\"); change \"",
                           "rp_on_ = rp_settings_.probe;", "rp_tracker_.TakeSelftestLine();",
                           "rp_tracker_.Lines(window, map_pc)"}),
         "the refresh: once a second, the line at a change, the period's lines");
  Expect(InOrder(vk, {"MemexportTouchRefresh();  // fix 277: the probe's switch and lines",
                      "ExportReadbackRefresh();  // fix 289: the switch and the probe's lines"},
                 vk.find("bool VulkanCommandProcessor::EndSubmission(bool is_swap) {")),
         "read at every submission end, after fix 277's");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX289
  CheckWords();
  CheckJoin();
  CheckTracker();
  CheckTree();
  if (failures) {
    std::printf("check-export-readback-touch: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: export readback probe and small batch (fix 289)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("289-export-readback-touch") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 289 but readback_touch.hpp is missing\n");
    return 1;
  }
  std::printf("skipped: fix 289 not in this tree\n");
  return 0;
#endif
}
