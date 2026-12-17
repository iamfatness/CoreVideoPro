// P9 true backdrop blur on Metal: the twin of D3D11BackdropBlurTest.cpp. The
// GPU pass is judged against the SAME CPU reference and the same tolerance
// (compositor/BackdropBlur.h), which is how Mac and Windows are held to the
// same picture: each matches the reference on its own GPU. A machine without
// a Metal device logs the reason and returns green (the vendored gtest has no
// GTEST_SKIP; same pattern as MetalCompositorTest.cpp). The #1420 focus pull
// tests (MetalFocusBlur.*) are the twins of D3D11FocusBlur.* and run only in
// the native-metal-macos CI job (the stub build never compiles this file).

#include <gtest/gtest.h>

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL

#import <Metal/Metal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "BackdropBlurFixture.h"
#include "GraphicsMotionFixture.h"
#include "compositor/BackdropBlur.h"
#include "compositor/CompositorFaultInjection.h"
#include "compositor/CompositorShaderParams.h"
#include "compositor/FocusBlur.h"
#include "compositor/MetalBackdropBlur.h"
#include "compositor/MetalCompositorLibrary.h"
#include "compositor/MetalCompositorShaders.h"
#include "modules/Interfaces.h"

namespace {

using corevideo::modules::MetalBackdropBlur;
namespace compositor = corevideo::compositor;

id<MTLTexture> makeTarget(id<MTLDevice> device, int width, int height, const std::vector<uint8_t>& pixels) {
  MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:NSUInteger(width)
                                                                                 height:NSUInteger(height)
                                                                              mipmapped:NO];
  desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  desc.storageMode = MTLStorageModeShared;
  id<MTLTexture> texture = [device newTextureWithDescriptor:desc];
  [texture replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(width), NSUInteger(height))
             mipmapLevel:0
               withBytes:pixels.data()
             bytesPerRow:NSUInteger(width) * 4];
  return texture;
}

std::vector<uint8_t> readTarget(id<MTLTexture> texture) {
  std::vector<uint8_t> out(size_t(texture.width) * texture.height * 4);
  [texture getBytes:out.data()
        bytesPerRow:texture.width * 4
         fromRegion:MTLRegionMake2D(0, 0, texture.width, texture.height)
        mipmapLevel:0];
  return out;
}

int maxDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, double& mean) {
  int maximum = 0;
  uint64_t total = 0;
  size_t count = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    if ((i & 3) == 3) continue;
    const int delta = std::abs(int(a[i]) - int(b[i]));
    maximum = std::max(maximum, delta);
    total += uint64_t(delta); ++count;
  }
  mean = count ? double(total) / double(count) : 0;
  return maximum;
}

#define METAL_DEVICE_OR_SKIP(var)                                           \
  id<MTLDevice> var = MTLCreateSystemDefaultDevice();                       \
  if (!var) {                                                               \
    std::fprintf(stderr, "[metal-test] unavailable: no Metal device\n");    \
    return;                                                                 \
  }

TEST(MetalBackdropBlur, MatchesTheSharedCpuReferenceAt1080p) {
  METAL_DEVICE_OR_SKIP(device);
  const int width = 1920, height = 1080;
  auto expected = backdrop_fixture::checkerBgra(width, height);
  id<MTLTexture> target = makeTarget(device, width, height, expected);
  ASSERT_TRUE(target != nil);
  MetalBackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(device, error)) << error;
  ASSERT_TRUE(pass.reserve(device, width, height));
  const auto draws = backdrop_fixture::twoPlates1080p();
  ASSERT_EQ(2u, draws.size());
  id<MTLCommandQueue> queue = [device newCommandQueue];
  id<MTLCommandBuffer> commandBuffer = [queue commandBuffer];
  for (const auto& draw : draws) {
    ASSERT_TRUE(pass.apply(commandBuffer, target, draw));
    compositor::backdropReference(expected, width, height, draw);
  }
  [commandBuffer commit];
  [commandBuffer waitUntilCompleted];
  ASSERT_TRUE(commandBuffer.status == MTLCommandBufferStatusCompleted);
  const auto actual = readTarget(target);
  double mean = 0;
  const int maximum = maxDifference(actual, expected, mean);
  std::printf("[backdrop-parity] metal vs reference: max=%d mean=%.4f\n", maximum, mean);
  EXPECT_LE(maximum, compositor::kBackdropReferenceTolerance);
  EXPECT_NE(actual, backdrop_fixture::checkerBgra(width, height));
}

