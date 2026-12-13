#include "core/MediaCore.h"
#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomEngineClient.h"
#include "modules/ZoomShareFrameKey.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"
#include "compositor/TilesPinnedLayout.h"
#include "core/ComApartmentLifetime.h"
#include "MonitorTestMode.h"
#include "compositor/TilesPlanAnimation.h"
#include "compositor/CompositorLayout.h"
#include "graphics/GraphicsPreparedResource.h"
#include "ColdCutClipFixture.h"

#include <gtest/gtest.h>

#if COREVIDEO_WITH_METAL
#include "MetalGradeTestSupport.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <chrono>
#include <map>
#include <thread>
#include <utility>
#include <vector>

namespace {

using corevideo::core::MediaCore;

TEST(TilesWorkspace, WallBoundsOpacityAndAuthoredLayerOrderReachThePlan) {
  MediaCore core;
  const auto command = corevideo::rpc::Json::parse(R"({"type":"load-scene-graph","sceneId":"panel","routes":[{"routeId":"logo","mode":"fixed","participantId":"99","zIndex":512,"rect":{"x":0,"y":0,"width":0.2,"height":0.2}}],"tiles":{"layerId":"tiles:panel","order":256,"rect":{"x":0.1,"y":0.2,"w":0.8,"h":0.6},"opacity":0.625,"transparentBackground":true,"members":["zoom:42"],"style":{"backgroundColor":"#000000"}}})");
  ASSERT_TRUE(command.has_value());core.applyCommands({*command});
  core.setTilesMemberFrameAgesForTest({{"zoom:42",true,0}});
  const auto& plan = core.lastRenderPlanForTest();
  const auto background = std::find_if(plan.layers.begin(),plan.layers.end(),[](const auto& l){return l.kind=="tiles-background";});
  const auto tile = std::find_if(plan.layers.begin(),plan.layers.end(),[](const auto& l){return l.layerId=="tile:zoom:42";});
  const auto logo = std::find_if(plan.layers.begin(),plan.layers.end(),[](const auto& l){return l.layerId=="route:logo";});
  ASSERT_NE(background,plan.layers.end());ASSERT_NE(tile,plan.layers.end());ASSERT_NE(logo,plan.layers.end());
  EXPECT_EQ(background->fillColor,"#00000000");EXPECT_EQ(background->opacity,0.625f);EXPECT_EQ(tile->opacity,0.625f);
  EXPECT_GE(tile->rect.x,0.1f);EXPECT_GE(tile->rect.y,0.2f);EXPECT_LE(tile->rect.x+tile->rect.width,0.90001f);
  EXPECT_GT(logo->order,tile->order);EXPECT_EQ(logo->order,512);
}

TEST(TilesWorkspace, HiddenWallNeverTriggersUnrelatedSourceFallback) {
  MediaCore core;
  auto command=corevideo::rpc::Json::parse(R"({"type":"load-scene-graph","sceneId":"hidden","routes":[],"tiles":{"layerId":"tiles:hidden","opacity":0,"members":[],"transparentBackground":true}})");
  ASSERT_TRUE(command.has_value());core.applyCommands({*command});
  const auto& plan=core.lastRenderPlanForTest();
  ASSERT_EQ(plan.layers.size(),1u);EXPECT_EQ(plan.layers[0].opacity,0.f);EXPECT_EQ(plan.layers[0].kind,"tiles-background");
}

TEST(TilesWorkspace, ExplicitCameraInstancesDoNotStealTheSameGuestsWallSlot) {
  MediaCore core;
  auto command=corevideo::rpc::Json::parse(R"({"type":"load-scene-graph","sceneId":"panel","routes":[{"routeId":"pip","mode":"fixed","participantId":"42","workspaceAuthored":true,"zIndex":256,"rect":{"x":0.7,"y":0.7,"width":0.3,"height":0.3}},{"routeId":"copy","mode":"fixed","participantId":"42","workspaceAuthored":true,"zIndex":512,"rect":{"x":0,"y":0,"width":0.2,"height":0.2}}],"tiles":{"layerId":"tiles:panel","members":["zoom:42"]}})");
  ASSERT_TRUE(command.has_value());(void)core.applyCommands({*command});
  core.setTilesMemberFrameAgesForTest({{"zoom:42",true,0}});
  const auto& plan=core.lastRenderPlanForTest();
  EXPECT_EQ(std::count_if(plan.layers.begin(),plan.layers.end(),[](const auto& l){return l.kind=="participant-video";}),3);
  EXPECT_TRUE(std::none_of(plan.layers.begin(),plan.layers.end(),[](const auto& l){return l.layerId.rfind("route:",0)==0 && l.opacity==0.f;}));
}

int countLayersOfKind(const corevideo::modules::CompositorRenderPlan& plan,
                      const std::string& kind) {
  return static_cast<int>(std::count_if(
      plan.layers.begin(), plan.layers.end(),
      [&](const auto& layer) { return layer.kind == kind; }));
}

const corevideo::modules::CompositorRenderPlanLayer* findLayer(
    const corevideo::modules::CompositorRenderPlan& plan, const std::string& layerId) {
  for (const auto& layer : plan.layers) {
    if (layer.layerId == layerId) {
      return &layer;
    }
  }
  return nullptr;
}

// Build the command with the Json::Object/Json::Array literal pattern used
// throughout MediaCoreCommandTest.cpp. Json has no .set(), and Json::parse
// returns std::optional<Json> — see the API facts in Global Constraints.
void loadWall(MediaCore& core, const std::vector<std::string>& members, bool manual = false) {
  corevideo::rpc::Json::Array memberJson;
  for (const auto& member : members) {
    memberJson.push_back(corevideo::rpc::Json{member});
  }
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{"s"}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
          {"tiles", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"layerId", corevideo::rpc::Json{"tiles:s"}},
              {"members", corevideo::rpc::Json{memberJson}},
              {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"fillMode", corevideo::rpc::Json{manual ? "manual" : "auto"}},
                  {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}}}}}});
}

// Same shape as loadWall(), but the scene ALSO carries a media background — the
// SuperSource backdrop an operator sets on the scene.
void loadWallWithSceneBackground(MediaCore& core, const std::vector<std::string>& members) {
  corevideo::rpc::Json::Array memberJson;
  for (const auto& member : members) {
    memberJson.push_back(corevideo::rpc::Json{member});
  }
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{"s"}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
          {"background", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"mediaAssetId", corevideo::rpc::Json{"bg-1"}},
              {"mediaAssetName", corevideo::rpc::Json{"Backdrop"}},
              {"mediaAssetKind", corevideo::rpc::Json{"image"}},
              {"mediaAssetPath", corevideo::rpc::Json{"C:/backdrops/stage.png"}}}}},
          {"tiles", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"layerId", corevideo::rpc::Json{"tiles:s"}},
              {"members", corevideo::rpc::Json{memberJson}},
              {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}}}}}});
}

// Same shape as loadWall(), but the scene ALSO carries ordinary routes. Used
// to characterise the routes+wall interleave (see the test below); the shell
// no longer produces this shape (BuildProductionSyncContext serializes an
// empty route list for a gallery scene, by construction), but the core wire
// accepts it from anything, so the behaviour is pinned rather than latent.
void loadWallWithRoutes(MediaCore& core,
                        const std::vector<std::string>& members,
                        const std::vector<int>& routeZIndexes) {
  corevideo::rpc::Json::Array memberJson;
  for (const auto& member : members) {
    memberJson.push_back(corevideo::rpc::Json{member});
  }
  corevideo::rpc::Json::Array routeJson;
  for (size_t i = 0; i < routeZIndexes.size(); ++i) {
    routeJson.push_back(corevideo::rpc::Json{corevideo::rpc::Json::Object{
        {"routeId", corevideo::rpc::Json{"r" + std::to_string(i)}},
        {"mode", corevideo::rpc::Json{"fixed"}},
        {"participantId", corevideo::rpc::Json{"route-p" + std::to_string(i)}},
        {"zIndex", corevideo::rpc::Json{static_cast<double>(routeZIndexes[i])}},
        // hasRect is what makes the core honour zIndex as the layer order
        // (buildRenderPlanForScene: `if (route.hasRect) layer.order = route.zIndex`).
        {"rect", corevideo::rpc::Json{corevideo::rpc::Json::Object{
            {"x", corevideo::rpc::Json{0.0}},
            {"y", corevideo::rpc::Json{0.0}},
            {"width", corevideo::rpc::Json{0.5}},
            {"height", corevideo::rpc::Json{0.5}}}}}}});
  }
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{"s"}},
          {"routes", corevideo::rpc::Json{routeJson}},
          {"tiles", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"layerId", corevideo::rpc::Json{"tiles:s"}},
              {"members", corevideo::rpc::Json{memberJson}},
              {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}}}}}});
}

// Captures what the core actually handed the compositor on the last render
// tick — BOTH the render plan and how many video frames the gather produced.
//
// `MediaCore::lastRenderPlan_` (lastRenderPlanForTest) is deliberately cached
// ONLY while a PROGRAM wall is configured, so it cannot answer "what does a
// no-wall scene's plan look like" or "did the frame gather actually produce
// frames" at all. This stub answers both from the real production tick,
// without adding a test-only seam to MediaCore.
class RecordingCompositor final : public corevideo::modules::ICompositor {
 public:
  std::string rendererName() const override { return "recording-test"; }

  corevideo::modules::ProgramFrame render(
      const corevideo::modules::CompositorRenderPlan& renderPlan,
      const std::vector<corevideo::modules::VideoFrame>& frames) override {
    lastPlan = renderPlan;
    lastFrameCount = frames.size();
    lastFrameIds.clear();
    for (const auto& frame : frames) {
      if (frame.hasContent()) lastFrameIds.push_back(frame.participantId);
    }
    ++renderCount;
    corevideo::modules::ProgramFrame frame;
    frame.width = renderPlan.width;
    frame.height = renderPlan.height;
    frame.layerCount = static_cast<int>(renderPlan.layers.size());
    frame.frameNumber = renderCount;
    frame.renderPlanId = renderPlan.renderPlanId;
    frame.renderer = "recording-test";
    frame.health = "live";
    // As SceneTieCompositor does: every graphics preparation is ready at once.
    if (graphicsInstances) {
      for (const auto& layer : renderPlan.graphicsPreparations) {
        auto resource = std::make_shared<corevideo::graphics::GraphicsPreparedResource>();
        resource->native = std::make_shared<int>(1);
        frame.graphicsFacts.push_back({layer.graphicsInstanceId, layer.graphicsRevision, "ready", "", resource});
      }
    }
    return frame;
  }

  // The PREVIEW bus's own composite (the "third composite"), which the core
  // runs only when hasPreviewScene() says the preview scene has a layer.
  // Recording it here proves a wall-only preview scene actually COMPOSITES,
  // rather than trusting the `previewScene.composite` telemetry that reports
  // the same predicate.
  corevideo::modules::ProgramFrameSharedTexture renderPreview(
      const corevideo::modules::CompositorRenderPlan& renderPlan,
      const std::vector<corevideo::modules::VideoFrame>&) override {
    lastPreviewPlan = renderPlan;
    ++previewRenderCount;
    return {};
  }

  corevideo::modules::ProgramFrameSharedTexture renderMultiview(
      const corevideo::modules::CompositorRenderPlan& renderPlan,
      const std::vector<corevideo::modules::VideoFrame>&) override {
    lastMultiviewPlan = renderPlan;
    return {};
  }

  // Off unless a test drives native graphics instances (Smart move Clear).
  bool supportsGraphicsInstances() const override { return graphicsInstances; }
  bool graphicsInstances = false;

  corevideo::modules::CompositorRenderPlan lastPlan;
  corevideo::modules::CompositorRenderPlan lastPreviewPlan;
  corevideo::modules::CompositorRenderPlan lastMultiviewPlan;
  size_t lastFrameCount = 0;
  std::vector<std::string> lastFrameIds;  // content frames handed to the last Program render
  int64_t renderCount = 0;
  int64_t previewRenderCount = 0;
};

// C1 fix vehicle: a capture device that is ALWAYS connected and delivers a
// real-pixel frame keyed "capture:frozen-1" every poll, with a controllable
// frameId. Used by the I4 test to reproduce the frozen-but-subscribed-guest
// defect against the REAL production tick (not the {}-frames test seam),
// exactly the way a stalled UVC/SDI capture card would: pollVideoFrames still
// returns a frame every tick (the device never disappears), but the payload
// never changes.
class FrozenFrameIdCaptureDevice final : public corevideo::modules::ICaptureDevice {
 public:
  std::vector<corevideo::modules::CaptureDeviceInfo> enumerate() const override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> selectInput(const std::string&,
                                                                  const std::string&) override {
    return {};
  }
  std::vector<corevideo::modules::CaptureDeviceInfo> setAudioSyncOffset(const std::string&, int) override {
    return {};
  }
  std::vector<corevideo::modules::CaptureDeviceInfo> connect(const std::string&) override { return {}; }

  void captureVideoTick(int64_t timestampMs) override {
    corevideo::modules::VideoFrame frame;
    frame.participantId = "capture:frozen-1";
    frame.width = frame.naturalWidth = frame.pixelWidth = 64;
    frame.height = frame.naturalHeight = frame.pixelHeight = 64;
    frame.pixelStride = 64 * 4;
    // Re-stamped with the CURRENT tick's clock every poll — exactly what
    // every real producer in this codebase does (ZoomEngineRuntime.cpp, the
    // capture adapters), even when re-serving a held/frozen frame. This is
    // the part of the defect that made the OLD (timestampMs-based) age
    // computation always read ~0.
    frame.timestampMs = timestampMs;
    // NEVER advances — the frozen-guest scenario I4 exists to catch.
    frame.frameId = 1;
    frame.pixels = pixels_;
    replaceVideo({std::move(frame)});
  }

 private:
  std::shared_ptr<const std::vector<uint8_t>> pixels_ =
      std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, 128);
};

// #1074 review: a Zoom participant on the SOURCE BUS (kind "zoom", bare
// participant id, exactly what syncZoomParticipantSources registers), so a
// real render tick runs the production frameId-age gather AND the bus's own
// on-air stall clock. advance(): a new frameId every poll. freeze(): the same
// frameId re-served, the stalled-uplink shape. gone(): no frame at all, the
// video-off / departure shape.
class ControllableZoomSource final : public corevideo::core::ISource {
 public:
  explicit ControllableZoomSource(std::string pid, uint32_t rgba = 0x80808080) {
    descriptor_.sourceId = std::move(pid);
    descriptor_.kind = "zoom";
    descriptor_.width = descriptor_.height = 2;
    descriptor_.hasVideo = true;
    setPicture(rgba);
  }
  void setPicture(uint32_t rgba) {
    auto pixels = std::make_shared<std::vector<uint8_t>>(16);
    for (size_t i = 0; i < pixels->size(); i += 4) {
      (*pixels)[i] = static_cast<uint8_t>(rgba);
      (*pixels)[i + 1] = static_cast<uint8_t>(rgba >> 8);
      (*pixels)[i + 2] = static_cast<uint8_t>(rgba >> 16);
      (*pixels)[i + 3] = static_cast<uint8_t>(rgba >> 24);
    }
    pixels_ = std::move(pixels);
  }
  void advance() { mode_ = Mode::Advance; }
  void freeze() { mode_ = Mode::Freeze; }
  void gone() { mode_ = Mode::Gone; }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override {
    corevideo::core::SourceTick tick;
    tick.health = corevideo::core::SourceHealth::Producing;
    if (mode_ == Mode::Gone) return tick;
    if (mode_ == Mode::Advance) ++frameId_;
    corevideo::modules::VideoFrame frame;
    frame.participantId = descriptor_.sourceId;
    frame.frameId = frameId_;
    frame.width = frame.naturalWidth = frame.pixelWidth = 2;
    frame.height = frame.naturalHeight = frame.pixelHeight = 2;
    frame.pixelStride = 8;
    frame.pixels = pixels_;
    tick.video.push_back(std::move(frame));
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }

 private:
  enum class Mode { Advance, Freeze, Gone };
  corevideo::core::SourceDescriptor descriptor_;
  Mode mode_ = Mode::Advance;
  int64_t frameId_ = 0;
  std::shared_ptr<const std::vector<uint8_t>> pixels_ = std::make_shared<const std::vector<uint8_t>>(16, 128);
};

// The render tick's synthetic clock at the stub core's default 60 fps:
// frameIntervalMs = round(1000 / 60) = 17 (MediaCore::renderSyntheticTick).
constexpr int64_t kTickMs = 17;

// A square source in a pinned widescreen tile must crop vertically. Its
// rectangle leaves enough space around it to detect a spill in either cell.
struct TilesStudioFixture {
  using Json = corevideo::rpc::Json;

  TilesStudioFixture() {
    auto modules = corevideo::modules::createStubModules();
    auto recorder = std::make_unique<RecordingCompositor>();
    compositor = recorder.get();
    modules.compositor = std::move(recorder);
    core = std::make_unique<MediaCore>(std::move(modules));
    core->useZoomSourcesForTest({std::make_shared<ControllableZoomSource>("42")});
    (void)core->applyCommands({Json::Object{{"type", "configure-multiviewer"}, {"layoutMode", "pgmPvwTop"}}});
  }

  Json wallCommand(const char* type, const char* sceneId, const char* wallId) {
    auto wall = Json::parse(R"({"members":["zoom:42"],"transparentBackground":true,
      "style":{"borderShape":"square","borderThickness":0},
      "overrides":{"zoom:42":{"rect":{"x":0.25,"y":0.25,"w":0.5,"h":0.5}}}})");
    auto tiles = wall->asObject();
    tiles["layerId"] = wallId;
    return Json::Object{{"type", type}, {"sceneId", sceneId}, {"tiles", std::move(tiles)}};
  }

  void showSameCleanWallOnBothBuses() {
    (void)core->applyCommands({wallCommand("load-scene-graph", "pgm", "tiles:pgm"),
                               wallCommand("set-preview-scene", "pvw", "tiles:pvw")});
  }

  RecordingCompositor* compositor = nullptr;
  std::unique_ptr<MediaCore> core;
};

}  // namespace

TEST(TilesStudioTest, CleanVideoUsesTileBoundsAsItsClipInBothCells) {
  TilesStudioFixture fixture;
  fixture.showSameCleanWallOnBothBuses();

  for (const char* id : {"multiview-pgm:tile:zoom:42", "multiview-pvw:tile:zoom:42"}) {
    const auto* tile = findLayer(fixture.compositor->lastMultiviewPlan, id);
    ASSERT_NE(tile, nullptr) << id;
    EXPECT_EQ(tile->fitMode, "fill");
    ASSERT_TRUE(tile->hasClipRect);
    EXPECT_NEAR(tile->clipRect.x, tile->rect.x, 1e-6f) << id;
    EXPECT_NEAR(tile->clipRect.y, tile->rect.y, 1e-6f) << id;
    EXPECT_NEAR(tile->clipRect.width, tile->rect.width, 1e-6f) << id;
    EXPECT_NEAR(tile->clipRect.height, tile->rect.height, 1e-6f) << id;
  }
}

TEST(TilesStudioTest, ProgramCellClipsTheIncomingTileToTheWipeReveal) {
  TilesStudioFixture fixture;
  (void)fixture.core->applyCommands({fixture.wallCommand("load-scene-graph", "old", "tiles:old")});
  (void)fixture.core->applyCommands({TilesStudioFixture::Json::Object{{"type", "begin-take-transition"}, {"mode", "wipe"},
                                          {"direction", "left-to-right"}, {"durationMs", 1000}},
                             fixture.wallCommand("load-scene-graph", "new", "tiles:new")});
  for (int tick = 0; tick < 24; ++tick) (void)fixture.core->applyCommands({});

  const auto* tile = findLayer(fixture.compositor->lastMultiviewPlan, "multiview-pgm:take-in:tile:zoom:42");
  ASSERT_NE(tile, nullptr);
  ASSERT_TRUE(tile->hasClipRect);
  EXPECT_NEAR(tile->clipRect.x, tile->rect.x, 1e-6f);
  EXPECT_NEAR(tile->clipRect.y, tile->rect.y, 1e-6f);
  EXPECT_GT(tile->clipRect.width, 0.f);
  EXPECT_LT(tile->clipRect.width, tile->rect.width);
  EXPECT_NEAR(tile->clipRect.height, tile->rect.height, 1e-6f);
}

TEST(TilesStudioTest, PreviewCellUsesItsSceneGradeAndKeepsAnExplicitLayerGrade) {
  TilesStudioFixture fixture;
  const auto preview = TilesStudioFixture::Json::parse(R"({"type":"set-preview-scene","sceneId":"pvw",
    "colorGrade":{"exposure":-0.75},"routes":[
      {"routeId":"inherited","mode":"fixed","participantId":"42"},
      {"routeId":"explicit","mode":"fixed","participantId":"43","colorGrade":{"exposure":0.25}}
    ]})");
  ASSERT_TRUE(preview.has_value());
  (void)fixture.core->applyCommands({TilesStudioFixture::Json::Object{{"type", "set-color-grade"}, {"exposure", 0.5}}, *preview});

  const auto& multiview = fixture.compositor->lastMultiviewPlan;
  EXPECT_NEAR(multiview.colorGrade.exposure, 0.5f, 1e-6f);
  const auto* inherited = findLayer(multiview, "multiview-pvw:route:inherited");
  ASSERT_NE(inherited, nullptr);
  EXPECT_NEAR(inherited->hasColorGrade ? inherited->colorGrade.exposure : multiview.colorGrade.exposure, -0.75f, 1e-6f);
  const auto* explicitGrade = findLayer(multiview, "multiview-pvw:route:explicit");
  ASSERT_NE(explicitGrade, nullptr);
  EXPECT_NEAR(explicitGrade->hasColorGrade ? explicitGrade->colorGrade.exposure : multiview.colorGrade.exposure, 0.25f, 1e-6f);
}

#if COREVIDEO_WITH_METAL
TEST(TilesStudioTest, CleanVideoLeavesTheGuttersClearOnMetal) {
  TilesStudioFixture fixture;
  fixture.showSameCleanWallOnBothBuses();
  METAL_GRADE_OR_SKIP(metal);
  const auto frame = metal_grade_test::bgraFrame("42", 64, 64, 255, 255, 255);
  const auto& plan = fixture.compositor->lastMultiviewPlan;
  const auto rendered = metal->renderMultiview(plan, {frame});
  ASSERT_NE(rendered.iosurfaceId, 0u);
  for (const char* id : {"multiview-pgm:tile:zoom:42", "multiview-pvw:tile:zoom:42"}) {
    const auto* tile = findLayer(plan, id);
    ASSERT_NE(tile, nullptr) << id;
    const float x = tile->rect.x + 0.5f * tile->rect.width;
    const auto middle = metal_grade_test::surfacePixel(rendered.iosurfaceId, x, tile->rect.y + 0.5f * tile->rect.height);
    const auto gutter = metal_grade_test::surfacePixel(rendered.iosurfaceId, x, tile->rect.y - 0.15f * tile->rect.height);
    EXPECT_GT(middle[0], 240) << id << " should contain the white source (blue=" << middle[0] << ')';
    EXPECT_GE(gutter[0], 0) << id << " should have readable pixels";
    EXPECT_LT(gutter[0], 40) << id << " gutter should remain clear (blue=" << gutter[0] << ')';
  }
}
#endif

TEST(TilesRenderPlan, EachAdmittedMemberBecomesOneTileLayer) {
  MediaCore core; loadWall(core, {"zoom:1", "zoom:2", "zoom:3"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}, {"zoom:3", true, 0}});

  const auto plan = core.lastRenderPlanForTest();
  EXPECT_EQ(countLayersOfKind(plan, "participant-video"), 3);
  ASSERT_NE(findLayer(plan, "tile:zoom:2"), nullptr);
  EXPECT_EQ(findLayer(plan, "tile:zoom:2")->sourceId, "zoom:2");

  // Review fix: assert the EXACT layer id set, not just a count — a count
  // alone cannot distinguish "3 tiles + nothing else" from "3 tiles + 2
  // leaked legacy-fallback layers" (the interleave C2 fixed elsewhere), so
  // the wall's interaction with the rest of the plan is actually under test.
  std::vector<std::string> layerIds;
  for (const auto& layer : plan.layers) {
    layerIds.push_back(layer.layerId);
  }
  std::sort(layerIds.begin(), layerIds.end());
  const std::vector<std::string> expected = {"tile:zoom:1", "tile:zoom:2", "tile:zoom:3", "tiles-bg:tiles:s"};
  EXPECT_EQ(layerIds, expected);
}

TEST(TilesRenderPlan, ManualSlotsRetainGeometryAcrossMissingAndReturningSources) {
  MediaCore core;
  loadWall(core, {"zoom:1", "", "zoom:3"}, true);
  ASSERT_EQ(core.tilesLayerForTest().members.size(), 3u);
  EXPECT_TRUE(core.tilesLayerForTest().members[1].empty());
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:3", true, 0}});
  const auto before = core.lastRenderPlanForTest();
  ASSERT_NE(findLayer(before, "tile:zoom:3"), nullptr);
  const auto original = findLayer(before, "tile:zoom:3")->rect;
  core.setTilesMemberFrameAgesForTest({{"zoom:1", false, 0}, {"zoom:3", true, 0}, {"zoom:unassigned", true, 0}});
  const auto missing = core.lastRenderPlanForTest();
  EXPECT_EQ(countLayersOfKind(missing, "participant-video"), 1);
  ASSERT_NE(findLayer(missing, "tile:zoom:3"), nullptr);
  EXPECT_EQ(findLayer(missing, "tile:zoom:3")->rect.x, original.x);
  EXPECT_EQ(findLayer(missing, "tile:zoom:3")->rect.width, original.width);
  EXPECT_EQ(findLayer(missing, "tile:zoom:3")->rect.y, original.y);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:3", true, 0}});
  const auto returned = core.lastRenderPlanForTest();
  EXPECT_EQ(countLayersOfKind(returned, "participant-video"), 2);
  EXPECT_EQ(findLayer(returned, "tile:zoom:3")->rect.x, original.x);
}

