// SPDX-License-Identifier: MIT
// Test 201 (tools/source-1.0.2/fixes/201-jit-entry-align-diag.patch), a DIAGNOSTIC for test images
// only, never a candidate. Culdcept Saga (424107DD) crashed 1 start in 5 with SIGBUS in the JIT
// compiler (X64Emitter::Emit(HIRBuilder*)+0x4d, vmovaps [rbp-0xe0]): the resolve thunk had been
// entered with rsp 0 mod 16 instead of 8 mod 16, within the first JIT frames of a new guest
// thread. The test build checks rsp at every guest function entry and logs where it is wrong:
//  - X64Emitter::Emit puts `test spl,15; jz tail; test spl,7; jnz tail` before PushStackpoint and
//    the stack adjust; the out-of-line tail counts the entry and, until 32 lines were written,
//    calls jit_entry_align::LogMisalignedEntry with an aligned stack and every volatile register
//    saved, then continues at the normal prolog;
//  - the logger writes one line per distinct (function, caller function): the entered function,
//    the JIT return address mapped to its guest function, r1, lr, the stackpoint depth and the
//    innermost stackpoints (their host rsp mod 16);
//  - the resolve thunk (SysV) has the same check before its `sub rsp`: a body that drifted by 8
//    and calls a function not compiled yet goes straight to the thunk and the JIT compiler (the
//    Culdcept crash path) without entering a checked function. Its tail calls
//    jit_entry_align::LogMisalignedThunkEntry (target = ebx, own 16-line cap), which flushes the log;
//  - ResolveFunction counts ResolveLongjmp mid-function landings, the stack sync helper counts its
//    skip_adjust exits (rsp left misaligned); a counters line every 30 s and at thread exit.
// The check has three parts:
//  (a) the pure helpers of x64_jit_entry_align_diag.h: EntryMisaligned for every rsp mod 16,
//      LineKey, the LineLimiter's dedupe and cap (also from 8 threads at once), ReportDue (the
//      thunk counter included);
//  (b) the header's real emitter templates (EmitEntryCheck with EmitMisalignedEntryTail, and with
//      EmitMisalignedThunkTail) assembled with Xbyak and run: an entry at 8 mod 16 passes
//      untouched; at 0 and 12 mod 16 the logger gets the context, the function (the constant, or
//      ebx for the thunk) and the entry rsp ([rsp] = the caller's return address) with a
//      16-aligned stack, and every register (rax-r15 but rsp, xmm0-15) and rsp are as before
//      afterwards, though the logger clobbers all volatile ones; with the cap reached the entry
//      is only counted;
//  (c) the assembled x64_emitter.cc and x64_backend.cc: the check sits at the prolog's start
//      before PushStackpoint, the option is on, the loggers dedupe before they log (the thunk's
//      with its own limiter, then a flush), ResolveFunction counts the ResolveLongjmp landings,
//      the SysV resolve thunk checks before its `sub(rsp, stack_size)` with its tail after its
//      `jmp(rax)`, skip_adjust is counted before its pop rbx, the option's DECLARE is outside the
//      profiler #if, and the counters are reported at thread exit.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xenia/cpu/backend/x64/x64_jit_entry_align_diag.h")
#include "xenia/cpu/backend/x64/x64_jit_entry_align_diag.h"
#define HAVE_TEST201 1
#else
#define HAVE_TEST201 0
#endif

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string ReadFile(const char* path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}

#if HAVE_TEST201
namespace ja = xe::cpu::backend::x64::jit_entry_align;

// ---- (a) the pure helpers ------------------------------------------------------------------

