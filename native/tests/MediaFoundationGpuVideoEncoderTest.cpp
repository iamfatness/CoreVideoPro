#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#include "LocalHttpPutServer.h"  // winsock2 before <windows.h>
#include "compositor/ComPtrLite.h"
#include "modules/OutputFfmpegProcess.h"
#include "modules/ProgramAacEncoder.h"
#include "modules/GpuVideoEncoder.h"
#include "modules/HlsTlsPolicy.h"
#include "modules/Interfaces.h"
#include "modules/IsolatedOutputSender.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"
#include "modules/RtmpFfmpegArgs.h"
#include "modules/EncodedVideoTransportStream.h"

#include <codecapi.h>
#include <d3d11.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <optional>
#include <iterator>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

namespace {

corevideo::modules::VideoFrame makeEncoderSourceFrame(int64_t frameNumber, int64_t grayValue) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = "test";
  frame.width = frame.pixelWidth = 64;
  frame.height = frame.pixelHeight = 64;
  frame.naturalWidth = 64;
  frame.naturalHeight = 64;
  frame.pixelStride = 64 * 4;
  frame.timestampMs = frameNumber * 16;
  frame.frameId = frameNumber;
  auto pixels = std::make_shared<std::vector<uint8_t>>(64 * 64 * 4, static_cast<uint8_t>(grayValue));
  for (size_t i = 0; i < pixels->size(); i += 4) {
    const auto v = static_cast<uint8_t>(grayValue & 0xFF);
    (*pixels)[i + 0] = v;
    (*pixels)[i + 1] = v;
    (*pixels)[i + 2] = v;
    (*pixels)[i + 3] = 0xFF;
  }
  frame.pixels = std::move(pixels);
  return frame;
}

int normalizedSystemExitCode(int status) {
  if (status == -1) return -1;
  if ((status & 0xFF00) != 0) return (status >> 8) & 0xFF;
  return status;
}

}  // namespace

#define MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP()                                  \
  auto encoder = corevideo::modules::createMediaFoundationGpuVideoEncoder();          \
  if (!encoder) {                                                                  \
    std::fprintf(stderr,                                                            \
                 "MISSING_EVIDENCE: createMediaFoundationGpuVideoEncoder " \
                 "returned null; GPU encode round-trip did not run\n");           \
    return;                                                                        \
  }

// End-to-end proof of the GPU-direct encode path (#521 slice 1, Task 3;
// parametrized per codec 2026-09-20, Task 7): the compositor renders a solid
// mid-gray program into its DEDICATED keyed-mutex encoder texture; the MF
// hardware MFT bound for `codec` opens that shared handle, converts BGRA->NV12
// on the GPU and encodes it; the emitted elementary stream (`rawDemuxer` names
// the ffmpeg demuxer for it) decodes back to the same mid-gray picture. With
// `alsoMuxToFlv` the raw stream is additionally copy-muxed into FLV, which is
// the on-rig proof that the muxer the GPU-direct sender feeds accepts this
// bitstream as-is - for HEVC that means the MFT honoured B-frames OFF.
// Self-skips where the hardware encoder or ffmpeg is absent, so CI stays green
// on machines without either.
static void runRoundTrip(const char* codec, const char* rawDemuxer, bool alsoMuxToFlv,
                         bool requestIdr = false) {
  MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP();
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);

  constexpr int64_t kGray = 128;  // mid-gray; the coded Y plane must read back near this.

  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "gpu-direct-smoke";
  plan.renderPlanId = "gpu-direct-smoke";
  plan.width = 320;
  plan.height = 180;
  plan.fps = 60;
  plan.skipCpuReadback = true;
  plan.fullProgramReadback = true;
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = "route:test";
  layer.kind = "participant-video";
  layer.participantId = "test";
  layer.sourceId = "zoom:test";
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.borderStyle = "none";
  plan.layers.push_back(layer);

  const auto start = std::chrono::steady_clock::now();
  (void)compositor->render(plan, {makeEncoderSourceFrame(1, kGray)});

  std::vector<uint8_t> encodedBytes;
  std::vector<uint8_t> transportBytes;
  std::vector<double> expectedTimes;
  corevideo::modules::EncodedVideoTransportStream transport(std::string(codec) == "h264"
      ? corevideo::modules::EncodedVideoTransportStream::Codec::H264
      : corevideo::modules::EncodedVideoTransportStream::Codec::Hevc);
  int64_t firstDts = -1;
  int invalidTimestamps = 0;
  int chunksReceived = 0;
  int keyframes = 0;
  std::mutex encodedMutex;
  std::condition_variable encodedCv;
  auto sink = [&](const corevideo::modules::GpuEncodedChunk& chunk) {
    std::lock_guard<std::mutex> lock(encodedMutex);
    encodedBytes.insert(encodedBytes.end(), chunk.data, chunk.data + chunk.size);
    if (std::string(codec) == "hevc" || std::string(codec) == "h264") {
      std::vector<uint8_t> wire;
      if (!transport.packetize(chunk, wire)) {
        ++invalidTimestamps;
        std::fprintf(stderr, "invalid packet pts=%lld dts=%lld valid=%d\n",
            static_cast<long long>(chunk.pts100ns), static_cast<long long>(chunk.dts100ns), chunk.timingValid);
      }
      if (firstDts < 0) firstDts = chunk.dts100ns;
      expectedTimes.push_back(static_cast<double>(chunk.pts100ns - firstDts) / 10000000.0);
      transportBytes.insert(transportBytes.end(), wire.begin(), wire.end());
    }
    ++chunksReceived;
    if (chunk.keyframe) ++keyframes;
    encodedCv.notify_all();
  };

  corevideo::modules::GpuVideoEncoderConfig encoderConfig{
      plan.width, plan.height, plan.fps, 6000, requestIdr ? 10.0 : 2.0, "cbr", "high"};
  encoderConfig.codec = codec;
  if (!encoder->start(encoderConfig, sink)) {
    std::fprintf(stderr, "MISSING_EVIDENCE: encoder start unavailable; GPU encode round-trip did not run\n");
    return;
  }

  constexpr int64_t kFrames = 12;
  // The compositor can start later than the MFT (or temporarily miss its
  // texture deadline). Input requests must survive this gap, rather than being
  // discarded until the hardware encoder has no outstanding credits left.
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  for (int64_t i = 0; i < kFrames; ++i) {
    if (requestIdr && i == 5) ASSERT_TRUE(encoder->requestKeyframe());
    const auto frame = compositor->render(
        plan, {makeEncoderSourceFrame(start.time_since_epoch().count() + i, kGray)});
    EXPECT_FALSE(frame.encoderSharedTexture.sharedHandleHex.empty())
        << "frameNumber=" << frame.frameNumber << " lacks encoder shared texture";
    corevideo::modules::GpuVideoEncoderFrame encodeFrame;
    encodeFrame.publishedFrameNumber = frame.encoderSharedTexture.publishedFrameNumber;
    encodeFrame.sharedHandleHex = frame.encoderSharedTexture.sharedHandleHex;
    encodeFrame.width = frame.encoderSharedTexture.width;
    encodeFrame.height = frame.encoderSharedTexture.height;
    encodeFrame.frameNumber = frame.frameNumber;
    ASSERT_TRUE(encoder->submit(encodeFrame));
    std::this_thread::sleep_for(std::chrono::milliseconds(8));
  }
  {
    std::unique_lock<std::mutex> lock(encodedMutex);
    encodedCv.wait_for(lock, std::chrono::seconds(8), [&] { return chunksReceived > 0; });
    EXPECT_GE(chunksReceived, 1);
    EXPECT_GE(keyframes, 1) << "no keyframe emitted";
    if (requestIdr) EXPECT_GE(keyframes, 2)
        << "an explicit IDR request did not produce a second keyframe inside a 10-second GOP";
    EXPECT_GE(encodedBytes.size(), static_cast<size_t>(64));
  }
  encoder->stop();
  ASSERT_EQ(invalidTimestamps, 0);
  EXPECT_TRUE(encoder->healthy());

  const std::filesystem::path ffmpegDir = "C:\\ffmpeg\\bin";
  const auto ffmpegExe = ffmpegDir / "ffmpeg.exe";
  std::error_code ec;
  if (!std::filesystem::exists(ffmpegExe, ec) || ec) {
    std::fprintf(stderr,
                 "MISSING_EVIDENCE: MediaFoundationGpuVideoEncoder round-trip codec=%s "
                 "(ffmpeg absent at C:\\ffmpeg\\bin); bitstream produced, pixels unverified\n",
                 codec);
    return;
  }

  const auto work = std::filesystem::temp_directory_path() /
                    ("corevideo-mf-encode-smoke-" + std::to_string(start.time_since_epoch().count()));
  std::filesystem::create_directories(work, ec);
  const auto rawPath = work / (std::string("program.") + rawDemuxer);
  const auto yuvPath = work / "decoded.yuv";
  {
    std::ofstream raw(rawPath, std::ios::binary);
    raw.write(reinterpret_cast<const char*>(encodedBytes.data()),
              static_cast<std::streamsize>(encodedBytes.size()));
  }

  // Decode to yuv420p and read the CODED Y plane directly: -pix_fmt gray would
  // expand limited->full range and shift a mid-gray by ~1.16x, so the Y plane is
  // the range-independent way to prove the encoded picture is what we rendered.
  // Wrap the whole command in an extra quote pair: cmd.exe strips the outermost
  // quotes, which would otherwise mangle both quoted paths (std::system gotcha).
  const std::string inner = "\"" + ffmpegExe.string() + "\" -v error -f " + rawDemuxer + " -i \"" +
                            rawPath.string() + "\" -f rawvideo -pix_fmt yuv420p \"" +
                            yuvPath.string() + "\"";
  const std::string cmd = "\"" + inner + "\"";
  const int status = normalizedSystemExitCode(std::system(cmd.c_str()));
  ASSERT_EQ(status, 0) << "ffmpeg decode failed status=" << status << " raw=" << rawPath.string();

  std::ifstream yuv(yuvPath, std::ios::binary);
  const std::vector<uint8_t> decoded((std::istreambuf_iterator<char>(yuv)),
                                     std::istreambuf_iterator<char>());
  const size_t lumaBytes = static_cast<size_t>(plan.width) * static_cast<size_t>(plan.height);
  const size_t frameBytes = lumaBytes * 3 / 2;
  ASSERT_GE(decoded.size(), frameBytes) << "decoded less than one full frame";
  const size_t frames = decoded.size() / frameBytes;
  double sum = 0.0;
  size_t count = 0;
  for (size_t f = 0; f < frames; ++f) {
    const size_t base = f * frameBytes;
    for (size_t i = 0; i < lumaBytes; ++i) {
      sum += decoded[base + i];
      ++count;
    }
  }
  const double meanLuma = count ? sum / static_cast<double>(count) : 0.0;
  std::fprintf(stderr,
               "[mf-gpu-encode-test] decoded %zu frame(s), mean coded luma=%.1f (input gray=%lld)\n",
               frames, meanLuma, static_cast<long long>(kGray));
  // A real mid-gray picture. Black would read ~16, white ~235, garbage random.
  EXPECT_TRUE(std::fabs(meanLuma - static_cast<double>(kGray)) <= 16.0)
      << "decoded mean coded luma " << meanLuma << " is not within 16 of the encoded gray " << kGray;

  if (alsoMuxToFlv) {
    // The FLV muxer refuses reordered raw HEVC ("Packet is missing PTS"). This
    // copy-mux is the on-rig proof that the MFT honoured B-frames OFF.
    const auto flvPath = rawPath.parent_path() / (std::string("gpu-encode-") + codec + ".flv");
    corevideo::modules::RtmpFfmpegArgsConfig muxConfig;
    muxConfig.videoBitstreamInput = true;
    muxConfig.videoBitstreamCodec = codec;
    muxConfig.fps = plan.fps;
    muxConfig.timestampedVideoInput = std::string(codec) == "hevc" || std::string(codec) == "h264";
    muxConfig.endpoint = flvPath.string();
    auto muxArgs = corevideo::modules::buildRtmpFfmpegArguments(muxConfig);
    auto muxInput = rawPath;
    if (muxConfig.timestampedVideoInput) {
      muxInput = work / (std::string("timed-") + codec + ".ts");
      std::ofstream ts(muxInput, std::ios::binary);
      ts.write(reinterpret_cast<const char*>(transportBytes.data()), transportBytes.size());
    }
    muxArgs.replace(muxArgs.find("pipe:0"), 6, "\"" + muxInput.string() + "\"");
    muxArgs.insert(muxArgs.find(" -f flv"), " -shortest");
    const std::string muxInner = "\"" + ffmpegExe.string() + "\" -y" + muxArgs;
    const int muxStatus = normalizedSystemExitCode(std::system(("\"" + muxInner + "\"").c_str()));
    EXPECT_EQ(muxStatus, 0) << codec << " raw bitstream did not copy-mux into FLV: " << rawPath.string();
    if (std::string(codec) == "hevc" || std::string(codec) == "h264") {
      const auto probePath = work / "color.txt";
      const auto ffprobeExe = ffmpegDir / "ffprobe.exe";
      const std::string probeInner = "\"" + ffprobeExe.string() +
          "\" -v error -select_streams v:0 -show_entries stream=color_range,color_space,color_transfer,color_primaries"
          " -of default=noprint_wrappers=1 \"" + flvPath.string() + "\" > \"" + probePath.string() + "\"";
      ASSERT_EQ(normalizedSystemExitCode(std::system(("\"" + probeInner + "\"").c_str())), 0);
      std::ifstream probe(probePath);
      const std::string color((std::istreambuf_iterator<char>(probe)), std::istreambuf_iterator<char>());
      EXPECT_TRUE(color.find("color_range=tv") != std::string::npos) << color;
      EXPECT_TRUE(color.find("color_space=bt709") != std::string::npos) << color;
      EXPECT_TRUE(color.find("color_transfer=bt709") != std::string::npos) << color;
      EXPECT_TRUE(color.find("color_primaries=bt709") != std::string::npos) << color;
      const auto timingPath = work / "timing.txt";
      const auto timingCmd = "\"" + ffprobeExe.string() +
          "\" -v error -select_streams v:0 -show_entries packet=pts_time -of csv=p=0 \"" +
          flvPath.string() + "\" > \"" + timingPath.string() + "\"";
      ASSERT_EQ(normalizedSystemExitCode(std::system(("\"" + timingCmd + "\"").c_str())), 0);
      std::ifstream timings(timingPath);
      double previous = -1, current = 0;
      int packetCount = 0;
      while (timings >> current) {
        if (previous >= 0 && packetCount < static_cast<int>(expectedTimes.size()))
          EXPECT_TRUE(std::fabs(current - previous - (expectedTimes[packetCount] - expectedTimes[packetCount - 1])) < 0.002);
        previous = current;
        ++packetCount;
      }
      EXPECT_GE(packetCount, 2); // a burst read from disk must retain video cadence
      EXPECT_EQ(packetCount, static_cast<int>(expectedTimes.size()));
    }
    std::error_code fec;
    std::filesystem::remove(flvPath, fec);
  }
}

