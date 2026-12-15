#pragma once

// THE R'G'B' -> Y'CbCr conversion every CoreVideo output uses (#1452, owner
// ruling 2026-12-14: "Fix all outputs to BT.709 now").
//
// ITU-R BT.709 matrix (Kr 0.2126, Kb 0.0722), limited ("video", "tv", studio
// swing) range: 8-bit Y' 16..235, Cb/Cr 16..240 about 128. The Program canvas is
// full-range R'G'B' (0..255), so R'G'B' 0 is Y' 16 and 255 is Y' 235. SMPTE
// RP 219 HD colour bars built from that canvas convert to the RP 219 8-bit code
// values within +-1 (Bt709LimitedTest pins every bar).
//
// Before #1452 the Program NV12 tap (recording, NDI, virtual camera), the CPU
// fallback converters and the Mac Metal tap used BT.601 studio-swing maths
// (66/129/25) while the recording said BT.709 full range: every saturated colour
// decoded wrong (yellow 75 % read Y' 161 instead of 168, green 112 instead of
// 134) and a player that honoured the tag lifted the blacks.
//
// Every converter (C++ CPU loops, the D3D11 HLSL tap, the Metal compute tap,
// the NDI UYVY fallback) uses THESE numbers. The integer form is 16.16 fixed
// point with the offset and the rounding half folded in, so every numerator is
// non-negative and a right shift is exact round-half-up in C++ and MSL alike.
// Each row of chroma coefficients sums to zero, so a neutral grey is exactly
// Cb = Cr = 128.
//
// The REVERSE direction (decoding Zoom I420 / media / capture YUV into the
// R'G'B' canvas) is NOT this file: it follows each source's own matrix and
// range (VideoFrame::i420FullRange / i420Bt601, CompositorShaderParams.h).

#include <cstdint>

namespace corevideo::modules::bt709 {

// Luma weights (ITU-R BT.709-6 item 3.2).
inline constexpr double kKr = 0.2126;
inline constexpr double kKg = 0.7152;
inline constexpr double kKb = 0.0722;

// Exact (double) reference: 8-bit R'G'B' 0..255 -> unrounded 8-bit Y'CbCr.
struct YCbCr {
  double y;
  double cb;
  double cr;
};
inline constexpr YCbCr referenceFromRgb8(double r, double g, double b) {
  const double ey = kKr * r + kKg * g + kKb * b;  // 0..255
  return YCbCr{16.0 + 219.0 * ey / 255.0,
               128.0 + 224.0 * ((b - ey) / (2.0 * (1.0 - kKb))) / 255.0,
               128.0 + 224.0 * ((r - ey) / (2.0 * (1.0 - kKr))) / 255.0};
}

// 16.16 fixed point: coefficient * 219/255 (luma) or 224/255 (chroma) * 65536,
// rounded, chroma rows nudged by < 1/65536 so each sums to exactly zero.
inline constexpr int kYr = 11966;
inline constexpr int kYg = 40254;
inline constexpr int kYb = 4064;
inline constexpr int kCbR = -6596;
inline constexpr int kCbG = -22188;
inline constexpr int kCbB = 28784;
inline constexpr int kCrR = 28784;
inline constexpr int kCrG = -26145;
inline constexpr int kCrB = -2639;
inline constexpr int kShift = 16;
inline constexpr int kLumaBias = (16 << kShift) + (1 << (kShift - 1));
inline constexpr int kChromaBias = (128 << kShift) + (1 << (kShift - 1));

static_assert(kCbR + kCbG + kCbB == 0, "Cb row must be neutral for greys");
static_assert(kCrR + kCrG + kCrB == 0, "Cr row must be neutral for greys");

inline constexpr std::uint8_t clamp8(int v) {
  return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// 8-bit R'G'B' -> 8-bit Y' / Cb / Cr. Inputs 0..255; results stay inside the
// legal limited range for every legal input (clamp is belt and braces).
inline constexpr std::uint8_t luma(int r, int g, int b) {
  return clamp8((kYr * r + kYg * g + kYb * b + kLumaBias) >> kShift);
}
inline constexpr std::uint8_t cb(int r, int g, int b) {
  return clamp8((kCbR * r + kCbG * g + kCbB * b + kChromaBias) >> kShift);
}
inline constexpr std::uint8_t cr(int r, int g, int b) {
  return clamp8((kCrR * r + kCrG * g + kCrB * b + kChromaBias) >> kShift);
}

// HLSL source fragment for the D3D11 tap shaders: the same matrix on [0,1] UNORM
// values (the R8 / R8G8 UNORM render-target store rounds to nearest). Weights
// are kK* * 219/255 and the chroma rows * 224/255, offsets 16/255 and 128/255.
#define COREVIDEO_BT709_LIMITED_HLSL                                              \
  "static const float3 kBt709Y  = float3(0.2126, 0.7152, 0.0722) * (219.0 / 255.0);\n" \
  "static const float3 kBt709Cb = float3(-0.2126 / 1.8556, -0.7152 / 1.8556, 0.5) * (224.0 / 255.0);\n" \
  "static const float3 kBt709Cr = float3(0.5, -0.7152 / 1.5748, -0.0722 / 1.5748) * (224.0 / 255.0);\n"

}  // namespace corevideo::modules::bt709
