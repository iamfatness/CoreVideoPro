#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomEngineClient.h"
#include "modules/ZoomMeetingId.h"
#include "contracts/Lifecycle.h"

#include "modules/ZoomEngineProcess.h"
#include "modules/ZoomSubscriptionResolutionPolicy.h"

#include "engine-resolution-policy.h"

#include "engine-ipc.h"
#include "iso-video-ring.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

TEST(ZoomMeetingId, IgnoresHostAndPasscodeDigitsInJoinUrl) {
  EXPECT_EQ(corevideo::modules::meetingIdFromJoinInput("",
      "https://us02web.zoom.us/j/1234567890?pwd=abc4d5"), "1234567890");
  EXPECT_EQ(corevideo::modules::meetingIdFromJoinInput("987 654 3210",
      "https://us02web.zoom.us/j/1234567890?pwd=abc4d5"), "9876543210");
  EXPECT_TRUE(corevideo::modules::meetingIdFromJoinInput("",
      "https://zoom.us/j/123abc?pwd=4").empty());
}

TEST(ZoomMeetingId, ReadsPwdTokenFromJoinUrl) {
  EXPECT_EQ(corevideo::modules::passcodeFromJoinUrl(
      "https://example.zoom.us/j/1234567890?foo=1&pwd=AbC123%3D#success"),
      "AbC123%3D");
  EXPECT_TRUE(corevideo::modules::passcodeFromJoinUrl(
      "https://example.zoom.us/j/1234567890?notpwd=abc").empty());
}

TEST(ZoomEngineRuntime, SubscriptionSnapshotExposesSdkResponsesSeparatelyFromRequests) {
  corevideo::modules::ZoomEngineRuntime runtime;
  const auto event = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"debug","stage":"set_resolution","participant_id":42,"source_uuid":"camera-42","code":7,"resolution":2})");
  ASSERT_TRUE(event);
  runtime.applyEngineEventForTest(*event);
  const auto churn = runtime.subscriptionChurnState();
  const auto* sdk = churn.get("sdkSubscriptionEvidence");
  ASSERT_NE(sdk, nullptr);
  const auto* events = sdk->get("events");
  ASSERT_NE(events, nullptr);
  ASSERT_EQ(events->asArray().size(), 1u);
  EXPECT_EQ(events->asArray()[0].getNumber("sdkCode"), 7);
  EXPECT_EQ(events->asArray()[0].getNumber("resolution"), 2);
  EXPECT_EQ(churn.getNumber("subscribedCount"), 0);
}

void setEnv(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

void unsetEnv(const char* name) {
#if defined(_WIN32)
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}

// Fake engine process client for the phase 2 increment 3 sender-thread tests:
// records every line handed to sendLine (in order), can block sends on a latch
// (simulating a wedged engine pipe), and can report the process as dead.
class FakeZoomEngineProcessClient : public corevideo::modules::ZoomEngineProcessClient {
 public:
  explicit FakeZoomEngineProcessClient(bool blockSends = false) : blockSends_(blockSends) {}
  ~FakeZoomEngineProcessClient() override { releaseBlockedSends(); }

  bool sendLine(const std::string& line) override {
    std::unique_lock<std::mutex> lock(mx_);
    ++enteredSends_;
    cv_.notify_all();
    cv_.wait(lock, [&] { return !blockSends_ || released_; });
    lines_.push_back(line);
    cv_.notify_all();
    return true;
  }

  [[nodiscard]] bool running() const override { return running_.load(); }

  void stop() override {
    // Mirrors the real client: process termination breaks the pipe, which
    // unblocks any in-flight write.
    running_.store(false);
    releaseBlockedSends();
  }

  [[nodiscard]] std::string lastError() const override { return "fake engine pipe error"; }

  void setRunning(bool value) { running_.store(value); }

  void releaseBlockedSends() {
    {
      std::lock_guard<std::mutex> lock(mx_);
      released_ = true;
    }
    cv_.notify_all();
  }

  // Waits until `count` sendLine calls have STARTED (they may still be blocked).
  bool waitForEnteredSends(std::size_t count, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mx_);
    return cv_.wait_for(lock, timeout, [&] { return enteredSends_ >= count; });
  }

  // Waits until `count` lines have been fully recorded.
  bool waitForSentLines(std::size_t count, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mx_);
    return cv_.wait_for(lock, timeout, [&] { return lines_.size() >= count; });
  }

  [[nodiscard]] std::vector<std::string> sentLines() const {
    std::lock_guard<std::mutex> lock(mx_);
    return lines_;
  }

 private:
  mutable std::mutex mx_;
  std::condition_variable cv_;
  std::vector<std::string> lines_;
  std::size_t enteredSends_ = 0;
  bool blockSends_ = false;
  bool released_ = false;
  std::atomic<bool> running_{true};
};

corevideo::rpc::Json subscriptionRequest(const char* participantId, const char* kind, const char* purpose) {
  return corevideo::rpc::Json::Object{
      {"participantId", participantId},
      {"kind", kind},
      {"purpose", purpose},
  };
}

corevideo::rpc::Json spinePayload(corevideo::rpc::Json::Array subscriptions) {
  return corevideo::rpc::Json::Object{
      {"startCapture", false},
      {"subscriptions", std::move(subscriptions)},
  };
}

}  // namespace

TEST(ZoomEngineRuntime, IsDisabledWhenNoEnginePathIsConfigured) {
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");

  corevideo::modules::ZoomEngineRuntime runtime;

  EXPECT_FALSE(runtime.configured());
  EXPECT_TRUE(runtime.join(corevideo::rpc::Json::Object{}).isNull());
  EXPECT_TRUE(runtime.leave().isNull());
  EXPECT_TRUE(runtime.snapshot().isNull());
  EXPECT_TRUE(runtime.drainFrameEvents().empty());
}

TEST(ZoomEngineRuntime, RejectsJoinWithoutNumericMeetingIdBeforeLaunch) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/missing/corevideo-zoom-engine.exe");

  corevideo::modules::ZoomEngineRuntime runtime;
  const auto snapshot = runtime.join(corevideo::rpc::Json::Object{
      {"meetingUrl", "https://zoom.us/j/not-a-meeting"},
      {"displayName", "Operator"},
      {"webinar", false},
  });

  EXPECT_TRUE(runtime.configured());
  EXPECT_EQ(snapshot.getString("meetingState"), "error");
  ASSERT_NE(snapshot.get("warnings"), nullptr);
  EXPECT_FALSE(snapshot.get("warnings")->asArray().empty());

  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// ---------------------------------------------------------------------------
// Phase 2 increment 3: outbound engine-command queue + dedicated sender thread.
// Engine pipe I/O must never happen on the caller's thread (syncSpine runs under
// coreMutex via MediaCore); ordering must be preserved; subscription dedup must
// stay correct with asynchronous sends; queued lines for a dead/replaced process
// are dropped; shutdown must never hang on a wedged pipe.
// ---------------------------------------------------------------------------

TEST(ZoomEngineRuntime, SenderThreadDeliversSpineCommandsInOrderWithDedup) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("101", "participant-video", "active-speaker"),
        subscriptionRequest("102", "participant-video", "multiview"),
        subscriptionRequest("103", "participant-audio", "mix"),
    });
    const auto snapshot = runtime.syncSpine(payload, 0.0);
    EXPECT_FALSE(snapshot.isNull());

    // The sender thread delivers all three subscribe commands, preserving the
    // payload order even though the sends are asynchronous.
    ASSERT_TRUE(fake->waitForSentLines(3, std::chrono::milliseconds(5000)));
    auto lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_NE(lines[0].find("participant-video-101-camera"), std::string::npos);
    EXPECT_NE(lines[0].find("\"subscribe\""), std::string::npos);
    EXPECT_NE(lines[1].find("participant-video-102-camera"), std::string::npos);
    EXPECT_NE(lines[2].find("participant-audio-103-mix"), std::string::npos);
    EXPECT_NE(lines[2].find("subscribe_audio"), std::string::npos);

    // Dedup with async sends: the same subscription set enqueues nothing new.
    const auto repeat = runtime.syncSpine(payload, 0.0);
    EXPECT_FALSE(repeat.isNull());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(fake->sentLines().size(), 3u);

    // Dropping a subscription emits exactly one unsubscribe for its source uuid.
    const auto shrunk = runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                              subscriptionRequest("101", "participant-video", "active-speaker"),
                                              subscriptionRequest("103", "participant-audio", "mix"),
                                          }),
                                          0.0);
    EXPECT_FALSE(shrunk.isNull());
    ASSERT_TRUE(fake->waitForSentLines(4, std::chrono::milliseconds(5000)));
    lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_NE(lines[3].find("unsubscribe"), std::string::npos);
    EXPECT_NE(lines[3].find("participant-video-102-camera"), std::string::npos);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// #535 slice 2 final-review: deliveredFps must discriminate a real decode rate
// from a beacon-only stats entry. Before this fix, spineSnapshotLocked returned
// a hard-coded 30 whenever ANY stats existed for the subscription — including a
// participant whose only evidence is the engine's ~1/s "frame" IPC beacon
// (framesReceived), which never ran through the real per-decoded-frame ingest
// path (framesIngested, via recordFrameIngestSuccess). measuredDeliveredFps
// requires framesIngested >= 2 with forward time progress; a beacon-only entry
// has framesIngested == 0 and must report 0, not a fabricated constant.
TEST(ZoomEngineRuntime, DeliveredFpsIsZeroForABeaconOnlyStatsEntryNeverIngested) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ZoomEngineRuntime runtime;
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  runtime.installEngineProcessForTest(fake);

  // A "frame" IPC beacon: sets width/height and bumps framesReceived only —
  // no call into the real decode-ingest path (recordFrameIngestSuccess), so
  // framesIngested stays 0 for this participant's stats entry.
  ZoomEngineEvent beacon;
  beacon.kind = ZoomEngineEventKind::Frame;
  beacon.sourceUuid = "participant-video-5150-camera";
  beacon.participantId = 5150;
  beacon.width = 1920;
  beacon.height = 1080;
  runtime.applyEngineEventForTest(beacon);

  const auto payload = spinePayload(corevideo::rpc::Json::Array{
      subscriptionRequest("5150", "participant-video", "active-speaker"),
  });
  const auto snapshot = runtime.syncSpine(payload, 0.0);
  ASSERT_FALSE(snapshot.isNull());
  const auto* subscriptions = snapshot.get("subscriptions");
  ASSERT_NE(subscriptions, nullptr);
  ASSERT_TRUE(subscriptions->isArray());
  const auto& arr = subscriptions->asArray();
  const auto found = std::find_if(arr.begin(), arr.end(), [](const corevideo::rpc::Json& entry) {
    return entry.getString("participantId") == "5150";
  });
  ASSERT_NE(found, arr.end()) << "beacon-only participant must still appear as a subscription entry";
  EXPECT_EQ(found->getString("status"), "subscribed");
  EXPECT_EQ(found->get("deliveredFps")->asNumber(), 0.0)
      << "a beacon-only stats entry (framesIngested==0) must report 0, not the old hard-coded 30";
  const auto churn = runtime.subscriptionChurnState();
  const auto* diagnosticSources = churn.get("sources");
  ASSERT_NE(diagnosticSources, nullptr);
  ASSERT_TRUE(diagnosticSources->isArray());
  const auto diagnostic = std::find_if(diagnosticSources->asArray().begin(),
                                       diagnosticSources->asArray().end(),
      [](const corevideo::rpc::Json& entry) {
        return entry.getString("sourceUuid") == "participant-video-5150-camera";
      });
  ASSERT_NE(diagnostic, diagnosticSources->asArray().end());
  EXPECT_EQ(diagnostic->getNumber("engineFrameBeacons"), 1);
  EXPECT_EQ(diagnostic->getNumber("coreFramesIngested"), 0);
  EXPECT_EQ(diagnostic->getNumber("lastCoreFrameAgeMs"), -1);
  EXPECT_EQ(diagnostic->getNumber("malformedFrameCount"), 0);

  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, PreviewToProgramKeepsStableVideoSubscriptionIdentity) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    EXPECT_FALSE(runtime.syncSpine(
        spinePayload(corevideo::rpc::Json::Array{
            subscriptionRequest("104", "participant-video", "preview"),
        }), 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));
    auto lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_NE(lines[0].find("participant-video-104-camera"), std::string::npos);

    // Preview and Program use the same 720p tier. A Take only changes purpose,
    // so the warmed subscription and its latest SHM frame stay in place.
    EXPECT_FALSE(runtime.syncSpine(
        spinePayload(corevideo::rpc::Json::Array{
            subscriptionRequest("104", "participant-video", "program"),
        }), 0.0).isNull());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(fake->sentLines().size(), 1u);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, MeetingMixUsesDedicatedNonIsolatedAudioSubscription) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    // Production keys the mix at synthetic id 0 (#465): not a roster guest, so
    // isolate PCM for participants[0] is not aliased onto the mix target.
    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("0", "meeting-audio", "program"),
    });
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());

    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));
    const auto lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_NE(lines[0].find("meeting-audio-0-program"), std::string::npos);
    EXPECT_NE(lines[0].find("subscribe_audio"), std::string::npos);
    EXPECT_EQ(lines[0].find("isolate_audio"), std::string::npos);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, SyncSpineNeverBlocksOnAWedgedEnginePipe) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>(/*blockSends=*/true);
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    // First sync: the subscribe line is handed to the sender, which blocks
    // inside sendLine — the wedged-pipe scenario.
    const auto t0 = std::chrono::steady_clock::now();
    const auto first = runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                             subscriptionRequest("201", "participant-video", "multiview"),
                                         }),
                                         0.0);
    const auto firstMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_FALSE(first.isNull());
    EXPECT_LT(firstMs, 1000);  // returned a snapshot without waiting on the pipe
    ASSERT_TRUE(fake->waitForEnteredSends(1, std::chrono::milliseconds(5000)));

    // With the pipe still wedged (send blocked), the runtime stays responsive:
    // another spine sync and a snapshot both complete without pipe I/O.
    const auto t1 = std::chrono::steady_clock::now();
    const auto second = runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                              subscriptionRequest("201", "participant-video", "multiview"),
                                              subscriptionRequest("202", "participant-video", "multiview"),
                                          }),
                                          0.0);
    const auto snapshot = runtime.snapshot();
    const auto othersMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    EXPECT_FALSE(second.isNull());
    EXPECT_FALSE(snapshot.isNull());
    EXPECT_LT(othersMs, 1000);
    EXPECT_TRUE(fake->sentLines().empty());  // still blocked mid-first-write

    // Unwedge: everything queued flows out, in order.
    fake->releaseBlockedSends();
    ASSERT_TRUE(fake->waitForSentLines(2, std::chrono::milliseconds(5000)));
    const auto lines = fake->sentLines();
    EXPECT_NE(lines[0].find("participant-video-201-camera"), std::string::npos);
    EXPECT_NE(lines[1].find("participant-video-202-camera"), std::string::npos);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, ReplacingTheEngineProcessDropsQueuedLinesAndResubscribes) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fakeA = std::make_shared<FakeZoomEngineProcessClient>(/*blockSends=*/true);
  auto fakeB = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fakeA);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("301", "participant-video", "multiview"),
        subscriptionRequest("302", "participant-video", "multiview"),
    });
    const auto first = runtime.syncSpine(payload, 0.0);
    EXPECT_FALSE(first.isNull());
    // The sender is now blocked writing 301; 302 is still queued.
    ASSERT_TRUE(fakeA->waitForEnteredSends(1, std::chrono::milliseconds(5000)));
    EXPECT_EQ(runtime.pendingEngineSendCountForTest(), 1u);

    // Engine "restart": the queued 302 line targets the dead process and must be
    // dropped (never replayed into the new pipe); dedup resets so the new
    // process is re-subscribed from scratch.
    runtime.installEngineProcessForTest(fakeB);
    EXPECT_GE(runtime.droppedEngineSendCountForTest(), 1u);
    EXPECT_EQ(runtime.pendingEngineSendCountForTest(), 0u);
    fakeA->releaseBlockedSends();  // the in-flight 301 write completes harmlessly

    const auto second = runtime.syncSpine(payload, 0.0);
    EXPECT_FALSE(second.isNull());
    ASSERT_TRUE(fakeB->waitForSentLines(2, std::chrono::milliseconds(5000)));
    const auto lines = fakeB->sentLines();
    EXPECT_NE(lines[0].find("participant-video-301-camera"), std::string::npos);
    EXPECT_NE(lines[1].find("participant-video-302-camera"), std::string::npos);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, DestructorDropsQueuedSendsAndJoinsWithoutHanging) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>(/*blockSends=*/true);
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const auto snapshot = runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                                subscriptionRequest("401", "participant-video", "multiview"),
                                                subscriptionRequest("402", "participant-video", "multiview"),
                                            }),
                                            0.0);
    EXPECT_FALSE(snapshot.isNull());
    ASSERT_TRUE(fake->waitForEnteredSends(1, std::chrono::milliseconds(5000)));
    // Destructor: drops the still-queued 402 line, stops the process (which
    // unblocks the in-flight 401 write), and joins the sender. Completing this
    // scope without hanging IS the assertion.
  }
  EXPECT_EQ(fake->sentLines().size(), 1u);
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// TSan fodder (runs under ThreadSanitizer in the native-stub-tsan CI job):
// hammer the enqueue path from one thread while the sender drains concurrently
// and a reader thread takes snapshots — the increment 3 handoff must be race-free.
TEST(ZoomEngineRuntime, ConcurrentSpineChurnSnapshotsAndSenderDrainAreRaceFree) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto setA = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("501", "participant-video", "multiview"),
    });
    const auto setB = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("502", "participant-video", "multiview"),
        subscriptionRequest("503", "participant-audio", "mix"),
    });

    // NOTE: no assertions inside the worker threads — the vendored gtest shim
    // reports failures by throwing, which would std::terminate off-thread.
    std::atomic<int> nullSnapshots{0};
    std::thread churn([&] {
      for (int i = 0; i < 100; ++i) {
        if (runtime.syncSpine((i % 2 == 0) ? setA : setB, 0.0).isNull()) {
          ++nullSnapshots;
        }
      }
    });
    std::thread reads([&] {
      for (int i = 0; i < 100; ++i) {
        if (runtime.snapshot().isNull()) {
          ++nullSnapshots;
        }
        const auto events = runtime.drainFrameEvents();
        (void)events;
      }
    });
    churn.join();
    reads.join();
    EXPECT_EQ(nullSnapshots.load(), 0);

    // Every set flip emits subscribe/unsubscribe traffic; make sure the sender
    // actually drained a meaningful amount of it.
    EXPECT_TRUE(fake->waitForSentLines(10, std::chrono::milliseconds(5000)));
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// Capture-off must actually reach the engine: stopCapture enqueues the
// stop_media command for the sender thread (never a direct pipe write), resets
// the media-started latch, and clears the subscription dedup so a fresh
// capture-on re-subscribes every source from scratch (the engine's
// stop_raw_media unsubscribed them all).
TEST(ZoomEngineRuntime, StopCaptureSendsStopMediaAndRearmsSubscriptionsFromScratch) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("601", "participant-video", "active-speaker"),
    });
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));

    // The engine reported raw media running (raw_media_status active:true).
    corevideo::modules::ZoomEngineEvent statusOn;
    statusOn.kind = corevideo::modules::ZoomEngineEventKind::RawMediaStatus;
    statusOn.command = "raw_media_status";
    statusOn.rawMediaActive = true;
    runtime.applyEngineEventForTest(statusOn);
    EXPECT_TRUE(runtime.snapshot().get("rawMediaActive")->asBool());

    // Capture off: exactly one stop_media line rides the sender thread.
    const auto stopSnapshot = runtime.stopCapture();
    EXPECT_FALSE(stopSnapshot.isNull());
    ASSERT_NE(stopSnapshot.get("rawMediaActive"), nullptr);
    ASSERT_TRUE(fake->waitForSentLines(2, std::chrono::milliseconds(5000)));
    auto lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_NE(lines[1].find("\"stop_media\""), std::string::npos);

    // Engine ack flips the reported state to stopped.
    corevideo::modules::ZoomEngineEvent statusOff;
    statusOff.kind = corevideo::modules::ZoomEngineEventKind::RawMediaStatus;
    statusOff.command = "raw_media_status";
    statusOff.rawMediaActive = false;
    runtime.applyEngineEventForTest(statusOff);
    EXPECT_FALSE(runtime.snapshot().get("rawMediaActive")->asBool());

    // Capture on again: the SAME subscription payload must re-send the
    // subscribe (dedup was cleared — the engine forgot every source on stop).
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(3, std::chrono::milliseconds(5000)));
    lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_NE(lines[2].find("participant-video-601-camera"), std::string::npos);
    EXPECT_NE(lines[2].find("\"subscribe\""), std::string::npos);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, HostedRefreshCannotReuseCaptureAuthorityAfterStopAndRearm) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    auto fake = std::make_shared<FakeZoomEngineProcessClient>();
    runtime.installEngineProcessForTest(fake);
    corevideo::rpc::Json start = corevideo::rpc::Json::Object{{"startCapture", true}};
    ASSERT_FALSE(runtime.syncSpine(start, 0.0).isNull());

    const auto snapshot = runtime.snapshot();
    corevideo::rpc::Json refresh = corevideo::rpc::Json::Object{
        {"captureRefresh", corevideo::rpc::Json::Object{
            {"rosterEpoch", snapshot.getString("rosterEpoch")},
            {"rosterRevision", snapshot.getNumber("rosterRevision")},
            {"captureGeneration", snapshot.getString("captureGeneration")},
        }},
        {"startCapture", true},
        {"subscriptions", corevideo::rpc::Json::Array{}},
    };
    EXPECT_FALSE(runtime.syncSpine(refresh, 0.0).isNull());
    runtime.stopCapture();
    EXPECT_TRUE(runtime.syncSpine(refresh, 0.0).isNull());
    ASSERT_FALSE(runtime.syncSpine(start, 0.0).isNull());
    EXPECT_TRUE(runtime.syncSpine(refresh, 0.0).isNull());
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// End-to-end SHM audio ingest: create the per-source audio region the way the
// engine does, feed the matching pipe event through the reader path, and the
// next compositor audio poll must return REAL coalesced PCM for that
// participant (replacing the metadata-only placeholder).
TEST(ZoomEngineRuntime, IngestsIsoAudioPcmFromSharedMemoryIntoCompositorPoll) {
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  corevideo::modules::ZoomEngineRuntime runtime;

  // Unique region name per test process so parallel/leaked runs never alias.
  const std::string sourceUuid =
      "participant-audio-4242-mix-cvp-test-" + std::to_string(
#if defined(_WIN32)
          static_cast<unsigned long>(::GetCurrentProcessId())
#else
          static_cast<unsigned long>(::getpid())
#endif
      );

  const std::vector<std::int16_t> samples{0, 16384, -16384, 8192};
  const auto byteLength = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
  ShmRegion region{};
  ASSERT_TRUE(shm_region_create(
      region,
      corevideo::modules::zoomEngineAudioSharedMemoryName(sourceUuid),
      corevideo::modules::zoomEngineAudioRingByteSize()));
  // Ring layout (garbled-Zoom fix): header + sequenced slots.
  auto* header = static_cast<ShmAudioRingHeader*>(region.ptr);
  header->magic = kAudioRingMagic;
  header->slot_count = kAudioRingSlots;
  header->slot_payload = kAudioRingSlotPayload;
  const auto writePacket = [&](std::uint32_t counter) {
    auto* slotBase = static_cast<char*>(region.ptr) + sizeof(ShmAudioRingHeader) +
                     static_cast<size_t>(counter % kAudioRingSlots) * audio_ring_slot_stride();
    auto* slot = reinterpret_cast<ShmAudioRingSlot*>(slotBase);
    slot->sample_rate = 48000;
    slot->channels = 1;
    slot->byte_len = byteLength;
    std::memcpy(slotBase + sizeof(ShmAudioRingSlot), samples.data(), byteLength);
    slot->seq = 2u * counter + 2u;
    header->write_counter = counter + 1u;
  };
  writePacket(0);

  corevideo::modules::ZoomEngineEvent event;
  event.kind = corevideo::modules::ZoomEngineEventKind::Audio;
  event.command = "audio";
  event.sourceUuid = sourceUuid;
  event.participantId = 4242;
  event.byteLength = byteLength;
  runtime.applyEngineEventForTest(event);

  auto frames = runtime.pollCompositorAudioFrames(100);
  const auto found = std::find_if(frames.begin(), frames.end(), [](const corevideo::modules::AudioFrame& frame) {
    return frame.participantId == "4242";
  });
  ASSERT_TRUE(found != frames.end());
  EXPECT_EQ(found->sampleRate, 48000);
  EXPECT_EQ(found->channels, 1);
  EXPECT_EQ(found->sampleCount, 4);
  EXPECT_TRUE(found->requiresSteadyFeedPriming);
  ASSERT_TRUE(found->pcm.size() == 4u);
  EXPECT_EQ(found->pcm[1], 0.5f);
  EXPECT_EQ(found->pcm[2], -0.5f);

  // The poll drained the pending buffer: with no new packet the next poll falls
  // back to the metadata placeholder (no stale PCM replay).
  auto second = runtime.pollCompositorAudioFrames(120);
  const auto foundAgain = std::find_if(second.begin(), second.end(), [](const corevideo::modules::AudioFrame& frame) {
    return frame.participantId == "4242";
  });
  ASSERT_TRUE(foundAgain != second.end());
  EXPECT_TRUE(foundAgain->pcm.empty());

  // The engine rewrote the region (new even sequence): the next event ingests
  // the new chunk ONCE — the duplicate event for the same sequence is skipped,
  // so the samples are not doubled.
  writePacket(1);
  runtime.applyEngineEventForTest(event);
  runtime.applyEngineEventForTest(event);
  auto third = runtime.pollCompositorAudioFrames(140);
  const auto foundThird = std::find_if(third.begin(), third.end(), [](const corevideo::modules::AudioFrame& frame) {
    return frame.participantId == "4242";
  });
  ASSERT_TRUE(foundThird != third.end());
  EXPECT_EQ(foundThird->pcm.size(), 4u);

  shm_region_destroy(region);
}