// #601: the configured rate control must reach the MFT, and it must mean the
// same thing the CPU (FFmpeg) path means by it. Pure mapping - no hardware, so
// this runs on every Windows machine. The measurement that proves the mapping
// actually BINDS is StreamBackpressureRateProbe.ConfiguredBitrateIsHonoured.
TEST(MediaFoundationGpuVideoEncoder, RateControlVocabularyMapsOntoTheCodecApi) {
  using corevideo::modules::mediaFoundationPeakBitrateBps;
  using corevideo::modules::mediaFoundationRateControlMode;

  EXPECT_EQ(mediaFoundationRateControlMode("cbr"),
            static_cast<unsigned int>(eAVEncCommonRateControlMode_CBR));
  EXPECT_EQ(mediaFoundationRateControlMode("vbr"),
            static_cast<unsigned int>(eAVEncCommonRateControlMode_PeakConstrainedVBR));
  // normalizeRateControl() only ever produces "cbr" or "vbr"; anything else
  // reaching here is a caller that skipped it, and cbr is the safe reading.
  EXPECT_EQ(mediaFoundationRateControlMode("nonsense"),
            static_cast<unsigned int>(eAVEncCommonRateControlMode_CBR));

  // The peak mirrors RtmpFfmpegArgs' maxrate rule exactly.
  EXPECT_EQ(mediaFoundationPeakBitrateBps("cbr", 6000), 6000u * 1000u);
  EXPECT_EQ(mediaFoundationPeakBitrateBps("vbr", 6000), 9000u * 1000u);
  EXPECT_EQ(mediaFoundationPeakBitrateBps("vbr", 2001), 3001500u);
  EXPECT_GT(mediaFoundationPeakBitrateBps("cbr", 0), 0u);
}

TEST(MediaFoundationGpuVideoEncoder, RejectsUnrepresentableBitrateBeforeHardwareStartup) {
  auto encoder = corevideo::modules::createMediaFoundationGpuVideoEncoder();
  ASSERT_TRUE(encoder != nullptr);
  corevideo::modules::GpuVideoEncoderConfig config{1920, 1080, 60, 0, 2.0, "cbr", "high"};
  for (int rate : {0, -1, (std::numeric_limits<int>::max)()}) {
    config.bitrateKbps = rate;
    EXPECT_FALSE(encoder->start(config, [](const corevideo::modules::GpuEncodedChunk&) {}));
    EXPECT_EQ(encoder->lastFailure(), "invalid-bitrate");
  }
  config.rateControl = "vbr";
  config.bitrateKbps = static_cast<int>((std::numeric_limits<unsigned int>::max)() / 1500u + 1u);
  EXPECT_FALSE(encoder->start(config, [](const corevideo::modules::GpuEncodedChunk&) {}));
  EXPECT_EQ(encoder->lastFailure(), "invalid-bitrate");
}

TEST(MediaFoundationGpuVideoEncoder, DirectSharedTextureH264RoundTrip) { runRoundTrip("h264", "h264", false); }
// #1452: the H.264 stream (the default codec) is labelled BT.709 limited too;
// the mux step probes color_range/space/transfer/primaries.
TEST(MediaFoundationGpuVideoEncoder, DirectSharedTextureH264MuxIsLabelledBt709Limited) { runRoundTrip("h264", "h264", true); }
TEST(MediaFoundationGpuVideoEncoder, RequestIdrProducesAnotherDecodableH264Frame) {
  runRoundTrip("h264", "h264", false, true);
}
TEST(MediaFoundationGpuVideoEncoder, DirectSharedTextureHevcRoundTripMuxesWithoutBFrames) { runRoundTrip("hevc", "hevc", true); }
TEST(MediaFoundationGpuVideoEncoder, DirectSharedTextureAv1RoundTrip) { runRoundTrip("av1", "obu", true); }

// #565: how big are GPU-direct access units at the stream's real size and rate,
// for a still picture and for one that changes every frame? The near-empty AV1
// units (~54 bytes) were measured on the fake engine's near-static gradient;
// H.264 gets padded to its CBR rate by H264CbrFiller and AV1 gets no filler. A
// still picture SHOULD cost almost nothing; a changing one must not.
struct PayloadMeasure {
  int chunks = 0;
  int keyframes = 0;
  double meanInterBytes = 0;
};

static corevideo::modules::VideoFrame makeNoiseSourceFrame(int64_t frameNumber, uint32_t seed) {
  corevideo::modules::VideoFrame frame;
  constexpr int kW = 480, kH = 270;
  frame.participantId = "test";
  frame.width = frame.pixelWidth = kW;
  frame.height = frame.pixelHeight = kH;
  frame.naturalWidth = kW;
  frame.naturalHeight = kH;
  frame.pixelStride = kW * 4;
  frame.timestampMs = frameNumber * 16;
  frame.frameId = frameNumber;
  auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(kW) * kH * 4, 0xFF);
  uint32_t x = seed * 2654435761u + 1u;
  for (size_t i = 0; i < pixels->size(); i += 4) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    (*pixels)[i + 0] = static_cast<uint8_t>(x);
    (*pixels)[i + 1] = static_cast<uint8_t>(x >> 8);
    (*pixels)[i + 2] = static_cast<uint8_t>(x >> 16);
  }
  frame.pixels = std::move(pixels);
  return frame;
}

