#include "core/ProgramBlackout.h"
#include "core/MediaCore.h"
#include "modules/ProgramFramePreview.h"
#include <gtest/gtest.h>
#include <algorithm>

using namespace corevideo;
TEST(ProgramBlackout, ReversesFromCurrentOpacityAndRepeatedSetDoesNotRestart) {
  core::ProgramBlackout fade;
  fade.set(true); fade.advance(150);
  EXPECT_NEAR(fade.opacity(), .5f, .001f);
  fade.set(true); fade.advance(150);
  EXPECT_EQ(fade.opacity(), 1.f);
  fade.set(false); fade.advance(150);
  EXPECT_NEAR(fade.opacity(), .5f, .001f);
  fade.set(true); fade.advance(150);
  EXPECT_NEAR(fade.opacity(), .75f, .001f);
  fade.advance(150); EXPECT_EQ(fade.opacity(), 1.f);
  fade.set(false); fade.advance(300); EXPECT_EQ(fade.opacity(), 0.f);
}
// The first Program frame rendered after each change is published (the outputs drill's
// FTB on/off edge); a repeated set() is no change, and later frames do not move it.
TEST(ProgramBlackout, RecordsTheFirstFrameRenderedAfterEachChange) {
  core::ProgramBlackout fade;
  fade.noteRendered(10);
  EXPECT_EQ(fade.changeFrame(), 0) << "no change yet";
  fade.set(true);
  fade.noteRendered(100);
  EXPECT_EQ(fade.changeFrame(), 100);
  fade.noteRendered(101);
  EXPECT_EQ(fade.changeFrame(), 100) << "the first frame after the change, not the latest";
  fade.set(true);  // idempotent retry: not a change
  fade.noteRendered(120);
  EXPECT_EQ(fade.changeFrame(), 100);
  fade.set(false);
  fade.noteRendered(0);  // an unnumbered frame never counts
  EXPECT_EQ(fade.changeFrame(), 100);
  fade.noteRendered(150);
  EXPECT_EQ(fade.changeFrame(), 150);
}
TEST(ProgramBlackout, CoversAllGraphicsAndIgnoresSceneGrade) {
  core::ProgramBlackout fade; fade.set(true, 0);
  modules::CompositorRenderPlan plan;
  modules::CompositorRenderPlanLayer graphic;
  graphic.layerId = "global-graphic"; graphic.order = 200000;
  plan.layers.push_back(graphic); fade.append(plan);
  ASSERT_EQ(plan.layers.size(), 2u);
  const auto& black = plan.layers.back();
  EXPECT_GT(black.order, graphic.order); EXPECT_EQ(black.opacity, 1.f);
  EXPECT_TRUE(black.hasColorGrade); EXPECT_EQ(black.fillColor, "#000000");
  EXPECT_EQ(black.rect.width, 1.f); EXPECT_EQ(black.rect.height, 1.f);
}
TEST(ProgramBlackout, CorePersistsBlackAcrossSceneTakeAndReportsState) {
  core::MediaCore core;
  auto command = [](const char* text) { return *rpc::Json::parse(text); };
  core.applyCommands({command(R"({"type":"program-blackout","enabled":true,"durationMs":0})")});
  core.applyCommands({command(R"({"type":"begin-take-transition","mode":"cut"})"),
                     command(R"({"type":"load-scene-graph","sceneId":"new-scene","routes":[],"tiles":{"layerId":"test-wall","members":[]}})")});
  auto state = core.sessionState();
  ASSERT_TRUE(state.get("programBlackout"));
  EXPECT_TRUE(state.get("programBlackout")->asBool());
  EXPECT_EQ(state.getNumber("programBlackoutOpacity"), 1);
  ASSERT_TRUE(state.get("programBlackoutChangeFrame")) << "the snapshot publishes the change frame";
  ASSERT_FALSE(core.lastRenderPlanForTest().layers.empty());
  EXPECT_EQ(core.lastRenderPlanForTest().layers.back().layerId, "program-fade-to-black");
  core.applyCommands({command(R"({"type":"program-blackout","enabled":false,"durationMs":0})")});
  state = core.sessionState();
  EXPECT_FALSE(state.get("programBlackout")->asBool());
  EXPECT_EQ(state.getNumber("programBlackoutOpacity"), 0);
}
// Owner bug (1.3.0): "the fade to black needs to be over everything, the
// graphics are over it". The blackout was appended last with order INT_MAX,
// but sortCompositorRenderPlan ranks a layer's SEMANTIC depth (overlay 2500,
// lower third 3000) before its order, and the black layer (a sourceless fill)
// ranked as plain video (1000): every graphic drew over the black. Both
// compositors and the CPU preview draw in this sorted order.
TEST(ProgramBlackout, SortedPlanDrawsTheBlackOverEveryGraphicKind) {
  core::ProgramBlackout fade; fade.set(true, 0);
  modules::CompositorRenderPlan plan;
  plan.layers.push_back({"camera", "participant-video", "zoom:camera", "camera", 0, {0, 0, 1, 1}, 1});
  modules::CompositorRenderPlanLayer graphic;  // a native graphics instance layer
  graphic.layerId = "graphics:featured"; graphic.kind = "overlay"; graphic.order = 5;
  graphic.hasOverlayContent = true; graphic.graphicsInstanceId = "featured";
  plan.layers.push_back(graphic);
  modules::CompositorRenderPlanLayer lowerThird = graphic;
  lowerThird.layerId = "overlay:lower-third"; lowerThird.graphicsInstanceId.clear(); lowerThird.order = 6;
  plan.layers.push_back(lowerThird);
  modules::CompositorRenderPlanLayer caption = graphic;
  caption.layerId = "caption"; caption.overlay.isCaption = true; caption.order = 7;
  plan.layers.push_back(caption);
  fade.append(plan);
  const auto sorted = modules::sortCompositorRenderPlan(plan);
  ASSERT_EQ(sorted.layers.size(), 5u);
  EXPECT_EQ(sorted.layers.back().layerId, "program-fade-to-black");
  EXPECT_TRUE(sorted.layers.back().programBlackout);
}