TEST(TilesRenderPlan, PinnedHostAndMultiplePinsLeaveNonOverlappingGridSpace) {
  using corevideo::compositor::tilesLargestFreeRect;
  const auto besideHost = tilesLargestFreeRect({{0, 0, .4f, 1}});
  EXPECT_EQ(besideHost.x, .4f);
  EXPECT_EQ(besideHost.width, .6f);
  const auto betweenPins = tilesLargestFreeRect({{0, 0, .25f, 1}, {.75f, 0, .25f, 1}});
  EXPECT_EQ(betweenPins.x, .25f);
  EXPECT_EQ(betweenPins.width, .5f);
  EXPECT_EQ(betweenPins.height, 1.f);
  const auto full = tilesLargestFreeRect({{0, 0, 1, 1}});
  EXPECT_EQ(full.width * full.height, 0.f);
}

TEST(TilesRenderPlan, OverridesAndLiveBackgroundReachRenderedPlanWithoutReplacingMissingSources) {
  MediaCore core;
  const auto command = corevideo::rpc::Json::parse(R"({"type":"load-scene-graph","sceneId":"pinned","routes":[],
    "tiles":{"layerId":"tiles:pinned","members":["zoom:1","zoom:2"],
      "style":{"backgroundSourceId":"zoom:background","backgroundColor":"#123456","animateLayout":true,"animationDurationMs":800,
        "borderShape":"rounded","borderThickness":8,"borderColor":"#FF0000","cornerRadius":24,
        "glowSize":16,"glowColor":"#00FF00","glowIntensity":50,"glowSoftness":75},
      "overrides":{"zoom:1":{"rect":{"x":0,"y":0,"w":0.4,"h":1},"cropLeftPercent":10,"cropRightPercent":20,"z":3}}}})");
  ASSERT_TRUE(command.has_value());
  core.applyCommands(corevideo::rpc::Json::Array{*command});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}, {"zoom:background", true, 0}});
  const auto plan = core.lastRenderPlanForTest();
  const auto* host = findLayer(plan, "tile:zoom:1");
  const auto* guest = findLayer(plan, "tile:zoom:2");
  const auto* background = findLayer(plan, "tiles-source-bg:tiles:pinned");
  ASSERT_NE(host, nullptr); ASSERT_NE(guest, nullptr); ASSERT_NE(background, nullptr);
  EXPECT_EQ(host->rect.width, .4f);
  EXPECT_TRUE(guest->rect.x >= host->rect.x + host->rect.width);
  EXPECT_EQ(host->sourceCropLeftPercent, 10.f);
  EXPECT_EQ(host->sourceCropRightPercent, 20.f);
  ASSERT_TRUE(host->tilesDecoration.enabled);
  EXPECT_EQ(host->tilesDecoration.borderWidth, 8.f);
  EXPECT_EQ(host->tilesDecoration.radius, 24.f);
  EXPECT_EQ(host->tilesDecoration.borderColor, "#FF0000");
  EXPECT_EQ(host->tilesDecoration.glowSize, 16.f);
  EXPECT_EQ(host->tilesDecoration.glowColor, "#00FF00");
  EXPECT_EQ(host->tilesDecoration.glowIntensity, .5f);
  EXPECT_EQ(host->tilesDecoration.glowSoftness, .75f);
  const auto* halo = findLayer(plan, "tiles-glow:zoom:1");
  ASSERT_NE(halo, nullptr);
  EXPECT_TRUE(halo->tilesDecoration.glowPass);
  EXPECT_TRUE(halo->order < host->order && halo->order < guest->order);
  EXPECT_EQ(halo->rect.width, host->rect.width);
  EXPECT_EQ(halo->tilesDecoration.radius, host->tilesDecoration.radius);
  EXPECT_TRUE(background->order < host->order);
  EXPECT_EQ(background->participantId, "background");
  EXPECT_TRUE(core.tilesLayerForTest().style.animateLayout);
  EXPECT_EQ(core.tilesLayerForTest().style.animationDurationMs, 800);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tiles-source-bg:tiles:pinned"), nullptr);
}

TEST(TilesRenderPlan, TheWallDrawsABackgroundBeneathEveryTile) {
  MediaCore core; loadWall(core, {"zoom:1"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});

  const auto plan = core.lastRenderPlanForTest();
  const auto* background = findLayer(plan, "tiles-bg:tiles:s");
  ASSERT_NE(background, nullptr);
  EXPECT_EQ(background->kind, "tiles-background");
  // Review fix (I5): borderColor is NEVER read as a fill by either compositor
  // path — it feeds ONLY computeBorderFraming, and with borderStyle="none"/
  // thickness 0 nothing draws; a layer with no matching frame instead renders
  // the compositor's default mid-grey placeholder. Asserting against
  // borderColor was a tautology that could not fail even with the wrong
  // pixels landing on PROGRAM. hasFillColor/fillColor are the fields both the
  // D3D11 resolveLayers() branch and the CPU buildProgramFramePreview()
  // branch actually read for a deliberately sourceless solid layer.
  EXPECT_TRUE(background->hasFillColor);
  EXPECT_EQ(background->fillColor, "#101418");
  for (const auto& layer : plan.layers) {
    if (layer.kind == "participant-video") {
      EXPECT_LT(background->order, layer.order);
    }
  }
}

// Fill, never letterbox — a wall of mixed cameras stays even because tiles crop
// their sides rather than growing bars.
TEST(TilesRenderPlan, EveryTileFillsRatherThanFits) {
  MediaCore core; loadWall(core, {"zoom:1", "zoom:2"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});

  for (const auto& layer : core.lastRenderPlanForTest().layers) {
    if (layer.kind == "participant-video") {
      EXPECT_EQ(layer.fitMode, "fill");
    }
  }
}

// T1 ships no styling: a border here would composite chrome into PROGRAM, the
// virtual camera, and every recording. T2 adds it deliberately.
TEST(TilesRenderPlan, TilesDoNotDoubleApplyGenericSceneBorders) {
  MediaCore core; loadWall(core, {"zoom:1"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});

  for (const auto& layer : core.lastRenderPlanForTest().layers) {
    if (layer.kind == "participant-video") {
      EXPECT_EQ(layer.borderStyle, "none");
      EXPECT_NEAR(layer.borderThickness, 0.f, 1e-6f);
    }
  }
}

// #1074: a member stalled past the HOLD window leaves the wall and the wall
// reflows. (Before #1074 this happened at kTilesStaleFrameMs; the live show of
// 2026-10-31 showed that every 1.5 to 3 s uplink stall emptied a slot.)
TEST(TilesRenderPlan, AMemberStalledPastTheHoldWindowIsNotDrawnAndTheWallReflows) {
  MediaCore core; loadWall(core, {"zoom:1", "zoom:2"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});
  const auto twoUp = core.lastRenderPlanForTest();
  const float pairedWidth = findLayer(twoUp, "tile:zoom:1")->rect.width;

  core.setTilesMemberFrameAgesForTest(
      {{"zoom:1", true, 0}, {"zoom:2", true, corevideo::compositor::kTilesHoldWindowMs + 1}});
  const auto soloPlan = core.lastRenderPlanForTest();

  EXPECT_EQ(countLayersOfKind(soloPlan, "participant-video"), 1);
  EXPECT_GT(findLayer(soloPlan, "tile:zoom:1")->rect.width, pairedWidth);
}

// #1074: inside the hold window the stale member KEEPS its slot (no reflow,
// same rect) and the plan labels it held. The compositor shows the slot's
// last picture or black per the source's dropout policy, exactly as it does
// for any layer whose frame is present but stale; nothing is fabricated.
TEST(TilesRenderPlan, AStaleMemberInsideTheHoldWindowKeepsItsSlotAndIsLabelledHeld) {
  MediaCore core; loadWall(core, {"zoom:1", "zoom:2"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});
  const auto twoUp = core.lastRenderPlanForTest();
  const auto pairedRect = findLayer(twoUp, "tile:zoom:2")->rect;
  ASSERT_FALSE(findLayer(twoUp, "tile:zoom:2")->tilesHeld);

  core.setTilesMemberFrameAgesForTest(
      {{"zoom:1", true, 0}, {"zoom:2", true, corevideo::compositor::kTilesStaleFrameMs + 1}});
  const auto heldPlan = core.lastRenderPlanForTest();

  EXPECT_EQ(countLayersOfKind(heldPlan, "participant-video"), 2);
  const auto* held = findLayer(heldPlan, "tile:zoom:2");
  ASSERT_NE(held, nullptr) << "a stale member inside the hold window must stay on the wall";
  EXPECT_TRUE(held->tilesHeld);
  EXPECT_FALSE(findLayer(heldPlan, "tile:zoom:1")->tilesHeld);
  EXPECT_EQ(held->rect.x, pairedRect.x);
  EXPECT_EQ(held->rect.width, pairedRect.width);

  // The snapshot says so too: this is what a show sampler and the shell read.
  const auto snapshot = core.sessionState();  // keep the Json alive: get() returns a pointer into it
  const auto* tiles = snapshot.get("tiles");
  ASSERT_NE(tiles, nullptr);
  EXPECT_EQ(tiles->getNumber("heldCount"), 1.0);
  EXPECT_EQ(tiles->getNumber("staleAfterMs"), static_cast<double>(corevideo::compositor::kTilesStaleFrameMs));
  EXPECT_EQ(tiles->getNumber("holdWindowMs"), static_cast<double>(corevideo::compositor::kTilesHoldWindowMs));
  const auto& members = tiles->get("members")->asArray();
  ASSERT_EQ(members.size(), 2u);
  EXPECT_EQ(members[0].getString("sourceId"), "zoom:1");
  EXPECT_FALSE(members[0].get("held")->asBool(true));
  EXPECT_EQ(members[1].getString("sourceId"), "zoom:2");
  EXPECT_TRUE(members[1].get("held")->asBool(false));

  // One new frame clears the label without any reflow.
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});
  EXPECT_FALSE(findLayer(core.lastRenderPlanForTest(), "tile:zoom:2")->tilesHeld);
  const auto recovered = core.sessionState();
  EXPECT_EQ(recovered.get("tiles")->getNumber("heldCount", -1), 0.0);
}

// Whole-branch review fix: this test used to call `loadWall(core, {})` and read
// lastRenderPlanForTest(). An empty-members tiles node fails MediaCore's
// `tilesLayer_.present && !tilesLayer_.members.empty()` assignment gate, so
// lastRenderPlan_ was never written and the test inspected a DEFAULT-CONSTRUCTED
// plan — zero tiles-background layers is true of an empty struct, so it could
// not fail for any reason. It now drives a real no-wall scene WITH routes
// through the production tick and reads the plan the compositor was actually
// handed, so both halves of "leaves the ordinary route plan untouched" are
// genuinely asserted.
// #478 R2 (review finding 2): the core used to bind a follow-speaker route to
// videoFrames[routeIndex] — ordered by subscription uuid, not by who is talking — so
// a full-screen speaker scene showed whichever source sorted first. It now binds the
// DIRECTED speaker. The stub Zoom session directs "operator-1"; the frame gather
// lists "guest-1" FIRST, so the old positional binding shows the wrong person.
namespace {
class TwoGuestZoomSource final : public corevideo::core::ISource {
 public:
  TwoGuestZoomSource() { init(); }
  explicit TwoGuestZoomSource(std::vector<std::string> ids) : ids_(std::move(ids)) { init(); }
  // #1071: the frozen-but-subscribed Zoom guest (I4): frames keep arriving
  // every poll with an UNCHANGED frameId, exactly how a stalled SDK stream
  // presents. Distinguishable from a frozen local source by the admission rule
  // (tilesMemberAgesOut): a Zoom member ages out, a local one does not.
  void freeze() { frozen_ = true; }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override {
    corevideo::core::SourceTick tick;
    tick.health = corevideo::core::SourceHealth::Producing;
    if (!frozen_ || frameId_ == 0) ++frameId_;  // a frozen source still delivered ONE real frame
    for (const auto& participantId : ids_) {
      corevideo::modules::VideoFrame frame;
      frame.participantId = participantId;
      frame.width = frame.height = frame.i420Width = frame.i420Height = 2;
      frame.frameId = frameId_;
      frame.i420 = std::make_shared<const std::vector<std::uint8_t>>(6, 128);
      tick.video.push_back(std::move(frame));
    }
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }

 private:
  void init() {
    descriptor_.sourceId = "two-guest-zoom";
    descriptor_.kind = "zoom-slate";
    descriptor_.hasVideo = true;
  }
  corevideo::core::SourceDescriptor descriptor_;
  std::vector<std::string> ids_{"guest-1", "operator-1"};
  std::int64_t frameId_ = 0;
  bool frozen_ = false;
};

corevideo::rpc::Json::Array followSpeakerScene() {
  return corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{"speaker"}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{
              corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"routeId", corevideo::rpc::Json{"follow"}},
                  {"mode", corevideo::rpc::Json{"active-speaker"}}}}}}}}}};
}

void expectEmptyFollowLayer(const corevideo::modules::CompositorRenderPlan& plan) {
  const auto* layer = findLayer(plan, "route:follow");
  ASSERT_NE(layer, nullptr) << "the layer must still exist (an empty plan is NOT 'draw nothing')";
  EXPECT_TRUE(layer->participantId.empty()) << "bound '" << layer->participantId << "'";
  EXPECT_TRUE(layer->sourceId.empty());
  EXPECT_TRUE(layer->hasFillColor);
  EXPECT_EQ(layer->fillColor, "#00000000");
  EXPECT_EQ(layer->opacity, 0.f);
}
}  // namespace

// #478 N2: the directed speaker has NO frame this tick (they left, or were dropped
// from the sources mid-talk and their video retired). Binding them painted a
// slab on Program (the bus-health slate today, #535 slice 4a; the pink
// colorFromParticipantId tile before that); the positional fallback would show
// a random source. The layer renders EMPTY instead.
TEST(TilesRenderPlan, AFollowSpeakerRouteWhoseSpeakerHasNoFrameRendersEmptyNotASlab) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<TwoGuestZoomSource>(std::vector<std::string>{"guest-1"})});
  (void)core.joinZoom(corevideo::rpc::Json::Object{});  // directs "operator-1", who has no frame

  (void)core.applyCommands(followSpeakerScene());
  core.renderDisplayTick();
  expectEmptyFollowLayer(compositor->lastPlan);
}

// #478 N2: leaving the meeting forgets the held speaker, even when a frame under the
// same id is still in the gather (Zoom reuses per-meeting user ids).
TEST(TilesRenderPlan, LeavingTheMeetingForgetsTheFollowRoutesHeldSpeaker) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<TwoGuestZoomSource>()});
  (void)core.joinZoom(corevideo::rpc::Json::Object{});
  (void)core.applyCommands(followSpeakerScene());
  core.renderDisplayTick();
  const auto* bound = findLayer(compositor->lastPlan, "route:follow");
  ASSERT_NE(bound, nullptr);
  ASSERT_EQ(bound->participantId, "operator-1");

  (void)core.leaveZoom();
  core.renderDisplayTick();
  expectEmptyFollowLayer(compositor->lastPlan);
}

TEST(TilesRenderPlan, AFollowSpeakerRouteShowsTheDirectedSpeakerNotTheFirstFrame) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<TwoGuestZoomSource>()});
  (void)core.joinZoom(corevideo::rpc::Json::Object{});
  ASSERT_EQ(core.zoomSnapshot().getString("activeSpeakerId"), "operator-1");

  (void)core.applyCommands(followSpeakerScene());
  core.renderDisplayTick();

  const auto* layer = findLayer(compositor->lastPlan, "route:follow");
  ASSERT_NE(layer, nullptr);
  EXPECT_EQ(layer->participantId, "operator-1");
  EXPECT_EQ(layer->sourceId, "zoom:operator-1");
}

TEST(TilesRenderPlan, NoTilesLayerLeavesTheOrdinaryRoutePlanUntouched) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));

  // A scene with routes and NO tiles node at all.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{"no-wall"}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{
              corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"routeId", corevideo::rpc::Json{"r0"}},
                  {"mode", corevideo::rpc::Json{"fixed"}},
                  {"participantId", corevideo::rpc::Json{"p-1"}}}},
              corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"routeId", corevideo::rpc::Json{"r1"}},
                  {"mode", corevideo::rpc::Json{"fixed"}},
                  {"participantId", corevideo::rpc::Json{"p-2"}}}}}}}}}});

  const auto& plan = compositor->lastPlan;
  ASSERT_GE(compositor->renderCount, 1) << "no render tick ran — nothing was under test";
  EXPECT_EQ(countLayersOfKind(plan, "tiles-background"), 0);
  // The ordinary route plan is present and UNTOUCHED — that is the half a
  // default-constructed plan could never have shown.
  ASSERT_NE(findLayer(plan, "route:r0"), nullptr);
  ASSERT_NE(findLayer(plan, "route:r1"), nullptr);
  for (const auto& layer : plan.layers) {
    EXPECT_NE(layer.layerId.rfind("tile:", 0), 0u)
        << "no-wall scene emitted a tile layer: " << layer.layerId;
    EXPECT_NE(layer.layerId.rfind("tiles-bg:", 0), 0u)
        << "no-wall scene emitted a wall background: " << layer.layerId;
  }
}

// CRITICAL (on-air). A wall whose members are ALL stale must still emit its
// background, so the plan is never empty.
//
// This is not a cosmetic preference. All three compositors
// (D3D11CompositorAdapter::resolveLayers, ProgramFramePreview's
// buildProgramFramePreview, MetalCompositorAdapter::resolveLayers) treat an
// EMPTY `renderPlan.layers` as "improvise a grid of every decoded frame", and
// buildRenderPlanForScene deliberately suppresses the legacy full-canvas
// fallback while a wall is active — so an empty plan under a Tiles scene put a
// grid of arbitrary decoded sources (including the very members the staleness
// veto had just rejected) onto PROGRAM, and thus into the virtual camera,
// recordings and streams. Transient on EVERY Tiles take, permanent once every
// member freezes. Asserting non-emptiness is therefore the whole point of the
// test, not a formality.
TEST(TilesRenderPlan, AnAllStaleWallStillEmitsItsBackground) {
  MediaCore core;
  loadWall(core, {"zoom:1", "zoom:2"});
  core.setTilesMemberFrameAgesForTest(
      {{"zoom:1", true, corevideo::compositor::kTilesHoldWindowMs + 1},
       {"zoom:2", true, corevideo::compositor::kTilesHoldWindowMs + 1}});

  const auto plan = core.lastRenderPlanForTest();
  ASSERT_FALSE(plan.layers.empty())
      << "an empty plan makes all three compositors improvise a grid of every decoded frame onto PROGRAM";
  std::vector<std::string> layerIds;
  for (const auto& layer : plan.layers) {
    layerIds.push_back(layer.layerId);
  }
  EXPECT_EQ(layerIds, (std::vector<std::string>{"tiles-bg:tiles:s"}));
  EXPECT_EQ(countLayersOfKind(plan, "participant-video"), 0);

  const auto* background = findLayer(plan, "tiles-bg:tiles:s");
  ASSERT_NE(background, nullptr);
  EXPECT_TRUE(background->hasFillColor);
  EXPECT_EQ(background->fillColor, "#101418");
}

// Re-review finding A (Important, ON-AIR). A wall whose MEMBERS LIST IS EMPTY
// still owns the scene: it emits its background, and it still suppresses the
// legacy full-canvas fallback.
//
// `TilesLayerPayloadBuilder.Build` sends `members: []` whenever every guest is
// video-off or the roster is momentarily empty — an ordinary meeting state. The
// old `wallActive = present && !members.empty()` gate turned that into "no wall
// at all": no background AND no fallback suppression, so PROGRAM showed an
// improvised full-canvas grid of every decoded source (here, the stub Zoom
// source's two synthetic speakers), inherited by the virtual camera, every
// recording and every stream. Drives the REAL tick so those frames actually
// exist, and asserts they did — otherwise the fallback has no input and the
// test passes vacuously.
TEST(TilesRenderPlan, AMemberLessWallStillOwnsTheSceneAndEmitsItsBackground) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));

  // A wall configured with NOBODY on it — every camera off.
  loadWall(core, {});
  (void)core.applyCommands(corevideo::rpc::Json::Array{});

  ASSERT_GE(compositor->lastFrameCount, 2u)
      << "the frame gather produced no frames — the fallback this test guards against "
         "had no input, so the test would pass vacuously";

  const auto plan = core.lastRenderPlanForTest();
  ASSERT_FALSE(plan.layers.empty())
      << "a members-less wall emitted an EMPTY plan — all three compositors then improvise "
         "a grid of every decoded frame onto PROGRAM";
  std::vector<std::string> layerIds;
  for (const auto& layer : plan.layers) {
    layerIds.push_back(layer.layerId);
  }
  EXPECT_EQ(layerIds, (std::vector<std::string>{"tiles-bg:tiles:s"}));
  EXPECT_EQ(countLayersOfKind(plan, "participant-video"), 0);
  // The legacy full-canvas fallback stays suppressed: no layer for either
  // synthetic speaker the gather just produced.
  for (const auto& layer : plan.layers) {
    EXPECT_NE(layer.layerId, "zoom:synthetic-speaker-1");
    EXPECT_NE(layer.layerId, "zoom:synthetic-speaker-2");
  }
}

// Re-review finding B (Important). A PREVIEW scene carrying ONLY a wall — no
// media background, no overlay, and (by construction, since the shell now
// serialises an empty route list for a gallery scene) no routes — must run the
// dedicated preview composite.
//
// hasPreviewScene() used to tally routes + background + overlays only, so a
// Tiles preview scored ZERO layers: the third composite never ran, the preview
// shared-texture handle was cleared, and the shell fell back to the
// single-source preview path — the operator never saw the wall they were about
// to take. Asserts the composite REALLY RAN (the stub records renderPreview)
// and that what it composited is the wall, not an empty plan.
TEST(TilesRenderPlan, APreviewSceneCarryingOnlyAWallStillComposites) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"set-preview-scene"}},
          {"sceneId", corevideo::rpc::Json{"pvw-gallery"}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
          {"tiles", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"layerId", corevideo::rpc::Json{"tiles:pvw"}},
              {"members", corevideo::rpc::Json{corevideo::rpc::Json::Array{
                  corevideo::rpc::Json{"zoom:1"}}}},
              {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}}}}}});
  (void)core.applyCommands(corevideo::rpc::Json::Array{});

  ASSERT_GE(compositor->previewRenderCount, 1)
      << "the preview bus never composited a scene whose only layer is the wall";
  const auto& previewPlan = compositor->lastPreviewPlan;
  ASSERT_FALSE(previewPlan.layers.empty());
  ASSERT_NE(findLayer(previewPlan, "tiles-bg:tiles:pvw"), nullptr)
      << "the preview composite ran but did not carry the wall's background";
}

TEST(SpeakerFloorRenderPlan, PreviewAlsoRefusesDuplicatePersonSlots) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));

  const auto command = corevideo::rpc::Json::parse(R"({"type":"set-preview-scene","sceneId":"preview-two-up","routes":[{"routeId":"left","mode":"fixed","participantId":"guest-7"},{"routeId":"right","mode":"fixed","participantId":"guest-7"}]})");
  ASSERT_TRUE(command.has_value());
  (void)core.applyCommands(corevideo::rpc::Json::Array{*command});
  ASSERT_GE(compositor->previewRenderCount, 1);
  const auto* left = findLayer(compositor->lastPreviewPlan, "route:left");
  const auto* right = findLayer(compositor->lastPreviewPlan, "route:right");
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  EXPECT_EQ(left->sourceId, "zoom:guest-7");
  EXPECT_TRUE(right->sourceId.empty());
  EXPECT_TRUE(right->hasFillColor);
  EXPECT_EQ(right->opacity, 0.f);
  EXPECT_FALSE(compositor->lastPreviewPlan.warnings.empty());
}

TEST(SpeakerFloorRenderPlan, PreviewIdentityChangeRebuildsItsBindings) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));

  const auto withoutLink = corevideo::rpc::Json::parse(R"({"type":"set-preview-scene","sceneId":"preview-two-up","routes":[{"routeId":"camera","mode":"capture-input","captureDeviceId":"camera-2"},{"routeId":"zoom","mode":"fixed","participantId":"guest-7"}]})");
  const auto withLink = corevideo::rpc::Json::parse(R"({"type":"set-preview-scene","sceneId":"preview-two-up","routes":[{"routeId":"camera","mode":"capture-input","captureDeviceId":"camera-2","personId":"guest-7"},{"routeId":"zoom","mode":"fixed","participantId":"guest-7"}]})");
  ASSERT_TRUE(withoutLink.has_value());
  ASSERT_TRUE(withLink.has_value());
  (void)core.applyCommands(corevideo::rpc::Json::Array{*withoutLink});
  ASSERT_NE(findLayer(compositor->lastPreviewPlan, "route:zoom"), nullptr);
  EXPECT_EQ(findLayer(compositor->lastPreviewPlan, "route:zoom")->sourceId, "zoom:guest-7");
  (void)core.applyCommands(corevideo::rpc::Json::Array{*withLink});
  ASSERT_NE(findLayer(compositor->lastPreviewPlan, "route:zoom"), nullptr);
  EXPECT_TRUE(findLayer(compositor->lastPreviewPlan, "route:zoom")->sourceId.empty());
}

