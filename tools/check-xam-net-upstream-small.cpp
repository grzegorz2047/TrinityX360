// SPDX-License-Identifier: MIT
// Fix 226 (tools/source-1.0.2/fixes/226-xam-net-upstream-small.patch): three small XAM and network
// fixes from AdrianCassar/xenia-canary (BSD-3-Clause, Xenia authors):
//  - ecbb5c4458: XamGetCountry read the 1-byte country setting as uint32_t, and XConfig::ReadSetting
//    answers 0 for a type of another size: every title saw country 0;
//  - a29f664b99: getsockname/getpeername read the guest's length through a pointer the guest may
//    pass as null (guest address 0); now the whole XSOCKADDR_IN is always written and the length
//    only when there is a pointer;
//  - e38dcae7c3: XNetInAddrToXnAddr's static peer caches were read and written from several guest
//    threads with no lock, and its operator[] reads cached empty entries (a peer looked up before
//    the server knew it was never looked up again). Now under XLiveAPI::xnaddrCacheMutex, lookups
//    with find(). Ours on top: a peer the server did not know is asked for again only after a
//    pause (xbox360ps5/xnet_peer_retry.hpp), not on every call, since each ask is a blocking
//    players/find request.
// Dropped from the fix after a console test: 71307c70c0 (the raw cache partitions report the
// SectorsPerCluster a title writes in an XTAF header). It let Tekken Tag Tournament 2 mount its
// utility drive with 32 KiB clusters, and the disc cache that then started crashed in our
// XexLoadImageHeaders (fix 230's bug). It came back as fix 226d, together with fix 230: part (a)
// below skips itself when 226d is in the tree (tools/check-null-device-cluster.cpp checks it then).
// Here, run from the assembled tree's root:
//  (a) the REAL NullDevice, NullEntry and NullFile (null_device.cc, null_entry.cc, null_file.cc,
//      device.cc; the base Entry/File members they use are minimal stand-ins below), mounted with
//      the emulator's three null paths, still report the fixed 64 KiB cluster (0x80 sectors of
//      0x200 bytes) before and after XTAF headers with 8, 0x40 and 1 sectors per cluster on
//      \Cache0, \Cache1 and \Partition0; NullDevice has no set_sectors_per_allocation_unit or
//      FormattedSectorsPerCluster and null_device.h still answers "return 0x80;", so 71307c70c0
//      cannot come back unnoticed. When fix 226d (that change, with fix 230) is applied, its
//      NullDevice has both members and this part is skipped; a SOURCES.json that lists 226d
//      for a tree whose NullDevice lacks them fails;
//  (b) the REAL XConfig (xconfig.cc, on a temporary settings file): the country field is one byte,
//      ReadSetting<uint32_t> of it answers 0 (the old XamGetCountry) and ReadSetting<uint8_t>
//      answers the country written, for several countries;
//  (c) the sources: XamGetCountry_entry and every other ReadSetting of XCONFIG_USER_COUNTRY in the
//      kernel read a type of the field's size; getsockname/getpeername never read *addrlen_ptr and
//      write it only under "if (addrlen_ptr)", with native_len = sizeof(XSOCKADDR_IN); every use of
//      macAddressCache/sessionIdCache (member call or subscript) in the kernel sits in a scope that
//      holds xnaddrCacheMutex, and no subscript of them is read;
//  (d) the REAL PeerLookupRetry (xnet_peer_retry.hpp): the pause after a miss (at least 2 s,
//      four times the request, at most 120 s), a found peer forgotten, at most 256 addresses
//      (ended pauses dropped first); a title resolving one peer every 16 ms for 60 s against a
//      server that answers in 50 ms and learns the peer at 20 s asks about 10 times and finds the
//      peer within one pause (upstream's every-call asking: hundreds of requests; the old
//      cached-empty answer: never found); a server that never answers (30 s timeout) takes at
//      most a fifth of the title's time; XNetInAddrToXnAddr asks only when MayAsk says so and
//      notes every answer, and clearXnaddrCache clears the pauses too.
// A tree without fix 226 (no xbox360ps5/xnet_peer_retry.hpp) is skipped, unless its SOURCES.json
// lists fix 226 as applied (then it fails); "--run-without-fix" runs it there anyway, and it
// fails: XamGetCountry's uint32_t read, getsockname's *addrlen_ptr read, the caches used without a
// lock and read by subscript, no retry pause (part (a) passes there: the base tree reports 64 KiB).
#define FMT_HEADER_ONLY
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <strings.h>
#include <vector>

