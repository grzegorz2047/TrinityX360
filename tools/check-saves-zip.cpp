// SPDX-License-Identifier: MIT
// Fix 205 (tools/source-1.0.2/fixes/205-web-saves-zip.patch, GitHub issue #31):
// Web UI download of game saves as a .zip (all saves or one Title ID).
//
// Verifies:
//  1. ValidScope rejects path traversal ("../", empty, 7/9 hex chars, non-hex) and accepts
//     "all" plus valid 8-hex Title IDs; ArchiveFilename; DeviceFolder ("" -> internal);
//  2. Collect/Scan on two real temporary save devices (the internal folder and a USB drive):
//     - every device in its own top-level folder of the archive;
//     - the allow-list: saved games (00000001), original Xbox saves (00060000), profiles
//       (FFFE07D1/00010000), their Headers and local-players.txt; DLC, title updates, GOD,
//       XBLA, Xbox360Title, XNA, community games, themes, GameTitle, trailers and the
//       Headers of DLC stay out;
//     - one Title ID (case-insensitive) across both devices;
//     - non-16-hex root directories and non-8-hex title directories ignored;
//     - symlinked folders never followed (where the host can make one);
//  3. StreamZip: a valid ZIP (EOCD, central directory, local headers) of stored entries
//     whose bytes equal the source files byte for byte, including a file of several 64 KiB
//     pieces; no skipped.txt when nothing is left out;
//  4. the limits (file size, file count, archive size, as parameters) leave files out and
//     list each in skipped.txt with its reason, and Scan's totals agree with the archive;
//  5. keep_going false (a game started) ends the archive early;
//  6. the assembled tree: the routes behind web_key::Accept, refused while a game runs
//     (and stopping when one starts), errors caught, the devices from storage::Scan in
//     canary_game_main.cpp, the tab between Logs and Camera, the page's texts, and every
//     language file in english/lang with the new keys.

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
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

uint16_t Rd16(const std::string& b, size_t at) {
  return uint16_t(static_cast<unsigned char>(b[at]) | (static_cast<unsigned char>(b[at + 1]) << 8));
}

uint32_t Rd32(const std::string& b, size_t at) {
  return uint32_t(static_cast<unsigned char>(b[at])) |
         (uint32_t(static_cast<unsigned char>(b[at + 1])) << 8) |
         (uint32_t(static_cast<unsigned char>(b[at + 2])) << 16) |
         (uint32_t(static_cast<unsigned char>(b[at + 3])) << 24);
}

struct ParsedEntry {
  uint16_t method = 0;
  uint32_t crc = 0;
  uint32_t packed = 0;
  uint32_t size = 0;
  std::string data;  // the stored bytes
};

// Parses the central directory and checks each local header against it.
bool ParseZip(const std::string& bytes, std::map<std::string, ParsedEntry>& out) {
  if (bytes.size() < 22) return false;
  size_t eocd = std::string::npos;
  for (size_t i = bytes.size() - 22;; --i) {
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
  if (uint64_t(cd_off) + cd_size != eocd) return false;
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
    if (uint64_t(local_off) + 30 + name_len + packed > cd_off) return false;
    if (Rd32(bytes, local_off) != 0x04034B50u) return false;
    if (Rd16(bytes, local_off + 8) != method) return false;
    if (Rd32(bytes, local_off + 14) != crc) return false;
    if (Rd32(bytes, local_off + 18) != packed) return false;
    if (Rd32(bytes, local_off + 22) != size) return false;
    if (Rd16(bytes, local_off + 28) != 0) return false;
    if (bytes.substr(local_off + 30, name_len) != name) return false;
    const std::string data = bytes.substr(local_off + 30 + name_len, packed);
    out[name] = ParsedEntry{method, crc, packed, size, data};
    pos += 46 + name_len + extra_len + comment_len;
  }
  return pos == eocd;
}

