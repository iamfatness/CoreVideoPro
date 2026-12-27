// #1670: a clip on the software (FFmpeg) path decodes at its own size, capped
// at the canvas, never at a fixed 1920x1080 (modules/MediaSoftwareDecodeSize.h).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/MediaSoftwareDecodeSize.h"

using corevideo::modules::MediaSoftwareDecodeSize;
using corevideo::modules::mediaSoftwareDecodeFilter;
using corevideo::modules::mediaSoftwareDecodeSize;

// The defect: the owner's 4K ProRes background on a 4K canvas decoded at
// 1080p and was upscaled 2x.
TEST(MediaSoftwareDecodeSize, AFourKClipOnAFourKCanvasDecodesAtFourK) {
  EXPECT_EQ(mediaSoftwareDecodeSize(3840, 2160, 3840, 2160), (MediaSoftwareDecodeSize{3840, 2160, false}));
  EXPECT_EQ(mediaSoftwareDecodeFilter({3840, 2160, false}, 3840, 2160), "");
}

TEST(MediaSoftwareDecodeSize, AClipLargerThanTheCanvasIsCappedAtTheCanvas) {
  EXPECT_EQ(mediaSoftwareDecodeSize(3840, 2160, 1920, 1080), (MediaSoftwareDecodeSize{1920, 1080, false}));
  EXPECT_EQ(mediaSoftwareDecodeFilter({1920, 1080, false}, 3840, 2160), "scale=1920:1080");
}

// Never padded up: a 720p clip on a 1080p canvas stays 720p (the compositor
// scales it into its box, as it does any source).
TEST(MediaSoftwareDecodeSize, AClipSmallerThanTheCanvasKeepsItsOwnSize) {
  EXPECT_EQ(mediaSoftwareDecodeSize(1280, 720, 1920, 1080), (MediaSoftwareDecodeSize{1280, 720, false}));
  EXPECT_EQ(mediaSoftwareDecodeSize(640, 360, 3840, 2160), (MediaSoftwareDecodeSize{640, 360, false}));
  EXPECT_EQ(mediaSoftwareDecodeFilter({1280, 720, false}, 1280, 720), "");
}

// Another shape than the canvas: scaled to fit inside it, aspect kept, never
// stretched to the canvas.
TEST(MediaSoftwareDecodeSize, AnotherShapeFitsInsideTheCanvasKeepingItsAspect) {
  // DCI 4K (wider than 16:9) on a 1080p canvas: the width fills it.
  EXPECT_EQ(mediaSoftwareDecodeSize(4096, 2160, 1920, 1080), (MediaSoftwareDecodeSize{1920, 1013, false}));
  // A portrait 4K phone clip on a 1080p canvas: the height fills it.
  EXPECT_EQ(mediaSoftwareDecodeSize(2160, 3840, 1920, 1080), (MediaSoftwareDecodeSize{608, 1080, false}));
  // Only one axis over the canvas still caps.
  EXPECT_EQ(mediaSoftwareDecodeSize(1920, 1200, 1920, 1080), (MediaSoftwareDecodeSize{1728, 1080, false}));
  // A degenerate sliver never rounds to zero.
  EXPECT_EQ(mediaSoftwareDecodeSize(100000, 1, 1920, 1080), (MediaSoftwareDecodeSize{1920, 1, false}));
}

// The container gave no size: the canvas, fitted and padded (the decoder must
// know its frame size before the first byte arrives on the pipe).
TEST(MediaSoftwareDecodeSize, AnUnknownSizeIsFittedAndPaddedToTheCanvas) {
  EXPECT_EQ(mediaSoftwareDecodeSize(0, 0, 3840, 2160), (MediaSoftwareDecodeSize{3840, 2160, true}));
  EXPECT_EQ(mediaSoftwareDecodeFilter({3840, 2160, true}, 0, 0),
            "scale=3840:2160:force_original_aspect_ratio=decrease,pad=3840:2160:(ow-iw)/2:(oh-ih)/2:black");
}

// Before the shell's first set-output-profile the core's canvas is 1920x1080.
TEST(MediaSoftwareDecodeSize, NoCanvasYetMeansTheCoresDefaultCanvas) {
  EXPECT_EQ(mediaSoftwareDecodeSize(3840, 2160, 0, 0), (MediaSoftwareDecodeSize{1920, 1080, false}));
  EXPECT_EQ(mediaSoftwareDecodeSize(0, 0, 0, 0), (MediaSoftwareDecodeSize{1920, 1080, true}));
}
