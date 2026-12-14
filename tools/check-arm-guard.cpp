// Fix 305 (#95): arms in front of the body (arm_guard.hpp).
//
//   check-arm-guard               run from an assembled tree's root:
//    1. an arm pointing backwards is put in front: the #95 recording's pull (both hands 0.18-0.20 m
//       behind their shoulders, 0.04-0.05 m from them in the picture) and a held one (0.43-0.51 m
//       behind for 0.8 s) come out as far in front, bone lengths kept; a hand at the hip behind
//       the body, a hand by the ear a little behind, a hand a little behind at the camera and a
//       joint the phone did not send are left as they are;
//    2. a hand the phone does not see whose guess jumps 0.6 m for one packet and back moves at
//       most 3 m/s (0.15 m in 50 ms; before fix 305 7 m/s, 0.35 m); a seen hand still moves
//       7 m/s; unseen legs and a seen hand next to an unseen one are not held back;
//    3. arm-guard.txt ("off", any case, BOM; other words keep it on);
//    4. the tree's NormalizedSnapshot() through motion::Receive: an arm pointing backwards comes
//       out in front, as it came with arm-guard.txt saying off; an unseen hand's jump is held to
//       3 m/s; the counts and the log line;
//    5. the tree: body_scale.hpp guards every packet before the easing, xboxkrnl_pscam.cc logs.
//   check-arm-guard <file.xmr> ...  real recordings (motion-*.xmr): arms put in front and the
//       unseen hands' largest steps per game frame, as the line gave them and guarded (a
//       report; fails only on a file that does not read).
// A tree without fix 305 (assemble.py --skip-fix 305) has no arm_guard.hpp: nothing to check,
// unless its SOURCES.json lists fix 305 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/arm_guard.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/305-arm-guard.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 305 as applied, but the tree has no xbox360ps5/arm_guard.hpp\n");
    return 1;
  }
  std::printf("skip check-arm-guard (fix 305 left out of this tree)\n");
  return 0;
}
#else
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "xbox360ps5/arm_guard.hpp"
#include "xbox360ps5/body_scale.hpp"
#include "xbox360ps5/motion_record.hpp"
#include "xbox360ps5/skeleton_resample.hpp"

namespace m = xbox360ps5::motion;
using clock_type = std::chrono::steady_clock;
using ms = std::chrono::milliseconds;

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
      ++failures;                                                  \
    }                                                              \
  } while (0)

constexpr size_t kLeftShoulder = 4, kLeftHand = 7, kRightShoulder = 8, kRightHand = 11;

// A standing body (metres, around the hips, +z towards the camera), arms hanging.
m::Frame Standing(uint32_t sequence = 1, uint32_t session = 1) {
  m::Frame f;
  f.sequence = sequence;
  f.session = session;
  f.tracked = true;
  const float y[20] = {0, 0.25f, 0.5f, 0.72f, 0.48f, 0.25f, 0.05f, -0.03f, 0.48f, 0.25f, 0.05f, -0.03f,
                       -0.05f, -0.45f, -0.85f, -0.92f, -0.05f, -0.45f, -0.85f, -0.92f};
  const float x[20] = {0, 0, 0, 0, -0.18f, -0.22f, -0.24f, -0.25f, 0.18f, 0.22f, 0.24f, 0.25f,
                       -0.1f, -0.1f, -0.1f, -0.1f, 0.1f, 0.1f, 0.1f, 0.1f};
  for (size_t j = 0; j < 20; ++j) f.joints[j] = {x[j], y[j], 0, 1};
  return f;
}
// Both arms at shoulder height pointing at the camera (`depth` > 0) or away from it (< 0), the
// hand `depth` m from the shoulder in depth and `flat` m from it in the picture (downwards).
m::Frame Pointing(float depth, float flat, uint32_t sequence = 1, uint32_t session = 1) {
  m::Frame f = Standing(sequence, session);
  for (size_t arm : {size_t(4), size_t(8)}) {
    const m::Joint s = f.joints[arm];
    const float share[4] = {0, 0.45f, 0.85f, 1};
    for (size_t b = 1; b < 4; ++b)
      f.joints[arm + b] = {s.x, s.y - flat * share[b], s.z + depth * share[b], 1};
  }
  return f;
}
float Forward(const m::Frame& f, size_t hand) {
  return f.joints[hand].z - f.joints[hand == kLeftHand ? kLeftShoulder : kRightShoulder].z;
}
float Bone(const m::Frame& f, size_t a, size_t b) { return m::Distance(f.joints[a], f.joints[b]); }

