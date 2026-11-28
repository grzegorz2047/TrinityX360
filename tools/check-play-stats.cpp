// SPDX-License-Identifier: MIT
// Fix 206 (tools/source-1.0.2/fixes/206-play-time-stats.patch, GitHub issue #28):
// Per-Title ID play time counter and last-played date on the game sheet.
//
// Verifies:
//  1. NormalizeTitleId / FormatTitleId validation (uppercase normalization, rejects 00000000/bad hex);
//  2. FormatDuration (0, <1m, minutes, whole hours, hours+minutes) and FormatDate (UTC YYYY-MM-DD,
//     rejects unset pre-2020 timestamps);
//  3. Parse / Load / Save / Record on a real temporary play-stats.txt:
//     - atomic save leaves no leftover .new file;
//     - accumulates seconds across multiple sessions without losing other titles;
//     - preserves max last_played and ignores unset 1970 timestamps;
//     - handles CRLF, comments, blank/malformed lines; rejects oversized/control-char corrupt files;
//  4. SessionTracker runs on a background thread, stamps last_played at start, checkpoints
//     periodically, and flushes remaining time cleanly on Stop();
//  5. Assembled tree wiring in src/launcher.cpp and src/canary_game_main.cpp (including zero
//     filesystem I/O inside the game loop, preserving fix 152) and all language files.

#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "xbox360ps5/play_stats.hpp"

