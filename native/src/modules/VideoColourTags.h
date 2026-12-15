#pragma once

// What a file, stream or camera SAYS its Y'CbCr is (#1452). Platform-free so
// the decision is unit-testable; MfVideoColourTags.h / the Apple writers /
// RtmpFfmpegArgs.h translate it into their own attribute vocabulary.
//
// Rule: a label always describes the samples actually written.
//   - Every Program output (recording, stream, NDI, virtual camera) is
//     converted from the R'G'B' canvas by Bt709Limited.h: BT.709 primaries,
//     BT.709 transfer, BT.709 matrix, limited range.
//   - An ISO of raw I420 is passed through untouched (no needless convert), so
//     it is labelled with the source's own matrix and range. Zoom is full-range
//     BT.709 at the core (BT709_F, limited frames expanded in the engine).

namespace corevideo::modules {

enum class ColourMatrix { Bt709, Bt601 };

struct VideoColourTags {
  ColourMatrix matrix = ColourMatrix::Bt709;
  bool fullRange = false;
  // Primaries and transfer are BT.709 for every output we write: the canvas
  // is Rec.709 SDR, and SD BT.601 camera ISOs keep 709 primaries/transfer
  // (sRGB/Rec.709 webcams), only their matrix differs.
};

inline constexpr VideoColourTags programOutputColourTags() {
  return VideoColourTags{ColourMatrix::Bt709, false};
}

inline constexpr VideoColourTags isoI420ColourTags(bool fullRange, bool bt601) {
  return VideoColourTags{bt601 ? ColourMatrix::Bt601 : ColourMatrix::Bt709, fullRange};
}

// FFmpeg option spellings (-color_range / -colorspace).
inline constexpr const char* ffmpegColourRange(const VideoColourTags& tags) {
  return tags.fullRange ? "pc" : "tv";
}
inline constexpr const char* ffmpegColourSpace(const VideoColourTags& tags) {
  return tags.matrix == ColourMatrix::Bt601 ? "smpte170m" : "bt709";
}

}  // namespace corevideo::modules
