// P9 true backdrop blur on D3D11: the GPU pass against the shared CPU
// reference (compositor/BackdropBlur.h), the compositor end to end, and the
// frame-budget bench for the outputs gate's "two pack graphics" at 1080p.

#include <gtest/gtest.h>

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <cmath>

#include "BackdropBlurFixture.h"
#include "GraphicsMotionFixture.h"
#include "compositor/BackdropBlur.h"
#include "compositor/CompositorFaultInjection.h"
#include "compositor/CompositorShaders.h"
#include "compositor/D3D11BackdropBlur.h"
#include "compositor/FitBlur.h"
#include "compositor/FocusBlur.h"
#include "modules/Interfaces.h"

namespace {

using corevideo::modules::ComPtrLite;
using corevideo::modules::D3D11BackdropBlur;
namespace compositor = corevideo::compositor;

struct GpuTarget {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ComPtrLite<ID3D11Texture2D> texture, staging;
  ComPtrLite<ID3D11RenderTargetView> view;
  int width = 0, height = 0;
  GpuTarget(int w, int h, const std::vector<uint8_t>& pixels, D3D_DRIVER_TYPE driver = D3D_DRIVER_TYPE_HARDWARE)
      : width(w), height(h) {
    if (FAILED(D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
      throw std::runtime_error("D3D11CreateDevice failed");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(w); desc.Height = UINT(h); desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial{pixels.data(), UINT(w * 4), 0};
    if (FAILED(device->CreateTexture2D(&desc, &initial, texture.put())) ||
        FAILED(device->CreateRenderTargetView(texture.get(), nullptr, view.put())))
      throw std::runtime_error("target creation failed");
    desc.BindFlags = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.put()))) throw std::runtime_error("staging failed");
    ID3D11RenderTargetView* targets[] = {view.get()};
    context->OMSetRenderTargets(1, targets, nullptr);
  }
  std::vector<uint8_t> read() {
    context->CopyResource(staging.get(), texture.get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) throw std::runtime_error("map failed");
    std::vector<uint8_t> out(size_t(width) * height * 4);
    for (int y = 0; y < height; ++y)
      std::memcpy(out.data() + size_t(y) * width * 4, static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch,
                  size_t(width) * 4);
    context->Unmap(staging.get(), 0);
    return out;
  }
};

struct Difference { int maximum = 0; double mean = 0; size_t over = 0; };
Difference compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  Difference d;
  uint64_t total = 0;
  size_t count = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    if ((i & 3) == 3) continue;  // alpha: Program is opaque on both sides
    const int delta = std::abs(int(a[i]) - int(b[i]));
    d.maximum = std::max(d.maximum, delta);
    if (delta > compositor::kBackdropReferenceTolerance) ++d.over;
    total += uint64_t(delta); ++count;
  }
  d.mean = count ? double(total) / double(count) : 0;
  return d;
}

TEST(D3D11BackdropBlur, MatchesTheSharedCpuReferenceAt1080p) {
  const int width = 1920, height = 1080;
  auto expected = backdrop_fixture::checkerBgra(width, height);
  GpuTarget gpu(width, height, expected);
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
  ASSERT_TRUE(pass.reserve(gpu.device.get(), width, height));
  const auto draws = backdrop_fixture::twoPlates1080p();
  ASSERT_EQ(2u, draws.size());
  for (const auto& draw : draws) {
    ASSERT_TRUE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));
    compositor::backdropReference(expected, width, height, draw);
  }
  const auto actual = gpu.read();
  const auto difference = compare(actual, expected);
  std::printf("[backdrop-parity] d3d11 vs reference: max=%d mean=%.4f over_tolerance=%zu\n", difference.maximum,
              difference.mean, difference.over);
  EXPECT_LE(difference.maximum, compositor::kBackdropReferenceTolerance);
  // The pass did something: the plate interiors no longer equal the checker.
  EXPECT_NE(actual, backdrop_fixture::checkerBgra(width, height));
}

TEST(D3D11BackdropBlur, MatchesTheReferenceAtSmallBlurAndOddSizes) {
  // A non-multiple-of-d frame and a plate touching the right/bottom edges:
  // exercises the clamped reads at the frame edge.
  const int width = 646, height = 362;
  auto expected = backdrop_fixture::checkerBgra(width, height, 5);
  GpuTarget gpu(width, height, expected);
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
  ASSERT_TRUE(pass.reserve(gpu.device.get(), width, height));
  corevideo::graphics::GraphicsBackdropSet set;
  set.width = width; set.height = height;
  corevideo::graphics::GraphicsBackdropPlate plate;
  plate.box = {401.3, 211.7, 260, 170}; plate.clip = {0, 0, double(width), double(height)};
  plate.cornerRadius = 9; plate.blur = 3; plate.tint = 0x30ff8000u;
  compositor::BackdropDraw draw;
  ASSERT_TRUE(compositor::resolveBackdropDraw(plate, set, {}, {0, 0, 1, 1}, {0, 0, 1, 1}, .75f, width, height, draw));
  ASSERT_TRUE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));
  compositor::backdropReference(expected, width, height, draw);
  const auto difference = compare(gpu.read(), expected);
  std::printf("[backdrop-parity] d3d11 small/odd vs reference: max=%d mean=%.4f\n", difference.maximum, difference.mean);
  EXPECT_LE(difference.maximum, compositor::kBackdropReferenceTolerance);
}

TEST(D3D11BackdropBlur, RefusesWithoutCapacityOrAWrongFormatInsteadOfFaulting) {
  const int width = 320, height = 180;
  GpuTarget gpu(width, height, backdrop_fixture::checkerBgra(width, height));
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
  corevideo::graphics::GraphicsBackdropSet set;
  set.width = width; set.height = height;
  corevideo::graphics::GraphicsBackdropPlate plate;
  plate.box = {20, 20, 200, 100}; plate.clip = {0, 0, double(width), double(height)}; plate.blur = 16;
  compositor::BackdropDraw draw;
  ASSERT_TRUE(compositor::resolveBackdropDraw(plate, set, {}, {0, 0, 1, 1}, {0, 0, 1, 1}, 1.f, width, height, draw));
  EXPECT_FALSE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));  // not reserved
  ASSERT_TRUE(pass.reserve(gpu.device.get(), 160, 90));
  EXPECT_FALSE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));  // too small
  ASSERT_TRUE(pass.reserve(gpu.device.get(), width, height));
  EXPECT_EQ(width, pass.capacityWidth());
  EXPECT_TRUE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));
}

