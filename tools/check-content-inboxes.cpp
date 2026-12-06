// SPDX-License-Identifier: MIT
// Fix 283 (tools/source-1.0.2/fixes/283-content-inbox-data-root.patch): the launcher looks for the
// title updates and DLC a player copied in the data folder's assets (XBOX360PS5_DATA_ROOT
// "/assets"), the folder the Updates and DLC pages name ("PPSA83600/assets/updates"), and no longer
// only in the package's /app0/assets. On the console a Black Ops III title update copied to
// /data/homebrew/PPSA83600/assets/updates was never found, and the game stopped at "Update
// required".
//  (a) content_inboxes: AssetRoots is the data folder's assets, then /app0/assets; UpdateInboxes,
//      DlcInboxes, OwnDlcFolders and GameFolders put the data folder first and keep every folder
//      the launcher searched before (the /app0 ones, the game's own updates/ and dlc/, each
//      library root's), with the same "count ignored" flags;
//  (b) on a temporary folder standing in for the data folder and /app0: a made-up title update
//      (LIVE, type 000B0000) in <data>/assets/updates and one in the game's own folder there are
//      found by tu::Find through these inboxes, a DLC package in <data>/assets/dlc by dlc2::Find,
//      and another game's update is counted as ignored only in the game's own folder; with the
//      inboxes the launcher used before (only /app0) none of them is found;
//  (c) the assembled launcher.cpp uses content_inboxes for the update and DLC inboxes, the
//      per-game folders and the "copy it here" folders, and keeps no inbox list of its own.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include "../port/update_manager.hpp"
#include "xbox360ps5/content_inboxes.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace ci = xbox360ps5::content_inboxes;
namespace tu = xbox360ps5::tu;
namespace dlc2 = xbox360ps5::dlc2;

int failures = 0;
void Expect(bool cond, const std::string& what) {
  if (!cond) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  }
}
std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

template <class List, class Item>
long IndexOf(const List& list, const Item& item) {
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i] == item) return long(i);
  return -1;
}

void Put32(std::vector<unsigned char>& b, size_t at, uint32_t v) {
  b[at] = uint8_t(v >> 24); b[at + 1] = uint8_t(v >> 16); b[at + 2] = uint8_t(v >> 8); b[at + 3] = uint8_t(v);
}
// A made-up Xbox 360 content package header (no data): magic, content type, media, version, title.
void Package(const fs::path& path, uint32_t type, uint32_t title, uint32_t version) {
  fs::create_directories(path.parent_path());
  std::vector<unsigned char> head(0x1000, 0);
  head[0] = 'L'; head[1] = 'I'; head[2] = 'V'; head[3] = 'E';
  Put32(head, 0x344, type);
  Put32(head, 0x354, 0x12345678);
  Put32(head, 0x358, version);
  Put32(head, 0x360, title);
  Put32(head, 0x3A9, 1);  // not an STFS volume: no size expected
  const char name[] = "Title Update";
  for (size_t i = 0; name[i]; ++i) head[0x411 + 2 * i + 1] = uint8_t(name[i]);
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(head.data()), std::streamsize(head.size()));
}

