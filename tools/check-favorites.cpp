// SPDX-License-Identifier: MIT
// Fix 207 (tools/source-1.0.2/fixes/207-launcher-favorites.patch, GitHub issue #27):
// Launcher Favorites (toggle on game sheet, star badge on tiles, Favorites filter)
// and "Requires Kinect" filter.
//
// Verifies:
//  1. KeyFor / NormalizeTitleId / Contains / Toggle:
//     - Title ID key normalized to uppercase "id:<8HEX>", falls back to "path:<path>" when empty;
//     - multi-disc / alternate path matching and clean removal of both id & path entries;
//     - a full list says `full` and changes nothing; a game with no key says `invalid`;
//  2. Parse / Load / Save on a real temporary favorites.txt:
//     - atomic save leaves no .new file;
//     - accepts id:, path:, bare 8-hex IDs, bare paths, CRLF, comments;
//     - skips a line with a control character or too long and keeps the others;
//     - a folder in place of the file is not usable; an oversized file goes to .bad (LoadOrRecover);
//  3. kinect_cache: Parse/Format round trip, bad lines skipped; Resolve reads a disc only when the
//     cache does not know its path, size and time, drops paths that left the library;
//  4. Assembled tree wiring in src/launcher.cpp:
//     - kFilters in the order All, Recent, Favorites, Folders, ISO images, Arcade & GOD, Requires
//       Kinect, named by ShelfFilter, and ApplyFilter tests each name with its kind;
//     - Scan reads no disc for Requires Kinect (no GameRequiresKinect in its body); the filter's
//       worker does, through kinect_cache;
//     - the Play tab's Square never writes a list that could not be read, says when it is full;
//     - star badges, the hints, the empty filters' texts;
//     - all 16 language files translate the 9 new UI keys.

#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "xbox360ps5/favorites.hpp"