// Frame-budget evidence (spec 6.1, owner ruling 2026-11-27). GPU time of the
// whole pass for the outputs-gate workload's two pack graphics at 1080p,
// measured with D3D11 timestamp queries around the pass only (the region
// copies, both blurs and both composites). Reported, not asserted: CI GPUs
// differ, and a time limit in a unit test would be a flaky gate. The numbers
// go in the PR and docs/reference/backdrop-blur.md with the hardware named.
void benchPlates(const char* label, const std::vector<compositor::BackdropDraw>& draws) {
  const int width = 1920, height = 1080;
  GpuTarget gpu(width, height, backdrop_fixture::checkerBgra(width, height));
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
  ASSERT_TRUE(pass.reserve(gpu.device.get(), width, height));
  D3D11_QUERY_DESC disjointDesc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, stampDesc{D3D11_QUERY_TIMESTAMP, 0};
  ComPtrLite<ID3D11Query> disjoint, begin, end;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateQuery(&disjointDesc, disjoint.put())));
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateQuery(&stampDesc, begin.put())));
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateQuery(&stampDesc, end.put())));
  std::vector<double> gpuUs, cpuUs;
  const int warmup = 30, frames = 600;
  for (int i = 0; i < warmup + frames; ++i) {
    gpu.context->Begin(disjoint.get());
    gpu.context->End(begin.get());
    const auto cpuStart = std::chrono::steady_clock::now();
    for (const auto& draw : draws)
      ASSERT_TRUE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));
    const auto cpuEnd = std::chrono::steady_clock::now();
    gpu.context->End(end.get());
    gpu.context->End(disjoint.get());
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};
    while (gpu.context->GetData(disjoint.get(), &timing, sizeof(timing), 0) == S_FALSE) std::this_thread::yield();
    UINT64 t0 = 0, t1 = 0;
    while (gpu.context->GetData(begin.get(), &t0, sizeof(t0), 0) == S_FALSE) std::this_thread::yield();
    while (gpu.context->GetData(end.get(), &t1, sizeof(t1), 0) == S_FALSE) std::this_thread::yield();
    if (i < warmup || timing.Disjoint || timing.Frequency == 0) continue;
    gpuUs.push_back(double(t1 - t0) * 1e6 / double(timing.Frequency));
    cpuUs.push_back(std::chrono::duration<double, std::micro>(cpuEnd - cpuStart).count());
  }
  ASSERT_GT(gpuUs.size(), size_t(frames / 2));
  const auto stats = [](std::vector<double> values) {
    std::sort(values.begin(), values.end());
    double sum = 0;
    for (double v : values) sum += v;
    struct { double mean, p50, p99, max; } s{sum / values.size(), values[values.size() / 2],
                                              values[std::min(values.size() - 1, values.size() * 99 / 100)], values.back()};
    return s;
  };
  const auto g = stats(gpuUs), c = stats(cpuUs);
  ComPtrLite<IDXGIDevice> dxgi;
  ComPtrLite<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC adapterDesc{};
  if (SUCCEEDED(gpu.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put()))) &&
      SUCCEEDED(dxgi->GetAdapter(adapter.put())))
    adapter->GetDesc(&adapterDesc);
  std::printf("[backdrop-bench] %s adapter=%ls frames=%zu plates=%zu\n", label, adapterDesc.Description, gpuUs.size(),
              draws.size());
  std::printf("[backdrop-bench] %s gpu_us mean=%.1f p50=%.1f p99=%.1f max=%.1f (budget 16667 at 60 fps)\n", label, g.mean,
              g.p50, g.p99, g.max);
  std::printf("[backdrop-bench] %s cpu_encode_us mean=%.1f p50=%.1f p99=%.1f max=%.1f\n", label, c.mean, c.p50, c.p99,
              c.max);
}

// The outputs-gate workload's two pack graphics: 1060x168 at blur 32 (1/4
// resolution) and 640x288 at the schema maximum blur 64 (1/8 resolution).
TEST(D3D11BackdropBlurBench, TwoGlassPlatesAt1080p) {
  const auto draws = backdrop_fixture::twoPlates1080p();
  ASSERT_EQ(2u, draws.size());
  benchPlates("two-plates", draws);
}

// The bound the schema allows: four full-frame plates at blur 16, the blur at
// which the pass runs at 1/2 resolution with the full 25-tap kernel (the most
// work per output pixel any plate can ask for).
TEST(D3D11BackdropBlurBench, WorstCaseFourFullFramePlatesAt1080p) {
  corevideo::graphics::GraphicsBackdropSet set;
  set.width = 1920; set.height = 1080;
  corevideo::graphics::GraphicsBackdropPlate plate;
  plate.box = {0, 0, 1920, 1080}; plate.clip = plate.box; plate.blur = 16; plate.tint = 0x20000000u;
  std::vector<compositor::BackdropDraw> draws;
  for (size_t i = 0; i < corevideo::graphics::kGraphicsBackdropMaxPlates; ++i) {
    compositor::BackdropDraw draw;
    ASSERT_TRUE(compositor::resolveBackdropDraw(plate, set, {}, {0, 0, 1, 1}, {0, 0, 1, 1}, 1.f, 1920, 1080, draw));
    ASSERT_EQ(2, draw.kernel.downsample);
    ASSERT_EQ(12, draw.kernel.radius);
    draws.push_back(draw);
  }
  benchPlates("worst-case-4x-fullframe", draws);
}

