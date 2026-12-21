// Platform phase 2, Task 6: the trial output watermark's portable half. One
// owner-approved image (native/resources/watermark/trial-watermark.png) compiled
// into the core, its bottom-right placement, the CPU blends every stage is
// judged against, and the launch-only core protocol (contract P2).
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <sstream>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "compositor/OutputWatermark.h"
#include "compositor/TrialWatermarkImage.generated.h"
#include "core/MediaCore.h"
#include "modules/Bt709Limited.h"
#include "modules/Interfaces.h"
#include "modules/Sha256.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"

namespace wm = corevideo::compositor;
namespace bt709 = corevideo::modules::bt709;
using corevideo::rpc::Json;

namespace {

void expectInside(const wm::WatermarkRect& r, int outW, int outH) {
  EXPECT_GE(r.x, 0);
  EXPECT_GE(r.y, 0);
  EXPECT_LE(r.x + r.width, outW);
  EXPECT_LE(r.y + r.height, outH);
  EXPECT_EQ(0, r.x % 2);
  EXPECT_EQ(0, r.y % 2);
  EXPECT_EQ(0, r.width % 2);
  EXPECT_EQ(0, r.height % 2);
}

// A synthetic premultiplied image whose alpha runs 0..255 across it, so the
// scaled blend meets transparent, translucent and opaque texels.
wm::WatermarkImage gradientImage(int w, int h) {
  wm::WatermarkImage image{w, h, std::vector<std::uint8_t>(static_cast<size_t>(w) * h * 4)};
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int a = (x * 255) / (w - 1);
      const int r = (x * 37 + y * 11) % 256, g = (y * 53) % 256, b = 255 - (x * 7) % 256;
      std::uint8_t* p = &image.bgraPremultiplied[(static_cast<size_t>(y) * w + x) * 4];
      p[0] = static_cast<std::uint8_t>((b * a + 127) / 255);
      p[1] = static_cast<std::uint8_t>((g * a + 127) / 255);
      p[2] = static_cast<std::uint8_t>((r * a + 127) / 255);
      p[3] = static_cast<std::uint8_t>(a);
    }
  }
  return image;
}

// An opaque BGRA canvas that is one colour per 2x2 block (so 4:2:0 chroma of
// the clean frame is exact) and differs from block to block.
std::vector<std::uint8_t> blockCanvas(int w, int h) {
  std::vector<std::uint8_t> bgra(static_cast<size_t>(w) * h * 4);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int bx = x / 2, by = y / 2;
      std::uint8_t* p = &bgra[(static_cast<size_t>(y) * w + x) * 4];
      p[0] = static_cast<std::uint8_t>((bx * 13 + by * 5) % 256);
      p[1] = static_cast<std::uint8_t>((bx * 3 + by * 29) % 256);
      p[2] = static_cast<std::uint8_t>((bx * 41 + by * 7) % 256);
      p[3] = 255;
    }
  }
  return bgra;
}

struct I420 {
  int w = 0, h = 0;
  std::vector<std::uint8_t> y, u, v;
};

// The output converters' maths (Bt709Limited.h): luma per pixel, chroma from
// the 2x2 mean colour.
I420 toI420(const std::vector<std::uint8_t>& bgra, int w, int h) {
  I420 out{w, h, std::vector<std::uint8_t>(static_cast<size_t>(w) * h),
           std::vector<std::uint8_t>(static_cast<size_t>(w / 2) * (h / 2)),
           std::vector<std::uint8_t>(static_cast<size_t>(w / 2) * (h / 2))};
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const std::uint8_t* p = &bgra[(static_cast<size_t>(y) * w + x) * 4];
      out.y[static_cast<size_t>(y) * w + x] = bt709::luma(p[2], p[1], p[0]);
    }
  for (int cy = 0; cy < h / 2; ++cy)
    for (int cx = 0; cx < w / 2; ++cx) {
      double r = 0, g = 0, b = 0;
      for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx) {
          const std::uint8_t* p = &bgra[(static_cast<size_t>(cy * 2 + dy) * w + cx * 2 + dx) * 4];
          b += p[0];
          g += p[1];
          r += p[2];
        }
      const auto ref = bt709::referenceFromRgb8(r / 4, g / 4, b / 4);
      out.u[static_cast<size_t>(cy) * (w / 2) + cx] = static_cast<std::uint8_t>(std::floor(ref.cb + 0.5));
      out.v[static_cast<size_t>(cy) * (w / 2) + cx] = static_cast<std::uint8_t>(std::floor(ref.cr + 0.5));
    }
  return out;
}

void blendI420Planes(const wm::WatermarkImage& image, wm::WatermarkRect rect, I420& frame) {
  wm::blendI420(image, rect, frame.w, frame.h, frame.y.data(), frame.w, frame.u.data(), frame.w / 2, frame.v.data(), frame.w / 2);
}

int maxDiff(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
  int worst = 0;
  for (size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::abs(int(a[i]) - int(b[i])));
  return worst;
}

void expectBlendI420MatchesReference(const wm::WatermarkImage& image, int w, int h) {
  const auto rect = wm::watermarkPlacement(w, h, image.width, image.height);
  ASSERT_GT(rect.width, 0);
  auto canvas = blockCanvas(w, h);
  auto i420 = toI420(canvas, w, h);
  wm::blendBgraPremultiplied(image, rect, canvas.data(), w * 4, w, h);
  const auto reference = toI420(canvas, w, h);
  blendI420Planes(image, rect, i420);
  EXPECT_LE(maxDiff(reference.y, i420.y), 1) << w << "x" << h;
  EXPECT_LE(maxDiff(reference.u, i420.u), 1) << w << "x" << h;
  EXPECT_LE(maxDiff(reference.v, i420.v), 1) << w << "x" << h;
}

std::string hex(const std::array<std::uint8_t, 32>& digest) {
  std::string out;
  char buf[3];
  for (auto byte : digest) {
    std::snprintf(buf, sizeof(buf), "%02x", byte);
    out += buf;
  }
  return out;
}

// --- MediaCore seams --------------------------------------------------------

struct WatermarkCalls {
  int compositor = 0;
  int encoder = 0;
  std::shared_ptr<const wm::WatermarkImage> compositorImage;
  std::shared_ptr<const wm::WatermarkImage> encoderImage;
  bool stageFailed = false;  // the compositor reports its stage failed open
};