bool Zip(const std::vector<sz::Source>& sources, const std::string& scope, std::string* bytes,
         sz::StreamResult* result = nullptr, const sz::Limits& limits = {},
         std::function<bool()> keep_going = {}) {
  bytes->clear();
  return sz::StreamZip(
      sources, scope,
      [bytes](const std::string& piece) {
        *bytes += piece;
        return true;
      },
      result, limits, std::move(keep_going));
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
  Expect(fn_all.rfind("TrinityX360-saves-all-", 0) == 0 && fn_all.ends_with(".zip"),
         "(a) ArchiveFilename formats all-saves name");
  Expect(fn_one.rfind("TrinityX360-saves-545407F2-", 0) == 0 && fn_one.ends_with(".zip"),
         "(a) ArchiveFilename uppercases Title ID");
  Expect(sz::DeviceFolder("") == "internal" && sz::DeviceFolder("usb0") == "usb0" &&
             sz::DeviceFolder("ext1") == "ext1" && sz::DeviceFolder("../x") == "___x",
         "(a) DeviceFolder names the internal folder and keeps names safe");
}

fs::path MakeRoot(const char* tag) {
  const fs::path root = fs::temp_directory_path() /
                        ("ps5x360-saveszip-" + std::string(tag) + "-" + std::to_string(std::rand()));
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root, ec);
  assert(!ec);
  return root;
}

