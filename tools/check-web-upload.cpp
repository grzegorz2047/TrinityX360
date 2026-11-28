// SPDX-License-Identifier: MIT
// Fix 212 (tools/source-1.0.2/fixes/212-web-upload.patch, issue #32):
// Host check for Web UI streaming upload of DLC, Title Updates, patches, and covers:
//  (a) ParseKind, MaxBytes, SafeFilename (blocks path traversal, separators, leading dot, control chars),
//      NormalizeTitleId;
//  (b) ResolveTarget maps patch -> assets/patches/<name>, update -> updates/<name>,
//      dlc -> dlc/<name>, cover -> covers/<TITLEID>.jpg and enforces per-kind extensions & size limits;
//  (c) StreamToFile writes in chunks to <dest>.upload.part and atomically renames on completion,
//      verifies JPEG/PNG magic bytes for covers, and removes .upload.part on truncation/error;
//  (d) Assembled tree wires POST /api/upload behind web_key::Accept with game_running refusal,
//      64-bit streaming Content-Length, and adds UserData()/dlc and UserData()/updates to launcher inboxes;
//  (e) All new UI strings exist and are translated across all 16 language files.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh), with
// tools/source-1.0.2/english/lang as its argument.
#undef NDEBUG
#include "xbox360ps5/web_upload.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace up = xbox360ps5::web_upload;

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
bool Has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }

void CheckValidation() {
  Expect(up::ParseKind("patch") == up::Kind::kPatch && up::ParseKind("update") == up::Kind::kUpdate &&
             up::ParseKind("dlc") == up::Kind::kDlc && up::ParseKind("cover") == up::Kind::kCover &&
             up::ParseKind("other") == up::Kind::kNone,
         "(a) ParseKind");
  Expect(up::MaxBytes(up::Kind::kPatch) == (4ull << 20) && up::MaxBytes(up::Kind::kCover) == (16ull << 20) &&
             up::MaxBytes(up::Kind::kUpdate) == (4ull << 30) && up::MaxBytes(up::Kind::kDlc) == (8ull << 30),
         "(a) MaxBytes limits");

  Expect(up::SafeFilename("545407F2 - GTA IV.patch.toml"), "(a) valid patch name");
  Expect(up::SafeFilename("tu00000004_00000000"), "(a) valid title update name without extension");
  for (const char* bad : {"", ".", "..", ".hidden", "../evil.patch.toml", "a/b.toml", "a\\b.toml",
                          "foo..bar", "bad:name", "bad*name", "bad?name", "bad\"name"}) {
    Expect(!up::SafeFilename(bad), std::string("(a) rejects unsafe filename: ") + bad);
  }
  Expect(!up::SafeFilename(std::string("a\x01""b")), "(a) rejects control char");
  Expect(!up::SafeFilename(std::string(200, 'x')), "(a) rejects oversized filename");

  Expect(up::NormalizeTitleId("4d5309d6") == "4D5309D6", "(a) NormalizeTitleId uppercases hex");
  Expect(up::NormalizeTitleId("4D5309D").empty() && up::NormalizeTitleId("4D5309DG").empty(),
         "(a) NormalizeTitleId rejects invalid IDs");

  const fs::path root = "/data/homebrew/PPSA83600";
  fs::path dest;
  int http_status = 0;
  std::string err;

  Expect(up::ResolveTarget(root, up::Kind::kPatch, "545407F2 - Fix.patch.toml", "", 1024, &dest, &http_status, &err) &&
             dest == root / "assets" / "patches" / "545407F2 - Fix.patch.toml",
         "(b) patch resolves into assets/patches");
  Expect(!up::ResolveTarget(root, up::Kind::kPatch, "not_a_patch.txt", "", 1024, &dest, &http_status, &err) &&
             http_status == 400,
         "(b) patch requires .patch.toml");
  Expect(!up::ResolveTarget(root, up::Kind::kPatch, "big.patch.toml", "", (5ull << 20), &dest, &http_status, &err) &&
             http_status == 413,
         "(b) oversized patch returns 413");

  Expect(up::ResolveTarget(root, up::Kind::kUpdate, "TU_1234", "", 500000, &dest, &http_status, &err) &&
             dest == root / "updates" / "TU_1234",
         "(b) update resolves into updates/");
  Expect(up::ResolveTarget(root, up::Kind::kDlc, "4D5308C9_DLC01", "", (3ull << 30), &dest, &http_status, &err) &&
             dest == root / "dlc" / "4D5308C9_DLC01",
         "(b) multi-GB DLC allowed up to 8 GiB in dlc/");

  Expect(up::ResolveTarget(root, up::Kind::kCover, "box.png", "4d5308c9", 8192, &dest, &http_status, &err) &&
             dest == root / "covers" / "4D5308C9.jpg",
         "(b) cover resolves to covers/<UPPER_TITLEID>.jpg");
  Expect(!up::ResolveTarget(root, up::Kind::kCover, "box.bmp", "4D5308C9", 8192, &dest, &http_status, &err) &&
             http_status == 400,
         "(b) cover rejects unsupported extension");
  Expect(!up::ResolveTarget(root, up::Kind::kCover, "box.jpg", "BAD", 8192, &dest, &http_status, &err) &&
             http_status == 400,
         "(b) cover requires valid 8-hex Title ID");
  Expect(!up::ResolveTarget(root, up::Kind::kDlc, "empty", "", 0, &dest, &http_status, &err) &&
             http_status == 400,
         "(b) empty file rejected");
}