// Re-review (reviewer's cheap suggestion): routes + a wall in ONE scene is
// accepted silently by the wire. Make it AUDIBLE — the characterization test
// below pins WHAT happens; this pins that we SAY something.
TEST(TilesRenderPlan, ASceneCarryingBothRoutesAndAWallWarnsLoudly) {
  MediaCore core;
  loadWallWithRoutes(core, {"zoom:1"}, {2});

  const auto warnings = core.sceneValidationWarningsForTest();
  const bool warned = std::any_of(warnings.begin(), warnings.end(), [](const std::string& warning) {
    return warning.find("tiles wall") != std::string::npos &&
           warning.find("route") != std::string::npos;
  });
  EXPECT_TRUE(warned) << "routes + wall in one scene passed without a validation warning";

  // A wall-only scene (the shape the shell actually sends) must stay quiet —
  // a warning that fires on the healthy path is noise and gets ignored.
  MediaCore quiet;
  loadWall(quiet, {"zoom:1"});
  for (const auto& warning : quiet.sceneValidationWarningsForTest()) {
    EXPECT_EQ(warning.find("tiles wall"), std::string::npos)
        << "wall-only scene warned about a route collision: " << warning;
  }
}

// Characterization (whole-branch review): routes and a wall arriving in ONE
// scene share a single order namespace, so they INTERLEAVE. tiles-bg takes
// wall.order and tile #i takes wall.order + 1 + i, while a route with an
// explicit rect takes its own zIndex — so a route at zIndex 2 lands exactly on
// top of the second tile's order and sorts between the wall's own layers.
//
// The shell can no longer produce this shape (BuildProductionSyncContext
// serializes an EMPTY route list for a gallery scene, by construction — see
// its comment there), but the core's wire accepts routes+tiles from any
// producer. Pinning it here means the interleave is a KNOWN, tested property
// rather than a latent surprise for whoever gives the wall its own order
// namespace or its own sub-plan later.
TEST(TilesRenderPlan, RoutesAndAWallShareOneOrderNamespace) {
  MediaCore core;
  loadWallWithRoutes(core, {"zoom:1", "zoom:2"}, {2});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});

  const auto plan = core.lastRenderPlanForTest();
  const auto* background = findLayer(plan, "tiles-bg:tiles:s");
  const auto* tile1 = findLayer(plan, "tile:zoom:1");
  const auto* tile2 = findLayer(plan, "tile:zoom:2");
  const auto* route = findLayer(plan, "route:r0");
  ASSERT_NE(background, nullptr);
  ASSERT_NE(tile1, nullptr);
  ASSERT_NE(tile2, nullptr);
  ASSERT_NE(route, nullptr) << "the route survived onto the same plan as the wall";

  // wall.order defaults to 0 (no "order" key sent).
  EXPECT_EQ(background->order, 0);
  EXPECT_EQ(tile1->order, 1);
  EXPECT_EQ(tile2->order, 2);
  // THE INTERLEAVE: the route's zIndex is resolved in the SAME namespace, so
  // it collides with tile #2 rather than sitting above or below the wall.
  EXPECT_EQ(route->order, 2);
  EXPECT_GT(route->order, tile1->order);
}

// C1: a capture-class member must keep its FULL scheme-qualified id as
// participantId. The compositor matches layers to frames by EXACT
// participantId (frameForParticipant), and every capture/browser producer
// stamps VideoFrame::participantId with the full "capture:<id>"
// (WinUiCaptureDeviceAdapter.cpp, BrowserSourceHostAdapter.cpp) — mirroring
// how the ordinary route path already builds it
// (`layer.participantId = "capture:" + route.captureDeviceId;`). Stripping
// everything before the first colon (as if every member used the zoom:
// scheme) turned "capture:dev-1" into "dev-1", matching no frame and drawing
// a permanent solid placeholder — silently, because warnUnmatchedCaptureLayer
// only fires for keys starting "capture:"/"media:".
TEST(TilesRenderPlan, ACaptureMemberKeepsItsFullSchemeQualifiedParticipantId) {
  MediaCore core; loadWall(core, {"capture:dev-1"});
  core.setTilesMemberFrameAgesForTest({{"capture:dev-1", true, 0}});

  const auto* tile = findLayer(core.lastRenderPlanForTest(), "tile:capture:dev-1");
  ASSERT_NE(tile, nullptr);
  EXPECT_EQ(tile->participantId, "capture:dev-1");
  EXPECT_EQ(tile->sourceId, "capture:dev-1");
}

// C2 regression: `routes:[] + tiles` is EXACTLY the shape loadWall() sends
// (and what a later task is specced to produce). Before the fix, the
// pre-existing "no routes -> show whatever frames arrived" fallback branch in
// buildRenderPlanForScene fired REGARDLESS of a configured wall, interleaving
// one full-canvas layer per decoded frame with the wall's own
// tiles-bg/tile:* layers after sortCompositorRenderPlan — full-canvas cells
// compositing OVER individual wall tiles. This drives a REAL render tick (not
// the {}-frames test-seam rebuild other tests above use) so the default stub
// Zoom source's two synthetic placeholder frames actually flow through
// videoFrames, reproducing the exact shape that used to leak through.
TEST(TilesRenderPlan, AConfiguredWallSuppressesTheLegacyFullCanvasFallback) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  auto* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  MediaCore core(std::move(modules));
  loadWall(core, {"zoom:1"});
  // One more ordinary tick (no commands), same real-frame-gather path as the
  // one already run inside loadWall()'s applyCommands.
  (void)core.applyCommands(corevideo::rpc::Json::Array{});

  // PRECONDITION (whole-branch review fix). Post-CRITICAL-fix, `admitted` is
  // empty on these ticks (the wall's member has no real frame, so the
  // freshness gate rejects it) and the plan holds only `tiles-bg:*` — so both
  // EXPECT_NEs below iterate a list that cannot contain a fallback layer, and
  // the test would assert absence over a near-empty list. It could then stay
  // GREEN if the plan emptied for a completely unrelated reason, which is
  // exactly the failure mode this test exists to catch.
  //
  // Assert the frame gather ACTUALLY PRODUCED FRAMES: the stub Zoom source's
  // two synthetic placeholder participants are what the legacy
  // "no routes -> show whatever frames arrived" branch would expand into
  // full-canvas layers if the wall did not suppress it. With zero frames
  // there is nothing to leak and nothing under test.
  ASSERT_GE(compositor->lastFrameCount, 2u)
      << "the frame gather produced no frames — the suppressed fallback had no input, "
         "so this test would pass vacuously";

  const auto plan = core.lastRenderPlanForTest();
  ASSERT_FALSE(plan.layers.empty()) << "an active wall must always emit at least its background";
  for (const auto& layer : plan.layers) {
    EXPECT_NE(layer.layerId, "zoom:synthetic-speaker-1");
    EXPECT_NE(layer.layerId, "zoom:synthetic-speaker-2");
  }
}

// I4: a frozen-but-subscribed guest (frameId never advances, even though the
// producer keeps re-stamping timestampMs with the current tick's clock) must
// eventually leave the wall. #1074 (review): drives REAL render ticks through
// the production frameId-age gather (no test-seam age injection) and pins the
// two moments the issue is about: the tile is first labelled held just past
// kTilesStaleFrameMs and is first gone just past kTilesHoldWindowMs. Asserting
// only "it left eventually" passed with the hold window reverted to 1500.
TEST(TilesRenderPlan, AFrozenFrameIdAgesTheMemberOutEvenAsTimestampKeepsAdvancing) {
  auto zoom = std::make_shared<ControllableZoomSource>("1");
  MediaCore core;
  core.useZoomSourcesForTest({zoom});
  loadWall(core, {"zoom:1"});
  for (int tick = 0; tick < 3; ++tick) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tile:zoom:1"), nullptr)
      << "the member should be admitted on its first real frame";

  zoom->freeze();
  int firstHeldTick = -1;
  int firstGoneTick = -1;
  for (int tick = 1; tick <= 400 && firstGoneTick < 0; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    const auto* tile = findLayer(core.lastRenderPlanForTest(), "tile:zoom:1");
    if (tile == nullptr) {
      firstGoneTick = tick;
    } else if (tile->tilesHeld && firstHeldTick < 0) {
      firstHeldTick = tick;
    }
  }
  ASSERT_GT(firstHeldTick, 0) << "the frozen member was never labelled held";
  ASSERT_GT(firstGoneTick, 0) << "the frozen member never left the wall";
  // Age on tick N after the freeze is about N * kTickMs (frameId last changed
  // on the tick before the freeze); one tick of slack either way.
  //
  // The 1500 / 4000 below are LITERAL on purpose: they are the #1074 behaviour
  // (held from 1.5 s, dropped at 4 s), not a restatement of the constants. A
  // bound written as kTilesHoldWindowMs +/- slack moved with the constant and
  // let a mutant with the window set to 1600 pass. Changing the rule must
  // change this test.
  constexpr int64_t kExpectedHeldFromMs = 1500;
  constexpr int64_t kExpectedGoneAtMs = 4000;
  const int64_t heldAtMs = firstHeldTick * kTickMs;
  const int64_t goneAtMs = firstGoneTick * kTickMs;
  EXPECT_GT(heldAtMs, kExpectedHeldFromMs - kTickMs) << "held on tick " << firstHeldTick;
  EXPECT_LE(heldAtMs, kExpectedHeldFromMs + 2 * kTickMs) << "held on tick " << firstHeldTick;
  EXPECT_GT(goneAtMs, kExpectedGoneAtMs - kTickMs) << "gone on tick " << firstGoneTick;
  EXPECT_LE(goneAtMs, kExpectedGoneAtMs + 2 * kTickMs) << "gone on tick " << firstGoneTick;
}

// #1074 review: a held Zoom member whose frame then LEAVES the gather
// (video-off, departure, un-route: the no-frame branch of the age gather) is
// gone on the very next tick. The hold window never keeps a departed guest.
TEST(TilesRenderPlan, AHeldZoomMemberWhoseFrameLeavesTheGatherIsGoneOnTheNextTick) {
  auto zoom = std::make_shared<ControllableZoomSource>("1");
  MediaCore core;
  core.useZoomSourcesForTest({zoom});
  loadWall(core, {"zoom:1"});
  for (int tick = 0; tick < 3; ++tick) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  zoom->freeze();
  const int toHeld = static_cast<int>(corevideo::compositor::kTilesStaleFrameMs / kTickMs) + 10;
  for (int tick = 0; tick < toHeld; ++tick) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  const auto* held = findLayer(core.lastRenderPlanForTest(), "tile:zoom:1");
  ASSERT_NE(held, nullptr);
  ASSERT_TRUE(held->tilesHeld) << "precondition: the member must be held before its frame leaves";

  zoom->gone();
  (void)core.applyCommands(corevideo::rpc::Json::Array{});
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tile:zoom:1"), nullptr)
      << "a held member whose frame left the gather must drop at once, not at the hold window";
}

// #1074 review / #1071: a LOCAL member re-serving one frameId (static screen
// share, still) is healthy, so the frame-age clock does not apply: it stays on
// the wall far past both thresholds and is never labelled held.
TEST(TilesRenderPlan, AFrozenCaptureMemberIsNeverLabelledHeld) {
  auto modules = corevideo::modules::createStubModules();
  modules.captureDevice = std::make_unique<FrozenFrameIdCaptureDevice>();
  MediaCore core(std::move(modules));
  loadWall(core, {"capture:frozen-1"});
  const int pastHoldWindow = static_cast<int>(corevideo::compositor::kTilesHoldWindowMs / kTickMs) + 20;
  for (int tick = 0; tick < pastHoldWindow; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    const auto* tile = findLayer(core.lastRenderPlanForTest(), "tile:capture:frozen-1");
    ASSERT_NE(tile, nullptr) << "a static local source left the wall on tick " << tick;
    ASSERT_FALSE(tile->tilesHeld) << "a static local source was labelled held on tick " << tick;
  }
}

// #1074 review: under the `black` dropout policy a held Zoom slot is BLACK on
// air once the bus calls the source stalled (1.5 s, real clock), while the
// slot itself stays held until the hold window. The snapshot must say which:
// `showing: black` vs `picture`, counted in `blackCount`. Also pins the
// sources[] row's sinceLastNewFrameMs that the shell's stall count reads.
// Sleeps 1.6 s of REAL time: the on-air stall clock is the bus's steady clock,
// not the synthetic tick clock.
TEST(TilesRenderPlan, AHeldSlotUnderTheBlackPolicyIsReportedAsShowingBlack) {
  auto blackGuest = std::make_shared<ControllableZoomSource>("1");
  auto holdGuest = std::make_shared<ControllableZoomSource>("2");
  MediaCore core;
  core.useZoomSourcesForTest({blackGuest, holdGuest});
  loadWall(core, {"zoom:1", "zoom:2"});
  (void)core.applyCommands(corevideo::rpc::Json::Array{corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{"set-source-policy"}},
      {"sourceId", corevideo::rpc::Json{"zoom:1"}},
      {"dropoutPolicy", corevideo::rpc::Json{"black"}}}}});
  for (int tick = 0; tick < 3; ++tick) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  {
    const auto snapshot = core.sessionState();
    const auto& members = snapshot.get("tiles")->get("members")->asArray();
    ASSERT_EQ(members.size(), 2u);
    EXPECT_EQ(members[0].getString("showing"), "picture") << "a live black-policy guest shows its picture";
    EXPECT_EQ(snapshot.get("tiles")->getNumber("blackCount", -1), 0.0);
  }

  blackGuest->freeze();
  holdGuest->freeze();
  const int toHeld = static_cast<int>(corevideo::compositor::kTilesStaleFrameMs / kTickMs) + 10;
  for (int tick = 0; tick < toHeld; ++tick) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  std::this_thread::sleep_for(std::chrono::milliseconds(1600));
  (void)core.applyCommands(corevideo::rpc::Json::Array{});

  const auto snapshot = core.sessionState();
  const auto* tiles = snapshot.get("tiles");
  ASSERT_NE(tiles, nullptr);
  const auto& members = tiles->get("members")->asArray();
  ASSERT_EQ(members.size(), 2u) << "both stalled guests are still inside the hold window";
  EXPECT_EQ(members[0].getString("sourceId"), "zoom:1");
  EXPECT_TRUE(members[0].get("held")->asBool(false));
  EXPECT_EQ(members[0].getString("showing"), "black")
      << "a black-policy slot past the on-air stall paints black; the snapshot must not claim a picture";
  EXPECT_EQ(members[1].getString("sourceId"), "zoom:2");
  EXPECT_TRUE(members[1].get("held")->asBool(false));
  EXPECT_EQ(members[1].getString("showing"), "picture");
  EXPECT_EQ(tiles->getNumber("heldCount", -1), 2.0);
  EXPECT_EQ(tiles->getNumber("blackCount", -1), 1.0);

  bool sawRow = false;
  for (const auto& row : snapshot.get("sources")->asArray()) {
    if (row.getString("sourceId") != "1") continue;
    sawRow = true;
    EXPECT_EQ(row.getString("health"), "stalled");
    EXPECT_GE(row.getNumber("sinceLastNewFrameMs", -1), 1500.0);
  }
  EXPECT_TRUE(sawRow) << "the Zoom guest's sources[] row is missing";
}

// #1071, the complement: the SAME frozen-frameId shape from a capture device
// (an idle desktop share, a static slide on an HDMI input) keeps its tile for
// as long as its frame is in the gather. Real ticks, real clock: the loop
// runs well past kTilesStaleFrameMs before asserting.
TEST(TilesRenderPlan, AFrozenCaptureMemberKeepsItsTilePastTheStaleThreshold) {
  auto modules = corevideo::modules::createStubModules();
  modules.captureDevice = std::make_unique<FrozenFrameIdCaptureDevice>();
  MediaCore core(std::move(modules));
  loadWall(core, {"capture:frozen-1"});
  ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tile:capture:frozen-1"), nullptr);

  const auto start = std::chrono::steady_clock::now();
  const auto window = std::chrono::milliseconds(corevideo::compositor::kTilesStaleFrameMs + 700);
  int ticks = 0;
  while (std::chrono::steady_clock::now() - start < window) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    ++ticks;
    ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tile:capture:frozen-1"), nullptr)
        << "a static local source left the wall after " << ticks << " ticks";
  }
  EXPECT_GT(ticks, 10);
}

// A SuperSource backdrop on the scene must survive a Tiles wall. The wall's
// background is an OPAQUE solid at order 0 across the whole canvas, while the
// scene background sits at order -100 — so emitting both painted the operator's
// backdrop out entirely (owner report, live meeting 2026-08-16). This is a T1
// regression: before the wall existed, a gallery scene emitted no such layer.
// The CRITICAL never-empty-plan rule still has to hold, and here it is the
// media background that satisfies it.
TEST(TilesRenderPlan, ASceneBackgroundSurvivesTheWallAndSuppressesItsSolidFill) {
  MediaCore core;
  loadWallWithSceneBackground(core, {"zoom:1"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});

  const auto plan = core.lastRenderPlanForTest();
  EXPECT_FALSE(plan.layers.empty());
  EXPECT_EQ(findLayer(plan, "tiles-bg:tiles:s"), nullptr)
      << "the wall must not paint its solid colour over a scene background";
  ASSERT_NE(findLayer(plan, "background:bg-1"), nullptr)
      << "the scene background is what keeps the plan non-empty here";
  EXPECT_EQ(findLayer(plan, "background:bg-1")->kind, "media-background");
}

// The complement: with NO scene background the wall still paints its own, which
// is what the never-empty-plan rule depends on in that case.
TEST(TilesRenderPlan, WithNoSceneBackgroundTheWallStillPaintsItsOwn) {
  MediaCore core;
  loadWall(core, {"zoom:1"});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});

  const auto plan = core.lastRenderPlanForTest();
  EXPECT_FALSE(plan.layers.empty());
  EXPECT_NE(findLayer(plan, "tiles-bg:tiles:s"), nullptr);
}

// ---------------------------------------------------------------------------
// Preview -> Program wall hand-off (live-show defect, owner report 2026-09-09)
//
// "I am ok if panelists leave and join the video but what I can't have is a
// total rerender from what is in preview to program like it is loading for the
// first time. It needs to be a constant rendered source that is able to be cut
// to without the need to redraw it in PGM."
//
// A wall settled in PREVIEW that is TAKEN must be at its settled state on the
// first program frame that draws it. The converse still holds: a wall the
// other bus never held is not handed anything.
// ---------------------------------------------------------------------------
namespace {

// Delivers real pixels for N wall members with an ADVANCING frameId, so every
// member stays admitted (kTilesStaleFrameMs) for as long as the test ticks.
// pause()/resume() reproduces the transient every Tiles take can hit: the wall
// is still configured, but for a beat not one member has a fresh frame.
class LiveWallCaptureDevice final : public corevideo::modules::ICaptureDevice {
 public:
  explicit LiveWallCaptureDevice(std::vector<std::string> ids) : ids_(std::move(ids)) {}

  void pause() { delivering_ = false; }
  void resume() { delivering_ = true; frozen_ = false; }
  // The frozen-but-still-delivering shape a real feed actually presents: every
  // producer in this codebase re-serves its held frame with a FRESH timestamp
  // and an unchanged frameId (see FrozenFrameIdCaptureDevice and the I4 note in
  // MediaCore's age gather), so the source stays in videoFrames and only its
  // AGE grows. pause() is the different, harsher case — no frame at all.
  void freeze() { frozen_ = true; }

  std::vector<corevideo::modules::CaptureDeviceInfo> enumerate() const override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> selectInput(const std::string&,
                                                                  const std::string&) override {
    return {};
  }
  std::vector<corevideo::modules::CaptureDeviceInfo> setAudioSyncOffset(const std::string&, int) override {
    return {};
  }
  std::vector<corevideo::modules::CaptureDeviceInfo> connect(const std::string&) override { return {}; }

  void captureVideoTick(int64_t timestampMs) override {
    if (!delivering_) { replaceVideo({}); return; }
    if (!frozen_) ++frameId_;
    std::vector<corevideo::modules::VideoFrame> frames;
    frames.reserve(ids_.size());
    for (const auto& id : ids_) {
      corevideo::modules::VideoFrame frame;
      frame.participantId = id;
      frame.width = frame.naturalWidth = frame.pixelWidth = 64;
      frame.height = frame.naturalHeight = frame.pixelHeight = 64;
      frame.pixelStride = 64 * 4;
      frame.timestampMs = timestampMs;
      frame.frameId = frameId_;
      frame.pixels = pixels_;
      frames.push_back(std::move(frame));
    }
    replaceVideo(std::move(frames));
  }

 private:
  std::vector<std::string> ids_;
  bool delivering_ = true;
  bool frozen_ = false;
  int64_t frameId_ = 0;
  std::shared_ptr<const std::vector<uint8_t>> pixels_ =
      std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, 128);
};

corevideo::rpc::Json animatedTilesPayload(const std::string& layerId,
                                          const std::vector<std::string>& members) {
  corevideo::rpc::Json::Array memberJson;
  for (const auto& member : members) memberJson.push_back(corevideo::rpc::Json{member});
  return corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"layerId", corevideo::rpc::Json{layerId}},
      {"members", corevideo::rpc::Json{memberJson}},
      {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"fillMode", corevideo::rpc::Json{"auto"}},
          {"animateLayout", corevideo::rpc::Json{true}},
          // The clamped floor (TilesAnimator) — the shortest entrance the wire
          // can ask for, so the settle loops below stay short real-time waits.
          {"animationDurationMs", corevideo::rpc::Json{100.0}},
          {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}};
}

corevideo::rpc::Json wallScene(const char* type, const char* sceneId,
                               const std::vector<std::string>& members) {
  return corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{type}},
      {"sceneId", corevideo::rpc::Json{sceneId}},
      {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
      {"tiles", animatedTilesPayload(std::string("tiles:") + sceneId, members)}}};
}

// Same shape as wallScene(), but with a caller-chosen animationDurationMs.
// AWallTakenMidAnimationIsContinuous needs the SLOWEST duration the animator
// accepts (clamped at 2000ms in TilesAnimator) so its rect-continuity check
// (Finding E, review round 1) is not at the mercy of how many real
// milliseconds of test-process overhead land between two back-to-back
// applyCommands() calls: at the shared 100ms floor, this rig's own command
// handling was enough real wall-clock time for a critically-damped 6.6/duration-Hz
// spring to converge audibly close to its target on its own, with or without a
// bug — the same closed-form "rest" snap the reset path uses. At 2000ms the
// per-millisecond convergence is 20x slower, giving a reliable margin.
corevideo::rpc::Json wallSceneWithDuration(const char* type, const char* sceneId,
                                           const std::vector<std::string>& members, double durationMs) {
  auto tiles = animatedTilesPayload(std::string("tiles:") + sceneId, members);
  auto object = tiles.asObject();
  auto style = object.at("style").asObject();
  style.insert_or_assign("animationDurationMs", corevideo::rpc::Json{durationMs});
  object.insert_or_assign("style", corevideo::rpc::Json{style});
  return corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{type}},
      {"sceneId", corevideo::rpc::Json{sceneId}},
      {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
      {"tiles", corevideo::rpc::Json{object}}}};
}

// The same wall, but carrying a LIVE background feed (tiles-source-bg:<layerId>).
corevideo::rpc::Json wallSceneWithBackground(const char* type, const char* sceneId,
                                             const std::vector<std::string>& members,
                                             const char* backgroundSourceId) {
  auto tiles = animatedTilesPayload(std::string("tiles:") + sceneId, members);
  auto object = tiles.asObject();
  auto style = object.at("style").asObject();
  style.emplace("backgroundSourceId", corevideo::rpc::Json{backgroundSourceId});
  object.insert_or_assign("style", corevideo::rpc::Json{style});
  return corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{type}},
      {"sceneId", corevideo::rpc::Json{sceneId}},
      {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
      {"tiles", corevideo::rpc::Json{object}}}};
}

corevideo::rpc::Json wallLessScene(const char* type, const char* sceneId) {
  return corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{type}},
      {"sceneId", corevideo::rpc::Json{sceneId}},
      {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}}}};
}

std::vector<const corevideo::modules::CompositorRenderPlanLayer*> tileLayers(
    const corevideo::modules::CompositorRenderPlan& plan) {
  std::vector<const corevideo::modules::CompositorRenderPlanLayer*> tiles;
  for (const auto& layer : plan.layers) {
    if (layer.kind == "participant-video" && layer.layerId.rfind("tile:", 0) == 0) {
      tiles.push_back(&layer);
    }
  }
  return tiles;
}

bool allSettled(const std::vector<const corevideo::modules::CompositorRenderPlanLayer*>& tiles) {
  return !tiles.empty() &&
         std::all_of(tiles.begin(), tiles.end(), [](const auto* tile) { return tile->opacity == 1.f; });
}

std::map<std::string, corevideo::modules::CompositorRenderPlanLayer> snapshotTiles(
    const corevideo::modules::CompositorRenderPlan& plan) {
  std::map<std::string, corevideo::modules::CompositorRenderPlanLayer> tiles;
  for (const auto* tile : tileLayers(plan)) tiles[tile->layerId] = *tile;
  return tiles;
}

