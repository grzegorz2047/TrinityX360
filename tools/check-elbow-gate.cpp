// Fix 306 (#95): the near-shoulder rule of body_scale.hpp only with the elbow raised; fix 306b:
// unless the title reads its hand reach from our pose (hand_reach_from_pose, the seam).
//
//   check-elbow-gate               run from an assembled tree's root:
//    1. a hand cursor held in front of its shoulder (elbow 0.20 m below it, forearm at the camera,
//       the hand 0.45 m in front) keeps its depth through NormalizeBody and shows in the virtual
//       depth picture in front of the body; Dragon Ball Z's hands on the shoulders (elbow raised,
//       the phone's forearm 0.38 m in front) still turn back to the shoulder; the edge: an elbow
//       0.07 m below its shoulder turns, 0.09 m below does not;
//    2. frames sampled from recordings, through the line's own steps (ObserveBody, NormalizeBody,
//       KeepDepthSides, FrontArms): 24 of the Kinect Sports menu (#95, hand cursor lost in the
//       middle): the hand in front of its shoulder and not hidden in the body of the depth
//       picture (before fix 306: 0.25-0.44 m back onto the chest); 24 of Dragon Ball Z's hands
//       on the shoulders (1.0.5_candidate_1..3): still turned back to the shoulder;
//    3. fix 306b, a title with the hand reach seam (Dragon Ball Z): the rule as on the line; the
//       hand cursor pose and 8 frames of Dragon Ball Z's push from the shoulder, wound up with
//       the elbows down (1.0.5_candidate_8), turn back to the shoulder (without the seam those
//       wound-up hands stay 0.3-0.46 m in front, past the title's 0.4 m reach);
//    4. the tree: body_scale.hpp gates the rule by the elbow's height unless the seam is bound;
//       xboxkrnl_pscam.cc clears the flag when it binds and sets it with the seam, the log lines.
//   check-elbow-gate [--seam] <file.xmr> ...  real recordings (motion-*.xmr), with the 303
//       easing too: per file the raised hand's game frames hidden in the body of the depth
//       picture, in front of it, shallow, off the body; --seam as in a title with the seam (a
//       report; fails only on a file that does not read).
#undef NDEBUG
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/arm_guard.hpp"
#include "xbox360ps5/body_scale.hpp"
#include "xbox360ps5/motion_record.hpp"
#include "xbox360ps5/skeleton_resample.hpp"
#include "xbox360ps5/virtual_depth_camera.hpp"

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

// How far a hand is in front of its own shoulder (m, + towards the camera).
float Forward(const m::Frame& f, size_t hand) {
  return f.joints[hand].z - f.joints[hand == kRightHand ? kRightShoulder : kLeftShoulder].z;
}

// The line's steps for one pose held still (40 packets: the averages settle), the last output.
m::Frame Held(m::Frame pose) {
  m::BodyScaleState state;
  m::ArmGuardState arms;
  m::Frame out;
  pose.tracked = true;
  pose.session = 7;
  for (uint32_t n = 0; n < 40; ++n) {
    pose.sequence = n + 1;
    m::ObserveBody(state, pose);
    out = m::NormalizeBody(state, pose);
    m::KeepDepthSides(state, out);
    m::FrontArms(out, &arms);
  }
  return out;
}

// The hand in the virtual depth picture, at the hand joint's pixel.
enum class Seen { not_drawn, off_body, in_front, shallow, hidden };
const char* Name(Seen s) {
  switch (s) {
    case Seen::not_drawn: return "not drawn";
    case Seen::off_body: return "off the body";
    case Seen::in_front: return "in front";
    case Seen::shallow: return "shallow";
    default: return "hidden in the body";
  }
}
Seen InPicture(const m::Frame& f, size_t hand) {
  if (f.joints[hand].confidence < .4f || f.joints[hand - 1].confidence < .4f) return Seen::not_drawn;
  std::vector<uint16_t> full, bare;
  m::VirtualDepthCamera::Render(f, full);
  m::Frame body = f;
  for (size_t j : {hand - 2, hand - 1, hand}) body.joints[j].confidence = 0;
  m::VirtualDepthCamera::Render(body, bare);
  float x, y, z;
  m::SkeletonSpace(f.joints[hand], x, y, z);
  const int px = std::clamp(int(std::lround(320 - 525 * x / z)), 0, 639);
  const int py = std::clamp(int(std::lround(240 - 525 * y / z)), 0, 479);
  const uint16_t near = full[size_t(py * 640 + px)], behind = bare[size_t(py * 640 + px)];
  if (behind == 2047) return Seen::off_body;
  const float gap = (int(behind) - int(near)) / 250.f;
  return gap >= .10f ? Seen::in_front : gap > 0 ? Seen::shallow : Seen::hidden;
}

// A standing adult (metres, around the hips, +z towards the camera), left arm down.
m::Frame Standing() {
  m::Frame f;
  for (auto& j : f.joints) j = {0, 0, 0, 0.9f};
  auto at = [&](size_t j, float x, float y, float z) { f.joints[j] = {x, y, z, 0.9f}; };
  at(0, 0, 0, 0); at(1, 0, 0.26f, 0); at(2, 0, 0.52f, 0); at(3, 0, 0.75f, 0);
  at(4, 0.18f, 0.5f, 0); at(8, -0.18f, 0.5f, 0);
  at(5, 0.2f, 0.2f, 0); at(6, 0.2f, -0.06f, 0); at(7, 0.2f, -0.14f, 0);
  at(12, 0.1f, 0, 0); at(13, 0.1f, -0.45f, 0); at(14, 0.1f, -0.85f, 0); at(15, 0.1f, -0.9f, 0.1f);
  at(16, -0.1f, 0, 0); at(17, -0.1f, -0.45f, 0); at(18, -0.1f, -0.85f, 0); at(19, -0.1f, -0.9f, 0.1f);
  return f;
}
// The right hand held out in front of its shoulder as a menu cursor: elbow down and a little
// forward, forearm up and at the camera, the hand on the shoulder in the picture.
m::Frame Cursor() {
  m::Frame f = Standing();
  f.joints[9] = {-0.25f, 0.30f, 0.20f, 0.9f};
  f.joints[10] = {-0.20f, 0.47f, 0.38f, 0.9f};
  f.joints[11] = {-0.19f, 0.50f, 0.45f, 0.9f};
  return f;
}
// Dragon Ball Z's hands on the shoulders as the phone gave them (1.0.5_candidate_1): the elbow
// out and raised, the forearm coming back to the shoulder but given in front of it.
m::Frame OnShoulder(float elbow_drop = 0.04f) {
  m::Frame f = Standing();
  f.joints[9] = {-0.40f, 0.5f - elbow_drop, 0.16f, 0.9f};
  f.joints[10] = {-0.22f, 0.52f, 0.33f, 0.9f};
  f.joints[11] = {-0.19f, 0.55f, 0.38f, 0.9f};
  return f;
}