void CheckHelpers() {
  for (uint64_t r = 0; r < 16; ++r) {
    Expect(ja::EntryMisaligned(0x404613B60ull + r) == ((0x404613B60ull + r) % 16 != 8),
           "EntryMisaligned for rsp mod 16 = " + std::to_string((0x404613B60ull + r) % 16));
  }
  Expect(ja::EntryMisaligned(0x404613B60ull), "Culdcept's resolve-thunk rsp (0 mod 16) is wrong");
  Expect(!ja::EntryMisaligned(0x404613CC8ull), "the first guest frame's rsp (8 mod 16) is right");

  Expect(ja::LineKey(0x82001234, 0x82005678) == 0x8200123482005678ull, "LineKey packs both");
  Expect(ja::LineKey(0x82001234, 0) != ja::LineKey(0x82001234, 0x82005678),
         "the same function from another caller is another line");

  {
    ja::LineLimiter<4> limiter;
    Expect(limiter.Take(1), "first key taken");
    Expect(!limiter.Take(1), "the same key is not taken again");
    Expect(limiter.Take(2) && limiter.Take(3), "more distinct keys taken");
    Expect(!limiter.full(), "3 of 4 is not full");
    Expect(limiter.Take(4), "the cap-th key taken");
    Expect(limiter.full() && limiter.taken() == 4, "full at the cap");
    Expect(!limiter.Take(5), "no key past the cap");
    Expect(!limiter.Take(1), "an old key stays refused when full");
  }
  {
    // 8 threads offer the same 64 keys: exactly kMaxLines lines, each key at most once.
    ja::LineLimiter<ja::kMaxLines> limiter;
    std::vector<std::atomic<int>> taken(64);
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
      threads.emplace_back([&limiter, &taken, t] {
        for (int i = 0; i < 64; ++i) {
          const int key = (i + t * 7) % 64;
          if (limiter.Take(uint64_t(key))) taken[key].fetch_add(1);
        }
      });
    }
    for (auto& thread : threads) thread.join();
    int total = 0;
    bool once = true;
    for (auto& count : taken) {
      total += count.load();
      once = once && count.load() <= 1;
    }
    Expect(total == int(ja::kMaxLines), "threads: exactly kMaxLines lines in all");
    Expect(once, "threads: no key logged twice");
    Expect(limiter.full(), "threads: the limiter is full");
  }
  Expect(ja::kMaxLines == 32, "the cap is 32 lines in the whole run");
  Expect(ja::kMaxThunkLines == 16, "the resolve thunk has its own cap of 16 lines");

  ja::Snapshot zero;
  ja::Snapshot some;
  some.skip_adjust = 3;
  ja::Snapshot more = some;
  more.resolve_longjmp = 1;
  Expect(!ja::ReportDue(100000, 0, false, zero, zero), "nothing to report while all are 0");
  Expect(!ja::ReportDue(100000, 0, true, zero, zero), "not even at thread exit while all are 0");
  Expect(ja::ReportDue(100000, 0, false, some, zero), "first non-zero counters are due");
  Expect(ja::ReportDue(5, 0, false, some, zero), "the first line does not wait 30 s");
  Expect(!ja::ReportDue(200000, 100000, false, some, some), "unchanged counters are not repeated");
  Expect(!ja::ReportDue(200000, 100000, true, some, some), "nor at thread exit");
  Expect(!ja::ReportDue(129999, 100000, false, more, some), "a change within 30 s waits");
  Expect(ja::ReportDue(130000, 100000, false, more, some), "a change after 30 s is due");
  Expect(ja::ReportDue(100001, 100000, true, more, some), "a change is due at thread exit");
  ja::Counters counters;
  counters.entry_hits.store(5);
  counters.skip_adjust.store(2);
  const ja::Snapshot read = ja::SnapshotOf(counters);
  Expect(read.entry_hits == 5 && read.skip_adjust == 2 && read.resolve_longjmp == 0 &&
             read.thunk_hits == 0,
         "SnapshotOf reads the counters");
  counters.thunk_hits.store(1);
  Expect(ja::SnapshotOf(counters).thunk_hits == 1, "SnapshotOf reads the thunk counter");
  ja::Snapshot thunk_only;
  thunk_only.thunk_hits = 1;
  Expect(thunk_only.any() && !(thunk_only == zero), "a thunk entry alone is something to report");
  Expect(ja::ReportDue(5, 0, false, thunk_only, zero), "a thunk entry alone makes a line due");
}

// ---- (b) the emitted code, run --------------------------------------------------------------

