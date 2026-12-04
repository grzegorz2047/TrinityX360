// SPDX-License-Identifier: MIT
// Host check for TrinityX360 fix 250 (issue #89): the network-share store
// (include/xbox360ps5/net_share_store.hpp): its file, validation, the "/smb/<name>" paths, a pasted
// smb:// address split into fields, and log redaction; and that the store's credentials never reach
// game paths (game_paths.hpp) or the private-file list.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/net_share_store.hpp")
#include "xbox360ps5/game_paths.hpp"
#include "xbox360ps5/net_share_store.hpp"
#else
#error "fix 250 is not in this tree (include/xbox360ps5/net_share_store.hpp missing)"
#endif

using namespace xbox360ps5;
using net_share::Share;

static int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

static Share Nas() {
  Share s;
  s.name = "NAS games";
  s.server = "192.168.1.10";
  s.share = "Media";
  s.folder = "Games/Xbox 360";
  s.user = "player";
  s.password = " p@ss=word with spaces ";
  return s;
}

static void Validation() {
  CHECK(net_share::Validate(Nas()).empty());
  Share s = Nas();
  s.name = "";
  CHECK(!net_share::Validate(s).empty());
  s.name = "a/b";
  CHECK(!net_share::Validate(s).empty());
  s.name = ".hidden";
  CHECK(!net_share::Validate(s).empty());
  s = Nas();
  s.server = "nas.local:4445";
  CHECK(net_share::Validate(s).empty());
  s.server = "bad server";
  CHECK(!net_share::Validate(s).empty());
  s = Nas();
  s.share = "a\\b";
  CHECK(!net_share::Validate(s).empty());
  s = Nas();
  s.folder = "../etc";
  CHECK(!net_share::Validate(s).empty());
  s.folder = "/Games/";  // not normalised
  CHECK(!net_share::Validate(s).empty());
  s = Nas();
  s.password = "two\nlines";
  CHECK(!net_share::Validate(s).empty());
  CHECK(net_share::NormalizeFolder("\\Games\\\\Xbox 360\\ ") == std::optional<std::string>("Games/Xbox 360"));
  CHECK(!net_share::NormalizeFolder("Games/../x"));
}

static void Paths() {
  const Share s = Nas();
  CHECK(net_share::RootPath(s) == "/smb/NAS games/Games/Xbox 360");
  // The root is a valid game path and holds nothing secret.
  CHECK(NormalizeGamePath(net_share::RootPath(s)) == net_share::RootPath(s));
  CHECK(net_share::RootPath(s).find(s.password) == std::string::npos);
  CHECK(net_share::RootPath(s).find(s.server) == std::string::npos);
  CHECK(net_share::RootPath(s).find(s.user) == std::string::npos);
  CHECK(net_share::IsNetPath("/smb/nas/x.iso"));
  CHECK(net_share::IsNetPath("/smb/nas"));
  CHECK(!net_share::IsNetPath("/smb"));
  CHECK(!net_share::IsNetPath("/smb/"));
  CHECK(!net_share::IsNetPath("/smbx/nas"));
  CHECK(!net_share::IsNetPath("/mnt/usb0/xbox360"));
  auto split = net_share::SplitNetPath("/smb/NAS games/Games/Xbox 360/Halo.iso");
  CHECK(split && split->share_name == "NAS games" && split->relative == "Games/Xbox 360/Halo.iso");
  split = net_share::SplitNetPath("/smb/nas");
  CHECK(split && split->share_name == "nas" && split->relative.empty());
  CHECK(!net_share::SplitNetPath("/smb/nas/../../etc/passwd"));
  CHECK(net_share::SameName("NAS", "nas"));
}