// Ticks the real production path in REAL TIME until the preview wall's tiles
// have finished their entrance — the animator runs off steady_clock, so this
// has to be wall time, not tick count.
void settlePreviewWall(MediaCore& core, const RecordingCompositor& compositor, size_t expected) {
  for (int tick = 0; tick < 60; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    const auto tiles = tileLayers(compositor.lastPreviewPlan);
    if (tiles.size() == expected && allSettled(tiles)) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

const std::vector<std::string>& wallMembers() {
  static const std::vector<std::string> members{"capture:g1", "capture:g2", "capture:g3"};
  return members;
}

corevideo::modules::ModuleSet wallModules(RecordingCompositor** compositor,
                                          LiveWallCaptureDevice** device) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  *compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  auto ownedDevice = std::make_unique<LiveWallCaptureDevice>(wallMembers());
  if (device != nullptr) *device = ownedDevice.get();
  modules.captureDevice = std::move(ownedDevice);
  return modules;
}

// The take TransportCoordinator.TakeAsync actually sends: ONE sync carrying the
// new PROGRAM scene and the new PREVIEW scene together.
void take(MediaCore& core, const corevideo::rpc::Json& program, const corevideo::rpc::Json& preview) {
  (void)core.applyCommands(corevideo::rpc::Json::Array{program, preview});
}

}  // namespace

// #1071: local sources as Tiles members. The shell now seats a bound webcam /
// screen / media slot beside the Zoom participants; the core comment claimed
// "Zoom + capture tiles work for free" and this pins it through the REAL
// production tick (no age-injection seam): one Zoom guest from an ISource and
// one capture device frame in the same gather, one wall naming both.
//   * both become ordinary participant-video tiles; the Zoom tile binds the
//     BARE pid, the capture tile keeps its FULL scheme-qualified id (the
//     compositor matches frames by exact participantId);
//   * dropout stays per-source and per-KIND (tilesMemberAgesOut): a frozen
//     capture (frameId stops, timestamps keep advancing — a static screen
//     share, or a dead camera that keeps re-serving; the gather cannot tell
//     them apart, #562 can) KEEPS its tile; a frozen Zoom guest ages out at
//     kTilesStaleFrameMs; a capture whose frame leaves the gather (unplugged)
//     drops at once. No Zoom-identity rule is consulted for a local member,
//     and no scene route references the capture device — the wall alone
//     names it.
TEST(TilesRenderPlan, AZoomGuestAndACaptureDeviceShareOneWallAndDropOutIndependently) {
  auto modules = corevideo::modules::createStubModules();
  auto* capture = new LiveWallCaptureDevice({"capture:cam-1"});
  modules.captureDevice.reset(capture);
  MediaCore core(std::move(modules));
  auto zoom = std::make_shared<TwoGuestZoomSource>(std::vector<std::string>{"guest-1"});
  core.useZoomSourcesForTest({zoom});
  loadWall(core, {"zoom:guest-1", "capture:cam-1"});

  const auto both = core.lastRenderPlanForTest();
  const auto* zoomTile = findLayer(both, "tile:zoom:guest-1");
  const auto* captureTile = findLayer(both, "tile:capture:cam-1");
  ASSERT_NE(zoomTile, nullptr) << "the Zoom member must be admitted from its ISource frame";
  ASSERT_NE(captureTile, nullptr) << "the capture member must be admitted from the capture gather";
  EXPECT_EQ(countLayersOfKind(both, "participant-video"), 2);
  EXPECT_EQ(zoomTile->kind, "participant-video");
  EXPECT_EQ(captureTile->kind, "participant-video");
  EXPECT_EQ(zoomTile->sourceId, "zoom:guest-1");
  EXPECT_EQ(captureTile->sourceId, "capture:cam-1");
  EXPECT_EQ(zoomTile->participantId, "guest-1") << "a Zoom tile binds the bare pid";
  EXPECT_EQ(captureTile->participantId, "capture:cam-1") << "a capture tile keeps its full id";
  // Two members: a 2-up grid, side by side, neither tile covering the whole wall.
  EXPECT_LT(zoomTile->rect.width, 0.75f);
  EXPECT_LT(captureTile->rect.width, 0.75f);
  EXPECT_NE(zoomTile->rect.x, captureTile->rect.x);

  // 1. A frozen LOCAL member keeps its seat past the stale threshold (static
  //    screen share rule). Ticks past BOTH thresholds: frame age is measured
  //    on the render tick clock (kTickMs per tick), so a tick count is exact
  //    under any build speed (a wall-clock bound ran short under TSan).
  capture->freeze();
  const int pastHoldWindow = static_cast<int>(corevideo::compositor::kTilesHoldWindowMs / kTickMs) + 40;
  for (int tick = 0; tick < pastHoldWindow; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tile:capture:cam-1"), nullptr)
        << "a frozen capture member must not age out of the wall (tick " << tick << ")";
  }
  EXPECT_EQ(countLayersOfKind(core.lastRenderPlanForTest(), "participant-video"), 2);

  // 2. A frozen ZOOM member ages out; the capture tile is untouched by it and
  //    the wall reflows to 1-up around the local source.
  //    It is HELD until kTilesHoldWindowMs (#1082) and then dropped; bounded
  //    by tick count for the same reason as above.
  zoom->freeze();
  bool zoomLeft = false;
  for (int tick = 0; tick < pastHoldWindow && !zoomLeft; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    zoomLeft = findLayer(core.lastRenderPlanForTest(), "tile:zoom:guest-1") == nullptr;
  }
  EXPECT_TRUE(zoomLeft) << "a frozen Zoom guest leaves the wall after the 4 s hold window";
  const auto solo = core.lastRenderPlanForTest();
  const auto* remaining = findLayer(solo, "tile:capture:cam-1");
  ASSERT_NE(remaining, nullptr) << "the capture seat is not the Zoom guest's problem";
  EXPECT_EQ(countLayersOfKind(solo, "participant-video"), 1);
  EXPECT_GT(remaining->rect.width, captureTile->rect.width) << "the wall reflows to 1-up";

  // 3. A local member whose frame LEAVES the gather (unplugged) drops at once:
  //    hasFrame is evidence, never memory.
  capture->pause();
  bool captureLeft = false;
  for (int tick = 0; tick < 20 && !captureLeft; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    captureLeft = findLayer(core.lastRenderPlanForTest(), "tile:capture:cam-1") == nullptr;
  }
  EXPECT_TRUE(captureLeft) << "no frame in the gather means no tile, immediately";
}

// #448. `TilesPlanAnimation::adoptSettledFrom` refused a wall whose tiles were
// still flying, because with two per-bus animators mid-flight state had no
// correct owner ("mid-flight state belongs to the bus that is flying it").
// So a wall taken MID-ANIMATION lost its motion on Program — the live-show
// defect this file is named for, caught here at its actual root: with one
// animator PER WALL (core::TilesWallSource, shared by both buses) there is
// nothing to hand over, so the cut is continuous even mid-flight.
//
// WHAT THE OLD MECHANISM ACTUALLY DID, because the direction matters to every
// assertion below: a reset does NOT replay from alpha 0. `TilesAnimator`
// treats a reset animator's next non-empty sample() as an ADOPTION — content
// already present, not entering — so the wall SNAPS STRAIGHT TO ITS FINAL
// STATE: alpha pops to 1 and mid-spring rects jump to their settled positions.
// That is why `EXPECT_GE(onAir alpha, midFlight alpha)` alone is NOT a
// regression test — a snap to 1 satisfies it just as well as continuity does,
// and the first draft of this test passed against the unfixed code. The
// falsifying assertions are the ones that bound the OTHER side: the post-take
// alpha of a tile that was mid-ramp must stay BELOW 0.9, and any tile already
// at opacity 1 must keep its mid-spring RECT (EXPECT_NEAR, 0.05). Both were
// verified red by reverting the MediaCore.cpp / TilesPlanAnimation.h changes,
// not assumed.
//
// One honest limit on that revert: the generation-equality check is not
// independently falsified by it, because the reverted take path never touches
// tilesWallSources_ at all — it reads 0 == 0 either way. The alpha and rect
// assertions are the proven-red ones; the generation assertion holds forward,
// by construction of the new API.
//
// Getting a wall genuinely MID-FLIGHT deterministically (no real-time
// polling): TilesAnimator treats an animator's truly first-ever sample() call
// as an "adoption" — its content is already-present, not entering (see
// DifferentWallCannotReuseAnotherWallsCachedGeometry / TilesAnimatorTest.cpp,
// unrelated to and unchanged by #448) — so a wall's very first tick is
// SETTLED instantly and cannot exercise this test. A member JOINING an
// ALREADY-ESTABLISHED wall does animate in, and its alpha is exactly 0 on the
// single tick it is added (entryElapsed only advances on LATER ticks) — the
// everyday case that actually produces a mid-flight take.
TEST(TilesRenderPlan, AWallTakenMidAnimationIsContinuous) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(wallModules(&compositor, nullptr));

  const double kDurationMs = 2000.0;  // the animator's own clamp ceiling — see wallSceneWithDuration
  const std::vector<std::string> initialMembers{"capture:g1", "capture:g2"};
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallLessScene("load-scene-graph", "solo"),
      wallSceneWithDuration("set-preview-scene", "gallery", initialMembers, kDurationMs)});
  ASSERT_TRUE(allSettled(tileLayers(compositor->lastPreviewPlan)))
      << "precondition: the wall must be established before a member joins it";

  // A THIRD member joins the SAME wall (same layerId, same scene) while it is
  // already on air in preview.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallSceneWithDuration("set-preview-scene", "gallery", wallMembers(), kDurationMs)});

  const auto midFlight = tileLayers(compositor->lastPreviewPlan);
  ASSERT_EQ(midFlight.size(), wallMembers().size());
  ASSERT_FALSE(allSettled(midFlight))
      << "precondition: the wall must still be animating for this test to mean anything";
  const auto midFlightSnapshot = snapshotTiles(compositor->lastPreviewPlan);

  const auto generationBefore = core.tilesWallGeneration("tiles:gallery");

  take(core, wallSceneWithDuration("load-scene-graph", "gallery", wallMembers(), kDurationMs),
       wallLessScene("set-preview-scene", "solo"));

  // The wall did not restart...
  EXPECT_EQ(core.tilesWallGeneration("tiles:gallery"), generationBefore)
      << "the wall's generation moved across the take — it restarted instead of continuing";

  // ...and its tiles continued from where they were, rather than snapping to
  // a new state. Alpha is the sharpest signal, but ">= before" alone is too
  // weak: an animator that RESETS (a fresh TilesAnimator's first non-empty
  // sample call is itself treated as "already there" — see
  // AWallThatWasNeverCuedStartsCold above) pops a still-entering tile straight
  // to fully opaque, which technically satisfies ">=" too. The take happens on
  // the very next tick with negligible additional wall-clock time, so a
  // CONTINUING animation cannot have progressed far past where it was; a value
  // that jumped essentially to 1.0 is a reset wearing an alpha that happens to
  // be no smaller, not a continuation.
  const auto onAir = tileLayers(compositor->lastPlan);
  ASSERT_EQ(onAir.size(), wallMembers().size()) << "the taken wall lost tiles on its first program frame";
  for (const auto* tile : onAir) {
    ASSERT_EQ(midFlightSnapshot.count(tile->layerId), 1u);
    const auto& before = midFlightSnapshot.at(tile->layerId);
    EXPECT_GE(tile->opacity, before.opacity)
        << tile->layerId << " opacity regressed across the take";
    if (before.opacity < 1.f) {
      EXPECT_LT(tile->opacity, 0.9f)
          << tile->layerId << " snapped straight to fully opaque instead of continuing its entrance "
             "— the wall was reset (popped in), not continued";
    } else {
      // Review fix round 1, Finding E: g1/g2 are already fully opaque at the
      // midFlight tick (only g3, the newly joined member, has a ramping
      // alpha) — the layout change from 2-up to 3-up put THEM mid-spring on
      // their RECT instead. A reset snaps a tile's position straight to its
      // new target (TilesAnimator: `if (added) state.position = goal;`), so
      // an on-air rect far from the mid-flight rect is a reset wearing full
      // opacity, not a continuation — the take happens on the very next tick
      // with negligible additional wall-clock time, so a genuinely
      // CONTINUING spring cannot have travelled far from where it was.
      EXPECT_NEAR(tile->rect.x, before.rect.x, 0.05f)
          << tile->layerId << " rect.x snapped to a new position instead of continuing its spring";
      EXPECT_NEAR(tile->rect.y, before.rect.y, 0.05f)
          << tile->layerId << " rect.y snapped to a new position instead of continuing its spring";
      EXPECT_NEAR(tile->rect.width, before.rect.width, 0.05f)
          << tile->layerId << " rect.width snapped to a new position instead of continuing its spring";
      EXPECT_NEAR(tile->rect.height, before.rect.height, 0.05f)
          << tile->layerId << " rect.height snapped to a new position instead of continuing its spring";
    }
  }

  // Review fix round 1, Finding D: the verdict this task exists to prove was
  // never asserted end-to-end. A take record reading "continuous"/"cut" is
  // the whole point of #448 — read the record the take above just completed
  // and assert it directly, not just the raw generation number.
  const auto snapshot = core.sessionState();
  const auto* takes = snapshot.get("takeRecords");
  ASSERT_NE(takes, nullptr);
  ASSERT_NE(takes->get("records"), nullptr);
  const auto& records = takes->get("records")->asArray();
  ASSERT_FALSE(records.empty()) << "the take above produced no record";
  const auto& record = records.back();
  EXPECT_EQ(record.getString("wall"), "continuous")
      << "the take record still reads the wall as having reset";
  EXPECT_EQ(record.getString("verdict"), "cut")
      << "the take record still reads this as a rebuild, not a cut";
}

// Review round 2: a wall present on BOTH buses with DISAGREEING `animateLayout`
// (Program false, Preview true) has NO coverage before this test — which is
// why it took two review rounds to find. Round 1 fixed the freeze (Finding B:
// the double-advance guard keyed on wall-id equality, so this exact
// configuration was advanced by NEITHER branch) and the stale-geometry
// retention (Finding C: advance() must run unconditionally for a present
// wall) as two separate, correct fixes — but combined, they advance the SAME
// shared TilesWallSource TWICE in one tick with contradictory `enabled`:
// Program's own call (enabled=false) resets it (a real reset once it has a
// key to lose), then Preview's separate call (enabled=true) sees an EMPTY key
// and resets it AGAIN. Net per tick: generation +2, no animation ever
// actually completes, and the shared object churns forever. This test must
// FAIL against commit c11862d2 (round 1) and pass after round 2's "one
// advance per wall per tick" restructure.
// Review round 2 caught: this configuration (same wall id, disagreeing
// `animateLayout`) had NO coverage before it, which is why it took two review
// rounds to find the double-advance bug it exposed.
//
// Review round 3, Finding 2 (RULING) changed what "correct" means here: the
// original version of this test asserted the shared wall's generation settled
// after climbing once (the old `enabled = programEnabled || previewEnabled`
// behaviour) — i.e. Preview's animateLayout=true was allowed to start motion
// on Program. That is a live-show hazard (an off-air Preview draft edit
// reaching Program — CLAUDE.md: "an off-air Preview look can never take video
// ... from a Program source"), so the rule is now PROGRAM WINS: a wall shared
// by both buses uses ONLY Program's `enabled`, never an OR. This test now
// asserts that property directly: with Program's animateLayout=false, the
// shared wall's generation NEVER moves off 0, no matter how many ticks pass
// or what Preview wants — it never even acquires a real key (`advance()`
// takes the early-return branch every tick since `enabled` is `false`
// throughout). If the OR were ever restored, the first tick would establish
// a real key and settle the generation at 1 instead of 0 — this assertion
// would catch that.
TEST(TilesRenderPlan, AProgramDisabledSharedWallNeverAnimatesEvenWhenPreviewWantsIt) {
  MediaCore core;
  const std::vector<std::string> members{"zoom:1", "zoom:2"};

  // PROGRAM: layerId "tiles:s", animateLayout=false (loadWall()'s default —
  // it sends no "animateLayout" key at all).
  loadWall(core, members);
  // PREVIEW: the SAME scene id "s" -> the SAME layerId "tiles:s",
  // animateLayout=true (wallScene()/animatedTilesPayload()'s default).
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallScene("set-preview-scene", "s", members)});

  // Review round 4, Finding 2: prove the SHARED configuration this test is
  // about actually exists before asserting on it — an all-negative test
  // (generation == 0 forever) passes VACUOUSLY if the configuration silently
  // stops existing (set-preview-scene stops populating previewTilesLayer_,
  // hasPreviewScene() goes false, or the layerId derivation changes so the
  // two buses no longer share "tiles:s"). Program's own wall must be present
  // and drawing real tiles — a plain MediaCore() has no real source to admit
  // zoom:1/zoom:2, so force admission the same way
  // EachAdmittedMemberBecomesOneTileLayer does. This only rebuilds
  // lastRenderPlan_ via buildCompositorRenderPlan (see the seam's own
  // comment) — it does NOT touch tilesWallSources_/generation, so it cannot
  // disturb the property under test below.
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});
  ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tile:zoom:1"), nullptr)
      << "precondition: Program's wall never rendered its tiles";
  // ...and Preview's scene must have been accepted onto the SAME wall id, not
  // silently rejected or parsed onto some other layerId.
  ASSERT_TRUE(core.previewTilesLayerForTest().present)
      << "precondition: the preview scene was not accepted";
  ASSERT_EQ(core.previewTilesLayerForTest().layerId, "tiles:s")
      << "precondition: preview did not land on the SAME wall id as Program";
  ASSERT_TRUE(core.previewTilesLayerForTest().style.animateLayout)
      << "precondition: Preview's animateLayout must be true for this test to mean anything";

  EXPECT_EQ(core.tilesWallGeneration("tiles:s"), 0u)
      << "the shared wall animated on its very first tick even though Program's "
         "animateLayout is false — Preview must never be able to start it";

  // Several more ticks with nothing changing: the generation must stay
  // pinned at 0 forever, not merely "settle" at some nonzero value (which
  // would mean Preview's flag won at least once).
  for (int tick = 0; tick < 5; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    EXPECT_EQ(core.tilesWallGeneration("tiles:s"), 0u)
        << "tick " << tick << ": the shared wall animated even though Program's "
           "animateLayout is false — a Preview-only toggle must never move Program";
  }
}

// THE PROPERTY: a wall settled in preview, then taken, is at its settled state
// on the first program frame — a cut, not a redraw.
TEST(TilesRenderPlan, AWallSettledInPreviewIsAlreadySettledOnItsFirstProgramFrame) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(wallModules(&compositor, nullptr));

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallLessScene("load-scene-graph", "solo"),
      wallScene("set-preview-scene", "gallery", wallMembers())});
  settlePreviewWall(core, *compositor, wallMembers().size());
  ASSERT_TRUE(allSettled(tileLayers(compositor->lastPreviewPlan)))
      << "precondition: the preview wall must settle before the take";
  const auto settled = snapshotTiles(compositor->lastPreviewPlan);

  take(core, wallScene("load-scene-graph", "gallery", wallMembers()),
       wallLessScene("set-preview-scene", "solo"));

  const auto onAir = tileLayers(compositor->lastPlan);
  ASSERT_EQ(onAir.size(), wallMembers().size()) << "the taken wall lost tiles on its first program frame";
  for (const auto* tile : onAir) {
    ASSERT_EQ(settled.count(tile->layerId), 1u);
    const auto& want = settled.at(tile->layerId);
    EXPECT_EQ(tile->opacity, 1.f)
        << tile->layerId << " faded in on PROGRAM — the settled preview wall was redrawn, not cut to";
    EXPECT_NEAR(tile->rect.x, want.rect.x, 1e-5f);
    EXPECT_NEAR(tile->rect.y, want.rect.y, 1e-5f);
    EXPECT_NEAR(tile->rect.width, want.rect.width, 1e-5f);
    EXPECT_NEAR(tile->rect.height, want.rect.height, 1e-5f);
  }
}

// The same property across the transient that actually produced the reported
// redraw: the wall is taken on a tick where every member's frame has momentarily
// aged out (CLAUDE.md: an all-stale wall is an ORDINARY state, and every Tiles
// take can hit it before first frames land). The wall is still the wall — when
// its frames return it must appear settled, not replay its entrance from zero.
TEST(TilesRenderPlan, AWallTakenWhileItsFramesLapseIsStillCutToNotRedrawn) {
  RecordingCompositor* compositor = nullptr;
  LiveWallCaptureDevice* device = nullptr;
  MediaCore core(wallModules(&compositor, &device));

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallLessScene("load-scene-graph", "solo"),
      wallScene("set-preview-scene", "gallery", wallMembers())});
  settlePreviewWall(core, *compositor, wallMembers().size());
  ASSERT_TRUE(allSettled(tileLayers(compositor->lastPreviewPlan)));
  const auto settled = snapshotTiles(compositor->lastPreviewPlan);

  // Age every member out of the wall (kTilesStaleFrameMs at the synthetic
  // ~17ms tick; the frozen-frameId test above uses the same 400-tick budget).
  device->pause();
  bool wallWentEmpty = false;
  for (int tick = 0; tick < 400 && !wallWentEmpty; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    wallWentEmpty = tileLayers(compositor->lastPreviewPlan).empty();
  }
  ASSERT_TRUE(wallWentEmpty) << "the preview wall never went all-stale — the transient is not under test";

  take(core, wallScene("load-scene-graph", "gallery", wallMembers()),
       wallLessScene("set-preview-scene", "solo"));
  device->resume();
  (void)core.applyCommands(corevideo::rpc::Json::Array{});

  const auto onAir = tileLayers(compositor->lastPlan);
  ASSERT_EQ(onAir.size(), wallMembers().size());
  for (const auto* tile : onAir) {
    ASSERT_EQ(settled.count(tile->layerId), 1u);
    const auto& want = settled.at(tile->layerId);
    EXPECT_EQ(tile->opacity, 1.f)
        << tile->layerId << " replayed its entrance on PROGRAM after a stale beat";
    EXPECT_NEAR(tile->rect.x, want.rect.x, 1e-5f);
    EXPECT_NEAR(tile->rect.width, want.rect.width, 1e-5f);
  }
}

// The converse: the hand-off is a match on the wall key, not the removal of the
// entrance animation. A wall the preview bus never held is handed nothing — it
// composites its OWN fresh layout, and the preview bus keeps its own wall.
TEST(TilesRenderPlan, AWallThatWasNeverInPreviewIsHandedNothing) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(wallModules(&compositor, nullptr));

  // A DIFFERENT wall (different scene id => different key, and two members
  // instead of three => a visibly different layout) sits settled in preview.
  const std::vector<std::string> otherMembers{"capture:g1", "capture:g2"};
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallLessScene("load-scene-graph", "solo"),
      wallScene("set-preview-scene", "other-gallery", otherMembers)});
  settlePreviewWall(core, *compositor, otherMembers.size());
  ASSERT_TRUE(allSettled(tileLayers(compositor->lastPreviewPlan)));
  const auto otherWall = snapshotTiles(compositor->lastPreviewPlan);

  take(core, wallScene("load-scene-graph", "gallery", wallMembers()),
       wallScene("set-preview-scene", "other-gallery", otherMembers));

  const auto onAir = tileLayers(compositor->lastPlan);
  ASSERT_EQ(onAir.size(), wallMembers().size());
  const auto* first = onAir.front();
  ASSERT_EQ(otherWall.count(first->layerId), 1u);
  EXPECT_GT(std::abs(first->rect.width - otherWall.at(first->layerId).rect.width), 1e-4f)
      << "the taken wall inherited the OTHER wall's geometry — buses must not contaminate each other";

  // And the preview bus still owns its own settled wall after the take.
  const auto previewAfter = tileLayers(compositor->lastPreviewPlan);
  ASSERT_EQ(previewAfter.size(), otherMembers.size());
  EXPECT_TRUE(allSettled(previewAfter)) << "the preview wall lost its state to a take it was not part of";
}

// ---- Smart move (#1421, Task 3) --------------------------------------------
// Wall A: full frame, g1..g4. Wall B: the top two thirds, g1..g3 + g5. A Smart
// move Take from A to B glides g1..g3, slides g4 out and g5 in.
namespace {

const std::vector<std::string>& smartMoveFeeds() {
  static const std::vector<std::string> feeds{"capture:g1", "capture:g2", "capture:g3", "capture:g4",
                                              "capture:g5"};
  return feeds;
}

corevideo::modules::ModuleSet smartMoveModules(RecordingCompositor** compositor,
                                               std::shared_ptr<corevideo::testing::ColdClipGate> gate = nullptr) {
  auto modules = corevideo::modules::createStubModules();
  if (gate) modules.mediaDecoderFactory = corevideo::testing::coldClipDecoderFactory(gate);
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  *compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  modules.captureDevice = std::make_unique<LiveWallCaptureDevice>(smartMoveFeeds());
  return modules;
}

corevideo::rpc::Json smartWallA(const char* type, double durationMs = 100.0,
                                std::vector<std::string> members = {"capture:g1", "capture:g2", "capture:g3",
                                                                    "capture:g4"}) {
  return wallSceneWithDuration(type, "wall-a", members, durationMs);
}

corevideo::rpc::Json smartWallB(const char* type) {
  auto scene = wallSceneWithDuration(type, "wall-b", {"capture:g1", "capture:g2", "capture:g3", "capture:g5"}, 100.0);
  auto object = scene.asObject();
  auto tiles = object.at("tiles").asObject();
  tiles.insert_or_assign("rect", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                                     {"x", corevideo::rpc::Json{0.0}}, {"y", corevideo::rpc::Json{0.0}},
                                     {"w", corevideo::rpc::Json{1.0}}, {"h", corevideo::rpc::Json{0.6667}}}});
  object.insert_or_assign("tiles", corevideo::rpc::Json{tiles});
  return corevideo::rpc::Json{object};
}