static std::optional<PayloadMeasure> measurePayload(const char* codec, bool changing) {
  auto encoder = corevideo::modules::createMediaFoundationGpuVideoEncoder();
  if (!encoder) return std::nullopt;
  auto compositor = corevideo::modules::createD3D11Compositor();
  if (!compositor) return std::nullopt;
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = plan.renderPlanId = "payload-measure";
  plan.width = 1920;
  plan.height = 1080;
  plan.fps = 60;
  plan.skipCpuReadback = true;
  plan.fullProgramReadback = true;
  corevideo::modules::CompositorRenderPlanLayer layer;
  layer.layerId = "route:test";
  layer.kind = "participant-video";
  layer.participantId = "test";
  layer.sourceId = "zoom:test";
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.borderStyle = "none";
  plan.layers.push_back(layer);
  const auto start = std::chrono::steady_clock::now();
  auto source = [&](int64_t i) {
    return changing ? makeNoiseSourceFrame(start.time_since_epoch().count() + i, static_cast<uint32_t>(i + 1))
                    : makeNoiseSourceFrame(start.time_since_epoch().count() + i, 7u);
  };
  (void)compositor->render(plan, {source(0)});
  std::mutex mutex;
  PayloadMeasure m;
  double interBytes = 0;
  int inter = 0;
  auto sink = [&](const corevideo::modules::GpuEncodedChunk& chunk) {
    std::lock_guard<std::mutex> lock(mutex);
    ++m.chunks;
    if (chunk.keyframe) ++m.keyframes;
    else { interBytes += static_cast<double>(chunk.size); ++inter; }
  };
  corevideo::modules::GpuVideoEncoderConfig config{1920, 1080, 60, 6000, 2.0, "cbr", "high"};
  config.codec = codec;
  if (!encoder->start(config, sink)) return std::nullopt;
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  for (int64_t i = 1; i <= 180; ++i) {
    const auto frame = compositor->render(plan, {source(i)});
    corevideo::modules::GpuVideoEncoderFrame f;
    f.publishedFrameNumber = frame.encoderSharedTexture.publishedFrameNumber;
    f.sharedHandleHex = frame.encoderSharedTexture.sharedHandleHex;
    f.width = frame.encoderSharedTexture.width;
    f.height = frame.encoderSharedTexture.height;
    f.frameNumber = frame.frameNumber;
    (void)encoder->submit(f);
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  encoder->stop();
  std::lock_guard<std::mutex> lock(mutex);
  m.meanInterBytes = inter ? interBytes / inter : 0;
  return m;
}

TEST(MediaFoundationGpuVideoEncoder, Av1PayloadFollowsThePictureAt1080p60) {
  const double budget = 6'000'000.0 / 8.0 / 60.0;  // bytes per frame at the configured rate
  for (const char* codec : {"hevc", "av1"}) {
    const auto still = measurePayload(codec, false);
    const auto moving = measurePayload(codec, true);
    if (!still || !moving) {
      std::fprintf(stderr, "MISSING_EVIDENCE: %s hardware encoder unavailable; payload not measured\n", codec);
      continue;
    }
    std::fprintf(stderr,
                 "[payload-measure] codec=%s still: chunks=%d mean-inter=%.0f B | moving: chunks=%d mean-inter=%.0f B"
                 " (budget %.0f B/frame)\n",
                 codec, still->chunks, still->meanInterBytes, moving->chunks, moving->meanInterBytes, budget);
    EXPECT_GE(moving->chunks, 150) << codec;
    EXPECT_GE(moving->meanInterBytes, 0.5 * budget)
        << codec << ": a picture that changes every frame was encoded near-empty (#565)";
  }
}

TEST(MediaFoundationGpuVideoEncoder, HevcRepeatedStartStopWithoutProducerIsBounded) {
  MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP();
  corevideo::modules::GpuVideoEncoderConfig config{320, 180, 60, 6000, 2.0, "cbr", "high"};
  config.codec = "hevc";
  for (int cycle = 0; cycle < 20; ++cycle) {
    if (!encoder->start(config, [](const corevideo::modules::GpuEncodedChunk&) {})) {
      if (cycle == 0) {
        std::fprintf(stderr, "MISSING_EVIDENCE: HEVC hardware encoder unavailable; repeated start/stop did not run\n");
        return;
      }
      ASSERT_TRUE(false) << "HEVC restart failed at cycle " << cycle;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    const auto before = std::chrono::steady_clock::now();
    encoder->stop();
    EXPECT_TRUE(std::chrono::steady_clock::now() - before < std::chrono::seconds(2))
        << "HEVC stop blocked at cycle " << cycle;
    encoder->stop();  // idempotent, including the activation shutdown
  }
}

TEST(MediaFoundationGpuVideoEncoder, HevcRepeatedActiveEncodeShutdown) {
  // Exercise driver callbacks and outstanding encoded samples, not only an
  // idle event queue. Each cycle verifies a decodable HEVC payload before stop.
  for (int cycle = 0; cycle < 10; ++cycle) runRoundTrip("hevc", "hevc", true);
}

// #521 slice 1, Task 5: an unhealthy or not-running encoder fails submit(). This
// is the contract the OutputDestinationSupervisor rides — a device loss sets
// healthy_=false in the encode loop (deviceRemovedReason()), after which submit()
// returns false, the sender reports a video-write failure, and the supervisor
// restarts it (re-deciding the encode path). A real TDR is not injected here; the
// device-loss classification is verified by inspection + the round-trip test above
// proving healthy() stays true on the happy path.
TEST(MediaFoundationGpuVideoEncoder, SubmitFailsWhenNotRunningSoTheSupervisorRestarts) {
  MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP();
  corevideo::modules::GpuVideoEncoderFrame frame;
  frame.sharedHandleHex = "0x1234";
  frame.width = 320;
  frame.height = 180;
  frame.frameNumber = 1;
  // Before start(): not running and not healthy, so submit must fail.
  EXPECT_FALSE(encoder->healthy());
  EXPECT_FALSE(encoder->submit(frame));
  // After stop() (idempotent from the never-started state) the contract holds.
  encoder->stop();
  EXPECT_FALSE(encoder->submit(frame));
}

// Review of #1473 (round 2): a session that DECLARES its source size (the
// multiview output, WHIP) and is handed a texture of another size goes
// unhealthy, so its owner sees it. A shipping Program stream declares none and
// keeps main's behaviour byte for byte: during a Program resolution change the
// encoder texture can change size before the sender restarts, and that window
// must not turn into an ffmpeg-write-failed restart storm.
static void runSizeMismatch(bool declareSource, bool expectHealthy) {
  MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP();
  corevideo::modules::ComPtrLite<ID3D11Device> device;
  corevideo::modules::ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = 640;
  desc.Height = 360;
  desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
  corevideo::modules::ComPtrLite<ID3D11Texture2D> texture;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, texture.put())));
  corevideo::modules::ComPtrLite<IDXGIResource> resource;
  ASSERT_TRUE(SUCCEEDED(texture->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(resource.put()))));
  HANDLE handle = nullptr;
  ASSERT_TRUE(SUCCEEDED(resource->GetSharedHandle(&handle)));
  char hex[32];
  std::snprintf(hex, sizeof(hex), "0x%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(handle)));

  corevideo::modules::GpuVideoEncoderConfig config{320, 180, 30, 2000, 2.0, "cbr", "high"};
  if (declareSource) {
    config.sourceWidth = 320;
    config.sourceHeight = 180;
  }
  if (!encoder->start(config, [](const corevideo::modules::GpuEncodedChunk&) {})) {
    std::fprintf(stderr, "MISSING_EVIDENCE: encoder start unavailable; mismatch test did not run\n");
    return;
  }
  corevideo::modules::GpuVideoEncoderFrame frame;
  frame.sharedHandleHex = hex;
  frame.width = 640;
  frame.height = 360;
  ASSERT_TRUE(encoder->submit(frame));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(expectHealthy ? 2 : 5);
  while (encoder->healthy() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  if (expectHealthy) {
    EXPECT_TRUE(encoder->healthy()) << "a shipping stream (no declared source) changed behaviour on a size mismatch";
    EXPECT_TRUE(encoder->submit(frame)) << "the shipping sender would report ffmpeg-write-failed";
  } else {
    EXPECT_FALSE(encoder->healthy()) << "a 640x360 texture for a declared 320x180 source left the encoder healthy";
    EXPECT_FALSE(encoder->submit(frame)) << "the owner must see submit() fail";
  }
  encoder->stop();
}

TEST(MediaFoundationGpuVideoEncoder, AMismatchedTextureForADeclaredSourceMakesTheEncoderUnhealthy) {
  runSizeMismatch(/*declareSource=*/true, /*expectHealthy=*/false);
}

TEST(MediaFoundationGpuVideoEncoder, AShippingStreamKeepsMainBehaviourOnASizeMismatch) {
  runSizeMismatch(/*declareSource=*/false, /*expectHealthy=*/true);
}

namespace {
corevideo::modules::VideoFrame grayFrame(const char* participantId, int64_t frameNumber, int gray) {
  auto frame = makeEncoderSourceFrame(frameNumber, gray);
  frame.participantId = participantId;
  return frame;
}

corevideo::modules::CompositorRenderPlan twoToneProgram(int width, int height) {
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = plan.renderPlanId = "scaled-program";
  plan.width = width;
  plan.height = height;
  plan.fps = 60;
  plan.skipCpuReadback = true;
  plan.fullProgramReadback = true;
  for (const auto* id : {"left", "right"}) {
    corevideo::modules::CompositorRenderPlanLayer layer;
    layer.layerId = std::string("route:") + id;
    layer.kind = "participant-video";
    layer.participantId = id;
    layer.sourceId = std::string("zoom:") + id;
    layer.rect = {std::string(id) == "left" ? 0.f : 0.5f, 0.f, 0.5f, 1.f};
    layer.borderStyle = "none";
    plan.layers.push_back(layer);
  }
  return plan;
}

// Coded (BT.709 limited) luma of a full-range gray.
double codedLuma(int gray) { return 16.0 + 219.0 * gray / 255.0; }
}  // namespace

// #1612 (b)/(c): a Program stream encodes at ITS OWN render size, scaled from whatever
// size Program renders, and the encoded pictures carry Program. The incident: a 1080p
// HEVC encoder given the 4K Program texture encoded black (84 bytes a frame) because
// its private copy was the encoded size and CopyResource between sizes does nothing.
// Program here is two halves of different grays; each decoded half must read its own
// gray, which proves the picture is Program, scaled whole, not black and not cropped.
// `resizeTo*` > 0 changes the Program size half way through (a live canvas change):
// the encoder must keep running and keep carrying Program.
static void runScaledProgramEncode(const char* codec, const char* rawDemuxer, int programWidth, int programHeight,
                                   int encodeWidth, int encodeHeight, int resizeToWidth = 0, int resizeToHeight = 0) {
  MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP();
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  constexpr int kLeftGray = 48;
  constexpr int kRightGray = 200;
  auto plan = twoToneProgram(programWidth, programHeight);
  const auto start = std::chrono::steady_clock::now();
  (void)compositor->render(plan, {grayFrame("left", 1, kLeftGray), grayFrame("right", 1, kRightGray)});

  std::vector<uint8_t> encodedBytes;
  std::mutex encodedMutex;
  std::condition_variable encodedCv;
  int chunks = 0;
  auto sink = [&](const corevideo::modules::GpuEncodedChunk& chunk) {
    std::lock_guard<std::mutex> lock(encodedMutex);
    encodedBytes.insert(encodedBytes.end(), chunk.data, chunk.data + chunk.size);
    ++chunks;
    encodedCv.notify_all();
  };
  corevideo::modules::GpuVideoEncoderConfig config{encodeWidth, encodeHeight, 60, 8000, 2.0, "cbr", "high"};
  config.codec = codec;
  if (!encoder->start(config, sink)) {
    std::fprintf(stderr, "MISSING_EVIDENCE: encoder start unavailable for %s %dx%d; scaled encode did not run\n",
                 codec, encodeWidth, encodeHeight);
    return;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  constexpr int64_t kFrames = 24;
  size_t bytesBeforeResize = 0;
  for (int64_t i = 0; i < kFrames; ++i) {
    if (resizeToWidth > 0 && i == kFrames / 2) {
      {
        std::lock_guard<std::mutex> lock(encodedMutex);
        bytesBeforeResize = encodedBytes.size();
      }
      plan = twoToneProgram(resizeToWidth, resizeToHeight);
    }
    const auto frame = compositor->render(plan, {grayFrame("left", start.time_since_epoch().count() + i, kLeftGray),
                                                 grayFrame("right", start.time_since_epoch().count() + i, kRightGray)});
    if (frame.encoderSharedTexture.sharedHandleHex.empty()) continue;
    EXPECT_EQ(frame.encoderSharedTexture.width, plan.width);
    corevideo::modules::GpuVideoEncoderFrame encodeFrame;
    encodeFrame.publishedFrameNumber = frame.encoderSharedTexture.publishedFrameNumber;
    encodeFrame.sharedHandleHex = frame.encoderSharedTexture.sharedHandleHex;
    encodeFrame.width = frame.encoderSharedTexture.width;
    encodeFrame.height = frame.encoderSharedTexture.height;
    encodeFrame.frameNumber = frame.frameNumber;
    ASSERT_TRUE(encoder->submit(encodeFrame)) << "frame " << i;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  {
    std::unique_lock<std::mutex> lock(encodedMutex);
    encodedCv.wait_for(lock, std::chrono::seconds(8), [&] { return chunks >= 4; });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_TRUE(encoder->healthy()) << "a Program of another size must never make a Program stream unhealthy";
  encoder->stop();
  ASSERT_GE(chunks, 1);
  const double bytesPerChunk = static_cast<double>(encodedBytes.size()) / chunks;
  std::fprintf(stderr, "[mf-gpu-encode-test] %s program %dx%d%s -> encode %dx%d: %d chunk(s), %.0f bytes/chunk\n", codec,
               programWidth, programHeight, resizeToWidth > 0 ? " (resized live)" : "", encodeWidth, encodeHeight,
               chunks, bytesPerChunk);
  if (resizeToWidth > 0) EXPECT_GT(encodedBytes.size(), bytesBeforeResize) << "the encoder stopped at the resize";

  const std::filesystem::path ffmpegExe = "C:\\ffmpeg\\bin\\ffmpeg.exe";
  std::error_code ec;
  if (!std::filesystem::exists(ffmpegExe, ec) || ec) {
    std::fprintf(stderr, "MISSING_EVIDENCE: ffmpeg absent; scaled encode %s pixels unverified\n", codec);
    return;
  }
  const auto work = std::filesystem::temp_directory_path() /
                    ("corevideo-mf-scaled-" + std::to_string(start.time_since_epoch().count()));
  std::filesystem::create_directories(work, ec);
  const auto rawPath = work / (std::string("program.") + rawDemuxer);
  const auto yuvPath = work / "decoded-64x36.yuv";
  {
    std::ofstream raw(rawPath, std::ios::binary);
    raw.write(reinterpret_cast<const char*>(encodedBytes.data()), static_cast<std::streamsize>(encodedBytes.size()));
  }
  // Decode, then average down to 64x36 (area) so each half is a few uniform columns.
  // Same pixel format in and out: the coded (limited-range) values are kept.
  const std::string inner = "\"" + ffmpegExe.string() + "\" -v error -f " + rawDemuxer + " -i \"" + rawPath.string() +
                            "\" -vf scale=64:36:flags=area -f rawvideo -pix_fmt yuv420p \"" + yuvPath.string() + "\"";
  ASSERT_EQ(normalizedSystemExitCode(std::system(("\"" + inner + "\"").c_str())), 0) << rawPath.string();
  std::ifstream yuv(yuvPath, std::ios::binary);
  const std::vector<uint8_t> decoded((std::istreambuf_iterator<char>(yuv)), std::istreambuf_iterator<char>());
  constexpr size_t kLuma = 64 * 36;
  constexpr size_t kFrameBytes = kLuma * 3 / 2;
  ASSERT_GE(decoded.size(), kFrameBytes);
  const size_t frames = decoded.size() / kFrameBytes;
  // The last decoded picture: after the resize when there was one.
  const size_t base = (frames - 1) * kFrameBytes;
  double left = 0, right = 0;
  int count = 0;
  for (int row = 4; row < 32; ++row) {
    for (int column = 4; column < 24; ++column) {
      left += decoded[base + static_cast<size_t>(row) * 64 + column];
      right += decoded[base + static_cast<size_t>(row) * 64 + 40 + column];
      ++count;
    }
  }
  left /= count;
  right /= count;
  std::fprintf(stderr, "[mf-gpu-encode-test] last picture: left luma %.1f (want %.1f), right luma %.1f (want %.1f)\n",
               left, codedLuma(kLeftGray), right, codedLuma(kRightGray));
  EXPECT_NEAR(left, codedLuma(kLeftGray), 12.0) << "the left half is not Program (black reads 16)";
  EXPECT_NEAR(right, codedLuma(kRightGray), 12.0) << "the right half is not Program (black reads 16)";
  std::filesystem::remove_all(work, ec);
}

// The incident's configuration: Program 1080p, stream profile 4K HEVC GPU-direct.
TEST(MediaFoundationGpuVideoEncoder, A1080pProgramEncodesAsA4kHevcStreamCarryingProgram) {
  runScaledProgramEncode("hevc", "hevc", 1920, 1080, 3840, 2160);
}

// The reverse: Program 4K, stream 1080p (what the owner's stream actually ran at).
TEST(MediaFoundationGpuVideoEncoder, A4kProgramEncodesAsA1080pHevcStreamCarryingProgram) {
  runScaledProgramEncode("hevc", "hevc", 3840, 2160, 1920, 1080);
}

TEST(MediaFoundationGpuVideoEncoder, AnH264StreamScalesAProgramOfAnotherSize) {
  runScaledProgramEncode("h264", "h264", 1280, 720, 1920, 1080);
}

// #1684 (continuous frame grid, owner rulings #1038 / #1674). A live canvas
// change 1080p -> 4K -> 1080p mid-stream: the encoded stream's PTS grid has no
// hole (every step one frame), every slot the encoder missed is an explicit
// repeat (repeated == skipped), the new size's input stage is built off the
// encode thread (no input step on it near a frame long), and the switch back
// reuses the kept 1080p stage. A delivery-grid move forward then back (#538,
// frames 30-59 delivered one slot late) forces at least one missed slot
// deterministically: it is a counted repeat, and the move back absorbs a
// picture (counted), so the grid stays continuous and ends with no offset.
TEST(MediaFoundationGpuVideoEncoder, ALiveCanvasChangeKeepsAContinuousFrameGridWithCountedRepeats) {
  MAKE_MEDIA_FOUNDATION_GPU_ENCODER_OR_SKIP();
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  std::mutex mutex;
  std::vector<int64_t> pts;
  auto sink = [&](const corevideo::modules::GpuEncodedChunk& chunk) {
    std::lock_guard<std::mutex> lock(mutex);
    if (chunk.timingValid) pts.push_back(chunk.pts100ns);
  };
  corevideo::modules::GpuVideoEncoderConfig config{1920, 1080, 60, 8000, 2.0, "cbr", "high"};
  config.codec = "hevc";
  if (!encoder->start(config, sink)) {
    std::fprintf(stderr, "MISSING_EVIDENCE: hevc encoder start unavailable; continuous grid unverified\n");
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  auto plan = twoToneProgram(1920, 1080);
  constexpr int kFrames = 240;
  auto next = std::chrono::steady_clock::now();
  for (int i = 0; i < kFrames; ++i) {
    if (i == 80) plan = twoToneProgram(3840, 2160);
    if (i == 160) plan = twoToneProgram(1920, 1080);
    const auto frame = compositor->render(plan, {grayFrame("left", start.time_since_epoch().count() + i, 48),
                                                 grayFrame("right", start.time_since_epoch().count() + i, 200)});
    if (!frame.encoderSharedTexture.sharedHandleHex.empty()) {
      corevideo::modules::GpuVideoEncoderFrame encodeFrame;
      encodeFrame.publishedFrameNumber = frame.encoderSharedTexture.publishedFrameNumber;
      encodeFrame.sharedHandleHex = frame.encoderSharedTexture.sharedHandleHex;
      encodeFrame.width = frame.encoderSharedTexture.width;
      encodeFrame.height = frame.encoderSharedTexture.height;
      encodeFrame.frameNumber = frame.frameNumber;
      // #538 grid: a buffered frame's delivery deadline. Frames 30-59 are
      // delivered one slot late (a render stall's lateness), then it recovers.
      encodeFrame.deliveryTimeline100ns = 1'000'000'000LL + frame.frameNumber * 10'000'000LL / 60 +
                                          (i >= 30 && i < 60 ? 10'000'000LL / 60 : 0);
      ASSERT_TRUE(encoder->submit(encodeFrame)) << "frame " << i;
    }
    next += std::chrono::microseconds(16667);
    std::this_thread::sleep_until(next);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const auto skipped = encoder->skippedProgramFrames();
  const auto repeated = encoder->repeatedProgramFrames();
  const auto longestStepMs = encoder->longestInputStepMs();
  const auto absorbed = encoder->absorbedProgramFrames();
  EXPECT_TRUE(encoder->appliesGridSlotOffset());
  EXPECT_TRUE(encoder->healthy());
  encoder->stop();

  std::lock_guard<std::mutex> lock(mutex);
  ASSERT_GE(pts.size(), static_cast<size_t>(kFrames / 2)) << "too few pictures encoded";
  constexpr int64_t kFrame100ns = 10000000 / 60;
  int holes = 0;
  for (size_t i = 1; i < pts.size(); ++i) {
    const int64_t step = pts[i] - pts[i - 1];
    if (std::llabs(step - kFrame100ns) > 2) {
      ++holes;
      std::fprintf(stderr, "[continuous-grid] step %lld x100ns between pictures %zu and %zu\n",
                   static_cast<long long>(step), i - 1, i);
    }
  }
  std::fprintf(stderr, "[continuous-grid] %zu pictures, skipped=%llu repeated=%llu absorbed=%llu longest input step %.1f ms\n",
               pts.size(), static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(repeated),
               static_cast<unsigned long long>(absorbed), longestStepMs);
  EXPECT_EQ(holes, 0) << "the stream's frame grid has a hole";
  EXPECT_GT(repeated, 0u) << "the forced grid move produced no repeat";
  EXPECT_EQ(repeated, skipped) << "a missed slot was not encoded as a repeat";
  EXPECT_GE(absorbed, 1u) << "the grid's move back absorbed no picture (the A/V offset would stay)";
  EXPECT_GE(longestStepMs, 0.0);
  EXPECT_LT(longestStepMs, 16.7) << "an input step held the encode thread for a frame or more";
}

// #1707 (the #1703 drill): a stream stop closed SRT before the last video frame
// was out, so the receiver kept a partial last frame ("Error during demuxing: I/O
// error"). Real compositor, real hardware encoder, real FFmpeg, a local SRT
// listener writing what it receives: stop mid-stream several times, each at a
// different point of the GOP. Every received file must decode with no error, and
// the receiver must hold exactly the units the sender reports it wrote.
namespace {
struct SinkProcess {
  HANDLE process = nullptr;
  std::filesystem::path errorLog;
};
SinkProcess startProcessLogged(const std::string& commandLine, const std::filesystem::path& errorLog) {
  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  HANDLE err = ::CreateFileW(errorLog.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = nullptr;
  startup.hStdOutput = err;
  startup.hStdError = err;
  PROCESS_INFORMATION info{};
  std::string line = commandLine;
  const BOOL ok = ::CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                   &startup, &info);
  if (err != INVALID_HANDLE_VALUE) ::CloseHandle(err);
  if (!ok) return {};
  ::CloseHandle(info.hThread);
  return {info.hProcess, errorLog};
}
std::string readText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
// #1707: the FFmpeg runtime these tests drive: the one the senders resolve
// (COREVIDEO_FFMPEG_BIN_DIR, beside the core, PATH), then C:\ffmpeg\bin. It
// needs ffprobe beside it. Empty when there is none; the tests then FAIL - a
// stream-stop proof that cannot run is not a pass.
std::filesystem::path streamTestFfmpegDir() {
  namespace fs = std::filesystem;
  std::error_code missing;
  std::vector<fs::path> candidates;
  const auto resolved = corevideo::modules::resolveOutputFfmpegExecutable("");
  if (!resolved.empty()) candidates.push_back(fs::path(resolved).parent_path());
  candidates.emplace_back("C:\\ffmpeg\\bin");
  for (const auto& dir : candidates)
    if (fs::exists(dir / "ffmpeg.exe", missing) && fs::exists(dir / "ffprobe.exe", missing)) return dir;
  return {};
}

// A full-size source of noise (one of four fixed patterns, by frame): every
// picture encodes far over 64 KiB, so each video PES is open-ended.
corevideo::modules::VideoFrame noiseFrame(const char* participantId, int64_t frameNumber, int width, int height) {
  static std::vector<std::shared_ptr<std::vector<uint8_t>>> patterns;
  if (patterns.empty()) {
    uint32_t state = 1707;
    for (int p = 0; p < 4; ++p) {
      auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * height * 4);
      for (size_t i = 0; i < pixels->size(); ++i) {
        state = state * 1664525u + 1013904223u;
        (*pixels)[i] = (i % 4 == 3) ? 0xff : static_cast<uint8_t>(state >> 24);
      }
      patterns.push_back(std::move(pixels));
    }
  }
  corevideo::modules::VideoFrame frame;
  frame.participantId = participantId;
  frame.width = frame.pixelWidth = frame.naturalWidth = width;
  frame.height = frame.pixelHeight = frame.naturalHeight = height;
  frame.pixelStride = width * 4;
  frame.timestampMs = frameNumber * 16;
  frame.frameId = frameNumber;
  frame.pixels = patterns[static_cast<size_t>(frameNumber) % patterns.size()];
  return frame;
}
}  // namespace

TEST(StreamStop, RepeatedMidStreamStopsLeaveEveryFrameDecodableAndCounted) {
  namespace fs = std::filesystem;
  const fs::path ffmpegDir = streamTestFfmpegDir();
  std::error_code missing;
  ASSERT_FALSE(ffmpegDir.empty()) << "no ffmpeg.exe + ffprobe.exe (COREVIDEO_FFMPEG_BIN_DIR, beside the core, PATH, "
                                     "C:\\ffmpeg\\bin): the stream-stop proof cannot run";
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  const fs::path work = fs::temp_directory_path() /
                        ("corevideo-stream-stop-" + std::to_string(::GetCurrentProcessId()));
  fs::create_directories(work, missing);
  const auto start = std::chrono::steady_clock::now();
  const auto smallPlan = twoToneProgram(1280, 720);
  const auto largePlan = twoToneProgram(1920, 1080);
  const std::vector<uint8_t> smallPixels(1280u * 720u * 4u, 0x40);
  const std::vector<uint8_t> largePixels(1920u * 1080u * 4u, 0x40);
  const std::vector<float> programAudio(800u * 2u, 0.0f);  // one 60 fps tick of 48 kHz stereo
  // Stops at different points of a 2 s GOP (60 fps): early, mid-GOP, late; with
  // the shared Program AAC (one transport stream on FFmpeg's stdin, the show's
  // default) and with PCM on its own input (the second FFmpeg input).
  // `large`: 1080p noise at 40 Mbps, so every picture is over 64 KiB and the
  // last one is an open-ended PES: the stop must close it itself (#1707).
  // `Silent`: no Program audio at all; the sender's own silence pipe must let
  // FFmpeg reach EOF and flush, not be ended at the deadline (#1708).
  enum class Audio { SharedAac, Pcm, Silent };
  // `latencyMs`: the SRT latency of both ends. #1732: the outputs drill's 600 ms
  // (a hold of 750 ms) is where the last picture, flushed by FFmpeg only at EOF,
  // went out with the close and the receiver cut it.
  struct StopCase {
    Audio audio;
    int frames;
    bool large;
    int latencyMs = 120;
  };
  const StopCase cases[] = {{Audio::SharedAac, 75, false}, {Audio::SharedAac, 140, false},
                            {Audio::SharedAac, 205, false}, {Audio::Pcm, 75, false},
                            {Audio::Pcm, 140, false},       {Audio::Pcm, 205, false},
                            {Audio::SharedAac, 75, true},   {Audio::SharedAac, 140, true},
                            {Audio::Silent, 75, false},     {Audio::Silent, 140, false},
                            {Audio::SharedAac, 110, false, 600}, {Audio::SharedAac, 175, false, 600}};
  int run = 0;
  bool keepWork = false;
  std::string countMismatches;
  for (const auto& stopCase : cases) {
    const int frames = stopCase.frames;
    const auto& plan = stopCase.large ? largePlan : smallPlan;
    const auto& programPixels = stopCase.large ? largePixels : smallPixels;
    ++run;
    const int port = 39170 + run;
    const fs::path received = work / ("received-" + std::to_string(run) + ".ts");
    // The listener stores the bytes SRT delivered as they are (no demux, no remux),
    // so the count is what reached the receiver, not what a remuxer kept.
    auto sink = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -loglevel error -y "
                                   "-f data -i \"srt://127.0.0.1:" + std::to_string(port) +
                                   "?mode=listener&latency=" + std::to_string(stopCase.latencyMs * 1000) +
                                   "\" -map 0 -c copy -f data \"" + received.string() + "\"",
                                   work / ("sink-" + std::to_string(run) + ".log"));
    ASSERT_NE(sink.process, nullptr) << "could not start the SRT listener";
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto sender = corevideo::modules::createFfmpegSrtOutputSender();
    ASSERT_NE(sender, nullptr);
    corevideo::modules::OutputDestinationSettings settings;
    settings.id = "srt";
    settings.label = "SRT";
    settings.protocol = "srt";
    settings.host = "127.0.0.1";
    settings.port = port;
    settings.mode = "caller";
    settings.latencyMs = stopCase.latencyMs;
    settings.ffmpegBinDirectory = ffmpegDir.string();
    settings.videoCodec = "h265";
    settings.width = plan.width;
    settings.height = plan.height;
    settings.fps = 60;
    if (stopCase.large) settings.targetBitrateMbps = 40.0;
    corevideo::modules::ProgramAacEncoder aac;
    if (stopCase.audio == Audio::SharedAac) {
      if (!aac.start()) {
        std::fprintf(stderr, "MISSING_EVIDENCE: no AAC encoder; the shared-AAC stop runs did not run\n");
        ::TerminateProcess(sink.process, 1);
        ::CloseHandle(sink.process);
        continue;
      }
      sender->setSharedAacEnabled(true);
    }
    int64_t firstFrameNumber = -1;
    double elapsedMs = 0;
    auto next = std::chrono::steady_clock::now();
    corevideo::modules::OutputSenderSession session;
    std::string lastStatus, lastResult, lastWarning;
    for (int i = 0; i < frames + 120; ++i) {  // ~2 s to connect, then `frames` more
      const int64_t sourceFrame = start.time_since_epoch().count() + i;
      auto frame = stopCase.large
          ? compositor->render(plan, {noiseFrame("left", i, 960, 1080), noiseFrame("right", i + 1, 960, 1080)})
          : compositor->render(plan, {grayFrame("left", sourceFrame, 48), grayFrame("right", sourceFrame, 200)});
      // MediaCore attaches the Program pixels (the vcam/output tap); the D3D11
      // compositor alone exports only the encoder texture the GPU path reads.
      frame.programFullBgra.width = plan.width;
      frame.programFullBgra.height = plan.height;
      frame.programFullBgra.bgra = programPixels;
      if (firstFrameNumber < 0) firstFrameNumber = frame.frameNumber;
      const bool withAudio = stopCase.audio != Audio::Silent;
      session = sender->sync({"srt"}, &frame, elapsedMs, {settings}, nullptr, withAudio ? 2 : 0,
                             withAudio ? 48000 : 0);
      if (stopCase.audio == Audio::SharedAac) {
        // As MediaCore does: Program AAC anchored to the Program frame clock.
        std::vector<corevideo::modules::ProgramAacPacket> packets;
        if (aac.encode(programAudio, 2, 48000, packets)) {
          for (auto& packet : packets) {
            packet.anchorFrameNumber = firstFrameNumber;
            packet.anchorSampleIndex = 0;
            packet.anchorOffset100ns = 0;
            sender->submitEncodedAudio(packet);
          }
        }
      } else if (stopCase.audio == Audio::Pcm) {
        sender->submitAudio(programAudio, 2, 48000);
      }
      if (!session.senders.empty()) {
        lastStatus = session.senders.front().status;
        lastResult = session.senders.front().lastResultCode;
        lastWarning = session.senders.front().warning;
      }
      elapsedMs += 1000.0 / 60.0;
      next += std::chrono::microseconds(16667);
      std::this_thread::sleep_until(next);
    }
    session = sender->sync({}, nullptr, elapsedMs);  // Stop, mid-GOP
    ASSERT_FALSE(session.senders.empty());
    const auto stop = session.senders.front().lastStop;
    ASSERT_TRUE(stop.has_value()) << "run " << run << ": the stop was not reported; before it the sender said "
                                  << lastStatus << " " << lastResult << " " << lastWarning;
    EXPECT_FALSE(stop->drainTimedOut) << "run " << run;
    EXPECT_FALSE(stop->ffmpegTerminated) << "run " << run << ": FFmpeg was ended before it flushed";
    EXPECT_EQ(stop->queuedChunksDiscarded, 0) << "run " << run;
    EXPECT_GT(stop->holdMs, 0) << "run " << run << ": the SRT stop did not hold the connection for the receiver";
    if (stopCase.large)
      EXPECT_GT(stop->lastVideoUnitBytes, 65535) << "run " << run << ": the last picture fit a bounded PES; "
                                                 << "the open-ended case was not exercised";
    if (stopCase.audio == Audio::SharedAac) aac.stop();
    sender.reset();
    const DWORD sinkExit = ::WaitForSingleObject(sink.process, 10000);
    if (sinkExit != WAIT_OBJECT_0) ::TerminateProcess(sink.process, 1);
    ::CloseHandle(sink.process);
    EXPECT_EQ(sinkExit, WAIT_OBJECT_0) << "run " << run << ": the listener never saw the stream end";
    // FFmpeg's SRT listener ends EVERY stream, whole or cut, on "Error during
    // demuxing: I/O error" (the peer's close); anything else is a fault. The
    // packet count and the decode below are what prove the end arrived whole.
    {
      std::istringstream lines(readText(sink.errorLog));
      std::string line, other;
      while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line.find("Error during demuxing: I/O error") == std::string::npos) other += line + "\n";
      }
      EXPECT_EQ(other, "") << "run " << run << ": the receiver logged a fault";
    }

    // Decodable to the last frame, and exactly the units the sender wrote.
    const fs::path decodeLog = work / ("decode-" + std::to_string(run) + ".log");
    auto decode = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -v error -i \"" +
                                     received.string() + "\" -map 0:v:0 -f null -", decodeLog);
    ASSERT_NE(decode.process, nullptr);
    ::WaitForSingleObject(decode.process, 60000);
    ::CloseHandle(decode.process);
    EXPECT_EQ(readText(decodeLog), "") << "run " << run << ": a received frame does not decode";
    // Pictures received: video packets over 16 bytes (the smallest picture here
    // is ~48; nothing smaller is a picture).
    const fs::path countLog = work / ("sizes-" + std::to_string(run) + ".txt");
    auto count = startProcessLogged("\"" + (ffmpegDir / "ffprobe.exe").string() + "\" -v error -select_streams v:0 "
                                    "-show_entries packet=size -of csv=p=0 \"" + received.string() + "\"", countLog);
    ASSERT_NE(count.process, nullptr);
    ::WaitForSingleObject(count.process, 60000);
    ::CloseHandle(count.process);
    long long receivedPackets = 0;
    {
      std::istringstream sizes(readText(countLog));
      std::string line;
      while (std::getline(sizes, line))
        if (std::atoll(line.c_str()) > 16) ++receivedPackets;
    }
    std::fprintf(stderr, "[stream-stop] run %d (%s%s): stopped after %d frames, sender wrote %lld (last %lld bytes), "
                 "receiver holds %lld, stop %lld ms\n", run,
                 stopCase.audio == Audio::SharedAac ? "shared AAC" : stopCase.audio == Audio::Pcm ? "PCM" : "silent",
                 stopCase.large ? ", >64 KiB pictures" : "", frames, static_cast<long long>(stop->videoUnitsWritten),
                 static_cast<long long>(stop->lastVideoUnitBytes), receivedPackets,
                 static_cast<long long>(stop->stopMs));
    if (receivedPackets != stop->videoUnitsWritten) {
      // Where the difference is: the received packets' timestamps (first, last),
      // and the files kept for a look.
      const fs::path packetsLog = work / ("packets-" + std::to_string(run) + ".csv");
      auto packets = startProcessLogged("\"" + (ffmpegDir / "ffprobe.exe").string() + "\" -v error -select_streams v:0 "
                                        "-show_entries packet=pts,dts,flags,size -of csv=p=0 \"" + received.string() +
                                        "\"", packetsLog);
      if (packets.process) {
        ::WaitForSingleObject(packets.process, 60000);
        ::CloseHandle(packets.process);
      }
      const std::string list = readText(packetsLog);
      const auto firstLines = list.substr(0, (std::min)(list.size(), static_cast<size_t>(160)));
      const auto lastLines = list.size() > 160 ? list.substr(list.size() - 160) : std::string();
      std::fprintf(stderr, "[stream-stop] run %d mismatch, kept %s\nfirst: %s\nlast: %s\n", run, work.string().c_str(),
                   firstLines.c_str(), lastLines.c_str());
      keepWork = true;
    }
    // Every run is measured before the verdict, so one run's loss shows all three.
    if (receivedPackets <= 0 || receivedPackets != stop->videoUnitsWritten)
      countMismatches += "run " + std::to_string(run) + ": sent " + std::to_string(stop->videoUnitsWritten) +
                         ", received " + std::to_string(receivedPackets) + "; ";
  }
  EXPECT_EQ(countMismatches, "") << "sent and received counts differ";
  if (!keepWork) fs::remove_all(work, missing);
}

// #1707: RTMP and HLS take the same transport stream into FFmpeg (bounded video
// PES, the padding PES that ends the video at a stop). A local RTMP listener records an FLV;
// HLS PUTs to a local server (LocalHttpPutServer.h). Each must decode with no error and
// hold every picture the sender wrote (HLS: every picture of its finished segments).
TEST(StreamStop, RtmpAndHlsMuxTheBoundedTransportCleanly) {
  namespace fs = std::filesystem;
  const fs::path ffmpegDir = streamTestFfmpegDir();
  std::error_code missing;
  ASSERT_FALSE(ffmpegDir.empty()) << "no ffmpeg.exe + ffprobe.exe (COREVIDEO_FFMPEG_BIN_DIR, beside the core, PATH, "
                                     "C:\\ffmpeg\\bin): the RTMP/HLS mux proof cannot run";
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  const fs::path work = fs::temp_directory_path() /
                        ("corevideo-stream-mux-" + std::to_string(::GetCurrentProcessId()));
  fs::create_directories(work, missing);
  const auto plan = twoToneProgram(1280, 720);
  const std::vector<uint8_t> programPixels(1280u * 720u * 4u, 0x40);
  const std::vector<float> programAudio(800u * 2u, 0.0f);
  const auto count = [&](const std::string& input, const fs::path& log) {
    auto probe = startProcessLogged("\"" + (ffmpegDir / "ffprobe.exe").string() + "\" -v error -select_streams v:0 "
                                    "-show_entries packet=size -of csv=p=0 \"" + input + "\"", log);
    if (!probe.process) return -1LL;
    ::WaitForSingleObject(probe.process, 60000);
    ::CloseHandle(probe.process);
    long long pictures = 0;
    std::istringstream sizes(readText(log));
    std::string line;
    while (std::getline(sizes, line))
      if (std::atoll(line.c_str()) > 16) ++pictures;
    return pictures;
  };
  const auto decodeErrors = [&](const std::string& input, const fs::path& log) {
    auto decode = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -v error -i \"" +
                                     input + "\" -map 0:v:0 -f null -", log);
    if (!decode.process) return std::string("could not run the decoder");
    ::WaitForSingleObject(decode.process, 60000);
    ::CloseHandle(decode.process);
    return readText(log);
  };
  // Seconds from a stream's first to last packet (`v:0` / `a:0`), or -1.
  const auto streamSpan = [&](const std::string& input, const char* selector, const fs::path& log) {
    auto probe = startProcessLogged("\"" + (ffmpegDir / "ffprobe.exe").string() + "\" -v error -select_streams " +
                                    selector + " -show_entries packet=pts_time -of csv=p=0 \"" + input + "\"", log);
    if (!probe.process) return -1.0;
    ::WaitForSingleObject(probe.process, 60000);
    ::CloseHandle(probe.process);
    std::istringstream times(readText(log));
    std::string line;
    double first = -1, last = -1;
    while (std::getline(times, line)) {
      if (line.empty() || line[0] == 'N') continue;
      const double t = std::atof(line.c_str());
      if (first < 0) first = t;
      last = t;
    }
    return first < 0 ? -1.0 : last - first;
  };
  const auto stream = [&](corevideo::modules::IOutputSender& sender, const std::string& destination,
                          const corevideo::modules::OutputDestinationSettings& settings, int frames,
                          bool silent = false, bool programPcm = false) {
    // `programPcm`: Program PCM through submitAudio() (not the shared AAC).
    corevideo::modules::ProgramAacEncoder aac;
    const bool sharedAac = !silent && !programPcm && aac.start();
    if (sharedAac) sender.setSharedAacEnabled(true);
    int64_t firstFrameNumber = -1;
    double elapsedMs = 0;
    auto next = std::chrono::steady_clock::now();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) {
      const int64_t sourceFrame = start.time_since_epoch().count() + i;
      auto frame = compositor->render(plan, {grayFrame("left", sourceFrame, 48), grayFrame("right", sourceFrame, 200)});
      frame.programFullBgra.width = plan.width;
      frame.programFullBgra.height = plan.height;
      frame.programFullBgra.bgra = programPixels;
      if (firstFrameNumber < 0) firstFrameNumber = frame.frameNumber;
      (void)sender.sync({destination}, &frame, elapsedMs, {settings}, nullptr, silent ? 0 : 2, silent ? 0 : 48000);
      std::vector<corevideo::modules::ProgramAacPacket> packets;
      if (sharedAac && aac.encode(programAudio, 2, 48000, packets)) {
        for (auto& packet : packets) {
          packet.anchorFrameNumber = firstFrameNumber;
          packet.anchorSampleIndex = 0;
          packet.anchorOffset100ns = 0;
          sender.submitEncodedAudio(packet);
        }
      }
      if (programPcm) sender.submitAudio(programAudio, 2, 48000);
      elapsedMs += 1000.0 / 60.0;
      next += std::chrono::microseconds(16667);
      std::this_thread::sleep_until(next);
    }
    const auto session = sender.sync({}, nullptr, elapsedMs);
    if (sharedAac) aac.stop();
    return session.senders.empty() ? std::optional<corevideo::modules::OutputSender::LastStop>{}
                                   : session.senders.front().lastStop;
  };

  // Each with Program audio and silent (no Program audio: the sender's own
  // silence pipe, #1708 - FFmpeg must flush and exit by itself). RTMP also runs
  // with Program PCM arriving while COREVIDEO_RTMP_DISABLE_REAL_AUDIO=1 (#1715
  // review): the silent pipe must carry only silence, so the audio stays as long
  // as the video, not longer.
  for (const int leg : {0, 1, 2}) {  // RTMP: FFmpeg's RTMP listener records what arrives as FLV.
    const bool silent = leg == 1;
    const bool disabledRealAudio = leg == 2;
    const std::string tag = leg == 0 ? "rtmp" : leg == 1 ? "rtmp-silent" : "rtmp-audio-disabled";
    const int port = 19357 + leg;
    if (disabledRealAudio) ::SetEnvironmentVariableA("COREVIDEO_RTMP_DISABLE_REAL_AUDIO", "1");
    const fs::path flv = work / (tag + ".flv");
    auto sink = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -loglevel error -y "
                                   "-listen 1 -i rtmp://127.0.0.1:" + std::to_string(port) +
                                   "/live/stop -c copy -f flv \"" + flv.string() + "\"",
                                   work / (tag + "-sink.log"));
    ASSERT_NE(sink.process, nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    auto sender = corevideo::modules::createRtmpOutputSender();
    ASSERT_NE(sender, nullptr);
    corevideo::modules::OutputDestinationSettings settings;
    settings.id = "rtmp";
    settings.label = "RTMP";
    settings.protocol = "rtmp";
    settings.url = "rtmp://127.0.0.1:" + std::to_string(port) + "/live";
    settings.streamKey = "stop";
    settings.ffmpegBinDirectory = ffmpegDir.string();
    settings.videoCodec = "h264";
    settings.width = plan.width;
    settings.height = plan.height;
    settings.fps = 60;
    const auto stop = stream(*sender, "rtmp", settings, 300, silent, disabledRealAudio);
    if (disabledRealAudio) ::SetEnvironmentVariableA("COREVIDEO_RTMP_DISABLE_REAL_AUDIO", nullptr);
    sender.reset();
    const DWORD sinkExit = ::WaitForSingleObject(sink.process, 10000);
    if (sinkExit != WAIT_OBJECT_0) ::TerminateProcess(sink.process, 1);
    ::CloseHandle(sink.process);
    ASSERT_TRUE(stop.has_value()) << tag << ": the stop was not reported";
    EXPECT_FALSE(stop->ffmpegTerminated) << tag << ": FFmpeg was ended before it flushed";
    EXPECT_EQ(decodeErrors(flv.string(), work / (tag + "-decode.log")), "") << tag << ": a received picture does not decode";
    const auto pictures = count(flv.string(), work / (tag + "-sizes.txt"));
    std::fprintf(stderr, "[stream-mux] %s: sender wrote %lld, FLV holds %lld, ffmpeg %s, stop %lld ms\n", tag.c_str(),
                 static_cast<long long>(stop->videoUnitsWritten), pictures,
                 stop->ffmpegTerminated ? "ENDED" : "flushed", static_cast<long long>(stop->stopMs));
    EXPECT_EQ(pictures, stop->videoUnitsWritten) << tag << ": sent and received pictures differ";
    if (leg != 0) {
      const double video = streamSpan(flv.string(), "v:0", work / (tag + "-vtimes.txt"));
      const double audio = streamSpan(flv.string(), "a:0", work / (tag + "-atimes.txt"));
      std::fprintf(stderr, "[stream-mux] %s: video %.3f s, audio %.3f s\n", tag.c_str(), video, audio);
      EXPECT_GT(video, 3.0) << tag;
      EXPECT_LT(std::abs(audio - video), 0.25) << tag << ": the silent audio is not as long as the video";
    }
  }

  for (const bool silent : {false, true}) {  // HLS: the sender PUTs its playlist and segments to a local server.
    const std::string tag = silent ? "hls-silent" : "hls";
    const fs::path hlsDir = work / tag;
    corevideo::tests::LocalHttpPutServer server(hlsDir);
    ASSERT_GT(server.port(), 0) << "could not start the local HLS PUT server";
    const std::string hlsUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/live/playlist.m3u8";
    auto sender = corevideo::modules::createHlsOutputSender();
    ASSERT_NE(sender, nullptr);
    corevideo::modules::OutputDestinationSettings settings;
    settings.id = "hls";
    settings.label = "HLS";
    settings.protocol = "hls";
    settings.url = hlsUrl;
    settings.ffmpegBinDirectory = ffmpegDir.string();
    settings.videoCodec = "h264";
    settings.width = plan.width;
    settings.height = plan.height;
    settings.fps = 60;
    const auto stop = stream(*sender, "hls", settings, 600, silent);
    sender.reset();
    ASSERT_TRUE(stop.has_value()) << tag << ": the stop was not reported";
    EXPECT_FALSE(stop->ffmpegTerminated) << tag << ": FFmpeg was ended before it flushed";
    long long pictures = 0;
    std::string errors;
    int segments = 0;
    for (const auto& entry : fs::directory_iterator(hlsDir, missing)) {
      if (entry.path().extension() != ".ts") continue;
      ++segments;
      errors += decodeErrors(entry.path().string(), work / (tag + "-decode.log"));
      pictures += count(entry.path().string(), work / (tag + "-sizes.txt"));
    }
    std::fprintf(stderr, "[stream-mux] %s: sender wrote %lld, %d segments hold %lld, ffmpeg %s, stop %lld ms\n",
                 tag.c_str(), static_cast<long long>(stop->videoUnitsWritten), segments, pictures,
                 stop->ffmpegTerminated ? "ENDED" : "flushed", static_cast<long long>(stop->stopMs));
    EXPECT_GT(segments, 0) << tag << ": wrote no segment";
    EXPECT_EQ(errors, "") << tag << ": a segment does not decode";
    EXPECT_EQ(pictures, stop->videoUnitsWritten) << tag << ": sent and segmented pictures differ";
  }
  fs::remove_all(work, missing);
}

