// SPDX-License-Identifier: MIT
// Fix 273b (xbox360ps5/diag_web.hpp): /api/diag on the settings page's server.
//  (a) ValidText: printable ASCII, tab, CR, LF; 16 KiB at most (413); anything else 400;
//  (b) ScopeFile: "" -> diag.txt, 8 hex digits (any case) -> diag-<UPPER>.txt, else refused;
//  (c) Write on a temporary data root: the file written whole (no .tmp left), replaced, an empty
//      text deletes it ("deleted", then "absent"), a bad scope or text writes nothing;
//  (d) StatusJson after Load and SetTitle: the title, both files' text (escaped), every probe and
//      alias with its state and source, valid JSON shape (balanced, no raw control characters);
//  (e) the tree: web_settings.cpp refuses a POST /api/diag body over kMaxBody before reading it
//      (413), reads up to kMaxBody for that route and 4096 for every other, the POST needs a
//      non-empty key and the X-Key header, answers from diag_web::Write and wakes the diag thread;
//      the GET answers StatusJson.
// Runs from the assembled 1.0.2 tree's root. Skipped on a tree without fix 273b, but fails when
// SOURCES.json lists it.
#undef NDEBUG
#include <ctime>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/diag_web.hpp")
#include "xbox360ps5/diag_web.hpp"
#define HAVE_FIX273B 1
#else
#define HAVE_FIX273B 0
#endif

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool InOrder(const std::string& text, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) return false;
    at = next + p.size();
  }
  return true;
}

#if HAVE_FIX273B
namespace diag = xbox360ps5::diag;
namespace web = xbox360ps5::diag_web;
namespace fs = std::filesystem;

std::vector<std::string> logged;
void Sink(const char* line) { logged.push_back(line); }

void CheckText() {
  Expect(web::ValidText("") == web::Check::kOk, "(a) empty text is valid (it deletes)");
  Expect(web::ValidText("fence-wait spin\r\n[4D53085B]\tgpu-api on # c\n") == web::Check::kOk,
         "(a) printable ASCII, tab, CR and LF");
  Expect(web::ValidText(std::string(web::kMaxText, 'a')) == web::Check::kOk, "(a) exactly 16 KiB passes");
  Expect(web::ValidText(std::string(web::kMaxText + 1, 'a')) == web::Check::kTooLong, "(a) 16 KiB + 1 is too long");
  Expect(web::ValidText(std::string("a\0b", 3)) == web::Check::kBadCharacter, "(a) a NUL is refused");
  Expect(web::ValidText("caf\xC3\xA9") == web::Check::kBadCharacter, "(a) non-ASCII bytes are refused");
  Expect(web::ValidText("\x7F") == web::Check::kBadCharacter, "(a) DEL is refused");
  Expect(web::kMaxBody == 3 * web::kMaxText && web::kMaxText == diag::kMaxFile,
         "(a) the body cap is the file cap URL-encoded (3x)");
  std::string name;
  Expect(web::ScopeFile("", &name) && name == "diag.txt", "(b) empty scope: diag.txt");
  Expect(web::ScopeFile("4d53085b", &name) && name == "diag-4D53085B.txt", "(b) lowercase hex: uppercase file");
  Expect(!web::ScopeFile("4D53085", &name) && !web::ScopeFile("4D53085BX", &name) &&
             !web::ScopeFile("../diag", &name) && !web::ScopeFile("4D53085G", &name),
         "(b) anything but 8 hex digits is refused");
  Expect(web::Json("a\"b\\c\nd\re\tf\x01") == "\"a\\\"b\\\\c\\nd\\re\\tf\\u0001\"", "(d) JSON escapes: " +
                                                                                      web::Json("a\"b\\c\nd\re\tf\x01"));
}

void CheckWrite(const fs::path& root) {
  std::string file, what;
  const std::string r = root.string();
  Expect(web::Write(r, "", "gpu-api on\n", &file, &what) == 200 && what == "written" && file == "diag.txt",
         "(c) diag.txt written");
  Expect(ReadText((root / "diag.txt").string()) == "gpu-api on\n", "(c) the file holds the text exactly");
  Expect(!fs::exists(root / "diag.txt.tmp"), "(c) no .tmp left after the rename");
#if !defined(_WIN32)  // rename() replaces the file on POSIX (and the console), not on Windows
  Expect(web::Write(r, "", "thread-census on\r\n", &file, &what) == 200 &&
             ReadText((root / "diag.txt").string()) == "thread-census on\r\n",
         "(c) a second write replaces the file");
#endif
  Expect(web::Write(r, "4d53085b", "fence-wait spin\n", &file, &what) == 200 && file == "diag-4D53085B.txt" &&
             ReadText((root / "diag-4D53085B.txt").string()) == "fence-wait spin\n",
         "(c) the title's own file");
  Expect(web::Write(r, "", "", &file, &what) == 200 && what == "deleted" && !fs::exists(root / "diag.txt"),
         "(c) an empty text deletes the file");
  Expect(web::Write(r, "", "", &file, &what) == 200 && what == "absent", "(c) deleting it again: absent");
  Expect(web::Write(r, "nothex!!", "gpu-api on\n", &file, &what) == 400 && what == "scope",
         "(c) a bad scope is refused");
  Expect(web::Write(r, "", std::string(web::kMaxText + 1, 'a'), &file, &what) == 413 && !fs::exists(root / "diag.txt"),
         "(c) a text over 16 KiB gets 413 and nothing is written");
  Expect(web::Write(r, "", "a\x01", &file, &what) == 400 && !fs::exists(root / "diag.txt"),
         "(c) a control character gets 400 and nothing is written");
  Expect(web::Write((root / "missing-dir").string(), "", "x\n", &file, &what) == 500 && what == "not written",
         "(c) an unwritable root gets 500");
}

