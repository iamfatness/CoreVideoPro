// #1420 focus pull: the portable half of the per-run blur pass
// (compositor/FocusBlur.h). The D3D11 and Metal passes are judged against
// focusBlurReference, so these tests pin what that reference means: an
// alpha-preserving (premultiplied, four-channel) blur of the run's own atlas
// slice only, with the backdrop kernel plan.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "compositor/BackdropBlur.h"
#include "compositor/CompositorLayout.h"
#include "compositor/FocusBlur.h"
#include "graphics/GraphicsMotion.h"

namespace {

namespace compositor = corevideo::compositor;
namespace graphics = corevideo::graphics;

struct Bgra { uint8_t b, g, r, a; };

struct Image {
  int width = 0, height = 0;
  std::vector<uint8_t> pixels;
  Image(int w, int h, Bgra fill) : width(w), height(h), pixels(size_t(w) * h * 4) {
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) set(x, y, fill);
  }
  void set(int x, int y, Bgra p) {
    const size_t o = (size_t(y) * width + x) * 4;
    pixels[o] = p.b; pixels[o + 1] = p.g; pixels[o + 2] = p.r; pixels[o + 3] = p.a;
  }
  void fill(int x0, int y0, int x1, int y1, Bgra p) {
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) set(x, y, p);
  }
  Bgra at(int x, int y) const {
    const size_t o = (size_t(y) * width + x) * 4;
    return {pixels[o], pixels[o + 1], pixels[o + 2], pixels[o + 3]};
  }
};

constexpr Bgra kClear{0, 0, 0, 0}, kWhite{255, 255, 255, 255}, kRed{0, 0, 255, 255}, kBlack{0, 0, 0, 255};

// A one-run layout whose drawing is drawingWidth x drawingHeight units and
// whose atlas holds `slices` (the run under test is `run`).
graphics::GraphicsRunLayout layoutOf(double drawingWidth, double drawingHeight,
                                     std::vector<graphics::GraphicsAtlasSlice> slices, int atlasWidth, int atlasHeight) {
  graphics::GraphicsRunLayout layout;
  layout.width = drawingWidth;
  layout.height = drawingHeight;
  layout.slices = std::move(slices);
  layout.runs.resize(layout.slices.size());
  for (auto& run : layout.runs) run.source = {0, 0, drawingWidth, drawingHeight};
  layout.atlasWidth = atlasWidth;
  layout.atlasHeight = atlasHeight;
  return layout;
}

graphics::GraphicsRunPlacement placementOf(double width, double height, double blurPx) {
  graphics::GraphicsRunPlacement placement;
  placement.destination = {0, 0, width, height};
  placement.blurPx = blurPx;
  return placement;
}

const compositor::LayerRect kWhole{0.f, 0.f, 1.f, 1.f};
const float kNoEdge[4]{};

}  // namespace

TEST(FocusBlur, RegionNeverReadsOutsideTheSlice) {
  // Three slices stacked with the atlas's 2 px gutter: solid red above and
  // below the run's slice (y 40..81), which is a white block on transparent.
  // The slice is 41 px tall, not a multiple of the downsample (4), so the last
  // low-resolution row spans y 80..83: without the clamp it reads the gutter
  // and the red slice below.
  Image atlas(64, 103, kClear);
  atlas.fill(0, 0, 64, 38, kRed);
  atlas.fill(0, 83, 64, 103, kRed);
  atlas.fill(16, 50, 48, 70, kWhite);
  const auto layout = layoutOf(64, 41, {{0, 0, 64, 38}, {0, 40, 64, 41}, {0, 83, 64, 20}}, 64, 103);
  compositor::FocusBlurDraw draw;
  ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 1, placementOf(64, 41, 24), kWhole, kWhole, 1.f, kNoEdge,
                                               64, 41, draw));
  ASSERT_EQ(4, draw.kernel.downsample);
  EXPECT_EQ(11, draw.region.lowHeight);
  EXPECT_EQ(40, draw.region.y0);
  EXPECT_EQ(81, draw.region.clampY1);
  EXPECT_EQ(64, draw.region.clampX1);
  const auto blurred = [&](const compositor::FocusBlurDraw& d) {
    Image target(64, 41, kBlack);
    compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, target.pixels, 64, 41, d);
    return target;
  };
  const auto target = blurred(draw);
  int lit = 0;
  for (int y = 0; y < 41; ++y) {
    for (int x = 0; x < 64; ++x) {
      const auto p = target.at(x, y);
      EXPECT_EQ(p.r, p.g) << x << "," << y << " red leaked in";
      EXPECT_EQ(p.r, p.b) << x << "," << y;
      if (p.g > 0) ++lit;
    }
  }
  EXPECT_GT(lit, 64 * 41 / 2) << "the white block blurred out across the slice";
  // Control: ONLY the clamp removed (loads limited by the atlas instead) reads the red slice below.
  auto unclamped = draw;
  unclamped.region.clampY1 = atlas.height;
  const auto leaked = blurred(unclamped);
  int red = 0;
  for (int y = 0; y < 41; ++y) for (int x = 0; x < 64; ++x) red += leaked.at(x, y).r > leaked.at(x, y).g ? 1 : 0;
  EXPECT_GT(red, 0) << "the check above can see a leak";
}