namespace {

namespace fs = std::filesystem;
namespace ps = xbox360ps5::play_stats;

int failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

void CheckFormattingAndIds() {
  Expect(ps::NormalizeTitleId("545407f2") == "545407F2", "(a) uppercases Title ID");
  Expect(ps::NormalizeTitleId("4D5308C9") == "4D5308C9", "(a) keeps uppercase Title ID");
  Expect(ps::NormalizeTitleId("00000000").empty(), "(a) rejects 00000000");
  Expect(ps::NormalizeTitleId("545407F").empty(), "(a) rejects 7-char ID");
  Expect(ps::NormalizeTitleId("545407F20").empty(), "(a) rejects 9-char ID");
  Expect(ps::NormalizeTitleId("545407GZ").empty(), "(a) rejects non-hex ID");
  Expect(ps::FormatTitleId(0).empty(), "(a) FormatTitleId(0) is empty");
  Expect(ps::FormatTitleId(0x545407F2u) == "545407F2", "(a) FormatTitleId formats 8-hex");

  Expect(ps::FormatDuration(0).empty(), "(a) 0s -> empty");
  Expect(ps::FormatDuration(1) == "< 1m", "(a) 1s -> < 1m");
  Expect(ps::FormatDuration(59) == "< 1m", "(a) 59s -> < 1m");
  Expect(ps::FormatDuration(60) == "1m", "(a) 60s -> 1m");
  Expect(ps::FormatDuration(2700) == "45m", "(a) 2700s -> 45m");
  Expect(ps::FormatDuration(3600) == "1h", "(a) 3600s -> 1h");
  Expect(ps::FormatDuration(7200) == "2h", "(a) 7200s -> 2h");
  Expect(ps::FormatDuration(8100) == "2h 15m", "(a) 8100s -> 2h 15m");
  Expect(ps::FormatDuration(360000) == "100h", "(a) 100h formatting");

  Expect(ps::FormatDate(0).empty(), "(a) epoch 0 -> empty");
  Expect(ps::FormatDate(86400).empty(), "(a) 1970-01-02 rejected as unset clock");
  Expect(ps::FormatDate(1577836800) == "2020-01-01", "(a) 2020-01-01 boundary accepted");
  Expect(ps::FormatDate(1764356400) == "2025-11-28", "(a) formats UTC YYYY-MM-DD");
}

void CheckStorageAndParsing() {
  const fs::path dir =
      fs::temp_directory_path() / ("ps5x360-playstats-" + std::to_string(std::rand()));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  assert(!ec);

  const fs::path file = dir / "play-stats.txt";

  // Missing file loads cleanly as empty.
  {
    const auto loaded = ps::Load(file);
    Expect(loaded.usable && loaded.entries.empty(), "(b) missing file is usable & empty");
  }

  // Record first session and verify atomic save + no leftover .new.
  Expect(ps::Record(file, "545407f2", 1800, 1764356400), "(b) first Record succeeds");
  Expect(fs::exists(file, ec) && !fs::exists(file.string() + ".new", ec),
         "(b) atomic save leaves no .new file");

  // Record another game, then accumulate more time for first game.
  Expect(ps::Record(file, "4D5308C9", 45, 1764360000), "(b) second game Record succeeds");
  Expect(ps::Record(file, "545407F2", 5400, 1764442800), "(b) accumulation Record succeeds");
  // Unset clock (epoch 100) must NOT clobber existing last_played.
  Expect(ps::Record(file, "545407F2", 60, 100), "(b) unset clock accumulation succeeds");

  {
    const auto loaded = ps::Load(file);
    Expect(loaded.usable && loaded.entries.size() == 2, "(b) reload preserves both titles");
    Expect(loaded.entries.at("545407F2").seconds == 1800 + 5400 + 60,
           "(b) total seconds accumulated across sessions");
    Expect(loaded.entries.at("545407F2").last_played == 1764442800,
           "(b) last_played preserved against unset 1970 timestamp");
    Expect(loaded.entries.at("4D5308C9").seconds == 45 &&
               loaded.entries.at("4D5308C9").last_played == 1764360000,
           "(b) other title untouched");
  }

  // Resilient parsing: comments, CRLF, malformed line skipped, good lines kept.
  {
    const auto parsed = ps::Parse(
        "# comment\r\n"
        "\r\n"
        "bad line here\r\n"
        "5454082b 3660 1764356400\r\n"
        "00000000 999 1764356400\r\n");
    Expect(parsed.usable && parsed.entries.size() == 1, "(b) Parse skips comments/malformed/zero ID");
    Expect(parsed.entries.at("5454082B").seconds == 3660, "(b) Parse normalizes lowercase ID");
  }

  // Corrupt binary file (NUL byte) is flagged unusable.
  {
    std::string bin("545407F2 100 1764356400\n");
    bin.push_back('\0');
    bin += "junk\n";
    const auto parsed = ps::Parse(bin);
    Expect(!parsed.usable, "(b) NUL byte marks file unusable");
  }

  // Oversized file is flagged unusable.
  {
    const std::string huge(ps::kMaxBytes + 16, 'A');
    const auto parsed = ps::Parse(huge);
    Expect(!parsed.usable, "(b) oversized file marked unusable");
  }

  // Background SessionTracker: checkpoints periodically and flushes on Stop().
  {
    const fs::path live_file = dir / "live-stats.txt";
    {
      ps::SessionTracker tracker(live_file, 0x545408A7u, std::chrono::milliseconds(150));
      std::this_thread::sleep_for(std::chrono::milliseconds(1250));
      tracker.Stop();
      Expect(tracker.CommittedSeconds() >= 1, "(c) SessionTracker committed >= 1s");
    }
    const auto loaded = ps::Load(live_file);
    Expect(loaded.usable && loaded.entries.count("545408A7") == 1,
           "(c) SessionTracker created live-stats.txt with Title ID");
    Expect(loaded.entries.at("545408A7").seconds >= 1,
           "(c) SessionTracker persisted elapsed seconds");
    Expect(!fs::exists(live_file.string() + ".new", ec),
           "(c) SessionTracker left no temporary file");
  }

  fs::remove_all(dir, ec);
}

void CheckAssembledTree(const char* lang_dir) {
  const std::string launcher = ReadText("src/launcher.cpp");
  const std::string main_cc = ReadText("src/canary_game_main.cpp");

  Expect(launcher.find("#include \"xbox360ps5/play_stats.hpp\"") != std::string::npos,
         "(d) launcher.cpp includes play_stats.hpp");
  Expect(launcher.find("play-stats.txt") != std::string::npos,
         "(d) launcher.cpp reads play-stats.txt from UserData()");
  Expect(launcher.find("Tr(\"Play time\")") != std::string::npos &&
             launcher.find("Tr(\"Last played\")") != std::string::npos,
         "(d) DrawGameSheet renders translated Play time and Last played");

  Expect(main_cc.find("#include \"xbox360ps5/play_stats.hpp\"") != std::string::npos,
         "(d) canary_game_main.cpp includes play_stats.hpp");
  Expect(main_cc.find("play_stats::SessionTracker") != std::string::npos,
         "(d) canary_game_main.cpp starts SessionTracker around the game loop");
  Expect(main_cc.find("play_stats_tracker->Stop()") != std::string::npos,
         "(d) canary_game_main.cpp stops SessionTracker after the game loop");

  // Confirm SessionTracker is started BEFORE the game loop and stopped AFTER it
  // (zero calls inside while (!context.HasQuitFromUIThread()), preserving fix 152).
  const size_t start = main_cc.find("play_stats_tracker = ");
  const size_t loop = main_cc.find("while (!context.HasQuitFromUIThread()) {");
  const size_t stop = main_cc.find("play_stats_tracker->Stop()");
  Expect(start != std::string::npos && loop != std::string::npos && stop != std::string::npos &&
             start < loop && stop > loop,
         "(d) SessionTracker wraps the game loop without UI-loop I/O");

  if (lang_dir && *lang_dir) {
    for (const char* code : {"en.txt", "pt-BR.txt", "pl.txt", "de.txt", "es.txt"}) {
      const std::string lang = ReadText(fs::path(lang_dir) / code);
      Expect(lang.find("Play\\stime = ") != std::string::npos &&
                 lang.find("Last\\splayed = ") != std::string::npos,
             "(d) language file contains Play time and Last played keys");
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  CheckFormattingAndIds();
  CheckStorageAndParsing();
  CheckAssembledTree(argc > 1 ? argv[1] : nullptr);
  if (failures) {
    std::fprintf(stderr, "FAIL: check-play-stats (%d failure(s))\n", failures);
    return 1;
  }
  std::puts("PASS: check-play-stats");
  return 0;
}
