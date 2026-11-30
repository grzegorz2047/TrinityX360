// SPDX-License-Identifier: MIT
// RECONSTRUCTED for the 1.0.2 source rebuild (tools/source-1.0.2, fix 237, issue #7): the
// original file lived in the author's unpublished build/disc-20261015/include and is included
// by core mapped_memory_posix.cc (DiscDriveMemory) and reconstructed/disc_scan.hpp.
//
// Written from the official 1.0.2 executable (eboot.elf, va 0x22faf0-0x22fea0 Connect/List/
// destructor and 0x232ff0-0x2331d1 Read): TCP client to disc-helper.elf on 127.0.0.1:9302
// with 20 s send/receive timeouts and MSG_NOSIGNAL:
//   * List: send 'L' (1 byte); receive u32 LE count (<= 8), then count x (u8 drive, u64 LE
//     media bytes).
//   * Read: requires offset % 2048 == 0, length % 2048 == 0, length <= 1 MiB. Send 14 bytes:
//     'R', u8 drive, u64 LE offset, u32 LE length; receive u32 LE status (stored in error_).
//     Non-zero status returns false and keeps the socket open; status == 0 receives length
//     bytes. Any transport error closes the socket and sets error_ = EIO.
//
// Switchable through tools/source-1.0.2/fixes/237-usb-dvd-disc-drive.patch (--skip-fix 237):
// without fix 237, XBOX360PS5_DISC_DRIVE_ENABLED is 0 and Connect() refuses immediately.
#pragma once
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef XBOX360PS5_DISC_DRIVE_ENABLED
#define XBOX360PS5_DISC_DRIVE_ENABLED 0
#endif

namespace xbox360ps5::disc_relay {

constexpr int kPort = 9302;
constexpr uint32_t kSectorBytes = 2048;
constexpr uint32_t kMaxReadBytes = 1024 * 1024;  // 0x100000
constexpr uint32_t kMaxDrives = 8;
constexpr int kTimeoutSeconds = 20;

class Client {
 public:
  Client() = default;
  ~Client() { Close(); }

  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  Client(Client&& other) noexcept : fd_(other.fd_), error_(other.error_) {
    other.fd_ = -1;
    other.error_ = 0;
  }
  Client& operator=(Client&& other) noexcept {
    if (this != &other) {
      Close();
      fd_ = other.fd_;
      error_ = other.error_;
      other.fd_ = -1;
      other.error_ = 0;
    }
    return *this;
  }

  void Close() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  bool connected() const { return fd_ >= 0; }

  bool Connect(uint16_t port = uint16_t(kPort)) {
#if !XBOX360PS5_DISC_DRIVE_ENABLED
    (void)port;
    error_ = ECONNREFUSED;
    return false;
#else
    if (fd_ >= 0) return true;
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
      error_ = errno;
      return false;
    }
    timeval tv{};
    tv.tv_sec = kTimeoutSeconds;
    tv.tv_usec = 0;
    (void)::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = -1;
    do {
      rc = ::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
      error_ = errno;
      ::close(s);
      return false;
    }
    fd_ = s;
    error_ = 0;
    return true;
#endif
  }

  bool List(std::vector<std::pair<int, uint64_t>>& drives) {
    drives.clear();
#if !XBOX360PS5_DISC_DRIVE_ENABLED
    error_ = ENOTCONN;
    return false;
#else
    if (fd_ < 0) {
      error_ = ENOTCONN;
      return false;
    }
    const uint8_t cmd = 'L';
    uint8_t count_buf[4] = {};
    if (!SendAll(&cmd, 1) || !RecvAll(count_buf, sizeof(count_buf))) {
      FailTransport();
      return false;
    }
    const uint32_t count = ReadLe32(count_buf);
    if (count > kMaxDrives) {
      FailTransport();
      return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
      uint8_t rec[9] = {};
      if (!RecvAll(rec, sizeof(rec))) {
        drives.clear();
        FailTransport();
        return false;
      }
      const int drive_index = int(rec[0]);
      const uint64_t media_bytes = ReadLe64(rec + 1);
      drives.emplace_back(drive_index, media_bytes);
    }
    error_ = 0;
    return true;
#endif
  }

  bool Read(int drive, uint64_t offset, void* out, uint32_t length) {
#if !XBOX360PS5_DISC_DRIVE_ENABLED
    (void)drive;
    (void)offset;
    (void)out;
    (void)length;
    error_ = ENOTCONN;
    return false;
#else
    if (drive < 0 || drive > 255 || (offset & (kSectorBytes - 1)) != 0 ||
        length > kMaxReadBytes || (length & (kSectorBytes - 1)) != 0 ||
        (length > 0 && out == nullptr)) {
      error_ = EINVAL;
      return false;
    }
    if (fd_ < 0) {
      error_ = ENOTCONN;
      return false;
    }
    uint8_t req[14] = {};
    req[0] = 'R';
    req[1] = uint8_t(drive);
    WriteLe64(req + 2, offset);
    WriteLe32(req + 10, length);

    uint8_t status_buf[4] = {};
    if (!SendAll(req, sizeof(req)) || !RecvAll(status_buf, sizeof(status_buf))) {
      FailTransport();
      return false;
    }
    const uint32_t status = ReadLe32(status_buf);
    error_ = int(status);
    if (status != 0) {
      // Non-zero drive/read error: keep the TCP connection open (as official 0x233137).
      return false;
    }
    if (length == 0) return true;
    if (!RecvAll(out, length)) {
      FailTransport();
      return false;
    }
    return true;
#endif
  }

  int error() const { return error_; }

 private:
  static uint32_t ReadLe32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
  }
  static uint64_t ReadLe64(const uint8_t* p) {
    return uint64_t(ReadLe32(p)) | (uint64_t(ReadLe32(p + 4)) << 32);
  }
  static void WriteLe32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
  }
  static void WriteLe64(uint8_t* p, uint64_t v) {
    WriteLe32(p, uint32_t(v));
    WriteLe32(p + 4, uint32_t(v >> 32));
  }

  void FailTransport() {
    Close();
    error_ = EIO;
  }

  bool SendAll(const void* buf, size_t len) {
    const auto* ptr = static_cast<const uint8_t*>(buf);
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    while (len > 0) {
      const ssize_t n = ::send(fd_, ptr, len, flags);
      if (n < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      if (n == 0) return false;
      ptr += n;
      len -= size_t(n);
    }
    return true;
  }

  bool RecvAll(void* buf, size_t len) {
    auto* ptr = static_cast<uint8_t*>(buf);
    while (len > 0) {
      const ssize_t n = ::recv(fd_, ptr, len, 0);
      if (n < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      if (n == 0) return false;
      ptr += n;
      len -= size_t(n);
    }
    return true;
  }

  int fd_ = -1;
  int error_ = 0;
};

}  // namespace xbox360ps5::disc_relay
