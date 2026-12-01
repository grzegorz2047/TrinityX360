// SPDX-License-Identifier: MIT
// Fix 231 (tools/source-1.0.2/fixes/231-cover-cache.patch): a faster launcher start, and
// fix 231b (231b-cover-stamp-stat.patch): a cover's stamp asks stat only, never lstat.
// Host check of:
//  (a) cover_cache::Cache with fake textures that count themselves: a rescan takes over the
//      texture of an unchanged cover (the same object, its art with it), decodes a changed one
//      again, frees the ones nobody asked for (a removed cover, the old picture of a changed
//      one) only when the scan ends and never before, shares one texture between two games of
//      the same source, remembers no failed decode, and Clear() forgets everything;
//  (b) cover_cache::StampOf on a temporary folder: a missing file, an empty file and a folder
//      have none; the same file has the same stamp; another size or another last write time
//      (with the same size) differs; StampOfBytes follows the bytes; fix 231b: a missing file
//      and a path through a file (ENOTDIR) are no refusal of stat;
//  (c) the launcher's flow on real files: three covers scanned, then one unchanged, one
//      rewritten and one removed: one kept, one decoded, two freed;
//  (d) cover_shrink: Fit (the longer side at most 1024 px, aspect kept), Downscale (area
//      average), Shrink (a 2048x1536 JPEG to a 1024x768 JPEG, a PNG with transparent pixels
//      to a PNG, an opaque PNG to a JPEG, 1024 px and smaller kept as they are, a picture the
//      decoder cannot read left alone) and ShrinkFile in place without a part left behind;
//  (e) the assembled tree: Scan() goes through the cache (no textures_.clear(), every cover
//      source through CoverFromFile/CoverFromBytes, End() and its log line), SetDrawer clears
//      the cache, and the web upload shrinks a cover after it is stored, before answering;
//      fix 231b: StampOf asks stat only (no directory_entry, symlink_status or lstat), and
//      CoverFromFile decodes a cover whose stat was refused without the cache (and counts it
//      in the covers line as "without a stamp");
//  (f) fix 231b, Linux only: the console's sandbox refuses lstat to a process at UID 1 (fixes
//      46, 50, 60, 109). This check's own lstat refuses paths under "/no-lstat/" (EPERM) while
//      (f) runs. It first proves the refusal works (fix 231's way, a directory_entry of the
//      path, fails under it), then that StampOf still stamps a cover there and that a missing
//      cover there is no refusal. Where the C++ library does not call this lstat, (f) says so
//      and is skipped; (e) still guards StampOf.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb/stb_image.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb/stb_image_write.h"
#include "xbox360ps5/cover_cache.hpp"
#include "xbox360ps5/cover_shrink.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#if defined(__linux__)
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>

// (f) Fix 231b: the console's sandbox refuses lstat to a process at UID 1 (fixes 46, 50, 60,
// 109). While `refuse_lstat` is set, this check's own lstat (and lstat64, which a C++ library
// may call instead) refuses every path with "/no-lstat/" in it with EPERM. Everything else goes
// to the C library's fstatat, which is what its lstat does. A definition in the executable
// takes the place of the C library's for the C++ library too.
namespace {
std::atomic<bool> refuse_lstat{false};
std::atomic<int> refused_lstats{0};
bool RefuseLstat(const char* path) {
  if (!refuse_lstat.load() || !path || !std::strstr(path, "/no-lstat/")) return false;
  ++refused_lstats;
  errno = EPERM;
  return true;
}
}  // namespace
extern "C" int lstat(const char* path, struct stat* info) noexcept {
  if (RefuseLstat(path)) return -1;
  return fstatat(AT_FDCWD, path, info, AT_SYMLINK_NOFOLLOW);
}
extern "C" int lstat64(const char* path, struct stat64* info) noexcept {
  if (RefuseLstat(path)) return -1;
  return fstatat64(AT_FDCWD, path, info, AT_SYMLINK_NOFOLLOW);
}
#endif

