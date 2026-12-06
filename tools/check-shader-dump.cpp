// SPDX-License-Identifier: MIT
// Host check for fix 296 (xbox360ps5/shader_dump.hpp, its hooks in
// xenia/gpu/vulkan/vulkan_command_processor.cc and the writer on the hang watch thread in
// src/canary_game_main.cpp).
//
// Fix 295 named Halo: Reach's costliest vertex shader (CAECFC54, about 26 of 34 ms of GPU work a
// frame) but not why. shader-dump.txt in the data root lists hashes: `dump` writes the shader's
// microcode, disassembly, analysis, SPIR-V and its next draws' state to logs/; `skip` leaves its
// draws out; `noraster` draws them with an empty scissor (no pixels).
//
// Checks: (a) the words: hashes of 8 (folded) or 16 hex digits with or without 0x, any case, a
// bare hash as dump, `draws` bounds, words not understood (a verb without a hash, a list past 8),
// duplicates, comments and separators (a UTF-8 BOM, bytes past ASCII), a mistyped verb taking its
// hash with it, the missing file, the switch line's exact text;
// (b) matching: folded and full hashes, CAECFC54 from its full hash; (c) the matcher: dump flags
// per shader, skip over noraster, one count a draw per entry, the 30 s line's exact text and its
// restart, no line without skip or noraster; (d) file names; (e) the info text, the draw line and
// the chain of exports to fetches; (f) the dumps: 32 shaders then refused, 16 modifications then
// refused once, the draw lines up to the count and the file due at the count only, pending draw
// files whole and once, Clear; (g) the outbox: the byte cap and the refused count, TryTake taking
// kJobsPerTick a wake (the rest the next, all in the last round), Pending, the writer's lines
// (wrote / could not write) and their hand-back to the GPU thread; (h) the
// tree: the header's include, the one test per draw, the skip before anything is recorded, the
// dump and the empty scissor at the draw, the refresh with the other probes', the file's path,
// the writer on the hang watch thread (whole file, synced), a change restarting the dumps.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/shader_dump.hpp")
#include "xbox360ps5/shader_dump.hpp"
#endif
#if defined(XBOX360PS5_FIX296_SHADER_DUMP)
#define HAVE_FIX296 1
#else
#define HAVE_FIX296 0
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
// Each part found after the one before it.
bool InOrder(const std::string& text, const std::vector<std::string>& parts, size_t from = 0) {
  size_t at = from;
  for (const std::string& p : parts) {
    at = text.find(p, at);
    if (at == std::string::npos) return false;
    at += p.size();
  }
  return true;
}
// The text of a function from its definition to the next definition at column 0.
std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

#if HAVE_FIX296
namespace sd = xbox360ps5::shader_dump;

sd::Settings P(const std::string& text) { return sd::Parse(text.data(), text.size()); }

