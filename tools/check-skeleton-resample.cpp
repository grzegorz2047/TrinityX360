// Fix 303 (#95): the phone's body between two of its packets (skeleton_resample.hpp).
//
//   check-skeleton-resample               run from an assembled tree's root:
//    1. a reach-and-pull like the #95 recording (Kinect Adventures, 2026-12-04): packets at the
//       phone's pace (50-100 ms apart, a 300 ms stall), both hands held 0.48 m forward, then
//       pulled back in two packets with a one-packet glitch 0.2 m behind the shoulders; the game
//       reads at 30 frames a second. As the line gave it (the newest packet): frames repeat while
//       the hands move, the pull is one 0.68 m step, the glitch reaches the game. Eased: no
//       frame repeats while the hands move, every step stays under 7 m/s, the pull spans at
//       least three frames, the glitch is cut, the hold is reached within one packet;
//    2. the resampler's rules: easing time 33-250 ms, a new session / a gap over 500 ms / a hip
//       jump / a depth jump taken at once, joints that come or go not eased, the speed cap
//       catching up later, no jump at a packet's arrival;
//    3. skeleton-resample.txt ("off", any case, BOM, other words keep it on);
//    4. the tree's NormalizedSnapshot() itself: two packets through motion::Receive, the second
//       0.6 m away, is eased in (the line gave the new pose at once), and given at once with
//       skeleton-resample.txt saying off;
//    5. the tree: body_scale.hpp eases every NormalizedSnapshot() reader, the recorder keeps the
//       phone's own packets, xboxkrnl_pscam.cc logs the counts.
//   check-skeleton-resample <file.xmr> ...  a real recording (motion-*.xmr from the logs folder):
//       hand depth per game frame as the game got it and eased (a report; fails only on a file
//       that does not read).
// A tree without fix 303 (assemble.py --skip-fix 303) has no skeleton_resample.hpp: nothing to
// check, unless its SOURCES.json lists fix 303 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/skeleton_resample.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/303-skeleton-resample.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 303 as applied, but the tree has no xbox360ps5/skeleton_resample.hpp\n");
    return 1;
  }
  std::printf("skip check-skeleton-resample (fix 303 left out of this tree)\n");
  return 0;
}
#else
#include <algorithm>
#include <array>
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

constexpr size_t kLeftHand = 7, kRightHand = 11, kShoulderCentre = 2;

// A standing body (metres, around the hips, +z towards the camera), both hands `forward` metres
// in front of the shoulders (the arms' joints in proportion).
m::Frame Body(float forward, uint32_t sequence, uint32_t session = 1, float hip_x = 0) {
  m::Frame f;
  f.sequence = sequence;
  f.session = session;
  f.tracked = true;
  const float y[20] = {0, 0.25f, 0.5f, 0.72f, 0.48f, 0.25f, 0.05f, -0.03f, 0.48f, 0.25f, 0.05f, -0.03f,
                       -0.05f, -0.45f, -0.85f, -0.92f, -0.05f, -0.45f, -0.85f, -0.92f};
  const float x[20] = {0, 0, 0, 0, -0.18f, -0.22f, -0.24f, -0.25f, 0.18f, 0.22f, 0.24f, 0.25f,
                       -0.1f, -0.1f, -0.1f, -0.1f, 0.1f, 0.1f, 0.1f, 0.1f};
  for (size_t j = 0; j < 20; ++j) f.joints[j] = {x[j] + hip_x, y[j], 0, 1};
  // Arm forward: the elbow takes 45 %, the wrist 85 %, the hand all of it; the arm rises to
  // shoulder height as it reaches.
  const float share[4] = {0, 0.45f, 0.85f, 1};
  const float rise = std::clamp(forward / 0.48f, 0.0f, 1.0f);
  for (size_t arm : {size_t(4), size_t(8)}) {
    for (size_t b = 1; b < 4; ++b) {
      auto& joint = f.joints[arm + b];
      joint.z = forward * share[b];
      joint.y = joint.y + (0.48f - joint.y) * rise;
    }
  }
  return f;
}

