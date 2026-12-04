/* SPDX-License-Identifier: MIT */
/* TrinityX360 fix 251 (issue #89): smb-helper.elf, the network-share helper.
 *
 * A separate program: it holds libsmb2 (LGPL-2.1-or-later), which is never linked into eboot.bin.
 * This file is TrinityX360's own MIT code; the built ELF as a whole carries the licences listed in
 * tools/source-1.0.2/smb-helper/NOTICE.md.
 *
 * The eboot streams it to the local payload loader; it then listens on 127.0.0.1:TXSM_PORT only and
 * serves the framed protocol of smb_protocol.h to one client at a time (a new client replaces the
 * old one: the launcher and the game are separate processes of the app). Mounted shares outlive
 * clients, so a game start after the launcher needs no new login. It exits 60 s after its last
 * client left, or at once on SHUTDOWN.
 *
 * One libsmb2 context per share, driven asynchronously from one poll() loop; reads are split into
 * the server's maximum read size and up to MAX_CHUNKS_IN_FLIGHT go out per share at once. When a
 * share's session breaks (a NAS that slept, a Wi-Fi drop), the next request connects it again with
 * the stored parameters and re-opens the files it had open by path, so the eboot's handles stay
 * valid. The password stays in this process's memory and is never written or logged. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

#include "smb_protocol.h"

#ifndef TXSM_HELPER_BUILD
#define TXSM_HELPER_BUILD "smb-helper (development build)"
#endif
#ifndef TXSM_LIBRARY
#define TXSM_LIBRARY "libsmb2"
#endif

#define MAX_SHARES 16
#define MAX_HANDLES 512
/* Fix 254b: reads go out as chunks of at most 256 KiB (4 SMB2 credits each), at most 8 per share at
 * once. With 16 chunks of 1 MiB (256 credits) a Windows server stopped answering on the console
 * (1.0.9-work-fix250): libsmb2 waits for credits the server only grants in answers. */
#define CHUNK_BYTES (256u * 1024u)
#define MAX_CHUNKS_IN_FLIGHT 8
/* Fix 254e: read-ahead (reads without TXSM_FLAG_URGENT) takes at most this many of them, so a read
 * the game waits for never queues behind more than 1 MiB of read-ahead; urgent reads are also sent
 * before every queued read-ahead job. */
#define MAX_AHEAD_CHUNKS_IN_FLIGHT 4
/* No answer from the server for this long while reads are out: the session is dropped and made
 * again (the files re-opened by path); TXSM_STALL_SECONDS overrides it for the host check. */
#define STALL_SECONDS 8
#define STATUS_EVERY_SECONDS 10
#define IDLE_EXIT_SECONDS 60
/* Fix 254f: after a failed connection, requests fail at once for this long (was 3 s); NetFs asks
 * again a pause apart until its read's time runs out, so a share back after a Wi-Fi cut is found
 * within about a second. */
#define CONNECT_RETRY_SECONDS 1
/* Fix 254f: a connection (TCP, negotiate, session, tree) not made within this long is dropped and
 * started afresh. libsmb2 times out requests, not the TCP connect: during a Wi-Fi cut a connect kept
 * waiting on the system's SYN retries for 8+ s after the server was back (GTA IV waited 18-19 s on a
 * 10 s cut, 1.0.9-work-fix254e). TXSM_CONNECT_SECONDS overrides it for the host check. */
#define CONNECT_TIMEOUT_SECONDS 5
#define COMMAND_TIMEOUT_SECONDS 10 /* under the eboot's 20 s per read, so a retry still fits */

struct job;

struct share {
  int used;
  uint32_t id;
  char server[TXSM_MAX_STRING + 1], name[TXSM_MAX_STRING + 1], user[TXSM_MAX_STRING + 1];
  char password[TXSM_MAX_STRING + 1], domain[TXSM_MAX_STRING + 1];
  uint8_t security;
  struct smb2_context *ctx;
  int state; /* 0 down, 1 connecting, 2 up */
  time_t failed_at;
  int32_t failed_status;
  char message[256];
  uint32_t max_read;
  uint32_t chunk;            /* bytes per read chunk: min(max_read, CHUNK_BYTES) (fix 254b) */
  long long next_address_ms; /* when to try the next address of the server's name (0: not now) */
  long long connect_started_ms; /* fix 254f: when the connection now being made was started */
  int chunks_in_flight;
  int ahead_in_flight;       /* of those, read-ahead chunks (fix 254e) */
  time_t last_answer;        /* the server's last answer to a read, or when reads started (fix 254b) */
  time_t last_status;        /* the last "waiting" status line (fix 254b) */
  unsigned stalls;           /* sessions dropped for a server that stopped answering (fix 254b) */
  struct job *waiting;      /* jobs that need the share up */
  struct job *chunk_queue;  /* read jobs with chunks not sent yet */
};

struct handle {
  int used;
  uint32_t id;
  int share;
  uint32_t client;
  char *path;
  struct smb2fh *fh;
  uint64_t size, mtime;
  int reopening;
  struct job *waiting; /* reads parked while the file is re-opened */
};

struct job {
  struct job *next;
  uint16_t type;
  uint32_t id;
  uint32_t client;
  int share;
  uint32_t handle;
  char *path;
  uint64_t offset;
  uint32_t length;
  uint8_t *buffer;
  uint32_t chunk, chunks, chunks_sent, chunks_done;
  uint32_t *chunk_got;
  int32_t status;
  struct smb2_stat_64 st;
  int dead; /* the client went away: finish quietly */
  int urgent; /* fix 254e: a READ with TXSM_FLAG_URGENT */
};

struct chunk_ref {
  struct job *job;
  uint32_t index;
  int share;
  uint32_t at;   /* offset in the job's buffer of this request (fix 254b: a chunk may take several) */
  uint32_t want; /* bytes asked for */
  int urgent;    /* fix 254e */
};

static int stall_seconds = STALL_SECONDS;
static int connect_seconds = CONNECT_TIMEOUT_SECONDS; /* fix 254f */

static struct share shares[MAX_SHARES];
static struct handle handles[MAX_HANDLES];
static uint32_t last_handle_id = 0;
static int listen_fd = -1, client_fd = -1;
static uint32_t client_id = 0;
static time_t idle_since = 0;
static int quit = 0;

static long long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* --- client output ---------------------------------------------------------------------------- */

