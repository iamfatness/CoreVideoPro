#include "modules/AsyncEncoderSink.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>
#include <iostream>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <utility>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

using corevideo::modules::AsyncEncoderSink;
using corevideo::modules::EncoderProgress;
using corevideo::modules::IEncoderSink;
using corevideo::modules::IsoSourceAudio;
using corevideo::modules::IsoSourceVideoFrame;
using corevideo::modules::OutputSession;
using corevideo::modules::ProgramFrame;
using corevideo::modules::RecordingSessionRequest;

// A wrapped encoder whose blocking behavior the test controls: submit() and
// stopRecording() spin while their "block" flag is set, so we can prove the
// AsyncEncoderSink layer keeps the caller (the audio worker) non-blocking and
// that its finalize/teardown are grace-bounded.
class ControllableEncoder final : public IEncoderSink {
 public:
  std::atomic<bool> allWritersCommitted{true};
  bool independentQueues = true;
  bool supportsIndependentRecordingQueues() const override { return independentQueues; }
  void reportIdleFailure() {
    std::lock_guard<std::mutex> lock(mutex_);
    session_.recordingError = "file worker failed while dispatch idle";
  }
  // Mimics the SYNCHRONOUS Media Foundation open (95-250ms measured on Windows),
  // which applies as a FIFO item on the writer thread while the producer keeps
  // submitting at 60Hz.
  std::shared_ptr<std::atomic<bool>> blockStart = std::make_shared<std::atomic<bool>>(false);
  // While blockStart is set, only the first `releasedStarts` opens may return
  // (final review of #1657: release take N's open while take N+1's still hangs).
  std::shared_ptr<std::atomic<int>> releasedStarts = std::make_shared<std::atomic<int>>(0);
  std::atomic<int> startCalls{0};
  std::atomic<bool> startEntered{false};
  std::atomic<bool> configureEntered{false};
  std::shared_ptr<std::atomic<bool>> blockConfigure = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<bool>> blockSubmit = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<bool>> blockStop = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<bool>> blockIsoSubmit = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<bool>> destroyed = std::make_shared<std::atomic<bool>>(false);
  std::atomic<bool> submitEntered{false};
  std::atomic<int> submitCount{0};
  std::atomic<int> lastFrameNumber{-1};
  std::atomic<int> audioCount{0};
  std::atomic<int64_t> lastAudioTimestamp{0};
  std::vector<std::optional<uint64_t>> audioPositions;
  std::atomic<int> isoAudioCount{0};
  std::atomic<int> isoVideoCount{0};
  std::atomic<int> programCountAtSecondIso{0};
  std::atomic<bool> isoSubmitEntered{false};
  std::atomic<int64_t> lastProgramTimelineTimestamp100ns{0};
  std::atomic<int64_t> lastIsoVideoTimelineTimestamp100ns{0};
  std::atomic<int64_t> lastIsoTimelineTimestamp100ns{0};
  std::atomic<int> stopCount{0};
  std::atomic<bool> stopEntered{false};
  std::atomic<bool> throwOnStart{false};
  std::atomic<bool> throwOnSubmit{false};
  std::atomic<bool> throwOnStop{false};
  std::atomic<bool> reportWriteFailure{false};
  std::atomic<int> innerDroppedVideo{0};
  // Publish ISO frames in session().isoStreams, as the Media Foundation sink does.
  std::atomic<bool> reportIsoFramesInSession{false};
  std::shared_ptr<std::atomic<bool>> progressWhileStopping = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<uint64_t>> closeProgressCount = std::make_shared<std::atomic<uint64_t>>(0);
  uint64_t closeProgress() const override { return closeProgressCount->load(); }
  // #1649: every setStartupBacklogPending call, in order, with the frames written by then.
  std::vector<std::pair<bool, int>> backlogSignals;
  std::mutex backlogMutex;
  void setStartupBacklogPending(bool pending) override {
    std::lock_guard<std::mutex> lock(backlogMutex);
    backlogSignals.emplace_back(pending, submitCount.load());
  }

  ~ControllableEncoder() override { destroyed->store(true); }

  void configureRecording(const RecordingSessionRequest& request) override {
    configureEntered.store(true);
    while (blockConfigure->load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::lock_guard<std::mutex> lock(mutex_);
    session_.recordingSessionId = request.sessionId;
  }

  OutputSession start(const std::vector<std::string>& destinations,
                      const std::vector<std::string>& /*isoParticipantIds*/) override {
    if (throwOnStart.load()) throw std::runtime_error("writer open failed");
    const int call = ++startCalls;
    startEntered.store(true);
    while (blockStart->load() && call > releasedStarts->load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::lock_guard<std::mutex> lock(mutex_);
    session_.active = true;
    session_.recordingError.clear();
    session_.destinations = destinations;
    session_.recordingStatus = "recording";
    return session_;
  }

  void submit(const ProgramFrame& frame) override {
    if (throwOnSubmit.load()) throw std::runtime_error("disk write failed");
    submitEntered.store(true);
    while (blockSubmit->load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    lastFrameNumber.store(static_cast<int>(frame.frameNumber));
    lastProgramTimelineTimestamp100ns.store(frame.timelineTimestamp100ns);
    const int count = ++submitCount;
    std::lock_guard<std::mutex> lock(mutex_);
    if (reportWriteFailure.load()) {
      session_.recordingError = "reported disk failure";
      return;
    }
    session_.encodedFrameCount = count;
    session_.recordingVideoFrameCount = count;
    session_.recordingLastFrameNumber = frame.frameNumber;
  }

  void submitAudioAt(const float* pcm, int frames, int channels, int rate, int64_t timestamp) override {
    lastAudioTimestamp.store(timestamp);
    submitAudio(pcm, frames, channels, rate);
  }
  void submitRecordingAudioAt(const float* pcm, int frames, int channels, int rate, int64_t timestamp,
                              std::optional<uint64_t> position) override {
    audioPositions.push_back(position);
    submitAudioAt(pcm, frames, channels, rate, timestamp);
  }
  void submitAudio(const float* /*interleaved*/, int frameCount, int /*channels*/, int /*sampleRate*/) override {
    if (frameCount <= 0) {
      return;
    }
    const int count = ++audioCount;
    std::lock_guard<std::mutex> lock(mutex_);
    session_.recordingAudioPacketCount = count;
  }

  void submitIsoAudio(const std::vector<IsoSourceAudio>& sources) override {
    if (sources.empty()) {
      return;
    }
    lastIsoTimelineTimestamp100ns.store(sources.front().timelineTimestamp100ns);
    ++isoAudioCount;
  }

  void submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) override {
    if (sources.empty()) {
      return;
    }
    lastIsoVideoTimelineTimestamp100ns.store(sources.front().timelineTimestamp100ns);
    isoSubmitEntered.store(true);
    while (blockIsoSubmit->load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const int count = ++isoVideoCount;
    if (count == 2) {
      programCountAtSecondIso.store(submitCount.load());
    }
    if (reportIsoFramesInSession.load()) {
      std::lock_guard<std::mutex> lock(mutex_);
      for (const auto& source : sources) {
        auto found = std::find_if(session_.isoStreams.begin(), session_.isoStreams.end(),
                                  [&](const auto& iso) { return iso.sourceId == source.sourceId; });
        if (found == session_.isoStreams.end()) {
          session_.isoStreams.emplace_back();
          found = std::prev(session_.isoStreams.end());
          found->sourceId = source.sourceId;
        }
        ++found->videoFrameCount;
      }
    }
  }

  void stopRecording() override {
    stopEntered.store(true);
    if (throwOnStop.load()) throw std::runtime_error("finalize failed");
    while (blockStop->load()) {
      if (progressWhileStopping->load()) closeProgressCount->fetch_add(1);  // #1636: a close still progressing
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ++stopCount;
    std::lock_guard<std::mutex> lock(mutex_);
    session_.recordingStatus = "stopped";
  }

  // #529: counted so a test can pin that the FULL status is not read once per
  // queue item. Mutable because session() is const and this is a diagnostic.
  mutable std::atomic<int> sessionCalls{0};
  mutable std::atomic<int> progressCalls{0};

  OutputSession session() const override {
    ++sessionCalls;
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = session_;
    result.encoderQueueDroppedVideoFrames = innerDroppedVideo.load();
    return result;
  }

  // Overridden so the two counters are INDEPENDENT: the default implementation
  // derives progress from session(), which would make every progress call also
  // count as a full-status read and hide the very split under test. This mirrors
  // what the real Media Foundation sink does — answer the cheap question from
  // counters it already maintains, without the per-ISO rebuild.
  [[nodiscard]] EncoderProgress progress() const override {
    ++progressCalls;
    std::lock_guard<std::mutex> lock(mutex_);
    return EncoderProgress{session_.recordingVideoFrameCount, session_.recordingAudioPacketCount,
                           innerDroppedVideo.load(), session_.encoderQueueDroppedAudioPackets,
                           session_.recordingError, session_.recordingWarning, allWritersCommitted.load()};
  }

 private:
  mutable std::mutex mutex_;
  OutputSession session_;
};

ProgramFrame videoFrame(int64_t number) {
  ProgramFrame frame;
  frame.frameNumber = number;
  frame.width = 1920;
  frame.height = 1080;
  return frame;
}

}  // namespace

TEST(AsyncEncoderSink, EvidenceRemainsReadableDuringBlockedWriteAndFinalize) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(1)));
  raw->blockSubmit->store(true);
  raw->blockStop->store(true);
  sink.submit(videoFrame(1));
  const auto waitFlag = [](const std::atomic<bool>& flag) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!flag.load() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return flag.load();
  };
  const bool entered = waitFlag(raw->submitEntered);
  sink.submit(videoFrame(2));
  sink.stopRecording();
  const auto blocked = sink.evidence();
  // Release all worker gates even if an assertion below fails.
  raw->blockSubmit->store(false);
  const bool finalizing = waitFlag(raw->stopEntered);
  const auto finishing = sink.evidence();
  raw->blockStop->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(1)));
  EXPECT_TRUE(entered);
  EXPECT_TRUE(finalizing);
  EXPECT_EQ(blocked.operation, "program-video");
  EXPECT_EQ(blocked.enqueued[2], 2u);
  EXPECT_EQ(blocked.completedCalls[2], 0u);
  EXPECT_EQ(blocked.programVideoWritten, 0);
  EXPECT_EQ(blocked.lastWriterProgressMs, 0);
  EXPECT_EQ(blocked.queueDepth, 2u);
  EXPECT_EQ(blocked.queuedByKind[2], 1u);
  EXPECT_EQ(blocked.finalizeResult, "pending");
  EXPECT_EQ(finishing.operation, "stop");
  EXPECT_EQ(finishing.programVideoWritten, 2);
  EXPECT_EQ(finishing.finalizeResult, "running");
  EXPECT_TRUE(finishing.lastWriterProgressMs > 0);
  EXPECT_TRUE(finishing.finalizeStartedMs >= finishing.stopRequestedMs);
  const auto done = sink.evidence();
  EXPECT_EQ(done.operation, "idle");
  EXPECT_EQ(done.completedCalls[2], 2u);
  EXPECT_EQ(done.completedCalls[6], 1u);
  EXPECT_EQ(done.queueDepth, 0u);
  EXPECT_EQ(done.finalizeResult, "returned");
  EXPECT_TRUE(done.finalizeFinishedMs >= done.finalizeStartedMs);
}

