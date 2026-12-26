#include "modules/EncodedPictureWatch.h"
#include "modules/GpuVideoEncoder.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

// #1612 (d): the loud-failure verdict. An encode that collapses to almost nothing
// while Program has a moving picture is "blank"; a static or black Program that
// encodes small is "static" and never flagged.

namespace {

using corevideo::modules::EncodedPictureWatch;

constexpr int kW = 1920;
constexpr int kH = 1080;
constexpr int kFps = 60;
constexpr double kTargetMbps = 8.0;

// A luma plane: a horizontal gradient shifted by `phase` (a moving picture when
// phase advances), or a flat value when `flat` >= 0.
std::vector<uint8_t> lumaPlane(int phase, int flat = -1) {
  std::vector<uint8_t> y(static_cast<size_t>(kW) * kH);
  for (int row = 0; row < kH; ++row)
    for (int column = 0; column < kW; ++column)
      y[static_cast<size_t>(row) * kW + column] =
          flat >= 0 ? static_cast<uint8_t>(flat) : static_cast<uint8_t>(16 + ((column + phase * 37) % 220));
  return y;
}

struct Run {
  EncodedPictureWatch watch;
  int64_t nowMs = 0;
  int64_t bytes = 0;
  int64_t units = 0;
  // `seconds` of 60 fps: each frame a Program picture (moving or not) and one
  // encoded access unit of `bytesPerFrame`.
  void play(double seconds, int bytesPerFrame, bool moving, int flat = -1) {
    const auto still = lumaPlane(0, flat);
    const int frames = static_cast<int>(seconds * kFps);
    for (int i = 0; i < frames; ++i) {
      nowMs += 1000 / kFps;
      if (moving) {
        const auto picture = lumaPlane(static_cast<int>(nowMs / 16));
        watch.observeProgramLuma(nowMs, picture.data(), kW, kH, kW);
      } else {
        watch.observeProgramLuma(nowMs, still.data(), kW, kH, kW);
      }
      bytes += bytesPerFrame;
      ++units;
      watch.observeEncodedTotals(nowMs, bytes, units);
    }
  }
  [[nodiscard]] corevideo::modules::EncodedPictureVerdict verdict() const {
    return watch.evaluate(nowMs, kTargetMbps, kFps);
  }
};

}  // namespace

// The incident: 84 bytes a frame at an 8 Mbps target while Program moved.
TEST(EncodedPictureWatch, ACollapsedEncodeOfAMovingProgramIsBlank) {
  Run run;
  run.play(4.0, 84, /*moving=*/true);
  const auto verdict = run.verdict();
  EXPECT_EQ(verdict.state, "blank");
  EXPECT_NEAR(verdict.bytesPerFrame, 84.0, 1.0);
  EXPECT_GT(verdict.floorBytesPerFrame, 84.0);
  EXPECT_GT(verdict.programChangingRatio, 0.5);
}

// A static slate is a real picture that encodes to very little. Never flagged.
TEST(EncodedPictureWatch, AStaticSlateThatEncodesSmallIsNeverFlagged) {
  Run run;
  run.play(5.0, 90, /*moving=*/false);
  const auto verdict = run.verdict();
  EXPECT_EQ(verdict.state, "static");
  EXPECT_NE(verdict.state, "blank");
  EXPECT_NEAR(verdict.programChangingRatio, 0.0, 1e-9);
}

// A fade to black (Program black) encodes small too, and is what Program shows.
TEST(EncodedPictureWatch, ABlackProgramIsNeverFlagged) {
  Run run;
  run.play(5.0, 40, /*moving=*/false, /*flat=*/16);
  EXPECT_EQ(run.verdict().state, "static");
}

// A static slate is never flagged whatever the encoder does with it, and a moving
// picture at a real bitrate is ok.
TEST(EncodedPictureWatch, ARealEncodeIsOk) {
  Run moving;
  moving.play(4.0, 16000, /*moving=*/true);
  EXPECT_EQ(moving.verdict().state, "ok");
  Run slate;
  slate.play(4.0, 2500, /*moving=*/false);
  EXPECT_EQ(slate.verdict().state, "ok");
}

TEST(EncodedPictureWatch, TooShortAWindowIsUnknown) {
  Run run;
  run.play(1.0, 84, /*moving=*/true);
  EXPECT_EQ(run.verdict().state, "unknown");
}

