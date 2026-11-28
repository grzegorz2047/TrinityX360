// SPDX-License-Identifier: MIT
// Fix 200 (tools/source-1.0.2/fixes/200-jit-thunk-align.patch): Culdcept Saga (71C7E213) closed
// about 1 start in 5 on 1.0.8-work-fix184 with SIGBUS (#GP) in X64Emitter::Emit(HIRBuilder*)+0x4d,
// an aligned spill (vmovaps [rbp-0xe0]). Generated code of a new guest thread had called the
// resolve-function thunk with rsp 0 mod 16 instead of 8 mod 16 (the 8 bytes went wrong in its first
// 1-3 JIT frames), and the thunk's fixed "sub rsp, 0x108" handed that on to
// backend::x64::ResolveFunction -> Processor::ResolveFunction -> ... -> Emit. Now the System V
// resolve-function and guest-to-host thunks keep an rbp frame and align rsp themselves
// (x64_thunk_frame.h: push rbp; mov rbp, rsp; and rsp, -16; sub rsp, 256 ... mov rsp, rbp; pop rbp),
// and their .eh_frame says CFA = rbp + 16 in the body.
// The check has three parts:
//  (a) the header's prolog and epilog, emitted with Xbyak into executable memory around a copy of
//      each thunk's body (the volatile saves at the StackLayout::Thunk offsets, the argument moves,
//      the call, the loads, then ret or jmp rax), entered with rsp 8 mod 16 (as System V wants) and
//      0 mod 16 (Culdcept's case): the fake host function is entered with rsp 8 mod 16 both ways
//      and does an aligned SSE store (movaps) to a 16-byte local, so a misaligned entry faults; a
//      C++ host function (sysv_abi) stores to an alignas(16) local with movaps; rax comes back
//      unchanged, rsp, rbp and rbx as they were, the volatile registers as they were before the
//      call, the arguments where System V wants them; the resolve thunk's jmp rax lands with rsp
//      exactly as at its entry (a longjmp landing sees the same rsp as before the fix). The old
//      thunks (sub/add rsp, 0x108) hand a misaligned entry on (the host function sees 0 mod 16);
//  (b) the header's DWARF call frame instructions, run through a small CFA interpreter at each
//      prolog/epilog step for both entry alignments: the CFA is the entry rsp + 8 everywhere and
//      rbp is found where "push rbp" put it; the unwind record still fits the code cache's 96 bytes;
//  (c) the assembled tree: both System V thunks in x64_backend.cc use the helper (and no fixed
//      sub/add of rsp is left in them), the host-to-guest thunk is unchanged, the thunks hand the
//      frame offsets to the code cache, x64_code_cache_posix.cc writes the rbp frame's CFI for them,
//      EmitFunctionInfo has the fields, the JIT never allocates rbp, StackLayout::Thunk is still
//      256 bytes in the layout copied here.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(__x86_64__) && !defined(_M_X64)
int main() {
  std::printf("skip check-jit-thunk-align (not an x86-64 host)\n");
  return 0;
}
#elif !__has_include("xenia/cpu/backend/x64/x64_thunk_frame.h")
int main() {
  std::printf("skip check-jit-thunk-align (fix 200 left out of this tree)\n");
  return 0;
}
#else

#define XBYAK_NO_OP_NAMES
#include "xenia/cpu/backend/x64/x64_thunk_frame.h"

#if !defined(_WIN32)
#include <signal.h>
#include <unistd.h>
#endif

using xe::cpu::backend::x64::AlignedThunkAreaSize;
using xe::cpu::backend::x64::AlignedThunkFrame;
using xe::cpu::backend::x64::EmitAlignedThunkEpilog;
using xe::cpu::backend::x64::EmitAlignedThunkProlog;
using xe::cpu::backend::x64::kAlignedThunkFrameCfiMax;
using xe::cpu::backend::x64::WriteAlignedThunkFrameCfi;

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

// StackLayout::Thunk (x64_stack_layout.h): uint64_t arg_temp[3]; uint64_t r[9]; vec128_t xmm[10].
constexpr int kThunkR = 0x18;     // offsetof(Thunk, r[0])
constexpr int kThunkXmm = 0x60;   // offsetof(Thunk, xmm[0])
constexpr size_t kThunkSize = 256;  // sizeof(Thunk)
constexpr size_t kOldThunkStackSize = kThunkSize + 8;  // THUNK_STACK_SIZE, 0x108

const char* g_case = "";

#if !defined(_WIN32)
void OnFault(int sig) {
  char text[256];
  const int n = std::snprintf(text, sizeof(text),
                              "FAIL: signal %d in case '%s' (an aligned store at a misaligned rsp)\n",
                              sig, g_case);
  if (n > 0) {
    ssize_t ignored = write(1, text, static_cast<size_t>(n));
    (void)ignored;
  }
  _exit(1);
}
#endif