// The multiview's cold-start PGM cell re-prefixes every Program layer id
// ("multiview-pgm:program-fade-to-black") and the multiview plan is sorted the
// same way, so the black is recognised by its flag, never by its id: it must
// still draw over the PGM cell's graphics.
TEST(ProgramBlackout, RemappedBlackStillDrawsOverGraphics) {
  core::ProgramBlackout fade; fade.set(true, 0);
  modules::CompositorRenderPlan program;
  modules::CompositorRenderPlanLayer graphic;
  graphic.layerId = "graphics:featured"; graphic.kind = "overlay"; graphic.hasOverlayContent = true;
  program.layers.push_back(graphic);
  fade.append(program);
  modules::CompositorRenderPlan multiview;
  int order = 0;
  for (const auto& src : program.layers) {
    auto layer = src;
    layer.layerId = "multiview-pgm:" + src.layerId;
    layer.order = order++;
    multiview.layers.push_back(layer);
  }
  const auto sorted = modules::sortCompositorRenderPlan(multiview);
  EXPECT_EQ(sorted.layers.back().layerId, "multiview-pgm:program-fade-to-black");
}

// Smart move (#1421, spec 5.5): Fade To Black pressed mid-move covers it (the
// black is appended after the transition), and the move completes underneath.
TEST(ProgramBlackout, FadeToBlackCoversASmartMove) {
  core::MediaCore core;
  auto command = [](const char* text) { return *rpc::Json::parse(text); };
  const auto isTakeLayer = [](const modules::CompositorRenderPlanLayer& layer) {
    return layer.layerId.rfind("take-", 0) == 0;
  };
  (void)core.applyCommands({command(R"({"type":"load-scene-graph","sceneId":"wall-a","routes":[],
      "tiles":{"layerId":"tiles:wall-a","members":[],"style":{"backgroundColor":"#101418"}}})")});
  (void)core.applyCommands({command(R"({"type":"begin-take-transition","operationId":"ftb-move","revision":1,
                                  "mode":"smart-move","durationMs":300})"),
                      command(R"({"type":"load-scene-graph","sceneId":"wall-b","routes":[],
      "tiles":{"layerId":"tiles:wall-b","members":[],"rect":{"x":0,"y":0,"w":0.5,"h":0.5},
               "style":{"backgroundColor":"#101418"}}})")});
  for (int tick = 0; tick < 3; ++tick) (void)core.applyCommands({});
  ASSERT_EQ(core.sessionState().get("takeTransition")->getString("phase"), "moving");

  (void)core.applyCommands({command(R"({"type":"program-blackout","enabled":true,"durationMs":0})")});
  const auto plan = core.lastRenderPlanForTest();
  ASSERT_TRUE(std::any_of(plan.layers.begin(), plan.layers.end(), isTakeLayer))
      << "fixture: the FTB frame is not a Smart move frame";
  ASSERT_FALSE(plan.layers.empty());
  const auto& black = plan.layers.back();
  EXPECT_EQ(black.layerId, "program-fade-to-black");
  EXPECT_TRUE(black.programBlackout);
  for (const auto& layer : plan.layers) {
    if (isTakeLayer(layer)) EXPECT_LT(layer.order, black.order) << layer.layerId << " is above the black";
  }
  const auto sorted = modules::sortCompositorRenderPlan(plan);
  EXPECT_EQ(sorted.layers.back().layerId, "program-fade-to-black") << "a take layer draws over the black";

  bool settled = false;
  for (int tick = 0; tick < 60 && !settled; ++tick) {
    (void)core.applyCommands({});
    settled = core.sessionState().get("takeTransition")->getString("phase") == "settled";
  }
  ASSERT_TRUE(settled) << "the move did not reach Settle under the black";
  (void)core.applyCommands({});
  const auto after = core.lastRenderPlanForTest();
  EXPECT_FALSE(std::any_of(after.layers.begin(), after.layers.end(), isTakeLayer));
  ASSERT_FALSE(after.layers.empty());
  EXPECT_EQ(after.layers.back().layerId, "program-fade-to-black");
}
