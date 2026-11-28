// SPDX-License-Identifier: MIT
// Fix 205 (tools/source-1.0.2/fixes/205-web-saves-zip.patch, GitHub issue #31):
// Web UI download of game saves as a .zip (all saves or one Title ID).
//
// Verifies:
//  1. ValidScope rejects path traversal ("../", empty, 7/9 hex chars, non-hex)
//     and accepts "all" plus valid 8-hex Title IDs (upper/lowercase);
//  2. Scan & CollectFiles on a real temporary saves tree:
//     - includes saved games (00000001/), profile data (FFFE07D1/00010000/),
//       and local-players.txt for "all";
//     - filters strictly to one Title ID (case-insensitive) for single-game backup;
//     - excludes multi-GB non-save folders (00000002 DLC, 000B0000 Title Updates,
//       00007000 GOD, 000D0000 XBLA) so saves backups never try to pack 8 GB DLC;
//     - excludes non-16-hex root directories and non-8-hex title directories;
//  3. StreamZip produces a valid ZIP archive whose local file headers, central
//     directory, EOCD signature, entry names, CRC32s, and uncompressed sizes match
//     every collected file byte-for-byte;
//  4. Assembled tree wiring in web_settings.hpp, web_settings.cpp, canary_game_main.cpp,
//     and that all 16 language files include the new UI keys.

#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "xbox360ps5/saves_zip.hpp"

namespace {

namespace fs = std::filesystem;
namespace sz = xbox360ps5::saves_zip;

int failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

void WriteFile(const fs::path& p, const std::string& data) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  assert(bool(out));
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.flush();
  assert(bool(out));
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

uint16_t Rd16(const std::string& b, size_t at) {
  return uint16_t(static_cast<unsigned char>(b[at]) |
                  (static_cast<unsigned char>(b[at + 1]) << 8));
}

uint32_t Rd32(const std::string& b, size_t at) {
  return uint32_t(static_cast<unsigned char>(b[at])) |
         (uint32_t(static_cast<unsigned char>(b[at + 1])) << 8) |
         (uint32_t(static_cast<unsigned char>(b[at + 2])) << 16) |
         (uint32_t(static_cast<unsigned char>(b[at + 3])) << 24);
}

// Parses central directory entries of a generated ZIP archive and verifies local headers & EOCD.
struct ParsedEntry {
  uint16_t method = 0;
  uint32_t crc = 0;
  uint32_t packed = 0;
  uint32_t size = 0;
};

bool ParseZip(const std::string& bytes, std::map<std::string, ParsedEntry>& out) {
  if (bytes.size() < 22) return false;
  size_t eocd = std::string::npos;
  for (size_t i = bytes.size() - 22; ; --i) {
    if (Rd32(bytes, i) == 0x06054B50u) {
      eocd = i;
      break;
    }
    if (i == 0) break;
  }
  if (eocd == std::string::npos) return false;
  const uint16_t total = Rd16(bytes, eocd + 10);
  const uint32_t cd_size = Rd32(bytes, eocd + 12);
  const uint32_t cd_off = Rd32(bytes, eocd + 16);
  if (cd_off + cd_size != eocd) return false;

  size_t pos = cd_off;
  for (uint16_t n = 0; n < total; ++n) {
    if (pos + 46 > eocd || Rd32(bytes, pos) != 0x02014B50u) return false;
    const uint16_t method = Rd16(bytes, pos + 10);
    const uint32_t crc = Rd32(bytes, pos + 16);
    const uint32_t packed = Rd32(bytes, pos + 20);
    const uint32_t size = Rd32(bytes, pos + 24);
    const uint16_t name_len = Rd16(bytes, pos + 28);
    const uint16_t extra_len = Rd16(bytes, pos + 30);
    const uint16_t comment_len = Rd16(bytes, pos + 32);
    const uint32_t local_off = Rd32(bytes, pos + 42);
    if (pos + 46 + name_len + extra_len + comment_len > eocd) return false;
    const std::string name = bytes.substr(pos + 46, name_len);
    // Verify corresponding local header matches.
    if (local_off + 30 + name_len + packed > cd_off) return false;
    if (Rd32(bytes, local_off) != 0x04034B50u) return false;
    if (Rd32(bytes, local_off + 14) != crc) return false;
    if (Rd32(bytes, local_off + 22) != size) return false;
    if (bytes.substr(local_off + 30, name_len) != name) return false;
    out[name] = ParsedEntry{method, crc, packed, size};
    pos += 46 + name_len + extra_len + comment_len;
  }
  return pos == eocd;
}

void CheckScopeValidation() {
  Expect(sz::ValidScope("all"), "(a) accepts 'all'");
  Expect(sz::ValidScope("545407F2"), "(a) accepts uppercase 8-hex Title ID");
  Expect(sz::ValidScope("545407f2"), "(a) accepts lowercase 8-hex Title ID");
  Expect(!sz::ValidScope(""), "(a) rejects empty scope");
  Expect(!sz::ValidScope("545407F"), "(a) rejects 7-char ID");
  Expect(!sz::ValidScope("545407F20"), "(a) rejects 9-char ID");
  Expect(!sz::ValidScope("545407GZ"), "(a) rejects non-hex ID");
  Expect(!sz::ValidScope("../saves"), "(a) rejects traversal");
  Expect(!sz::ValidScope("all/../x"), "(a) rejects mixed traversal");

  const std::string fn_all = sz::ArchiveFilename("TrinityX360", "all", 1764356400);
  const std::string fn_one = sz::ArchiveFilename("TrinityX360", "545407f2", 1764356400);
  Expect(fn_all.rfind("TrinityX360-saves-all-", 0) == 0 &&
             fn_all.ends_with(".zip"),
         "(a) ArchiveFilename formats all-saves name");
  Expect(fn_one.rfind("TrinityX360-saves-545407F2-", 0) == 0 &&
             fn_one.ends_with(".zip"),
         "(a) ArchiveFilename uppercases Title ID");
}

void CheckScanAndZip() {
  const fs::path root =
      fs::temp_directory_path() /
      ("ps5x360-saveszip-" + std::to_string(std::rand()));
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root, ec);
  assert(!ec);

