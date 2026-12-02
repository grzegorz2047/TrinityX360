// SPDX-License-Identifier: MIT
// Fix 228 (tools/source-1.0.2/fixes/228-web-boot-log.patch): host check of boot.log on the web
// settings page (include/xbox360ps5/web_boot_log.hpp, platform/ps5/web_settings.cpp):
//  (a) the route's whitelist: GET "/boot.log" only; no other path, no file name, no traversal
//      ("/boot.log/..", "/logs/boot.log", "//boot.log", "/BOOT.LOG", a NUL, POST, HEAD);
//  (b) auth: the page's key (web_key::Accept: X-Key, else ?k=) and never with an empty own key;
//      the official app's key from this console is not let in for /boot.log;
//  (c) the file is the bug report's: /app0/logs/boot.log, else <internal storage>/boot.log; the
//      first regular file of the candidates (a folder named boot.log does not count);
//  (d) streaming on fake files: the head (200, text/plain; charset=utf-8, inline with the file
//      name, an exact Content-Length, no-store, nosniff, no-referrer), pieces of at most the
//      chunk size, the body byte for byte; a file over the tail limit sent from a whole line of
//      its newest part after one banner line; a file that grows while sent gives only the bytes
//      it had (Content-Length stays exact); a send that fails stops at once; a missing file
//      sends nothing (404 in the tree); an empty file; a cut with no newline in the first piece;
//  (e) the log line (found, not found, the newest part, cut short) and the once-per-process latch;
//  (f) the assembled tree: the include, the route after web_key::Accept and before the other
//      routes that take a name, refused in the empty-key window, SendBootLog's candidates, limit,
//      pieces, 404 and one XELOGW, no request parameter read for it, /api/logs' bootLog size, the
//      page's link with the key in the Logs tab, WebState's translated label, the same boot.log
//      paths as the bug report and crash_report.cpp, the same 4 MiB as bug_report::kBootLogTail;
//  (g) with the language folder: the label in all 16 files, translated outside English, Polish
//      "Dziennik startu (boot.log)".
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh), with
// tools/source-1.0.2/english/lang as its argument.
// A tree without fix 228 (assemble.py --skip-fix 228) has no web_boot_log.hpp: nothing to check,
// unless its SOURCES.json lists fix 228 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/web_boot_log.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/228-web-boot-log.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 228 as applied, but the tree has no xbox360ps5/web_boot_log.hpp\n");
    return 1;
  }
  std::printf("skip check-web-boot-log (fix 228 left out of this tree)\n");
  return 0;
}
#else
#include "xbox360ps5/web_boot_log.hpp"
#include "xbox360ps5/web_key.hpp"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace bl = xbox360ps5::web_boot_log;

int failures = 0;
void Expect(bool cond, const std::string& what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}
std::string Read(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream t;
  t << f.rdbuf();
  return t.str();
}
void Write(const fs::path& p, const std::string& data, bool append = false) {
  fs::create_directories(p.parent_path());
  std::ofstream f(p, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
  f.write(data.data(), std::streamsize(data.size()));
}
bool Has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }
std::string Unix(std::string s) {
  std::string out;
  for (char c : s) if (c != '\r') out += c;
  return out;
}

void CheckRoute() {
  Expect(bl::IsRoute("GET", "/boot.log"), "(a) GET /boot.log is the route");
  for (const char* target : {"/boot.log/", "/boot.log/..", "/boot.log/../web-settings.key", "/logs/boot.log", "//boot.log",
                             "/BOOT.LOG", "/boot.log.txt", "/boot.lo", "boot.log", "/", "", "/..%2Fboot.log",
                             "/download0/xbox360ps5/boot.log", "/app0/logs/boot.log"})
    Expect(!bl::IsRoute("GET", target), std::string("(a) not the route: \"") + target + "\"");
  Expect(!bl::IsRoute("GET", std::string("/boot.log\0x", 11)), "(a) not the route with a NUL");
  for (const char* method : {"POST", "HEAD", "PUT", "DELETE", "get", ""})
    Expect(!bl::IsRoute(method, "/boot.log"), std::string("(a) only GET, not ") + method);
}