#if defined(__x86_64__) || defined(_M_X64)
struct Regs {
  uint64_t gpr[16];
  alignas(16) uint8_t xmm[16][16];
};
Regs g_in, g_out;
uint64_t g_harness_rsp = 0, g_after_rsp = 0;
alignas(16) uint8_t g_win_xmm[10][16];

struct LoggerCall {
  int calls = 0;
  void* context = nullptr;
  uint64_t function = 0, rsp = 0, return_address = 0;
} g_logged;
uint64_t g_logger_entry_rsp = 0;  // rsp at the logger's first instruction
std::atomic<uint64_t> g_hits{0};
std::atomic<uint8_t> g_full{0};
std::atomic<uint64_t> g_thunk_hits{0};
std::atomic<uint8_t> g_thunk_full{0};

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#endif
void Logger(void* context, uint64_t function, uint64_t rsp) {
  ++g_logged.calls;
  g_logged.context = context;
  g_logged.function = function;
  g_logged.rsp = rsp;
  g_logged.return_address = *reinterpret_cast<const uint64_t*>(rsp);
  // Clobber every volatile register, as real C++ code may.
  asm volatile(
      "mov $0xdead, %%eax\n\tmov $0xdead, %%ecx\n\tmov $0xdead, %%edx\n\t"
      "mov $0xdead, %%esi\n\tmov $0xdead, %%edi\n\tmov $0xdead, %%r8d\n\t"
      "mov $0xdead, %%r9d\n\tmov $0xdead, %%r10d\n\tmov $0xdead, %%r11d\n\t"
      "pcmpeqd %%xmm0, %%xmm0\n\tpcmpeqd %%xmm1, %%xmm1\n\tpcmpeqd %%xmm2, %%xmm2\n\t"
      "pcmpeqd %%xmm3, %%xmm3\n\tpcmpeqd %%xmm4, %%xmm4\n\tpcmpeqd %%xmm5, %%xmm5\n\t"
      "pcmpeqd %%xmm6, %%xmm6\n\tpcmpeqd %%xmm7, %%xmm7\n\tpcmpeqd %%xmm8, %%xmm8\n\t"
      "pcmpeqd %%xmm9, %%xmm9\n\tpcmpeqd %%xmm10, %%xmm10\n\tpcmpeqd %%xmm11, %%xmm11\n\t"
      "pcmpeqd %%xmm12, %%xmm12\n\tpcmpeqd %%xmm13, %%xmm13\n\tpcmpeqd %%xmm14, %%xmm14\n\t"
      "pcmpeqd %%xmm15, %%xmm15\n\t"
      :
      :
      : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2",
        "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
        "xmm13", "xmm14", "xmm15", "memory", "cc");
}

constexpr uint32_t kGuestFunction = 0x82001234;

// The two code shapes under test: a guest function's entry (constant function) and the resolve
// thunk's entry (function in ebx).
enum Target { kFunction = 0, kThunk = 1 };

struct Harness : Xbyak::CodeGenerator {
  using Fn = void (*)();
  Fn run[2][16] = {};                     // run[t][k] enters target t at (16 - k) mod 16 (EmitRun)
  const uint8_t* return_site[2][16] = {};  // where the target returns to in run[t][k]
  Xbyak::Label function, misaligned, resume, done;
  Xbyak::Label thunk, thunk_misaligned, thunk_resume, thunk_done;

  Harness() : Xbyak::CodeGenerator(32768) {
    for (int t : {kFunction, kThunk}) {
      for (int k : {0, 4, 8}) EmitRun(t, k);
    }
    // The logger as the tail sees it: note rsp at its first instruction (rax is the call's own
    // target, free), then on to the C++ function.
    const uint8_t* logger = getCurr();
    mov(rax, reinterpret_cast<uint64_t>(&g_logger_entry_rsp));
    mov(qword[rax], rsp);
    mov(rax, reinterpret_cast<uint64_t>(&Logger));
    jmp(rax);
    // F: the guest function's entry check, then its body (ret), then the tail.
    L(function);
    ja::EmitEntryCheck(*this, misaligned);
    L(resume);
    ret();
    L(misaligned);
    ja::EmitMisalignedEntryTail(*this, done, resume, rsi, kGuestFunction, &g_hits, &g_full,
                                logger);
    // T: the resolve thunk's check (target in ebx, context in rsi), then its prolog (ret here),
    // then its tail after the body, as in EmitResolveFunctionThunk.
    L(thunk);
    ja::EmitEntryCheck(*this, thunk_misaligned);
    L(thunk_resume);
    ret();
    L(thunk_misaligned);
    ja::EmitMisalignedThunkTail(*this, thunk_done, thunk_resume, rsi, ebx, &g_thunk_hits,
                                &g_thunk_full, logger);
    ready();
  }