// 1. Arms pointing backwards.
void CheckFrontArms() {
  {  // the #95 pull: 0.18-0.20 m behind, 0.04-0.05 m from the shoulder in the picture
    m::Frame f = Pointing(-0.20f, 0.045f);
    const m::Frame before = f;
    CHECK(m::FrontArms(f) == 2);
    CHECK(std::fabs(Forward(f, kLeftHand) - 0.20f) < 1e-5f);
    CHECK(std::fabs(Forward(f, kRightHand) - 0.20f) < 1e-5f);
    for (size_t a : {size_t(4), size_t(8)})
      for (size_t b = 0; b < 3; ++b)
        CHECK(std::fabs(Bone(f, a + b, a + b + 1) - Bone(before, a + b, a + b + 1)) < 1e-5f);
    CHECK(f.joints[kLeftHand].x == before.joints[kLeftHand].x && f.joints[kLeftHand].y == before.joints[kLeftHand].y);
    CHECK(f.joints[kLeftHand].confidence == before.joints[kLeftHand].confidence);
  }
  {  // held backwards: 0.43-0.51 m behind, 0.08-0.18 m in the picture (a local recording, 0.8 s)
    m::Frame f = Pointing(-0.47f, 0.13f);
    CHECK(m::FrontArms(f) == 2);
    CHECK(std::fabs(Forward(f, kLeftHand) - 0.47f) < 1e-5f);
  }
  {  // real poses are left alone
    m::Frame hip = Standing();  // a hand at the hip, behind the body: far below the shoulder
    hip.joints[kLeftHand].z = -0.20f;
    hip.joints[6].z = -0.15f;
    CHECK(m::FrontArms(hip) == 0 && hip.joints[kLeftHand].z == -0.20f);
    m::Frame ear = Pointing(-0.10f, 0.15f);  // a throw's wind-up by the ear, a little behind
    CHECK(m::FrontArms(ear) == 0);
    m::Frame noise = Pointing(-0.12f, 0.03f);  // at the camera, a little behind: noise
    CHECK(m::FrontArms(noise) == 0);
    m::Frame front = Pointing(0.50f, 0.04f);  // a reach at the camera
    CHECK(m::FrontArms(front) == 0 && std::fabs(Forward(front, kRightHand) - 0.50f) < 1e-5f);
    m::Frame missing = Pointing(-0.30f, 0.05f);
    missing.joints[kLeftHand].confidence = 0;  // a joint the phone did not send
    missing.joints[kRightShoulder].confidence = 0;
    CHECK(m::FrontArms(missing) == 0);
  }
  {  // once in front it stays in front while the arm leaves backwards (no jump back), not longer
    m::ArmGuardState state;
    m::Frame a = Pointing(-0.30f, 0.10f);
    CHECK(m::FrontArms(a, &state) == 2 && state.turned[0] && state.turned[1]);
    m::Frame b = Pointing(-0.12f, 0.25f);  // would not enter: 0.12 m behind, 0.25 m in the picture
    CHECK(m::FrontArms(b, &state) == 2 && std::fabs(Forward(b, kLeftHand) - 0.12f) < 1e-5f);
    m::Frame c = Pointing(-0.12f, 0.35f);  // the arm lies across the picture: the phone knows
    CHECK(m::FrontArms(c, &state) == 0 && !state.turned[0] && std::fabs(Forward(c, kLeftHand) + 0.12f) < 1e-5f);
    m::Frame d = Pointing(-0.12f, 0.25f);  // not turned before: left as it is
    CHECK(m::FrontArms(d, &state) == 0);
    m::Frame e = Pointing(-0.12f, 0.25f);
    CHECK(m::FrontArms(e) == 0);  // without a state: only the entry rule
  }
}

