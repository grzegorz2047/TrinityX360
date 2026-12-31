// SPDX-License-Identifier: MIT
// Fix 220 (tools/source-1.0.2/fixes/220-pm4-event-write-cfl.patch, upstream xenia-canary
// 28c265ed71): PM4 type 3 opcode 0x59, PM4_EVENT_WRITE_CFL (the cache flush done event), had no
// case in COMMAND_PROCESSOR::ExecutePacketType3. It fell to HitUnimplementedOpcode, which returns
// false, and ExecuteIndirectBuffer then stops: the rest of the indirect buffer was dropped together
// with the packet's own fence write, and a title waiting on that fence hangs or stays black. The
// packet has EVENT_WRITE_SHD's layout (initiator, address, value), so it now runs through
// ExecutePacketType3_EVENT_WRITE_SHD; the packet disassembler knows it too, and fix 96's
// diagnostics count and time it as its own opcode, EVENT_WRITE_CFL.
//
// The GPU code is not built on the host, so the check reads the assembled tree for what the
// dispatcher does and runs a model of it:
//  (a) include/xbox360ps5/frame_cost.hpp (the real header): 0x59 is the fifth event opcode with its
//      own name, the four older opcodes keep their numbers and names, 0x59 is an EVENT_WRITE*
//      packet kind for fix 75, a CFL packet the GPU thread counts and times shows up as
//      EVENT_WRITE_CFL in the events line and gives EVENT_WRITE_SHD nothing;
//  (b) the assembled tree: xenos.h's PM4_EVENT_WRITE_CFL is 0x59; ExecutePacketType3's switch is
//      parsed into opcode -> handler: 0x59 reaches the SHD handler, every other opcode still
//      reaches its own handler (only INDIRECT_BUFFER_PFD and EVENT_WRITE_CFL share one), unknown
//      opcodes still reach HitUnimplementedOpcode, and the indirect buffer loop still stops on a
//      failed packet; the SHD handler reads exactly the three dwords of the layout, writes the
//      value (or the counter) to the address, and counts the packet by its own opcode; the
//      disassembler decodes 0x59 as an SHD-style fence write;
//  (c) a model indirect buffer run through the parsed dispatch: CFL fence write, a MEM_WRITE, an
//      SHD fence write. With the tree's dispatch all three writes land; with 0x59 removed from it
//      (the old dispatch) the CFL fence and everything after it are lost, so the model detects the
//      bug it checks for.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include "xbox360ps5/frame_cost.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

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
std::string Trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t");
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(" \t") + 1 - a);
}
size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
  return n;
}
// The text of a function from its signature to the next top-level definition.
std::string Function(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return "";
  size_t end = text.find("\nbool COMMAND_PROCESSOR::", at + 1);
  const size_t end2 = text.find("\nvoid COMMAND_PROCESSOR::", at + 1);
  if (end2 < end) end = end2;
  return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

namespace fc = xbox360ps5::frame_cost;
constexpr uint32_t Type3(uint32_t opcode, uint32_t count) { return 0xC0000000u | ((count - 1) << 16) | (opcode << 8); }

#ifdef XBOX360PS5_FRAME_COST_EVENT_WRITE_CFL
void CheckFrameCost() {
  Expect(fc::kEventWrite == 0 && fc::kEventWriteShd == 1 && fc::kEventWriteExt == 2 && fc::kEventWriteZpd == 3 &&
             fc::kEventWriteCfl == 4 && fc::kEventOpcodes == 5,
         "EVENT_WRITE_CFL is a fifth opcode; the four older ones keep their numbers");
  Expect(fc::EventOpcodeOf(Type3(0x59, 3)) == fc::kEventWriteCfl && fc::EventOpcodeOf(Type3(0x59, 1)) == fc::kEventWriteCfl,
         "0x59 is EVENT_WRITE_CFL");
  Expect(fc::EventOpcodeOf(Type3(0x46, 1)) == fc::kEventWrite && fc::EventOpcodeOf(Type3(0x58, 3)) == fc::kEventWriteShd &&
             fc::EventOpcodeOf(Type3(0x5A, 2)) == fc::kEventWriteExt && fc::EventOpcodeOf(Type3(0x5B, 1)) == fc::kEventWriteZpd,
         "the four older EVENT_WRITE opcodes");
  Expect(fc::EventOpcodeOf(Type3(0x57, 1)) == fc::kEventOpcodes && fc::EventOpcodeOf(Type3(0x5C, 1)) == fc::kEventOpcodes &&
             fc::EventOpcodeOf(0x00005900u) == fc::kEventOpcodes && fc::EventOpcodeOf(0x40005900u) == fc::kEventOpcodes,
         "the neighbours of 0x59 and type 0/1 words with 0x59 in the opcode bits are not events");
  Expect(std::string(fc::EventOpcodeName(fc::kEventWriteCfl)) == "EVENT_WRITE_CFL" &&
             std::string(fc::EventOpcodeName(fc::kEventWriteShd)) == "EVENT_WRITE_SHD" &&
             std::string(fc::EventOpcodeName(fc::kEventWriteZpd)) == "EVENT_WRITE_ZPD" &&
             std::string(fc::EventOpcodeName(fc::kEventOpcodes)) == "?",
         "the opcode names");
  Expect(fc::PacketKindOf(Type3(0x59, 3)) == fc::kPacketEvents && fc::PacketKindOf(Type3(0x58, 3)) == fc::kPacketEvents &&
             fc::PacketKindOf(Type3(0x5A, 2)) == fc::kPacketEvents && fc::PacketKindOf(Type3(0x57, 1)) == fc::kPacketOther,
         "fix 75 times 0x59 as an EVENT_WRITE* packet");

  fc::EventReporter reporter;
  (void)reporter.Line(1);
  std::thread other([] {
    for (int n = 0; n < 20; ++n) fc::CountEvent(fc::EventOpcodeOf(Type3(0x59, 3)), 4);
  });
  other.join();
  Expect(reporter.Line(1) == "Performance events (GPU thread, every EVENT_WRITE* packet): none",
         "other threads' CFL packets are not counted");

  fc::MarkGpuThread();
  // What the SHD handler does with fix 220: it counts by the packet's own opcode.
  for (int n = 0; n < 300; ++n) fc::CountEvent(fc::EventOpcodeOf(Type3(0x59, 3)), 4);   // CACHE_FLUSH_TS
  for (int n = 0; n < 100; ++n) fc::CountEvent(fc::EventOpcodeOf(Type3(0x58, 3)), 3);   // PS_DONE_TS
  fc::packet_sample_every = 1;
  {
    fc::PacketTimer timer(Type3(0x59, 3));
    const uint64_t start = fc::Ticks();
    while (fc::Ticks() - start < 20000) {
    }
  }
  Expect(fc::event_timed[fc::kEventWriteCfl] == 1 && fc::event_ticks[fc::kEventWriteCfl] >= 20000,
         "a timed CFL packet gives EVENT_WRITE_CFL its own time");
  Expect(fc::event_timed[fc::kEventWriteShd] == 0 && fc::event_timed[fc::kEventWrite] == 0,
         "a CFL packet gives EVENT_WRITE_SHD no time");
  const std::string line = reporter.Line(1);
  std::printf("   %s\n", line.c_str());
  Expect(line.find("Performance events (GPU thread, every EVENT_WRITE* packet): EVENT_WRITE_CFL 300/s, ") == 0 &&
             line.find(" us each (CACHE_FLUSH_TS 300/s); EVENT_WRITE_SHD 100/s, untimed (PS_DONE_TS 100/s)") !=
                 std::string::npos,
         "the events line gives EVENT_WRITE_CFL and EVENT_WRITE_SHD apart");
}
#endif

// opcode -> handler (ExecutePacketType3_X, "inline" for a case with its own code) of the tree's
// ExecutePacketType3 switch.
struct Dispatch {
  std::map<std::string, std::string> by_name;
  std::map<uint32_t, std::string> by_opcode;
  bool default_unimplemented = false;
};

std::map<std::string, uint32_t> Pm4Opcodes(const std::string& xenos) {
  std::map<std::string, uint32_t> out;
  std::istringstream lines(xenos);
  for (std::string line; std::getline(lines, line);) {
    const std::string t = Trim(line);
    if (t.rfind("PM4_", 0) != 0) continue;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    const std::string name = Trim(t.substr(0, eq));
    out[name] = uint32_t(std::stoul(Trim(t.substr(eq + 1)), nullptr, 0));
  }
  return out;
}

Dispatch ParseDispatch(const std::string& pm4, const std::map<std::string, uint32_t>& opcodes) {
  Dispatch d;
  const std::string fn = Function(pm4, "bool COMMAND_PROCESSOR::ExecutePacketType3(uint32_t packet) XE_RESTRICT {");
  const size_t sw = fn.find("    switch (opcode) {\n");
  const size_t def = fn.find("\n      default:\n", sw);
  if (sw == std::string::npos || def == std::string::npos) return d;
  const std::string unimplemented = "\n      default:\n        return COMMAND_PROCESSOR::HitUnimplementedOpcode(opcode, count);";
  d.default_unimplemented = fn.compare(def, unimplemented.size(), unimplemented) == 0;
  std::istringstream lines(fn.substr(sw, def - sw));
  std::vector<std::string> pending;
  for (std::string line; std::getline(lines, line);) {
    const std::string t = Trim(line);
    if (line.rfind("      case PM4_", 0) == 0) {
      const size_t colon = t.find(':');
      pending.push_back(t.substr(5, colon - 5));
      if (t.find('{', colon) != std::string::npos) {
        for (const std::string& name : pending) d.by_name[name] = "inline";
        pending.clear();
      }
      continue;
    }
    if (pending.empty() || t.empty() || t.rfind("//", 0) == 0 || t == "result =") continue;
    std::string handler = "inline";
    const size_t call = t.find("COMMAND_PROCESSOR::ExecutePacketType3_");
    if (call != std::string::npos) {
      const size_t start = call + std::string("COMMAND_PROCESSOR::").size();
      handler = t.substr(start, t.find('(', start) - start);
    }
    for (const std::string& name : pending) d.by_name[name] = handler;
    pending.clear();
  }
  for (const auto& [name, handler] : d.by_name) {
    const auto it = opcodes.find(name);
    if (it != opcodes.end()) d.by_opcode[it->second] = handler;
  }
  return d;
}

// A model GPU for the parsed dispatch (the handlers' semantics are checked against the tree's
// bodies in CheckTree): it runs one indirect buffer of type 3 packets and stops at the first
// failed packet, as ExecuteIndirectBuffer does.
struct ModelGpu {
  std::map<uint32_t, uint32_t> memory;
  uint32_t counter = 77;
  uint32_t packets_run = 0;
  bool RunIndirectBuffer(const std::vector<uint32_t>& words, const std::map<uint32_t, std::string>& dispatch) {
    size_t i = 0;
    while (i < words.size()) {
      const uint32_t packet = words[i++];
      if (packet >> 30 != 3) return false;
      const uint32_t opcode = (packet >> 8) & 0x7F, count = ((packet >> 16) & 0x3FFF) + 1;
      if (i + count > words.size()) return false;
      const auto it = dispatch.find(opcode);
      if (it == dispatch.end()) return false;  // HitUnimplementedOpcode: false, the rest is dropped
      const std::string& handler = it->second;
      if (handler == "ExecutePacketType3_EVENT_WRITE_SHD") {
        const uint32_t initiator = words[i], address = words[i + 1], value = words[i + 2];
        memory[address & ~3u] = (initiator >> 31) & 1 ? counter : value;
        i += 3;
      } else if (handler == "ExecutePacketType3_MEM_WRITE") {
        for (uint32_t k = 1; k < count; ++k) memory[(words[i] & ~3u) + 4 * (k - 1)] = words[i + k];
        i += count;
      } else {
        i += count;
      }
      ++packets_run;
    }
    return true;
  }
};

void CheckTree() {
  const std::string gpu = ".deps/xenia-canary/src/xenia/gpu/";
  const std::string xenos = Read(gpu + "xenos.h");
  const std::string pm4 = Read(gpu + "pm4_command_processor_implement.h");
  const std::string disasm = Read(gpu + "packet_disassembler.cc");
  Expect(!xenos.empty() && !pm4.empty() && !disasm.empty(), "the tree's xenos.h, PM4 implementation and disassembler");

  const auto opcodes = Pm4Opcodes(xenos);
  Expect(opcodes.count("PM4_EVENT_WRITE_CFL") && opcodes.at("PM4_EVENT_WRITE_CFL") == 0x59 &&
             opcodes.count("PM4_EVENT_WRITE_SHD") && opcodes.at("PM4_EVENT_WRITE_SHD") == 0x58 &&
             opcodes.count("PM4_MEM_WRITE") && opcodes.at("PM4_MEM_WRITE") == 0x3D,
         "xenos.h: PM4_EVENT_WRITE_CFL = 0x59 (SHD 0x58, MEM_WRITE 0x3D)");

  const Dispatch d = ParseDispatch(pm4, opcodes);
  Expect(d.by_name.size() > 30 && d.default_unimplemented,
         "ExecutePacketType3's switch parsed, its default still HitUnimplementedOpcode");
  const auto handler_of = [&](const std::string& name) {
    const auto it = d.by_name.find(name);
    return it == d.by_name.end() ? std::string("(none)") : it->second;
  };
  Expect(handler_of("PM4_EVENT_WRITE_CFL") == "ExecutePacketType3_EVENT_WRITE_SHD",
         "0x59 runs ExecutePacketType3_EVENT_WRITE_SHD (was: " + handler_of("PM4_EVENT_WRITE_CFL") + ")");
  // Every other opcode keeps its own handler.
  const std::map<std::string, std::string> shared = {{"PM4_INDIRECT_BUFFER_PFD", "ExecutePacketType3_INDIRECT_BUFFER"},
                                                     {"PM4_EVENT_WRITE_CFL", "ExecutePacketType3_EVENT_WRITE_SHD"}};
  std::set<std::string> shd_users;
  for (const auto& [name, handler] : d.by_name) {
    if (handler == "ExecutePacketType3_EVENT_WRITE_SHD") shd_users.insert(name);
    if (handler == "inline") continue;
    const auto it = shared.find(name);
    const std::string expected = it != shared.end() ? it->second : "ExecutePacketType3_" + name.substr(4);
    Expect(handler == expected, name + " runs " + expected + " (runs " + handler + ")");
  }
  Expect(shd_users == std::set<std::string>{"PM4_EVENT_WRITE_SHD", "PM4_EVENT_WRITE_CFL"},
         "only EVENT_WRITE_SHD and EVENT_WRITE_CFL run the SHD handler");
  Expect(Count(pm4, "case PM4_EVENT_WRITE_CFL:") == 1, "one case for 0x59 in the PM4 implementation");

  const std::string ib = Function(pm4, "void COMMAND_PROCESSOR::ExecuteIndirectBuffer(uint32_t ptr,");
  Expect(ib.find("if (COMMAND_PROCESSOR::ExecutePacket()) {\n        continue;\n      } else {") != std::string::npos &&
             (ib.find("        break;\n      }\n    } while (reader_.read_count());") != std::string::npos ||
              // UCL's core (docs/UCL-CORE.md) also stops when the title is ended.
              ib.find("        break;\n      }\n    } while (reader_.read_count() && !abort_ring_buffer_);") != std::string::npos),
         "an indirect buffer still stops at a failed packet (what dropped the rest of it)");
  const std::string unimplemented = Function(pm4, "bool COMMAND_PROCESSOR::HitUnimplementedOpcode(uint32_t opcode,");
  Expect(unimplemented.find("return false;") != std::string::npos, "an unimplemented opcode still fails its packet");

  const std::string shd = Function(pm4, "bool COMMAND_PROCESSOR::ExecutePacketType3_EVENT_WRITE_SHD(");
  // UCL's core sends off a pending readback between the first two.
  Expect(Count(shd, "reader_.ReadAndSwap<uint32_t>()") == 3 && Count(shd, "reader_.") == 3 &&
             (shd.find("uint32_t initiator = reader_.ReadAndSwap<uint32_t>();\n  uint32_t address = "
                       "reader_.ReadAndSwap<uint32_t>();\n  uint32_t value = reader_.ReadAndSwap<uint32_t>();") !=
                  std::string::npos ||
              shd.find("uint32_t initiator = reader_.ReadAndSwap<uint32_t>();\n  FlushReadbackIfPending();\n"
                       "  uint32_t address = reader_.ReadAndSwap<uint32_t>();\n"
                       "  uint32_t value = reader_.ReadAndSwap<uint32_t>();") != std::string::npos),
         "the SHD handler reads exactly initiator, address, value (the CFL layout)");
  Expect(shd.find("if ((initiator >> 31) & 0x1) {") != std::string::npos && shd.find("data_value = counter_;") != std::string::npos &&
             shd.find("data_value = value;") != std::string::npos && shd.find("address &= ~0x3;") != std::string::npos &&
             shd.find("xe::store(write_destination, data_value);") != std::string::npos,
         "the SHD handler writes the value (or the counter) to the address, as the model does");
  Expect(shd.find("#if XE_PLATFORM_PS5\n  xbox360ps5::frame_cost::CountEvent(xbox360ps5::frame_cost::EventOpcodeOf(packet), "
                  "initiator);") != std::string::npos &&
             shd.find("frame_cost::kEventWriteShd") == std::string::npos,
         "the SHD handler counts the packet by its own opcode (fix 96's counters)");

  const size_t cfl = disasm.find("    case PM4_EVENT_WRITE_CFL: {");
  const size_t cfl_end = disasm.find("\n    case ", cfl + 1);
  const std::string cfl_case = cfl == std::string::npos ? "" : disasm.substr(cfl, cfl_end - cfl);
  Expect(cfl_case.find("\"PM4_EVENT_WRITE_CFL\"") != std::string::npos &&
             cfl_case.find("evws_action.type = Type::kEventWriteSHD;") != std::string::npos &&
             cfl_case.find("evws.initiator = xe::load_and_swap<uint32_t>(ptr + 0);") != std::string::npos &&
             cfl_case.find("evws.address = xe::load_and_swap<uint32_t>(ptr + 4);") != std::string::npos &&
             cfl_case.find("evws.value = xe::load_and_swap<uint32_t>(ptr + 8);") != std::string::npos &&
             cfl_case.find("out_actions.emplace_back(std::move(evws_action));\n      break;") != std::string::npos,
         "the disassembler decodes 0x59 as an SHD-style fence write");

  // (c) the model indirect buffer.
  const uint32_t fence_cfl = 0x1FC4A010, mem = 0x1FC4A020, fence_shd = 0x1FC4A030;
  const std::vector<uint32_t> words = {
      Type3(0x59, 3), 4, fence_cfl | 2, 0x00000055,  // EVENT_WRITE_CFL: CACHE_FLUSH_TS, fence value 0x55
      Type3(0x3D, 2), mem, 0x000000AB,              // MEM_WRITE
      Type3(0x58, 3), 0x80000003, fence_shd, 0,     // EVENT_WRITE_SHD: PS_DONE_TS, write the counter
  };
  ModelGpu now;
  const bool ran = now.RunIndirectBuffer(words, d.by_opcode);
  Expect(ran && now.packets_run == 3 && now.memory[fence_cfl] == 0x55 && now.memory[mem] == 0xAB &&
             now.memory[fence_shd] == now.counter,
         "with the tree's dispatch the CFL fence write and the rest of the buffer land");
  auto old_dispatch = d.by_opcode;
  old_dispatch.erase(0x59);
  ModelGpu old;
  Expect(!old.RunIndirectBuffer(words, old_dispatch) && old.packets_run == 0 && old.memory.empty(),
         "the model detects the old behaviour (no 0x59: the fence and the rest of the buffer are lost)");
}

}  // namespace

int main() {
#ifdef XBOX360PS5_FRAME_COST_EVENT_WRITE_CFL
  CheckFrameCost();
#else
  Expect(false, "frame_cost.hpp without fix 220's EVENT_WRITE_CFL opcode");
#endif
  CheckTree();
  if (failures) {
    std::printf("check-pm4-event-write-cfl: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-pm4-event-write-cfl: ok\n");
  return 0;
}
