// SPDX-License-Identifier: MIT
// Fix 221 (tools/source-1.0.2/fixes/221-longjmp-resolve-guards.patch): three guards on the longjmp
// path of host/guest stack synchronization, ported from xenia-edge 21e7fad85, c8f8e7bad and
// 6e304ab86 (BSD-3-Clause). A guest branch to a return site whose frame is gone (longjmp) is
// resolved by ResolveLongjmp (x64_emitter.cc) to that site's code inside a translated function,
// where the stack synchronization helper (x64_backend.cc) walks the thread's stackpoints to find
// the host stack to continue on. Before the fix:
//  - ResolveLongjmp could land on a function's first instruction, whose code follows the prolog:
//    the body ran without its frame on a misaligned host stack (the same crash class as fix 200's
//    Culdcept Saga SIGBUS). Its test "host address != machine_code()" never rejected anything;
//  - ResolveLongjmp resolved when every stackpoint's guest stack was below r1, and the helper's
//    first walk then ran off the array into its debug break (int3);
//  - the helper's return address walk could step below stackpoint 0 (code that keeps r1 across
//    calls gives several stackpoints the same guest stack) and read stackpoints[-1], 4 GiB - 16
//    bytes past the array, as the host stack to continue on.
// The guards now live in x64_longjmp_guards.h, which both files use. The check has four parts:
//  (a) the REAL EmitStackSyncSearch, emitted with Xbyak into executable memory with its operands on
//      a fake backend context, run on hand-made and 200,000 random stackpoint arrays (both
//      kX64FlagsIndependentVars encodings): it agrees with a reference model of the guarded walk
//      (path, restored host stack - r11, new depth); a copy of the pre-fix search agrees with the
//      model of the old walk wherever that stays in bounds, and the old and new walks give the
//      same result in every such case (regular games unchanged); the hand-made cases of
//      21e7fad85 (no match down to stackpoint 0, a match at stackpoint 0) restore stackpoint 0
//      where the old walk read below the array;
//  (b) the REAL LongjmpHasFrameToRestore against the old decision: the same answer except when
//      every stackpoint is below r1; wherever it says yes, the real helper restores a frame (never
//      the debug break); where only the old one said yes, the helper hits the debug break;
//  (c) the REAL LongjmpLandingInBody with fake functions: a function that starts at the target is
//      skipped, one containing it in its body is used, the old loop took the first one;
//  (d) the assembled tree: ResolveLongjmp uses both guards and no machine_code() test is left, the
//      helper emits the search through the header with the real operands, layout and flags (fix
//      191's unwind fast path and the debug break stay), no second copy of the walk is left,
//      ResolveFunction and fix 191's ResolveDynamicReturn still go through ResolveLongjmp, and
//      X64BackendStackpoint has the layout copied here.
// A tree without the header is skipped, unless its SOURCES.json lists fix 221 (then it fails).
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool TreeListsFix221() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str().find("\"tools/source-1.0.2/fixes/221-longjmp-resolve-guards.patch\"") !=
         std::string::npos;
}

}  // namespace

#if !defined(__x86_64__) && !defined(_M_X64)
int main() {
  std::printf("skip check-longjmp-resolve-guards (not an x86-64 host)\n");
  return 0;
}
#elif !__has_include("xenia/cpu/backend/x64/x64_longjmp_guards.h")
int main() {
  if (TreeListsFix221()) {
    std::printf("FAIL: SOURCES.json lists fix 221 as applied, but there is no "
                "xenia/cpu/backend/x64/x64_longjmp_guards.h\n");
    return 1;
  }
  std::printf("skip check-longjmp-resolve-guards (fix 221 left out of this tree)\n");
  return 0;
}
#else

#define XBYAK_NO_OP_NAMES
#include "xenia/cpu/backend/x64/x64_longjmp_guards.h"

using xe::cpu::backend::x64::EmitStackSyncSearch;
using xe::cpu::backend::x64::LongjmpHasFrameToRestore;
using xe::cpu::backend::x64::LongjmpLandingInBody;
using xe::cpu::backend::x64::StackSyncSearchLayoutOf;

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Hex(uint64_t v) {
  char text[32];
  std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(v));
  return text;
}

// X64BackendStackpoint's layout (x64_backend.h; part (d) checks the tree still has it).
struct Stackpoint {
  uint64_t host_stack_;
  unsigned guest_stack_;
  unsigned guest_return_address_;
};
static_assert(sizeof(Stackpoint) == 16);

