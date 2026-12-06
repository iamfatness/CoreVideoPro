#include "core/MediaCore.h"
#include "modules/AsyncEncoderSink.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <gtest/gtest.h>
#include <deque>
#include <future>
#include <thread>
#include <stdexcept>

namespace {
using namespace corevideo;
class BufferedCompositor final : public modules::ICompositor {
 public:
  std::string rendererName() const override { return "buffer-test"; }
  void configureProgramBuffer(int frames) override { depth = frames; }
  int programBufferFrames() const override { return depth; }
  // Default-constructed: exactly the base class's answer.
  modules::ProgramBufferDiagnostics programBufferDiagnostics() const override { return diagnostics; }
  modules::ProgramBufferDiagnostics diagnostics;
  modules::ProgramFrame render(const modules::CompositorRenderPlan& plan,
      const std::vector<modules::VideoFrame>&) override {
    lastSkipCpuReadback = plan.skipCpuReadback;
    if (!plan.skipCpuReadback) ++fullReadbackRenders;
    modules::ProgramFrame frame;
    frame.frameNumber = ++produced;
    frame.renderPlanId = plan.renderPlanId;
    frame.gpuComposed = true;
    if (stampsTakes) {  // Task 8: behave like the Metal buffer (programTick + the take stamp)
      frame.programTick = produced;
      frame.recordingTakeId = plan.programRecordingDerivative ? plan.recordingTakeId : 0;
      frame.recordingOrdinal = frame.recordingTakeId ? plan.recordingOrdinal : 0;
      rendered.push_back(frame);
    }
    return frame;
  }
  bool stampsTakes = false;
  std::deque<modules::ProgramFrame> rendered;  // composed, not yet delivered (stampsTakes)
  bool latestDeliveredProgramFrame(modules::ProgramFrame& out) const override {
    if (!latest.frameNumber) return false;
    out = latest;
    return true;
  }
  bool takeDeliveredProgramFrame(modules::ProgramFrame& out, int) override {
    if (packets.empty()) return false;
    out = packets.front(); packets.pop_front(); return true;
  }
  bool takeVcamNv12Shared(std::shared_ptr<const std::vector<uint8_t>>&, int&, int&) override {
    ++legacyTapReads; return false;
  }
  int depth = 0, produced = 0, legacyTapReads = 0, fullReadbackRenders = 0;
  bool lastSkipCpuReadback = false;
  modules::ProgramFrame latest;
  std::deque<modules::ProgramFrame> packets;
};
class BufferEncoder final : public modules::IEncoderSink {
 public:
  void configureRecording(const modules::RecordingSessionRequest& request) override { requests.push_back(request); }
  modules::OutputSession start(const std::vector<std::string>&, const std::vector<std::string>&) override {
    events.push_back("start");
    return {};
  }
  void submit(const modules::ProgramFrame& frame) override {
    frames.push_back(frame);
    events.push_back("frame:" + std::to_string(frame.deliverySequence));
  }
  void stopRecording() override { events.push_back("stop"); }
  modules::OutputSession session() const override { return reported; }
  std::vector<std::string> events;  // Task 8: submits and Stop barriers, in order
  std::vector<modules::ProgramFrame> frames;
  std::vector<modules::RecordingSessionRequest> requests;
  modules::OutputSession reported;  // what the recorder says it wrote and lost (Task 8)
};
class BufferSender final : public modules::IOutputSender {
 public:
  modules::OutputSenderSession sync(const std::vector<std::string>& destinations,
      const modules::ProgramFrame* frame, double, const std::vector<modules::OutputDestinationSettings>&,
      const std::vector<float>*, int, int) override {
    last = destinations;
    if (frame) retainedFrame = *frame;
    ++calls;
    return {};
  }
  modules::OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  modules::OutputSenderSession recover(const std::string&, double, const std::string&) override { return {}; }
  modules::OutputSenderSession session() const override { return {}; }
  std::vector<std::string> last;
  std::optional<modules::ProgramFrame> retainedFrame;
  int calls = 0;
};
// #535 slice 3b: scheduled content time no longer reaches a media MODULE (the
// decoder runs on its own worker, on its own clock). It reaches the SOURCE BUS
// poll, which is where the frame due at that instant is selected — so that is
// what this records.
class PresentationTimeSource final : public corevideo::core::ISource {
 public:
  PresentationTimeSource() {
    descriptor_.sourceId = "media:presentation-probe";
    descriptor_.kind = "media";
    descriptor_.width = 16;
    descriptor_.height = 9;
    descriptor_.pixelFormat = "bgra";
    descriptor_.hasVideo = true;
  }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t timestamp100ns) override {
    selectedTimes.push_back(timestamp100ns);
    corevideo::core::SourceTick tick;
    tick.health = corevideo::core::SourceHealth::Warming;
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }
  std::vector<int64_t> selectedTimes;

 private:
  corevideo::core::SourceDescriptor descriptor_;
};
}

TEST(ProgramBufferIntegration, MediaSelectionUsesScheduledContentTime) {
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  auto source = std::make_shared<PresentationTimeSource>();
  auto* observed = source.get();
  core.addSourceForTest(source);
  observed->selectedTimes.clear();
  core.renderDisplayTick(0, 10'000'000'000);
  core.renderDisplayTick(1, 10'000'000'000);
  core.renderDisplayTick(60, 10'000'000'000);
  ASSERT_EQ(observed->selectedTimes.size(), 3u);
  EXPECT_EQ(observed->selectedTimes[0], 100000000);
  EXPECT_EQ(observed->selectedTimes[1], 100166666);
  EXPECT_EQ(observed->selectedTimes[2], 110000000);
}

TEST(ProgramBufferIntegration, ProgramAttributionAdvancesOnlyOnDelivery) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto* buffer = compositor.get();
  modules.compositor = std::move(compositor);
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  core.renderDisplayTick();
  EXPECT_EQ(core.sessionState().getNumber("programFrameCount"), 0);
  auto plan = std::make_shared<corevideo::modules::CompositorRenderPlan>();
  plan->sceneId = "actually-delivered";
  buffer->latest.frameNumber = 7;
  buffer->latest.deliverySequence = 1;
  buffer->latest.renderPlanEvidence = plan;
  core.renderDisplayTick();
  const auto snapshot = core.sessionState();
  EXPECT_EQ(snapshot.getNumber("programFrameCount"), 7);
  ASSERT_NE(snapshot.get("programFrame"), nullptr);
  EXPECT_EQ(snapshot.get("programFrame")->getString("sceneId"), "actually-delivered");
}

TEST(ProgramBufferIntegration, OutputPreservesPacketPixelsAndScheduledTimestamp) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto* buffer = compositor.get();
  auto encoder = std::make_unique<BufferEncoder>();
  auto* recorded = encoder.get();
  modules.compositor = std::move(compositor);
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"recording"}}});
  core.renderDisplayTick();
  EXPECT_TRUE(buffer->lastSkipCpuReadback);
  corevideo::modules::ProgramFrame packet;
  packet.frameNumber = 41; packet.deliverySequence = 1;
  packet.timelineTimestamp100ns = 987654;
  packet.programNv12Width = 2; packet.programNv12Height = 2;
  packet.programNv12Shared = std::make_shared<const std::vector<uint8_t>>(6, 42);
  buffer->packets.push_back(packet);
  std::mutex coreMutex;
  core.renderVideoOutputTick(coreMutex);
  ASSERT_EQ(recorded->frames.size(), 1u);
  EXPECT_EQ(recorded->frames.front().frameNumber, 41);
  EXPECT_EQ(recorded->frames.front().timelineTimestamp100ns, 987654);
  EXPECT_EQ(recorded->frames.front().programNv12Shared, packet.programNv12Shared);
  EXPECT_EQ(buffer->legacyTapReads, 0);
  core.renderVideoOutputTick(coreMutex);
  EXPECT_EQ(recorded->frames.size(), 1u);
}

TEST(ProgramBufferIntegration, StopPropagatesWithoutNewFrameOrRenderLock) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<BufferedCompositor>();
  modules.encoder = std::make_unique<BufferEncoder>();
  auto sender = std::make_unique<BufferSender>();
  auto* observed = sender.get();
  modules.outputSender = std::move(sender);
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"rtmp"}}});
  std::mutex coreMutex;
  core.renderVideoOutputTick(coreMutex);
  ASSERT_EQ(observed->last.size(), 1u);
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{}}});
  std::unique_lock<std::mutex> renderHold(coreMutex);
  auto delivery = std::async(std::launch::async, [&] { core.renderVideoOutputTick(coreMutex); });
  const bool unblocked = delivery.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready;
  renderHold.unlock();
  delivery.get();
  EXPECT_TRUE(unblocked);
  EXPECT_TRUE(observed->last.empty());
  EXPECT_EQ(observed->calls, 2);
}