// 2. Unseen arm joints.
struct Excursion { float hand = 0, seen_hand = 0, leg = 0; };
Excursion Glitch(float unseen_speed) {
  // A still body; the left hand and the right knee unseen (confidence 0.1); the phone's guess
  // for them and for the (seen) right hand jumps 0.6 m for one packet, then comes back.
  const auto t0 = clock_type::time_point{} + std::chrono::hours(1);
  m::SkeletonResampler r;
  r.unseen_arm_speed = unseen_speed;
  auto packet = [](uint32_t sequence, bool jump) {
    m::Frame f = Pointing(0.3f, 0.1f, sequence);
    f.joints[kLeftHand].confidence = 0.1f;
    f.joints[13].confidence = 0.1f;
    if (jump) {
      f.joints[kLeftHand].x += 0.6f;
      f.joints[kRightHand].x += 0.6f;
      f.joints[13].x += 0.6f;
    }
    return f;
  };
  const m::Frame still = packet(1, false);
  Excursion e;
  for (int n = 0; n < 6; ++n) {
    r.Arrive(packet(uint32_t(n + 1), n == 2), t0 + ms(50 * n));
    for (int k = 0; k <= 50; k += 10) {
      const m::Frame out = r.At(t0 + ms(50 * n + k));
      e.hand = std::max(e.hand, m::Distance(out.joints[kLeftHand], still.joints[kLeftHand]));
      e.seen_hand = std::max(e.seen_hand, m::Distance(out.joints[kRightHand], still.joints[kRightHand]));
      e.leg = std::max(e.leg, m::Distance(out.joints[13], still.joints[13]));
    }
  }
  return e;
}
void CheckUnseenArms() {
  CHECK(m::UnseenArmJoint(7, {0, 0, 0, 0.1f}) && m::UnseenArmJoint(5, {0, 0, 0, 0.49f}));
  CHECK(!m::UnseenArmJoint(7, {0, 0, 0, 0.5f}) && !m::UnseenArmJoint(13, {0, 0, 0, 0.1f}) &&
        !m::UnseenArmJoint(4, {0, 0, 0, 0.1f}) && !m::UnseenArmJoint(3, {0, 0, 0, 0.1f}));
  const Excursion before = Glitch(m::SkeletonResampler::kMaxSpeed), after = Glitch(m::kUnseenArmSpeed);
  std::printf("unseen hand's one-packet guess 0.6 m away: moved %.3f m before fix 305, %.3f m with it "
              "(a seen hand %.3f m, an unseen knee %.3f m)\n", before.hand, after.hand, after.seen_hand, after.leg);
  CHECK(before.hand > 0.34f);
  CHECK(after.hand <= m::kUnseenArmSpeed * 0.05f + 1e-3f);
  CHECK(std::fabs(after.seen_hand - before.seen_hand) < 1e-5f && after.seen_hand > 0.34f);
  CHECK(std::fabs(after.leg - before.leg) < 1e-5f);
  {  // the counts: an unseen move capped at 3 m/s is counted apart from the 7 m/s ones
    const auto t0 = clock_type::time_point{} + std::chrono::hours(1);
    m::SkeletonResampler r;
    r.unseen_arm_speed = m::kUnseenArmSpeed;
    m::Frame a = Pointing(0.3f, 0.1f, 1), b = Pointing(0.3f, 0.1f, 2);
    a.joints[kLeftHand].confidence = b.joints[kLeftHand].confidence = 0.2f;
    b.joints[kLeftHand].x += 0.25f;  // 5 m/s over 50 ms: under 7, over 3
    r.Arrive(a, t0);
    r.Arrive(b, t0 + ms(50));
    CHECK(r.unseen_capped == 1 && r.capped == 0);
  }
}

// 3. The switch file.
void CheckSwitch() {
  namespace g = m::arm_guard;
  CHECK(g::ParseOff("off") && g::ParseOff("OFF\r\n") && g::ParseOff("\xEF\xBB\xBF" "Off") && g::ParseOff(" off # test"));
  CHECK(!g::ParseOff("on") && !g::ParseOff("offset") && !g::ParseOff("") && !g::ParseOff("of"));
  const char* path = "check-arm-guard.txt";
  std::remove(path);
  g::path_override = path;
  g::Recheck();
  CHECK(!g::Off(1000));
  { std::ofstream(path) << "off\n"; }
  CHECK(!g::Off(1500));
  CHECK(g::Off(3000));
  std::remove(path);
  g::Recheck();
  CHECK(!g::Off(3100));
  g::path_override = nullptr;
}