void CheckWords() {
  sd::Settings s = P("");
  Expect(!s.any() && s.draws == 16 && s.not_understood == 0, "empty: off, 16 draws");
  s = P("dump CAECFC54");
  Expect(s.dump.size() == 1 && s.dump[0].value == 0xCAECFC54u && !s.dump[0].full && s.any(),
         "dump of a folded hash");
  s = P("DUMP 0x838B50F94967ACAD\nskip caecfc54 # comment noraster 11111111\nnoraster 0x9BFF1579");
  Expect(s.dump.size() == 1 && s.dump[0].full && s.dump[0].value == 0x838B50F94967ACADull,
         "dump of a full hash with 0x and capitals");
  Expect(s.skip.size() == 1 && s.skip[0].value == 0xCAECFC54u, "skip, lower case");
  Expect(s.noraster.size() == 1 && s.noraster[0].value == 0x9BFF1579u,
         "the comment ends at the line's end; noraster on the next line");
  Expect(s.not_understood == 0, "nothing else");
  s = P("CAECFC54, 838B50F94967ACAD;draws 0");
  Expect(s.dump.size() == 2 && s.draws == 0 && s.not_understood == 0,
         "bare hashes are dumps; commas and semicolons separate; draws 0");
  s = P("draws 256");
  Expect(s.draws == 256 && s.not_understood == 0, "draws 256");
  s = P("draws 257");
  Expect(s.draws == 16 && s.not_understood == 2, "draws 257: both words not understood");
  s = P("dump CAECFC5 skip 1234567890 noraster zzzzzzzz dump");
  Expect(!s.any(), "bad hashes are not added");
  // dump CAECFC5 -> "dump" (no hash) + "caecfc5" (7 digits); skip + 10 digits; noraster + z's; dump
  Expect(s.not_understood == 7, "each word not understood counts: " + std::to_string(s.not_understood));
  s = P("skip caecfc54 skip CAECFC54 skip 0xcaecfc54");
  Expect(s.skip.size() == 1 && s.not_understood == 0, "a repeated hash is listed once, no error");
  std::string nine;
  for (int n = 1; n <= 9; ++n) nine += "skip 0000000" + std::to_string(n) + " ";
  s = P(nine);
  Expect(s.skip.size() == 8 && s.not_understood == 1, "past 8 a word's list: not understood");
  s = P("on off 1");
  Expect(!s.any() && s.not_understood == 3, "no on/off words");
  s = P("\xEF\xBB\xBFskip caecfc54");
  Expect(s.skip.size() == 1 && s.dump.empty() && s.not_understood == 0,
         "a UTF-8 BOM separates: skip stays skip");
  s = P("skpi caecfc54 noraster\xC2\xA0" "caecfc54");
  Expect(s.dump.empty() && s.skip.empty() && s.noraster.size() == 1 && s.not_understood == 2,
         "a mistyped verb takes its hash with it (no dump); non-ASCII bytes separate");
  s = P("draws 257 caecfc54");
  Expect(s.dump.empty() && s.draws == 16 && s.not_understood == 3,
         "a word not understood takes the hash after it");
  s = P("caecfc54 dump caecfc54");
  Expect(s.dump.size() == 1 && s.not_understood == 0, "bare and dump of one hash: listed once");

  std::string from;
  s = sd::LoadSwitch("no/such/dir/shader-dump.txt", &from);
  Expect(!s.any() && from == "no shader-dump.txt (off)", "a missing file: off");

  s = P("dump caecfc54 skip 838B50F94967ACAD noraster 11111111 noraster 22222222 bogus");
  Expect(sd::SwitchLine(s, "/data/x/shader-dump.txt") ==
             "Shader dump (fix 296): on; dump CAECFC54 (16 draw lines each); skip "
             "838B50F94967ACAD; noraster 11111111 22222222; 1 words not understood; from "
             "/data/x/shader-dump.txt",
         "the switch line: " + sd::SwitchLine(s, "/data/x/shader-dump.txt"));
  Expect(sd::SwitchLine(sd::Settings(), "no shader-dump.txt (off)") ==
             "Shader dump (fix 296): off; dump none (16 draw lines each); skip none; noraster "
             "none; 0 words not understood; from no shader-dump.txt (off)",
         "the off line");
  sd::Settings a = P("dump caecfc54"), b = P("dump caecfc54"), c = P("dump caecfc54 draws 8");
  Expect(a == b && a != c, "settings compare (a change re-arms)");
}

void CheckMatching() {
  const uint64_t h = 0x838B50F94967ACADull;
  Expect(sd::Fold(h) == 0xCAECFC54u, "CAECFC54 is the folded 838B50F94967ACAD");
  sd::HashKey folded{0xCAECFC54u, false}, full{h, true}, other{h ^ 1, true};
  Expect(sd::Matches(folded, h) && sd::Matches(full, h) && !sd::Matches(other, h),
         "folded and full keys match");
  Expect(!sd::Matches(sd::HashKey{0x4967ACADu, false}, h), "the low half alone is not the fold");
  Expect(!sd::Matches(sd::HashKey{0x938B50F94967ACADull, true}, h),
         "a full key compares the high half too");
  Expect(sd::HashText(folded) == "CAECFC54" && sd::HashText(full) == "838B50F94967ACAD",
         "hash texts");
}