float Forward(const m::Frame& f, size_t hand) { return f.joints[hand].z - f.joints[kShoulderCentre].z; }

// 1. The #95 pattern.
struct Packet { int at_ms; float forward; };
const std::vector<Packet>& ReachAndPull() {
  // Arrival times as the #95 recording had them: 50-100 ms apart, a 300 ms stall while held.
  static const std::vector<Packet> packets = {
      {0, 0.0f},      {67, 0.0f},     {117, 0.12f},   {200, 0.30f},   {250, 0.44f},  {333, 0.48f},
      {400, 0.48f},   {467, 0.47f},   {767, 0.48f},   {833, 0.48f},   {900, 0.48f},  {967, 0.48f},
      // the pull: the glitch behind the shoulders, then down by the body
      {1033, -0.20f}, {1100, 0.05f},  {1150, 0.0f},   {1233, 0.0f},   {1300, 0.0f},  {1367, 0.0f},
  };
  return packets;
}

struct Stream {
  std::vector<float> forward;  // per game frame, left hand
  int repeats_moving = 0;      // frames equal to the one before while the packets still move
  float max_step = 0;          // largest change between two game frames, m
  float lowest_after_hold = 1; // the hands' lowest forward value once the pull started, m
  int pull_frames = 0;         // frames from the last one above 0.4 m to the first below 0.1 m
  int hold_reached_ms = -1;    // first frame time at 0.47 m or more
};

Stream Replay(bool eased) {
  const auto& packets = ReachAndPull();
  const auto t0 = clock_type::time_point{} + std::chrono::hours(1);
  m::SkeletonResampler r;
  Stream s;
  size_t next = 0;
  m::Frame newest;
  const int last_ms = packets.back().at_ms + 300;
  for (int frame = 0;; ++frame) {
    const int now_ms = 17 + frame * 100 / 3;  // 30 frames a second, between packets
    if (now_ms > last_ms) break;
    while (next < packets.size() && packets[next].at_ms <= now_ms) {
      newest = Body(packets[next].forward, uint32_t(next + 1));
      r.Arrive(newest, t0 + ms(packets[next].at_ms));
      ++next;
    }
    const m::Frame out = eased ? r.At(t0 + ms(now_ms)) : newest;
    s.forward.push_back(Forward(out, kLeftHand));
    if (s.hold_reached_ms < 0 && s.forward.back() >= 0.47f) s.hold_reached_ms = now_ms;
    if (now_ms >= 1033) s.lowest_after_hold = std::min(s.lowest_after_hold, s.forward.back());
    if (s.forward.size() > 1) {
      const float step = std::fabs(s.forward.back() - s.forward[s.forward.size() - 2]);
      s.max_step = std::max(s.max_step, step);
      // "moving": the reach (67-333 ms) and the pull (1033-1150 ms) arrive within this frame's packets
      const bool moving = (now_ms > 117 && now_ms <= 333 + 33) || (now_ms > 1033 && now_ms <= 1150 + 33);
      if (moving && step == 0) ++s.repeats_moving;
    }
  }
  int above = -1, below = -1;
  for (size_t i = 0; i < s.forward.size(); ++i) {
    const int t = 17 + int(i) * 100 / 3;
    if (t < 1000) continue;
    if (s.forward[i] > 0.4f) above = int(i);
    if (above >= 0 && below < 0 && s.forward[i] < 0.1f && int(i) > above) below = int(i);
  }
  s.pull_frames = above >= 0 && below > above ? below - above : 0;
  return s;
}

