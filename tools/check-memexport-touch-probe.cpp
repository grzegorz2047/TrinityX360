// SPDX-License-Identifier: MIT
// Fix 277 (xbox360ps5/memexport_touch_probe.hpp): after each close of a fix 235 period, does the
// CPU touch the delivered bytes before the next close? Measure-only. Checked here:
//  (a) memexport-touch.txt: on/off/1/0, sample, for, period, selftest, clamps, comments, CR LF,
//      any case, unknown and malformed words counted, defaults off;
//  (b) read-watch ownership: a page the probe armed alone is the probe's, any other arming makes
//      it shared; a run of pages is "probe only" when every read-watched page in it is the
//      probe's, across 64-page blocks;
//  (c) the ring: order, wrap, a full ring drops and counts;
//  (d) where a touch falls: inside exported bytes, on a watched 16 KiB page (also through the
//      4 KiB-offset view) but outside them, elsewhere;
//  (e) the tracker: periods touched before the next period's first export, only after it, or
//      untouched until the next close; the first-touch delay buckets; first touch a write; late
//      events and forced triggers left out; pieces and bytes touched; the PCs; the lines;
//  (f) the selftest proves the detector on a real pending range: fix 235's own Batch makes the
//      pieces, the selftest address is inside the largest one (not a header page), a host read
//      there is reported as "seen ... the detector works", a missing one as "NOT seen";
//  (g) the assembled tree: the fault path hears the probe only on its pages and fix 91's read
//      callbacks never see the probe's faults; arming after fix 235's delivery, behind the
//      switch; the open hook; the hook and drain on the GPU thread; nothing else changed.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 277, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_touch_probe.hpp")
#include "xbox360ps5/memexport_touch_probe.hpp"
#define HAVE_FIX277 1
#else
#define HAVE_FIX277 0
#endif
#if HAVE_FIX277 && __has_include("xbox360ps5/memexport_batch.hpp") && \
    __has_include("xenia/gpu/memexport_cpu.h")
#include "xbox360ps5/memexport_batch.hpp"
#define HAVE_FIX235 1
#else
#define HAVE_FIX235 0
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
  return s.str();
}

#if HAVE_FIX277
namespace mt = xbox360ps5::memexport_touch;

mt::Settings P(const std::string& text) { return mt::Parse(text.data(), text.size()); }

void CheckParse() {
  const mt::Settings d = P("");
  Expect(!d.on && d.sample == 1 && d.for_s == 600 && d.period_s == 30 && d.selftest == 0 &&
             d.not_understood == 0,
         "(a) defaults: off, sample 1, for 600, period 30");
  Expect(P("on").on && P("1").on && P("ON\r\n").on && !P("on off").on && !P("0").on,
         "(a) on/off/1/0, the last one wins, any case, CR LF");
  const mt::Settings s = P("on sample 4 for 0 period 10 selftest 7 # sample 9\nfast\n");
  Expect(s.on && s.sample == 4 && s.for_s == 0 && s.period_s == 10 && s.selftest == 7 &&
             s.not_understood == 1,
         "(a) words, a comment to the end of the line, an unknown word counted");
  const mt::Settings c = P("on sample 0 for 999999 period 1 selftest 3");
  Expect(c.sample == 1 && c.for_s == 86400 && c.period_s == 5 && c.selftest == 3,
         "(a) clamps: sample >= 1, for <= 86400, period 5-600");
  const mt::Settings m = P("on sample x period -3");
  Expect(m.on && m.sample == 1 && m.period_s == 30 && m.not_understood == 4,
         "(a) a malformed number keeps the default and both words count as not understood");
  Expect(P("on\tsample\t2").sample == 2 && P("On Sample 3#c").sample == 3,
         "(a) tabs and a '#' right after a word");
  Expect(P("on selftest 5") != P("on selftest 6") && P("on") == P("on"),
         "(a) a new selftest value is a change");
}

