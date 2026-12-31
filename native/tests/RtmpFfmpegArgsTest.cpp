#include "modules/RtmpFfmpegArgs.h"
#include "modules/EncodedVideoTransportStream.h"
#include "modules/SilentStreamAudio.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace {
using namespace corevideo::modules;

RtmpFfmpegArgsConfig baseConfig() {
  RtmpFfmpegArgsConfig config;
  config.width = 1920;
  config.height = 1080;
  config.fps = 30;
  config.bitrateKbps = 6000;
  config.videoEncoder = "libx264";
  config.videoEncoderExtraArgs = " -preset veryfast -tune zerolatency";
  config.endpoint = "rtmp://ingest.example/live/streamkey";
  return config;
}
}  // namespace

TEST(HlsOutputPolicy, RequiresPlainHttpPlaylistUrl) {
  EXPECT_TRUE(validateHlsPlaylistUrl("https://origin.example/live/program.m3u8").empty());
  EXPECT_FALSE(validateHlsPlaylistUrl("rtmp://origin.example/live/program.m3u8").empty());
  EXPECT_FALSE(validateHlsPlaylistUrl("https://user:secret@origin.example/live/program.m3u8").empty());
  EXPECT_FALSE(validateHlsPlaylistUrl("https://origin.example/live/program.m3u8?token=secret").empty());
  EXPECT_FALSE(validateHlsPlaylistUrl("https://origin.example/live/program.ts").empty());
  EXPECT_EQ(hlsSegmentUrl("https://origin.example/live/program.m3u8"),
            "https://origin.example/live/program_segment_%020d.ts");
  EXPECT_EQ(redactedHlsUrl("https://origin.example/live/opaque-token/program.m3u8"),
            "https://origin.example/<hls-playlist>");
}

TEST(HlsFfmpegArgs, SendsPlaylistAndSegmentsByHttpPutWithBoundedLiveWindow) {
  auto config = baseConfig();
  config.container = "hls";
  config.endpoint = "https://origin.example/live/program.m3u8";
  config.videoBitstreamInput = true;
  config.hasAudio = true;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-c:v copy"), std::string::npos);
  EXPECT_NE(args.find("-c:a aac"), std::string::npos);
  EXPECT_NE(args.find("-hls_time 2 -hls_list_size 6"), std::string::npos);
  EXPECT_NE(args.find("-hls_flags delete_segments+omit_endlist"), std::string::npos);
  EXPECT_NE(args.find("-hls_start_number_source epoch_us"), std::string::npos);
  EXPECT_NE(args.find("-hls_segment_filename \"https://origin.example/live/program_segment_%020d.ts\""),
            std::string::npos);
  EXPECT_NE(args.find("-method PUT -f hls \"https://origin.example/live/program.m3u8\""),
            std::string::npos);
}

TEST(RtmpFfmpegArgs, NoAudioEmitsAnullsrcSilenceSource) {
  const auto args = buildRtmpFfmpegArguments(baseConfig());
  EXPECT_NE(args.find("anullsrc"), std::string::npos);
  EXPECT_NE(args.find("-c:v libx264"), std::string::npos);
  EXPECT_NE(args.find("-c:a aac"), std::string::npos);
  EXPECT_NE(args.find("-f flv"), std::string::npos);
  EXPECT_NE(args.find("rtmp://ingest.example/live/streamkey"), std::string::npos);
}

TEST(RtmpFfmpegArgs, RealAudioReplacesAnullsrcWithPcmInput) {
  auto config = baseConfig();
  config.hasAudio = true;
  config.audioChannels = 2;
  config.audioSampleRate = 48000;
  config.audioSampleFormat = "f32le";
  config.audioInput = "pipe:3";
  const auto args = buildRtmpFfmpegArguments(config);

  // The silence source must be gone, replaced by a real raw-PCM second input.
  EXPECT_EQ(args.find("anullsrc"), std::string::npos);
  EXPECT_NE(args.find("-f f32le -ar 48000 -ac 2 -i pipe:3"), std::string::npos);
  // A/V are explicitly mapped and the audio is encoded to AAC.
  EXPECT_NE(args.find("-map 0:v:0 -map 1:a:0"), std::string::npos);
  EXPECT_NE(args.find("-c:a aac"), std::string::npos);
  // The VIDEO pipe is read greedily (NO -re) so it drops to live under RTMP
  // backpressure instead of falling progressively behind wallclock (owner
  // incident 2026-09-13: 124s of accumulated lag on a YouTube stream). The AUDIO
  // pipe KEEPS -re to preserve A/V startup ordering.
  EXPECT_NE(args.find("-thread_queue_size 512 -f rawvideo"), std::string::npos);
  EXPECT_EQ(args.find("-re -thread_queue_size 512 -f rawvideo"), std::string::npos);
  EXPECT_NE(args.find("-re -thread_queue_size 512 -f f32le"), std::string::npos);
}

// Regression for the live-lag incident: the video input must never be paced with
// -re (which turned RTMP backpressure into unbounded lag), while both audio paths
// must keep it (which prevents the audio-races-ahead / no-video connection close).
TEST(RtmpFfmpegArgs, VideoPipeIsGreedyWhileAudioIsPaced) {
  corevideo::modules::RtmpFfmpegArgsConfig config;
  config.hasAudio = true;
  config.audioInput = "pipe:3";
  const auto real = corevideo::modules::buildRtmpFfmpegArguments(config);
  // video: no -re immediately before the rawvideo input
  EXPECT_EQ(real.find("-re -thread_queue_size 512 -f rawvideo"), std::string::npos);
  // real audio: -re present
  EXPECT_NE(real.find("-re -thread_queue_size 512 -f f32le"), std::string::npos);

  config.hasAudio = false;
  const auto silent = corevideo::modules::buildRtmpFfmpegArguments(config);
  // the silent fallback still needs -re (lavfi is not realtime)
  EXPECT_NE(silent.find("-re -f lavfi -i anullsrc"), std::string::npos);
  EXPECT_EQ(silent.find("-re -thread_queue_size 512 -f rawvideo"), std::string::npos);
}