void CheckMatcher() {
  const uint64_t vs = 0x838B50F94967ACADull, ps = 0x1111111122222222ull, other = 0x42ull;
  sd::Matcher m;
  m.Set(P("dump caecfc54 dump 1111111122222222 skip 44444444 noraster caecfc54"));
  Expect(m.armed(), "armed");
  uint8_t f = m.Match(vs, &ps);
  Expect(f == (sd::kDumpVs | sd::kDumpPs | sd::kNoRaster), "dump both, noraster by the vs");
  f = m.Match(vs, nullptr);
  Expect(f == (sd::kDumpVs | sd::kNoRaster), "no pixel shader");
  f = m.Match(other, &ps);
  Expect(f == sd::kDumpPs, "the ps alone");
  f = m.Match(other, nullptr);
  Expect(f == 0, "nothing listed");
  std::string line = m.CountLine(30.0);
  Expect(line ==
             "Shader dump (fix 296): in 30.0 s; skip 44444444: 0 draws not drawn (0.0/s); "
             "noraster CAECFC54: 2 draws without pixels (0.1/s)",
         "the 30 s line: " + line);
  m.Set(P("skip caecfc54 noraster caecfc54 noraster 22222222"));
  const uint64_t ps2 = 0x0000000022222222ull;  // folds to 22222222
  for (int n = 0; n < 7; ++n) {
    f = m.Match(vs, &ps2);
    Expect(f == sd::kSkip, "skip wins over noraster");
  }
  f = m.Match(other, &ps2);
  Expect(f == sd::kNoRaster, "noraster by the ps");
  m.Set(P("skip caecfc54"));
  const uint64_t ps_same = vs;
  f = m.Match(vs, &ps_same);
  Expect(f == sd::kSkip, "both shaders match one entry");
  line = m.CountLine(10.0);
  Expect(line == "Shader dump (fix 296): in 10.0 s; skip CAECFC54: 1 draws not drawn (0.1/s)",
         "one count a draw for one entry: " + line);
  Expect(m.CountLine(10.0) ==
             "Shader dump (fix 296): in 10.0 s; skip CAECFC54: 0 draws not drawn (0.0/s)",
         "the counts restart");
  m.Set(P("skip caecfc54 noraster 22222222"));
  for (int n = 0; n < 7; ++n) m.Match(vs, &ps2);
  m.Match(other, &ps2);
  line = m.CountLine(4.0);
  Expect(line ==
             "Shader dump (fix 296): in 4.0 s; skip CAECFC54: 7 draws not drawn (1.8/s); "
             "noraster 22222222: 1 draws without pixels (0.2/s)",
         "skipped draws are not counted as noraster: " + line);
  m.Set(P("dump caecfc54"));
  Expect(m.CountLine(30.0).empty(), "no line with dump alone");
  m.Set(sd::Settings());
  Expect(!m.armed() && m.Match(vs, &ps) == 0, "off: nothing matches");
}

void CheckNames() {
  Expect(sd::BaseName(0x838B50F94967ACADull, true) == "shader-838B50F94967ACAD-vs", "vs name");
  Expect(sd::BaseName(0x1ull, false) == "shader-0000000000000001-ps", "ps name");
  Expect(sd::SpirvName(0x838B50F94967ACADull, true, 0x0000000500000003ull) ==
             "shader-838B50F94967ACAD-vs-0000000500000003.spv",
         "spv name");
}

