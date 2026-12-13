#include "core/MediaCore.h"
#include "core/RenderedSceneAttributionPolicy.h"
#include "core/SourceContinuityLedger.h"
#include "core/TakeRecordPolicy.h"
#include "MediaTestSupport.h"
#include "modules/Interfaces.h"
#include "modules/ZoomSubscriptionChurnPolicy.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using corevideo::core::MediaCore;
using corevideo::core::RenderedSceneAttributionPolicy;
using corevideo::core::TakeRecordPolicy;
using corevideo::modules::ZoomSubscriptionChurnPolicy;

// Emulates the shipping D3D program-buffer adapter closely enough to observe the
// snapshot's rendered-scene attribution: render() attaches the plan it was given
// as renderPlanEvidence (exactly as D3D11CompositorAdapter does at its
// `if (buffered)` submit), and the delivery side republishes it as `latest` with
// an advancing deliverySequence.
//
// `deliver = false` reproduces the shape the live show hit: the buffer keeps
// handing back the SAME delivered frame because the export it pairs `latest_`
// with was busy (or a packet expired and cleared it). Program keeps compositing;
// the peek stops advancing.
class DeliveringCompositor final : public corevideo::modules::ICompositor {
 public:
  std::string rendererName() const override { return "attribution-test"; }
  void configureProgramBuffer(int frames) override { depth = frames; }
  int programBufferFrames() const override { return depth; }
  bool providesProgramTick() const override { return providesTick; }
  corevideo::modules::ProgramFrame render(
      const corevideo::modules::CompositorRenderPlan& plan,
      const std::vector<corevideo::modules::VideoFrame>& frames) override {
    for (const auto& source : frames) presentedFrameIds[source.participantId] = source.frameId;
    corevideo::modules::ProgramFrame frame;
    frame.frameNumber = ++produced;
    frame.renderPlanId = plan.renderPlanId;
    frame.gpuComposed = true;
    if (autoTick) ++tick;
    frame.programTick = tick;
    frame.renderPlanEvidence =
        std::make_shared<const corevideo::modules::CompositorRenderPlan>(plan);
    if (deliver) {
      latest = frame;
      latest.deliverySequence = ++deliverySequence;
      hasLatest = true;
    }
    return frame;
  }
  bool latestDeliveredProgramFrame(corevideo::modules::ProgramFrame& out) const override {
    if (!hasLatest) return false;
    out = latest;
    return true;
  }
  int depth = 0, produced = 0;
  long long tick = 0;  // ProgramFrame::programTick the fake stamps (0 = not provided)
  bool autoTick = false;      // advance `tick` on every render (Metal: strictly increasing per composite)
  bool providesTick = false;  // ICompositor::providesProgramTick (Metal true; D3D11 false)
  long long deliverySequence = 0;
  bool deliver = true, hasLatest = false;
  corevideo::modules::ProgramFrame latest;
  std::map<std::string, std::int64_t> presentedFrameIds;
};

void loadTilesScene(MediaCore& core, const char* sceneId, const std::vector<std::string>& members) {
  corevideo::rpc::Json::Array memberJson;
  for (const auto& member : members) memberJson.push_back(corevideo::rpc::Json{member});
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json{corevideo::rpc::Json::Object{
          {"type", corevideo::rpc::Json{"load-scene-graph"}},
          {"sceneId", corevideo::rpc::Json{sceneId}},
          {"routes", corevideo::rpc::Json{corevideo::rpc::Json::Array{}}},
          {"tiles", corevideo::rpc::Json{corevideo::rpc::Json::Object{
              {"layerId", corevideo::rpc::Json{std::string("tiles:") + sceneId}},
              {"members", corevideo::rpc::Json{memberJson}},
              {"style", corevideo::rpc::Json{corevideo::rpc::Json::Object{
                  {"fillMode", corevideo::rpc::Json{"auto"}},
                  {"backgroundColor", corevideo::rpc::Json{"#101418"}}}}}}}}}}});
}

const corevideo::rpc::Json* programFrameNode(const corevideo::rpc::Json& snapshot) {
  return snapshot.get("programFrame");
}

std::string renderedSceneId(const MediaCore& core) {
  const auto snapshot = core.sessionState();
  const auto* node = programFrameNode(snapshot);
  if (!node) return "<missing>";
  return node->getString("sceneId");
}

std::string attribution(const MediaCore& core) {
  const auto snapshot = core.sessionState();
  const auto* node = programFrameNode(snapshot);
  if (!node) return "<missing>";
  return node->getString("sceneIdAttribution");
}

}  // namespace

// ---------------------------------------------------------------------------
// The defect: the program frame's scene id did not follow a Take.
// ---------------------------------------------------------------------------

TEST(RenderedSceneAttribution, TheRenderedSceneIdFollowsATake) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  loadTilesScene(core, "scene-a", {"zoom:1", "zoom:2"});
  core.renderDisplayTick();
  EXPECT_EQ(renderedSceneId(core), "scene-a");
  EXPECT_EQ(attribution(core), "live");

  loadTilesScene(core, "scene-b", {"zoom:1", "zoom:2"});
  core.renderDisplayTick();
  EXPECT_EQ(renderedSceneId(core), "scene-b");
  EXPECT_EQ(attribution(core), "live");
}

