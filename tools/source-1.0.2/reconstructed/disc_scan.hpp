// SPDX-License-Identifier: MIT
// RECONSTRUCTED for the 1.0.2 source rebuild (tools/source-1.0.2, fix 237, issue #7): the
// original file lived in the author's unpublished build/disc-20261015/include/disc_scan.hpp
// and is included by src/launcher.cpp.
//
// Written from the official 1.0.2 executable (eboot.elf, va 0x1c8a80-0x1c9920 Scan and
// va 0x22faf0-0x2347a4 disc_relay / AddGame / ISO-9660 / UDF / Drive / FNV-1a / descriptor /
// GDFX default.xex / UDF FE-EFE):
//   * probes /dev/cd0../dev/cd7 directly (stat/open/fstat + FreeBSD DIOCGMEDIASIZE and
//     DIOCGSECTORSIZE == 2048) and falls back to the optional disc-helper.elf on 127.0.0.1:9302;
//   * detects burned Xbox 360 discs directly at the 4 GDFX offsets (0x10000, 0x18310000,
//     0x0fda0000, 0x02090000);
//   * otherwise scans ISO-9660 (including contiguous multi-extent files > 4 GiB) and UDF
//     (preferring UDF when it finds at least as many .iso files; rejecting UDF 2.50+ metadata
//     partitions, non-zero FSD partition references, non-recorded extents and fragmented .iso
//     files);
//   * detects pressed original Xbox 360 discs (ISO volume starting with "XGD" and visible
//     media < 64 MiB) and reports "original" in Result::notes;
//   * writes PS5X360-DISC 1 descriptors (cd<N>-<fnv1a64>.iso) for core mapped_memory_posix.cc
//     and extracts default.xex headers (cd<N>-<fnv1a64>.xex) for launcher.cpp's title ID
//     callback.
//
// Departures from the official binary:
//   * switchable through tools/source-1.0.2/fixes/237-usb-dvd-disc-drive.patch (--skip-fix 237);
//   * OS calls go through a policy struct (SystemDiscOps), so host checks drive the exact
//     scanner against synthetic drives and a loopback relay;
//   * user-visible names are English ("Disc in drive", "Disc: ") instead of Portuguese
//     (fix 25);
//   * ECMA-167 LVD partition-map walking uses MapTableLength (0x108) and NumberOfPartitionMaps
//     (0x10C), rejects non-zero FSD partition references (0x100), bounds directory extent reads
//     by info_len, checks file extent totals against file_len, rejects extent types 1..3, and
//     supports inline (ad_type == 3) small UDF directories created by ImgBurn/mkudffs;
//   * per-drive scan caching (media size + quick probe fingerprint) and SkipProbeScope avoid
//     repeated optical-drive / relay stalls on automatic or cover-finish library refreshes;
//   * stale cd*.iso / cd*.xex files in the descriptor folder are pruned and I/O failures logged.
#pragma once
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "disc_relay.hpp"

// The core's XELOGW/XELOGI. A host check defines XBOX360PS5_DISC_SCAN_HOST_LOG and its own.
#ifndef XBOX360PS5_DISC_SCAN_HOST_LOG
#include "xenia/base/logging.h"
#endif

namespace xbox360ps5::disc_scan {

struct Game {
  std::string name;
  std::string descriptor;
  uint64_t bytes = 0;
  std::string title_id;
};

struct Result {
  std::vector<Game> games;
  std::vector<std::string> notes;  // "original": pressed Xbox 360 disc; "nothing": no game
};

inline std::string SizeText(uint64_t bytes) {
  const double gib = double(bytes) / (1024.0 * 1024.0 * 1024.0);
  char text[32];
  std::snprintf(text, sizeof(text), "%.1f GB", gib);
  return text;
}

namespace detail {

constexpr uint32_t kSectorSize = 2048;
constexpr uint64_t kMaxDirBytes = 4ULL * 1024 * 1024;  // 0x400000
constexpr uint32_t kMaxDirs = 256;
constexpr int kMaxDepth = 2;
constexpr uint64_t kPressedLimitBytes = 64ULL * 1024 * 1024;  // < 64 MiB (<= 0x3ffffff)
constexpr uint32_t kMaxGdfxRootBytes = 1024 * 1024;
constexpr uint32_t kMaxXexHeaderBytes = 1024 * 1024;
constexpr uint32_t kMaxGdfxNodes = 4096;
constexpr int kMaxDrives = 8;

// FreeBSD / PS5 sys/disk.h ioctl numbers (eboot.elf va 0x232a13 and 0x232a71).
constexpr unsigned long kDiocGetMediaSize = 0x40086481UL;   // _IOR('d', 129, off_t)
constexpr unsigned long kDiocGetSectorSize = 0x40046480UL;  // _IOR('d', 128, u_int)

constexpr char kGdfxMagic[20] = {
    'M', 'I', 'C', 'R', 'O', 'S', 'O', 'F', 'T', '*',
    'X', 'B', 'O', 'X', '*', 'M', 'E', 'D', 'I', 'A',
};

// Base offsets where an Xbox 360 GDFX partition starts (descriptor sits at base + 0x10000).
constexpr uint64_t kGdfxBases[4] = {
    0x00000000ULL,  // plain XISO
    0x18300000ULL,  // XGD1
    0x0FD90000ULL,  // XGD2
    0x02080000ULL,  // XGD3
};

// Quick probe offsets used to fingerprint a disc in <= 6 sector reads (12 KiB max) so
// repeated library refreshes skip ISO/UDF/XEX re-scans while the same disc stays inserted.
constexpr uint64_t kQuickProbeOffsets[6] = {
    0x00008000ULL,  // ISO-9660 PVD
    0x00010000ULL,  // plain XISO GDFX
    0x00080000ULL,  // UDF AVDP
    0x02090000ULL,  // XGD3 GDFX
    0x0FDA0000ULL,  // XGD2 GDFX
    0x18310000ULL,  // XGD1 GDFX
};

inline uint16_t ReadLe16(const uint8_t* p) {
  return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}
inline uint32_t ReadLe32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
         (uint32_t(p[3]) << 24);
}
inline uint64_t ReadLe64(const uint8_t* p) {
  return uint64_t(ReadLe32(p)) | (uint64_t(ReadLe32(p + 4)) << 32);
}
inline uint32_t ReadBe32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) |
         uint32_t(p[3]);
}