TEST(ProgramBufferIntegration, RecordingCaptureEpochSurvivesSettingsAndRepeatedStart) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<BufferedCompositor>();
  auto encoder = std::make_unique<BufferEncoder>();
  auto* recorded = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  const corevideo::rpc::Json start = corevideo::rpc::Json::Object{
      {"type", "start-recording-session"}, {"sessionId", "capture-epoch-test"}};
  (void)core.applyCommand(start);
  ASSERT_FALSE(recorded->requests.empty());
  const auto epoch = recorded->requests.back().captureEpoch100ns;
  EXPECT_TRUE(epoch > 0);
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "set-recording-targets"}, {"quality", "high"}});
  EXPECT_EQ(recorded->requests.back().captureEpoch100ns, epoch);
  const auto configurations = recorded->requests.size();
  (void)core.applyCommand(start);
  EXPECT_EQ(recorded->requests.size(), configurations);
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "stop-recording-session"}});
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
  (void)core.applyCommand(start);
  EXPECT_TRUE(recorded->requests.back().captureEpoch100ns > epoch);
}

namespace {
// A Zoom source that hands the render gather one decoded I420 frame per selected
// ISO participant, advancing frameId every poll so nothing downstream can dedup
// the difference away.
class IsoZoomSource final : public corevideo::core::ISource {
 public:
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override {
    ++frameId;
    corevideo::core::SourceTick tick;
    tick.health = corevideo::core::SourceHealth::Producing;
    for (const auto& participantId : participants) {
      corevideo::modules::VideoFrame frame;
      frame.participantId = participantId;
      frame.width = frame.height = 2;
      frame.i420Width = frame.i420Height = 2;
      frame.i420 = std::make_shared<const std::vector<uint8_t>>(6, 128);
      frame.frameId = frameId;
      tick.video.push_back(std::move(frame));
    }
    return tick;
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }
  std::vector<std::string> participants{"host", "guest"};
  int64_t frameId = 0;

 private:
  corevideo::core::SourceDescriptor descriptor_{[] {
    corevideo::core::SourceDescriptor descriptor;
    descriptor.sourceId = "iso-zoom";
    descriptor.kind = "zoom-slate";
    descriptor.hasVideo = true;
    return descriptor;
  }()};
};

// Counts which submit boundary each kind of media crossed. The point of the ISO
// cadence test is WHERE the submit happened, so nothing here inspects pixels.
class IsoCountingEncoder final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest&) override {}
  corevideo::modules::OutputSession start(
      const std::vector<std::string>& destinations, const std::vector<std::string>&) override {
    if (std::find(destinations.begin(), destinations.end(), "recording") != destinations.end()) {
      session_.recordingStatus = "recording";
    }
    session_.active = true;
    session_.destinations = destinations;
    return session_;
  }
  void submit(const corevideo::modules::ProgramFrame&) override { ++programSubmits; }
  void submitIsoVideo(const std::vector<corevideo::modules::IsoSourceVideoFrame>& sources) override {
    ++isoSubmits;
    isoFramesSubmitted += sources.size();
    for (const auto& source : sources) {
      lastTimestamps100ns.push_back(source.timelineTimestamp100ns);
    }
  }
  corevideo::modules::OutputSession session() const override { return session_; }
  // The arming commands run synchronously on the direct/test path (applyCommands
  // ticks), so the counters must start from the first tick under test, not from
  // whatever setup already pushed through.
  void reset() {
    programSubmits = 0;
    isoSubmits = 0;
    isoFramesSubmitted = 0;
    lastTimestamps100ns.clear();
  }
  int programSubmits = 0;
  int isoSubmits = 0;
  size_t isoFramesSubmitted = 0;
  std::vector<int64_t> lastTimestamps100ns;

 private:
  corevideo::modules::OutputSession session_;
};

struct IsoCadenceRig {
  std::unique_ptr<corevideo::core::MediaCore> core;
  IsoCountingEncoder* encoder = nullptr;
};

IsoCadenceRig makeRecordingIsoRig() {
  auto modules = corevideo::modules::createStubModules();
  auto encoder = std::make_unique<IsoCountingEncoder>();
  IsoCadenceRig rig;
  rig.encoder = encoder.get();
  modules.encoder = std::move(encoder);
  rig.core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
  rig.core->useZoomSourcesForTest({std::make_shared<IsoZoomSource>()});
  const corevideo::rpc::Json isoIds =
      corevideo::rpc::Json::Array{std::string("zoom:host"), std::string("zoom:guest")};
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{
      {"type", "set-recording-targets"},
      {"targetFolder", "Recordings/CoreVideo Pro/tests"},
      {"filenamePrefix", "iso-cadence"},
      {"format", "mp4"},
      {"isoSourceIds", isoIds}});
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-recording-session"}, {"sessionId", "iso-cadence"}, {"isoSourceIds", isoIds}});
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{std::string("recording")}},
      {"isoSourceIds", isoIds}});
  return rig;
}
}  // namespace

// S1/ISO-1 (cadence): ISO video is submitted by its OWN signalled worker, driven
// by ISO frame ARRIVAL — not by the Program video tick and not by the 20ms audio
// grid. It rode the Program tick before this, gated on `programSubmitted`, which
// made a second free-running 60Hz clock sample a 60Hz producer: measured 50.1-52.9
// fps of ISO for a ~60fps source, 45.2 for a ~240fps one (NON-MONOTONIC), with
// 15-22% of submissions rejected as duplicates. This asserts WHERE the submit
// happens and that it is arrival-driven, not how it is implemented.
TEST(ProgramBufferIntegration, IsoVideoIsSubmittedByItsOwnArrivalDrivenWorker) {
  auto rig = makeRecordingIsoRig();
  auto& core = *rig.core;
  core.setVideoOutputTickRunning(true);
  std::mutex coreMutex;
  // The arming commands tick the render path synchronously on the direct/test
  // path, so drain whatever they already queued before counting.
  core.renderIsoVideoTick();
  rig.encoder->reset();

  core.renderDisplayTick();
  const int programBefore = rig.encoder->programSubmits;
  core.renderAudioOutputTick(coreMutex);
  EXPECT_EQ(rig.encoder->isoSubmits, 0)
      << "the 20ms audio grid must not sample ISO video while the ISO worker owns it";
  EXPECT_EQ(rig.encoder->programSubmits, programBefore)
      << "Program is already owned by the video tick; the audio worker must not submit it either";

  core.renderVideoOutputTick(coreMutex);
  EXPECT_EQ(rig.encoder->isoSubmits, 0)
      << "the PROGRAM video tick must not carry ISO: that coupling is the sampling bug";
  EXPECT_EQ(rig.encoder->programSubmits, programBefore + 1)
      << "Program keeps reserved priority and is unaffected";

  core.renderIsoVideoTick();
  EXPECT_EQ(rig.encoder->isoSubmits, 1) << "the ISO worker carries ISO video";
  EXPECT_EQ(rig.encoder->isoFramesSubmitted, 2u) << "both selected ISO sources ride the same drain";
  for (const auto stamp : rig.encoder->lastTimestamps100ns) {
    EXPECT_GT(stamp, 0) << "every ISO frame must carry the arrival timeline stamp";
  }

  // Nothing new rendered: the drain has nothing to do, and must not resubmit a
  // held frame (that would put the sink's dedup in charge of correctness again).
  core.renderIsoVideoTick();
  EXPECT_EQ(rig.encoder->isoSubmits, 1) << "no new ISO frame means no new ISO submit";
}