TEST(ZoomEngineRuntime, IngestsDedicatedMeetingMixPcmAsZoomMix) {
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  corevideo::modules::ZoomEngineRuntime runtime;

  const std::string sourceUuid =
      "meeting-audio-4242-program-cvp-test-" + std::to_string(
#if defined(_WIN32)
          static_cast<unsigned long>(::GetCurrentProcessId())
#else
          static_cast<unsigned long>(::getpid())
#endif
      );
  const std::vector<std::int16_t> samples{8192, -8192, 16384, -16384};
  const auto byteLength = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
  ShmRegion region{};
  ASSERT_TRUE(shm_region_create(
      region,
      corevideo::modules::zoomEngineAudioSharedMemoryName(sourceUuid),
      corevideo::modules::zoomEngineAudioRingByteSize()));

  auto* header = static_cast<ShmAudioRingHeader*>(region.ptr);
  header->magic = kAudioRingMagic;
  header->slot_count = kAudioRingSlots;
  header->slot_payload = kAudioRingSlotPayload;
  auto* slotBase = static_cast<char*>(region.ptr) + sizeof(ShmAudioRingHeader);
  auto* slot = reinterpret_cast<ShmAudioRingSlot*>(slotBase);
  slot->sample_rate = 48000;
  slot->channels = 1;
  slot->byte_len = byteLength;
  std::memcpy(slotBase + sizeof(ShmAudioRingSlot), samples.data(), byteLength);
  slot->seq = 2u;
  header->write_counter = 1u;

  corevideo::modules::ZoomEngineEvent event;
  event.kind = corevideo::modules::ZoomEngineEventKind::Audio;
  event.command = "audio";
  event.sourceUuid = sourceUuid;
  event.participantId = 4242;
  event.byteLength = byteLength;
  runtime.applyEngineEventForTest(event);

  const auto frames = runtime.pollCompositorAudioFrames(100);
  const auto found = std::find_if(frames.begin(), frames.end(), [](const corevideo::modules::AudioFrame& frame) {
    return frame.participantId == "zoom-mix";
  });
  ASSERT_TRUE(found != frames.end());
  EXPECT_EQ(found->sampleRate, 48000);
  EXPECT_EQ(found->channels, 1);
  ASSERT_EQ(found->pcm.size(), 4u);
  EXPECT_EQ(found->pcm[0], 0.25f);
  EXPECT_EQ(found->pcm[1], -0.25f);
  EXPECT_EQ(found->pcm[2], 0.5f);
  EXPECT_EQ(found->pcm[3], -0.5f);

  shm_region_destroy(region);
}

// #465: Zoom's mixed-audio pipe event carries participant_id 0 when the mix is
// keyed at the synthetic id (not a roster guest). Ingest used to drop pid==0,
// so the mixer never saw zoom-mix PCM after the identity change.
TEST(ZoomEngineRuntime, IngestsDedicatedMeetingMixPcmWhenParticipantIdIsZero) {
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  corevideo::modules::ZoomEngineRuntime runtime;

  const std::string sourceUuid =
      "meeting-audio-0-program-cvp-test-" + std::to_string(
#if defined(_WIN32)
          static_cast<unsigned long>(::GetCurrentProcessId())
#else
          static_cast<unsigned long>(::getpid())
#endif
      );
  const std::vector<std::int16_t> samples{8192, -8192, 16384, -16384};
  const auto byteLength = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
  ShmRegion region{};
  ASSERT_TRUE(shm_region_create(
      region,
      corevideo::modules::zoomEngineAudioSharedMemoryName(sourceUuid),
      corevideo::modules::zoomEngineAudioRingByteSize()));

  auto* header = static_cast<ShmAudioRingHeader*>(region.ptr);
  header->magic = kAudioRingMagic;
  header->slot_count = kAudioRingSlots;
  header->slot_payload = kAudioRingSlotPayload;
  auto* slotBase = static_cast<char*>(region.ptr) + sizeof(ShmAudioRingHeader);
  auto* slot = reinterpret_cast<ShmAudioRingSlot*>(slotBase);
  slot->sample_rate = 48000;
  slot->channels = 1;
  slot->byte_len = byteLength;
  std::memcpy(slotBase + sizeof(ShmAudioRingSlot), samples.data(), byteLength);
  slot->seq = 2u;
  header->write_counter = 1u;

  corevideo::modules::ZoomEngineEvent event;
  event.kind = corevideo::modules::ZoomEngineEventKind::Audio;
  event.command = "audio";
  event.sourceUuid = sourceUuid;
  event.participantId = 0;
  event.byteLength = byteLength;
  runtime.applyEngineEventForTest(event);

  const auto frames = runtime.pollCompositorAudioFrames(100);
  const auto found = std::find_if(frames.begin(), frames.end(), [](const corevideo::modules::AudioFrame& frame) {
    return frame.participantId == "zoom-mix";
  });
  ASSERT_TRUE(found != frames.end());
  EXPECT_EQ(found->sampleRate, 48000);
  EXPECT_EQ(found->channels, 1);
  ASSERT_EQ(found->pcm.size(), 4u);
  EXPECT_EQ(found->pcm[0], 0.25f);
  EXPECT_EQ(found->pcm[1], -0.25f);
  EXPECT_EQ(found->pcm[2], 0.5f);
  EXPECT_EQ(found->pcm[3], -0.5f);

  shm_region_destroy(region);
}

// ---------------------------------------------------------------------------
// #1460: Zoom screen-share audio. One dedicated audio subscription
// (screen-share-audio-0-program, synthetic id 0 like the meeting mix) that the
// core ingests as the "zoom-share-audio" mixer source, whoever is sharing.
// ---------------------------------------------------------------------------
namespace {

constexpr const char* kShareAudioUuid = "screen-share-audio-0-program";

// An audio ring written the way the engine writes a raw-audio target: header +
// sequenced slots, write_counter starting at 0 when the target is created.
struct ShareAudioRingForTest {
  ShmRegion region{};
  std::uint32_t written = 0;

  bool create(const std::string& uuid) {
    if (!shm_region_create(region, corevideo::modules::zoomEngineAudioSharedMemoryName(uuid),
                           corevideo::modules::zoomEngineAudioRingByteSize())) {
      return false;
    }
    std::memset(region.ptr, 0, sizeof(ShmAudioRingHeader));
    auto* header = static_cast<ShmAudioRingHeader*>(region.ptr);
    header->magic = kAudioRingMagic;
    header->slot_count = kAudioRingSlots;
    header->slot_payload = kAudioRingSlotPayload;
    written = 0;
    return true;
  }

  // One 4-sample mono packet, every sample = value.
  void write(std::int16_t value) {
    const std::vector<std::int16_t> samples(4, value);
    const auto byteLength = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
    auto* slotBase = static_cast<char*>(region.ptr) + sizeof(ShmAudioRingHeader) +
                     static_cast<size_t>(written % kAudioRingSlots) * audio_ring_slot_stride();
    auto* slot = reinterpret_cast<ShmAudioRingSlot*>(slotBase);
    slot->sample_rate = 48000;
    slot->channels = 1;
    slot->byte_len = byteLength;
    std::memcpy(slotBase + sizeof(ShmAudioRingSlot), samples.data(), byteLength);
    slot->seq = 2u * written + 2u;
    ++written;
    static_cast<ShmAudioRingHeader*>(region.ptr)->write_counter = written;
  }

  void destroy() { shm_region_destroy(region); }
  ~ShareAudioRingForTest() { destroy(); }
};

corevideo::modules::ZoomEngineEvent shareAudioEvent(const std::string& uuid, std::uint32_t participantId) {
  corevideo::modules::ZoomEngineEvent event;
  event.kind = corevideo::modules::ZoomEngineEventKind::Audio;
  event.command = "audio";
  event.sourceUuid = uuid;
  event.participantId = participantId;
  event.byteLength = 4 * sizeof(std::int16_t);
  return event;
}

const corevideo::modules::AudioFrame* audioFrameFor(const std::vector<corevideo::modules::AudioFrame>& frames,
                                                     const std::string& participantId) {
  const auto found = std::find_if(frames.begin(), frames.end(), [&](const corevideo::modules::AudioFrame& frame) {
    return frame.participantId == participantId;
  });
  return found == frames.end() ? nullptr : &*found;
}

corevideo::modules::ZoomEngineEvent shareRoster(std::uint32_t sharerId) {
  corevideo::modules::ZoomEngineEvent roster;
  roster.kind = corevideo::modules::ZoomEngineEventKind::Participants;
  for (const std::uint32_t id : {77u, 88u}) {
    corevideo::modules::ZoomEngineParticipant participant;
    participant.id = id;
    participant.displayName = "Guest " + std::to_string(id);
    participant.isSharingScreen = id == sharerId;
    roster.participants.push_back(participant);
  }
  return roster;
}

}  // namespace

TEST(ZoomEngineRuntime, ShareAudioUsesDedicatedShareAudioSubscription) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("0", "screen-share-audio", "program"),
    });
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());

    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));
    auto lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 1u);
    const auto command = corevideo::rpc::Json::parse(lines[0]);
    ASSERT_TRUE(command.has_value()) << lines[0];
    // An AUDIO subscribe (not a video share subscribe) for the share target,
    // never isolated: the engine fills it from the share-audio callback.
    EXPECT_EQ(command->getString("cmd"), "subscribe_audio") << lines[0];
    EXPECT_EQ(command->getString("source_uuid"), kShareAudioUuid);
    EXPECT_EQ(command->get("participant_id")->asNumber(), 0);
    ASSERT_NE(command->get("share_audio"), nullptr) << lines[0];
    EXPECT_TRUE(command->get("share_audio")->asBool());
    EXPECT_EQ(command->get("isolate_audio"), nullptr);
    EXPECT_EQ(command->get("mode"), nullptr);

    // A repeat sync re-sends nothing; dropping it unsubscribes that uuid once.
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    EXPECT_FALSE(runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{}), 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(2, std::chrono::milliseconds(5000)));
    lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_NE(lines[1].find("unsubscribe"), std::string::npos);
    EXPECT_NE(lines[1].find(kShareAudioUuid), std::string::npos);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, IngestsShareAudioPcmAsZoomShareAudio) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    // Share audio is ingested only while its subscription is live.
    EXPECT_FALSE(runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                       subscriptionRequest("0", "screen-share-audio", "program"),
                                   }),
                                   0.0)
                     .isNull());

    ShareAudioRingForTest ring;
    ASSERT_TRUE(ring.create(kShareAudioUuid));
    ring.write(8192);

    // The beacon keeps the synthetic id 0 (Zoom's share-audio callback is not
    // tied to a roster guest), which ingest must accept for share audio.
    runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));

    const auto frames = runtime.pollCompositorAudioFrames(100);
    const auto* share = audioFrameFor(frames, "zoom-share-audio");
    ASSERT_NE(share, nullptr);
    EXPECT_EQ(share->sampleRate, 48000);
    EXPECT_EQ(share->channels, 1);
    EXPECT_TRUE(share->requiresSteadyFeedPriming);
    ASSERT_EQ(share->pcm.size(), 4u);
    EXPECT_EQ(share->pcm[0], 0.25f);
    // Never the meeting mix, and never a participant-audio channel for id 0.
    EXPECT_EQ(audioFrameFor(frames, "zoom-mix"), nullptr);
    EXPECT_EQ(audioFrameFor(frames, "0"), nullptr);

    // No placeholder: with nothing new, share audio emits no frame at all.
    const auto idle = runtime.pollCompositorAudioFrames(120);
    EXPECT_EQ(audioFrameFor(idle, "zoom-share-audio"), nullptr);
    EXPECT_EQ(audioFrameFor(idle, "0"), nullptr);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, ShareAudioSurvivesSharerChange) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("0", "screen-share-audio", "program"),
    });
    runtime.applyEngineEventForTest(shareRoster(77));
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));

    ShareAudioRingForTest ring;
    ASSERT_TRUE(ring.create(kShareAudioUuid));
    ring.write(8192);
    runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));
    auto frames = runtime.pollCompositorAudioFrames(100);
    const auto* first = audioFrameFor(frames, "zoom-share-audio");
    ASSERT_NE(first, nullptr);
    ASSERT_EQ(first->pcm.size(), 4u);
    EXPECT_EQ(first->pcm[0], 0.25f);

    // 77 stops, 88 starts sharing. The shell's request is unchanged, so the
    // core neither unsubscribes nor resubscribes: the engine keeps writing the
    // same ring. A beacon that names the new sharer (diagnostics) must not
    // move the mixer key or mint a participant-audio channel for them.
    runtime.applyEngineEventForTest(shareRoster(88));
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    ring.write(16384);
    runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 88));
    frames = runtime.pollCompositorAudioFrames(120);
    const auto* second = audioFrameFor(frames, "zoom-share-audio");
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(second->pcm.size(), 4u);
    EXPECT_EQ(second->pcm[0], 0.5f);
    EXPECT_EQ(audioFrameFor(frames, "77"), nullptr);
    EXPECT_EQ(audioFrameFor(frames, "88"), nullptr);
    EXPECT_EQ(audioFrameFor(frames, "0"), nullptr);

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(fake->sentLines().size(), 1u);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, ShareAudioResumesAfterResubscribe) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("0", "screen-share-audio", "program"),
    });
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));

    // First share: three packets read, so the reader's cursor sits at 3.
    {
      ShareAudioRingForTest first;
      ASSERT_TRUE(first.create(kShareAudioUuid));
      for (int packet = 0; packet < 3; ++packet) first.write(4096);
      runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));
      const auto frames = runtime.pollCompositorAudioFrames(100);
      const auto* share = audioFrameFor(frames, "zoom-share-audio");
      ASSERT_NE(share, nullptr);
      EXPECT_EQ(share->pcm.size(), 12u);

      // The share ends: the shell drops the request, the core unsubscribes and
      // the engine destroys that target's ring.
      EXPECT_FALSE(runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{}), 10.0).isNull());
      ASSERT_TRUE(fake->waitForSentLines(2, std::chrono::milliseconds(5000)));
      EXPECT_NE(fake->sentLines()[1].find("unsubscribe"), std::string::npos);
    }

    // A later share: the engine creates a FRESH ring (write counter restarts at
    // 0) and writes five packets before the core's next poll. All five must be
    // heard - a reader still holding the old ring, or the old cursor, loses them.
    EXPECT_FALSE(runtime.syncSpine(payload, 20.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(3, std::chrono::milliseconds(5000)));
    ShareAudioRingForTest second;
    ASSERT_TRUE(second.create(kShareAudioUuid));
    for (int packet = 0; packet < 5; ++packet) {
      second.write(static_cast<std::int16_t>(1024 * (packet + 1)));
    }
    runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));
    const auto frames = runtime.pollCompositorAudioFrames(200);
    const auto* share = audioFrameFor(frames, "zoom-share-audio");
    ASSERT_NE(share, nullptr);
    ASSERT_EQ(share->pcm.size(), 20u) << "got " << share->pcm.size() << " samples of the second share";
    EXPECT_EQ(share->pcm[0], 1024.0f / 32768.0f);
    EXPECT_EQ(share->pcm[19], 5120.0f / 32768.0f);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// #1460 review: a share-audio event the engine wrote to the pipe before it saw
