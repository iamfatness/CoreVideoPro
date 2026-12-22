// Platform phase 2, Task 8: the trial output watermark on each ISO feed.
//
// The golden below was captured on the tree BEFORE the ISO watermark existed
// (commit 3d573165c "test(core): pre-watermark ISO golden through an
// encoder-input seam"), through the observer seam in
// modules/IsoEncoderInputSeam.h: the exact bytes each ISO writer handed its
// encoder. A licensed ISO must stay byte-identical to it.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "compositor/OutputWatermark.h"
#include "modules/Interfaces.h"
#include "modules/IsoEncoderInputSeam.h"
#include "modules/IsoOutputWatermark.h"
#include "modules/RecordingArtifactNaming.h"
#include "modules/Sha256.h"

#ifdef _WIN32
#include <filesystem>
#include "EncoderCapacityProbeTestSupport.h"
#endif

namespace {

namespace cm = corevideo::modules;
namespace wm = corevideo::compositor;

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

// ------------------------------------------------------------ references --
// The CPU reference for a marked I420 picture: blendI420 at the picture's own
// placement, on a copy.
std::vector<uint8_t> referenceMarkedI420(const std::vector<uint8_t>& clean, int w, int h) {
  const auto image = wm::trialWatermarkImage();
  auto out = clean;
  const int cw = (w + 1) / 2, ch = (h + 1) / 2;
  uint8_t* y = out.data();
  uint8_t* u = y + static_cast<size_t>(w) * h;
  uint8_t* v = u + static_cast<size_t>(cw) * ch;
  wm::blendI420(*image, wm::watermarkPlacement(w, h, image->width, image->height), w, h, y, w, u, cw, v, cw);
  return out;
}

// The same for NV12: de-interleave the whole picture, blendI420, re-interleave.
std::vector<uint8_t> referenceMarkedNv12(const std::vector<uint8_t>& clean, int w, int h) {
  const int cw = (w + 1) / 2, ch = (h + 1) / 2;
  const size_t ySize = static_cast<size_t>(w) * h, cSize = static_cast<size_t>(cw) * ch;
  std::vector<uint8_t> i420(ySize + 2 * cSize);
  std::copy(clean.begin(), clean.begin() + ySize, i420.begin());
  for (size_t k = 0; k < cSize; ++k) {
    i420[ySize + k] = clean[ySize + 2 * k];
    i420[ySize + cSize + k] = clean[ySize + 2 * k + 1];
  }
  const auto marked = referenceMarkedI420(i420, w, h);
  auto out = clean;
  std::copy(marked.begin(), marked.begin() + ySize, out.begin());
  for (size_t k = 0; k < cSize; ++k) {
    out[ySize + 2 * k] = marked[ySize + k];
    out[ySize + 2 * k + 1] = marked[ySize + cSize + k];
  }
  return out;
}

std::vector<uint8_t> referenceMarkedBgra(const std::vector<uint8_t>& clean, int w, int h, int stride) {
  const auto image = wm::trialWatermarkImage();
  auto out = clean;
  wm::blendBgraPremultiplied(*image, wm::watermarkPlacement(w, h, image->width, image->height), out.data(), stride, w,
                             h);
  return out;
}

size_t differingBytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  if (a.size() != b.size()) return static_cast<size_t>(-1);
  size_t n = 0;
  for (size_t k = 0; k < a.size(); ++k) n += a[k] != b[k];
  return n;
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

void resetCounters() {
  auto& counters = cm::isoWatermarkCountersForTest();
  counters.marks = 0;
  counters.bgraCopies = 0;
  counters.scratchAllocations = 0;
}

// The stub encoder's ISO path (the stub gate's coverage of the I420 stage):
// one recording session, then each batch of feeds in turn.
std::unique_ptr<cm::IEncoderSink> startedStubSink() {
  auto sink = cm::createStubRecordingEncoderSink();
  cm::RecordingSessionRequest request;
  request.sessionId = "iso-wm-stub";
  request.targetFolder = "stub";
  request.filenamePrefix = "isowm";
  request.format = "mp4";
  request.width = 1920;
  request.height = 1080;
  request.fps = 30;
  sink->configureRecording(request);
  sink->start({"recording"}, {});
  return sink;
}

#ifdef _WIN32
// Three ISO feeds through the real Media Foundation sink: two Zoom guests (I420
// at 1920x1080 and 1280x720, each written at its own size) and a capture camera
// (BGRA 640x360). `prepare` runs on the sink before the take (the watermark).
// `bgraSources` receives the capture frames' own pixel addresses.
// Returns false when Media Foundation is unavailable.
template <typename Prepare>
bool recordThreeIsoFeeds(const char* tag, Prepare&& prepare,
                         std::map<int64_t, const uint8_t*>* bgraSources = nullptr) {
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
    auto capture = patternedBgra("capture:cam0", 640, 360, i);
    if (bgraSources) (*bgraSources)[i] = capture.frame.pixels->data();
    encoder->submitIsoVideo({patternedI420("zoom:1", 1920, 1080, i), patternedI420("zoom:2", 1280, 720, i), capture});
  }
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(dir, ec);
  return true;
}

