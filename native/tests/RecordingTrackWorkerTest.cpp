#include "modules/RecordingTrackWorker.h"
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>
#include "modules/RecordingQueuePolicy.h"
#include "modules/RecordingAudioContinuity.h"
#include "modules/RecordingPtsClock.h"

using corevideo::modules::RecordingTrackWorker;

TEST(RecordingTrackWorker, SlowTrackDoesNotBlockAnotherAndStopDrainsAcceptedAudioVideo) {
  std::promise<void> entered, release, fastWritten;
  auto gate = release.get_future().share();
  std::vector<int> applied;
  RecordingTrackWorker slow([] {}, [&] { applied.push_back(4); });
  RecordingTrackWorker fast([] {}, [] {});
  slow.post(RecordingTrackWorker::Kind::Video, [&] {
    entered.set_value(); gate.wait(); applied.push_back(1);
  });
  entered.get_future().wait();
  slow.post(RecordingTrackWorker::Kind::Audio, [&] { applied.push_back(2); });
  slow.post(RecordingTrackWorker::Kind::Video, [&] { applied.push_back(3); });
  fast.post(RecordingTrackWorker::Kind::Video, [&] { fastWritten.set_value(); });
  const auto progressed = fastWritten.get_future().wait_for(std::chrono::seconds(2));
  slow.close(); fast.close();
  const bool acceptedAfterStop = slow.post(RecordingTrackWorker::Kind::Audio, [] {});
  release.set_value(); slow.join(); fast.join();
  EXPECT_EQ(progressed, std::future_status::ready);
  EXPECT_FALSE(acceptedAfterStop);
  ASSERT_EQ(applied.size(), 4u);
  for (int i = 0; i < 4; ++i) EXPECT_EQ(applied[i], i + 1);
  EXPECT_EQ(slow.evidence().droppedVideo, 0u);
  EXPECT_EQ(slow.evidence().droppedAudio, 0u);
}

TEST(RecordingTrackWorker, OverflowIsBoundedAndCannotEraseAcceptedTailOrOtherMediaKind) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  int video = 0, audio = 0;
  RecordingTrackWorker worker([] {}, [] {}, 2, 2);
  worker.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); ++video; });
  entered.get_future().wait();
  const bool v1 = worker.post(RecordingTrackWorker::Kind::Video, [&] { ++video; });
  const bool v2 = worker.post(RecordingTrackWorker::Kind::Video, [&] { ++video; });
  const bool overflow = worker.post(RecordingTrackWorker::Kind::Video, [&] { video += 100; });
  const bool a1 = worker.post(RecordingTrackWorker::Kind::Audio, [&] { ++audio; });
  const bool a2 = worker.post(RecordingTrackWorker::Kind::Audio, [&] { ++audio; });
  worker.close(); release.set_value(); worker.join();
  EXPECT_TRUE(v1); EXPECT_TRUE(v2); EXPECT_TRUE(a1); EXPECT_TRUE(a2); EXPECT_FALSE(overflow);
  EXPECT_EQ(video, 3); EXPECT_EQ(audio, 2);
  EXPECT_EQ(worker.evidence().droppedVideo, 1u);
  EXPECT_EQ(worker.evidence().droppedAudio, 0u);
  EXPECT_EQ(worker.evidence().queuedVideo, 0u);
}

// #1658 review: drop logging is rate limited (first 5, then every 100th) and
// the file's exact total is logged once, while the counters stay exact.
TEST(RecordingTrackWorker, DropLogIsRateLimitedWithExactCountsAndOneTotalLine) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  RecordingTrackWorker worker([] {}, [] {}, 2, 2);
  worker.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait();
  for (int i = 0; i < 2; ++i) ASSERT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  constexpr int kDrops = 250;
  for (int i = 0; i < kDrops; ++i) EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  auto evidence = worker.evidence();
  EXPECT_EQ(evidence.droppedVideo, static_cast<uint64_t>(kDrops));
  EXPECT_EQ(evidence.dropLinesLogged, 5u + kDrops / 100) << "first 5, then the 100th and 200th";
  EXPECT_EQ(evidence.dropTotalLinesLogged, 0u) << "the total is logged when the file ends";
  worker.close(); release.set_value(); worker.join();
  evidence = worker.evidence();
  EXPECT_EQ(evidence.droppedVideo, static_cast<uint64_t>(kDrops));
  EXPECT_EQ(evidence.dropLinesLogged, 7u);
  EXPECT_EQ(evidence.dropTotalLinesLogged, 1u);
}

