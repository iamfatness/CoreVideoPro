// native/tests/SourceBusTest.cpp
#include "core/CaptureBusRoster.h"
#include "core/CaptureDeviceSource.h"
#include "core/MediaAssetSource.h"
#include "core/MediaBusRoster.h"
#include "core/MediaCore.h"
#include "core/SourceBus.h"
#include "core/SourceVideoIngress.h"
#include "core/TestPatternSource.h"
#include "core/ZoomBusRoster.h"
#include "core/ZoomParticipantSource.h"
#include "core/ZoomShareBus.h"
#include "compositor/CompositorLayout.h"
#include "modules/Interfaces.h"
#include "modules/ProgramFramePreview.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>

using corevideo::core::TestPatternSource;

namespace {
corevideo::modules::AudioFrame zoomPcm(std::string id, int64_t timestamp, float sample) {
  corevideo::modules::AudioFrame frame;
  frame.participantId = std::move(id);
  frame.timestampMs = timestamp;
  frame.channels = 2;
  frame.sampleCount = 480;
  frame.requiresSteadyFeedPriming = true;
  frame.pcm.assign(960, sample);
  return frame;
}
}

TEST(SourceBusAudio, RenderDoesNotDrainPcmAndAudioConsumesEachPacketOnce) {
  corevideo::core::SourceBus bus;
  corevideo::core::stageZoomAudioSources(bus, {zoomPcm("42", 1010, .25f), zoomPcm("42", 1020, -.5f)});
  EXPECT_TRUE(bus.ingest(0, 1).audio.empty());
  auto audio = bus.ingestAudio(500000, 100);
  ASSERT_EQ(audio.size(), 2u);
  EXPECT_EQ(audio[0].timestampMs, 1010);
  EXPECT_EQ(audio[1].timestampMs, 1020);
  EXPECT_EQ(audio[0].pcm, std::vector<float>(960, .25f));
  EXPECT_EQ(audio[1].pcm, std::vector<float>(960, -.5f));
  EXPECT_EQ(audio[0].sampleRate, 48000);
  EXPECT_EQ(audio[0].channels, 2);
  EXPECT_EQ(audio[0].sampleCount, 480);
  EXPECT_TRUE(audio[0].requiresSteadyFeedPriming);
  EXPECT_TRUE(bus.ingestAudio(900000, 200).empty());
  const auto status = bus.snapshot(200).front();
  EXPECT_EQ(status.counters.audioPacketsIngested, 2u);
  EXPECT_EQ(status.counters.audioSamplesIngested, 960u);
  EXPECT_EQ(status.counters.framesIngested, 0u);
  EXPECT_EQ(status.health, corevideo::core::SourceHealth::Producing);
}

TEST(SourceBusAudio, MetadataDoesNotPretendPcmArrived) {
  corevideo::core::SourceBus bus;
  auto frame = zoomPcm("42", 1, .5f);
  frame.pcm.clear();
  corevideo::core::stageZoomAudioSources(bus, {frame});
  ASSERT_EQ(bus.ingestAudio(0, 1).size(), 1u); // preserve mixer roster placeholder
  auto status = bus.snapshot(1).front();
  EXPECT_EQ(status.counters.audioPacketsIngested, 0u);
  EXPECT_EQ(status.counters.audioSamplesIngested, 0u);
  EXPECT_EQ(status.health, corevideo::core::SourceHealth::Warming);
  corevideo::core::stageZoomAudioSources(bus, {});
  EXPECT_TRUE(bus.empty());
}

TEST(SourceBusAudio, AudioOnlySourceGainsCameraWithoutLosingAudioIdentity) {
  corevideo::core::SourceBus bus;
  corevideo::core::stageZoomAudioSources(bus, {zoomPcm("42", 1, .5f)});
  auto* original = bus.sourceFor("42");
  corevideo::modules::VideoFrame video;
  video.participantId = "42";
  video.frameId = 7;
  video.i420Width = 640;
  video.i420Height = 360;
  corevideo::core::syncZoomParticipantSources(bus, {video}, {"42"});
  EXPECT_EQ(bus.sourceFor("42"), original);
  EXPECT_TRUE(original->descriptor().hasVideo);
  EXPECT_TRUE(original->descriptor().hasAudio);
  ASSERT_EQ(bus.ingest(0, 100).video.size(), 1u);
  ASSERT_EQ(bus.ingestAudio(0, 100).size(), 1u);
  // Fresh PCM does not mask a stalled camera.
  corevideo::core::stageZoomAudioSources(bus, {zoomPcm("42", 2, .5f)});
  bus.ingestAudio(0, 300000100);
  EXPECT_EQ(bus.healthFor("42", 300000100), corevideo::core::SourceHealth::Stalled);
  // Retiring this camera must not lose the guest's audio.
  corevideo::core::syncZoomParticipantSources(bus, {}, {"other"});
  ASSERT_EQ(bus.sourceFor("42"), original);
  EXPECT_FALSE(original->descriptor().hasVideo);
  EXPECT_TRUE(original->descriptor().hasAudio);
  EXPECT_EQ(bus.healthFor("42", 300000100), corevideo::core::SourceHealth::Producing);
  corevideo::core::stageZoomAudioSources(bus, {});
  EXPECT_FALSE(bus.contains("42"));
}

TEST(SourceBusAudio, RemovingAudioKeepsVideoAndDoesNotReemitOldPcm) {
  corevideo::core::SourceBus bus;
  corevideo::modules::VideoFrame video;
  video.participantId = "42";
  video.frameId = 1;
  corevideo::core::syncZoomParticipantSources(bus, {video}, {"42"});
  corevideo::core::stageZoomAudioSources(bus, {zoomPcm("42", 1, .5f)});
  ASSERT_EQ(bus.ingestAudio(0, 1).size(), 1u);
  corevideo::core::stageZoomAudioSources(bus, {});
  ASSERT_NE(bus.sourceFor("42"), nullptr);
  EXPECT_FALSE(bus.sourceFor("42")->descriptor().hasAudio);
  EXPECT_EQ(bus.ingest(0, 2).video.size(), 1u);
  EXPECT_TRUE(bus.ingestAudio(0, 2).empty());
}