class RecordingCompositor final : public corevideo::modules::ICompositor {
 public:
  RecordingCompositor(std::unique_ptr<ICompositor> inner, bool supports, WatermarkCalls& calls)
      : inner_(std::move(inner)), supports_(supports), calls_(calls) {}
  std::string rendererName() const override { return inner_->rendererName(); }
  corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
                                          const std::vector<corevideo::modules::VideoFrame>& frames) override {
    return inner_->render(plan, frames);
  }
  bool supportsOutputWatermark() const override { return supports_; }
  void setOutputWatermark(std::shared_ptr<const wm::WatermarkImage> image) override {
    ++calls_.compositor;
    calls_.compositorImage = std::move(image);
  }
  wm::OutputWatermarkState outputWatermarkState() const override {
    if (!calls_.compositorImage) return wm::OutputWatermarkState::Off;
    return calls_.stageFailed ? wm::OutputWatermarkState::Unavailable : wm::OutputWatermarkState::On;
  }

 private:
  std::unique_ptr<ICompositor> inner_;
  bool supports_;
  WatermarkCalls& calls_;
};

class RecordingEncoder final : public corevideo::modules::IEncoderSink {
 public:
  RecordingEncoder(std::unique_ptr<IEncoderSink> inner, WatermarkCalls& calls) : inner_(std::move(inner)), calls_(calls) {}
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override {
    inner_->configureRecording(request);
  }
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>& iso) override {
    return inner_->start(destinations, iso);
  }
  void submit(const corevideo::modules::ProgramFrame& frame) override { inner_->submit(frame); }
  corevideo::modules::OutputSession session() const override { return inner_->session(); }
  void setIsoWatermark(std::shared_ptr<const wm::WatermarkImage> image) override {
    ++calls_.encoder;
    calls_.encoderImage = std::move(image);
  }

 private:
  std::unique_ptr<IEncoderSink> inner_;
  WatermarkCalls& calls_;
};

corevideo::modules::ModuleSet recordingModules(bool compositorSupports, WatermarkCalls& calls) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<RecordingCompositor>(std::move(modules.compositor), compositorSupports, calls);
  modules.encoder = std::make_unique<RecordingEncoder>(std::move(modules.encoder), calls);
  return modules;
}