TEST(RtmpFfmpegArgs, HonorsAudioChannelsAndSampleRate) {
  auto config = baseConfig();
  config.hasAudio = true;
  config.audioChannels = 1;
  config.audioSampleRate = 44100;
  config.audioBitrateKbps = 192;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-ar 44100 -ac 1"), std::string::npos);
  EXPECT_NE(args.find("-c:a aac -b:a 192k -ar 48000"), std::string::npos);
}

TEST(RtmpFfmpegArgs, PosixNamedPipeOrFdInputIsPlumbedThrough) {
  auto config = baseConfig();
  config.hasAudio = true;
  config.audioInput = "/tmp/corevideo-audio.fifo";
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-i /tmp/corevideo-audio.fifo"), std::string::npos);
}

TEST(RtmpFfmpegArgs, VideoEncoderAndBitrateAreReflected) {
  auto config = baseConfig();
  config.videoEncoder = "h264_nvenc";
  config.bitrateKbps = 9000;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-c:v h264_nvenc"), std::string::npos);
  EXPECT_NE(args.find("-b:v 9000k -maxrate 9000k -bufsize 18000k"), std::string::npos);
}

TEST(RtmpFfmpegArgs, FullProgramNv12InputIsDeclaredWithoutBgraReinterpretation) {
  auto config = baseConfig();
  config.videoInputPixelFormat = "nv12";
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-f rawvideo -pix_fmt nv12 -s 1920x1080"), std::string::npos);
  EXPECT_EQ(args.find("-pix_fmt bgra"), std::string::npos);
}

TEST(RtmpFfmpegArgs, AdvancedPlatformSettingsReachEncoderArguments) {
  auto config = baseConfig();
  config.fps = 60;
  config.keyframeIntervalSeconds = 1.5;
  config.h264Profile = "baseline";
  config.bFrames = 0;
  const auto args = buildRtmpFfmpegArguments(config);

  EXPECT_NE(args.find("-g 90"), std::string::npos);
  EXPECT_NE(args.find("-profile:v baseline"), std::string::npos);
  EXPECT_NE(args.find("-bf 0"), std::string::npos);
}

TEST(RtmpFfmpegArgs, VbrAllowsHeadroomAboveTargetBitrate) {
  auto config = baseConfig();
  config.bitrateKbps = 6000;
  config.rateControl = "vbr";
  const auto args = buildRtmpFfmpegArguments(config);

  EXPECT_NE(args.find("-b:v 6000k -maxrate 9000k -bufsize 12000k"), std::string::npos);
}

TEST(RtmpVideoFramePacer, FiftyHertzProducerYieldsThirtyVideoWritesPerSecond) {
  RtmpVideoFramePacer pacer;
  int accepted = 0;
  for (int elapsedMs = 0; elapsedMs < 1000; elapsedMs += 20) {
    accepted += pacer.shouldWrite(static_cast<double>(elapsedMs), 30) ? 1 : 0;
  }

  EXPECT_EQ(accepted, 30);
}

TEST(RtmpVideoFramePacer, MillisecondClockDoesNotDiscardSixtyHertzFrames) {
  RtmpVideoFramePacer pacer;
  int accepted = 0;
  for (int frame = 0; frame < 600; ++frame) {
    const double elapsedMs = std::round(static_cast<double>(frame) * 1000.0 / 60.0);
    accepted += pacer.shouldWrite(elapsedMs, 60) ? 1 : 0;
  }
  EXPECT_EQ(accepted, 600);
}

// A realistic 60 Hz Program tick as the sender sees it. The video output tick
// wakes when the compositor publishes, which is the render slot PLUS that
// tick's render cost, wake-up latency and the work done before the sender
// samples the clock - a few milliseconds that vary tick to tick and are never
// negative. MediaCore then truncates steady_clock to whole milliseconds.
// Deterministic (a fixed LCG, not <random>'s implementation-defined
// distributions) so a failure reproduces on every platform.
class JitteredTickClock {
 public:
  JitteredTickClock(double periodMs, double maxLatencyMs, std::uint32_t seed)
      : periodMs_(periodMs), maxLatencyMs_(maxLatencyMs), state_(seed * 2654435761u ^ 0x9E3779B9u) {
    // An LCG's first outputs for small seeds are nearly equal (~0.24 of the
    // range for every seed below ~100), and the first frame's latency is the
    // one that sets the pacer's grid. Discard a few so the seeds differ.
    for (int i = 0; i < 4; ++i) (void)latency();
  }
  double latency() {
    state_ = state_ * 1664525u + 1013904223u;
    return maxLatencyMs_ * static_cast<double>(state_ >> 8) / static_cast<double>(1u << 24);
  }
  // Whole-millisecond elapsedMs for slot `n`, delivered `latencyMs` late.
  double elapsedFor(std::int64_t n, double latencyMs) const {
    return std::floor(1000.0 + static_cast<double>(n) * periodMs_ + latencyMs);
  }
  double next(std::int64_t n) { return elapsedFor(n, latency()); }

 private:
  double periodMs_;
  double maxLatencyMs_;
  std::uint32_t state_;
};

