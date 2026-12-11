// #1383 "Fit + blur": a portrait clip in a 16:9 box shows the whole clip sharp
// and centred (today's "fit" geometry) over a blurred, darkened, "fill"-framed
// copy of itself. These tests pin the portable half (compositor/FitBlur.h)
// and the CPU preview composite (fillSyntheticProgramFramePreview, the same
// function the stub compositor's render() calls), so they run on every
// platform. The D3D11 pass is judged against the same CPU reference in
// D3D11BackdropBlurTest.cpp; the Metal pass in MetalBackdropBlurTest.mm.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "BackdropBlurFixture.h"
#include "compositor/BackdropBlur.h"
#include "compositor/CompositorLayout.h"
#include "compositor/FitBlur.h"
#include "modules/Interfaces.h"
#include "modules/ProgramFramePreview.h"

namespace {

namespace compositor = corevideo::compositor;
namespace modules = corevideo::modules;

using backdrop_fixture::noGreenChecker;

modules::VideoFrame frameOf(const std::string& id, int width, int height, std::vector<uint8_t> pixels) {
  return backdrop_fixture::pixelsFrame(id, width, height, std::move(pixels));
}
modules::VideoFrame solidFrame(const std::string& id, int width, int height, uint8_t r, uint8_t g, uint8_t b) {
  return backdrop_fixture::solidFrame(id, width, height, r, g, b);
}
modules::CompositorRenderPlanLayer sourceLayer(const std::string& id, int order, compositor::LayerRect rect,
                                               const std::string& fitMode) {
  return backdrop_fixture::fitLayer(id, order, {rect.x, rect.y, rect.width, rect.height}, fitMode);
}
modules::CompositorRenderPlan planOf(std::vector<modules::CompositorRenderPlanLayer> layers) {
  return backdrop_fixture::fitPlan(std::move(layers));
}

modules::ProgramFramePreviewPixels renderCpu(const modules::CompositorRenderPlan& plan,
                                             const std::vector<modules::VideoFrame>& frames) {
  modules::ProgramFramePreviewPixels preview;
  modules::ProgramFrame frame;
  modules::fillSyntheticProgramFramePreview(preview, modules::sortCompositorRenderPlan(plan), frames, frame);
  return preview;
}

const uint8_t* px(const modules::ProgramFramePreviewPixels& p, int x, int y) {
  return p.bgra.data() + (size_t(y) * p.width + x) * 4;
}

}  // namespace

TEST(FitBlur, ModeNormalisationKeepsFitBlurAndCoercesUnknownToFill) {
  EXPECT_EQ("fit-blur", compositor::normalizeRouteFitMode("fit-blur"));
  EXPECT_EQ("fit", compositor::normalizeRouteFitMode("fit"));
  EXPECT_EQ("fill", compositor::normalizeRouteFitMode("fill"));
  EXPECT_EQ("stretch", compositor::normalizeRouteFitMode("stretch"));
  EXPECT_EQ("fill", compositor::normalizeRouteFitMode("blur"));
  EXPECT_EQ("fill", compositor::normalizeRouteFitMode(""));
  EXPECT_TRUE(compositor::isFitBlurMode("fit-blur"));
  EXPECT_FALSE(compositor::isFitBlurMode("fit"));
}

TEST(FitBlur, SharpPassUsesFitGeometry) {
  const compositor::LayerRect box{0, 0, 1920, 1080};
  const auto fit = compositor::computeSourceFraming(576, 1024, box, "fit", 1, 0, 0);
  const auto blur = compositor::computeSourceFraming(576, 1024, box, "fit-blur", 1, 0, 0);
  EXPECT_NEAR(fit.imageX, blur.imageX, 1e-4);
  EXPECT_NEAR(fit.imageW, blur.imageW, 1e-4);
  EXPECT_NEAR(fit.imageH, blur.imageH, 1e-4);
  EXPECT_TRUE(blur.hasLetterbox);
  EXPECT_NEAR(1080.f * 576.f / 1024.f, blur.imageW, 0.01f);
}