inline std::string ToLowerAscii(std::string s) {
  for (char& ch : s) {
    ch = char(std::tolower(static_cast<unsigned char>(ch)));
  }
  return s;
}

inline bool HasIsoSuffix(const std::string& name) {
  if (name.size() < 5) return false;
  const std::string low = ToLowerAscii(name);
  return low.compare(low.size() - 4, 4, ".iso") == 0;
}

inline bool& SkipProbeFlag() {
  thread_local bool skip = false;
  return skip;
}

struct SystemDiscOps {
  bool IsCharDevice(const char* path) const {
    struct stat st{};
    return ::stat(path, &st) == 0 && S_ISCHR(st.st_mode);
  }
  int OpenReadOnly(const char* path) const { return ::open(path, O_RDONLY); }
  void Close(int fd) const {
    if (fd >= 0) ::close(fd);
  }
  bool QueryDrive(int fd, uint64_t& media_bytes, uint32_t& sector_bytes) const {
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode)) return false;
    int64_t media = 0;
    uint32_t sector = 0;
    if (::ioctl(fd, kDiocGetMediaSize, &media) != 0) return false;
    if (::ioctl(fd, kDiocGetSectorSize, &sector) != 0) return false;
    if (media <= 0) {
      errno = EINVAL;
      return false;
    }
    media_bytes = uint64_t(media);
    sector_bytes = sector;
    return true;
  }
  ssize_t Pread(int fd, void* buf, size_t count, uint64_t offset) const {
    return ::pread(fd, buf, count, off_t(offset));
  }
};

struct DiscFileEntry {
  std::string name;
  uint64_t offset = 0;
  uint64_t length = 0;
};

template <typename Ops>
class Drive {
 public:
  Drive(const Ops& ops, std::string device_path)
      : ops_(ops), path_(std::move(device_path)) {}

  ~Drive() {
    if (fd_ >= 0) {
      ops_.Close(fd_);
      fd_ = -1;
    }
  }

  Drive(const Drive&) = delete;
  Drive& operator=(const Drive&) = delete;

  bool OpenDirect() {
    fd_ = ops_.OpenReadOnly(path_.c_str());
    if (fd_ < 0) {
      error_ = errno;
      return false;
    }
    uint64_t media = 0;
    uint32_t sector = 0;
    errno = 0;
    if (!ops_.QueryDrive(fd_, media, sector) || sector != kSectorSize || media == 0 ||
        (media & (kSectorSize - 1)) != 0) {
      error_ = errno != 0 ? errno : EINVAL;
      ops_.Close(fd_);
      fd_ = -1;
      return false;
    }
    media_bytes_ = media;
    error_ = 0;
    return true;
  }

  bool OpenRelay(int drive_index, uint64_t media_bytes, uint16_t relay_port) {
    if (media_bytes == 0 || (media_bytes & (kSectorSize - 1)) != 0) {
      error_ = EINVAL;
      return false;
    }
    auto client = std::make_unique<disc_relay::Client>();
    if (!client->Connect(relay_port)) {
      error_ = client->error() != 0 ? client->error() : ECONNREFUSED;
      return false;
    }
    drive_index_ = drive_index;
    media_bytes_ = media_bytes;
    relay_ = std::move(client);
    error_ = 0;
    return true;
  }

  bool is_open() const { return fd_ >= 0 || relay_ != nullptr; }
  bool via_relay() const { return relay_ != nullptr; }
  int error() const { return error_; }
  uint64_t media_bytes() const { return media_bytes_; }
  const std::string& path() const { return path_; }