static int send_all(int fd, const uint8_t *p, size_t n) {
  while (n) {
#ifdef MSG_NOSIGNAL
    ssize_t s = send(fd, p, n, MSG_NOSIGNAL);
#else
    ssize_t s = send(fd, p, n, 0);
#endif
    if (s < 0 && errno == EINTR) continue;
    if (s <= 0) return 0;
    p += s;
    n -= (size_t)s;
  }
  return 1;
}

static void drop_client(void);

static void send_frame(uint32_t client, uint16_t type, uint32_t id, const uint8_t *payload, size_t n) {
  uint8_t header[TXSM_HEADER_SIZE];
  if (client_fd < 0 || client != client_id) return;
  txsm_header_write(header, type, id, (uint32_t)n);
  if (!send_all(client_fd, header, sizeof(header)) || (n && !send_all(client_fd, payload, n))) drop_client();
}

static void send_status(uint32_t client, uint16_t type, uint32_t id, int32_t status) {
  uint8_t p[4];
  txsm_cursor c = txsm_cursor_make(p, sizeof(p));
  txsm_put_i32(&c, status);
  send_frame(client, (uint16_t)(type | TXSM_ANSWER), id, p, c.at);
}

/* A log line for the eboot's log (never a password: callers pass names, servers, errors). */
static void say(const char *fmt, ...) {
  char line[512];
  uint8_t p[2 + sizeof(line)];
  va_list args;
  txsm_cursor c;
  va_start(args, fmt);
  vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);
  if (client_fd < 0) {
    fprintf(stderr, "smb-helper: %s\n", line);
    return;
  }
  c = txsm_cursor_make(p, sizeof(p));
  txsm_put_str(&c, line, strlen(line));
  send_frame(client_id, TXSM_LOG, 0, p, c.at);
}

/* --- errors ----------------------------------------------------------------------------------- */

static int32_t map_errno(int error, int connecting) {
  if (error < 0) error = -error;
  switch (error) {
    case EACCES:
    case EPERM: return TXSM_EAUTH;
    case ENOENT: return connecting ? TXSM_ESHARE : TXSM_ENOENT;
    case ENOTDIR: return TXSM_ENOTDIR;
    case EISDIR: return TXSM_EISDIR;
    case ETIMEDOUT: return connecting ? TXSM_EHOST : TXSM_ETIMEDOUT;
    case ECONNREFUSED:
    case EHOSTUNREACH:
    case ENETUNREACH:
    case EHOSTDOWN:
    case EADDRNOTAVAIL: return TXSM_EHOST;
    case ENODEV:
    case ENXIO: return connecting ? TXSM_ESHARE : TXSM_EIO;
    default: return connecting ? TXSM_EHOST : TXSM_EIO;
  }
}

/* libsmb2 reports a bad share and a bad server name through its error text as well. */
static int32_t connect_status(struct smb2_context *ctx, int status) {
  const char *text = ctx ? smb2_get_error(ctx) : "";
  if (text && (strstr(text, "BAD_NETWORK_NAME") || strstr(text, "bad network name"))) return TXSM_ESHARE;
  if (text && (strstr(text, "LOGON_FAILURE") || strstr(text, "ACCESS_DENIED") || strstr(text, "Logon failure")))
    return TXSM_EAUTH;
  if (text && (strstr(text, "resolve") || strstr(text, "getaddrinfo"))) return TXSM_EHOST;
  return map_errno(status, 1);
}

/* --- jobs ------------------------------------------------------------------------------------- */

static void free_job(struct job *j) {
  if (!j) return;
  free(j->path);
  free(j->buffer);
  free(j->chunk_got);
  free(j);
}

static void push(struct job **list, struct job *j) {
  j->next = NULL;
  while (*list) list = &(*list)->next;
  *list = j;
}

static void fail_job(struct job *j, int32_t status) {
  if (!j->dead && j->type == TXSM_MOUNT) {
    /* A refused MOUNT says why, for the share screen's "Test connection". */
    uint8_t p[4 + 2 + 256];
    const char *message = shares[j->share].message;
    size_t n = strlen(message);
    txsm_cursor c = txsm_cursor_make(p, sizeof(p));
    txsm_put_i32(&c, status);
    txsm_put_str(&c, message, n > 250 ? 250 : n);
    send_frame(j->client, TXSM_MOUNT | TXSM_ANSWER, j->id, p, c.at);
  } else if (!j->dead) {
    send_status(j->client, j->type, j->id, status);
  }
  free_job(j);
}

static void fail_list(struct job **list, int32_t status) {
  while (*list) {
    struct job *j = *list;
    *list = j->next;
    fail_job(j, status);
  }
}

static void start_job(struct job *j);
static void connect_share(int s);

/* libsmb2 calls every callback it is given; this one is for closes nobody waits for. */
static void ignore_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  (void)ctx;
  (void)status;
  (void)data;
  (void)cb_data;
}

/* --- shares ----------------------------------------------------------------------------------- */

static int find_share(uint32_t id) {
  int i;
  for (i = 0; i < MAX_SHARES; ++i)
    if (shares[i].used && shares[i].id == id) return i;
  return -1;
}

static void forget_handles_fh(int s) {
  int i;
  for (i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].used && handles[i].share == s) {
      handles[i].fh = NULL; /* the context that owned it is gone; re-opened on the next read */
      handles[i].reopening = 0;
      fail_list(&handles[i].waiting, TXSM_EIO);
    }
}

static void share_down(int s, int32_t status, const char *why) {
  struct share *sh = &shares[s];
  struct smb2_context *ctx = sh->ctx;
  /* A failed connection was already classified by connected_cb (wrong password, no such share,
   * no server); the service call that then fails must not turn it into a plain read error. */
  if (sh->state == -1 && sh->failed_status != TXSM_OK) status = sh->failed_status;
  if (why) say("share %s on %s down: %s", sh->name, sh->server, why);
  /* Marked down first: the callbacks smb2_destroy_context runs (every request in flight ends
   * with SMB2_STATUS_SHUTDOWN) must not send anything new on it. */
  sh->ctx = NULL;
  sh->state = 0;
  sh->next_address_ms = 0;
  sh->failed_at = time(NULL);
  sh->failed_status = status;
  if (ctx) smb2_destroy_context(ctx);
  sh->chunks_in_flight = 0;
  sh->ahead_in_flight = 0;
  forget_handles_fh(s);
  fail_list(&sh->chunk_queue, TXSM_EIO);
  fail_list(&sh->waiting, status);
}