void CheckOwnership() {
  // ProbeBitAfterArm.
  Expect(mt::ProbeBitAfterArm(false, false, true) && mt::ProbeBitAfterArm(false, true, true),
         "(b) the probe arming an unwatched page owns it");
  Expect(!mt::ProbeBitAfterArm(true, false, true) && mt::ProbeBitAfterArm(true, true, true),
         "(b) the probe arming a page fix 91 watches leaves it shared; its own stays its own");
  Expect(!mt::ProbeBitAfterArm(false, true, false) && !mt::ProbeBitAfterArm(true, true, false),
         "(b) any other arming makes the page shared");
  // Ownership over runs, 64 pages a block.
  std::vector<uint64_t> read(4, 0), probe(4, 0);
  auto R = [&](uint32_t b) { return read[b]; };
  auto Q = [&](uint32_t b) { return probe[b]; };
  mt::Owners o = mt::Ownership(R, Q, 10, 12);
  Expect(!o.any_read && !o.all_probe && !o.any_probe, "(b) nothing read-watched");
  read[0] = uint64_t(1) << 11;
  probe[0] = uint64_t(1) << 11;
  o = mt::Ownership(R, Q, 10, 12);
  Expect(o.any_read && o.all_probe && o.any_probe, "(b) the probe's page alone: probe only");
  read[0] |= uint64_t(1) << 12;  // fix 91's page next to it
  o = mt::Ownership(R, Q, 10, 12);
  Expect(o.any_read && !o.all_probe && o.any_probe, "(b) with fix 91's page: shared");
  o = mt::Ownership(R, Q, 11, 11);
  Expect(o.all_probe, "(b) only the probe's page in the run");
  o = mt::Ownership(R, Q, 13, 20);
  Expect(!o.any_read, "(b) bits outside the run do not count");
  read.assign(4, 0);
  probe.assign(4, 0);
  read[1] = uint64_t(1) << 63;
  probe[1] = uint64_t(1) << 63;
  read[2] = 1;
  probe[2] = 1;
  o = mt::Ownership(R, Q, 127, 128);
  Expect(o.all_probe && o.any_probe, "(b) across a block boundary");
  probe[2] = 0;
  o = mt::Ownership(R, Q, 127, 128);
  Expect(!o.all_probe && o.any_probe, "(b) across a block boundary, the second page shared");
  probe[0] = ~uint64_t(0);  // stale probe bits on unwatched pages mean nothing
  o = mt::Ownership(R, Q, 0, 5);
  Expect(!o.any_read && !o.any_probe, "(b) a probe bit without a read watch is ignored");
}

// A model of PhysicalHeap's read watches with two arming parties (fix 91 and the probe) and the
// dispatch TriggerCallbacks does: fix 91 hears exactly what it would hear without the probe, and
// the probe hears only faults on pages it armed alone.
void CheckDispatchModel() {
  struct Pages {
    std::vector<uint64_t> read = std::vector<uint64_t>(2, 0), probe = std::vector<uint64_t>(2, 0);
    void Arm(uint32_t page, bool by_probe) {
      uint64_t& r = read[page >> 6];
      uint64_t& p = probe[page >> 6];
      const uint64_t bit = uint64_t(1) << (page & 63);
      p = (p & ~bit) | (mt::ProbeBitAfterArm((r & bit) != 0, (p & bit) != 0, by_probe) ? bit : 0);
      r |= bit;
    }
    mt::Dispatch Fault(uint32_t page) {
      const mt::Owners o = mt::Ownership([&](uint32_t b) { return read[b]; },
                                         [&](uint32_t b) { return probe[b]; }, page, page);
      read[page >> 6] &= ~(uint64_t(1) << (page & 63));  // one-shot
      return mt::WhoHears(o, true);
    }
  };
  // Without the probe: fix 91's pages only.
  Pages without;
  without.Arm(3, false);
  without.Arm(70, false);
  // With the probe arming 3 (fix 91's already), 5, 70 (before fix 91 arms it again) and 90.
  Pages with;
  with.Arm(3, false);
  with.Arm(3, true);
  with.Arm(5, true);
  with.Arm(70, true);
  with.Arm(70, false);
  with.Arm(90, true);
  const uint32_t pages[] = {3, 5, 70, 90, 100};
  for (const uint32_t page : pages) {
    const mt::Dispatch a = without.Fault(page);
    const mt::Dispatch b = with.Fault(page);
    Expect(a.others == b.others,
           "(b) fix 91 hears page " + std::to_string(page) + " exactly as without the probe");
    const bool probe_alone = page == 5 || page == 90;
    Expect(b.probe == probe_alone,
           "(b) the probe hears page " + std::to_string(page) + " only if it armed it alone");
  }
  Expect(!mt::WhoHears(mt::Owners{}, true).others && !mt::WhoHears(mt::Owners{}, true).probe,
         "(b) the probe never used: nothing changes (Owners{} is what memory.cc passes)");
  mt::Owners shared;
  shared.any_read = true;
  shared.any_probe = true;
  Expect(mt::WhoHears(shared, true).others && mt::WhoHears(shared, true).probe,
         "(b) a run with a probe page and a fix 91 page: both hear it, fix 91 as without the probe");
}

