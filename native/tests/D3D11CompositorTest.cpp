#include "core/ProgramBlackout.h"
#include "graphics/GraphicsResourceBudget.h"
#include "compositor/CompositorLayout.h"
#include "compositor/ColorGradeParams.h"
#include "core/ComApartmentLifetime.h"
#include "core/ZoomBusRoster.h"
#include "modules/Interfaces.h"
#include "graphics/GraphicsInstances.h"
#include "MonitorTestMode.h"
#include "modules/GraphicsKeyPixels.h"
#include "modules/ProgramFramePreview.h"
#if COREVIDEO_WITH_D3D11
#include "modules/D3DGraphicsKeyTap.h"
// D3DGraphicsKeyTap.h pulls in <Windows.h>, whose rpcndr.h defines `small` as `char`;
// tests below use `small` as a variable name.
#ifdef small
#undef small
#endif
#endif

#include <chrono>
#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <utility>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <stdexcept>

namespace {
// Readiness is asynchronous; never make the render call block to satisfy a test.
corevideo::modules::ProgramFrame renderPrepared(corevideo::modules::ICompositor& compositor,
    const corevideo::modules::CompositorRenderPlan& plan,
    const std::vector<corevideo::modules::VideoFrame>& sources = {}) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    auto frame = compositor.render(plan, sources);
    if (std::find(frame.warnings.begin(), frame.warnings.end(), "graphics-preparing") == frame.warnings.end()) return frame;
    if (std::chrono::steady_clock::now() >= end) throw std::runtime_error("Native graphics preparation timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

uint32_t previewPixelRgba(const corevideo::modules::ProgramFramePreviewPixels& preview, int x, int y) {
  if (preview.width <= 0 || preview.height <= 0 || preview.bgra.empty()) {
    return 0;
  }
  const int clampedX = std::max(0, std::min(x, preview.width - 1));
  const int clampedY = std::max(0, std::min(y, preview.height - 1));
  const size_t offset = static_cast<size_t>((clampedY * preview.width + clampedX) * 4);
  return (static_cast<uint32_t>(preview.bgra[offset + 3]) << 24) |
         (static_cast<uint32_t>(preview.bgra[offset + 2]) << 16) |
         (static_cast<uint32_t>(preview.bgra[offset + 1]) << 8) |
         static_cast<uint32_t>(preview.bgra[offset + 0]);
}

uint32_t blendRgbaOver(uint32_t source, uint32_t destination, float opacity) {
  const float alpha = static_cast<float>((source >> 24) & 0xff) / 255.f * opacity;
  const float inverseAlpha = 1.f - alpha;
  const auto mix = [alpha, inverseAlpha](uint32_t sourceChannel, uint32_t destinationChannel) {
    return static_cast<uint32_t>(std::lround(static_cast<float>(sourceChannel) * alpha + static_cast<float>(destinationChannel) * inverseAlpha));
  };
  const uint32_t r = mix((source >> 16) & 0xff, (destination >> 16) & 0xff);
  const uint32_t g = mix((source >> 8) & 0xff, (destination >> 8) & 0xff);
  const uint32_t b = mix(source & 0xff, destination & 0xff);
  return 0xff000000u | (r << 16) | (g << 8) | b;
}

corevideo::modules::VideoFrame makeMetadataFrame(const std::string& participantId, int width = 1280, int height = 720) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.timestampMs = 16;
  return frame;
}

corevideo::modules::VideoFrame makeLeftRightBandFrame(
    const std::string& participantId,
    int pixelWidth,
    int pixelHeight,
    int naturalWidth,
    int naturalHeight,
    uint32_t leftRgba,
    uint32_t rightRgba) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = naturalWidth;
  frame.height = naturalHeight;
  frame.naturalWidth = naturalWidth;
  frame.naturalHeight = naturalHeight;
  frame.pixelWidth = pixelWidth;
  frame.pixelHeight = pixelHeight;
  frame.pixelStride = pixelWidth * 4;
  frame.timestampMs = 16;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(pixelWidth) * pixelHeight * 4);
  for (int y = 0; y < pixelHeight; ++y) {
    for (int x = 0; x < pixelWidth; ++x) {
      const uint32_t rgba = x < pixelWidth / 2 ? leftRgba : rightRgba;
      const size_t offset = static_cast<size_t>((y * pixelWidth + x) * 4);
      (*pixels)[offset + 0] = static_cast<uint8_t>(rgba & 0xff);
      (*pixels)[offset + 1] = static_cast<uint8_t>((rgba >> 8) & 0xff);
      (*pixels)[offset + 2] = static_cast<uint8_t>((rgba >> 16) & 0xff);
      (*pixels)[offset + 3] = static_cast<uint8_t>((rgba >> 24) & 0xff);
    }
  }
  frame.pixels = std::move(pixels);
  return frame;
}

corevideo::modules::CompositorRenderPlan overlappingSceneGraphPlan() {
  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "b3-stub-scene";
  renderPlan.sceneId = "scene-graph-rendering";
  renderPlan.width = 640;
  renderPlan.height = 360;
  // C-1 (fix round 1): both "front" and "back" are metadata-only frames (no
  // pixels), so without a health distinction they'd both resolve to the SAME
  // warming slate and these tests could no longer prove z-order / opacity-0
  // transparency. "front" is marked "failed" (-> kFailedSlateRgba) and "back"
  // stays "" (-> kWarmingSlateRgba) so the two placeholders stay visually
  // distinct, restoring the original falsifying power by health rather than
  // by id colour.
  corevideo::modules::CompositorRenderPlanLayer front;
  front.layerId = "front";
  front.kind = "participant-video";
  front.sourceId = "zoom:front";
  front.participantId = "front";
  front.order = 20;
  front.rect = {0.f, 0.f, 1.f, 1.f};
  front.opacity = 1.f;
  front.sourceHealth = "failed";
  renderPlan.layers.push_back(front);
  renderPlan.layers.push_back({
      "back",
      "participant-video",
      "zoom:back",
      "back",
      10,
      {0.f, 0.f, 1.f, 1.f},
      1.f,
  });
  return renderPlan;
}

}  // namespace

TEST(ColorGradeParams, LegacyAxesRemainUnchangedAndUnknownLooksAreNeutral) {
  corevideo::modules::CompositorColorGrade grade{2.f, -3.f, 4.f, 5.f};
  const auto before = corevideo::modules::colorGradeParams(grade);
  EXPECT_NEAR(before.exposure, .2f, .000001f);
  EXPECT_NEAR(before.contrast, -.3f, .000001f);
  EXPECT_NEAR(before.saturation, .4f, .000001f);
  EXPECT_NEAR(before.temperature, .5f, .000001f);
  grade.lut = "unrecognized-legacy-look";
  EXPECT_TRUE(corevideo::modules::colorGradesEqual(grade, {2.f, -3.f, 4.f, 5.f}));
  grade = {};
  EXPECT_TRUE(corevideo::modules::colorGradeIsIdentity(grade));
  for (const auto* look : {"neutral", "warm-film", "cool-broadcast", "punch"}) {
    grade.lut = look;
    EXPECT_FALSE(corevideo::modules::colorGradeIsIdentity(grade)) << look;
    EXPECT_FALSE(corevideo::modules::colorGradesEqual(grade, {})) << look;
  }
}

TEST(CompositorLayout, ComputesStableGridCells) {
  const auto topLeft = corevideo::compositor::gridCell(4, 0);
  const auto bottomRight = corevideo::compositor::gridCell(4, 3);
  EXPECT_TRUE(topLeft.x < bottomRight.x);
  EXPECT_TRUE(topLeft.y < bottomRight.y);
  EXPECT_TRUE(topLeft.width > 0.f);
  EXPECT_TRUE(bottomRight.height > 0.f);
}

TEST(CompositorLayout, ProducesDistinctParticipantColors) {
  const auto left = corevideo::compositor::colorFromParticipantId("participant-a");
  const auto right = corevideo::compositor::colorFromParticipantId("participant-b");
  EXPECT_NE(left, right);
}

#if COREVIDEO_STUB
TEST(StubCompositor, SceneGraphRenderingStaysGreenInCorevideoStub) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);
  EXPECT_EQ(modules.compositor->rendererName(), "software");

  const auto renderPlan = overlappingSceneGraphPlan();
  const auto frame = modules.compositor->render(renderPlan, {makeMetadataFrame("front"), makeMetadataFrame("back")});

  EXPECT_EQ(frame.renderer, "software");
  EXPECT_EQ(frame.renderPlanId, "b3-stub-scene");
  EXPECT_EQ(frame.layerCount, 2);
  EXPECT_FALSE(frame.gpuComposed);
  EXPECT_EQ(frame.health, "live");
  EXPECT_NE(frame.programPixelSignature, 0u);
  EXPECT_EQ(frame.preview.width, 320);
  EXPECT_EQ(frame.preview.height, 180);
  EXPECT_EQ(frame.preview.bgra.size(), static_cast<size_t>(frame.preview.width * frame.preview.height * 4));
  // bus health on air (#535 slice 4a): "front" (order 20, on top of "back")
  // is a placeholder layer (a metadata-only frame, no pixels) marked
  // sourceHealth="failed" by overlappingSceneGraphPlan() specifically so this
  // test can still prove Z-ORDER (front painted last, over back) by health
  // rather than by per-id colour: the centre pixel must be front's FAILED
  // slate, not back's warming slate.
  EXPECT_EQ(previewPixelRgba(frame.preview, frame.preview.width / 2, frame.preview.height / 2), corevideo::compositor::kFailedSlateRgba);
  EXPECT_EQ(frame.sharedTexture.sharedHandleHex, "0xFEEDFACE");
  EXPECT_EQ(corevideo::modules::createD3D11Compositor(), nullptr);
}

TEST(StubCompositor, ProducesDeterministicPreviewAndSignatureForLayerOrder) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  auto firstPlan = overlappingSceneGraphPlan();
  auto secondPlan = firstPlan;
  std::reverse(secondPlan.layers.begin(), secondPlan.layers.end());

  const std::vector<corevideo::modules::VideoFrame> frames = {makeMetadataFrame("front"), makeMetadataFrame("back")};
  const auto first = modules.compositor->render(firstPlan, frames);
  const auto second = modules.compositor->render(secondPlan, frames);

  EXPECT_EQ(first.programPixelSignature, second.programPixelSignature);
  EXPECT_EQ(first.preview.width, second.preview.width);
  EXPECT_EQ(first.preview.height, second.preview.height);
  EXPECT_EQ(first.preview.bgra, second.preview.bgra);
}

TEST(StubCompositor, SourcePanUsesNaturalSourceDimensionsBeforePreviewPixels) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "natural-framing";
  renderPlan.width = 640;
  renderPlan.height = 640;
  corevideo::modules::CompositorRenderPlanLayer camera;
  camera.layerId = "camera";
  camera.kind = "participant-video";
  camera.sourceId = "zoom:camera";
  camera.participantId = "camera";
  camera.borderThickness = 0.f;
  camera.sourceScale = 1.f;
  camera.sourceOffsetX = 1.f;
  renderPlan.layers.push_back(camera);

  const uint32_t leftRed = 0xffff0000u;
  const uint32_t rightBlue = 0xff0000ffu;
  const auto source = makeLeftRightBandFrame("camera", 100, 100, 1600, 900, leftRed, rightBlue);
  const auto frame = modules.compositor->render(renderPlan, {source});

  EXPECT_EQ(previewPixelRgba(frame.preview, frame.preview.width / 4, frame.preview.height / 2), rightBlue);
}

TEST(StubCompositor, MarksWarnedRenderPlansDegraded) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  auto renderPlan = overlappingSceneGraphPlan();
  renderPlan.warnings.push_back("missing overlay asset");

  const auto frame = modules.compositor->render(renderPlan, {makeMetadataFrame("front"), makeMetadataFrame("back")});
  EXPECT_EQ(frame.health, "degraded");
  EXPECT_NE(frame.programPixelSignature, 0u);
}

TEST(StubCompositor, ValidatesInvalidRenderPlansButStillProducesDeterministicFrame) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.width = -1;
  renderPlan.height = 0;
  renderPlan.fps = 0;
  renderPlan.layers.push_back({
      "",
      "unknown-layer-kind",
      "",
      "",
      0,
      {0.f, 0.f, -1.f, 1.f},
      std::numeric_limits<float>::quiet_NaN(),
  });

  const auto first = modules.compositor->render(renderPlan, {});
  const auto second = modules.compositor->render(renderPlan, {});

  EXPECT_EQ(first.renderer, "software");
  EXPECT_EQ(first.health, "degraded");
  EXPECT_EQ(first.width, 1920);
  EXPECT_EQ(first.height, 1080);
  EXPECT_EQ(first.renderPlanId, "invalid-render-plan");
  EXPECT_GE(first.warnings.size(), 5u);
  EXPECT_NE(first.programPixelSignature, 0u);
  EXPECT_NE(first.renderPlanSignature, 0u);
  EXPECT_EQ(first.programPixelSignature, second.programPixelSignature);
  EXPECT_EQ(first.renderPlanSignature, second.renderPlanSignature);
}

TEST(StubCompositor, AppliesSemanticOverlayDepthAndOpacity) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "b3-overlay-depth";
  renderPlan.width = 640;
  renderPlan.height = 360;
  renderPlan.layers.push_back({
      "overlay:lower-third",
      "overlay",
      "",
      "",
      0,
      {0.f, 0.f, 0.f, 0.f},
      0.5f,
  });
  renderPlan.layers.push_back({
      "speaker",
      "participant-video",
      "zoom:speaker",
      "speaker",
      100,
      {0.f, 0.f, 1.f, 1.f},
      1.f,
  });

  const auto frame = modules.compositor->render(renderPlan, {makeMetadataFrame("speaker")});
  const int sampleX = frame.preview.width / 2;
  const int sampleY = static_cast<int>(frame.preview.height * 0.84f);
  // bus health on air (#535 slice 4a): "speaker" is a metadata-only frame
  // (no pixels) with no sourceHealth, so the placeholder underneath the
  // overlay is the warming slate, not a per-id colour.
  const uint32_t participantColor = corevideo::compositor::kWarmingSlateRgba;
  const uint32_t overlayColor = 0xff2a3548u;

  EXPECT_EQ(previewPixelRgba(frame.preview, sampleX, sampleY), blendRgbaOver(overlayColor, participantColor, 0.5f));
}

