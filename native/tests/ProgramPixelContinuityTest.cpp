// Task 6 (persistent-sources slice 1): pixel continuity across a Take — a
// probe that cannot be fooled by counters. Earlier tasks made Preview and
// Program address the SAME media source id (`background:<asset>`), so a
// background already running on Preview is already running when Program
// takes it. This test proves it at the PIXEL level: it reads
// `ProgramFrame::preview` (the CPU thumbnail the stub compositor fills) and
// asserts every program frame from the FIRST tick after a Take carries the
// background's real luma — never one tick of the cold-start placeholder.
//
// Controller ruling (amends the task-6 brief): the brief's synchronous fake +
// program-only scenario would pass even with the old bug (it never exercises
// Preview). This test instead models the real async decoder
// (`core::MediaTransports`): no frame on a source id's FIRST poll, a flat
// dark frame on every later poll (dark, not mid-grey — see
// ColdStartGreyMediaFrameSource below for why). The background is cued on
// PREVIEW first (warming that decoder), then Taken onto Program — the exact
// shape of the live-show defect fixed by the `preview:` rename removal in
// `MediaCore::buildPreviewCompositorRenderPlan` (which #535 slice 3b removed
// for the clip cue too - see the second test).

#include "core/MediaCore.h"
#include "ColdCutClipFixture.h"
#include "MediaTestSupport.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <chrono>
#include <atomic>
#include <thread>
#include <vector>

namespace {

using corevideo::core::MediaCore;

// The default stub zoom module (RealZoomCaptureSource wrapping
// SyntheticZoomCaptureSource) always hands back two synthetic "no meeting
// joined" placeholder frames — a deliberate fallback slate so the UI stays
// renderable with no meeting. With no scene routes and no wall, MediaCore's
// `buildRenderPlanForScene` then paints one full-canvas layer per such frame
// OVER the media background (the "no routes -> show whatever frames
// arrived" legacy fallback), which would corrupt the very luma this test
// measures. This test is about the media-background decoder only, so the
// Zoom side stays silent.
// The default stub capture device (FakeCaptureDevice) ships one pre-connected
// device ("decklink-1") that polls a real test-pattern frame every tick, which
// the same legacy fallback above would also paint over the background. No
// enumerated devices here, so nothing is ever connected.
class NoCaptureDevice final : public corevideo::modules::ICaptureDevice {
 public:
  std::vector<corevideo::modules::CaptureDeviceInfo> enumerate() const override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> selectInput(const std::string&, const std::string&) override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> setAudioSyncOffset(const std::string&, int) override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> connect(const std::string&) override { return {}; }
};

// Emulates the real async decoder's cold start: the first time a given
// source id is polled it has no frame yet (still opening); every later poll
// delivers a flat DARK (0x10 BGRA) 64x36 frame on that source's own
// advancing frameId clock. Dark, not mid-grey: the cold-start placeholder
// this test guards against is now the bus-health slate (#535 slice 4a's
// kWarmingSlateRgba/kFailedSlateRgba, luma ~28-31 — the pink
// compositor::colorFromParticipantId tile before that always drew each
// channel independently in [72,199], a "medium" debug palette centred around
// ~135) — so a fill anywhere near that band risks landing inside a
// placeholder's range. 0x10 (16) sits far below either placeholder's range,
// so the two can never be confused regardless of which id/health produces
// the placeholder.
class ColdStartGreyMediaFrameSource final : public corevideo::modules::IMediaDecoder {
 public:
  std::vector<corevideo::modules::VideoFrame> pollMediaFrames(
      const corevideo::modules::MediaDecodeRequest& request, int64_t timestampMs) override {
    std::vector<corevideo::modules::VideoFrame> frames;
    if (request.assetId.empty()) return frames;
    const std::string sourceId = request.sourceId.empty() ? "media:" + request.assetId : request.sourceId;
    if (polled_.insert(sourceId).second) return frames;  // first poll: still opening, no frame yet
    corevideo::modules::VideoFrame frame;
    frame.participantId = sourceId;
      frame.width = frame.pixelWidth = frame.naturalWidth = 64;
      frame.height = frame.pixelHeight = frame.naturalHeight = 36;
      frame.pixelStride = 64 * 4;
      frame.timestampMs = timestampMs;
      frame.frameId = ++frameIds_[sourceId];
      // BGRA, 0x10 on every color channel, fully OPAQUE (alpha 0xff) — a real
      // decoded frame carries no meaningful alpha, and the preview blend is a
      // straight src-over (blendPixelBgra): a non-opaque source alpha blends
      // toward whatever the preview canvas already held, which would corrupt
      // the very luma this test measures.
      auto pixels = std::make_shared<std::vector<std::uint8_t>>(
          static_cast<std::size_t>(64) * static_cast<std::size_t>(36) * 4u, 0x10);
      for (std::size_t i = 3; i < pixels->size(); i += 4) (*pixels)[i] = 0xff;
    frame.pixels = std::move(pixels);
    frames.push_back(std::move(frame));
    return frames;
  }

 private:
  std::set<std::string> polled_;
  std::map<std::string, std::int64_t> frameIds_;
};

// Mean luma (BT.601-ish weights, matching the rest of this test suite) over
// `ProgramFrame::preview` — the 320x180 CPU BGRA thumbnail the stub
// compositor (`CpuNoopCompositor`) fills via `fillSyntheticProgramFramePreview`
// every tick. Returns -1 when the compositor left it empty (nothing to judge).
double meanLuma(const corevideo::modules::ProgramFrame& frame) {
  const auto& px = frame.preview.bgra;
  if (px.empty()) return -1.0;
  double sum = 0;
  std::size_t n = 0;
  for (std::size_t i = 0; i + 3 < px.size(); i += 4) {
    sum += 0.114 * px[i] + 0.587 * px[i + 1] + 0.299 * px[i + 2];
    ++n;
  }
  return n ? sum / n : -1.0;
}

corevideo::rpc::Json sceneWithBackground(const char* sceneId, const char* type) {
  return corevideo::rpc::Json::Object{
      {"type", type},
      {"sceneId", sceneId},
      {"background", corevideo::rpc::Json::Object{
          {"mediaAssetId", "bg"}, {"mediaAssetName", "bg"}, {"mediaAssetKind", "video"},
          {"mediaAssetPath", "C:\\media\\bg.mp4"}, {"playing", true}}},
      {"routes", corevideo::rpc::Json::Array{}}};
}

corevideo::rpc::Json sceneWithNoBackground(const char* sceneId, const char* type) {
  return corevideo::rpc::Json::Object{
      {"type", type}, {"sceneId", sceneId}, {"routes", corevideo::rpc::Json::Array{}}};
}


// T1.11 / #449. A cold-starting DECODER, built by the module set's decoder
// FACTORY and driven by the real core::MediaTransports — so this test exercises
// the owner's transport bookkeeping, not a stand-in for it. Every fresh decoder yields nothing on its first poll (still
// opening) and a flat dark 0x10 frame afterwards, the same 0x10 sentinel and the
// same reasoning as ColdStartGreyMediaFrameSource above.
class ColdStartClipDecoder final : public corevideo::modules::IMediaDecoder {
 public:
  std::vector<corevideo::modules::VideoFrame> pollMediaFrames(
      const corevideo::modules::MediaDecodeRequest& request, int64_t timestampMs) override {
    if (request.assetId.empty()) return {};
    if (!opened_) { opened_ = true; return {}; }  // first poll: the reader is still opening
    corevideo::modules::VideoFrame frame;
    frame.participantId = request.sourceId.empty() ? "media:" + request.assetId : request.sourceId;
    frame.width = frame.pixelWidth = frame.naturalWidth = 64;
    frame.height = frame.pixelHeight = frame.naturalHeight = 36;
    frame.pixelStride = 64 * 4;
    frame.timestampMs = timestampMs;
    frame.frameId = ++frameId_;
    auto pixels = std::make_shared<std::vector<std::uint8_t>>(
        static_cast<std::size_t>(64) * static_cast<std::size_t>(36) * 4u, 0x10);
    for (std::size_t i = 3; i < pixels->size(); i += 4) (*pixels)[i] = 0xff;
    frame.pixels = std::move(pixels);
    return {frame};
  }