#include "xenia/base/logging.h"
#include "xenia/base/mutex.cc"
#include "xenia/kernel/util/net_utils.h"
#include "xenia/kernel/xconfig.h"
#include "xenia/vfs/device.h"
#include "xenia/vfs/devices/null_device.h"
#include "xenia/vfs/devices/null_entry.h"
#include "xenia/vfs/devices/null_file.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"

#if __has_include("xbox360ps5/xnet_peer_retry.hpp")
#define HAVE_PEER_RETRY 1
#include "xbox360ps5/xnet_peer_retry.hpp"
#else
#define HAVE_PEER_RETRY 0
#endif

// The real code under test.
#include "xenia/kernel/xconfig.cc"
#include "xenia/vfs/device.cc"
#include "xenia/vfs/devices/null_device.cc"
#include "xenia/vfs/devices/null_entry.cc"
#include "xenia/vfs/devices/null_file.cc"

// Stand-ins for what the code above links against (logging, the host file functions, the base
// Entry and File of xenia/vfs/entry.cc, which the null device only constructs and asks for its
// device).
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
namespace filesystem {
bool CreateEmptyFile(const std::filesystem::path& path) {
  std::ofstream out(path, std::ios::binary);
  return bool(out);
}
FILE* OpenFile(const std::filesystem::path& path, const std::string_view mode) {
  return std::fopen(path.string().c_str(), std::string(mode).c_str());
}
}  // namespace filesystem
std::string path_to_utf8(const std::filesystem::path& path) { return path.string(); }
void copy_and_swap_16_aligned(void* dest, const void* src, size_t count) {
  auto* d = static_cast<uint16_t*>(dest);
  auto* s = static_cast<const uint16_t*>(src);
  for (size_t i = 0; i < count; ++i) d[i] = xe::byte_swap(s[i]);
}
void copy_and_swap_16_unaligned(void* dest, const void* src, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    uint16_t value;
    std::memcpy(&value, static_cast<const uint8_t*>(src) + 2 * i, 2);
    value = xe::byte_swap(value);
    std::memcpy(static_cast<uint8_t*>(dest) + 2 * i, &value, 2);
  }
}
namespace kernel {
// MacAddress (util/net_utils.cc) as far as XConfig::SetDefaults uses it.
MacAddress::MacAddress(const uint8_t* macaddress) {
  std::memcpy(mac_address_, macaddress, MacAddressSize);
}
MacAddress::MacAddress(uint64_t macaddress) {
  for (int i = 0; i < MacAddressSize; ++i)
    mac_address_[i] = uint8_t(macaddress >> (8 * (MacAddressSize - 1 - i)));
}
MacAddress::~MacAddress() {}
std::vector<uint8_t> MacAddress::to_array() const {
  return std::vector<uint8_t>(mac_address_, mac_address_ + MacAddressSize);
}
uint64_t MacAddress::to_uint64() const {
  uint64_t value = 0;
  for (int i = 0; i < MacAddressSize; ++i) value = (value << 8) | mac_address_[i];
  return value;
}
MacAddress GenerateMacAddress() { return MacAddress(static_cast<uint64_t>(0x00225F000001ull)); }
}  // namespace kernel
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

std::string Hex(uint64_t value) {
  char text[32];
  std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
  return text;
}

// ---- (a) the null device keeps 64 KiB clusters ---------------------------------------------

std::string Squeezed(const std::string& text);

std::vector<uint8_t> FatxHeader(uint32_t sectors_per_cluster) {
  std::vector<uint8_t> header(0x1000, 0);
  xe::store_and_swap<uint32_t>(header.data(), 0x58544146);  // "XTAF"
  xe::store_and_swap<uint32_t>(header.data() + 4, 0x12345678);  // serial number
  xe::store_and_swap<uint32_t>(header.data() + 8, sectors_per_cluster);
  xe::store_and_swap<uint32_t>(header.data() + 12, 1);  // root directory cluster
  return header;
}

// What 71307c70c0 (fix 226's dropped part 1) added to NullDevice.
template <class Device>
constexpr bool kReportsFormattedCluster = requires(Device& device) {
  device.set_sectors_per_allocation_unit(8u);
};
template <class Device>
constexpr bool kParsesFatxHeader = requires {
  Device::FormattedSectorsPerCluster(static_cast<const uint8_t*>(nullptr), size_t{0}, size_t{0});
};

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

