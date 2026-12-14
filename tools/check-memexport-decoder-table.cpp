// SPDX-License-Identifier: MIT
// Fix 282: fix 278b/278c's decoder (xbox360ps5/memexport_wait_touch.hpp, DecodeAccess) against
// every load and store form the JIT emits, now that Halo: Reach runs fix 278 without a switch
// file. An access the decoder lets through is emulated in the fault handler, so a wrong size,
// register, byte order or address is a silent wrong value; anything it refuses waits for the
// close instead (safe). Checked here:
//  (a) an encoder written here, independent of the decoder, over the JIT's forms: MOV loads and
//      stores of 8, 16, 32 and 64 bits, MOVBE loads and stores of 16, 32 and 64, MOV m, imm of
//      every size (64 bits sign-extended), the decoder's other loads (MOVZX, MOVSX, MOVSXD); every
//      register (AH-BH without REX, SPL-DIL with it), the JIT's addresses ([rdi+rax],
//      [rdi+rdx], [rdi+rcx], with an 8- or 32-bit displacement, [rdi+disp32], [rdi], [rax],
//      [rcx], [r9], [rsp+disp]) and the encodings' special cases (rbp/r13 without a
//      displacement, rsp/r12 as the base, r12 as the index, no base, every scale); each must
//      decode with the right length, fields, address, loaded value and stored bytes, computed
//      here from the form, not from the decoder's fields;
//  (b) the forms the JIT emits that must not decode (they wait): VEX loads and stores (vmovss,
//      vmovsd, vmovdqa, vmovaps), read-modify-write (add, sub, and, or, xor, inc, dec, neg, not,
//      shl), prefetch and clflush, lea, cmpxchg with and without lock, RIP-relative operands,
//      other prefixes, register operands, rsp as the register;
//  (c) random bytes: whatever decodes has an allowed opcode and prefix, a memory operand and the
//      length computed here;
//  (d) the tree: every statement with a memory operand in the JIT's memory sequences
//      (x64_seq_memory.cc) and every guest access in x64_emitter.cc is one of the forms in (a)
//      or (b), so a new form fails here until it is classified; the membase register is rdi.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without fix
// 282, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/memexport_batch.hpp"
#if __has_include("xbox360ps5/memexport_wait_touch.hpp")
#include "xbox360ps5/memexport_wait_touch.hpp"
#endif

#if defined(XBOX360PS5_FIX282_HALO_PRESET)
#define HAVE_FIX282 1
#else
#define HAVE_FIX282 0
#endif

namespace {

int failures = 0;
int reported = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    if (++reported <= 40) std::printf("FAIL: %s\n", what.c_str());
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

#if HAVE_FIX282
namespace wt = xbox360ps5::wait_on_touch;

// ---- (a) the encoder --------------------------------------------------------------------------
struct Mem {
  bool has_base = true;
  int base = 7;
  bool has_index = false;
  int index = 0;
  int scale = 1;
  int32_t disp = 0;
  const char* name = "";
};

// The ModRM, SIB and displacement bytes for `reg_low` and `m`, and REX.X/B.
void EncodeMem(int reg_low, const Mem& m, std::vector<uint8_t>& out, uint8_t& rex) {
  const int ss = m.scale == 1 ? 0 : m.scale == 2 ? 1 : m.scale == 4 ? 2 : 3;
  if (m.has_index && m.index >= 8) rex |= 2;
  if (!m.has_base) {
    out.push_back(uint8_t((0 << 6) | (reg_low << 3) | 4));
    out.push_back(uint8_t((ss << 6) | ((m.has_index ? (m.index & 7) : 4) << 3) | 5));
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(uint32_t(m.disp) >> (8 * i)));
    return;
  }
  if (m.base >= 8) rex |= 1;
  const int low = m.base & 7;
  const bool sib = m.has_index || low == 4;
  int mod;
  if (m.disp == 0 && low != 5) {
    mod = 0;
  } else if (m.disp >= -128 && m.disp <= 127) {
    mod = 1;
  } else {
    mod = 2;
  }
  out.push_back(uint8_t((mod << 6) | (reg_low << 3) | (sib ? 4 : low)));
  if (sib) out.push_back(uint8_t((ss << 6) | ((m.has_index ? (m.index & 7) : 4) << 3) | low));
  if (mod == 1) out.push_back(uint8_t(int8_t(m.disp)));
  if (mod == 2)
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(uint32_t(m.disp) >> (8 * i)));
}