// One Zoom feed whose writer opens at 1280x720 (frame 0) and then receives
// 640x360 frames (1, 2): those are conformed to 1280x720 before the encoder.
// `between(i)` runs before frame i is submitted.
template <typename Prepare, typename Between>
bool recordConformedFeed(const char* tag, Prepare&& prepare, Between&& between) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = cm::createMediaFoundationEncoderSink();
  if (!encoder) return false;
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto dir = fs::temp_directory_path() / (std::string("corevideo-iso-wm-conform-") + tag);
  fs::remove_all(dir, ec);
  cm::RecordingSessionRequest request;
  request.sessionId = std::string("iso-wm-conform-") + tag;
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
  request.isoSources = {{"zoom:9", "Guest", false}};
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
    between(*encoder, i);
    program.frameNumber = i + 1;
    encoder->submit(program);
    encoder->submitIsoVideo({i == 0 ? patternedI420("zoom:9", 1280, 720, i) : patternedI420("zoom:9", 640, 360, i)});
  }
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(dir, ec);
  return true;
}
#endif

}  // namespace

// ------------------------------------------------------- the CPU helpers --

TEST(IsoOutputWatermark, Nv12MarkIsBlendI420ByteForByte) {
  const auto image = wm::trialWatermarkImage();
  for (const auto& [w, h] : {std::pair{1920, 1080}, std::pair{1280, 720}, std::pair{3840, 2160}, std::pair{640, 360}}) {
    auto source = patternedI420("x", w, h, 1);
    std::vector<uint8_t> nv12;
    cm::recording::i420ToNv12(source.frame.i420->data(), w, h, nv12);
    const auto expected = referenceMarkedNv12(nv12, w, h);
    std::vector<uint8_t> scratch;
    auto marked = nv12;
    const auto started = std::chrono::steady_clock::now();
    cm::markIsoNv12(*image, marked.data(), w, h, scratch);
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
    std::printf("[iso-watermark] markIsoNv12 %dx%d cost_us=%lld\n", w, h, static_cast<long long>(us.count()));
    EXPECT_EQ(differingBytes(marked, expected), 0u) << w << "x" << h;
    EXPECT_GT(differingBytes(marked, nv12), 0u) << "nothing was marked at " << w << "x" << h;
  }
}

// ------------------------------------------ through the stub encoder sink --

TEST(IsoOutputWatermark, EachIsoFeedMarkedAtItsOwnSize) {
  CapturedIsoInputs captured;
  resetCounters();
  auto sink = startedStubSink();
  sink->setIsoWatermark(wm::trialWatermarkImage());
  const auto feed1080 = patternedI420("zoom:1", 1920, 1080, 0);
  const auto feed720 = patternedI420("zoom:2", 1280, 720, 0);
  sink->submitIsoVideo({feed1080, feed720});

  for (const auto& [feed, w, h] : {std::tuple{&feed1080, 1920, 1080}, std::tuple{&feed720, 1280, 720}}) {
    const auto pictures = captured.feed(feed->sourceId);
    ASSERT_EQ(pictures.count(0), 1u) << feed->sourceId << " never reached the encoder";
    const auto& picture = pictures.at(0);
    EXPECT_EQ(picture.format, cm::IsoEncoderInputFormat::I420);
    EXPECT_EQ(picture.width, w);
    EXPECT_EQ(picture.height, h);
    const auto expected = referenceMarkedI420(*feed->frame.i420, w, h);
    EXPECT_EQ(differingBytes(picture.bytes, expected), 0u) << feed->sourceId << ": not blendI420 at its own size";
    EXPECT_GT(differingBytes(picture.bytes, *feed->frame.i420), 0u) << feed->sourceId << " was not marked";
    EXPECT_NE(picture.address, feed->frame.i420->data()) << "the source frame was marked in place";
  }
  // The source frames (shared with Program and monitors) are untouched.
  EXPECT_EQ(*feed1080.frame.i420, *patternedI420("zoom:1", 1920, 1080, 0).frame.i420);
  EXPECT_EQ(cm::isoWatermarkCountersForTest().marks.load(), 2u);
}