void CheckPoses() {
  const m::Frame cursor = Held(Cursor());
  std::printf("  hand cursor: %+.2f m in front of its shoulder, %s\n", Forward(cursor, kRightHand),
              Name(InPicture(cursor, kRightHand)));
  CHECK(Forward(cursor, kRightHand) > 0.35f);
  CHECK(InPicture(cursor, kRightHand) == Seen::in_front || InPicture(cursor, kRightHand) == Seen::off_body);
  // the picture place and the other arm as before
  CHECK(std::fabs(cursor.joints[kRightHand].x - Cursor().joints[kRightHand].x) < 0.02f);
  CHECK(std::fabs(cursor.joints[kLeftHand].z - cursor.joints[kLeftShoulder].z) < 1e-3f);

  const m::Frame shoulders = Held(OnShoulder());
  std::printf("  hands on the shoulders: %+.2f m\n", Forward(shoulders, kRightHand));
  CHECK(Forward(shoulders, kRightHand) < 0.0f);
  CHECK(std::fabs(Forward(shoulders, kRightHand) - Forward(Held(OnShoulder(0.07f)), kRightHand)) < 0.03f);
  // the edge of kRaisedElbowDrop (0.08 m)
  CHECK(Forward(Held(OnShoulder(0.07f)), kRightHand) < 0.0f);
  CHECK(Forward(Held(OnShoulder(0.09f)), kRightHand) > 0.3f);
  CHECK(m::kRaisedElbowDrop == 0.08f);
}