void CheckTexts() {
  sd::InfoFacts f;
  f.hash = 0x838B50F94967ACADull;
  f.vertex = true;
  f.dwords = 300;
  f.analyzed = true;
  f.static_register_bound = 12;
  f.dynamic_register_addressing = true;
  f.eM_written = 0x3;
  f.stream_constants = {255, 254};
  sd::Binding b;
  b.index = 0;
  b.fetch_constant = 95;
  b.stride_words = 4;
  sd::Binding::Attribute a;
  a.format = 57;
  a.offset = 2;
  a.is_signed = true;
  b.attributes.push_back(a);
  f.bindings.push_back(b);
  f.float_count = 9;
  f.float_bitmap[0] = 0x1FFull;
  f.loop_bitmap = 0x1;
  f.bool_bitmap[0] = 0x80000000u;
  f.vertex_fetch_bitmap[2] = 0x80000000u;
  f.sq_program_cntl = 0x0E00001Fu;  // vs export mode (bits 24-26) 6, ps export mode bit 27,
                                     // vs_num_reg 31 (32 registers)
  f.storage_buffer_range = 4294967295ull;
  const std::string t = sd::InfoText(f);
  Expect(Has(t, "Vertex shader 838B50F94967ACAD (folded CAECFC54), 300 dwords, analysed yes\n"),
         "info: the head");
  Expect(Has(t, "registers: static bound 12, dynamic (relative) addressing yes\n"), "info: registers");
  Expect(Has(t, "memexport: eM written mask 00000003, stream constants c254 c255\n") ||
             Has(t, "memexport: eM written mask 00000003, stream constants c255 c254\n"),
         "info: exports");
  Expect(Has(t, "  binding 0: fetch constant 95, stride 4 dwords, 1 attributes\n"
                "    format 57 at +2 dwords, signed, exp adjust 0\n"),
         "info: bindings");
  Expect(Has(t, "constants read: 9 float (bitmap 00000000000001FF 0000000000000000 "
                "0000000000000000 0000000000000000), loop 00000001\n"),
         "info: constants");
  Expect(Has(t, "bool constants read: 80000000 00000000"), "info: bools");
  Expect(Has(t, "vertex fetch constants read: 00000000 00000000 80000000\n"), "info: fetch map");
  Expect(Has(t, "SQ_PROGRAM_CNTL 0E00001F (vs export mode 6, vs registers 32), SQ_CONTEXT_MISC "
                "00000000; device "
                "maxStorageBufferRange 4294967295\n"),
         "info: registers and the device");

  sd::DrawFacts d;
  d.submission = 77;
  d.prim = 4;
  d.index_count = 15;
  d.host_vertices = 15;
  d.indexed = true;
  d.vs = 0x838B50F94967ACADull;
  d.flags = sd::kDumpVs | sd::kNoRaster;
  d.raster = true;
  d.scissor[2] = 1280;
  d.scissor[3] = 720;
  d.viewport[2] = 1280;
  d.viewport[3] = 720;
  d.exports = {{0x03A48800u / 4, 573440}};
  d.fetches = {{95, 0x03A48800u / 4 + 64, 16, 2, 3}};
  d.ea = {{255, {{0x1, 0x2, 0x3, 0x4}}}};
  d.loops = {{0, 0x00010100u}};
  d.bools = {{0, 0x80000000u}};
  const std::vector<sd::Export> earlier = {{0x03A48800u / 4, 573440}};
  const std::string line = sd::DrawLine(3, d, &earlier);
  Expect(line ==
             "#3 sub 77 vs 838B50F94967ACAD ps 0000000000000000 prim 4 indices 15 host vertices 15 "
             "indexed NORASTER; raster yes edram 0 depth write no colour mask 0 scissor 0,0 "
             "1280x720 viewport 0.0,0.0 1280.0x720.0; export 03A48800+573440; vf95 03A48900+64 "
             "endian 2 type 3; eA c255 00000001 00000002 00000003 00000004; loop0 00010100; "
             "bools0 80000000; vf95 reads the earlier export 03A48800 at +256 (64 bytes);\n",
         "the draw line: " + line);
  Expect(!Has(sd::DrawLine(0, d, nullptr), "reads the earlier"), "no chain without an earlier draw");
  const std::vector<sd::Export> apart = {{0x10000000u / 4, 64}};
  Expect(sd::ChainText(apart, d.fetches).empty(), "no chain without an overlap");
  const std::vector<sd::Export> touching = {{(0x03A48900u + 64) / 4, 64}};
  Expect(sd::ChainText(touching, d.fetches).empty(), "a range just after the fetch is not read");
  const std::vector<sd::Export> ending = {{0x03A48900u / 4 - 16, 64}};  // ends where the fetch starts
  Expect(sd::ChainText(ending, d.fetches).empty(), "a range just before the fetch is not read");
  const std::vector<sd::Export> before = {{0x03A48900u / 4 - 1, 8}};
  Expect(sd::ChainText(before, d.fetches) ==
             " vf95 reads the earlier export 03A488FC at +4 (4 bytes);",
         "an export ending inside the fetch: " + sd::ChainText(before, d.fetches));
  const std::vector<sd::Export> inside = {{0x03A48920u / 4, 64}};
  Expect(sd::ChainText(inside, d.fetches) ==
             " vf95 reads the earlier export 03A48920 at +0 (32 bytes);",
         "an export starting inside the fetch (never a negative offset): " +
             sd::ChainText(inside, d.fetches));
}

