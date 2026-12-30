#include "modules/AsyncOutputSender.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace {
using namespace corevideo::modules;

class DelayedRecoverySender final : public IOutputSender {
 public:
  OutputSenderSession session() const override {
    OutputSenderSession result;
    OutputSender failed, sibling;
    failed.destination = "rtmp"; failed.status = "failed";
    failed.lastResultCode = "codec-not-deliverable"; failed.lastError = "old refusal";
    sibling.destination = "srt"; sibling.status = "live"; sibling.framesSent = 20;
    result.senders = {failed, sibling};
    return result;
  }
  OutputSenderSession sync(const std::vector<std::string>&, const ProgramFrame*, double,
      const std::vector<OutputDestinationSettings>&, const std::vector<float>*, int, int) override {
    auto old = session();
    gate(1, releaseOld);
    return old;
  }
  OutputSenderSession recover(const std::string&, double, const std::string&) override {
    gate(2, releaseRecovery);
    auto result = session();
    result.senders[0].status = "starting";
    result.senders[0].lastResultCode = "recovered";
    result.senders[0].lastError.clear();
    return result;
  }
  OutputSenderSession fail(const std::string&, const std::string&, double) override { return session(); }
  const char* diagnosticStage() const override { return stage.load() == 1 ? "test-sync-gate" : "idle"; }
  bool waitFor(int value) {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(2), [&] { return stage >= value; });
  }
  void release(bool recovery) {
    std::lock_guard<std::mutex> lock(mutex);
    (recovery ? releaseRecovery : releaseOld) = true;
    changed.notify_all();
  }
 private:
  void gate(int value, bool& released) {
    std::unique_lock<std::mutex> lock(mutex);
    stage = value; changed.notify_all();
    changed.wait_for(lock, std::chrono::seconds(2), [&] { return released; });
  }
  std::mutex mutex;
  std::condition_variable changed;
  std::atomic<int> stage{0};
  bool releaseOld = false, releaseRecovery = false;
};

TEST(AsyncOutputSender, RecoveryRejectsLateOldFailureAndPreservesSibling) {
  auto inner = std::make_unique<DelayedRecoverySender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"rtmp", "srt"}, nullptr, 0);
  EXPECT_TRUE(raw->waitFor(1));
  const auto blocked = sender.session();
  ASSERT_TRUE(blocked.senders[0].asyncWorker.has_value());
  EXPECT_EQ(blocked.senders[0].asyncWorker->operation, "sync");
  EXPECT_EQ(blocked.senders[0].asyncWorker->stage, "test-sync-gate");
  EXPECT_GE(blocked.senders[0].asyncWorker->operationAgeMs, 0);
  const auto pending = sender.recover("rtmp", 1, "retry");
  ASSERT_TRUE(pending.senders[0].asyncWorker.has_value());
  EXPECT_GE(pending.senders[0].asyncWorker->queuedItems, 1);
  EXPECT_EQ(pending.senders[0].status, "starting");
  raw->release(false);
  EXPECT_TRUE(raw->waitFor(2));
  const auto afterOldCompletion = sender.session();
  for (const auto& record : afterOldCompletion.senders) {
    if (record.destination == "rtmp") {
      EXPECT_EQ(record.status, "starting");
      EXPECT_EQ(record.lastResultCode, "recovery-pending");
      EXPECT_TRUE(record.lastError.empty());
    } else if (record.destination == "srt") {
      EXPECT_EQ(record.status, "live");
      EXPECT_EQ(record.framesSent, 20);
    }
  }
  raw->release(true);
  EXPECT_TRUE(sender.drainForTest(std::chrono::seconds(2)));
  EXPECT_EQ(sender.session().senders[0].asyncWorker->operation, "idle");
}

class BlockingOutputSender final : public IOutputSender {
 public:
  std::atomic<int> activeSyncs{0};
  std::atomic<int> stopSyncs{0};
  std::atomic<int> interrupts{0};

  OutputSenderSession sync(
      const std::vector<std::string>& destinations,
      const ProgramFrame*,
      double,
      const std::vector<OutputDestinationSettings>&,
      const std::vector<float>*,
      int,
      int) override {
    const bool active = std::find(destinations.begin(), destinations.end(), "rtmp") != destinations.end();
    if (active) {
      ++activeSyncs;
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait(lock, [&] { return released_; });
      released_ = false;
    } else {
      ++stopSyncs;
    }
    OutputSenderSession result;
    result.status = active ? "live" : "idle";
    result.activeSenderCount = active ? 1 : 0;
    return result;
  }

  OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  OutputSenderSession recover(const std::string&, double, const std::string&) override { return {}; }
  OutputSenderSession session() const override { return {}; }

  void interrupt(const std::string& destination) override {
    if (destination != "rtmp") {
      return;
    }
    ++interrupts;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      released_ = true;
    }
    cv_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool released_ = false;
};

class AudioCapturingOutputSender final : public IOutputSender {
 public:
  std::atomic<int> calls{0};

  OutputSenderSession sync(
      const std::vector<std::string>&,
      const ProgramFrame* frame,
      double,
      const std::vector<OutputDestinationSettings>&,
      const std::vector<float>* audio,
      int,
      int) override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      lastFrame_ = frame ? frame->frameNumber : 0;
      lastAudio_ = audio ? *audio : std::vector<float>{};
      released_ = false;
    }
    ++calls;
    cv_.notify_all();
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return released_; });
    return {};
  }

  OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  OutputSenderSession recover(const std::string&, double, const std::string&) override { return {}; }
  OutputSenderSession session() const override { return {}; }

  void interrupt(const std::string& destination) override {
    // AsyncOutputSender also interrupts inactive SRT/NDI destinations during an
    // RTMP sync. Only the destination owned by this test sender should release
    // the deliberately blocked call.
    if (destination != "rtmp") {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      released_ = true;
    }
    cv_.notify_all();
  }

  bool waitForCalls(int expected) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::seconds(1), [&] { return calls.load() >= expected; });
  }

  std::vector<float> lastAudio() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastAudio_;
  }

  uint64_t lastFrame() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastFrame_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool released_ = false;
  std::vector<float> lastAudio_;
  uint64_t lastFrame_ = 0;
};
}  // namespace