void CheckAuth() {
  namespace wk = xbox360ps5::web_key;
  const std::string own = "6e1456", official = "abcdef";
  const auto allowed = [&](const std::string& given, const std::string& key, bool loopback) {
    return bl::Allowed(wk::Accept(given, key, official, "GET", "/boot.log", loopback), key);
  };
  Expect(allowed(own, own, false), "(b) the page's key lets it in");
  Expect(allowed(own, own, true), "(b) the page's key from this console too");
  Expect(!allowed("", own, false), "(b) no key: refused");
  Expect(!allowed("123456", own, false), "(b) a wrong key: refused");
  Expect(!allowed(official, own, true), "(b) the official app's key, even from this console: refused");
  Expect(!allowed("", "", false), "(b) the startup's empty-key window: refused");
  Expect(!bl::Allowed(true, ""), "(b) Allowed refuses an empty own key");
  Expect(bl::Allowed(true, own) && !bl::Allowed(false, own), "(b) Allowed follows web_key::Accept");
}

void CheckFind(const fs::path& root) {
  const auto c = bl::Candidates("/download0/xbox360ps5");
  Expect(c.size() == 2 && c[0] == fs::path("/app0/logs/boot.log") && c[1] == fs::path("/download0/xbox360ps5/boot.log"),
         "(c) candidates: /app0/logs/boot.log, then /download0/xbox360ps5/boot.log");
  const fs::path a = root / "app0" / "boot.log", b = root / "storage" / "boot.log";
  Expect(bl::Find({a, b}).empty(), "(c) neither file: nothing found");
  Write(b, "storage\n");
  Expect(bl::Find({a, b}) == b, "(c) only the internal storage's: that one");
  Write(a, "app0\n");
  Expect(bl::Find({a, b}) == a, "(c) both: /app0's first, as the bug report");
  fs::remove(a);
  fs::create_directories(a);
  Expect(bl::Find({a, b}) == b, "(c) a folder named boot.log is not the file");
}

struct Capture {
  std::vector<std::string> pieces;
  std::string head, body;
  size_t fail_at = size_t(-1);  // the send number that fails
  std::function<void(size_t)> on_send;
  bool operator()(const std::string& piece) {
    const size_t n = pieces.size();
    if (on_send) on_send(n);
    if (n == fail_at) return false;
    pieces.push_back(piece);
    if (n == 0) head = piece;
    else body += piece;
    return true;
  }
};
uintmax_t ContentLength(const std::string& head) {
  const size_t at = head.find("Content-Length: ");
  return at == std::string::npos ? uintmax_t(-1) : std::stoull(head.substr(at + 16));
}
std::string Lines(size_t count) {
  std::string text;
  for (size_t n = 0; n < count; ++n) text += "BOOT stage line " + std::to_string(n) + " of the boot log\n";
  return text;
}