void CheckDumps() {
  sd::Dumps dumps;
  sd::Dumped* d = dumps.Get(1, true);
  Expect(d && d->hash == 1 && d->vertex && !d->basics, "a new shader");
  Expect(dumps.Get(1, true) == d, "the same shader again");
  Expect(dumps.Get(1, false) != d, "the ps of one hash apart");
  for (uint64_t h = 2; h < 40; ++h) dumps.Get(h, true);
  Expect(dumps.list().size() == sd::kMaxShaders, "32 shaders");
  Expect(dumps.refused() == 8, "past 32 refused: " + std::to_string(dumps.refused()));
  dumps.Clear();
  Expect(dumps.list().empty() && dumps.refused() == 0, "Clear");

  d = dumps.Get(5, true);
  for (uint64_t m = 0; m < 16; ++m) {
    Expect(sd::Dumps::WantModification(*d, m), "modification " + std::to_string(m));
    Expect(!sd::Dumps::WantModification(*d, m), "the same modification once");
  }
  Expect(!sd::Dumps::WantModification(*d, 100) && d->modifications_refused == 1, "past 16 refused");
  Expect(!sd::Dumps::WantModification(*d, 100) && d->modifications_refused == 1,
         "a refused one counted once");
  sd::Dumped* r = dumps.Get(7, true);
  Expect(sd::Dumps::WantModification(*r, 3), "a new modification");
  sd::Dumps::ForgetModification(*r, 3);
  Expect(sd::Dumps::WantModification(*r, 3), "a modification the outbox refused is asked for again");
  sd::Dumps::ForgetModification(*r, 12345);  // not there: nothing happens
  Expect(!sd::Dumps::WantModification(*r, 3) && r->modifications.size() == 1, "and then once");

  const uint32_t limit = 3;
  int due = 0;
  for (int n = 0; n < 5; ++n) {
    if (!sd::Dumps::WantDrawLine(*d, limit)) continue;
    due += sd::Dumps::AddDrawLine(*d, "line" + std::to_string(n) + "\n", limit) ? 1 : 0;
  }
  Expect(d->draw_lines == 3 && due == 1 && d->draws_text == "line0\nline1\nline2\n",
         "draw lines up to the count; due once");
  std::vector<sd::Job> jobs = dumps.PendingDrawFiles();
  Expect(jobs.size() == 1 && jobs[0].name == "shader-0000000000000005-vs.draws.txt" &&
             jobs[0].bytes == "line0\nline1\nline2\n",
         "the pending draws file, whole");
  Expect(dumps.PendingDrawFiles().empty(), "pending once");
  sd::Dumped* p = dumps.Get(6, false);
  sd::Dumps::AddDrawLine(*p, "a\n", 16);
  jobs = dumps.PendingDrawFiles();
  Expect(jobs.size() == 1 && jobs[0].name == "shader-0000000000000006-ps.draws.txt", "a partial file");
  sd::Dumps::AddDrawLine(*p, "b\n", 16);
  jobs = dumps.PendingDrawFiles();
  Expect(jobs.size() == 1 && jobs[0].bytes == "a\nb\n", "written over with the lines so far");
  Expect(!sd::Dumps::WantDrawLine(*p, 0), "draws 0: no lines");
  Expect(!sd::Dumps::AddDrawLine(*p, "c\n", 2), "past the count: not due again");
}