namespace {
namespace fs = std::filesystem;
namespace cc = xbox360ps5::cover_cache;
namespace cs = xbox360ps5::cover_shrink;

int failures = 0;
void Expect(bool cond, const std::string& what) {
  if (!cond) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  } else {
    std::printf("ok: %s\n", what.c_str());
  }
}

// A GPU texture stand-in: how many live, and which picture it holds.
int live = 0;
struct FakeTexture {
  explicit FakeTexture(std::string picture) : picture(std::move(picture)) { ++live; }
  ~FakeTexture() { --live; }
  std::string picture;
};
struct FakeArt {
  float aspect = 1;
};
using Cache = cc::Cache<FakeTexture, FakeArt>;
using Textures = Cache::Textures;
using Arts = Cache::Arts;

struct Launcher {
  Cache cache;
  Textures textures;
  Arts arts;
  int decodes = 0;
  // As Launcher::CoverFromBytes: the source's texture, decoded by make() when needed.
  int Cover(const std::string& source, cc::Stamp stamp, const std::string& picture, bool readable = true) {
    return cache.Get(source, stamp, textures, arts, [&]() -> int {
      ++decodes;
      if (!readable) return -1;
      textures.push_back(std::make_unique<FakeTexture>(picture));
      arts.push_back(FakeArt{float(picture.size())});
      return int(textures.size()) - 1;
    });
  }
};

void CheckCache() {
  Launcher l;
  l.cache.Begin(l.textures, l.arts);
  const int a = l.Cover("/games/A/cover.jpg", {100, 1}, "A1");
  const int b = l.Cover("/games/B/cover.png", {200, 2}, "B1");
  const int c = l.Cover("/covers/C.jpg", {300, 3}, "C1");
  const int a_again = l.Cover("/games/A/cover.jpg", {100, 1}, "A1");
  Cache::Counts first = l.cache.End();
  Expect(a == 0 && b == 1 && c == 2 && a_again == a && l.decodes == 3,
         "(a) the first scan decodes each source once; a second game of the same source shares it");
  Expect(first.made == 3 && first.kept == 0 && first.freed == 0 && live == 3, "(a) the first scan's counts");
  const FakeTexture* a_texture = l.textures[size_t(a)].get();

  // Scan 2: A unchanged, B changed (another stamp), C gone, D new.
  l.decodes = 0;
  l.cache.Begin(l.textures, l.arts);
  Expect(l.textures.empty() && l.arts.empty() && live == 3,
         "(a) a scan starts with empty lists, and the previous textures are not freed yet");
  const int d2 = l.Cover("/games/D/cover.jpg", {400, 4}, "D1");
  const int a2 = l.Cover("/games/A/cover.jpg", {100, 1}, "A1");
  const int b2 = l.Cover("/games/B/cover.png", {201, 2}, "B2");
  Expect(live == 5, "(a) during the scan the old textures are still alive (none freed mid-scan)");
  Cache::Counts second = l.cache.End();
  Expect(l.decodes == 2, "(a) only the new and the changed cover are decoded");
  Expect(d2 == 0 && a2 == 1 && b2 == 2 && l.textures.size() == 3 && l.arts.size() == 3,
         "(a) the new list is compact, in the order the games asked");
  Expect(l.textures[size_t(a2)].get() == a_texture && l.arts[size_t(a2)].aspect == 2.0f,
         "(a) the unchanged cover is the same texture, with its art");
  Expect(l.textures[size_t(b2)]->picture == "B2", "(a) the changed cover is the new picture");
  Expect(second.kept == 1 && second.made == 2 && second.freed == 2 && live == 3,
         "(a) one kept, two decoded, two freed (the removed cover and the changed one's old picture)");

  // A failed decode is not remembered: the next scan tries again.
  l.decodes = 0;
  l.cache.Begin(l.textures, l.arts);
  const int bad = l.Cover("/games/E/cover.jpg", {5, 5}, "", false);
  l.Cover("/games/A/cover.jpg", {100, 1}, "A1");
  l.cache.End();
  l.cache.Begin(l.textures, l.arts);
  const int bad_again = l.Cover("/games/E/cover.jpg", {5, 5}, "", false);
  const int a3 = l.Cover("/games/A/cover.jpg", {100, 1}, "A1");
  const Cache::Counts third = l.cache.End();
  Expect(bad == -1 && bad_again == -1 && l.decodes == 2, "(a) a picture that does not decode is tried again next scan");
  Expect(a3 == 0 && l.textures[0].get() == a_texture && third.kept == 1 && third.freed == 0 && live == 1,
         "(a) a scan with only A keeps A and nothing else is alive");

  // Clear: the drawer goes; the caller frees its textures, nothing is taken over afterwards.
  l.cache.Clear();
  l.textures.clear();
  l.arts.clear();
  Expect(live == 0, "(a) Clear with the textures freed leaves none alive");
  l.decodes = 0;
  l.cache.Begin(l.textures, l.arts);
  l.Cover("/games/A/cover.jpg", {100, 1}, "A1");
  const Cache::Counts after_clear = l.cache.End();
  Expect(l.decodes == 1 && after_clear.made == 1 && after_clear.kept == 0, "(a) after Clear every cover is decoded again");
}