// The fields the search reads through its operands.
struct FakeContext {
  Stackpoint* stackpoints;
  uint32_t depth;
  uint32_t pad;
  uint64_t r1;
};

// What the driver hands the search and what it saw when the search jumped to r8.
struct Io {
  uint64_t saved_rsp;
  uint64_t in_rbx;  // the value the search pushes and pops into r9 ("guest retaddr")
  uint64_t in_r11;  // the caller's stack size
  uint64_t entry_rsp;
  uint64_t out_rsp;
  uint64_t out_rcx;
  uint64_t out_rbx;
  uint64_t path;  // 1 = reached r8, 2 = signed_underflow (the helper's debug break)
};

FakeContext g_ctx;
Io g_io;
constexpr int kMaxStackpoints = 64;
Stackpoint g_stackpoints[kMaxStackpoints];
alignas(64) uint8_t g_host_stacks[0x10000];  // what the host_stack_ fields point into

uint64_t HostStackOf(int index) {
  return reinterpret_cast<uint64_t>(g_host_stacks) + 0x8000 + 0x100 * static_cast<uint64_t>(index);
}

// The pre-fix search, copied from the base tree's EmitGuestAndHostSynchronizeStackHelper (after
// fix 191's unwind fast path, which is unchanged), to show what the guards change.
void EmitOldSearch(Xbyak::CodeGenerator& e, const Xbyak::Address& stackpoints,
                   const Xbyak::Address& depth, const Xbyak::Address& guest_sp, bool fiv,
                   Xbyak::Label& signed_underflow) {
  using namespace Xbyak::util;
  constexpr auto kNear = Xbyak::CodeGenerator::T_NEAR;
  e.push(rbx);
  e.mov(rbx, stackpoints);
  e.mov(eax, depth);
  e.lea(ecx, e.ptr[eax - 1]);
  e.mov(r9d, guest_sp);
  Xbyak::Label looper, loopout;
  e.xor_(r12d, r12d);
  e.L(looper);
  e.imul(edx, ecx, sizeof(Stackpoint));
  e.mov(r10d, e.ptr[rbx + rdx + offsetof(Stackpoint, guest_stack_)]);
  e.cmp(r10d, r9d);
  e.jae(loopout, kNear);
  e.inc(r12d);
  if (fiv) {
    e.dec(ecx);
  } else {
    e.sub(ecx, 1);
  }
  e.js(signed_underflow, kNear);
  e.jmp(looper, kNear);
  e.L(loopout);
  Xbyak::Label skip_adjust, we_good;
  e.cmp(r12d, 1);
  e.jle(skip_adjust, kNear);
  e.pop(r9);
  Xbyak::Label search_for_retaddr, we_good_but_increment, checkbp;
  e.L(search_for_retaddr);
  e.imul(edx, ecx, sizeof(Stackpoint));
  e.cmp(r10d, e.ptr[rbx + rdx + offsetof(Stackpoint, guest_stack_)]);
  e.jnz(we_good_but_increment, kNear);
  e.cmp(r9d, e.ptr[rbx + rdx + offsetof(Stackpoint, guest_return_address_)]);
  e.jz(we_good, kNear);
  e.dec(ecx);
  e.jmp(search_for_retaddr, kNear);
  e.L(we_good_but_increment);
  e.add(edx, static_cast<uint32_t>(sizeof(Stackpoint)));
  e.inc(ecx);
  e.jmp(checkbp, kNear);
  e.L(we_good);
  e.sub(edx, static_cast<uint32_t>(sizeof(Stackpoint)));
  e.dec(ecx);
  e.L(checkbp);
  e.mov(rsp, e.ptr[rbx + rdx + offsetof(Stackpoint, host_stack_)]);
  if (fiv) {
    e.inc(ecx);
  } else {
    e.add(ecx, 1);
  }
  e.sub(rsp, r11);
  e.mov(depth, ecx);
  e.jmp(r8);
  e.L(skip_adjust);
  e.pop(rbx);
  e.jmp(r8);
}