bool TreeListsFix226d() {
  return Read("SOURCES.json").find("\"tools/source-1.0.2/fixes/226d-null-device-cluster.patch\"") !=
         std::string::npos;
}

// Fix 226 no longer carries 71307c70c0: with it, Tekken Tag Tournament 2 mounted its utility drive
// (32 KiB clusters), and the disc cache that then started crashed in XexLoadImageHeaders (fix 230's
// bug). It came back as fix 226d together with fix 230: with 226d in the tree the 64 KiB guard
// below is skipped (check-null-device-cluster.cpp checks the formatted cluster instead).
template <class Device>
void CheckNullDevice() {
  using xe::vfs::FileAccess;
  const uint32_t write = FileAccess::kFileReadData | FileAccess::kFileWriteData;
  if constexpr (kReportsFormattedCluster<Device> || kParsesFatxHeader<Device>) {
    Expect(kReportsFormattedCluster<Device> && kParsesFatxHeader<Device>,
           "fix 226d: NullDevice has both set_sectors_per_allocation_unit and "
           "FormattedSectorsPerCluster");
    std::puts("skip part (a), the 64 KiB guard: fix 226d is applied "
              "(check-null-device-cluster.cpp checks the formatted cluster)");
    return;
  }
  Expect(!TreeListsFix226d(),
         "SOURCES.json does not list fix 226d for a NullDevice without its members");
  Expect(!kReportsFormattedCluster<Device> && !kParsesFatxHeader<Device>,
         "NullDevice has no set_sectors_per_allocation_unit / FormattedSectorsPerCluster "
         "(71307c70c0 stays out without fix 226d)");
  const std::string header =
      Squeezed(Read(".deps/xenia-canary/src/xenia/vfs/devices/null_device.h"));
  Expect(header.find("uint32_tsectors_per_allocation_unit()constoverride{return0x80;}") !=
             std::string::npos,
         "null_device.h still answers sectors_per_allocation_unit() with a fixed 0x80");

  Volume volume = Mount();
  if (!volume.cache0) return;
  const auto& device = *volume.device;
  Expect(device.bytes_per_sector() == 0x200 && device.sectors_per_allocation_unit() == 0x80 &&
             ClusterBytes(device) == 0x10000,
         "before a format: 0x80 sectors of 0x200 bytes (64 KiB clusters, the STFC/cache value)");
  // Titanfall formats with 4 KiB clusters (8 sectors), Tekken Tag Tournament 2 with 32 KiB (0x40).
  struct Format {
    xe::vfs::Entry* entry;
    const char* name;
    uint32_t sectors;
  };
  for (const Format& format : {Format{volume.cache0, "\\Cache0", 8},
                               Format{volume.cache1, "\\Cache1", 0x40},
                               Format{volume.partition0, "\\Partition0", 1}}) {
    Expect(Write(format.entry, write, FatxHeader(format.sectors), 0) == X_STATUS_SUCCESS,
           std::string("the XTAF header write on ") + format.name + " succeeds");
    const uint32_t reported = ClusterBytes(device);
    Expect(device.sectors_per_allocation_unit() == 0x80 && reported == 0x10000,
           std::string("after an XTAF header with ") + Hex(format.sectors) +
               " sectors per cluster on " + format.name +
               ": still 64 KiB clusters (reported " + Hex(reported) + ")");
  }
}

// ---- (b) the country setting ---------------------------------------------------------------