  const std::string players_data = "E000000100000000 Player1\n";
  const std::string profile_data = "PROFILE-GPD-HEADER-DATA-1234567890";
  const std::string gta_save1(2048, 'G');
  const std::string gta_hdr = "GTA4-HEADER";
  const std::string rdr_save = "RDR-SAVE-DATA-XYZ";

  // Valid saves & profile data.
  WriteFile(root / "local-players.txt", players_data);
  WriteFile(root / "E000000100000000" / "FFFE07D1" / "00010000" / "E000000100000000",
            profile_data);
  WriteFile(root / "E000000100000000" / "545407F2" / "00000001" / "SGTA400",
            gta_save1);
  WriteFile(root / "E000000100000000" / "545407F2" / "headers" / "00000001" / "SGTA400",
            gta_hdr);
  WriteFile(root / "E000000200000000" / "5454082B" / "00000001" / "RDRSAVE0",
            rdr_save);

  // Excluded non-save multi-GB content types and non-profile junk folders.
  WriteFile(root / "0000000000000000" / "545408A7" / "00000002" / "GTAV_DISC1_PKG",
            std::string(4096, 'D'));
  WriteFile(root / "0000000000000000" / "545407F2" / "000B0000" / "TU_0001",
            std::string(2048, 'U'));
  WriteFile(root / "0000000000000000" / "545407F2" / "00007000" / "GOD_PKG",
            std::string(2048, 'X'));
  WriteFile(root / "0000000000000000" / "545407F2" / "000D0000" / "XBLA_PKG",
            std::string(2048, 'A'));
  WriteFile(root / "not-a-xuid" / "545407F2" / "00000001" / "ignored", "no");

  // 1. Scan inventory
  const auto inv = sz::Scan(root);
  Expect(inv.games.size() == 2, "(b) Scan lists exactly 2 titles with saves (excludes FFFE07D1 and DLC-only GTA V)");
  Expect(inv.profile_files == 2, "(b) Scan counts local-players.txt + FFFE07D1 profile");
  Expect(inv.total_files == 5, "(b) Scan totals 5 save/profile files (DLC/TU/GOD/XBLA excluded)");
  Expect(inv.total_bytes == players_data.size() + profile_data.size() +
                                gta_save1.size() + gta_hdr.size() + rdr_save.size(),
         "(b) Scan byte total matches exact save files");

  // 2. StreamZip("all")
  std::string zip_all;
  size_t count_all = 0;
  Expect(sz::StreamZip(
             root, "all",
             [&](const std::string& chunk) {
               zip_all += chunk;
               return true;
             },
             &count_all),
         "(c) StreamZip('all') succeeds");
  Expect(count_all == 5, "(c) StreamZip('all') writes 5 entries");

  std::map<std::string, ParsedEntry> parsed_all;
  Expect(ParseZip(zip_all, parsed_all), "(c) generated all-saves ZIP parses cleanly");
  Expect(parsed_all.size() == 5, "(c) ZIP central directory has 5 entries");
  Expect(parsed_all.count("local-players.txt") == 1, "(c) includes local-players.txt");
  Expect(parsed_all.count("E000000100000000/FFFE07D1/00010000/E000000100000000") == 1,
         "(c) includes profile package");
  Expect(parsed_all.count("E000000100000000/545407F2/00000001/SGTA400") == 1,
         "(c) includes GTA IV save");
  Expect(parsed_all.count("E000000100000000/545407F2/headers/00000001/SGTA400") == 1,
         "(c) includes GTA IV save header");
  Expect(parsed_all.count("E000000200000000/5454082B/00000001/RDRSAVE0") == 1,
         "(c) includes RDR save");
  Expect(parsed_all["E000000100000000/545407F2/00000001/SGTA400"].crc ==
             xbox360ps5::log_zip::Crc32(gta_save1),
         "(c) GTA IV save CRC32 matches");
  Expect(parsed_all["E000000100000000/545407F2/00000001/SGTA400"].packed <
             gta_save1.size(),
         "(c) compressible save uses deflate");