// End to end through the real compositor: a glass template over a hard
// checker blurs the picture inside the plate; the same template without the
// backdrop leaves it sharp. Proves the plan -> raster -> compositor wiring.
TEST(D3D11BackdropBlur, CompositorBlursProgramUnderAGlassPlate) {
  std::string error;
  const auto glass = corevideo::graphics::GraphicsTemplate::load(backdrop_fixture::glassTemplate(true), error);
  ASSERT_TRUE(glass) << error;
  const auto plain = corevideo::graphics::GraphicsTemplate::load(backdrop_fixture::glassTemplate(false), error);
  ASSERT_TRUE(plain) << error;
  const int width = 1280, height = 720;
  const std::vector<corevideo::modules::VideoFrame> frames{backdrop_fixture::checkerFrame(width, height)};
  const auto renderReady = [&](const corevideo::modules::CompositorRenderPlan& plan) {
    auto compositor = corevideo::modules::createD3D11Compositor();
    if (!compositor) throw std::runtime_error("no compositor");
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
      auto frame = compositor->render(plan, frames);
      if (std::find(frame.warnings.begin(), frame.warnings.end(), "graphics-preparing") == frame.warnings.end()) {
        frame = compositor->render(plan, frames);
        return frame;
      }
      if (std::chrono::steady_clock::now() >= limit) throw std::runtime_error("graphics preparation timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  };
  const auto blurred = renderReady(backdrop_fixture::glassPlan(width, height, glass));
  const auto sharp = renderReady(backdrop_fixture::glassPlan(width, height, plain));
  EXPECT_TRUE(std::find(blurred.warnings.begin(), blurred.warnings.end(), "graphics-backdrop-unavailable") ==
              blurred.warnings.end());
  // Inside the plate (0.25..0.75 of the frame), well clear of its edge.
  const auto inside = [](const auto& frame) { return backdrop_fixture::edgeEnergy(frame.preview, .32f, .32f, .36f, .36f); };
  const auto outside = [](const auto& frame) { return backdrop_fixture::edgeEnergy(frame.preview, .0f, .0f, .2f, .2f); };
  std::printf("[backdrop-e2e] d3d11 inside sharp=%llu glass=%llu; outside sharp=%llu glass=%llu\n",
              (unsigned long long)inside(sharp), (unsigned long long)inside(blurred),
              (unsigned long long)outside(sharp), (unsigned long long)outside(blurred));
  EXPECT_GT(inside(sharp), 0u);
  EXPECT_LT(inside(blurred) * 4, inside(sharp));
  EXPECT_EQ(outside(sharp), outside(blurred));
}


// #1383 Fit + blur. The layer-confined pass (loads clamped to the box, no
// padding) against the same CPU reference, at an odd size and fractional box.
TEST(D3D11FitBlur, LayerConfinedPassMatchesTheCpuReference) {
  const int width = 646, height = 362;
  auto expected = backdrop_fixture::checkerBgra(width, height, 7);
  GpuTarget gpu(width, height, expected);
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
  ASSERT_TRUE(pass.reserve(gpu.device.get(), width, height));
  compositor::BackdropDraw draw;
  ASSERT_TRUE(compositor::resolveFitBlurDraw({101.3f / width, 57.7f / height, 300.f / width, 200.f / height}, .8f,
                                             width, height, draw));
  ASSERT_TRUE(pass.apply(gpu.context.get(), gpu.texture.get(), gpu.view.get(), width, height, draw));
  compositor::backdropReference(expected, width, height, draw);
  const auto difference = compare(gpu.read(), expected);
  std::printf("[fit-blur-parity] d3d11 vs reference: max=%d mean=%.4f\n", difference.maximum, difference.mean);
  EXPECT_LE(difference.maximum, compositor::kBackdropReferenceTolerance);
}

corevideo::modules::ProgramFrame renderD3D11(const corevideo::modules::CompositorRenderPlan& plan,
                                             const std::vector<corevideo::modules::VideoFrame>& frames) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  if (!compositor) throw std::runtime_error("no compositor");
  (void)compositor->render(plan, frames);
  return compositor->render(plan, frames);
}

const uint8_t* at(const corevideo::modules::ProgramFramePreviewPixels& p, int x, int y) {
  return p.bgra.data() + (size_t(y) * p.width + x) * 4;
}

bool hasWarning(const corevideo::modules::ProgramFrame& frame, const std::string& warning) {
  return std::find(frame.warnings.begin(), frame.warnings.end(), warning) != frame.warnings.end();
}

// End to end through the real compositor: a 576x1024 clip on a full 1080p box.
TEST(D3D11FitBlur, CompositorPortraitClipShowsWholeClipSharpOverBlurredBars) {
  using namespace backdrop_fixture;
  const std::vector<corevideo::modules::VideoFrame> frames{pixelsFrame("media:clip", 576, 1024, noGreenChecker(576, 1024))};
  const auto blur = renderD3D11(fitPlan({fitLayer("media:clip", 0, {0, 0, 1, 1}, "fit-blur")}), frames);
  const auto fit = renderD3D11(fitPlan({fitLayer("media:clip", 0, {0, 0, 1, 1}, "fit")}), frames);
  const auto fill = renderD3D11(fitPlan({fitLayer("media:clip", 0, {0, 0, 1, 1}, "fill")}), frames);
  EXPECT_FALSE(hasWarning(blur, "source-fit-blur-unavailable"));
  ASSERT_EQ(320, blur.preview.width);
  ASSERT_EQ(180, blur.preview.height);
  // The sharp pass is the fit pass: the centre columns are fit's pixels.
  for (int y = 0; y < 180; ++y)
    for (int x = 112; x < 208; ++x)
      for (int c = 0; c < 3; ++c)
        ASSERT_EQ(at(fit.preview, x, y)[c], at(blur.preview, x, y)[c]) << x << "," << y;
  for (int y = 0; y < 180; ++y)
    for (const int x : {4, 50, 100, 220, 270, 315}) {
      const auto* p = at(blur.preview, x, y);
      EXPECT_LE(p[1], 2) << x << "," << y;
      EXPECT_GT(p[0] + p[2], 60) << x << "," << y;
    }
  const auto step = [](const corevideo::modules::ProgramFrame& f) {
    return std::max(maxNeighbourStep(f.preview, 0, 0, 100, 180), maxNeighbourStep(f.preview, 220, 0, 320, 180));
  };
  std::printf("[fit-blur-e2e] d3d11 bars max step fill=%d fit-blur=%d\n", step(fill), step(blur));
  EXPECT_GT(step(fill), 150);
  EXPECT_LT(step(blur) * 4, step(fill));
}

TEST(D3D11FitBlur, CompositorBoxNeverPullsANeighbourIntoItsBars) {
  using namespace backdrop_fixture;
  const std::vector<corevideo::modules::VideoFrame> frames{
      solidFrame("capture:green", 640, 360, 0, 255, 0), pixelsFrame("media:clip", 576, 1024, noGreenChecker(576, 1024))};
  const auto frame = renderD3D11(fitPlan({fitLayer("capture:green", 0, {0, 0, 1, 1}, "fill"),
                                          fitLayer("media:clip", 1, {.25f, .25f, .5f, .5f}, "fit-blur")}), frames);
  EXPECT_FALSE(hasWarning(frame, "source-fit-blur-unavailable"));
  for (int y = 0; y < frame.preview.height; ++y)
    for (int x = 0; x < frame.preview.width; ++x) {
      const bool inside = x >= 80 && x < 240 && y >= 45 && y < 135;
      const auto* p = at(frame.preview, x, y);
      if (inside) {
        ASSERT_LE(p[1], 2) << "neighbour green leaked into the box at " << x << "," << y;
        ASSERT_GT(p[0] + p[2], 60) << x << "," << y;
      } else {
        ASSERT_EQ(255, p[1]) << "outside the box changed at " << x << "," << y;
      }
    }
}

TEST(D3D11FitBlur, CompositorMatchingAspectIsPixelIdenticalToFill) {
  using namespace backdrop_fixture;
  const std::vector<corevideo::modules::VideoFrame> frames{pixelsFrame("media:wide", 1920, 1080, noGreenChecker(1920, 1080, 24))};
  const auto blur = renderD3D11(fitPlan({fitLayer("media:wide", 0, {0, 0, 1, 1}, "fit-blur")}), frames);
  const auto fill = renderD3D11(fitPlan({fitLayer("media:wide", 0, {0, 0, 1, 1}, "fill")}), frames);
  const auto fit = renderD3D11(fitPlan({fitLayer("media:wide", 0, {0, 0, 1, 1}, "fit")}), frames);
  EXPECT_EQ(fill.preview.bgra, blur.preview.bgra);
  EXPECT_EQ(fit.preview.bgra, blur.preview.bgra);
}

// ---------------------------------------------------------------------------
// #1420 focus pull (compositor/FocusBlur.h): one run's own atlas slice blurred
// on D3D11, all four premultiplied channels, judged against focusBlurReference.

namespace graphics = corevideo::graphics;

struct Atlas {
  int width = 0, height = 0;
  std::vector<uint8_t> pixels;
  std::vector<graphics::GraphicsAtlasSlice> slices;
  void fill(int x0, int y0, int x1, int y1, uint8_t b, uint8_t g, uint8_t r, uint8_t a) {
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) {
        const size_t o = (size_t(y) * width + x) * 4;
        pixels[o] = b; pixels[o + 1] = g; pixels[o + 2] = r; pixels[o + 3] = a;
      }
  }
};