// Frames sampled from recordings (the phone's pose as sent, joints 0-11; legs as Standing()),
// each with the side whose hand was by its shoulder in the picture with the elbow bent.
struct SampleFrame {
  int right;
  m::Joint joints[12];
};
// The Kinect Sports menu, the hand cursor lost in the middle (1.0.10-work-fix305, 2026-12-07):
// 4 frames from each of 6 recordings.
const SampleFrame kMenuCursor[] = {
    {1, {{0.029f, -0.003f, 1.166f, 1.00f}, {0.042f, 0.227f, 1.115f, 1.00f}, {0.055f, 0.458f, 1.064f, 1.00f}, {0.058f, 0.636f, 1.094f, 1.00f}, {0.200f, 0.444f, 1.035f, 1.00f}, {0.223f, 0.200f, 1.040f, 0.95f}, {0.261f, 0.014f, 1.114f, 0.98f}, {0.259f, -0.057f, 1.143f, 0.95f}, {-0.090f, 0.471f, 1.093f, 1.00f}, {-0.151f, 0.343f, 1.220f, 0.98f}, {-0.119f, 0.444f, 1.345f, 0.99f}, {-0.099f, 0.470f, 1.385f, 0.98f}}},
    {1, {{0.005f, 0.004f, 1.201f, 1.00f}, {0.026f, 0.232f, 1.150f, 1.00f}, {0.047f, 0.460f, 1.099f, 1.00f}, {0.054f, 0.640f, 1.130f, 1.00f}, {0.194f, 0.445f, 1.071f, 1.00f}, {0.212f, 0.199f, 1.077f, 0.95f}, {0.237f, 0.011f, 1.138f, 0.97f}, {0.229f, -0.059f, 1.163f, 0.93f}, {-0.100f, 0.475f, 1.126f, 1.00f}, {-0.157f, 0.348f, 1.257f, 0.98f}, {-0.111f, 0.453f, 1.367f, 0.99f}, {-0.086f, 0.480f, 1.402f, 0.98f}}},
    {1, {{-0.009f, 0.011f, 1.193f, 1.00f}, {0.004f, 0.240f, 1.144f, 1.00f}, {0.018f, 0.470f, 1.096f, 1.00f}, {0.024f, 0.651f, 1.127f, 1.00f}, {0.164f, 0.458f, 1.064f, 1.00f}, {0.185f, 0.214f, 1.064f, 0.93f}, {0.221f, 0.031f, 1.132f, 0.96f}, {0.219f, -0.038f, 1.159f, 0.92f}, {-0.129f, 0.482f, 1.127f, 1.00f}, {-0.183f, 0.347f, 1.251f, 0.98f}, {-0.149f, 0.448f, 1.349f, 0.99f}, {-0.130f, 0.475f, 1.388f, 0.98f}}},
    {1, {{-0.010f, 0.011f, 1.190f, 1.00f}, {0.004f, 0.241f, 1.140f, 1.00f}, {0.018f, 0.470f, 1.090f, 1.00f}, {0.025f, 0.651f, 1.121f, 1.00f}, {0.164f, 0.457f, 1.060f, 1.00f}, {0.185f, 0.215f, 1.060f, 0.93f}, {0.222f, 0.034f, 1.123f, 0.96f}, {0.219f, -0.035f, 1.149f, 0.92f}, {-0.129f, 0.482f, 1.120f, 1.00f}, {-0.186f, 0.348f, 1.228f, 0.98f}, {-0.152f, 0.448f, 1.409f, 0.99f}, {-0.131f, 0.476f, 1.448f, 0.98f}}},
    {0, {{0.016f, 0.007f, 1.194f, 1.00f}, {0.027f, 0.232f, 1.154f, 1.00f}, {0.038f, 0.456f, 1.112f, 1.00f}, {0.051f, 0.627f, 1.148f, 1.00f}, {0.189f, 0.446f, 1.114f, 1.00f}, {0.185f, 0.283f, 1.286f, 0.97f}, {0.112f, 0.415f, 1.427f, 0.98f}, {0.079f, 0.440f, 1.461f, 0.97f}, {-0.112f, 0.466f, 1.108f, 1.00f}, {-0.194f, 0.247f, 1.125f, 0.92f}, {-0.250f, 0.173f, 1.313f, 0.91f}, {-0.256f, 0.150f, 1.351f, 0.86f}}},
    {1, {{0.012f, 0.006f, 1.167f, 1.00f}, {0.031f, 0.234f, 1.113f, 1.00f}, {0.050f, 0.462f, 1.060f, 1.00f}, {0.056f, 0.638f, 1.089f, 1.00f}, {0.191f, 0.442f, 1.024f, 1.00f}, {0.204f, 0.205f, 1.020f, 0.93f}, {0.247f, 0.033f, 1.081f, 0.97f}, {0.243f, -0.039f, 1.108f, 0.93f}, {-0.091f, 0.483f, 1.095f, 1.00f}, {-0.133f, 0.352f, 1.290f, 0.96f}, {-0.124f, 0.438f, 1.482f, 0.99f}, {-0.116f, 0.455f, 1.524f, 0.98f}}},
    {1, {{0.015f, 0.000f, 1.152f, 1.00f}, {0.036f, 0.230f, 1.100f, 1.00f}, {0.056f, 0.459f, 1.047f, 1.00f}, {0.060f, 0.633f, 1.074f, 1.00f}, {0.196f, 0.437f, 1.006f, 1.00f}, {0.209f, 0.202f, 1.001f, 0.92f}, {0.252f, 0.029f, 1.065f, 0.96f}, {0.249f, -0.042f, 1.092f, 0.92f}, {-0.083f, 0.480f, 1.088f, 1.00f}, {-0.116f, 0.356f, 1.287f, 0.95f}, {-0.108f, 0.441f, 1.476f, 0.98f}, {-0.101f, 0.455f, 1.518f, 0.97f}}},
    {1, {{0.026f, 0.000f, 1.159f, 1.00f}, {0.046f, 0.229f, 1.107f, 1.00f}, {0.066f, 0.458f, 1.055f, 1.00f}, {0.071f, 0.633f, 1.085f, 1.00f}, {0.207f, 0.439f, 1.023f, 1.00f}, {0.220f, 0.204f, 1.021f, 0.93f}, {0.259f, 0.029f, 1.077f, 0.96f}, {0.256f, -0.043f, 1.103f, 0.93f}, {-0.074f, 0.477f, 1.088f, 1.00f}, {-0.123f, 0.347f, 1.281f, 0.95f}, {-0.128f, 0.436f, 1.472f, 0.98f}, {-0.124f, 0.455f, 1.514f, 0.97f}}},
    {1, {{0.013f, -0.003f, 1.159f, 1.00f}, {0.023f, 0.228f, 1.113f, 1.00f}, {0.033f, 0.460f, 1.067f, 1.00f}, {0.045f, 0.641f, 1.092f, 1.00f}, {0.177f, 0.440f, 1.027f, 1.00f}, {0.193f, 0.199f, 1.021f, 0.93f}, {0.243f, 0.026f, 1.067f, 0.96f}, {0.243f, -0.044f, 1.088f, 0.91f}, {-0.111f, 0.480f, 1.109f, 1.00f}, {-0.111f, 0.375f, 1.298f, 0.98f}, {-0.033f, 0.494f, 1.440f, 0.99f}, {-0.005f, 0.517f, 1.469f, 0.97f}}},
    {1, {{0.021f, -0.001f, 1.173f, 1.00f}, {0.032f, 0.232f, 1.126f, 1.00f}, {0.044f, 0.464f, 1.079f, 1.00f}, {0.051f, 0.642f, 1.105f, 1.00f}, {0.186f, 0.447f, 1.027f, 1.00f}, {0.200f, 0.204f, 1.018f, 0.91f}, {0.251f, 0.024f, 1.086f, 0.94f}, {0.251f, -0.047f, 1.116f, 0.90f}, {-0.098f, 0.481f, 1.132f, 1.00f}, {-0.116f, 0.350f, 1.311f, 0.97f}, {-0.094f, 0.427f, 1.496f, 0.99f}, {-0.088f, 0.442f, 1.539f, 0.97f}}},
    {1, {{0.019f, -0.003f, 1.166f, 1.00f}, {0.033f, 0.228f, 1.119f, 1.00f}, {0.046f, 0.459f, 1.071f, 1.00f}, {0.050f, 0.639f, 1.098f, 1.00f}, {0.187f, 0.442f, 1.025f, 1.00f}, {0.199f, 0.197f, 1.029f, 0.90f}, {0.245f, 0.017f, 1.098f, 0.96f}, {0.244f, -0.055f, 1.126f, 0.92f}, {-0.095f, 0.476f, 1.118f, 1.00f}, {-0.122f, 0.347f, 1.299f, 0.95f}, {-0.107f, 0.425f, 1.487f, 0.98f}, {-0.099f, 0.439f, 1.531f, 0.96f}}},
    {1, {{0.021f, -0.005f, 1.162f, 1.00f}, {0.034f, 0.226f, 1.117f, 1.00f}, {0.048f, 0.457f, 1.071f, 1.00f}, {0.051f, 0.638f, 1.098f, 1.00f}, {0.189f, 0.441f, 1.027f, 1.00f}, {0.201f, 0.198f, 1.026f, 0.90f}, {0.246f, 0.018f, 1.092f, 0.96f}, {0.244f, -0.054f, 1.120f, 0.92f}, {-0.093f, 0.473f, 1.116f, 1.00f}, {-0.121f, 0.340f, 1.293f, 0.95f}, {-0.106f, 0.422f, 1.479f, 0.98f}, {-0.097f, 0.438f, 1.522f, 0.96f}}},
    {1, {{0.035f, 0.004f, 1.187f, 1.00f}, {0.044f, 0.229f, 1.137f, 1.00f}, {0.054f, 0.455f, 1.086f, 1.00f}, {0.058f, 0.633f, 1.126f, 1.00f}, {0.200f, 0.449f, 1.063f, 1.00f}, {0.229f, 0.207f, 1.053f, 0.96f}, {0.267f, 0.017f, 1.123f, 0.98f}, {0.261f, -0.059f, 1.155f, 0.95f}, {-0.091f, 0.461f, 1.107f, 1.00f}, {-0.171f, 0.286f, 1.200f, 0.99f}, {-0.162f, 0.364f, 1.348f, 0.99f}, {-0.149f, 0.387f, 1.383f, 0.99f}}},
    {1, {{0.034f, 0.007f, 1.186f, 1.00f}, {0.046f, 0.233f, 1.134f, 1.00f}, {0.058f, 0.459f, 1.081f, 1.00f}, {0.062f, 0.636f, 1.120f, 1.00f}, {0.203f, 0.448f, 1.052f, 1.00f}, {0.231f, 0.207f, 1.041f, 0.95f}, {0.268f, 0.023f, 1.108f, 0.97f}, {0.262f, -0.049f, 1.139f, 0.94f}, {-0.088f, 0.470f, 1.110f, 1.00f}, {-0.159f, 0.321f, 1.221f, 0.99f}, {-0.126f, 0.409f, 1.362f, 0.99f}, {-0.106f, 0.434f, 1.399f, 0.99f}}},
    {1, {{0.035f, 0.003f, 1.175f, 1.00f}, {0.045f, 0.231f, 1.132f, 1.00f}, {0.054f, 0.459f, 1.089f, 1.00f}, {0.060f, 0.637f, 1.126f, 1.00f}, {0.201f, 0.448f, 1.054f, 1.00f}, {0.227f, 0.211f, 1.039f, 0.95f}, {0.266f, 0.026f, 1.100f, 0.97f}, {0.262f, -0.045f, 1.128f, 0.94f}, {-0.093f, 0.469f, 1.124f, 1.00f}, {-0.158f, 0.338f, 1.252f, 0.99f}, {-0.122f, 0.444f, 1.381f, 1.00f}, {-0.102f, 0.473f, 1.420f, 0.99f}}},
    {1, {{0.045f, 0.003f, 1.189f, 1.00f}, {0.056f, 0.234f, 1.155f, 1.00f}, {0.067f, 0.465f, 1.122f, 1.00f}, {0.074f, 0.646f, 1.147f, 1.00f}, {0.210f, 0.447f, 1.069f, 1.00f}, {0.227f, 0.211f, 1.056f, 0.93f}, {0.278f, 0.035f, 1.114f, 0.97f}, {0.278f, -0.034f, 1.140f, 0.94f}, {-0.077f, 0.483f, 1.174f, 1.00f}, {-0.132f, 0.418f, 1.346f, 0.99f}, {-0.098f, 0.560f, 1.518f, 1.00f}, {-0.081f, 0.590f, 1.558f, 0.99f}}},
    {1, {{0.022f, -0.001f, 1.148f, 1.00f}, {0.034f, 0.226f, 1.100f, 1.00f}, {0.045f, 0.452f, 1.052f, 1.00f}, {0.054f, 0.633f, 1.088f, 1.00f}, {0.190f, 0.444f, 1.030f, 1.00f}, {0.214f, 0.201f, 1.032f, 0.96f}, {0.250f, 0.011f, 1.111f, 0.98f}, {0.246f, -0.063f, 1.144f, 0.95f}, {-0.100f, 0.461f, 1.073f, 1.00f}, {-0.183f, 0.319f, 1.194f, 0.99f}, {-0.151f, 0.427f, 1.332f, 0.99f}, {-0.130f, 0.459f, 1.365f, 0.99f}}},
    {1, {{0.021f, -0.003f, 1.150f, 1.00f}, {0.034f, 0.224f, 1.103f, 1.00f}, {0.047f, 0.451f, 1.056f, 1.00f}, {0.057f, 0.632f, 1.092f, 1.00f}, {0.192f, 0.442f, 1.032f, 1.00f}, {0.214f, 0.200f, 1.030f, 0.95f}, {0.248f, 0.008f, 1.104f, 0.98f}, {0.243f, -0.066f, 1.136f, 0.95f}, {-0.098f, 0.461f, 1.079f, 1.00f}, {-0.179f, 0.317f, 1.184f, 0.99f}, {-0.147f, 0.422f, 1.286f, 0.99f}, {-0.127f, 0.453f, 1.319f, 0.99f}}},
    {1, {{0.020f, -0.001f, 1.140f, 1.00f}, {0.032f, 0.225f, 1.089f, 1.00f}, {0.044f, 0.451f, 1.039f, 1.00f}, {0.055f, 0.631f, 1.072f, 1.00f}, {0.190f, 0.441f, 1.016f, 1.00f}, {0.216f, 0.197f, 1.019f, 0.96f}, {0.252f, 0.011f, 1.096f, 0.98f}, {0.246f, -0.061f, 1.127f, 0.95f}, {-0.101f, 0.461f, 1.062f, 1.00f}, {-0.165f, 0.324f, 1.169f, 0.98f}, {-0.103f, 0.436f, 1.328f, 0.99f}, {-0.073f, 0.467f, 1.361f, 0.98f}}},
    {1, {{0.023f, -0.008f, 1.134f, 1.00f}, {0.030f, 0.222f, 1.091f, 1.00f}, {0.037f, 0.451f, 1.048f, 1.00f}, {0.041f, 0.628f, 1.081f, 1.00f}, {0.184f, 0.442f, 1.001f, 1.00f}, {0.213f, 0.208f, 0.994f, 0.92f}, {0.249f, 0.026f, 1.060f, 0.95f}, {0.247f, -0.044f, 1.087f, 0.90f}, {-0.111f, 0.461f, 1.094f, 1.00f}, {-0.121f, 0.341f, 1.216f, 0.99f}, {-0.045f, 0.457f, 1.394f, 0.99f}, {-0.016f, 0.485f, 1.435f, 0.98f}}},
    {0, {{0.028f, -0.004f, 1.176f, 1.00f}, {0.033f, 0.221f, 1.129f, 1.00f}, {0.038f, 0.446f, 1.083f, 1.00f}, {0.044f, 0.620f, 1.125f, 1.00f}, {0.187f, 0.446f, 1.080f, 1.00f}, {0.223f, 0.301f, 1.269f, 0.97f}, {0.277f, 0.410f, 1.450f, 0.99f}, {0.276f, 0.425f, 1.500f, 0.98f}, {-0.110f, 0.446f, 1.089f, 1.00f}, {-0.198f, 0.189f, 1.083f, 0.97f}, {-0.205f, -0.011f, 1.171f, 0.97f}, {-0.192f, -0.079f, 1.196f, 0.94f}}},
    {0, {{0.019f, -0.004f, 1.163f, 1.00f}, {0.023f, 0.219f, 1.121f, 1.00f}, {0.028f, 0.442f, 1.080f, 1.00f}, {0.023f, 0.619f, 1.109f, 1.00f}, {0.181f, 0.451f, 1.091f, 1.00f}, {0.223f, 0.340f, 1.288f, 0.99f}, {0.225f, 0.458f, 1.454f, 1.00f}, {0.213f, 0.478f, 1.497f, 0.99f}, {-0.126f, 0.432f, 1.069f, 1.00f}, {-0.197f, 0.182f, 1.050f, 0.95f}, {-0.207f, -0.020f, 1.125f, 0.92f}, {-0.193f, -0.091f, 1.144f, 0.86f}}},
    {0, {{0.021f, -0.006f, 1.179f, 1.00f}, {0.026f, 0.217f, 1.137f, 1.00f}, {0.030f, 0.441f, 1.095f, 1.00f}, {0.029f, 0.618f, 1.127f, 1.00f}, {0.185f, 0.448f, 1.094f, 1.00f}, {0.231f, 0.318f, 1.277f, 0.99f}, {0.267f, 0.413f, 1.452f, 1.00f}, {0.261f, 0.427f, 1.502f, 0.99f}, {-0.125f, 0.433f, 1.096f, 1.00f}, {-0.204f, 0.180f, 1.093f, 0.97f}, {-0.208f, -0.025f, 1.182f, 0.95f}, {-0.194f, -0.094f, 1.207f, 0.91f}}},
    {0, {{0.021f, 0.000f, 1.156f, 1.00f}, {0.022f, 0.223f, 1.109f, 1.00f}, {0.023f, 0.446f, 1.062f, 1.00f}, {0.023f, 0.622f, 1.092f, 1.00f}, {0.175f, 0.455f, 1.063f, 1.00f}, {0.215f, 0.322f, 1.247f, 0.99f}, {0.210f, 0.417f, 1.421f, 0.99f}, {0.193f, 0.430f, 1.467f, 0.99f}, {-0.128f, 0.437f, 1.060f, 1.00f}, {-0.196f, 0.186f, 1.056f, 0.94f}, {-0.203f, -0.014f, 1.140f, 0.91f}, {-0.190f, -0.081f, 1.163f, 0.85f}}},
};
// Dragon Ball Z, hands on the shoulders (1.0.5_candidate_1, 2 and 3): 8 frames from each of 3
// recordings.
const SampleFrame kShouldersDbz[] = {
    {1, {{0.062f, 0.194f, -1.300f, 1.00f}, {0.068f, 0.429f, -1.267f, 1.00f}, {0.074f, 0.665f, -1.229f, 1.00f}, {0.071f, 0.842f, -1.173f, 1.00f}, {0.232f, 0.666f, -1.242f, 1.00f}, {0.408f, 0.639f, -1.086f, 0.99f}, {0.333f, 0.744f, -0.885f, 0.99f}, {0.274f, 0.766f, -0.860f, 0.96f}, {-0.084f, 0.664f, -1.215f, 1.00f}, {-0.250f, 0.629f, -1.050f, 0.99f}, {-0.162f, 0.731f, -0.889f, 0.99f}, {-0.102f, 0.754f, -0.866f, 0.94f}}},
    {1, {{0.057f, 0.191f, -1.300f, 1.00f}, {0.061f, 0.429f, -1.236f, 1.00f}, {0.066f, 0.667f, -1.171f, 1.00f}, {0.065f, 0.836f, -1.128f, 1.00f}, {0.230f, 0.667f, -1.192f, 1.00f}, {0.406f, 0.658f, -1.041f, 1.00f}, {0.308f, 0.728f, -0.836f, 0.99f}, {0.248f, 0.738f, -0.809f, 0.92f}, {-0.099f, 0.667f, -1.151f, 1.00f}, {-0.273f, 0.666f, -0.995f, 1.00f}, {-0.150f, 0.719f, -0.834f, 0.97f}, {-0.081f, 0.727f, -0.811f, 0.86f}}},
    {1, {{0.055f, 0.191f, -1.300f, 1.00f}, {0.061f, 0.430f, -1.240f, 1.00f}, {0.067f, 0.669f, -1.179f, 1.00f}, {0.064f, 0.840f, -1.135f, 1.00f}, {0.230f, 0.671f, -1.197f, 1.00f}, {0.403f, 0.653f, -1.042f, 1.00f}, {0.304f, 0.719f, -0.836f, 0.99f}, {0.246f, 0.729f, -0.809f, 0.93f}, {-0.097f, 0.666f, -1.162f, 1.00f}, {-0.267f, 0.632f, -1.003f, 1.00f}, {-0.160f, 0.692f, -0.828f, 0.98f}, {-0.096f, 0.707f, -0.800f, 0.91f}}},
    {1, {{0.056f, 0.190f, -1.300f, 1.00f}, {0.062f, 0.429f, -1.247f, 1.00f}, {0.068f, 0.667f, -1.194f, 1.00f}, {0.064f, 0.840f, -1.147f, 1.00f}, {0.232f, 0.670f, -1.212f, 1.00f}, {0.403f, 0.635f, -1.060f, 1.00f}, {0.302f, 0.710f, -0.857f, 0.99f}, {0.244f, 0.724f, -0.829f, 0.94f}, {-0.095f, 0.664f, -1.176f, 1.00f}, {-0.265f, 0.618f, -1.022f, 1.00f}, {-0.158f, 0.688f, -0.850f, 0.99f}, {-0.093f, 0.706f, -0.821f, 0.93f}}},
    {1, {{0.055f, 0.190f, -1.300f, 1.00f}, {0.061f, 0.429f, -1.250f, 1.00f}, {0.066f, 0.668f, -1.200f, 1.00f}, {0.062f, 0.841f, -1.153f, 1.00f}, {0.230f, 0.671f, -1.218f, 1.00f}, {0.400f, 0.633f, -1.064f, 1.00f}, {0.299f, 0.710f, -0.862f, 0.99f}, {0.241f, 0.725f, -0.833f, 0.95f}, {-0.097f, 0.664f, -1.182f, 1.00f}, {-0.263f, 0.614f, -1.024f, 1.00f}, {-0.157f, 0.687f, -0.851f, 0.99f}, {-0.094f, 0.705f, -0.822f, 0.94f}}},
    {1, {{0.055f, 0.190f, -1.300f, 1.00f}, {0.062f, 0.429f, -1.248f, 1.00f}, {0.068f, 0.669f, -1.196f, 1.00f}, {0.063f, 0.842f, -1.149f, 1.00f}, {0.231f, 0.672f, -1.214f, 1.00f}, {0.400f, 0.633f, -1.061f, 1.00f}, {0.298f, 0.709f, -0.864f, 0.99f}, {0.240f, 0.724f, -0.836f, 0.95f}, {-0.096f, 0.665f, -1.179f, 1.00f}, {-0.264f, 0.616f, -1.023f, 1.00f}, {-0.158f, 0.687f, -0.851f, 0.99f}, {-0.094f, 0.706f, -0.822f, 0.94f}}},
    {1, {{0.055f, 0.190f, -1.300f, 1.00f}, {0.061f, 0.429f, -1.248f, 1.00f}, {0.066f, 0.668f, -1.196f, 1.00f}, {0.062f, 0.842f, -1.150f, 1.00f}, {0.230f, 0.671f, -1.215f, 1.00f}, {0.400f, 0.633f, -1.062f, 1.00f}, {0.298f, 0.711f, -0.869f, 0.99f}, {0.240f, 0.726f, -0.840f, 0.95f}, {-0.098f, 0.665f, -1.177f, 1.00f}, {-0.263f, 0.615f, -1.019f, 1.00f}, {-0.157f, 0.688f, -0.850f, 0.99f}, {-0.094f, 0.706f, -0.821f, 0.94f}}},
    {1, {{0.055f, 0.190f, -1.300f, 1.00f}, {0.060f, 0.428f, -1.249f, 1.00f}, {0.066f, 0.667f, -1.197f, 1.00f}, {0.066f, 0.841f, -1.151f, 1.00f}, {0.230f, 0.669f, -1.218f, 1.00f}, {0.398f, 0.630f, -1.065f, 1.00f}, {0.297f, 0.709f, -0.871f, 0.99f}, {0.239f, 0.726f, -0.841f, 0.95f}, {-0.099f, 0.665f, -1.176f, 1.00f}, {-0.262f, 0.615f, -1.017f, 1.00f}, {-0.154f, 0.689f, -0.850f, 0.99f}, {-0.090f, 0.709f, -0.820f, 0.93f}}},
    {1, {{-0.010f, 0.006f, -1.300f, 1.00f}, {-0.011f, 0.245f, -1.211f, 1.00f}, {-0.013f, 0.485f, -1.122f, 1.00f}, {-0.010f, 0.637f, -1.091f, 1.00f}, {0.155f, 0.479f, -1.144f, 1.00f}, {0.331f, 0.495f, -0.988f, 1.00f}, {0.206f, 0.524f, -0.814f, 0.99f}, {0.141f, 0.518f, -0.786f, 0.92f}, {-0.180f, 0.492f, -1.100f, 1.00f}, {-0.336f, 0.539f, -0.895f, 1.00f}, {-0.200f, 0.544f, -0.730f, 0.92f}, {-0.123f, 0.536f, -0.706f, 0.71f}}},
    {1, {{-0.009f, 0.005f, -1.300f, 1.00f}, {-0.013f, 0.245f, -1.209f, 1.00f}, {-0.017f, 0.485f, -1.118f, 1.00f}, {-0.014f, 0.639f, -1.082f, 1.00f}, {0.149f, 0.483f, -1.138f, 1.00f}, {0.325f, 0.493f, -0.986f, 1.00f}, {0.207f, 0.513f, -0.805f, 0.99f}, {0.141f, 0.507f, -0.776f, 0.93f}, {-0.183f, 0.488f, -1.098f, 1.00f}, {-0.352f, 0.510f, -0.906f, 1.00f}, {-0.231f, 0.522f, -0.732f, 0.96f}, {-0.159f, 0.520f, -0.708f, 0.81f}}},
    {1, {{-0.009f, 0.004f, -1.300f, 1.00f}, {-0.011f, 0.244f, -1.213f, 1.00f}, {-0.013f, 0.485f, -1.126f, 1.00f}, {-0.012f, 0.640f, -1.090f, 1.00f}, {0.152f, 0.482f, -1.146f, 1.00f}, {0.327f, 0.487f, -0.999f, 1.00f}, {0.214f, 0.515f, -0.817f, 0.99f}, {0.151f, 0.511f, -0.787f, 0.94f}, {-0.178f, 0.488f, -1.106f, 1.00f}, {-0.350f, 0.513f, -0.926f, 1.00f}, {-0.229f, 0.528f, -0.753f, 0.96f}, {-0.158f, 0.525f, -0.729f, 0.82f}}},
    {1, {{-0.009f, 0.004f, -1.300f, 1.00f}, {-0.011f, 0.244f, -1.212f, 1.00f}, {-0.013f, 0.484f, -1.123f, 1.00f}, {-0.011f, 0.640f, -1.087f, 1.00f}, {0.153f, 0.482f, -1.143f, 1.00f}, {0.329f, 0.498f, -0.997f, 1.00f}, {0.208f, 0.522f, -0.820f, 0.99f}, {0.141f, 0.516f, -0.791f, 0.94f}, {-0.178f, 0.487f, -1.104f, 1.00f}, {-0.350f, 0.509f, -0.938f, 1.00f}, {-0.234f, 0.524f, -0.764f, 0.96f}, {-0.163f, 0.522f, -0.740f, 0.83f}}},
    {1, {{-0.009f, 0.002f, -1.300f, 1.00f}, {-0.008f, 0.242f, -1.211f, 1.00f}, {-0.008f, 0.481f, -1.122f, 1.00f}, {-0.010f, 0.639f, -1.084f, 1.00f}, {0.156f, 0.481f, -1.140f, 1.00f}, {0.334f, 0.512f, -1.001f, 1.00f}, {0.204f, 0.538f, -0.837f, 0.98f}, {0.137f, 0.530f, -0.810f, 0.89f}, {-0.171f, 0.482f, -1.104f, 1.00f}, {-0.346f, 0.515f, -0.955f, 1.00f}, {-0.226f, 0.532f, -0.790f, 0.95f}, {-0.154f, 0.530f, -0.769f, 0.79f}}},
    {1, {{-0.009f, 0.002f, -1.300f, 1.00f}, {-0.009f, 0.241f, -1.211f, 1.00f}, {-0.009f, 0.481f, -1.122f, 1.00f}, {-0.012f, 0.639f, -1.084f, 1.00f}, {0.156f, 0.480f, -1.141f, 1.00f}, {0.333f, 0.509f, -1.003f, 1.00f}, {0.203f, 0.536f, -0.840f, 0.98f}, {0.135f, 0.530f, -0.815f, 0.90f}, {-0.174f, 0.481f, -1.103f, 1.00f}, {-0.347f, 0.512f, -0.950f, 1.00f}, {-0.227f, 0.530f, -0.785f, 0.95f}, {-0.153f, 0.529f, -0.762f, 0.80f}}},
    {1, {{-0.009f, 0.002f, -1.300f, 1.00f}, {-0.009f, 0.241f, -1.212f, 1.00f}, {-0.008f, 0.480f, -1.124f, 1.00f}, {-0.011f, 0.639f, -1.087f, 1.00f}, {0.156f, 0.480f, -1.142f, 1.00f}, {0.334f, 0.507f, -1.007f, 1.00f}, {0.205f, 0.537f, -0.844f, 0.99f}, {0.137f, 0.532f, -0.819f, 0.91f}, {-0.173f, 0.480f, -1.107f, 1.00f}, {-0.348f, 0.511f, -0.955f, 1.00f}, {-0.226f, 0.532f, -0.791f, 0.96f}, {-0.152f, 0.530f, -0.769f, 0.80f}}},
    {1, {{-0.009f, 0.002f, -1.300f, 1.00f}, {-0.009f, 0.240f, -1.211f, 1.00f}, {-0.009f, 0.479f, -1.122f, 1.00f}, {-0.012f, 0.638f, -1.083f, 1.00f}, {0.155f, 0.479f, -1.139f, 1.00f}, {0.333f, 0.510f, -1.004f, 1.00f}, {0.204f, 0.539f, -0.841f, 0.98f}, {0.137f, 0.533f, -0.816f, 0.89f}, {-0.174f, 0.478f, -1.104f, 1.00f}, {-0.347f, 0.504f, -0.951f, 1.00f}, {-0.222f, 0.528f, -0.788f, 0.96f}, {-0.148f, 0.529f, -0.766f, 0.80f}}},
    {1, {{-0.107f, -0.001f, 0.007f, 1.00f}, {-0.103f, 0.237f, 0.058f, 1.00f}, {-0.098f, 0.475f, 0.115f, 1.00f}, {-0.100f, 0.648f, 0.148f, 1.00f}, {0.062f, 0.470f, 0.090f, 1.00f}, {0.223f, 0.442f, 0.278f, 1.00f}, {0.141f, 0.515f, 0.473f, 0.99f}, {0.086f, 0.536f, 0.503f, 0.96f}, {-0.258f, 0.480f, 0.141f, 1.00f}, {-0.421f, 0.480f, 0.339f, 0.97f}, {-0.307f, 0.537f, 0.528f, 0.97f}, {-0.241f, 0.551f, 0.555f, 0.92f}}},
    {1, {{-0.097f, 0.005f, 0.040f, 1.00f}, {-0.093f, 0.246f, 0.093f, 1.00f}, {-0.089f, 0.486f, 0.144f, 1.00f}, {-0.089f, 0.652f, 0.179f, 1.00f}, {0.076f, 0.480f, 0.120f, 1.00f}, {0.242f, 0.433f, 0.292f, 1.00f}, {0.156f, 0.490f, 0.489f, 0.99f}, {0.101f, 0.500f, 0.520f, 0.94f}, {-0.254f, 0.493f, 0.169f, 1.00f}, {-0.407f, 0.486f, 0.363f, 1.00f}, {-0.298f, 0.535f, 0.554f, 0.98f}, {-0.234f, 0.540f, 0.582f, 0.93f}}},
    {1, {{-0.096f, 0.006f, 0.049f, 1.00f}, {-0.092f, 0.248f, 0.103f, 1.00f}, {-0.089f, 0.491f, 0.156f, 1.00f}, {-0.088f, 0.656f, 0.189f, 1.00f}, {0.078f, 0.480f, 0.129f, 1.00f}, {0.238f, 0.430f, 0.305f, 1.00f}, {0.155f, 0.488f, 0.504f, 0.99f}, {0.102f, 0.498f, 0.535f, 0.95f}, {-0.255f, 0.502f, 0.184f, 1.00f}, {-0.416f, 0.521f, 0.379f, 1.00f}, {-0.306f, 0.549f, 0.573f, 0.98f}, {-0.242f, 0.547f, 0.599f, 0.91f}}},
    {1, {{-0.096f, 0.005f, 0.070f, 1.00f}, {-0.090f, 0.247f, 0.120f, 1.00f}, {-0.084f, 0.489f, 0.169f, 1.00f}, {-0.084f, 0.657f, 0.201f, 1.00f}, {0.082f, 0.479f, 0.144f, 1.00f}, {0.239f, 0.425f, 0.314f, 1.00f}, {0.152f, 0.491f, 0.503f, 0.99f}, {0.098f, 0.504f, 0.534f, 0.94f}, {-0.251f, 0.499f, 0.194f, 1.00f}, {-0.405f, 0.494f, 0.389f, 1.00f}, {-0.297f, 0.540f, 0.581f, 0.98f}, {-0.235f, 0.543f, 0.608f, 0.92f}}},
    {1, {{-0.050f, 0.003f, 0.059f, 1.00f}, {-0.048f, 0.247f, 0.102f, 1.00f}, {-0.046f, 0.490f, 0.144f, 1.00f}, {-0.049f, 0.659f, 0.172f, 1.00f}, {0.121f, 0.484f, 0.120f, 1.00f}, {0.276f, 0.428f, 0.288f, 1.00f}, {0.184f, 0.499f, 0.473f, 0.99f}, {0.129f, 0.513f, 0.503f, 0.94f}, {-0.213f, 0.497f, 0.167f, 1.00f}, {-0.363f, 0.479f, 0.365f, 1.00f}, {-0.258f, 0.530f, 0.557f, 0.98f}, {-0.197f, 0.537f, 0.583f, 0.92f}}},
    {1, {{-0.059f, 0.003f, 0.060f, 1.00f}, {-0.058f, 0.246f, 0.110f, 1.00f}, {-0.058f, 0.489f, 0.159f, 1.00f}, {-0.062f, 0.659f, 0.187f, 1.00f}, {0.109f, 0.485f, 0.137f, 1.00f}, {0.264f, 0.435f, 0.304f, 1.00f}, {0.174f, 0.503f, 0.490f, 0.99f}, {0.121f, 0.516f, 0.520f, 0.95f}, {-0.224f, 0.492f, 0.182f, 1.00f}, {-0.372f, 0.469f, 0.383f, 1.00f}, {-0.261f, 0.517f, 0.574f, 0.98f}, {-0.197f, 0.525f, 0.601f, 0.93f}}},
    {1, {{-0.067f, 0.003f, 0.062f, 1.00f}, {-0.065f, 0.247f, 0.114f, 1.00f}, {-0.063f, 0.491f, 0.166f, 1.00f}, {-0.064f, 0.662f, 0.192f, 1.00f}, {0.104f, 0.486f, 0.144f, 1.00f}, {0.260f, 0.433f, 0.289f, 1.00f}, {0.166f, 0.503f, 0.473f, 0.99f}, {0.112f, 0.518f, 0.502f, 0.94f}, {-0.229f, 0.497f, 0.188f, 1.00f}, {-0.377f, 0.479f, 0.383f, 1.00f}, {-0.270f, 0.528f, 0.575f, 0.98f}, {-0.208f, 0.536f, 0.602f, 0.92f}}},
    {1, {{-0.069f, 0.002f, 0.067f, 1.00f}, {-0.066f, 0.246f, 0.118f, 1.00f}, {-0.064f, 0.490f, 0.169f, 1.00f}, {-0.064f, 0.660f, 0.197f, 1.00f}, {0.103f, 0.484f, 0.147f, 1.00f}, {0.257f, 0.430f, 0.289f, 1.00f}, {0.165f, 0.500f, 0.474f, 0.99f}, {0.112f, 0.515f, 0.505f, 0.94f}, {-0.230f, 0.496f, 0.191f, 1.00f}, {-0.378f, 0.476f, 0.376f, 1.00f}, {-0.268f, 0.524f, 0.569f, 0.98f}, {-0.206f, 0.531f, 0.597f, 0.92f}}},
};

