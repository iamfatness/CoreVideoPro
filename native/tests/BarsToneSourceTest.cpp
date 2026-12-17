// native/tests/BarsToneSourceTest.cpp — Bars & tone (#1429).
#include "core/BarsToneSource.h"
#include "core/MediaCore.h"
#include "core/SourceBus.h"
#include "core/SourceVideoIngress.h"
#include "modules/Interfaces.h"
#include "modules/ProgramFramePreview.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <vector>

using corevideo::core::BarsToneSource;
using corevideo::core::Rp219Patch;
using corevideo::core::ToneGenerator;

namespace {

struct PatchProbe {
  const char* name;
  Rp219Patch patch;
  int x, y;  // a point well inside the patch in the 1920 x 1080 reference
};

// Centres of every solid RP 219 patch in the 1920 x 1080 layout.
const std::vector<PatchProbe>& patchProbes() {
  static const std::vector<PatchProbe> probes = {
      {"gray40-left", Rp219Patch::Gray40, 120, 300},
      {"white75", Rp219Patch::White75, 343, 300},
      {"yellow75", Rp219Patch::Yellow75, 548, 300},
      {"cyan75", Rp219Patch::Cyan75, 754, 300},
      {"green75", Rp219Patch::Green75, 960, 300},
      {"magenta75", Rp219Patch::Magenta75, 1166, 300},
      {"red75", Rp219Patch::Red75, 1371, 300},
      {"blue75", Rp219Patch::Blue75, 1577, 300},
      {"gray40-right", Rp219Patch::Gray40, 1800, 300},
      {"cyan100", Rp219Patch::Cyan100, 120, 675},
      {"white75-row2", Rp219Patch::White75, 960, 675},
      {"blue100", Rp219Patch::Blue100, 1800, 675},
      {"yellow100", Rp219Patch::Yellow100, 120, 765},
      {"black-star3", Rp219Patch::Black0, 343, 765},
      {"red100", Rp219Patch::Red100, 1800, 765},
      {"gray15-left", Rp219Patch::Gray15, 120, 945},
      {"black-row4", Rp219Patch::Black0, 395, 945},
      {"white100", Rp219Patch::White100, 754, 945},
      {"pluge-plus2", Rp219Patch::PlugePlus2, 1302, 945},
      {"pluge-plus4", Rp219Patch::PlugePlus4, 1439, 945},
      {"gray15-right", Rp219Patch::Gray15, 1800, 945},
  };
  return probes;
}

corevideo::core::Rp219YCbCr ycbcrAt(const std::vector<uint8_t>& bgra, int width, int x, int y) {
  const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
  return corevideo::core::rec709LimitedFromRgb(bgra[o + 2], bgra[o + 1], bgra[o + 0]);
}

void expectRp219(const std::vector<uint8_t>& bgra, int width, int height) {
  for (const auto& probe : patchProbes()) {
    const int x = probe.x * width / 1920;
    const int y = probe.y * height / 1080;
    const auto got = ycbcrAt(bgra, width, x, y);
    const auto want = corevideo::core::rp219Expected709(probe.patch);
    EXPECT_LE(std::abs(got.y - want.y), 1) << probe.name << " Y " << got.y << " want " << want.y << " @" << width;
    EXPECT_LE(std::abs(got.cb - want.cb), 1) << probe.name << " Cb " << got.cb << " want " << want.cb << " @" << width;
    EXPECT_LE(std::abs(got.cr - want.cr), 1) << probe.name << " Cr " << got.cr << " want " << want.cr << " @" << width;
  }
}

}  // namespace

TEST(BarsTonePicture, Rp219CodeValuesAt1080p) {
  const auto bgra = corevideo::core::makeRp219BarsBgra(1920, 1080);
  ASSERT_EQ(bgra->size(), 1920u * 1080u * 4u);
  expectRp219(*bgra, 1920, 1080);
}

TEST(BarsTonePicture, Rp219CodeValuesAt720pAnd4k) {
  expectRp219(*corevideo::core::makeRp219BarsBgra(1280, 720), 1280, 720);
  expectRp219(*corevideo::core::makeRp219BarsBgra(3840, 2160), 3840, 2160);
}

