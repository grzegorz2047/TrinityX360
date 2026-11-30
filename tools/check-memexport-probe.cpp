// SPDX-License-Identifier: MIT
// TEST ONLY (fix 236): the memexport touch probe (xbox360ps5/memexport_probe.hpp), which counts
// accesses to pending memory exports before fix 235's period would close, without changing
// anything.
//  (a) memexport-probe.txt: absent or empty = off (only the file switches it on, with `on` or
//      any probe word; `off` wins); read watches off; words; junk counted;
//  (b) the shadow periods are fix 235's: the same pieces and union bytes as its Batch;
//  (c) the four sync definitions (133, default, +zpd, frames) close where they should;
//  (d) the classifiers: place (header, inside, after), kind, thread, gap buckets (fake clock);
//      a CPU write into a pending unit closes the default period at the next export or draw
//      (235's pre-flight), touches after the close and untouched periods are counted;
//  (e) the lines carry "TEST ONLY"; the selftest state: "running" until its host thread is
//      done (never "NOT seen" before), "seen" also when the period closed before the read;
//  (f) the label guard: no label or a candidate/release label keeps it off;
//  (g) the assembled tree: the header's TEST ONLY line and static_assert, the title gives the
//      label, every hook is behind Enabled(), the probe's code never closes, waits or ends a
//      submission, and the selftest thread arms its watch before each read and says when done.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/memexport_probe.hpp")
#include "xbox360ps5/memexport_probe.hpp"
#define HAVE_FIX236 1
#endif

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

#if HAVE_FIX236
namespace mb = xbox360ps5::memexport_batch;
namespace mp = xbox360ps5::memexport_probe;

mp::Settings P(const char* text) { return mp::Parse(text, std::strlen(text)); }

void CheckParse() {
  const mp::Settings d = P("");
  Expect(!d.on && !d.reads && d.sample == 1 && !d.selftest && d.not_understood == 0,
         "(a) absent or empty file: off, read watches off");
  Expect(!mp::Settings().on, "(a) off by default");
  Expect(P("on").on && P("1").on && !P("# on").on && !P("on off").on && P("off on").on,
         "(a) on and off, the last one wins");
  Expect(P("selftest").on && P("sample 3").on && !P("selftest off").on,
         "(a) a probe word switches it on unless `off` is said");
  const mp::Settings s = P("reads on\r\nsample 5 # x\r\nselftest\r\nkick 3\r\n");
  Expect(s.on && s.reads && s.sample == 5 && s.selftest && s.not_understood == 2,
         "(a) words, CRLF, comments, 235's words not understood");
  Expect(!P("off").on && !P("reads on off").on && P("reads off").on && !P("reads off").reads,
         "(a) off");
}

std::vector<mb::Range> R(uint32_t start, uint32_t length) { return {{start, length}}; }

void CheckShadow() {
  mp::Probe probe;
  mb::Batch batch;
  uint64_t now = 1000;
  std::vector<std::vector<mb::Range>> exports = {R(0x03A44380, 573440), R(0x03A44380, 573440),
                                                 R(0x03B00000, 0x1000), R(0x03AF0000, 0x20000)};
  uint64_t union_bytes = 0;
  for (const auto& e : exports) {
    std::vector<mb::Range> fresh;
    probe.OnExport(e, 3, 0xAB, now++, &fresh);
    std::vector<mb::Piece> pieces;
    batch.Add(e.data(), e.size(), now, &pieces);
    uint64_t fresh_bytes = 0, piece_bytes = 0;
    for (const auto& f : fresh) fresh_bytes += f.length;
    for (const auto& p : pieces) piece_bytes += p.length;
    Expect(fresh_bytes == piece_bytes, "(b) the probe's new pending bytes are 235's");
  }
  union_bytes = batch.bytes();
  probe.OnSync(mb::kCpWrite, 0x100, 4, now++);
  const mp::Counters c = probe.Snapshot();
  Expect(c.periods[mp::kDefault] == 1 && c.union_bytes[mp::kDefault] == union_bytes &&
             c.period_exports[mp::kDefault] == 4,
         "(b) one period with 235's union");
  Expect(c.exports == 4 && c.by_reason[3] == 4, "(b) exports by reason");
}

