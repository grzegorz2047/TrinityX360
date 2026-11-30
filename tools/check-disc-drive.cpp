// SPDX-License-Identifier: MIT
// Host check for fix 237 (issue #7): reconstructed disc_relay.hpp and disc_scan.hpp.
// Built and run from the assembled tree's root (tools/source-1.0.2/run-fix-checks.sh):
//   * disc_relay::Client over a real loopback TCP server (List 0/2/8 drives, >8 rejected
//     with EIO, Read valid 2048-aligned sectors up to 1 MiB, non-zero status keeps socket
//     open and sets error_, EOF closes socket with EIO, misaligned / >1 MiB rejected with
//     EINVAL without dropping the socket);
//   * disc_scan::ScanWithOps against sparse synthetic drives:
//       - burned Xbox 360 discs at all 4 GDFX offsets (plain XISO 0x10000, XGD1 0x18310000,
//         XGD2 0x0fda0000, XGD3 0x02090000), GDFX BST walk & default.xex header extraction,
//         read_title_id callback, FNV-1a descriptor naming & PS5X360-DISC 1 format;
//       - ISO-9660 data DVD: single-extent .iso, contiguous multi-extent >4 GiB .iso,
//         fragmented multi-extent .iso rejected, non-Xbox .iso rejected, subdirectory walk;
//       - UDF data DVD: Short AD, Long AD, FE (0x105), EFE (0x10A), inline directory
//         (ad_type == 3), OSTA CS0 8-bit & 16-bit names, UDF preferred over ISO-9660 on a
//         bridge disc, fragmented UDF .iso rejected, unrecorded extent type rejected,
//         extent sum < file_len rejected, bounded directory extent read (1 GiB extent capped
//         by info_len), real ECMA-167 UDF 2.50 metadata partition (MapTableLength at 0x108,
//         NumberOfPartitionMaps at 0x10C) and non-zero FSD partition reference (0x100)
//         rejected;
//       - per-drive ScanCache hit (skips ISO/UDF/XEX re-scan), cache invalidation and stale
//         descriptor pruning on disc swap, and SkipProbeScope zero-I/O fast path;
//       - pressed original Xbox 360 disc ("XGD2DVD_NTSC", < 64 MiB) -> "original" note;
//       - non-game DVD -> "nothing" note;
//       - direct open error paths (EACCES, wrong sector size, misaligned media, EINTR retry),
//         relay fallback when /dev/cd* is invisible or refused, and no-drive notice naming
//         disc-helper.elf and both ports (9021 / 9302);
//   * assembled tree wiring in launcher.cpp (including fix 237 SkipProbeScope) and
//     mapped_memory_posix.cc.
#define XBOX360PS5_DISC_SCAN_HOST_LOG
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <vector>

namespace host_log {
inline std::mutex mutex;
inline std::vector<std::string> lines;
template <typename T>
std::string Text(const T& value) {
  std::ostringstream out;
  if constexpr (std::is_same_v<T, uint8_t> || std::is_same_v<T, int8_t>)
    out << int(value);
  else
    out << value;
  return out.str();
}
template <typename... Args>
void Add(char level, std::string_view format, const Args&... args) {
  const std::vector<std::string> values{Text(args)...};
  std::string line(1, level);
  line += ' ';
  size_t next = 0;
  for (size_t n = 0; n < format.size(); ++n) {
    if (format[n] == '{' && n + 1 < format.size() && format[n + 1] == '}') {
      line += next < values.size() ? values[next++] : std::string("{?}");
      ++n;
    } else {
      line += format[n];
    }
  }
  std::lock_guard<std::mutex> lock(mutex);
  lines.push_back(std::move(line));
}
bool HasSubstring(const std::string& needle) {
  std::lock_guard<std::mutex> lock(mutex);
  for (const auto& s : lines) {
    if (s.find(needle) != std::string::npos) return true;
  }
  return false;
}
void Clear() {
  std::lock_guard<std::mutex> lock(mutex);
  lines.clear();
}
}  // namespace host_log

template <typename... Args>
void XELOGW(std::string_view format, const Args&... args) {
  host_log::Add('w', format, args...);
}
template <typename... Args>
void XELOGI(std::string_view format, const Args&... args) {
  host_log::Add('i', format, args...);
}

#include "disc_scan.hpp"

using namespace xbox360ps5;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::printf("FAIL line %d: %s\n", __LINE__, #cond);                 \
      ++failures;                                                         \
    }                                                                     \
  } while (0)

static void PutLe16(uint8_t* p, uint16_t v) {
  p[0] = uint8_t(v);
  p[1] = uint8_t(v >> 8);
}
static void PutLe32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v);
  p[1] = uint8_t(v >> 8);
  p[2] = uint8_t(v >> 16);
  p[3] = uint8_t(v >> 24);
}
static void PutLe64(uint8_t* p, uint64_t v) {
  PutLe32(p, uint32_t(v));
  PutLe32(p + 4, uint32_t(v >> 32));
}
static void PutBe32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

// Sparse sector-backed virtual disc medium (allows testing multi-GiB XGD/multi-extent offsets).
struct SparseDisc {
  uint64_t media_bytes = 0;
  uint32_t sector_bytes = 2048;
  bool visible = true;
  int open_errno = 0;
  int eintr_once = 0;
  std::map<uint64_t, std::array<uint8_t, 2048>> sectors;

  void Write(uint64_t byte_off, const void* data, size_t len) {
    const auto* src = static_cast<const uint8_t*>(data);
    while (len > 0) {
      const uint64_t sec = byte_off / 2048;
      const size_t off = size_t(byte_off % 2048);
      const size_t take = std::min(len, 2048 - off);
      auto& slot = sectors[sec];
      std::memcpy(slot.data() + off, src, take);
      src += take;
      byte_off += take;
      len -= take;
    }
  }

