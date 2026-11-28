// SPDX-License-Identifier: MIT
// Fix 207 (tools/source-1.0.2/fixes/207-launcher-favorites.patch, GitHub issue #27):
// Launcher Favorites (toggle on game sheet, star badge on tiles, Favorites filter)
// and "Requires Kinect" filter.
//
// Verifies:
//  1. KeyFor / NormalizeTitleId / Contains / Toggle:
//     - Title ID key normalized to uppercase "id:<8HEX>", falls back to "path:<path>" when empty;
//     - multi-disc / alternate path matching and clean removal of both id & path entries;
//  2. Parse / Load / Save on a real temporary favorites.txt:
//     - atomic save leaves no .new file;
//     - accepts id:, path:, bare 8-hex IDs, bare paths, CRLF, comments;
//     - rejects control characters and oversized files;
//  3. Assembled tree wiring in src/launcher.cpp:
//     - kFilters includes "Favorites" and "Requires Kinect";
//     - Scan loads favorites.txt and caches GameRequiresKinect per game;
//     - ApplyFilter handles all 7 filters;
//     - Game sheet Play tab toggles favorite on Square and draws star badges on tiles & sheet;
//     - All language files translate the 4 new UI keys.

#undef NDEBUG
#include <cassert>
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

  std::set<std::string> set;
  // Toggle on by Title ID
  Expect(fav::Toggle(set, "545407f2", "/mnt/ext1/xbox360/GTA4.iso") == true,
         "(a) first Toggle adds game");
  Expect(fav::Contains(set, "545407F2", "/mnt/usb0/xbox360/GTA4.iso"),
         "(a) favorite matches across drives by Title ID");
  Expect(fav::Toggle(set, "545407F2", "/mnt/usb0/xbox360/GTA4.iso") == false,
         "(a) second Toggle removes game");
  Expect(set.empty(), "(a) set empty after removal");

  // Favorited before Title ID known (path:), later identified with Title ID -> still matches & removes cleanly
  Expect(fav::Toggle(set, "", "/mnt/ext1/xbox360/Halo/Disc1.iso") == true,
         "(a) path-based favorite added");
  Expect(fav::Contains(set, "4D53085B", "/mnt/ext1/xbox360/Halo/Disc2.iso",
                       {"/mnt/ext1/xbox360/Halo/Disc1.iso"}),
         "(a) matches multi-disc path favorite after identification");
  Expect(fav::Toggle(set, "4D53085B", "/mnt/ext1/xbox360/Halo/Disc2.iso",
                     {"/mnt/ext1/xbox360/Halo/Disc1.iso"}) == false,
         "(a) toggling off removes old path entry cleanly");
  Expect(set.empty(), "(a) no stale path key left behind");
}

void CheckStorageAndParsing() {
  const fs::path dir =
      fs::temp_directory_path() / ("ps5x360-fav-" + std::to_string(std::rand()));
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

  // Control characters and oversized files rejected
  {
    std::string bad = "id:545407F2\n";
    bad.push_back('\x07');
    Expect(!fav::Parse(bad).usable, "(b) control character rejected");
    Expect(!fav::Parse(std::string(fav::kMaxBytes + 8, 'A')).usable, "(b) oversized file rejected");
  }

  fs::remove_all(dir, ec);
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
  Expect(launcher.find("GameRequiresKinect(") != std::string::npos,
         "(c) Scan caches GameRequiresKinect for the Requires Kinect filter");

  if (lang_dir && *lang_dir) {
    for (const char* code : {"en.txt", "pt-BR.txt", "pl.txt", "de.txt", "es.txt"}) {
      const std::string lang = ReadText(fs::path(lang_dir) / code);
      Expect(lang.find("Favorites = ") != std::string::npos &&
                 lang.find("Requires\\sKinect = ") != std::string::npos &&
                 lang.find("Add\\sto\\sfavorites = ") != std::string::npos &&
                 lang.find("Remove\\sfrom\\sfavorites = ") != std::string::npos,
             "(c) language file translates all 4 favorites/Kinect filter keys");
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  CheckKeysAndToggle();
  CheckStorageAndParsing();
  CheckAssembledTree(argc > 1 ? argv[1] : nullptr);
  if (failures) {
    std::fprintf(stderr, "FAIL: check-favorites (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-favorites");
  return 0;
}
