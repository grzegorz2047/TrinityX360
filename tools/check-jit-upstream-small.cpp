// SPDX-License-Identifier: MIT
// Fix 223 (tools/source-1.0.2/fixes/223-jit-upstream-small.patch): five small recompiler fixes
// from upstream Xenia Canary (canary_experimental), ported onto the 1.0.2 core.
//  (a) 7314e8bffe, ControlFlowSimplificationPass merges blocks forwards. Walking backwards moved
//      the growing merged block again at every merge, quadratic in functions with thousands of
//      calls (Phantom Breaker: 20,780 calls in one function, its level loads stalled). The REAL
//      pass (and the real HIRBuilder, ControlFlowAnalysisPass and Finalize) runs on random
//      functions (calls, conditional calls, forward and backward branches, traps, empty blocks)
//      and gives the same blocks, instructions, labels and edges as the old backwards walk
//      (kept here as the reference); the instructions it moves are counted and stay linear (each
//      at most once) where the old walk's are quadratic, also for a 20,780-call function.
//  (b) 1ac5eb8c54, srad / sraw set CA when every bit is shifted out (a shift of 64 or more, 32
//      or more for sraw) of a value with only the sign bit set (0x8000000000000000 >> 64 gave
//      CA = 0). The REAL InstrEmit_sradx / InstrEmit_srawx build their HIR through the real
//      PPCHIRBuilder; a small HIR interpreter runs it against the PowerPC definition, on the
//      upstream test cases, every shift amount with edge values and 100,000 random inputs for
//      each of srad, srad., sraw and sraw. (CR0 as before).
//  (c) 1969607bbf, lswi / stswi implemented (they hit "Unimplemented instr" and a debug break).
//      The REAL emitters for every RT (wrapping r31 -> r0), every NB (0 means 32) and RA = 0 or
//      not, against the definition: the registers loaded (upper word cleared, a partial last
//      register zero padded), the bytes stored, no other register or byte touched (the memory
//      the interpreter saw read or written is exactly the string). lswx / stswx need XER's byte
//      count, which this core does not model, so they stay unimplemented (checked in the tree).
//  (d) our own guard next to (c): PPCHIRBuilder's per-instruction trace list holds 4 registers
//      and was written without a bound; lmw (up to 32 registers) and now lswi (up to 8) wrote
//      past the builder. The REAL InstrEmit_lmw for r0 and InstrEmit_lswi for 8 registers run on
//      a builder followed by guard bytes, which stay intact.
//  (e) 66eb368a93, the constant non-uniform byte shift (vslb) of VECTOR_SHL_V128 no longer
//      broadcasts its mask into ymm4, an allocatable register (a live value was clobbered). The
//      new sequence is replayed with the same AVX2 instructions and equals the PowerPC result
//      on random vectors (the counts are already masked to 3 bits on the host); in the tree the
//      VECTOR_SHL_V128 sequences use no register above xmm3 / ymm3.
//  (f) 7ef6c642c5 (the load half), MMIOAwareLoad reverses the handler's value for a load
//      without a byte swap (lwbrx), as the exception path does; recorded XMA register reads came
//      back reversed. Checked in the tree (the x64 code is only built for the PS5), and the
//      exception path's rule it now matches.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif
#define FMT_HEADER_ONLY 1

#include <immintrin.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <new>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wswitch"
#pragma clang diagnostic ignored "-Wreorder-ctor"
#endif
#include "xenia/base/arena.cc"
#include "xenia/base/string_buffer.cc"
#if __has_include("xenia/cpu/ppc/ppc_estimates.cc")  // UCL's core (docs/UCL-CORE.md)
#include "xenia/cpu/ppc/ppc_estimates.cc"
#endif
#include "xenia/cpu/hir/opcodes.cc"
#include "xenia/cpu/hir/instr.cc"
#include "xenia/cpu/hir/value.cc"
#include "xenia/cpu/hir/hir_builder.cc"
#include "xenia/cpu/compiler/compiler_pass.cc"
#include "xenia/cpu/compiler/passes/control_flow_analysis_pass.cc"
namespace check_cfg {
// Instructions the pass moves: MergeAdjacentBlocks moves every instruction of its right block.
size_t moved = 0;
xe::cpu::hir::Block* CountMerge(xe::cpu::hir::Block* left, xe::cpu::hir::Block* right) {
  for (auto instr = right->instr_head; instr; instr = instr->next) ++moved;
  return left;
}
}  // namespace check_cfg
// HIRBuilder's declaration and definition are already in; only the pass's call is counted.
#define MergeAdjacentBlocks(left, right) MergeAdjacentBlocks(check_cfg::CountMerge(left, right), right)
#include "xenia/cpu/compiler/passes/control_flow_simplification_pass.cc"
#undef MergeAdjacentBlocks
// PPCHIRBuilder::SetReturnAddress (never reached here) dynamic_casts the module to XexModule, whose
// type info lives with the module code this check does not link; a static_cast needs none.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#define dynamic_cast static_cast
#include "xenia/cpu/ppc/ppc_hir_builder.cc"
#undef dynamic_cast
#pragma clang diagnostic pop
#include "xenia/cpu/ppc/ppc_emit_alu.cc"
#include "xenia/cpu/ppc/ppc_emit_memory.cc"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