void CheckStream(const fs::path& root) {
  // Small file: whole, in pieces of at most the chunk size.
  const fs::path small = root / "small" / "boot.log";
  const std::string small_text = Lines(5);
  Write(small, small_text);
  Capture cap;
  auto r = bl::Stream(small, 1000, 16, std::ref(cap));
  Expect(r.opened && r.complete && !r.cut && r.size == small_text.size() && r.sent == small_text.size(),
         "(d) a small file: opened, whole, complete");
  Expect(cap.body == small_text, "(d) a small file: the body byte for byte");
  Expect(ContentLength(cap.head) == small_text.size(), "(d) Content-Length is the file's size");
  bool pieces_ok = cap.pieces.size() > 2;
  for (size_t n = 1; n < cap.pieces.size(); ++n) pieces_ok = pieces_ok && cap.pieces[n].size() <= 16 && !cap.pieces[n].empty();
  Expect(pieces_ok, "(d) the body in pieces of at most the chunk size");
  Expect(r.pieces == cap.pieces.size() - 1, "(d) Result counts the pieces");
  const std::string& h = cap.head;
  Expect(!h.compare(0, 17, "HTTP/1.1 200 OK\r\n") && Has(h, "Content-Type: text/plain; charset=utf-8\r\n") &&
             Has(h, "Content-Disposition: inline; filename=\"boot.log\"\r\n") && Has(h, "Cache-Control: no-store\r\n") &&
             Has(h, "X-Content-Type-Options: nosniff\r\n") && Has(h, "Referrer-Policy: no-referrer\r\n") &&
             Has(h, "Connection: close\r\n") && h.size() > 4 && !h.compare(h.size() - 4, 4, "\r\n\r\n"),
         "(d) the head: 200, text/plain utf-8, inline boot.log, no-store, nosniff, no-referrer, close");

  // Over the limit: the newest part from a whole line, after the banner.
  const fs::path big = root / "big" / "boot.log";
  const std::string big_text = Lines(400);
  Write(big, big_text);
  Capture cap2;
  const uintmax_t tail = 1000;
  r = bl::Stream(big, tail, 64, std::ref(cap2));
  const size_t start = big_text.size() - tail;
  const size_t line = big_text.find('\n', start) + 1;
  const std::string expected_body = big_text.substr(line);
  const std::string banner = bl::CutBanner(line, big_text.size());
  Expect(r.opened && r.cut && r.complete && r.size == big_text.size() && r.sent == expected_body.size(),
         "(d) a big file: cut, complete, the newest part sent");
  Expect(cap2.pieces.size() > 2 && cap2.pieces[1] == banner, "(d) the banner comes first");
  Expect(cap2.body == banner + expected_body, "(d) then the file from the first whole line of its newest part");
  Expect(ContentLength(cap2.head) == banner.size() + expected_body.size(), "(d) Content-Length counts the banner and the part");
  Expect(expected_body.size() <= tail && expected_body.compare(0, 16, "BOOT stage line ") == 0,
         "(d) no more than the limit, starting on a line");
  Expect(Has(banner, "fix 228") && banner.back() == '\n' && Has(banner, " KiB"), "(d) the banner is one line");
  bool big_pieces = true;
  for (size_t n = 2; n < cap2.pieces.size(); ++n) big_pieces = big_pieces && cap2.pieces[n].size() <= 64;
  Expect(big_pieces, "(d) a big file in pieces of at most the chunk size");
  Expect(bl::kTailBytes == (4u << 20) && bl::kChunkBytes == (64u << 10), "(d) the limits: the newest 4 MiB, 64 KiB pieces");

  // A cut where the first piece has no newline: sent from the cut itself.
  const fs::path flat = root / "flat" / "boot.log";
  const std::string flat_text(3000, 'x');
  Write(flat, flat_text);
  Capture cap3;
  r = bl::Stream(flat, 1000, 64, std::ref(cap3));
  Expect(r.cut && r.complete && r.sent == 1000 && cap3.body == bl::CutBanner(2000, 3000) + flat_text.substr(2000),
         "(d) no newline in the first piece: the newest 1000 bytes as they are");

  // A file that grows while it is sent: only what it had (the app keeps appending to it).
  const fs::path grow = root / "grow" / "boot.log";
  Write(grow, small_text);
  Capture cap4;
  cap4.on_send = [&](size_t n) {
    if (n == 1) Write(grow, "BOOT appended while serving\n", true);
  };
  r = bl::Stream(grow, 1000, 16, std::ref(cap4));
  Expect(r.complete && cap4.body == small_text && ContentLength(cap4.head) == small_text.size(),
         "(d) a file that grows while sent: the bytes it had, Content-Length exact");

  // A send that fails: stops at once.
  Capture cap5;
  cap5.fail_at = 2;
  r = bl::Stream(small, 1000, 16, std::ref(cap5));
  Expect(r.opened && !r.complete && cap5.pieces.size() == 2 && r.sent == 16, "(d) a failed send stops the stream");
  Capture cap6;
  cap6.fail_at = 0;
  r = bl::Stream(small, 1000, 16, std::ref(cap6));
  Expect(r.opened && !r.complete && cap6.pieces.empty() && r.sent == 0, "(d) a failed head sends nothing more");

  // Missing and empty files.
  Capture cap7;
  r = bl::Stream(root / "missing" / "boot.log", 1000, 16, std::ref(cap7));
  Expect(!r.opened && !r.complete && cap7.pieces.empty(), "(d) a missing file: nothing sent (the tree answers 404)");
  const fs::path empty = root / "empty" / "boot.log";
  Write(empty, "");
  Capture cap8;
  r = bl::Stream(empty, 1000, 16, std::ref(cap8));
  Expect(r.opened && r.complete && cap8.pieces.size() == 1 && ContentLength(cap8.head) == 0, "(d) an empty file: the head only");
  Expect(std::string(bl::kMissingText) == "boot.log not found\n", "(d) the 404 text");
}

