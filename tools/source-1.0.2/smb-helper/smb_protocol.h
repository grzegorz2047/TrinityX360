/* SPDX-License-Identifier: MIT */
/* TrinityX360 fix 250/251 (issue #89): the framed protocol between eboot.bin (NetFs, MIT) and the
 * separate network-share helper smb-helper.elf (MIT main + LGPL libsmb2). It is our own protocol,
 * written for this project; nothing in it comes from libsmb2. One copy of this header is compiled
 * into both programs (assemble copies it to include/xbox360ps5/smb_protocol.h) and into the host checks.
 *
 * Transport: TCP on 127.0.0.1:TXSM_PORT only. Every message is a 16-byte header followed by
 * `length` payload bytes. Integers are little-endian. A string is u16 byte count + UTF-8 bytes (no
 * NUL). Every request carries an id; the answer has the same id and type | TXSM_ANSWER, and answers
 * may come in any order. The helper may also send TXSM_LOG lines (id 0) at any time.
 *
 * Every answer's payload starts with an i32 status (TXSM_OK or a TXSM_E* code below).
 *
 *   HELLO    u32 version, str client_build              -> u32 version, str helper_build, str library
 *   MOUNT    u32 share, str server, str share_name, str user, str password, str domain, u8 security
 *                                                       -> str message (empty when OK)
 *   UNMOUNT  u32 share                                  -> (status only)
 *   STAT     u32 share, str path                        -> u8 kind, u64 size, u64 mtime
 *   LIST     u32 share, str path                        -> u8 truncated, u32 count,
 *                                                          count x (str name, u8 kind, u64 size, u64 mtime)
 *   OPEN     u32 share, str path                        -> u32 handle, u64 size, u64 mtime
 *   READ     u32 handle, u64 offset, u32 length         -> u32 count, count bytes
 *            header flag TXSM_FLAG_URGENT (fix 254e): the guest waits for this read; the helper sends
 *            it before queued reads without the flag (read-ahead). A helper from before ignores it.
 *   CLOSE    u32 handle                                 -> (status only)
 *   PING     (empty)                                    -> (status only)
 *   SHUTDOWN (empty)                                    -> (status only), then the helper exits
 *   LOG      (helper -> eboot, no answer)               str line (never holds a password)
 *
 * Paths are share-relative with '/' separators and no leading '/', ".." or empty parts.
 * The password travels only in MOUNT and is never written anywhere by the helper. */
#ifndef TXSM_PROTOCOL_H
#define TXSM_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define TXSM_MAGIC 0x4D535854u /* "TXSM" */
#define TXSM_VERSION 1u
#define TXSM_PORT 9369
#define TXSM_HEADER_SIZE 16u
#define TXSM_MAX_READ (1024u * 1024u)
#define TXSM_MAX_PAYLOAD (TXSM_MAX_READ + 64u)
#define TXSM_MAX_STRING 1024u
#define TXSM_MAX_LIST 8192u
#define TXSM_FLAG_URGENT 0x0001u /* READ only (fix 254e) */
#define TXSM_HAS_PROMOTE 1 /* fix 254h: TXSM_PROMOTE below (host checks test for it) */

enum txsm_type {
  TXSM_HELLO = 1,
  TXSM_MOUNT = 2,
  TXSM_UNMOUNT = 3,
  TXSM_STAT = 4,
  TXSM_LIST = 5,
  TXSM_OPEN = 6,
  TXSM_READ = 7,
  TXSM_CLOSE = 8,
  TXSM_PING = 9,
  TXSM_SHUTDOWN = 10,
  TXSM_PROMOTE = 11, /* fix 254h: u32 handle, u64 offset, u32 length; queued read-ahead up front */
  TXSM_LOG = 0x40,
  TXSM_ANSWER = 0x8000
};