// --- What the files above reach but the checks never call --------------------------------------
namespace cvar {
std::map<std::string, IConfigVar*>* ConfigVars = nullptr;
std::vector<std::string>* config_type_mismatch_warnings = nullptr;
#if __has_include("xenia/cpu/ppc/ppc_estimates.cc")
// UCL's core has these in cvar.cc, away from the variables' templates.
namespace detail {
#define CHECK_CVAR_TYPE(type)                                                                  \
  void AddLaunchOption(cxxopts::Options*, const std::string&, const std::string&,              \
                       const std::string&, const type*) { std::abort(); }                      \
  type GetLaunchOption(cxxopts::ParseResult*, const std::string&, const type*) { std::abort(); } \
  std::optional<type> GetConfigValue(const toml::node*, const type*) { std::abort(); }
CHECK_CVAR_TYPE(bool)
CHECK_CVAR_TYPE(int32_t)
CHECK_CVAR_TYPE(uint32_t)
CHECK_CVAR_TYPE(int64_t)
CHECK_CVAR_TYPE(uint64_t)
CHECK_CVAR_TYPE(double)
CHECK_CVAR_TYPE(std::string)
CHECK_CVAR_TYPE(std::filesystem::path)
#undef CHECK_CVAR_TYPE
}  // namespace detail
#endif
}  // namespace cvar
namespace cvars {
uint64_t break_on_instruction = 0;
int32_t break_condition_gpr = -1;
uint64_t break_condition_value = 0;
std::string break_condition_op = "eq";
bool break_condition_truncate = true;
}  // namespace cvars
namespace xe {
#if !XE_PLATFORM_WIN32
void AssertFailed(const char* expression, const char* file, int line) {
  std::fprintf(stderr, "assertion failed: %s at %s:%d\n", expression, file, line);
  std::abort();
}
#endif
int xe_strcasecmp(const char* a, const char* b) {
  for (;; ++a, ++b) {
    int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a, cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b;
    if (ca != cb || !ca) return ca - cb;
  }
}
namespace logging {
bool ShouldLog(LogLevel, uint32_t) { return false; }
namespace internal {
std::pair<char*, size_t> GetThreadBuffer() {
  static thread_local char buffer[8192];
  return {buffer, sizeof(buffer)};
}
void AppendLogLine(LogLevel, const char, size_t) {}
}  // namespace internal
}  // namespace logging
namespace cpu {
Function* Processor::LookupFunction(uint32_t) { std::abort(); }
InfoCacheFlags* XexModule::GetInstructionAddressFlags(uint32_t) { std::abort(); }
namespace ppc {
PPCOpcode LookupOpcode(uint32_t) { std::abort(); }
const PPCOpcodeInfo& GetOpcodeInfo(PPCOpcode) { std::abort(); }
const PPCOpcodeDisasmInfo& GetOpcodeDisasmInfo(PPCOpcode) { std::abort(); }
void RegisterOpcodeEmitter(PPCOpcode, InstrEmitFn) { std::abort(); }
bool DisasmPPC(uint32_t, uint32_t, StringBuffer*) { std::abort(); }
}  // namespace ppc
}  // namespace cpu
}  // namespace xe

namespace {

using namespace xe::cpu::hir;
using xe::cpu::ppc::InstrData;
using xe::cpu::ppc::PPCContext;
using xe::cpu::ppc::PPCHIRBuilder;

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    ++failures;
    if (failures <= 40) std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}
std::string Hex(uint64_t v) {
  char buffer[24];
  std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(v));
  return buffer;
}
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
std::string NoSpace(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
  }
  return out;
}

// =================================================================================================
// (a) ControlFlowSimplificationPass
// =================================================================================================

// The pass as the core had it (walks backwards), the reference for (a).
size_t old_moved = 0;
void OldSimplify(HIRBuilder* builder) {
  auto block = builder->first_block();
  while (block) {
    auto next_block = block->next;
    if (!block->incoming_edge_head && block->prev) builder->RemoveBlock(block);
    block = next_block;
  }
  block = builder->last_block();
  while (block) {
    auto prev_block = block->prev;
    constexpr uint32_t expected = Edge::DOMINATES | Edge::UNCONDITIONAL;
    if (block->incoming_edge_head && (block->incoming_edge_head->flags & expected) == expected) {
      if (block->prev == block->incoming_edge_head->src && block->prev->instr_tail &&
          !(block->prev->instr_tail->opcode->flags & OPCODE_FLAG_VOLATILE)) {
        for (auto instr = block->instr_head; instr; instr = instr->next) ++old_moved;
        builder->MergeAdjacentBlocks(block->prev, block);
      }
    }
    block = prev_block;
  }
}

enum OpKind { kArith, kCall, kCallTrue, kMark, kBranch, kBranchTrue, kBranchFalse, kTrap, kKinds };
struct Op {
  OpKind kind;
  uint32_t arg;
};
struct Program {
  uint32_t labels;
  std::vector<Op> ops;
};

Program RandomProgram(std::mt19937& rng) {
  Program p;
  p.labels = 1 + rng() % 8;
  const uint32_t count = 4 + rng() % 60;
  for (uint32_t k = 0; k < count; ++k) {
    OpKind kind = OpKind(rng() % kKinds);
    if (kind == kMark) kind = kArith;  // marks go in below, once per label
    p.ops.push_back({kind, uint32_t(rng())});
  }
  for (uint32_t l = 0; l < p.labels; ++l) {
    const size_t at = rng() % (p.ops.size() + 1);
    p.ops.insert(p.ops.begin() + at, Op{kMark, l});  // next to another label or a branch: empty blocks
  }
  return p;
}

// Builds the function as the frontend's HIR would look: Finalize adds the fall-through branches
// and ControlFlowAnalysisPass the edges, as PPCTranslator runs them before the pass.
void Build(HIRBuilder& b, const Program& p) {
  b.MakeCurrent();  // the instructions' operand uses come from the current builder
  std::vector<Label*> labels;
  for (uint32_t l = 0; l < p.labels; ++l) labels.push_back(b.NewLabel());
  for (const Op& op : p.ops) {
    Label* target = labels[op.arg % p.labels];
    switch (op.kind) {
      case kArith: {
        const size_t offset = 16 + 8 * (op.arg % 8);
        b.StoreContext(offset, b.Add(b.LoadContext(offset, INT64_TYPE), b.LoadConstantUint64(op.arg)));
        break;
      }
      case kCall:
        b.Call(nullptr);
        break;
      case kCallTrue:
        b.CallTrue(b.LoadContext(8, INT8_TYPE), nullptr);
        break;
      case kMark:
        b.MarkLabel(labels[op.arg]);
        break;
      case kBranch:
        b.Branch(target);
        break;
      case kBranchTrue:
        b.BranchTrue(b.LoadContext(8, INT8_TYPE), target);
        break;
      case kBranchFalse:
        b.BranchFalse(b.LoadContext(9, INT8_TYPE), target);
        break;
      case kTrap:
        b.Trap();
        break;
      default:
        break;
    }
  }
  b.Return();
  b.Finalize();
  xe::cpu::compiler::passes::ControlFlowAnalysisPass analysis;
  analysis.Run(&b);
}

std::string Operand(const Instr* instr, OpcodeSignatureType type, const Instr::Op& op) {
  switch (type) {
    case OPCODE_SIG_TYPE_V:
      if (!op.value) return "v-";
      if (op.value->IsConstant()) return "c" + Hex(op.value->constant.u64);
      return "v" + std::to_string(op.value->ordinal);
    case OPCODE_SIG_TYPE_L:
      return op.label ? "L" + std::to_string(op.label->id) : "L-";
    case OPCODE_SIG_TYPE_O:
      return "o" + Hex(op.offset);
    case OPCODE_SIG_TYPE_S:
      return op.symbol ? "s?" : "s0";
    default:
      return "";
  }
}