// Emits: a driver callable from C++ (saves every callee-saved register of both ABIs), the
// search (the real one or the old copy) with r8 = landing, and the landing / underflow stubs.
class Harness : public Xbyak::CodeGenerator {
 public:
  Harness(bool real, bool fiv) : Xbyak::CodeGenerator(8192) {
    using namespace Xbyak::util;
    Xbyak::Label search, landing, underflow, restore;
    const Xbyak::Reg64 saved[8] = {rbx, rbp, rsi, rdi, r12, r13, r14, r15};
    for (auto& r : saved) push(r);
    mov(rax, reinterpret_cast<uint64_t>(&g_io));
    mov(qword[rax + offsetof(Io, saved_rsp)], rsp);
    mov(rsi, reinterpret_cast<uint64_t>(&g_ctx));
    mov(rbx, qword[rax + offsetof(Io, in_rbx)]);
    mov(r11, qword[rax + offsetof(Io, in_r11)]);
    lea(r8, ptr[rip + landing]);
    mov(qword[rax + offsetof(Io, entry_rsp)], rsp);
    mov(qword[rax + offsetof(Io, path)], 0);
    mov(rcx, 0x5555555555555555ull);
    jmp(search, T_NEAR);

    align(16);
    L(search);
    const Xbyak::Address sp_ptr = ptr[rsi + offsetof(FakeContext, stackpoints)];
    const Xbyak::Address depth_ptr = ptr[rsi + offsetof(FakeContext, depth)];
    const Xbyak::Address r1_ptr = ptr[rsi + offsetof(FakeContext, r1)];
    if (real) {
      EmitStackSyncSearch(*this, sp_ptr, depth_ptr, r1_ptr, StackSyncSearchLayoutOf<Stackpoint>(),
                          fiv, underflow);
    } else {
      EmitOldSearch(*this, sp_ptr, depth_ptr, r1_ptr, fiv, underflow);
    }
    // What the helper's caller emits after the search: its debug break. Here it reports.
    L(underflow);
    mov(rax, reinterpret_cast<uint64_t>(&g_io));
    mov(qword[rax + offsetof(Io, path)], 2);
    jmp(restore, T_NEAR);

    align(16);
    L(landing);
    mov(rax, reinterpret_cast<uint64_t>(&g_io));
    mov(qword[rax + offsetof(Io, out_rsp)], rsp);
    mov(qword[rax + offsetof(Io, out_rcx)], rcx);
    mov(qword[rax + offsetof(Io, out_rbx)], rbx);
    mov(qword[rax + offsetof(Io, path)], 1);
    L(restore);
    mov(rsp, qword[rax + offsetof(Io, saved_rsp)]);
    for (int i = 7; i >= 0; --i) pop(saved[i]);
    ret();
    ready();
    entry_ = reinterpret_cast<void (*)()>(const_cast<uint8_t*>(getCode()));
  }
  void Run() { entry_(); }

 private:
  void (*entry_)() = nullptr;
};

struct State {
  int depth = 0;
  uint32_t r1 = 0;
  uint32_t rbx = 0;  // compared against guest_return_address_
  uint32_t r11 = 0;
  Stackpoint sps[kMaxStackpoints] = {};
};

enum Path { kSkip = 0, kRestore = 1, kUnderflow = 2, kOutOfBounds = 3 };
struct Outcome {
  Path path = kSkip;
  int restored = -1;  // stackpoint index whose host stack is restored
  uint64_t rsp = 0;   // for kRestore: host_stack_ - r11
  uint32_t depth = 0; // stackpoint depth afterwards
};

// The search's algorithm, written out in C++. |guarded| = with fix 221's two walk guards.
Outcome Model(const State& s, bool guarded) {
  Outcome o;
  int i = s.depth - 1;
  int frames = 0;
  for (;;) {
    if (s.sps[i].guest_stack_ >= s.r1) break;
    ++frames;
    if (--i < 0) {
      o.path = kUnderflow;
      return o;
    }
  }
  if (frames <= 1) {
    o.path = kSkip;
    o.depth = static_cast<uint32_t>(s.depth);
    return o;
  }
  const uint32_t r10 = s.sps[i].guest_stack_;
  int index;
  for (;;) {
    if (s.sps[i].guest_stack_ != r10) {
      index = i + 1;
      break;
    }
    if (s.sps[i].guest_return_address_ == s.rbx) {
      if (guarded && i == 0) {
        index = 0;
      } else {
        index = i - 1;
      }
      break;
    }
    if (--i < 0) {
      index = guarded ? 0 : -1;
      break;
    }
  }
  if (index < 0) {
    o.path = kOutOfBounds;  // the old walk reads stackpoints[-1] (4 GiB - 16 bytes away)
    return o;
  }
  o.path = kRestore;
  o.restored = index;
  o.rsp = s.sps[index].host_stack_ - s.r11;
  o.depth = static_cast<uint32_t>(index + 1);
  return o;
}