// the unsubscribe can arrive after it. It must not re-register the stream: that
// reopened the dying ring, replayed its audio, and left the next share reading
// the dead mapping with the old cursor.
TEST(ZoomEngineRuntime, ShareAudioLateEventAfterUnsubscribeIsDropped) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    const auto payload = spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("0", "screen-share-audio", "program"),
    });
    EXPECT_FALSE(runtime.syncSpine(payload, 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));

    {
      ShareAudioRingForTest first;
      ASSERT_TRUE(first.create(kShareAudioUuid));
      for (int packet = 0; packet < 3; ++packet) first.write(4096);
      runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));
      const auto frames = runtime.pollCompositorAudioFrames(100);
      const auto* share = audioFrameFor(frames, "zoom-share-audio");
      ASSERT_NE(share, nullptr);
      EXPECT_EQ(share->pcm.size(), 12u);

      EXPECT_FALSE(runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{}), 10.0).isNull());
      ASSERT_TRUE(fake->waitForSentLines(2, std::chrono::milliseconds(5000)));

      // The late event, while the engine's ring still exists.
      runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));
      const auto late = runtime.pollCompositorAudioFrames(110);
      const auto* replay = audioFrameFor(late, "zoom-share-audio");
      EXPECT_EQ(replay, nullptr) << "late event replayed " << (replay ? replay->pcm.size() : 0u)
                                 << " samples of the ended share";
    }

    EXPECT_FALSE(runtime.syncSpine(payload, 20.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(3, std::chrono::milliseconds(5000)));
    ShareAudioRingForTest second;
    ASSERT_TRUE(second.create(kShareAudioUuid));
    for (int packet = 0; packet < 5; ++packet) {
      second.write(static_cast<std::int16_t>(1024 * (packet + 1)));
    }
    runtime.applyEngineEventForTest(shareAudioEvent(kShareAudioUuid, 0));
    const auto frames = runtime.pollCompositorAudioFrames(200);
    const auto* share = audioFrameFor(frames, "zoom-share-audio");
    ASSERT_NE(share, nullptr);
    ASSERT_EQ(share->pcm.size(), 20u) << "got " << share->pcm.size() << " samples of the second share";
    EXPECT_EQ(share->pcm[0], 1024.0f / 32768.0f);
    EXPECT_EQ(share->pcm[19], 5120.0f / 32768.0f);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, CancellationInterruptsAuthWaitAndLeaveIgnoresLateJoined) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "30000");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    std::atomic<bool> cancelled{false};
    corevideo::rpc::Json result;
    std::thread worker([&] {
      result = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "123456789"}},
          [&] { return cancelled.load(); });
    });
    EXPECT_TRUE(fake->waitForSentLines(1, std::chrono::seconds(3)));
    const auto start = std::chrono::steady_clock::now();
    cancelled.store(true);
    (void)runtime.leave();
    worker.join();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
    EXPECT_TRUE(result.isNull());
    runtime.applyEngineEventForTest({corevideo::modules::ZoomEngineEventKind::Joined});
    EXPECT_NE(runtime.snapshot().getString("meetingState"), "in_meeting");
    // The next join must retire the old process even though it still reports
    // running; a missing replacement executable cannot reuse its late Joined.
    const auto rejoin = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "987654321"}});
    EXPECT_FALSE(fake->running());
    EXPECT_NE(rejoin.getString("meetingState"), "in_meeting");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

TEST(ZoomEngineRuntime, ExplicitLeavePublishesVersionedEmptyRosterBarrier) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const auto roster = corevideo::modules::parseZoomEngineEvent(
        R"({"cmd":"participants","meeting_generation":1,"roster_revision":3,"participants":[{"id":42,"name":"Guest","is_muted":false,"network_quality":"low"}]})");
    ASSERT_TRUE(roster.has_value());
    runtime.applyEngineEventForTest(*roster);
    const auto before = runtime.snapshot();
    ASSERT_EQ(before.getNumber("rosterRevision"), 3);
    ASSERT_EQ(before.get("participants")->asArray().size(), 1u);
    // #765: the roster carries the SDK-measured network quality and no fake meter.
    EXPECT_EQ(before.get("participants")->asArray().front().getString("networkQuality"), "low");
    EXPECT_EQ(before.get("participants")->asArray().front().get("audioLevel"), nullptr);

    const auto left = runtime.leave();
    EXPECT_EQ(left.getString("meetingState"), "idle");
    EXPECT_EQ(left.get("participants")->asArray().size(), 0u);
    EXPECT_EQ(left.getString("rosterEpoch"), before.getString("rosterEpoch"));
    EXPECT_EQ(left.getNumber("rosterRevision"), 4);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, CoalescesVersionedRosterFactsOnExistingEventDrain) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    for (int revision = 1; revision <= 2; ++revision) {
      const auto event = corevideo::modules::parseZoomEngineEvent(
          std::string(R"({"cmd":"participants","meeting_generation":1,"roster_revision":)") +
          std::to_string(revision) +
          R"(,"participants":[{"id":42,"name":"Guest","is_muted":false}]})");
      ASSERT_TRUE(event.has_value());
      runtime.applyEngineEventForTest(*event);
    }
    const auto events = runtime.drainFrameEvents();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events.front().getString("type"), "zoom-roster-fact");
    const auto* roster = events.front().get("roster");
    ASSERT_NE(roster, nullptr);
    EXPECT_TRUE(corevideo::contracts::validateZoomRosterSnapshotRevision(*roster));
    EXPECT_EQ(roster->getNumber("rosterRevision"), 2);
    ASSERT_EQ(roster->get("participants")->asArray().size(), 1u);
    EXPECT_TRUE(corevideo::contracts::validateZoomRosterParticipantFact(
        roster->get("participants")->asArray().front()));
    EXPECT_GT(roster->get("participants")->asArray().front().getNumber("sourceGeneration"), 0);
    EXPECT_TRUE(runtime.drainFrameEvents().empty());
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// #1037 (characterization for the applyEvent hold shrink): a roster fact is
// published exactly when the meeting generation or roster revision moves.
TEST(ZoomEngineRuntime, RosterFactOnlyWhenGenerationOrRevisionMoves) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const auto apply = [&](int generation, int revision, const char* name) {
      const auto event = corevideo::modules::parseZoomEngineEvent(
          std::string(R"({"cmd":"participants","meeting_generation":)") + std::to_string(generation) +
          R"(,"roster_revision":)" + std::to_string(revision) +
          R"(,"participants":[{"id":42,"name":")" + name + R"("}]})");
      ASSERT_TRUE(event.has_value());
      runtime.applyEngineEventForTest(*event);
    };
    const auto facts = [&] {
      int count = 0;
      for (const auto& event : runtime.drainFrameEvents())
        if (event.getString("type") == "zoom-roster-fact") ++count;
      return count;
    };
    apply(1, 1, "Guest");
    EXPECT_EQ(facts(), 1) << "a revision bump publishes one fact";
    apply(1, 1, "Renamed");
    EXPECT_EQ(facts(), 0) << "the same generation and revision publishes none";
    apply(2, 1, "Guest");
    EXPECT_EQ(facts(), 1) << "a new meeting generation publishes one";
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// #1037: the render tick's one-acquisition roster view agrees with the
// existing accessors and with what a snapshot reports as the speaker.
TEST(ZoomEngineRuntime, RenderViewCarriesTheFloorRosterAndTheDirectedSpeaker) {
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  {
    corevideo::modules::ZoomEngineRuntime unconfigured;
    EXPECT_FALSE(unconfigured.renderViewIfConfigured().has_value());
  }
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    const auto roster = corevideo::modules::parseZoomEngineEvent(
        R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":1,"name":"Talker","has_video":true,"is_talking":true},{"id":2,"name":"Quiet","has_video":true}]})");
    ASSERT_TRUE(roster.has_value());
    runtime.applyEngineEventForTest(*roster);
    const auto view = runtime.renderViewIfConfigured();
    ASSERT_TRUE(view.has_value());
    const auto floor = runtime.floorParticipants();
    ASSERT_EQ(view->floorParticipants.size(), 2u);
    ASSERT_EQ(view->floorParticipants.size(), floor.size());
    for (size_t i = 0; i < floor.size(); ++i) {
      EXPECT_EQ(view->floorParticipants[i].id, floor[i].id);
      EXPECT_EQ(view->floorParticipants[i].directorExcluded, floor[i].directorExcluded);
      EXPECT_EQ(view->floorParticipants[i].displayName, floor[i].displayName);
    }
    EXPECT_FALSE(view->directedSpeakerId.empty());
    EXPECT_EQ(view->directedSpeakerId, runtime.snapshot().getString("activeSpeakerId"));
    EXPECT_EQ(view->directedSpeakerId, runtime.directedSpeakerId());
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}


namespace corevideo::modules {
struct ZoomEngineRuntimeTestAccess {
  static CaptureDeviceInfo::CpuArrivalEvidence isoStats(ZoomEngineRuntime& runtime, const std::string& id) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    return runtime.isoArrivalQueues_.at(id)->stats();
  }
  static uint32_t installIsoRegion(ZoomEngineRuntime& runtime, std::shared_ptr<void> region, const std::string& id = "42") {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    auto& ring = runtime.isoRingReaders_.at(id); ring.region = std::move(region);
    return ring.epoch;
  }
  static void runReader(ZoomEngineRuntime& runtime, bool enabled=true) {
    {std::lock_guard<EngineMutex> lock(runtime.mutex_);runtime.readerRunning_=enabled;}
    runtime.readerLoop();
  }

  static void installVideoRegion(ZoomEngineRuntime& runtime, std::shared_ptr<void> region,
                                 std::uint32_t width = 4, std::uint32_t height = 4) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    auto& stream = runtime.videoStreams_["participant-video-42-camera"];
    stream = {};
    stream.regionOpaque = std::move(region);
    stream.participantId = 42;
    stream.width = width;
    stream.height = height;
    stream.sourceEpoch = 5;
    stream.preparationLifetime = 5;
    stream.sourceGeneration = 3;
    stream.lumaRangeProbed = true;
    runtime.frameSyncEnabled_ = false;
  }
  static void drainVideo(ZoomEngineRuntime& runtime, const std::function<void()>& afterCapture = {},
                         const std::function<void()>& beforePublish = {}) {
    runtime.drainVideoStreamsThreePhase(afterCapture, beforePublish);
  }
  static void drainLatest(ZoomEngineRuntime& runtime, const std::function<void()>& afterCapture) {
    runtime.drainVideoStreamsThreePhase(afterCapture, {}, ZoomEngineRuntime::VideoDrain::Latest);
  }
  static void drainIso(ZoomEngineRuntime& runtime, const std::function<void()>& afterCapture = {}) {
    runtime.drainVideoStreamsThreePhase(afterCapture, {}, ZoomEngineRuntime::VideoDrain::Iso);
  }
  static void formatBeaconWithoutBackgroundReader(ZoomEngineRuntime& runtime) {
    std::lock_guard lock(runtime.mutex_);
    // Keep the production event path synchronous for this deterministic fixture.
    runtime.videoIngestThread_ = std::thread([] {});
    ZoomEngineEvent event; event.kind = ZoomEngineEventKind::Frame;
    event.sourceUuid = "participant-video-42-camera"; event.participantId = 42; event.width = 8; event.height = 4;
    runtime.enqueueFrameEventLocked(event);
  }
  static void alignGenerationForBeacon(ZoomEngineRuntime& runtime) {
    std::lock_guard lock(runtime.mutex_);
    runtime.videoStreams_.at("participant-video-42-camera").sourceGeneration = runtime.state_.sourceGenerationForParticipant(42);
  }
  static void installSecondVideoRegion(ZoomEngineRuntime& runtime, std::shared_ptr<void> region) {
    std::lock_guard lock(runtime.mutex_);
    auto copy = runtime.videoStreams_.at("participant-video-42-camera");
    copy.participantId = 43; copy.regionOpaque = std::move(region);
    runtime.videoStreams_["participant-video-43-camera"] = std::move(copy);
  }
  static int isoWorker(ZoomEngineRuntime& runtime, const std::string& id) {
    std::lock_guard lock(runtime.mutex_);
    return static_cast<int>(runtime.isoRingReaders_.at(id).worker);
  }
  static void addSameParticipantAlias(ZoomEngineRuntime& runtime, const std::string& uuid) {
    std::lock_guard lock(runtime.mutex_);
    auto copy = runtime.videoStreams_.at("participant-video-42-camera");
    copy.preparationLifetime = 17;
    copy.sourceEpoch = 17;
    runtime.videoStreams_[uuid] = std::move(copy);
  }
  static void removeCamera(ZoomEngineRuntime& runtime) {
    std::lock_guard lock(runtime.mutex_);
    runtime.videoStreams_.erase("participant-video-42-camera");
  }
  static void drainIsoWorker(ZoomEngineRuntime& runtime, int worker, const std::function<void()>& afterCapture = {}) {
    runtime.drainVideoStreamsThreePhase(afterCapture, {}, ZoomEngineRuntime::VideoDrain::Iso, worker);
  }
  static std::uint32_t videoSequence(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    return runtime.videoStreams_.at("participant-video-42-camera").lastSequence;
  }
  static void forceNextFormatFactDue(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    runtime.videoStreams_.at("participant-video-42-camera").lastFormatEmitMs = -1;
  }
  static std::size_t decodedCount(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    return runtime.latestDecodedFrames_.size();
  }
  static void seedSubscribedVideoCaches(ZoomEngineRuntime& runtime,
                                        const std::string& sourceUuid,
                                        std::uint32_t participantId) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    runtime.sentSubscriptions_[sourceUuid] = 1;
    auto& stream = runtime.videoStreams_[sourceUuid];
    stream.participantId = participantId;
    auto& decoded = runtime.latestDecodedFrames_[std::to_string(participantId)];
    decoded.i420 = std::make_shared<const std::vector<std::uint8_t>>(24, 128);
    auto& sync = runtime.frameSync_[std::to_string(participantId)];
    sync.frames.push_back(decoded);
  }
  static bool hasVideoCaches(ZoomEngineRuntime& runtime,
                             const std::string& sourceUuid,
                             std::uint32_t participantId) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    const auto id = std::to_string(participantId);
    return runtime.videoStreams_.contains(sourceUuid) ||
           runtime.latestDecodedFrames_.contains(id) || runtime.frameSync_.contains(id);
  }
  static std::uint64_t staleVideoCount(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    return runtime.staleVideoPublications_;
  }
  static void invalidateVideo(ZoomEngineRuntime& runtime, int mutation, std::shared_ptr<void> replacement) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    auto& stream = runtime.videoStreams_.at("participant-video-42-camera");
    switch (mutation) {
      case 0: stream.regionOpaque = std::move(replacement); break;
      case 1: ++stream.participantId; break;
      case 2: ++stream.width; break;
      case 3: ++stream.height; break;
      case 4: ++runtime.processGeneration_; break;
      case 5: runtime.shuttingDown_ = true; break;
      case 6: runtime.restartBeforeJoin_ = true; break;
      case 7: ++stream.sourceEpoch; break;
      case 8: ++stream.sourceGeneration; break;
      case 9: ++stream.preparationLifetime; break;
    }
  }
  static void markInitialized(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    runtime.initialized_ = true;
  }
  static std::uint64_t generation(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    return runtime.processGeneration_;
  }
  static void applyFromGeneration(ZoomEngineRuntime& runtime, const ZoomEngineEvent& event,
                                 std::uint64_t generation) {
    runtime.applyEvent(event, generation);
  }
  static void beginShutdown(ZoomEngineRuntime& runtime) { runtime.beginShutdown(); }
  static bool ingestRunning(ZoomEngineRuntime& runtime) {
    return runtime.videoIngestRun_.load(std::memory_order_acquire);
  }
  static bool ingestJoinable(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    return runtime.videoIngestThread_.joinable();
  }
  // C03 fixtures.
  static void disableFrameSync(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    runtime.frameSyncEnabled_ = false;
  }
  // A frame beacon through the production event path, with a no-op ingest
  // thread so nothing tries to map a named region.
  static void frameBeacon(ZoomEngineRuntime& runtime, const std::string& uuid, std::uint32_t participantId,
                          std::uint32_t width = 4, std::uint32_t height = 4) {
    std::lock_guard lock(runtime.mutex_);
    if (!runtime.videoIngestThread_.joinable()) runtime.videoIngestThread_ = std::thread([] {});
    ZoomEngineEvent event; event.kind = ZoomEngineEventKind::Frame;
    event.sourceUuid = uuid; event.participantId = participantId; event.width = width; event.height = height;
    runtime.enqueueFrameEventLocked(event);
  }
  static void installVideoRegionFor(ZoomEngineRuntime& runtime, const std::string& uuid,
                                    std::uint32_t participantId, std::shared_ptr<void> region,
                                    std::uint32_t width, std::uint32_t height) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    auto& stream = runtime.videoStreams_[uuid];
    stream = {};
    stream.regionOpaque = std::move(region);
    stream.participantId = participantId;
    stream.width = width;
    stream.height = height;
    stream.sourceEpoch = 5;
    stream.preparationLifetime = 5;
    stream.sourceGeneration = 3;
    stream.lumaRangeProbed = true;
    stream.lastFormatEmitMs = -1;
    runtime.frameSyncEnabled_ = false;
  }
  static void forceFormatFactDue(ZoomEngineRuntime& runtime, const std::string& uuid) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    runtime.videoStreams_.at(uuid).lastFormatEmitMs = -1;
  }
  // C03 round 4 fixtures: Frame events go through the production event path
  // (applyEngineEventForTest) with a no-op ingest thread, and the test drains
  // shared memory itself so every interleaving is deterministic.
  static void noBackgroundIngest(ZoomEngineRuntime& runtime) {
    std::lock_guard lock(runtime.mutex_);
    if (!runtime.videoIngestThread_.joinable()) runtime.videoIngestThread_ = std::thread([] {});
  }
  // A Frame event that changes the sharer drops the stream's mapping (the real
  // one is re-opened by name); hand the in-memory region back.
  static void attachVideoRegion(ZoomEngineRuntime& runtime, const std::string& uuid, std::shared_ptr<void> region) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    const auto stream = runtime.videoStreams_.find(uuid);
    if (stream == runtime.videoStreams_.end()) return;
    stream->second.regionOpaque = std::move(region);
    stream->second.lumaRangeProbed = true;
  }
  static void enableFrameSync(ZoomEngineRuntime& runtime) {
    std::lock_guard<EngineMutex> lock(runtime.mutex_);
    runtime.frameSyncEnabled_ = true;
  }
};
}  // namespace corevideo::modules

namespace {
// Owned in-memory SHM view exercises the real parser/copy/publication path
// without a subprocess, named region, sleeps, or background ingestion thread.
struct InMemoryVideoRegion {
  std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(sizeof(ShmFrameHeader) + 4 * 4 * 3 / 2, 128);
  ShmRegion region{};
  InMemoryVideoRegion() { region.ptr = bytes.data(); region.size = bytes.size(); setHeader(2, 4, 4); }
  InMemoryVideoRegion(std::uint32_t width, std::uint32_t height)
      : bytes(sizeof(ShmFrameHeader) + static_cast<std::size_t>(width) * height * 3 / 2, 128) {
    region.ptr = bytes.data(); region.size = bytes.size(); setHeader(2, width, height);
  }
  void setHeader(std::uint32_t sequence, std::uint32_t width, std::uint32_t height) {
    const ShmFrameHeader header{sequence, width, height, width * height};
    std::memcpy(bytes.data(), &header, sizeof(header));
  }
  static std::shared_ptr<void> holder(const std::shared_ptr<InMemoryVideoRegion>& owner) {
    return std::shared_ptr<void>(owner, &owner->region);
  }
};
struct InMemoryIsoVideoRegion {
  std::vector<uint64_t> bytes = std::vector<uint64_t>((zoom_iso::bytes + 7) / 8);
  ShmRegion region{};
  InMemoryIsoVideoRegion() { region.ptr = bytes.data(); region.size = bytes.size() * 8; }
  void write(uint32_t id, uint32_t epoch, uint32_t width = 4, uint32_t height = 4) {
    const auto pixels = static_cast<size_t>(width) * height;
    std::vector<uint8_t> y(pixels), u(pixels / 4), v(pixels / 4);
    EXPECT_TRUE(zoom_iso::write(region.ptr, region.size, epoch, id, width, height, y.data(), u.data(), v.data(), int64_t{id} * 1000));
  }
  static std::shared_ptr<void> holder(const std::shared_ptr<InMemoryIsoVideoRegion>& owner) {
    return std::shared_ptr<void>(owner, &owner->region);
  }
};
}

TEST(ZoomEngineRuntime, DisablingUnusedCpuThumbnailsPreservesMediaAndFallbackCanResume) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  auto region = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region));
  runtime.setThumbnailDemand(false);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::decodedCount(runtime), 1u);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::videoSequence(runtime), 2u);
  auto events = runtime.drainFrameEvents();
  EXPECT_FALSE(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.getString("type") == "zoom-video-frame"; }));
  runtime.setThumbnailDemand(true);
  region->setHeader(4, 4, 4);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  events = runtime.drainFrameEvents();
  EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& e) { return e.getString("type") == "zoom-video-frame"; }));
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::videoSequence(runtime), 4u);
}

#if !defined(__APPLE__)
TEST(ZoomEngineRuntime, IsoUsesItsOwnFormatAndSurvivesLatestPictureRemaps) {
  using namespace corevideo::modules;
  for (const int mutation : {0, 2, 3, 7}) {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    auto latest = std::make_shared<InMemoryVideoRegion>();
    auto replacement = std::make_shared<InMemoryVideoRegion>();
    ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(latest));
    runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
    auto ring = std::make_shared<InMemoryIsoVideoRegion>();
    const auto epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
    ring->write(2, epoch, 8, 4); // A valid new format can precede its discovery beacon.
    ZoomEngineRuntimeTestAccess::drainIso(runtime, [&] {
      ZoomEngineRuntimeTestAccess::invalidateVideo(runtime, mutation, InMemoryVideoRegion::holder(replacement));
    });
    std::vector<VideoFrame> arrivals; runtime.appendCpuVideoFrames(arrivals);
    ASSERT_EQ(arrivals.size(), 1u);
    EXPECT_EQ(arrivals[0].frameId, 2); EXPECT_EQ(arrivals[0].i420Width, 8);
    EXPECT_EQ(arrivals[0].i420Height, 4); EXPECT_EQ(arrivals[0].sourceEpoch, 5u);
  }
}