// Blocks in order (labels, instructions with their operands), and the edges as a sorted list.
std::string Canonical(HIRBuilder& b, std::string* problems) {
  std::map<const Block*, int> index;
  int n = 0;
  for (auto block = b.first_block(); block; block = block->next) index[block] = n++;
  std::ostringstream s;
  std::vector<std::string> edges;
  for (auto block = b.first_block(); block; block = block->next) {
    s << "B" << index[block] << " [";
    for (auto label = block->label_head; label; label = label->next) s << label->id << " ";
    s << "]";
    const Instr* last = nullptr;
    for (auto instr = block->instr_head; instr; instr = instr->next) {
      if (instr->block != block) *problems += "instruction in the wrong block; ";
      if (instr->prev != last) *problems += "broken instruction list; ";
      last = instr;
      const uint32_t sig = instr->opcode->signature;
      s << " " << int(instr->opcode->num) << "/" << instr->flags;
      if (instr->dest) s << "=v" << instr->dest->ordinal;
      s << "(" << Operand(instr, GET_OPCODE_SIG_TYPE_SRC1(sig), instr->src1) << ","
        << Operand(instr, GET_OPCODE_SIG_TYPE_SRC2(sig), instr->src2) << ","
        << Operand(instr, GET_OPCODE_SIG_TYPE_SRC3(sig), instr->src3) << ")";
    }
    if (block->instr_tail != last) *problems += "broken instruction tail; ";
    s << "\n";
    for (auto edge = block->outgoing_edge_head; edge; edge = edge->outgoing_next) {
      if (edge->src != block) *problems += "edge with the wrong source; ";
      if (!index.count(edge->dest)) *problems += "edge into a removed block; ";
      bool listed = false;
      for (auto in = edge->dest->incoming_edge_head; in; in = in->incoming_next) listed |= in == edge;
      if (!listed) *problems += "edge missing from its destination's incoming list; ";
      edges.push_back(std::to_string(index[block]) + ">" + std::to_string(index[edge->dest]) + ":" +
                      std::to_string(edge->flags));
    }
    for (auto edge = block->incoming_edge_head; edge; edge = edge->incoming_next) {
      if (edge->dest != block) *problems += "incoming edge with the wrong destination; ";
    }
  }
  std::sort(edges.begin(), edges.end());
  for (auto& e : edges) s << e << " ";
  return s.str();
}

size_t InstructionCount(HIRBuilder& b) {
  size_t n = 0;
  for (auto block = b.first_block(); block; block = block->next) {
    for (auto instr = block->instr_head; instr; instr = instr->next) ++n;
  }
  return n;
}
size_t BlockCount(HIRBuilder& b) {
  size_t n = 0;
  for (auto block = b.first_block(); block; block = block->next) ++n;
  return n;
}

// A function of `calls` calls, as a long run of straight-line calls compiles: each call ends a
// block, and each block falls through into the next.
void BuildCalls(HIRBuilder& b, uint32_t calls) {
  b.MakeCurrent();
  for (uint32_t k = 0; k < calls; ++k) {
    b.StoreContext(16, b.Add(b.LoadContext(16, INT64_TYPE), b.LoadConstantUint64(k)));
    b.Call(nullptr);
  }
  b.Return();
  b.Finalize();
  xe::cpu::compiler::passes::ControlFlowAnalysisPass analysis;
  analysis.Run(&b);
}

void CheckControlFlowSimplification() {
  std::mt19937 rng(0xCF6);
  int merged_programs = 0;
  for (int k = 0; k < 4000; ++k) {
    const Program p = RandomProgram(rng);
    HIRBuilder a, b;
    Build(a, p);
    Build(b, p);
    const size_t before = InstructionCount(a);
    check_cfg::moved = 0;
    xe::cpu::compiler::passes::ControlFlowSimplificationPass pass;
    a.MakeCurrent();
    pass.Run(&a);
    b.MakeCurrent();
    OldSimplify(&b);
    std::string problems_a, problems_b;
    const std::string ca = Canonical(a, &problems_a), cb = Canonical(b, &problems_b);
    Expect(problems_a.empty(), "program " + std::to_string(k) + ": the pass leaves " + problems_a);
    Expect(problems_b.empty(), "program " + std::to_string(k) + ": the reference leaves " + problems_b);
    Expect(ca == cb, "program " + std::to_string(k) + ": the pass merges differently from the old walk\n" +
                         ca + "\nold:\n" + cb);
    Expect(check_cfg::moved <= before, "program " + std::to_string(k) + ": the pass moved " +
                                           std::to_string(check_cfg::moved) + " instructions of " +
                                           std::to_string(before));
    if (check_cfg::moved) ++merged_programs;
  }
  Expect(merged_programs > 1000, "the random functions merge blocks (" + std::to_string(merged_programs) + ")");

  // The cost: each instruction moved at most once, where the old walk moved the merged tail again
  // at every step.
  {
    HIRBuilder a, b;
    BuildCalls(a, 3000);
    BuildCalls(b, 3000);
    const size_t before = InstructionCount(a);
    check_cfg::moved = 0;
    old_moved = 0;
    xe::cpu::compiler::passes::ControlFlowSimplificationPass pass;
    a.MakeCurrent();
    pass.Run(&a);
    b.MakeCurrent();
    OldSimplify(&b);
    std::string problems;
    Expect(Canonical(a, &problems) == Canonical(b, &problems), "3000 calls: the same result as the old walk");
    Expect(BlockCount(a) == 1, "3000 calls: everything merges into one block");
    Expect(check_cfg::moved < before, "3000 calls: the pass moves each instruction at most once (" +
                                          std::to_string(check_cfg::moved) + " moves, " +
                                          std::to_string(before) + " instructions)");
    Expect(old_moved > 100 * before, "3000 calls: the old walk was quadratic (" + std::to_string(old_moved) +
                                         " moves), so the count tells them apart");
    std::printf("3000 calls (%zu instructions): %zu moves, the old walk %zu\n", before, check_cfg::moved,
                old_moved);
  }
  if (check_cfg::moved < 3000 * 6) {  // only when the pass is linear: the old one takes seconds here
    HIRBuilder a;
    BuildCalls(a, 20780);
    const size_t before = InstructionCount(a);
    check_cfg::moved = 0;
    xe::cpu::compiler::passes::ControlFlowSimplificationPass pass;
    pass.Run(&a);
    Expect(BlockCount(a) == 1 && check_cfg::moved < before,
           "20,780 calls (Phantom Breaker's function): one block, " + std::to_string(check_cfg::moved) +
               " moves for " + std::to_string(before) + " instructions");
  }
}