// ---- (a) the thunks, run --------------------------------------------------------------------

constexpr uint64_t kContext = 0x00C0DE0000000100ull;  // rsi: the guest context (never read)
constexpr uint64_t kMembase = 0x00C0DE0000000200ull;  // rdi
constexpr uint64_t kRbp = 0x0BADBEEF0000B0B0ull;
constexpr uint64_t kRbx = 0x0000000082001234ull;      // the resolve thunk's target PPC address
constexpr uint64_t kArg0 = 0x1111111111111111ull, kArg1 = 0x2222222222222222ull,
                   kArg2 = 0x3333333333333333ull;
constexpr uint64_t kR10 = 0xAAAA00000000A010ull, kR11 = 0xAAAA00000000A011ull;
constexpr uint64_t kRcxResolve = 0xCCCC0000000000C1ull, kRdxResolve = 0xCCCC0000000000D1ull;
constexpr uint64_t kResult = 0x5E5E5E5E00000200ull;   // rax from the host function
constexpr uint64_t kLanded = 0x1A1A1A1A00000200ull;   // rax from the resolve thunk's landing
constexpr uint64_t kJunk = 0xDEADDEADDEADDEADull;

// What the generated code writes, kept inside the code buffer (rip-relative stores).
struct Data {
  uint64_t saved_rsp;
  uint64_t pre_call_rsp;   // rsp before the driver's call of the thunk
  uint64_t post_call_rsp;  // rsp after it returned
  uint64_t target_rsp;     // rsp at the host function's entry
  uint64_t landing_rsp;    // rsp where the resolve thunk's jmp rax landed
  uint64_t result;         // rax after the thunk
  uint64_t rcx_in;         // rcx going in (the guest-to-host thunk's function)
  uint64_t args[4];        // rdi, rsi, rdx, rcx at the host function's entry
  uint64_t after[10];      // rbp rbx rcx rdx rsi rdi r8 r9 r10 r11 after the thunk
  alignas(16) uint8_t xmm_in[5][16];
  alignas(16) uint8_t xmm_after[5][16];
  alignas(16) uint8_t xmm_saved[10][16];  // the caller's xmm6-xmm15 (Windows hosts)
};

enum class Kind { kGuestToHost, kResolve };
enum class Target { kStrict, kProbe, kCpp };

uint64_t g_cpp_args[4];
uint64_t g_cpp_local_address;

// A host function as clang compiles it: its frame layout assumes rsp was 8 mod 16 at entry.
extern "C" __attribute__((sysv_abi, noinline)) uint64_t CppHostFunction(uint64_t context,
                                                                       uint64_t arg0,
                                                                       uint64_t arg1,
                                                                       uint64_t arg2) {
  alignas(16) float local[4];
  __asm__ volatile(
      "xorps %%xmm0, %%xmm0\n\t"
      "movaps %%xmm0, %0"
      : "=m"(local)
      :
      : "xmm0");
  g_cpp_local_address = reinterpret_cast<uintptr_t>(&local[0]);
  g_cpp_args[0] = context;
  g_cpp_args[1] = arg0;
  g_cpp_args[2] = arg1;
  g_cpp_args[3] = arg2;
  return kResult;
}

struct Run {
  Data data;
  AlignedThunkFrame frame;
  size_t thunk_size = 0;
  std::vector<uint8_t> thunk_bytes;
  size_t epilog_start = 0;
};

class Harness : public Xbyak::CodeGenerator {
 public:
  Harness() : Xbyak::CodeGenerator(16384) {}

  Xbyak::Address D(size_t offset) { return ptr[rip + data_ + static_cast<int>(offset)]; }

