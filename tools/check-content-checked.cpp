// SPDX-License-Identifier: MIT
// Fix 125 (xenia/gpu/content_check_policy.h, shared_memory.cc): pinned units the guest keeps
// rewriting are compared by content at each part of the ring instead of being protected after
// every upload. The Sims 3 in live mode with Optimized video memory (1.0.5-work-fix121,
// research/sims3-121boost): 8,506 protections a second on the GPU thread (321 ms/s) and 6,277
// write faults a second (236 ms/s), mostly texture pages rewritten every frame.
//  (a) the policy: when a pinned unit starts being checked (heat, GPU-written data, the cap),
//      when it goes back to being watched;
//  (b) a model of one 4 KiB texture unit over 600 frames, written every frame for 300 and then
//      left alone: protection changes and faults before, hashes and changes found after; every
//      change reaches the GPU copy before the next part of the ring reads it, as before; after
//      the writes stop it is watched again;
//  (c) the assembled tree: the setting, the heat of pinned units on a fault, no watch for
//      checked units in MakeRangeValid but their hash before the copy, GPU-written data never
//      checked, the check at each part of the ring (invalidate and fire the watches), aging back
//      to watched, the counters' line.
// Fix 216 (xenia/gpu/content_check_placement.h): the check runs at the first reader of the GPU
// copy in each part of the ring (a draw, a resolve, the swap, any other request) instead of at
// the part's start, and a part with no reader is not hashed (The Sims 3: about 6 hashes of each
// of ~1,500 units a frame, 4.4-5.1 ms, research/sims3-perf-108).
//  (d) content-checked.txt's words ("at part start" brings back fix 125's placement);
//  (e) the part gate: one check per part, at its first reader, skipped parts counted, fix 125's
//      placement through the switch;
//  (f) a model of a checked unit over parts of the ring with and without readers, guest writes
//      between parts and inside them, with both placements: a part with no reader is not
//      hashed, every read comes after its part's check, a write between parts is found before
//      the next part's first read (no read older than its part's publication, fix 87's rule),
//      and the first-reader placement never reads older bytes than fix 125's;
//  (g) the assembled tree: the part's start only makes the check due, draws, resolves and the
//      swap run it before anything else, RequestRange before its validity bits and caches,
//      every reader of the GPU copy in the Vulkan command processor sits behind one of those
//      hooks (UpdateBindings' texture views reached only from a draw), the switch file and its
//      line (on or off with fix 125's checks), the counters' line.
// Without fix 216 (--skip-fix 216) (d)-(g) are left out and (c) expects fix 125's wiring.
// The tree part runs from the assembled 1.0.2 tree's root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "xenia/gpu/content_check_policy.h"
#if __has_include("xenia/gpu/content_check_placement.h")
#include "xenia/gpu/content_check_placement.h"
#define FIX216 1
#else
#define FIX216 0
#endif

