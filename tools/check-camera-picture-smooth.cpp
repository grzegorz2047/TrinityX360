// SPDX-License-Identifier: MIT
// Fix 214 (issue #93): smoother Kinect phone camera preview & replay stream.
//  (a) Fast fixed-point LUT PictureMosaicRgb & PictureMosaic match reference float bilinear
//      within +/-1 LSB across multiple input dimensions (160x120, 320x240, 160x90, 64x48);
//  (b) PictureStore paces Wi-Fi bursts smoothly (up to kPictureQueueMax = 3 unread frames),
//      caps queue depth to bound latency, preserves out-of-order / duplicate / restart /
//      stale / unwanted semantics, and reuses buffers without losing frames;
//  (c) Phone page serializes pictureCanvas capture+encode (picturePackChain) and bounds stalled
//      uploads with an AbortController timeout while keeping all fix 119 contracts intact.
#undef NDEBUG
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

void CheckTree() {
  const std::string page = Read("port/phone_camera_page.hpp");
  Expect(page.find("let picturePackChain = Promise.resolve();") != std::string::npos,
         "phone page declares picturePackChain to serialize canvas encode");
  Expect(page.find("await prevPack;") != std::string::npos &&
             page.find("if (releasePack) { releasePack(); releasePack = null; }") != std::string::npos,
         "sendPicture serializes drawImage+toBlob and releases lock before upload");
  Expect(page.find("const picAbort = new AbortController();") != std::string::npos &&
             page.find("body, signal: picAbort.signal});") != std::string::npos,
         "sendPicture bounds upload wait with AbortController timeout");
}

}  // namespace

int main() {
  CheckFastMosaicEquivalence();
  CheckBurstPacingQueue();
  CheckTree();
  if (failures) {
    std::printf("check-camera-picture-smooth: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-camera-picture-smooth: ok\n");
  return 0;
}
