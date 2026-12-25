// The D3D11 trial output-watermark stage (platform phase 2, Task 7;
// docs/reference/output-watermark.md). Every test runs the production Program
// compositor on WARP, so the pixel goldens do not depend on this PC's GPU.
//
// The goldens below were captured on the tree BEFORE the stage existed
// (d3f766aee plus this file, the WARP factory seam, and the vcam tap device
// opened on the render device's adapter so a WARP render device has a tap):
// a licensed show must stay byte-identical on every output tap. The vcam and
// the slot NV12 share one shader and so one hash; so do both encoder reads.

#include <gtest/gtest.h>

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "compositor/ComPtrLite.h"
#include "core/BarsToneSource.h"
#include "modules/D3D11CompositorTestSeams.h"
#include "modules/Interfaces.h"
#include "modules/IsoEncoderInputSeam.h"
#include "EncoderCapacityProbeTestSupport.h"
#include "modules/Sha256.h"
#include "modules/D3DOutputWatermark.h"
#include "modules/GraphicsKeyPixels.h"
#include "modules/VirtualCameraFrame.h"
#include "compositor/OutputWatermark.h"

namespace {

namespace cm = corevideo::modules;
using cm::ComPtrLite;
using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------- goldens --
// SHA-256 of each output tap for the fixed plan (bars, a still and a lower
// third at 1920x1080) on WARP, captured on the pre-stage tree.
constexpr const char* kGoldenUnbufferedVcamNv12 = "ef27bef35d1bb039973212458b6d6071766d3de3ebc2ae330d6ee20872751926";
constexpr const char* kGoldenUnbufferedEncoderBgra = "c1deb464439e48fc77feff232c04341e92dcc8f9927eb853788a883abbe6bbbf";
constexpr const char* kGoldenBufferedEncoderBgra = "c1deb464439e48fc77feff232c04341e92dcc8f9927eb853788a883abbe6bbbf";
constexpr const char* kGoldenBufferedSlotNv12 = "ef27bef35d1bb039973212458b6d6071766d3de3ebc2ae330d6ee20872751926";

std::string hex(const std::array<uint8_t, 32>& digest) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const auto byte : digest) { out.push_back(digits[byte >> 4]); out.push_back(digits[byte & 15]); }
  return out;
}
std::string sha(const std::vector<uint8_t>& bytes) {
  return hex(cm::hashing::sha256(bytes.data(), bytes.size()));
}

// ------------------------------------------------------------- the plan --
std::shared_ptr<const std::vector<uint8_t>> stillPixels(int width, int height) {
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      uint8_t* p = pixels->data() + (static_cast<size_t>(y) * width + x) * 4;
      p[0] = static_cast<uint8_t>(40 + (x * 180) / width);
      p[1] = static_cast<uint8_t>(30 + (y * 200) / height);
      p[2] = static_cast<uint8_t>(((x / 40) + (y / 40)) % 2 ? 210 : 60);
      p[3] = 255;
    }
  }
  return pixels;
}

cm::VideoFrame bgraFrame(const std::string& id, int width, int height,
                         std::shared_ptr<const std::vector<uint8_t>> pixels) {
  cm::VideoFrame frame;
  frame.participantId = id;
  frame.width = frame.pixelWidth = frame.naturalWidth = width;
  frame.height = frame.pixelHeight = frame.naturalHeight = height;
  frame.pixelStride = width * 4;
  frame.frameId = 1;
  frame.timestampMs = 16;
  frame.pixels = std::move(pixels);
  return frame;
}

cm::CompositorRenderPlanLayer videoLayer(const std::string& id, int order, cm::CompositorLayerRect rect) {
  cm::CompositorRenderPlanLayer layer;
  layer.layerId = "route:" + id;
  layer.kind = "participant-video";
  layer.sourceId = "zoom:" + id;
  layer.participantId = id;
  layer.order = order;
  layer.rect = rect;
  return layer;
}

struct Show {
  cm::CompositorRenderPlan plan;
  std::vector<cm::VideoFrame> frames;
};

// Bars full frame, a still picture-in-picture, a lower third.
Show fixedShow(int width = 1920, int height = 1080, bool key = false) {
  Show show;
  auto& plan = show.plan;
  plan.renderPlanId = "output-watermark:fixed";
  plan.sceneId = "output-watermark";
  plan.width = width;
  plan.height = height;
  plan.fps = 60;
  plan.skipCpuReadback = false;
  plan.fullProgramReadback = true;
  plan.graphicsKeyReadback = key;
  plan.layers.push_back(videoLayer("bars", 0, {0.f, 0.f, 1.f, 1.f}));
  plan.layers.push_back(videoLayer("still", 1, {0.6f, 0.05f, 0.35f, 0.35f}));
  cm::CompositorRenderPlanLayer lowerThird;
  lowerThird.layerId = "overlay:lt:lower-third";
  lowerThird.kind = "overlay";
  lowerThird.order = 10;
  lowerThird.rect = {0.05f, 0.72f, 0.6f, 0.14f};
  lowerThird.opacity = 1.f;
  lowerThird.hasOverlayContent = true;
  lowerThird.overlay.title = "ADA OTIENO";
  lowerThird.overlay.org = "OUTPUT WATERMARK";
  lowerThird.overlay.keyPhase = "on-air";
  lowerThird.overlay.keyProgress = 1.f;
  lowerThird.overlay.brandColor = "#44c1a1";
  if (key) lowerThird.graphicsInstanceId = "lower-third";
  plan.layers.push_back(lowerThird);
  show.frames.push_back(bgraFrame("bars", width, height, corevideo::core::makeRp219BarsBgra(width, height)));
  show.frames.push_back(bgraFrame("still", 640, 360, stillPixels(640, 360)));
  return show;
}

bool preparing(const cm::ProgramFrame& frame) {
  return std::find(frame.warnings.begin(), frame.warnings.end(), "graphics-preparing") != frame.warnings.end();
}

// ---------------------------------------------------- reading the taps --
struct WarpReader {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  WarpReader() {
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
      throw std::runtime_error("WARP device unavailable");
  }
  // A keyed-mutex shared texture by handle: acquire key 1 (a new frame), copy to
  // staging, hand key 0 back. Tightly packed BGRA, or empty when no new frame.
  std::vector<uint8_t> readShared(const std::string& handleHex, int timeoutMs) {
    if (handleHex.empty()) return {};
    const auto handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(handleHex, nullptr, 16)));
    ComPtrLite<ID3D11Texture2D> opened;
    if (FAILED(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(opened.put()))))
      return {};
    ComPtrLite<IDXGIKeyedMutex> mutex;
    if (FAILED(opened->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(mutex.put())))) return {};
    if (mutex->AcquireSync(1, static_cast<DWORD>(timeoutMs)) != S_OK) return {};
    D3D11_TEXTURE2D_DESC desc{};
    opened->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0;
    ComPtrLite<ID3D11Texture2D> staging;
    std::vector<uint8_t> out;
    if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put()))) {
      context->CopyResource(staging.get(), opened.get());
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        out.resize(static_cast<size_t>(desc.Width) * desc.Height * 4);
        for (UINT y = 0; y < desc.Height; ++y)
          std::memcpy(out.data() + static_cast<size_t>(y) * desc.Width * 4,
                      static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                      static_cast<size_t>(desc.Width) * 4);
        context->Unmap(staging.get(), 0);
      }
    }
    mutex->ReleaseSync(0);
    return out;
  }
};

