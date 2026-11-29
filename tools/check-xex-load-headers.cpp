// SPDX-License-Identifier: MIT
// Fix 230 (tools/source-1.0.2/fixes/230-xex-load-headers.patch): XexLoadImageHeaders (xboxkrnl
// 0x19B) hands back the image's headers the way the kernel does: the header's security_offset
// (+0x10) becomes the guest address of the security info inside the caller's buffer. Tekken Tag
// Tournament 2 (4E4D0859) mounts its utility drive, the XDK's DvdCache calls
// XexLoadImageHeaders("game:\default.xex") and reads header->security_offset as a pointer, then
// the media id at +0x140. 1.0.2 left the raw file offset 0xA0 there, so the title read guest
// 0x1E0 ("read at 0x00000010000001E0", PC 82BD43BC) and crashed at start.
//  (a) xex_load_headers.h, the real helper: a Tekken-shaped buffer (header_size 0x4000,
//      security_offset 0xA0) gets buffer + 0xA0 and a model of DvdCache reads the media id
//      through it; the edges: the security info through the media id ending exactly at the last
//      copied byte, one byte short, an offset inside the fixed header, an offset near 4 GiB, a
//      buffer near the top of the guest space, too few bytes, no buffer; only the field changes;
//  (b) the assembled xboxkrnl_modules.cc: XexLoadImageHeaders_entry counts the bytes it copied
//      (both reads), relocates only on success, through the helper, with the buffer's guest
//      address and at most header_size bytes, and logs what it did; no title id in the code.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh). On a tree
// without fix 230 (assemble.py --skip-fix 230) it skips, but fails when SOURCES.json lists it.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xenia/kernel/xboxkrnl/xex_load_headers.h")
#include "xenia/kernel/xboxkrnl/xex_load_headers.h"
#define HAVE_FIX_230 1
#else
#define HAVE_FIX_230 0
#endif

namespace {
int failures = 0;
void Expect(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++failures;
}
std::string Read(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::stringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }
size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
  return n;
}
std::string Between(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return {};
  const size_t b = text.find(to, a + from.size());
  return b == std::string::npos ? std::string() : text.substr(a, b - a);
}
uint32_t Be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
void PutBe32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

// An image's headers as XexLoadImageHeaders copies them: 'XEX2', header_size, security_offset, a
// security info with a recognisable media id at +0x140.
std::vector<uint8_t> Headers(uint32_t header_size, uint32_t security_offset) {
  std::vector<uint8_t> h(header_size, 0);
  PutBe32(h.data(), 0x58455832u);  // 'XEX2'
  PutBe32(h.data() + 0x8, header_size);
  PutBe32(h.data() + 0x10, security_offset);
  PutBe32(h.data() + 0x14, 3);  // header_count
  if (uint64_t(security_offset) + 0x150 <= header_size) {
    PutBe32(h.data() + security_offset, 0x2000);  // security info's own size
    for (uint32_t i = 0; i < 0x10; ++i) h[security_offset + 0x140 + i] = uint8_t(0xA0 + i);
  }
  return h;
}

#if HAVE_FIX_230
namespace xlh = xe::kernel::xboxkrnl::xex_load_headers;

// Only the 4 bytes at +0x10 may differ.
bool OnlyFieldChanged(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after) {
  if (before.size() != after.size()) return false;
  for (size_t i = 0; i < before.size(); ++i)
    if ((i < 0x10 || i >= 0x14) && before[i] != after[i]) return false;
  return true;
}

