// SPDX-License-Identifier: MIT
// Fix 211 (tools/source-1.0.2/fixes/211-ks2-ram-cache-and-motion-report.patch, issues #95 & #63):
// Host check covering:
//  (a) Kinect Sports: Season Two (4D5309D6) keeps cache: and cache1: in RAM by default at 1x
//      (kInMemoryTitles), respects 2x scale (150f) and manual "drive"/"data"/"console"/"ram" overrides;
//  (b) bug_report::MotionStampOf parses motion-YYYYMMDD-HHMMSS-UTC.xmr and rejects malformed names;
//  (c) bug_report::Files() and WriteArchive() include session motion-*.xmr files (including one saved
//      when opening the guide to close the game) while excluding older/later sessions' .xmr files;
//  (d) motion::SidewaysPlaceTracker tracks sideways hip x (sensor space: -joint.x) and depth ranges
//      and emits a concise periodic line every kPlaceLogPeriod frames;
//  (e) Assembled tree wires SidewaysPlaceTracker in xboxkrnl_pscam.cc and MotionStampOf in bug_report.hpp.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#include "xbox360ps5/bug_report.hpp"
#include "xbox360ps5/motion_place_log.hpp"
#include "xbox360ps5/utility_cache_drive.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace br = xbox360ps5::bug_report;
namespace drive = xbox360ps5::utility_cache_drive;
namespace motion = xbox360ps5::motion;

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
std::string Stamp(int64_t utc) {
  std::tm parts{};
  xbox360ps5::log_zip::UtcTime(std::time_t(utc), &parts);
  char text[32];
  std::snprintf(text, sizeof(text), "%04d%02d%02d-%02d%02d%02d",
                parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                parts.tm_hour, parts.tm_min, parts.tm_sec);
  return text;
}
void Touch(const fs::path& path, const std::string& data, int64_t utc) {
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), std::streamsize(data.size()));
  }
  const auto now = fs::file_time_type::clock::now();
  fs::last_write_time(path, now + std::chrono::seconds(utc - int64_t(std::time(nullptr))));
}

void CheckKs2RamCache() {
  Expect(drive::CacheInMemory("4D5309D6", ""), "(a) KS2 (4D5309D6) in memory by default");
  Expect(drive::CacheInMemory("4d5309d6", "\n"), "(a) KS2 lowercase title ID in memory");
  Expect(drive::CacheInMemory("4D5309D6", "", 1), "(a) KS2 in memory at 1x");
  Expect(!drive::CacheInMemory("4D5309D6", "", 2), "(a) KS2 on drive at 2x (fix 150f)");
  Expect(drive::KeptOnDriveForScale("4D5309D6", "", 2), "(a) KS2 reports KeptOnDriveForScale at 2x");
  Expect(drive::CacheInMemory("4D5309D6", "ram", 2), "(a) ram override keeps KS2 in memory at 2x");
  Expect(!drive::CacheInMemory("4D5309D6", "drive", 1) &&
             !drive::CacheInMemory("4D5309D6", "data", 1) &&
             !drive::CacheInMemory("4D5309D6", "console", 1),
         "(a) drive/data/console overrides work for KS2");
  Expect(!drive::WatchesChurn("4D5309D6", ""), "(a) KS2 uses full RAM device, not 128 MiB churn watch");
}