namespace {

// Counts the distinct RGBA values in a normalized sub-rectangle of the preview.
// A real text/image raster produces many distinct values; a solid fill yields 1.
size_t distinctColorsInRegion(
    const corevideo::modules::ProgramFramePreviewPixels& preview,
    float x,
    float y,
    float w,
    float h) {
  std::set<uint32_t> colors;
  const int left = std::max(0, static_cast<int>(x * preview.width));
  const int top = std::max(0, static_cast<int>(y * preview.height));
  const int right = std::min(preview.width, static_cast<int>((x + w) * preview.width));
  const int bottom = std::min(preview.height, static_cast<int>((y + h) * preview.height));
  for (int py = top; py < bottom; ++py) {
    for (int px = left; px < right; ++px) {
      colors.insert(previewPixelRgba(preview, px, py));
    }
  }
  return colors.size();
}

// Builds a VideoFrame whose top half is `top` and bottom half is `bottom`
// (packed 0xAARRGGBB), so framing crops can be verified by which band survives.
corevideo::modules::VideoFrame makeHalfBandFrame(
    const std::string& participantId,
    int width,
    int height,
    uint32_t topRgba,
    uint32_t bottomRgba) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.pixelWidth = width;
  frame.pixelHeight = height;
  frame.pixelStride = width * 4;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    const uint32_t rgba = y < height / 2 ? topRgba : bottomRgba;
    for (int x = 0; x < width; ++x) {
      const size_t offset = static_cast<size_t>((y * width + x) * 4);
      (*pixels)[offset + 0] = static_cast<uint8_t>(rgba & 0xff);
      (*pixels)[offset + 1] = static_cast<uint8_t>((rgba >> 8) & 0xff);
      (*pixels)[offset + 2] = static_cast<uint8_t>((rgba >> 16) & 0xff);
      (*pixels)[offset + 3] = static_cast<uint8_t>((rgba >> 24) & 0xff);
    }
  }
  frame.pixels = pixels;
  return frame;
}

corevideo::modules::VideoFrame makeVerticalBandFrame(
    const std::string& participantId,
    int width,
    int height,
    uint32_t leftRgba,
    uint32_t rightRgba) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.pixelWidth = width;
  frame.pixelHeight = height;
  frame.pixelStride = width * 4;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const uint32_t rgba = x < width / 2 ? leftRgba : rightRgba;
      const size_t offset = static_cast<size_t>((y * width + x) * 4);
      (*pixels)[offset + 0] = static_cast<uint8_t>(rgba & 0xff);
      (*pixels)[offset + 1] = static_cast<uint8_t>((rgba >> 8) & 0xff);
      (*pixels)[offset + 2] = static_cast<uint8_t>((rgba >> 16) & 0xff);
      (*pixels)[offset + 3] = static_cast<uint8_t>((rgba >> 24) & 0xff);
    }
  }
  frame.pixels = pixels;
  return frame;
}

corevideo::modules::CompositorRenderPlanLayer makeOverlayLayer(
    const std::string& layerId,
    float rx,
    float ry,
    float rw,
    float rh) {
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = layerId;
  layer.kind = "overlay";
  layer.order = 10;
  layer.rect = {rx, ry, rw, rh};
  layer.opacity = 0.95f;
  layer.hasOverlayContent = true;
  return layer;
}

}  // namespace

TEST(StubCompositor, FramingStretchSamplesFullSourceTopAndBottom) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "f3-stretch";
  renderPlan.width = 1280;
  renderPlan.height = 720;
  corevideo::modules::CompositorRenderPlanLayer layer{
      "src", "participant-video", "zoom:src", "src", 0, {0.f, 0.f, 1.f, 1.f}, 1.f};
  layer.fitMode = "stretch";
  layer.borderStyle = "none";
  renderPlan.layers.push_back(layer);

  const uint32_t topColor = 0xffff2020u;
  const uint32_t bottomColor = 0xff2040ffu;
  const auto frame = modules.compositor->render(
      renderPlan, {makeHalfBandFrame("src", 256, 256, topColor, bottomColor)});

  // Stretch maps the whole source to the whole rect: the upper-quarter samples
  // the top band, the lower-quarter samples the bottom band.
  const uint32_t topSample = previewPixelRgba(frame.preview, frame.preview.width / 2, frame.preview.height / 4);
  const uint32_t bottomSample = previewPixelRgba(frame.preview, frame.preview.width / 2, frame.preview.height * 3 / 4);
  EXPECT_EQ(topSample, topColor);
  EXPECT_EQ(bottomSample, bottomColor);
}

TEST(StubCompositor, FramingVerticalPanSelectsSourceBand) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  const uint32_t topColor = 0xffff2020u;
  const uint32_t bottomColor = 0xff2040ffu;

  auto renderWithOffset = [&](float offsetY) {
    corevideo::modules::CompositorRenderPlan renderPlan;
    renderPlan.renderPlanId = "f3-pan";
    renderPlan.width = 1280;
    renderPlan.height = 720;
    corevideo::modules::CompositorRenderPlanLayer layer{
        "src", "participant-video", "zoom:src", "src", 0, {0.f, 0.f, 1.f, 1.f}, 1.f};
    layer.fitMode = "stretch";
    layer.borderStyle = "none";
    layer.sourceScale = 4.f;   // Sample a small window...
    layer.sourceOffsetY = offsetY;  // ...panned to the top (-1) or bottom (+1).
    renderPlan.layers.push_back(layer);
    return modules.compositor->render(
        renderPlan, {makeHalfBandFrame("src", 256, 256, topColor, bottomColor)});
  };

  const auto panUp = renderWithOffset(-1.f);
  const auto panDown = renderWithOffset(1.f);
  const int cx = panUp.preview.width / 2;
  const int cy = panUp.preview.height / 2;
  // Panning fully up samples the top band; fully down samples the bottom band.
  EXPECT_EQ(previewPixelRgba(panUp.preview, cx, cy), topColor);
  EXPECT_EQ(previewPixelRgba(panDown.preview, cx, cy), bottomColor);
}

TEST(StubCompositor, FramingFillHorizontalPanUsesOriginalSourceEdges) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  const uint32_t leftColor = 0xff40d080u;
  const uint32_t rightColor = 0xff8040ffu;

  auto renderWithOffset = [&](float offsetX) {
    corevideo::modules::CompositorRenderPlan renderPlan;
    renderPlan.renderPlanId = "f3-fill-horizontal-pan";
    renderPlan.width = 900;
    renderPlan.height = 900;
    corevideo::modules::CompositorRenderPlanLayer layer{
        "src", "participant-video", "zoom:src", "src", 0, {0.f, 0.f, 1.f, 1.f}, 1.f};
    layer.fitMode = "fill";
    layer.borderStyle = "none";
    layer.sourceScale = 1.f;
    layer.sourceOffsetX = offsetX;
    renderPlan.layers.push_back(layer);
    return modules.compositor->render(
        renderPlan, {makeVerticalBandFrame("src", 1600, 900, leftColor, rightColor)});
  };

  const auto panLeft = renderWithOffset(-1.f);
  const auto panRight = renderWithOffset(1.f);
  const int cx = panLeft.preview.width / 2;
  const int cy = panLeft.preview.height / 2;

  EXPECT_EQ(previewPixelRgba(panLeft.preview, cx, cy), leftColor);
  EXPECT_EQ(previewPixelRgba(panRight.preview, cx, cy), rightColor);
}

TEST(StubCompositor, LowerThirdOverlayRastersRealTextPixels) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "f3-lower-third";
  renderPlan.width = 1280;
  renderPlan.height = 720;
  renderPlan.layers.push_back({
      "speaker",
      "participant-video",
      "zoom:speaker",
      "speaker",
      0,
      {0.f, 0.f, 1.f, 1.f},
      1.f,
  });
  auto overlay = makeOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
  overlay.overlay.title = "ADA OTIENO";
  overlay.overlay.org = "AETHELRED";
  overlay.overlay.keyPhase = "on-air";
  overlay.overlay.keyProgress = 1.f;
  overlay.overlay.brandColor = "#44c1a1";
  renderPlan.layers.push_back(overlay);

  const auto frame = modules.compositor->render(renderPlan, {makeMetadataFrame("speaker")});
  // The overlay band must contain many distinct colors (text glyphs + brand
  // band + accent), proving real raster rather than a single solid rect.
  // The old solid-fill overlay produced exactly one uniform color in the band;
  // a real raster (brand band + accent bar + rastered title/org text) produces
  // several distinct colors, proving non-uniform text pixels.
  const size_t distinct = distinctColorsInRegion(frame.preview, 0.05f, 0.78f, 0.9f, 0.16f);
  EXPECT_TRUE(distinct > 2u) << "distinct overlay colors = " << distinct;
}

TEST(StubCompositor, OverlayTextContentChangesPixels) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  auto buildPlan = [](const std::string& title) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.renderPlanId = "f3-text-vary";
    plan.width = 1280;
    plan.height = 720;
    auto overlay = makeOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
    overlay.overlay.title = title;
    overlay.overlay.keyPhase = "on-air";
    overlay.overlay.keyProgress = 1.f;
    plan.layers.push_back(overlay);
    return plan;
  };

  const auto frameA = modules.compositor->render(buildPlan("AAAA TITLE"), {});
  const auto frameB = modules.compositor->render(buildPlan("OOOO OTHER"), {});
  EXPECT_NE(frameA.preview.bgra, frameB.preview.bgra);
}

TEST(StubCompositor, OverlayKeyPhaseAnimatesOverProgress) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  auto buildPlan = [](float progress) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.renderPlanId = "f3-anim";
    plan.width = 1280;
    plan.height = 720;
    auto overlay = makeOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
    overlay.overlay.title = "ANIMATED TITLE";
    overlay.overlay.keyPhase = "building-in";
    overlay.overlay.keyProgress = progress;
    plan.layers.push_back(overlay);
    return plan;
  };

  // Early in the build-in the overlay is nearly transparent (few non-background
  // colors); fully on-air it is opaque with rastered text. The pixel buffers
  // must therefore differ across animation progress.
  const auto early = modules.compositor->render(buildPlan(0.f), {});
  const auto late = modules.compositor->render(buildPlan(1.f), {});
  EXPECT_NE(early.preview.bgra, late.preview.bgra);
  EXPECT_TRUE(
      distinctColorsInRegion(late.preview, 0.05f, 0.78f, 0.9f, 0.16f) >
      distinctColorsInRegion(early.preview, 0.05f, 0.78f, 0.9f, 0.16f));
}

TEST(StubCompositor, OverlayAppliesBrandColor) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  auto buildPlan = [](const std::string& brandColor) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.renderPlanId = "f3-brand";
    plan.width = 1280;
    plan.height = 720;
    auto overlay = makeOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
    overlay.overlay.title = "BRANDED";
    overlay.overlay.keyPhase = "on-air";
    overlay.overlay.keyProgress = 1.f;
    overlay.overlay.brandColor = brandColor;
    plan.layers.push_back(overlay);
    return plan;
  };

  // Different brand accent colors must change the rendered overlay pixels.
  const auto green = modules.compositor->render(buildPlan("#44c1a1"), {});
  const auto magenta = modules.compositor->render(buildPlan("#ff20a0"), {});
  EXPECT_NE(green.preview.bgra, magenta.preview.bgra);
}

TEST(StubCompositor, CaptionOverlayRastersSpeakerAndBody) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "f3-caption";
  renderPlan.width = 1280;
  renderPlan.height = 720;
  auto caption = makeOverlayLayer("overlay:caption", 0.08f, 0.86f, 0.84f, 0.10f);
  caption.overlay.isCaption = true;
  caption.overlay.speaker = "ADA";
  caption.overlay.text = "TESTING CAPTIONS";
  caption.overlay.keyPhase = "on-air";
  caption.overlay.keyProgress = 1.f;
  renderPlan.layers.push_back(caption);

  const auto frame = modules.compositor->render(renderPlan, {});
  EXPECT_TRUE(distinctColorsInRegion(frame.preview, 0.08f, 0.86f, 0.84f, 0.10f) > 3u);
}

TEST(StubCompositor, TransparentChromaKeyLayerRevealsLowerLayer) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "b3-chroma-depth";
  renderPlan.width = 640;
  renderPlan.height = 360;
  renderPlan.layers.push_back({
      "back",
      "participant-video",
      "zoom:back",
      "back",
      0,
      {0.f, 0.f, 1.f, 1.f},
      1.f,
  });
  // C-1 (fix round 1): "front" is marked sourceHealth="failed" (-> the
  // FAILED slate) while "back" stays "" (-> the WARMING slate). Both are
  // metadata-only frames with no sourceHealth otherwise, so without this
  // distinction a regression that let the opacity-0 chroma layer paint
  // anyway would be INVISIBLE — front and back would resolve to the SAME
  // warming slate and the assertion below would pass either way. With
  // distinct slates, the centre pixel proves specifically that BACK's
  // placeholder survived, not merely "some placeholder" survived.
  corevideo::modules::CompositorRenderPlanLayer chromaFront;
  chromaFront.layerId = "front:chroma-key";
  chromaFront.kind = "chroma-key";
  chromaFront.sourceId = "zoom:front";
  chromaFront.participantId = "front";
  chromaFront.order = 0;
  chromaFront.rect = {0.f, 0.f, 1.f, 1.f};
  chromaFront.opacity = 0.f;
  chromaFront.sourceHealth = "failed";
  renderPlan.layers.push_back(chromaFront);

  const auto frame = modules.compositor->render(renderPlan, {makeMetadataFrame("back"), makeMetadataFrame("front")});
  // The transparent (opacity 0) chroma-key "front" must NOT paint over
  // "back" — the centre pixel must be back's WARMING slate, never front's
  // FAILED slate.
  EXPECT_EQ(previewPixelRgba(frame.preview, frame.preview.width / 2, frame.preview.height / 2), corevideo::compositor::kWarmingSlateRgba);
}
#endif

