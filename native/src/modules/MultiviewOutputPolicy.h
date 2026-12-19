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
  // How long to wait for the compositor's first multiview picture. The RPC
  // keeps 3 s; the COREVIDEO_MULTIVIEW_OUTPUT_URL startup path waits
  // indefinitely (kMultiviewWaitForever), logging every 10 s, because the core
  // starts long before the shell gives it Show Inputs (review of #1473).
  int pictureWaitMs = 3000;
};

inline constexpr int kMultiviewWaitForever = -1;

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
  if (request.pictureWaitMs != kMultiviewWaitForever && (request.pictureWaitMs < 100 || request.pictureWaitMs > 600000))
    return {false, "invalid-picture-wait", "pictureWaitMs must be between 100 and 600000, or -1 to wait indefinitely."};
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
      // The value ends at the next parameter, or where a log line goes on.
      const auto valueEnd = redacted.find_first_of("& \t\r\n\"'", valueStart);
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

// SECRETS (review of #1473). FFmpeg's libsrt protocol takes passphrase and
// streamid only as AVOptions: in the url query or as `-passphrase` before the
// output. FFmpeg 8.1's "-/option file" form refuses them ("Unrecognized option
// '/passphrase'", measured), so neither can leave the command line. That is
// the same exposure the shipping SRT egress and the RTMP stream key already
// have (SrtFfmpegArgs.h): visible to processes of the same user and to
// administrators, never to other users. What this output does control:
//  - logs and the snapshot only ever see redactMultiviewOutputUrl();
//  - FFmpeg's stderr echoes the full url in its errors, so it is read through
//    a pipe and every line is redacted before it reaches the log file;
//  - old logs are deleted (selectStaleMuxerLogs).
// The values of the secret query parameters, raw and percent-decoded, so a
// log line that echoes them outside a query is redacted too.
inline std::string percentDecode(const std::string& value) {
  std::string out;
  const auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '%' && i + 2 < value.size() && hex(value[i + 1]) >= 0 && hex(value[i + 2]) >= 0) {
      out.push_back(static_cast<char>(hex(value[i + 1]) * 16 + hex(value[i + 2])));
      i += 2;
    } else {
      out.push_back(value[i]);
    }
  }
  return out;
}

inline std::vector<std::string> multiviewOutputSecrets(const std::string& url) {
  std::vector<std::string> secrets;
  const auto query = url.find('?');
  if (query == std::string::npos) return secrets;
  size_t at = query + 1;
  while (at < url.size()) {
    const auto end = std::min(url.find('&', at), url.size());
    const auto pair = url.substr(at, end - at);
    const auto eq = pair.find('=');
    if (eq != std::string::npos) {
      const auto key = pair.substr(0, eq);
      const auto value = pair.substr(eq + 1);
      if ((key == "passphrase" || key == "streamid") && !value.empty()) {
        secrets.push_back(value);
        const auto decoded = percentDecode(value);
        if (decoded != value) secrets.push_back(decoded);
      }
    }
    at = end + 1;
  }
  return secrets;
}

// One FFmpeg stderr line as it may be written to disk.
inline std::string redactMuxerLogLine(const std::string& line, const std::vector<std::string>& secrets) {
  std::string out = redactMultiviewOutputUrl(line);
  for (const auto& secret : secrets) {
    if (secret.size() < 3) continue;  // too short to search for without mangling the line
    for (size_t at = out.find(secret); at != std::string::npos; at = out.find(secret, at + 3))
      out.replace(at, secret.size(), "***");
  }
  return out;
}

// Muxer logs to delete: anything older than maxAgeSeconds, and beyond the
// keepNewest most recent. Input: file names with their age in seconds.
struct MuxerLogFile {
  std::string name;
  int64_t ageSeconds = 0;
};
inline std::vector<std::string> selectStaleMuxerLogs(std::vector<MuxerLogFile> logs, size_t keepNewest = 10,
                                                     int64_t maxAgeSeconds = 3 * 24 * 3600) {
  std::sort(logs.begin(), logs.end(), [](const auto& a, const auto& b) { return a.ageSeconds < b.ageSeconds; });
  std::vector<std::string> stale;
  for (size_t i = 0; i < logs.size(); ++i)
    if (i >= keepNewest || logs[i].ageSeconds > maxAgeSeconds) stale.push_back(logs[i].name);
  return stale;
}
inline constexpr const char* kMuxerLogPrefix = "corevideo-multiview-srt-";

// Windows command line from argv. Every element is quoted; validation has
// already refused anything that could break a quoted argument.
// Only elements with whitespace (or empty) are quoted: a quoted switch such as
// "/c" is not a switch to cmd.exe, and FFmpeg parses either form.
inline std::string quoteMultiviewArgv(const std::vector<std::string>& argv) {
  std::string line;
  for (size_t i = 0; i < argv.size(); ++i) {
    if (i) line += ' ';
    const bool quote = argv[i].empty() || argv[i].find_first_of(" \t") != std::string::npos;
    if (quote) line += '"';
    line += argv[i];
    if (quote) line += '"';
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