enum txsm_status {
  TXSM_OK = 0,
  TXSM_EPROTO = -1,      /* malformed message */
  TXSM_EVERSION = -2,    /* protocol version mismatch */
  TXSM_ENOTMOUNTED = -3, /* share id not mounted */
  TXSM_EAUTH = -4,       /* user name or password refused */
  TXSM_EHOST = -5,       /* server unreachable or name not resolved */
  TXSM_ESHARE = -6,      /* no such share */
  TXSM_ENOENT = -7,      /* no such file or folder */
  TXSM_EIO = -8,         /* read failed, connection lost */
  TXSM_EBADHANDLE = -9,  /* handle unknown (helper restarted or session lost) */
  TXSM_ETOOBIG = -10,    /* request too large */
  TXSM_EBUSY = -11,      /* too many open files or requests */
  TXSM_ENOTDIR = -12,
  TXSM_EISDIR = -13,
  TXSM_ETIMEDOUT = -14,
  TXSM_ENOHELPER = -15   /* eboot side only: no helper answers on the port (none could start) */
};

enum txsm_kind { TXSM_KIND_FILE = 1, TXSM_KIND_DIR = 2 };
enum txsm_security { TXSM_SECURITY_AUTO = 0, TXSM_SECURITY_SIGN = 1, TXSM_SECURITY_ENCRYPT = 2 };

typedef struct txsm_header {
  uint32_t magic;
  uint16_t type;
  uint16_t flags;
  uint32_t id;
  uint32_t length;
} txsm_header;

/* A bounded cursor over a byte buffer. Every put/get checks the bounds; after the first failure
 * `ok` stays 0 and later calls do nothing, so a caller checks `ok` once at the end. */
typedef struct txsm_cursor {
  uint8_t* data;
  size_t size;
  size_t at;
  int ok;
} txsm_cursor;

static inline txsm_cursor txsm_cursor_make(void* data, size_t size) {
  txsm_cursor c;
  c.data = (uint8_t*)data;
  c.size = size;
  c.at = 0;
  c.ok = 1;
  return c;
}

static inline int txsm_room(txsm_cursor* c, size_t n) {
  if (!c->ok || n > c->size || c->at > c->size - n) {
    c->ok = 0;
    return 0;
  }
  return 1;
}

static inline void txsm_put_u8(txsm_cursor* c, uint8_t v) {
  if (txsm_room(c, 1)) c->data[c->at++] = v;
}
static inline void txsm_put_u16(txsm_cursor* c, uint16_t v) {
  if (!txsm_room(c, 2)) return;
  c->data[c->at++] = (uint8_t)v;
  c->data[c->at++] = (uint8_t)(v >> 8);
}
static inline void txsm_put_u32(txsm_cursor* c, uint32_t v) {
  int i;
  if (!txsm_room(c, 4)) return;
  for (i = 0; i < 4; ++i) c->data[c->at++] = (uint8_t)(v >> (8 * i));
}
static inline void txsm_put_u64(txsm_cursor* c, uint64_t v) {
  int i;
  if (!txsm_room(c, 8)) return;
  for (i = 0; i < 8; ++i) c->data[c->at++] = (uint8_t)(v >> (8 * i));
}
static inline void txsm_put_i32(txsm_cursor* c, int32_t v) { txsm_put_u32(c, (uint32_t)v); }
static inline void txsm_put_bytes(txsm_cursor* c, const void* p, size_t n) {
  if (!txsm_room(c, n)) return;
  if (n) memcpy(c->data + c->at, p, n);
  c->at += n;
}
static inline void txsm_put_str(txsm_cursor* c, const char* s, size_t n) {
  if (n > TXSM_MAX_STRING) {
    c->ok = 0;
    return;
  }
  txsm_put_u16(c, (uint16_t)n);
  txsm_put_bytes(c, s, n);
}

static inline uint8_t txsm_get_u8(txsm_cursor* c) {
  return txsm_room(c, 1) ? c->data[c->at++] : 0;
}
static inline uint16_t txsm_get_u16(txsm_cursor* c) {
  uint16_t v;
  if (!txsm_room(c, 2)) return 0;
  v = (uint16_t)(c->data[c->at] | (c->data[c->at + 1] << 8));
  c->at += 2;
  return v;
}
static inline uint32_t txsm_get_u32(txsm_cursor* c) {
  uint32_t v = 0;
  int i;
  if (!txsm_room(c, 4)) return 0;
  for (i = 0; i < 4; ++i) v |= (uint32_t)c->data[c->at++] << (8 * i);
  return v;
}
static inline uint64_t txsm_get_u64(txsm_cursor* c) {
  uint64_t v = 0;
  int i;
  if (!txsm_room(c, 8)) return 0;
  for (i = 0; i < 8; ++i) v |= (uint64_t)c->data[c->at++] << (8 * i);
  return v;
}
static inline int32_t txsm_get_i32(txsm_cursor* c) { return (int32_t)txsm_get_u32(c); }
/* Points *s at the string's bytes inside the buffer (not NUL-terminated) and returns its length. */
static inline size_t txsm_get_str(txsm_cursor* c, const char** s) {
  size_t n = txsm_get_u16(c);
  *s = "";
  if (!c->ok) return 0;
  if (n > TXSM_MAX_STRING || !txsm_room(c, n)) {
    c->ok = 0;
    return 0;
  }
  *s = (const char*)(c->data + c->at);
  c->at += n;
  return n;
}
static inline const uint8_t* txsm_get_bytes(txsm_cursor* c, size_t n) {
  const uint8_t* p;
  if (!txsm_room(c, n)) return NULL;
  p = c->data + c->at;
  c->at += n;
  return p;
}