// THE POINT OF THE WHOLE FIX: ISO does not SAMPLE, it DRAINS. Renders that happen
// between two drains must all reach the encoder — otherwise a source faster than
// the drain silently loses frames, which is exactly what the Program-paced version
// did (and why a ~240fps source wrote FEWER stem frames than a ~30fps one).
TEST(ProgramBufferIntegration, IsoVideoDrainsEveryRenderedFrameNotJustTheLatest) {
  auto rig = makeRecordingIsoRig();
  auto& core = *rig.core;
  core.setVideoOutputTickRunning(true);
  std::mutex coreMutex;
  core.renderIsoVideoTick();
  rig.encoder->reset();

  // Deliberately at the per-source pending cap (kMaxPendingIsoFramesPerSource):
  // everything queued between two drains must survive, right up to the bound.
  constexpr int kRenders = 4;
  for (int i = 0; i < kRenders; ++i) {
    core.renderDisplayTick();
  }
  core.renderIsoVideoTick();
  EXPECT_EQ(rig.encoder->isoFramesSubmitted, static_cast<size_t>(kRenders) * 2u)
      << "every distinct frame from every render must be drained, not just the last";
  // Distinct arrival stamps, so the writers can space them on the timeline
  // rather than colliding on one instant.
  std::set<int64_t> stamps(rig.encoder->lastTimestamps100ns.begin(),
                           rig.encoder->lastTimestamps100ns.end());
  EXPECT_GE(stamps.size(), 2u) << "frames from different renders must not share one stamp";
}

// The direct/test path (no video tick) must keep working exactly as before:
// videoOutputTickRunning_ is set true unconditionally in any real run, but the
// guard exists so single-threaded callers still get Program AND ISO out.
TEST(ProgramBufferIntegration, IsoVideoStillRidesTheAudioWorkerWithNoVideoTick) {
  auto rig = makeRecordingIsoRig();
  auto& core = *rig.core;
  std::mutex coreMutex;
  rig.encoder->reset();
  core.renderDisplayTick();
  core.renderAudioOutputTick(coreMutex);
  EXPECT_EQ(rig.encoder->isoSubmits, 1)
      << "with no video tick running the audio worker owns both Program and ISO";
  EXPECT_EQ(rig.encoder->isoFramesSubmitted, 2u);
  EXPECT_GT(rig.encoder->programSubmits, 0);
}

namespace {
std::set<std::string> keysOf(const corevideo::rpc::Json& node) {
  std::set<std::string> keys;
  for (const auto& [key, value] : node.asObject()) keys.insert(key);
  return keys;
}
// The programBuffer node's key set before Task 7 (the D3D11 / unsupported shape).
const std::set<std::string> kPreTask7ProgramBufferKeys{
    "requestedFrames", "activeFrames", "generation", "status", "capacity", "occupancy",
    "produced", "delivered", "underruns", "overflows", "gpuNotReady", "deadlineMisses",
    "prepared", "lastQueueWaitMs", "maxQueueWaitMs", "lastPreparationMs", "maxPreparationMs",
    "displayUnconsumed", "displayBusy", "outputSequenceGaps", "displayPresentationVerified",
    "destinationCompletionVerified"};
}  // namespace

// Task 7: the Metal buffer's miss-reason telemetry reaches sessionState()
// additively; every pre-existing key keeps its value.
TEST(ProgramBufferIntegration, DiagnosticsPublishMissReasonsAdditively) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto& d = compositor->diagnostics;
  d.status = "running";
  d.underruns = 7;
  d.deadlineMisses = 4;
  d.telemetryMeasured = true;
  d.missGpuLate = 2;
  d.missNeverProduced = 5;
  d.firstMissSlot = 3;
  d.firstMissReason = "neverProduced";
  d.latestMissSlot = 41;
  d.latestMissReason = "gpuLate";
  d.slotBytes = 8'294'400;
  modules.compositor = std::move(compositor);
  corevideo::core::MediaCore core(std::move(modules));
  const auto snapshot = core.sessionState();
  const auto* buffer = snapshot.get("programBuffer");
  ASSERT_NE(buffer, nullptr);
  const auto* misses = buffer->get("misses");
  ASSERT_NE(misses, nullptr);
  EXPECT_EQ(misses->getNumber("gpuLate", -1), 2);
  EXPECT_EQ(misses->getNumber("neverProduced", -1), 5);
  EXPECT_EQ(keysOf(*misses), (std::set<std::string>{"neverProduced", "gpuLate", "completionPending",
                                                     "preparationLate", "publicationLate", "noCapacity",
                                                     "generationChange", "hostSleep", "failed"}));
  EXPECT_EQ(misses->getNumber("hostSleep", -1), 0);
  const auto* latest = buffer->get("latestMiss");
  ASSERT_NE(latest, nullptr);
  ASSERT_TRUE(latest->isObject());
  EXPECT_EQ(latest->getNumber("slot", -1), 41);
  EXPECT_EQ(latest->getString("reason"), "gpuLate");
  const auto* first = buffer->get("firstMiss");
  ASSERT_NE(first, nullptr);
  ASSERT_TRUE(first->isObject());
  EXPECT_EQ(first->getNumber("slot", -1), 3);
  EXPECT_EQ(first->getString("reason"), "neverProduced");
  EXPECT_EQ(buffer->getNumber("slotBytes", -1), 8294400);
  ASSERT_NE(buffer->get("realtimePolicyApplied"), nullptr);
  EXPECT_TRUE(buffer->get("realtimePolicyApplied")->isBool());
  EXPECT_FALSE(buffer->get("realtimePolicyApplied")->asBool(true));
  // Wake lateness not measured (no deadline wake yet, or no buffer since a
  // failed preparation): published as null, never as a healthy-looking 0.
  const auto* wake = buffer->get("wakeLateness");
  ASSERT_NE(wake, nullptr);
  ASSERT_TRUE(wake->isObject());
  ASSERT_NE(wake->get("p99Ms"), nullptr);
  ASSERT_NE(wake->get("maxMs"), nullptr);
  EXPECT_TRUE(wake->get("p99Ms")->isNull());
  EXPECT_TRUE(wake->get("maxMs")->isNull());
  // Every pre-existing key is still there with its value.
  for (const auto& key : kPreTask7ProgramBufferKeys) EXPECT_NE(buffer->get(key), nullptr) << key;
  EXPECT_EQ(buffer->getString("status"), "running");
  EXPECT_EQ(buffer->getNumber("underruns", -1), 7);
  EXPECT_EQ(buffer->getNumber("deadlineMisses", -1), 4);
  ASSERT_NE(buffer->get("displayPresentationVerified"), nullptr);
  EXPECT_FALSE(buffer->get("displayPresentationVerified")->asBool(true));
}

// A measured wake lateness is published as numbers.
TEST(ProgramBufferIntegration, MeasuredWakeLatenessIsPublishedAsNumbers) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto& d = compositor->diagnostics;
  d.status = "running";
  d.telemetryMeasured = true;
  d.wakeLatenessMeasured = true;
  d.wakeLatenessP99Ms = 0.25;
  d.wakeLatenessMaxMs = 1.5;
  modules.compositor = std::move(compositor);
  corevideo::core::MediaCore core(std::move(modules));
  const auto snapshot = core.sessionState();
  const auto* wake = snapshot.get("programBuffer")->get("wakeLateness");
  ASSERT_NE(wake, nullptr);
  EXPECT_EQ(wake->getNumber("p99Ms", -1), 0.25);
  EXPECT_EQ(wake->getNumber("maxMs", -1), 1.5);
  // No miss yet: there is no miss to name, so the records are null, not slot -1.
  ASSERT_NE(snapshot.get("programBuffer")->get("firstMiss"), nullptr);
  EXPECT_TRUE(snapshot.get("programBuffer")->get("firstMiss")->isNull());
  EXPECT_TRUE(snapshot.get("programBuffer")->get("latestMiss")->isNull());
}