TEST(AsyncEncoderSink, EvidenceRetainsFirstFailureAcrossCleanupAndNextGeneration) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  raw->throwOnStart.store(true);
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(1)));
  raw->throwOnStop.store(true);
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(1)));
  EXPECT_EQ(sink.evidence().finalizeResult, "failed");
  raw->throwOnStart.store(false);
  raw->throwOnStop.store(false);
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(1)));
  const auto evidence = sink.evidence();
  EXPECT_EQ(evidence.firstFailure, "writer open failed");
  EXPECT_EQ(evidence.firstFailureGeneration, 1u);
  EXPECT_EQ(evidence.generation, 2u);
  EXPECT_EQ(evidence.writtenGeneration, 2u);
  EXPECT_EQ(evidence.programVideoWritten, 0);
}

TEST(AsyncEncoderSink, IdleSubmitBeforeStartIsDroppedWithoutTouchingInner) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));

  // No start() yet: the wrapped submit is a no-op, so nothing should be enqueued.
  sink.submit(videoFrame(1));
  sink.submit(videoFrame(2));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(1)));
  EXPECT_EQ(raw->submitCount.load(), 0);
}

TEST(AsyncEncoderSink, PreservesIsoAudioCaptureTimestampAcrossWriterQueue) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {"zoom:A"});

  IsoSourceAudio stem;
  stem.sourceId = "zoom:A";
  stem.timelineTimestamp100ns = 123'456'789;
  sink.submitIsoAudio({stem});

  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->isoAudioCount.load(), 1);
  EXPECT_EQ(raw->lastIsoTimelineTimestamp100ns.load(), 123'456'789);
}

TEST(AsyncEncoderSink, PreservesProgramAndIsoVideoCaptureTimestampsAcrossWriterQueue) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {"zoom:A"});

  auto program = videoFrame(42);
  program.timelineTimestamp100ns = 222'333'444;
  sink.submit(program);

  IsoSourceVideoFrame iso;
  iso.sourceId = "zoom:A";
  iso.timelineTimestamp100ns = 222'333'555;
  sink.submitIsoVideo({iso});

  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->lastProgramTimelineTimestamp100ns.load(), 222'333'444);
  EXPECT_EQ(raw->lastIsoVideoTimelineTimestamp100ns.load(), 222'333'555);
}

TEST(AsyncEncoderSink, PassesFramesAndAudioThroughInOrderWhenNotOverloaded) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));

  RecordingSessionRequest request;
  request.sessionId = "async-show";
  sink.configureRecording(request);
  const auto started = sink.start({"recording"}, {});
  EXPECT_FALSE(started.active);
  ASSERT_TRUE(started.lifecycle);
  // The asynchronous open may finish before start() reads the snapshot. Neither
  // accepted nor opened is producing until the first frame is written.
  EXPECT_TRUE(started.lifecycle->state == "requested" || started.lifecycle->state == "preparing");

  for (int i = 1; i <= 5; ++i) {
    sink.submit(videoFrame(i));
  }
  const float pcm[4] = {0.1f, -0.1f, 0.2f, -0.2f};
  sink.submitAudio(pcm, 2, 2, 48000);

  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->submitCount.load(), 5);
  EXPECT_EQ(raw->lastFrameNumber.load(), 5);
  EXPECT_EQ(raw->audioCount.load(), 1);

  const auto session = sink.session();
  EXPECT_EQ(session.recordingVideoFrameCount, 5);
  EXPECT_EQ(session.recordingLastFrameNumber, 5);
  EXPECT_EQ(session.recordingAudioPacketCount, 1);
  EXPECT_EQ(sink.droppedVideoFrames(), 0u);
}

TEST(AsyncEncoderSink, SubmitIsNonBlockingAndDropsToLatestUnderBacklog) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = 4;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  // Reach STEADY STATE before stalling: get one frame committed so the writer's
  // (synchronous) open is behind us and the recording is live. Drops taken
  // before that first commit are head-of-show shedding and are counted apart
  // (startupDroppedVideoFrames) — this test is about the disk stalling on a
  // running show.
  sink.submit(videoFrame(0));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  ASSERT_EQ(sink.startupDroppedVideoFrames(), 0u);
  raw->blockSubmit->store(true);  // wedge the wrapped writer like a disk stall

  // Fire far more frames than the queue can hold. Each submit must return fast
  // even though the wrapped encoder is blocked — that is the whole point.
  const int total = 200;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 1; i <= total; ++i) {
    sink.submit(videoFrame(i));
  }
  const auto elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_LT(elapsedMs, 500) << "submit() blocked behind the stalled encoder";

  // Backlog is bounded and older frames were dropped (drop-to-latest).
  EXPECT_GT(sink.droppedVideoFrames(), 0u);

  // Let the writer catch up; the freshest frame must be the last one submitted.
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->lastFrameNumber.load(), total);
  EXPECT_LT(raw->submitCount.load(), total + 1) << "no frames were dropped despite the backlog";
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 0u)
      << "a mid-show disk stall is steady-state loss, never startup shedding";
  EXPECT_EQ(sink.session().encoderQueueDroppedVideoFrames,
            static_cast<int64_t>(sink.droppedVideoFrames()));
  EXPECT_GT(sink.session().encoderQueueDroppedVideoFrames, 0);
}

TEST(AsyncEncoderSink, RepeatedGenerationsShareMediaBudgetAndPreserveStoppedTail) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = options.maxIsoVideoQueuePerSource = 2;
  options.maxAudioQueue = options.maxIsoAudioQueue = 2;
  // #1649: this pins the SHARED steady budget across generations; the startup
  // hold (its own bounded budget) is covered by RecordStartHold* below.
  options.maxStartupVideoQueue = options.maxVideoQueue;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(0));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_TRUE(raw->submitEntered.load());

  const float pcm[2] = {0.1f, -0.1f};
  for (int generation = 0; generation < 100; ++generation) {
    if (generation != 0) sink.start({"recording"}, {});
    for (int index = 1; index <= 2; ++index) {
      sink.submit(videoFrame(generation * 10 + index));
      IsoSourceVideoFrame iso;
      iso.sourceId = "zoom:" + std::to_string(index);
      iso.frame.frameId = generation * 10 + index;
      sink.submitIsoVideo({iso});
      sink.submitAudio(pcm, 1, 2, 48000);
      IsoSourceAudio stem;
      stem.sourceId = iso.sourceId;
      sink.submitIsoAudio({stem});
    }
    sink.stopRecording();
  }
  // Each newer generation loses its incoming media, not the first take's
  // accepted tail. A per-generation cap would report no drops here and retain
  // all 800 queued media items while the writer remains blocked.
  // Video drops are now SPLIT: this rig wedges the writer so no generation past
  // the first ever applies its Start, and every video item shed while a Start is
  // outstanding is head-of-show shedding, not steady-state loss. The BUDGET
  // behaviour under test is unchanged, so assert the total.
  // ISO budgets are now per source: two slots for each of two sources,
  // across all generations; Program still has two slots total.
  // Audio is split the same way (#1042): an eviction while a Start is outstanding
  // (!startApplied) is startup loss, otherwise steady-state loss. Which bucket a
  // given eviction lands in depends on that timing; the BUDGET is the total.
  EXPECT_EQ(sink.droppedVideoFrames() + sink.startupDroppedVideoFrames(), 394u);
  EXPECT_EQ(sink.droppedAudioPackets() + sink.startupDroppedAudioPackets(), 394u);
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->submitCount.load(), 3);
  EXPECT_EQ(raw->lastFrameNumber.load(), 2);
  EXPECT_EQ(raw->isoVideoCount.load(), 4);
  EXPECT_EQ(raw->audioCount.load(), 2);
  EXPECT_EQ(raw->isoAudioCount.load(), 4);
  EXPECT_EQ(raw->stopCount.load(), 100);
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "failed");

  // Once capacity returns, a fresh take can make real progress again.
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1001));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
}

