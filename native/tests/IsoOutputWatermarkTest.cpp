// Platform phase 2, Task 8: the trial output watermark on each ISO feed.
//
// The golden below was captured on the tree BEFORE the ISO watermark existed
// (commit "test(core): pre-stage ISO golden ..."), through the observer seam in
// modules/IsoEncoderInputSeam.h: the exact bytes each ISO writer handed its
// encoder. A licensed ISO must stay byte-identical to it.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "modules/Interfaces.h"
#include "modules/IsoEncoderInputSeam.h"
#include "modules/Sha256.h"

#ifdef _WIN32
#include <filesystem>
#include "EncoderCapacityProbeTestSupport.h"
#endif

namespace {

namespace cm = corevideo::modules;

// SHA-256 over the encoder input of frames 0, 1 and 2 (in that order) of each
// feed, through the Media Foundation sink, captured on the pre-watermark tree.
constexpr const char* kGoldenZoom1080 = "9bba4309959506efdcf265becbe551d8a71889dc4730bf6279dc5a5c3afeb584";
constexpr const char* kGoldenZoom720 = "ecc0b14aad57dcd66188a27bb05d0186aa30b311c8293fc752f3731e2f39898d";
constexpr const char* kGoldenCaptureBgra = "de96fc19260ff3ede8642269b40487a0b016186cc0ece7fe10e171dd757e428a";

constexpr int kFrames = 3;

std::string hex(const std::array<uint8_t, 32>& digest) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const auto byte : digest) { out.push_back(digits[byte >> 4]); out.push_back(digits[byte & 15]); }
  return out;
}

std::string sha(const std::vector<uint8_t>& bytes) {
  return hex(cm::hashing::sha256(bytes.data(), bytes.size()));
}

// A deterministic, detailed I420 picture (so a misplaced or extra write shows).
cm::IsoSourceVideoFrame patternedI420(const std::string& sourceId, int w, int h, int64_t frameId) {
  cm::IsoSourceVideoFrame iso;
  iso.sourceId = sourceId;
  const int cw = (w + 1) / 2, ch = (h + 1) / 2;
  auto buf = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h + 2 * static_cast<size_t>(cw) * ch);
  uint8_t* y = buf->data();
  uint8_t* u = y + static_cast<size_t>(w) * h;
  uint8_t* v = u + static_cast<size_t>(cw) * ch;
  for (int r = 0; r < h; ++r)
    for (int c = 0; c < w; ++c)
      y[static_cast<size_t>(r) * w + c] = static_cast<uint8_t>(16 + ((c + 3 * r + 7 * frameId) % 220));
  for (int r = 0; r < ch; ++r)
    for (int c = 0; c < cw; ++c) {
      u[static_cast<size_t>(r) * cw + c] = static_cast<uint8_t>(16 + ((5 * c + r + frameId) % 225));
      v[static_cast<size_t>(r) * cw + c] = static_cast<uint8_t>(16 + ((c + 5 * r + 3 * frameId) % 225));
    }
  iso.frame.participantId = sourceId;
  iso.frame.i420 = buf;
  iso.frame.i420Width = w;
  iso.frame.i420Height = h;
  iso.frame.frameId = frameId;
  return iso;
}

cm::IsoSourceVideoFrame patternedBgra(const std::string& sourceId, int w, int h, int64_t frameId) {
  cm::IsoSourceVideoFrame iso;
  iso.sourceId = sourceId;
  auto buf = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h * 4);
  for (int r = 0; r < h; ++r)
    for (int c = 0; c < w; ++c) {
      uint8_t* px = buf->data() + (static_cast<size_t>(r) * w + c) * 4;
      px[0] = static_cast<uint8_t>((c + frameId) & 0xFF);
      px[1] = static_cast<uint8_t>((r * 2 + frameId) & 0xFF);
      px[2] = static_cast<uint8_t>((c + r) & 0xFF);
      px[3] = 0xFF;
    }
  iso.frame.participantId = sourceId;
  iso.frame.pixels = buf;
  iso.frame.pixelWidth = w;
  iso.frame.pixelHeight = h;
  iso.frame.pixelStride = w * 4;
  iso.frame.frameId = frameId;
  return iso;
}

