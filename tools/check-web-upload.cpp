// SPDX-License-Identifier: MIT
// Fix 212 (tools/source-1.0.2/fixes/212-web-upload.patch, issue #32):
// Host check for the web settings page's upload of game patches and covers:
//  (a) ParseKind (patch and cover only: no title updates or DLC), MaxBytes (4 MiB each),
//      SafeFilename (blocks path traversal, separators, leading dot, control chars),
//      NormalizeTitleId, ImageSize (PNG IHDR, JPEG SOF after an APP segment, garbage);
//  (b) ResolveTarget: a patch into the patch folder given (XBOX360PS5_DATA_ROOT's), a cover to
//      <covers>/<TITLE ID>.jpg, the extensions, the size limits and the error codes;
//  (c) StreamToFile: a multi-piece body (part already read with the request) written byte for
//      byte through a hidden ".<name>.upload.part" renamed into place; stale parts removed
//      first; a cover over 4096 pixels or not a picture refused; a cut-short body, a body
//      longer than Content-Length, a failed write, and a game starting mid-upload all leave
//      neither the file nor a part; EnoughSpace refuses more than the drive has;
//  (d) the assembled tree: POST /api/upload after web_key::Accept, refused in the empty-key
//      window and without the X-Key header, refused while a game runs and stopping when one
//      starts, patches under XBOX360PS5_DATA_ROOT and covers under user_storage::Root(), the
//      free-space check and the drain before a refusal, the launcher untouched (no inboxes for
//      uploads), the tabs Logs, Saved data (fix 205), Upload, Camera in that order;
//  (e) every new text exists and is translated in all 16 language files.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh), with
// tools/source-1.0.2/english/lang as its argument.
#undef NDEBUG
#include "xbox360ps5/web_upload.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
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
void Write(const fs::path& p, const std::string& data) {
  fs::create_directories(p.parent_path());
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(data.data(), std::streamsize(data.size()));
}
bool Has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }

std::string Png(uint32_t width, uint32_t height) {
  std::string png("\x89PNG\r\n\x1a\n", 8);
  png += std::string("\0\0\0\x0dIHDR", 8);
  for (uint32_t v : {width, height}) {
    for (int shift = 24; shift >= 0; shift -= 8) png += char((v >> shift) & 0xFF);
  }
  png += std::string("\x08\x06\0\0\0", 5) + "crc!rest-of-png";
  return png;
}

std::string Jpeg(uint32_t width, uint32_t height) {
  std::string jpeg("\xFF\xD8", 2);
  // An APP1 (EXIF-like) segment first, as phone pictures have.
  const std::string app(300, 'E');
  jpeg += "\xFF\xE1";
  jpeg += char((app.size() + 2) >> 8);
  jpeg += char((app.size() + 2) & 0xFF);
  jpeg += app;
  jpeg += std::string("\xFF\xC0\x00\x11\x08", 5);
  jpeg += char(height >> 8);
  jpeg += char(height & 0xFF);
  jpeg += char(width >> 8);
  jpeg += char(width & 0xFF);
  jpeg += std::string("\x03\x01\x22\x00\x02\x11\x01\x03\x11\x01", 10);
  jpeg += std::string("\xFF\xDA\x00\x02", 4) + "scan-data" + std::string("\xFF\xD9", 2);
  return jpeg;
}