// Three slices stacked with the atlas's 2 px gutter. Run 1 (sliceWidth x
// sliceHeight) is anti-aliased, premultiplied "text" on transparent: vertical
// stems, a bar and a diagonal with partial-coverage edges. Runs 0 and 2 and
// everything right of run 1 are solid red, so any load outside run 1's slice
// turns the blur red.
Atlas textAtlas(int sliceWidth, int sliceHeight) {
  Atlas atlas;
  atlas.width = sliceWidth + 60;
  atlas.height = 40 + 2 + sliceHeight + 2 + 40;
  atlas.pixels.assign(size_t(atlas.width) * atlas.height * 4, 0);
  atlas.slices = {{0, 0, atlas.width, 40}, {0, 42, sliceWidth, sliceHeight}, {0, 44 + sliceHeight, atlas.width, 40}};
  atlas.fill(0, 0, atlas.width, 40, 0, 0, 255, 255);
  atlas.fill(0, 44 + sliceHeight, atlas.width, atlas.height, 0, 0, 255, 255);
  atlas.fill(sliceWidth + 2, 42, atlas.width, 42 + sliceHeight, 0, 0, 255, 255);
  for (int y = 0; y < sliceHeight; ++y)
    for (int x = 0; x < sliceWidth; ++x) {
      const double px = x + .5, py = y + .5;
      double c = 0;
      if (py > sliceHeight * .15 && py < sliceHeight * .85)
        c = std::max(c, std::clamp(3.5 - std::abs(std::fmod(px, 22.) - 11.), 0., 1.));
      if (px > 8 && px < sliceWidth - 8) c = std::max(c, std::clamp(3. - std::abs(py - sliceHeight * .5), 0., 1.));
      c = std::max(c, std::clamp(2.5 - std::abs(px - 3 * py) / std::sqrt(10.), 0., 1.));
      atlas.fill(x, 42 + y, x + 1, 43 + y, uint8_t(std::lround(200 * c)), uint8_t(std::lround(230 * c)),
                 uint8_t(std::lround(255 * c)), uint8_t(std::lround(255 * c)));
    }
  return atlas;
}

ComPtrLite<ID3D11ShaderResourceView> atlasView(ID3D11Device* device, const Atlas& atlas) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = UINT(atlas.width); desc.Height = UINT(atlas.height); desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_IMMUTABLE;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D3D11_SUBRESOURCE_DATA initial{atlas.pixels.data(), UINT(atlas.width * 4), 0};
  ComPtrLite<ID3D11Texture2D> texture;
  ComPtrLite<ID3D11ShaderResourceView> view;
  if (FAILED(device->CreateTexture2D(&desc, &initial, texture.put())) ||
      FAILED(device->CreateShaderResourceView(texture.get(), nullptr, view.put())))
    throw std::runtime_error("atlas creation failed");
  return view;
}

// Run `run` drawn at `box` (target px; the drawing is the target) at blurPx.
compositor::FocusBlurDraw focusDraw(const Atlas& atlas, size_t run, const graphics::GraphicsBox& box, double blurPx,
                                    int width, int height, float opacity = 1.f,
                                    compositor::LayerRect scissor = {0.f, 0.f, 1.f, 1.f}, const float* edge = nullptr) {
  graphics::GraphicsRunLayout layout;
  layout.width = width; layout.height = height;
  layout.slices = atlas.slices;
  layout.runs.resize(layout.slices.size());
  layout.atlasWidth = atlas.width; layout.atlasHeight = atlas.height;
  graphics::GraphicsRunPlacement placement;
  placement.destination = box;
  placement.blurPx = blurPx;
  const compositor::LayerRect destination{float(box.x / width), float(box.y / height), float(box.width / width),
                                          float(box.height / height)};
  const float none[4]{};
  compositor::FocusBlurDraw draw;
  EXPECT_TRUE(compositor::resolveFocusBlurDraw(layout, run, placement, destination, scissor, opacity, edge ? edge : none,
                                               width, height, draw));
  return draw;
}

// Every channel, alpha included (a run keys over a transparent target too).
Difference compareAll(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  Difference d;
  uint64_t total = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const int delta = std::abs(int(a[i]) - int(b[i]));
    d.maximum = std::max(d.maximum, delta);
    if (delta > compositor::kBackdropReferenceTolerance) ++d.over;
    total += uint64_t(delta);
  }
  d.mean = a.empty() ? 0 : double(total) / double(a.size());
  return d;
}

