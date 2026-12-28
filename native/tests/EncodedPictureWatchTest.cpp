#include "modules/EncodedPictureWatch.h"
#include "modules/GpuVideoEncoder.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <vector>

// #1612 (d) / #1679: the loud-failure verdict. "blank" means the encoder kept
// encoding while (almost) no Program pictures reached it. A black, still or
// fading Program that encodes small is a real picture: "static", never flagged.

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

// The gradient scaled toward black: `level` 1 is the full picture, 0 is black (16).
std::vector<uint8_t> fadedPlane(int phase, double level) {
  auto y = lumaPlane(phase);
  for (auto& value : y) value = static_cast<uint8_t>(16 + (value - 16) * level);
  return y;
}

struct Run {
  EncodedPictureWatch watch;
  int64_t nowMs = 0;
  int64_t bytes = 0;
  int64_t units = 0;
  int64_t taken = 0;  // Program pictures taken into the encoder
  // `seconds` of 60 fps: each frame a Program picture on the tap (moving or
  // not), one encoded access unit of `bytesPerFrame`, and - when `flowing` - one
  // Program picture taken into the encoder. `everyFrame` runs after each frame.
  void play(double seconds, int bytesPerFrame, bool moving, bool flowing, int flat = -1,
            const std::function<void(const Run&)>& everyFrame = {}) {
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
      step(bytesPerFrame, flowing);
      if (everyFrame) everyFrame(*this);
    }
  }
  void step(int bytesPerFrame, bool flowing) {
    bytes += bytesPerFrame;
    ++units;
    if (flowing) ++taken;
    watch.observeEncodedTotals(nowMs, bytes, units);
    watch.observeProgramFrameFlow(nowMs, taken);
  }
  [[nodiscard]] corevideo::modules::EncodedPictureVerdict verdict() const {
    return watch.evaluate(nowMs, kTargetMbps, kFps);
  }
};

}  // namespace

// The #1612 incident class: the encoder kept encoding (84 bytes a frame) while
// no Program picture reached it. Loud.
TEST(EncodedPictureWatch, EncodingWithNoProgramPicturesReachingTheEncoderIsBlank) {
  Run run;
  run.play(4.0, 84, /*moving=*/true, /*flowing=*/false);
  const auto verdict = run.verdict();
  EXPECT_EQ(verdict.state, "blank");
  EXPECT_NEAR(verdict.bytesPerFrame, 84.0, 1.0);
  EXPECT_NEAR(verdict.programFlowRatio, 0.0, 1e-9);
}

// Not about size: an encoder producing full-size units with no Program pictures
// in them is not encoding Program either.
TEST(EncodedPictureWatch, AFullSizeEncodeWithNoProgramPicturesIsStillBlank) {
  Run run;
  run.play(4.0, 16000, /*moving=*/true, /*flowing=*/false);
  EXPECT_EQ(run.verdict().state, "blank");
}

// #1679, the #1674 drill: a graphics fade to black. The tap moves (the fade)
// while the encode collapses to a few bytes; Program pictures keep reaching the
// encoder. The first version called this blank; it must never be.
TEST(EncodedPictureWatch, AFadeToBlackNeverAlerts) {
  Run run;
  run.play(2.0, 9000, /*moving=*/true, /*flowing=*/true);
  bool flagged = false;
  // 1.5 s fade (moving, shrinking encode), then 10 s of black.
  for (int i = 0; i < 90; ++i) {
    run.nowMs += 1000 / kFps;
    const auto picture = fadedPlane(static_cast<int>(run.nowMs / 16), 1.0 - (i + 1) / 90.0);
    run.watch.observeProgramLuma(run.nowMs, picture.data(), kW, kH, kW);
    run.step(i < 30 ? 2000 : 40, /*flowing=*/true);
    flagged |= run.verdict().state == "blank";
  }
  run.play(10.0, 40, /*moving=*/false, /*flowing=*/true, /*flat=*/16,
           [&](const Run& r) { flagged |= r.verdict().state == "blank"; });
  EXPECT_FALSE(flagged);
  EXPECT_EQ(run.verdict().state, "static");
}

