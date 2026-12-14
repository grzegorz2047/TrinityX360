// SPDX-License-Identifier: MIT
// disc-helper.elf: optional user-loaded PS5 test payload serving /dev/cd0../dev/cd7 over
// 127.0.0.1:9302 for TrinityX360 (fix 237, issue #7), matching the disc_relay protocol
// observed in official PS5X360 v1.0.2 (reconstructed/disc_relay.hpp and core
// mapped_memory_posix.cc).
//
// Wire protocol (little-endian, TCP 127.0.0.1:9302):
//   * 'L' (1 byte):
//       -> u32 count (<= 8), followed by count x (u8 drive_index, u64 media_bytes)
//   * 'R' + u8 drive + u64 offset + u32 length (14 bytes total):
//       offset and length must be 2048-byte aligned, length <= 1 MiB.
//       -> u32 status (0 = OK, else errno; connection stays open on non-zero status),
//          followed by length bytes when status == 0.
//
// Drive-handle policy (eject safety on FreeBSD cd(4)):
//   * 'L' probes each /dev/cdN and closes it immediately before replying;
//   * 'R' opens /dev/cdN lazily and releases it as soon as all clients disconnect or the
//     drive has been idle for IDLE_CLOSE_MS (2000 ms), avoiding PR_PREVENT eject locks on
//     an internal Blu-ray drive (/dev/cd0 on Disc Edition PS5).
//
// Controls on the console (send to elfldr on port 9021):
//   * Log file: /data/disc-helper.log (second instance appends without truncating).
//   * Stop trigger: /data/disc-helper.stop (any stale stop file is unlinked on startup
//     after bind/listen succeed, before serving).
//
// Under DISC_HELPER_HOST (host check tools/check-disc-helper.py), port, log path, stop path,
// idle timeout, and drive image paths (DISC_HELPER_DRIVE_0..7) are read from the environment.
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT 9302
#define MAX_DRIVES 8
#define MAX_CLIENTS 16
#define SECTOR_BYTES 2048U
#define MAX_READ_BYTES (1024U * 1024U)
#define IO_TIMEOUT_SEC 20
#define DEFAULT_IDLE_CLOSE_MS 2000LL

/* FreeBSD / PS5 sys/disk.h ioctls */
#define PS5_DIOCGMEDIASIZE 0x40086481UL
#define PS5_DIOCGSECTORSIZE 0x40046480UL

static const char *g_log_path = "/data/disc-helper.log";
static const char *g_stop_path = "/data/disc-helper.stop";
static int g_port = DEFAULT_PORT;
static int64_t g_idle_close_ms = DEFAULT_IDLE_CLOSE_MS;
static int g_log_fd = -1;
static uint8_t g_read_buf[MAX_READ_BYTES];

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void write_log_line(int fd, const char *fmt, va_list ap) {
  if (fd < 0) return;
  char line[256];
  int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
  if (n < 0) return;
  if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
  line[n++] = '\n';
  if (write(fd, line, (size_t)n) < 0) return;
  fsync(fd);
}

static void say(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  write_log_line(g_log_fd, fmt, ap);
  va_end(ap);
}

static void append_log_once(const char *fmt, ...) {
  int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
  if (fd < 0) return;
  va_list ap;
  va_start(ap, fmt);
  write_log_line(fd, fmt, ap);
  va_end(ap);
  close(fd);
}

#ifdef DISC_HELPER_HOST
static void notify(const char *text) { say("notification: %s", text); }
#else
int sceKernelSendNotificationRequest(int, void *, size_t, int);
static void notify(const char *text) {
  static unsigned char request[3120];
  memset(request, 0, sizeof(request));
  for (int i = 0; i < 4; ++i) request[0x10 + i] = 0xff;
  snprintf((char *)request + 45, 1024, "%s", text);
  sceKernelSendNotificationRequest(0, request, sizeof(request), 0);
}
#endif

static uint32_t read_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}
static uint64_t read_le64(const uint8_t *p) {
  return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}
static void write_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}
static void write_le64(uint8_t *p, uint64_t v) {
  write_le32(p, (uint32_t)v);
  write_le32(p + 4, (uint32_t)(v >> 32));
}

