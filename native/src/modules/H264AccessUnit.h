#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// H.264 access units for WebRTC (CVP Remote, docs/reference/remote-video-whip.md).
//
// The hardware encoder hands over one access unit per callback. Media Foundation
// emits Annex-B (start codes); some encoders emit AVCC (4-byte big-endian NAL
// lengths). WebRTC's RTP packetizer (RFC 6184) takes NAL units, and a browser
// that joins mid-stream, or recovers from loss with a PLI, can only start
// decoding at an IDR that carries its SPS and PPS. This normalizer:
//   - accepts Annex-B (3- or 4-byte start codes) or AVCC and always returns
//     Annex-B with 4-byte start codes;
//   - drops access unit delimiters (NAL 9) and filler (NAL 12): RTP marks the
//     end of a picture with the marker bit, and filler is CBR padding the
//     network should not carry;
//   - remembers the last SPS (7) and PPS (8) and puts them in front of every
//     IDR (5) that arrives without them.
// Pure and header-only so it is tested without an encoder.

namespace corevideo::modules {

enum class H264Framing { AnnexB, Avcc, Unknown };

struct H264NalView {
  const uint8_t* data = nullptr;  // first byte is the NAL header
  size_t size = 0;
  [[nodiscard]] int type() const { return size > 0 ? (data[0] & 0x1F) : -1; }
};

[[nodiscard]] inline size_t h264StartCodeLength(const uint8_t* p, size_t remaining) {
  if (remaining >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) return 4;
  if (remaining >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) return 3;
  return 0;
}

// AVCC is recognised only when the 4-byte lengths walk the buffer exactly and
// every NAL header has its forbidden bit clear; anything else that starts with
// a start code is Annex-B.
[[nodiscard]] inline H264Framing detectH264Framing(const uint8_t* data, size_t size) {
  if (!data || size < 4) return H264Framing::Unknown;
  if (h264StartCodeLength(data, size) > 0) return H264Framing::AnnexB;
  size_t offset = 0;
  while (offset + 4 <= size) {
    const size_t length = (static_cast<size_t>(data[offset]) << 24) | (static_cast<size_t>(data[offset + 1]) << 16) |
                          (static_cast<size_t>(data[offset + 2]) << 8) | static_cast<size_t>(data[offset + 3]);
    offset += 4;
    if (length == 0 || length > size - offset) return H264Framing::Unknown;
    if (data[offset] & 0x80) return H264Framing::Unknown;
    offset += length;
  }
  return offset == size ? H264Framing::Avcc : H264Framing::Unknown;
}

[[nodiscard]] inline std::vector<H264NalView> splitH264AnnexB(const uint8_t* data, size_t size) {
  std::vector<H264NalView> nals;
  size_t i = 0;
  size_t start = SIZE_MAX;
  while (i < size) {
    const size_t sc = h264StartCodeLength(data + i, size - i);
    if (sc > 0) {
      if (start != SIZE_MAX && i > start) nals.push_back({data + start, i - start});
      i += sc;
      start = i;
      continue;
    }
    ++i;
  }
  if (start != SIZE_MAX && size > start) nals.push_back({data + start, size - start});
  // Trailing zero bytes before the next start code belong to no NAL
  // (trailing_zero_8bits); trim them so a NAL never ends in 0x00.
  for (auto& nal : nals) {
    while (nal.size > 1 && nal.data[nal.size - 1] == 0) --nal.size;
  }
  return nals;
}

[[nodiscard]] inline std::vector<H264NalView> splitH264Avcc(const uint8_t* data, size_t size) {
  std::vector<H264NalView> nals;
  size_t offset = 0;
  while (offset + 4 <= size) {
    const size_t length = (static_cast<size_t>(data[offset]) << 24) | (static_cast<size_t>(data[offset + 1]) << 16) |
                          (static_cast<size_t>(data[offset + 2]) << 8) | static_cast<size_t>(data[offset + 3]);
    offset += 4;
    if (length == 0 || length > size - offset) break;
    nals.push_back({data + offset, length});
    offset += length;
  }
  return nals;
}

struct WebRtcAccessUnit {
  std::vector<uint8_t> annexB;  // 4-byte start codes, no AUD/filler
  bool idr = false;
  bool carriedParameterSets = false;   // the encoder's own SPS+PPS were in this unit
  bool injectedParameterSets = false;  // cached SPS+PPS were put in front of this IDR
  bool missingParameterSets = false;   // an IDR with no SPS/PPS known yet (undecodable)
  int nalCount = 0;
};

class H264ParameterSetCache {
 public:
  [[nodiscard]] WebRtcAccessUnit normalize(const uint8_t* data, size_t size) {
    WebRtcAccessUnit out;
    const auto framing = detectH264Framing(data, size);
    if (framing == H264Framing::Unknown) return out;
    const auto nals = framing == H264Framing::Avcc ? splitH264Avcc(data, size) : splitH264AnnexB(data, size);
    bool sawSps = false, sawPps = false;
    for (const auto& nal : nals) {
      if (nal.type() == 5) out.idr = true;
      if (nal.type() == 7) {
        sawSps = true;
        sps_.assign(nal.data, nal.data + nal.size);
      } else if (nal.type() == 8) {
        sawPps = true;
        pps_.assign(nal.data, nal.data + nal.size);
      }
    }
    out.carriedParameterSets = sawSps && sawPps;
    out.annexB.reserve(size + sps_.size() + pps_.size() + 16);
    if (out.idr && !(sawSps && sawPps)) {
      if (!sps_.empty() && !pps_.empty()) {
        if (!sawSps) append(out.annexB, sps_.data(), sps_.size());
        if (!sawPps) append(out.annexB, pps_.data(), pps_.size());
        out.injectedParameterSets = true;
        out.nalCount += (sawSps ? 0 : 1) + (sawPps ? 0 : 1);
      } else {
        out.missingParameterSets = true;
      }
    }
    for (const auto& nal : nals) {
      const int type = nal.type();
      if (type == 9 || type == 12) continue;  // AUD, filler
      append(out.annexB, nal.data, nal.size);
      ++out.nalCount;
    }
    return out;
  }

  [[nodiscard]] bool hasParameterSets() const { return !sps_.empty() && !pps_.empty(); }
  void reset() {
    sps_.clear();
    pps_.clear();
  }

 private:
  static void append(std::vector<uint8_t>& out, const uint8_t* nal, size_t size) {
    static constexpr uint8_t kStart[4] = {0, 0, 0, 1};
    out.insert(out.end(), kStart, kStart + 4);
    out.insert(out.end(), nal, nal + size);
  }
  std::vector<uint8_t> sps_;
  std::vector<uint8_t> pps_;
};

}  // namespace corevideo::modules