TEST(MetalBackdropBlur, MatchesTheReferenceAtSmallBlurAndOddSizes) {
  METAL_DEVICE_OR_SKIP(device);
  const int width = 646, height = 362;
  auto expected = backdrop_fixture::checkerBgra(width, height, 5);
  id<MTLTexture> target = makeTarget(device, width, height, expected);
  MetalBackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(device, error)) << error;
  ASSERT_TRUE(pass.reserve(device, width, height));
  corevideo::graphics::GraphicsBackdropSet set;
  set.width = width; set.height = height;
  corevideo::graphics::GraphicsBackdropPlate plate;
  plate.box = {401.3, 211.7, 260, 170}; plate.clip = {0, 0, double(width), double(height)};
  plate.cornerRadius = 9; plate.blur = 3; plate.tint = 0x30ff8000u;
  compositor::BackdropDraw draw;
  ASSERT_TRUE(compositor::resolveBackdropDraw(plate, set, {}, {0, 0, 1, 1}, {0, 0, 1, 1}, .75f, width, height, draw));
  id<MTLCommandQueue> queue = [device newCommandQueue];
  id<MTLCommandBuffer> commandBuffer = [queue commandBuffer];
  ASSERT_TRUE(pass.apply(commandBuffer, target, draw));
  [commandBuffer commit];
  [commandBuffer waitUntilCompleted];
  compositor::backdropReference(expected, width, height, draw);
  double mean = 0;
  const int maximum = maxDifference(readTarget(target), expected, mean);
  std::printf("[backdrop-parity] metal small/odd vs reference: max=%d mean=%.4f\n", maximum, mean);
  EXPECT_LE(maximum, compositor::kBackdropReferenceTolerance);
}

// Reported, not asserted (see the D3D11 bench). A CI virtual machine's GPU
// time says nothing about a customer Mac; the line is for local runs.
TEST(MetalBackdropBlurBench, TwoGlassPlatesAt1080p) {
  METAL_DEVICE_OR_SKIP(device);
  const int width = 1920, height = 1080;
  id<MTLTexture> target = makeTarget(device, width, height, backdrop_fixture::checkerBgra(width, height));
  MetalBackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(device, error)) << error;
  ASSERT_TRUE(pass.reserve(device, width, height));
  const auto draws = backdrop_fixture::twoPlates1080p();
  id<MTLCommandQueue> queue = [device newCommandQueue];
  std::vector<double> gpuUs;
  for (int i = 0; i < 230; ++i) {
    id<MTLCommandBuffer> commandBuffer = [queue commandBuffer];
    for (const auto& draw : draws) ASSERT_TRUE(pass.apply(commandBuffer, target, draw));
    [commandBuffer commit];
    [commandBuffer waitUntilCompleted];
    if (i >= 30 && commandBuffer.GPUEndTime > commandBuffer.GPUStartTime)
      gpuUs.push_back((commandBuffer.GPUEndTime - commandBuffer.GPUStartTime) * 1e6);
  }
  if (gpuUs.empty()) return;
  std::sort(gpuUs.begin(), gpuUs.end());
  double sum = 0;
  for (double v : gpuUs) sum += v;
  std::printf("[backdrop-bench] metal device=%s frames=%zu gpu_us mean=%.1f p50=%.1f p99=%.1f max=%.1f\n",
              device.name.UTF8String, gpuUs.size(), sum / gpuUs.size(), gpuUs[gpuUs.size() / 2],
              gpuUs[std::min(gpuUs.size() - 1, gpuUs.size() * 99 / 100)], gpuUs.back());
}