static int send_all(int fd, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
#ifdef MSG_NOSIGNAL
  const int flags = MSG_NOSIGNAL;
#else
  const int flags = 0;
#endif
  while (len > 0) {
    ssize_t n = send(fd, p, len, flags);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (n == 0) return -1;
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

static int recv_all(int fd, void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  while (len > 0) {
    ssize_t n = recv(fd, p, len, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (n == 0) return -1;
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

static int open_drive(int index, uint64_t *media_out, int *err_out) {
  *media_out = 0;
  *err_out = ENOENT;
  if (index < 0 || index >= MAX_DRIVES) {
    *err_out = EINVAL;
    return -1;
  }

#ifdef DISC_HELPER_HOST
  char env_key[32];
  snprintf(env_key, sizeof(env_key), "DISC_HELPER_DRIVE_%d", index);
  const char *path = getenv(env_key);
  if (!path || !path[0]) {
    *err_out = ENOENT;
    return -1;
  }
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    *err_out = errno;
    return -1;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      ((uint64_t)st.st_size & (SECTOR_BYTES - 1)) != 0) {
    *err_out = errno ? errno : EINVAL;
    close(fd);
    return -1;
  }
  *media_out = (uint64_t)st.st_size;
  *err_out = 0;
  return fd;
#else
  char path[16];
  snprintf(path, sizeof(path), "/dev/cd%d", index);
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    *err_out = errno;
    return -1;
  }
  struct stat st;
  int64_t media = 0;
  uint32_t sector = 0;
  errno = 0;
  if (fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) ||
      ioctl(fd, PS5_DIOCGMEDIASIZE, &media) != 0 ||
      ioctl(fd, PS5_DIOCGSECTORSIZE, &sector) != 0 ||
      sector != SECTOR_BYTES || media <= 0 ||
      ((uint64_t)media & (SECTOR_BYTES - 1)) != 0) {
    *err_out = errno ? errno : EINVAL;
    close(fd);
    return -1;
  }
  *media_out = (uint64_t)media;
  *err_out = 0;
  return fd;
#endif
}

typedef struct {
  int fd;
  uint64_t media;
  int64_t last_used_ms;
} CachedDrive;

static CachedDrive g_drives[MAX_DRIVES];

static void close_drive_slot(int index) {
  if (g_drives[index].fd >= 0) {
    close(g_drives[index].fd);
    g_drives[index].fd = -1;
  }
  g_drives[index].media = 0;
  g_drives[index].last_used_ms = 0;
}

static void close_all_drives(void) {
  for (int i = 0; i < MAX_DRIVES; ++i) {
    close_drive_slot(i);
  }
}

static void close_idle_drives(int64_t now) {
  for (int i = 0; i < MAX_DRIVES; ++i) {
    if (g_drives[i].fd >= 0 && now - g_drives[i].last_used_ms >= g_idle_close_ms) {
      close_drive_slot(i);
    }
  }
}

static int handle_list(int client_fd) {
  /* Release cached handles and probe each drive briefly, closing it immediately so
     no /dev/cdN stays pinned with PR_PREVENT after listing. */
  close_all_drives();

  uint8_t reply[4 + MAX_DRIVES * 9];
  uint32_t count = 0;
  for (int i = 0; i < MAX_DRIVES; ++i) {
    uint64_t media = 0;
    int err = 0;
    int fd = open_drive(i, &media, &err);
    if (fd >= 0) {
      close(fd);
      uint8_t *slot = reply + 4 + count * 9;
      slot[0] = (uint8_t)i;
      write_le64(slot + 1, media);
      ++count;
    }
  }
  write_le32(reply, count);
  return send_all(client_fd, reply, 4 + (size_t)count * 9);
}

static int handle_read(int client_fd) {
  uint8_t req[13];
  if (recv_all(client_fd, req, sizeof(req)) != 0) return -1;

  const int drive = (int)req[0];
  const uint64_t offset = read_le64(req + 1);
  const uint32_t length = read_le32(req + 9);

  uint8_t status_buf[4];
  if (drive < 0 || drive >= MAX_DRIVES || (offset & (SECTOR_BYTES - 1)) != 0 ||
      length > MAX_READ_BYTES || (length & (SECTOR_BYTES - 1)) != 0) {
    write_le32(status_buf, (uint32_t)EINVAL);
    return send_all(client_fd, status_buf, sizeof(status_buf));
  }

  if (g_drives[drive].fd < 0) {
    int err = 0;
    uint64_t media = 0;
    int fd = open_drive(drive, &media, &err);
    if (fd < 0) {
      write_le32(status_buf, (uint32_t)(err ? err : EIO));
      return send_all(client_fd, status_buf, sizeof(status_buf));
    }
    g_drives[drive].fd = fd;
    g_drives[drive].media = media;
  }
  g_drives[drive].last_used_ms = now_ms();

  if (offset > g_drives[drive].media ||
      length > g_drives[drive].media - offset) {
    write_le32(status_buf, (uint32_t)EINVAL);
    return send_all(client_fd, status_buf, sizeof(status_buf));
  }

  uint32_t done = 0;
  int retries = 0;
  while (done < length) {
    ssize_t got = pread(g_drives[drive].fd, g_read_buf + done, length - done,
                        (off_t)(offset + done));
    if (got < 0) {
      if (errno == EINTR && retries < 7) {
        ++retries;
        continue;
      }
      int err = errno ? errno : EIO;
      close_drive_slot(drive);
      write_le32(status_buf, (uint32_t)err);
      return send_all(client_fd, status_buf, sizeof(status_buf));
    }
    if (got == 0 || ((size_t)got & (SECTOR_BYTES - 1)) != 0) {
      close_drive_slot(drive);
      write_le32(status_buf, (uint32_t)EIO);
      return send_all(client_fd, status_buf, sizeof(status_buf));
    }
    done += (uint32_t)got;
  }
  g_drives[drive].last_used_ms = now_ms();

  write_le32(status_buf, 0);
  if (send_all(client_fd, status_buf, sizeof(status_buf)) != 0) return -1;
  if (length > 0 && send_all(client_fd, g_read_buf, length) != 0) return -1;
  return 0;
}

static int service_client(int client_fd) {
  uint8_t cmd = 0;
  ssize_t n = recv(client_fd, &cmd, 1, 0);
  if (n <= 0) {
    if (n < 0 && errno == EINTR) return 0;
    return -1;
  }
  if (cmd == 'L') return handle_list(client_fd);
  if (cmd == 'R') return handle_read(client_fd);
  return -1;
}

static int stop_requested(void) {
  struct stat st;
  return g_stop_path && g_stop_path[0] && stat(g_stop_path, &st) == 0;
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  for (int i = 0; i < MAX_DRIVES; ++i) {
    g_drives[i].fd = -1;
    g_drives[i].media = 0;
    g_drives[i].last_used_ms = 0;
  }

#ifdef DISC_HELPER_HOST
  {
    const char *p = getenv("DISC_HELPER_PORT");
    if (p) {
      int parsed = atoi(p);
      if (parsed > 0 && parsed <= 65535) g_port = parsed;
    }
    p = getenv("DISC_HELPER_LOG");
    if (p) g_log_path = p;
    p = getenv("DISC_HELPER_STOP");
    if (p) g_stop_path = p;
    p = getenv("DISC_HELPER_IDLE_MS");
    if (p) {
      long long parsed = atoll(p);
      if (parsed >= 50 && parsed <= 60000) g_idle_close_ms = (int64_t)parsed;
    }
  }
#endif

  int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    append_log_once("disc-helper socket failed (errno %d)", errno);
    return 1;
  }

  int reuse = 1;
  (void)setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)g_port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    /* Append without truncating so the running instance's log stays intact. */
    append_log_once("already running on 127.0.0.1:%d (errno %d)", g_port, errno);
    close(listen_fd);
    return 0;
  }
  if (listen(listen_fd, 8) != 0) {
    append_log_once("disc-helper listen failed (errno %d)", errno);
    close(listen_fd);
    return 1;
  }

  /* Clear any stale stop file left by a previous shutdown after taking the port. */
  if (g_stop_path && g_stop_path[0]) unlink(g_stop_path);

  /* Open with O_APPEND alongside O_TRUNC so lines appended by duplicate launches
     are never overwritten when this instance later logs shutdown. */
  g_log_fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0666);
  say("disc-helper listening on 127.0.0.1:%d", g_port);
  notify("TrinityX360 disc helper ready (port 9302)");

  int clients[MAX_CLIENTS];
  for (int i = 0; i < MAX_CLIENTS; ++i) clients[i] = -1;

  while (!stop_requested()) {
    struct pollfd pfds[1 + MAX_CLIENTS];
    int slot_of[1 + MAX_CLIENTS];
    nfds_t nfds = 0;
    int active_clients = 0;

    pfds[nfds].fd = listen_fd;
    pfds[nfds].events = POLLIN;
    pfds[nfds].revents = 0;
    slot_of[nfds] = -1;
    ++nfds;

    for (int i = 0; i < MAX_CLIENTS; ++i) {
      if (clients[i] >= 0) {
        pfds[nfds].fd = clients[i];
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        slot_of[nfds] = i;
        ++nfds;
        ++active_clients;
      }
    }

    if (active_clients == 0) {
      close_all_drives();
    } else {
      close_idle_drives(now_ms());
    }

    int ready = poll(pfds, nfds, 250);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (ready == 0) continue;

    if (pfds[0].revents & POLLIN) {
      int cfd = accept(listen_fd, NULL, NULL);
      if (cfd >= 0) {
        struct timeval tv;
        tv.tv_sec = IO_TIMEOUT_SEC;
        tv.tv_usec = 0;
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int placed = 0;
        for (int i = 0; i < MAX_CLIENTS; ++i) {
          if (clients[i] < 0) {
            clients[i] = cfd;
            placed = 1;
            break;
          }
        }
        if (!placed) close(cfd);
      }
    }

    for (nfds_t k = 1; k < nfds; ++k) {
      if (pfds[k].revents == 0) continue;
      int idx = slot_of[k];
      if ((pfds[k].revents & (POLLERR | POLLHUP | POLLNVAL)) ||
          service_client(clients[idx]) != 0) {
        close(clients[idx]);
        clients[idx] = -1;
      }
    }
  }

  for (int i = 0; i < MAX_CLIENTS; ++i) {
    if (clients[i] >= 0) close(clients[i]);
  }
  close_all_drives();
  close(listen_fd);
  say("disc-helper stopped");
  if (g_log_fd >= 0) close(g_log_fd);
  return 0;
}
