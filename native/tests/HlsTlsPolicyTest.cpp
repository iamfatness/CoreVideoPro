// C15 Task 8 (IO-24): an https HLS upload verifies the server certificate when,
// and only when, the bundled ffmpeg's hls muxer can forward the TLS options, and
// the sender says which. Platform-neutral on purpose: Windows CI runs these too,
// and UnsetIsByteIdenticalToToday is the Windows guarantee.
#include "modules/HlsTlsPolicy.h"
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

}  // namespace
