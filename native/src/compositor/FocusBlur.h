#pragma once

// #1420 focus pull: the portable half of the per-run blur pass.
//
// A layer whose move is `focus` enters blurred and sharpens while it fades in
// (GraphicsMotion: blurPx goes radius -> 0 as opacity goes 0 -> 1). Each GPU
// compositor (D3D11, Metal) draws such a run, while focusBlurRuns(blurPx), as a
// blur of the run's OWN atlas slice instead of the sharp textured quad. A
// settled run (blurPx 0) resolves nothing and costs nothing. Decide with
// focusBlurRuns / resolveFocusBlurDraw, never with `blurPx > 0`.
//
// The machinery is the backdrop blur's (compositor/BackdropBlur.h): the same
// kernel plan (backdropKernel: power-of-two downsample, <= 12-tap radius,
// normalized weights), the same half-float intermediates and the same
// reference tolerance (kBackdropReferenceTolerance). Like a Fit + blur layer
// (FitBlur.h), the region is confined: it starts at the slice and every load
// is clamped to the slice, so a blur never reads the neighbouring slices
// (atlas slices are stacked with only a 2 px gutter).
//
// Unlike the backdrop and Fit + blur passes, which blur opaque Program pixels
// RGB-only and write alpha 1, a run is a premultiplied BGRA raster with
// transparent surroundings (text). The focus pass therefore blurs ALL FOUR
// premultiplied channels and composites with the premultiplied blend the sharp
// run draw uses (src * k + dst * (1 - src.a * k)); an RGB-only blur would draw
// opaque dark boxes around the glyphs.
//
// The pass (identical stages on both GPUs, judged against focusBlurReference):
//   1. downsample: average each d x d block of the slice (premultiplied BGRA,
//      integer loads clamped to the slice) into a half-float texture;
//   2. horizontal Gaussian, 3. vertical Gaussian (2r+1 taps, loads clamped to
//      the low-resolution region), all four channels;
//   4. composite: for each target pixel whose centre lies in the destination,
//      map it to the slice (the same mapping as the sharp draw's uv), bilinear
//      upsample (manual, clamped), multiply by opacity x reveal-edge coverage,
//      premultiplied blend over the target inside the scissor.
//
// The pass runs only while blurPx >= kFocusBlurMinBlurPx (controller ruling
// T6-small): below it the run draws sharp, because the minimum downsample of 2
// would otherwise show text at half resolution through the ease's long tail
// and then snap sharp.
//
// The blur is isotropic and uses the horizontal scale: sampleRun scales a
// child's blur by its ancestors' sx, and the atlas sigma maps by slice.width /
// destination.width, so a non-uniform ancestor (a vertical grow) blurs the run
// vertically by the horizontal factor. This is deliberate; do not "fix" it per axis.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "compositor/BackdropBlur.h"
#include "compositor/CompositorLayout.h"
#include "compositor/FitBlur.h"
#include "graphics/GraphicsMotion.h"

