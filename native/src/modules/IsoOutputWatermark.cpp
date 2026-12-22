#include "modules/IsoOutputWatermark.h"

#include <algorithm>
#include <cstddef>

namespace corevideo::modules {

IsoWatermarkCounters& isoWatermarkCountersForTest() {
  static IsoWatermarkCounters counters;
  return counters;
}

namespace {

compositor::WatermarkRect placementFor(const compositor::WatermarkImage& image, int width, int height) {
  return compositor::watermarkPlacement(width, height, image.width, image.height);
}

}  // namespace

void markIsoI420(const compositor::WatermarkImage& image, int width, int height, std::uint8_t* y, int yStride,
                 std::uint8_t* u, int uStride, std::uint8_t* v, int vStride) {
  const auto rect = placementFor(image, width, height);
  if (rect.empty()) return;
  compositor::blendI420(image, rect, width, height, y, yStride, u, uStride, v, vStride);
  isoWatermarkCountersForTest().marks.fetch_add(1, std::memory_order_relaxed);
}

void markIsoNv12(const compositor::WatermarkImage& image, std::uint8_t* nv12, int width, int height,
                 std::vector<std::uint8_t>& chromaScratch) {
  const auto rect = placementFor(image, width, height);
  if (rect.empty() || !nv12) return;
  // blendI420 on the window of whole 2x2 chroma blocks that covers the rect,
  // clipped to the frame. Sampling depends only on a position relative to the
  // rect, and the window starts on a block boundary, so this is byte for byte
  // blendI420 on the whole picture. Luma is blended in place (the window's
  // first luma byte, the frame's stride); the window's chroma is de-interleaved
  // into the scratch planes and written back.
  const int chromaWidth = (width + 1) / 2, chromaHeight = (height + 1) / 2;
  const int bx0 = std::max(0, rect.x / 2), by0 = std::max(0, rect.y / 2);
  const int bx1 = std::min((rect.x + rect.width + 1) / 2, chromaWidth);
  const int by1 = std::min((rect.y + rect.height + 1) / 2, chromaHeight);
  if (bx1 <= bx0 || by1 <= by0) return;
  const int blocksWide = bx1 - bx0, blocksHigh = by1 - by0;
  const int ox = bx0 * 2, oy = by0 * 2;
  const int windowWidth = std::min(blocksWide * 2, width - ox), windowHeight = std::min(blocksHigh * 2, height - oy);
  const compositor::WatermarkRect local{rect.x - ox, rect.y - oy, rect.width, rect.height};

  const std::size_t plane = static_cast<std::size_t>(blocksWide) * blocksHigh;
  if (chromaScratch.size() < plane * 2) {
    chromaScratch.resize(plane * 2);
    isoWatermarkCountersForTest().scratchAllocations.fetch_add(1, std::memory_order_relaxed);
  }
  std::uint8_t* cb = chromaScratch.data();
  std::uint8_t* cr = cb + plane;
  std::uint8_t* uv = nv12 + static_cast<std::size_t>(width) * height;
  const std::size_t uvStride = static_cast<std::size_t>(chromaWidth) * 2;
  for (int by = 0; by < blocksHigh; ++by) {
    const std::uint8_t* row = uv + static_cast<std::size_t>(by0 + by) * uvStride + static_cast<std::size_t>(bx0) * 2;
    for (int bx = 0; bx < blocksWide; ++bx) {
      cb[static_cast<std::size_t>(by) * blocksWide + bx] = row[bx * 2];
      cr[static_cast<std::size_t>(by) * blocksWide + bx] = row[bx * 2 + 1];
    }
  }
  std::uint8_t* luma = nv12 + static_cast<std::size_t>(oy) * width + ox;
  compositor::blendI420(image, local, windowWidth, windowHeight, luma, width, cb, blocksWide, cr, blocksWide);
  for (int by = 0; by < blocksHigh; ++by) {
    std::uint8_t* row = uv + static_cast<std::size_t>(by0 + by) * uvStride + static_cast<std::size_t>(bx0) * 2;
    for (int bx = 0; bx < blocksWide; ++bx) {
      row[bx * 2] = cb[static_cast<std::size_t>(by) * blocksWide + bx];
      row[bx * 2 + 1] = cr[static_cast<std::size_t>(by) * blocksWide + bx];
    }
  }
  isoWatermarkCountersForTest().marks.fetch_add(1, std::memory_order_relaxed);
}

void markIsoBgra(const compositor::WatermarkImage& image, std::uint8_t* bgra, int stride, int width, int height) {
  const auto rect = placementFor(image, width, height);
  if (rect.empty() || !bgra) return;
  compositor::blendBgraPremultiplied(image, rect, bgra, stride, width, height);
  isoWatermarkCountersForTest().marks.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace corevideo::modules