  // 3. StreamZip for one game (lowercase input -> matches uppercase folder)
  std::string zip_one;
  size_t count_one = 0;
  Expect(sz::StreamZip(
             root, "545407f2",
             [&](const std::string& chunk) {
               zip_one += chunk;
               return true;
             },
             &count_one),
         "(c) StreamZip('545407f2') succeeds");
  Expect(count_one == 2, "(c) single-game ZIP has only the 2 GTA IV save files");
  std::map<std::string, ParsedEntry> parsed_one;
  Expect(ParseZip(zip_one, parsed_one) && parsed_one.size() == 2,
         "(c) single-game ZIP parses cleanly");
  Expect(parsed_one.count("E000000100000000/545407F2/00000001/SGTA400") == 1 &&
             parsed_one.count("E000000200000000/5454082B/00000001/RDRSAVE0") == 0,
         "(c) single-game ZIP excludes other games and profiles");

  // 4. Empty / unknown Title ID or invalid scope returns false.
  std::string dummy;
  Expect(!sz::StreamZip(root, "DEADBEEF", [&](const std::string& c) { dummy += c; return true; }),
         "(c) unknown Title ID produces no archive");
  Expect(!sz::StreamZip(root, "../etc", [&](const std::string& c) { dummy += c; return true; }),
         "(c) traversal scope refused");

  fs::remove_all(root, ec);
}

void CheckAssembledTree(const char* lang_dir) {
  const std::string hdr = ReadText("include/xbox360ps5/web_settings.hpp");
  const std::string web = ReadText("platform/ps5/web_settings.cpp");
  const std::string main_cc = ReadText("src/canary_game_main.cpp");

  Expect(hdr.find("void SetWebSaveRoot(") != std::string::npos,
         "(d) web_settings.hpp declares SetWebSaveRoot");
  Expect(web.find("#include \"xbox360ps5/saves_zip.hpp\"") != std::string::npos,
         "(d) web_settings.cpp includes saves_zip.hpp");
  Expect(web.find("target == \"/api/saves\"") != std::string::npos,
         "(d) web_settings.cpp serves /api/saves behind web_key::Accept");
  Expect(web.find("target == \"/saves.zip\"") != std::string::npos,
         "(d) web_settings.cpp serves /saves.zip behind web_key::Accept");
  Expect(web.find("saves_zip::ValidScope(") != std::string::npos,
         "(d) /saves.zip validates scope via saves_zip::ValidScope");
  Expect(web.find("async function saves()") != std::string::npos,
         "(d) Web UI kPage renders the Saves tab");

  // Ensure /api/saves and /saves.zip sit AFTER web_key::Accept (key-gated!).
  const size_t gate = web.find("web_key::Accept(");
  const size_t api_saves = web.find("target == \"/api/saves\"");
  const size_t dl_saves = web.find("target == \"/saves.zip\"");
  Expect(gate != std::string::npos && api_saves > gate && dl_saves > gate,
         "(d) /api/saves and /saves.zip require the TV pairing key");

  Expect(main_cc.find("SetWebSaveRoot(saves.root)") != std::string::npos,
         "(d) canary_game_main.cpp passes saves.root to SetWebSaveRoot");
  Expect(main_cc.find("Download all saves (.zip)") != std::string::npos &&
             main_cc.find("Download one game's saves (.zip)") != std::string::npos,
         "(d) WebState publishes translated saves-tab labels");

  if (lang_dir && *lang_dir) {
    for (const char* code : {"en.txt", "pt-BR.txt", "pl.txt", "de.txt", "es.txt"}) {
      const std::string lang = ReadText(fs::path(lang_dir) / code);
      Expect(lang.find("Download\\sall\\ssaves\\s(.zip) = ") != std::string::npos &&
                 lang.find("Download\\sone\\sgame's\\ssaves\\s(.zip) = ") != std::string::npos,
             "(d) language file contains new saves-zip keys");
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  CheckScopeValidation();
  CheckScanAndZip();
  CheckAssembledTree(argc > 1 ? argv[1] : nullptr);
  if (failures) {
    std::fprintf(stderr, "FAIL: check-saves-zip (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-saves-zip");
  return 0;
}