/* Fix 254b: the server stopped answering reads while the connection stays up (seen with a Windows
 * server on the console). The session is dropped without counting as a failed connection, so the
 * eboot's retry connects again at once and the files are re-opened by path. */
static void share_reset(int s, const char *why) {
  ++shares[s].stalls;
  share_down(s, TXSM_EIO, why);
  shares[s].failed_at = 0;
  shares[s].failed_status = TXSM_OK;
}

static int queued_jobs(const struct job *list) {
  int n = 0;
  for (; list; list = list->next) ++n;
  return n;
}

/* Fix 254b: what a share with reads out is waiting for, and its stall check. */
static void watch_share(int s) {
  struct share *sh = &shares[s];
  const time_t now = time(NULL);
  long quiet;
  if (sh->state != 2 || !sh->ctx || sh->chunks_in_flight <= 0) return;
  quiet = (long)(now - sh->last_answer);
  if (quiet >= 3 && now - sh->last_status >= STATUS_EVERY_SECONDS) {
    sh->last_status = now;
    say("share %s on %s waiting: %d reads out, %d reads queued, no answer for %ld s (socket events %d, stalls so far %u)",
        sh->name, sh->server, sh->chunks_in_flight, queued_jobs(sh->chunk_queue), quiet,
        smb2_which_events(sh->ctx), sh->stalls);
  }
  if (quiet >= stall_seconds) {
    char why[200];
    snprintf(why, sizeof(why), "no answer to %d reads for %ld s with the connection up; connecting again",
             sh->chunks_in_flight, quiet);
    share_reset(s, why);
  }
}

static void connected_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  int s = (int)(intptr_t)cb_data;
  struct share *sh = &shares[s];
  struct job *list;
  (void)data;
  if (!sh->used || sh->ctx != ctx) return;
  if (status != 0) {
    int32_t mapped = connect_status(ctx, status);
    snprintf(sh->message, sizeof(sh->message), "%s", smb2_get_error(ctx));
    say("share %s on %s not connected: %s (%s)", sh->name, sh->server, txsm_status_text(mapped), sh->message);
    /* Not from inside libsmb2's callback: mark it, the loop tears it down. */
    sh->state = -1;
    sh->failed_status = mapped;
    return;
  }
  sh->state = 2;
  sh->message[0] = 0;
  sh->max_read = smb2_get_max_read_size(ctx);
  if (sh->max_read == 0 || sh->max_read > TXSM_MAX_READ) sh->max_read = TXSM_MAX_READ;
  if (sh->max_read < 65536) sh->max_read = 65536;
  sh->chunk = sh->max_read < CHUNK_BYTES ? sh->max_read : CHUNK_BYTES;
  sh->last_answer = time(NULL);
  say("share %s on %s connected (server reads up to %u KiB; %u KiB chunks, %d at once)", sh->name, sh->server,
      sh->max_read / 1024, sh->chunk / 1024, MAX_CHUNKS_IN_FLIGHT);
  list = sh->waiting;
  sh->waiting = NULL;
  while (list) {
    struct job *j = list;
    list = j->next;
    start_job(j);
  }
}

static void connect_share(int s) {
  struct share *sh = &shares[s];
  if (sh->state != 0) return;
  sh->ctx = smb2_init_context();
  if (!sh->ctx) {
    share_down(s, TXSM_EIO, "out of memory");
    return;
  }
  smb2_set_timeout(sh->ctx, COMMAND_TIMEOUT_SECONDS);
  smb2_set_authentication(sh->ctx, SMB2_SEC_NTLMSSP);
  smb2_set_version(sh->ctx, SMB2_VERSION_ANY);
  if (sh->domain[0]) smb2_set_domain(sh->ctx, sh->domain);
  smb2_set_password(sh->ctx, sh->password);
  smb2_set_security_mode(sh->ctx, sh->security == TXSM_SECURITY_AUTO ? SMB2_NEGOTIATE_SIGNING_ENABLED
                                                                     : SMB2_NEGOTIATE_SIGNING_REQUIRED);
  if (sh->security == TXSM_SECURITY_ENCRYPT) smb2_set_seal(sh->ctx, 1);
  sh->state = 1;
  sh->connect_started_ms = now_ms(); /* fix 254f */
  if (smb2_connect_share_async(sh->ctx, sh->server, sh->name, sh->user[0] ? sh->user : "Guest", connected_cb,
                               (void *)(intptr_t)s) < 0) {
    snprintf(sh->message, sizeof(sh->message), "%s", smb2_get_error(sh->ctx));
    share_down(s, connect_status(sh->ctx, -EIO), sh->message);
  }
}

/* Runs `j` now if its share is up, or after it connects. */
static void need_share(struct job *j) {
  struct share *sh = &shares[j->share];
  if (sh->state == 2) {
    start_job(j);
    return;
  }
  if (sh->state == 0 && sh->failed_at && time(NULL) - sh->failed_at < CONNECT_RETRY_SECONDS &&
      j->type != TXSM_MOUNT) {
    fail_job(j, sh->failed_status ? sh->failed_status : TXSM_EHOST);
    return;
  }
  push(&sh->waiting, j);
  connect_share(j->share);
}

/* --- requests --------------------------------------------------------------------------------- */

static void answer_stat(struct job *j) {
  uint8_t p[32];
  txsm_cursor c = txsm_cursor_make(p, sizeof(p));
  txsm_put_i32(&c, TXSM_OK);
  txsm_put_u8(&c, j->st.smb2_type == SMB2_TYPE_DIRECTORY ? TXSM_KIND_DIR : TXSM_KIND_FILE);
  txsm_put_u64(&c, j->st.smb2_type == SMB2_TYPE_DIRECTORY ? 0 : j->st.smb2_size);
  txsm_put_u64(&c, j->st.smb2_mtime);
  if (!j->dead) send_frame(j->client, TXSM_STAT | TXSM_ANSWER, j->id, p, c.at);
}

static void stat_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  struct job *j = cb_data;
  (void)ctx;
  (void)data;
  if (status < 0)
    fail_job(j, map_errno(status, 0));
  else {
    answer_stat(j);
    free_job(j);
  }
}