enum Form {
  kMovLoad,     // 8A / 8B
  kMovStore,    // 88 / 89
  kMovbeLoad,   // 0F 38 F0
  kMovbeStore,  // 0F 38 F1
  kMovImm,      // C6 / C7 /0
  kMovzx,       // 0F B6 / B7
  kMovsx,       // 0F BE / BF
  kMovsxd,      // REX.W 63
};
const char* FormName(Form f) {
  switch (f) {
    case kMovLoad: return "mov r, m";
    case kMovStore: return "mov m, r";
    case kMovbeLoad: return "movbe r, m";
    case kMovbeStore: return "movbe m, r";
    case kMovImm: return "mov m, imm";
    case kMovzx: return "movzx";
    case kMovsx: return "movsx";
    case kMovsxd: return "movsxd";
  }
  return "?";
}

struct Case {
  Form form;
  int size;       // memory bytes
  int dest_bits;  // the register's width (loads), or the operand's (stores)
  int reg;        // 0-15
  bool force_rex = false;  // byte forms: SPL-DIL instead of AH-BH
  uint64_t imm = 0;
  Mem mem;
};

struct Encoded {
  std::vector<uint8_t> bytes;
  bool high8 = false;  // the register is AH-BH
};

Encoded Encode(const Case& c) {
  Encoded e;
  std::vector<uint8_t> tail;
  uint8_t rex = 0;
  const bool byte_op = (c.form == kMovLoad || c.form == kMovStore || c.form == kMovImm) && c.size == 1;
  const int width = c.form == kMovzx || c.form == kMovsx || c.form == kMovsxd ? c.dest_bits
                    : c.size * 8;
  if (width == 64) rex |= 8;
  const int reg_field = c.form == kMovImm ? 0 : c.reg;
  if (reg_field >= 8) rex |= 4;
  EncodeMem(reg_field & 7, c.mem, tail, rex);
  if (byte_op && c.form != kMovImm && reg_field >= 4 && reg_field < 8 && !rex && !c.force_rex) {
    e.high8 = true;
  }
  if (byte_op && c.force_rex) rex |= 0;  // REX present below
  std::vector<uint8_t>& b = e.bytes;
  if (width == 16 && !byte_op && c.form != kMovzx && c.form != kMovsx) b.push_back(0x66);
  if (rex || (byte_op && c.force_rex)) b.push_back(uint8_t(0x40 | rex));
  switch (c.form) {
    case kMovLoad: b.push_back(byte_op ? 0x8A : 0x8B); break;
    case kMovStore: b.push_back(byte_op ? 0x88 : 0x89); break;
    case kMovbeLoad: b.insert(b.end(), {0x0F, 0x38, 0xF0}); break;
    case kMovbeStore: b.insert(b.end(), {0x0F, 0x38, 0xF1}); break;
    case kMovImm: b.push_back(byte_op ? 0xC6 : 0xC7); break;
    case kMovzx: b.insert(b.end(), {0x0F, uint8_t(c.size == 1 ? 0xB6 : 0xB7)}); break;
    case kMovsx: b.insert(b.end(), {0x0F, uint8_t(c.size == 1 ? 0xBE : 0xBF)}); break;
    case kMovsxd: b.push_back(0x63); break;
  }
  b.insert(b.end(), tail.begin(), tail.end());
  if (c.form == kMovImm) {
    const int n = c.size == 1 ? 1 : c.size == 2 ? 2 : 4;
    for (int i = 0; i < n; ++i) b.push_back(uint8_t(c.imm >> (8 * i)));
  }
  return e;
}

// What the CPU does, from the form (not from the decoder's fields).
uint64_t RefAddress(const Mem& m, const uint64_t* regs) {
  uint64_t a = uint64_t(int64_t(m.disp));
  if (m.has_base) a += regs[m.base];
  if (m.has_index) a += regs[m.index] * uint64_t(m.scale);
  return a;
}
uint64_t RefLoad(const Case& c, bool high8, const uint8_t* bytes, uint64_t old) {
  uint64_t v = 0;
  for (int i = 0; i < c.size; ++i) {
    const int from = c.form == kMovbeLoad ? c.size - 1 - i : i;
    v |= uint64_t(bytes[from]) << (8 * i);
  }
  if (c.form == kMovsx || c.form == kMovsxd) {
    const int bits = c.size * 8;
    if (v >> (bits - 1) & 1) v |= ~uint64_t(0) << bits;
  }
  const int width = c.form == kMovzx || c.form == kMovsx || c.form == kMovsxd ? c.dest_bits
                    : c.size * 8;
  switch (width) {
    case 64: return v;
    case 32: return v & 0xFFFFFFFFull;  // a 32-bit write clears the upper half
    case 16: return (old & ~0xFFFFull) | (v & 0xFFFF);
    default:
      return high8 ? (old & ~0xFF00ull) | ((v & 0xFF) << 8) : (old & ~0xFFull) | (v & 0xFF);
  }
}
std::vector<uint8_t> RefStore(const Case& c, bool high8, const uint64_t* regs) {
  uint64_t v;
  if (c.form == kMovImm) {
    v = c.size == 8 ? uint64_t(int64_t(int32_t(uint32_t(c.imm)))) : c.imm;
  } else {
    v = high8 ? regs[c.reg - 4] >> 8 : regs[c.reg];
  }
  std::vector<uint8_t> out(size_t(c.size));
  for (int i = 0; i < c.size; ++i) {
    const int to = c.form == kMovbeStore ? c.size - 1 - i : i;
    out[size_t(to)] = uint8_t(v >> (8 * i));
  }
  return out;
}