// The measured defect (mac 1.0.0 measurement A): a 60 fps destination on the
// 60 Hz Program refused 2-152 frames per 30 s, every one a lost picture. The
// pacer's grid is anchored on the FIRST frame's arrival, so the producer's
// phase starts exactly on a deadline; with a 1 ms early tolerance, a frame
// landing on or after its deadline leaves no slack, and the next frame that
// happens to be more than 1 ms earlier relative to the grid is refused.
TEST(RtmpVideoFramePacer, JitteredSixtyHertzProducerLosesNoFrameAtSixtyFps) {
  for (const double maxLatencyMs : {1.0, 2.0, 3.0, 5.0}) {
    for (const std::uint32_t seed : {1u, 7u, 42u, 2026u}) {
      RtmpVideoFramePacer pacer;
      JitteredTickClock clock(1000.0 / 60.0, maxLatencyMs, seed);
      int accepted = 0;
      for (int n = 0; n < 1800; ++n) accepted += pacer.shouldWrite(clock.next(n), 60) ? 1 : 0;
      EXPECT_EQ(accepted, 1800) << "30 s of 60 Hz ticks, latency up to " << maxLatencyMs
                                << " ms, seed " << seed;
    }
  }
}

// The first frame decides the grid. If it was the late one, every later frame
// reads as early against the grid it set.
TEST(RtmpVideoFramePacer, ALateFirstFrameDoesNotMakeLaterFramesEarly) {
  RtmpVideoFramePacer pacer;
  JitteredTickClock clock(1000.0 / 60.0, 3.0, 99u);
  int accepted = pacer.shouldWrite(clock.elapsedFor(0, 6.0), 60) ? 1 : 0;
  for (int n = 1; n < 1800; ++n) accepted += pacer.shouldWrite(clock.next(n), 60) ? 1 : 0;
  EXPECT_EQ(accepted, 1800);
}

// One tick delivered a whole period late (a render or scheduler hiccup) with
// the next one right behind it: both are real Program pictures.
TEST(RtmpVideoFramePacer, ADelayedTickAndTheOneBehindItAreBothWrittenAtSixtyFps) {
  RtmpVideoFramePacer pacer;
  JitteredTickClock clock(1000.0 / 60.0, 2.0, 5u);
  int accepted = 0;
  for (int n = 0; n < 600; ++n) {
    const double latency = n == 300 ? 21.0 : n == 301 ? 5.0 : clock.latency();
    accepted += pacer.shouldWrite(clock.elapsedFor(n, latency), 60) ? 1 : 0;
  }
  EXPECT_EQ(accepted, 600);
}

// 30 fps on the jittered 60 Hz tick: exactly every other Program frame, never
// the 1-then-3 picks a deadline sitting on top of the arrivals produces.
TEST(RtmpVideoFramePacer, ThirtyFpsOnAJitteredSixtyHertzTickTakesEveryOtherFrame) {
  for (const std::uint32_t seed : {1u, 7u, 42u}) {
    RtmpVideoFramePacer pacer;
    JitteredTickClock clock(1000.0 / 60.0, 3.0, seed);
    std::vector<int> picked;
    for (int n = 0; n < 600; ++n) {
      if (pacer.shouldWrite(clock.next(n), 30)) picked.push_back(n);
    }
    EXPECT_EQ(picked.size(), 300u) << "seed " << seed;
    for (std::size_t i = 1; i < picked.size(); ++i) {
      ASSERT_EQ(picked[i] - picked[i - 1], 2) << "seed " << seed << " at pick " << i;
    }
  }
}

// The long-run output rate never exceeds the configured fps, for any producer
// at or above it. The raw path's FFmpeg stamps frames N/fps, so one extra
// frame per second walks video ahead of audio by a frame every second.
TEST(RtmpVideoFramePacer, NoProducerPushesTheOutputAboveTheConfiguredRate) {
  for (const double producerHz : {50.0, 60.0, 120.0}) {
    for (const int fps : {24, 25, 30, 50, 60}) {
      if (fps > producerHz) continue;
      RtmpVideoFramePacer pacer;
      JitteredTickClock clock(1000.0 / producerHz, 4.0, 11u);
      int accepted = 0;
      const int ticks = static_cast<int>(producerHz * 20.0);
      for (int n = 0; n < ticks; ++n) {
        const double elapsed = clock.next(n);
        accepted += pacer.shouldWrite(elapsed, fps) ? 1 : 0;
        // Every prefix: at most one frame ahead of the ideal count.
        ASSERT_LE(accepted, static_cast<int>((elapsed - 1000.0) * fps / 1000.0) + 2)
            << fps << " fps from " << producerHz << " Hz at tick " << n;
      }
      EXPECT_NEAR(accepted, fps * 20, 1) << fps << " fps from " << producerHz << " Hz over 20 s";
    }
  }
}

// A stalled producer that resumes (and delivers a backlogged frame at once)
// must not be answered with a burst that "catches up" the stalled seconds.
TEST(RtmpVideoFramePacer, NoBurstAfterAStall) {
  for (const int fps : {30, 60}) {
    RtmpVideoFramePacer pacer;
    JitteredTickClock clock(1000.0 / 60.0, 2.0, 3u);
    for (int n = 0; n < 120; ++n) (void)pacer.shouldWrite(clock.next(n), fps);
    // 500 ms with no ticks, then a backlog of three ticks in the same
    // millisecond, then the regular grid again.
    const double resume = clock.elapsedFor(150, 0.0);
    int burst = 0;
    for (int i = 0; i < 3; ++i) burst += pacer.shouldWrite(resume, fps) ? 1 : 0;
    EXPECT_LE(burst, 2) << fps << " fps: one frame of slack, never the stalled seconds";
    int window = burst;
    for (int n = 151; n < 157; ++n) window += pacer.shouldWrite(clock.next(n), fps) ? 1 : 0;
    // 7 ticks span 100 ms: at most fps * 0.1 + 2 frames.
    EXPECT_LE(window, fps / 10 + 2) << fps << " fps in the 100 ms after the stall";
  }
}

TEST(RtmpVideoFramePacer, ResetMakesNextFrameImmediatelyEligible) {
  RtmpVideoFramePacer pacer;
  EXPECT_TRUE(pacer.shouldWrite(1000.0, 30));
  EXPECT_FALSE(pacer.shouldWrite(1010.0, 30));
  pacer.reset();
  EXPECT_TRUE(pacer.shouldWrite(1010.0, 30));
}