void CheckDefinitions() {
  mp::Probe probe;
  uint64_t now = 1;
  auto ex = [&] { probe.OnExport(R(0x10000, 0x100), 3, 1, now++, nullptr); };
  ex();
  probe.OnSync(mb::kZpd, 0x900000, 8, now++);       // +zpd only
  ex();
  probe.OnSync(mb::kCpWrite, 0x900000, 4, now++);   // 133, default, +zpd
  ex();
  probe.OnSync(mb::kEventExt, 0x900000, 12, now++); // default, +zpd
  ex();
  probe.OnSync(mb::kCpRead, 0x900000, 4, now++);    // no overlap: nothing
  probe.OnSync(mb::kCpRead, 0x10010, 4, now++);     // overlap: default, +zpd
  ex();
  probe.OnSync(mb::kSwap, 0, 0, now++);             // all
  const mp::Counters c = probe.Snapshot();
  Expect(c.periods[mp::k133] == 2 && c.periods[mp::kDefault] == 4 && c.periods[mp::kWithZpd] == 5 &&
             c.periods[mp::kFrames] == 1,
         "(c) periods 133/default/+zpd/frames 2/4/5/1 (" + std::to_string(c.periods[0]) + "/" +
             std::to_string(c.periods[1]) + "/" + std::to_string(c.periods[2]) + "/" +
             std::to_string(c.periods[3]) + ")");
  Expect(c.closes[mp::kDefault][mb::kCpRead] == 1 && c.closes[mp::kWithZpd][mb::kZpd] == 1 &&
             c.closes[mp::kFrames][mb::kSwap] == 1,
         "(c) close causes");
  Expect(c.touches[mp::kCpRead] == 1, "(c) the overlapping CP read is a touch");
  Expect(mp::Closes(mp::kFrames, mb::kIdle, false) && mp::Closes(mp::kFrames, mb::kGuestWait, false) &&
             !mp::Closes(mp::kFrames, mb::kCpWrite, true) && mp::Closes(mp::k133, mb::kRingPart, false) &&
             !mp::Closes(mp::k133, mb::kInterrupt, false) && mp::Closes(mp::kDefault, mb::kInterrupt, false),
         "(c) definitions");
}

