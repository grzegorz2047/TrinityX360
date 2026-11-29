// SPDX-License-Identifier: MIT
// Fix 226d (tools/source-1.0.2/fixes/226d-null-device-cluster.patch, AdrianCassar/xenia-canary
// 71307c70c0, BSD-3-Clause): the raw cache partitions (\Device\Harddisk0\Partition0, Cache0 and
// Cache1, one NullDevice) report the SectorsPerCluster a title writes in the FATX "XTAF" header at
// offset 0 when it formats one for XMountUtilityDrive, instead of the fixed 0x80 (64 KiB
// clusters). XapiValidateDiskPartitionEx compares BytesPerSector * SectorsPerAllocationUnit with
// the cluster size the title asked for, so Tekken Tag Tournament 2 (32 KiB) and Titanfall (4 KiB)
// failed their utility drive mount. Part 1 of fix 226 until a console test dropped it: the disc
// cache that then starts in Tekken Tag Tournament 2 crashed in XexLoadImageHeaders (fixed by fix
// 230), so 226d may only be in a tree that has fix 230.
// Here, run from the assembled tree's root:
//  (a) fix 230 is in the tree (xenia/kernel/xboxkrnl/xex_load_headers.h);
//  (b) the REAL NullDevice::FormattedSectorsPerCluster: an XTAF header at offset 0 gives its
//      big-endian SectorsPerCluster (byte 8) when it is a non-zero power of two, and 0 for a write
//      at another offset, one shorter than 12 bytes, another magic, 0 or a value that is not a
//      power of two;
//  (c) the REAL NullDevice, NullEntry and NullFile (null_device.cc, null_entry.cc, null_file.cc,
//      device.cc; the base Entry/File members they use are minimal stand-ins below), mounted with
//      the emulator's three null paths: 64 KiB before a format; after Tekken Tag Tournament 2's
//      format (0x40 sectors) on \Cache1, 32 KiB; after Titanfall's (8) on \Cache0, 4 KiB; a write
//      of something else at offset 0, an XTAF header at another offset, one with 3 sectors per
//      cluster and a write through a handle without write access (denied) change nothing; a
//      64 KiB format gives 64 KiB again; a new device (the next launch) starts at 64 KiB;
//  (d) null_device.h keeps the value in a std::atomic that starts at 0x80.
// A tree without fix 226d (NullDevice without set_sectors_per_allocation_unit) is skipped, unless
// its SOURCES.json lists fix 226d as applied (then it fails); "--run-without-fix" runs it there
// anyway, and it fails: the device answers 64 KiB after every format.
#define FMT_HEADER_ONLY
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <strings.h>
#include <vector>

#include "xenia/base/logging.h"
#include "xenia/base/mutex.cc"
#include "xenia/vfs/device.h"
#include "xenia/vfs/devices/null_device.h"
#include "xenia/vfs/devices/null_entry.h"
#include "xenia/vfs/devices/null_file.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"

#if __has_include("xenia/kernel/xboxkrnl/xex_load_headers.h")
#define HAVE_FIX_230 1
#else
#define HAVE_FIX_230 0
#endif

// The real code under test.
#include "xenia/vfs/device.cc"
#include "xenia/vfs/devices/null_device.cc"
#include "xenia/vfs/devices/null_entry.cc"
#include "xenia/vfs/devices/null_file.cc"

// Stand-ins for what the code above links against (logging, the base Entry and File of
// xenia/vfs/entry.cc, which the null device only constructs and asks for its device).
namespace xe {
void AssertFailed(const char* expression, const char* file, int line) {
  std::fprintf(stderr, "AssertFailed: %s (%s:%d)\n", expression, file, line);
  std::abort();
}
int xe_strcasecmp(const char* string1, const char* string2) { return strcasecmp(string1, string2); }
namespace logging {
bool ShouldLog(LogLevel, uint32_t) { return false; }
void AppendLogLine(LogLevel, const char, const std::string_view, uint32_t) {}
namespace internal {
uint32_t GetLogLevel() { return 0; }
std::pair<char*, size_t> GetThreadBuffer() {
  static thread_local char buffer[4096];
  return {buffer, sizeof(buffer)};
}
void AppendLogLine(LogLevel, const char, size_t) {}
}  // namespace internal
}  // namespace logging
namespace vfs {
Entry::Entry(Device* device, Entry* parent, const std::string_view path)
    : device_(device),
      parent_(parent),
      path_(path),
      name_(path),
      attributes_(0),
      size_(0),
      allocation_size_(0),
      create_timestamp_(0),
      access_timestamp_(0),
      write_timestamp_(0),
      delete_on_close_(false) {}
Entry::~Entry() = default;
void Entry::Dump(xe::StringBuffer*, int) {}
bool Entry::is_read_only() const { return device_->is_read_only(); }
File::File(uint32_t file_access, Entry* entry) : file_access_(file_access), entry_(entry) {}
File::~File() = default;
}  // namespace vfs
}  // namespace xe