TEST(BarsTonePicture, FourKIsTheExact1080LayoutDoubledWithNearestNeighbourEdges) {
  const auto hd = corevideo::core::makeRp219BarsBgra(1920, 1080);
  const auto uhd = corevideo::core::makeRp219BarsBgra(3840, 2160);
  for (int y = 0; y < 2160; y += 7) {
    for (int x = 0; x < 3840; x += 3) {
      const size_t u = (static_cast<size_t>(y) * 3840 + static_cast<size_t>(x)) * 4;
      const size_t h = (static_cast<size_t>(y / 2) * 1920 + static_cast<size_t>(x / 2)) * 4;
      ASSERT_EQ((*uhd)[u + 0], (*hd)[h + 0]) << x << "," << y;
      ASSERT_EQ((*uhd)[u + 1], (*hd)[h + 1]) << x << "," << y;
      ASSERT_EQ((*uhd)[u + 2], (*hd)[h + 2]) << x << "," << y;
    }
  }
}

TEST(BarsTonePicture, MinusTwoPercentPlugeIsBlackBecauseRgbCannotGoBelowBlack) {
  const auto bgra = corevideo::core::makeRp219BarsBgra(1920, 1080);
  const auto got = ycbcrAt(*bgra, 1920, 1165, 945);
  EXPECT_EQ(corevideo::core::rp219ReferencePatch(1165, 945), Rp219Patch::PlugeMinus2);
  EXPECT_EQ(got.y, 16);  // documented limit: RP 219 wants 12
}

TEST(BarsTonePicture, RampRunsBlackToWhiteMonotonically) {
  const auto bgra = corevideo::core::makeRp219BarsBgra(1920, 1080);
  const int x0 = corevideo::core::rp219Boundary(6);
  const int x1 = corevideo::core::rp219Boundary(42) - 1;
  EXPECT_EQ(ycbcrAt(*bgra, 1920, x0, 765).y, 16);
  EXPECT_EQ(ycbcrAt(*bgra, 1920, x1, 765).y, 235);
  int last = 0;
  for (int x = x0; x <= x1; ++x) {
    const auto v = ycbcrAt(*bgra, 1920, x, 765);
    EXPECT_GE(v.y, last);
    EXPECT_EQ(v.cb, 128);
    EXPECT_EQ(v.cr, 128);
    last = v.y;
  }
}