std::string Hex(const std::vector<uint8_t>& b) {
  std::string s;
  char t[4];
  for (uint8_t x : b) {
    std::snprintf(t, sizeof(t), "%02X ", x);
    s += t;
  }
  return s;
}

std::vector<Mem> Addresses() {
  std::vector<Mem> v;
  auto add = [&](bool hb, int b, bool hi, int i, int s, int32_t d, const char* n) {
    Mem m;
    m.has_base = hb;
    m.base = b;
    m.has_index = hi;
    m.index = i;
    m.scale = s;
    m.disp = d;
    m.name = n;
    v.push_back(m);
  };
  // The JIT's (ComputeMemoryAddress, ComputeMemoryAddressOffset, the LR stack, the atomics).
  add(true, 7, true, 0, 1, 0, "[rdi+rax]");
  add(true, 7, true, 2, 1, 0, "[rdi+rdx]");
  add(true, 7, true, 1, 1, 0, "[rdi+rcx]");
  add(true, 7, true, 0, 1, 0x10, "[rdi+rax+disp8]");
  add(true, 7, true, 0, 1, -8, "[rdi+rax-disp8]");
  add(true, 7, true, 0, 1, 0x12345, "[rdi+rax+disp32]");
  add(true, 7, true, 0, 1, -0x1000, "[rdi+rax-disp32]");
  add(true, 7, false, 0, 1, 0x7FFF0000, "[rdi+disp32]");
  add(true, 7, false, 0, 1, 0x40, "[rdi+0x40]");
  add(true, 7, false, 0, 1, 0, "[rdi]");
  add(true, 0, false, 0, 1, 0, "[rax]");
  add(true, 1, false, 0, 1, 0, "[rcx]");
  add(true, 9, false, 0, 1, 0, "[r9]");
  add(true, 4, false, 0, 1, 0x28, "[rsp+disp8]");
  add(true, 4, false, 0, 1, 0x228, "[rsp+disp32]");
  // The encodings' special cases.
  add(true, 5, false, 0, 1, 0, "[rbp] (mod 1, disp8 0)");
  add(true, 13, false, 0, 1, 0, "[r13] (mod 1, disp8 0)");
  add(true, 4, false, 0, 1, 0, "[rsp] (SIB)");
  add(true, 12, false, 0, 1, 0, "[r12] (SIB)");
  add(true, 12, true, 13, 2, 0, "[r12+r13*2]");
  add(true, 13, true, 12, 8, -1, "[r13+r12*8-1]");
  add(true, 5, true, 0, 4, 0, "[rbp+rax*4] (mod 1)");
  add(false, 0, true, 0, 8, 0x1000, "[rax*8+disp32] (no base)");
  add(false, 0, true, 9, 2, -0x20, "[r9*2-disp32] (no base)");
  add(false, 0, false, 0, 1, 0x7FF0, "[disp32] (no base, no index)");
  // Every base with an index and every scale.
  static const char* names[] = {"sweep"};
  for (int b = 0; b < 16; ++b) {
    for (int i = 0; i < 16; ++i) {
      if (i == 4) continue;  // rsp is never an index
      const int s = 1 << ((b + i) & 3);
      add(true, b, true, i, s, (b * 37 + i * 11) % 3 == 0 ? 0 : (b & 1) ? -0x55 : 0x10203, names[0]);
    }
    add(true, b, false, 0, 1, b & 1 ? 0x7F : -0x80, names[0]);
  }
  return v;
}

uint64_t cases_checked = 0;

