// SPDX-License-Identifier: MIT
// Fix 214 (issue #93): smoother Kinect phone camera preview & replay stream.
//  (a) Fast fixed-point LUT PictureMosaicRgb & PictureMosaic match reference float bilinear
//      within +/-1 LSB (RGB) and +/-2 LSB (YCbCr) on gradients (160x120, 320x240, 160x90, 64x48),
//      odd RGB sizes (161x121, 17x16, as JPEG pictures may have), random noise and saturated chroma;
//  (b) PictureStore paces Wi-Fi bursts (up to kPictureQueueMax = 3 unread frames), caps the queue,
//      skips a backlog kPictureBacklogMs behind the newest (a slow reader gets the newest picture,
//      not a constant lag), keeps fix 119's out-of-order / restart / stale / unwanted rules, keeps at
//      most kPicturePoolMax spare buffers, and counts fresh / held / dropped / out of order / depth /
//      age for fix 119's 10 s line (only when the queue did anything, so fix 119's line is unchanged);
//  (c) the phone page's wiring (the behaviour runs in check-camera-picture-smooth.mjs).
#undef NDEBUG
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "xbox360ps5/camera_picture.hpp"

namespace {
namespace m = xbox360ps5::motion;

int failures = 0;
void Expect(bool cond, const char* what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

std::string MakeYuv(uint32_t width, uint32_t height, uint32_t sequence, uint8_t y_val, uint8_t cb_val, uint8_t cr_val) {
  std::string body = "XPC1";
  auto put16 = [&](uint32_t v) { body += char(v & 255); body += char((v >> 8) & 255); };
  auto put32 = [&](uint32_t v) { put16(v & 0xFFFF); put16(v >> 16); };
  put16(width); put16(height); put32(sequence); put32(0);
  body.append(size_t(width) * height, char(y_val));
  body.append(size_t(width) * height / 4, char(cb_val));
  body.append(size_t(width) * height / 4, char(cr_val));
  return body;
}

void ReferenceMosaicRgb(const uint8_t* rgb, uint32_t width, uint32_t height, std::vector<uint8_t>& out) {
  out.resize(m::kMosaicBytes);
  const float sx = float(width) / m::kMosaicWidth, sy = float(height) / m::kMosaicHeight;
  for (uint32_t y = 0; y < m::kMosaicHeight; ++y) {
    const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, float(height - 1));
    const uint32_t y0 = uint32_t(fy), y1 = std::min(y0 + 1, height - 1);
    const float ay = fy - float(y0);
    for (uint32_t x = 0; x < m::kMosaicWidth; ++x) {
      const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, float(width - 1));
      const uint32_t x0 = uint32_t(fx), x1 = std::min(x0 + 1, width - 1);
      const float ax = fx - float(x0);
      const int c = m::MosaicChannel(x, y);
      const auto at = [&](uint32_t px, uint32_t py) { return float(rgb[(size_t(py) * width + px) * 3 + c]); };
      const float top = at(x0, y0) * (1.0f - ax) + at(x1, y0) * ax;
      const float bot = at(x0, y1) * (1.0f - ax) + at(x1, y1) * ax;
      out[size_t(y) * m::kMosaicWidth + x] = uint8_t(std::clamp(top * (1.0f - ay) + bot * ay + 0.5f, 0.0f, 255.0f));
    }
  }
}

void ReferenceMosaicYuv(const m::Picture& p, std::vector<uint8_t>& out) {
  out.resize(m::kMosaicBytes);
  const float sx = float(p.width) / m::kMosaicWidth, sy = float(p.height) / m::kMosaicHeight;
  const uint32_t cw = p.width / 2, ch = p.height / 2;
  for (uint32_t y = 0; y < m::kMosaicHeight; ++y) {
    const float py = (y + 0.5f) * sy;
    for (uint32_t x = 0; x < m::kMosaicWidth; ++x) {
      const float px = (x + 0.5f) * sx;
      const float luma = m::PictureSample(p.y, p.width, p.height, px, py);
      const float cb = m::PictureSample(p.cb, cw, ch, px / 2.0f, py / 2.0f);
      const float cr = m::PictureSample(p.cr, cw, ch, px / 2.0f, py / 2.0f);
      out[size_t(y) * m::kMosaicWidth + x] = m::PictureChannel(luma, cb, cr, m::MosaicChannel(x, y));
    }
  }
}