corevideo::rpc::Json beginSmartMove(double durationMs = 300.0, const char* operationId = "op-smart") {
  return corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{"begin-take-transition"}},
      {"operationId", corevideo::rpc::Json{operationId}},
      {"revision", corevideo::rpc::Json{1.0}},
      {"mode", corevideo::rpc::Json{"smart-move"}},
      {"durationMs", corevideo::rpc::Json{durationMs}}}};
}

bool offFrame(const corevideo::modules::CompositorLayerRect& r) {
  return r.x + r.width <= 1e-6f || r.x >= 1.f - 1e-6f || r.y + r.height <= 1e-6f || r.y >= 1.f - 1e-6f;
}

void expectSameRect(const corevideo::modules::CompositorLayerRect& got,
                    const corevideo::modules::CompositorLayerRect& want, const char* what, float tol = 1e-5f) {
  EXPECT_NEAR(got.x, want.x, tol) << what;
  EXPECT_NEAR(got.y, want.y, tol) << what;
  EXPECT_NEAR(got.width, want.width, tol) << what;
  EXPECT_NEAR(got.height, want.height, tol) << what;
}

// Program = wall A, Preview = wall B, both settled (a wall's first sample is
// an adoption). Returns wall A's and wall B's drawn g1 boxes.
void loadSmartMoveLooks(MediaCore& core, const RecordingCompositor& compositor) {
  (void)core.applyCommands(corevideo::rpc::Json::Array{smartWallA("load-scene-graph"),
                                                       smartWallB("set-preview-scene")});
  settlePreviewWall(core, compositor, 4);
}

const corevideo::rpc::Json* takeTransitionNode(const corevideo::rpc::Json& state) {
  return state.get("takeTransition");
}

}  // namespace

TEST(TilesRenderPlan, SmartMoveIsAcceptedAndReportedActive) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  loadSmartMoveLooks(core, *compositor);

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  const auto state = core.sessionState();
  const auto* transition = takeTransitionNode(state);
  ASSERT_NE(transition, nullptr);
  EXPECT_EQ(transition->getString("mode"), "smart-move") << "the core normalised Smart move to a cut";
  EXPECT_EQ(transition->getString("status"), "active");
  EXPECT_EQ(transition->getString("phase"), "moving");
  const auto* summary = transition->get("smartMove");
  ASSERT_NE(summary, nullptr) << "a Smart move publishes what it matched";
  EXPECT_EQ(summary->get("matched")->asNumber(), 4.0) << "g1..g3 and the wall background glide";
  EXPECT_EQ(summary->get("slidIn")->asNumber(), 1.0);
  EXPECT_EQ(summary->get("slidOut")->asNumber(), 1.0);
  EXPECT_EQ(summary->get("clearMs")->asNumber(), 0.0);
}

TEST(TilesRenderPlan, SmartMoveGlidesSharedTilesAndSlidesTheOthers) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  loadSmartMoveLooks(core, *compositor);
  const auto* wallAG1 = findLayer(compositor->lastPlan, "tile:capture:g1");
  const auto* wallBG1 = findLayer(compositor->lastPreviewPlan, "tile:capture:g1");
  ASSERT_NE(wallAG1, nullptr);
  ASSERT_NE(wallBG1, nullptr);
  const auto boxA = wallAG1->rect;
  const auto boxB = wallBG1->rect;
  ASSERT_GT(std::abs(boxA.height - boxB.height), 0.05f) << "precondition: the two looks place g1 differently";

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  const auto* first = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  ASSERT_NE(first, nullptr) << "the first released frame is not a Smart move frame";
  expectSameRect(first->rect, boxA, "g1 starts at its wall-A box");
  const auto* arriving = findLayer(compositor->lastPlan, "take-in:tile:capture:g5");
  ASSERT_NE(arriving, nullptr);
  EXPECT_TRUE(offFrame(arriving->rect)) << "g5 starts off frame";
  ASSERT_NE(findLayer(compositor->lastPlan, "take-out:tile:capture:g4"), nullptr);

  corevideo::modules::CompositorRenderPlan lastMove = compositor->lastPlan;
  for (int tick = 0; tick < 40; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    if (findLayer(compositor->lastPlan, "take-in:tile:capture:g1") == nullptr) break;
    lastMove = compositor->lastPlan;
  }
  const auto* landed = findLayer(lastMove, "take-in:tile:capture:g1");
  ASSERT_NE(landed, nullptr);
  expectSameRect(landed->rect, boxB, "g1 lands exactly on its wall-B box", 1e-6f);
  const auto* leaving = findLayer(lastMove, "take-out:tile:capture:g4");
  ASSERT_NE(leaving, nullptr);
  EXPECT_TRUE(offFrame(leaving->rect)) << "g4 ends off frame";
}

TEST(TilesRenderPlan, TheFrameAfterSettleIsTheMoveSLastFrameAndTheWallDoesNotFadeIn) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  loadSmartMoveLooks(core, *compositor);

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  corevideo::modules::CompositorRenderPlan lastMove = compositor->lastPlan;
  bool settled = false;
  for (int tick = 0; tick < 40 && !settled; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    if (findLayer(compositor->lastPlan, "take-in:tile:capture:g1") == nullptr) settled = true;
    else lastMove = compositor->lastPlan;
  }
  ASSERT_TRUE(settled) << "the move never settled";
  const auto* moved = findLayer(lastMove, "take-in:tile:capture:g1");
  const auto* after = findLayer(compositor->lastPlan, "tile:capture:g1");
  ASSERT_NE(moved, nullptr);
  ASSERT_NE(after, nullptr);
  expectSameRect(after->rect, moved->rect, "the first settled frame is the move's last frame", 1e-6f);
  for (int frame = 0; frame <= 10; ++frame) {
    const auto tiles = tileLayers(compositor->lastPlan);
    ASSERT_EQ(tiles.size(), 4u) << "frame " << frame;
    for (const auto* tile : tiles) {
      EXPECT_EQ(tile->opacity, 1.f) << tile->layerId << " faded after the move (frame " << frame << ")";
    }
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
  }
  const auto state = core.sessionState();
  EXPECT_EQ(takeTransitionNode(state)->getString("phase"), "settled");
}

TEST(TilesRenderPlan, SmartMoveBetweenTwoCameraScenesIsAFadeThatKeepsIdenticalLayersStill) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  const auto cameraScene = [](const char* type, const char* sceneId, const char* participantId) {
    return corevideo::rpc::Json{corevideo::rpc::Json::Object{
        {"type", corevideo::rpc::Json{type}},
        {"sceneId", corevideo::rpc::Json{sceneId}},
        {"background", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                           {"mediaAssetId", corevideo::rpc::Json{"bg"}},
                           {"mediaAssetName", corevideo::rpc::Json{"bg"}},
                           {"mediaAssetKind", corevideo::rpc::Json{"image"}},
                           {"mediaAssetPath", corevideo::rpc::Json{"C:\\media\\bg.png"}}}}},
        {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{corevideo::rpc::Json{corevideo::rpc::Json::Object{
                       {"routeId", corevideo::rpc::Json{"cam"}},
                       {"mode", corevideo::rpc::Json{"fixed"}},
                       {"participantId", corevideo::rpc::Json{participantId}}}}}}}}};
  };
  (void)core.applyCommands(corevideo::rpc::Json::Array{cameraScene("load-scene-graph", "cam-1", "capture:g1")});
  ASSERT_NE(findLayer(compositor->lastPlan, "background:bg"), nullptr) << "precondition: the shared background";

  take(core, beginSmartMove(), cameraScene("load-scene-graph", "cam-2", "capture:g2"));
  int moveFrames = 0;
  for (int tick = 0; tick < 40; ++tick) {
    const auto& plan = compositor->lastPlan;
    const bool moving = std::any_of(plan.layers.begin(), plan.layers.end(),
                                    [](const auto& l) { return l.layerId.rfind("take-", 0) == 0; });
    if (!moving) break;
    ++moveFrames;
    int backgrounds = 0;
    for (const auto& layer : plan.layers) {
      if (layer.kind != "media-background") continue;
      ++backgrounds;
      EXPECT_EQ(layer.opacity, 1.f) << layer.layerId << " dipped during the move (frame " << moveFrames << ")";
    }
    EXPECT_EQ(backgrounds, 1) << "the identical background must be drawn once (frame " << moveFrames << ")";
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
  }
  EXPECT_GT(moveFrames, 5) << "no Smart move frames were composed";
  const auto state = core.sessionState();
  const auto* summary = takeTransitionNode(state)->get("smartMove");
  ASSERT_NE(summary, nullptr);
  EXPECT_EQ(summary->get("matched")->asNumber(), 0.0);
  EXPECT_EQ(summary->get("stayed")->asNumber(), 1.0);
}

TEST(TilesRenderPlan, SmartMoveStartsFromAWallThatWasStillAnimating) {
  // Reference: wall A's settled g1 box with four members.
  RecordingCompositor* referenceCompositor = nullptr;
  MediaCore reference(smartMoveModules(&referenceCompositor));
  (void)reference.applyCommands(corevideo::rpc::Json::Array{smartWallA("load-scene-graph", 2000.0)});
  const auto* settledG1 = findLayer(referenceCompositor->lastPlan, "tile:capture:g1");
  ASSERT_NE(settledG1, nullptr);
  const auto target = settledG1->rect;

  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      smartWallA("load-scene-graph", 2000.0, {"capture:g1"}), smartWallB("set-preview-scene")});
  // g2..g4 join: g1 springs from full frame toward the 4-up layout over 2 s.
  (void)core.applyCommands(corevideo::rpc::Json::Array{smartWallA("load-scene-graph", 2000.0)});
  const auto* drawnG1 = findLayer(compositor->lastPlan, "tile:capture:g1");
  ASSERT_NE(drawnG1, nullptr);
  const auto drawn = drawnG1->rect;
  ASSERT_GT(std::abs(drawn.width - target.width) + std::abs(drawn.height - target.height), 0.05f)
      << "precondition: wall A must still be animating at the Take";

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  const auto* first = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  ASSERT_NE(first, nullptr);
  expectSameRect(first->rect, drawn, "the move starts from wall A's drawn box, not its target", 1e-4f);
}

// Re-Take (#1421, spec 5.5) fixtures.
namespace {
// t: a corner graphic tied to `sceneIds` with no entrance and a 300 ms fade
// exit, so a cut away from those scenes starts a Smart move Clear.
void tieExitingGraphic(MediaCore& core, corevideo::rpc::Json::Array sceneIds) {
  using Json = corevideo::rpc::Json;
  const auto epoch = core.sessionState().get("graphics")->getString("coreEpoch");
  const auto created = core.applyCommand(Json::Object{{"type", "graphics-instance-create"},
      {"graphics", Json::Object{{"instanceId", "t"}, {"coreEpoch", epoch}, {"schemaVersion", 1},
          {"clientId", "tiles-test"}, {"requestId", "tiles-clear-1"}, {"scope", "scene"},
          {"sceneIds", std::move(sceneIds)}, {"followScene", true}, {"slot", "corner-tr"},
          {"templateId", "compact-solid"}, {"templateVersion", 1}, {"fields", Json::Object{{"name", "t"}}},
          {"animations", Json::Object{{"in", Json::Object{{"type", "none"}}},
              {"out", Json::Object{{"type", "fade"}, {"direction", "left"}, {"easing", "linear"},
                                   {"durationMs", 300}}}}}}}});
  ASSERT_GT(created.get("graphics")->get("lastResult")->getNumber("currentRevision"), 0.0)
      << created.get("graphics")->get("lastResult")->stringify();
}
bool waitForGraphicOnAir(MediaCore& core, const RecordingCompositor& compositor) {
  const auto onAir = [&] {
    return std::any_of(compositor.lastPlan.layers.begin(), compositor.lastPlan.layers.end(),
                       [](const auto& layer) { return layer.graphicsInstanceId == "t"; });
  };
  for (int tick = 0; tick < 40 && !onAir(); ++tick) core.renderDisplayTick();
  return onAir();
}
// Wall C: g1 and g2 only (optionally with routes, e.g. a cold clip).
corevideo::rpc::Json smartWallC(const char* type, const corevideo::rpc::Json::Array& routes = {}) {
  auto object = wallSceneWithDuration(type, "wall-c", {"capture:g1", "capture:g2"}, 100.0).asObject();
  object.insert_or_assign("routes", corevideo::rpc::Json{routes});
  return corevideo::rpc::Json{object};
}
}  // namespace

// Re-Take (#1421, spec 5.5): a Smart move pressed while another is moving
// starts from the boxes Program last drew, not from either look's target.
TEST(TilesRenderPlan, ASecondSmartMoveMidMoveContinuesFromWhereTilesAreDrawn) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  loadSmartMoveLooks(core, *compositor);
  const auto* previewG1 = findLayer(compositor->lastPreviewPlan, "tile:capture:g1");
  ASSERT_NE(previewG1, nullptr);
  const auto boxB = previewG1->rect;

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  // T/2 of the 300 ms move at 17 ms ticks.
  for (int tick = 0; tick < 9; ++tick) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  const auto* midG1 = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  const auto* midG5 = findLayer(compositor->lastPlan, "take-in:tile:capture:g5");
  ASSERT_NE(midG1, nullptr) << "fixture: the first move is not mid-flight";
  ASSERT_NE(midG5, nullptr) << "fixture: g5 is not sliding in";
  const auto drawnG1 = midG1->rect;
  const auto drawnG5 = midG5->rect;
  ASSERT_GT(std::abs(drawnG1.height - boxB.height), 0.01f) << "fixture: g1 is already at its wall-B box";

  // Back to wall A, mid-move.
  (void)core.applyCommands(corevideo::rpc::Json::Array{beginSmartMove(300.0, "op-smart-2"),
                                                       smartWallA("load-scene-graph")});
  const auto* first = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  ASSERT_NE(first, nullptr) << "the re-Take's first frame is not a Smart move frame";
  expectSameRect(first->rect, drawnG1, "g1 continues from the box Program last drew");
  const auto* leaving = findLayer(compositor->lastPlan, "take-out:tile:capture:g5");
  ASSERT_NE(leaving, nullptr) << "g5 (only in wall B) must slide out";
  expectSameRect(leaving->rect, drawnG5, "g5 slides out from where it was drawn sliding in");
  const auto* arriving = findLayer(compositor->lastPlan, "take-in:tile:capture:g4");
  ASSERT_NE(arriving, nullptr);
  EXPECT_TRUE(offFrame(arriving->rect)) << "the old slide-out is dropped: g4 slides in again from off frame";
}

// Review fix round 1 (#1421, spec 5.5): a re-Take mid-move whose own cut
// starts a Clear holds the picture Program last drew through that Clear (no
// jump out to settled boxes), and the move then starts from the same boxes.
TEST(TilesRenderPlan, AReTakeMidMoveIntoAClearHoldsTheDrawnPicture) {
  using Json = corevideo::rpc::Json;
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  compositor->graphicsInstances = true;
  (void)core.applyCommands(Json::Array{wallLessScene("load-scene-graph", "solo")});
  tieExitingGraphic(core, Json::Array{"wall-a", "wall-b"});  // on air in A and B: no Clear A->B
  for (int tick = 0; tick < 4; ++tick) core.renderDisplayTick();
  loadSmartMoveLooks(core, *compositor);
  ASSERT_TRUE(waitForGraphicOnAir(core, *compositor)) << "fixture: the shared graphic is not on air";

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  ASSERT_EQ("moving", core.sessionState().get("takeTransition")->getString("phase"));
  for (int tick = 0; tick < 9; ++tick) (void)core.applyCommands(Json::Array{});
  const auto* midG1 = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  const auto* midG5 = findLayer(compositor->lastPlan, "take-in:tile:capture:g5");
  ASSERT_NE(midG1, nullptr) << "fixture: the first move is not mid-flight";
  ASSERT_NE(midG5, nullptr);
  const auto drawnG1 = midG1->rect;
  const auto drawnG5 = midG5->rect;

  // Wall C: the shared graphic leaves at this cut, so the re-Take opens with Clear.
  const auto taken =
      core.applyCommands(Json::Array{beginSmartMove(300.0, "op-smart-2"), smartWallC("load-scene-graph")});
  ASSERT_EQ("clearing", taken.get("takeTransition")->getString("phase")) << "fixture: nothing leaves at the re-Take";
  const auto* clearG1 = findLayer(compositor->lastPlan, "take-out:tile:capture:g1");
  ASSERT_NE(clearG1, nullptr) << "the first Clear frame is not the outgoing look";
  expectSameRect(clearG1->rect, drawnG1, "the first Clear frame keeps g1 where Program last drew it");
  const auto* clearG5 = findLayer(compositor->lastPlan, "take-out:tile:capture:g5");
  ASSERT_NE(clearG5, nullptr);
  expectSameRect(clearG5->rect, drawnG5, "g5 stays where it was drawn sliding in");

  bool moved = false;
  for (int tick = 0; tick < 200 && !moved; ++tick) {
    const auto before = core.sessionState().get("takeTransition")->getString("phase");
    (void)core.applyCommands(Json::Array{});
    if (before == "clearing") {
      const auto* g1 = findLayer(compositor->lastPlan, "take-out:tile:capture:g1");
      ASSERT_NE(g1, nullptr) << "clearing tick " << tick;
      expectSameRect(g1->rect, drawnG1, "a Clear frame moved g1");
    } else {
      ASSERT_EQ("moving", before);
      const auto* g1 = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
      ASSERT_NE(g1, nullptr) << "the first frame after Clear is not a moving frame";
      expectSameRect(g1->rect, drawnG1, "the first moving frame starts from the drawn box");
      moved = true;
    }
  }
  ASSERT_TRUE(moved) << "Clear never ended";
}

// The cold-hold variant: the re-Take's look has a cold clip, so the hold
// draws the outgoing look; it is the picture Program last drew.
TEST(TilesRenderPlan, AReTakeMidMoveIntoAColdHoldHoldsTheDrawnPicture) {
  using Json = corevideo::rpc::Json;
  auto gate = std::make_shared<corevideo::testing::ColdClipGate>();
  gate->audioPending = true;  // the hold lasts until this test opens the clip's sound
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor, gate));
  loadSmartMoveLooks(core, *compositor);
  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  for (int tick = 0; tick < 9; ++tick) (void)core.applyCommands(Json::Array{});
  const auto* midG1 = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  ASSERT_NE(midG1, nullptr) << "fixture: the first move is not mid-flight";
  const auto drawnG1 = midG1->rect;

  const Json::Array clip{Json::Object{{"routeId", "clip"}, {"mode", "fixed"}, {"mediaAssetId", "clip"},
      {"mediaAssetKind", "video"}, {"mediaAssetPath", "C:\\media\\clip.mp4"},
      {"rect", Json::Object{{"x", 0.7}, {"y", 0.7}, {"width", 0.3}, {"height", 0.3}}}}};
  const auto taken =
      core.applyCommands(Json::Array{beginSmartMove(300.0, "op-smart-2"), smartWallC("load-scene-graph", clip)});
  ASSERT_EQ("warming", taken.get("takeTransition")->getString("status")) << "fixture: the clip is not cold";
  for (int tick = 0; tick < 4; ++tick) {
    const auto* g1 = findLayer(compositor->lastPlan, "tile:capture:g1");
    ASSERT_NE(g1, nullptr) << "held tick " << tick;
    expectSameRect(g1->rect, drawnG1, "a held frame moved g1 away from where Program last drew it");
    (void)core.applyCommands(Json::Array{});
    ASSERT_EQ("warming", core.sessionState().get("takeTransition")->getString("status"));
  }
  gate->audioPending = false;
  bool released = false;
  for (int tick = 0; tick < 60 && !released; ++tick) {
    (void)core.applyCommands(Json::Array{});
    released = core.sessionState().get("takeTransition")->getString("status") != "warming";
    if (!released) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(released) << "the hold never released";
  const auto* first = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  ASSERT_NE(first, nullptr) << "the release frame is not a moving frame";
  expectSameRect(first->rect, drawnG1, "the move after the hold starts from the drawn box");
}

// Re-Take during Clear (spec 5.5): Program still shows the old look, so the new
// Take keeps that outgoing look, as a re-Take during a cold hold does. The
// first Take's look (wall B) has never reached Program and must not appear.
TEST(TilesRenderPlan, ASecondTakeDuringClearStartsFromTheLookStillOnAir) {
  using Json = corevideo::rpc::Json;
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  compositor->graphicsInstances = true;
  // A graphic tied to wall A with a 300 ms exit: leaving at the cut, it is Clear.
  // It enters at the cut to wall A (from a wall-less scene).
  (void)core.applyCommands(Json::Array{wallLessScene("load-scene-graph", "solo")});
  tieExitingGraphic(core, Json::Array{"wall-a"});
  for (int tick = 0; tick < 4; ++tick) core.renderDisplayTick();
  loadSmartMoveLooks(core, *compositor);
  ASSERT_TRUE(waitForGraphicOnAir(core, *compositor)) << "fixture: the tied graphic is not on air in wall A";
  const auto* onAirG1 = findLayer(compositor->lastPlan, "tile:capture:g1");
  ASSERT_NE(onAirG1, nullptr);
  const auto boxA = onAirG1->rect;

  const auto taken = core.applyCommands(Json::Array{beginSmartMove(), smartWallB("load-scene-graph")});
  ASSERT_EQ("clearing", taken.get("takeTransition")->getString("phase"))
      << "fixture: the tied graphic is not leaving " << taken.get("graphics")->get("sceneTies")->stringify();
  (void)core.applyCommands(Json::Array{});
  ASSERT_EQ("clearing", core.sessionState().get("takeTransition")->getString("phase"));

  // A third look while wall A is still on air.
  (void)core.applyCommands(Json::Array{beginSmartMove(300.0, "op-smart-2"), smartWallC("load-scene-graph")});
  const auto* g1 = findLayer(compositor->lastPlan, "take-in:tile:capture:g1");
  if (g1 == nullptr) g1 = findLayer(compositor->lastPlan, "take-out:tile:capture:g1");
  ASSERT_NE(g1, nullptr) << "the re-Take's first frame is not a take frame";
  expectSameRect(g1->rect, boxA, "the re-Take starts from wall A, the look still on air");
  for (const auto& layer : compositor->lastPlan.layers) {
    EXPECT_EQ(layer.layerId.find("capture:g5"), std::string::npos)
        << layer.layerId << ": wall B never reached Program, so nothing of it may be drawn";
  }
  ASSERT_NE(findLayer(compositor->lastPlan, "take-out:tile:capture:g4"), nullptr)
      << "g4 (on air in wall A, not in wall C) must leave from the outgoing look";
}

// Task 6 (#1421): mid-slide, a leaving tile's box is partly off frame. In the
// multiview it may draw only its visible part, mapped into the PGM cell, and
// never into a neighbour. The cell is computed the way buildMultiviewRenderPlan
// places it (pgmPvwTop, no source tiles, the default 1920x1080 canvas).
//
// Unbuffered, the multiview rebuilds Program's plan AFTER this tick's
// advanceTakeTransition, so the cell drawn on tick N shows the geometry
// Program draws on tick N+1. The test pairs them that way, so the expected
// clip comes from Program's own plan, not from the multiview layer under test.
TEST(TilesStudioTest, ProgramCellClipsATileSlidingOffFrame) {
  RecordingCompositor* compositor = nullptr;
  MediaCore core(smartMoveModules(&compositor));
  (void)core.applyCommands(corevideo::rpc::Json::Array{corevideo::rpc::Json{corevideo::rpc::Json::Object{
      {"type", corevideo::rpc::Json{"configure-multiviewer"}}, {"layoutMode", corevideo::rpc::Json{"pgmPvwTop"}}}}});
  loadSmartMoveLooks(core, *compositor);
  const auto cell = corevideo::compositor::centeredAspectRect(
      corevideo::compositor::computeMultiviewLayout("pgmPvwTop", 0).programCell, 1920.f, 1080.f);
  ASSERT_GT(cell.width, 0.f);
  ASSERT_LT(cell.width, 1.f) << "pgmPvwTop: the PGM cell is a part of the multiview";
  const auto inCell = [&](float x, float y, float w, float h) {
    return corevideo::modules::CompositorLayerRect{cell.x + x * cell.width, cell.y + y * cell.height,
                                                   w * cell.width, h * cell.height};
  };

  take(core, beginSmartMove(), smartWallB("load-scene-graph"));
  ASSERT_NE(findLayer(compositor->lastMultiviewPlan, "multiview-pgm:take-out:tile:capture:g4"), nullptr)
      << "the PGM cell does not show the leaving tile";
  bool sawPartlyOff = false;
  for (int tick = 0; tick < 40; ++tick) {
    const auto* cellLayer = findLayer(compositor->lastMultiviewPlan, "multiview-pgm:take-out:tile:capture:g4");
    if (cellLayer == nullptr) break;  // the cell has settled
    const auto drawn = *cellLayer;
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
    const auto* program = findLayer(compositor->lastPlan, "take-out:tile:capture:g4");
    if (program == nullptr) break;
    const auto& r = program->rect;
    expectSameRect(drawn.rect, inCell(r.x, r.y, r.width, r.height), "the cell shows Program's next box");
    const bool partlyOff = (r.x < -1e-4f || r.y < -1e-4f || r.x + r.width > 1.f + 1e-4f ||
                            r.y + r.height > 1.f + 1e-4f) &&
                           r.x < 1.f && r.y < 1.f && r.x + r.width > 0.f && r.y + r.height > 0.f;
    if (!partlyOff) continue;
    sawPartlyOff = true;
    // The visible part: the box within the frame (and within any clip of its own).
    float left = std::max(0.f, r.x), top = std::max(0.f, r.y);
    float right = std::min(1.f, r.x + r.width), bottom = std::min(1.f, r.y + r.height);
    if (program->hasClipRect) {
      left = std::max(left, program->clipRect.x);
      top = std::max(top, program->clipRect.y);
      right = std::min(right, program->clipRect.x + program->clipRect.width);
      bottom = std::min(bottom, program->clipRect.y + program->clipRect.height);
    }
    ASSERT_GT(right, left);
    ASSERT_GT(bottom, top);
    const auto& mv = drawn.rect;
    EXPECT_TRUE(mv.x < cell.x - 1e-4f || mv.y < cell.y - 1e-4f || mv.x + mv.width > cell.x + cell.width + 1e-4f ||
                mv.y + mv.height > cell.y + cell.height + 1e-4f)
        << "tick " << tick << ": the mapped box extends outside the cell, so only the clip keeps it in";
    ASSERT_TRUE(drawn.hasClipRect);
    expectSameRect(drawn.clipRect, inCell(left, top, right - left, bottom - top),
                   "the clip is exactly the visible part, mapped into the cell");
    EXPECT_GT(drawn.opacity, 0.f) << "tick " << tick;
  }
  EXPECT_TRUE(sawPartlyOff) << "fixture: g4 was never seen partly off frame mid-slide";
}

