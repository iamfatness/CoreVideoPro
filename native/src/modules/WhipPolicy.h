#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Pure policy for the remote video output (set-remote-video-output, the WHIP
// publisher; docs/reference/remote-video-whip.md). Header-only and free of
// libdatachannel and WinHTTP so every rule here is unit-tested on its own.

namespace corevideo::modules {

// ---- request -------------------------------------------------------------------

struct RemoteVideoOutputRequest {
  bool enabled = false;
  std::string whipUrl;      // http(s)://host[:port]/path
  std::string bearerToken;  // optional; never logged, never in status
  int fps = 30;             // 30 | 60
  int videoKbps = 4000;     // the ceiling; congestion control works below it
  bool multiview = true;    // tracks: "multiview"
  bool programAudio = true;  // tracks: "pgm-audio"
  bool monitorAudio = true;  // tracks: "monitor-audio"
  std::vector<std::string> iceServers;  // optional stun:/turn: URLs
  int width = 1920;
  int height = 1080;
  // How long the shared encode waits for the first multiview picture: 3 s over
  // the RPC; -1 (forever, logged every 10 s) for the startup environment path,
  // which runs before the shell has given the core any Show Inputs.
  int pictureWaitMs = 3000;
};

struct RemoteVideoValidation {
  bool ok = true;
  std::string reason;   // stable id
  std::string message;  // the operator sentence
  uint64_t revision = 0;  // accepted: the request revision the status will echo (remoteVideoOutput.revision)
};

// A parked failure that can clear by waiting, so the shell retries the same
// request while CVP Remote still wants video (remote-protocol.md section 9):
// the multiview not rendering yet (just after start), no exporter yet (the
// monitor renderer restarting), its encoder export not
// created yet, the encoder busy (an ISO or stream holds the sessions), slow or
// reset. The WHIP network reasons are not here: the publisher reconnects them
// itself (state reconnecting). A refused token or URL, no Location, no hardware
// encoder and a build without WebRTC cannot change by waiting.
[[nodiscard]] inline bool isRetryableParkedReason(const std::string& reason) {
  return reason == "no-multiview-picture" || reason == "no-multiview-exporter" || reason == "multiview-export-failed" ||
         reason == "no-free-encoder-session" || reason == "encoder-start-timeout" || reason == "encoder-unhealthy";
}

inline constexpr int kRemoteVideoMinKbps = 300;
inline constexpr int kRemoteVideoMaxKbps = 20000;

[[nodiscard]] inline bool whipUrlHasSafeCharacters(const std::string& url) {
  for (unsigned char c : url) {
    if (c <= 0x20 || c >= 0x7F || c == '"' || c == '\\' || c == '<' || c == '>' || c == '`') return false;
  }
  return true;
}

[[nodiscard]] inline bool startsWithNoCase(const std::string& s, const char* prefix) {
  size_t i = 0;
  for (; prefix[i]; ++i) {
    if (i >= s.size() || std::tolower(static_cast<unsigned char>(s[i])) != prefix[i]) return false;
  }
  return true;
}

[[nodiscard]] inline RemoteVideoValidation validateRemoteVideoRequest(const RemoteVideoOutputRequest& r) {
  const auto refuse = [](const char* reason, std::string message) {
    return RemoteVideoValidation{false, reason, std::move(message)};
  };
  if (!r.enabled) return {};
  if (r.whipUrl.empty()) return refuse("missing-whip-url", "set-remote-video-output needs whipUrl when enabled.");
  if (!startsWithNoCase(r.whipUrl, "https://") && !startsWithNoCase(r.whipUrl, "http://"))
    return refuse("unsupported-protocol", "whipUrl must be an http:// or https:// WHIP endpoint.");
  if (r.whipUrl.size() > 2048 || !whipUrlHasSafeCharacters(r.whipUrl))
    return refuse("invalid-whip-url", "whipUrl has whitespace, quotes or non-ASCII characters.");
  const auto hostStart = r.whipUrl.find("://") + 3;
  if (hostStart >= r.whipUrl.size() || r.whipUrl[hostStart] == '/' || r.whipUrl[hostStart] == ':')
    return refuse("invalid-whip-url", "whipUrl has no host.");
  if (r.bearerToken.size() > 4096) return refuse("invalid-bearer-token", "bearerToken is longer than 4096 bytes.");
  for (unsigned char c : r.bearerToken) {
    if (c <= 0x20 || c >= 0x7F) return refuse("invalid-bearer-token", "bearerToken must be printable ASCII without spaces.");
  }
  if (r.fps != 30 && r.fps != 60) return refuse("invalid-fps", "fps must be 30 or 60.");
  if (r.videoKbps < kRemoteVideoMinKbps || r.videoKbps > kRemoteVideoMaxKbps)
    return refuse("invalid-bitrate", "videoKbps must be 300-20000.");
  if (r.width < 320 || r.height < 180 || r.width > 3840 || r.height > 2160 || (r.width % 2) || (r.height % 2))
    return refuse("invalid-size", "width/height must be even, 320x180 to 3840x2160.");
  if (r.pictureWaitMs != -1 && (r.pictureWaitMs < 100 || r.pictureWaitMs > 600000))
    return refuse("invalid-picture-wait", "pictureWaitMs must be 100-600000, or -1 to wait indefinitely.");
  if (!r.multiview && !r.programAudio && !r.monitorAudio)
    return refuse("no-tracks", "tracks must name at least one of multiview, pgm-audio, monitor-audio.");
  for (const auto& ice : r.iceServers) {
    if (!(startsWithNoCase(ice, "stun:") || startsWithNoCase(ice, "turn:") || startsWithNoCase(ice, "turns:")) ||
        ice.size() > 512 || !whipUrlHasSafeCharacters(ice))
      return refuse("invalid-ice-server", "iceServers entries must be stun:, turn: or turns: URLs.");
  }
  return {};
}

// Everything after the path is dropped and any user:password@ is masked: a
// WHIP URL may carry a token in its query (Cloudflare Realtime does not, other
// ingests do), and status and logs never show one.
[[nodiscard]] inline std::string redactWhipUrl(const std::string& url) {
  std::string out = url;
  const auto query = out.find_first_of("?#");
  if (query != std::string::npos) out = out.substr(0, query) + "?<redacted>";
  const auto scheme = out.find("://");
  if (scheme != std::string::npos) {
    const auto hostStart = scheme + 3;
    const auto pathStart = out.find('/', hostStart);
    const auto at = out.find('@', hostStart);
    if (at != std::string::npos && (pathStart == std::string::npos || at < pathStart))
      out = out.substr(0, hostStart) + "<redacted>@" + out.substr(at + 1);
  }
  return out;
}

// RFC 9725: the 201's Location is the WHIP session URL, possibly relative.
[[nodiscard]] inline std::string resolveWhipLocation(const std::string& endpoint, const std::string& location) {
  if (location.empty()) return {};
  if (startsWithNoCase(location, "http://") || startsWithNoCase(location, "https://")) return location;
  const auto scheme = endpoint.find("://");
  if (scheme == std::string::npos) return {};
  const auto hostStart = scheme + 3;
  auto pathStart = endpoint.find('/', hostStart);
  const auto queryStart = endpoint.find_first_of("?#", hostStart);
  if (pathStart == std::string::npos || (queryStart != std::string::npos && queryStart < pathStart))
    pathStart = queryStart == std::string::npos ? endpoint.size() : queryStart;
  const std::string origin = endpoint.substr(0, pathStart);
  if (location.rfind("//", 0) == 0) return endpoint.substr(0, scheme + 1) + location;
  if (location[0] == '/') return origin + location;
  // Relative to the endpoint's directory.
  std::string path = endpoint.substr(pathStart, (queryStart == std::string::npos ? endpoint.size() : queryStart) - pathStart);
  const auto slash = path.rfind('/');
  path = slash == std::string::npos ? "/" : path.substr(0, slash + 1);
  return origin + path + location;
}

// ---- WHIP HTTP outcome ---------------------------------------------------------

enum class WhipFailureKind { None, Retry, Permanent, Superseded };

struct WhipHttpVerdict {
  WhipFailureKind kind = WhipFailureKind::None;
  std::string reason;  // "whip-http-<code>", "whip-unreachable", "whip-no-answer", "whip-no-location", "whip-superseded"
};

// 201 with an SDP answer and a Location is success. 4xx other than 408/429 is
// the request itself (bad URL, expired or wrong token): retrying cannot help,
// so the output parks in "failed". 5xx, 408, 429 and transport errors are the
// network or the ingest: reconnect with backoff. 409 is the CVP Remote gateway
// saying a newer POST from this CVP already won (remote-protocol.md §9): this
// attempt ends quietly, never "failed", and never touches the newer session.
[[nodiscard]] inline WhipHttpVerdict classifyWhipResponse(int status, bool transportError, bool hasAnswer,
                                                          bool hasLocation) {
  if (transportError || status == 0) return {WhipFailureKind::Retry, "whip-unreachable"};
  if (status == 201 || status == 200) {
    if (!hasAnswer) return {WhipFailureKind::Retry, "whip-no-answer"};
    if (!hasLocation) return {WhipFailureKind::Permanent, "whip-no-location"};
    return {};
  }
  if (status == 409) return {WhipFailureKind::Superseded, "whip-superseded"};
  const std::string reason = "whip-http-" + std::to_string(status);
  if (status >= 400 && status < 500 && status != 408 && status != 429) return {WhipFailureKind::Permanent, reason};
  return {WhipFailureKind::Retry, reason};
}

// A DELETE's outcome, for the log only: teardown never retries and never sets
// an error. 404 means the ingest already retired the session (the gateway's
// grace disable, a CVP link drop, or a newer publish): that is success.
[[nodiscard]] inline const char* whipDeleteOutcome(int status, bool transportError) {
  if (transportError || status == 0) return "unreachable";
  if (status >= 200 && status < 300) return "deleted";
  if (status == 404) return "already-retired";
  return "refused";
}

// Reconnect backoff: 1, 2, 4, 8, 16, 30, 30 ... seconds.
[[nodiscard]] inline int whipReconnectDelayMs(int attempt) {
  if (attempt <= 0) return 1000;
  const int shift = std::min(attempt, 5);
  return std::min(30000, 1000 << shift);
}

// ---- congestion: loss-based step-down, REMB cap ------------------------------------
//
// libdatachannel exposes REMB (RembHandler) but no transport-wide congestion
// control estimator, and an SFU in the middle (Cloudflare Realtime, MediaMTX)
// answers with receiver reports, NACKs and PLIs rather than REMB. So the
// controller works from the RTCP receiver report's fraction lost, once a
// second: heavy loss steps down hard, moderate loss steps down gently, a clean
// window of 5 s steps up 8 %, never above the configured ceiling and never below
// a floor. A REMB, when one arrives, caps the target. The encode is a separate
// hardware session, so this only ever lowers the REMOTE stream's bitrate; it
// cannot take bits or sessions from Program recording or streaming, and backing
// off protects a venue uplink the Program stream shares.

class WhipBitrateController {
 public:
  WhipBitrateController() = default;
  explicit WhipBitrateController(int ceilingKbps) { reset(ceilingKbps); }