Outcome RunEmitted(Harness& h, const State& s) {
  std::memcpy(g_stackpoints, s.sps, sizeof(g_stackpoints));
  g_ctx = {};
  g_ctx.stackpoints = g_stackpoints;
  g_ctx.depth = static_cast<uint32_t>(s.depth);
  g_ctx.r1 = 0xDEAD000000000000ull | s.r1;  // only the low 32 bits are read
  g_io = {};
  g_io.in_rbx = 0xBEEF000000000000ull | s.rbx;  // r9d: only the low 32 bits are compared
  g_io.in_r11 = s.r11;
  h.Run();
  Outcome o;
  if (g_io.path == 2) {
    o.path = kUnderflow;
    return o;
  }
  if (g_io.path != 1) {
    o.path = kOutOfBounds;
    return o;
  }
  if (g_io.out_rsp == g_io.entry_rsp && g_io.out_rbx == g_io.in_rbx) {
    o.path = kSkip;
    o.depth = g_ctx.depth;
    return o;
  }
  o.path = kRestore;
  o.rsp = g_io.out_rsp;
  o.depth = g_ctx.depth;
  for (int i = 0; i < s.depth; ++i) {
    if (s.sps[i].host_stack_ - s.r11 == o.rsp) o.restored = i;
  }
  return o;
}

bool Same(const Outcome& a, const Outcome& b) {
  if (a.path != b.path) return false;
  if (a.path == kRestore) return a.rsp == b.rsp && a.depth == b.depth;
  if (a.path == kSkip) return a.depth == b.depth;
  return true;
}

std::string Describe(const Outcome& o) {
  switch (o.path) {
    case kSkip:
      return "skip (depth " + std::to_string(o.depth) + ")";
    case kRestore:
      return "restore stackpoint " + std::to_string(o.restored) + " rsp " + Hex(o.rsp) +
             " depth " + std::to_string(o.depth);
    case kUnderflow:
      return "debug break";
    default:
      return "out of bounds";
  }
}

std::string Describe(const State& s) {
  std::string t = "depth " + std::to_string(s.depth) + " r1 " + Hex(s.r1) + " retaddr " +
                  Hex(s.rbx) + " [";
  for (int i = 0; i < s.depth; ++i) {
    t += (i ? " " : "") + Hex(s.sps[i].guest_stack_) + "/" + Hex(s.sps[i].guest_return_address_);
  }
  return t + "]";
}

uint64_t g_rng = 0x9E3779B97F4A7C15ull;
uint32_t Next() {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return static_cast<uint32_t>(g_rng >> 16);
}

State RandomState() {
  State s;
  s.depth = 1 + static_cast<int>(Next() % 12);
  // Stackpoint 0 is the oldest frame: its guest stack is the highest. Deeper frames are lower or
  // the same (code that keeps r1 across its calls). Some stacks sit above 0x80000000.
  uint32_t gs = (Next() & 1) ? 0x70010000u : 0x9F010000u;
  const uint32_t retaddrs[4] = {0x82000100u, 0x82000200u, 0x82000300u, 0x82000400u};
  for (int i = 0; i < s.depth; ++i) {
    s.sps[i].host_stack_ = HostStackOf(i);
    s.sps[i].guest_stack_ = gs;
    s.sps[i].guest_return_address_ = retaddrs[Next() % 4];
    const uint32_t step = Next() % 4;
    gs -= step == 0 ? 0 : 0x10 * step;
  }
  // r1 at, just above or below one of the frames, above all, or below all.
  const uint32_t pick = Next() % 6;
  const int at = static_cast<int>(Next() % static_cast<uint32_t>(s.depth));
  if (pick == 0) {
    s.r1 = s.sps[0].guest_stack_ + 0x100;
  } else if (pick == 1) {
    s.r1 = s.sps[s.depth - 1].guest_stack_ - 0x8;
  } else if (pick == 2) {
    s.r1 = s.sps[at].guest_stack_ + 0x8;
  } else {
    s.r1 = s.sps[at].guest_stack_;
  }
  s.rbx = (Next() % 5 == 0) ? 0x82000500u : retaddrs[Next() % 4];
  s.r11 = 0x8 * (Next() % 0x40);
  return s;
}

// Three stackpoints sharing one guest stack, then two deeper frames; r1 = that stack.
State SharedStackCase(uint32_t retaddr) {
  State s;
  s.depth = 5;
  const uint32_t gs[5] = {0x70001000, 0x70001000, 0x70001000, 0x70000F00, 0x70000E00};
  const uint32_t ra[5] = {0x82000100, 0x82000200, 0x82000300, 0x82000400, 0x82000500};
  for (int i = 0; i < 5; ++i) s.sps[i] = {HostStackOf(i), gs[i], ra[i]};
  s.r1 = 0x70001000;
  s.rbx = retaddr;
  s.r11 = 0x48;
  return s;
}