  void Read(uint64_t byte_off, void* dst, size_t len) const {
    auto* out = static_cast<uint8_t*>(dst);
    std::memset(out, 0, len);
    while (len > 0) {
      const uint64_t sec = byte_off / 2048;
      const size_t off = size_t(byte_off % 2048);
      const size_t take = std::min(len, 2048 - off);
      if (auto it = sectors.find(sec); it != sectors.end()) {
        std::memcpy(out, it->second.data() + off, take);
      }
      out += take;
      byte_off += take;
      len -= take;
    }
  }
};

struct FakeDiscOps {
  std::map<std::string, SparseDisc> drives;
  mutable std::map<int, SparseDisc*> fds;
  mutable int next_fd = 100;
  mutable size_t stat_calls = 0;
  mutable size_t pread_calls = 0;
  mutable size_t max_pread_size = 0;

  void ResetCounters() const {
    stat_calls = 0;
    pread_calls = 0;
    max_pread_size = 0;
  }

  bool IsCharDevice(const char* path) const {
    ++stat_calls;
    auto it = drives.find(path);
    return it != drives.end() && it->second.visible;
  }
  int OpenReadOnly(const char* path) const {
    auto it = drives.find(path);
    if (it == drives.end() || !it->second.visible) {
      errno = ENOENT;
      return -1;
    }
    if (it->second.open_errno != 0) {
      errno = it->second.open_errno;
      return -1;
    }
    const int fd = next_fd++;
    fds[fd] = const_cast<SparseDisc*>(&it->second);
    return fd;
  }
  void Close(int fd) const { fds.erase(fd); }
  bool QueryDrive(int fd, uint64_t& media_bytes, uint32_t& sector_bytes) const {
    auto it = fds.find(fd);
    if (it == fds.end()) {
      errno = EBADF;
      return false;
    }
    media_bytes = it->second->media_bytes;
    sector_bytes = it->second->sector_bytes;
    return true;
  }
  ssize_t Pread(int fd, void* buf, size_t count, uint64_t offset) const {
    ++pread_calls;
    if (count > max_pread_size) max_pread_size = count;
    auto it = fds.find(fd);
    if (it == fds.end()) {
      errno = EBADF;
      return -1;
    }
    SparseDisc& d = *it->second;
    if (d.eintr_once > 0) {
      --d.eintr_once;
      errno = EINTR;
      return -1;
    }
    if (offset > d.media_bytes || count > d.media_bytes - offset) {
      errno = EIO;
      return -1;
    }
    d.Read(offset, buf, count);
    return ssize_t(count);
  }
};

// Populates a minimal valid GDFX partition with a small BST containing "readme.txt" and
// "DEFAULT.XEX" (case-insensitive match) holding a synthetic XEX2 header containing a
// recognizable 8-hex title ID tag at offset 0x20.
static void WriteGdfxPartition(SparseDisc& disc, uint64_t image_offset, uint64_t gdfx_base,
                               const std::string& tag_title_id) {
  const uint64_t part = image_offset + gdfx_base;
  std::array<uint8_t, 2048> vd{};
  std::memcpy(vd.data(), "MICROSOFT*XBOX*MEDIA", 20);
  PutLe32(vd.data() + 0x14, 40);    // root_sector = 40
  PutLe32(vd.data() + 0x18, 2048);  // root_size = 2048
  std::memcpy(vd.data() + 0x7EC, "MICROSOFT*XBOX*MEDIA", 20);
  disc.Write(part + 0x10000ULL, vd.data(), vd.size());

  std::array<uint8_t, 2048> root{};
  PutLe16(root.data() + 0x00, 0x0008);  // left word offset = 8 -> byte 0x20
  PutLe16(root.data() + 0x02, 0x0000);
  PutLe32(root.data() + 0x04, 41);
  PutLe32(root.data() + 0x08, 16);
  root[0x0C] = 0x20;
  root[0x0D] = 10;
  std::memcpy(root.data() + 0x0E, "readme.txt", 10);

  PutLe16(root.data() + 0x20, 0x0000);
  PutLe16(root.data() + 0x22, 0x0000);
  PutLe32(root.data() + 0x24, 42);   // DEFAULT.XEX sector
  PutLe32(root.data() + 0x28, 256);  // file size
  root[0x2C] = 0x20;
  root[0x2D] = 11;
  std::memcpy(root.data() + 0x2E, "DEFAULT.XEX", 11);
  disc.Write(part + 40ULL * 2048, root.data(), root.size());

  std::array<uint8_t, 256> xex{};
  std::memcpy(xex.data(), "XEX2", 4);
  PutBe32(xex.data() + 8, 0x80);
  std::memcpy(xex.data() + 0x20, tag_title_id.data(),
              std::min<size_t>(8, tag_title_id.size()));
  disc.Write(part + 42ULL * 2048, xex.data(), xex.size());
}

static std::string FakeReadTitleId(const fs::path& xex_path) {
  std::ifstream in(xex_path, std::ios::binary);
  if (!in) return {};
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
  if (data.size() < 0x28 || std::memcmp(data.data(), "XEX2", 4) != 0) return {};
  return std::string(reinterpret_cast<const char*>(data.data() + 0x20), 8);
}