  void reset(int ceilingKbps) {
    ceilingKbps_ = std::max(kRemoteVideoMinKbps, ceilingKbps);
    floorKbps_ = std::max(kRemoteVideoMinKbps, ceilingKbps_ / 8);
    targetKbps_ = ceilingKbps_;
    cleanSeconds_ = 0;
    rembKbps_ = 0;
  }

  // Once per second. lossFraction 0..1 from the latest receiver report (or
  // negative when no report arrived this second, which changes nothing).
  // Returns true when the target changed.
  bool onSecond(double lossFraction) {
    const int before = targetKbps_;
    if (lossFraction >= 0) {
      if (lossFraction > 0.10) {
        targetKbps_ = static_cast<int>(targetKbps_ * 0.70);
        cleanSeconds_ = 0;
      } else if (lossFraction > 0.02) {
        targetKbps_ = static_cast<int>(targetKbps_ * 0.85);
        cleanSeconds_ = 0;
      } else if (lossFraction < 0.01) {
        if (++cleanSeconds_ >= 5) {
          targetKbps_ = static_cast<int>(targetKbps_ * 1.08) + 1;
          cleanSeconds_ = 0;
        }
      } else {
        cleanSeconds_ = 0;
      }
    }
    clamp();
    return targetKbps_ != before;
  }

