// SPDX-License-Identifier: MIT
// Fix 239 (tools/source-1.0.2/fixes/239-god-multidisc.patch, issue #108): a game of several discs
// as Games on Demand packages (Star Ocean: The Last Hope, three GOD packages in one
// <title ID>/00007000 folder, each a 0xB000 header file named by a hash beside its ".data" folder)
// is one library entry with "Disc N of M" and "Choose the disc", as an ISO set is, and the game's
// disc swap (XamSwapDisc) finds the other packages. Before, fix 112f took the discs for copies
// (one title ID, one header size): one tile, no disc chooser, an arbitrary disc, and the swap
// refused a package ("UnsupportedMedia").
//  (a) port/disc_catalog.cpp's ParsePackageExecutionInfo, ReadPackageExecutionInfo and
//      IsPackageFile on made-up package headers (LIVE, PIRS and CON magic; disc 1..3 of 3, one of
//      one, no disc info, truncated, no package);
//  (b) GroupLibraryDiscs with the launcher's probe (a package's header, an ISO's XEX header): three
//      GOD discs in one folder (found in hash order) are one set in disc order; a single-disc GOD
//      game, GOD discs without disc info and GOD discs in two folders are no set; mixed ISO and GOD
//      sets side by side; two discs of one game in ISO and GOD form in one folder;
//  (c) library_groups.hpp's MergeCopies: the three GOD discs (one title ID, one size) stay three
//      entries, with or without disc numbers; the same GOD disc on usb0 and ext1 is still one tile;
//      disc 1 and disc 2 of one size on two drives are two; the earlier ISO cases still merge.
//      Two deliberate changes for images: two files of one title ID and size in one folder are no
//      copies (none of that key merges), and an image named with a disc number is no copy of one
//      named without (a disc kept apart costs a tile; a disc taken for a copy was hidden);
//  (d) CandidatesForDisc on a temporary <title ID>/00007000 folder (three discs with ".data"
//      folders, another game's package, a title update of the same title, a single-disc file):
//      from each disc the set is the three discs in disc order; without disc info in the headers,
//      the packages of the title (SwapMultiDisc reads each one's default.xex); a missing disc is
//      an error; ISO sets are unchanged;
//  (e) MovedLinkTarget, where the swap points the game's links (GAME:, D:) once a GOD disc is
//      mounted at a device of its own (Device/Content/N): from a GOD disc's device and from an
//      image's (Device/Cdrom0), with paths under it, without case; a link on another device, or on
//      one whose name only starts like the old one (Content/10 for Content/1), stays;
//  (f) the assembled tree: the launcher reads the disc from a package's header, gives GOD discs
//      to fix 89's grouping with the package probe and their disc number to MergeCopies; the swap
//      opens a package through the content manager (its device path known before its device is
//      made), moves the game's links to the package's own device with MovedLinkTarget, closes the
//      packages it did not take (also one whose device could not be made), and still replaces an
//      image's device in place.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include "../port/disc_catalog.cpp"
#include "../port/library_groups.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string Read(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

namespace md = xbox360ps5::multidisc;
namespace lg = xbox360ps5::library_groups;
namespace fs = std::filesystem;
using Info = ps5x360_disc::ExecutionInfo;
using Sets = std::vector<std::vector<size_t>>;