static void opendir_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  struct job *j = cb_data;
  struct smb2dir *dir = data;
  struct smb2dirent *ent;
  uint8_t *p;
  size_t cap = TXSM_MAX_PAYLOAD;
  txsm_cursor c;
  uint32_t count = 0;
  size_t count_at, truncated_at;
  if (status < 0) {
    fail_job(j, map_errno(status, 0));
    return;
  }
  p = malloc(cap);
  if (!p) {
    smb2_closedir(ctx, dir);
    fail_job(j, TXSM_EBUSY);
    return;
  }
  c = txsm_cursor_make(p, cap);
  txsm_put_i32(&c, TXSM_OK);
  truncated_at = c.at;
  txsm_put_u8(&c, 0);
  count_at = c.at;
  txsm_put_u32(&c, 0);
  while ((ent = smb2_readdir(ctx, dir)) != NULL) {
    size_t n = strlen(ent->name), before = c.at;
    if (!strcmp(ent->name, ".") || !strcmp(ent->name, "..") || n == 0 || n > TXSM_MAX_STRING) continue;
    if (count >= TXSM_MAX_LIST || c.at + 2 + n + 17 > cap) {
      p[truncated_at] = 1;
      break;
    }
    txsm_put_str(&c, ent->name, n);
    txsm_put_u8(&c, ent->st.smb2_type == SMB2_TYPE_DIRECTORY ? TXSM_KIND_DIR : TXSM_KIND_FILE);
    txsm_put_u64(&c, ent->st.smb2_type == SMB2_TYPE_DIRECTORY ? 0 : ent->st.smb2_size);
    txsm_put_u64(&c, ent->st.smb2_mtime);
    if (!c.ok) {
      c.ok = 1;
      c.at = before;
      p[truncated_at] = 1;
      break;
    }
    ++count;
  }
  smb2_closedir(ctx, dir);
  {
    txsm_cursor k = txsm_cursor_make(p + count_at, 4);
    txsm_put_u32(&k, count);
  }
  if (!j->dead) send_frame(j->client, TXSM_LIST | TXSM_ANSWER, j->id, p, c.at);
  free(p);
  free_job(j);
}

static int new_handle(void) {
  int i;
  for (i = 0; i < MAX_HANDLES; ++i)
    if (!handles[i].used) return i;
  return -1;
}

static int find_handle(uint32_t id) {
  int i;
  for (i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].used && handles[i].id == id) return i;
  return -1;
}

static void open_fstat_cb(struct smb2_context *ctx, int status, void *data, void *cb_data);

static void open_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  struct job *j = cb_data;
  struct smb2fh *fh = data;
  int h;
  if (status < 0) {
    fail_job(j, map_errno(status, 0));
    return;
  }
  h = new_handle();
  if (h < 0) {
    smb2_close_async(ctx, fh, ignore_cb, NULL);
    fail_job(j, TXSM_EBUSY);
    return;
  }
  memset(&handles[h], 0, sizeof(handles[h]));
  handles[h].used = 1;
  handles[h].id = ++last_handle_id ? last_handle_id : ++last_handle_id;
  handles[h].share = j->share;
  handles[h].client = j->client;
  handles[h].fh = fh;
  handles[h].path = j->path;
  j->path = NULL;
  j->handle = handles[h].id;
  if (smb2_fstat_async(ctx, fh, &j->st, open_fstat_cb, j) < 0) {
    fail_job(j, TXSM_EIO);
  }
}

static void open_fstat_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  struct job *j = cb_data;
  int h = find_handle(j->handle);
  uint8_t p[32];
  txsm_cursor c = txsm_cursor_make(p, sizeof(p));
  (void)ctx;
  (void)data;
  if (h < 0) {
    fail_job(j, TXSM_EBADHANDLE);
    return;
  }
  if (status < 0 || j->st.smb2_type == SMB2_TYPE_DIRECTORY) {
    int32_t s = status < 0 ? map_errno(status, 0) : TXSM_EISDIR;
    if (handles[h].fh && shares[handles[h].share].ctx) smb2_close_async(shares[handles[h].share].ctx, handles[h].fh, ignore_cb, NULL);
    free(handles[h].path);
    memset(&handles[h], 0, sizeof(handles[h]));
    fail_job(j, s);
    return;
  }
  handles[h].size = j->st.smb2_size;
  handles[h].mtime = j->st.smb2_mtime;
  txsm_put_i32(&c, TXSM_OK);
  txsm_put_u32(&c, handles[h].id);
  txsm_put_u64(&c, handles[h].size);
  txsm_put_u64(&c, handles[h].mtime);
  if (!j->dead) send_frame(j->client, TXSM_OPEN | TXSM_ANSWER, j->id, p, c.at);
  free_job(j);
}

static void pump_chunks(int s);

static void finish_read(struct job *j) {
  uint32_t i, got = 0;
  int32_t status = j->status;
  /* start_read cut the length to the file's end, and chunk_cb completes every short read, so
   * a finished job has all its bytes; anything else is an error, never a quiet short answer. */
  for (i = 0; i < j->chunks; ++i) got += j->chunk_got[i];
  if (status == TXSM_OK && got != j->length) status = TXSM_EIO;
  if (status != TXSM_OK) {
    fail_job(j, status);
    return;
  }
  if (!j->dead) {
    uint8_t head[TXSM_HEADER_SIZE + 8];
    txsm_cursor c = txsm_cursor_make(head + TXSM_HEADER_SIZE, 8);
    txsm_put_i32(&c, TXSM_OK);
    txsm_put_u32(&c, got);
    txsm_header_write(head, TXSM_READ | TXSM_ANSWER, j->id, 8 + got);
    if (client_fd >= 0 && j->client == client_id &&
        !(send_all(client_fd, head, sizeof(head)) && send_all(client_fd, j->buffer, got)))
      drop_client();
  }
  free_job(j);
}

static int send_chunk(int s, struct job *j, uint32_t index, uint32_t at, uint32_t want);