void PartA() {
  for (int fiv = 0; fiv < 2; ++fiv) {
    Harness real(true, fiv != 0);
    Harness old(false, fiv != 0);
    const std::string enc = fiv ? " (dec/inc)" : " (sub/add)";

    // 21e7fad85, the dec path: no stackpoint with this stack has the return address.
    {
      const State s = SharedStackCase(0x82000999);
      const Outcome m = Model(s, true);
      const Outcome r = RunEmitted(real, s);
      Expect(Model(s, false).path == kOutOfBounds,
             "the old walk reads below stackpoint 0 with no return address match" + enc);
      Expect(m.path == kRestore && m.restored == 0 && m.depth == 1,
             "the guarded model restores stackpoint 0: " + Describe(m) + enc);
      Expect(Same(r, m), "no match down to stackpoint 0: real " + Describe(r) + ", model " +
                             Describe(m) + enc);
      Expect(r.rsp == HostStackOf(0) - 0x48, "the restored rsp is stackpoint 0's minus r11" + enc);
    }
    // 21e7fad85, the match path: stackpoint 0 has the return address (no older one to go to).
    {
      const State s = SharedStackCase(0x82000100);
      const Outcome m = Model(s, true);
      const Outcome r = RunEmitted(real, s);
      Expect(Model(s, false).path == kOutOfBounds,
             "the old walk goes below a match at stackpoint 0" + enc);
      Expect(m.path == kRestore && m.restored == 0 && m.depth == 1, "match at 0: " + Describe(m));
      Expect(Same(r, m), "match at stackpoint 0: real " + Describe(r) + ", model " + Describe(m) +
                             enc);
    }
    // A match at stackpoint 1: both walks restore stackpoint 0, as before the fix.
    {
      const State s = SharedStackCase(0x82000200);
      const Outcome m = Model(s, true);
      const Outcome r = RunEmitted(real, s);
      const Outcome o = RunEmitted(old, s);
      Expect(m.path == kRestore && m.restored == 0 && m.depth == 1, "match at 1: " + Describe(m));
      Expect(Same(r, m) && Same(o, m), "match at stackpoint 1: real " + Describe(r) + ", old " +
                                           Describe(o) + enc);
    }
    // c8f8e7bad's case: every stackpoint below r1, the helper's debug break.
    {
      State s = SharedStackCase(0x82000200);
      s.r1 = 0x70002000;
      const Outcome r = RunEmitted(real, s);
      Expect(r.path == kUnderflow && Model(s, true).path == kUnderflow,
             "every stackpoint below r1 ends in the helper's debug break" + enc);
    }

    int compared = 0, old_out_of_bounds = 0, old_compared = 0, restores = 0, skips = 0;
    for (int n = 0; n < 100000; ++n) {
      const State s = RandomState();
      const Outcome m = Model(s, true);
      const Outcome m_old = Model(s, false);
      const Outcome r = RunEmitted(real, s);
      ++compared;
      if (!Same(r, m)) {
        Expect(false, "random state " + Describe(s) + ": real " + Describe(r) + ", model " +
                          Describe(m) + enc);
        if (failures > 20) return;
      }
      if (m.path == kRestore) {
        ++restores;
        Expect(m.restored >= 0 && m.restored < s.depth && m.depth >= 1 &&
                   m.depth <= static_cast<uint32_t>(s.depth),
               "a restore stays within the stackpoints: " + Describe(s));
      }
      if (m.path == kSkip) ++skips;
      if (m_old.path == kOutOfBounds) {
        ++old_out_of_bounds;
        continue;
      }
      // Wherever the old walk stayed in bounds, nothing changes.
      ++old_compared;
      Expect(Same(m_old, m), "old and new walks differ in bounds: " + Describe(s));
      const Outcome o = RunEmitted(old, s);
      if (!Same(o, m_old)) {
        Expect(false, "random state " + Describe(s) + ": old code " + Describe(o) +
                          ", old model " + Describe(m_old) + enc);
        if (failures > 20) return;
      }
    }
    std::printf("  search%s: %d random states, %d restores, %d skips; the old walk read below "
                "stackpoint 0 in %d, matched the new one in the other %d\n",
                enc.c_str(), compared, restores, skips, old_out_of_bounds, old_compared);
    Expect(old_out_of_bounds > 100 && restores > 1000 && skips > 1000,
           "the random states reach every path" + enc);
  }
}

