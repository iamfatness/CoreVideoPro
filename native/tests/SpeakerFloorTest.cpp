#include "core/MediaCore.h"
#include "core/SpeakerFloor.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include <cmath>

namespace {
using corevideo::core::MediaCore;
using corevideo::core::SpeakerFloor;
using corevideo::rpc::Json;

Json route(const char* id, const char* mode, const char* participantId,
           const char* captureId = "", const char* personId = "") {
  return Json::Object{{"routeId", id}, {"mode", mode}, {"participantId", participantId},
                      {"captureDeviceId", captureId}, {"personId", personId}};
}

corevideo::modules::CompositorRenderPlan planFor(const Json::Array& routes) {
  MediaCore core;
  (void)core.applyCommands(Json::Array{Json::Object{{"type", "load-scene-graph"},
                                                     {"sceneId", "two-up"}, {"routes", routes}}});
  core.setTilesMemberFrameAgesForTest({});
  return core.lastRenderPlanForTest();
}

const corevideo::modules::CompositorRenderPlanLayer* findLayer(
    const corevideo::modules::CompositorRenderPlan& plan, const std::string& id) {
  for (const auto& layer : plan.layers) if (layer.layerId == id) return &layer;
  return nullptr;
}
}  // namespace

TEST(SpeakerFloor, ZoomAliasesCollapseToOnePersonAndHostFlagPropagates) {
  SpeakerFloor floor;
  floor.observeSource("zoom:guest-7", {}, false);
  floor.observeSource("participant:guest-7", {}, true);
  EXPECT_EQ(floor.personFor("zoom:guest-7"), "guest-7");
  EXPECT_EQ(floor.personFor("participant:guest-7"), "guest-7");
  EXPECT_TRUE(floor.isHost("guest-7"));
  EXPECT_TRUE(floor.claimPersonSlot("zoom:guest-7"));
  EXPECT_FALSE(floor.claimPersonSlot("participant:guest-7"));
}

TEST(SpeakerFloor, CaptureAliasUsesTheSamePersonAsZoom) {
  SpeakerFloor floor;
  floor.observeSource("capture:host-camera", "host-user", true);
  floor.observeSource("zoom:host-user", {}, false);
  EXPECT_EQ(floor.personFor("capture:host-camera"), "host-user");
  EXPECT_TRUE(floor.isHost("host-user"));
  EXPECT_TRUE(floor.claimPersonSlot("capture:host-camera"));
  EXPECT_FALSE(floor.claimPersonSlot("zoom:host-user"));
}