int Depth(const std::string& json) {
  int depth = 0, worst = 0;
  bool in_string = false;
  for (size_t i = 0; i < json.size(); ++i) {
    const char c = json[i];
    if (in_string) {
      if (c == '\\') ++i;
      else if (c == '"') in_string = false;
      else if ((unsigned char)c < 0x20) return -100;
      continue;
    }
    if (c == '"') in_string = true;
    else if (c == '{' || c == '[') worst = std::max(worst, ++depth);
    else if (c == '}' || c == ']') --depth;
  }
  return in_string ? -200 : depth;
}

void CheckStatus(const fs::path& root) {
  diag::testing::Reset();
  logged.clear();
  diag::SetSink(&Sink);
  {
    std::ofstream(root / "diag.txt", std::ios::binary) << "# \"quoted\"\ngpu-api on stages\nfence-wait spin\n";
    std::ofstream(root / "diag-4D53085B.txt", std::ios::binary) << "thread-census on\n";
  }
  diag::Clock clock;
  clock.mono_ns = 1000000000ull;
  clock.wall_s = int64_t(::time(nullptr));
  diag::Load(root.string().c_str(), "", clock);
  diag::SetTitle("4d53085b");
  clock.mono_ns += 1000000000ull;
  diag::Poll(clock);
  const std::string json = web::StatusJson(clock.wall_s);
  Expect(Depth(json) == 0, "(d) the JSON is balanced and has no raw control character");
  Expect(Has(json, "\"title\":\"4D53085B\""), "(d) the running title");
  Expect(Has(json, "\"diag.txt\":{\"present\":true,\"text\":\"# \\\"quoted\\\"\\ngpu-api on stages\\nfence-wait spin\\n\"}"),
         "(d) diag.txt's text, escaped: " + json.substr(0, 400));
  Expect(Has(json, "\"diag-4D53085B.txt\":{\"present\":true,\"text\":\"thread-census on\\n\"}"),
         "(d) the title's file");
  Expect(InOrder(json, {"{\"name\":\"gpu-api\"", "\"kind\":\"measure\"", "\"on\":true", "\"words\":\"stages\"",
                        "\"from\":\"diag.txt line 2\""}),
         "(d) gpu-api on with its word and source");
  Expect(InOrder(json, {"{\"name\":\"thread-census\"", "\"on\":true", "\"from\":\"diag-4D53085B.txt line 1\""}),
         "(d) thread-census on from the title's file");
  Expect(InOrder(json, {"{\"name\":\"measure\"", "\"kind\":\"intrusive\"", "\"on\":false"}),
         "(d) measure listed, off");
  Expect(InOrder(json, {"{\"name\":\"fence-wait\"", "\"diag\":true", "\"text\":\"spin\"", "\"from\":\"diag.txt line 3\""}),
         "(d) the fence-wait alias with its text and source");
  Expect(InOrder(json, {"{\"name\":\"vfs-delete\"", "\"diag\":false"}), "(d) an alias without a diag line");
  for (size_t i = 0; i < size_t(diag::Id::kCount); ++i)
    Expect(Has(json, std::string("{\"name\":\"") + diag::kProbes[i].name + "\""),
           std::string("(d) probe listed: ") + diag::kProbes[i].name);
  std::error_code e;
  fs::remove(root / "diag-4D53085B.txt", e);
  diag::Stop();
}
#endif

void CheckTree() {
  const std::string w = ReadText("platform/ps5/web_settings.cpp");
  Expect(Has(w, "#include \"xbox360ps5/diag_web.hpp\""), "(e) web_settings.cpp includes diag_web.hpp");
  Expect(InOrder(w, {"const bool diag_post = !request.compare(0, 15, \"POST /api/diag \") || !request.compare(0, 15, \"POST /api/diag?\");",
                     "if (diag_post && declared_body > (long long)diag_web::kMaxBody) {",
                     "\"413 Payload Too Large\"", "return;",
                     "diag_post ? diag_web::kMaxBody : 4096",
                     "while (request.size() < head_end + 4 + wanted_body) {"}),
         "(e) a POST /api/diag body over kMaxBody gets 413 before it is read; 4096 for other routes");
  Expect(InOrder(w, {"web_key::Accept(given, key, official_key, method, target, loopback)",
                     "} else if (target == \"/api/diag\" && method == \"GET\") {",
                     "diag_web::StatusJson()",
                     "} else if (target == \"/api/diag\" && method == \"POST\") {",
                     "if (key.empty() || Header(request, \"X-Key\").empty()) {", "\"403 Forbidden\"", "return;",
                     "diag_web::Write(XBOX360PS5_DATA_ROOT, Unescaped(Parameter(body, \"scope\")),",
                     "Unescaped(Parameter(body, \"text\"))", "diag::Wake();"}),
         "(e) /api/diag after the key check; the POST only with a non-empty key in X-Key; it wakes the diag thread");
}

}  // namespace

int main() {
#if HAVE_FIX273B
  const fs::path root = fs::temp_directory_path() / ("check-diag-web-" + std::to_string(::time(nullptr)));
  std::error_code e;
  fs::remove_all(root, e);
  fs::create_directories(root);
  CheckText();
  CheckWrite(root);
  CheckStatus(root);
  fs::remove_all(root, e);
  if (!ReadText("platform/ps5/web_settings.cpp").empty()) CheckTree();
#else
  if (ReadText("SOURCES.json").find("273b-diag-web-census") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273b, but xbox360ps5/diag_web.hpp is missing\n");
    return 1;
  }
  std::printf("check-diag-web: skipped (fix 273b left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-web: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-web: all checks passed\n");
  return 0;
}