// #1658 review: an abandoned writer never reaches its exit on time, so the
// total is logged at abandonment, and a late exit does not print it again.
TEST(RecordingTrackWorker, AbandonedWriterLogsItsDropTotalOnce) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  auto worker = std::make_unique<RecordingTrackWorker>([] {}, [] {}, 2, 2);
  worker->post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait();
  for (int i = 0; i < 2; ++i) ASSERT_TRUE(worker->post(RecordingTrackWorker::Kind::Video, [] {}));
  for (int i = 0; i < 106; ++i) EXPECT_FALSE(worker->post(RecordingTrackWorker::Kind::Video, [] {}));
  worker->close();
  EXPECT_FALSE(worker->joinFor(std::chrono::milliseconds(50)));
  worker->abandon();
  auto evidence = worker->evidence();
  EXPECT_EQ(evidence.droppedVideo, 106u);
  EXPECT_EQ(evidence.dropLinesLogged, 6u) << "first 5 and the 100th";
  EXPECT_EQ(evidence.dropTotalLinesLogged, 1u) << "abandonment logs the total";
  release.set_value();
  for (int i = 0; i < 500 && !worker->exited(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  ASSERT_TRUE(worker->exited());
  EXPECT_EQ(worker->evidence().dropTotalLinesLogged, 1u) << "a late exit must not print it twice";
  worker.reset();
}

TEST(RecordingTrackWorker, WriteExceptionIsReportedAndFinalizationStillRuns) {
  bool finalized = false;
  RecordingTrackWorker worker([] {}, [&] { finalized = true; });
  worker.post(RecordingTrackWorker::Kind::Video, [] { throw std::runtime_error("disk failure"); });
  worker.close(); worker.join();
  EXPECT_TRUE(finalized);
  EXPECT_EQ(worker.evidence().error, "disk failure");
}

TEST(RecordingTrackWorker, FileFifoAbsorbsStallAndPreservesCapturePts) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  std::vector<int64_t> written;
  bool finalized = false;
  RecordingTrackWorker writer([] {}, [&] { finalized = true; }, 10, 96, 10, true, 8000, 10000);
  writer.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait();
  writer.finishStartup();
  for (int64_t pts = 100; pts < 110; ++pts)
    EXPECT_TRUE(writer.post(RecordingTrackWorker::Kind::Video, [&, pts] { written.push_back(pts); }, 100));
  EXPECT_TRUE(writer.post(RecordingTrackWorker::Kind::Audio, [] {}, 64, 8000));
  const auto queued = writer.evidence();
  writer.close(); release.set_value(); writer.join();
  EXPECT_EQ(queued.queueHighWater, 10u);
  EXPECT_EQ(queued.highWaterBytes, 1064u);
  EXPECT_EQ(queued.queuedAudioSamples, 8000u);
  EXPECT_EQ(writer.evidence().droppedVideo, 0u);
  EXPECT_EQ(writer.evidence().droppedAudio, 0u);
  EXPECT_TRUE(finalized);
  ASSERT_EQ(written.size(), 10u);
  for (int i = 0; i < 10; ++i) EXPECT_EQ(written[i], 100 + i);
}

// #1143: the late-frame fixture used to enqueue 11 pictures into a ten-picture
// FIFO. An in-flight audio write can keep every picture queued, so the late
// picture is deterministically evicted regardless of its timestamp.
TEST(RecordingTrackWorker, ElevenPictureBurstEvictsLatePictureFromTenPictureFifo) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  std::vector<int> written;
  RecordingTrackWorker writer([] {}, [] {}, 10, 96, 10, true);
  writer.post(RecordingTrackWorker::Kind::Audio, [&] { entered.set_value(); gate.wait(); });
  const auto ready = entered.get_future().wait_for(std::chrono::seconds(2));
  writer.finishStartup();
  for (int id = 5000; id <= 5010; ++id)
    writer.post(RecordingTrackWorker::Kind::Video, [&, id] { written.push_back(id); });
  const auto queued = writer.evidence();
  // Release before assertions: a failed assertion must not strand the worker.
  writer.close(); release.set_value(); writer.join();
  ASSERT_EQ(ready, std::future_status::ready);
  EXPECT_EQ(queued.acceptedVideo, 11u);
  EXPECT_EQ(queued.queuedVideo, 10u);
  EXPECT_EQ(queued.droppedVideo, 1u);
  EXPECT_EQ(queued.startupDroppedVideo, 0u);
  EXPECT_EQ(writer.evidence().completedVideo, 10u);
  ASSERT_EQ(written.size(), 10u);
  for (int i = 0; i < 10; ++i) EXPECT_EQ(written[i], 5001 + i);
}

