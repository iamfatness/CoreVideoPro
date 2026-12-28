#include "modules/EncoderCapacityProbe.h"
#include <gtest/gtest.h>
#include <atomic>
#include <future>
#include <thread>

using namespace corevideo::modules;

namespace {
bool waitForProbe(EncoderCapacityCache& cache) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (cache.probeInFlightForTesting() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return !cache.probeInFlightForTesting();
}
ProbedEncoderCapacity capacity(const EncoderProbeKey& key) {
  ProbedEncoderCapacity result;
  result.key = key; result.status = EncoderProbeStatus::Ready;
  result.probed = true; result.hardwareAvailable = true; result.hardwareSessionCeiling = 7;
  return result;
}
}

TEST(EncoderCapacityCache, ProbesWaitUntilEveryLiveEncoderReleasesItsLease) {
  auto& cache = EncoderCapacityCache::instance();
  cache.setRecordingActive(false);
  std::atomic<int> calls{0};
  cache.setProbeFunctionForTesting([&](const EncoderProbeKey& key) { ++calls; return capacity(key); });
  const EncoderProbeKey key{"h264", 1920, 1080, 60};
  cache.beginLiveEncoding(); cache.beginLiveEncoding();
  EXPECT_FALSE(cache.lookup(key).probed);
  cache.endLiveEncoding();
  cache.prewarm(key);
  EXPECT_EQ(calls.load(), 0);
  cache.endLiveEncoding();
  cache.prewarm(key);
  const bool finished = waitForProbe(cache);
  const auto result = cache.lookup(key);
  cache.setProbeFunctionForTesting({});
  EXPECT_TRUE(finished);
  EXPECT_EQ(calls.load(), 1);
  EXPECT_EQ(result.hardwareSessionCeiling, 7);
}

TEST(EncoderCapacityCache, DiscardsAProbeThatOverlappedRecordingOrStreamingEvenAfterStop) {
  auto& cache = EncoderCapacityCache::instance();
  for (bool streaming : {false, true}) {
    cache.setRecordingActive(false);
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    cache.setProbeFunctionForTesting([&](const EncoderProbeKey& key) {
      entered.set_value(); gate.wait(); return capacity(key);
    });
    const EncoderProbeKey key{"h264", 1920, 1080, 60};
    cache.prewarm(key);
    const auto started = entered.get_future().wait_for(std::chrono::seconds(2));
    if (streaming) { cache.beginLiveEncoding(); cache.endLiveEncoding(); }
    else { cache.setRecordingActive(true); cache.setRecordingActive(false); }
    release.set_value();
    const bool finished = waitForProbe(cache);
    // Keep lookup from scheduling another probe: inspect the rejected result.
    cache.setRecordingActive(true);
    const auto result = cache.lookup(key);
    cache.setRecordingActive(false);
    cache.setProbeFunctionForTesting({});
    EXPECT_EQ(started, std::future_status::ready);
    EXPECT_TRUE(finished);
    EXPECT_FALSE(result.probed);
    EXPECT_EQ(result.status, EncoderProbeStatus::Pending);
  }
}

// #1636: the recording hold is a token. A sink destroyed late releases only
// its own take's token, so it cannot re-enable probing while a NEW take records.
TEST(EncoderCapacityCache, ALateReleaseOfAnOldTakeNeverEndsANewTakesHold) {
  auto& cache = EncoderCapacityCache::instance();
  cache.setRecordingActive(false);
  ASSERT_FALSE(cache.recordingActive());
  const auto oldTake = cache.acquireRecordingToken();
  const auto newTake = cache.acquireRecordingToken();
  EXPECT_NE(oldTake, newTake);
  EXPECT_TRUE(cache.recordingActive());
  cache.releaseRecordingToken(oldTake);  // the old sink is destroyed while the new take records
  EXPECT_TRUE(cache.recordingActive()) << "the old take's release ended the new take's hold";
  EXPECT_FALSE(cache.probingAllowed());
  cache.releaseRecordingToken(oldTake);  // released twice: still nothing
  cache.releaseRecordingToken(0);        // a sink that never held one
  EXPECT_TRUE(cache.recordingActive());
  cache.releaseRecordingToken(newTake);
  EXPECT_FALSE(cache.recordingActive());
  EXPECT_TRUE(cache.probingAllowed());
}