TEST(D3D11FocusBlur, RunPassMatchesTheCpuReference) {
  const auto atlas = textAtlas(640, 100);
  struct Case { int width, height; graphics::GraphicsBox box; float opacity; };
  // 1080p, scaled up 1.41x; and an odd target whose run hangs off the bottom.
  const Case cases[] = {{1920, 1080, {101.3, 803.7, 905.5, 141.2}, 1.f}, {1366, 769, {37.6, 700.4, 577.9, 90.3}, .85f}};
  for (const auto& c : cases) {
    for (const double blurPx : {12., 8., 2.}) {
      const auto label = std::to_string(c.width) + "x" + std::to_string(c.height) + " blurPx " + std::to_string(blurPx);
      const auto before = backdrop_fixture::checkerBgra(c.width, c.height);
      auto expected = before;
      GpuTarget gpu(c.width, c.height, before);
      D3D11BackdropBlur pass;
      std::string error;
      ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
      ASSERT_TRUE(pass.reserve(gpu.device.get(), c.width, c.height));
      const auto view = atlasView(gpu.device.get(), atlas);
      const auto draw = focusDraw(atlas, 1, c.box, blurPx, c.width, c.height, c.opacity);
      ASSERT_TRUE(pass.applyRun(gpu.context.get(), view.get(), atlas.width, atlas.height, gpu.view.get(), c.width,
                                c.height, draw)) << label;
      compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, expected, c.width, c.height, draw);
      const auto actual = gpu.read();
      const auto difference = compareAll(actual, expected);
      std::printf("[focus-parity] d3d11 %dx%d blurPx %.0f (d=%d r=%d) vs reference: max=%d mean=%.4f over=%zu\n",
                  c.width, c.height, blurPx, draw.kernel.downsample, draw.kernel.radius, difference.maximum,
                  difference.mean, difference.over);
      EXPECT_LE(difference.maximum, compositor::kBackdropReferenceTolerance) << label;
      EXPECT_NE(actual, before) << label << ": the pass drew nothing";
      EXPECT_NE(expected, before) << label << ": the reference drew nothing";
    }
  }
}

// The sharp run draw exactly as D3D11Compositor::drawOverlayLayer issues it:
// the compositor's vertex shader and overlay pixel shader, the viewport on the
// destination, the scissor rounded out as setScissorFromRect does, the linear
// clamp sampler and the premultiplied blend.
void drawSharpRun(GpuTarget& gpu, ID3D11ShaderResourceView* atlas, const Atlas& a, size_t run,
                  const graphics::GraphicsBox& box, const compositor::LayerRect& scissor, float opacity,
                  const float edge[4]) {
  using namespace corevideo::modules;
  std::string error;
  const auto vsBlob = compileShader(kCompositorVertexShader, "main", "vs_5_0", error);
  const auto psBlob = vsBlob ? compileShader(kCompositorOverlayPixelShader, "main", "ps_5_0", error) : ComPtrLite<ID3DBlob>{};
  ASSERT_TRUE(psBlob) << error;
  ComPtrLite<ID3D11VertexShader> vs;
  ComPtrLite<ID3D11PixelShader> ps;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs.put())));
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, ps.put())));
  D3D11_SAMPLER_DESC samplerDesc{};
  samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
  ComPtrLite<ID3D11SamplerState> sampler;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateSamplerState(&samplerDesc, sampler.put())));
  D3D11_BLEND_DESC blendDesc{};
  auto& rt = blendDesc.RenderTarget[0];
  rt.BlendEnable = TRUE;
  rt.SrcBlend = D3D11_BLEND_ONE; rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D11_BLEND_OP_ADD;
  rt.SrcBlendAlpha = D3D11_BLEND_ONE; rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  ComPtrLite<ID3D11BlendState> blend;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateBlendState(&blendDesc, blend.put())));
  D3D11_RASTERIZER_DESC rasterDesc{};
  rasterDesc.FillMode = D3D11_FILL_SOLID; rasterDesc.CullMode = D3D11_CULL_NONE; rasterDesc.ScissorEnable = TRUE;
  ComPtrLite<ID3D11RasterizerState> raster;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateRasterizerState(&rasterDesc, raster.put())));
  LayerShaderConstants constants{};
  const auto& slice = a.slices[run];
  constants.color[0] = constants.color[1] = constants.color[2] = 1.f;
  constants.color[3] = opacity;
  constants.uvScale[0] = float(slice.width) / a.width; constants.uvScale[1] = float(slice.height) / a.height;
  constants.uvOffset[0] = float(slice.x) / a.width; constants.uvOffset[1] = float(slice.y) / a.height;
  std::memcpy(constants.revealEdge, edge, sizeof(constants.revealEdge));
  D3D11_BUFFER_DESC cb{};
  cb.ByteWidth = sizeof(LayerShaderConstants); cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  const D3D11_SUBRESOURCE_DATA initial{&constants, 0, 0};
  ComPtrLite<ID3D11Buffer> buffer;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateBuffer(&cb, &initial, buffer.put())));
  const D3D11_VIEWPORT viewport{float(box.x), float(box.y), float(box.width), float(box.height), 0.f, 1.f};
  const auto w = float(gpu.width), h = float(gpu.height);
  const D3D11_RECT rect{std::clamp(LONG(std::floor(scissor.x * w)), 0L, LONG(gpu.width)),
                        std::clamp(LONG(std::floor(scissor.y * h)), 0L, LONG(gpu.height)),
                        std::clamp(LONG(std::ceil((scissor.x + scissor.width) * w)), 0L, LONG(gpu.width)),
                        std::clamp(LONG(std::ceil((scissor.y + scissor.height) * h)), 0L, LONG(gpu.height))};
  ID3D11Buffer* buffers[] = {buffer.get()};
  ID3D11SamplerState* samplers[] = {sampler.get()};
  ID3D11ShaderResourceView* views[] = {atlas};
  ID3D11RenderTargetView* targets[] = {gpu.view.get()};
  gpu.context->OMSetRenderTargets(1, targets, nullptr);
  gpu.context->IASetInputLayout(nullptr);
  gpu.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  gpu.context->VSSetShader(vs.get(), nullptr, 0);
  gpu.context->PSSetShader(ps.get(), nullptr, 0);
  gpu.context->PSSetConstantBuffers(0, 1, buffers);
  gpu.context->PSSetSamplers(0, 1, samplers);
  gpu.context->PSSetShaderResources(0, 1, views);
  gpu.context->OMSetBlendState(blend.get(), nullptr, 0xffffffffu);
  gpu.context->RSSetState(raster.get());
  gpu.context->RSSetViewports(1, &viewport);
  gpu.context->RSSetScissorRects(1, &rect);
  gpu.context->Draw(3, 0);
}