  bool Read(uint64_t offset, uint64_t length, std::vector<uint8_t>& out) {
    out.clear();
    if (!is_open()) return false;
    if (offset > media_bytes_ || length > media_bytes_ - offset) return false;
    if (length == 0) return true;

    const uint64_t aligned_start = offset & ~uint64_t(kSectorSize - 1);
    const uint64_t end_plus = offset + length;
    if (end_plus < offset) return false;
    const uint64_t aligned_end =
        (end_plus + (kSectorSize - 1)) & ~uint64_t(kSectorSize - 1);
    if (aligned_end > media_bytes_ || aligned_end < aligned_start) return false;
    const uint64_t aligned_len = aligned_end - aligned_start;

    std::vector<uint8_t> raw(size_t(aligned_len), 0);
    if (relay_) {
      uint64_t done = 0;
      while (done < aligned_len) {
        const uint32_t chunk = uint32_t(
            std::min<uint64_t>(disc_relay::kMaxReadBytes, aligned_len - done));
        if (!relay_->Read(drive_index_, aligned_start + done, raw.data() + done,
                          chunk)) {
          return false;
        }
        done += chunk;
      }
    } else {
      uint64_t done = 0;
      int eintr_retries = 0;
      while (done < aligned_len) {
        const ssize_t got = ops_.Pread(fd_, raw.data() + done,
                                       size_t(aligned_len - done),
                                       aligned_start + done);
        if (got < 0) {
          if (errno == EINTR && eintr_retries < 7) {
            ++eintr_retries;
            continue;
          }
          return false;
        }
        if (got == 0 || (size_t(got) & (kSectorSize - 1)) != 0) {
          return false;
        }
        done += uint64_t(got);
      }
    }

    const size_t lead = size_t(offset - aligned_start);
    out.assign(raw.begin() + std::ptrdiff_t(lead),
               raw.begin() + std::ptrdiff_t(lead + length));
    return true;
  }

 private:
  const Ops& ops_;
  std::string path_;
  int drive_index_ = -1;
  int fd_ = -1;
  int error_ = 0;
  uint64_t media_bytes_ = 0;
  std::unique_ptr<disc_relay::Client> relay_;
};

template <typename Ops>
uint64_t QuickProbeFingerprint(Drive<Ops>& drive) {
  uint64_t h = UINT64_C(0x14650fb0739d0383) ^ drive.media_bytes();
  std::vector<uint8_t> sec;
  for (uint64_t off : kQuickProbeOffsets) {
    if (drive.media_bytes() < off + kSectorSize) continue;
    if (!drive.Read(off, kSectorSize, sec)) continue;
    for (uint8_t b : sec) {
      h ^= uint64_t(b);
      h *= UINT64_C(0x100000001b3);
    }
  }
  return h;
}

template <typename Ops>
bool FindGdfxBase(Drive<Ops>& drive, uint64_t image_offset, uint64_t image_length,
                  uint64_t& base_out) {
  std::vector<uint8_t> sec;
  for (uint64_t base : kGdfxBases) {
    const uint64_t desc_rel = base + 0x10000ULL;
    if (image_length < desc_rel + kSectorSize) continue;
    if (!drive.Read(image_offset + desc_rel, kSectorSize, sec)) continue;
    if (sec.size() >= sizeof(kGdfxMagic) &&
        std::memcmp(sec.data(), kGdfxMagic, sizeof(kGdfxMagic)) == 0) {
      base_out = base;
      return true;
    }
  }
  return false;
}

// FNV-1a 64-bit fingerprint matching official eboot.elf va 0x2331e0.
template <typename Ops>
uint64_t FingerprintImage(Drive<Ops>& drive, uint64_t image_offset,
                          uint64_t image_length) {
  uint64_t h = UINT64_C(0x14650fb0739d0383) ^ ((image_offset << 1) ^ image_length);
  std::vector<uint8_t> sec;
  for (uint64_t base : kGdfxBases) {
    const uint64_t desc_rel = base + 0x10000ULL;
    if (image_length < desc_rel + kSectorSize) continue;
    if (!drive.Read(image_offset + desc_rel, kSectorSize, sec)) continue;
    for (uint8_t b : sec) {
      h ^= uint64_t(b);
      h *= UINT64_C(0x100000001b3);
    }
  }
  return h;
}

inline bool WriteDescriptor(const std::filesystem::path& path,
                            const std::string& device, uint64_t offset,
                            uint64_t length, uint64_t media_bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out << "PS5X360-DISC 1\n"
      << "device=" << device << "\n"
      << "offset=" << offset << "\n"
      << "length=" << length << "\n"
      << "media=" << media_bytes << "\n";
  return out.good();
}

inline bool IsDiscDescriptorName(const std::string& filename) {
  if (filename.size() < 7 || filename.compare(0, 2, "cd") != 0) return false;
  if (filename[2] < '0' || filename[2] > '7' || filename[3] != '-') return false;
  const std::string low = ToLowerAscii(filename);
  const bool is_iso = low.size() > 4 && low.compare(low.size() - 4, 4, ".iso") == 0;
  const bool is_xex = low.size() > 4 && low.compare(low.size() - 4, 4, ".xex") == 0;
  return is_iso || is_xex;
}

inline void PruneStaleDescriptors(const std::filesystem::path& folder,
                                  const std::vector<Game>& active_games) {
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec)) return;
  std::set<std::string> keep;
  for (const auto& g : active_games) {
    const std::filesystem::path p(g.descriptor);
    const std::string stem = p.stem().string();
    keep.insert(p.filename().string());
    keep.insert(stem + ".xex");
  }
  for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end;
       it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (!IsDiscDescriptorName(name)) continue;
    if (keep.count(name) != 0) continue;
    std::error_code rm_ec;
    std::filesystem::remove(it->path(), rm_ec);
  }
}