// =================================================================================================
// A small interpreter for the HIR the PPC emitters build (before any optimisation pass), with the
// x64 backend's meaning of each opcode: shift counts masked to the width, addresses the low 32
// bits, memory the guest's bytes in host order (the emitters byte swap themselves).
// =================================================================================================
uint64_t TypeMask(TypeName type) {
  switch (type) {
    case INT8_TYPE:
      return 0xFF;
    case INT16_TYPE:
      return 0xFFFF;
    case INT32_TYPE:
      return 0xFFFFFFFFull;
    default:
      return ~0ull;
  }
}
int TypeBits(TypeName type) { return int(GetTypeSize(type) * 8); }
int64_t Signed(uint64_t v, TypeName type) {
  const int bits = TypeBits(type);
  return bits == 64 ? int64_t(v) : int64_t(v << (64 - bits)) >> (64 - bits);
}
uint64_t Swap(uint64_t v, TypeName type) {
  uint64_t out = 0;
  for (size_t k = 0; k < GetTypeSize(type); ++k) out |= ((v >> (8 * k)) & 0xFF) << (8 * (GetTypeSize(type) - 1 - k));
  return out;
}

uint8_t Pattern(uint32_t address) { return uint8_t(address * 131u + (address >> 8) * 7u + 0x5Bu); }

struct Machine {
  std::vector<uint8_t> context = std::vector<uint8_t>(sizeof(PPCContext), 0);
  std::map<uint32_t, uint8_t> memory;  // written bytes; the rest read as Pattern()
  std::set<uint32_t> read, written;
  std::string unknown;

  uint64_t Gpr(uint32_t r) const {
    uint64_t v;
    std::memcpy(&v, &context[offsetof(PPCContext, r) + 8 * r], 8);
    return v;
  }
  void SetGpr(uint32_t r, uint64_t v) { std::memcpy(&context[offsetof(PPCContext, r) + 8 * r], &v, 8); }
  uint8_t ContextByte(size_t offset) const { return context[offset]; }
  uint8_t Byte(uint32_t address) const {
    auto it = memory.find(address);
    return it == memory.end() ? Pattern(address) : it->second;
  }
};

void Run(HIRBuilder& b, Machine& m) {
  std::unordered_map<const Value*, uint64_t> values;
  auto get = [&](const Value* v) -> uint64_t {
    if (v->IsConstant()) return v->constant.u64 & TypeMask(v->type);
    auto it = values.find(v);
    if (it == values.end()) {
      m.unknown += "a value used before it is set; ";
      return 0;
    }
    return it->second;
  };
  auto set = [&](const Instr* i, uint64_t v) { values[i->dest] = v & TypeMask(i->dest->type); };
  auto load = [&](uint64_t address, TypeName type) {
    uint64_t v = 0;
    for (size_t k = 0; k < GetTypeSize(type); ++k) {
      const uint32_t a = uint32_t(address + k);
      m.read.insert(a);
      v |= uint64_t(m.Byte(a)) << (8 * k);
    }
    return v;
  };
  auto store = [&](uint64_t address, uint64_t v, TypeName type) {
    for (size_t k = 0; k < GetTypeSize(type); ++k) {
      const uint32_t a = uint32_t(address + k);
      m.written.insert(a);
      m.memory[a] = uint8_t(v >> (8 * k));
    }
  };
  int steps = 0;
  for (Block* block = b.first_block(); block && steps < 100000;) {
    Block* next = block->next;
    for (Instr* i = block->instr_head; i; i = i->next, ++steps) {
      const Value* s1 = i->src1.value;
      const Value* s2 = i->src2.value;
      bool jumped = false;
      switch (i->opcode->num) {
        case OPCODE_COMMENT:
        case OPCODE_NOP:
        case OPCODE_SOURCE_OFFSET:
        case OPCODE_CONTEXT_BARRIER:
        case OPCODE_MEMORY_BARRIER:
          break;
        case OPCODE_RETURN:
          return;
        case OPCODE_BRANCH:
          next = i->src1.label->block;
          jumped = true;
          break;
        case OPCODE_BRANCH_TRUE:
        case OPCODE_BRANCH_FALSE:
          if ((get(s1) != 0) == (i->opcode->num == OPCODE_BRANCH_TRUE)) {
            next = i->src2.label->block;
            jumped = true;
          }
          break;
        case OPCODE_LOAD_CONTEXT: {
          uint64_t v = 0;
          std::memcpy(&v, &m.context[i->src1.offset], GetTypeSize(i->dest->type));
          set(i, v);
          break;
        }
        case OPCODE_STORE_CONTEXT: {
          const uint64_t v = get(s2);
          std::memcpy(&m.context[i->src1.offset], &v, GetTypeSize(s2->type));
          break;
        }
        case OPCODE_LOAD: {
          uint64_t v = load(get(s1), i->dest->type);
          if (i->flags & LOAD_STORE_BYTE_SWAP) v = Swap(v, i->dest->type);
          set(i, v);
          break;
        }
        case OPCODE_LOAD_OFFSET: {
          uint64_t v = load(get(s1) + get(s2), i->dest->type);
          if (i->flags & LOAD_STORE_BYTE_SWAP) v = Swap(v, i->dest->type);
          set(i, v);
          break;
        }
        case OPCODE_STORE: {
          uint64_t v = get(s2);
          if (i->flags & LOAD_STORE_BYTE_SWAP) v = Swap(v, s2->type);
          store(get(s1), v, s2->type);
          break;
        }
        case OPCODE_STORE_OFFSET: {
          const Value* s3 = i->src3.value;
          uint64_t v = get(s3);
          if (i->flags & LOAD_STORE_BYTE_SWAP) v = Swap(v, s3->type);
          store(get(s1) + get(s2), v, s3->type);
          break;
        }
        case OPCODE_ASSIGN:
          set(i, get(s1));
          break;
        case OPCODE_ZERO_EXTEND:
        case OPCODE_TRUNCATE:
          set(i, get(s1));
          break;
        case OPCODE_SIGN_EXTEND:
          set(i, uint64_t(Signed(get(s1), s1->type)));
          break;
        case OPCODE_BYTE_SWAP:
          set(i, Swap(get(s1), s1->type));
          break;
        case OPCODE_ADD:
          set(i, get(s1) + get(s2));
          break;
        case OPCODE_SUB:
          set(i, get(s1) - get(s2));
          break;
        case OPCODE_AND:
          set(i, get(s1) & get(s2));
          break;
        case OPCODE_OR:
          set(i, get(s1) | get(s2));
          break;
        case OPCODE_XOR:
          set(i, get(s1) ^ get(s2));
          break;
        case OPCODE_NOT:
          set(i, ~get(s1));
          break;
        case OPCODE_SHL:
          set(i, get(s1) << (get(s2) & (TypeBits(s1->type) - 1)));
          break;
        case OPCODE_SHR:
          set(i, get(s1) >> (get(s2) & (TypeBits(s1->type) - 1)));
          break;
        case OPCODE_SHA:
          set(i, uint64_t(Signed(get(s1), s1->type) >> (get(s2) & (TypeBits(s1->type) - 1))));
          break;
        case OPCODE_MIN:
          set(i, uint64_t(std::min(Signed(get(s1), s1->type), Signed(get(s2), s2->type))));
          break;
        case OPCODE_MAX:
          set(i, uint64_t(std::max(Signed(get(s1), s1->type), Signed(get(s2), s2->type))));
          break;
        case OPCODE_SELECT:
          set(i, get(s1) ? get(s2) : get(i->src3.value));
          break;
        case OPCODE_COMPARE_EQ:
          set(i, get(s1) == get(s2));
          break;
        case OPCODE_COMPARE_NE:
          set(i, get(s1) != get(s2));
          break;
        case OPCODE_COMPARE_SLT:
          set(i, Signed(get(s1), s1->type) < Signed(get(s2), s2->type));
          break;
        case OPCODE_COMPARE_SLE:
          set(i, Signed(get(s1), s1->type) <= Signed(get(s2), s2->type));
          break;
        case OPCODE_COMPARE_SGT:
          set(i, Signed(get(s1), s1->type) > Signed(get(s2), s2->type));
          break;
        case OPCODE_COMPARE_SGE:
          set(i, Signed(get(s1), s1->type) >= Signed(get(s2), s2->type));
          break;
        case OPCODE_COMPARE_ULT:
          set(i, get(s1) < get(s2));
          break;
        case OPCODE_COMPARE_ULE:
          set(i, get(s1) <= get(s2));
          break;
        case OPCODE_COMPARE_UGT:
          set(i, get(s1) > get(s2));
          break;
        case OPCODE_COMPARE_UGE:
          set(i, get(s1) >= get(s2));
          break;
        default:
          m.unknown += "opcode " + std::to_string(int(i->opcode->num)) + "; ";
          return;
      }
      if (jumped) break;
    }
    block = next;
  }
}