TEST(AsyncOutputSender, BlockedNetworkWriteDoesNotBlockCallerAndStopInterruptsIt) {
  auto inner = std::make_unique<BlockingOutputSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  ProgramFrame frame;
  frame.frameNumber = 1;

  const auto start = std::chrono::steady_clock::now();
  sender.sync({"rtmp"}, &frame, 0.0);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start);
  EXPECT_LT(elapsed.count(), 100);

  for (int attempt = 0; attempt < 100 && raw->activeSyncs.load() == 0; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(raw->activeSyncs.load(), 1);

  // #1707: the Stop releases a worker stuck in ANOTHER call once it has been
  // stuck for the wedge bound (1 s), not instantly: an instant interrupt killed
  // every graceful Stop. The supervisor's session() poll repeats the check.
  sender.sync({}, &frame, 20.0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (raw->interrupts.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    (void)sender.session();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  EXPECT_GE(raw->interrupts.load(), 1);
  EXPECT_EQ(raw->stopSyncs.load(), 1);
}

TEST(AsyncOutputSender, DropsStalePendingSyncsToLatest) {
  auto inner = std::make_unique<BlockingOutputSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  ProgramFrame frame;
  sender.sync({"rtmp"}, &frame, 0.0);
  for (int attempt = 0; attempt < 100 && raw->activeSyncs.load() == 0; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (int i = 1; i <= 20; ++i) {
    frame.frameNumber = i;
    sender.sync({"rtmp"}, &frame, i * 20.0);
  }
  EXPECT_GT(sender.droppedSyncs(), 0u);
  sender.interrupt("rtmp");
}

TEST(AsyncOutputSender, CoalescingVideoPreservesAudioTimelineInOrder) {
  auto inner = std::make_unique<AudioCapturingOutputSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  ProgramFrame frame;
  frame.frameNumber = 1;
  const std::vector<float> first{1.0f, 1.5f};
  sender.sync({"rtmp"}, &frame, 0.0, {}, &first, 1, 48000);
  ASSERT_TRUE(raw->waitForCalls(1));

  for (int i = 2; i <= 5; ++i) {
    frame.frameNumber = static_cast<uint64_t>(i);
    const std::vector<float> block{static_cast<float>(i), static_cast<float>(i) + 0.5f};
    sender.sync({"rtmp"}, &frame, i * 20.0, {}, &block, 1, 48000);
  }

  sender.interrupt("rtmp");
  ASSERT_TRUE(raw->waitForCalls(2));
  EXPECT_EQ(raw->lastFrame(), 5u);
  EXPECT_EQ(raw->lastAudio(), (std::vector<float>{2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 4.5f, 5.0f, 5.5f}));
  sender.interrupt("rtmp");
}

TEST(AsyncOutputSender, BlockedDestinationRetainsOnlyCompleteRecentAacPackets) {
  auto inner = std::make_unique<AudioCapturingOutputSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"rtmp"}, nullptr, 0);
  ASSERT_TRUE(raw->waitForCalls(1));
  ProgramAacPacket packet;
  packet.adts = {0xff, 0xf1, 0x50, 0x80, 0, 0x1f, 0xfc};
  for (int i = 0; i < 300; ++i) {
    packet.sampleIndex = static_cast<int64_t>(i) * 1024;
    sender.submitEncodedAudio(packet);
  }
  EXPECT_GE(sender.droppedEncodedAudioPackets(), 65u);
  EXPECT_EQ(sender.droppedSyncs(), 0u);
  const auto session = sender.session();
  ASSERT_TRUE(session.senders.empty() || session.senders.front().asyncWorker.has_value());
  sender.interrupt("rtmp");
  EXPECT_TRUE(sender.drainForTest(std::chrono::seconds(2)));
}

namespace {
class InterruptRecordingSender final : public IOutputSender {
 public:
  // `blockActive`: a sync that selects a destination blocks until interrupted
  // (a wedged transport). `stopTakesMs`: a sync selecting nothing takes this long
  // (a graceful Stop's hold).
  bool blockActive = false;
  int stopTakesMs = 0;
  // `stopMeansDropped`: a Stop is any sync that drops a destination the last one
  // had (not only the empty list), as for one destination of several.
  bool stopMeansDropped = false;
  std::vector<std::string> last;
  OutputSenderSession sync(const std::vector<std::string>& destinations, const ProgramFrame*, double,
                           const std::vector<OutputDestinationSettings>&, const std::vector<float>*, int,
                           int) override {
    bool dropped = destinations.empty();
    if (stopMeansDropped) {
      dropped = false;
      for (const auto& previous : last)
        if (std::find(destinations.begin(), destinations.end(), previous) == destinations.end()) dropped = true;
      last = destinations;
    }
    if (dropped) {
      if (stopTakesMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(stopTakesMs));
      return {};
    }
    if (stopMeansDropped) return {};
    if (blockActive) {
      std::unique_lock<std::mutex> lock(mutex);
      released.wait(lock, [&] { return !interrupted.empty(); });
    }
    return {};
  }
  OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  OutputSenderSession recover(const std::string&, double, const std::string&) override { return {}; }
  OutputSenderSession session() const override { return {}; }
  void interrupt(const std::string& destination) override {
    {
      std::lock_guard<std::mutex> lock(mutex);
      interrupted.push_back(destination);
    }
    released.notify_all();
  }
  std::mutex mutex;
  std::condition_variable released;
  std::vector<std::string> interrupted;
};
}  // namespace

// #1707: the operator's Stop on an idle worker reaches the sender UNINTERRUPTED,
// so its graceful path (drain, the SRT hold) runs. Before, every Stop interrupted
// the destination first: FFmpeg was ended and the hold was skipped (holdMs=0).
TEST(AsyncOutputSender, AStopOnAnIdleWorkerIsNotInterrupted) {
  auto inner = std::make_unique<InterruptRecordingSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"srt"}, nullptr, 0.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  sender.sync({}, nullptr, 1.0);  // the operator's Stop
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  (void)sender.session();
  std::lock_guard<std::mutex> lock(raw->mutex);
  EXPECT_TRUE(raw->interrupted.empty())
      << "a Stop on an idle worker interrupted " << (raw->interrupted.empty() ? "" : raw->interrupted.front());
}