TEST(MetalBackdropBlur, CompositorBlursProgramUnderAGlassPlate) {
  auto probe = corevideo::modules::createMetalCompositor();
  if (!probe) { std::fprintf(stderr, "[metal-test] unavailable: no compositor\n"); return; }
  {
    corevideo::modules::CompositorRenderPlan empty;
    empty.renderPlanId = "probe";
    const auto frame = probe->render(empty, {});
    for (const auto& warning : frame.warnings)
      if (warning.rfind("Metal compositor unavailable", 0) == 0) {
        std::fprintf(stderr, "[metal-test] unavailable: %s\n", warning.c_str());
        return;
      }
  }
  std::string error;
  const auto glass = corevideo::graphics::GraphicsTemplate::load(backdrop_fixture::glassTemplate(true), error);
  ASSERT_TRUE(glass) << error;
  const auto plain = corevideo::graphics::GraphicsTemplate::load(backdrop_fixture::glassTemplate(false), error);
  ASSERT_TRUE(plain) << error;
  const int width = 1280, height = 720;
  const std::vector<corevideo::modules::VideoFrame> frames{backdrop_fixture::checkerFrame(width, height)};
  const auto renderReady = [&](const corevideo::modules::CompositorRenderPlan& plan) {
    auto compositor = corevideo::modules::createMetalCompositor();
    if (!compositor) throw std::runtime_error("no compositor");
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
      auto frame = compositor->render(plan, frames);
      if (std::find(frame.warnings.begin(), frame.warnings.end(), "graphics-preparing") == frame.warnings.end())
        return compositor->render(plan, frames);
      if (std::chrono::steady_clock::now() >= limit) throw std::runtime_error("graphics preparation timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  };
  const auto blurred = renderReady(backdrop_fixture::glassPlan(width, height, glass));
  const auto sharp = renderReady(backdrop_fixture::glassPlan(width, height, plain));
  EXPECT_TRUE(std::find(blurred.warnings.begin(), blurred.warnings.end(), "graphics-backdrop-unavailable") ==
              blurred.warnings.end());
  const auto inside = [](const auto& frame) { return backdrop_fixture::edgeEnergy(frame.preview, .32f, .32f, .36f, .36f); };
  const auto outside = [](const auto& frame) { return backdrop_fixture::edgeEnergy(frame.preview, .0f, .0f, .2f, .2f); };
  std::printf("[backdrop-e2e] metal inside sharp=%llu glass=%llu; outside sharp=%llu glass=%llu\n",
              (unsigned long long)inside(sharp), (unsigned long long)inside(blurred),
              (unsigned long long)outside(sharp), (unsigned long long)outside(blurred));
  EXPECT_GT(inside(sharp), 0u);
  EXPECT_LT(inside(blurred) * 4, inside(sharp));
  EXPECT_EQ(outside(sharp), outside(blurred));
}

// ---------------------------------------------------------------------------
// #1420 focus pull (compositor/FocusBlur.h): one run's own atlas slice blurred
// on Metal, all four premultiplied channels, judged against the same
// focusBlurReference as D3D11FocusBlur (D3D11BackdropBlurTest.cpp).

namespace graphics = corevideo::graphics;

bool metalCompositorAvailable() {
  auto probe = corevideo::modules::createMetalCompositor();
  if (!probe) { std::fprintf(stderr, "[metal-test] unavailable: no compositor\n"); return false; }
  corevideo::modules::CompositorRenderPlan empty;
  empty.renderPlanId = "probe";
  const auto frame = probe->render(empty, {});
  for (const auto& warning : frame.warnings)
    if (warning.rfind("Metal compositor unavailable", 0) == 0) {
      std::fprintf(stderr, "[metal-test] unavailable: %s\n", warning.c_str());
      return false;
    }
  return true;
}

bool hasWarning(const corevideo::modules::ProgramFrame& frame, const std::string& warning) {
  return std::find(frame.warnings.begin(), frame.warnings.end(), warning) != frame.warnings.end();
}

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

// The D3D11 test's atlas: three slices stacked with the 2 px gutter. Run 1 is
// anti-aliased, premultiplied "text" on transparent; runs 0 and 2 and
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

id<MTLTexture> atlasTexture(id<MTLDevice> device, const Atlas& atlas) {
  MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:NSUInteger(atlas.width)
                                                                                 height:NSUInteger(atlas.height)
                                                                              mipmapped:NO];
  desc.usage = MTLTextureUsageShaderRead;
  desc.storageMode = MTLStorageModeShared;
  id<MTLTexture> texture = [device newTextureWithDescriptor:desc];
  [texture replaceRegion:MTLRegionMake2D(0, 0, NSUInteger(atlas.width), NSUInteger(atlas.height))
             mipmapLevel:0
               withBytes:atlas.pixels.data()
             bytesPerRow:NSUInteger(atlas.width) * 4];
  return texture;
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
int maxDifferenceAll(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, double& mean) {
  int maximum = 0;
  uint64_t total = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const int delta = std::abs(int(a[i]) - int(b[i]));
    maximum = std::max(maximum, delta);
    total += uint64_t(delta);
  }
  mean = a.empty() ? 0 : double(total) / double(a.size());
  return maximum;
}

bool runFocus(id<MTLDevice> device, MetalBackdropBlur& pass, id<MTLTexture> atlas, id<MTLTexture> target,
              const compositor::FocusBlurDraw& draw) {
  id<MTLCommandQueue> queue = [device newCommandQueue];
  id<MTLCommandBuffer> commandBuffer = [queue commandBuffer];
  if (!pass.applyRun(commandBuffer, atlas, target, draw)) return false;
  [commandBuffer commit];
  [commandBuffer waitUntilCompleted];
  return commandBuffer.status == MTLCommandBufferStatusCompleted;
}

TEST(MetalFocusBlur, RunPassMatchesTheCpuReference) {
  METAL_DEVICE_OR_SKIP(device);
  const auto atlas = textAtlas(640, 100);
  struct Case { int width, height; graphics::GraphicsBox box; float opacity; };
  // 1080p, scaled up 1.41x; and an odd target whose run hangs off the bottom.
  const Case cases[] = {{1920, 1080, {101.3, 803.7, 905.5, 141.2}, 1.f}, {1366, 769, {37.6, 700.4, 577.9, 90.3}, .85f}};
  id<MTLTexture> atlasTex = atlasTexture(device, atlas);
  ASSERT_TRUE(atlasTex != nil);
  for (const auto& c : cases) {
    for (const double blurPx : {12., 8., 2.}) {
      const auto label = std::to_string(c.width) + "x" + std::to_string(c.height) + " blurPx " + std::to_string(blurPx);
      const auto before = backdrop_fixture::checkerBgra(c.width, c.height);
      auto expected = before;
      id<MTLTexture> target = makeTarget(device, c.width, c.height, before);
      ASSERT_TRUE(target != nil);
      MetalBackdropBlur pass;
      std::string error;
      ASSERT_TRUE(pass.initialize(device, error)) << error;
      ASSERT_TRUE(pass.reserve(device, c.width, c.height));
      const auto draw = focusDraw(atlas, 1, c.box, blurPx, c.width, c.height, c.opacity);
      ASSERT_TRUE(runFocus(device, pass, atlasTex, target, draw)) << label;
      compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, expected, c.width, c.height, draw);
      const auto actual = readTarget(target);
      double mean = 0;
      const int maximum = maxDifferenceAll(actual, expected, mean);
      std::printf("[focus-parity] metal %dx%d blurPx %.0f (d=%d r=%d) vs reference: max=%d mean=%.4f\n", c.width,
                  c.height, blurPx, draw.kernel.downsample, draw.kernel.radius, maximum, mean);
      EXPECT_LE(maximum, compositor::kBackdropReferenceTolerance) << label;
      EXPECT_NE(actual, before) << label << ": the pass drew nothing";
      EXPECT_NE(expected, before) << label << ": the reference drew nothing";
    }
  }
}