namespace {

namespace cc = xe::gpu::content_check;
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

void CheckPolicy() {
  Expect(!cc::StartChecking(false, false, cc::kHeatToCheck - 1, 0), "below the heat: still watched");
  Expect(cc::StartChecking(false, false, cc::kHeatToCheck, 0), "at the heat: checked by content");
  Expect(!cc::StartChecking(true, false, 255, 0), "GPU-written data is never checked");
  Expect(!cc::StartChecking(false, true, 255, 0), "an already checked unit is not started again");
  Expect(!cc::StartChecking(false, false, 255, cc::kMaxCheckedUnits), "the cap holds");
  Expect(cc::StopChecking(1) && !cc::StopChecking(2), "cooled below 2: watched again");
}

// The model: frames of 4 parts of the ring each; the guest writes the unit before the frame's
// second part when `written(frame)`; every part's draws read it.
struct Costs {
  int protections = 0, faults = 0, hashes = 0, changes_found = 0, stale_reads = 0;
  bool checked_at_end = false;
};
template <class Written>
Costs Model(bool content_checks, int frames, Written written) {
  Costs c;
  uint8_t heat = 0;
  bool checked = false, valid = false, protected_now = false;
  uint32_t guest = 0, gpu = 0, hashed = 0;  // the bytes' "version"
  for (int frame = 0; frame < frames; ++frame) {
    if (frame && frame % 120 == 0) {
      heat >>= 1;  // AgeUnwatchedPages
      if (checked && cc::StopChecking(heat)) {
        checked = false;
        valid = false;  // invalidated once, watched from its next upload
      }
    }
    for (int part = 0; part < 4; ++part) {
      if (part == 1 && written(frame)) {
        ++guest;
        if (protected_now) {  // the write faults: unprotect, invalidate, heat
          ++c.faults;
          ++c.protections;
          protected_now = false;
          valid = false;
          if (heat < 255) ++heat;
          if (content_checks && cc::StartChecking(false, checked, heat, 0)) checked = true;
        }
      }
      if (checked && valid) {  // CheckContentUnits at the part's start
        ++c.hashes;
        if (guest != hashed) {
          ++c.changes_found;
          valid = false;
          heat = cc::HeatOnChange(heat);
        }
      }
      // The part's draws request the unit.
      if (!valid) {
        if (checked) {
          hashed = guest;  // MakeRangeValid: hashed before the copy, no watch
        } else {
          ++c.protections;  // protected before the copy
          protected_now = true;
        }
        gpu = guest;
        valid = true;
      }
      if (gpu != guest) ++c.stale_reads;
    }
  }
  c.checked_at_end = checked;
  return c;
}

void CheckModel() {
  const auto busy_then_idle = [](int frame) { return frame < 300; };
  const Costs before = Model(false, 900, busy_then_idle), after = Model(true, 900, busy_then_idle);
  std::printf("one texture unit written in the first 300 of 900 frames: watched %d protection changes and %d faults; "
              "content-checked %d protection changes, %d faults, %d hashes, %d changes found\n",
              before.protections, before.faults, after.protections, after.faults, after.hashes,
              after.changes_found);
  Expect(before.faults == 300 && before.protections == 601, "watched: a fault and two protection changes per write");
  Expect(after.faults == cc::kHeatToCheck, "checked: faults only until it heats up");
  Expect(after.changes_found >= 300 - cc::kHeatToCheck - 1, "checked: every later write is found by its hash");
  Expect(after.protections < 20, "checked: hardly any protection changes");
  Expect(before.stale_reads == 0 && after.stale_reads == 0,
         "no part of the ring reads bytes older than the guest wrote before it");
  Expect(!after.checked_at_end, "after the writes stop it is watched again");
  Expect(cc::HeatOnChange(cc::kHeatWhileChecked) == cc::kHeatWhileChecked && cc::HeatOnChange(0) == 1,
         "a change warms a checked unit up to kHeatWhileChecked");
  const Costs rare = Model(true, 600, [](int frame) { return frame % 100 == 0; });
  Expect(rare.faults == 6 && rare.hashes == 0, "a unit written now and then stays watched");
}

void CheckTree() {
  const std::string gpu = ".deps/xenia-canary/src/xenia/gpu/";
  const std::string sm = Read(gpu + "shared_memory.cc"), smh = Read(gpu + "shared_memory.h");
  Expect(sm.find("DEFINE_bool(gpu_content_checked_units, true,") != std::string::npos &&
             sm.find("return UnwatchedPagesEnabled() && cvars::gpu_content_checked_units;") != std::string::npos,
         "the setting, on with the unwatched units");
  const size_t note = sm.find("void SharedMemory::NoteCpuWrite(");
  const size_t note_end = sm.find("void SharedMemory::ForgetUnwatched(", note);
  const std::string note_body = note != std::string::npos && note_end != std::string::npos ? sm.substr(note, note_end - note) : "";
  Expect(note_body.find("if (UnitBit(pinned_bits_, unit)) {") < note_body.find("content_check::StartChecking(") &&
             note_body.find("system_page_flags_valid_and_gpu_written_") != std::string::npos,
         "a fault heats a pinned unit and may start its check, not for GPU-written data");
  const size_t forget = sm.find("void SharedMemory::ForgetUnwatched(");
  Expect(forget != std::string::npos && sm.find("ClearUnitBit(checked_bits_, unit);  // fix 125", forget) <
                                            sm.find("void SharedMemory::PinWatched(", forget),
         "the guest's own protection change forgets the check");
  const size_t make = sm.find("void SharedMemory::MakeRangeValid(");
  const size_t make_end = sm.find("void SharedMemory::UnlinkWatchRange(", make);
  const std::string make_body = make != std::string::npos && make_end != std::string::npos ? sm.substr(make, make_end - make) : "";
  Expect(make_body.find("if (written_by_gpu) {") != std::string::npos &&
             make_body.find("ClearUnitBit(checked_bits_, unit);") != std::string::npos,
         "GPU-written data is watched as before");
  Expect(make_body.find("!UnitBit(checked_bits_, unit);") != std::string::npos &&
             make_body.find("unit_hash_[unit] = XXH3_64bits(") != std::string::npos,
         "a checked unit gets no watch and its hash at the upload");
  const size_t check = sm.find("void SharedMemory::CheckContentUnits() {");
  const std::string check_body = check != std::string::npos ? sm.substr(check, 3500) : "";
  Expect(check_body.find("if (hash != unit_hash_[unit]) {") != std::string::npos &&
             check_body.find("FireWatches(unit, unit, false);") != std::string::npos &&
             check_body.find("request_cache_.Invalidate();") != std::string::npos,
         "a changed unit is invalidated and its watches fire");
  Expect(sm.find("content_check::StopChecking(heat)") != std::string::npos, "aging takes it back to watched");
  Expect(sm.find("Performance content-checked units (fix 125, {})") != std::string::npos, "the counters' line");
  Expect(smh.find("void CheckContentUnits();") != std::string::npos, "the check is declared");
  const std::string pm4 = Read(gpu + "pm4_command_processor_implement.h");
  const size_t epoch = pm4.find("++xbox360ps5::frame_cost::command_chunk_epoch;");
#if FIX216
  const size_t hook = pm4.find("  BeginContentCheckPart();", epoch);
  Expect(epoch != std::string::npos && hook != std::string::npos && hook - epoch < 400 &&
             hook < pm4.find("COMMAND_PROCESSOR::ExecutePacket()", epoch),
         "fix 216: each part of the ring makes the check due at its start, before its packets");
  Expect(pm4.find("  CheckContentUnits();") == std::string::npos,
         "fix 216: no hash at the part's start left in the packet loop");
#else
  const size_t hook = pm4.find("  CheckContentUnits();", epoch);
  Expect(epoch != std::string::npos && hook != std::string::npos && hook - epoch < 300,
         "the check runs at the start of each part of the ring");
#endif
  Expect(pm4.find("#if XE_PLATFORM_PS5\n  ++xbox360ps5::frame_cost::command_chunk_epoch;  // fix 87: a new "
                  "part of the ring\n#endif") != std::string::npos,
         "fix 87's block is as it was");
  // The base command processor instantiates the same code: the hook is a virtual, the Vulkan one's
  // calls its shared memory.
  const std::string cp_h = Read(gpu + "command_processor.h"), vk_h = Read(gpu + "vulkan/vulkan_command_processor.h");
#if FIX216
  Expect(cp_h.find("virtual void BeginContentCheckPart() {}") != std::string::npos &&
             vk_h.find("void BeginContentCheckPart() override {\n    shared_memory_->BeginContentCheckPart();") !=
                 std::string::npos,
         "fix 216: the part's start reaches the Vulkan shared memory");
#else
  Expect(cp_h.find("virtual void CheckContentUnits() {}") != std::string::npos &&
             vk_h.find("void CheckContentUnits() override { shared_memory_->CheckContentUnits(); }") != std::string::npos,
         "the hook reaches the Vulkan shared memory");
#endif
}

#if FIX216
namespace ccp = xe::gpu::content_check;

void CheckSwitchFile() {
  ccp::Placement placement = ccp::Placement::kFirstReader;
  Expect(ccp::ParseSwitchFile("at part start\n", placement) == 0 && placement == ccp::Placement::kPartStart,
         "\"at part start\" brings back fix 125's placement");
  placement = ccp::Placement::kFirstReader;
  Expect(ccp::ParseSwitchFile("  AT-Part_Start  # A/B\r\n", placement) == 0 &&
             placement == ccp::Placement::kPartStart,
         "case, blanks, hyphens, underscores, CRLF and a comment after the words");
  placement = ccp::Placement::kPartStart;
  Expect(ccp::ParseSwitchFile("at part start\nat first reader", placement) == 0 &&
             placement == ccp::Placement::kFirstReader,
         "the last line understood decides; \"at first reader\" is the default placement");
  placement = ccp::Placement::kFirstReader;
  Expect(ccp::ParseSwitchFile("# at part start\n\n\n", placement) == 0 && placement == ccp::Placement::kFirstReader,
         "a commented-out line and empty lines change nothing");
  Expect(ccp::ParseSwitchFile("at part sta\non\nat part start\n", placement) == 2 &&
             placement == ccp::Placement::kPartStart,
         "lines not understood are counted, the others still apply");
  Expect(ccp::ParseSwitchFile("", placement) == 0 && placement == ccp::Placement::kPartStart,
         "an empty file changes nothing");
}

void CheckGate() {
  ccp::PartGate gate;
  Expect(!gate.BeforeReader(ccp::kReaderDraw), "nothing due before the first part");
  Expect(!gate.BeginPart(ccp::Placement::kFirstReader, true) && gate.due(),
         "a part's start makes the check due and does not run it");
  Expect(gate.BeforeReader(ccp::kReaderDraw) && !gate.due(), "the part's first draw runs it");
  Expect(!gate.BeforeReader(ccp::kReaderCopy) && !gate.BeforeReader(ccp::kReaderDraw) &&
             !gate.BeforeReader(ccp::kReaderSwap) && !gate.BeforeReader(ccp::kReaderRequest),
         "later readers of the same part do not run it again");
  gate.BeginPart(ccp::Placement::kFirstReader, true);  // no reader in this part
  gate.BeginPart(ccp::Placement::kFirstReader, true);
  Expect(gate.TakeSkipped() == 1 && gate.TakeSkipped() == 0, "a part with no reader is counted as skipped once");
  Expect(gate.BeforeReader(ccp::kReaderSwap), "the swap can be a part's first reader");
  gate.BeginPart(ccp::Placement::kFirstReader, false);  // no units to check: not counted
  gate.BeginPart(ccp::Placement::kFirstReader, true);
  Expect(gate.TakeSkipped() == 0, "a part with nothing to check is not counted as skipped");
  // Switched to fix 125's placement while a check is due: the part's start runs it.
  Expect(gate.BeginPart(ccp::Placement::kPartStart, true) && !gate.due() && gate.TakeSkipped() == 1,
         "fix 125's placement: the check runs at the part's start");
  Expect(!gate.BeforeReader(ccp::kReaderDraw), "fix 125's placement: readers do not check again");
  Expect(gate.TakeFirstReaders(ccp::kReaderDraw) == 1 && gate.TakeFirstReaders(ccp::kReaderSwap) == 1 &&
             gate.TakeFirstReaders(ccp::kReaderCopy) == 0 && gate.TakeFirstReaders(ccp::kReaderDraw) == 0,
         "the first readers are counted by kind and taken");
  Expect(std::string(ccp::PlacementName(ccp::Placement::kPartStart)) == "at part start" &&
             std::string(ccp::PlacementName(ccp::Placement::kFirstReader)) == "at the first reader",
         "the placements' names for the log");
}

// One checked unit over parts of the ring, driven through the real gate. The guest writes it
// between parts (before the next part is published) or inside a part (after its publication:
// fix 87's rule does not promise those to the part). Each read is a draw, a resolve or the swap;
// draws inside indirect buffers are reads of their part like any other (no new epoch).
struct Event {
  bool write;
  ccp::Reader reader;
};
struct Part {
  bool write_before = false;  // the part is published after this write
  std::vector<Event> events;
};
struct Run {
  int hashes = 0, changes_found = 0, stale = 0, behind = 0, reads_before_check = 0,
      parts_hashed_twice = 0;
  uint64_t skipped = 0;
};
Run RunParts(ccp::Placement placement, const std::vector<Part>& parts) {
  Run r;
  ccp::PartGate gate;
  uint32_t guest = 0, hashed = 0, gpu = 0;  // the bytes' "version"
  bool valid = false;
  bool checked_this_part = false;
  int checks_this_part = 0;
  const auto check = [&] {  // SharedMemory::CheckContentUnits for the one unit
    checked_this_part = true;
    ++checks_this_part;
    if (!valid) return;  // its next upload hashes it
    ++r.hashes;
    if (guest != hashed) {
      ++r.changes_found;
      valid = false;  // invalidated, its watches fire
    }
  };
  for (const Part& part : parts) {
    if (part.write_before) ++guest;
    const uint32_t published = guest;
    checked_this_part = false;
    checks_this_part = 0;
    if (gate.BeginPart(placement, true)) check();  // ExecutePrimaryBuffer
    for (const Event& e : part.events) {
      if (e.write) {
        ++guest;
        continue;
      }
      if (gate.BeforeReader(e.reader)) check();  // CheckContentUnitsBeforeRead
      if (!checked_this_part) ++r.reads_before_check;
      if (!valid) {  // RequestRange: hashed before the copy, no watch
        hashed = guest;
        gpu = guest;
        valid = true;
      }
      if (gpu < published) ++r.stale;  // older than the part's publication
      if (gpu != guest) ++r.behind;    // a write made after the part was published
    }
    if (checks_this_part > 1) ++r.parts_hashed_twice;
  }
  r.skipped = gate.TakeSkipped();
  return r;
}

Event ReadBy(ccp::Reader reader) { return Event{false, reader}; }
Event Write() { return Event{true, ccp::kReaderDraw}; }

void CheckPlacementModel() {
  // (1) A hypothetical ring: 7 parts a frame, readers in 2 of them (several draws, a resolve,
  // the swap), the unit rewritten before every frame. Not The Sims 3's measured shape: how many
  // of its parts reach no reader is not known yet (fix 216's skipped-parts counter bounds it).
  std::vector<Part> frames;
  const int kFrames = 120;
  for (int f = 0; f < kFrames; ++f) {
    for (int p = 0; p < 7; ++p) {
      Part part;
      part.write_before = p == 0;
      if (p == 2) part.events = {ReadBy(ccp::kReaderDraw), ReadBy(ccp::kReaderDraw), ReadBy(ccp::kReaderCopy)};
      if (p == 5) part.events = {ReadBy(ccp::kReaderDraw), ReadBy(ccp::kReaderCopy), ReadBy(ccp::kReaderSwap)};
      frames.push_back(part);
    }
  }
  const Run start = RunParts(ccp::Placement::kPartStart, frames);
  const Run first = RunParts(ccp::Placement::kFirstReader, frames);
  std::printf("hypothetical ring, 7 parts a frame, readers in 2, 120 frames: fix 125 hashed %d times, "
              "fix 216 %d times "
              "(%llu parts skipped); %d and %d changes found\n",
              start.hashes, first.hashes, (unsigned long long)first.skipped, start.changes_found,
              first.changes_found);
  // Hashes count only a valid unit (an invalid one is hashed at its upload): fix 125 hashes it in
  // 5 of the 7 parts (not while it waits for its upload after a change), fix 216 at the 2 parts'
  // first readers; the first frame has no change to find.
  Expect(first.hashes == 2 * kFrames - 1, "a part with no reader is not hashed: 2 hashes a frame instead of 5");
  Expect(start.hashes == 5 * kFrames - 1, "fix 125's placement hashes at every part's start");
  Expect(first.skipped == uint64_t(5 * kFrames - 1),
         "the parts with no reader are counted (the last one still due)");
  Expect(first.changes_found == kFrames - 1 && start.changes_found == kFrames - 1,
         "every write between frames is found before the next read, with both placements");
  Expect(first.stale == 0 && start.stale == 0, "no read older than its part's publication");
  Expect(first.reads_before_check == 0 && first.parts_hashed_twice == 0,
         "each part's first reader sees the check first, once per part");

  // (2) A write between parts before a part with no reader and before one with readers; a write
  // inside a part before its first draw, and one after it.
  std::vector<Part> mixed(5);
  mixed[0].events = {ReadBy(ccp::kReaderDraw)};  // the unit's first upload
  mixed[1].write_before = true;                  // written, then no reader
  mixed[2].write_before = true;                  // written again, then read
  mixed[2].events = {ReadBy(ccp::kReaderDraw), ReadBy(ccp::kReaderDraw)};
  mixed[3].events = {Write(), ReadBy(ccp::kReaderDraw), Write(), ReadBy(ccp::kReaderCopy)};
  mixed[4].events = {ReadBy(ccp::kReaderSwap)};  // must see the write after part 3's draw
  const Run mixed_start = RunParts(ccp::Placement::kPartStart, mixed);
  const Run mixed_first = RunParts(ccp::Placement::kFirstReader, mixed);
  Expect(mixed_first.stale == 0 && mixed_start.stale == 0,
         "a write between parts is found before the next part's first read (also after a part with no reader)");
  Expect(mixed_first.changes_found == 3 && mixed_first.hashes == 3,
         "the first-reader placement finds the writes of a skipped part, inside a part before its draw, and after it");
  Expect(mixed_first.behind == 1 && mixed_start.behind == 2,
         "inside a part, the first-reader placement also sees a write made before the part's first draw");
  Expect(mixed_first.skipped == 1, "the part with no reader was skipped");

  // (3) A deterministic random ring: readers in about half the parts, writes between parts and
  // inside them, reads of every kind.
  std::vector<Part> ring;
  uint32_t seed = 216;
  const auto next = [&seed] {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  int parts_with_reader = 0;
  for (int i = 0; i < 20000; ++i) {
    Part part;
    part.write_before = next() % 4 == 0;
    const int events = next() % 2 ? int(next() % 6) : 0;
    bool reader = false;
    for (int k = 0; k < events; ++k) {
      if (next() % 5 == 0) {
        part.events.push_back(Write());
      } else {
        part.events.push_back(ReadBy(ccp::Reader(next() % 3)));
        reader = true;
      }
    }
    parts_with_reader += reader;
    ring.push_back(part);
  }
  const Run ring_start = RunParts(ccp::Placement::kPartStart, ring);
  const Run ring_first = RunParts(ccp::Placement::kFirstReader, ring);
  std::printf("random ring of %zu parts, %d with readers: fix 125 hashed %d times, fix 216 %d; reads behind a "
              "write made after their part's publication: %d and %d\n",
              ring.size(), parts_with_reader, ring_start.hashes, ring_first.hashes, ring_start.behind,
              ring_first.behind);
  Expect(ring_first.stale == 0 && ring_start.stale == 0, "random ring: no read older than its part's publication");
  Expect(ring_first.reads_before_check == 0 && ring_first.parts_hashed_twice == 0,
         "random ring: every read comes after its part's check, one check per part");
  Expect(ring_first.hashes <= parts_with_reader && ring_first.hashes < ring_start.hashes,
         "random ring: hashed only in parts with a reader");
  Expect(ring_first.behind <= ring_start.behind, "random ring: never older bytes than fix 125's placement");

  // (4) Fix 125's placement through the switch file: the same counts as fix 125 itself.
  ccp::Placement placement = ccp::Placement::kFirstReader;
  ccp::ParseSwitchFile("at part start\n", placement);
  const Run switched = RunParts(placement, frames);
  Expect(switched.hashes == start.hashes && switched.changes_found == start.changes_found &&
             switched.skipped == 0 && switched.stale == 0,
         "\"at part start\" hashes at every part as fix 125 did");
}

// The text of the function whose definition starts with `signature`, braces matched outside
// strings, characters and comments; `at` gets the definition's offset.
std::string Body(const std::string& text, const std::string& signature, size_t* at = nullptr) {
  const size_t start = text.find(signature);
  if (at) *at = start;
  if (start == std::string::npos) return "";
  int depth = 0;
  for (size_t i = text.find('{', start); i < text.size(); ++i) {
    const char c = text[i];
    if (c == '"' || c == '\'') {
      for (++i; i < text.size() && text[i] != c; ++i)
        if (text[i] == '\\') ++i;
      continue;
    }
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      i = text.find('\n', i);
      if (i == std::string::npos) return "";
      continue;
    }
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
      i = text.find("*/", i + 2);
      if (i == std::string::npos) return "";
      ++i;
      continue;
    }
    if (c == '{') ++depth;
    if (c == '}' && --depth == 0) return text.substr(start, i + 1 - start);
  }
  return "";
}