 private:
  bool opened_ = false;
  std::int64_t frameId_ = 0;
};

class GatedColdClipDecoder final : public corevideo::modules::IMediaDecoder {
 public:
  explicit GatedColdClipDecoder(std::shared_ptr<std::atomic_bool> release)
      : release_(std::move(release)) {}
  std::vector<corevideo::modules::VideoFrame> pollMediaFrames(
      const corevideo::modules::MediaDecodeRequest& request, int64_t timestampMs) override {
    if (!release_->load() || request.assetId.empty()) return {};
    corevideo::modules::VideoFrame frame;
    frame.participantId = request.sourceId.empty() ? "media:" + request.assetId : request.sourceId;
    frame.width = frame.pixelWidth = frame.naturalWidth = 64;
    frame.height = frame.pixelHeight = frame.naturalHeight = 36;
    frame.pixelStride = 64 * 4;
    frame.timestampMs = timestampMs;
    frame.frameId = ++frameId_;
    auto pixels = std::make_shared<std::vector<std::uint8_t>>(64u * 36u * 4u, 0x10);
    for (std::size_t i = 3; i < pixels->size(); i += 4) (*pixels)[i] = 0xff;
    frame.pixels = std::move(pixels);
    return {frame};
  }
 private:
  std::shared_ptr<std::atomic_bool> release_;
  int64_t frameId_ = 0;
};

// A scene whose only layer is a clip ROUTE. Since #535 slice 3b the wire
// carries NO playback key and NO play flag for the transport decision: which
// BUS the route is on is the whole of it (Cued on Preview, Live on Program),
// so a cue and its take are the same route on two different scenes.
corevideo::rpc::Json sceneWithClipRoute(const char* sceneId, const char* type) {
  return corevideo::rpc::Json::Object{
      {"type", type},
      {"sceneId", sceneId},
      {"routes", corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
          {"routeId", "route-1"},
          {"mode", "fixed"},
          {"mediaAssetId", "clip"},
          {"mediaAssetName", "clip"},
          {"mediaAssetKind", "video"},
          {"mediaAssetPath", "C:\\media\\clip.mp4"},
          {"rect", corevideo::rpc::Json::Object{{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}}}}}}};
}

}  // namespace

TEST(ProgramPixelContinuity, ASharedBackgroundDoesNotFlickerAcrossATake) {
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<ColdStartGreyMediaFrameSource>();

  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();

  // Program: scene-a, no background, empty routes.
  // Preview: scene-b, background "bg" (video, playing).
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      sceneWithNoBackground("scene-a", "load-scene-graph"),
      sceneWithBackground("scene-b", "set-preview-scene")});
  // The decoder runs on its own worker thread (#535 slice 3b), so pump until
  // the cued background is actually producing before taking it.
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg");
  }));
  for (int i = 0; i < 10; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  // Take: Program becomes scene-b (same background); Preview becomes scene-a.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      sceneWithBackground("scene-b", "load-scene-graph"),
      sceneWithNoBackground("scene-a", "set-preview-scene")});

  // Expected luma is computed from the fill itself (0x10 on every channel ->
  // weights sum to 1.0 -> luma 16), not from a pre-take sample — the whole
  // point is that the take must not restart the decoder.
  constexpr double kExpectedGreyLuma = 0.114 * 0x10 + 0.587 * 0x10 + 0.299 * 0x10;
  // The fill is deliberately dark (see ColdStartGreyMediaFrameSource above) so
  // its luma (~16) sits far outside either placeholder's range: the bus-health
  // slates (#535 slice 4a, luma ~28-31) and the older colorFromParticipantId
  // pink tile (each channel in [72,199], luma centred ~135) — a designed
  // margin, not a property of one hash output or health value. 2.0 is
  // comfortable here.
  constexpr double kLumaTolerance = 2.0;

  for (int tick = 0; tick < 10; ++tick) {
    core.renderDisplayTick();
    const double luma = meanLuma(core.lastProgramFrameForTest());
    ASSERT_GT(luma, 0.0) << "tick " << tick << " after the take: preview was empty";
    EXPECT_NEAR(luma, kExpectedGreyLuma, kLumaTolerance) << "tick " << tick << " after the take";
  }
}


// T1.11 / #449: a clip cued in Preview and then TAKEN must never show the
// cold-start placeholder on Program. It used to change identity twice on
// go-live (the `preview:` namespace collapsed AND the go-live generation
// advanced), which is why it needed a decoder HAND-OVER. #535 slice 3b removed
// both: the cue and the live clip are ONE transport entry, and the Take is an
// in-place Resume on the decoder that was already warm. Same 0x10 sentinel and
// the same designed luma margin as the background test.
TEST(ProgramPixelContinuity, ACuedClipTakenToProgramNeverShowsThePlaceholder) {
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<ColdStartClipDecoder>();

  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();

  // Program: scene-a, nothing. Preview: scene-b, the clip CUED (paused, gen 1).
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      sceneWithNoBackground("scene-a", "load-scene-graph"),
      sceneWithClipRoute("scene-b", "set-preview-scene")});
  // Let the cue decoder open and settle on its poster. The owner's workers are
  // asynchronous, so this is a bounded wait on real work, not a fixed sleep.
  const auto warmed = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < warmed) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  // The Take: Program becomes scene-b, carrying the same clip route.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      sceneWithClipRoute("scene-b", "load-scene-graph"),
      sceneWithNoBackground("scene-a", "set-preview-scene")});

  constexpr double kExpectedGreyLuma = 0.114 * 0x10 + 0.587 * 0x10 + 0.299 * 0x10;
  constexpr double kLumaTolerance = 2.0;
  for (int tick = 0; tick < 10; ++tick) {
    core.renderDisplayTick();
    const double luma = meanLuma(core.lastProgramFrameForTest());
    ASSERT_GT(luma, 0.0) << "tick " << tick << " after the take: preview was empty";
    EXPECT_NEAR(luma, kExpectedGreyLuma, kLumaTolerance)
        << "tick " << tick << " after the take: the clip cold-started on Program";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

TEST(ProgramPixelContinuity, NeverCuedClipHoldsOutgoingProgramUntilItsFirstPicture) {
  auto release = std::make_shared<std::atomic_bool>(false);
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = [release] {
    return std::make_unique<GatedColdClipDecoder>(release);
  };
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();
  (void)core.applyCommand(sceneWithNoBackground("outgoing", "load-scene-graph"));
  core.renderDisplayTick();
  const auto before = core.lastProgramFrameForTest();

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "cold-clip"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithClipRoute("incoming", "load-scene-graph"),
      sceneWithNoBackground("outgoing", "set-preview-scene")});
  for (int tick = 0; tick < 3; ++tick) {
    core.renderDisplayTick();
    const auto held = core.lastProgramFrameForTest();
    EXPECT_EQ(held.renderPlanId, before.renderPlanId)
        << "cold Take painted an incoming warming slate before the decoder's first picture";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  release->store(true);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool cutReachedProgram = false;
  while (std::chrono::steady_clock::now() < deadline) {
    core.renderDisplayTick();
    const auto frame = core.lastProgramFrameForTest();
    if (frame.renderPlanId != before.renderPlanId) {
      EXPECT_NEAR(meanLuma(frame), 16.0, 2.0)
          << "the first incoming Program frame must be decoded clip pixels";
      cutReachedProgram = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cutReachedProgram) << "cold decoder never released the deferred cut";
}

// Neither the picture nor the sound of this clip ever arrives (a real decoder
// whose readers stay Pending): the cut still happens at the 750 ms cap, and
// the cap names the source and both halves it was still waiting for.
TEST(ProgramPixelContinuity, FailedColdClipCannotHoldOutgoingProgramForever) {
  auto gate = std::make_shared<corevideo::testing::ColdClipGate>();
  gate->videoPending = true;
  gate->audioPending = true;
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::coldClipDecoderFactory(gate);
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();
  (void)core.applyCommand(sceneWithNoBackground("outgoing", "load-scene-graph"));
  core.renderDisplayTick();
  const auto beforeId = core.lastProgramFrameForTest().renderPlanId;
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "failed-clip"},
          {"revision", 2}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithClipRoute("incoming", "load-scene-graph")});
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, beforeId);
  EXPECT_EQ(core.sessionState().get("takeTransition")->getString("status"), "warming");

  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  // The cap's tick Resumes the clip and still shows the outgoing shot; the next
  // tick cuts (the two-tick release, #1416 Finding A).
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, beforeId) << "the cap cut on its own tick";
  core.renderDisplayTick();
  EXPECT_NE(core.lastProgramFrameForTest().renderPlanId, beforeId)
      << "an asset that never decodes must not pin the prior Program forever";
  EXPECT_EQ(core.sessionState().get("takeTransition")->getString("status"), "completed");
  // The cap's diagnostic: one line per source not ready, naming what it lacked.
  EXPECT_EQ(core.coldHoldCapLinesForTest(),
            (std::vector<std::string>{"[take-cold-hold] cap source=media:clip waiting=picture+audio\n"}));
}