// The sharp run draw exactly as MetalCompositor::drawOverlayRuns issues it:
// the compositor library's compositorVertex + compositorOverlay with the
// premultiplied blend (makePipeline), the viewport on the destination, the
// scissor rounded out as setScissorFromRect does, the linear clamp sampler.
bool drawSharpRun(id<MTLDevice> device, id<MTLTexture> target, id<MTLTexture> atlasTex, const Atlas& a, size_t run,
                  const graphics::GraphicsBox& box, const compositor::LayerRect& scissor, float opacity,
                  const float edge[4], std::string& error) {
  bool effects = false;
  id<MTLLibrary> library =
      compileMetalCompositorLibrary(device, corevideo::modules::kMetalCompositorShaderSource, effects, error);
  if (!library) return false;
  MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
  desc.vertexFunction = [library newFunctionWithName:@"compositorVertex"];
  desc.fragmentFunction = [library newFunctionWithName:@"compositorOverlay"];
  auto* color = desc.colorAttachments[0];
  color.pixelFormat = MTLPixelFormatBGRA8Unorm;
  color.blendingEnabled = YES;
  color.sourceRGBBlendFactor = MTLBlendFactorOne;
  color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  color.sourceAlphaBlendFactor = MTLBlendFactorOne;
  color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  NSError* nsError = nil;
  id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&nsError];
  if (!pipeline) { error = nsError ? nsError.localizedDescription.UTF8String : "overlay pipeline failed"; return false; }
  MTLSamplerDescriptor* samplerDesc = [[MTLSamplerDescriptor alloc] init];
  samplerDesc.minFilter = MTLSamplerMinMagFilterLinear;
  samplerDesc.magFilter = MTLSamplerMinMagFilterLinear;
  samplerDesc.sAddressMode = MTLSamplerAddressModeClampToEdge;
  samplerDesc.tAddressMode = MTLSamplerAddressModeClampToEdge;
  id<MTLSamplerState> sampler = [device newSamplerStateWithDescriptor:samplerDesc];
  corevideo::modules::LayerShaderConstants constants{};
  const auto& slice = a.slices[run];
  constants.color[0] = constants.color[1] = constants.color[2] = 1.f;
  constants.color[3] = opacity;
  constants.uvScale[0] = float(slice.width) / a.width; constants.uvScale[1] = float(slice.height) / a.height;
  constants.uvOffset[0] = float(slice.x) / a.width; constants.uvOffset[1] = float(slice.y) / a.height;
  std::memcpy(constants.revealEdge, edge, sizeof(constants.revealEdge));
  const int w = int(target.width), h = int(target.height);
  const long left = std::clamp<long>(long(std::floor(scissor.x * float(w))), 0, w);
  const long top = std::clamp<long>(long(std::floor(scissor.y * float(h))), 0, h);
  const long right = std::clamp<long>(long(std::ceil((scissor.x + scissor.width) * float(w))), 0, w);
  const long bottom = std::clamp<long>(long(std::ceil((scissor.y + scissor.height) * float(h))), 0, h);
  id<MTLCommandQueue> queue = [device newCommandQueue];
  id<MTLCommandBuffer> commandBuffer = [queue commandBuffer];
  MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = target;
  pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> encoder = [commandBuffer renderCommandEncoderWithDescriptor:pass];
  MTLViewport viewport{box.x, box.y, box.width, box.height, 0.0, 1.0};
  [encoder setViewport:viewport];
  MTLScissorRect rect{NSUInteger(left), NSUInteger(top), NSUInteger(std::max(0L, right - left)),
                      NSUInteger(std::max(0L, bottom - top))};
  [encoder setScissorRect:rect];
  [encoder setRenderPipelineState:pipeline];
  [encoder setFragmentBytes:&constants length:sizeof(constants) atIndex:0];
  [encoder setFragmentTexture:atlasTex atIndex:0];
  [encoder setFragmentSamplerState:sampler atIndex:0];
  [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [encoder endEncoding];
  [commandBuffer commit];
  [commandBuffer waitUntilCompleted];
  return commandBuffer.status == MTLCommandBufferStatusCompleted;
}