TEST(ZoomEngineRuntime, IsoFormatBeaconPreservesAlreadyAdmittedFrames) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  auto latest = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(latest));
  ZoomEngineRuntimeTestAccess::alignGenerationForBeacon(runtime);
  runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
  auto ring = std::make_shared<InMemoryIsoVideoRegion>();
  const auto epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
  ring->write(2, epoch); ZoomEngineRuntimeTestAccess::drainIso(runtime);
  ASSERT_EQ(ZoomEngineRuntimeTestAccess::isoStats(runtime, "42").pending, 1u);
  ZoomEngineRuntimeTestAccess::formatBeaconWithoutBackgroundReader(runtime);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::isoStats(runtime, "42").pending, 1u);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::isoStats(runtime, "42").released, 0u);
}

TEST(ZoomEngineRuntime, IsoStillRejectsRetiredSourceOwners) {
  using namespace corevideo::modules;
  for (const int mutation : {1, 4, 5, 6, 8, 9}) {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    auto latest = std::make_shared<InMemoryVideoRegion>();
    ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(latest));
    runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
    auto ring = std::make_shared<InMemoryIsoVideoRegion>();
    const auto epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
    ring->write(2, epoch);
    ZoomEngineRuntimeTestAccess::drainIso(runtime, [&] { ZoomEngineRuntimeTestAccess::invalidateVideo(runtime, mutation, {}); });
    std::vector<VideoFrame> arrivals; runtime.appendCpuVideoFrames(arrivals);
    EXPECT_TRUE(arrivals.empty());
  }
}

TEST(ZoomEngineRuntime, SlowIsoReaderCannotDelayOrConsumeAnotherSourcesCursor) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  auto first = std::make_shared<InMemoryVideoRegion>();
  auto second = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(first));
  ZoomEngineRuntimeTestAccess::installSecondVideoRegion(runtime, InMemoryVideoRegion::holder(second));
  runtime.setVideoConsumerDemand({
      {"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu},
      {"zoom:43", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
  auto ringA = std::make_shared<InMemoryIsoVideoRegion>();
  auto ringB = std::make_shared<InMemoryIsoVideoRegion>();
  const auto epochA = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ringA));
  const auto epochB = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ringB), "43");
  const auto workerA = ZoomEngineRuntimeTestAccess::isoWorker(runtime, "42");
  const auto workerB = ZoomEngineRuntimeTestAccess::isoWorker(runtime, "43");
  ASSERT_NE(workerA, workerB);
  ringA->write(2, epochA);
  ZoomEngineRuntimeTestAccess::drainIsoWorker(runtime, workerA, [&] {
    // Interleave a whole sequence while A's captured read is held off-lock.
    for (uint32_t id = 2; id <= 24; id += 2) {
      ringB->write(id, epochB);
      ZoomEngineRuntimeTestAccess::drainIsoWorker(runtime, workerB);
      std::vector<VideoFrame> arrivals; runtime.appendCpuVideoFrames(arrivals);
      ASSERT_EQ(arrivals.size(), 1u);
      EXPECT_EQ(arrivals.front().participantId, "43"); EXPECT_EQ(arrivals.front().frameId, id);
    }
  });
  std::vector<VideoFrame> arrivals; runtime.appendCpuVideoFrames(arrivals);
  ASSERT_EQ(arrivals.size(), 1u);
  EXPECT_EQ(arrivals.front().participantId, "42"); EXPECT_EQ(arrivals.front().frameId, 2);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::isoStats(runtime, "43").drained, 12u);
  runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::isoWorker(runtime, "42"), workerA);
}

TEST(ZoomEngineRuntime, IsoCameraRingHasOneOwnerDespiteAutoAndShareReferences) {
  using namespace corevideo::modules;
  for (const auto* alias : {"participant-video-42-auto", "screen-share-video-42-share"}) {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    auto latest = std::make_shared<InMemoryVideoRegion>();
    ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(latest));
    ZoomEngineRuntimeTestAccess::addSameParticipantAlias(runtime, alias);
    runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
    auto ring = std::make_shared<InMemoryIsoVideoRegion>();
    const auto epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
    for (uint32_t id = 2; id <= 6; id += 2) ring->write(id, epoch);
    ZoomEngineRuntimeTestAccess::drainIso(runtime);
    std::vector<VideoFrame> arrivals;
    runtime.appendCpuVideoFrames(arrivals);
    ASSERT_EQ(arrivals.size(), 3u);
    for (size_t i = 0; i < arrivals.size(); ++i) {
      EXPECT_EQ(arrivals[i].frameId, (i + 1) * 2);
      EXPECT_EQ(arrivals[i].sourceEpoch, 5u);
    }
    EXPECT_EQ(ZoomEngineRuntimeTestAccess::isoStats(runtime, "42").observed, 3u);
    // An alias cannot keep consuming the camera's mapped ring after its owner leaves.
    ZoomEngineRuntimeTestAccess::removeCamera(runtime);
    ring->write(8, epoch);
    ZoomEngineRuntimeTestAccess::drainIso(runtime);
    arrivals.clear(); runtime.appendCpuVideoFrames(arrivals);
    EXPECT_TRUE(arrivals.empty());
    ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(latest));
    ZoomEngineRuntimeTestAccess::drainIso(runtime);
    runtime.appendCpuVideoFrames(arrivals);
    ASSERT_EQ(arrivals.size(), 1u);
    EXPECT_EQ(arrivals[0].frameId, 8);
    EXPECT_EQ(arrivals[0].sourceEpoch, 5u);
  }
}

TEST(ZoomEngineRuntime, IsoAdmissionContinuesWhileLatestPictureWorkIsBlocked) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  auto latest = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(latest));
  runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
  auto ring = std::make_shared<InMemoryIsoVideoRegion>();
  const auto epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
  std::mutex gate;
  std::condition_variable changed;
  bool captured = false, release = false;
  std::thread latestReader([&] {
    ZoomEngineRuntimeTestAccess::drainLatest(runtime, [&] {
      std::unique_lock lock(gate);
      captured = true; changed.notify_all();
      changed.wait(lock, [&] { return release; });
    });
  });
  bool entered;
  {
    std::unique_lock lock(gate);
    entered = changed.wait_for(lock, std::chrono::seconds(5), [&] { return captured; });
  }
  // More arrivals than the helper ring can retain, while latest remains blocked.
  // Each independent ISO read must admit the arrival before its slot wraps.
  std::vector<VideoFrame> collected;
  for (uint32_t id = 1; entered && id <= 12; ++id) {
    ring->write(id * 2, epoch);
    ZoomEngineRuntimeTestAccess::drainIso(runtime);
    std::vector<VideoFrame> arrivals;
    runtime.appendCpuVideoFrames(arrivals);
    collected.insert(collected.end(), arrivals.begin(), arrivals.end());
  }
  const auto blockedSequence = ZoomEngineRuntimeTestAccess::videoSequence(runtime);
  {
    std::lock_guard lock(gate); release = true;
  }
  changed.notify_all(); latestReader.join();
  EXPECT_TRUE(entered);
  EXPECT_EQ(blockedSequence, 0u);
  ASSERT_EQ(collected.size(), 12u);
  for (size_t i = 0; i < collected.size(); ++i) EXPECT_EQ(collected[i].frameId, (i + 1) * 2);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::videoSequence(runtime), 2u);
  const auto stats = ZoomEngineRuntimeTestAccess::isoStats(runtime, "42");
  EXPECT_EQ(stats.accepted, 12u); EXPECT_EQ(stats.drained, 12u); EXPECT_EQ(stats.overflowed, 0u);
}

TEST(ZoomEngineRuntime, IsoRetainsEveryIngestArrivalBeforeLatestPictureSelectionAndReleasesOnDemandOff) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  runtime.installEngineProcessForTest(fake);
  auto region = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region));
  runtime.setThumbnailDemand(false);
  const std::vector<SourceVideoDemand> demand{{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}};
  runtime.setVideoConsumerDemand(demand);
  auto ring = std::make_shared<InMemoryIsoVideoRegion>();
  auto epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
  for (uint32_t sequence = 2; sequence <= 6; sequence += 2) {
    region->setHeader(sequence, 4, 4);
    ring->write(sequence, epoch);
  }
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  const auto latest = runtime.latestDecodedVideoFrames(0);
  ASSERT_EQ(latest.size(), 1u); EXPECT_EQ(latest[0].frameId, 6);
  std::vector<VideoFrame> arrivals;
  runtime.appendCpuVideoFrames(arrivals);
  ASSERT_EQ(arrivals.size(), 3u);
  for (size_t i = 0; i < arrivals.size(); ++i) {
    EXPECT_EQ(arrivals[i].frameId, static_cast<int64_t>((i + 1) * 2));
    EXPECT_EQ(arrivals[i].sourceEpoch, 5u); EXPECT_TRUE(arrivals[i].hasI420());
  }
  auto q = ZoomEngineRuntimeTestAccess::isoStats(runtime, "42");
  EXPECT_EQ(q.observed, 3u); EXPECT_EQ(q.accepted, 3u); EXPECT_EQ(q.drained, 3u); EXPECT_EQ(q.overflowed, 0u);
  region->setHeader(8, 4, 4); ring->write(8, epoch); ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  runtime.setVideoConsumerDemand({});
  arrivals.clear(); runtime.appendCpuVideoFrames(arrivals); EXPECT_TRUE(arrivals.empty());
  runtime.setVideoConsumerDemand(demand);
  epoch = ZoomEngineRuntimeTestAccess::installIsoRegion(runtime, InMemoryIsoVideoRegion::holder(ring));
  region->setHeader(10, 4, 4); ring->write(10, epoch); ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  runtime.appendCpuVideoFrames(arrivals);
  ASSERT_EQ(arrivals.size(), 1u); EXPECT_EQ(arrivals[0].frameId, 10);
}

TEST(ZoomEngineRuntime, UnavailableIsoRingCannotStopProgramOrSilentlyRecordTheLatestSlot) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  runtime.installEngineProcessForTest(fake);
  auto region = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region));
  runtime.setVideoConsumerDemand({{"zoom:42", SourceVideoConsumer::Iso, "recording", SourceVideoRepresentation::Cpu}});
  runtime.setThumbnailDemand(false);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  const auto latest = runtime.latestDecodedVideoFrames(0);
  ASSERT_EQ(latest.size(), 1u); EXPECT_EQ(latest[0].frameId, 2);
  std::vector<VideoFrame> arrivals; runtime.appendCpuVideoFrames(arrivals);
  EXPECT_TRUE(arrivals.empty());
}
#endif

TEST(ZoomEngineRuntime, UnsubscribeRetiresHeldFrameAndFrameSyncQueue) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const std::string sourceUuid = "participant-video-42-camera";
    ZoomEngineRuntimeTestAccess::seedSubscribedVideoCaches(runtime, sourceUuid, 42);
    ASSERT_TRUE(ZoomEngineRuntimeTestAccess::hasVideoCaches(runtime, sourceUuid, 42));

    EXPECT_FALSE(runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{}), 0.0).isNull());
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));
    EXPECT_NE(fake->sentLines().front().find("unsubscribe"), std::string::npos);
    EXPECT_FALSE(ZoomEngineRuntimeTestAccess::hasVideoCaches(runtime, sourceUuid, 42));
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, VideoPublicationRejectsReplacedMappingIdentityAndRetiredGenerations) {
  using namespace corevideo::modules;
  for (int mutation = 0; mutation != 8; ++mutation) {
    ZoomEngineRuntime runtime;
    auto original = std::make_shared<InMemoryVideoRegion>();
    auto replacement = std::make_shared<InMemoryVideoRegion>();
    ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(original));
    ZoomEngineRuntimeTestAccess::drainVideo(runtime, {}, [&] {
      ZoomEngineRuntimeTestAccess::invalidateVideo(runtime, mutation, InMemoryVideoRegion::holder(replacement));
    });
    EXPECT_EQ(ZoomEngineRuntimeTestAccess::videoSequence(runtime), 0u);
    EXPECT_EQ(ZoomEngineRuntimeTestAccess::decodedCount(runtime), 0u);
    EXPECT_EQ(ZoomEngineRuntimeTestAccess::staleVideoCount(runtime), 1u);
  }
}

TEST(ZoomEngineRuntime, VideoPublicationUsesCopiedSequenceAndRequiresMatchingHeaderDimensions) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  auto region = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region));
  ZoomEngineRuntimeTestAccess::drainVideo(runtime, [&] { region->setHeader(4, 2, 4); });
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::videoSequence(runtime), 0u);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::decodedCount(runtime), 0u);
  // After matching dimensions are announced, a newer complete frame can arrive
  // between the phase-1 peek and phase-2 copy. Its own sequence is consumed.
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region), 2, 4);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime, [&] { region->setHeader(6, 2, 4); });
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::videoSequence(runtime), 6u);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::decodedCount(runtime), 1u);
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::staleVideoCount(runtime), 1u);
}

TEST(ZoomEngineRuntime, IngestPublishesMetadataOnlySourceFormatFact) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  auto region = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region));
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  const auto firstEvents = runtime.drainFrameEvents();
  EXPECT_TRUE(std::none_of(firstEvents.begin(), firstEvents.end(), [](const auto& event) {
    return event.getString("type") == "zoom-source-format";
  }));  // one frame cannot measure fps; an existing thumbnail may still emit
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  region->setHeader(4, 4, 4);
  ZoomEngineRuntimeTestAccess::forceNextFormatFactDue(runtime);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  const auto events = runtime.drainFrameEvents();
  const auto fact = std::find_if(events.begin(), events.end(), [](const auto& event) {
    return event.getString("type") == "zoom-source-format";
  });
  ASSERT_NE(fact, events.end());
  const auto* format = fact->get("format");
  ASSERT_TRUE(format);
  EXPECT_EQ(format->getString("participantId"), "42");
  EXPECT_EQ(format->getNumber("width"), 4);
  EXPECT_EQ(format->getNumber("height"), 4);
  EXPECT_GT(format->getNumber("fps"), 0);
  EXPECT_TRUE(fact->stringify().find("bgraBase64") == std::string::npos);
}

#if defined(_WIN32) && COREVIDEO_WITH_D3D11 && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS
TEST(ZoomEngineRuntime, ActualDecodedArrivalPreparesExactGpuViewWithoutRestampingSelectedCpuFrame) {
  using namespace corevideo::modules;
  struct Flags {
    std::string cpu, monitor;
    Flags() {
      const char* raw = std::getenv("COREVIDEO_CPU_SOURCE_PREPARATION"); cpu = raw ? raw : "";
      raw = std::getenv("COREVIDEO_ISOLATE_MONITORS"); monitor = raw ? raw : "";
      setEnv("COREVIDEO_CPU_SOURCE_PREPARATION", "1"); setEnv("COREVIDEO_ISOLATE_MONITORS", "0");
    }
    ~Flags() { setEnv("COREVIDEO_CPU_SOURCE_PREPARATION", cpu.c_str()); setEnv("COREVIDEO_ISOLATE_MONITORS", monitor.c_str()); }
  } flags;
  auto compositor = createD3D11Compositor(); ASSERT_TRUE(compositor);
  ZoomEngineRuntime runtime;
  auto region = std::make_shared<InMemoryVideoRegion>();
  ZoomEngineRuntimeTestAccess::installVideoRegion(runtime, InMemoryVideoRegion::holder(region));
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  auto frames = runtime.latestDecodedVideoFrames(100);
  ASSERT_EQ(frames.size(), 1u);
  ASSERT_TRUE(frames.front().preparedGpu);
  EXPECT_EQ(frames.front().sourceEpoch, 5u);
  EXPECT_EQ(frames.front().sourceGeneration, 3u);
  EXPECT_GT(frames.front().captureTimestamp100ns, 0);
  const auto original = frames.front();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  std::shared_ptr<const GpuVideoFrame> ready;
  do {
    ready = frames.front().preparedGpu->acquire(true);
    if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } while (!ready && std::chrono::steady_clock::now() < deadline);
  ASSERT_TRUE(ready);
  frames = runtime.latestDecodedVideoFrames(200);
  EXPECT_EQ(frames.front().i420, original.i420);
  EXPECT_EQ(frames.front().frameId, original.frameId);
  EXPECT_EQ(frames.front().sourceEpoch, original.sourceEpoch);
  EXPECT_EQ(frames.front().captureTimestamp100ns, original.captureTimestamp100ns);
  EXPECT_EQ(frames.front().timestampMs, 200);
  EXPECT_EQ(ready->sourceCaptureTimestamp100ns, original.captureTimestamp100ns);
  EXPECT_EQ(ready->sourceFrameId, original.frameId);
  CompositorRenderPlan plan; plan.width = plan.height = 32;
  CompositorRenderPlanLayer layer; layer.kind = "participant-video";
  layer.sourceId = layer.participantId = "42"; layer.rect = {0, 0, 1, 1};
  plan.layers.push_back(layer);
  auto result = compositor->render(plan, frames);
  ASSERT_FALSE(result.preview.bgra.empty());
  EXPECT_NEAR(result.preview.bgra[(16 * 32 + 16) * 4], 128, 1);
  EXPECT_EQ(compositor->sourceTexStats().cachedUploads, 0u);
  EXPECT_EQ(compositor->sourceTexStats().scratchUploads, 0u);
}
#endif

TEST(ZoomEngineRuntime, WaitingRoomAnswersJoinAndAdmitsAfterTheJoinDeadline) {
  using namespace corevideo::modules;
  using namespace std::chrono_literals;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "500");
  ZoomEngineRuntime runtime;
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  runtime.installEngineProcessForTest(fake);
  const auto generation = ZoomEngineRuntimeTestAccess::generation(runtime);
  auto joining = std::async(std::launch::async, [&] {
    return runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "123456789"}});
  });
  ASSERT_TRUE(fake->waitForSentLines(1, 2s));
  const auto afterDeadline = std::chrono::steady_clock::now() + 550ms;
  const auto waiting = parseZoomEngineEvent(R"({"cmd":"waiting_room"})").value();
  ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, waiting, generation);
  EXPECT_TRUE(joining.wait_for(300ms) == std::future_status::ready);
  EXPECT_EQ(joining.get().getString("meetingState"), "waiting_room");
  std::this_thread::sleep_until(afterDeadline);
  EXPECT_EQ(runtime.snapshot().getString("meetingState"), "waiting_room");
  EXPECT_EQ(ZoomEngineRuntimeTestAccess::generation(runtime), generation);
  ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, generation);
  EXPECT_EQ(runtime.snapshot().getString("meetingState"), "in_meeting");
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

TEST(ZoomEngineRuntime, WaitingRoomMediaWarningKeepsStaleRosterAndFramesOutsideUntilAdmission) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ZoomEngineRuntime runtime;
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  const auto emit = [&](const char* line) { runtime.applyEngineEventForTest(parseZoomEngineEvent(line).value()); };
  emit(R"({"cmd":"waiting_room"})");
  emit(R"({"cmd":"error","msg":"raw_media_start_failed","reason":"not_in_meeting"})");
  emit(R"({"cmd":"participants","meeting_generation":1,"roster_revision":4,"participants":[{"id":42}]})");
  emit(R"({"cmd":"frame","participant_id":42,"source_uuid":"participant-video-42-camera","w":4,"h":4,"byte_len":24})");
  const auto waiting = runtime.snapshot();
  EXPECT_EQ(waiting.getString("meetingState"), "waiting_room");
  ASSERT_TRUE(waiting.get("warnings") != nullptr);
  EXPECT_EQ(waiting.get("warnings")->asArray().back().asString(), "raw_media_start_failed");
  EXPECT_TRUE(waiting.get("participants")->asArray().empty());
  EXPECT_FALSE(ZoomEngineRuntimeTestAccess::hasVideoCaches(runtime, "participant-video-42-camera", 42));
  emit(R"({"cmd":"joined"})");
  emit(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":43}]})");
  const auto admitted = runtime.snapshot();
  EXPECT_EQ(admitted.getString("meetingState"), "in_meeting");
  ASSERT_EQ(admitted.get("participants")->asArray().size(), 1u);
  EXPECT_EQ(admitted.get("participants")->asArray().front().getString("userId"), "43");
}

TEST(ZoomEngineRuntime, WaitingRoomRejectionAuthenticationFailureAndHelperLossAreTerminal) {
  using namespace corevideo::modules;
  for (const auto* verdict : {R"({"cmd":"error","msg":"meeting_failed","reason":"MEETING_FAIL_PASSWORD_ERR"})",
                              R"({"cmd":"auth_fail","stage":"sdk_auth"})",
                              R"({"cmd":"error","msg":"identity_expired"})", ""}) {
    setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
    ZoomEngineRuntime runtime;
    unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
    auto fake = std::make_shared<FakeZoomEngineProcessClient>();
    runtime.installEngineProcessForTest(fake);
    runtime.applyEngineEventForTest({ZoomEngineEventKind::WaitingRoom});
    if (*verdict) {
      runtime.applyEngineEventForTest(parseZoomEngineEvent(verdict).value());
    } else {
      fake->setRunning(false);
      ZoomEngineRuntimeTestAccess::runReader(runtime);
    }
    runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "error");
  }
}

TEST(ZoomEngineRuntime, HostEndingTheWaitingSessionFencesLateAdmission) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ZoomEngineRuntime runtime;
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  runtime.applyEngineEventForTest({ZoomEngineEventKind::WaitingRoom});
  runtime.applyEngineEventForTest({ZoomEngineEventKind::Left});
  runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
  EXPECT_EQ(runtime.snapshot().getString("meetingState"), "idle");
}