  // The thunk exactly as x64_backend.cc's System V branches emit it, with or without fix 200.
  void EmitThunk(Kind kind, bool fixed, Run& run) {
    const size_t start = getSize();
    if (fixed) {
      EmitAlignedThunkProlog(*this, AlignedThunkAreaSize(kThunkSize), run.frame);
    } else {
      sub(rsp, static_cast<uint32_t>(kOldThunkStackSize));
    }
    // EmitSaveVolatileRegs (XE_PLATFORM_LINUX): r[1..8] = rcx rdx rsi rdi r8 r9 r10 r11.
    const Xbyak::Reg64 regs[8] = {rcx, rdx, rsi, rdi, r8, r9, r10, r11};
    for (int i = 0; i < 8; ++i) mov(qword[rsp + kThunkR + 8 * (i + 1)], regs[i]);
    const Xbyak::Xmm xmms[5] = {xmm1, xmm2, xmm3, xmm4, xmm5};
    for (int i = 0; i < 5; ++i) movups(ptr[rsp + kThunkXmm + 16 * (i + 1)], xmms[i]);
    if (kind == Kind::kGuestToHost) {
      mov(rax, rcx);  // function
      mov(rdi, rsi);  // context
      mov(rsi, rdx);  // arg0
      mov(rdx, r8);   // arg1
      mov(rcx, r9);   // arg2
      call(rax);
    } else {
      mov(rdi, rsi);  // context
      mov(rsi, rbx);  // target PPC address
      mov(rax, resolve_);
      call(rax);
    }
    for (int i = 0; i < 8; ++i) mov(regs[i], qword[rsp + kThunkR + 8 * (i + 1)]);
    for (int i = 0; i < 5; ++i) movups(xmms[i], ptr[rsp + kThunkXmm + 16 * (i + 1)]);
    run.epilog_start = getSize() - start;
    if (fixed) {
      EmitAlignedThunkEpilog(*this, run.frame);
    } else {
      add(rsp, static_cast<uint32_t>(kOldThunkStackSize));
    }
    if (kind == Kind::kGuestToHost) {
      ret();
    } else {
      jmp(rax);
    }
    run.thunk_size = getSize() - start;
    run.thunk_bytes.assign(getCode() + start, getCode() + getSize());
    if (fixed) {
      // The real thunks start at offset 0 of their emitter (assert_zero(code_offsets.prolog));
      // this one follows the driver, so make the offsets relative to its start.
      run.frame.push_end -= start;
      run.frame.set_end -= start;
      run.frame.alloc_end -= start;
      run.frame.pop_end -= start;
    }
  }

  // A System V host function: records rsp and its arguments, an aligned store when strict,
  // then clobbers every volatile register.
  void EmitHostFunction(bool strict, bool returns_landing) {
    mov(D(offsetof(Data, target_rsp)), rsp);
    mov(D(offsetof(Data, args) + 0), rdi);
    mov(D(offsetof(Data, args) + 8), rsi);
    mov(D(offsetof(Data, args) + 16), rdx);
    mov(D(offsetof(Data, args) + 24), rcx);
    if (strict) {
      sub(rsp, 24);  // 16-aligned when the entry was 8 mod 16
      xorps(xmm0, xmm0);
      movaps(ptr[rsp], xmm0);  // #GP (SIGSEGV/SIGBUS) when it is not
      add(rsp, 24);
    }
    const Xbyak::Reg64 clobber[8] = {rcx, rdx, rsi, rdi, r8, r9, r10, r11};
    for (auto& r : clobber) mov(r, kJunk);
    pcmpeqd(xmm1, xmm1);
    pcmpeqd(xmm2, xmm2);
    pcmpeqd(xmm3, xmm3);
    pcmpeqd(xmm4, xmm4);
    pcmpeqd(xmm5, xmm5);
    if (returns_landing) {
      lea(rax, ptr[rip + landing_]);
    } else {
      mov(rax, kResult);
    }
    ret();
  }