Json watermarkFact(corevideo::rpc::JsonRpcServer& server) {
  const auto reply = server.handle(Json::Object{{"id", "sync"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
  const auto* snapshot = reply.get("snapshot");
  if (!snapshot || !snapshot->get("compositor") || !snapshot->get("compositor")->get("outputWatermark")) return Json();
  return *snapshot->get("compositor")->get("outputWatermark");
}

}  // namespace

// --- Placement ----------------------------------------------------------------

TEST(OutputWatermark, PlacementAt1080pIsBottomRightEven) {
  const auto r = wm::watermarkPlacement(1920, 1080, 400, 100);
  EXPECT_EQ(70, r.height);   // round(0.065 * 1080) = 70
  EXPECT_EQ(280, r.width);   // 70 * 400 / 100
  EXPECT_EQ(1920 - 32 - 280, r.x);  // margin round(0.03 * 1080) = 32
  EXPECT_EQ(1080 - 32 - 70, r.y);
  expectInside(r, 1920, 1080);
}

TEST(OutputWatermark, PlacementScalesAt720pAnd2160p) {
  const auto hd = wm::watermarkPlacement(1280, 720, 400, 100);
  EXPECT_EQ(46, hd.height);  // round(46.8) = 47, even-aligned 46
  EXPECT_EQ(184, hd.width);
  EXPECT_EQ(1280 - 22 - 184, hd.x);  // margin round(21.6) = 22
  EXPECT_EQ(720 - 22 - 46, hd.y);
  expectInside(hd, 1280, 720);

  const auto uhd = wm::watermarkPlacement(3840, 2160, 400, 100);
  EXPECT_EQ(140, uhd.height);  // round(140.4)
  EXPECT_EQ(560, uhd.width);
  EXPECT_EQ(3840 - 64 - 560, uhd.x);  // margin round(64.8) = 65, even-aligned 64
  EXPECT_EQ(2160 - 64 - 140, uhd.y);
  expectInside(uhd, 3840, 2160);

  // The approved image keeps its aspect within one even step at every size.
  for (const auto& [w, h] : {std::pair{1280, 720}, std::pair{1920, 1080}, std::pair{3840, 2160}, std::pair{1080, 1920}}) {
    const auto r = wm::watermarkPlacement(w, h, wm::kTrialWatermarkWidth, wm::kTrialWatermarkHeight);
    expectInside(r, w, h);
    EXPECT_NEAR(double(r.width) / r.height, double(wm::kTrialWatermarkWidth) / wm::kTrialWatermarkHeight, 2.0 / r.height);
  }
  // A very narrow output still keeps the mark inside the frame.
  expectInside(wm::watermarkPlacement(120, 1080, 590, 156), 120, 1080);
}

TEST(OutputWatermark, PlacementEmptyBelow64) {
  for (const auto& [w, h] : {std::pair{63, 1080}, std::pair{1920, 63}, std::pair{0, 0}, std::pair{-4, 720}}) {
    const auto r = wm::watermarkPlacement(w, h, 400, 100);
    EXPECT_EQ(0, r.width) << w << "x" << h;
    EXPECT_EQ(0, r.height) << w << "x" << h;
  }
  EXPECT_GT(wm::watermarkPlacement(64, 64, 400, 100).width, 0);
  EXPECT_EQ(0, wm::watermarkPlacement(1920, 1080, 0, 100).width) << "an empty image places nothing";
}

// --- Blends -------------------------------------------------------------------

TEST(OutputWatermark, BlendI420MatchesBgraReferenceThroughBt709) {
  expectBlendI420MatchesReference(gradientImage(37, 11), 640, 360);
  expectBlendI420MatchesReference(gradientImage(37, 11), 1920, 1080);
  expectBlendI420MatchesReference(*wm::trialWatermarkImage(), 1280, 720);
  expectBlendI420MatchesReference(*wm::trialWatermarkImage(), 1920, 1080);
}

TEST(OutputWatermark, BlendBgraIsPremultipliedOver) {
  // One opaque, one transparent and one half-alpha texel, unscaled (rect = image size).
  wm::WatermarkImage image{2, 2, {10, 20, 30, 255, 0, 0, 0, 0, 50, 50, 50, 128, 0, 0, 0, 0}};
  std::vector<std::uint8_t> canvas(4 * 4 * 4, 200);
  wm::blendBgraPremultiplied(image, wm::WatermarkRect{2, 2, 2, 2}, canvas.data(), 4 * 4, 4, 4);
  const auto px = [&](int x, int y) { return &canvas[(static_cast<size_t>(y) * 4 + x) * 4]; };
  EXPECT_EQ(10, px(2, 2)[0]);
  EXPECT_EQ(30, px(2, 2)[2]);
  EXPECT_EQ(200, px(3, 2)[0]);  // alpha 0 leaves the canvas
  EXPECT_EQ(150, px(2, 3)[0]);  // 50 + 200 * 127 / 255 = 149.6 -> 150
  EXPECT_EQ(200, px(3, 3)[1]);
}

TEST(OutputWatermark, BlendLeavesPixelsOutsideRectUntouched) {
  const int w = 640, h = 360;
  const auto image = wm::trialWatermarkImage();
  const auto rect = wm::watermarkPlacement(w, h, image->width, image->height);
  const auto inside = [&](int x, int y) { return x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height; };

  const auto clean = blockCanvas(w, h);
  auto bgra = clean;
  wm::blendBgraPremultiplied(*image, rect, bgra.data(), w * 4, w, h);
  bool changed = false;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      for (int c = 0; c < 4; ++c) {
        const size_t i = (static_cast<size_t>(y) * w + x) * 4 + c;
        if (!inside(x, y)) ASSERT_EQ(clean[i], bgra[i]) << x << "," << y;
        else changed |= clean[i] != bgra[i];
      }
  EXPECT_TRUE(changed);

  const auto cleanI420 = toI420(clean, w, h);
  auto i420 = cleanI420;
  blendI420Planes(*image, rect, i420);
  changed = false;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const size_t i = static_cast<size_t>(y) * w + x;
      if (!inside(x, y)) ASSERT_EQ(cleanI420.y[i], i420.y[i]) << x << "," << y;
      else changed |= cleanI420.y[i] != i420.y[i];
    }
  for (int y = 0; y < h / 2; ++y)
    for (int x = 0; x < w / 2; ++x) {
      const size_t i = static_cast<size_t>(y) * (w / 2) + x;
      if (!inside(x * 2, y * 2)) {
        ASSERT_EQ(cleanI420.u[i], i420.u[i]) << x << "," << y;
        ASSERT_EQ(cleanI420.v[i], i420.v[i]) << x << "," << y;
      }
    }
  EXPECT_TRUE(changed);

  // An empty rect (output below 64x64) touches nothing.
  auto tiny = blockCanvas(32, 32);
  const auto tinyClean = tiny;
  wm::blendBgraPremultiplied(*image, wm::watermarkPlacement(32, 32, image->width, image->height), tiny.data(), 32 * 4, 32, 32);
  EXPECT_EQ(tinyClean, tiny);
}

// Task 6 review carry: a rect that does not fit the frame (from another frame
// size) is clipped to the frame; nothing outside the frame is ever written.
TEST(OutputWatermark, BlendsAreClippedToTheFrameBounds) {
  const auto image = wm::trialWatermarkImage();
  // The 1080p rect, applied to a 640x360 frame inside a guarded buffer.
  const auto big = wm::watermarkPlacement(1920, 1080, image->width, image->height);
  const int w = 640, h = 360, guard = 4096;
  {
    std::vector<std::uint8_t> buffer(static_cast<size_t>(w) * h * 4 + guard, 0xA5);
    const auto clean = buffer;
    wm::blendBgraPremultiplied(*image, big, buffer.data(), w * 4, w, h);
    EXPECT_EQ(clean, buffer);  // the whole rect lies outside the frame: nothing written, guard intact
  }
  // A rect straddling the bottom-right corner: the inside part is drawn, the rest clipped.
  const wm::WatermarkRect straddle{w - 100, h - 30, 264, 70};
  {
    std::vector<std::uint8_t> buffer(static_cast<size_t>(w) * h * 4 + guard, 0xA5);
    std::fill(buffer.begin(), buffer.begin() + static_cast<ptrdiff_t>(w) * h * 4, 0);
    wm::blendBgraPremultiplied(*image, straddle, buffer.data(), w * 4, w, h);
    for (size_t i = static_cast<size_t>(w) * h * 4; i < buffer.size(); ++i) ASSERT_EQ(0xA5, buffer[i]) << i;
    bool drawn = false;
    for (int y = straddle.y; y < h; ++y)
      for (int x = straddle.x; x < w; ++x) drawn |= buffer[(static_cast<size_t>(y) * w + x) * 4 + 3] != 0;
    EXPECT_TRUE(drawn);
    // Clipping does not move the sampling: the inside part equals an unclipped blend on a larger frame.
    std::vector<std::uint8_t> wide(static_cast<size_t>(w + 400) * (h + 100) * 4, 0);
    wm::blendBgraPremultiplied(*image, straddle, wide.data(), (w + 400) * 4, w + 400, h + 100);
    for (int y = straddle.y; y < h; ++y)
      for (int x = straddle.x; x < w; ++x)
        for (int c = 0; c < 4; ++c)
          ASSERT_EQ(wide[(static_cast<size_t>(y) * (w + 400) + x) * 4 + c], buffer[(static_cast<size_t>(y) * w + x) * 4 + c]);
  }
  {
    const size_t ySize = static_cast<size_t>(w) * h, cSize = static_cast<size_t>(w / 2) * (h / 2);
    std::vector<std::uint8_t> y(ySize + guard, 0xA5), u(cSize + guard, 0xA5), v(cSize + guard, 0xA5);
    std::fill(y.begin(), y.begin() + static_cast<ptrdiff_t>(ySize), 16);
    std::fill(u.begin(), u.begin() + static_cast<ptrdiff_t>(cSize), 128);
    std::fill(v.begin(), v.begin() + static_cast<ptrdiff_t>(cSize), 128);
    const auto cleanY = y;
    wm::blendI420(*image, big, w, h, y.data(), w, u.data(), w / 2, v.data(), w / 2);
    EXPECT_EQ(cleanY, y);
    wm::blendI420(*image, straddle, w, h, y.data(), w, u.data(), w / 2, v.data(), w / 2);
    for (size_t i = ySize; i < y.size(); ++i) ASSERT_EQ(0xA5, y[i]) << i;
    for (size_t i = cSize; i < u.size(); ++i) ASSERT_EQ(0xA5, u[i]) << i;
    for (size_t i = cSize; i < v.size(); ++i) ASSERT_EQ(0xA5, v[i]) << i;
    EXPECT_NE(cleanY, y);
  }
  // A zero or negative frame size writes nothing.
  std::vector<std::uint8_t> none(64, 7);
  wm::blendBgraPremultiplied(*image, straddle, none.data(), 16, 0, 0);
  EXPECT_EQ(std::vector<std::uint8_t>(64, 7), none);
}

// --- Output fallbacks (Task 7 fix round 1, I-1) ------------------------------

// The CPU picture an output falls back to without an NV12 tap: on a trial the
// marked thumbnail, licensed the very same `preview` object (no copy), and the
// full-resolution BGRA whenever it exists. `preview` itself is never marked.
TEST(OutputWatermark, OutputFallbacksReadTheMarkedThumbnailOnATrial) {
  namespace cm = corevideo::modules;
  cm::ProgramFrame licensed;
  licensed.preview.width = 320; licensed.preview.height = 180;
  licensed.preview.bgra.assign(320u * 180u * 4u, 0x20);
  EXPECT_EQ(&cm::programOutputThumbnail(licensed), &licensed.preview);
  EXPECT_EQ(&cm::programOutputFallbackPixels(licensed), &licensed.preview);

  auto trial = licensed;
  trial.outputPreview = trial.preview;
  const auto image = wm::trialWatermarkImage();
  wm::blendBgraPremultiplied(*image, wm::watermarkPlacement(320, 180, image->width, image->height),
                             trial.outputPreview.bgra.data(), 320 * 4, 320, 180);
  ASSERT_NE(trial.outputPreview.bgra, trial.preview.bgra);
  EXPECT_EQ(&cm::programOutputThumbnail(trial), &trial.outputPreview);
  EXPECT_EQ(&cm::programOutputFallbackPixels(trial), &trial.outputPreview);
  EXPECT_EQ(trial.preview.bgra, licensed.preview.bgra);

  trial.programFullBgra.width = 640; trial.programFullBgra.height = 360;
  trial.programFullBgra.bgra.assign(640u * 360u * 4u, 0x80);
  EXPECT_EQ(&cm::programOutputFallbackPixels(trial), &trial.programFullBgra);
}

// Structural (fix round 2): NOTHING under native/src reads ProgramFrame::preview
// except the files on this allow-list, each a producer of the thumbnail or a
// monitor/UI reader. Every other reader is an output sink and must use
// programOutputThumbnail / programOutputFallbackPixels, which return the marked
// thumbnail on a trial. A new direct read anywhere else fails here.
TEST(OutputWatermark, OnlyMonitorAndUiCodeReadsTheCleanPreview) {
  namespace fs = std::filesystem;
  struct Allowed { const char* path; const char* why; };
  const Allowed allowed[] = {
      {"modules/ProgramFramePreview.cpp", "encodes the Studio thumbnail event for the shell"},
      {"modules/D3D11CompositorAdapter.cpp", "produces preview (clean) and outputPreview (marked)"},
      {"modules/StubModules.cpp", "stub compositor produces the thumbnail; it has no watermark stage"},
      {"modules/Interfaces.h", "defines programOutputThumbnail itself"},
      {"compositor/MetalCompositorAdapter.mm", "Metal produces the thumbnail; no stage until L4 (Task 17 revisits)"},
      {"compositor/MetalGradePreview.mm", "grade preview monitor (UI)"},
      {"compositor/MetalProgramBuffer.mm", "Metal buffered thumbnail producer; no stage until L4"},
  };
  // core/MediaCore.cpp is allowed per FUNCTION (L2 landing C1/I2), not as a
  // file: it both draws the synthetic thumbnail and fans frames out to outputs.
  const Allowed mediaCoreFunctions[] = {
      {"enqueueProgramFramePreviewEvent", "the Studio thumbnail event (UI)"},
      {"applyColourSample", "the operator colour sampler (UI)"},
      {"renderSyntheticTick", "produces preview (synthetic composite) and scene attribution; it marks the outputs' copy "
                              "with markOutputThumbnailForTrial (checked below)"},
  };
  const fs::path root = fs::path(COREVIDEO_REPO_ROOT) / "native" / "src";
  ASSERT_TRUE(fs::exists(root)) << root.string();
  const auto columnZeroFunction = [](const std::string& code, std::string& name) {
    if (code.empty() || !std::isalpha(static_cast<unsigned char>(code[0])) || code.find(';') != std::string::npos)
      return false;
    const auto paren = code.find('(');
    if (paren == std::string::npos) return false;
    size_t start = paren;
    while (start > 0 && (std::isalnum(static_cast<unsigned char>(code[start - 1])) || code[start - 1] == '_')) --start;
    if (start == paren) return false;
    name = code.substr(start, paren - start);
    return true;
  };
  const auto isDirectRead = [](const std::string& code) {
    for (size_t at = code.find("preview"); at != std::string::npos; at = code.find("preview", at + 1)) {
      const bool dot = at >= 1 && code[at - 1] == '.';
      const bool arrow = at >= 2 && code[at - 2] == '-' && code[at - 1] == '>';
      const size_t after = at + 7;
      const bool wordEnd = after >= code.size() || !(std::isalnum(static_cast<unsigned char>(code[after])) || code[after] == '_');
      if ((dot || arrow) && wordEnd) return true;
    }
    return false;
  };
  int files = 0, offenders = 0;
  for (const auto& entry : fs::recursive_directory_iterator(root)) {
    const auto ext = entry.path().extension().string();
    if (!entry.is_regular_file() || (ext != ".cpp" && ext != ".h" && ext != ".mm")) continue;
    const auto relative = fs::relative(entry.path(), root).generic_string();
    bool isAllowed = false;
    for (const auto& item : allowed) isAllowed |= relative == item.path;
    const bool perFunction = relative == "core/MediaCore.cpp";
    std::ifstream file(entry.path(), std::ios::binary);
    std::string line, function;
    int number = 0;
    ++files;
    while (std::getline(file, line)) {
      ++number;
      const auto comment = line.find("//");
      const auto code = comment == std::string::npos ? line : line.substr(0, comment);
      std::string name;
      if (perFunction && columnZeroFunction(code, name)) function = name;
      bool lineAllowed = isAllowed;
      if (perFunction)
        for (const auto& item : mediaCoreFunctions) lineAllowed |= function == item.path;
      if (!lineAllowed && isDirectRead(code)) {
        ++offenders;
        EXPECT_TRUE(false) << relative << ":" << number
                           << " reads ProgramFrame::preview directly; an output must use programOutputThumbnail: " << line;
      }
    }
  }
  EXPECT_GT(files, 100);
  EXPECT_EQ(offenders, 0);
  // The producer that draws the synthetic thumbnail marks the outputs' copy,
  // and every frame MediaCore fans out to outputs goes through the same mark.
  {
    std::ifstream file(root / "core" / "MediaCore.cpp", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto fill = text.find("fillSyntheticProgramFramePreview(lastProgramFrame_.preview");
    ASSERT_NE(fill, std::string::npos);
    const auto mark = text.find("markOutputThumbnailForTrial(lastProgramFrame_)", fill);
    EXPECT_NE(mark, std::string::npos) << "the synthetic thumbnail is not marked for the outputs";
    EXPECT_LT(mark - fill, 800u) << "the mark must follow the synthetic fill";
    EXPECT_NE(text.find("markOutputThumbnailForTrial(work.programFrame)"), std::string::npos);
    EXPECT_NE(text.find("markOutputThumbnailForTrial(frame);"), std::string::npos);
  }
  // The output sinks that fall back to the thumbnail still go through the helper.
  for (const char* name : {"MediaFoundationEncoderAdapter.cpp", "NdiOutputSenderAdapter.cpp", "RtmpOutputSenderAdapter.cpp",
                           "VirtualCameraPublisher.cpp", "AsyncVirtualCameraPublisher.cpp"}) {
    std::ifstream file(root / "modules" / name, std::ios::binary);
    ASSERT_TRUE(file) << name;
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    EXPECT_TRUE(text.find("programOutputThumbnail(") != std::string::npos ||
                text.find("programOutputFallbackPixels(") != std::string::npos)
        << name << " no longer reads the output thumbnail helper";
  }
}

// --- The compiled image ---------------------------------------------------------

TEST(OutputWatermark, GeneratedHeaderHashMatchesPng) {
  const std::string path = std::string(COREVIDEO_REPO_ROOT) + "/native/resources/watermark/trial-watermark.png";
  std::ifstream file(path, std::ios::binary);
  ASSERT_TRUE(file) << path;
  const std::vector<std::uint8_t> png((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  ASSERT_GT(png.size(), 33u);
  EXPECT_EQ(std::string(wm::kTrialWatermarkSha256), hex(corevideo::modules::hashing::sha256(png.data(), png.size())))
      << "the PNG changed without regenerating TrialWatermarkImage.generated.h (node scripts/generate-trial-watermark.mjs)";
  const auto be32 = [&](size_t at) {
    return (int(png[at]) << 24) | (int(png[at + 1]) << 16) | (int(png[at + 2]) << 8) | int(png[at + 3]);
  };
  EXPECT_EQ(wm::kTrialWatermarkWidth, be32(16));
  EXPECT_EQ(wm::kTrialWatermarkHeight, be32(20));
  EXPECT_EQ(590, wm::kTrialWatermarkWidth);
  EXPECT_EQ(156, wm::kTrialWatermarkHeight);

  const auto image = wm::trialWatermarkImage();
  ASSERT_NE(nullptr, image);
  EXPECT_EQ(image.get(), wm::trialWatermarkImage().get()) << "built once";
  EXPECT_EQ(wm::kTrialWatermarkWidth, image->width);
  EXPECT_EQ(wm::kTrialWatermarkHeight, image->height);
  ASSERT_EQ(static_cast<size_t>(image->width) * image->height * 4, image->bgraPremultiplied.size());
  bool translucent = false;
  for (size_t i = 0; i < image->bgraPremultiplied.size(); i += 4) {
    const auto* p = &image->bgraPremultiplied[i];
    ASSERT_LE(p[0], p[3]);
    ASSERT_LE(p[1], p[3]);
    ASSERT_LE(p[2], p[3]);
    translucent |= p[3] < 255;
  }
  EXPECT_TRUE(translucent);
}

// --- The launch-only core protocol (P2) through MediaCore ------------------------

TEST(OutputWatermark, DefaultCoreNeverTouchesTheWatermarkPath) {
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(true, calls));
  corevideo::rpc::JsonRpcServer server(core);
  const auto hello = server.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}});
  ASSERT_TRUE(hello.get("ok")->asBool());
  EXPECT_EQ(nullptr, hello.get("outputWatermark")) << "a plain handshake reply is unchanged";
  EXPECT_EQ("off", watermarkFact(server).getString("state"));
  EXPECT_EQ(nullptr, watermarkFact(server).get("reason"));
  // Turning off a watermark that was never on is answered, and still touches nothing.
  const auto off = server.handle(Json::Object{{"id", "off"}, {"type", "set-output-watermark"}, {"enabled", false}});
  ASSERT_TRUE(off.get("ok")->asBool()) << off.stringify();
  EXPECT_EQ("off", off.getString("state"));
  EXPECT_EQ(0, calls.compositor);
  EXPECT_EQ(0, calls.encoder);
  EXPECT_EQ(wm::OutputWatermarkState::Off, core.outputWatermarkState());
}