TEST(RenderedSceneAttribution, AnAttributionNothingHasConfirmedIsNeverKeptAsserted) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<DeliveringCompositor>();
  auto* buffer = compositor.get();
  modules.compositor = std::move(compositor);
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  loadTilesScene(core, "scene-a", {"zoom:1", "zoom:2"});
  core.renderDisplayTick();
  ASSERT_EQ(renderedSceneId(core), "scene-a");

  // Delivery stops advancing — the buffer keeps handing back the same frame.
  // Program is still compositing (the scene changed and its layers are built),
  // so the snapshot must not go on asserting scene-a as what Program rendered.
  buffer->deliver = false;
  loadTilesScene(core, "scene-b", {"zoom:1", "zoom:2"});
  core.renderDisplayTick();
  // A beat of delivery jitter is allowed to hold, and says so.
  EXPECT_EQ(attribution(core), "holding");
  EXPECT_EQ(renderedSceneId(core), "scene-a");

  for (int tick = 0; tick < RenderedSceneAttributionPolicy::kHoldTicks + 2; ++tick) {
    core.renderDisplayTick();
  }
  EXPECT_EQ(attribution(core), "unknown");
  EXPECT_EQ(renderedSceneId(core), "")
      << "attribution kept asserting a scene Program stopped delivering";

  // ...and it recovers the moment a real delivery arrives again.
  buffer->deliver = true;
  core.renderDisplayTick();
  EXPECT_EQ(attribution(core), "live");
  EXPECT_EQ(renderedSceneId(core), "scene-b");
}

// The QA judge bounds a recording by the Program tick the core reports at record
// start and stop, so the tick must be published (and only when a compositor
// provides one: D3D11 leaves programTick 0, and its node must not grow a key).
TEST(RenderedSceneAttribution, ThePublishedProgramTickIsTheDeliveredFramesTickAndAbsentWhenNotProvided) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<DeliveringCompositor>();
  auto* fake = compositor.get();
  modules.compositor = std::move(compositor);
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  loadTilesScene(core, "scene-a", {"zoom:1"});
  core.renderDisplayTick();
  const auto before = core.sessionState();
  ASSERT_NE(programFrameNode(before), nullptr);
  EXPECT_EQ(programFrameNode(before)->get("programTick"), nullptr);
  fake->tick = 4242;
  core.renderDisplayTick();
  const auto after = core.sessionState();
  const auto* node = programFrameNode(after);
  ASSERT_NE(node, nullptr);
  ASSERT_NE(node->get("programTick"), nullptr);
  EXPECT_EQ(node->getNumber("programTick"), 4242);
}

// Review round 2. The QA judge's window must be an OBSERVATION of Program compositing, not
// the delivered frame's tick: with the buffer on, `programFrame.programTick` comes from
// lastProgramFrame_, which is refreshed only when the buffer's PEEK succeeds, so it stands
// still whenever delivery does (a peek is not an observation). `compositedProgramTick`
// (top level) is the compositor's own tick as of its last composite and must advance on
// every composite; the existing field keeps meaning "the delivered frame's tick".
TEST(RenderedSceneAttribution, TheCompositedProgramTickAdvancesOnEveryCompositeWhileTheDeliveredPeekStandsStill) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<DeliveringCompositor>();
  auto* fake = compositor.get();
  fake->providesTick = true;
  fake->autoTick = true;
  modules.compositor = std::move(compositor);
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  ASSERT_GT(fake->programBufferFrames(), 0) << "this test needs the buffered branch";
  loadTilesScene(core, "scene-a", {"zoom:1"});
  core.renderDisplayTick();
  const auto first = core.sessionState();
  ASSERT_NE(first.get("compositedProgramTick"), nullptr);
  EXPECT_EQ(first.getNumber("compositedProgramTick"), fake->tick);
  EXPECT_EQ(programFrameNode(first)->getNumber("programTick"), fake->tick);
  const auto deliveredTick = fake->tick;

  fake->deliver = false;  // the peek keeps handing back the same delivered frame
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  const auto later = core.sessionState();
  EXPECT_EQ(later.getNumber("compositedProgramTick"), deliveredTick + 5)
      << "the composited tick must follow the compositor, not the delivered-frame peek";
  EXPECT_EQ(programFrameNode(later)->getNumber("programTick"), deliveredTick)
      << "programFrame.programTick keeps its meaning: the delivered frame's tick";
}

// The D3D11/Windows snapshot must not change shape. Absence is STRUCTURAL (the compositor
// does not declare a Program tick), not an accident of a zero value: a compositor that
// stamps ticks without declaring them still publishes no composited tick.
TEST(RenderedSceneAttribution, AD3D11ShapedCoreKeepsItsSnapshotKeySet) {
  const std::set<std::string> programFrameKeys{
      "sceneId", "revision", "sceneIdAttribution", "sceneIdAttributionTicks", "deliverySequence", "videoSources", "frameNumber",
      "renderPlanId", "renderer", "health", "width", "height", "fps", "timestampMs", "layerCount", "gpuComposed",
      "programPixelSignature", "renderPlanSignature", "warnings"};
  auto keysOf = [](const corevideo::rpc::Json& node) {
    std::set<std::string> keys;
    for (const auto& [key, value] : node.asObject()) keys.insert(key);
    return keys;
  };
  {
    MediaCore core(corevideo::modules::createStubModules());
    core.enableAudioOutputWorker();
    loadTilesScene(core, "scene-a", {"zoom:1"});
    core.renderDisplayTick();
    const auto state = core.sessionState();
    EXPECT_EQ(state.get("compositedProgramTick"), nullptr);
    EXPECT_EQ(keysOf(*programFrameNode(state)), programFrameKeys);
  }
  {
    auto modules = corevideo::modules::createStubModules();
    auto compositor = std::make_unique<DeliveringCompositor>();
    compositor->autoTick = true;  // stamps ticks, but does not declare them (providesTick false)
    modules.compositor = std::move(compositor);
    MediaCore core(std::move(modules));
    core.enableAudioOutputWorker();
    loadTilesScene(core, "scene-a", {"zoom:1"});
    core.renderDisplayTick();
    EXPECT_EQ(core.sessionState().get("compositedProgramTick"), nullptr);
  }
}