// Reads the XEX header of default.xex from a GDFX root directory (official va 0x2335e0).
template <typename Ops>
std::vector<uint8_t> ExtractDefaultXexHeader(Drive<Ops>& drive, uint64_t image_offset,
                                             uint64_t gdfx_base) {
  std::vector<uint8_t> vd;
  if (!drive.Read(image_offset + gdfx_base + 0x10000ULL, kSectorSize, vd) ||
      vd.size() < 0x1C) {
    return {};
  }
  const uint32_t root_sector = ReadLe32(vd.data() + 0x14);
  const uint32_t root_size = ReadLe32(vd.data() + 0x18);
  if (root_size == 0 || root_size > kMaxGdfxRootBytes) return {};

  const uint64_t partition_base = image_offset + gdfx_base;
  std::vector<uint8_t> root;
  if (!drive.Read(partition_base + uint64_t(root_sector) * kSectorSize, root_size,
                  root)) {
    return {};
  }

  std::vector<uint32_t> stack;
  stack.push_back(0);
  uint32_t visited = 0;
  while (!stack.empty() && visited < kMaxGdfxNodes) {
    const uint32_t pos = stack.back();
    stack.pop_back();
    ++visited;
    if (uint64_t(pos) + 0x0E > root.size()) continue;
    const uint16_t left = ReadLe16(root.data() + pos);
    if (left == 0xFFFF) continue;
    const uint16_t right = ReadLe16(root.data() + pos + 2);
    const uint8_t name_len = root[pos + 0x0D];
    if (uint64_t(pos) + 0x0E + name_len > root.size()) continue;

    std::string name(reinterpret_cast<const char*>(root.data() + pos + 0x0E),
                     name_len);
    const std::string low = ToLowerAscii(std::move(name));
    const uint8_t attr = root[pos + 0x0C];
    if ((attr & 0x10) == 0 && low == "default.xex") {
      const uint32_t file_sector = ReadLe32(root.data() + pos + 4);
      const uint32_t file_size = ReadLe32(root.data() + pos + 8);
      const uint64_t xex_off = partition_base + uint64_t(file_sector) * kSectorSize;
      std::vector<uint8_t> hdr;
      if (!drive.Read(xex_off, 0x18, hdr) || hdr.size() < 0x18) return {};
      const uint32_t header_size = ReadBe32(hdr.data() + 8);
      uint32_t to_read = std::clamp<uint32_t>(header_size, 0x18, kMaxXexHeaderBytes);
      if (file_size >= 0x18 && file_size < to_read) {
        to_read = file_size;
      }
      std::vector<uint8_t> xex;
      if (!drive.Read(xex_off, to_read, xex)) return {};
      return xex;
    }

    if (left != 0) stack.push_back(uint32_t(left) * 4);
    if (right != 0) stack.push_back(uint32_t(right) * 4);
  }
  return {};
}

// ISO-9660 volume label & .iso walk with contiguous multi-extent support (official va 0x230af0).
template <typename Ops>
void ScanIso9660(Drive<Ops>& drive, std::vector<DiscFileEntry>& entries,
                 std::string& volume_label) {
  std::vector<uint8_t> pvd;
  if (!drive.Read(0x8000ULL, kSectorSize, pvd) || pvd.size() < 0xB0) return;
  if (pvd[0] != 1 || std::memcmp(pvd.data() + 1, "CD001", 5) != 0) return;

  volume_label.assign(reinterpret_cast<const char*>(pvd.data() + 0x28), 0x20);
  while (!volume_label.empty() && volume_label.back() == ' ') {
    volume_label.pop_back();
  }

  struct DirTask {
    uint32_t lba = 0;
    uint32_t size = 0;
    int depth = 0;
  };
  std::vector<DirTask> stack;
  stack.push_back({ReadLe32(pvd.data() + 0x9E), ReadLe32(pvd.data() + 0xA6), 0});

  uint32_t visited = 0;
  while (!stack.empty() && visited < kMaxDirs) {
    const DirTask task = stack.back();
    stack.pop_back();
    ++visited;
    if (task.size == 0 || task.size > kMaxDirBytes) continue;

    std::vector<uint8_t> dir;
    if (!drive.Read(uint64_t(task.lba) * kSectorSize, task.size, dir) || dir.empty()) {
      continue;
    }

    bool in_multi = false;
    bool multi_broken = false;
    std::string multi_name;
    uint64_t multi_start = 0;
    uint64_t multi_total = 0;

    size_t pos = 0;
    while (pos < dir.size()) {
      const uint8_t rec_len = dir[pos];
      if (rec_len == 0) {
        pos = (pos & ~size_t(kSectorSize - 1)) + kSectorSize;
        continue;
      }
      if (rec_len < 34 || pos + rec_len > dir.size()) break;
      const uint8_t name_len = dir[pos + 0x20];
      if (size_t(0x21) + name_len > rec_len) break;

      const uint8_t flags = dir[pos + 0x19];
      const uint32_t extent_lba = ReadLe32(dir.data() + pos + 2);
      const uint32_t extent_len = ReadLe32(dir.data() + pos + 0x0A);
      const uint64_t extent_byte = uint64_t(extent_lba) * kSectorSize;

      std::string name(reinterpret_cast<const char*>(dir.data() + pos + 0x21), name_len);
      pos += rec_len;

      if (name.size() == 1 && static_cast<unsigned char>(name[0]) < 2) {
        continue;  // '.' and '..'
      }
      if (const size_t semi = name.find(';'); semi != std::string::npos) {
        name.resize(semi);
      }

      if (flags & 0x02) {
        if (task.depth <= kMaxDepth) {
          stack.push_back({extent_lba, extent_len, task.depth + 1});
        }
        continue;
      }

      if (!in_multi) {
        multi_name = name;
        multi_start = extent_byte;
        multi_total = extent_len;
        multi_broken = false;
      } else {
        if (name != multi_name || (multi_total & (kSectorSize - 1)) != 0 ||
            extent_byte != multi_start + multi_total) {
          multi_broken = true;
        }
        multi_total += extent_len;
      }
      in_multi = (flags & 0x80) != 0;
      if (in_multi) continue;

      if (multi_broken) {
        XELOGW("DISC {}: {} is stored in pieces; not launchable from the disc",
               drive.path(), name);
        continue;
      }
      if (HasIsoSuffix(name)) {
        entries.push_back({std::move(name), multi_start, multi_total});
      }
    }
  }
}

