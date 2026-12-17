// An audio-only media layer (an audio bed) has no picture, so it must NEVER draw
// anything on Program: no warming slate before its decoder opens, no failed slate
// when its file is missing or unreadable, no placeholder in any state. The failure
// is reported through warnings instead (lane-beds review, findings 1 and 2).
//
// Platform-neutral: these run on the stub compositor, whose Program thumbnail is
// the CPU preview composite (`fillSyntheticProgramFramePreview`), so Windows CI
// runs them too. The decision is made once in MediaCore's plan build, so the
// D3D11 and Metal compositors read the same plan (the Metal pixel proof is in
// AvfMediaPixelTest.cpp).
//
// Judged: EVERY byte of the Program thumbnail on EVERY tick from the first one
// after the bed reaches Program, against the same scene captured without the bed.

#include "core/MediaCore.h"
#include "ColdCutClipFixture.h"
#include "MediaTestSupport.h"
#include "compositor/CompositorLayout.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using corevideo::core::MediaCore;
using corevideo::rpc::Json;

class NoCaptureDevice final : public corevideo::modules::ICaptureDevice {
 public:
  std::vector<corevideo::modules::CaptureDeviceInfo> enumerate() const override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> selectInput(const std::string&, const std::string&) override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> setAudioSyncOffset(const std::string&, int) override { return {}; }
  std::vector<corevideo::modules::CaptureDeviceInfo> connect(const std::string&) override { return {}; }
};

// One decoder per asset, chosen by the asset path:
//  - "bg.mp4": a flat opaque 0x10 frame from the second poll on (the scene).
//  - "bed.wav": nothing for its first 40 polls (the reader is opening), then the
//    real decoder's audio-bed picture, ONE fully transparent 2x2 frame.
//  - "missing.wav": never a frame, and the real decoder's open-failure warning.
//  - "missing.mp4": the same failure for a VIDEO clip (keeps its slate).
class AssetDecoder final : public corevideo::modules::IMediaDecoder {
 public:
  std::vector<corevideo::modules::VideoFrame> pollMediaFrames(
      const corevideo::modules::MediaDecodeRequest& request, int64_t timestampMs) override {
    path_ = request.assetPath;
    assetId_ = request.assetId;
    ++polls_;
    corevideo::modules::VideoFrame frame;
    frame.participantId = request.sourceId.empty() ? "media:" + request.assetId : request.sourceId;
    frame.timestampMs = timestampMs;
    if (ends(path_, "bg.mp4")) {
      if (polls_ < 2) return {};
      frame.width = frame.pixelWidth = frame.naturalWidth = 64;
      frame.height = frame.pixelHeight = frame.naturalHeight = 36;
      frame.pixelStride = 64 * 4;
      frame.frameId = ++frameId_;
      auto pixels = std::make_shared<std::vector<std::uint8_t>>(64u * 36u * 4u, 0x10);
      for (std::size_t i = 3; i < pixels->size(); i += 4) (*pixels)[i] = 0xff;
      frame.pixels = std::move(pixels);
      return {frame};
    }
    if (ends(path_, "bed.wav")) {
      if (polls_ < 40) return {};
      if (frameId_ == 0) frameId_ = 1;
      frame.width = frame.pixelWidth = frame.naturalWidth = 2;
      frame.height = frame.pixelHeight = frame.naturalHeight = 2;
      frame.pixelStride = 8;
      frame.frameId = frameId_;
      frame.pixels = std::make_shared<const std::vector<std::uint8_t>>(16u, std::uint8_t{0});
      return {frame};
    }
    return {};  // missing.*: the open failed
  }
  std::vector<std::string> warnings() const override {
    if (path_.find("missing") == std::string::npos) return {};
    return {"Media asset " + assetId_ + " could not be opened for Program playback: no such file"};
  }

 private:
  static bool ends(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
  }
  std::string path_;
  std::string assetId_;
  int polls_ = 0;
  std::int64_t frameId_ = 0;
};

Json background() {
  return Json::Object{{"mediaAssetId", "bg"}, {"mediaAssetName", "bg"}, {"mediaAssetKind", "background"},
                      {"mediaAssetPath", "C:\\media\\bg.mp4"}};
}

