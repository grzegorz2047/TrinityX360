// SPDX-License-Identifier: MIT
// Fix 211 (tools/source-1.0.2/fixes/211-ks2-ram-cache-and-motion-report.patch, issues #95 & #63):
// Host check covering:
//  (a) Kinect Sports: Season Two (4D5309D6) keeps cache: and cache1: in RAM by default at 1x
//      (kInMemoryTitles), on the drive at 2x (150f) where it keeps fix 172's churn watch as before
//      (the title arms the watch only while the cache is not in memory), and the manual
//      "drive"/"data"/"console"/"ram" overrides;
//  (b) bug_report::MotionStampOf parses motion-YYYYMMDD-HHMMSS-UTC.xmr and rejects malformed names;
//  (c) bug_report::Files() and WriteArchive() include session motion-*.xmr files (including one saved
//      when opening the guide to close the game) while excluding older/later sessions' .xmr files;
//  (d) motion::SidewaysPlaceTracker: one line per 10 s window (kPlaceLogPeriod = 300 frames) with the
//      body position the game reads (joint 1), the hips (joint 0), the phone's hips, the leg joints
//      sent inferred/absent and the body-scale factor; absent joints (confidence 0) never count as a
//      place; a window without a body is said once after a body, never before one or twice;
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
  // canary_game_main.cpp arms fix 172's watch with !cache_in_memory && WatchesChurn(title, switch).
  const auto armed = [](const char* title, uint32_t scale) {
    return !drive::CacheInMemory(title, "", scale) && drive::WatchesChurn(title, "");
  };
  Expect(!armed("4D5309D6", 1), "(a) KS2 at 1x: in memory, no churn watch needed");
  Expect(armed("4D5309D6", 2), "(a) KS2 at 2x: on the drive and still watched (fix 172's pool, as before fix 211)");
  Expect(!armed("545407F2", 2) && !armed("4D5308C9", 2), "(a) GTA IV and Kinect Sports at 2x: not watched, as before");
  Expect(armed("4D53085B", 1) && armed("4D53085B", 2), "(a) another game: watched at both scales, as before");
  Expect(!drive::WatchesChurn("4D5309D6", "ram") && !drive::WatchesChurn("4D5309D6", "drive"),
         "(a) KS2 with ram or drive in the switch file: not watched");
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

motion::Frame Body(float spine_x, float spine_z, float hip_x, float leg_confidence) {
  motion::Frame f{};
  f.tracked = true;
  for (auto& j : f.joints) j.confidence = 1.0f;
  // Bridge space: +x to the right of the picture (sensor x = -x), z towards the camera (depth 2.5 - z).
  f.joints[1].x = -spine_x;
  f.joints[1].z = motion::kBodyDistance - spine_z;
  f.joints[0].x = -hip_x;
  f.joints[0].z = motion::kBodyDistance - spine_z;
  for (uint32_t n : motion::kPlaceLegJoints) f.joints[n].confidence = leg_confidence;
  return f;
}

void CheckSidewaysTracker() {
  motion::Frame none{};
  Expect(std::fabs(motion::SensorHipX(none)) < 1e-6f, "(d) untracked hip x is 0");
  {
    motion::Frame absent = Body(0, 2.5f, 0.7f, 1);
    absent.joints[0].confidence = 0;
    Expect(std::fabs(motion::SensorHipX(absent)) < 1e-6f, "(d) an absent hip joint (confidence 0) gives 0, not its x");
  }
  Expect(motion::kPlaceLogPeriod == 300, "(d) one line per 10 s of 30 Hz skeleton frames");

  motion::SidewaysPlaceTracker tracker;
  std::optional<std::string> line;
  int lines = 0;
  // No body ever: no line (no "no player" every window while motion is on without a phone).
  for (uint32_t i = 0; i < 3 * motion::kPlaceLogPeriod; ++i) {
    tracker.Observe(none, nullptr, 1.0f);
    if (tracker.TakeLineIfDue()) ++lines;
  }
  Expect(lines == 0, "(d) no line before any body was seen (was 1 line per window)");

  // A window with a body: steps left and right of the spine (the game's body position).
  for (uint32_t i = 0; i < motion::kPlaceLogPeriod; ++i) {
    const float x = (i == 10) ? -0.45f : (i == 50) ? 0.52f : 0.10f;
    motion::Frame game = Body(x, 2.40f, x + 0.02f, i % 2 ? 0.3f : 1.0f);  // half the leg joints inferred
    if (i == 60) {
      game.joints[1].confidence = 0;  // absent: not a place
      game.joints[1].x = 9.0f;
    }
    motion::Frame phone = Body(0, 1.00f, x, 1);
    tracker.Observe(game, &phone, 1.25f);
    line = tracker.TakeLineIfDue();
    if (i + 1 < motion::kPlaceLogPeriod) Expect(!line.has_value(), "(d) silent before the window ends");
  }
  Expect(line.has_value(), "(d) a window with a body gives its line");
  if (line) {
    Expect(line->find("300 of 300 frames with a body") != std::string::npos, "(d) frames counted: " + *line);
    Expect(line->find("body (as the game reads it) x +0.10 m (-0.45..+0.52), depth 2.40 m (2.40..2.40)") !=
               std::string::npos,
           "(d) the game's body position (joint 1), absent joint left out: " + *line);
    Expect(line->find("hips x +0.12 m (-0.43..+0.54)") != std::string::npos, "(d) the hips (joint 0): " + *line);
    Expect(line->find("the phone's hips x +0.10 m (-0.45..+0.52), depth 1.00 m") != std::string::npos,
           "(d) the phone's own hips and depth: " + *line);
    Expect(line->find("leg joints inferred 50%, absent 0%; body scale 1.25") != std::string::npos,
           "(d) inferred legs and the body-scale factor: " + *line);
  }
  // Absent legs (confidence 0) count as absent, not inferred.
  for (uint32_t i = 0; i < motion::kPlaceLogPeriod; ++i) {
    tracker.Observe(Body(0, 2.5f, 0, i < 75 ? 0.0f : 1.0f), nullptr, 1.0f);
    line = tracker.TakeLineIfDue();
  }
  Expect(line && line->find("leg joints inferred 0%, absent 25%") != std::string::npos,
         "(d) absent leg joints: " + (line ? *line : std::string("none")));
  Expect(line && line->find("the phone's hips") == std::string::npos, "(d) no phone pose: no phone part");

  // The body leaves: said once, then quiet.
  lines = 0;
  std::string first;
  for (uint32_t i = 0; i < 3 * motion::kPlaceLogPeriod; ++i) {
    tracker.Observe(none, nullptr, 1.0f);
    if (auto l = tracker.TakeLineIfDue()) {
      if (!lines) first = *l;
      ++lines;
    }
  }
  Expect(lines == 1 && first.find("no body in 300 frames") != std::string::npos,
         "(d) a window without a body is said once after a body: " + first);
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
             pscam.find("place_log.Observe(pose, pose.tracked ? &phone_pose : nullptr,") != std::string::npos &&
             pscam.find("BodyScaleFactor()") != std::string::npos &&
             pscam.find("sideways {:+.2f} m") != std::string::npos,
         "(e) SidewaysPlaceTracker (the game's frame, the phone's pose, the scale) and the session line's "
         "sideways x wired in xboxkrnl_pscam.cc");
  Expect(drive_h.find("kStillWatchedTitles[] = {\"4D5309D6\"}") != std::string::npos,
         "(e) Season Two keeps fix 172's watch on the drive (2x)");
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