TEST(SpeakerFloorLedger, DebouncesTurnsScoresGuestsAndClearsOnEpoch) {
  SpeakerFloor floor;
  auto guest = [](bool talking) {
    return std::vector<corevideo::core::FloorObservation>{{"zoom:guest-7", {}, false, true, talking}};
  };
  floor.observeFrame(1, 1'000, guest(true));
  floor.observeFrame(1, 1'399, guest(true));
  EXPECT_FALSE(floor.snapshot(1'399)[0].talkingNow);
  floor.observeFrame(1, 1'400, guest(true));
  EXPECT_TRUE(floor.snapshot(1'400)[0].talkingNow);
  EXPECT_EQ(floor.snapshot(1'400)[0].turnStartedAtMs, 1'000u);
  floor.observeFrame(1, 2'000, guest(false));
  floor.observeFrame(1, 2'599, guest(false));
  EXPECT_TRUE(floor.snapshot(2'599)[0].talkingNow);
  floor.observeFrame(1, 2'600, guest(false));
  const auto done = floor.snapshot(2'600);
  EXPECT_FALSE(done[0].talkingNow);
  EXPECT_EQ(done[0].lastTurnMs, 1'000u);
  EXPECT_EQ(done[0].lastSpokeAtMs, 2'000u);
  EXPECT_EQ(done[0].windowTalkMs, 1'000u);
  EXPECT_NEAR(done[0].score, 2.0 * std::exp(-0.6 / 8.0) + 0.125 + 0.025, 0.000001);
  floor.observeFrame(2, 3'000, guest(false));
  EXPECT_EQ(floor.snapshot(3'000)[0].score, 0.0);
}

TEST(SpeakerFloorLedger, AliasesCollapseAndZoomFrameWinsPreferredSource) {
  SpeakerFloor floor;
  floor.observeFrame(1, 1'000, {{"capture:camera-2", "guest-7", false, true, true},
                                {"zoom:guest-7", {}, false, true, true}});
  const auto people = floor.snapshot(1'000);
  ASSERT_EQ(people.size(), 1u);
  EXPECT_EQ(people[0].id, "guest-7");
  EXPECT_EQ(people[0].sourceId, "zoom:guest-7");
}

TEST(SpeakerFloorRenderPlan, TwoUpRefusesDuplicateZoomPersonOnProgram) {
  const auto plan = planFor({route("left", "fixed", "guest-7"),
                             route("right", "active-speaker", "guest-7")});
  const auto* left = findLayer(plan, "route:left");
  const auto* right = findLayer(plan, "route:right");
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  EXPECT_EQ(left->sourceId, "zoom:guest-7");
  EXPECT_TRUE(right->sourceId.empty());
  EXPECT_TRUE(right->participantId.empty());
  EXPECT_TRUE(right->hasFillColor);
  EXPECT_EQ(right->fillColor, "#00000000");
  EXPECT_EQ(right->opacity, 0.f);
  EXPECT_FALSE(plan.warnings.empty());
}

TEST(SpeakerFloorRenderPlan, ExplicitCaptureAliasCannotDuplicateZoomGuest) {
  const auto plan = planFor({route("left", "capture-input", "", "camera-2", "guest-7"),
                             route("right", "fixed", "guest-7")});
  const auto* left = findLayer(plan, "route:left");
  const auto* right = findLayer(plan, "route:right");
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  EXPECT_EQ(left->sourceId, "capture:camera-2");
  EXPECT_TRUE(right->sourceId.empty());
}

TEST(SpeakerFloorRenderPlan, LaterCaptureAliasAppliesBeforeFirstSlotIsClaimed) {
  const auto plan = planFor({route("camera-first", "capture-input", "", "camera-2"),
                             route("zoom-second", "fixed", "guest-7"),
                             route("camera-alias", "capture-input", "", "camera-2", "guest-7")});
  ASSERT_NE(findLayer(plan, "route:camera-first"), nullptr);
  ASSERT_NE(findLayer(plan, "route:zoom-second"), nullptr);
  EXPECT_EQ(findLayer(plan, "route:camera-first")->sourceId, "capture:camera-2");
  EXPECT_TRUE(findLayer(plan, "route:zoom-second")->sourceId.empty());
  EXPECT_TRUE(findLayer(plan, "route:camera-alias")->sourceId.empty());
}

TEST(SpeakerFloorRenderPlan, DistinctGuestsKeepBothSlotsAndShareIsNotAPersonSlot) {
  const auto plan = planFor({route("left", "fixed", "guest-7"),
                             route("share", "screen-share", "guest-7"),
                             route("right", "fixed", "guest-8")});
  ASSERT_NE(findLayer(plan, "route:left"), nullptr);
  ASSERT_NE(findLayer(plan, "route:share"), nullptr);
  ASSERT_NE(findLayer(plan, "route:right"), nullptr);
  EXPECT_EQ(findLayer(plan, "route:left")->sourceId, "zoom:guest-7");
  // C03: a screen-share route binds the SHARE frame ("share:<pid>"), never the
  // participant named on it, so it no longer shows guest-7's camera; with no
  // share live it binds nothing. It still claims no person slot: guest-7's
  // camera on the left keeps its slot, and nothing is refused as a duplicate.
  EXPECT_TRUE(findLayer(plan, "route:share")->sourceId.empty());
  EXPECT_EQ(findLayer(plan, "route:share")->kind, "screen-share");
  EXPECT_EQ(findLayer(plan, "route:right")->sourceId, "zoom:guest-8");
  EXPECT_TRUE(std::none_of(plan.warnings.begin(), plan.warnings.end(), [](const std::string& w) {
    return w.find("Duplicate person slot") != std::string::npos;
  }));
}

// C03 review: the same scene with the share LIVE. A bound share ("share:<pid>")
// still claims no person slot: guest-7's camera keeps its slot beside guest-7's
// share, and nothing is refused as a duplicate.
namespace {
class LiveShareFeed final : public corevideo::core::ISource {
 public:
  LiveShareFeed() { descriptor_.sourceId = "test-share-feed"; descriptor_.kind = "zoom-share"; descriptor_.hasVideo = true; }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override {
    corevideo::core::SourceTick tick;
    corevideo::modules::VideoFrame frame;
    frame.participantId = "share:guest-7";
    frame.width = frame.height = frame.i420Width = frame.i420Height = 2;
    frame.frameId = ++frameId_;
    frame.i420 = std::make_shared<const std::vector<std::uint8_t>>(6, 0xD0);
    tick.video.push_back(std::move(frame));
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }
 private:
  corevideo::core::SourceDescriptor descriptor_;
  std::int64_t frameId_ = 0;
};
// lastRenderPlanForTest() caches only Tiles scenes; record what Program rendered.
class PlanRecordingCompositor final : public corevideo::modules::ICompositor {
 public:
  std::string rendererName() const override { return "speaker-floor-test"; }
  corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
                                          const std::vector<corevideo::modules::VideoFrame>&) override {
    lastPlan = plan;
    corevideo::modules::ProgramFrame frame;
    frame.renderPlanId = plan.renderPlanId;
    frame.frameNumber = ++count;
    return frame;
  }
  corevideo::modules::CompositorRenderPlan lastPlan;
  int64_t count = 0;
};
}  // namespace

TEST(SpeakerFloorRenderPlan, ABoundLiveShareIsNotAPersonSlot) {
  auto modules = corevideo::modules::createStubModules();
  auto owned = std::make_unique<PlanRecordingCompositor>();
  auto* compositor = owned.get();
  modules.compositor = std::move(owned);
  MediaCore core(std::move(modules));
  core.addSourceForTest(std::make_shared<LiveShareFeed>());
  (void)core.applyCommands(Json::Array{
      Json::Object{{"type", "set-screen-share-source"}, {"participantId", "guest-7"}},
      Json::Object{{"type", "load-scene-graph"}, {"sceneId", "two-up"},
                   {"routes", Json::Array{route("left", "fixed", "guest-7"),
                                          route("share", "screen-share", "guest-7"),
                                          route("right", "fixed", "guest-8")}}}});
  for (int i = 0; i < 3; ++i) core.renderDisplayTick();
  const auto& plan = compositor->lastPlan;
  ASSERT_NE(findLayer(plan, "route:share"), nullptr);
  EXPECT_EQ(findLayer(plan, "route:share")->participantId, "share:guest-7");
  EXPECT_EQ(findLayer(plan, "route:left")->sourceId, "zoom:guest-7");
  EXPECT_EQ(findLayer(plan, "route:right")->sourceId, "zoom:guest-8");
  EXPECT_TRUE(std::none_of(plan.warnings.begin(), plan.warnings.end(), [](const std::string& w) {
    return w.find("Duplicate person slot") != std::string::npos;
  }));
}
