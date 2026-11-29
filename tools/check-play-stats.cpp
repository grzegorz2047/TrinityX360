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
//     - handles CRLF, comments, blank/malformed lines; skips a too-long or control-char line
//       (a torn write) and keeps the other titles;
//     - a file that cannot be read is never overwritten (Record returns false), an oversized one
//       is moved to play-stats.txt.bad first (the old code wiped every title in all three cases);
//  4. SessionTracker runs on a background thread, stamps last_played at start, checkpoints
//     periodically, caps a gap between checkpoints at two intervals (rest mode), and flushes
//     remaining time on RequestStop()/Done() and Stop();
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
#include <system_error>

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
      fs::temp_directory_path() /
      ("ps5x360-playstats-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
       std::to_string(reinterpret_cast<uintptr_t>(&failures) & 0xFFFFF));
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

  // A torn write (NUL byte) or a too-long line loses only that line.
  {
    std::string bin("545407F2 100 1764356400\n");
    bin.push_back('\0');
    bin += "junk\n";
    bin += std::string(300, '7') + "\n";
    bin += "4D5308C9 50 1764356400\n";
    const auto parsed = ps::Parse(bin);
    Expect(parsed.usable && parsed.entries.size() == 2 && parsed.skipped == 2,
           "(b) NUL and too-long lines are skipped, the other titles kept");
  }

  // Oversized text is flagged unusable (and oversized).
  {
    const std::string huge(ps::kMaxBytes + 16, 'A');
    const auto parsed = ps::Parse(huge);
    Expect(!parsed.usable && parsed.oversized, "(b) oversized file marked unusable");
  }

  // Record next to a bad line keeps every other title (the old code kept only the new one).
  {
    const fs::path bad = dir / "bad-line.txt";
    {
      std::ofstream out(bad, std::ios::binary);
      out << "4D53085B 36000 1764356400\n" << std::string(300, 'x') << "\n"
          << "545407F2 7200 1764356400\n";
      out << "41560817 10 1764356400";
      out.put('\0');
      out << "\n";
    }
    Expect(ps::Record(bad, "4D5308C9", 60, 1764360000), "(b) Record next to bad lines succeeds");
    const auto loaded = ps::Load(bad);
    Expect(loaded.usable && loaded.entries.size() == 3 &&
               loaded.entries.count("4D53085B") && loaded.entries.at("4D53085B").seconds == 36000 &&
               loaded.entries.count("545407F2") && loaded.entries.at("545407F2").seconds == 7200 &&
               loaded.entries.count("4D5308C9") && loaded.entries.at("4D5308C9").seconds == 60,
           "(b) Record next to a long line and a NUL line keeps the other titles");
  }

  // A play-stats.txt that cannot be read (here a folder in its place) is not overwritten.
  {
    const fs::path blocked = dir / "blocked.txt";
    fs::create_directories(blocked / "inside", ec);
    Expect(!ps::Load(blocked).usable, "(b) a folder in place of the file is not usable");
    Expect(!ps::Record(blocked, "4D5308C9", 60, 1764360000), "(b) Record refuses an unreadable file");
    Expect(fs::is_directory(blocked / "inside", ec), "(b) the unreadable path is left as it was");
    Expect(!fs::exists(blocked.string() + ".new", ec), "(b) nothing written beside it");
  }

  // An oversized file is moved to .bad before a new file is started.
  {
    const fs::path big = dir / "big.txt";
    {
      std::ofstream out(big, std::ios::binary);
      out << "4D53085B 36000 1764356400\n" << std::string(ps::kMaxBytes, '#') << "\n";
    }
    const auto size_before = fs::file_size(big, ec);
    Expect(ps::Record(big, "4D5308C9", 60, 1764360000), "(b) Record after an oversized file succeeds");
    Expect(fs::exists(big.string() + ".bad", ec) && fs::file_size(big.string() + ".bad", ec) == size_before,
           "(b) the oversized file is kept as .bad");
    const auto loaded = ps::Load(big);
    Expect(loaded.usable && loaded.entries.size() == 1 && loaded.entries.count("4D5308C9"),
           "(b) a new file is started after the oversized one");
  }

  // Rest mode: a gap between two checkpoints counts two intervals at most.
  Expect(ps::CountedGapMs(60000, 60000) == 60000, "(c) a normal checkpoint counts in full");
  Expect(ps::CountedGapMs(61500, 60000) == 61500, "(c) a late checkpoint counts in full");
  Expect(ps::CountedGapMs(8ULL * 3600 * 1000, 60000) == 120000,
         "(c) 8 hours of rest mode count as two intervals");

  // Background SessionTracker: checkpoints periodically and flushes on Stop().
  {
    const fs::path live_file = dir / "live-stats.txt";
    {
      ps::SessionTracker tracker(live_file, 0x545408A7u, std::chrono::milliseconds(150));
      std::this_thread::sleep_for(std::chrono::milliseconds(1250));
      tracker.Stop();
      Expect(tracker.CommittedSeconds() >= 1, "(c) SessionTracker committed >= 1s");
      Expect(tracker.Done().load(), "(c) Done() after Stop()");
    }
    const auto loaded = ps::Load(live_file);
    Expect(loaded.usable && loaded.entries.count("545408A7") == 1,
           "(c) SessionTracker created live-stats.txt with Title ID");
    Expect(loaded.entries.at("545408A7").seconds >= 1,
           "(c) SessionTracker persisted elapsed seconds");
    Expect(!fs::exists(live_file.string() + ".new", ec),
           "(c) SessionTracker left no temporary file");
  }

  // RequestStop() returns at once; Done() turns true after the last save.
  {
    const fs::path live_file = dir / "live-stats-2.txt";
    ps::SessionTracker tracker(live_file, 0x4D5308C9u, std::chrono::milliseconds(5000));
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    tracker.RequestStop();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!tracker.Done().load() && std::chrono::steady_clock::now() < until)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Expect(tracker.Done().load(), "(c) Done() after RequestStop()");
    const auto loaded = ps::Load(live_file);
    Expect(loaded.usable && loaded.entries.count("4D5308C9") &&
               loaded.entries.at("4D5308C9").seconds >= 1,
           "(c) the last save after RequestStop() holds the played second");
    tracker.Stop();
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
  Expect(main_cc.find("play_stats_tracker->RequestStop()") != std::string::npos,
         "(d) canary_game_main.cpp asks SessionTracker for its last save after the game loop");

  // Confirm SessionTracker is started BEFORE the game loop and stopped AFTER it
  // (zero calls inside while (!context.HasQuitFromUIThread()), preserving fix 152), and that the
  // last save is waited for only once the leaving notice is painted, with a time limit.
  const size_t start = main_cc.find("play_stats_tracker = ");
  const size_t loop = main_cc.find("while (!context.HasQuitFromUIThread()) {");
  const size_t stop = main_cc.find("play_stats_tracker->RequestStop()");
  Expect(start != std::string::npos && loop != std::string::npos && stop != std::string::npos &&
             start < loop && stop > loop,
         "(d) SessionTracker wraps the game loop without UI-loop I/O");
  const size_t show = main_cc.find("leaving::Show(", stop == std::string::npos ? 0 : stop);
  const size_t painted = main_cc.find("paint_notice();", show == std::string::npos ? 0 : show);
  const size_t wait = main_cc.find("leaving::PaintUntil(play_stats_tracker->Done()");
  Expect(show != std::string::npos && painted != std::string::npos && wait != std::string::npos &&
             stop < show && painted < wait,
         "(d) the last play-time save is waited for under the painted leaving notice");
  Expect(main_cc.find("play_stats_tracker->Stop()") == std::string::npos,
         "(d) no blocking Stop() before the leaving notice");

  if (lang_dir && *lang_dir) {
    int files = 0;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(lang_dir, ec)) {
      if (item.path().extension() != ".txt") continue;
      ++files;
      const std::string lang = ReadText(item.path());
      if (lang.find("Play\\stime = ") == std::string::npos ||
          lang.find("Last\\splayed = ") == std::string::npos) {
        std::fprintf(stderr, "FAIL: %s lacks Play time or Last played\n",
                     item.path().filename().string().c_str());
        ++failures;
      }
    }
    Expect(files == 16, "(d) all 16 language files read");
    Expect(ReadText(fs::path(lang_dir) / "pl.txt").find("Last\\splayed = Ostatnia\\sgra") !=
               std::string::npos,
           "(d) Polish 'Last played' is not the 'Recently played' list's name");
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