// 4. NormalizedSnapshot() itself.
std::string Xmp1(const m::Frame& f) {
  std::vector<uint8_t> bytes;
  m::PackXmp1(bytes, f);
  return std::string(bytes.begin(), bytes.end());
}
void CheckNormalizedSnapshot() {
  namespace g = m::arm_guard;
  const char* path = "check-arm-guard.txt";
  const char* resample_path = "check-arm-guard-resample.txt";
  std::remove(path);
  std::remove(resample_path);
  g::path_override = path;
  g::Recheck();
  m::skeleton_resample::path_override = resample_path;
  m::skeleton_resample::Recheck();
  m::SetEnabled(true);
  m::ResetBodyScale();
  CHECK(m::Receive(Xmp1(Pointing(-0.30f, 0.05f, 1, 9))) == m::Result::accepted);
  const m::Frame first = m::NormalizedSnapshot();
  std::printf("NormalizedSnapshot: an arm pointing 0.30 m backwards comes out %+.3f m\n", Forward(first, kLeftHand));
  CHECK(first.tracked && Forward(first, kLeftHand) > 0.2f && Forward(first, kRightHand) > 0.2f);
  // An unseen left forearm whose guess jumps 0.6 m sideways: held to 3 m/s over the 33 ms easing.
  m::Frame jump = Pointing(0.30f, 0.05f, 2, 9);
  for (size_t j : {size_t(5), size_t(6), kLeftHand}) {
    jump.joints[j].confidence = 0.1f;
    jump.joints[j].x += 0.6f;
  }
  CHECK(m::Receive(Xmp1(jump)) == m::Result::accepted);
  (void)m::NormalizedSnapshot();
  std::this_thread::sleep_for(ms(80));
  const m::Frame later = m::NormalizedSnapshot();
  const float sideways = later.joints[kLeftHand].x - first.joints[kLeftHand].x;
  std::printf("  an unseen hand's guess 0.6 m sideways: %.3f m after 80 ms\n", sideways);
  CHECK(sideways < m::kUnseenArmSpeed * 0.034f + 0.02f);
  auto report = m::ReportArmGuard();
  CHECK(!report.off && report.packets == 2 && report.arms_turned == 2 && report.unseen_capped >= 1);
  CHECK(m::ArmGuardLine(report).find("Virtual Kinect: arms in front of the body (fix 305) on: 2 packets, 2 arms "
                                     "pointing backwards put in front, ") == 0);
  // arm-guard.txt says off: the arm comes as the phone sent it (a new phone session: taken at once).
  // Fix 311: reset motion::SetEnabled so the new phone session replaces player 1 instead of taking player 2.
  { std::ofstream(path) << "off\n"; }
  g::Recheck();
  m::SetEnabled(false);
  m::SetEnabled(true);
  m::ResetBodyScale();
  CHECK(m::Receive(Xmp1(Pointing(-0.30f, 0.05f, 1, 10))) == m::Result::accepted);
  const m::Frame off = m::NormalizedSnapshot();
  std::printf("  arm-guard.txt off: %+.3f m\n", Forward(off, kLeftHand));
  CHECK(Forward(off, kLeftHand) < -0.2f && Forward(off, kRightHand) < -0.2f);
  report = m::ReportArmGuard();
  CHECK(report.off && report.packets == 1 && report.arms_turned == 0);
  CHECK(m::ArmGuardLine(report).find("off (arm-guard.txt says off)") != std::string::npos);
  std::remove(path);
  g::Recheck();
  g::path_override = nullptr;
  m::skeleton_resample::path_override = nullptr;
  m::skeleton_resample::Recheck();
  m::ResetBodyScale();
  m::SetEnabled(false);
}