TEST(SourceBusAudio, MediaCorePublishesMeasuredPcmIngestForAnAudioOnlyGuest) {
  class AudioGuest final : public corevideo::core::ISource {
   public:
    AudioGuest() {
      descriptor_.sourceId = "audio-only";
      descriptor_.kind = "zoom-slate";
      descriptor_.hasAudio = true;
    }
    const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
    corevideo::core::SourceTick poll(int64_t) override { return {}; }
    std::vector<corevideo::modules::AudioFrame> pollAudio(int64_t) override {
      return {zoomPcm("audio-only", 1234, .25f)};
    }
    corevideo::core::SourceIngestCounters counters() const override { return {}; }

   private:
    corevideo::core::SourceDescriptor descriptor_;
  };
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<AudioGuest>()});
  std::mutex coreMutex;
  core.renderAudioOutputTick(coreMutex);
  const auto state = core.sessionState();
  const auto& sources = state.get("sources")->asArray();
  const auto found = std::find_if(sources.begin(), sources.end(), [](const auto& source) {
    return source.getString("sourceId") == "audio-only";
  });
  ASSERT_NE(found, sources.end());
  EXPECT_EQ(found->get("audioPacketsIngested")->asNumber(), 1);
  EXPECT_EQ(found->get("audioSamplesIngested")->asNumber(), 480);
  EXPECT_TRUE(found->get("hasAudio")->asBool());
  EXPECT_FALSE(found->get("hasVideo")->asBool());
}

TEST(SourceContract, TestPatternSourceProducesSmpteBars) {
  TestPatternSource src("test:pattern", 640, 360);
  EXPECT_EQ(src.descriptor().sourceId, "test:pattern");
  EXPECT_EQ(src.descriptor().width, 640);
  EXPECT_TRUE(src.descriptor().hasVideo);

  const auto tick = src.poll(/*programTime100ns=*/10'000'000);
  ASSERT_EQ(tick.video.size(), 1u);
  const auto& frame = tick.video.front();
  EXPECT_EQ(frame.participantId, "test:pattern");
  EXPECT_TRUE(frame.hasPixels());
  EXPECT_EQ(frame.pixelWidth, 640);
  EXPECT_EQ(frame.pixelHeight, 360);
  EXPECT_EQ(frame.pixelStride, 640 * 4);
  EXPECT_GE(frame.frameId, 1);

  // Center bar is green (BGRA) — real pattern, not a slate.
  const auto& px = *frame.pixels;
  const size_t row = static_cast<size_t>(360 / 2) * static_cast<size_t>(640 * 4);
  const size_t center = row + static_cast<size_t>(640 / 2) * 4;
  EXPECT_EQ(px[center + 0], 0);    // B
  EXPECT_EQ(px[center + 1], 255);  // G
  EXPECT_EQ(px[center + 2], 0);    // R

  // frameId advances each poll; counters follow.
  const auto tick2 = src.poll(20'000'000);
  EXPECT_GT(tick2.video.front().frameId, frame.frameId);
  EXPECT_EQ(src.counters().framesIngested, 2u);
}

// --- Task 2: SourceBus aggregator ---
using corevideo::core::SourceBus;
using corevideo::core::SourceHealth;