void CheckMotionReportZip() {
  int64_t utc = 0;
  Expect(br::MotionStampOf("motion-20261128-140055-UTC.xmr", &utc) &&
             utc == br::UtcSeconds(2026, 11, 28, 14, 0, 55),
         "(b) MotionStampOf parses valid motion-*.xmr");
  for (const char* bad : {"motion-20261128-140055-UTC.txt", "motion-20261128-14005-UTC.xmr",
                          "motion-2026112X-140055-UTC.xmr", "motion-20261128_140055-UTC.xmr",
                          "other-20261128-140055-UTC.xmr", "motion-.xmr"}) {
    Expect(!br::MotionStampOf(bad, &utc), std::string("(b) rejects invalid name: ") + bad);
  }

  const fs::path folder = fs::temp_directory_path() /
      ("check-ks2-motion-report-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(folder);

  const int64_t start = int64_t(std::time(nullptr)) - 3600;
  const int64_t end = start + 600;
  const fs::path log = folder / ("Game-Kinect Adventures-11223344-" + Stamp(start) + "-UTC-0.log");
  Touch(log, "game log\n", end);

  const std::string own_mid = "motion-" + Stamp(start + 120) + "-UTC.xmr";
  const std::string own_exit = "motion-" + Stamp(end + 8) + "-UTC.xmr";
  const std::string old_xmr = "motion-" + Stamp(start - 300) + "-UTC.xmr";
  const std::string later_xmr = "motion-" + Stamp(end + 300) + "-UTC.xmr";
  const std::string xmr_payload = std::string("XMR1\x01\x00\x00\x00\x00\x00\x00\x00", 12);
  Touch(folder / own_mid, xmr_payload, start + 120);
  Touch(folder / own_exit, xmr_payload + "tail", end + 8);
  Touch(folder / old_xmr, xmr_payload, start - 300);
  Touch(folder / later_xmr, xmr_payload, end + 300);

  br::State state = br::Begin("Kinect Adventures", "4D5308F8", start);
  state.logs.push_back(log.string());
  const auto files = br::Files(state, {});
  std::set<std::string> names;
  for (const auto& f : files) names.insert(f.path.filename().string());

  Expect(names.count(own_mid) == 1 && names.count(own_exit) == 1,
         "(c) session motion-*.xmr files (mid-session and guide-exit) included");
  Expect(names.count(old_xmr) == 0 && names.count(later_xmr) == 0,
         "(c) older and later sessions' motion-*.xmr files excluded");

  const fs::path archive = folder / br::ArchiveName(state);
  Expect(br::WriteArchive(archive, files) && fs::exists(archive) && fs::file_size(archive) > 50,
         "(c) WriteArchive packs motion-*.xmr into BugReport-*.zip");
  const std::string zip_bytes = Read(archive);
  Expect(zip_bytes.find(own_mid) != std::string::npos && zip_bytes.find(own_exit) != std::string::npos,
         "(c) ZIP central directory lists both motion-*.xmr files");

  std::error_code ec;
  fs::remove_all(folder, ec);
}

void CheckSidewaysTracker() {
  motion::Frame raw{}, game{};
  raw.tracked = false;
  game.tracked = false;
  Expect(std::fabs(motion::SensorHipX(game)) < 1e-6f, "(d) untracked hip x is 0");

  motion::SidewaysPlaceTracker tracker;
  // 150 untracked frames -> "0 tracked" line.
  std::optional<std::string> line;
  for (uint32_t i = 0; i < motion::kPlaceLogPeriod; ++i) {
    tracker.Observe(raw, game);
    line = tracker.TakeLineIfDue();
    if (i + 1 < motion::kPlaceLogPeriod) Expect(!line.has_value(), "(d) silent before period");
  }
  Expect(line.has_value() && line->find("0 tracked") != std::string::npos,
         "(d) emits untracked summary at period: " + (line ? *line : std::string("none")));

  // Next window: player steps left (bridge x=+0.45 -> sensor x=-0.45) and right (bridge x=-0.52 -> sensor x=+0.52).
  raw.tracked = true;
  game.tracked = true;
  raw.joints[0].confidence = 1.0f;
  game.joints[0].confidence = 1.0f;
  for (uint32_t i = 0; i < motion::kPlaceLogPeriod; ++i) {
    const float bridge_x = (i == 10) ? 0.45f : (i == 50) ? -0.52f : -0.10f;
    raw.joints[0].x = bridge_x;
    raw.joints[0].z = 1.50f;  // 2.5 - 1.5 = 1.00 m phone distance
    game.joints[0].x = bridge_x;
    game.joints[0].z = 0.0f;  // 2.50 m game distance
    tracker.Observe(raw, game);
    line = tracker.TakeLineIfDue();
  }
  Expect(line.has_value(), "(d) emits tracked sideways summary");
  if (line) {
    Expect(line->find("sideways x +0.10 m (range -0.45..+0.52 m") != std::string::npos,
           "(d) logs current and min..max sideways sensor x: " + *line);
    Expect(line->find("depth 2.50 m (phone 1.00 m") != std::string::npos,
           "(d) logs game and phone depth: " + *line);
  }
}

void CheckTree() {
  const std::string drive_h = Read("include/xbox360ps5/utility_cache_drive.hpp");
  const std::string report_h = Read("include/xbox360ps5/bug_report.hpp");
  const std::string pscam = Read(".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_pscam.cc");
  Expect(drive_h.find("\"4D5309D6\"") != std::string::npos, "(e) 4D5309D6 in utility_cache_drive.hpp");
  Expect(report_h.find("MotionStampOf(") != std::string::npos &&
             report_h.find(".xmr") != std::string::npos,
         "(e) MotionStampOf wired in bug_report.hpp");
  Expect(pscam.find("motion_place_log.hpp") != std::string::npos &&
             pscam.find("SidewaysPlaceTracker") != std::string::npos &&
             pscam.find("sideways {:+.2f} m") != std::string::npos,
         "(e) SidewaysPlaceTracker and session sideways x wired in xboxkrnl_pscam.cc");
}
}  // namespace

int main() {
  CheckKs2RamCache();
  CheckMotionReportZip();
  CheckSidewaysTracker();
  if (fs::exists("include/xbox360ps5/utility_cache_drive.hpp")) CheckTree();
  else std::printf("note: no assembled tree here, tree checks skipped\n");
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("ks2 motion report: all checks passed\n");
  return 0;
}