// What every tap carried for one settled (graphics prepared) Program.
struct Taps {
  std::vector<uint8_t> vcamNv12;       // unbuffered: the vcam tap
  std::vector<uint8_t> encoderBgra;    // the encoder shared texture
  std::vector<uint8_t> displayBgra;    // unbuffered: exportSharedTexture (the Program monitor)
  std::vector<uint8_t> slotNv12;       // buffered: the Program-buffer slot NV12
  std::vector<uint8_t> multiviewBgra;  // the multiview export
  uint32_t signature = 0;              // unbuffered: programPixelSignature
  std::vector<uint8_t> preview;        // unbuffered: the CPU preview readback
  std::vector<std::string> warnings;   // the settled frame's warnings
  cm::ProgramFrame settled;
};

// Two consecutive identical reads: the tap is carrying the settled picture.
template <typename Read>
std::vector<uint8_t> stable(Read read, const char* what) {
  const auto limit = Clock::now() + std::chrono::seconds(20);
  std::vector<uint8_t> previous;
  while (Clock::now() < limit) {
    auto current = read();
    if (std::getenv("COREVIDEO_WATERMARK_TEST_TRACE"))
      std::printf("[output-watermark-test] %s read %zu bytes %s\n", what, current.size(), current.empty() ? "-" : sha(current).c_str());
    if (!current.empty()) {
      if (current == previous) return current;
      previous = std::move(current);
    }
  }
  throw std::runtime_error(std::string("no stable ") + what);
}

cm::CompositorRenderPlan multiviewPlan(const Show& show) {
  auto plan = show.plan;
  plan.renderPlanId = "output-watermark:multiview";
  plan.width = 960;
  plan.height = 540;
  plan.fullProgramReadback = false;
  plan.graphicsKeyReadback = false;
  plan.skipCpuReadback = true;
  return plan;
}