#if COREVIDEO_WITH_D3D11
TEST(D3D11Compositor, FadeToBlackProducesBlackPixelsAndRestoresHeldVideo) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor);
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 640; plan.height = 360;
  plan.layers.push_back({"camera", "participant-video", "zoom:camera", "camera", 0, {0,0,1,1}, 1});
  auto source = makeLeftRightBandFrame("camera",64,36,64,36,0xffeeeeee,0xffeeeeee);
  source.frameId = 7;
  const auto baseline = compositor->render(plan,{source});
  ASSERT_FALSE(baseline.preview.bgra.empty());
  corevideo::core::ProgramBlackout fade;
  fade.set(true); fade.advance(150);
  auto half = plan; fade.append(half);
  auto middle = compositor->render(half,{source});
  auto pixel = previewPixelRgba(middle.preview,100,80);
  EXPECT_GT(pixel & 255, 30u); EXPECT_LT(pixel & 255, 200u);
  fade.advance(150);
  auto black = plan; fade.append(black);
  auto frame = compositor->render(black,{source});
  ASSERT_FALSE(frame.preview.bgra.empty());
  EXPECT_EQ(previewPixelRgba(frame.preview,100,80),0xff000000u);
  fade.set(false); fade.advance(300);
  auto restored = plan; fade.append(restored);
  EXPECT_EQ(compositor->render(restored,{source}).preview.bgra, baseline.preview.bgra);
}

TEST(D3D11Compositor, FramingChangesHeldSourcePixelsWithoutReplacingTheSource) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor);
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 640; plan.height = 360;
  plan.layers.push_back({"camera", "participant-video", "zoom:camera", "camera",
                         0, {0, 0, 1, 1}, 1});
  auto& layer = plan.layers.front();
  layer.fitMode = "stretch";
  layer.sourceScale = 2.f;
  auto source = makeLeftRightBandFrame("camera", 64, 36, 64, 36,
                                      0xff40d080, 0xff8040ff);
  source.frameId = 7;
  layer.sourceOffsetX = -1.f;
  const auto left = compositor->render(plan, {source});
  layer.sourceOffsetX = 1.f;
  const auto right = compositor->render(plan, {source});
  ASSERT_FALSE(left.preview.bgra.empty());
  ASSERT_FALSE(right.preview.bgra.empty());
  EXPECT_EQ(previewPixelRgba(left.preview, 160, 90), 0xff40d080u);
  EXPECT_EQ(previewPixelRgba(right.preview, 160, 90), 0xff8040ffu);
  EXPECT_NE(left.preview.bgra, right.preview.bgra);
  layer.sourceOffsetX = -1.f;
  EXPECT_EQ(compositor->render(plan, {source}).preview.bgra, left.preview.bgra);
}

TEST(D3D11Compositor, NamedLookChangesHeldSourcePixelsAndCanReturnToNeutral) {
  for (const bool i420 : {false, true}) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor);
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 640; plan.height = 360;
  plan.layers.push_back({"camera", "participant-video", "zoom:camera", "camera",
                         0, {0, 0, 1, 1}, 1});
  plan.layers[0].hasColorGrade = true;
  auto source = makeLeftRightBandFrame("camera", 64, 36, 64, 36,
                                      0xff808080, 0xff808080);
  source.frameId = 7;
  if (i420) {
    source.pixels.reset();
    source.i420Width = 64; source.i420Height = 36;
    source.i420 = std::make_shared<std::vector<uint8_t>>(64 * 36 * 3 / 2, 128);
  }
  const auto neutral = compositor->render(plan, {source});
  ASSERT_FALSE(neutral.preview.bgra.empty());
  plan.layers[0].colorGrade.lut = "warm-film";
  const auto warm = compositor->render(plan, {source});
  const auto warmPixel = previewPixelRgba(warm.preview, 100, 80);
  const auto r = (warmPixel >> 16) & 255, b = warmPixel & 255;
  EXPECT_GT(r, b);
  EXPECT_NE(warm.preview.bgra, neutral.preview.bgra);
  plan.layers[0].colorGrade.lut = "cool-broadcast";
  const auto cool = compositor->render(plan, {source});
  const auto coolPixel = previewPixelRgba(cool.preview, 100, 80);
  EXPECT_LT((coolPixel >> 16) & 255, coolPixel & 255);
  plan.layers[0].colorGrade.lut = "none";
  EXPECT_EQ(compositor->render(plan, {source}).preview.bgra, neutral.preview.bgra);
  }
}

TEST(D3D11Compositor, OverlayFactoriesSurviveRenderWorkerExit) {
  corevideo::core::ComApartmentLifetime com;
  ASSERT_TRUE(com.initialized());
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 320;
  plan.height = 180;
  corevideo::modules::CompositorRenderPlanLayer overlay;
  overlay.layerId = "shutdown-overlay";
  overlay.kind = "overlay";
  overlay.rect = {0.05f, 0.7f, 0.9f, 0.25f};
  overlay.hasOverlayContent = true;
  overlay.overlay.title = "SHUTDOWN TEST";
  overlay.overlay.keyPhase = "on-air";
  overlay.overlay.keyProgress = 1.f;
  plan.layers.push_back(overlay);
  corevideo::modules::ProgramFrame frame;
  std::thread worker([&] { frame = renderPrepared(*compositor, plan, {}); });
  worker.join();
  EXPECT_FALSE(frame.preview.bgra.empty());
  // Same ownership order as JsonRpcServer: worker exits before core modules.
  compositor.reset();
}

TEST(D3D11Compositor, ComposesMultiLayerSceneGraphOnGpu) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "b3-interview";
  renderPlan.sceneId = "interview";
  renderPlan.width = 640;
  renderPlan.height = 360;
  renderPlan.colorGrade = {0.1f, 0.05f, 0.1f, 0.f};

  const auto leftLayout = corevideo::compositor::gridCell(2, 0);
  const auto rightLayout = corevideo::compositor::gridCell(2, 1);
  renderPlan.layers.push_back({
      "route:speaker",
      "participant-video",
      "zoom:101",
      "101",
      0,
      {leftLayout.x, leftLayout.y, leftLayout.width, leftLayout.height},
      1.f,
  });
  renderPlan.layers.push_back({
      "route:guest",
      "participant-video",
      "zoom:202",
      "202",
      1,
      {rightLayout.x, rightLayout.y, rightLayout.width, rightLayout.height},
      1.f,
  });

  const auto frame = compositor->render(renderPlan, {{"101", 1280, 720, 16}, {"202", 1280, 720, 16}});
  EXPECT_EQ(frame.renderer, "d3d11");
  EXPECT_EQ(frame.renderPlanId, "b3-interview");
  EXPECT_EQ(frame.layerCount, 2);
  EXPECT_TRUE(frame.gpuComposed);
  EXPECT_NE(frame.programPixelSignature, 0u);
  EXPECT_EQ(frame.health, "live");
}

// I-1 (fix round 1): a failed-slate layer's source name renders as a SMALL
// LABEL anchored bottom-left of the layer, not the full-canvas lower-third
// band a bare CompositorOverlayContent would produce. This file is compiled
// only under COREVIDEO_WITH_D3D11 (this test suite's own GPU-availability
// gate — there is no additional runtime skip here, matching every other
// D3D11Compositor.* test in this section).
TEST(D3D11Compositor, FailedSlateNameRendersAsASmallBottomLeftLabelNotAFullBand) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "b535-failed-slate-name";
  renderPlan.sceneId = "failed-slate-name";
  renderPlan.width = 640;
  renderPlan.height = 360;
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = "layer-failed";
  layer.kind = "participant-video";
  layer.sourceId = "capture:gone";
  layer.participantId = "capture:gone";
  layer.order = 0;
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.opacity = 1.f;
  layer.sourceHealth = "failed";
  layer.sourceDisplayName = "Camera 1";
  renderPlan.layers.push_back(layer);

  const auto frame = renderPrepared(*compositor, renderPlan, {});
  ASSERT_EQ(frame.preview.width, 320);
  ASSERT_EQ(frame.preview.height, 180);

  // Centre of the layer: the failed slate, unobstructed by the label.
  EXPECT_EQ(previewPixelRgba(frame.preview, frame.preview.width / 2, frame.preview.height / 2),
            corevideo::compositor::kFailedSlateRgba);
  // Far left, mid-height: no full-height lower-third accent bar survives —
  // this point is well outside the small bottom-left label box.
  EXPECT_EQ(previewPixelRgba(frame.preview, static_cast<int>(frame.preview.width * 0.02f),
                              frame.preview.height / 2),
            corevideo::compositor::kFailedSlateRgba);
  // Some pixel inside the bottom-left label box (bottom 8% of the layer,
  // left up to 40% of its width) must differ from the slate — the name text
  // is actually there. Scan a small grid rather than one fixed point so the
  // assertion doesn't depend on landing exactly on a glyph stroke.
  bool foundLabelPixel = false;
  const int labelTop = static_cast<int>(frame.preview.height * 0.94f);
  const int labelBottom = frame.preview.height - 1;
  const int labelLeft = 1;
  const int labelRight = static_cast<int>(frame.preview.width * 0.35f);
  for (int y = labelTop; y <= labelBottom && !foundLabelPixel; ++y) {
    for (int x = labelLeft; x <= labelRight; ++x) {
      if (previewPixelRgba(frame.preview, x, y) != corevideo::compositor::kFailedSlateRgba) {
        foundLabelPixel = true;
        break;
      }
    }
  }
  EXPECT_TRUE(foundLabelPixel) << "expected at least one non-slate pixel (the name text) inside the label box";
}

TEST(D3D11Compositor, FailedCaptureDiscardsHeldPixelsForBothPolicies) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor);
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 640;
  plan.height = 360;
  plan.layers.push_back({"camera", "participant-video", "capture:camera", "capture:camera",
                         0, {0, 0, 1, 1}, 1});
  const auto source = makeLeftRightBandFrame("capture:camera", 64, 64, 64, 64,
                                            0xff00ff00u, 0xff00ff00u);
  const auto live = renderPrepared(*compositor, plan, {source});
  ASSERT_EQ(previewPixelRgba(live.preview, 80, 60), 0xff00ff00u);

  plan.layers.front().sourceHealth = "failed";
  plan.layers.front().sourceDisplayName = "QA camera";
  for (const auto* policy : {"hold", "black"}) {
    plan.layers.front().dropoutPolicy = policy;
    const auto failed = renderPrepared(*compositor, plan, {source});
    EXPECT_EQ(previewPixelRgba(failed.preview, 80, 60), corevideo::compositor::kFailedSlateRgba);
  }
}

namespace {

// GPU-gated mirrors of the stub-section helpers (that section is compiled only
// under COREVIDEO_STUB; the dev build compiles this one instead).
size_t gpuDistinctColorsInRegion(
    const corevideo::modules::ProgramFramePreviewPixels& preview,
    float x,
    float y,
    float w,
    float h) {
  std::set<uint32_t> colors;
  const int left = std::max(0, static_cast<int>(x * preview.width));
  const int top = std::max(0, static_cast<int>(y * preview.height));
  const int right = std::min(preview.width, static_cast<int>((x + w) * preview.width));
  const int bottom = std::min(preview.height, static_cast<int>((y + h) * preview.height));
  for (int py = top; py < bottom; ++py) {
    for (int px = left; px < right; ++px) {
      colors.insert(previewPixelRgba(preview, px, py));
    }
  }
  return colors.size();
}

corevideo::modules::CompositorRenderPlanLayer makeGpuOverlayLayer(
    const std::string& layerId,
    float rx,
    float ry,
    float rw,
    float rh) {
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = layerId;
  layer.kind = "overlay";
  layer.order = 10;
  layer.rect = {rx, ry, rw, rh};
  layer.opacity = 0.95f;
  layer.hasOverlayContent = true;
  return layer;
}

}  // namespace

// The DirectWrite/D2D overlay raster: a lower-third must produce real glyph
// pixels (many distinct colors), not the solid band + accent fallback.
TEST(D3D11Compositor, LowerThirdOverlayRastersDirectWriteTextOnGpu) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "dwrite-lower-third";
  renderPlan.width = 1280;
  renderPlan.height = 720;
  auto overlay = makeGpuOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
  overlay.overlay.title = "ADA OTIENO";
  overlay.overlay.org = "AETHELRED BROADCASTING";
  overlay.overlay.keyPhase = "on-air";
  overlay.overlay.keyProgress = 1.f;
  overlay.overlay.brandColor = "#44c1a1";
  renderPlan.layers.push_back(overlay);

  const auto frame = renderPrepared(*compositor, renderPlan, {});
  EXPECT_TRUE(frame.gpuComposed);
  const size_t distinct = gpuDistinctColorsInRegion(frame.preview, 0.05f, 0.78f, 0.9f, 0.16f);
  EXPECT_TRUE(distinct > 3u) << "distinct overlay colors = " << distinct;
}

// Different overlay text must change the rendered pixels — this fails if the
// raster silently fell back to the (text-blind) band + accent draw, so it is
// the assertion that DirectWrite glyphs actually landed in the frame.
TEST(D3D11Compositor, OverlayTextContentChangesPixelsOnGpu) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  auto buildPlan = [](const std::string& title) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.renderPlanId = "dwrite-text-vary";
    plan.width = 1280;
    plan.height = 720;
    auto overlay = makeGpuOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
    overlay.overlay.title = title;
    overlay.overlay.keyPhase = "on-air";
    overlay.overlay.keyProgress = 1.f;
    plan.layers.push_back(overlay);
    return plan;
  };

  const auto frameA = renderPrepared(*compositor, buildPlan("AAAA TITLE"), {});
  const auto frameB = renderPrepared(*compositor, buildPlan("OOOO OTHER"), {});
  ASSERT_FALSE(frameA.preview.bgra.empty());
  EXPECT_NE(frameA.preview.bgra, frameB.preview.bgra);
}