void CheckTouches() {
  // Halo: Reach: the header 03A44000-03A4437F shares the unit with the range at 03A44380.
  const std::vector<mb::Piece> pieces = {{0x03A44380, 573440, 0}};
  const mp::Hit header = mp::Classify(pieces, 0x03A44010, 4, 12);
  const mp::Hit inside = mp::Classify(pieces, 0x03A44400, 4, 12);
  const mp::Hit after = mp::Classify(pieces, 0x03A44380 + 573440 + 8, 4, 12);
  const mp::Hit away = mp::Classify(pieces, 0x03000000, 4, 12);
  Expect(header.unit_pending && header.place == mb::Place::kBefore && inside.unit_pending &&
             inside.place == mb::Place::kInside && after.unit_pending &&
             after.place == mb::Place::kAfter && !away.unit_pending,
         "(d) places");
  Expect(mp::GapBucket(0) == 0 && mp::GapBucket(249999) == 0 && mp::GapBucket(250000) == 1 &&
             mp::GapBucket(999999) == 1 && mp::GapBucket(1000000) == 2 &&
             mp::GapBucket(16000000) == 4 && mp::GapBucket(33000000) == 5,
         "(d) gap buckets");

  mp::Probe probe;
  probe.OnExport(R(0x03A44380, 573440), 3, 7, 1000000, nullptr);
  probe.OnAccess(mp::kCpuWrite, 0x03A44010, 4, mp::kGuest, 1500000);  // header, 0.5 ms later
  probe.OnAccess(mp::kCpuRead, 0x03A50000, 1, mp::kHost, 3000000);    // inside, 2 ms later
  probe.OnAccess(mp::kCpuWrite, 0x05000000, 4, mp::kGuest, 3000000);  // elsewhere
  // The next export: the CPU write closes the default period first (235's pre-flight).
  probe.OnExport(R(0x03A44380, 573440), 3, 7, 6000000, nullptr);
  mp::Counters c = probe.Snapshot();
  Expect(c.touches[mp::kCpuWrite] == 1 && c.places[mp::kCpuWrite][0] == 1 &&
             c.threads[mp::kCpuWrite][mp::kGuest] == 1 && c.gap_export[mp::kCpuWrite][1] == 1,
         "(d) a header write: guest, 0.25-1 ms after the export");
  Expect(c.touches[mp::kCpuRead] == 1 && c.places[mp::kCpuRead][1] == 1 &&
             c.threads[mp::kCpuRead][mp::kHost] == 1 && c.gap_export[mp::kCpuRead][2] == 1,
         "(d) an inside read: host, 1-4 ms after the export");
  Expect(c.closes[mp::kDefault][mb::kPreflightCpu] == 1 && c.periods[mp::kDefault] == 1 &&
             c.periods[mp::k133] == 0,
         "(d) the CPU write closes the default period at the next export");
  Expect(c.gap_close[mp::kCpuWrite][3] == 1 && c.gap_close[mp::kCpuRead][2] == 1,
         "(d) gaps to the close");
  // A read of the bytes just closed (not pending any more in the new period? they are: the
  // second export made them pending again), so close it and read.
  probe.OnSync(mb::kSwap, 0, 0, 7000000);
  probe.OnAccess(mp::kCpuRead, 0x03A50000, 1, mp::kGuest, 7100000);
  c = probe.Snapshot();
  Expect(c.after_close[mp::kCpuRead] == 1, "(d) a read after the close");
  Expect(c.periods_untouched == 1, "(d) the second period was untouched");
  // Uploads and index reads.
  probe.OnExport(R(0x10000, 0x2000), 3, 7, 8000000, nullptr);
  probe.OnAccess(mp::kUpload, 0x11000, 0x1000, mp::kGpu, 8000100);
  probe.OnDraw(0x10100, 64, 8000200);
  c = probe.Snapshot();
  Expect(c.touches[mp::kUpload] == 1 && c.touches[mp::kIndex] == 1 &&
             c.closes[mp::kDefault][mb::kPreflightCpu] == 2,
         "(d) an upload marks the hazard; the pre-flight closes");
  // Resolves.
  probe.OnExport(R(0x20000, 0x1000), 3, 7, 9000000, nullptr);
  probe.OnResolve(0x20800, 0x100, 9000100);
  c = probe.Snapshot();
  Expect(c.touches[mp::kResolve] == 1 && c.closes[mp::kDefault][mb::kResolve] == 1,
         "(d) a resolve over pending bytes");
  // Today's cost and the batched estimate.
  probe.NoteToday(2000000, 500000, 1000000);
  const std::string line = probe.SecondLine(1.0, false);
  Expect(line.find("Memexport probe (fix 236, TEST ONLY), 1 s:") == 0 &&
             line.find("periods 133/default/+zpd/frames") != std::string::npos &&
             line.find("cpu-read - (reads off)") != std::string::npos &&
             line.find("batched (default):") != std::string::npos,
         "(e) the 1 s line: " + line.substr(0, 120));
  const std::string thirty = probe.ThirtyLines(30.0, true);
  Expect(thirty.find("last 30 s") != std::string::npos &&
             thirty.find("shaders: 0000000000000007") != std::string::npos &&
             thirty.find("gaps (ms)") != std::string::npos &&
             thirty.find("selftest not run") != std::string::npos &&
             thirty.find("closes (default):") != std::string::npos,
         "(e) the 30 s lines");
  // Selftest: a host read of the armed address is seen.
  mp::Probe self;
  self.OnExport(R(0x30000, 0x1000), 3, 7, 1, nullptr);
  self.ArmSelftest(0x30000);
  Expect(std::string(self.SelftestState()) == "running", "(e) selftest armed: running, not NOT seen");
  self.OnAccess(mp::kCpuRead, 0x30000, 1, mp::kGuest, 2);
  Expect(!self.SelftestSeen(), "(e) a guest read is not the selftest's");
  self.OnAccess(mp::kCpuRead, 0x30000, 1, mp::kHost, 2);
  Expect(std::string(self.SelftestState()) == "seen" && self.SelftestSeen(), "(e) selftest seen");
  self.FinishSelftest();
  Expect(std::string(self.SelftestState()) == "seen", "(e) selftest seen, finished");
  // The period closed before the host thread read: still seen (timing, not a broken probe).
  {
    mp::Probe late;
    late.OnExport(R(0x40000, 0x1000), 3, 7, 1, nullptr);
    late.ArmSelftest(0x40000);
    late.OnSync(mb::kLifecycle, 0, 0, 2);
    Expect(!late.AnyPending(), "(e) the period closed");
    Expect(std::string(late.SelftestState()) == "running", "(e) running after the close");
    late.OnAccess(mp::kCpuRead, 0x40000, 1, mp::kHost, 3);
    late.FinishSelftest();
    Expect(std::string(late.SelftestState()) == "seen", "(e) seen although the period closed");
    const std::string thirty_late = late.ThirtyLines(30.0, true);
    Expect(thirty_late.find("selftest seen") != std::string::npos, "(e) the 30 s line says seen");
  }
  // Finished without the read reaching the probe: NOT seen (the probe is broken).
  {
    mp::Probe broken;
    broken.ArmSelftest(0x50000);
    Expect(broken.ThirtyLines(30.0, true).find("selftest running") != std::string::npos,
           "(e) the 30 s line before the thread is done says running");
    broken.FinishSelftest();
    Expect(std::string(broken.SelftestState()) == "NOT seen", "(e) NOT seen only when done");
  }
  self.Reset();
  Expect(!self.AnyPending() && self.Snapshot().exports == 0, "(e) reset");
}