// Review round 1 (R-B5): the Stage 2 monitor and render-thread evidence is
// published under programBuffer only when measured, as numbers, and the PGM
// cell's age is null (never 0) until a pass drew a picture.
TEST(ProgramBufferIntegration, MeasuredStageTwoEvidenceIsPublishedAndAnAbsentCellAgeIsNull) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto* buffer = compositor.get();
  auto& d = compositor->diagnostics;
  d.status = "running";
  d.telemetryMeasured = true;
  d.monitorPassesSkippedMultiview = 5;
  d.monitorPassesSkippedPreview = 6;
  d.monitorPassesSkippedSheet = 7;
  d.renderThreadGpuWaits = 0;
  d.renderPassesSkippedNoInflightUntimed = 1;
  d.renderPassesSkippedNoInflightRefused = 2;
  d.renderPassesSkippedNoInflightGenerationChange = 3;
  d.scratchUploads = 11;
  d.recordingPoolExhausted = 12;  // Stage 2 Task 8
  d.displayBusy = 4;
  d.displayExportBusy = 4;
  d.monitorReadBusy = 8;
  d.displayExportTimeouts = 1;
  d.leaseOverReleases = 0;
  modules.compositor = std::move(compositor);
  corevideo::core::MediaCore core(std::move(modules));
  auto snapshot = core.sessionState();
  const auto* node = snapshot.get("programBuffer");
  ASSERT_NE(node, nullptr);
  const auto* skipped = node->get("monitorPassesSkipped");
  ASSERT_NE(skipped, nullptr);
  EXPECT_EQ(keysOf(*skipped), (std::set<std::string>{"multiview", "preview", "sheet"}));
  EXPECT_EQ(skipped->getNumber("multiview", -1), 5);
  EXPECT_EQ(skipped->getNumber("preview", -1), 6);
  EXPECT_EQ(skipped->getNumber("sheet", -1), 7);
  ASSERT_NE(node->get("renderThreadGpuWaits"), nullptr);
  EXPECT_EQ(node->getNumber("renderThreadGpuWaits", -1), 0) << "a measured 0 is a number";
  const auto* noInflight = node->get("renderPassesSkippedNoInflight");
  ASSERT_NE(noInflight, nullptr);
  EXPECT_EQ(keysOf(*noInflight), (std::set<std::string>{"untimed", "refused", "generationChange"}));
  EXPECT_EQ(noInflight->getNumber("untimed", -1), 1);
  EXPECT_EQ(noInflight->getNumber("refused", -1), 2);
  EXPECT_EQ(noInflight->getNumber("generationChange", -1), 3);
  EXPECT_EQ(node->getNumber("scratchUploads", -1), 11);
  EXPECT_EQ(node->getNumber("recordingPoolExhausted", -1), 12);
  EXPECT_EQ(node->getNumber("displayExportBusy", -1), 4);
  EXPECT_EQ(node->getNumber("monitorReadBusy", -1), 8);
  EXPECT_EQ(node->getNumber("displayExportTimeouts", -1), 1);
  ASSERT_NE(node->get("leaseOverReleases"), nullptr);
  EXPECT_EQ(node->getNumber("leaseOverReleases", -1), 0);
  ASSERT_NE(node->get("pgmCellAgeMs"), nullptr);
  EXPECT_TRUE(node->get("pgmCellAgeMs")->isNull()) << "no cell picture yet: null, never 0";
  buffer->diagnostics.pgmCellAgeMeasured = true;
  buffer->diagnostics.pgmCellAgeMs = 0.0;
  snapshot = core.sessionState();
  ASSERT_NE(snapshot.get("programBuffer")->get("pgmCellAgeMs"), nullptr);
  EXPECT_FALSE(snapshot.get("programBuffer")->get("pgmCellAgeMs")->isNull());
  EXPECT_EQ(snapshot.get("programBuffer")->getNumber("pgmCellAgeMs", -1), 0.0) << "a measured 0 ms is a number";
}

// Review round 1 (R-B3): the buffered render path never asks the compositor
// for the blocking readback (its GPU wait would land on the render thread).
// Two facts make that true, pinned here so a future caller cannot reintroduce
// the wait silently: (1) a display tick sets skipCpuReadback whenever the
// buffer is configured, recording or not (MediaCore renderTick); (2) the
// command-path full ticks (applyCommands, start-program-output,
// start-recording-session, sync-participant-audio-mix) render only while no
// live worker runs, and the buffer is configured only by the live worker.
TEST(ProgramBufferIntegration, BufferedRendersNeverAskForTheBlockingReadback) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto* buffer = compositor.get();
  modules.compositor = std::move(compositor);
  modules.encoder = std::make_unique<BufferEncoder>();
  corevideo::core::MediaCore core(std::move(modules));
  EXPECT_EQ(buffer->depth, 0) << "nothing configures the buffer before the live worker";
  core.enableAudioOutputWorker();
  ASSERT_GT(buffer->depth, 0) << "the live worker configures it";
  const int rendersBefore = buffer->produced;
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"recording"}}});
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "pin"}});
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "sync-participant-audio-mix"}});
  (void)core.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "set-recording-targets"}, {"quality", "high"}}}, 100.0);
  EXPECT_EQ(buffer->produced, rendersBefore) << "a command rendered on the command path while the worker runs";
  for (int i = 0; i < 3; ++i) core.renderDisplayTick();
  EXPECT_EQ(buffer->produced, rendersBefore + 3);
  EXPECT_EQ(buffer->fullReadbackRenders, 0) << "a buffered render asked for the blocking readback";
}

// D3D11 and the gated-off Metal path do not measure miss reasons: their
// programBuffer node keeps exactly its pre-Task-7 key set (absent, not zero).
TEST(ProgramBufferIntegration, UnmeasuredTelemetryKeepsThePreviousNodeShape) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  compositor->diagnostics.status = "running";
  compositor->diagnostics.underruns = 3;
  // Review round 1 (R-B5): the Stage 2 fields set, but not measured (what a
  // producer that does not measure them would leave): still not one new key.
  auto& d = compositor->diagnostics;
  d.monitorPassesSkippedPreview = 4;
  d.renderThreadGpuWaits = 2;
  d.renderPassesSkippedNoInflightRefused = 1;
  d.scratchUploads = 9;
  d.pgmCellAgeMeasured = true;
  d.pgmCellAgeMs = 12.5;
  d.displayExportBusy = 3;
  d.monitorReadBusy = 3;
  d.displayExportTimeouts = 1;
  d.leaseOverReleases = 1;
  modules.compositor = std::move(compositor);
  corevideo::core::MediaCore core(std::move(modules));
  const auto snapshot = core.sessionState();
  const auto* buffer = snapshot.get("programBuffer");
  ASSERT_NE(buffer, nullptr);
  EXPECT_EQ(keysOf(*buffer), kPreTask7ProgramBufferKeys);
  EXPECT_EQ(buffer->getNumber("underruns", -1), 3);
}

// ---- macOS Stage 2 Task 7: the per-output ledger and honest nulls ----------
namespace {
struct LedgerRig {
  std::unique_ptr<corevideo::core::MediaCore> core;
  BufferedCompositor* buffer = nullptr;
  BufferEncoder* encoder = nullptr;
  BufferSender* sender = nullptr;
};
LedgerRig makeLedgerRig(bool telemetryMeasured) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto encoder = std::make_unique<BufferEncoder>();
  LedgerRig rig;
  rig.buffer = compositor.get();
  rig.encoder = encoder.get();
  rig.buffer->diagnostics.status = "running";
  rig.buffer->diagnostics.telemetryMeasured = telemetryMeasured;
  modules.compositor = std::move(compositor);
  modules.encoder = std::move(encoder);
  auto sender = std::make_unique<BufferSender>();
  rig.sender = sender.get();
  modules.outputSender = std::move(sender);
  rig.core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
  rig.core->enableAudioOutputWorker();
  return rig;
}
void deliverThree(LedgerRig& rig) {
  const std::int64_t timeline[] = {10'700'000, 10'866'666, 11'033'333};
  std::mutex coreMutex;
  for (std::int64_t s = 1; s <= 3; ++s) {
    corevideo::modules::ProgramFrame packet;
    packet.frameNumber = 40 + s;
    packet.deliverySequence = s;
    packet.recordingTakeId = 1;  // Task 8: composed for the first take
    packet.timelineTimestamp100ns = timeline[s - 1];
    rig.buffer->packets.push_back(packet);
    rig.core->renderVideoOutputTick(coreMutex);
  }
}
void startRecording(LedgerRig& rig) {
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-recording-session"}, {"sessionId", "ledger-test"}});
}
const corevideo::rpc::Json* outputRow(const corevideo::rpc::Json& outputs, const std::string& id) {
  for (const auto& row : outputs.asArray())
    if (row.getString("id") == id) return &row;
  return nullptr;
}
std::set<std::string> outputIds(const corevideo::rpc::Json& outputs) {
  std::set<std::string> ids;
  for (const auto& row : outputs.asArray()) ids.insert(row.getString("id"));
  return ids;
}
const std::set<std::string> kOutputRowKeys{"id", "enabled", "eligible", "accepted", "completed", "missedDeadline",
                                           "drops", "maxLatenessMs", "firstFailure", "lastSequence", "inFlight",
                                           "completionEvidence"};
const std::set<std::string> kDropKeys{"noPicture", "poolExhausted", "consumerQueueFull", "consumerNotReady",
                                      "encoderBusy", "appendFailed", "pacerRejected", "retired"};
}  // namespace