  // run[t][k] keeps the C caller's registers, loads g_in, subtracts k from an rsp that is 8 mod 16
  // and calls the target: it is entered at (0 - k) mod 16, so k = 8 is the right alignment.
  void EmitRun(int t, int k) {
    run[t][k] = reinterpret_cast<Fn>(const_cast<uint8_t*>(getCurr()));
    for (const auto& r : {rbx, rbp, rsi, rdi, r12, r13, r14, r15}) push(r);
    mov(rax, reinterpret_cast<uint64_t>(&g_win_xmm[0][0]));
    for (int i = 6; i < 16; ++i) vmovups(ptr[rax + (i - 6) * 16], Xbyak::Xmm(i));
    mov(rax, reinterpret_cast<uint64_t>(&g_harness_rsp));
    if (k) sub(rsp, k);
    mov(qword[rax], rsp);
    mov(rax, reinterpret_cast<uint64_t>(&g_in));
    for (int i = 0; i < 16; ++i) vmovups(Xbyak::Xmm(i), ptr[rax + offsetof(Regs, xmm) + i * 16]);
    for (int i = 1; i < 16; ++i) {
      if (i != 4) mov(Xbyak::Reg64(i), qword[rax + i * 8]);
    }
    mov(rax, qword[rax]);
    call(t == kThunk ? thunk : function);
    return_site[t][k] = getCurr();
    push(rax);
    mov(rax, reinterpret_cast<uint64_t>(&g_out));
    for (int i = 1; i < 16; ++i) {
      if (i != 4) mov(qword[rax + i * 8], Xbyak::Reg64(i));
    }
    for (int i = 0; i < 16; ++i) vmovups(ptr[rax + offsetof(Regs, xmm) + i * 16], Xbyak::Xmm(i));
    pop(rcx);
    mov(qword[rax], rcx);
    mov(rcx, reinterpret_cast<uint64_t>(&g_after_rsp));
    mov(qword[rcx], rsp);
    if (k) add(rsp, k);
    mov(rax, reinterpret_cast<uint64_t>(&g_win_xmm[0][0]));
    for (int i = 6; i < 16; ++i) vmovups(Xbyak::Xmm(i), ptr[rax + (i - 6) * 16]);
    for (const auto& r : {r15, r14, r13, r12, rdi, rsi, rbp, rbx}) pop(r);
    ret();
  }
};

void FillInputs() {
  for (int i = 0; i < 16; ++i) g_in.gpr[i] = 0x0101010101010101ull * uint64_t(i + 1) ^ 0x5A;
  for (int i = 0; i < 16; ++i) {
    for (int b = 0; b < 16; ++b) g_in.xmm[i][b] = uint8_t(i * 16 + b + 3);
  }
  std::memset(&g_out, 0, sizeof(g_out));
}

bool RegistersKept(const std::string& what) {
  bool same = true;
  for (int i = 0; i < 16; ++i) {
    if (i == 4) continue;
    if (g_out.gpr[i] != g_in.gpr[i]) {
      std::printf("  %s: gpr %d %016llx -> %016llx\n", what.c_str(), i,
                  (unsigned long long)g_in.gpr[i], (unsigned long long)g_out.gpr[i]);
      same = false;
    }
  }
  for (int i = 0; i < 16; ++i) {
    if (std::memcmp(g_out.xmm[i], g_in.xmm[i], 16) != 0) {
      std::printf("  %s: xmm%d changed\n", what.c_str(), i);
      same = false;
    }
  }
  return same;
}