static inline void txsm_header_write_flags(uint8_t out[TXSM_HEADER_SIZE], uint16_t type, uint16_t flags,
                                           uint32_t id, uint32_t length) {
  txsm_cursor c = txsm_cursor_make(out, TXSM_HEADER_SIZE);
  txsm_put_u32(&c, TXSM_MAGIC);
  txsm_put_u16(&c, type);
  txsm_put_u16(&c, flags);
  txsm_put_u32(&c, id);
  txsm_put_u32(&c, length);
}

static inline void txsm_header_write(uint8_t out[TXSM_HEADER_SIZE], uint16_t type, uint32_t id,
                                     uint32_t length) {
  txsm_header_write_flags(out, type, 0, id, length);
}

/* 1 = a valid header, 0 = not one (wrong magic, or a payload larger than TXSM_MAX_PAYLOAD). */
static inline int txsm_header_read(const uint8_t in[TXSM_HEADER_SIZE], txsm_header* h) {
  txsm_cursor c = txsm_cursor_make((void*)in, TXSM_HEADER_SIZE);
  h->magic = txsm_get_u32(&c);
  h->type = txsm_get_u16(&c);
  h->flags = txsm_get_u16(&c);
  h->id = txsm_get_u32(&c);
  h->length = txsm_get_u32(&c);
  return c.ok && h->magic == TXSM_MAGIC && h->length <= TXSM_MAX_PAYLOAD;
}

/* A share-relative path the helper accepts: not empty is allowed (the share's root), no leading
 * '/', no backslash, no control characters, no empty, "." or ".." component, at most
 * TXSM_MAX_STRING bytes. */
static inline int txsm_path_ok(const char* p, size_t n) {
  size_t start = 0, i;
  if (n > TXSM_MAX_STRING) return 0;
  if (n == 0) return 1;
  if (p[0] == '/' || p[n - 1] == '/') return 0;
  for (i = 0; i <= n; ++i) {
    if (i < n) {
      unsigned char ch = (unsigned char)p[i];
      if (ch < 0x20 || ch == 0x7F || ch == '\\') return 0;
      if (ch != '/') continue;
    }
    {
      size_t len = i - start;
      if (len == 0) return 0;
      if (len == 1 && p[start] == '.') return 0;
      if (len == 2 && p[start] == '.' && p[start + 1] == '.') return 0;
    }
    start = i + 1;
  }
  return 1;
}

static inline const char* txsm_status_text(int32_t status) {
  switch (status) {
    case TXSM_OK: return "ok";
    case TXSM_EPROTO: return "protocol error";
    case TXSM_EVERSION: return "helper version mismatch";
    case TXSM_ENOTMOUNTED: return "share not connected";
    case TXSM_EAUTH: return "user name or password refused";
    case TXSM_EHOST: return "server not reachable";
    case TXSM_ESHARE: return "share not found";
    case TXSM_ENOENT: return "not found";
    case TXSM_EIO: return "read failed";
    case TXSM_EBADHANDLE: return "file handle lost";
    case TXSM_ETOOBIG: return "request too large";
    case TXSM_EBUSY: return "helper busy";
    case TXSM_ENOTDIR: return "not a folder";
    case TXSM_EISDIR: return "is a folder";
    case TXSM_ETIMEDOUT: return "timed out";
    case TXSM_ENOHELPER: return "network helper not running";
    default: return "unknown error";
  }
}

#endif /* TXSM_PROTOCOL_H */