void CheckCountry() {
  namespace k = xe::kernel;
  const auto dir = std::filesystem::temp_directory_path() / "check-xam-net-upstream-small";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir, error);
  {
    k::XConfig config(dir / "xconfig.bin");
    Expect(config.GetSettingSize(k::XCONFIG_USER_CATEGORY, k::XCONFIG_USER_COUNTRY) == 1,
           "XCONFIG_USER_COUNTRY is a 1-byte setting");
    Expect(config.ReadSetting<uint8_t>(k::XCONFIG_USER_CATEGORY, k::XCONFIG_USER_COUNTRY) ==
               static_cast<uint8_t>(xe::XOnlineCountry::kUnitedStates),
           "the default country reads back as one byte (United States)");
    for (uint8_t country : {uint8_t(0x67), uint8_t(0x0C), uint8_t(0xFE), uint8_t(1)}) {
      config.WriteSetting(k::XCONFIG_USER_CATEGORY, k::XCONFIG_USER_COUNTRY, &country);
      const uint32_t as_word =
          config.ReadSetting<uint32_t>(k::XCONFIG_USER_CATEGORY, k::XCONFIG_USER_COUNTRY);
      const uint32_t as_byte =
          config.ReadSetting<uint8_t>(k::XCONFIG_USER_CATEGORY, k::XCONFIG_USER_COUNTRY);
      Expect(as_word == 0, "country " + Hex(country) +
                               ": ReadSetting<uint32_t> answers 0 (the old XamGetCountry's read)");
      Expect(as_byte == country, "country " + Hex(country) + ": ReadSetting<uint8_t> answers it");
    }
  }
  std::filesystem::remove_all(dir, error);
}

// ---- (c) the sources -----------------------------------------------------------------------

const char* const kKernel = ".deps/xenia-canary/src/xenia/kernel";

// The body of the function whose definition starts with `head` (from its first '{' to the
// matching '}'), or "".
std::string Body(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return {};
  const size_t open = text.find('{', at);
  if (open == std::string::npos) return {};
  int depth = 0;
  for (size_t i = open; i < text.size(); ++i) {
    if (text[i] == '{') ++depth;
    if (text[i] == '}' && --depth == 0) return text.substr(open, i - open + 1);
  }
  return {};
}

std::string Squeezed(const std::string& text) {
  std::string out;
  for (char c : text)
    if (c != ' ' && c != '\n' && c != '\r' && c != '\t') out += c;
  return out;
}

std::vector<std::filesystem::path> Sources(const std::string& root) {
  std::vector<std::filesystem::path> files;
  std::error_code error;
  for (auto it = std::filesystem::recursive_directory_iterator(root, error);
       !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
    const auto ext = it->path().extension().string();
    if (ext == ".cc" || ext == ".cpp" || ext == ".h") files.push_back(it->path());
  }
  return files;
}

void CheckCountrySources() {
  const std::string locale = Read(std::string(kKernel) + "/xam/xam_locale.cc");
  const std::string body = Squeezed(Body(locale, "dword_result_t XamGetCountry_entry("));
  Expect(!body.empty(), "XamGetCountry_entry found in xam_locale.cc");
  Expect(body.find("ReadSetting<uint8_t>(XCONFIG_USER_CATEGORY") != std::string::npos &&
             body.find("XCONFIG_USER_COUNTRY") != std::string::npos,
         "XamGetCountry_entry reads XCONFIG_USER_COUNTRY with ReadSetting<uint8_t>");
  // Every ReadSetting<T>(…XCONFIG_USER_COUNTRY) in the kernel reads one byte.
  int reads = 0, wrong = 0;
  for (const auto& path : Sources(kKernel)) {
    const std::string text = Squeezed(Read(path.string()));
    for (size_t at = text.find("ReadSetting<"); at != std::string::npos;
         at = text.find("ReadSetting<", at + 1)) {
      const size_t close = text.find(';', at);
      const std::string call = text.substr(at, close - at);
      if (call.find("XCONFIG_USER_COUNTRY)") == std::string::npos) continue;
      ++reads;
      if (call.rfind("ReadSetting<uint8_t>", 0) != 0) {
        ++wrong;
        std::printf("  %s: %s\n", path.string().c_str(), call.substr(0, 40).c_str());
      }
    }
  }
  Expect(reads >= 5 && wrong == 0, "all " + std::to_string(reads) +
                                       " reads of XCONFIG_USER_COUNTRY in the kernel use uint8_t");
}

void CheckSocketNameSources() {
  const std::string net = Read(std::string(kKernel) + "/xam/xam_net.cc");
  for (const char* name : {"NetDll_getpeername_entry(", "NetDll_getsockname_entry("}) {
    const std::string body = Squeezed(Body(net, std::string("dword_result_t ") + name));
    Expect(!body.empty(), std::string(name) + " found");
    Expect(body.find("socklen_tnative_len=sizeof(XSOCKADDR_IN);") != std::string::npos,
           std::string(name) + " sizes the address itself (sizeof(XSOCKADDR_IN))");
    // The only use of *addrlen_ptr is the store under the null test.
    size_t uses = 0;
    for (size_t at = body.find("*addrlen_ptr"); at != std::string::npos;
         at = body.find("*addrlen_ptr", at + 1))
      ++uses;
    Expect(uses == 1 && body.find("if(addrlen_ptr){*addrlen_ptr=native_len;}") != std::string::npos,
           std::string(name) + " never reads *addrlen_ptr and writes it only when it is not null");
  }
}

