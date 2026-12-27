// #1640: above 1080p the Program buffer runs at least 3 frames (modules/ProgramBufferDepth.h).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/ProgramBufferDepth.h"

using corevideo::modules::canvasAboveHd;
using corevideo::modules::effectiveProgramBufferFrames;

TEST(ProgramBufferDepth, FourKWithTwoFramesRunsThree) {
  EXPECT_EQ(effectiveProgramBufferFrames(2, 3840, 2160), 3);
}

TEST(ProgramBufferDepth, TenEightyKeepsTheSetting) {
  EXPECT_EQ(effectiveProgramBufferFrames(2, 1920, 1080), 2);
  EXPECT_EQ(effectiveProgramBufferFrames(3, 1920, 1080), 3);
  EXPECT_EQ(effectiveProgramBufferFrames(2, 1280, 720), 2);
}

TEST(ProgramBufferDepth, AboveTenEightyIsAtLeastThree) {
  EXPECT_EQ(effectiveProgramBufferFrames(2, 2560, 1440), 3);
  EXPECT_EQ(effectiveProgramBufferFrames(3, 3840, 2160), 3);
  // Either axis above 1920x1080 counts (a wide or a tall canvas).
  EXPECT_TRUE(canvasAboveHd(2560, 1080));
  EXPECT_TRUE(canvasAboveHd(1080, 1920));
  EXPECT_FALSE(canvasAboveHd(1920, 1080));
  EXPECT_EQ(effectiveProgramBufferFrames(2, 1080, 1920), 3);
}

TEST(ProgramBufferDepth, AnyOtherSettingNormalizesToThree) {
  EXPECT_EQ(effectiveProgramBufferFrames(0, 1920, 1080), 3);
  EXPECT_EQ(effectiveProgramBufferFrames(5, 1920, 1080), 3);
}