TEST(SourceBus, IngestMergesFramesAndCountsNewFrameIds) {
  SourceBus bus;
  bus.add(std::make_shared<TestPatternSource>("test:pattern"));
  ASSERT_FALSE(bus.empty());

  const auto r1 = bus.ingest(/*programTime100ns=*/10'000'000, /*nowNs=*/1'000);
  ASSERT_EQ(r1.video.size(), 1u);
  EXPECT_EQ(r1.video.front().participantId, "test:pattern");

  const auto r2 = bus.ingest(20'000'000, /*nowNs=*/2'000);
  ASSERT_EQ(r2.video.size(), 1u);

  const auto snap = bus.snapshot(/*nowNs=*/2'000);
  ASSERT_EQ(snap.size(), 1u);
  EXPECT_EQ(snap.front().counters.framesIngested, 2u);  // two NEW frameIds
  EXPECT_EQ(snap.front().health, SourceHealth::Producing);
}

TEST(SourceBus, AStaleSourceDecaysToStalled) {
  SourceBus bus;
  bus.add(std::make_shared<TestPatternSource>("test:pattern"));
  bus.ingest(10'000'000, /*nowNs=*/1'000);
  // No further ingest; read far in the future (> 200ms).
  const auto snap = bus.snapshot(/*nowNs=*/1'000 + 300'000'000);
  ASSERT_EQ(snap.size(), 1u);
  EXPECT_EQ(snap.front().health, SourceHealth::Stalled);
}

TEST(SourceBus, RemoveDropsTheSource) {
  SourceBus bus;
  bus.add(std::make_shared<TestPatternSource>("test:pattern"));
  bus.remove("test:pattern");
  EXPECT_TRUE(bus.empty());
  EXPECT_TRUE(bus.ingest(10'000'000, 1'000).video.empty());
}

// --- Task 2 review follow-up: coverage gaps ---
namespace {
class FixedFrameIdSource final : public corevideo::core::ISource {
 public:
  explicit FixedFrameIdSource(std::string sourceId = "test:fixed")
      : sourceId_(std::move(sourceId)) {
    descriptor_.sourceId = sourceId_;
    descriptor_.kind = "test";
    descriptor_.hasVideo = true;
  }

  const corevideo::core::SourceDescriptor& descriptor() const override {
    return descriptor_;
  }

  corevideo::core::SourceTick poll(int64_t /*programTime100ns*/) override {
    corevideo::modules::VideoFrame frame;
    frame.participantId = sourceId_;
    frame.frameId = 7;  // fixed: never advances
    corevideo::core::SourceTick tick;
    tick.video.push_back(std::move(frame));
    tick.health = corevideo::core::SourceHealth::Producing;
    return tick;
  }

  corevideo::core::SourceIngestCounters counters() const override {
    return counters_;
  }

 private:
  std::string sourceId_;
  corevideo::core::SourceDescriptor descriptor_;
  corevideo::core::SourceIngestCounters counters_;
};
}  // namespace

TEST(SourceBus, ARepeatedFrameIdDoesNotCountAsIngested) {
  SourceBus bus;
  bus.add(std::make_shared<FixedFrameIdSource>("test:fixed"));

  bus.ingest(10'000'000, /*nowNs=*/1'000);
  bus.ingest(20'000'000, /*nowNs=*/2'000);

  const auto snap = bus.snapshot(/*nowNs=*/2'000);
  ASSERT_EQ(snap.size(), 1u);
  EXPECT_EQ(snap.front().counters.framesIngested, 1u);
}

TEST(SourceBus, AnAddedButNeverIngestedSourceIsWarming) {
  SourceBus bus;
  bus.add(std::make_shared<TestPatternSource>("test:pattern"));

  const auto snap = bus.snapshot(/*nowNs=*/12345);
  ASSERT_EQ(snap.size(), 1u);
  EXPECT_EQ(snap.front().health, SourceHealth::Warming);
}

// --- Task 3: MediaCore ingests the bus and composites it into program (F1 gate) ---
TEST(SourceBusMediaCore, ATestPatternBusSourceCompositesIntoProgram) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  core.addSourceForTest(std::make_shared<corevideo::core::TestPatternSource>("test:pattern"));

  // Route the bus source full-frame to program.
  (void)core.applyCommands(corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
      {"type", "load-scene-graph"}, {"sceneId", "bus"},
      {"routes", corevideo::rpc::Json::Array{
          corevideo::rpc::Json::Object{{"routeId", "tp"}, {"mode", "fixed"}, {"participantId", "test:pattern"}}}}}});

  // Drive a few render ticks to settle.
  for (int i = 0; i < 3; ++i) {
    core.renderDisplayTick();
  }

  // Metadata: the bus source shows up in the published program video sources.
  // Keep the returned state alive in a local — sessionState() returns by
  // value, and a pointer taken from a temporary dangles past this statement.
  const auto state = core.sessionState();
  const auto* videoSources = state.get("programFrame")->get("videoSources");
  ASSERT_NE(videoSources, nullptr);
  bool foundTestPattern = false;
  for (const auto& src : videoSources->asArray()) {
    const auto* sourceId = src.get("sourceId");
    const auto* participantId = src.get("participantId");
    if ((sourceId && sourceId->asString() == "test:pattern") ||
        (participantId && participantId->asString() == "test:pattern")) {
      foundTestPattern = true;
      break;
    }
  }
  EXPECT_TRUE(foundTestPattern);

  // Pixels: the F1 CPU-compositor gate — center samples the SMPTE green bar.
  const auto previews = core.drainProgramFramePreviewEvents();
  ASSERT_FALSE(previews.empty());
  const auto* preview = previews.back().get("preview");
  if (preview == nullptr) {
    preview = previews.back().get("programFramePreview");
  }
  ASSERT_NE(preview, nullptr);
  const int w = static_cast<int>(preview->get("width")->asNumber());
  const int h = static_cast<int>(preview->get("height")->asNumber());
  const auto px = corevideo::modules::base64Decode(preview->getString("bgraBase64"));
  const size_t c = ((static_cast<size_t>(h / 2)) * static_cast<size_t>(w) + static_cast<size_t>(w / 2)) * 4;
  ASSERT_LE(c + 3, px.size());
  EXPECT_GT(px[c + 1], 200);  // G high  (green SMPTE center bar)
  EXPECT_LT(px[c + 2], 80);   // R low
  EXPECT_LT(px[c + 0], 80);   // B low
  const uint32_t centerPixel = (static_cast<uint32_t>(px[c + 3]) << 24) |
                                (static_cast<uint32_t>(px[c + 2]) << 16) |
                                (static_cast<uint32_t>(px[c + 1]) << 8) |
                                static_cast<uint32_t>(px[c + 0]);
  // bus health on air (#535 slice 4a): the placeholder this real SMPTE frame
  // must not be is the warming slate, not a per-id colour.
  EXPECT_NE(centerPixel, corevideo::compositor::kWarmingSlateRgba);
}

// --- Task 4: sessionState() sources[] node ---

TEST(SourceBusSnapshot, SourcesNodeCarriesPerSourceCounters) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  core.addSourceForTest(std::make_shared<corevideo::core::TestPatternSource>("test:pattern"));

  for (int i = 0; i < 3; ++i) {
    core.renderDisplayTick();
  }

  const auto state = core.sessionState();
  const auto* sources = state.get("sources");
  ASSERT_NE(sources, nullptr);
  const auto& arr = sources->asArray();
  // #535 slice 2: a connected stub capture device (decklink-1) is now also a
  // bus source, so the array is no longer just the one we added here — find
  // this test's own entry rather than assuming it's alone.
  const auto testPatternEntry =
      std::find_if(arr.begin(), arr.end(), [](const corevideo::rpc::Json& entry) {
        return entry.getString("sourceId") == "test:pattern";
      });
  ASSERT_NE(testPatternEntry, arr.end());
  EXPECT_EQ(testPatternEntry->getString("sourceId"), "test:pattern");
  EXPECT_GE(testPatternEntry->get("framesIngested")->asNumber(), 1.0);
  EXPECT_EQ(testPatternEntry->get("droppedFrames")->asNumber(), 0.0);
}

TEST(SourceBusSnapshot, AFreshMediaCoreReportsTheConstructedZoomSlate) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());

  const auto state = core.sessionState();
  const auto* sources = state.get("sources");
  ASSERT_NE(sources, nullptr);
  const auto& entries = sources->asArray();
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_EQ(entries.front().getString("sourceId"), "zoom-slate");
  EXPECT_EQ(entries.front().getString("kind"), "zoom-slate");
  EXPECT_EQ(entries.front().getString("health"), "warming");
  EXPECT_EQ(entries.front().get("framesIngested")->asNumber(), 0.0);
}

// --- Task 1: ZoomParticipantSource ---

using corevideo::core::ZoomParticipantSource;

TEST(ZoomParticipantSource, PollReturnsTheSetFrameKeyedByParticipant) {
  ZoomParticipantSource src("zoom:42", 1280, 720);
  EXPECT_EQ(src.descriptor().sourceId, "zoom:42");
  EXPECT_EQ(src.descriptor().kind, "zoom");
  EXPECT_TRUE(src.descriptor().hasVideo);
  // No frame yet -> Warming, no video.
  auto warmup = src.poll(0);
  EXPECT_TRUE(warmup.video.empty());
  EXPECT_EQ(warmup.health, corevideo::core::SourceHealth::Warming);

  corevideo::modules::VideoFrame f;
  f.participantId = "zoom:42";
  f.i420 = std::make_shared<const std::vector<uint8_t>>(1280 * 720 * 3 / 2, 0x10);
  f.i420Width = 1280; f.i420Height = 720; f.frameId = 7;
  src.setLatest(f);
  auto tick = src.poll(0);
  ASSERT_EQ(tick.video.size(), 1u);
  EXPECT_EQ(tick.video.front().participantId, "zoom:42");
  EXPECT_EQ(tick.video.front().frameId, 7);
  EXPECT_TRUE(tick.video.front().hasI420());
  EXPECT_EQ(tick.health, corevideo::core::SourceHealth::Producing);
}

// --- Task 2: SourceBus membership queries ---

TEST(SourceBus, ContainsAndSourceIdsReflectMembership) {
  SourceBus bus;
  EXPECT_FALSE(bus.contains("zoom:1"));
  bus.add(std::make_shared<ZoomParticipantSource>("zoom:1", 1280, 720));
  bus.add(std::make_shared<ZoomParticipantSource>("zoom:2", 1280, 720));
  EXPECT_TRUE(bus.contains("zoom:1"));
  EXPECT_TRUE(bus.contains("zoom:2"));
  auto ids = bus.sourceIds();
  ASSERT_EQ(ids.size(), 2u);
  EXPECT_EQ(ids[0], "zoom:1");   // std::map order
  EXPECT_EQ(ids[1], "zoom:2");
  bus.remove("zoom:1");
  EXPECT_FALSE(bus.contains("zoom:1"));
}

// --- Task 3: SourceBus::sourceFor accessor ---

TEST(SourceBus, SourceForReturnsTheStoredSourceOrNullptr) {
  SourceBus bus;
  EXPECT_EQ(bus.sourceFor("zoom:1"), nullptr);
  auto src = std::make_shared<ZoomParticipantSource>("zoom:1", 1280, 720);
  bus.add(src);
  EXPECT_EQ(bus.sourceFor("zoom:1"), src.get());
  bus.remove("zoom:1");
  EXPECT_EQ(bus.sourceFor("zoom:1"), nullptr);
}

// --- Task 3: syncZoomParticipantSources (roster -> bus) ---
static corevideo::modules::VideoFrame zoomFrame(const std::string& id, int64_t frameId) {
  corevideo::modules::VideoFrame f;
  f.participantId = id;
  f.i420 = std::make_shared<const std::vector<uint8_t>>(1280 * 720 * 3 / 2, 0x10);
  f.i420Width = 1280; f.i420Height = 720; f.frameId = frameId;
  return f;
}

TEST(ZoomBusRoster, AddsFeedsAndRemovesPerParticipant) {
  corevideo::core::SourceBus bus;
  // Also register a non-zoom source that must never be touched.
  bus.add(std::make_shared<corevideo::core::TestPatternSource>("test:pattern"));

  // Production keys Zoom sources by the RAW participant id (no "zoom:"
  // prefix) — matching the engine roster/continuity keying downstream in
  // MediaCore. Use raw-shaped ids here so this test actually proves removal
  // fires for the real keying, not a prefix that production never uses.
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("16791552", 5), zoomFrame("22334455", 5)},
                                             {"16791552", "22334455"});
  EXPECT_TRUE(bus.contains("16791552"));
  EXPECT_TRUE(bus.contains("22334455"));
  EXPECT_TRUE(bus.contains("test:pattern"));

  // Ingest produces one frame per participant, keyed correctly.
  auto r = bus.ingest(0, 1000);
  int zoomFrames = 0;
  for (const auto& v : r.video) if (v.participantId == "16791552" || v.participantId == "22334455") ++zoomFrames;
  EXPECT_EQ(zoomFrames, 2);

  // 22334455 departs (gone from the engine roster AND no frame); 16791552
  // stays. test:pattern untouched (kind-based removal must never touch a
  // non-zoom source).
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("16791552", 6)}, {"16791552"});
  EXPECT_TRUE(bus.contains("16791552"));
  EXPECT_FALSE(bus.contains("22334455"));
  EXPECT_TRUE(bus.contains("test:pattern"));
}