void CheckReachAndPull() {
  const Stream before = Replay(false), after = Replay(true);
  std::printf("reach and pull (#95), left hand forward per game frame (m), as the line gave it / eased:\n");
  for (size_t i = 0; i < before.forward.size(); ++i) {
    const int t = 17 + int(i) * 100 / 3;
    if (t < 80 || (t > 420 && t < 980) || t > 1300) continue;
    std::printf("  %5d ms  %+.3f  %+.3f\n", t, before.forward[i], after.forward[i]);
  }
  std::printf("  frames repeated while moving %d / %d; largest step %.2f / %.2f m; pull over %d / %d frames; "
              "lowest %.2f / %.2f m; 0.47 m reached at %d / %d ms\n",
              before.repeats_moving, after.repeats_moving, before.max_step, after.max_step, before.pull_frames,
              after.pull_frames, before.lowest_after_hold, after.lowest_after_hold, before.hold_reached_ms,
              after.hold_reached_ms);
  // As the line gave it (documents the bug this fixes).
  CHECK(before.repeats_moving >= 3);
  CHECK(before.max_step > 0.6f);
  CHECK(before.pull_frames <= 2);
  CHECK(before.lowest_after_hold <= -0.19f);
  // Eased.
  CHECK(after.repeats_moving == 0);
  CHECK(after.max_step <= m::SkeletonResampler::kMaxSpeed * 0.034f + 0.01f);
  CHECK(after.pull_frames >= 3);
  CHECK(after.lowest_after_hold > -0.05f);
  CHECK(after.hold_reached_ms >= 0 && after.hold_reached_ms <= before.hold_reached_ms + 100);
  CHECK(std::fabs(after.forward.back()) < 0.005f);  // settles where the phone says
}

// 2. The rules.
void CheckRules() {
  const auto t0 = clock_type::time_point{} + std::chrono::hours(1);
  {  // the first packet is taken as it is; nothing before it
    m::SkeletonResampler r;
    CHECK(!r.At(t0).tracked);
    r.Arrive(Body(0.3f, 1), t0);
    CHECK(std::fabs(Forward(r.At(t0), kRightHand) - 0.3f) < 1e-5f);
    CHECK(r.snapped == 1 && r.eased == 0);
  }
  {  // easing over the time since the packet before, 33-250 ms; no jump when a packet arrives
    m::SkeletonResampler r;
    r.Arrive(Body(0, 1), t0);
    r.Arrive(Body(0.2f, 2), t0 + ms(60));
    CHECK(r.ramp_ms == 60);
    CHECK(std::fabs(Forward(r.At(t0 + ms(60)), kLeftHand)) < 1e-5f);
    CHECK(std::fabs(Forward(r.At(t0 + ms(90)), kLeftHand) - 0.1f) < 1e-3f);
    CHECK(std::fabs(Forward(r.At(t0 + ms(120)), kLeftHand) - 0.2f) < 1e-5f);
    // a packet half way through: it starts from where the pose is at its arrival
    const float mid = Forward(r.At(t0 + ms(80)), kLeftHand);
    r.Arrive(Body(0.25f, 3), t0 + ms(80));
    CHECK(r.ramp_ms == 33);  // 20 ms after the last one: one game frame
    CHECK(std::fabs(Forward(r.At(t0 + ms(80)), kLeftHand) - mid) < 1e-5f);
    r.Arrive(Body(0.3f, 4), t0 + ms(480));
    CHECK(r.ramp_ms == 250);  // a stall: eased over at most 250 ms
    CHECK(r.eased == 3 && r.snapped == 1);
  }
  {  // taken at once: a new session, a gap over 500 ms, a hip jump, a depth jump of the averages
    m::SkeletonResampler r;
    r.Arrive(Body(0, 1), t0);
    r.Arrive(Body(0.2f, 1, 2), t0 + ms(50));
    CHECK(r.ramp_ms == 0 && std::fabs(Forward(r.At(t0 + ms(50)), kLeftHand) - 0.2f) < 1e-5f);
    r.Arrive(Body(0.0f, 2, 2), t0 + ms(600));
    CHECK(r.ramp_ms == 0);
    r.Arrive(Body(0.1f, 3, 2, 0.8f), t0 + ms(650));
    CHECK(r.ramp_ms == 0);
    r.Arrive(Body(0.2f, 4, 2, 0.8f), t0 + ms(700), true);
    CHECK(r.ramp_ms == 0);
    CHECK(r.snapped == 5 && r.eased == 0);
    r.Arrive(Body(0.2f, 5, 2, 0.9f), t0 + ms(750));  // 0.1 m sideways: an ordinary move
    CHECK(r.ramp_ms == 50 && r.eased == 1);
  }
  {  // the speed cap: 7 m/s, the rest comes with the next packets
    m::SkeletonResampler r;
    r.Arrive(Body(0.48f, 1), t0);
    r.Arrive(Body(-0.2f, 2), t0 + ms(50));
    const float reach = m::SkeletonResampler::kMaxSpeed * 0.05f;
    const m::Frame held = Body(0.48f, 1);
    CHECK(std::fabs(m::Distance(r.target.joints[kLeftHand], held.joints[kLeftHand]) - reach) < 1e-4f);
    CHECK(Forward(r.target, kLeftHand) > 0.48f - reach);
    CHECK(r.capped >= 2);  // both hands (and their wrists)
    r.Arrive(Body(-0.2f, 3), t0 + ms(100));
    r.Arrive(Body(-0.2f, 4), t0 + ms(150));
    CHECK(std::fabs(Forward(r.target, kLeftHand) + 0.2f) < 1e-4f);
  }
  {  // a joint that comes or goes is not eased (it would sweep from the origin)
    m::SkeletonResampler r;
    m::Frame a = Body(0, 1), b = Body(0.2f, 2);
    a.joints[kLeftHand].confidence = 0;
    r.Arrive(a, t0);
    r.Arrive(b, t0 + ms(60));
    const m::Frame mid = r.At(t0 + ms(90));
    CHECK(std::fabs(Forward(mid, kLeftHand) - 0.2f) < 1e-5f);
    CHECK(std::fabs(Forward(mid, kRightHand) - 0.1f) < 1e-3f);
    CHECK(r.capped == 0);
  }
  {  // the log line
    m::SkeletonResampleReport report;
    report.packets = 10;
    report.eased = 8;
    report.snapped = 2;
    report.capped = 3;
    report.ramp_ms_total = 480;
    const std::string on = m::SkeletonResampleLine(report);
    CHECK(on == "Virtual Kinect: skeleton between phone packets (fix 303) on: 10 packets, 8 eased in over 60 ms "
                "on average, 2 taken at once, 3 joint moves capped at 7 m/s");
    report.off = true;
    CHECK(m::SkeletonResampleLine(report).find("off (skeleton-resample.txt says off)") != std::string::npos);
  }
}