// Carry T6-c2: the focus composite covers exactly the pixels the real sharp
// run draw covers, with the same reveal-edge feather and opacity. An all-white
// atlas blurs to white, so the two must agree to the reference tolerance on
// every pixel, alpha included, over a transparent target (the key pass's case).
// Measured here: the sharp draw's left/top edges follow the pixel-centre rule
// (they are triangle edges) but its right/bottom edges are D3D11's implicit
// viewport scissor, which truncates (clipToD3D11ViewportScissor). Checked on
// the hardware device and on WARP, so it is the API's rule, not one GPU's.
struct MaskCase {
  const char* name;
  graphics::GraphicsBox box;
  compositor::LayerRect mask;
};

void focusMatchesTheSharpDraw(D3D_DRIVER_TYPE driver, const MaskCase& c, const float edge[4],
                              std::vector<uint8_t>& focusOut, compositor::FocusBlurDraw& drawOut) {
  const int width = 640, height = 360;
  auto atlas = textAtlas(320, 80);
  atlas.fill(0, 0, atlas.width, atlas.height, 255, 255, 255, 255);
  const float opacity = .8f;
  const std::vector<uint8_t> clear(size_t(width) * height * 4, 0);
  const auto label = std::string(c.name) + (driver == D3D_DRIVER_TYPE_WARP ? " (WARP)" : " (hardware)");

  GpuTarget focusGpu(width, height, clear, driver);
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(focusGpu.device.get(), error)) << error;
  ASSERT_TRUE(pass.reserve(focusGpu.device.get(), width, height));
  auto draw = focusDraw(atlas, 1, c.box, 8, width, height, opacity, c.mask, edge);
  compositor::clipToD3D11ViewportScissor(draw);
  const auto focusView = atlasView(focusGpu.device.get(), atlas);
  ASSERT_TRUE(pass.applyRun(focusGpu.context.get(), focusView.get(), atlas.width, atlas.height, focusGpu.view.get(),
                            width, height, draw)) << label;
  const auto focus = focusGpu.read();

  GpuTarget sharpGpu(width, height, clear, driver);
  const auto sharpView = atlasView(sharpGpu.device.get(), atlas);
  drawSharpRun(sharpGpu, sharpView.get(), atlas, 1, c.box, c.mask, opacity, edge);
  const auto sharp = sharpGpu.read();

  auto expected = clear;
  compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, expected, width, height, draw);

  const auto vsSharp = compareAll(focus, sharp), vsReference = compareAll(focus, expected);
  std::printf("[focus-mask] d3d11 %s: focus vs sharp run draw max=%d mean=%.4f; vs reference max=%d mean=%.4f\n",
              label.c_str(), vsSharp.maximum, vsSharp.mean, vsReference.maximum, vsReference.mean);
  EXPECT_LE(vsSharp.maximum, compositor::kBackdropReferenceTolerance) << label;
  EXPECT_LE(vsReference.maximum, compositor::kBackdropReferenceTolerance) << label;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      if (x < draw.bounds.x0 || x >= draw.bounds.x1 || y < draw.bounds.y0 || y >= draw.bounds.y1)
        ASSERT_EQ(0, focus[(size_t(y) * width + x) * 4 + 3]) << label << ": drawn outside the bounds at " << x << "," << y;
  focusOut = focus;
  drawOut = draw;
}

TEST(D3D11FocusBlur, FocusPassHonoursTheMaskAndRevealEdge) {
  const int width = 640, height = 360;
  // Feather: full coverage to x 400, none from x 460 (normal +x, lead 460, width 60).
  const float edge[4]{1.f, 0.f, 460.f, 1.f / 60.f};
  // A: box edges at 100.6 / 80.6 exclude column 100 / row 80 (centres 100.5,
  // 80.5); the mask cuts the right at 420.2 (rounded out: column 420 drawn,
  // 421 not); the box's bottom 230.8 is truncated (row 230 not drawn).
  const MaskCase cut{"mask+feather", {100.6, 80.6, 400.4, 150.2},
                     {90.f / width, 70.f / height, (420.2f - 90.f) / width, (300.f - 70.f) / height}};
  // B: box edges at 100.3 / 80.3 include column 100 / row 80; the right edge
  // 500.8 and bottom 230.8 are truncated (column 500, row 230 not drawn).
  const MaskCase open{"open", {100.3, 80.3, 400.5, 150.5}, {0.f, 0.f, 1.f, 1.f}};
  const auto alpha = [&](const std::vector<uint8_t>& p, int x, int y) { return int(p[(size_t(y) * width + x) * 4 + 3]); };
  for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    std::vector<uint8_t> focus;
    compositor::FocusBlurDraw draw;
    focusMatchesTheSharpDraw(driver, cut, edge, focus, draw);
    if (focus.empty()) return;  // the helper already failed
    EXPECT_EQ(100, draw.bounds.x0);
    EXPECT_EQ(80, draw.bounds.y0);
    EXPECT_EQ(421, draw.bounds.x1);
    EXPECT_EQ(230, draw.bounds.y1);
    EXPECT_EQ(0, alpha(focus, 100, 150)) << "column 100's centre is left of the destination";
    EXPECT_EQ(204, alpha(focus, 101, 150));
    EXPECT_EQ(0, alpha(focus, 200, 80)) << "row 80's centre is above the destination";
    EXPECT_EQ(204, alpha(focus, 200, 81));
    EXPECT_EQ(204, alpha(focus, 200, 229));
    EXPECT_EQ(0, alpha(focus, 200, 230)) << "the fractional bottom edge is truncated";
    // The feather: full before 400, ramping down, still partly drawn at the mask edge.
    EXPECT_EQ(204, alpha(focus, 390, 150));
    EXPECT_GT(alpha(focus, 405, 150), alpha(focus, 415, 150));
    EXPECT_GT(alpha(focus, 420, 150), 0);
    EXPECT_LT(alpha(focus, 405, 150), 204);
    EXPECT_EQ(0, alpha(focus, 421, 150));

    const float noEdge[4]{};
    focus.clear();
    focusMatchesTheSharpDraw(driver, open, noEdge, focus, draw);
    if (focus.empty()) return;  // the helper already failed
    EXPECT_EQ(204, alpha(focus, 100, 150)) << "column 100's centre is inside the destination";
    EXPECT_EQ(204, alpha(focus, 200, 80)) << "row 80's centre is inside the destination";
    EXPECT_EQ(204, alpha(focus, 499, 229));
    EXPECT_EQ(0, alpha(focus, 200, 230)) << "the fractional bottom edge is truncated";
    EXPECT_EQ(0, alpha(focus, 500, 150)) << "the fractional right edge is truncated";
    EXPECT_EQ(500, draw.bounds.x1);
    EXPECT_EQ(230, draw.bounds.y1);
  }
}

