// Host check of fix 257 (issue #111): two players with two phones
// (include/xbox360ps5/phone_slots.hpp, kinect_two_phones.hpp; research/design-v108/kinect-2-players.md,
// Plan A).
//  (a) phone_slots: one phone is player 1 whatever its session; a second phone while player 1's
//      sends is player 2; both keep their players while they send, interleaved; a phone silent for
//      more than 2 s frees its player; a new phone never takes a player another phone holds inside
//      the grace; player 2 moves up when player 1's phone is gone; a third phone is refused; the
//      log lines;
//  (b) motion::Receive: player 1's frames stay in `latest` (Snapshot, Status, the replay check as
//      before), player 2's go to `second` (SecondSnapshot) with their own replay check; a third
//      phone is refused (players_full); the frame's answer names the player; SetEnabled clears all;
//  (c) kinect_two_phones: player 2's pose normalised (fix 57) and kLaneMetres to the side; its
//      tracking IDs from 0xF01, a new one per new body, never player 1's; the guest pair after the
//      title's identify was answered (or 20 s without a question), "call identify" before, and
//      -1/FE in a title whose identify the console does not answer;
//  (d) the frame: player 1 in slot 0 exactly as before, player 2 in slot 1 with the guest pair
//      written as it is; the depth silhouette has both bodies;
//  (e) player 2's identify requests: the library's checks, on their own queue (player 1's queue
//      and its "ever asked" of 156t untouched), due after kAnswerDelayFrames frames;
//  (f) the tree: the skeleton frame writes player 2 after player 1 and logs the slot events, the
//      identify handler and the answers treat player 2 as a guest, the 156s line names both
//      bodies, the camera stop resets player 2, the console's answer to a frame carries the player
//      and keeps the re-centre and the picture for player 1, and refuses a third phone.
// A tree without fix 257 (assemble.py --skip-fix 257) has no phone_slots.hpp: nothing to check,
// unless its SOURCES.json lists fix 257 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/phone_slots.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/257-kinect-two-phones.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 257 as applied, but the tree has no xbox360ps5/phone_slots.hpp\n");
    return 1;
  }
  std::printf("skip check-kinect-two-slots (fix 257 left out of this tree)\n");
  return 0;
}
#else
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "xbox360ps5/kinect_two_phones.hpp"
#include "xbox360ps5/motion_input.hpp"
#include "xbox360ps5/nui_identity.hpp"
#include "xbox360ps5/phone_slots.hpp"
#include "xbox360ps5/virtual_skeleton.hpp"
// The depth camera (d) needs the USB Kinect path's POSIX headers: it runs on the CI's Linux, not on
// a Windows host (as in check-camera-figure.cpp).
#if __has_include(<netinet/in.h>)
#define HAVE_CAMERA 1
#define XBOX360PS5_KINECT_USB_HOST_LOG
template <typename... Args>
void XELOGW(std::string_view, const Args&...) {}
template <typename... Args>
void XELOGI(std::string_view, const Args&...) {}
#include "xbox360ps5/virtual_depth_camera.hpp"
#else
#define HAVE_CAMERA 0
#endif

namespace {
namespace m = xbox360ps5::motion;
namespace k2 = xbox360ps5::kinect_two_phones;
constexpr size_t npos = std::string::npos;

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  const std::string text = s.str();
  std::string out;  // CRLF files compared as LF
  out.reserve(text.size());
  for (size_t n = 0; n < text.size(); ++n)
    if (!(text[n] == '\r' && n + 1 < text.size() && text[n + 1] == '\n')) out += text[n];
  return out;
}
bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != npos; }
// A function's body: from its signature to the first line that is just "}".
std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == npos) return {};
  const size_t end = text.find("\n}\n", at);
  return end == npos ? std::string() : text.substr(at, end - at + 3);
}

