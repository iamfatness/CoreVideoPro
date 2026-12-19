#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// Pure, unit-tested rules for set-multiview-output (remote multiview spike,
// docs/reference/remote-multiview-spike.md). No platform types.

namespace corevideo::modules {

struct MultiviewOutputRequest {
  bool enabled = false;
  std::string url;          // srt://host:port?options
  int bitrateKbps = 4000;
  int fps = 30;
  // The spike encodes at 1080p; the multiview canvas is scaled to this by the
  // encoder's video processor when it differs (a 4K canvas, for example).
  int width = 1920;
  int height = 1080;
};

struct MultiviewOutputValidation {
  bool ok = false;
  std::string reason;   // stable id, e.g. "invalid-url"
  std::string message;  // operator/log sentence
};

inline constexpr int kMultiviewOutputMinBitrateKbps = 500;
inline constexpr int kMultiviewOutputMaxBitrateKbps = 20000;
inline constexpr int kMultiviewOutputMinFps = 10;
inline constexpr int kMultiviewOutputMaxFps = 60;
inline constexpr size_t kMultiviewOutputMaxUrlBytes = 1024;

// The url becomes ONE quoted argument on a Windows command line. Anything that
// could close the quote or start another argument is refused outright rather
// than escaped: a srt:// URL never needs a quote, a backslash, whitespace or a
// control character.
inline bool multiviewOutputUrlCharactersSafe(const std::string& url) {
  for (const unsigned char ch : url) {
    if (ch <= 0x20 || ch >= 0x7F) return false;
    if (ch == '"' || ch == '\\') return false;
  }
  return true;
}

inline MultiviewOutputValidation validateMultiviewOutputRequest(const MultiviewOutputRequest& request) {
  if (!request.enabled) return {true, {}, {}};
  if (request.url.empty())
    return {false, "missing-url", "set-multiview-output needs url (srt://host:port...)."};
  if (request.url.size() > kMultiviewOutputMaxUrlBytes)
    return {false, "invalid-url", "The multiview output url is longer than 1024 bytes."};
  if (request.url.rfind("srt://", 0) != 0)
    return {false, "unsupported-protocol", "The multiview output spike only sends SRT (srt://...)."};
  if (request.url.size() <= 6 || request.url[6] == ':' || request.url[6] == '?' || request.url[6] == '/')
    return {false, "invalid-url", "The multiview output url has no host."};
  if (!multiviewOutputUrlCharactersSafe(request.url))
    return {false, "invalid-url",
            "The multiview output url contains whitespace, quotes, backslashes or non-ASCII characters."};
  if (request.bitrateKbps < kMultiviewOutputMinBitrateKbps || request.bitrateKbps > kMultiviewOutputMaxBitrateKbps)
    return {false, "invalid-bitrate", "bitrateKbps must be between 500 and 20000."};
  if (request.fps < kMultiviewOutputMinFps || request.fps > kMultiviewOutputMaxFps)
    return {false, "invalid-fps", "fps must be between 10 and 60."};
  if (request.width < 320 || request.height < 180 || request.width > 3840 || request.height > 2160 ||
      (request.width % 2) != 0 || (request.height % 2) != 0)
    return {false, "invalid-size", "width/height must be even and between 320x180 and 3840x2160."};
  return {true, {}, {}};
}

// Hide a passphrase or stream id before a url reaches a log or the snapshot.
inline std::string redactMultiviewOutputUrl(const std::string& url) {
  std::string redacted = url;
  for (const std::string needle : {"passphrase=", "streamid="}) {
    size_t from = 0;
    for (;;) {
      const auto start = redacted.find(needle, from);
      if (start == std::string::npos) break;
      const auto valueStart = start + needle.size();
      const auto valueEnd = redacted.find('&', valueStart);
      redacted.replace(valueStart, valueEnd == std::string::npos ? std::string::npos : valueEnd - valueStart, "***");
      from = valueStart + 3;
    }
  }
  return redacted;
}

// FFmpeg is only the MPEG-TS muxer and SRT transport here: the hardware
// encoder already produced Annex-B H.264 without B-frames. Arguments chosen
// for latency, each one load-bearing:
//  - wallclock timestamps + -r: a raw elementary stream has no clock (the
//    shipping GPU-direct sender's rule, gpu-direct-encode.md);
//  - small probe/analysis: do not sit on seconds of live input at start;
//  - -flush_packets 1, -muxdelay 0, -muxpreload 0: hand each access unit to
//    SRT now instead of filling a 32 KiB AVIO buffer or a 0.7 s mux delay;
//  - pkt_size 1316 is added by the caller's url when absent (7 TS packets).
inline std::vector<std::string> buildMultiviewSrtMuxArgv(const std::string& ffmpeg, const std::string& url, int fps) {
  std::string target = url;
  if (target.find("pkt_size=") == std::string::npos)
    target += (target.find('?') == std::string::npos ? "?" : "&") + std::string("pkt_size=1316");
  return {ffmpeg,
          "-hide_banner", "-nostdin", "-loglevel", "warning",
          "-fflags", "+nobuffer",
          "-use_wallclock_as_timestamps", "1", "-r", std::to_string(std::max(1, fps)),
          "-f", "h264", "-probesize", "65536", "-analyzeduration", "1",
          "-i", "pipe:0",
          "-map", "0:v:0", "-c:v", "copy",
          "-f", "mpegts", "-flush_packets", "1", "-muxdelay", "0", "-muxpreload", "0",
          target};
}

// MEASURED, 30 ms of the spike's latency (remote-multiview-spike.md): FFmpeg's
// raw H.264 parser ends an access unit only when it sees the NEXT one start.
// The NVIDIA MFT begins every access unit with an AUD, so the muxer (and the
// receiver's parser after it) held each picture one whole frame period waiting
// for the following AUD. Moving the AUD from the front of each access unit to
// its end sends the same byte stream, one picture earlier.
inline std::vector<uint8_t> closeAccessUnitNow(const uint8_t* data, size_t size) {
  static constexpr uint8_t kAud[] = {0x00, 0x00, 0x00, 0x01, 0x09, 0xF0};
  size_t skip = 0;
  if (size >= 6 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1 && (data[4] & 0x1F) == 9) skip = 6;
  else if (size >= 5 && data[0] == 0 && data[1] == 0 && data[2] == 1 && (data[3] & 0x1F) == 9) skip = 5;
  std::vector<uint8_t> out;
  out.reserve(size - skip + sizeof(kAud));
  out.insert(out.end(), data + skip, data + size);
  out.insert(out.end(), kAud, kAud + sizeof(kAud));
  return out;
}

// Windows command line from argv. Every element is quoted; validation has
// already refused anything that could break a quoted argument.
inline std::string quoteMultiviewArgv(const std::vector<std::string>& argv) {
  std::string line;
  for (size_t i = 0; i < argv.size(); ++i) {
    if (i) line += ' ';
    line += '"';
    line += argv[i];
    line += '"';
  }
  return line;
}

// Windowed rate meter for the status: frames and bytes over the last second.
struct MultiviewRateWindow {
  double fps = 0;
  double kbps = 0;
};

inline MultiviewRateWindow multiviewRate(uint64_t framesDelta, uint64_t bytesDelta, double seconds) {
  if (!(seconds > 0) || !std::isfinite(seconds)) return {};
  return {static_cast<double>(framesDelta) / seconds, static_cast<double>(bytesDelta) * 8.0 / 1000.0 / seconds};
}

}  // namespace corevideo::modules
