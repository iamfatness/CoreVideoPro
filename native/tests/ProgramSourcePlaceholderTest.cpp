// #1562 (owner report 2026-12-24 16:20): a source Program cannot draw is a
// labelled placeholder on Program, never an unlabelled empty box. These run on
// the portable CPU Program path (fillSyntheticProgramFramePreview, the function
// the stub compositor's render() draws Program with), so the CI stub gate runs
// them on every platform. The D3D11 Program/Preview pixel twins live in
// IsolatedMonitorPixelTest.cpp (ProgramPlaceholderPixels.*).

#include "compositor/CompositorLayout.h"
#include "compositor/ProgramSourcePlaceholder.h"
#include "modules/Interfaces.h"
#include "modules/ProgramFramePreview.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace {
using corevideo::compositor::clearProgramSourcePreparationFaultsForTest;
using corevideo::compositor::setProgramSourcePreparationFaultForTest;
using corevideo::modules::CompositorRenderPlan;
using corevideo::modules::CompositorRenderPlanLayer;
using corevideo::modules::ProgramFrame;
using corevideo::modules::ProgramFramePreviewPixels;
using corevideo::modules::VideoFrame;

constexpr uint32_t kBackground = 0xff2050a0u;
constexpr uint32_t kGuest = 0xff30c060u;

struct FaultReset {
  ~FaultReset() { clearProgramSourcePreparationFaultsForTest(); }
};

uint32_t pixelAt(const ProgramFramePreviewPixels& preview, int x, int y) {
  x = std::clamp(x, 0, preview.width - 1);
  y = std::clamp(y, 0, preview.height - 1);
  const size_t at = (static_cast<size_t>(y) * preview.width + x) * 4;
  return (uint32_t(preview.bgra[at + 3]) << 24) | (uint32_t(preview.bgra[at + 2]) << 16) |
         (uint32_t(preview.bgra[at + 1]) << 8) | preview.bgra[at];
}

VideoFrame solid(const std::string& id, uint32_t argb) {
  VideoFrame frame;
  frame.participantId = id;
  frame.width = frame.naturalWidth = frame.pixelWidth = 64;
  frame.height = frame.naturalHeight = frame.pixelHeight = 36;
  frame.pixelStride = 64 * 4;
  frame.sourceEpoch = 1;
  frame.frameId = 1;
  auto bytes = std::make_shared<std::vector<uint8_t>>(64 * 36 * 4);
  for (size_t i = 0; i < bytes->size(); i += 4) {
    (*bytes)[i] = argb & 0xff; (*bytes)[i + 1] = (argb >> 8) & 0xff;
    (*bytes)[i + 2] = (argb >> 16) & 0xff; (*bytes)[i + 3] = 0xff;
  }
  frame.pixels = bytes;
  return frame;
}

// A Tiles-shaped scene: a full-canvas background clip under one guest tile in
// the right half.
CompositorRenderPlan tilesPlan() {
  CompositorRenderPlan plan;
  plan.renderPlanId = "placeholder";
  plan.width = 640;
  plan.height = 360;
  CompositorRenderPlanLayer background;
  background.layerId = "background:clip"; background.kind = "media";
  background.mediaAssetId = "clip"; background.sourceId = "media:clip";
  background.mediaAssetName = "Earth loop";
  background.order = 0; background.rect = {0, 0, 1, 1}; background.borderStyle = "none";
  background.fitMode = "stretch";
  plan.layers.push_back(background);
  CompositorRenderPlanLayer tile;
  tile.layerId = "tile:zoom:7"; tile.kind = "participant-video";
  tile.participantId = tile.sourceId = "zoom:7"; tile.sourceDisplayName = "Ana Silva";
  tile.order = 1; tile.rect = {.5f, 0, .5f, 1}; tile.borderStyle = "none";
  tile.fitMode = "stretch";
  plan.layers.push_back(tile);
  return plan;
}

ProgramFramePreviewPixels renderProgram(const CompositorRenderPlan& plan, const std::vector<VideoFrame>& frames) {
  ProgramFramePreviewPixels preview;
  ProgramFrame frame;
  frame.width = plan.width; frame.height = plan.height;
  corevideo::modules::fillSyntheticProgramFramePreview(preview, plan, frames, frame);
  return preview;
}

// Pixels in the placeholder label band (bottom 8% of the layer, its left 90%)
// that differ from `expected`.
int labelPixelsUnlike(const ProgramFramePreviewPixels& preview, float layerX, float layerW, uint32_t expected) {
  int unlike = 0;
  const int top = static_cast<int>(preview.height * 0.93f);
  const int left = static_cast<int>(preview.width * layerX) + 1;
  const int right = static_cast<int>(preview.width * (layerX + layerW * 0.9f));
  for (int y = top; y < preview.height; ++y)
    for (int x = left; x < right; ++x)
      if (pixelAt(preview, x, y) != expected) ++unlike;
  return unlike;
}
}  // namespace

TEST(ProgramSourcePlaceholder, LabelIsTheSourceNameAndAStatus) {
  EXPECT_EQ(corevideo::compositor::programPlaceholderLabel("Ana Silva"), "Ana Silva \xC2\xB7 No picture");
  EXPECT_EQ(corevideo::compositor::programPlaceholderLabel(""), "No picture");
}