TEST(OutputWatermark, LaunchHandsTheImageToCompositorAndEncoderAndClearTakesItBackForGood) {
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(true, calls));
  corevideo::rpc::JsonRpcServer server(core);
  const auto hello = server.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  ASSERT_TRUE(hello.get("ok")->asBool());
  EXPECT_EQ("trial", hello.getString("outputWatermark"));
  EXPECT_EQ(1, calls.compositor);
  EXPECT_EQ(1, calls.encoder);
  EXPECT_EQ(wm::trialWatermarkImage().get(), calls.compositorImage.get());
  EXPECT_EQ(wm::trialWatermarkImage().get(), calls.encoderImage.get());
  EXPECT_EQ("on", watermarkFact(server).getString("state"));

  const auto off = server.handle(Json::Object{{"id", "off"}, {"type", "set-output-watermark"}, {"enabled", false}});
  ASSERT_TRUE(off.get("ok")->asBool());
  EXPECT_EQ("set-output-watermark", off.getString("type"));
  EXPECT_EQ("off", off.getString("state"));
  EXPECT_EQ(2, calls.compositor);
  EXPECT_EQ(2, calls.encoder);
  EXPECT_EQ(nullptr, calls.compositorImage);
  EXPECT_EQ(nullptr, calls.encoderImage);
  EXPECT_EQ("off", watermarkFact(server).getString("state"));

  // Clear is for good: neither a second clear nor a later handshake hands anything over again; the
  // later trial handshake is refused (L2 landing I1: enabling after the window closed is refused).
  server.handle(Json::Object{{"id", "off2"}, {"type", "set-output-watermark"}, {"enabled", false}});
  const auto again = server.handle(Json::Object{{"id", "handshake2"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  ASSERT_FALSE(again.get("ok")->asBool()) << again.stringify();
  EXPECT_EQ("watermark-only-at-launch", again.get("error")->getString("code"));
  EXPECT_EQ(2, calls.compositor);
  EXPECT_EQ(2, calls.encoder);
}

TEST(OutputWatermark, UnsupportedCompositorStillMarksTheEncoder) {
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(false, calls));
  EXPECT_EQ(wm::OutputWatermarkState::Unsupported, core.setOutputWatermarkAtLaunch(true));
  EXPECT_EQ(wm::trialWatermarkImage().get(), calls.encoderImage.get()) << "ISO feeds are marked even without a compositor stage";
  EXPECT_EQ(wm::OutputWatermarkState::Unsupported, core.outputWatermarkState());
  core.clearOutputWatermark();
  EXPECT_EQ(wm::OutputWatermarkState::Off, core.outputWatermarkState());
  EXPECT_EQ(nullptr, calls.encoderImage);
}

TEST(OutputWatermark, OnlyTheFirstLaunchDecisionCounts) {
  // The first handshake decides for the process: a plain one followed by a trial one never marks a running show.
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(true, calls));
  EXPECT_EQ(wm::OutputWatermarkState::Off, core.setOutputWatermarkAtLaunch(false));
  EXPECT_EQ(wm::OutputWatermarkState::Off, core.setOutputWatermarkAtLaunch(true));
  EXPECT_EQ(0, calls.compositor);
  EXPECT_EQ(0, calls.encoder);
}