TEST(ProgramPixelContinuity, SecondTakeDuringWarmupStartsFromTheSceneStillOnAir) {
  auto release = std::make_shared<std::atomic_bool>(false);
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = [release] {
    return std::make_unique<GatedColdClipDecoder>(release);
  };
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();
  (void)core.applyCommand(sceneWithNoBackground("outgoing", "load-scene-graph"));
  core.renderDisplayTick();
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "first"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithClipRoute("cold", "load-scene-graph")});
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, "outgoing:0:0");

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "second"},
          {"revision", 2}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithNoBackground("second", "load-scene-graph")});
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, "second:0:0");
  const auto state = core.sessionState();
  const auto* records = state.get("takeRecords")->get("records");
  ASSERT_NE(records, nullptr);
  ASSERT_FALSE(records->asArray().empty());
  EXPECT_EQ(records->asArray().back().getString("fromSceneId"), "outgoing");
}

// ---------------------------------------------------------------------------
// Lossless cold cut (owner ruling 2026-12-11): "Hold the previous shot until
// the clip is ready ... and the clip's sound always starts at its beginning."
// A cold cut holds Program until the clip's first picture AND its first audio
// window are ready. These drive a REAL MediaClipDecoder (ColdCutClipFixture.h)
// whose picture and sound readers can each be held Pending.
// ---------------------------------------------------------------------------
namespace {
// The cold hold's 750 ms cap is a wall-clock rule (MediaCore::renderSyntheticTick).
// These tests judge release on READINESS, while the fixture's decoder threads open
// on a box that may be loaded: their own waits (up to 500 ms for the first picture,
// then up to 500 ms for the first audio) could outlast the cap, which then cut
// mid-test and read as a readiness failure (#1628). So the rig pins the hold's
// clock: only advanceColdHold() moves it, and
// the cap test advances it past the cap instead of sleeping. Wall-clock waits below
// are liveness limits for the fixture, never a race against the cap.
constexpr int kColdFixtureLivenessMs = 5000;
constexpr int64_t kColdHoldCapNs = 750'000'000;  // MediaCore's kMaxColdMediaHoldNs
struct ColdCutRig {
  std::shared_ptr<corevideo::testing::ColdClipGate> gate = std::make_shared<corevideo::testing::ColdClipGate>();
  std::shared_ptr<std::atomic<int64_t>> coldHoldNs = std::make_shared<std::atomic<int64_t>>(1'000'000'000);
  std::unique_ptr<MediaCore> core;
  std::string beforeId;
  void advanceColdHold(int64_t ns) { coldHoldNs->fetch_add(ns); }
};

std::unique_ptr<ColdCutRig> coldCutRig(bool audioPending, bool videoPending = false, bool noAudioTrack = false) {
  auto rig = std::make_unique<ColdCutRig>();
  rig->gate->audioPending = audioPending;
  rig->gate->videoPending = videoPending;
  rig->gate->noAudioTrack = noAudioTrack;
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::coldClipDecoderFactory(rig->gate);
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  rig->core = std::make_unique<MediaCore>(std::move(modules));
  rig->core->setColdHoldClockForTest([clock = rig->coldHoldNs] { return clock->load(); });
  rig->core->useZoomSourcesForTest({});
  rig->core->enableAudioOutputWorker();
  (void)rig->core->applyCommand(sceneWithNoBackground("outgoing", "load-scene-graph"));
  rig->core->renderDisplayTick();
  rig->beforeId = rig->core->lastProgramFrameForTest().renderPlanId;
  return rig;
}

// The production render loop's pacing, for a test that judges WHICH clip frame a
// cut lands on. The cold hold releases over two ticks (#1416 Finding A): the
// first Resumes the clip's clock, the next cuts. In production the cut tick is one
// output frame (1/60 s) of media time after the release tick, so a 30 fps clip
// still shows frame 0. A test that ticks with renderDisplayTick() samples media at
// the wall clock instead, so the frame at the cut depended on how long a tick and
// a sleep took: a slow macOS runner spent 40+ ms between the two ticks and the
// clip's frame 1 was already due (native-stub-macos, PR #1454). Here every tick
// is one production slot, run no earlier than its slot's instant: the media due on
// Program follows the tick count, never the runner's speed.
class PacedRenderTicks {
 public:
  explicit PacedRenderTicks(MediaCore& core)
      : core_(core), anchorNs_(std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::steady_clock::now().time_since_epoch()).count()) {}
  void tick() {
    // The presentation instant MediaCore::renderDisplayTick derives from (slot, anchor).
    const int64_t slotNs = anchorNs_ + (slot_ / 60) * 1'000'000'000 + ((slot_ % 60) * 1'000'000'000 + 59) / 60;
    std::this_thread::sleep_until(std::chrono::steady_clock::time_point(
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(slotNs))));
    core_.renderDisplayTick(slot_++, anchorNs_);
  }

 private:
  MediaCore& core_;
  int64_t anchorNs_;
  int64_t slot_ = 1;  // the render loop's slots are 1-based
};

std::optional<corevideo::core::MediaTransports::Status> transportRow(MediaCore& core, const std::string& sourceId) {
  auto* transports = core.mediaTransportsForTest();
  if (transports == nullptr) return std::nullopt;
  for (auto& row : transports->snapshot()) {
    if (row.sourceId == sourceId) return row;
  }
  return std::nullopt;
}

void takeColdClip(MediaCore& core, const char* operationId, int revision = 1) {
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", operationId},
          {"revision", revision}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithClipRoute("incoming", "load-scene-graph"),
      sceneWithNoBackground("outgoing", "set-preview-scene")});
}
}  // namespace