TEST(RecordingTrackWorker, OverflowEvictsOnlyThisFilesOldestPictureAndAudioIsSampleBounded) {
  std::promise<void> entered, release, fastWritten;
  auto gate = release.get_future().share();
  std::vector<int> written;
  RecordingTrackWorker slow([] {}, [] {}, 2, 96, 2, true, 1600, 10000);
  RecordingTrackWorker fast([] {}, [] {}, 2, 96, 2, true, 1600, 10000);
  slow.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait(); slow.finishStartup();
  slow.post(RecordingTrackWorker::Kind::Video, [&] { written.push_back(1); });
  slow.post(RecordingTrackWorker::Kind::Audio, [&] { written.push_back(9); }, 64, 960);
  slow.post(RecordingTrackWorker::Kind::Video, [&] { written.push_back(2); });
  const bool replaced = slow.post(RecordingTrackWorker::Kind::Video, [&] { written.push_back(3); });
  const bool audioRefused = !slow.post(RecordingTrackWorker::Kind::Audio, [] {}, 64, 960);
  fast.post(RecordingTrackWorker::Kind::Video, [&] { fastWritten.set_value(); });
  const auto progressed = fastWritten.get_future().wait_for(std::chrono::seconds(2));
  slow.close(); fast.close(); release.set_value(); slow.join(); fast.join();
  EXPECT_TRUE(replaced); EXPECT_TRUE(audioRefused);
  EXPECT_EQ(progressed, std::future_status::ready);
  EXPECT_EQ(slow.evidence().droppedVideo, 1u);
  EXPECT_EQ(slow.evidence().startupDroppedVideo, 0u);
  EXPECT_EQ(slow.evidence().droppedAudio, 1u);
  EXPECT_EQ(fast.evidence().droppedVideo, 0u);
  ASSERT_EQ(written.size(), 3u);
  EXPECT_EQ(written[0], 9); EXPECT_EQ(written[1], 2); EXPECT_EQ(written[2], 3);
}

namespace {
// The retention budget follows physical memory (#1658); pin it per test.
struct PhysicalMemoryForTest {
  explicit PhysicalMemoryForTest(uint64_t gib) {
    corevideo::modules::RecordingQueuePolicy::physicalMemoryOverrideForTesting().store(gib << 30);
  }
  ~PhysicalMemoryForTest() { corevideo::modules::RecordingQueuePolicy::physicalMemoryOverrideForTesting().store(0); }
};
}  // namespace

TEST(RecordingTrackWorker, DepthProjectionRefusesMemoryExpansionWithoutChangingLiveBuffer) {
  using corevideo::modules::RecordingQueuePolicy;
  const PhysicalMemoryForTest fourGiB(4);  // the 512 MiB floor
  std::vector<std::string> sources;
  for (int i = 0; i < 8; ++i) sources.push_back("zoom:" + std::to_string(i));
  EXPECT_TRUE(RecordingQueuePolicy::accepts(10, 1920, 1080, true, sources));
  EXPECT_FALSE(RecordingQueuePolicy::accepts(30, 1920, 1080, true, sources));
  EXPECT_FALSE(RecordingQueuePolicy::accepts(3, 1920, 1080, true, std::vector<std::string>{}));
  EXPECT_FALSE(RecordingQueuePolicy::accepts(10, 8192, 8192, true, sources));
}

TEST(RecordingTrackWorker, BufferedFourKProgramFitsTheBudgetAsNv12NotAsBgra) {
  const PhysicalMemoryForTest fourGiB(4);  // the 512 MiB floor
  // #1521: a 4K Program recording counted as BGRA (~33 MB a frame) projects past 512 MiB at the
  // default depth 10 and was refused at start. Muxed from the Program-size NV12 tap it fits.
  using corevideo::modules::RecordingQueuePolicy;
  EXPECT_FALSE(RecordingQueuePolicy::accepts(10, 3840, 2160, false, std::vector<std::string>{}));
  EXPECT_TRUE(RecordingQueuePolicy::accepts(10, 3840, 2160, true, std::vector<std::string>{}));
  // Eight 1080p Zoom ISOs are priced at their own size, not the 4K Program's. The full
  // default queue (10) does not fit; the recording runs at the deepest queue that does.
  std::vector<corevideo::modules::RecordingQueueSource> isos;
  for (int i = 0; i < 8; ++i) isos.push_back({"zoom:" + std::to_string(i), 1920, 1080});
  EXPECT_FALSE(RecordingQueuePolicy::accepts(10, 3840, 2160, true, isos));
  EXPECT_EQ(RecordingQueuePolicy::fittingDepth(10, 3840, 2160, true, isos), 8);
  EXPECT_TRUE(RecordingQueuePolicy::accepts(8, 3840, 2160, true, isos));
  // Unknown ISO sizes keep the conservative Program-size price, and nothing fits.
  std::vector<std::string> unsized;
  for (int i = 0; i < 8; ++i) unsized.push_back("zoom:" + std::to_string(i));
  EXPECT_FALSE(RecordingQueuePolicy::accepts(4, 3840, 2160, true, unsized));
  std::vector<corevideo::modules::RecordingQueueSource> unsizedQueue;
  for (const auto& id : unsized) unsizedQueue.push_back({id, 0, 0});
  EXPECT_EQ(RecordingQueuePolicy::fittingDepth(10, 3840, 2160, true, unsizedQueue), 0);
}