// #521 slice 1: GPU-direct encode hands the muxer a compressed H.264 bitstream,
// so the video input is copied (-c:v copy), not re-encoded from raw. The 186 MB/s
// raw-video pipe is gone; audio is still encoded to AAC as before.
TEST(RtmpFfmpegArgs, BitstreamInputModeCopiesVideoAndSkipsRawEncode) {
  corevideo::modules::RtmpFfmpegArgsConfig config;
  config.videoBitstreamInput = true;
  config.fps = 60;
  config.hasAudio = true;
  config.audioInput = "pipe:3";
  const auto args = corevideo::modules::buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-f h264 -probesize 65536 -analyzeduration 1 -thread_queue_size 512 -i pipe:0"), std::string::npos);
  // A live raw H.264 Annex-B stream on a pipe has no container timestamps, so the
  // input needs wallclock timestamps (realtime-spaced, monotonic) plus a declared
  // frame rate, or -c:v copy muxes an unusable stream the endpoint reads as 0x.
  EXPECT_NE(args.find("-use_wallclock_as_timestamps 1 -r 60 -f h264 -probesize 65536 -analyzeduration 1 -thread_queue_size 512 -i pipe:0"),
            std::string::npos);
  EXPECT_NE(args.find("-c:v copy"), std::string::npos);
  // -stats makes the realtime speed readable from ffmpeg's own stderr (diagnosability).
  EXPECT_NE(args.find("-stats -stats_period 1"), std::string::npos);
  EXPECT_EQ(args.find("-f rawvideo"), std::string::npos);  // no raw video input
  EXPECT_EQ(args.find("-b:v "), std::string::npos);          // no re-encode bitrate
  EXPECT_NE(args.find("-c:a aac"), std::string::npos);       // audio still encoded
  EXPECT_NE(args.find("-map 0:v:0 -map 1:a:0"), std::string::npos);
  // Apply the PCM probe limit to the second input, not to the video demuxer.
  EXPECT_NE(args.find("-probesize 32 -analyzeduration 1 -f f32le -ar 48000 -ac 2 -i pipe:3"),
            std::string::npos);
}

// #538 Slice 8: the live path is ONE timestamped TS input carrying H.264 and
// the shared AAC. FFmpeg only remuxes; nothing on the line may assign time.
TEST(RtmpFfmpegArgs, UnifiedTransportIsOneInputRemuxWithNoInputClock) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.timestampedVideoInput = true;
  config.hasAudio = true;
  config.audioBitstreamInput = true;
  config.audioInTransportStream = true;
  for (const char* container : {"flv", "mpegts", "hls"}) {
    config.container = container;
    config.endpoint = std::string(container) == "hls" ? "https://origin.example/live/program.m3u8"
                                                      : "rtmp://ingest.example/live/streamkey";
    const auto args = buildRtmpFfmpegArguments(config);
    EXPECT_NE(args.find("-f mpegts -probesize 65536 -analyzeduration 1 -thread_queue_size 512 -i pipe:0"),
              std::string::npos) << args;
    EXPECT_NE(args.find("-map 0:v:0 -map 0:a:0 -c:v copy -c:a copy"), std::string::npos) << args;
    EXPECT_EQ(args.find(" -i ", args.find("-i pipe:0") + 1), std::string::npos) << "exactly one input";
    for (const char* forbidden : {" -re ", "use_wallclock_as_timestamps", "-async", "aresample",
                                  "pipe:3", "-f aac", "setts=", "anullsrc"}) {
      EXPECT_EQ(args.find(forbidden), std::string::npos) << forbidden << " in " << args;
    }
  }
}

// #1732: an SRT stop releases its last picture with a delimiter-only access unit
// (EncodedVideoTransportStream::endVideo). FFmpeg drops that unit before the
// muxer, and only on the sender that writes it.
TEST(RtmpFfmpegArgs, TheSrtStopDelimiterIsDroppedBeforeTheMuxer) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.timestampedVideoInput = true;
  config.hasAudio = true;
  config.audioBitstreamInput = true;
  config.audioInTransportStream = true;
  config.container = "mpegts";
  config.endpoint = "srt://127.0.0.1:9000?mode=caller&transtype=live&latency=120000&linger=1";
  config.endOfVideoDelimiter = true;
  for (const auto& [codec, types] : {std::pair<const char*, const char*>{"h264", "9"}, {"hevc", "35"}}) {
    config.videoBitstreamCodec = codec;
    const auto args = buildRtmpFfmpegArguments(config);
    EXPECT_NE(args.find(std::string("-c:v copy -bsf:v filter_units=remove_types=") + types + " -c:a copy"),
              std::string::npos) << args;
  }
  config.endOfVideoDelimiter = false;
  EXPECT_EQ(buildRtmpFfmpegArguments(config).find("filter_units"), std::string::npos);
  // Not without the unified transport stream: endVideo() is never written there.
  config.endOfVideoDelimiter = true;
  config.audioInTransportStream = false;
  EXPECT_EQ(buildRtmpFfmpegArguments(config).find("filter_units"), std::string::npos);
}

// Shared AAC being available is not audio being present. With no real audio
// the second input is lavfi anullsrc PCM, which must be ENCODED: copying raw
// PCM into FLV is refused ("FLV does not support sample rate 48000").
TEST(RtmpFfmpegArgs, SilentFallbackEncodesAnullsrcEvenWhenSharedAacIsAvailable) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.timestampedVideoInput = true;
  config.hasAudio = false;
  config.audioBitstreamInput = true;
  config.audioInTransportStream = true;
  for (const char* container : {"flv", "mpegts"}) {
    config.container = container;
    const auto args = buildRtmpFfmpegArguments(config);
    EXPECT_NE(args.find("-re -f lavfi -i anullsrc"), std::string::npos) << args;
    EXPECT_NE(args.find("-map 0:v:0 -map 1:a:0 -c:v copy"), std::string::npos) << args;
    EXPECT_NE(args.find("-c:a aac -b:a 160k -ar 48000"), std::string::npos) << args;
    EXPECT_EQ(args.find("-c:a copy"), std::string::npos) << args;
  }
}