// Dragon Ball Z, the push from the shoulder wound up, hands by the shoulders with the elbows
// down (1.0.5_candidate_8): 8 frames of one recording.
const SampleFrame kWindUpDbz[] = {
    {1, {{0.004f, -0.039f, -0.159f, 1.00f}, {0.007f, 0.196f, -0.167f, 1.00f}, {0.010f, 0.432f, -0.181f, 1.00f}, {0.039f, 0.598f, -0.140f, 1.00f}, {0.158f, 0.421f, -0.222f, 1.00f}, {0.154f, 0.226f, -0.124f, 0.95f}, {0.140f, 0.391f, 0.005f, 0.97f}, {0.130f, 0.433f, 0.030f, 0.94f}, {-0.138f, 0.444f, -0.143f, 1.00f}, {-0.128f, 0.254f, 0.014f, 0.95f}, {-0.063f, 0.382f, 0.169f, 0.97f}, {-0.046f, 0.423f, 0.198f, 0.94f}}},
    {1, {{0.035f, -0.027f, -0.162f, 1.00f}, {0.050f, 0.212f, -0.170f, 1.00f}, {0.064f, 0.452f, -0.177f, 1.00f}, {0.077f, 0.627f, -0.142f, 1.00f}, {0.209f, 0.437f, -0.205f, 1.00f}, {0.225f, 0.250f, -0.088f, 0.98f}, {0.221f, 0.406f, 0.028f, 0.99f}, {0.211f, 0.446f, 0.050f, 0.98f}, {-0.081f, 0.467f, -0.150f, 1.00f}, {-0.106f, 0.308f, 0.044f, 0.97f}, {-0.054f, 0.425f, 0.199f, 0.98f}, {-0.034f, 0.462f, 0.227f, 0.97f}}},
    {1, {{0.008f, -0.004f, -0.182f, 0.99f}, {-0.073f, 0.214f, -0.173f, 0.99f}, {-0.152f, 0.432f, -0.165f, 1.00f}, {-0.263f, 0.526f, -0.112f, 1.00f}, {-0.030f, 0.512f, -0.129f, 1.00f}, {0.062f, 0.335f, -0.011f, 0.99f}, {-0.087f, 0.347f, 0.089f, 0.99f}, {-0.134f, 0.349f, 0.109f, 0.96f}, {-0.270f, 0.352f, -0.201f, 1.00f}, {-0.176f, 0.173f, -0.047f, 0.82f}, {-0.255f, 0.282f, 0.115f, 0.93f}, {-0.268f, 0.317f, 0.146f, 0.89f}}},
    {0, {{-0.072f, -0.011f, -0.166f, 0.99f}, {0.011f, 0.204f, -0.197f, 0.99f}, {0.095f, 0.420f, -0.229f, 1.00f}, {0.214f, 0.511f, -0.192f, 1.00f}, {0.203f, 0.335f, -0.281f, 1.00f}, {0.134f, 0.161f, -0.162f, 0.92f}, {0.221f, 0.282f, -0.035f, 0.96f}, {0.238f, 0.319f, -0.009f, 0.92f}, {-0.013f, 0.503f, -0.177f, 1.00f}, {-0.089f, 0.356f, 0.010f, 0.96f}, {0.096f, 0.384f, 0.110f, 0.98f}, {0.155f, 0.392f, 0.122f, 0.96f}}},
    {1, {{-0.005f, -0.029f, -0.186f, 1.00f}, {-0.006f, 0.208f, -0.198f, 1.00f}, {-0.007f, 0.446f, -0.211f, 1.00f}, {-0.013f, 0.620f, -0.180f, 1.00f}, {0.139f, 0.439f, -0.238f, 1.00f}, {0.145f, 0.255f, -0.108f, 0.97f}, {0.109f, 0.411f, 0.022f, 0.99f}, {0.096f, 0.449f, 0.049f, 0.97f}, {-0.153f, 0.453f, -0.182f, 1.00f}, {-0.145f, 0.277f, 0.002f, 0.95f}, {-0.093f, 0.400f, 0.154f, 0.97f}, {-0.076f, 0.436f, 0.184f, 0.94f}}},
    {1, {{-0.005f, -0.023f, -0.223f, 1.00f}, {-0.002f, 0.213f, -0.238f, 1.00f}, {0.001f, 0.449f, -0.252f, 1.00f}, {-0.016f, 0.623f, -0.218f, 1.00f}, {0.149f, 0.442f, -0.263f, 1.00f}, {0.151f, 0.252f, -0.142f, 0.98f}, {0.129f, 0.420f, -0.012f, 0.99f}, {0.120f, 0.464f, 0.014f, 0.98f}, {-0.146f, 0.455f, -0.240f, 1.00f}, {-0.162f, 0.278f, -0.069f, 0.93f}, {-0.151f, 0.400f, 0.094f, 0.97f}, {-0.143f, 0.435f, 0.128f, 0.94f}}},
    {1, {{-0.003f, -0.044f, -0.291f, 1.00f}, {0.003f, 0.189f, -0.308f, 1.00f}, {0.009f, 0.422f, -0.325f, 1.00f}, {-0.002f, 0.593f, -0.298f, 1.00f}, {0.155f, 0.413f, -0.337f, 1.00f}, {0.157f, 0.241f, -0.196f, 0.98f}, {0.128f, 0.414f, -0.052f, 0.99f}, {0.115f, 0.456f, -0.025f, 0.97f}, {-0.137f, 0.431f, -0.314f, 1.00f}, {-0.152f, 0.276f, -0.134f, 0.93f}, {-0.125f, 0.412f, 0.014f, 0.95f}, {-0.107f, 0.450f, 0.044f, 0.91f}}},
    {1, {{-0.002f, -0.119f, -0.502f, 1.00f}, {0.003f, 0.107f, -0.535f, 1.00f}, {0.008f, 0.333f, -0.569f, 1.00f}, {0.000f, 0.501f, -0.549f, 1.00f}, {0.155f, 0.325f, -0.576f, 1.00f}, {0.160f, 0.181f, -0.403f, 0.98f}, {0.114f, 0.339f, -0.248f, 0.99f}, {0.093f, 0.375f, -0.223f, 0.97f}, {-0.138f, 0.341f, -0.562f, 1.00f}, {-0.166f, 0.212f, -0.375f, 0.92f}, {-0.128f, 0.346f, -0.242f, 0.95f}, {-0.105f, 0.384f, -0.213f, 0.90f}}},
};