void WriteFile(const fs::path& file, const std::string& bytes) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), std::streamsize(bytes.size()));
}
std::string ReadAll(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void CheckStamps(const fs::path& folder) {
  cc::Stamp stamp, again;
  Expect(!cc::StampOf(folder / "missing.jpg", &stamp), "(b) a missing file has no stamp");
  std::error_code refused = std::make_error_code(std::errc::permission_denied);
  Expect(!cc::StampOf(folder / "missing.jpg", &stamp, &refused) && !refused,
         "(b) a missing file is no refusal (fix 231b)");
  WriteFile(folder / "plain", "x");
  refused = std::make_error_code(std::errc::permission_denied);
  Expect(!cc::StampOf(folder / "plain" / "x.jpg", &stamp, &refused) && !refused,
         "(b) a path through a file (ENOTDIR) is no refusal (fix 231b)");
  refused = std::make_error_code(std::errc::permission_denied);
  Expect(!cc::StampOf(folder / "no-folder" / "x.jpg", &stamp, &refused) && !refused,
         "(b) a path through a missing folder is no refusal (fix 231b)");
  WriteFile(folder / "empty.jpg", "");
  Expect(!cc::StampOf(folder / "empty.jpg", &stamp), "(b) an empty file has no stamp");
  fs::create_directories(folder / "dir.jpg");
  Expect(!cc::StampOf(folder / "dir.jpg", &stamp), "(b) a folder has no stamp");
  const fs::path file = folder / "cover.jpg";
  WriteFile(file, "picture one");
  const auto when = fs::file_time_type::clock::now() - std::chrono::hours(1);
  fs::last_write_time(file, when);
  Expect(cc::StampOf(file, &stamp) && cc::StampOf(file, &again) && stamp == again && stamp.size == 11,
         "(b) the same file has the same stamp");
  WriteFile(file, "picture 1");
  fs::last_write_time(file, when);
  Expect(cc::StampOf(file, &again) && again != stamp, "(b) another size is another stamp");
  WriteFile(file, "picture one");
  fs::last_write_time(file, when + std::chrono::seconds(2));
  Expect(cc::StampOf(file, &again) && again.size == stamp.size && again != stamp,
         "(b) the same size written later is another stamp");
  const std::string x = "thumbnail", y = "thumbnaiL";
  Expect(cc::StampOfBytes(reinterpret_cast<const uint8_t*>(x.data()), x.size()) ==
                 cc::StampOfBytes(reinterpret_cast<const uint8_t*>(x.data()), x.size()) &&
             cc::StampOfBytes(reinterpret_cast<const uint8_t*>(x.data()), x.size()) !=
                 cc::StampOfBytes(reinterpret_cast<const uint8_t*>(y.data()), y.size()),
         "(b) a package's picture is stamped by its bytes");
}

#if defined(__linux__)
// Fix 231's StampOf as it was before fix 231b (a directory_entry of the path).
bool StampOfBefore231b(const fs::path& file, cc::Stamp* stamp) {
  std::error_code ec;
  const fs::directory_entry entry(file, ec);
  if (ec) return false;
  const bool regular = entry.is_regular_file(ec);
  if (ec || !regular) return false;
  const uintmax_t size = entry.file_size(ec);
  if (ec || size == 0) return false;
  const fs::file_time_type time = entry.last_write_time(ec);
  if (ec) return false;
  stamp->size = uint64_t(size);
  stamp->time = int64_t(time.time_since_epoch().count());
  return true;
}

// (f) Fix 231b: a cover's stamp with lstat refused, as at UID 1 on the console.
void CheckNoLstat(const fs::path& folder) {
  const fs::path dir = folder / "no-lstat";
  fs::create_directories(dir);
  const fs::path file = dir / "454108E2.jpg";
  WriteFile(file, "a cover");
  refused_lstats = 0;
  refuse_lstat = true;
  // Prove the refusal first: fix 231's way (a directory_entry of the path) must fail under it.
  std::error_code ec;
  const fs::directory_entry entry(file, ec);
  const bool proven = refused_lstats.load() > 0 && ec;
  cc::Stamp stamp, before;
  const bool stamped_before = StampOfBefore231b(file, &before);
  std::error_code refused, missing_refused;
  const bool stamped = cc::StampOf(file, &stamp, &refused);
  const bool missing = cc::StampOf(dir / "missing.jpg", &stamp, &missing_refused);
  refuse_lstat = false;
  if (!proven) {
    std::printf("note: this C++ library does not call the check's lstat (%d refused, directory_entry %s); "
                "(f) skipped, (e) still guards StampOf\n",
                refused_lstats.load(), ec ? ec.message().c_str() : "ok");
    return;
  }
  std::printf("ok: (f) lstat refused here: fix 231's directory_entry fails (%s)\n", ec.message().c_str());
  Expect(!stamped_before, "(f) (old) fix 231's StampOf found no stamp with lstat refused: the cover was lost");
  cc::Stamp plain;
  Expect(stamped && !refused && cc::StampOf(file, &plain) && plain == stamp && stamp.size == 7,
         "(f) with lstat refused (UID 1 on the console) a cover file still has its stamp (stat only)");
  Expect(!missing && !missing_refused, "(f) with lstat refused a missing cover is no refusal");
}
#endif

// The launcher's CoverFromFile on real files: the stamp first, a decode only when needed.
void CheckFiles(const fs::path& folder) {
  Launcher l;
  const auto cover = [&](const fs::path& file) -> int {
    cc::Stamp stamp;
    if (!cc::StampOf(file, &stamp)) return -1;
    return l.Cover(file.string(), stamp, ReadAll(file));
  };
  const fs::path one = folder / "one.jpg", two = folder / "two.png", three = folder / "three.jpg";
  WriteFile(one, "one");
  WriteFile(two, "two");
  WriteFile(three, "three");
  const auto earlier = fs::file_time_type::clock::now() - std::chrono::minutes(5);
  for (const auto& f : {one, two, three}) fs::last_write_time(f, earlier);
  l.cache.Begin(l.textures, l.arts);
  cover(one);
  cover(two);
  cover(three);
  l.cache.End();
  // A new cover sent for "two" (as the web page's upload renames it into place), "three" removed.
  WriteFile(two, "two, a new picture");
  fs::remove(three);
  l.decodes = 0;
  l.cache.Begin(l.textures, l.arts);
  const int got_one = cover(one), got_two = cover(two), got_three = cover(three);
  const Cache::Counts counts = l.cache.End();
  Expect(got_one >= 0 && got_two >= 0 && got_three == -1 && l.decodes == 1,
         "(c) a rescan decodes only the changed cover; the removed one has none");
  Expect(l.textures[size_t(got_two)]->picture == "two, a new picture", "(c) the changed cover shows its new picture");
  Expect(counts.kept == 1 && counts.made == 1 && counts.freed == 2 && live == 2,
         "(c) one kept, one decoded, two freed (the removed cover and the old picture)");
  l.cache.Clear();
  l.textures.clear();
  l.arts.clear();
}

std::string Encode(int width, int height, int channels, bool png, uint8_t alpha_at_corner = 255) {
  std::vector<uint8_t> pixels(size_t(width) * height * channels);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      uint8_t* p = &pixels[(size_t(y) * width + x) * channels];
      p[0] = uint8_t(x * 255 / std::max(1, width - 1));
      if (channels > 1) p[1] = uint8_t(y * 255 / std::max(1, height - 1));
      if (channels > 2) p[2] = 128;
      if (channels > 3) p[3] = (x < 8 && y < 8) ? alpha_at_corner : 255;
    }
  std::string out;
  if (png)
    stbi_write_png_to_func(cs::detail::Append, &out, width, height, channels, pixels.data(), width * channels);
  else
    stbi_write_jpg_to_func(cs::detail::Append, &out, width, height, channels, pixels.data(), 90);
  return out;
}
bool Info(const std::string& bytes, int* w, int* h, int* comp) {
  return stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), int(bytes.size()), w, h, comp) != 0;
}
bool IsJpeg(const std::string& bytes) {
  return bytes.size() > 3 && uint8_t(bytes[0]) == 0xFF && uint8_t(bytes[1]) == 0xD8;
}