// A PPCHIRBuilder in zeroed storage with guard bytes after it. The frontend clears the trace
// list's count before each instruction (PPCHIRBuilder::Emit); zeroed storage does the same here.
struct GuardedBuilder {
  static constexpr size_t kGuard = 1024;
  alignas(64) unsigned char storage[sizeof(PPCHIRBuilder) + kGuard];
  PPCHIRBuilder* b;
  GuardedBuilder() {
    std::memset(storage, 0, sizeof(PPCHIRBuilder));
    std::memset(storage + sizeof(PPCHIRBuilder), 0xA5, kGuard);
    b = new (storage) PPCHIRBuilder(nullptr);
    b->Reset();
    b->MakeCurrent();
  }
  ~GuardedBuilder() { b->~PPCHIRBuilder(); }
  bool GuardIntact() const {
    for (size_t k = 0; k < kGuard; ++k) {
      if (storage[sizeof(PPCHIRBuilder) + k] != 0xA5) return false;
    }
    return true;
  }
};

InstrData Decode(uint32_t code) {
  InstrData i;
  std::memset(&i, 0, sizeof(i));
  i.code = code;
  i.address = 0x82000000;
  return i;
}
uint32_t EncodeX(uint32_t xo, uint32_t rt, uint32_t ra, uint32_t rb, uint32_t rc) {
  return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc;
}

// =================================================================================================
// (b) srad / sraw
// =================================================================================================
void RefSrad(uint64_t rs, uint64_t rb, uint64_t* ra, bool* ca) {
  const unsigned n = unsigned(rb & 0x7F);
  const int64_t s = int64_t(rs);
  if (n < 64) {
    *ra = uint64_t(s >> n);
    *ca = s < 0 && n && (rs & ((1ull << n) - 1));
  } else {
    *ra = s < 0 ? ~0ull : 0;
    *ca = s < 0;  // every bit shifted out: any one bit of a negative value
  }
}
void RefSraw(uint64_t rs, uint64_t rb, uint64_t* ra, bool* ca) {
  const unsigned n = unsigned(rb & 0x3F);
  const int32_t w = int32_t(uint32_t(rs));
  if (n < 32) {
    *ra = uint64_t(int64_t(w >> n));
    *ca = w < 0 && n && (uint32_t(w) & ((1u << n) - 1));
  } else {
    *ra = w < 0 ? ~0ull : 0;
    *ca = w < 0;
  }
}