void CheckLabels() {
  Expect(!mp::Allowed(nullptr) && !mp::Allowed("") && !mp::Allowed("1.0.8") &&
             !mp::Allowed("1.0.8_candidate_2") && mp::Allowed("1.0.8-work-halo-235") &&
             mp::Allowed("1.0.8-work-fix235-236"),
         "(f) the label guard");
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
std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}

void CheckTree() {
  const std::string header = Read("include/xbox360ps5/memexport_probe.hpp");
  Expect(header.rfind("// TEST ONLY (fix 236): never part of a candidate or a release", 0) == 0,
         "(g) the header starts with the TEST ONLY line");
  Expect(header.find("static_assert(!xbox360ps5::memexport_batch::ShippingLabel(XBOX360PS5_VERSION)") !=
             std::string::npos,
         "(g) the label static_assert");
  const std::string launcher = Read("src/launcher.cpp");
  Expect(launcher.find("#include \"xbox360ps5/memexport_probe.hpp\"") != std::string::npos &&
             launcher.find("SetBuildLabel(XBOX360PS5_VERSION)") != std::string::npos,
         "(g) the title compiles the guard and gives the label");
  const std::string vk = Read(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string sm = Read(".deps/xenia-canary/src/xenia/gpu/shared_memory.cc");
  Expect(!vk.empty() && !sm.empty(), "(g) the tree is there");
  // Every call into the probe is behind Enabled().
  for (const std::string* text : {&vk, &sm}) {
    size_t at = 0;
    while ((at = text->find("memexport_probe::Global().", at)) != std::string::npos) {
      const size_t from = at > 400 ? at - 400 : 0;
      const std::string before = text->substr(from, at - from);
      const bool guarded = before.find("Enabled().load(") != std::string::npos ||
                           before.find("mp::Enabled().load(") != std::string::npos;
      if (!guarded) {
        const size_t line_start = text->rfind('\n', at) + 1;
        std::printf("  unguarded: %s\n", text->substr(line_start, 100).c_str());
      }
      Expect(guarded, "(g) a probe call behind Enabled()");
      at += 10;
    }
  }
  // The probe's own functions never close, wait or end a submission.
  for (const char* f : {"void VulkanCommandProcessor::ProbeExport(",
                        "void VulkanCommandProcessor::ProbeRefresh()",
                        "void VulkanCommandProcessor::ProbeReadCallback("}) {
    const std::string body = Body(vk, f);
    Expect(!body.empty() && body.find("FlushMemexportBatch") == std::string::npos &&
               body.find("EndSubmission") == std::string::npos &&
               body.find("Await") == std::string::npos,
           std::string("(g) behaviour-neutral: ") + f);
  }
  Expect(Body(vk, "bool VulkanCommandProcessor::EndSubmission(").find("ProbeRefresh();") !=
             std::string::npos,
         "(g) the probe's switch is re-read");
  Expect(vk.find("XBOX360PS5_DATA_ROOT \"/memexport-probe.txt\"") != std::string::npos,
         "(g) its own switch file, not 235's");
  Expect(Body(vk, "void VulkanCommandProcessor::ProbeRefresh()").find("not in this build") !=
             std::string::npos,
         "(g) the runtime guard");
  {
    // The selftest thread: arms the watch again before each read, at most three tries, and
    // says when it is done (the state is "running" until then).
    const std::string probe_export = Body(vk, "void VulkanCommandProcessor::ProbeExport(");
    const size_t arm = probe_export.find("memory->EnablePhysicalMemoryAccessCallbacks(address, 1, false, true);");
    const size_t read = probe_export.find("(void)*byte;");
    const size_t done = probe_export.find("mp::Global().FinishSelftest();");
    Expect(arm != std::string::npos && read != std::string::npos && done != std::string::npos &&
               arm < read && read < done &&
               probe_export.find("attempt < 3 && !mp::Global().SelftestSeen()") != std::string::npos,
           "(g) the selftest thread arms before each read and finishes after");
  }
}
#endif

}  // namespace

int main() {
#if HAVE_FIX236
  CheckParse();
  CheckShadow();
  CheckDefinitions();
  CheckTouches();
  CheckLabels();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-probe: %d failures\n", failures);
    return 1;
  }
  std::printf("check-memexport-probe: ok\n");
#else
  std::printf("check-memexport-probe: fix 236 left out, nothing to check\n");
#endif
  return 0;
}
