#include "core/SourcePreviewDemand.h"
// Task 2 (#535 slice 4a, "bus health on air"): the compositors stop painting
// the per-id "pink tile" placeholder and resolve one rule from the layer's
// sourceHealth / dropoutPolicy / sourceDisplayName instead. These tests pin
// that rule on the CPU preview path (fillSyntheticProgramFramePreview, the
// same function the stub compositor's render() calls) so it runs on every
// platform, including the CI stub build. See
// docs/superpowers/plans/2026-09-19-source-bus-slice4a-health-on-air.md
// Global Constraints "One resolution rule".

#include "compositor/CompositorLayout.h"
#include "modules/Interfaces.h"
#include "modules/ProgramFramePreview.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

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

// A full-canvas solid frame, so the centre pixel is unambiguous.
corevideo::modules::VideoFrame makeSolidFrame(const std::string& participantId, uint32_t rgba, int width = 640, int height = 360) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.pixelWidth = width;
  frame.pixelHeight = height;
  frame.pixelStride = width * 4;
  frame.timestampMs = 16;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
  for (size_t i = 0; i < pixels->size(); i += 4) {
    (*pixels)[i + 0] = static_cast<uint8_t>(rgba & 0xff);
    (*pixels)[i + 1] = static_cast<uint8_t>((rgba >> 8) & 0xff);
    (*pixels)[i + 2] = static_cast<uint8_t>((rgba >> 16) & 0xff);
    (*pixels)[i + 3] = static_cast<uint8_t>((rgba >> 24) & 0xff);
  }
  frame.pixels = std::move(pixels);
  return frame;
}

// I-3 (fix round 1): a full-canvas I420 (Zoom-shaped) frame with NO BGRA
// pixels at all — the shape a real stalled Zoom guest carries. Y plane filled
// with a mid value; U/V neutral (128), so the frame decodes to a real,
// non-black picture if drawn.
corevideo::modules::VideoFrame makeI420Frame(const std::string& participantId, int width = 64, int height = 36) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.timestampMs = 16;
  const size_t yLen = static_cast<size_t>(width) * static_cast<size_t>(height);
  const size_t uvLen = (yLen / 4) * 2;
  auto i420 = std::make_shared<std::vector<uint8_t>>(yLen + uvLen, 0);
  std::fill(i420->begin(), i420->begin() + static_cast<std::ptrdiff_t>(yLen), static_cast<uint8_t>(180));
  std::fill(i420->begin() + static_cast<std::ptrdiff_t>(yLen), i420->end(), static_cast<uint8_t>(128));
  frame.i420 = std::move(i420);
  frame.i420Width = width;
  frame.i420Height = height;
  return frame;
}

// One full-canvas layer at rect (0,0,1,1) referencing "capture:a".
corevideo::modules::CompositorRenderPlanLayer makeSourceLayer(const std::string& sourceHealth, const std::string& dropoutPolicy = "hold") {
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = "layer-a";
  layer.kind = "participant-video";
  layer.sourceId = "capture:a";
  layer.participantId = "capture:a";
  layer.order = 0;
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.opacity = 1.f;
  layer.sourceHealth = sourceHealth;
  layer.dropoutPolicy = dropoutPolicy;
  return layer;
}

corevideo::modules::CompositorRenderPlan makePlan(corevideo::modules::CompositorRenderPlanLayer layer) {
  corevideo::modules::CompositorRenderPlan plan;
  plan.renderPlanId = "health-test";
  plan.sceneId = "health-test-scene";
  plan.width = 640;
  plan.height = 360;
  plan.layers.push_back(std::move(layer));
  return plan;
}

uint32_t renderCentrePixel(const corevideo::modules::CompositorRenderPlan& plan, const std::vector<corevideo::modules::VideoFrame>& frames) {
  corevideo::modules::ProgramFramePreviewPixels preview;
  corevideo::modules::ProgramFrame programFrame;
  corevideo::modules::fillSyntheticProgramFramePreview(preview, plan, frames, programFrame);
  return previewPixelRgba(preview, preview.width / 2, preview.height / 2);
}

}  // namespace

TEST(ProgramFramePreviewHealth, NoFrameWarmingDrawsTheWarmingSlate) {
  const auto plan = makePlan(makeSourceLayer("warming"));
  EXPECT_EQ(renderCentrePixel(plan, {}), corevideo::compositor::kWarmingSlateRgba);
}