// An XMP1 frame as the phone page packs it; every joint at (x, y, z) with confidence 0.9 when
// tracked.
std::string Packet(uint32_t sequence, uint32_t session, bool tracked, float x = 0.1f) {
  std::string bytes = "XMP1";
  auto put = [&](uint32_t v) {
    for (int n = 0; n < 4; ++n) bytes.push_back(char((v >> (8 * n)) & 0xFF));
  };
  auto putf = [&](float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    put(v);
  };
  put(sequence);
  put(session);
  put(tracked ? 1 : 0);
  for (int joint = 0; joint < 20; ++joint) {
    putf(x);
    putf(0.2f);
    putf(0.0f);
    putf(tracked ? 0.9f : 0.0f);
  }
  return bytes;
}

void CheckSlots() {
  m::PhoneSlots slots;
  m::SlotEvent e;
  // One phone: player 1, whatever its session, and again after a pause past the grace.
  Expect(slots.Assign(0xA1, 1000) == 0 && slots.Assign(0xA1, 1033) == 0, "(a) one phone is player 1");
  Expect(slots.TakeEvent(e) && e.kind == m::SlotEvent::joined && e.session == 0xA1 && e.slot == 0 && e.phones == 1 &&
             !slots.TakeEvent(e),
         "(a) one event when a phone joins, none per frame");
  Expect(m::SlotEventLine({m::SlotEvent::joined, 0xA1, 0, 1}) ==
             "Virtual Kinect: phone session 000000A1 -> player 1 (slot 0); 1 phone(s) send players now (fix 257)",
         "(a) the joined line: " + m::SlotEventLine({m::SlotEvent::joined, 0xA1, 0, 1}));
  Expect(slots.Assign(0xA1, 1033 + m::kSlotGraceMs) == 0, "(a) a phone at the edge of the grace keeps its player");
  // A second phone while player 1's still sends: player 2. Interleaved, both keep their players.
  int64_t t = 4000;
  Expect(slots.Assign(0xB2, t) == 1, "(a) a second phone is player 2");
  Expect(slots.TakeEvent(e) && e.kind == m::SlotEvent::joined && e.session == 0xB2 && e.slot == 1 && e.phones == 2,
         "(a) player 2 joined, two phones");
  bool kept = true;
  for (int n = 0; n < 200; ++n) {
    t += 16;
    kept &= slots.Assign(n % 2 ? 0xA1 : 0xB2, t) == (n % 2 ? 0 : 1);
  }
  Expect(kept && !slots.TakeEvent(e) && slots.Holders(t) == 2, "(a) interleaved phones keep their players, no events");
  // A third phone is refused while both send; its refusal is logged once.
  Expect(slots.Assign(0xC3, t) == -1 && slots.Assign(0xC3, t + 33) == -1, "(a) a third phone is refused");
  Expect(slots.TakeEvent(e) && e.kind == m::SlotEvent::refused && e.session == 0xC3 && !slots.TakeEvent(e),
         "(a) the refusal is logged once");
  Expect(Has(m::SlotEventLine(e), "phone session 000000C3 refused: two phones already send players 1 and 2 (fix 257)"),
         "(a) the refused line");
  // Player 2's phone stops: inside the grace nobody else takes player 2...
  const int64_t b_last = t;
  for (int n = 0; n < 50; ++n) {
    t += 33;
    slots.Assign(0xA1, t);
  }
  Expect(t - b_last <= m::kSlotGraceMs && slots.Assign(0xC3, t) == -1,
         "(a) a new phone does not take player 2 inside its grace");
  // ... after it, player 2 is free: the next new phone takes it.
  t = b_last + m::kSlotGraceMs + 1;
  slots.Assign(0xA1, t);
  while (slots.TakeEvent(e)) {}
  Expect(slots.Assign(0xC3, t + 1) == 1, "(a) after 2 s of silence player 2 is free for a new phone");
  // Player 1's phone stops for good: player 2 moves up and stays player 1; the returning phone
  // (or a new one) is player 2.
  const int64_t a_last = t;
  for (int n = 0; n < 80; ++n) {
    t += 33;
    slots.Assign(0xC3, t);
  }
  bool moved = false, left = false;
  while (slots.TakeEvent(e)) {
    left |= e.kind == m::SlotEvent::left && e.session == 0xA1 && e.slot == 0;
    moved |= e.kind == m::SlotEvent::moved_up && e.session == 0xC3 && e.slot == 0;
  }
  Expect(t - a_last > m::kSlotGraceMs && left && moved && slots.Session(0) == 0xC3 && slots.Session(1) == 0,
         "(a) player 1's phone gone: it left, player 2's phone is player 1");
  Expect(slots.Assign(0xC3, t + 33) == 0 && slots.Assign(0xA1, t + 40) == 1, "(a) the returning phone is player 2");
  Expect(Has(m::SlotEventLine({m::SlotEvent::moved_up, 0xC3, 0, 1}),
             "phone session 000000C3 -> player 1 (slot 0): player 1's phone sent nothing for 2000 ms (fix 257)"),
         "(a) the moved-up line");
  Expect(Has(m::SlotEventLine({m::SlotEvent::left, 0xA1, 0, 1}),
             "phone session 000000A1 left player 1 (slot 0): nothing for 2000 ms; 1 phone(s) send players now (fix 257)"),
         "(a) the left line");
  // A page reloaded within the grace (a new session) is player 2 for at most the grace, then 1.
  m::PhoneSlots reload;
  reload.Assign(0x11, 0);
  Expect(reload.Assign(0x12, 500) == 1, "(a) a reloaded page inside the grace: player 2 at first");
  Expect(reload.Assign(0x12, 2100) == 0 && reload.Session(1) == 0, "(a) ... and player 1 once the old session's grace ends");
  reload.Clear();
  Expect(reload.Holders(0) == 0 && reload.Assign(0x13, 0) == 0, "(a) Clear frees both players");
}