// A remapped Program monitor must hard-clip its animated key. Without the
// per-layer scissor, a building-out lower third is drawn into the cells below.
TEST(D3D11Compositor, AnimatedOverlayHonorsCompositeClipRect) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  corevideo::modules::CompositorRenderPlan baselinePlan;
  baselinePlan.renderPlanId = "overlay-clip-baseline";
  baselinePlan.width = 640;
  baselinePlan.height = 360;
  const auto baseline = renderPrepared(*compositor, baselinePlan, {});

  auto clippedPlan = baselinePlan;
  clippedPlan.renderPlanId = "overlay-clip-building-out";
  auto overlay = makeGpuOverlayLayer("multiview-pgm:key:lower-third", 0.08f, 0.43f, 0.38f, 0.12f);
  overlay.hasClipRect = true;
  overlay.clipRect = {0.f, 0.f, 0.5f, 0.5f};
  overlay.overlay.title = "CLIPPED EXIT";
  overlay.overlay.keyPhase = "building-out";
  overlay.overlay.keyProgress = 0.5f;
  clippedPlan.layers.push_back(overlay);
  const auto clipped = renderPrepared(*compositor, clippedPlan, {});

  ASSERT_EQ(baseline.preview.width, clipped.preview.width);
  ASSERT_EQ(baseline.preview.height, clipped.preview.height);
  for (int y = clipped.preview.height / 2; y < clipped.preview.height; ++y) {
    for (int x = 0; x < clipped.preview.width / 2; ++x) {
      EXPECT_EQ(previewPixelRgba(clipped.preview, x, y), previewPixelRgba(baseline.preview, x, y));
    }
  }
}

// Captions ride the same raster stage (isCaption selects the speaker/body
// layout and the top accent strip).
TEST(D3D11Compositor, CaptionRastersSpeakerAndBodyOnGpu) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  corevideo::modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = "dwrite-caption";
  renderPlan.width = 1280;
  renderPlan.height = 720;
  auto overlay = makeGpuOverlayLayer("overlay:caption", 0.08f, 0.86f, 0.84f, 0.10f);
  overlay.overlay.isCaption = true;
  overlay.overlay.speaker = "ADA";
  overlay.overlay.text = "THE OVERLAY TEXT NOW RENDERS ON THE GPU.";
  overlay.overlay.keyPhase = "on-air";
  overlay.overlay.keyProgress = 1.f;
  renderPlan.layers.push_back(overlay);

  const auto frame = renderPrepared(*compositor, renderPlan, {});
  EXPECT_TRUE(frame.gpuComposed);
  const size_t distinct = gpuDistinctColorsInRegion(frame.preview, 0.08f, 0.86f, 0.84f, 0.10f);
  EXPECT_TRUE(distinct > 3u) << "distinct caption colors = " << distinct;
}

// The raster cache: rendering the same overlay twice must reuse the texture
// (same pixels out), and a brand-color change must invalidate it.
TEST(D3D11Compositor, OverlayRasterCacheReusesAndInvalidates) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  auto buildPlan = [](const std::string& brandColor) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.renderPlanId = "dwrite-cache";
    plan.width = 1280;
    plan.height = 720;
    auto overlay = makeGpuOverlayLayer("overlay:lt:lower-third", 0.05f, 0.78f, 0.9f, 0.16f);
    overlay.overlay.title = "CACHE CHECK";
    overlay.overlay.keyPhase = "on-air";
    overlay.overlay.keyProgress = 1.f;
    overlay.overlay.brandColor = brandColor;
    plan.layers.push_back(overlay);
    return plan;
  };

  const auto first = renderPrepared(*compositor, buildPlan("#44c1a1"), {});
  const auto second = renderPrepared(*compositor, buildPlan("#44c1a1"), {});
  const auto recolored = renderPrepared(*compositor, buildPlan("#d04040"), {});
  EXPECT_EQ(first.preview.bgra, second.preview.bgra);
  EXPECT_NE(first.preview.bgra, recolored.preview.bgra);
}

TEST(D3D11Compositor, OversizedGraphicsAreRefusedAndValidContentRecovers) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 640; plan.height = 360;
  auto overlay = makeGpuOverlayLayer("bounded-caption", .05f, .78f, .9f, .16f);
  overlay.overlay.title = std::string(65537, 'x');
  plan.layers.push_back(overlay);
  const auto refused = compositor->render(plan, {});
  EXPECT_TRUE(refused.gpuComposed);
  EXPECT_EQ("degraded", refused.health);
  EXPECT_TRUE(std::find(refused.warnings.begin(), refused.warnings.end(), "graphics-preparation-failed") != refused.warnings.end());
  plan.layers[0].overlay.title = "Recovered without restarting";
  const auto recovered = renderPrepared(*compositor, plan);
  EXPECT_TRUE(recovered.gpuComposed);
  EXPECT_TRUE(std::find(recovered.warnings.begin(), recovered.warnings.end(), "graphics-preparation-failed") == recovered.warnings.end());
  EXPECT_GT(gpuDistinctColorsInRegion(recovered.preview, .05f, .78f, .9f, .16f), 3u);
}

TEST(D3D11Compositor, GraphicsCueAndProgramAdoptCompleteNativeRevisionsIndependently) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  using corevideo::rpc::Json;
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "request-" + std::to_string(++sequence);
    payload["clientId"] = "gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "featured";
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  ASSERT_TRUE(command("graphics-instance-create", {{"scope", "global"}, {"templateId", "compact-solid"},
      {"templateVersion", 1}, {"fields", Json::Object{{"name", "First speaker"}, {"title", "Engineer"}}}}));
  ASSERT_TRUE(command("graphics-instance-cue", {{"expectedRevision", 1}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "show"}}));
  const auto render = [&](bool preview = false) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.width = 320; plan.height = 180;
    graphics.append(plan, preview);
    auto frame = compositor->render(plan, {});
    if (!preview) graphics.observe(frame);
    return frame;
  };
  const auto pumpUntil = [&](const auto& ready) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready() && std::chrono::steady_clock::now() < limit) {
      render(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return ready();
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  ASSERT_TRUE(pumpUntil([&] { return row().getNumber("firstDrawSubmittedFrame") > 0; }));
  const auto first = render();
  EXPECT_GT(gpuDistinctColorsInRegion(first.preview, .05f, .80f, .60f, .14f), 3u);
  ASSERT_TRUE(command("graphics-instance-update", {{"expectedRevision", 1}, {"target", "cue"},
      {"fields", Json::Object{{"name", "Second speaker"}, {"title", ""}}}}));
  ASSERT_TRUE(pumpUntil([&] { return row().getString("preparation") == "ready"; }));
  EXPECT_EQ(1., row().getNumber("programRevision"));
  EXPECT_EQ(first.preview.bgra, render().preview.bgra);
  EXPECT_EQ(first.preview.bgra, render(true).preview.bgra);
  ASSERT_TRUE(command("graphics-instance-cue", {{"expectedRevision", 2}}));
  const auto cue = render(true);
  EXPECT_NE(first.preview.bgra, cue.preview.bgra);
  ASSERT_TRUE(command("graphics-instance-update", {{"expectedRevision", 2}, {"target", "program"}}));
  EXPECT_EQ(2., row().getNumber("programRevision"));
  const auto updated = render();
  EXPECT_EQ(cue.preview.bgra, updated.preview.bgra);
  EXPECT_GT(row().getNumber("firstDrawSubmittedFrame"), 0.);
  ASSERT_TRUE(command("graphics-program-clear", {{"channel", "all"}}));
  const auto cleared = render();
  EXPECT_NE(updated.preview.bgra, cleared.preview.bgra);
  EXPECT_EQ("hidden", row().getString("visibility"));
}


namespace {

// Solid-luma I420 frame with neutral chroma (renders as a gray of that luma
// under the full-range conversion, whatever the matrix).
// The local gtest subset has no EXPECT_NEAR — assert |actual-expected| <= tol.
void expectChannelNear(int actual, int expected, int tolerance, const char* what) {
  EXPECT_TRUE(std::abs(actual - expected) <= tolerance)
      << what << " = " << actual << ", expected " << expected << " +/- " << tolerance;
}

corevideo::modules::VideoFrame makeI420SolidFrame(
    const std::string& participantId, int width, int height, uint8_t luma, int64_t frameId) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.timestampMs = 16;
  frame.frameId = frameId;
  const size_t yLength = static_cast<size_t>(width) * static_cast<size_t>(height);
  auto planes = std::make_shared<std::vector<uint8_t>>(yLength + yLength / 2);
  std::fill(planes->begin(), planes->begin() + static_cast<std::ptrdiff_t>(yLength), luma);
  std::fill(planes->begin() + static_cast<std::ptrdiff_t>(yLength), planes->end(), static_cast<uint8_t>(128));
  frame.i420 = std::move(planes);
  frame.i420Width = width;
  frame.i420Height = height;
  return frame;
}

corevideo::modules::CompositorRenderPlan fullRectParticipantPlan(
    const std::string& planId, const std::string& participantId, int width, int height) {
  corevideo::modules::CompositorRenderPlan plan;
  plan.renderPlanId = planId;
  plan.width = width;
  plan.height = height;
  plan.layers.push_back({
      "route:" + participantId,
      "participant-video",
      "zoom:" + participantId,
      participantId,
      0,
      {0.f, 0.f, 1.f, 1.f},
      1.f,
  });
  return plan;
}

}  // namespace

// The per-source texture cache: a source drawn by every pass (program +
// multiview + preview + the participant export inside render()) must cost ONE
// plane upload per new frame, not one per draw — and an unchanged frame must
// cost none at all.
TEST(D3D11Compositor, SourceTextureCacheDedupsUploadsAcrossPasses) {
  corevideo::test::MonitorTestMode mode(false);
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);
  mode.verify(*compositor, "SourceTextureCacheDedupsUploadsAcrossPasses");

  const auto plan = fullRectParticipantPlan("srctex-dedup", "cam", 320, 180);
  const auto frame = makeI420SolidFrame("cam", 320, 180, 128, 1);

  const auto first = compositor->render(plan, {frame});
  auto stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.cachedUploads, 1u);
  EXPECT_EQ(stats.scratchUploads, 0u);

  // Neutral-chroma I420 at luma 128 must come out mid-gray — proves the draw
  // sampled the CACHED planes, not stale or empty textures.
  const uint32_t center = previewPixelRgba(first.preview, first.preview.width / 2, first.preview.height / 2);
  expectChannelNear(static_cast<int>((center >> 16) & 0xff), 128, 12, "center R");
  expectChannelNear(static_cast<int>((center >> 8) & 0xff), 128, 12, "center G");
  expectChannelNear(static_cast<int>(center & 0xff), 128, 12, "center B");

  compositor->renderMultiview(plan, {frame});
  compositor->renderPreview(plan, {frame});
  const auto second = compositor->render(plan, {frame});
  stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.cachedUploads, 1u) << "extra passes of an unchanged frame must not re-upload";
  EXPECT_EQ(first.preview.bgra, second.preview.bgra);

  // The participant export also samples the cache instead of uploading again.
  // #724: that export is created off the render thread, so it joins a frame or
  // two after the source first appears; render the same frame until it has.
  const auto exportDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool exported = !second.participantSharedTextures.empty();
  while (!exported && std::chrono::steady_clock::now() < exportDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    exported = !compositor->render(plan, {frame}).participantSharedTextures.empty();
  }
  ASSERT_TRUE(exported);
  stats = compositor->sourceTexStats();
  EXPECT_GE(stats.cacheHits, 1u);
  EXPECT_EQ(stats.cachedUploads, 1u);

  // New content (new frameId) re-uploads once and changes the pixels.
  const auto brighter = makeI420SolidFrame("cam", 320, 180, 220, 2);
  const auto third = compositor->render(plan, {brighter});
  stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.cachedUploads, 2u);
  EXPECT_NE(second.preview.bgra, third.preview.bgra);
  const uint32_t brightCenter = previewPixelRgba(third.preview, third.preview.width / 2, third.preview.height / 2);
  expectChannelNear(static_cast<int>(brightCenter & 0xff), 220, 12, "bright center B");
}

// Two sources at different resolutions drawn in the same pass must each keep
// their own textures — no per-draw destroy/recreate churn (the old shared
// scratch textures were keyed to the last-drawn dimensions).
TEST(D3D11Compositor, SourceTextureCacheHandlesMixedResolutionsWithoutRecreates) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  auto plan = fullRectParticipantPlan("srctex-mixed", "large", 640, 360);
  plan.layers[0].rect = {0.f, 0.f, 0.5f, 1.f};
  plan.layers.push_back({
      "route:small",
      "participant-video",
      "zoom:small",
      "small",
      1,
      {0.5f, 0.f, 0.5f, 1.f},
      1.f,
  });
  const auto large = makeI420SolidFrame("large", 1280, 720, 200, 7);
  const auto small = makeI420SolidFrame("small", 320, 180, 60, 9);

  compositor->render(plan, {large, small});
  compositor->render(plan, {large, small});
  compositor->render(plan, {large, small});
  const auto stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.textureCreates, 2u) << "one texture set per source, created once";
  EXPECT_EQ(stats.cachedUploads, 2u) << "one upload per source, held frames are free";
}