void CheckFastMosaicEquivalence() {
  for (const auto [w, h] : {std::pair{160u, 120u}, std::pair{320u, 240u}, std::pair{160u, 90u}, std::pair{64u, 48u}}) {
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const size_t i = (size_t(y) * w + x) * 3;
        rgb[i + 0] = uint8_t((x * 255u) / (w - 1));
        rgb[i + 1] = uint8_t((y * 255u) / (h - 1));
        rgb[i + 2] = uint8_t(((x + y) * 127u) / (w + h - 2) + ((x ^ y) & 15u));
      }
    }
    std::vector<uint8_t> fast, ref;
    m::PictureMosaicRgb(rgb.data(), w, h, fast);
    ReferenceMosaicRgb(rgb.data(), w, h, ref);
    int max_diff = 0;
    for (size_t i = 0; i < m::kMosaicBytes; ++i) {
      const int d = std::abs(int(fast[i]) - int(ref[i]));
      if (d > max_diff) max_diff = d;
    }
    Expect(fast.size() == m::kMosaicBytes && max_diff <= 1, "fast RGB mosaic matches float reference within +/-1 LSB");

    // YCbCr gradient equivalence check.
    std::string body = "XPC1";
    auto put16 = [&](uint32_t v) { body += char(v & 255); body += char((v >> 8) & 255); };
    auto put32 = [&](uint32_t v) { put16(v & 0xFFFF); put16(v >> 16); };
    put16(w); put16(h); put32(1); put32(0);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x)
        body += char(uint8_t(32 + (x * 190u) / (w - 1)));
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 2; ++x)
        body += char(uint8_t(90 + (x * 70u) / std::max(1u, w / 2 - 1)));
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 2; ++x)
        body += char(uint8_t(100 + (y * 90u) / std::max(1u, h / 2 - 1)));
    m::Picture p;
    Expect(m::ParsePicture(body, p), "gradient XPC1 parses");
    m::PictureMosaic(p, fast);
    ReferenceMosaicYuv(p, ref);
    int yuv_max_diff = 0;
    for (size_t i = 0; i < m::kMosaicBytes; ++i) {
      const int d = std::abs(int(fast[i]) - int(ref[i]));
      if (d > yuv_max_diff) yuv_max_diff = d;
    }
    Expect(yuv_max_diff <= 2, "fast YCbCr mosaic matches float reference within +/-2 LSB");
  }
  std::mt19937 random(214);
  // Odd sizes (JPEG pictures may have them) and noise: every byte random.
  for (const auto [w, h] : {std::pair{161u, 121u}, std::pair{17u, 16u}, std::pair{320u, 239u}, std::pair{16u, 16u}}) {
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    for (auto& b : rgb) b = uint8_t(random());
    std::vector<uint8_t> fast, ref;
    m::PictureMosaicRgb(rgb.data(), w, h, fast);
    ReferenceMosaicRgb(rgb.data(), w, h, ref);
    int max_diff = 0;
    for (size_t i = 0; i < m::kMosaicBytes; ++i) max_diff = std::max(max_diff, std::abs(int(fast[i]) - int(ref[i])));
    Expect(fast.size() == m::kMosaicBytes && max_diff <= 1, "odd-size noisy RGB mosaic within +/-1 LSB");
  }
  // YCbCr noise with saturated chroma (0 and 255 only): the clamps at both ends.
  for (const auto [w, h] : {std::pair{160u, 120u}, std::pair{18u, 16u}}) {
    std::string body = "XPC1";
    auto put16 = [&](uint32_t v) { body += char(v & 255); body += char((v >> 8) & 255); };
    put16(w); put16(h); put16(1); put16(0); put16(0); put16(0);
    for (uint32_t n = 0; n < w * h; ++n) body += char(uint8_t(random()));
    for (uint32_t n = 0; n < w * h / 2; ++n) body += char((random() & 1) ? 255 : 0);
    m::Picture p;
    Expect(m::ParsePicture(body, p), "saturated XPC1 parses");
    std::vector<uint8_t> fast, ref;
    m::PictureMosaic(p, fast);
    ReferenceMosaicYuv(p, ref);
    int max_diff = 0;
    for (size_t i = 0; i < m::kMosaicBytes; ++i) max_diff = std::max(max_diff, std::abs(int(fast[i]) - int(ref[i])));
    Expect(max_diff <= 2, "noisy YCbCr with saturated chroma within +/-2 LSB");
  }
}

