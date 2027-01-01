#pragma once

// Is an https HLS upload certificate-checked? (C15 Task 8, IO-24.)
//
// Upstream ffmpeg's hls muxer forwards no TLS option to its playlist, segment
// and key uploads (libavformat/hlsenc.c set_http_options), and in 8.x the tls
// protocol verifies nothing unless asked. The pinned macOS build carries
// scripts/patches/ffmpeg-8.1.3-hlsenc-tls-options.patch, which adds the muxer
// options tls_verify and ca_file. The sender asks for verification only when
// all three hold: the address is https, it has a CA bundle to verify against,
// and the ffmpeg it launches lists both options. Otherwise it streams as
// before and says "unverified" (owner decision: warn meanwhile, never refuse).
// Pure and platform-neutral: Windows compiles and tests it too. Windows checks https
// HLS through the core's WinHTTP upload relay instead (HlsUploadRelay.h, #1329).

#include <cctype>
#include <string>
#include <string_view>

namespace corevideo::modules {

enum class HlsTlsVerification { NotApplicable, Verified, Unverified };

[[nodiscard]] inline HlsTlsVerification hlsTlsVerification(const std::string& endpoint,
                                                          const std::string& tlsCaFile,
                                                          bool muxerForwardsTlsOptions) {
  if (endpoint.rfind("https://", 0) != 0) return HlsTlsVerification::NotApplicable;
  return !tlsCaFile.empty() && muxerForwardsTlsOptions ? HlsTlsVerification::Verified
                                                       : HlsTlsVerification::Unverified;
}

// `ffmpeg -h muxer=hls` prints one line per option, "  -<name>  <type> ...".
// Both names must be listed: verification without our bundle would fall back
// to the static OpenSSL's empty default store and refuse every origin, and a
// bundle without verification checks nothing.
[[nodiscard]] inline bool hlsMuxerForwardsTlsOptions(const std::string& muxerHelpText) {
  const auto listsOption = [&](std::string_view name) {
    const std::string needle = "-" + std::string(name) + " ";
    for (size_t at = muxerHelpText.find(needle); at != std::string::npos;
         at = muxerHelpText.find(needle, at + 1)) {
      // Only an option line: the dash is the first non-blank character.
      size_t lineStart = muxerHelpText.rfind('\n', at);
      lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
      if (muxerHelpText.find_first_not_of(' ', lineStart) == at) return true;
    }
    return false;
  };
  return listsOption("tls_verify") && listsOption("ca_file");
}

// The snapshot words (outputSenderSession.senders[].tlsVerification). Empty =
// not an https HLS sender: the field is omitted.
[[nodiscard]] inline const char* hlsTlsVerificationId(HlsTlsVerification verification) {
  switch (verification) {
    case HlsTlsVerification::Verified:
      return "verified";
    case HlsTlsVerification::Unverified:
      return "unverified";
    case HlsTlsVerification::NotApplicable:
      break;
  }
  return "";
}

// The sender's published word follows the LAUNCH, never the intent: a start
// refused before ffmpeg ran must not read "verified" (review item 5).
[[nodiscard]] inline const char* publishedHlsTlsVerification(HlsTlsVerification verification, bool launched) {
  return launched ? hlsTlsVerificationId(verification) : "";
}

// ── A refused certificate (security review item 1) ──────────────────────────
// Its own result code, RETRYABLE on the sender's existing ladder: a renewed
// certificate or a captive portal can be transient, and nothing is uploaded
// on any attempt. Deliberately NOT in isTerminalResultCode.
inline constexpr const char* kHlsTlsVerificationFailedCode = "hls-tls-verification-failed";

enum class HlsTlsFailure { None, Untrusted, WrongName, Expired, Unspecified };

// Reads ffmpeg's (redacted) stderr tail. The pinned build at the sender's log
// level prints only OpenSSL's "certificate verify failed" (no reason), which
// is Unspecified; OpenSSL's verify-result words name the reason when a build
// or log level carries them. Case-insensitive; anything else is None.
[[nodiscard]] inline HlsTlsFailure classifyHlsTlsFailure(const std::string& stderrText) {
  std::string text = stderrText;
  for (auto& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  const auto has = [&](const char* needle) { return text.find(needle) != std::string::npos; };
  if (has("hostname mismatch") || has("ip address mismatch") || has("host name mismatch")) {
    return HlsTlsFailure::WrongName;
  }
  if (has("certificate has expired") || has("certificate is not yet valid")) return HlsTlsFailure::Expired;
  if (has("unable to get local issuer certificate") || has("self-signed certificate") ||
      has("self signed certificate") || has("unable to verify the first certificate") ||
      has("unable to get issuer certificate")) {
    return HlsTlsFailure::Untrusted;
  }
  if (has("certificate verify failed")) return HlsTlsFailure::Unspecified;
  return HlsTlsFailure::None;
}

// The operator sentence: what happened, why when known, what to do. No URL and
// no OpenSSL text (the raw tail goes to the log only).
[[nodiscard]] inline const char* hlsTlsFailureSentence(HlsTlsFailure failure) {
  switch (failure) {
    case HlsTlsFailure::Untrusted:
      return "The HLS server's certificate could not be verified, so nothing was uploaded. It was not issued by a "
             "certificate authority this computer trusts. Check the playlist URL and the server's certificate. A "
             "private or company certificate authority is not supported.";
    case HlsTlsFailure::WrongName:
      return "The HLS server's certificate could not be verified, so nothing was uploaded. It was issued for a "
             "different name than the server in the playlist URL. Check the playlist URL and the server's "
             "certificate. A private or company certificate authority is not supported.";
    case HlsTlsFailure::Expired:
      return "The HLS server's certificate could not be verified, so nothing was uploaded. It has expired or is "
             "not yet valid. Check the playlist URL and the server's certificate. A private or company certificate "
             "authority is not supported.";
    case HlsTlsFailure::Unspecified:
      return "The HLS server's certificate could not be verified, so nothing was uploaded. It may be untrusted, "
             "issued for a different name, or expired. Check the playlist URL and the server's certificate. A "
             "private or company certificate authority is not supported.";
    case HlsTlsFailure::None:
      break;
  }
  return "";
}

}  // namespace corevideo::modules