TEST(OutputWatermark, UnavailableCarriesTheWarningReason) {
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(true, calls));
  corevideo::rpc::JsonRpcServer server(core);
  server.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  calls.stageFailed = true;
  const auto fact = watermarkFact(server);
  EXPECT_EQ("unavailable", fact.getString("state"));
  EXPECT_EQ("output-watermark-unavailable", fact.getString("reason"));
  EXPECT_EQ("unavailable", wm::outputWatermarkStateName(wm::OutputWatermarkState::Unavailable));
  EXPECT_EQ("unsupported", wm::outputWatermarkStateName(wm::OutputWatermarkState::Unsupported));
  EXPECT_EQ("on", wm::outputWatermarkStateName(wm::OutputWatermarkState::On));
  EXPECT_EQ("off", wm::outputWatermarkStateName(wm::OutputWatermarkState::Off));
  EXPECT_STREQ("output-watermark-unavailable", wm::kOutputWatermarkUnavailableWarning);
}

// --- L2 landing fix wave ---------------------------------------------------------

namespace {

namespace cm = corevideo::modules;

cm::ProgramFramePreviewPixels patternedThumbnail(int width, int height, int seed) {
  cm::ProgramFramePreviewPixels pixels;
  pixels.width = width;
  pixels.height = height;
  pixels.bgra.resize(static_cast<size_t>(width) * height * 4);
  for (size_t i = 0; i < pixels.bgra.size(); ++i)
    pixels.bgra[i] = (i % 4) == 3 ? 0xFF : static_cast<uint8_t>((i * 7 + static_cast<size_t>(seed) * 13) & 0xFF);
  return pixels;
}

std::vector<uint8_t> referenceMarkedThumbnail(const cm::ProgramFramePreviewPixels& clean) {
  auto out = clean.bgra;
  const auto image = wm::trialWatermarkImage();
  wm::blendBgraPremultiplied(*image, wm::watermarkPlacement(clean.width, clean.height, image->width, image->height),
                             out.data(), clean.width * 4, clean.width, clean.height);
  return out;
}

// A compositor whose Program frames carry a CPU thumbnail, as any producer of
// `preview` does (software compositor, a buffer packet, MediaCore's synthetic
// composite). 4K canvas. Buffered: frames reach outputs as delivered packets.
class ThumbnailCompositor final : public cm::ICompositor {
 public:
  ThumbnailCompositor(bool buffered, bool withPreview) : buffered_(buffered), withPreview_(withPreview) {}
  std::string rendererName() const override { return "thumbnail-test"; }
  int programBufferFrames() const override { return buffered_ ? 3 : 0; }
  cm::ProgramFrame render(const cm::CompositorRenderPlan& plan, const std::vector<cm::VideoFrame>&) override {
    cm::ProgramFrame frame;
    frame.frameNumber = ++produced;
    frame.renderPlanId = plan.renderPlanId;
    frame.width = 3840;
    frame.height = 2160;
    if (withPreview_) frame.preview = patternedThumbnail(320, 180, produced);
    if (buffered_) {
      // The real D3D11 Program-buffer packet carries no CPU thumbnail (the
      // compositor reads `preview` only unbuffered; D3DProgramBuffer never
      // sets it): fix round 2, N1.
      auto packet = frame;
      packet.deliverySequence = produced;
      packet.preview = {};
      packet.outputPreview = {};
      packets.push_back(packet);
    }
    return frame;
  }
  bool takeDeliveredProgramFrame(cm::ProgramFrame& out, int) override {
    if (packets.empty()) return false;
    out = packets.front();
    packets.pop_front();
    return true;
  }
  bool latestDeliveredProgramFrame(cm::ProgramFrame& out) const override {
    if (packets.empty()) return false;
    out = packets.back();
    return true;
  }
  void setOutputWatermark(std::shared_ptr<const wm::WatermarkImage>) override { ++watermarkCalls; }
  std::deque<cm::ProgramFrame> packets;
  int produced = 0;
  int watermarkCalls = 0;