// #555: content-level coverage of the suspected first-Take resolution ramp.
// This exercises real D3D pixels, not just rect math; it is not a replacement
// for the operator's actual multiview-click -> Take reproduction.
TEST(D3D11Compositor, FreshZoomSourceRemainsFullyFramedAcrossResolutionAndFrameIdRestarts) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::core::SourceBus bus;
  const auto plan = fullRectParticipantPlan("fresh-take", "fresh", 640, 360);
  int iteration = 0;
  for (const auto& size : std::vector<std::pair<int, int>>{{320,180}, {640,360}, {1920,1080}, {256,144}, {1280,720}}) {
    auto frame = makeI420SolidFrame("fresh", size.first, size.second, 60, 1);
    auto planes = std::make_shared<std::vector<uint8_t>>(*frame.i420);
    for (int y = 0; y < size.second; ++y) {
      std::fill(planes->begin() + y * size.first + size.first / 2,
                planes->begin() + (y + 1) * size.first, static_cast<uint8_t>(200));
    }
    frame.i420 = planes;
    corevideo::core::syncZoomParticipantSources(bus, {frame}, {"fresh"});
    const auto sources = bus.ingest(0, ++iteration).video;
    compositor->renderPreview(plan, sources);
    const auto program = compositor->render(plan, sources);
    ASSERT_GT(program.preview.width, 0);
    ASSERT_GT(program.preview.height, 0);
    // Check both sides near each corner as well as the midline: a half-width
    // offset, slate, stale texture or clipped first frame fails these samples.
    for (int yPercent : {10, 50, 90}) {
      for (int xPercent : {10, 40, 60, 90}) {
        const auto pixel = previewPixelRgba(program.preview,
            program.preview.width * xPercent / 100, program.preview.height * yPercent / 100);
        expectChannelNear(static_cast<int>(pixel & 0xff), xPercent < 50 ? 60 : 200, 16, "ramp pixel B");
      }
    }
    EXPECT_EQ(bus.sourceFor("fresh")->descriptor().width, size.first);
    EXPECT_EQ(bus.sourceFor("fresh")->descriptor().height, size.second);
  }
}

// A cached source that stops being drawn must be evicted (and re-created on
// return) so leavers release their GPU memory.
TEST(D3D11Compositor, SourceTextureCacheEvictsUnusedSources) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  auto planA = fullRectParticipantPlan("srctex-evict-a", "stale", 160, 90);
  planA.skipCpuReadback = true;
  auto planB = fullRectParticipantPlan("srctex-evict-b", "active", 160, 90);
  planB.skipCpuReadback = true;
  const auto frameA = makeI420SolidFrame("stale", 64, 36, 100, 1);
  const auto frameB = makeI420SolidFrame("active", 64, 36, 150, 1);

  compositor->render(planA, {frameA});
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 1u);
  for (int i = 0; i < 301; ++i) {
    compositor->render(planB, {frameB});
  }
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 2u);
  compositor->render(planA, {frameA});
  EXPECT_EQ(compositor->sourceTexStats().textureCreates, 3u)
      << "the evicted source must re-create (proves it was dropped)";
}

// BGRA (capture-style) frames ride the same cache. Their held frames often keep
// frameId 0, so the buffer-identity backstop must still catch new content.
TEST(D3D11Compositor, SourceTextureCacheServesBgraFramesWithBufferIdentity) {
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_NE(compositor, nullptr);

  const auto plan = fullRectParticipantPlan("srctex-bgra", "capture-1", 320, 180);
  const auto banded = makeLeftRightBandFrame("capture-1", 320, 180, 320, 180, 0xffff0000u, 0xff0000ffu);

  const auto first = compositor->render(plan, {banded});
  const auto second = compositor->render(plan, {banded});
  auto stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.cachedUploads, 1u);
  EXPECT_GE(stats.cacheHits, 1u);
  EXPECT_EQ(first.preview.bgra, second.preview.bgra);

  // Same participant, same frameId (0), NEW buffer -> must re-upload.
  const auto recolored = makeLeftRightBandFrame("capture-1", 320, 180, 320, 180, 0xff00ff00u, 0xffff00ffu);
  const auto third = compositor->render(plan, {recolored});
  stats = compositor->sourceTexStats();
  EXPECT_EQ(stats.cachedUploads, 2u);
  EXPECT_NE(second.preview.bgra, third.preview.bgra);
}

// NDI graphics key (titler spec Phase 1). Shared rig for the GPU key tests: a
// native graphics instance over a full-frame grey Program video, rendered with
// graphicsKeyReadback, and the key readback matched to that exact frame.
namespace {

struct KeyRig {
  std::unique_ptr<corevideo::modules::ICompositor> compositor = corevideo::modules::createD3D11Compositor();
  explicit KeyRig(std::function<double()> tick = {}) : graphics("test-core", std::move(tick)) {}
  corevideo::graphics::GraphicsInstances graphics;
  corevideo::modules::VideoFrame video = makeI420SolidFrame("p-key", 320, 180, 200, 1);
  int sequence = 0;

  bool command(const std::string& type, corevideo::rpc::Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "key-request-" + std::to_string(++sequence);
    payload["clientId"] = "gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "featured";
    return static_cast<bool>(graphics.apply(corevideo::rpc::Json::Object{{"type", type}, {"graphics", std::move(payload)}}));
  }

  bool showInstance() {
    using corevideo::rpc::Json;
    return command("graphics-instance-create", {{"scope", "global"}, {"templateId", "compact-solid"},
               {"templateVersion", 1}, {"fields", Json::Object{{"name", "Key Speaker"}, {"title", "Fill and key"}}}}) &&
           command("graphics-instance-cue", {{"expectedRevision", 1}}) &&
           command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "show"}});
  }

  corevideo::modules::CompositorRenderPlan plan(bool key,
      const std::function<void(corevideo::modules::CompositorRenderPlanLayer&)>& mutateGraphic = {}) {
    auto value = fullRectParticipantPlan("graphics-key", "p-key", 320, 180);
    graphics.append(value, false);
    if (mutateGraphic) {
      for (auto& layer : value.layers) if (!layer.graphicsInstanceId.empty()) mutateGraphic(layer);
    }
    value.graphicsKeyReadback = key;
    return value;
  }

  corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& value) {
    auto frame = compositor->render(value, {video});
    graphics.observe(frame);
    return frame;
  }

  bool waitUntilOnAir() {
    const auto row = [&]() -> const corevideo::rpc::Json& { return graphics.snapshot().get("instances")->asArray().front(); };
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (row().getNumber("firstDrawSubmittedFrame") <= 0 && std::chrono::steady_clock::now() < limit) {
      render(plan(false)); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return row().getNumber("firstDrawSubmittedFrame") > 0;
  }

  // Render `value` and return that Program frame with the key readback of the
  // SAME frame number (re-render if the reader skipped it).
  bool keyed(const corevideo::modules::CompositorRenderPlan& value, corevideo::modules::ProgramFrame& program,
             corevideo::modules::GraphicsKeySelection& key) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < limit) {
      program = render(value);
      const auto frameLimit = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
      while (std::chrono::steady_clock::now() < frameLimit) {
        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (compositor->selectGraphicsKey(program.frameNumber, nowMs, key) && !key.stale && key.exact) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    }
    return false;
  }
};

struct KeyStats { size_t transparent = 0, opaque = 0, partial = 0, maxAlpha = 0, compositingMismatches = 0; };

// The defining property of a correct straight-alpha fill+key: keying the key
// over the Program's own background reproduces Program exactly, pixel for
// pixel: Program = keyColour * a + background * (1 - a). Program pixels in the
// key (or a premultiplied key) break this wherever a < 255.
KeyStats checkKeyAgainstProgram(const std::vector<uint8_t>& key, const corevideo::modules::ProgramFrame& program,
                                uint32_t background) {
  KeyStats stats;
  const int width = program.preview.width, height = program.preview.height;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const uint8_t* k = &key[(static_cast<size_t>(y) * width + x) * 4];
      const uint32_t p = previewPixelRgba(program.preview, x, y);
      const int a = k[3];
      stats.maxAlpha = std::max<size_t>(stats.maxAlpha, static_cast<size_t>(a));
      if (a == 0) ++stats.transparent; else if (a == 255) ++stats.opaque; else ++stats.partial;
      const auto expect = [&](int keyChannel, int shift) {
        const int bg = static_cast<int>((background >> shift) & 0xff);
        return static_cast<int>(std::lround((keyChannel * a + bg * (255 - a)) / 255.0));
      };
      const int r = static_cast<int>((p >> 16) & 0xff), g = static_cast<int>((p >> 8) & 0xff), b = static_cast<int>(p & 0xff);
      if (std::abs(r - expect(k[2], 16)) > 4 || std::abs(g - expect(k[1], 8)) > 4 || std::abs(b - expect(k[0], 0)) > 4) {
        ++stats.compositingMismatches;
      }
    }
  }
  return stats;
}

}  // namespace

// The key carries only the graphic: every Program pixel equals the key keyed
// over the grey Program video, the graphic itself is opaque somewhere, most of
// the frame (video only) is fully transparent, and Program is byte-identical
// whether or not the key was requested. Dropping the flag releases the rig.
TEST(D3D11Compositor, GraphicsKeyCarriesOnlyGraphicsWithStraightAlphaAndLeavesProgramUnchanged) {
  KeyRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  EXPECT_TRUE(rig.compositor->supportsGraphicsKey());
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  const auto withoutKey = rig.render(rig.plan(false));
  const uint32_t background = previewPixelRgba(withoutKey.preview, 4, 4);  // top-left: video only

  corevideo::modules::ProgramFrame program;
  corevideo::modules::GraphicsKeySelection key;
  ASSERT_TRUE(rig.keyed(rig.plan(true), program, key));
  ASSERT_EQ(320, key.frame.width);
  ASSERT_EQ(180, key.frame.height);
  ASSERT_EQ(program.preview.width, key.frame.width);
  EXPECT_EQ(withoutKey.preview.bgra, program.preview.bgra);  // Program unchanged by the key

  const auto stats = checkKeyAgainstProgram(*key.frame.bgra, program, background);
  std::printf("[graphics-key-test] transparent=%zu opaque=%zu partial=%zu maxAlpha=%zu mismatches=%zu\n",
      stats.transparent, stats.opaque, stats.partial, stats.maxAlpha, stats.compositingMismatches);
  EXPECT_EQ(0u, stats.compositingMismatches);
  EXPECT_GT(stats.transparent, static_cast<size_t>(320 * 180 / 2));
  // The on-air compact-solid band is nearly but not fully opaque (measured
  // peak alpha 253, no 255), so every band pixel is a PARTIAL-alpha pixel that
  // the compositing check above verified: the strongest straight-alpha proof.
  EXPECT_GT(stats.opaque + stats.partial, 1000u);
  EXPECT_GE(stats.maxAlpha, 240u);
  // The graphic's own pixels: where the key is substantially opaque, its colour
  // is the graphic's, not the grey video underneath.
  size_t solidNotVideo = 0;
  for (size_t i = 0; i < key.frame.bgra->size(); i += 4) {
    const auto* k = &(*key.frame.bgra)[i];
    if (k[3] >= 240 && (std::abs(static_cast<int>(k[2]) - static_cast<int>((background >> 16) & 0xff)) > 8 ||
                        std::abs(static_cast<int>(k[0]) - static_cast<int>(background & 0xff)) > 8)) ++solidNotVideo;
  }
  EXPECT_GT(solidNotVideo, 100u);

  // Dropping the flag releases the target and reader rig on the next tick.
  rig.render(rig.plan(false));
  EXPECT_FALSE(rig.compositor->graphicsKeyActive());
  corevideo::modules::GraphicsKeySelection after;
  EXPECT_FALSE(rig.compositor->selectGraphicsKey(program.frameNumber, 0, after));
}

// Key and fill are one raster (#1688 follow-up). The NDI Program fill is the Program
// scaled to 1920x1080; with the plan's key output size set to that, the key is
// published at 1920x1080 from a 4K canvas, matched to the same Program frame, and
// it IS the canvas-size key scaled by the fill's full-frame linear sample (at 2:1,
// each key pixel is its 2x2 block's average). After a canvas change (1080p to 4K)
// a frame at the new canvas carries the key at the fill's size, matched to it, with the
// graphic in the same place.
namespace {
struct AlphaBox { int left = INT32_MAX, top = INT32_MAX, right = -1, bottom = -1; };
AlphaBox alphaBox(const std::vector<uint8_t>& bgra, int width, int height) {
  AlphaBox box;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      if (bgra[(static_cast<size_t>(y) * width + x) * 4 + 3] >= 128) {
        box.left = (std::min)(box.left, x); box.top = (std::min)(box.top, y);
        box.right = (std::max)(box.right, x); box.bottom = (std::max)(box.bottom, y);
      }
  return box;
}
}  // namespace