void CheckShrink(const fs::path& folder) {
  const auto fit = [](uint32_t w, uint32_t h, uint32_t ew, uint32_t eh) {
    const cs::Size s = cs::Fit(w, h);
    return s.width == ew && s.height == eh;
  };
  Expect(cs::kLongestSide == 1024, "(d) the stored longer side is 1024 px");
  Expect(fit(4032, 3024, 1024, 768), "(d) Fit: the 4032x3024 phone photo to 1024x768");
  Expect(fit(3024, 4032, 768, 1024), "(d) Fit: portrait to 768x1024");
  Expect(fit(1024, 1024, 1024, 1024) && fit(800, 600, 800, 600) && fit(1024, 10, 1024, 10),
         "(d) Fit: 1024 px and smaller are kept");
  Expect(fit(1025, 10, 1024, 10) && fit(4096, 1, 1024, 1) && fit(1, 4096, 1, 1024) && fit(3000, 1000, 1024, 341),
         "(d) Fit: the aspect kept, rounded, never 0");

  const uint8_t four[4 * 2 * 4] = {
      0, 0, 0, 255,   10, 10, 10, 255,   100, 0, 0, 0,   200, 0, 0, 0,
      20, 20, 20, 255, 30, 30, 30, 255,  0, 100, 0, 0,   0, 200, 0, 0,
  };
  const std::vector<uint8_t> half = cs::Downscale(four, {4, 2}, {2, 1});
  Expect(half.size() == 8 && half[0] == 15 && half[1] == 15 && half[3] == 255 && half[4] == 75 && half[5] == 75 &&
             half[7] == 0,
         "(d) Downscale averages the pixels under each new one");

  std::string out;
  cs::Size from, to;
  int w = 0, h = 0, comp = 0;
  const std::string photo = Encode(2048, 1536, 3, false);
  Expect(cs::Shrink(photo, &out, &from, &to) == cs::Result::kShrunk && from.width == 2048 && to.width == 1024 &&
             IsJpeg(out) && Info(out, &w, &h, &comp) && w == 1024 && h == 768 && out.size() < photo.size(),
         "(d) a 2048x1536 JPEG is stored as a 1024x768 JPEG");
  out.clear();
  const std::string clear_png = Encode(1500, 3000, 4, true, 0);
  Expect(cs::Shrink(clear_png, &out) == cs::Result::kShrunk && cs::IsPng(out) && Info(out, &w, &h, &comp) &&
             w == 512 && h == 1024 && comp == 4,
         "(d) a PNG with transparent pixels stays a PNG with alpha (512x1024)");
  {
    int dw = 0, dh = 0, dc = 0;
    stbi_uc* px = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(out.data()), int(out.size()), &dw, &dh, &dc, 4);
    Expect(px && px[3] < 255, "(d) its transparent corner is still transparent");
    if (px) stbi_image_free(px);
  }
  out.clear();
  const std::string opaque_png = Encode(2000, 1000, 4, true, 255);
  Expect(cs::Shrink(opaque_png, &out) == cs::Result::kShrunk && IsJpeg(out) && Info(out, &w, &h, &comp) &&
             w == 1024 && h == 512,
         "(d) an opaque PNG is stored as a 1024x512 JPEG");
  out = "untouched";
  Expect(cs::Shrink(Encode(1024, 600, 3, false), &out) == cs::Result::kKept && out == "untouched" &&
             cs::Shrink(Encode(300, 400, 4, true, 0), &out) == cs::Result::kKept,
         "(d) a picture within 1024 px is kept as it is");
  Expect(cs::Shrink("not a picture at all", &out) == cs::Result::kUnreadable && cs::Shrink("", &out) == cs::Result::kUnreadable,
         "(d) what the decoder cannot read is left alone");

  const fs::path big = folder / "4D5307E6.jpg", small = folder / "4D5307E7.jpg";
  WriteFile(big, photo);
  const std::string small_bytes = Encode(640, 480, 3, false);
  WriteFile(small, small_bytes);
  Expect(cs::ShrinkFile(big) == cs::Result::kShrunk && Info(ReadAll(big), &w, &h, &comp) && w == 1024 && h == 768,
         "(d) ShrinkFile stores the big cover smaller under the same name");
  Expect(cs::ShrinkFile(small) == cs::Result::kKept && ReadAll(small) == small_bytes,
         "(d) ShrinkFile keeps a small cover byte for byte");
  bool part_left = false;
  for (const auto& entry : fs::directory_iterator(folder))
    if (entry.path().filename().string().front() == '.') part_left = true;
  Expect(!part_left, "(d) no part file is left behind");
}