// 5. The tree.
std::string ReadText(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
void CheckTree() {
  const std::string body = ReadText("include/xbox360ps5/body_scale.hpp");
  const std::string resample = ReadText("include/xbox360ps5/skeleton_resample.hpp");
  const std::string cam = ReadText(".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_pscam.cc");
  if (body.empty() || resample.empty() || cam.empty()) {
    std::printf("FAIL: run from an assembled tree's root\n");
    ++failures;
    return;
  }
  const size_t guard = body.find("if (guard) arm_guard_turned += uint64_t(FrontArms(body_scale.last_out, &arm_guard_state));");
  const size_t arrive = body.find("skeleton_resampler.Arrive(body_scale.last_out, pose.received,");
  CHECK(guard != std::string::npos && arrive != std::string::npos && guard < arrive);
  CHECK(body.find("skeleton_resampler.unseen_arm_speed = guard ? kUnseenArmSpeed : SkeletonResampler::kMaxSpeed;") !=
        std::string::npos);
  CHECK(resample.find("const bool unseen = UnseenArmJoint(j, to) && unseen_arm_speed < kMaxSpeed;") != std::string::npos);
  CHECK(cam.find("XELOGW(\"{}\", xbox360ps5::motion::ArmGuardLine(report));") != std::string::npos);
  CHECK(cam.find("xbox360ps5::motion::motion_recorder.Add(xbox360ps5::motion::Snapshot(),") != std::string::npos);
}

// Real recordings.
int ReportFiles(int argc, char** argv) {
  int bad = 0;
  for (int n = 1; n < argc; ++n) {
    std::ifstream in(argv[n], std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto records = m::LoadRecording(bytes.data(), bytes.size());
    if (records.empty()) {
      std::printf("%s: not a motion recording\n", argv[n]);
      ++bad;
      continue;
    }
    const auto t0 = clock_type::time_point{} + std::chrono::hours(1);
    m::SkeletonResampler line, guarded;
    guarded.unseen_arm_speed = m::kUnseenArmSpeed;
    m::BodyScaleState state;
    m::ArmGuardState arm_state;
    uint32_t sequence = 0, session = 0;
    uint64_t turned = 0;
    int64_t last_packet_ms = -1000000;
    bool gap = false;
    m::Frame prev[2];
    bool have = false;
    float largest[2] = {}, behind[2] = {};
    int unseen_frames = 0, big_steps[2] = {};
    for (const auto& record : records) {
      const auto& pose = record.pose;
      if (!pose.tracked) {
        have = false;
        continue;
      }
      if (pose.sequence != sequence || pose.session != session) {
        sequence = pose.sequence;
        session = pose.session;
        const uint32_t jumps = state.jumps;
        gap = int64_t(record.milliseconds) - last_packet_ms > m::SkeletonResampler::kGapSnapMs;
        last_packet_ms = int64_t(record.milliseconds);
        m::ObserveBody(state, pose);
        m::Frame out = m::NormalizeBody(state, pose);
        m::KeepDepthSides(state, out);
        const auto at = t0 + ms(int64_t(record.milliseconds) - 17);
        line.Arrive(out, at, state.jumps != jumps);
        turned += uint64_t(m::FrontArms(out, &arm_state));
        guarded.Arrive(out, at, state.jumps != jumps);
      }
      const m::Frame now[2] = {line.At(t0 + ms(record.milliseconds)), guarded.At(t0 + ms(record.milliseconds))};
      for (int v = 0; v < 2; ++v)
        for (size_t hand : {kLeftHand, kRightHand})
          behind[v] = std::max(behind[v], -Forward(now[v], hand));
      if (have && !gap) {  // after a gap over 500 ms the body is taken at once, as before
        for (size_t hand : {kLeftHand, kRightHand}) {
          if (now[1].joints[hand].confidence >= m::kArmSeen) continue;
          ++unseen_frames;
          for (int v = 0; v < 2; ++v) {
            const float step = m::Distance(now[v].joints[hand], prev[v].joints[hand]);
            largest[v] = std::max(largest[v], step);
            big_steps[v] += step > 0.15f;
          }
        }
      }
      prev[0] = now[0];
      prev[1] = now[1];
      have = true;
    }
    std::printf("%s: %zu frames, %llu arms pointing backwards put in front, %llu unseen arm moves capped at 3 m/s\n",
                argv[n], records.size(), (unsigned long long)turned, (unsigned long long)guarded.unseen_capped);
    std::printf("  hand furthest behind its shoulder: %.2f / %.2f m (with 303 / with 303 and 305)\n", behind[0],
                behind[1]);
    std::printf("  unseen hands: %d frames, steps over 0.15 m per game frame %d / %d, largest %.3f / %.3f m\n",
                unseen_frames, big_steps[0], big_steps[1], largest[0], largest[1]);
  }
  return bad ? 1 : 0;
}

int main(int argc, char** argv) {
  if (argc > 1) return ReportFiles(argc, argv);
  CheckFrontArms();
  CheckUnseenArms();
  CheckSwitch();
  CheckNormalizedSnapshot();
  CheckTree();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-arm-guard: all passed\n");
  return 0;
}
#endif