// D3D11 (telemetry not measured): delivering frames with recording on adds no
// key, and displayUnconsumed stays the number D3D11 measures.
TEST(ProgramBufferIntegration, OutputsAreAbsentUnlessTelemetryIsMeasured) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ false);
  startRecording(rig);
  deliverThree(rig);
  ASSERT_EQ(rig.encoder->frames.size(), 3u);
  const auto snapshot = rig.core->sessionState();
  const auto* buffer = snapshot.get("programBuffer");
  ASSERT_NE(buffer, nullptr);
  EXPECT_EQ(buffer->get("outputs"), nullptr);
  EXPECT_EQ(buffer->get("displayExported"), nullptr);
  EXPECT_EQ(buffer->get("displayExportFailures"), nullptr);
  EXPECT_EQ(keysOf(*buffer), kPreTask7ProgramBufferKeys);
  ASSERT_NE(buffer->get("displayUnconsumed"), nullptr);
  ASSERT_TRUE(buffer->get("displayUnconsumed")->isNumber());
  EXPECT_EQ(buffer->getNumber("displayUnconsumed", -1), 0);
  for (const auto* key : {"prepared", "lastPreparationMs", "maxPreparationMs", "lastQueueWaitMs", "maxQueueWaitMs"}) {
    ASSERT_NE(buffer->get(key), nullptr) << key;
    EXPECT_TRUE(buffer->get(key)->isNumber()) << key;
  }
}

// Metal (telemetry measured): the recording row counts the frames the buffer
// delivered and the encoder accepted; nothing unmeasured is published as 0.
TEST(ProgramBufferIntegration, OutputsRowFollowsDeliveredFramesWhileRecording) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  auto& d = rig.buffer->diagnostics;
  d.displayUnconsumedMeasured = false;
  d.preparationMeasured = false;
  d.queueWaitMeasured = false;
  d.delivered = 3;
  d.displayOffered = 3;
  d.displayExported = 2;
  d.displayBusy = 1;
  d.displayExportFailures = 0;
  startRecording(rig);
  deliverThree(rig);
  ASSERT_EQ(rig.encoder->frames.size(), 3u);
  const auto snapshot = rig.core->sessionState();
  const auto* buffer = snapshot.get("programBuffer");
  ASSERT_NE(buffer, nullptr);
  for (const auto& key : kPreTask7ProgramBufferKeys) EXPECT_NE(buffer->get(key), nullptr) << key;
  ASSERT_NE(buffer->get("displayUnconsumed"), nullptr);
  EXPECT_TRUE(buffer->get("displayUnconsumed")->isNull()) << "Metal cannot see the shell consume: null, never 0";
  // Review round 2 (D): the flag is published explicitly, so a judge never infers it.
  ASSERT_NE(buffer->get("displayUnconsumedMeasured"), nullptr);
  ASSERT_TRUE(buffer->get("displayUnconsumedMeasured")->isBool());
  EXPECT_FALSE(buffer->get("displayUnconsumedMeasured")->asBool(true));
  for (const auto* key : {"prepared", "lastPreparationMs", "maxPreparationMs", "lastQueueWaitMs", "maxQueueWaitMs"}) {
    ASSERT_NE(buffer->get(key), nullptr) << key;
    EXPECT_TRUE(buffer->get(key)->isNull()) << key;
  }
  EXPECT_EQ(buffer->getNumber("displayExported", -1), 2);
  EXPECT_EQ(buffer->getNumber("displayExportFailures", -1), 0);
  const auto* outputs = buffer->get("outputs");
  ASSERT_NE(outputs, nullptr);
  ASSERT_TRUE(outputs->isArray());
  EXPECT_EQ(outputIds(*outputs), (std::set<std::string>{"recording", "display", "multiviewPgm"}));
  const auto* recording = outputRow(*outputs, "recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(keysOf(*recording), kOutputRowKeys);
  EXPECT_TRUE(recording->get("enabled")->asBool(false));
  EXPECT_EQ(recording->getNumber("eligible", -1), 3);
  EXPECT_EQ(recording->getNumber("accepted", -1), 3);
  EXPECT_EQ(recording->getNumber("lastSequence", -1), 3);
  ASSERT_NE(recording->get("completed"), nullptr);
  EXPECT_TRUE(recording->get("completed")->isNull());
  ASSERT_NE(recording->get("inFlight"), nullptr);
  EXPECT_TRUE(recording->get("inFlight")->isNull());
  EXPECT_EQ(recording->getString("completionEvidence"), "unverified");
  ASSERT_NE(recording->get("maxLatenessMs"), nullptr);
  EXPECT_TRUE(recording->get("maxLatenessMs")->isNumber()) << "three accepted frames: lateness was measured";
  const auto* drops = recording->get("drops");
  ASSERT_NE(drops, nullptr);
  EXPECT_EQ(keysOf(*drops), kDropKeys);
  for (const auto& key : kDropKeys) EXPECT_EQ(drops->getNumber(key, -1), 0) << key;
  // The display row: delivered slots, completed exports, busy exports.
  const auto* display = outputRow(*outputs, "display");
  ASSERT_NE(display, nullptr);
  EXPECT_EQ(keysOf(*display), kOutputRowKeys);
  EXPECT_EQ(display->getNumber("eligible", -1), 3);
  EXPECT_EQ(display->getNumber("completed", -1), 2);
  EXPECT_EQ(display->get("drops")->getNumber("consumerNotReady", -1), 1);
  EXPECT_EQ(display->getString("completionEvidence"), "export-complete");
  EXPECT_EQ(display->getNumber("inFlight", -1), 0);
  // The PGM cell has no per-slot counts yet: every count is null, never 0.
  const auto* pgm = outputRow(*outputs, "multiviewPgm");
  ASSERT_NE(pgm, nullptr);
  EXPECT_EQ(keysOf(*pgm), kOutputRowKeys);
  ASSERT_NE(pgm->get("enabled"), nullptr);
  EXPECT_FALSE(pgm->get("enabled")->asBool(true)) << "no multiview pass drew the cell: it is not claimed sampled";
  for (const auto* key : {"eligible", "accepted", "completed", "missedDeadline", "lastSequence", "inFlight", "maxLatenessMs"}) {
    ASSERT_NE(pgm->get(key), nullptr) << key;
    EXPECT_TRUE(pgm->get(key)->isNull()) << key;
  }
  EXPECT_EQ(pgm->getString("completionEvidence"), "unverified");
  EXPECT_FALSE(buffer->get("displayPresentationVerified")->asBool(true));
}

// Stage 2 Task 8: on the buffered Metal path (frames carry a programTick) the
// recording row's completion is the recorder's own append count, and every loss
// lands on the row once, under one reason, with the first lost frame's sequence.
// A slot the recording pool refused is counted poolExhausted and never enters the
// recorder's queue (review round 1, fix 3: it cannot also be a queue drop).
// Queue drops from before this take are not this take's. Production path:
// renderVideoOutputTick -> encoder->session() -> sessionState.
TEST(ProgramBufferIntegration, TheRecordingRowCompletesFromTheRecordersOwnCounts) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  auto& r = rig.encoder->reported;
  r.recordingVideoFrameCount = 2;
  r.recordingDroppedNoPicture = 1;
  r.recordingFirstNoPictureSequence = 2;
  r.encoderQueueDroppedVideoFrames = 5;  // an earlier take's queue losses
  startRecording(rig);
  std::mutex coreMutex;
  // Deadlines a second ahead of the steady clock, so no accept is late and the
  // first failure is decided by the losses alone.
  const std::int64_t base100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch()).count() / 100 + 10'000'000;
  for (std::int64_t s = 1; s <= 4; ++s) {
    corevideo::modules::ProgramFrame packet;
    packet.frameNumber = 40 + s;
    packet.programTick = 40 + s;
    packet.deliverySequence = s;
    packet.recordingTakeId = 1;
    packet.timelineTimestamp100ns = base100ns + (s - 1) * 166'667;
    packet.recordingDerivativeRefused = s == 3;
    rig.buffer->packets.push_back(packet);
    rig.core->renderVideoOutputTick(coreMutex);
  }
  ASSERT_EQ(rig.encoder->frames.size(), 3u) << "the refused slot never enters the recorder's queue";
  const auto snapshot = rig.core->sessionState();
  const auto* recording = outputRow(*snapshot.get("programBuffer")->get("outputs"), "recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getNumber("eligible", -1), 4);
  EXPECT_EQ(recording->getNumber("accepted", -1), 3);
  ASSERT_TRUE(recording->get("completed")->isNumber());
  EXPECT_EQ(recording->getNumber("completed", -1), 2);
  EXPECT_EQ(recording->getString("completionEvidence"), "writer-append");
  const auto* drops = recording->get("drops");
  EXPECT_EQ(drops->getNumber("noPicture", -1), 1);
  EXPECT_EQ(drops->getNumber("poolExhausted", -1), 1);
  EXPECT_EQ(drops->getNumber("consumerQueueFull", -1), 0) << "the earlier take's queue drops are not this session's";
  EXPECT_EQ(drops->getNumber("consumerNotReady", -1), 0);
  EXPECT_EQ(drops->getNumber("appendFailed", -1), 0);
  EXPECT_EQ(recording->getNumber("inFlight", -1), 0) << "4 eligible = 2 completed + 2 lost";
  const auto* first = recording->get("firstFailure");
  ASSERT_NE(first, nullptr);
  ASSERT_TRUE(first->isObject());
  EXPECT_EQ(first->getNumber("sequence", -1), 2);
  EXPECT_EQ(first->getString("reason"), "noPicture");
}