static void chunk_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  struct chunk_ref *ref = cb_data;
  struct job *j = ref->job;
  const int s = ref->share;
  const uint32_t index = ref->index, at = ref->at, want = ref->want;
  const int urgent = ref->urgent;
  (void)ctx;
  (void)data; /* struct smb2_read_cb_data: the arguments of smb2_pread_async */
  free(ref);
  if (shares[s].chunks_in_flight > 0) --shares[s].chunks_in_flight;
  if (!urgent && shares[s].ahead_in_flight > 0) --shares[s].ahead_in_flight;
  if (status >= 0) shares[s].last_answer = time(NULL);
  if (status < 0) {
    if (j->status == TXSM_OK) j->status = map_errno(status, 0);
  } else if (status == 0 && want > 0) {
    if (j->status == TXSM_OK) j->status = TXSM_EIO; /* nothing read inside the file */
  } else {
    j->chunk_got[index] += (uint32_t)status; /* the count read */
    /* Fix 254b: libsmb2 reads less than asked when the server granted few credits. That is not
     * the end of the file (start_read cut the job to it): ask for the rest of this chunk. */
    if ((uint32_t)status < want && j->status == TXSM_OK && shares[s].state == 2 &&
        send_chunk(s, j, index, at + (uint32_t)status, want - (uint32_t)status) == 0)
      return;
    if ((uint32_t)status < want && j->status == TXSM_OK) j->status = TXSM_EIO;
  }
  ++j->chunks_done;
  /* Finished when every chunk went out and came back; a job still queued has more to send. */
  if (j->chunks_sent == j->chunks && j->chunks_done == j->chunks) finish_read(j);
  if (shares[s].used && shares[s].state == 2) pump_chunks(s);
}

/* One read request of a chunk (or of the rest of one). 0 when it went out, -1 when not (the
 * handle is gone or libsmb2 refused it). */
static int send_chunk(int s, struct job *j, uint32_t index, uint32_t at, uint32_t want) {
  struct share *sh = &shares[s];
  int h = find_handle(j->handle);
  struct chunk_ref *ref;
  if (h < 0 || !handles[h].fh || !sh->ctx) return -1;
  ref = malloc(sizeof(*ref));
  if (!ref) return -1;
  ref->job = j;
  ref->index = index;
  ref->share = s;
  ref->at = at;
  ref->want = want;
  ref->urgent = j->urgent;
  if (smb2_pread_async(sh->ctx, handles[h].fh, j->buffer + at, want, j->offset + at, chunk_cb, ref) < 0) {
    free(ref);
    return -1;
  }
  /* The stall clock starts when reads go out after a quiet time. */
  if (sh->chunks_in_flight == 0) sh->last_answer = time(NULL);
  ++sh->chunks_in_flight;
  if (!j->urgent) ++sh->ahead_in_flight;
  return 0;
}

static void pump_chunks(int s) {
  struct share *sh = &shares[s];
  while (sh->chunk_queue && sh->chunks_in_flight < MAX_CHUNKS_IN_FLIGHT && sh->state == 2) {
    struct job *j = sh->chunk_queue;
    int h;
    uint32_t index = j->chunks_sent;
    uint32_t at = index * sh->chunk;
    uint32_t n = j->length - at < sh->chunk ? j->length - at : sh->chunk;
    /* Fix 254e: urgent jobs are queued first, so a read-ahead job at the head means none waits. */
    if (!j->urgent && sh->ahead_in_flight >= MAX_AHEAD_CHUNKS_IN_FLIGHT) break;
    h = find_handle(j->handle);
    if (h < 0 || !handles[h].fh || send_chunk(s, j, index, at, n) != 0) {
      /* The handle went away (closed, or its session broke) between queueing and sending, or
       * libsmb2 refused the request. */
      sh->chunk_queue = j->next;
      j->status = h < 0 ? TXSM_EBADHANDLE : TXSM_EIO;
      j->chunks = j->chunks_sent;
      if (j->chunks_done >= j->chunks) finish_read(j);
      continue;
    }
    if (++j->chunks_sent == j->chunks) sh->chunk_queue = j->next;
  }
}

static void reopen_cb(struct smb2_context *ctx, int status, void *data, void *cb_data);

static void start_read(struct job *j) {
  int h = find_handle(j->handle);
  struct share *sh = &shares[j->share];
  if (h < 0) {
    fail_job(j, TXSM_EBADHANDLE);
    return;
  }
  if (!handles[h].fh) {
    /* Re-open by path after a broken session; reads wait on the handle meanwhile. */
    push(&handles[h].waiting, j);
    if (!handles[h].reopening) {
      handles[h].reopening = 1;
      if (smb2_open_async(sh->ctx, handles[h].path, O_RDONLY, reopen_cb, (void *)(intptr_t)handles[h].id) < 0) {
        handles[h].reopening = 0;
        fail_list(&handles[h].waiting, TXSM_EIO);
      }
    }
    return;
  }
  if (j->offset >= handles[h].size || j->length == 0) {
    j->chunks = 0;
    j->buffer = malloc(1);
    finish_read(j);
    return;
  }
  if (j->offset + j->length > handles[h].size) j->length = (uint32_t)(handles[h].size - j->offset);
  j->chunks = (j->length + sh->chunk - 1) / sh->chunk;
  j->buffer = malloc(j->length);
  j->chunk_got = calloc(j->chunks, sizeof(uint32_t));
  if (!j->buffer || !j->chunk_got) {
    fail_job(j, TXSM_EBUSY);
    return;
  }
  if (j->urgent) {
    /* Fix 254e: after the urgent jobs already queued, before every read-ahead job (one partly sent
     * just goes on later). */
    struct job **at = &sh->chunk_queue;
    while (*at && (*at)->urgent) at = &(*at)->next;
    j->next = *at;
    *at = j;
  } else {
    push(&sh->chunk_queue, j);
  }
  pump_chunks(j->share);
}

static void reopen_cb(struct smb2_context *ctx, int status, void *data, void *cb_data) {
  int h = find_handle((uint32_t)(intptr_t)cb_data);
  struct job *list;
  if (h < 0) {
    if (status >= 0 && data) smb2_close_async(ctx, data, ignore_cb, NULL);
    return;
  }
  handles[h].reopening = 0;
  if (status < 0) {
    say("re-opening a file on share %s failed: %s", shares[handles[h].share].name, smb2_get_error(ctx));
    fail_list(&handles[h].waiting, map_errno(status, 0));
    return;
  }
  handles[h].fh = data;
  list = handles[h].waiting;
  handles[h].waiting = NULL;
  while (list) {
    struct job *j = list;
    list = j->next;
    start_read(j);
  }
}

