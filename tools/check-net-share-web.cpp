// SPDX-License-Identifier: MIT
// Host check for TrinityX360 fix 252 (issue #89): network shares from the settings page and the
// launcher (include/xbox360ps5/net_share_web.hpp): the game folders follow the shares, a form
// keeps a stored password when its field is empty, the page never gets a password back, and every
// reason and test result has its text in every interface language.
//   check-net-share-web <english/lang dir>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/net_share_web.hpp")
#include "xbox360ps5/net_share_web.hpp"
#else
#error "fix 252 is not in this tree (include/xbox360ps5/net_share_web.hpp missing)"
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

static Share Make(const char* name, const char* folder, const char* password) {
  Share s;
  s.name = name;
  s.server = "10.0.0.2";
  s.share = "Games";
  s.folder = folder;
  s.user = "me";
  s.password = password;
  return s;
}

static void Roots() {
  std::vector<std::string> paths = {"/mnt/usb0/xbox360", "/smb/old", "/smb/nas/Xbox360/Extra", "/data/xbox360"};
  const std::vector<Share> shares = {Make("nas", "Xbox360", "pw1234"), Make("pc", "", "")};
  CHECK(net_share_web::ApplyRoots(paths, shares));
  // The removed share's root left, the folder below a kept share's root stayed, local ones stayed,
  // the new roots joined at the end.
  CHECK((paths == std::vector<std::string>{"/mnt/usb0/xbox360", "/smb/nas/Xbox360/Extra", "/data/xbox360",
                                           "/smb/nas/Xbox360", "/smb/pc"}));
  CHECK(!net_share_web::ApplyRoots(paths, shares));  // nothing more to do
  // The share's folder changed: its old root and the folder below it go.
  std::vector<Share> moved = {Make("nas", "Other", "pw1234"), Make("pc", "", "")};
  CHECK(net_share_web::ApplyRoots(paths, moved));
  CHECK((paths == std::vector<std::string>{"/mnt/usb0/xbox360", "/data/xbox360", "/smb/pc", "/smb/nas/Other"}));
  CHECK(net_share_web::ApplyRoots(paths, {}));
  CHECK((paths == std::vector<std::string>{"/mnt/usb0/xbox360", "/data/xbox360"}));
}

static void Forms() {
  std::vector<Share> shares;
  std::map<std::string, std::string> form = {{"action", "save"},   {"name", "nas"},    {"server", "192.168.1.5"},
                                             {"share", "Media"},   {"folder", "\\Xbox 360\\"}, {"user", "bob"},
                                             {"password", "s3cret!"}, {"security", "sign"}};
  CHECK(net_share_web::ApplyForm(form, shares).empty());
  CHECK(shares.size() == 1 && shares[0].folder == "Xbox 360" && shares[0].security == net_share::Security::kSign);
  // Changed with an empty password field: the stored one stays.
  form["original"] = "nas";
  form["password"] = "";
  form["server"] = "192.168.1.6";
  CHECK(net_share_web::ApplyForm(form, shares).empty());
  CHECK(shares.size() == 1 && shares[0].password == "s3cret!" && shares[0].server == "192.168.1.6");
  // Cleared on purpose.
  form["clear_password"] = "1";
  CHECK(net_share_web::ApplyForm(form, shares).empty() && shares[0].password.empty());
  // A pasted address fills the fields; its password is kept, never the address itself.
  std::map<std::string, std::string> paste = {{"action", "save"}, {"url", "smb://ann:pw%20x@nas2/Games/X360"}};
  CHECK(net_share_web::ApplyForm(paste, shares).empty());
  CHECK(shares.size() == 2 && shares[1].name == "Games" && shares[1].server == "nas2" && shares[1].user == "ann" &&
        shares[1].password == "pw x" && shares[1].folder == "X360");
  // Refusals, each with its reason.
  std::map<std::string, std::string> clash = form;
  clash.erase("original");
  clash["name"] = "NAS";
  CHECK(net_share_web::ApplyForm(clash, shares) == net_share_web::kNameTaken);
  std::map<std::string, std::string> bad = {{"action", "save"}, {"name", "x"}, {"server", ""}, {"share", "s"}};
  CHECK(net_share_web::ApplyForm(bad, shares) == net_share::kBadServer);
  bad["server"] = "nas";
  bad["folder"] = "../up";
  CHECK(net_share_web::ApplyForm(bad, shares) == net_share::kBadFolder);
  std::map<std::string, std::string> url = {{"action", "save"}, {"url", "ftp://x/y"}};
  CHECK(net_share_web::ApplyForm(url, shares) == net_share_web::kBadAddress);
  std::map<std::string, std::string> remove = {{"action", "remove"}, {"name", "games"}};
  CHECK(net_share_web::ApplyForm(remove, shares).empty() && shares.size() == 1);
  CHECK(net_share_web::ApplyForm(remove, shares) == net_share_web::kNoSuchShare);
}