// #1658: an ISO writer's Media Foundation write blocked for 503 ms under load
// while the 10-frame queue covered 333 ms, and the ISO dropped frames. Each ISO
// queue now holds a full second of video, paid for by a budget that grows with
// physical memory when ISOs are armed; a small machine gets the deepest queue
// its budget allows (never below the set depth), and no ISOs keep 512 MiB.
TEST(RecordingTrackWorker, IsoQueuesRideThroughASecondWithinAMemoryScaledBudget) {
  using corevideo::modules::RecordingQueuePolicy;
  std::vector<corevideo::modules::RecordingQueueSource> isos;
  for (int i = 0; i < 8; ++i) isos.push_back({"zoom:" + std::to_string(i), 1920, 1080});
  EXPECT_EQ(RecordingQueuePolicy::isoRideThroughDepth(30), 31);
  EXPECT_EQ(RecordingQueuePolicy::isoRideThroughDepth(60), 61);
  {
    const PhysicalMemoryForTest thirtyTwoGiB(32);
    EXPECT_EQ(RecordingQueuePolicy::isoBudgetBytes(8), 2048ull << 20);
    EXPECT_EQ(RecordingQueuePolicy::isoBudgetBytes(0), 512ull << 20) << "no ISOs: the budget is unchanged";
    EXPECT_EQ(RecordingQueuePolicy::isoQueueDepth(10, 1920, 1080, true, isos, 30), 31);
    EXPECT_EQ(RecordingQueuePolicy::isoQueueDepth(10, 1920, 1080, true, isos, 60), 61);
  }
  {
    const PhysicalMemoryForTest eightGiB(8);
    EXPECT_EQ(RecordingQueuePolicy::isoBudgetBytes(8), 1024ull << 20);
    EXPECT_EQ(RecordingQueuePolicy::isoQueueDepth(10, 1920, 1080, true, isos, 30), 31);
  }
  {
    const PhysicalMemoryForTest fourGiB(4);
    EXPECT_EQ(RecordingQueuePolicy::isoBudgetBytes(8), 512ull << 20);
    const int depth = RecordingQueuePolicy::isoQueueDepth(10, 1920, 1080, true, isos, 30);
    EXPECT_GE(depth, 10) << "never below the set depth";
    EXPECT_LT(depth, 31) << "the 512 MiB floor cannot pay for a full second at eight 1080p ISOs";
    EXPECT_LE(RecordingQueuePolicy::projectedBytes(10, depth, 1920, 1080, true, isos), 512ull << 20);
    EXPECT_GT(RecordingQueuePolicy::projectedBytes(10, depth + 1, 1920, 1080, true, isos), 512ull << 20);
  }
}

