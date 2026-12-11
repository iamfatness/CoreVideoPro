#pragma once

// #1383 "Fit + blur" (owner ruling 2026-12-07): a source whose aspect differs
// from its box shows the WHOLE source sharp and centred (exactly the "fit"
// geometry), and the letterbox / pillarbox area is filled with a blurred,
// darkened, zoomed ("fill"-framed) copy of the same source. Matching aspect:
// no bars, so the layer draws exactly as "fill" / "fit" do today.
//
// Every compositor draws it the same way, per layer:
//   (a) the source with "fill" framing, scissored to the layer box;
//   (b) a blur of exactly that box with the backdrop-blur machinery
//       (compositor/BackdropBlur.h: the same kernel, half-float stages and
//       CPU reference as the P9 glass plates), darkened by kFitBlurDarken;
//   (c) the source again with "fit" framing on top.
// Unlike a glass plate, the blur reads ONLY the layer's own box: the region
// is not padded out to the frame grid and every load is clamped to the box,
// so a box smaller than the frame never pulls a neighbouring layer into its
// bars. The constants live here so the D3D11, Metal and CPU paths agree.
//
// Opacity: (a) and (c) draw at the layer opacity and (b) composites at the
// layer opacity, so a layer fading out fades to what is beneath it (at
// opacity 1 the whole box is the composite; at 0 nothing is drawn).

#include <algorithm>
#include <cmath>
#include <string>

#include "compositor/BackdropBlur.h"
#include "compositor/CompositorLayout.h"

namespace corevideo::compositor {

// kFitBlurMode, isFitBlurMode and normalizeRouteFitMode live in
// CompositorLayout.h (the core's route parse uses them without the blur).
// Black mixed over the blurred fill, so the sharp picture reads as the subject.
inline constexpr float kFitBlurDarken = 0.35f;
// Gaussian sigma as a fraction of the TARGET height (27 px at 1080p), so the
// look is the same on Program, Preview and the 320x180 CPU preview.
inline constexpr double kFitBlurSigmaOfTargetHeight = 0.025;

// A blur region confined to `bounds`: it starts at the box (not on the frame
// grid: the box's own picture moves with the box, so there is no still
// picture to shimmer over), has no padding, and clamps every load to the box.
inline BackdropRegion backdropLayerRegion(const BackdropPixelRect& bounds, const BackdropKernel& kernel) {
  BackdropRegion region;
  if (bounds.empty()) return region;
  const int d = kernel.downsample;
  region.x0 = bounds.x0;
  region.y0 = bounds.y0;
  region.lowWidth = (bounds.width() + d - 1) / d;
  region.lowHeight = (bounds.height() + d - 1) / d;
  region.copyWidth = bounds.width();
  region.copyHeight = bounds.height();
  region.clampX1 = bounds.x1;
  region.clampY1 = bounds.y1;
  return region;
}

// Resolves pass (b) for a layer box (normalized to the target). The scissor is
// the box rounded out to whole pixels and clipped to the target, the same
// rectangle the compositors scissor the source draws to. False when nothing
// would be drawn (transparent, empty or off screen).
inline bool resolveFitBlurDraw(const LayerRect& box, float opacity, int targetWidth, int targetHeight,
                               BackdropDraw& out) {
  out = {};
  if (targetWidth <= 0 || targetHeight <= 0 || !(opacity > 0.f) || !(box.width > 0.f) || !(box.height > 0.f))
    return false;
  const double x0 = double(box.x) * targetWidth, y0 = double(box.y) * targetHeight;
  const double x1 = double(box.x + box.width) * targetWidth, y1 = double(box.y + box.height) * targetHeight;
  out.bounds = {std::clamp(int(std::floor(x0)), 0, targetWidth), std::clamp(int(std::floor(y0)), 0, targetHeight),
                std::clamp(int(std::ceil(x1)), 0, targetWidth), std::clamp(int(std::ceil(y1)), 0, targetHeight)};
  if (out.bounds.empty()) return false;
  out.plate[0] = float(x0); out.plate[1] = float(y0); out.plate[2] = float(x1); out.plate[3] = float(y1);
  out.radiusPx = 0.f;
  out.opacity = std::min(1.f, opacity);
  out.tint[0] = out.tint[1] = out.tint[2] = 0.f;
  out.tint[3] = kFitBlurDarken;
  out.kernel = backdropKernel(kFitBlurSigmaOfTargetHeight * targetHeight);
  out.region = backdropLayerRegion(out.bounds, out.kernel);
  return out.region.lowWidth > 0 && out.region.lowHeight > 0;
}

}  // namespace corevideo::compositor