// THE PROPERTY (owner report, live broadcast 2026-09-09: "Tiles background still
// refreshing on cut to program, that should be seamless"): the wall's LIVE
// background feed rode the same 1500ms kTilesStaleFrameMs admission the tiles
// do, so one beat of its frames lapsing across the take dropped the
// `tiles-source-bg:` layer entirely — program fell through to the solid colour
// and the picture popped back when frames resumed. A background that is being
// drawn must survive the beat.
TEST(TilesRenderPlan, AWallsLiveBackgroundSurvivesATakeAcrossAStaleBeat) {
  auto modules = corevideo::modules::createStubModules();
  auto ownedCompositor = std::make_unique<RecordingCompositor>();
  RecordingCompositor* compositor = ownedCompositor.get();
  modules.compositor = std::move(ownedCompositor);
  // The background source is a real feed on the same device, but NOT a wall
  // member — exactly how the operator configures it (a gallery member choice
  // promoted to the backdrop).
  std::vector<std::string> feeds = wallMembers();
  feeds.push_back("capture:bg");
  auto ownedDevice = std::make_unique<LiveWallCaptureDevice>(feeds);
  LiveWallCaptureDevice* device = ownedDevice.get();
  modules.captureDevice = std::move(ownedDevice);
  MediaCore core(std::move(modules));

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      wallLessScene("load-scene-graph", "solo"),
      wallSceneWithBackground("set-preview-scene", "gallery", wallMembers(), "capture:bg")});
  settlePreviewWall(core, *compositor, wallMembers().size());
  ASSERT_NE(findLayer(compositor->lastPreviewPlan, "tiles-source-bg:tiles:gallery"), nullptr)
      << "precondition: the live background must be drawn on the preview wall before the take";

  // Lapse every feed — the background's included — past kTilesStaleFrameMs AND
  // kTilesHoldWindowMs. FREEZE, not pause: the frames keep arriving with a held
  // frameId, which is what a real Zoom or capture source does. The source is
  // still there; only its age has grown.
  //
  // #1074 review / #1071: these are LOCAL (capture:) members, which no longer
  // age out on a frozen frameId, so the wall no longer goes all-stale here and
  // the old "wall went empty" precondition cannot hold by design. The claim
  // under test is the background's, and it is asserted directly: frozen far
  // past both thresholds, the backdrop is still drawn before the take.
  device->freeze();
  const int pastHoldWindow = static_cast<int>(corevideo::compositor::kTilesHoldWindowMs / kTickMs) + 20;
  for (int tick = 0; tick < pastHoldWindow; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
  }
  ASSERT_NE(findLayer(compositor->lastPreviewPlan, "tiles-source-bg:tiles:gallery"), nullptr)
      << "the frozen background must still be drawn on the preview wall past the stale beat";
  EXPECT_EQ(tileLayers(compositor->lastPreviewPlan).size(), wallMembers().size())
      << "frozen local members keep their tiles (only zoom: members age out)";

  take(core, wallSceneWithBackground("load-scene-graph", "gallery", wallMembers(), "capture:bg"),
       wallLessScene("set-preview-scene", "solo"));

  const auto* background = findLayer(compositor->lastPlan, "tiles-source-bg:tiles:gallery");
  ASSERT_NE(background, nullptr)
      << "the wall's live background vanished on the first PROGRAM frame — the cut showed the "
         "solid colour and the backdrop popped back when frames resumed";
  EXPECT_EQ(background->sourceId, "capture:bg");
  EXPECT_EQ(background->participantId, "capture:bg");
  EXPECT_EQ(background->kind, "participant-video");
}

// The converse, and the "never invent a source" rule: holding the background is
// evidence-based, not memory-based. A background source with NO frame in the
// gather — never arrived, or genuinely departed after having been drawn — is
// refused exactly as it is today. Emitting it anyway would paint a solid slab
// over the wall background (resolveLayers) — the bus-health slate today (#535
// slice 4a), the pink colorFromParticipantId() tile before that — which is
// worse than the pop this fix removes.
TEST(TilesRenderPlan, AStaleBackgroundIsHeldButAnAbsentOneIsNeverFabricated) {
  MediaCore core;
  const auto command = corevideo::rpc::Json::parse(R"({"type":"load-scene-graph","sceneId":"pinned","routes":[],
    "tiles":{"layerId":"tiles:pinned","members":["zoom:1"],
      "style":{"backgroundSourceId":"zoom:background","backgroundColor":"#123456"}}})");
  ASSERT_TRUE(command.has_value());
  core.applyCommands(corevideo::rpc::Json::Array{*command});

  // Drawn, fresh.
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:background", true, 0}});
  ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tiles-source-bg:tiles:pinned"), nullptr);

  // Still present, merely frozen well past kTilesStaleFrameMs — HELD.
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:background", true, 60000}});
  EXPECT_NE(findLayer(core.lastRenderPlanForTest(), "tiles-source-bg:tiles:pinned"), nullptr)
      << "a background frozen for a beat must not vanish from the plan";

  // Departed: the frame is gone from the gather entirely — RELEASED, not held.
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:background", false, 0}});
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tiles-source-bg:tiles:pinned"), nullptr)
      << "a departed background source was fabricated into the plan";

  // Never arrived: no entry at all — same refusal.
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tiles-source-bg:tiles:pinned"), nullptr);

  // And the wall never ships an empty plan either way: its own solid background
  // is above the admission gate and is what program falls back to.
  EXPECT_NE(findLayer(core.lastRenderPlanForTest(), "tiles-bg:tiles:pinned"), nullptr);
}

namespace {
using corevideo::core::SourceRegistry;

const SourceRegistry::Source* findRegisteredSource(
    const std::shared_ptr<const SourceRegistry::Snapshot>& snapshot, const std::string& sourceId) {
  if (!snapshot) return nullptr;
  for (const auto& source : snapshot->sources) {
    if (source.token.sourceId.value == sourceId) return &source;
  }
  return nullptr;
}
}  // namespace

// Task 4: the wall is the first real consumer of SourceRegistry — it registers
// as a Kind::Composed source the tick it becomes live, with its five
// capture-only fields left nullopt (a wall has no SDK handle, no availability
// concept, and is never subscribed — SourceRegistry::Kind::Composed).
TEST(TilesRenderPlan, ALiveWallRegistersAsAComposedSourceInTheRegistry) {
  MediaCore core;
  loadWall(core, {"zoom:1", "zoom:2"});

  // Bind the shared_ptr before taking a pointer into it (SourceRegistryComposedTest's
  // own rule) - `findRegisteredSource(core.sourceRegistrySnapshotForTest(), ...)` as
  // one expression leaves `wall` dangling the instant the temporary shared_ptr's
  // refcount drops to zero at the semicolon.
  const auto snapshot = core.sourceRegistrySnapshotForTest();
  const auto* wall = findRegisteredSource(snapshot, "tiles:s");
  ASSERT_NE(wall, nullptr) << "a live wall must appear in the SourceRegistry snapshot";
  EXPECT_EQ(wall->kind, SourceRegistry::Kind::Composed);
  EXPECT_FALSE(wall->personId.has_value());
  EXPECT_FALSE(wall->externalId.has_value());
  EXPECT_FALSE(wall->availability.has_value());
  EXPECT_FALSE(wall->subscriptionRequested.has_value());
  EXPECT_FALSE(wall->subscriptionObserved.has_value());
}

// Lifetime is "named by a live scene" (parent spec section 2) — the SAME rule
// tilesWallSources_.releaseAllExcept already implements one level down. Once
// no scene on either bus names the wall, it must be genuinely gone from the
// registry, not tombstoned (a wall has no provider process to fence).
TEST(TilesRenderPlan, AWallNoSceneReferencesIsGoneFromTheRegistry) {
  MediaCore core;
  loadWall(core, {"zoom:1"});
  ASSERT_NE(findRegisteredSource(core.sourceRegistrySnapshotForTest(), "tiles:s"), nullptr);

  (void)core.applyCommands(corevideo::rpc::Json::Array{wallLessScene("load-scene-graph", "solo")});

  EXPECT_EQ(findRegisteredSource(core.sourceRegistrySnapshotForTest(), "tiles:s"), nullptr)
      << "a wall no scene still names must be gone from the registry, not merely departed";
}

// A wall released and then re-cued under the SAME scene id is a NEW source,
// never a resurrection of the old registry entry — mirroring
// core::TilesWallSource's own "a recreated wall starts at generation 0, never
// continuing a retired one's count." The registry has no generation counter
// per composed source to reuse, so the discriminator is the registry-minted
// instanceId: install() mints a fresh one from the CURRENT revision every
// time, so a genuinely new install() call can never mint the same value twice.
TEST(TilesRenderPlan, AWallReleasedAndReCuedRegistersAsANewSource) {
  MediaCore core;
  loadWall(core, {"zoom:1"});
  // Bind each snapshot before taking a pointer into it — see the comment on
  // the headline registration test above for why the unbound one-expression
  // form dangles.
  const auto firstSnapshot = core.sourceRegistrySnapshotForTest();
  const auto* first = findRegisteredSource(firstSnapshot, "tiles:s");
  ASSERT_NE(first, nullptr);
  const auto firstInstanceId = first->token.instanceId.value;

  (void)core.applyCommands(corevideo::rpc::Json::Array{wallLessScene("load-scene-graph", "solo")});
  ASSERT_EQ(findRegisteredSource(core.sourceRegistrySnapshotForTest(), "tiles:s"), nullptr);

  loadWall(core, {"zoom:1"});
  const auto secondSnapshot = core.sourceRegistrySnapshotForTest();
  const auto* second = findRegisteredSource(secondSnapshot, "tiles:s");
  ASSERT_NE(second, nullptr) << "re-cueing the same scene id must register again";
  EXPECT_NE(second->token.instanceId.value, firstInstanceId)
      << "a re-cued wall is a NEW registry entry, not the old one come back";
}

// Review round 1, Finding 1: a plain "exactly one entry" count is near-
// unfalsifiable here. `sources_` is a std::map keyed by sourceId, so ONE key
// can never hold two entries by construction, and "never zero" is already
// covered by ALiveWallRegistersAsAComposedSourceInTheRegistry above. Worse:
// delete registeredWallIds_ entirely and add() answers Conflict on every
// tick (taking the registry mutex 60x/s on the render path) while this count
// assertion STILL passes, because a refused add() neither creates a second
// entry nor bumps any counter this test reads.
//
// The falsifiable property is identity, not count: install() mints a fresh
// instanceId as `epoch + ":" + revision` on every real add() call, so the
// realistic regression this guards against — someone drops the guard and
// instead removes-and-re-adds every tick — mints a NEW instanceId every
// frame, which this assertion catches and a count assertion cannot.
TEST(TilesRenderPlan, ALiveWallKeepsTheSameRegistryIdentityAcrossManyTicks) {
  MediaCore core;
  loadWall(core, {"zoom:1"});

  const auto firstSnapshot = core.sourceRegistrySnapshotForTest();
  const auto* first = findRegisteredSource(firstSnapshot, "tiles:s");
  ASSERT_NE(first, nullptr);
  const auto firstInstanceId = first->token.instanceId.value;

  for (int tick = 0; tick < 25; ++tick) {
    (void)core.applyCommands(corevideo::rpc::Json::Array{});
  }

  const auto laterSnapshot = core.sourceRegistrySnapshotForTest();
  const auto count = std::count_if(laterSnapshot->sources.begin(), laterSnapshot->sources.end(),
      [](const auto& source) { return source.token.sourceId.value == "tiles:s"; });
  ASSERT_EQ(count, 1) << "never zero (a lost registration) across a live wall's steady state";
  const auto* later = findRegisteredSource(laterSnapshot, "tiles:s");
  ASSERT_NE(later, nullptr);
  EXPECT_EQ(later->token.instanceId.value, firstInstanceId)
      << "a live wall's registration must be the SAME entry across ticks, "
      << "never removed-and-re-added (which would mint a fresh instanceId)";
}

// #1073: "name each tile" puts one lower-third-styled name line inside each
// member tile, from the same overlay raster path the scene key uses.
namespace {

void loadNamedWall(MediaCore& core, const std::vector<std::string>& members, bool nameEachTile,
                   double gutterPercent = 0.741) {
  corevideo::rpc::Json::Array memberJson;
  for (const auto& member : members) memberJson.push_back(corevideo::rpc::Json{member});
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{"named"}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
          {"tiles", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"layerId", corevideo::rpc::Json{"tiles:named"}},
              {"members", corevideo::rpc::Json{memberJson}},
              {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"nameEachTile", corevideo::rpc::Json{nameEachTile}},
                  {"gutterPercent", corevideo::rpc::Json{gutterPercent}},
                  {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}}}}},
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"set-source-policy"}},
          {"sourceId", corevideo::rpc::Json{"zoom:1"}},
          {"displayName", corevideo::rpc::Json{"Ada Lovelace"}}}},
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"set-source-policy"}},
          {"sourceId", corevideo::rpc::Json{"capture:cam0"}},
          {"displayName", corevideo::rpc::Json{"Wide camera"}}}}});
}

int countNameLines(const corevideo::modules::CompositorRenderPlan& plan) {
  return static_cast<int>(std::count_if(plan.layers.begin(), plan.layers.end(),
      [](const auto& layer) { return layer.layerId.rfind("tile-name:", 0) == 0; }));
}

}  // namespace

TEST(TilesNameLines, EachNamedMemberGetsOneLowerThirdStyledLineInsideItsTile) {
  MediaCore core;
  loadNamedWall(core, {"zoom:1", "capture:cam0", "zoom:2"}, true);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"capture:cam0", true, 0}, {"zoom:2", true, 0}});
  const auto& plan = core.lastRenderPlanForTest();
  EXPECT_TRUE(core.tilesLayerForTest().style.nameEachTile);
  // zoom:2 has no known name: no line, nothing invented.
  EXPECT_EQ(countNameLines(plan), 2);
  EXPECT_EQ(findLayer(plan, "tile-name:zoom:2"), nullptr);
  for (const auto& [member, expected] : std::vector<std::pair<std::string, std::string>>{
           {"zoom:1", "Ada Lovelace"}, {"capture:cam0", "Wide camera"}}) {
    const auto* tile = findLayer(plan, "tile:" + member);
    const auto* line = findLayer(plan, "tile-name:" + member);
    ASSERT_NE(tile, nullptr) << member;
    ASSERT_NE(line, nullptr) << member;
    EXPECT_EQ(line->kind, "overlay");
    EXPECT_TRUE(line->hasOverlayContent);
    EXPECT_EQ(line->sourceId, member);
    EXPECT_TRUE(line->participantId.empty());  // a text layer, never a frame lookup
    EXPECT_EQ(line->overlay.title, expected);
    EXPECT_TRUE(line->overlay.org.empty());    // top line only
    EXPECT_TRUE(line->overlay.text.empty());
    EXPECT_TRUE(line->overlay.appearance.enabled);
    EXPECT_EQ(line->overlay.appearance.titleSize, 0);
    EXPECT_EQ(line->overlay.keyPhase, "on-air");
    EXPECT_TRUE(line->overlay.holdLastRaster);  // previous raster, never a bare bar, while preparing
    EXPECT_GT(line->order, tile->order);
    // Inside the tile rect.
    EXPECT_GE(line->rect.x, tile->rect.x - 1e-6f);
    EXPECT_GE(line->rect.y, tile->rect.y - 1e-6f);
    EXPECT_LE(line->rect.x + line->rect.width, tile->rect.x + tile->rect.width + 1e-6f);
    EXPECT_LE(line->rect.y + line->rect.height, tile->rect.y + tile->rect.height + 1e-6f);
    // Scaled with the tile: a 3-up tile is well under the full-size key.
    EXPECT_LT(line->overlay.appearance.nameSize, 42.0);
    EXPECT_GE(line->overlay.appearance.nameSize, 18.0);
  }
}

TEST(TilesNameLines, TheOptionOffEmitsNoLineEvenWhenNamesAreKnown) {
  MediaCore core;
  loadNamedWall(core, {"zoom:1", "capture:cam0"}, false);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"capture:cam0", true, 0}});
  EXPECT_FALSE(core.tilesLayerForTest().style.nameEachTile);
  EXPECT_EQ(countNameLines(core.lastRenderPlanForTest()), 0);
}

TEST(TilesNameLines, LinesFollowMembershipAndNeverOutnumberTheTiles) {
  MediaCore core;
  loadNamedWall(core, {"zoom:1", "capture:cam0"}, true);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"capture:cam0", true, 0}});
  EXPECT_EQ(countNameLines(core.lastRenderPlanForTest()), 2);
  // A Zoom member stalled past the hold window (#1074) leaves the wall, and its
  // name goes with it. (Only zoom: members age out on frame age, #1071, so the
  // stale one here is the Zoom guest; 10 s is past the 4 s hold window.)
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 10000}, {"capture:cam0", true, 0}});
  const auto& plan = core.lastRenderPlanForTest();
  EXPECT_EQ(findLayer(plan, "tile:zoom:1"), nullptr);
  EXPECT_EQ(findLayer(plan, "tile-name:zoom:1"), nullptr);
  EXPECT_NE(findLayer(plan, "tile-name:capture:cam0"), nullptr);
  EXPECT_EQ(countNameLines(plan), 1);
  // A member that departs entirely takes its line.
  loadNamedWall(core, {"zoom:1"}, true);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tile-name:capture:cam0"), nullptr);
  EXPECT_EQ(countNameLines(core.lastRenderPlanForTest()), 1);
}

namespace {
// A wall of `count` named members through the REAL solver (defaults: 16:9,
// 0.741% gutter and margin), returning (tiles drawn, name lines emitted).
std::pair<int, int> namedWallCounts(int count) {
  MediaCore core;
  std::vector<std::string> members;
  std::vector<corevideo::compositor::TilesMemberFrameAge> ages;
  for (int i = 1; i <= count; ++i) {
    members.push_back("zoom:" + std::to_string(i));
    ages.push_back({"zoom:" + std::to_string(i), true, 0});
  }
  loadNamedWall(core, members, true);
  for (const auto& member : members) {
    (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "set-source-policy"},
        {"sourceId", member}, {"displayName", "Guest " + member}});
  }
  core.setTilesMemberFrameAgesForTest(ages);
  const auto& plan = core.lastRenderPlanForTest();
  return {countLayersOfKind(plan, "participant-video"), countNameLines(plan)};
}
}  // namespace

// The readable threshold is judged against the solver's real tile heights
// (margins and gutters included), never an idealised 1/N (#1073 review).
TEST(TilesNameLines, TheRealSolverDecidesHowManyNamesAWallCarries) {
  EXPECT_EQ(namedWallCounts(42), (std::pair<int, int>{42, 42}));  // 7x6: 149.1 px tiles, 29.3% band
  EXPECT_EQ(namedWallCounts(49), (std::pair<int, int>{49, 49}));  // 7x7: 145.1 px tiles, 30.1% band
  EXPECT_EQ(namedWallCounts(50), (std::pair<int, int>{50, 0}));   // 8x7, width-bound: 129.9 px, 33.6%
  EXPECT_EQ(namedWallCounts(64), (std::pair<int, int>{64, 0}));   // 8x8: 126.0 px tiles, 34.7%
}

// A pinned tile is laid out from its own override rect, not the grid; its
// name sits inside THAT rect, inset by the decoration where it is wider than
// the gutter (a rounded corner must not swallow the band).
TEST(TilesNameLines, APinnedTilesNameSitsInsideItsOwnRectClearOfTheRoundedCorner) {
  MediaCore core;
  const auto command = corevideo::rpc::Json::parse(R"({"type":"load-scene-graph","sceneId":"pinned","routes":[],
    "tiles":{"layerId":"tiles:pinned","members":["zoom:1","zoom:2"],
      "style":{"nameEachTile":true,"backgroundColor":"#123456","borderShape":"rounded","borderThickness":6,"cornerRadius":48},
      "overrides":{"zoom:1":{"rect":{"x":0.55,"y":0.5,"w":0.4,"h":0.4}}}}})");
  ASSERT_TRUE(command.has_value());
  (void)core.applyCommands(corevideo::rpc::Json::Array{*command,
      corevideo::rpc::Json::Object{{"type", "set-source-policy"}, {"sourceId", "zoom:1"}, {"displayName", "Pinned guest"}},
      corevideo::rpc::Json::Object{{"type", "set-source-policy"}, {"sourceId", "zoom:2"}, {"displayName", "Grid guest"}}});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"zoom:2", true, 0}});
  const auto& plan = core.lastRenderPlanForTest();
  const auto* pinned = findLayer(plan, "tile:zoom:1");
  const auto* line = findLayer(plan, "tile-name:zoom:1");
  ASSERT_NE(pinned, nullptr); ASSERT_NE(line, nullptr);
  EXPECT_NEAR(pinned->rect.x, .55f, 1e-6f); EXPECT_NEAR(pinned->rect.width, .4f, 1e-6f);
  // Inside the pinned rect.
  EXPECT_GE(line->rect.x, pinned->rect.x);
  EXPECT_LE(line->rect.x + line->rect.width, pinned->rect.x + pinned->rect.width + 1e-6f);
  EXPECT_LE(line->rect.y + line->rect.height, pinned->rect.y + pinned->rect.height + 1e-6f);
  // Inset by border + corner bite (6 + 48*(1-1/sqrt2) = 20.06 px), which beats
  // the 8 px gutter: measured in canvas px on both axes.
  const double bite = 6 + 48 * (1 - 1 / std::sqrt(2.0));
  EXPECT_NEAR((line->rect.x - pinned->rect.x) * 1920, bite, .05);
  EXPECT_NEAR(((pinned->rect.y + pinned->rect.height) - (line->rect.y + line->rect.height)) * 1080, bite, .05);
  // The grid member next to it is named too, from its own (grid) rect.
  const auto* grid = findLayer(plan, "tile:zoom:2");
  const auto* gridLine = findLayer(plan, "tile-name:zoom:2");
  ASSERT_NE(grid, nullptr); ASSERT_NE(gridLine, nullptr);
  EXPECT_LE(gridLine->rect.x + gridLine->rect.width, grid->rect.x + grid->rect.width + 1e-6f);
}

// A steady wall memoises its placements; a moved tile, a renamed member or a
// restyled scene invalidates them. Observable only through the output: the
// same plan twice, then a different one after each change.
TEST(TilesNameLines, TheMemoNeverServesAStalePlacement) {
  MediaCore core;
  loadNamedWall(core, {"zoom:1"}, true);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  const auto first = *findLayer(core.lastRenderPlanForTest(), "tile-name:zoom:1");
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  const auto again = *findLayer(core.lastRenderPlanForTest(), "tile-name:zoom:1");
  EXPECT_EQ(first.rect.x, again.rect.x); EXPECT_EQ(first.overlay.title, again.overlay.title);
  // Rename: the title follows.
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "set-source-policy"}, {"sourceId", "zoom:1"}, {"displayName", "Renamed"}});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tile-name:zoom:1")->overlay.title, "Renamed");
  // Restyle: the look follows.
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "set-brand-kit"},
      {"lowerThirdAppearance", corevideo::rpc::Json::Object{{"anchor", "upper-left"}}}});
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  const auto restyled = *findLayer(core.lastRenderPlanForTest(), "tile-name:zoom:1");
  EXPECT_EQ(restyled.overlay.keyPosition, "upper-left");
  EXPECT_LT(restyled.rect.y, first.rect.y);
  // Reflow (a second member): the tile moved, so did the band.
  loadNamedWall(core, {"zoom:1", "capture:cam0"}, true);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}, {"capture:cam0", true, 0}});
  EXPECT_NE(findLayer(core.lastRenderPlanForTest(), "tile-name:zoom:1")->rect.width, restyled.rect.width);
}