// #1329 on the real HLS sender: an https destination whose origin cannot pass
// WinHTTP's certificate check fails loudly with the certificate sentence, says
// its uploads were checked ("verified"), and nothing reaches the origin in the
// clear. The origin answers TLS with plain HTTP, so no certificate is accepted.
TEST(StreamStop, AnHttpsHlsOriginThatFailsTheCertificateCheckGetsNoUpload) {
  namespace fs = std::filesystem;
  const fs::path ffmpegDir = streamTestFfmpegDir();
  ASSERT_FALSE(ffmpegDir.empty()) << "no ffmpeg.exe + ffprobe.exe: the HLS relay proof cannot run";
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  WSADATA wsa{};
  ASSERT_EQ(::WSAStartup(MAKEWORD(2, 2), &wsa), 0);
  const SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int length = sizeof(address);
  ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  ASSERT_EQ(::listen(listener, 8), 0);
  ASSERT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length), 0);
  std::atomic<int> connections{0}, cleartext{0};
  std::thread originThread([&] {
    for (;;) {
      const SOCKET client = ::accept(listener, nullptr, nullptr);
      if (client == INVALID_SOCKET) return;
      ++connections;
      DWORD timeoutMs = 5000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
      char buffer[4096];
      const int got = ::recv(client, buffer, sizeof(buffer), 0);
      if (got > 0) {
        const std::string text(buffer, static_cast<size_t>(got));
        if (text.find("PUT ") != std::string::npos || text.find("#EXTM3U") != std::string::npos) ++cleartext;
      }
      const char* answer = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      ::send(client, answer, static_cast<int>(std::strlen(answer)), 0);
      ::closesocket(client);
    }
  });

  const auto plan = twoToneProgram(1280, 720);
  const std::vector<uint8_t> programPixels(1280u * 720u * 4u, 0x40);
  auto sender = corevideo::modules::createHlsOutputSender();
  ASSERT_NE(sender, nullptr);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "hls";
  settings.label = "HLS";
  settings.protocol = "hls";
  settings.url = "https://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/live/playlist.m3u8";
  settings.ffmpegBinDirectory = ffmpegDir.string();
  settings.videoCodec = "h264";
  settings.width = plan.width;
  settings.height = plan.height;
  settings.fps = 60;
  corevideo::modules::OutputSender record;
  bool sawVerified = false;
  double elapsedMs = 0;
  auto next = std::chrono::steady_clock::now();
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 60 * 20; ++i) {
    const int64_t sourceFrame = start.time_since_epoch().count() + i;
    auto frame = compositor->render(plan, {grayFrame("left", sourceFrame, 48), grayFrame("right", sourceFrame, 200)});
    frame.programFullBgra.width = plan.width;
    frame.programFullBgra.height = plan.height;
    frame.programFullBgra.bgra = programPixels;
    const auto session = sender->sync({"hls"}, &frame, elapsedMs, {settings}, nullptr, 0, 0);
    if (!session.senders.empty()) {
      record = session.senders.front();
      sawVerified = sawVerified || record.tlsVerification == "verified";
      if (record.lastResultCode == corevideo::modules::kHlsTlsVerificationFailedCode) break;
    }
    elapsedMs += 1000.0 / 60.0;
    next += std::chrono::microseconds(16667);
    std::this_thread::sleep_until(next);
  }
  (void)sender->sync({}, nullptr, elapsedMs);
  sender.reset();
  ::closesocket(listener);
  originThread.join();
  ::WSACleanup();
  EXPECT_EQ(record.lastResultCode, corevideo::modules::kHlsTlsVerificationFailedCode) << record.lastError;
  EXPECT_EQ(record.status, "failed");
  EXPECT_EQ(record.lastError.rfind("The HLS server's certificate could not be verified, so nothing was uploaded.", 0),
            0u) << record.lastError;
  EXPECT_EQ(record.lastError.find("company certificate authority"), std::string::npos) << record.lastError;
  EXPECT_TRUE(sawVerified) << "the sender never said its uploads are certificate-checked";
  EXPECT_GE(connections.load(), 1) << "nothing ever tried the origin";
  EXPECT_EQ(cleartext.load(), 0) << "a playlist or segment reached a refused origin";
}

