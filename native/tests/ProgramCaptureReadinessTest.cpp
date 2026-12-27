// #1669: Program never waits under coreMutex for a capture arrival longer than a
// fixed cap, whatever the Program buffer depth. A late arrival is presented as a
// counted hold of the newest arrival before it, and the capture clock moves back
// so the next slot names the late arrival (one repeat, no accumulated drift).
//
// The owner's 4K show (2026-12-27) ran a 59.94 capture card against the 60 Hz
// render clock at depth 3: the old readiness budget ((depth-1) x 16.7 - 8.33 ms,
// about 25 ms) covered a whole capture period, so the render thread waited up to
// 16.7 ms on every tick instead of re-phasing (8-15 ms `program` phases).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/CapturePresentationWindow.h"
#include "modules/PreparedProgramComposition.h"
#include "modules/ProgramPreparationTiming.h"
#include "modules/ProgramSourceAdmission.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace corevideo::modules;

namespace {

constexpr int64_t kAnchorNs = 1'000'000'000;
constexpr int64_t kSlotNs = 16'666'667;           // the 60 Hz render clock
constexpr int64_t kTickWorkNs = 300'000;          // tick work before render() reaches the wait

struct SourceModel {
  int numerator = 60000, denominator = 1001;      // the rate the device declares
  int64_t periodNs = 16'683'333;                  // the rate it really delivers
  int64_t phaseNs = 0;                            // first arrival, relative to the anchor
  int64_t jitterNs = 0;                           // +- deterministic arrival jitter
  int64_t stallAfterArrival = -1;                 // arrivals after this index come stallNs late
  int64_t stallNs = 0;
  int64_t epochSwapAtArrival = -1;                // from this arrival on: epoch 2, ids restart at 1
  int64_t dropFrom = -1, dropCount = 0;           // arrivals [dropFrom, dropFrom+dropCount) never come
};

struct TickResult {
  int64_t waitedNs = 0;
  int64_t presentedId = 0;
  uint64_t presentedEpoch = 0;
  bool held = false;
  std::string admission;    // ProgramSourceAdmissionPolicy state: ready / held / unavailable
};

struct RunResult {
  std::vector<TickResult> ticks;
  int64_t maxWaitNs = 0;
  int heldFrames = 0;       // frames presented as a hold of an earlier arrival
  int heldCounted = 0;      // PreparedProgramComposition::heldCaptures summed
  int unavailable = 0;      // frames with no picture at all
  int admittedHeld = 0, admittedUnavailable = 0;  // what real admission reported
};

VideoFrame arrival(int64_t id, int64_t at100ns, uint64_t epoch = 1) {
  VideoFrame frame;
  frame.participantId = "capture:hd60"; frame.frameId = id; frame.sourceEpoch = epoch;
  frame.captureTimestamp100ns = at100ns;
  frame.width = frame.height = frame.i420Width = frame.i420Height = 16;
  frame.i420 = std::make_shared<const std::vector<uint8_t>>(16 * 16 * 3 / 2, static_cast<uint8_t>(id));
  // A completed GPU picture, so every presented frame goes through real admission.
  auto image = std::make_shared<GpuVideoFrame>(); image->width = image->height = 16;
  frame.gpuPixels = image;
  return frame;
}

// Drives the production order: tick s reserves slot s (capture() -> choose()),
// tick s+1 waits for that reservation's sources, resolves it and admits it.
RunResult run(const SourceModel& source, int bufferFrames, int64_t slots) {
  auto window = std::make_shared<CapturePresentationWindow>();
  window->configure(source.numerator, source.denominator);
  ProgramSourceAdmissionPolicy admission;
  int64_t nowNs = 0;
  int64_t nextArrival = 0;
  VideoFrame latest;
  const auto arrivalAt = [&](int64_t k) {
    const int64_t jitter = source.jitterNs ? ((k * 7919) % 2001 - 1000) * source.jitterNs / 1000 : 0;
    const int64_t stall = source.stallAfterArrival >= 0 && k > source.stallAfterArrival ? source.stallNs : 0;
    return kAnchorNs + source.phaseNs + k * source.periodNs + jitter + stall;
  };
  const auto publishDue = [&] {
    while (arrivalAt(nextArrival) <= nowNs) {
      const bool swapped = source.epochSwapAtArrival >= 0 && nextArrival >= source.epochSwapAtArrival;
      const int64_t id = swapped ? 1 + nextArrival - source.epochSwapAtArrival : 100 + nextArrival;
      const bool dropped = source.dropFrom >= 0 && nextArrival >= source.dropFrom &&
          nextArrival < source.dropFrom + source.dropCount;
      if (!dropped) {
        latest = arrival(id, arrivalAt(nextArrival) / 100, swapped ? 2 : 1);
        window->publish(latest);
      }
      ++nextArrival;
    }
  };
  RunResult result;
  std::optional<PreparedProgramComposition> pending;
  for (int64_t slot = 0; slot < slots; ++slot) {
    nowNs = kAnchorNs + slot * kSlotNs + kTickWorkNs;
    publishDue();
    if (pending) {
      TickResult tick;
      tick.waitedNs = pending->waitForSources(bufferFrames, [&] { return nowNs; }, [&](int64_t remainingNs) {
        nowNs += (std::min)(remainingNs, int64_t{100'000});
        publishDue();
      });
      (void)pending->resolveCaptures();
      result.heldCounted += pending->heldCaptures;
      const auto& frame = pending->frames[0];
      tick.held = frame.captureHeldForFrameId > 0;
      // A resolved capture keeps its identity; a missing one is stamped with
      // capture time 0 and has no picture.
      const bool picture = frame.captureTimestamp100ns > 0;
      tick.presentedId = picture ? frame.frameId : 0;
      tick.presentedEpoch = picture ? frame.sourceEpoch : 0;
      tick.admission = admission.select(frame, slot, [](const auto&) { return true; }).evidence.state;
      result.heldFrames += tick.held;
      result.unavailable += !picture;
      result.admittedHeld += tick.admission == "held";
      result.admittedUnavailable += tick.admission == "unavailable";
      result.maxWaitNs = (std::max)(result.maxWaitNs, tick.waitedNs);
      result.ticks.push_back(tick);
      pending.reset();
    }
    if (latest.frameId > 0) {
      auto observed = latest;
      observed.capturePresentation = window;
      pending = PreparedProgramComposition::capture({}, {observed}, slot + 1, slot, kAnchorNs);
    }
  }
  return result;
}

SourceModel driftingCaptureCard() {
  SourceModel source;
  source.periodNs = 16'683'333 + 2'000;   // slower than its declared 59.94 (drift, as measured live)
  source.phaseNs = 10'000'000;            // arrivals ~10 ms into each render tick
  source.jitterNs = 1'500'000;            // UVC arrival jitter under a busy CPU
  return source;
}

}  // namespace

TEST(ProgramCaptureReadiness, WaitIsCappedWhateverTheBufferDepth) {
  EXPECT_EQ(kProgramSourceReadinessWaitNs, 1'500'000);
  PreparedProgramComposition inputs;
  inputs.productionSlot = 10; inputs.anchorNs = kAnchorNs;
  const int64_t start = kAnchorNs + 11 * kSlotNs + kTickWorkNs;
  EXPECT_EQ(inputs.readinessCutoffNs(2, start), start + kProgramSourceReadinessWaitNs);
  EXPECT_EQ(inputs.readinessCutoffNs(3, start), start + kProgramSourceReadinessWaitNs);
  // The original slot boundary still wins when it is sooner.
  EXPECT_EQ(inputs.readinessCutoffNs(2, inputs.readinessDeadlineNs(2) - 100),
            inputs.readinessDeadlineNs(2));
}

TEST(ProgramCaptureReadiness, DriftingFiftyNineNinetyFourSourceAtDepthThreeNeverBlocksPastTheCap) {
  const auto result = run(driftingCaptureCard(), 3, 20'000);
  EXPECT_LE(result.maxWaitNs, kProgramSourceReadinessWaitNs);
  EXPECT_EQ(result.unavailable, 0) << "a late arrival is a held picture, never an empty layer";
  EXPECT_GT(result.heldFrames, 0) << "the drift must actually be exercised";
  EXPECT_EQ(result.heldFrames, result.heldCounted);
  EXPECT_EQ(result.admittedHeld, result.heldFrames) << "admission reports every repeat as held";
  EXPECT_EQ(result.admittedUnavailable, 0);
  // One realignment per drifted period plus jitter edges, not one per tick.
  EXPECT_LT(result.heldFrames, 200);
  // Pictures never go backwards, and a hold repeats exactly the frame before.
  int64_t previous = 0;
  for (const auto& tick : result.ticks) {
    ASSERT_GE(tick.presentedId, previous);
    previous = tick.presentedId;
  }
}

TEST(ProgramCaptureReadiness, DepthTwoAndDepthThreeBehaveTheSame) {
  const auto two = run(driftingCaptureCard(), 2, 6'000);
  const auto three = run(driftingCaptureCard(), 3, 6'000);
  ASSERT_EQ(two.ticks.size(), three.ticks.size());
  for (size_t i = 0; i < two.ticks.size(); ++i) {
    EXPECT_EQ(two.ticks[i].presentedId, three.ticks[i].presentedId) << "tick " << i;
    EXPECT_EQ(two.ticks[i].held, three.ticks[i].held) << "tick " << i;
    EXPECT_EQ(two.ticks[i].waitedNs, three.ticks[i].waitedNs) << "tick " << i;
  }
  EXPECT_EQ(two.heldFrames, three.heldFrames);
}

TEST(ProgramCaptureReadiness, TrueSixtySourceNeverRepeatsOrWaits) {
  SourceModel source;
  source.numerator = 60; source.denominator = 1;
  source.periodNs = kSlotNs;
  source.phaseNs = -4'000'000;            // each arrival 4 ms before its render tick
  const auto result = run(source, 3, 6'000);
  EXPECT_EQ(result.heldFrames, 0);
  EXPECT_EQ(result.heldCounted, 0);
  EXPECT_EQ(result.admittedHeld, 0);
  EXPECT_EQ(result.maxWaitNs, 0);
  EXPECT_EQ(result.unavailable, 0);
  for (size_t i = 1; i < result.ticks.size(); ++i)
    EXPECT_EQ(result.ticks[i].presentedId, result.ticks[i - 1].presentedId + 1) << "tick " << i;
}

namespace {
struct MixedResult {
  int64_t waitedNs = 0;
  int64_t slotBudgetNs = 0;   // the depth-derived budget the CPU-prepared source keeps
  bool preparedReady = false;
  bool captureHeld = false;
};
// One composition holding a capture-clock source whose named arrival never comes
// and a CPU-prepared source (a Zoom feed) whose GPU preparation completes
// readyAfterNs into the wait (negative: never).
MixedResult runMixed(int bufferFrames, int64_t readyAfterNs) {
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  auto captured = arrival(100, 1000); window->publish(captured);
  captured.capturePresentation = window;
  (void)window->choose(captured, 0, kAnchorNs);  // slot 0 named 100; slot 1 will name 101
  VideoFrame zoom;
  zoom.participantId = "zoom:16784384"; zoom.frameId = 7; zoom.sourceEpoch = 1; zoom.captureTimestamp100ns = 5000;
  zoom.width = zoom.height = zoom.i420Width = zoom.i420Height = 16;
  zoom.i420 = std::make_shared<const std::vector<uint8_t>>(16 * 16 * 3 / 2, 64);
  auto token = std::make_shared<CpuSourceGpuView>();
  token->sourceId = zoom.participantId; token->sourceEpoch = 1; token->frameId = 7;
  token->captureTimestamp100ns = 5000; token->width = token->height = 16;
  token->demand = std::make_shared<CpuSourceGpuDemand>();
  zoom.preparedGpu = token;
  auto image = std::make_shared<GpuVideoFrame>();
  image->width = image->height = 16; image->sourceId = zoom.participantId; image->sourceEpoch = 1;
  image->sourceFrameId = 7; image->sourceCaptureTimestamp100ns = 5000;

  MixedResult result;
  auto composition = PreparedProgramComposition::capture({}, {captured, zoom}, 2, 1, kAnchorNs);
  if (!composition) return result;
  int64_t now = kAnchorNs + 2 * kSlotNs + kTickWorkNs;  // tick 2 composes slot 1
  const int64_t start = now;
  bool published = false;
  const auto publishIfDue = [&] {
    if (!published && readyAfterNs >= 0 && now - start >= readyAfterNs) { token->ready.store(image); published = true; }
  };
  publishIfDue();
  result.slotBudgetNs = composition->readinessDeadlineNs(bufferFrames) - start;
  result.waitedNs = composition->waitForSources(bufferFrames, [&] { return now; }, [&](int64_t remainingNs) {
    now += (std::min)(remainingNs, int64_t{100'000});
    publishIfDue();
  });
  result.preparedReady = composition->preparedSourcesReady();
  (void)composition->resolveCaptures();
  result.captureHeld = composition->frames[0].captureHeldForFrameId == 101;
  return result;
}
}  // namespace

// Coordinator ruling (2026-12-27): the cap is for the capture clock only. A slow
// CPU-prepared source keeps the depth-derived budget it had before #1669, so the
// fix adds no counted holds on Zoom feeds, clips or browser frames.
TEST(ProgramCaptureReadiness, SlowCpuPreparedSourceKeepsItsBudgetWhileALateCaptureIsCapped) {
  for (const int depth : {2, 3}) {
    // Preparation completes 5 ms in: past the capture cap, inside the old budget.
    const auto slow = runMixed(depth, 5'000'000);
    EXPECT_GT(slow.slotBudgetNs, 5'000'000) << " depth=" << depth;
    EXPECT_EQ(slow.waitedNs, 5'000'000) << "the CPU-prepared source is waited for past the capture cap" << " depth=" << depth;
    EXPECT_TRUE(slow.preparedReady) << " depth=" << depth;
    EXPECT_TRUE(slow.captureHeld) << "the late capture is still presented as a counted hold" << " depth=" << depth;
    // Preparation never completes: the wait runs to the old, depth-derived budget.
    const auto never = runMixed(depth, -1);
    EXPECT_EQ(never.waitedNs, never.slotBudgetNs) << " depth=" << depth;
    EXPECT_GT(never.waitedNs, kProgramSourceReadinessWaitNs) << " depth=" << depth;
    EXPECT_FALSE(never.preparedReady) << " depth=" << depth;
    // Preparation already complete: only the late capture is left, and it is capped.
    const auto ready = runMixed(depth, 0);
    EXPECT_EQ(ready.waitedNs, kProgramSourceReadinessWaitNs) << " depth=" << depth;
    EXPECT_TRUE(ready.preparedReady) << " depth=" << depth;
    EXPECT_TRUE(ready.captureHeld) << " depth=" << depth;
  }
  // The depth-derived budget differs by depth (about 8 ms vs 25 ms), as before #1669.
  EXPECT_LT(runMixed(2, -1).waitedNs, runMixed(3, -1).waitedNs);
}

// Review of #1671: a capture that stops publishing is held, then goes black
// (owner dropout ruling 2026-09-19), never holds its last picture forever, and
// recovers on its first new frame.
TEST(ProgramCaptureReadiness, StoppedCaptureIsHeldForTheExpiryThenUnavailableThenRecovers) {
  SourceModel source;
  source.numerator = 60; source.denominator = 1;
  source.periodNs = kSlotNs;
  source.phaseNs = -4'000'000;
  source.stallAfterArrival = 600;
  source.stallNs = 900 * kSlotNs;          // 15 s without a frame
  const auto result = run(source, 3, 2'400);
  EXPECT_EQ(result.heldFrames, static_cast<int>(kProgramHeldExpiryTicks)) << "held for exactly the expiry";
  EXPECT_EQ(result.admittedHeld, static_cast<int>(kProgramHeldExpiryTicks));
  EXPECT_GT(result.admittedUnavailable, 0) << "then black";
  EXPECT_EQ(result.admittedUnavailable, result.unavailable);
  // The holds are consecutive and come before every unavailable frame of the stall.
  size_t firstHeld = result.ticks.size(), lastHeld = 0, firstBlack = result.ticks.size(), lastBlack = 0;
  for (size_t i = 0; i < result.ticks.size(); ++i) {
    if (result.ticks[i].held) { firstHeld = (std::min)(firstHeld, i); lastHeld = i; }
    if (result.ticks[i].admission == "unavailable") { firstBlack = (std::min)(firstBlack, i); lastBlack = i; }
  }
  EXPECT_EQ(lastHeld - firstHeld + 1, static_cast<size_t>(kProgramHeldExpiryTicks));
  EXPECT_EQ(firstBlack, lastHeld + 1);
  // Recovery: every tick after the stall is a new, ready, consecutive frame.
  ASSERT_LT(lastBlack + 2, result.ticks.size());
  for (size_t i = lastBlack + 2; i < result.ticks.size(); ++i) {
    EXPECT_EQ(result.ticks[i].admission, "ready") << "tick " << i;
    EXPECT_EQ(result.ticks[i].presentedId, result.ticks[i - 1].presentedId + 1) << "tick " << i;
  }
}

// Review of #1671: a second final resolve neither holds again nor counts again.
TEST(ProgramCaptureReadiness, FinalResolveRunsOnce) {
  auto window = std::make_shared<CapturePresentationWindow>(); window->configure(60, 1);
  auto observed = arrival(100, 1000); window->publish(observed);
  observed.capturePresentation = window;
  (void)window->choose(observed, 0, kAnchorNs);
  auto composition = PreparedProgramComposition::capture({}, {observed}, 2, 1, kAnchorNs);
  ASSERT_TRUE(composition);
  EXPECT_FALSE(composition->resolveCaptures());
  ASSERT_EQ(composition->heldCaptures, 1);
  EXPECT_EQ(composition->frames[0].captureHeldForFrameId, 101);
  window->publish(arrival(101, 2000));  // arrives after the final resolve
  EXPECT_FALSE(composition->resolveCaptures());
  EXPECT_EQ(composition->heldCaptures, 1);
  EXPECT_EQ(composition->frames[0].frameId, 100) << "the decided frame is not replaced";
  EXPECT_EQ(window->lateHolds(), 1u);
}

// Review of #1671: a source replaced mid-run (new epoch, ids restart) never
// shows an old-epoch picture after the swap, and is back on the new epoch at once.
TEST(ProgramCaptureReadiness, EpochSwapMidRunNeverHoldsAcrossEpochs) {
  auto source = driftingCaptureCard();
  source.epochSwapAtArrival = 3'000;
  const auto result = run(source, 3, 6'000);
  EXPECT_LE(result.maxWaitNs, kProgramSourceReadinessWaitNs);
  size_t firstNew = result.ticks.size();
  for (size_t i = 0; i < result.ticks.size(); ++i)
    if (result.ticks[i].presentedEpoch == 2) { firstNew = i; break; }
  ASSERT_LT(firstNew, result.ticks.size());
  for (size_t i = firstNew; i < result.ticks.size(); ++i)
    EXPECT_NE(result.ticks[i].presentedEpoch, 1u) << "an old-epoch picture after the swap, tick " << i;
  // The swap costs at most a couple of frames without a picture.
  EXPECT_LE(result.unavailable, 2);
  int64_t previous = 0;
  for (size_t i = firstNew; i < result.ticks.size(); ++i) {
    if (!result.ticks[i].presentedId) continue;
    EXPECT_GE(result.ticks[i].presentedId, previous) << "tick " << i;
    previous = result.ticks[i].presentedId;
  }
}

// Re-check of #1671 (a): late holds that each end with a resolved frame never
// add up to the expiry. Without the reset on a resolved choice a drifting 59.94
// card would collect holds over minutes and go black for no reason.
TEST(ProgramCaptureReadiness, IntermittentLateHoldsNeverAccumulateToBlack) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  ASSERT_TRUE(window.resolve(*window.choose(observed, 0, kAnchorNs)));
  int64_t slot = 1, next = 101;
  for (int i = 0; i < 400; ++i, ++next) {
    const auto late = window.choose(observed, slot++, kAnchorNs); ASSERT_TRUE(late);
    ASSERT_EQ(late->frameId, next);
    const auto held = window.resolveLate(*late);
    ASSERT_TRUE(held) << "went black after " << i << " intermittent holds";
    ASSERT_TRUE(held->held);
    EXPECT_EQ(window.consecutiveLateHolds(), 1);
    window.publish(arrival(next, 1000 + next));
    const auto onTime = window.choose(observed, slot++, kAnchorNs); ASSERT_TRUE(onTime);
    ASSERT_EQ(onTime->frameId, next) << "the clock names the late arrival next";
    ASSERT_TRUE(window.resolve(*onTime, false));
    EXPECT_EQ(window.consecutiveLateHolds(), 0);
  }
  EXPECT_EQ(window.lateHolds(), 400u);
}

// Re-check of #1671 (b): after a stall went black, the source resumes, and a
// later single late frame is held again, not black.
TEST(ProgramCaptureReadiness, AfterAStallWentBlackALaterLateFrameIsHeldAgain) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  ASSERT_TRUE(window.resolve(*window.choose(observed, 0, kAnchorNs)));
  int64_t slot = 1;
  for (int64_t i = 0; i < kProgramHeldExpiryTicks; ++i)
    ASSERT_TRUE(window.resolveLate(*window.choose(observed, slot++, kAnchorNs))) << i;
  EXPECT_FALSE(window.resolveLate(*window.choose(observed, slot++, kAnchorNs))) << "capped: black";
  window.publish(arrival(101, 5000));
  const auto resumed = window.choose(observed, slot++, kAnchorNs); ASSERT_TRUE(resumed);
  EXPECT_EQ(resumed->frameId, 101);
  ASSERT_TRUE(window.resolve(*resumed, false));
  EXPECT_EQ(window.consecutiveLateHolds(), 0);
  const auto late = window.choose(observed, slot++, kAnchorNs); ASSERT_TRUE(late);
  const auto held = window.resolveLate(*late);
  ASSERT_TRUE(held) << "a single late frame after recovery must hold, not go black";
  EXPECT_TRUE(held->held);
  EXPECT_EQ(held->frame.frameId, 101);
}

// Re-check of #1671 (c): a stall short of the expiry, then the source is
// replaced: the count starts again from zero.
TEST(ProgramCaptureReadiness, ReplacingTheSourceClearsTheLateHoldCount) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  ASSERT_TRUE(window.resolve(*window.choose(observed, 0, kAnchorNs)));
  int64_t slot = 1;
  for (int64_t i = 0; i < kProgramHeldExpiryTicks - 1; ++i)
    ASSERT_TRUE(window.resolveLate(*window.choose(observed, slot++, kAnchorNs)));
  EXPECT_EQ(window.consecutiveLateHolds(), kProgramHeldExpiryTicks - 1);
  const auto stale = window.choose(observed, slot++, kAnchorNs); ASSERT_TRUE(stale);
  auto replacement = arrival(1, 9000, 2); window.publish(replacement);
  EXPECT_FALSE(window.resolveLate(*stale));
  EXPECT_EQ(window.consecutiveLateHolds(), 0);
  const auto fresh = window.choose(replacement, slot++, kAnchorNs); ASSERT_TRUE(fresh);
  EXPECT_TRUE(window.resolve(*fresh, false));
}

// Re-check of #1671: a card that drops frames resumes in the SAME epoch with a
// gap in frame ids. The named frame never comes; Program must move on to the
// next arrival (a real picture), never hold it to the expiry and go black.
TEST(ProgramCaptureReadiness, SkippedFrameIdsResolveToTheNextArrival) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  ASSERT_TRUE(window.resolve(*window.choose(observed, 0, kAnchorNs)));
  const auto named = window.choose(observed, 1, kAnchorNs); ASSERT_TRUE(named);
  ASSERT_EQ(named->frameId, 101);
  window.publish(arrival(105, 2000)); window.publish(arrival(106, 3000));  // 101-104 dropped
  const auto next = window.resolveLate(*named); ASSERT_TRUE(next);
  EXPECT_FALSE(next->held) << "a newer real picture, not a hold";
  EXPECT_EQ(next->frame.frameId, 105);
  EXPECT_EQ(window.consecutiveLateHolds(), 0);
  EXPECT_EQ(window.skippedChoices(), 1u);
  const auto following = window.choose(observed, 2, kAnchorNs); ASSERT_TRUE(following);
  EXPECT_EQ(following->frameId, 106) << "the clock moved forward to the arrivals";
  EXPECT_TRUE(window.resolve(*following, false));
}

// The same gap through the full tick order: holds only while nothing newer has
// arrived, never a black frame, and pictures only move forward.
TEST(ProgramCaptureReadiness, DroppedFramesMidRunNeverGoBlack) {
  SourceModel source;
  source.numerator = 60; source.denominator = 1;
  source.periodNs = kSlotNs;
  source.phaseNs = -4'000'000;
  source.dropFrom = 1'000; source.dropCount = 7;
  const auto result = run(source, 3, 3'000);
  EXPECT_EQ(result.unavailable, 0);
  EXPECT_EQ(result.admittedUnavailable, 0);
  EXPECT_LE(result.heldFrames, 7) << "held only until the next arrival";
  EXPECT_EQ(result.admittedHeld, result.heldFrames);
  for (size_t i = 1; i < result.ticks.size(); ++i)
    EXPECT_GE(result.ticks[i].presentedId, result.ticks[i - 1].presentedId) << "tick " << i;
  EXPECT_EQ(result.ticks.back().presentedId, result.ticks[result.ticks.size() - 2].presentedId + 1)
      << "back on a consecutive picture after the gap";
}

TEST(ProgramCaptureReadiness, LateArrivalRealignsTheClockToTheLateFrame) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  ASSERT_TRUE(window.choose(observed, 0, kAnchorNs));
  const auto late = window.choose(observed, 1, kAnchorNs); ASSERT_TRUE(late);
  EXPECT_EQ(late->frameId, 101);
  const auto held = window.resolveLate(*late); ASSERT_TRUE(held);
  EXPECT_TRUE(held->held);
  EXPECT_EQ(held->frame.frameId, 100);
  EXPECT_EQ(window.lateHolds(), 1u);
  // The next slot names 101 (the late arrival), not 102.
  const auto next = window.choose(observed, 2, kAnchorNs); ASSERT_TRUE(next);
  EXPECT_EQ(next->frameId, 101);
  window.publish(arrival(101, 2000));
  EXPECT_TRUE(window.resolve(*next));
}

TEST(ProgramCaptureReadiness, ReplacedSourceIsNotHeld) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  const auto choice = window.choose(observed, 0, kAnchorNs); ASSERT_TRUE(choice);
  auto replacement = arrival(5, 2000); replacement.sourceEpoch = 2; window.publish(replacement);
  CapturePresentationWindow::Choice future{choice->generation, choice->epoch, choice->frameId + 1};
  EXPECT_FALSE(window.resolveLate(future)) << "a new epoch fences the old pictures";
}

TEST(ProgramCaptureReadiness, AdmissionReportsAHeldCaptureAsHeld) {
  ProgramSourceAdmissionPolicy policy;
  VideoFrame frame = arrival(100, 1000);
  frame.i420.reset();
  auto image = std::make_shared<GpuVideoFrame>(); image->width = image->height = 16;
  frame.gpuPixels = image;
  frame.captureHeldForFrameId = 101;
  const auto result = policy.select(frame, 1, [](const auto&) { return true; });
  EXPECT_EQ(result.evidence.state, "held");
  EXPECT_EQ(result.evidence.reason, "capture-arrival-late");
  EXPECT_EQ(result.evidence.requestedFrameId, 101);
  EXPECT_EQ(result.evidence.actualFrameId, 100);
  ASSERT_TRUE(result.image.gpuPixels);
}

TEST(ProgramPreparationTiming, LogsSampledPercentilesOncePerWindow) {
  ProgramPreparationTiming timing;
  const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(100);
  std::optional<std::string> line;
  for (int i = 0; i < 600; ++i) {
    // 1..600 ms in microseconds would be silly; 1..600 us gives exact ranks.
    line = timing.add(i + 1, 2 * (i + 1), t0 + std::chrono::milliseconds(i * 16));
    if (i < 599) EXPECT_FALSE(line) << "no line before the window closes, i=" << i;
  }
  EXPECT_FALSE(line);
  line = timing.add(1000, 50, t0 + ProgramPreparationTiming::kWindow + std::chrono::milliseconds(1));
  ASSERT_TRUE(line);
  EXPECT_NE(line->find("[program-buffer-prepare] window_s=10"), std::string::npos) << *line;
  EXPECT_NE(line->find("samples=601"), std::string::npos) << *line;
  EXPECT_NE(line->find("gpu_completion_us=[p50=301 p95=571 max=1000]"), std::string::npos) << *line;
  EXPECT_NE(line->find("readback_copy_us=[p50="), std::string::npos) << *line;
  // The next window starts empty.
  EXPECT_FALSE(timing.add(5, 5, t0 + ProgramPreparationTiming::kWindow + std::chrono::milliseconds(2)));
}