 private:
  bool buffered_, withPreview_;
};

class FrameEncoder final : public cm::IEncoderSink {
 public:
  void configureRecording(const cm::RecordingSessionRequest&) override {}
  cm::OutputSession start(const std::vector<std::string>&, const std::vector<std::string>&) override { return {}; }
  void submit(const cm::ProgramFrame& frame) override { frames.push_back(frame); }
  cm::OutputSession session() const override { return {}; }
  std::vector<cm::ProgramFrame> frames;
};

class FrameSender final : public cm::IOutputSender {
 public:
  cm::OutputSenderSession sync(const std::vector<std::string>&, const cm::ProgramFrame* frame, double,
                               const std::vector<cm::OutputDestinationSettings>&, const std::vector<float>*, int,
                               int) override {
    if (frame) frames.push_back(*frame);
    return {};
  }
  cm::OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  cm::OutputSenderSession recover(const std::string&, double, const std::string&) override { return {}; }
  cm::OutputSenderSession session() const override { return {}; }
  std::vector<cm::ProgramFrame> frames;
};

struct OutputRig {
  ThumbnailCompositor* compositor = nullptr;
  FrameEncoder* encoder = nullptr;
  FrameSender* sender = nullptr;
  std::unique_ptr<corevideo::core::MediaCore> core;
};

OutputRig outputRig(bool buffered, bool withPreview) {
  auto modules = cm::createStubModules();
  auto compositor = std::make_unique<ThumbnailCompositor>(buffered, withPreview);
  auto encoder = std::make_unique<FrameEncoder>();
  auto sender = std::make_unique<FrameSender>();
  OutputRig rig;
  rig.compositor = compositor.get();
  rig.encoder = encoder.get();
  rig.sender = sender.get();
  modules.compositor = std::move(compositor);
  modules.encoder = std::move(encoder);
  modules.outputSender = std::move(sender);
  rig.core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
  return rig;
}

// The CPU picture each fallback consumer reads (recording thumbnail, NDI
// PREVIEW-THUMBNAIL, raw stream, SHM vcam publish(frame), framer tick): all
// read programOutputThumbnail(frame) of the frame they are handed.
void expectThumbnail(const cm::ProgramFrame& frame, bool trial, const char* consumer) {
  const auto& thumbnail = cm::programOutputThumbnail(frame);
  ASSERT_FALSE(frame.preview.bgra.empty()) << consumer;
  if (trial) {
    EXPECT_EQ(thumbnail.bgra, referenceMarkedThumbnail(frame.preview)) << consumer << ": the fallback is not marked";
    EXPECT_NE(thumbnail.bgra, frame.preview.bgra) << consumer;
  } else {
    EXPECT_EQ(&thumbnail, &frame.preview) << consumer << ": licensed must read the very same preview (no copy)";
    EXPECT_TRUE(frame.outputPreview.bgra.empty()) << consumer << ": licensed got a marked copy";
  }
}

}  // namespace