TEST(ZoomEngineRuntime, LegacyUnversionedRosterStillWorksAfterReadmission) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ZoomEngineRuntime runtime;
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  const auto emit = [&](const char* line) { runtime.applyEngineEventForTest(parseZoomEngineEvent(line).value()); };
  emit(R"({"cmd":"joined"})");
  emit(R"({"cmd":"participants","participants":[{"id":42}]})");
  emit(R"({"cmd":"waiting_room"})");
  emit(R"({"cmd":"joined"})");
  emit(R"({"cmd":"participants","participants":[{"id":43}]})");
  const auto admitted = runtime.snapshot();
  ASSERT_EQ(admitted.get("participants")->asArray().size(), 1u);
  EXPECT_EQ(admitted.get("participants")->asArray().front().getString("userId"), "43");
}

TEST(ZoomEngineRuntime, ReadmissionRequiresANewerVersionedRosterGeneration) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ZoomEngineRuntime runtime;
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  const auto emit = [&](const char* line) { runtime.applyEngineEventForTest(parseZoomEngineEvent(line).value()); };
  emit(R"({"cmd":"joined"})");
  emit(R"({"cmd":"participants","meeting_generation":1,"roster_revision":4,"participants":[{"id":42}]})");
  emit(R"({"cmd":"waiting_room"})");
  emit(R"({"cmd":"joined"})");
  emit(R"({"cmd":"participants","meeting_generation":1,"roster_revision":9,"participants":[{"id":42}]})");
  EXPECT_TRUE(runtime.snapshot().get("participants")->asArray().empty());
  emit(R"({"cmd":"participants","meeting_generation":2,"roster_revision":1,"participants":[{"id":43}]})");
  const auto admitted = runtime.snapshot();
  ASSERT_EQ(admitted.get("participants")->asArray().size(), 1u);
  EXPECT_EQ(admitted.get("participants")->asArray().front().getString("userId"), "43");
}

TEST(ZoomEngineRuntime, CancellingOrReplacingWaitingJoinFencesStaleAdmission) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/missing/corevideo-zoom-engine.exe");
  for (bool cancel : {false, true}) {
    ZoomEngineRuntime runtime;
    auto fake = std::make_shared<FakeZoomEngineProcessClient>();
    runtime.installEngineProcessForTest(fake);
    const auto generation = ZoomEngineRuntimeTestAccess::generation(runtime);
    const auto waiting = parseZoomEngineEvent(R"({"cmd":"waiting_room"})").value();
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, waiting, generation);
    ASSERT_EQ(runtime.snapshot().getString("meetingState"), "waiting_room");
    if (cancel) {
      const auto left = runtime.leave();
      EXPECT_EQ(left.getString("meetingState"), "idle");
      ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, generation);
      ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, waiting, generation);
      EXPECT_EQ(runtime.snapshot().getString("meetingState"), "idle");
    }
    const auto retry = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "987654321"}});
    EXPECT_FALSE(fake->running());
    EXPECT_EQ(retry.getString("meetingState"), "error");  // new executable deliberately missing
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, generation);
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "error");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, RejectedJoinSurvivesSdkLeftButNotOperatorLeaveOrRetry) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/missing/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "300");
  ZoomEngineRuntime runtime;
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  runtime.installEngineProcessForTest(fake);
  const auto generation = ZoomEngineRuntimeTestAccess::generation(runtime);
  auto joining = std::async(std::launch::async, [&] {
    return runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "123456789"}});
  });
  ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::seconds(2)));
  const auto emit = [&](const char* line) {
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, parseZoomEngineEvent(line).value(), generation);
  };
  emit(R"({"cmd":"participants","meeting_generation":1,"roster_revision":4,"participants":[{"id":42}]})");
  emit(R"({"cmd":"error","msg":"meeting_failed","code":504,"reason":"MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING"})");
  emit(R"({"cmd":"left"})");
  emit(R"({"cmd":"left"})");  // Disconnecting, then Ended.
  for (const auto& snapshot : {joining.get(), runtime.snapshot()}) {
    EXPECT_EQ(snapshot.getString("meetingState"), "error");
    EXPECT_TRUE(snapshot.get("participants")->asArray().empty());
    EXPECT_GT(snapshot.getNumber("rosterRevision"), 4);
    ASSERT_TRUE(snapshot.get("warnings") != nullptr);
    EXPECT_EQ(snapshot.get("warnings")->asArray().back().asString(),
              "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again.");
  }
  EXPECT_EQ(runtime.leave().getString("meetingState"), "idle");
  emit(R"({"cmd":"joined"})");
  EXPECT_EQ(runtime.snapshot().getString("meetingState"), "idle");
  EXPECT_TRUE(runtime.snapshot().get("warnings") == nullptr);
  const auto retry = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "987654321"}});
  EXPECT_FALSE(fake->running());
  EXPECT_EQ(retry.stringify().find("requires you to sign in"), std::string::npos);
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

TEST(ZoomEngineRuntime, AuthAndJoinTimeoutsRetireHelperAndRejectLateEvents) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "0");
  for (const bool alreadyAuthenticated : {false, true}) {
    ZoomEngineRuntime runtime;
    auto fake = std::make_shared<FakeZoomEngineProcessClient>();
    runtime.installEngineProcessForTest(fake);
    if (alreadyAuthenticated) ZoomEngineRuntimeTestAccess::markInitialized(runtime);
    const auto oldGeneration = ZoomEngineRuntimeTestAccess::generation(runtime);
    const auto result = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "123456789"}});
    EXPECT_EQ(result.getString("meetingState"), "error");
    EXPECT_GT(ZoomEngineRuntimeTestAccess::generation(runtime), oldGeneration);
    // Both an already-read callback and a newly read callback from the retired
    // helper must preserve the timeout; callbacks have no SDK operation ID.
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, oldGeneration);
    runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "error");
    // The retry may fail to launch our intentionally missing executable, but it
    // must first stop the still-running fake rather than reinitialize its SDK.
    const auto retry = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "987654321"}});
    EXPECT_FALSE(fake->running());
    EXPECT_EQ(retry.getString("meetingState"), "error");
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, oldGeneration);
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "error");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

// Mac 1.0.0, 2026-11-15: shell log "Timed out waiting for Zoom meeting join
// result." while the engine reported, a moment later,
// meeting_failed 504 MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING. The
// retired helper's verdict for THAT join must replace the timeout text; the
// rest of what it says (a late Joined, a roster) stays quarantined.
TEST(ZoomEngineRuntime, ALateJoinVerdictFromTheTimedOutHelperReplacesTheTimeout) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "0");
  const auto lateFailure = parseZoomEngineEvent(
      R"({"cmd":"error","msg":"meeting_failed","code":504,"reason":"MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING"})").value();
  const auto warningsOf = [](ZoomEngineRuntime& runtime) {
    std::vector<std::string> out;
    const auto snapshot = runtime.snapshot();
    if (const auto* warnings = snapshot.get("warnings")) {
      for (const auto& w : warnings->asArray()) out.push_back(w.asString());
    }
    return out;
  };
  {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    ZoomEngineRuntimeTestAccess::markInitialized(runtime);
    const auto retired = ZoomEngineRuntimeTestAccess::generation(runtime);
    runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "98928664310"}});
    ASSERT_EQ(warningsOf(runtime), std::vector<std::string>{"Timed out waiting for Zoom meeting join result."});
    // A late Joined from the retired helper changes nothing.
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, retired);
    // A failure from some OTHER generation is not this join's verdict.
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, lateFailure, retired + 7);
    ASSERT_EQ(warningsOf(runtime), std::vector<std::string>{"Timed out waiting for Zoom meeting join result."});
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, lateFailure, retired);
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "error");
    EXPECT_EQ(warningsOf(runtime), std::vector<std::string>{
        "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again."});
  }
  {
    // After Leave the retired helper's word is no longer wanted.
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    ZoomEngineRuntimeTestAccess::markInitialized(runtime);
    const auto retired = ZoomEngineRuntimeTestAccess::generation(runtime);
    runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "98928664310"}});
    runtime.leave();
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, lateFailure, retired);
    for (const auto& w : warningsOf(runtime)) EXPECT_EQ(w.find("sign in"), std::string::npos) << w;
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

// The same rule through the real reader loop: after the timeout the reader
// must keep reading the retired helper long enough to take its verdict (it
// used to return on restartBeforeJoin_ and the 504 was never read).
TEST(ZoomEngineRuntime, TheReaderKeepsReadingATimedOutHelperForItsVerdict) {
  using namespace corevideo::modules;
  class ScriptedClient : public FakeZoomEngineProcessClient {
   public:
    std::optional<ZoomEngineEvent> readEvent() override {
      std::lock_guard<std::mutex> lock(m_);
      if (script_.empty()) return std::nullopt;
      auto next = script_.front();
      script_.erase(script_.begin());
      return next;
    }
    void push(ZoomEngineEvent event) {
      std::lock_guard<std::mutex> lock(m_);
      script_.push_back(std::move(event));
    }
   private:
    std::mutex m_;
    std::vector<ZoomEngineEvent> script_;
  };
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "0");
  {
    ZoomEngineRuntime runtime;
    auto fake = std::make_shared<ScriptedClient>();
    runtime.installEngineProcessForTest(fake);
    ZoomEngineRuntimeTestAccess::markInitialized(runtime);
    runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "98928664310"}});
    fake->push({ZoomEngineEventKind::Joined});  // quarantined
    fake->push(parseZoomEngineEvent(
        R"({"cmd":"error","msg":"meeting_failed","code":504,"reason":"MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING"})").value());
    ZoomEngineRuntimeTestAccess::runReader(runtime);
    const auto snapshot = runtime.snapshot();
    EXPECT_EQ(snapshot.getString("meetingState"), "error");
    ASSERT_TRUE(snapshot.get("warnings") != nullptr);
    const auto& warnings = snapshot.get("warnings")->asArray();
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_EQ(warnings[0].asString(),
              "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again.");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

TEST(ZoomEngineRuntime, ActiveJoinRetiresOldHelperInsteadOfReturningItsJoinedState) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/missing/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "0");
  {
    ZoomEngineRuntime runtime;
    auto fake = std::make_shared<FakeZoomEngineProcessClient>();
    runtime.installEngineProcessForTest(fake);
    runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
    ZoomEngineRuntimeTestAccess::seedSubscribedVideoCaches(runtime, "old-camera", 42);
    const auto oldGeneration = ZoomEngineRuntimeTestAccess::generation(runtime);
    const auto result = runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "987654321"}});
    // Replacement deliberately cannot launch. Success here can only have come
    // from the previous meeting, and its SDK must not remain alive/subscribed.
    EXPECT_FALSE(fake->running());
    EXPECT_EQ(result.getString("meetingState"), "error");
    EXPECT_FALSE(ZoomEngineRuntimeTestAccess::hasVideoCaches(runtime, "old-camera", 42));
    EXPECT_GT(ZoomEngineRuntimeTestAccess::generation(runtime), oldGeneration);
    ZoomEngineRuntimeTestAccess::applyFromGeneration(runtime, {ZoomEngineEventKind::Joined}, oldGeneration);
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "error");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

TEST(ZoomEngineRuntime, InvalidJoinDoesNotRetireAnActiveMeeting) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/missing/corevideo-zoom-engine.exe");
  {
    ZoomEngineRuntime runtime;
    auto fake = std::make_shared<FakeZoomEngineProcessClient>();
    runtime.installEngineProcessForTest(fake);
    runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
    ZoomEngineRuntimeTestAccess::seedSubscribedVideoCaches(runtime, "old-camera", 42);
    const auto generation = ZoomEngineRuntimeTestAccess::generation(runtime);
    const auto result = runtime.join(corevideo::rpc::Json::Object{{"meetingUrl", "https://zoom.us/j/invalid"}});
    EXPECT_EQ(result.getString("meetingState"), "error");
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "in_meeting");
    EXPECT_TRUE(fake->running());
    EXPECT_TRUE(ZoomEngineRuntimeTestAccess::hasVideoCaches(runtime, "old-camera", 42));
    EXPECT_EQ(ZoomEngineRuntimeTestAccess::generation(runtime), generation);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, LateFrameDuringShutdownCannotReplaceJoinableIngestThread) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  ZoomEngineEvent frame;
  frame.kind = ZoomEngineEventKind::Frame;
  frame.sourceUuid = "shutdown-regression-no-shared-memory";
  frame.participantId = 4242;
  frame.width = 2;
  frame.height = 2;
  runtime.applyEngineEventForTest(frame);
  ASSERT_TRUE(ZoomEngineRuntimeTestAccess::ingestRunning(runtime));
  ASSERT_TRUE(ZoomEngineRuntimeTestAccess::ingestJoinable(runtime));

  // Exercise the precise destructor window: stop is published, but the old
  // std::thread has not been joined. A late reader event previously assigned a
  // new thread over this joinable owner and called std::terminate.
  ZoomEngineRuntimeTestAccess::beginShutdown(runtime);
  runtime.applyEngineEventForTest(frame);
  EXPECT_FALSE(ZoomEngineRuntimeTestAccess::ingestRunning(runtime));
  EXPECT_TRUE(ZoomEngineRuntimeTestAccess::ingestJoinable(runtime));
  // Destruction must join the existing owner outside the event mutex.
}

TEST(ZoomEngineRuntime, ShutdownBeforeFirstFrameNeverStartsIngest) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  ZoomEngineRuntimeTestAccess::beginShutdown(runtime);
  ZoomEngineEvent frame;
  frame.kind = ZoomEngineEventKind::Frame;
  frame.sourceUuid = "shutdown-before-first-frame";
  frame.participantId = 4242;
  frame.width = 2;
  frame.height = 2;
  runtime.applyEngineEventForTest(frame);
  EXPECT_FALSE(ZoomEngineRuntimeTestAccess::ingestRunning(runtime));
  EXPECT_FALSE(ZoomEngineRuntimeTestAccess::ingestJoinable(runtime));
}

namespace {

const corevideo::rpc::Json* findChurnSource(const corevideo::rpc::Json& churn,
                                            const std::string& sourceUuid) {
  const auto* sources = churn.get("sources");
  if (!sources || !sources->isArray()) return nullptr;
  for (const auto& source : sources->asArray()) {
    if (source.getString("sourceUuid") == sourceUuid) return &source;
  }
  return nullptr;
}

}  // namespace


TEST(ZoomEngineRuntime, SubscriptionChurnNamesResolutionChangesAndTeardowns) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    // 301 is on the wall and 302 is the fixed Program route: BOTH 1080P (owner
    // ruling 2026-09-20: "All sources should be pulling at the highest available
    // for zoom. We shouldn't only pull a 720 until they are in preview").
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("301", "participant-video", "multiview"),
                                subscriptionRequest("302", "participant-video", "program"),
                            }),
                            10.0);
    {
      const auto churn = runtime.subscriptionChurnState();
      EXPECT_TRUE(churn.get("engine")->asBool(false));
      EXPECT_EQ(churn.getNumber("totalChurn"), 0);  // starting is not churning
      const auto* wall = findChurnSource(churn, "participant-video-301-camera");
      ASSERT_NE(wall, nullptr);
      EXPECT_EQ(wall->getNumber("generation"), 1);
      EXPECT_EQ(wall->getNumber("churn"), 0);
      EXPECT_EQ(wall->getString("lastReason"), "initial");
      EXPECT_EQ(wall->getNumber("resolution"), 2);  // 1080P from the start
      EXPECT_TRUE(wall->get("subscribed")->asBool(false));
      const auto* program = findChurnSource(churn, "participant-video-302-camera");
      ASSERT_NE(program, nullptr);
      EXPECT_EQ(program->getNumber("resolution"), 2);  // 1080P
    }

    // 301 is cued to Preview: NOTHING moves. Every in-show source is already at
    // the top tier, so a cue is not a re-subscribe and the live 2026-09-20 "color
    // shift in preview when selecting a source" (Zoom's 720P and 1080P encodes of
    // one camera differ in tone; the cue swapped one for the other) cannot recur.
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("301", "participant-video", "preview"),
                                subscriptionRequest("302", "participant-video", "program"),
                            }),
                            20.0);
    {
      const auto churn = runtime.subscriptionChurnState();
      EXPECT_EQ(churn.getNumber("totalChurn"), 0);
      EXPECT_EQ(churn.getNumber("lastResolutionChanges"), 0);
      const auto* cued = findChurnSource(churn, "participant-video-301-camera");
      ASSERT_NE(cued, nullptr);
      EXPECT_EQ(cued->getNumber("generation"), 1);
      EXPECT_EQ(cued->getNumber("churn"), 0);
      EXPECT_EQ(cued->getString("lastReason"), "initial");
      EXPECT_EQ(cued->getNumber("resolution"), 2);
    }

    // Uncued back to the wall: still 1080P, still the same renderer. (The
    // no-ratchet downgrade of #478 R4 is still honoured by the engine for a
    // request that DOES drop — the cap's demotion — it just never happens here.)
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("301", "participant-video", "multiview"),
                                subscriptionRequest("302", "participant-video", "program"),
                            }),
                            25.0);
    {
      const auto churn = runtime.subscriptionChurnState();
      EXPECT_EQ(churn.getNumber("totalChurn"), 0);
      const auto* uncued = findChurnSource(churn, "participant-video-301-camera");
      ASSERT_NE(uncued, nullptr);
      EXPECT_EQ(uncued->getNumber("generation"), 1);
      EXPECT_EQ(uncued->getNumber("resolution"), 2);
      EXPECT_EQ(uncued->getString("lastReason"), "initial");
    }

    // 302 falls out of the requested set entirely — the cap-reordering shape.
    // Its ledger SURVIVES the unsubscribe: a record erased with the subscription
    // could not answer the question it exists for.
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("301", "participant-video", "program"),
                            }),
                            30.0);
    {
      const auto churn = runtime.subscriptionChurnState();
      const auto* dropped = findChurnSource(churn, "participant-video-302-camera");
      ASSERT_NE(dropped, nullptr);
      EXPECT_FALSE(dropped->get("subscribed")->asBool(true));
      EXPECT_EQ(dropped->getNumber("generation"), 2);
      EXPECT_EQ(dropped->getNumber("churn"), 1);
      // No roster in this harness, so the retire reads as a departure; the
      // cap-eviction/unrouted/departure split is pinned by the policy test and
      // ARetireIsACapEvictionOnlyWhenTheShellNamesItAShortfall.
      EXPECT_EQ(dropped->getString("lastReason"), "departure");
      EXPECT_EQ(churn.getNumber("subscribedCount"), 1);
      EXPECT_EQ(churn.getNumber("sourceCount"), 2);
    }

    // Coming back is churn too, and the generation keeps advancing.
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("301", "participant-video", "program"),
                                subscriptionRequest("302", "participant-video", "program"),
                            }),
                            40.0);
    {
      const auto churn = runtime.subscriptionChurnState();
      const auto* back = findChurnSource(churn, "participant-video-302-camera");
      ASSERT_NE(back, nullptr);
      EXPECT_TRUE(back->get("subscribed")->asBool(false));
      EXPECT_EQ(back->getNumber("generation"), 3);
      EXPECT_EQ(back->getString("lastReason"), "resubscribe");
    }
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// ---------------------------------------------------------------------------
// #478 (live 2026-09-11): an active-speaker flip rebuilt two engine renderers,
// because resolution was `purpose == "active-speaker" ? 1080P : 720P` and
// resolution is part of the subscription key. The tier is now stable.
// ---------------------------------------------------------------------------

TEST(ZoomSubscriptionResolutionPolicyRules, ResolutionIsAStableTierNotWhoIsTalking) {
  using Policy = corevideo::modules::ZoomSubscriptionResolutionPolicy;
  // Fixed bus routes and screen share: full resolution.
  EXPECT_EQ(Policy::requestedResolution("participant-video", "program"), Policy::k1080P);
  EXPECT_EQ(Policy::requestedResolution("participant-video", "preview"), Policy::k1080P);
  EXPECT_EQ(Policy::requestedResolution("screen-share", "program"), Policy::k1080P);
  EXPECT_EQ(Policy::requestedResolution("screen-share", ""), Policy::k1080P);
  // The Tiles wall is 1080P too (2026-09-13): a wall member must not flip
  // resolution when soloed in preview, so program-tiles and preview-tiles hold
  // the same 1080P tier as the buses. Live-soak-proven at 8 concurrent.
  EXPECT_EQ(Policy::requestedResolution("participant-video", "program-tiles"), Policy::k1080P);
  EXPECT_EQ(Policy::requestedResolution("participant-video", "preview-tiles"), Policy::k1080P);
  // EVERY camera purpose is the top tier (owner ruling 2026-09-20, "all sources
  // should be pulling at the highest available"): multiview, iso and a
  // follow-speaker route's speaker too. A change of speaker still moves no key,
  // and a cue no longer does either — there is no lower tier to flip from.
  EXPECT_EQ(Policy::requestedResolution("participant-video", "active-speaker"), Policy::k1080P);
  EXPECT_EQ(Policy::requestedResolution("participant-video", "multiview"), Policy::k1080P);
  EXPECT_EQ(Policy::requestedResolution("participant-video", "iso"), Policy::k1080P);
  // The macOS shell's kind "video"/purpose "program" for every assigned guest is
  // NOT promoted to N x 1080P.
  EXPECT_EQ(Policy::requestedResolution("video", "program"), Policy::k720P);

  // Every camera purpose wants the top tier; only the kind gates it.
  EXPECT_TRUE(Policy::wantsFullResolution("participant-video", "program-tiles"));
  EXPECT_TRUE(Policy::wantsFullResolution("participant-video", "preview-tiles"));
  EXPECT_TRUE(Policy::wantsFullResolution("participant-video", "multiview"));
  EXPECT_TRUE(Policy::wantsFullResolution("participant-video", "iso"));
  EXPECT_FALSE(Policy::wantsFullResolution("video", "program"));
}