m::Frame FromSample(const SampleFrame& s) {
  m::Frame f = Standing();
  // the legs hang below the phone's hips
  const m::Joint hip = s.joints[0];
  for (size_t j = 12; j < 20; ++j) f.joints[j] = {hip.x + f.joints[j].x, hip.y + f.joints[j].y, hip.z, 0.9f};
  for (size_t j = 0; j < 12; ++j) f.joints[j] = s.joints[j];
  return f;
}

void CheckSamples() {
  int cursor_front = 0, cursor_hidden = 0;
  float least = 10;
  for (const auto& s : kMenuCursor) {
    const size_t hand = s.right ? kRightHand : kLeftHand;
    const m::Frame out = Held(FromSample(s));
    least = std::min(least, Forward(out, hand));
    cursor_front += Forward(out, hand) > 0.15f;
    cursor_hidden += InPicture(out, hand) == Seen::hidden;
  }
  const int menu = int(std::size(kMenuCursor));
  std::printf("  Kinect Sports menu (%d frames): hand over 0.15 m in front %d (least %+.2f m), hidden in the body %d\n",
              menu, cursor_front, least, cursor_hidden);
  CHECK(menu == 24);
  CHECK(cursor_front == menu);
  CHECK(cursor_hidden == 0);  // under 2 %

  int turned = 0;
  for (const auto& s : kShouldersDbz) {
    const size_t hand = s.right ? kRightHand : kLeftHand;
    turned += Forward(Held(FromSample(s)), hand) < 0.15f;
  }
  const int dbz = int(std::size(kShouldersDbz));
  std::printf("  Dragon Ball Z hands on the shoulders (%d frames): turned back to the shoulder %d\n", dbz, turned);
  CHECK(dbz == 24);
  CHECK(turned >= dbz - 1);
}