TEST(ProgramFramePreviewHealth, NoFrameFailedDrawsTheFailedSlate) {
  const auto plan = makePlan(makeSourceLayer("failed"));
  EXPECT_EQ(renderCentrePixel(plan, {}), corevideo::compositor::kFailedSlateRgba);
}

TEST(ProgramFramePreviewHealth, FailedCaptureDrawsSlateEvenWithAHeldFrame) {
  constexpr uint32_t kGreen = 0xff00ff00u;
  const auto frames = std::vector<corevideo::modules::VideoFrame>{makeSolidFrame("capture:a", kGreen)};
  EXPECT_EQ(renderCentrePixel(makePlan(makeSourceLayer("failed", "hold")), frames),
            corevideo::compositor::kFailedSlateRgba);
  EXPECT_EQ(renderCentrePixel(makePlan(makeSourceLayer("failed", "black")), frames),
            corevideo::compositor::kFailedSlateRgba);
}

// R4 (final review, #535 slice 4a): a source with NO content frame at all
// that reads "stalled" (rather than "failed") draws the SAME failed slate —
// an operator has never seen a picture from it either way, so "stalled with
// nothing to hold" is exactly as unidentified as "failed".
TEST(ProgramFramePreviewHealth, NoFrameStalledDrawsTheFailedSlate) {
  const auto plan = makePlan(makeSourceLayer("stalled"));
  EXPECT_EQ(renderCentrePixel(plan, {}), corevideo::compositor::kFailedSlateRgba);
}

TEST(ProgramFramePreviewHealth, NoFrameUnknownHealthDrawsTheWarmingSlateNotAnIdColour) {
  const auto plan = makePlan(makeSourceLayer(""));
  const uint32_t pixel = renderCentrePixel(plan, {});
  EXPECT_EQ(pixel, corevideo::compositor::kWarmingSlateRgba);
  EXPECT_NE(pixel, corevideo::compositor::colorFromParticipantId("capture:a"));
}

TEST(ProgramFramePreviewHealth, StalledWithBlackPolicyDrawsBlackEvenWithAHeldFrame) {
  constexpr uint32_t kGreen = 0xff00ff00u;
  const auto plan = makePlan(makeSourceLayer("stalled", "black"));
  const auto frames = std::vector<corevideo::modules::VideoFrame>{makeSolidFrame("capture:a", kGreen)};
  EXPECT_EQ(renderCentrePixel(plan, frames), corevideo::compositor::kDropoutBlackRgba);
}

TEST(ProgramFramePreviewHealth, StalledWithHoldPolicyDrawsTheHeldFrame) {
  constexpr uint32_t kGreen = 0xff00ff00u;
  const auto plan = makePlan(makeSourceLayer("stalled", "hold"));
  const auto frames = std::vector<corevideo::modules::VideoFrame>{makeSolidFrame("capture:a", kGreen)};
  EXPECT_EQ(renderCentrePixel(plan, frames), kGreen);
}

// I-3 (fix round 1): a stalled I420 (Zoom-shaped) held frame with a black
// dropout policy must draw BLACK, matching D3D11/Metal's frameHasContent()
// (hasPixels() || hasI420()) predicate — not fall through to the warming
// slate because the CPU preview's predicate only checked hasPixels().
TEST(ProgramFramePreviewHealth, StalledI420HeldFrameWithBlackPolicyDrawsBlack) {
  const auto plan = makePlan(makeSourceLayer("stalled", "black"));
  const auto frames = std::vector<corevideo::modules::VideoFrame>{makeI420Frame("capture:a")};
  EXPECT_EQ(renderCentrePixel(plan, frames), corevideo::compositor::kDropoutBlackRgba);
}

TEST(ProgramFramePreviewHealth, MediaLayerUsesTheSameRule) {
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = "layer-media";
  layer.kind = "media-video";
  layer.mediaAssetId = "clip-1";
  layer.order = 0;
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.opacity = 1.f;
  layer.sourceHealth = "failed";
  const auto plan = makePlan(std::move(layer));
  EXPECT_EQ(renderCentrePixel(plan, {}), corevideo::compositor::kFailedSlateRgba);
}

