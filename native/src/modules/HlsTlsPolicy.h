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
// Pure and platform-neutral: Windows compiles and tests it too.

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

}  // namespace corevideo::modules
