#pragma once

// OGraf lane 2 Task 4: framing on the control pipe between the core and an OGraf
// target host (spec §8.1). Each frame is a 4-byte little-endian length, then that
// many bytes of UTF-8 JSON. A frame over 1 MiB is a protocol error that closes the
// channel. Header-only, shared by the core (ograf/OgrafCorePipe) and the host
// (browser-host/cef/OgrafChannel).
//
// Host -> core: {"op":"ready"}, {"op":"result", seq, instanceId, statusCode, ...},
//               {"op":"log","text"}.
// Core -> host: the harness page's messages verbatim (browser-host/ograf/harness.mjs).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace corevideo::ograf {

inline constexpr uint32_t kOgrafMaxFrameBytes = 1u << 20;

// Empty when `json` is over the limit (the caller reports it; nothing is sent).
inline std::string encodeFrame(std::string_view json) {
  if (json.size() > kOgrafMaxFrameBytes) return {};
  const auto length = static_cast<uint32_t>(json.size());
  std::string out;
  out.reserve(4 + json.size());
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((length >> (8 * i)) & 0xFFu));
  out.append(json);
  return out;
}

class FrameDecoder {
 public:
  // Appends bytes; returns the frames completed by them. An oversized length
  // sets `error`, and the decoder stays failed (every later push sets it too).
  std::vector<std::string> push(std::string_view bytes, std::string& error) {
    std::vector<std::string> frames;
    if (failed_) {
      error = failure_;
      return frames;
    }
    buffer_.append(bytes);
    size_t offset = 0;
    while (buffer_.size() - offset >= 4) {
      uint32_t length = 0;
      for (int i = 0; i < 4; ++i)
        length |= static_cast<uint32_t>(static_cast<unsigned char>(buffer_[offset + i])) << (8 * i);
      if (length > kOgrafMaxFrameBytes) {
        failed_ = true;
        failure_ = "OGraf channel frame of " + std::to_string(length) + " bytes exceeds 1 MiB";
        error = failure_;
        buffer_.clear();
        return frames;
      }
      if (buffer_.size() - offset - 4 < length) break;
      frames.emplace_back(buffer_, offset + 4, length);
      offset += 4 + length;
    }
    buffer_.erase(0, offset);
    return frames;
  }

  [[nodiscard]] bool failed() const { return failed_; }

 private:
  std::string buffer_;
  bool failed_ = false;
  std::string failure_;
};

}  // namespace corevideo::ograf