TEST(TilesNameLines, TheSceneLowerThirdAppearanceIsTheLook) {
  MediaCore core;
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "set-brand-kit"},
      {"lowerThirdAppearance", corevideo::rpc::Json::Object{{"preset", "broadcast"}, {"anchor", "lower-right"},
          {"nameSize", 60}, {"nameColor", "#FFEE00"}, {"fontFamily", "Georgia"}}}});
  loadNamedWall(core, {"zoom:1"}, true);
  core.setTilesMemberFrameAgesForTest({{"zoom:1", true, 0}});
  const auto& plan = core.lastRenderPlanForTest();
  const auto* tile = findLayer(plan, "tile:zoom:1");
  const auto* line = findLayer(plan, "tile-name:zoom:1");
  ASSERT_NE(tile, nullptr); ASSERT_NE(line, nullptr);
  EXPECT_EQ(line->overlay.appearance.preset, "broadcast");
  EXPECT_EQ(line->overlay.appearance.nameColor, "#FFEE00");
  EXPECT_EQ(line->overlay.appearance.fontFamily, "Georgia");
  EXPECT_EQ(line->overlay.fontFamily, "Georgia");
  EXPECT_EQ(line->overlay.keyPosition, "lower-right");
  // A 1-up tile fills the wall (minus margin): the line is the scene key's size.
  EXPECT_NEAR(line->overlay.appearance.nameSize, 60.0 * tile->rect.height, 1e-6);
  // Anchored at the tile's lower-right corner, inset by the gutter.
  EXPECT_GT(line->rect.x, tile->rect.x + tile->rect.width * .3f);
  EXPECT_NEAR(line->rect.x + line->rect.width, tile->rect.x + tile->rect.width - 0.00741f / (16.f / 9.f), 1e-4f);
}

#if COREVIDEO_WITH_D3D11
// #1074: inspect pixels drawn by D3D11 from the real source-bus/gather policy.
// The synthetic tick clock drives membership; the bus's separate steady clock
// drives black-picture policy, hence the explicit bounded real-time interval.
TEST(TilesGpuPicture, HeldBlackRecoveryAndDepartureMatchTheActualPicture) {
  corevideo::core::ComApartmentLifetime apartment;
  corevideo::test::MonitorTestMode mode(false);
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(modules.compositor);
  mode.verify(*modules.compositor, "TilesGpuPicture");
  auto blackGuest = std::make_shared<ControllableZoomSource>("1", 0xffff3020u);
  auto holdGuest = std::make_shared<ControllableZoomSource>("2", 0xff20e040u);
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({blackGuest, holdGuest});
  loadWall(core, {"zoom:1", "zoom:2"});
  const auto blackPolicy = corevideo::rpc::Json::parse(
      R"({"type":"set-source-policy","sourceId":"zoom:1","dropoutPolicy":"black"})");
  ASSERT_TRUE(blackPolicy);
  (void)core.applyCommands({*blackPolicy});
  const auto tick = [&](int count) {
    for (int i = 0; i < count; ++i) (void)core.applyCommands(corevideo::rpc::Json::Array{});
  };
  const auto picture = [&](const std::string& id) -> uint32_t {
    const auto* tile = findLayer(core.lastRenderPlanForTest(), "tile:zoom:" + id);
    if (!tile) { EXPECT_TRUE(false) << "No slot for " << id; return 0; }
    const auto& frame = core.lastProgramFrameForTest();
    EXPECT_EQ(frame.renderer, "d3d11");
    const auto& preview = frame.preview;
    if (preview.width <= 0 || preview.height <= 0 || preview.bgra.empty()) {
      EXPECT_TRUE(false) << "No actual D3D11 readback"; return 0;
    }
    const int x = std::clamp(static_cast<int>((tile->rect.x + tile->rect.width * .5f) * preview.width), 0, preview.width - 1);
    const int y = std::clamp(static_cast<int>((tile->rect.y + tile->rect.height * .5f) * preview.height), 0, preview.height - 1);
    const size_t offset = static_cast<size_t>((y * preview.width + x) * 4);
    return (static_cast<uint32_t>(preview.bgra[offset + 3]) << 24) |
        (static_cast<uint32_t>(preview.bgra[offset + 2]) << 16) |
        (static_cast<uint32_t>(preview.bgra[offset + 1]) << 8) | preview.bgra[offset];
  };
  tick(10);
  EXPECT_EQ(picture("1"), 0xffff3020u);
  EXPECT_EQ(picture("2"), 0xff20e040u);
  const auto original = core.lastRenderPlanForTest();
  ASSERT_NE(findLayer(original, "tile:zoom:1"), nullptr);
  ASSERT_NE(findLayer(original, "tile:zoom:2"), nullptr);

  blackGuest->freeze(); holdGuest->freeze();
  tick(100); // 1700 ms of actual production gather ticks; no age injection.
  std::this_thread::sleep_for(std::chrono::milliseconds(1600));
  tick(1);
  for (const auto& id : {"1", "2"}) {
    const auto* held = findLayer(core.lastRenderPlanForTest(), std::string("tile:zoom:") + id);
    ASSERT_NE(held, nullptr);
    EXPECT_TRUE(held->tilesHeld);
    const auto* before = findLayer(original, std::string("tile:zoom:") + id);
    EXPECT_NEAR(held->rect.x, before->rect.x, 1e-6);
    EXPECT_NEAR(held->rect.y, before->rect.y, 1e-6);
    EXPECT_NEAR(held->rect.width, before->rect.width, 1e-6);
    EXPECT_NEAR(held->rect.height, before->rect.height, 1e-6);
  }
  EXPECT_EQ(picture("1"), 0xff000000u) << "black policy must change actual pixels";
  EXPECT_EQ(picture("2"), 0xff20e040u) << "hold policy must retain the guest picture";

  blackGuest->setPicture(0xff3050ffu); blackGuest->advance();
  holdGuest->setPicture(0xffe0c020u); holdGuest->advance();
  tick(10);
  EXPECT_EQ(picture("1"), 0xff3050ffu);
  EXPECT_EQ(picture("2"), 0xffe0c020u);
  ASSERT_NE(findLayer(core.lastRenderPlanForTest(), "tile:zoom:1"), nullptr);
  EXPECT_FALSE(findLayer(core.lastRenderPlanForTest(), "tile:zoom:1")->tilesHeld);

  blackGuest->freeze(); holdGuest->freeze();
  tick(100);
  blackGuest->gone(); tick(1);
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tile:zoom:1"), nullptr);
  EXPECT_EQ(picture("2"), 0xffe0c020u);
  tick(145); // 246 * 17 ms > four seconds since the last new frame.
  EXPECT_EQ(findLayer(core.lastRenderPlanForTest(), "tile:zoom:2"), nullptr);
}

// Task 6 (#1421): a Smart move slides a tile past the frame edge. Layer rect
// {-0.25,0,0.5,0.5} of a 320x180 target: only x 0..80, y 0..90 is visible.
// The source is red on its left half and green on its right half, so the
// visible part must be green only. Red there means the layer was squeezed
// into the visible box (stretched); anything past x 80 means it wrapped or
// spilled. The adapter reports any draw failure in its warnings.
TEST(TilesGpuPicture, AParticipantLayerPartlyOffFrameDrawsOnlyItsVisiblePart) {
  corevideo::core::ComApartmentLifetime apartment;
  corevideo::test::MonitorTestMode mode(false);
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor);
  mode.verify(*compositor, "TilesGpuPicture");
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 320; plan.height = 180; plan.fps = 60;
  plan.sceneId = "off-frame"; plan.renderPlanId = "off-frame";
  corevideo::modules::CompositorRenderPlanLayer background;
  background.layerId = "background"; background.kind = "tiles-background"; background.order = 0;
  background.rect = {0, 0, 1, 1}; background.hasFillColor = true; background.fillColor = "#000000";
  corevideo::modules::CompositorRenderPlanLayer tile;
  tile.layerId = "take-out:tile:zoom:test"; tile.sourceId = "zoom:test"; tile.participantId = "test";
  tile.kind = "participant-video"; tile.fitMode = "stretch"; tile.order = 1;
  tile.rect = {-0.25f, 0.f, 0.5f, 0.5f};
  plan.layers = {background, tile};
  corevideo::modules::VideoFrame source;
  source.participantId = "test"; source.width = source.pixelWidth = source.naturalWidth = 64;
  source.height = source.pixelHeight = source.naturalHeight = 64; source.pixelStride = 256; source.frameId = 1;
  auto pixels = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, 0);
  for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
    const size_t at = (static_cast<size_t>(y) * 64 + x) * 4;
    (*pixels)[at + (x < 32 ? 2 : 1)] = 255;  // BGRA: red left half, green right half
    (*pixels)[at + 3] = 255;
  }
  source.pixels = pixels;

  const auto rendered = compositor->render(plan, {source});
  ASSERT_TRUE(rendered.gpuComposed);
  for (const auto& warning : rendered.warnings) EXPECT_TRUE(false) << "D3D11 warning: " << warning;
  const auto& image = rendered.preview;
  ASSERT_EQ(image.width, 320); ASSERT_EQ(image.height, 180);
  const auto at = [&](int x, int y, int c) { return image.bgra[(static_cast<size_t>(y) * 320 + x) * 4 + c]; };
  // The visible part: the source's right (green) half, unsqueezed.
  for (const int x : {6, 40, 76}) {
    EXPECT_GT(at(x, 45, 1), 240) << "x=" << x;
    EXPECT_LT(at(x, 45, 2), 16) << "x=" << x << ": red means the off-frame half was squeezed in";
  }
  // Nothing wraps to the right edge, spills right of the box, or below it.
  for (const auto& p : std::vector<std::pair<int, int>>{{90, 45}, {200, 45}, {316, 45}, {40, 135}, {316, 135}}) {
    for (int c = 0; c < 3; ++c) EXPECT_LE(at(p.first, p.second, c), 2) << "x=" << p.first << " y=" << p.second;
  }
}
#endif

// P4 Task 3: a tile plate (a graphics layer naming the tile it rides in
// graphicsTileLayerId) moves with its member while the wall animates. It keeps
// its offset from the anchored corner, is never resized (ruling 3), and fades
// with the tile.
TEST(TilesRenderPlan, PlateFollowsItsMemberWhileTheWallAnimates) {
  corevideo::compositor::TilesPlanAnimation animation;
  corevideo::modules::CompositorRenderPlanLayer tile;
  tile.kind = "participant-video"; tile.layerId = "tile:zoom:7"; tile.participantId = "7";
  tile.rect = {0.f, 0.f, .5f, .5f};
  corevideo::modules::CompositorRenderPlanLayer plate;
  plate.kind = "overlay"; plate.hasOverlayContent = true; plate.layerId = "graphics:plate-7";
  plate.graphicsInstanceId = "plate-7"; plate.graphicsTileLayerId = "tile:zoom:7";
  plate.overlay.keyPosition = "lower-left";
  plate.opacity = .8f;
  const float plateW = 560.f / 1920.f, plateH = 84.f / 1080.f;
  const auto placeIn = [&](const corevideo::modules::CompositorLayerRect& r) {
    plate.rect = {r.x + 16.f / 1920.f, r.y + r.height - 16.f / 1080.f - plateH, plateW, plateH};
  };
  // Settle the wall at x 0.0.
  corevideo::modules::CompositorRenderPlan plan;
  plan.layers = {tile};
  animation.advance(plan, "scene:wall", true, true, 400, 0);
  plan.layers = {tile};
  animation.advance(plan, "scene:wall", true, true, 400, 1000);
  EXPECT_NEAR(plan.layers[0].opacity, 1.f, 1e-6);
  // The member moves to x 0.5: the plan carries the target rects, and the
  // plate was placed by append() against the target tile.
  tile.rect.x = .5f;
  placeIn(tile.rect);
  const float settledPlateX = plate.rect.x;
  plan.layers = {tile, plate};
  animation.advance(plan, "scene:wall", true, true, 400, 1200);  // mid-flight
  const auto& sampled = plan.layers[0];
  const auto& moved = plan.layers[1];
  ASSERT_GT(sampled.rect.x, 0.f);
  ASSERT_LT(sampled.rect.x, .5f);
  // x moved by the sampled delta (the tile is short of its target by .5 - sampled.x).
  EXPECT_NEAR(moved.rect.x, settledPlateX - (.5f - sampled.rect.x), 1e-6);
  EXPECT_NEAR(moved.rect.x - sampled.rect.x, 16.f / 1920.f, 1e-6);
  // Bottom stays inset from the sampled tile's bottom.
  EXPECT_NEAR(moved.rect.y + moved.rect.height, sampled.rect.y + sampled.rect.height - 16.f / 1080.f, 1e-6);
  // Never resized.
  EXPECT_NEAR(moved.rect.width, plateW, 1e-6);
  EXPECT_NEAR(moved.rect.height, plateH, 1e-6);
  // Opacity multiplied by the tile's alpha (here: a moving member keeps alpha 1).
  EXPECT_NEAR(moved.opacity, .8f * sampled.opacity, 1e-6);
  // A plate whose tile is not a wall member (a route) is left where append put it.
  plate.graphicsTileLayerId = "route:zoom:7";
  plan.layers = {tile, plate};
  animation.applyLatest(plan, "scene:wall");
  EXPECT_NEAR(plan.layers[1].rect.x, settledPlateX, 1e-6);
  EXPECT_NEAR(plan.layers[1].opacity, .8f, 1e-6);
  // A member entering the wall fades its plate in with it.
  corevideo::modules::CompositorRenderPlanLayer joiner = tile;
  joiner.layerId = "tile:zoom:8"; joiner.participantId = "8"; joiner.rect = {0.f, .5f, .5f, .5f};
  auto joinerPlate = plate; joinerPlate.graphicsTileLayerId = "tile:zoom:8"; joinerPlate.opacity = 1.f;
  placeIn(joiner.rect); joinerPlate.rect = plate.rect;
  plan.layers = {tile, joiner, joinerPlate};
  animation.advance(plan, "scene:wall", true, true, 400, 1300);
  EXPECT_LT(plan.layers[1].opacity, 1.f);
  EXPECT_NEAR(plan.layers[2].opacity, plan.layers[1].opacity, 1e-6);
}

// ---------------------------------------------------------------------------
// C03: a screen-share route binds the live share; Program holds the last share
// picture after the share ends, until the Program scene changes.
// ---------------------------------------------------------------------------
namespace {
void setShareTestEnv(const char* value) {
#if defined(_WIN32)
  _putenv_s("COREVIDEO_ZOOM_ENGINE_PATH", value ? value : "");
#else
  if (value) setenv("COREVIDEO_ZOOM_ENGINE_PATH", value, 1); else unsetenv("COREVIDEO_ZOOM_ENGINE_PATH");
#endif
}

// A MediaCore with a configured (never launched) Zoom engine runtime, so
// frames take the real decoded-group -> bus tap -> gather path.
struct ShareRouteHarness {
  std::unique_ptr<MediaCore> core;
  RecordingCompositor* compositor = nullptr;
  corevideo::modules::ZoomEngineRuntime* runtime = nullptr;
  ShareRouteHarness() {
    setShareTestEnv("C:/fake/corevideo-zoom-engine.exe");
    auto modules = corevideo::modules::createStubModules();
    auto owned = std::make_unique<RecordingCompositor>();
    compositor = owned.get();
    modules.compositor = std::move(owned);
    core = std::make_unique<MediaCore>(std::move(modules));
    setShareTestEnv(nullptr);
    runtime = core->zoomEngineRuntimeForTest();
  }
  void publish(const char* uuid, const char* participantId, std::int64_t frameId, std::uint8_t fill) {
    // A share frame reaches the core as the engines send it: its Frame event
    // (sharer + the engine's share generation), then the decoded picture.
    if (corevideo::modules::isZoomShareStream(uuid)) {
      const auto event = corevideo::modules::parseZoomEngineEvent(
          std::string(R"({"cmd":"frame","source_uuid":")") + uuid + R"(","participant_id":)" + participantId +
          R"(,"share_generation":)" + std::to_string(engineShareGeneration) + R"(,"w":16,"h":16})");
      ASSERT_TRUE(event.has_value());
      runtime->applyEngineEventForTest(*event);
    }
    runtime->publishDecodedVideoFrameForTest(uuid, participantId, frameId,
        std::make_shared<const std::vector<std::uint8_t>>(16 * 16 * 3 / 2, fill), 16, 16,
        std::chrono::steady_clock::now() - std::chrono::milliseconds(200));
  }
  void publishCamera42() { publish("participant-video-42-camera", "42", 1, 0x30); }
  // A two-line model of the engines' share state: ONE active sharer and a
  // generation that counts every change of it (C03 review round 4). Frames are
  // stamped with it; the roster carries it next to is_sharing_screen.
  std::string engineSharer;
  std::uint64_t engineShareGeneration = 0;
  // The engine changes its sharer ("" = nobody). No roster is sent: the Mac
  // engine stamps frames with the new sharer before its roster goes out.
  void engineSetSharer(const std::string& sharer) {
    if (sharer == engineSharer) return;
    engineSharer = sharer;
    ++engineShareGeneration;
  }
  // The roster as the engine would send it now.
  void sendRoster() {
    const std::string json = R"({"cmd":"participants","meeting_generation":1,"roster_revision":)" +
        std::to_string(++rosterRevision) + R"(,"share_generation":)" + std::to_string(engineShareGeneration) +
        R"(,"participants":[)" +
        R"({"id":42,"name":"Jordan","has_video":true,"is_sharing_screen":)" + (engineSharer == "42" ? "true" : "false") + "}," +
        R"({"id":43,"name":"Dana","has_video":true,"is_sharing_screen":)" + (engineSharer == "43" ? "true" : "false") + "}]}";
    const auto event = corevideo::modules::parseZoomEngineEvent(json);
    ASSERT_TRUE(event.has_value()) << json;
    runtime->applyEngineEventForTest(*event);
  }
  // The engine's share STATE: both engines publish their one active sharer as
  // the roster's is_sharing_screen (C03 review round 2). "" = nobody sharing.
  void reportSharer(const std::string& sharer) {
    engineSetSharer(sharer);
    sendRoster();
  }
  // Participant 42 starts sharing and its first share frame arrives.
  void publishShare42() {
    reportSharer("42");
    publish("screen-share-42-share", "42", 1, 0xD0);
  }
  int rosterRevision = 0;
  void apply(const char* json) {
    const auto command = corevideo::rpc::Json::parse(json);
    ASSERT_TRUE(command.has_value()) << json;
    (void)core->applyCommands(corevideo::rpc::Json::Array{*command});
  }
  void tick(int count = 1) { for (int i = 0; i < count; ++i) core->renderDisplayTick(); }
  bool programDrew(const std::string& id) const {
    return std::find(compositor->lastFrameIds.begin(), compositor->lastFrameIds.end(), id) !=
           compositor->lastFrameIds.end();
  }
};

constexpr const char* kCameraAndSlidesScene =
    R"({"type":"load-scene-graph","sceneId":"pgm","routes":[)"
    R"({"routeId":"cam","mode":"fixed","participantId":"42","rect":{"x":0,"y":0,"width":0.5,"height":1}},)"
    R"({"routeId":"slides","mode":"screen-share","fitMode":"fit","rect":{"x":0.5,"y":0,"width":0.5,"height":1}}]})";
constexpr const char* kSlidesOnlyScene =
    R"({"type":"load-scene-graph","sceneId":"pgm","routes":[{"routeId":"slides","mode":"screen-share","fitMode":"fit"}]})";
}  // namespace

TEST(ScreenShareRoute, AShareRouteDrawsTheShareAndTheCameraRouteDrawsTheCamera) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.publishShare42();
  h.tick(3);
  const auto& plan = h.compositor->lastPlan;
  ASSERT_NE(findLayer(plan, "route:cam"), nullptr);
  ASSERT_NE(findLayer(plan, "route:slides"), nullptr);
  EXPECT_EQ(findLayer(plan, "route:cam")->participantId, "42");
  EXPECT_EQ(findLayer(plan, "route:slides")->participantId, "share:42");
  EXPECT_EQ(findLayer(plan, "route:slides")->kind, "screen-share");
  EXPECT_TRUE(h.programDrew("42"));
  EXPECT_TRUE(h.programDrew("share:42")) << "the share frame never reached the compositor";
  const auto state = h.core->sessionState();
  ASSERT_NE(state.get("screenShare"), nullptr);
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "share:42");
  EXPECT_FALSE(state.get("screenShare")->get("holding")->asBool(true));
}

TEST(ScreenShareRoute, WithNobodySharingTheLayerIsBlankAndThePlanIsNotEmpty) {
  ShareRouteHarness h;
  h.apply(kSlidesOnlyScene);
  h.tick(3);
  const auto& plan = h.compositor->lastPlan;
  ASSERT_FALSE(plan.layers.empty());
  const auto* slides = findLayer(plan, "route:slides");
  ASSERT_NE(slides, nullptr);
  EXPECT_TRUE(slides->participantId.empty());
  EXPECT_EQ(slides->opacity, 0.0);
}

TEST(ScreenShareRoute, AShareThatEndsOnProgramIsHeldUntilTheSceneChanges) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.publishShare42();
  h.tick(3);
  ASSERT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:42");
  h.reportSharer("");  // the engine reports the share ended...
  h.runtime->retireDecodedVideoFrameForTest("share:42");  // ...and the shell unsubscribes
  h.tick(120);
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:42");
  EXPECT_TRUE(h.programDrew("share:42")) << "the held key bound, but its picture was not kept on the bus";
  const auto state = h.core->sessionState();
  ASSERT_NE(state.get("screenShare"), nullptr);
  EXPECT_TRUE(state.get("screenShare")->get("holding")->asBool());
  EXPECT_EQ(state.get("screenShare")->getString("heldFrameKey"), "share:42");
  EXPECT_EQ(state.get("screenShare")->getString("heldSceneId"), "pgm");
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "");

  h.apply(R"({"type":"load-scene-graph","sceneId":"other","routes":[{"routeId":"other-slides","mode":"screen-share"}]})");
  h.tick();
  ASSERT_NE(findLayer(h.compositor->lastPlan, "route:other-slides"), nullptr);
  EXPECT_TRUE(findLayer(h.compositor->lastPlan, "route:other-slides")->participantId.empty());
  EXPECT_FALSE(h.programDrew("share:42")) << "a released hold left its picture on the bus";
  EXPECT_FALSE(h.core->sessionState().get("screenShare")->get("holding")->asBool(true));
}

TEST(ScreenShareRoute, AHeldShareIsNeverShownOnAnotherScene) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.publishShare42();
  h.tick(3);
  h.reportSharer("");  // stopped; the decoded slot is still retained
  h.tick(3);
  ASSERT_TRUE(h.core->sessionState().get("screenShare")->get("holding")->asBool());
  h.apply(R"({"type":"set-preview-scene","sceneId":"pvw","routes":[{"routeId":"pvw-slides","mode":"screen-share"}]})");
  h.tick(6);
  ASSERT_GT(h.compositor->previewRenderCount, 0) << "the preview bus never composited";
  const auto* pvwSlides = findLayer(h.compositor->lastPreviewPlan, "route:pvw-slides");
  ASSERT_NE(pvwSlides, nullptr);
  EXPECT_TRUE(pvwSlides->participantId.empty());
  // ...while Program keeps holding it.
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:42");
}

TEST(ScreenShareRoute, TheTakeRecordNamesTheShareAmongItsSources) {
  ShareRouteHarness h;
  h.core->enableAudioOutputWorker();
  h.apply(R"({"type":"load-scene-graph","sceneId":"a","routes":[{"routeId":"cam","mode":"fixed","participantId":"42"}]})");
  h.apply(R"({"type":"set-preview-scene","sceneId":"b","routes":[{"routeId":"b-slides","mode":"screen-share"}]})");
  h.publishCamera42();
  h.publishShare42();
  h.tick(5);
  h.apply(R"({"type":"load-scene-graph","sceneId":"b","routes":[{"routeId":"b-slides","mode":"screen-share"}]})");
  h.apply(R"({"type":"set-preview-scene","sceneId":"a","routes":[{"routeId":"cam","mode":"fixed","participantId":"42"}]})");
  h.tick();
  const auto snapshot = h.core->sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_FALSE(records.empty());
  const auto& take = records.back();
  EXPECT_EQ(take.getString("toSceneId"), "b");
  bool named = false;
  for (const auto& id : take.get("fromSourceIds")->asArray()) named = named || id.asString() == "share:42";
  EXPECT_TRUE(named) << take.stringify();
  EXPECT_EQ(take.getString("verdict"), "cut") << take.stringify();
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:b-slides")->participantId, "share:42");
}

TEST(ScreenShareRoute, TheSnapshotNodeIsPresentWithNoEngine) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  const auto state = core.applyCommands(corevideo::rpc::Json::Array{});
  ASSERT_NE(state.get("screenShare"), nullptr);
  EXPECT_FALSE(state.get("screenShare")->get("holding")->asBool());
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "");
  EXPECT_EQ(state.get("screenShare")->getString("heldFrameKey"), "");
}

// --- C03 review round 1 ------------------------------------------------------
namespace {
// A no-engine share feed on the bus (kind zoom-share), keyed "share:<pid>".
class ShareFeedSource final : public corevideo::core::ISource {
 public:
  explicit ShareFeedSource(std::string key = "share:42") : key_(std::move(key)) {
    descriptor_.sourceId = "test-share-feed:" + key_;
    descriptor_.kind = "zoom-share";
    descriptor_.hasVideo = true;
  }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override {
    corevideo::core::SourceTick tick;
    tick.health = corevideo::core::SourceHealth::Producing;
    if (!enabled) return tick;
    if (!frozen || frameId_ == 0) ++frameId_;
    corevideo::modules::VideoFrame frame;
    frame.participantId = key_;
    frame.width = frame.height = frame.i420Width = frame.i420Height = 16;
    frame.frameId = frameId_;
    frame.i420 = std::make_shared<const std::vector<std::uint8_t>>(16 * 16 * 3 / 2, 0xD0);
    tick.video.push_back(std::move(frame));
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }
  bool enabled = true;
  bool frozen = false;