void CheckReceive() {
  using R = m::Result;
  m::SetEnabled(false);
  m::SetEnabled(true);
  int slot = 9;
  Expect(m::Receive(Packet(1, 0xA1, true, 0.1f), &slot) == R::accepted && slot == 0, "(b) the first phone: player 1");
  Expect(m::Receive(Packet(1, 0xB2, true, -0.3f), &slot) == R::accepted && slot == 1, "(b) the second phone: player 2");
  Expect(m::Receive(Packet(2, 0xA1, true, 0.1f)) == R::accepted && m::Receive(Packet(2, 0xB2, true, -0.3f)) == R::accepted,
         "(b) interleaved frames of both are accepted (the replay check is per phone)");
  Expect(m::Receive(Packet(2, 0xB2, true, -0.3f)) == R::replay && m::Receive(Packet(1, 0xA1, true)) == R::replay,
         "(b) a replay is refused for each phone");
  Expect(m::Receive(Packet(1, 0xC3, true), &slot) == R::players_full && slot == -1 && m::refused_third_phone == 1,
         "(b) a third phone: players_full");
  const m::Frame p1 = m::Snapshot(), p2 = m::SecondSnapshot();
  Expect(p1.session == 0xA1 && p1.sequence == 2 && p1.tracked && std::fabs(p1.joints[0].x - 0.1f) < 1e-6f,
         "(b) Snapshot is player 1's");
  Expect(p2.session == 0xB2 && p2.sequence == 2 && p2.tracked && std::fabs(p2.joints[0].x + 0.3f) < 1e-6f,
         "(b) SecondSnapshot is player 2's");
  const std::string status = m::Status();
  Expect(Has(status, "\"packets\":2,\"sequence\":2,\"phones\":2,\"second_packets\":2,\"refused_third_phone\":1"),
         "(b) the status: player 1's packets and sequence as before, the phones, player 2's packets: " + status);
  Expect(m::PlayerJson(0) == ",\"player\":1" && m::PlayerJson(1) == ",\"player\":2" && m::PlayerJson(-1).empty(),
         "(b) the frame's answer names the player");
  m::SlotEvent e;
  int joined = 0;
  while (m::TakeSlotEvent(e)) joined += e.kind == m::SlotEvent::joined;
  Expect(joined == 2, "(b) two joined events for the log");
  m::SetEnabled(false);
  m::SetEnabled(true);
  Expect(!m::Snapshot().tracked && !m::SecondSnapshot().tracked && m::second_packets == 0 &&
             Has(m::Status(), "\"phones\":0"),
         "(b) SetEnabled clears both players");
  // One phone after another (the next one past the grace is not possible to wait for here): a
  // single phone stays player 1 and its frames are in `latest`, as before.
  Expect(m::Receive(Packet(1, 0xD4, true), &slot) == R::accepted && slot == 0 && m::Snapshot().session == 0xD4 &&
             !m::SecondSnapshot().tracked,
         "(b) one phone: player 1, nothing in player 2's slot");
  m::SetEnabled(false);
}