// The decision ResolveLongjmp made before fix 221.
bool OldHasFrameToRestore(const Stackpoint* sps, uint32_t depth, uint32_t pending_pops,
                          uint32_t r1) {
  if (depth <= pending_pops) return false;
  uint32_t index = depth - pending_pops - 1;
  uint32_t bigger = 0;
  while (index != 0xFFFFFFFF) {
    if (r1 > sps[index].guest_stack_) {
      --index;
      ++bigger;
    } else {
      break;
    }
  }
  return bigger > 1;
}

void PartB() {
  Harness real(true, false);
  int yes = 0, declined = 0, same = 0;
  for (int n = 0; n < 100000; ++n) {
    State s = RandomState();
    const uint32_t depth = static_cast<uint32_t>(s.depth);
    const uint32_t pops = Next() % 3;
    const bool now = LongjmpHasFrameToRestore(s.sps, depth, pops, s.r1);
    const bool before = OldHasFrameToRestore(s.sps, depth, pops, s.r1);
    bool all_below = depth > pops;
    for (uint32_t i = 0; i + pops < depth; ++i) all_below = all_below && s.sps[i].guest_stack_ < s.r1;
    Expect(now == (before && !all_below), "decision differs beyond the guard: " + Describe(s));
    if (depth <= pops) {
      Expect(!now, "no stackpoints left after the pending pops");
      continue;
    }
    // The helper at the target runs after the branch popped |pops| stackpoints.
    s.depth = static_cast<int>(depth - pops);
    const Outcome r = RunEmitted(real, s);
    if (now) {
      ++yes;
      Expect(r.path == kRestore, "a resolve the guard lets through restores a frame: " +
                                     Describe(s) + " -> " + Describe(r));
    } else if (before) {
      ++declined;
      Expect(r.path == kUnderflow, "a resolve the guard declines would hit the debug break: " +
                                       Describe(s) + " -> " + Describe(r));
    } else {
      ++same;
    }
    if (failures > 20) return;
  }
  std::printf("  ResolveLongjmp: %d resolves kept, %d declined by the guard (the old code went to "
              "the debug break), %d declined as before\n",
              yes, declined, same);
  Expect(yes > 1000 && declined > 100 && same > 1000, "the random states reach every decision");

  // Hand-made: depth 3, every frame below r1.
  Stackpoint sps[3] = {{HostStackOf(0), 0x7000, 0}, {HostStackOf(1), 0x6F00, 0},
                       {HostStackOf(2), 0x6E00, 0}};
  Expect(OldHasFrameToRestore(sps, 3, 0, 0x8000), "the old decision resolved with all below r1");
  Expect(!LongjmpHasFrameToRestore(sps, 3, 0, 0x8000), "fix 221 declines with all below r1");
  Expect(LongjmpHasFrameToRestore(sps, 3, 0, 0x7000), "two frames above r1's frame resolve");
  Expect(!LongjmpHasFrameToRestore(sps, 3, 0, 0x6F00), "one frame above r1's frame does not");
  Expect(!LongjmpHasFrameToRestore(sps, 3, 1, 0x7000), "a pending pop leaves one frame");
  Expect(!LongjmpHasFrameToRestore(sps, 3, 3, 0x7000), "every stackpoint pending pop");
  Stackpoint high[3] = {{HostStackOf(0), 0x9F000000, 0}, {HostStackOf(1), 0x7F000000, 0},
                        {HostStackOf(2), 0x7E000000, 0}};
  Expect(LongjmpHasFrameToRestore(high, 3, 0, 0x9F000000),
         "unsigned compare: a guest stack above 0x80000000 is not below r1 0x7F...");
}

// Fake functions for LongjmpLandingInBody: the code of an instruction is 4 bytes per instruction
// after a 0x40-byte prolog, as a translated function's source map gives it.
struct FakeBase {
  virtual ~FakeBase() = default;
};
struct FakeFunction : FakeBase {
  FakeFunction(uint32_t start, uint32_t end, uintptr_t code) : start(start), end(end), code(code) {}
  uint32_t address() const { return start; }
  const uint8_t* machine_code() const { return reinterpret_cast<const uint8_t*>(code); }
  uintptr_t MapGuestAddressToMachineCode(uint32_t guest) const {
    if (guest < start || guest > end) return 0;
    return code + 0x40 + (guest - start);
  }
  uint32_t start, end;
  uintptr_t code;
};

// ResolveLongjmp's candidate loop before fix 221.
uintptr_t OldLanding(const std::vector<FakeBase*>& functions, uint32_t target) {
  for (auto* entry : functions) {
    auto* f = static_cast<FakeFunction*>(entry);
    uintptr_t host = f->MapGuestAddressToMachineCode(target);
    if (host && f->machine_code() != reinterpret_cast<const uint8_t*>(host)) return host;
  }
  return 0;
}