TEST(ProgramPixelContinuity, NeverCuedClipHoldsOutgoingProgramUntilItsFirstAudioIsReady) {
  auto rig = coldCutRig(/*audioPending=*/true);
  auto& core = *rig->core;
  takeColdClip(core, "cold-audio");
  // The picture is ready: the clip's poster is on the bus.
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip");
  }, kColdFixtureLivenessMs)) << "fixture: the clip's first picture never arrived";
  for (int tick = 0; tick < 10; ++tick) {
    core.renderDisplayTick();
    ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId)
        << "tick " << tick << ": the cut landed on the picture while the clip's first audio was not ready";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  rig->gate->audioPending = false;
  auto* transports = core.mediaTransportsForTest();
  ASSERT_NE(transports, nullptr);
  // The release is two ticks (#1416 Finding A): the tick that finds the first audio
  // ready Resumes the clip and still shows the outgoing shot; the NEXT tick cuts.
  // Judge both on the product's own state after each tick. (A readiness sample the
  // test took BEFORE a tick could miss the decoder thread turning ready during the
  // previous tick's own check, so that tick had already released: on a loaded box
  // the test then saw the cut on "its own release tick", #1628.)
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kColdFixtureLivenessMs);
  bool released = false, cut = false;
  while (std::chrono::steady_clock::now() < deadline) {
    core.renderDisplayTick();
    const auto& frame = core.lastProgramFrameForTest();
    if (frame.renderPlanId != rig->beforeId) {
      ASSERT_TRUE(released) << "the cut landed without a release tick that Resumed the clip first";
      ASSERT_TRUE(transports->firstAudioReady("media:clip")) << "the cut landed before the clip's first audio was ready";
      EXPECT_NEAR(meanLuma(frame), 16.0, 2.0) << "the first incoming Program frame must be decoded clip pixels";
      cut = true;
      break;
    }
    ASSERT_FALSE(released) << "the first audio was ready but the cut did not land on the tick after the release";
    const auto row = transportRow(core, "media:clip");
    if (row && row->state == corevideo::core::MediaTransportState::Live) {
      ASSERT_TRUE(transports->firstAudioReady("media:clip")) << "the hold released before the clip's first audio was ready";
      released = true;
      continue;  // the cut is due on the very next tick
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cut) << "the clip's first audio never became ready";
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap, not by readiness";
}

TEST(ProgramPixelContinuity, AColdClipWithoutAudioCutsOnItsFirstPicture) {
  auto rig = coldCutRig(/*audioPending=*/false, /*videoPending=*/true, /*noAudioTrack=*/true);
  auto& core = *rig->core;
  takeColdClip(core, "cold-silent");
  for (int tick = 0; tick < 3; ++tick) {
    core.renderDisplayTick();
    ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "cut before the first picture";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  rig->gate->videoPending = false;
  const auto released = std::chrono::steady_clock::now();
  bool cut = false;
  while (std::chrono::steady_clock::now() - released < std::chrono::milliseconds(300)) {
    core.renderDisplayTick();
    if (core.lastProgramFrameForTest().renderPlanId != rig->beforeId) { cut = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cut) << "a clip with no audio track waited for sound it does not have";
  EXPECT_NEAR(meanLuma(core.lastProgramFrameForTest()), 16.0, 2.0);
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap, not by its picture";
}

// A clip cued in Preview is primed (picture and sound) before the Take, so the
// hold adds nothing: the cut renders on the first tick after the Take.
TEST(ProgramPixelContinuity, ACuedClipTakenToProgramCutsOnTheNextTick) {
  auto rig = coldCutRig(/*audioPending=*/false);
  auto& core = *rig->core;
  (void)core.applyCommand(sceneWithClipRoute("incoming", "set-preview-scene"));
  auto* transports = core.mediaTransportsForTest();
  ASSERT_NE(transports, nullptr);
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [transports](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip") && transports->firstAudioReady("media:clip");
  })) << "the cued clip never primed";
  const auto before = core.lastProgramFrameForTest().renderPlanId;
  takeColdClip(core, "cued");
  core.renderDisplayTick();
  EXPECT_NE(core.lastProgramFrameForTest().renderPlanId, before) << "a cued clip's cut was delayed";
  EXPECT_NEAR(meanLuma(core.lastProgramFrameForTest()), 16.0, 2.0);
}

// Lossless cold cut Task 7 (round 2): a source already ready at the press (picture and first audio)
// is not armed at all, so a Take to a cued clip reports no hold in its own reply: the shell never shows
// "Taking..." for a warm Take, and Program cuts on the next tick.
TEST(ProgramPixelContinuity, ACuedClipTakeArmsNoHoldAndItsOwnReplySaysSo) {
  auto rig = coldCutRig(/*audioPending=*/false);
  auto& core = *rig->core;
  (void)core.applyCommand(sceneWithClipRoute("incoming", "set-preview-scene"));
  auto* transports = core.mediaTransportsForTest();
  ASSERT_NE(transports, nullptr);
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [transports](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip") && transports->firstAudioReady("media:clip") &&
           transports->firstPictureReady("media:clip");
  })) << "the cued clip never primed";
  const auto reply = core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "warm"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithClipRoute("incoming", "load-scene-graph"),
      sceneWithNoBackground("outgoing", "set-preview-scene")});
  const auto* take = reply.get("takeTransition");
  ASSERT_NE(take, nullptr);
  EXPECT_NE(take->getString("status"), "warming") << "a warm Take armed a hold";
  EXPECT_TRUE(take->get("coldSourceIds")->asArray().empty()) << "a warm Take lists cold sources";
  const auto before = core.lastProgramFrameForTest().renderPlanId;
  core.renderDisplayTick();
  EXPECT_NE(core.lastProgramFrameForTest().renderPlanId, before) << "the warm cut did not land on the next tick";
  EXPECT_NEAR(meanLuma(core.lastProgramFrameForTest()), 16.0, 2.0);
}

// A scene with a warm cued clip and a cold background arms only the background.
TEST(ProgramPixelContinuity, AWarmClipWithAColdBackgroundArmsOnlyTheBackground) {
  auto rig = coldCutRig(/*audioPending=*/false);
  auto& core = *rig->core;
  (void)core.applyCommand(sceneWithClipRoute("cue", "set-preview-scene"));
  auto* transports = core.mediaTransportsForTest();
  ASSERT_NE(transports, nullptr);
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [transports](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip") && transports->firstAudioReady("media:clip") &&
           transports->firstPictureReady("media:clip");
  })) << "the cued clip never primed";
  auto incomingObject = sceneWithClipRoute("incoming", "load-scene-graph").asObject();
  incomingObject["background"] = corevideo::rpc::Json::Object{
      {"mediaAssetId", "bg"}, {"mediaAssetName", "bg"}, {"mediaAssetKind", "video"},
      {"mediaAssetPath", "C:\\media\\bg.mp4"}, {"playing", true}};
  const corevideo::rpc::Json incoming{incomingObject};
  const auto reply = core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "warm-clip-cold-bg"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      incoming, sceneWithNoBackground("outgoing", "set-preview-scene")});
  const auto* take = reply.get("takeTransition");
  ASSERT_NE(take, nullptr);
  EXPECT_EQ(take->getString("status"), "warming");
  std::vector<std::string> cold;
  for (const auto& id : take->get("coldSourceIds")->asArray()) cold.push_back(id.asString());
  EXPECT_EQ(cold, std::vector<std::string>{"background:bg"}) << "the warm clip was armed";
}