void Helper() {
  // Tekken Tag Tournament 2: 0x4000 bytes of headers, the security info at file offset 0xA0.
  const uint32_t guest = 0x70A3C000u;  // the caller's buffer in guest memory (any address)
  std::vector<uint8_t> tekken = Headers(0x4000, 0xA0);
  const std::vector<uint8_t> before = tekken;
  Expect(xlh::RelocateSecurityInfo(tekken.data(), guest, 0x4000),
         "(a) Tekken-shaped headers (0x4000 bytes, security_offset 0xA0) are relocated");
  const uint32_t pointer = Be32(tekken.data() + 0x10);
  Expect(pointer == guest + 0xA0, "(a) security_offset becomes buffer + 0xA0 (the security info's guest address)");
  Expect(OnlyFieldChanged(before, tekken), "(a) nothing but security_offset changes");
  // A model of the XDK DvdCache: header->security_offset is a pointer, the media id at +0x140.
  const uint64_t media_at = uint64_t(pointer) + 0x140;
  const bool inside = media_at >= guest && media_at + 0x10 <= uint64_t(guest) + tekken.size();
  Expect(inside && tekken[size_t(media_at - guest)] == 0xA0 && tekken[size_t(media_at - guest) + 15] == 0xAF,
         "(a) the DvdCache model reads the media id through the returned pointer, inside the buffer");
  // What 1.0.2 handed back: the raw offset, read as a pointer = guest 0x1E0, the console's AV.
  const uint32_t old_pointer = Be32(before.data() + 0x10);
  Expect(uint64_t(old_pointer) + 0x140 == 0x1E0 && uint64_t(old_pointer) + 0x140 < guest,
         "(a) the raw offset as a pointer is 0xA0 + 0x140 = 0x1E0 (the crash's address), outside the buffer");

  // The smallest image headers: 0x800 bytes, the security info further in.
  std::vector<uint8_t> small = Headers(0x800, 0x200);
  Expect(xlh::RelocateSecurityInfo(small.data(), 0x40000000u, 0x800) && Be32(small.data() + 0x10) == 0x40000200u,
         "(a) 0x800 bytes of headers, security_offset 0x200: buffer + 0x200");

  // Through the media id ending at the very last copied byte; then one byte short.
  {
    std::vector<uint8_t> edge = Headers(0x1000, 0x1000 - 0x150);
    Expect(xlh::RelocateSecurityInfo(edge.data(), 0x40000000u, 0x1000) &&
               Be32(edge.data() + 0x10) == 0x40000000u + 0x1000 - 0x150,
           "(a) the media id ending at the last copied byte: relocated");
  }
  {
    std::vector<uint8_t> edge = Headers(0x1000, 0x1000 - 0x14F);
    const std::vector<uint8_t> was = edge;
    Expect(!xlh::RelocateSecurityInfo(edge.data(), 0x40000000u, 0x1000) && edge == was,
           "(a) the media id one byte past the copied bytes: left as is");
  }
  {
    // The whole buffer has the bytes, but the call copied fewer (a short read).
    std::vector<uint8_t> shortread = Headers(0x4000, 0x800);
    const std::vector<uint8_t> was = shortread;
    Expect(!xlh::RelocateSecurityInfo(shortread.data(), 0x40000000u, 0x900) && shortread == was,
           "(a) a security info beyond the bytes actually copied (short read): left as is");
  }
  for (const uint32_t offset : {0u, 0x10u, 0x17u}) {
    std::vector<uint8_t> inside_header = Headers(0x800, offset);
    PutBe32(inside_header.data() + 0x10, offset);
    const std::vector<uint8_t> was = inside_header;
    char what[96];
    std::snprintf(what, sizeof what, "(a) security_offset 0x%X (inside the fixed header): left as is", offset);
    Expect(!xlh::RelocateSecurityInfo(inside_header.data(), 0x40000000u, 0x800) && inside_header == was, what);
  }
  Expect(xlh::RelocateSecurityInfo(Headers(0x800, 0x18).data(), 0x40000000u, 0x800),
         "(a) security_offset 0x18 (right after the fixed header): relocated");
  for (const uint32_t offset : {0xFFFFFFF0u, 0xFFFFFEB0u, 0x80000000u}) {
    std::vector<uint8_t> huge = Headers(0x800, 0);
    PutBe32(huge.data() + 0x10, offset);
    const std::vector<uint8_t> was = huge;
    char what[96];
    std::snprintf(what, sizeof what, "(a) security_offset 0x%08X (beyond the headers): left as is", offset);
    Expect(!xlh::RelocateSecurityInfo(huge.data(), 0x40000000u, 0x800) && huge == was, what);
  }
  {
    // A buffer at the top of the guest space: the address would wrap past 4 GiB.
    std::vector<uint8_t> top = Headers(0x800, 0x200);
    const std::vector<uint8_t> was = top;
    Expect(!xlh::RelocateSecurityInfo(top.data(), 0xFFFFFE00u, 0x800) && top == was,
           "(a) buffer + offset past 4 GiB: left as is");
    Expect(xlh::RelocateSecurityInfo(top.data(), 0xFFFFFFFFu - 0x800 + 1, 0x800) &&
               Be32(top.data() + 0x10) == 0xFFFFF800u + 0x200,
           "(a) a buffer ending exactly at 4 GiB: relocated");
  }
  {
    std::vector<uint8_t> tiny = Headers(0x800, 0xA0);
    const std::vector<uint8_t> was = tiny;
    Expect(!xlh::RelocateSecurityInfo(tiny.data(), 0x40000000u, 0x17) && tiny == was,
           "(a) fewer copied bytes than the fixed header: left as is");
    Expect(!xlh::RelocateSecurityInfo(tiny.data(), 0x40000000u, 0) && tiny == was, "(a) nothing copied: left as is");
    Expect(!xlh::RelocateSecurityInfo(nullptr, 0x40000000u, 0x800), "(a) no buffer: nothing done");
  }
  Expect(xlh::kSecurityOffsetField == 0x10 && xlh::kSecurityInfoThroughMediaId == 0x150 &&
             xlh::kFixedHeaderSize == 0x18,
         "(a) the layout: security_offset at +0x10, the media id ends at +0x150, the fixed header is 0x18 bytes");
}
#endif