// Unbuffered: the vcam tap, the encoder texture, the display texture, the
// multiview, the pixel signature and the preview.
Taps runUnbuffered(cm::ICompositor& compositor, const Show& show, int settleFrames = 3) {
  WarpReader reader;
  Taps taps;
  const auto limit = Clock::now() + std::chrono::seconds(20);
  cm::ProgramFrame frame;
  for (;;) {
    frame = compositor.render(show.plan, show.frames);
    if (!preparing(frame)) break;
    if (Clock::now() >= limit) throw std::runtime_error("graphics preparation timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  for (int i = 0; i < settleFrames; ++i) frame = compositor.render(show.plan, show.frames);
  taps.settled = frame;
  taps.signature = frame.programPixelSignature;
  taps.preview = frame.preview.bgra;
  taps.warnings = frame.warnings;
  std::shared_ptr<const std::vector<uint8_t>> drained;
  int w = 0, h = 0;
  while (compositor.takeVcamNv12Shared(drained, w, h)) {}
  taps.vcamNv12 = stable([&] {
    auto rendered = compositor.render(show.plan, show.frames);
    std::shared_ptr<const std::vector<uint8_t>> nv12;
    const auto wait = Clock::now() + std::chrono::milliseconds(200);
    while (Clock::now() < wait) {
      if (compositor.takeVcamNv12Shared(nv12, w, h) && nv12) return *nv12;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return std::vector<uint8_t>{};
  }, "vcam NV12");
  taps.encoderBgra = stable([&] {
    auto rendered = compositor.render(show.plan, show.frames);
    return reader.readShared(rendered.encoderSharedTexture.sharedHandleHex, 200);
  }, "encoder texture");
  taps.displayBgra = stable([&] {
    auto rendered = compositor.render(show.plan, show.frames);
    return reader.readShared(rendered.sharedTexture.sharedHandleHex, 200);
  }, "display texture");
  const auto mvPlan = multiviewPlan(show);
  taps.multiviewBgra = stable([&] {
    (void)compositor.render(show.plan, show.frames);
    const auto exported = compositor.renderMultiview(mvPlan, show.frames);
    return reader.readShared(exported.sharedHandleHex, 200);
  }, "multiview");
  return taps;
}

// Buffered (depth 3): the encoder texture and the Program-buffer slot NV12 of
// frames rendered after the graphics settled.
Taps runBuffered(cm::ICompositor& compositor, const Show& show) {
  WarpReader reader;
  Taps taps;
  compositor.configureProgramBuffer(3);
  const auto limit = Clock::now() + std::chrono::seconds(30);
  int64_t settledFrame = -1;
  std::vector<uint8_t> previousNv12, previousEncoder, previousDisplay;
  const auto anchor = Clock::now();
  for (int i = 0; Clock::now() < limit; ++i) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(i * 1'000'000'000LL / 60));
    auto frame = compositor.render(show.plan, show.frames);
    if (settledFrame < 0 && !preparing(frame) && frame.gpuComposed) settledFrame = frame.frameNumber + 2;
    if (settledFrame >= 0 && frame.frameNumber >= settledFrame && taps.encoderBgra.empty()) {
      auto encoder = reader.readShared(frame.encoderSharedTexture.sharedHandleHex, 0);
      if (!encoder.empty()) {
        if (encoder == previousEncoder) taps.encoderBgra = std::move(encoder);
        else previousEncoder = std::move(encoder);
      }
    }
    cm::ProgramFrame delivered;
    while (compositor.takeDeliveredProgramFrame(delivered, 0)) {
      if (settledFrame < 0 || delivered.frameNumber < settledFrame || !delivered.programNv12Shared) continue;
      if (taps.slotNv12.empty()) {
        if (*delivered.programNv12Shared == previousNv12) {
          taps.slotNv12 = previousNv12;
          taps.settled = delivered;
          taps.warnings = delivered.warnings;
        } else {
          previousNv12 = *delivered.programNv12Shared;
        }
      }
    }
    // The shell's display texture (the Program monitor), from the buffer's display copy.
    cm::ProgramFrame latest;
    if (!taps.slotNv12.empty() && taps.displayBgra.empty() && compositor.latestDeliveredProgramFrame(latest) &&
        latest.frameNumber >= settledFrame) {
      auto display = reader.readShared(latest.sharedTexture.sharedHandleHex, 0);
      if (!display.empty()) {
        if (display == previousDisplay) taps.displayBgra = std::move(display);
        else previousDisplay = std::move(display);
      }
    }
    if (!taps.slotNv12.empty() && !taps.encoderBgra.empty() && !taps.displayBgra.empty()) return taps;
  }
  throw std::runtime_error("buffered taps did not settle");
}

std::unique_ptr<cm::ICompositor> warpCompositor() {
  auto compositor = cm::createD3D11WarpCompositorForTest();
  if (!compositor) throw std::runtime_error("WARP compositor unavailable");
  return compositor;
}


namespace wm = corevideo::compositor;

// The licensed baseline at 1080p, measured once per test run.
struct Baseline { Taps unbuffered, buffered; };
const Baseline& licensed() {
  static const Baseline baseline = [] {
    const auto show = fixedShow();
    Baseline value;
    { auto compositor = warpCompositor(); value.unbuffered = runUnbuffered(*compositor, show); }
    { auto compositor = warpCompositor(); value.buffered = runBuffered(*compositor, show); }
    return value;
  }();
  return baseline;
}

bool hasWarning(const std::vector<std::string>& warnings, const char* warning) {
  return std::find(warnings.begin(), warnings.end(), warning) != warnings.end();
}

bool insideRect(const wm::WatermarkRect& rect, int x, int y) {
  return x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
}

// Marked BGRA vs reference (clean + CPU blend): within `tolerance` inside the
// rect, byte-identical outside it. Returns the worst difference inside.
int expectBgraMarked(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& marked, int width, int height,
                     const char* what, int tolerance = 1) {
  const auto image = wm::trialWatermarkImage();
  const auto rect = wm::watermarkPlacement(width, height, image->width, image->height);
  auto reference = clean;
  wm::blendBgraPremultiplied(*image, rect, reference.data(), width * 4, width, height);
  EXPECT_EQ(reference.size(), marked.size());
  if (reference.size() != marked.size()) return 255;
  int worst = 0;
  size_t outsideMismatch = 0;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      for (int c = 0; c < 4; ++c) {
        const size_t i = (static_cast<size_t>(y) * width + x) * 4 + c;
        if (insideRect(rect, x, y)) worst = std::max(worst, std::abs(int(reference[i]) - int(marked[i])));
        else if (reference[i] != marked[i]) ++outsideMismatch;
      }
  std::printf("[output-watermark-test] %s %dx%d rect {%d,%d,%d,%d} max_diff_inside=%d outside_mismatch=%zu\n", what,
              width, height, rect.x, rect.y, rect.width, rect.height, worst, outsideMismatch);
  EXPECT_LE(worst, tolerance) << what;
  EXPECT_EQ(outsideMismatch, 0u) << what;
  EXPECT_FALSE(clean == marked) << what << ": no mark";
  return worst;
}

// Marked NV12 vs BT.709 of the reference BGRA (convertBgraToNv12, the tap's
// own maths): within 1 inside the rect; outside it, byte-identical to the
// clean NV12 (the rect is even, so no chroma block straddles it).
void expectNv12Marked(const std::vector<uint8_t>& cleanBgra, const std::vector<uint8_t>& cleanNv12,
                      const std::vector<uint8_t>& marked, const char* what) {
  const int width = 1920, height = 1080;
  const auto image = wm::trialWatermarkImage();
  const auto rect = wm::watermarkPlacement(width, height, image->width, image->height);
  auto referenceBgra = cleanBgra;
  wm::blendBgraPremultiplied(*image, rect, referenceBgra.data(), width * 4, width, height);
  std::vector<uint8_t> reference;
  ASSERT_TRUE(cm::convertBgraToNv12(referenceBgra.data(), width, height, reference));
  ASSERT_EQ(marked.size(), reference.size());
  ASSERT_EQ(cleanNv12.size(), reference.size());
  int worst = 0;
  size_t outsideMismatch = 0;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const size_t i = static_cast<size_t>(y) * width + x;
      if (insideRect(rect, x, y)) worst = std::max(worst, std::abs(int(reference[i]) - int(marked[i])));
      else if (cleanNv12[i] != marked[i]) ++outsideMismatch;
    }
  const size_t uv = static_cast<size_t>(width) * height;
  for (int y = 0; y < height / 2; ++y)
    for (int x = 0; x < width; ++x) {
      const size_t i = uv + static_cast<size_t>(y) * width + x;
      if (insideRect(rect, (x / 2) * 2, y * 2)) worst = std::max(worst, std::abs(int(reference[i]) - int(marked[i])));
      else if (cleanNv12[i] != marked[i]) ++outsideMismatch;
    }
  std::printf("[output-watermark-test] %s nv12 max_diff_inside=%d outside_mismatch=%zu\n", what, worst, outsideMismatch);
  EXPECT_LE(worst, 1) << what;
  EXPECT_EQ(outsideMismatch, 0u) << what;
}

// The straight-alpha NDI key for the frame just rendered (KeyRig in D3D11CompositorTest.cpp).
std::vector<uint8_t> readKey(cm::ICompositor& compositor, const Show& show, int& width, int& height) {
  const auto limit = Clock::now() + std::chrono::seconds(20);
  std::vector<uint8_t> previous;
  while (Clock::now() < limit) {
    const auto program = compositor.render(show.plan, show.frames);
    const auto frameLimit = Clock::now() + std::chrono::milliseconds(500);
    while (Clock::now() < frameLimit) {
      cm::GraphicsKeySelection key;
      const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
      if (compositor.selectGraphicsKey(program.frameNumber, nowMs, key) && !key.stale && key.exact && key.frame.bgra) {
        width = key.frame.width; height = key.frame.height;
        if (*key.frame.bgra == previous) return previous;
        previous = *key.frame.bgra;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  throw std::runtime_error("no stable graphics key");
}

}  // namespace

// Step 1 (captured before the stage existed): a licensed show is byte-identical
// on every output tap, buffered and unbuffered.
TEST(D3D11OutputWatermark, LicensedOutputsMatchPreStageGolden) {
  const auto& unbuffered = licensed().unbuffered;
  const auto& buffered = licensed().buffered;
  const auto vcam = sha(unbuffered.vcamNv12), encoder = sha(unbuffered.encoderBgra);
  const auto bufferedEncoder = sha(buffered.encoderBgra), slot = sha(buffered.slotNv12);
  std::printf("[output-watermark-golden] unbuffered vcam_nv12=%s (%zu bytes)\n", vcam.c_str(), unbuffered.vcamNv12.size());
  std::printf("[output-watermark-golden] unbuffered encoder_bgra=%s (%zu bytes)\n", encoder.c_str(), unbuffered.encoderBgra.size());
  std::printf("[output-watermark-golden] buffered encoder_bgra=%s (%zu bytes)\n", bufferedEncoder.c_str(), buffered.encoderBgra.size());
  std::printf("[output-watermark-golden] buffered slot_nv12=%s (%zu bytes)\n", slot.c_str(), buffered.slotNv12.size());
  EXPECT_EQ(unbuffered.vcamNv12.size(), 1920u * 1080u * 3u / 2u);
  EXPECT_EQ(unbuffered.encoderBgra.size(), 1920u * 1080u * 4u);
  EXPECT_EQ(buffered.slotNv12.size(), 1920u * 1080u * 3u / 2u);
  EXPECT_EQ(std::string(kGoldenUnbufferedVcamNv12), vcam);
  EXPECT_EQ(std::string(kGoldenUnbufferedEncoderBgra), encoder);
  EXPECT_EQ(std::string(kGoldenBufferedEncoderBgra), bufferedEncoder);
  EXPECT_EQ(std::string(kGoldenBufferedSlotNv12), slot);
}


// A licensed show never touches the stage: no copy, no stage texture, no slot
// output texture, no warning, state Off.
TEST(D3D11OutputWatermark, LicensedTakesNoExtraCopyOrAllocation) {
  cm::resetOutputWatermarkCountersForTest();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  EXPECT_TRUE(compositor->supportsOutputWatermark());
  const auto unbuffered = runUnbuffered(*compositor, show);
  auto bufferedCompositor = warpCompositor();
  const auto buffered = runBuffered(*bufferedCompositor, show);
  auto& counters = cm::outputWatermarkCountersForTest();
  EXPECT_EQ(counters.watermarkCopies.load(), 0u);
  EXPECT_EQ(counters.stageAllocations.load(), 0u);
  EXPECT_EQ(counters.slotOutputTextures.load(), 0u);
  EXPECT_EQ(counters.cpuPreviewMarks.load(), 0u);
  EXPECT_EQ(counters.stateTransitionsLogged.load(), 0u);
  EXPECT_TRUE(unbuffered.settled.outputPreview.bgra.empty());  // no thumbnail copy either
  EXPECT_FALSE(unbuffered.settled.preview.bgra.empty());
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Off);
  EXPECT_TRUE(bufferedCompositor->outputWatermarkState() == wm::OutputWatermarkState::Off);
  EXPECT_FALSE(hasWarning(unbuffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_FALSE(hasWarning(buffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_EQ(sha(unbuffered.vcamNv12), std::string(kGoldenUnbufferedVcamNv12));
  EXPECT_EQ(sha(buffered.slotNv12), std::string(kGoldenBufferedSlotNv12));
}

// A trial marks the virtual camera (and so the Zoom send), the encoder texture
// and the Program-buffer NV12: the rect matches the CPU reference within 1,
// every other byte is the licensed byte.
TEST(D3D11OutputWatermark, TrialMarksVcamEncoderAndSlotNv12) {
  const auto& clean = licensed();
  cm::resetOutputWatermarkCountersForTest();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::On);
  const auto unbuffered = runUnbuffered(*compositor, show);
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::On);
  EXPECT_FALSE(hasWarning(unbuffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  expectBgraMarked(clean.unbuffered.encoderBgra, unbuffered.encoderBgra, 1920, 1080, "unbuffered encoder");
  expectNv12Marked(clean.unbuffered.encoderBgra, clean.unbuffered.vcamNv12, unbuffered.vcamNv12, "vcam");

  auto bufferedCompositor = warpCompositor();
  bufferedCompositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto buffered = runBuffered(*bufferedCompositor, show);
  EXPECT_TRUE(bufferedCompositor->outputWatermarkState() == wm::OutputWatermarkState::On);
  EXPECT_FALSE(hasWarning(buffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  expectBgraMarked(clean.buffered.encoderBgra, buffered.encoderBgra, 1920, 1080, "buffered encoder");
  expectNv12Marked(clean.buffered.encoderBgra, clean.buffered.slotNv12, buffered.slotNv12, "slot");
  auto& counters = cm::outputWatermarkCountersForTest();
  EXPECT_GT(counters.watermarkCopies.load(), 0u);
  EXPECT_GT(counters.slotOutputTextures.load(), 0u);
  // One stage copy per compositor, allocated once (two compositors here).
  EXPECT_EQ(counters.stageAllocations.load(), 2u);
}

// The monitors stay clean on a trial: the display texture (unbuffered export
// and the buffer's display copy), the multiview, the pixel signature and the
// CPU preview are the licensed bytes.
TEST(D3D11OutputWatermark, TrialLeavesDisplayTextureAndSignatureClean) {
  const auto& clean = licensed();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto trial = runUnbuffered(*compositor, show);
  EXPECT_FALSE(trial.encoderBgra == clean.unbuffered.encoderBgra);  // the outputs ARE marked
  EXPECT_TRUE(trial.displayBgra == clean.unbuffered.displayBgra);
  EXPECT_TRUE(trial.multiviewBgra == clean.unbuffered.multiviewBgra);
  EXPECT_EQ(trial.signature, clean.unbuffered.signature);
  EXPECT_TRUE(trial.preview == clean.unbuffered.preview);
  EXPECT_FALSE(trial.preview.empty());

  auto bufferedCompositor = warpCompositor();
  bufferedCompositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto buffered = runBuffered(*bufferedCompositor, show);
  EXPECT_FALSE(buffered.slotNv12 == clean.buffered.slotNv12);
  EXPECT_TRUE(buffered.displayBgra == clean.buffered.displayBgra);
  EXPECT_TRUE(buffered.displayBgra == clean.unbuffered.displayBgra);
}

// A clear (nullptr) is adopted at the start of the very next frame: that
// frame and every later one take no stage copy and every tap is licensed again.
TEST(D3D11OutputWatermark, ClearRemovesMarkOnNextFrame) {
  const auto& clean = licensed();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto trial = runUnbuffered(*compositor, show);
  ASSERT_FALSE(trial.encoderBgra == clean.unbuffered.encoderBgra);
  compositor->setOutputWatermark(nullptr);
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Off);
  const auto copiesBefore = cm::outputWatermarkCountersForTest().watermarkCopies.load();
  const auto next = compositor->render(show.plan, show.frames);
  EXPECT_EQ(cm::outputWatermarkCountersForTest().watermarkCopies.load(), copiesBefore);
  EXPECT_FALSE(hasWarning(next.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Off);
  const auto after = runUnbuffered(*compositor, show, 1);
  EXPECT_EQ(cm::outputWatermarkCountersForTest().watermarkCopies.load(), copiesBefore);
  EXPECT_EQ(sha(after.vcamNv12), std::string(kGoldenUnbufferedVcamNv12));
  EXPECT_EQ(sha(after.encoderBgra), std::string(kGoldenUnbufferedEncoderBgra));
}

// The mark keeps its placement rule at a 720p stream rendition size and a 4K
// canvas: the encoder texture at each size is the licensed one plus the
// reference blend at watermarkPlacement(size).
TEST(D3D11OutputWatermark, PlacementAt1280x720And3840x2160) {
  const auto image = wm::trialWatermarkImage();
  for (const auto& size : {std::pair<int, int>{1280, 720}, std::pair<int, int>{3840, 2160}}) {
    const int width = size.first, height = size.second;
    const auto show = fixedShow(width, height);
    std::vector<uint8_t> licensedEncoder;
    { auto compositor = warpCompositor(); licensedEncoder = runUnbuffered(*compositor, show, 1).encoderBgra; }
    auto compositor = warpCompositor();
    compositor->setOutputWatermark(image);
    const auto trial = runUnbuffered(*compositor, show, 1);
    const auto rect = wm::watermarkPlacement(width, height, image->width, image->height);
    EXPECT_EQ(rect.height, width == 1280 ? 46 : 140);
    EXPECT_EQ(rect.x + rect.width + (width == 1280 ? 22 : 64), width);
    expectBgraMarked(licensedEncoder, trial.encoderBgra, width, height, width == 1280 ? "720p encoder" : "2160p encoder");
  }
}

// Fail open: when the stage cannot mark (fault seam: apply and the key draw
// fail), every output carries the clean, licensed frame, the frame carries
// output-watermark-unavailable and the state is Unavailable. Never black.
TEST(D3D11OutputWatermark, PrepareFailureFailsOpenWithWarning) {
  struct Disarm { ~Disarm() { cm::outputWatermarkFaultForTest().store(0); } } disarm;
  cm::outputWatermarkFaultForTest().store(cm::kWatermarkFaultApply);
  cm::resetOutputWatermarkCountersForTest();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto unbuffered = runUnbuffered(*compositor, show);
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Unavailable);
  EXPECT_TRUE(hasWarning(unbuffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_EQ(unbuffered.settled.health, std::string("degraded"));
  EXPECT_EQ(sha(unbuffered.vcamNv12), std::string(kGoldenUnbufferedVcamNv12));
  EXPECT_EQ(sha(unbuffered.encoderBgra), std::string(kGoldenUnbufferedEncoderBgra));
  auto bufferedCompositor = warpCompositor();
  bufferedCompositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto buffered = runBuffered(*bufferedCompositor, show);
  EXPECT_TRUE(bufferedCompositor->outputWatermarkState() == wm::OutputWatermarkState::Unavailable);
  EXPECT_TRUE(hasWarning(buffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_EQ(sha(buffered.slotNv12), std::string(kGoldenBufferedSlotNv12));
  EXPECT_EQ(sha(buffered.encoderBgra), std::string(kGoldenBufferedEncoderBgra));
  // On (prepared), then Unavailable: two state lines for both compositors, never one per frame.
  EXPECT_EQ(cm::outputWatermarkCountersForTest().stateTransitionsLogged.load(), 4u);
  // The stage recovers on the next frame the fault clears: no restart needed.
  cm::outputWatermarkFaultForTest().store(0);
  const auto recovered = runUnbuffered(*compositor, show, 1);
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::On);
  EXPECT_FALSE(hasWarning(recovered.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_FALSE(recovered.encoderBgra == unbuffered.encoderBgra);
}

// The NDI graphics key is an output too (owner, 2026-12-20): on a trial the
// straight-alpha key carries the mark in its rect and is unchanged elsewhere.
TEST(D3D11OutputWatermark, GraphicsKeyCarriesMarkOnTrial) {
  const auto show = fixedShow(1920, 1080, true);
  int width = 0, height = 0;
  std::vector<uint8_t> cleanKey;
  {
    auto compositor = warpCompositor();
    (void)runUnbuffered(*compositor, show, 1);
    cleanKey = readKey(*compositor, show, width, height);
  }
  ASSERT_EQ(width, 1920);
  ASSERT_EQ(height, 1080);
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  (void)runUnbuffered(*compositor, show, 1);
  const auto markedKey = readKey(*compositor, show, width, height);
  ASSERT_EQ(markedKey.size(), cleanKey.size());
  const auto image = wm::trialWatermarkImage();
  const auto rect = wm::watermarkPlacement(width, height, image->width, image->height);
  // Reference: the premultiplied key (the clean key re-premultiplied) plus the
  // CPU blend; compared in straight alpha, as the tap publishes it.
  std::vector<uint8_t> premultiplied(cleanKey.size(), 0);
  for (size_t i = 0; i < cleanKey.size(); i += 4) {
    const int a = cleanKey[i + 3];
    for (int c = 0; c < 3; ++c) premultiplied[i + c] = static_cast<uint8_t>((cleanKey[i + c] * a + 127) / 255);
    premultiplied[i + 3] = static_cast<uint8_t>(a);
  }
  wm::blendBgraPremultiplied(*image, rect, premultiplied.data(), width * 4, width, height);
  int worstAlpha = 0, worstColour = 0;
  size_t outsideMismatch = 0, markedPixels = 0;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const size_t i = (static_cast<size_t>(y) * width + x) * 4;
      if (!insideRect(rect, x, y)) {
        if (std::memcmp(&cleanKey[i], &markedKey[i], 4) != 0) ++outsideMismatch;
        continue;
      }
      const int a = premultiplied[i + 3];
      worstAlpha = std::max(worstAlpha, std::abs(a - int(markedKey[i + 3])));
      if (markedKey[i + 3] > 0) ++markedPixels;
      if (a >= 128) {  // straight colour is well defined only where alpha is substantial
        for (int c = 0; c < 3; ++c) {
          const int straight = std::min(255, (premultiplied[i + c] * 255 + a / 2) / a);
          worstColour = std::max(worstColour, std::abs(straight - int(markedKey[i + c])));
        }
      }
    }
  std::printf("[output-watermark-test] key rect {%d,%d,%d,%d} marked_px=%zu worst_alpha=%d worst_colour=%d outside_mismatch=%zu\n",
              rect.x, rect.y, rect.width, rect.height, markedPixels, worstAlpha, worstColour, outsideMismatch);
  EXPECT_GT(markedPixels, 0u);
  EXPECT_LE(worstAlpha, 1);
  EXPECT_LE(worstColour, 2);
  EXPECT_EQ(outsideMismatch, 0u);
}


// Fix round 1, I-1: the CPU thumbnail the output fallbacks mux (a non-1080p
// recording, NDI's last resort, the raw stream without NV12) carries the mark
// on a trial: ProgramFrame::outputPreview is the clean preview plus the CPU
// reference blend at the thumbnail's own size. `preview` (the Studio
// thumbnail) stays the licensed bytes. Licensed: no outputPreview, no blend.
TEST(D3D11OutputWatermark, TrialMarksTheOutputFallbackThumbnail) {
  const auto& clean = licensed();
  ASSERT_TRUE(clean.unbuffered.settled.outputPreview.bgra.empty());
  const auto show = fixedShow();
  cm::resetOutputWatermarkCountersForTest();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto trial = runUnbuffered(*compositor, show);
  const auto& preview = trial.settled.preview;
  const auto& marked = trial.settled.outputPreview;
  ASSERT_GT(preview.width, 0);
  EXPECT_TRUE(preview.bgra == clean.unbuffered.preview);  // the monitor thumbnail stays clean
  ASSERT_EQ(marked.width, preview.width);
  ASSERT_EQ(marked.height, preview.height);
  auto expected = preview.bgra;
  const auto image = wm::trialWatermarkImage();
  const auto rect = wm::watermarkPlacement(preview.width, preview.height, image->width, image->height);
  ASSERT_FALSE(rect.empty());
  wm::blendBgraPremultiplied(*image, rect, expected.data(), preview.width * 4, preview.width, preview.height);
  EXPECT_TRUE(marked.bgra == expected);
  EXPECT_FALSE(marked.bgra == preview.bgra);
  EXPECT_EQ(&cm::programOutputThumbnail(trial.settled), &trial.settled.outputPreview);
  EXPECT_GT(cm::outputWatermarkCountersForTest().cpuPreviewMarks.load(), 0u);
  std::printf("[output-watermark-test] fallback thumbnail %dx%d rect {%d,%d,%d,%d}\n", preview.width, preview.height,
              rect.x, rect.y, rect.width, rect.height);
}

// Fix round 1, I-2: a Program buffer that cannot allocate its output copy fails
// open for the WHOLE buffer generation: every delivered NV12 is the clean
// (golden) picture (never alternating marked and clean), every frame carries
// the warning (the delivered and the returned frame), the state is steadily
// Unavailable, and the transition is logged once.
TEST(D3D11OutputWatermark, SlotOutputFailureLatchesUnavailableAndLogsOnce) {
  struct Disarm { ~Disarm() { cm::outputWatermarkFaultForTest().store(0); } } disarm;
  cm::outputWatermarkFaultForTest().store(cm::kWatermarkFaultSlotOutput);
  cm::resetOutputWatermarkCountersForTest();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto buffered = runBuffered(*compositor, show);
  EXPECT_EQ(sha(buffered.slotNv12), std::string(kGoldenBufferedSlotNv12));
  EXPECT_TRUE(hasWarning(buffered.warnings, wm::kOutputWatermarkUnavailableWarning));  // the delivered frame
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Unavailable);
  // Many more frames: no flap, no further log line, every frame warned.
  const auto transitions = cm::outputWatermarkCountersForTest().stateTransitionsLogged.load();
  for (int i = 0; i < 30; ++i) {
    const auto frame = compositor->render(show.plan, show.frames);
    EXPECT_TRUE(hasWarning(frame.warnings, wm::kOutputWatermarkUnavailableWarning));  // the returned frame (M-3)
    EXPECT_EQ(frame.health, std::string("degraded"));
    EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Unavailable);
    cm::ProgramFrame delivered;
    while (compositor->takeDeliveredProgramFrame(delivered, 0)) {
      EXPECT_TRUE(hasWarning(delivered.warnings, wm::kOutputWatermarkUnavailableWarning));
      if (delivered.programNv12Shared) EXPECT_EQ(sha(*delivered.programNv12Shared), std::string(kGoldenBufferedSlotNv12));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  EXPECT_EQ(cm::outputWatermarkCountersForTest().stateTransitionsLogged.load(), transitions);
  // On (prepared at adoption), then Unavailable once: two lines in the whole run.
  EXPECT_EQ(transitions, 2u);
  EXPECT_EQ(cm::outputWatermarkCountersForTest().slotOutputTextures.load(), 0u);
}

// Fix round 1, M-2: the stage itself cannot be prepared (fault seam on
// prepare): clean golden outputs, the warning, Unavailable, one log line.
TEST(D3D11OutputWatermark, StagePrepareFaultFailsOpenAndLogsOnce) {
  struct Disarm { ~Disarm() { cm::outputWatermarkFaultForTest().store(0); } } disarm;
  cm::outputWatermarkFaultForTest().store(cm::kWatermarkFaultPrepare);
  cm::resetOutputWatermarkCountersForTest();
  const auto show = fixedShow();
  auto compositor = warpCompositor();
  compositor->setOutputWatermark(wm::trialWatermarkImage());
  const auto unbuffered = runUnbuffered(*compositor, show);
  EXPECT_TRUE(compositor->outputWatermarkState() == wm::OutputWatermarkState::Unavailable);
  EXPECT_TRUE(hasWarning(unbuffered.warnings, wm::kOutputWatermarkUnavailableWarning));
  EXPECT_EQ(sha(unbuffered.vcamNv12), std::string(kGoldenUnbufferedVcamNv12));
  EXPECT_EQ(sha(unbuffered.encoderBgra), std::string(kGoldenUnbufferedEncoderBgra));
  EXPECT_EQ(cm::outputWatermarkCountersForTest().watermarkCopies.load(), 0u);
  EXPECT_EQ(cm::outputWatermarkCountersForTest().stateTransitionsLogged.load(), 1u);
}

// Render-cost evidence (Step 5; docs/reference/output-watermark.md), not a
// gate: run by hand on a hardware GPU with --gtest_also_run_disabled_tests.
// The production compositor on the default hardware adapter, Program buffer
// depth 3, the bars workload at 1080p60 with every output tap on
// (fullProgramReadback), paced at 60 Hz for COREVIDEO_WATERMARK_BENCH_SECONDS
// (default 120) with the watermark off, then the same with it on. Reports the
// render() CPU time distribution, the [d3d-program] slow-frame count (the
// same 8 ms threshold the core logs at) and the buffer's underruns. GPU
// execution time is not measured here (no timestamp queries).
TEST(D3D11OutputWatermark, DISABLED_RenderCostOnThisGpu) {
  const char* configured = std::getenv("COREVIDEO_WATERMARK_BENCH_SECONDS");
  const int seconds = configured ? std::max(1, std::atoi(configured)) : 120;
  Show show;
  show.plan.renderPlanId = "output-watermark:bench";
  show.plan.width = 1920; show.plan.height = 1080; show.plan.fps = 60;
  show.plan.skipCpuReadback = true; show.plan.fullProgramReadback = true;
  show.plan.layers.push_back(videoLayer("bars", 0, {0.f, 0.f, 1.f, 1.f}));
  show.frames.push_back(bgraFrame("bars", 1920, 1080, corevideo::core::makeRp219BarsBgra(1920, 1080)));
  for (const bool on : {false, true}) {
    auto compositor = cm::createD3D11Compositor();
    ASSERT_TRUE(compositor != nullptr);
    compositor->configureProgramBuffer(3);
    compositor->prepareProgramBuffer(1920, 1080);
    if (on) compositor->setOutputWatermark(wm::trialWatermarkImage());
    cm::resetOutputWatermarkCountersForTest();
    std::vector<double> renderUs;
    renderUs.reserve(static_cast<size_t>(seconds) * 61);
    size_t slow = 0, unavailable = 0;
    const auto anchor = Clock::now();
    const int frames = seconds * 60;
    for (int i = 0; i < frames; ++i) {
      std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(i * 1'000'000'000LL / 60));
      const auto started = Clock::now();
      const auto frame = compositor->render(show.plan, show.frames);
      const double us = std::chrono::duration<double, std::micro>(Clock::now() - started).count();
      renderUs.push_back(us);
      if (us >= 8000) ++slow;
      if (hasWarning(frame.warnings, wm::kOutputWatermarkUnavailableWarning)) ++unavailable;
      cm::ProgramFrame delivered;
      while (compositor->takeDeliveredProgramFrame(delivered, 0)) {}
    }
    const auto wall = std::chrono::duration<double>(Clock::now() - anchor).count();
    const auto diagnostics = compositor->programBufferDiagnostics();
    auto sorted = renderUs;
    std::sort(sorted.begin(), sorted.end());
    const auto pct = [&](double p) { return sorted[static_cast<size_t>(p * (sorted.size() - 1))]; };
    double mean = 0;
    for (const auto v : renderUs) mean += v;
    mean /= static_cast<double>(renderUs.size());
    std::printf("[output-watermark-bench] watermark=%s frames=%zu wall_s=%.1f render_us mean=%.1f p50=%.1f p95=%.1f p99=%.1f "
                "max=%.1f slow_ge_8ms=%zu produced=%llu delivered=%llu underruns=%llu overflows=%llu gpu_not_ready=%llu "
                "stage_copies=%llu slot_output_textures=%llu unavailable_frames=%zu state=%s\n",
                on ? "on" : "off", renderUs.size(), wall, mean, pct(0.5), pct(0.95), pct(0.99), sorted.back(), slow,
                static_cast<unsigned long long>(diagnostics.produced), static_cast<unsigned long long>(diagnostics.delivered),
                static_cast<unsigned long long>(diagnostics.underruns), static_cast<unsigned long long>(diagnostics.overflows),
                static_cast<unsigned long long>(diagnostics.gpuNotReady),
                static_cast<unsigned long long>(cm::outputWatermarkCountersForTest().watermarkCopies.load()),
                static_cast<unsigned long long>(cm::outputWatermarkCountersForTest().slotOutputTextures.load()), unavailable,
                std::string(wm::outputWatermarkStateName(compositor->outputWatermarkState())).c_str());
    EXPECT_EQ(unavailable, 0u);
  }
}

// --- L2 landing fix round 2: the REAL buffered packet into the REAL Program recorder ---------

namespace {

// Real Program-buffer packets (depth 3, the production default) at a 4K
// canvas, after the graphics settled. Nothing about their shape is faked.
std::vector<cm::ProgramFrame> realBufferedPackets(cm::ICompositor& compositor, const Show& show, size_t count) {
  compositor.configureProgramBuffer(3);
  std::vector<cm::ProgramFrame> packets;
  const auto limit = Clock::now() + std::chrono::seconds(60);
  int64_t settledFrame = -1;
  int rendered = 0, deliveredCount = 0, withNv12 = 0;
  const auto anchor = Clock::now();
  for (int i = 0; Clock::now() < limit && packets.size() < count; ++i) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(i * 1'000'000'000LL / 60));
    const auto frame = compositor.render(show.plan, show.frames);
    if (settledFrame < 0 && !preparing(frame) && frame.gpuComposed) settledFrame = frame.frameNumber + 4;
    cm::ProgramFrame delivered;
    while (compositor.takeDeliveredProgramFrame(delivered, 0)) {
      ++deliveredCount;
      if (delivered.programNv12Shared) ++withNv12;
      if (settledFrame >= 0 && delivered.frameNumber >= settledFrame && delivered.programNv12Shared &&
          packets.size() < count)
        packets.push_back(delivered);
    }
    rendered = i + 1;
  }
  if (packets.size() < count)
    throw std::runtime_error("buffered packets did not settle: rendered=" + std::to_string(rendered) +
                             " delivered=" + std::to_string(deliveredCount) + " withNv12=" + std::to_string(withNv12) +
                             " settledFrame=" + std::to_string(settledFrame));
  return packets;
}

class ProgramEncoderInputs final : public cm::IsoEncoderInputObserverForTest {
 public:
  struct Picture { cm::IsoEncoderInputFormat format; int width, height; std::vector<uint8_t> bytes; };
  ProgramEncoderInputs() { cm::isoEncoderInputObserverForTest.store(this, std::memory_order_release); }
  ~ProgramEncoderInputs() override { cm::isoEncoderInputObserverForTest.store(nullptr, std::memory_order_release); }
  void observe(const cm::IsoEncoderInput& input) override {
    if (*input.sourceId != cm::kProgramEncoderInputId) return;
    std::lock_guard<std::mutex> lock(mutex_);
    pictures.push_back({input.format, input.width, input.height,
                        std::vector<uint8_t>(input.data, input.data + input.bytes)});
  }
  std::vector<Picture> take() { std::lock_guard<std::mutex> lock(mutex_); return pictures; }
 private:
  std::mutex mutex_;
  std::vector<Picture> pictures;
};

// The packets through MediaCore's buffered fan-out step (the trial thumbnail
// mark, a no-op on an empty preview) into the real Media Foundation Program
// recorder at `width` x `height`, exactly as MediaCore configures it (the NV12
// path only at 1920x1080). Returns what the writer handed its encoder.
std::vector<ProgramEncoderInputs::Picture> recordProgram(std::vector<cm::ProgramFrame> packets, bool trial, int width,
                                                         int height, const char* tag, std::string& warning) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = cm::createMediaFoundationEncoderSink();
  if (!encoder) return {};
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto dir = fs::temp_directory_path() / (std::string("corevideo-wm-program-") + tag);
  fs::remove_all(dir, ec);
  cm::RecordingSessionRequest request;
  request.sessionId = std::string("wm-program-") + tag;
  request.targetFolder = dir.string();
  request.filenamePrefix = "program";
  request.format = "mp4";
  request.quality = "high";
  request.width = width;
  request.height = height;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  request.programNv12 = width == 1920 && height == 1080;  // MediaCore::configureRecording's rule
  request.programSizeNv12 = !request.programNv12;        // #1521: the canvas-size recording (these shows are 4K)
  ProgramEncoderInputs inputs;
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  const auto image = wm::trialWatermarkImage();
  const int64_t base = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  size_t next = 0;
  for (int block = 0; block < 25; ++block) {  // 0.5 s of 20 ms audio blocks
    const int64_t blockStart = base + block * 200000;
    while (next < packets.size() && base + static_cast<int64_t>(next) * 333333 <= blockStart) {
      auto frame = packets[next];
      if (trial) (void)cm::markOutputThumbnail(frame, *image);  // MediaCore::renderVideoOutputTick
      frame.timelineTimestamp100ns = base + static_cast<int64_t>(next) * 333333;
      encoder->submit(frame);
      ++next;
    }
    std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.f);
    encoder->submitAudioAt(stereo.data(), 960, 2, 48000, blockStart);
  }
  warning = encoder->session().recordingWarning;
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(dir, ec);
  return inputs.take();
}

}  // namespace

// L2 landing fix round 2 (N1): a buffered trial Program recording at a 4K
// canvas, from the real D3D11 compositor and Program buffer through the real
// Media Foundation recorder. The real packet carries no CPU thumbnail; the
// default 1920x1080 recording muxes the slot NV12, which is marked on a trial
// and passes through unchanged licensed; a non-1080p (4K) recording has no
// picture to mux at all, trial or licensed (pre-existing on main: it writes no
// video), so nothing clean can reach it.
//
// The production compositor on this PC's GPU, not WARP: WARP takes about
// 300 ms to complete a 4K frame, far past the depth-3 playout deadline (50 ms),
// so every slot expires and no packet is ever delivered. The assertions compare
// trial with licensed in the same build, so they do not depend on the GPU.
TEST(D3D11OutputWatermark, BufferedFourKCanvasProgramRecordingThroughTheRealRecorder) {
  // #1521: a 4K recording of this 4K canvas is running, so the plan asks the buffer for
  // its Program-size NV12 beside the 1080p tap (MediaCore's renderPlan.programSizeNv12).
  auto show = fixedShow(3840, 2160);
  show.plan.programSizeNv12 = true;
  if (!cm::createD3D11Compositor()) {
    std::printf("[output-watermark-4k] skipped: no hardware D3D11 device\n");
    return;
  }
  std::vector<cm::ProgramFrame> licensed, trial;
  {
    cm::resetOutputWatermarkCountersForTest();
    auto compositor = cm::createD3D11Compositor();
    licensed = realBufferedPackets(*compositor, show, 8);
    const auto& counters = cm::outputWatermarkCountersForTest();
    EXPECT_EQ(counters.watermarkCopies.load(), 0u);
    EXPECT_EQ(counters.slotOutputTextures.load(), 0u);
    EXPECT_EQ(counters.cpuPreviewMarks.load(), 0u);
  }
  {
    auto compositor = cm::createD3D11Compositor();
    compositor->setOutputWatermark(wm::trialWatermarkImage());
    trial = realBufferedPackets(*compositor, show, 8);
  }
  for (const auto* packets : {&licensed, &trial}) {
    for (const auto& packet : *packets) {
      EXPECT_TRUE(packet.preview.bgra.empty()) << "the real buffered packet carries no CPU thumbnail";
      EXPECT_TRUE(packet.programFullBgra.bgra.empty());
      ASSERT_EQ(packet.programNv12Width, 1920) << "the slot NV12 is the pinned 1080p scale-blit";
      ASSERT_EQ(packet.programNv12Height, 1080);
    }
  }

  // Default recording size (1920x1080): the slot NV12.
  std::string warning;
  const auto clean = recordProgram(licensed, false, 1920, 1080, "licensed-1080", warning);
  if (clean.empty() && !cm::createMediaFoundationEncoderSink()) return;  // Media Foundation unavailable
  const auto marked = recordProgram(trial, true, 1920, 1080, "trial-1080", warning);
  ASSERT_FALSE(clean.empty()) << "the licensed 1080p Program recording muxed nothing";
  ASSERT_FALSE(marked.empty()) << "the trial 1080p Program recording muxed nothing";
  std::printf("[output-watermark-4k] 1080p recording: licensed frames=%zu trial frames=%zu\n", clean.size(),
              marked.size());
  // Licensed: the encoder gets the packet's NV12 untouched (the same bytes as before the stage).
  for (const auto& picture : clean) {
    EXPECT_EQ(picture.format, cm::IsoEncoderInputFormat::Nv12);
    EXPECT_EQ(picture.bytes, *licensed.front().programNv12Shared);
  }
  // Trial: differs from licensed only inside the mark's rect at the recorded size, and does differ there.
  const auto image = wm::trialWatermarkImage();
  const auto rect = wm::watermarkPlacement(1920, 1080, image->width, image->height);
  const auto& reference = clean.front().bytes;
  for (const auto& picture : marked) {
    ASSERT_EQ(picture.bytes.size(), reference.size());
    size_t inside = 0, outside = 0;
    for (int y = 0; y < 1080; ++y)
      for (int x = 0; x < 1920; ++x) {
        const size_t at = static_cast<size_t>(y) * 1920 + x;
        if (picture.bytes[at] == reference[at]) continue;
        const bool in = x >= rect.x - 2 && x < rect.x + rect.width + 2 && y >= rect.y - 2 && y < rect.y + rect.height + 2;
        (in ? inside : outside)++;
      }
    EXPECT_GT(inside, 1000u) << "the trial 1080p Program recording is not marked";
    EXPECT_EQ(outside, 0u) << "the trial recording differs outside the mark";
  }

  // #1521: a 4K recording of the 4K canvas muxes the buffer's Program-size NV12. It is
  // converted from the same output copy as the 1080p tap, so it is marked on a trial
  // (only inside the mark, at 4K placement) and passed through untouched licensed.
  for (const auto* packets : {&licensed, &trial})
    for (const auto& packet : *packets) {
      ASSERT_TRUE(packet.programSizeNv12Shared != nullptr) << "the plan asked for the Program-size NV12";
      ASSERT_EQ(packet.programSizeNv12Width, 3840);
      ASSERT_EQ(packet.programSizeNv12Height, 2160);
    }
  std::string licensedWarning, trialWarning;
  const auto clean4k = recordProgram(licensed, false, 3840, 2160, "licensed-2160", licensedWarning);
  const auto marked4k = recordProgram(trial, true, 3840, 2160, "trial-2160", trialWarning);
  std::printf("[output-watermark-4k] 2160p recording: licensed frames=%zu trial frames=%zu warning=\"%s\"\n",
              clean4k.size(), marked4k.size(), licensedWarning.c_str());
  ASSERT_FALSE(clean4k.empty()) << "the licensed 4K Program recording muxed nothing: " << licensedWarning;
  ASSERT_FALSE(marked4k.empty()) << "the trial 4K Program recording muxed nothing: " << trialWarning;
  EXPECT_EQ(clean4k.size(), marked4k.size()) << "trial and licensed must mux the same frames";
  for (const auto& picture : clean4k) {
    EXPECT_EQ(picture.format, cm::IsoEncoderInputFormat::Nv12);
    EXPECT_EQ(picture.bytes, *licensed.front().programSizeNv12Shared);
  }
  const auto rect4k = wm::watermarkPlacement(3840, 2160, image->width, image->height);
  const auto& reference4k = clean4k.front().bytes;
  for (const auto& picture : marked4k) {
    ASSERT_EQ(picture.bytes.size(), reference4k.size());
    size_t inside = 0, outside = 0;
    for (int y = 0; y < 2160; ++y)
      for (int x = 0; x < 3840; ++x) {
        const size_t at = static_cast<size_t>(y) * 3840 + x;
        if (picture.bytes[at] == reference4k[at]) continue;
        const bool in = x >= rect4k.x - 2 && x < rect4k.x + rect4k.width + 2 && y >= rect4k.y - 2 &&
                        y < rect4k.y + rect4k.height + 2;
        (in ? inside : outside)++;
      }
    EXPECT_GT(inside, 1000u) << "the trial 4K Program recording is not marked";
    EXPECT_EQ(outside, 0u) << "the trial 4K recording differs outside the mark";
  }
}

#endif