// Task 7 (round 3): readiness is judged AFTER the Take's desired rows are applied. The clip was cued
// and primed at one path, then relinked: the Take's row carries a new path, so its transport Reopens
// (a new decoder, the old picture and primed audio discarded). Judged at the press, the old entry
// looked ready and the cut landed on the warming slate with its audio head lost. It must hold.
TEST(ProgramPixelContinuity, ARelinkedCuedClipStillHoldsUntilItsNewDecoderIsReady) {
  auto rig = coldCutRig(/*audioPending=*/false);
  auto& core = *rig->core;
  (void)core.applyCommand(sceneWithClipRoute("cue", "set-preview-scene"));
  auto* transports = core.mediaTransportsForTest();
  ASSERT_NE(transports, nullptr);
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [transports](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip") && transports->firstAudioReady("media:clip") &&
           transports->firstPictureReady("media:clip");
  })) << "the cued clip never primed";
  rig->gate->audioPending = true;  // the relinked file's sound is not ready yet
  auto relinked = sceneWithClipRoute("incoming", "load-scene-graph").asObject();
  auto routes = relinked["routes"].asArray();
  auto route = routes.front().asObject();
  route["mediaAssetPath"] = "C:\\media\\clip-relinked.mp4";
  routes.front() = corevideo::rpc::Json{route};
  relinked["routes"] = corevideo::rpc::Json{routes};
  const auto reply = core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "relinked"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      corevideo::rpc::Json{relinked}, sceneWithNoBackground("outgoing", "set-preview-scene")});
  const auto* take = reply.get("takeTransition");
  ASSERT_NE(take, nullptr);
  EXPECT_EQ(take->getString("status"), "warming") << "a relinked clip was judged ready by its old decoder";
  std::vector<std::string> cold;
  for (const auto& id : take->get("coldSourceIds")->asArray()) cold.push_back(id.asString());
  EXPECT_EQ(cold, std::vector<std::string>{"media:clip"});
  for (int i = 0; i < 10; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId)
        << "held tick " << i << ": the relinked clip cut before its sound was ready (warming slate / lost head)";
  }
  rig->gate->audioPending = false;
  const auto start = std::chrono::steady_clock::now();
  bool cut = false;
  while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(700)) {
    core.renderDisplayTick();
    if (core.lastProgramFrameForTest().renderPlanId != rig->beforeId) { cut = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(cut) << "the hold never released";
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap, not by readiness";
  EXPECT_NEAR(meanLuma(core.lastProgramFrameForTest()), 16.0, 2.0) << "the cut showed no clip picture";
}

TEST(ProgramPixelContinuity, SecondTakeDuringAnAudioWarmupStartsFromTheSceneStillOnAir) {
  auto rig = coldCutRig(/*audioPending=*/true);
  auto& core = *rig->core;
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "first"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithClipRoute("cold", "load-scene-graph")});
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip");
  }, kColdFixtureLivenessMs)) << "fixture: the clip's first picture never arrived";
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, "outgoing:0:0")
      << "the picture alone released a cut whose sound was not ready";

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "second"},
          {"revision", 2}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithNoBackground("second", "load-scene-graph")});
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, "second:0:0");
  const auto state = core.sessionState();
  const auto* records = state.get("takeRecords")->get("records");
  ASSERT_NE(records, nullptr);
  ASSERT_FALSE(records->asArray().empty());
  EXPECT_EQ(records->asArray().back().getString("fromSceneId"), "outgoing");
}

// A scene background is silent on every decoder (pollMediaAudioFrames emits
// nothing for media-background), so its cold cut waits for its picture only;
// waiting for sound it can never have would hold every new background to the cap.
TEST(ProgramPixelContinuity, AColdBackgroundCutsOnItsFirstPictureWithoutWaitingForSound) {
  auto rig = coldCutRig(/*audioPending=*/true);
  auto& core = *rig->core;
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "cold-bg"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithBackground("incoming", "load-scene-graph")});
  const auto start = std::chrono::steady_clock::now();
  bool cut = false;
  while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1500)) {
    core.renderDisplayTick();
    if (core.lastProgramFrameForTest().renderPlanId != rig->beforeId) { cut = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cut);
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "a silent background held the cut to the cap";
  EXPECT_NEAR(meanLuma(core.lastProgramFrameForTest()), 16.0, 2.0);
}

// Task 4 of the lossless cold cut: a LOOP (a looping clip, or a scene
// background) that is only on the incoming scene of a held cold Take opens
// Cued, not Live, so it neither rolls nor is heard before the cut and starts
// from its beginning at the cut (MediaTransportDesired::holdCued).
namespace {
corevideo::rpc::Json sceneWithLoopingClipRoute(const char* sceneId, const char* type) {
  auto scene = sceneWithClipRoute(sceneId, type);
  auto routes = scene.get("routes")->asArray();
  auto route = routes.front().asObject();
  route["mediaAssetLoop"] = true;
  routes.front() = corevideo::rpc::Json(route);
  auto object = scene.asObject();
  object["routes"] = corevideo::rpc::Json(routes);
  return corevideo::rpc::Json(object);
}

}  // namespace

TEST(ProgramPixelContinuity, AColdLoopingClipIsSilentDuringTheHoldAndStartsFromItsBeginningAtTheCut) {
  // The picture is held Pending, so the cut waits; the sound is free to flow.
  auto rig = coldCutRig(/*audioPending=*/false, /*videoPending=*/true);
  auto& core = *rig->core;
  corevideo::testing::ColdCutAudioPacer pacer(core, "media:clip");
  const auto pumpFor = [&](std::chrono::milliseconds span, const std::function<bool()>& done) {
    const auto until = std::chrono::steady_clock::now() + span;
    while (std::chrono::steady_clock::now() < until && !done()) {
      pacer.pump();
      core.renderDisplayTick();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  };
  pumpFor(std::chrono::milliseconds(60), [] { return false; });  // the pacer is running before the cut

  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "cold-loop"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      sceneWithLoopingClipRoute("incoming", "load-scene-graph"),
      sceneWithNoBackground("outgoing", "set-preview-scene")});
  const auto holdUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
  while (std::chrono::steady_clock::now() < holdUntil) {
    pacer.pump();
    core.renderDisplayTick();
    ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "fixture: the cut landed during the hold";
    ASSERT_LT(pacer.firstHeardMs(), 0)
        << "the incoming loop was heard (media ms " << pacer.firstHeardMs() << ") before the cut";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const auto held = transportRow(core, "media:clip");
  ASSERT_TRUE(held.has_value());
  EXPECT_EQ(held->state, corevideo::core::MediaTransportState::Cued) << "the incoming loop rolled during the hold";

  rig->gate->videoPending = false;
  bool cut = false;
  pumpFor(std::chrono::milliseconds(1000), [&] {
    cut = core.lastProgramFrameForTest().renderPlanId != rig->beforeId;
    return cut;
  });
  ASSERT_TRUE(cut) << "the loop's first picture never released the cut";
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap, not by readiness";
  pumpFor(std::chrono::milliseconds(3000), [&] { return pacer.firstHeardMs() >= 0; });
  std::fprintf(stderr, "[cold-loop-sound] first media ms heard %d\n", pacer.firstHeardMs());
  ASSERT_GE(pacer.firstHeardMs(), 0) << "the loop was never heard";
  EXPECT_EQ(pacer.firstHeardMs(), 0) << "the cold looping clip did not start from its beginning at the cut";
}

