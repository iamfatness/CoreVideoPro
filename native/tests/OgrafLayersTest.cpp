// OGraf lane 2 Task 6: OGraf targets rank above CVP's own graphics and below
// Fade to black, and the graphics key carries them (spec §8.3).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/GraphicsKeyPixels.h"
#include "modules/ProgramFramePreview.h"
#include "ograf/OgrafLayers.h"

#include <string>
#include <vector>

namespace {
using corevideo::modules::CompositorRenderPlan;
using corevideo::modules::CompositorRenderPlanLayer;
namespace ograf = corevideo::ograf;

CompositorRenderPlanLayer layer(const std::string& id, const std::string& kind, int order) {
  CompositorRenderPlanLayer l;
  l.layerId = l.sourceId = id;
  l.kind = kind;
  l.order = order;
  return l;
}
}  // namespace

TEST(OgrafLayers, OgrafDrawsAboveDesignerGraphicsAndBelowFadeToBlack) {
  CompositorRenderPlan plan;
  auto ftb = layer("ftb", "video", 0);
  ftb.programBlackout = true;
  plan.layers.push_back(ftb);
  std::vector<CompositorRenderPlanLayer> ografLayers;
  ograf::appendOgrafLayers(ografLayers, "program", {"program-2", "program-1", "preview-1"}, 1920, 1080);
  ASSERT_EQ(ografLayers.size(), 2u);
  for (auto& l : ografLayers) plan.layers.push_back(l);
  auto designer = layer("designer", "overlay", 9);
  designer.graphicsInstanceId = "g1";
  designer.hasOverlayContent = true;
  plan.layers.push_back(designer);
  plan.layers.push_back(layer("lower", "overlay lower-third", 50));
  plan.layers.push_back(layer("video", "video", 0));
  const auto sorted = corevideo::modules::sortCompositorRenderPlan(plan);
  std::vector<std::string> ids;
  for (const auto& l : sorted.layers) ids.push_back(l.layerId);
  const std::vector<std::string> expected = {"video", "designer", "lower", "ograf:program-1", "ograf:program-2", "ftb"};
  EXPECT_TRUE(ids == expected);
  EXPECT_EQ(ografLayers[0].participantId, "ograf:program-2");
  EXPECT_EQ(ografLayers[0].rect.width, 1.f);
  EXPECT_EQ(ografLayers[0].borderStyle, "none");
}

TEST(OgrafLayers, GraphicsKeySelectsOgraf) {
  std::vector<CompositorRenderPlanLayer> layers;
  ograf::appendOgrafLayers(layers, "program", {"program-1"}, 1920, 1080);
  ASSERT_EQ(layers.size(), 1u);
  EXPECT_TRUE(corevideo::modules::graphicsKeyLayerSelected(layers[0]));
  EXPECT_FALSE(corevideo::modules::graphicsKeyLayerSelected(layer("video", "video", 0)));
}
