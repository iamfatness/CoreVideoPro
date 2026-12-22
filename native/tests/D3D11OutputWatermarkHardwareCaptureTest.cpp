// L2 merge gate, hardware half (docs/reference/output-watermark.md, "L2 GPU gate").
//
// The WARP goldens in D3D11OutputWatermarkTest.cpp are fixed hashes, and a hardware
// driver rounds differently, so they cannot be checked on a real GPU. This capture
// prints the same taps' SHA-256 on the DEFAULT HARDWARE ADAPTER instead. The gate
// runs it twice on one GPU: once built from the pre-stage golden commit (in a
// separate worktree, with only this file and its CMake line added) and once built
// from HEAD with the watermark off. Every hash must match.
//
// Self-contained on purpose: it uses only interfaces that exist at the golden
// commit (the production createD3D11Compositor, render, the shared-texture handles,
// takeVcamNv12Shared, takeDeliveredProgramFrame, selectGraphicsKey), so the same
// file builds and runs identically on both trees. It never sets a watermark.
//
// Opt-in: COREVIDEO_TEST_HARDWARE_GPU=1. Skipped otherwise, and skipped when the
// default adapter is the Microsoft Basic Render Driver; CI stays on WARP.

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
#include "modules/Interfaces.h"
#include "modules/Sha256.h"

namespace {

namespace cm = corevideo::modules;
using cm::ComPtrLite;
using Clock = std::chrono::steady_clock;

std::string sha(const std::vector<uint8_t>& bytes) {
  static const char* digits = "0123456789abcdef";
  const auto digest = cm::hashing::sha256(bytes.data(), bytes.size());
  std::string out;
  for (const auto byte : digest) { out.push_back(digits[byte >> 4]); out.push_back(digits[byte & 15]); }
  return out;
}

// The golden plan (D3D11OutputWatermarkTest.cpp fixedShow): bars full frame, a
// still picture-in-picture, a lower third; 1920x1080. `key` asks for the NDI
// graphics key and makes the lower third a keyed graphic.
struct Show { cm::CompositorRenderPlan plan; std::vector<cm::VideoFrame> frames; };
std::shared_ptr<const std::vector<uint8_t>> stillPixels(int width, int height) {
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      uint8_t* p = pixels->data() + (static_cast<size_t>(y) * width + x) * 4;
      p[0] = static_cast<uint8_t>(40 + (x * 180) / width);
      p[1] = static_cast<uint8_t>(30 + (y * 200) / height);
      p[2] = static_cast<uint8_t>(((x / 40) + (y / 40)) % 2 ? 210 : 60);
      p[3] = 255;
    }
  return pixels;
}
cm::VideoFrame bgraFrame(const std::string& id, int width, int height, std::shared_ptr<const std::vector<uint8_t>> pixels) {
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
  layer.layerId = "route:" + id; layer.kind = "participant-video"; layer.sourceId = "zoom:" + id;
  layer.participantId = id; layer.order = order; layer.rect = rect;
  return layer;
}
Show goldenShow(bool key) {
  Show show;
  auto& plan = show.plan;
  plan.renderPlanId = "output-watermark:fixed"; plan.sceneId = "output-watermark";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = false; plan.fullProgramReadback = true; plan.graphicsKeyReadback = key;
  plan.layers.push_back(videoLayer("bars", 0, {0.f, 0.f, 1.f, 1.f}));
  plan.layers.push_back(videoLayer("still", 1, {0.6f, 0.05f, 0.35f, 0.35f}));
  cm::CompositorRenderPlanLayer lowerThird;
  lowerThird.layerId = "overlay:lt:lower-third"; lowerThird.kind = "overlay"; lowerThird.order = 10;
  lowerThird.rect = {0.05f, 0.72f, 0.6f, 0.14f}; lowerThird.opacity = 1.f; lowerThird.hasOverlayContent = true;
  lowerThird.overlay.title = "ADA OTIENO"; lowerThird.overlay.org = "OUTPUT WATERMARK";
  lowerThird.overlay.keyPhase = "on-air"; lowerThird.overlay.keyProgress = 1.f; lowerThird.overlay.brandColor = "#44c1a1";
  if (key) lowerThird.graphicsInstanceId = "lower-third";
  plan.layers.push_back(lowerThird);
  show.frames.push_back(bgraFrame("bars", 1920, 1080, corevideo::core::makeRp219BarsBgra(1920, 1080)));
  show.frames.push_back(bgraFrame("still", 640, 360, stillPixels(640, 360)));
  return show;
}
bool preparing(const cm::ProgramFrame& frame) {
  return std::find(frame.warnings.begin(), frame.warnings.end(), "graphics-preparing") != frame.warnings.end();
}

