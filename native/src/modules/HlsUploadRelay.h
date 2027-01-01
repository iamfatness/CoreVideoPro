#pragma once

// #1329: certificate-checked https HLS uploads on Windows.
//
// Upstream FFmpeg's hls muxer forwards no TLS option to its playlist, segment
// and delete uploads (libavformat/hlsenc.c set_http_options), and the tls
// protocol (schannel in the Windows build) verifies nothing unless asked, so an
// https HLS destination uploaded to a server with ANY certificate (confirmed on
// the owner's PC 2027-01-01: self-signed, wrong-name origin on 127.0.0.1 took
// every segment). The Mac fixes it with a patched FFmpeg; Windows installs a
// prebuilt one. Owner ruling 2027-01-01: relay the uploads through the core.
//
// FFmpeg uploads plain HTTP to a loopback port the core owns, under a random
// path token. The relay forwards each request (method, path, body, streamed)
// to the real https origin over WinHTTP, which checks the certificate chain,
// name and dates against the Windows certificate store. A refused certificate
// is refused BEFORE any request byte leaves the machine, and the relay records
// why. FFmpeg never learns: it reads an upload's response non-blocking and
// ignores errors, so the SENDER polls the relay and fails the destination.
//
// The pure half (URL mapping, request-head parsing, error classification) is
// platform-neutral and unit-tested everywhere; the relay itself is Windows.

#include "modules/HlsTlsPolicy.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace corevideo::modules {

struct HlsRelayOrigin {
  bool valid = false;
  bool secure = false;          // https
  std::string host;             // no brackets for IPv6
  int port = 0;
  std::string userinfo;         // "user:pass" or empty (kept for FFmpeg's Basic auth)
  std::string pathAndQuery;     // "/live/index.m3u8?x=1", always starts with '/'
};

// http:// or https:// only. The relay is used for https; http is accepted so
// tests can forward to a local plain-HTTP origin.
[[nodiscard]] HlsRelayOrigin parseHlsRelayOrigin(const std::string& url);

// The URL FFmpeg is given: same path and query, on the relay's loopback port,
// under "/<token>". Userinfo is carried so FFmpeg still sends its Basic auth.
[[nodiscard]] std::string hlsRelayLocalUrl(const HlsRelayOrigin& origin, int localPort, const std::string& token);

// The origin path for a request path FFmpeg sent to the relay, or nullopt when
// it does not carry the token (anything else on the port is refused).
[[nodiscard]] std::optional<std::string> hlsRelayOriginPath(const std::string& requestPath,
                                                            const std::string& token);

struct HlsRelayRequestHead {
  std::string method;
  std::string path;
  bool chunked = false;
  std::optional<std::uint64_t> contentLength;
  bool expectContinue = false;
  // Headers forwarded to the origin (hop-by-hop, Host and framing dropped).
  std::vector<std::pair<std::string, std::string>> forwardHeaders;
};

// Parses "METHOD path HTTP/1.x\r\nName: value\r\n...\r\n\r\n" (the head only).
[[nodiscard]] std::optional<HlsRelayRequestHead> parseHlsRelayRequestHead(const std::string& head);

// WinHTTP's refusal -> the sender's certificate vocabulary. `error` is the
// WinHTTP error code, `secureFlags` the WINHTTP_CALLBACK_STATUS_FLAG_* bits its
// SECURE_FAILURE callback reported (0 if none). None for a non-TLS error.
[[nodiscard]] HlsTlsFailure classifyWinHttpTlsFailure(std::uint32_t error, std::uint32_t secureFlags);

class HlsUploadRelay {
 public:
  virtual ~HlsUploadRelay() = default;
  // The URL to give FFmpeg in place of the origin's playlist URL.
  [[nodiscard]] virtual std::string localUrl() const = 0;
  // The first certificate refusal this relay saw (None until one happens).
  [[nodiscard]] virtual HlsTlsFailure tlsFailure() const = 0;
  // Requests forwarded and answered by the origin, and requests that failed.
  [[nodiscard]] virtual std::int64_t forwardedRequests() const = 0;
  [[nodiscard]] virtual std::int64_t failedRequests() const = 0;
};

// Starts a relay for `originUrl` (an http(s) playlist URL). nullptr and `error`
// set when it cannot (not Windows, a bad URL, no loopback port, WinHTTP).
[[nodiscard]] std::unique_ptr<HlsUploadRelay> startHlsUploadRelay(const std::string& originUrl, std::string& error);

}  // namespace corevideo::modules