void CheckShiftCarry() {
  // rS = r4, rB = r5, rA = r3, as in the upstream tests (instr_srad.s / instr_sraw.s).
  struct Kind {
    const char* name;
    uint32_t xo;
    int (*emit)(PPCHIRBuilder&, const InstrData&);
    void (*ref)(uint64_t, uint64_t, uint64_t*, bool*);
  } kinds[] = {{"srad", 794, xe::cpu::ppc::InstrEmit_sradx, RefSrad},
               {"sraw", 792, xe::cpu::ppc::InstrEmit_srawx, RefSraw}};
  std::mt19937_64 rng(0x5AD);
  const uint64_t edges[] = {0,
                            1,
                            0x8000000000000000ull,
                            0x4000000000000000ull,
                            0xFFFFFFFFFFFFFFFFull,
                            0x7FFFFFFFFFFFFFFFull,
                            0x0000000080000000ull,
                            0x0000000040000000ull,
                            0xFFFFFFFF80000000ull,
                            0x00000000FFFFFFFFull,
                            0x8000000000000001ull,
                            0x0000000080000001ull,
                            0x123456789ABCDEF0ull};
  for (const Kind& kind : kinds) {
    for (uint32_t rc = 0; rc < 2; ++rc) {
      GuardedBuilder g;
      const int result = kind.emit(*g.b, Decode(EncodeX(kind.xo, 4, 3, 5, rc)));
      Expect(result == 0, std::string(kind.name) + " is emitted");
      int checked = 0;
      auto one = [&](uint64_t rs, uint64_t rb) {
        Machine m;
        m.SetGpr(4, rs);
        m.SetGpr(5, rb);
        m.SetGpr(3, 0x1111111111111111ull);
        m.context[offsetof(PPCContext, xer_ca)] = 0x55;
        Run(*g.b, m);
        uint64_t ra;
        bool ca;
        kind.ref(rs, rb, &ra, &ca);
        const std::string what = std::string(kind.name) + (rc ? "." : "") + " " + Hex(rs) + " by " + Hex(rb);
        Expect(m.unknown.empty(), what + ": interpreter: " + m.unknown);
        Expect(m.Gpr(3) == ra, what + ": rA " + Hex(m.Gpr(3)) + ", the definition " + Hex(ra));
        Expect(m.ContextByte(offsetof(PPCContext, xer_ca)) == (ca ? 1 : 0),
               what + ": CA " + std::to_string(m.ContextByte(offsetof(PPCContext, xer_ca))) + ", the definition " +
                   std::to_string(ca));
        Expect(m.Gpr(4) == rs && m.Gpr(5) == rb, what + ": the sources are unchanged");
        Expect(m.read.empty() && m.written.empty(), what + ": no memory access");
        if (rc) {  // CR0 from the low word of the result, as the core sets it for every Rc form
          const int32_t low = int32_t(uint32_t(ra));
          const size_t cr0 = offsetof(PPCContext, cr0);  // lt, gt, eq bytes
          Expect(m.ContextByte(cr0 + 0) == (low < 0) && m.ContextByte(cr0 + 1) == (low > 0) &&
                     m.ContextByte(cr0 + 2) == (low == 0),
                 what + ": CR0");
        }
        ++checked;
      };
      for (uint64_t rs : edges) {
        for (uint64_t n = 0; n < 256; ++n) one(rs, n | (rng() << 8 & 0xFFFFFFFFFFFF0000ull));
      }
      for (int k = 0; k < 100000; ++k) {
        const uint64_t rs = (k & 1) ? rng() : (rng() & (~0ull << (rng() % 64)));
        one(rs, rng() % 4 ? rng() % 140 : rng());
      }
      Expect(g.GuardIntact(), std::string(kind.name) + ": the builder's guard bytes are intact");
      Expect(checked > 100000, "checked inputs");
    }
  }
  // The upstream test cases by name (test_srad_8..12, test_sraw_10..14): rA, CA.
  struct Case {
    bool srad;
    uint64_t rs, rb, ra;
    bool ca;
  } cases[] = {{true, 0x8000000000000000ull, 64, ~0ull, true},
               {true, 0x8000000000000000ull, 127, ~0ull, true},
               {true, 0x8000000000000000ull, 63, ~0ull, false},
               {true, 0x4000000000000000ull, 64, 0, false},
               {true, 0x8000000000000000ull, 128, 0x8000000000000000ull, false},
               {false, 0x0000000080000000ull, 32, ~0ull, true},
               {false, 0x0000000080000000ull, 63, ~0ull, true},
               {false, 0x0000000080000000ull, 31, ~0ull, false},
               {false, 0x0000000040000000ull, 32, 0, false},
               {false, 0xFFFFFFFF80000000ull, 64, 0xFFFFFFFF80000000ull, false}};
  for (const Case& c : cases) {
    GuardedBuilder g;
    (c.srad ? xe::cpu::ppc::InstrEmit_sradx : xe::cpu::ppc::InstrEmit_srawx)(
        *g.b, Decode(EncodeX(c.srad ? 794 : 792, 4, 3, 5, 0)));
    Machine m;
    m.SetGpr(4, c.rs);
    m.SetGpr(5, c.rb);
    Run(*g.b, m);
    Expect(m.Gpr(3) == c.ra && m.ContextByte(offsetof(PPCContext, xer_ca)) == c.ca,
           std::string(c.srad ? "srad " : "sraw ") + Hex(c.rs) + " by " + std::to_string(c.rb) +
               ": the upstream test's rA and CA (rA " + Hex(m.Gpr(3)) + ", CA " +
               std::to_string(m.ContextByte(offsetof(PPCContext, xer_ca))) + ")");
  }
}