// #703 QA tap: tee passes the TS PMT codec tags (27/15) straight through and
// the FLV slaves refuse the header. The tee branch must hand FLV its own ids.
TEST(RtmpFfmpegArgs, UnifiedTransportTeeTapGivesFlvItsOwnCodecTags) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.timestampedVideoInput = true;
  config.hasAudio = true;
  config.audioBitstreamInput = true;
  config.audioInTransportStream = true;
  config.localFlvTapPath = R"(C:\tap\muxed.flv)";
  auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-c:v copy -c:a copy -tcp_nodelay 0 -tag:v 7 -tag:a 10 -f tee"), std::string::npos) << args;
  EXPECT_NE(args.find("[f=flv:onfail=abort:bsfs/v=extract_extradata:bsfs/a=aac_adtstoasc]C:/tap/muxed.flv|"
                      "[f=flv:onfail=abort:bsfs/v=extract_extradata:bsfs/a=aac_adtstoasc]rtmp://"),
            std::string::npos) << args;
  config.localFlvTapPath.clear();
  args = buildRtmpFfmpegArguments(config);
  EXPECT_EQ(args.find("-tag:"), std::string::npos) << "direct FLV re-tags on its own: " << args;
  config.localFlvTapPath = "C:/tap/muxed.flv";
  config.videoBitstreamCodec = "hevc";
  args = buildRtmpFfmpegArguments(config);
  EXPECT_EQ(args.find("-tag:"), std::string::npos) << "HEVC keeps enhanced-FLV fourccs: " << args;
}

TEST(RtmpFfmpegArgs, SharedAacIsCopiedWithoutPcmResampleClock) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.timestampedVideoInput = true;
  config.hasAudio = true;
  config.audioBitstreamInput = true;
  const auto args = corevideo::modules::buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-f aac -i pipe:3"), std::string::npos);
  EXPECT_NE(args.find("-c:v copy -c:a copy"), std::string::npos);
  EXPECT_EQ(args.find("-c:a aac"), std::string::npos);
  EXPECT_EQ(args.find("aresample"), std::string::npos);
  EXPECT_EQ(args.find("-f f32le"), std::string::npos);
}

// 2026-09-20: GPU-direct HEVC/AV1. The raw elementary stream on pipe:0 needs the
// matching raw demuxer; -c:v copy into FLV is unchanged and this FFmpeg writes
// the enhanced-RTMP fourcc itself (no -tag:v).
TEST(RtmpFfmpegArgs, BitstreamInputModeNamesTheRawDemuxerPerCodec) {
  using corevideo::modules::rawDemuxerForBitstreamCodec;
  EXPECT_STREQ(rawDemuxerForBitstreamCodec("h264"), "h264");
  EXPECT_STREQ(rawDemuxerForBitstreamCodec("hevc"), "hevc");
  EXPECT_STREQ(rawDemuxerForBitstreamCodec("av1"), "obu");
  EXPECT_STREQ(rawDemuxerForBitstreamCodec("bogus"), "h264");

  for (const auto& [codec, demuxer] : {std::pair{"hevc", "hevc"}, std::pair{"av1", "obu"}}) {
    corevideo::modules::RtmpFfmpegArgsConfig config;
    config.videoBitstreamInput = true;
    config.videoBitstreamCodec = codec;
    config.fps = 60;
    config.hasAudio = true;
    config.audioInput = "pipe:3";
    const auto args = corevideo::modules::buildRtmpFfmpegArguments(config);
    const std::string clock = "-use_wallclock_as_timestamps 1 -r 60 -f ";
    EXPECT_NE(args.find(clock + demuxer +
                        " -probesize 65536 -analyzeduration 1 -thread_queue_size 512 -i pipe:0"),
              std::string::npos) << codec << " :: " << args;
    EXPECT_NE(args.find("-c:v copy"), std::string::npos) << codec;
    EXPECT_EQ(args.find("-tag:v"), std::string::npos) << codec;
    EXPECT_EQ(args.find("-f h264 "), std::string::npos) << codec;
    if (std::string(codec) == "hevc") {
      EXPECT_NE(args.find("-bsf:v setts=ts=N/(60*TB)"), std::string::npos);
    }
  }
}

TEST(RtmpFfmpegArgs, BitstreamRtmpCoalescesSmallWritesWithoutChangingSrt) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  for (const auto* endpoint : {"rtmp://live.example/app/test", "rtmps://live.example/app/test"}) {
    config.endpoint = endpoint;
    const auto args = buildRtmpFfmpegArguments(config);
    EXPECT_NE(args.find(" -tcp_nodelay 0 -f flv "), std::string::npos);
    EXPECT_NE(args.find(" -c:v copy"), std::string::npos);
  }
  config.endpoint = "srt://127.0.0.1:9021?mode=caller";
  config.container = "mpegts";
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_EQ(args.find("tcp_nodelay"), std::string::npos);
  EXPECT_NE(args.find(" -f mpegts "), std::string::npos);
}

TEST(RtmpFfmpegArgs, LiveBitstreamAudioDoesNotAddASecondPacingClock) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  for (const auto* codec : {"h264", "hevc", "av1"}) {
    config.videoBitstreamCodec = codec;
    config.timestampedVideoInput = std::string(codec) == "hevc";
    config.hasAudio = true;
    config.audioInput = "pipe:3";
    const auto live = buildRtmpFfmpegArguments(config);
    EXPECT_EQ(live.find(" -re "), std::string::npos);
    EXPECT_NE(live.find(" -i pipe:3"), std::string::npos);
    EXPECT_NE(live.find(" -af aresample=async=1:first_pts=0"), std::string::npos);
    config.hasAudio = false;
    const auto silence = buildRtmpFfmpegArguments(config);
    EXPECT_NE(silence.find(" -re -f lavfi -i anullsrc="), std::string::npos);
  }
}