TEST(RecordingTrackWorker, ExplicitAudioLossFillsSamplesWithoutFollowingCallbackJitter) {
  corevideo::modules::RecordingAudioContinuity continuity;
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(10'000'000);
  EXPECT_EQ(continuity.gapBefore(0, 960), 0u);
  EXPECT_EQ(clock.audioPts(10'000'000, 960, 48000), 0);
  EXPECT_EQ(continuity.gapBefore(1920, 960), 960u);
  EXPECT_EQ(clock.audioPts(10'270'000, 960, 48000), 200'000); // lost packet's silence
  EXPECT_EQ(clock.audioPts(10'270'000, 960, 48000), 400'000); // real packet stays at 40ms
  EXPECT_EQ(continuity.gapBefore(2880, 960), 0u);
  EXPECT_EQ(clock.audioPts(10'830'000, 960, 48000), 600'000); // callback jitter does not move it
}

TEST(RecordingTrackWorker, StartupBurstDrainsBeforeTheSteadyLimitTakesOver) {
  std::promise<void> releaseStartup, startupEntered, startupDrained;
  auto startupGate = releaseStartup.get_future().share();
  RecordingTrackWorker worker([&] { startupEntered.set_value(); startupGate.wait(); }, [] {}, 2, 2, 4);
  startupEntered.get_future().wait();
  int count = 0;
  for (int i=0;i<4;++i) {
    EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [&, i] {
      ++count;
      if(i==0) worker.finishStartup();
      if(i==3) startupDrained.set_value();
    }));
  }
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  releaseStartup.set_value();
  const auto drained = startupDrained.get_future().wait_for(std::chrono::seconds(2));
  std::promise<void> steadyEntered, releaseSteady;
  auto steadyGate = releaseSteady.get_future().share();
  worker.post(RecordingTrackWorker::Kind::Video, [&] { steadyEntered.set_value(); steadyGate.wait(); });
  const auto entered = steadyEntered.get_future().wait_for(std::chrono::seconds(2));
  const bool one = worker.post(RecordingTrackWorker::Kind::Video, [&] { ++count; });
  const bool two = worker.post(RecordingTrackWorker::Kind::Video, [&] { ++count; });
  const bool overflow = worker.post(RecordingTrackWorker::Kind::Video, [] {});
  worker.close(); releaseSteady.set_value(); worker.join();
  EXPECT_EQ(drained, std::future_status::ready);
  EXPECT_EQ(entered, std::future_status::ready);
  EXPECT_TRUE(one); EXPECT_TRUE(two); EXPECT_FALSE(overflow);
  EXPECT_EQ(count, 6);
  EXPECT_EQ(worker.evidence().droppedVideo, 2u);
}

TEST(RecordingTrackWorker, StartupAudioAllowanceDrainsWithoutShrinkingAcceptedPackets) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  RecordingTrackWorker worker([&] { entered.set_value(); gate.wait(); }, [] {},
      10, 96, 96, true, 1920, 1000000, 9600);
  entered.get_future().wait();
  for (int i=0;i<10;++i)
    EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 7680, 960));
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 7680, 960));
  worker.finishStartup();
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 7680, 960));
  worker.close(); release.set_value(); worker.join();
  const auto e = worker.evidence();
  EXPECT_EQ(e.acceptedAudio, 10u);
  EXPECT_EQ(e.completedAudio, 10u);
  EXPECT_EQ(e.startupDroppedAudio, 1u);
  EXPECT_EQ(e.droppedAudio, 2u);
}

TEST(RecordingTrackWorker, FirstVideoCommitDoesNotAbruptlyShrinkStartupAudioBacklog) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  RecordingTrackWorker worker([&] { entered.set_value(); gate.wait(); }, [] {},
      10, 96, 96, true, 1920, 1000000, 9600);
  entered.get_future().wait();
  for (int i=0;i<8;++i)
    EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 7680, 960));
  worker.finishStartup();
  // The first committed video does not make accepted startup audio disappear
  // or reject the next packet while that larger, bounded backlog drains.
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 7680, 960));
  worker.close(); release.set_value(); worker.join();
  EXPECT_EQ(worker.evidence().completedAudio, 9u);
  EXPECT_EQ(worker.evidence().droppedAudio, 0u);
}

// #1030: a writer that exits normally is joined inside the bound and has run
// its finalize. The bounded join changes nothing for a healthy file.
TEST(RecordingTrackWorker, BoundedJoinOfAHealthyWriterFinalizesAndJoins) {
  std::atomic<bool> finalized{false};
  int written = 0;
  RecordingTrackWorker worker([] {}, [&] { finalized = true; });
  worker.post(RecordingTrackWorker::Kind::Audio, [&] { ++written; });
  worker.close();
  EXPECT_TRUE(worker.joinFor(std::chrono::seconds(5)));
  EXPECT_TRUE(finalized.load());
  EXPECT_TRUE(worker.exited());
  EXPECT_FALSE(worker.abandoned());
  EXPECT_EQ(written, 1);
}