TEST(RenderedSceneAttribution, TheAttributionFieldsArePresentBeforeAnythingHappens) {
  auto modules = corevideo::modules::createStubModules();
  MediaCore core(std::move(modules));
  const auto snapshot = core.sessionState();
  const auto* node = programFrameNode(snapshot);
  ASSERT_NE(node, nullptr);
  ASSERT_NE(node->get("sceneIdAttribution"), nullptr);
  ASSERT_NE(node->get("sceneIdAttributionTicks"), nullptr);
  ASSERT_NE(node->get("deliverySequence"), nullptr);
  ASSERT_NE(snapshot.get("takeRecords"), nullptr);
  ASSERT_NE(snapshot.get("zoomSubscriptionChurn"), nullptr);
  // No engine in this build path: the node still exists and says so.
  EXPECT_FALSE(snapshot.get("zoomSubscriptionChurn")->get("engine")->asBool(true));
  EXPECT_EQ(snapshot.get("takeRecords")->getNumber("count"), 0);
}

TEST(RenderedSceneAttributionPolicyRules, ADeliveryThatDidNotAdvanceIsHeldThenForgotten) {
  using Action = RenderedSceneAttributionPolicy::Action;
  EXPECT_EQ(RenderedSceneAttributionPolicy::evaluate(true, true, 0).action, Action::Follow);
  // A delivered frame with no evidence attributes nothing — and must not inherit
  // the previous frame's scene, which is the same lie one frame later.
  EXPECT_EQ(RenderedSceneAttributionPolicy::evaluate(true, false, 0).action, Action::Forget);
  EXPECT_EQ(RenderedSceneAttributionPolicy::evaluate(false, true, 1).action, Action::Hold);
  EXPECT_EQ(
      RenderedSceneAttributionPolicy::evaluate(
          false, true, RenderedSceneAttributionPolicy::kHoldTicks).action,
      Action::Hold);
  EXPECT_EQ(
      RenderedSceneAttributionPolicy::evaluate(
          false, true, RenderedSceneAttributionPolicy::kHoldTicks + 1).action,
      Action::Forget);
  EXPECT_EQ(std::string(RenderedSceneAttributionPolicy::evaluate(true, true, 0).state), "live");
  EXPECT_EQ(std::string(RenderedSceneAttributionPolicy::evaluate(false, true, 1).state), "holding");
  EXPECT_EQ(std::string(RenderedSceneAttributionPolicy::evaluate(false, true, 999).state), "unknown");
}

// ---------------------------------------------------------------------------
// The take record.
// ---------------------------------------------------------------------------

TEST(TakeRecord, ATakeIsRecordedWithBothSidesOfTheWall) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  loadTilesScene(core, "scene-a", {"zoom:1", "zoom:2"});
  core.renderDisplayTick();
  loadTilesScene(core, "scene-b", {"zoom:1", "zoom:2"});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto* takes = snapshot.get("takeRecords");
  ASSERT_NE(takes, nullptr);
  ASSERT_NE(takes->get("records"), nullptr);
  const auto& records = takes->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& second = records[1];
  EXPECT_EQ(second.getString("fromSceneId"), "scene-a");
  EXPECT_EQ(second.getString("toSceneId"), "scene-b");
  EXPECT_EQ(second.getString("fromRenderPlanId"), "scene-a:0:0");
  EXPECT_EQ(second.getString("toRenderPlanId"), "scene-b:0:0");
  EXPECT_EQ(second.getString("fromWallKey"), "scene-a:tiles:scene-a");
  EXPECT_EQ(second.getString("toWallKey"), "scene-b:tiles:scene-b");
  ASSERT_NE(second.get("fromLayerIds"), nullptr);
  ASSERT_NE(second.get("toLayerIds"), nullptr);
  EXPECT_FALSE(second.get("toLayerIds")->asArray().empty());
  // This wall was never settled in Preview, so it could not be adopted — the
  // record says "reset"/"rebuilt" rather than certifying a clean cut.
  EXPECT_EQ(second.getString("wall"), "reset");
  EXPECT_EQ(second.getString("verdict"), "rebuilt");
  EXPECT_EQ(second.getNumber("subscriptionChurnDelta"), 0);
  // The ring is bounded; a record is never pending once its frame rendered.
  EXPECT_FALSE(takes->get("pending")->asBool(true));
}

TEST(TakeRecordPolicyRules, TheWallVerdictSeparatesACutFromARebuild) {
  TakeRecordPolicy::Observation observation;
  observation.hasWallAfter = false;
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "no-wall");

  observation.hasWallAfter = true;
  observation.wallContinuous = false;
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).wall), "reset");
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "rebuilt");

  observation.wallContinuous = true;
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).wall), "continuous");
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "cut");

  // Adopted, but the wall's live background never made the first program frame.
  observation.liveBackgroundExpected = true;
  observation.liveBackgroundEmitted = false;
  EXPECT_TRUE(TakeRecordPolicy::evaluate(observation).backgroundDropped);
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "rebuilt");

  // Adopted with its background, but a subscription churned in the same tick.
  observation.liveBackgroundEmitted = true;
  observation.subscriptionChurnDelta = 1;
  EXPECT_TRUE(TakeRecordPolicy::evaluate(observation).subscriptionsChurned);
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "rebuilt");

  observation.subscriptionChurnDelta = 0;
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "cut");
}