TEST(RtmpFfmpegArgs, QaTapReceivesTheSameMuxedPacketsAsRtmp) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.localFlvTapPath = "C:/qa/received.flv";
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find(" -map 0:v:0 -map 1:a:0 -c:v copy"), std::string::npos);
  EXPECT_NE(args.find(" -f tee \"[f=flv:onfail=abort]C:/qa/received.flv|[f=flv:onfail=abort]"), std::string::npos);
  config.localFlvTapPath.clear();
  const auto normal = buildRtmpFfmpegArguments(config);
  EXPECT_EQ(normal.find(" -f tee "), std::string::npos);
  EXPECT_NE(normal.find(" -f flv "), std::string::npos);
}

TEST(RtmpFfmpegArgs, TimestampedHevcUsesContainerClockWithoutRewritingTimestamps) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.videoBitstreamCodec = "hevc";
  config.timestampedVideoInput = true;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-f mpegts -probesize"), std::string::npos);
  EXPECT_EQ(args.find("use_wallclock_as_timestamps"), std::string::npos);
  EXPECT_EQ(args.find("setts="), std::string::npos);
  EXPECT_NE(args.find("-c:v copy"), std::string::npos);
}

TEST(RtmpFfmpegArgs, TimestampedH264UsesEncoderClockInsteadOfPipeArrival) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  config.videoBitstreamCodec = "h264";
  config.timestampedVideoInput = true;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-f mpegts -probesize"), std::string::npos);
  EXPECT_EQ(args.find("use_wallclock_as_timestamps"), std::string::npos);
  EXPECT_EQ(args.find("setts="), std::string::npos);
}

namespace {
std::vector<uint8_t> videoPes(const std::vector<uint8_t>& wire) {
  std::vector<uint8_t> result;
  for (size_t i = 0; i < wire.size(); i += 188) {
    if ((wire[i + 1] & 0x1f) != 1 || wire[i + 2] != 0) continue;
    const size_t start = i + 4 + ((wire[i + 3] & 0x20) ? 1 + wire[i + 4] : 0);
    result.insert(result.end(), wire.begin() + start, wire.begin() + i + 188);
  }
  return result;
}
uint64_t pesPts(const std::vector<uint8_t>& pes, size_t start = 9) {
  return (uint64_t((pes[start] >> 1) & 7) << 30) |
         (uint64_t(pes[start + 1]) << 22) |
         (uint64_t(pes[start + 2] >> 1) << 15) |
         (uint64_t(pes[start + 3]) << 7) | (pes[start + 4] >> 1);
}
}

TEST(EncodedVideoTransportStream, PreservesGapsAndReorderingAcrossBurstDelivery) {
  EncodedVideoTransportStream stream;
  std::vector<uint8_t> payload{0, 0, 0, 1, 0x46, 1, 0x50};
  GpuEncodedChunk chunk;
  chunk.data = payload.data(); chunk.size = payload.size(); chunk.timingValid = true;
  std::vector<uint8_t> wire;
  chunk.pts100ns = chunk.dts100ns = 100000000;
  ASSERT_TRUE(stream.packetize(chunk, wire));
  EXPECT_EQ(pesPts(videoPes(wire)), uint64_t{0});
  chunk.pts100ns += 1000000; // six frame slots elapsed, not one callback
  chunk.dts100ns += 500000;
  ASSERT_TRUE(stream.packetize(chunk, wire));
  const auto pes = videoPes(wire);
  EXPECT_EQ(pesPts(pes), uint64_t{9000});
  EXPECT_EQ(pesPts(pes, 14), uint64_t{4500});
  EXPECT_FALSE(stream.packetize(chunk, wire)); // duplicate DTS is a defect, not a new frame
  EXPECT_TRUE(wire.empty());
}

TEST(EncodedVideoTransportStream, PacketBoundariesPreservePayloadBytes) {
  for (size_t size : {size_t{7}, size_t{161}, size_t{162}, size_t{163}, size_t{184}, size_t{65537}}) {
    EncodedVideoTransportStream stream;
    std::vector<uint8_t> payload(size, 0x55);
    const uint8_t aud[] = {0, 0, 0, 1, 0x46, 1, 0x50};
    std::copy(std::begin(aud), std::end(aud), payload.begin());
    GpuEncodedChunk chunk;
    chunk.data = payload.data(); chunk.size = size; chunk.timingValid = true;
    std::vector<uint8_t> wire;
    ASSERT_TRUE(stream.packetize(chunk, wire));
    EXPECT_EQ(wire.size() % 188, size_t{0});
    const auto pes = videoPes(wire);
    ASSERT_EQ(pes.size(), payload.size() + 14);
    EXPECT_TRUE(std::equal(payload.begin(), payload.end(), pes.begin() + 14));
  }
}