// #1030: the live wedge. One writer is blocked inside a write that never
// returns on its own (Media Foundation's ThrottleStream). The owner's bounded
// join must give up in time, abandon the worker without blocking, and discard
// its queued work (which may reference the owner). If the write ever returns,
// the finalize still runs (a late finalize) and the thread exits; queued work
// discarded at abandonment never runs.
TEST(RecordingTrackWorker, BoundedJoinAbandonsABlockedWriterWithoutBlockingTheOwner) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  std::atomic<bool> finalized{false};
  std::atomic<int> lateItems{0};
  auto worker = std::make_unique<RecordingTrackWorker>([] {}, [&] { finalized = true; });
  worker->post(RecordingTrackWorker::Kind::Audio, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait();
  for (int i = 0; i < 3; ++i) worker->post(RecordingTrackWorker::Kind::Audio, [&] { ++lateItems; });
  worker->close();

  const auto begin = std::chrono::steady_clock::now();
  EXPECT_FALSE(worker->joinFor(std::chrono::milliseconds(100)));
  worker->abandon();
  const auto ownerWaitMs = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - begin).count();
  EXPECT_LT(ownerWaitMs, 2000) << "the owner must not wait on a blocked writer";
  const auto evidence = worker->evidence();
  EXPECT_TRUE(evidence.abandoned);
  EXPECT_EQ(evidence.abandonedItems, 3u);
  EXPECT_EQ(evidence.queuedAudio, 0u);
  EXPECT_TRUE(worker->abandoned());
  EXPECT_FALSE(worker->exited());
  EXPECT_FALSE(finalized.load());

  // The blocked write returns long after the owner moved on.
  release.set_value();
  for (int i = 0; i < 500 && !worker->exited(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  ASSERT_TRUE(worker->exited());
  EXPECT_TRUE(finalized.load()) << "a write that returns late still finalizes its file";
  EXPECT_EQ(lateItems.load(), 0) << "work discarded at abandonment must never run";
  EXPECT_FALSE(worker->post(RecordingTrackWorker::Kind::Audio, [] {}));
  worker.reset();  // safe only once exited(): the lifetime contract
}

// #1030: a worker that is still finalizing when the bound expires is abandoned
// too; the finalize already in progress completes on its own thread.
TEST(RecordingTrackWorker, BoundedJoinAbandonsAWriterStuckInFinalize) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  std::atomic<bool> finalizeReturned{false};
  auto worker = std::make_unique<RecordingTrackWorker>([] {}, [&] {
    entered.set_value(); gate.wait(); finalizeReturned = true;
  });
  worker->close();
  entered.get_future().wait();
  EXPECT_FALSE(worker->joinFor(std::chrono::milliseconds(50)));
  worker->abandon();
  EXPECT_EQ(worker->evidence().abandonedItems, 0u);
  release.set_value();
  for (int i = 0; i < 500 && !worker->exited(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  ASSERT_TRUE(worker->exited());
  EXPECT_TRUE(finalizeReturned.load());
  worker.reset();
}

// #1636: an ISO keeps its startup-sized queue until its encoder has delivered
// a picture, but drop CLASSIFICATION ends at the second picture as before. A
// drop in the extended window is steady-state loss (the release gate fails
// it), never "startup" loss the gate excludes.
TEST(RecordingTrackWorker, ExtendedStartupCapacityNeverReclassifiesLossAsStartup) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  // Steady capacity 2 pictures, startup capacity 4.
  RecordingTrackWorker worker([&] { entered.set_value(); gate.wait(); }, [] {}, 2, 2, 4);
  entered.get_future().wait();
  worker.finishStartupClassification();  // the second picture was written
  // Capacity is still the startup size: four pictures fit.
  for (int i = 0; i < 4; ++i) EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << i;
  // The fifth is dropped, and that drop is NOT a startup drop.
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  auto e = worker.evidence();
  EXPECT_EQ(e.droppedVideo, 1u);
  EXPECT_EQ(e.startupDroppedVideo, 0u) << "a drop after classification ended was counted as startup loss";
  // Releasing the capacity returns the queue to its steady size once it drains.
  worker.releaseStartupCapacity();
  release.set_value();
  for (int i = 0; i < 200 && worker.evidence().queuedVideo > 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  std::promise<void> blockedEntered, unblock;
  auto unblockGate = unblock.get_future().share();
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [&] { blockedEntered.set_value(); unblockGate.wait(); }));
  blockedEntered.get_future().wait();
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << "steady capacity is 2 after release";
  worker.close(); unblock.set_value(); worker.join();
  EXPECT_EQ(worker.evidence().startupDroppedVideo, 0u);
}