m::Frame Person(uint32_t session, uint32_t sequence, float x) {
  m::Frame f;
  f.session = session;
  f.sequence = sequence;
  f.tracked = true;
  f.received = std::chrono::steady_clock::now();
  for (auto& j : f.joints) j = {x, 0.0f, 0.0f, 0.9f};
  // A torso and arms of an adult's size (fix 57 leaves them as they are).
  f.joints[m::kHipCentre] = {x, 0.0f, 0.0f, 0.9f};
  f.joints[m::kShoulderCentre] = {x, m::kTorsoMetres, 0.0f, 0.9f};
  return f;
}

void CheckSecondPlayer() {
  k2::ResetPose();
  const m::Frame none = k2::NormalizedPose(m::Frame{});
  Expect(!none.tracked, "(c) no second phone: no player 2");
  const m::Frame in = Person(0xB2, 5, -0.2f);
  const m::Frame out = k2::NormalizedPose(in);
  Expect(out.tracked && std::fabs(out.joints[m::kHipCentre].x - (-0.2f + k2::kLaneMetres)) < 1e-4f &&
             k2::kLaneMetres == 1.1f,
         "(c) player 2 is 1.1 m to the side of where its phone puts it");
  Expect(std::fabs(k2::NormalizedPose(in).joints[m::kHipCentre].x - out.joints[m::kHipCentre].x) < 1e-6f,
         "(c) the same frame asked again: the same pose (shifted once)");
  // Tracking IDs: from 0xF01; a body back within the grace in its session keeps its ID; another
  // session gets a new one; never one of player 1's.
  m::SkeletonIdentity p1;
  m::SkeletonIdentity p2 = k2::NewIdentity();
  const auto now = std::chrono::steady_clock::now();
  m::Frame a = Person(0xB2, 1, 0), lost;
  lost.session = 0xB2;
  const uint32_t first = p2.Update(a, false, now);
  Expect(first == 0xF01, "(c) player 2's first ID is 00000F01");
  Expect(p2.Update(lost, false, now + std::chrono::milliseconds(100)) == 0 &&
             p2.Update(a, false, now + std::chrono::milliseconds(600)) == 0xF01,
         "(c) back within the grace in its session: the same ID (fix 169)");
  m::Frame b = Person(0xE5, 1, 0);
  const uint32_t second_id = p2.Update(b, false, now + std::chrono::milliseconds(700));
  m::Frame one = Person(0xA1, 1, 0);
  std::set<uint32_t> p1_ids;
  for (int n = 0; n < 50; ++n) {
    one.session = 0xA100 + n;
    p1_ids.insert(p1.Update(one, false, now));
  }
  Expect(second_id == 0xF02 && !p1_ids.count(first) && !p1_ids.count(second_id) && *p1_ids.rbegin() < k2::kFirstTrackingId,
         "(c) a new body of player 2: a new ID; player 1's IDs never meet player 2's");
  // The guest pair.
  k2::Identity who;
  k2::See(who, 0xF01, 1000);
  Expect(k2::ForFrame(false, who, 1000).enrollment == k2::kEnrollmentCallIdentify &&
             k2::ForFrame(false, who, 60000).user_index == k2::kUserIndexNone,
         "(c) a title whose identify the console does not answer: -1, no user");
  Expect(k2::ForFrame(true, who, 1000).enrollment == k2::kEnrollmentCallIdentify, "(c) call identify before the answer");
  who.asked = true;
  Expect(k2::ForFrame(true, who, 1000 + k2::kAskWithinMs + 1).enrollment == k2::kEnrollmentCallIdentify,
         "(c) asked but not answered yet: still call identify");
  who.answered = true;
  const auto guest = k2::ForFrame(true, who, 1001);
  Expect(guest.enrollment == 0xFFFFFFFE && guest.user_index == 0xFE, "(c) answered: the guest pair");
  k2::Identity quiet;
  k2::See(quiet, 0xF02, 1000);
  Expect(k2::ForFrame(true, quiet, 1000 + k2::kAskWithinMs - 1).enrollment == k2::kEnrollmentCallIdentify &&
             k2::ForFrame(true, quiet, 1000 + k2::kAskWithinMs).enrollment == k2::kGuestEnrollment,
         "(c) never asked: the guest pair after 20 s");
  k2::See(who, 0xF03, 5000);
  Expect(who.tracking_id == 0xF03 && !who.asked && !who.answered && who.first_seen_ms == 5000,
         "(c) a new body starts its identity again");
}

uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

void CheckFrame() {
  std::vector<uint8_t> frame(m::kSkeletonFrameBytes, 0xCC), before(m::kSkeletonFrameBytes);
  const m::Frame p1 = Person(0xA1, 1, 0.0f);
  m::WriteSkeletonFrame(frame.data(), p1, 7, 233, 1, 0, 0);
  before = frame;
  const uint8_t* s0 = frame.data() + m::kSkeletonDataOffset;
  const uint8_t* s1 = s0 + m::kSkeletonDataBytes;
  Expect(U32(s0) == m::kSkeletonTracked && U32(s0 + 4) == 1 && U32(s0 + 8) == 0 && U32(s0 + 12) == 0,
         "(d) player 1 in slot 0 as before");
  Expect(U32(s1) == 0 && U32(s1 + 8) == m::kEnrollmentUnknown && U32(s1 + 12) == m::kUserIndexNone,
         "(d) one phone: slot 1 empty, as before");
  const m::Frame p2 = k2::Shifted(Person(0xB2, 1, 0.0f), k2::kLaneMetres);
  m::WriteSkeletonBody(frame.data(), k2::kSlot, p2, 0xF01, k2::kGuestEnrollment, k2::kUserIndexNone);
  Expect(std::memcmp(frame.data(), before.data(), m::kSkeletonDataOffset + m::kSkeletonDataBytes) == 0,
         "(d) player 2 leaves the header and slot 0 alone");
  Expect(U32(s1) == m::kSkeletonTracked && U32(s1 + 4) == 0xF01 && U32(s1 + 8) == 0xFFFFFFFE && U32(s1 + 12) == 0xFE,
         "(d) player 2 in slot 1: tracked, its ID, the guest pair as it is");
  auto f = [](const uint8_t* at) {
    const uint32_t bits = U32(at);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
  };
  const float x0 = f(s0 + 0x10), y0 = f(s0 + 0x14), z0 = f(s0 + 0x18);
  const float x1 = f(s1 + 0x10), y1 = f(s1 + 0x14), z1 = f(s1 + 0x18);
  Expect(std::fabs((x0 - x1) - k2::kLaneMetres) < 1e-4f && std::fabs(y0 - y1) < 1e-6f && std::fabs(z0 - z1) < 1e-6f,
         "(d) player 2's body 1.1 m beside player 1's (sensor x)");
  Expect(U32(s1 + 0x160) == m::kJointTracked, "(d) player 2's joints written");
  m::WriteSkeletonBody(frame.data(), k2::kSlot, m::Frame{}, 0xF01, k2::kGuestEnrollment, k2::kUserIndexNone);
  Expect(U32(s1) == 0 && U32(s1 + 4) == 0 && U32(s1 + 8) == m::kEnrollmentUnknown, "(d) player 2 gone: slot 1 empty");
#if HAVE_CAMERA
  // The silhouette: both bodies.
  std::vector<uint16_t> one, two;
  m::VirtualDepthCamera::Render(p1, one);
  m::VirtualDepthCamera::Render(p1, two);
  m::VirtualDepthCamera::Draw(p2, two);
  size_t px_one = 0, px_two = 0;
  for (uint16_t v : one) px_one += v != 2047;
  for (uint16_t v : two) px_two += v != 2047;
  Expect(px_one > 1000 && px_two > px_one + px_one / 2, "(d) the depth silhouette has both bodies");
  std::vector<uint16_t> again;
  m::VirtualDepthCamera::Render(p1, again);
  Expect(again == one, "(d) one phone: the silhouette as before");
#else
  std::printf("check-kinect-two-slots: the depth silhouette is checked on Linux only\n");
#endif
}

