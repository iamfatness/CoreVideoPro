#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

// ONE FRAME OF LATENCY IN FFMPEG'S H.264/HEVC PARSER (remote multiview spike,
// docs/reference/remote-multiview-spike.md, review of #1473).
//
// The NVIDIA Media Foundation encoders start every access unit with an access
// unit delimiter. FFmpeg's H.264 and HEVC parsers end an access unit only when
// they see the NEXT one begin, so whatever FFmpeg muxes a hardware access unit
// (a raw elementary-stream pipe, or the sender's internal TS envelope) held each
// picture for a whole frame period, waiting for the following AUD.
//
// moveLeadingAudToEnd() removes the access unit's own leading AUD and appends a
// generic one (H.264 primary_pic_type 7, HEVC pic_type 2: "any slice type",
// valid for whatever picture follows) after it. Concatenated, the byte stream
// differs from the encoder's only in that: the first delimiter is gone and one
// delimiter follows the last picture. FFmpeg's parser then closes each picture
// as soon as it arrives. Network-facing muxers write a conformant AUD at the
// start of each access unit themselves (FFmpeg's MPEG-TS muxer inserts one).
//
// Only for bytes that go to an FFmpeg parser. Never for a container written
// in-core per access unit with its own framing (MP4 recording).
namespace corevideo::modules {

enum class AnnexBCodec { H264, Hevc };

[[nodiscard]] inline bool annexBCodecFromName(std::string_view codec, AnnexBCodec& out) {
  if (codec == "h264") { out = AnnexBCodec::H264; return true; }
  if (codec == "hevc" || codec == "h265") { out = AnnexBCodec::Hevc; return true; }
  return false;
}

// Length of a leading AUD NAL unit (start code included), 0 when the access
// unit does not start with one.
[[nodiscard]] inline size_t leadingAudBytes(const uint8_t* data, size_t size, AnnexBCodec codec) {
  if (!data) return 0;
  size_t header = 0;
  if (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) header = 4;
  else if (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) header = 3;
  else return 0;
  if (header >= size) return 0;
  const bool aud = codec == AnnexBCodec::H264 ? (data[header] & 0x1F) == 9 : ((data[header] >> 1) & 0x3F) == 35;
  if (!aud) return 0;
  // The AUD runs to the next start code (00 00 01), or to the end.
  for (size_t i = header + 1; i + 2 < size; ++i)
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) return (i > header + 1 && data[i - 1] == 0) ? i - 1 : i;
  return size;
}

[[nodiscard]] inline std::vector<uint8_t> moveLeadingAudToEnd(const uint8_t* data, size_t size, AnnexBCodec codec) {
  static constexpr uint8_t kH264Aud[] = {0x00, 0x00, 0x00, 0x01, 0x09, 0xF0};
  static constexpr uint8_t kHevcAud[] = {0x00, 0x00, 0x00, 0x01, 0x46, 0x01, 0x50};
  const size_t skip = leadingAudBytes(data, size, codec);
  const uint8_t* aud = codec == AnnexBCodec::H264 ? kH264Aud : kHevcAud;
  const size_t audSize = codec == AnnexBCodec::H264 ? sizeof(kH264Aud) : sizeof(kHevcAud);
  std::vector<uint8_t> out;
  out.reserve(size - skip + audSize);
  if (data && size > skip) out.insert(out.end(), data + skip, data + size);
  out.insert(out.end(), aud, aud + audSize);
  return out;
}

// The shipping RTMP/SRT/HLS GPU-direct sender applies it when this is true.
// COREVIDEO_GPU_ENCODE_AUD_AT_END=0|1 overrides (kill switch / A-B legs).
inline constexpr bool kShippingAudAtEndDefault = false;
[[nodiscard]] inline bool shippingAudAtEndEnabled() {
  const char* value = std::getenv("COREVIDEO_GPU_ENCODE_AUD_AT_END");
  if (!value || !*value) return kShippingAudAtEndDefault;
  return value[0] != '0';
}

}  // namespace corevideo::modules