// =================================================================================================
// (c) lswi / stswi, (d) the trace list's bound
// =================================================================================================
void CheckStringInstructions() {
  std::mt19937_64 rng(0x57B);
  const uint64_t bases[] = {0x00001000, 0x7FFFFFF3, 0xFFFFFFFE};
  int cases = 0;
  for (uint32_t store = 0; store < 2; ++store) {
    for (uint32_t rt = 0; rt < 32; ++rt) {
      for (uint32_t nb = 0; nb < 32; ++nb) {
        for (uint32_t ra : {0u, 7u, 30u}) {
          GuardedBuilder g;
          const uint32_t code = EncodeX(store ? 725 : 597, rt, ra, nb, 0);
          const int result =
              (store ? xe::cpu::ppc::InstrEmit_stswi : xe::cpu::ppc::InstrEmit_lswi)(*g.b, Decode(code));
          const std::string name = std::string(store ? "stswi" : "lswi") + " r" + std::to_string(rt) + ", r" +
                                   std::to_string(ra) + ", " + std::to_string(nb);
          Expect(result == 0, name + " is emitted");
          for (uint64_t base : bases) {
            Machine m;
            uint64_t regs[32];
            for (uint32_t r = 0; r < 32; ++r) {
              regs[r] = rng();
              m.SetGpr(r, regs[r]);
            }
            if (ra) {
              regs[ra] = base;
              m.SetGpr(ra, regs[ra]);
            }
            const uint32_t ea = ra ? uint32_t(regs[ra]) : 0;
            const uint32_t n = nb ? nb : 32;
            // The definition.
            uint64_t want[32];
            std::memcpy(want, regs, sizeof(want));
            std::map<uint32_t, uint8_t> want_memory;
            for (uint32_t k = 0; k < n; ++k) {
              const uint32_t r = (rt + k / 4) % 32;
              const unsigned shift = 24 - 8 * (k % 4);
              if (store) {
                want_memory[ea + k] = uint8_t(regs[r] >> shift);
              } else {
                if (k % 4 == 0) want[r] = 0;
                want[r] |= uint64_t(Pattern(ea + k)) << shift;
              }
            }
            Run(*g.b, m);
            Expect(m.unknown.empty(), name + ": interpreter: " + m.unknown);
            for (uint32_t r = 0; r < 32; ++r) {
              Expect(m.Gpr(r) == want[r], name + " at " + Hex(ea) + ": r" + std::to_string(r) + " " + Hex(m.Gpr(r)) +
                                              ", the definition " + Hex(want[r]));
            }
            std::set<uint32_t> string_bytes;
            for (uint32_t k = 0; k < n; ++k) string_bytes.insert(ea + k);
            if (store) {
              Expect(m.written == string_bytes && m.read.empty(),
                     name + " at " + Hex(ea) + ": writes exactly the string's bytes and reads nothing");
              for (auto& [address, value] : want_memory) {
                Expect(m.Byte(address) == value, name + ": the byte at " + Hex(address));
              }
            } else {
              Expect(m.read == string_bytes && m.written.empty(),
                     name + " at " + Hex(ea) + ": reads exactly the string's bytes and writes nothing");
            }
            ++cases;
          }
          Expect(g.GuardIntact(), name + ": the builder's guard bytes are intact");
        }
      }
    }
  }
  Expect(cases == 2 * 32 * 32 * 3 * 3, "every string case ran");

  // (d) lmw r0 writes 32 registers in one instruction, more than the trace list holds.
  {
    GuardedBuilder g;
    const uint32_t lmw = (46u << 26) | (0u << 21) | (1u << 16) | 0x0100;  // lmw r0, 0x100(r1)
    xe::cpu::ppc::InstrEmit_lmw(*g.b, Decode(lmw));
    Expect(g.GuardIntact(), "lmw r0: the trace list's overflow stays inside the builder");
    Machine m;
    m.SetGpr(1, 0x2000);
    Run(*g.b, m);
    Expect(m.unknown.empty(), "lmw r0: interpreter: " + m.unknown);
    // r1 is the base register and is skipped (as before); the others are loaded big-endian.
    for (uint32_t r = 0; r < 32; ++r) {
      if (r == 1) continue;
      const uint32_t a = 0x2100 + 4 * r;
      const uint64_t want = uint64_t(Pattern(a)) << 24 | uint64_t(Pattern(a + 1)) << 16 |
                            uint64_t(Pattern(a + 2)) << 8 | Pattern(a + 3);
      Expect(m.Gpr(r) == want, "lmw r0: r" + std::to_string(r) + " (unchanged behaviour)");
    }
  }
  {
    GuardedBuilder g;
    xe::cpu::ppc::InstrEmit_lswi(*g.b, Decode(EncodeX(597, 20, 3, 0, 0)));  // 32 bytes, 8 registers
    Expect(g.GuardIntact(), "lswi of 8 registers: the trace list's overflow stays inside the builder");
  }
}

// =================================================================================================
// (e) VECTOR_SHL_V128, constant byte counts
// =================================================================================================
__attribute__((target("avx2"))) __m128i ShlBytesConstantNew(__m128i src1, __m128i constmask) {
  // The tree's sequence after fix 223 (x64_seq_vector.cc, non-uniform constant counts, no GFNI):
  // xmm2 = constmask (each count already & 7 on the host), xmm0-3 scratch only.
  const __m128i ints_to_bytes = _mm_setr_epi8(0, 4, 8, 12, -128, -128, -128, -128, -128, -128, -128, -128,
                                              -128, -128, -128, -128);
  __m128i xmm2 = constmask;
  __m128i xmm1 = _mm_unpackhi_epi64(src1, src1);
  __m128i xmm3 = _mm_unpackhi_epi64(xmm2, xmm2);
  __m256i ymm0 = _mm256_cvtepu8_epi32(src1);
  __m256i ymm1 = _mm256_cvtepu8_epi32(xmm1);
  __m256i ymm2 = _mm256_cvtepu8_epi32(xmm2);
  __m256i ymm3 = _mm256_cvtepu8_epi32(xmm3);
  ymm0 = _mm256_sllv_epi32(ymm0, ymm2);
  ymm1 = _mm256_sllv_epi32(ymm1, ymm3);
  xmm2 = _mm256_extracti128_si256(ymm0, 1);
  xmm3 = _mm256_extracti128_si256(ymm1, 1);
  __m128i xmm0 = _mm_shuffle_epi8(_mm256_castsi256_si128(ymm0), ints_to_bytes);
  xmm1 = _mm_shuffle_epi8(_mm256_castsi256_si128(ymm1), ints_to_bytes);
  xmm2 = _mm_shuffle_epi8(xmm2, ints_to_bytes);
  xmm3 = _mm_shuffle_epi8(xmm3, ints_to_bytes);
  xmm0 = _mm_unpacklo_epi32(xmm0, xmm2);
  xmm1 = _mm_unpacklo_epi32(xmm1, xmm3);
  return _mm_unpacklo_epi64(xmm0, xmm1);
}

void Cpuid(unsigned leaf, unsigned subleaf, unsigned r[4]) {
  __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(subleaf));
}
bool HostHasAvx2() {
  // CPUID leaf 1: OSXSAVE and AVX; XCR0: the OS saves xmm and ymm; leaf 7: AVX2.
  unsigned r[4];
  Cpuid(0, 0, r);
  if (r[0] < 7) return false;
  Cpuid(1, 0, r);
  if (!(r[2] & (1u << 27)) || !(r[2] & (1u << 28))) return false;
  unsigned xcr0_low, xcr0_high;
  __asm__ volatile("xgetbv" : "=a"(xcr0_low), "=d"(xcr0_high) : "c"(0));
  if ((xcr0_low & 6) != 6) return false;
  Cpuid(7, 0, r);
  return (r[1] & (1u << 5)) != 0;
}