  void Build(Kind kind, bool fixed, Target target, unsigned misalign, Run& run) {
    Xbyak::Label driver, thunk, host;
    // Driver: callable from C++ with any calling convention (no arguments, saves every
    // callee-saved register of System V and Windows), sets rsp to 8 or 0 mod 16 at the thunk's
    // entry, fills the registers, calls the thunk and records what came back.
    L(driver);
    const Xbyak::Reg64 saved[8] = {rbx, rbp, rsi, rdi, r12, r13, r14, r15};
    for (auto& r : saved) push(r);
    for (int i = 0; i < 10; ++i) {
      movups(D(offsetof(Data, xmm_saved) + 16 * i), Xbyak::Xmm(6 + i));
    }
    mov(D(offsetof(Data, saved_rsp)), rsp);
    and_(rsp, ~static_cast<uint32_t>(15));
    if (misalign) sub(rsp, misalign);  // the call's push makes the entry 8 (0) or 0 (8) mod 16
    mov(rbp, kRbp);
    mov(rbx, kRbx);
    mov(rsi, kContext);
    mov(rdi, kMembase);
    if (kind == Kind::kGuestToHost) {
      if (target == Target::kCpp) {
        mov(rcx, reinterpret_cast<uint64_t>(&CppHostFunction));
      } else {
        lea(rcx, ptr[rip + host]);
      }
      mov(rdx, kArg0);
      mov(r8, kArg1);
      mov(r9, kArg2);
    } else {
      mov(rcx, kRcxResolve);
      mov(rdx, kRdxResolve);
      mov(r8, kArg1);
      mov(r9, kArg2);
    }
    mov(r10, kR10);
    mov(r11, kR11);
    mov(D(offsetof(Data, rcx_in)), rcx);
    for (int i = 0; i < 5; ++i) movups(Xbyak::Xmm(1 + i), D(offsetof(Data, xmm_in) + 16 * i));
    mov(D(offsetof(Data, pre_call_rsp)), rsp);
    call(thunk);
    mov(D(offsetof(Data, post_call_rsp)), rsp);
    mov(D(offsetof(Data, result)), rax);
    const Xbyak::Reg64 after[10] = {rbp, rbx, rcx, rdx, rsi, rdi, r8, r9, r10, r11};
    for (int i = 0; i < 10; ++i) mov(D(offsetof(Data, after) + 8 * i), after[i]);
    for (int i = 0; i < 5; ++i) movups(D(offsetof(Data, xmm_after) + 16 * i), Xbyak::Xmm(1 + i));
    mov(rsp, D(offsetof(Data, saved_rsp)));
    for (int i = 0; i < 10; ++i) {
      movups(Xbyak::Xmm(6 + i), D(offsetof(Data, xmm_saved) + 16 * i));
    }
    for (int i = 7; i >= 0; --i) pop(saved[i]);
    ret();

    align(16);
    L(thunk);
    EmitThunk(kind, fixed, run);

    align(16);
    L(host);
    if (kind == Kind::kResolve) L(resolve_);
    EmitHostFunction(target == Target::kStrict, kind == Kind::kResolve);

    // The resolve thunk's jmp rax lands here, with the driver's return address on top.
    align(16);
    L(landing_);
    mov(D(offsetof(Data, landing_rsp)), rsp);
    mov(rax, kLanded);
    ret();

    align(16);
    L(data_);
    for (size_t i = 0; i < sizeof(Data); ++i) db(0);
    ready();

    Data* data = reinterpret_cast<Data*>(const_cast<uint8_t*>(data_.getAddress()));
    for (int i = 0; i < 5; ++i) {
      for (int b = 0; b < 16; ++b) data->xmm_in[i][b] = static_cast<uint8_t>(0x10 * (i + 1) + b);
    }
    reinterpret_cast<void (*)()>(const_cast<uint8_t*>(driver.getAddress()))();
    run.data = *data;
  }

 private:
  Xbyak::Label data_, resolve_, landing_;
};

std::string CaseName(Kind kind, bool fixed, Target target, unsigned misalign) {
  std::string name = kind == Kind::kGuestToHost ? "guest-to-host" : "resolve";
  name += fixed ? " (fix 200)" : " (old)";
  name += target == Target::kCpp ? ", C++ host function" : target == Target::kStrict ? ", movaps" : ", probe";
  name += misalign ? ", entered with rsp 0 mod 16" : ", entered with rsp 8 mod 16";
  return name;
}

Run RunCase(Kind kind, bool fixed, Target target, unsigned misalign) {
  const std::string name = CaseName(kind, fixed, target, misalign);
  g_case = name.c_str();
  Run run;
  Harness harness;
  harness.Build(kind, fixed, target, misalign, run);
  g_case = "";
  return run;
}