void CheckValidation() {
  Expect(up::ParseKind("patch") == up::Kind::kPatch && up::ParseKind("cover") == up::Kind::kCover &&
             up::ParseKind("update") == up::Kind::kNone && up::ParseKind("dlc") == up::Kind::kNone &&
             up::ParseKind("other") == up::Kind::kNone,
         "(a) ParseKind takes patches and covers only");
  Expect(up::MaxBytes(up::Kind::kPatch) == (4ull << 20) && up::MaxBytes(up::Kind::kCover) == (4ull << 20) &&
             up::MaxBytes(up::Kind::kNone) == 0,
         "(a) MaxBytes limits");

  Expect(up::SafeFilename("545407F2 - GTA IV.patch.toml"), "(a) valid patch name");
  for (const char* bad : {"", ".", "..", ".hidden", "../evil.patch.toml", "a/b.toml", "a\\b.toml",
                          "foo..bar", "bad:name", "bad*name", "bad?name", "bad\"name"}) {
    Expect(!up::SafeFilename(bad), std::string("(a) rejects unsafe filename: ") + bad);
  }
  Expect(!up::SafeFilename(std::string("a\x01""b")), "(a) rejects control char");
  Expect(!up::SafeFilename(std::string(200, 'x')), "(a) rejects oversized filename");
  Expect(up::NormalizeTitleId("4d5309d6") == "4D5309D6", "(a) NormalizeTitleId uppercases hex");
  Expect(up::NormalizeTitleId("4D5309D").empty() && up::NormalizeTitleId("4D5309DG").empty(),
         "(a) NormalizeTitleId rejects invalid IDs");

  uint32_t w = 0, h = 0;
  Expect(up::ImageSize(Png(1200, 1600), &w, &h) && w == 1200 && h == 1600, "(a) ImageSize reads a PNG's IHDR");
  Expect(up::ImageSize(Jpeg(8000, 6000), &w, &h) && w == 8000 && h == 6000,
         "(a) ImageSize reads a JPEG's SOF after an APP1 segment");
  Expect(!up::ImageSize("<html>not an image</html>", &w, &h), "(a) ImageSize refuses text");
  Expect(!up::ImageSize(std::string("\xFF\xD8\xFF\xDA\x00\x02", 6), &w, &h),
         "(a) ImageSize refuses a JPEG without a frame header");
  Expect(!up::ImageSize(std::string("\x89PNG\r\n\x1a\n", 8), &w, &h), "(a) ImageSize refuses a cut PNG");

  const fs::path patches = "/data/homebrew/PPSA83600/assets/patches";
  const fs::path covers = "/mnt/usb0/user/covers";
  fs::path dest;
  int status = 0;
  const char* code = "";
  Expect(up::ResolveTarget(patches, covers, up::Kind::kPatch, "545407F2 - Fix.patch.toml", "", 1024, &dest,
                           &status, &code) &&
             dest == patches / "545407F2 - Fix.patch.toml",
         "(b) a patch goes into the patch folder");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kPatch, "not_a_patch.txt", "", 1024, &dest, &status, &code) &&
             status == 400 && std::string(code) == "type",
         "(b) a patch must end with .patch.toml");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kPatch, "big.patch.toml", "", (5ull << 20), &dest, &status,
                            &code) &&
             status == 413 && std::string(code) == "size",
         "(b) an oversized patch returns 413");
  Expect(up::ResolveTarget(patches, covers, up::Kind::kCover, "box.png", "4d5308c9", 8192, &dest, &status, &code) &&
             dest == covers / "4D5308C9.jpg",
         "(b) a cover goes to <covers>/<TITLE ID>.jpg");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kCover, "photo.jpg", "4D5308C9", (5ull << 20), &dest, &status,
                            &code) &&
             status == 413,
         "(b) a cover over 4 MiB returns 413");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kCover, "box.bmp", "4D5308C9", 8192, &dest, &status, &code) &&
             status == 400 && std::string(code) == "type",
         "(b) a cover rejects unsupported extensions");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kCover, "box.jpg", "BAD", 8192, &dest, &status, &code) &&
             status == 400 && std::string(code) == "title",
         "(b) a cover needs a valid 8-hex Title ID");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kNone, "TU_1234", "", 1024, &dest, &status, &code) &&
             std::string(code) == "kind",
         "(b) title updates and DLC are not taken");
  Expect(!up::ResolveTarget(patches, covers, up::Kind::kPatch, "empty.patch.toml", "", 0, &dest, &status, &code) &&
             status == 400 && std::string(code) == "empty",
         "(b) an empty file is rejected");
}

template <class Feed>
bool Stream(const fs::path& dest, up::Kind kind, uint64_t length, std::string_view initial, Feed feed,
            const char** code, uint64_t* written, int stop_after = -1) {
  int asked = 0;
  return up::StreamToFile(dest, kind, length, initial, feed,
                          [&] { return stop_after < 0 || asked++ < stop_after; }, written, code);
}