void CheckCase(const Case& c, std::mt19937_64& rng) {
  const Encoded e = Encode(c);
  const std::string what = std::string(FormName(c.form)) + " size " + std::to_string(c.size) +
                           " reg " + std::to_string(c.reg) + (c.force_rex ? " (REX)" : "") + " " +
                           c.mem.name + ": " + Hex(e.bytes);
  // Refused by design: a general register load or store with rsp.
  const bool byte_op = (c.form == kMovLoad || c.form == kMovStore) && c.size == 1;
  const bool rsp = c.form != kMovImm && !byte_op && c.reg == 4;
  uint8_t buf[32];
  std::memset(buf, 0x90, sizeof(buf));
  std::memcpy(buf, e.bytes.data(), e.bytes.size());
  wt::Access a;
  const bool ok = wt::DecodeAccess(buf, &a);
  ++cases_checked;
  if (rsp) {
    Expect(!ok, "(a) rsp as the register is refused: " + what);
    return;
  }
  Expect(ok, "(a) decodes: " + what);
  if (!ok) return;
  const bool store = c.form == kMovStore || c.form == kMovbeStore || c.form == kMovImm;
  const int width = c.form == kMovzx || c.form == kMovsx || c.form == kMovsxd ? c.dest_bits
                    : c.size * 8;
  Expect(a.length == e.bytes.size(), "(a) length: " + what);
  Expect(a.store == store && a.size == c.size, "(a) direction and size: " + what);
  Expect(a.byte_swap == (c.form == kMovbeLoad || c.form == kMovbeStore), "(a) byte swap: " + what);
  Expect(a.sign_extend == (c.form == kMovsx || c.form == kMovsxd), "(a) sign extension: " + what);
  Expect(a.has_imm == (c.form == kMovImm), "(a) immediate: " + what);
  if (!store) Expect(a.dest_bits == width, "(a) destination width: " + what);
  if (c.form != kMovImm) {
    Expect(a.high8 == e.high8 && a.reg == (e.high8 ? c.reg - 4 : c.reg), "(a) register: " + what);
  }
  Expect(a.has_base == c.mem.has_base && (!c.mem.has_base || a.base == c.mem.base) &&
             a.has_index == c.mem.has_index && (!c.mem.has_index || a.index == c.mem.index) &&
             (!c.mem.has_index || a.scale == c.mem.scale) && a.displacement == c.mem.disp,
         "(a) operand: " + what);
  for (int round = 0; round < 4; ++round) {
    uint64_t regs[16];
    for (uint64_t& r : regs) r = rng();
    if (round == 0)
      for (uint64_t& r : regs) r &= 0xFFFFFFFF;
    Expect(wt::EffectiveAddress(a, regs) == RefAddress(c.mem, regs), "(a) address: " + what);
    if (store) {
      uint8_t out[8] = {};
      wt::StoreBytes(a, regs, out);
      const std::vector<uint8_t> ref = RefStore(c, e.high8, regs);
      Expect(std::memcmp(out, ref.data(), ref.size()) == 0, "(a) stored bytes: " + what);
    } else {
      uint8_t bytes[8];
      for (uint8_t& x : bytes) x = uint8_t(rng());
      if (round == 1)
        for (uint8_t& x : bytes) x |= 0x80;  // sign bits set
      const int dest = e.high8 ? c.reg - 4 : c.reg;
      const uint64_t old = regs[dest];
      Expect(wt::LoadResult(a, bytes, old) == RefLoad(c, e.high8, bytes, old),
             "(a) loaded value: " + what);
    }
  }
}

void CheckTable() {
  std::mt19937_64 rng(282);
  const std::vector<Mem> addresses = Addresses();
  uint64_t imms[] = {0, 0x7F, 0x80, 0xFF, 0x1234, 0x8000, 0x7FFFFFFF, 0x80000000, 0xDEADBEEF};
  for (const Mem& m : addresses) {
    for (int reg = 0; reg < 16; ++reg) {
      for (int size : {1, 2, 4, 8}) {
        for (Form f : {kMovLoad, kMovStore}) {
          Case c{f, size, size * 8, reg, false, 0, m};
          CheckCase(c, rng);
          if (size == 1 && reg >= 4 && reg < 8) {
            c.force_rex = true;  // SPL-DIL
            CheckCase(c, rng);
          }
        }
        if (size >= 2) {
          for (Form f : {kMovbeLoad, kMovbeStore}) CheckCase(Case{f, size, size * 8, reg, false, 0, m}, rng);
        }
      }
      for (int size : {1, 2}) {
        for (int dest : {32, 64}) {
          CheckCase(Case{kMovzx, size, dest, reg, false, 0, m}, rng);
          CheckCase(Case{kMovsx, size, dest, reg, false, 0, m}, rng);
        }
      }
      CheckCase(Case{kMovsxd, 4, 64, reg, false, 0, m}, rng);
    }
    for (int size : {1, 2, 4, 8}) {
      for (uint64_t imm : imms) {
        const uint64_t v = size == 1 ? imm & 0xFF : size == 2 ? imm & 0xFFFF : imm & 0xFFFFFFFF;
        CheckCase(Case{kMovImm, size, size * 8, 0, false, v, m}, rng);
      }
    }
  }
  Expect(cases_checked > 100000, "(a) the table's size: " + std::to_string(cases_checked));
}