// Carry T7-c1: the focus composite covers exactly the pixels Metal's own sharp
// run draw covers, with the same reveal-edge feather and opacity. An all-white
// atlas blurs to white, so the two must agree to the reference tolerance on
// every pixel, alpha included, over a transparent target (the key pass's
// case). D3D11 truncates a fractional right/bottom edge (its implicit viewport
// scissor, clipToD3D11ViewportScissor); Metal's sharp draw is measured here
// rather than assumed, and the expectations below pin what it does.
struct MaskCase {
  const char* name;
  graphics::GraphicsBox box;
  compositor::LayerRect mask;
};

void focusMatchesTheSharpDraw(id<MTLDevice> device, const MaskCase& c, const float edge[4], std::vector<uint8_t>& focusOut,
                              std::vector<uint8_t>& sharpOut, compositor::FocusBlurDraw& drawOut) {
  const int width = 640, height = 360;
  auto atlas = textAtlas(320, 80);
  atlas.fill(0, 0, atlas.width, atlas.height, 255, 255, 255, 255);
  const float opacity = .8f;
  const std::vector<uint8_t> clear(size_t(width) * height * 4, 0);
  id<MTLTexture> atlasTex = atlasTexture(device, atlas);
  ASSERT_TRUE(atlasTex != nil);

  id<MTLTexture> focusTarget = makeTarget(device, width, height, clear);
  MetalBackdropBlur pass;
  std::string error;
  ASSERT_TRUE(pass.initialize(device, error)) << error;
  ASSERT_TRUE(pass.reserve(device, width, height));
  const auto draw = focusDraw(atlas, 1, c.box, 8, width, height, opacity, c.mask, edge);
  ASSERT_TRUE(runFocus(device, pass, atlasTex, focusTarget, draw)) << c.name;
  const auto focus = readTarget(focusTarget);

  id<MTLTexture> sharpTarget = makeTarget(device, width, height, clear);
  ASSERT_TRUE(drawSharpRun(device, sharpTarget, atlasTex, atlas, 1, c.box, c.mask, opacity, edge, error)) << error;
  const auto sharp = readTarget(sharpTarget);

  auto expected = clear;
  compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, expected, width, height, draw);

  double meanSharp = 0, meanReference = 0;
  const int vsSharp = maxDifferenceAll(focus, sharp, meanSharp);
  const int vsReference = maxDifferenceAll(focus, expected, meanReference);
  std::printf("[focus-mask] metal %s: focus vs sharp run draw max=%d mean=%.4f; vs reference max=%d mean=%.4f\n", c.name,
              vsSharp, meanSharp, vsReference, meanReference);
  EXPECT_LE(vsSharp, compositor::kBackdropReferenceTolerance) << c.name;
  EXPECT_LE(vsReference, compositor::kBackdropReferenceTolerance) << c.name;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      if (x < draw.bounds.x0 || x >= draw.bounds.x1 || y < draw.bounds.y0 || y >= draw.bounds.y1)
        ASSERT_EQ(0, focus[(size_t(y) * width + x) * 4 + 3]) << c.name << ": drawn outside the bounds at " << x << "," << y;
  focusOut = focus;
  sharpOut = sharp;
  drawOut = draw;
}