// A/B on 2026-09-19 (fake engine, program recorded to MP4): when the engine
// retires a participant's video subscription while that participant is still
// routed (budget eviction, spine churn around a Take), the pre-bus
// RealZoomCaptureSource store kept painting the participant's LAST frame until
// the engine roster dropped them; slice 1 removed the bus source on the first
// tick without a decoded frame, so program cut to the fallback slate for the
// whole gap (luma 188 -> 150 for ~500 ms). That is the "flashing sources" the
// owner saw live. Parity rule: hold the last frame while the engine still
// lists the participant; remove only when the roster has let them go.
TEST(ZoomBusRoster, HoldsLastFrameAcrossASubscriptionGapWhileTheEngineStillListsTheParticipant) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 5), zoomFrame("103", 7)}, {"101", "103"});
  ASSERT_TRUE(bus.contains("103"));

  // Gap: no decoded frame for 103 this tick, but the engine roster still lists it.
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 6)}, {"101", "103"});
  EXPECT_TRUE(bus.contains("103")) << "source must survive a subscription gap";
  auto r = bus.ingest(0, 1000);
  bool heldLastFrame = false;
  for (const auto& v : r.video) {
    if (v.participantId == "103" && v.frameId == 7 && v.hasI420()) heldLastFrame = true;
  }
  EXPECT_TRUE(heldLastFrame) << "the held source must keep serving its last real frame";

  // The engine roster let 103 go (participant left / slot reassigned): now removed.
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 8)}, {"101"});
  EXPECT_FALSE(bus.contains("103"));
  EXPECT_TRUE(bus.contains("101"));
}