// Every member call or subscript of the XNet address caches sits in a brace scope (or an
// enclosing one) that took a lock on XLiveAPI::xnaddrCacheMutex before it.
void CheckCacheLockSources() {
  const std::string header = Read(std::string(kKernel) + "/XLiveAPI.h");
  Expect(Squeezed(header).find("inlinestaticstd::mutexxnaddrCacheMutex;") != std::string::npos,
         "XLiveAPI.h declares the static xnaddrCacheMutex");
  int uses = 0, unlocked = 0, subscript_reads = 0;
  for (const auto& path : Sources(kKernel)) {
    const std::string text = Squeezed(Read(path.string()));
    if (text.find("macAddressCache") == std::string::npos &&
        text.find("sessionIdCache") == std::string::npos)
      continue;
    std::vector<bool> scopes = {false};  // whether each open scope holds the lock
    for (size_t i = 0; i < text.size(); ++i) {
      const char c = text[i];
      if (c == '{') {
        scopes.push_back(false);
        continue;
      }
      if (c == '}') {
        if (scopes.size() > 1) scopes.pop_back();
        continue;
      }
      const auto at = [&](const char* word) { return text.compare(i, std::strlen(word), word) == 0; };
      if (at("lock_guard") || at("unique_lock") || at("scoped_lock")) {
        const size_t end = text.find(';', i);
        if (text.substr(i, end - i).find("xnaddrCacheMutex") != std::string::npos)
          scopes.back() = true;
        continue;
      }
      for (const char* cache : {"macAddressCache", "sessionIdCache"}) {
        const size_t length = std::strlen(cache);
        if (text.compare(i, length, cache) != 0) continue;
        const char next = i + length < text.size() ? text[i + length] : '\0';
        if (next != '.' && next != '[') break;  // a declaration or a reference passed on
        ++uses;
        bool locked = false;
        for (bool scope : scopes) locked = locked || scope;
        if (!locked) {
          ++unlocked;
          std::printf("  unlocked: %s: ...%s...\n", path.string().c_str(),
                      text.substr(i, 40).c_str());
        }
        if (next == '[') {
          const size_t close = text.find(']', i);
          const bool store = close != std::string::npos && close + 1 < text.size() &&
                             text[close + 1] == '=' && text[close + 2] != '=';
          if (!store) ++subscript_reads;
        }
        i += length - 1;
        break;
      }
    }
  }
  Expect(uses >= 5, std::to_string(uses) + " uses of the XNet address caches found");
  Expect(unlocked == 0, "every use of macAddressCache/sessionIdCache holds xnaddrCacheMutex");
  Expect(subscript_reads == 0, "no subscript of them is read (no empty entry is cached)");
}

// ---- (d) the retry pause -------------------------------------------------------------------

#if HAVE_PEER_RETRY
using Retry = xbox360ps5::xnet::PeerLookupRetry;
using std::chrono::milliseconds;
using std::chrono::seconds;

Retry::Clock::duration Seconds(double value) {
  return std::chrono::duration_cast<Retry::Clock::duration>(std::chrono::duration<double>(value));
}

// XNetInAddrToXnAddr's decision for one peer, as in xam_net.cc: cached -> no ask; else ask when
// MayAsk, then note the answer. `policy` 0: ours; 1: upstream (ask on every uncached call);
// 2: before the fix (the first answer, empty or not, is kept for good).
struct TitleRun {
  int asks = 0;
  double found_at = -1;  // seconds
  double blocked = 0;    // seconds spent in requests
};

TitleRun SimulateTitle(int policy, double call_every, double run_for, double server_takes,
                       double server_knows_from) {
  Retry retry;
  TitleRun run;
  const Retry::Clock::time_point t0{};
  bool cached = false, cached_empty = false;
  double t = 0;
  const uint32_t ip = 0x0A000002;
  while (t < run_for) {
    bool ask = !cached;
    if (policy == 0) ask = ask && retry.MayAsk(ip, t0 + Seconds(t));
    if (policy == 2) ask = ask && !cached_empty;
    if (ask) {
      ++run.asks;
      t += server_takes;
      run.blocked += server_takes;
      if (t >= server_knows_from) {
        cached = true;
        run.found_at = t;
        retry.NoteFound(ip);
      } else {
        cached_empty = true;
        retry.NoteMiss(ip, t0 + Seconds(t), Seconds(server_takes));
      }
    }
    t += call_every;
  }
  return run;
}

