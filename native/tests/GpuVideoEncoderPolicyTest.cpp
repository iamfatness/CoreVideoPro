#include "modules/GpuVideoEncoder.h"

#include <gtest/gtest.h>

#include <vector>

namespace {
using corevideo::modules::GpuEncodePath;
using corevideo::modules::GpuEncodePathInputs;
using corevideo::modules::GpuEncodePathPolicy;

// Inputs order: {hardwareEncoderAvailable, sessionAvailable, forcedOffByEnv, platformSupported}

TEST(GpuEncodePathPolicy, GpuWhenEverythingIsAvailable) {
  EXPECT_EQ(GpuEncodePathPolicy::choose({true, true, false, true}), GpuEncodePath::GpuDirect);
}

TEST(GpuEncodePathPolicy, EnvToggleForcesCpuEvenWhenCapable) {
  EXPECT_EQ(GpuEncodePathPolicy::choose({true, true, /*forcedOffByEnv=*/true, true}),
            GpuEncodePath::CpuFallback);
}

TEST(GpuEncodePathPolicy, NoHardwareEncoderFallsBack) {
  EXPECT_EQ(GpuEncodePathPolicy::choose({false, true, false, true}), GpuEncodePath::CpuFallback);
}

TEST(GpuEncodePathPolicy, NoFreeSessionFallsBack) {
  EXPECT_EQ(GpuEncodePathPolicy::choose({true, false, false, true}), GpuEncodePath::CpuFallback);
}

TEST(GpuEncodePathPolicy, UnsupportedPlatformFallsBack) {
  EXPECT_EQ(GpuEncodePathPolicy::choose({true, true, false, /*platformSupported=*/false}),
            GpuEncodePath::CpuFallback);
}

// reason() names the FIRST blocker, checked platform -> env -> hardware -> session,
// so a support bundle says exactly why a machine is on the CPU fallback.
TEST(GpuEncodePathPolicy, ReasonNamesTheFirstBlocker) {
  EXPECT_EQ(std::string(GpuEncodePathPolicy::reason({true, true, false, false})), "platform-unsupported");
  EXPECT_EQ(std::string(GpuEncodePathPolicy::reason({true, true, true, true})), "forced-off-by-env");
  EXPECT_EQ(std::string(GpuEncodePathPolicy::reason({false, true, false, true})), "no-hardware-encoder");
  EXPECT_EQ(std::string(GpuEncodePathPolicy::reason({true, false, false, true})), "no-free-encoder-session");
  EXPECT_EQ(std::string(GpuEncodePathPolicy::reason({true, true, false, true})), "gpu-direct");
}

// chooseStreamEncodePath: the sender's start-time decision. base = {hardware,
// session, forcedOffByEnv, platformSupported}. The codec is the one ACTUALLY
// SENT (resolved through RtmpCompatibility), and codecHasGpuEncoder is what the
// capacity probe says about THAT codec on this machine.
using corevideo::modules::chooseStreamEncodePath;

TEST(ChooseStreamEncodePath, GpuDirectForEveryShippedCodecWhenEverythingAligns) {
  for (const char* codec : {"h264", "hevc", "av1"}) {
    const char* reason = nullptr;
    EXPECT_EQ(chooseStreamEncodePath({true, true, false, true}, codec,
                                     /*codecHasGpuEncoder=*/true,
                                     /*frameHasEncoderTexture=*/true, &reason),
              GpuEncodePath::GpuDirect) << codec;
    EXPECT_EQ(std::string(reason), "gpu-direct") << codec;
  }
}

TEST(ChooseStreamEncodePath, BaseBlockerKeepsPrecedenceOverSenderGates) {
  const char* reason = nullptr;
  EXPECT_EQ(chooseStreamEncodePath({/*hw=*/false, true, false, true}, "av1",
                                   /*codecHasGpuEncoder=*/false,
                                   /*frameHasEncoderTexture=*/false, &reason),
            GpuEncodePath::CpuFallback);
  EXPECT_EQ(std::string(reason), "no-hardware-encoder");
}

// 2026-09-20: "codec-not-h264" is retired. A codec this machine has no hardware
// encoder for reports the SAME reason as no hardware at all, so support bundles
// keep one vocabulary.
TEST(ChooseStreamEncodePath, ACodecWithoutAGpuEncoderReportsNoHardwareEncoder) {
  const char* reason = nullptr;
  EXPECT_EQ(chooseStreamEncodePath({true, true, false, true}, "hevc",
                                   /*codecHasGpuEncoder=*/false,
                                   /*frameHasEncoderTexture=*/true, &reason),
            GpuEncodePath::CpuFallback);
  EXPECT_EQ(std::string(reason), "no-hardware-encoder");
}

TEST(ChooseStreamEncodePath, MissingEncoderTextureFallsBack) {
  const char* reason = nullptr;
  EXPECT_EQ(chooseStreamEncodePath({true, true, false, true}, "h264", true,
                                   /*frameHasEncoderTexture=*/false, &reason),
            GpuEncodePath::CpuFallback);
  EXPECT_EQ(std::string(reason), "no-encoder-texture");
}

TEST(ChooseStreamEncodePath, EnvToggleFallsBackWithEnvReason) {
  const char* reason = nullptr;
  EXPECT_EQ(chooseStreamEncodePath({true, true, /*forcedOffByEnv=*/true, true}, "h264", true, true,
                                   &reason),
            GpuEncodePath::CpuFallback);
  EXPECT_EQ(std::string(reason), "forced-off-by-env");
}

TEST(GpuVideoEncoderConfig, CodecDefaultsToH264) {
  corevideo::modules::GpuVideoEncoderConfig cfg;
  EXPECT_EQ(cfg.codec, "h264");
}

TEST(GpuVideoEncoderConfig, KeyframeSecondsBecomeInputFrameCount) {
  using corevideo::modules::configuredGopFrames;
  EXPECT_EQ(configuredGopFrames(30, 2.0), 60u);
  EXPECT_EQ(configuredGopFrames(60, 2.0), 120u);
  EXPECT_EQ(configuredGopFrames(60, 0.1), 30u);
  EXPECT_EQ(configuredGopFrames(60, 99.0), 600u);
}
}  // namespace