TEST(AsyncEncoderSink, HeldProgramAndIsoFramesRetryAfterOlderGenerationBudgetDrains) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = options.maxIsoVideoQueuePerSource = 1;
  options.maxStartupVideoQueue = options.maxVideoQueue;  // #1649: steady budget only
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(0));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_TRUE(raw->submitEntered.load());
  sink.submit(videoFrame(1));
  IsoSourceVideoFrame iso;
  iso.sourceId = "zoom:guest";
  iso.frame.frameId = 1;
  sink.submitIsoVideo({iso});
  sink.stopRecording();

  sink.start({"recording"}, {});
  sink.submit(videoFrame(2));
  iso.frame.frameId = 2;
  sink.submitIsoVideo({iso});
  EXPECT_EQ(sink.droppedVideoFrames() + sink.startupDroppedVideoFrames(), 2u);
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->submitCount.load(), 2);
  EXPECT_EQ(raw->isoVideoCount.load(), 1);
  EXPECT_EQ(sink.session().lifecycle->state, "preparing");

  // The producer holds these exact frames; their earlier rejected submissions
  // must not suppress them now that this generation has room to accept them.
  sink.submit(videoFrame(2));
  sink.submitIsoVideo({iso});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->submitCount.load(), 3);
  EXPECT_EQ(raw->lastFrameNumber.load(), 2);
  EXPECT_EQ(raw->isoVideoCount.load(), 2);
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
  EXPECT_EQ(sink.droppedVideoFrames() + sink.startupDroppedVideoFrames(), 2u);
}

// Video needed the concept audio already had (recordingStartupDroppedAudioPackets):
// the writer's open is SYNCHRONOUS, so 7-9 frames are shed at every record start
// while `recording.status` already reads "recording". No frame is missing from the
// file — the head is clipped — but those drops landed in the same counter as
// steady-state loss, and a judge that is fail-closed on any loss-counter increase
// therefore reported a clean run as failed.
TEST(AsyncEncoderSink, StartupSheddingIsCountedApartFromSteadyStateLoss) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = 2;
  options.maxStartupVideoQueue = 2;  // #1649: overflow the startup hold itself
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->startEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->startEntered.load());

  // The producer keeps submitting at frame rate behind the open, exactly as
  // renderVideoOutputTick does.
  for (int frame = 1; frame <= 10; ++frame) sink.submit(videoFrame(frame));
  EXPECT_GT(sink.startupDroppedVideoFrames(), 0u) << "startup shedding must be visible";
  EXPECT_EQ(sink.droppedVideoFrames(), 0u)
      << "and must NOT poison the steady-state counter the judges watch";
  EXPECT_EQ(sink.session().recordingStartupDroppedVideoFrames,
            static_cast<int64_t>(sink.startupDroppedVideoFrames()))
      << "the recording proof must carry it too";

  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  const auto startupAfterOpen = sink.startupDroppedVideoFrames();

  // Past the open, shedding is real steady-state loss again.
  raw->blockSubmit->store(true);
  sink.submit(videoFrame(100));
  const auto submitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < submitDeadline) {
    std::this_thread::yield();
  }
  for (int frame = 101; frame <= 110; ++frame) sink.submit(videoFrame(frame));
  EXPECT_GT(sink.droppedVideoFrames(), 0u) << "post-open shedding is steady-state loss";
  EXPECT_EQ(sink.startupDroppedVideoFrames(), startupAfterOpen)
      << "and must not be attributed to startup";
  raw->blockSubmit->store(false);
}

namespace {
void waitStartEntered(ControllableEncoder* raw) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->startEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
}
}  // namespace

// #1649: a Record start loses no Program frames. The writer's open is
// synchronous (233-544 ms measured, 14-33 frames at 60 fps); every frame the
// producer submits behind it is HELD and written in order once the writer is
// ready, and the hold lasts until that backlog has drained, so the steady cap
// cannot shed it the moment the first frame commits.
TEST(AsyncEncoderSink, RecordStartHoldsEveryFrameSubmittedDuringTheOpen) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  ASSERT_TRUE(raw->startEntered.load());
  for (int frame = 1; frame <= 40; ++frame) sink.submit(videoFrame(frame));  // ~670 ms at 60 fps
  raw->blockStart->store(false);
  // Frames keep arriving while the backlog drains.
  for (int frame = 41; frame <= 60; ++frame) sink.submit(videoFrame(frame));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 0u);
  EXPECT_EQ(sink.droppedVideoFrames(), 0u);
  EXPECT_EQ(raw->submitCount.load(), 60);
  EXPECT_EQ(raw->lastFrameNumber.load(), 60) << "written in order";
}

// #1649: the inner writer keeps its own startup budget until the held backlog has
// drained. Its steady budget latched while this sink was still bursting the backlog
// in, and a burst overflowed its 166 ms audio budget (1 packet in 3 of 20 live starts).
TEST(AsyncEncoderSink, InnerWriterKeepsItsStartupBudgetUntilTheHeldBacklogDrains) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 30; ++frame) sink.submit(videoFrame(frame));
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  {
    std::lock_guard<std::mutex> lock(raw->backlogMutex);
    ASSERT_EQ(raw->backlogSignals.size(), 1u) << "pending is raised once Start is applied";
    EXPECT_TRUE(raw->backlogSignals[0].first);
    EXPECT_EQ(raw->backlogSignals[0].second, 0) << "before the backlog is written";
  }
  sink.submit(videoFrame(31));  // the take is back within its steady cap: the hold ends
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  std::lock_guard<std::mutex> lock(raw->backlogMutex);
  ASSERT_EQ(raw->backlogSignals.size(), 2u);
  EXPECT_FALSE(raw->backlogSignals[1].first) << "released only after the drain";
  EXPECT_GE(raw->backlogSignals[1].second, 30) << "every held frame was written first";
}

// Review of #1657: a writer open that never returns must not pin the startup hold.
// Past the preparation timeout the take fails loudly, its held frames are released
// (counted) and admission stops; the late return of the open cannot revive it.
TEST(AsyncEncoderSink, HungWriterOpenFailsTheTakeLoudlyAndReleasesTheHold) {
  AsyncEncoderSink::Options options;
  options.preparationTimeout = std::chrono::milliseconds(200);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 20; ++frame) sink.submit(videoFrame(frame));
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 0u) << "held while the open runs";
  std::this_thread::sleep_for(std::chrono::milliseconds(260));
  sink.submit(videoFrame(21));  // the producer's next frame trips the watchdog
  auto session = sink.session();
  ASSERT_TRUE(session.lifecycle);
  EXPECT_EQ(session.lifecycle->state, "failed");
  EXPECT_EQ(session.lifecycle->health, "failed");
  ASSERT_TRUE(session.lifecycle->error.has_value());
  EXPECT_NE(session.lifecycle->error->find("did not open within"), std::string::npos) << *session.lifecycle->error;
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 20u) << "the held frames were released, and counted";
  EXPECT_EQ(sink.evidence().queueDepth, 0u) << "nothing is pinned any more";
  sink.submit(videoFrame(22));
  EXPECT_EQ(sink.evidence().queueDepth, 0u) << "admission stopped";
  raw->blockStart->store(false);  // the open finally returns
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->submitCount.load(), 0);
  EXPECT_EQ(sink.session().lifecycle->state, "failed") << "a late open cannot revive the take";
}

// Review of #1657 (round 2): the watchdog runs on a timer. A hung open fails the
// take even when the producer submits nothing more (the upstream stalled too).
TEST(AsyncEncoderSink, HungOpenFailsOnTheTimerWithoutAnotherSubmission) {
  AsyncEncoderSink::Options options;
  options.preparationTimeout = std::chrono::milliseconds(200);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 5; ++frame) sink.submit(videoFrame(frame));
  // The read-time preparation check (#1652) can show "failed" at the same instant;
  // wait for the WATCHDOG's own outcome: its message and the released hold.
  const auto watchdogFired = [&] {
    const auto s = sink.session();
    return s.lifecycle && s.lifecycle->error && s.lifecycle->error->find("did not open within") != std::string::npos;
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!watchdogFired() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  const auto session = sink.session();
  EXPECT_EQ(session.lifecycle->state, "failed");
  ASSERT_TRUE(session.lifecycle->error.has_value());
  EXPECT_NE(session.lifecycle->error->find("did not open within"), std::string::npos);
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 5u);
  EXPECT_EQ(sink.evidence().queueDepth, 0u) << "nothing pinned, with no submission after the timeout";
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
}