void Put(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  b[at] = uint8_t(v >> 24); b[at + 1] = uint8_t(v >> 16); b[at + 2] = uint8_t(v >> 8); b[at + 3] = uint8_t(v);
}
// A package header as Iso2God writes one: 0xB000 bytes, the content metadata's execution info at
// 0x354 (media ID, version, base version, title ID, platform, executable type, disc number and
// count, save game ID), the content type at 0x344 and the display name at 0x411.
std::vector<uint8_t> Package(uint32_t title, uint32_t media, uint8_t disc, uint8_t count,
                             const char* magic = "LIVE", uint32_t type = 0x00007000, uint32_t save = 0) {
  std::vector<uint8_t> b(0xB000, 0);
  std::memcpy(b.data(), magic, 4);
  Put(b, 0x340, 0xAD0E);  // header size
  Put(b, 0x344, type);
  Put(b, 0x348, 2);       // metadata version
  Put(b, 0x354, media);
  Put(b, 0x358, 0);
  Put(b, 0x35C, 0);
  Put(b, 0x360, title);
  b[0x364] = 2;           // platform
  b[0x365] = 0;
  b[0x366] = disc;
  b[0x367] = count;
  Put(b, 0x368, save ? save : title);
  const char* name = "Made-up Game";
  for (size_t i = 0; name[i]; ++i) b[0x411 + i * 2 + 1] = uint8_t(name[i]);
  return b;
}
// A XEX2 header with the execution info, as an ISO's default.xex has it (fix 89's probe).
std::vector<uint8_t> Xex(uint32_t title, uint32_t media, uint8_t disc, uint8_t count) {
  std::vector<uint8_t> b(56, 0);
  b[0] = 'X'; b[1] = 'E'; b[2] = 'X'; b[3] = '2';
  Put(b, 8, 56);
  Put(b, 20, 1);
  Put(b, 24, 0x00040006);
  Put(b, 28, 32);
  Put(b, 32, media);
  Put(b, 36, 1);
  Put(b, 44, title);
  Put(b, 52, title);
  b[48] = 2;
  b[50] = disc;
  b[51] = count;
  return b;
}
void Write(const fs::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}
std::string Text(const fs::path& path) {
  const auto u = path.generic_u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

constexpr uint32_t kStarOcean = 0x535107D4;  // a made-up title ID for the fixtures

void CheckParse() {
  for (const char* magic : {"LIVE", "PIRS", "CON "}) {
    const auto h = Package(kStarOcean, 0x11, 2, 3, magic);
    const auto r = ps5x360_disc::ParsePackageExecutionInfo(h.data(), h.size());
    Expect(r.info && r.info->title_id == kStarOcean && r.info->disc_number == 2 && r.info->disc_count == 3 &&
               r.info->media_id == 0x11 && r.info->savegame_id == kStarOcean,
           std::string("a ") + magic + " header: title, disc 2 of 3, media and save game ID");
  }
  {
    const auto h = Package(kStarOcean, 1, 1, 1);
    const auto r = ps5x360_disc::ParsePackageExecutionInfo(h.data(), h.size());
    Expect(r.info && r.info->disc_number == 1 && r.info->disc_count == 1, "a single-disc package: 1 of 1");
  }
  {
    const auto h = Package(kStarOcean, 1, 0, 0);
    Expect(!ps5x360_disc::ParsePackageExecutionInfo(h.data(), h.size()).info, "no disc info: none");
    const auto g = Package(kStarOcean, 1, 4, 3);
    Expect(!ps5x360_disc::ParsePackageExecutionInfo(g.data(), g.size()).info, "disc 4 of 3: none");
    Expect(!ps5x360_disc::ParsePackageExecutionInfo(h.data(), 0x360).info, "a truncated header: none");
    auto x = Package(kStarOcean, 1, 1, 3);
    std::memcpy(x.data(), "XEX2", 4);
    Expect(!ps5x360_disc::ParsePackageExecutionInfo(x.data(), x.size()).info, "no package magic: none");
    Expect(!ps5x360_disc::ParsePackageExecutionInfo(nullptr, 0).info, "nothing: none");
  }
}

// The launcher's probe: a package's header file, else an ISO's XEX header (from `xex`).
struct Library {
  std::vector<md::LibraryDisc> discs;
  std::vector<std::string> paths;
  std::map<size_t, std::vector<uint8_t>> xex;
  std::set<size_t> probed;
  void God(const fs::path& header, const std::string& id) {
    discs.push_back({Text(header.parent_path()), Text(header.filename()), id});
    paths.push_back(Text(header));
  }
  void Iso(const fs::path& image, const std::string& id, std::vector<uint8_t> header) {
    xex[discs.size()] = std::move(header);
    discs.push_back({Text(image.parent_path()), Text(image.filename()), id});
    paths.push_back(Text(image));
  }
  Sets Group() {
    probed.clear();
    return md::GroupLibraryDiscs(discs, [this](size_t n) -> std::optional<Info> {
      probed.insert(n);
      const auto at = xex.find(n);
      if (at != xex.end()) return ps5x360_disc::ParseXexExecutionInfo(at->second.data(), at->second.size()).info;
      return ps5x360_disc::ReadPackageExecutionInfo(paths[n]).info;
    });
  }
};

void CheckLibrary(const fs::path& root) {
  // Star Ocean as three GOD packages, found in hash order (disc 2, disc 3, disc 1).
  const fs::path god = root / "library" / "535107D4" / "00007000";
  fs::create_directories(god);
  Write(god / "0FF5577D", Package(kStarOcean, 0x22, 2, 3));
  Write(god / "462802FC", Package(kStarOcean, 0x33, 3, 3));
  Write(god / "6C4DD8FD", Package(kStarOcean, 0x11, 1, 3));
  for (const char* name : {"0FF5577D", "462802FC", "6C4DD8FD"}) fs::create_directories(god / (std::string(name) + ".data"));
  Expect(ps5x360_disc::IsPackageFile(Text(god / "0FF5577D")), "a header file is a package");
  Expect(!ps5x360_disc::IsPackageFile(Text(god / "0FF5577D.data")), "its data folder is not");
  Expect(!ps5x360_disc::IsPackageFile(Text(god / "missing")), "a missing file is not");
  {
    const auto r = ps5x360_disc::ReadPackageExecutionInfo(Text(god / "462802FC"));
    Expect(r.info && r.info->disc_number == 3 && r.info->disc_count == 3, "the header file says disc 3 of 3");
  }
  {
    Library l;
    for (const char* name : {"0FF5577D", "462802FC", "6C4DD8FD"}) l.God(god / name, "535107D4");
    Expect(l.Group() == Sets{{2, 0, 1}}, "three GOD discs in one folder: one set, disc 1, 2, 3");
  }
  // A single-disc GOD game beside it (its own title folder): never a set, and not read.
  const fs::path halo = root / "library" / "4D5307E6" / "00007000";
  fs::create_directories(halo);
  Write(halo / "A1B2C3D4", Package(0x4D5307E6, 9, 1, 1));
  {
    Library l;
    l.God(halo / "A1B2C3D4", "4D5307E6");
    Expect(l.Group().empty() && l.probed.empty(), "a single-disc GOD game: no set, its header not read");
  }
  // GOD discs whose headers say no disc: no set (they stay entries; MergeCopies keeps them apart).
  const fs::path bare = root / "library" / "41560817" / "00007000";
  fs::create_directories(bare);
  Write(bare / "AAAA0001", Package(0x41560817, 1, 0, 0));
  Write(bare / "AAAA0002", Package(0x41560817, 2, 0, 0));
  {
    Library l;
    l.God(bare / "AAAA0001", "41560817");
    l.God(bare / "AAAA0002", "41560817");
    Expect(l.Group().empty(), "GOD discs without disc info: no set");
  }
  // GOD discs of one game in two folders (two drives): no set, as for images.
  const fs::path other = root / "usb0" / "535107D4" / "00007000";
  fs::create_directories(other);
  Write(other / "6C4DD8FD", Package(kStarOcean, 0x11, 1, 3));
  {
    Library l;
    l.God(god / "0FF5577D", "535107D4");
    l.God(other / "6C4DD8FD", "535107D4");
    Expect(l.Group().empty(), "GOD discs in two folders are separate");
  }
  // Mixed: Battlefield 3's two ISOs, Star Ocean's three GOD discs and a single GOD game.
  {
    Library l;
    const fs::path isos = root / "library" / "isos";
    l.Iso(isos / "Battlefield 3 (Disc 2).iso", "45410950", Xex(0x45410950, 0x5A6071DC, 2, 2));
    l.God(god / "0FF5577D", "535107D4");
    l.Iso(isos / "Battlefield 3 (Disc 1).iso", "45410950", Xex(0x45410950, 0x315279EB, 1, 2));
    l.God(halo / "A1B2C3D4", "4D5307E6");
    l.God(god / "6C4DD8FD", "535107D4");
    l.God(god / "462802FC", "535107D4");
    Expect(l.Group() == Sets{{2, 0}, {4, 1, 5}}, "ISO and GOD sets side by side; the single GOD game alone");
    Expect(!l.probed.count(3), "the single GOD game's header is not read");
  }
  // One game with disc 1 as an ISO and disc 2 as a GOD package in one folder: one set.
  {
    const fs::path mixed = root / "library" / "mixed";
    fs::create_directories(mixed);
    Write(mixed / "B0B0B0B0", Package(0x4D530910, 0x2, 2, 2));
    Library l;
    l.Iso(mixed / "Forza 4 (Disc 1).iso", "4D530910", Xex(0x4D530910, 0x1, 1, 2));
    l.God(mixed / "B0B0B0B0", "4D530910");
    Expect(l.Group() == Sets{{0, 1}}, "an ISO disc 1 and a GOD disc 2 in one folder: one set");
  }
}

void CheckCopies() {
  using C = lg::CopyInfo;
  const uint64_t header = 0xB000;
  const std::string god = "/mnt/usb0/xbox360/535107D4/00007000/";
  {
    // Before: one tile (one title ID, one header size). Now three entries; fix 89 makes the set.
    const auto into = lg::MergeCopies({C{"535107D4", header, god + "0FF5577D", true, 2},
                                       C{"535107D4", header, god + "462802FC", true, 3},
                                       C{"535107D4", header, god + "6C4DD8FD", true, 1}});
    Expect(into == std::vector<size_t>{0, 1, 2}, "three GOD discs of one size: three entries");
  }
  {
    const auto into = lg::MergeCopies({C{"535107D4", header, god + "0FF5577D", true},
                                       C{"535107D4", header, god + "462802FC", true},
                                       C{"535107D4", header, god + "6C4DD8FD", true}});
    Expect(into == std::vector<size_t>{0, 1, 2}, "three GOD packages without disc info in one folder: not copies");
  }
  {
    const auto into = lg::MergeCopies({C{"535107D4", header, god + "0FF5577D", true, 2},
                                       C{"535107D4", header, "/mnt/ext1/xbox360/535107D4/00007000/0FF5577D", true, 2}});
    Expect(into == std::vector<size_t>{1, 1}, "the same GOD disc on usb0 and ext1: one tile, on ext1");
  }
  {
    const auto into = lg::MergeCopies({C{"535107D4", header, god + "0FF5577D", true, 2},
                                       C{"535107D4", header, "/mnt/ext1/xbox360/535107D4/00007000/6C4DD8FD", true, 1}});
    Expect(into == std::vector<size_t>{0, 1}, "disc 1 and disc 2 on two drives: two entries");
  }
  {
    const auto into = lg::MergeCopies({C{"4D53085B", 7800000000ull, "/mnt/usb0/xbox360/halo reach/Halo - Reach.iso", true},
                                       C{"4D53085B", 7800000000ull, "/mnt/ext1/xbox360/halo reach/Halo - Reach.iso", true},
                                       C{"4D53085B", 7800000000ull, "/data/xbox360/Halo - Reach.iso", true}});
    Expect(into == std::vector<size_t>{2, 2, 2}, "the ISO copies on three drives still merge");
  }
  {
    // Two copies in one folder and one on another drive: no copy is taken for another.
    const auto into = lg::MergeCopies({C{"4D53085B", 100, "/mnt/usb0/a/x.iso", true}, C{"4D53085B", 100, "/mnt/usb0/a/y.iso", true},
                                       C{"4D53085B", 100, "/mnt/ext1/a/x.iso", true}});
    Expect(into == std::vector<size_t>{0, 1, 2}, "two of one key in one folder: none merges");
  }
  {
    // Disc 1 and disc 2 images of one size (XGD2 images all have one size) on two drives, not in
    // one set: two entries (before fix 239 disc 2 was hidden as a copy of disc 1).
    const auto into = lg::MergeCopies({C{"4D530910", 7838695424ull, "/mnt/usb0/a/Forza 4 (Disc 1).iso", true, 1},
                                       C{"4D530910", 7838695424ull, "/mnt/ext1/b/Forza 4 (Disc 2).iso", true, 2}});
    Expect(into == std::vector<size_t>{0, 1}, "disc 1 and disc 2 images of one size on two drives: two entries");
    // The deliberate cost: one image named once with a disc number and once without is two tiles.
    const auto named = lg::MergeCopies({C{"4D530910", 7838695424ull, "/mnt/usb0/a/Forza 4.iso", true, 0},
                                        C{"4D530910", 7838695424ull, "/mnt/ext1/b/Forza 4 (Disc 1).iso", true, 1}});
    Expect(named == std::vector<size_t>{0, 1}, "an image named with and without a disc number: two tiles");
  }
}

void CheckLinks() {
  const auto moved = [](const std::string& target, const std::string& old_mount, const std::string& new_mount) {
    const auto to = md::MovedLinkTarget(target, old_mount, new_mount);
    return to ? *to : std::string("(stays)");
  };
  const std::string content1 = "\\Device\\Content\\1\\", content5 = "\\Device\\Content\\5\\", content10 = "\\Device\\Content\\10\\", cdrom0 = "\\Device\\Cdrom0";
  Expect(moved(content1, content1, content5) == content5, "GAME: on GOD disc 1's device: to disc 2's");
  Expect(moved("\\DEVICE\\content\\1\\", content1, content5) == content5, "device names without case");
  Expect(moved(content1 + "media", content1, content5) == content5 + "media", "a path under the old device keeps its place");
  Expect(moved(content10, content1, content5) == "(stays)", "Content/10 is not on Content/1");
  Expect(moved(cdrom0, cdrom0, content5) == content5, "an image's Cdrom0 (discs.m3u, ISO to GOD): to the package's device");
  Expect(moved(cdrom0 + "\\sub", cdrom0, content5) == content5 + "sub", "one separator between the device and the path");
  Expect(moved(cdrom0 + "1", cdrom0, content5) == "(stays)", "Cdrom01 is not on Cdrom0");
  Expect(moved("\\Device\\Harddisk0\\Partition1\\", content1, content5) == "(stays)", "a link on another device stays");
  Expect(moved(content1, "", content5) == "(stays)" && moved(content1, content1, "") == "(stays)", "no device: nothing moves");
  Expect(moved(cdrom0, cdrom0, "\\Device\\Content\\5") == "\\Device\\Content\\5", "a new device path without the trailing separator");
  Expect(moved(cdrom0 + "\\sub", cdrom0, "\\Device\\Content\\5") == "\\Device\\Content\\5\\sub", "and a path under it");
}

std::vector<std::string> Names(const std::vector<fs::path>& paths) {
  std::vector<std::string> names;
  for (const auto& p : paths) names.push_back(Text(p.filename()));
  return names;
}

void CheckCandidates(const fs::path& root) {
  const fs::path folder = root / "swap" / "535107D4" / "00007000";
  fs::create_directories(folder);
  Write(folder / "0FF5577D", Package(kStarOcean, 0x22, 2, 3));
  Write(folder / "462802FC", Package(kStarOcean, 0x33, 3, 3));
  Write(folder / "6C4DD8FD", Package(kStarOcean, 0x11, 1, 3));
  for (const char* name : {"0FF5577D", "462802FC", "6C4DD8FD"}) {
    fs::create_directories(folder / (std::string(name) + ".data"));
    Write(folder / (std::string(name) + ".data") / "Data0000", std::vector<uint8_t>(16, 0));
  }
  Write(folder / "DEADBEEF", Package(0x4D5307E6, 0x44, 1, 1));                                  // another game
  Write(folder / "C0FFEE00", Package(kStarOcean, 0x55, 1, 3, "LIVE", 0x000B0000));              // a title update
  Write(folder / "notes.txt", std::vector<uint8_t>{'h', 'i'});
  const std::vector<std::string> order = {"6C4DD8FD", "0FF5577D", "462802FC"};
  for (const char* from : {"6C4DD8FD", "0FF5577D", "462802FC"}) {
    std::string error;
    const auto found = md::CandidatesForDisc(fs::canonical(folder / from), 2, error);
    std::printf("   from %s for disc 2: %zu candidate(s)%s%s\n", from, found.size(), error.empty() ? "" : ", error ", error.c_str());
    Expect(error.empty() && Names(found) == order, std::string("from ") + from + ": the three discs, in disc order");
  }
  {
    std::string error;
    const auto found = md::CandidatesForDisc(fs::canonical(folder / "6C4DD8FD"), 3, error);
    Expect(error.empty() && found.size() == 3, "disc 3 from disc 1");
  }
  {
    // Disc 3 missing: asking for it is an error, no candidate.
    const fs::path two = root / "swap2" / "535107D4" / "00007000";
    fs::create_directories(two);
    Write(two / "6C4DD8FD", Package(kStarOcean, 0x11, 1, 3));
    Write(two / "0FF5577D", Package(kStarOcean, 0x22, 2, 3));
    std::string error;
    const auto found = md::CandidatesForDisc(fs::canonical(two / "6C4DD8FD"), 3, error);
    Expect(found.empty() && Has(error, "RequestedDiscMissing"), "a missing disc 3: an error, no candidate (" + error + ")");
    const auto ok = md::CandidatesForDisc(fs::canonical(two / "6C4DD8FD"), 2, error);
    Expect(error.empty() && Names(ok) == std::vector<std::string>{"6C4DD8FD", "0FF5577D"}, "disc 2 of the two there");
  }
  {
    // Headers without disc info: the packages of the title, for SwapMultiDisc to check each XEX.
    const fs::path none = root / "swap3" / "41560817" / "00007000";
    fs::create_directories(none);
    Write(none / "AAAA0001", Package(0x41560817, 1, 0, 0));
    Write(none / "AAAA0002", Package(0x41560817, 2, 0, 0));
    Write(none / "FFFF0001", Package(0x4D5307E6, 3, 0, 0));
    std::string error;
    const auto found = md::CandidatesForDisc(fs::canonical(none / "AAAA0002"), 2, error);
    Expect(error.empty() && Names(found) == std::vector<std::string>{"AAAA0001", "AAAA0002"},
           "no disc info: the title's packages (" + error + ")");
  }
  {
    // A single-disc GOD game asked for disc 2: an error, no candidate.
    std::string error;
    const auto found = md::CandidatesForDisc(fs::canonical(folder / "DEADBEEF"), 2, error);
    Expect(found.empty() && !error.empty(), "a single-disc package: no disc 2");
  }
  {
    // ISO sets as before (fix 51).
    const fs::path isos = root / "isos";
    fs::create_directories(isos);
    for (const char* name : {"Game (USA) (Disc 1).iso", "Game (USA) (Disc 2).iso", "Other (Disc 2).iso", "Game (USA).iso"})
      std::ofstream(isos / name) << "image";
    std::string error;
    const auto found = md::CandidatesForDisc(fs::canonical(isos / "Game (USA) (Disc 1).iso"), 2, error);
    Expect(error.empty() && Names(found) == std::vector<std::string>{"Game (USA) (Disc 1).iso", "Game (USA) (Disc 2).iso"},
           "an ISO set is unchanged");
  }
}

void CheckTree() {
  const std::string launcher = Read("src/launcher.cpp");
  const size_t package = launcher.find("bool ReadPackage(const fs::path& path, Package& package) {");
  const size_t disc = launcher.find("ps5x360_disc::ParsePackageExecutionInfo(header.data(), got).info", package);
  Expect(package != std::string::npos && disc != std::string::npos, "ReadPackage reads the package's disc");
  const size_t scan = launcher.find("game.title_id = package.title_id;");
  Expect(scan != std::string::npos && launcher.find("if (package.discs >= 2) game.disc = package.disc;", scan) != std::string::npos,
         "a GOD disc of a game of several discs has its disc number");
  const size_t named = launcher.find("game.disc = multidisc::DiscOfImage(game.kind == \"XEX\" ? game.path.parent_path() : game.path);");
  Expect(named != std::string::npos && launcher.find("if (!game.disc) game.disc = header_disc;", named) != std::string::npos &&
             launcher.find("const unsigned header_disc = game.kind == \"GOD/STFS\" ? game.disc : 0;") < named,
         "the scan keeps a GOD disc's header number when its name has none");
  const size_t found = launcher.find("else if (game.kind == \"GOD/STFS\")  // fix 239");
  const size_t group = launcher.find("multidisc::GroupLibraryDiscs(found, ", found);
  const size_t probe = launcher.find("ps5x360_disc::ReadPackageExecutionInfo(games_[n].path.string())", group);
  const size_t merge = launcher.find("const auto into = library_groups::MergeCopies(infos);", probe);
  Expect(found != std::string::npos && group != std::string::npos && probe != std::string::npos && merge != std::string::npos,
         "GOD discs go to fix 89's grouping with the package probe, before fix 112f");
  Expect(Has(launcher, "found[n] = {game.path.parent_path().string(), game.path.filename().string(), game.title_id};"),
         "a GOD disc's family is its header file's folder");
  Expect(launcher.find("infos[n].disc = game.disc;", probe) < merge, "MergeCopies gets the disc number");

  const std::string swap = Read("port/multi_disc.cpp");
  Expect(Has(swap, "#include \"xenia/kernel/xam/content_manager.h\""), "the swap closes packages through the content manager");
  Expect(Has(swap, "bool MovePackageLinks(") && Has(swap, "for(const char* name:{\"GAME:\",\"D:\"})") &&
             Has(swap, "auto global=xe::global_critical_region::AcquireDirect();") && Has(swap, "fs->RegisterDevice(std::move(device));") &&
             Has(swap, "if(auto to=multidisc::MovedLinkTarget(target,old_mount,mount)) moved.push_back({name,*to});"),
         "a package's device is registered and the game's links moved (MovedLinkTarget), under the global lock");
  const size_t opened = swap.find("std::unique_ptr<xe::vfs::Device> OpenCandidate(");
  const size_t is_package = swap.find("if(!ps5x360_disc::IsPackageFile(xe::path_to_utf8(path))) return state->emulator()->CreateVfsDevice(path,mount);", opened);
  const size_t device_path = swap.find("package=std::string(opened->GetDevicePath());", is_package);
  const size_t mounted = swap.find("return content->MountPackageUnregistered(mount,std::move(opened));", device_path);
  Expect(opened != std::string::npos && is_package != std::string::npos && device_path != std::string::npos && mounted != std::string::npos,
         "a package candidate is opened with its device path known before its device is made");
  Expect(Has(swap, "auto device=OpenCandidate(state,path,mount,package);") &&
             swap.find("auto device=state->emulator()->CreateVfsDevice(path,mount);") == std::string::npos,
         "every candidate is opened through OpenCandidate");
  const size_t own = swap.find("if(!accepted_package.empty()) {");
  const size_t moved = swap.find("if(!MovePackageLinks(fs,mount,accepted)) {", own);
  const size_t replaced = swap.find("} else if(!fs->ReplaceDeviceRetainingOld(std::move(accepted))) {", moved);
  const size_t after = swap.find("current->disc_number=uint8_t(requested);", replaced);
  Expect(own != std::string::npos && moved != std::string::npos && replaced != std::string::npos && after != std::string::npos,
         "a package moves the links, an image is replaced in place, then the disc number is set");
  Expect(Has(swap, "if(!package.empty()) state->content_manager()->CloseContentByDeviceName(package);") &&
             Has(swap, "if(!device || !device->Initialize()) {CloseCandidate(state,device,package);continue;}") &&
             Has(swap, "CloseCandidate(state,device,package);CloseCandidate(state,accepted,accepted_package);") &&
             Has(swap, "accepted=std::move(device);accepted_package=package;"),
         "packages not taken are closed again, also one whose device could not be made");
  const std::string catalog = Read("port/disc_catalog.cpp");
  Expect(Has(catalog, "ext==\".xex\"||ext==\".iso\"||ext==\".zar\"||IsPackageFile(p)"), "a package header is a mount input");
}

}  // namespace

int main() {
  const fs::path root = fs::temp_directory_path() / ("check-god-multidisc-" + std::to_string(std::random_device{}()));
  fs::remove_all(root);
  fs::create_directories(root);
  CheckParse();
  CheckLibrary(root);
  CheckCopies();
  CheckLinks();
  CheckCandidates(root);
  CheckTree();
  std::error_code ignored;
  fs::remove_all(root, ignored);
  if (failures) {
    std::printf("check-god-multidisc: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-god-multidisc: OK\n");
  return 0;
}