 private:
  std::string key_;
  corevideo::core::SourceDescriptor descriptor_;
  std::int64_t frameId_ = 0;
};

// Past the Zoom on-air stall threshold (kOnAirStallNs, 1.5 s) on the real clock.
void waitPastOnAirStall() { std::this_thread::sleep_for(std::chrono::milliseconds(1650)); }
}  // namespace

// Review items 2 (round 2 form): a share the ENGINE REPORTS STOPPED, whose
// decoded slot still exists until the shell unsubscribes, is not live: it is
// held on the Program scene it was held for and binds on no other scene.
// Item 4: the held layer reports a truthful health (stalled once no new frame
// for kOnAirStallNs, not producing) and still keeps its picture (hold).
TEST(ScreenShareRoute, AStoppedShareIsHeldOnItsProgramSceneOnlyAndBindsNowhereElse) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.publishShare42();
  h.tick(3);
  ASSERT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:42");
  h.reportSharer("");  // the engine reports the share ended; the slot keeps re-serving frame 1
  waitPastOnAirStall();
  h.apply(R"({"type":"set-preview-scene","sceneId":"pvw","routes":[{"routeId":"pvw-slides","mode":"screen-share"}]})");
  h.tick(6);
  const auto state = h.core->sessionState();
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "") << "a stopped share counted as live";
  EXPECT_TRUE(state.get("screenShare")->get("holding")->asBool(false));
  const auto* slides = findLayer(h.compositor->lastPlan, "route:slides");
  ASSERT_NE(slides, nullptr);
  EXPECT_EQ(slides->participantId, "share:42");
  EXPECT_EQ(slides->sourceHealth, "stalled") << "a held share must not claim to be producing";
  EXPECT_EQ(slides->dropoutPolicy, "hold") << "the owner's rule: a held share keeps its picture";
  EXPECT_TRUE(h.programDrew("share:42"));
  ASSERT_GT(h.compositor->previewRenderCount, 0);
  const auto* pvwSlides = findLayer(h.compositor->lastPreviewPlan, "route:pvw-slides");
  ASSERT_NE(pvwSlides, nullptr);
  EXPECT_TRUE(pvwSlides->participantId.empty()) << "a stopped share bound on another scene";
}

// Review round 2: with two retained share keys the one the ENGINE reports as
// the current share wins — not the alphabetically smallest ("share:42" <
// "share:43") and not the one whose frames are moving (42 advances here).
TEST(ScreenShareRoute, TheEngineReportedSharerWinsOverAnotherRetainedShare) {
  ShareRouteHarness h;
  h.apply(kSlidesOnlyScene);
  h.reportSharer("43");
  h.publish("screen-share-43-share", "43", 1, 0xA0);
  for (int i = 0; i < 6; ++i) {
    h.publish("screen-share-42-share", "42", 1 + i, 0xD0);
    h.tick();
  }
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:43");
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:43");
}

// Review item 1: the hold survives leaving the meeting, but a NEW join (same
// Program scene id) never inherits the previous meeting's picture.
TEST(ScreenShareRoute, ANewMeetingDoesNotInheritTheHeldPicture) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.publishShare42();
  h.tick(3);
  (void)h.core->leaveZoom();  // clears the engine's decoded frames: the share ends
  h.tick(3);
  ASSERT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:42")
      << "the hold must survive leaving the meeting";
  // A new join. The engine is never launched: the join is cancelled right
  // after it has registered as a new meeting.
  int calls = 0;
  (void)h.core->joinZoom(corevideo::rpc::Json::Object{{"meetingNumber", "1234567890"}},
                         [&calls] { return ++calls >= 2; });
  h.tick(3);
  EXPECT_TRUE(findLayer(h.compositor->lastPlan, "route:slides")->participantId.empty())
      << "a new meeting showed the previous meeting's held share";
  EXPECT_FALSE(h.core->sessionState().get("screenShare")->get("holding")->asBool(true));
  EXPECT_FALSE(h.programDrew("share:42"));
}

// Review item 4: on the no-engine path a hold whose picture is gone renders
// BLANK (transparent), never a slate.
TEST(ScreenShareRoute, ANoEngineHoldWithNoPictureRendersBlankNotASlate) {
  auto modules = corevideo::modules::createStubModules();
  auto owned = std::make_unique<RecordingCompositor>();
  auto* compositor = owned.get();
  modules.compositor = std::move(owned);
  MediaCore core(std::move(modules));
  auto feed = std::make_shared<ShareFeedSource>();
  core.addSourceForTest(feed);
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      *corevideo::rpc::Json::parse(R"({"type":"set-screen-share-source","participantId":"42"})"),
      *corevideo::rpc::Json::parse(kSlidesOnlyScene)});
  for (int i = 0; i < 3; ++i) core.renderDisplayTick();
  ASSERT_EQ(findLayer(compositor->lastPlan, "route:slides")->participantId, "share:42");
  feed->enabled = false;
  for (int i = 0; i < 3; ++i) core.renderDisplayTick();
  const auto* slides = findLayer(compositor->lastPlan, "route:slides");
  ASSERT_NE(slides, nullptr);
  EXPECT_TRUE(slides->participantId.empty()) << "bound a held key with no picture (a slate on air)";
  EXPECT_TRUE(slides->hasFillColor);
  EXPECT_EQ(slides->fillColor, "#00000000");
  EXPECT_EQ(slides->opacity, 0.f);
  const auto state = core.sessionState();
  EXPECT_TRUE(state.get("screenShare")->get("holding")->asBool(false));
  EXPECT_FALSE(state.get("screenShare")->get("heldFrameAvailable")->asBool(true));
}

// Review round 2: screen shares are usually STATIC. An active share that sent
// ONE frame long ago and nothing since is still live: it binds on Preview and
// on a newly taken scene. (MediaCore has no injectable clock; the liveness
// decision has no time input at all — see liveShareKeyFor — so the frame is
// stamped as observed 60 s ago and the test also waits past the 1.5 s on-air
// stall threshold the previous frame-age rule used, which made this fail.)
TEST(ScreenShareRoute, AnActiveStaticShareStillBindsOnPreviewAndOnANewlyTakenScene) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.reportSharer("42");
  h.runtime->publishDecodedVideoFrameForTest("screen-share-42-share", "42", 1,
      std::make_shared<const std::vector<std::uint8_t>>(16 * 16 * 3 / 2, 0xD0), 16, 16,
      std::chrono::steady_clock::now() - std::chrono::seconds(60));
  h.tick(3);
  waitPastOnAirStall();  // no new share frame: a still slide
  h.apply(R"({"type":"set-preview-scene","sceneId":"pvw","routes":[{"routeId":"pvw-slides","mode":"screen-share"}]})");
  h.tick(6);
  ASSERT_GT(h.compositor->previewRenderCount, 0);
  ASSERT_NE(findLayer(h.compositor->lastPreviewPlan, "route:pvw-slides"), nullptr);
  EXPECT_EQ(findLayer(h.compositor->lastPreviewPlan, "route:pvw-slides")->participantId, "share:42")
      << "an active static share did not bind on Preview";
  auto state = h.core->sessionState();
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "share:42");
  EXPECT_FALSE(state.get("screenShare")->get("holding")->asBool(true));
  // Take a scene that was never on Program while the share is live.
  h.apply(R"({"type":"load-scene-graph","sceneId":"taken","routes":[{"routeId":"taken-slides","mode":"screen-share"}]})");
  h.tick(3);
  ASSERT_NE(findLayer(h.compositor->lastPlan, "route:taken-slides"), nullptr);
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:taken-slides")->participantId, "share:42")
      << "an active static share did not bind on a newly taken scene";
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:taken-slides")->sourceHealth, "producing")
      << "a live static slide must not read stalled";
  EXPECT_EQ(findLayer(h.compositor->lastPreviewPlan, "route:pvw-slides")->sourceHealth, "producing");
  EXPECT_TRUE(h.programDrew("share:42"));
}

// Review round 3: an operator's "black" dropout policy never blanks a LIVE
// static share (health follows the engine's share state: live = producing).
// The core takes a share's policy only as "zoom:share:<pid>" (setSourcePolicy
// accepts zoom:/capture: ids); that is the one path that can set it.
TEST(ScreenShareRoute, ABlackDropoutPolicyNeverBlanksALiveStaticShare) {
  ShareRouteHarness h;
  h.apply(R"({"type":"set-source-policy","sourceId":"zoom:share:42","dropoutPolicy":"black","displayName":"Slides"})");
  h.apply(kSlidesOnlyScene);
  h.publishShare42();
  h.tick(3);
  waitPastOnAirStall();  // a still slide: no new frame past the 1.5 s stall threshold
  h.tick(3);
  const auto* slides = findLayer(h.compositor->lastPlan, "route:slides");
  ASSERT_NE(slides, nullptr);
  EXPECT_EQ(slides->participantId, "share:42");
  EXPECT_EQ(slides->dropoutPolicy, "black") << "precondition: the operator's policy reached the layer";
  EXPECT_EQ(slides->sourceHealth, "producing");
  EXPECT_FALSE(corevideo::compositor::blackOnStalled(slides->sourceHealth, slides->dropoutPolicy))
      << "a live static share would be cut to black";
}

// Review round 3: a sharer switch (42 sharing -> 43 sharing, no stop between).
// Both engines stamp share frames with the new sharer under the same share
// subscription; once the roster names 43, share:43 is live on the next tick.
TEST(ScreenShareRoute, ASharerSwitchMakesTheNewSharerLiveOnTheNextTick) {
  ShareRouteHarness h;
  h.apply(kSlidesOnlyScene);
  h.publishShare42();
  h.tick(3);
  ASSERT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:42");
  h.reportSharer("43");
  h.publish("screen-share-42-share", "43", 2, 0xA0);
  h.tick();
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:43");
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:43");
}

// Review rounds 3 + 4: the same person sharing AGAIN after a stop never shows
// their previous share's retained frame as live; the new share is live from
// its first new frame. Roster first (the Windows engine's order). The Program
// hold keeps its own copy meanwhile.
TEST(ScreenShareRoute, ARestartedShareNeverShowsTheOldFrameAsLive) {
  ShareRouteHarness h;
  h.apply(kCameraAndSlidesScene);
  h.publishCamera42();
  h.publishShare42();
  h.tick(3);
  h.reportSharer("");  // stopped; the shell has not unsubscribed, the slot is retained
  h.tick(3);
  h.reportSharer("42");  // the same person shares again
  h.tick(3);
  auto state = h.core->sessionState();
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "")
      << "the previous share's retained frame showed as the new live share";
  EXPECT_TRUE(state.get("screenShare")->get("holding")->asBool(false));
  EXPECT_TRUE(h.programDrew("share:42")) << "the Program hold keeps its own copy";
  h.publish("screen-share-42-share", "42", 2, 0xB0);
  h.tick();
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:42");
}

// Review round 4: the same restart with the NEW share's single frame arriving
// BEFORE the roster that reports the restart (the Mac engine's order), on a
// static slide: that frame is the only one there will ever be, and it is live.
TEST(ScreenShareRoute, ARestartedSharesFrameThatBeatsTheRosterIsLiveOnAStaticSlide) {
  ShareRouteHarness h;
  h.apply(kSlidesOnlyScene);
  h.publishShare42();
  h.tick(3);
  h.reportSharer("");
  h.tick(3);
  ASSERT_TRUE(h.core->sessionState().get("screenShare")->get("holding")->asBool(false));
  h.engineSetSharer("42");                            // restart: generation moves, no roster yet
  h.publish("screen-share-42-share", "42", 2, 0xB0);  // the new share's one frame
  h.tick(3);
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "")
      << "nobody is reported sharing yet";
  h.sendRoster();
  h.tick(3);
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:42")
      << "the roster reporting the restart erased the new share's only frame";
  h.sendRoster();  // minutes of a still slide: roster traffic, no frames
  h.tick(30);
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:42");
}

// Review round 4, the reported defect: a sharer switch 42 -> 43 with no stop,
// 43 showing a STATIC slide whose single frame reaches the core BEFORE the
// roster naming 43. Program holds 42's picture only until the roster lands.
TEST(ScreenShareRoute, ASwitchedSharersSingleFrameThatBeatsTheRosterGoesLive) {
  ShareRouteHarness h;
  h.apply(kSlidesOnlyScene);
  h.publishShare42();
  h.tick(3);
  ASSERT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:42");
  h.engineSetSharer("43");                            // the engine switches...
  h.publish("screen-share-42-share", "43", 2, 0xA0);  // ...and 43's one frame beats the roster
  h.tick(3);
  auto state = h.core->sessionState();
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "") << "the roster still names 42";
  EXPECT_TRUE(h.programDrew("share:42")) << "Program dropped the old sharer's picture before the new one was live";
  h.sendRoster();
  h.tick(3);
  state = h.core->sessionState();
  EXPECT_EQ(state.get("screenShare")->getString("liveFrameKey"), "share:43")
      << "the new sharer's only frame was erased: Program would keep the old sharer's slide";
  EXPECT_EQ(findLayer(h.compositor->lastPlan, "route:slides")->participantId, "share:43");
  EXPECT_TRUE(h.programDrew("share:43"));
  h.sendRoster();
  h.tick(30);
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:43");
}

// Review round 4: a FIRST share whose single frame beats the roster.
TEST(ScreenShareRoute, AFirstSharesFrameThatBeatsTheRosterGoesLive) {
  ShareRouteHarness h;
  h.apply(kSlidesOnlyScene);
  h.sendRoster();                                     // 42 and 43 are in the meeting, nobody shares
  h.tick();
  h.engineSetSharer("42");
  h.publish("screen-share-42-share", "42", 1, 0xD0);
  h.tick(3);
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "");
  h.sendRoster();
  h.tick(3);
  EXPECT_EQ(h.core->sessionState().get("screenShare")->getString("liveFrameKey"), "share:42");
  EXPECT_TRUE(h.programDrew("share:42"));
}

// ---------------------------------------------------------------------------
// #1387 (owner rule 2026-12-07): "Hold the last active speaker who isn't the
// host in the active-speaker spot and don't drop them from the view." A real
// (configured, never launched) engine runtime, so the director, the roster,
// the bus tap and the roster merge all run the production path.
// ---------------------------------------------------------------------------
namespace {
struct FollowSpeakerHarness {
  std::unique_ptr<MediaCore> core;
  RecordingCompositor* compositor = nullptr;
  corevideo::modules::ZoomEngineRuntime* runtime = nullptr;
  int rosterRevision = 0;
  FollowSpeakerHarness() {
    setShareTestEnv("C:/fake/corevideo-zoom-engine.exe");
    auto modules = corevideo::modules::createStubModules();
    auto owned = std::make_unique<RecordingCompositor>();
    compositor = owned.get();
    modules.compositor = std::move(owned);
    core = std::make_unique<MediaCore>(std::move(modules));
    setShareTestEnv(nullptr);
    runtime = core->zoomEngineRuntimeForTest();
  }
  void engine(const std::string& json) {
    const auto event = corevideo::modules::parseZoomEngineEvent(json);
    ASSERT_TRUE(event.has_value()) << json;
    runtime->applyEngineEventForTest(*event);
  }
  // `guests`: the rest of the participants array; host 1 is always present and on camera.
  void roster(int activeSpeaker, const std::string& guests) {
    engine(R"({"cmd":"participants","meeting_generation":1,"roster_revision":)" + std::to_string(++rosterRevision) +
           R"(,"active_speaker_id":)" + std::to_string(activeSpeaker) +
           R"(,"participants":[{"id":1,"name":"Host","has_video":true,"is_host":true,"is_talking":)" +
           (activeSpeaker == 1 ? "true" : "false") + "}" + (guests.empty() ? "" : "," + guests) + "]}");
  }
  // A guest's camera as the engines deliver it: the Frame event that registers the
  // stream (the engine's participant-video roster), then the decoded picture.
  void camera(const std::string& id, std::int64_t frameId) {
    const auto uuid = "participant-video-" + id + "-camera";
    engine(R"({"cmd":"frame","source_uuid":")" + uuid + R"(","participant_id":)" + id + R"(,"w":16,"h":16})");
    runtime->publishDecodedVideoFrameForTest(uuid, id, frameId,
        std::make_shared<const std::vector<std::uint8_t>>(16 * 16 * 3 / 2, 0x60), 16, 16,
        std::chrono::steady_clock::now() - std::chrono::milliseconds(200));
  }
  void apply(const std::string& json) {
    const auto command = corevideo::rpc::Json::parse(json);
    ASSERT_TRUE(command.has_value()) << json;
    (void)core->applyCommands(corevideo::rpc::Json::Array{*command});
  }
  void sources(const std::string& idsJson) {
    const auto payload = corevideo::rpc::Json::parse(R"({"sourceParticipantIds":)" + idsJson + "}");
    ASSERT_TRUE(payload.has_value());
    (void)core->syncZoomMediaSpine(*payload, 0);
  }
  // The operator's director exclusions (the Speaker director dialog / Show Input flag).
  void exclude(const std::string& idsJson) {
    const auto payload = corevideo::rpc::Json::parse(R"({"directorExcludedParticipantIds":)" + idsJson + "}");
    ASSERT_TRUE(payload.has_value());
    (void)core->syncZoomMediaSpine(*payload, 0);
  }
  // Ben (3) is directed first, then Ana (2), so the spot remembers both. The harness
  // has no fresh-frame evidence, so the switch goes through an exclusion and back.
  void directBenThenAna(const std::string& extraGuests = "") {
    const std::string more = extraGuests.empty() ? "" : "," + extraGuests;
    roster(3, R"({"id":2,"name":"Ana","has_video":true},{"id":3,"name":"Ben","has_video":true,"is_talking":true})" + more);
    camera("2", 1);
    camera("3", 1);
    tick(2);
    ASSERT_EQ(follow().participantId, "3");
    exclude(R"(["3"])");
    roster(2, R"({"id":2,"name":"Ana","has_video":true,"is_talking":true},{"id":3,"name":"Ben","has_video":true})" + more);
    exclude("[]");
    ASSERT_EQ(core->zoomSnapshot().getString("activeSpeakerId"), "2");
    tick(2);
  }
  void tick(int count = 1) { for (int i = 0; i < count; ++i) core->renderDisplayTick(); }
  const corevideo::modules::CompositorRenderPlanLayer& follow() const {
    const auto* layer = findLayer(compositor->lastPlan, "route:follow");
    EXPECT_NE(layer, nullptr);
    static const corevideo::modules::CompositorRenderPlanLayer none{};
    return layer ? *layer : none;
  }
  bool programDrew(const std::string& id) const {
    return std::find(compositor->lastFrameIds.begin(), compositor->lastFrameIds.end(), id) !=
           compositor->lastFrameIds.end();
  }
};

constexpr const char* kFollowOnlyScene =
    R"({"type":"load-scene-graph","sceneId":"pgm","routes":[{"routeId":"follow","mode":"active-speaker"}]})";
constexpr const char* kGuestBoxAndFollowScene =
    R"({"type":"load-scene-graph","sceneId":"pgm","routes":[)"
    R"({"routeId":"box","mode":"fixed","participantId":"2","rect":{"x":0,"y":0,"width":0.5,"height":1}},)"
    R"({"routeId":"follow","mode":"active-speaker","rect":{"x":0.5,"y":0,"width":0.5,"height":1}}]})";
constexpr const char* kAnaTalking = R"({"id":2,"name":"Ana","has_video":true,"is_talking":true})";
constexpr const char* kBen = R"({"id":3,"name":"Ben","has_video":true})";
}  // namespace

// The held guest's camera goes off and the shell retires her subscription: the spot
// keeps her (her last picture, through the Program dropout policy), the host talking
// does not move it, and after 1.5 s the layer reads stalled with HER policy.
TEST(FollowSpeakerSpot, AHeldGuestWhoseVideoStopsStaysInTheSpotWithHerDropoutPolicy) {
  FollowSpeakerHarness h;
  h.apply(kFollowOnlyScene);
  h.roster(2, std::string(kAnaTalking) + "," + kBen);
  h.camera("2", 1);
  h.camera("3", 1);
  h.tick(2);
  ASSERT_EQ(h.follow().participantId, "2");
  ASSERT_TRUE(h.programDrew("2"));
  EXPECT_EQ(h.follow().dropoutPolicy, "hold") << "the default dropout policy freezes the last frame";

  // Owner ruling 2026-12-08 (1): camera off on purpose freezes the last frame by
  // default; the per-source setting can choose black instead.
  h.apply(R"({"type":"set-source-policy","sourceId":"zoom:2","dropoutPolicy":"black"})");
  // Camera off, then the shell drops her video subscription (camera-off sources spend no budget).
  h.roster(1, R"({"id":2,"name":"Ana","has_video":false,"is_muted":true},)" + std::string(kBen));
  h.runtime->retireDecodedVideoFrameForTest("2");
  h.tick(3);
  EXPECT_EQ(h.follow().participantId, "2") << "the spot dropped the held guest";
  EXPECT_EQ(h.follow().sourceId, "zoom:2");
  EXPECT_TRUE(h.programDrew("2")) << "the compositor lost the held guest's last picture";

  std::this_thread::sleep_for(std::chrono::milliseconds(1600));  // past kOnAirStallNs
  h.tick();
  EXPECT_EQ(h.follow().participantId, "2");
  EXPECT_EQ(h.follow().sourceHealth, "stalled");
  EXPECT_EQ(h.follow().dropoutPolicy, "black") << "the Program pass must apply this source's own dropout policy";
  EXPECT_TRUE(h.programDrew("2"));
}

// A guest who already has their own box in this scene cannot also take the
// follow spot (one person per plan). The spot used to go EMPTY then (the person
// slot was refused); it now keeps the last OTHER guest who spoke.
TEST(FollowSpeakerSpot, AGuestWithTheirOwnBoxNeverEmptiesTheSpotItHoldsTheLastOtherSpeaker) {
  FollowSpeakerHarness h;
  h.apply(kGuestBoxAndFollowScene);
  // Ana (who has the left box) takes the floor after Ben.
  h.directBenThenAna();
  const auto* box = findLayer(h.compositor->lastPlan, "route:box");
  ASSERT_NE(box, nullptr);
  EXPECT_EQ(box->participantId, "2");
  EXPECT_EQ(h.follow().participantId, "3") << "the follow spot went empty instead of holding Ben";
  EXPECT_TRUE(h.programDrew("3"));
}

// A directed guest who has never shown a picture is never bound (no slate on
// Program); the held guest stays instead.
TEST(FollowSpeakerSpot, AGuestWhoNeverShowedAPictureNeverTakesTheSpotFromTheHeldGuest) {
  FollowSpeakerHarness h;
  h.apply(kFollowOnlyScene);
  h.roster(2, std::string(kAnaTalking) + "," + R"({"id":4,"name":"Cy","has_video":true})");
  h.camera("2", 1);
  h.tick(2);
  ASSERT_EQ(h.follow().participantId, "2");
  h.exclude(R"(["2"])");  // Ana is released; Cy (no frames yet) fills the vacancy
  h.roster(4, R"({"id":2,"name":"Ana","has_video":true},{"id":4,"name":"Cy","has_video":true,"is_talking":true})");
  h.exclude("[]");
  ASSERT_EQ(h.core->zoomSnapshot().getString("activeSpeakerId"), "4");
  h.tick(2);
  EXPECT_EQ(h.follow().participantId, "2");
  EXPECT_FALSE(h.programDrew("4"));
}

// A new meeting never binds the last meeting's guest, whatever the bus still holds.
TEST(FollowSpeakerSpot, LeavingTheMeetingNeverBindsTheOldGuestAgain) {
  FollowSpeakerHarness h;
  h.apply(kFollowOnlyScene);
  h.roster(2, kAnaTalking);
  h.camera("2", 1);
  h.tick(2);
  ASSERT_EQ(h.follow().participantId, "2");
  (void)h.core->leaveZoom();
  h.tick(2);
  EXPECT_TRUE(h.follow().participantId.empty()) << "bound '" << h.follow().participantId << "' after leaving";
}

// Owner ruling 2026-12-08 (2): the held guest LEAVES the meeting -> the spot moves
// at once to the last other guest with a picture, never her frozen frame for the
// director's 60 s grace.
TEST(FollowSpeakerSpot, AHeldGuestWhoLeavesIsReplacedAtOnce) {
  FollowSpeakerHarness h;
  h.apply(kFollowOnlyScene);
  h.directBenThenAna();
  ASSERT_EQ(h.follow().participantId, "2");
  h.roster(0, kBen);  // Ana is missing from a delivered roster: she left
  h.tick(2);
  EXPECT_EQ(h.follow().participantId, "3") << "the spot held a departed guest";
  EXPECT_TRUE(h.programDrew("3"));
}

// Owner ruling 2026-12-08 (3): the held guest is REMOVED from the show (no longer a
// source) -> she leaves the spot now; it moves to the last other source guest.
TEST(FollowSpeakerSpot, AHeldGuestRemovedFromTheShowLeavesTheSpotNow) {
  FollowSpeakerHarness h;
  h.apply(kFollowOnlyScene);
  h.directBenThenAna();
  ASSERT_EQ(h.follow().participantId, "2");
  h.sources(R"(["3"])");
  h.tick(2);
  EXPECT_EQ(h.follow().participantId, "3") << "a guest removed from the show stayed on air";
  // Nobody showable left: the spot is empty, never the removed guest.
  h.sources("[]");
  h.tick(2);
  EXPECT_TRUE(h.follow().participantId.empty()) << "bound '" << h.follow().participantId << "'";
}