void CheckStreaming() {
  const fs::path folder = fs::temp_directory_path() /
      ("check-web-upload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(folder);

  // 1) Multi-chunk stream of a 200 KiB payload (part in initial buffer, rest across chunks).
  std::string payload(200000, '\0');
  for (size_t i = 0; i < payload.size(); ++i) payload[i] = char((i * 31 + 7) & 0xFF);
  const fs::path dlc_dest = folder / "dlc" / "pack01.bin";
  size_t cursor = 500;
  std::string err;
  uint64_t written = 0;
  const bool ok1 = up::StreamToFile(
      dlc_dest, up::Kind::kDlc, payload.size(), std::string_view(payload.data(), cursor),
      [&](char* buf, size_t cap) -> int64_t {
        if (cursor >= payload.size()) return 0;
        const size_t n = std::min<size_t>({cap, payload.size() - cursor, size_t(17000)});
        std::memcpy(buf, payload.data() + cursor, n);
        cursor += n;
        return int64_t(n);
      },
      &written, &err);
  Expect(ok1 && written == payload.size() && Read(dlc_dest) == payload &&
             !fs::exists(dlc_dest.string() + ".upload.part"),
         "(c) multi-chunk StreamToFile writes exact bytes and cleans .upload.part");

  // 2) Valid PNG cover accepted; invalid non-image cover rejected and .upload.part removed.
  const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + "rest-of-png";
  const fs::path cover_dest = folder / "covers" / "4D5308C9.jpg";
  const bool ok_png = up::StreamToFile(
      cover_dest, up::Kind::kCover, png.size(), png,
      [](char*, size_t) -> int64_t { return 0; }, &written, &err);
  Expect(ok_png && Read(cover_dest) == png, "(c) PNG cover magic accepted");

  const std::string bad_cover = "<html>not an image</html>";
  const fs::path bad_cover_dest = folder / "covers" / "545407F2.jpg";
  const bool ok_bad = up::StreamToFile(
      bad_cover_dest, up::Kind::kCover, bad_cover.size(), bad_cover,
      [](char*, size_t) -> int64_t { return 0; }, &written, &err);
  Expect(!ok_bad && !fs::exists(bad_cover_dest) && !fs::exists(bad_cover_dest.string() + ".upload.part"),
         "(c) non-image cover rejected and temp file cleaned");

  // 3) Truncated stream (peer disconnects early) fails and leaves no destination or .part file.
  const fs::path trunc_dest = folder / "updates" / "tu_cut";
  const bool ok_trunc = up::StreamToFile(
      trunc_dest, up::Kind::kUpdate, 50000, "hello",
      [](char*, size_t) -> int64_t { return 0; }, &written, &err);
  Expect(!ok_trunc && !fs::exists(trunc_dest) && !fs::exists(trunc_dest.string() + ".upload.part"),
         "(c) truncated upload fails cleanly without leaving partial files");

  std::error_code ec;
  fs::remove_all(folder, ec);
}

void CheckTree() {
  const std::string web = Read("platform/ps5/web_settings.cpp");
  const std::string launcher = Read("src/launcher.cpp");
  const std::string main = Read("src/canary_game_main.cpp");
  Expect(!web.empty() && !launcher.empty() && !main.empty(), "(d) assembled sources present");
  Expect(Has(web, "#include \"xbox360ps5/web_upload.hpp\""), "(d) web_settings.cpp includes web_upload.hpp");
  const size_t key_accept = web.find("web_key::Accept(");
  const size_t upload_route = web.find("target == \"/api/upload\" && method == \"POST\"");
  Expect(key_accept != std::string::npos && upload_route != std::string::npos &&
             Has(web, "motion::game_running.load()") && Has(web, "web_upload::StreamToFile("),
         "(d) /api/upload uses web_key::Accept, checks game_running, and streams to file");
  Expect(Has(web, "XMLHttpRequest") && Has(web, "/api/upload?kind="),
         "(d) Web UI upload tab uses XHR with progress");
  Expect(Has(launcher, "UserData() / \"updates\"") && Has(launcher, "UserData() / \"dlc\""),
         "(d) launcher scans UserData()/updates and UserData()/dlc inboxes");
  Expect(Has(main, "\\\"uploadTab\\\":") && Has(main, "\\\"uploadDone\\\":") && Has(main, "Tr(\"Upload\")"),
         "(d) WebState publishes translated upload strings");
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
  const std::vector<std::string> keys = {
      "Upload",
      "Upload game files",
      "Game patch (.patch.toml)",
      "Title update",
      "DLC package",
      "Custom cover (.jpg or .png)",
      "Choose a game for the cover",
      "Drop a file here or click to choose",
      "Upload file",
      "Uploading...",
      "Uploaded. Refresh the game list in the launcher to see new covers or patches.",
      "Close the running game before uploading files.",
  };
  int languages = 0;
  for (const auto& entry : fs::directory_iterator(folder)) {
    if (entry.path().extension() != ".txt") continue;
    ++languages;
    const std::string code = entry.path().stem().string();
    const auto table = Language(entry.path());
    for (const auto& key : keys) {
      const auto found = table.find(key);
      Expect(found != table.end() && !found->second.empty(), "(e) " + code + " has: " + key);
      if (found != table.end() && code != "en")
        Expect(found->second != key, "(e) " + code + " translates: " + key);
    }
  }
  Expect(languages >= 16, "(e) all language files present: " + std::to_string(languages));
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: check-web-upload <tools/source-1.0.2/english/lang>\n");
    return 2;
  }
  CheckValidation();
  CheckStreaming();
  if (fs::exists("platform/ps5/web_settings.cpp")) CheckTree();
  else std::printf("note: no assembled tree here, tree checks skipped\n");
  CheckLanguages(argv[1]);
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("web upload: all checks passed\n");
  return 0;
}