// 3. Fix 306b: a title that reads its hand reach from our pose keeps the rule as it was.
void CheckSeam() {
  m::hand_reach_from_pose = true;
  const m::Frame cursor = Held(Cursor());
  std::printf("  with the seam: hand cursor %+.2f m, hands on the shoulders %+.2f m\n", Forward(cursor, kRightHand),
              Forward(Held(OnShoulder()), kRightHand));
  CHECK(Forward(cursor, kRightHand) < 0.0f);
  CHECK(Forward(Held(OnShoulder()), kRightHand) < 0.0f);
  CHECK(Forward(Held(OnShoulder(0.09f)), kRightHand) < 0.0f);
  int seam_turned = 0;
  for (const auto& s : kWindUpDbz) {
    const size_t hand = s.right ? kRightHand : kLeftHand;
    const m::Frame out = Held(FromSample(s));
    seam_turned += m::Distance(out.joints[hand], out.joints[hand - 3]) < 0.15f;
  }
  m::hand_reach_from_pose = false;
  int open = 0;
  float least = 10;
  for (const auto& s : kWindUpDbz) {
    const size_t hand = s.right ? kRightHand : kLeftHand;
    const m::Frame out = Held(FromSample(s));
    least = std::min(least, m::Distance(out.joints[hand], out.joints[hand - 3]));
    open += Forward(out, hand) > 0.25f;
  }
  const int wind = int(std::size(kWindUpDbz));
  std::printf("  Dragon Ball Z push wound up (%d frames): at the shoulder with the seam %d; without it in front %d "
              "(nearest %.2f m)\n", wind, seam_turned, open, least);
  CHECK(wind == 8);
  CHECK(seam_turned == wind);
  CHECK(open == wind);  // why the seam keeps the rule
  // a title without the seam after one with it: the gate again
  CHECK(Forward(Held(Cursor()), kRightHand) > 0.35f);
}