TEST(FocusBlur, ASubPixelBlurDrawsSharp) {
  // Controller ruling T6-small: below 1.5 drawing px the pass is skipped and the run draws sharp.
  EXPECT_EQ(1.5, compositor::kFocusBlurMinBlurPx);
  const auto layout = layoutOf(64, 40, {{0, 0, 64, 40}}, 64, 40);
  compositor::FocusBlurDraw draw;
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 1.49), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 0.1), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
  EXPECT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 1.5), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
  EXPECT_FALSE(compositor::focusBlurRuns(1.49));
  EXPECT_TRUE(compositor::focusBlurRuns(1.5));
  EXPECT_FALSE(compositor::focusBlurRuns(std::nan("")));
}

TEST(FocusBlur, ZeroBlurResolvesNothing) {
  const auto layout = layoutOf(64, 40, {{0, 0, 64, 40}}, 64, 40);
  compositor::FocusBlurDraw draw;
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 0), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, -3), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 6), kWhole, kWhole, 0.f, kNoEdge, 64, 40, draw));
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 1, placementOf(64, 40, 6), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 6), {1.2f, 0.f, .5f, 1.f}, kWhole, 1.f,
                                                kNoEdge, 64, 40, draw)) << "off screen";
  EXPECT_FALSE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 6), kWhole, {0.f, 0.f, 0.f, 1.f}, 1.f,
                                                kNoEdge, 64, 40, draw)) << "scissored away";
  EXPECT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 40, 6), kWhole, kWhole, 1.f, kNoEdge, 64, 40, draw));
}

TEST(FocusBlur, BoundsAreDestinationScissorAndTarget) {
  const auto layout = layoutOf(100, 50, {{0, 0, 100, 50}}, 100, 50);
  compositor::FocusBlurDraw draw;
  const float edge[4]{1.f, 0.f, 30.f, .125f};
  ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(100, 50, 8), {.125f, .25f, .5f, .5f},
                                               {0.f, .375f, .375f, 1.f}, 2.f, edge, 200, 100, draw));
  EXPECT_NEAR(25.f, draw.destination[0], 1e-4f);
  EXPECT_NEAR(25.f, draw.destination[1], 1e-4f);
  EXPECT_NEAR(125.f, draw.destination[2], 1e-4f);
  EXPECT_NEAR(75.f, draw.destination[3], 1e-4f);
  // Exact binary fractions: x 25..75 (scissor), y 37.5 rounded out to 37 .. 75 (destination).
  EXPECT_EQ(25, draw.bounds.x0);
  EXPECT_EQ(37, draw.bounds.y0);
  EXPECT_EQ(75, draw.bounds.x1);
  EXPECT_EQ(75, draw.bounds.y1);
  EXPECT_EQ(1.f, draw.opacity) << "clamped";
  EXPECT_EQ(30.f, draw.revealEdge[2]);
  // The slice is 100 atlas px over a 100-unit destination: sigma 4 atlas px.
  EXPECT_EQ(compositor::backdropKernel(4.0).downsample, draw.kernel.downsample);
  EXPECT_EQ(compositor::backdropKernel(4.0).radius, draw.kernel.radius);
  const auto c = compositor::focusBlurConstants(draw, 1, 0);
  EXPECT_EQ(0, c.source[0]);
  EXPECT_EQ(0, c.source[1]);
  EXPECT_EQ(99, c.source[2]);
  EXPECT_EQ(49, c.source[3]);
  EXPECT_EQ(draw.region.lowWidth, c.low[0]);
  EXPECT_EQ(draw.region.lowHeight, c.low[1]);
  EXPECT_EQ(draw.kernel.downsample, c.low[2]);
  EXPECT_EQ(draw.kernel.radius, c.low[3]);
  EXPECT_EQ(1, c.step[0]);
  EXPECT_EQ(0, c.step[1]);
  EXPECT_EQ(draw.kernel.weights[0], c.weights[0]);
  EXPECT_EQ(125.f, c.destination[2]);
  EXPECT_EQ(.125f, c.revealEdge[3]);
  EXPECT_EQ(1.f, c.place[0]);
}

