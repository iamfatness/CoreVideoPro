// #1452: every output converts R'G'B' -> Y'CbCr with Rec.709 limited range.
// The RP 219 HD bars, built as full-range R'G'B' on the canvas (75 % = 191,
// 100 % = 255, 40 % grey = 102, 15 % grey = 38), must land on the SMPTE RP 219
// 8-bit code values within +-1 through every CPU converter that feeds an output.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "modules/Bt709Limited.h"
#include "modules/NdiPixelConvert.h"
#include "modules/VideoColourTags.h"
#include "modules/VirtualCameraFrame.h"

namespace bt709 = corevideo::modules::bt709;

namespace {

struct Bar {
  const char* name;
  int r, g, b;
  int y, cb, cr;  // SMPTE RP 219 8-bit Rec.709 code values
};

// RP 219 table values (the same targets scripts/qa/bars-tone-e2e.mjs judges).
const Bar kBars[] = {
    {"gray40", 102, 102, 102, 104, 128, 128},  {"white75", 191, 191, 191, 180, 128, 128},
    {"yellow75", 191, 191, 0, 168, 44, 136},   {"cyan75", 0, 191, 191, 145, 147, 44},
    {"green75", 0, 191, 0, 134, 63, 52},       {"magenta75", 191, 0, 191, 63, 193, 204},
    {"red75", 191, 0, 0, 51, 109, 212},        {"blue75", 0, 0, 191, 28, 212, 120},
    {"cyan100", 0, 255, 255, 188, 154, 16},    {"blue100", 0, 0, 255, 32, 240, 118},
    {"yellow100", 255, 255, 0, 219, 16, 138},  {"red100", 255, 0, 0, 63, 102, 240},
    {"gray15", 38, 38, 38, 49, 128, 128},      {"black0", 0, 0, 0, 16, 128, 128},
    {"white100", 255, 255, 255, 235, 128, 128},
};

std::vector<std::uint8_t> solidBgra(int w, int h, int r, int g, int b) {
  std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * h * 4);
  for (std::size_t i = 0; i < px.size(); i += 4) {
    px[i] = static_cast<std::uint8_t>(b);
    px[i + 1] = static_cast<std::uint8_t>(g);
    px[i + 2] = static_cast<std::uint8_t>(r);
    px[i + 3] = 255;
  }
  return px;
}

}  // namespace

// RP 219's 8-bit table comes from an exact 75 % (191.25) and 10-bit rounding; an
// 8-bit canvas carries 191, so e.g. green 75 % is 133.3 here and 134 in the table.
TEST(Bt709Limited, ReferenceMatchesRp219WithinOneCode) {
  for (const auto& bar : kBars) {
    const auto ref = bt709::referenceFromRgb8(bar.r, bar.g, bar.b);
    EXPECT_NEAR(ref.y, bar.y, 1.0) << bar.name;
    EXPECT_NEAR(ref.cb, bar.cb, 1.0) << bar.name;
    EXPECT_NEAR(ref.cr, bar.cr, 1.0) << bar.name;
  }
}

TEST(Bt709Limited, FixedPointIsTheRoundedReferenceForEveryPrimaryRamp) {
  // Every grey, and every single-channel / two-channel ramp: the integer form
  // is the reference rounded, never more than one code away.
  int worst = 0;
  for (int v = 0; v <= 255; ++v) {
    const int rgbs[][3] = {{v, v, v}, {v, 0, 0}, {0, v, 0}, {0, 0, v}, {v, v, 0}, {0, v, v}, {v, 0, v},
                           {255, v, 0}, {0, 255, v}, {v, 0, 255}};
    for (const auto& c : rgbs) {
      const auto ref = bt709::referenceFromRgb8(c[0], c[1], c[2]);
      worst = std::max(worst, std::abs(bt709::luma(c[0], c[1], c[2]) - static_cast<int>(std::lround(ref.y))));
      worst = std::max(worst, std::abs(bt709::cb(c[0], c[1], c[2]) - static_cast<int>(std::lround(ref.cb))));
      worst = std::max(worst, std::abs(bt709::cr(c[0], c[1], c[2]) - static_cast<int>(std::lround(ref.cr))));
    }
  }
  EXPECT_LE(worst, 1);
}