TEST(MetalFocusBlur, FocusPassHonoursTheMaskAndRevealEdge) {
  METAL_DEVICE_OR_SKIP(device);
  const int width = 640, height = 360;
  // Feather: full coverage to x 400, none from x 460 (normal +x, lead 460, width 60).
  const float edge[4]{1.f, 0.f, 460.f, 1.f / 60.f};
  // A: box edges at 100.6 / 80.6 exclude column 100 / row 80 (centres 100.5,
  // 80.5); the mask cuts the right at 420.2 (rounded out: column 420 drawn,
  // 421 not); the box's bottom is at 230.8.
  const MaskCase cut{"mask+feather", {100.6, 80.6, 400.4, 150.2},
                     {90.f / width, 70.f / height, (420.2f - 90.f) / width, (300.f - 70.f) / height}};
  // B: box edges at 100.3 / 80.3 include column 100 / row 80; the right edge
  // is at 500.8 and the bottom at 230.8.
  const MaskCase open{"open", {100.3, 80.3, 400.5, 150.5}, {0.f, 0.f, 1.f, 1.f}};
  const auto alpha = [&](const std::vector<uint8_t>& p, int x, int y) { return int(p[(size_t(y) * width + x) * 4 + 3]); };
  std::vector<uint8_t> focus, sharp;
  compositor::FocusBlurDraw draw;
  focusMatchesTheSharpDraw(device, cut, edge, focus, sharp, draw);
  if (focus.empty()) return;  // the helper already failed
  std::printf("[focus-mask] metal sharp-draw coverage: row 230 (centre inside the 230.8 bottom) alpha=%d\n",
              alpha(sharp, 200, 230));
  EXPECT_EQ(100, draw.bounds.x0);
  EXPECT_EQ(80, draw.bounds.y0);
  EXPECT_EQ(421, draw.bounds.x1);
  EXPECT_EQ(231, draw.bounds.y1);
  EXPECT_EQ(0, alpha(focus, 100, 150)) << "column 100's centre is left of the destination";
  EXPECT_EQ(204, alpha(focus, 101, 150));
  EXPECT_EQ(0, alpha(focus, 200, 80)) << "row 80's centre is above the destination";
  EXPECT_EQ(204, alpha(focus, 200, 81));
  // Metal's sharp draw follows the pixel-centre rule on the fractional bottom
  // edge too (no D3D11-style truncation), and the focus pass matches it.
  EXPECT_EQ(204, alpha(sharp, 200, 230)) << "Metal's sharp draw covers a centre inside a fractional bottom edge";
  EXPECT_EQ(204, alpha(focus, 200, 230));
  EXPECT_EQ(0, alpha(focus, 200, 231));
  // The feather: full before 400, ramping down, still partly drawn at the mask edge.
  EXPECT_EQ(204, alpha(focus, 390, 150));
  EXPECT_GT(alpha(focus, 405, 150), alpha(focus, 415, 150));
  EXPECT_GT(alpha(focus, 420, 150), 0);
  EXPECT_LT(alpha(focus, 405, 150), 204);
  EXPECT_EQ(0, alpha(focus, 421, 150));

  const float noEdge[4]{};
  focus.clear();
  focusMatchesTheSharpDraw(device, open, noEdge, focus, sharp, draw);
  if (focus.empty()) return;  // the helper already failed
  std::printf("[focus-mask] metal sharp-draw coverage: column 500 (centre inside the 500.8 right) alpha=%d\n",
              alpha(sharp, 500, 150));
  EXPECT_EQ(204, alpha(focus, 100, 150)) << "column 100's centre is inside the destination";
  EXPECT_EQ(204, alpha(focus, 200, 80)) << "row 80's centre is inside the destination";
  EXPECT_EQ(204, alpha(sharp, 500, 150)) << "Metal's sharp draw covers a centre inside a fractional right edge";
  EXPECT_EQ(204, alpha(sharp, 200, 230));
  EXPECT_EQ(204, alpha(focus, 500, 230));
  EXPECT_EQ(0, alpha(focus, 501, 150));
  EXPECT_EQ(0, alpha(focus, 200, 231));
  EXPECT_EQ(501, draw.bounds.x1);
  EXPECT_EQ(231, draw.bounds.y1);
}