  bool onRemb(int kbps) {
    const int before = targetKbps_;
    rembKbps_ = kbps;
    clamp();
    return targetKbps_ != before;
  }

  [[nodiscard]] int targetKbps() const { return targetKbps_; }
  [[nodiscard]] int ceilingKbps() const { return ceilingKbps_; }
  [[nodiscard]] int floorKbps() const { return floorKbps_; }

 private:
  void clamp() {
    int cap = ceilingKbps_;
    if (rembKbps_ > 0) cap = std::min(cap, std::max(floorKbps_, rembKbps_));
    targetKbps_ = std::clamp(targetKbps_, floorKbps_, cap);
  }
  int ceilingKbps_ = 4000;
  int floorKbps_ = 500;
  int targetKbps_ = 4000;
  int cleanSeconds_ = 0;
  int rembKbps_ = 0;
};

// ---- RTCP from the receiver -----------------------------------------------------
//
// Parses a compound RTCP packet (RFC 3550, 4585, 5104, draft-alvestrand-rmcat-
// remb) for the feedback a sender acts on. Only blocks about `mediaSsrc` count.

struct RtcpFeedback {
  int receiverReports = 0;       // RR/SR report blocks about the SSRC
  int fractionLost = -1;         // 0..255 from the last block, -1 none
  int64_t cumulativeLost = -1;
  uint32_t jitter = 0;
  uint32_t lastSr = 0;           // LSR: middle 32 bits of the SR's NTP time
  uint32_t delaySinceLastSr = 0; // DLSR, 1/65536 s
  int nackPackets = 0;           // generic NACK FCI entries
  int nackLostPackets = 0;       // PID + BLP bits
  int pli = 0;
  int fir = 0;
  int64_t rembBps = -1;
};

[[nodiscard]] inline uint32_t rtcpRead32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

// True for an RTCP packet (payload types 192-223 per RFC 5761 demux), false for RTP.
[[nodiscard]] inline bool looksLikeRtcp(const uint8_t* data, size_t size) {
  return size >= 8 && (data[0] >> 6) == 2 && data[1] >= 192 && data[1] <= 223;
}

inline void parseRtcpFeedback(const uint8_t* data, size_t size, uint32_t mediaSsrc, RtcpFeedback& fb) {
  size_t offset = 0;
  while (offset + 4 <= size) {
    const uint8_t* p = data + offset;
    if ((p[0] >> 6) != 2) return;
    const int count = p[0] & 0x1F;
    const int pt = p[1];
    const size_t length = (static_cast<size_t>((p[2] << 8) | p[3]) + 1) * 4;
    if (length > size - offset) return;
    const auto reportBlocks = [&](size_t first) {
      for (int i = 0; i < count; ++i) {
        const size_t b = first + static_cast<size_t>(i) * 24;
        if (b + 24 > length) return;
        const uint8_t* block = p + b;
        if (rtcpRead32(block) != mediaSsrc) continue;
        ++fb.receiverReports;
        fb.fractionLost = block[4];
        const int32_t lost24 = (static_cast<int32_t>(block[5]) << 16) | (block[6] << 8) | block[7];
        fb.cumulativeLost = (lost24 & 0x800000) ? lost24 - 0x1000000 : lost24;
        fb.jitter = rtcpRead32(block + 12);
        fb.lastSr = rtcpRead32(block + 16);
        fb.delaySinceLastSr = rtcpRead32(block + 20);
      }
    };
    if (pt == 200 && length >= 28) {
      reportBlocks(28);  // SR: header 8 + sender info 20
    } else if (pt == 201) {
      reportBlocks(8);
    } else if ((pt == 205 || pt == 206) && length >= 12) {
      const uint32_t target = rtcpRead32(p + 8);
      if (pt == 205 && count == 1 && target == mediaSsrc) {  // generic NACK
        for (size_t f = 12; f + 4 <= length; f += 4) {
          ++fb.nackPackets;
          const uint16_t blp = static_cast<uint16_t>((p[f + 2] << 8) | p[f + 3]);
          int lost = 1;
          for (uint16_t bits = blp; bits; bits &= static_cast<uint16_t>(bits - 1)) ++lost;
          fb.nackLostPackets += lost;
        }
      } else if (pt == 206 && count == 1 && target == mediaSsrc) {
        ++fb.pli;
      } else if (pt == 206 && count == 4) {  // FIR: the SSRC is in the FCI
        for (size_t f = 12; f + 8 <= length; f += 8) {
          if (rtcpRead32(p + f) == mediaSsrc) ++fb.fir;
        }
      } else if (pt == 206 && count == 15 && length >= 20 && p[12] == 'R' && p[13] == 'E' && p[14] == 'M' &&
                 p[15] == 'B') {
        const int ssrcCount = p[16];
        const int exp = p[17] >> 2;
        const uint64_t mantissa = (static_cast<uint64_t>(p[17] & 0x03) << 16) | (p[18] << 8) | p[19];
        bool forUs = ssrcCount == 0;
        for (int i = 0; i < ssrcCount && 20 + static_cast<size_t>(i) * 4 + 4 <= length; ++i)
          if (rtcpRead32(p + 20 + i * 4) == mediaSsrc) forUs = true;
        if (forUs) fb.rembBps = static_cast<int64_t>(mantissa << exp);
      }
    }
    offset += length;
  }
}

// Round trip from a receiver report (RFC 3550 6.4.1), in ms; -1 when the block
// does not refer to a sender report we sent.
[[nodiscard]] inline double rtcpRoundTripMs(uint64_t ntpNow, uint32_t lastSr, uint32_t delaySinceLastSr) {
  if (lastSr == 0) return -1;
  const uint32_t now32 = static_cast<uint32_t>(ntpNow >> 16);
  const uint32_t rtt = now32 - lastSr - delaySinceLastSr;
  if (rtt > (60u << 16)) return -1;  // nonsense: over a minute
  return static_cast<double>(rtt) * 1000.0 / 65536.0;
}

}  // namespace corevideo::modules