// #1715 re-review: on the raw path (FFmpeg encodes), a silent stream's silence is
// counted per FFmpeg PROCESS. A mid-run bitrate change restarts FFmpeg without
// resetting the run's frame counter; the new process must be owed only its own
// video as silence, so its audio stays as long as its video.
TEST(StreamStop, ARawPathRestartOwesTheNewProcessOnlyItsOwnSilence) {
  namespace fs = std::filesystem;
  const fs::path ffmpegDir = streamTestFfmpegDir();
  ASSERT_FALSE(ffmpegDir.empty()) << "no ffmpeg.exe + ffprobe.exe: the raw restart proof cannot run";
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  const fs::path work = fs::temp_directory_path() /
                        ("corevideo-stream-rawrestart-" + std::to_string(::GetCurrentProcessId()));
  std::error_code missing;
  fs::remove_all(work, missing);
  const fs::path hlsDir = work / "hls";
  corevideo::tests::LocalHttpPutServer server(hlsDir);
  ASSERT_GT(server.port(), 0) << "could not start the local HLS PUT server";
  ASSERT_TRUE(::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", "0"));  // the raw path
  auto sender = corevideo::modules::createHlsOutputSender();
  ASSERT_NE(sender, nullptr);
  const auto plan = twoToneProgram(1280, 720);
  const std::vector<uint8_t> programPixels(1280u * 720u * 4u, 0x40);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "hls";
  settings.label = "HLS";
  settings.protocol = "hls";
  settings.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/live/playlist.m3u8";
  settings.ffmpegBinDirectory = ffmpegDir.string();
  settings.videoCodec = "h264";
  settings.width = plan.width;
  settings.height = plan.height;
  settings.fps = 60;
  settings.targetBitrateMbps = 6.0;
  double elapsedMs = 0;
  auto next = std::chrono::steady_clock::now();
  const auto start = std::chrono::steady_clock::now();
  std::string lastMux;
  int64_t framesBefore = 0;
  for (int i = 0; i < 720; ++i) {
    if (i == 360) {
      settings.targetBitrateMbps = 4.0;  // an in-run FFmpeg restart, not a reopen
      std::fprintf(stderr, "[stream-stop] raw restart at frame %d\n", i);
    }
    const int64_t sourceFrame = start.time_since_epoch().count() + i;
    auto frame = compositor->render(plan, {grayFrame("left", sourceFrame, 48), grayFrame("right", sourceFrame, 200)});
    frame.programFullBgra.width = plan.width;
    frame.programFullBgra.height = plan.height;
    frame.programFullBgra.bgra = programPixels;
    const auto session = sender->sync({"hls"}, &frame, elapsedMs, {settings});  // no Program audio
    if (!session.senders.empty()) {
      if (i == 359) framesBefore = session.senders.front().framesSent;
      if (session.senders.front().streamClock) lastMux = session.senders.front().streamClock->muxInput;
    }
    elapsedMs += 1000.0 / 60.0;
    next += std::chrono::microseconds(16667);
    std::this_thread::sleep_until(next);
  }
  const auto stopped = sender->sync({}, nullptr, elapsedMs);
  sender.reset();
  ::SetEnvironmentVariableA("COREVIDEO_GPU_ENCODE", nullptr);
  ASSERT_FALSE(stopped.senders.empty());
  ASSERT_TRUE(stopped.senders.front().lastStop.has_value()) << "the stop was not reported";
  EXPECT_FALSE(stopped.senders.front().lastStop->ffmpegTerminated) << "FFmpeg was ended before it flushed";
  EXPECT_GT(framesBefore, 300) << "the first process did not run long enough to prove the baseline";
  // The playlist the second process wrote lists only its own segments.
  const std::string playlist = (hlsDir / "playlist.m3u8").string();
  const auto span = [&](const char* selector, const char* name) {
    auto probe = startProcessLogged("\"" + (ffmpegDir / "ffprobe.exe").string() + "\" -v error -select_streams " +
                                    selector + " -show_entries packet=pts_time -of csv=p=0 \"" + playlist + "\"",
                                    work / name);
    if (!probe.process) return -1.0;
    ::WaitForSingleObject(probe.process, 60000);
    ::CloseHandle(probe.process);
    std::istringstream times(readText(work / name));
    std::string line;
    double first = -1, last = -1;
    while (std::getline(times, line)) {
      if (line.empty() || line[0] == 'N') continue;
      const double t = std::atof(line.c_str());
      if (first < 0) first = t;
      last = t;
    }
    return first < 0 ? -1.0 : last - first;
  };
  const double video = span("v:0", "v-times.txt");
  const double audio = span("a:0", "a-times.txt");
  std::fprintf(stderr, "[stream-stop] raw restart: first process wrote %lld frames; second process video %.3f s, "
               "audio %.3f s (mux %s)\n", static_cast<long long>(framesBefore), video, audio, lastMux.c_str());
  EXPECT_GT(video, 3.0) << "the second process wrote too little video to judge";
  EXPECT_LT(std::abs(audio - video), 0.25) << "the restarted process was owed silence for the earlier run";
  fs::remove_all(work, missing);
}

// #1707 (the drill agent's finding): the operator's Stream button (control API
// `transport.stream.set false`) removes srt from the destinations, and the stop
// reached the sender through the PRODUCTION output stack (composite, supervisor,
// async writer). That stack interrupted every deselected destination on every
// sync, so FFmpeg was ended before the Stop ran: `holdMs=0`, the SRT receiver's
// last frames lost. Drive that stack (createIsolatedOutputSender, as the core
// builds it) to a local SRT listener and stop it the way the control API does.
TEST(StreamStop, TheOperatorStopThroughTheOutputStackHoldsAndDeliversEveryPicture) {
  namespace fs = std::filesystem;
  const fs::path ffmpegDir = streamTestFfmpegDir();
  ASSERT_FALSE(ffmpegDir.empty()) << "no ffmpeg.exe + ffprobe.exe: the operator-stop proof cannot run";
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  const fs::path work = fs::temp_directory_path() /
                        ("corevideo-stream-operator-" + std::to_string(::GetCurrentProcessId()));
  std::error_code missing;
  fs::remove_all(work, missing);
  fs::create_directories(work, missing);
  const fs::path received = work / "received.ts";
  auto sink = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -loglevel error -y "
                                 "-f data -i \"srt://127.0.0.1:39195?mode=listener&latency=120000\" -map 0 -c copy "
                                 "-f data \"" + received.string() + "\"", work / "sink.log");
  ASSERT_NE(sink.process, nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  std::vector<std::unique_ptr<corevideo::modules::IOutputSender>> children;
  children.push_back(corevideo::modules::createFfmpegSrtOutputSender());
  ASSERT_NE(children.front(), nullptr);
  auto stack = corevideo::modules::createIsolatedOutputSender(std::move(children), {"srt"});
  const auto plan = twoToneProgram(1280, 720);
  const std::vector<uint8_t> programPixels(1280u * 720u * 4u, 0x40);
  const std::vector<float> programAudio(800u * 2u, 0.0f);
  corevideo::modules::OutputDestinationSettings settings;
  settings.id = "srt";
  settings.label = "SRT";
  settings.protocol = "srt";
  settings.host = "127.0.0.1";
  settings.port = 39195;
  settings.mode = "caller";
  settings.ffmpegBinDirectory = ffmpegDir.string();
  settings.videoCodec = "h265";
  settings.width = plan.width;
  settings.height = plan.height;
  settings.fps = 60;
  double elapsedMs = 0;
  auto next = std::chrono::steady_clock::now();
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 300; ++i) {
    const int64_t sourceFrame = start.time_since_epoch().count() + i;
    auto frame = compositor->render(plan, {grayFrame("left", sourceFrame, 48), grayFrame("right", sourceFrame, 200)});
    frame.programFullBgra.width = plan.width;
    frame.programFullBgra.height = plan.height;
    frame.programFullBgra.bgra = programPixels;
    (void)stack->sync({"srt"}, &frame, elapsedMs, {settings}, nullptr, 2, 48000);
    stack->submitAudio(programAudio, 2, 48000);  // the shared AAC path, as the core feeds it
    elapsedMs += 1000.0 / 60.0;
    next += std::chrono::microseconds(16667);
    std::this_thread::sleep_until(next);
  }
  // The control API's Stop: srt leaves the destinations; the core keeps ticking.
  std::optional<corevideo::modules::OutputSender::LastStop> stop;
  const auto stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (!stop && std::chrono::steady_clock::now() < stopDeadline) {
    (void)stack->sync({}, nullptr, elapsedMs);
    elapsedMs += 1000.0 / 60.0;
    for (const auto& sender : stack->session().senders)
      if (sender.destination == "srt" && sender.lastStop) stop = sender.lastStop;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  stack.reset();
  const DWORD sinkExit = ::WaitForSingleObject(sink.process, 10000);
  if (sinkExit != WAIT_OBJECT_0) ::TerminateProcess(sink.process, 1);
  ::CloseHandle(sink.process);
  ASSERT_TRUE(stop.has_value()) << "the operator's Stop was never reported";
  EXPECT_GT(stop->holdMs, 0) << "the operator's Stop did not hold the SRT connection (it was interrupted)";
  EXPECT_FALSE(stop->ffmpegTerminated) << "FFmpeg was ended before it flushed";
  EXPECT_FALSE(stop->drainTimedOut);
  // Every picture written, received, decodable.
  const fs::path decodeLog = work / "decode.log";
  auto decode = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -v error -i \"" +
                                   received.string() + "\" -map 0:v:0 -f null -", decodeLog);
  ASSERT_NE(decode.process, nullptr);
  ::WaitForSingleObject(decode.process, 60000);
  ::CloseHandle(decode.process);
  EXPECT_EQ(readText(decodeLog), "") << "a received picture does not decode";
  const fs::path sizesLog = work / "sizes.txt";
  auto count = startProcessLogged("\"" + (ffmpegDir / "ffprobe.exe").string() + "\" -v error -select_streams v:0 "
                                  "-show_entries packet=size -of csv=p=0 \"" + received.string() + "\"", sizesLog);
  ASSERT_NE(count.process, nullptr);
  ::WaitForSingleObject(count.process, 60000);
  ::CloseHandle(count.process);
  long long pictures = 0;
  {
    std::istringstream sizes(readText(sizesLog));
    std::string line;
    while (std::getline(sizes, line))
      if (std::atoll(line.c_str()) > 16) ++pictures;
  }
  std::fprintf(stderr, "[stream-stop] operator stop through the stack: wrote %lld, received %lld, holdMs=%lld "
               "stopMs=%lld\n", static_cast<long long>(stop->videoUnitsWritten), pictures,
               static_cast<long long>(stop->holdMs), static_cast<long long>(stop->stopMs));
  EXPECT_EQ(pictures, stop->videoUnitsWritten) << "the receiver does not hold every picture written";
  fs::remove_all(work, missing);
}