// A sustained black Program encodes tiny and is what Program shows: never flagged.
TEST(EncodedPictureWatch, ASustainedBlackProgramNeverAlerts) {
  Run run;
  bool flagged = false;
  run.play(30.0, 30, /*moving=*/false, /*flowing=*/true, /*flat=*/16,
           [&](const Run& r) { flagged |= r.verdict().state == "blank"; });
  EXPECT_FALSE(flagged);
  EXPECT_EQ(run.verdict().state, "static");
  EXPECT_NEAR(run.verdict().programFlowRatio, 1.0, 0.01);
}

// A static slate is a real picture that encodes to very little. Never flagged.
TEST(EncodedPictureWatch, AStaticSlateThatEncodesSmallIsNeverFlagged) {
  Run run;
  run.play(5.0, 90, /*moving=*/false, /*flowing=*/true);
  const auto verdict = run.verdict();
  EXPECT_EQ(verdict.state, "static");
  EXPECT_NEAR(verdict.programChangingRatio, 0.0, 1e-9);
}

// Pictures every other frame (a 30 fps destination on a 60 Hz Program, a held
// frame now and then) are flow, not blank.
TEST(EncodedPictureWatch, PartialFlowIsNotBlank) {
  Run run;
  for (int i = 0; i < 4 * kFps; ++i) {
    run.nowMs += 1000 / kFps;
    run.step(40, /*flowing=*/i % 2 == 0);
  }
  EXPECT_EQ(run.verdict().state, "static");
}

TEST(EncodedPictureWatch, ARealEncodeIsOk) {
  Run moving;
  moving.play(4.0, 16000, /*moving=*/true, /*flowing=*/true);
  EXPECT_EQ(moving.verdict().state, "ok");
  Run slate;
  slate.play(4.0, 2500, /*moving=*/false, /*flowing=*/true);
  EXPECT_EQ(slate.verdict().state, "ok");
}

TEST(EncodedPictureWatch, TooShortAWindowIsUnknown) {
  Run run;
  run.play(1.0, 84, /*moving=*/true, /*flowing=*/false);
  EXPECT_EQ(run.verdict().state, "unknown");
}

// No flow evidence at all (a caller that cannot count): never "blank".
TEST(EncodedPictureWatch, NoFlowEvidenceIsNeverBlank) {
  EncodedPictureWatch watch;
  int64_t nowMs = 0, bytes = 0, units = 0;
  for (int i = 0; i < 4 * kFps; ++i) {
    nowMs += 1000 / kFps;
    bytes += 84;
    ++units;
    watch.observeEncodedTotals(nowMs, bytes, units);
  }
  EXPECT_EQ(watch.evaluate(nowMs, kTargetMbps, kFps).state, "unknown");
  EXPECT_LT(watch.evaluate(nowMs, kTargetMbps, kFps).programFlowRatio, 0);
}

TEST(EncodedPictureWatch, ARecoveredEncodeClearsWithinTheWindow) {
  Run run;
  run.play(4.0, 84, /*moving=*/true, /*flowing=*/false);
  ASSERT_EQ(run.verdict().state, "blank");
  run.play(4.0, 16000, /*moving=*/true, /*flowing=*/true);
  EXPECT_EQ(run.verdict().state, "ok");
}

TEST(EncodedPictureWatch, ANewRunResetsItsTotals) {
  Run run;
  run.play(4.0, 16000, /*moving=*/true, /*flowing=*/true);
  ASSERT_EQ(run.verdict().state, "ok");
  // A restarted FFmpeg run starts its counters at zero again.
  run.bytes = 0;
  run.units = 0;
  run.taken = 0;
  run.play(4.0, 84, /*moving=*/true, /*flowing=*/false);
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
      const auto picture = lumaPlane(i / 4);  // a slow pan
      watch.observeProgramLuma(nowMs, picture.data(), kW, kH, kW);
      bytes += 1500;
      ++units;
      watch.observeEncodedTotals(nowMs, bytes, units);
      watch.observeProgramFrameFlow(nowMs, units);
    }
    EXPECT_EQ(watch.evaluate(nowMs, mbps, 30).state, "ok") << mbps << " Mbps";
  }
  // An encode with no Program pictures at that bitrate is still caught.
  EncodedPictureWatch watch;
  int64_t nowMs = 0, bytes = 0, units = 0;
  for (int i = 0; i < 4 * 30; ++i) {
    nowMs += 33;
    bytes += 84;
    ++units;
    watch.observeEncodedTotals(nowMs, bytes, units);
    watch.observeProgramFrameFlow(nowMs, 0);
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