// UDF 1.02 - 2.01 reader (official va 0x231740 Open, 0x231ad0 Walk, 0x2344f0 FE/EFE).
template <typename Ops>
class UdfReader {
 public:
  explicit UdfReader(Drive<Ops>& drive) : drive_(drive) {}

  bool Open(uint32_t& root_icb_block) {
    std::vector<uint8_t> sec;
    if (!drive_.Read(0x80000ULL, kSectorSize, sec) || sec.size() < 0x18) return false;
    if (ReadLe16(sec.data()) != 2) return false;  // AVDP tag

    const uint32_t vds_len = ReadLe32(sec.data() + 0x10);
    uint32_t vds_loc = ReadLe32(sec.data() + 0x14);
    if (vds_len < kSectorSize) {
      error_ = "UDF volume not understood";
      return false;
    }

    const uint32_t max_vds_secs = std::min<uint32_t>(vds_len / kSectorSize, 64);
    bool have_part = false;
    bool have_lvd = false;
    uint32_t fsd_block = 0;
    uint16_t fsd_part_ref = 0;

    for (uint32_t n = 0; n < max_vds_secs; ++n, ++vds_loc) {
      if (!drive_.Read(uint64_t(vds_loc) * kSectorSize, kSectorSize, sec) ||
          sec.size() < kSectorSize) {
        return false;
      }
      const uint16_t tag = ReadLe16(sec.data());
      if (tag == 5) {
        partition_start_ = ReadLe32(sec.data() + 0xBC);
        have_part = true;
      } else if (tag == 6) {
        // ECMA-167 3/10.6 Logical Volume Descriptor:
        //   0xD4 LogicalBlockSize, 0xFC FSD logicalBlockNum, 0x100 FSD partitionRefNum,
        //   0x108 MapTableLength (bytes), 0x10C NumberOfPartitionMaps, 0x1B8 PartitionMaps.
        block_size_ = ReadLe32(sec.data() + 0xD4);
        fsd_block = ReadLe32(sec.data() + 0xFC);
        fsd_part_ref = ReadLe16(sec.data() + 0x100);
        const uint32_t map_table_len = ReadLe32(sec.data() + 0x108);
        const uint32_t num_maps = ReadLe32(sec.data() + 0x10C);
        have_lvd = true;
        if (map_table_len > 0 && num_maps > 0) {
          const size_t limit =
              std::min<size_t>(sec.size(), size_t(0x1B8) + map_table_len);
          size_t mp = 0x1B8;
          for (uint32_t m = 0; m < num_maps && mp < limit; ++m) {
            const uint8_t map_type = sec[mp];
            if (map_type != 1) {
              error_ = "UDF partition map type " + std::to_string(unsigned(map_type)) +
                       " (metadata partition) not supported";
              return false;
            }
            if (mp + 1 >= limit) break;
            const uint8_t map_len = sec[mp + 1];
            if (map_len < 2 || mp + map_len > limit) break;
            mp += map_len;
          }
        }
        if (fsd_part_ref != 0) {
          error_ = "UDF file set on partition " + std::to_string(unsigned(fsd_part_ref)) +
                   " (metadata partition) not supported";
          return false;
        }
      } else if (tag == 8) {
        break;
      }
    }

    if (!have_part || !have_lvd || block_size_ != kSectorSize) {
      if (error_.empty()) error_ = "UDF volume not understood";
      return false;
    }

    if (!drive_.Read((partition_start_ + uint64_t(fsd_block)) * kSectorSize,
                     kSectorSize, sec) ||
        sec.size() < 0x198 || ReadLe16(sec.data()) != 0x100) {
      error_ = "UDF file set not found";
      return false;
    }
    root_icb_block = ReadLe32(sec.data() + 0x194);
    ready_ = true;
    return true;
  }