// Mirrors the roster-merge gate in MediaCore (`if (!engineFrames.empty())`):
// with an EMPTY engine roster the old path drew every stored frame and removed
// nothing, so an empty roster must not evict anything either.
TEST(ZoomBusRoster, EmptyEngineRosterRemovesNothing) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 5)}, {"101"});
  corevideo::core::syncZoomParticipantSources(bus, {}, {});
  EXPECT_TRUE(bus.contains("101"));
}

// #1387: the guest held in a follow-speaker spot keeps their LAST picture on the
// bus even after the engine lets their subscription go (camera off, an off-air
// edit, the video budget). MediaCore names them (FollowSpeakerHold::keepAlive);
// the Program pass then applies that source's dropout policy (hold or black).
TEST(ZoomBusRoster, AKeptGuestKeepsTheLastPictureAfterLeavingTheTickAndTheRoster) {
  corevideo::core::SourceBus bus;
  corevideo::core::stageZoomAudioSources(bus, {zoomPcm("103", 1, .5f)});
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 5), zoomFrame("103", 7)}, {"101", "103"});
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 6)}, {"101"}, {"103"});
  ASSERT_TRUE(bus.contains("103"));
  EXPECT_TRUE(bus.sourceFor("103")->descriptor().hasVideo) << "a kept guest's video must not be cleared";
  bool held = false;
  for (const auto& v : bus.ingest(0, 1000).video)
    if (v.participantId == "103" && v.frameId == 7 && v.hasI420()) held = true;
  EXPECT_TRUE(held);
  // No longer kept: today's rule applies again (audio keeps the source, video goes).
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("101", 7)}, {"101"});
  ASSERT_TRUE(bus.contains("103"));
  EXPECT_FALSE(bus.sourceFor("103")->descriptor().hasVideo);
}

// --- Task 1: CaptureDeviceSource ---
static corevideo::modules::VideoFrame bgraFrame(const std::string& id, int w, int h, int64_t frameId) {
  corevideo::modules::VideoFrame f;
  f.participantId = id;
  f.width = f.pixelWidth = f.naturalWidth = w;
  f.height = f.pixelHeight = f.naturalHeight = h;
  f.pixelStride = w * 4;
  f.pixels = std::make_shared<const std::vector<uint8_t>>(static_cast<size_t>(w) * h * 4, 0x7f);
  f.frameId = frameId;
  return f;
}

TEST(CaptureDeviceSource, PollServesTheAdaptersLatestBgraFrameKeyedByDevice) {
  corevideo::core::CaptureDeviceSource src("capture:decklink-1", 640, 360);
  EXPECT_EQ(src.descriptor().sourceId, "capture:decklink-1");
  EXPECT_EQ(src.descriptor().kind, "capture");
  EXPECT_EQ(src.descriptor().pixelFormat, "bgra");
  EXPECT_TRUE(src.descriptor().hasVideo);

  auto warm = src.poll(0);
  EXPECT_TRUE(warm.video.empty());
  EXPECT_EQ(warm.health, corevideo::core::SourceHealth::Warming);

  src.setLatest(bgraFrame("capture:decklink-1", 640, 360, 7));
  auto tick = src.poll(0);
  ASSERT_EQ(tick.video.size(), 1u);
  EXPECT_EQ(tick.video[0].participantId, "capture:decklink-1");
  EXPECT_TRUE(tick.video[0].hasPixels());
  EXPECT_EQ(tick.video[0].frameId, 7);
  EXPECT_EQ(tick.health, corevideo::core::SourceHealth::Producing);
  EXPECT_EQ(src.counters().lastFrameId, 7);
  EXPECT_EQ(src.counters().framesIngested, 1u);
}

// --- Task 1 (#535 slice 4a): SourceBus::healthFor ---
TEST(SourceBus, HealthForReportsWarmingProducingStalledAndAbsent) {
  corevideo::core::SourceBus bus;
  EXPECT_FALSE(bus.healthFor("capture:cam", 0).has_value());
  auto cam = std::make_shared<corevideo::core::CaptureDeviceSource>("capture:cam", 640, 360);
  bus.add(cam);
  EXPECT_EQ(bus.healthFor("capture:cam", 1000), corevideo::core::SourceHealth::Warming);
  cam->setLatest(bgraFrame("capture:cam", 640, 360, 1));
  (void)bus.ingest(0, 1000);
  EXPECT_EQ(bus.healthFor("capture:cam", 1000), corevideo::core::SourceHealth::Producing);
  EXPECT_EQ(bus.healthFor("capture:cam", 1000 + 300'000'000), corevideo::core::SourceHealth::Stalled);
}