void CheckTree216() {
  const std::string gpu = ".deps/xenia-canary/src/xenia/gpu/";
  const std::string sm = Read(gpu + "shared_memory.cc"), smh = Read(gpu + "shared_memory.h");
  const std::string vk = Read(gpu + "vulkan/vulkan_command_processor.cc");
  Expect(smh.find("#include \"xenia/gpu/content_check_placement.h\"  // fix 216") != std::string::npos &&
             smh.find("void BeginContentCheckPart();") != std::string::npos &&
             smh.find("bool content_checks_enabled() const { return ContentChecksEnabled(); }") !=
                 std::string::npos &&
             smh.find("if (content_part_.due() && content_part_.BeforeReader(reader)) {\n      CheckContentUnits();") !=
                 std::string::npos,
         "fix 216: the shared memory's gate, the part's start and the readers' hook");
  const std::string begin = Body(sm, "void SharedMemory::BeginContentCheckPart() {");
  Expect(begin.find("if (content_part_.BeginPart(content_placement_, has_units)) {\n    CheckContentUnits();") !=
             std::string::npos,
         "fix 216: the part's start hashes only with fix 125's placement");
  const std::string request = Body(sm, "bool SharedMemory::RequestRange(uint32_t start, uint32_t length,");
  const size_t request_hook = request.find("CheckContentUnitsBeforeRead(content_check::kReaderRequest);");
  Expect(request_hook != std::string::npos && request_hook < request.find("kept_pending.load") &&
             request_hook < request.find("lock_free_valid.load") &&
             request_hook < request.find("request_cache_.Hit(") && request_hook < request.find("TryFindUploadRange("),
         "fix 216: a request runs the part's check before the validity bits and the caches");
  // Each GPU-thread reader of the GPU copy runs the hook before it reads.
  size_t draw_at = 0, inner_at = 0, copy_at = 0, swap_at = 0, bindings_at = 0;
  const std::string draw = Body(vk, "bool VulkanCommandProcessor::IssueDraw(xenos::PrimitiveType prim_type,", &draw_at);
  const std::string inner =
      Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(xenos::PrimitiveType prim_type,", &inner_at);
  const std::string copy = Body(vk, "bool VulkanCommandProcessor::IssueCopy() {", &copy_at);
  const std::string swap = Body(vk, "void VulkanCommandProcessor::IssueSwap(uint32_t frontbuffer_ptr,", &swap_at);
  const std::string bindings =
      Body(vk, "bool VulkanCommandProcessor::UpdateBindings(const VulkanShader* vertex_shader,", &bindings_at);
  const size_t draw_hook = draw.find("shared_memory_->CheckContentUnitsBeforeRead(");
  Expect(draw_hook != std::string::npos && draw_hook < draw.find("Fix157Serve(") &&
             draw_hook < draw.find("IssueDrawInner(") && draw.find("kReaderCopy") != std::string::npos,
         "fix 216: a draw (a resolve in copy mode) checks first");
  const size_t copy_hook = copy.find("shared_memory_->CheckContentUnitsBeforeRead(");
  Expect(copy_hook != std::string::npos && copy_hook < copy.find("render_target_cache_->Resolve(") &&
             copy_hook < copy.find("BeginSubmission("),
         "fix 216: a resolve checks before its RequestRange of the destination");
  const size_t swap_hook = swap.find("shared_memory_->CheckContentUnitsBeforeRead(");
  Expect(swap_hook != std::string::npos && swap_hook < swap.find("RequestSwapTexture(") &&
             swap_hook < swap.find("ReportRequestCacheStats()") && swap.find("kReaderSwap") != std::string::npos,
         "fix 216: the swap checks before the front buffer and before fix 125's report ages units");
  // Every reader of the GPU copy in the Vulkan command processor is inside a hooked function
  // (IssueDrawInner is reached only from IssueDraw, and UpdateBindings, whose texture views can
  // load texture data, only from IssueDrawInner: below).
  const auto in = [](size_t pos, size_t at, const std::string& body) {
    return at != std::string::npos && !body.empty() && pos >= at && pos < at + body.size();
  };
  const auto inside = [&](size_t pos) {
    return in(pos, draw_at, draw) || in(pos, inner_at, inner) || in(pos, copy_at, copy) ||
           in(pos, swap_at, swap) || in(pos, bindings_at, bindings);
  };
  int readers = 0, outside = 0;
  for (const char* use : {"shared_memory_->RequestRange(", "texture_cache_->RequestTextures(",
                          "texture_cache_->RequestSwapTexture(", "render_target_cache_->Resolve(",
                          "primitive_processor_->Process(", "IssueCopy();",
                          "texture_cache_->GetActiveBindingOrNullImageView("}) {
    for (size_t pos = vk.find(use); pos != std::string::npos; pos = vk.find(use, pos + 1)) {
      ++readers;
      if (!inside(pos)) {
        ++outside;
        std::printf("  a reader of the GPU copy outside the hooked functions: %s at offset %zu\n", use, pos);
      }
    }
  }
  Expect(readers >= 7 && outside == 0,
         "fix 216: every reader of the GPU copy in the Vulkan command processor runs behind a hook");
  int inner_calls = 0, inner_outside = 0;
  const std::string inner_call = "IssueDrawInner(";
  const size_t inner_name = inner_at == std::string::npos
                                ? std::string::npos
                                : inner_at + std::string("bool VulkanCommandProcessor::").size();
  for (size_t pos = vk.find(inner_call); pos != std::string::npos; pos = vk.find(inner_call, pos + 1)) {
    if (pos == inner_name) continue;  // the definition
    ++inner_calls;
    if (!(draw_at != std::string::npos && pos > draw_at && pos < draw_at + draw.size())) ++inner_outside;
  }
  Expect(inner_calls == 1 && inner_outside == 0, "fix 216: IssueDrawInner is called from IssueDraw only");
  int bindings_calls = 0, bindings_outside = 0;
  const std::string bindings_call = "UpdateBindings(";
  const size_t bindings_name = bindings_at == std::string::npos
                                   ? std::string::npos
                                   : bindings_at + std::string("bool VulkanCommandProcessor::").size();
  for (size_t pos = vk.find(bindings_call); pos != std::string::npos; pos = vk.find(bindings_call, pos + 1)) {
    if (pos == bindings_name) continue;  // the definition
    ++bindings_calls;
    if (!in(pos, inner_at, inner)) {
      ++bindings_outside;
      std::printf("  UpdateBindings called outside IssueDrawInner at offset %zu\n", pos);
    }
  }
  Expect(!bindings.empty() && bindings.find("texture_cache_->GetActiveBindingOrNullImageView(") != std::string::npos &&
             bindings_calls >= 1 && bindings_outside == 0,
         "fix 216: UpdateBindings (texture views that can load texture data) is called from IssueDrawInner only");
  // The switch file and the log.
  const std::string refresh = Body(vk, "static void Fix216RefreshPlacement(SharedMemory& shared_memory) {");
  Expect(refresh.find("XBOX360PS5_DATA_ROOT \"/content-checked.txt\"") != std::string::npos &&
             refresh.find("ccp::ParseSwitchFile(text, next)") != std::string::npos &&
             refresh.find("shared_memory.SetContentCheckPlacement(next);") != std::string::npos &&
             refresh.find("std::chrono::seconds(1)") != std::string::npos &&
             refresh.find("\"Content-checked units (fix 216): content checks on, {}, from {}{}\"") !=
                 std::string::npos,
         "fix 216: content-checked.txt sets the placement, read at most once a second, logged");
  const size_t refresh_on = refresh.find("const bool on = shared_memory.content_checks_enabled();");
  const size_t refresh_off =
      refresh.find("\"Content-checked units (fix 216): content checks off, content-checked.txt not read\"");
  Expect(refresh_on != std::string::npos && refresh_off != std::string::npos &&
             refresh_on < refresh.find("std::fopen(path") && refresh_off < refresh.find("std::fopen(path") &&
             refresh.find("if (!logged || logged_on) {") != std::string::npos &&
             refresh.find("if (logged && logged_on && next == shared_memory.content_check_placement() &&") !=
                 std::string::npos,
         "fix 216: with fix 125's checks off the line says so, the file is not read, and the line comes again "
         "when they go on or off");
  Expect(swap.find("Fix216RefreshPlacement(*shared_memory_);") != std::string::npos,
         "fix 216: the switch file is read at the swap");
  Expect(sm.find("\"fix 216: {}, {} parts skipped with no reader; first reader {} draws, {} resolves, \"") !=
                 std::string::npos &&
             sm.find("content_part_.TakeSkipped()") != std::string::npos,
         "fix 216: fix 125's 120-frame line gives the placement, the skipped parts and the first readers");
  Expect(sm.find("DEFINE_bool(gpu_content_checked_units, true,") != std::string::npos,
         "fix 216: the setting gpu_content_checked_units is unchanged");
}
#endif

}  // namespace

int main(int argc, char** argv) {
  CheckPolicy();
  CheckModel();
#if FIX216
  CheckSwitchFile();
  CheckGate();
  CheckPlacementModel();
#endif
  if (!(argc > 1 && std::string(argv[1]) == "--model-only")) {
    CheckTree();
#if FIX216
    CheckTree216();
#endif
  }
  if (failures) {
    std::printf("check-content-checked: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-content-checked: ok\n");
  return 0;
}