// C1: buffered (production default) and unbuffered, trial and licensed, the
// frames the encoder (recording) and the network senders (NDI, raw stream)
// are handed carry the marked fallback thumbnail on a trial, and the untouched
// preview object licensed. 4K canvas, thumbnail 320x180.
TEST(OutputWatermark, EveryCpuFallbackFrameIsMarkedOnATrialBufferedAndUnbuffered) {
  for (const bool buffered : {false, true}) {
    for (const bool trial : {true, false}) {
      std::printf("[wm-test] case %s %s\n", buffered ? "buffered" : "unbuffered", trial ? "trial" : "licensed");
      auto rig = outputRig(buffered, true);
      if (trial) rig.core->setOutputWatermarkAtLaunch(true);
      rig.core->enableAudioOutputWorker();
      (void)rig.core->applyCommand(Json::Object{{"type", "start-program-output"},
                                                {"destinations", Json::Array{"recording", "ndi"}}});
      std::mutex coreMutex;
      for (int i = 0; i < 3; ++i) {
        rig.core->renderDisplayTick();
        rig.core->renderVideoOutputTick(coreMutex);
      }
      ASSERT_FALSE(rig.encoder->frames.empty());
      ASSERT_FALSE(rig.sender->frames.empty());
      for (const auto& frame : rig.encoder->frames) {
        EXPECT_EQ(frame.width, 3840);
        if (buffered) {
          // Nothing to mark and nothing clean: the packet has no CPU picture.
          EXPECT_TRUE(cm::programOutputThumbnail(frame).bgra.empty()) << "recording";
        } else {
          expectThumbnail(frame, trial, "recording");
        }
      }
      for (const auto& frame : rig.sender->frames) {
        if (buffered) EXPECT_TRUE(cm::programOutputThumbnail(frame).bgra.empty()) << "sender";
        else expectThumbnail(frame, trial, "sender");
      }
    }
  }
}

// C1: a producer that leaves `preview` empty (the GPU compositor in buffered
// mode): MediaCore's synthetic CPU composite becomes the thumbnail, and it is
// marked for the outputs on a trial; `preview` itself stays clean for the UI.
TEST(OutputWatermark, MediaCoreSyntheticThumbnailIsMarkedForOutputsOnATrial) {
  for (const bool trial : {true, false}) {
    std::printf("[wm-test] case %s\n", trial ? "trial" : "licensed");
    auto rig = outputRig(false, false);
    if (trial) rig.core->setOutputWatermarkAtLaunch(true);
    // The direct (no video tick) path: the command ticks the full render and
    // hands work.programFrame to the encoder.
    (void)rig.core->applyCommand(Json::Object{{"type", "start-program-output"},
                                              {"destinations", Json::Array{"recording"}}});
    (void)rig.core->applyCommand(Json::Object{{"type", "start-program-output"},
                                              {"destinations", Json::Array{"recording"}}});
    ASSERT_FALSE(rig.encoder->frames.empty());
    const auto& frame = rig.encoder->frames.back();
    ASSERT_FALSE(frame.preview.bgra.empty()) << "MediaCore filled no synthetic thumbnail";
    expectThumbnail(frame, trial, "recording");
  }
}