static void PageNeverGetsPasswords() {
  const std::vector<Share> shares = {Make("nas", "Xbox360", "Sup3rSecret\"pw"), Make("pc", "", "")};
  const std::string json = net_share_web::SharesJson(shares);
  std::printf("  %s\n", json.c_str());
  CHECK(json.find("Sup3rSecret") == std::string::npos);
  CHECK(json.find("\"password\":true") != std::string::npos);
  CHECK(json.find("\"password\":false") != std::string::npos);
  CHECK(json.find("\"root\":\"/smb/nas/Xbox360\"") != std::string::npos);
  CHECK(net_share_web::JsonEscape("a\"b\\c\n") == "\"a\\\"b\\\\c\\u000a\"");
}

static std::set<std::string> Keys(const std::filesystem::path& file) {
  std::set<std::string> keys;
  std::ifstream in(file);
  for (std::string line; std::getline(in, line);) {
    const auto at = line.find(" = ");
    if (at == std::string::npos) continue;
    std::string key = line.substr(0, at);
    for (size_t p; (p = key.find("\\s")) != std::string::npos;) key.replace(p, 2, " ");
    keys.insert(key);
  }
  return keys;
}

static void Translations(const std::filesystem::path& lang) {
  const std::vector<std::string> english = {
      net_share::kBadName, net_share::kBadServer, net_share::kBadShare, net_share::kBadFolder,
      net_share::kBadAccount, net_share_web::kNameTaken, net_share_web::kTooMany, net_share_web::kBadAddress,
      net_share_web::kNotSaved, net_share_web::kNoSuchShare, "Testing the connection...",
      "Connected: %d items in the folder (%d ms)", "Not connected: %s", "user name or password refused",
      "server not reachable", "share not found", "folder not found", "timed out",
      "the network helper could not start (is the payload loader, elfldr, running?)", "connection error"};
  // Translate gives each reason through Tr (here, without language files, the English itself).
  for (size_t i = 0; i < 10; ++i) CHECK(net_share_web::Translate(english[i]) == english[i]);
  CHECK(net_share_web::Translate("not a known reason") == "not a known reason");
  int languages = 0;
  for (const char* code : {"pt-BR", "pt", "es", "es-419", "de", "fr", "it", "ja", "ko", "nl", "pl", "ru", "tr",
                           "zh-Hans", "zh-Hant"}) {
    const auto keys = Keys(lang / (std::string(code) + ".txt"));
    if (keys.empty()) continue;
    ++languages;
    for (const auto& key : english)
      if (!keys.count(key)) {
        std::printf("  %s.txt lacks \"%s\"\n", code, key.c_str());
        ++failures;
      }
  }
  CHECK(languages == 15);
}

static void Describing() {
  net_share_web::TestResult r;
  CHECK(net_share_web::Describe(r).empty());  // never tested
  r.running = true;
  CHECK(net_share_web::Describe(r) == "Testing the connection...");
  r = {};
  r.done = true;
  r.status = TXSM_OK;
  r.folder_ok = true;
  r.items = 12;
  r.milliseconds = 34;
  CHECK(net_share_web::Describe(r) == "Connected: 12 items in the folder (34 ms)");
  r.status = TXSM_EAUTH;
  r.message = "logon failure, password=hunter2";
  const std::string refused = net_share_web::Describe(r);
  CHECK(refused.find("Not connected: user name or password refused") == 0);
  CHECK(refused.find("hunter2") == std::string::npos);  // redacted
  r.status = TXSM_ENOHELPER;
  r.message.clear();
  CHECK(net_share_web::Describe(r).find("elfldr") != std::string::npos);
}

int main(int argc, char** argv) {
  std::printf("check-net-share-web (fix 252)\n");
  if (argc < 2) {
    std::printf("usage: %s <english/lang dir>\n", argv[0]);
    return 2;
  }
  Roots();
  Forms();
  PageNeverGetsPasswords();
  Translations(argv[1]);
  Describing();
  if (failures) {
    std::printf("check-net-share-web: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-net-share-web: OK\n");
  return 0;
}
