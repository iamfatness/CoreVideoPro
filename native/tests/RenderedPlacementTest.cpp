// CVP Remote framing from the Preview tile: the snapshot reports where the core DREW each video
// layer of the last Preview and Program plans (previewPlacement / programPlacement), layout-placed
// routes and Tiles members included, so a remote page never re-derives the layout.
#include "core/MediaCore.h"
#include "core/RenderedPlacement.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <string>

namespace {
using corevideo::rpc::Json;
using corevideo::modules::CompositorRenderPlan;
using corevideo::modules::CompositorRenderPlanLayer;

Json::Object fixedRoute(const std::string& id, const std::string& participant) {
  // No rect: the core's layout places it (gridCell), exactly what an authored-box reader cannot see.
  return Json::Object{{"routeId", id}, {"mode", "fixed"}, {"participantId", participant}};
}

const Json* box(const Json& placement, const std::string& layerId) {
  for (const auto& b : placement.get("boxes")->asArray())
    if (b.getString("layerId") == layerId) return &b;
  return nullptr;
}
}  // namespace

TEST(RenderedPlacement, PreviewReportsTheLayoutPlacedBoxesOfTheBuiltPlan) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  {
    const auto state = core.sessionState();
    ASSERT_NE(state.get("previewPlacement"), nullptr) << "always present";
    ASSERT_NE(state.get("programPlacement"), nullptr) << "always present";
    EXPECT_TRUE(state.get("previewPlacement")->get("boxes")->asArray().empty());
  }
  (void)core.applyCommands(Json::Array{
      Json::Object{{"type", "load-scene-graph"}, {"sceneId", "pgm"}, {"routes", Json::Array{fixedRoute("p0", "101")}}},
      Json::Object{{"type", "set-preview-scene"}, {"sceneId", "pvw"},
                   {"routes", Json::Array{fixedRoute("a", "102"), fixedRoute("b", "103")}}},
  });
  (void)core.applyCommands(Json::Array{});  // a render tick builds the Preview plan
  const auto state = core.sessionState();
  const auto& placement = *state.get("previewPlacement");
  EXPECT_EQ(placement.getString("sceneId"), "pvw");
  const auto* a = box(placement, "route:a");
  const auto* b = box(placement, "route:b");
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(a->getString("sourceId"), "zoom:102");
  // Two layout-placed routes: the core's two-column grid, side by side.
  EXPECT_LT(a->get("x")->asNumber(), b->get("x")->asNumber());
  EXPECT_GT(a->get("w")->asNumber(), 0.0);
  EXPECT_LT(a->get("w")->asNumber(), 0.5);
  EXPECT_EQ(box(placement, "route:p0"), nullptr) << "never the Program guest";

  (void)core.applyCommands(Json::Array{
      Json::Object{{"type", "set-preview-scene"}, {"sceneId", "empty"}, {"routes", Json::Array{}}}});
  (void)core.applyCommands(Json::Array{});
  EXPECT_TRUE(core.sessionState().get("previewPlacement")->get("boxes")->asArray().empty());
}

TEST(RenderedPlacement, CarriesRectOrderAndCropAndRewritesInPlace) {
  CompositorRenderPlan plan;
  plan.sceneId = "wall";
  CompositorRenderPlanLayer tile{"tile:zoom:5", "participant-video", "zoom:5", "5", 7};
  tile.rect = {0.1f, 0.2f, 0.3f, 0.4f};
  tile.sourceCropLeftPercent = 12.f;
  tile.sourceCropRightPercent = 8.f;
  plan.layers.push_back(tile);
  CompositorRenderPlanLayer glow{"tiles-glow:zoom:5", "tiles-glow", "", "", 1};
  plan.layers.push_back(glow);  // decoration, no picture to frame

  corevideo::core::RenderedPlacement placement;
  placement.publish(plan);
  ASSERT_EQ(placement.size(), 1u);
  EXPECT_EQ(placement.at(0).layerId, "tile:zoom:5");
  EXPECT_EQ(placement.at(0).order, 7);
  EXPECT_NEAR(placement.at(0).cropLeftPercent, 12.0, 1e-6);
  const auto json = placement.json();
  EXPECT_EQ(json.getString("sceneId"), "wall");
  const auto& only = json.get("boxes")->asArray().at(0);
  EXPECT_NEAR(only.get("x")->asNumber(), 0.1, 1e-6);
  EXPECT_NEAR(only.get("h")->asNumber(), 0.4, 1e-6);
  EXPECT_NEAR(only.get("cropRightPercent")->asNumber(), 8.0, 1e-6);

  plan.layers[0].rect.x = 0.5f;
  placement.publish(plan);
  EXPECT_EQ(placement.size(), 1u) << "republishing rewrites, never appends";
  EXPECT_NEAR(placement.at(0).x, 0.5, 1e-6);
  plan.layers.clear();
  placement.publish(plan);
  EXPECT_EQ(placement.size(), 0u);
  placement.invalidate();
  EXPECT_TRUE(placement.sceneId().empty());
}