void CheckSwitchFile() {
  std::string from;
  const mt::Settings none = mt::LoadSwitch("no-such-dir-277/memexport-touch.txt", &from);
  Expect(!none.on && from == "the default (no file)", "(a) no file: off");
  const char* path = "check-memexport-touch-277.txt";
  if (FILE* f = std::fopen(path, "wb")) {
    std::fputs("on sample 2\r\nselftest 1 # test\r\n", f);
    std::fclose(f);
    const mt::Settings s = mt::LoadSwitch(path, &from);
    Expect(s.on && s.sample == 2 && s.selftest == 1 && from == path, "(a) the file is read");
    std::remove(path);
  }
}

void CheckRing() {
  mt::Ring ring;
  for (uint32_t i = 0; i < 10; ++i) {
    mt::Event e;
    e.address = i;
    Expect(ring.Push(e), "(c) push");
  }
  std::vector<uint32_t> got;
  ring.Take([&](const mt::Event& e) { got.push_back(e.address); });
  Expect(got.size() == 10 && got.front() == 0 && got.back() == 9, "(c) in order");
  for (uint32_t i = 0; i < mt::Ring::kSize + 5; ++i) {
    mt::Event e;
    e.address = 100 + i;
    ring.Push(e);
  }
  Expect(ring.TakeDrops() == 5 && ring.TakeDrops() == 0, "(c) a full ring drops and counts");
  got.clear();
  ring.Take([&](const mt::Event& e) { got.push_back(e.address); });
  Expect(got.size() == mt::Ring::kSize && got.front() == 100 &&
             got.back() == 100 + mt::Ring::kSize - 1,
         "(c) wrapped, the oldest kept");
}

void CheckPlace() {
  std::vector<mt::Range> pieces = {{0x03A44380, 0x8C000}, {0x03B00000, 0x100}};
  size_t piece = 99;
  Expect(mt::PlaceOf(pieces, 0x03A44380, &piece) == mt::kInside && piece == 0,
         "(d) the first byte is inside");
  Expect(mt::PlaceOf(pieces, 0x03A44380 + 0x8C000 - 1, &piece) == mt::kInside,
         "(d) the last byte is inside");
  Expect(mt::PlaceOf(pieces, 0x03A44000, &piece) == mt::kPageOnly && piece == 0,
         "(d) the header of the first 16 KiB page is the same page, outside the bytes");
  Expect(mt::PlaceOf(pieces, 0x03A44380 + 0x8C000, &piece) == mt::kPageOnly,
         "(d) right after the bytes, same page");
  Expect(mt::PlaceOf(pieces, 0x03A43800, &piece) == mt::kPageOnly,
         "(d) 4 KiB before the page (the 0xE0000000 view's offset) counts as the page");
  Expect(mt::PlaceOf(pieces, 0x03A3F000, &piece) == mt::kElsewhere, "(d) further away");
  Expect(mt::PlaceOf(pieces, 0x03B00080, &piece) == mt::kInside && piece == 1,
         "(d) the second piece");
  Expect(mt::PlaceOf(pieces, 0x10000000, &piece) == mt::kElsewhere, "(d) elsewhere");
}