  void Walk(uint32_t root_icb_block, std::vector<DiscFileEntry>& entries) {
    if (!ready_) return;
    struct DirTask {
      uint32_t icb_block = 0;
      int depth = 0;
    };
    std::vector<DirTask> stack;
    stack.push_back({root_icb_block, 0});

    uint32_t visited = 0;
    while (!stack.empty() && visited < kMaxDirs) {
      const DirTask task = stack.back();
      stack.pop_back();
      ++visited;

      std::vector<Extent> extents;
      std::vector<uint8_t> inline_bytes;
      uint64_t info_len = 0;
      bool is_dir = false;
      if (!ReadFileEntry(task.icb_block, extents, inline_bytes, info_len, is_dir)) {
        continue;
      }
      if (!is_dir || info_len > kMaxDirBytes) continue;

      std::vector<uint8_t> dir_buf;
      if (!inline_bytes.empty()) {
        dir_buf = std::move(inline_bytes);
      } else {
        std::vector<uint8_t> chunk;
        for (const auto& ext : extents) {
          if (dir_buf.size() >= info_len) break;
          const uint64_t remaining = info_len - dir_buf.size();
          const uint64_t capped = std::min<uint64_t>(ext.byte_length, remaining);
          const uint64_t to_read =
              (capped + (kSectorSize - 1)) & ~uint64_t(kSectorSize - 1);
          if (to_read == 0 || !drive_.Read(ext.byte_offset, to_read, chunk)) break;
          const size_t take = size_t(std::min<uint64_t>(chunk.size(), remaining));
          dir_buf.insert(dir_buf.end(), chunk.begin(),
                         chunk.begin() + std::ptrdiff_t(take));
        }
      }
      if (dir_buf.size() > info_len) dir_buf.resize(size_t(info_len));

      size_t pos = 0;
      while (pos + 0x26 <= dir_buf.size()) {
        if (ReadLe16(dir_buf.data() + pos) != 0x101) break;  // FID tag
        const uint8_t file_chars = dir_buf[pos + 0x12];
        const uint8_t id_len = dir_buf[pos + 0x13];
        const uint32_t child_icb = ReadLe32(dir_buf.data() + pos + 0x18);
        const uint16_t imp_len = ReadLe16(dir_buf.data() + pos + 0x24);
        const size_t name_off = pos + 0x26 + imp_len;
        if (name_off + id_len > dir_buf.size()) break;

        std::string name = DecodeOstaCs0(dir_buf.data() + name_off, id_len);
        const size_t step = (size_t(0x26) + imp_len + id_len + 3) & ~size_t(3);
        pos += step;

        if ((file_chars & 0x08) != 0 || (file_chars & 0x04) != 0) {
          continue;  // parent or deleted entry
        }
        if ((file_chars & 0x02) != 0) {
          if (task.depth <= kMaxDepth) {
            stack.push_back({child_icb, task.depth + 1});
          }
          continue;
        }
        if (!HasIsoSuffix(name)) continue;

        std::vector<Extent> file_extents;
        std::vector<uint8_t> file_inline;
        uint64_t file_len = 0;
        bool file_is_dir = false;
        if (!ReadFileEntry(child_icb, file_extents, file_inline, file_len,
                           file_is_dir) ||
            file_is_dir || file_extents.empty() || file_len == 0) {
          continue;
        }
        bool contiguous = true;
        uint64_t extent_sum = file_extents[0].byte_length;
        for (size_t k = 1; k < file_extents.size(); ++k) {
          if (file_extents[k].byte_offset !=
              file_extents[k - 1].byte_offset + file_extents[k - 1].byte_length) {
            contiguous = false;
            break;
          }
          extent_sum += file_extents[k].byte_length;
        }
        if (!contiguous || extent_sum < file_len) {
          XELOGW("DISC {}: {} is stored in pieces; not launchable from the disc",
                 drive_.path(), name);
          continue;
        }
        entries.push_back({std::move(name), file_extents[0].byte_offset, file_len});
      }
    }
  }

  const std::string& error() const { return error_; }

 private:
  struct Extent {
    uint64_t byte_offset = 0;
    uint64_t byte_length = 0;
  };

  static std::string DecodeOstaCs0(const uint8_t* data, size_t len) {
    if (len == 0) return {};
    const uint8_t comp_id = data[0];
    std::string out;
    if (comp_id == 8) {
      out.assign(reinterpret_cast<const char*>(data + 1), len - 1);
    } else if (comp_id == 16 && len >= 3) {
      for (size_t i = 2; i < len; i += 2) {
        out.push_back(data[i - 1] == 0 ? char(data[i]) : '?');
      }
    }
    return out;
  }

  bool ReadFileEntry(uint32_t block, std::vector<Extent>& extents,
                     std::vector<uint8_t>& inline_bytes, uint64_t& info_len,
                     bool& is_dir) {
    extents.clear();
    inline_bytes.clear();
    info_len = 0;
    is_dir = false;

    std::vector<uint8_t> sec;
    if (!drive_.Read((partition_start_ + uint64_t(block)) * kSectorSize, kSectorSize,
                     sec) ||
        sec.size() < kSectorSize) {
      return false;
    }
    const uint16_t tag = ReadLe16(sec.data());
    if (tag != 0x105 && tag != 0x10A) return false;

    is_dir = (sec[0x1B] == 4);
    info_len = ReadLe64(sec.data() + 0x38);
    const uint16_t ad_type = ReadLe16(sec.data() + 0x22) & 7;
    const uint32_t ea_len = ReadLe32(sec.data() + (tag == 0x105 ? 0xA8 : 0xD0));
    const uint32_t ad_len = ReadLe32(sec.data() + (tag == 0x105 ? 0xAC : 0xD4));
    const uint64_t ad_off = uint64_t(tag == 0x105 ? 0xB0 : 0xD8) + ea_len;
    if (ad_off > sec.size() || ad_len > sec.size() - ad_off) return false;

    if (ad_type == 3) {
      if (!is_dir) return false;
      const size_t take = size_t(std::min<uint64_t>(ad_len, info_len));
      inline_bytes.assign(sec.begin() + std::ptrdiff_t(ad_off),
                          sec.begin() + std::ptrdiff_t(ad_off + take));
      return true;
    }
    if (ad_type > 1) return false;

    const size_t ad_step = ad_type == 0 ? 8 : 16;
    size_t p = size_t(ad_off);
    const size_t end = size_t(ad_off + ad_len);
    while (p + ad_step <= end) {
      if (extents.size() >= 64) return false;
      const uint32_t raw_len = ReadLe32(sec.data() + p);
      const uint32_t ext_len = raw_len & 0x3FFFFFFFU;
      if (ext_len == 0) break;
      const uint32_t ext_type = raw_len >> 30;
      if (ext_type != 0) {
        // Reject unrecorded (1), unallocated (2), and chained-extent (3) descriptors
        // rather than silently dropping them.
        return false;
      }
      const uint32_t loc = ReadLe32(sec.data() + p + 4);
      extents.push_back(
          {(partition_start_ + uint64_t(loc)) * kSectorSize, uint64_t(ext_len)});
      p += ad_step;
    }
    return true;
  }