void CheckThunkRuns() {
  for (Kind kind : {Kind::kGuestToHost, Kind::kResolve}) {
    for (unsigned misalign : {0u, 8u}) {
      std::vector<Target> targets = {Target::kStrict};
      if (kind == Kind::kGuestToHost) targets.push_back(Target::kCpp);
      for (Target target : targets) {
        const std::string name = CaseName(kind, true, target, misalign);
        std::memset(g_cpp_args, 0, sizeof(g_cpp_args));
        g_cpp_local_address = 1;
        const Run run = RunCase(kind, true, target, misalign);
        const Data& d = run.data;
        const uint64_t entry = d.pre_call_rsp - 8;  // rsp at the thunk's first instruction
        Expect((entry & 15) == (misalign ? 0u : 8u), name + ": the driver entered as intended");
        if (target == Target::kCpp) {
          Expect((g_cpp_local_address & 15) == 0, name + ": the C++ local is 16-aligned");
          Expect(g_cpp_args[0] == kContext && g_cpp_args[1] == kArg0 && g_cpp_args[2] == kArg1 &&
                     g_cpp_args[3] == kArg2,
                 name + ": System V arguments (context, arg0, arg1, arg2)");
        } else {
          Expect((d.target_rsp & 15) == 8,
                 name + ": host function entered with rsp 8 mod 16, got " + Hex(d.target_rsp & 15));
          if (kind == Kind::kGuestToHost) {
            Expect(d.args[0] == kContext && d.args[1] == kArg0 && d.args[2] == kArg1 &&
                       d.args[3] == kArg2,
                   name + ": System V arguments (rdi context, rsi arg0, rdx arg1, rcx arg2)");
          } else {
            Expect(d.args[0] == kContext && d.args[1] == kRbx,
                   name + ": ResolveFunction's arguments (rdi context, rsi target address)");
          }
        }
        if (kind == Kind::kGuestToHost) {
          Expect(d.result == kResult, name + ": rax is the host function's result");
        } else {
          Expect(d.result == kLanded, name + ": jmp rax went to the address the resolver gave");
          Expect(d.landing_rsp == entry,
                 name + ": the landing sees rsp exactly as at the thunk's entry (" +
                     Hex(d.landing_rsp) + " vs " + Hex(entry) + ")");
        }
        Expect(d.post_call_rsp == d.pre_call_rsp, name + ": rsp given back");
        Expect(d.after[0] == kRbp, name + ": rbp given back");
        Expect(d.after[1] == kRbx, name + ": rbx untouched");
        Expect(d.after[2] == d.rcx_in &&
                   d.rcx_in == (kind == Kind::kGuestToHost ? d.rcx_in : kRcxResolve) &&
                   d.rcx_in != 0,
               name + ": rcx restored");
        Expect(d.after[3] == (kind == Kind::kGuestToHost ? kArg0 : kRdxResolve),
               name + ": rdx restored");
        Expect(d.after[4] == kContext, name + ": rsi (the context) restored");
        Expect(d.after[5] == kMembase, name + ": rdi (membase) restored");
        Expect(d.after[6] == kArg1 && d.after[7] == kArg2, name + ": r8 and r9 restored");
        Expect(d.after[8] == kR10 && d.after[9] == kR11, name + ": r10 and r11 restored");
        Expect(std::memcmp(d.xmm_in, d.xmm_after, sizeof(d.xmm_in)) == 0,
               name + ": xmm1-xmm5 restored");
      }
    }
  }
  // The old thunks hand a misaligned entry on: the probe sees 0 mod 16 (what killed Culdcept).
  for (Kind kind : {Kind::kGuestToHost, Kind::kResolve}) {
    const Run aligned = RunCase(kind, false, Target::kProbe, 0);
    const Run misaligned = RunCase(kind, false, Target::kProbe, 8);
    Expect((aligned.data.target_rsp & 15) == 8,
           CaseName(kind, false, Target::kProbe, 0) + ": host function entered aligned");
    Expect((misaligned.data.target_rsp & 15) == 0,
           CaseName(kind, false, Target::kProbe, 8) +
               ": the old thunk passes the misalignment on (the check would catch it)");
  }
}

// The emitted prolog and epilog bytes, and the frame offsets.
void CheckEncoding() {
  const Run run = RunCase(Kind::kResolve, true, Target::kStrict, 0);
  const std::vector<uint8_t>& b = run.thunk_bytes;
  const uint8_t prolog[] = {0x55,                                       // push rbp
                            0x48, 0x89, 0xE5,                           // mov rbp, rsp
                            0x48, 0x83, 0xE4, 0xF0,                     // and rsp, -16
                            0x48, 0x81, 0xEC, 0x00, 0x01, 0x00, 0x00};  // sub rsp, 0x100
  Expect(b.size() > sizeof(prolog) && std::memcmp(b.data(), prolog, sizeof(prolog)) == 0,
         "prolog is push rbp; mov rbp,rsp; and rsp,-16; sub rsp,0x100");
  Expect(run.frame.push_end == 1 && run.frame.set_end == 4 && run.frame.alloc_end == 15,
         "frame offsets 1, 4, 15");
  const uint8_t epilog[] = {0x48, 0x89, 0xEC, 0x5D};  // mov rsp, rbp; pop rbp
  Expect(run.frame.pop_end == run.epilog_start + 4 && run.frame.pop_end + 2 == run.thunk_size &&
             std::memcmp(b.data() + run.epilog_start, epilog, sizeof(epilog)) == 0 &&
             b[run.frame.pop_end] == 0xFF && b[run.frame.pop_end + 1] == 0xE0,
         "epilog is mov rsp,rbp; pop rbp, then jmp rax");
  Expect(AlignedThunkAreaSize(256) == 256 && AlignedThunkAreaSize(264) == 272 &&
             AlignedThunkAreaSize(1) == 16 && AlignedThunkAreaSize(0) == 0,
         "area rounded up to 16");
}

// ---- (b) the call frame instructions --------------------------------------------------------

struct CfaRow {
  size_t loc;
  int cfa_reg;      // 7 rsp, 6 rbp
  int64_t cfa_off;
  bool rbp_saved;
  int64_t rbp_off;  // rbp saved at CFA + rbp_off
};