void CheckPeerRetry() {
  Expect(Retry::PauseAfter(Retry::Clock::duration::zero()) == seconds(2),
         "a miss answered at once pauses 2 s");
  Expect(Retry::PauseAfter(milliseconds(100)) == seconds(2), "a 100 ms miss pauses 2 s");
  Expect(Retry::PauseAfter(seconds(1)) == seconds(4), "a 1 s miss pauses 4 s");
  Expect(Retry::PauseAfter(seconds(30)) == seconds(120), "a 30 s (timed out) miss pauses 120 s");
  Expect(Retry::PauseAfter(seconds(300)) == seconds(120), "the pause is at most 120 s");

  Retry retry;
  const Retry::Clock::time_point t0{};
  Expect(retry.MayAsk(1, t0), "an address never asked for may be asked");
  retry.NoteMiss(1, t0, milliseconds(50));
  Expect(!retry.MayAsk(1, t0 + milliseconds(1999)), "not again within the pause");
  Expect(retry.MayAsk(1, t0 + seconds(2)), "again when the pause ends");
  Expect(retry.MayAsk(2, t0 + milliseconds(1)), "another address is not paused");
  retry.NoteFound(1);
  Expect(retry.size() == 0 && retry.MayAsk(1, t0), "a found peer is forgotten");
  retry.NoteMiss(3, t0, seconds(0));
  retry.Clear();
  Expect(retry.size() == 0 && retry.MayAsk(3, t0), "Clear forgets every pause");

  // At most kMaxEntries addresses: ended pauses go first, then the one ending first.
  Retry many;
  for (uint32_t ip = 0; ip < Retry::kMaxEntries - 1; ++ip) many.NoteMiss(ip, t0, seconds(30));
  many.NoteMiss(1000, t0, seconds(0));  // ends at 2 s
  Expect(many.size() == Retry::kMaxEntries, "256 addresses kept");
  many.NoteMiss(2000, t0 + seconds(3), seconds(30));
  Expect(many.size() == Retry::kMaxEntries && many.MayAsk(1000, t0 + seconds(3)) &&
             !many.MayAsk(0, t0 + seconds(3)) && !many.MayAsk(2000, t0 + seconds(3)),
         "a full table drops the ended pause, not a running one");
  many.NoteMiss(3000, t0 + seconds(4), seconds(0));  // every pause still running
  Expect(many.size() == Retry::kMaxEntries && !many.MayAsk(3000, t0 + seconds(4)),
         "a full table stays at 256 and keeps the new pause");
  for (uint32_t ip = 4000; ip < 6000; ++ip) many.NoteMiss(ip, t0 + seconds(5), seconds(0));
  Expect(many.size() == Retry::kMaxEntries, "2000 more addresses: still 256");

  const TitleRun ours = SimulateTitle(0, 0.016, 60, 0.05, 20);
  const TitleRun upstream = SimulateTitle(1, 0.016, 60, 0.05, 20);
  const TitleRun before = SimulateTitle(2, 0.016, 60, 0.05, 20);
  std::printf("  peer known at 20 s: ours %d asks, found at %.2f s; upstream %d asks, found at "
              "%.2f s; before the fix %d ask(s), found at %.2f s\n",
              ours.asks, ours.found_at, upstream.asks, upstream.found_at, before.asks,
              before.found_at);
  Expect(ours.asks <= 12, "ours asks about every 2 s until the server knows the peer");
  Expect(ours.found_at >= 20 && ours.found_at <= 20 + 2.0 + 0.05 + 0.016 + 0.001,
         "ours finds the peer within one pause of the server learning it");
  Expect(upstream.asks > 200 && upstream.found_at >= 20,
         "(upstream) asks on nearly every call until the server knows the peer");
  Expect(before.asks == 1 && before.found_at < 0, "(before the fix) the peer is never found");

  const TitleRun silent = SimulateTitle(0, 0.016, 1200, 30, 1e9);
  const TitleRun silent_upstream = SimulateTitle(1, 0.016, 1200, 30, 1e9);
  std::printf("  silent server, 30 s timeouts over 20 min: ours %d asks, %.0f%% blocked; upstream "
              "%d asks, %.0f%% blocked\n",
              silent.asks, 100 * silent.blocked / 1200, silent_upstream.asks,
              100 * silent_upstream.blocked / 1200);
  Expect(silent.blocked / 1200 <= 0.21, "a server that never answers costs at most a fifth");
  Expect(silent_upstream.blocked / 1200 >= 0.95, "(upstream) it blocks the title nearly always");
}
#endif