static void start_job(struct job *j) {
  struct share *sh = &shares[j->share];
  switch (j->type) {
    case TXSM_MOUNT:
      send_status(j->client, TXSM_MOUNT, j->id, TXSM_OK);
      free_job(j);
      return;
    case TXSM_STAT:
      if (!j->path[0]) {
        memset(&j->st, 0, sizeof(j->st));
        j->st.smb2_type = SMB2_TYPE_DIRECTORY;
        answer_stat(j);
        free_job(j);
      } else if (smb2_stat_async(sh->ctx, j->path, &j->st, stat_cb, j) < 0) {
        fail_job(j, TXSM_EIO);
      }
      return;
    case TXSM_LIST:
      if (smb2_opendir_async(sh->ctx, j->path, opendir_cb, j) < 0) fail_job(j, TXSM_EIO);
      return;
    case TXSM_OPEN:
      if (smb2_open_async(sh->ctx, j->path, O_RDONLY, open_cb, j) < 0) fail_job(j, TXSM_EIO);
      return;
    case TXSM_READ:
      start_read(j);
      return;
    default:
      fail_job(j, TXSM_EPROTO);
  }
}

/* --- request parsing -------------------------------------------------------------------------- */

static int copy_str(txsm_cursor *c, char *out) {
  const char *s;
  size_t n = txsm_get_str(c, &s);
  if (!c->ok) return 0;
  memcpy(out, s, n);
  out[n] = 0;
  return memchr(out, 0, n) == NULL;
}

static void on_mount(uint32_t id, txsm_cursor *c) {
  struct share next;
  int s, free_slot = -1;
  struct job *j;
  memset(&next, 0, sizeof(next));
  next.id = txsm_get_u32(c);
  if (!copy_str(c, next.server) || !copy_str(c, next.name) || !copy_str(c, next.user) ||
      !copy_str(c, next.password) || !copy_str(c, next.domain)) {
    send_status(client_id, TXSM_MOUNT, id, TXSM_EPROTO);
    return;
  }
  next.security = txsm_get_u8(c);
  if (!c->ok || !next.server[0] || !next.name[0] || next.security > TXSM_SECURITY_ENCRYPT) {
    send_status(client_id, TXSM_MOUNT, id, TXSM_EPROTO);
    return;
  }
  s = find_share(next.id);
  if (s >= 0) {
    struct share *sh = &shares[s];
    const int same = !strcmp(sh->server, next.server) && !strcmp(sh->name, next.name) && !strcmp(sh->user, next.user) &&
                     !strcmp(sh->password, next.password) && !strcmp(sh->domain, next.domain) &&
                     sh->security == next.security;
    if (!same) {
      share_down(s, TXSM_ENOTMOUNTED, NULL);
      memset(sh->password, 0, sizeof(sh->password));
      sh->used = 0;
      s = -1;
    } else if (sh->state == 0) {
      sh->failed_at = 0; /* a MOUNT always tries again */
    }
  }
  if (s < 0) {
    for (s = 0; s < MAX_SHARES; ++s)
      if (!shares[s].used) {
        free_slot = s;
        break;
      }
    if (free_slot < 0) {
      send_status(client_id, TXSM_MOUNT, id, TXSM_EBUSY);
      return;
    }
    s = free_slot;
    shares[s] = next;
    shares[s].used = 1;
  }
  memset(next.password, 0, sizeof(next.password));
  j = calloc(1, sizeof(*j));
  if (!j) {
    send_status(client_id, TXSM_MOUNT, id, TXSM_EBUSY);
    return;
  }
  j->type = TXSM_MOUNT;
  j->id = id;
  j->client = client_id;
  j->share = s;
  if (shares[s].state == 2) {
    start_job(j);
    return;
  }
  push(&shares[s].waiting, j);
  connect_share(s);
}

static void on_path_request(uint16_t type, uint32_t id, txsm_cursor *c) {
  uint32_t share_id = txsm_get_u32(c);
  const char *path;
  size_t n = txsm_get_str(c, &path);
  int s;
  struct job *j;
  if (!c->ok || !txsm_path_ok(path, n)) {
    send_status(client_id, type, id, TXSM_EPROTO);
    return;
  }
  s = find_share(share_id);
  if (s < 0) {
    send_status(client_id, type, id, TXSM_ENOTMOUNTED);
    return;
  }
  j = calloc(1, sizeof(*j));
  if (j) j->path = malloc(n + 1);
  if (!j || !j->path) {
    free(j);
    send_status(client_id, type, id, TXSM_EBUSY);
    return;
  }
  memcpy(j->path, path, n);
  j->path[n] = 0;
  j->type = type;
  j->id = id;
  j->client = client_id;
  j->share = s;
  need_share(j);
}

static void on_read(uint32_t id, uint16_t flags, txsm_cursor *c) {
  uint32_t handle = txsm_get_u32(c);
  uint64_t offset = txsm_get_u64(c);
  uint32_t length = txsm_get_u32(c);
  int h;
  struct job *j;
  if (!c->ok) {
    send_status(client_id, TXSM_READ, id, TXSM_EPROTO);
    return;
  }
  if (length > TXSM_MAX_READ) {
    send_status(client_id, TXSM_READ, id, TXSM_ETOOBIG);
    return;
  }
  h = find_handle(handle);
  if (h < 0) {
    send_status(client_id, TXSM_READ, id, TXSM_EBADHANDLE);
    return;
  }
  j = calloc(1, sizeof(*j));
  if (!j) {
    send_status(client_id, TXSM_READ, id, TXSM_EBUSY);
    return;
  }
  j->type = TXSM_READ;
  j->id = id;
  j->client = client_id;
  j->share = handles[h].share;
  j->handle = handle;
  j->offset = offset;
  j->length = length;
  j->urgent = (flags & TXSM_FLAG_URGENT) != 0;
  need_share(j);
}

/* Fix 254h: a game read now waits for bytes asked for earlier as read-ahead. The read-ahead jobs
 * that cover them become urgent: queued ones move behind the urgent jobs already queued and in front
 * of every other read-ahead job (a partly sent one sends its other chunks first); parked ones (share
 * down, file being re-opened) go out urgent later. Chunks already at the server stay where they are. */
static int overlaps(const struct job *j, uint32_t handle, uint64_t offset, uint32_t length) {
  return j->type == TXSM_READ && !j->urgent && !j->dead && j->handle == handle && j->offset < offset + length &&
         offset < j->offset + j->length;
}