std::string Read(const char* file) { return ReadAll(file); }
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }
std::string Between(const std::string& text, const std::string& from, const std::string& to) {
  const size_t start = text.find(from);
  if (start == std::string::npos) return {};
  const size_t end = text.find(to, start);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

void CheckTree() {
  const std::string launcher = Read("src/launcher.cpp");
  const std::string header = Read("include/xbox360ps5/launcher.hpp");
  const std::string scan = Between(launcher, "void Launcher::Scan() {", "\nvoid Launcher::RefreshLibrary(");
  Expect(!scan.empty(), "(e) Launcher::Scan found");
  Expect(Has(scan, "cover_cache_.Begin(textures_, arts_);") && !Has(scan, "textures_.clear()") &&
             !Has(scan, "arts_.clear()"),
         "(e) Scan hands the previous covers to the cache instead of freeing them");
  Expect(!Has(scan, "LoadCover("), "(e) Scan decodes no cover except through the cache");
  Expect(Has(scan, "CoverFromFile(beside.string() + extension, bytes)") &&
             Has(scan, "CoverFromFile(parent_cover.string() + extension, bytes)") &&
             Has(scan, "CoverFromFile(CoverFile(game.title_id), bytes)") &&
             Has(scan, "CoverFromFile(\"/app0/assets/covers/\" + game.title_id + \".jpg\", bytes)") &&
             Has(scan, "CoverFromFile(cache.string() + \".png\", bytes)") &&
             Has(scan, "CoverFromBytes(\"package:\" + identity, embedded_cover)"),
         "(e) every cover source goes through the cache, in the same order");
  const size_t end = scan.find("cover_cache_.End()");
  Expect(end != std::string::npos && end > scan.rfind("add(") && Has(scan, "LAUNCHER covers: {} kept from the last scan"),
         "(e) the scan ends the cache after the last game, and logs what it kept, decoded and freed");
  const std::string from_file = Between(launcher, "int Launcher::CoverFromFile(", "\n}\n");
  Expect(Has(from_file, "cover_cache::StampOf(file, &stamp, &refused)") &&
             Has(from_file, "cover_cache_.Get(file.string(), stamp") && Has(from_file, "ReadFile(file, bytes)") &&
             Has(from_file, "LoadCover(bytes)"),
         "(e) CoverFromFile stamps the file and reads it only to decode");
  // Fix 231b: a cover stat refused to look at is decoded as before fix 231, outside the cache,
  // and only a refusal gets there (a missing file still has no cover).
  const size_t no_stamp = from_file.find("if (!cover_cache::StampOf(file, &stamp, &refused)) {");
  const size_t fallback = from_file.find("if (!refused || !ReadFile(file, bytes)) return -1;");
  const size_t cached = from_file.find("cover_cache_.Get(");
  Expect(no_stamp != std::string::npos && fallback != std::string::npos && cached != std::string::npos &&
             no_stamp < fallback && fallback < cached && Has(from_file, "cover_unstamped_++") &&
             Has(from_file, "decoded without the cache"),
         "(e) CoverFromFile decodes a cover whose stat was refused without the cache, and logs it (fix 231b)");
  Expect(Has(scan, "cover_unstamped_ = 0;") && Has(scan, "{} freed, {} without a stamp") &&
             Has(scan, "cover_counts.freed, cover_unstamped_") && Has(header, "size_t cover_unstamped_ = 0;"),
         "(e) each scan counts its covers without a stamp and logs them in the covers line (fix 231b)");
  const std::string stamp_of = Between(Read("include/xbox360ps5/cover_cache.hpp"), "inline bool StampOf(", "\n}\n");
  Expect(!stamp_of.empty() && Has(stamp_of, "fs::status(file, ec)") && Has(stamp_of, "fs::file_size(file, ec)") &&
             Has(stamp_of, "fs::last_write_time(file, ec)") && !Has(stamp_of, "directory_entry") &&
             !Has(stamp_of, "symlink_status") && !Has(stamp_of, "lstat"),
         "(e) StampOf asks stat only (no directory_entry, symlink_status or lstat: the console refuses lstat "
         "at UID 1; fix 231b)");
  const std::string set_drawer = Between(header, "void SetDrawer(", "\n  }\n");
  Expect(Has(set_drawer, "cover_cache_.Clear();") && Has(set_drawer, "textures_.clear();"),
         "(e) SetDrawer forgets the cache with the textures");
  if (fs::exists("platform/ps5/web_settings.cpp")) {
    const std::string web = Read("platform/ps5/web_settings.cpp");
    const std::string receive = Between(web, "void ReceiveUpload(", "\n}\n");
    const size_t stored = receive.find("web_upload::StreamToFile(");
    const size_t shrink = receive.find("cover_shrink::ShrinkFile(dest)");
    const size_t answer = receive.find("Send(client, \"200 OK\"");
    Expect(Has(web, "#include \"xbox360ps5/cover_shrink.hpp\"") && stored != std::string::npos &&
               shrink != std::string::npos && answer != std::string::npos && stored < shrink && shrink < answer &&
               Has(receive, "kind == web_upload::Kind::kCover"),
           "(e) the web upload shrinks a cover once it is stored, before it answers");
  }
}
}  // namespace

int main() {
  const fs::path folder = fs::temp_directory_path() /
                          ("check-cover-cache-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(folder / "stamps");
  fs::create_directories(folder / "files");
  fs::create_directories(folder / "shrink");
  fs::create_directories(folder / "nolstat");
  CheckCache();
  CheckStamps(folder / "stamps");
#if defined(__linux__)
  CheckNoLstat(folder / "nolstat");
#endif
  CheckFiles(folder / "files");
  CheckShrink(folder / "shrink");
  if (fs::exists("src/launcher.cpp")) CheckTree();
  else std::printf("note: no assembled tree here, tree checks skipped\n");
  std::error_code ec;
  fs::remove_all(folder, ec);
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("cover cache: all checks passed\n");
  return 0;
}