// ---------------------------------------------------------------------------
// Per-source continuity: a Take is only a cut if every source on both sides of
// it kept its clock, and every source it brought on air had a frame.
// ---------------------------------------------------------------------------

TEST(TakeRecordPolicyRules, ASharedSourceThatRestartedDeniesTheCut) {
  TakeRecordPolicy::Observation observation;
  observation.hasWallAfter = false;
  observation.sharedSources.push_back({"background:bg", 1, 2, 40, 1});
  observation.sharedSources.push_back({"zoom:7", 3, 3, 500, 501});
  const auto verdict = TakeRecordPolicy::evaluate(observation);
  EXPECT_TRUE(verdict.sharedSourceRestarted);
  ASSERT_EQ(verdict.restartedSources.size(), 1u);
  EXPECT_EQ(verdict.restartedSources[0], "background:bg");
  EXPECT_EQ(std::string(verdict.verdict), "rebuilt");
}

TEST(TakeRecordPolicyRules, SharedSourcesThatKeptTheirGenerationAllowACut) {
  TakeRecordPolicy::Observation observation;
  observation.hasWallAfter = true;
  observation.wallContinuous = true;
  observation.sharedSources.push_back({"background:bg", 1, 1, 40, 45});
  const auto verdict = TakeRecordPolicy::evaluate(observation);
  EXPECT_FALSE(verdict.sharedSourceRestarted);
  EXPECT_EQ(std::string(verdict.verdict), "cut");
}

TEST(TakeRecordPolicyRules, ANoWallTakeWithNoRestartIsACutNotNoWall) {
  // A plain scene-to-scene cut that shares a background: the verdict must be
  // about the sources, not only about the wall.
  TakeRecordPolicy::Observation observation;
  observation.hasWallAfter = false;
  observation.sharedSources.push_back({"background:bg", 2, 2, 10, 11});
  EXPECT_EQ(std::string(TakeRecordPolicy::evaluate(observation).verdict), "cut");
}

TEST(TakeRecordPolicyRules, ASourceMissingOnTheFirstFrameDeniesTheCut) {
  // A source the take brought on air with no frame on its first program tick is
  // a cold start the operator watched happen, whatever the shared ones did.
  TakeRecordPolicy::Observation observation;
  observation.hasWallAfter = false;
  observation.sharedSources.push_back({"zoom:7", 3, 3, 500, 501});
  observation.sourcesMissingOnFirstFrame.push_back("background:bg");
  const auto verdict = TakeRecordPolicy::evaluate(observation);
  EXPECT_FALSE(verdict.sharedSourceRestarted);
  EXPECT_TRUE(verdict.sourceMissing);
  EXPECT_EQ(verdict.missingSources, (std::vector<std::string>{"background:bg"}));
  EXPECT_EQ(std::string(verdict.verdict), "rebuilt");
}

namespace {

corevideo::modules::VideoFrame solidMediaFrame(const std::string& sourceId, std::int64_t frameId,
                                               std::int64_t timestampMs, int width, int height) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = sourceId;
  frame.width = width;
  frame.height = height;
  frame.naturalWidth = width;
  frame.naturalHeight = height;
  frame.timestampMs = timestampMs;
  frame.pixelWidth = width;
  frame.pixelHeight = height;
  frame.pixelStride = width * 4;
  frame.frameId = frameId;
  auto pixels = std::make_shared<std::vector<std::uint8_t>>(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);
  for (std::size_t index = 0; index < pixels->size(); index += 4) {
    (*pixels)[index + 0] = 0x22;
    (*pixels)[index + 1] = 0xb4;
    (*pixels)[index + 2] = 0xf1;
    (*pixels)[index + 3] = 0xff;
  }
  frame.pixels = std::move(pixels);
  return frame;
}

std::string mediaSourceId(const corevideo::modules::MediaDecodeRequest& request) {
  return request.sourceId.empty() ? "media:" + request.assetId : request.sourceId;
}

// SolidMediaFrameSource (MediaCoreCommandTest.cpp) with one change: every
// source runs its OWN frame clock, the way a real decoder does, and a test can
// reopen one (`restart`) so its frame ids go back to 1.
class CountingMediaFrameSource final : public corevideo::modules::IMediaDecoder {
 public:
  std::vector<corevideo::modules::VideoFrame> pollMediaFrames(
      const corevideo::modules::MediaDecodeRequest& request,
      int64_t timestampMs) override {
    if (request.assetId.empty() || request.assetPath.empty()) return {};
    const auto sourceId = mediaSourceId(request);
    std::int64_t next = 0;
    {
      std::lock_guard<std::mutex> lock(mutex());
      if (heldSources.count(sourceId) > 0) {
        ++heldPolls[sourceId];
        return {};
      }
      next = ++frameIds[sourceId];
    }
    return {solidMediaFrame(sourceId, next, timestampMs, 16, 16)};
  }
  // #535 slice 3b: the module set carries a FACTORY, so each media source gets
  // its own instance on its own worker. The frame-id book is shared and static
  // so a test can still reopen one source's decoder mid-run.
  static void restart(const std::string& sourceId) {
    std::lock_guard<std::mutex> lock(mutex());
    frameIds[sourceId] = 0;
    heldSources.erase(sourceId);
  }
  static int hold(const std::string& sourceId) {
    std::lock_guard<std::mutex> lock(mutex());
    heldSources.insert(sourceId);
    return heldPolls[sourceId];
  }
  static int heldPollCount(const std::string& sourceId) {
    std::lock_guard<std::mutex> lock(mutex());
    return heldPolls[sourceId];
  }
  static void resetAll() {
    std::lock_guard<std::mutex> lock(mutex());
    frameIds.clear();
    heldSources.clear();
    heldPolls.clear();
  }
  // The decoder's OWN book, read without rendering. A take-record test has to
  // know the worker has produced the frame it is about to judge BEFORE it
  // issues the Take - and it cannot find that out from the bus, because the
  // only thing that advances the bus's counters is an ingest, i.e. the very
  // render tick whose observation the record is supposed to capture.
  static std::int64_t frameIdFor(const std::string& sourceId) {
    std::lock_guard<std::mutex> lock(mutex());
    const auto found = frameIds.find(sourceId);
    return found == frameIds.end() ? 0 : found->second;
  }
  static std::mutex& mutex() {
    static std::mutex m;
    return m;
  }
  static inline std::map<std::string, std::int64_t> frameIds;
  static inline std::set<std::string> heldSources;
  static inline std::map<std::string, int> heldPolls;
};