void CheckStreaming() {
  const fs::path folder = fs::temp_directory_path() /
      ("check-web-upload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(folder);
  const char* code = "";
  uint64_t written = 0;
  const auto none = [](char*, size_t) -> int64_t { return 0; };

  // 1) A multi-piece patch (part read with the request, the rest in pieces) after a stale part.
  std::string payload(200000, '\0');
  for (size_t i = 0; i < payload.size(); ++i) payload[i] = char((i * 31 + 7) & 0xFF);
  const fs::path patch = folder / "patches" / "545407F2 - Fix.patch.toml";
  const fs::path stale = folder / "patches" / ".Old.patch.toml.upload.part";
  Write(stale, "left by a power cut");
  Write(folder / "patches" / "keep.patch.toml", "kept");
  Expect(up::PartFile(patch) == folder / "patches" / ".545407F2 - Fix.patch.toml.upload.part",
         "(c) the part file is hidden and beside the target");
  size_t cursor = 500;
  bool part_seen_hidden = true;
  const bool ok1 = Stream(
      patch, up::Kind::kPatch, payload.size(), std::string_view(payload.data(), cursor),
      [&](char* buf, size_t cap) -> int64_t {
        // While the body arrives, nothing but the hidden part exists.
        part_seen_hidden = part_seen_hidden && !fs::exists(patch) && fs::exists(up::PartFile(patch));
        if (cursor >= payload.size()) return 0;
        const size_t n = std::min<size_t>({cap, payload.size() - cursor, size_t(17000)});
        std::memcpy(buf, payload.data() + cursor, n);
        cursor += n;
        return int64_t(n);
      },
      &code, &written);
  Expect(ok1 && written == payload.size() && Read(patch) == payload && !fs::exists(up::PartFile(patch)),
         "(c) a multi-piece upload writes exact bytes and renames its part into place");
  Expect(part_seen_hidden, "(c) only the hidden part exists while the body arrives");
  Expect(!fs::exists(stale) && Read(folder / "patches" / "keep.patch.toml") == "kept",
         "(c) a stale part is removed first, other files stay");

  // 2) Covers: a PNG and a phone JPEG within 4096 px pass; a larger one and text do not.
  const fs::path cover = folder / "covers" / "4D5308C9.jpg";
  const std::string png = Png(900, 1200);
  Expect(Stream(cover, up::Kind::kCover, png.size(), png, none, &code, &written) && Read(cover) == png,
         "(c) a PNG cover is accepted");
  const std::string jpeg = Jpeg(3000, 4000);
  Expect(Stream(cover, up::Kind::kCover, jpeg.size(), jpeg, none, &code, &written) && Read(cover) == jpeg,
         "(c) a JPEG cover replaces the earlier one");
  const fs::path big_cover = folder / "covers" / "545407F2.jpg";
  const std::string huge = Jpeg(8000, 6000);
  Expect(!Stream(big_cover, up::Kind::kCover, huge.size(), huge, none, &code, &written) &&
             std::string(code) == "image" && !fs::exists(big_cover) && !fs::exists(up::PartFile(big_cover)),
         "(c) a cover over 4096 pixels is refused and leaves nothing");
  const std::string text = "<html>not an image</html>";
  Expect(!Stream(big_cover, up::Kind::kCover, text.size(), text, none, &code, &written) &&
             std::string(code) == "image" && !fs::exists(big_cover) && !fs::exists(up::PartFile(big_cover)),
         "(c) a cover that is not a picture is refused and leaves nothing");

  // 3) Cut short, longer than Content-Length, a game starting, a failed write.
  const fs::path cut = folder / "patches" / "cut.patch.toml";
  Expect(!Stream(cut, up::Kind::kPatch, 50000, "hello", none, &code, &written) &&
             std::string(code) == "interrupted" && !fs::exists(cut) && !fs::exists(up::PartFile(cut)),
         "(c) a cut-short upload leaves neither file nor part");
  const fs::path longer = folder / "patches" / "longer.patch.toml";
  Expect(Stream(longer, up::Kind::kPatch, 5, "hello and more", none, &code, &written) && Read(longer) == "hello" &&
             written == 5,
         "(c) bytes past Content-Length are not written");
  size_t sent = 0;
  const auto endless = [&](char* buf, size_t cap) -> int64_t {
    std::memset(buf, 'x', cap);
    sent += cap;
    return int64_t(cap);
  };
  const fs::path stopped = folder / "patches" / "stopped.patch.toml";
  Expect(!Stream(stopped, up::Kind::kPatch, 1 << 20, "", endless, &code, &written, 3) &&
             std::string(code) == "busy" && !fs::exists(stopped) && !fs::exists(up::PartFile(stopped)) &&
             sent == 3 * up::kChunkBytes,
         "(c) a game starting mid-upload stops it and leaves nothing");
  const fs::path blocked = folder / "blocked";
  Write(blocked, "a file where the folder should be");
  Expect(!Stream(blocked / "x.patch.toml", up::Kind::kPatch, 5, "hello", none, &code, &written) &&
             std::string(code) == "folder",
         "(c) a folder that cannot be made fails cleanly");

  Expect(up::EnoughSpace(folder / "space", 1024, 0), "(c) EnoughSpace takes a small file");
  Expect(!up::EnoughSpace(folder / "space", ~0ull >> 2, 0), "(c) EnoughSpace refuses more than the drive has");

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
  Expect(key_accept != std::string::npos && upload_route != std::string::npos && key_accept < upload_route,
         "(d) /api/upload comes after web_key::Accept");
  const std::string route = web.substr(upload_route, web.find("ReceiveUpload(client", upload_route) - upload_route);
  Expect(Has(route, "key.empty()") && Has(route, "Header(request, \"X-Key\").empty()") && Has(route, "403 Forbidden"),
         "(d) the upload route refuses the empty-key window and a key outside the X-Key header");
  const size_t fn = web.find("void ReceiveUpload(");
  const std::string receive = fn == std::string::npos ? std::string() : web.substr(fn, web.find("\n}", fn) - fn);
  Expect(Has(receive, "motion::game_running.load()) return refuse(\"409 Conflict\", \"busy\")") &&
             Has(receive, "return !motion::game_running.load();"),
         "(d) refused while a game runs, stopped when one starts");
  Expect(Has(receive, "fs::path(XBOX360PS5_DATA_ROOT) / \"assets\" / \"patches\"") &&
             Has(receive, "user_storage::Root() / \"covers\""),
         "(d) patches under XBOX360PS5_DATA_ROOT, covers under user_storage::Root()");
  Expect(Has(receive, "web_upload::EnoughSpace(") && Has(receive, "507 Insufficient Storage") &&
             Has(receive, "DrainBody(client, rest)"),
         "(d) the free-space check, and the body drained before a refusal");
  Expect(!Has(web, "kind=update") && !Has(web, "value=\"dlc\"") && !Has(web, "value=\"update\""),
         "(d) the page offers no title update or DLC upload");
  Expect(!Has(launcher, "UserData() / \"dlc\"") && !Has(launcher, "UserData() / \"updates\""),
         "(d) the launcher has no upload inboxes");
  Expect(Has(web, "XMLHttpRequest") && Has(web, "/api/upload?kind=") && Has(web, "setRequestHeader('X-Key',key)"),
         "(d) the page uploads with XHR and the X-Key header");
  Expect(Has(web, "const names=state.categories.concat([t.logs,t.saves||'Saved data',t.uploadTab||'Upload',cameraPT?'C"),
         "(d) the tabs are Logs, Saved data, Upload, Camera");
  const size_t saves_tab = web.find("if(tab==state.categories.length+1){saves();return;}");
  const size_t upload_tab = web.find("if(tab==state.categories.length+2){uploadView();return;}");
  const size_t camera_tab = web.find("if(tab==state.categories.length+3){");
  Expect(saves_tab != std::string::npos && upload_tab != std::string::npos && camera_tab != std::string::npos &&
             saves_tab < upload_tab && upload_tab < camera_tab,
         "(d) each tab shows its own page");
  Expect(Has(main, "\\\"uploadTab\\\":") && Has(main, "\\\"uploadNetwork\\\":") && Has(main, "Tr(\"Upload\")"),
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
      "Custom cover (.jpg or .png)",
      "Choose a game for the cover",
      "A cover saved next to the game is shown instead of an uploaded one.",
      "Drop a file here or click to choose",
      "Upload file",
      "Uploading...",
      "Uploaded. Refresh the game list in the launcher to see new covers or patches.",
      "Close the running game before uploading files.",
      "The file is too large.",
      "Not enough free space.",
      "The cover must be a JPEG or PNG image of at most 4096 x 4096 pixels.",
      "This file type cannot be uploaded here.",
      "The upload failed.",
      "Network error",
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