static int promote_list(struct job *list, uint32_t handle, uint64_t offset, uint32_t length) {
  int n = 0;
  for (; list; list = list->next)
    if (overlaps(list, handle, offset, length)) {
      list->urgent = 1;
      ++n;
    }
  return n;
}

static int promote(uint32_t handle, uint64_t offset, uint32_t length) {
  int s, i, n = 0;
  for (i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].used && handles[i].id == handle) n += promote_list(handles[i].waiting, handle, offset, length);
  for (s = 0; s < MAX_SHARES; ++s) {
    struct share *sh = &shares[s];
    struct job *moved = NULL, **moved_tail = &moved, **at = &sh->chunk_queue, **front;
    n += promote_list(sh->waiting, handle, offset, length);
    while (*at) {
      struct job *j = *at;
      if (overlaps(j, handle, offset, length)) {
        *at = j->next; /* out of the queue, order kept */
        j->urgent = 1;
        j->next = NULL;
        *moved_tail = j;
        moved_tail = &j->next;
        ++n;
      } else {
        at = &j->next;
      }
    }
    if (!moved) continue;
    front = &sh->chunk_queue;
    while (*front && (*front)->urgent) front = &(*front)->next;
    *moved_tail = *front;
    *front = moved;
    pump_chunks(s);
  }
  return n;
}

static void on_promote(uint32_t id, txsm_cursor *c) {
  const uint32_t handle = txsm_get_u32(c);
  const uint64_t offset = txsm_get_u64(c);
  const uint32_t length = txsm_get_u32(c);
  if (!c->ok) {
    send_status(client_id, TXSM_PROMOTE, id, TXSM_EPROTO);
    return;
  }
  promote(handle, offset, length);
  send_status(client_id, TXSM_PROMOTE, id, TXSM_OK);
}

static void close_handle(int h) {
  struct share *sh = &shares[handles[h].share];
  if (handles[h].fh && sh->ctx && sh->state == 2) smb2_close_async(sh->ctx, handles[h].fh, ignore_cb, NULL);
  fail_list(&handles[h].waiting, TXSM_EBADHANDLE);
  free(handles[h].path);
  memset(&handles[h], 0, sizeof(handles[h]));
}

static void on_close(uint32_t id, txsm_cursor *c) {
  uint32_t handle = txsm_get_u32(c);
  int h = c->ok ? find_handle(handle) : -1;
  if (h >= 0) close_handle(h);
  send_status(client_id, TXSM_CLOSE, id, h >= 0 ? TXSM_OK : TXSM_EBADHANDLE);
}

static void on_hello(uint32_t id, txsm_cursor *c) {
  uint32_t version = txsm_get_u32(c);
  const char *build;
  size_t n = txsm_get_str(c, &build);
  uint8_t p[600];
  txsm_cursor a = txsm_cursor_make(p, sizeof(p));
  txsm_put_i32(&a, version == TXSM_VERSION && c->ok ? TXSM_OK : TXSM_EVERSION);
  txsm_put_u32(&a, TXSM_VERSION);
  txsm_put_str(&a, TXSM_HELPER_BUILD, strlen(TXSM_HELPER_BUILD));
  txsm_put_str(&a, TXSM_LIBRARY, strlen(TXSM_LIBRARY));
  send_frame(client_id, TXSM_HELLO | TXSM_ANSWER, id, p, a.at);
  if (c->ok) say("client connected (%.*s)", (int)(n > 120 ? 120 : n), build);
}

static void handle_request(const txsm_header *h, uint8_t *payload) {
  txsm_cursor c = txsm_cursor_make(payload, h->length);
  switch (h->type) {
    case TXSM_HELLO: on_hello(h->id, &c); break;
    case TXSM_MOUNT: on_mount(h->id, &c); break;
    case TXSM_UNMOUNT: {
      int s = find_share(txsm_get_u32(&c));
      if (s >= 0) {
        int i;
        for (i = 0; i < MAX_HANDLES; ++i)
          if (handles[i].used && handles[i].share == s) close_handle(i);
        share_down(s, TXSM_ENOTMOUNTED, NULL);
        memset(&shares[s], 0, sizeof(shares[s]));
      }
      send_status(client_id, TXSM_UNMOUNT, h->id, TXSM_OK);
      break;
    }
    case TXSM_STAT:
    case TXSM_LIST:
    case TXSM_OPEN: on_path_request(h->type, h->id, &c); break;
    case TXSM_READ: on_read(h->id, h->flags, &c); break;
    case TXSM_CLOSE: on_close(h->id, &c); break;
    case TXSM_PROMOTE: on_promote(h->id, &c); break; /* fix 254h */
    case TXSM_PING: send_status(client_id, TXSM_PING, h->id, TXSM_OK); break;
    case TXSM_SHUTDOWN:
      send_status(client_id, TXSM_SHUTDOWN, h->id, TXSM_OK);
      quit = 1;
      break;
    default: send_status(client_id, h->type, h->id, TXSM_EPROTO); break;
  }
}

/* --- clients ---------------------------------------------------------------------------------- */

static uint8_t in_header[TXSM_HEADER_SIZE];
static uint8_t *in_payload = NULL;
static size_t in_have = 0, in_need = TXSM_HEADER_SIZE;
static int in_body = 0;
static txsm_header in_h;

static void mark_dead(struct job *list) {
  for (; list; list = list->next) list->dead = 1;
}

static void drop_client(void) {
  int i;
  if (client_fd < 0) return;
  close(client_fd);
  client_fd = -1;
  /* Its open files are closed; jobs still running finish quietly. */
  for (i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].used && handles[i].client == client_id) {
      mark_dead(handles[i].waiting);
      close_handle(i);
    }
  for (i = 0; i < MAX_SHARES; ++i) {
    mark_dead(shares[i].waiting);
    mark_dead(shares[i].chunk_queue);
  }
  free(in_payload);
  in_payload = NULL;
  in_have = 0;
  in_need = TXSM_HEADER_SIZE;
  in_body = 0;
  idle_since = time(NULL);
}