// Through the real compositor: a whole-frame template whose name text enters
// with `move` over 400 ms linear (radius 24 for focus) on a solid plate. The
// Program is 640x360 so the 320x180 readback preview samples every other
// pixel; the template is 1920 units wide, so drawing px = 3 target px.
std::string focusTemplate(const std::string& move) {
  const std::string radius = move == "focus" ? R"(,"radius":24)" : "";
  return R"({"schemaVersion":1,"templateId":"focus-test","templateVersion":1,"name":"Focus test","family":"title",
    "canvas":{"width":1920,"height":1080},"bounds":{"width":1920,"height":1080},
    "brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],
    "fields":[{"id":"name","type":"string","default":"FOCUS 1420","required":true,"bindable":true,"maxLength":128}],
    "animations":{"in":{"type":"none"},"out":{"type":"none"}},
    "layers":[{"id":"plate","type":"rect","x":80,"y":540,"width":1760,"height":460,"fill":{"token":"brand.primary"}},
      {"id":"name-label","type":"text","text":{"field":"name"},"x":120,"y":560,"width":1680,"height":420,
       "font":{"token":"brand.fontBody"},"fontWeight":700,"fontSize":300,"lineHeight":1.2,
       "color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis",
       "animations":{"in":{"type":")" + move + R"(","durationMs":400,"easing":"linear")" + radius +
         R"(},"out":{"type":"fade","durationMs":200,"easing":"linear"}}}]})";
}

corevideo::modules::ProgramFrame renderFocusFrame(const std::string& move, const graphics::GraphicsMotionState& state) {
  std::string error;
  const auto definition = graphics::GraphicsTemplate::load(focusTemplate(move), error);
  if (!definition) throw std::runtime_error(error);
  auto plan = backdrop_fixture::glassPlan(640, 360, definition);
  auto input = std::make_shared<graphics::GraphicsTemplateInput>(*plan.layers[1].overlay.graphicsTemplate);
  input->fields = definition->defaultFields();
  input->brand = graphics::test::motionBrand();
  plan.layers[1].overlay.graphicsTemplate = std::move(input);
  plan.layers[1].overlay.graphicsMotion = state;
  const std::vector<corevideo::modules::VideoFrame> frames{backdrop_fixture::checkerFrame(640, 360)};
  auto compositor = corevideo::modules::createD3D11Compositor();
  if (!compositor) throw std::runtime_error("no compositor");
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    auto frame = compositor->render(plan, frames);
    if (!hasWarning(frame, "graphics-preparing")) frame = compositor->render(plan, frames);
    if (!hasWarning(frame, "graphics-preparing")) {
      if (frame.preview.width != 320 || frame.preview.height != 180) throw std::runtime_error("no preview readback");
      return frame;
    }
    if (std::chrono::steady_clock::now() >= limit) throw std::runtime_error("graphics preparation timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

const graphics::GraphicsMotionState kSettled{graphics::GraphicsMotionPhase::Settled, 0,
                                             {"fade", "left", "linear", 0}, {"fade", "left", "linear", 0}};
// Half way through the name's entrance: opacity .5, blurPx 12 drawing px (4 target px).
const graphics::GraphicsMotionState kMidIn{graphics::GraphicsMotionPhase::In, 200,
                                           {"fade", "left", "linear", 0}, {"fade", "left", "linear", 0}};

// The text's sharpest horizontal step inside the plate (preview px).
int textStep(const corevideo::modules::ProgramFrame& frame) {
  return backdrop_fixture::maxNeighbourStep(frame.preview, 20, 94, 300, 164);
}

TEST(D3D11FocusBlur, CompositorFocusPullSharpensToTheSharpRaster) {
  const auto focusSettled = renderFocusFrame("focus", kSettled);
  const auto fadeSettled = renderFocusFrame("fade", kSettled);
  EXPECT_FALSE(hasWarning(focusSettled, "graphics-focus-unavailable"));
  EXPECT_EQ(fadeSettled.programPixelSignature, focusSettled.programPixelSignature);
  EXPECT_TRUE(focusSettled.preview.bgra == fadeSettled.preview.bgra)
      << "a settled focus run must be the sharp raster, pixel for pixel";
  const auto focusMid = renderFocusFrame("focus", kMidIn);
  const auto fadeMid = renderFocusFrame("fade", kMidIn);
  EXPECT_FALSE(hasWarning(focusMid, "graphics-focus-unavailable"));
  EXPECT_FALSE(focusMid.preview.bgra == fadeMid.preview.bgra) << "mid-in the run must be blurred";
  std::printf("[focus-e2e] d3d11 text max step: settled=%d fade mid-in=%d focus mid-in=%d\n", textStep(focusSettled),
              textStep(fadeMid), textStep(focusMid));
  EXPECT_GT(textStep(fadeMid), 60) << "the sharp half-faded text has hard edges";
  EXPECT_LT(textStep(focusMid) * 2, textStep(fadeMid)) << "focus mid-in is softer than the same fade";
}

TEST(D3D11FocusBlur, UnavailablePassDrawsSharpAndWarns) {
  compositor::setFocusBlurUnavailableForTest(true);
  struct Disarm { ~Disarm() { compositor::setFocusBlurUnavailableForTest(false); } } disarm;
  const auto focusMid = renderFocusFrame("focus", kMidIn);
  compositor::setFocusBlurUnavailableForTest(false);
  const auto fadeMid = renderFocusFrame("fade", kMidIn);
  EXPECT_TRUE(hasWarning(focusMid, "graphics-focus-unavailable"));
  EXPECT_EQ("degraded", focusMid.health);
  EXPECT_FALSE(hasWarning(fadeMid, "graphics-focus-unavailable"));
  // Focus and fade share the opacity curve, so the sharp fallback is exactly the fade frame.
  ASSERT_FALSE(focusMid.preview.bgra.empty());
  EXPECT_EQ(fadeMid.programPixelSignature, focusMid.programPixelSignature);
  EXPECT_TRUE(focusMid.preview.bgra == fadeMid.preview.bgra) << "the run must draw sharp";
}

// Frame-budget evidence for the focus pass (reported, not asserted, like the
// glass bench). Four blurred runs: a lower third's name and title and a Q&A's
// question and asker, entering together. The 16 tile-name plates never focus
// (spec 6.6), so they add no focus work. Two blurs per size: the entrance's
// first frame (radius 24, the schema maximum) and blurPx 6, where the pass
// runs at 1/2 resolution (the most low-resolution pixels per run).
void benchRuns(const char* label, int width, int height, double scale, double blurPx) {
  // Run sizes at 1080p (template px), stacked in one atlas like the raster's.
  const int sizes[4][2] = {{996, 62}, {996, 42}, {1400, 120}, {600, 48}};
  Atlas atlas;
  atlas.width = int(std::ceil(1400 * scale));
  for (const auto& s : sizes) {
    atlas.slices.push_back({0, atlas.height, int(std::ceil(s[0] * scale)), int(std::ceil(s[1] * scale))});
    atlas.height += int(std::ceil(s[1] * scale)) + 2;
  }
  atlas.pixels.assign(size_t(atlas.width) * atlas.height * 4, 0);
  const auto text = textAtlas(256, 64);  // tile its glyph pattern into every slice
  for (const auto& slice : atlas.slices)
    for (int y = 0; y < slice.height; ++y)
      for (int x = 0; x < slice.width; ++x)
        std::memcpy(&atlas.pixels[(size_t(slice.y + y) * atlas.width + x) * 4],
                    &text.pixels[(size_t(42 + y % 64) * text.width + x % 256) * 4], 4);
  GpuTarget gpu(width, height, backdrop_fixture::checkerBgra(width, height));
  D3D11BackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(gpu.device.get(), error)) << error;
  ASSERT_TRUE(pass.reserve(gpu.device.get(), width, height));
  const auto view = atlasView(gpu.device.get(), atlas);
  const double boxes[4][2] = {{96, 846}, {96, 912}, {260, 120}, {260, 250}};
  std::vector<compositor::FocusBlurDraw> draws;
  for (size_t i = 0; i < 4; ++i)
    draws.push_back(focusDraw(atlas, i, {boxes[i][0] * scale, boxes[i][1] * scale, sizes[i][0] * scale, sizes[i][1] * scale},
                              blurPx * scale, width, height, .6f));
  D3D11_QUERY_DESC disjointDesc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, stampDesc{D3D11_QUERY_TIMESTAMP, 0};
  ComPtrLite<ID3D11Query> disjoint, begin, end;
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateQuery(&disjointDesc, disjoint.put())));
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateQuery(&stampDesc, begin.put())));
  ASSERT_TRUE(SUCCEEDED(gpu.device->CreateQuery(&stampDesc, end.put())));
  std::vector<double> gpuUs, cpuUs;
  const int warmup = 30, frames = 600;
  for (int i = 0; i < warmup + frames; ++i) {
    gpu.context->Begin(disjoint.get());
    gpu.context->End(begin.get());
    const auto cpuStart = std::chrono::steady_clock::now();
    for (const auto& draw : draws)
      ASSERT_TRUE(pass.applyRun(gpu.context.get(), view.get(), atlas.width, atlas.height, gpu.view.get(), width, height, draw));
    const auto cpuEnd = std::chrono::steady_clock::now();
    gpu.context->End(end.get());
    gpu.context->End(disjoint.get());
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};
    while (gpu.context->GetData(disjoint.get(), &timing, sizeof(timing), 0) == S_FALSE) std::this_thread::yield();
    UINT64 t0 = 0, t1 = 0;
    while (gpu.context->GetData(begin.get(), &t0, sizeof(t0), 0) == S_FALSE) std::this_thread::yield();
    while (gpu.context->GetData(end.get(), &t1, sizeof(t1), 0) == S_FALSE) std::this_thread::yield();
    if (i < warmup || timing.Disjoint || timing.Frequency == 0) continue;
    gpuUs.push_back(double(t1 - t0) * 1e6 / double(timing.Frequency));
    cpuUs.push_back(std::chrono::duration<double, std::micro>(cpuEnd - cpuStart).count());
  }
  ASSERT_GT(gpuUs.size(), size_t(frames / 2));
  const auto stats = [](std::vector<double> values) {
    std::sort(values.begin(), values.end());
    double sum = 0;
    for (double v : values) sum += v;
    struct { double mean, p50, p99, max; } s{sum / values.size(), values[values.size() / 2],
                                              values[std::min(values.size() - 1, values.size() * 99 / 100)], values.back()};
    return s;
  };
  const auto g = stats(gpuUs), c = stats(cpuUs);
  ComPtrLite<IDXGIDevice> dxgi;
  ComPtrLite<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC adapterDesc{};
  if (SUCCEEDED(gpu.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put()))) &&
      SUCCEEDED(dxgi->GetAdapter(adapter.put())))
    adapter->GetDesc(&adapterDesc);
  std::printf("[focus-bench] %s %dx%d blurPx %.0f adapter=%ls frames=%zu runs=4 (d=%d,%d,%d,%d)\n", label, width, height,
              blurPx * scale, adapterDesc.Description, gpuUs.size(), draws[0].kernel.downsample,
              draws[1].kernel.downsample, draws[2].kernel.downsample, draws[3].kernel.downsample);
  std::printf("[focus-bench] %s gpu_ms 4 runs mean=%.3f p50=%.3f p99=%.3f max=%.3f; per run mean=%.3f (budget 16.667)\n",
              label, g.mean / 1000, g.p50 / 1000, g.p99 / 1000, g.max / 1000, g.mean / 4000);
  std::printf("[focus-bench] %s cpu_encode_us mean=%.1f p50=%.1f p99=%.1f max=%.1f\n", label, c.mean, c.p50, c.p99, c.max);
}

TEST(D3D11FocusBlurBench, LowerThirdAndQaFocusPlus16TileNamesAt1080p) {
  benchRuns("1080p-entrance", 1920, 1080, 1., 24.);
  benchRuns("1080p-half-res", 1920, 1080, 1., 6.);
}

TEST(D3D11FocusBlurBench, LowerThirdAndQaFocusAt4K) {
  benchRuns("4k-entrance", 3840, 2160, 2., 24.);
  benchRuns("4k-half-res", 3840, 2160, 2., 6.);
}

}  // namespace

#endif
