#pragma once

// The trial output watermark (platform phase 2, ruling 2; docs/reference/cvp-licence.md P2).
//
// ONE owner-approved image, native/resources/watermark/trial-watermark.png,
// compiled into the core by scripts/generate-trial-watermark.mjs as
// TrialWatermarkImage.generated.h (premultiplied BGRA). No setting, control
// action or command can move, hide or resize it: the placement below is a pure
// function of the output size.
//
// This header is the portable half: the image, its bottom-right placement, and
// the CPU blends. blendBgraPremultiplied is the reference every GPU stage is
// judged against (D3D11 in Task 7, Metal in L4); blendI420 marks each ISO feed
// at its own size (Task 8). Both sample the image into the rect the same way
// (bilinear on premultiplied texels, texel centres aligned), so a stage that
// matches one matches the other through Bt709Limited.h.
//
// Launch-only (P2): MediaCore::setOutputWatermarkAtLaunch(true) at the first
// handshake hands trialWatermarkImage() to the compositor and the encoder;
// clearOutputWatermark() hands them nullptr and nothing can set it again in
// that process. A running show's outputs only ever go from marked to clean.

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace corevideo::compositor {

struct WatermarkImage {
  int width = 0;
  int height = 0;
  // width * height * 4 bytes, rows top to bottom, B G R A, colour premultiplied by alpha.
  std::vector<std::uint8_t> bgraPremultiplied;
};

// The approved image, built once from the generated header on first use and
// shared thereafter. Never called by a core that was not launched with the
// watermark (the licensed / default path loads nothing).
std::shared_ptr<const WatermarkImage> trialWatermarkImage();

// Placement (Global Constraints, watermark): bottom-right; height
// round(0.065 x output height), margin round(0.03 x output height), both
// even-aligned. The designer may change these two fractions in Task 13 only.
inline constexpr double kWatermarkHeightFraction = 0.065;
inline constexpr double kWatermarkMarginFraction = 0.03;
// Below this in either dimension there is no room for a legible mark: nothing is drawn.
inline constexpr int kWatermarkMinOutputSize = 64;

struct WatermarkRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  [[nodiscard]] bool empty() const { return width <= 0 || height <= 0; }
};

// Where the image of imgW x imgH lands on an outW x outH output. x, y, width and
// height are all even (4:2:0 chroma never straddles the edge), the image keeps
// its aspect ratio, and the rect always lies inside the frame: a very narrow
// output shrinks the mark to fit between the margins. Empty when the output is
// smaller than 64x64 or the image is empty.
WatermarkRect watermarkPlacement(int outW, int outH, int imgW, int imgH);

// CPU reference: premultiplied "over" of the image, scaled bilinearly into
// `rect`, onto a frameWidth x frameHeight BGRA canvas (`stride` in bytes).
// Every channel rounds half up. Pixels outside `rect`, and any part of `rect`
// outside the frame, are never written (a rect from another frame size
// cannot write out of bounds; it is clipped).
void blendBgraPremultiplied(const WatermarkImage& image, WatermarkRect rect, std::uint8_t* bgra, int stride,
                            int frameWidth, int frameHeight);

// The same "over" on I420 planes (BT.709 limited range, the colour every output
// carries; modules/Bt709Limited.h). Luma blends per pixel; chroma blends per 2x2
// block with the block's mean premultiplied colour and mean alpha, which is the
// exact 4:2:0 of the BGRA result wherever the clean frame is flat over the block.
// Rounds half up. Pixels and chroma blocks outside `rect` are never written,
// and neither is anything outside the frameWidth x frameHeight frame (chroma
// planes (frameWidth+1)/2 x (frameHeight+1)/2): a part of `rect` outside the
// frame is clipped, its positions counted as transparent.
void blendI420(const WatermarkImage& image, WatermarkRect rect, int frameWidth, int frameHeight, std::uint8_t* y,
               int yStride, std::uint8_t* u, int uStride, std::uint8_t* v, int vStride);

// The stage's state, reported as snapshot compositor.outputWatermark.state.
//   Off          no watermark (licensed, default, or cleared).
//   On           every output tap carries the mark.
//   Unavailable  the stage failed open: outputs carry the clean frame and the
//                loud warning kOutputWatermarkUnavailableWarning; never black.
//   Unsupported  this compositor has no stage (stub; Metal until L4).
enum class OutputWatermarkState { Off, On, Unavailable, Unsupported };

inline constexpr char kOutputWatermarkUnavailableWarning[] = "output-watermark-unavailable";

constexpr std::string_view outputWatermarkStateName(OutputWatermarkState state) {
  switch (state) {
    case OutputWatermarkState::On: return "on";
    case OutputWatermarkState::Unavailable: return "unavailable";
    case OutputWatermarkState::Unsupported: return "unsupported";
    case OutputWatermarkState::Off: break;
  }
  return "off";
}

}  // namespace corevideo::compositor