void CheckOutbox() {
  sd::Outbox box;
  Expect(box.Push(sd::Job{"a", std::string(4, 'w')}), "push");
  Expect(box.Push(sd::Job{"a", std::string(10, 'x')}), "the same name again: replaced in its place");
  Expect(box.Push(sd::Job{"b", std::string(sd::kOutboxBytes - 10, 'y')}), "push to the cap");
  Expect(!box.Push(sd::Job{"c", "z"}), "past the cap refused");
  Expect(box.TakeRefused() == 1 && box.TakeRefused() == 0, "refused counted, then restarted");
  std::map<std::string, std::string> written;
  int calls = 0;
  auto lines = sd::WritePending(box, "/data/h/logs", [&](const std::string& path, const char* data,
                                                       size_t size) {
    ++calls;
    written[path] = std::string(data, size);
    return path != "/data/h/logs/b";
  });
  Expect(calls == 2 && written["/data/h/logs/a"] == std::string(10, 'x'),
         "one copy a file (the newer), both files written in order");
  Expect(lines.size() == 2 &&
             lines[0] == "Shader dump (fix 296): wrote /data/h/logs/a (10 bytes)" &&
             lines[1] == "Shader dump (fix 296): could not write /data/h/logs/b (" +
                             std::to_string(sd::kOutboxBytes - 10) + " bytes)",
         "the writer's lines");
  const std::vector<std::string> results = box.TakeResults();
  Expect(results == lines, "the lines handed back to the GPU thread");
  Expect(box.TakeResults().empty(), "results once");
  Expect(box.Push(sd::Job{"d", std::string(sd::kOutboxBytes, 'q')}), "the room is back after writing");
  Expect(box.Pending(), "pending");
  Expect(box.Push(sd::Job{"d", std::string(sd::kOutboxBytes - 1, 'r')}),
         "a smaller copy of a queued name fits (its own bytes freed)");
  Expect(!box.Push(sd::Job{"e", "zz"}) && box.TakeRefused() == 1, "the cap counts the replaced copy");
  Expect(!box.Push(sd::Job{"d", std::string(sd::kOutboxBytes + 1, 'r')}) && box.TakeRefused() == 1,
         "a replacing copy past the cap refused");
  Expect(box.Push(sd::Job{"e", "z"}), "the replaced copy's size counted exactly");
  calls = 0;
  sd::WritePending(box, "f", [&](const std::string&, const char*, size_t) { return ++calls, true; });
  lines = sd::WritePending(box, "f", [&](const std::string&, const char*, size_t) { return ++calls, true; });
  Expect(calls == 2 && lines.empty() && !box.Pending(), "nothing queued: nothing written");
  for (int n = 0; n < 6; ++n) box.Push(sd::Job{"j" + std::to_string(n), "x"});
  std::vector<std::string> order;
  auto record = [&](const std::string& path, const char*, size_t) { return order.push_back(path), true; };
  lines = sd::WritePending(box, "f", record);
  Expect(lines.size() == sd::kJobsPerTick && sd::kJobsPerTick == 4 && box.Pending(),
         "a wake writes kJobsPerTick files, the rest wait");
  lines = sd::WritePending(box, "f", record);
  Expect(lines.size() == 2 && !box.Pending(), "the rest the next wake");
  Expect(order.size() == 6 && order[0] == "f/j0" && order[5] == "f/j5", "in queue order");
  for (int n = 0; n < 6; ++n) box.Push(sd::Job{"k" + std::to_string(n), "x"});
  lines = sd::WritePending(box, "f", record, size_t(1) << 20);
  Expect(lines.size() == 6 && !box.Pending(), "the last round takes everything");
}

