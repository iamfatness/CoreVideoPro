#pragma once

// What the Zoom feed sends (#1538 phase 2, owner ruling 2026-12-23): 1080p30,
// falling to what Zoom's onInitialize/onPropertyChange suggests. The picture
// stays 16:9 (Program's aspect), never upscales, and has even dimensions.

#include <algorithm>
#include <cstdint>
#include <vector>

namespace feed {

struct SendSize {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps = 30;
};

inline SendSize ChooseSendSize(uint32_t suggestWidth, uint32_t suggestHeight, uint32_t suggestFps) {
    SendSize size;
    if (suggestWidth > 0 && suggestHeight > 0) {
        uint32_t height = (std::min)({1080u, suggestHeight, suggestWidth * 9u / 16u});
        height &= ~1u;
        uint32_t width = (height * 16u / 9u) & ~1u;
        if (height >= 2 && width >= 2) {
            size.width = width;
            size.height = height;
        }
    }
    if (suggestFps > 0) size.fps = (std::min)(30u, suggestFps);
    return size;
}

// Area-average downscale of one 8-bit plane (dst no larger than src).
inline void ScalePlaneBox(const uint8_t* src, uint32_t srcW, uint32_t srcH, uint8_t* dst, uint32_t dstW, uint32_t dstH) {
    for (uint32_t y = 0; y < dstH; ++y) {
        const uint32_t y0 = static_cast<uint32_t>(static_cast<uint64_t>(y) * srcH / dstH);
        uint32_t y1 = static_cast<uint32_t>(static_cast<uint64_t>(y + 1) * srcH / dstH);
        if (y1 <= y0) y1 = y0 + 1;
        for (uint32_t x = 0; x < dstW; ++x) {
            const uint32_t x0 = static_cast<uint32_t>(static_cast<uint64_t>(x) * srcW / dstW);
            uint32_t x1 = static_cast<uint32_t>(static_cast<uint64_t>(x + 1) * srcW / dstW);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t sum = 0;
            for (uint32_t sy = y0; sy < y1; ++sy) {
                const uint8_t* row = src + static_cast<size_t>(sy) * srcW;
                for (uint32_t sx = x0; sx < x1; ++sx) sum += row[sx];
            }
            dst[static_cast<size_t>(y) * dstW + x] = static_cast<uint8_t>((sum + (y1 - y0) * (x1 - x0) / 2) / ((y1 - y0) * (x1 - x0)));
        }
    }
}

// Tightly packed I420 (Y, then U, then V) from srcW x srcH to dstW x dstH.
// Same size = copy.
inline void ScaleI420(const uint8_t* src, uint32_t srcW, uint32_t srcH, std::vector<uint8_t>& dst, uint32_t dstW,
                      uint32_t dstH) {
    const size_t srcLuma = static_cast<size_t>(srcW) * srcH;
    const size_t srcChroma = static_cast<size_t>(srcW / 2) * (srcH / 2);
    const size_t dstLuma = static_cast<size_t>(dstW) * dstH;
    const size_t dstChroma = static_cast<size_t>(dstW / 2) * (dstH / 2);
    dst.resize(dstLuma + 2 * dstChroma);
    if (srcW == dstW && srcH == dstH) {
        std::copy(src, src + dstLuma + 2 * dstChroma, dst.begin());
        return;
    }
    ScalePlaneBox(src, srcW, srcH, dst.data(), dstW, dstH);
    ScalePlaneBox(src + srcLuma, srcW / 2, srcH / 2, dst.data() + dstLuma, dstW / 2, dstH / 2);
    ScalePlaneBox(src + srcLuma + srcChroma, srcW / 2, srcH / 2, dst.data() + dstLuma + dstChroma, dstW / 2, dstH / 2);
}

}  // namespace feed