void CheckEmittedCode() {
  Harness harness;
  for (int t : {kFunction, kThunk}) {
    std::atomic<uint64_t>& hit_counter = t == kThunk ? g_thunk_hits : g_hits;
    std::atomic<uint8_t>& full_flag = t == kThunk ? g_thunk_full : g_full;
    std::atomic<uint64_t>& other_counter = t == kThunk ? g_hits : g_thunk_hits;
    for (int k : {8, 0, 4}) {
      const std::string name = std::string(t == kThunk ? "thunk" : "function") + " entry at " +
                               std::to_string((16 - k) % 16) + " mod 16";
      FillInputs();
      g_logged = LoggerCall{};
      g_logger_entry_rsp = 0;
      g_full.store(0);
      g_thunk_full.store(0);
      const uint64_t hits = hit_counter.load();
      const uint64_t other = other_counter.load();
      harness.run[t][k]();
      const uint64_t entry_rsp = g_harness_rsp - 8;
      Expect(g_after_rsp == g_harness_rsp, name + ": rsp after the call is as before it");
      Expect(RegistersKept(name), name + ": every register but rsp is kept");
      Expect(other_counter.load() == other, name + ": the other shape's counter is untouched");
      if (k == 8) {
        Expect(g_logged.calls == 0 && hit_counter.load() == hits, name + ": passes without the tail");
        continue;
      }
      const uint64_t expected_function =
          t == kThunk ? uint64_t(uint32_t(g_in.gpr[3])) : uint64_t(kGuestFunction);
      Expect(entry_rsp % 16 == uint64_t((16 - k) % 16), name + ": the harness misaligned it");
      Expect(hit_counter.load() == hits + 1, name + ": counted");
      Expect(g_logged.calls == 1, name + ": the logger is called once");
      Expect(g_logged.context == reinterpret_cast<void*>(g_in.gpr[6]),
             name + ": the logger gets the context (rsi)");
      Expect(g_logged.function == expected_function,
             name + (t == kThunk ? ": the logger gets the target (ebx)"
                                 : ": the logger gets the guest function"));
      Expect(g_logged.rsp == entry_rsp, name + ": the logger gets the entry rsp");
      Expect(g_logged.return_address == reinterpret_cast<uint64_t>(harness.return_site[t][k]),
             name + ": [entry rsp] is the caller's return address");
      Expect(g_logger_entry_rsp % 16 == 8,
             name + ": the logger is called from a 16-aligned rsp (8 mod 16 at its entry)");

      // The cap reached: counted, no call, still transparent.
      FillInputs();
      g_logged = LoggerCall{};
      full_flag.store(1);
      const uint64_t hits_full = hit_counter.load();
      harness.run[t][k]();
      Expect(g_logged.calls == 0, name + ", cap reached: no logger call");
      Expect(hit_counter.load() == hits_full + 1, name + ", cap reached: still counted");
      Expect(g_after_rsp == g_harness_rsp, name + ", cap reached: rsp as before");
      Expect(RegistersKept(name + ", cap reached"), name + ", cap reached: registers kept");
      full_flag.store(0);
    }
  }
}
#endif  // x86-64

// ---- (c) the assembled core ----------------------------------------------------------------

size_t Find(const std::string& text, const std::string& what, size_t from = 0) {
  const size_t at = text.find(what, from);
  Expect(at != std::string::npos, "found: " + what);
  return at;
}

// The text of the function whose definition starts with |head|, up to the next "\n}\n".
std::string Body(const std::string& text, const std::string& head) {
  const size_t start = text.find(head);
  if (start == std::string::npos) {
    Expect(false, "found: " + head);
    return std::string();
  }
  const size_t end = text.find("\n}\n", start);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const auto& part : parts) {
    at = text.find(part, at);
    if (at == std::string::npos) {
      std::printf("  missing or out of order: %s\n", part.c_str());
      return false;
    }
    at += part.size();
  }
  return true;
}

