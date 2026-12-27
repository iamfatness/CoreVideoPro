// #1670: a clip on the software (FFmpeg) path decodes at its own size, capped
// at the canvas, never at a fixed 1920x1080 (modules/MediaSoftwareDecodeSize.h).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/MediaSoftwareDecodeSize.h"

using corevideo::modules::MediaSoftwareDecodeSize;
using corevideo::modules::mediaDisplaySize;
using corevideo::modules::mediaSoftwareDecodeFilter;
using corevideo::modules::mediaSoftwareDecodeSize;

// The defect: the owner's 4K ProRes background on a 4K canvas decoded at
// 1080p and was upscaled 2x.
TEST(MediaSoftwareDecodeSize, AFourKClipOnAFourKCanvasDecodesAtFourK) {
  EXPECT_EQ(mediaSoftwareDecodeSize(3840, 2160, 3840, 2160), (MediaSoftwareDecodeSize{3840, 2160, false}));
  // Always an explicit scale, a no-op here: the pipe's frame size is guaranteed.
  EXPECT_EQ(mediaSoftwareDecodeFilter({3840, 2160, false}), "scale=3840:2160");
}

TEST(MediaSoftwareDecodeSize, AClipLargerThanTheCanvasIsCappedAtTheCanvas) {
  EXPECT_EQ(mediaSoftwareDecodeSize(3840, 2160, 1920, 1080), (MediaSoftwareDecodeSize{1920, 1080, false}));
  EXPECT_EQ(mediaSoftwareDecodeFilter({1920, 1080, false}), "scale=1920:1080");
}

// Never padded up: a 720p clip on a 1080p canvas stays 720p (the compositor
// scales it into its box, as it does any source).
TEST(MediaSoftwareDecodeSize, AClipSmallerThanTheCanvasKeepsItsOwnSize) {
  EXPECT_EQ(mediaSoftwareDecodeSize(1280, 720, 1920, 1080), (MediaSoftwareDecodeSize{1280, 720, false}));
  EXPECT_EQ(mediaSoftwareDecodeSize(640, 360, 3840, 2160), (MediaSoftwareDecodeSize{640, 360, false}));
  EXPECT_EQ(mediaSoftwareDecodeFilter({1280, 720, false}), "scale=1280:720");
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
  EXPECT_EQ(mediaSoftwareDecodeFilter({3840, 2160, true}),
            "scale=3840:2160:force_original_aspect_ratio=decrease,pad=3840:2160:(ow-iw)/2:(oh-ih)/2:black,"
            "scale=3840:2160");
}

// Before the shell's first set-output-profile the core's canvas is 1920x1080.
TEST(MediaSoftwareDecodeSize, NoCanvasYetMeansTheCoresDefaultCanvas) {
  EXPECT_EQ(mediaSoftwareDecodeSize(3840, 2160, 0, 0), (MediaSoftwareDecodeSize{1920, 1080, false}));
  EXPECT_EQ(mediaSoftwareDecodeSize(0, 0, 0, 0), (MediaSoftwareDecodeSize{1920, 1080, true}));
}

// #1670 review: a portrait phone clip stored landscape (90/270 degrees) is
// decoded rotated by FFmpeg, so its decode size is computed from the display
// size, not the coded size (else H x W frames would be read as W x H).
TEST(MediaSoftwareDecodeSize, AQuarterTurnClipUsesItsDisplaySize) {
  int w = 0, h = 0;
  mediaDisplaySize(3840, 2160, 90, w, h);
  EXPECT_EQ(w, 2160);
  EXPECT_EQ(h, 3840);
  EXPECT_EQ(mediaSoftwareDecodeSize(w, h, 1920, 1080), (MediaSoftwareDecodeSize{608, 1080, false}));
  mediaDisplaySize(3840, 2160, 270, w, h);
  EXPECT_EQ(w, 2160);
  mediaDisplaySize(3840, 2160, 180, w, h);
  EXPECT_EQ(w, 3840);
  EXPECT_EQ(h, 2160);
}