// ---- (b) refused forms ------------------------------------------------------------------------
std::vector<uint8_t> Raw(std::initializer_list<uint8_t> prefix, int reg, const Mem& m,
                         std::initializer_list<uint8_t> after = {}, uint8_t rex_w = 0) {
  std::vector<uint8_t> tail;
  uint8_t rex = rex_w;
  if (reg >= 8) rex |= 4;
  EncodeMem(reg & 7, m, tail, rex);
  std::vector<uint8_t> b;
  // `prefix` holds the legacy prefixes then 0xFF as the place of REX, then the opcode.
  bool placed = false;
  for (uint8_t x : prefix) {
    if (x == 0xFF && !placed) {
      if (rex) b.push_back(uint8_t(0x40 | rex));
      placed = true;
      continue;
    }
    b.push_back(x);
  }
  b.insert(b.end(), tail.begin(), tail.end());
  b.insert(b.end(), after);
  return b;
}

void CheckRefused() {
  Mem m;  // [rdi+rax]
  m.has_index = true;
  m.name = "[rdi+rax]";
  Mem r9;
  r9.base = 9;
  r9.name = "[r9]";
  Mem rip;  // mod 0, rm 5
  struct R {
    const char* name;
    std::vector<uint8_t> bytes;
  };
  std::vector<R> refused = {
      // VEX (the JIT's float and vector loads and stores).
      {"vmovss xmm0, [rdi+rax]", {0xC5, 0xFA, 0x10, 0x04, 0x07}},
      {"vmovss [rdi+rax], xmm1", {0xC5, 0xFA, 0x11, 0x0C, 0x07}},
      {"vmovsd xmm0, [rdi+rax]", {0xC5, 0xFB, 0x10, 0x04, 0x07}},
      {"vmovsd [rdi+rax], xmm1", {0xC5, 0xFB, 0x11, 0x0C, 0x07}},
      {"vmovdqa xmm0, [rdi+rax]", {0xC5, 0xF9, 0x6F, 0x04, 0x07}},
      {"vmovdqa [rdi+rax], xmm0", {0xC5, 0xF9, 0x7F, 0x04, 0x07}},
      {"vmovdqa [rdi+rax], ymm0", {0xC5, 0xFD, 0x7F, 0x04, 0x07}},
      {"vmovdqa xmm3, [rcx]", {0xC5, 0xF9, 0x6F, 0x19}},
      {"vmovaps xmm0, [rdi+rax]", {0xC5, 0xF8, 0x28, 0x04, 0x07}},
      {"vmovaps [rdi+rax], xmm0", {0xC5, 0xF8, 0x29, 0x04, 0x07}},
      {"vmovss xmm8, [r9] (C4)", {0xC4, 0x41, 0x7A, 0x10, 0x01}},
      // Read-modify-write.
      {"add qword [rdi+rax], rax", Raw({0xFF, 0x01}, 0, m, {}, 8)},
      {"add qword [rdi+rax], imm32", Raw({0xFF, 0x81}, 0, m, {1, 0, 0, 0}, 8)},
      {"add qword [rdi+rax], imm8", Raw({0xFF, 0x83}, 0, m, {1}, 8)},
      {"sub qword [rdi+rax], rax", Raw({0xFF, 0x29}, 0, m, {}, 8)},
      {"sub qword [rdi+rax], imm32", Raw({0xFF, 0x81}, 5, m, {1, 0, 0, 0}, 8)},
      {"and qword [rdi+rax], rcx", Raw({0xFF, 0x21}, 1, m, {}, 8)},
      {"or qword [rdi+rax], rcx", Raw({0xFF, 0x09}, 1, m, {}, 8)},
      {"xor qword [rdi+rax], rcx", Raw({0xFF, 0x31}, 1, m, {}, 8)},
      {"inc qword [rdi+rax]", Raw({0xFF, 0xFF}, 0, m, {}, 8)},
      {"dec qword [rdi+rax]", Raw({0xFF, 0xFF}, 1, m, {}, 8)},
      {"not qword [rdi+rax]", Raw({0xFF, 0xF7}, 2, m, {}, 8)},
      {"neg qword [rdi+rax]", Raw({0xFF, 0xF7}, 3, m, {}, 8)},
      {"shl qword [rdi+rax], 1", Raw({0xFF, 0xD1}, 4, m, {}, 8)},
      {"xchg [rdi+rax], rcx", Raw({0xFF, 0x87}, 1, m, {}, 8)},
      // Prefetch, cache flush, lea.
      {"prefetcht0 [rdi+rax]", Raw({0xFF, 0x0F, 0x18}, 1, m)},
      {"prefetchw [rdi+rax]", Raw({0xFF, 0x0F, 0x0D}, 1, m)},
      {"clflush [rdi+rax]", Raw({0xFF, 0x0F, 0xAE}, 7, m)},
      {"lea rax, [rdi+rax]", Raw({0xFF, 0x8D}, 0, m, {}, 8)},
      {"lea r9, [rdi+rax]", Raw({0xFF, 0x8D}, 9, m, {}, 8)},
      // The atomics (host code reaching guest memory through [r9] or [rdi+rcx]).
      {"lock cmpxchg [r9], rcx", Raw({0xF0, 0xFF, 0x0F, 0xB1}, 1, r9, {}, 8)},
      {"lock cmpxchg dword [rdi+rax], edx", Raw({0xF0, 0xFF, 0x0F, 0xB1}, 2, m)},
      {"cmpxchg [rdi+rax], rcx", Raw({0xFF, 0x0F, 0xB1}, 1, m, {}, 8)},
      // Prefixes and operands the decoder does not take.
      {"mov eax, [rip+disp32]", {0x8B, 0x05, 0x10, 0, 0, 0}},
      {"mov rax, [rip+disp32]", {0x48, 0x8B, 0x05, 0x10, 0, 0, 0}},
      {"mov eax, fs:[rdi+rax]", Raw({0x64, 0xFF, 0x8B}, 0, m)},
      {"mov eax, gs:[rdi+rax]", Raw({0x65, 0xFF, 0x8B}, 0, m)},
      {"mov eax, [edi+eax] (67)", Raw({0x67, 0xFF, 0x8B}, 0, m)},
      {"rep mov", Raw({0xF3, 0xFF, 0x8B}, 0, m)},
      {"lock mov (invalid)", Raw({0xF0, 0xFF, 0x89}, 0, m)},
      {"66 REX.W mov", Raw({0x66, 0xFF, 0x8B}, 0, m, {}, 8)},
      {"crc32 eax, [rdi+rax] (F2 0F 38 F1)", Raw({0xF2, 0xFF, 0x0F, 0x38, 0xF1}, 0, m)},
      {"mov eax, ecx (register)", {0x8B, 0xC1}},
      {"movbe (register form, invalid)", {0x0F, 0x38, 0xF0, 0xC1}},
      {"mov rsp, [rdi+rax]", Raw({0xFF, 0x8B}, 4, m, {}, 8)},
      {"mov [rdi+rax], rsp", Raw({0xFF, 0x89}, 4, m, {}, 8)},
      {"C7 /1 (invalid)", Raw({0xFF, 0xC7}, 1, m, {0, 0, 0, 0})},
      {"C6 /7 (xabort-like)", Raw({0xFF, 0xC6}, 7, m, {0})},
      {"66 movzx", Raw({0x66, 0xFF, 0x0F, 0xB6}, 0, m)},
      {"66 mov r8 (8A)", Raw({0x66, 0xFF, 0x8A}, 0, m)},
      {"movsxd without REX.W", Raw({0xFF, 0x63}, 0, m)},
      {"movss (F3 0F 10)", Raw({0xF3, 0xFF, 0x0F, 0x10}, 0, m)},
      {"movdqa (66 0F 6F)", Raw({0x66, 0xFF, 0x0F, 0x6F}, 0, m)},
  };
  (void)rip;
  for (const R& r : refused) {
    uint8_t buf[32];
    std::memset(buf, 0x90, sizeof(buf));
    std::memcpy(buf, r.bytes.data(), r.bytes.size());
    wt::Access a;
    Expect(!wt::DecodeAccess(buf, &a), std::string("(b) refused (waits): ") + r.name + ": " +
                                           Hex(r.bytes));
  }
}

