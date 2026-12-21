#pragma once

// The trial output watermark on each ISO feed (platform phase 2, Task 8;
// docs/reference/output-watermark.md "ISO feeds").
//
// Every ISO feed is marked by its encoder sink at the size its writer encodes,
// after any conform and before the encoder, with compositor::blendI420 (or the
// BGRA reference blend for a BGRA capture feed) at watermarkPlacement(width,
// height). The image is read once per ISO frame through IsoWatermarkSlot, so
// MediaCore's clear takes effect on the next ISO frame each writer encodes.
//
// Licensed (no image): one atomic shared_ptr load per ISO frame. No blend, no
// copy, no allocation; the encoder receives exactly the bytes it did before
// this stage existed (IsoOutputWatermarkTest's pre-watermark golden).

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "compositor/OutputWatermark.h"

namespace corevideo::modules {

// Holds the ISO watermark image. set() from MediaCore's command thread
// (IEncoderSink::setIsoWatermark), load() from any writer thread, once per frame.
class IsoWatermarkSlot {
 public:
  void set(std::shared_ptr<const compositor::WatermarkImage> image) { std::atomic_store(&image_, std::move(image)); }
  [[nodiscard]] std::shared_ptr<const compositor::WatermarkImage> load() const { return std::atomic_load(&image_); }

 private:
  std::shared_ptr<const compositor::WatermarkImage> image_;
};

// Marks a width x height I420 picture in place (planes with their own strides).
void markIsoI420(const compositor::WatermarkImage& image, int width, int height, std::uint8_t* y, int yStride,
                 std::uint8_t* u, int uStride, std::uint8_t* v, int vStride);

// Marks a width x height NV12 picture in place (Y stride = width, interleaved
// CbCr plane of (width+1)/2 pairs per row right after it), byte for byte what
// blendI420 gives on the same picture as I420. Luma is blended in place; only
// the rect's chroma blocks are de-interleaved into `chromaScratch` (reused, a
// few KB) and written back. Nothing outside the rect is read or written.
void markIsoNv12(const compositor::WatermarkImage& image, std::uint8_t* nv12, int width, int height,
                 std::vector<std::uint8_t>& chromaScratch);

// Marks a width x height opaque BGRA picture in place (blendBgraPremultiplied).
void markIsoBgra(const compositor::WatermarkImage& image, std::uint8_t* bgra, int stride, int width, int height);

// Test seam: counts what the ISO stage did. Licensed: all stay 0.
struct IsoWatermarkCounters {
  std::atomic<std::uint64_t> marks{0};            // ISO pictures marked (any format)
  std::atomic<std::uint64_t> bgraCopies{0};       // trial BGRA capture frames copied before marking
  std::atomic<std::uint64_t> scratchAllocations{0};  // chroma / BGRA scratch growths
};
IsoWatermarkCounters& isoWatermarkCountersForTest();

}  // namespace corevideo::modules