void CheckRetrySources() {
  const std::string net = Read(std::string(kKernel) + "/xam/xam_net.cc");
  const std::string body = Squeezed(Body(net, "dword_result_t NetDll_XNetInAddrToXnAddr_entry("));
  Expect(body.find("if(!get_cached(XLiveAPI::macAddressCache,online_ip)&&may_ask(online_ip)){") !=
             std::string::npos,
         "XNetInAddrToXnAddr asks the server only for an uncached peer whose pause has ended");
  Expect(body.find("std::lock_guardlock(XLiveAPI::xnaddrCacheMutex);returnXLiveAPI::"
                   "xnaddrLookupRetry.MayAsk(ip,RetryClock::now());") != std::string::npos,
         "MayAsk runs under xnaddrCacheMutex");
  Expect(body.find("constautoanswered=RetryClock::now();std::lock_guardlock(XLiveAPI::"
                   "xnaddrCacheMutex);if(player->MacAddress()){XLiveAPI::xnaddrLookupRetry."
                   "NoteFound(online_ip);}else{XLiveAPI::xnaddrLookupRetry.NoteMiss(online_ip,"
                   "answered,answered-asked);}") != std::string::npos,
         "every answer is noted under the lock (found: forgotten; no MAC address: a pause)");
  const std::string header = Squeezed(Read(std::string(kKernel) + "/XLiveAPI.h"));
  Expect(header.find("inlinestaticxbox360ps5::xnet::PeerLookupRetryxnaddrLookupRetry;") !=
             std::string::npos,
         "XLiveAPI.h keeps one PeerLookupRetry");
  const std::string api = Squeezed(Read(std::string(kKernel) + "/XLiveAPI.cpp"));
  Expect(api.find("voidXLiveAPI::clearXnaddrCache(){std::lock_guardlock(xnaddrCacheMutex);//fix226"
                  "sessionIdCache.clear();macAddressCache.clear();xnaddrLookupRetry.Clear();}") !=
             std::string::npos,
         "clearXnaddrCache clears the pauses with the caches, under the lock");
  // FindPlayer's request has time limits (RequestReport), so one ask ends.
  Expect(api.find("curl_easy_setopt(curl,CURLOPT_TIMEOUT,kRequestSeconds);") != std::string::npos,
         "requests to the server have a time limit");
}

bool TreeListsFix226() {
  const std::string sources = Read("SOURCES.json");
  return sources.find("\"tools/source-1.0.2/fixes/226-xam-net-upstream-small.patch\"") !=
         std::string::npos;
}

template <class Device>
int Run(bool run_without_fix) {
  constexpr bool with_fix = HAVE_PEER_RETRY;
  if constexpr (!with_fix) {
    if (!run_without_fix) {
      if (TreeListsFix226()) {
        std::printf("FAIL: SOURCES.json lists fix 226 as applied, but the tree has no "
                    "xbox360ps5/xnet_peer_retry.hpp\n");
        return 1;
      }
      std::printf("skip check-xam-net-upstream-small (fix 226 left out of this tree)\n");
      return 0;
    }
  }
  CheckNullDevice<Device>();
  CheckCountry();
  CheckCountrySources();
  CheckSocketNameSources();
  CheckCacheLockSources();
#if HAVE_PEER_RETRY
  CheckPeerRetry();
#else
  Expect(false, "xbox360ps5/xnet_peer_retry.hpp is in the tree");
#endif
  CheckRetrySources();
  if (failures) {
    std::printf("FAIL: check-xam-net-upstream-small (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-xam-net-upstream-small");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool run_without_fix = argc > 1 && std::strcmp(argv[1], "--run-without-fix") == 0;
  return Run<xe::vfs::NullDevice>(run_without_fix);
}