// The Mac shell's exact wire route for a cued bed (and Windows sends the same kind).
Json bedRoute(const std::string& path, const std::string& kind = "audio-bed") {
  return Json::Object{{"routeId", "s1-layer-1"}, {"mode", "fixed"}, {"audioRole", "mix"}, {"fitMode", "fill"},
                      {"opacity", 1}, {"zIndex", 1}, {"mediaAssetId", "bed"}, {"mediaAssetName", "Bed"},
                      {"mediaAssetKind", kind}, {"mediaAssetPath", path}, {"mediaAssetLoop", false},
                      {"rect", Json::Object{{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}}}};
}

Json scene(const char* type, const char* sceneId, Json::Array routes) {
  return Json::Object{{"type", type}, {"sceneId", sceneId}, {"background", background()}, {"routes", std::move(routes)}};
}

Json beginCut(const char* operationId) {
  return Json::Object{{"type", "begin-take-transition"}, {"operationId", operationId},
                      {"revision", 1}, {"mode", "cut"}, {"durationMs", 0}};
}

struct Rig {
  std::unique_ptr<MediaCore> core;
  std::vector<std::uint8_t> withoutBed;  // the scene's Program thumbnail with no bed
};

// Program = the background scene, warmed, and its thumbnail captured.
Rig warmRig() {
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::mediaFactoryOf<AssetDecoder>();
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  Rig rig{std::make_unique<MediaCore>(std::move(modules)), {}};
  rig.core->useZoomSourcesForTest({});
  rig.core->enableAudioOutputWorker();
  (void)rig.core->applyCommand(scene("load-scene-graph", "a", {}));
  EXPECT_TRUE(corevideo::testing::renderUntil(*rig.core, [](MediaCore& c) {
    return corevideo::testing::busSourceProducing(c, "background:bg");
  }));
  for (int i = 0; i < 5; ++i) rig.core->renderDisplayTick();
  rig.withoutBed = rig.core->lastProgramFrameForTest().preview.bgra;
  return rig;
}

// Every tick for `ticks` ticks: the whole thumbnail equals the scene without the bed.
void expectEveryTickIsTheSceneWithoutTheBed(Rig& rig, int ticks, const char* leg) {
  ASSERT_FALSE(rig.withoutBed.empty());
  for (int tick = 0; tick < ticks; ++tick) {
    rig.core->renderDisplayTick();
    const auto& bgra = rig.core->lastProgramFrameForTest().preview.bgra;
    ASSERT_EQ(bgra.size(), rig.withoutBed.size()) << leg << " tick " << tick;
    size_t differing = 0, first = bgra.size();
    for (size_t i = 0; i < bgra.size(); ++i) {
      if (bgra[i] != rig.withoutBed[i]) { ++differing; if (first == bgra.size()) first = i; }
    }
    ASSERT_EQ(differing, 0u) << leg << " tick " << tick << ": the audio bed drew over Program ("
                             << differing << " bytes differ; first at pixel " << first / 4 << ", BGR("
                             << int(bgra[first - first % 4]) << "," << int(bgra[first - first % 4 + 1]) << ","
                             << int(bgra[first - first % 4 + 2]) << "))";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

bool programWarns(MediaCore& core, const std::string& text) {
  return core.sessionState().stringify().find(text) != std::string::npos;
}

}  // namespace

// (a) Cut straight to Program, no Take: the bed's reader is still opening for the
// first ticks (the warming slate used to paint here), then it has its transparent
// picture. Every tick, full frame, equals the scene without the bed.
TEST(AudioBedDrawsNothing, ABedCutStraightToProgramNeverDrawsFromTheFirstTick) {
  auto rig = warmRig();
  (void)rig.core->applyCommand(scene("load-scene-graph", "b", {bedRoute("C:\\media\\bed.wav")}));
  expectEveryTickIsTheSceneWithoutTheBed(rig, 80, "cut");
}

// (a) Cued in Preview, then Taken immediately (a cut Take): same property.
TEST(AudioBedDrawsNothing, ABedTakenImmediatelyAfterCueNeverDrawsFromTheFirstTick) {
  auto rig = warmRig();
  (void)rig.core->applyCommand(scene("set-preview-scene", "b", {bedRoute("C:\\media\\bed.wav")}));
  (void)rig.core->applyCommands(Json::Array{
      beginCut("bed-take"), scene("load-scene-graph", "b", {bedRoute("C:\\media\\bed.wav")}),
      scene("set-preview-scene", "a", {})});
  expectEveryTickIsTheSceneWithoutTheBed(rig, 80, "take");
}

// (b) The bed's file is missing: no failed slate, ever (including after a Take's
// 750 ms cold-media hold would have expired), and the failure IS reported.
TEST(AudioBedDrawsNothing, AMissingBedNeverDrawsAndIsReportedAsAWarning) {
  auto rig = warmRig();
  (void)rig.core->applyCommand(scene("load-scene-graph", "b", {bedRoute("C:\\media\\missing.wav")}));
  expectEveryTickIsTheSceneWithoutTheBed(rig, 40, "missing, cut");
  EXPECT_TRUE(programWarns(*rig.core, "Media asset bed could not be opened"))
      << "a bed that failed must still tell the operator";

  auto take = warmRig();
  (void)take.core->applyCommands(Json::Array{
      beginCut("missing-bed-take"), scene("load-scene-graph", "b", {bedRoute("C:\\media\\missing.wav")})});
  const auto start = std::chrono::steady_clock::now();
  int ticks = 0;
  while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1000)) ++ticks, take.core->renderDisplayTick(),
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
  ASSERT_GT(ticks, 0);
  expectEveryTickIsTheSceneWithoutTheBed(take, 20, "missing, take, past the 750 ms cold-media hold");
  EXPECT_TRUE(programWarns(*take.core, "Media asset bed could not be opened"));
}