// #1707: a video PES that fits declares its length (a demuxer hands the picture on
// at its last byte, not at the next picture's start); a larger one stays open.
// #1732: endVideo() starts the next access unit with a delimiter-only PES one frame
// after the last picture, so FFmpeg's parser releases the last picture (and an
// open-ended PES ends).
TEST(EncodedVideoTransportStream, AVideoPesThatFitsDeclaresItsLength) {
  for (size_t size : {size_t{7}, size_t{65000}, size_t{65600}, size_t{300000}}) {
    EncodedVideoTransportStream stream;
    std::vector<uint8_t> payload(size, 0x55);
    const uint8_t aud[] = {0, 0, 0, 1, 0x46, 1, 0x50};
    std::copy(std::begin(aud), std::end(aud), payload.begin());
    GpuEncodedChunk chunk;
    chunk.data = payload.data(); chunk.size = size; chunk.timingValid = true;
    chunk.pts100ns = chunk.dts100ns = 100000000;
    chunk.duration100ns = 166667;
    std::vector<uint8_t> wire;
    ASSERT_TRUE(stream.packetize(chunk, wire));
    const auto pes = videoPes(wire);
    const size_t declared = (size_t{pes[4]} << 8) | pes[5];
    if (pes.size() - 6 <= 0xffff) EXPECT_EQ(declared, pes.size() - 6) << size;
    else EXPECT_EQ(declared, size_t{0}) << size;

    std::vector<uint8_t> end;
    ASSERT_TRUE(stream.endVideo(end));
    ASSERT_EQ(end.size(), size_t{188});
    EXPECT_EQ(end[1] & 0x40, 0x40) << "starts a PES on the video PID";
    EXPECT_EQ(((end[1] & 0x1f) << 8) | end[2], 0x100);
    const auto endPes = videoPes(end);
    ASSERT_EQ(endPes.size(), size_t{14 + 7});
    EXPECT_EQ(endPes[3], uint8_t{0xe0}) << "a video PES the parser reads";
    EXPECT_EQ((size_t{endPes[4]} << 8) | endPes[5], endPes.size() - 6) << "bounded: handed on at its last byte";
    EXPECT_EQ(pesPts(endPes), uint64_t{1500}) << "one frame after the last picture";
    EXPECT_TRUE(std::equal(std::begin(aud), std::end(aud), endPes.begin() + 14)) << "an HEVC delimiter, nothing else";
  }
  EncodedVideoTransportStream h264(EncodedVideoTransportStream::Codec::H264);
  std::vector<uint8_t> picture{0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21};
  GpuEncodedChunk chunk;
  chunk.data = picture.data(); chunk.size = picture.size(); chunk.timingValid = true;
  chunk.pts100ns = chunk.dts100ns = 100000000;
  chunk.duration100ns = 166667;
  std::vector<uint8_t> wire, end;
  ASSERT_TRUE(h264.packetize(chunk, wire));
  ASSERT_TRUE(h264.endVideo(end));
  const auto endPes = videoPes(end);
  const std::vector<uint8_t> h264Aud{0, 0, 0, 1, 0x09, 0xf0};
  ASSERT_EQ(endPes.size(), size_t{14} + h264Aud.size());
  EXPECT_TRUE(std::equal(h264Aud.begin(), h264Aud.end(), endPes.begin() + 14)) << "an H.264 delimiter";
  EncodedVideoTransportStream unstarted;
  EXPECT_FALSE(unstarted.endVideo(end));
}

TEST(EncodedVideoTransportStream, MissingTimingDoesNotInventAClock) {
  EncodedVideoTransportStream stream;
  uint8_t payload[] = {0, 0, 1, 0x26, 1, 0};
  GpuEncodedChunk chunk;
  chunk.data = payload; chunk.size = sizeof(payload);
  std::vector<uint8_t> wire;
  EXPECT_FALSE(stream.packetize(chunk, wire));
  chunk.timingValid = true;
  ASSERT_TRUE(stream.packetize(chunk, wire));
  EXPECT_EQ(pesPts(videoPes(wire)), uint64_t{0});
}

TEST(EncodedVideoTransportStream, H264EnvelopePreservesFrameGapsAndDeclaresAvc) {
  EncodedVideoTransportStream stream(EncodedVideoTransportStream::Codec::H264);
  std::vector<uint8_t> payload{0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21};
  GpuEncodedChunk chunk;
  chunk.data = payload.data(); chunk.size = payload.size(); chunk.timingValid = true;
  chunk.keyframe = true;
  chunk.pts100ns = chunk.dts100ns = 100000000;
  std::vector<uint8_t> wire;
  ASSERT_TRUE(stream.packetize(chunk, wire));
  // PMT stream_type: AVC/H.264. Byte 12, after the two-byte program_info_length
  // (#538 S8 fixed a PMT that omitted its low byte; FFmpeg had been probing PES).
  EXPECT_EQ(wire[188 + 5 + 12], uint8_t{0x1b});
  EXPECT_EQ(pesPts(videoPes(wire)), uint64_t{0});
  chunk.keyframe = false;
  chunk.pts100ns += 1000000;
  chunk.dts100ns += 1000000;
  ASSERT_TRUE(stream.packetize(chunk, wire));
  EXPECT_EQ(pesPts(videoPes(wire)), uint64_t{9000});
}

// Review finding 6 (mac streaming Phase 2): the bundled ffmpeg's static
// OpenSSL has no trust store, so without these an rtmps:// stream accepted ANY
// certificate (proven against a local self-signed s_server; with them the same
// server is refused with "certificate verify failed", a host-name mismatch is
// refused, and YouTube/Facebook ingests verify against /etc/ssl/cert.pem).
TEST(RtmpFfmpegArgs, RtmpsVerifiesTheServerCertificateAgainstTheGivenBundle) {
  corevideo::modules::RtmpFfmpegArgsConfig config;
  config.endpoint = "rtmps://a.rtmps.youtube.com/live2/key";
  config.tlsCaFile = "/etc/ssl/cert.pem";
  const std::string args = corevideo::modules::buildRtmpFfmpegArguments(config);
  const auto verify = args.find(" -tls_verify 1 -ca_file \"/etc/ssl/cert.pem\"");
  ASSERT_NE(verify, std::string::npos) << args;
  EXPECT_LT(verify, args.find(" -f flv ")) << "protocol options precede the output they apply to: " << args;
}