TEST(D3D11Compositor, GraphicsKeyIsPublishedAtTheFillSizeAndFollowsACanvasChangeOnTheSameFrame) {
  // A frozen graphics clock: the build-in has finished and nothing moves, so every
  // frame compared below carries the same graphic (a live clock let the band's
  // motion move its edge between the renders).
  double tick = 0;
  KeyRig rig([&] { return tick; });
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  tick = 30000;  // ms: well past any build-in
  ASSERT_TRUE(rig.waitUntilOnAir());
  const auto planAt = [&](int width, int height, int keyWidth, int keyHeight) {
    auto value = fullRectParticipantPlan("graphics-key", "p-key", width, height);
    rig.graphics.append(value, false);
    value.graphicsKeyReadback = true;
    value.graphicsKeyOutputWidth = keyWidth;
    value.graphicsKeyOutputHeight = keyHeight;
    return value;
  };
  constexpr int kFillW = corevideo::modules::kProgramNv12TapWidth;
  constexpr int kFillH = corevideo::modules::kProgramNv12TapHeight;
  corevideo::modules::ProgramFrame program;
  corevideo::modules::GraphicsKeySelection key;

  // 1080p canvas: the key is the fill's size with no scale.
  ASSERT_TRUE(rig.keyed(planAt(1920, 1080, kFillW, kFillH), program, key));
  ASSERT_EQ(kFillW, key.frame.width);
  ASSERT_EQ(kFillH, key.frame.height);
  EXPECT_EQ(program.frameNumber, key.frame.frameNumber);
  const auto at1080 = alphaBox(*key.frame.bgra, kFillW, kFillH);
  ASSERT_GE(at1080.right, 0) << "the graphic is in the key";

  // The canvas changes to 4K. A live resize (#1612) keeps rendering at the old size
  // until the new buffer is ready, and the key is scaled from whatever this tick
  // composited, so key and fill switch on the same frame. Every frame across the
  // change: the key is the fill's size and matched to its own Program frame.
  for (int i = 0; i < 30; ++i) {
    ASSERT_TRUE(rig.keyed(planAt(3840, 2160, kFillW, kFillH), program, key)) << "frame " << i;
    ASSERT_EQ(kFillW, key.frame.width) << "frame " << i;
    ASSERT_EQ(kFillH, key.frame.height) << "frame " << i;
    EXPECT_EQ(program.frameNumber, key.frame.frameNumber) << "frame " << i;
    EXPECT_TRUE(key.exact) << "frame " << i;
  }
  EXPECT_EQ(3840, program.width);
  // Settled at 4K: the scaled key of one frame and the canvas-size key of the next.
  corevideo::modules::GraphicsKeySelection full;
  ASSERT_TRUE(rig.keyed(planAt(3840, 2160, 0, 0), program, full));  // also waits out the resize
  ASSERT_EQ(3840, full.frame.width);
  ASSERT_TRUE(rig.keyed(planAt(3840, 2160, 0, 0), program, full));
  ASSERT_TRUE(rig.keyed(planAt(3840, 2160, kFillW, kFillH), program, key));
  ASSERT_EQ(kFillW, key.frame.width);
  const auto at4k = alphaBox(*key.frame.bgra, kFillW, kFillH);
  const auto at4kFull = alphaBox(*full.frame.bgra, 3840, 2160);
  std::printf("[graphics-key-test] graphic box at 1080p canvas %d,%d..%d,%d; 4K canvas scaled %d,%d..%d,%d; "
              "4K canvas full %d,%d..%d,%d\n", at1080.left, at1080.top, at1080.right, at1080.bottom,
              at4k.left, at4k.top, at4k.right, at4k.bottom, at4kFull.left, at4kFull.top, at4kFull.right, at4kFull.bottom);
  // The scaled key puts the graphic where the same canvas's full-size key has it
  // (halved), and where the 1080p canvas had it: the layout is relative to the
  // canvas (measured 96,885..1247,1014 at 1080p; 192,1770..2495,2029 at 4K).
  EXPECT_NEAR(at4kFull.left / 2, at4k.left, 2);
  EXPECT_NEAR(at4kFull.top / 2, at4k.top, 2);
  EXPECT_NEAR(at4kFull.right / 2, at4k.right, 2);
  EXPECT_NEAR(at4kFull.bottom / 2, at4k.bottom, 2);
  EXPECT_NEAR(at1080.left, at4k.left, 2);
  EXPECT_NEAR(at1080.top, at4k.top, 2);
  EXPECT_NEAR(at1080.right, at4k.right, 2);
  EXPECT_NEAR(at1080.bottom, at4k.bottom, 2);
  const auto scaledAlpha = *key.frame.bgra;

  // The settled 4K canvas-size key, box-averaged 2:1, is the scaled key (same graphic, frozen clock).
  size_t mismatches = 0;
  for (int y = 0; y < kFillH; ++y) {
    for (int x = 0; x < kFillW; ++x) {
      int sum = 0;
      for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx)
          sum += (*full.frame.bgra)[(static_cast<size_t>(2 * y + dy) * 3840 + 2 * x + dx) * 4 + 3];
      const int scaled = scaledAlpha[(static_cast<size_t>(y) * kFillW + x) * 4 + 3];
      if (std::abs(scaled - (sum + 2) / 4) > 2) ++mismatches;
    }
  }
  std::printf("[graphics-key-test] fill-size key vs 2:1 box of the canvas key: %zu of %d alpha mismatches\n",
              mismatches, kFillW * kFillH);
  EXPECT_LE(mismatches, static_cast<size_t>(kFillW * kFillH / 1000));
}

// With nothing on Program but video, the key is entirely transparent while
// Program still shows the video: no Program pixel can reach the key.
// The compositor carries the plan layer's exit state on its draw-submitted fact, so the
// snapshot's programExitStartFrame is the first Program frame drawn in the exit motion
// after a Hide (the outputs drill anchors the Hide key transition there).
TEST(D3D11Compositor, TheFirstFrameDrawnExitingIsTheExitStartFrame) {
  double tick = 0;
  KeyRig rig([&] { return tick; });
  ASSERT_NE(rig.compositor, nullptr);
  // compact-solid has no exit motion by default (it would leave Program at once): give it a 300 ms fade.
  using corevideo::rpc::Json;
  ASSERT_TRUE(rig.command("graphics-instance-create", {{"scope", "global"}, {"templateId", "compact-solid"}, {"templateVersion", 1},
      {"fields", Json::Object{{"name", "Key Speaker"}, {"title", "Exit start"}}},
      {"animations", Json::Object{{"out", Json::Object{{"type", "fade"}, {"durationMs", 300}}}}}}));  // no entrance: on air at once
  ASSERT_TRUE(rig.command("graphics-instance-cue", {{"expectedRevision", 1}}));
  ASSERT_TRUE(rig.command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "show"}}));
  tick = 30000;
  ASSERT_TRUE(rig.waitUntilOnAir());
  const auto exitingFactOf = [](const corevideo::modules::ProgramFrame& frame) {
    for (const auto& fact : frame.graphicsFacts)
      if (fact.instanceId == "featured" && fact.state == "draw-submitted") return fact.exiting ? 1 : 0;
    return -1;  // not drawn
  };
  const auto startFrame = [&] {
    for (const auto& row : rig.graphics.snapshot().get("instances")->asArray())
      if (row.getString("instanceId") == "featured") return row.getNumber("programExitStartFrame");
    return -1.0;
  };
  const auto onAir = rig.render(rig.plan(false));
  EXPECT_EQ(0, exitingFactOf(onAir)) << "drawn on air, not exiting";
  EXPECT_EQ(0, startFrame());
  ASSERT_TRUE(rig.command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "hide"}}));
  tick += 1;  // 1 ms into the 300 ms exit: still drawn, now in its exit motion
  const auto first = rig.render(rig.plan(false));
  ASSERT_EQ(1, exitingFactOf(first)) << "the first frame after the Hide is drawn exiting";
  EXPECT_EQ(static_cast<double>(first.frameNumber), startFrame());
  tick += 1;
  const auto later = rig.render(rig.plan(false));
  EXPECT_EQ(1, exitingFactOf(later));
  EXPECT_EQ(static_cast<double>(first.frameNumber), startFrame()) << "the first exiting frame, not the latest";
}

TEST(D3D11Compositor, GraphicsKeyIsFullyTransparentWhenNoGraphicIsOnAir) {
  KeyRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  corevideo::modules::ProgramFrame program;
  corevideo::modules::GraphicsKeySelection key;
  ASSERT_TRUE(rig.keyed(rig.plan(true), program, key));
  for (const auto byte : *key.frame.bgra) ASSERT_EQ(0, byte);
  EXPECT_GT(gpuDistinctColorsInRegion(program.preview, 0.f, 0.f, 1.f, 1.f), 0u);
  EXPECT_NE(0u, previewPixelRgba(program.preview, 160, 90) & 0x00ffffffu);  // Program has its picture
}

// #1695: does a live canvas change (#1612) draw graphics with a stale raster for a
// frame or two? Every frame across the change, in both directions, the graphic's box
// on Program and on the NDI key (matched to that frame) is normalised to 1920x1080
// and compared with the settled box. A frame more than 2 px off is the defect.
// Program is read from the 1920x1080 NV12 output tap (the fill every 1080p output
// takes): one frame is rendered and its own tap awaited before the next, so each
// reading is that frame's. (The CPU preview is a 320x180 thumbnail: 6 px per pixel,
// too coarse for this.) The key is read at the canvas size. Frozen graphics clock:
// nothing moves, so every correct frame carries the same graphic.
namespace {
struct NormalizedBox { double left = 1e9, top = 1e9, right = -1, bottom = -1; bool any = false; };
void growBox(NormalizedBox& box, int x, int y, double sx, double sy) {
  box.any = true;
  box.left = (std::min)(box.left, x * sx); box.top = (std::min)(box.top, y * sy);
  box.right = (std::max)(box.right, (x + 1) * sx); box.bottom = (std::max)(box.bottom, (y + 1) * sy);
}
// Program: luma that differs from the video background's by more than 12 levels.
NormalizedBox programGraphicBox(const std::vector<uint8_t>& nv12, int width, int height, int backgroundY) {
  NormalizedBox box;
  const double sx = 1920.0 / width, sy = 1080.0 / height;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      if (std::abs(static_cast<int>(nv12[static_cast<size_t>(y) * width + x]) - backgroundY) > 12) growBox(box, x, y, sx, sy);
  return box;
}
// Key: pixels with alpha >= 128.
NormalizedBox keyGraphicBox(const std::vector<uint8_t>& bgra, int width, int height) {
  NormalizedBox box;
  const double sx = 1920.0 / width, sy = 1080.0 / height;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      if (bgra[(static_cast<size_t>(y) * width + x) * 4 + 3] >= 128) growBox(box, x, y, sx, sy);
  return box;
}
double boxError(const NormalizedBox& a, const NormalizedBox& b) {
  if (!a.any || !b.any) return 1e9;
  return (std::max)((std::max)(std::abs(a.left - b.left), std::abs(a.top - b.top)),
                    (std::max)(std::abs(a.right - b.right), std::abs(a.bottom - b.bottom)));
}
}  // namespace

TEST(D3D11Compositor, GraphicsStayInPlaceOnProgramAndKeyOnEveryFrameAcrossALiveCanvasChange) {
  double tick = 0;
  KeyRig rig([&] { return tick; });
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  tick = 30000;  // ms: well past any build-in; frozen from here
  ASSERT_TRUE(rig.waitUntilOnAir());
  const auto planAt = [&](int width, int height, bool withGraphic = true) {
    auto value = fullRectParticipantPlan("canvas-change", "p-key", width, height);
    if (withGraphic) rig.graphics.append(value, false);
    value.graphicsKeyReadback = true;
    value.fullProgramReadback = true;  // the NV12 output tap
    return value;
  };
  struct Reading { int64_t frame = 0; NormalizedBox program, key; int programW = 0, programH = 0, tapW = 0, tapH = 0, keyW = 0, keyH = 0; bool keyRead = false; };
  int backgroundY = -1;
  // One frame: render, await THIS frame's tap, then its key (matched by frame number).
  // keyWaitMs: how long to wait for THIS frame's key before giving up on it.
  const auto read = [&](const corevideo::modules::CompositorRenderPlan& value, Reading& out, int keyWaitMs = 300) {
    std::shared_ptr<const std::vector<uint8_t>> drained;
    int w = 0, h = 0;
    while (rig.compositor->takeVcamNv12Shared(drained, w, h)) {}
    const auto program = rig.render(value);
    out = {};
    out.frame = program.frameNumber;
    out.programW = program.width; out.programH = program.height;
    std::shared_ptr<const std::vector<uint8_t>> nv12;
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
         std::chrono::steady_clock::now() < until;) {
      if (rig.compositor->takeVcamNv12Shared(nv12, w, h) && nv12) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!nv12 || w <= 0 || h <= 0) return false;
    out.tapW = w; out.tapH = h;
    if (backgroundY < 0) backgroundY = (*nv12)[static_cast<size_t>(4) * w + 4];
    out.program = programGraphicBox(*nv12, w, h, backgroundY);
    corevideo::modules::GraphicsKeySelection key;
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(keyWaitMs);
         std::chrono::steady_clock::now() < until;) {
      const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
      if (rig.compositor->selectGraphicsKey(program.frameNumber, nowMs, key) && !key.stale && key.exact) {
        out.keyRead = true; out.keyW = key.frame.width; out.keyH = key.frame.height;
        out.key = keyGraphicBox(*key.frame.bgra, key.frame.width, key.frame.height);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
  };

  // The background luma: a frame of video only (top-left), then settle at 1080p.
  Reading reading;
  ASSERT_TRUE(read(planAt(1920, 1080, false), reading)) << "the NV12 tap never delivered";
  for (int i = 0; i < 10; ++i) ASSERT_TRUE(read(planAt(1920, 1080), reading));
  ASSERT_TRUE(reading.keyRead);
  const auto programReference = reading.program;
  const auto keyReference = reading.key;
  ASSERT_TRUE(programReference.any);
  ASSERT_TRUE(keyReference.any);
  std::printf("[canvas-change-test] settled 1080p (tap %dx%d, key %dx%d): program %.1f,%.1f..%.1f,%.1f key %.1f,%.1f..%.1f,%.1f\n",
              reading.tapW, reading.tapH, reading.keyW, reading.keyH,
              programReference.left, programReference.top, programReference.right, programReference.bottom,
              keyReference.left, keyReference.top, keyReference.right, keyReference.bottom);

  // Review of #1701: every rendered frame is evaluated, from the first after the switch: Program is
  // rendered at the new canvas, its graphic is in place, and its key (wherever read) is the canvas
  // size. Nothing is re-rendered: the first kSwitchFrames frames after each switch wait longer
  // (kSwitchKeyWaitMs) for their OWN key, and one whose key is never read is a failure, so a
  // switchover frame can neither hide as unread nor be replaced by a later render.
  constexpr int kSwitchFrames = 6, kFramesPerDirection = 40, kSwitchKeyWaitMs = 1000, kSettledKeyWaitMs = 300;
  int offFrames = 0, measured = 0, unreadSwitchFrames = 0, unreadSettled = 0, settled = 0;
  const auto across = [&](int width, int height, const char* direction) {
    for (int i = 0; i < kFramesPerDirection; ++i) {
      const bool switchFrame = i < kSwitchFrames;
      ASSERT_TRUE(read(planAt(width, height), reading, switchFrame ? kSwitchKeyWaitMs : kSettledKeyWaitMs))
          << direction << " frame " << i;
      ++measured;
      EXPECT_EQ(width, reading.programW) << direction << " frame " << i << ": Program rendered at another canvas";
      EXPECT_EQ(height, reading.programH) << direction << " frame " << i;
      if (reading.keyRead) {
        EXPECT_EQ(width, reading.keyW) << direction << " frame " << i << ": the key is not the canvas size";
        EXPECT_EQ(height, reading.keyH) << direction << " frame " << i;
      } else if (switchFrame) {
        ++unreadSwitchFrames;
        EXPECT_TRUE(false) << direction << " frame " << i << ": its key was never read (switchover frame)";
      } else {
        ++unreadSettled;
      }
      if (!switchFrame) ++settled;
      const double programError = boxError(reading.program, programReference);
      const double keyError = reading.keyRead ? boxError(reading.key, keyReference) : 0.0;
      const bool off = programError > 2.0 || keyError > 2.0;
      if (off) ++offFrames;
      if (off || switchFrame)
        std::printf("[canvas-change-test] %s i=%d frame=%lld program %dx%d tap %dx%d %.1f,%.1f..%.1f,%.1f (err %.1f) "
                    "key %dx%d%s %.1f,%.1f..%.1f,%.1f (err %.1f)%s\n", direction, i, static_cast<long long>(reading.frame),
                    reading.programW, reading.programH, reading.tapW, reading.tapH, reading.program.left, reading.program.top,
                    reading.program.right, reading.program.bottom, programError, reading.keyW, reading.keyH,
                    reading.keyRead ? "" : " (not read)", reading.key.left, reading.key.top, reading.key.right,
                    reading.key.bottom, keyError, off ? " OFF" : "");
    }
  };
  across(3840, 2160, "1080p->4K");
  across(1920, 1080, "4K->1080p");
  std::printf("[canvas-change-test] %d of %d frames off by more than 2 px (switchover keys unread %d; settled keys unread %d of %d)\n",
              offFrames, measured, unreadSwitchFrames, unreadSettled, settled);
  EXPECT_EQ(0, offFrames) << "a frame drew the graphic away from its settled place (#1695)";
  EXPECT_EQ(0, unreadSwitchFrames);
  EXPECT_LE(unreadSettled, settled / 4) << "most settled frames' keys were read";
}