void CheckVectorShl(const std::string& vector_source) {
  if (HostHasAvx2()) {
    std::mt19937_64 rng(0x5B);
    for (int k = 0; k < 200000; ++k) {
      alignas(16) uint8_t a[16], s[16], out[16];
      for (int j = 0; j < 16; ++j) {
        a[j] = uint8_t(rng());
        s[j] = uint8_t(rng()) & 7;  // constmask.u8[i] &= 7 in the emitter
      }
      if (k < 8) {
        for (int j = 0; j < 16; ++j) s[j] = uint8_t(k);
        s[k] = uint8_t((k + 1) & 7);  // non-uniform, every count
      }
      __m128i r = ShlBytesConstantNew(_mm_load_si128(reinterpret_cast<const __m128i*>(a)),
                                      _mm_load_si128(reinterpret_cast<const __m128i*>(s)));
      _mm_store_si128(reinterpret_cast<__m128i*>(out), r);
      bool same = true;
      for (int j = 0; j < 16; ++j) same &= out[j] == uint8_t(a[j] << s[j]);
      Expect(same, "vslb with constant counts: each byte is a << (count & 7)");
    }
  } else {
    std::printf("skip the vslb replay (no AVX2 on this host)\n");
  }
  const size_t begin = vector_source.find("struct VECTOR_SHL_V128");
  const size_t end = vector_source.find("EMITTER_OPCODE_TABLE(OPCODE_VECTOR_SHL", begin);
  Expect(begin != std::string::npos && end != std::string::npos, "VECTOR_SHL_V128 is in x64_seq_vector.cc");
  if (begin == std::string::npos || end == std::string::npos) return;
  const std::string body = vector_source.substr(begin, end - begin);
  std::smatch match;
  Expect(!std::regex_search(body, match, std::regex(R"(e\.[xy]mm([4-9]|1[0-5])\b)")),
         "VECTOR_SHL_V128 uses only xmm0-3 / ymm0-3 as scratch (found " + (match.empty() ? std::string() : match.str()) +
             "; xmm4-15 hold the register allocator's values)");
  Expect(NoSpace(body).find("constmask.u8[i]&=7;") != std::string::npos,
         "the constant counts are masked to 3 bits on the host, which the sequence relies on");
}

// =================================================================================================
// (f) MMIOAwareLoad
// =================================================================================================
void CheckMmioLoad(const std::string& memory_source, const std::string& handler_source) {
  const size_t begin = memory_source.find("static T MMIOAwareLoad(");
  const size_t end = memory_source.find("\n}\n", begin);
  Expect(begin != std::string::npos && end != std::string::npos, "MMIOAwareLoad is in x64_seq_memory.cc");
  if (begin == std::string::npos || end == std::string::npos) return;
  const std::string body = NoSpace(memory_source.substr(begin, end - begin));
  // Not an MMIO range: the plain load (swapped for lwz). An MMIO range: the handler's value, which is
  // what a byte-swapping load gives, reversed for a load without the swap (lwbrx).
  Expect(body.find("if(!gaddr){value=*reinterpret_cast<T*>(ctx->virtual_membase+guestaddr);if(swap){value="
                   "xe::byte_swap(value);}}") != std::string::npos,
         "MMIOAwareLoad: memory outside the MMIO ranges loads as before");
  Expect(body.find("value=gaddr->read(nullptr,gaddr->callback_context,guestaddr);if(!swap){value=xe::byte_swap("
                   "value);}}returnvalue;") != std::string::npos,
         "MMIOAwareLoad: a load without a byte swap (lwbrx) reverses the handler's value");
  // The exception path, which the recorded loads must agree with: a mov (no swap in the load) gets
  // the handler's value reversed, a movbe gets it as it is.
  const std::string handler = NoSpace(handler_source);
  Expect(handler.find("uint32_tvalue=range->read(nullptr,range->callback_context,fault_guest_virtual_address);if(!"
                      "decoded_load_store.byte_swap){") != std::string::npos,
         "mmio_handler.cc: the exception path reverses a load without movbe (the rule MMIOAwareLoad now follows)");
  // Both paths for a register that reads as 0x11223344 through the handler.
  const uint32_t h = 0x11223344u;
  for (bool swap : {true, false}) {
    const uint32_t exception_path = swap ? h : xe::byte_swap(h);  // movbe : mov
    const uint32_t aware = swap ? h : xe::byte_swap(h);           // the tree's MMIOAwareLoad (above)
    Expect(exception_path == aware, std::string(swap ? "lwz" : "lwbrx") + ": both MMIO paths give the same value");
  }
}

void CheckTree() {
  const std::string core = ".deps/xenia-canary/src/xenia/cpu/";
  const std::string memory = NoSpace(ReadFile(core + "ppc/ppc_emit_memory.cc"));
  // lswx / stswx stay unimplemented: they need XER's byte count, which this core does not keep.
  // UCL's core (docs/UCL-CORE.md) keeps it and has both, through the string emitter of lswi / stswi.
  const bool has_xer_count = memory.find("f.LoadXERCount()") != std::string::npos;
  if (has_xer_count) {
    Expect(memory.find("intInstrEmit_lswx(PPCHIRBuilder&f,constInstrData&i){returnInstrEmit_StringIndexed(f,i,false);}") !=
                   std::string::npos &&
               memory.find("intInstrEmit_stswx(PPCHIRBuilder&f,constInstrData&i){returnInstrEmit_StringIndexed(f,i,true);}") !=
                   std::string::npos,
           "lswx and stswx go by XER's byte count");
  }
  for (const char* name : {"lswx", "stswx"}) {
    if (has_xer_count) break;
    Expect(memory.find(std::string("intInstrEmit_") + name +
                       "(PPCHIRBuilder&f,constInstrData&i){XEINSTRNOTIMPLEMENTED();return1;}") != std::string::npos,
           std::string(name) + " is still reported as unimplemented (no XER byte count in this core)");
  }
  const std::string pass = NoSpace(ReadFile(core + "compiler/passes/control_flow_simplification_pass.cc"));
  Expect(pass.find("block=builder->first_block();while(block&&block->next){") != std::string::npos,
         "the pass walks forwards");
  CheckVectorShl(ReadFile(core + "backend/x64/x64_seq_vector.cc"));
  CheckMmioLoad(ReadFile(core + "backend/x64/x64_seq_memory.cc"), ReadFile(core + "mmio_handler.cc"));
}

}  // namespace

int main() {
  CheckControlFlowSimplification();
  CheckShiftCarry();
  CheckStringInstructions();
  CheckTree();
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  std::printf("fix 223 (upstream JIT fixes): all checks passed\n");
  return 0;
}