void CheckLists() {
  const auto assets = ci::AssetRoots();
  Expect(assets.size() == 2 && assets[0] == fs::path("/data/homebrew/" XBOX360PS5_TITLE_ID "/assets") &&
             assets[1] == fs::path("/app0/assets"),
         "(a) AssetRoots: the data folder's assets first, then /app0/assets");
  Expect(ci::PlayerAssets() == assets[0], "(a) new files are copied to the data folder's assets");

  const fs::path game = "/mnt/ext1/xbox360/Call of Duty/Black Ops III.iso";
  const std::vector<std::string> roots = {"/mnt/ext1/xbox360", "/data/xbox360"};
  const std::string own = "Black Ops III";
  const auto updates = ci::UpdateInboxes(game, roots, own);
  const fs::path data = assets[0];
  using U = ci::UpdateInbox;
  // Every inbox of the launcher before this fix, in its order, with its flag.
  const std::vector<U> before = {{fs::path("/app0/assets/updates") / own, true},
                                 {fs::path("/app0/assets/dlc") / own, false},
                                 {"/app0/assets/updates", false}, {"/app0/updates", false},
                                 {game.parent_path() / "updates", true}, {"/app0/assets/dlc", false},
                                 {"/app0/dlc", false}, {game.parent_path() / "dlc", false},
                                 {fs::path(roots[0]) / "updates", true}, {fs::path(roots[0]) / "dlc", false},
                                 {fs::path(roots[1]) / "updates", true}, {fs::path(roots[1]) / "dlc", false}};
  long last = -1;
  bool ordered = true;
  for (const auto& old : before) {
    const long at = IndexOf(updates, old);
    Expect(at >= 0, "(a) updates still searched in " + old.first.string());
    if (at >= 0 && at < last) ordered = false;
    if (at >= 0) last = at;
  }
  Expect(ordered, "(a) the earlier update inboxes keep their order");
  Expect(updates.size() == before.size() + 4, "(a) four data-folder update inboxes added");
  Expect(IndexOf(updates, U{data / "updates" / own, true}) == 0, "(a) the game's own data-folder updates folder comes first");
  Expect(IndexOf(updates, U{data / "dlc" / own, false}) >= 0, "(a) the game's own data-folder dlc folder is searched for updates");
  Expect(IndexOf(updates, U{data / "updates", false}) >= 0 &&
             IndexOf(updates, U{data / "updates", false}) < IndexOf(updates, U{"/app0/assets/updates", false}),
         "(a) the data folder's assets/updates comes before /app0's");
  Expect(IndexOf(updates, U{data / "dlc", false}) >= 0, "(a) the data folder's assets/dlc is searched for updates");

  const auto dlc = ci::DlcInboxes(game, roots, own);
  const std::vector<fs::path> dlc_before = {fs::path("/app0/assets/dlc") / own, "/app0/assets/dlc", "/app0/dlc",
                                            game.parent_path() / "dlc", fs::path(roots[0]) / "dlc",
                                            fs::path(roots[1]) / "dlc"};
  last = -1;
  ordered = true;
  for (const auto& old : dlc_before) {
    const long at = IndexOf(dlc, old);
    Expect(at >= 0, "(a) DLC still searched in " + old.string());
    if (at >= 0 && at < last) ordered = false;
    if (at >= 0) last = at;
  }
  Expect(ordered, "(a) the earlier DLC inboxes keep their order");
  Expect(dlc.size() == dlc_before.size() + 2 && dlc[0] == data / "dlc" / own && IndexOf(dlc, data / "dlc") >= 0,
         "(a) the data folder's dlc folders come first");
  const auto mine = ci::OwnDlcFolders(own);
  Expect(mine.size() == 2 && mine[0] == data / "dlc" / own && mine[1] == fs::path("/app0/assets/dlc") / own,
         "(a) the game's own DLC folders: the data folder's, then /app0's");
  const auto made = ci::GameFolders(own);
  Expect(IndexOf(made, data / "updates" / own) >= 0 && IndexOf(made, data / "dlc" / own) >= 0 &&
             IndexOf(made, fs::path("/app0/assets/updates") / own) >= 0 &&
             IndexOf(made, fs::path("/app0/assets/dlc") / own) >= 0 && made.size() == 4,
         "(a) each game's folders are made in the data folder and in /app0/assets");
}

std::vector<tu::Inbox> ToTu(const std::vector<ci::UpdateInbox>& list) {
  std::vector<tu::Inbox> out;
  for (const auto& [folder, count] : list) out.push_back({folder, count});
  return out;
}