namespace corevideo::compositor {

// Smallest blurPx (drawing units) the focus pass draws; below it the run is sharp.
inline constexpr double kFocusBlurMinBlurPx = 1.5;

inline bool focusBlurRuns(double blurPx) { return std::isfinite(blurPx) && blurPx >= kFocusBlurMinBlurPx; }

struct FocusBlurDraw {
  BackdropKernel kernel;       // sigma = blurPx / 2 in drawing units, in atlas px (see resolveFocusBlurDraw)
  BackdropRegion region;       // in ATLAS px; origin at the slice, loads clamped to the slice (clampX1/Y1 = slice end)
  float destination[4]{};      // x0, y0, x1, y1 in target px (fractional)
  BackdropPixelRect bounds;    // scissor: destination ∩ mask ∩ layer clip ∩ target
  float opacity = 1;           // layer x key x motion opacity, as the sharp draw
  float revealEdge[4]{};       // graphics::revealEdgeConstants, as the sharp draw
};

// Resolves run `run` of `layout` for this frame. `placement` is placeRun's
// output for that run; `destination` is placement.destination mapped to the
// layer's normalized target rect, `scissor` the layer clip ∩ placement mask
// (normalized), `opacity` and `revealEdge` exactly what the sharp draw would
// use. False when the run is sharp (!focusBlurRuns(blurPx)) or nothing would be drawn.
//
// blurPx is in drawing units (sampleRun already scales a child's blur by its
// parents' scale), and the destination is in drawing units too, so the atlas
// sigma is blurPx / 2 x slice.width / destination.width: a run scaled by a
// parent's push is blurred in the atlas at its own resolution, not twice.
inline bool resolveFocusBlurDraw(const graphics::GraphicsRunLayout& layout, size_t run,
                                 const graphics::GraphicsRunPlacement& placement, const LayerRect& destination,
                                 const LayerRect& scissor, float opacity, const float revealEdge[4], int targetWidth,
                                 int targetHeight, FocusBlurDraw& out) {
  out = {};
  if (!focusBlurRuns(placement.blurPx)) return false;
  if (targetWidth <= 0 || targetHeight <= 0 || !(opacity > 0.f) || run >= layout.slices.size()) return false;
  const auto& slice = layout.slices[run];
  if (slice.width <= 0 || slice.height <= 0 || !(placement.destination.width > 0.0)) return false;
  if (!(destination.width > 0.f) || !(destination.height > 0.f)) return false;
  const double dx0 = double(destination.x) * targetWidth, dy0 = double(destination.y) * targetHeight;
  const double dx1 = double(destination.x + destination.width) * targetWidth;
  const double dy1 = double(destination.y + destination.height) * targetHeight;
  const double cx0 = std::max({dx0, double(scissor.x) * targetWidth, 0.0});
  const double cy0 = std::max({dy0, double(scissor.y) * targetHeight, 0.0});
  const double cx1 = std::min({dx1, double(scissor.x + scissor.width) * targetWidth, double(targetWidth)});
  const double cy1 = std::min({dy1, double(scissor.y + scissor.height) * targetHeight, double(targetHeight)});
  if (!(cx1 > cx0) || !(cy1 > cy0)) return false;
  out.bounds = {std::clamp(int(std::floor(cx0)), 0, targetWidth), std::clamp(int(std::floor(cy0)), 0, targetHeight),
                std::clamp(int(std::ceil(cx1)), 0, targetWidth), std::clamp(int(std::ceil(cy1)), 0, targetHeight)};
  if (out.bounds.empty()) return false;
  out.destination[0] = float(dx0); out.destination[1] = float(dy0);
  out.destination[2] = float(dx1); out.destination[3] = float(dy1);
  out.opacity = std::min(1.f, opacity);
  if (revealEdge) std::memcpy(out.revealEdge, revealEdge, sizeof(out.revealEdge));
  out.kernel = backdropKernel(placement.blurPx * 0.5 * double(slice.width) / placement.destination.width);
  out.region = backdropLayerRegion({slice.x, slice.y, slice.x + slice.width, slice.y + slice.height}, out.kernel);
  return out.region.lowWidth > 0 && out.region.lowHeight > 0;
}

// D3D11's sharp run draw is a full-screen triangle under a viewport set to the
// destination. Its left and top edges are triangle edges (pixel centre inside,
// top-left rule), but its right and bottom edges are the rasterizer's implicit
// viewport scissor, which TRUNCATES a fractional extent: the column/row whose
// centre lies inside a fractional right/bottom edge is not drawn (measured,
// D3D11FocusBlur.FocusPassHonoursTheMaskAndRevealEdge, hardware and WARP).
// The D3D11 focus pass applies this to its bounds so a blurred run covers
// exactly the pixels its sharp draw does and nothing pops at the hand-off.
// Metal decides its own coverage against its own sharp draw (Task 8).
inline void clipToD3D11ViewportScissor(FocusBlurDraw& draw) {
  draw.bounds.x1 = std::min(draw.bounds.x1, int(std::floor(draw.destination[2])));
  draw.bounds.y1 = std::min(draw.bounds.y1, int(std::floor(draw.destination[3])));
}

// The one constant block every stage of both shaders reads (160 bytes, every
// member 16-byte aligned so HLSL cbuffer and MSL constant layouts agree).
struct FocusBlurShaderConstants {
  int32_t source[4]{};       // slice origin.xy in the atlas, max.xy (last texel of the slice, inclusive)
  int32_t low[4]{};          // lowWidth, lowHeight, downsample, radius
  int32_t step[4]{};         // blur direction (1,0) / (0,1); unused elsewhere
  float weights[16]{};
  float destination[4]{};    // target px
  float revealEdge[4]{};     // xy normal, z normal.lead, w 1/width (px); w 0 = no feather
  float place[4]{};          // opacity, unused x3
};
static_assert(sizeof(FocusBlurShaderConstants) == 160, "HLSL/MSL constant layout");

inline FocusBlurShaderConstants focusBlurConstants(const FocusBlurDraw& draw, int stepX = 0, int stepY = 0) {
  FocusBlurShaderConstants c;
  c.source[0] = draw.region.x0; c.source[1] = draw.region.y0;
  c.source[2] = draw.region.clampX1 - 1; c.source[3] = draw.region.clampY1 - 1;
  c.low[0] = draw.region.lowWidth; c.low[1] = draw.region.lowHeight;
  c.low[2] = draw.kernel.downsample; c.low[3] = draw.kernel.radius;
  c.step[0] = stepX; c.step[1] = stepY;
  std::memcpy(c.weights, draw.kernel.weights, sizeof(c.weights));
  std::memcpy(c.destination, draw.destination, sizeof(c.destination));
  std::memcpy(c.revealEdge, draw.revealEdge, sizeof(c.revealEdge));
  c.place[0] = draw.opacity;
  return c;
}

// CPU reference of the whole pass. `atlasBgra` is the tightly packed,
// premultiplied BGRA8 atlas; the result is blended over `targetBgra` (tightly
// packed BGRA8) in place. Bounded test/qualification code: allocates, never
// runs on a render thread.
inline void focusBlurReference(const std::vector<uint8_t>& atlasBgra, int atlasWidth, int atlasHeight,
                               std::vector<uint8_t>& targetBgra, int targetWidth, int targetHeight,
                               const FocusBlurDraw& draw) {
  const auto& r = draw.region;
  const int d = draw.kernel.downsample, radius = draw.kernel.radius;
  const int lw = r.lowWidth, lh = r.lowHeight;
  if (lw <= 0 || lh <= 0 || draw.bounds.empty() || atlasWidth <= 0 || atlasHeight <= 0) return;
  if (atlasBgra.size() < size_t(atlasWidth) * atlasHeight * 4 || targetBgra.size() < size_t(targetWidth) * targetHeight * 4)
    return;
  const int maxX = std::min(r.clampX1, atlasWidth) - 1, maxY = std::min(r.clampY1, atlasHeight) - 1;
  if (maxX < r.x0 || maxY < r.y0) return;
  std::vector<float> a(size_t(lw) * lh * 4), b(a.size());
  // 1. Box downsample of the slice, all four premultiplied channels.
  for (int j = 0; j < lh; ++j) {
    for (int i = 0; i < lw; ++i) {
      float sum[4]{};
      for (int v = 0; v < d; ++v) {
        for (int u = 0; u < d; ++u) {
          const int x = std::min(r.x0 + i * d + u, maxX), y = std::min(r.y0 + j * d + v, maxY);
          const size_t o = (size_t(y) * atlasWidth + x) * 4;
          for (int c = 0; c < 4; ++c) sum[c] += atlasBgra[o + c] / 255.f;
        }
      }
      for (int c = 0; c < 4; ++c) a[(size_t(j) * lw + i) * 4 + c] = backdropRoundHalf(sum[c] / float(d * d));
    }
  }
  // 2, 3. Separable Gaussian, loads clamped to the low-resolution region.
  const auto blur = [&](const std::vector<float>& from, std::vector<float>& to, int sx, int sy) {
    for (int j = 0; j < lh; ++j) {
      for (int i = 0; i < lw; ++i) {
        float sum[4]{};
        for (int k = -radius; k <= radius; ++k) {
          const float w = draw.kernel.weights[k < 0 ? -k : k];
          const int x = std::clamp(i + k * sx, 0, lw - 1), y = std::clamp(j + k * sy, 0, lh - 1);
          for (int c = 0; c < 4; ++c) sum[c] += w * from[(size_t(y) * lw + x) * 4 + c];
        }
        for (int c = 0; c < 4; ++c) to[(size_t(j) * lw + i) * 4 + c] = backdropRoundHalf(sum[c]);
      }
    }
  };
  blur(a, b, 1, 0);
  blur(b, a, 0, 1);
  // 4. Composite: target pixel -> slice (the sharp draw's uv mapping), bilinear upsample, premultiplied blend.
  const float sliceW = float(maxX - r.x0 + 1), sliceH = float(maxY - r.y0 + 1);
  const float destW = draw.destination[2] - draw.destination[0], destH = draw.destination[3] - draw.destination[1];
  if (!(destW > 0.f) || !(destH > 0.f)) return;
  const int bx0 = std::max(draw.bounds.x0, 0), by0 = std::max(draw.bounds.y0, 0);
  const int bx1 = std::min(draw.bounds.x1, targetWidth), by1 = std::min(draw.bounds.y1, targetHeight);
  for (int y = by0; y < by1; ++y) {
    for (int x = bx0; x < bx1; ++x) {
      const float px = float(x) + 0.5f, py = float(y) + 0.5f;
      if (px < draw.destination[0] || px >= draw.destination[2] || py < draw.destination[1] || py >= draw.destination[3])
        continue;
      const float* e = draw.revealEdge;
      const float edge = e[3] > 0.f ? std::clamp((e[2] - (e[0] * px + e[1] * py)) * e[3], 0.f, 1.f) : 1.f;
      const float k = draw.opacity * edge;
      if (k <= 0.f) continue;
      const float ax = (px - draw.destination[0]) / destW * sliceW, ay = (py - draw.destination[1]) / destH * sliceH;
      const float qx = ax / float(d) - 0.5f, qy = ay / float(d) - 0.5f;
      const float fx0 = std::floor(qx), fy0 = std::floor(qy);
      const float fx = qx - fx0, fy = qy - fy0;
      const int x0 = std::clamp(int(fx0), 0, lw - 1), x1 = std::clamp(int(fx0) + 1, 0, lw - 1);
      const int y0 = std::clamp(int(fy0), 0, lh - 1), y1 = std::clamp(int(fy0) + 1, 0, lh - 1);
      float src[4];
      for (int c = 0; c < 4; ++c) {
        const auto t = [&](int ix, int iy) { return a[(size_t(iy) * lw + ix) * 4 + c]; };
        const float top = t(x0, y0) + (t(x1, y0) - t(x0, y0)) * fx;
        const float bottom = t(x0, y1) + (t(x1, y1) - t(x0, y1)) * fx;
        src[c] = (top + (bottom - top) * fy) * k;
      }
      const size_t o = (size_t(y) * targetWidth + x) * 4;
      for (int c = 0; c < 4; ++c) {
        const float blended = src[c] + targetBgra[o + c] / 255.f * (1.f - src[3]);
        targetBgra[o + c] = uint8_t(std::clamp(int(std::lround(blended * 255.f)), 0, 255));
      }
    }
  }
}

}  // namespace corevideo::compositor