// ---- (c) random bytes -------------------------------------------------------------------------
// The length of an accepted instruction, computed here from its bytes.
int RefLength(const uint8_t* p, bool* allowed) {
  int i = 0;
  bool op16 = false;
  if (p[i] == 0x66) {
    op16 = true;
    ++i;
  }
  uint8_t rex = 0;
  if ((p[i] & 0xF0) == 0x40) rex = p[i++];
  int imm = 0;
  const uint8_t op = p[i];
  *allowed = true;
  if (op == 0x8B || op == 0x89 || op == 0x8A || op == 0x88 || op == 0x63) {
    i += 1;
  } else if (op == 0x0F && p[i + 1] == 0x38 && (p[i + 2] == 0xF0 || p[i + 2] == 0xF1)) {
    i += 3;
  } else if (op == 0x0F && (p[i + 1] == 0xB6 || p[i + 1] == 0xB7 || p[i + 1] == 0xBE || p[i + 1] == 0xBF)) {
    i += 2;
  } else if (op == 0xC7) {
    imm = op16 ? 2 : 4;
    i += 1;
  } else if (op == 0xC6) {
    imm = 1;
    i += 1;
  } else {
    *allowed = false;
    return 0;
  }
  const uint8_t modrm = p[i++];
  const int mod = modrm >> 6, rm = modrm & 7;
  if (mod == 3 || (mod == 0 && rm == 5)) {
    *allowed = false;
    return 0;
  }
  if (rm == 4) {
    const uint8_t sib = p[i++];
    if (mod == 0 && (sib & 7) == 5) i += 4;
  }
  if (mod == 1) i += 1;
  if (mod == 2) i += 4;
  (void)rex;
  return i + imm;
}