// --- Task 2: pure syncCaptureSources helper ---
// Capture adapters hold their own last frame and re-emit it every tick while the
// device is connected (WinUiCaptureDeviceAdapter::pollVideoFrames); a device that
// is absent from a tick has disconnected or never delivered, and today the
// compositor draws no frame for it. So, UNLIKE the Zoom rule (ZoomBusRoster.h,
// #554), the bus does NOT hold a capture frame: absent from the tick == removed.
TEST(CaptureBusRoster, MirrorsTheAdaptersTickAddsFeedsAndRemovesOnAbsence) {
  corevideo::core::SourceBus bus;
  bus.add(std::make_shared<corevideo::core::TestPatternSource>("test:pattern"));
  bus.add(std::make_shared<corevideo::core::ZoomParticipantSource>("16778240", 1280, 720));

  corevideo::core::syncCaptureSources(bus, {bgraFrame("capture:decklink-1", 640, 360, 1),
                                            bgraFrame("capture:browser:1", 1920, 1080, 1)});
  EXPECT_TRUE(bus.contains("capture:decklink-1"));
  EXPECT_TRUE(bus.contains("capture:browser:1"));
  EXPECT_EQ(bus.sourceFor("capture:decklink-1")->descriptor().kind, "capture");
  EXPECT_EQ(bus.sourceFor("capture:decklink-1")->descriptor().width, 640);

  auto r = bus.ingest(0, 1000);
  int captureFrames = 0;
  for (const auto& v : r.video) {
    if (v.participantId.rfind("capture:", 0) == 0) { ++captureFrames; EXPECT_TRUE(v.hasPixels()); }
  }
  EXPECT_EQ(captureFrames, 2);

  // decklink-1 disconnected (adapter emits nothing for it): removed this tick.
  // The Zoom and test sources are never touched by the capture sync.
  corevideo::core::syncCaptureSources(bus, {bgraFrame("capture:browser:1", 1920, 1080, 2)});
  EXPECT_FALSE(bus.contains("capture:decklink-1"));
  EXPECT_TRUE(bus.contains("capture:browser:1"));
  EXPECT_TRUE(bus.contains("16778240"));
  EXPECT_TRUE(bus.contains("test:pattern"));

  // A device that reconnects comes back as a fresh source.
  corevideo::core::syncCaptureSources(bus, {bgraFrame("capture:decklink-1", 1920, 1080, 1)});
  EXPECT_TRUE(bus.contains("capture:decklink-1"));
  EXPECT_EQ(bus.sourceFor("capture:decklink-1")->descriptor().width, 1920);
}

TEST(CaptureBusRoster, EmptyTickRemovesEveryCaptureSourceAndNothingElse) {
  corevideo::core::SourceBus bus;
  bus.add(std::make_shared<corevideo::core::ZoomParticipantSource>("16778240", 1280, 720));
  corevideo::core::syncCaptureSources(bus, {bgraFrame("capture:screen:3", 1024, 600, 1)});
  corevideo::core::syncCaptureSources(bus, {});
  EXPECT_FALSE(bus.contains("capture:screen:3"));
  EXPECT_TRUE(bus.contains("16778240"));
}

TEST(SourceBus, IngestWithASelectorPollsAndCountsOnlyTheSelectedKinds) {
  corevideo::core::SourceBus bus;
  bus.add(std::make_shared<corevideo::core::TestPatternSource>("test:pattern"));          // kind "test"
  auto cam = std::make_shared<corevideo::core::CaptureDeviceSource>("capture:cam", 640, 360);  // kind "capture"
  cam->setLatest(bgraFrame("capture:cam", 640, 360, 1));
  bus.add(cam);

  const auto onlyCapture = [](const corevideo::core::SourceDescriptor& d) { return d.kind == "capture"; };
  auto r = bus.ingest(0, 1000, onlyCapture);
  ASSERT_EQ(r.video.size(), 1u);
  EXPECT_EQ(r.video[0].participantId, "capture:cam");

  // The unselected source was neither polled nor counted.
  auto snap = bus.snapshot(1000);
  for (const auto& s : snap) {
    if (s.descriptor.sourceId == "test:pattern") {
      EXPECT_EQ(s.counters.framesIngested, 0u);
      EXPECT_EQ(s.health, corevideo::core::SourceHealth::Warming);
    }
    if (s.descriptor.sourceId == "capture:cam") EXPECT_EQ(s.counters.framesIngested, 1u);
  }

  // The 2-arg overload still ingests everything.
  auto all = bus.ingest(0, 2000);
  EXPECT_EQ(all.video.size(), 2u);
}

TEST(MediaAssetSource, PollServesTheOwnersLatestFrameKeyedByAsset) {
  corevideo::core::MediaAssetSource src("media:logo-1", "still", 1920, 1080);
  EXPECT_EQ(src.descriptor().sourceId, "media:logo-1");
  EXPECT_EQ(src.descriptor().kind, "still");
  EXPECT_TRUE(src.descriptor().hasVideo);
  EXPECT_EQ(src.poll(0).health, corevideo::core::SourceHealth::Warming);
  src.setLatest(bgraFrame("media:logo-1", 1920, 1080, 3));
  auto t = src.poll(0);
  ASSERT_EQ(t.video.size(), 1u);
  EXPECT_EQ(t.video[0].frameId, 3);
  EXPECT_EQ(t.health, corevideo::core::SourceHealth::Producing);
}