// Review round 1, fix 3: one frame, one reason. A slot the pool refused while the
// recorder's queue is also shedding is poolExhausted only: it never reaches the
// queue, so the queue's drops are other frames (here: none of the refused ones).
TEST(ProgramBufferIntegration, APoolRefusedSlotIsNeverAlsoAQueueDrop) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  startRecording(rig);
  std::mutex coreMutex;
  const std::int64_t base100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch()).count() / 100 + 10'000'000;
  for (std::int64_t s = 1; s <= 6; ++s) {
    corevideo::modules::ProgramFrame packet;
    packet.frameNumber = packet.programTick = 10 + s;
    packet.deliverySequence = s;
    packet.recordingTakeId = 1;
    packet.timelineTimestamp100ns = base100ns + (s - 1) * 166'667;
    packet.recordingDerivativeRefused = s >= 3;  // a stalled writer: the pool runs dry
    rig.buffer->packets.push_back(packet);
    rig.core->renderVideoOutputTick(coreMutex);
  }
  for (const auto& submitted : rig.encoder->frames)
    EXPECT_FALSE(submitted.recordingDerivativeRefused) << "a refused slot reached the queue: it could be counted twice";
  const auto snapshot = rig.core->sessionState();
  const auto* recording = outputRow(*snapshot.get("programBuffer")->get("outputs"), "recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->get("drops")->getNumber("poolExhausted", -1), 4);
  EXPECT_EQ(recording->getNumber("accepted", -1), 2);
}

namespace {
// A Metal-shaped rig: renders stamp the take, delivered later (depth 3).
struct TakeRig {
  LedgerRig rig;
  std::mutex coreMutex;
  std::int64_t sequence = 0;
  std::int64_t base100ns = 0;
  explicit TakeRig() : rig(makeLedgerRig(/*telemetryMeasured*/ true)) {
    rig.buffer->stampsTakes = true;
    rig.core->setVideoOutputTickRunning(true);  // the worker that drains a take's Stop
    base100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count() / 100 + 10'000'000;
  }
  ~TakeRig() { rig.core->setVideoOutputTickRunning(false); }
  void render(int n) { for (int i = 0; i < n; ++i) rig.core->renderDisplayTick(); }
  // Deliver the oldest composed slot (in composition order) to the output thread.
  void deliver(int n = 1) {
    for (int i = 0; i < n; ++i) {
      ASSERT_FALSE(rig.buffer->rendered.empty());
      auto packet = rig.buffer->rendered.front();
      rig.buffer->rendered.pop_front();
      packet.deliverySequence = ++sequence;
      packet.timelineTimestamp100ns = base100ns + sequence * 166'667;
      rig.buffer->packets.push_back(packet);
      rig.core->renderVideoOutputTick(coreMutex);
    }
  }
  int stops() const {
    return static_cast<int>(std::count(rig.encoder->events.begin(), rig.encoder->events.end(), "stop"));
  }
  corevideo::rpc::Json row() {
    const auto snapshot = rig.core->sessionState();
    const auto* found = outputRow(*snapshot.get("programBuffer")->get("outputs"), "recording");
    return found ? *found : corevideo::rpc::Json(nullptr);
  }
  std::int64_t defects() {
    return static_cast<std::int64_t>(rig.core->sessionState().get("programBuffer")->get("outputLedgerDefects")
                                         ->getNumber("inFlightNegative", -1));
  }
};
}  // namespace

// Review round 1 (Ruling A, spec 6.6; fix 1; fix 4b). A slot belongs to a take by
// COMPOSITION. Three Start/Stop takes in one process:
// - head: slots composed before Start and delivered after it are not the take's
//   (not eligible, not submitted, no noPicture);
// - tail: Stop's barrier is enqueued only after the last slot composed before
//   Stop was delivered and submitted, so the file ends with it and no slot of the
//   take is refused as late media;
// - each take is its own row session (new bases), which closes once the writer
//   reports the take terminal: completed never exceeds accepted, inFlight 0.
TEST(ProgramBufferIntegration, EachTakeIsTheSlotsComposedForItFromStartThroughItsDrainedStop) {
  TakeRig t;
  auto& r = t.rig.encoder->reported;
  for (int take = 1; take <= 3; ++take) {
    t.render(3);  // composed before Start: the take's head is NOT these
    r = corevideo::modules::OutputSession{};
    r.lifecycle = corevideo::contracts::OutputLifecycle{"take", true, "requested", "unknown", false, std::nullopt};
    (void)t.rig.core->applyCommand(corevideo::rpc::Json::Object{
        {"type", "start-recording-session"}, {"sessionId", "take-" + std::to_string(take)}});
    const auto submittedBefore = t.rig.encoder->frames.size();
    t.deliver(3);
    EXPECT_EQ(t.rig.encoder->frames.size(), submittedBefore) << "a slot composed before Start was submitted";
    r.lifecycle->state = "producing";
    t.render(4);  // the take: 4 stamped slots
    t.deliver(2);
    const int stopsBefore = t.stops();
    (void)t.rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "stop-recording-session"}, {"reason", "t"}});
    EXPECT_EQ(t.stops(), stopsBefore) << "the barrier went in before the take's last composed slot was delivered";
    t.render(2);  // composed after Stop: not the take's
    t.deliver(2);  // the take's last two slots
    EXPECT_EQ(t.stops(), stopsBefore + 1) << "the barrier follows the take's last slot at once";
    ASSERT_GE(t.rig.encoder->events.size(), 2u);
    EXPECT_EQ(t.rig.encoder->events.back(), "stop");
    EXPECT_EQ(t.rig.encoder->events[t.rig.encoder->events.size() - 2], "frame:" + std::to_string(t.sequence))
        << "the take's last slot is submitted, then the barrier";
    t.deliver(2);  // after Stop: not submitted, not counted
    EXPECT_EQ(t.rig.encoder->frames.size(), submittedBefore + 4);
    // The writer finishes the take's four frames and completes.
    r.recordingVideoFrameCount = 4;
    r.lifecycle->state = "completed";
    t.render(1);
    t.deliver(1);
    const auto row = t.row();
    ASSERT_TRUE(row.isObject());
    EXPECT_FALSE(row.get("enabled")->asBool(true)) << "a terminal take's row closes";
    EXPECT_EQ(row.getNumber("eligible", -1), 4) << "exactly the slots composed for the take";
    EXPECT_EQ(row.getNumber("accepted", -1), 4);
    EXPECT_EQ(row.getNumber("completed", -1), 4);
    EXPECT_LE(row.getNumber("completed", -1), row.getNumber("accepted", -1));
    EXPECT_EQ(row.get("drops")->getNumber("noPicture", -1), 0) << "the head is not counted";
    EXPECT_EQ(row.get("drops")->getNumber("retired", -1), 0);
    EXPECT_EQ(row.getNumber("inFlight", -1), 0);
    EXPECT_EQ(t.defects(), 0);
  }
  EXPECT_EQ(t.stops(), 3);
}