static void AppendIsoDirRecord(std::vector<uint8_t>& dir, const std::string& name,
                               uint32_t lba, uint32_t len, uint8_t flags) {
  size_t rec_len = 33 + name.size();
  if (rec_len & 1) ++rec_len;
  const size_t in_sec = dir.size() % 2048;
  if (in_sec + rec_len > 2048) {
    dir.resize(dir.size() + (2048 - in_sec), 0);
  }
  const size_t base = dir.size();
  dir.resize(base + rec_len, 0);
  dir[base] = uint8_t(rec_len);
  PutLe32(dir.data() + base + 2, lba);
  PutLe32(dir.data() + base + 10, len);
  dir[base + 25] = flags;
  dir[base + 32] = uint8_t(name.size());
  std::memcpy(dir.data() + base + 33, name.data(), name.size());
}

static void WriteIsoPvd(SparseDisc& disc, const std::string& volume_label,
                        uint32_t root_lba, uint32_t root_size) {
  std::array<uint8_t, 2048> pvd{};
  pvd[0] = 1;
  std::memcpy(pvd.data() + 1, "CD001", 5);
  pvd[6] = 1;
  std::memset(pvd.data() + 0x28, ' ', 32);
  std::memcpy(pvd.data() + 0x28, volume_label.data(),
              std::min<size_t>(32, volume_label.size()));
  pvd[0x9C] = 34;
  PutLe32(pvd.data() + 0x9E, root_lba);
  PutLe32(pvd.data() + 0xA6, root_size);
  disc.Write(0x8000ULL, pvd.data(), pvd.size());
}

static void AppendUdfFid(std::vector<uint8_t>& buf, const std::string& name,
                         uint32_t icb_block, uint8_t file_chars, bool utf16 = false) {
  std::vector<uint8_t> id;
  if (!name.empty()) {
    if (!utf16) {
      id.push_back(8);
      id.insert(id.end(), name.begin(), name.end());
    } else {
      id.push_back(16);
      for (char ch : name) {
        id.push_back(0);
        id.push_back(uint8_t(ch));
      }
    }
  }
  const size_t rec_len = (0x26 + id.size() + 3) & ~size_t(3);
  const size_t base = buf.size();
  buf.resize(base + rec_len, 0);
  PutLe16(buf.data() + base, 0x101);  // FID
  buf[base + 0x12] = file_chars;
  buf[base + 0x13] = uint8_t(id.size());
  PutLe32(buf.data() + base + 0x18, icb_block);
  PutLe16(buf.data() + base + 0x24, 0);
  if (!id.empty()) {
    std::memcpy(buf.data() + base + 0x26, id.data(), id.size());
  }
}

// ECMA-167 LVD layout:
//   0xFC = FSD logicalBlockNum, 0x100 = FSD partitionRefNum,
//   0x108 = MapTableLength (bytes), 0x10C = NumberOfPartitionMaps, 0x1B8 = PartitionMaps.
static void WriteUdfBoilerplate(SparseDisc& disc, uint32_t part_start,
                                uint32_t fsd_block, uint32_t root_icb_block,
                                const std::vector<uint8_t>& partition_maps = {1, 6, 0, 0, 0, 0},
                                uint32_t num_partition_maps = 1,
                                uint16_t fsd_part_ref = 0) {
  std::array<uint8_t, 2048> sec{};
  PutLe16(sec.data(), 2);
  PutLe32(sec.data() + 0x10, 4 * 2048);
  PutLe32(sec.data() + 0x14, 32);
  disc.Write(0x80000ULL, sec.data(), sec.size());

  sec.fill(0);
  PutLe16(sec.data(), 5);
  PutLe32(sec.data() + 0xBC, part_start);
  disc.Write(32ULL * 2048, sec.data(), sec.size());

  sec.fill(0);
  PutLe16(sec.data(), 6);
  PutLe32(sec.data() + 0xD4, 2048);
  PutLe32(sec.data() + 0xFC, fsd_block);
  PutLe16(sec.data() + 0x100, fsd_part_ref);
  PutLe32(sec.data() + 0x108, uint32_t(partition_maps.size()));
  PutLe32(sec.data() + 0x10C, num_partition_maps);
  if (!partition_maps.empty()) {
    std::memcpy(sec.data() + 0x1B8, partition_maps.data(), partition_maps.size());
  }
  disc.Write(33ULL * 2048, sec.data(), sec.size());

  sec.fill(0);
  PutLe16(sec.data(), 8);
  disc.Write(34ULL * 2048, sec.data(), sec.size());

  sec.fill(0);
  PutLe16(sec.data(), 0x100);
  PutLe32(sec.data() + 0x194, root_icb_block);
  disc.Write((uint64_t(part_start) + fsd_block) * 2048, sec.data(), sec.size());
}

static void WriteUdfFe(SparseDisc& disc, uint32_t part_start, uint32_t block,
                       uint16_t tag, bool is_dir, uint16_t ad_type, uint64_t info_len,
                       const std::vector<std::pair<uint32_t, uint32_t>>& extents,
                       const std::vector<uint8_t>& inline_data = {}) {
  std::array<uint8_t, 2048> sec{};
  PutLe16(sec.data(), tag);
  sec[0x1B] = is_dir ? 4 : 5;
  PutLe16(sec.data() + 0x22, ad_type);
  PutLe64(sec.data() + 0x38, info_len);
  const size_t ea_off = (tag == 0x105) ? 0xA8 : 0xD0;
  const size_t ad_len_off = (tag == 0x105) ? 0xAC : 0xD4;
  const size_t ad_off = (tag == 0x105) ? 0xB0 : 0xD8;
  PutLe32(sec.data() + ea_off, 0);

  if (ad_type == 3) {
    PutLe32(sec.data() + ad_len_off, uint32_t(inline_data.size()));
    std::memcpy(sec.data() + ad_off, inline_data.data(), inline_data.size());
  } else {
    const size_t step = (ad_type == 0) ? 8 : 16;
    PutLe32(sec.data() + ad_len_off, uint32_t(extents.size() * step));
    size_t p = ad_off;
    for (const auto& [loc, raw_len] : extents) {
      PutLe32(sec.data() + p, raw_len);
      PutLe32(sec.data() + p + 4, loc);
      p += step;
    }
  }
  disc.Write((uint64_t(part_start) + block) * 2048, sec.data(), sec.size());
}