uint64_t Uleb(const uint8_t*& p) {
  uint64_t v = 0;
  int shift = 0;
  uint8_t byte;
  do {
    byte = *p++;
    v |= uint64_t(byte & 0x7F) << shift;
    shift += 7;
  } while (byte & 0x80);
  return v;
}

// Runs the instructions after the CIE's (CFA = rsp + 8; data alignment -8). Returns the rows.
std::vector<CfaRow> Interpret(const uint8_t* p, size_t n, bool& ok) {
  ok = true;
  std::vector<CfaRow> rows;
  CfaRow row{0, 7, 8, false, 0};
  const uint8_t* end = p + n;
  while (p < end) {
    const uint8_t op = *p++;
    auto advance = [&](size_t delta) {
      rows.push_back(row);
      row.loc += delta;
    };
    if ((op & 0xC0) == 0x40) {
      advance(op & 0x3F);
    } else if ((op & 0xC0) == 0x80) {
      if ((op & 0x3F) != 6) ok = false;
      row.rbp_saved = true;
      row.rbp_off = -8 * int64_t(Uleb(p));
    } else if ((op & 0xC0) == 0xC0) {
      if ((op & 0x3F) != 6) ok = false;
      row.rbp_saved = false;
    } else if (op == 0x02) {
      advance(*p++);
    } else if (op == 0x03) {
      const size_t delta = size_t(p[0]) | (size_t(p[1]) << 8);
      p += 2;
      advance(delta);
    } else if (op == 0x0e) {
      row.cfa_off = int64_t(Uleb(p));
    } else if (op == 0x0d) {
      row.cfa_reg = int(Uleb(p));
    } else if (op == 0x0c) {
      row.cfa_reg = int(Uleb(p));
      row.cfa_off = int64_t(Uleb(p));
    } else {
      ok = false;
      break;
    }
  }
  rows.push_back(row);
  return rows;
}

CfaRow RowAt(const std::vector<CfaRow>& rows, size_t pc) {
  CfaRow found = rows.front();
  for (const CfaRow& r : rows) {
    if (r.loc <= pc) found = r;
  }
  return found;
}

void CheckCfi() {
  const Run run = RunCase(Kind::kGuestToHost, true, Target::kStrict, 0);
  const AlignedThunkFrame& f = run.frame;
  uint8_t cfi[64];
  std::memset(cfi, 0xEE, sizeof(cfi));
  const size_t n = WriteAlignedThunkFrameCfi(cfi, f);
  Expect(n > 0 && n <= kAlignedThunkFrameCfiMax, "CFI length within kAlignedThunkFrameCfiMax");
  bool ok = false;
  const std::vector<CfaRow> rows = Interpret(cfi, n, ok);
  Expect(ok, "CFI uses only advance, def_cfa(_offset/_register), offset/restore rbp");

  // The CIE (x64_code_cache_posix.cc): 18 bytes padded to 24, plus its length; the FDE: CIE
  // pointer, pc begin, pc range and the augmentation length (13) plus the CFI, padded to 8, plus
  // its length; the terminator. kMaxUnwindInfoSize is 96.
  const size_t fde = (13 + kAlignedThunkFrameCfiMax + 7) / 8 * 8;
  Expect(4 + 24 + 4 + fde + 4 <= 96, "the unwind record fits the code cache's 96 bytes");

  for (uint64_t entry : {0x7FFF00001008ull, 0x7FFF00001000ull}) {
    const uint64_t rbp0 = 0x4242424242424242ull;
    struct Point {
      size_t pc;
      uint64_t rsp, rbp;
      const char* what;
    };
    const uint64_t after_and = (entry - 8) & ~uint64_t(15);
    const std::vector<Point> points = {
        {0, entry, rbp0, "entry"},
        {f.push_end, entry - 8, rbp0, "after push rbp"},
        {f.set_end, entry - 8, entry - 8, "after mov rbp,rsp"},
        {f.set_end + 4, after_and, entry - 8, "after and rsp,-16"},
        {f.alloc_end, after_and - 256, entry - 8, "after sub rsp (body)"},
        {run.epilog_start, after_and - 256, entry - 8, "epilog start"},
        {run.epilog_start + 3, entry - 8, entry - 8, "after mov rsp,rbp"},
        {f.pop_end, entry, rbp0, "after pop rbp (ret)"},
    };
    for (const Point& pt : points) {
      const CfaRow r = RowAt(rows, pt.pc);
      const uint64_t base = r.cfa_reg == 7 ? pt.rsp : r.cfa_reg == 6 ? pt.rbp : 0;
      const uint64_t cfa = base + uint64_t(r.cfa_off);
      const std::string where = std::string(pt.what) + " with entry rsp " + Hex(entry & 15) +
                                " mod 16";
      Expect(cfa == entry + 8, where + ": CFA is the entry rsp + 8 (got " + Hex(cfa) + ")");
      if (r.rbp_saved) {
        Expect(cfa + uint64_t(r.rbp_off) == entry - 8, where + ": rbp found where push put it");
      } else {
        Expect(pt.rbp == rbp0, where + ": rbp unsaved only while it holds the caller's value");
      }
    }
  }

  // Larger offsets take advance_loc1 and advance_loc2.
  AlignedThunkFrame big;
  big.push_end = 1;
  big.set_end = 4;
  big.alloc_end = 15;
  big.pop_end = 4 + 300;
  const size_t n2 = WriteAlignedThunkFrameCfi(cfi, big);
  bool ok2 = false;
  const std::vector<CfaRow> rows2 = Interpret(cfi, n2, ok2);
  Expect(ok2 && n2 <= kAlignedThunkFrameCfiMax, "a 300-byte body: CFI parsed and within the max");
  Expect(RowAt(rows2, 303).cfa_reg == 6 && RowAt(rows2, 304).cfa_reg == 7 &&
             RowAt(rows2, 304).cfa_off == 8,
         "a 300-byte body: rbp + 16 up to the pop, rsp + 8 after it");
  big.pop_end = 4 + 100;
  const size_t n3 = WriteAlignedThunkFrameCfi(cfi, big);
  const std::vector<CfaRow> rows3 = Interpret(cfi, n3, ok2);
  Expect(ok2 && RowAt(rows3, 103).cfa_reg == 6 && RowAt(rows3, 104).cfa_reg == 7,
         "a 100-byte body: rbp + 16 up to the pop, rsp + 8 after it");
}