TEST(ZoomSubscriptionResolutionPolicyRules, FullResolutionIsCappedInPayloadOrder) {
  using Policy = corevideo::modules::ZoomSubscriptionResolutionPolicy;
  Policy::Budget budget;
  // The shell orders Program routes before Preview routes, so the cap spends 1080P on
  // Program first.
  for (int i = 0; i < Policy::kMaxConcurrentFullResolutionCameras; ++i) {
    EXPECT_EQ(budget.resolve("participant-video", i % 2 == 0 ? "program" : "preview"), Policy::k1080P);
  }
  // Past the cap EVERY camera purpose is demoted, multiview included (it wants
  // 1080P too now), and each demotion is counted.
  EXPECT_EQ(budget.resolve("participant-video", "preview"), Policy::k720P);
  EXPECT_EQ(budget.resolve("participant-video", "multiview"), Policy::k720P);
  // A screen share is never demoted and never spends the camera budget.
  EXPECT_EQ(budget.resolve("screen-share", "program"), Policy::k1080P);
  EXPECT_EQ(budget.granted(), Policy::kMaxConcurrentFullResolutionCameras);
  EXPECT_EQ(budget.demoted(), 2);
}

TEST(ZoomSubscriptionResolutionPolicyRules, SessionCameraCeilingIsUniformAcrossPurposes) {
  using Policy = corevideo::modules::ZoomSubscriptionResolutionPolicy;
  for (const int requested : {Policy::k360P, Policy::k720P, Policy::k1080P}) {
    Policy::Budget budget(requested);
    for (const auto purpose : {"program", "preview", "multiview", "iso", "active-speaker"}) {
      EXPECT_EQ(budget.resolve("participant-video", purpose), requested);
    }
    EXPECT_EQ(budget.resolve("screen-share", "program"), Policy::k1080P);
    EXPECT_EQ(budget.resolve("video", "program"), (std::min)(requested, Policy::k720P));
  }
  EXPECT_EQ(Policy::clampCameraMax(-1), Policy::k360P);
  EXPECT_EQ(Policy::clampCameraMax(3), Policy::k1080P);
}

TEST(ZoomCameraFrameRatePolicy, LocalCeilingPreservesThirtyAndCapsSixty) {
  using Policy = corevideo::modules::ZoomCameraFrameRatePolicy;
  EXPECT_EQ(Policy::clamp(30), 30);
  EXPECT_EQ(Policy::clamp(31), 60);
  Policy::Budget thirty;
  int passedSixty = 0;
  for (int frame = 0; frame < 120; ++frame)
    if (thirty.accept(frame * (1000.0 / 60.0), 30)) ++passedSixty;
  EXPECT_GE(passedSixty, 59);
  EXPECT_LE(passedSixty, 62);
  Policy::Budget nativeThirty;
  for (int frame = 0; frame < 60; ++frame)
    EXPECT_TRUE(nativeThirty.accept(frame * (1000.0 / 30.0), 30));
  Policy::Budget defaultSixty;
  for (int frame = 0; frame < 120; ++frame)
    EXPECT_TRUE(defaultSixty.accept(frame * (1000.0 / 60.0), 60));
}

TEST(ZoomEngineRuntime, JoinCameraCeilingControlsTheSubscriptionKeyWithoutCueChurn) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "1000");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    runtime.applyEngineEventForTest({corevideo::modules::ZoomEngineEventKind::AuthOk});
    std::atomic<bool> cancelled{false};
    corevideo::rpc::Json joined;
    std::thread joinThread([&] {
      joined = runtime.join(corevideo::rpc::Json::Object{
          {"meetingNumber", "123456789"}, {"cameraMaxResolution", 0},
          {"cameraMaxFps", 30}},
          [&] { return cancelled.load(); });
    });
    const bool joinSent = fake->waitForSentLines(1, std::chrono::seconds(2));
    if (joinSent) runtime.applyEngineEventForTest({corevideo::modules::ZoomEngineEventKind::Joined});
    if (!joinSent) cancelled.store(true);
    joinThread.join();
    ASSERT_TRUE(joinSent);
    ASSERT_EQ(joined.getString("meetingState"), "in_meeting");
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("401", "participant-video", "multiview"),
        subscriptionRequest("402", "screen-share", "program"),
    }), 10.0);
    ASSERT_TRUE(fake->waitForSentLines(3, std::chrono::milliseconds(5000)));
    auto churn = runtime.subscriptionChurnState();
    EXPECT_EQ(churn.getNumber("cameraMaxResolution"), 0);
    EXPECT_EQ(runtime.cameraMaxDimensions(), (std::pair{640, 360}));
    EXPECT_EQ(churn.getNumber("cameraMaxFps"), 30);
    const auto* camera = findChurnSource(churn, "participant-video-401-camera");
    const auto* share = findChurnSource(churn, "screen-share-402-share");
    ASSERT_NE(camera, nullptr);
    ASSERT_NE(share, nullptr);
    EXPECT_EQ(camera->getNumber("resolution"), 0);
    EXPECT_EQ(share->getNumber("resolution"), 2);
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
        subscriptionRequest("401", "participant-video", "program"),
        subscriptionRequest("402", "screen-share", "program"),
    }), 20.0);
    EXPECT_EQ(runtime.subscriptionChurnState().getNumber("lastResolutionChanges"), 0);
    EXPECT_EQ(fake->sentLines().size(), 3u);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

TEST(EngineResolutionPolicy, ALowerRequestRebuildsOnlyWhenNoOtherTargetNeedsTheHigherOne) {
  // Raising always rebuilt. Lowering used to be a no-op forever (the ratchet that put
  // every rotated guest at 1080P); now it rebuilds when this is the renderer's only target.
  EXPECT_TRUE(video_resolution_needs_rebuild(2, 1, 0));
  EXPECT_TRUE(video_resolution_needs_rebuild(2, 1, 3));
  EXPECT_TRUE(video_resolution_needs_rebuild(1, 2, 0));
  EXPECT_FALSE(video_resolution_needs_rebuild(1, 2, 1));
  EXPECT_FALSE(video_resolution_needs_rebuild(1, 1, 0));
  EXPECT_FALSE(video_resolution_needs_rebuild(2, 2, 0));
}

TEST(ZoomEngineRuntime, AnActiveSpeakerFlipCausesNoTeardown) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    // The exact shape the pre-#478 shell sent: the talker first as
    // "active-speaker", everyone else on the wall.
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("401", "participant-video", "active-speaker"),
                                subscriptionRequest("402", "participant-video", "multiview"),
                            }),
                            10.0);
    ASSERT_TRUE(fake->waitForSentLines(2, std::chrono::milliseconds(5000)));

    // 402 starts talking.
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("402", "participant-video", "active-speaker"),
                                subscriptionRequest("401", "participant-video", "multiview"),
                            }),
                            20.0);
    // And back again.
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("401", "participant-video", "active-speaker"),
                                subscriptionRequest("402", "participant-video", "multiview"),
                            }),
                            30.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Nothing re-sent, nothing torn down, no generation moved.
    EXPECT_EQ(fake->sentLines().size(), 2u);
    const auto churn = runtime.subscriptionChurnState();
    EXPECT_EQ(churn.getNumber("totalChurn"), 0);
    EXPECT_EQ(churn.getNumber("lastResolutionChanges"), 0);
    for (const char* uuid : {"participant-video-401-camera", "participant-video-402-camera"}) {
      const auto* source = findChurnSource(churn, uuid);
      ASSERT_NE(source, nullptr) << uuid;
      EXPECT_EQ(source->getNumber("generation"), 1) << uuid;
      EXPECT_EQ(source->getNumber("resolution"), 2) << uuid;
      EXPECT_EQ(source->getString("lastReason"), "initial") << uuid;
    }
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, ARetireIsACapEvictionOnlyWhenTheShellNamesItAShortfall) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);

    corevideo::modules::ZoomEngineEvent roster;
    roster.kind = corevideo::modules::ZoomEngineEventKind::Participants;
    for (const std::uint32_t id : {501u, 502u}) {
      corevideo::modules::ZoomEngineParticipant participant;
      participant.id = id;
      participant.displayName = "Guest " + std::to_string(id);
      participant.hasVideo = true;
      roster.participants.push_back(participant);
    }
    runtime.applyEngineEventForTest(roster);

    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("501", "participant-video", "multiview"),
                                subscriptionRequest("502", "participant-video", "multiview"),
                                subscriptionRequest("502", "participant-audio", "mix"),
                            }),
                            10.0);

    // 501 is pushed out by the budget (the shell names it); 502 is un-routed
    // by the operator — its video AND its audio go, and neither is the cap.
    const corevideo::rpc::Json payload = corevideo::rpc::Json::Object{
        {"startCapture", false},
        {"subscriptions", corevideo::rpc::Json::Array{}},
        {"videoSubscriptionShortfall",
         corevideo::rpc::Json::Array{
             corevideo::rpc::Json::Object{{"participantId", "501"}, {"purpose", "multiview"}},
         }},
    };
    (void)runtime.syncSpine(payload, 20.0);

    const auto churn = runtime.subscriptionChurnState();
    const auto* evicted = findChurnSource(churn, "participant-video-501-camera");
    ASSERT_NE(evicted, nullptr);
    EXPECT_EQ(evicted->getString("lastReason"), "cap-eviction");
    const auto* unroutedVideo = findChurnSource(churn, "participant-video-502-camera");
    ASSERT_NE(unroutedVideo, nullptr);
    EXPECT_EQ(unroutedVideo->getString("lastReason"), "unrouted");
    const auto* unroutedAudio = findChurnSource(churn, "participant-audio-502-mix");
    ASSERT_NE(unroutedAudio, nullptr);
    EXPECT_EQ(unroutedAudio->getString("lastReason"), "unrouted");
    EXPECT_EQ(churn.getNumber("lastCapEvictions"), 1);
    EXPECT_EQ(churn.getNumber("lastUnrouted"), 2);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// ---------------------------------------------------------------------------
// #478 fix round 1.
// ---------------------------------------------------------------------------

namespace {

double sentResolution(const std::string& line) {
  const auto parsed = corevideo::rpc::Json::parse(line);
  if (!parsed || !parsed->get("resolution")) return -1;
  return parsed->get("resolution")->asNumber();
}

corevideo::modules::ZoomEngineEvent rosterEvent(
    std::initializer_list<std::tuple<std::uint32_t, bool, bool>> people) {
  corevideo::modules::ZoomEngineEvent roster;
  roster.kind = corevideo::modules::ZoomEngineEventKind::Participants;
  for (const auto& [id, hasVideo, talking] : people) {
    corevideo::modules::ZoomEngineParticipant participant;
    participant.id = id;
    participant.displayName = "Guest " + std::to_string(id);
    participant.hasVideo = hasVideo;
    participant.isTalking = talking;
    roster.participants.push_back(participant);
  }
  return roster;
}

}  // namespace

TEST(ZoomEngineRuntime, AWallMemberCuedToPreviewDoesNotReSubscribe) {
  // 2026-09-13: the owner report "CoreVideo tiles participants are dropping as I
  // go through different people in preview." Root cause: a wall member was
  // program-tiles (720P) and a solo Preview cue made it a preview route (1080P);
  // resolution is part of the engine subscription key, so that 720P->1080P was a
  // real renderer teardown/rebuild of a source LIVE ON THE PROGRAM WALL — the
  // drop, and the "few hundred ms then color changes" placeholder flash.
  //
  // The fix pins Tiles at 1080P (the highest tier), live-soak-proven at 8
  // concurrent on the GPU pipeline. So a wall member has NO lower tier to fall
  // back to: program-tiles -> cued Preview -> taken to Program all stay 1080P and
  // send NOTHING. Only leaving the wall entirely (to a 720P tier like multiview)
  // is a real resolution change. This is the regression test for that report; it
  // is the inverse of the old "a cue raises" behavior it replaces.
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const char* purposes[] = {"program-tiles", "preview", "program", "multiview"};
    double elapsed = 10.0;
    for (const char* purpose : purposes) {
      (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                  subscriptionRequest("701", "participant-video", purpose)}),
                              elapsed);
      elapsed += 10.0;
    }
    // initial 1080P (program-tiles); preview, program AND multiview are all the
    // SAME tier since 2026-09-20 (owner: every source at the highest available), so
    // nothing after the first subscribe sends — not the cue, not the Take, and not
    // leaving the wall for the multiview either. Before 2026-09-20 that last step
    // was the one remaining flip (720P) and this test asserted it.
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto lines = fake->sentLines();
    ASSERT_EQ(lines.size(), 1u);  // the initial 1080P subscribe and nothing else
    EXPECT_EQ(sentResolution(lines[0]), 2);
    const auto churn = runtime.subscriptionChurnState();
    EXPECT_EQ(churn.getNumber("lastResolutionChanges"), 0);
    EXPECT_EQ(churn.getNumber("totalChurn"), 0);  // nothing moves for an in-show camera
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, TheFullResolutionCapDemotesTheRoutesPastItAndSaysSo) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    corevideo::rpc::Json::Array requests;
    const int routes = corevideo::modules::ZoomSubscriptionResolutionPolicy::kMaxConcurrentFullResolutionCameras + 1;
    for (int i = 0; i < routes; ++i) {
      requests.push_back(subscriptionRequest(std::to_string(800 + i).c_str(), "participant-video",
                                             i % 2 == 0 ? "program" : "preview"));
    }
    (void)runtime.syncSpine(spinePayload(std::move(requests)), 10.0);
    ASSERT_TRUE(fake->waitForSentLines(static_cast<std::size_t>(routes), std::chrono::milliseconds(5000)));
    const auto lines = fake->sentLines();
    for (int i = 0; i < routes - 1; ++i) {
      EXPECT_EQ(sentResolution(lines[static_cast<std::size_t>(i)]), 2) << i;
    }
    EXPECT_EQ(sentResolution(lines.back()), 1);
    const auto churn = runtime.subscriptionChurnState();
    EXPECT_EQ(churn.getNumber("fullResolutionDemoted"), 1);
    EXPECT_EQ(churn.getNumber("fullResolutionCap"),
              corevideo::modules::ZoomSubscriptionResolutionPolicy::kMaxConcurrentFullResolutionCameras);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, AResolutionReSubscribeKeepsTheSourcesLastFrameForTheCompositor) {
  using namespace corevideo::modules;
  // R4 "hide the re-subscribe": the core keeps the last decoded frame of a source
  // across a resolution change (only a RETIRE erases it), so the compositor keeps
  // drawing it until the rebuilt renderer delivers. Contrast
  // UnsubscribeRetiresHeldFrameAndFrameSyncQueue above.
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const std::string sourceUuid = "participant-video-42-camera";
    ZoomEngineRuntimeTestAccess::seedSubscribedVideoCaches(runtime, sourceUuid, 42);  // at 720P

    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("42", "participant-video", "program")}),
                            10.0);
    ASSERT_TRUE(fake->waitForSentLines(1, std::chrono::milliseconds(5000)));
    EXPECT_EQ(sentResolution(fake->sentLines().front()), 2);  // re-subscribed at 1080P
    EXPECT_TRUE(ZoomEngineRuntimeTestAccess::hasVideoCaches(runtime, sourceUuid, 42));
    EXPECT_EQ(ZoomEngineRuntimeTestAccess::decodedCount(runtime), 1u);
    const auto churn = runtime.subscriptionChurnState();
    const auto* source = findChurnSource(churn, sourceUuid);
    ASSERT_NE(source, nullptr);
    EXPECT_EQ(source->getString("lastReason"), "resolution-change");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, ANonSourceWhoTalksFirstIsReleasedAndNeverDirected) {
  // Review finding 1 (Critical) / R1: under "sources only" a non-source never has a
  // subscription, so the director's fresh-frame gate could never promote anyone past
  // the first talker it filled the vacancy with. The director now follows only the
  // sources the shell names.
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    // 901 (the unrouted host) talks first; 902 is on the wall.
    runtime.applyEngineEventForTest(rosterEvent({{901, true, true}, {902, true, false}}));
    ASSERT_EQ(runtime.directedSpeakerId(), "901");  // no filter yet: the old behaviour

    const corevideo::rpc::Json payload = corevideo::rpc::Json::Object{
        {"startCapture", false},
        {"subscriptions", corevideo::rpc::Json::Array{
            subscriptionRequest("902", "participant-video", "multiview")}},
        {"sourceParticipantIds", corevideo::rpc::Json::Array{corevideo::rpc::Json{"902"}}},
    };
    (void)runtime.syncSpine(payload, 10.0);
    EXPECT_EQ(runtime.directedSpeakerId(), "");  // released: 901 is not a source

    // 901 keeps talking: still never directed.
    runtime.applyEngineEventForTest(rosterEvent({{901, true, true}, {902, true, false}}));
    (void)runtime.syncSpine(payload, 20.0);
    EXPECT_NE(runtime.directedSpeakerId(), "901");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, ACameraTurningOffIsLedgeredAsVideoOffNotUnrouted) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    runtime.applyEngineEventForTest(rosterEvent({{601, true, false}}));
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("601", "participant-video", "multiview"),
                                subscriptionRequest("601", "participant-audio", "mix")}),
                            10.0);

    // The camera goes off: the shell drops the video (keeps the audio: still a source).
    runtime.applyEngineEventForTest(rosterEvent({{601, false, false}}));
    (void)runtime.syncSpine(spinePayload(corevideo::rpc::Json::Array{
                                subscriptionRequest("601", "participant-audio", "mix")}),
                            20.0);

    const auto churn = runtime.subscriptionChurnState();
    const auto* video = findChurnSource(churn, "participant-video-601-camera");
    ASSERT_NE(video, nullptr);
    EXPECT_EQ(video->getString("lastReason"), "video-off");
    EXPECT_EQ(churn.getNumber("lastVideoOff"), 1);
    EXPECT_EQ(churn.getNumber("lastUnrouted"), 0);
    const auto* audio = findChurnSource(churn, "participant-audio-601-mix");
    ASSERT_NE(audio, nullptr);
    EXPECT_TRUE(audio->get("subscribed")->asBool(false));
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, TheSpeakerEpochMovesOnLeaveAndEngineOff) {
  // #478 N2: a follow-speaker route forgets its held speaker when this moves, so a
  // reused Zoom user id in the next meeting is never bound from the last one.
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    corevideo::modules::ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    const auto start = runtime.speakerEpoch();
    (void)runtime.stopCapture();  // Engine off
    const auto afterEngineOff = runtime.speakerEpoch();
    EXPECT_NE(afterEngineOff, start);
    (void)runtime.leave();
    EXPECT_NE(runtime.speakerEpoch(), afterEngineOff);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}
namespace {
struct PlayoutTestFrame {
  int frameId = -1;
  std::chrono::steady_clock::time_point observedAt{};
};
auto playoutTime(int milliseconds) {
  return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds(milliseconds);
}
}

TEST(ZoomFramePlayout, FastRendererCannotDrainTheAudioMatchedReserve) {
  using corevideo::modules::takeDueZoomVideo;
  std::deque<PlayoutTestFrame> queue{{1, playoutTime(0)}, {2, playoutTime(33)}};
  PlayoutTestFrame current;
  EXPECT_EQ(takeDueZoomVideo(queue, playoutTime(59), current), 0u);
  EXPECT_EQ(current.frameId, -1);
  EXPECT_EQ(queue.size(), 2u);
  EXPECT_EQ(takeDueZoomVideo(queue, playoutTime(60), current), 0u);
  EXPECT_EQ(current.frameId, 1);
  takeDueZoomVideo(queue, playoutTime(76), current);
  takeDueZoomVideo(queue, playoutTime(90), current);
  EXPECT_EQ(current.frameId, 1);
  EXPECT_EQ(queue.size(), 1u);
  takeDueZoomVideo(queue, playoutTime(93), current);
  EXPECT_EQ(current.frameId, 2);
}

TEST(ZoomFramePlayout, MaintainsTimeReserveAcrossCameraRateAndFrameIdChanges) {
  std::deque<PlayoutTestFrame> queue;
  PlayoutTestFrame current;
  int nextArrival = 0;
  int lastShownAt = -1;
  int fresh = 0;
  for (int now = 0; now <= 1800; ++now) {
    if (now == nextArrival) {
      // A source changing resolution may restart its frame ID. Arrival time,
      // not that ID or the consumer's fetch count, controls playout.
      queue.push_back({now < 900 ? now : now - 900, playoutTime(now)});
      nextArrival += now < 900 ? 33 : 17;
    }
    if (now % 16 != 0) continue;
    EXPECT_EQ(corevideo::modules::takeDueZoomVideo(queue, playoutTime(now), current), 0u);
    if (current.frameId < 0) continue;
    const int arrival = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(current.observedAt.time_since_epoch()).count());
    EXPECT_GE(now - arrival, 60);
    EXPECT_LE(now - arrival, 93);
    if (arrival != lastShownAt) { ++fresh; lastShownAt = arrival; }
  }
  EXPECT_GE(fresh, 75);
}