// A decoder that cold-starts: the first time a source is asked for, it has
// nothing yet; every later poll delivers a frame on that source's own clock.
// An optional gate holds the decoder cold until the test explicitly releases it.
class ColdStartMediaFrameSource final : public corevideo::modules::IMediaDecoder {
 public:
  explicit ColdStartMediaFrameSource(std::shared_ptr<std::atomic<bool>> ready = {})
      : ready_(std::move(ready)) {}
  std::vector<corevideo::modules::VideoFrame> pollMediaFrames(
      const corevideo::modules::MediaDecodeRequest& request,
      int64_t timestampMs) override {
    if (ready_ && !ready_->load()) return {};
    if (request.assetId.empty() || request.assetPath.empty()) return {};
    const auto sourceId = mediaSourceId(request);
    if (polled.insert(sourceId).second) return {};  // first poll: still opening
    return {solidMediaFrame(sourceId, ++frameIds[sourceId], timestampMs, 16, 9)};
  }
  std::set<std::string> polled;
  std::map<std::string, std::int64_t> frameIds;
 private:
  std::shared_ptr<std::atomic<bool>> ready_;
};

corevideo::rpc::Json backgroundScene(const char* sceneId, const char* assetId,
                                     const char* type = "load-scene-graph") {
  return corevideo::rpc::Json::Object{
      {"type", type},
      {"sceneId", sceneId},
      {"background", corevideo::rpc::Json::Object{
          {"mediaAssetId", assetId}, {"mediaAssetName", "bg"}, {"mediaAssetKind", "video"},
          {"mediaAssetPath", "C:\\media\\bg.mp4"}, {"playing", true}}},
      {"routes", corevideo::rpc::Json::Array{}}};
}

// A scene whose only layer is a clip ROUTE. Since #535 slice 3b the wire
// carries no playback key and no play flag: which BUS the route is on is the
// whole transport decision (Cued on Preview, Live on Program).
corevideo::rpc::Json clipRouteScene(const char* sceneId, const char* assetId,
                                    const char* type = "load-scene-graph") {
  return corevideo::rpc::Json::Object{
      {"type", type},
      {"sceneId", sceneId},
      {"routes", corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
          {"routeId", "clip-route"},
          {"mode", "fixed"},
          {"mediaAssetId", assetId},
          {"mediaAssetName", "clip"},
          {"mediaAssetKind", "video"},
          {"mediaAssetPath", "C:\\media\\clip.mp4"},
          {"rect", corevideo::rpc::Json::Object{{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}}}}}}};
}

corevideo::rpc::Json emptyScene(const char* sceneId, const char* type = "load-scene-graph") {
  return corevideo::rpc::Json::Object{
      {"type", type},
      {"sceneId", sceneId},
      {"routes", corevideo::rpc::Json::Array{}}};
}

// A scene with one explicitly routed Zoom guest: the core resolves it to a
// layer with sourceId "zoom:<pid>" and participantId "<pid>" (RouteSourcePolicy).
corevideo::rpc::Json zoomRouteScene(const char* sceneId, const char* participantId,
                                    const char* type = "load-scene-graph") {
  return corevideo::rpc::Json::Object{
      {"type", type},
      {"sceneId", sceneId},
      {"routes", corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
          {"routeId", "guest"}, {"mode", "fixed"}, {"participantId", participantId}}}}};
}

// A Zoom capture source whose frames are keyed by the BARE participant id, the
// way the real engine keys them, each guest on its own frame clock. `restart`
// reopens a guest (frame ids go back to 1); `pause` stops it delivering.
class CountingZoomSource final : public corevideo::core::ISource {
 public:
  CountingZoomSource() {
    descriptor_.sourceId = "counting-zoom";
    descriptor_.kind = "zoom-slate";
    descriptor_.hasVideo = true;
  }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override {
    corevideo::core::SourceTick tick;
    tick.health = corevideo::core::SourceHealth::Producing;
    for (const auto& participantId : participants) {
      if (paused.count(participantId) > 0) continue;
      corevideo::modules::VideoFrame frame;
      frame.participantId = participantId;
      frame.width = frame.height = 2;
      frame.frameId = ++frameIds[participantId];
      if (metadataOnly.count(participantId) == 0) {
        frame.i420Width = frame.i420Height = 2;
        frame.i420 = std::make_shared<const std::vector<std::uint8_t>>(6, 128);
      }
      tick.video.push_back(std::move(frame));
    }
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }
  void restart(const std::string& participantId) { frameIds[participantId] = 0; }
  std::vector<std::string> participants{"7"};
  std::set<std::string> paused;
  std::set<std::string> metadataOnly;
  std::map<std::string, std::int64_t> frameIds;