TEST(EncodedPictureWatch, ARecoveredEncodeClearsWithinTheWindow) {
  Run run;
  run.play(4.0, 84, /*moving=*/true);
  ASSERT_EQ(run.verdict().state, "blank");
  run.play(4.0, 16000, /*moving=*/true);
  EXPECT_EQ(run.verdict().state, "ok");
}

TEST(EncodedPictureWatch, ANewRunResetsItsTotals) {
  Run run;
  run.play(4.0, 16000, /*moving=*/true);
  ASSERT_EQ(run.verdict().state, "ok");
  // A restarted FFmpeg run starts its counters at zero again.
  run.bytes = 0;
  run.units = 0;
  run.play(4.0, 84, /*moving=*/true);
  EXPECT_EQ(run.verdict().state, "blank");
}

TEST(EncodedPictureWatch, TheFloorScalesWithTheTargetButNeverDropsUnder160Bytes) {
  EncodedPictureWatch watch;
  EXPECT_NEAR(watch.evaluate(0, 8.0, 60).floorBytesPerFrame, 8e6 / 8 / 60 * 0.02, 0.5);
  EXPECT_NEAR(watch.evaluate(0, 1.0, 60).floorBytesPerFrame, 160.0, 1e-9);
}

// Review of #1615: a 2 % floor at 50-80 Mbps / 30 fps is 4-7 KB a frame, which slow,
// flat content legitimately encodes under. The floor is capped at 600 bytes.
TEST(EncodedPictureWatch, AHighBitrateLowMotionStreamIsNotFlagged) {
  for (const double mbps : {50.0, 80.0}) {
    EncodedPictureWatch watch;
    EXPECT_NEAR(watch.evaluate(0, mbps, 30).floorBytesPerFrame, EncodedPictureWatch::kMaxFloorBytes, 1e-9);
    int64_t nowMs = 0, bytes = 0, units = 0;
    for (int i = 0; i < 4 * 30; ++i) {
      nowMs += 33;
      // A slow pan: the picture moves one step every few frames.
      const auto picture = lumaPlane(i / 4);
      watch.observeProgramLuma(nowMs, picture.data(), kW, kH, kW);
      bytes += 1500;  // a real but very cheap frame at a huge target
      ++units;
      watch.observeEncodedTotals(nowMs, bytes, units);
    }
    EXPECT_EQ(watch.evaluate(nowMs, mbps, 30).state, "ok") << mbps << " Mbps";
  }
  // A truly black encode at that bitrate is still caught.
  EncodedPictureWatch watch;
  int64_t nowMs = 0, bytes = 0, units = 0;
  for (int i = 0; i < 4 * 30; ++i) {
    nowMs += 33;
    const auto picture = lumaPlane(i);
    watch.observeProgramLuma(nowMs, picture.data(), kW, kH, kW);
    bytes += 84;
    ++units;
    watch.observeEncodedTotals(nowMs, bytes, units);
  }
  EXPECT_EQ(watch.evaluate(nowMs, 80.0, 30).state, "blank");
}

// The GPU encoder's placement of a Program picture in its encoded frame.
TEST(GpuEncodeFitRect, SameShapeFillsTheWholeFrameUpOrDown) {
  const auto up = corevideo::modules::gpuEncodeFitRect(1920, 1080, 3840, 2160);
  EXPECT_EQ(up.x, 0);
  EXPECT_EQ(up.y, 0);
  EXPECT_EQ(up.width, 3840);
  EXPECT_EQ(up.height, 2160);
  const auto down = corevideo::modules::gpuEncodeFitRect(3840, 2160, 1280, 720);
  EXPECT_EQ(down.width, 1280);
  EXPECT_EQ(down.height, 720);
}

TEST(GpuEncodeFitRect, AnotherShapeIsCentredWithBarsNeverStretched) {
  const auto pillar = corevideo::modules::gpuEncodeFitRect(1440, 1080, 1920, 1080);  // 4:3 into 16:9
  EXPECT_EQ(pillar.width, 1440);
  EXPECT_EQ(pillar.height, 1080);
  EXPECT_EQ(pillar.x, 240);
  EXPECT_EQ(pillar.y, 0);
  const auto letter = corevideo::modules::gpuEncodeFitRect(1080, 1920, 1920, 1080);  // portrait into landscape
  EXPECT_EQ(letter.height, 1080);
  EXPECT_EQ(letter.width % 2, 0);
  EXPECT_EQ(letter.x % 2, 0);
}