// Review of #1657 (round 2): timeout and open-complete are decided under one lock,
// one winner. Watchdog first: the take stays failed and the writer that opened too
// late is closed at once. Open first: no failure.
TEST(AsyncEncoderSink, TimeoutAndOpenCompleteHaveExactlyOneWinner) {
  {
    AsyncEncoderSink::Options options;
    options.preparationTimeout = std::chrono::milliseconds(150);
    auto inner = std::make_unique<ControllableEncoder>();
    auto* raw = inner.get();
    raw->blockStart->store(true);
    AsyncEncoderSink sink(std::move(inner), options);
    sink.start({"recording"}, {});
    waitStartEntered(raw);
    // Wait for the WATCHDOG's decision, not just "failed": #1652's read-time
    // preparation check can show the take failed before the watchdog has run.
    const auto watchdogFired = [&] {
      const auto s = sink.session();
      return s.lifecycle && s.lifecycle->error && s.lifecycle->error->find("did not open within") != std::string::npos;
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!watchdogFired() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ASSERT_TRUE(watchdogFired());
    raw->blockStart->store(false);  // the open returns after the watchdog won
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
    EXPECT_EQ(raw->stopCount.load(), 1) << "the late-opened writer was closed";
    EXPECT_EQ(sink.session().lifecycle->state, "failed");
    sink.submit(videoFrame(1));
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
    EXPECT_EQ(raw->submitCount.load(), 0) << "no media after the timeout won";
  }
  {
    AsyncEncoderSink::Options options;
    options.preparationTimeout = std::chrono::milliseconds(400);
    auto inner = std::make_unique<ControllableEncoder>();
    auto* raw = inner.get();
    raw->blockStart->store(true);
    AsyncEncoderSink sink(std::move(inner), options);
    sink.start({"recording"}, {});
    waitStartEntered(raw);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    raw->blockStart->store(false);  // the open returns first
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
    sink.submit(videoFrame(1));
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // well past the timeout
    EXPECT_NE(sink.session().lifecycle->state, "failed");
    EXPECT_EQ(raw->stopCount.load(), 0);
    EXPECT_EQ(raw->submitCount.load(), 1);
  }
  // Final review: a real race. The open returns AT the timeout, many times; each
  // round has exactly one winner: failed with the late writer closed and no media,
  // or applied with media and nothing closed. Never both, never neither.
  int timeoutWon = 0, openWon = 0;
  for (int round = 0; round < 40; ++round) {
    AsyncEncoderSink::Options options;
    options.preparationTimeout = std::chrono::milliseconds(30);
    auto inner = std::make_unique<ControllableEncoder>();
    auto* raw = inner.get();
    raw->blockStart->store(true);
    AsyncEncoderSink sink(std::move(inner), options);
    sink.start({"recording"}, {});
    waitStartEntered(raw);
    std::this_thread::sleep_for(std::chrono::microseconds(29'000 + (round % 5) * 500));  // around the timeout
    raw->blockStart->store(false);
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
    sink.submit(videoFrame(1));
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));  // past the timeout either way
    const bool failed = sink.session().lifecycle->state == "failed";
    if (failed) {
      ++timeoutWon;
      EXPECT_EQ(raw->stopCount.load(), 1) << "round " << round << ": the late writer was closed";
      EXPECT_EQ(raw->submitCount.load(), 0) << "round " << round << ": no media after the timeout won";
    } else {
      ++openWon;
      EXPECT_EQ(raw->stopCount.load(), 0) << "round " << round << ": nothing closed when the open won";
      EXPECT_EQ(raw->submitCount.load(), 1) << "round " << round << ": media flows when the open won";
    }
  }
  EXPECT_EQ(timeoutWon + openWon, 40);
  std::cout << "[race] timeout won " << timeoutWon << ", open won " << openWon << " of 40\n";
}

// Final review of #1657: take N's open hangs past the timeout (the watchdog fails
// N), the operator presses Record again (N+1), THEN N's open returns. It is late:
// it never marks N+1 applied (that would disarm N+1's watchdog), and that writer
// is closed. N+1's own open is still watched: a second hang fails N+1 too.
TEST(AsyncEncoderSink, AnOpenReturningAfterTheNextRecordIsLateAndTheNextOpenIsStillWatched) {
  AsyncEncoderSink::Options options;
  options.preparationTimeout = std::chrono::milliseconds(150);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);  // every open hangs until released one by one
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  const auto failedWithWatchdog = [&] {
    const auto s = sink.session();
    return s.lifecycle && s.lifecycle->state == "failed" && s.lifecycle->error &&
        s.lifecycle->error->find("did not open within") != std::string::npos;
  };
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!failedWithWatchdog() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  ASSERT_TRUE(failedWithWatchdog()) << "take N failed on the watchdog";
  sink.start({"recording"}, {});  // N+1, queued behind N's hung open
  raw->releasedStarts->store(1);  // N's open returns now; N+1's will hang
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while ((raw->stopCount.load() < 1 || raw->startCalls.load() < 2) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  EXPECT_EQ(raw->stopCount.load(), 1) << "N's late-opened writer was closed";
  ASSERT_EQ(raw->startCalls.load(), 2) << "N+1's open is running (and hangs)";
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!failedWithWatchdog() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_TRUE(failedWithWatchdog()) << "N+1's hung open is still watched and fails";
  raw->blockStart->store(false);  // N+1's open finally returns: late too
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->stopCount.load(), 2) << "N+1's late-opened writer was closed too";
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->submitCount.load(), 0) << "no media into a failed take";
}

// Final review of #1657: a Start belonging to a REPLACED take (not timed out; its
// own Stop is queued behind it) returns after the next Record. It must never mark
// the CURRENT take applied, which would disarm that take's watchdog. Its writer is
// closed by its own queued Stop, not a second time.
TEST(AsyncEncoderSink, AReplacedTakesLateOpenNeverDisarmsTheCurrentTakesWatchdog) {
  AsyncEncoderSink::Options options;
  options.preparationTimeout = std::chrono::milliseconds(300);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);  // every open hangs until released one by one
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});  // take N
  waitStartEntered(raw);
  sink.stopRecording();           // Stop N, queued behind N's open
  sink.start({"recording"}, {});  // take N+1 replaces N, well inside N's timeout
  raw->releasedStarts->store(1);  // N's open returns now (not timed out); N+1's hangs
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while ((raw->stopCount.load() < 1 || raw->startCalls.load() < 2) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  EXPECT_EQ(raw->stopCount.load(), 1) << "N closed once, by its own Stop";
  ASSERT_EQ(raw->startCalls.load(), 2) << "N+1's open is running (and hangs)";
  const auto failedWithWatchdog = [&] {
    const auto s = sink.session();
    return s.lifecycle && s.lifecycle->state == "failed" && s.lifecycle->error &&
        s.lifecycle->error->find("did not open within") != std::string::npos;
  };
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!failedWithWatchdog() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_TRUE(failedWithWatchdog()) << "N's late open did not disarm N+1's watchdog";
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->stopCount.load(), 2) << "N+1's late writer (the watchdog failed it) closed once";
}

// Final review of #1657: while a previous take's close holds the queued take's
// preparation clock, the watchdog waits (250 ms ticks or the close ceiling); it
// does not spin at 1 ms on the already-passed deadline.
TEST(AsyncEncoderSink, TheWatchdogDoesNotSpinWhileACloseHoldsTheQueuedTake) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(40);
  options.finalizeCeiling = std::chrono::milliseconds(5000);
  options.preparationTimeout = std::chrono::milliseconds(100);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);
  raw->progressWhileStopping->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  sink.start({"recording"}, {});  // queued behind the close
  std::this_thread::sleep_for(std::chrono::milliseconds(150));  // the queued take's own deadline has passed
  const auto before = sink.watchdogWakeupsForTest();
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  const auto wakeups = sink.watchdogWakeupsForTest() - before;
  const auto held = sink.session();
  raw->blockStop->store(false);
  (void)sink.drainForTest(std::chrono::seconds(2));
  EXPECT_LE(wakeups, 6u) << "the watchdog woke " << wakeups << " times in 600 ms (a 1 ms spin is ~600)";
  ASSERT_TRUE(held.lifecycle);
  EXPECT_NE(held.lifecycle->state, "failed") << "the close still holds the queued take";
}

// Review of #1657: Stop while frames are held behind the open. The Stop barrier
// is FIFO behind them, so every held frame is written before Finalize and the
// take completes; the next take starts with a fresh hold.
TEST(AsyncEncoderSink, StopDuringTheHoldWritesEveryHeldFrameThenFinalizes) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 30; ++frame) sink.submit(videoFrame(frame));
  sink.stopRecording();  // operator stops before the writer even opened
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->submitCount.load(), 30) << "every held frame written before Finalize";
  EXPECT_EQ(raw->lastFrameNumber.load(), 30);
  EXPECT_EQ(raw->stopCount.load(), 1);
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 0u);
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "completed");

  raw->startEntered.store(false);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(31));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->submitCount.load(), 31);
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
}

// #1649: the hold is bounded in bytes as well as frames. Past the byte budget
// the take's oldest held frame is shed and COUNTED (never silent).
TEST(AsyncEncoderSink, RecordStartHoldIsBoundedInBytes) {
  AsyncEncoderSink::Options options;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  auto frameWithPixels = [](int64_t number) {
    auto frame = videoFrame(number);
    frame.programNv12Shared = std::make_shared<const std::vector<uint8_t>>(1024, uint8_t{0});
    return frame;
  };
  options.maxStartupVideoBytes = 10 * 1024;  // ten of these frames
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 15; ++frame) sink.submit(frameWithPixels(frame));
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 5u);
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(raw->submitCount.load(), 10);
  EXPECT_EQ(raw->lastFrameNumber.load(), 15) << "the newest frames are kept";
}

// #1649: once the startup backlog has drained, the steady-state cap is back:
// a writer that falls behind later still sheds (and counts) at maxVideoQueue.
TEST(AsyncEncoderSink, SteadyStateCapReturnsAfterTheStartupBacklogDrains) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = 3;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 20; ++frame) sink.submit(videoFrame(frame));
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  ASSERT_EQ(raw->submitCount.load(), 20);
  sink.submit(videoFrame(21));  // ends the hold: the take is within the steady cap
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  raw->blockSubmit->store(true);
  raw->submitEntered.store(false);
  sink.submit(videoFrame(22));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  for (int frame = 23; frame <= 30; ++frame) sink.submit(videoFrame(frame));
  EXPECT_EQ(sink.droppedVideoFrames(), 5u) << "8 queued behind a blocked write, cap 3";
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 0u);
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
}

// #1649: a take's proof reports ITS losses. The sink's counters are lifetime
// totals, and every later take used to report every earlier take's startup drops.
TEST(AsyncEncoderSink, RecordingProofCountsOnlyThisTakesStartupDrops) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = 2;
  options.maxStartupVideoQueue = 2;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  waitStartEntered(raw);
  for (int frame = 1; frame <= 10; ++frame) sink.submit(videoFrame(frame));
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  ASSERT_EQ(sink.session().recordingStartupDroppedVideoFrames, 8);
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));

  sink.start({"recording"}, {});  // opens at once: nothing shed
  sink.submit(videoFrame(11));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
  EXPECT_EQ(sink.session().recordingStartupDroppedVideoFrames, 0);
  EXPECT_EQ(sink.session().encoderQueueDroppedVideoFrames, 0);
  EXPECT_EQ(sink.startupDroppedVideoFrames(), 8u) << "the lifetime counter keeps the total";
}

TEST(AsyncEncoderSink, PreviousRecordingProgressCannotEndTheNextStartupWindow) {
  AsyncEncoderSink::Options options;
  options.maxVideoQueue = 2;
  options.maxStartupVideoQueue = 2;  // #1649: overflow the startup hold itself
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  // Hold Configure until the producer has opened the next generation. Its
  // retained old frame count must not close the new take's startup window.
  raw->blockConfigure->store(true);
  RecordingSessionRequest next;
  next.sessionId = "second-take";
  sink.configureRecording(next);
  raw->startEntered.store(false);
  raw->blockStart->store(true);
  sink.start({"recording"}, {});
  raw->blockConfigure->store(false);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->startEntered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  const bool entered = raw->startEntered.load();
  for (int frame = 2; frame <= 11; ++frame) sink.submit(videoFrame(frame));
  const auto startup = sink.startupDroppedVideoFrames();
  const auto steady = sink.droppedVideoFrames();
  raw->blockStart->store(false);
  ASSERT_TRUE(entered);
  EXPECT_EQ(startup, 8u);
  EXPECT_EQ(steady, 0u);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
}