mt::Event Ev(uint32_t address, bool write, uint8_t kind, uint64_t ns, uint64_t pc = 0x1000,
             bool fault = true) {
  mt::Event e;
  e.address = address;
  e.write = write;
  e.kind = kind;
  e.ns = ns;
  e.host_pc = pc;
  e.fault = fault;
  return e;
}

std::string MapPc(uint64_t pc) {
  char b[32];
  std::snprintf(b, sizeof(b), "pc%llX", static_cast<unsigned long long>(pc));
  return b;
}

void CheckTracker() {
  mt::Tracker t;
  const std::vector<mt::Range> pieces = {{0x03A44380, 0x8C000}, {0x01B1A000, 0x4000}};
  const uint64_t ms = 1000000;
  // Period 1: closed at 10 ms, the next period opens at 11 ms, the CPU reads inside at 10.03 ms.
  t.OnClose(pieces, true, true, 10 * ms);
  t.OnEvent(Ev(0x03A50000, false, mt::kGuest, 10 * ms + 30000, 0xAA));
  t.OnOpen(11 * ms);
  t.OnOpen(12 * ms);  // only the first export after the close counts
  t.OnEvent(Ev(0x03A44000, false, mt::kGuest, 11 * ms + 500000));  // header page
  t.OnEvent(Ev(0x01B1A010, true, mt::kGuest, 13 * ms, 0xBB));
  t.OnEvent(Ev(0x03A50000, false, mt::kGuest, 9 * ms));                 // before the close
  t.OnEvent(Ev(0x03A50000, true, mt::kHost, 13 * ms, 0, false));        // forced
  t.OnEvent(Ev(0x20000000 - 4, false, mt::kGuest, 13 * ms));            // elsewhere
  // Period 2 (closes period 1): a write first, after the next open, 2 ms after the close.
  t.OnClose(pieces, true, true, 20 * ms);
  t.OnOpen(21 * ms);
  t.OnEvent(Ev(0x03A50004, true, mt::kGuest, 22 * ms, 0xAA));
  // Period 3: not armed (sample), then period 4 untouched, then a non-COHER close ends it.
  t.OnClose(pieces, true, false, 30 * ms);
  t.OnEvent(Ev(0x03A50000, false, mt::kGuest, 31 * ms));  // no armed period: late
  t.OnClose(pieces, false, true, 40 * ms);
  t.OnClose(pieces, false, false, 50 * ms);
  const mt::Window& w = t.window();
  Expect(w.closes == 5 && w.coher_closes == 3 && w.armed == 3, "(e) closes, COHER, armed");
  Expect(w.touched_before_open == 1 && w.touched_after_open == 1 && w.untouched == 1,
         "(e) before the next open / only after it / untouched");
  Expect(w.written_inside == 1, "(e) first inside touch a write");
  Expect(w.gap[mt::GapBucket(30000)] == 1 && mt::GapBucket(30000) == 0 &&
             w.gap[mt::GapBucket(2 * ms)] == 1 && mt::GapBucket(2 * ms) == 3,
         "(e) first-touch delays: 30 us and 2 ms");
  Expect(mt::GapBucket(50999) == 0 && mt::GapBucket(51000) == 1 && mt::GapBucket(1000999) == 2 &&
             mt::GapBucket(1001000) == 3 && mt::GapBucket(4001000) == 4 &&
             mt::GapBucket(50000999) == 5 && mt::GapBucket(50001000) == 6,
         "(e) bucket edges (whole microseconds)");
  Expect(w.reads_inside == 1 && w.writes_inside == 2 && w.page_only == 1 && w.elsewhere == 1 &&
             w.late == 2 && w.forced == 1,
         "(e) reads, writes, page only, elsewhere, late, forced");
  Expect(w.pieces_touched == 3 && w.bytes_in_touched_pieces == 2u * 0x8C000 + 0x4000,
         "(e) pieces touched once per period");
  Expect(w.by_kind[mt::kGuest] == 3 && w.by_kind[mt::kHost] == 0, "(e) by thread");
  Expect(w.armed_pieces == 6 && w.armed_bytes == 3u * (0x8C000 + 0x4000), "(e) armed bytes");
  t.AddArmCost(3 * ms);
  t.AddDrainCost(ms);
  t.AddDrops(2);
  const std::vector<std::string> lines = t.Lines(30.0, 2, MapPc);
  Expect(lines.size() == 3, "(e) three lines with PCs");
  if (lines.size() == 3) {
    Expect(lines[0] ==
               "Memexport touch probe (fix 277), last 30 s: 5 closes (COHER 3), 3 armed (1 in 2; "
               "6 pieces, 1.7 MiB); the CPU inside exported bytes before the next close: 1 "
               "periods before the next period's first export, 1 only after it, 1 untouched; "
               "first touch a write in 1; first inside touch after the close: <=50 us 1, "
               "50-200 us 0, 0.2-1 ms 0, 1-4 ms 1, 4-16 ms 0, 16-50 ms 0, >50 ms 0",
           "(e) line 1 word for word: " + lines[0]);
    Expect(lines[1] ==
               "Memexport touch probe (fix 277), last 30 s: pieces touched 3 of 6 (1.1 of 1.7 "
               "MiB; the first touch of each 16 KiB page only); inside reads 1, writes 2 (guest "
               "3, host 0, GPU thread 0); same page outside the bytes 1, elsewhere 1, before "
               "the close 2, not faults 1; cost: arming 0.10 ms/s (1 calls), 0 faults/s, "
               "draining 0.03 ms/s, ring drops 2",
           "(e) line 2 word for word: " + lines[1]);
    Expect(lines[2] ==
               "Memexport touch probe (fix 277), last 30 s: who touched inside: pcAA (guest) r "
               "1 w 1, pcBB (guest) r 0 w 1; 0 others",
           "(e) line 3 word for word: " + lines[2]);
  }
  Expect(t.window().closes == 0 && t.window().pcs.empty(), "(e) the window starts over");
}