// I1: a licensed production core is never sent a handshake (the shell adopts
// its bootstrap line). The launch window still closes: at the first command
// other than handshake/ping, and when a Program frame reaches an output.
// After that a trial handshake is refused and nothing is marked.
TEST(OutputWatermark, TrialHandshakeAfterAnyCommandIsRefused) {
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(true, calls));
  corevideo::rpc::JsonRpcServer server(core);
  server.handle(Json::Object{{"id", "p"}, {"type", "ping"}});  // a heartbeat does not close it
  server.handle(Json::Object{{"id", "s"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
  const auto late = server.handle(Json::Object{{"id", "h"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  ASSERT_FALSE(late.get("ok")->asBool()) << late.stringify();
  EXPECT_EQ("watermark-only-at-launch", late.get("error")->getString("code"));
  EXPECT_EQ(0, calls.compositor);
  EXPECT_EQ(0, calls.encoder);
  EXPECT_EQ("off", watermarkFact(server).getString("state"));
}

TEST(OutputWatermark, LicensedBootstrapCoreCannotBeMarkedAfterAFrameReachesAnOutput) {
  auto rig = outputRig(true, true);
  corevideo::rpc::JsonRpcServer server(*rig.core);
  (void)server.handshake();  // the announce line only, as a licensed shell sees it
  rig.core->enableAudioOutputWorker();
  // Outputs started through MediaCore directly (not through handle), then one
  // Program frame delivered to them: the delivery alone closes the window.
  (void)rig.core->applyCommand(Json::Object{{"type", "start-program-output"},
                                            {"destinations", Json::Array{"recording"}}});
  std::mutex coreMutex;
  rig.core->renderDisplayTick();
  rig.core->renderVideoOutputTick(coreMutex);
  ASSERT_FALSE(rig.encoder->frames.empty());
  const auto late = server.handle(Json::Object{{"id", "h"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  ASSERT_FALSE(late.get("ok")->asBool()) << late.stringify();
  EXPECT_EQ("watermark-only-at-launch", late.get("error")->getString("code"));
  EXPECT_EQ(wm::OutputWatermarkState::Off, rig.core->outputWatermarkState());
  const size_t before = rig.encoder->frames.size();
  rig.core->renderDisplayTick();
  rig.core->renderVideoOutputTick(coreMutex);
  ASSERT_GT(rig.encoder->frames.size(), before);
  // The real buffered packet has no CPU thumbnail; nothing was marked onto it.
  EXPECT_TRUE(rig.encoder->frames.back().outputPreview.bgra.empty()) << "recording after the refused handshake";
  EXPECT_EQ(0, rig.compositor->watermarkCalls) << "the compositor was handed an image";
}

TEST(OutputWatermark, RepeatedTrialHandshakeOnAMarkedCoreIsAnswered) {
  WatermarkCalls calls;
  corevideo::core::MediaCore core(recordingModules(true, calls));
  corevideo::rpc::JsonRpcServer server(core);
  ASSERT_TRUE(server.handle(Json::Object{{"id", "1"}, {"type", "handshake"}, {"outputWatermark", "trial"}})
                  .get("ok")->asBool());
  server.handle(Json::Object{{"id", "s"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
  const auto again = server.handle(Json::Object{{"id", "2"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  ASSERT_TRUE(again.get("ok")->asBool()) << "asking again for what is already on is not enabling";
  EXPECT_EQ("trial", again.getString("outputWatermark"));
  EXPECT_EQ(1, calls.compositor);
}

// I2: the GPU taps. Every read of the Program render target in the D3D11
// compositor sits in an allow-listed producer, monitor or signature reader;
// every output tap takes the one output source (marked on a trial). A new
// output that reads renderTarget_ directly fails here.
TEST(OutputWatermark, CompositorOutputTapsReadOnlyTheOutputSource) {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(COREVIDEO_REPO_ROOT) / "native" / "src" / "modules" / "D3D11CompositorAdapter.cpp";
  std::ifstream file(path, std::ios::binary);
  ASSERT_TRUE(file) << path.string();
  struct Allowed { const char* function; const char* why; };
  const Allowed allowed[] = {
      {"ensureRenderTarget", "creates the render target"},
      {"readProgramPixelSignature", "the Studio pixel signature (monitor; must stay clean)"},
      {"readProgramFramePreview", "the Studio thumbnail `preview` (UI; outputs get outputPreview)"},
      {"exportSharedTexture", "the Program monitor's shared texture (display; must stay clean)"},
      {"applyOutputWatermark", "the stage: copies Program and returns the output source"},
  };
  // The only two reads allowed inside renderImmediate: the licensed output
  // source itself, and the Program buffer's display argument.
  const char* const renderImmediateLines[] = {
      "ID3D11Texture2D* outputSource = renderTarget_.get();",
      "buffer->submit(context_.get(), renderTarget_.get(), outputSource,",
  };
  // A member function header: 2-space indent, a call-like name, no ';' before
  // its body. One-liners (`  void f() { ... }`) and K&R braces (`  void f()`
  // with `{` on the next line) count too (fix round 2, M-b).
  const auto isHeader = [](const std::string& line, std::string& name) {
    if (line.size() < 3 || line[0] != ' ' || line[1] != ' ' || line[2] == ' ' || !std::isalpha(static_cast<unsigned char>(line[2])))
      return false;
    const auto brace = line.find('{');
    const auto prefix = line.substr(0, brace);
    const auto paren = prefix.find('(');
    if (paren == std::string::npos || prefix.find(';') != std::string::npos || prefix.find('=') < paren) return false;
    const auto trimmed = prefix.substr(0, prefix.find_last_not_of(" \r") + 1);
    const auto endsWith = [&](const char* tail) {
      const std::string t(tail);
      return trimmed.size() >= t.size() && trimmed.compare(trimmed.size() - t.size(), t.size(), t) == 0;
    };
    if (trimmed.empty() || !(brace != std::string::npos || endsWith("(") || endsWith(",") || endsWith(")") ||
                             endsWith("const") || endsWith("override") || endsWith("noexcept")))
      return false;
    size_t end = paren;
    size_t start = end;
    while (start > 0 && (std::isalnum(static_cast<unsigned char>(line[start - 1])) || line[start - 1] == '_')) --start;
    if (start == end) return false;
    name = line.substr(start, end - start);
    return name != "if" && name != "for" && name != "while" && name != "switch" && name != "return";
  };
  std::string line, function;
  int number = 0, offenders = 0, reads = 0;
  bool tapVcam = false, tapEncoder = false, tapBuffer = false;
  while (std::getline(file, line)) {
    ++number;
    const auto comment = line.find("//");
    const auto code = comment == std::string::npos ? line : line.substr(0, comment);
    std::string name;
    if (isHeader(code, name)) function = name;
    tapVcam |= code.find("exportVcamSharedTexture(outputSource)") != std::string::npos;
    tapEncoder |= code.find("exportEncoderSharedTexture(frame, submitPixels, outputSource)") != std::string::npos;
    tapBuffer |= code.find("renderTarget_.get(), outputSource, frame") != std::string::npos;
    // Any use of the render target other than a null check is a read
    // (`.get()`, `.Get()`, passing it, binding an alias). The member
    // declaration itself is not a use.
    bool read = false;
    if (code.find("ComPtrLite<ID3D11Texture2D> renderTarget_;") == std::string::npos) {
      for (size_t at = code.find("renderTarget_"); at != std::string::npos; at = code.find("renderTarget_", at + 1)) {
        const size_t after = at + std::string("renderTarget_").size();
        const bool wordEnd = after >= code.size() || !(std::isalnum(static_cast<unsigned char>(code[after])) || code[after] == '_');
        const bool wordStart = at == 0 || !(std::isalnum(static_cast<unsigned char>(code[at - 1])) || code[at - 1] == '_');
        if (!wordEnd || !wordStart) continue;  // renderTargetView_, a longer name
        const bool nullCheck = at > 0 && code[at - 1] == '!';
        const bool truthy = code.compare(after, 3, " &&") == 0 || code.compare(after, 3, " ||") == 0;
        if (!nullCheck && !truthy) read = true;
      }
    }
    if (!read) continue;
    ++reads;
    bool ok = false;
    for (const auto& item : allowed) ok |= function == item.function;
    if (function == "renderImmediate")
      for (const char* allowedLine : renderImmediateLines) ok |= code.find(allowedLine) != std::string::npos;
    if (!ok) {
      ++offenders;
      EXPECT_TRUE(false) << "D3D11CompositorAdapter.cpp:" << number << " (" << function
                    << ") reads renderTarget_ directly; an output tap must take outputSource: " << line;
    }
  }
  EXPECT_GT(reads, 5);
  EXPECT_EQ(offenders, 0);
  EXPECT_TRUE(tapVcam) << "the vcam tap no longer takes outputSource";
  EXPECT_TRUE(tapEncoder) << "the encoder tap no longer takes outputSource";
  EXPECT_TRUE(tapBuffer) << "the Program buffer's NV12 no longer takes outputSource";
}

// Fix round 2, M-a: requests the live loop answers without handle() (the
// graphics fetches, comms, zoom-snapshot) close the launch window too.
TEST(OutputWatermark, LockFreeRequestsCloseTheLaunchWindow) {
  for (const char* first : {"graphics-template-catalog-fetch", "graphics-template-thumbnail-fetch"}) {
    corevideo::core::MediaCore core(cm::createStubModules());
    corevideo::rpc::JsonRpcServer server(core);
    std::istringstream input(
        std::string("{\"id\":\"f\",\"type\":\"") + first +
        "\",\"templates\":[{\"templateId\":\"x\",\"templateVersion\":1}],\"keys\":[\"k\"]}\n"
        "{\"id\":\"h\",\"type\":\"handshake\",\"outputWatermark\":\"trial\"}\n");
    std::ostringstream output;
    server.run(input, output);
    std::istringstream lines(output.str());
    std::string line, error;
    bool answered = false;
    while (std::getline(lines, line)) {
      const auto message = Json::parse(line, &error);
      if (!message || message->getString("id") != "h") continue;
      answered = true;
      EXPECT_FALSE(message->get("ok")->asBool()) << first << ": " << line;
      if (const auto* err = message->get("error")) EXPECT_EQ("watermark-only-at-launch", err->getString("code")) << first;
    }
    EXPECT_TRUE(answered) << first;
    EXPECT_EQ(wm::OutputWatermarkState::Off, core.outputWatermarkState()) << first;
  }
}