// Through the real Metal compositor: the D3D11 test's whole-frame template
// whose name text enters with `move` over 400 ms linear (radius 24 for focus)
// on a solid plate; Program 640x360, template 1920 units wide (drawing px = 3
// target px).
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
  auto compositor = corevideo::modules::createMetalCompositor();
  if (!compositor) throw std::runtime_error("no compositor");
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    auto frame = compositor->render(plan, frames);
    if (!hasWarning(frame, "graphics-preparing")) frame = compositor->render(plan, frames);
    if (!hasWarning(frame, "graphics-preparing")) {
      if (frame.preview.width <= 0 || frame.preview.height <= 0 || frame.preview.bgra.empty())
        throw std::runtime_error("no preview readback");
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

// The text's sharpest horizontal step inside the plate (the D3D11 test's box
// 20,94 - 300,164 of a 320x180 preview, scaled to this preview).
int textStep(const corevideo::modules::ProgramFrame& frame) {
  const auto& p = frame.preview;
  return backdrop_fixture::maxNeighbourStep(p, p.width * 20 / 320, p.height * 94 / 180, p.width * 300 / 320,
                                            p.height * 164 / 180);
}

TEST(MetalFocusBlur, CompositorFocusPullSharpensToTheSharpRaster) {
  if (!metalCompositorAvailable()) return;
  const auto focusSettled = renderFocusFrame("focus", kSettled);
  const auto fadeSettled = renderFocusFrame("fade", kSettled);
  EXPECT_FALSE(hasWarning(focusSettled, "graphics-focus-unavailable"));
  EXPECT_TRUE(focusSettled.preview.bgra == fadeSettled.preview.bgra)
      << "a settled focus run must be the sharp raster, pixel for pixel";
  const auto focusMid = renderFocusFrame("focus", kMidIn);
  const auto fadeMid = renderFocusFrame("fade", kMidIn);
  EXPECT_FALSE(hasWarning(focusMid, "graphics-focus-unavailable"));
  EXPECT_FALSE(focusMid.preview.bgra == fadeMid.preview.bgra) << "mid-in the run must be blurred";
  std::printf("[focus-e2e] metal preview %dx%d text max step: settled=%d fade mid-in=%d focus mid-in=%d\n",
              focusMid.preview.width, focusMid.preview.height, textStep(focusSettled), textStep(fadeMid),
              textStep(focusMid));
  EXPECT_GT(textStep(fadeMid), 60) << "the sharp half-faded text has hard edges";
  EXPECT_LT(textStep(focusMid) * 2, textStep(fadeMid)) << "focus mid-in is softer than the same fade";
}

TEST(MetalFocusBlur, UnavailablePassDrawsSharpAndWarns) {
  if (!metalCompositorAvailable()) return;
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
  EXPECT_TRUE(focusMid.preview.bgra == fadeMid.preview.bgra) << "the run must draw sharp";
}

}  // namespace

#endif