void CheckLine() {
  bl::Result r;
  Expect(bl::Line({}, r) == "Web settings: boot.log asked for (fix 228): not found, answered 404", "(e) the not-found line");
  r.opened = r.complete = true;
  r.size = 3u << 20;
  r.sent = 3u << 20;
  Expect(bl::Line("/download0/xbox360ps5/boot.log", r) ==
             "Web settings: boot.log served (fix 228): /download0/xbox360ps5/boot.log, 3072 of 3072 KiB",
         "(e) the served line");
  r.cut = true;
  r.complete = false;
  r.size = 6u << 20;
  r.sent = 1u << 20;
  Expect(bl::Line("/app0/logs/boot.log", r) ==
             "Web settings: boot.log served (fix 228): /app0/logs/boot.log, 1024 of 6144 KiB (the newest part), cut short",
         "(e) the newest part, cut short");
  std::atomic<bool> latch{false};
  Expect(bl::First(latch) && !bl::First(latch) && !bl::First(latch), "(e) one line per process");
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) return {};
  const size_t b = text.find(to, a + from.size());
  return text.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

void CheckTree() {
  const std::string web = Unix(Read("platform/ps5/web_settings.cpp"));
  const std::string main = Unix(Read("src/canary_game_main.cpp"));
  const std::string crash = Unix(Read("platform/ps5/crash_report.cpp"));
  const std::string report = Unix(Read("include/xbox360ps5/bug_report.hpp"));
  Expect(Has(web, "#include \"xbox360ps5/web_boot_log.hpp\"") && Has(web, "#include \"xenia/base/logging.h\""),
         "(f) web_settings.cpp includes web_boot_log.hpp and the log");
  const size_t accept = web.find("if (!web_key::Accept(given, key, official_key, method, target, loopback)) {");
  const size_t route = web.find("if (web_boot_log::IsRoute(method, target)) {");
  const size_t logs_route = web.find("} else if (!target.compare(0, 6, \"/logs/\") && method == \"GET\") {");
  const size_t api_state = web.find("} else if (target == \"/api/state\" && method == \"GET\") {");
  Expect(accept != std::string::npos && route != std::string::npos && accept < route,
         "(f) the route comes after web_key::Accept (the key: X-Key, else ?k=)");
  Expect(route != std::string::npos && logs_route != std::string::npos && api_state != std::string::npos &&
             route < api_state && route < logs_route,
         "(f) the route comes before the other routes");
  const std::string branch = Between(web, "if (web_boot_log::IsRoute(method, target)) {", "SendBootLog(client);");
  Expect(Has(branch, "if (!web_boot_log::Allowed(true, key)) {") && Has(branch, "403 Forbidden"),
         "(f) refused in the empty-key window");
  const std::string send = Between(web, "void SendBootLog(int client) {", "\n}\n");
  Expect(Has(send, "bl::Find(bl::Candidates(user_storage::kInternalRoot))"), "(f) SendBootLog: the bug report's files");
  Expect(Has(send, "bl::Stream(file, bl::kTailBytes, bl::kChunkBytes,") && Has(send, "SendAll(client, piece)"),
         "(f) SendBootLog: streamed in pieces from the newest 4 MiB");
  Expect(Has(send, "if (!result.opened) Send(client, \"404 Not Found\", \"text/plain; charset=utf-8\", bl::kMissingText);"),
         "(f) SendBootLog: 404 with a short text");
  Expect(Has(send, "if (bl::First(boot_log_logged)) XELOGW(\"{}\", bl::Line(file, result));"), "(f) SendBootLog: one log line");
  Expect(!Has(send, "Parameter(") && !Has(send, "query") && !Has(send, "target") && !Has(send, "Unescaped("),
         "(f) SendBootLog reads nothing of the request (no path parameter)");
  Expect(!Has(send, "istreambuf_iterator"), "(f) SendBootLog never reads the whole file");
  Expect(Has(web, "json += \",\\\"bootLog\\\":{\\\"size\\\":\" + std::to_string(boot_size) + \"}\";"),
         "(f) /api/logs gives boot.log's size");
  Expect(Has(web, "const boot=r.bootLog?'<a href=\"/boot.log?k='+key+'\" target=\"_blank\" rel=\"noopener\">'+esc(t.bootLog||'Boot log (boot.log)')"),
         "(f) the Logs tab links /boot.log with the key");
  Expect(Has(web, "$('list').innerHTML='<div class=\"zip\">'+report+boot+zip("), "(f) the link sits after the bug report");
  Expect(Has(main, "\",\\\"bootLog\\\":\" + JsonText(Tr(\"Boot log (boot.log)\")) +  // fix 228"),
         "(f) WebState publishes the translated label");
  Expect(Has(main, "report::Files(bug_report_state, {\"/app0/logs/boot.log\", storage / \"boot.log\"})") &&
             Has(main, "const std::filesystem::path storage = xbox360ps5::user_storage::kInternalRoot;"),
         "(f) the same files as the bug report, in its order");
  Expect(Has(main, "InstallCrashReport(boot_log_error ? \"/download0/xbox360ps5/boot.log\" : \"/app0/logs/boot.log\")") &&
             Has(crash, "\"/download0/xbox360ps5/boot.log\""),
         "(f) the files crash_report.cpp writes");
  Expect(Has(report, "inline constexpr size_t kBootLogTail = 4u << 20;"), "(f) the bug report's tail is 4 MiB too");
}