TEST(ProgramSourcePlaceholder, FaultSeamIsInertUntilArmedAndNamesOnlyItsSource) {
  FaultReset reset;
  EXPECT_FALSE(corevideo::compositor::programSourcePreparationFaultArmed());
  setProgramSourcePreparationFaultForTest("zoom:7", true);
  EXPECT_TRUE(corevideo::compositor::programSourcePreparationFaultArmed());
  EXPECT_TRUE(corevideo::compositor::programSourcePreparationFaultFor("zoom:7"));
  EXPECT_FALSE(corevideo::compositor::programSourcePreparationFaultFor("zoom:8"));
  setProgramSourcePreparationFaultForTest("zoom:7", false);
  EXPECT_FALSE(corevideo::compositor::programSourcePreparationFaultArmed());
}

TEST(ProgramSourcePlaceholder, ForcedPreparationFailureShowsALabelledPlaceholderAndRecoveryRemovesIt) {
  FaultReset reset;
  const auto plan = tilesPlan();
  const std::vector<VideoFrame> frames{solid("media:clip", kBackground), solid("zoom:7", kGuest)};

  const auto healthy = renderProgram(plan, frames);
  ASSERT_GT(healthy.width, 0);
  EXPECT_EQ(pixelAt(healthy, healthy.width * 3 / 4, healthy.height / 2), kGuest);
  EXPECT_EQ(pixelAt(healthy, healthy.width / 4, healthy.height / 2), kBackground);
  EXPECT_EQ(labelPixelsUnlike(healthy, .5f, .5f, kGuest), 0);

  // The guest's preparation fails on Program: its tile is the slate plus a
  // name label, and the background still draws.
  setProgramSourcePreparationFaultForTest("zoom:7", true);
  const auto failed = renderProgram(plan, frames);
  EXPECT_EQ(pixelAt(failed, failed.width * 3 / 4, failed.height / 2), corevideo::compositor::kWarmingSlateRgba);
  EXPECT_EQ(pixelAt(failed, failed.width / 4, failed.height / 2), kBackground);
  EXPECT_GT(labelPixelsUnlike(failed, .5f, .5f, corevideo::compositor::kWarmingSlateRgba), 0)
      << "the placeholder must carry its label";
  EXPECT_EQ(labelPixelsUnlike(failed, 0.f, .45f, kBackground), 0) << "only the failed layer changes";

  // Both sources fail (the 2026-12-24 picture): no background, every box labelled.
  setProgramSourcePreparationFaultForTest("media:clip", true);
  const auto both = renderProgram(plan, frames);
  EXPECT_EQ(pixelAt(both, both.width / 4, both.height / 2), corevideo::compositor::kWarmingSlateRgba);
  EXPECT_GT(labelPixelsUnlike(both, 0.f, .45f, corevideo::compositor::kWarmingSlateRgba), 0);

  // Recovery: the first frame the sources draw removes the placeholder.
  clearProgramSourcePreparationFaultsForTest();
  const auto recovered = renderProgram(plan, frames);
  EXPECT_EQ(pixelAt(recovered, recovered.width * 3 / 4, recovered.height / 2), kGuest);
  EXPECT_EQ(labelPixelsUnlike(recovered, .5f, .5f, kGuest), 0);
  EXPECT_EQ(labelPixelsUnlike(recovered, 0.f, .45f, kBackground), 0);
}

TEST(ProgramSourcePlaceholder, ALayerWithNoFrameIsLabelled) {
  const auto plan = tilesPlan();
  const auto program = renderProgram(plan, {solid("media:clip", kBackground)});
  EXPECT_EQ(pixelAt(program, program.width * 3 / 4, program.height / 2), corevideo::compositor::kWarmingSlateRgba);
  EXPECT_GT(labelPixelsUnlike(program, .5f, .5f, corevideo::compositor::kWarmingSlateRgba), 0);
}

TEST(ProgramSourcePlaceholder, BlackDropoutPolicyStaysBlackAndSourcelessLayersStayPlain) {
  auto plan = tilesPlan();
  plan.layers[1].sourceHealth = "stalled";
  plan.layers[1].dropoutPolicy = "black";
  CompositorRenderPlanLayer fill;
  fill.layerId = "tiles-bg"; fill.kind = "participant-video"; fill.hasFillColor = true;
  fill.fillColor = "#102030"; fill.order = 2; fill.rect = {0, 0, .25f, .25f}; fill.borderStyle = "none";
  plan.layers.push_back(fill);
  const auto program = renderProgram(plan, {solid("media:clip", kBackground), solid("zoom:7", kGuest)});
  EXPECT_EQ(pixelAt(program, program.width * 3 / 4, program.height / 2), corevideo::compositor::kDropoutBlackRgba);
  EXPECT_EQ(labelPixelsUnlike(program, .5f, .5f, corevideo::compositor::kDropoutBlackRgba), 0);
  EXPECT_EQ(pixelAt(program, program.width / 10, program.height / 10), 0xff102030u);
}