void CheckFolders() {
  const fs::path base = fs::temp_directory_path() / "check-content-inboxes";
  std::error_code ec;
  fs::remove_all(base, ec);
  const fs::path data = base / "data-assets", app = base / "app0-assets", lib = base / "library";
  const fs::path saves = base / "saves", game = lib / "Call of Duty" / "Black Ops III.iso";
  const std::string own = "Black Ops III";
  const uint32_t title = 0x4156091D, other = 0x415608C3;
  fs::create_directories(app / "updates");
  fs::create_directories(game.parent_path());
  std::ofstream(game) << "iso";
  Package(data / "updates" / "TU_BO3_8", 0x000B0000, title, 0x00000008);
  Package(data / "updates" / own / "TU_BO3_9", 0x000B0000, title, 0x00000009);
  Package(data / "updates" / own / "TU_BO2", 0x000B0000, other, 0x00000003);
  Package(data / "dlc" / "BO3_MAP_PACK", 0x00000002, title, 0);

  const std::vector<std::string> roots = {lib.string()};
  const std::vector<fs::path> assets = {data, app};
  const tu::Found found = tu::Find(title, saves, ToTu(ci::UpdateInboxes(game, roots, own, assets)));
  size_t mine = 0;
  for (const auto& item : found.items)
    if (item.state == tu::State::available && (item.file == "TU_BO3_8" || item.file == "TU_BO3_9")) ++mine;
  Expect(mine == 2, "(b) both updates in the data folder's assets/updates are found (" + std::to_string(mine) + ")");
  Expect(found.items.size() == 2, "(b) another game's update is not listed");
  Expect(found.other_game == 1, "(b) another game's update in the game's own folder is counted as ignored");
  const tu::Item* pending = tu::Pending(found, 0x12345678);
  Expect(pending && pending->file == "TU_BO3_9", "(b) Play installs the newest of them");

  const dlc2::Found dlcs = dlc2::Find(title, {}, ci::DlcInboxes(game, roots, own, assets));
  Expect(dlcs.items.size() == 1 && dlcs.items[0].file == "BO3_MAP_PACK", "(b) a DLC in the data folder's assets/dlc is found");

  // The launcher's inboxes before this fix (only /app0/assets) miss all of them.
  const std::vector<tu::Inbox> old = {{app / "updates" / own, true}, {app / "dlc" / own, false},
                                      {app / "updates", false}, {game.parent_path() / "updates", true},
                                      {app / "dlc", false}, {game.parent_path() / "dlc", false},
                                      {lib / "updates", true}, {lib / "dlc", false}};
  Expect(tu::Find(title, saves, old).items.empty(), "(b) the old inboxes find none of them (the bug)");
  fs::remove_all(base, ec);
}

void CheckTree() {
  const std::string launcher = Read("src/launcher.cpp");
  Expect(!launcher.empty(), "(c) src/launcher.cpp present");
  Expect(Has(launcher, "#include \"xbox360ps5/content_inboxes.hpp\""), "(c) launcher.cpp includes content_inboxes.hpp");
  Expect(Has(launcher, "xbox360ps5::content_inboxes::UpdateInboxes(game, roots, GameFolderName(name))"),
         "(c) the update inboxes come from content_inboxes");
  Expect(Has(launcher, "xbox360ps5::content_inboxes::DlcInboxes(launch_.path, settings_.game_paths, GameFolderName(launch_.name))"),
         "(c) Play's DLC inboxes come from content_inboxes");
  Expect(Has(launcher, "xbox360ps5::content_inboxes::DlcInboxes(game->path, settings_.game_paths, GameFolderName(game->name))"),
         "(c) the DLC tab's inboxes come from content_inboxes");
  Expect(Has(launcher, "xbox360ps5::content_inboxes::OwnDlcFolders(GameFolderName(game->name))") &&
             Has(launcher, "dlc2::Find(title, {}, own)"),
         "(c) ignored DLC is counted in the game's own folders");
  Expect(Has(launcher, "xbox360ps5::content_inboxes::GameFolders(folder)"), "(c) each game's folders made through content_inboxes");
  Expect(Has(launcher, "content_inboxes::PlayerAssets() / \"updates\"") && Has(launcher, "content_inboxes::PlayerAssets() / \"dlc\""),
         "(c) the copy-it-here folders are the data folder's");
  Expect(!Has(launcher, "fs::path(\"/app0/assets/updates\")") && !Has(launcher, "fs::path(\"/app0/assets/dlc\")") &&
             !Has(launcher, "\"/app0/assets/dlc\", \"/app0/dlc\""),
         "(c) no inbox list of its own is left in launcher.cpp");
}
}  // namespace

int main() {
  CheckLists();
  CheckFolders();
  CheckTree();
  if (failures) {
    std::fprintf(stderr, "check-content-inboxes: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("check-content-inboxes: OK");
  return 0;
}
