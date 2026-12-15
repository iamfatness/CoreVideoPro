#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "modules/Bt709Limited.h"

namespace corevideo::modules {

// NV12 -> UYVY for the NDI sender.
//
// WHY THIS EXISTS: the NDI sender used to publish `ProgramFrame::preview` — the
// 320x180 UI thumbnail — so every NDI receiver saw a postage stamp instead of the
// program. The full-resolution program is available, but on Windows only as NV12
// (the GPU tap that already feeds the virtual camera and RTMP), while NDI's proven
// path here is UYVY. This is the bridge.
//
// It is a pure BYTE SHUFFLE, not a color conversion: the NV12 tap is already
// BT.709 limited range (Bt709Limited.h, #1452) and so is the UYVY NDI expects
// for HD, so no matrix or clamping is involved. The only real work is
// the chroma resample — NV12 is 4:2:0 (one UV pair per 2x2 luma block) and UYVY is
// 4:2:2 (one UV pair per 2x1), so each NV12 chroma row is read by the TWO luma
// rows it covers. That keeps it memory-bound rather than compute-bound, which
// matters because this runs on the audio/output worker's deadline.
//
// `width` must be even (UYVY packs pixels in pairs); an odd width drops the last
// column rather than reading past the row. Returns false and leaves `uyvy`
// untouched when the input cannot describe a full NV12 frame.
inline bool nv12ToUyvy(const uint8_t* nv12, int width, int height, std::size_t nv12ByteLen,
                       std::vector<uint8_t>& uyvy) {
  if (nv12 == nullptr || width <= 1 || height <= 1) {
    return false;
  }
  const std::size_t lumaBytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const std::size_t chromaBytes = lumaBytes / 2u;  // half-height, full-width interleaved UV
  if (nv12ByteLen < lumaBytes + chromaBytes) {
    return false;
  }
  const int pairWidth = width & ~1;  // never read past the row on an odd width
  uyvy.resize(lumaBytes * 2u);

  const uint8_t* lumaPlane = nv12;
  const uint8_t* chromaPlane = nv12 + lumaBytes;
  std::size_t out = 0;
  for (int y = 0; y < height; ++y) {
    const uint8_t* lumaRow = lumaPlane + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
    // 4:2:0 -> 4:2:2: luma rows 2n and 2n+1 share NV12 chroma row n.
    const uint8_t* chromaRow =
        chromaPlane + static_cast<std::size_t>(y / 2) * static_cast<std::size_t>(width);
    for (int x = 0; x < pairWidth; x += 2) {
      uyvy[out++] = chromaRow[x];      // U  (interleaved as U0 V0 U1 V1 ...)
      uyvy[out++] = lumaRow[x];        // Y0
      uyvy[out++] = chromaRow[x + 1];  // V
      uyvy[out++] = lumaRow[x + 1];    // Y1
    }
    // Odd trailing column (never produced by our pinned-even tap, but keep the
    // buffer fully defined rather than leaving a stale tail).
    for (int x = pairWidth; x < width; ++x) {
      uyvy[out++] = 128;
      uyvy[out++] = lumaRow[x];
    }
  }
  return true;
}

// Convert a packed BGRA buffer to packed UYVY (4:2:2) for NDI when no NV12 tap
// exists (the Mac full-res BGRA Program, or the preview fallback). BT.709
// limited range, the same numbers as the NV12 tap (Bt709Limited.h, #1452);
// chroma is the 2x1 average. Output stride is width*2 bytes.
inline void convertBgraToUyvy(const uint8_t* bgra, int width, int height, std::vector<uint8_t>& uyvy) {
  const std::size_t outBytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 2u;
  uyvy.resize(outBytes);
  std::size_t out = 0;
  for (int y = 0; y < height; ++y) {
    const uint8_t* row = bgra + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4u;
    for (int x = 0; x + 1 < width; x += 2) {
      const uint8_t* p0 = row + static_cast<std::size_t>(x) * 4u;
      const uint8_t* p1 = p0 + 4u;
      const int b0 = p0[0], g0 = p0[1], r0 = p0[2];
      const int b1 = p1[0], g1 = p1[1], r1 = p1[2];
      const int avgB = (b0 + b1 + 1) / 2;
      const int avgG = (g0 + g1 + 1) / 2;
      const int avgR = (r0 + r1 + 1) / 2;
      uyvy[out++] = bt709::cb(avgR, avgG, avgB);  // U
      uyvy[out++] = bt709::luma(r0, g0, b0);      // Y0
      uyvy[out++] = bt709::cr(avgR, avgG, avgB);  // V
      uyvy[out++] = bt709::luma(r1, g1, b1);      // Y1
    }
    if (width % 2 != 0) {
      // Odd trailing pixel: emit it as its own macropixel pair.
      const uint8_t* p0 = row + static_cast<std::size_t>(width - 1) * 4u;
      const int b0 = p0[0], g0 = p0[1], r0 = p0[2];
      uyvy[out++] = bt709::cb(r0, g0, b0);
      uyvy[out++] = bt709::luma(r0, g0, b0);
      uyvy[out++] = bt709::cr(r0, g0, b0);
      uyvy[out++] = bt709::luma(r0, g0, b0);
    }
  }
}

}  // namespace corevideo::modules
