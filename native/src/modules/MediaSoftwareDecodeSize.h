#pragma once

// #1670. The size a clip decodes at on the software (FFmpeg) path.
//
// The FFmpeg fallback used to decode EVERY clip at a fixed 1920x1080 BGRA: a
// 4K ProRes background on a 4K canvas was decoded at 1080p and upscaled 2x by
// the compositor (a soft picture), and a 720p clip was padded up to 1080p (more
// pipe bandwidth for nothing). The owner's ruling (2026-12-27): decode at the
// clip's own size, capped at the canvas. Portable and header-only so the rule
// is tested on every platform; the Windows decoder builds its FFmpeg filter
// from it.

#include <cstdint>
#include <string>

namespace corevideo::modules {

// The core's canvas before the shell's first `set-output-profile`
// (MediaCore::outputWidth_/outputHeight_ defaults).
inline constexpr int kMediaDecodeDefaultCanvasWidth = 1920;
inline constexpr int kMediaDecodeDefaultCanvasHeight = 1080;

struct MediaSoftwareDecodeSize {
  int width = kMediaDecodeDefaultCanvasWidth;
  int height = kMediaDecodeDefaultCanvasHeight;
  // The clip's own size was unknown: it is fitted inside the canvas and
  // padded to exactly the canvas (the decoder must know its frame size before
  // the first byte arrives on the pipe).
  bool letterboxed = false;
  bool operator==(const MediaSoftwareDecodeSize&) const = default;
};

// `nativeWidth`/`nativeHeight`: the clip's coded picture size from the
// container (0 when unknown). `canvasWidth`/`canvasHeight`: the Program
// canvas (0 before the core knows it: the core's default canvas).
//  - Fits inside the canvas: the clip's own size, unchanged.
//  - Larger than the canvas on either axis: scaled down, aspect kept, to fit
//    inside the canvas (one axis equals the canvas, the other rounds to the
//    nearest pixel, at least 1). Never stretched, never padded.
//  - Unknown: the canvas size, fitted and letterboxed.
inline MediaSoftwareDecodeSize mediaSoftwareDecodeSize(int nativeWidth, int nativeHeight, int canvasWidth,
                                                       int canvasHeight) {
  if (canvasWidth <= 0 || canvasHeight <= 0) {
    canvasWidth = kMediaDecodeDefaultCanvasWidth;
    canvasHeight = kMediaDecodeDefaultCanvasHeight;
  }
  if (nativeWidth <= 0 || nativeHeight <= 0) return {canvasWidth, canvasHeight, true};
  if (nativeWidth <= canvasWidth && nativeHeight <= canvasHeight) return {nativeWidth, nativeHeight, false};
  const auto nw = static_cast<std::int64_t>(nativeWidth), nh = static_cast<std::int64_t>(nativeHeight);
  const auto cw = static_cast<std::int64_t>(canvasWidth), ch = static_cast<std::int64_t>(canvasHeight);
  const auto atLeastOne = [](std::int64_t value) { return static_cast<int>(value < 1 ? 1 : value); };
  if (nw * ch >= nh * cw) {
    // Wider than (or the same shape as) the canvas: the width fills it.
    return {canvasWidth, atLeastOne((nh * cw + nw / 2) / nw), false};
  }
  return {atLeastOne((nw * ch + nh / 2) / nh), canvasHeight, false};
}

// The clip's DISPLAY size from its coded size and its container rotation: a
// 90 or 270 degree clip is shown (and decoded by FFmpeg, which rotates it)
// with width and height swapped.
inline void mediaDisplaySize(int codedWidth, int codedHeight, int rotationDegrees, int& displayWidth,
                             int& displayHeight) {
  const bool quarterTurn = rotationDegrees == 90 || rotationDegrees == 270;
  displayWidth = quarterTurn ? codedHeight : codedWidth;
  displayHeight = quarterTurn ? codedWidth : codedHeight;
}

// The FFmpeg `-vf` filter that produces `size`. It ALWAYS ends in an explicit
// scale to exactly `size` (#1670 review): the pipe reader cuts frames by that
// byte count, so a size misread from the container (an unreported rotation,
// a changed sample aspect) can distort a picture but never shear the stream.
// At the clip's own size the scale is a no-op. FFmpeg's own rotation
// (autorotate) runs before this chain.
inline std::string mediaSoftwareDecodeFilter(const MediaSoftwareDecodeSize& size) {
  const auto w = std::to_string(size.width), h = std::to_string(size.height);
  if (size.letterboxed) {
    return "scale=" + w + ":" + h + ":force_original_aspect_ratio=decrease,pad=" + w + ":" + h +
           ":(ow-iw)/2:(oh-ih)/2:black,scale=" + w + ":" + h;
  }
  return "scale=" + w + ":" + h;
}

}  // namespace corevideo::modules