void CheckBurstPacingQueue() {
  Expect(m::kPictureQueueMax == 3, "pacing queue capacity is 3 frames");
  m::PictureStore store;
  std::vector<uint8_t> out;

  // Wi-Fi burst: 3 consecutive frames arrive within 4 ms.
  Expect(store.Publish(MakeYuv(16, 16, 10, 40, 128, 128), 1000, true) == m::PictureResult::accepted, "burst #1 accepted");
  Expect(store.Publish(MakeYuv(16, 16, 11, 80, 128, 128), 1002, true) == m::PictureResult::accepted, "burst #2 accepted");
  Expect(store.Publish(MakeYuv(16, 16, 12, 120, 128, 128), 1004, true) == m::PictureResult::accepted, "burst #3 accepted");
  Expect(store.queued() == 3, "all 3 burst frames queued instead of overwriting each other");

  // 30 Hz Copy() calls pace through all 3 frames smoothly in order.
  Expect(store.Copy(1010, true, out) && out[0] == 40, "1st game tick receives burst frame #1");
  Expect(store.queued() == 2, "2 frames remain queued");
  Expect(store.Copy(1043, true, out) && out[0] == 80, "2nd game tick receives burst frame #2");
  Expect(store.Copy(1076, true, out) && out[0] == 120, "3rd game tick receives burst frame #3");
  Expect(store.queued() == 0, "queue drained smoothly");
  // Next tick holds the last frame cleanly while waiting for the next burst.
  Expect(store.Copy(1110, true, out) && out[0] == 120, "4th tick holds last shown frame while fresh");

  // Latency cap: if 5 frames arrive without any Copy(), only the newest 3 are retained.
  for (uint32_t n = 0; n < 5; ++n) {
    Expect(store.Publish(MakeYuv(16, 16, 20 + n, uint8_t(50 + n * 20), 128, 128), 1200 + int64_t(n) * 2, true) ==
               m::PictureResult::accepted,
           "overflow burst frame accepted");
  }
  Expect(store.queued() == 3, "queue depth capped at 3 frames to bound latency");
  Expect(store.Copy(1220, true, out) && out[0] == 90, "oldest 2 overflow frames dropped; starts at seq 22 (90)");
  Expect(store.Copy(1253, true, out) && out[0] == 110, "then seq 23 (110)");
  Expect(store.Copy(1286, true, out) && out[0] == 130, "then seq 24 (130)");

  // Out-of-order frame dropped even when queue has items; restart after >= 1s resets cleanly.
  Expect(store.Publish(MakeYuv(16, 16, 30, 170, 128, 128), 1300, true) == m::PictureResult::accepted, "seq 30 queued");
  Expect(store.Publish(MakeYuv(16, 16, 29, 15, 128, 128), 1305, true) == m::PictureResult::accepted, "stale seq 29 ignored");
  Expect(store.queued() == 1, "stale seq 29 did not enter queue");
  Expect(store.Publish(MakeYuv(16, 16, 1, 210, 128, 128), 2300, true) == m::PictureResult::accepted, "restart after 1s accepted");
  Expect(store.queued() == 1, "restart cleared prior queued frame");
  Expect(store.Copy(2310, true, out) && out[0] == 210, "restart frame shown immediately");

  // Turning wanted off drops both current and queued frames.
  Expect(store.Publish(MakeYuv(16, 16, 2, 220, 128, 128), 2320, true) == m::PictureResult::accepted, "seq 2 queued");
  Expect(!store.Copy(2330, false, out), "wanted=false drops everything");
  Expect(store.queued() == 0, "queue cleared when wanted=false");
  Expect(!store.Copy(2340, true, out), "nothing left after drop");
}

void CheckBacklog() {
  Expect(m::kPictureBacklogMs == 50, "a backlog is 50 ms (1.5 colour frames at 30 Hz)");
  m::PictureStore store;
  std::vector<uint8_t> out;
  // Pictures every 33 ms, the game reads every 66 ms: shown at most one picture behind the newest.
  uint32_t seq = 1;
  int64_t worst_age = 0;
  for (int64_t t = 0; t < 2000; t += 33) {
    store.Publish(MakeYuv(16, 16, seq, uint8_t(seq), 128, 128), 1000 + t, true);
    ++seq;
    if ((t / 33) % 2 == 1) {
      const int64_t now = 1000 + t + 4;
      Expect(store.Copy(now, true, out), "slow reader gets a picture");
      // out[0] is the sequence number; picture n came at 1000 + 33 (n - 1).
      worst_age = std::max<int64_t>(worst_age, now - (1000 + 33 * (int64_t(out[0]) - 1)));
    }
  }
  Expect(worst_age <= 33 + 4, "slow reader: never more than one picture behind (a plain FIFO is two or three)");
  const m::PictureQueueStats stats = store.TakeQueueStats();
  Expect(stats.dropped_late > 0 && stats.dropped_full == 0, "the backlog is skipped as late, not pushed out as full");
  Expect(!store.TakeQueueStats().Any(), "the counters start again");

  // A burst within a few ms is still paced one per read, however slowly the game reads.
  m::PictureStore burst;
  burst.Publish(MakeYuv(16, 16, 1, 10, 128, 128), 5000, true);
  burst.Publish(MakeYuv(16, 16, 2, 20, 128, 128), 5003, true);
  burst.Publish(MakeYuv(16, 16, 3, 30, 128, 128), 5006, true);
  Expect(burst.Copy(5010, true, out) && out[0] == 10 && burst.Copy(5090, true, out) && out[0] == 20 &&
             burst.Copy(5170, true, out) && out[0] == 30,
         "a burst is shown one picture per read");
}