 private:
  corevideo::core::SourceDescriptor descriptor_;
};

// Bounded wait on real decoder work: poll `CountingMediaFrameSource`'s own
// frame-id book until `done` accepts it. Deliberately NOT a fixed sleep, and
// deliberately NOT a render tick - see frameIdFor's comment.
bool waitForDecoderFrameId(const std::string& sourceId,
                           const std::function<bool(std::int64_t)>& done,
                           int timeoutMs = 2000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    if (done(CountingMediaFrameSource::frameIdFor(sourceId))) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return done(CountingMediaFrameSource::frameIdFor(sourceId));
}

bool arrayContains(const corevideo::rpc::Json* node, const std::string& value) {
  if (node == nullptr) return false;
  for (const auto& item : node->asArray()) {
    if (item.asString() == value) return true;
  }
  return false;
}

}  // namespace

TEST(TakeRecord, ASharedBackgroundThatKeptItsGenerationIsACut) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<DeliveringCompositor>();
  auto* presentedFrames = compositor.get();
  modules.compositor = std::move(compositor);
  CountingMediaFrameSource::resetAll();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<CountingMediaFrameSource>();
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{backgroundScene("scene-a", "bg-1")});
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg-1");
  }));
  for (int i = 0; i < 5; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  // The take's "after" half must be a genuinely LATER picture than the ledger's
  // last observation, so wait (bounded) until the worker has actually decoded
  // past the frame id the ticks above consumed.
  // Observe the consumer, not the decoder's head: the latter can already be
  // three frames ahead with its bounded queue full. Waiting for more decoding
  // without consuming that queue deadlocks the test on a fast worker.
  const std::int64_t presented = presentedFrames->presentedFrameIds.at("background:bg-1");
  // Exercise the full three-frame queue deliberately, rather than depending
  // on whether this machine happens to schedule the producer ahead of us.
  ASSERT_TRUE(waitForDecoderFrameId("background:bg-1",
                                    [&](std::int64_t id) { return id >= presented + 3; }));
  ASSERT_TRUE(waitForDecoderFrameId("background:bg-1",
                                    [&](std::int64_t id) { return id > presented + 1; }))
      << "the media worker never decoded past the frame the pre-take ticks presented";
  (void)core.applyCommands(corevideo::rpc::Json::Array{backgroundScene("scene-b", "bg-1")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "cut");
  EXPECT_FALSE(take.get("sharedSourceRestarted")->asBool(true));
  const auto& sources = take.get("sources")->asArray();
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0].getString("sourceId"), "background:bg-1");
  EXPECT_EQ(sources[0].getNumber("generationBefore"), 1);
  EXPECT_EQ(sources[0].getNumber("generationAfter"), 1);
  EXPECT_GT(sources[0].getNumber("frameIdAfter"), sources[0].getNumber("frameIdBefore"));
}

TEST(TakeRecord, ASharedBackgroundThatRestartedAcrossTheTakeIsRebuilt) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<DeliveringCompositor>();
  auto* presentedFrames = compositor.get();
  modules.compositor = std::move(compositor);
  CountingMediaFrameSource::resetAll();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<CountingMediaFrameSource>();
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{backgroundScene("scene-a", "bg-1")});
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg-1");
  }));
  for (int i = 0; i < 5; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  // Stop the test decoder while render ticks drain its bounded three-frame
  // queue. Otherwise the worker can be blocked on a full queue and never poll
  // after restart, however long the test waits (especially under TSan).
  const auto priorHeldPolls = CountingMediaFrameSource::hold("background:bg-1");
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [&](MediaCore&) {
    return CountingMediaFrameSource::heldPollCount("background:bg-1") > priorHeldPolls;
  })) << "the media worker never acknowledged the hold";
  const auto lastOldFrame = CountingMediaFrameSource::frameIdFor("background:bg-1");
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [&](MediaCore&) {
    const auto found = presentedFrames->presentedFrameIds.find("background:bg-1");
    return found != presentedFrames->presentedFrameIds.end() && found->second >= lastOldFrame;
  })) << "the pre-restart queue never drained to Program";
  // Release the worker at frame 1 BEFORE the Take. No render tick follows the
  // release until the Take, so its first Program frame observes the regression.
  CountingMediaFrameSource::restart("background:bg-1");
  ASSERT_TRUE(waitForDecoderFrameId("background:bg-1",
                                    [](std::int64_t id) { return id >= 1; }))
      << "the media worker never decoded a frame after the reopen";
  (void)core.applyCommands(corevideo::rpc::Json::Array{backgroundScene("scene-b", "bg-1")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "rebuilt");
  EXPECT_TRUE(take.get("sharedSourceRestarted")->asBool(false));
  ASSERT_EQ(take.get("restartedSources")->asArray().size(), 1u);
  EXPECT_EQ(take.get("restartedSources")->asArray()[0].asString(), "background:bg-1");
}

