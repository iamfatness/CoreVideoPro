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
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "compositor/ComPtrLite.h"
#include "core/BarsToneSource.h"
#include "modules/D3D11CompositorTestSeams.h"
#include "modules/Interfaces.h"
#include "modules/Sha256.h"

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
  std::vector<uint8_t> previousNv12, previousEncoder;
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
    if (!taps.slotNv12.empty() && !taps.encoderBgra.empty()) return taps;
  }
  throw std::runtime_error("buffered taps did not settle");
}

std::unique_ptr<cm::ICompositor> warpCompositor() {
  auto compositor = cm::createD3D11WarpCompositorForTest();
  if (!compositor) throw std::runtime_error("WARP compositor unavailable");
  return compositor;
}

}  // namespace

// Step 1 (captured before the stage existed): a licensed show is byte-identical
// on every output tap, buffered and unbuffered.
TEST(D3D11OutputWatermark, LicensedOutputsMatchPreStageGolden) {
  const auto show = fixedShow();
  Taps unbuffered, buffered;
  {
    auto compositor = warpCompositor();
    unbuffered = runUnbuffered(*compositor, show);
  }
  {
    auto compositor = warpCompositor();
    buffered = runBuffered(*compositor, show);
  }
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

#endif