void CheckAssembledCore() {
  const char* kEmitter = ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_emitter.cc";
  const char* kBackend = ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_backend.cc";
  const std::string emitter = ReadFile(kEmitter);
  const std::string backend = ReadFile(kBackend);
  Expect(!emitter.empty() && !backend.empty(), "the assembled x64 backend is readable");

  Find(emitter, "DEFINE_bool(jit_entry_align_diag, true,");
  const std::string emit = Body(emitter, "bool X64Emitter::Emit(HIRBuilder* builder, EmitFunctionInfo& func_info) {");
  Expect(InOrder(emit, {"code_offsets.prolog = getSize();", "if (cvars::jit_entry_align_diag) {",
                        "EmitJitEntryAlignCheck(*this, current_guest_function_);", "PushStackpoint();",
                        "sub(rsp, (uint32_t)stack_size);", "code_offsets.prolog_stack_alloc = getSize();"}),
         "Emit: the entry check is the prolog's first code, before PushStackpoint and the adjust");

  const std::string check = Body(emitter, "static void EmitJitEntryAlignCheck(X64Emitter& e, uint32_t guest_function) {");
  Expect(InOrder(check, {"e.AddToTail(", "e.L(tail);", "jit_entry_align::EmitMisalignedEntryTail(",
                         "resume, e.GetContextReg(), guest_function", "g_counters.entry_hits",
                         "g_counters.lines_full", "&jit_entry_align::LogMisalignedEntry",
                         "jit_entry_align::EmitEntryCheck(e, misaligned);", "e.L(resume);"}),
         "EmitJitEntryAlignCheck: the shared check, its tail out of line, then resume");

  const std::string logger = Body(emitter, "XE_TEST201_REALIGN void LogMisalignedEntry(");
  Expect(InOrder(logger, {"GuestFunctionOf(backend, return_address, &caller_site)", "g_lines.Take(", "lines_full.store(1", "if (!take) {",
                          "return;", "TopStackpoints(", "XELOGW(",
                          "JIT entry align (test 201): thread {} entered guest function"}),
         "LogMisalignedEntry: dedupes and caps before it logs, then lists the stackpoints");
  Expect(InOrder(Body(emitter, "static std::string TopStackpoints("),
                 {"current_stackpoint_depth", "stackpoints[depth - 1 - i]", "sp.host_stack_ & 15",
                  "sp.host_stack_ - incoming_rsp"}),
         "TopStackpoints lists the innermost stackpoints with their rsp mod 16 and distance");
  Expect(InOrder(emitter, {"#define XE_TEST201_REALIGN __attribute__((force_align_arg_pointer))",
                           "XE_TEST201_REALIGN void MaybeReport(X64Backend* backend, bool at_thread_exit) {",
                           "ReportDue(", "JIT entry align (test 201): counters{}",
                           "misaligned resolve thunk entries {}", "now.thunk_hits"}),
         "MaybeReport realigns its frame and logs only when ReportDue says so, thunk entries too");
  const std::string thunk_logger = Body(emitter, "XE_TEST201_REALIGN void LogMisalignedThunkEntry(");
  Expect(InOrder(thunk_logger, {"GuestFunctionOf(backend, return_address, &caller_site)",
                                "g_thunk_lines.Take(", "thunk_lines_full.store(1", "if (!take) {",
                                "return;", "thunk_logged.fetch_add(1", "TopStackpoints(", "XELOGW(",
                                "JIT entry align (test 201): thread {} entered the resolve thunk",
                                "xe::FlushLog();"}),
         "LogMisalignedThunkEntry: its own limiter before it logs, the stackpoints, then a flush");

  const std::string resolve = Body(emitter, "uint64_t ResolveFunction(void* raw_context, uint64_t target_address) {");
  Expect(InOrder(resolve, {"ResolveLongjmp(", "if (cvars::jit_entry_align_diag) {",
                           "resolve_longjmp.fetch_add(1", "last_longjmp_guest.store(",
                           "return host_address;", "jit_entry_align::MaybeReport(", "return addr;"}),
         "ResolveFunction counts ResolveLongjmp landings and reports");

  // The SysV resolve thunk (the PS5 one): the check before the stack adjust, the tail after the
  // final jmp(rax), outside the Win32 branch.
  const std::string thunk = Body(backend, "ResolveFunctionThunk X64HelperEmitter::EmitResolveFunctionThunk() {");
  const size_t sysv = thunk.find("\n#else\n");
  Expect(sysv != std::string::npos, "the resolve thunk has its SysV branch");
  if (sysv != std::string::npos) {
    const std::string win32 = thunk.substr(0, sysv);
    Expect(win32.find("jit_entry_align") == std::string::npos,
           "the Win32 resolve thunk is left as it was");
    Expect(InOrder(thunk.substr(sysv),
                   {"code_offsets.prolog = getSize();", "if (cvars::jit_entry_align_diag) {",
                    "jit_entry_align::EmitEntryCheck(*this, diag_misaligned);", "L(diag_resume);",
                    "sub(rsp, stack_size);", "code_offsets.prolog_stack_alloc = getSize();",
                    "EmitSaveVolatileRegs();", "call(rax);", "add(rsp, stack_size);", "jmp(rax);",
                    "#endif", "code_offsets.tail = getSize();", "#if !XE_PLATFORM_WIN32",
                    "if (cvars::jit_entry_align_diag) {", "L(diag_misaligned);",
                    "jit_entry_align::EmitMisalignedThunkTail(",
                    "*this, diag_done, diag_resume, rsi, ebx,", "g_counters.thunk_hits",
                    "g_counters.thunk_lines_full", "&jit_entry_align::LogMisalignedThunkEntry",
                    "#endif", "Emplace(func_info);"}),
           "the SysV resolve thunk checks rsp before sub(rsp, stack_size), its tail after jmp(rax)");
    const size_t check_at = thunk.find("EmitEntryCheck(*this, diag_misaligned);", sysv);
    const size_t sub_at = thunk.find("sub(rsp, stack_size);", sysv);
    const std::string between = check_at != std::string::npos && sub_at != std::string::npos &&
                                        check_at < sub_at
                                    ? thunk.substr(check_at, sub_at - check_at)
                                    : std::string("(rsp");
    Expect(between.find("(rsp") == std::string::npos && between.find("push(") == std::string::npos &&
               between.find("pop(") == std::string::npos && between.find("call(") == std::string::npos,
           "nothing moves rsp between the thunk's check and its sub(rsp, stack_size)");
  }

  const size_t skip = Find(backend, "  L(skip_adjust);\n");
  const size_t pop = Find(backend, "  pop(rbx);\n  jmp(r8);  // return to caller", skip);
  if (skip != std::string::npos && pop != std::string::npos) {
    Expect(InOrder(backend.substr(skip, pop - skip),
                   {"if (cvars::jit_entry_align_diag) {", "g_counters.skip_adjust", "lock();",
                    "inc(qword[rax]);", "g_counters.last_skip_adjust_site", "mov(qword[rax], r8);"}),
           "the sync helper counts skip_adjust before its pop rbx; jmp r8");
  }
  const size_t declare = Find(backend, "DECLARE_bool(jit_entry_align_diag);");
  const size_t profiler = Find(backend, "#if XE_X64_PROFILER_AVAILABLE == 1");
  Expect(declare < profiler, "the option's DECLARE is outside the profiler #if");
  Expect(InOrder(Body(backend, "void X64Backend::DeinitializeBackendContext(void* ctx) {"),
                 {"jit_entry_align::MaybeReport(this, true);"}),
         "the counters are reported at guest thread exit");
}
#endif  // HAVE_TEST201

}  // namespace

int main() {
#if !HAVE_TEST201
  std::printf("check-jit-entry-align: test 201 is not in this tree, skipped\n");
  return 0;
#else
  CheckHelpers();
#if defined(__x86_64__) || defined(_M_X64)
  CheckEmittedCode();
#else
  std::printf("check-jit-entry-align: not x86-64, emitted code not run\n");
#endif
  CheckAssembledCore();
  if (failures) {
    std::printf("check-jit-entry-align: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-jit-entry-align: OK\n");
  return 0;
#endif
}