// #1724 review: two single-destination Stops in a row, srt then rtmp, with srt's
// graceful Stop holding the writer past the wedge bound. A writer running a Stop
// is not wedged: rtmp's Stop, queued behind it, must still run uninterrupted.
TEST(AsyncOutputSender, ASecondStopQueuedBehindALongStopIsNotInterrupted) {
  auto inner = std::make_unique<InterruptRecordingSender>();
  auto* raw = inner.get();
  raw->stopTakesMs = 1500;  // any sync that drops a destination takes this long
  raw->stopMeansDropped = true;
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"srt", "rtmp"}, nullptr, 0.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  sender.sync({"rtmp"}, nullptr, 1.0);  // Stop srt: holds the writer 1.5 s
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  for (int i = 0; i < 30; ++i) {  // then Stop rtmp, repeated by the ticks and polls
    sender.sync({}, nullptr, 2.0 + i);
    (void)sender.session();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(4)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  EXPECT_TRUE(raw->interrupted.empty()) << "a Stop queued behind a running Stop was interrupted: "
                                        << (raw->interrupted.empty() ? "" : raw->interrupted.front());
}

// #1707: a long graceful Stop (the SRT hold) is never interrupted by the syncs
// and session polls that arrive while it runs.
TEST(AsyncOutputSender, AStopRunningOnTheWorkerIsNotInterruptedByWhatFollows) {
  auto inner = std::make_unique<InterruptRecordingSender>();
  auto* raw = inner.get();
  raw->stopTakesMs = 1500;
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"srt"}, nullptr, 0.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  sender.sync({}, nullptr, 1.0);
  for (int i = 0; i < 30; ++i) {  // 1.5 s of further Stops and polls
    sender.sync({}, nullptr, 2.0 + i);
    (void)sender.session();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(3)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "srt"), raw->interrupted.end())
      << "the running Stop was interrupted";
}

// #708: Stop must release a blocked FFmpeg child for EVERY network destination it
// removes. HLS (an FFmpeg PUT muxer) was missing from the set, so a stopped HLS
// destination whose origin stalled was never interrupted.
// #1707: the release happens once the worker has been stuck for the wedge bound.
TEST(AsyncOutputSender, StopInterruptsEveryRemovedNetworkDestinationIncludingHls) {
  auto inner = std::make_unique<InterruptRecordingSender>();
  auto* raw = inner.get();
  raw->blockActive = true;
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"rtmp", "srt", "hls", "ndi"}, nullptr, 0.0);  // wedges the worker
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  sender.sync({}, nullptr, 1.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(2)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  for (const char* destination : {"rtmp", "srt", "hls", "ndi"}) {
    EXPECT_NE(std::find(raw->interrupted.begin(), raw->interrupted.end(), destination), raw->interrupted.end())
        << destination;
  }
}

TEST(AsyncOutputSender, StopNeverInterruptsADestinationStillRequested) {
  auto inner = std::make_unique<InterruptRecordingSender>();
  auto* raw = inner.get();
  raw->blockActive = true;
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"rtmp", "hls", "srt"}, nullptr, 0.0);  // wedges the worker
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  sender.sync({"hls", "srt"}, nullptr, 1.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(2)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "hls"), raw->interrupted.end());
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "srt"), raw->interrupted.end());
  EXPECT_NE(std::find(raw->interrupted.begin(), raw->interrupted.end(), "rtmp"), raw->interrupted.end());
}

namespace {
// Records every destination list a sender's writer saw, and every interrupt.
class DestinationRecordingSender final : public IOutputSender {
 public:
  OutputSenderSession sync(const std::vector<std::string>& destinations, const ProgramFrame*, double,
                           const std::vector<OutputDestinationSettings>&, const std::vector<float>*, int,
                           int) override {
    std::lock_guard<std::mutex> lock(mutex);
    syncs.push_back(destinations);
    return {};
  }
  OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  OutputSenderSession recover(const std::string& destination, double, const std::string&) override {
    std::lock_guard<std::mutex> lock(mutex);
    recovered.push_back(destination);
    return {};
  }
  OutputSenderSession session() const override { return {}; }
  void interrupt(const std::string& destination) override {
    std::lock_guard<std::mutex> lock(mutex);
    interrupted.push_back(destination);
  }
  std::mutex mutex;
  std::vector<std::vector<std::string>> syncs;
  std::vector<std::string> interrupted;
  std::vector<std::string> recovered;
};
}  // namespace