TEST(ProgramPixelContinuity, AColdBackgroundShowsItsFirstFrameAtTheCut) {
  // The incoming scene also carries an ordinary clip whose first audio is held
  // Pending: that keeps the cut waiting while the background's picture is free.
  auto rig = coldCutRig(/*audioPending=*/true);
  auto& core = *rig->core;
  auto incoming = sceneWithClipRoute("incoming", "load-scene-graph").asObject();
  incoming["background"] = *sceneWithBackground("incoming", "load-scene-graph").get("background");
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", "cold-bg-first-frame"},
          {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}},
      corevideo::rpc::Json(incoming),
      sceneWithNoBackground("outgoing", "set-preview-scene")});
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg");
  }, kColdFixtureLivenessMs)) << "fixture: the background's first picture never arrived";
  const auto holdUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
  while (std::chrono::steady_clock::now() < holdUntil) {
    core.renderDisplayTick();
    ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "fixture: the cut landed during the hold";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const auto held = transportRow(core, "background:bg");
  ASSERT_TRUE(held.has_value());
  EXPECT_EQ(held->state, corevideo::core::MediaTransportState::Cued) << "the incoming background rolled during the hold";
  EXPECT_EQ(corevideo::testing::busFramesIngested(core, "background:bg"), 1)
      << "the incoming background advanced past its first frame during the hold";

  rig->gate->audioPending = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
  bool cut = false;
  PacedRenderTicks paced(core);  // the release tick and the cut tick one output frame apart
  while (std::chrono::steady_clock::now() < deadline) {
    paced.tick();
    if (core.lastProgramFrameForTest().renderPlanId != rig->beforeId) { cut = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(cut) << "the clip's first audio never released the cut";
  EXPECT_EQ(corevideo::testing::busFramesIngested(core, "background:bg"), 1)
      << "the cut did not land on the background's first frame";
  EXPECT_NEAR(meanLuma(core.lastProgramFrameForTest()), 16.0, 2.0);
  // ...and from there it rolls, as a loop on Program does.
  EXPECT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busFramesIngested(c, "background:bg") > 2;
  })) << "the background never rolled after the cut";
}

// ---------------------------------------------------------------------------
// C03: pixel proof that a share layer draws the SHARE, not the sharer's camera,
// and that Program keeps the share's pixels after the share ends.
//
// These run on the platform's REAL GPU compositor (D3D11 on Windows, Metal on
// macOS), not the stub CpuNoopCompositor the tests above use: the CPU preview
// path does not blit I420, and every Zoom frame is I420, so a stub-compositor
// version of these tests could not see a share at all. A build with neither
// GPU compositor (the stub configuration) logs a skip and returns.
// ---------------------------------------------------------------------------
#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomEngineClient.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>

namespace {
std::unique_ptr<corevideo::modules::ICompositor> createSharePixelCompositor() {
#if COREVIDEO_WITH_D3D11
  return corevideo::modules::createD3D11Compositor();
#elif COREVIDEO_WITH_METAL
  return corevideo::modules::createMetalCompositor();
#else
  return nullptr;
#endif
}

void setSharePixelEnginePath(const char* value) {
#if defined(_WIN32)
  _putenv_s("COREVIDEO_ZOOM_ENGINE_PATH", value ? value : "");
#else
  if (value) setenv("COREVIDEO_ZOOM_ENGINE_PATH", value, 1); else unsetenv("COREVIDEO_ZOOM_ENGINE_PATH");
#endif
}

double lumaAt(const corevideo::modules::ProgramFrame& frame, double fx, double fy) {
  const auto& preview = frame.preview;
  if (preview.bgra.empty() || preview.width <= 0 || preview.height <= 0) return -1.0;
  const int x = std::min(preview.width - 1, std::max(0, static_cast<int>(fx * preview.width)));
  const int y = std::min(preview.height - 1, std::max(0, static_cast<int>(fy * preview.height)));
  const std::size_t offset = (static_cast<std::size_t>(y) * preview.width + x) * 4u;
  return 0.114 * preview.bgra[offset] + 0.587 * preview.bgra[offset + 1] + 0.299 * preview.bgra[offset + 2];
}

// Camera 42 is solid Y 0x30 and share 42 solid Y 0xD0 (neutral chroma, full
// range, so luma == Y). Both sit outside the bus-health slate band (luma
// ~28-31: 0x30 = 48 is 17 above it, beyond the 6 tolerance) and far apart, so
// a camera drawn in the share layer, a slate, or a blank layer all fail.
struct SharePixelHarness {
  std::unique_ptr<MediaCore> core;
  corevideo::modules::ZoomEngineRuntime* runtime = nullptr;
  bool available = false;
  bool sharerReported = false;
  SharePixelHarness() {
    auto compositor = createSharePixelCompositor();
    if (!compositor) {
      std::fprintf(stderr, "[share-pixel-test] no GPU compositor in this build; skipped\n");
      return;
    }
    setSharePixelEnginePath("C:/fake/corevideo-zoom-engine.exe");
    auto modules = corevideo::modules::createStubModules();
    modules.compositor = std::move(compositor);
    modules.captureDevice = std::make_unique<NoCaptureDevice>();
    core = std::make_unique<MediaCore>(std::move(modules));
    setSharePixelEnginePath(nullptr);
    runtime = core->zoomEngineRuntimeForTest();
    available = runtime && runtime->configured();
  }
  void publish(const char* uuid, std::int64_t frameId, std::uint8_t y) {
    if (std::string(uuid).rfind("screen-share-", 0) == 0 && !sharerReported) {
      // The engine's share state (roster is_sharing_screen) says 42 is sharing.
      const auto event = corevideo::modules::parseZoomEngineEvent(
          R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[)"
          R"({"id":42,"name":"Jordan","has_video":true,"is_sharing_screen":true}]})");
      ASSERT_TRUE(event.has_value());
      runtime->applyEngineEventForTest(*event);
      sharerReported = true;
    }
    constexpr int kW = 64, kH = 36;
    auto planes = std::make_shared<std::vector<std::uint8_t>>(kW * kH * 3 / 2, 128);
    std::fill(planes->begin(), planes->begin() + kW * kH, y);
    runtime->publishDecodedVideoFrameForTest(uuid, "42", frameId, std::move(planes), kW, kH,
        std::chrono::steady_clock::now() - std::chrono::milliseconds(200));
  }
  void loadScene() {
    const auto command = corevideo::rpc::Json::parse(
        R"({"type":"load-scene-graph","sceneId":"pgm","routes":[)"
        R"({"routeId":"cam","mode":"fixed","participantId":"42","fitMode":"fill","rect":{"x":0,"y":0,"width":0.5,"height":1}},)"
        R"({"routeId":"slides","mode":"screen-share","fitMode":"fill","rect":{"x":0.5,"y":0,"width":0.5,"height":1}}]})");
    ASSERT_TRUE(command.has_value());
    (void)core->applyCommands(corevideo::rpc::Json::Array{*command});
  }
  const corevideo::modules::ProgramFrame& tick(int count) {
    for (int i = 0; i < count; ++i) {
      core->renderDisplayTick();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // The GPU compositors read the program back (the 320x180 preview) only on
    // a FULL tick; a display tick never waits on the GPU. One full tick here.
    (void)core->applyCommands(corevideo::rpc::Json::Array{});
    return core->lastProgramFrameForTest();
  }
};
}  // namespace

TEST(ProgramPixelContinuity, AShareLayerShowsTheSharesPixelsNotTheSharersCamera) {
  SharePixelHarness h;
  if (!h.core) return;
  ASSERT_TRUE(h.available);
  h.loadScene();
  h.publish("participant-video-42-camera", 1, 0x30);
  h.publish("screen-share-42-share", 1, 0xD0);
  const auto& program = h.tick(20);
  ASSERT_GE(lumaAt(program, 0.25, 0.5), 0.0) << "the compositor filled no preview readback";
  EXPECT_NEAR(lumaAt(program, 0.25, 0.5), 0x30, 6);
  EXPECT_NEAR(lumaAt(program, 0.75, 0.5), 0xD0, 6);
}

TEST(ProgramPixelContinuity, AHeldShareKeepsItsPixelsAfterTheShareEnds) {
  SharePixelHarness h;
  if (!h.core) return;
  ASSERT_TRUE(h.available);
  h.loadScene();
  h.publish("participant-video-42-camera", 1, 0x30);
  h.publish("screen-share-42-share", 1, 0xD0);
  const double before = lumaAt(h.tick(20), 0.75, 0.5);
  ASSERT_TRUE(std::fabs(before - 0xD0) <= 6) << "the live share was not drawn: luma " << before;
  h.runtime->retireDecodedVideoFrameForTest("share:42");
  const auto& program = h.tick(120);
  EXPECT_NEAR(lumaAt(program, 0.75, 0.5), 0xD0, 6);
  EXPECT_NEAR(lumaAt(program, 0.25, 0.5), 0x30, 6) << "the camera must be untouched by the hold";
}

// C03 review item 3: a FADE Take away from a held share must not blank the
// outgoing share layer mid-fade; the hold is kept for the outgoing scene until
// the transition completes, then released (the incoming scene has no share).
TEST(ProgramPixelContinuity, AFadeAwayFromAHeldShareFadesThePictureNotABlank) {
  SharePixelHarness h;
  if (!h.core) return;
  ASSERT_TRUE(h.available);
  h.loadScene();
  h.publish("participant-video-42-camera", 1, 0x30);
  h.publish("screen-share-42-share", 1, 0xD0);
  (void)h.tick(10);
  h.runtime->retireDecodedVideoFrameForTest("share:42");
  const double held = lumaAt(h.tick(10), 0.75, 0.5);
  ASSERT_TRUE(std::fabs(held - 0xD0) <= 6) << "precondition: the share is held, luma " << held;
  const auto take = corevideo::rpc::Json::parse(
      R"({"type":"begin-take-transition","operationId":"fade-1","revision":1,"mode":"fade","durationMs":2000,"direction":"auto","dipColor":"#000000"})");
  const auto next = corevideo::rpc::Json::parse(
      R"({"type":"load-scene-graph","sceneId":"next","routes":[)"
      R"({"routeId":"cam","mode":"fixed","participantId":"42","fitMode":"fill","rect":{"x":0,"y":0,"width":0.5,"height":1}}]})");
  ASSERT_TRUE(take.has_value() && next.has_value());
  (void)h.core->applyCommands(corevideo::rpc::Json::Array{*take, *next});
  // ~11 ticks of 16.7 ms into a 2 s fade: the outgoing share is still ~90% opaque.
  const double midFade = lumaAt(h.tick(10), 0.75, 0.5);
  EXPECT_GT(midFade, 0xD0 * 0.75) << "the outgoing share layer went blank mid-fade";
  // After the fade completes the hold is released: nothing on the right half.
  const double after = lumaAt(h.tick(130), 0.75, 0.5);
  EXPECT_LT(after, 0x20) << "the hold outlived the transition";
  EXPECT_FALSE(h.core->sessionState().get("screenShare")->get("holding")->asBool(true));
}

// ---------------------------------------------------------------------------
// Lossless cold cut follow-ups (#1413, #1416 Finding A and coverage).
// ---------------------------------------------------------------------------
namespace {
void takeScene(MediaCore& core, const char* operationId, int revision, corevideo::rpc::Json program,
               corevideo::rpc::Json preview) {
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "begin-take-transition"}, {"operationId", operationId},
          {"revision", revision}, {"mode", "cut"}, {"durationMs", 0}},
      std::move(program), std::move(preview)});
}
}  // namespace