void CheckIdentify() {
  namespace ni = xbox360ps5::nui_identity;
  ni::Reset();
  k2::requests.Clear();
  Expect(k2::requests.Identify(0xF01, 1, 0x82000000, 1, 0xF01, 0) == ni::kInvalidArgument &&
             k2::requests.Identify(0xF01, 0, 0x82000000, 1, 0xF02, 0) == ni::kBodyNotTracked &&
             k2::requests.Identify(0xF01, 0, 0, 1, 0xF01, 0) == ni::kInvalidArgument,
         "(e) the library's checks: flags, a body not in the frames, no callback");
  Expect(k2::requests.Identify(0xF01, 0, 0x82000000, 1, 0xF01, 0) == ni::kPending &&
             k2::requests.Identify(0xF01, 0, 0x82000000, 1, 0xF01, 0) == ni::kPending,
         "(e) queued, and the same request again is on its way");
  Expect(!ni::ever_asked && ni::TakeDue().empty() && ni::pending.empty(),
         "(e) player 1's queue and its \"ever asked\" untouched");
  size_t frames = 0, due = 0;
  for (; frames < 40 && !due; ++frames) due = k2::requests.TakeDue().size();
  Expect(due == 1 && frames == ni::kAnswerDelayFrames, "(e) due once, after kAnswerDelayFrames frames");
  Expect(k2::requests.TakeDue().empty(), "(e) answered once");
  k2::requests.Identify(0xF01, 0, 0x82000000, 2, 0xF01, 0);
  k2::requests.Clear();
  bool none = true;
  for (int n = 0; n < 10; ++n) none &= k2::requests.TakeDue().empty();
  Expect(none, "(e) Clear drops the queue");
  ni::Reset();
}