class LoopbackRelayServer {
 public:
  std::map<int, SparseDisc> drives;
  std::atomic<uint32_t> override_list_count{0};
  std::atomic<int> inject_read_status{0};
  std::atomic<bool> drop_after_status{false};

  LoopbackRelayServer() {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    socklen_t alen = sizeof(addr);
    ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &alen);
    port_ = ntohs(addr.sin_port);
    ::listen(listen_fd_, 8);
    worker_ = std::thread([this]() { Run(); });
  }

  ~LoopbackRelayServer() {
    stop_ = true;
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    if (worker_.joinable()) worker_.join();
  }

  uint16_t port() const { return port_; }

 private:
  static bool SendAll(int fd, const void* buf, size_t len) {
    const auto* p = static_cast<const uint8_t*>(buf);
    while (len > 0) {
      ssize_t n = ::send(fd, p, len, MSG_NOSIGNAL);
      if (n <= 0) return false;
      p += n;
      len -= size_t(n);
    }
    return true;
  }
  static bool RecvAll(int fd, void* buf, size_t len) {
    auto* p = static_cast<uint8_t*>(buf);
    while (len > 0) {
      ssize_t n = ::recv(fd, p, len, 0);
      if (n <= 0) return false;
      p += n;
      len -= size_t(n);
    }
    return true;
  }

  void HandleClient(int cfd) {
    while (!stop_) {
      uint8_t cmd = 0;
      if (!RecvAll(cfd, &cmd, 1)) break;
      if (cmd == 'L') {
        const uint32_t forced = override_list_count.load();
        if (forced != 0) {
          uint8_t hdr[4];
          PutLe32(hdr, forced);
          SendAll(cfd, hdr, 4);
          break;
        }
        std::vector<uint8_t> reply(4 + drives.size() * 9);
        PutLe32(reply.data(), uint32_t(drives.size()));
        size_t p = 4;
        for (const auto& [idx, d] : drives) {
          reply[p] = uint8_t(idx);
          PutLe64(reply.data() + p + 1, d.media_bytes);
          p += 9;
        }
        if (!SendAll(cfd, reply.data(), reply.size())) break;
      } else if (cmd == 'R') {
        uint8_t req[13];
        if (!RecvAll(cfd, req, sizeof(req))) break;
        const int idx = int(req[0]);
        const uint64_t off = disc_scan::detail::ReadLe64(req + 1);
        const uint32_t len = disc_scan::detail::ReadLe32(req + 9);
        uint8_t st[4];
        const int forced_st = inject_read_status.exchange(0);
        if (forced_st != 0) {
          PutLe32(st, uint32_t(forced_st));
          if (!SendAll(cfd, st, 4)) break;
          continue;
        }
        auto it = drives.find(idx);
        if (it == drives.end() || off > it->second.media_bytes ||
            len > it->second.media_bytes - off) {
          PutLe32(st, uint32_t(ENOENT));
          if (!SendAll(cfd, st, 4)) break;
          continue;
        }
        PutLe32(st, 0);
        if (!SendAll(cfd, st, 4)) break;
        if (drop_after_status.exchange(false)) break;
        std::vector<uint8_t> buf(len);
        it->second.Read(off, buf.data(), len);
        if (len > 0 && !SendAll(cfd, buf.data(), buf.size())) break;
      } else {
        break;
      }
    }
    ::close(cfd);
  }

  void Run() {
    while (!stop_) {
      int cfd = ::accept(listen_fd_, nullptr, nullptr);
      if (cfd < 0) break;
      HandleClient(cfd);
    }
  }

  int listen_fd_ = -1;
  uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread worker_;
};

static void TestRelayClient() {
  std::printf("== TestRelayClient ==\n");
  LoopbackRelayServer server;

  {
    disc_relay::Client client;
    std::vector<std::pair<int, uint64_t>> list;
    CHECK(!client.List(list));
    CHECK(client.error() == ENOTCONN);
    CHECK(client.Connect(server.port()));
    CHECK(client.connected());
    CHECK(client.List(list));
    CHECK(list.empty());
    CHECK(client.error() == 0);
  }

  SparseDisc d0;
  d0.media_bytes = 2 * 1024 * 1024;
  std::vector<uint8_t> pat(4096, 0x5A);
  pat[0] = 0xDE;
  pat[2047] = 0xAD;
  pat[2048] = 0xBE;
  pat[4095] = 0xEF;
  d0.Write(4096, pat.data(), pat.size());
  server.drives[0] = d0;

  SparseDisc d3;
  d3.media_bytes = 64 * 2048;
  server.drives[3] = d3;

  {
    disc_relay::Client client;
    CHECK(client.Connect(server.port()));
    std::vector<std::pair<int, uint64_t>> list;
    CHECK(client.List(list));
    CHECK(list.size() == 2);
    CHECK(list[0].first == 0 && list[0].second == d0.media_bytes);
    CHECK(list[1].first == 3 && list[1].second == d3.media_bytes);

    std::vector<uint8_t> out(4096, 0);
    CHECK(!client.Read(0, 512, out.data(), 2048));
    CHECK(client.error() == EINVAL && client.connected());
    CHECK(!client.Read(0, 0, out.data(), 1024));
    CHECK(client.error() == EINVAL && client.connected());
    CHECK(!client.Read(0, 0, out.data(), disc_relay::kMaxReadBytes + 2048));
    CHECK(client.error() == EINVAL && client.connected());

    CHECK(client.Read(0, 4096, out.data(), 4096));
    CHECK(client.error() == 0 && out == pat);

    CHECK(client.Read(0, 4096, nullptr, 0));
    CHECK(client.error() == 0 && client.connected());

    std::vector<uint8_t> big(disc_relay::kMaxReadBytes, 0);
    CHECK(client.Read(0, 0, big.data(), disc_relay::kMaxReadBytes));
    CHECK(big[4096] == 0xDE && big[4096 + 4095] == 0xEF);

    server.inject_read_status = EAGAIN;
    CHECK(!client.Read(0, 4096, out.data(), 2048));
    CHECK(client.error() == EAGAIN && client.connected());

    std::fill(out.begin(), out.end(), 0);
    CHECK(client.Read(0, 4096, out.data(), 4096));
    CHECK(out == pat);

    server.drop_after_status = true;
    CHECK(!client.Read(0, 4096, out.data(), 4096));
    CHECK(client.error() == EIO && !client.connected());
  }

  {
    server.override_list_count = 9;
    disc_relay::Client client;
    CHECK(client.Connect(server.port()));
    std::vector<std::pair<int, uint64_t>> list;
    CHECK(!client.List(list));
    CHECK(client.error() == EIO && !client.connected());
    server.override_list_count = 0;
  }
}