namespace {

namespace fs = std::filesystem;
namespace fav = xbox360ps5::favorites;

int failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

void CheckKeysAndToggle() {
  Expect(fav::NormalizeTitleId("545407f2") == "545407F2", "(a) uppercases Title ID");
  Expect(fav::NormalizeTitleId("00000000").empty(), "(a) rejects zero Title ID");
  Expect(fav::NormalizeTitleId("bad").empty(), "(a) rejects non-8-hex");
  Expect(fav::KeyFor("545407f2", "/data/xbox360/gta4.iso") == "id:545407F2",
         "(a) prefers id: key when Title ID known");
  Expect(fav::KeyFor("", "/data/xbox360/unidentified.iso") == "path:/data/xbox360/unidentified.iso",
         "(a) falls back to path: key when Title ID empty");

  using T = fav::Toggled;
  std::set<std::string> set;
  // Toggle on by Title ID
  Expect(fav::Toggle(set, "545407f2", "/mnt/ext1/xbox360/GTA4.iso") == T::added,
         "(a) first Toggle adds game");
  Expect(fav::Contains(set, "545407F2", "/mnt/usb0/xbox360/GTA4.iso"),
         "(a) favorite matches across drives by Title ID");
  Expect(fav::Toggle(set, "545407F2", "/mnt/usb0/xbox360/GTA4.iso") == T::removed,
         "(a) second Toggle removes game");
  Expect(set.empty(), "(a) set empty after removal");

  // Favorited before Title ID known (path:), later identified with Title ID -> still matches & removes cleanly
  Expect(fav::Toggle(set, "", "/mnt/ext1/xbox360/Halo/Disc1.iso") == T::added,
         "(a) path-based favorite added");
  Expect(fav::Contains(set, "4D53085B", "/mnt/ext1/xbox360/Halo/Disc2.iso",
                       {"/mnt/ext1/xbox360/Halo/Disc1.iso"}),
         "(a) matches multi-disc path favorite after identification");
  Expect(fav::Toggle(set, "4D53085B", "/mnt/ext1/xbox360/Halo/Disc2.iso",
                     {"/mnt/ext1/xbox360/Halo/Disc1.iso"}) == T::removed,
         "(a) toggling off removes old path entry cleanly");
  Expect(set.empty(), "(a) no stale path key left behind");

  Expect(fav::Toggle(set, "", "") == T::invalid && set.empty(), "(a) a game with no key is invalid");
  // A full list: the old code said "added" and inserted nothing.
  for (size_t n = 0; n < fav::kMaxEntries; ++n) set.insert("path:/full/" + std::to_string(n));
  Expect(fav::Toggle(set, "545407F2", "/mnt/usb0/xbox360/GTA4.iso") == T::full &&
             set.size() == fav::kMaxEntries && !fav::Contains(set, "545407F2", ""),
         "(a) a full list says full and changes nothing");
  Expect(fav::Toggle(set, "", "/full/7") == T::removed && set.size() == fav::kMaxEntries - 1,
         "(a) a full list still removes");
}

void CheckStorageAndParsing() {
  const fs::path dir =
      fs::temp_directory_path() /
      ("ps5x360-fav-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
       std::to_string(reinterpret_cast<uintptr_t>(&failures) & 0xFFFFF));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  assert(!ec);

  const fs::path file = dir / "favorites.txt";
  {
    const auto empty = fav::Load(file);
    Expect(empty.usable && empty.keys.empty(), "(b) missing file is usable & empty");
  }

  std::set<std::string> keys = {"id:545407F2", "id:4D5308C9", "path:/data/xbox360/test.iso"};
  Expect(fav::Save(file, keys), "(b) Save succeeds");
  Expect(fs::exists(file, ec) && !fs::exists(file.string() + ".new", ec),
         "(b) atomic save leaves no .new file");

  const auto reloaded = fav::Load(file);
  Expect(reloaded.usable && reloaded.keys == keys, "(b) Load round-trips exact key set");

  // Hand-edited bare IDs, bare paths, comments, CRLF
  {
    const auto parsed = fav::Parse(
        "# my favorites\r\n"
        "\r\n"
        "5454082b\r\n"
        "/mnt/ext1/xbox360/Fable2.iso\r\n"
        "id:4d5308c9\r\n");
    Expect(parsed.usable && parsed.keys.size() == 3, "(b) parses bare IDs, paths, comments, CRLF");
    Expect(parsed.keys.count("id:5454082B") == 1 &&
               parsed.keys.count("id:4D5308C9") == 1 &&
               parsed.keys.count("path:/mnt/ext1/xbox360/Fable2.iso") == 1,
           "(b) normalized parsed keys match");
  }

  // A control character or a too-long line loses only that line (the old code dropped the list).
  {
    std::string bad = "id:545407F2\n";
    bad.push_back('\x07');
    bad += "\n" + std::string(fav::kMaxLine + 1, 'p') + "\nid:4D5308C9\n";
    const auto parsed = fav::Parse(bad);
    Expect(parsed.usable && parsed.keys.size() == 2 && parsed.skipped == 2,
           "(b) a control character or too-long line is skipped, the others kept");
    const auto big = fav::Parse(std::string(fav::kMaxBytes + 8, 'A'));
    Expect(!big.usable && big.oversized, "(b) oversized text not usable");
  }

  // A folder in place of favorites.txt: not usable, and LoadOrRecover leaves it.
  {
    const fs::path blocked = dir / "blocked.txt";
    fs::create_directories(blocked / "inside", ec);
    Expect(!fav::Load(blocked).usable, "(b) a folder in place of the file is not usable");
    Expect(!fav::LoadOrRecover(blocked).usable && fs::is_directory(blocked / "inside", ec),
           "(b) LoadOrRecover leaves an unreadable file as it is");
  }

  // An oversized favorites.txt is moved to .bad and an empty list started.
  {
    const fs::path big = dir / "big.txt";
    {
      std::ofstream out(big, std::ios::binary);
      out << "id:545407F2\n" << std::string(fav::kMaxBytes, '#') << "\n";
    }
    const auto size_before = fs::file_size(big, ec);
    const auto loaded = fav::LoadOrRecover(big);
    Expect(loaded.usable && loaded.keys.empty() && !fs::exists(big, ec) &&
               fs::file_size(big.string() + ".bad", ec) == size_before,
           "(b) an oversized file is kept as .bad and an empty list started");
  }

  fs::remove_all(dir, ec);
}

void CheckKinectCache() {
  namespace kc = xbox360ps5::kinect_cache;
  kc::Map map;
  map["/mnt/usb0/xbox360/Kinect Adventures.iso"] = {{7838695424ULL, 1764356400123456789LL}, true};
  map["/mnt/ext1/xbox360/Halo 3/default.xex"] = {{14417920ULL, -42}, false};
  const std::string text = kc::Format(map);
  Expect(kc::Parse(text).size() == 2, "(k) Format/Parse round trip");
  const auto back = kc::Parse(text + "x 1 2 /bad\n1 abc 2 /bad\n1 5 6\n0 1 2 /a\x07path\n");
  Expect(back.size() == 2 && back.at("/mnt/usb0/xbox360/Kinect Adventures.iso").kinect &&
             back.at("/mnt/usb0/xbox360/Kinect Adventures.iso").stamp.size == 7838695424ULL &&
             back.at("/mnt/ext1/xbox360/Halo 3/default.xex").stamp.mtime == -42,
         "(k) Parse keeps the values and skips bad lines");

  // Resolve with a fake disc reader and fake stamps.
  std::map<std::string, kc::Stamp> disk = {{"/a.iso", {100, 1}}, {"/b.iso", {200, 2}}, {"/c/default.xex", {300, 3}}};
  std::set<std::string> kinect_discs = {"/a.iso", "/c/default.xex"};
  size_t reads_total = 0;
  const auto probe = [&](const fs::path& p) {
    ++reads_total;
    return kinect_discs.count(p.generic_string()) != 0;
  };
  const auto stamp = [&](const fs::path& p, kc::Stamp& out) {
    const auto it = disk.find(p.generic_string());
    if (it == disk.end()) return false;
    out = it->second;
    return true;
  };
  std::vector<fs::path> paths = {"/a.iso", "/b.iso", "/c/default.xex", "/a.iso"};
  kc::Map cache;
  size_t probed = 99;
  auto found = kc::Resolve(paths, cache, probe, stamp, &probed);
  Expect(probed == 3 && found.size() == 2 && cache.size() == 3, "(k) the first check reads each disc once");
  found = kc::Resolve(paths, cache, probe, stamp, &probed);
  Expect(probed == 0 && found.size() == 2, "(k) a second check reads no disc");
  disk["/b.iso"] = {201, 2};
  kinect_discs.insert("/b.iso");
  found = kc::Resolve(paths, cache, probe, stamp, &probed);
  Expect(probed == 1 && found.size() == 3, "(k) a changed file is read again");
  paths = {"/a.iso", "/gone.iso"};
  found = kc::Resolve(paths, cache, probe, stamp, &probed);
  Expect(probed == 1 && cache.size() == 1 && cache.count("/a.iso") && found.size() == 1,
         "(k) paths that left the library leave the cache; an unreadable one is not kept");
  Expect(reads_total == 5, "(k) five disc reads in all");
}

// The body of `void Launcher::<name>(...) {` up to the next function of the class.
std::string Body(const std::string& text, const std::string& name) {
  const size_t at = text.find("void Launcher::" + name + "(");
  if (at == std::string::npos) return {};
  const size_t next = text.find("\nvoid Launcher::", at + 1);
  return text.substr(at, next == std::string::npos ? std::string::npos : next - at);
}

void CheckAssembledTree(const char* lang_dir) {
  const std::string launcher = ReadText("src/launcher.cpp");
  Expect(launcher.find("#include \"xbox360ps5/favorites.hpp\"") != std::string::npos,
         "(c) launcher.cpp includes favorites.hpp");
  Expect(launcher.find("\"Favorites\"") != std::string::npos &&
             launcher.find("\"Requires Kinect\"") != std::string::npos,
         "(c) kFilters includes Favorites and Requires Kinect");
  Expect(launcher.find("favorites.txt") != std::string::npos,
         "(c) launcher.cpp loads/saves favorites.txt");
  Expect(launcher.find("DrawFavoriteStar(") != std::string::npos,
         "(c) launcher.cpp draws star badge on favorite tiles");
  Expect(launcher.find("Tr(\"Add to favorites\")") != std::string::npos &&
             launcher.find("Tr(\"Remove from favorites\")") != std::string::npos,
         "(c) Play tab shows favorite toggle hint");
  Expect(launcher.find("{\"All\", \"Recent\", \"Favorites\", \"Folders\", \"ISO images\", \"Arcade & GOD\", "
                       "\"Requires Kinect\"}") != std::string::npos &&
             launcher.find("kFilterAll, kFilterRecent, kFilterFavorites, kFilterFolders, kFilterIso, kFilterGod, "
                           "kFilterKinect, kFilterCount") != std::string::npos,
         "(c) Recent stays one press from All; the filters are named in kFilters' order");
  const std::string apply = Body(launcher, "ApplyFilter");
  for (const char* test : {"filter_ == kFilterAll", "(filter_ == kFilterRecent && recent)",
                           "(filter_ == kFilterFavorites && GameIsFavorite(game))",
                           "(filter_ == kFilterFolders && game.kind == \"XEX\")",
                           "(filter_ == kFilterIso && game.kind == \"ISO\")",
                           "(filter_ == kFilterGod && game.kind == \"GOD/STFS\")",
                           "(filter_ == kFilterKinect && GameIsKinect(game, kinect))"}) {
    if (apply.find(test) == std::string::npos) {
      std::fprintf(stderr, "FAIL: (c) ApplyFilter lacks %s\n", test);
      ++failures;
    }
  }
  const std::string scan = Body(launcher, "Scan");
  Expect(!scan.empty() && scan.find("GameRequiresKinect(") == std::string::npos &&
             scan.find("StartKinectCheck(") == std::string::npos && scan.find("favorites::LoadOrRecover(") != std::string::npos,
         "(c) Scan reads no disc for Requires Kinect (it only loads favorites.txt)");
  Expect(apply.find("StartKinectCheck(games_, UserData() / \"kinect-cache.txt\")") != std::string::npos &&
             apply.find("GameRequiresKinect(") == std::string::npos,
         "(c) the Requires Kinect filter starts the worker, ApplyFilter reads no disc");
  const size_t worker = launcher.find("std::thread([state, paths = std::move(paths), cache_file, generation]");
  Expect(worker != std::string::npos && launcher.find("kinect_cache::Resolve(", worker) != std::string::npos &&
             launcher.find("GameRequiresKinect(path)", worker) != std::string::npos &&
             launcher.find(").detach();", worker) != std::string::npos,
         "(c) the worker thread reads the discs through kinect_cache");
  Expect(launcher.find("KinectCheckTakeFinished()) ApplyFilter();") != std::string::npos,
         "(c) the shelf shows the worker's result when it ends");
  const std::string press = Body(launcher, "Press");
  const size_t square = press.find("if (key == Key::square && Selected()) {  // fix 207");
  const size_t readable = press.find("if (!FavoritesReadable()) {", square);
  const size_t save = press.find("favorites::Save(file, FavoritesSet())", square);
  Expect(square != std::string::npos && readable != std::string::npos && save != std::string::npos &&
             readable < save && press.find("favorites::Toggled::full", square) < save,
         "(c) Square writes favorites.txt only when it could be read, and says when it is full");
  for (const char* text : {"Tr(\"Checking which games need Kinect...\")",
                           "Tr(\"Disc images and extracted folders are checked; GOD packages are not.\")",
                           "Tr(\"Open a game with Cross and press Square on its Play tab to add it.\")",
                           "Tr(\"The favorites list is full.\")",
                           "Tr(\"Favorites could not be read, so nothing was changed.\")"}) {
    if (launcher.find(text) == std::string::npos) {
      std::fprintf(stderr, "FAIL: (c) launcher.cpp lacks %s\n", text);
      ++failures;
    }
  }

  if (lang_dir && *lang_dir) {
    int files = 0;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(lang_dir, ec)) {
      if (item.path().extension() != ".txt") continue;
      ++files;
      const std::string lang = ReadText(item.path());
      for (const char* key : {"Favorites = ", "Requires\\sKinect = ", "Add\\sto\\sfavorites = ",
                              "Remove\\sfrom\\sfavorites = ", "Checking\\swhich\\sgames\\sneed\\sKinect... = ",
                              "Disc\\simages\\sand\\sextracted\\sfolders\\sare\\schecked;\\sGOD\\spackages\\sare\\snot. = ",
                              "Open\\sa\\sgame\\swith\\sCross\\sand\\spress\\sSquare\\son\\sits\\sPlay\\stab\\sto\\sadd\\sit. = ",
                              "The\\sfavorites\\slist\\sis\\sfull. = ",
                              "Favorites\\scould\\snot\\sbe\\sread,\\sso\\snothing\\swas\\schanged. = "}) {
        if (lang.find(key) == std::string::npos) {
          std::fprintf(stderr, "FAIL: (c) %s lacks %s\n", item.path().filename().string().c_str(), key);
          ++failures;
        }
      }
    }
    Expect(files == 16, "(c) all 16 language files read");
  }
}

}  // namespace

int main(int argc, char** argv) {
  CheckKeysAndToggle();
  CheckStorageAndParsing();
  CheckKinectCache();
  CheckAssembledTree(argc > 1 ? argv[1] : nullptr);
  if (failures) {
    std::fprintf(stderr, "FAIL: check-favorites (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-favorites");
  return 0;
}