// 3. The switch file.
void CheckSwitch() {
  namespace s = m::skeleton_resample;
  CHECK(s::ParseOff("off"));
  CHECK(s::ParseOff("OFF\r\n"));
  CHECK(s::ParseOff("\xEF\xBB\xBF" "Off # the old skeleton"));
  CHECK(s::ParseOff("  off"));
  CHECK(!s::ParseOff("on"));
  CHECK(!s::ParseOff("offset"));
  CHECK(!s::ParseOff(""));
  CHECK(!s::ParseOff("of"));
  const char* path = "check-skeleton-resample.txt";
  std::remove(path);
  s::path_override = path;
  s::Recheck();
  CHECK(!s::Off(1000));
  { std::ofstream(path) << "off\n"; }
  CHECK(!s::Off(1500));  // looked at again only after 2 s
  CHECK(s::Off(3000));
  { std::ofstream(path) << "on\n"; }
  s::Recheck();
  CHECK(!s::Off(3100));
  std::remove(path);
}

// 4. NormalizedSnapshot() itself, as every reader gets it.
std::string Xmp1(const m::Frame& f) {
  std::vector<uint8_t> bytes;
  m::PackXmp1(bytes, f);
  return std::string(bytes.begin(), bytes.end());
}
void CheckNormalizedSnapshot() {
  namespace s = m::skeleton_resample;
  const char* path = "check-skeleton-resample.txt";
  std::remove(path);
  s::path_override = path;
  s::Recheck();
  m::SetEnabled(true);
  m::ResetBodyScale();
  CHECK(m::Receive(Xmp1(Body(0.0f, 1, 7))) == m::Result::accepted);
  const m::Frame first = m::NormalizedSnapshot();
  CHECK(first.tracked);
  CHECK(m::Receive(Xmp1(Body(0.6f, 2, 7))) == m::Result::accepted);
  const m::Frame second = m::NormalizedSnapshot();
  // Just after the packet came: still (nearly) where the last one was, not 0.6 m on.
  const float moved = Forward(second, kLeftHand) - Forward(first, kLeftHand);
  std::printf("NormalizedSnapshot: left hand %.3f m forward, then %.3f m just after a packet 0.6 m on\n",
              Forward(first, kLeftHand), Forward(second, kLeftHand));
  CHECK(second.tracked);
  CHECK(moved < 0.1f);
  std::this_thread::sleep_for(ms(80));
  const m::Frame later = m::NormalizedSnapshot();
  const float later_moved = Forward(later, kLeftHand) - Forward(first, kLeftHand);
  std::printf("  80 ms later: %.3f m on (the 7 m/s cap over the 33 ms easing)\n", later_moved);
  CHECK(later_moved > 0.1f && later_moved < 0.45f);
  // skeleton-resample.txt says off: the packet as it came (the body scaled, as before fix 303).
  { std::ofstream(path) << "off\n"; }
  s::Recheck();
  const m::Frame off = m::NormalizedSnapshot();
  m::BodyScaleState state;
  m::Frame raw = Body(0.0f, 1, 7);
  m::ObserveBody(state, raw);
  raw = Body(0.6f, 2, 7);
  m::ObserveBody(state, raw);
  m::Frame expected = m::NormalizeBody(state, raw);
  m::KeepDepthSides(state, expected);
  std::printf("  off: %.3f m forward (the phone's packet scaled: %.3f m)\n", Forward(off, kLeftHand),
              Forward(expected, kLeftHand));
  CHECK(std::fabs(Forward(off, kLeftHand) - Forward(m::NormalizedSnapshot(), kLeftHand)) < 1e-6f);
  CHECK(Forward(off, kLeftHand) - Forward(first, kLeftHand) > 0.45f);
  const auto report = m::ReportSkeletonResample();
  CHECK(report.off && report.packets == 2 && report.eased == 1 && report.snapped == 1);
  std::remove(path);
  s::Recheck();
  s::path_override = nullptr;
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
  const std::string cam = ReadText(".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_pscam.cc");
  if (body.empty() || cam.empty()) {
    std::printf("FAIL: run from an assembled tree's root (body_scale.hpp, xboxkrnl_pscam.cc)\n");
    ++failures;
    return;
  }
  CHECK(body.find("#include \"xbox360ps5/skeleton_resample.hpp\"") != std::string::npos);
  CHECK(body.find("skeleton_resampler.Arrive(body_scale.last_out, pose.received,") != std::string::npos);
  CHECK(body.find("return skeleton_resampler.At(now);") != std::string::npos);
  CHECK(body.find("skeleton_resampler = {};  // fix 303") != std::string::npos);
  // every game-facing reader goes through NormalizedSnapshot(); the recording keeps the packets
  CHECK(cam.find("xbox360ps5::motion::emergency_pose.Apply(\n      xbox360ps5::motion::NormalizedSnapshot(), clock::now(), &emergency);") !=
        std::string::npos);
  CHECK(cam.find("xbox360ps5::motion::motion_recorder.Add(xbox360ps5::motion::Snapshot(),") != std::string::npos);
  CHECK(cam.find("XELOGW(\"{}\", xbox360ps5::motion::SkeletonResampleLine(report));") != std::string::npos);
  const std::string depth = ReadText("include/xbox360ps5/virtual_depth_camera.hpp");
  CHECK(depth.find("emergency_pose.Overlay(NormalizedSnapshot())") != std::string::npos);
}