// #1711 review: only the operator's Stop holds the SRT connection. A supervisor
// restart (a failure or recovery stop) is hard: no hold, the 500 ms grace, so a
// wedged child and the listener's one caller slot are freed fast. And interrupt()
// ends a graceful stop's hold at once (shutdown is never held up by it).
TEST(StreamStop, OnlyTheOperatorsStopHoldsAndAnInterruptEndsTheHold) {
  namespace fs = std::filesystem;
  const fs::path ffmpegDir = streamTestFfmpegDir();
  ASSERT_FALSE(ffmpegDir.empty()) << "no ffmpeg.exe + ffprobe.exe: the stop-kind proof cannot run";
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  const fs::path work = fs::temp_directory_path() /
                        ("corevideo-stream-kind-" + std::to_string(::GetCurrentProcessId()));
  std::error_code missing;
  fs::create_directories(work, missing);
  const auto plan = twoToneProgram(1280, 720);
  const std::vector<uint8_t> programPixels(1280u * 720u * 4u, 0x40);
  const std::vector<float> programAudio(800u * 2u, 0.0f);
  const auto run = [&](int port, int latencyMs, int frames, corevideo::modules::IOutputSender& sender,
                       corevideo::modules::OutputDestinationSettings& settings, SinkProcess& sink) {
    sink = startProcessLogged("\"" + (ffmpegDir / "ffmpeg.exe").string() + "\" -hide_banner -loglevel error -y "
                              "-f data -i \"srt://127.0.0.1:" + std::to_string(port) + "?mode=listener&latency=" +
                              std::to_string(latencyMs * 1000) + "\" -map 0 -c copy -f data \"" +
                              (work / ("kind-" + std::to_string(port) + ".ts")).string() + "\"",
                              work / ("kind-" + std::to_string(port) + ".log"));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    settings.id = "srt";
    settings.label = "SRT";
    settings.protocol = "srt";
    settings.host = "127.0.0.1";
    settings.port = port;
    settings.mode = "caller";
    settings.latencyMs = latencyMs;
    settings.ffmpegBinDirectory = ffmpegDir.string();
    settings.videoCodec = "h265";
    settings.width = plan.width;
    settings.height = plan.height;
    settings.fps = 60;
    corevideo::modules::ProgramAacEncoder aac;
    const bool sharedAac = aac.start();
    if (sharedAac) sender.setSharedAacEnabled(true);
    int64_t firstFrameNumber = -1;
    double elapsedMs = 0;
    auto next = std::chrono::steady_clock::now();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) {
      const int64_t sourceFrame = start.time_since_epoch().count() + i;
      auto frame = compositor->render(plan, {grayFrame("left", sourceFrame, 48), grayFrame("right", sourceFrame, 200)});
      frame.programFullBgra.width = plan.width;
      frame.programFullBgra.height = plan.height;
      frame.programFullBgra.bgra = programPixels;
      if (firstFrameNumber < 0) firstFrameNumber = frame.frameNumber;
      (void)sender.sync({"srt"}, &frame, elapsedMs, {settings}, nullptr, 2, 48000);
      std::vector<corevideo::modules::ProgramAacPacket> packets;
      if (sharedAac && aac.encode(programAudio, 2, 48000, packets)) {
        for (auto& packet : packets) {
          packet.anchorFrameNumber = firstFrameNumber;
          packet.anchorSampleIndex = 0;
          packet.anchorOffset100ns = 0;
          sender.submitEncodedAudio(packet);
        }
      }
      elapsedMs += 1000.0 / 60.0;
      next += std::chrono::microseconds(16667);
      std::this_thread::sleep_until(next);
    }
    if (sharedAac) aac.stop();
    return elapsedMs;
  };
  const auto endSink = [](SinkProcess& sink) {
    if (!sink.process) return;
    if (::WaitForSingleObject(sink.process, 5000) != WAIT_OBJECT_0) ::TerminateProcess(sink.process, 1);
    ::CloseHandle(sink.process);
  };

  {  // A supervisor restart stops hard.
    auto sender = corevideo::modules::createFfmpegSrtOutputSender();
    ASSERT_NE(sender, nullptr);
    corevideo::modules::OutputDestinationSettings settings;
    SinkProcess sink;
    const double elapsedMs = run(39191, 120, 200, *sender, settings, sink);
    const auto session = sender->restartForSupervisor("srt", elapsedMs, "1711 review: a hard stop");
    ASSERT_FALSE(session.senders.empty());
    const auto stop = session.senders.front().lastStop;
    ASSERT_TRUE(stop.has_value()) << "the restart's stop was not reported";
    EXPECT_EQ(stop->holdMs, 0) << "a failure/recovery stop held the SRT connection";
    EXPECT_LT(stop->stopMs, 900) << "a failure/recovery stop waited past the 500 ms grace";
    std::fprintf(stderr, "[stream-stop] supervisor restart: holdMs=%lld stopMs=%lld\n",
                 static_cast<long long>(stop->holdMs), static_cast<long long>(stop->stopMs));
    (void)sender->sync({}, nullptr, elapsedMs + 1);
    sender.reset();
    endSink(sink);
  }
  {  // interrupt() during an operator Stop's hold (latency 1 s: a 1.15 s hold) ends it.
    auto sender = corevideo::modules::createFfmpegSrtOutputSender();
    ASSERT_NE(sender, nullptr);
    corevideo::modules::OutputDestinationSettings settings;
    SinkProcess sink;
    const double elapsedMs = run(39192, 1000, 200, *sender, settings, sink);
    std::optional<corevideo::modules::OutputSender::LastStop> stop;
    std::thread stopper([&] {
      const auto session = sender->sync({}, nullptr, elapsedMs);
      if (!session.senders.empty()) stop = session.senders.front().lastStop;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    sender->interrupt("srt");
    stopper.join();
    ASSERT_TRUE(stop.has_value()) << "the stop was not reported";
    EXPECT_LT(stop->stopMs, 1100) << "interrupt() did not end the hold (hold " << stop->holdMs << " ms)";
    std::fprintf(stderr, "[stream-stop] interrupted graceful stop: holdMs=%lld stopMs=%lld\n",
                 static_cast<long long>(stop->holdMs), static_cast<long long>(stop->stopMs));
    sender.reset();
    endSink(sink);
  }
  fs::remove_all(work, missing);
}

// A live canvas change while streaming: Program 1080p -> 4K, the stream stays 1080p,
// keeps running, and carries Program after the change.
TEST(MediaFoundationGpuVideoEncoder, AProgramStreamKeepsCarryingProgramThroughALiveCanvasChange) {
  runScaledProgramEncode("hevc", "hevc", 1920, 1080, 1920, 1080, 3840, 2160);
}
#endif
