#include "compositor/OutputWatermark.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "compositor/TrialWatermarkImage.generated.h"
#include "modules/Bt709Limited.h"

namespace corevideo::compositor {

static_assert(sizeof(kTrialWatermarkBgraPremultiplied) ==
                  static_cast<size_t>(kTrialWatermarkWidth) * kTrialWatermarkHeight * 4,
              "TrialWatermarkImage.generated.h: pixel count does not match its size");

std::shared_ptr<const WatermarkImage> trialWatermarkImage() {
  static const std::shared_ptr<const WatermarkImage> image = std::make_shared<const WatermarkImage>(WatermarkImage{
      kTrialWatermarkWidth, kTrialWatermarkHeight,
      std::vector<std::uint8_t>(std::begin(kTrialWatermarkBgraPremultiplied), std::end(kTrialWatermarkBgraPremultiplied))});
  return image;
}

namespace {

int evenDown(long value) { return static_cast<int>(value & ~1L); }

// One premultiplied texel, channels in 0..255 as doubles: b, g, r, a.
using Texel = std::array<double, 4>;

// Bilinear sample of the image for rect pixel (i, j): texel centres aligned
// (the same mapping as a GPU linear sampler drawing the image into the rect),
// clamped at the image edge. Premultiplied texels interpolate correctly.
Texel sample(const WatermarkImage& image, const WatermarkRect& rect, int i, int j) {
  const double sx = std::clamp((i + 0.5) * image.width / rect.width - 0.5, 0.0, double(image.width - 1));
  const double sy = std::clamp((j + 0.5) * image.height / rect.height - 0.5, 0.0, double(image.height - 1));
  const int x0 = static_cast<int>(sx), y0 = static_cast<int>(sy);
  const int x1 = std::min(x0 + 1, image.width - 1), y1 = std::min(y0 + 1, image.height - 1);
  const double fx = sx - x0, fy = sy - y0;
  const auto at = [&](int x, int y) {
    return &image.bgraPremultiplied[(static_cast<size_t>(y) * image.width + x) * 4];
  };
  const std::uint8_t *p00 = at(x0, y0), *p10 = at(x1, y0), *p01 = at(x0, y1), *p11 = at(x1, y1);
  Texel out{};
  for (int c = 0; c < 4; ++c) {
    const double top = p00[c] + (p10[c] - p00[c]) * fx;
    const double bottom = p01[c] + (p11[c] - p01[c]) * fx;
    out[c] = top + (bottom - top) * fy;
  }
  return out;
}

std::uint8_t roundHalfUp(double value) {
  const double rounded = std::floor(value + 0.5);
  return static_cast<std::uint8_t>(rounded < 0 ? 0 : (rounded > 255 ? 255 : rounded));
}

bool usable(const WatermarkImage& image, const WatermarkRect& rect) {
  return !rect.empty() && image.width > 0 && image.height > 0 &&
         image.bgraPremultiplied.size() >= static_cast<size_t>(image.width) * image.height * 4;
}

}  // namespace

WatermarkRect watermarkPlacement(int outW, int outH, int imgW, int imgH) {
  if (outW < kWatermarkMinOutputSize || outH < kWatermarkMinOutputSize || imgW <= 0 || imgH <= 0) return {};
  const int margin = evenDown(std::lround(kWatermarkMarginFraction * outH));
  int height = std::max(2, evenDown(std::lround(kWatermarkHeightFraction * outH)));
  int width = evenDown(std::lround(double(height) * imgW / imgH));
  const int maxWidth = evenDown(outW - 2 * margin);
  if (width > maxWidth) {
    width = maxWidth;
    height = evenDown(std::lround(double(width) * imgH / imgW));
  }
  if (width < 2 || height < 2) return {};
  return WatermarkRect{evenDown(outW - margin - width), evenDown(outH - margin - height), width, height};
}

void blendBgraPremultiplied(const WatermarkImage& image, WatermarkRect rect, std::uint8_t* bgra, int stride,
                            int frameWidth, int frameHeight) {
  if (!bgra || !usable(image, rect) || frameWidth <= 0 || frameHeight <= 0) return;
  // Clip to the frame; the sampling stays relative to the whole rect.
  const int i0 = std::max(0, -rect.x), i1 = std::min(rect.width, frameWidth - rect.x);
  const int j0 = std::max(0, -rect.y), j1 = std::min(rect.height, frameHeight - rect.y);
  for (int j = j0; j < j1; ++j) {
    std::uint8_t* row = bgra + static_cast<size_t>(rect.y + j) * stride + static_cast<ptrdiff_t>(rect.x) * 4;
    for (int i = i0; i < i1; ++i) {
      const Texel s = sample(image, rect, i, j);
      const double keep = 1.0 - s[3] / 255.0;
      std::uint8_t* p = row + static_cast<size_t>(i) * 4;
      for (int c = 0; c < 4; ++c) p[c] = roundHalfUp(s[c] + p[c] * keep);
    }
  }
}

void blendI420(const WatermarkImage& image, WatermarkRect rect, int frameWidth, int frameHeight, std::uint8_t* y,
               int yStride, std::uint8_t* u, int uStride, std::uint8_t* v, int vStride) {
  if (!y || !u || !v || !usable(image, rect) || frameWidth <= 0 || frameHeight <= 0) return;
  // One pass per 2x2 chroma block: four luma blends and one chroma blend from
  // the block's mean premultiplied colour and mean alpha. A block position
  // outside the rect (only with an odd rect) is transparent: luma untouched,
  // and it adds nothing to the chroma mean.
  //
  // In limited range, "over" with premultiplied colour C' and alpha a is
  //   Y = Y(C') + (Ydst - 16)(1 - a),  Cb = Cb(C') + (Cbdst - 128)(1 - a),
  // where Y(C') / Cb(C') are the exact BT.709 limited values of C' itself
  // (bt709::referenceFromRgb8), because the matrix is linear about its offsets.
  // Blocks clipped to the chroma planes; positions outside the frame count
  // as transparent, exactly like positions outside the rect.
  const int bx0 = std::max(0, rect.x / 2), by0 = std::max(0, rect.y / 2);
  const int bx1 = std::min((rect.x + rect.width + 1) / 2, (frameWidth + 1) / 2);
  const int by1 = std::min((rect.y + rect.height + 1) / 2, (frameHeight + 1) / 2);
  for (int by = by0; by < by1; ++by) {
    for (int bx = bx0; bx < bx1; ++bx) {
      Texel sum{};
      for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
          const int px = bx * 2 + dx, py = by * 2 + dy;
          const int i = px - rect.x, j = py - rect.y;
          if (i < 0 || j < 0 || i >= rect.width || j >= rect.height) continue;
          if (px < 0 || py < 0 || px >= frameWidth || py >= frameHeight) continue;
          const Texel s = sample(image, rect, i, j);
          for (int c = 0; c < 4; ++c) sum[c] += s[c];
          const double ref = modules::bt709::referenceFromRgb8(s[2], s[1], s[0]).y;
          std::uint8_t& luma = y[static_cast<size_t>(py) * yStride + px];
          luma = roundHalfUp(ref + (luma - 16.0) * (1.0 - s[3] / 255.0));
        }
      }
      const auto ref = modules::bt709::referenceFromRgb8(sum[2] / 4, sum[1] / 4, sum[0] / 4);
      const double keep = 1.0 - sum[3] / 4 / 255.0;
      std::uint8_t& cb = u[static_cast<size_t>(by) * uStride + bx];
      std::uint8_t& cr = v[static_cast<size_t>(by) * vStride + bx];
      cb = roundHalfUp(ref.cb + (cb - 128.0) * keep);
      cr = roundHalfUp(ref.cr + (cr - 128.0) * keep);
    }
  }
}

}  // namespace corevideo::compositor