// ISO-3 (fidelity): framesWritten on an ISO stream is an APPEND count, so nothing
// could tell a stem full of distinct pictures from a stem full of repeats — which
// made any change to the ISO cadence unverifiable.
TEST(AsyncEncoderSink, IsoVideoFidelityIsCountedPerSource) {
  AsyncEncoderSink sink(std::make_unique<ControllableEncoder>());
  sink.start({"recording"}, {});
  const auto submitIso = [&](const char* sourceId, int64_t frameId) {
    IsoSourceVideoFrame iso;
    iso.sourceId = sourceId;
    iso.frame.frameId = frameId;
    sink.submitIsoVideo({iso});
  };
  submitIso("zoom:host", 1);
  submitIso("zoom:host", 2);
  submitIso("zoom:host", 2);  // held frame re-served
  submitIso("zoom:guest", 7);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  const auto evidence = sink.evidence();
  const auto host = evidence.isoVideoBySource.find("zoom:host");
  ASSERT_NE(host, evidence.isoVideoBySource.end());
  EXPECT_EQ(host->second.submitted, 2u);
  EXPECT_EQ(host->second.duplicateRejected, 1u);
  EXPECT_EQ(host->second.written, 2u);
  const auto guest = evidence.isoVideoBySource.find("zoom:guest");
  ASSERT_NE(guest, evidence.isoVideoBySource.end());
  EXPECT_EQ(guest->second.submitted, 1u);
  EXPECT_EQ(guest->second.duplicateRejected, 0u);
  EXPECT_EQ(guest->second.written, 1u);
}

TEST(AsyncEncoderSink, StopRecordingIsNonBlockingEvenWhenWriterIsStuck) {
  // The caller holds coreMutex, so stop-recording must return instantly and let
  // the finalize happen on the writer thread — never stall the operator/render.
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);  // finalize would block if it ran on the caller
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});

  const auto t0 = std::chrono::steady_clock::now();
  sink.stopRecording();
  const auto elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_LT(elapsedMs, 500) << "stop-recording blocked the caller on the stuck finalize";

  raw->blockStop->store(false);  // release so the writer can finalize + exit cleanly
}

TEST(AsyncEncoderSink, ProgramMediaRunsBetweenIndividualIsoEncodes) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockIsoSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  std::vector<IsoSourceVideoFrame> isoFrames;
  for (int source = 0; source < 8; ++source) {
    IsoSourceVideoFrame frame;
    frame.sourceId = "zoom:" + std::to_string(source + 1);
    isoFrames.push_back(std::move(frame));
  }
  sink.submitIsoVideo(isoFrames);
  const auto enteredDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->isoSubmitEntered.load() && std::chrono::steady_clock::now() < enteredDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(raw->isoSubmitEntered.load());

  for (int number = 1; number <= 5; ++number) {
    sink.submit(videoFrame(number));
  }
  raw->blockIsoSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  EXPECT_EQ(raw->isoVideoCount.load(), 8);
  EXPECT_GT(raw->programCountAtSecondIso.load(), 0)
      << "the writer encoded consecutive ISO sources while Program video was waiting";
  EXPECT_LE(raw->programCountAtSecondIso.load(), 4)
      << "continuous Program traffic starved the next ISO encode";
}

TEST(AsyncEncoderSink, HeldProgramAndIsoFramesDoNotFloodTheQueueOrCountAsDrops) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {"zoom:A"});

  auto program = videoFrame(42);
  IsoSourceVideoFrame iso;
  iso.sourceId = "zoom:A";
  iso.frame.frameId = 77;
  for (int tick = 0; tick < 500; ++tick) {
    sink.submit(program);
    sink.submitIsoVideo({iso});
  }

  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->submitCount.load(), 1);
  EXPECT_EQ(raw->isoVideoCount.load(), 1);
  EXPECT_EQ(sink.droppedVideoFrames(), 0u)
      << "held frames were reported as encoder capacity drops";
}

// #1674: a Program-buffer held repeat carries the frame number it repeats; the
// producer-side dedup must still accept it (it is a counted repeated picture,
// not a re-submission) and must not make it the dedup identity.
TEST(AsyncEncoderSink, ProgramBufferHeldRepeatsPassTheDuplicateFilter) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  auto real = videoFrame(42);
  sink.submit(real);
  for (int i = 0; i < 2; ++i) {
    auto held = videoFrame(42);
    held.programBufferHeld = true;
    held.deliverySequence = 2 + i;
    sink.submit(held);
  }
  sink.submit(real);            // a true re-submission is still suppressed
  sink.submit(videoFrame(43));  // the next real frame is accepted
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->submitCount.load(), 4) << "42, two held repeats, 43";
  EXPECT_EQ(sink.droppedVideoFrames(), 0u);
}

TEST(AsyncEncoderSink, StopDrainsAcceptedMediaBeforeFinalizingAndRejectsLateMedia) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});

  // Pin the writer inside one media item, then build a representative backlog.
  sink.submit(videoFrame(1));
  const auto enteredDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < enteredDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(raw->submitEntered.load());
  for (int frame = 2; frame <= 5; ++frame) {
    sink.submit(videoFrame(frame));
  }
  const float pcm[4] = {0.1f, -0.1f, 0.2f, -0.2f};
  for (int packet = 0; packet < 5; ++packet) {
    sink.submitAudio(pcm, 2, 2, 48000);
  }

  sink.stopRecording();
  // Stop closes the producer gate synchronously. These must not be accepted
  // behind the Finalize barrier or contaminate a rapid next take.
  sink.submit(videoFrame(99));
  sink.submitAudio(pcm, 2, 2, 48000);
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  EXPECT_EQ(raw->stopCount.load(), 1);
  EXPECT_EQ(raw->submitCount.load(), 5)
      << "accepted program frames were discarded from the recording tail";
  EXPECT_EQ(raw->lastFrameNumber.load(), 5)
      << "a post-Stop frame crossed the Finalize barrier";
  EXPECT_EQ(raw->audioCount.load(), 5)
      << "accepted audio packets were discarded from the recording tail";
  EXPECT_EQ(sink.session().recordingStatus, "stopped");
  EXPECT_FALSE(sink.session().active);
}

TEST(AsyncEncoderSink, TeardownIsBoundedWhenWriterIsStuck) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(150);
  auto inner = std::make_unique<ControllableEncoder>();
  const auto blockSubmit = inner->blockSubmit;
  const auto destroyed = inner->destroyed;
  blockSubmit->store(true);  // wedge the writer inside a submit
  auto sink = std::make_unique<AsyncEncoderSink>(std::move(inner), options);
  sink->start({"recording"}, {});
  sink->submit(videoFrame(1));  // this one wedges the writer

  const auto t0 = std::chrono::steady_clock::now();
  sink.reset();  // destructor must not hang on the stuck writer
  const auto elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_LT(elapsedMs, 1500) << "teardown hung on the stuck finalize";

  // Never touch the wrapped encoder through a raw pointer after detach: it may
  // destroy itself immediately after observing the release. Shared test gates
  // let us release and positively observe destruction without a lifetime race.
  blockSubmit->store(false);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!destroyed->load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_TRUE(destroyed->load());
}


TEST(AsyncEncoderSink, LifecycleRequiresWriterProgressAndActualFinalizeCompletion) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "preparing");
  EXPECT_FALSE(sink.session().active);
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
  EXPECT_TRUE(sink.session().active);
  raw->blockStop->store(true);
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_TRUE(raw->stopEntered.load());
  EXPECT_EQ(sink.session().lifecycle->state, "finalizing");
  EXPECT_FALSE(sink.session().lifecycle->finalized);
  EXPECT_FALSE(sink.session().lifecycle->desiredActive);
  raw->blockStop->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "completed");
  EXPECT_TRUE(sink.session().lifecycle->finalized);
}

// #1638 review: a take stopped before any media names it (never a silent file).
TEST(AsyncEncoderSink, ImmediateStopFailsWithTheNamedNoMediaError) {
  AsyncEncoderSink sink(std::make_unique<ControllableEncoder>());
  sink.start({"recording"}, {});
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  const auto session = sink.session();
  ASSERT_TRUE(session.lifecycle);
  EXPECT_EQ(session.lifecycle->state, "failed");
  EXPECT_EQ(session.lifecycle->health, "failed");
  EXPECT_FALSE(session.lifecycle->finalized);
  ASSERT_TRUE(session.lifecycle->error.has_value());
  EXPECT_NE(session.lifecycle->error->find("Recording stopped before any media was written"), std::string::npos)
      << *session.lifecycle->error;
}

// #1638 review: "written" is ANY media. Program audio alone, or an ISO track
// alone, is a take that wrote media; stopping it early must not read "no media".
TEST(AsyncEncoderSink, EarlyStopWithOnlyAudioOrOnlyIsoStillCompletes) {
  {
    AsyncEncoderSink sink(std::make_unique<ControllableEncoder>());
    sink.start({"recording"}, {});
    std::vector<float> pcm(960 * 2, 0.1f);
    sink.submitAudioAt(pcm.data(), 960, 2, 48000, 1);
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
    sink.stopRecording();
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
    const auto session = sink.session();
    ASSERT_TRUE(session.lifecycle);
    EXPECT_EQ(session.lifecycle->state, "completed") << session.lifecycle->error.value_or("");
    EXPECT_TRUE(session.lifecycle->finalized);
  }
  {
    auto inner = std::make_unique<ControllableEncoder>();
    inner->reportIsoFramesInSession.store(true);
    AsyncEncoderSink sink(std::move(inner));
    sink.start({"recording"}, {"zoom:A"});
    IsoSourceVideoFrame iso;
    iso.sourceId = "zoom:A";
    sink.submitIsoVideo({iso});
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
    sink.stopRecording();
    ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
    const auto session = sink.session();
    ASSERT_TRUE(session.lifecycle);
    EXPECT_EQ(session.lifecycle->state, "completed") << session.lifecycle->error.value_or("");
    EXPECT_TRUE(session.lifecycle->finalized);
  }
}