// A real recording: hand depth per game frame, as the game got it and eased.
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
    m::BodyScaleState state;
    m::SkeletonResampler r;
    m::Frame line;
    uint32_t sequence = 0, session = 0;
    float prev[2][2] = {};
    bool have_prev = false;
    int frames = 0, repeats[2] = {}, moving = 0;
    float max_step[2] = {}, sum_step[2] = {};
    int worst_frame = -1;
    std::vector<std::array<float, 4>> table;
    std::vector<uint32_t> times;
    for (const auto& record : records) {
      const auto& pose = record.pose;
      if (!pose.tracked) {
        have_prev = false;
        continue;
      }
      if (pose.sequence != sequence || pose.session != session) {
        sequence = pose.sequence;
        session = pose.session;
        const uint32_t jumps = state.jumps;
        m::ObserveBody(state, pose);
        line = m::NormalizeBody(state, pose);
        m::KeepDepthSides(state, line);
        // came between the game frame before and this one
        r.Arrive(line, t0 + ms(int64_t(record.milliseconds) - 17), state.jumps != jumps);
      }
      const m::Frame eased = r.At(t0 + ms(record.milliseconds));
      const float now[2][2] = {{Forward(line, kLeftHand), Forward(line, kRightHand)},
                               {Forward(eased, kLeftHand), Forward(eased, kRightHand)}};
      table.push_back({now[0][0], now[0][1], now[1][0], now[1][1]});
      times.push_back(record.milliseconds);
      if (have_prev) {
        ++frames;
        float line_step = 0;
        for (int v = 0; v < 2; ++v) {
          float step = 0;
          for (int h = 0; h < 2; ++h) step = std::max(step, std::fabs(now[v][h] - prev[v][h]));
          if (v == 0) line_step = step;
          sum_step[v] += step;
          if (step > max_step[v]) {
            max_step[v] = step;
            if (v == 0) worst_frame = int(table.size()) - 1;
          }
        }
        // a frame between two moving ones: the line repeats it, eased it moves
        (void)line_step;
        const bool hands_moving = std::fabs(now[1][0] - prev[1][0]) > 0.002f || std::fabs(now[1][1] - prev[1][1]) > 0.002f;
        if (hands_moving) {
          ++moving;
          for (int v = 0; v < 2; ++v)
            if (now[v][0] == prev[v][0] && now[v][1] == prev[v][1]) ++repeats[v];
        }
      }
      std::memcpy(prev, now, sizeof(prev));
      have_prev = true;
    }
    std::printf("%s: %zu frames over %.1f s, %u packets (%llu eased in, %llu taken at once, %llu joint moves capped)\n",
                argv[n], records.size(), records.back().milliseconds / 1000.0, unsigned(r.packets),
                (unsigned long long)r.eased, (unsigned long long)r.snapped, (unsigned long long)r.capped);
    std::printf("  hand depth step per game frame (m), as the game got it / eased: largest %.3f / %.3f, mean %.4f / %.4f\n",
                max_step[0], max_step[1], frames ? sum_step[0] / frames : 0.0f, frames ? sum_step[1] / frames : 0.0f);
    std::printf("  frames while the hands move: %d; the same pose as the frame before: %d / %d\n", moving, repeats[0],
                repeats[1]);
    if (worst_frame >= 0) {
      std::printf("  around the largest step (ms: left, right forward of the shoulders as the game got it | eased):\n");
      for (int i = std::max(0, worst_frame - 5); i < std::min(int(table.size()), worst_frame + 6); ++i)
        std::printf("    %6u  %+.3f %+.3f | %+.3f %+.3f%s\n", times[size_t(i)], table[size_t(i)][0], table[size_t(i)][1],
                    table[size_t(i)][2], table[size_t(i)][3], i == worst_frame ? "  <-" : "");
    }
  }
  return bad ? 1 : 0;
}

int main(int argc, char** argv) {
  if (argc > 1) return ReportFiles(argc, argv);
  CheckReachAndPull();
  CheckRules();
  CheckSwitch();
  CheckNormalizedSnapshot();
  CheckTree();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-skeleton-resample: all passed\n");
  return 0;
}
#endif