static void TestBurnedGdfxAllOffsets(const fs::path& tmp_root) {
  std::printf("== TestBurnedGdfxAllOffsets ==\n");
  const struct {
    uint64_t base;
    uint64_t media;
    const char* title_id;
  } cases[] = {
      {0x00000000ULL, 1024ULL * 1024, "4D5307E6"},
      {0x18300000ULL, 0x19000000ULL, "41560855"},
      {0x0FD90000ULL, 0x10100000ULL, "45410950"},
      {0x02080000ULL, 0x03000000ULL, "545408A7"},
  };

  for (size_t i = 0; i < 4; ++i) {
    FakeDiscOps ops;
    SparseDisc& d = ops.drives["/dev/cd1"];
    d.media_bytes = cases[i].media;
    d.eintr_once = 2;
    WriteGdfxPartition(d, 0, cases[i].base, cases[i].title_id);

    host_log::Clear();
    const fs::path folder = tmp_root / ("burned_" + std::to_string(i));
    const auto res = disc_scan::ScanWithOps(folder, FakeReadTitleId, ops, 1);
    CHECK(res.games.size() == 1);
    CHECK(res.notes.empty());
    if (res.games.size() == 1) {
      CHECK(res.games[0].name == "Disc in drive");
      CHECK(res.games[0].bytes == cases[i].media);
      CHECK(res.games[0].title_id == cases[i].title_id);
      CHECK(fs::exists(res.games[0].descriptor));

      std::ifstream in(res.games[0].descriptor, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
      CHECK(text.rfind("PS5X360-DISC 1\n", 0) == 0);
      CHECK(text.find("device=/dev/cd1\n") != std::string::npos);
      CHECK(text.find("offset=0\n") != std::string::npos);
      CHECK(text.find("length=" + std::to_string(cases[i].media) + "\n") !=
            std::string::npos);
      CHECK(text.find("media=" + std::to_string(cases[i].media) + "\n") !=
            std::string::npos);
    }
    CHECK(host_log::HasSubstring("DISC /dev/cd1: game \"Disc in drive\""));
  }
}

static void TestIso9660AndMultiExtent(const fs::path& tmp_root) {
  std::printf("== TestIso9660AndMultiExtent ==\n");
  FakeDiscOps ops;
  SparseDisc& d = ops.drives["/dev/cd0"];
  d.media_bytes = 5ULL * 1024 * 1024 * 1024;

  const uint32_t nested_lba = 100;
  const uint32_t nested_len = 256 * 2048;
  WriteGdfxPartition(d, uint64_t(nested_lba) * 2048, 0, "584111F7");

  const uint32_t big_lba1 = 1000;
  const uint32_t big_len1 = 3U * 1024 * 1024 * 1024;
  const uint32_t big_lba2 = big_lba1 + (big_len1 / 2048);
  const uint32_t big_len2 = 1536U * 1024 * 1024;
  WriteGdfxPartition(d, uint64_t(big_lba1) * 2048, 0x0FD90000ULL, "4D530877");

  std::vector<uint8_t> sub_dir;
  AppendIsoDirRecord(sub_dir, std::string(1, '\0'), 22, 2048, 0x02);
  AppendIsoDirRecord(sub_dir, std::string(1, '\1'), 20, 2048, 0x02);
  AppendIsoDirRecord(sub_dir, "NESTED.ISO;1", nested_lba, nested_len, 0x00);
  d.Write(22ULL * 2048, sub_dir.data(), sub_dir.size());

  std::vector<uint8_t> root_dir;
  AppendIsoDirRecord(root_dir, std::string(1, '\0'), 20, 2048, 0x02);
  AppendIsoDirRecord(root_dir, std::string(1, '\1'), 20, 2048, 0x02);
  AppendIsoDirRecord(root_dir, "GAMES", 22, uint32_t(sub_dir.size()), 0x02);
  AppendIsoDirRecord(root_dir, "BIG_GAME.ISO;1", big_lba1, big_len1, 0x80);
  AppendIsoDirRecord(root_dir, "BIG_GAME.ISO;1", big_lba2, big_len2, 0x00);
  AppendIsoDirRecord(root_dir, "BROKEN.ISO;1", 500, 4096, 0x80);
  AppendIsoDirRecord(root_dir, "BROKEN.ISO;1", 600, 4096, 0x00);
  AppendIsoDirRecord(root_dir, "NOT_XBOX.ISO;1", 700, 128 * 2048, 0x00);
  d.Write(20ULL * 2048, root_dir.data(), root_dir.size());
  WriteIsoPvd(d, "DATA_DVD_GAMES", 20, uint32_t(root_dir.size()));

  host_log::Clear();
  const auto res = disc_scan::ScanWithOps(tmp_root / "iso_multi", FakeReadTitleId, ops, 1);
  CHECK(res.games.size() == 2);
  CHECK(host_log::HasSubstring("BROKEN.ISO is stored in pieces; not launchable from the disc"));
  CHECK(host_log::HasSubstring("Disc: NOT_XBOX holds no Xbox 360 game file system"));

  bool saw_big = false, saw_nested = false;
  for (const auto& g : res.games) {
    if (g.name == "Disc: BIG_GAME") {
      saw_big = true;
      CHECK(g.bytes == uint64_t(big_len1) + uint64_t(big_len2));
      CHECK(g.title_id == "4D530877");
    } else if (g.name == "Disc: NESTED") {
      saw_nested = true;
      CHECK(g.bytes == nested_len);
      CHECK(g.title_id == "584111F7");
    }
  }
  CHECK(saw_big && saw_nested);
}

static void TestUdfAndBridgeAndSafety(const fs::path& tmp_root) {
  std::printf("== TestUdfAndBridgeAndSafety ==\n");

  // Case A: UDF + ISO-9660 bridge + FE/EFE/inline/UTF-16 + fragmented + unrecorded extent +
  // short extent sum + bounded 1 GiB directory extent (I3).
  {
    FakeDiscOps ops;
    SparseDisc& d = ops.drives["/dev/cd2"];
    d.media_bytes = 2ULL * 1024 * 1024 * 1024;  // 2 GiB sparse
    const uint32_t part_start = 300;

    WriteGdfxPartition(d, uint64_t(part_start + 100) * 2048, 0, "4D5307E6");
    WriteGdfxPartition(d, uint64_t(part_start + 300) * 2048, 0, "4D530910");

    std::vector<uint8_t> iso_root;
    AppendIsoDirRecord(iso_root, "HALO_3.ISO;1", part_start + 100, 128 * 2048, 0x00);
    d.Write(20ULL * 2048, iso_root.data(), iso_root.size());
    WriteIsoPvd(d, "BRIDGE_DVD", 20, uint32_t(iso_root.size()));

    WriteUdfBoilerplate(d, part_start, 0, 1);

    std::vector<uint8_t> udf_root;
    AppendUdfFid(udf_root, "", 1, 0x0A);
    AppendUdfFid(udf_root, "Halo 3.iso", 10, 0x00);
    AppendUdfFid(udf_root, "Split.iso", 11, 0x00);
    AppendUdfFid(udf_root, "Deleted.iso", 10, 0x04);
    AppendUdfFid(udf_root, "Unrecorded.iso", 14, 0x00);  // extent type 1 -> rejected
    AppendUdfFid(udf_root, "ShortSum.iso", 15, 0x00);    // extent sum < file_len -> rejected
    AppendUdfFid(udf_root, "Racing", 12, 0x02);
    d.Write((uint64_t(part_start) + 2) * 2048, udf_root.data(), udf_root.size());
    // I3 test: root directory info_len = udf_root.size() (< 2048), but extent claims ~1 GiB!
    // Must be bounded by info_len rounded up to 2048 (never read/allocate 1 GiB).
    WriteUdfFe(d, part_start, 1, 0x105, true, 0, udf_root.size(), {{2, 0x3FFFF800U}});

    WriteUdfFe(d, part_start, 10, 0x10A, false, 1, 128 * 2048,
               {{100, 64 * 2048}, {164, 64 * 2048}});
    WriteUdfFe(d, part_start, 11, 0x105, false, 0, 128 * 2048,
               {{500, 64 * 2048}, {700, 64 * 2048}});
    // Block 14: extent type 1 (top 2 bits = 01 -> unrecorded, must be rejected)
    WriteUdfFe(d, part_start, 14, 0x105, false, 0, 128 * 2048,
               {{100, (1U << 30) | (128 * 2048)}});
    // Block 15: extent sum (64 sectors) < file_len (128 sectors) -> rejected
    WriteUdfFe(d, part_start, 15, 0x105, false, 0, 128 * 2048, {{100, 64 * 2048}});

    std::vector<uint8_t> sub_fids;
    AppendUdfFid(sub_fids, "Forza.iso", 13, 0x00, true);
    WriteUdfFe(d, part_start, 12, 0x105, true, 3, sub_fids.size(), {}, sub_fids);
    WriteUdfFe(d, part_start, 13, 0x105, false, 0, 128 * 2048, {{300, 128 * 2048}});

    ops.ResetCounters();
    host_log::Clear();
    const auto res = disc_scan::ScanWithOps(tmp_root / "udf_bridge", FakeReadTitleId, ops, 1);
    CHECK(ops.max_pread_size <= 2048);  // I3: 1 GiB dir extent was capped to 2048 B!
    CHECK(res.games.size() == 2);
    CHECK(host_log::HasSubstring("Split.iso is stored in pieces; not launchable from the disc"));
    CHECK(host_log::HasSubstring("ShortSum.iso is stored in pieces; not launchable from the disc"));

    bool saw_halo = false, saw_forza = false;
    for (const auto& g : res.games) {
      if (g.name == "Disc: Halo 3") {
        saw_halo = true;
        CHECK(g.title_id == "4D5307E6");
      } else if (g.name == "Disc: Forza") {
        saw_forza = true;
        CHECK(g.title_id == "4D530910");
      }
    }
    CHECK(saw_halo && saw_forza);
  }

  // Case B (I1): real ECMA-167 UDF 2.50 LVD layout:
  //   0x108 MapTableLength = 70, 0x10C NumberOfPartitionMaps = 2
  //   map 0: Type 1 (len 6), map 1: Type 2 Metadata Partition (len 64).
  {
    FakeDiscOps ops;
    SparseDisc& d = ops.drives["/dev/cd0"];
    d.media_bytes = 64ULL * 1024 * 1024;
    std::vector<uint8_t> maps(70, 0);
    maps[0] = 1;
    maps[1] = 6;
    maps[6] = 2;
    maps[7] = 64;
    WriteUdfBoilerplate(d, 300, 0, 1, maps, /*num_partition_maps=*/2, /*fsd_part_ref=*/0);

    host_log::Clear();
    const auto res = disc_scan::ScanWithOps(tmp_root / "udf_meta", FakeReadTitleId, ops, 1);
    CHECK(res.games.empty());
    CHECK(host_log::HasSubstring("UDF partition map type 2 (metadata partition) not supported"));
  }

  // Case C (I1): non-zero FSD partition reference (LVD 0x100 = 1) rejected cleanly.
  {
    FakeDiscOps ops;
    SparseDisc& d = ops.drives["/dev/cd0"];
    d.media_bytes = 64ULL * 1024 * 1024;
    WriteUdfBoilerplate(d, 300, 0, 1, {1, 6, 0, 0, 0, 0}, /*num_partition_maps=*/1,
                        /*fsd_part_ref=*/1);

    host_log::Clear();
    const auto res = disc_scan::ScanWithOps(tmp_root / "udf_partref", FakeReadTitleId, ops, 1);
    CHECK(res.games.empty());
    CHECK(host_log::HasSubstring("UDF file set on partition 1 (metadata partition) not supported"));
  }
}

static void TestCacheAndSkipProbeAndPruning(const fs::path& tmp_root) {
  std::printf("== TestCacheAndSkipProbeAndPruning ==\n");
  const fs::path folder = tmp_root / "cache_test";
  disc_scan::ScanCache cache;
  int title_id_calls = 0;
  auto counting_tid = [&](const fs::path& p) {
    ++title_id_calls;
    return FakeReadTitleId(p);
  };

  FakeDiscOps ops;
  SparseDisc& d = ops.drives["/dev/cd1"];
  d.media_bytes = 4ULL * 1024 * 1024;
  WriteGdfxPartition(d, 0, 0, "4D5307E6");

  // 1st scan: full scan, calls read_title_id once, creates descriptor.
  const auto r1 = disc_scan::ScanWithOps(folder, counting_tid, ops, 1, &cache);
  CHECK(r1.games.size() == 1 && title_id_calls == 1);
  const std::string first_desc = r1.games.empty() ? std::string{} : r1.games[0].descriptor;
  CHECK(!first_desc.empty() && fs::exists(first_desc));

  // 2nd scan with same disc: per-drive cache HIT -> read_title_id NOT called again!
  ops.ResetCounters();
  const auto r2 = disc_scan::ScanWithOps(folder, counting_tid, ops, 1, &cache);
  CHECK(r2.games.size() == 1 && title_id_calls == 1);
  CHECK(r2.games[0].descriptor == first_desc && r2.games[0].title_id == "4D5307E6");
  CHECK(ops.pread_calls <= 6);  // quick probe only, no GDFX root/XEX walk!

  // SkipProbeScope (automatic / cover-finish refresh): ZERO drive syscalls!
  ops.ResetCounters();
  {
    disc_scan::SkipProbeScope skip(true);
    const auto r3 = disc_scan::ScanWithOps(folder, counting_tid, ops, 1, &cache);
    CHECK(r3.games.size() == 1 && r3.games[0].descriptor == first_desc);
    CHECK(ops.stat_calls == 0 && ops.pread_calls == 0);
  }

  // Swap disc to a different game -> cache MISS, new descriptor created, old descriptor pruned!
  d.sectors.clear();
  d.media_bytes = 8ULL * 1024 * 1024;
  WriteGdfxPartition(d, 0, 0, "45410950");
  const auto r4 = disc_scan::ScanWithOps(folder, counting_tid, ops, 1, &cache);
  CHECK(r4.games.size() == 1 && title_id_calls == 2);
  CHECK(r4.games[0].title_id == "45410950");
  CHECK(r4.games[0].descriptor != first_desc);
  CHECK(fs::exists(r4.games[0].descriptor));
  CHECK(!fs::exists(first_desc));  // stale descriptor pruned!
}

static void TestPressedOriginalAndErrorsAndRelayFallback(const fs::path& tmp_root) {
  std::printf("== TestPressedOriginalAndErrorsAndRelayFallback ==\n");

  {
    FakeDiscOps ops;
    SparseDisc& d = ops.drives["/dev/cd0"];
    d.media_bytes = 5ULL * 1024 * 1024;
    std::vector<uint8_t> empty_root;
    AppendIsoDirRecord(empty_root, std::string(1, '\0'), 20, 2048, 0x02);
    d.Write(20ULL * 2048, empty_root.data(), empty_root.size());
    WriteIsoPvd(d, "XGD2DVD_NTSC", 20, uint32_t(empty_root.size()));

    host_log::Clear();
    const auto res = disc_scan::ScanWithOps(tmp_root / "pressed", FakeReadTitleId, ops, 1);
    CHECK(res.games.empty());
    CHECK(res.notes.size() == 1 && res.notes[0] == "original");
    CHECK(host_log::HasSubstring(
        "pressed Xbox 360 disc (XGD2DVD_NTSC); this drive does not give access to the game"));
  }

  {
    FakeDiscOps ops;
    SparseDisc& d = ops.drives["/dev/cd0"];
    d.media_bytes = 128ULL * 1024 * 1024;
    std::vector<uint8_t> empty_root;
    AppendIsoDirRecord(empty_root, std::string(1, '\0'), 20, 2048, 0x02);
    d.Write(20ULL * 2048, empty_root.data(), empty_root.size());
    WriteIsoPvd(d, "MOVIE_DVD", 20, uint32_t(empty_root.size()));

    host_log::Clear();
    const auto res = disc_scan::ScanWithOps(tmp_root / "nothing", FakeReadTitleId, ops, 1);
    CHECK(res.games.empty());
    CHECK(res.notes.size() == 1 && res.notes[0] == "nothing");
    CHECK(host_log::HasSubstring("no game found (volume \"MOVIE_DVD\")"));
  }

  {
    FakeDiscOps ops;
    ops.drives["/dev/cd0"].open_errno = EACCES;
    ops.drives["/dev/cd1"].media_bytes = 4 * 1024 * 1024;
    ops.drives["/dev/cd1"].sector_bytes = 512;
    ops.drives["/dev/cd2"].media_bytes = 2049;

    host_log::Clear();
    const auto res = disc_scan::ScanWithOps(tmp_root / "bad_direct", FakeReadTitleId, ops, 1);
    CHECK(res.games.empty());
    CHECK(host_log::HasSubstring("DISC /dev/cd0: not readable (errno " + std::to_string(EACCES) + ")"));
    CHECK(host_log::HasSubstring("DISC /dev/cd1: not readable (errno " + std::to_string(EINVAL) + ")"));
    CHECK(host_log::HasSubstring("DISC /dev/cd2: not readable (errno " + std::to_string(EINVAL) + ")"));

    FakeDiscOps empty_ops;
    host_log::Clear();
    (void)disc_scan::ScanWithOps(tmp_root / "no_drives", FakeReadTitleId, empty_ops, 1);
    CHECK(host_log::HasSubstring("optional disc-helper.elf payload"));
    CHECK(host_log::HasSubstring("9021"));
    CHECK(host_log::HasSubstring("9302"));
  }

  {
    LoopbackRelayServer server;
    SparseDisc& d = server.drives[1];
    d.media_bytes = 2ULL * 1024 * 1024;
    WriteGdfxPartition(d, 0, 0, "425307E6");

    FakeDiscOps sandbox_ops;
    host_log::Clear();
    const auto res =
        disc_scan::ScanWithOps(tmp_root / "relay_fallback", FakeReadTitleId, sandbox_ops,
                               server.port());
    CHECK(res.games.size() == 1);
    if (res.games.size() == 1) {
      CHECK(res.games[0].name == "Disc in drive");
      CHECK(res.games[0].title_id == "425307E6");
    }
    CHECK(host_log::HasSubstring("DISC: disc helper answers, 1 drive(s) with a disc"));
    CHECK(host_log::HasSubstring("DISC /dev/cd1: 2097152 bytes (through the disc helper)"));
  }
}

static void TestTreeWiring() {
  std::printf("== TestTreeWiring ==\n");
  auto read_all = [](const char* path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
  };

  CHECK(XBOX360PS5_DISC_DRIVE_ENABLED == 1);

  const std::string launcher = read_all("src/launcher.cpp");
  CHECK(!launcher.empty());
  CHECK(launcher.find("#include \"disc_scan.hpp\"") != std::string::npos);
  CHECK(launcher.find("xbox360ps5::disc_scan::Scan(") != std::string::npos);
  CHECK(launcher.find("xbox360ps5::disc_scan::SizeText(") != std::string::npos);
  CHECK(launcher.find("SkipProbeScope skip_disc(automatic)") != std::string::npos);
  CHECK(launcher.find("SkipProbeScope skip_disc(true)") != std::string::npos);
  CHECK(launcher.find("\"original\"") != std::string::npos);

  const std::string mapped = read_all(".deps/xenia-canary/src/xenia/base/mapped_memory_posix.cc");
  CHECK(!mapped.empty());
  CHECK(mapped.find("#include \"disc_relay.hpp\"") != std::string::npos);
  CHECK(mapped.find("PS5X360-DISC 1\\n") != std::string::npos);
  CHECK(mapped.find("drive->relay->Connect()") != std::string::npos);
  CHECK(mapped.find("drive->relay->List(") != std::string::npos);
  CHECK(mapped.find("relay->Read(") != std::string::npos);

  const std::string scan_hdr = read_all("reconstructed/disc_scan.hpp");
  CHECK(scan_hdr.find("disc-helper.elf") != std::string::npos);
  CHECK(disc_scan::SizeText(4ULL * 1024 * 1024 * 1024) == "4.0 GB");
}

int main() {
  const fs::path tmp_root =
      fs::temp_directory_path() / ("check-disc-drive-" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(tmp_root, ec);
  fs::create_directories(tmp_root, ec);

  TestRelayClient();
  TestBurnedGdfxAllOffsets(tmp_root);
  TestIso9660AndMultiExtent(tmp_root);
  TestUdfAndBridgeAndSafety(tmp_root);
  TestCacheAndSkipProbeAndPruning(tmp_root);
  TestPressedOriginalAndErrorsAndRelayFallback(tmp_root);
  TestTreeWiring();

  fs::remove_all(tmp_root, ec);
  if (failures) {
    std::printf("FAILED: %d check(s)\n", failures);
    return 1;
  }
  std::printf("PASS: fix 237 disc_relay, disc_scan (GDFX/ISO-9660/UDF/cache/pressed/relay) and tree wiring\n");
  return 0;
}
