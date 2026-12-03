// C15 Task 8 (IO-24): an https HLS upload verifies the server certificate when,
// and only when, the bundled ffmpeg's hls muxer can forward the TLS options, and
// the sender says which. Platform-neutral on purpose: Windows CI runs these too,
// and UnsetIsByteIdenticalToToday is the Windows guarantee.
#include "modules/HlsOutputPolicy.h"
#include "modules/HlsTlsPolicy.h"
#include "modules/OutputDestinationSupervisorPolicy.h"
#include "modules/RtmpFfmpegArgs.h"

#include <gtest/gtest.h>

#include <string>

namespace {
using namespace corevideo::modules;

// The shape the Mac sender builds for HLS: GPU-direct H.264 and the shared AAC
// in one timestamped TS on pipe:0, remuxed (RtmpOutputSenderAdapter.cpp).
RtmpFfmpegArgsConfig httpsHlsConfig() {
  RtmpFfmpegArgsConfig c;
  c.width = 1920;
  c.height = 1080;
  c.fps = 30;
  c.bitrateKbps = 6000;
  c.container = "hls";
  c.endpoint = "https://o.example/live/p.m3u8";
  c.tlsCaFile = "/etc/ssl/cert.pem";
  c.videoBitstreamInput = true;
  c.timestampedVideoInput = true;
  c.videoBitstreamCodec = "h264";
  c.hasAudio = true;
  c.audioBitstreamInput = true;
  c.audioInTransportStream = true;
  return c;
}

TEST(HlsTlsPolicy, OnlyHttpsWithABundleAndAPatchedMuxerIsVerified) {
  const std::string https = "https://o.example/live/p.m3u8";
  const std::string bundle = "/etc/ssl/cert.pem";
  EXPECT_EQ(hlsTlsVerification(https, bundle, true), HlsTlsVerification::Verified);
  EXPECT_EQ(hlsTlsVerification(https, bundle, false), HlsTlsVerification::Unverified);
  EXPECT_EQ(hlsTlsVerification(https, "", true), HlsTlsVerification::Unverified);
  EXPECT_EQ(hlsTlsVerification(https, "", false), HlsTlsVerification::Unverified);
  const std::string http = "http://o.example/live/p.m3u8";
  for (const bool forwards : {true, false}) {
    EXPECT_EQ(hlsTlsVerification(http, bundle, forwards), HlsTlsVerification::NotApplicable);
    EXPECT_EQ(hlsTlsVerification(http, "", forwards), HlsTlsVerification::NotApplicable);
  }
  // The published words: present only for https.
  EXPECT_STREQ(hlsTlsVerificationId(HlsTlsVerification::Verified), "verified");
  EXPECT_STREQ(hlsTlsVerificationId(HlsTlsVerification::Unverified), "unverified");
  EXPECT_STREQ(hlsTlsVerificationId(HlsTlsVerification::NotApplicable), "");
}

TEST(HlsTlsPolicy, MuxerHelpTextNeedsBothOptions) {
  // Lines as the patched 8.1.3 prints them for `-h muxer=hls`.
  const std::string both =
      "  -headers           <string>     E.......... set custom HTTP headers\n"
      "  -tls_verify        <boolean>    E.......... verify the server certificate of an https playlist, "
      "segment or key upload (default auto)\n"
      "  -ca_file           <string>     E.......... certificate authority file used to verify an https "
      "upload\n";
  EXPECT_TRUE(hlsMuxerForwardsTlsOptions(both));
  EXPECT_FALSE(hlsMuxerForwardsTlsOptions(
      "  -ca_file           <string>     E.......... certificate authority file used to verify an https "
      "upload\n"));
  EXPECT_FALSE(hlsMuxerForwardsTlsOptions(""));
}

TEST(HlsTlsPolicy, VerifiedHlsArgumentsCarryBothOptionsBeforeTheMuxer) {
  auto config = httpsHlsConfig();
  config.hlsTlsVerify = true;
  const auto args = buildRtmpFfmpegArguments(config);
  const auto tls = args.find(" -tls_verify 1 -ca_file \"/etc/ssl/cert.pem\"");
  const auto muxer = args.find(" -f hls ");
  ASSERT_NE(tls, std::string::npos) << args;
  ASSERT_NE(muxer, std::string::npos) << args;
  EXPECT_LT(tls, muxer) << args;
  EXPECT_NE(args.find("-f hls \"https://o.example/live/p.m3u8\""), std::string::npos) << args;
}

TEST(HlsTlsPolicy, UnsetIsByteIdenticalToToday) {
  // buildRtmpFfmpegArguments(httpsHlsConfig()) as printed at 7e0a02d5 (the
  // builder is unchanged since 14afc30f), before hlsTlsVerify existed. A bundle
  // path alone must change nothing: Windows never sets one, and on the Mac an
  // unpatched ffmpeg must get exactly today's arguments.
  const std::string today =
      " -hide_banner -loglevel warning -stats -stats_period 1 -f mpegts -probesize 65536 -analyzeduration 1"
      " -thread_queue_size 512 -i pipe:0 -map 0:v:0 -map 0:a:0 -c:v copy -c:a copy -hls_time 2"
      " -hls_list_size 6 -hls_flags delete_segments+omit_endlist -hls_start_number_source epoch_us"
      " -hls_segment_filename \"https://o.example/live/p_segment_%020d.ts\" -method PUT -f hls"
      " \"https://o.example/live/p.m3u8\"";
  auto config = httpsHlsConfig();
  EXPECT_EQ(buildRtmpFfmpegArguments(config), today);
  config.hlsTlsVerify = false;
  EXPECT_EQ(buildRtmpFfmpegArguments(config), today);
  // And with no bundle at all (Windows), even a stray true sends nothing.
  config.tlsCaFile.clear();
  config.hlsTlsVerify = true;
  EXPECT_EQ(buildRtmpFfmpegArguments(config), today);
}

// Review item 1: a refused certificate gets its own code and a plain sentence.
// The stderr lines are the real ones from the Lane D proof (patched 8.1.3,
// static OpenSSL 3.5.9, sender loglevel warning): this build prints no reason.
TEST(HlsTlsPolicy, ClassifiesTheRealCertificateRefusal) {
  const std::string tlsLine = "[tls @ 0x7ab100a700] error:0A000086:SSL routines::certificate verify failed";
  // The sender's flattened, redacted tail from the through-the-core proof run.
  const std::string senderTail =
      "frame=   67 fps= 67 q=-1.0 size=N/A time=00:00:01.10 bitrate=N/A speed= 1.1x elapsed=0:00:01.00     | "
      "[tls @ 0x7ab100a700] error:0A000086:SSL routines::certificate verify failed | "
      "[hls @ 0x7ab0c1aa80] Failed to open file 'https://127.0.0.1:58845<passphrase>_segment_00001796329963755818.ts'";
  EXPECT_EQ(classifyHlsTlsFailure(tlsLine), HlsTlsFailure::Unspecified);
  EXPECT_EQ(classifyHlsTlsFailure(senderTail), HlsTlsFailure::Unspecified);
  // OpenSSL's verify-result words, when a build or log level carries them.
  EXPECT_EQ(classifyHlsTlsFailure(tlsLine + " (unable to get local issuer certificate)"), HlsTlsFailure::Untrusted);
  EXPECT_EQ(classifyHlsTlsFailure("certificate verify failed: self-signed certificate"), HlsTlsFailure::Untrusted);
  EXPECT_EQ(classifyHlsTlsFailure("certificate verify failed: self signed certificate in certificate chain"),
            HlsTlsFailure::Untrusted);
  EXPECT_EQ(classifyHlsTlsFailure("certificate verify failed: Hostname mismatch"), HlsTlsFailure::WrongName);
  EXPECT_EQ(classifyHlsTlsFailure("verify error: IP address mismatch"), HlsTlsFailure::WrongName);
  EXPECT_EQ(classifyHlsTlsFailure("certificate verify failed: certificate has expired"), HlsTlsFailure::Expired);
  EXPECT_EQ(classifyHlsTlsFailure("certificate verify failed: certificate is not yet valid"), HlsTlsFailure::Expired);
  // Not certificate failures: a refused or unreachable origin keeps its own words.
  EXPECT_EQ(classifyHlsTlsFailure(""), HlsTlsFailure::None);
  EXPECT_EQ(classifyHlsTlsFailure("[tcp @ 0x1] Connection to tcp://127.0.0.1:9 failed: Connection refused"),
            HlsTlsFailure::None);
  EXPECT_EQ(classifyHlsTlsFailure("[hls @ 0x1] Failed to open file 'https://o/p_segment_1.ts' | I/O error"),
            HlsTlsFailure::None);
}

TEST(HlsTlsPolicy, TheRefusalSentenceIsPlainAndNamesTheReasonWhenKnown) {
  for (const auto failure : {HlsTlsFailure::Untrusted, HlsTlsFailure::WrongName, HlsTlsFailure::Expired,
                             HlsTlsFailure::Unspecified}) {
    const std::string sentence = hlsTlsFailureSentence(failure);
    EXPECT_NE(sentence.find("The HLS server's certificate could not be verified, so nothing was uploaded."),
              std::string::npos) << sentence;
    EXPECT_NE(sentence.find("Check the playlist URL and the server's certificate."), std::string::npos) << sentence;
    EXPECT_NE(sentence.find("A private or company certificate authority is not supported."), std::string::npos)
        << sentence;
    for (const char* raw : {"error:", "SSL", "0A000086", "://", "openssl", "OpenSSL"}) {
      EXPECT_EQ(sentence.find(raw), std::string::npos) << raw << " in " << sentence;
    }
  }
  EXPECT_NE(std::string(hlsTlsFailureSentence(HlsTlsFailure::Untrusted)).find("not issued by a certificate authority"),
            std::string::npos);
  EXPECT_NE(std::string(hlsTlsFailureSentence(HlsTlsFailure::WrongName)).find("different name"), std::string::npos);
  EXPECT_NE(std::string(hlsTlsFailureSentence(HlsTlsFailure::Expired)).find("expired"), std::string::npos);
  EXPECT_EQ(std::string(hlsTlsFailureSentence(HlsTlsFailure::None)), "");
}

TEST(HlsTlsPolicy, ACertificateRefusalIsRetryableNeverTerminal) {
  EXPECT_STREQ(kHlsTlsVerificationFailedCode, "hls-tls-verification-failed");
  EXPECT_FALSE(isTerminalResultCode(kHlsTlsVerificationFailedCode));
}

// Review item 2: hlsenc's "retry with a new http session" path reuses an
// options dict the first connection consumed, so -http_persistent would make
// the retry connect without tls_verify/ca_file.
TEST(HlsTlsPolicy, HlsArgumentsNeverAskForPersistentHttp) {
  auto verified = httpsHlsConfig();
  verified.hlsTlsVerify = true;
  auto plain = httpsHlsConfig();
  plain.endpoint = "http://o.example/live/p.m3u8";
  for (const auto& config : {verified, httpsHlsConfig(), plain}) {
    const auto args = buildRtmpFfmpegArguments(config);
    EXPECT_EQ(args.find("http_persistent"), std::string::npos) << args;
    EXPECT_EQ(args.find("multiple_requests"), std::string::npos) << args;
  }
}

// Review item 4: the validator accepts any scheme case, ffmpeg and the policy
// do not; the sender stores and sends the scheme lower-cased.
TEST(HlsTlsPolicy, AMixedCaseHttpsSchemeIsNormalisedAndVerified) {
  const std::string typed = "HTTPS://O.Example/Live/p.m3u8";
  EXPECT_EQ(validateHlsPlaylistUrl(typed), "");
  const auto url = normalizeHlsPlaylistUrl(typed);
  EXPECT_EQ(url, "https://O.Example/Live/p.m3u8");
  EXPECT_EQ(normalizeHlsPlaylistUrl("Http://o/live/p.m3u8"), "http://o/live/p.m3u8");
  EXPECT_EQ(normalizeHlsPlaylistUrl("https://o/live/p.m3u8"), "https://o/live/p.m3u8");
  EXPECT_EQ(normalizeHlsPlaylistUrl("no-scheme"), "no-scheme");
  EXPECT_EQ(hlsTlsVerification(url, "/etc/ssl/cert.pem", true), HlsTlsVerification::Verified);
  auto config = httpsHlsConfig();
  config.endpoint = url;
  config.hlsTlsVerify = true;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-f hls \"https://O.Example/Live/p.m3u8\""), std::string::npos) << args;
  EXPECT_NE(args.find("-hls_segment_filename \"https://O.Example/Live/p_segment_"), std::string::npos) << args;
}

// Review item 5: the published word follows the launch, never the intent.
TEST(HlsTlsPolicy, VerifiedIsPublishedOnlyOnceFfmpegLaunched) {
  EXPECT_STREQ(publishedHlsTlsVerification(HlsTlsVerification::Verified, false), "");
  EXPECT_STREQ(publishedHlsTlsVerification(HlsTlsVerification::Unverified, false), "");
  EXPECT_STREQ(publishedHlsTlsVerification(HlsTlsVerification::Verified, true), "verified");
  EXPECT_STREQ(publishedHlsTlsVerification(HlsTlsVerification::Unverified, true), "unverified");
  EXPECT_STREQ(publishedHlsTlsVerification(HlsTlsVerification::NotApplicable, true), "");
}

}  // namespace