  Drive<Ops>& drive_;
  uint64_t partition_start_ = 0;
  uint32_t block_size_ = kSectorSize;
  bool ready_ = false;
  std::string error_;
};

template <typename Ops>
void AddDiscGame(Drive<Ops>& drive, int drive_index, const std::filesystem::path& folder,
                 const std::function<std::string(const std::filesystem::path&)>& read_title_id,
                 const std::string& display_name, uint64_t offset, uint64_t length,
                 std::vector<Game>& out_games) {
  uint64_t gdfx_base = 0;
  if ((offset & (kSectorSize - 1)) != 0 || length == 0 ||
      offset > drive.media_bytes() || length > drive.media_bytes() - offset ||
      !FindGdfxBase(drive, offset, length, gdfx_base)) {
    XELOGW("DISC {}: {} holds no Xbox 360 game file system", drive.path(), display_name);
    return;
  }

  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  if (ec) {
    XELOGW("DISC {}: cannot create descriptor folder {} (errno {})", drive.path(),
           folder.string(), ec.value());
    return;
  }

  const uint64_t fp = FingerprintImage(drive, offset, length);
  char stem[40];
  std::snprintf(stem, sizeof(stem), "cd%d-%016llx", drive_index,
                static_cast<unsigned long long>(fp));
  const std::string base_name(stem);

  const std::filesystem::path desc_path = folder / (base_name + ".iso");
  if (!WriteDescriptor(desc_path, drive.path(), offset, length, drive.media_bytes())) {
    XELOGW("DISC {}: cannot write descriptor {} (errno {})", drive.path(),
           desc_path.string(), errno);
    return;
  }

  std::string title_id;
  const std::vector<uint8_t> xex = ExtractDefaultXexHeader(drive, offset, gdfx_base);
  if (!xex.empty() && read_title_id) {
    const std::filesystem::path xex_path = folder / (base_name + ".xex");
    std::ofstream xex_out(xex_path, std::ios::binary | std::ios::trunc);
    if (xex_out) {
      xex_out.write(reinterpret_cast<const char*>(xex.data()),
                    std::streamsize(xex.size()));
      xex_out.close();
      title_id = read_title_id(xex_path);
    } else {
      XELOGW("DISC {}: cannot write XEX header {} (errno {})", drive.path(),
             xex_path.string(), errno);
    }
  }

  XELOGW("DISC {}: game \"{}\" at byte {} ({} bytes), title {}", drive.path(),
         display_name, offset, length, title_id.empty() ? std::string("?") : title_id);
  out_games.push_back({display_name, desc_path.string(), length, std::move(title_id)});
}

}  // namespace detail

// Per-drive scan cache so repeated Launcher::Scan() calls reuse the previous scan while
// the same disc stays in the drive, and SkipProbeScope can bypass drive/relay I/O during
// automatic folder-change or cover-finish refreshes.
struct ScanCache {
  struct DriveEntry {
    bool valid = false;
    uint64_t media_bytes = 0;
    uint64_t quick_fp = 0;
    std::string folder;
    std::vector<Game> games;
    std::vector<std::string> notes;
  };
  std::array<DriveEntry, detail::kMaxDrives> drives{};
  Result last_result;
  bool has_last_result = false;

  void Clear() {
    for (auto& d : drives) d = DriveEntry{};
    last_result = {};
    has_last_result = false;
  }
};

inline ScanCache& DefaultCache() {
  static ScanCache cache;
  return cache;
}

class SkipProbeScope {
 public:
  explicit SkipProbeScope(bool enable = true) : prev_(detail::SkipProbeFlag()) {
    if (enable) detail::SkipProbeFlag() = true;
  }
  ~SkipProbeScope() { detail::SkipProbeFlag() = prev_; }
  SkipProbeScope(const SkipProbeScope&) = delete;
  SkipProbeScope& operator=(const SkipProbeScope&) = delete;

 private:
  bool prev_ = false;
};