// The decision does not rest on the kind alone: a bed file the shell labelled
// with another kind (an .m4a in a "stinger" group) draws nothing either.
TEST(AudioBedDrawsNothing, AnAudioFileUnderAnotherKindDrawsNothing) {
  auto rig = warmRig();
  (void)rig.core->applyCommand(scene("load-scene-graph", "b", {bedRoute("C:\\media\\missing.wav", "stinger")}));
  expectEveryTickIsTheSceneWithoutTheBed(rig, 40, "kind stinger");
}

// (c) Control: a VIDEO clip whose file is missing keeps its slate (today the
// warming slate on this path; the failed one where health says failed). Without
// this, "draws nothing" could be satisfied by breaking slates for everything.
TEST(AudioBedDrawsNothing, AMissingVideoClipStillPaintsItsSlate) {
  auto rig = warmRig();
  (void)rig.core->applyCommand(scene("load-scene-graph", "b", {bedRoute("C:\\media\\missing.mp4", "stinger")}));
  const auto isSlate = [](const std::vector<std::uint8_t>& bgra, size_t o) {
    for (const uint32_t c : {corevideo::compositor::kWarmingSlateRgba, corevideo::compositor::kFailedSlateRgba}) {
      if (bgra[o] == (c & 0xff) && bgra[o + 1] == ((c >> 8) & 0xff) && bgra[o + 2] == ((c >> 16) & 0xff)) return true;
    }
    return false;
  };
  for (int tick = 0; tick < 20; ++tick) {
    rig.core->renderDisplayTick();
    const auto& bgra = rig.core->lastProgramFrameForTest().preview.bgra;
    ASSERT_FALSE(bgra.empty());
    const size_t centre = (bgra.size() / 8) * 4;  // a pixel near the middle
    ASSERT_TRUE(isSlate(bgra, centre)) << "tick " << tick << ": a missing video clip no longer shows its slate; centre BGR("
                                       << int(bgra[centre]) << "," << int(bgra[centre + 1]) << "," << int(bgra[centre + 2]) << ")";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

// The plan itself: the bed's layer is a sourceless transparent fill, so every
// compositor (D3D11, Metal, CPU preview) takes its "deliberately sourceless"
// branch and never resolves a frame or a health slate for it.
TEST(AudioBedDrawsNothing, TheBedsPlanLayerIsATransparentSourcelessFill) {
  auto rig = warmRig();
  (void)rig.core->applyCommand(scene("load-scene-graph", "b", {bedRoute("C:\\media\\bed.wav")}));
  rig.core->setTilesMemberFrameAgesForTest({});  // rebuilds lastRenderPlanForTest() from the loaded scene
  const auto plan = rig.core->lastRenderPlanForTest();
  const corevideo::modules::CompositorRenderPlanLayer* bed = nullptr;
  for (const auto& layer : plan.layers) if (layer.layerId == "route:s1-layer-1") bed = &layer;
  ASSERT_NE(bed, nullptr) << "the bed keeps its layer (an empty plan is not draw nothing)";
  EXPECT_TRUE(bed->mediaAssetId.empty());
  EXPECT_TRUE(bed->participantId.empty());
  EXPECT_TRUE(bed->hasFillColor);
  EXPECT_EQ(bed->fillColor, "#00000000");
  EXPECT_EQ(bed->opacity, 0.f);
  EXPECT_TRUE(bed->sourceHealth.empty());
}

// Lossless cold cut (owner ruling 2026-12-11): a bed has no picture to wait for,
// but it has sound, and "the clip's sound always starts at its beginning". An
// audio-only clip cut cold (never cued in Preview) holds the outgoing scene while
// its audio reader is still opening, then is heard from media millisecond 0.
// A real MediaClipDecoder over ColdCutClipFixture's readers (".wav" = no video
// track), heard through the production pacer's 20 ms grid.
TEST(AudioBedDrawsNothing, ABedCutColdHoldsTheOutgoingSceneUntilItsSoundIsReadyAndIsHeardFromItsFirstSample) {
  auto gate = std::make_shared<corevideo::testing::ColdClipGate>();
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::coldClipDecoderFactory(gate);
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();  // nothing but this test drains popAudio
  corevideo::testing::ColdCutAudioPacer pacer(core, "media:bed");
  const auto pump = [&] {
    pacer.pump();
    core.renderDisplayTick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  };
  (void)core.applyCommand(scene("load-scene-graph", "a", {}));
  const auto warm = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - warm < std::chrono::milliseconds(100) ||
         !corevideo::testing::busSourceProducing(core, "background:bg")) {
    ASSERT_LT(std::chrono::steady_clock::now() - warm, std::chrono::seconds(2)) << "fixture: the background never decoded";
    pump();
  }
  const auto before = core.lastProgramFrameForTest().renderPlanId;

  gate->audioPending = true;
  (void)core.applyCommands(Json::Array{beginCut("cold-bed"), scene("load-scene-graph", "b", {bedRoute("C:\\media\\bed.wav")})});
  const auto cutAt = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - cutAt < std::chrono::milliseconds(150)) {
    pump();
    ASSERT_EQ(core.lastProgramFrameForTest().renderPlanId, before)
        << "the bed's scene reached Program before the bed's first audio was ready";
  }
  gate->audioPending = false;
  const auto released = std::chrono::steady_clock::now();
  while (pacer.firstHeardMs() < 0 && std::chrono::steady_clock::now() - released < std::chrono::seconds(3)) pump();
  EXPECT_NE(core.lastProgramFrameForTest().renderPlanId, before) << "the bed's scene never reached Program";
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap, not by the bed's first audio";
  std::fprintf(stderr, "[cold-bed] first media ms heard %d\n", pacer.firstHeardMs());
  ASSERT_GE(pacer.firstHeardMs(), 0) << "the bed was never heard";
  EXPECT_EQ(pacer.firstHeardMs(), 0) << "the first " << pacer.firstHeardMs() << " ms of the cold-cut bed were lost";
}