TEST(ZoomFramePlayout, ClusteredNear60HzPublicationsSurviveRenderPhase) {
  std::deque<PlayoutTestFrame> queue;
  PlayoutTestFrame current;
  corevideo::modules::ZoomMacCameraPlayout camera;
  const auto tick = std::chrono::microseconds(16667);
  const auto jitter = std::chrono::milliseconds(9);
  const auto start = playoutTime(1);
  int published = 0;
  std::size_t lost = 0;
  int fresh = 0;
  for (int render = 0; render < 125; ++render) {
    const auto now = start + render * tick;
    while (published < 120) {
      const auto observedAt = start + published * tick +
          (published % 2 == 0 ? jitter : std::chrono::milliseconds(0));
      if (observedAt > now) break;
      camera.observe(observedAt);
      lost += corevideo::modules::pushZoomVideo(queue, PlayoutTestFrame{published + 1, observedAt});
      ++published;
    }
    const auto prior = current.frameId;
    lost += corevideo::modules::takeDueZoomVideo(queue, now, current, &camera);
    if (prior != current.frameId) {
      ++fresh;
      EXPECT_EQ(current.frameId, fresh);
      EXPECT_GE(now - current.observedAt, corevideo::modules::kZoomVideoReserve);
      EXPECT_LE(now - current.observedAt, std::chrono::milliseconds(85));
    }
  }
  EXPECT_EQ(lost, 0u);
  EXPECT_EQ(fresh, 120);
  EXPECT_EQ(static_cast<std::size_t>(published), fresh + lost + queue.size());
}

TEST(ZoomFramePlayout, RendererStallSkipsExpiredFramesWithoutAccumulatingLatency) {
  std::deque<PlayoutTestFrame> queue;
  for (int id = 0; id < 8; ++id) queue.push_back({id, playoutTime(id * 10)});
  PlayoutTestFrame current;
  EXPECT_EQ(corevideo::modules::takeDueZoomVideo(queue, playoutTime(120), current), 6u);
  EXPECT_EQ(current.frameId, 6);
  EXPECT_EQ(queue.size(), 1u);
  EXPECT_EQ(corevideo::modules::takeDueZoomVideo(queue, playoutTime(130), current), 0u);
  EXPECT_EQ(current.frameId, 7);
  EXPECT_TRUE(queue.empty());
  corevideo::modules::takeDueZoomVideo(queue, playoutTime(500), current);
  EXPECT_EQ(current.frameId, 7);
}

TEST(ZoomFramePlayout, MacCameraRenderGapCoalescesEvenWithinPhaseAllowance) {
  using corevideo::modules::pushZoomVideo;
  using corevideo::modules::takeDueZoomVideo;
  corevideo::modules::ZoomMacCameraPlayout camera;
  std::deque<PlayoutTestFrame> queue;
  PlayoutTestFrame current;
  const int observedAtMs[] = {19, 26, 52, 59, 85};
  for (int index = 0; index < 5; ++index) {
    camera.observe(playoutTime(observedAtMs[index]));
    pushZoomVideo(queue, PlayoutTestFrame{index, playoutTime(observedAtMs[index])});
    if (index == 2) takeDueZoomVideo(queue, playoutTime(58), current, &camera);
  }
  EXPECT_EQ(takeDueZoomVideo(queue, playoutTime(90), current, &camera), 1u);
  EXPECT_EQ(current.frameId, 1);
  EXPECT_EQ(queue.size(), 3u);
  EXPECT_EQ(takeDueZoomVideo(queue, playoutTime(107), current, &camera), 0u);
  EXPECT_EQ(current.frameId, 1);
  EXPECT_EQ(takeDueZoomVideo(queue, playoutTime(124), current, &camera), 0u);
  EXPECT_EQ(current.frameId, 2);
}

TEST(ZoomFramePlayout, HighRateProducerCannotEvictEveryFrameBeforeItBecomesDue) {
  std::deque<PlayoutTestFrame> queue;
  PlayoutTestFrame current;
  corevideo::modules::ZoomMacCameraPlayout camera;
  int shown = 0;
  int lastId = -1;
  size_t lost = 0;
  // 120 Hz diagnostic input and 60 Hz renderer: capacity must exceed the
  // 60 ms reserve plus the producer/consumer phase difference.
  for (int tick = 0; tick < 240; ++tick) {
    const auto now = std::chrono::steady_clock::time_point{} +
        std::chrono::microseconds(static_cast<long long>(tick) * 1000000 / 120);
    camera.observe(now);
    lost += corevideo::modules::pushZoomVideo(queue, PlayoutTestFrame{tick, now});
    EXPECT_LE(queue.size(), corevideo::modules::kZoomVideoQueueCapacity);
    if (tick % 2 != 0) continue;
    lost += corevideo::modules::takeDueZoomVideo(queue, now, current, &camera);
    if (current.frameId >= 0 && current.frameId != lastId) {
      ++shown;
      lastId = current.frameId;
      const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - current.observedAt).count();
      EXPECT_GE(age, 60);
      EXPECT_LE(age, 69);
    }
  }
  EXPECT_GE(shown, 115);
  EXPECT_EQ(static_cast<size_t>(shown) + lost + queue.size(), 240u);
}

TEST(ZoomFramePlayout, MacCameraModerateOverspeedCoalescesToNewest) {
  using corevideo::modules::pushZoomVideo;
  using corevideo::modules::takeDueZoomVideo;
  corevideo::modules::ZoomMacCameraPlayout camera;
  std::deque<PlayoutTestFrame> queue;
  PlayoutTestFrame current;
  const auto sourcePeriod = std::chrono::microseconds(14286); // about 70 Hz
  const auto renderPeriod = std::chrono::microseconds(16667);
  auto observedAt = playoutTime(1);
  int published = 0;
  int shown = 0;
  std::size_t skipped = 0;
  for (int render = 0; render < 120; ++render) {
    const auto now = playoutTime(1) + render * renderPeriod;
    while (observedAt <= now) {
      camera.observe(observedAt);
      skipped += pushZoomVideo(queue, PlayoutTestFrame{published++, observedAt});
      observedAt += sourcePeriod;
    }
    const auto prior = current.frameId;
    skipped += takeDueZoomVideo(queue, now, current, &camera);
    if (prior != current.frameId) {
      ++shown;
      EXPECT_GE(now - current.observedAt, corevideo::modules::kZoomVideoReserve);
      EXPECT_LT(now - current.observedAt, corevideo::modules::kZoomVideoReserve + sourcePeriod);
    }
  }
  EXPECT_GT(skipped, 0u);
  EXPECT_EQ(static_cast<std::size_t>(published), shown + skipped + queue.size());
}

TEST(ZoomEngineRuntime, DeadHelperReportsLossInsteadOfReturningSilently) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH","fake-engine");
  corevideo::modules::ZoomEngineRuntime runtime;
  auto fake=std::make_shared<FakeZoomEngineProcessClient>();
  runtime.installEngineProcessForTest(fake);
  runtime.applyEngineEventForTest(corevideo::modules::parseZoomEngineEvent(R"({"cmd":"joined"})").value());
  fake->setRunning(false);
  corevideo::modules::ZoomEngineRuntimeTestAccess::runReader(runtime);
  const auto snapshot=runtime.snapshot();
  EXPECT_EQ(snapshot.getString("meetingState"),"error");
  ASSERT_TRUE(snapshot.get("warnings") != nullptr);
  EXPECT_NE(snapshot.get("warnings")->asArray().back().asString().find("helper exited"),std::string::npos);
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}
TEST(ZoomEngineRuntime, LostPipeReportsDisconnectionWhileProcessStillRuns) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH","fake-engine");
  corevideo::modules::ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  runtime.applyEngineEventForTest(corevideo::modules::parseZoomEngineEvent(R"({"cmd":"joined"})").value());
  corevideo::modules::ZoomEngineRuntimeTestAccess::runReader(runtime);
  EXPECT_EQ(runtime.snapshot().getString("meetingState"),"error");
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}
TEST(ZoomEngineRuntime, NormalReaderStopDoesNotReportHelperFailure) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH","fake-engine");
  corevideo::modules::ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  runtime.applyEngineEventForTest(corevideo::modules::parseZoomEngineEvent(R"({"cmd":"joined"})").value());
  corevideo::modules::ZoomEngineRuntimeTestAccess::runReader(runtime,false);
  EXPECT_EQ(runtime.snapshot().getString("meetingState"),"in_meeting");
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// ---------------------------------------------------------------------------
// Comms (Zoom talkback, docs/reference/comms-talkback.md): the core relays the
// shell's comms-* verbs to the engine and the engine's comms_state back.
// ---------------------------------------------------------------------------

namespace {
corevideo::modules::ZoomEngineEvent commsStateEvent(const std::string& line) {
  auto event = corevideo::modules::parseZoomEngineEvent(line);
  return event ? *event : corevideo::modules::ZoomEngineEvent{};
}

std::vector<corevideo::rpc::Json> commsFacts(corevideo::modules::ZoomEngineRuntime& runtime) {
  std::vector<corevideo::rpc::Json> out;
  for (auto& event : runtime.drainFrameEvents())
    if (event.getString("type") == "zoom-comms-state") out.push_back(event);
  return out;
}
}  // namespace

TEST(ZoomEngineRuntime, CommsStateIsReKeyedAndPushedOnceUntilItChanges) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    EXPECT_TRUE(commsFacts(runtime).empty()) << "nothing until the engine reports";
    const auto event = commsStateEvent(
        R"({"cmd":"comms_state","available":true,"reason":null,"lamps":{"link":true,"meeting_mic":false,"channel":true,"tx":false},)"
        R"("channels":[{"slot":0,"label":"Ana","listeners":1,"ready":true,"keyed":false,"latched":false,"room":null,"reach_ok":1,"reach_dark":0}]})");
    ASSERT_EQ(event.kind, ZoomEngineEventKind::CommsState);
    runtime.applyEngineEventForTest(event);
    auto facts = commsFacts(runtime);
    ASSERT_EQ(facts.size(), 1u);
    const auto* comms = facts[0].get("comms");
    ASSERT_NE(comms, nullptr);
    EXPECT_TRUE(comms->get("cmd") == nullptr);
    EXPECT_EQ(comms->get("lamps")->get("meetingMic")->asBool(true), false);
    EXPECT_EQ(comms->get("channels")->asArray()[0].getNumber("reachOk"), 1.0);
    EXPECT_TRUE(commsFacts(runtime).empty()) << "latest-wins: not repeated within a second";
    EXPECT_TRUE(runtime.commsState().has_value());
    // The meeting/roster state machine never sees a comms report.
    EXPECT_EQ(runtime.snapshot().getString("meetingState"), "idle");
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

TEST(ZoomEngineRuntime, CommsVerbsAreGatedThenQueuedAsEngineLines) {
  using namespace corevideo::modules;
  using corevideo::rpc::Json;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  auto fake = std::make_shared<FakeZoomEngineProcessClient>();
  {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(fake);
    // Not in a meeting: a key ON is refused with operator text; a release never is.
    auto r = runtime.commsCommand("comms-key", Json::Object{{"slot", 0}, {"on", true}});
    EXPECT_FALSE(r.get("ok")->asBool(true));
    EXPECT_EQ(r.getString("error"), "Join a meeting first.");
    r = runtime.commsCommand("comms-key", Json::Object{{"slot", 0}, {"on", false}});
    EXPECT_TRUE(r.get("ok")->asBool(false));

    runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
    // In the meeting but no report yet: unavailable, so a key ON is refused.
    r = runtime.commsCommand("comms-key", Json::Object{{"slot", 0}, {"on", true}});
    EXPECT_FALSE(r.get("ok")->asBool(true));
    runtime.applyEngineEventForTest(commsStateEvent(R"({"cmd":"comms_state","available":true,"reason":null,"roster":[]})"));
    r = runtime.commsCommand("comms-key", Json::Object{{"all", true}, {"on", true}});
    EXPECT_TRUE(r.get("ok")->asBool(false)) << r.getString("error");
    r = runtime.commsCommand("comms-gain", Json::Object{{"db", -6}});
    EXPECT_TRUE(r.get("ok")->asBool(false));
    ASSERT_TRUE(fake->waitForSentLines(3, std::chrono::milliseconds(5000)));
    const auto lines = fake->sentLines();
    EXPECT_EQ(lines[0], R"({"cmd":"comms_key","on":false,"slot":0})");
    EXPECT_EQ(lines[1], R"({"cmd":"comms_key","on":true,"slot":"all"})");
    EXPECT_EQ(lines[2], R"({"cmd":"comms_gain","db":-6})");

    // Leave drops the report (a comms:null fact), so no stale key looks live.
    (void)commsFacts(runtime);
    (void)runtime.leave();
    const auto facts = commsFacts(runtime);
    ASSERT_EQ(facts.size(), 1u);
    EXPECT_TRUE(facts[0].get("comms")->isNull());
    EXPECT_FALSE(runtime.commsState().has_value());
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// ---------------------------------------------------------------------------
// C03: a Zoom screen share has its own decoded slot ("share:<pid>"), apart from
// the sharer's camera. Both engines stamp share frames with the SHARER's id.
// ---------------------------------------------------------------------------
#include "modules/ZoomPlayoutTiming.h"
#include "modules/ZoomShareFrameKey.h"

namespace {
std::shared_ptr<const std::vector<std::uint8_t>> shareTestFill(std::uint8_t value) {
  return std::make_shared<const std::vector<std::uint8_t>>(4 * 4 * 3 / 2, value);
}
const corevideo::modules::VideoFrame* shareTestFrameFor(const std::vector<corevideo::modules::VideoFrame>& frames,
                                                        const std::string& key) {
  for (const auto& frame : frames) {
    if (frame.participantId == key) return &frame;
  }
  return nullptr;
}
bool shareTestNoFrameFor(const std::vector<corevideo::modules::VideoFrame>& frames, const std::string& key) {
  return shareTestFrameFor(frames, key) == nullptr;
}
// The last zoom-source-format fact queued for `participantId` (null object when none).
corevideo::rpc::Json shareTestLastSourceFormatFor(corevideo::modules::ZoomEngineRuntime& runtime,
                                                  const std::string& participantId) {
  corevideo::rpc::Json found = corevideo::rpc::Json::Object{};
  for (const auto& event : runtime.drainFrameEvents()) {
    if (event.getString("type") != "zoom-source-format") continue;
    const auto* format = event.get("format");
    if (format && format->getString("participantId") == participantId) found = *format;
  }
  return found;
}
}  // namespace

TEST(ZoomShareFrameKey, AShareStreamIsKeyedApartFromTheCamera) {
  using namespace corevideo::modules;
  EXPECT_EQ(zoomDecodedFrameKey("participant-video-42-camera", "42"), "42");
  EXPECT_EQ(zoomDecodedFrameKey("screen-share-42-share", "42"), "share:42");
  EXPECT_FALSE(isZoomShareStream("participant-video-42-camera"));
  EXPECT_TRUE(isZoomShareStream("screen-share-42-share"));
  EXPECT_TRUE(isZoomShareFrameKey("share:42"));
  EXPECT_FALSE(isZoomShareFrameKey("42"));
  EXPECT_FALSE(isZoomShareFrameKey("share:"));
}

TEST(ZoomEngineRuntime, AShareAndACameraFromOneParticipantStayInSeparateSlots) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  ZoomEngineRuntimeTestAccess::disableFrameSync(runtime);
  const auto now = std::chrono::steady_clock::now();
  runtime.publishDecodedVideoFrameForTest("participant-video-42-camera", "42", 1, shareTestFill(0x40), 4, 4, now);
  runtime.publishDecodedVideoFrameForTest("screen-share-42-share", "42", 1, shareTestFill(0xC0), 4, 4, now);
  const auto frames = runtime.latestDecodedVideoFrames(0);
  ASSERT_EQ(frames.size(), 2u);
  ASSERT_NE(shareTestFrameFor(frames, "42"), nullptr);
  ASSERT_NE(shareTestFrameFor(frames, "share:42"), nullptr);
  EXPECT_EQ(shareTestFrameFor(frames, "42")->i420->front(), 0x40);
  EXPECT_EQ(shareTestFrameFor(frames, "share:42")->i420->front(), 0xC0);
}

namespace {
// Subscribes camera 42 and share 42, registers both streams with a beacon and
// publishes one frame each, then syncs with only `kept` still requested.
std::vector<corevideo::modules::VideoFrame> shareTestRetireAllBut(const char* keptKind) {
  using namespace corevideo::modules;
  std::vector<VideoFrame> frames;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  {
    ZoomEngineRuntime runtime;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    ZoomEngineRuntimeTestAccess::disableFrameSync(runtime);
    (void)runtime.syncSpine(spinePayload({subscriptionRequest("42", "participant-video", "program"),
                                          subscriptionRequest("42", "screen-share", "program")}), 10.0);
    ZoomEngineRuntimeTestAccess::frameBeacon(runtime, "participant-video-42-camera", 42);
    ZoomEngineRuntimeTestAccess::frameBeacon(runtime, "screen-share-42-share", 42);
    const auto now = std::chrono::steady_clock::now();
    runtime.publishDecodedVideoFrameForTest("participant-video-42-camera", "42", 1, shareTestFill(0x40), 4, 4, now);
    runtime.publishDecodedVideoFrameForTest("screen-share-42-share", "42", 1, shareTestFill(0xC0), 4, 4, now);
    EXPECT_EQ(runtime.latestDecodedVideoFrames(0).size(), 2u);
    (void)runtime.syncSpine(spinePayload({subscriptionRequest("42", keptKind, "program")}), 20.0);
    frames = runtime.latestDecodedVideoFrames(0);
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  return frames;
}
}  // namespace

TEST(ZoomEngineRuntime, RetiringAShareKeepsTheCameraSlot) {
  const auto frames = shareTestRetireAllBut("participant-video");
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames.front().participantId, "42");
  EXPECT_EQ(frames.front().i420->front(), 0x40);
}

TEST(ZoomEngineRuntime, RetiringACameraKeepsTheShareSlot) {
  const auto frames = shareTestRetireAllBut("screen-share");
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames.front().participantId, "share:42");
  EXPECT_EQ(frames.front().i420->front(), 0xC0);
}

TEST(ZoomEngineRuntime, ASharerChangeMovesTheShareSlotAndLeavesNoStaleOne) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
  ZoomEngineRuntimeTestAccess::disableFrameSync(runtime);
  const auto now = std::chrono::steady_clock::now();
  ZoomEngineRuntimeTestAccess::frameBeacon(runtime, "participant-video-42-camera", 42);
  runtime.publishDecodedVideoFrameForTest("participant-video-42-camera", "42", 1, shareTestFill(0x40), 4, 4, now);
  ZoomEngineRuntimeTestAccess::frameBeacon(runtime, "screen-share-42-share", 42);
  runtime.publishDecodedVideoFrameForTest("screen-share-42-share", "42", 1, shareTestFill(0xC0), 4, 4, now);
  ASSERT_NE(shareTestFrameFor(runtime.latestDecodedVideoFrames(0), "share:42"), nullptr);
  // Zoom hands the share to participant 43 under the same subscription uuid.
  ZoomEngineRuntimeTestAccess::frameBeacon(runtime, "screen-share-42-share", 43);
  runtime.publishDecodedVideoFrameForTest("screen-share-42-share", "43", 2, shareTestFill(0xC1), 4, 4, now);
  const auto frames = runtime.latestDecodedVideoFrames(0);
  EXPECT_TRUE(shareTestNoFrameFor(frames, "share:42"));
  ASSERT_NE(shareTestFrameFor(frames, "share:43"), nullptr);
  EXPECT_EQ(shareTestFrameFor(frames, "share:43")->i420->front(), 0xC1);
  // The old sharer's camera is untouched.
  ASSERT_NE(shareTestFrameFor(frames, "42"), nullptr);
  EXPECT_EQ(shareTestFrameFor(frames, "42")->i420->front(), 0x40);
}

TEST(ZoomEngineRuntime, AShareNeverOverwritesTheCamerasFormatFact) {
  using namespace corevideo::modules;
  ZoomEngineRuntime runtime;
  auto camera = std::make_shared<InMemoryVideoRegion>(1280, 720);
  auto share = std::make_shared<InMemoryVideoRegion>(1728, 1116);
  ZoomEngineRuntimeTestAccess::installVideoRegionFor(runtime, "participant-video-42-camera", 42,
                                                     InMemoryVideoRegion::holder(camera), 1280, 720);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  camera->setHeader(4, 1280, 720);
  ZoomEngineRuntimeTestAccess::forceFormatFactDue(runtime, "participant-video-42-camera");
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);

  ZoomEngineRuntimeTestAccess::installVideoRegionFor(runtime, "screen-share-42-share", 42,
                                                     InMemoryVideoRegion::holder(share), 1728, 1116);
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  share->setHeader(4, 1728, 1116);
  ZoomEngineRuntimeTestAccess::forceFormatFactDue(runtime, "screen-share-42-share");
  ZoomEngineRuntimeTestAccess::drainVideo(runtime);

  // Both pictures reached their own slots through the SHM path...
  const auto frames = runtime.latestDecodedVideoFrames(0);
  ASSERT_NE(shareTestFrameFor(frames, "42"), nullptr);
  ASSERT_NE(shareTestFrameFor(frames, "share:42"), nullptr);
  EXPECT_EQ(shareTestFrameFor(frames, "42")->width, 1280);
  EXPECT_EQ(shareTestFrameFor(frames, "share:42")->width, 1728);
  // ...and the camera's format fact still describes the camera.
  const auto format = shareTestLastSourceFormatFor(runtime, "42");
  EXPECT_EQ(format.getNumber("width"), 1280);
  EXPECT_EQ(format.getNumber("height"), 720);
}