void CheckRandom() {
  std::mt19937_64 rng(2820);
  uint64_t accepted = 0;
  const uint8_t starts[] = {0x66, 0x48, 0x40, 0x4C, 0x41, 0x8B, 0x89, 0x0F, 0xC7, 0xC6, 0x63, 0x8A, 0x88};
  for (int n = 0; n < 400000; ++n) {
    uint8_t buf[32];
    for (uint8_t& b : buf) b = uint8_t(rng());
    if (n & 1) buf[0] = starts[rng() % sizeof(starts)];
    if (n % 3 == 0) {
      buf[1] = buf[0] == 0x0F ? 0x38 : buf[1];
    }
    wt::Access a;
    if (!wt::DecodeAccess(buf, &a)) continue;
    ++accepted;
    bool allowed = false;
    const int length = RefLength(buf, &allowed);
    Expect(allowed && a.length == length && a.length <= 15,
           "(c) an accepted instruction has an allowed form and the right length: " +
               Hex(std::vector<uint8_t>(buf, buf + 16)));
    Expect(a.size == 1 || a.size == 2 || a.size == 4 || a.size == 8, "(c) the size");
  }
  Expect(accepted > 10000, "(c) random bytes reach the decoder's forms: " + std::to_string(accepted));
}

// ---- (d) the tree -----------------------------------------------------------------------------
std::string StripComments(const std::string& t) {
  std::string out;
  out.reserve(t.size());
  size_t i = 0;
  while (i < t.size()) {
    if (t.compare(i, 2, "//") == 0) {
      while (i < t.size() && t[i] != '\n') ++i;
    } else if (t.compare(i, 2, "/*") == 0) {
      const size_t end = t.find("*/", i + 2);
      i = end == std::string::npos ? t.size() : end + 2;
    } else if (t[i] == '"') {
      out += t[i++];
      while (i < t.size() && t[i] != '"') {
        if (t[i] == '\\') out += t[i++];
        if (i < t.size()) out += t[i++];
      }
      if (i < t.size()) out += t[i++];
    } else {
      out += t[i++];
    }
  }
  return out;
}

const char* const kSizes[] = {"byte[", "word[", "dword[", "qword[", "ptr[", "xword[", "yword[", "zword["};

// The first memory operand of a statement (its keyword's position), or npos.
size_t MemoryOperand(const std::string& s, std::string* keyword) {
  size_t best = std::string::npos;
  for (const char* k : kSizes) {
    for (size_t at = s.find(k); at != std::string::npos; at = s.find(k, at + 1)) {
      const char before = at ? s[at - 1] : ' ';
      if (std::isalnum(uint8_t(before)) || before == '_') continue;  // dword[ contains word[
      if (at < best) {
        best = at;
        *keyword = std::string(k, std::strlen(k) - 1);
      }
      break;
    }
  }
  return best;
}

struct Use {
  std::string mnemonic, size;
  bool store = false;
};

// The innermost call whose parentheses hold the memory operand: its name, and whether the
// operand is its first argument.
bool Classify(const std::string& s, size_t at, const std::string& keyword, Use* u) {
  std::vector<size_t> opens;
  size_t chosen = std::string::npos;
  for (size_t i = 0; i < at; ++i) {
    if (s[i] == '(') opens.push_back(i);
    if (s[i] == ')' && !opens.empty()) opens.pop_back();
  }
  if (opens.empty()) return false;
  chosen = opens.back();
  size_t n = chosen;
  while (n && (std::isalnum(uint8_t(s[n - 1])) || s[n - 1] == '_')) --n;
  u->mnemonic = s.substr(n, chosen - n);
  u->size = keyword;
  // The first argument: from the '(' to the first ',' at depth 0.
  int depth = 0;
  size_t comma = std::string::npos;
  for (size_t i = chosen + 1; i < s.size(); ++i) {
    if (s[i] == '(' || s[i] == '[') ++depth;
    if (s[i] == ')' || s[i] == ']') {
      if (depth == 0) break;
      --depth;
    }
    if (s[i] == ',' && depth == 0) {
      comma = i;
      break;
    }
  }
  u->store = comma == std::string::npos || at < comma;
  return true;
}