TEST(FocusBlur, BlurPxIsDrawingUnitsSoAParentScaleIsNotCountedTwice) {
  // A 100-unit run rastered at atlas scale 2 (200 px slice) drawn 125 units
  // wide (a parent push of 1.25): blurPx 10 drawing units is 8 atlas px sigma
  // (10 / 2 x 200 / 125), not 10 (10 / 2 x 200 / 100).
  auto layout = layoutOf(200, 100, {{0, 0, 200, 80}}, 200, 80);
  layout.runs[0].source = {0, 0, 100, 40};
  auto placement = placementOf(125, 50, 10);
  compositor::FocusBlurDraw draw;
  ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placement, {0.f, 0.f, .625f, .5f}, kWhole, 1.f, kNoEdge,
                                               400, 200, draw));
  const auto expected = compositor::backdropKernel(5.0 * 200.0 / 125.0);
  ASSERT_NE(compositor::backdropKernel(10.0).radius, expected.radius) << "the check can tell them apart";
  EXPECT_EQ(expected.downsample, draw.kernel.downsample);
  EXPECT_EQ(expected.radius, draw.kernel.radius);
  EXPECT_EQ(expected.weights[1], draw.kernel.weights[1]);
}

TEST(FocusBlur, TransparentTextStaysTransparentAwayFromTheGlyphs) {
  // Controller ruling 4: the run blur keeps alpha. A white glyph on a
  // transparent slice, blurred over mid grey, only ever lightens the grey near
  // the glyph and leaves it untouched further away: no dark box, no halo.
  Image atlas(96, 48, kClear);
  atlas.fill(44, 20, 52, 28, kWhite);
  const auto layout = layoutOf(96, 48, {{0, 0, 96, 48}}, 96, 48);
  compositor::FocusBlurDraw draw;
  ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(96, 48, 8), kWhole, kWhole, 1.f, kNoEdge,
                                               96, 48, draw));
  constexpr Bgra kGrey{128, 128, 128, 255};
  Image target(96, 48, kGrey);
  compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, target.pixels, 96, 48, draw);
  for (int y = 0; y < 48; ++y) {
    for (int x = 0; x < 96; ++x) {
      const auto p = target.at(x, y);
      EXPECT_EQ(255, p.a) << x << "," << y;
      EXPECT_EQ(p.r, p.g) << x << "," << y;
      EXPECT_EQ(p.r, p.b) << x << "," << y;
      EXPECT_GE(p.r, 128) << x << "," << y << " darkened: the blur drew opaque surroundings";
      if (x < 20 || x >= 76) EXPECT_EQ(128, p.r) << x << "," << y << " far from the glyph";
    }
  }
  EXPECT_GT(target.at(48, 24).r, 160) << "the glyph still shows, blurred";
  EXPECT_LT(target.at(48, 24).r, 255) << "and is spread, not sharp";
  EXPECT_GT(target.at(38, 24).r, 128) << "the blur spreads past the glyph edge";
}