void PartC() {
  const uint32_t target = 0x82100000;
  FakeFunction starts_at(target, target + 0x100, 0x10000000);
  FakeFunction contains(0x820FFF00, target + 0x20, 0x20000000);
  FakeFunction elsewhere(0x82200000, 0x82200100, 0x30000000);
  using List = std::vector<FakeBase*>;
  const List only_start = {&starts_at};
  const List start_then_body = {&starts_at, &contains};
  const List body_only = {&contains};
  const List miss_then_body = {&elsewhere, &contains};

  Expect(OldLanding(only_start, target) == 0x10000040,
         "the old loop landed on the first instruction (after the prolog)");
  Expect(LongjmpLandingInBody<FakeFunction>(only_start, target) == 0,
         "a function that starts at the target is never landed in");
  Expect(OldLanding(start_then_body, target) == 0x10000040, "the old loop took the first one");
  Expect(LongjmpLandingInBody<FakeFunction>(start_then_body, target) ==
             contains.MapGuestAddressToMachineCode(target),
         "a function with the target in its body is used after skipping the one starting there");
  Expect(LongjmpLandingInBody<FakeFunction>(body_only, target) ==
             OldLanding(body_only, target),
         "a target in a body lands as before");
  Expect(LongjmpLandingInBody<FakeFunction>(miss_then_body, target) ==
             contains.MapGuestAddressToMachineCode(target),
         "a function that does not map the target is passed over");
  Expect(LongjmpLandingInBody<FakeFunction>(List{}, target) == 0, "no function, no landing");
  Expect(LongjmpLandingInBody<FakeFunction>(List{&elsewhere}, target) == 0,
         "no function maps the target");
}

std::string ReadFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    Expect(false, std::string("cannot read ") + path + " (run from the assembled tree's root)");
    return {};
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string Body(const std::string& text, const std::string& head) {
  const size_t start = text.find(head);
  if (start == std::string::npos) return {};
  const size_t end = text.find("\n}\n", start);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start + 3);
}