void CheckDevicesAndZip() {
  const fs::path internal = MakeRoot("internal");
  const fs::path usb = MakeRoot("usb0");
  const std::vector<sz::Source> sources = {{"internal", internal}, {"usb0", usb}};

  const std::string players = "E000000100000000 Player1\n";
  const std::string profile = "PROFILE-GPD-HEADER-DATA-1234567890";
  const std::string gta_save(2048, 'G');
  const std::string gta_hdr = "GTA4-HEADER";
  std::string big;  // several 64 KiB pieces, not a multiple of them
  for (int i = 0; i < 300000; ++i) big += char('a' + (i * 7919) % 26);
  const std::string xbox_save = "XBOX-ORIGINAL-SAVE";
  const std::string rdr_save = "RDR-SAVE-DATA-XYZ";
  const std::string usb_gta = "GTA4-ON-USB";

  WriteFile(internal / "local-players.txt", players);
  WriteFile(internal / "E000000100000000" / "FFFE07D1" / "00010000" / "E000000100000000", profile);
  WriteFile(internal / "E000000100000000" / "545407F2" / "00000001" / "SGTA400", gta_save);
  WriteFile(internal / "E000000100000000" / "545407F2" / "Headers" / "00000001" / "SGTA400", gta_hdr);
  WriteFile(internal / "E000000100000000" / "545407F2" / "00000001" / "BIGSAVE", big);
  WriteFile(internal / "E000000100000000" / "4D530004" / "00060000" / "XBOXSAVE", xbox_save);
  WriteFile(usb / "E000000200000000" / "5454082B" / "00000001" / "RDRSAVE0", rdr_save);
  WriteFile(usb / "E000000100000000" / "545407F2" / "00000001" / "SGTA401", usb_gta);

  // Not saves: every other content type, and the Headers of DLC.
  for (const char* type : {"00000002", "000B0000", "00007000", "000D0000", "00004000", "00005000",
                           "00001000", "000E0000", "02000000", "00030000", "000A0000", "000C0000",
                           "00080000", "00090000"}) {
    WriteFile(internal / "0000000000000000" / "545407F2" / type / "PACKAGE", std::string(1024, 'D'));
    WriteFile(usb / "E000000100000000" / "545408A7" / type / "PACKAGE", std::string(1024, 'D'));
  }
  WriteFile(internal / "E000000100000000" / "545407F2" / "Headers" / "00000002" / "DLCHEAD", "dlc");
  WriteFile(internal / "not-a-xuid" / "545407F2" / "00000001" / "ignored", "no");
  WriteFile(internal / "E000000100000000" / "NOTHEX!!" / "00000001" / "ignored", "no");

  // A symlinked title folder pointing at another title's saves: never followed.
  bool linked = false;
  {
    std::error_code ec;
    fs::create_directory_symlink(internal / "E000000100000000" / "545407F2",
                                 internal / "E000000100000000" / "11111111", ec);
    linked = !ec;
    if (!linked) std::puts("note: the host cannot make a directory symlink; that case is skipped");
  }

  const auto inv = sz::Scan(sources);
  Expect(inv.games.size() == 3, "(b) Scan lists 3 titles with saves (GTA IV, RDR, an Xbox game)");
  Expect(inv.devices == 2, "(b) Scan saw saves on both devices");
  Expect(inv.profile_files == 2, "(b) local-players.txt + the FFFE07D1 profile");
  Expect(inv.total_files == 8, "(b) 8 save/profile files, every other content type left out");
  Expect(inv.total_bytes == players.size() + profile.size() + gta_save.size() + gta_hdr.size() +
                                big.size() + xbox_save.size() + rdr_save.size() + usb_gta.size(),
         "(b) Scan byte total matches the save files");
  Expect(inv.skipped_files == 0, "(b) nothing left out with the default limits");
  for (const auto& g : inv.games) {
    if (g.title_id == "545407F2") Expect(g.files == 4, "(b) GTA IV counts its saves on both devices");
  }

  std::string zip_all;
  sz::StreamResult all_result;
  Expect(Zip(sources, "all", &zip_all, &all_result), "(c) StreamZip('all') succeeds");
  Expect(all_result.entries == 8 && all_result.skipped == 0 && !all_result.aborted,
         "(c) StreamZip('all') writes 8 entries and leaves nothing out");
  std::map<std::string, ParsedEntry> parsed;
  Expect(ParseZip(zip_all, parsed), "(c) the all-saves ZIP parses cleanly");
  Expect(parsed.size() == 8, "(c) the central directory has 8 entries (no skipped.txt)");
  Expect(parsed.count(sz::kSkippedName) == 0, "(c) no skipped.txt when nothing is left out");
  const std::map<std::string, std::string> expected = {
      {"internal/local-players.txt", players},
      {"internal/E000000100000000/FFFE07D1/00010000/E000000100000000", profile},
      {"internal/E000000100000000/545407F2/00000001/SGTA400", gta_save},
      {"internal/E000000100000000/545407F2/Headers/00000001/SGTA400", gta_hdr},
      {"internal/E000000100000000/545407F2/00000001/BIGSAVE", big},
      {"internal/E000000100000000/4D530004/00060000/XBOXSAVE", xbox_save},
      {"usb0/E000000200000000/5454082B/00000001/RDRSAVE0", rdr_save},
      {"usb0/E000000100000000/545407F2/00000001/SGTA401", usb_gta},
  };
  for (const auto& [name, data] : expected) {
    const auto it = parsed.find(name);
    Expect(it != parsed.end(), "(c) the archive holds every save under its device's folder");
    if (it == parsed.end()) {
      std::fprintf(stderr, "  missing %s\n", name.c_str());
      continue;
    }
    Expect(it->second.method == 0 && it->second.packed == data.size() && it->second.size == data.size(),
           "(c) entries are stored with their sizes");
    Expect(it->second.data == data, "(c) stored bytes equal the source file byte for byte");
    Expect(it->second.crc == xbox360ps5::log_zip::Crc32(data), "(c) the entry's CRC32 matches");
  }

  std::string zip_one;
  sz::StreamResult one_result;
  Expect(Zip(sources, "545407f2", &zip_one, &one_result), "(c) StreamZip('545407f2') succeeds");
  std::map<std::string, ParsedEntry> one;
  Expect(ParseZip(zip_one, one) && one.size() == 4 && one_result.entries == 4,
         "(c) the single-game ZIP has GTA IV's 4 files from both devices");
  Expect(one.count("usb0/E000000100000000/545407F2/00000001/SGTA401") == 1 &&
             one.count("usb0/E000000200000000/5454082B/00000001/RDRSAVE0") == 0 &&
             one.count("internal/local-players.txt") == 0,
         "(c) the single-game ZIP leaves other games and profiles out");

  std::string dummy;
  Expect(!Zip(sources, "DEADBEEF", &dummy), "(c) an unknown Title ID produces no archive");
  Expect(!Zip(sources, "../etc", &dummy), "(c) a traversal scope is refused");
  Expect(!Zip({}, "all", &dummy), "(c) no device, no archive");
  if (linked) {
    Expect(one.count("internal/E000000100000000/11111111/00000001/SGTA400") == 0 &&
               parsed.count("internal/E000000100000000/11111111/00000001/SGTA400") == 0,
           "(c) a symlinked title folder is not followed");
  }

  // Limits as parameters: the 300000-byte file over the size limit, then a file count limit.
  sz::Limits small;
  small.max_file = 100000;
  std::string zip_small;
  sz::StreamResult small_result;
  Expect(Zip(sources, "all", &zip_small, &small_result, small), "(d) a backup with a file over the limit");
  std::map<std::string, ParsedEntry> small_parsed;
  Expect(ParseZip(zip_small, small_parsed), "(d) it parses");
  Expect(small_result.entries == 7 && small_result.skipped == 1, "(d) 7 files in, 1 left out");
  const auto skipped = small_parsed.find(sz::kSkippedName);
  Expect(skipped != small_parsed.end(), "(d) skipped.txt is in the archive");
  if (skipped != small_parsed.end()) {
    Expect(skipped->second.data.find("internal/E000000100000000/545407F2/00000001/BIGSAVE\t300000\tlarger than ") !=
               std::string::npos,
           "(d) skipped.txt names the file, its size and why");
  }
  const auto small_inv = sz::Scan(sources, small);
  Expect(small_inv.total_files == 7 && small_inv.skipped_files == 1 && small_inv.skipped_bytes == 300000,
         "(d) Scan's totals agree with the archive and count what is left out");

  sz::Limits few;
  few.max_files = 3;
  std::string zip_few;
  sz::StreamResult few_result;
  Expect(Zip(sources, "all", &zip_few, &few_result, few), "(d) a backup past the file limit");
  std::map<std::string, ParsedEntry> few_parsed;
  Expect(ParseZip(zip_few, few_parsed) && few_result.entries == 3 && few_result.skipped == 5 &&
             few_parsed.size() == 4,
         "(d) 3 files and skipped.txt listing the other 5");
  if (few_parsed.count(sz::kSkippedName)) {
    Expect(few_parsed[sz::kSkippedName].data.find("past the archive's limit of 3 files") != std::string::npos,
           "(d) skipped.txt gives the file limit as the reason");
  }

  sz::Limits tight;
  tight.max_archive = 200000;  // the big file does not fit, the rest does
  std::string zip_tight;
  sz::StreamResult tight_result;
  Expect(Zip(sources, "all", &zip_tight, &tight_result, tight) && tight_result.entries == 7 &&
             tight_result.skipped == 1,
         "(d) the archive limit leaves the big file out");
  Expect(zip_tight.find("past the archive's limit of") != std::string::npos,
         "(d) skipped.txt gives the archive limit as the reason");

  // A game starts during the download: the archive ends early.
  int asked = 0;
  std::string zip_cut;
  sz::StreamResult cut_result;
  Expect(!Zip(sources, "all", &zip_cut, &cut_result, {}, [&] { return ++asked <= 2; }),
         "(e) keep_going false ends the backup");
  Expect(cut_result.aborted && cut_result.entries == 2, "(e) it stopped after 2 files");
  std::map<std::string, ParsedEntry> cut;
  Expect(!ParseZip(zip_cut, cut), "(e) the cut archive has no central directory");

  std::error_code ec;
  fs::remove_all(internal, ec);
  fs::remove_all(usb, ec);
}