TEST(TakeRecord, AMediaBackgroundThatHasNoFrameOnTheFirstProgramTickIsRebuilt) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  // A worker can poll twice before the first display tick, especially under
  // TSan. One empty poll does not establish a missing first Program frame.
  auto decoderReady = std::make_shared<std::atomic<bool>>(false);
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<ColdStartMediaFrameSource>(decoderReady);
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{emptyScene("scene-a")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{backgroundScene("scene-b", "bg-1")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "rebuilt");
  EXPECT_TRUE(take.get("sourceMissing")->asBool(false));
  ASSERT_NE(take.get("missingSources"), nullptr);
  bool named = false;
  for (const auto& id : take.get("missingSources")->asArray()) {
    if (id.asString() == "background:bg-1") named = true;
  }
  EXPECT_TRUE(named) << "missingSources did not name background:bg-1";
  decoderReady->store(true);
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg-1");
  })) << "the cold decoder did not recover after its first-frame gate opened";
}

// Zoom frames are keyed by the BARE participant id while the plan layer carries
// sourceId "zoom:<pid>": the record must judge the key the compositor matches
// frames by, or every Zoom source is silently exempt from the rule.
TEST(TakeRecord, AZoomGuestWhoseRendererRestartedAcrossTheTakeIsRebuilt) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  auto zoom = std::make_shared<CountingZoomSource>();
  auto* zoomPtr = zoom.get();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({zoom});
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-a", "7")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-b", "7")});
  zoomPtr->restart("7");  // the engine rebuilt this guest's renderer on the take
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "rebuilt");
  EXPECT_TRUE(take.get("sharedSourceRestarted")->asBool(false));
  EXPECT_TRUE(arrayContains(take.get("restartedSources"), "7"))
      << "restartedSources did not name the Zoom guest by its frame key";
}

TEST(TakeRecord, AZoomGuestWhoKeptRunningAcrossTheTakeIsACut) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();

  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<CountingZoomSource>()});
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-a", "7")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-b", "7")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "cut");
  const auto& sources = take.get("sources")->asArray();
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0].getString("sourceId"), "7");
  EXPECT_EQ(sources[0].getNumber("generationBefore"), sources[0].getNumber("generationAfter"));
}

// A Take promotes Preview: a guest the operator was watching on Preview is a
// source "before" the take even though Program never showed it.
//
// A Zoom guest here; the media-background twin of this test is
// ABackgroundTakenFromPreviewIsAlreadyRunningOnProgram below (slice-1 Task 3
// removed the `preview:` rename that used to make it a separate decoder).
TEST(TakeRecord, ASourceSeenOnPreviewBeforeTheTakeIsJudgedAsShared) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();

  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<CountingZoomSource>()});
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      emptyScene("scene-a"), zoomRouteScene("scene-b", "7", "set-preview-scene")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      zoomRouteScene("scene-b", "7"), emptyScene("scene-a", "set-preview-scene")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_TRUE(arrayContains(take.get("fromSourceIds"), "7"))
      << "the outgoing Preview plan's sources were not part of the take's before-set";
  const auto& sources = take.get("sources")->asArray();
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0].getString("sourceId"), "7");
  EXPECT_EQ(take.getString("verdict"), "cut");
}

// The owner's report, end to end: a media background cued on Preview is the
// SAME decoder Program cuts to, so it is already running on the first program
// tick. With the old `preview:` rename, Program cold-started a second decoder
// here (no frame on the first tick -> sourceMissing -> rebuilt).
TEST(TakeRecord, ABackgroundTakenFromPreviewIsAlreadyRunningOnProgram) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<ColdStartMediaFrameSource>();
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      emptyScene("scene-a"), backgroundScene("scene-b", "bg-1", "set-preview-scene")});
  // This one asserts the cue is ALREADY RUNNING when Program takes it, so it
  // pumps (unlike the cold-start tests above, which deliberately do not).
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg-1");
  }));
  for (int i = 0; i < 5; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      backgroundScene("scene-b", "bg-1"), emptyScene("scene-a", "set-preview-scene")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "cut");
  EXPECT_FALSE(take.get("sourceMissing")->asBool(true));
  bool found = false;
  for (const auto& source : take.get("sources")->asArray()) {
    if (source.getString("sourceId") != "background:bg-1") continue;
    found = true;
    EXPECT_FALSE(source.get("restarted")->asBool(true));
  }
  EXPECT_TRUE(found) << "sources[] did not name background:bg-1";
}

// "Expected a frame" means RUNNING at arm time, not ever observed: a guest whose
// video stopped long before the take is not a cold start the take caused.
TEST(TakeRecord, ASourceLongGoneBeforeTheTakeIsNotCalledMissing) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  auto zoom = std::make_shared<CountingZoomSource>();
  auto* zoomPtr = zoom.get();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({zoom});
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-a", "7")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  zoomPtr->paused.insert("7");  // the guest turned their camera off
  for (int i = 0; i < corevideo::core::SourceContinuityLedger::absentTicksBeforeRestart + 10; ++i) {
    core.renderDisplayTick();
  }
  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-b", "7")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_FALSE(take.get("sourceMissing")->asBool(true));
  EXPECT_TRUE(take.get("missingSources")->asArray().empty())
      << "a source absent long before the take was reported missing on its first frame";
}

// ...but a guest who was running right up to the take and has no frame on its
// first program tick IS missing: the recency window must not excuse that.
TEST(TakeRecord, AZoomGuestRunningAtTheTakeWithNoFirstFrameIsMissing) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  auto zoom = std::make_shared<CountingZoomSource>();
  auto* zoomPtr = zoom.get();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({zoom});
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-a", "7")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-b", "7")});
  zoomPtr->paused.insert("7");  // torn down exactly on the take
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "rebuilt");
  EXPECT_TRUE(arrayContains(take.get("missingSources"), "7"));
}