// Review of #1657: the startup gate's two inputs arrive on different threads: the
// file's first write (worker thread, finishStartup) and the upstream backlog
// draining (dispatch thread, setUpstreamBacklog(false)). With two atomics and
// release/acquire, a store-load reorder let both sides miss each other, so the
// worker stayed on its startup budget for the whole take and later real loss was
// counted as STARTUP loss. Both inputs now decide under the worker's mutex. Race
// the two real calls from two threads, many times, released together.
TEST(RecordingTrackWorker, StartupEndsWhicheverOfFirstWriteAndBacklogDrainComesLast) {
  for (int round = 0; round < 400; ++round) {
    RecordingTrackWorker worker([] {}, [] {}, 10, 96, 96);
    worker.setUpstreamBacklog(true);
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::thread written([&] { ++ready; while (!go.load()) {} worker.finishStartup(); });
    std::thread drained([&] { ++ready; while (!go.load()) {} worker.setUpstreamBacklog(false); });
    while (ready.load() < 2) {}
    go = true;
    written.join(); drained.join();
    ASSERT_TRUE(worker.startupFinished()) << "round " << round << ": the transition was lost";
    worker.close(); worker.join();
  }
  // And each input alone is not enough.
  RecordingTrackWorker onlyWritten([] {}, [] {}, 10, 96, 96);
  onlyWritten.setUpstreamBacklog(true);
  onlyWritten.finishStartup();
  EXPECT_FALSE(onlyWritten.startupFinished()) << "the upstream backlog is still draining";
  onlyWritten.setUpstreamBacklog(false);
  EXPECT_TRUE(onlyWritten.startupFinished());
  RecordingTrackWorker onlyDrained([] {}, [] {}, 10, 96, 96);
  onlyDrained.setUpstreamBacklog(true);
  onlyDrained.setUpstreamBacklog(false);
  EXPECT_FALSE(onlyDrained.startupFinished()) << "no frame written yet";
  onlyDrained.finishStartup();
  EXPECT_TRUE(onlyDrained.startupFinished());
}

// #1656: the video keeps a steady queue full to its BYTE limit by replacing its
// oldest picture. An audio packet must still be taken: it is bounded by its own
// sample budget, never refused for the pictures' bytes (or the startup pool).
TEST(RecordingTrackWorker, AudioIsNeverRefusedForThePicturesByteBudget) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  // 2 pictures of 1000 bytes fill the 2000-byte budget; audio has 9600 samples.
  RecordingTrackWorker worker([] {}, [] {}, 4, 1024, 4, true, 9600, 2000, 9600);
  worker.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); }, 1000);
  entered.get_future().wait(); worker.finishStartup();
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}, 1000));
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}, 1000));  // the byte budget is now full
  int audio = 0;
  for (int i = 0; i < 10; ++i)
    EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Audio, [&] { ++audio; }, 7680, 960)) << "packet " << i;
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 7680, 960)) << "its own sample budget still binds";
  worker.close(); release.set_value(); worker.join();
  const auto e = worker.evidence();
  EXPECT_EQ(audio, 10);
  EXPECT_EQ(e.droppedAudio, 1u);
  EXPECT_STREQ(e.lastOverflowReason, "audio-capacity");
}

// #1656 live: with eight ISOs a writer stalls ~0.5 s once steady. Its steady
// audio limit was its picture limit (depth/fps, 167-333 ms), and audio arrives
// ahead of the matching picture, so 0-4 packets a take were refused while no
// picture was. The steady audio limit is now at least the reserved 1.92 s.
TEST(RecordingTrackWorker, AHalfSecondSteadyStallLosesNoAudio) {
  using corevideo::modules::RecordingQueuePolicy;
  EXPECT_EQ(RecordingQueuePolicy::steadyAudioSamples(10, 60), RecordingQueuePolicy::audioReserveSamples);
  EXPECT_EQ(RecordingQueuePolicy::steadyAudioSamples(10, 30), RecordingQueuePolicy::audioReserveSamples);
  EXPECT_EQ(RecordingQueuePolicy::steadyAudioSamples(30, 10), 144000u);  // a deeper picture queue keeps its own
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  // The Program's production shape: depth 10 at 60 fps.
  RecordingTrackWorker worker([] {}, [] {}, 10, RecordingQueuePolicy::audioPacketCapacity, 96, true,
      RecordingQueuePolicy::steadyAudioSamples(10, 60), (std::numeric_limits<size_t>::max)(),
      RecordingQueuePolicy::audioReserveSamples);
  worker.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait(); worker.finishStartup();
  // 0.5 s of 10 ms stereo packets queued behind the stalled write.
  for (int i = 0; i < 50; ++i)
    EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Audio, [] {}, 480 * 2 * sizeof(float), 480)) << "packet " << i;
  worker.close(); release.set_value(); worker.join();
  EXPECT_EQ(worker.evidence().droppedAudio, 0u);
  EXPECT_EQ(worker.evidence().completedAudio, 50u);
}