// Mid-animation (building in at half progress) and a cross-fade (layer at half
// opacity): the key carries PARTIAL alpha, and keying it over the video still
// reproduces Program exactly, which is only true for straight alpha.
TEST(D3D11Compositor, GraphicsKeyMidAnimationAndCrossFadeCarryPartialStraightAlpha) {
  KeyRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  const uint32_t background = previewPixelRgba(rig.render(rig.plan(false)).preview, 4, 4);

  const std::pair<const char*, std::function<void(corevideo::modules::CompositorRenderPlanLayer&)>> cases[] = {
      {"building-in", [](auto& layer) { layer.overlay.keyPhase = "building-in"; layer.overlay.keyProgress = 0.5f; }},
      {"cross-fade", [](auto& layer) { layer.opacity = 0.5f; }},
  };
  for (const auto& [name, mutate] : cases) {
    corevideo::modules::ProgramFrame program;
    corevideo::modules::GraphicsKeySelection key;
    ASSERT_TRUE(rig.keyed(rig.plan(true, mutate), program, key)) << name;
    const auto stats = checkKeyAgainstProgram(*key.frame.bgra, program, background);
    EXPECT_EQ(0u, stats.compositingMismatches) << name;
    EXPECT_GT(stats.partial, 100u) << name;
    EXPECT_LT(stats.maxAlpha, 200u) << name;  // nothing near opaque at half strength
    EXPECT_EQ(0u, stats.opaque) << name;
    std::printf("[graphics-key-test] %s partial=%zu maxAlpha=%zu mismatches=%zu\n", name, stats.partial, stats.maxAlpha,
        stats.compositingMismatches);
  }
}

// Owner bug (1.3.0): "the fade to black needs to be over everything, the
// graphics are over it". A real native graphics instance on air over Program
// video, then Fade to black exactly as MediaCore builds Program (graphics
// appended, then ProgramBlackout::append). Fully black: every Program pixel is
// black, graphic included. Mid-fade: every pixel, graphic included, is the
// unfaded picture dimmed by the same black (nothing punches through). The NDI
// graphics key is Program-derived too: it goes transparent under full black
// and carries at most half its alpha at half black. Fading back up restores
// the graphic, which kept running underneath.
TEST(D3D11Compositor, FadeToBlackCoversOnAirGraphicsAtEveryOpacity) {
  KeyRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  const auto unfaded = rig.render(rig.plan(false));
  const uint32_t background = previewPixelRgba(unfaded.preview, 4, 4);
  size_t graphicPixels = 0;
  for (int y = 0; y < unfaded.preview.height; ++y)
    for (int x = 0; x < unfaded.preview.width; ++x)
      if (previewPixelRgba(unfaded.preview, x, y) != background) ++graphicPixels;
  ASSERT_GT(graphicPixels, 1000u);  // the graphic is really on Program

  corevideo::core::ProgramBlackout fade;
  const auto faded = [&](bool key) { auto plan = rig.plan(key); fade.append(plan); return plan; };

  fade.set(true); fade.advance(150);  // half way
  EXPECT_NEAR(fade.opacity(), 0.5f, 0.001f);
  corevideo::modules::ProgramFrame half;
  corevideo::modules::GraphicsKeySelection halfKey;
  ASSERT_TRUE(rig.keyed(faded(true), half, halfKey));
  size_t punchedThrough = 0;
  for (int y = 0; y < half.preview.height; ++y) {
    for (int x = 0; x < half.preview.width; ++x) {
      const uint32_t before = previewPixelRgba(unfaded.preview, x, y), now = previewPixelRgba(half.preview, x, y);
      for (const int shift : {0, 8, 16}) {
        const int expected = static_cast<int>(std::lround(((before >> shift) & 0xff) * 0.5));
        if (std::abs(static_cast<int>((now >> shift) & 0xff) - expected) > 3) { ++punchedThrough; break; }
      }
    }
  }
  EXPECT_EQ(0u, punchedThrough) << "pixels not dimmed by the half-way black";
  size_t halfMaxAlpha = 0;
  for (size_t i = 3; i < halfKey.frame.bgra->size(); i += 4) halfMaxAlpha = (std::max)(halfMaxAlpha, size_t{(*halfKey.frame.bgra)[i]});
  EXPECT_GT(halfMaxAlpha, 60u);
  EXPECT_LE(halfMaxAlpha, 140u);  // the on-air graphic alone peaks ~253

  fade.advance(150);  // fully black
  corevideo::modules::ProgramFrame black;
  corevideo::modules::GraphicsKeySelection blackKey;
  ASSERT_TRUE(rig.keyed(faded(true), black, blackKey));
  size_t notBlack = 0;
  for (int y = 0; y < black.preview.height; ++y)
    for (int x = 0; x < black.preview.width; ++x)
      if (previewPixelRgba(black.preview, x, y) != 0xff000000u) ++notBlack;
  EXPECT_EQ(0u, notBlack) << "pixels not covered by full black";
  for (const auto byte : *blackKey.frame.bgra) ASSERT_EQ(0, byte);

  fade.set(false); fade.advance(300);  // back up: the graphic is still there
  EXPECT_EQ(rig.render(faded(false)).preview.bgra, unfaded.preview.bgra);
}

// Review (FTB over graphics): the key is faded as ONE finished composite, not
// graphic by graphic. Two overlapping graphics at half black: every key pixel
// carries half the unfaded key's alpha (fading each graphic separately made
// the overlap ~0.75 instead of 0.5), and the straight colour is unchanged.
TEST(D3D11Compositor, FadeToBlackFadesTheFinishedGraphicsKeyOnce) {
  KeyRig rig;
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  ASSERT_TRUE(rig.waitUntilOnAir());
  corevideo::core::ProgramBlackout fade;
  const auto overlapping = [&] {
    auto plan = rig.plan(true);
    for (size_t i = 0, n = plan.layers.size(); i < n; ++i) {
      if (plan.layers[i].graphicsInstanceId.empty()) continue;
      auto second = plan.layers[i];
      second.layerId += ":second";
      second.order += 1;
      second.rect.x += second.rect.width * 0.25f;  // overlaps the first by 75%
      plan.layers.push_back(second);
      break;
    }
    fade.append(plan);
    return plan;
  };
  const auto keyedReady = [&](corevideo::modules::GraphicsKeySelection& key) {
    corevideo::modules::ProgramFrame program;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      if (!rig.keyed(overlapping(), program, key)) return false;
      if (std::find(program.warnings.begin(), program.warnings.end(), "graphics-preparing") == program.warnings.end()) return true;
    } while (std::chrono::steady_clock::now() < limit);
    return false;
  };
  corevideo::modules::GraphicsKeySelection unfaded, half;
  ASSERT_TRUE(keyedReady(unfaded));
  fade.set(true); fade.advance(150);
  ASSERT_TRUE(keyedReady(half));
  const auto& a = *unfaded.frame.bgra;
  const auto& b = *half.frame.bgra;
  ASSERT_EQ(a.size(), b.size());
  size_t alphaWrong = 0, colourWrong = 0, overlapPixels = 0;
  for (size_t i = 0; i < a.size(); i += 4) {
    const int expected = static_cast<int>(std::lround(a[i + 3] * 0.5));
    if (std::abs(static_cast<int>(b[i + 3]) - expected) > 2) ++alphaWrong;
    if (a[i + 3] >= 250) ++overlapPixels;  // only overlapping graphics reach ~255 (one peaks ~253)
    if (b[i + 3] >= 64)
      for (const size_t c : {size_t{0}, size_t{1}, size_t{2}})
        if (std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])) > 4) { ++colourWrong; break; }
  }
  std::printf("[ftb-key-test] overlap=%zu alphaWrong=%zu colourWrong=%zu\n", overlapPixels, alphaWrong, colourWrong);
  EXPECT_GT(overlapPixels, 100u);
  EXPECT_EQ(0u, alphaWrong);
  EXPECT_EQ(0u, colourWrong);
}

// #1720: turning NDI + key on mid-run never stalls a Program tick. The first key
// pass used to build the tap's rig (a whole reader D3D device among it, 17-90 ms)
// on the render thread, which held Program frames at output start. The build is
// held here by the test gate: every Program tick while it waits must still return
// (with the build on the render thread this test would hang at the first keyed
// render), and the key arrives once the build lands.
TEST(D3D11Compositor, EnablingTheGraphicsKeyMidRunNeverWaitsForItsBuild) {
  // Teardown order on every exit path, a failed ASSERT included: OpenGate (declared after the
  // rig) releases a held build, the rig's teardown joins it, ClearGate (declared before the rig)
  // removes the gate, and the gate's own state outlives all three.
  std::mutex gateMutex;
  std::condition_variable gateChanged;
  bool gateOpen = false, buildWaiting = false;
  struct ClearGate { ~ClearGate() { corevideo::modules::D3DGraphicsKeyTap::buildGateForTest() = nullptr; } } clearGate;
  corevideo::modules::D3DGraphicsKeyTap::buildGateForTest() = [&] {
    std::unique_lock<std::mutex> lock(gateMutex);
    buildWaiting = true;
    gateChanged.notify_all();
    gateChanged.wait(lock, [&] { return gateOpen; });
  };
  double tick = 0;
  KeyRig rig([&] { return tick; });
  struct OpenGate {
    std::function<void()> open;
    ~OpenGate() { open(); }
  } openGate{[&] { { std::lock_guard<std::mutex> lock(gateMutex); gateOpen = true; } gateChanged.notify_all(); }};
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  tick = 30000;  // ms: well past any build-in
  ASSERT_TRUE(rig.waitUntilOnAir());
  for (int i = 0; i < 5; ++i) rig.render(rig.plan(false));  // running, key off

  // Key on: the first keyed tick starts the build and returns; ticks keep coming while it is held.
  int64_t lastFrame = 0;
  double slowestMs = 0;
  for (int i = 0; i < 10; ++i) {
    const auto started = std::chrono::steady_clock::now();
    const auto program = rig.render(rig.plan(true));
    slowestMs = std::max(slowestMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    EXPECT_GT(program.frameNumber, lastFrame) << "keyed tick " << i << " produced no new Program frame";
    lastFrame = program.frameNumber;
    if (i == 0) {
      std::unique_lock<std::mutex> lock(gateMutex);
      ASSERT_TRUE(gateChanged.wait_for(lock, std::chrono::seconds(5), [&] { return buildWaiting; }))
          << "the first keyed tick did not start the key build";
    }
  }
  std::printf("[key-enable-test] 10 keyed ticks while the key build was held: slowest %.2f ms\n", slowestMs);
  corevideo::modules::GraphicsKeySelection early;
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  EXPECT_FALSE(rig.compositor->selectGraphicsKey(lastFrame, nowMs, early) && early.exact)
      << "no key frame can exist before its build lands";

  openGate.open();
  corevideo::modules::ProgramFrame program;
  corevideo::modules::GraphicsKeySelection key;
  ASSERT_TRUE(rig.keyed(rig.plan(true), program, key)) << "the key never arrived after its build landed";
  EXPECT_EQ(program.frameNumber, key.frame.frameNumber);
}

// #1720 review: turning the key off while its rig is still building must not join that build
// on the render thread; the held build finishes on a worker and the compositor's teardown waits
// for it. With the build held by the gate, the key-off tick returns at once.
TEST(D3D11Compositor, DisablingTheGraphicsKeyMidBuildDoesNotWaitForTheBuild) {
  std::mutex gateMutex;
  std::condition_variable gateChanged;
  bool gateOpen = false, buildWaiting = false;
  struct ClearGate { ~ClearGate() { corevideo::modules::D3DGraphicsKeyTap::buildGateForTest() = nullptr; } } clearGate;
  corevideo::modules::D3DGraphicsKeyTap::buildGateForTest() = [&] {
    std::unique_lock<std::mutex> lock(gateMutex);
    buildWaiting = true;
    gateChanged.notify_all();
    gateChanged.wait(lock, [&] { return gateOpen; });
  };
  double tick = 0;
  KeyRig rig([&] { return tick; });
  struct OpenGate {
    std::function<void()> open;
    ~OpenGate() { open(); }
  } openGate{[&] { { std::lock_guard<std::mutex> lock(gateMutex); gateOpen = true; } gateChanged.notify_all(); }};
  ASSERT_NE(rig.compositor, nullptr);
  ASSERT_TRUE(rig.showInstance());
  tick = 30000;
  ASSERT_TRUE(rig.waitUntilOnAir());
  rig.render(rig.plan(true));  // key on: the build starts and is held
  {
    std::unique_lock<std::mutex> lock(gateMutex);
    ASSERT_TRUE(gateChanged.wait_for(lock, std::chrono::seconds(5), [&] { return buildWaiting; }));
  }
  // Key off while the build is held: with the retired tap joined on this thread this would hang.
  int64_t lastFrame = 0;
  for (int i = 0; i < 5; ++i) {
    const auto program = rig.render(rig.plan(false));
    EXPECT_GT(program.frameNumber, lastFrame);
    lastFrame = program.frameNumber;
  }
  EXPECT_FALSE(rig.compositor->graphicsKeyActive()) << "the key is off once its tap is retired";
  openGate.open();
  // Key on again: a new tap builds and the key arrives.
  corevideo::modules::ProgramFrame program;
  corevideo::modules::GraphicsKeySelection key;
  ASSERT_TRUE(rig.keyed(rig.plan(true), program, key));
}

// Review item 2: a rig that cannot be built is retried for the same size only
// every 5 s and logged once per size; it must not rebuild a D3D device on the
// render thread every tick.
TEST(D3D11Compositor, GraphicsKeyTapBacksOffAFailingRigBuild) {
  int64_t now = 10'000;
  corevideo::modules::D3DGraphicsKeyTap tap([&] { return now; });
  for (int tick = 0; tick < 120; ++tick) {
    EXPECT_FALSE(tap.ensure(nullptr, 1920, 1080));  // no producer device: always fails
    now += 16;
  }
  EXPECT_EQ(1u, tap.buildAttempts());
  EXPECT_EQ(1u, tap.failureLogs());
  now = 10'000 + corevideo::modules::GraphicsKeyRetryLatch::kRetryAfterMs;
  EXPECT_FALSE(tap.ensure(nullptr, 1920, 1080));
  EXPECT_EQ(2u, tap.buildAttempts());
  EXPECT_EQ(1u, tap.failureLogs());  // same size: not logged again
  EXPECT_FALSE(tap.ensure(nullptr, 1280, 720));  // a new size is tried at once and logged
  EXPECT_EQ(3u, tap.buildAttempts());
  EXPECT_EQ(2u, tap.failureLogs());
  EXPECT_FALSE(tap.active());
  // The ring is armed from construction, so the failure turns stale, not silent.
  corevideo::modules::GraphicsKeySelection selection;
  ASSERT_TRUE(tap.select(1, now + 250, selection));
  EXPECT_TRUE(selection.stale);
}

// #1674: a live canvas change rebuilds only the key tap's size-bound textures and
// keeps its reader device (creating one took 30-90 ms on the render thread at each
// switch); a removed device is never reused.
TEST(D3D11Compositor, GraphicsKeyTapKeepsItsReaderDeviceAcrossSizesButNotWhenRemoved) {
  corevideo::modules::ComPtrLite<ID3D11Device> producer;
  corevideo::modules::ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                          nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, context.put())));
  corevideo::modules::D3DGraphicsKeyTap tap;
  ASSERT_TRUE(tap.ensure(producer.get(), 1920, 1080));
  ID3D11Device* first = tap.readerDeviceForTest();
  ASSERT_NE(first, nullptr);
  first->AddRef();  // keep it alive so a new device can never reuse its address
  ASSERT_TRUE(tap.ensure(producer.get(), 3840, 2160));
  EXPECT_EQ(tap.readerDeviceForTest(), first) << "a size change must not create a reader device";
  EXPECT_TRUE(tap.active());
  tap.markReaderDeviceRemovedForTest();
  ASSERT_TRUE(tap.ensure(producer.get(), 1920, 1080));
  EXPECT_NE(tap.readerDeviceForTest(), first) << "a removed reader device must be replaced";
  EXPECT_NE(tap.readerDeviceForTest(), nullptr);
  first->Release();
  tap.stop();
}