void CheckTree() {
  const std::string vk = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  const std::string vh = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.h");
  const std::string main_cpp = ReadText("src/canary_game_main.cpp");
  Expect(!vk.empty() && !vh.empty() && !main_cpp.empty(), "the tree's files");
  Expect(Has(vh, "#include \"xbox360ps5/shader_dump.hpp\"") && Has(vh, "bool sd_armed_ = false;"),
         "the header: include, off by default");

  const std::string inner = Body(vk, "bool VulkanCommandProcessor::IssueDrawInner(");
  Expect(!inner.empty(), "IssueDrawInner");
  // The match: one test per draw, after both shaders are known, before the pixel shader's exports
  // and anything recorded; a skip returns at once.
  Expect(InOrder(inner, {"pixel_shader = static_cast<VulkanShader*>(active_pixel_shader());",
                         "if (XE_UNLIKELY(sd_armed_)) {",
                         "sd_flags = sd_matcher_.Match(vertex_shader->ucode_data_hash(),",
                         "pixel_shader ? &sd_ps_hash : nullptr);",
                         "if (sd_flags & xbox360ps5::shader_dump::kSkip) {", "return true;",
                         "draw_util::AddMemExportRanges(regs, *pixel_shader, memexport_ranges_);",
                         "OnVIZSurveyDraw(false);", "draw_memo_settings_.on(",
                         "SubmitBarriersAndEnterRenderTargetCacheRenderPass(",
                         "xbox360ps5::hang_watch::RecordDraw("}),
         "the match and the skip before anything of the draw");
  Expect(inner.find("sd_matcher_.Match(") == inner.rfind("sd_matcher_.Match("), "one match a draw");
  // At the draw: the dump (with the real scissor), then the empty scissor, then the draw.
  Expect(InOrder(inner, {"xbox360ps5::hang_watch::RecordDraw(", "if (XE_UNLIKELY(sd_flags)) {",
                         "if (sd_flags & sd::kDump) {", "ShaderDumpDraw(sd_flags, vertex_shader,",
                         "if (sd_flags & sd::kNoRaster) {", "SetScissor(VkRect2D{});",
                         "OnVIZSurveyDraw(true);", "deferred_command_buffer_.CmdVkDraw("}),
         "the dump and noraster at the draw");
  Expect(InOrder(inner, {"UpdateDynamicState(viewport_info,", "SetScissor(VkRect2D{});"}),
         "the empty scissor after the draw's own (the next draw sets its own again)");
  const std::string dynamic = Body(vk, "void VulkanCommandProcessor::UpdateDynamicState(");
  Expect(Has(dynamic, "SetScissor(scissor_rect);"), "every draw sets its scissor");
  const std::string set_scissor = Body(vk, "void VulkanCommandProcessor::SetScissor(");
  Expect(Has(set_scissor, "dynamic_scissor_.extent.width != scissor.extent.width") &&
             Has(set_scissor, "deferred_command_buffer_.CmdVkSetScissor(0, 1, &dynamic_scissor_);"),
         "SetScissor records a scissor that differs");

  const std::string end = Body(vk, "bool VulkanCommandProcessor::EndSubmission(");
  Expect(InOrder(end, {"GpuTimeRefresh();  // fix 290", "ShaderDumpRefresh();  // fix 296"}),
         "the refresh with the other probes' at the submission's end");
  const std::string refresh = Body(vk, "void VulkanCommandProcessor::ShaderDumpRefresh(");
  Expect(InOrder(refresh, {"now - sd_checked_ < std::chrono::seconds(1)",
                           "sd::Global().TakeResults()", "XBOX360PS5_DATA_ROOT \"/shader-dump.txt\"",
                           "if (!sd_logged_ || next != sd_file_settings_) {", "ShaderDumpFlush();",
                           "sd_matcher_.Set(next);", "sd_dumps_.Clear();",
                           "XELOGW(\"{}\", sd::SwitchLine(next, from));",
                           "sd_armed_ = sd_matcher_.armed();", "ShaderDumpFlush();",
                           "sd::kLinePeriodS", "sd_matcher_.CountLine(window)"}),
         "the refresh: once a second, the writer's lines, the file, a change restarting the dumps, "
         "the draw files every second, the 30 s line");
  const std::string draw = Body(vk, "void VulkanCommandProcessor::ShaderDumpDraw(");
  Expect(InOrder(draw, {"sd_dumps_.Get(shader->ucode_data_hash(), vertex)", "if (!d->basics) {",
                        "base + \".ucode\"", "shader->ucode_dword_count() * sizeof(uint32_t)",
                        "base + \".ucode.txt\", shader->ucode_disassembly()",
                        "base + \".info.txt\", sd::InfoText(ShaderDumpInfo(*shader))",
                        "d->basics = queued;",
                        "sd::Dumps::WantModification(*d, translation->modification())",
                        "translation->translated_binary()",
                        "sd::Dumps::ForgetModification(*d, translation->modification());", "sd::Dumps::WantDrawLine(*d, limit)",
                        "dynamic_scissor_.offset.x", "memexport_ranges_",
                        "regs.GetVertexFetch(binding.fetch_constant)",
                        "XE_GPU_REG_SHADER_CONSTANT_000_X", "XE_GPU_REG_SHADER_CONSTANT_LOOP_00",
                        "XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031", "sd::DrawLine(d->draw_lines,",
                        "sd::Dumps::AddDrawLine(*d, line, limit)", "ShaderDumpFlush();"}),
         "the dump: files once, SPIR-V by modification, draw lines");
  Expect(!Has(draw, "open(") && !Has(draw, "fopen(") && !Has(draw, "write("),
         "no file I/O on the GPU thread");
  const std::string flush = Body(vk, "void VulkanCommandProcessor::ShaderDumpFlush(");
  Expect(Has(flush, "sd_dumps_.PendingDrawFiles()") && Has(flush, "sd::Global().Push("), "the flush");

  Expect(Has(main_cpp, "#include \"xbox360ps5/shader_dump.hpp\""), "the writer's include");
  const size_t run = main_cpp.find("class HangWatchThread {");
  Expect(run != std::string::npos &&
             InOrder(main_cpp, {"void Run() {", "while (!stop_.load()) {", "::usleep(50000);",
                                "auto step = watcher.Observe(now);", "for (const void* object : step.dump)",
                                "xbox360ps5::shader_dump::WritePending(",
                                "xbox360ps5::shader_dump::Global(), folder_.string(), &WriteShaderDumpFile)) {",
                                "EmitLight(line);", "xbox360ps5::shader_dump::Global().Pending();",
                                "&WriteShaderDumpFile, size_t(1) << 20);", "EmitLight(line);",
                                "void GpuState() {"},
                     run),
         "the writer on the hang watch thread: a few files a wake after the observe step, the rest "
         "when the loop ends");
  const std::string writer = Body(main_cpp, "  static bool WriteShaderDumpFile(");
  Expect(InOrder(writer, {"O_WRONLY | O_CREAT | O_TRUNC, 0644", "::write(fd, data + done, size - done)",
                          "::fsync(fd);", "::close(fd);", "return done == size;"}),
         "the writer: whole file, written over, synced");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX296
  CheckWords();
  CheckMatching();
  CheckMatcher();
  CheckNames();
  CheckTexts();
  CheckDumps();
  CheckOutbox();
  CheckTree();
  if (failures) {
    std::printf("check-shader-dump: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: shader dump (fix 296)\n");
  return 0;
#else
  if (ReadText("SOURCES.json").find("296-shader-dump") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 296 but shader_dump.hpp is missing\n");
    return 1;
  }
  std::printf("skipped: fix 296 not in this tree\n");
  return 0;
#endif
}