// 4. The tree.
std::string ReadText(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}
void CheckTree() {
  const std::string body = ReadText("include/xbox360ps5/body_scale.hpp");
  if (body.empty()) {
    std::printf("FAIL: run from an assembled tree's root\n");
    ++failures;
    return;
  }
  CHECK(body.find("ElbowDegrees(shoulder, elbow, wrist) < kBentElbowDegrees &&\n"
                  "        (hand_reach_from_pose.load(std::memory_order_relaxed) ||\n"
                  "         shoulder.y - elbow.y <= kRaisedElbowDrop * size)) {") != std::string::npos);
  const std::string cam = ReadText(".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_pscam.cc");
  const size_t bind = cam.find("void BindEstimatedHands(");
  const size_t clear = cam.find("xbox360ps5::motion::hand_reach_from_pose = false;", bind);
  const size_t none = cam.find("no hand reach seam in this executable", bind);
  const size_t set = cam.find("xbox360ps5::motion::hand_reach_from_pose = true;", bind);
  const size_t bound = cam.find("estimated hand reach fallback bound at", bind);
  CHECK(bind != std::string::npos && clear != std::string::npos && none != std::string::npos &&
        set != std::string::npos && bound != std::string::npos);
  CHECK(clear < none && none < set && set < bound);
  // set only once the seam is in place, after the last early return
  CHECK(cam.find("return;", set) > bound);
  CHECK(cam.find("phone gave it (fix 306b)") != std::string::npos);
  CHECK(cam.find("taken to the shoulder as before (fix 306b)") != std::string::npos);
}