// #1413: Take A, Take away (A back to Preview: a new decoder at 0 behind its held LAST frame), Take A
// again. The re-Take's first Program frame must be the clip's frame 0, never the stale frame the
// earlier decoder left behind (which used to count as "picture ready").
TEST(ProgramPixelContinuity, ARetakenClipStartsFromItsFirstFrameNotTheEarlierRunsLastFrame) {
  auto rig = coldCutRig(/*audioPending=*/false);
  rig->gate->markFrameZero = true;
  auto& core = *rig->core;
  takeColdClip(core, "first", 1);
  // Let it roll past frame 0 so the held frame is a later one (luma 16).
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [&](MediaCore& c) {
    const auto& frame = c.lastProgramFrameForTest();
    return frame.renderPlanId != rig->beforeId && std::fabs(meanLuma(frame) - 16.0) < 2.0;
  })) << "fixture: the clip never rolled past its first frame";
  for (int i = 0; i < 10; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  takeScene(core, "away", 2, sceneWithNoBackground("outgoing", "load-scene-graph"),
            sceneWithClipRoute("incoming", "set-preview-scene"));
  for (int i = 0; i < 15; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const auto awayId = core.lastProgramFrameForTest().renderPlanId;
  takeScene(core, "again", 3, sceneWithClipRoute("incoming", "load-scene-graph"),
            sceneWithNoBackground("outgoing", "set-preview-scene"));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool cut = false;
  while (std::chrono::steady_clock::now() < deadline && !cut) {
    core.renderDisplayTick();
    const auto& frame = core.lastProgramFrameForTest();
    if (frame.renderPlanId != awayId) {
      cut = true;
      EXPECT_NEAR(meanLuma(frame), corevideo::testing::kColdClipFrameZeroLuma, 2.0)
          << "the re-Take's first Program frame is not the clip's frame 0 (a stale held frame went on air)";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cut) << "the re-Take never reached Program";
}

// #1413 at the transport: right after a clip leaves Program for Preview (RestartCued), its held frame
// belongs to the earlier decoder and is not a ready picture; the new decoder's first picture is.
TEST(ProgramPixelContinuity, ARestartedClipsHeldFrameIsNotAReadyPicture) {
  auto rig = coldCutRig(/*audioPending=*/false);
  auto& core = *rig->core;
  takeColdClip(core, "first", 1);
  auto* transports = core.mediaTransportsForTest();
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [&](MediaCore& c) {
    return c.lastProgramFrameForTest().renderPlanId != rig->beforeId;
  })) << "fixture: the clip never reached Program";
  rig->gate->videoPending = true;  // the new decoder's first picture is not ready yet
  rig->gate->audioPending = true;
  takeScene(core, "away", 2, sceneWithNoBackground("outgoing", "load-scene-graph"),
            sceneWithClipRoute("incoming", "set-preview-scene"));
  EXPECT_FALSE(transports->firstPictureReady("media:clip")) << "the earlier decoder's held frame counts as ready";
  EXPECT_FALSE(transports->firstAudioReady("media:clip")) << "RestartCued kept the earlier decoder's audio readiness";
  for (int i = 0; i < 10; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    EXPECT_FALSE(transports->firstPictureReady("media:clip")) << "tick " << i;
    EXPECT_FALSE(transports->firstAudioReady("media:clip")) << "tick " << i;
  }
  rig->gate->videoPending = false;
  rig->gate->audioPending = false;
  EXPECT_TRUE(corevideo::testing::renderUntil(core, [transports](MediaCore&) {
    return transports->firstPictureReady("media:clip") && transports->firstAudioReady("media:clip");
  })) << "the new decoder's first picture and audio never became ready";
}