TEST(IsoOutputWatermark, OffLeavesStubIsoBytesIdenticalWithNoCopy) {
  CapturedIsoInputs captured;
  resetCounters();
  auto sink = startedStubSink();
  const auto feed = patternedI420("zoom:1", 1920, 1080, 0);
  sink->submitIsoVideo({feed});
  sink->setIsoWatermark(wm::trialWatermarkImage());
  sink->setIsoWatermark(nullptr);  // cleared before this frame
  const auto next = patternedI420("zoom:1", 1920, 1080, 1);
  sink->submitIsoVideo({next});
  for (const auto* source : {&feed, &next}) {
    const auto pictures = captured.feed("zoom:1");
    ASSERT_EQ(pictures.count(source->frame.frameId), 1u);
    const auto& picture = pictures.at(source->frame.frameId);
    EXPECT_EQ(picture.bytes, *source->frame.i420);
    EXPECT_EQ(picture.address, source->frame.i420->data()) << "a licensed ISO frame was copied";
  }
  const auto& counters = cm::isoWatermarkCountersForTest();
  EXPECT_EQ(counters.marks.load(), 0u);
  EXPECT_EQ(counters.scratchAllocations.load(), 0u);
}

TEST(IsoOutputWatermark, ClearTakesEffectOnNextIsoFrame) {
  CapturedIsoInputs captured;
  auto sink = startedStubSink();
  sink->setIsoWatermark(wm::trialWatermarkImage());
  const auto first = patternedI420("zoom:1", 1280, 720, 0);
  sink->submitIsoVideo({first});
  sink->setIsoWatermark(nullptr);
  const auto second = patternedI420("zoom:1", 1280, 720, 1);
  sink->submitIsoVideo({second});
  const auto pictures = captured.feed("zoom:1");
  ASSERT_EQ(pictures.size(), 2u);
  EXPECT_EQ(differingBytes(pictures.at(0).bytes, referenceMarkedI420(*first.frame.i420, 1280, 720)), 0u);
  EXPECT_EQ(pictures.at(1).bytes, *second.frame.i420) << "the frame after the clear was still marked";
  EXPECT_EQ(pictures.at(1).address, second.frame.i420->data());
}

// ------------------------------------- through the Media Foundation sink --
#ifdef _WIN32
TEST(IsoOutputWatermark, OffLeavesIsoBytesIdentical) {
  CapturedIsoInputs captured;
  resetCounters();
  std::map<int64_t, const uint8_t*> bgraSources;
  if (!recordThreeIsoFeeds("golden", [](cm::IEncoderSink&) {}, &bgraSources)) return;  // Media Foundation unavailable
  const auto zoom1080 = captured.feedHash("zoom:1");
  const auto zoom720 = captured.feedHash("zoom:2");
  const auto capture = captured.feedHash("capture:cam0");
  std::printf("[iso-watermark-golden] zoom1080_nv12=%s zoom720_nv12=%s capture_bgra=%s\n", zoom1080.c_str(),
              zoom720.c_str(), capture.c_str());
  EXPECT_EQ(zoom1080, kGoldenZoom1080);
  EXPECT_EQ(zoom720, kGoldenZoom720);
  EXPECT_EQ(capture, kGoldenCaptureBgra);
  // No blend, copy or allocation on the licensed path: the BGRA capture feed
  // reaches the encoder straight from its own frame.
  const auto bgra = captured.feed("capture:cam0");
  for (const auto& [frameId, address] : bgraSources) {
    ASSERT_EQ(bgra.count(frameId), 1u);
    EXPECT_EQ(bgra.at(frameId).address, address) << "licensed BGRA ISO frame " << frameId << " was copied";
  }
  const auto& counters = cm::isoWatermarkCountersForTest();
  EXPECT_EQ(counters.marks.load(), 0u);
  EXPECT_EQ(counters.bgraCopies.load(), 0u);
  EXPECT_EQ(counters.scratchAllocations.load(), 0u);
}