TEST(FocusBlur, DownsampleGrowsSoTheLowSigmaStaysBoundedAndTheEdgeIsGaussian) {
  // Ruling 21: the plan picks the smallest power-of-two downsample (>= 2) that
  // keeps the low-resolution sigma within kBackdropMaxLowSigma, so the tap
  // radius never needs more than 12, and the result is still the Gaussian asked for.
  struct Case { double blurPx, atlasScale; int downsample, radius; };
  const Case cases[] = {{2, 1, 2, 2}, {8, 1, 2, 6}, {12, 2, 4, 9}, {24, 1, 4, 9}, {24, 2, 8, 9}};
  for (const auto& k : cases) {
    const int slice = int(100 * k.atlasScale);
    const auto layout = layoutOf(100, 20, {{0, 0, slice, int(20 * k.atlasScale)}}, slice, int(20 * k.atlasScale));
    compositor::FocusBlurDraw draw;
    ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(100, 20, k.blurPx), kWhole, kWhole, 1.f,
                                                 kNoEdge, 100, 20, draw));
    const double sigma = k.blurPx / 2 * k.atlasScale;
    EXPECT_EQ(k.downsample, draw.kernel.downsample) << k.blurPx << "@" << k.atlasScale;
    EXPECT_LE(sigma / draw.kernel.downsample, compositor::kBackdropMaxLowSigma);
    EXPECT_TRUE(draw.kernel.downsample == 2 || sigma / (draw.kernel.downsample / 2) > compositor::kBackdropMaxLowSigma)
        << "the smallest such downsample";
    EXPECT_EQ(k.radius, draw.kernel.radius) << k.blurPx << "@" << k.atlasScale;
    EXPECT_LE(draw.kernel.radius, compositor::kBackdropMaxRadius);
  }
  // blurPx 24 at atlas scale 2: a sharp white/transparent step across a
  // 256 px slice drawn 128 px wide over black is a Gaussian edge of sigma 12
  // target px: white fraction Phi((64 - x) / 12).
  Image atlas(256, 32, kClear);
  atlas.fill(0, 0, 128, 32, kWhite);
  auto layout = layoutOf(128, 16, {{0, 0, 256, 32}}, 256, 32);
  compositor::FocusBlurDraw draw;
  ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(128, 16, 24), kWhole, kWhole, 1.f, kNoEdge,
                                               128, 16, draw));
  EXPECT_EQ(8, draw.kernel.downsample);
  Image target(128, 16, kBlack);
  compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, target.pixels, 128, 16, draw);
  int worst = 0;
  for (int x = 0; x < 128; ++x) {
    const double phi = 0.5 * std::erfc(((x + 0.5) - 64.0) / (12.0 * std::sqrt(2.0)));
    const int expected = int(std::lround(phi * 255));
    worst = std::max(worst, std::abs(int(target.at(x, 8).g) - expected));
  }
  EXPECT_LE(worst, 6) << "worst level difference from the analytic Gaussian edge";
  // The same pixels at sigma 6 are far from it: the check can tell blurs apart.
  int apart = 0;
  for (int x = 0; x < 128; ++x) {
    const double phi = 0.5 * std::erfc(((x + 0.5) - 64.0) / (6.0 * std::sqrt(2.0)));
    apart = std::max(apart, std::abs(int(target.at(x, 8).g) - int(std::lround(phi * 255))));
  }
  EXPECT_GT(apart, 20);
}

TEST(FocusBlur, OpacityAndRevealEdgeScaleThePremultipliedResult) {
  Image atlas(64, 32, kWhite);
  const auto layout = layoutOf(64, 32, {{0, 0, 64, 32}}, 64, 32);
  // Feather: coverage (40 - x) / 16, so 1 left of x 24 and 0 right of x 40.
  const float edge[4]{1.f, 0.f, 40.f, 1.f / 16.f};
  compositor::FocusBlurDraw draw;
  ASSERT_TRUE(compositor::resolveFocusBlurDraw(layout, 0, placementOf(64, 32, 6), kWhole, kWhole, .5f, edge, 64, 32, draw));
  Image target(64, 32, kBlack);
  compositor::focusBlurReference(atlas.pixels, atlas.width, atlas.height, target.pixels, 64, 32, draw);
  EXPECT_NEAR(128, target.at(10, 16).g, 1) << "half opacity white over black";
  EXPECT_EQ(255, target.at(10, 16).a);
  EXPECT_NEAR(60, target.at(32, 16).g, 1) << "7.5 / 16 of the way into the feather, at half opacity";
  EXPECT_EQ(0, target.at(50, 16).g) << "past the reveal's lead";
}