// #1684: a missed Program slot is an explicit, counted repeat on the encoder's
// own grid (continuous frame grid, owner rulings #1038 / #1674).
TEST(ProgramRepeatPlan, EachMissedSlotIsARepeatOnTheGrid) {
  using corevideo::modules::programRepeatPlan;
  // The drill: 3 frames held at a 1080p -> 4K switch (9386 -> 9390, stride 1).
  const auto plan = programRepeatPlan(9386, 9390, 1, 120);
  EXPECT_EQ(plan.missed, 3);
  EXPECT_EQ(plan.repeats, 3);
  EXPECT_EQ(plan.firstRepeatFrame, 9387);
  // Consecutive pictures: nothing to repeat.
  EXPECT_EQ(programRepeatPlan(100, 101, 1, 120).missed, 0);
  // A 30 fps destination on the 60 Hz Program (stride 2): 100 -> 106 misses 102 and 104.
  const auto half = programRepeatPlan(100, 106, 2, 60);
  EXPECT_EQ(half.missed, 2);
  EXPECT_EQ(half.firstRepeatFrame, 102);
  // The first picture of a run has nothing before it to repeat.
  EXPECT_EQ(programRepeatPlan(0, 50, 1, 120).missed, 0);
}

TEST(ProgramRepeatPlan, ALongOutageIsBoundedAndTheRestStaysACountedGap) {
  const auto plan = corevideo::modules::programRepeatPlan(1000, 1000 + 601, 1, 120);
  EXPECT_EQ(plan.missed, 600);
  EXPECT_EQ(plan.repeats, 120);
  // No previous picture to repeat (bound 0): counted, none repeated.
  EXPECT_EQ(corevideo::modules::programRepeatPlan(1000, 1004, 1, 0).repeats, 0);
}

// #1684 / #538 (coordinator decision 2026-12-28): the encoder's frame numbers
// carry the delivery grid's offset. Simulates the encoder over Program frames
// 1..n where `offsetAt(frame)` is the grid offset the sender hands with each
// picture, and returns the encoded grid (repeats and pictures, in order).
namespace {
struct GridRun {
  std::vector<int64_t> encoded;  // frame numbers on the grid, in encode order
  int64_t repeats = 0, absorbed = 0, finalOffset = 0;
};
template <typename OffsetAt>
GridRun runGrid(int64_t frames, OffsetAt offsetAt) {
  GridRun run;
  int64_t last = 0;
  for (int64_t frame = 1; frame <= frames; ++frame) {
    const int64_t next = frame + offsetAt(frame);
    const auto decision = corevideo::modules::programGridDecision(last, next, 1, 120);
    if (decision.absorb) { ++run.absorbed; continue; }
    for (int64_t r = 0; r < decision.plan.repeats; ++r) run.encoded.push_back(decision.plan.firstRepeatFrame + r);
    run.repeats += decision.plan.repeats;
    run.encoded.push_back(next);
    last = next;
    run.finalOffset = next - frame;
  }
  return run;
}
bool continuous(const std::vector<int64_t>& grid) {
  for (size_t i = 1; i < grid.size(); ++i)
    if (grid[i] != grid[i - 1] + 1) return false;
  return true;
}
}  // namespace

// The forced-stall drill: the grid moved forward 1 slot at frame 9376 and back
// later. No PTS gap (a counted repeat fills the slot), one picture absorbed when
// it moves back, and the A/V offset ends at 0 (it used to stay +1 for good).
TEST(ProgramGridDecision, AGridMoveForwardThenBackLeavesNoGapAndNoOffset) {
  const auto run = runGrid(200, [](int64_t frame) { return frame >= 40 && frame < 90 ? 1 : 0; });
  EXPECT_TRUE(continuous(run.encoded));
  EXPECT_EQ(run.repeats, 1);
  EXPECT_EQ(run.absorbed, 1);
  EXPECT_EQ(run.finalOffset, 0);
}

// Moves never accumulate: ten stalls that each recover end at offset 0 with a
// continuous grid, every repeat and absorbed picture counted.
TEST(ProgramGridDecision, RepeatedMovesDoNotAccumulate) {
  const auto run = runGrid(1030, [](int64_t frame) { return (frame / 50) % 2 == 1 ? 2 : 0; });  // 10 moves, the last recovered
  EXPECT_TRUE(continuous(run.encoded));
  EXPECT_EQ(run.finalOffset, 0);
  EXPECT_EQ(run.repeats, run.absorbed);
  EXPECT_EQ(run.repeats, 20);  // 10 forward moves of 2 slots
}

// A move that does not recover (a real lasting delivery slip) keeps its offset,
// as #538 intends, and still leaves no gap.
TEST(ProgramGridDecision, ALastingMoveKeepsItsOffsetWithoutAGap) {
  const auto run = runGrid(200, [](int64_t frame) { return frame >= 40 ? 3 : 0; });
  EXPECT_TRUE(continuous(run.encoded));
  EXPECT_EQ(run.repeats, 3);
  EXPECT_EQ(run.absorbed, 0);
  EXPECT_EQ(run.finalOffset, 3);
}