std::map<std::string, std::string> Language(const fs::path& file) {
  std::map<std::string, std::string> table;
  std::istringstream lines(Read(file));
  const auto unescape = [](std::string text) {
    std::string out;
    for (size_t n = 0; n < text.size(); ++n) {
      if (text[n] == '\\' && n + 1 < text.size() && text[n + 1] == 's') { out += ' '; ++n; }
      else out += text[n];
    }
    return out;
  };
  for (std::string line; std::getline(lines, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const size_t eq = line.find(" = ");
    if (eq != std::string::npos) table[unescape(line.substr(0, eq))] = unescape(line.substr(eq + 3));
  }
  return table;
}

void CheckLanguages(const fs::path& folder) {
  const std::string key = "Boot log (boot.log)";
  int languages = 0;
  for (const auto& entry : fs::directory_iterator(folder)) {
    if (entry.path().extension() != ".txt") continue;
    ++languages;
    const std::string code = entry.path().stem().string();
    const auto table = Language(entry.path());
    const auto found = table.find(key);
    Expect(found != table.end() && !found->second.empty(), "(g) " + code + " has: " + key);
    if (found != table.end() && code != "en") Expect(found->second != key, "(g) " + code + " translates: " + key);
    if (found != table.end()) Expect(Has(found->second, "(boot.log)"), "(g) " + code + " keeps the file's name");
  }
  Expect(languages >= 16, "(g) all language files present: " + std::to_string(languages));
  const auto pl = Language(folder / "pl.txt");
  const auto at = pl.find(key);
  Expect(at != pl.end() && at->second == "Dziennik startu (boot.log)", "(g) Polish: Dziennik startu (boot.log)");
}
}  // namespace

int main(int argc, char** argv) {
  const fs::path root = fs::temp_directory_path() / ("check-web-boot-log-" + std::to_string(std::random_device{}()));
  std::error_code error;
  fs::remove_all(root, error);
  CheckRoute();
  CheckAuth();
  CheckFind(root);
  CheckStream(root);
  CheckLine();
  if (fs::exists("platform/ps5/web_settings.cpp")) CheckTree();
  else std::printf("note: no assembled tree here, tree checks skipped\n");
  if (argc > 1) CheckLanguages(argv[1]);
  fs::remove_all(root, error);
  if (failures) {
    std::printf("check-web-boot-log: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-web-boot-log: OK\n");
  return 0;
}
#endif