TEST(IsoOutputWatermark, MediaFoundationMarksEachIsoFeedAtItsWriterSize) {
  std::map<std::string, std::map<int64_t, CapturedIsoInputs::Picture>> licensed, trial;
  {
    CapturedIsoInputs captured;
    if (!recordThreeIsoFeeds("licensed", [](cm::IEncoderSink&) {})) return;  // Media Foundation unavailable
    for (const char* id : {"zoom:1", "zoom:2", "capture:cam0"}) licensed[id] = captured.feed(id);
  }
  resetCounters();
  {
    CapturedIsoInputs captured;
    ASSERT_TRUE(recordThreeIsoFeeds("trial", [](cm::IEncoderSink& sink) {
      sink.setIsoWatermark(wm::trialWatermarkImage());
    }));
    for (const char* id : {"zoom:1", "zoom:2", "capture:cam0"}) trial[id] = captured.feed(id);
  }
  for (const char* id : {"zoom:1", "zoom:2", "capture:cam0"}) {
    ASSERT_EQ(licensed[id].size(), static_cast<size_t>(kFrames)) << id;
    ASSERT_EQ(trial[id].size(), static_cast<size_t>(kFrames)) << id;
    for (int64_t frame = 0; frame < kFrames; ++frame) {
      const auto& clean = licensed[id].at(frame);
      const auto& marked = trial[id].at(frame);
      ASSERT_EQ(marked.width, clean.width);
      ASSERT_EQ(marked.height, clean.height);
      const auto expected = clean.format == cm::IsoEncoderInputFormat::Bgra
                                ? referenceMarkedBgra(clean.bytes, clean.width, clean.height, clean.stride)
                                : referenceMarkedNv12(clean.bytes, clean.width, clean.height);
      EXPECT_EQ(differingBytes(marked.bytes, expected), 0u) << id << " frame " << frame << " at " << clean.width
                                                            << "x" << clean.height;
      EXPECT_GT(differingBytes(marked.bytes, clean.bytes), 0u) << id << " frame " << frame << " was not marked";
    }
  }
  EXPECT_EQ(trial["zoom:1"].at(0).width, 1920);
  EXPECT_EQ(trial["zoom:2"].at(0).width, 1280);
  const auto& counters = cm::isoWatermarkCountersForTest();
  EXPECT_EQ(counters.marks.load(), static_cast<uint64_t>(3 * kFrames));
  EXPECT_EQ(counters.bgraCopies.load(), static_cast<uint64_t>(kFrames));
}

TEST(IsoOutputWatermark, MediaFoundationMarksAConformedFeedAtTheWriterSize) {
  std::map<int64_t, CapturedIsoInputs::Picture> licensed, trial;
  {
    CapturedIsoInputs captured;
    if (!recordConformedFeed("licensed", [](cm::IEncoderSink&) {}, [](cm::IEncoderSink&, int) {})) return;
    licensed = captured.feed("zoom:9");
  }
  {
    CapturedIsoInputs captured;
    ASSERT_TRUE(recordConformedFeed(
        "trial", [](cm::IEncoderSink& sink) { sink.setIsoWatermark(wm::trialWatermarkImage()); },
        [](cm::IEncoderSink&, int) {}));
    trial = captured.feed("zoom:9");
  }
  ASSERT_EQ(licensed.size(), static_cast<size_t>(kFrames));
  ASSERT_EQ(trial.size(), static_cast<size_t>(kFrames));
  for (int64_t frame = 0; frame < kFrames; ++frame) {
    // Frames 1 and 2 arrived at 640x360 and were conformed to the writer's 1280x720.
    ASSERT_EQ(trial.at(frame).width, 1280);
    ASSERT_EQ(trial.at(frame).height, 720);
    EXPECT_EQ(differingBytes(trial.at(frame).bytes, referenceMarkedNv12(licensed.at(frame).bytes, 1280, 720)), 0u)
        << "frame " << frame << " not marked at the writer's size after conform";
  }
}

TEST(IsoOutputWatermark, MediaFoundationClearLeavesLaterIsoFramesClean) {
  std::map<int64_t, CapturedIsoInputs::Picture> licensed, trial;
  {
    CapturedIsoInputs captured;
    if (!recordConformedFeed("clear-licensed", [](cm::IEncoderSink&) {}, [](cm::IEncoderSink&, int) {})) return;
    licensed = captured.feed("zoom:9");
  }
  {
    CapturedIsoInputs captured;
    ASSERT_TRUE(recordConformedFeed(
        "clear-trial", [](cm::IEncoderSink& sink) { sink.setIsoWatermark(wm::trialWatermarkImage()); },
        [](cm::IEncoderSink& sink, int i) {
          if (i == 1) sink.setIsoWatermark(nullptr);
        }));
    trial = captured.feed("zoom:9");
  }
  ASSERT_EQ(trial.size(), static_cast<size_t>(kFrames));
  // Frames submitted after the clear are byte-identical to licensed. (Frame 0
  // may be clean or marked: it can still be queued when the clear lands.)
  for (int64_t frame = 1; frame < kFrames; ++frame)
    EXPECT_EQ(trial.at(frame).bytes, licensed.at(frame).bytes) << "frame " << frame << " marked after the clear";
}
#endif