TEST(D3D11Compositor, GuardedShotLayoutDrawsBothPreparedGraphicsOnItsFirstFrame) {
  using corevideo::rpc::Json;
  double tick = 0;
  KeyRig rig([&] { return tick; });
  ASSERT_TRUE(rig.compositor);
  const auto apply = [&](const std::string& type, const std::string& id, Json::Object body) {
    body["instanceId"] = id; body["coreEpoch"] = "test-core"; body["schemaVersion"] = 1;
    body["requestId"] = "shot-pixel-" + std::to_string(++rig.sequence); body["clientId"] = "gpu-qa";
    return rig.graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(body)}});
  };
  std::vector<corevideo::graphics::GraphicsInstances::LayoutCue> cues;
  for (const auto* id : {"upper", "lower"}) {
    const bool upper = std::string_view(id) == "upper";
    ASSERT_TRUE(apply("graphics-instance-create", id, {
        {"scope", "global"}, {"templateId", "compact-solid"}, {"templateVersion", 1},
        {"fields", Json::Object{{"name", upper ? "First" : "Second"}}},
        {"placement", Json::Object{{"anchor", upper ? "upper-left" : "lower-left"}, {"x", 48}, {"y", upper ? 48 : -48}, {"scale", 1}}},
        {"animations", Json::Object{{"in", Json::Object{{"type", "none"}}}, {"out", Json::Object{{"type", "none"}}}}}}));
    const auto revision = rig.graphics.snapshot().get("lastResult")->getNumber("currentRevision");
    ASSERT_GT(revision, 0.0);
    ASSERT_TRUE(apply("graphics-instance-cue", id, {{"cueOwner", "layout-pixels"}, {"expectedRevision", revision}}));
    cues.push_back({id, uint64_t(revision)});
  }
  auto frame = rig.render(rig.plan(false));
  for (int i = 0; i < 720 && !rig.graphics.unavailableLayoutCue("layout-pixels", cues).empty(); ++i) {
    frame = rig.render(rig.plan(false));
    std::this_thread::yield();
  }
  ASSERT_TRUE(rig.graphics.unavailableLayoutCue("layout-pixels", cues).empty())
      << rig.graphics.snapshot().get("instances")->stringify();
  ASSERT_TRUE(rig.graphics.commitLayoutTake("layout-pixels", cues, false));
  const auto taken = rig.render(rig.plan(false));
  ASSERT_EQ(frame.preview.bgra.size(), taken.preview.bgra.size());
  ASSERT_FALSE(taken.preview.bgra.empty());
  bool top = false, bottom = false;
  for (int y = 0; y < taken.preview.height; ++y) {
    for (int x = 0; x < taken.preview.width; ++x) {
      if (previewPixelRgba(frame.preview, x, y) == previewPixelRgba(taken.preview, x, y)) continue;
      if (y < taken.preview.height / 2) top = true;
      else bottom = true;
    }
  }
  EXPECT_TRUE(top);
  EXPECT_TRUE(bottom);
}

TEST(D3D11Compositor, CrawlLoopSwitchKeepsFrameMatchedProgramAndKeyAt1080p) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  double tick = 0;
  KeyRig rig([&] { return tick; });
  ASSERT_TRUE(rig.compositor);
  auto plan = [&] (bool key = false) {
    rig.graphics.advanceCrawls();
    auto value = fullRectParticipantPlan("crawl-key", "p-key", 1920, 1080);
    value.graphicsKeyReadback = key;
    rig.graphics.append(value, false);
    return value;
  };
  auto row = [&]() -> const Json& { return rig.graphics.snapshot().get("instances")->asArray().front(); };
  auto waitFor = [&](const auto& ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      rig.render(plan());
      if (ready()) return true;
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < until);
    return false;
  };
  ASSERT_TRUE(rig.command("graphics-template-install", {{"manifest",R"({
    "schemaVersion":1,"templateId":"key-crawl","templateVersion":1,"name":"Crawl","family":"title",
    "canvas":{"width":1920,"height":1080},"bounds":{"width":320,"height":96},"brandTokens":[],
    "fields":[{"id":"crawl-items","type":"string","default":"[\"MMMMMMM\"]","maxLength":4096}],
    "animations":{"in":{"type":"none"},"out":{"type":"none"}},
    "layers":[{"id":"clip","type":"group","x":40,"y":10,"width":100,"height":64,"children":[
      {"id":"crawl","type":"crawl","x":0,"y":0,"width":120,"height":64,"speed":1000,
       "font":"Segoe UI","fontSize":48,"color":"#FFFFFF","items":{"field":"crawl-items"}}]}]
  })"}}));
  ASSERT_TRUE(waitFor([&] {
    const auto& installs = rig.graphics.snapshot().get("templateInstalls")->asArray();
    return !installs.empty() && installs.back().getString("state") == "installed";
  }));
  const auto blank = rig.render(plan());
  const auto background = previewPixelRgba(blank.preview, 4, 4);
  const auto preparationStart = std::chrono::steady_clock::now();
  ASSERT_TRUE(rig.command("graphics-instance-create", {{"scope","global"},{"templateId","key-crawl"},{"templateVersion",1}}));
  ASSERT_TRUE(rig.command("graphics-instance-cue", {{"expectedRevision",1}}));
  ASSERT_TRUE(waitFor([&] { return row().getString("cuePreparation") == "ready"; }));
  rig.graphics.promoteCuedForTake();
  ASSERT_EQ(1., row().getNumber("programRevision"));
  const auto preparationMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - preparationStart).count();
  const auto initial = plan();
  ASSERT_TRUE(initial.layers.back().graphicsPreparedResource && initial.layers.back().graphicsPreparedResource->crawl);
  const double boundary = initial.layers.back().graphicsPreparedResource->crawl->passWidth;

  auto keyed = [&](ProgramFrame& program, GraphicsKeySelection& key) {
    const auto value = plan(true);
    const bool exact = rig.keyed(value, program, key);
    std::printf("[crawl-key] exact=%d program=%dx%d/%lld key=%dx%d/%lld\n", int(exact),
        program.preview.width, program.preview.height, static_cast<long long>(program.frameNumber),
        key.frame.width, key.frame.height, static_cast<long long>(key.frame.frameNumber));
    if (!exact || key.frame.width != 1920 || key.frame.height != 1080 ||
        program.width != 1920 || program.height != 1080 ||
        key.frame.frameNumber != program.frameNumber || !key.frame.bgra) return false;
    const auto& rect = value.layers.back().rect;
    const double left = (rect.x + rect.width * 40. / 320.) * 1920.;
    const double right = (rect.x + rect.width * 140. / 320.) * 1920.;
    const double top = (rect.y + rect.height * 10. / 96.) * 1080.;
    const double bottom = (rect.y + rect.height * 74. / 96.) * 1080.;
    for (int y = 0; y < 1080; ++y)
      for (int x = 0; x < 1920; ++x)
        if ((*key.frame.bgra)[(size_t(y) * 1920 + x) * 4 + 3] > 0 &&
            (x < std::floor(left) || x >= std::ceil(right) || y < std::floor(top) || y >= std::ceil(bottom))) return false;

    // The Program observation is the normal nearest-neighbor 320x180 thumbnail.
    // Sample the matching full-resolution key with the same transform.
    ProgramFramePreviewPixels keyPreview;
    downscaleBgraNearestNeighbor(key.frame.bgra->data(), 1920, 1080, 1920 * 4, keyPreview);
    const auto stats = checkKeyAgainstProgram(keyPreview.bgra, program, background);
    std::printf("[crawl-key] mismatch=%zu opaque=%zu partial=%zu transparent=%zu\n",
        stats.compositingMismatches, stats.opaque, stats.partial, stats.transparent);
    return stats.compositingMismatches == 0 && stats.opaque + stats.partial > 0 &&
        stats.transparent > 320u * 180u / 2;
  };
  tick = 65;
  ProgramFrame first;
  GraphicsKeySelection firstKey;
  ASSERT_TRUE(keyed(first, firstKey));

  ASSERT_TRUE(rig.command("graphics-instance-update", {{"expectedRevision",1},{"target","program"},
      {"fields",Json::Object{{"crawl-items","[\"WWWWWWW\"]"}}}}));
  ASSERT_TRUE(waitFor([&] { return row().getString("preparation") == "ready"; }));
  ASSERT_EQ(1., row().getNumber("programRevision"));
  const auto before = rig.render(plan(true));
  EXPECT_EQ(first.preview.bgra, before.preview.bgra);

  tick = boundary + 65;
  ProgramFrame after;
  GraphicsKeySelection afterKey;
  const auto drawStart = std::chrono::steady_clock::now();
  ASSERT_TRUE(keyed(after, afterKey));
  const auto drawAndReadbackMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStart).count();
  EXPECT_EQ(2., row().getNumber("programRevision"));
  EXPECT_NE(first.preview.bgra, after.preview.bgra);
  EXPECT_NE(*firstKey.frame.bgra, *afterKey.frame.bgra);
  EXPECT_EQ(before.frameNumber + 1, after.frameNumber);
  const auto budget = corevideo::graphics::GraphicsResourceBudget::process().counters();
  std::printf("[crawl-1080p] preparation_ms=%.2f render_and_exact_key_readback_ms=%.2f program=%lld->%lld\n",
      preparationMs, drawAndReadbackMs, static_cast<long long>(before.frameNumber), static_cast<long long>(after.frameNumber));
  std::printf("[crawl-1080p] resident_resources=%zu gpu_bytes=%zu gpu_high_water_bytes=%zu cpu_high_water_bytes=%zu\n",
      static_cast<size_t>(budget.residentResources), static_cast<size_t>(budget.gpuBytes),
      static_cast<size_t>(budget.gpuHighWater), static_cast<size_t>(budget.cpuHighWater));
}

#endif  // COREVIDEO_WITH_D3D11

#if COREVIDEO_STUB
// Review item 8: only a compositor that produces the key declares it, so module
// composition reports ndi-graphics-output omitted on stub/Metal builds.
TEST(StubCompositor, DoesNotDeclareGraphicsKeySupport) {
  auto modules = corevideo::modules::createStubModules();
  ASSERT_NE(modules.compositor, nullptr);
  EXPECT_FALSE(modules.compositor->supportsGraphicsKey());
  corevideo::modules::GraphicsKeySelection selection;
  EXPECT_FALSE(modules.compositor->selectGraphicsKey(1, 0, selection));
}
#endif  // COREVIDEO_STUB
