// Task 9b (F1a): the Metal source upload ring. Linear buffer-backed source
// textures (memcpy uploads) must sample exactly like the tiled textures they
// replace, and a ring slot is never written while a command buffer that
// sampled it is still pending on the GPU.

#if COREVIDEO_WITH_METAL

#include <gtest/gtest.h>

#include <IOSurface/IOSurface.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "compositor/CompositorShaderParams.h"
#include "MetalMonitorTestSupport.h"
#include "modules/Interfaces.h"

namespace {

using namespace corevideo::modules;
namespace cc = corevideo::compositor;

std::unique_ptr<ICompositor> makeCompositor(std::string& skipReason) {
  auto compositor = createMetalCompositor();
  if (!compositor) {
    skipReason = "createMetalCompositor returned null";
    return nullptr;
  }
  CompositorRenderPlan probe;
  probe.renderPlanId = "metal-probe";
  const auto frame = compositor->render(probe, {});
  for (const auto& warning : frame.warnings) {
    if (warning.rfind("Metal compositor unavailable", 0) == 0) {
      skipReason = warning;
      return nullptr;
    }
  }
  return compositor;
}

#define MAKE_OR_SKIP(var)                                                      \
  std::string skip_##var;                                                      \
  auto var = makeCompositor(skip_##var);                                       \
  if (!var) {                                                                  \
    std::fprintf(stderr, "[metal-test] unavailable: %s\n", skip_##var.c_str()); \
    ASSERT_TRUE(skip_##var.find("no Metal device") != std::string::npos);      \
    return;                                                                    \
  }

// Restores the global tiled-upload switch however a test exits.
struct TiledUploads {
  explicit TiledUploads(bool tiled) { cc::setMetalTiledSourceUploadsForTest(tiled); }
  ~TiledUploads() { cc::setMetalTiledSourceUploadsForTest(false); }
};

CompositorRenderPlanLayer layerFor(const std::string& id, float x, float y, float w, float h) {
  CompositorRenderPlanLayer layer;
  layer.layerId = "layer:" + id;
  layer.kind = "participant-video";
  layer.participantId = id;
  layer.sourceId = "zoom:" + id;
  layer.rect = {x, y, w, h};
  return layer;
}

uint32_t lcg(uint32_t& state) {
  state = state * 1664525u + 1013904223u;
  return state >> 8;
}

VideoFrame noiseI420(const std::string& id, int width, int height, uint32_t seed, int64_t frameId) {
  VideoFrame frame;
  frame.participantId = id;
  frame.width = width;
  frame.height = height;
  frame.frameId = frameId;
  const size_t yLen = static_cast<size_t>(width) * height;
  const size_t cLen = static_cast<size_t>(width / 2) * (height / 2);
  auto planes = std::make_shared<std::vector<uint8_t>>(yLen + 2 * cLen);
  for (auto& byte : *planes) byte = static_cast<uint8_t>(lcg(seed));
  frame.i420 = std::move(planes);
  frame.i420Width = width;
  frame.i420Height = height;
  frame.i420FullRange = true;
  return frame;
}

// BGRA with a padded row pitch, so the linear path's per-row copy is exercised.
VideoFrame noiseBgra(const std::string& id, int width, int height, int padBytes, uint32_t seed, int64_t frameId) {
  VideoFrame frame;
  frame.participantId = id;
  frame.width = width;
  frame.height = height;
  frame.frameId = frameId;
  const int stride = width * 4 + padBytes;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(stride) * height);
  for (auto& byte : *pixels) byte = static_cast<uint8_t>(lcg(seed));
  for (int row = 0; row < height; ++row)
    for (int x = 0; x < width; ++x) (*pixels)[static_cast<size_t>(row) * stride + x * 4 + 3] = 0xff;
  frame.pixels = std::move(pixels);
  frame.pixelWidth = width;
  frame.pixelHeight = height;
  frame.pixelStride = stride;
  return frame;
}

// Top half one colour, bottom half another (a tear shows as a mismatched half).
VideoFrame splitBgra(const std::string& id, int width, int height, std::array<uint8_t, 3> top,
                     std::array<uint8_t, 3> bottom, int64_t frameId) {
  VideoFrame frame;
  frame.participantId = id;
  frame.width = width;
  frame.height = height;
  frame.frameId = frameId;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
  for (int row = 0; row < height; ++row) {
    const auto& c = row < height / 2 ? top : bottom;
    for (int x = 0; x < width; ++x) {
      uint8_t* p = pixels->data() + (static_cast<size_t>(row) * width + x) * 4;
      p[0] = c[0];
      p[1] = c[1];
      p[2] = c[2];
      p[3] = 0xff;
    }
  }
  frame.pixels = std::move(pixels);
  frame.pixelWidth = width;
  frame.pixelHeight = height;
  frame.pixelStride = width * 4;
  return frame;
}

VideoFrame splitI420(const std::string& id, int width, int height, uint8_t yTop, uint8_t yBottom, int64_t frameId) {
  VideoFrame frame;
  frame.participantId = id;
  frame.width = width;
  frame.height = height;
  frame.frameId = frameId;
  const size_t yLen = static_cast<size_t>(width) * height;
  auto planes = std::make_shared<std::vector<uint8_t>>(yLen + yLen / 2, 128);
  for (int row = 0; row < height; ++row)
    std::memset(planes->data() + static_cast<size_t>(row) * width, row < height / 2 ? yTop : yBottom,
                static_cast<size_t>(width));
  frame.i420 = std::move(planes);
  frame.i420Width = width;
  frame.i420Height = height;
  frame.i420FullRange = true;
  return frame;
}

std::vector<uint8_t> readSurface(uint32_t iosurfaceId) {
  std::vector<uint8_t> out;
  IOSurfaceRef surface = IOSurfaceLookup(iosurfaceId);
  if (!surface) return out;
  IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
  const size_t width = IOSurfaceGetWidth(surface);
  const size_t height = IOSurfaceGetHeight(surface);
  const size_t stride = IOSurfaceGetBytesPerRow(surface);
  const auto* base = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(surface));
  out.resize(width * height * 4);
  for (size_t row = 0; row < height; ++row) std::memcpy(out.data() + row * width * 4, base + row * stride, width * 4);
  IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
  CFRelease(surface);
  return out;
}

std::array<int, 3> surfaceRgb(uint32_t iosurfaceId, float fx, float fy) {
  IOSurfaceRef surface = IOSurfaceLookup(iosurfaceId);
  if (!surface) return {-1, -1, -1};
  IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
  const int width = static_cast<int>(IOSurfaceGetWidth(surface));
  const int height = static_cast<int>(IOSurfaceGetHeight(surface));
  const auto* base = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(surface));
  const int x = std::min(width - 1, static_cast<int>(fx * width));
  const int y = std::min(height - 1, static_cast<int>(fy * height));
  const uint8_t* p = base + static_cast<size_t>(y) * IOSurfaceGetBytesPerRow(surface) + static_cast<size_t>(x) * 4;
  const std::array<int, 3> rgb{p[2], p[1], p[0]};
  IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
  CFRelease(surface);
  return rgb;
}

int expectedGrayForY(uint8_t y) {
  VideoFrame probe = splitI420("probe", 2, 2, y, y, 1);
  const auto params = yuvShaderParamsForFrame(&probe);
  const float v = std::min(1.f, std::max(0.f, (y / 255.f - params.yOffset) * params.yScale));
  return static_cast<int>(std::lround(v * 255.f));
}

struct PassSurfaces {
  std::vector<uint8_t> program, multiview, preview;
};

PassSurfaces renderScene(ICompositor& compositor) {
  // Downscaled 1080p I420, an upscaled I420 whose pitches need padding (334 / 167), and a
  // padded-pitch odd BGRA: every filter direction and both copy paths.
  CompositorRenderPlan plan;
  plan.renderPlanId = "plan-ring-identity";
  plan.width = 1280;
  plan.height = 720;
  plan.layers.push_back(layerFor("hd", 0.0f, 0.0f, 0.6f, 0.6f));
  plan.layers.push_back(layerFor("odd", 0.6f, 0.0f, 0.4f, 0.5f));
  plan.layers.push_back(layerFor("bgra", 0.1f, 0.6f, 0.7f, 0.4f));
  const std::vector<VideoFrame> frames{noiseI420("hd", 1920, 1080, 11, 1), noiseI420("odd", 334, 186, 22, 1),
                                       noiseBgra("bgra", 301, 171, 12, 33, 1)};
  PassSurfaces out;
  const auto program = compositor.render(plan, frames);  // full tick: waits
  out.program = readSurface(program.sharedTexture.iosurfaceId);
  CompositorRenderPlan grid = plan;
  grid.renderPlanId = "plan-ring-identity-mv";
  grid.width = 1920;
  grid.height = 1080;
  grid.layers[0].rect = {0.0f, 0.0f, 0.25f, 0.25f};
  grid.layers[1].rect = {0.25f, 0.0f, 0.75f, 0.75f};
  grid.layers[2].rect = {0.0f, 0.5f, 0.2f, 0.2f};
  compositor.renderMultiview(grid, frames);
  compositor.renderPreview(plan, frames);
  out.multiview = readSurface(corevideo::testing::waitForMetalMonitorPublication(compositor, cc::MonitorPass::Multiview, 1).iosurfaceId);
  out.preview = readSurface(corevideo::testing::waitForMetalMonitorPublication(compositor, cc::MonitorPass::Preview, 1).iosurfaceId);
  return out;
}

TEST(MetalSourceRing, LinearUploadsSampleByteIdenticallyToTiledTextures) {
  PassSurfaces tiled;
  {
    TiledUploads force(true);
    MAKE_OR_SKIP(compositor);
    tiled = renderScene(*compositor);
    const auto diag = cc::metalSourceRingForTest(*compositor, "hd");
    ASSERT_TRUE(diag.found);
    EXPECT_FALSE(diag.linear) << "the forced path must really be the tiled one";
  }
  MAKE_OR_SKIP(compositor);
  const auto linear = renderScene(*compositor);
  for (const char* id : {"hd", "odd", "bgra"}) {
    const auto diag = cc::metalSourceRingForTest(*compositor, id);
    ASSERT_TRUE(diag.found) << id;
    EXPECT_TRUE(diag.linear) << id;
  }
  ASSERT_FALSE(tiled.program.empty());
  ASSERT_EQ(tiled.program.size(), linear.program.size());
  ASSERT_EQ(tiled.multiview.size(), linear.multiview.size());
  ASSERT_EQ(tiled.preview.size(), linear.preview.size());
  EXPECT_TRUE(tiled.program == linear.program) << "program pixels differ";
  EXPECT_TRUE(tiled.multiview == linear.multiview) << "multiview pixels differ";
  EXPECT_TRUE(tiled.preview == linear.preview) << "preview pixels differ";
}

TEST(MetalSourceRing, MonitorsReuseTheProgramUploadAndKeepItUntilGpuCompletion) {
  MAKE_OR_SKIP(compositor);
  CompositorRenderPlan plan;
  plan.renderPlanId = "plan-shared-source-upload";
  plan.width = 320;
  plan.height = 180;
  plan.layers.push_back(layerFor("s", 0.0f, 0.0f, 1.0f, 1.0f));
  const auto first = splitI420("s", 64, 36, 64, 64, 1);
  const auto program = compositor->render(plan, {first}).sharedTexture;
  ASSERT_NE(program.iosurfaceId, 0u);
  const auto firstPixels = surfaceRgb(program.iosurfaceId, 0.5f, 0.5f);

  auto releasePreview = cc::stallMetalMonitorQueueForTest(*compositor, cc::MonitorPass::Preview);
  ASSERT_TRUE(static_cast<bool>(releasePreview));
  struct ReleaseOnExit {
    std::function<void()>& release;
    ~ReleaseOnExit() { if (release) release(); }
  } releaseOnExit{releasePreview};
  compositor->renderPreview(plan, {first});
  compositor->renderMultiview(plan, {first});
  compositor->renderSourceSheet(plan, {first});
  for (const auto pass : {cc::MonitorPass::Multiview, cc::MonitorPass::Sheet}) {
    const auto published = corevideo::testing::waitForMetalMonitorPublication(*compositor, pass, 1);
    ASSERT_NE(published.iosurfaceId, 0u);
    EXPECT_EQ(surfaceRgb(published.iosurfaceId, 0.5f, 0.5f), firstPixels);
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (cc::metalPreviewSubmissionsForTest(*compositor) < 1 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  ASSERT_EQ(cc::metalPreviewSubmissionsForTest(*compositor), 1u);
  ASSERT_EQ(cc::metalPreviewPublicationsForTest(*compositor), 0u);

  for (int tick = 2; tick <= 6; ++tick) {
    const int width = tick < 5 ? 64 : 128;
    const auto newer = splitI420("s", width, 36, 176, 176, tick);
    const auto live = compositor->render(plan, {newer}).sharedTexture;
    ASSERT_NE(live.iosurfaceId, 0u);
    EXPECT_NE(surfaceRgb(live.iosurfaceId, 0.5f, 0.5f), firstPixels);
  }
  releasePreview();
  releasePreview = {};
  const auto preview = corevideo::testing::waitForMetalMonitorPublication(*compositor, cc::MonitorPass::Preview, 1);
  ASSERT_NE(preview.iosurfaceId, 0u);
  EXPECT_EQ(surfaceRgb(preview.iosurfaceId, 0.5f, 0.5f), firstPixels);
  const auto stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.uploadsByPass[0], 6u);
  EXPECT_EQ(stats.uploadsByPass[1], 0u);
  EXPECT_EQ(stats.uploadsByPass[2], 0u);
  EXPECT_EQ(stats.uploadsByPass[3], 0u);

  // A restarted source may reuse the frame number with different backing.
  const auto restarted = splitI420("s", 128, 36, 64, 64, 6);
  compositor->renderPreview(plan, {restarted});
  const auto replacement = corevideo::testing::waitForMetalMonitorPublication(*compositor, cc::MonitorPass::Preview, 2);
  ASSERT_NE(replacement.iosurfaceId, 0u);
  EXPECT_EQ(surfaceRgb(replacement.iosurfaceId, 0.5f, 0.5f), firstPixels);
  EXPECT_EQ(compositor->sourceTexStats().uploadsByPass[2], 1u);
}

// Content changes every tick; each check reads back the pass that just
// completed. A stale slot shows the previous tick's colour, a torn upload a
// half from another tick. Program light ticks (no GPU wait) run between the
// waited passes, several in a row, so the ring is exercised under load; a
// resolution change and a removed-then-returning source ride along.
TEST(MetalSourceRing, ChangingFramesOverManyTicksAreNeverStaleOrTorn) {
  MAKE_OR_SKIP(compositor);
  CompositorRenderPlan light;
  light.renderPlanId = "plan-ring-light";
  light.width = 640;
  light.height = 360;
  light.skipCpuReadback = true;
  // 16:9 quadrants on every pass, so no letterbox edge sits near a sample.
  light.layers.push_back(layerFor("a", 0.0f, 0.0f, 0.5f, 0.5f));
  light.layers.push_back(layerFor("b", 0.5f, 0.0f, 0.5f, 0.5f));
  CompositorRenderPlan full = light;
  full.renderPlanId = "plan-ring-full";
  full.skipCpuReadback = false;
  CompositorRenderPlan grid = light;
  grid.renderPlanId = "plan-ring-grid";

  auto colourTop = [](int k) { return std::array<uint8_t, 3>{uint8_t(k * 5), uint8_t(255 - k * 3), uint8_t(k * 11)}; };
  auto colourBottom = [](int k) {
    return std::array<uint8_t, 3>{uint8_t(k * 7 + 90), uint8_t(k * 13), uint8_t(200 - k * 2)};
  };
  auto yTop = [](int k) { return uint8_t(32 + (k * 16) % 192); };
  auto yBottom = [](int k) { return uint8_t(32 + (k * 16 + 96) % 192); };

  int checks = 0;
  std::uint64_t multiviewPasses = 0;
  for (int k = 1; k <= 150; ++k) {
    // Source "a" changes resolution half way; "b" leaves for ticks 70-89.
    const int aw = k < 75 ? 64 : 96;
    const int ah = k < 75 ? 36 : 54;
    const bool bPresent = k < 70 || k >= 90;
    std::vector<VideoFrame> frames{splitBgra("a", aw, ah, colourTop(k), colourBottom(k), k)};
    if (bPresent) frames.push_back(splitI420("b", 64, 36, yTop(k), yBottom(k), k));

    // Light Program ticks: 1-3 of them per tick, each with a newer frame id
    // for "a" so it uploads without any wait in between.
    for (int extra = 0; extra < 1 + k % 3; ++extra) {
      auto lightFrames = frames;
      lightFrames[0] = splitBgra("a", aw, ah, colourTop(k + 100 + extra), colourBottom(k + 100 + extra),
                                 1000000 + k * 10 + extra);
      (void)compositor->render(light, lightFrames);
    }

    // Every 4th tick checks Program (a waited full tick), else the multiview.
    uint32_t surface;
    if (k % 4 == 0) {
      surface = compositor->render(full, frames).sharedTexture.iosurfaceId;
    } else {
      compositor->renderMultiview(grid, frames);
      surface = corevideo::testing::waitForMetalMonitorPublication(*compositor, cc::MonitorPass::Multiview,
                                                                 ++multiviewPasses).iosurfaceId;
    }
    ASSERT_NE(surface, 0u);
    const float topY = 0.125f;
    const float bottomY = 0.375f;
    const auto aTop = surfaceRgb(surface, 0.25f, topY);
    const auto aBottom = surfaceRgb(surface, 0.25f, bottomY);
    const auto top = colourTop(k);
    const auto bottom = colourBottom(k);
    for (int c = 0; c < 3; ++c) {
      ASSERT_LE(std::abs(aTop[static_cast<size_t>(c)] - top[static_cast<size_t>(2 - c)]), 2) << "tick " << k << " source a top";
      ASSERT_LE(std::abs(aBottom[static_cast<size_t>(c)] - bottom[static_cast<size_t>(2 - c)]), 2)
          << "tick " << k << " source a bottom";
    }
    if (bPresent) {
      const auto bTop = surfaceRgb(surface, 0.75f, topY);
      const auto bBottom = surfaceRgb(surface, 0.75f, bottomY);
      const int gt = expectedGrayForY(yTop(k));
      const int gb = expectedGrayForY(yBottom(k));
      for (int c = 0; c < 3; ++c) {
        ASSERT_LE(std::abs(bTop[static_cast<size_t>(c)] - gt), 2) << "tick " << k << " source b top";
        ASSERT_LE(std::abs(bBottom[static_cast<size_t>(c)] - gb), 2) << "tick " << k << " source b bottom";
      }
    }
    ++checks;
  }
  EXPECT_EQ(checks, 150);
  const auto a = cc::metalSourceRingForTest(*compositor, "a");
  ASSERT_TRUE(a.found);
  EXPECT_LE(a.slotCount, 3) << "the ring is bounded";
  EXPECT_EQ(a.slotFrameIds.size(), static_cast<size_t>(a.slotCount));
}

// The ownership rule on a real GPU. The queue is held by a command buffer
// waiting on an event, so every pass behind it stays pending. Each new frame
// must go to a slot no pending pass sampled; with all three slots pending the
// upload must WAIT for the GPU rather than write over one.
TEST(MetalSourceRing, ASlotAPendingPassSampledIsNeverOverwritten) {
  MAKE_OR_SKIP(compositor);
  CompositorRenderPlan light;
  light.renderPlanId = "plan-ring-stall";
  light.width = 320;
  light.height = 180;
  light.skipCpuReadback = true;
  light.layers.push_back(layerFor("s", 0.0f, 0.0f, 1.0f, 1.0f));
  CompositorRenderPlan full = light;
  full.skipCpuReadback = false;
  auto frame = [](int k) {
    return splitBgra("s", 64, 36, {uint8_t(k * 40), 10, 20}, {uint8_t(k * 40), 10, 20}, k);
  };

  (void)compositor->render(full, {frame(1)});  // settled: one idle slot
  auto diag = cc::metalSourceRingForTest(*compositor, "s");
  ASSERT_EQ(diag.slotCount, 1);
  ASSERT_EQ(diag.slotPendingReaders[0], 0);

  auto release = cc::stallMetalCompositorQueueForTest(*compositor);
  ASSERT_TRUE(static_cast<bool>(release));
  struct Releaser {
    std::function<void()>& fn;
    ~Releaser() {
      if (fn) fn();
    }
  } releaseOnExit{release};

  (void)compositor->render(light, {frame(2)});  // slot 0 idle: rewritten in place, now pending
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  diag = cc::metalSourceRingForTest(*compositor, "s");
  ASSERT_EQ(diag.slotCount, 1);
  ASSERT_EQ(diag.slotFrameIds[0], 2);
  ASSERT_EQ(diag.slotPendingReaders[0], 1) << "the stalled queue keeps the pass pending";

  (void)compositor->render(light, {frame(3)});
  (void)compositor->render(light, {frame(4)});
  diag = cc::metalSourceRingForTest(*compositor, "s");
  ASSERT_EQ(diag.slotCount, 3) << "pending slots force growth, never a rewrite";
  EXPECT_EQ(diag.slotFrameIds, (std::vector<int64_t>{2, 3, 4}));
  EXPECT_EQ(diag.slotPendingReaders, (std::vector<int>{1, 1, 1}));
  const uint64_t waitsBefore = diag.ringWaits;

  // Ring full of pending slots: the next upload must block until the GPU
  // releases the oldest slot.
  constexpr auto kHold = std::chrono::milliseconds(300);
  std::thread releaser([&] {
    std::this_thread::sleep_for(kHold);
    release();
    release = {};
  });
  const auto start = std::chrono::steady_clock::now();
  (void)compositor->render(light, {frame(5)});
  const auto blocked = std::chrono::steady_clock::now() - start;
  releaser.join();
  EXPECT_GE(blocked, kHold - std::chrono::milliseconds(50)) << "the upload waited for the GPU";
  diag = cc::metalSourceRingForTest(*compositor, "s");
  EXPECT_EQ(diag.ringWaits, waitsBefore + 1);
  EXPECT_EQ(diag.slotCount, 3) << "no growth past the cap";
  EXPECT_EQ(diag.slotFrameIds, (std::vector<int64_t>{5, 3, 4})) << "the oldest slot took frame 5";

  const auto out = compositor->render(full, {frame(5)});
  const auto rgb = surfaceRgb(out.sharedTexture.iosurfaceId, 0.5f, 0.5f);
  EXPECT_EQ(rgb, (std::array<int, 3>{20, 10, 200}));
}

TEST(MetalSourceRing, AResolutionChangeOrRemovalReleasesTheRing) {
  MAKE_OR_SKIP(compositor);
  CompositorRenderPlan plan;
  plan.renderPlanId = "plan-ring-release";
  plan.width = 320;
  plan.height = 180;
  plan.layers.push_back(layerFor("r", 0.0f, 0.0f, 1.0f, 1.0f));
  (void)compositor->render(plan, {splitBgra("r", 64, 36, {1, 2, 3}, {1, 2, 3}, 1)});
  (void)compositor->render(plan, {splitBgra("r", 128, 72, {1, 2, 3}, {1, 2, 3}, 2)});
  auto diag = cc::metalSourceRingForTest(*compositor, "r");
  ASSERT_TRUE(diag.found);
  EXPECT_EQ(diag.slotCount, 1);
  EXPECT_EQ(diag.slotFrameIds[0], 2);

  CompositorRenderPlan empty;
  empty.renderPlanId = "plan-ring-empty";
  empty.width = 320;
  empty.height = 180;
  empty.skipCpuReadback = true;
  for (int i = 0; i < 302; ++i) (void)compositor->render(empty, {});
  diag = cc::metalSourceRingForTest(*compositor, "r");
  EXPECT_FALSE(diag.found) << "an unsampled source is evicted with its ring";
}

}  // namespace

#endif  // COREVIDEO_WITH_METAL