// ── C03 review round 4: share frames and the roster arrive in ANY order ──────
// The engine counts every change of its one active sharer (share generation)
// and puts the count on each share Frame event and each roster. These tests
// drive the PRODUCTION paths: real event JSON through applyEvent, real shared-
// memory bytes through the three-phase ingest. "Live" is the consumer's rule
// (liveShareKeyFor): the roster's sharer's retained share frame.
namespace {
struct ShareOrderRig {
  static constexpr const char* kUuid = "screen-share-42-share";
  corevideo::modules::ZoomEngineRuntime runtime;
  std::shared_ptr<InMemoryVideoRegion> region =
      std::make_shared<InMemoryVideoRegion>();
  std::uint32_t sequence = 0;
  int rosterRevision = 0;
  std::uint32_t rosterSharer = 0;  // what the last roster the CORE saw says

  explicit ShareOrderRig(bool frameSync = false) {
    using namespace corevideo::modules;
    runtime.installEngineProcessForTest(std::make_shared<FakeZoomEngineProcessClient>());
    ZoomEngineRuntimeTestAccess::noBackgroundIngest(runtime);
    if (frameSync) ZoomEngineRuntimeTestAccess::enableFrameSync(runtime);
    else ZoomEngineRuntimeTestAccess::disableFrameSync(runtime);
    region->setHeader(0, 4, 4);  // nothing written yet
    roster(0, 0);                // 42 and 43 are in the meeting, nobody shares
  }
  void apply(const std::string& json) {
    const auto event = corevideo::modules::parseZoomEngineEvent(json);
    ASSERT_TRUE(event.has_value()) << json;
    runtime.applyEngineEventForTest(*event);
  }
  // The roster event: `sharer` (0 = nobody) at the engine's share generation.
  void roster(std::uint32_t sharer, std::uint64_t generation) {
    apply(R"({"cmd":"participants","meeting_generation":1,"roster_revision":)" + std::to_string(++rosterRevision) +
          R"(,"share_generation":)" + std::to_string(generation) + R"(,"participants":[)" +
          R"({"id":42,"name":"Jordan","has_video":true,"is_sharing_screen":)" + (sharer == 42 ? "true" : "false") + "}," +
          R"({"id":43,"name":"Dana","has_video":true,"is_sharing_screen":)" + (sharer == 43 ? "true" : "false") + "}]}");
    rosterSharer = sharer;
  }
  // The engine writes a share picture into shared memory (no event yet).
  void write(std::uint8_t fill) {
    std::fill(region->bytes.begin() + sizeof(ShmFrameHeader), region->bytes.end(), fill);
    sequence += 2;
    region->setHeader(sequence, 4, 4);
  }
  // The Frame event the engine sends AFTER that write.
  void frameEvent(std::uint32_t sharer, std::uint64_t generation) {
    apply(std::string(R"({"cmd":"frame","source_uuid":")") + kUuid + R"(","participant_id":)" + std::to_string(sharer) +
          R"(,"share_generation":)" + std::to_string(generation) + R"(,"w":4,"h":4})");
    corevideo::modules::ZoomEngineRuntimeTestAccess::attachVideoRegion(
        runtime, kUuid, InMemoryVideoRegion::holder(region));
  }
  // The core's ingest thread reads shared memory (whenever it happens to run).
  void ingest(const std::function<void()>& beforePublish = {}) {
    corevideo::modules::ZoomEngineRuntimeTestAccess::drainVideo(runtime, {}, beforePublish);
  }
  // A whole engine frame with the read landing after the event.
  void frame(std::uint32_t sharer, std::uint64_t generation, std::uint8_t fill) {
    write(fill);
    frameEvent(sharer, generation);
    ingest();
  }
  // The first luma byte of share:<pid>'s retained frame, -1 when none.
  int retained(std::uint32_t pid) {
    const auto frames = runtime.latestDecodedVideoFrames(0);
    const auto* found = shareTestFrameFor(frames, "share:" + std::to_string(pid));
    return found && found->i420 && !found->i420->empty() ? found->i420->front() : -1;
  }
  // What a screen-share layer would show as LIVE: the roster's sharer's frame.
  int live() { return rosterSharer == 0 ? -1 : retained(rosterSharer); }
};
}  // namespace

// Interleaving F1: first share, frame before roster (Mac order), static slide.
TEST(ZoomShareOrdering, AFirstSharesFrameThatBeatsTheRosterIsLive) {
  ShareOrderRig rig;
  rig.frame(42, 1, 0xC1);  // the single frame of a static slide
  EXPECT_EQ(rig.live(), -1) << "nobody is reported sharing yet";
  rig.roster(42, 1);
  EXPECT_EQ(rig.live(), 0xC1) << "the roster naming the sharer erased the frame that arrived first";
  rig.roster(42, 1);  // unrelated roster traffic, minutes of a still slide
  rig.ingest();
  EXPECT_EQ(rig.live(), 0xC1);
}

// Interleaving F2: first share, roster before frame (Windows order).
TEST(ZoomShareOrdering, AFirstShareIsLiveWhenTheRosterComesFirst) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  EXPECT_EQ(rig.live(), -1);
  rig.frame(42, 1, 0xC1);
  EXPECT_EQ(rig.live(), 0xC1);
}

// Interleaving S1: switch A->B with no stop, B's ONE frame before the roster.
TEST(ZoomShareOrdering, ASwitchedSharersSingleFrameThatBeatsTheRosterIsLive) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  rig.frame(42, 1, 0xA0);
  ASSERT_EQ(rig.live(), 0xA0);
  rig.frame(43, 2, 0xB0);  // B's static slide: this is the only frame there will be
  EXPECT_EQ(rig.live(), -1) << "the roster still names A and A's share is gone: nothing is live (Program holds)";
  EXPECT_EQ(rig.retained(42), -1) << "the old sharer's slot was left behind";
  rig.roster(43, 2);
  EXPECT_EQ(rig.live(), 0xB0) << "the roster naming B erased B's only frame";
  rig.roster(43, 2);
  rig.ingest();
  EXPECT_EQ(rig.live(), 0xB0);
}

// Interleaving S2: switch A->B, roster before B's frame.
TEST(ZoomShareOrdering, ASwitchIsLiveWhenTheRosterComesFirst) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  rig.frame(42, 1, 0xA0);
  rig.roster(43, 2);
  EXPECT_EQ(rig.live(), -1) << "B has no frame yet; A's is not B's";
  rig.frame(43, 2, 0xB0);
  EXPECT_EQ(rig.live(), 0xB0);
  EXPECT_EQ(rig.retained(42), -1);
}

// Interleaving S3: B shared before (an old share:43 frame is retained because
// the stream moved to A by roster only), then A->B again: B's OLD frame is
// never live, B's new one is, in both orders.
TEST(ZoomShareOrdering, ASwitchBackNeverShowsTheNewSharersOlderShare) {
  for (const bool frameFirst : {false, true}) {
    ShareOrderRig rig;
    rig.roster(43, 1);
    rig.frame(43, 1, 0xB0);   // B's first share
    rig.roster(42, 2);        // A takes over; A is a static slide whose frame is late
    ASSERT_EQ(rig.retained(43), 0xB0) << "precondition: B's old frame is still retained";
    if (frameFirst) {
      rig.frame(43, 3, 0xB1);
      rig.roster(43, 3);
    } else {
      rig.roster(43, 3);
      EXPECT_EQ(rig.live(), -1) << "B's previous share showed as B's new share (frameFirst=" << frameFirst << ")";
      rig.frame(43, 3, 0xB1);
    }
    EXPECT_EQ(rig.live(), 0xB1) << "frameFirst=" << frameFirst;
  }
}

// Interleavings R1-R3: the same sharer stops and shares again. Engine order is
// frames(g1) .. stop(g2) .. {frame(g3), roster(g3)}; the stop ROSTER may reach
// the core before or after the new frame. For each order, and for the shared-
// memory read landing before or after the new frame's event: the old picture
// is never live once the core has seen the stop, and the new one ends live.
TEST(ZoomShareOrdering, ARestartNeverShowsTheOldFrameAndTheNewFrameIsLiveInEveryOrder) {
  enum Step { StopRoster, NewFrame, StartRoster };
  const std::vector<std::vector<Step>> orders = {
      {StopRoster, NewFrame, StartRoster},   // R1: frame before the start roster (Mac)
      {StopRoster, StartRoster, NewFrame},   // R2: roster first (Windows)
      {NewFrame, StopRoster, StartRoster},   // R3: both rosters lag the new frame
  };
  for (std::size_t order = 0; order < orders.size(); ++order) {
    for (const bool earlyRead : {false, true}) {
      const std::string where = " [order R" + std::to_string(order + 1) + (earlyRead ? ", early read]" : "]");
      ShareOrderRig rig;
      rig.roster(42, 1);
      rig.frame(42, 1, 0xC0);  // the first share's picture
      ASSERT_EQ(rig.live(), 0xC0);
      bool stopSeen = false;
      for (const Step step : orders[order]) {
        if (step == StopRoster) { rig.roster(0, 2); stopSeen = true; }
        if (step == StartRoster) rig.roster(42, 3);
        if (step == NewFrame) {
          rig.write(0xC1);
          if (earlyRead) rig.ingest();  // read before the core knows it is a new share
          rig.frameEvent(42, 3);
          rig.ingest();
        }
        const int live = rig.live();
        if (stopSeen) EXPECT_NE(live, 0xC0) << "the previous share's frame is live after the stop" << where;
        EXPECT_TRUE(live == -1 || live == 0xC0 || live == 0xC1) << where;
      }
      EXPECT_EQ(rig.live(), 0xC1) << "the restarted share never went live" << where;
      rig.roster(42, 3);  // a static slide: nothing but roster traffic from here
      rig.ingest();
      EXPECT_EQ(rig.live(), 0xC1) << where;
    }
  }
}

// Interleaving L1: the share's last frame races the stop. Its event is ahead of
// the stop roster on the pipe, but the shared-memory read lands after it. The
// frame is retained (not live), and a restart never shows it.
TEST(ZoomShareOrdering, ALastFrameReadAfterTheStopIsRetainedButNeverLiveInTheNextShare) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  rig.frame(42, 1, 0xC0);
  rig.write(0xCF);          // the last picture before the stop
  rig.frameEvent(42, 1);
  rig.roster(0, 2);         // the stop reaches the core first
  rig.ingest();             // ...then the read
  EXPECT_EQ(rig.live(), -1);
  EXPECT_EQ(rig.retained(42), 0xCF) << "the share's true last picture was dropped";
  rig.roster(42, 3);        // the same person shares again
  EXPECT_EQ(rig.live(), -1) << "the previous share's last frame showed as the new share";
  rig.frame(42, 3, 0xC1);
  EXPECT_EQ(rig.live(), 0xC1);
}

// Interleaving L2: the old share's last picture is read only after the restart
// roster (no new frame event yet): it is not published into the new share.
TEST(ZoomShareOrdering, AnOldPictureReadAfterTheRestartRosterIsNotPublished) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  rig.frame(42, 1, 0xC0);
  rig.write(0xCF);
  rig.frameEvent(42, 1);
  rig.roster(0, 2);
  rig.roster(42, 3);
  rig.ingest();             // the late read of the old share's last picture
  EXPECT_EQ(rig.live(), -1) << "a picture of the previous share was published as the new share";
  rig.frame(42, 3, 0xC1);
  EXPECT_EQ(rig.live(), 0xC1);
}

// Interleaving L3: a copy of the old picture is IN FLIGHT (already read, not
// yet published) while the stop, the restart roster and the new frame's event
// all arrive. The in-flight copy is rejected; the new picture is re-read.
TEST(ZoomShareOrdering, AnInFlightCopyOfTheOldShareIsRejectedAcrossARestart) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  rig.frame(42, 1, 0xC0);
  rig.write(0xCF);          // old share, last picture: the ingest is copying it...
  rig.frameEvent(42, 1);
  rig.ingest([&] {
    rig.roster(0, 2);
    rig.write(0xC1);        // ...while the same person restarts with a new picture
    rig.frameEvent(42, 3);
    rig.roster(42, 3);
  });
  EXPECT_EQ(rig.live(), -1) << "the in-flight copy of the previous share went live";
  rig.ingest();
  EXPECT_EQ(rig.live(), 0xC1);
}

// The frame-sync queue (the product default): a first frame that beat the
// roster is still waiting in the queue when the roster arrives.
TEST(ZoomShareOrdering, AQueuedFrameThatBeatTheRosterSurvivesItAndAnOlderQueuedShareDoesNot) {
  ShareOrderRig rig(/*frameSync=*/true);
  rig.frame(42, 1, 0xC0);
  rig.roster(42, 1);
  std::this_thread::sleep_for(corevideo::modules::kZoomVideoReserve + std::chrono::milliseconds(15));
  EXPECT_EQ(rig.live(), 0xC0) << "the roster erased the queued frame that arrived first";
  // Restart, roster first: the served frame and anything queued from the old
  // share go; the new share's queued frame comes due.
  rig.roster(0, 2);
  rig.roster(42, 3);
  EXPECT_EQ(rig.live(), -1);
  rig.frame(42, 3, 0xC1);
  std::this_thread::sleep_for(corevideo::modules::kZoomVideoReserve + std::chrono::milliseconds(15));
  EXPECT_EQ(rig.live(), 0xC1);
}

// A roster that repeats the same share (speaker changes, joins) drops nothing,
// and the sharer's camera is never touched by share bookkeeping.
TEST(ZoomShareOrdering, RosterTrafficDuringOneShareDropsNothingAndTheCameraIsUntouched) {
  ShareOrderRig rig;
  const auto now = std::chrono::steady_clock::now();
  rig.runtime.publishDecodedVideoFrameForTest("participant-video-42-camera", "42", 1, shareTestFill(0x40), 4, 4, now);
  rig.roster(42, 1);
  rig.frame(42, 1, 0xC0);
  for (int i = 0; i < 5; ++i) rig.roster(42, 1);
  EXPECT_EQ(rig.live(), 0xC0);
  rig.roster(0, 2);
  EXPECT_EQ(rig.retained(42), 0xC0) << "a stop keeps the slot (the shell has not unsubscribed)";
  rig.roster(42, 3);
  EXPECT_EQ(rig.live(), -1);
  const auto frames = rig.runtime.latestDecodedVideoFrames(0);
  ASSERT_NE(shareTestFrameFor(frames, "42"), nullptr) << "the camera slot was dropped";
  EXPECT_EQ(shareTestFrameFor(frames, "42")->i420->front(), 0x40);
}

// Leaving the meeting clears every share slot and stream: a rejoin (engine
// generations restart or continue) starts from nothing.
TEST(ZoomShareOrdering, LeavingClearsTheShareSoARejoinStartsEmpty) {
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  {
    ShareOrderRig rig;
    rig.roster(42, 5);
    rig.frame(42, 5, 0xC0);
    ASSERT_EQ(rig.live(), 0xC0);
    (void)rig.runtime.leave();
    EXPECT_EQ(rig.retained(42), -1);
    rig.ingest();  // nothing is registered any more
    EXPECT_EQ(rig.retained(42), -1) << "a share frame outlived the meeting";
    // A late event from the meeting just left is ignored until the next join.
    rig.write(0xC1);
    rig.frameEvent(42, 5);
    rig.ingest();
    EXPECT_EQ(rig.retained(42), -1) << "a frame event after Leave revived the share";
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
}

// Audit (round 4): a meeting the ENGINE ended (not the operator's Leave) only
// resets the roster. The next meeting must not find the last meeting's slide
// in "share:<id>": Zoom reuses user ids and a fresh engine restarts its share
// generations, so nothing else would tell that picture from the new share.
TEST(ZoomShareOrdering, ANewMeetingNeverInheritsAShareLeftByAnEngineEndedMeeting) {
  using namespace corevideo::modules;
  setEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/missing/corevideo-zoom-engine.exe");
  setEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS", "0");
  {
    ShareOrderRig rig;
    rig.roster(42, 7);
    rig.frame(42, 7, 0xC0);
    ASSERT_EQ(rig.live(), 0xC0);
    rig.runtime.applyEngineEventForTest({ZoomEngineEventKind::Left});  // the host ended the meeting
    EXPECT_EQ(rig.retained(42), 0xC0) << "the slot is kept while the meeting is merely over (Program holds)";
    (void)rig.runtime.join(corevideo::rpc::Json::Object{{"meetingNumber", "987654321"}});
    EXPECT_EQ(rig.retained(42), -1) << "the next meeting inherited the last meeting's share picture";
    rig.ingest();
    EXPECT_EQ(rig.retained(42), -1) << "the last meeting's share stream was still registered";
  }
  unsetEnv("COREVIDEO_ZOOM_ENGINE_PATH");
  unsetEnv("COREVIDEO_ZOOM_JOIN_WAIT_MS");
}

// Review round 5: on the Mac a stop and a restart can be handled in ONE turn
// (the stop handler finds the sharer's next share already viewable), so the
// generation moves twice and a single roster goes out at G+2 with no stop
// roster before it. The old picture is not live from that roster on, and the
// new one is live in either order.
TEST(ZoomShareOrdering, ARestartWithNoStopRosterNeverShowsTheOldFrame) {
  for (const bool frameFirst : {false, true}) {
    for (const bool earlyRead : {false, true}) {
      const std::string where = std::string(frameFirst ? " [frame first" : " [roster first") +
                                (earlyRead ? ", early read]" : "]");
      ShareOrderRig rig;
      rig.roster(42, 1);
      rig.frame(42, 1, 0xC0);
      const auto newFrame = [&] {
        rig.write(0xC1);
        if (earlyRead) rig.ingest();
        rig.frameEvent(42, 3);
        rig.ingest();
      };
      if (frameFirst) {
        newFrame();
        EXPECT_EQ(rig.live(), 0xC1) << "the roster still names 42 (older generation): the newer picture shows" << where;
        rig.roster(42, 3);
      } else {
        rig.roster(42, 3);
        if (!earlyRead) EXPECT_EQ(rig.live(), -1) << "the previous share's frame is live at the restart roster" << where;
        newFrame();
      }
      EXPECT_EQ(rig.live(), 0xC1) << where;
      rig.roster(42, 3);
      rig.ingest();
      EXPECT_EQ(rig.live(), 0xC1) << where;
    }
  }
}

// Review round 5: an out-of-order OLDER Frame event never moves a stream's
// generation backwards (which would make the current share's next picture
// look stale and refuse it).
TEST(ZoomShareOrdering, AnOlderFrameEventNeverMovesTheGenerationBackwards) {
  ShareOrderRig rig;
  rig.roster(42, 3);
  rig.frame(42, 3, 0xC1);
  ASSERT_EQ(rig.live(), 0xC1);
  rig.frameEvent(42, 1);    // a straggler from an earlier share
  rig.write(0xC2);          // the current share's next picture
  rig.ingest();
  EXPECT_EQ(rig.live(), 0xC2) << "a late older event made the current share's picture look stale";
}

// Review round 5, listed item: on a switch A->B, B's first picture can be read
// before B's Frame event and is then attributed to A. This pins what happens
// to it in the engine's slots.
TEST(ZoomShareOrdering, ASwitchedPictureReadBeforeItsEventDoesNotStayUnderTheOldSharer) {
  ShareOrderRig rig;
  rig.roster(42, 1);
  rig.frame(42, 1, 0xA0);
  rig.write(0xB0);          // B's picture is in shared memory...
  rig.ingest();             // ...and is read while the stream still says A
  EXPECT_EQ(rig.retained(42), 0xB0) << "the early read is attributed to the previous sharer";
  rig.frameEvent(43, 2);    // B's event
  EXPECT_EQ(rig.retained(42), -1) << "B's picture stayed in A's slot after B's event";
  rig.ingest();
  rig.roster(43, 2);
  EXPECT_EQ(rig.live(), 0xB0);
}

// Review round 5: a NEW core with an OLD engine (no share_generation on the
// wire). The round-3 protection stays: when the roster reports a (re)start the
// person's retained share frame is dropped, so a same-sharer restart never
// shows the old slide. (A first frame that beats its roster is still lost
// with such an engine; only the generation fixes that.)
TEST(ZoomShareOrdering, AnEngineWithoutGenerationsStillNeverShowsTheOldFrameOnARestart) {
  ShareOrderRig rig;
  rig.roster(42, 0);
  rig.frame(42, 0, 0xC0);
  ASSERT_EQ(rig.live(), 0xC0);
  rig.roster(42, 0);        // roster traffic: no change, nothing dropped
  EXPECT_EQ(rig.live(), 0xC0);
  rig.roster(0, 0);         // stop: the slot stays until the shell unsubscribes
  EXPECT_EQ(rig.retained(42), 0xC0);
  rig.roster(42, 0);        // the same person shares again
  EXPECT_EQ(rig.live(), -1) << "an old engine's restart showed the previous share's slide";
  rig.frame(42, 0, 0xC1);
  EXPECT_EQ(rig.live(), 0xC1);
  // A switch with an old engine: the new sharer's older retained share goes too.
  rig.roster(43, 0);
  rig.frame(43, 0, 0xB0);
  EXPECT_EQ(rig.live(), 0xB0);
}
