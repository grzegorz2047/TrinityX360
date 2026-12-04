// SPDX-License-Identifier: MIT
// Host check for TrinityX360 fixes 250-251 (issue #89): the eboot <-> smb-helper protocol
// (include/xbox360ps5/smb_protocol.h, one copy compiled into both programs): framing, bounds,
// strings, share-relative paths; and that the tree's copy is the helper's copy byte for byte.
//   check-smb-protocol [<repo>]   (with the repo, the two copies are compared)
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/smb_protocol.h")
#include "xbox360ps5/smb_protocol.h"
#else
#error "fix 250 is not in this tree (include/xbox360ps5/smb_protocol.h missing)"
#endif

static int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

static bool PathOk(const char* p) { return txsm_path_ok(p, std::strlen(p)) != 0; }

static std::string Slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
  std::printf("check-smb-protocol (fixes 250-251)\n");
  // Round trip of every field type.
  {
    std::vector<uint8_t> buffer(64);
    txsm_cursor c = txsm_cursor_make(buffer.data(), buffer.size());
    txsm_put_u8(&c, 0xAB);
    txsm_put_u16(&c, 0x1234);
    txsm_put_u32(&c, 0xDEADBEEF);
    txsm_put_u64(&c, 0x0102030405060708ull);
    txsm_put_i32(&c, TXSM_EAUTH);
    txsm_put_str(&c, "Games/x.iso", 11);
    CHECK(c.ok && c.at == 1 + 2 + 4 + 8 + 4 + 2 + 11);
    CHECK(buffer[1] == 0x34 && buffer[2] == 0x12);  // little-endian
    txsm_cursor r = txsm_cursor_make(buffer.data(), c.at);
    CHECK(txsm_get_u8(&r) == 0xAB);
    CHECK(txsm_get_u16(&r) == 0x1234);
    CHECK(txsm_get_u32(&r) == 0xDEADBEEF);
    CHECK(txsm_get_u64(&r) == 0x0102030405060708ull);
    CHECK(txsm_get_i32(&r) == TXSM_EAUTH);
    const char* s;
    const size_t n = txsm_get_str(&r, &s);
    CHECK(r.ok && std::string(s, n) == "Games/x.iso" && r.at == c.at);
    // Reading past the end fails once and stays failed.
    CHECK(txsm_get_u32(&r) == 0 && !r.ok);
    CHECK(txsm_get_u8(&r) == 0 && !r.ok);
  }
  // Writing past the end fails without writing.
  {
    uint8_t small[5] = {9, 9, 9, 9, 9};
    txsm_cursor c = txsm_cursor_make(small, sizeof(small));
    txsm_put_u32(&c, 1);
    txsm_put_u32(&c, 2);
    CHECK(!c.ok && c.at == 4 && small[4] == 9);
    txsm_cursor d = txsm_cursor_make(small, sizeof(small));
    std::string big(TXSM_MAX_STRING + 1, 'x');
    txsm_put_str(&d, big.data(), big.size());
    CHECK(!d.ok);
  }
  // A string whose length runs past the payload, or over the limit, is refused.
  {
    uint8_t bad[6] = {10, 0, 'a', 'b', 'c', 'd'};
    txsm_cursor c = txsm_cursor_make(bad, sizeof(bad));
    const char* s;
    CHECK(txsm_get_str(&c, &s) == 0 && !c.ok && std::strlen(s) == 0);
    uint8_t over[2] = {0x01, 0x10};  // 4097
    txsm_cursor d = txsm_cursor_make(over, sizeof(over));
    CHECK(txsm_get_str(&d, &s) == 0 && !d.ok);
  }
  // Headers.
  {
    uint8_t h[TXSM_HEADER_SIZE];
    txsm_header_write(h, TXSM_READ | TXSM_ANSWER, 77, 1000);
    txsm_header out;
    CHECK(txsm_header_read(h, &out) && out.type == (TXSM_READ | TXSM_ANSWER) && out.id == 77 && out.length == 1000);
    CHECK(out.flags == 0);
#ifdef TXSM_FLAG_URGENT
    // Fix 254e: a READ the guest waits for carries TXSM_FLAG_URGENT in the header's flags.
    txsm_header_write_flags(h, TXSM_READ, TXSM_FLAG_URGENT, 78, 16);
    CHECK(txsm_header_read(h, &out) && out.type == TXSM_READ && out.flags == TXSM_FLAG_URGENT && out.id == 78 &&
          out.length == 16);
    CHECK(h[6] == 1 && h[7] == 0);  // little-endian u16 after the type
#endif
#ifdef TXSM_HAS_PROMOTE
    // Fix 254h: PROMOTE is request 11 (after SHUTDOWN; the earlier numbers never move) and carries
    // u32 handle, u64 offset, u32 length: 16 bytes.
    CHECK(TXSM_PROMOTE == 11 && TXSM_SHUTDOWN == 10 && TXSM_READ == 7 && TXSM_LOG == 0x40);
    {
      uint8_t p[16];
      txsm_cursor w = txsm_cursor_make(p, sizeof(p));
      txsm_put_u32(&w, 5);
      txsm_put_u64(&w, 3ull << 30);
      txsm_put_u32(&w, 256u * 1024u);
      CHECK(w.ok && w.at == sizeof(p));
      txsm_header_write(h, TXSM_PROMOTE, 79, uint32_t(w.at));
      CHECK(txsm_header_read(h, &out) && out.type == TXSM_PROMOTE && out.flags == 0 && out.length == 16);
      txsm_cursor r = txsm_cursor_make(p, sizeof(p));
      CHECK(txsm_get_u32(&r) == 5 && txsm_get_u64(&r) == (3ull << 30) && txsm_get_u32(&r) == 256u * 1024u && r.ok);
    }
#endif
    txsm_header_write(h, TXSM_READ, 1, TXSM_MAX_PAYLOAD + 1);
    CHECK(!txsm_header_read(h, &out));  // too large
    txsm_header_write(h, TXSM_READ, 1, 10);
    h[0] ^= 1;
    CHECK(!txsm_header_read(h, &out));  // wrong magic
    CHECK(std::memcmp(h + 1, &"TXSM"[1], 3) == 0);  // the magic is "TXSM" on the wire
  }
  // Share-relative paths.
  CHECK(PathOk(""));
  CHECK(PathOk("game.iso"));
  CHECK(PathOk("Games/Xbox 360/Halo Reach.iso"));
  CHECK(PathOk("a/b.c/..d"));
  CHECK(!PathOk("/abs"));
  CHECK(!PathOk("dir/"));
  CHECK(!PathOk("a//b"));
  CHECK(!PathOk("a/../b"));
  CHECK(!PathOk(".."));
  CHECK(!PathOk("./x"));
  CHECK(!PathOk("a\\b"));
  CHECK(!PathOk("a\tb"));
  CHECK(TXSM_MAX_READ <= TXSM_MAX_PAYLOAD - 8);  // a READ answer always fits
  CHECK(std::strcmp(txsm_status_text(TXSM_EAUTH), "user name or password refused") == 0);
  CHECK(std::strcmp(txsm_status_text(12345), "unknown error") == 0);
  // The tree's header is the helper's header.
  if (argc > 1) {
    const std::string repo = argv[1];
    const std::string helper = Slurp(repo + "/tools/source-1.0.2/smb-helper/smb_protocol.h");
    const std::string tree = Slurp("include/xbox360ps5/smb_protocol.h");
    CHECK(!helper.empty() && helper == tree);
  }
  if (failures) {
    std::printf("check-smb-protocol: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-smb-protocol: OK\n");
  return 0;
}