TEST(FitBlur, LayerRegionSamplesOnlyTheBox) {
  compositor::BackdropDraw draw;
  ASSERT_TRUE(compositor::resolveFitBlurDraw({0.25f, 0.25f, 0.5f, 0.5f}, 1.f, 1920, 1080, draw));
  EXPECT_EQ(480, draw.bounds.x0); EXPECT_EQ(270, draw.bounds.y0);
  EXPECT_EQ(1440, draw.bounds.x1); EXPECT_EQ(810, draw.bounds.y1);
  // Starts at the box, never padded out to its neighbours; loads stop at the box.
  EXPECT_EQ(480, draw.region.x0); EXPECT_EQ(270, draw.region.y0);
  EXPECT_EQ(1440, draw.region.clampX1); EXPECT_EQ(810, draw.region.clampY1);
  EXPECT_EQ(960, draw.region.copyWidth); EXPECT_EQ(540, draw.region.copyHeight);
  EXPECT_GE(draw.region.lowWidth * draw.kernel.downsample, 960);
  EXPECT_NEAR(compositor::kFitBlurDarken, draw.tint[3], 1e-4);
  EXPECT_NEAR(0.f, draw.tint[0], 1e-4);
  EXPECT_NEAR(0.f, draw.radiusPx, 1e-4);
  // sigma tracks the target height, so every monitor size looks the same.
  const auto expected = compositor::backdropKernel(compositor::kFitBlurSigmaOfTargetHeight * 1080);
  EXPECT_EQ(expected.downsample, draw.kernel.downsample);
  EXPECT_EQ(expected.radius, draw.kernel.radius);
  EXPECT_FALSE(compositor::resolveFitBlurDraw({0.25f, 0.25f, 0.5f, 0.5f}, 0.f, 1920, 1080, draw));
  EXPECT_FALSE(compositor::resolveFitBlurDraw({1.5f, 0.f, 0.5f, 0.5f}, 1.f, 1920, 1080, draw));
}

TEST(FitBlur, CpuReferenceNeverReadsOutsideTheBox) {
  // A green frame with a magenta box: blurring the box must stay magenta at
  // its edges (no green pulled in) and leave the green outside untouched.
  const int width = 320, height = 180;
  std::vector<uint8_t> image(size_t(width) * height * 4);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const bool inside = x >= 80 && x < 240 && y >= 45 && y < 135;
      uint8_t* p = image.data() + (size_t(y) * width + x) * 4;
      p[0] = inside ? 255 : 0; p[1] = inside ? 0 : 255; p[2] = inside ? 255 : 0; p[3] = 255;
    }
  compositor::BackdropDraw draw;
  ASSERT_TRUE(compositor::resolveFitBlurDraw({0.25f, 0.25f, 0.5f, 0.5f}, 1.f, width, height, draw));
  const auto before = image;
  compositor::backdropReference(image, width, height, draw);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const bool inside = x >= 80 && x < 240 && y >= 45 && y < 135;
      const size_t o = (size_t(y) * width + x) * 4;
      if (inside) {
        ASSERT_EQ(0, image[o + 1]) << "green leaked into the box at " << x << "," << y;
        ASSERT_LE(std::abs(166 - int(image[o + 2])), 2) << x << "," << y;  // 255 darkened by 35 %
      } else {
        ASSERT_EQ(before[o + 1], image[o + 1]) << "outside changed at " << x << "," << y;
      }
    }
}