#if HAVE_FIX235
namespace mb = xbox360ps5::memexport_batch;
#endif

void CheckSelftest() {
  // The pieces as fix 235 makes them, when it is there: Halo's three ranges.
  std::vector<mt::Range> pieces;
#if HAVE_FIX235
  mb::Batch batch;
  const mb::Range ranges[] = {{0x03A44380, 0x8C000}, {0x1FC02000, 0x2000}, {0x01B1A000, 0x4000}};
  batch.Add(ranges, 3, 1, nullptr);
  for (const mb::Piece& p : batch.pieces()) pieces.push_back({p.start, p.length});
  Expect(!pieces.empty() && batch.Overlaps(0x03A44380, 4), "(f) fix 235's Batch has the ranges");
#else
  pieces = {{0x03A44380, 0x8C000}, {0x1FC02000, 0x2000}, {0x01B1A000, 0x4000}};
#endif
  const uint32_t address = mt::SelftestAddress(pieces);
  size_t piece = 0;
  Expect(address != UINT32_MAX && mt::PlaceOf(pieces, address, &piece) == mt::kInside &&
             pieces[piece].length >= 0x8C000 && (address & 0x3FFF) != 0 &&
             address != 0x1FC02000,
         "(f) the selftest reads inside the largest pending piece, not 236's 1FC02000");
#if HAVE_FIX235
  Expect(batch.Overlaps(address, 1), "(f) fix 235 itself calls that byte pending");
#endif
  Expect(mt::SelftestAddress({}) == UINT32_MAX, "(f) no pieces, no selftest");
  const uint64_t ms = 1000000;
  {
    mt::Tracker t;
    t.OnClose(pieces, true, true, 10 * ms);
    t.ArmSelftest(address, 10 * ms + 1000);
    Expect(t.selftest_pending() && t.TakeSelftestLine().empty(), "(f) pending, no line yet");
    t.OnEvent(Ev(address, false, mt::kHost, 10 * ms + 42000));
    char want[300];
    std::snprintf(want, sizeof(want),
                  "Memexport touch probe (fix 277): selftest read %08X inside piece %08X/%u "
                  "seen: read, host thread, inside, 42.0 us after the close; the detector works",
                  address, pieces[piece].start, pieces[piece].length);
    const std::string line = t.TakeSelftestLine();
    Expect(line == want, "(f) seen: " + line);
    Expect(t.window().reads_inside == 0 && t.window().pcs.empty(),
           "(f) the selftest's read is not the game's");
    Expect(t.TakeSelftestLine().empty(), "(f) the line once");
  }
  {
    mt::Tracker t;
    t.OnClose(pieces, true, true, 10 * ms);
    t.ArmSelftest(address, 10 * ms);
    t.ExpireSelftest(11 * ms, 2000 * ms);
    Expect(t.selftest_pending(), "(f) not given up before 2 s");
    t.ExpireSelftest(2011 * ms, 2000 * ms);
    char want[300];
    std::snprintf(want, sizeof(want),
                  "Memexport touch probe (fix 277): selftest read %08X (inside) NOT seen within "
                  "2 s: the detector does not work here, do not trust its zeros",
                  address);
    Expect(t.TakeSelftestLine() == want, "(f) not seen");
  }
  {
    mt::Tracker t;  // seen, but as a write from a guest thread: not a proof
    t.OnClose(pieces, true, true, 10 * ms);
    t.ArmSelftest(address, 10 * ms);
    t.OnEvent(Ev(address, true, mt::kGuest, 10 * ms + 5000));
    const std::string line = t.TakeSelftestLine();
    Expect(line.find("UNEXPECTED, do not trust this probe") != std::string::npos,
           "(f) the wrong kind of touch is no proof: " + line);
  }
  uint32_t counter = 0;
  int armed = 0;
  for (int i = 0; i < 12; ++i) armed += mt::ArmThisClose(counter, 4) ? 1 : 0;
  Expect(armed == 3, "(f) sample 4 arms 1 close in 4");
  counter = 0;
  armed = 0;
  for (int i = 0; i < 5; ++i) armed += mt::ArmThisClose(counter, 0) ? 1 : 0;
  Expect(armed == 5, "(f) sample 0 or 1 arms every close");
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(g) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string mem = ReadText(".deps/xenia-canary/src/xenia/memory.cc");
  const std::string memh = ReadText(".deps/xenia-canary/src/xenia/memory.h");
  const std::string mmio = ReadText(".deps/xenia-canary/src/xenia/cpu/mmio_handler.cc");
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vkh =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  Expect(!mem.empty() && !memh.empty() && !mmio.empty() && !vk.empty() && !vkh.empty(),
         "(g) the assembled tree's files");
  Expect(memh.find("uint64_t probe_read = 0;") != std::string::npos,
         "(g) SystemPageFlagsBlock has the probe-only bit");
#if __has_include("xbox360ps5/memexport_wait_touch.hpp")
  // With fix 278, both owners are recorded (BitsAfterArm); its own check covers the dispatch.
  InOrder(mem,
          {"if constexpr (enable_data_providers) {", "xbox360ps5::memexport_touch::BitsAfterArm(",
           "xbox360ps5::memexport_touch::arming);", "page_flags_block.probe_read =",
           "page_flags_block.other_read =",
           "if ((page_flags_block.notify_on_read & page_flags_bit) == 0) {"},
          "EnableAccessCallbacks records who armed each page (fix 278)");
#else
  InOrder(mem,
          {"if constexpr (enable_data_providers) {", "const uint64_t mt_bit_after =",
           "xbox360ps5::memexport_touch::ProbeBitAfterArm(",
           "xbox360ps5::memexport_touch::arming)", "page_flags_block.probe_read =",
           "if ((page_flags_block.notify_on_read & page_flags_bit) == 0) {"},
          "EnableAccessCallbacks marks the probe's own pages, any other arming shares them");
#endif
  const std::string trig = Body(mem, "bool PhysicalHeap::TriggerCallbacks(");
  InOrder(trig,
          {"if (!is_write) {", "const xbox360ps5::memexport_touch::Owners mt_owners =",
           "if (!mt_owners.all_probe) {",
           "for (auto read_callback : memory_->physical_memory_read_callbacks_) {",
           "MemexportTouchNotify(mt_owners, heap_relative_address + physical_address_offset, false,",
           "!unwatch_exact_range);", "// Downgrade each read-watched page"},
          "a read fault: fix 91's callbacks only off the probe's own pages, then the probe");
  InOrder(trig,
          {"// Fix 91i (issue 14)", "const xbox360ps5::memexport_touch::Owners mt_owners =",
           "if (!mt_owners.all_probe &&", "xbox360ps5::readback_keys::AnyPage(",
           "xbox360ps5::read_watch_writes.fetch_add(1",
           "MemexportTouchNotify(mt_owners, heap_relative_address + physical_address_offset, true,",
           "!caller_exact);", "for (auto invalidation_callback :"},
          "a write into a read-watched page: fix 91i's count and callbacks only off the probe's "
          "pages; the invalidation callbacks as before");
  Expect(mem.find("xbox360ps5::memexport_touch::used.load(std::memory_order_relaxed)") !=
             std::string::npos,
         "(g) until the probe was used, the fault path does one relaxed load");
  InOrder(mmio,
          {"if (!range) {", "auto lock = global_critical_region_.Acquire();",
           "xbox360ps5::memexport_touch::fault_host_pc.store(uint64_t(ex->pc())",
           "access_violation_callback_("},
          "the fault's host PC is kept under the lock for the hook");
  const std::string flush = Body(vk, "void VulkanCommandProcessor::FlushMemexportBatch(uint32_t cause) {");
  InOrder(flush,
          {"mb::MergePiece(", "std::vector<uint32_t> cpu_writes;",
           "if (XE_UNLIKELY(mt_on_)) {", "MemexportTouchAfterClose(pieces, cause);", "}",
           "mb_batch_.Reset();"},
          "after fix 235's delivery and before its reset, behind the switch");
  const std::string after = Body(vk, "void VulkanCommandProcessor::MemexportTouchAfterClose(");
  InOrder(after,
          {"mt::ArmThisClose(mt_counter_, mt_settings_.sample)",
           "mt::used.store(true", "xbox360ps5::memexport_touch::arming = true;",
           "memory_->EnablePhysicalMemoryAccessCallbacks(r.start, r.length, false, true);",
           "xbox360ps5::memexport_touch::arming = false;",
           "mt_tracker_.OnClose("},
          "the arming: 1 close in N, under the lock, the probe's flag around it");
  Expect(after.find("FlushMemexportBatch") == std::string::npos &&
             after.find("mb_settings_") == std::string::npos &&
             after.find("shared_memory_") == std::string::npos,
         "(g) the probe closes, switches and invalidates nothing");
  InOrder(vk,
          {"if (mb_batch_.empty()) {", "if (XE_UNLIKELY(mt_on_)) {",
           "mt_tracker_.OnOpen(xbox360ps5::frame_cost::NowNs());", "mb_batch_.Add("},
          "the next period's first export is noted");
  InOrder(vk,
          {"MemexportBatchRefresh();  // fix 235: the switch and the line",
           "MemexportTouchRefresh();  // fix 277"},
          "the switch and the lines once a second, at the end of a submission");
  Expect(vkh.find("xbox360ps5::memexport_touch::Tracker mt_tracker_;") != std::string::npos &&
             vkh.find("bool mt_on_ = false;") != std::string::npos,
         "(g) the GPU thread's members, off by default");
  Expect(mem.find("memexport-touch.txt") == std::string::npos &&
             vk.find("mt::LoadSwitch(XBOX360PS5_DATA_ROOT \"/memexport-touch.txt\", &from)") !=
                 std::string::npos &&
             vk.find("std::fopen(XBOX360PS5_DATA_ROOT \"/memexport-touch") == std::string::npos,
         "(g) the switch is read in one place (LoadSwitch), on the GPU thread");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX277
  CheckParse();
  CheckOwnership();
  CheckDispatchModel();
  CheckSwitchFile();
  CheckRing();
  CheckPlace();
  CheckTracker();
  CheckSelftest();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-touch-probe: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: memexport touch probe (fix 277)%s\n",
              HAVE_FIX235 ? "" : " (fix 235's Batch not in this tree)");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("277-memexport-touch-probe") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 277 but memexport_touch_probe.hpp is missing\n");
    return 1;
  }
  std::printf("check-memexport-touch-probe: fix 277 left out, nothing to check\n");
  return 0;
#endif
}