// THE test this PR exists for. The old lifecycle latched "live" on the first
// written frame and never re-examined it, so a writer wedged inside the wrapped
// sink (a hung disk, a stuck Media Foundation call) reported a healthy recording
// for the rest of the show — the operator saw "Recording", the support bundle
// saw "live", and nothing anywhere said otherwise. The writer thread publishes a
// snapshot only when it APPLIES an item, so a wedge produces no further
// snapshots at all: freshness has to be re-decided at READ time, which is what
// this proves. The staleness budget is shortened so the decay is observed
// without a real-time sleep of the production budget.
TEST(AsyncEncoderSink, ProducingDecaysWhenTheWriterWedgesAndRecoversWhenItResumes) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  // #850: the "producing" assertions below make several session() reads after a
  // drain; with the 60 ms decay window a scheduler delay between two reads can
  // legitimately flip the second one to "interrupted". Judge the healthy phases
  // against a window no CI stall can cross, and shorten it only for the decay
  // phase, so the wedge detection itself is unchanged.
  constexpr int64_t kHealthyWindowMs = 60'000;
  sink.setProducingStaleMsForTest(kHealthyWindowMs);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
  EXPECT_TRUE(sink.session().active);

  // Wedge the writer inside submit(). No item completes from here on.
  raw->submitEntered.store(false);
  raw->blockSubmit->store(true);
  sink.submit(videoFrame(2));
  const auto entered = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < entered)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(raw->submitEntered.load());

  sink.setProducingStaleMsForTest(60);
  const auto decayed = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (sink.session().lifecycle->state == "producing" &&
         std::chrono::steady_clock::now() < decayed)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_EQ(sink.session().lifecycle->state, "interrupted");
  EXPECT_EQ(sink.session().lifecycle->health, "degraded");
  // A decayed destination is NOT reported as active output.
  EXPECT_FALSE(sink.session().active);
  // The judge reads the same decayed state through the evidence node.
  EXPECT_EQ(sink.evidence().lifecycleState, "interrupted");
  // Nothing has claimed completion, and the take is still desired.
  EXPECT_FALSE(sink.session().lifecycle->finalized);
  EXPECT_TRUE(sink.session().lifecycle->desiredActive);

  // Real progress resumes: the destination is producing again, not stuck in a
  // sticky failure it can never leave.
  // The 60 ms window stays in force: "producing" must come from frame 2's fresh
  // progress, not from a window wide enough to accept the pre-wedge timestamp.
  // One snapshot, so two separate reads cannot straddle the window (#850).
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  const auto recovered = sink.session();
  ASSERT_TRUE(recovered.lifecycle);
  EXPECT_EQ(recovered.lifecycle->state, "producing");
  EXPECT_TRUE(recovered.active);
}

// Stop reports that stopping has BEGUN. Between the request and the writer's
// finalize, no field anywhere may say the recording finished.
TEST(AsyncEncoderSink, StopReportsStoppingAndNeverCompletionUntilFinalizeReturns) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  raw->blockStop->store(true);
  sink.stopRecording();
  // Immediately after the (non-blocking) stop call, before the writer thread has
  // even dequeued the barrier.
  auto observed = sink.session();
  ASSERT_TRUE(observed.lifecycle);
  EXPECT_TRUE(observed.lifecycle->state == "stopping" || observed.lifecycle->state == "finalizing");
  EXPECT_FALSE(observed.lifecycle->finalized);
  EXPECT_FALSE(observed.active);
  EXPECT_FALSE(observed.lifecycle->desiredActive);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(raw->stopEntered.load());
  // Held inside Finalize: still not completed, and it does not decay into a
  // stale-progress state either — the Stop barrier owns this window.
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(sink.session().lifecycle->state, "finalizing");
    EXPECT_FALSE(sink.session().lifecycle->finalized);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  raw->blockStop->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "completed");
  EXPECT_TRUE(sink.session().lifecycle->finalized);
}

TEST(AsyncEncoderSink, OldFinalizeCannotCompleteOrReactivateNewGeneration) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  const auto first = sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  raw->blockStop->store(true);
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const auto second = sink.start({"recording"}, {});
  EXPECT_NE(first.lifecycle->sessionId, second.lifecycle->sessionId);
  raw->blockStop->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->sessionId, second.lifecycle->sessionId);
  EXPECT_EQ(sink.session().lifecycle->state, "preparing");
  EXPECT_FALSE(sink.session().lifecycle->finalized);
  EXPECT_TRUE(sink.session().lifecycle->desiredActive);
  EXPECT_FALSE(sink.session().active);
}

TEST(AsyncEncoderSink, WriterExceptionsReportFailureAndNextGenerationCanRecover) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->throwOnStart.store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  EXPECT_EQ(sink.session().lifecycle->error, "writer open failed");
  EXPECT_FALSE(sink.session().active);
  raw->throwOnStart.store(false);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
  raw->throwOnSubmit.store(true);
  sink.submit(videoFrame(2));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  EXPECT_EQ(sink.session().lifecycle->error, "disk write failed");
}

TEST(AsyncEncoderSink, FailedFinalizeNeverReportsCompletedOrFinalized) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  raw->throwOnStop.store(true);
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  EXPECT_EQ(sink.session().lifecycle->error, "finalize failed");
  EXPECT_FALSE(sink.session().lifecycle->finalized);
  EXPECT_FALSE(sink.session().active);
}


TEST(AsyncEncoderSink, StopWithoutWrittenMediaNeverClaimsCompletedRecording) {
  AsyncEncoderSink sink(std::make_unique<ControllableEncoder>());
  sink.start({"recording"}, {});
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  EXPECT_FALSE(sink.session().lifecycle->finalized);
  EXPECT_FALSE(sink.session().active);
  const auto first = sink.evidence();
  ASSERT_TRUE(sink.session().lifecycle->error.has_value());
  EXPECT_EQ(first.firstFailure, *sink.session().lifecycle->error);
  EXPECT_EQ(first.firstFailureGeneration, 1u);
  EXPECT_TRUE(first.firstFailureMs > 0);
  // A later successful writer call does not erase the first terminal failure.
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "completed");
  EXPECT_EQ(sink.evidence().firstFailure, first.firstFailure);
  EXPECT_EQ(sink.evidence().firstFailureGeneration, first.firstFailureGeneration);
  EXPECT_EQ(sink.evidence().firstFailureMs, first.firstFailureMs);
}


TEST(AsyncEncoderSink, ConfigureDoesNotCarryPreviousWriterErrorIntoNewTake) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  raw->reportWriteFailure.store(true);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  raw->reportWriteFailure.store(false);
  RecordingSessionRequest next;
  next.sessionId = "retry-take";
  sink.configureRecording(next);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(2));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
  EXPECT_FALSE(sink.session().lifecycle->error.has_value());
}


TEST(AsyncEncoderSink, RepeatedStopDuringFinalizeAndAfterCompletionIsIdempotent) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  raw->blockStop->store(true);
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_TRUE(raw->stopEntered.load());
  for (int i = 0; i < 1000; ++i) sink.stopRecording();
  EXPECT_EQ(sink.session().lifecycle->state, "finalizing");
  raw->blockStop->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->stopCount.load(), 1);
  EXPECT_EQ(sink.session().lifecycle->state, "completed");
  sink.stopRecording();
  EXPECT_EQ(sink.session().lifecycle->state, "completed");
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->stopCount.load(), 1);
}

TEST(AsyncEncoderSink, FailedWriterStillReceivesExactlyOneCleanupStop) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  raw->reportWriteFailure.store(true);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  for (int i = 0; i < 50; ++i) sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->stopCount.load(), 1);
  EXPECT_EQ(sink.session().lifecycle->state, "failed");
  EXPECT_FALSE(sink.session().lifecycle->desiredActive);
}

TEST(AsyncEncoderSink, AudioProducerTimestampSurvivesWriterQueue) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* probe = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  const float pcm[] = {0.1f, 0.2f};
  sink.submitAudioAt(pcm, 1, 2, 48000, 123456789);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(probe->lastAudioTimestamp.load(), 123456789);
  EXPECT_EQ(probe->audioCount.load(), 1);
}

TEST(AsyncEncoderSink, IndependentWriterLossSurvivesFinalizeAndNextSessionCanBeClean) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  raw->innerDroppedVideo.store(3);
  sink.submit(videoFrame(1));
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  auto result = sink.session();
  EXPECT_EQ(result.encoderQueueDroppedVideoFrames, 3);
  EXPECT_EQ(result.lifecycle->state, "completed");
  EXPECT_EQ(result.lifecycle->health, "degraded");
  EXPECT_FALSE(result.recordingWarning.empty());
  raw->innerDroppedVideo.store(0);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(2));
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->health, "healthy");
}

TEST(AsyncEncoderSink, IsoAudioSurvivesProgramCodecStartup) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  for (int i = 0; i < 20; ++i) {
    IsoSourceAudio audio;
    audio.sourceId = "zoom:test"; audio.frameCount = 960;
    audio.channels = 1; audio.sampleRate = 48000; audio.pcm.assign(960, 0.25f);
    audio.timelineTimestamp100ns = 1000000 + i * 200000;
    sink.submitIsoAudio({audio});
  }
  const auto lost = sink.droppedAudioPackets();
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(lost, 0u);
  EXPECT_EQ(raw->isoAudioCount.load(), 20);
}