TEST(RtmpFfmpegArgs, PlainRtmpAndAnUnsetBundleCarryNoTlsOptions) {
  corevideo::modules::RtmpFfmpegArgsConfig plain;
  plain.endpoint = "rtmp://a.rtmp.youtube.com/live2/key";
  plain.tlsCaFile = "/etc/ssl/cert.pem";
  EXPECT_EQ(corevideo::modules::buildRtmpFfmpegArguments(plain).find("tls_verify"), std::string::npos);
  corevideo::modules::RtmpFfmpegArgsConfig unset;
  unset.endpoint = "rtmps://a.rtmps.youtube.com/live2/key";
  EXPECT_EQ(corevideo::modules::buildRtmpFfmpegArguments(unset).find("tls_verify"), std::string::npos)
      << "Windows passes no bundle and keeps its ffmpeg's own TLS behaviour";
}

TEST(RtmpFfmpegArgs, ACaBundlePathWithSpacesIsQuotedAsOneArgument) {
  corevideo::modules::RtmpFfmpegArgsConfig config;
  config.endpoint = "rtmps://ingest.example.com/app/key";
  config.tlsCaFile = "/Library/Application Support/CoreVideo Pro/ca.pem";
  const std::string args = corevideo::modules::buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-ca_file \"/Library/Application Support/CoreVideo Pro/ca.pem\""), std::string::npos) << args;
}

// #1452: the raw-video fallback converts and labels BT.709 limited. swscale's
// default for a BGRA pipe is BT.601, the exact defect fixed on every other output.
TEST(RtmpFfmpegArgs, RawBgraIsConvertedAndLabelledBt709Limited) {
  auto config = baseConfig();
  config.videoInputPixelFormat = "bgra";
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_NE(args.find("-vf scale=out_color_matrix=bt709:out_range=tv,setparams=range=tv:colorspace=bt709:"
                      "color_primaries=bt709:color_trc=bt709"), std::string::npos) << args;
  EXPECT_NE(args.find("-colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv"),
            std::string::npos) << args;
}

TEST(RtmpFfmpegArgs, RawNv12TapIsLabelledButNeverReconverted) {
  auto config = baseConfig();
  config.videoInputPixelFormat = "nv12";
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_EQ(args.find("out_color_matrix"), std::string::npos) << args;
  // The frames are LABELLED, or FFmpeg 8 treats the tap as BT.601 and converts it.
  EXPECT_NE(args.find("-vf setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709"),
            std::string::npos) << args;
  EXPECT_NE(args.find("-colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv"),
            std::string::npos) << args;
}

TEST(RtmpFfmpegArgs, GpuBitstreamCopyAddsNoColourFilter) {
  auto config = baseConfig();
  config.videoBitstreamInput = true;
  const auto args = buildRtmpFfmpegArguments(config);
  EXPECT_EQ(args.find("setparams"), std::string::npos) << args;
  EXPECT_EQ(args.find("-colorspace"), std::string::npos) << "copy keeps the encoder's own VUI: " << args;
}

// #1708: a silent stream's silence is paced by the video written: the samples owed
// are exactly the video's duration at 48 kHz, in steps of at most 200 ms, never
// negative, and exact over hours (no per-call rounding to accumulate).
TEST(SilentStreamAudio, SilenceFollowsTheVideoWrittenAndCatchesUpInSteps) {
  using corevideo::modules::SilentStreamAudio;
  EXPECT_EQ(SilentStreamAudio::framesDue(0, 0), 0);
  EXPECT_EQ(SilentStreamAudio::framesDue(-5, 0), 0);
  EXPECT_EQ(SilentStreamAudio::framesDue(166'667, 0), 800);  // one 60 fps picture
  EXPECT_EQ(SilentStreamAudio::framesDue(166'667, 800), 0);
  EXPECT_EQ(SilentStreamAudio::framesDue(10'000'000, 0), SilentStreamAudio::kMaxCatchUpFrames) << "1 s owed: capped";
  EXPECT_EQ(SilentStreamAudio::framesDue(10'000'000, 47'000), 1000);
  EXPECT_EQ(SilentStreamAudio::framesDue(10'000'000, 60'000), 0) << "ahead of the video: nothing, never negative";
  // Ten hours of 60 fps, one picture per call: the silence written equals the
  // video's duration exactly.
  int64_t written = 0;
  const int64_t pictures = 10LL * 3600 * 60;
  for (int64_t k = 1; k <= pictures; ++k) written += SilentStreamAudio::framesDue(k * 10'000'000 / 60, written);
  EXPECT_EQ(written, 10LL * 3600 * 48000);
  // The raw path counts whole frames at the stream fps, from the process's own
  // baseline: after an in-run restart at frame 900, frame 960 is 1 s, not 16 s.
  EXPECT_EQ(SilentStreamAudio::rawVideoDuration100ns(60, 0, 60), 10'000'000);
  EXPECT_EQ(SilentStreamAudio::rawVideoDuration100ns(960, 900, 60), 10'000'000);
  EXPECT_EQ(SilentStreamAudio::rawVideoDuration100ns(900, 900, 60), 0);
  EXPECT_EQ(SilentStreamAudio::rawVideoDuration100ns(30, 0, 0), 0);
  EXPECT_EQ(SilentStreamAudio::framesDue(SilentStreamAudio::rawVideoDuration100ns(960, 900, 60), 0),
            SilentStreamAudio::kMaxCatchUpFrames)
      << "the new process owes 1 s (capped per call), not the whole run";
}

// #1708: the PCM writer's queue holds 5 s of the process's layout. The silent
// stream's 2 ch 48 kHz must get its full 5 s, not the 20 bytes a 0 x 0 layout gave.
TEST(SilentStreamAudio, ThePcmQueueHoldsFiveSecondsOfTheProcessLayout) {
  using corevideo::modules::pcmQueueBoundBytes;
  EXPECT_EQ(pcmQueueBoundBytes(2, 48000), size_t{48000} * 2 * sizeof(float) * 5);
  EXPECT_GT(pcmQueueBoundBytes(2, 48000), size_t{9600} * 2 * sizeof(float)) << "a 200 ms buffer must fit";
  EXPECT_EQ(pcmQueueBoundBytes(0, 0), size_t{20}) << "what the Program's empty layout gave";
}