// ---- (c) the assembled tree -----------------------------------------------------------------

std::string Read(const char* path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return {};
  const size_t b = text.find(to, a + from.size());
  return text.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

bool Has(const std::string& text, const std::string& what) {
  return text.find(what) != std::string::npos;
}

// The System V branch (#else ... #endif) of a thunk emitter, and the function's tail after it.
void SplitSysV(const std::string& fn, std::string& sysv, std::string& tail) {
  const size_t e = fn.find("\n#else");
  const size_t end = fn.find("\n#endif", e == std::string::npos ? 0 : e);
  if (e == std::string::npos || end == std::string::npos) {
    sysv.clear();
    tail.clear();
    return;
  }
  sysv = fn.substr(e, end - e);
  tail = fn.substr(end);
}

void CheckTree() {
  const std::string src = Read(".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_backend.cc");
  if (src.empty()) {
    std::printf("note: no assembled tree here, tree checks skipped\n");
    return;
  }
  Expect(Has(src, "#include \"xenia/cpu/backend/x64/x64_thunk_frame.h\""),
         "x64_backend.cc includes x64_thunk_frame.h");
  const std::string h2g = Between(src, "HostToGuestThunk X64HelperEmitter::EmitHostToGuestThunk()",
                                  "GuestToHostThunk X64HelperEmitter::EmitGuestToHostThunk()");
  const std::string g2h = Between(src, "GuestToHostThunk X64HelperEmitter::EmitGuestToHostThunk()",
                                  "ResolveFunctionThunk X64HelperEmitter::EmitResolveFunctionThunk()");
  const std::string res =
      Between(src, "ResolveFunctionThunk X64HelperEmitter::EmitResolveFunctionThunk()",
              "void* X64HelperEmitter::EmitGuestAndHostSynchronizeStackHelper()");
  Expect(!h2g.empty() && !g2h.empty() && !res.empty(), "the three thunk emitters found");

  struct Thunk {
    const char* name;
    const std::string* fn;
    const char* finish;
  } thunks[] = {{"guest-to-host", &g2h, "EmitAlignedThunkEpilog(*this, frame);\n  ret();"},
                {"resolve-function", &res, "EmitAlignedThunkEpilog(*this, frame);\n  jmp(rax);"}};
  for (const Thunk& t : thunks) {
    std::string sysv, tail;
    SplitSysV(*t.fn, sysv, tail);
    const std::string n = t.name;
    Expect(!sysv.empty(), n + ": System V branch found");
    Expect(Has(sysv, "AlignedThunkAreaSize(sizeof(StackLayout::Thunk))"),
           n + ": area is sizeof(StackLayout::Thunk) rounded to 16");
    Expect(Has(sysv, "EmitAlignedThunkProlog(*this, stack_size, frame);"), n + ": uses the prolog");
    Expect(Has(sysv, t.finish), n + ": the epilog, then finishes as before");
    Expect(!Has(sysv, "sub(rsp, stack_size)") && !Has(sysv, "add(rsp, stack_size)") &&
               !Has(sysv, "THUNK_STACK_SIZE"),
           n + ": no fixed sub/add of rsp left");
    const size_t prolog = sysv.find("EmitAlignedThunkProlog");
    const size_t save = sysv.find("EmitSaveVolatileRegs();");
    const size_t call = sysv.find("call(rax);");
    const size_t load = sysv.find("EmitLoadVolatileRegs();");
    const size_t epilog = sysv.find("EmitAlignedThunkEpilog");
    Expect(prolog < save && save < call && call < load && load < epilog &&
               epilog != std::string::npos,
           n + ": prolog, saves, call, loads, epilog in that order");
    Expect(Has(sysv, "Fix 200"), n + ": the fix 200 comment");
    Expect(Has(tail, "func_info.frame_push_end = frame.push_end;") &&
               Has(tail, "func_info.frame_set_end = frame.set_end;") &&
               Has(tail, "func_info.frame_pop_end = frame.pop_end;"),
           n + ": frame offsets handed to the code cache");
  }
  std::string h2g_sysv, h2g_tail;
  SplitSysV(h2g, h2g_sysv, h2g_tail);
  Expect(Has(h2g_sysv, "sub(rsp, stack_size);") && Has(h2g_sysv, "add(rsp, stack_size);") &&
             !Has(h2g, "EmitAlignedThunk"),
         "host-to-guest thunk unchanged (entered aligned from C++)");

  // The volatile saves are rsp-relative inside the 256-byte area.
  const std::string saves = Between(src, "void X64HelperEmitter::EmitSaveVolatileRegs()",
                                    "void X64HelperEmitter::EmitLoadVolatileRegs()");
  Expect(Has(saves, "mov(qword[rsp + offsetof(StackLayout::Thunk, r[1])], rcx);") &&
             Has(saves, "vmovups(qword[rsp + offsetof(StackLayout::Thunk, xmm[5])], xmm5);"),
         "EmitSaveVolatileRegs stores relative to rsp");

  const std::string layout = Read(".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_stack_layout.h");
  Expect(Has(layout, "uint64_t arg_temp[3];\n    uint64_t r[9];\n    vec128_t xmm[10];"),
         "StackLayout::Thunk is arg_temp[3], r[9], xmm[10] (256 bytes) as copied here");

  const std::string cache =
      Read(".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_code_cache_posix.cc");
  const size_t frame_branch = cache.find("if (func_info.frame_push_end) {");
  const size_t old_branch = cache.find("} else if (func_info.stack_size > 0) {");
  Expect(frame_branch != std::string::npos && old_branch != std::string::npos &&
             frame_branch < old_branch,
         "x64_code_cache_posix.cc: the rbp frame's branch before the stack_size one");
  Expect(Has(cache, "p += WriteAlignedThunkFrameCfi(p, frame);"),
         "x64_code_cache_posix.cc writes the header's CFI");
  Expect(Has(cache, "static constexpr uint32_t kMaxUnwindInfoSize = 96;"),
         "the unwind reservation is still 96 bytes");

  const std::string base = Read(".deps/xenia-canary/src/xenia/cpu/backend/code_cache_base.h");
  Expect(Has(base, "#if XE_ARCH_AMD64\n") && Has(base, "size_t frame_push_end;") &&
             Has(base, "size_t frame_set_end;") && Has(base, "size_t frame_pop_end;"),
         "EmitFunctionInfo has the frame offsets");

  const std::string emitter = Read(".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_emitter.cc");
  const std::string map = Between(emitter, "X64Emitter::gpr_reg_map_[X64Emitter::GPR_COUNT] = {", "};");
  Expect(!map.empty() && Has(map, "Xbyak::Operand::RBX") && !Has(map, "RBP") && !Has(map, "RSP"),
         "the JIT's register map has no rbp");
  const char* seq_files[] = {
      ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_emitter.cc",
      ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_seq_control.cc",
      ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_seq_memory.cc",
      ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_seq_vector.cc",
  };
  for (const char* file : seq_files) {
    const std::string text = Read(file);
    Expect(!text.empty() && !Has(text, "(rbp") && !Has(text, "rbp)") && !Has(text, " rbp,") &&
               !Has(text, "e.rbp"),
           std::string(file) + ": generated code never uses rbp");
  }
}

}  // namespace

int main() {
#if !defined(_WIN32)
  signal(SIGSEGV, OnFault);
  signal(SIGBUS, OnFault);
#endif
  CheckEncoding();
  CheckThunkRuns();
  CheckCfi();
  CheckTree();
  if (failures) {
    std::printf("check-jit-thunk-align: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-jit-thunk-align: ok\n");
  return 0;
}

#endif