std::string Key(const std::string& english) {
  std::string key;
  for (char c : english) key += c == ' ' ? std::string("\\s") : std::string(1, c);
  return key + " = ";
}

void CheckAssembledTree(const char* lang_dir) {
  const std::string hdr = ReadText("include/xbox360ps5/web_settings.hpp");
  const std::string web = ReadText("platform/ps5/web_settings.cpp");
  const std::string main_cc = ReadText("src/canary_game_main.cpp");
  if (hdr.empty() || web.empty() || main_cc.empty()) {
    std::fprintf(stderr, "FAIL: expected the assembled tree's sources\n");
    ++failures;
    return;
  }
  Expect(hdr.find("void SetWebSaveDevices(") != std::string::npos,
         "(f) web_settings.hpp declares SetWebSaveDevices");
  Expect(web.find("#include \"xbox360ps5/saves_zip.hpp\"") != std::string::npos,
         "(f) web_settings.cpp includes saves_zip.hpp");
  const size_t gate = web.find("web_key::Accept(");
  const size_t api_saves = web.find("target == \"/api/saves\"");
  const size_t dl_saves = web.find("target == \"/saves.zip\"");
  Expect(gate != std::string::npos && api_saves != std::string::npos && dl_saves != std::string::npos &&
             api_saves > gate && dl_saves > gate,
         "(f) /api/saves and /saves.zip require the TV pairing key");
  const size_t next_route = web.find("} else if", dl_saves + 1);
  const std::string dl_route = web.substr(dl_saves, next_route - dl_saves);
  Expect(dl_route.find("saves_zip::ValidScope(") != std::string::npos,
         "(f) /saves.zip validates the scope");
  const size_t refuse = dl_route.find("motion::game_running.load()");
  const size_t send = dl_route.find("SendSavesZip(client");
  Expect(refuse != std::string::npos && send != std::string::npos && refuse < send &&
             dl_route.find("409") != std::string::npos,
         "(f) /saves.zip is refused while a game runs");
  Expect(web.substr(api_saves, dl_saves - api_saves).find("motion::game_running.load()") != std::string::npos,
         "(f) /api/saves answers busy while a game runs");
  const size_t fn = web.find("void SendSavesZip(");
  const std::string send_fn = web.substr(fn, web.find("\n}", fn) - fn);
  Expect(send_fn.find("try {") != std::string::npos && send_fn.find("catch (...)") != std::string::npos,
         "(f) SendSavesZip catches out-of-memory and filesystem errors");
  Expect(send_fn.find("return !motion::game_running.load();") != std::string::npos,
         "(f) the download stops when a game starts");
  Expect(web.find("save_folder") == std::string::npos && web.find("ActiveSaveFolder") == std::string::npos,
         "(f) no single-folder fallback is left");
  Expect(web.find("async function saves()") != std::string::npos && web.find("t.savesBusy") != std::string::npos &&
             web.find("r.skipped") != std::string::npos,
         "(f) the Saved data tab shows the busy text and what is left out");
  const size_t names = web.find("const names=state.categories.concat([t.logs,t.saves");
  Expect(names != std::string::npos, "(f) the Saved data tab comes right after Logs");
  Expect(web.find("if(tab==state.categories.length+1){saves();return;}") != std::string::npos,
         "(f) the tab after Logs shows the saves");

  const size_t devices = main_cc.find("SetWebSaveDevices(");
  Expect(devices != std::string::npos &&
             main_cc.find("xe::kernel::xam::storage::Scan(posix, internal, \"/mnt\")", devices) !=
                 std::string::npos,
         "(f) canary_game_main.cpp gives the web server every save device from storage::Scan");
  for (const char* text : {"Saved data", "No game data found.", "Download all saves (.zip)",
                           "Download one game's saves (.zip)",
                           "Close the game first: saves can be backed up from the menu.",
                           "Left out of the backup (listed in skipped.txt in the archive)"}) {
    Expect(main_cc.find(std::string("Tr(\"") + text + "\")") != std::string::npos,
           "(f) WebState publishes the translated saves-tab texts");
  }

  if (lang_dir && *lang_dir) {
    size_t files = 0;
    std::error_code ec;
    for (fs::directory_iterator it(lang_dir, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->path().extension() != ".txt") continue;
      ++files;
      const std::string lang = ReadText(it->path());
      for (const char* text : {"Saved data", "No game data found.", "Download all saves (.zip)",
                               "Download one game's saves (.zip)",
                               "Close the game first: saves can be backed up from the menu.",
                               "Left out of the backup (listed in skipped.txt in the archive)"}) {
        if (lang.find(Key(text)) == std::string::npos) {
          std::fprintf(stderr, "  %s lacks %s\n", it->path().filename().string().c_str(), text);
          Expect(false, "(f) every language file has the saves-tab keys");
        }
      }
    }
    Expect(files == 16, "(f) all 16 language files read");
  }
}

}  // namespace

int main(int argc, char** argv) {
  CheckScopeValidation();
  CheckDevicesAndZip();
  CheckAssembledTree(argc > 1 ? argv[1] : nullptr);
  if (failures) {
    std::fprintf(stderr, "FAIL: check-saves-zip (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-saves-zip");
  return 0;
}