// NDI graphics key: turning the key on and off is a destination-list change
// that must never touch Program NDI. Program's writer must see "ndi" in every
// sync (it only tears its sender down when "ndi" is absent) and must never be
// interrupted or recovered; only the key's own destination is interrupted
// when it is removed.
TEST(AsyncOutputSender, TogglingTheGraphicsKeyNeverInterruptsProgramNdi) {
  auto inner = std::make_unique<DestinationRecordingSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  sender.sync({"ndi"}, nullptr, 0.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  sender.sync({"ndi", "ndi-graphics"}, nullptr, 1.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  sender.sync({"ndi"}, nullptr, 2.0);
  ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  std::lock_guard<std::mutex> lock(raw->mutex);
  ASSERT_FALSE(raw->syncs.empty());
  for (const auto& destinations : raw->syncs) {
    EXPECT_NE(std::find(destinations.begin(), destinations.end(), "ndi"), destinations.end());
  }
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "ndi"), raw->interrupted.end());
  // #1707: an idle worker's Stop interrupts nothing, the key's own destination
  // included; it stops through its sync.
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "ndi-graphics"), raw->interrupted.end());
  EXPECT_TRUE(raw->recovered.empty());
}

namespace {
// Models a per-destination writer: a destination "starts" when it enters the
// synced list from absence and "stops" when it leaves; every sync carrying a
// frame while it is listed counts as a frame for that destination.
class PerDestinationLifecycleSender final : public IOutputSender {
 public:
  OutputSenderSession sync(const std::vector<std::string>& destinations, const ProgramFrame* frame, double,
                           const std::vector<OutputDestinationSettings>&, const std::vector<float>*, int,
                           int) override {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& destination : destinations) {
      if (!active.count(destination)) ++starts[destination];
      if (frame != nullptr) ++frames[destination];
    }
    active.clear();
    active.insert(destinations.begin(), destinations.end());
    return {};
  }
  OutputSenderSession fail(const std::string&, const std::string&, double) override { return {}; }
  OutputSenderSession recover(const std::string&, double, const std::string&) override { return {}; }
  OutputSenderSession session() const override { return {}; }
  void interrupt(const std::string& destination) override {
    std::lock_guard<std::mutex> lock(mutex);
    interrupted.push_back(destination);
  }
  std::mutex mutex;
  std::vector<std::string> interrupted;
  std::set<std::string> active;
  std::map<std::string, int> starts;
  std::map<std::string, int> frames;
};
}  // namespace

// NDI is independent of Streaming: editing the stream destinations (removing
// and re-adding rtmp) must neither restart the ndi writer nor interrupt its
// frame flow.
TEST(AsyncOutputSender, RemovingTheStreamDestinationNeverInterruptsNdi) {
  auto inner = std::make_unique<PerDestinationLifecycleSender>();
  auto* raw = inner.get();
  AsyncOutputSender sender(std::move(inner));
  ProgramFrame frame;
  auto push = [&](const std::vector<std::string>& destinations, int number) {
    frame.frameNumber = number;
    sender.sync(destinations, &frame, number * 16.0);
    ASSERT_TRUE(sender.drainForTest(std::chrono::seconds(1)));
  };
  auto ndiFrames = [&] {
    std::lock_guard<std::mutex> lock(raw->mutex);
    return raw->frames["ndi"];
  };

  push({"rtmp", "ndi"}, 1);
  push({"rtmp", "ndi"}, 2);
  const int beforeRemoval = ndiFrames();
  push({"ndi"}, 3);
  push({"ndi"}, 4);
  const int afterRemoval = ndiFrames();
  EXPECT_GT(afterRemoval, beforeRemoval);
  push({"rtmp", "ndi"}, 5);
  push({"rtmp", "ndi"}, 6);
  EXPECT_GT(ndiFrames(), afterRemoval);

  std::lock_guard<std::mutex> lock(raw->mutex);
  EXPECT_EQ(raw->starts["ndi"], 1);
  EXPECT_EQ(raw->starts["rtmp"], 2);
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "ndi"), raw->interrupted.end());
  // #1707: removing rtmp from an idle writer stops it through its sync (the
  // graceful path), not by an interrupt; only a writer stuck 1 s in another call
  // is interrupted (AsyncOutputSender.StopInterruptsEveryRemovedNetworkDestinationIncludingHls).
  EXPECT_EQ(std::find(raw->interrupted.begin(), raw->interrupted.end(), "rtmp"), raw->interrupted.end());
}