namespace {

using xe::X_STATUS;
int failures = 0;
void Expect(bool ok, const std::string& what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAIL", what.c_str());
  if (!ok) ++failures;
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

std::string Squeezed(const std::string& text) {
  std::string out;
  for (char c : text) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
  }
  return out;
}

std::string Hex(uint64_t value) {
  char text[32];
  std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
  return text;
}

// What fix 226d adds to NullDevice (a template, so a tree without it still compiles).
template <class Device>
constexpr bool kReportsFormattedCluster = requires(Device& device) {
  device.set_sectors_per_allocation_unit(8u);
};
template <class Device>
constexpr bool kParsesFatxHeader = requires {
  Device::FormattedSectorsPerCluster(static_cast<const uint8_t*>(nullptr), size_t{0}, size_t{0});
};

std::vector<uint8_t> FatxHeader(uint32_t sectors_per_cluster, uint32_t magic = 0x58544146) {
  std::vector<uint8_t> header(0x1000, 0);
  xe::store_and_swap<uint32_t>(header.data(), magic);  // "XTAF"
  xe::store_and_swap<uint32_t>(header.data() + 4, 0x12345678);  // serial number
  xe::store_and_swap<uint32_t>(header.data() + 8, sectors_per_cluster);
  xe::store_and_swap<uint32_t>(header.data() + 12, 1);  // root directory cluster
  return header;
}

// ---- (b) the header parser ---------------------------------------------------------------------

template <class Device>
void CheckParser() {
  if constexpr (kParsesFatxHeader<Device>) {
    struct Case {
      std::vector<uint8_t> data;
      size_t size;
      size_t offset;
      uint32_t expected;
      const char* what;
    };
    const std::vector<Case> cases = {
        {FatxHeader(0x40), 0x1000, 0, 0x40, "Tekken Tag Tournament 2's header (0x40, 32 KiB)"},
        {FatxHeader(8), 0x1000, 0, 8, "Titanfall's header (8, 4 KiB)"},
        {FatxHeader(0x80), 0x1000, 0, 0x80, "a 64 KiB header (0x80)"},
        {FatxHeader(1), 12, 0, 1, "a 12-byte header with 1 sector per cluster"},
        {FatxHeader(0x40), 11, 0, 0, "11 bytes (shorter than the header's first 12)"},
        {FatxHeader(0x40), 0x1000, 0x200, 0, "an XTAF header at offset 0x200"},
        {FatxHeader(0x40, 0x46415458), 0x1000, 0, 0, "another magic (FATX)"},
        {FatxHeader(0), 0x1000, 0, 0, "0 sectors per cluster"},
        {FatxHeader(3), 0x1000, 0, 0, "3 sectors per cluster (not a power of two)"},
        {FatxHeader(0x60), 0x1000, 0, 0, "0x60 sectors per cluster (not a power of two)"},
    };
    for (const Case& c : cases) {
      const uint32_t got = Device::FormattedSectorsPerCluster(c.data.data(), c.size, c.offset);
      Expect(got == c.expected, std::string("FormattedSectorsPerCluster, ") + c.what + ": " +
                                    Hex(got) + " (expected " + Hex(c.expected) + ")");
    }
  } else {
    Expect(false, "NullDevice::FormattedSectorsPerCluster exists (fix 226d)");
  }
}

// ---- (c) the mounted device ------------------------------------------------------------------

struct Volume {
  std::unique_ptr<xe::vfs::NullDevice> device;
  xe::vfs::Entry* cache0 = nullptr;
  xe::vfs::Entry* cache1 = nullptr;
  xe::vfs::Entry* partition0 = nullptr;
};

Volume Mount() {
  Volume volume;
  // As Emulator::CompleteLaunch mounts it.
  auto null_paths = {std::string("\\Partition0"), std::string("\\Cache0"), std::string("\\Cache1")};
  volume.device = std::make_unique<xe::vfs::NullDevice>("\\Device\\Harddisk0", null_paths);
  Expect(volume.device->Initialize(), "NullDevice::Initialize");
  volume.cache0 = volume.device->ResolvePath("\\Cache0");
  volume.cache1 = volume.device->ResolvePath("\\Cache1");
  volume.partition0 = volume.device->ResolvePath("\\Partition0");
  Expect(volume.cache0 && volume.cache1 && volume.partition0,
         "the three raw partitions resolve (\\Cache0, \\Cache1, \\Partition0)");
  return volume;
}

uint32_t ClusterBytes(const xe::vfs::Device& device) {
  return device.sectors_per_allocation_unit() * device.bytes_per_sector();
}

X_STATUS Write(xe::vfs::Entry* entry, uint32_t access, const std::vector<uint8_t>& data,
               size_t offset) {
  xe::vfs::File* file = nullptr;
  X_STATUS status = entry->Open(access, &file);
  if (status != X_STATUS_SUCCESS || !file) return status ? status : X_STATUS_UNSUCCESSFUL;
  size_t written = 0;
  status = file->WriteSync(std::span<const uint8_t>(data.data(), data.size()), offset, &written);
  file->Destroy();
  return status;
}

void CheckMounted() {
  using xe::vfs::FileAccess;
  const uint32_t write = FileAccess::kFileReadData | FileAccess::kFileWriteData;
  const uint32_t read_only = FileAccess::kFileReadData;
  Volume volume = Mount();
  if (!volume.cache0 || !volume.cache1 || !volume.partition0) return;
  const auto& device = *volume.device;
  auto expect_cluster = [&](uint32_t bytes, const std::string& what) {
    const uint32_t reported = ClusterBytes(device);
    Expect(device.bytes_per_sector() == 0x200 && reported == bytes,
           what + ": " + Hex(bytes) + " bytes per cluster (reported " + Hex(reported) + ", " +
               Hex(device.sectors_per_allocation_unit()) + " sectors of 0x200)");
  };
  expect_cluster(0x10000, "before a format (the STFC/cache value)");

  struct Step {
    xe::vfs::Entry* entry;
    uint32_t access;
    std::vector<uint8_t> data;
    size_t offset;
    X_STATUS status;
    uint32_t cluster_after;
    const char* what;
  };
  std::vector<uint8_t> zeros(0x1000, 0);
  const std::vector<Step> steps = {
      {volume.cache1, write, FatxHeader(0x40), 0, X_STATUS_SUCCESS, 0x8000,
       "Tekken Tag Tournament 2 formats \\Cache1 with 0x40 sectors per cluster"},
      {volume.cache0, write, FatxHeader(8), 0, X_STATUS_SUCCESS, 0x1000,
       "Titanfall formats \\Cache0 with 8 sectors per cluster"},
      {volume.cache0, write, zeros, 0, X_STATUS_SUCCESS, 0x1000,
       "a write of zeros at offset 0 (no XTAF header) changes nothing"},
      {volume.cache1, write, FatxHeader(0x40), 0x1000, X_STATUS_SUCCESS, 0x1000,
       "an XTAF header written at offset 0x1000 changes nothing"},
      {volume.partition0, write, FatxHeader(3), 0, X_STATUS_SUCCESS, 0x1000,
       "an XTAF header with 3 sectors per cluster changes nothing"},
      {volume.cache1, read_only, FatxHeader(0x40), 0, X_STATUS_ACCESS_DENIED, 0x1000,
       "a write through a handle without write access is denied and changes nothing"},
      {volume.partition0, write, FatxHeader(0x80), 0, X_STATUS_SUCCESS, 0x10000,
       "a format with 0x80 sectors per cluster gives 64 KiB again"},
  };
  for (const Step& step : steps) {
    const X_STATUS status = Write(step.entry, step.access, step.data, step.offset);
    Expect(status == step.status, std::string(step.what) + ": status " + Hex(status));
    expect_cluster(step.cluster_after, step.what);
  }
  // The device is made anew at each launch, so the next game starts at 64 KiB.
  Write(volume.cache1, write, FatxHeader(0x40), 0);
  Volume next = Mount();
  if (next.device) {
    const uint32_t reported = ClusterBytes(*next.device);
    Expect(reported == 0x10000, "a new device (the next launch) starts at 64 KiB (reported " +
                                    Hex(reported) + ")");
  }
}

// ---- (d) the header's member ----------------------------------------------------------------

void CheckHeader() {
  const std::string header =
      Squeezed(Read(".deps/xenia-canary/src/xenia/vfs/devices/null_device.h"));
  Expect(header.find("std::atomic<uint32_t>sectors_per_allocation_unit_{0x80};") != std::string::npos,
         "null_device.h keeps the value in a std::atomic<uint32_t> that starts at 0x80");
  Expect(header.find("uint32_tsectors_per_allocation_unit()constoverride{return0x80;}") ==
             std::string::npos,
         "null_device.h no longer answers a fixed 0x80");
}

bool TreeListsFix226d() {
  return Read("SOURCES.json").find("\"tools/source-1.0.2/fixes/226d-null-device-cluster.patch\"") !=
         std::string::npos;
}

template <class Device>
int Run(bool run_without_fix) {
  constexpr bool with_fix = kReportsFormattedCluster<Device> && kParsesFatxHeader<Device>;
  if constexpr (!with_fix) {
    if (!run_without_fix) {
      if (TreeListsFix226d()) {
        std::printf("FAIL: SOURCES.json lists fix 226d as applied, but NullDevice has no "
                    "set_sectors_per_allocation_unit / FormattedSectorsPerCluster\n");
        return 1;
      }
      std::printf("skip check-null-device-cluster (fix 226d left out of this tree)\n");
      return 0;
    }
  }
  Expect(HAVE_FIX_230, "fix 230 is in the tree (xex_load_headers.h): 226d only comes with it");
  CheckParser<Device>();
  CheckMounted();
  CheckHeader();
  if (failures) {
    std::printf("FAIL: check-null-device-cluster (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-null-device-cluster");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool run_without_fix = argc > 1 && std::strcmp(argv[1], "--run-without-fix") == 0;
  return Run<xe::vfs::NullDevice>(run_without_fix);
}