TEST(ProgramFramePreviewHealth, ParticipantExportEventPreservesNativeSourceIncarnation) {
  corevideo::modules::ProgramFrame frame;
  corevideo::modules::ParticipantSharedTexture source;
  source.participantId = "capture:cam";
  source.sharedHandleHex = "0x123400";
  source.width = 1920; source.height = 1080;
  source.sourceEpoch = 17; source.sourceGeneration = 4; source.frameNumber = 3;
  frame.participantSharedTextures.push_back(source);
  const auto events = corevideo::modules::participantSharedTextureEvents(frame);
  ASSERT_EQ(events.size(), 1u);
  ASSERT_NE(events[0].get("sourceEpoch"), nullptr);
  EXPECT_EQ(events[0].get("sourceEpoch")->asNumber(), 17);
  ASSERT_NE(events[0].get("sourceGeneration"), nullptr);
  EXPECT_EQ(events[0].get("sourceGeneration")->asNumber(), 4);
  EXPECT_EQ(events[0].get("participantId")->asString(), "capture:cam");
}

// Task 6 (#1421), CPU twin of TilesGpuPicture.AParticipantLayerPartlyOffFrameDrawsOnlyItsVisiblePart:
// a Smart move slides a tile past the frame edge. Layer rect {-0.25,0,0.5,0.5}:
// only the left quarter, top half is visible, and it must show the source's
// right (green) half. Red there means the layer was squeezed into the visible
// box; anything right of it or below it means a wrap or a spill.
TEST(ProgramFramePreviewHealth, AParticipantLayerPartlyOffFrameDrawsOnlyItsVisiblePart) {
  corevideo::modules::CompositorRenderPlanLayer background;
  background.layerId = "background"; background.kind = "tiles-background"; background.order = 0;
  background.rect = {0.f, 0.f, 1.f, 1.f}; background.opacity = 1.f;
  background.hasFillColor = true; background.fillColor = "#000000";
  auto tile = makeSourceLayer("producing");
  tile.layerId = "take-out:tile:capture:a"; tile.order = 1; tile.fitMode = "stretch";
  tile.rect = {-0.25f, 0.f, 0.5f, 0.5f};
  auto plan = makePlan(background);
  plan.layers.push_back(tile);

  auto frame = makeSolidFrame("capture:a", 0xff00ff00u, 64, 64);
  auto pixels = std::make_shared<std::vector<uint8_t>>(*frame.pixels);
  for (int y = 0; y < 64; ++y) for (int x = 0; x < 32; ++x) {
    const size_t at = (static_cast<size_t>(y) * 64 + x) * 4;
    (*pixels)[at + 0] = 0; (*pixels)[at + 1] = 0; (*pixels)[at + 2] = 255;  // BGRA red, left half
  }
  frame.pixels = std::move(pixels);

  corevideo::modules::ProgramFramePreviewPixels preview;
  corevideo::modules::ProgramFrame programFrame;
  corevideo::modules::fillSyntheticProgramFramePreview(preview, plan, {frame}, programFrame);
  ASSERT_GT(preview.width, 0);
  ASSERT_GT(preview.height, 0);
  const auto pixelAt = [&](float nx, float ny) {
    return previewPixelRgba(preview, static_cast<int>(nx * preview.width), static_cast<int>(ny * preview.height));
  };
  for (const float nx : {0.02f, 0.125f, 0.23f}) {
    EXPECT_EQ(pixelAt(nx, 0.25f), 0xff00ff00u) << "x=" << nx << ": the visible part is the source's right half";
  }
  for (const auto& p : std::vector<std::pair<float, float>>{{0.28f, 0.25f}, {0.6f, 0.25f}, {0.99f, 0.25f},
                                                             {0.125f, 0.75f}, {0.99f, 0.75f}}) {
    EXPECT_EQ(pixelAt(p.first, p.second) & 0x00ffffffu, 0u) << "x=" << p.first << " y=" << p.second;
  }
}

TEST(SourcePreviewDemand, InactiveByDefaultAndStopsOnExplicitReleaseOrExpiredConsumerLease) {
  corevideo::core::SourcePreviewDemand demand;
  const auto start = corevideo::core::SourcePreviewDemand::Clock::now();
  EXPECT_FALSE(demand.active(start));
  demand.set(true, start);
  EXPECT_TRUE(demand.active(start + std::chrono::seconds(2)));
  EXPECT_FALSE(demand.active(start + std::chrono::seconds(3)));
  demand.set(true, start + std::chrono::seconds(2));
  EXPECT_TRUE(demand.active(start + std::chrono::seconds(4)));
  demand.set(false, start + std::chrono::seconds(4));
  EXPECT_FALSE(demand.active(start + std::chrono::seconds(4)));
}