static void StoreFile() {
  const auto dir = std::filesystem::temp_directory_path() / "check-net-share-store";
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  std::filesystem::create_directories(dir);
  const auto file = net_share::StorePath(dir);
  CHECK(file.filename() == "network-shares.txt");
  Share second = Nas();
  second.name = "pc";
  second.server = "desktop";
  second.share = "Xbox";
  second.folder = "";
  second.user = "";
  second.password = "";
  second.security = net_share::Security::kEncrypt;
  CHECK(net_share::WriteStore(file, {Nas(), second}));
  std::vector<Share> loaded;
  int skipped = -1;
  CHECK(net_share::ReadStore(file, loaded, &skipped) && skipped == 0);
  CHECK(loaded.size() == 2);
  if (loaded.size() == 2) {
    CHECK(loaded[0].password == Nas().password);  // spaces and '=' kept exactly
    CHECK(loaded[0].folder == "Games/Xbox 360");
    CHECK(loaded[1].security == net_share::Security::kEncrypt);
    CHECK(loaded[1].user.empty());
  }
  CHECK(!std::filesystem::exists(file.string() + ".tmp"));
#if !defined(_WIN32)
  const auto perms = std::filesystem::status(file).permissions();
  CHECK((perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) == std::filesystem::perms::none);
#endif
  // A store edited by hand: bad blocks are skipped and counted, duplicates keep the first.
  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << "# comment\r\n[share]\r\nname=ok\r\nserver=10.0.0.2\r\nshare=g\r\npassword=x=y\r\n"
           "[share]\nname=bad/name\nserver=10.0.0.3\nshare=g\n"
           "[share]\nname=OK\nserver=10.0.0.4\nshare=g\n"
           "[share]\nname=new\nserver=10.0.0.5\nshare=g\nfuture_key=1\n";
  }
  CHECK(net_share::ReadStore(file, loaded, &skipped));
  CHECK(loaded.size() == 2 && skipped == 2);
  if (loaded.size() == 2) {
    CHECK(loaded[0].name == "ok" && loaded[0].password == "x=y" && loaded[0].server == "10.0.0.2");
    CHECK(loaded[1].name == "new");
  }
  // game_paths.txt holds only the roots: nothing of the store.
  const auto paths_file = dir / "game_paths.txt";
  CHECK(WriteGamePaths(paths_file, {"/mnt/usb0/xbox360", net_share::RootPath(Nas())}));
  std::string text;
  {
    std::ifstream in(paths_file, std::ios::binary);
    text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }
  CHECK(text.find(Nas().password) == std::string::npos && text.find(Nas().server) == std::string::npos);
  std::vector<std::string> paths;
  CHECK(ReadGamePaths(paths_file, paths) && paths.size() == 2 && paths[1] == net_share::RootPath(Nas()));
  CHECK(net_share::IsPrivateFile("network-shares.txt"));
  CHECK(net_share::IsPrivateFile("network-shares.txt.tmp"));
  CHECK(!net_share::IsPrivateFile("game_paths.txt"));
  std::filesystem::remove_all(dir, ignored);
}

static void PastedAddress() {
  Share s;
  s.name = "keep";
  CHECK(net_share::ParseSmbUrl("smb://WORK;alice:se%3Acret@192.168.0.5:445/Games/Xbox%20360/", s));
  CHECK(s.name == "keep");
  CHECK(s.domain == "WORK" && s.user == "alice" && s.password == "se:cret");
  CHECK(s.server == "192.168.0.5" && s.share == "Games" && s.folder == "Xbox 360");
  Share t;
  CHECK(net_share::ParseSmbUrl("  \\\\nas\\media\\x360 ", t));
  CHECK(t.server == "nas" && t.share == "media" && t.folder == "x360" && t.user.empty() && t.password.empty());
  Share u;
  CHECK(net_share::ParseSmbUrl("smb://[fe80::1]/share", u) && u.server == "[fe80::1]" && u.share == "share");
  Share v;
  CHECK(!net_share::ParseSmbUrl("http://nas/share", v));
  CHECK(!net_share::ParseSmbUrl("smb://nas", v));          // no share
  CHECK(!net_share::ParseSmbUrl("smb://nas/s/../x", v));   // escapes the share
}

static void Redaction() {
  const std::vector<std::string> secrets = {"hunter22", "p@ss"};
  CHECK(!net_share::NeedsRedaction("LAUNCHER game /smb/nas/Halo.iso", secrets));
  CHECK(net_share::Redact("mount smb://bob:hunter22@nas/g failed", secrets) == "mount smb://bob:***@nas/g failed");
  CHECK(net_share::Redact("mount smb://bob:other@nas/g", {}) == "mount smb://bob:***@nas/g");
  CHECK(net_share::Redact("SMB://bob:x@nas", {}) == "SMB://bob:***@nas");
  CHECK(net_share::Redact("smb://nas/share (guest)", {}) == "smb://nas/share (guest)");
  CHECK(net_share::Redact("form password=abc&user=x", {}) == "form password=***&user=x");
  CHECK(net_share::Redact("{\"password\":\"abc def\",\"user\":\"x\"}", {}).find("abc") == std::string::npos);
  CHECK(net_share::Redact("Password: letmein", {}) == "Password: ***");
  CHECK(net_share::Redact("the p@ss was typed", secrets) == "the *** was typed");
  CHECK(net_share::Redact("x hunter22 y hunter22", secrets) == "x *** y ***");
  // RedactLine uses the stored passwords; short ones are left alone (they would hide words).
  Share a = Nas();
  a.password = "s3cr3tpw";
  Share b = Nas();
  b.name = "short";
  b.password = "ab";
  net_share::Secrets::Get().Set({a, b});
  std::string out;
  CHECK(net_share::RedactLine("connected with s3cr3tpw", &out) && out == "connected with ***");
  CHECK(!net_share::RedactLine("a table about abc", &out));
  net_share::Secrets::Get().Set({});
  CHECK(!net_share::RedactLine("connected with s3cr3tpw", &out));
}

int main() {
  std::printf("check-net-share-store (fix 250)\n");
  Validation();
  Paths();
  StoreFile();
  PastedAddress();
  Redaction();
  if (failures) {
    std::printf("check-net-share-store: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-net-share-store: OK\n");
  return 0;
}