TEST(BarsToneSource, PictureIsGeneratedOncePerCanvasSizeAndFrameIdHoldsStill) {
  BarsToneSource source(1920, 1080);
  EXPECT_EQ(source.pictureGenerations(), 1u);
  const auto first = source.poll(0);
  ASSERT_EQ(first.video.size(), 1u);
  for (int i = 1; i < 120; ++i) {
    source.setCanvasSize(1920, 1080);
    const auto tick = source.poll(i * 166'667);
    ASSERT_EQ(tick.video.size(), 1u);
    EXPECT_EQ(tick.video[0].frameId, first.video[0].frameId);
    EXPECT_EQ(tick.video[0].pixels.get(), first.video[0].pixels.get());
  }
  EXPECT_EQ(source.pictureGenerations(), 1u);
  source.setCanvasSize(3840, 2160);
  EXPECT_EQ(source.pictureGenerations(), 2u);
  const auto uhd = source.poll(0);
  EXPECT_NE(uhd.video[0].frameId, first.video[0].frameId);
  EXPECT_EQ(uhd.video[0].pixelWidth, 3840);
  EXPECT_EQ(uhd.video[0].pixelHeight, 2160);
  EXPECT_EQ(source.descriptor().sourceId, "capture:builtin.bars");
}

// The D3D11 Program path composes only GPU-prepared CPU sources (a CPU BGRA
// frame with no preparation token reads as "(empty)" there, found by the e2e
// recording). The picture is offered once per size and every poll carries the
// same arrival identity.
TEST(BarsToneSource, OffersThePictureForGpuPreparationOncePerSize) {
  auto preparation = std::make_shared<corevideo::modules::CpuSourcePreparation>(true);
  BarsToneSource source(1280, 720, preparation);
  const auto first = source.poll(0).video.at(0);
  EXPECT_NE(first.sourceEpoch, 0u);
  EXPECT_GT(first.captureTimestamp100ns, 0);
  for (int i = 1; i < 30; ++i) {
    const auto again = source.poll(i * 166'667).video.at(0);
    EXPECT_EQ(again.sourceEpoch, first.sourceEpoch);
    EXPECT_EQ(again.frameId, first.frameId);
    EXPECT_EQ(again.captureTimestamp100ns, first.captureTimestamp100ns);
    EXPECT_EQ(again.preparedGpu.get(), first.preparedGpu.get());
  }
  source.setCanvasSize(1920, 1080);
  const auto resized = source.poll(0).video.at(0);
  EXPECT_NE(resized.sourceEpoch, first.sourceEpoch);
  EXPECT_EQ(resized.pixelWidth, 1920);
}

namespace {

struct ToneMeasure {
  double frequencyHz = 0;
  double peakDbfs = -200;
  double rmsDbfs = -200;
  double maxStep = 0;
  bool channelsEqual = true;
};

ToneMeasure measureTone(BarsToneSource& source, int ticks) {
  std::vector<float> left;
  bool channelsEqual = true;
  for (int t = 0; t < ticks; ++t) {
    auto frames = source.pollAudio(static_cast<int64_t>(t) * 200'000);
    EXPECT_EQ(frames.size(), 1u);
    const auto& f = frames.at(0);
    EXPECT_EQ(f.sampleRate, 48000);
    EXPECT_EQ(f.channels, 2);
    EXPECT_EQ(f.sampleCount, 960);
    EXPECT_EQ(f.pcm.size(), 1920u);
    for (size_t i = 0; i + 1 < f.pcm.size(); i += 2) {
      if (f.pcm[i] != f.pcm[i + 1]) channelsEqual = false;
      left.push_back(f.pcm[i]);
    }
  }
  ToneMeasure m;
  m.channelsEqual = channelsEqual;
  double peak = 0, sumSq = 0, maxStep = 0;
  int upCrossings = 0;
  size_t firstCrossing = 0, lastCrossing = 0;
  for (size_t i = 0; i < left.size(); ++i) {
    peak = std::max(peak, static_cast<double>(std::fabs(left[i])));
    sumSq += static_cast<double>(left[i]) * left[i];
    if (i > 0) {
      maxStep = std::max(maxStep, static_cast<double>(std::fabs(left[i] - left[i - 1])));
      if (left[i - 1] < 0 && left[i] >= 0) {
        if (upCrossings == 0) firstCrossing = i;
        lastCrossing = i;
        ++upCrossings;
      }
    }
  }
  m.frequencyHz = (upCrossings - 1) * 48000.0 / static_cast<double>(lastCrossing - firstCrossing);
  m.peakDbfs = 20.0 * std::log10(peak);
  m.rmsDbfs = 20.0 * std::log10(std::sqrt(sumSq / static_cast<double>(left.size())));
  m.maxStep = maxStep;
  return m;
}

}  // namespace

TEST(BarsToneAudio, OneKilohertzAtMinus20DbfsStereoPhaseContinuousOver60Seconds) {
  BarsToneSource source;
  const auto m = measureTone(source, 3000);  // 3000 x 20 ms = 60 s
  EXPECT_NEAR(m.frequencyHz, 1000.0, 1.0);
  EXPECT_NEAR(m.peakDbfs, -20.0, 0.2);
  EXPECT_NEAR(m.rmsDbfs, -20.0 - 3.0103, 0.2);
  EXPECT_TRUE(m.channelsEqual);
  // Largest step of a 0.1-peak 1 kHz sine sampled at 48 kHz is
  // 2 * 0.1 * sin(pi / 48) = 0.01308. Any discontinuity at a tick boundary
  // would exceed it.
  EXPECT_LE(m.maxStep, 2.0 * 0.1 * std::sin(3.14159265358979 / 48.0) + 1e-6);
}

TEST(BarsToneAudio, TickBoundariesContinueTheExactWaveform) {
  BarsToneSource source;
  const auto a = source.pollAudio(0).at(0).pcm;
  const auto b = source.pollAudio(200'000).at(0).pcm;
  // 960 is 20 whole cycles of 48 samples, so each tick starts at phase 0 and
  // the sample after the last of tick A is the first of tick B.
  ToneGenerator reference;
  std::vector<float> expected;
  reference.generate(1920, expected);
  for (size_t i = 0; i < a.size(); ++i) ASSERT_EQ(a[i], expected[i]) << i;
  for (size_t i = 0; i < b.size(); ++i) ASSERT_EQ(b[i], expected[a.size() + i]) << i;
}

TEST(BarsToneAudio, EbuMinus18IsTheOnlyOtherLevel) {
  BarsToneSource source;
  EXPECT_NEAR(source.toneLevelDbfs(), -20.0, 1e-9);
  EXPECT_FALSE(source.setToneLevelDbfs(-12.0));
  EXPECT_NEAR(source.toneLevelDbfs(), -20.0, 1e-9);
  EXPECT_TRUE(source.setToneLevelDbfs(-18.0));
  const auto m = measureTone(source, 500);
  EXPECT_NEAR(m.peakDbfs, -18.0, 0.2);
  EXPECT_NEAR(m.frequencyHz, 1000.0, 1.0);
}

TEST(BarsToneAudio, SilentWhileNotLive) {
  BarsToneSource source;
  source.setToneLive(false);
  EXPECT_TRUE(source.pollAudio(0).empty());
  source.setToneLive(true);
  EXPECT_EQ(source.pollAudio(0).size(), 1u);
}

TEST(BarsToneGather, KeptThroughTheZoomRosterMergeWhileAMeetingIsLive) {
  corevideo::core::SourceBus bus;
  bus.add(std::make_shared<BarsToneSource>(640, 360));
  corevideo::modules::VideoFrame engine;
  engine.participantId = "101";
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {engine}, {}, /*engineLive=*/true, 0, 1, {});
  bool found = false;
  for (const auto& f : frames) found = found || f.participantId == "capture:builtin.bars";
  EXPECT_TRUE(found);
}

namespace {

corevideo::rpc::Json barsScene(const char* sceneId, bool withBars) {
  corevideo::rpc::Json::Array routes;
  if (withBars) {
    routes.emplace_back(corevideo::rpc::Json::Object{
        {"routeId", "bars"}, {"mode", "capture-input"}, {"captureDeviceId", "builtin.bars"}});
  }
  return corevideo::rpc::Json::Object{{"type", "load-scene-graph"}, {"sceneId", sceneId}, {"routes", routes}};
}

std::vector<uint8_t> programPreviewPixels(corevideo::core::MediaCore& core, int& w, int& h) {
  const auto previews = core.drainProgramFramePreviewEvents();
  if (previews.empty()) return {};
  const auto* preview = previews.back().get("preview");
  if (preview == nullptr) preview = previews.back().get("programFramePreview");
  if (preview == nullptr) return {};
  w = static_cast<int>(preview->get("width")->asNumber());
  h = static_cast<int>(preview->get("height")->asNumber());
  return corevideo::modules::base64Decode(preview->getString("bgraBase64"));
}

}  // namespace

TEST(BarsToneMediaCore, UnusedBarsNeverJoinTheBusAndProgramIsUnchanged) {
  corevideo::core::MediaCore plain(corevideo::modules::createStubModules());
  corevideo::core::MediaCore probe(corevideo::modules::createStubModules());
  (void)plain.applyCommands(corevideo::rpc::Json::Array{barsScene("s", false)});
  (void)probe.applyCommands(corevideo::rpc::Json::Array{barsScene("s", false)});
  for (int i = 0; i < 3; ++i) {
    plain.renderDisplayTick();
    probe.renderDisplayTick();
  }
  const auto state = probe.barsToneStateForTest();
  EXPECT_FALSE(state.onBus);
  EXPECT_FALSE(state.toneLive);
  int w1 = 0, h1 = 0, w2 = 0, h2 = 0;
  const auto a = programPreviewPixels(plain, w1, h1);
  const auto b = programPreviewPixels(probe, w2, h2);
  EXPECT_EQ(a, b);
  const auto snapshot = probe.sessionState();
  if (const auto* sources = snapshot.get("sources"); sources && sources->isArray()) {
    for (const auto& row : sources->asArray()) EXPECT_NE(row.getString("sourceId"), "capture:builtin.bars");
  }
}

TEST(BarsToneMediaCore, TakenToProgramItCompositesBarsAndTheToneGoesLive) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommands(corevideo::rpc::Json::Array{barsScene("bars", true)});
  for (int i = 0; i < 3; ++i) core.renderDisplayTick();
  const auto state = core.barsToneStateForTest();
  EXPECT_TRUE(state.onBus);
  EXPECT_TRUE(state.toneLive);
  int w = 0, h = 0;
  const auto px = programPreviewPixels(core, w, h);
  ASSERT_FALSE(px.empty());
  // Centre of the preview = the green 75 % bar, top half.
  const size_t c = (static_cast<size_t>(h / 4) * static_cast<size_t>(w) + static_cast<size_t>(w / 2)) * 4;
  ASSERT_LE(c + 3, px.size());
  EXPECT_NEAR(px[c + 1], 191, 3);  // G
  EXPECT_LE(px[c + 2], 3);         // R
  EXPECT_LE(px[c + 0], 3);         // B
}

TEST(BarsToneMediaCore, OnPreviewOnlyThePictureIsUpButTheToneStaysSilent) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      barsScene("program", false),
      corevideo::rpc::Json::Object{{"type", "set-preview-scene"}, {"sceneId", "next"},
          {"routes", corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
              {"routeId", "bars"}, {"mode", "capture-input"}, {"captureDeviceId", "builtin.bars"}}}}}});
  core.renderDisplayTick();
  const auto state = core.barsToneStateForTest();
  EXPECT_TRUE(state.onBus);
  EXPECT_FALSE(state.toneLive);
  // Cut it off air entirely: the source leaves the bus again.
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "set-preview-scene"}, {"sceneId", "next"},
          {"routes", corevideo::rpc::Json::Array{}}}});
  core.renderDisplayTick();
  EXPECT_FALSE(core.barsToneStateForTest().onBus);
}