// Review round 1 (Ruling A, the bound): when the take's last composed slot never
// arrives, the barrier goes in after depth + 2 periods, and a slot of the take
// delivered later is counted `retired` (never submitted, never silent).
TEST(ProgramBufferIntegration, ATakesStopDrainIsBoundedAndALateSlotIsRetired) {
  TakeRig t;
  auto& r = t.rig.encoder->reported;
  r.lifecycle = corevideo::contracts::OutputLifecycle{"take", true, "producing", "ok", false, std::nullopt};
  startRecording(t.rig);
  t.render(3);
  t.deliver(1);
  (void)t.rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "stop-recording-session"}, {"reason", "t"}});
  EXPECT_EQ(t.stops(), 0);
  // Nothing more is delivered for longer than (3 + 2) periods = 83.3 ms.
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  t.rig.core->renderVideoOutputTick(t.coreMutex);  // no packet: the bound
  EXPECT_EQ(t.stops(), 1) << "the drain waited past depth + 2 periods";
  const auto submitted = t.rig.encoder->frames.size();
  t.deliver(1);  // a slot of the take, after its barrier
  EXPECT_EQ(t.rig.encoder->frames.size(), submitted) << "a late slot was handed to a stopped take";
  const auto row = t.row();
  ASSERT_TRUE(row.isObject());
  EXPECT_EQ(row.getNumber("eligible", -1), 3);
  EXPECT_EQ(row.get("drops")->getNumber("retired", -1), 2);
}

// The desired-state channel can repeat Stop while the Program buffer is stalled.
// Its first deadline still applies. Final writer evidence can arrive while the
// compositor has no more frames to deliver.
TEST(ProgramBufferIntegration, RepeatedStopKeepsItsDeadlineAndTerminalCountsWithoutAnotherFrame) {
  TakeRig t;
  auto& r = t.rig.encoder->reported;
  r.lifecycle = corevideo::contracts::OutputLifecycle{"take", true, "producing", "ok", false, std::nullopt};
  startRecording(t.rig);
  t.render(2);
  t.deliver(1);
  const auto stop = corevideo::rpc::Json::Object{{"type", "stop-recording-session"}};
  (void)t.rig.core->applyCommand(stop);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  (void)t.rig.core->applyCommand(stop);
  t.rig.core->renderVideoOutputTick(t.coreMutex);
  EXPECT_EQ(t.stops(), 1) << "a repeated Stop restarted the first drain deadline";

  r.recordingVideoFrameCount = 1;
  r.lifecycle->state = "completed";
  t.rig.core->renderVideoOutputTick(t.coreMutex);
  const auto row = t.row();
  ASSERT_TRUE(row.isObject());
  EXPECT_FALSE(row.get("enabled")->asBool(true));
  EXPECT_EQ(row.getNumber("completed", -1), 1);
  EXPECT_EQ(row.getNumber("inFlight", -1), 0);
}

TEST(ProgramBufferIntegration, ImmediateStartWaitsForThePreviousTailAndTerminalWriter) {
  TakeRig t;
  auto& writer = *t.rig.encoder;
  writer.reported.lifecycle = corevideo::contracts::OutputLifecycle{"A", true, "producing", "ok", false, std::nullopt};
  startRecording(t.rig);
  t.render(3);
  t.deliver(1);
  const auto stop = corevideo::rpc::Json::Object{{"type", "stop-recording-session"}};
  (void)t.rig.core->applyCommand(stop);
  const auto next = corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "B"}};
  (void)t.rig.core->applyCommand(next);
  (void)t.rig.core->applyCommand(next);
  EXPECT_EQ(t.stops(), 0);
  t.deliver(2);
  EXPECT_EQ(writer.frames.size(), 3u);
  ASSERT_EQ(writer.events.back(), "stop");
  EXPECT_EQ(std::count(writer.events.begin(), writer.events.end(), "start"), 1);
  writer.reported.recordingVideoFrameCount = 3;
  writer.reported.lifecycle->state = "completed";
  for (int tick = 0; tick < 3; ++tick) t.rig.core->renderVideoOutputTick(t.coreMutex);
  EXPECT_EQ(std::count(writer.events.begin(), writer.events.end(), "start"), 2);
  writer.reported.recordingVideoFrameCount = 0;
  writer.reported.lifecycle->state = "producing";
  t.render(1);
  t.deliver();
  ASSERT_EQ(writer.frames.size(), 4u);
  EXPECT_EQ(writer.frames.back().recordingTakeId, 2u);
  EXPECT_EQ(t.row().getNumber("eligible", -1), 1);
  EXPECT_EQ(t.stops(), 1);
}

TEST(ProgramBufferIntegration, TimeoutRetiresTheUndeliveredTailOnceEvenAfterFinalization) {
  TakeRig t;
  auto& r = t.rig.encoder->reported;
  r.lifecycle = corevideo::contracts::OutputLifecycle{"A", true, "producing", "ok", false, std::nullopt};
  startRecording(t.rig);
  t.render(3);
  t.deliver(1);
  (void)t.rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "stop-recording-session"}});
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  t.rig.core->renderVideoOutputTick(t.coreMutex);
  r.recordingVideoFrameCount = 1;
  r.lifecycle->state = "completed";
  t.rig.core->renderVideoOutputTick(t.coreMutex);
  auto row = t.row();
  EXPECT_FALSE(row.get("enabled")->asBool(true));
  EXPECT_EQ(row.getNumber("eligible", -1), 3);
  EXPECT_EQ(row.get("drops")->getNumber("retired", -1), 2);
  t.deliver(2);
  row = t.row();
  EXPECT_EQ(row.getNumber("eligible", -1), 3);
  EXPECT_EQ(row.get("drops")->getNumber("retired", -1), 2);
  EXPECT_EQ(row.getNumber("inFlight", -1), 0);
  EXPECT_EQ(t.rig.encoder->frames.size(), 1u);
}

TEST(ProgramBufferIntegration, StopOrShutdownCancelsAQueuedNextTake) {
  for (bool shutdown : {false, true}) {
    TakeRig t;
    auto& r = t.rig.encoder->reported;
    r.lifecycle = corevideo::contracts::OutputLifecycle{"A", true, "producing", "ok", false, std::nullopt};
    startRecording(t.rig);
    t.render(2);
    t.deliver(1);
    const auto stop = corevideo::rpc::Json::Object{{"type", "stop-recording-session"}};
    (void)t.rig.core->applyCommand(stop);
    (void)t.rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "B"}});
    if (shutdown) t.rig.core->setVideoOutputTickRunning(false);
    else (void)t.rig.core->applyCommand(stop);
    t.deliver(1);
    r.lifecycle->state = "completed";
    for (int tick = 0; tick < 3; ++tick) t.rig.core->renderVideoOutputTick(t.coreMutex);
    EXPECT_EQ(std::count(t.rig.encoder->events.begin(), t.rig.encoder->events.end(), "start"), 1);
    EXPECT_EQ(t.stops(), 1);
  }
}

TEST(ProgramBufferIntegration, FailedAsyncWriterRefusesAStampedHandoffOnItsOwnRow) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  compositor->diagnostics.telemetryMeasured = true;
  compositor->stampsTakes = true;
  auto* buffer = compositor.get();
  modules.compositor = std::move(compositor);
  auto writer = std::make_unique<BufferEncoder>();
  writer->reported.recordingError = "recording writer could not open";
  auto encoder = std::make_unique<corevideo::modules::AsyncEncoderSink>(std::move(writer));
  auto* async = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  core.setVideoOutputTickRunning(true);
  std::mutex mutex;
  (void)core.applyCommand(corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "A"}});
  ASSERT_TRUE(async->drainForTest(std::chrono::seconds(2)));
  ASSERT_TRUE(async->session().lifecycle.has_value());
  ASSERT_EQ(async->session().lifecycle->state, "failed");
  core.renderDisplayTick();
  auto packet = buffer->rendered.back();
  packet.deliverySequence = 1;
  buffer->packets.push_back(packet);
  core.renderVideoOutputTick(mutex);
  const auto snap = core.sessionState();
  const auto* row = outputRow(*snap.get("programBuffer")->get("outputs"), "recording");
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->getNumber("eligible", -1), 1);
  EXPECT_EQ(row->getNumber("accepted", -1), 0);
  EXPECT_EQ(row->get("drops")->getNumber("appendFailed", -1), 1);
  EXPECT_EQ(row->getNumber("inFlight", -1), 0);
  core.setVideoOutputTickRunning(false);
}