void Tree() {
  const std::string modules = Read(".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_modules.cc");
  Expect(!modules.empty(), "(b) the assembled xboxkrnl_modules.cc read (run from the tree's root)");
  const std::string entry =
      Between(modules, "dword_result_t XexLoadImageHeaders_entry(", "DECLARE_XBOXKRNL_EXPORT1(XexLoadImageHeaders");
  Expect(!entry.empty(), "(b) XexLoadImageHeaders_entry found");
  Expect(Has(modules, "#include \"xenia/kernel/xboxkrnl/xex_load_headers.h\""), "(b) the helper's header is included");
  Expect(Has(entry, "uint64_t bytes_copied = bytes_read;"), "(b) the first read's bytes are counted");
  Expect(Has(entry, "result_status = X_STATUS_SUCCESS;\n        bytes_copied += bytes_read;"),
         "(b) the second read's bytes are added once it succeeded");
  const std::string relocate = Between(entry, "if (result_status == X_STATUS_SUCCESS) {\n    const uint32_t security_offset",
                                       "vfs_file->Destroy();\n  return result_status;");
  Expect(!relocate.empty(), "(b) the relocation runs only when the call succeeded, before the file is closed");
  Expect(Has(relocate, "xex_load_headers::RelocateSecurityInfo(\n            reinterpret_cast<uint8_t*>(header.host_address()),\n"
                       "            header.guest_address(),\n            std::min<uint64_t>(bytes_copied, header_size))"),
         "(b) through the helper, with the buffer's guest address and at most header_size copied bytes");
  Expect(Has(relocate, "XELOGI(") && Has(relocate, "XELOGW("), "(b) both outcomes are logged");
  Expect(Count(entry, "RelocateSecurityInfo(") == 1, "(b) one relocation in the entry");
  Expect(!Has(entry, "header->security_offset =") && !Has(entry, "4E4D0859") && !Has(entry, "0x82BD"),
         "(b) no other write of security_offset and no title id or game address");
  Expect(Count(modules, "RelocateSecurityInfo(") == 1, "(b) nothing else in the file relocates");
}
}  // namespace

int main() {
#if !HAVE_FIX_230
  const std::string sources = Read("SOURCES.json");
  if (Has(sources, "230-xex-load-headers.patch")) {
    Expect(false, "fix 230 is listed in SOURCES.json but xex_load_headers.h is missing");
    return 1;
  }
  std::printf("skip: fix 230 is not in this tree\n");
  return 0;
#else
  Helper();
  Tree();
  std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "all ok", failures, failures == 1 ? "" : "s");
  return failures ? 1 : 0;
#endif
}
