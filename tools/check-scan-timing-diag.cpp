// Host check of fix 229 (TEST ONLY: the library scan timing diagnostic of one test image).
// Built from an assembled tree's root (run-fix-checks.sh) and run there:
//   - include/xbox360ps5/scan_timing.hpp with a fake StageBlock: the lines' form (the BOOT timing
//     lines' "<step> at +<ms> ms"), one unsynced write per stage, the stage times, the sums
//     (Timer, NoteCover's slowest cover, FolderDetail's differences, TotalsDetail), FileSize;
//   - the assembled tree: VERSION is no candidate or release label (fix 229 never goes into
//     one), Launcher::Scan() marks its stages in order, LoadCover times the decode and the texture,
//     main() starts the clock next to BootTiming("main entered") and times the page server, the
//     start's steps and the library's first frames, and the page server counts its requests.
#if !__has_include("xbox360ps5/scan_timing.hpp")
#include <cstdio>
int main() {
  std::puts("skip: no include/xbox360ps5/scan_timing.hpp (fix 229 left out)");
  return 0;
}
#else
#include "xbox360ps5/scan_timing.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
std::vector<std::string> g_lines;
int g_synced = 0;
int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
std::string ReadText(const char* path) {
  std::ifstream input(path, std::ios::binary);
  std::stringstream text;
  text << input.rdbuf();
  return text.str();
}
// The body of a function from its signature to the next line that is a lone "}".
std::string Body(const std::string& text, const std::string& signature) {
  const size_t start = text.find(signature);
  if (start == std::string::npos) return {};
  const size_t end = text.find("\n}\n", start);
  return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}
}  // namespace

namespace xbox360ps5 {
void StageBlock(const char* const* lines, size_t count, bool sync) {
  for (size_t n = 0; n < count; ++n) g_lines.push_back(lines[n]);
  if (sync) ++g_synced;
}
}  // namespace xbox360ps5