// Real recordings: as the console gives them, the 303 easing included.
int ReportFiles(int argc, char** argv) {
  int bad = 0;
  for (int n = 1; n < argc; ++n) {
    if (std::string(argv[n]) == "--seam") {
      m::hand_reach_from_pose = true;
      continue;
    }
    std::ifstream in(argv[n], std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto records = m::LoadRecording(bytes.data(), bytes.size());
    if (records.empty()) {
      std::printf("%s: not a motion recording\n", argv[n]);
      ++bad;
      continue;
    }
    const auto t0 = clock_type::time_point{} + std::chrono::hours(1);
    m::SkeletonResampler line;
    line.unseen_arm_speed = m::kUnseenArmSpeed;
    m::BodyScaleState state;
    m::ArmGuardState arms;
    uint32_t sequence = 0, session = 0;
    bool started = false;
    int counts[5] = {};
    for (const auto& record : records) {
      const auto& pose = record.pose;
      if (!pose.tracked) continue;
      if (!started || pose.sequence != sequence || pose.session != session) {
        started = true;
        sequence = pose.sequence;
        session = pose.session;
        const uint32_t jumps = state.jumps;
        m::ObserveBody(state, pose);
        m::Frame out = m::NormalizeBody(state, pose);
        m::KeepDepthSides(state, out);
        m::FrontArms(out, &arms);
        line.Arrive(out, t0 + ms(int64_t(record.milliseconds) - 17), state.jumps != jumps);
      }
      const m::Frame now = line.At(t0 + ms(record.milliseconds));
      const size_t hand = now.joints[kRightHand].y >= now.joints[kLeftHand].y ? kRightHand : kLeftHand;
      ++counts[int(InPicture(now, hand))];
    }
    std::printf("%s: %zu frames; the raised hand in the depth picture: hidden in the body %d, in front %d, "
                "shallow %d, off the body %d, not drawn %d\n",
                argv[n], records.size(), counts[int(Seen::hidden)], counts[int(Seen::in_front)],
                counts[int(Seen::shallow)], counts[int(Seen::off_body)], counts[int(Seen::not_drawn)]);
  }
  return bad ? 1 : 0;
}

int main(int argc, char** argv) {
  if (argc > 1) return ReportFiles(argc, argv);
  CheckPoses();
  CheckSamples();
  CheckSeam();
  CheckTree();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-elbow-gate: all passed\n");
  return 0;
}
