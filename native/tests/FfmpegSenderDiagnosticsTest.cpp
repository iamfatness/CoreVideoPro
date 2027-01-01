#include "modules/FfmpegSenderDiagnostics.h"
#include "modules/HlsOutputPolicy.h"
#include "modules/RtmpFfmpegArgs.h"
#include "modules/SrtFfmpegArgs.h"

#include <gtest/gtest.h>

namespace {
using namespace corevideo::modules;

// The real stderr FFmpeg wrote on the owner's machine, 2026-09-12 13:55:12, when
// a stream that had been blamed on the stream key was actually refused by the
// destination. The key in it is the one that WORKED two minutes later.
constexpr const char* kLiveFailureStderr =
    "[aist#1:0/pcm_f32le @ 000001fc9a5767c0] Guessed Channel Layout: stereo\n"
    "[out#0/flv @ 000001fc9a5d4f00] Error opening output "
    "rtmp://a.rtmp.youtube.com/live2/z3vb-secretkey-bku: I/O error\n"
    "Error opening output file rtmp://a.rtmp.youtube.com/live2/z3vb-secretkey-bku.\n"
    "Error opening output files: I/O error\n";

TEST(FfmpegSenderDiagnostics, TheStreamKeyNeverSurvivesIntoADiagnostic) {
  const auto redacted =
      redactFfmpegDiagnostics(kLiveFailureStderr, "z3vb-secretkey-bku", "");

  // The whole reason this function exists: lastError reaches /snapshot and the
  // support bundle, and FFmpeg echoes the full output URL, key included.
  EXPECT_EQ(redacted.find("z3vb-secretkey-bku"), std::string::npos);
  EXPECT_NE(redacted.find("<stream-key>"), std::string::npos);
  // The HOST must survive - it is the diagnostic, and it is not a secret.
  EXPECT_NE(redacted.find("a.rtmp.youtube.com"), std::string::npos);
  // And the cause itself must survive.
  EXPECT_NE(redacted.find("I/O error"), std::string::npos);
}

TEST(FfmpegSenderDiagnostics, AnSrtPassphraseIsRedactedToo) {
  const auto redacted = redactFfmpegDiagnostics(
      "Error opening output srt://host:9000?passphrase=hunter2supersecret: I/O error",
      "", "hunter2supersecret");

  EXPECT_EQ(redacted.find("hunter2supersecret"), std::string::npos);
  EXPECT_NE(redacted.find("<passphrase>"), std::string::npos);
}

TEST(FfmpegSenderDiagnostics, AnHlsSegmentPutErrorCannotExposeAnOpaquePath) {
  const std::string playlist = "https://origin.example/live/opaque-token/program.m3u8";
  const auto redacted = redactFfmpegDiagnostics(
      "Error opening output https://origin.example/live/opaque-token/program_segment_0000179.ts: HTTP error 403",
      playlist, hlsSegmentPathPrefix(playlist));

  EXPECT_EQ(redacted.find("opaque-token"), std::string::npos);
  EXPECT_NE(redacted.find("origin.example"), std::string::npos);
  EXPECT_NE(redacted.find("HTTP error 403"), std::string::npos);
}

TEST(FfmpegSenderDiagnostics, EncodedStreamIdAndPassphraseNeverSurviveTheTailBoundary) {
  const std::string passphrase = "pp-test-secret-tail-1234";
  const std::string streamId = "#!::u=test-user-code,copy=0";
  const std::string raw = std::string(4096, 'x') +
      "\nConnection to srt://a.srt.youtube.com:2010?passphrase=" +
      percentEncodeSrtValue(passphrase) + "&streamid=" + percentEncodeSrtValue(streamId) +
      " failed: I/O error";
  constexpr std::size_t kTailBytes = 64;
  const auto readBytes = ffmpegStderrReadBytes(kTailBytes, "", passphrase, streamId);
  const auto excerpt = raw.substr(raw.size() - readBytes);
  const auto tail = flattenFfmpegStderrTail(
      redactFfmpegDiagnostics(excerpt, "", passphrase, streamId), kTailBytes);

  EXPECT_EQ(tail.find(passphrase), std::string::npos);
  EXPECT_EQ(tail.find(percentEncodeSrtValue(streamId)), std::string::npos);
  EXPECT_EQ(tail.find("-1234"), std::string::npos);
  EXPECT_NE(tail.find("I/O error"), std::string::npos);
}

// A short key would otherwise match inside ordinary words and shred the message.
TEST(FfmpegSenderDiagnostics, AnImplausiblyShortSecretIsNotUsedAsAPattern) {
  const auto redacted = redactFfmpegDiagnostics("Error opening output: I/O error", "or", "");
  EXPECT_EQ(redacted, "Error opening output: I/O error");
}

TEST(FfmpegSenderDiagnostics, TheTailIsFlattenedToOneBoundedLine) {
  const auto tail = flattenFfmpegStderrTail(kLiveFailureStderr, 2048);

  EXPECT_EQ(tail.find('\n'), std::string::npos);
  EXPECT_NE(tail.find("Error opening output files: I/O error"), std::string::npos);
}

TEST(FfmpegSenderDiagnostics, OnlyTheTailIsKeptWhenTheLogIsLong) {
  std::string noisy(8192, 'x');
  noisy += "\nthe last words\n";

  const auto tail = flattenFfmpegStderrTail(noisy, 256);

  EXPECT_LE(tail.size(), static_cast<std::size_t>(256));
  EXPECT_NE(tail.find("the last words"), std::string::npos);
}

// The whole point of the change: the operator sentence must carry FFmpeg's own
// words. Without them "FFmpeg stdin write failed" is undiagnosable and reads as
// a credential problem.
TEST(FfmpegSenderDiagnostics, TheOperatorSentenceCarriesFfmpegsOwnWords) {
  const auto described = describeFfmpegSenderFailure(
      "FFmpeg process exited before accepting program frames. Exit code 1.",
      "Error opening output files: I/O error");

  EXPECT_NE(described.find("Exit code 1."), std::string::npos);
  EXPECT_NE(described.find("I/O error"), std::string::npos);
}

TEST(FfmpegSenderDiagnostics, AnEmptyTailLeavesTheGenericSentenceAlone) {
  const std::string generic = "FFmpeg stdin write failed.";
  EXPECT_EQ(describeFfmpegSenderFailure(generic, ""), generic);
  EXPECT_EQ(describeFfmpegSenderFailure(generic, "   \n  "), generic);
}
TEST(FfmpegSenderDiagnostics, QueueOverflowSurvivesSubsequentPipeFailure) {
  BitstreamFailureState failure;
  EXPECT_FALSE(failure.failed());
  failure.record(BitstreamFailure::QueueOverflow);
  failure.record(BitstreamFailure::PipeWrite);
  EXPECT_TRUE(failure.failed());
  EXPECT_EQ(failure.reason(), BitstreamFailure::QueueOverflow);
}

TEST(FfmpegSenderDiagnostics, RecoveryResetsFailureAndPreservesFirstPipeFault) {
  BitstreamFailureState failure;
  failure.record(BitstreamFailure::QueueOverflow);
  failure.reset();
  EXPECT_FALSE(failure.failed());
  failure.record(BitstreamFailure::PipeWrite);
  failure.record(BitstreamFailure::QueueOverflow);
  EXPECT_EQ(failure.reason(), BitstreamFailure::PipeWrite);
}

// Review finding (mac streaming Phase 2): the one-shot "[rtmp] ffmpeg <args>"
// log line carried the stream key. Built through the REAL argument builder so
// the test sees the URL exactly as the sender would log it.
TEST(FfmpegSenderDiagnostics, TheLoggedInvocationNeverCarriesTheStreamKey) {
  RtmpFfmpegArgsConfig config;
  config.endpoint = "rtmp://a.rtmp.youtube.com/live2/k3y";  // a 3-char key: below the scrub's floor
  const std::string args = buildRtmpFfmpegArguments(config);
  ASSERT_NE(args.find("live2/k3y"), std::string::npos) << "the fixture must contain the raw key: " << args;
  const auto logged = redactFfmpegInvocation(args, config.endpoint, "rtmp://a.rtmp.youtube.com/live2/***", "k3y", "");
  EXPECT_EQ(logged.find("k3y"), std::string::npos) << logged;
  EXPECT_NE(logged.find("rtmp://a.rtmp.youtube.com/live2/***"), std::string::npos)
      << "the host survives: it is the diagnostic";
}

TEST(FfmpegSenderDiagnostics, TheLoggedInvocationNeverCarriesTheSrtPassphraseOrStreamId) {
  SrtEndpointConfig endpoint;
  endpoint.host = "ingest.example.net";
  endpoint.port = 9000;
  endpoint.passphrase = "correct horse battery";
  endpoint.keyLength = 16;
  endpoint.streamId = "#!::r=live/show,m=publish";
  const auto url = buildSrtUrl(endpoint);
  ASSERT_TRUE(url.valid);
  RtmpFfmpegArgsConfig config;
  config.container = "mpegts";
  config.endpoint = url.url;
  const std::string args = buildRtmpFfmpegArguments(config);
  const auto logged = redactFfmpegInvocation(args, url.url, redactedSrtUrl(url.url), "", endpoint.passphrase,
                                             endpoint.streamId);
  EXPECT_EQ(logged.find("horse"), std::string::npos) << logged;
  EXPECT_EQ(logged.find(percentEncodeSrtValue(endpoint.passphrase)), std::string::npos) << logged;
  EXPECT_EQ(logged.find("live/show"), std::string::npos) << logged;
  EXPECT_EQ(logged.find(percentEncodeSrtValue(endpoint.streamId)), std::string::npos) << logged;
  EXPECT_NE(logged.find("ingest.example.net"), std::string::npos) << logged;
}

// #1316: the owner's show, 2026-12-31 21:06 (redacted as the sender logs it).
// FFmpeg probed the core's TS, then YouTube refused the connect.
constexpr const char* kShowRefusalStderr =
    "[in#0/mpegts @ 000001ca79e502c0] Stream #0: not enough frames to estimate rate; consider increasing probesize\n"
    "[out#0/flv @ 000001ca7bded9c0] Error opening output rtmp://a.rtmp.youtube.com/live2/<stream-key>: I/O error\n"
    "Error opening output file rtmp://a.rtmp.youtube.com/live2/<stream-key>.\n"
    "Error opening output files: I/O error\n";

// FFmpeg 8's -stats line, as the pinned Windows build writes it (\r-separated).
constexpr const char* kStatsLine =
    "frame=   45 fps= 44 q=-0.0 size=      37KiB time=00:00:01.50 bitrate= 200.5kbits/s speed=1.48x "
    "elapsed=0:00:01.01    \r";

TEST(FfmpegSenderDiagnostics, ARefusedOutputOpenIsRecognisedAndNamedAsARefusal) {
  EXPECT_TRUE(ffmpegRefusedOutputOpen(kShowRefusalStderr));
  EXPECT_TRUE(ffmpegRefusedOutputOpen(kLiveFailureStderr));
  EXPECT_FALSE(ffmpegRefusedOutputOpen(kStatsLine));
  EXPECT_FALSE(ffmpegRefusedOutputOpen("[in#0/mpegts] Stream #0: not enough frames to estimate rate"));
  EXPECT_FALSE(ffmpegRefusedOutputOpen(""));
  const auto sentence = destinationRefusedSentence("rtmp");
  EXPECT_EQ(sentence.rfind("The RTMP destination refused the connection.", 0), 0u) << sentence;
  EXPECT_NE(sentence.find("stream key"), std::string::npos) << sentence;
}

// #759: only FFmpeg's transcode loop prints the stats line, and FFmpeg opens
// every output before that loop. A refusal, the input probe's warnings and an
// empty file are all "not open yet".
TEST(FfmpegSenderDiagnostics, OnlyTheStatsProgressLineMeansTheOutputIsOpen) {
  EXPECT_TRUE(ffmpegStderrShowsProgress(kStatsLine));
  EXPECT_TRUE(ffmpegStderrShowsProgress(std::string("[mpegts] warning\n") + kStatsLine));
  // Stream copy (GPU-direct) and an HLS muxer without a file size print N/A fields.
  EXPECT_TRUE(ffmpegStderrShowsProgress("frame=  60 fps=0.0 q=-1.0 size=N/A time=00:00:01.00 bitrate=N/A speed=N/A"));
  EXPECT_FALSE(ffmpegStderrShowsProgress(kShowRefusalStderr));
  EXPECT_FALSE(ffmpegStderrShowsProgress("[in#0/mpegts] Stream #0: not enough frames to estimate rate; consider increasing probesize"));
  EXPECT_FALSE(ffmpegStderrShowsProgress(""));
}

}  // namespace