int main() {
  namespace s = xbox360ps5::scan229;
  // The clock starts at its first call, as main() makes it next to BootTiming("main entered").
  const long long first = s::BootMs();
  Expect(first >= 0 && first < 50, "BootMs starts near 0 at its first call");

  // The line's form: the BOOT timing lines' "<step> at +<ms> ms", then the stage's own time.
  const std::regex boot(R"(^BOOT timing: (.+) at \+(\d+) ms(?: \((.*)\))?$)");
  const std::string with = s::StageLine(3, "game folder read", 1234, 5.04, "/mnt/usb0/games: 3 folders");
  Expect(with == "BOOT timing: scan229 #3 game folder read at +1234 ms (5.0 ms; /mnt/usb0/games: 3 folders)",
         "StageLine with a detail: " + with);
  const std::string bare = s::StageLine(1, "begin", 7, 0.0, "");
  Expect(bare == "BOOT timing: scan229 #1 begin at +7 ms (0.0 ms)", "StageLine without a detail: " + bare);
  std::smatch match;
  Expect(std::regex_match(with, match, boot) && match[1] == "scan229 #3 game folder read" && match[2] == "1234",
         "a stage line reads like the BOOT timing lines");

  // Stages: one unsynced line per Mark, in order, with the time since the previous stage.
  {
    s::Stages stages(++s::Count());
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    stages.Mark("first", "a");
    stages.Mark("second");
    Expect(g_lines.size() == 2 && g_synced == 0, "Mark writes one line each, never synced");
    long long previous = -1;
    for (size_t n = 0; n < g_lines.size(); ++n) {
      const bool ok = std::regex_match(g_lines[n], match, boot);
      Expect(ok, "Mark's line has the BOOT timing form: " + g_lines[n]);
      if (!ok) continue;
      const long long at = std::stoll(match[2]);
      Expect(at >= previous, "the stages' times do not go back");
      previous = at;
      const double ms = std::stod(match[3]);
      if (n == 0) Expect(ms >= 25.0 && Contains(g_lines[n], "scan229 #1 first") && Contains(g_lines[n], "; a)"),
                         "the first stage has its 30 ms and its detail: " + g_lines[n]);
      if (n == 1) Expect(ms < 25.0, "the second stage starts after the first one's line: " + g_lines[n]);
    }
    Expect(stages.TotalMs() >= 25.0 && stages.scan() == 1, "TotalMs counts from the start");
  }

  // The sums.
  {
    s::Sums sums;
    {
      s::Timer timer(sums.list_ms);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    Expect(sums.list_ms >= 15.0, "Timer adds its scope's time");
    sums.game = "/mnt/usb0/games/A.iso";
    s::NoteCover(sums, 10.0, 2.0, 1000, 512, 512, true);
    sums.game = "/mnt/usb0/games/B";
    s::NoteCover(sums, 300.0, 40.0, 1595782, 4032, 3024, true);
    sums.game = "/mnt/usb0/games/C.iso";
    s::NoteCover(sums, 1.0, 0.0, 12, 0, 0, false);
    Expect(sums.decodes == 3 && sums.failed == 1, "NoteCover counts the decodes and those without a texture");
    Expect(sums.decode_ms == 311.0 && sums.texture_ms == 42.0, "NoteCover adds the decode and texture times");
    Expect(sums.slowest_ms == 340.0 && Contains(sums.slowest, "/mnt/usb0/games/B (1595782 B, 4032x3024") &&
               Contains(sums.slowest, "decode 300.0 ms, texture 40.0 ms"),
           "NoteCover keeps the slowest cover: " + sums.slowest);
    s::Sums before = sums;
    sums.directories += 3;
    sums.entries += 40;
    sums.added += 2;
    sums.iso_roots += 1;
    sums.packages += 4;
    sums.package_games += 2;
    sums.covers += 2;
    sums.cover_ms += 12.5;
    const std::string folder = s::FolderDetail(before, sums);
    Expect(Contains(folder, "3 folders, 40 entries") && Contains(folder, "2 games") &&
               Contains(folder, "1 ISO roots read") && Contains(folder, "4 packages read") &&
               Contains(folder, "2 games)") && Contains(folder, "covers 2 (12.5 ms"),
           "FolderDetail gives the differences: " + folder);
    const std::string totals = s::TotalsDetail(sums);
    Expect(Contains(totals, "3 decoded (1 without a texture)") && Contains(totals, "slowest cover /mnt/usb0/games/B"),
           "TotalsDetail gives the sums and the slowest cover: " + totals);
    s::Now() = sums;
    s::Now() = s::Sums{};
    Expect(s::Now().decodes == 0 && s::Now().slowest.empty(), "a new scan starts its sums at zero");
  }
  {
    const char* name = "check-scan-timing-diag.tmp";
    { std::ofstream(name, std::ios::binary) << "12345"; }
    Expect(s::FileSize(name) == "5 B", "FileSize of a file");
    std::remove(name);
    Expect(s::FileSize(name) == "none", "FileSize of no file");
  }

  // The assembled tree (the check runs from its root).
  const std::string version = ReadText("VERSION");
  if (version.empty()) {
    std::puts("note: no VERSION here; the tree's checks are skipped (run it from an assembled tree's root)");
  } else {
    const bool candidate = Contains(version, "candidate");
    const bool release = std::regex_search(version, std::regex(R"(^\s*\d+\.\d+\.\d+(\.\d+)?\s*$)"));
    Expect(!candidate && !release, "fix 229 is TEST ONLY: VERSION must be a work label, not '" + version + "'");
    const std::string launcher = ReadText("src/launcher.cpp");
    const std::string scan = Body(launcher, "void Launcher::Scan() {");
    const char* const stages[] = {"\"begin\"", "\"content folder imported\"", "\"old list cleared\"",
                                  "\"old covers freed\"", "\"game folder read\"", "\"game folders read\"",
                                  "\"disc drive checked\"", "\"recent list read\"", "\"play time read\"",
                                  "\"disc sets made\"", "\"copies merged\"", "\"favorites read\"", "\"sorted\"",
                                  "\"groups made\"", "\"filter applied\"", "\"selection loaded\"",
                                  "\"library signature taken\"", "\"DLC and update folders made\"", "\"end\""};
    size_t at = 0;
    for (const char* stage : stages) {
      const size_t found = scan.find(std::string("stages229.Mark(") + stage, at);
      Expect(found != std::string::npos, std::string("Scan marks the stage ") + stage + " in its place");
      if (found != std::string::npos) at = found;
    }
    Expect(Contains(scan, "stages229(++scan229::Count())") && Contains(scan, "scan229::Now() = scan229::Sums{}"),
           "each scan has its number and new sums");
    Expect(Contains(scan, "RefreshPlayStats") == Contains(launcher, "xbox360ps5/play_stats.hpp"),
           "the play time is read in Scan exactly when fix 206 is in the tree");
    Expect(Contains(scan, "favorites::LoadOrRecover") == Contains(launcher, "xbox360ps5/favorites.hpp"),
           "the favorites are read in Scan exactly when fix 207 is in the tree");
    const std::string cover = Body(launcher, "int Launcher::LoadCover(");
    Expect(Contains(cover, "decode_start229") && Contains(cover, "texture_start229") &&
               Contains(cover, "scan229::NoteCover"),
           "LoadCover times the decode and the texture apart");
    const std::string main_file = ReadText("src/canary_game_main.cpp");
    Expect(Contains(main_file, "BootTiming(\"main entered\");  // fix 93c\r\n  xbox360ps5::scan229::BootMs();") ||
               Contains(main_file, "BootTiming(\"main entered\");  // fix 93c\n  xbox360ps5::scan229::BootMs();"),
           "main() starts the scan's clock right after BootTiming(\"main entered\")");
    for (const char* step : {"scan229 web page server starting", "scan229 web page server start returned",
                             "scan229 sounds and notifier started", "scan229 web page state published",
                             "scan229 profiles signed in", "scan229 launcher hooks set", "scan229 loader data read",
                             "scan229 first scan (the autotest's list)", "scan229 library frame %u painted"})
      Expect(Contains(main_file, step), std::string("main() writes '") + step + "'");
    const std::string web = ReadText("platform/ps5/web_settings.cpp");
    Expect(Contains(web, "Requests229().fetch_add(1") && Contains(web, "unsigned WebSettingsRequestCount()"),
           "the page server counts the requests it answers");
  }

  if (g_failures) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::puts("check-scan-timing-diag: all passed");
  return 0;
}
#endif
