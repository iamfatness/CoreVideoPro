#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <algorithm>

namespace corevideo::modules {
// Explicit QA-only picture: 32 identity bits between two guard pairs. The
// bottom row is the complement, so a torn/malformed picture fails decoding.
inline constexpr int kDeliveryCounterCells = 36;
inline bool deliveryCounterBit(uint32_t sequence, int cell) {
  if (cell == 0 || cell == 35) return true;
  if (cell == 1 || cell == 34) return false;
  return ((sequence >> (cell - 2)) & 1u) != 0;
}
// Writes only the two luma guard bands; caller retains exclusive mutable ownership.
inline bool paintDeliveryCounter(uint8_t* y, size_t bytes, int width, int height,
    int stride, uint32_t sequence, bool interior = false) {
  const int cellWidth = (width / kDeliveryCounterCells) & ~1;
  if (!y || cellWidth < 4 || height < (interior ? 96 : 64) || stride < width ||
      bytes < static_cast<size_t>(stride) * height) return false;
  for (int cell = 0; cell < kDeliveryCounterCells; ++cell) {
    const bool bit = deliveryCounterBit(sequence, cell);
    for (int row = 0; row < 32; ++row) {
      std::fill_n(y + static_cast<size_t>((interior ? height / 3 : 0) + row) * stride + cell * cellWidth, cellWidth, bit ? 235 : 16);
      std::fill_n(y + static_cast<size_t>((interior ? height * 2 / 3 : height - 32) + row) * stride + cell * cellWidth, cellWidth, bit ? 16 : 235);
    }
  }
  return true;
}
inline std::optional<uint32_t> decodeDeliveryCounter(const uint8_t* y, size_t bytes,
    int width, int height, int stride) {
  const int cellWidth = (width / kDeliveryCounterCells) & ~1;
  if (!y || cellWidth < 4 || height < 64 || stride < width ||
      bytes < static_cast<size_t>(stride) * height) return {};
  uint32_t sequence = 0;
  for (int cell = 0; cell < kDeliveryCounterCells; ++cell) {
    const int x = cell * cellWidth + cellWidth / 2;
    const auto top = y[static_cast<size_t>(16) * stride + x];
    const auto bottom = y[static_cast<size_t>(height - 16) * stride + x];
    if (!((top < 64 && bottom > 192) || (top > 192 && bottom < 64))) return {};
    const bool bit = top > 192;
    if (cell < 2 || cell >= 34) {
      if (bit != deliveryCounterBit(0, cell)) return {};
    } else if (bit) sequence |= uint32_t{1} << (cell - 2);
  }
  return sequence;
}
// #1674: the Program counter as it reaches a smaller output. Every output scales
// from Program (#1612), so a 4K Program's counter arrives in a 1080p virtual
// camera or stream with half-height bands and cells drawn at the 4K cell width,
// which the native decode above (geometry of the output's own width) cannot
// read. Same guards and complement check, geometry scaled from programWidth x
// programHeight. Reads the centre row of each scaled band, then requires the
// reading to hold across every cell before trusting it.
inline std::optional<uint32_t> decodeScaledDeliveryCounter(const uint8_t* y, size_t bytes,
    int width, int height, int stride, int programWidth, int programHeight) {
  if (!y || programWidth <= 0 || programHeight <= 0 || stride < width ||
      bytes < static_cast<size_t>(stride) * height) return {};
  const int sourceCell = (programWidth / kDeliveryCounterCells) & ~1;
  if (sourceCell < 4 || programHeight < 64) return {};
  const double cell = static_cast<double>(sourceCell) * width / programWidth;
  const int band = (std::max)(1, 32 * height / programHeight);
  const int topRow = band / 2, bottomRow = height - band + band / 2;
  if (cell < 2 || bottomRow >= height) return {};
  uint32_t sequence = 0;
  for (int c = 0; c < kDeliveryCounterCells; ++c) {
    const int x = (std::min)(width - 1, static_cast<int>(c * cell + cell / 2));
    const auto top = y[static_cast<size_t>(topRow) * stride + x];
    const auto bottom = y[static_cast<size_t>(bottomRow) * stride + x];
    if (!((top < 64 && bottom > 192) || (top > 192 && bottom < 64))) return {};
    const bool bit = top > 192;
    if (c < 2 || c >= 34) {
      if (bit != deliveryCounterBit(0, c)) return {};
    } else if (bit) sequence |= uint32_t{1} << (c - 2);
  }
  // One sample per cell is not enough to trust a scaled reading: a broken or
  // native-size counter can pass it. The scaled geometry must hold across each
  // whole cell: every interior column, at rows across both bands, reads the bit
  // (top) and its inverse (bottom). Scaling softens only a cell's edges; a
  // native-size counter's cells drift out of the scaled ones (and the guard
  // cells 34/35 always differ), so it fails here.
  const int margin = (std::max)(1, static_cast<int>(cell * 0.15));
  const int rows[3] = {band / 4, band / 2, (std::min)(band - 1, (3 * band) / 4)};
  for (int c = 0; c < kDeliveryCounterCells; ++c) {
    const int x0 = static_cast<int>(c * cell) + margin;
    const int x1 = (std::min)(width, static_cast<int>((c + 1) * cell) - margin);
    if (x1 <= x0) return {};
    const bool bit = deliveryCounterBit(sequence, c);
    for (const int r : rows) {
      const uint8_t* top = y + static_cast<size_t>(r) * stride;
      const uint8_t* bottom = y + static_cast<size_t>(height - band + r) * stride;
      for (int x = x0; x < x1; ++x) {
        if (bit ? !(top[x] > 192 && bottom[x] < 64) : !(top[x] < 64 && bottom[x] > 192)) return {};
      }
    }
  }
  return sequence;
}
}