TEST(Bt709Limited, LimitedRangeEndpointsAndNeutralGreys) {
  EXPECT_EQ(bt709::luma(0, 0, 0), 16);
  EXPECT_EQ(bt709::luma(255, 255, 255), 235);
  for (int v = 0; v <= 255; ++v) {
    EXPECT_EQ(bt709::cb(v, v, v), 128) << v;
    EXPECT_EQ(bt709::cr(v, v, v), 128) << v;
  }
  EXPECT_EQ(bt709::cb(0, 0, 255), 240);   // Cb max
  EXPECT_EQ(bt709::cr(255, 0, 0), 240);   // Cr max
  EXPECT_EQ(bt709::cb(255, 255, 0), 16);  // Cb min
  EXPECT_EQ(bt709::cr(0, 255, 255), 16);  // Cr min
}

TEST(Bt709Limited, FixedPointHitsEveryRp219Bar) {
  for (const auto& bar : kBars) {
    EXPECT_NEAR(bt709::luma(bar.r, bar.g, bar.b), bar.y, 1) << bar.name;
    EXPECT_NEAR(bt709::cb(bar.r, bar.g, bar.b), bar.cb, 1) << bar.name;
    EXPECT_NEAR(bt709::cr(bar.r, bar.g, bar.b), bar.cr, 1) << bar.name;
  }
}

TEST(Bt709Limited, IsNotBt601) {
  // The #1452 regression guard: yellow 75 % under BT.601 is 161/44/142.
  EXPECT_EQ(bt709::luma(191, 191, 0), 168);
  EXPECT_EQ(bt709::luma(0, 191, 0), 133);  // RP 219 134 (see above); BT.601 would be 112
}

// The CPU NV12 converter (virtual-camera fallback, Mac oracle, compose path).
TEST(Bt709Limited, Nv12ConverterHitsEveryRp219Bar) {
  for (const auto& bar : kBars) {
    const auto px = solidBgra(4, 4, bar.r, bar.g, bar.b);
    std::vector<std::uint8_t> nv12;
    ASSERT_TRUE(corevideo::modules::convertBgraToNv12(px.data(), 4, 4, nv12));
    EXPECT_NEAR(nv12[0], bar.y, 1) << bar.name;
    EXPECT_NEAR(nv12[16], bar.cb, 1) << bar.name;
    EXPECT_NEAR(nv12[17], bar.cr, 1) << bar.name;
  }
}

// The NDI CPU fallback (BGRA -> UYVY, used when no NV12 tap exists).
TEST(Bt709Limited, UyvyConverterHitsEveryRp219Bar) {
  for (const auto& bar : kBars) {
    const auto px = solidBgra(4, 2, bar.r, bar.g, bar.b);
    std::vector<std::uint8_t> uyvy;
    corevideo::modules::convertBgraToUyvy(px.data(), 4, 2, uyvy);
    ASSERT_EQ(uyvy.size(), 16u);
    EXPECT_NEAR(uyvy[0], bar.cb, 1) << bar.name;
    EXPECT_NEAR(uyvy[1], bar.y, 1) << bar.name;
    EXPECT_NEAR(uyvy[2], bar.cr, 1) << bar.name;
    EXPECT_NEAR(uyvy[3], bar.y, 1) << bar.name;
  }
}

// What each file / stream / camera SAYS it is.
TEST(VideoColourTags, ProgramOutputsSayBt709Limited) {
  const auto tags = corevideo::modules::programOutputColourTags();
  EXPECT_EQ(tags.matrix, corevideo::modules::ColourMatrix::Bt709);
  EXPECT_FALSE(tags.fullRange);
  EXPECT_STREQ(corevideo::modules::ffmpegColourRange(tags), "tv");
  EXPECT_STREQ(corevideo::modules::ffmpegColourSpace(tags), "bt709");
}

TEST(VideoColourTags, IsoI420SaysWhatTheSourceDelivered) {
  using corevideo::modules::ColourMatrix;
  using corevideo::modules::isoI420ColourTags;
  // Zoom raw I420 reaches the core full-range BT.709 (requested BT709_F; the
  // engine expands any frame the SDK delivers limited). It is passed through,
  // so the ISO says so, not the Program's limited range.
  const auto zoom = isoI420ColourTags(true, false);
  EXPECT_EQ(zoom.matrix, ColourMatrix::Bt709);
  EXPECT_TRUE(zoom.fullRange);
  const auto sdCamera = isoI420ColourTags(false, true);
  EXPECT_EQ(sdCamera.matrix, ColourMatrix::Bt601);
  EXPECT_FALSE(sdCamera.fullRange);
  EXPECT_STREQ(corevideo::modules::ffmpegColourSpace(sdCamera), "smpte170m");
}