// The media owner emits a frame for every REQUESTED key each tick (a paused
// clip keeps emitting its held frame); a key absent from the poll is no longer
// requested or has not decoded, and nothing is drawn for it today. So, like
// capture and unlike Zoom (#554), absent from the tick == removed. The two
// media kinds are independent: syncing "media" never touches "still" sources.
TEST(MediaBusRoster, MirrorsTheOwnersTickPerKindAndNeverTouchesOtherKinds) {
  corevideo::core::SourceBus bus;
  bus.add(std::make_shared<corevideo::core::ZoomParticipantSource>("16778240", 1280, 720));
  corevideo::core::syncMediaSources(bus, {bgraFrame("media:logo-1", 800, 200, 1)}, "still");
  corevideo::core::syncMediaSources(bus, {bgraFrame("media:clip-1", 1920, 1080, 1),
                                          bgraFrame("preview:media:clip-2", 1920, 1080, 1)}, "media");
  EXPECT_EQ(bus.sourceFor("media:logo-1")->descriptor().kind, "still");
  EXPECT_EQ(bus.sourceFor("media:clip-1")->descriptor().kind, "media");
  EXPECT_TRUE(bus.contains("preview:media:clip-2"));

  // clip-2's poster is no longer requested; the still and the Zoom source survive
  // a "media"-kind sync that omits them.
  corevideo::core::syncMediaSources(bus, {bgraFrame("media:clip-1", 1920, 1080, 2)}, "media");
  EXPECT_FALSE(bus.contains("preview:media:clip-2"));
  EXPECT_TRUE(bus.contains("media:clip-1"));
  EXPECT_TRUE(bus.contains("media:logo-1"));
  EXPECT_TRUE(bus.contains("16778240"));

  // An empty "still" tick removes stills only.
  corevideo::core::syncMediaSources(bus, {}, "still");
  EXPECT_FALSE(bus.contains("media:logo-1"));
  EXPECT_TRUE(bus.contains("media:clip-1"));
  EXPECT_TRUE(bus.contains("16778240"));

  // Kind-selected ingest yields exactly that kind.
  auto onlyMedia = bus.ingest(0, 1000, [](const corevideo::core::SourceDescriptor& d) { return d.kind == "media"; });
  ASSERT_EQ(onlyMedia.video.size(), 1u);
  EXPECT_EQ(onlyMedia.video[0].participantId, "media:clip-1");
}

TEST(SourceVideoIngress, LiveRosterKeepsRealZoomPixelsAndAppendsCaptureAndMedia) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("42", 7)}, {"42", "77"});
  corevideo::core::publishHeldCaptureFrame(bus, bgraFrame("capture:camera", 4, 4, 3));
  corevideo::core::syncMediaSources(bus, {bgraFrame("media:clip", 4, 4, 5)}, "media");
  corevideo::modules::VideoFrame missing;
  missing.participantId = "77";
  auto frames = corevideo::core::gatherSourceVideo(bus, nullptr,
      {missing, zoomFrame("42", 0)}, {}, true, 0, 1000);
  ASSERT_EQ(frames.size(), 4u);
  EXPECT_EQ(frames[0].participantId, "77");
  EXPECT_FALSE(frames[0].hasPixels());
  EXPECT_FALSE(frames[0].hasI420());
  EXPECT_EQ(frames[1].participantId, "42");
  EXPECT_EQ(frames[1].frameId, 7);
  EXPECT_TRUE(frames[1].hasI420());
  EXPECT_EQ(frames[2].participantId, "capture:camera");
  EXPECT_EQ(frames[3].participantId, "media:clip");
  corevideo::core::appendStillSourceVideo(bus,
      {bgraFrame("media:logo", 4, 4, 1)}, 0, 1000, frames);
  ASSERT_EQ(frames.size(), 5u);
  EXPECT_EQ(frames.back().participantId, "media:logo");
  corevideo::core::appendStillSourceVideo(bus, {}, 0, 1001, frames);
  EXPECT_FALSE(bus.contains("media:logo"));
}

TEST(SourceVideoIngress, CaptureDeliveryUsesTheSameBusMembershipAndEndSignal) {
  corevideo::core::SourceBus bus;
  corevideo::core::CaptureVideoToSourceBus consumer(bus);
  consumer.publish(bgraFrame("capture:camera", 4, 4, 2));
  ASSERT_TRUE(bus.contains("capture:camera"));
  auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {}, {}, false, 0, 100);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0].participantId, "capture:camera");
  consumer.end("capture:camera");
  EXPECT_FALSE(bus.contains("capture:camera"));
}

TEST(SourceVideoIngress, GpuOnlyCapturePreservesIdentityDimensionsAndLeaseUntilDisconnect) {
  corevideo::core::SourceBus bus;
  corevideo::core::CaptureVideoToSourceBus consumer(bus);
  corevideo::modules::VideoFrame frame;
  frame.participantId = "capture:gpu";
  frame.frameId = 91;
  frame.timestampMs = 1234;
  auto image = std::make_shared<corevideo::modules::GpuVideoFrame>();
  image->width = 2560;
  image->height = 1440;
  image->generation = 3;
  std::weak_ptr<const corevideo::modules::GpuVideoFrame> lease = image;
  frame.gpuPixels = std::move(image);
  consumer.publish(std::move(frame));
  {
    auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {}, {}, false, 0, 100);
    ASSERT_EQ(frames.size(), 1u);
    EXPECT_TRUE(frames[0].hasContent());
    EXPECT_FALSE(frames[0].hasPixels());
    EXPECT_FALSE(frames[0].hasI420());
    EXPECT_EQ(frames[0].frameId, 91);
    EXPECT_EQ(frames[0].timestampMs, 1234);
    EXPECT_EQ(frames[0].gpuPixels->generation, 3u);
    const auto status = bus.snapshot(100).front();
    EXPECT_EQ(status.descriptor.width, 2560);
    EXPECT_EQ(status.descriptor.height, 1440);
    EXPECT_EQ(status.health, corevideo::core::SourceHealth::Producing);
    consumer.end("capture:gpu");
    EXPECT_FALSE(bus.contains("capture:gpu"));
    EXPECT_FALSE(lease.expired()); // the admitted consumer still owns its image
  }
  EXPECT_TRUE(lease.expired());
}