// #1656: with back-to-back takes (here 100 ms apart) a preempted probe restarted
// at every stop and was preempted again at the next Record, so it never
// completed and placement never used measured capacity. It now re-runs only
// once probing has stayed allowed for the idle delay; Record still preempts it.
TEST(EncoderCapacityCache, APreemptedProbeReRunsOnlyAfterTheIdleDelay) {
  auto& cache = EncoderCapacityCache::instance();
  cache.setRecordingActive(false);
  std::atomic<int> calls{0};
  std::atomic<int64_t> secondCallAtNs{0};
  cache.setProbeFunctionForTesting([&](const EncoderProbeKey& key) {
    if (++calls == 2)
      secondCallAtNs = std::chrono::steady_clock::now().time_since_epoch().count();
    // Like the real probe: it stops at its next session once probing is disallowed.
    for (int i = 0; i < 30 && EncoderCapacityCache::instance().probingAllowed(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return capacity(key);
  });
  constexpr auto kDelay = std::chrono::milliseconds(400);
  cache.setIdleReprobeDelayForTesting(kDelay);
  struct Restore { ~Restore() {
    auto& c = EncoderCapacityCache::instance();
    c.setIdleReprobeDelayForTesting(EncoderCapacityCache::kIdleReprobeDelay);
    c.setRecordingActive(false);
    c.setProbeFunctionForTesting({});
  } } restore;
  const EncoderProbeKey key{"h264", 1920, 1080, 30};
  cache.prewarm(key);
  const auto started = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!cache.probeInFlightForTesting() && std::chrono::steady_clock::now() < started)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(cache.probeInFlightForTesting());
  auto take = cache.preemptProbe(key);               // Record: takes the recording hold
  EXPECT_EQ(take.outcome, EncoderCapacityCache::ArmWaitOutcome::Preempted);
  EXPECT_NE(take.recordingToken, 0u);
  for (int round = 0; round < 8; ++round) {
    cache.releaseRecordingToken(take.recordingToken);  // Stop
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cache.prewarm(key);                               // the next take's configure
    take = cache.preemptProbe(key);                   // Record
  }
  EXPECT_EQ(calls.load(), 1) << "no re-run between back-to-back takes";
  const auto stoppedAt = std::chrono::steady_clock::now();
  cache.releaseRecordingToken(take.recordingToken);  // the last Stop
  const auto settle = stoppedAt + std::chrono::seconds(3);
  while ((calls.load() < 2 || cache.probeInFlightForTesting()) && std::chrono::steady_clock::now() < settle)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  ASSERT_EQ(calls.load(), 2) << "the preempted probe re-ran once idle";
  const auto rerunAfter = std::chrono::nanoseconds(secondCallAtNs.load()) - stoppedAt.time_since_epoch();
  EXPECT_GE(rerunAfter, kDelay) << "it waited for the idle delay";
  EXPECT_TRUE(waitForProbe(cache));
  const auto result = cache.lookup(key);
  EXPECT_TRUE(result.probed) << "placement now has measured capacity";
  EXPECT_EQ(result.hardwareSessionCeiling, 7);
}

// Review of #1680: invalidate() (device loss, adapter change) also forgets a
// preempted workload, so it no longer blocks the next take's prewarm until the
// idle timer fires: prewarm probes again at once.
TEST(EncoderCapacityCache, InvalidateForgetsAPreemptedWorkload) {
  auto& cache = EncoderCapacityCache::instance();
  cache.setRecordingActive(false);
  std::atomic<int> calls{0};
  cache.setProbeFunctionForTesting([&](const EncoderProbeKey& key) {
    ++calls;
    for (int i = 0; i < 30 && EncoderCapacityCache::instance().probingAllowed(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return capacity(key);
  });
  cache.setIdleReprobeDelayForTesting(std::chrono::seconds(30));  // the idle timer must not be what re-runs it
  struct Restore { ~Restore() {
    auto& c = EncoderCapacityCache::instance();
    c.setIdleReprobeDelayForTesting(EncoderCapacityCache::kIdleReprobeDelay);
    c.setRecordingActive(false);
    c.setProbeFunctionForTesting({});
  } } restore;
  const EncoderProbeKey key{"h264", 1280, 720, 60};
  cache.prewarm(key);
  const auto started = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!cache.probeInFlightForTesting() && std::chrono::steady_clock::now() < started)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(cache.probeInFlightForTesting());
  const auto take = cache.preemptProbe(key);
  ASSERT_EQ(take.outcome, EncoderCapacityCache::ArmWaitOutcome::Preempted);
  EXPECT_TRUE(waitForProbe(cache));
  cache.invalidate();
  cache.releaseRecordingToken(take.recordingToken);
  cache.prewarm(key);  // the next take's configure
  const auto settle = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (calls.load() < 2 && std::chrono::steady_clock::now() < settle)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_EQ(calls.load(), 2) << "prewarm probed again at once: nothing stale blocked it";
  EXPECT_TRUE(waitForProbe(cache));
  EXPECT_TRUE(cache.lookup(key).probed);
}