TEST(BarsToneMediaCore, ToneLevelCommandSetsMinus18AndRefusesOthers) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "set-bars-tone"}, {"levelDbfs", -18.0}}, barsScene("bars", true)});
  EXPECT_NEAR(core.barsToneStateForTest().levelDbfs, -18.0, 1e-9);
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "set-bars-tone"}, {"levelDbfs", -6.0}}});
  EXPECT_NEAR(core.barsToneStateForTest().levelDbfs, -18.0, 1e-9);
}

TEST(BarsToneMediaCore, FollowsTheProgramCanvasSize) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommands(corevideo::rpc::Json::Array{barsScene("bars", true)});
  (void)core.applyCommands(corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
      {"type", "set-output-profile"}, {"width", 1280}, {"height", 720}, {"fps", 60}}});
  core.renderDisplayTick();
  const auto snapshot = core.sessionState();
  const auto* sources = snapshot.get("sources");
  ASSERT_TRUE(sources != nullptr && sources->isArray());
  bool found = false;
  for (const auto& row : sources->asArray()) {
    if (row.getString("sourceId") != "capture:builtin.bars") continue;
    found = true;
    EXPECT_EQ(static_cast<int>(row.getNumber("width", 0)), 1280);
    EXPECT_EQ(static_cast<int>(row.getNumber("height", 0)), 720);
    EXPECT_EQ(row.getString("kind"), "builtin");
  }
  EXPECT_TRUE(found);
}