// Collects every encoder input, keyed by source and frame. Installed for the
// life of one test only.
class CapturedIsoInputs final : public cm::IsoEncoderInputObserverForTest {
 public:
  struct Picture {
    cm::IsoEncoderInputFormat format = cm::IsoEncoderInputFormat::Nv12;
    int width = 0, height = 0, stride = 0;
    const uint8_t* address = nullptr;
    std::vector<uint8_t> bytes;
    int seen = 0;
  };
  CapturedIsoInputs() { cm::isoEncoderInputObserverForTest.store(this, std::memory_order_release); }
  ~CapturedIsoInputs() override { cm::isoEncoderInputObserverForTest.store(nullptr, std::memory_order_release); }
  CapturedIsoInputs(const CapturedIsoInputs&) = delete;
  CapturedIsoInputs& operator=(const CapturedIsoInputs&) = delete;

  void observe(const cm::IsoEncoderInput& input) override {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& picture = pictures_[*input.sourceId][input.frameId];
    picture.format = input.format;
    picture.width = input.width;
    picture.height = input.height;
    picture.stride = input.stride;
    picture.address = input.data;
    picture.bytes.assign(input.data, input.data + input.bytes);
    ++picture.seen;
  }

  std::map<int64_t, Picture> feed(const std::string& sourceId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = pictures_.find(sourceId);
    return it == pictures_.end() ? std::map<int64_t, Picture>{} : it->second;
  }

  // SHA-256 over frames 0..kFrames-1 in order; empty if any is missing or repeated.
  std::string feedHash(const std::string& sourceId) const {
    const auto pictures = feed(sourceId);
    std::vector<uint8_t> all;
    for (int64_t frame = 0; frame < kFrames; ++frame) {
      const auto it = pictures.find(frame);
      if (it == pictures.end() || it->second.seen != 1) return {};
      all.insert(all.end(), it->second.bytes.begin(), it->second.bytes.end());
    }
    return sha(all);
  }

 private:
  mutable std::mutex mutex_;
  std::map<std::string, std::map<int64_t, Picture>> pictures_;
};

#ifdef _WIN32
// Three ISO feeds through the real Media Foundation sink: two Zoom guests (I420
// at 1920x1080 and 1280x720, each written at its own size) and a capture camera
// (BGRA 640x360). `prepare` runs on the sink before the take (the watermark).
// Returns false when Media Foundation is unavailable.
template <typename Prepare>
bool recordThreeIsoFeeds(const char* tag, Prepare&& prepare) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = cm::createMediaFoundationEncoderSink();
  if (!encoder) return false;
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto dir = fs::temp_directory_path() / (std::string("corevideo-iso-wm-") + tag);
  fs::remove_all(dir, ec);
  cm::RecordingSessionRequest request;
  request.sessionId = std::string("iso-wm-") + tag;
  request.targetFolder = dir.string();
  request.filenamePrefix = "isowm";
  request.format = "mp4";
  request.quality = "high";
  request.width = 1280;
  request.height = 720;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  request.isoSources = {{"zoom:1", "Guest 1080", false}, {"zoom:2", "Guest 720", false},
                        {"capture:cam0", "Camera", false}};
  encoder->configureRecording(request);
  prepare(*encoder);
  encoder->start({"recording"}, {});

  cm::ProgramFrame program;
  program.width = 1280;
  program.height = 720;
  program.preview.width = 320;
  program.preview.height = 180;
  program.preview.bgra.assign(static_cast<size_t>(320) * 180 * 4, 0x40);
  for (int i = 0; i < kFrames; ++i) {
    program.frameNumber = i + 1;
    encoder->submit(program);
    encoder->submitIsoVideo({patternedI420("zoom:1", 1920, 1080, i), patternedI420("zoom:2", 1280, 720, i),
                             patternedBgra("capture:cam0", 640, 360, i)});
  }
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(dir, ec);
  return true;
}
#endif

}  // namespace

#ifdef _WIN32
TEST(IsoOutputWatermark, OffLeavesIsoBytesIdentical) {
  CapturedIsoInputs captured;
  if (!recordThreeIsoFeeds("golden", [](cm::IEncoderSink&) {})) return;  // Media Foundation unavailable
  const auto zoom1080 = captured.feedHash("zoom:1");
  const auto zoom720 = captured.feedHash("zoom:2");
  const auto capture = captured.feedHash("capture:cam0");
  std::printf("[iso-watermark-golden] zoom1080_nv12=%s zoom720_nv12=%s capture_bgra=%s\n", zoom1080.c_str(),
              zoom720.c_str(), capture.c_str());
  EXPECT_EQ(zoom1080, kGoldenZoom1080);
  EXPECT_EQ(zoom720, kGoldenZoom720);
  EXPECT_EQ(capture, kGoldenCaptureBgra);
}
#endif