void CheckTree() {
  const char* const seq = ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_seq_memory.cc";
  const char* const emitter = ".deps/xenia-canary/src/xenia/cpu/backend/x64/x64_emitter.cc";
  const std::string seq_text = StripComments(ReadText(seq));
  const std::string emitter_text = StripComments(ReadText(emitter));
  Expect(!seq_text.empty() && !emitter_text.empty(), "(d) the JIT's x64_seq_memory.cc and x64_emitter.cc");
  Expect(emitter_text.find("Xbyak::Reg64 X64Emitter::GetMembaseReg() const { return rdi; }") !=
             std::string::npos,
         "(d) the membase register is rdi (the table's base)");
  // Decoded: mov and movbe of a sized operand (the table above has every size and direction,
  // a register or an immediate). Refused: everything below.
  const std::set<std::string> refused = {
      "vmovss", "vmovsd", "vmovdqa", "vmovaps", "vmovups", "vmovdqu", "add",  "sub",
      "and_",   "or_",    "xor_",    "inc",     "dec",     "neg",     "not_", "shl",
      "shr",    "sar",    "xchg",    "cmpxchg", "lea",     "prefetcht0", "prefetchw",
      "prefetchnta", "clflush"};
  std::map<std::string, uint64_t> seen;
  uint64_t statements = 0;
  auto scan = [&](const std::string& text, bool guest_only, const char* file) {
    size_t start = 0;
    while (start < text.size()) {
      size_t end = text.find(';', start);
      if (end == std::string::npos) end = text.size();
      std::string s = text.substr(start, end - start);
      start = end + 1;
      std::string keyword;
      const size_t at = MemoryOperand(s, &keyword);
      if (at == std::string::npos) continue;
      if (guest_only && s.find("GetMembaseReg() +") == std::string::npos) continue;
      Use u;
      if (!Classify(s, at, keyword, &u)) {
        // A RegExp or Address kept for later (addr = e.GetMembaseReg() + ...): not an access.
        if (s.find('=') != std::string::npos && s.find('(') == std::string::npos) continue;
        Expect(false, std::string("(d) a memory operand outside a call in ") + file + ": " + s);
        continue;
      }
      ++statements;
      const std::string key = u.mnemonic + " " + u.size + (u.store ? " store" : " load");
      ++seen[key];
      if (u.mnemonic == "mov" || u.mnemonic == "movbe") {
        const bool sized = u.size == "byte" || u.size == "word" || u.size == "dword" || u.size == "qword";
        Expect(sized && !(u.mnemonic == "movbe" && u.size == "byte"),
               std::string("(d) a mov/movbe the table has: ") + key + " in " + file + ": " + s);
      } else {
        Expect(refused.count(u.mnemonic) != 0,
               std::string("(d) a JIT memory form not in this check's table (classify it): ") +
                   key + " in " + file + ": " + s);
      }
    }
  };
  scan(seq_text, false, "x64_seq_memory.cc");
  scan(emitter_text, true, "x64_emitter.cc");
  Expect(statements >= 150, "(d) the JIT's memory statements found: " + std::to_string(statements));
  for (const char* must : {"mov qword load", "mov dword load", "mov word load", "mov byte load",
                           "mov qword store", "mov dword store", "mov word store", "mov byte store",
                           "movbe qword load", "movbe dword load", "movbe word load",
                           "movbe qword store", "movbe dword store", "movbe word store",
                           "vmovdqa ptr store", "cmpxchg qword store", "lea ptr load"}) {
    Expect(seen.count(must) != 0, std::string("(d) the scan sees the JIT's ") + must);
  }
}
#endif

}  // namespace

int main() {
#if HAVE_FIX282
  CheckTable();
  CheckRefused();
  CheckRandom();
  CheckTree();
  if (failures) {
    std::printf("check-memexport-decoder-table: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: fix 278's decoder against the JIT's load and store forms (%llu cases, fix 282)\n",
              static_cast<unsigned long long>(cases_checked));
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("282-halo-reach-preset") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 282 but its preset is missing\n");
    return 1;
  }
  std::printf("check-memexport-decoder-table: fix 282 left out, nothing to check\n");
  return 0;
#endif
}