void CheckWiring() {
  const std::string k = ".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_pscam.cc";
  const std::string ps = Read(k);
  Expect(!ps.empty(), "(f) xboxkrnl_pscam.cc read (run from the tree's root)");
  Expect(Has(ps, "#include \"xbox360ps5/kinect_two_phones.hpp\""), "(f) pscam includes kinect_two_phones.hpp");
  const std::string skel = Body(ps, "X_HRESULT SkeletonGetNextFrame(KernelState* kernel_state, uint32_t wait_ms,");
  const size_t p1 = skel.find("xbox360ps5::motion::WriteSkeletonFrame("),
               p2 = skel.find("WriteSecondPlayer(memory->TranslateVirtual(frame_ptr), bound_identify);  // fix 257"),
               events = skel.find("xbox360ps5::motion::TakeSlotEvent(slot_event)");
  Expect(p1 != npos && p2 != npos && p1 < p2 && events != npos && Has(skel, "SlotEventLine(slot_event)"),
         "(f) the skeleton frame: player 2 after player 1; the slot events logged");
  const std::string w = Body(ps, "void WriteSecondPlayer(uint8_t* frame, bool identify_bound) {");
  Expect(Has(w, "k2::Pose()") && Has(w, "g_p2_identity.Update(pose)") && Has(w, "k2::ForFrame(identify_bound, g_p2_who, now_ms)") &&
             Has(w, "xbox360ps5::motion::WriteSkeletonBody(frame, k2::kSlot, pose, tracking_id, pair.enrollment,") &&
             Has(w, "player 2's body {:08X} is in slot {} as enrollment {:X}, user {:X}"),
         "(f) WriteSecondPlayer: the pose, its own IDs, the guest pair, slot 1, the line");
  const std::string id = Body(ps, "void IdentityIdentifyHandler(cpu::ppc::PPCContext* ppc_context, KernelState* kernel_state) {");
  Expect(Has(id, "tracking_id == g_p2_live_id.load()") && Has(id, "xbox360ps5::kinect_two_phones::requests.Identify(") &&
             id.find("g_p2_live_id") < id.find("xbox360ps5::nui_identity::AllowedFlags(layout));  // fix 156q"),
         "(f) the identify handler: player 2 first, on its own queue");
  Expect(!Has(Body(ps, "void DeliverIdentityAnswers(KernelState* kernel_state, uint32_t user_index) {"), "fix 257"),
         "(f) player 1's answers as before");
  const std::string take = Body(ps, "void DeliverSecondPlayerAnswers(KernelState* kernel_state) {");
  Expect(Has(take, "xbox360ps5::kinect_two_phones::requests.TakeDue();") &&
             Has(take, "SecondPlayerAnswered(kernel_state, r, message);") && Has(take, "memory->SystemHeapFree(message);"),
         "(f) player 2's requests answered as a guest");
  Expect(Has(skel, "  DeliverSecondPlayerAnswers(kernel_state);  // fix 257: player 2's, as a guest\n") &&
             skel.find("DeliverSecondPlayerAnswers(kernel_state)") < skel.find("DeliverIdentityAnswers(kernel_state, binding.user_index);") &&
             skel.find("lock.unlock();") < skel.find("DeliverSecondPlayerAnswers(kernel_state)"),
         "(f) delivered on the title's thread, outside the lock, next to player 1's");
  const std::string guest = Body(ps, "bool SecondPlayerAnswered(KernelState* ks, const xbox360ps5::nui_identity::Request& r,");
  Expect(Has(guest, "guest.enrollment = xbox360ps5::kinect_two_phones::kGuestEnrollment;") && Has(guest, "guest.matched = false;"),
         "(f) the guest answer: kGuestEnrollment, profile not matched");
  Expect(Has(ps, "our bodies \"\n           \"{:08X} {:08X} (fix 156s, 257)\""), "(f) the 156s line names both bodies");
  const std::string stop = Body(ps, "void ShutdownCameraDevice() {");
  Expect(Has(stop, "g_p2_identity = xbox360ps5::kinect_two_phones::NewIdentity();") &&
             Has(stop, "xbox360ps5::kinect_two_phones::ResetPose();") && Has(stop, "g_p2_live_id = 0;") &&
             Has(stop, "xbox360ps5::kinect_two_phones::requests.Clear();"),
         "(f) the camera stop resets player 2");
  const std::string tls = Read("port/phone_camera_tls.cpp");
  Expect(Has(tls, "const auto result = motion::Receive(body, &slot);") &&
             Has(tls, "if (result == motion::Result::accepted && slot == 1)") &&
             Has(tls, "\"{\\\"ok\\\":true\" + motion::PlayerJson(slot) + motion::PictureJson(false) + \"}\");") &&
             Has(tls, "answer.insert(answer.size() - 1, motion::PlayerJson(slot));") &&
             Has(tls, "{\\\"error\\\":\\\"players_full\\\"}"),
         "(f) the frame's answer: the player, the re-centre and the picture for player 1, a third phone refused");
  const std::string depth = Read("include/xbox360ps5/virtual_depth_camera.hpp");
  Expect(Has(depth, "Render(emergency_pose.Overlay(NormalizedSnapshot()),depth_);\n    Draw(kinect_two_phones::Pose(),depth_);  // fix 257"),
         "(f) the depth camera draws player 2");
}

}  // namespace

int main() {
  CheckSlots();
  CheckReceive();
  CheckSecondPlayer();
  CheckFrame();
  CheckIdentify();
  CheckWiring();
  if (failures) {
    std::printf("check-kinect-two-slots: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-kinect-two-slots: ok\n");
  return 0;
}
#endif