void CheckQueueStats() {
  m::PictureStore store;
  std::vector<uint8_t> out;
  for (uint32_t n = 1; n <= 5; ++n) store.Publish(MakeYuv(16, 16, n, uint8_t(n), 128, 128), 1000 + n, true);
  store.Publish(MakeYuv(16, 16, 2, 99, 128, 128), 1010, true);  // older than one taken
  Expect(store.Copy(1020, true, out) && out[0] == 3, "after 5 in a burst the 3 newest wait");
  Expect(store.Copy(1053, true, out) && out[0] == 4 && store.Copy(1086, true, out) && out[0] == 5,
         "then the next two");
  Expect(store.Copy(1119, true, out) && out[0] == 5, "then the last one held");
  store.Publish(MakeYuv(16, 16, 6, 6, 128, 128), 1120, true);
  store.Publish(MakeYuv(16, 16, 7, 7, 128, 128), 1190, true);  // 70 ms later: 6 is a backlog
  Expect(store.Copy(1195, true, out) && out[0] == 7, "a picture 70 ms behind the newest is skipped");
  const m::PictureQueueStats s = store.TakeQueueStats();
  Expect(s.fresh == 4 && s.held == 1 && s.dropped_full == 2 && s.dropped_late == 1 && s.out_of_order == 1 &&
             s.depth_max == 3 && s.age_max_ms == 1086 - 1005,
         "counters: 4 fresh, 1 held, 2 full, 1 late, 1 out of order, up to 3 waiting, 81 ms oldest");
  Expect(store.pooled() <= m::kPicturePoolMax && m::kPicturePoolMax == 2, "at most 2 spare mosaics kept");

  // Fix 119's 10 s line gets the queue's part only when the queue did something.
  m::PictureStats stats;
  m::PictureStore idle;
  stats.Due(1000, true, &idle);
  const std::string quiet = stats.Due(11000, true, &idle);
  Expect(!quiet.empty() && quiet.find("queue (fix 214)") == std::string::npos, "an idle queue: fix 119's line as before");
  m::PictureStore busy;
  for (uint32_t n = 1; n <= 4; ++n) busy.Publish(MakeYuv(16, 16, n, uint8_t(n), 128, 128), 20000 + n, true);
  busy.Copy(20010, true, out);
  busy.Copy(20043, true, out);
  busy.Copy(20076, true, out);
  busy.Copy(20109, true, out);
  const std::string line = stats.Due(21000, true, &busy);
  Expect(line.find("; queue (fix 214): 3 fresh, 1 held, up to 3 waiting, dropped 1 full and 0 late, 0 out of order, "
                   "shown at most 72 ms after it came") != std::string::npos,
         "the 10 s line's queue part");
  Expect(stats.Due(31000, true, &busy).find("queue (fix 214)") == std::string::npos, "the next window starts at 0");
}

void CheckTree() {
  const std::string page = Read("port/phone_camera_page.hpp");
  Expect(page.find("let picturePackChain = Promise.resolve(), lastPictureDrawn = -1;") != std::string::npos,
         "phone page declares picturePackChain to serialize canvas encode");
  Expect(page.find("await withTimeout(prevPack, PICTURE_PACK_WAIT_MS);") != std::string::npos &&
             page.find("if (video.currentTime === lastPictureDrawn) return;") != std::string::npos &&
             page.find("}), PICTURE_PACK_WAIT_MS, PICTURE_STALLED) : null;") != std::string::npos &&
             page.find("export function withTimeout(promise, ms, fallback)") != std::string::npos,
         "sendPicture bounds its waits for the picture before and for toBlob");
  Expect(page.find("const picAbort = new AbortController();") != std::string::npos &&
             page.find("setTimeout(() => picAbort.abort(), PICTURE_UPLOAD_TIMEOUT_MS);") != std::string::npos &&
             page.find("body, signal: picAbort.signal});") != std::string::npos,
         "sendPicture bounds upload wait with AbortController timeout");
  const std::string camera = Read("include/xbox360ps5/camera_picture.hpp");
  Expect(camera.find("std::string Due(int64_t now_ms, bool wanted, PictureStore* store = &picture_store)") !=
             std::string::npos,
         "fix 119's line reads the game's picture_store by default");
}

}  // namespace

int main() {
  CheckFastMosaicEquivalence();
  CheckBurstPacingQueue();
  CheckBacklog();
  CheckQueueStats();
  CheckTree();
  if (failures) {
    std::printf("check-camera-picture-smooth: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-camera-picture-smooth: ok\n");
  return 0;
}