TEST(SourceVideoIngress, SourceHealthIsAlwaysPublishedWithPolicyAndRealCounters) {
  corevideo::core::SourceBus bus;
  auto empty = corevideo::core::sourceHealthState(&bus, 100,
      [](const std::string&) { return corevideo::core::SourcePresentationPolicy{}; });
  ASSERT_TRUE(empty.isArray());
  EXPECT_TRUE(empty.asArray().empty());
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("42", 7)}, {"42"});
  bus.ingest(0, 100);
  auto state = corevideo::core::sourceHealthState(&bus, 100,
      [](const std::string&) { return corevideo::core::SourcePresentationPolicy{"cut", "Guest"}; });
  ASSERT_EQ(state.asArray().size(), 1u);
  const auto& source = state.asArray().front();
  EXPECT_EQ(source.getString("sourceId"), "42");
  EXPECT_EQ(source.getString("health"), "producing");
  EXPECT_EQ(source.getNumber("framesIngested"), 1);
  EXPECT_EQ(source.getString("dropoutPolicy"), "cut");
  EXPECT_EQ(source.getString("displayName"), "Guest");
}

// --- C03 Task 5: a zoom-share source survives the Zoom roster rebuild ---
namespace {
corevideo::modules::VideoFrame shareFrame(const std::string& key, int64_t frameId) {
  corevideo::modules::VideoFrame f;
  f.participantId = key;
  f.i420 = std::make_shared<const std::vector<uint8_t>>(1728 * 1116 * 3 / 2, 0xD0);
  f.i420Width = 1728; f.i420Height = 1116; f.frameId = frameId;
  return f;
}
corevideo::modules::VideoFrame rosterFrame(const std::string& id) {
  corevideo::modules::VideoFrame f;  // metadata-only roster entry, no pixels
  f.participantId = id;
  return f;
}
corevideo::modules::VideoFrame cameraFrame(const std::string& id, int64_t frameId) { return zoomFrame(id, frameId); }
const corevideo::modules::VideoFrame* findFrame(const std::vector<corevideo::modules::VideoFrame>& frames,
                                                const std::string& id) {
  for (const auto& f : frames) if (f.participantId == id) return &f;
  return nullptr;
}
bool hasContentFrame(const std::vector<corevideo::modules::VideoFrame>& frames, const std::string& id) {
  const auto* f = findFrame(frames, id);
  return f && f->hasContent();
}
const corevideo::modules::VideoFrame& frameFor(const std::vector<corevideo::modules::VideoFrame>& frames,
                                               const std::string& id) {
  return *findFrame(frames, id);
}
}  // namespace

TEST(ZoomShareBus, AShareFrameSurvivesTheZoomRosterRebuild) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr,
      {rosterFrame("42"), rosterFrame("43")}, {}, /*engineLive=*/true, 0, 100);
  EXPECT_TRUE(hasContentFrame(frames, "share:42"));
  EXPECT_EQ(frames.size(), 3u);  // two roster entries + the share
}
TEST(ZoomShareBus, AShareFrameIsAlsoGatheredWithNoEngineRoster) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {}, {}, /*engineLive=*/false, 0, 100);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_TRUE(hasContentFrame(frames, "share:42"));
}
TEST(ZoomShareBus, AnAbsentShareIsRemovedUnlessItIsTheKeptKey) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  corevideo::core::syncZoomShareSources(bus, {}, "share:42");
  EXPECT_TRUE(bus.contains("share:42"));
  corevideo::core::syncZoomShareSources(bus, {}, "");
  EXPECT_FALSE(bus.contains("share:42"));
}
TEST(ZoomShareBus, AKeptShareReEmitsTheSameFrameId) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  corevideo::core::syncZoomShareSources(bus, {}, "share:42");
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {}, {}, true, 0, 200);
  ASSERT_TRUE(hasContentFrame(frames, "share:42"));
  EXPECT_EQ(frameFor(frames, "share:42").frameId, 7);
}
TEST(ZoomShareBus, SyncNeverTouchesAZoomCameraSource) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomParticipantSources(bus, {cameraFrame("42", 1)}, {"42"});
  corevideo::core::syncZoomShareSources(bus, {}, "");
  EXPECT_TRUE(bus.contains("42"));
}
TEST(ZoomShareBus, TheSnapshotRowIsKindZoomShareAtTheSharesSize) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomShareSources(bus, {shareFrame("share:42", 7)}, "");
  const auto status = bus.snapshot(0);
  ASSERT_EQ(status.size(), 1u);
  EXPECT_EQ(status[0].descriptor.kind, "zoom-share");
  EXPECT_EQ(status[0].descriptor.width, 1728);
  EXPECT_EQ(status[0].descriptor.height, 1116);
}

// #1387: the gather keeps a kept guest's retained picture even when the engine's
// participant-video roster no longer lists them; anyone else absent from the
// roster is still dropped exactly as before.
TEST(SourceVideoIngress, AKeptZoomGuestSurvivesTheRosterMergeAndOthersDoNot) {
  corevideo::core::SourceBus bus;
  corevideo::core::syncZoomParticipantSources(bus, {zoomFrame("42", 7), zoomFrame("77", 3), zoomFrame("88", 4)},
                                             {"42", "77", "88"});
  corevideo::modules::VideoFrame roster42;
  roster42.participantId = "42";
  const auto frames = corevideo::core::gatherSourceVideo(bus, nullptr, {roster42}, {}, true, 0, 1000, {"77"});
  ASSERT_NE(findFrame(frames, "77"), nullptr) << "the held guest's picture was dropped by the roster merge";
  EXPECT_TRUE(findFrame(frames, "77")->hasI420());
  EXPECT_EQ(findFrame(frames, "77")->frameId, 3);
  EXPECT_EQ(findFrame(frames, "88"), nullptr) << "an unkept guest absent from the roster must still be dropped";
  ASSERT_NE(findFrame(frames, "42"), nullptr);
  EXPECT_EQ(std::count_if(frames.begin(), frames.end(), [](const auto& f) { return f.participantId == "77"; }), 1);
  // A kept guest already on the roster is not duplicated.
  const auto both = corevideo::core::gatherSourceVideo(bus, nullptr, {roster42}, {}, true, 0, 1000, {"42"});
  EXPECT_EQ(std::count_if(both.begin(), both.end(), [](const auto& f) { return f.participantId == "42"; }), 1);
}