TEST(AsyncEncoderSink, EightIsoSourcesSurviveABoundedProgramWriteStall) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink::Options options;
  options.maxIsoVideoQueuePerSource = 24;
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  raw->submitEntered.store(false);
  raw->blockSubmit->store(true);
  sink.submit(videoFrame(2));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  const bool entered = raw->submitEntered.load();
  for (int frame = 1; frame <= 24; ++frame) {
    std::vector<IsoSourceVideoFrame> batch;
    for (int source = 0; source < 8; ++source) {
      IsoSourceVideoFrame iso;
      iso.sourceId = "zoom:" + std::to_string(source);
      iso.frame.frameId = frame;
      batch.push_back(std::move(iso));
    }
    sink.submitIsoVideo(batch);
  }
  const auto lost = sink.droppedVideoFrames();
  raw->blockSubmit->store(false);
  ASSERT_TRUE(entered);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(lost, 0u);
  EXPECT_EQ(raw->isoVideoCount.load(), 192);
}

// #529: the per-source ISO drop must be charged to the source that actually
// LOST a picture, which is not the source whose frame is arriving.
//
// When the ISO budget is full and the arriving source has no pending frame of
// its own to replace, the sink evicts the OLDEST queued ISO picture — another
// source's. Charging the arrival made a slow guest read as the unhealthy one
// while the fast guest that really lost frames looked clean, and that spread is
// exactly what an operator reads off `encoderEvidence.isoVideoBySource` to
// decide which writer to investigate.
TEST(AsyncEncoderSink, AnEvictedIsoPictureIsChargedToItsOwnSourceNotTheArrivingOne) {
  AsyncEncoderSink::Options options;
  options.maxIsoVideoQueuePerSource = 2;
  options.maxStartupVideoQueue = 1;  // #1656: the steady per-source cap, not the startup hold
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});

  // Wedge the writer inside the Program submit so the ISO items queue behind it.
  sink.submit(videoFrame(0));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->submitEntered.load());

  const auto submitIso = [&](const char* sourceId, int64_t frameId) {
    IsoSourceVideoFrame iso;
    iso.sourceId = sourceId;
    iso.frame.frameId = frameId;
    sink.submitIsoVideo({iso});
  };
  // "fast" fills the whole ISO budget, then "slow" arrives with nothing of its
  // own pending — so fast's oldest picture is the one evicted.
  submitIso("zoom:fast", 1);
  submitIso("zoom:fast", 2);
  submitIso("zoom:slow", 1);
  submitIso("zoom:fast", 3);  // only fast is full; slow owns its own slots

  auto evidence = sink.evidence();
  const auto fast = evidence.isoVideoBySource.find("zoom:fast");
  const auto slow = evidence.isoVideoBySource.find("zoom:slow");
  ASSERT_NE(fast, evidence.isoVideoBySource.end());
  ASSERT_NE(slow, evidence.isoVideoBySource.end());
  EXPECT_EQ(fast->second.dropped, 1u) << "the evicted picture was fast's";
  EXPECT_EQ(slow->second.dropped, 0u) << "slow arrived and was accepted; it lost nothing";
  // The total is unchanged by the attribution fix — exactly one picture was lost.
  EXPECT_EQ(sink.droppedVideoFrames() + sink.startupDroppedVideoFrames(), 1u);

  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  evidence = sink.evidence();
  // And the survivors really were written: fast lost its first picture only.
  EXPECT_EQ(evidence.isoVideoBySource["zoom:fast"].written, 2u);
  EXPECT_EQ(evidence.isoVideoBySource["zoom:slow"].written, 1u);
}

// The incoming item IS the loser when nothing of its kind can be evicted for it
// (an older generation holds the whole budget), so it keeps the charge.
TEST(AsyncEncoderSink, ARefusedIsoPictureIsStillChargedToTheArrivingSource) {
  AsyncEncoderSink::Options options;
  options.maxIsoVideoQueuePerSource = 1;
  options.maxStartupVideoQueue = 1;  // #1656: the steady per-source cap, not the startup hold
  // The wedged writer is still inside the blocked Program submit at teardown,
  // so bound the destructor's finalize grace rather than paying the 4s default.
  options.finalizeGrace = std::chrono::milliseconds(200);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(0));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->submitEntered.load());

  IsoSourceVideoFrame held;
  held.sourceId = "zoom:held";
  held.frame.frameId = 1;
  sink.submitIsoVideo({held});
  sink.stopRecording();  // the older generation now owns the queued picture

  sink.start({"recording"}, {});
  IsoSourceVideoFrame arriving;
  arriving.sourceId = "zoom:held";
  arriving.frame.frameId = 1;
  sink.submitIsoVideo({arriving});

  const auto evidence = sink.evidence();
  const auto arrivingEvidence = evidence.isoVideoBySource.find("zoom:held");
  ASSERT_NE(arrivingEvidence, evidence.isoVideoBySource.end());
  EXPECT_EQ(arrivingEvidence->second.dropped, 1u)
      << "no victim to evict, so the arriving picture is the one lost";
  // Per-source ISO evidence is scoped to the take: `start()` clears the map, so
  // the current generation reuses the same identity. Its refused incoming
  // picture is charged; the accepted previous take's tail remains queued.
  EXPECT_EQ(evidence.isoVideoBySource.count("zoom:held"), 1u);

  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
}

// #529, round 2. The first fix throttled the per-ISO status rebuild inside the
// Media Foundation sink's SUBMIT path, and seven Windows-only
// EncoderRecordingSession tests failed: that sink's contract is that a caller
// which submits and then reads sees exact counts. The saving belongs here
// instead — AsyncEncoderSink's own header documents its session() as eventually
// consistent — and it is taken by reading the wrapped sink's FULL status less
// often, never by making that sink answer a read with stale numbers.
TEST(AsyncEncoderSink, TheWrappedSinksFullStatusIsNotReadOncePerItem) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});

  // Wedge the writer inside Program so a real burst accumulates behind it —
  // the shape that matters. With no backlog the gate deliberately reads every
  // time (a drained queue is a settled state, and there is slack to pay for
  // it); the saving exists precisely when the writer is falling behind.
  sink.submit(videoFrame(1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->submitEntered.load());

  const auto sessionsBefore = raw->sessionCalls.load();
  const auto progressBefore = raw->progressCalls.load();

  // One 60Hz tick's worth of ISO work, the shape MediaCore::renderIsoVideoTick
  // produces: eight sources enqueued together.
  for (int source = 0; source < 8; ++source) {
    IsoSourceVideoFrame iso;
    iso.sourceId = "zoom:guest" + std::to_string(source);
    iso.frame.frameId = 1;
    sink.submitIsoVideo({iso});
  }
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  const auto sessionReads = raw->sessionCalls.load() - sessionsBefore;
  const auto progressReads = raw->progressCalls.load() - progressBefore;

  // Every item still answers "did the writer move, and did it fail".
  EXPECT_GE(progressReads, 9) << "per-item progress must not be skipped";
  // The expensive full status is not paid per item. Bounded rather than exact:
  // how much of the burst is still queued when each item is applied depends on
  // scheduling. The point is that it is well below the item count.
  EXPECT_LT(sessionReads, progressReads)
      << "the full status was read as often as the cheap one — the split is not working";
}

// The other half of the same contract: reading less often must not cost
// accuracy once the writer is idle, which is the only moment a settled reading
// exists at all.
TEST(AsyncEncoderSink, TheSnapshotIsExactOnceTheBurstHasDrained) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  // Four, not a dozen: maxVideoQueue defaults to 6, and overflowing it is the
  // drop-to-latest policy doing its job, not a freshness question.
  for (int frameNumber = 1; frameNumber <= 4; ++frameNumber) {
    sink.submit(videoFrame(frameNumber));
  }
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));

  EXPECT_EQ(raw->submitCount.load(), 4);
  // Published state reflects every accepted frame, not a value from mid-burst.
  EXPECT_EQ(sink.evidence().programVideoWritten, 4);
  EXPECT_EQ(sink.session().recordingVideoFrameCount, 4);
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
}

TEST(AsyncEncoderSink, AFinalizeTimeoutIsCountedOnceWithoutClaimingCompletion) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(20);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  const bool opened = sink.drainForTest(std::chrono::seconds(2));
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  const auto first = sink.evidence(), second = sink.evidence();
  const auto pending = sink.session();
  raw->blockStop->store(false);
  const bool drained = sink.drainForTest(std::chrono::seconds(2));
  EXPECT_TRUE(opened); EXPECT_TRUE(drained);
  EXPECT_EQ(first.finalizeTimeouts, 1u); EXPECT_EQ(second.finalizeTimeouts, 1u);
  EXPECT_EQ(first.finalizeResult, "timeout");
  ASSERT_TRUE(pending.lifecycle);
  EXPECT_EQ(pending.lifecycle->state, "finalizing");
  EXPECT_FALSE(pending.lifecycle->finalized);
  EXPECT_EQ(sink.evidence().finalizeResult, "returned");
}

// #1636 review: a close that is still making progress past the grace is
// "finalizing", never "timeout"; it times out only when progress stops or the
// close ceiling passes.
TEST(AsyncEncoderSink, AProgressingCloseIsFinalizingNotATimeout) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(40);
  options.finalizeCeiling = std::chrono::milliseconds(5000);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);
  raw->progressWhileStopping->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(150));  // well past the 40 ms grace
  const auto progressing = sink.evidence();
  // Progress stops: after the grace with nothing moving, it is a timeout.
  raw->progressWhileStopping->store(false);
  (void)sink.evidence();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto stalled = sink.evidence();
  raw->blockStop->store(false);
  const bool drained = sink.drainForTest(std::chrono::seconds(2));
  EXPECT_EQ(progressing.finalizeResult, "finalizing");
  EXPECT_EQ(progressing.finalizeTimeouts, 0u);
  EXPECT_EQ(stalled.finalizeResult, "timeout");
  EXPECT_EQ(stalled.finalizeTimeouts, 1u);
  EXPECT_TRUE(drained);
  EXPECT_EQ(sink.evidence().finalizeResult, "returned");
}

