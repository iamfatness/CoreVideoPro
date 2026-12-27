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
};

struct TickResult {
  int64_t waitedNs = 0;
  int64_t presentedId = 0;
  bool held = false;
};

struct RunResult {
  std::vector<TickResult> ticks;
  int64_t maxWaitNs = 0;
  int heldFrames = 0;       // frames presented as a counted hold
  int heldCounted = 0;      // PreparedProgramComposition::heldCaptures summed
  int unavailable = 0;      // frames with no picture at all
};

VideoFrame arrival(int64_t id, int64_t at100ns) {
  VideoFrame frame;
  frame.participantId = "capture:hd60"; frame.frameId = id; frame.sourceEpoch = 1;
  frame.captureTimestamp100ns = at100ns;
  frame.width = frame.height = frame.i420Width = frame.i420Height = 16;
  frame.i420 = std::make_shared<const std::vector<uint8_t>>(16 * 16 * 3 / 2, static_cast<uint8_t>(id));
  return frame;
}

// Drives the production order: tick s reserves slot s (capture() -> choose()),
// tick s+1 waits for that reservation's sources and resolves it.
RunResult run(const SourceModel& source, int bufferFrames, int64_t slots) {
  auto window = std::make_shared<CapturePresentationWindow>();
  window->configure(source.numerator, source.denominator);
  int64_t nowNs = 0;
  int64_t nextArrival = 0;
  VideoFrame latest;
  const auto arrivalAt = [&](int64_t k) {
    const int64_t jitter = source.jitterNs ? ((k * 7919) % 2001 - 1000) * source.jitterNs / 1000 : 0;
    return kAnchorNs + source.phaseNs + k * source.periodNs + jitter;
  };
  const auto publishDue = [&] {
    while (arrivalAt(nextArrival) <= nowNs) {
      latest = arrival(100 + nextArrival, arrivalAt(nextArrival) / 100);
      window->publish(latest);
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
      // A resolved capture keeps its identity and drops CPU pixels (preparation
      // owns them); a missing one is stamped with capture time 0.
      const bool picture = frame.captureTimestamp100ns > 0;
      tick.presentedId = picture ? frame.frameId : 0;
      result.heldFrames += tick.held;
      result.unavailable += !picture;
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
  EXPECT_EQ(result.heldFrames, result.heldCounted) << "every repeat is counted";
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
  EXPECT_EQ(result.maxWaitNs, 0);
  EXPECT_EQ(result.unavailable, 0);
  for (size_t i = 1; i < result.ticks.size(); ++i)
    EXPECT_EQ(result.ticks[i].presentedId, result.ticks[i - 1].presentedId + 1) << "tick " << i;
}

TEST(ProgramCaptureReadiness, LateArrivalRealignsTheClockToTheLateFrame) {
  CapturePresentationWindow window; window.configure(60, 1);
  auto observed = arrival(100, 1000); window.publish(observed);
  ASSERT_TRUE(window.choose(observed, 0, kAnchorNs));
  const auto late = window.choose(observed, 1, kAnchorNs); ASSERT_TRUE(late);
  EXPECT_EQ(late->frameId, 101);
  const auto held = window.holdLate(*late); ASSERT_TRUE(held);
  EXPECT_EQ(held->frameId, 100);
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
  EXPECT_FALSE(window.holdLate(future)) << "a new epoch fences the old pictures";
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