TEST(FitBlur, CpuPreviewPortraitClipFullFrameShowsWholeClipSharpOverBlurredBars) {
  const auto clip = frameOf("media:clip", 576, 1024, noGreenChecker(576, 1024));
  const auto fitBlur = renderCpu(planOf({sourceLayer("media:clip", 0, {0, 0, 1, 1}, "fit-blur")}), {clip});
  const auto fit = renderCpu(planOf({sourceLayer("media:clip", 0, {0, 0, 1, 1}, "fit")}), {clip});
  const auto fill = renderCpu(planOf({sourceLayer("media:clip", 0, {0, 0, 1, 1}, "fill")}), {clip});
  ASSERT_EQ(320, fitBlur.width);
  ASSERT_EQ(180, fitBlur.height);
  // Fit content: 180 * 576 / 1024 = 101.25 px wide, centred (109.4 .. 210.6).
  for (int y = 0; y < fitBlur.height; ++y)
    for (int x = 112; x < 208; ++x)
      for (int c = 0; c < 4; ++c)
        ASSERT_EQ(px(fit, x, y)[c], px(fitBlur, x, y)[c]) << "centre differs from fit at " << x << "," << y;
  // The bars are the source, blurred and darkened: never fit's near-black bar
  // colour, never green, and much smoother than the same region of a fill.
  int bright = 0;
  for (int y = 0; y < fitBlur.height; ++y)
    for (const int x : {4, 50, 100, 220, 270, 315}) {
      const auto* p = px(fitBlur, x, y);
      EXPECT_EQ(0, p[1]) << x << "," << y;
      if (p[0] + p[2] > 60) ++bright;
    }
  EXPECT_EQ(bright, 6 * fitBlur.height);
  const int barsFill = std::max(backdrop_fixture::maxNeighbourStep(fill, 0, 0, 100, 180),
                                backdrop_fixture::maxNeighbourStep(fill, 220, 0, 320, 180));
  const int barsBlur = std::max(backdrop_fixture::maxNeighbourStep(fitBlur, 0, 0, 100, 180),
                                backdrop_fixture::maxNeighbourStep(fitBlur, 220, 0, 320, 180));
  EXPECT_GT(barsFill, 150);
  EXPECT_LT(barsBlur * 4, barsFill);
}

TEST(FitBlur, CpuPreviewBoxNeverPullsANeighbourIntoItsBars) {
  const auto clip = frameOf("media:clip", 576, 1024, noGreenChecker(576, 1024));
  const auto green = solidFrame("capture:green", 640, 360, 0, 255, 0);
  const auto preview = renderCpu(planOf({sourceLayer("capture:green", 0, {0, 0, 1, 1}, "fill"),
                                         sourceLayer("media:clip", 1, {0.25f, 0.25f, 0.5f, 0.5f}, "fit-blur")}),
                                 {green, clip});
  for (int y = 0; y < preview.height; ++y)
    for (int x = 0; x < preview.width; ++x) {
      const bool inside = x >= 80 && x < 240 && y >= 45 && y < 135;
      const auto* p = px(preview, x, y);
      if (inside) {
        ASSERT_EQ(0, p[1]) << "neighbour green leaked into the box at " << x << "," << y;
        ASSERT_GT(p[0] + p[2], 60) << "box pixel is black at " << x << "," << y;
      } else {
        ASSERT_EQ(255, p[1]) << "outside the box changed at " << x << "," << y;
      }
    }
}

TEST(FitBlur, CpuPreviewMatchingAspectIsPixelIdenticalToFillAndFit) {
  const auto clip = frameOf("media:wide", 640, 360, noGreenChecker(640, 360, 20));
  const auto fitBlur = renderCpu(planOf({sourceLayer("media:wide", 0, {0, 0, 1, 1}, "fit-blur")}), {clip});
  const auto fill = renderCpu(planOf({sourceLayer("media:wide", 0, {0, 0, 1, 1}, "fill")}), {clip});
  const auto fit = renderCpu(planOf({sourceLayer("media:wide", 0, {0, 0, 1, 1}, "fit")}), {clip});
  EXPECT_EQ(fill.bgra, fitBlur.bgra);
  EXPECT_EQ(fit.bgra, fitBlur.bgra);
}

TEST(FitBlur, CpuPreviewWithoutPixelsDrawsFitBarsNotABlur) {
  // A slate (no frame yet) has nothing to blur: it frames like fit.
  const auto fitBlur = renderCpu(planOf({sourceLayer("media:clip", 0, {0, 0, 1, 1}, "fit-blur")}), {});
  const auto fit = renderCpu(planOf({sourceLayer("media:clip", 0, {0, 0, 1, 1}, "fit")}), {});
  EXPECT_EQ(fit.bgra, fitBlur.bgra);
}