static void accept_client(void) {
  int fd = accept(listen_fd, NULL, NULL), one = 1;
  if (fd < 0) return;
  if (client_fd >= 0) {
    say("a new client replaces this one");
    drop_client();
  }
  client_fd = fd;
  ++client_id;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  {
    /* Fix 254b: an answer the eboot does not take within 15 s drops that client instead of
     * blocking this loop (and every share's reads) for good. */
    struct timeval tv;
    tv.tv_sec = 15;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  }
#ifdef SO_NOSIGPIPE
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

static void read_client(void) {
  uint8_t *target = in_body ? in_payload : in_header;
  ssize_t got = recv(client_fd, target + in_have, in_need - in_have, 0);
  if (got < 0 && (errno == EINTR || errno == EAGAIN)) return;
  if (got <= 0) {
    drop_client();
    return;
  }
  in_have += (size_t)got;
  if (in_have < in_need) return;
  if (!in_body) {
    if (!txsm_header_read(in_header, &in_h) || (in_h.type & TXSM_ANSWER)) {
      say("malformed request; closing the connection");
      drop_client();
      return;
    }
    in_have = 0;
    if (in_h.length) {
      in_payload = malloc(in_h.length);
      if (!in_payload) {
        drop_client();
        return;
      }
      in_need = in_h.length;
      in_body = 1;
      return;
    }
  }
  {
    uint8_t *payload = in_payload;
    txsm_header h = in_h;
    in_payload = NULL;
    in_body = 0;
    in_have = 0;
    in_need = TXSM_HEADER_SIZE;
    handle_request(&h, payload);
    free(payload);
  }
}

/* --- main loop -------------------------------------------------------------------------------- */

static int open_listener(void) {
  struct sockaddr_in a;
  int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  if (fd < 0) return -1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(TXSM_PORT);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* never reachable from the network */
  if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 4) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  if (getenv("TXSM_STALL_SECONDS")) {
    const int seconds = atoi(getenv("TXSM_STALL_SECONDS"));
    if (seconds >= 1 && seconds <= 600) stall_seconds = seconds;
  }
  if (getenv("TXSM_CONNECT_SECONDS")) { /* fix 254f */
    const int seconds = atoi(getenv("TXSM_CONNECT_SECONDS"));
    if (seconds >= 1 && seconds <= 600) connect_seconds = seconds;
  }
  listen_fd = open_listener();
  if (listen_fd < 0) {
    fprintf(stderr, "smb-helper: port %d is taken (another helper runs); exiting\n", TXSM_PORT);
    return 1;
  }
  idle_since = time(NULL);
  while (!quit) {
    struct pollfd fds[2 + MAX_SHARES * 4];
    int owners[2 + MAX_SHARES * 4];
    int n = 0, i, timeout = 250;
    fds[n].fd = listen_fd;
    fds[n].events = POLLIN;
    owners[n++] = -1;
    if (client_fd >= 0) {
      fds[n].fd = client_fd;
      fds[n].events = POLLIN;
      owners[n++] = -2;
    }
    for (i = 0; i < MAX_SHARES; ++i) {
      size_t count = 0, k;
      int connect_timeout = -1;
      const t_socket *list;
      if (!shares[i].used || !shares[i].ctx || shares[i].state <= 0) continue;
      list = smb2_get_fds(shares[i].ctx, &count, &connect_timeout);
      for (k = 0; k < count && k < 4; ++k) {
        fds[n].fd = list[k];
        fds[n].events = (short)smb2_which_events(shares[i].ctx);
        owners[n++] = i;
      }
      /* While connecting to a name with several addresses, libsmb2 wants smb2_service_fd(-1)
       * once its timeout passed, to try the next address (RFC 8305); never sooner. */
      if (connect_timeout < 0) {
        shares[i].next_address_ms = 0;
      } else {
        if (!shares[i].next_address_ms) shares[i].next_address_ms = now_ms() + connect_timeout;
        if (connect_timeout < timeout) timeout = connect_timeout;
      }
    }
    if (poll(fds, (nfds_t)n, timeout) < 0 && errno != EINTR) break;
    for (i = 0; i < n; ++i) {
      if (owners[i] == -1) {
        if (fds[i].revents & POLLIN) accept_client();
      } else if (owners[i] == -2) {
        if (client_fd >= 0 && fds[i].fd == client_fd && (fds[i].revents & (POLLIN | POLLHUP | POLLERR))) read_client();
      } else {
        int s = owners[i];
        if (shares[s].ctx && shares[s].state > 0 && fds[i].revents &&
            smb2_service_fd(shares[s].ctx, fds[i].fd, fds[i].revents) < 0)
          share_down(s, TXSM_EIO, smb2_get_error(shares[s].ctx));
      }
    }
    /* Timeouts (libsmb2 wants a service call each second) and connections that failed. */
    for (i = 0; i < MAX_SHARES; ++i) {
      if (!shares[i].used) continue;
      if (shares[i].state == -1) {
        share_down(i, shares[i].failed_status, NULL);
        continue;
      }
      if (!shares[i].ctx || shares[i].state <= 0) continue;
      /* Fix 254f: a connection that hangs (the server unreachable for a while) is started afresh. */
      if (shares[i].state == 1 && now_ms() - shares[i].connect_started_ms >= (long long)connect_seconds * 1000) {
        char why[120];
        snprintf(why, sizeof(why), "no connection within %d s", connect_seconds);
        snprintf(shares[i].message, sizeof(shares[i].message), "%s", why);
        share_down(i, TXSM_EHOST, why);
        continue;
      }
      if (shares[i].next_address_ms && now_ms() >= shares[i].next_address_ms) {
        shares[i].next_address_ms = 0;
        if (smb2_service_fd(shares[i].ctx, -1, 0) < 0) {
          share_down(i, TXSM_EHOST, smb2_get_error(shares[i].ctx));
          continue;
        }
      }
      /* With no events: only the command timeouts (smb2_set_timeout) are looked at. */
      if (shares[i].ctx && shares[i].state > 0 && smb2_service(shares[i].ctx, 0) < 0) {
        share_down(i, TXSM_EIO, smb2_get_error(shares[i].ctx));
        continue;
      }
      watch_share(i);  /* fix 254b */
    }
    if (client_fd < 0 && time(NULL) - idle_since >= IDLE_EXIT_SECONDS) break;
  }
  for (int i = 0; i < MAX_SHARES; ++i)
    if (shares[i].used) {
      if (shares[i].ctx) smb2_destroy_context(shares[i].ctx);
      memset(shares[i].password, 0, sizeof(shares[i].password));
    }
  if (client_fd >= 0) close(client_fd);
  close(listen_fd);
  return 0;
}