// A metadata-only frame (a Zoom roster entry with no pixels and no I420) puts
// nothing on air: it must not count as the guest "having a frame" on the first
// program tick, nor keep the guest's continuity alive.
TEST(TakeRecord, AMetadataOnlyZoomFrameDoesNotCountAsHavingAFrame) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  auto zoom = std::make_shared<CountingZoomSource>();
  auto* zoomPtr = zoom.get();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({zoom});
  core.enableAudioOutputWorker();

  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-a", "7")});
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{zoomRouteScene("scene-b", "7")});
  zoomPtr->metadataOnly.insert("7");  // video torn down on the take; the roster entry remains
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_EQ(records.size(), 2u);
  const auto& take = records[1];
  EXPECT_EQ(take.getString("verdict"), "rebuilt");
  EXPECT_TRUE(take.get("sourceMissing")->asBool(false));
  EXPECT_TRUE(arrayContains(take.get("missingSources"), "7"))
      << "a content-less roster frame was counted as the guest having a frame";
}

// ---------------------------------------------------------------------------
// Subscription churn.
// ---------------------------------------------------------------------------

TEST(ZoomSubscriptionChurnPolicyRules, ResolutionCapEvictionAndDepartureAreDistinct) {
  using Change = ZoomSubscriptionChurnPolicy::Change;

  // First subscribe: the subscription starting, not churning.
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifySubscribe({false, -1, 1, false}), Change::Initial);
  EXPECT_FALSE(ZoomSubscriptionChurnPolicy::countsAsChurn(Change::Initial));

  // Same source, same key: nothing is sent and nothing churned.
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifySubscribe({true, 1, 1, true}), Change::None);
  EXPECT_FALSE(ZoomSubscriptionChurnPolicy::advancesGeneration(Change::None));

  // 720P -> 1080P because the source was cued to a bus: a real re-subscribe.
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifySubscribe({true, 1, 2, true}), Change::Resolution);
  EXPECT_TRUE(ZoomSubscriptionChurnPolicy::countsAsChurn(Change::Resolution));
  EXPECT_TRUE(ZoomSubscriptionChurnPolicy::advancesGeneration(Change::Resolution));

  // Subscribed again after having been dropped earlier.
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifySubscribe({false, -1, 1, true}), Change::Resubscribe);

  // The distinction that decides whether a black wall is our bug or a departure:
  // only a participant the shell's budget named (videoSubscriptionShortfall) is a
  // cap eviction; any other in-meeting drop is the operator un-routing a source.
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(true, true), Change::CapEviction);
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(true, false), Change::Unrouted);
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(false, true), Change::Departure);
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(false, false), Change::Departure);
  EXPECT_TRUE(ZoomSubscriptionChurnPolicy::countsAsChurn(Change::Unrouted));
  // A camera that went off is its own reason (R6), whatever the budget said, and a
  // departure still wins over everything.
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(true, false, true), Change::VideoOff);
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(true, true, true), Change::VideoOff);
  EXPECT_EQ(ZoomSubscriptionChurnPolicy::classifyRetire(false, false, true), Change::Departure);
  EXPECT_EQ(std::string(ZoomSubscriptionChurnPolicy::reason(Change::VideoOff)), "video-off");
  EXPECT_EQ(std::string(ZoomSubscriptionChurnPolicy::reason(Change::Unrouted)), "unrouted");
  EXPECT_EQ(std::string(ZoomSubscriptionChurnPolicy::reason(Change::CapEviction)), "cap-eviction");
  EXPECT_EQ(std::string(ZoomSubscriptionChurnPolicy::reason(Change::Departure)), "departure");
  EXPECT_EQ(std::string(ZoomSubscriptionChurnPolicy::reason(Change::Resolution)), "resolution-change");
}

// #535 slice 3b Task 5, the other half of the cold-start rule above: a clip
// CUED in Preview and then taken carries NO missing source, because there is
// no cold start left to be honest about. The cue and the live clip are one
// transport entry, so the Take is an in-place Resume on a decoder that is
// already holding a poster - and the judge is UNTOUCHED, which is the point:
// the cold-start decoder reads "no missing sources" here because the decoder
// was warmed by the cue. The missing-background test holds that same decoder's
// readiness gate closed to establish an absent frame independently of scheduling.
TEST(TakeRecord, ACuedClipTakenToProgramReadsNoMissingSources) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<DeliveringCompositor>();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<ColdStartMediaFrameSource>();
  MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();

  // Program: empty. Preview: the clip route, CUED.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      emptyScene("scene-a"), clipRouteScene("scene-b", "clip-1", "set-preview-scene")});
  // Bounded: pump the cue until its poster is actually on the bus. A fixed
  // sleep here would make the test's whole premise (a WARM decoder) a guess.
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip-1");
  })) << "the cued clip never reached a poster";

  // The Take.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      clipRouteScene("scene-b", "clip-1"), emptyScene("scene-a", "set-preview-scene")});
  core.renderDisplayTick();

  const auto snapshot = core.sessionState();
  const auto& records = snapshot.get("takeRecords")->get("records")->asArray();
  ASSERT_GE(records.size(), 2u);
  const auto& take = records[records.size() - 1];
  ASSERT_NE(take.get("missingSources"), nullptr);
  EXPECT_TRUE(take.get("missingSources")->asArray().empty())
      << "the taken clip was judged missing on its first program tick";
  EXPECT_FALSE(take.get("sourceMissing")->asBool(true));
}