void PartD() {
  const std::string dir = ".deps/xenia-canary/src/xenia/cpu/backend/x64/";
  const std::string emitter = ReadFile((dir + "x64_emitter.cc").c_str());
  const std::string backend = ReadFile((dir + "x64_backend.cc").c_str());
  const std::string backend_h = ReadFile((dir + "x64_backend.h").c_str());
  const std::string include = "#include \"xenia/cpu/backend/x64/x64_longjmp_guards.h\"";
  Expect(emitter.find(include) != std::string::npos, "x64_emitter.cc includes the header");
  Expect(backend.find(include) != std::string::npos, "x64_backend.cc includes the header");

  const std::string to_site = Body(emitter, "static uint64_t ResolveLongjmpToReturnSite(");
  if (!to_site.empty()) {
    // UCL's core (docs/UCL-CORE.md): ResolveFunction finds the frame a longjmp goes back to and the
    // helper only puts the stack pointer there. The three guards, in its terms.
    const size_t walk = to_site.find("while (frame && stackpoints[frame - 1].guest_stack_ <= guest_stack) {");
    const size_t none = to_site.find("if (!frame || frame >= static_cast<uint64_t>(cvars::max_stackpoints)) {\n    return 0;", walk);
    const size_t own = to_site.find("if (guest_stack != stackpoints[resumed + 1].guest_stack_) {\n    return 0;", none);
    Expect(walk != std::string::npos && none != std::string::npos && own != std::string::npos,
           "the walk stops at stackpoint 0, and a stack pointer with no frame to restore is declined");
    const size_t start = to_site.find("if (function->address() == target_address) {\n      continue;");
    const size_t map = to_site.find("function->MapGuestAddressToMachineCode(target_address);", start);
    Expect(start != std::string::npos && map != std::string::npos,
           "never a function's first instruction");
    const size_t depth = to_site.find("backend_context->current_stackpoint_depth = resumed + 1 + pending_pops;", map);
    Expect(depth != std::string::npos && to_site.find("1U << kX64BackendLongjmpPendingBit;", depth) != std::string::npos,
           "the depth and the mark are set only for a landing that was found");
    Expect(emitter.find("return ResolveLongjmpToReturnSite(guest_context, target_address,\n"
                        "                                    pending_pops);") != std::string::npos,
           "fix 191's ResolveDynamicReturn still falls back to the same");
    const std::string sync =
        Body(backend, "void* X64HelperEmitter::EmitGuestAndHostSynchronizeStackHelper() {");
    const size_t unwind = sync.find("offsetof(X64BackendContext, unwind_host_stack)");
    const size_t pending = sync.find("btr(GetBackendFlagsPtr(), kX64BackendLongjmpPendingBit);");
    Expect(unwind != std::string::npos && pending != std::string::npos && unwind < pending &&
               sync.find("DebugBreak") == std::string::npos,
           "fix 191's unwind fast path, then the marked longjmp; anything else goes on, with no debug break");
    return;
  }
  const std::string resolve = Body(emitter, "static uint64_t ResolveLongjmp(");
  Expect(!resolve.empty(), "ResolveLongjmp is in x64_emitter.cc");
  Expect(resolve.find("LongjmpLandingInBody<X64Function>(") != std::string::npos &&
             resolve.find("FindFunctionsWithAddress(target_address)") != std::string::npos,
         "ResolveLongjmp picks the landing through LongjmpLandingInBody");
  Expect(resolve.find("LongjmpHasFrameToRestore(backend_context->stackpoints") !=
                 std::string::npos &&
             resolve.find("backend_context->current_stackpoint_depth") != std::string::npos &&
             resolve.find("pending_pops") != std::string::npos &&
             resolve.find("guest_context->r[1]") != std::string::npos,
         "ResolveLongjmp decides through LongjmpHasFrameToRestore with the live stackpoints");
  Expect(resolve.find("machine_code()") == std::string::npos &&
             resolve.find("num_frames_bigger") == std::string::npos,
         "no old candidate test or walk is left in ResolveLongjmp");
  Expect(emitter.find("ResolveLongjmp(\n              guest_context, static_cast<uint32_t>("
                      "target_address), 0)") != std::string::npos,
         "ResolveFunction still resolves return sites through ResolveLongjmp");
  Expect(emitter.find("return ResolveLongjmp(guest_context, target_address, pending_pops);") !=
             std::string::npos,
         "fix 191's ResolveDynamicReturn still falls back to ResolveLongjmp");

  const std::string helper =
      Body(backend, "void* X64HelperEmitter::EmitGuestAndHostSynchronizeStackHelper() {");
  Expect(!helper.empty(), "the stack synchronization helper is in x64_backend.cc");
  Expect(helper.find("EmitStackSyncSearch(\n      *this, GetBackendCtxPtr(offsetof("
                     "X64BackendContext, stackpoints)),\n      GetBackendCtxPtr(offsetof("
                     "X64BackendContext, current_stackpoint_depth)),\n      ptr[GetContextReg() + "
                     "offsetof(ppc::PPCContext, r[1])],\n      StackSyncSearchLayoutOf<"
                     "X64BackendStackpoint>(),\n      IsFeatureEnabled(kX64FlagsIndependentVars), "
                     "signed_underflow);") != std::string::npos,
         "the helper emits the search through the header with its real operands");
  const size_t fast = helper.find("offsetof(X64BackendContext, unwind_host_stack)");
  const size_t search = helper.find("L(search_stackpoints);");
  const size_t call = helper.find("EmitStackSyncSearch(");
  const size_t offsets = helper.find("code_offsets.tail = getSize();");
  const size_t brk = helper.find("L(signed_underflow);");
  const size_t dbg = helper.find("this->DebugBreak();");
  Expect(fast != std::string::npos && search != std::string::npos && fast < search &&
             search < call && call < offsets && offsets < brk && brk < dbg,
         "fix 191's unwind fast path, then the search, the offsets and the debug break, in order");
  Expect(backend.find("search_for_retaddr") == std::string::npos &&
             backend.find("we_good_but_increment") == std::string::npos,
         "no second copy of the walk is left in x64_backend.cc");

  const std::string sp = Body(backend_h, "struct X64BackendStackpoint {");
  const size_t a = sp.find("uint64_t host_stack_;");
  const size_t b = sp.find("unsigned guest_stack_;");
  const size_t c = sp.find("unsigned guest_return_address_;");
  Expect(a != std::string::npos && b != std::string::npos && c != std::string::npos && a < b &&
             b < c,
         "X64BackendStackpoint has the layout this check copies");
}

}  // namespace

int main() {
  std::printf("check-longjmp-resolve-guards\n");
  PartA();
  PartB();
  PartC();
  PartD();
  if (failures) {
    std::printf("check-longjmp-resolve-guards: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-longjmp-resolve-guards: ok\n");
  return 0;
}

#endif