// #1416: a cold-cut bed whose file cannot be opened (missing, unreadable) has no sound to wait for:
// a failed audio open is audio-ready, so the cut lands at once, never at the 750 ms cap.
TEST(AudioBedDrawsNothing, AColdCutToABedWhoseFileCannotOpenNeverWaits) {
  auto gate = std::make_shared<corevideo::testing::ColdClipGate>();
  gate->audioOpenFails = true;
  auto modules = corevideo::modules::createStubModules();
  modules.mediaDecoderFactory = corevideo::testing::coldClipDecoderFactory(gate);
  modules.captureDevice = std::make_unique<NoCaptureDevice>();
  MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({});
  core.enableAudioOutputWorker();
  (void)core.applyCommand(scene("load-scene-graph", "a", {}));
  for (int i = 0; i < 5; ++i) core.renderDisplayTick();
  const auto before = core.lastProgramFrameForTest().renderPlanId;
  (void)core.applyCommands(Json::Array{beginCut("missing-bed"), scene("load-scene-graph", "b", {bedRoute("C:\media\missing.wav")})});
  const auto cutAt = std::chrono::steady_clock::now();
  bool cut = false;
  while (!cut && std::chrono::steady_clock::now() - cutAt < std::chrono::milliseconds(400)) {
    core.renderDisplayTick();
    cut = core.lastProgramFrameForTest().renderPlanId != before;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(cut) << "a bed whose file cannot open held the cut";
  EXPECT_TRUE(core.coldHoldCapLinesForTest().empty()) << "released by the cap: the failed bed was waited on";
}