// #1416 Finding A: frame 0 used to stay on air one extra output frame on a cold cut, because the
// release resumed the clip's clock and cut Program on the SAME tick (a warm Take resumes at the press
// and cuts on the next tick). The release now resumes the clip on the tick that finds it ready and
// cuts on the next, like a warm Take: on that first tick Program still shows the outgoing shot
// while the transport is already Live, and the cut's first frame is frame 0.
TEST(ProgramPixelContinuity, AColdCutResumesTheClipOneTickBeforeItsFirstFrameGoesOnAir) {
  auto rig = coldCutRig(/*audioPending=*/true);
  rig->gate->markFrameZero = true;
  auto& core = *rig->core;
  takeColdClip(core, "cold");
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip");
  }, kColdFixtureLivenessMs)) << "fixture: the clip's first picture never arrived";
  rig->gate->audioPending = false;
  bool resumedWhileOutgoing = false, cut = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kColdFixtureLivenessMs);
  PacedRenderTicks paced(core);  // the release tick and the cut tick one output frame apart
  while (std::chrono::steady_clock::now() < deadline && !cut) {
    paced.tick();
    const auto& frame = core.lastProgramFrameForTest();
    const auto row = transportRow(core, "media:clip");
    if (frame.renderPlanId == rig->beforeId) {
      if (row && row->state == corevideo::core::MediaTransportState::Live) resumedWhileOutgoing = true;
    } else {
      cut = true;
      EXPECT_TRUE(resumedWhileOutgoing) << "the clip's clock was resumed on the same tick as the cut";
      EXPECT_NEAR(meanLuma(frame), corevideo::testing::kColdClipFrameZeroLuma, 2.0)
          << "the cut's first frame is not the clip's frame 0";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cut) << "the hold never released";
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap, not by readiness";
}

// #1416: the cap with the picture ready and the sound never ready names the missing half (audio).
TEST(ProgramPixelContinuity, TheCapWithThePictureReadyAndTheSoundNeverNamesTheAudio) {
  auto rig = coldCutRig(/*audioPending=*/true);
  auto& core = *rig->core;
  takeColdClip(core, "never-heard");
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "media:clip");
  }, kColdFixtureLivenessMs)) << "fixture: the clip's first picture never arrived";
  rig->advanceColdHold(kColdHoldCapNs - 1);
  core.renderDisplayTick();
  ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "released before the cap";
  rig->advanceColdHold(1);
  core.renderDisplayTick();  // the cap's tick Resumes the clip and still shows the outgoing shot
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "the cap cut on its own tick";
  core.renderDisplayTick();
  EXPECT_NE(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "the cap never released the cut";
  EXPECT_EQ(core.coldHoldCapLinesForTest(),
            (std::vector<std::string>{"[take-cold-hold] cap source=media:clip waiting=audio\n"}));
}

// #1416: a second Take over a held (cued) loop. The loop never reached Program, so it is never heard
// and Program cuts to the second scene at once.
TEST(ProgramPixelContinuity, ASecondTakeOverAHeldLoopCutsAtOnceAndTheLoopIsNeverHeard) {
  auto rig = coldCutRig(/*audioPending=*/false, /*videoPending=*/true);
  auto& core = *rig->core;
  corevideo::testing::ColdCutAudioPacer pacer(core, "media:clip");
  takeScene(core, "loop", 1, sceneWithLoopingClipRoute("incoming", "load-scene-graph"),
            sceneWithNoBackground("outgoing", "set-preview-scene"));
  for (int i = 0; i < 10; ++i) {
    pacer.pump();
    core.renderDisplayTick();
    ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, rig->beforeId) << "fixture: the loop's hold released";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  takeScene(core, "second", 2, sceneWithNoBackground("second", "load-scene-graph"),
            sceneWithNoBackground("outgoing", "set-preview-scene"));
  core.renderDisplayTick();
  EXPECT_EQ(core.lastProgramFrameForTest().renderPlanId, "second:0:0");
  rig->gate->videoPending = false;  // the loop's decoder could roll now, if anything still wanted it
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < until) {
    pacer.pump();
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_LT(pacer.firstHeardMs(), 0) << "the abandoned loop was heard (media ms " << pacer.firstHeardMs() << ")";
  const auto row = transportRow(core, "media:clip");
  EXPECT_TRUE(!row || row->state != corevideo::core::MediaTransportState::Live) << "the abandoned loop is rolling";
}

// #1416 (decided): a loop already rolling on Preview is warm, so a Take to a scene that carries it
// plus a cold clip does not hold it: it keeps rolling through the hold (no restart) and is on air
// at its running position, exactly like a shared background (ASharedBackgroundDoesNotFlickerAcrossATake).
// Restarting it would jump the picture the operator is watching on Preview.
TEST(ProgramPixelContinuity, ALoopRollingOnPreviewKeepsRollingThroughAColdHold) {
  auto rig = coldCutRig(/*audioPending=*/false);
  auto& core = *rig->core;
  using Json = corevideo::rpc::Json;
  const auto loopRoute = Json::Object{{"routeId", "loop-route"}, {"mode", "fixed"}, {"mediaAssetId", "loop"},
      {"mediaAssetName", "loop"}, {"mediaAssetKind", "video"}, {"mediaAssetPath", "C:\\media\\loop.mp4"},
      {"mediaAssetLoop", true}, {"rect", Json::Object{{"x", 0}, {"y", 0}, {"width", 0.5}, {"height", 1}}}};
  const auto clipRoute = Json::Object{{"routeId", "clip-route"}, {"mode", "fixed"}, {"mediaAssetId", "clip"},
      {"mediaAssetName", "clip"}, {"mediaAssetKind", "video"}, {"mediaAssetPath", "C:\\media\\clip.mp4"},
      {"rect", Json::Object{{"x", 0.5}, {"y", 0}, {"width", 0.5}, {"height", 1}}}};
  (void)core.applyCommand(Json::Object{{"type", "set-preview-scene"}, {"sceneId", "incoming"},
                                       {"routes", Json::Array{loopRoute}}});
  ASSERT_TRUE(corevideo::testing::renderUntil(core, [](MediaCore& c) {
    const auto row = transportRow(c, "media:loop");
    return row && row->state == corevideo::core::MediaTransportState::Live && row->positionMs > 100;
  })) << "fixture: the Preview loop never rolled";
  const auto restartsBefore = transportRow(core, "media:loop")->decoderRestarts;
  rig->gate->audioPending = true;  // the cold clip (a new decoder) holds the cut; the loop is already primed
  takeScene(core, "with-loop", 1,
            Json::Object{{"type", "load-scene-graph"}, {"sceneId", "incoming"}, {"routes", Json::Array{loopRoute, clipRoute}}},
            sceneWithNoBackground("outgoing", "set-preview-scene"));
  ASSERT_EQ(core.sessionState().get("takeTransition")->getString("status"), "warming");
  int64_t last = -1;
  for (int i = 0; i < 20; ++i) {
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto row = transportRow(core, "media:loop");
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row->state, corevideo::core::MediaTransportState::Live) << "held tick " << i << ": the warm loop was parked";
    EXPECT_EQ(row->decoderRestarts, restartsBefore) << "held tick " << i << ": the warm loop restarted";
    last = row->positionMs;
  }
  EXPECT_GT(last, 100) << "the warm loop was sent back to its beginning during the hold";
  std::vector<std::string> cold;
  const auto state = core.sessionState();  // the arrays below live in it
  for (const auto& id : state.get("takeTransition")->get("coldSourceIds")->asArray()) cold.push_back(id.asString());
  EXPECT_EQ(cold, std::vector<std::string>{"media:clip"}) << "the warm loop was armed";
}