// #1656: an ISO's startup capacity outlasts the upstream backlog. The encoder has
// delivered a picture (releaseStartupCapacity) while AsyncEncoderSink is still
// draining what it held through the open: the startup-sized queue stays until that
// backlog has drained, so the burst is not shed against the small steady queue.
TEST(RecordingTrackWorker, AnIsosStartupCapacityWaitsForTheUpstreamBacklog) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  RecordingTrackWorker worker([&] { entered.set_value(); gate.wait(); }, [] {}, 2, 2, 6);
  entered.get_future().wait();
  worker.setUpstreamBacklog(true);
  worker.finishStartupClassification();
  worker.releaseStartupCapacity();  // the encoder delivered; the held backlog still drains
  for (int i = 0; i < 6; ++i) EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << i;
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << "the startup queue is still 6";
  worker.setUpstreamBacklog(false);  // drained: the capacity half completes
  worker.close(); release.set_value(); worker.join();
  const auto e = worker.evidence();
  EXPECT_EQ(e.droppedVideo, 1u);
  EXPECT_EQ(e.startupDroppedVideo, 0u) << "classification still ended at the second picture";
}

// #1656 live: every encoder of an 8-ISO take stalls 0.3-0.7 s about a second in.
// A queue that switched to its small steady budget the moment it was within it
// overflowed in every file at once. With a steady hold the startup budget stays
// until the queue has STAYED within the steady budget for the hold.
TEST(RecordingTrackWorker, TheSteadyBudgetAppliesOnlyAfterTheQueueStayedWithinItForTheHold) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  // Steady 2 pictures, startup 8.
  RecordingTrackWorker worker([] {}, [] {}, 2, 1024, 8);
  worker.setSteadyHold(std::chrono::milliseconds(300));
  worker.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait();
  worker.finishStartup();  // first frame written, no upstream backlog: capacity released
  // Within the steady budget only for an instant, then the encoder stalls: the
  // whole burst still fits the startup budget.
  for (int i = 0; i < 8; ++i) EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << i;
  EXPECT_EQ(worker.evidence().droppedVideo, 0u) << "the stall did not overflow a just-shrunk queue";
  release.set_value();
  for (int i = 0; i < 200 && worker.evidence().queuedVideo > 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  // Caught up and staying within the budget past the hold: steady from now on.
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  std::this_thread::sleep_for(std::chrono::milliseconds(350));
  std::promise<void> entered2, release2;
  auto gate2 = release2.get_future().share();
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [&] { entered2.set_value(); gate2.wait(); }));
  entered2.get_future().wait();
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {}));
  EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << "steady budget (2) after the hold";
  worker.close(); release2.set_value(); worker.join();
  EXPECT_EQ(worker.evidence().droppedVideo, 1u);
}

// Review of #1680: a file that never stays within its steady size keeps the
// startup queue, but every overflow is still counted as steady-state loss (the
// release gate fails it) and logged: the longer queue never masks loss.
TEST(RecordingTrackWorker, ASustainedlySlowFileKeepsTheStartupQueueButCountsEveryOverflow) {
  std::promise<void> entered, release;
  auto gate = release.get_future().share();
  RecordingTrackWorker worker([] {}, [] {}, 2, 1024, 8);  // steady 2, startup 8
  worker.setSteadyHold(std::chrono::milliseconds(50));
  worker.post(RecordingTrackWorker::Kind::Video, [&] { entered.set_value(); gate.wait(); });
  entered.get_future().wait();
  worker.finishStartup();  // classification over: drops from here on are real loss
  for (int i = 0; i < 8; ++i) EXPECT_TRUE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << i;
  uint64_t expectedDrops = 0;
  for (int round = 0; round < 3; ++round) {
    std::this_thread::sleep_for(std::chrono::milliseconds(80));  // past the hold, but never within the steady size
    EXPECT_FALSE(worker.post(RecordingTrackWorker::Kind::Video, [] {})) << "round " << round;
    ++expectedDrops;
    const auto e = worker.evidence();
    EXPECT_EQ(e.queuedVideo, 8u) << "still the startup queue: the file never caught up";
    EXPECT_EQ(e.droppedVideo, expectedDrops) << "every overflow counted";
    EXPECT_EQ(e.startupDroppedVideo, 0u) << "and never as startup loss";
    EXPECT_STREQ(e.lastOverflowReason, "video-capacity");
  }
  worker.close(); release.set_value(); worker.join();
}