// The same close past the ceiling, still progressing, is a timeout.
TEST(AsyncEncoderSink, AProgressingCloseTimesOutAtTheCeiling) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(40);
  options.finalizeCeiling = std::chrono::milliseconds(120);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);
  raw->progressWhileStopping->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const auto overCeiling = sink.evidence();
  raw->blockStop->store(false);
  const bool drained = sink.drainForTest(std::chrono::seconds(2));
  EXPECT_EQ(overCeiling.finalizeResult, "timeout");
  EXPECT_TRUE(drained);
}

// #1636 review: a Start pressed while the previous take is still closing
// waits for that close on the writer lane. It says so, and the wait is not
// counted against its own preparation: a close longer than the preparation
// timeout must not fail the next take.
TEST(AsyncEncoderSink, AStartQueuedBehindALongCloseSaysSoAndIsNotFailedByIt) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(40);
  options.preparationTimeout = std::chrono::milliseconds(200);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);
  raw->progressWhileStopping->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  sink.start({"recording"}, {});  // queued behind the close
  std::this_thread::sleep_for(std::chrono::milliseconds(400));  // twice the preparation timeout
  const auto waiting = sink.evidence();
  const auto queued = sink.session();
  raw->blockStop->store(false);
  const bool applied = sink.drainForTest(std::chrono::seconds(2));
  sink.submit(videoFrame(2));
  const bool drained = sink.drainForTest(std::chrono::seconds(2));
  const auto after = sink.evidence();
  const auto started = sink.session();
  EXPECT_TRUE(waiting.startWaitingForClose);
  ASSERT_TRUE(queued.lifecycle);
  EXPECT_NE(queued.lifecycle->state, "failed") << "the previous take's close failed the queued take";
  EXPECT_TRUE(applied); EXPECT_TRUE(drained);
  EXPECT_FALSE(after.startWaitingForClose);
  EXPECT_GE(after.startWaitedForCloseMs, 300);
  ASSERT_TRUE(started.lifecycle);
  EXPECT_NE(started.lifecycle->state, "failed");
}

// #1636 re-review: the hold a running close puts on a queued take's
// preparation clock ends at the close ceiling. A wrapped sink with no
// progress signal whose Stop never returns cannot keep the next take from
// ever reporting its preparation failure.
TEST(AsyncEncoderSink, ACloseThatNeverReturnsHoldsTheQueuedTakeOnlyUntilTheCeiling) {
  AsyncEncoderSink::Options options;
  options.finalizeGrace = std::chrono::milliseconds(40);
  options.finalizeCeiling = std::chrono::milliseconds(300);
  options.preparationTimeout = std::chrono::milliseconds(100);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStop->store(true);  // no progress signal: closeProgress() stays 0
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  sink.stopRecording();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->stopEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  sink.start({"recording"}, {});  // queued behind the close
  std::this_thread::sleep_for(std::chrono::milliseconds(150));  // past the preparation timeout, inside the ceiling
  const auto held = sink.session();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // past the ceiling
  const auto released = sink.session();
  raw->blockStop->store(false);
  (void)sink.drainForTest(std::chrono::seconds(2));
  ASSERT_TRUE(held.lifecycle);
  ASSERT_TRUE(released.lifecycle);
  EXPECT_NE(held.lifecycle->state, "failed") << "the close no longer held the queued take inside the ceiling";
  EXPECT_EQ(released.lifecycle->state, "failed") << "a close past its ceiling still hid the queued take's timeout";
}

TEST(AsyncEncoderSink, AudioSampleIdentityIncludesDroppedPacketsAndResetsOnNewTake) {
  AsyncEncoderSink::Options options;
  options.maxAudioQueue = 2;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  std::vector<float> pcm(1920, 0.2f);
  for (int i = 0; i < 3; ++i) sink.submitAudioAt(pcm.data(), 960, 2, 48000, 100 + i);
  raw->blockSubmit->store(false);
  const bool drained = sink.drainForTest(std::chrono::seconds(2));
  EXPECT_TRUE(drained);
  ASSERT_EQ(raw->audioPositions.size(), 2u);
  ASSERT_TRUE(raw->audioPositions[0]); ASSERT_TRUE(raw->audioPositions[1]);
  EXPECT_EQ(*raw->audioPositions[0], 960u); EXPECT_EQ(*raw->audioPositions[1], 1920u);
  sink.stopRecording();
  sink.start({"recording"}, {});
  sink.submitAudioAt(pcm.data(), 960, 2, 48000, 300);
  EXPECT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  ASSERT_EQ(raw->audioPositions.size(), 3u);
  ASSERT_TRUE(raw->audioPositions[2]); EXPECT_EQ(*raw->audioPositions[2], 0u);
}

TEST(AsyncEncoderSink, IdleFileFailureIsRetainedAndStopsFurtherMediaInTheTake) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  raw->reportIdleFailure();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (sink.evidence().firstFailure.empty() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_EQ(sink.evidence().firstFailure, "file worker failed while dispatch idle");
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->submitCount.load(), 0);
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->stopCount.load(), 1);
}

TEST(AsyncEncoderSink, ProgramProgressCannotClaimRecordingBeforeSelectedIsosCommit) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->allWritersCommitted.store(false);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {"zoom:101"});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  ASSERT_TRUE(sink.session().lifecycle.has_value());
  EXPECT_EQ(sink.session().lifecycle->state, "preparing");
  EXPECT_FALSE(sink.session().active);
  raw->allWritersCommitted.store(true);
  sink.submit(videoFrame(2));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "producing");
  EXPECT_TRUE(sink.session().active);
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
}

TEST(AsyncEncoderSink, MissingSelectedWriterTimesOutWithoutClaimingRecording) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->allWritersCommitted.store(false);
  AsyncEncoderSink::Options options;
  options.preparationTimeout = std::chrono::milliseconds(30);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {"zoom:missing"});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const auto expired = sink.session();
  ASSERT_TRUE(expired.lifecycle.has_value());
  EXPECT_EQ(expired.lifecycle->state, "failed");
  EXPECT_FALSE(expired.active);
  EXPECT_NE(expired.lifecycle->error.value_or("").find("preparation timed out"), std::string::npos);
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(raw->stopCount.load(), 1);
}

TEST(AsyncEncoderSink, StopDuringPreparingNeverReportsProducing) {
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->allWritersCommitted.store(false);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {"zoom:waiting"});
  sink.submit(videoFrame(1));
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sink.session().lifecycle->state, "preparing");
  sink.stopRecording();
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(2)));
  EXPECT_FALSE(sink.session().active);
  EXPECT_NE(sink.session().lifecycle->state, "producing");
}

TEST(AsyncEncoderSink, AudioShedBehindASlowStartIsStartupLossNotABlockedWriter) {
  // #1042 B1: Start applies slowly (synchronous open, capacity-probe wait) while
  // 20 ms audio packets keep arriving. Overflowing the 96-packet budget there is
  // head-of-show shedding: it must not reach the steady-state counter, mediaLost
  // or the "a file writer's queue was full" warning the zero-tolerance gate reads.
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockStart->store(true);
  AsyncEncoderSink sink(std::move(inner));
  sink.start({"recording"}, {});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->startEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->startEntered.load());

  const float pcm[4] = {0.1f, 0.1f, 0.1f, 0.1f};
  for (int packet = 0; packet < 150; ++packet) sink.submitAudio(pcm, 2, 2, 48000);
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));

  const auto session = sink.session();
  EXPECT_GT(session.recordingStartupDroppedAudioPackets, 0) << "the shedding stays visible";
  EXPECT_EQ(session.encoderQueueDroppedAudioPackets, 0);
  EXPECT_EQ(sink.droppedAudioPackets(), 0u);
  EXPECT_EQ(session.recordingWarning.find("queue was full"), std::string::npos) << session.recordingWarning;
}

TEST(AsyncEncoderSink, AudioShedAfterStartAppliedBehindAStuckFirstWriteIsRealLoss) {
  // #1042 S5: the audio startup bucket is the Start-outstanding window only. Once
  // the writers are open (Start applied), a first WriteSample that wedges and
  // overflows the audio budget is a blocked writer (#1030 class): droppedAudio.
  AsyncEncoderSink::Options options;
  options.maxAudioQueue = 2;
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->submitEntered.load());

  const float pcm[2] = {0.1f, -0.1f};
  for (int packet = 0; packet < 20; ++packet) sink.submitAudio(pcm, 1, 2, 48000);
  EXPECT_GT(sink.droppedAudioPackets(), 0u) << "stuck first write after open is real loss";
  EXPECT_EQ(sink.startupDroppedAudioPackets(), 0u);
  raw->blockSubmit->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
}

TEST(AsyncEncoderSink, ExpiredPreparationClockIsNotResetByALateStartApply) {
  // #1042 S6: a take already read as failed (> preparationTimeout behind a backlog)
  // must not flip back to requested when the writer finally applies Start.
  AsyncEncoderSink::Options options;
  options.preparationTimeout = std::chrono::milliseconds(150);
  auto inner = std::make_unique<ControllableEncoder>();
  auto* raw = inner.get();
  raw->blockSubmit->store(true);
  AsyncEncoderSink sink(std::move(inner), options);
  sink.start({"recording"}, {});
  sink.submit(videoFrame(1));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!raw->submitEntered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(raw->submitEntered.load());

  raw->startEntered.store(false);
  raw->blockStart->store(true);
  sink.start({"recording"}, {});  // queued behind the wedged submit
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  ASSERT_TRUE(sink.session().lifecycle);
  EXPECT_EQ(sink.session().lifecycle->state, "failed") << "the reader saw the expired clock";

  raw->blockSubmit->store(false);  // the writer now reaches and applies the second Start
  const auto applying = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!raw->startEntered.load() && std::chrono::steady_clock::now() < applying) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(raw->startEntered.load());
  EXPECT_EQ(sink.session().lifecycle->state, "failed") << "applying Start must not revive an expired take";
  raw->blockStart->store(false);
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
}