TEST(ProgramBufferIntegration, NetworkSenderCanRetainProgramWithoutPinningTheRecordingPicture) {
  auto rig = makeLedgerRig(true);
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"rtmp", "recording"}}});
  startRecording(rig);
  modules::ProgramFrame packet;
  packet.frameNumber = packet.programTick = 41;
  packet.deliverySequence = packet.recordingTakeId = 1;
  packet.recordingPixelBuffer = std::make_shared<int>(1);
  packet.gpuOwner = std::make_shared<int>(2);
  std::weak_ptr<const void> picture = packet.recordingPixelBuffer;
  rig.buffer->packets.push_back(std::move(packet));
  std::mutex mutex;
  rig.core->renderVideoOutputTick(mutex);

  ASSERT_EQ(rig.encoder->frames.size(), 1u);
  ASSERT_NE(rig.encoder->frames.front().recordingPixelBuffer, nullptr);
  EXPECT_EQ(rig.encoder->frames.front().recordingPixelBuffer, picture.lock());
  ASSERT_TRUE(rig.sender->retainedFrame.has_value());
  EXPECT_EQ(rig.sender->last, (std::vector<std::string>{"rtmp"}));
  EXPECT_EQ(rig.sender->retainedFrame->frameNumber, 41);
  EXPECT_EQ(rig.sender->retainedFrame->gpuOwner, rig.encoder->frames.front().gpuOwner);
  EXPECT_EQ(rig.sender->retainedFrame->recordingPixelBuffer, nullptr)
      << "a queued network frame retained the recorder's pool lease";
  rig.encoder->frames.clear();
  EXPECT_TRUE(picture.expired()) << "the sender copy outlived the final recording reference";
}

// No recording and no destination: only the two always-present rows.
TEST(ProgramBufferIntegration, ADisabledOutputHasNoRow) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  deliverThree(rig);
  const auto snapshot = rig.core->sessionState();
  const auto* outputs = snapshot.get("programBuffer")->get("outputs");
  ASSERT_NE(outputs, nullptr);
  EXPECT_EQ(outputIds(*outputs), (std::set<std::string>{"display", "multiviewPgm"}));
}

// A network destination gets its row; frames handed to the sender count as accepted.
TEST(ProgramBufferIntegration, AStreamDestinationGetsItsRowAndCountsSyncedFrames) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"rtmp"}}});
  deliverThree(rig);
  const auto snapshot = rig.core->sessionState();
  const auto* outputs = snapshot.get("programBuffer")->get("outputs");
  ASSERT_NE(outputs, nullptr);
  EXPECT_EQ(outputIds(*outputs), (std::set<std::string>{"rtmp", "display", "multiviewPgm"}));
  const auto* rtmp = outputRow(*outputs, "rtmp");
  ASSERT_NE(rtmp, nullptr);
  EXPECT_EQ(rtmp->getNumber("eligible", -1), 3);
  EXPECT_EQ(rtmp->getNumber("accepted", -1), 3);
  EXPECT_EQ(rtmp->getNumber("lastSequence", -1), 3);
}

// ---- Task 7 review round 1 ----------------------------------------------------
namespace {
class ThrowingEncoder final : public modules::IEncoderSink {
 public:
  void configureRecording(const modules::RecordingSessionRequest&) override {}
  modules::OutputSession start(const std::vector<std::string>&, const std::vector<std::string>&) override { return {}; }
  void submit(const modules::ProgramFrame&) override { throw std::runtime_error("encoder submit failed"); }
  modules::OutputSession session() const override { return {}; }
};
const corevideo::rpc::Json* displayRowOf(const corevideo::rpc::Json& snapshot) {
  const auto* outputs = snapshot.get("programBuffer")->get("outputs");
  return outputs ? outputRow(*outputs, "display") : nullptr;
}
}  // namespace

// I1: an export abandoned when its generation stops (every resize retires one)
// is counted once as `retired`, so the display row reconciles across a resize:
// eligible (slots offered to the export) = completed + drops + inFlight, and
// inFlight returns to 0. Numbers are a resize with one copy pending: generation
// 1 offered 2 (1 exported, 1 abandoned at its stop), generation 2 offered 4 (4
// exported), summed by the adapter.
TEST(ProgramBufferIntegration, TheDisplayRowReconcilesAnExportAbandonedByAResize) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  auto& d = rig.buffer->diagnostics;
  d.delivered = 6;
  d.displayOffered = 6;
  d.displayExported = 5;
  d.displayExportAbandoned = 1;
  const auto snapshot = rig.core->sessionState();
  const auto* display = displayRowOf(snapshot);
  ASSERT_NE(display, nullptr);
  EXPECT_EQ(display->getNumber("eligible", -1), 6);
  EXPECT_EQ(display->getNumber("completed", -1), 5);
  EXPECT_EQ(display->get("drops")->getNumber("retired", -1), 1);
  ASSERT_NE(display->get("inFlight"), nullptr);
  ASSERT_TRUE(display->get("inFlight")->isNumber());
  EXPECT_EQ(display->getNumber("inFlight", -1), 0);
  const auto* defects = snapshot.get("programBuffer")->get("outputLedgerDefects");
  ASSERT_NE(defects, nullptr);
  EXPECT_EQ(defects->getNumber("inFlightNegative", -1), 0);
}

// I1: more settled than offered is a defect: inFlight is null (never a clamped
// 0) and the defect is counted where a judge can see it.
TEST(ProgramBufferIntegration, AMoreSettledThanOfferedDisplayRowIsACountedDefect) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  auto& d = rig.buffer->diagnostics;
  d.displayOffered = 1;
  d.displayExported = 1;
  d.displayBusy = 1;
  const auto snapshot = rig.core->sessionState();
  const auto* display = displayRowOf(snapshot);
  ASSERT_NE(display, nullptr);
  ASSERT_NE(display->get("inFlight"), nullptr);
  EXPECT_TRUE(display->get("inFlight")->isNull());
  EXPECT_GE(snapshot.get("programBuffer")->get("outputLedgerDefects")->getNumber("inFlightNegative", -1), 1);
}

// M3: the PGM cell row is enabled only when the last multiview pass drew it
// from a delivered slot.
TEST(ProgramBufferIntegration, ThePgmCellRowIsEnabledOnlyWhileTheCellIsSampled) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  rig.buffer->diagnostics.pgmCellAgeMeasured = true;
  const auto snapshot = rig.core->sessionState();
  const auto* pgm = outputRow(*snapshot.get("programBuffer")->get("outputs"), "multiviewPgm");
  ASSERT_NE(pgm, nullptr);
  EXPECT_TRUE(pgm->get("enabled")->asBool(false));
}

// M5: an encoder submit that throws still settles the recording row's slot (one
// appendFailed) and the exception propagates exactly as before.
TEST(ProgramBufferIntegration, AThrowingEncoderSubmitIsCountedAndStillPropagates) {
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<BufferedCompositor>();
  auto* buffer = compositor.get();
  buffer->diagnostics.status = "running";
  buffer->diagnostics.telemetryMeasured = true;
  modules.compositor = std::move(compositor);
  modules.encoder = std::make_unique<ThrowingEncoder>();
  modules.outputSender = std::make_unique<BufferSender>();
  corevideo::core::MediaCore core(std::move(modules));
  core.enableAudioOutputWorker();
  (void)core.applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-recording-session"}, {"sessionId", "throwing"}});
  corevideo::modules::ProgramFrame packet;
  packet.frameNumber = 1; packet.deliverySequence = 1; packet.timelineTimestamp100ns = 10'700'000;
  packet.recordingTakeId = 1;  // Task 8: composed for the first take
  buffer->packets.push_back(packet);
  std::mutex coreMutex;
  bool threw = false;
  try {
    core.renderVideoOutputTick(coreMutex);
  } catch (const std::runtime_error&) {
    threw = true;
  }
  EXPECT_TRUE(threw) << "the encoder's exception propagates as before";
  const auto snapshot = core.sessionState();
  const auto* recording = outputRow(*snapshot.get("programBuffer")->get("outputs"), "recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getNumber("eligible", -1), 1);
  EXPECT_EQ(recording->getNumber("accepted", -1), 0);
  EXPECT_EQ(recording->get("drops")->getNumber("appendFailed", -1), 1);
}

// M1 publish rule: an enabled output that has accepted nothing has no lateness.
TEST(ProgramBufferIntegration, NoAcceptMeansNoLateness) {
  auto rig = makeLedgerRig(/*telemetryMeasured*/ true);
  (void)rig.core->applyCommand(corevideo::rpc::Json::Object{{"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"srt"}}});
  std::mutex coreMutex;
  rig.core->renderVideoOutputTick(coreMutex);  // enables the row; no frame delivered
  const auto snapshot = rig.core->sessionState();
  const auto* srt = outputRow(*snapshot.get("programBuffer")->get("outputs"), "srt");
  ASSERT_NE(srt, nullptr);
  EXPECT_EQ(srt->getNumber("accepted", -1), 0);
  ASSERT_NE(srt->get("maxLatenessMs"), nullptr);
  EXPECT_TRUE(srt->get("maxLatenessMs")->isNull());
}