// A reader on the same default hardware adapter as the compositor.
struct Reader {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  Reader() {
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
      throw std::runtime_error("hardware reader device unavailable");
  }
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

// Two consecutive identical reads: the tap carries the settled picture.
template <typename Read>
std::vector<uint8_t> stable(Read read, const char* what) {
  const auto limit = Clock::now() + std::chrono::seconds(20);
  std::vector<uint8_t> previous;
  while (Clock::now() < limit) {
    auto current = read();
    if (!current.empty()) {
      if (current == previous) return current;
      previous = std::move(current);
    }
  }
  throw std::runtime_error(std::string("no stable ") + what);
}

void settle(cm::ICompositor& compositor, const Show& show) {
  const auto limit = Clock::now() + std::chrono::seconds(20);
  while (preparing(compositor.render(show.plan, show.frames))) {
    if (Clock::now() >= limit) throw std::runtime_error("graphics preparation timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  for (int i = 0; i < 3; ++i) (void)compositor.render(show.plan, show.frames);
}

struct Capture { std::string vcamNv12, encoderBgra, slotNv12, bufferedEncoderBgra, keyBgra; int keyWidth = 0, keyHeight = 0; };

Capture captureOnHardware() {
  Capture capture;
  Reader reader;
  {  // Unbuffered: the vcam tap and the encoder texture.
    auto compositor = cm::createD3D11Compositor();
    if (!compositor) throw std::runtime_error("hardware compositor unavailable");
    const auto show = goldenShow(false);
    settle(*compositor, show);
    std::shared_ptr<const std::vector<uint8_t>> drained;
    int w = 0, h = 0;
    while (compositor->takeVcamNv12Shared(drained, w, h)) {}
    capture.vcamNv12 = sha(stable([&] {
      (void)compositor->render(show.plan, show.frames);
      std::shared_ptr<const std::vector<uint8_t>> nv12;
      const auto wait = Clock::now() + std::chrono::milliseconds(200);
      while (Clock::now() < wait) {
        if (compositor->takeVcamNv12Shared(nv12, w, h) && nv12) return *nv12;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      return std::vector<uint8_t>{};
    }, "vcam NV12"));
    capture.encoderBgra = sha(stable([&] {
      const auto rendered = compositor->render(show.plan, show.frames);
      return reader.readShared(rendered.encoderSharedTexture.sharedHandleHex, 200);
    }, "encoder texture"));
  }
  {  // Buffered (depth 3): the Program-buffer slot NV12 and the encoder texture.
    auto compositor = cm::createD3D11Compositor();
    if (!compositor) throw std::runtime_error("hardware compositor unavailable");
    const auto show = goldenShow(false);
    compositor->configureProgramBuffer(3);
    const auto limit = Clock::now() + std::chrono::seconds(30);
    int64_t settledFrame = -1;
    std::vector<uint8_t> previousNv12, previousEncoder, slot, encoder;
    const auto anchor = Clock::now();
    for (int i = 0; Clock::now() < limit && (slot.empty() || encoder.empty()); ++i) {
      std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(i * 1'000'000'000LL / 60));
      const auto frame = compositor->render(show.plan, show.frames);
      if (settledFrame < 0 && !preparing(frame) && frame.gpuComposed) settledFrame = frame.frameNumber + 2;
      if (settledFrame >= 0 && frame.frameNumber >= settledFrame && encoder.empty()) {
        auto bytes = reader.readShared(frame.encoderSharedTexture.sharedHandleHex, 0);
        if (!bytes.empty()) { if (bytes == previousEncoder) encoder = std::move(bytes); else previousEncoder = std::move(bytes); }
      }
      cm::ProgramFrame delivered;
      while (compositor->takeDeliveredProgramFrame(delivered, 0)) {
        if (settledFrame < 0 || delivered.frameNumber < settledFrame || !delivered.programNv12Shared || !slot.empty()) continue;
        if (*delivered.programNv12Shared == previousNv12) slot = previousNv12;
        else previousNv12 = *delivered.programNv12Shared;
      }
    }
    if (slot.empty() || encoder.empty()) throw std::runtime_error("buffered taps did not settle");
    capture.slotNv12 = sha(slot);
    capture.bufferedEncoderBgra = sha(encoder);
  }
  {  // The NDI graphics key (straight alpha) of the same plan with the lower third keyed.
    auto compositor = cm::createD3D11Compositor();
    if (!compositor) throw std::runtime_error("hardware compositor unavailable");
    const auto show = goldenShow(true);
    settle(*compositor, show);
    capture.keyBgra = sha(stable([&] {
      const auto program = compositor->render(show.plan, show.frames);
      const auto frameLimit = Clock::now() + std::chrono::milliseconds(500);
      while (Clock::now() < frameLimit) {
        cm::GraphicsKeySelection key;
        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
        if (compositor->selectGraphicsKey(program.frameNumber, nowMs, key) && !key.stale && key.exact && key.frame.bgra) {
          capture.keyWidth = key.frame.width; capture.keyHeight = key.frame.height;
          return *key.frame.bgra;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      return std::vector<uint8_t>{};
    }, "graphics key"));
  }
  return capture;
}

}  // namespace

TEST(D3D11OutputWatermarkHardware, CaptureTapHashesOnTheDefaultAdapter) {
  const char* flag = std::getenv("COREVIDEO_TEST_HARDWARE_GPU");
  if (!flag || std::string(flag) != "1") {
    std::printf("[output-watermark-hw] skipped: COREVIDEO_TEST_HARDWARE_GPU is not 1\n");
    return;
  }
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ComPtrLite<IDXGIDevice> dxgi;
  ComPtrLite<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC desc{};
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                               D3D11_SDK_VERSION, device.put(), nullptr, context.put())) ||
      FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put()))) ||
      FAILED(dxgi->GetAdapter(adapter.put())) || FAILED(adapter->GetDesc(&desc))) {
    std::printf("[output-watermark-hw] skipped: no hardware D3D11 adapter\n");
    return;
  }
  if (desc.VendorId == 0x1414) {
    std::printf("[output-watermark-hw] skipped: the default adapter is the Microsoft Basic Render Driver\n");
    return;
  }
  LARGE_INTEGER umd{};
  char driver[64] = "unknown";
  if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
    std::snprintf(driver, sizeof(driver), "%u.%u.%u.%u", HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart),
                  LOWORD(umd.LowPart));
  std::printf("[output-watermark-hw] adapter=\"%ls\" vendor=0x%04x device=0x%04x driver=%s\n", desc.Description,
              desc.VendorId, desc.DeviceId, driver);
  device = {}; context = {};
  const auto capture = captureOnHardware();
  std::printf("[output-watermark-hw] unbuffered vcam_nv12=%s\n", capture.vcamNv12.c_str());
  std::printf("[output-watermark-hw] unbuffered encoder_bgra=%s\n", capture.encoderBgra.c_str());
  std::printf("[output-watermark-hw] buffered slot_nv12=%s\n", capture.slotNv12.c_str());
  std::printf("[output-watermark-hw] buffered encoder_bgra=%s\n", capture.bufferedEncoderBgra.c_str());
  std::printf("[output-watermark-hw] ndi_graphics_key_bgra=%s (%dx%d)\n", capture.keyBgra.c_str(), capture.keyWidth,
              capture.keyHeight);
  EXPECT_FALSE(capture.vcamNv12.empty());
  EXPECT_EQ(capture.keyWidth, 1920);
}

#endif