template <typename Ops>
inline Result ScanWithOps(
    const std::filesystem::path& folder,
    const std::function<std::string(const std::filesystem::path&)>& read_title_id,
    const Ops& ops, uint16_t relay_port = uint16_t(disc_relay::kPort),
    ScanCache* cache = nullptr) {
#if !XBOX360PS5_DISC_DRIVE_ENABLED
  (void)folder;
  (void)read_title_id;
  (void)ops;
  (void)relay_port;
  (void)cache;
  return {};
#else
  if (detail::SkipProbeFlag() && cache && cache->has_last_result) {
    return cache->last_result;
  }

  Result result;

  std::vector<std::pair<int, uint64_t>> relay_drives;
  {
    disc_relay::Client probe;
    if (probe.Connect(relay_port) && probe.List(relay_drives)) {
      XELOGW("DISC: disc helper answers, {} drive(s) with a disc", relay_drives.size());
    }
  }

  int visible_drives = 0;
  for (int i = 0; i < detail::kMaxDrives; ++i) {
    const std::string device_path = "/dev/cd" + std::to_string(i);
    const bool visible = ops.IsCharDevice(device_path.c_str());
    detail::Drive<Ops> drive(ops, device_path);

    if (visible) {
      ++visible_drives;
      drive.OpenDirect();
    }
    if (!drive.is_open()) {
      for (const auto& [num, media] : relay_drives) {
        if (num == i) {
          drive.OpenRelay(i, media, relay_port);
          break;
        }
      }
    }
    if (!drive.is_open()) {
      if (cache) cache->drives[size_t(i)] = ScanCache::DriveEntry{};
      if (visible) {
        XELOGW("DISC {}: not readable (errno {}): no disc, or the drive refused",
               device_path, drive.error());
      }
      continue;
    }

    // Fast path: reuse cached result when media size, quick probe fingerprint and
    // existing descriptors match.
    const uint64_t quick_fp = detail::QuickProbeFingerprint(drive);
    if (cache) {
      const auto& cached = cache->drives[size_t(i)];
      if (cached.valid && cached.media_bytes == drive.media_bytes() &&
          cached.quick_fp == quick_fp && cached.folder == folder.string()) {
        bool descriptors_intact = true;
        for (const auto& g : cached.games) {
          std::error_code ec;
          if (!std::filesystem::is_regular_file(g.descriptor, ec)) {
            descriptors_intact = false;
            break;
          }
        }
        if (descriptors_intact) {
          result.games.insert(result.games.end(), cached.games.begin(),
                              cached.games.end());
          result.notes.insert(result.notes.end(), cached.notes.begin(),
                              cached.notes.end());
          continue;
        }
      }
    }

    XELOGW("DISC {}: {} bytes{}", device_path, drive.media_bytes(),
           drive.via_relay() ? " (through the disc helper)" : "");

    std::vector<Game> drive_games;
    std::vector<std::string> drive_notes;

    // 1. Direct burned Xbox 360 disc (GDFX directly on the disc medium).
    uint64_t direct_gdfx_base = 0;
    if (detail::FindGdfxBase(drive, 0, drive.media_bytes(), direct_gdfx_base)) {
      detail::AddDiscGame(drive, i, folder, read_title_id, "Disc in drive", 0,
                          drive.media_bytes(), drive_games);
    } else {
      // 2. Data DVD holding .iso files (ISO-9660 and/or UDF).
      std::vector<detail::DiscFileEntry> iso_entries;
      std::string volume_label;
      detail::ScanIso9660(drive, iso_entries, volume_label);

      detail::UdfReader<Ops> udf(drive);
      uint32_t root_icb = 0;
      if (udf.Open(root_icb)) {
        std::vector<detail::DiscFileEntry> udf_entries;
        udf.Walk(root_icb, udf_entries);
        if (udf_entries.size() >= iso_entries.size()) {
          iso_entries = std::move(udf_entries);
        }
      } else if (!udf.error().empty()) {
        XELOGW("DISC {}: {}", device_path, udf.error());
      }

      if (!iso_entries.empty()) {
        for (const auto& entry : iso_entries) {
          const std::string stem = std::filesystem::path(entry.name).stem().string();
          const std::string display = "Disc: " + stem;
          detail::AddDiscGame(drive, i, folder, read_title_id, display, entry.offset,
                              entry.length, drive_games);
        }
      } else if (volume_label.size() >= 3 && volume_label.compare(0, 3, "XGD") == 0 &&
                 drive.media_bytes() < detail::kPressedLimitBytes) {
        // 3. No game found: distinguish pressed Xbox 360 discs (< 64 MiB video partition).
        XELOGW("DISC {}: pressed Xbox 360 disc ({}); this drive does not give access to the game",
               device_path, volume_label);
        drive_notes.push_back("original");
      } else {
        XELOGW("DISC {}: no game found (volume \"{}\")", device_path, volume_label);
        drive_notes.push_back("nothing");
      }
    }

    if (cache) {
      auto& slot = cache->drives[size_t(i)];
      slot.valid = true;
      slot.media_bytes = drive.media_bytes();
      slot.quick_fp = quick_fp;
      slot.folder = folder.string();
      slot.games = drive_games;
      slot.notes = drive_notes;
    }

    result.games.insert(result.games.end(), drive_games.begin(), drive_games.end());
    result.notes.insert(result.notes.end(), drive_notes.begin(), drive_notes.end());
  }

  detail::PruneStaleDescriptors(folder, result.games);

  if (visible_drives == 0 && relay_drives.empty()) {
    XELOGW("DISC: no drive visible to the emulator; with a USB drive connected, send the optional disc-helper.elf payload to elfldr (port 9021, serves 127.0.0.1:9302)");
  }
  if (cache) {
    cache->last_result = result;
    cache->has_last_result = true;
  }
  return result;
#endif
}

inline Result Scan(
    const std::filesystem::path& folder,
    const std::function<std::string(const std::filesystem::path&)>& read_title_id) {
  return ScanWithOps(folder, read_title_id, detail::SystemDiscOps{},
                     uint16_t(disc_relay::kPort), &DefaultCache());
}

}  // namespace xbox360ps5::disc_scan
