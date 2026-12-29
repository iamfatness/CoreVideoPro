#include "core/MediaCore.h"
#include "modules/RecordingQueuePolicy.h"
#include "modules/Interfaces.h"
#include "modules/AsyncEncoderSink.h"
#include "modules/RecordingProgramContinuity.h"
#include "modules/RecordingQueuePolicy.h"
#include "rpc/JsonRpcServer.h"

#include "EncoderCapacityProbeTestSupport.h"

#include <gtest/gtest.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#endif

namespace {

std::size_t fileAsciiCount(const std::filesystem::path& path, const std::string& token) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return 0;
  }
  const std::string bytes((std::istreambuf_iterator<char>(input)),
                          std::istreambuf_iterator<char>());
  std::size_t count = 0;
  for (std::size_t offset = 0; (offset = bytes.find(token, offset)) != std::string::npos;
       offset += token.size()) {
    ++count;
  }
  return count;
}

bool fileContainsAscii(const std::filesystem::path& path, const std::string& token) {
  return fileAsciiCount(path, token) > 0;
}

}  // namespace

TEST(EncoderRecordingSession, StubSnapshotsStayCoherentDuringConcurrentAudioAndVideo) {
  auto encoder = corevideo::modules::createStubRecordingEncoderSink();
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "concurrent-stub";
  request.width = 1920;
  request.height = 1080;
  request.fps = 60;
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {});
  constexpr int count = 4000;
  std::atomic<bool> start{false};
  std::atomic<int> finished{0};
  std::thread video([&] {
    while (!start.load()) std::this_thread::yield();
    corevideo::modules::ProgramFrame frame;
    frame.width = request.width;
    frame.height = request.height;
    for (int i = 1; i <= count; ++i) {
      frame.frameNumber = i;
      encoder->submit(frame);
      if (i % 64 == 0) std::this_thread::yield();
    }
    ++finished;
  });
  std::thread audio([&] {
    while (!start.load()) std::this_thread::yield();
    const std::array<float, 960> pcm{};
    for (int i = 0; i < count; ++i) {
      encoder->submitAudio(pcm.data(), 480, 2, 48000);
      if (i % 64 == 0) std::this_thread::yield();
    }
    ++finished;
  });
  start.store(true);
  bool coherent = true;
  int snapshots = 0;
  do {
    const auto observed = encoder->session();
    coherent = coherent && observed.recordingLastFrameNumber == observed.recordingVideoFrameCount &&
        observed.recordingDurationMs == observed.recordingVideoFrameCount * 1000 / request.fps &&
        observed.recordingProgramBytesWritten == observed.recordingBytesWritten &&
        observed.recordingAudioSampleCount == observed.recordingAudioPacketCount * 480;
    ++snapshots;
  } while (finished.load() != 2);
  video.join();
  audio.join();
  const auto final = encoder->session();
  EXPECT_TRUE(coherent);
  EXPECT_GT(snapshots, 0);
  EXPECT_EQ(final.recordingVideoFrameCount, count);
  EXPECT_EQ(final.recordingAudioPacketCount, count);
  EXPECT_EQ(final.recordingAudioSampleCount, static_cast<int64_t>(count) * 480);
}

TEST(EncoderRecordingSession, StubTracksRequestedProfilePathAndFramesDeterministically) {
  auto encoder = corevideo::modules::createStubRecordingEncoderSink();
  ASSERT_NE(encoder, nullptr);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "show-42";
  request.targetFolder = "Recordings/CoreVideo Pro/tests";
  request.filenamePrefix = "line-cut";
  request.format = "mp4";
  request.quality = "medium";
  request.isoParticipantIds = {"host", "guest"};
  request.width = 1280;
  request.height = 720;
  request.fps = 25;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 224;
  request.targetBitrateMbps = 8;
  encoder->configureRecording(request);

  const auto started = encoder->start({"recording"}, {});
  EXPECT_TRUE(started.active);
  EXPECT_EQ(started.recordingSessionId, "show-42");
  EXPECT_EQ(started.recordingStatus, "recording");
  EXPECT_EQ(started.recordingArtifactPath, "Recordings/CoreVideo Pro/tests/line-cut-program-0.mp4");
  EXPECT_EQ(started.recordingTargetFolder, "Recordings/CoreVideo Pro/tests");
  EXPECT_EQ(started.recordingFilenamePrefix, "line-cut");
  EXPECT_EQ(started.recordingFormat, "mp4");
  EXPECT_EQ(started.recordingQuality, "medium");
  EXPECT_EQ(started.isoParticipantIds.size(), 2u);
  EXPECT_EQ(started.targetBitrateMbps, 8);
  EXPECT_EQ(started.recordingAudioBitrateKbps, 224);
  EXPECT_FALSE(started.hardwareAccelerated);

  encoder->submit({1280, 720, 3, 10, "plan-a", "software"});
  encoder->submit({1280, 720, 3, 11, "plan-a", "software"});

  const auto session = encoder->session();
  EXPECT_EQ(session.encodedFrameCount, 2);
  EXPECT_EQ(session.recordingVideoFrameCount, 2);
  EXPECT_EQ(session.recordingLastFrameNumber, 11);
  EXPECT_EQ(session.recordingDurationMs, 80);
  EXPECT_EQ(session.recordingWidth, 1280);
  EXPECT_EQ(session.recordingHeight, 720);
  EXPECT_EQ(session.recordingFps, 25);
  EXPECT_EQ(session.recordingContainerFormat, "mp4");
  EXPECT_EQ(session.recordingVideoCodec, "h264");
  EXPECT_EQ(session.recordingAudioCodec, "aac");
  EXPECT_EQ(session.recordingAudioBitrateKbps, 224);
  EXPECT_TRUE(session.recordingBytesWritten > 0);
  EXPECT_TRUE(session.recordingMetadataValid);
  EXPECT_TRUE(session.recordingWarning.empty());
  EXPECT_TRUE(session.recordingError.empty());
}

TEST(EncoderRecordingSession, StubMuxesRealProgramAudioPacketsAndSamples) {
  auto encoder = corevideo::modules::createStubRecordingEncoderSink();
  ASSERT_NE(encoder, nullptr);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "audio-show";
  request.targetFolder = "Recordings/CoreVideo Pro/tests";
  request.filenamePrefix = "with-audio";
  request.format = "mp4";
  request.width = 1920;
  request.height = 1080;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  // Two stereo audio packets (real interleaved PCM), 1024 sample-frames each.
  std::vector<float> pcm(1024 * 2, 0.25f);
  encoder->submitAudio(pcm.data(), 1024, 2, 48000);
  encoder->submitAudio(pcm.data(), 1024, 2, 48000);

  const auto session = encoder->session();
  EXPECT_EQ(session.recordingAudioPacketCount, 2);
  EXPECT_EQ(session.recordingAudioSampleCount, 2048);
  EXPECT_EQ(session.recordingAudioChannels, 2);
  EXPECT_EQ(session.recordingAudioSampleRate, 48000);
  EXPECT_TRUE(session.recordingBytesWritten > 0);
}

TEST(EncoderRecordingSession, StubIgnoresAudioWhenRecordingNotSelected) {
  auto encoder = corevideo::modules::createStubRecordingEncoderSink();
  ASSERT_NE(encoder, nullptr);

  corevideo::modules::RecordingSessionRequest request;
  request.audioCodec = "aac";
  encoder->configureRecording(request);
  // Only an output destination, no "recording" target.
  encoder->start({"rtmp"}, {});

  std::vector<float> pcm(960 * 2, 0.1f);
  encoder->submitAudio(pcm.data(), 960, 2, 48000);

  const auto session = encoder->session();
  EXPECT_EQ(session.recordingAudioPacketCount, 0);
  EXPECT_EQ(session.recordingAudioSampleCount, 0);
}

TEST(EncoderRecordingSession, StubStopRecordingFreezesRecordingAccumulation) {
  auto encoder = corevideo::modules::createStubRecordingEncoderSink();
  ASSERT_NE(encoder, nullptr);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "stop-show";
  request.targetFolder = "Recordings/CoreVideo Pro/tests";
  request.filenamePrefix = "stop-cut";
  request.format = "mp4";
  request.width = 1280;
  request.height = 720;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  encoder->configureRecording(request);
  encoder->start({"recording", "rtmp"}, {});

  std::vector<float> pcm(1024 * 2, 0.25f);
  encoder->submit({1280, 720, 3, 1, "plan-a", "software"});
  encoder->submitAudio(pcm.data(), 1024, 2, 48000);

  encoder->stopRecording();
  const auto stopped = encoder->session();
  EXPECT_EQ(stopped.recordingStatus, "stopped");
  // The encoder session survives a recording stop — streaming destinations
  // continue; only the recording container is finalized.
  EXPECT_TRUE(stopped.active);

  encoder->submit({1280, 720, 3, 2, "plan-a", "software"});
  encoder->submitAudio(pcm.data(), 1024, 2, 48000);

  const auto after = encoder->session();
  EXPECT_EQ(after.recordingVideoFrameCount, stopped.recordingVideoFrameCount);
  EXPECT_EQ(after.recordingAudioPacketCount, stopped.recordingAudioPacketCount);
  EXPECT_EQ(after.recordingBytesWritten, stopped.recordingBytesWritten);
  EXPECT_EQ(after.encodedFrameCount, stopped.encodedFrameCount + 1);
}

TEST(EncoderRecordingSession, IdleStopDoesNotInventRecordingFinalization) {
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  for (int i = 0; i < 3; ++i) {
    const auto state = mediaCore.applyCommand(corevideo::rpc::Json::Object{
        {"type", "stop-recording-session"},
        {"reason", "Recording disabled in production state."},
    });
    const auto* recording = state.get("recording");
    EXPECT_TRUE(recording == nullptr || recording->isNull());
  }
}

TEST(EncoderRecordingSession, AsyncIdleStopLeavesEncoderAvailableForNonRecordingOutput) {
  auto modules = corevideo::modules::createStubModules();
  auto encoder = std::make_unique<corevideo::modules::AsyncEncoderSink>(std::move(modules.encoder));
  auto* observed = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  for (int i = 0; i < 3; ++i) {
    const auto state = mediaCore.applyCommand(corevideo::rpc::Json::Object{
        {"type", "stop-recording-session"},
        {"reason", "Recording disabled in production state."},
    });
    const auto* recording = state.get("recording");
    EXPECT_TRUE(recording == nullptr || recording->isNull());
  }
  (void)mediaCore.applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"rtmp"}},
  });
  ASSERT_TRUE(observed->drainForTest(std::chrono::seconds(2)));
  const auto session = observed->session();
  EXPECT_EQ(session.destinations, std::vector<std::string>{"rtmp"});
  EXPECT_FALSE(session.lifecycle.has_value());
  const auto state = mediaCore.applyCommand(corevideo::rpc::Json::Object{
      {"type", "stop-recording-session"}, {"reason", "Recording disabled in production state."}});
  const auto* recording = state.get("recording");
  EXPECT_TRUE(recording == nullptr || recording->isNull());
  EXPECT_EQ(observed->session().destinations, session.destinations);
}

namespace {
// #1644: records every start() the core asks for and every frame it submits.
class StartRecordingEncoder final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest&) override {}
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                         const std::vector<std::string>&) override {
    starts.push_back(destinations);
    framesAtStart.push_back(frames);
    session_.destinations = destinations;
    return session_;
  }
  void submit(const corevideo::modules::ProgramFrame&) override { ++frames; }
  corevideo::modules::OutputSession session() const override { return session_; }
  std::vector<std::vector<std::string>> starts;
  std::vector<int> framesAtStart;
  int frames = 0;
 private:
  corevideo::modules::OutputSession session_;
};

bool startsRecording(const std::vector<std::string>& destinations) {
  return std::find(destinations.begin(), destinations.end(), "recording") != destinations.end();
}
}  // namespace

// #1644: an ARMED recording output with no session opens no writer. The writer it
// used to open got no Program audio, so its MP4 sink queued ~1.8 GB of raw
// 1080p60 video over 15 s and then failed preparation.
TEST(EncoderRecordingSession, ProgramOutputRecordingWithoutSessionOpensNoWriter) {
  auto modules = corevideo::modules::createStubModules();
  auto encoder = std::make_unique<StartRecordingEncoder>();
  auto* observed = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  for (int tick = 0; tick < 3; ++tick) {  // the shell re-asserts it every sync
    const auto state = mediaCore.applyCommand(corevideo::rpc::Json::Object{
        {"type", "start-program-output"}, {"destinations", corevideo::rpc::Json::Array{"recording"}}});
    EXPECT_FALSE(state.get("active")->asBool()) << "armed, nothing encoding";
    const auto* recording = state.get("recording");
    EXPECT_TRUE(recording == nullptr || recording->isNull());
  }
  EXPECT_TRUE(observed->starts.empty()) << "no writer without a recording session";
  // A stream alongside it still starts the encoder, without the recording writer.
  (void)mediaCore.applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-program-output"}, {"destinations", corevideo::rpc::Json::Array{"recording", "rtmp"}}});
  ASSERT_EQ(observed->starts.size(), 1u);
  EXPECT_EQ(observed->starts.back(), std::vector<std::string>{"rtmp"});

  // Armed: a session started later opens the recording writer (beside the stream).
  (void)mediaCore.applyCommand(corevideo::rpc::Json::Object{{"type", "start-recording-session"},
      {"sessionId", "armed-later"}, {"targetFolder", "Recordings/CoreVideo Pro/tests"}, {"filenamePrefix", "armed"}});
  ASSERT_EQ(observed->starts.size(), 2u);
  EXPECT_TRUE(startsRecording(observed->starts.back()));
  EXPECT_NE(std::find(observed->starts.back().begin(), observed->starts.back().end(), "rtmp"), observed->starts.back().end());
}

namespace {
bool listsOutput(const corevideo::rpc::Json& state, const std::string& destination) {
  const auto* outputs = state.get("outputs");
  if (!outputs) return false;
  for (const auto& item : outputs->asArray())
    if (item.asString() == destination) return true;
  return false;
}
}  // namespace

// #1647 review: an armed recording stays in `outputs`. The shell builds the
// recording health row from `outputs` and its status from `recording.status`,
// so a failed start-recording-session (#762: no encoder) must keep a FAILED row,
// never fall back to "live".
TEST(EncoderRecordingSession, ArmedRecordingStaysInOutputsSoAFailedSessionReportsFailed) {
  auto modules = corevideo::modules::createStubModules();
  modules.capabilityConstruction["program-recording"] = {"failed-to-construct", "factory-returned-null", "process"};
  auto encoder = std::make_unique<StartRecordingEncoder>();
  auto* observed = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  const auto state = mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "start-program-output"}, {"destinations", corevideo::rpc::Json::Array{"recording"}}},
      corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "no-encoder"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"}, {"filenamePrefix", "no-encoder"}}});
  EXPECT_TRUE(observed->starts.empty());
  EXPECT_TRUE(listsOutput(state, "recording"));
  const auto* recording = state.get("recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getString("status", ""), "failed");
  // The next sync re-asserts the armed output: the failure stays reported.
  const auto again = mediaCore.applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-program-output"}, {"destinations", corevideo::rpc::Json::Array{"recording"}}});
  EXPECT_TRUE(listsOutput(again, "recording"));
  EXPECT_EQ(again.get("recording")->getString("status", ""), "failed");
}

// #1647 review: an empty destination list is a Stop for the encoder's streams
// (validate-shared-stream-encode.mjs, validate-gpu-encode.mjs, control API), and
// removing the stream while recording stays armed stops the stream too.
TEST(EncoderRecordingSession, EmptyOrRecordingOnlyListStillStopsARunningStream) {
  auto modules = corevideo::modules::createStubModules();
  auto encoder = std::make_unique<StartRecordingEncoder>();
  auto* observed = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  const auto send = [&](corevideo::rpc::Json::Array destinations) {
    return mediaCore.applyCommand(corevideo::rpc::Json::Object{
        {"type", "start-program-output"}, {"destinations", std::move(destinations)}});
  };
  (void)send(corevideo::rpc::Json::Array{"rtmp"});
  ASSERT_EQ(observed->starts.size(), 1u);
  auto state = send(corevideo::rpc::Json::Array{});
  ASSERT_EQ(observed->starts.size(), 2u);
  EXPECT_TRUE(observed->starts.back().empty()) << "[] resets the encoder";
  EXPECT_FALSE(listsOutput(state, "rtmp"));

  // Recording armed, stream added, then the stream removed with recording armed.
  (void)send(corevideo::rpc::Json::Array{"recording"});
  EXPECT_EQ(observed->starts.size(), 2u) << "arming recording alone starts nothing";
  state = send(corevideo::rpc::Json::Array{"recording", "rtmp"});
  ASSERT_EQ(observed->starts.size(), 3u);
  EXPECT_EQ(observed->starts.back(), std::vector<std::string>{"rtmp"});
  EXPECT_TRUE(listsOutput(state, "recording"));
  EXPECT_TRUE(listsOutput(state, "rtmp"));
  state = send(corevideo::rpc::Json::Array{"recording"});
  ASSERT_EQ(observed->starts.size(), 4u) << "removing the stream stops it";
  EXPECT_TRUE(observed->starts.back().empty());
  EXPECT_TRUE(listsOutput(state, "recording"));
  EXPECT_FALSE(listsOutput(state, "rtmp"));
  // Re-asserted with nothing running: no further start.
  (void)send(corevideo::rpc::Json::Array{"recording"});
  EXPECT_EQ(observed->starts.size(), 4u);
}

// #1644: the shell's batch (start-program-output + set-recording-targets +
// start-recording-session) opens exactly ONE writer, before any frame, so the
// take records from its first frame. It used to open and close a second one.
TEST(EncoderRecordingSession, ShellRecordBatchOpensOneWriterBeforeTheFirstFrame) {
  auto modules = corevideo::modules::createStubModules();
  auto encoder = std::make_unique<StartRecordingEncoder>();
  auto* observed = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  const auto profile = corevideo::rpc::Json::Object{{"width", 640}, {"height", 360}, {"fps", 30}, {"codec", "h264"}};
  const auto state = mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "start-program-output"},
          {"destinations", corevideo::rpc::Json::Array{"recording"}}, {"recordingOutputProfile", profile}},
      corevideo::rpc::Json::Object{{"type", "set-recording-targets"}, {"targetFolder", "Recordings/CoreVideo Pro/tests"},
          {"filenamePrefix", "one-writer"}, {"format", "mp4"}, {"renderProfile", profile}},
      corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "one-writer-program"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"}, {"filenamePrefix", "one-writer"}, {"format", "mp4"},
          {"renderProfile", profile}}});
  ASSERT_EQ(observed->starts.size(), 1u);
  EXPECT_TRUE(startsRecording(observed->starts.front()));
  // The session's start precedes the frames it records (the real sink drops
  // submits before any Start; this fake counts them, so compare against Start).
  EXPECT_GT(observed->frames, observed->framesAtStart.front()) << "the session records Program";
  EXPECT_EQ(state.get("recording")->getString("status", ""), "recording");
  // Re-asserted on the next sync: still the one writer.
  (void)mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "start-program-output"}, {"destinations", corevideo::rpc::Json::Array{"recording"}}},
      corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "one-writer-program"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"}, {"filenamePrefix", "one-writer"}, {"format", "mp4"}}});
  EXPECT_EQ(observed->starts.size(), 1u);
}

TEST(EncoderRecordingSession, MediaCoreStopRecordingSessionFinalizesEncoderRecording) {
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "set-recording-targets"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"},
          {"filenamePrefix", "finalize-cut"},
          {"format", "mp4"},
          {"quality", "medium"},
      },
      corevideo::rpc::Json::Object{
          {"type", "start-recording-session"},
          {"sessionId", "session-finalize"},
          {"startedAtMs", 100},
      },
  });

  const auto stoppedState = mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "stop-recording-session"},
          {"reason", "Operator stopped recording."},
      },
  });

  const auto* encoderSession = stoppedState.get("encoderSession");
  ASSERT_NE(encoderSession, nullptr);
  ASSERT_NE(stoppedState.get("recording"), nullptr);
  EXPECT_EQ(stoppedState.get("recording")->getString("status"), "stopped");
  EXPECT_EQ(stoppedState.get("recording")->getString("writerStatus"), "stopped");
  const double frozenFrameCount = encoderSession->get("recordingFrameCount")->asNumber();

  // Further ticks keep encoding (streaming may continue) but must NOT
  // accumulate into the finalized recording.
  const auto laterState = mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{{"type", "recommend-auto-production"}},
  });
  const auto* laterSession = laterState.get("encoderSession");
  ASSERT_NE(laterSession, nullptr);
  EXPECT_EQ(laterSession->get("recordingFrameCount")->asNumber(), frozenFrameCount);
}

TEST(EncoderRecordingSession, MediaCorePropagatesRecordingTargetsIntoEncoderSession) {
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  const auto state = mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "set-recording-targets"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"},
          {"filenamePrefix", "director-cut"},
          {"format", "mp4"},
          {"quality", "medium"},
          {"isoParticipantIds", corevideo::rpc::Json::Array{"host"}},
      },
      corevideo::rpc::Json::Object{
          {"type", "start-recording-session"},
          {"sessionId", "session-b4"},
          {"startedAtMs", 100},
      },
  });

  const auto* encoderSession = state.get("encoderSession");
  ASSERT_NE(encoderSession, nullptr);
  EXPECT_EQ(encoderSession->getString("status"), "encoding");
  EXPECT_EQ(encoderSession->getString("recordingArtifactPath"), "Recordings/CoreVideo Pro/tests/director-cut-program-0.mp4");
  EXPECT_GE(encoderSession->get("recordingFrameCount")->asNumber(), 1);
  EXPECT_TRUE(encoderSession->get("recordingMetadataValid")->asBool());

  const auto health = mediaCore.health();
  EXPECT_EQ(health.getString("recordingArtifactPath"), "Recordings/CoreVideo Pro/tests/director-cut-program-0.mp4");
  EXPECT_GE(health.get("recordingFrameCount")->asNumber(), 1);
  EXPECT_TRUE(health.get("recordingMetadataValid")->asBool());

  const auto* recording = state.get("recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getString("sessionId"), "session-b4");
  EXPECT_EQ(recording->getString("artifactPath"), "Recordings/CoreVideo Pro/tests/director-cut-program-0.mp4");
  EXPECT_EQ(recording->get("proof")->getString("containerFormat"), "mp4");
  EXPECT_EQ(recording->get("proof")->getString("videoCodec"), "h264");
  EXPECT_EQ(recording->get("proof")->getString("audioCodec"), "aac");
}

TEST(EncoderRecordingSession, MediaCorePropagatesRecordingRenderProfileFromRecordingTargets) {
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  const auto state = mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "set-recording-targets"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"},
          {"filenamePrefix", "profile-cut"},
          {"format", "mkv"},
          {"quality", "archive"},
          {"targetBitrateMbps", 24.0},
          {"audioBitrateKbps", 256},
          {"renderProfile",
           corevideo::rpc::Json::Object{
               {"profileId", "recording-720p30-h265"},
               {"resolution", "1280x720"},
               {"width", 1280},
               {"height", 720},
               {"fps", 30},
               {"targetBitrateMbps", 24.0},
               {"codec", "h265"},
           }},
      },
      corevideo::rpc::Json::Object{
          {"type", "start-recording-session"},
          {"sessionId", "session-profile"},
          {"startedAtMs", 100},
      },
  });

  const auto* encoderSession = state.get("encoderSession");
  ASSERT_NE(encoderSession, nullptr);
  const auto* encoderTargetBitrate = encoderSession->get("targetBitrateMbps");
  ASSERT_NE(encoderTargetBitrate, nullptr);
  EXPECT_EQ(encoderTargetBitrate->asNumber(), 24.0);
  EXPECT_EQ(encoderSession->getString("recordingFormat"), "mkv");
  EXPECT_EQ(encoderSession->getString("recordingVideoCodec"), "h265");
  EXPECT_EQ(encoderSession->getString("recordingAudioCodec"), "aac");
  EXPECT_EQ(encoderSession->get("recordingAudioBitrateKbps")->asNumber(), 256);

  const auto* recording = state.get("recording");
  ASSERT_NE(recording, nullptr);
  const auto* proof = recording->get("proof");
  ASSERT_NE(proof, nullptr);
  EXPECT_EQ(proof->getString("containerFormat"), "mkv");
  EXPECT_EQ(proof->get("width")->asNumber(), 1280);
  EXPECT_EQ(proof->get("height")->asNumber(), 720);
  EXPECT_EQ(proof->get("frameRate")->asNumber(), 30);
  const auto* proofTargetBitrate = proof->get("targetBitrateMbps");
  ASSERT_NE(proofTargetBitrate, nullptr);
  EXPECT_EQ(proofTargetBitrate->asNumber(), 24.0);
  EXPECT_EQ(proof->get("audioBitrateKbps")->asNumber(), 256);
}

// --- RecordingPtsClock (audio overhaul spec 4.3 / R4) ---------------------------

#include "modules/RecordingPtsClock.h"

namespace {
constexpr std::int64_t kMs = 10'000;  // 100ns ticks per millisecond
}

TEST(RecordingPtsClock, VideoPtsTracksWallClockAndDedupsRepeatedFrames) {
  corevideo::modules::RecordingPtsClock clock;

  // The audio worker submits the LATEST program frame every 20ms tick; the
  // render produces new frames at ~60fps, so frame numbers repeat.
  const auto first = clock.videoPts(0, 100);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(*first, 0);

  EXPECT_FALSE(clock.videoPts(20 * kMs, 100).has_value());  // duplicate frame

  const auto second = clock.videoPts(40 * kMs, 102);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(*second, 40 * kMs);  // wall time, NOT frame-count * 1/fps
  EXPECT_EQ(clock.lastVideoPts100ns(), 40 * kMs);
}

TEST(RecordingPtsClock, AudioAnchorsToSharedEpochAndCountsSamples) {
  corevideo::modules::RecordingPtsClock clock;

  // Video starts the epoch at t=0; the first audio buffer lands 100ms later
  // and must carry that offset instead of pretending both tracks start at 0.
  ASSERT_TRUE(clock.videoPts(0, 1).has_value());
  const auto audioFirst = clock.audioPts(100 * kMs, 960, 48000);
  EXPECT_EQ(audioFirst, 100 * kMs);

  // Thereafter the track is sample-counted (gapless), regardless of when the
  // submit call arrives: 960 samples at 48kHz = exactly 20ms after the base.
  const auto audioSecond = clock.audioPts(137 * kMs, 960, 48000);
  EXPECT_EQ(audioSecond, 100 * kMs + 20 * kMs);
}

TEST(RecordingPtsClock, TenSimulatedSecondsStayAligned) {
  corevideo::modules::RecordingPtsClock clock;

  // Simulate the real cadences: the audio worker ticks every 20ms, submitting
  // the latest 60fps program frame (duplicates included) and 20ms of audio.
  // Under the OLD per-track counters this scenario drifted ~1.7s apart in 10s
  // (video: ~50 muxed frames/s tagged 1/60s = 0.83x real time).
  std::int64_t lastVideo = 0;
  std::int64_t lastAudio = 0;
  for (int tick = 0; tick < 500; ++tick) {          // 10s of 20ms ticks
    const std::int64_t now = tick * 20 * kMs;
    const std::int64_t frameNumber = (now * 60) / (1000 * kMs);  // 60fps render
    if (const auto pts = clock.videoPts(now, frameNumber)) {
      lastVideo = *pts;
    }
    lastAudio = clock.audioPts(now, 960, 48000);
  }
  // Both timelines must end within one tick of each other (shared clock).
  const std::int64_t divergence = lastVideo > lastAudio ? lastVideo - lastAudio : lastAudio - lastVideo;
  EXPECT_TRUE(divergence <= 20 * kMs) << "A/V PTS divergence " << divergence / kMs << "ms";
  // And the video timeline must track real time, not muxed-frame count.
  EXPECT_TRUE(lastVideo >= 9'900 * kMs) << "video timeline ended at " << lastVideo / kMs << "ms";
}

// --- ISO-1: per-(sourceId,frameId) video dedup on the SHARED epoch ----------

TEST(RecordingPtsClock, IsoVideoDedupsPerSourceOnSharedEpoch) {
  corevideo::modules::RecordingPtsClock clock;

  // Program frame at t=0 anchors the shared epoch.
  ASSERT_TRUE(clock.videoPts(0, 1).has_value());

  // Two ISO sources advance on their OWN frameIds. Both share the epoch, so a
  // clap on program lands at the same timeline position on every ISO.
  const auto a0 = clock.videoPtsForSource(10 * kMs, "zoom:A", 100);
  ASSERT_TRUE(a0.has_value());
  EXPECT_EQ(*a0, 10 * kMs);  // wall time on the shared epoch, not 0

  // Source B is INDEPENDENT of A — its dedup + monotonic pts are per-source, so
  // its first frame carries the shared-epoch wall time with no cross-source bump.
  const auto b0 = clock.videoPtsForSource(10 * kMs, "zoom:B", 500);
  ASSERT_TRUE(b0.has_value());
  EXPECT_EQ(*b0, 10 * kMs);

  // Re-submitting the SAME (source, frameId) each tick muxes once per source.
  EXPECT_FALSE(clock.videoPtsForSource(30 * kMs, "zoom:A", 100).has_value());
  EXPECT_FALSE(clock.videoPtsForSource(30 * kMs, "zoom:B", 500).has_value());

  // A fresh frameId for A advances A only; B's dedup is independent.
  const auto a1 = clock.videoPtsForSource(50 * kMs, "zoom:A", 101);
  ASSERT_TRUE(a1.has_value());
  EXPECT_EQ(*a1, 50 * kMs);
  EXPECT_FALSE(clock.videoPtsForSource(50 * kMs, "zoom:B", 500).has_value());
}

TEST(RecordingPtsClock, IsoVideoStaysStrictlyMonotonicPerSource) {
  corevideo::modules::RecordingPtsClock clock;
  // Two frames of the same source in the SAME 100ns instant must not collide.
  const auto first = clock.videoPtsForSource(5 * kMs, "zoom:A", 1);
  const auto second = clock.videoPtsForSource(5 * kMs, "zoom:A", 2);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_GT(*second, *first);
}

// ISO-3: per-(sourceId,frameId) dedup is scheme-agnostic — a capture source
// (`capture:<id>`, its own advancing frameId) dedups independently of a Zoom
// source, both on the ONE shared program epoch. This is the capture leg of the
// same per-source clock ISO-1 proved for Zoom (the fake engine is Zoom-only, so
// this pure test is the capture-frameId coverage; §10 harness-gap note).
TEST(RecordingPtsClock, IsoVideoDedupsCaptureSourceIndependentlyOfZoom) {
  corevideo::modules::RecordingPtsClock clock;
  ASSERT_TRUE(clock.videoPts(0, 1).has_value());  // program anchors the epoch

  const auto cam0 = clock.videoPtsForSource(10 * kMs, "capture:cam0", 7);
  const auto zoomA = clock.videoPtsForSource(10 * kMs, "zoom:A", 7);  // same frameId, other src
  ASSERT_TRUE(cam0.has_value());
  ASSERT_TRUE(zoomA.has_value());
  EXPECT_EQ(*cam0, 10 * kMs);   // shared-epoch wall time
  EXPECT_EQ(*zoomA, 10 * kMs);  // no cross-source collision despite equal frameId

  // The capture reader holds its last frame on a stall (CaptureReaderStallPolicy):
  // the same frameId re-submitted every tick muxes exactly once — no churn.
  EXPECT_FALSE(clock.videoPtsForSource(30 * kMs, "capture:cam0", 7).has_value());
  EXPECT_FALSE(clock.videoPtsForSource(50 * kMs, "capture:cam0", 7).has_value());
  // A fresh capture frameId advances capture only.
  const auto cam1 = clock.videoPtsForSource(70 * kMs, "capture:cam0", 8);
  ASSERT_TRUE(cam1.has_value());
  EXPECT_EQ(*cam1, 70 * kMs);
}

// --- ISO-2: per-source raw-stem audio silence-fill on the SHARED epoch -------
//
// THE key correctness test (spec §10): a Zoom guest's isolate_audio is gated —
// it stops between talk bursts — so a stem must silence-fill the gap and land
// the NEXT real buffer at the correct, program-aligned sample position, never
// drifting earlier. Drives isoAudioAdvance the way the audio worker does: one
// call per ~20ms tick per source, empty (frameCount==0) when the source is
// silent, real (960 frames) when it talks.
TEST(RecordingPtsClock, IsoAudioSilenceFillKeepsGappedStemAligned) {
  corevideo::modules::RecordingPtsClock clock;
  constexpr int kRate = 48000;
  constexpr int kTickFrames = 960;  // 20ms at 48kHz

  // Program frame at t=0 anchors the shared epoch (the stem is aligned to THIS).
  ASSERT_TRUE(clock.videoPts(0, 1).has_value());

  const std::string src = "zoom:A";

  // Ticks 0..4: the guest talks — five contiguous 960-frame buffers from t=0.
  for (int tick = 0; tick < 5; ++tick) {
    const std::int64_t now = tick * 20 * kMs;
    const auto adv = clock.isoAudioAdvance(now, src, kTickFrames, kRate);
    EXPECT_EQ(adv.silenceFrames, 0) << "tick " << tick << " should need no silence";
    EXPECT_EQ(adv.realPts100ns, static_cast<std::int64_t>(tick) * 20 * kMs);
  }
  // 5 contiguous ticks written == 5 * 960 frames.
  EXPECT_EQ(clock.isoAudioSamples(src), 5 * kTickFrames);

  // Ticks 5..9: the guest goes SILENT — the worker still submits every tick with
  // an EMPTY buffer, so the stem's timeline advances by silence alone. The gap is
  // filled by real silence (the exact per-tick split straddles a tick boundary —
  // tick 4's real buffer already reached the 100ms mark — so assert the TOTAL).
  std::int64_t totalSilence = 0;
  for (int tick = 5; tick < 10; ++tick) {
    const std::int64_t now = tick * 20 * kMs;
    const auto adv = clock.isoAudioAdvance(now, src, 0, kRate);
    totalSilence += adv.silenceFrames;
  }
  EXPECT_EQ(totalSilence, 4 * kTickFrames) << "5 silent ticks fill the 80ms gap after t=100ms";

  // Tick 10: the guest RESUMES. The real buffer must land at the position that
  // matches wall time on the shared epoch (10 ticks == 200ms == 9600 frames),
  // NOT back-to-back after tick 4 (that would be a 100ms drift EARLIER of
  // program). Silence-fill covered ticks 5..9 exactly.
  const std::int64_t resumeNow = 10 * 20 * kMs;
  const auto resume = clock.isoAudioAdvance(resumeNow, src, kTickFrames, kRate);
  EXPECT_EQ(resume.realPts100ns, 200 * kMs) << "resumed buffer must land at 200ms, not drift";
  EXPECT_EQ(clock.isoAudioSamples(src), 10 * kTickFrames + kTickFrames);

  // Two sources are INDEPENDENT (own accumulators) but share the one epoch, so a
  // clap at the same wall time lands at the same position on both stems.
  const auto a = clock.isoAudioAdvance(300 * kMs, "zoom:X", kTickFrames, kRate);
  const auto b = clock.isoAudioAdvance(300 * kMs, "zoom:Y", kTickFrames, kRate);
  EXPECT_EQ(a.realPts100ns, b.realPts100ns);
  EXPECT_EQ(a.realPts100ns, 300 * kMs);
}

// A stem that FIRST delivers audio well after the epoch (a guest silent for the
// show's opening) silence-fills from the epoch so its track still starts at t=0,
// staying aligned to program — the leading silence is chunked by the writer.
TEST(RecordingPtsClock, IsoAudioLateStartSilenceFillsFromEpoch) {
  corevideo::modules::RecordingPtsClock clock;
  ASSERT_TRUE(clock.videoPts(0, 1).has_value());  // epoch at t=0
  // First audio for this source arrives at t=5s.
  const auto adv = clock.isoAudioAdvance(5000 * kMs, "zoom:Late", 960, 48000);
  EXPECT_EQ(adv.silencePts100ns, 0) << "leading silence must start at the epoch (t=0)";
  EXPECT_EQ(adv.silenceFrames, 5 * 48000) << "5s of leading silence at 48kHz";
  EXPECT_EQ(adv.realPts100ns, 5000 * kMs) << "real audio lands at its wall position";
}

// ---------------------------------------------------------------------------
// Regression: the 2026-07-13 alpha-blocking zero-audio-recording bug.
//
// The live command flow then called encoder->start() TWICE for one recording:
// start-program-output armed the encoder (generation 1 writers), then
// start-recording-session restarted it (generation 2 writers). Since #1644 the
// first writer never opens, but a restarted session (a new session id) still
// reopens the same adapter, so the restart must keep its audio. Mp4Writer was
// reused across generations WITHOUT resetting audioConfigured_/stream indices,
// so ensureAudioStream skipped AddStream on the generation-2 sink writer and
// every audio WriteSample failed with MF_E_INVALIDSTREAMNUMBER (0xC00D36B3) —
// a video-only MP4 while the master bus carried live program audio.
// ---------------------------------------------------------------------------
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER

TEST(EncoderRecordingSession, MediaFoundationRestartedSessionStillMuxesAudio) {
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    // Media Foundation unavailable (MFStartup failed) — nothing to test here.
    // (This vendored gtest predates GTEST_SKIP.)
    return;
  }

  namespace fs = std::filesystem;
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-mf-audio-regression-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-audio-regression";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "restart";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  encoder->configureRecording(request);

  // Generation 1 (start-program-output), then generation 2
  // (start-recording-session) — the restart that used to lose the AAC stream.
  encoder->start({"recording"}, {});
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.frameNumber = 1;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  encoder->submit(frame);

  std::vector<float> pcm(static_cast<size_t>(960) * 2, 0.25f);  // 20ms stereo @48k
  encoder->submitAudio(pcm.data(), 960, 2, 48000);
  encoder->submitAudio(pcm.data(), 960, 2, 48000);

  const auto session = encoder->session();
  EXPECT_GT(session.recordingAudioPacketCount, 0)
      << "generation-2 writer muxed no audio; warning: " << session.recordingWarning;
  EXPECT_EQ(session.recordingAudioSampleCount, 1920);  // per-generation counters reset
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;

  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, cleanupError);
}

// Program recording must mux the FULL-RESOLUTION program readback, never the
// 320x180 `preview` thumbnail. Writing the thumbnail into a writer opened at
// program dimensions put the entire show into a small corner of a black frame —
// shipped that way for months (a 2026-07-13 recording: 8995 frames, flat luma 4)
// because no validator ever looked at the pixels, only at stream presence.
// Pinned two ways: a full-res-only frame MUST mux (the old code early-returned
// on the empty preview and wrote nothing), and once full-res has been seen a
// later preview-only tick must NOT be written at the wrong geometry.
// #1649: a Program-only take starts at the Record REQUEST, not at writer
// readiness. AsyncEncoderSink holds the frames produced during the synchronous
// open; the writer must mux them rather than discard everything scheduled
// before it became ready (which clipped 66-727 ms off every take's head).
TEST(EncoderRecordingSession, MediaFoundationProgramTakeStartsAtTheRecordRequest) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  // Both writer paths: the synchronous one, and the independent file workers
  // AsyncEncoderSink enables in production (which re-anchor the epoch).
  for (const bool independent : {false, true}) {
    auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
    ASSERT_TRUE(encoder) << "Media Foundation encoder missing in a Media Foundation build";
    if (independent) encoder->enableIndependentIsoWriters();
    namespace fs = std::filesystem;
    std::error_code cleanupError;
    const auto targetDir = fs::temp_directory_path() /
        ("corevideo-record-request-head-" + std::to_string(GetCurrentProcessId()) + (independent ? "-i" : "-s"));
    fs::remove_all(targetDir, cleanupError);
    const int64_t requested = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
    corevideo::modules::RecordingSessionRequest request;
    request.sessionId = "mf-record-request-head";
    request.targetFolder = targetDir.string();
    request.filenamePrefix = "head";
    request.format = "mp4";
    request.quality = "high";
    request.width = 1920;
    request.height = 1080;
    request.fps = 60;
    request.videoCodec = "h264";
    request.audioCodec = "aac";
    request.targetBitrateMbps = 8;
    request.programNv12 = true;
    request.captureEpoch100ns = requested;
    encoder->configureRecording(request);
    encoder->start({"recording"}, {});
    ASSERT_TRUE(encoder->session().recordingError.empty()) << encoder->session().recordingError;

    auto nv12 = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(1920) * 1080 * 3 / 2, 0x50);
    constexpr int kFrames = 30;
    constexpr int64_t kPeriod = 166667;  // 60 fps
    for (int i = 0; i < kFrames; ++i) {
      corevideo::modules::ProgramFrame frame;
      frame.width = 1920; frame.height = 1080; frame.frameNumber = i + 1;
      frame.timelineTimestamp100ns = requested + i * kPeriod;  // produced from the request on
      frame.programNv12Width = 1920; frame.programNv12Height = 1080; frame.programNv12Shared = nv12;
      encoder->submit(frame);
      std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.f);
      encoder->submitAudioAt(stereo.data(), 960, 2, 48000, requested + i * kPeriod);
    }
    encoder->stopRecording();  // drains the independent worker
    const auto session = encoder->session();
    EXPECT_TRUE(session.recordingError.empty()) << session.recordingError;
    EXPECT_EQ(session.recordingMuxEpoch100ns, requested)
        << (independent ? "independent" : "synchronous") << ": the take starts at the first frame after the request";
    EXPECT_GT(session.recordingWriterReadyAt100ns, requested) << "the open took time; its frames were kept";
    EXPECT_EQ(session.recordingMuxVideoFrameCount, kFrames) << (independent ? "independent" : "synchronous");
    encoder.reset();
    fs::remove_all(targetDir, cleanupError);
  }
}

// Review of #1657: audio produced during a long writer open (1 s here) arrives
// before the first Program frame. The pre-epoch buffer held only 32 packets
// (640 ms), so the rest was dropped and the audio started late. It is now bounded
// by time like the video hold: all of it is kept and trimmed to the epoch, so the
// audio starts exactly at the take's first frame.
TEST(EncoderRecordingSession, MediaFoundationAudioFromALongOpenStartsAtTheTakesFirstFrame) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_TRUE(encoder) << "Media Foundation encoder missing in a Media Foundation build";
  namespace fs = std::filesystem;
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-long-open-audio-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);
  const int64_t requested = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-long-open-audio";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "audio";
  request.format = "mp4";
  request.quality = "high";
  request.width = 1920; request.height = 1080; request.fps = 60;
  request.videoCodec = "h264"; request.audioCodec = "aac";
  request.targetBitrateMbps = 8;
  request.programNv12 = true;
  request.captureEpoch100ns = requested;
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  ASSERT_TRUE(encoder->session().recordingError.empty()) << encoder->session().recordingError;

  // One second of audio reaches the writer BEFORE any Program frame (the open took 1 s).
  std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.1f);
  for (int packet = 0; packet < 50; ++packet)
    encoder->submitAudioAt(stereo.data(), 960, 2, 48000, requested + packet * 200000LL);
  auto nv12 = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(1920) * 1080 * 3 / 2, 0x50);
  for (int i = 0; i < 60; ++i) {
    corevideo::modules::ProgramFrame frame;
    frame.width = 1920; frame.height = 1080; frame.frameNumber = i + 1;
    frame.timelineTimestamp100ns = requested + i * 166667LL;
    frame.programNv12Width = 1920; frame.programNv12Height = 1080; frame.programNv12Shared = nv12;
    encoder->submit(frame);
  }
  const auto session = encoder->session();
  EXPECT_EQ(session.recordingMuxEpoch100ns, requested);
  EXPECT_EQ(session.recordingStartupDroppedAudioPackets, 0) << session.recordingWarning;
  EXPECT_EQ(session.recordingAudioPrerollSampleCount, 0) << "nothing before the epoch: audio starts at frame 1";
  EXPECT_EQ(session.recordingAudioSampleCount, 50 * 960) << "the whole second of audio from the request";
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, cleanupError);
}

// Review of #1657 (round 2): an open longer than the pre-epoch audio cap (2.1 s at
// 60 fps). The video hold sheds its oldest frames, so the epoch lands late (1 s
// after the request here); the audio buffer must keep the NEWEST window, so the
// audio at and after the epoch is all there. Dropping the newest lost exactly it.
TEST(EncoderRecordingSession, MediaFoundationAnOpenLongerThanTheAudioCapKeepsTheAudioAfterTheEpoch) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_TRUE(encoder) << "Media Foundation encoder missing in a Media Foundation build";
  namespace fs = std::filesystem;
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-long-open-cap-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);
  const int64_t requested = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-long-open-cap";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "cap";
  request.format = "mp4"; request.quality = "high";
  request.width = 1920; request.height = 1080; request.fps = 60;
  request.videoCodec = "h264"; request.audioCodec = "aac";
  request.targetBitrateMbps = 8;
  request.programNv12 = true;
  request.captureEpoch100ns = requested;
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  ASSERT_TRUE(encoder->session().recordingError.empty()) << encoder->session().recordingError;
  // Three seconds of audio before any Program frame (longer than the 2.1 s cap).
  std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.1f);
  for (int packet = 0; packet < 150; ++packet)
    encoder->submitAudioAt(stereo.data(), 960, 2, 48000, requested + packet * 200000LL);
  // The first held video frame left is 1.0 s after the request; video runs to 3.0 s.
  auto nv12 = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(1920) * 1080 * 3 / 2, 0x50);
  for (int i = 0; i < 120; ++i) {
    corevideo::modules::ProgramFrame frame;
    frame.width = 1920; frame.height = 1080; frame.frameNumber = i + 1;
    frame.timelineTimestamp100ns = requested + 10'000'000LL + i * 166667LL;
    frame.programNv12Width = 1920; frame.programNv12Height = 1080; frame.programNv12Shared = nv12;
    encoder->submit(frame);
  }
  const auto session = encoder->session();
  EXPECT_EQ(session.recordingMuxEpoch100ns, requested + 10'000'000LL);
  EXPECT_EQ(session.recordingAudioSampleCount, 2 * 48000) << "all audio from the epoch (1.0 s) to 3.0 s";
  EXPECT_GT(session.recordingStartupDroppedAudioPackets, 0) << "the oldest pre-epoch audio was evicted, and counted";
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, cleanupError);
}

// Final review of #1657: the pre-epoch audio buffer validates a packet BEFORE it
// evicts for it. The buffer holds 2.0 s (the cap is 2.1 s at 60 fps); an oversized,
// malformed packet (200 ms) arrives. It is refused alone and counted once; no
// held audio is evicted for it (before, 5 packets were), so all 2.0 s is written.
TEST(EncoderRecordingSession, MediaFoundationAnOversizedStartupAudioPacketIsRefusedWithoutEvictingHeldAudio) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_TRUE(encoder) << "Media Foundation encoder missing in a Media Foundation build";
  namespace fs = std::filesystem;
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-oversized-startup-audio-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);
  const int64_t requested = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-oversized-startup-audio";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "oversized";
  request.format = "mp4"; request.quality = "high";
  request.width = 1920; request.height = 1080; request.fps = 60;
  request.videoCodec = "h264"; request.audioCodec = "aac";
  request.targetBitrateMbps = 8;
  request.programNv12 = true;
  request.captureEpoch100ns = requested;
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  ASSERT_TRUE(encoder->session().recordingError.empty()) << encoder->session().recordingError;
  // 100 x 20 ms = 2.0 s before any Program frame; 200 ms more would pass the cap.
  std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.1f);
  for (int packet = 0; packet < 100; ++packet)
    encoder->submitAudioAt(stereo.data(), 960, 2, 48000, requested + packet * 200000LL);
  // A malformed 200 ms packet (over the 100 ms packet bound).
  std::vector<float> oversized(static_cast<size_t>(9600) * 2, 0.1f);
  encoder->submitAudioAt(oversized.data(), 9600, 2, 48000, requested + 100 * 200000LL);
  EXPECT_EQ(encoder->session().recordingStartupDroppedAudioPackets, 1) << "only the malformed packet was refused";
  auto nv12 = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(1920) * 1080 * 3 / 2, 0x50);
  for (int i = 0; i < 60; ++i) {
    corevideo::modules::ProgramFrame frame;
    frame.width = 1920; frame.height = 1080; frame.frameNumber = i + 1;
    frame.timelineTimestamp100ns = requested + i * 166667LL;
    frame.programNv12Width = 1920; frame.programNv12Height = 1080; frame.programNv12Shared = nv12;
    encoder->submit(frame);
  }
  const auto session = encoder->session();
  EXPECT_EQ(session.recordingMuxEpoch100ns, requested);
  EXPECT_EQ(session.recordingStartupDroppedAudioPackets, 1) << "nothing held was evicted for it";
  EXPECT_EQ(session.recordingAudioSampleCount, 100 * 960) << "the whole held 2.0 s is written from the epoch";
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, cleanupError);
}

TEST(EncoderRecordingSession, MediaFoundationProgramRecordingUsesFullResNotPreview) {
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable
  }

  namespace fs = std::filesystem;
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-mf-fullres-regression-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-fullres";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "fullres";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.targetBitrateMbps = 4;
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  // FULL-RES ONLY: no preview at all. The old code read `preview`, found it
  // empty, and returned without muxing anything.
  corevideo::modules::ProgramFrame full;
  full.width = 640;
  full.height = 360;
  full.frameNumber = 1;
  full.programFullBgra.width = 640;
  full.programFullBgra.height = 360;
  full.programFullBgra.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0xC0);
  encoder->submit(full);

  const auto afterFull = encoder->session();
  EXPECT_EQ(afterFull.recordingVideoFrameCount, 1)
      << "full-resolution program frame was not muxed; warning: " << afterFull.recordingWarning;

  // Now a preview-only tick (the async tap missed this one). Having locked to
  // full-res, it must be SKIPPED rather than written at thumbnail geometry.
  corevideo::modules::ProgramFrame previewOnly;
  previewOnly.width = 640;
  previewOnly.height = 360;
  previewOnly.frameNumber = 2;
  previewOnly.preview.width = 320;
  previewOnly.preview.height = 180;
  previewOnly.preview.bgra.assign(static_cast<size_t>(320) * 180 * 4, 0x20);
  encoder->submit(previewOnly);

  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 1)
      << "a 320x180 preview was muxed after full-res was established — that is the "
         "mid-file geometry flip that produces the corner-tile frame";

  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, cleanupError);
}

// WINDOWS program recording: the full-resolution program exists only as NV12
// (compositor->takeVcamNv12 -> ProgramFrame::programNv12; programFullBgra is
// macOS-only), so a request carrying programNv12 must open the writer with an
// NV12 media type and mux that buffer. Before this, Windows fell through to the
// 320x180 preview and put the whole show in a corner of a black frame.
TEST(EncoderRecordingSession, MediaFoundationProgramRecordingMuxesNv12ProgramTap) {
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable
  }

  namespace fs = std::filesystem;
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-mf-nv12-program-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);

  constexpr int kW = 640;
  constexpr int kH = 360;
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-nv12-program";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "nv12";
  request.format = "mp4";
  request.quality = "high";
  request.width = kW;
  request.height = kH;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.targetBitrateMbps = 4;
  request.programNv12 = true;  // the compositor supplies the NV12 program tap
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  // NV12 program tap only — no preview at all. The pre-fix code read `preview`,
  // found it empty, and muxed nothing.
  corevideo::modules::ProgramFrame frame;
  frame.width = kW;
  frame.height = kH;
  frame.frameNumber = 1;
  frame.programNv12Width = kW;
  frame.programNv12Height = kH;
  frame.programNv12.assign(static_cast<size_t>(kW) * kH * 3 / 2, 0x80);
  encoder->submit(frame);

  const auto afterNv12 = encoder->session();
  EXPECT_EQ(afterNv12.recordingVideoFrameCount, 1)
      << "NV12 program tap was not muxed; warning: " << afterNv12.recordingWarning;
  EXPECT_TRUE(afterNv12.recordingWarning.empty()) << afterNv12.recordingWarning;

  // A tick where the async tap produced nothing must be SKIPPED, never written
  // from the thumbnail — the writer's media type is NV12 and the geometry would
  // be wrong regardless.
  corevideo::modules::ProgramFrame previewOnly;
  previewOnly.width = kW;
  previewOnly.height = kH;
  previewOnly.frameNumber = 2;
  previewOnly.preview.width = 320;
  previewOnly.preview.height = 180;
  previewOnly.preview.bgra.assign(static_cast<size_t>(320) * 180 * 4, 0x20);
  encoder->submit(previewOnly);
  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 1)
      << "a preview thumbnail was muxed into an NV12 program writer";

  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, cleanupError);
}

TEST(EncoderRecordingSession, MediaFoundationRecordsBufferedFourKProgramFromTheProgramSizeNv12) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  // #1521: a buffered 3840x2160 Program recording recorded nothing. The Program buffer now carries a
  // Program-size NV12 beside its 1080p tap; the recorder muxes that one, at the recording's size.
  namespace fs = std::filesystem;
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  // Held for the whole test, as the ISO read-back test does: the reader below opens
  // the file after the encoder is gone.
  ASSERT_TRUE(SUCCEEDED(MFStartup(MF_VERSION)));
  struct ShutdownMediaFoundation { ~ShutdownMediaFoundation() { MFShutdown(); } } shutdownMf;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_TRUE(encoder != nullptr);
  std::error_code cleanupError;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-4k-program-nv12-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, cleanupError);
  constexpr int kW = 3840;
  constexpr int kH = 2160;
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "mf-4k-program";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "uhd";
  request.format = "mp4";
  request.quality = "high";
  request.width = kW;
  request.height = kH;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.targetBitrateMbps = 20;
  request.programSizeNv12 = true;  // the Program buffer supplies a Program-size NV12
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  ASSERT_TRUE(encoder->session().recordingError.empty()) << encoder->session().recordingError;

  const int64_t base = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  auto sized = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(kW) * kH * 3 / 2, 0x80);
  auto hd = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(1920) * 1080 * 3 / 2, 0x20);
  constexpr int kFrames = 12;
  for (int i = 0; i < kFrames; ++i) {
    corevideo::modules::ProgramFrame frame;
    frame.width = kW; frame.height = kH; frame.frameNumber = i + 1;
    frame.timelineTimestamp100ns = base + i * 333333LL;
    frame.programNv12Width = 1920; frame.programNv12Height = 1080; frame.programNv12Shared = hd;
    frame.programSizeNv12Width = kW; frame.programSizeNv12Height = kH; frame.programSizeNv12Shared = sized;
    encoder->submit(frame);
    // A real recording carries Program audio; 20 ms silent blocks cover this frame's span.
    std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.f);
    for (int64_t block = base + i * 333333LL; block < base + (i + 1) * 333333LL; block += 200000)
      encoder->submitAudioAt(stereo.data(), 960, 2, 48000, block);
  }
  // A frame whose Program-size tap is missing is skipped, never written from the 1080p tap.
  corevideo::modules::ProgramFrame hdOnly;
  hdOnly.width = kW; hdOnly.height = kH; hdOnly.frameNumber = kFrames + 1;
  hdOnly.timelineTimestamp100ns = base + kFrames * 333333LL;
  hdOnly.programNv12Width = 1920; hdOnly.programNv12Height = 1080; hdOnly.programNv12Shared = hd;
  encoder->submit(hdOnly);

  const auto session = encoder->session();
  EXPECT_EQ(session.recordingVideoFrameCount, kFrames) << session.recordingWarning;
  EXPECT_TRUE(session.recordingError.empty()) << session.recordingError;
  encoder->stopRecording();
  encoder.reset();

  fs::path mp4;
  for (const auto& entry : fs::recursive_directory_iterator(targetDir, cleanupError))
    if (entry.path().filename() == "Program.mp4") mp4 = entry.path();
  ASSERT_FALSE(mp4.empty()) << "no Program.mp4 under " << targetDir.string();
  Microsoft::WRL::ComPtr<IMFSourceReader> reader;
  const HRESULT opened = MFCreateSourceReaderFromURL(mp4.c_str(), nullptr, &reader);
  ASSERT_TRUE(SUCCEEDED(opened)) << "MFCreateSourceReaderFromURL hr=0x" << std::hex << static_cast<unsigned long>(opened)
                                 << " for " << mp4.string();
  Microsoft::WRL::ComPtr<IMFMediaType> type;
  ASSERT_TRUE(SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &type)));
  UINT32 encodedWidth = 0, encodedHeight = 0;
  ASSERT_TRUE(SUCCEEDED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &encodedWidth, &encodedHeight)));
  EXPECT_EQ(encodedWidth, static_cast<UINT32>(kW));
  EXPECT_EQ(encodedHeight, static_cast<UINT32>(kH));
  int decoded = 0;
  for (;;) {
    DWORD flags = 0;
    Microsoft::WRL::ComPtr<IMFSample> sample;
    ASSERT_TRUE(SUCCEEDED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, nullptr, &sample)));
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    if (sample) ++decoded;
  }
  EXPECT_GE(decoded, kFrames);
  reader.Reset();
  fs::remove_all(targetDir, cleanupError);
#else
  GTEST_SKIP() << "Media Foundation encoder not built";
#endif
}

TEST(EncoderRecordingSession, MediaFoundationFragmentedMp4SurvivesAbruptProcessExit) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  namespace fs = std::filesystem;
  constexpr const char* kChildEnv = "COREVIDEO_FMP4_CRASH_CHILD";
  constexpr const char* kTargetEnv = "COREVIDEO_FMP4_CRASH_TARGET";
  const char* childMode = std::getenv(kChildEnv);
  if (childMode != nullptr && std::string(childMode) == "1") {
    const char* target = std::getenv(kTargetEnv);
    if (target == nullptr || *target == '\0') {
      ::TerminateProcess(::GetCurrentProcess(), 78);
    }
    auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
    if (!encoder) {
      ::TerminateProcess(::GetCurrentProcess(), 77);
    }
    corevideo::modules::RecordingSessionRequest request;
    request.sessionId = "fmp4-crash-child";
    request.targetFolder = target;
    request.filenamePrefix = "crash-safe";
    request.format = "mp4";
    request.width = 320;
    request.height = 180;
    request.fps = 30;
    request.videoCodec = "h264";
    request.audioCodec = "aac";
    request.audioBitrateKbps = 96;
    request.targetBitrateMbps = 2;
    encoder->configureRecording(request);
    encoder->start({"recording"}, {});

    corevideo::modules::ProgramFrame frame;
    frame.width = 320;
    frame.height = 180;
    frame.preview.width = 320;
    frame.preview.height = 180;
    frame.preview.bgra.assign(320u * 180u * 4u, 0x50);
    std::vector<float> pcm(1600u * 2u, 0.1f);
    for (int i = 0; i < 120; ++i) {
      frame.frameNumber = i + 1;
      encoder->submit(frame);
      encoder->submitAudio(pcm.data(), 1600, 2, 48000);
      std::this_thread::sleep_for(std::chrono::milliseconds(34));
    }
    // Deliberately skip stopRecording and every destructor/finalizer.
    ::TerminateProcess(::GetCurrentProcess(), 99);
  }

  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-fmp4-crash-" + std::to_string(::GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  fs::create_directories(targetDir, ec);
  ASSERT_FALSE(ec);

  char modulePath[MAX_PATH] = {};
  ASSERT_TRUE(::GetModuleFileNameA(nullptr, modulePath, MAX_PATH) > 0);
  ASSERT_TRUE(::SetEnvironmentVariableA(kChildEnv, "1") != FALSE);
  ASSERT_TRUE(::SetEnvironmentVariableA(kTargetEnv, targetDir.string().c_str()) != FALSE);
  std::string command = std::string("\"") + modulePath +
      "\" --gtest_filter=EncoderRecordingSession.MediaFoundationFragmentedMp4SurvivesAbruptProcessExit";
  std::vector<char> mutableCommand(command.begin(), command.end());
  mutableCommand.push_back('\0');
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const BOOL created = ::CreateProcessA(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  (void)::SetEnvironmentVariableA(kChildEnv, nullptr);
  (void)::SetEnvironmentVariableA(kTargetEnv, nullptr);
  ASSERT_TRUE(created != FALSE);
  ASSERT_EQ(::WaitForSingleObject(process.hProcess, 15'000), WAIT_OBJECT_0);
  DWORD childExit = 0;
  ASSERT_TRUE(::GetExitCodeProcess(process.hProcess, &childExit) != FALSE);
  ::CloseHandle(process.hThread);
  ::CloseHandle(process.hProcess);
  ASSERT_EQ(childExit, 99u);

  fs::path programPath;
  for (const auto& entry : fs::recursive_directory_iterator(targetDir)) {
    if (entry.is_regular_file() && entry.path().filename() == "Program.mp4") {
      programPath = entry.path();
      break;
    }
  }
  ASSERT_FALSE(programPath.empty());
  EXPECT_GT(fs::file_size(programPath, ec), 1024u);
  EXPECT_TRUE(fileContainsAscii(programPath, "moov"));
  EXPECT_GE(fileAsciiCount(programPath, "moof"), 2u);
  ASSERT_TRUE(SUCCEEDED(MFStartup(MF_VERSION)));
  Microsoft::WRL::ComPtr<IMFSourceReader> reader;
  const HRESULT openResult = MFCreateSourceReaderFromURL(
      programPath.wstring().c_str(), nullptr, &reader);
  EXPECT_TRUE(SUCCEEDED(openResult));
  if (SUCCEEDED(openResult)) {
    Microsoft::WRL::ComPtr<IMFMediaType> videoType;
    EXPECT_TRUE(SUCCEEDED(reader->GetNativeMediaType(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &videoType)));
  }
  reader.Reset();
  (void)MFShutdown();
  fs::remove_all(targetDir, ec);
#endif
}

namespace {
// Build a VideoFrame carrying a synthetic I420 payload (a flat mid-gray field),
// keyed by `sourceId`/`frameId` — the shape the ISO gather hands to the encoder.
corevideo::modules::IsoSourceVideoFrame makeIsoI420(const std::string& sourceId, int w, int h,
                                                    int64_t frameId, uint8_t luma) {
  corevideo::modules::IsoSourceVideoFrame iso;
  iso.sourceId = sourceId;
  auto buf = std::make_shared<std::vector<uint8_t>>();
  const size_t ySize = static_cast<size_t>(w) * h;
  buf->assign(ySize + ySize / 2, 128);            // neutral chroma
  std::fill(buf->begin(), buf->begin() + ySize, luma);  // flat luma
  iso.frame.participantId = sourceId;
  iso.frame.i420 = buf;
  iso.frame.i420Width = w;
  iso.frame.i420Height = h;
  iso.frame.frameId = frameId;
  return iso;
}
}  // namespace

// ISO-1: N per-source ISO writers open with their OWN NV12 video, finalize
// independently (no 0-byte tails), and PROGRAM is never regressed (it still muxes
// A+V with ISO writers present). Exercises the real Media Foundation sink.
// #482 / T3.8, end to end through a REAL Media Foundation writer. The ISO
// writer opens lazily at its source's first frame and keeps that size; a guest
// whose frame size changes later used to have the NEW dimensions handed to that
// writer, which cropped or padded the picture. #478 made this routine: a guest
// retiers 720P <-> 1080P every time they are cued onto or off a bus.
//
// HONEST SCOPE: this is a GUARD, not a red-green proof, and it was checked --
// it passes with and without the fix. Media Foundation accepts a mismatched
// sample silently, so the frame count, the warning and even ffprobe's view of
// the container (640x360, 9 frames) are identical either way. That is the
// "verify pixels, not stream presence" trap from CLAUDE.md, met again: every
// observable this level offers survives the bug.
//
// What it does earn: the writer keeps accepting frames across two size changes
// and raises no warning, so a conform that silently dropped or failed frames
// would fail here. The PIXEL proof lives in IsoFrameConformTest, which asserts
// the scaled values and the letterbox black exactly.
TEST(EncoderRecordingSession, MediaFoundationIsoSurvivesASourceChangingFrameSize) {
  // About MP4 writers, not capacity: pin an ample machine so the asynchronous,
  // GPU-dependent probe cannot decide the outcome.
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable - nothing to test.
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso-resize-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso-resize-show";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "resize";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  request.isoSources = {{"zoom:A", "Alice"}};
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);

  // Opens at 640x360 (the 1080P-tier stand-in), then the guest retiers down.
  int frameId = 0;
  for (int i = 0; i < 3; ++i) {
    frame.frameNumber = ++frameId;
    encoder->submit(frame);
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 640, 360, frameId, 120)});
  }
  for (int i = 0; i < 3; ++i) {
    frame.frameNumber = ++frameId;
    encoder->submit(frame);
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 320, 180, frameId, 120)});
  }
  // And back up again, because a guest cued back onto a bus retiers up.
  for (int i = 0; i < 3; ++i) {
    frame.frameNumber = ++frameId;
    encoder->submit(frame);
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 640, 360, frameId, 120)});
  }

  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  const auto& iso = session.isoStreams[0];
  EXPECT_TRUE(iso.trackOpen) << iso.warning;
  EXPECT_TRUE(iso.warning.empty()) << iso.warning;
  // EVERY frame is muxed, across both size changes. This is the assertion the
  // defect fails: frames at the new size never reached the file.
  EXPECT_EQ(iso.videoFrameCount, 9) << iso.warning;
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;

  encoder->stopRecording();

  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path isoPath = fs::path(session.recordingSessionDir) / "ISO-01-Alice.mp4";
  ASSERT_TRUE(fs::exists(isoPath));
  EXPECT_GT(fs::file_size(isoPath), 0u);
}

TEST(EncoderRecordingSession, MediaFoundationIsoWritersProduceIndependentPlayableFiles) {
  // This test is about MP4 writers, not capacity: pin an ample machine so the
  // live probe (asynchronous, GPU-dependent) cannot decide the outcome.
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable — nothing to test.
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso1-regression-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso1-show";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  // Two ISO sources with roster names → ISO-01-Alice.mp4 / ISO-02-Bob-Jones.mp4.
  request.isoSources = {{"zoom:A", "Alice"}, {"zoom:B", "Bob Jones"}};
  encoder->configureRecording(request);

  // #286 shape: start() runs twice (arm, then restart) — every ISO writer's
  // per-session state must reset in Mp4Writer::open().
  encoder->start({"recording"}, {});
  encoder->start({"recording"}, {});

  // Program A+V (priority-1, must never regress).
  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> pcm(static_cast<size_t>(960) * 2, 0.2f);

  for (int i = 0; i < 4; ++i) {
    frame.frameNumber = i + 1;
    encoder->submit(frame);
    // Each ISO source advances its own frameId; re-submitting the same id twice
    // must dedup (proves the per-source clock).
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 320, 240, i, 90),
                             makeIsoI420("zoom:B", 640, 360, i, 200)});
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 320, 240, i, 90)});  // duplicate frameId
    encoder->submitAudio(pcm.data(), 960, 2, 48000);
  }

  const auto session = encoder->session();
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;
  // Program not regressed: A+V both present.
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_GT(session.recordingAudioPacketCount, 0) << session.recordingWarning;
  // Two ISO writers, each with its own video and no cross-source contamination.
  ASSERT_EQ(session.isoStreams.size(), 2u);
  for (const auto& iso : session.isoStreams) {
    EXPECT_TRUE(iso.trackOpen) << iso.sourceId << ": " << iso.warning;
    EXPECT_EQ(iso.videoFrameCount, 4) << iso.sourceId;  // 4 distinct frames, dupes deduped
    EXPECT_TRUE(iso.warning.empty()) << iso.warning;
    EXPECT_EQ(iso.audioSampleCount, 0);  // ISO-1 video-only
  }
  EXPECT_EQ(session.isoStreams[0].displayName, "Alice");
  EXPECT_EQ(session.isoStreams[1].displayName, "Bob Jones");

  encoder->stopRecording();

  for (const auto& iso : encoder->session().isoStreams) {
    ASSERT_TRUE(iso.muxVideoFrameCount.has_value());
    EXPECT_GE(*iso.muxVideoFrameCount, 4); // committed source samples plus explicit tail padding
  }

  // Files are finalized + playable: program + two ISOs + manifest, all non-zero.
  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path dir(session.recordingSessionDir);
  EXPECT_TRUE(fs::exists(dir / "Program.mp4"));
  EXPECT_TRUE(fs::exists(dir / "ISO-01-Alice.mp4"));
  EXPECT_TRUE(fs::exists(dir / "ISO-02-Bob-Jones.mp4"));
  EXPECT_TRUE(fs::exists(dir / "manifest.json"));
  EXPECT_GT(fs::file_size(dir / "ISO-01-Alice.mp4", ec), 0u);
  EXPECT_GT(fs::file_size(dir / "ISO-02-Bob-Jones.mp4", ec), 0u);
  EXPECT_TRUE(fileContainsAscii(dir / "Program.mp4", "moof"));
  EXPECT_TRUE(fileContainsAscii(dir / "ISO-01-Alice.mp4", "moof"));
  EXPECT_TRUE(fileContainsAscii(dir / "manifest.json", "\"containerMode\": \"fragmented-mp4\""));
  EXPECT_TRUE(fileContainsAscii(dir / "manifest.json", "\"crashSafe\": true"));
  EXPECT_FALSE(session.recordingManifestPath.empty());

  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// ISO-1 loud-failure: a bad/uncreatable target folder must NOT silently redirect
// ISO files to %TEMP% — it raises recording.warning and refuses ISO, while the
// program keeps recording (priority-1).
TEST(EncoderRecordingSession, MediaFoundationIsoRefusesBadFolderLoudly) {
  // #1042: arm now waits for an in-flight probe; pin the answer so this test never does.
  const corevideo::testing::ForcedEncoderCapacity capacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;
  }
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso1-badfolder";
  // A path that cannot be created (a NUL device style / reserved path on Windows).
  request.targetFolder = "\\\\?\\Z:\\nonexistent-volume\\corevideo-iso";
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.width = 320;
  request.height = 240;
  request.fps = 30;
  request.videoCodec = "h264";
  request.isoSources = {{"zoom:A", "Alice"}};
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  const auto session = encoder->session();
  // ISO was refused loudly (a warning is set) and no ISO writer is armed.
  EXPECT_FALSE(session.recordingWarning.empty());
  EXPECT_TRUE(session.isoStreams.empty());
  encoder->stopRecording();
  encoder.reset();
}

namespace {
// One tick of a distinct-frequency raw-stem for `sourceId` (so two ISO writers
// carry DIFFERENT audio content, not the same program mix).
corevideo::modules::IsoSourceAudio makeIsoTone(const std::string& sourceId, int frameCount,
                                               int channels, double freqHz, int64_t startFrame) {
  corevideo::modules::IsoSourceAudio iso;
  iso.sourceId = sourceId;
  iso.frameCount = frameCount;
  iso.channels = channels;
  iso.sampleRate = 48000;
  iso.pcm.resize(static_cast<size_t>(frameCount) * channels);
  for (int i = 0; i < frameCount; ++i) {
    const double t = static_cast<double>(startFrame + i) / 48000.0;
    const float s = static_cast<float>(0.25 * std::sin(2.0 * 3.14159265358979 * freqHz * t));
    for (int c = 0; c < channels; ++c) iso.pcm[static_cast<size_t>(i) * channels + c] = s;
  }
  return iso;
}
}  // namespace

// ISO-2: each ISO writer muxes its OWN raw-stem audio (self-contained A+V), the
// #286 per-ISO-writer audio-stream reset holds across a double start (a reused
// ISO writer must NOT lose its audio track), silence-fill advances a gapped stem,
// and PROGRAM A+V is never regressed with ISO AUDIO enabled.
TEST(EncoderRecordingSession, MediaFoundationIsoAudioTrimsCaptureBeforeProgramEpoch) {
  const corevideo::testing::ForcedEncoderCapacity capacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("corevideo-iso-audio-epoch-" + std::to_string(GetCurrentProcessId()));
  std::error_code ec; fs::remove_all(dir, ec);
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso-audio-epoch"; request.targetFolder = dir.string();
  request.filenamePrefix = "epoch"; request.width = 640; request.height = 360;
  request.fps = 30; request.isoSources = {{"zoom:A", "Guest", true}};
  encoder->configureRecording(request); encoder->start({"recording"}, {});
  corevideo::modules::ProgramFrame frame;
  frame.frameNumber = 1; frame.width = 640; frame.height = 360;
  frame.preview.width = 640; frame.preview.height = 360;
  frame.preview.bgra.assign(640 * 360 * 4, 0x40);
  encoder->submit(frame);
  encoder->submitIsoVideo({makeIsoI420("zoom:A", 640, 360, 1, 90)});
  const auto epoch = encoder->session().recordingMuxEpoch100ns;
  ASSERT_GT(epoch, 0);
  auto audio = makeIsoTone("zoom:A", 960, 1, 220, 0);
  audio.timelineTimestamp100ns = epoch - 200000; // Entire packet precedes capture.
  encoder->submitIsoAudio({audio});
  ASSERT_EQ(encoder->session().isoStreams.size(), 1u);
  EXPECT_EQ(encoder->session().isoStreams[0].audioSampleCount, 0);
  audio.timelineTimestamp100ns = epoch - 100000; // Retain only the last 10 ms.
  encoder->submitIsoAudio({audio});
  EXPECT_EQ(encoder->session().isoStreams[0].audioSampleCount, 480);
  encoder->stopRecording(); encoder.reset(); fs::remove_all(dir, ec);
}

TEST(EncoderRecordingSession, MediaFoundationProgramGapsKeepElapsedTimelineAcrossFragments) {
#if defined(_WIN32)
  {
    const corevideo::testing::ForcedEncoderCapacity capacity;
    auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
    ASSERT_NE(encoder, nullptr);
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("corevideo-program-gaps-nv12-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    corevideo::modules::RecordingSessionRequest request;
    request.targetFolder = dir.string(); request.filenamePrefix = "gaps";
    request.width = 320; request.height = 180; request.fps = 60;
    request.programNv12 = true;
    encoder->configureRecording(request);
    encoder->start({"recording"}, {});
    corevideo::modules::ProgramFrame frame;
    frame.frameNumber = 1; frame.width = 320; frame.height = 180;
    frame.productionAnchorNs = 1; frame.productionSlot = 0;
    frame.programNv12Width = 320; frame.programNv12Height = 180;
    frame.programNv12.assign(320 * 180 * 3 / 2, 128);
    encoder->submit(frame);
    const auto epoch = encoder->session().recordingMuxEpoch100ns;
    ASSERT_GT(epoch, 0);
    std::vector<float> pcm(1600 * 2, 0.05f);
    encoder->submitAudioAt(pcm.data(), 1600, 2, 48000, epoch);
    // Simulate missed Program delivery slots in a 60 Hz show. Preserve the
    // actual timestamps: no duplicate frames may conceal the missing pictures.
    for (int i = 1; i <= 300; ++i) {
      frame.frameNumber = 1 + i * 2;
      frame.productionSlot = i * 2;
      frame.timelineTimestamp100ns = epoch + static_cast<int64_t>(i) * 10'000'000 / 30 +
          (i % 3 == 1 ? 100'000 : 0);
      encoder->submit(frame);
      encoder->submitAudioAt(pcm.data(), 1600, 2, 48000,
          epoch + static_cast<int64_t>(i) * 10'000'000 / 30);
    }
    EXPECT_EQ(encoder->session().recordingProgramMissingFrames, 300);
    EXPECT_TRUE(encoder->session().recordingProgramContinuityObserved);
    EXPECT_EQ(encoder->session().recordingStatus, "warning");
    EXPECT_NE(encoder->session().recordingWarning.find("missed 300"), std::string::npos);
    encoder->stopRecording();
    EXPECT_EQ(encoder->session().recordingProgramMissingFrames, 300);
    const fs::path path = encoder->session().recordingArtifactPath;
    EXPECT_GE(fileAsciiCount(path, "moof"), 2u);
    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    ASSERT_TRUE(SUCCEEDED(MFCreateSourceReaderFromURL(path.wstring().c_str(), nullptr, &reader)));
    LONGLONG lastPts = -1;
    int samples = 0;
    for (;;) {
      DWORD flags = 0; LONGLONG pts = 0;
      Microsoft::WRL::ComPtr<IMFSample> sample;
      ASSERT_TRUE(SUCCEEDED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
          0, nullptr, &flags, &pts, &sample)));
      if (sample) { lastPts = pts; ++samples; }
      if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    EXPECT_EQ(encoder->session().recordingVideoFrameCount, 301);
    EXPECT_EQ(samples, 301 + encoder->session().recordingVideoTailFrameCount);
    EXPECT_GE(lastPts, 99'990'000);
    EXPECT_LE(lastPts, 100'350'000);
    reader.Reset(); encoder.reset();
    // Keep a failing artifact for independent packet-level inspection.
    if (lastPts >= 99'990'000 && lastPts <= 100'350'000) fs::remove_all(dir, ec);
  }
#endif
}

// #1674: a Program-buffer held repeat (a missed slot) goes through the real
// production path (AsyncEncoderSink -> Media Foundation adapter) and is written
// as a repeated picture: constant frame rate, no missing slot, one held frame.
TEST(EncoderRecordingSession, ProgramBufferHeldRepeatIsWrittenAndCountedThroughTheAsyncSink) {
#if defined(_WIN32)
  namespace fs = std::filesystem;
  // The 60-slot Program sequence: slots 30 and 31 are held repeats of slot 29.
  const auto sequence = [] {
    std::vector<corevideo::modules::ProgramFrame> frames;
    corevideo::modules::ProgramFrame last;
    for (int slot = 0; slot < 60; ++slot) {
      corevideo::modules::ProgramFrame frame;
      if (slot == 30 || slot == 31) {
        frame = last;
        frame.programBufferHeld = true;
        frame.heldFromSlot = 29;
      } else {
        frame.frameNumber = 100 + slot; frame.width = 320; frame.height = 180;
        frame.programNv12Width = 320; frame.programNv12Height = 180;
        frame.programNv12.assign(320 * 180 * 3 / 2, static_cast<uint8_t>(16 + slot));
        last = frame;
      }
      frame.productionAnchorNs = 1; frame.productionSlot = slot; frame.deliverySequence = slot + 1;
      frame.timelineTimestamp100ns = 10'000'000 + static_cast<int64_t>(slot) * 10'000'000 / 60;
      frames.push_back(frame);
    }
    return frames;
  }();
  const auto request = [](const fs::path& dir) {
    corevideo::modules::RecordingSessionRequest r;
    r.targetFolder = dir.string(); r.filenamePrefix = "held";
    r.width = 320; r.height = 180; r.fps = 60; r.programNv12 = true;
    return r;
  };
  std::error_code ec;
  // 1. The production path: AsyncEncoderSink -> Media Foundation writer. The
  //    file carries all 60 pictures (the sink's dedup let both repeats through).
  {
    const corevideo::testing::ForcedEncoderCapacity capacity;
    const auto dir = fs::temp_directory_path() / ("corevideo-held-repeat-sink-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(dir, ec);
    auto inner = corevideo::modules::createMediaFoundationEncoderSink();
    ASSERT_NE(inner, nullptr);
    inner->configureRecording(request(dir));
    {
      corevideo::modules::AsyncEncoderSink sink(std::move(inner));
      sink.start({"recording"}, {});
      for (const auto& frame : sequence) sink.submit(frame);
      ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(5)));
      sink.stopRecording();  // non-blocking: the writer thread finalizes
      ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(10)));
      // The finalized take as the core reads it (the writer's published snapshot).
      const auto session = sink.session();
      EXPECT_EQ(session.recordingVideoFrameCount, 60) << "both held repeats reached the file as pictures";
      EXPECT_EQ(session.recordingProgramMissingFrames, 0) << "a held repeat keeps the slot grid";
      EXPECT_EQ(session.recordingVideoHeldFrameCount, 2) << "each held repeat is a counted held frame";
    }
    fs::remove_all(dir, ec);
  }
  // 2. The writer's own counters (synchronous on a direct writer): no missing
  //    slot, both repeats counted as held frames.
  {
    const corevideo::testing::ForcedEncoderCapacity capacity;
    const auto dir = fs::temp_directory_path() / ("corevideo-held-repeat-direct-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(dir, ec);
    auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
    ASSERT_NE(encoder, nullptr);
    encoder->configureRecording(request(dir));
    encoder->start({"recording"}, {});
    for (const auto& frame : sequence) encoder->submit(frame);
    EXPECT_EQ(encoder->session().recordingVideoFrameCount, 60) << "the repeats are written as pictures";
    EXPECT_EQ(encoder->session().recordingProgramMissingFrames, 0) << "a held repeat keeps the slot grid";
    EXPECT_EQ(encoder->session().recordingVideoHeldFrameCount, 2) << "each held repeat is a counted held frame";
    encoder->stopRecording();
    EXPECT_EQ(encoder->session().recordingVideoHeldFrameCount, 2);
    encoder.reset();
    fs::remove_all(dir, ec);
  }
#endif
}

TEST(EncoderRecordingSession, MediaFoundationIsoVariableRateKeepsElapsedTimelineAcrossFragments) {
#if defined(_WIN32)
  for (const int hardwareLimit : {1, 8}) {
  const corevideo::testing::ForcedEncoderCapacity capacity(hardwareLimit);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_NE(encoder, nullptr);
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("corevideo-iso-vfr-timeline-" + std::to_string(GetCurrentProcessId()));
  std::error_code ec; fs::remove_all(dir, ec);
  corevideo::modules::RecordingSessionRequest request;
  request.targetFolder = dir.string(); request.filenamePrefix = "vfr";
  request.width = 320; request.height = 180; request.fps = 60;
  request.isoSources = {{"zoom:vfr", "Variable", false}};
  encoder->configureRecording(request); encoder->start({"recording"}, {});
  corevideo::modules::ProgramFrame program;
  program.frameNumber = 1; program.width = 320; program.height = 180;
  program.preview.width = 320; program.preview.height = 180;
  program.preview.bgra.assign(320 * 180 * 4, 0x40);
  encoder->submit(program);
  const auto epoch = encoder->session().recordingMuxEpoch100ns;
  ASSERT_GT(epoch, 0);
  for (int i = 0; i <= 300; ++i) {
    auto frame = makeIsoI420("zoom:vfr", 320, 180, i + 1, 80 + i % 80);
    frame.timelineTimestamp100ns = epoch + static_cast<int64_t>(i) * 10'000'000 / 30 +
        (i % 3 == 1 ? 100'000 : 0);
    encoder->submitIsoVideo({frame});
  }
  encoder->stopRecording();
  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  const fs::path path = session.isoStreams[0].path;
  EXPECT_GE(fileAsciiCount(path, "moof"), 2u);
  Microsoft::WRL::ComPtr<IMFSourceReader> reader;
  ASSERT_TRUE(SUCCEEDED(MFCreateSourceReaderFromURL(path.wstring().c_str(), nullptr, &reader)));
  LONGLONG lastPts = -1;
  int samples = 0;
  for (;;) {
    DWORD flags = 0; LONGLONG pts = 0;
    Microsoft::WRL::ComPtr<IMFSample> sample;
    const auto hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &pts, &sample);
    ASSERT_TRUE(SUCCEEDED(hr));
    if (sample) { lastPts = pts; ++samples; }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
  }
  EXPECT_EQ(samples, 301);
  EXPECT_GE(lastPts, 99'990'000);
  EXPECT_LE(lastPts, 100'010'000);
  reader.Reset(); encoder.reset();
  // Preserve the generated file on failure for independent ffprobe inspection.
  if (lastPts >= 99'990'000 && lastPts <= 100'010'000) fs::remove_all(dir, ec);
  }
#endif
}

TEST(EncoderRecordingSession, MediaFoundationIsoWritersMuxOwnAudioStems) {
  // This test is about MP4 writers, not capacity: pin an ample machine so the
  // live probe (asynchronous, GPU-dependent) cannot decide the outcome.
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable.
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso2-audio-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso2-show";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  request.isoSources = {{"zoom:A", "Alice"}, {"zoom:B", "Bob Jones"}};
  encoder->configureRecording(request);

  // #286 double-start: arm then restart. Every ISO writer's audioConfigured_
  // must reset in Mp4Writer::open() so the reused writer re-adds its AAC stream.
  encoder->start({"recording"}, {});
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);

  // 20 ticks. Source A talks the whole time (mono 220Hz). Source B is SILENT for
  // ticks 5..14 (submitted with empty PCM → silence-fill), talking otherwise
  // (mono 440Hz) — proves distinct content AND the gapped-stem silence-fill.
  int64_t aFrames = 0;
  int64_t bFrames = 0;
  for (int i = 0; i < 20; ++i) {
    frame.frameNumber = i + 1;
    encoder->submit(frame);
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 320, 240, i, 90),
                             makeIsoI420("zoom:B", 640, 360, i, 200)});
    encoder->submitAudio(programPcm.data(), 960, 2, 48000);

    std::vector<corevideo::modules::IsoSourceAudio> isoAudio;
    isoAudio.push_back(makeIsoTone("zoom:A", 960, 1, 220.0, aFrames));
    aFrames += 960;
    if (i < 5 || i >= 15) {
      isoAudio.push_back(makeIsoTone("zoom:B", 960, 1, 440.0, bFrames));
      bFrames += 960;
    } else {
      corevideo::modules::IsoSourceAudio silent;  // gated: empty → silence-fill
      silent.sourceId = "zoom:B";
      silent.sampleRate = 48000;
      isoAudio.push_back(silent);
    }
    encoder->submitIsoAudio(isoAudio);
  }

  const auto session = encoder->session();
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;
  // PROGRAM NOT REGRESSED: A+V both present WITH ISO audio enabled (#286 class).
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_GT(session.recordingAudioPacketCount, 0) << session.recordingWarning;
  ASSERT_EQ(session.isoStreams.size(), 2u);
  for (const auto& iso : session.isoStreams) {
    EXPECT_TRUE(iso.trackOpen) << iso.sourceId << ": " << iso.warning;
    EXPECT_TRUE(iso.warning.empty()) << iso.warning;
    // Each ISO muxed its OWN audio (silence + real), so the AAC track is present.
    EXPECT_GT(iso.audioSampleCount, 0) << iso.sourceId << " lost its audio track";
  }

  encoder->stopRecording();

  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path dir(session.recordingSessionDir);
  const auto aPath = dir / "ISO-01-Alice.mp4";
  const auto bPath = dir / "ISO-02-Bob-Jones.mp4";
  EXPECT_TRUE(fs::exists(aPath));
  EXPECT_TRUE(fs::exists(bPath));
  EXPECT_GT(fs::file_size(aPath, ec), 0u);
  EXPECT_GT(fs::file_size(bPath, ec), 0u);

  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// Live-meeting regression: Program plus eight Zoom ISO A/V writers must arm at
// the same time. This is the production shape that exposed Media Foundation's
// finite hardware-encoder capacity: creating every Sink Writer with hardware
// transforms enabled left the ISO files at zero bytes when the GPU budget was
// already consumed. Auto placement must keep every stem alive by spilling the
// overflow to the software H.264 transform.
TEST(EncoderRecordingSession, MediaFoundationEightZoomIsoWritersSurviveEncoderCapacity) {
  // Pin EXACTLY the capacity the product used to assume (8 sessions, Program owns
  // one) so the 8th ISO still has to spill — that spill is what this test is for.
  const corevideo::testing::ForcedEncoderCapacity eightSessionMachine(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable.
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso8-capacity-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso8-capacity";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  for (int source = 0; source < 8; ++source) {
    request.isoSources.push_back(
        {"zoom:" + std::to_string(source + 1), "Guest " + std::to_string(source + 1), true});
  }
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);
  std::array<int64_t, 8> sourceFrames{};

  for (int tick = 0; tick < 12; ++tick) {
    frame.frameNumber = tick + 1;
    encoder->submit(frame);

    std::vector<corevideo::modules::IsoSourceVideoFrame> isoVideo;
    std::vector<corevideo::modules::IsoSourceAudio> isoAudio;
    isoVideo.reserve(8);
    isoAudio.reserve(8);
    for (int source = 0; source < 8; ++source) {
      const std::string sourceId = "zoom:" + std::to_string(source + 1);
      isoVideo.push_back(makeIsoI420(sourceId, 640, 360, tick,
                                    static_cast<uint8_t>(40 + source * 20)));
      isoAudio.push_back(makeIsoTone(sourceId, 960, 1, 180.0 + source * 40.0,
                                     sourceFrames[static_cast<size_t>(source)]));
      sourceFrames[static_cast<size_t>(source)] += 960;
    }
    encoder->submitIsoVideo(isoVideo);
    encoder->submitAudio(programPcm.data(), 960, 2, 48000);
    encoder->submitIsoAudio(isoAudio);
  }

  const auto session = encoder->session();
  // The spill is REPORTED now, not silent: this used to assert an empty warning
  // while one stem quietly went to the CPU encoder. Program keeps recording and
  // all eight ISOs still arm — the change is that the operator is told.
  EXPECT_NE(session.recordingWarning.find("1 ISO source will record on the CPU software encoder"),
            std::string::npos)
      << session.recordingWarning;
  ASSERT_EQ(session.isoStreams.size(), 8u);
  int hardwareIsoCount = 0;
  int softwareIsoCount = 0;
  for (const auto& iso : session.isoStreams) {
    EXPECT_TRUE(iso.trackOpen) << iso.sourceId << ": " << iso.warning;
    EXPECT_TRUE(iso.warning.empty()) << iso.sourceId << ": " << iso.warning;
    EXPECT_GT(iso.videoFrameCount, 0) << iso.sourceId;
    EXPECT_GT(iso.audioSampleCount, 0) << iso.sourceId;
    hardwareIsoCount += iso.plannedEncoderPath == "hardware" ? 1 : 0;
    softwareIsoCount += iso.plannedEncoderPath == "software" ? 1 : 0;
    // #935: encoderPath is MEASURED from the instantiated MFT once the writer began.
    EXPECT_TRUE(iso.encoderPath == "hardware" || iso.encoderPath == "software") << iso.sourceId << ": '" << iso.encoderPath << "'";
    if (iso.plannedEncoderPath == "software") EXPECT_EQ(iso.encoderPath, "software") << iso.sourceId;
    // A planned-hardware ISO is measured on hardware, or on the software MFT
    // WITH the reported fallback. Program getting a hardware session does not
    // promise one to every ISO: other processes hold sessions too (#1636 saw
    // a concurrent suite and a game take them between Program and the ISOs).
    if (iso.plannedEncoderPath == "hardware")
      EXPECT_TRUE(iso.encoderPath == "hardware" ||
                  (iso.encoderPath == "software" && iso.fallbackReason == "hardware-requested-software-used"))
          << iso.sourceId << ": measured " << iso.encoderPath << ", fallback reason " << iso.fallbackReason;
  }
  EXPECT_EQ(hardwareIsoCount, 7);
  EXPECT_EQ(softwareIsoCount, 1);
  EXPECT_TRUE(session.programEncoderPath == "hardware" || session.programEncoderPath == "software")
      << "Program encoder was not read back: '" << session.programEncoderPath << "'";
  std::printf("[iso935] measured program=%s\n", session.programEncoderPath.c_str());
  // #935: the same verdict, structured, so no reader parses recording.warning.
  ASSERT_TRUE(session.isoAdmission.has_value());
  EXPECT_EQ(session.isoAdmission->decision, "admit-with-warning");
  EXPECT_EQ(session.isoAdmission->code.rfind("iso-encoder-software-spill", 0), 0u) << session.isoAdmission->code;
  EXPECT_EQ(session.isoAdmission->hardwareCount, 7);
  EXPECT_EQ(session.isoAdmission->softwareCount, 1);
  EXPECT_EQ(session.isoAdmission->unplacedCount, 0);
  EXPECT_EQ(session.isoAdmission->message.rfind("1 ISO source will record on the CPU software encoder", 0), 0u);
  EXPECT_EQ(session.isoAdmission->message, session.recordingWarning);
  EXPECT_FALSE(session.isoAdmission->workload.empty());
  EXPECT_FALSE(session.isoAdmission->probeStatus.empty());
  for (size_t i = 0; i < session.isoStreams.size(); ++i) {
    const auto& iso = session.isoStreams[i];
    EXPECT_EQ(iso.isoIndex, static_cast<int>(i + 1)) << iso.sourceId;  // matches ISO-NN in the file name
    if (iso.plannedEncoderPath == "software") EXPECT_EQ(iso.isoIndex, 8) << iso.sourceId;  // the overflow is the last placed
  }

  encoder->stopRecording();
  EXPECT_TRUE(encoder->session().isoAdmission.has_value()) << "the finished take keeps its admission";
  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path dir(session.recordingSessionDir);
  for (int source = 0; source < 8; ++source) {
    char filename[64];
    std::snprintf(filename, sizeof(filename), "ISO-%02d-Guest-%d.mp4", source + 1, source + 1);
    const auto path = dir / filename;
    EXPECT_TRUE(fs::exists(path)) << path.string();
    if (fs::exists(path)) {
      EXPECT_GT(fs::file_size(path, ec), 0u) << path.string();
    }
  }

  encoder.reset();
  fs::remove_all(targetDir, ec);
}

namespace {

// #1042: a slow fake probe, installed BEFORE the sink exists so the construction
// prewarm and the configureRecording prewarm both use it. Restores the platform
// probe on scope exit.
class SlowProbeScope {
 public:
  explicit SlowProbeScope(std::chrono::milliseconds probeDuration) {
    auto& cache = corevideo::modules::EncoderCapacityCache::instance();
    cache.setProbeFunctionForTesting(
        [probeDuration](const corevideo::modules::EncoderProbeKey& key) {
          std::this_thread::sleep_for(probeDuration);
          corevideo::modules::ProbedEncoderCapacity capacity;
          capacity.key = key;
          capacity.status = corevideo::modules::EncoderProbeStatus::Ready;
          capacity.adapterDescription = "Slow Test GPU";
          capacity.hardwareAvailable = true;
          capacity.hardwareSessionCeiling = 9;
          capacity.probeSessionCap = 32;
          capacity.softwareAvailable = true;
          capacity.logicalProcessors = 28;
          return capacity;
        });
  }
  ~SlowProbeScope() {
    auto& cache = corevideo::modules::EncoderCapacityCache::instance();
    cache.setProbeFunctionForTesting(nullptr);
    cache.invalidate();
  }
  SlowProbeScope(const SlowProbeScope&) = delete;
  SlowProbeScope& operator=(const SlowProbeScope&) = delete;
};

corevideo::modules::RecordingSessionRequest makeRaceRequest(const char* id) {
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = id;
  request.targetFolder = (std::filesystem::temp_directory_path() / id).string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 60;  // a workload the construction prewarm (1080p30) does not cover
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  for (int source = 0; source < 8; ++source) {
    request.isoSources.push_back(
        {"zoom:" + std::to_string(source + 1), "Guest " + std::to_string(source + 1), true});
  }
  return request;
}

}  // namespace

// #1656 (owner ruling 2026-12-27): Record PREEMPTS an in-flight capacity probe
// instead of waiting for it (#1042 waited up to 5 s, holding the writer open while
// every frame had to be held or lost). The take starts at once on the assumed
// capacity (7 hardware + 1 software ISO here), loudly; the probe runs again once
// the recording stops, and that run fills the cache.
TEST(EncoderRecordingSession, MediaFoundationRecordPreemptsAnInFlightProbe) {
  static std::atomic<int> probeRuns{0};
  probeRuns = 0;
  auto& cache = corevideo::modules::EncoderCapacityCache::instance();
  cache.invalidate();
  cache.setProbeFunctionForTesting([](const corevideo::modules::EncoderProbeKey& key) {
    const int run = ++probeRuns;
    // The real probe checks probingAllowed() before every session; emulate one
    // slow session so the first run is still in flight when Record arrives.
    for (int i = 0; i < 70 && corevideo::modules::EncoderCapacityCache::instance().probingAllowed(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    corevideo::modules::ProbedEncoderCapacity capacity;
    capacity.key = key;
    capacity.status = corevideo::modules::EncoderProbeStatus::Ready;
    capacity.adapterDescription = "Test GPU (run " + std::to_string(run) + ")";
    capacity.hardwareAvailable = true;
    capacity.hardwareSessionCeiling = 9;
    capacity.probeSessionCap = 32;
    capacity.softwareAvailable = true;
    capacity.logicalProcessors = 28;
    return capacity;
  });
  // The re-run waits for probing to stay allowed this long after Stop (#1656).
  cache.setIdleReprobeDelayForTesting(std::chrono::milliseconds(200));
  struct Restore { ~Restore() {
    auto& c = corevideo::modules::EncoderCapacityCache::instance();
    c.setIdleReprobeDelayForTesting(corevideo::modules::EncoderCapacityCache::kIdleReprobeDelay);
    c.setProbeFunctionForTesting(nullptr); c.invalidate(); } } restore;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  namespace fs = std::filesystem;
  const auto request = makeRaceRequest("iso-record-preempts-probe");
  std::error_code ec;
  fs::remove_all(request.targetFolder, ec);

  encoder->configureRecording(request);  // kicks the probe for this workload
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!cache.probeInFlightForTesting() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(cache.probeInFlightForTesting());
  encoder->start({"recording"}, {});  // Record during the probe

  const auto session = encoder->session();
  ASSERT_TRUE(session.isoAdmission.has_value());
  EXPECT_EQ(session.isoAdmission->armWaitOutcome, "preempted");
  EXPECT_FALSE(session.isoAdmission->probed);
  EXPECT_EQ(session.isoAdmission->code, "iso-encoder-software-spill-unprobed") << "the fallback stays loud (#935)";
  EXPECT_EQ(session.isoAdmission->hardwareCount, 7);
  EXPECT_EQ(session.isoAdmission->softwareCount, 1);
  EXPECT_NE(session.isoAdmission->capacity.find("preempted by Record"), std::string::npos)
      << session.isoAdmission->capacity;

  // The probe function also counts the ISO workload's own (discarded) probe, so
  // count from Stop: the preempted workload re-runs after the idle delay.
  const int runsAtStop = probeRuns.load();
  encoder->stopRecording();
  // Idle again: the preempted workload is probed once more and the answer cached.
  const corevideo::modules::EncoderProbeKey key{"h264", request.width, request.height, request.fps};
  const auto settle = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (probeRuns.load() <= runsAtStop && std::chrono::steady_clock::now() < settle)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_GT(probeRuns.load(), runsAtStop) << "the preempted probe re-runs once idle";
  bool cached = false;
  while (!(cached = cache.lookup(key).probed) && std::chrono::steady_clock::now() < settle)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_TRUE(cached) << "the re-run's answer is cached";
  encoder.reset();
  fs::remove_all(request.targetFolder, ec);
}

TEST(EncoderRecordingSession, MediaFoundationIsoArmNeverStartsAProbeOnAColdCache) {
  // #1042: arm only waits for a probe configureRecording already launched. A cold
  // cache with nothing in flight returns at once with the honest unprobed verdict.
  SlowProbeScope slowProbe(std::chrono::milliseconds(3000));
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;
  }
  namespace fs = std::filesystem;
  const auto request = makeRaceRequest("iso-arm-cold-cache");
  std::error_code ec;
  fs::remove_all(request.targetFolder, ec);

  encoder->configureRecording(request);
  corevideo::modules::EncoderCapacityCache::instance().invalidate();  // nothing in flight now
  encoder->start({"recording"}, {});

  const auto session = encoder->session();
  ASSERT_TRUE(session.isoAdmission.has_value());
  EXPECT_EQ(session.isoAdmission->armWaitOutcome, "not-started");
  EXPECT_EQ(session.isoAdmission->probeStatus, "pending");
  EXPECT_EQ(session.isoAdmission->code, "iso-encoder-software-spill-unprobed");
  EXPECT_EQ(session.isoAdmission->capacity.find("arm-waited="), std::string::npos);

  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(request.targetFolder, ec);
}

// #1656: with the probe preempted, Record no longer stalls the AsyncEncoderSink
// writer behind it (#1042 B1 shed startup audio during that wait). Program audio
// arriving at the start of the take is written, none of it shed.
TEST(EncoderRecordingSession, MediaFoundationPreemptingTheProbeLosesNoStartupAudio) {
  SlowProbeScope slowProbe(std::chrono::milliseconds(2500));
  auto inner = corevideo::modules::createMediaFoundationEncoderSink();
  if (!inner) {
    return;
  }
  corevideo::modules::AsyncEncoderSink sink(std::move(inner));
  namespace fs = std::filesystem;
  const auto request = makeRaceRequest("iso-arm-async-audio");
  std::error_code ec;
  fs::remove_all(request.targetFolder, ec);

  sink.configureRecording(request);
  sink.start({"recording"}, {});
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);
  for (int packet = 0; packet < 60; ++packet) {
    sink.submitAudio(programPcm.data(), 960, 2, 48000);  // 1.2 s of 20 ms packets
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(sink.drainForTest(std::chrono::seconds(20)));
  const auto session = sink.session();
  EXPECT_EQ(session.encoderQueueDroppedAudioPackets, 0);
  EXPECT_EQ(session.recordingStartupDroppedAudioPackets, 0) << "no wait, nothing shed";
  ASSERT_TRUE(session.isoAdmission.has_value());
  EXPECT_EQ(session.isoAdmission->armWaitOutcome, "preempted");

  sink.stopRecording();
  fs::remove_all(request.targetFolder, ec);
}

TEST(EncoderRecordingSession, MediaFoundationProgramOnlyTakeAfterSpillClearsIsoAdmission) {
  // #935 review focus: a Program-only take must not show the previous take's spill.
  const corevideo::testing::ForcedEncoderCapacity eightSessionMachine(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable.
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso935-admission-reset-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso935-spill";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  for (int source = 0; source < 8; ++source) {
    request.isoSources.push_back(
        {"zoom:" + std::to_string(source + 1), "Guest " + std::to_string(source + 1), true});
  }
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  ASSERT_TRUE(encoder->session().isoAdmission.has_value());
  EXPECT_EQ(encoder->session().isoAdmission->decision, "admit-with-warning");
  encoder->stopRecording();

  request.sessionId = "iso935-program-only";
  request.isoSources.clear();
  request.isoParticipantIds.clear();
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  const auto session = encoder->session();
  EXPECT_FALSE(session.isoAdmission.has_value()) << "stale admission from the previous take";
  EXPECT_TRUE(session.isoStreams.empty());
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

TEST(EncoderRecordingSession, MediaFoundationProgramForcedOntoSoftwareMftIsMeasuredSoftware) {
  // #935 B1: requesting hardware is not evidence of hardware. With the hardware
  // request withheld, the Program writer gets the OS software H.264 MFT, and the
  // MEASURED path must say so while the request flag is unchanged.
  struct ScopedEnv {
    ScopedEnv() { _putenv_s("COREVIDEO_QA_PROGRAM_SOFTWARE_ENCODER", "1"); }
    ~ScopedEnv() { _putenv_s("COREVIDEO_QA_PROGRAM_SOFTWARE_ENCODER", ""); }
  } forceSoftware;
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_TRUE(encoder);
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso935-program-software-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso935-program-software";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> pcm(static_cast<size_t>(960) * 2, 0.2f);
  for (int tick = 0; tick < 6; ++tick) {
    frame.frameNumber = tick + 1;
    encoder->submit(frame);
    encoder->submitAudio(pcm.data(), 960, 2, 48000);
  }
  const auto session = encoder->session();
  EXPECT_EQ(session.programEncoderPath, "software");
  EXPECT_TRUE(session.hardwareAccelerated) << "the request flag is unchanged; only the measurement moved";
  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

TEST(EncoderRecordingSession, MediaFoundationIsoFormatChangeBeforeTakeDoesNotFinalizeEmptyMp4) {
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  ASSERT_TRUE(encoder);
  encoder->enableIndependentIsoWriters();
  const auto target = std::filesystem::temp_directory_path() /
      ("corevideo-iso-prepare-resize-" + std::to_string(GetCurrentProcessId()));
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "prepare-resize";
  request.targetFolder = target.string(); request.filenamePrefix = "show";
  request.format = "mp4"; request.width = 640; request.height = 360;
  request.fps = 30; request.videoCodec = "h264"; request.audioCodec = "aac";
  request.audioBitrateKbps = 128; request.targetBitrateMbps = 8;
  request.isoSources = {{"zoom:1", "Changing", false}, {"zoom:2", "Late", false}};
  encoder->configureRecording(request); encoder->start({"recording"}, {});
  encoder->submitIsoVideo({makeIsoI420("zoom:1", 640, 360, 0, 40)});
  bool firstReady = false;
  for (int i = 0; i < 500 && !firstReady; ++i) {
    const auto state = encoder->session();
    firstReady = std::any_of(state.isoStreams.begin(), state.isoStreams.end(),
        [](const auto& track) { return track.sourceId == "zoom:1" && track.trackOpen; });
    if (!firstReady) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(firstReady);
  // The second source is still absent: no take/epoch exists when Zoom changes size.
  encoder->submitIsoVideo({makeIsoI420("zoom:1", 1280, 720, 1, 80)});
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  encoder->submitIsoVideo({makeIsoI420("zoom:2", 640, 360, 1, 120)});
  corevideo::modules::ProgramFrame frame;
  frame.width = frame.preview.width = 640; frame.height = frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  bool started = false;
  for (int i = 0; i < 500 && !started; ++i) {
    frame.frameNumber = i + 1; encoder->submit(frame);
    const auto state = encoder->session();
    ASSERT_TRUE(state.recordingError.empty()) << state.recordingError;
    for (const auto& track : state.isoStreams) EXPECT_TRUE(track.warning.empty()) << track.warning;
    started = state.recordingMuxEpoch100ns > 0;
    if (!started) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(started);
  encoder->stopRecording(); encoder.reset();
  std::error_code cleanupError;
  std::filesystem::remove_all(target, cleanupError);
}

TEST(EncoderRecordingSession, MediaFoundationZoomIsoRetainsSelectedSizeAndDecodedDetail) {
  using namespace corevideo::modules;
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  ASSERT_TRUE(SUCCEEDED(MFStartup(MF_VERSION)));
  struct ShutdownMediaFoundation {
    ~ShutdownMediaFoundation() { MFShutdown(); }
  } shutdown;

  const std::array cameraSizes{std::pair{1920, 1080}, std::pair{1280, 720}, std::pair{640, 360}};
  for (const auto& [width, height] : cameraSizes) {
    auto encoder = createMediaFoundationEncoderSink();
    ASSERT_TRUE(encoder);
    encoder->enableIndependentIsoWriters();

    namespace fs = std::filesystem;
    const auto target = fs::temp_directory_path() /
        ("corevideo-iso-selected-size-" + std::to_string(GetCurrentProcessId()) + "-" +
         std::to_string(height));
    RecordingSessionRequest request;
    request.sessionId = "zoom-iso-selected-size";
    request.targetFolder = target.string();
    request.width = 640;
    request.height = 360;
    request.targetBitrateMbps = 18;
    request.isoSources = {{"zoom:1", "Guest", false, width, height}};
    encoder->configureRecording(request);
    encoder->start({"recording"}, {});
    encoder->submitIsoVideo({makeIsoI420("zoom:1", 640, 360, 0, 64)});

    ProgramFrame program;
    program.width = program.preview.width = request.width;
    program.height = program.preview.height = request.height;
    program.preview.bgra.assign(static_cast<size_t>(program.width) * program.height * 4, 64);
    int64_t epoch = 0;
    for (int attempt = 0; attempt < 500 && epoch == 0; ++attempt) {
      program.frameNumber = attempt + 1;
      encoder->submit(program);
      const auto state = encoder->session();
      ASSERT_TRUE(state.recordingError.empty()) << state.recordingError;
      epoch = state.recordingMuxEpoch100ns;
      if (!epoch) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GT(epoch, 0);

    for (int phase = 0; phase < 3; ++phase) {
      const bool fullDetail = phase == 1;
      for (int i = 0; i < 3; ++i) {
        const int frameId = phase * 3 + i + 1;
        auto picture = makeIsoI420("zoom:1", fullDetail ? width : 640, fullDetail ? height : 360,
                                  frameId, phase == 0 ? 64 : 112);
        if (fullDetail) {
          // Alternating two-pixel bands are finer than a 360p encode of the
          // 1080p image can retain, even if that encode is upscaled afterward.
          auto pixels = std::make_shared<std::vector<uint8_t>>(*picture.frame.i420);
          for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
              (*pixels)[static_cast<size_t>(y) * width + x] = (x / 2) % 2 ? 208 : 40;
            }
          }
          picture.frame.i420 = std::move(pixels);
        }
        picture.timelineTimestamp100ns = epoch + (frameId - 1) * 333333LL;
        encoder->submitIsoVideo({picture});
      }
    }

    encoder->stopRecording();
    const auto final = encoder->session();
    ASSERT_EQ(final.isoStreams.size(), 1u) << final.recordingWarning;
    ASSERT_TRUE(final.isoStreams[0].warning.empty()) << final.isoStreams[0].warning;
    ASSERT_EQ(final.isoStreams[0].videoFrameCount, 9);
    const auto isoPath = fs::path(final.isoStreams[0].path);
    encoder.reset();

    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    ASSERT_TRUE(SUCCEEDED(MFCreateSourceReaderFromURL(isoPath.c_str(), nullptr, &reader)));
    constexpr DWORD stream = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    Microsoft::WRL::ComPtr<IMFMediaType> type;
    ASSERT_TRUE(SUCCEEDED(reader->GetNativeMediaType(stream, 0, &type)));
    UINT32 encodedWidth = 0, encodedHeight = 0;
    ASSERT_TRUE(SUCCEEDED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &encodedWidth, &encodedHeight)));
    ASSERT_EQ(encodedWidth, static_cast<UINT32>(width)) << encodedWidth << " != " << width;
    ASSERT_EQ(encodedHeight, static_cast<UINT32>(height)) << encodedHeight << " != " << height;

    type.Reset();
    ASSERT_TRUE(SUCCEEDED(MFCreateMediaType(&type)));
    ASSERT_TRUE(SUCCEEDED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)));
    ASSERT_TRUE(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)));
    ASSERT_TRUE(SUCCEEDED(reader->SetCurrentMediaType(stream, nullptr, type.Get())));

    int decoded = 0;
    for (;;) {
      DWORD flags = 0;
      Microsoft::WRL::ComPtr<IMFSample> sample;
      ASSERT_TRUE(SUCCEEDED(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample)));
      if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
      ASSERT_TRUE(sample);
      ASSERT_LT(decoded, 9);
      Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
      ASSERT_TRUE(SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)));
      BYTE* pixels = nullptr;
      DWORD length = 0;
      ASSERT_TRUE(SUCCEEDED(buffer->Lock(&pixels, nullptr, &length)));
      const bool enoughPixels = length >= static_cast<DWORD>(width * height);
      int matched = 0;
      if (enoughPixels) {
        const auto* row = pixels + (height / 2) * width;
        for (int x = 64; x < 160; ++x) {
          int expected = decoded < 3 ? 64 : 112;
          if (decoded >= 3 && decoded < 6) expected = (x / 2) % 2 ? 208 : 40;
          if (std::abs(static_cast<int>(row[x]) - expected) <= 16) ++matched;
        }
      }
      buffer->Unlock();
      ASSERT_TRUE(enoughPixels);
      ASSERT_GE(matched, 92) << height << "p, decoded frame " << decoded << ", matched " << matched;
      ++decoded;
    }
    ASSERT_EQ(decoded, 9);
    reader.Reset();
    std::error_code cleanupError;
    fs::remove_all(target, cleanupError);
  }
}
// #1656: a take with eight ISOs starts at the Record request on Program AND on every
// stem. Every frame produced while the ISO encoders open is held (Program in its
// worker until every ISO is ready, each stem behind its own preparation) instead of
// being refused, which cost about a second of every track at each Record start.
TEST(EncoderRecordingSession, MediaFoundationIsoTakeStartsAtTheRecordRequestOnEveryStem) {
  const corevideo::testing::ForcedEncoderCapacity nineSessionMachine(9);  // all eight ISOs on hardware
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso-request-head-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  const int64_t requested = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso-request-head";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  request.captureEpoch100ns = requested;
  for (int source = 0; source < 8; ++source)
    request.isoSources.push_back({"zoom:" + std::to_string(source + 1), "Guest " + std::to_string(source + 1), true});
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  // Everything below is produced from the request on, while the eight ISO
  // encoders are still opening (preparation starts on each source's first frame).
  constexpr int kTicks = 30;
  constexpr int64_t kPeriod = 333333;  // 30 fps
  corevideo::modules::ProgramFrame frame;
  frame.width = 640; frame.height = 360;
  frame.preview.width = 640; frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> pcm(static_cast<size_t>(1600) * 2, 0.f);  // 1/30 s at 48 kHz
  for (int tick = 0; tick < kTicks; ++tick) {
    const int64_t at = requested + tick * kPeriod;
    frame.frameNumber = tick + 1;
    frame.timelineTimestamp100ns = at;
    encoder->submit(frame);
    encoder->submitAudioAt(pcm.data(), 1600, 2, 48000, at);
    std::vector<corevideo::modules::IsoSourceVideoFrame> isoVideo;
    for (int source = 0; source < 8; ++source) {
      auto iso = makeIsoI420("zoom:" + std::to_string(source + 1), 640, 360, tick + 1, static_cast<uint8_t>(40 + source * 20));
      iso.timelineTimestamp100ns = at;
      isoVideo.push_back(std::move(iso));
    }
    encoder->submitIsoVideo(isoVideo);
  }
  // Review of #1680: the queue policy reaches every file's worker from the adapter
  // (steady hold, audio headroom), not only a worker built in a unit test.
  const auto mid = encoder->session();
  using corevideo::modules::RecordingQueuePolicy;
  ASSERT_TRUE(mid.programWriteQueue.observed) << "Program has its own worker";
  EXPECT_EQ(mid.programWriteQueue.steadyHoldMs, RecordingQueuePolicy::steadyHoldMs);
  EXPECT_EQ(mid.programWriteQueue.audioSampleCapacity,
            RecordingQueuePolicy::steadyAudioSamples(static_cast<int>(mid.programWriteQueue.depth), request.fps));
  EXPECT_GE(mid.programWriteQueue.audioSampleCapacity, RecordingQueuePolicy::audioReserveSamples);
  ASSERT_EQ(mid.isoStreams.size(), 8u);
  for (const auto& iso : mid.isoStreams) {
    ASSERT_TRUE(iso.writeQueue.observed) << iso.sourceId;
    EXPECT_EQ(iso.writeQueue.steadyHoldMs, RecordingQueuePolicy::steadyHoldMs) << iso.sourceId;
    EXPECT_GE(iso.writeQueue.audioSampleCapacity, RecordingQueuePolicy::audioReserveSamples) << iso.sourceId;
  }
  encoder->stopRecording();  // drains every worker

  const auto session = encoder->session();
  EXPECT_TRUE(session.recordingError.empty()) << session.recordingError;
  EXPECT_EQ(session.recordingMuxEpoch100ns, requested) << "the take starts at the first frame after the request";
  EXPECT_EQ(session.recordingMuxVideoFrameCount, kTicks) << "Program kept every frame";
  ASSERT_EQ(session.isoStreams.size(), 8u);
  for (const auto& iso : session.isoStreams) {
    EXPECT_EQ(iso.videoFrameCount, kTicks) << iso.sourceId << ": every picture from the request";
    EXPECT_EQ(iso.droppedVideoFrames, 0u) << iso.sourceId;
  }
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

TEST(EncoderRecordingSession, MediaFoundationIndependentIsoWritersDrainAudioVideoBeforeFinalize) {
  // Pin EXACTLY the capacity the product used to assume (8 sessions, Program owns
  // one) so the 8th ISO still has to spill — that spill is what this test is for.
  const corevideo::testing::ForcedEncoderCapacity eightSessionMachine(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable.
  }
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso8-independent-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso8-capacity";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  for (int source = 0; source < 8; ++source) {
    request.isoSources.push_back(
        {"zoom:" + std::to_string(source + 1), "Guest " + std::to_string(source + 1), true});
  }
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);
  std::array<int64_t, 8> sourceFrames{};

  // The click requests preparation; the promised take starts after every
  // native source geometry/encoder is ready. No preparation pixels enter files.
  std::vector<corevideo::modules::IsoSourceVideoFrame> preparationSources;
  for (int source = 0; source < 8; ++source)
    preparationSources.push_back(makeIsoI420("zoom:" + std::to_string(source + 1), 640, 360, 0,
                                             static_cast<uint8_t>(40 + source * 20)));
  encoder->submitIsoVideo(preparationSources);
  bool prepared = false;
  // The product's preparation bound (AsyncEncoderSink preparationTimeout,
  // 15 s), not 5 s: with every hardware session churned by other processes,
  // eight BeginWriting calls took 10 s under the MFT lifecycle gate (#1636).
  for (int attempt = 0; attempt < 1500 && !prepared; ++attempt) {
    const auto observed = encoder->session();
    prepared = observed.isoStreams.size() == 8 && std::all_of(observed.isoStreams.begin(), observed.isoStreams.end(),
        [](const auto& track) { return track.trackOpen; });
    if (!prepared) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(prepared);
  EXPECT_FALSE(encoder->progress().allRecordingWritersCommitted);
  frame.frameNumber = 1;
  encoder->submit(frame);
  bool captureStarted = false;
  for (int attempt = 0; attempt < 500 && !captureStarted; ++attempt) {
    captureStarted = encoder->session().recordingMuxEpoch100ns > 0;
    if (!captureStarted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(captureStarted);

  for (int tick = 0; tick < 60; ++tick) {
    frame.frameNumber = tick + 2;
    encoder->submit(frame);

    std::vector<corevideo::modules::IsoSourceVideoFrame> isoVideo;
    std::vector<corevideo::modules::IsoSourceAudio> isoAudio;
    isoVideo.reserve(8);
    isoAudio.reserve(8);
    for (int source = 0; source < 8; ++source) {
      const std::string sourceId = "zoom:" + std::to_string(source + 1);
      isoVideo.push_back(makeIsoI420(sourceId, 640, 360, tick,
                                    static_cast<uint8_t>(40 + source * 20)));
      isoAudio.push_back(makeIsoTone(sourceId, 960, 1, 180.0 + source * 40.0,
                                     sourceFrames[static_cast<size_t>(source)]));
      sourceFrames[static_cast<size_t>(source)] += 960;
    }
    encoder->submitIsoVideo(isoVideo);
    encoder->submitAudio(programPcm.data(), 960, 2, 48000);
    encoder->submitIsoAudio(isoAudio);
    std::this_thread::sleep_for(std::chrono::milliseconds(34));
  }

  encoder->stopRecording();
  const auto session = encoder->session();
  EXPECT_EQ(session.encoderQueueDroppedVideoFrames, 0);
  EXPECT_EQ(session.encoderQueueDroppedAudioPackets, 0);
  // The spill is REPORTED now, not silent: this used to assert an empty warning
  // while one stem quietly went to the CPU encoder. Program keeps recording and
  // all eight ISOs still arm — the change is that the operator is told.
  EXPECT_NE(session.recordingWarning.find("1 ISO source will record on the CPU software encoder"),
            std::string::npos)
      << session.recordingWarning;
  ASSERT_EQ(session.isoStreams.size(), 8u);
  // Placement is decided at arm time from the pinned capacity: 7 hardware, 1 spill.
  // Which MFT Media Foundation then INSTANTIATES depends on the hardware encode
  // sessions free on the machine at BeginWriting, and other processes hold them
  // too. Under a concurrent native suite 5 of the 7 hardware-planned ISOs were
  // served by the software MFT (#1636), with every frame and the audio written.
  // That is reported, not silent (#935): the measured path says "software" and the
  // stream carries fallbackReason "hardware-requested-software-used". So the
  // measured path is judged as "hardware, or a reported fallback"; the media
  // (every frame, audio, no drops, finalized files) stays exact.
  int plannedHardware = 0;
  int plannedSoftware = 0;
  for (const auto& iso : session.isoStreams) {
    EXPECT_TRUE(iso.trackOpen) << iso.sourceId << ": " << iso.warning;
    EXPECT_TRUE(iso.warning.empty()) << iso.sourceId << ": " << iso.warning;
    EXPECT_EQ(iso.videoFrameCount, 60) << iso.sourceId;
    EXPECT_GT(iso.audioSampleCount, 0) << iso.sourceId;
    plannedHardware += iso.plannedEncoderPath == "hardware" ? 1 : 0;
    plannedSoftware += iso.plannedEncoderPath == "software" ? 1 : 0;
    if (iso.plannedEncoderPath == "software") {
      EXPECT_EQ(iso.encoderPath, "software") << iso.sourceId;
    } else {
      EXPECT_TRUE(iso.encoderPath == "hardware" ||
                  (iso.encoderPath == "software" && iso.fallbackReason == "hardware-requested-software-used"))
          << iso.sourceId << ": measured " << iso.encoderPath << ", fallback reason " << iso.fallbackReason;
    }
  }
  EXPECT_EQ(plannedHardware, 7);
  EXPECT_EQ(plannedSoftware, 1);

  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path dir(session.recordingSessionDir);
  for (int source = 0; source < 8; ++source) {
    char filename[64];
    std::snprintf(filename, sizeof(filename), "ISO-%02d-Guest-%d.mp4", source + 1, source + 1);
    const auto path = dir / filename;
    EXPECT_TRUE(fs::exists(path)) << path.string();
    if (fs::exists(path)) {
      EXPECT_GT(fs::file_size(path, ec), 0u) << path.string();
    }
  }

  encoder.reset();
  fs::remove_all(targetDir, ec);
}

namespace {
struct Scoped1658Env {
  const char* name;
  Scoped1658Env(const char* n, const char* v) : name(n) { ::SetEnvironmentVariableA(n, v); _putenv_s(n, v); }
  ~Scoped1658Env() { ::SetEnvironmentVariableA(name, nullptr); _putenv_s(name, ""); }
};

// #1658: eight Zoom ISOs at `isoWidth` x `isoHeight` (I420) beside a Program
// of the same size, 60 ticks paced at 30 fps, then Stop. Fails (throws) when
// the take does not open: never a silent skip.
corevideo::modules::OutputSession recordEightIsoTake(const std::string& id, int isoWidth, int isoHeight, int ticks) {
  const corevideo::testing::ForcedEncoderCapacity eightSessionMachine(8);
  // The steady ISO budget follows physical memory (#1658): pin a 16 GiB
  // machine (a 2 GiB budget, the full 1 s ride-through) so a small CI host
  // judges the same queue as this one.
  struct PinPhysicalMemory {
    PinPhysicalMemory() { corevideo::modules::RecordingQueuePolicy::physicalMemoryOverrideForTesting().store(16ull << 30); }
    ~PinPhysicalMemory() { corevideo::modules::RecordingQueuePolicy::physicalMemoryOverrideForTesting().store(0); }
  } sixteenGiB;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) throw std::runtime_error(id + ": the Media Foundation recording sink is unavailable");
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-" + id + "-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = id;
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = isoWidth;
  request.height = isoHeight;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 8;
  for (int source = 0; source < 8; ++source) {
    corevideo::modules::IsoSourceSelection selection{"zoom:" + std::to_string(source + 1),
                                                     "Guest " + std::to_string(source + 1), true};
    selection.targetWidth = isoWidth;
    selection.targetHeight = isoHeight;
    request.isoSources.push_back(selection);
  }
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);
  std::array<int64_t, 8> sourceFrames{};
  std::vector<corevideo::modules::IsoSourceVideoFrame> preparation;
  for (int source = 0; source < 8; ++source)
    preparation.push_back(makeIsoI420("zoom:" + std::to_string(source + 1), isoWidth, isoHeight, 0,
                                      static_cast<uint8_t>(40 + source * 20)));
  encoder->submitIsoVideo(preparation);
  bool prepared = false;
  for (int attempt = 0; attempt < 1500 && !prepared; ++attempt) {
    const auto observed = encoder->session();
    prepared = observed.isoStreams.size() == 8 &&
        std::all_of(observed.isoStreams.begin(), observed.isoStreams.end(), [](const auto& t) { return t.trackOpen; });
    if (!prepared) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (!prepared) throw std::runtime_error(id + ": the eight ISO writers did not open within 15 s");
  frame.frameNumber = 1;
  encoder->submit(frame);
  bool captureStarted = false;
  for (int attempt = 0; attempt < 1500 && !captureStarted; ++attempt) {
    captureStarted = encoder->session().recordingMuxEpoch100ns > 0;
    if (!captureStarted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (!captureStarted) throw std::runtime_error(id + ": no shared mux epoch");
  auto next = std::chrono::steady_clock::now();
  for (int tick = 0; tick < ticks; ++tick) {
    frame.frameNumber = tick + 2;
    encoder->submit(frame);
    std::vector<corevideo::modules::IsoSourceVideoFrame> isoVideo;
    std::vector<corevideo::modules::IsoSourceAudio> isoAudio;
    for (int source = 0; source < 8; ++source) {
      const std::string sourceId = "zoom:" + std::to_string(source + 1);
      isoVideo.push_back(makeIsoI420(sourceId, isoWidth, isoHeight, tick + 1, static_cast<uint8_t>(40 + source * 20)));
      isoAudio.push_back(makeIsoTone(sourceId, 960, 1, 180.0 + source * 40.0, sourceFrames[static_cast<size_t>(source)]));
      sourceFrames[static_cast<size_t>(source)] += 960;
    }
    encoder->submitIsoVideo(isoVideo);
    encoder->submitAudio(programPcm.data(), 960, 2, 48000);
    encoder->submitIsoAudio(isoAudio);
    next += std::chrono::microseconds(33'333);
    std::this_thread::sleep_until(next);
  }
  encoder->stopRecording();
  auto session = encoder->session();
  encoder.reset();
  fs::remove_all(targetDir, ec);
  return session;
}

void expectEveryIsoFrameRecorded(const corevideo::modules::OutputSession& session, int ticks) {
  EXPECT_EQ(session.encoderQueueDroppedVideoFrames, 0) << session.recordingWarning;
  EXPECT_EQ(session.encoderQueueDroppedAudioPackets, 0) << session.recordingWarning;
  ASSERT_EQ(session.isoStreams.size(), 8u);
  for (const auto& iso : session.isoStreams) {
    EXPECT_EQ(iso.droppedVideoFrames, 0) << iso.sourceId << ": " << iso.warning;
    EXPECT_EQ(iso.videoFrameCount, ticks) << iso.sourceId << ": " << iso.warning;
    EXPECT_GT(iso.audioSampleCount, 0) << iso.sourceId;
  }
}
}  // namespace

// #1658: an ISO's Media Foundation write blocked for ~500 ms under load (two
// ISOs at the same instant) while its queue held 10 frames (333 ms at 30 fps),
// and the ISO dropped frames. Here one 1080p ISO's write is held for 600 ms
// in the steady state (the QA stall seam): every ISO's steady queue now holds
// a full second, so no frame of any ISO is lost.
TEST(EncoderRecordingSession, MediaFoundationEightIsoWritersAt1080pRideThroughAWriteStall) {
  const Scoped1658Env source("COREVIDEO_QA_RECORDING_STALL_SOURCE", "zoom:3");
  const Scoped1658Env stall("COREVIDEO_QA_RECORDING_STALL_MS", "600");
  // Frame 90 (3 s in): past the #1656 startup hold (2 s within the steady
  // budget), so the steady queue alone must carry the stall.
  const Scoped1658Env after("COREVIDEO_QA_RECORDING_STALL_AFTER_FRAMES", "90");
  expectEveryIsoFrameRecorded(recordEightIsoTake("iso8-1080p-stall", 1920, 1080, 120), 120);
}

// The same eight 1080p ISOs with no injected stall: the take the 100-run load
// loop repeats (#1658 acceptance: 0 drops).
TEST(EncoderRecordingSession, MediaFoundationEightIsoWritersAt1080pRecordEveryFrame) {
  expectEveryIsoFrameRecorded(recordEightIsoTake("iso8-1080p", 1920, 1080, 60), 60);
}

namespace {
// Build a VideoFrame carrying a synthetic BGRA payload (a flat color field),
// keyed by `sourceId`/`frameId` — the shape a CAPTURE source (UVC camera /
// screen / browser) hands the ISO gather. Capture frames are BGRA on the CPU
// (unlike Zoom's I420), so the writer opens with the RGB32 input path.
corevideo::modules::IsoSourceVideoFrame makeIsoBgra(const std::string& sourceId, int w, int h,
                                                    int64_t frameId, uint8_t value) {
  corevideo::modules::IsoSourceVideoFrame iso;
  iso.sourceId = sourceId;
  auto buf = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(w) * h * 4, value);
  iso.frame.participantId = sourceId;
  iso.frame.pixels = buf;
  iso.frame.pixelWidth = w;
  iso.frame.pixelHeight = h;
  iso.frame.pixelStride = w * 4;
  iso.frame.frameId = frameId;
  return iso;
}
}  // namespace

// ISO-3: a CAPTURE (BGRA) ISO writer produces a playable file, AND a mixed
// session — zoom (NV12) + capture (BGRA) writers side by side — muxes both with
// the correct per-source input type, program A+V is never regressed, and a
// paired capture source carries its own audio stem.
TEST(EncoderRecordingSession, MediaFoundationCaptureBgraIsoMixedWithZoomNv12) {
  // This test is about MP4 writers, not capacity: pin an ample machine so the
  // live probe (asynchronous, GPU-dependent) cannot decide the outcome.
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;  // Media Foundation unavailable.
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso3-capture-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso3-show";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.quality = "high";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  // A Zoom participant (NV12, has audio) + a paired capture camera (BGRA, has
  // audio — Elgato-class). hasAudio=true on both → each ISO is self-contained A+V.
  request.isoSources = {{"zoom:A", "Alice", true}, {"capture:cam0", "Logitech Cam", true}};
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  encoder->start({"recording"}, {});  // #286 double-start

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);

  int64_t camFrames = 0;
  for (int i = 0; i < 8; ++i) {
    frame.frameNumber = i + 1;
    encoder->submit(frame);
    // Zoom source → NV12 path; capture source → BGRA path. Both in ONE submit.
    encoder->submitIsoVideo({makeIsoI420("zoom:A", 320, 240, i, 90),
                             makeIsoBgra("capture:cam0", 640, 360, i, 0x80)});
    encoder->submitAudio(programPcm.data(), 960, 2, 48000);
    encoder->submitIsoAudio({makeIsoTone("zoom:A", 960, 1, 220.0, camFrames),
                             makeIsoTone("capture:cam0", 960, 2, 330.0, camFrames)});
    camFrames += 960;
  }

  const auto session = encoder->session();
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;
  // PROGRAM NOT REGRESSED with a capture ISO enabled.
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_GT(session.recordingAudioPacketCount, 0) << session.recordingWarning;
  ASSERT_EQ(session.isoStreams.size(), 2u);
  for (const auto& iso : session.isoStreams) {
    EXPECT_TRUE(iso.trackOpen) << iso.sourceId << ": " << iso.warning;
    EXPECT_TRUE(iso.warning.empty()) << iso.warning;
    EXPECT_EQ(iso.videoFrameCount, 8) << iso.sourceId;
    EXPECT_GT(iso.audioSampleCount, 0) << iso.sourceId << " lost its paired audio";
  }
  EXPECT_EQ(session.isoStreams[1].sourceId, "capture:cam0");
  EXPECT_EQ(session.isoStreams[1].displayName, "Logitech Cam");

  encoder->stopRecording();

  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path dir(session.recordingSessionDir);
  const auto camPath = dir / "ISO-02-Logitech-Cam.mp4";
  EXPECT_TRUE(fs::exists(dir / "ISO-01-Alice.mp4"));
  EXPECT_TRUE(fs::exists(camPath));
  EXPECT_GT(fs::file_size(camPath, ec), 0u);
  EXPECT_TRUE(fs::exists(dir / "Program.mp4"));

  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// ISO-3 pairing rule: a PURE-VIDEO capture source (a camera with no paired
// audio, hasAudio=false) produces a VIDEO-ONLY ISO — its writer opens WITHOUT an
// AAC stream, so even if the audio worker submits an (empty) stem the file stays
// honestly video-only (no all-silence track), and program is never regressed.
TEST(EncoderRecordingSession, MediaFoundationVideoOnlyCaptureIsoHasNoAudioTrack) {
  // This test is about MP4 writers, not capacity: pin an ample machine so the
  // live probe (asynchronous, GPU-dependent) cannot decide the outcome.
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) {
    return;
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-iso3-videoonly-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso3-videoonly";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.videoCodec = "h264";
  request.audioCodec = "aac";
  request.audioBitrateKbps = 128;
  request.targetBitrateMbps = 4;
  // A camera with NO paired audio → hasAudio=false → video-only ISO.
  request.isoSources = {{"capture:cam0", "Webcam", false}};
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = 640;
  frame.height = 360;
  frame.preview.width = 640;
  frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  std::vector<float> programPcm(static_cast<size_t>(960) * 2, 0.2f);

  for (int i = 0; i < 6; ++i) {
    frame.frameNumber = i + 1;
    encoder->submit(frame);
    encoder->submitIsoVideo({makeIsoBgra("capture:cam0", 640, 360, i, 0x70)});
    encoder->submitAudio(programPcm.data(), 960, 2, 48000);
    // The worker submits an EMPTY stem for a video-only capture source; the sink
    // must skip it (no audio stream), never silence-fill an all-silence track.
    corevideo::modules::IsoSourceAudio empty;
    empty.sourceId = "capture:cam0";
    empty.sampleRate = 48000;
    encoder->submitIsoAudio({empty});
  }

  const auto session = encoder->session();
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;
  EXPECT_GT(session.recordingVideoFrameCount, 0);      // program video
  EXPECT_GT(session.recordingAudioPacketCount, 0);     // program audio (not regressed)
  ASSERT_EQ(session.isoStreams.size(), 1u);
  const auto& iso = session.isoStreams[0];
  EXPECT_TRUE(iso.trackOpen) << iso.warning;
  EXPECT_EQ(iso.videoFrameCount, 6);
  EXPECT_EQ(iso.audioSampleCount, 0) << "a pure-video capture ISO must have NO audio track";

  encoder->stopRecording();
  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path dir(session.recordingSessionDir);
  const auto camPath = dir / "ISO-01-Webcam.mp4";
  EXPECT_TRUE(fs::exists(camPath));
  EXPECT_GT(fs::file_size(camPath, ec), 0u);

  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// #551: the async independent ISO writers (the live app path) must report
// framesWritten MID-recording. Only the synchronous path was covered, so a
// status that stayed 0 until finalize slipped through while the files grew.
TEST(EncoderRecordingSession, MediaFoundationIndependentIsoStatusAdvancesMidRecording) {
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-iso-midstatus-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);

  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "iso-midstatus";
  request.targetFolder = targetDir.string();
  request.filenamePrefix = "show";
  request.format = "mp4"; request.quality = "high";
  request.width = 640; request.height = 360; request.fps = 30;
  request.videoCodec = "h264"; request.audioCodec = "aac";
  request.audioBitrateKbps = 128; request.targetBitrateMbps = 8;
  request.isoSources = {{"zoom:1", "Alice", true}};
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  corevideo::modules::ProgramFrame frame;
  frame.width = frame.preview.width = 640; frame.height = frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  encoder->submitIsoVideo({makeIsoI420("zoom:1", 640, 360, 0, 40)});
  bool prepared = false;
  for (int i = 0; i < 500 && !prepared; ++i) {
    const auto s = encoder->session();
    prepared = s.isoStreams.size() == 1 && s.isoStreams[0].trackOpen;
    if (!prepared) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(prepared);
  frame.frameNumber = 1;
  encoder->submit(frame);
  bool started = false;
  for (int i = 0; i < 500 && !started; ++i) {
    started = encoder->session().recordingMuxEpoch100ns > 0;
    if (!started) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(started);

  int64_t sourceFrames = 0;
  for (int tick = 0; tick < 30; ++tick) {
    frame.frameNumber = tick + 2;
    encoder->submit(frame);
    encoder->submitIsoVideo({makeIsoI420("zoom:1", 640, 360, tick, 40)});
    encoder->submitIsoAudio({makeIsoTone("zoom:1", 960, 1, 220.0, sourceFrames)});
    sourceFrames += 960;
    std::this_thread::sleep_for(std::chrono::milliseconds(34));
  }

  // Deliberately NOT stopped: this is the live-recording read.
  int64_t framesMid = 0, bytesMid = 0;
  for (int i = 0; i < 200 && framesMid <= 0; ++i) {
    const auto s = encoder->session();
    ASSERT_EQ(s.isoStreams.size(), 1u);
    framesMid = s.isoStreams[0].videoFrameCount;
    bytesMid = s.isoStreams[0].bytesWritten;
    if (framesMid <= 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GT(framesMid, 0) << "async ISO writer reported framesWritten=0 mid-recording";
  EXPECT_GT(bytesMid, 0) << "async ISO writer reported bytesWritten=0 mid-recording";

  encoder->stopRecording();
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// #1030 (live show 2026-10-23): a Zoom ISO participant left mid-recording. His
// ISO video stopped, the writer kept muxing audio silence, Media Foundation's
// CMFSinkWriter::ThrottleStream blocked that WriteSample forever (no sibling
// video), and the next Start's closeWriters() joined that worker without a
// bound — the recording file-control lane never completed another call.
namespace {
int64_t steady100ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
}

corevideo::modules::RecordingSessionRequest departureRequest(const std::filesystem::path& dir,
                                                             const std::string& id) {
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = id;
  request.targetFolder = dir.string();
  request.filenamePrefix = "show";
  request.format = "mp4"; request.quality = "high";
  request.width = 640; request.height = 360; request.fps = 30;
  request.videoCodec = "h264"; request.audioCodec = "aac";
  request.audioBitrateKbps = 128; request.targetBitrateMbps = 8;
  request.isoSources = {{"zoom:1", "Leaver", true}};
  return request;
}

// Opens the take (ISO prepared, then the shared epoch selected from a Program
// frame stamped after writer readiness; that stamp is returned in `base`).
// Returns false when the environment cannot open the writers.
bool openDepartureTake(corevideo::modules::IEncoderSink& encoder, int64_t& base,
                       corevideo::modules::ProgramFrame& frame) {
  encoder.start({"recording"}, {});
  auto first = makeIsoI420("zoom:1", 640, 360, 0, 40);
  first.timelineTimestamp100ns = steady100ns();
  encoder.submitIsoVideo({first});
  bool prepared = false;
  for (int i = 0; i < 500 && !prepared; ++i) {
    const auto s = encoder.session();
    prepared = s.isoStreams.size() == 1 && s.isoStreams[0].trackOpen;
    if (!prepared) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (!prepared) return false;
  frame.width = frame.preview.width = 640; frame.height = frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  frame.frameNumber = 1;
  base = steady100ns();
  frame.timelineTimestamp100ns = base;
  encoder.submit(frame);
  for (int i = 0; i < 500; ++i) {
    if (encoder.session().recordingMuxEpoch100ns > 0) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

// Program's mix for one 20 ms tick. Without it the Program file's audio track
// stays empty.
void submitProgramTick(corevideo::modules::IEncoderSink& encoder, int64_t at) {
  static const std::vector<float> pcm(static_cast<size_t>(960) * 2, 0.05f);
  encoder.submitAudioAt(pcm.data(), 960, 2, 48000, at);
}

// One second of a live participant (video + tone every 20 ms tick), then
// `silentTicks` audio-only ticks with NO video: the participant has left. The
// timeline runs ahead of the wall clock so 30 s of departure costs ~1.5 s.
void driveDeparture(corevideo::modules::IEncoderSink& encoder, int64_t base,
                    corevideo::modules::ProgramFrame& frame, int silentTicks, bool markDeparted,
                    const std::function<void()>& afterLivePhase = {}) {
  constexpr int kLiveTicks = 50;
  constexpr int64_t kTick100ns = 200'000;  // 20 ms
  int64_t sourceFrames = 0;
  for (int tick = 1; tick <= kLiveTicks; ++tick) {
    const int64_t at = base + tick * kTick100ns;
    frame.frameNumber = tick + 1;
    frame.timelineTimestamp100ns = at;
    encoder.submit(frame);
    submitProgramTick(encoder, at);
    auto video = makeIsoI420("zoom:1", 640, 360, tick, 40);
    video.timelineTimestamp100ns = at;
    encoder.submitIsoVideo({video});
    auto tone = makeIsoTone("zoom:1", 960, 1, 220.0, sourceFrames);
    tone.timelineTimestamp100ns = at;
    encoder.submitIsoAudio({tone});
    sourceFrames += 960;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (afterLivePhase) afterLivePhase();
  for (int tick = kLiveTicks + 1; tick <= kLiveTicks + silentTicks; ++tick) {
    corevideo::modules::IsoSourceAudio silent;  // the core's empty tick: no PCM
    silent.sourceId = "zoom:1";
    silent.sampleRate = 48000;
    silent.timelineTimestamp100ns = base + tick * kTick100ns;
    silent.departed = markDeparted;
    encoder.submitIsoAudio({silent});
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// Waits until the ISO's file worker has drained, then returns the on-disk
// size of its fragmented MP4 (fragments are written as the sink emits them).
uint64_t drainedIsoFileBytes(corevideo::modules::IEncoderSink& encoder) {
  std::string path;
  for (int i = 0; i < 500; ++i) {
    const auto s = encoder.session();
    if (s.isoStreams.size() == 1 && s.isoStreams[0].queuedAudioPackets == 0 &&
        s.isoStreams[0].queuedVideoFrames == 0) { path = s.isoStreams[0].path; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  // Give the fragment writer (>= 1 s fragments of media time) its moment.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::error_code ec;
  const auto size = path.empty() ? 0 : std::filesystem::file_size(path, ec);
  return ec ? 0 : static_cast<uint64_t>(size);
}

int64_t elapsedMs(std::chrono::steady_clock::time_point begin) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
}
}  // namespace

// Part 1 (MF_SINK_WRITER_DISABLE_THROTTLING) + part 3 (bounded close): an ISO
// whose video stops while its audio keeps arriving must still close and
// finalize promptly, never by abandonment. Red before the fix: the silence
// writes blocked in ThrottleStream and Stop hung (or, with only the bounded
// join, the writer was abandoned and the file never finalized).
TEST(EncoderRecordingSession, MediaFoundationIsoWhoseVideoStopsWhileAudioContinuesClosesWithinBound) {
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-iso-video-stops-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  encoder->configureRecording(departureRequest(targetDir, "iso-video-stops"));
  corevideo::modules::ProgramFrame frame;
  int64_t base = 0;
  ASSERT_TRUE(openDepartureTake(*encoder, base, frame));

  uint64_t bytesAtDeparture = 0;
  driveDeparture(*encoder, base, frame, 1500, /*markDeparted=*/false,
                 [&] { bytesAtDeparture = drainedIsoFileBytes(*encoder); });
  // Let the file worker reach the silence; a throttled writer stops here.
  const uint64_t bytesAfterSilence = drainedIsoFileBytes(*encoder);
  // Blocker 2 of the #1030 review: with throttling off nothing blocks audio
  // that runs ahead of stopped video, so prove it is not merely accumulating
  // inside the sink writer: 30 s of AAC (128 kbps nominal) must reach disk as
  // audio-only fragments BEFORE Stop, not appear only at Finalize.
  std::printf("[iso-departure-growth] bytes_at_departure=%llu bytes_after_30s_silence=%llu growth=%llu\n",
              static_cast<unsigned long long>(bytesAtDeparture),
              static_cast<unsigned long long>(bytesAfterSilence),
              static_cast<unsigned long long>(bytesAfterSilence - (std::min)(bytesAfterSilence, bytesAtDeparture)));
  EXPECT_GT(bytesAtDeparture, 0u);
  EXPECT_GT(bytesAfterSilence, bytesAtDeparture + 100'000)
      << "audio after the video stopped did not reach disk; the sink writer is holding it";

  // The camera comes back after the gap: frames stamped after the held
  // frames are accepted (no dropped-video warning) and muxed.
  constexpr int64_t kTick = 200'000;
  for (int tick = 1551; tick <= 1560; ++tick) {
    const int64_t at = base + tick * kTick;
    auto video = makeIsoI420("zoom:1", 640, 360, tick, 40);
    video.timelineTimestamp100ns = at;
    encoder->submitIsoVideo({video});
    auto tone = makeIsoTone("zoom:1", 960, 1, 220.0, tick * 960LL);
    tone.timelineTimestamp100ns = at;
    encoder->submitIsoAudio({tone});
  }
  (void)drainedIsoFileBytes(*encoder);

  const auto stopBegin = std::chrono::steady_clock::now();
  encoder->stopRecording();
  const auto stopMs = elapsedMs(stopBegin);
  EXPECT_LT(stopMs, 3500) << "closing a session whose ISO video stopped must not wait out the join bound";

  const auto s = encoder->session();
  ASSERT_EQ(s.isoStreams.size(), 1u);
  EXPECT_EQ(s.isoStreams[0].warning.find("abandoned"), std::string::npos) << s.isoStreams[0].warning;
  EXPECT_EQ(s.recordingError.find("abandoned"), std::string::npos) << s.recordingError;
  EXPECT_GT(s.isoStreams[0].bytesWritten, 0);
  // The scenario really reached the writer: ~30 s of silence after one second
  // of real audio was muxed, ahead of a video track that had stopped.
  EXPECT_GT(s.isoStreams[0].audioSampleCount, 48000LL * 20);
  EXPECT_EQ(s.isoStreams[0].warning.find("dropped video"), std::string::npos) << s.isoStreams[0].warning;
  EXPECT_GE(s.isoStreams[0].videoFrameCount, 60) << "resumed camera frames must be muxed after the stall";
  // The stall is visible in the snapshot: about one held picture per second.
  EXPECT_GE(s.isoStreams[0].heldVideoFrameCount, 25);
  EXPECT_LE(s.isoStreams[0].heldVideoFrameCount, 31);
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// #1030 re-review: the camera returns with a frame stamped BEHIND the last
// held video frame. While video is stalled the writer holds the last picture
// about once per second of media (triggered 1.5 s behind, placed 0.5 s
// behind the audio), so after a silent run ending at A the last hold lies
// within [A - 1.56 s, A - 0.5 s]; a frame at A - 1.8 s is therefore at least
// 0.24 s behind it (and after the last real
// frame at ~1 s). Pinned behaviour: the late frame is muxed just after that
// hold (never dropped, PTS strictly monotonic) and the resumed camera lands on
// its own capture times, so A/V sync holds. This test is what rejected the
// first design (IMFSinkWriter::SendStreamTick): the fMP4 sink lays video out
// by accumulated sample durations and the tick collapsed the 28 s gap, so the
// resumed frames muxed at ~2.8 s against audio at 31 s (monotonic, wrong).
TEST(EncoderRecordingSession, MediaFoundationIsoFrameStampedBehindTheLastHeldFrame) {
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-iso-behind-tick-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  encoder->configureRecording(departureRequest(targetDir, "iso-behind-tick"));
  corevideo::modules::ProgramFrame frame;
  int64_t base = 0;
  ASSERT_TRUE(openDepartureTake(*encoder, base, frame));

  driveDeparture(*encoder, base, frame, 1500, /*markDeparted=*/false);
  (void)drainedIsoFileBytes(*encoder);  // the holds have been written by now
  constexpr int64_t kTick = 200'000;
  const int64_t audioEnd = base + 1550 * kTick;  // A = 31.0 s of media
  // The returning camera's first frame, behind the last held frame.
  auto late = makeIsoI420("zoom:1", 640, 360, 5000, 40);
  late.timelineTimestamp100ns = audioEnd - 18'000'000;
  encoder->submitIsoVideo({late});
  // #1143: this is a timestamp-placement test, not an overload drill. The late
  // picture plus ten resumed pictures exceeds the ten-picture FIFO if its
  // owner is still writing audio. Observe completion (not merely dequeue)
  // before submitting the next burst. Keep the exact final loss assertions.
  bool lateCompleted = false;
  const auto lateDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    const auto progress = encoder->session();
    if (progress.isoStreams.size() == 1) {
      const auto& track = progress.isoStreams[0];
      // #1656: 53, not 52: the take's first ISO frame (the preparation trigger, stamped
      // before the epoch) is now queued and completes as a trimmed pre-epoch item.
      lateCompleted = track.writeQueue.completed == 53 && track.videoFramesPlacedAtHold == 1;
      if (lateCompleted || track.writeQueue.dropped != 0) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } while (std::chrono::steady_clock::now() < lateDeadline);
  // One arming submission + 50 live pictures + one late picture completed.
  ASSERT_TRUE(lateCompleted) << "late picture did not complete at the held boundary";
  // Then the camera runs normally again with its audio.
  for (int i = 1; i <= 10; ++i) {
    const int64_t at = audioEnd + i * kTick;
    auto video = makeIsoI420("zoom:1", 640, 360, 5000 + i, 40);
    video.timelineTimestamp100ns = at;
    encoder->submitIsoVideo({video});
    auto tone = makeIsoTone("zoom:1", 960, 1, 220.0, (1550 + i) * 960LL);
    tone.timelineTimestamp100ns = at;
    encoder->submitIsoAudio({tone});
  }
  (void)drainedIsoFileBytes(*encoder);
  encoder->stopRecording();

  const auto s = encoder->session();
  ASSERT_EQ(s.isoStreams.size(), 1u);
  const auto& iso = s.isoStreams[0];
  const fs::path path = iso.path;
  Microsoft::WRL::ComPtr<IMFSourceReader> reader;
  ASSERT_TRUE(SUCCEEDED(MFCreateSourceReaderFromURL(path.wstring().c_str(), nullptr, &reader)));
  std::vector<LONGLONG> pts;
  for (;;) {
    DWORD flags = 0; LONGLONG at = 0;
    Microsoft::WRL::ComPtr<IMFSample> sample;
    ASSERT_TRUE(SUCCEEDED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &at, &sample)));
    if (sample) pts.push_back(at);
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
  }
  PROPVARIANT duration; PropVariantInit(&duration);
  ASSERT_TRUE(SUCCEEDED(reader->GetPresentationAttribute(
      static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration)));
  const auto fileDuration100ns = static_cast<int64_t>(duration.uhVal.QuadPart);
  PropVariantClear(&duration);
  bool monotonic = true;
  for (size_t i = 1; i < pts.size(); ++i) {
    if (pts[i] <= pts[i - 1]) {
      monotonic = false;
      std::printf("[iso-behind-tick] non-monotonic at %zu: %lld then %lld%c", i,
                  static_cast<long long>(pts[i - 1]), static_cast<long long>(pts[i]), 10);
    }
  }
  const auto latePts = audioEnd - 18'000'000 - base;
  // The last hold lies in [A - 1.56 s, A - 0.5 s]; the late frame takes its slot.
  const bool lateMuxed = std::any_of(pts.begin(), pts.end(),
      [&](LONGLONG at) { return at >= latePts && at <= latePts + 13'200'000; });
  std::printf("[iso-behind-tick] samples=%zu framesWritten=%lld late_muxed=%d monotonic=%d last_pts=%.3f "
              "file_duration=%.3f warning='%s'\n",
              pts.size(), static_cast<long long>(iso.videoFrameCount), lateMuxed ? 1 : 0, monotonic ? 1 : 0,
              pts.empty() ? -1.0 : pts.back() / 1e7, fileDuration100ns / 1e7, iso.warning.c_str());

  // Pinned behaviour (measured on the dev box, see iso-recording.md #1030):
  EXPECT_TRUE(monotonic) << "video PTS in the file went backwards";
  EXPECT_TRUE(lateMuxed) << "the frame stamped behind the held frame was not muxed after it";
  // A/V sync after the gap: the resumed frames sit on their capture times.
  const auto nearest = [&](int64_t want) {
    int64_t best = (std::numeric_limits<int64_t>::max)();
    for (const auto at : pts) best = (std::min)(best, std::abs(static_cast<int64_t>(at) - want));
    return best;
  };
  // Within one 30 fps frame (the VFR writer's existing placement is 20 ms
  // early here with or without a stall); the defect this guards was 28 s.
  EXPECT_LE(nearest(audioEnd - base + kTick), 333'333) << "the first resumed frame is not at its capture time";
  EXPECT_LE(nearest(audioEnd - base + 10 * kTick), 333'333) << "the last resumed frame is not at its capture time";
  EXPECT_NEAR(static_cast<double>(pts.back()), static_cast<double>(audioEnd - base + 10 * kTick), 333'333.0)
      << "the timeline after the gap is wrong (gap collapsed?)";
  // The stall itself was filled by held pictures, about one per second, and
  // the snapshot counts exactly the held pictures that are in the file (the
  // one the late frame replaced is not counted) for the outputs-drill judge.
  EXPECT_GE(pts.size(), 61u + 25u) << "no held frames bridged the 30 s video stall";
  EXPECT_EQ(static_cast<size_t>(iso.heldVideoFrameCount), pts.size() - 61u);
  EXPECT_EQ(iso.videoFramesPlacedAtHold, 1);
  EXPECT_EQ(iso.writeQueue.dropped, 0u);
  EXPECT_EQ(iso.writeQueue.startupDropped, 0u);
  EXPECT_EQ(iso.warning.find("dropped video"), std::string::npos) << iso.warning;
  EXPECT_EQ(iso.videoFrameCount, 61) << "50 live + the late frame + 10 resumed";
  // The file still finalizes to its real end: A + 0.2 s of resumed media.
  EXPECT_GE(fileDuration100ns, audioEnd - base + 1'900'000);
  EXPECT_LE(fileDuration100ns, audioEnd - base + 3'000'000);
  reader.Reset(); encoder.reset();
  if (monotonic && lateMuxed) fs::remove_all(targetDir, ec);
}

// Part 2: once the core marks the participant departed, the stem is no
// longer silence-filled, so the file ends at the departure (its real
// duration) instead of growing with silence until Stop.
TEST(EncoderRecordingSession, MediaFoundationDepartedIsoParticipantIsNotSilenceFilled) {
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-iso-departed-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  encoder->configureRecording(departureRequest(targetDir, "iso-departed"));
  corevideo::modules::ProgramFrame frame;
  int64_t base = 0;
  ASSERT_TRUE(openDepartureTake(*encoder, base, frame));

  driveDeparture(*encoder, base, frame, 1500, /*markDeparted=*/true);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const auto stopBegin = std::chrono::steady_clock::now();
  encoder->stopRecording();
  EXPECT_LT(elapsedMs(stopBegin), 3500);

  const auto s = encoder->session();
  ASSERT_EQ(s.isoStreams.size(), 1u);
  EXPECT_EQ(s.isoStreams[0].warning.find("abandoned"), std::string::npos) << s.isoStreams[0].warning;
  EXPECT_GT(s.isoStreams[0].audioSampleCount, 0);
  // One second of real audio (plus the close-time tail reconcile to the last
  // video frame), never the 30 s of post-departure silence.
  EXPECT_LT(s.isoStreams[0].audioSampleCount, 48000LL * 3) << "departed stem kept growing with silence";
  EXPECT_EQ(s.isoStreams[0].heldVideoFrameCount, 0) << "no audio after departure, so nothing to hold for";
  EXPECT_GT(s.isoStreams[0].bytesWritten, 0);
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

// Part 3 through the real sink: an ISO writer that does not return within the
// join bound is abandoned, Stop returns inside the bound, the operator is told
// which file, the lane serves the next take, and the late writer finalizes
// and is released without crashing. The stall is the existing headless QA
// seam (RecordingWriteStallQa), held longer than the test's join bound.
TEST(EncoderRecordingSession, MediaFoundationStopAbandonsAnIsoWriterThatMissesTheJoinBound) {
  struct ScopedEnv {
    const char* name;
    ScopedEnv(const char* n, const char* v) : name(n) { ::SetEnvironmentVariableA(n, v); _putenv_s(n, v); }
    ~ScopedEnv() { ::SetEnvironmentVariableA(name, nullptr); _putenv_s(name, ""); }
  };
  // Long enough for Program's own finalize, far shorter than the ISO stall.
  const ScopedEnv bound("COREVIDEO_RECORDING_TRACK_JOIN_BOUND_MS", "3000");
  const ScopedEnv source("COREVIDEO_QA_RECORDING_STALL_SOURCE", "zoom:1");
  const ScopedEnv stall("COREVIDEO_QA_RECORDING_STALL_MS", "8000");
  const ScopedEnv after("COREVIDEO_QA_RECORDING_STALL_AFTER_FRAMES", "30");
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-iso-abandon-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  encoder->configureRecording(departureRequest(targetDir, "iso-abandon"));
  corevideo::modules::ProgramFrame frame;
  int64_t base = 0;
  ASSERT_TRUE(openDepartureTake(*encoder, base, frame));

  int64_t sourceFrames = 0;
  for (int tick = 1; tick <= 45; ++tick) {
    frame.frameNumber = tick + 1;
    frame.timelineTimestamp100ns = steady100ns();
    encoder->submit(frame);
    submitProgramTick(*encoder, frame.timelineTimestamp100ns);
    auto video = makeIsoI420("zoom:1", 640, 360, tick, 40);
    video.timelineTimestamp100ns = frame.timelineTimestamp100ns;
    encoder->submitIsoVideo({video});
    auto tone = makeIsoTone("zoom:1", 960, 1, 220.0, sourceFrames);
    tone.timelineTimestamp100ns = frame.timelineTimestamp100ns;
    encoder->submitIsoAudio({tone});
    sourceFrames += 960;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  // The ISO writer is now inside its 2 s stall (it began at written frame 30).
  const auto stopBegin = std::chrono::steady_clock::now();
  encoder->stopRecording();
  const auto stopMs = elapsedMs(stopBegin);
  EXPECT_LT(stopMs, 4500) << "Stop must return at the join bound, not wait out the blocked writer";
  const auto stopped = encoder->session();
  ASSERT_EQ(stopped.isoStreams.size(), 1u);
  EXPECT_NE(stopped.isoStreams[0].warning.find("abandoned"), std::string::npos) << stopped.isoStreams[0].warning;
  EXPECT_NE(stopped.recordingError.find("Leaver"), std::string::npos) << stopped.recordingError;

  // The file-control lane is free: a Program-only take starts and stops.
  auto next = departureRequest(targetDir, "after-abandon");
  next.isoSources.clear();
  encoder->configureRecording(next);
  const auto nextBegin = std::chrono::steady_clock::now();
  bool started = true;
  try { encoder->start({"recording"}, {}); } catch (...) { started = false; }
  ASSERT_TRUE(started) << "only the ISO was abandoned; Program must accept the next take";
  for (int tick = 0; tick < 10; ++tick) {
    frame.frameNumber = 100 + tick;
    frame.timelineTimestamp100ns = steady100ns();
    encoder->submit(frame);
    submitProgramTick(*encoder, frame.timelineTimestamp100ns);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  encoder->stopRecording();
  EXPECT_LT(elapsedMs(nextBegin), 5000);
  EXPECT_TRUE(encoder->session().isoStreams.empty());

  // The stalled write returns; the abandoned worker finalizes late and exits.
  std::this_thread::sleep_for(std::chrono::milliseconds(8000));
  encoder.reset();  // reaps the exited writer; must not crash or hang
  fs::remove_all(targetDir, ec);
}

namespace {
struct ScopedQaEnv {
  const char* name;
  ScopedQaEnv(const char* n, const char* v) : name(n) { ::SetEnvironmentVariableA(n, v); _putenv_s(n, v); }
  ~ScopedQaEnv() { ::SetEnvironmentVariableA(name, nullptr); _putenv_s(name, ""); }
};

// These tests are compiled only into a build WITH the Media Foundation
// recorder (Windows dev adapters; CI's stub core does not compile them), so a
// sink that cannot be created there is a failure, said loudly, never a skip.
[[noreturn]] void missingMediaFoundation(const char* test) {
  std::fprintf(stderr, "MISSING_EVIDENCE: %s did not run: the Media Foundation recording sink is unavailable\n", test);
  throw std::runtime_error(std::string(test) + ": the Media Foundation recording sink is unavailable in a build "
                           "compiled with it");
}

struct ShortIsoTake {
  bool ran = false;
  corevideo::modules::OutputSession session;
  int64_t stopMs = 0;
  // From the finalized ISO file: the end (pts + duration) of its last audio
  // and video samples, read back with a source reader. -1 when unread.
  int64_t fileAudioEnd100ns = -1, fileVideoEnd100ns = -1;
};

int64_t streamEnd100ns(IMFSourceReader* reader, DWORD stream) {
  int64_t end = -1;
  for (;;) {
    DWORD flags = 0;
    LONGLONG at = 0;
    Microsoft::WRL::ComPtr<IMFSample> sample;
    if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, &at, &sample))) return -1;
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    if (!sample) continue;
    LONGLONG duration = 0;
    (void)sample->GetSampleDuration(&duration);
    end = (std::max)(end, static_cast<int64_t>(at + duration));
  }
  return end;
}

// One ISO take ("Leaver") of `ticks` 20 ms ticks, then Stop; the ISO file is
// read back before the folder is removed. Ticks run on the timeline, so the
// take does not depend on the wall clock beyond the sleeps that pace it.
ShortIsoTake recordShortIsoTake(const std::string& id, int ticks, int fastTicksAfter = 1 << 30) {
  ShortIsoTake result;
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return result;
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-" + id + "-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  encoder->configureRecording(departureRequest(targetDir, id));
  corevideo::modules::ProgramFrame frame;
  int64_t base = 0;
  // Only a missing sink leaves `ran` false. A take that does not open (the ISO
  // writer not ready in 5 s, no mux epoch) is a product failure, never a skip.
  if (!openDepartureTake(*encoder, base, frame))
    throw std::runtime_error(id + ": the ISO take did not open (writer not ready, or no shared mux epoch)");
  result.ran = true;
  int64_t sourceFrames = 0;
  for (int tick = 1; tick <= ticks; ++tick) {
    frame.frameNumber = tick + 1;
    frame.timelineTimestamp100ns = base + tick * 200'000LL;
    encoder->submit(frame);
    submitProgramTick(*encoder, frame.timelineTimestamp100ns);
    auto video = makeIsoI420("zoom:1", 640, 360, tick, 40);
    video.timelineTimestamp100ns = frame.timelineTimestamp100ns;
    encoder->submitIsoVideo({video});
    auto tone = makeIsoTone("zoom:1", 960, 1, 220.0, sourceFrames);
    tone.timelineTimestamp100ns = frame.timelineTimestamp100ns;
    encoder->submitIsoAudio({tone});
    sourceFrames += 960;
    std::this_thread::sleep_for(std::chrono::milliseconds(tick < fastTicksAfter ? 20 : 2));
  }
  const auto stopBegin = std::chrono::steady_clock::now();
  encoder->stopRecording();
  result.stopMs = elapsedMs(stopBegin);
  result.session = encoder->session();
  // A direct sink must never be destroyed under an abandoned Program writer's
  // live thread (AsyncEncoderSink leaks it in that case; so does the test).
  if (encoder->mustOutliveTeardown()) (void)encoder.release();
  encoder.reset();
  if (result.session.isoStreams.size() == 1) {
    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    const std::wstring path = fs::path(result.session.isoStreams[0].path).wstring();
    if (SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader))) {
      result.fileAudioEnd100ns = streamEnd100ns(reader.Get(), MF_SOURCE_READER_FIRST_AUDIO_STREAM);
      reader.Reset();
    }
    if (SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)))
      result.fileVideoEnd100ns = streamEnd100ns(reader.Get(), MF_SOURCE_READER_FIRST_VIDEO_STREAM);
  }
  fs::remove_all(targetDir, ec);
  return result;
}
}  // namespace

// #1636: under CPU starvation a healthy writer can need longer than the join
// bound to work through what it already accepted. Stop used to abandon it at
// the bound (Program and seven ISOs on a saturated box), leaving files to
// finish late, or never in a process that exits. The bound now applies to a
// writer that makes NO progress: a slow one is waited for, and every frame it
// accepted reaches a finalized file. Each ISO write is made slower than real
// time (the QA seam), so the writer is still draining its queue at Stop. The
// verdict is the file's content, not a wall-clock measurement.
TEST(EncoderRecordingSession, MediaFoundationStopWaitsForASlowIsoWriterThatKeepsProgressing) {
  const ScopedQaEnv bound("COREVIDEO_RECORDING_TRACK_JOIN_BOUND_MS", "1500");
  const ScopedQaEnv source("COREVIDEO_QA_RECORDING_STALL_SOURCE", "zoom:1");
  const ScopedQaEnv slow("COREVIDEO_QA_RECORDING_SLOW_WRITE_MS", "400");
  const ScopedQaEnv after("COREVIDEO_QA_RECORDING_STALL_AFTER_FRAMES", "30");
  constexpr int kTicks = 38;  // 30 paced, then 8 queued behind the 400 ms writes (3.2 s of work)
  const auto take = recordShortIsoTake("iso-slow", kTicks, 30);
  if (!take.ran) return missingMediaFoundation("MediaFoundationStopWaitsForASlowIsoWriterThatKeepsProgressing");
  const auto& s = take.session;
  ASSERT_EQ(s.isoStreams.size(), 1u);
  const auto& iso = s.isoStreams[0];
  EXPECT_EQ(s.recordingError.find("abandoned"), std::string::npos) << s.recordingError;
  EXPECT_TRUE(iso.warning.empty()) << iso.warning;
  EXPECT_EQ(iso.droppedVideoFrames, 0);
  EXPECT_EQ(iso.videoFrameCount, kTicks) << "every accepted frame reaches the finalized file";
  EXPECT_GT(iso.audioSampleCount, 0);
  EXPECT_GT(iso.bytesWritten, 0);
  EXPECT_LT(take.stopMs, 60000) << "the close ceiling";
}

// #1636: a writer that keeps working is still given up on at the close
// ceiling, loudly, and the message says what happened: it was working, and its
// queued items were discarded. It never claims the writer stopped responding.
TEST(EncoderRecordingSession, MediaFoundationCloseCeilingAbandonsAWriterThatIsStillWorking) {
  const ScopedQaEnv bound("COREVIDEO_RECORDING_TRACK_JOIN_BOUND_MS", "5000");
  const ScopedQaEnv ceiling("COREVIDEO_RECORDING_TRACK_FINALIZE_CEILING_MS", "1000");
  const ScopedQaEnv source("COREVIDEO_QA_RECORDING_STALL_SOURCE", "zoom:1");
  const ScopedQaEnv slow("COREVIDEO_QA_RECORDING_SLOW_WRITE_MS", "400");
  const ScopedQaEnv after("COREVIDEO_QA_RECORDING_STALL_AFTER_FRAMES", "30");
  const auto take = recordShortIsoTake("iso-ceiling", 38, 30);
  if (!take.ran) return missingMediaFoundation("MediaFoundationCloseCeilingAbandonsAWriterThatIsStillWorking");
  const auto& s = take.session;
  ASSERT_EQ(s.isoStreams.size(), 1u);
  EXPECT_NE(s.recordingError.find("was still working when the 1 s close limit passed"), std::string::npos)
      << s.recordingError;
  EXPECT_NE(s.recordingError.find("queued items were discarded"), std::string::npos) << s.recordingError;
  EXPECT_EQ(s.recordingError.find("stopped responding"), std::string::npos) << s.recordingError;
  EXPECT_LT(take.stopMs, 5000) << "abandoned at the 1 s ceiling, not at the 5 s no-progress bound";
}

// #1636 review: the Finalize drain is done when the last processed timestamp
// reaches the last received one. Earlier rules (zero queued bytes; processed
// count >= received) were never met on some healthy drains, so the close sat
// out the drain's stall bound with no progress to show. The writer reports
// whether its drain completed or ended on the stall bound.
TEST(EncoderRecordingSession, MediaFoundationHealthyCloseDoesNotWaitOutTheDrainStallBound) {
  const auto take = recordShortIsoTake("iso-healthy-close", 30);
  if (!take.ran) return missingMediaFoundation("MediaFoundationHealthyCloseDoesNotWaitOutTheDrainStallBound");
  ASSERT_EQ(take.session.isoStreams.size(), 1u);
  EXPECT_TRUE(take.session.isoStreams[0].warning.empty()) << take.session.isoStreams[0].warning;
  EXPECT_EQ(take.session.isoStreams[0].videoFrameCount, 30);
  EXPECT_FALSE(take.session.isoStreams[0].finalizeDrainStalled)
      << "a healthy ISO close ended its encoder drain on the stall bound instead of completing it";
}

// #1636: under heavy load Media Foundation refused an ISO's audio sample with
// MF_E_INVALIDTYPE, the writer dropped it and every later sample on that
// stream, and the take reported only an ISO warning (0.04 s of 3.2 s kept).
// Two refusals here: the plain retry is refused too, so the stream's PCM type
// is re-applied and the SAME sample written again. The ISO keeps all of its
// submitted audio, the recovery is counted, and the file's audio ends within
// one AAC frame of where an unrefused take's does relative to its video (the
// restarted encoder discards the part of a frame it had buffered: 13 ms here). (Every AAC file's audio runs ~40 ms past its video,
// the encoder's priming; an unrefused take of the same media is the baseline.)
TEST(EncoderRecordingSession, MediaFoundationIsoAudioTypeRefusalIsRenegotiatedWithoutLoss) {
  // The same take with no refusal: its audio-past-video offset is the baseline.
  const auto baseline = recordShortIsoTake("iso-audio-baseline", 40);
  if (!baseline.ran) return missingMediaFoundation("MediaFoundationIsoAudioTypeRefusalIsRenegotiatedWithoutLoss");
  ShortIsoTake take;
  {
    const ScopedQaEnv source("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_SOURCE", "zoom:1");
    const ScopedQaEnv count("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_COUNT", "2");
    // Mid-stream, after the encoder has taken input: that is when a restart
    // adds its packet.
    const ScopedQaEnv after("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_AFTER", "10");
    take = recordShortIsoTake("iso-audio-refused-twice", 40);
  }
  ASSERT_TRUE(take.ran);
  const auto& s = take.session;
  ASSERT_EQ(s.isoStreams.size(), 1u);
  const auto& iso = s.isoStreams[0];
  EXPECT_TRUE(iso.warning.empty()) << iso.warning;
  EXPECT_EQ(s.recordingError.find("lost audio"), std::string::npos) << s.recordingError;
  EXPECT_GE(iso.audioSampleCount, 40 * 960) << "every submitted audio sample reaches the file";
  EXPECT_EQ(iso.videoFrameCount, 40);
  EXPECT_EQ(iso.audioEncoderRestarts, 1);  // the plain retry was refused too
  EXPECT_EQ(iso.audioTypeRetries, 0);
  ASSERT_GT(take.fileAudioEnd100ns, 0);
  ASSERT_GT(take.fileVideoEnd100ns, 0);
  ASSERT_TRUE(baseline.ran);
  ASSERT_EQ(baseline.session.isoStreams.size(), 1u);
  EXPECT_EQ(baseline.session.isoStreams[0].audioEncoderRestarts, 0);
  EXPECT_EQ(baseline.session.isoStreams[0].audioTypeRetries, 0);
  ASSERT_GT(baseline.fileAudioEnd100ns, 0);
  ASSERT_GT(baseline.fileVideoEnd100ns, 0);
  const auto refusedOffset = take.fileAudioEnd100ns - take.fileVideoEnd100ns;
  const auto baselineOffset = baseline.fileAudioEnd100ns - baseline.fileVideoEnd100ns;
  // A restart discards at most the part of one AAC frame (21.3 ms) the
  // encoder had buffered; the tracks never drift further than that.
  EXPECT_LE(std::llabs(refusedOffset - baselineOffset), 213'334)
      << "audio-past-video " << refusedOffset << " with the recovery against " << baselineOffset << " without";
  // The same for a refusal of the very first packet (an encoder restarted
  // before it has taken any input).
  ShortIsoTake atStart;
  {
    const ScopedQaEnv source("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_SOURCE", "zoom:1");
    const ScopedQaEnv count("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_COUNT", "2");
    atStart = recordShortIsoTake("iso-audio-refused-at-start", 40);
  }
  ASSERT_TRUE(atStart.ran);
  ASSERT_EQ(atStart.session.isoStreams.size(), 1u);
  EXPECT_EQ(atStart.session.isoStreams[0].audioEncoderRestarts, 1);
  ASSERT_GT(atStart.fileAudioEnd100ns, 0);
  const auto atStartOffset = atStart.fileAudioEnd100ns - atStart.fileVideoEnd100ns;
  EXPECT_LE(std::llabs(atStartOffset - baselineOffset), 213'334)
      << "audio-past-video " << atStartOffset << " after a first-packet recovery against " << baselineOffset;
}

// When the stream stays refused, the loss is a named error on the take, never
// only a per-ISO warning, and the file still finalizes with its video.
TEST(EncoderRecordingSession, MediaFoundationIsoAudioThatStaysRefusedIsALoudTakeError) {
  const ScopedQaEnv source("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_SOURCE", "zoom:1");
  const ScopedQaEnv count("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_COUNT", "1000000");
  const auto take = recordShortIsoTake("iso-audio-refused", 30);
  if (!take.ran) return missingMediaFoundation("MediaFoundationIsoAudioThatStaysRefusedIsALoudTakeError");
  const auto& s = take.session;
  ASSERT_EQ(s.isoStreams.size(), 1u);
  const auto& iso = s.isoStreams[0];
  EXPECT_NE(iso.warning.find("dropped audio"), std::string::npos) << iso.warning;
  EXPECT_NE(s.recordingError.find("ISO Leaver lost audio"), std::string::npos) << s.recordingError;
  EXPECT_EQ(iso.audioSampleCount, 0);
  EXPECT_EQ(iso.audioEncoderRestarts, 0);
  EXPECT_EQ(iso.audioTypeRetries, 0);
  EXPECT_EQ(iso.videoFrameCount, 30);
  EXPECT_GT(iso.bytesWritten, 0);
}

// #1636 review: a sink destroyed during a take (never stopped) releases its
// recording hold, so the capacity probe is allowed again; and a later take's
// hold is its own (see EncoderCapacityCache.ALateReleaseOfAnOldTakeNeverEndsANewTakesHold).
TEST(EncoderRecordingSession, MediaFoundationSinkDestroyedMidTakeReleasesItsRecordingHold) {
  auto& cache = corevideo::modules::EncoderCapacityCache::instance();
  cache.setRecordingActive(false);
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return missingMediaFoundation("MediaFoundationSinkDestroyedMidTakeReleasesItsRecordingHold");
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() / ("corevideo-destroy-mid-take-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  auto request = departureRequest(targetDir, "destroy-mid-take");
  request.isoSources.clear();
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  EXPECT_TRUE(cache.recordingActive());
  encoder.reset();  // never stopped
  EXPECT_FALSE(cache.recordingActive()) << "a destroyed sink left the probe disabled";
  fs::remove_all(targetDir, ec);
}

// Part 3, Program side: a Program writer that misses the join bound is
// abandoned too. Its state still belongs to that thread, so the next Start is
// refused with a named error (never a hang, never a reopen under the live
// thread); once the late write returns and Program finalizes, recording works
// again without a core restart.
TEST(EncoderRecordingSession, MediaFoundationAbandonedProgramWriterRefusesThenRecovers) {
  struct ScopedEnv {
    const char* name;
    ScopedEnv(const char* n, const char* v) : name(n) { ::SetEnvironmentVariableA(n, v); _putenv_s(n, v); }
    ~ScopedEnv() { ::SetEnvironmentVariableA(name, nullptr); _putenv_s(name, ""); }
  };
  // Above Program's normal finalize, below the stall.
  const ScopedEnv bound("COREVIDEO_RECORDING_TRACK_JOIN_BOUND_MS", "3000");
  const ScopedEnv source("COREVIDEO_QA_RECORDING_STALL_SOURCE", "program");
  const ScopedEnv stall("COREVIDEO_QA_RECORDING_STALL_MS", "6000");
  const ScopedEnv after("COREVIDEO_QA_RECORDING_STALL_AFTER_FRAMES", "30");
  const corevideo::testing::ForcedEncoderCapacity capacity(8);
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;  // Media Foundation unavailable.
  encoder->enableIndependentIsoWriters();
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto targetDir = fs::temp_directory_path() /
      ("corevideo-program-abandon-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(targetDir, ec);
  auto request = departureRequest(targetDir, "program-abandon");
  request.isoSources.clear();
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});
  corevideo::modules::ProgramFrame frame;
  frame.width = frame.preview.width = 640; frame.height = frame.preview.height = 360;
  frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x40);
  for (int tick = 1; tick <= 40; ++tick) {
    frame.frameNumber = tick;
    frame.timelineTimestamp100ns = steady100ns();
    encoder->submit(frame);
    submitProgramTick(*encoder, frame.timelineTimestamp100ns);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  // Program's worker is now inside its 2 s stall (it began at frame 30).
  const auto stopBegin = std::chrono::steady_clock::now();
  encoder->stopRecording();
  EXPECT_LT(elapsedMs(stopBegin), 4000) << "Stop must return at the join bound";
  EXPECT_NE(encoder->session().recordingError.find("abandoned"), std::string::npos)
      << encoder->session().recordingError;

  bool refused = false;
  try { encoder->start({"recording"}, {}); }
  catch (const std::exception& ex) {
    refused = std::string(ex.what()).find("restart the media core") != std::string::npos;
  }
  EXPECT_TRUE(refused) << "a new take must be refused while the abandoned Program writer still runs";

  // The stall ends; Program finalizes late and the sink recovers on its own.
  std::this_thread::sleep_for(std::chrono::milliseconds(7000));
  // The late finalize settles the take: "stopped", and it says what happened.
  const auto settled = encoder->session();
  EXPECT_EQ(settled.recordingStatus, "stopped");
  EXPECT_NE(settled.recordingWarning.find("finalized late"), std::string::npos) << settled.recordingWarning;
  bool recovered = true;
  try { encoder->start({"recording"}, {}); } catch (...) { recovered = false; }
  ASSERT_TRUE(recovered) << "recording must recover once the abandoned writer has exited";
  for (int tick = 0; tick < 10; ++tick) {
    frame.frameNumber = 200 + tick;
    frame.timelineTimestamp100ns = steady100ns();
    encoder->submit(frame);
    submitProgramTick(*encoder, frame.timelineTimestamp100ns);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  encoder->stopRecording();
  const auto recoveredError = encoder->session().recordingError;
  EXPECT_EQ(recoveredError.find("abandoned"), std::string::npos) << recoveredError;
  // A direct (unwrapped) sink must not be destroyed under a still-running
  // abandoned Program thread; AsyncEncoderSink leaks it in that case.
  if (encoder->mustOutliveTeardown()) { (void)encoder.release(); return; }
  encoder.reset();
  fs::remove_all(targetDir, ec);
}

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER

namespace {

// Minimal encoder sink whose session carries a recording warning — drives the
// MediaCore-side propagation (encoder warning -> snapshot recording.warning).
class WarningEncoderSink final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override {
    session_.recordingSessionId = request.sessionId;
  }
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>&) override {
    session_.active = true;
    session_.destinations = destinations;
    session_.recordingStatus = "recording";
    return session_;
  }
  void submit(const corevideo::modules::ProgramFrame&) override { ++session_.encodedFrameCount; }
  corevideo::modules::OutputSession session() const override { return session_; }
  void setRecordingWarning(std::string warning) { session_.recordingWarning = std::move(warning); }

 private:
  corevideo::modules::OutputSession session_;
};

}  // namespace

namespace {
// Records the RecordingSessionRequest MediaCore builds, so a test can assert the
// ISO-3 source resolution (display name + audio-pairing hasAudio per source).
class RequestCapturingSink final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override {
    lastRequest = request;
    session_.recordingSessionId = request.sessionId;
  }
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>&) override {
    session_.active = true;
    session_.destinations = destinations;
    session_.recordingStatus = "recording";
    return session_;
  }
  void submit(const corevideo::modules::ProgramFrame&) override {}
  corevideo::modules::OutputSession session() const override { return session_; }

  corevideo::modules::RecordingSessionRequest lastRequest;

 private:
  corevideo::modules::OutputSession session_;
};

class StartCountingEncoderSink final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override {
    session_.recordingSessionId = request.sessionId;
  }

  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>& isoParticipantIds) override {
    ++startCount;
    session_.active = true;
    session_.destinations = destinations;
    session_.isoParticipantIds = isoParticipantIds;
    const bool startsRecording =
        std::find(destinations.begin(), destinations.end(), "recording") != destinations.end();
    if (startsRecording) {
      ++recordingStartCount;
      session_.recordingStatus = "recording";
    }
    return session_;
  }

  void submit(const corevideo::modules::ProgramFrame&) override {}
  void stopRecording() override { ++recordingStopCount; }
  corevideo::modules::OutputSession session() const override { return session_; }

  int startCount = 0;
  int recordingStartCount = 0;
  int recordingStopCount = 0;

 private:
  corevideo::modules::OutputSession session_;
};
}  // namespace

TEST(RecordingProgramContinuity, CountsScheduledGapsWithoutCountingDuplicateOrOlderFrames) {
  corevideo::modules::RecordingProgramContinuity continuity;
  continuity.observe(100, 10);
  continuity.observe(100, 11);
  continuity.observe(100, 15);
  continuity.observe(100, 15);
  continuity.observe(100, 12);
  continuity.observe(100, 16);
  EXPECT_TRUE(continuity.observed());
  EXPECT_EQ(continuity.missingFrames(), 3);
}

TEST(RecordingProgramContinuity, NeverInfersLossAcrossUnknownTimingOrNewAnchors) {
  corevideo::modules::RecordingProgramContinuity continuity;
  continuity.observe(0, -1);
  EXPECT_FALSE(continuity.observed());
  continuity.observe(100, 10);
  continuity.observe(100, 12);
  continuity.observe(200, 500);
  continuity.observe(0, -1);
  continuity.observe(200, 900);
  EXPECT_EQ(continuity.missingFrames(), 1);
}

TEST(EncoderRecordingSession, RepeatedProgramSyncDoesNotRestartActiveRecordingWriters) {
  auto modules = corevideo::modules::createStubModules();
  auto countingSink = std::make_unique<StartCountingEncoderSink>();
  auto* encoder = countingSink.get();
  modules.encoder = std::move(countingSink);
  corevideo::core::MediaCore mediaCore(std::move(modules));

  const corevideo::rpc::Json startProgram = corevideo::rpc::Json::Object{
      {"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"recording", "rtmp"}},
      {"isoSourceIds", corevideo::rpc::Json::Array{"zoom:host", "zoom:guest"}},
  };
  const corevideo::rpc::Json setTargets = corevideo::rpc::Json::Object{
      {"type", "set-recording-targets"},
      {"targetFolder", "Recordings/CoreVideo Pro/tests"},
      {"filenamePrefix", "idempotent-show"},
      {"format", "mp4"},
      {"isoSourceIds", corevideo::rpc::Json::Array{"zoom:host", "zoom:guest"}},
  };
  const corevideo::rpc::Json startRecording = corevideo::rpc::Json::Object{
      {"type", "start-recording-session"},
      {"sessionId", "idempotent-show-host-guest"},
      {"isoSourceIds", corevideo::rpc::Json::Array{"zoom:host", "zoom:guest"}},
  };

  (void)mediaCore.applyCommands(
      corevideo::rpc::Json::Array{setTargets, startRecording, startProgram});
  EXPECT_EQ(encoder->recordingStartCount, 1)
      << "the initial output sync must not open a throwaway recording generation";

  for (int sync = 0; sync < 20; ++sync) {
    (void)mediaCore.applyCommands(
        corevideo::rpc::Json::Array{setTargets, startRecording, startProgram});
  }

  EXPECT_EQ(encoder->recordingStartCount, 1)
      << "scene/preview sync must leave the active Program and ISO writers untouched";
  EXPECT_EQ(encoder->startCount, 1)
      << "the recording writer generation also supplies the Program tap for outputs";
  EXPECT_EQ(encoder->session().recordingSessionId, "idempotent-show-host-guest");
}

// #1009, STUB CORE ONLY. A recording started with Zoom offline survives zoom-join, zoom-leave
// and a rejoin sent through the real JsonRpcServer handlers to MediaCore: no stop reaches the
// writer, no second writer generation opens, and the session keeps its id, with or without the
// shell's production sync (which carries the Record intent) between the steps. The modules are
// the stub set, so MediaCore takes its stub-meeting branch: ZoomEngineRuntime::leave/join (the
// real-engine path) are NOT exercised here; that they reset only Zoom state was checked by
// reading them.
TEST(EncoderRecordingSession, StubCoreZoomJoinLeaveRejoinDoesNotStopAnOfflineStartedRecording) {
  auto modules = corevideo::modules::createStubModules();
  auto countingSink = std::make_unique<StartCountingEncoderSink>();
  auto* encoder = countingSink.get();
  modules.encoder = std::move(countingSink);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  corevideo::rpc::JsonRpcServer server(mediaCore);

  const corevideo::rpc::Json startProgram = corevideo::rpc::Json::Object{
      {"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"recording"}},
  };
  const corevideo::rpc::Json setTargets = corevideo::rpc::Json::Object{
      {"type", "set-recording-targets"},
      {"targetFolder", "Recordings/CoreVideo Pro/tests"},
      {"filenamePrefix", "offline-show"},
      {"format", "mp4"},
  };
  const corevideo::rpc::Json startRecording = corevideo::rpc::Json::Object{
      {"type", "start-recording-session"},
      {"sessionId", "offline-show-program"},
  };

  // Zoom offline: the core has never joined a meeting.
  (void)mediaCore.applyCommands(corevideo::rpc::Json::Array{setTargets, startRecording, startProgram});
  ASSERT_EQ(encoder->recordingStartCount, 1);
  ASSERT_EQ(encoder->session().recordingStatus, "recording");

  const auto zoom = [&server](const std::string& id, const std::string& type) {
    corevideo::rpc::Json::Object request{{"id", id}, {"type", type}};
    if (type == "zoom-join") {
      request.emplace("payload", corevideo::rpc::Json::Object{
                                     {"meetingUrl", "https://zoom.us/j/123456789"},
                                     {"displayName", "Operator"},
                                     {"webinar", false},
                                 });
    }
    return server.handle(corevideo::rpc::Json(request));
  };

  const std::vector<std::pair<std::string, std::string>> steps{
      {"join-1", "zoom-join"}, {"leave-1", "zoom-leave"}, {"join-2", "zoom-join"}, {"leave-2", "zoom-leave"}};
  for (const auto& [id, type] : steps) {
    const auto response = zoom(id, type);
    ASSERT_TRUE(response.get("ok") && response.get("ok")->asBool()) << id;
    EXPECT_EQ(response.get("snapshot")->getString("meetingState"),
              type == "zoom-join" ? "in_meeting" : "idle") << id;
    EXPECT_EQ(encoder->recordingStopCount, 0) << id << " must not stop the recording";
    EXPECT_EQ(encoder->session().recordingStatus, "recording") << id;

    (void)mediaCore.applyCommands(corevideo::rpc::Json::Array{setTargets, startRecording, startProgram});
    EXPECT_EQ(encoder->recordingStopCount, 0) << id;
  }

  EXPECT_EQ(encoder->recordingStartCount, 1) << "leave/rejoin must not open a new writer generation";
  EXPECT_EQ(encoder->session().recordingSessionId, "offline-show-program");
}

// ISO-3: MediaCore resolves each ISO source's display name AND its audio-pairing
// decision. A Zoom participant always has audio; a capture device has audio ONLY
// when the operator paired an audio input to it (sync-capture-audio-sources) —
// otherwise it is a VIDEO-ONLY capture ISO. Capture display names come from the
// enumerated device (post sees ISO-NN-<CameraName>.mp4, not a hashed id).
TEST(EncoderRecordingSession, MediaCoreResolvesCaptureIsoDisplayNamesAndAudioPairing) {
  auto modules = corevideo::modules::createStubModules();
  auto sink = std::make_unique<RequestCapturingSink>();
  auto* sinkPtr = sink.get();
  modules.encoder = std::move(sink);
  corevideo::core::MediaCore mediaCore(std::move(modules));

  (void)mediaCore.applyCommands(corevideo::rpc::Json::Array{
      // Pair a real audio input to the DeckLink capture device (Elgato-class);
      // leave the AJA device unpaired (a pure-video capture card).
      corevideo::rpc::Json::Object{
          {"type", "sync-capture-audio-sources"},
          {"sources", corevideo::rpc::Json::Array{
                          corevideo::rpc::Json::Object{
                              {"captureDeviceId", "decklink-1"},
                              {"audioDeviceId", "board-feed-1"},
                              {"audioDeviceName", "Board Feed"},
                              {"audioSourceKind", "wasapi-input"},
                          },
                      }},
      },
      corevideo::rpc::Json::Object{
          {"type", "set-recording-targets"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"},
          {"filenamePrefix", "iso3"},
          {"format", "mp4"},
          {"isoSourceIds", corevideo::rpc::Json::Array{"zoom:host", "capture:decklink-1",
                                                       "capture:aja-io-1"}},
      },
  });

  const auto& req = sinkPtr->lastRequest;
  ASSERT_EQ(req.isoSources.size(), 3u);

  // [0] Zoom participant — always has its own isolate_audio stem.
  EXPECT_EQ(req.isoSources[0].sourceId, "zoom:host");
  EXPECT_TRUE(req.isoSources[0].hasAudio);

  // [1] Paired capture device — display name from enumerate, audio muxed.
  EXPECT_EQ(req.isoSources[1].sourceId, "capture:decklink-1");
  EXPECT_EQ(req.isoSources[1].displayName, "DeckLink Mini Recorder 4K");
  EXPECT_TRUE(req.isoSources[1].hasAudio) << "a capture device with paired audio must mux audio";

  // [2] Unpaired capture device — VIDEO-ONLY ISO (no all-silence audio track).
  EXPECT_EQ(req.isoSources[2].sourceId, "capture:aja-io-1");
  EXPECT_EQ(req.isoSources[2].displayName, "AJA Io 4K Plus");
  EXPECT_FALSE(req.isoSources[2].hasAudio) << "a pure-video capture source must be video-only";
}

TEST(EncoderRecordingSession, EncoderRecordingWarningSurfacesInSnapshotRecordingSection) {
  auto modules = corevideo::modules::createStubModules();
  auto warningSink = std::make_unique<WarningEncoderSink>();
  auto* encoder = warningSink.get();
  modules.encoder = std::move(warningSink);
  corevideo::core::MediaCore mediaCore(std::move(modules));

  (void)mediaCore.applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-recording-session"},
      {"sessionId", "warn-1"},
      {"isoParticipantIds", corevideo::rpc::Json::Array{}},
  });

  const std::string dropWarning =
      "Media Foundation dropped program audio: write audio sample: 0xC00D36B3.";
  encoder->setRecordingWarning(dropWarning);

  // Any subsequent tick must publish the encoder warning into the recording
  // section — a video-only recording with live program audio must be
  // impossible to miss from the snapshot alone.
  const auto state = mediaCore.applyCommands(corevideo::rpc::Json::Array{}, 16.0);
  const auto* recording = state.get("recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getString("warning"), dropWarning);
  EXPECT_EQ(recording->getString("status"), "recording");  // still recording; warning, not failure
}

namespace {
// #935: a sink whose session carries the structured admission + an ISO index.
class AdmissionEncoderSink final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override {
    session_.recordingSessionId = request.sessionId;
  }
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>&) override {
    session_.active = true;
    session_.destinations = destinations;
    session_.recordingStatus = "recording";
    return session_;
  }
  void submit(const corevideo::modules::ProgramFrame&) override { ++session_.encodedFrameCount; }
  corevideo::modules::OutputSession session() const override { return session_; }
  corevideo::modules::OutputSession session_;
};
}  // namespace

namespace {
// #1521: captures the recording request MediaCore builds.
class ProgramSizeRequestSink final : public corevideo::modules::IEncoderSink {
 public:
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override { last = request; ++configured; }
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>&) override {
    session_.active = true; session_.destinations = destinations; session_.recordingStatus = "recording";
    return session_;
  }
  void submit(const corevideo::modules::ProgramFrame&) override {}
  corevideo::modules::OutputSession session() const override { return session_; }
  corevideo::modules::RecordingSessionRequest last;
  int configured = 0;
  corevideo::modules::OutputSession session_;
};
// A buffered compositor that supplies the Program-size NV12 (or not) and records the plans it is given.
class ProgramSizeCompositor final : public corevideo::modules::ICompositor {
 public:
  ProgramSizeCompositor(std::unique_ptr<corevideo::modules::ICompositor> inner, bool supplies)
      : inner_(std::move(inner)), supplies_(supplies) {}
  std::string rendererName() const override { return inner_->rendererName(); }
  corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
      const std::vector<corevideo::modules::VideoFrame>& frames) override {
    lastPlan = plan;
    return inner_->render(plan, frames);
  }
  bool suppliesProgramNv12() const override { return true; }
  bool suppliesProgramSizeNv12() const override { return supplies_; }
  corevideo::modules::CompositorRenderPlan lastPlan;
 private:
  std::unique_ptr<corevideo::modules::ICompositor> inner_;
  bool supplies_;
};
struct ProgramSizeRig {
  ProgramSizeRequestSink* sink = nullptr;
  ProgramSizeCompositor* compositor = nullptr;
  std::unique_ptr<corevideo::core::MediaCore> core;
  ProgramSizeRig(bool supplies, int canvasWidth, int canvasHeight, int recordWidth, int recordHeight) {
    auto modules = corevideo::modules::createStubModules();
    auto ownedSink = std::make_unique<ProgramSizeRequestSink>(); sink = ownedSink.get(); modules.encoder = std::move(ownedSink);
    auto ownedCompositor = std::make_unique<ProgramSizeCompositor>(std::move(modules.compositor), supplies);
    compositor = ownedCompositor.get(); modules.compositor = std::move(ownedCompositor);
    core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
    (void)core->applyCommand(corevideo::rpc::Json::Object{{"type", "set-output-profile"},
        {"width", canvasWidth}, {"height", canvasHeight}, {"fps", 60}});
    (void)core->applyCommand(corevideo::rpc::Json::Object{{"type", "start-recording-session"}, {"sessionId", "uhd-1"},
        {"isoParticipantIds", corevideo::rpc::Json::Array{}},
        {"renderProfile", corevideo::rpc::Json::Object{{"width", recordWidth}, {"height", recordHeight}, {"fps", 60}}}});
    core->renderDisplayTick();
  }
};
}  // namespace

TEST(EncoderRecordingSession, FourKRecordingOfAFourKCanvasMuxesTheProgramSizeNv12) {
  ProgramSizeRig rig(true, 3840, 2160, 3840, 2160);
  ASSERT_GT(rig.sink->configured, 0);
  EXPECT_EQ(rig.sink->last.width, 3840);
  EXPECT_EQ(rig.sink->last.height, 2160);
  EXPECT_TRUE(rig.sink->last.programSizeNv12);
  EXPECT_FALSE(rig.sink->last.programNv12);  // the 1080p tap never feeds a 4K writer
  EXPECT_TRUE(rig.compositor->lastPlan.programSizeNv12) << "the render plan must ask the buffer for the Program-size tap";
  EXPECT_EQ(rig.compositor->lastPlan.programSizeNv12Width, 3840);
  EXPECT_EQ(rig.compositor->lastPlan.programSizeNv12Height, 2160);
}

// #1612: every output scales from Program to its own render size. A recording whose
// size is not the canvas (and not 1080p) takes the sized tap AT THE RECORDING'S SIZE,
// scaled from Program up or down. It used to fall back to the 320x180 preview path.
TEST(EncoderRecordingSession, ARecordingOfAnotherSizeThanTheCanvasTakesTheSizedTapAtItsOwnSize) {
  {
    ProgramSizeRig up(true, 1920, 1080, 3840, 2160);  // 4K recording of a 1080p canvas: scaled up
    EXPECT_TRUE(up.sink->last.programSizeNv12);
    EXPECT_FALSE(up.sink->last.programNv12);
    EXPECT_TRUE(up.compositor->lastPlan.programSizeNv12);
    EXPECT_EQ(up.compositor->lastPlan.programSizeNv12Width, 3840);
    EXPECT_EQ(up.compositor->lastPlan.programSizeNv12Height, 2160);
  }
  {
    ProgramSizeRig down(true, 3840, 2160, 1280, 720);  // the owner's 720p recording of a 4K canvas: scaled down
    EXPECT_TRUE(down.sink->last.programSizeNv12);
    EXPECT_EQ(down.sink->last.width, 1280);
    EXPECT_EQ(down.sink->last.height, 720);
    EXPECT_EQ(down.compositor->lastPlan.programSizeNv12Width, 1280);
    EXPECT_EQ(down.compositor->lastPlan.programSizeNv12Height, 720);
  }
}

TEST(EncoderRecordingSession, ProgramSizeNv12IsNotAskedForWhenTheTapCannotServeIt) {
  {
    ProgramSizeRig hd(true, 3840, 2160, 1920, 1080);  // 1080p recording of a 4K canvas: the 1080p tap
    EXPECT_TRUE(hd.sink->last.programNv12);
    EXPECT_FALSE(hd.sink->last.programSizeNv12);
    EXPECT_FALSE(hd.compositor->lastPlan.programSizeNv12);
  }
  {
    ProgramSizeRig unbuffered(false, 3840, 2160, 3840, 2160);  // no Program buffer: nothing supplies it
    EXPECT_FALSE(unbuffered.sink->last.programSizeNv12);
    EXPECT_FALSE(unbuffered.compositor->lastPlan.programSizeNv12);
  }
}

TEST(EncoderRecordingSession, IsoAdmissionAndIsoIndexSurfaceInSnapshotRecordingSection) {
  auto modules = corevideo::modules::createStubModules();
  auto owned = std::make_unique<AdmissionEncoderSink>();
  auto* sink = owned.get();
  modules.encoder = std::move(owned);
  corevideo::core::MediaCore mediaCore(std::move(modules));
  (void)mediaCore.applyCommand(corevideo::rpc::Json::Object{
      {"type", "start-recording-session"}, {"sessionId", "adm-1"},
      {"isoParticipantIds", corevideo::rpc::Json::Array{}}});

  const std::string note =
      "1 ISO source will record on the CPU software encoder, not the GPU (7 on hardware): x.";
  corevideo::modules::IsoAdmissionStatus adm;
  adm.decision = "admit-with-warning";
  adm.code = "iso-encoder-software-spill";
  adm.message = note;
  adm.hardwareCount = 7;
  adm.softwareCount = 1;
  adm.admissibleIsoCount = -1;
  adm.probed = true;
  adm.probeStatus = "ready";
  adm.capacity = "hw=yes sessions<=8";
  adm.workload = "h264 1920x1080@60";
  sink->session_.isoAdmission = adm;
  sink->session_.recordingWarning = note;
  corevideo::modules::IsoStreamStatus iso;
  iso.sourceId = "zoom:8";
  iso.displayName = "Guest 8";
  iso.path = "ISO-08-Guest-8.mp4";
  iso.encoderPath = "software";
  iso.fallbackReason = "hardware-capacity-exhausted";
  iso.isoIndex = 8;
  sink->session_.isoStreams.push_back(iso);

  const auto state = mediaCore.applyCommands(corevideo::rpc::Json::Array{}, 16.0);
  const auto* recording = state.get("recording");
  ASSERT_NE(recording, nullptr);
  const auto* node = recording->get("isoAdmission");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->getString("decision"), "admit-with-warning");
  EXPECT_EQ(node->getString("code"), "iso-encoder-software-spill");
  EXPECT_EQ(node->getString("message"), note);
  EXPECT_EQ(node->getNumber("hardwareCount"), 7);
  EXPECT_EQ(node->getNumber("softwareCount"), 1);
  EXPECT_EQ(node->getNumber("unplacedCount"), 0);
  ASSERT_NE(node->get("admissibleIsoCount"), nullptr);
  EXPECT_TRUE(node->get("admissibleIsoCount")->isNull()) << "unknown must be null, never -1 or 0";
  ASSERT_NE(node->get("probed"), nullptr);
  EXPECT_TRUE(node->get("probed")->asBool(false));
  EXPECT_EQ(node->getString("probeStatus"), "ready");
  EXPECT_EQ(node->getString("capacity"), "hw=yes sessions<=8");
  EXPECT_EQ(node->getString("workload"), "h264 1920x1080@60");
  EXPECT_EQ(recording->getString("warning"), note);        // text unchanged
  EXPECT_EQ(recording->getString("status"), "recording");  // a notice, not a failure

  const auto* streams = recording->get("streams");
  ASSERT_NE(streams, nullptr);
  bool foundIso = false;
  for (const auto& stream : streams->asArray()) {
    if (stream.getString("kind") != "iso") {
      EXPECT_EQ(stream.get("isoIndex"), nullptr) << "only ISO streams carry an index";
      continue;
    }
    foundIso = true;
    EXPECT_EQ(stream.getNumber("isoIndex"), 8);
    EXPECT_EQ(stream.getString("encoderPath"), "software");
  }
  EXPECT_TRUE(foundIso);

  // #935 B1: hardwareAccelerated is the MEASURED path, hardwareRequested the request.
  sink->session_.hardwareAccelerated = true;
  sink->session_.programEncoderPath = "software";
  sink->session_.programVideoWorkUs = 6000;
  sink->session_.recordingMuxVideoFrameCount = 3;
  {
    const auto measured = mediaCore.applyCommands(corevideo::rpc::Json::Array{}, 16.0);
    const auto* rec = measured.get("recording");
    ASSERT_NE(rec, nullptr);
    const auto* enc = rec->get("encoder");
    ASSERT_NE(enc, nullptr);
    EXPECT_FALSE(enc->get("hardwareAccelerated")->asBool(true)) << "software MFT reported as hardware";
    EXPECT_TRUE(enc->get("hardwareRequested")->asBool(false));
    EXPECT_EQ(enc->getString("encoderPath"), "software");
    const auto& program = rec->get("streams")->asArray().front();
    EXPECT_EQ(program.getString("kind"), "program");
    EXPECT_EQ(program.getString("encoderPath"), "software");
    EXPECT_EQ(program.getNumber("videoWorkUs"), 6000);
    EXPECT_EQ(program.getNumber("muxVideoFrameCount"), 3);
  }
  sink->session_.programEncoderPath.clear();
  sink->session_.programVideoWorkUs.reset();
  {
    const auto unmeasured = mediaCore.applyCommands(corevideo::rpc::Json::Array{}, 16.0);
    const auto* enc = unmeasured.get("recording")->get("encoder");
    EXPECT_FALSE(enc->get("hardwareAccelerated")->asBool(true)) << "an unmeasured path must not read as hardware";
    ASSERT_NE(enc->get("encoderPath"), nullptr);
    EXPECT_TRUE(enc->get("encoderPath")->isNull());
    const auto& program = unmeasured.get("recording")->get("streams")->asArray().front();
    EXPECT_EQ(program.get("encoderPath"), nullptr);
    EXPECT_EQ(program.get("videoWorkUs"), nullptr);
  }

  // Program-only: the node is absent, never an empty object.
  sink->session_.isoAdmission.reset();
  sink->session_.isoStreams.clear();
  const auto programOnly = mediaCore.applyCommands(corevideo::rpc::Json::Array{}, 16.0);
  ASSERT_NE(programOnly.get("recording"), nullptr);
  EXPECT_EQ(programOnly.get("recording")->get("isoAdmission"), nullptr);
}

TEST(AsyncEncoderSink, CarriesIsoAdmissionAndIsoIndexFromTheWrappedSink) {
  // #935 review focus: the product wraps the MF sink in AsyncEncoderSink, so the
  // node must survive its snapshot copy, not only the direct-sink path.
  auto inner = std::make_unique<AdmissionEncoderSink>();
  auto* sink = inner.get();
  corevideo::modules::IsoAdmissionStatus adm;
  adm.decision = "admit-with-warning";
  adm.code = "iso-encoder-software-spill";
  adm.softwareCount = 1;
  sink->session_.isoAdmission = adm;
  corevideo::modules::IsoStreamStatus iso;
  iso.sourceId = "zoom:8";
  iso.isoIndex = 8;
  iso.encoderPath = "software";
  sink->session_.isoStreams.push_back(iso);
  auto wrapped = std::make_unique<corevideo::modules::AsyncEncoderSink>(std::move(inner));
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "async-935";
  wrapped->configureRecording(request);
  (void)wrapped->start({"recording"}, {});
  corevideo::modules::OutputSession session;
  for (int attempt = 0; attempt < 200; ++attempt) {
    session = wrapped->session();
    if (session.isoAdmission) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(session.isoAdmission.has_value());
  EXPECT_EQ(session.isoAdmission->decision, "admit-with-warning");
  ASSERT_EQ(session.isoStreams.size(), 1u);
  EXPECT_EQ(session.isoStreams[0].isoIndex, 8);
  wrapped->stopRecording();
}

TEST(RecordingPtsClock, SessionBoundaryRejectsPreEpochVideoWithoutConsumingIdentity) {
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(10'000'000);
  EXPECT_FALSE(clock.videoPts(9'000'000, 42).has_value());
  EXPECT_FALSE(clock.videoPtsForSource(9'000'000, "camera", 42).has_value());
  const auto accepted = clock.videoPts(10'000'000, 42);
  ASSERT_TRUE(accepted.has_value());
  EXPECT_EQ(*accepted, 0);
  const auto iso = clock.videoPtsForSource(10'000'000, "camera", 42);
  ASSERT_TRUE(iso.has_value());
  EXPECT_EQ(*iso, 0);
}
TEST(RecordingPtsClock, AudioFirstCannotProduceNegativeVideoPts) {
  corevideo::modules::RecordingPtsClock clock;
  EXPECT_EQ(clock.audioPts(10'000'000, 960, 48000), 0);
  EXPECT_FALSE(clock.videoPts(9'000'000, 1).has_value());
  const auto accepted = clock.videoPts(10'166'667, 2);
  ASSERT_TRUE(accepted.has_value());
  EXPECT_EQ(*accepted, 166'667);
}
TEST(RecordingPtsClock, ExplicitBoundaryKeepsCapturedAudioOffsetIndependentOfWriterDelay) {
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(10'000'000);
  EXPECT_EQ(clock.audioPts(10'200'000, 960, 48000), 200'000);
  EXPECT_EQ(clock.audioPts(10'400'000, 960, 48000), 400'000);
  const auto video = clock.videoPts(10'200'000, 1);
  ASSERT_TRUE(video.has_value());
  EXPECT_EQ(*video, 200'000);
}

TEST(RecordingPtsClock, AudioBoundaryRetainsPostEpochTailOfStraddlingBlock) {
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(10'000'000);
  const auto tail = clock.trimAudioToEpoch(9'900'000, 960, 48000);
  EXPECT_EQ(tail.skippedFrames, 480);
  EXPECT_EQ(tail.retainedFrames, 480);
  EXPECT_EQ(tail.timestamp100ns, 10'000'000);
  EXPECT_EQ(clock.audioPts(tail.timestamp100ns, tail.retainedFrames, 48000), 0);
  EXPECT_EQ(clock.audioPts(10'100'000, 960, 48000), 100'000);
}
TEST(RecordingPtsClock, AudioBoundaryRoundsFractionalSamplesUpAndRejectsFullyStaleBlock) {
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(10'000'000);
  const auto fractional = clock.trimAudioToEpoch(9'999'999, 960, 48000);
  EXPECT_EQ(fractional.skippedFrames, 1);
  EXPECT_EQ(fractional.retainedFrames, 959);
  EXPECT_EQ(fractional.timestamp100ns, 10'000'208);
  const auto stale = clock.trimAudioToEpoch(9'800'000, 960, 48000);
  EXPECT_EQ(stale.skippedFrames, 960);
  EXPECT_EQ(stale.retainedFrames, 0);
  const auto exact = clock.trimAudioToEpoch(10'000'000, 960, 48000);
  EXPECT_EQ(exact.skippedFrames, 0);
  EXPECT_EQ(exact.retainedFrames, 960);
  EXPECT_EQ(exact.timestamp100ns, 10'000'000);
}

TEST(RecordingPtsClock, FractionalAudioEpochUsesOneIntegerSampleTimeline) {
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(10'000'000);
  // Just past480samples: leading silence must occupy481 whole samples.
  const auto first = clock.audioPts(10'100'001, 1024, 48000);
  EXPECT_EQ(first, 481LL * 10'000'000 / 48000);
  EXPECT_EQ((first * 48000 + 9'999'999) / 10'000'000, 481);
  for (int block = 1; block < 100; ++block) {
    const auto pts = clock.audioPts(99'000'000, 1024, 48000);
    EXPECT_EQ(pts, (481LL + block * 1024LL) * 10'000'000 / 48000);
  }
}

TEST(RecordingStartBoundary, FirstReadyProgramFrameDefinesSharedZeroWithoutPreroll) {
  corevideo::modules::RecordingStartBoundary start;
  start.begin(10'000'000, 13'000'000);
  EXPECT_FALSE(start.select(12'900'000));
  EXPECT_FALSE(start.epoch().has_value());
  ASSERT_TRUE(start.select(13'166'667));
  corevideo::modules::RecordingPtsClock clock;
  clock.reset(*start.epoch());
  ASSERT_TRUE(clock.videoPts(13'166'667, 10).has_value());
  EXPECT_EQ(clock.lastVideoPts100ns(), 0);
  const auto audio = clock.trimAudioToEpoch(13'066'667, 960, 48000);
  EXPECT_EQ(audio.retainedFrames, 480);
  EXPECT_EQ(clock.audioPts(audio.timestamp100ns, audio.retainedFrames, 48000), 0);
  const auto iso = clock.videoPtsForSource(13'333'334, "iso", 2);
  ASSERT_TRUE(iso.has_value());
  EXPECT_EQ(*iso, 166'667);
}
TEST(RecordingStartBoundary, RestartAndStopBeforeFirstFrameNeverReusePriorEpoch) {
  corevideo::modules::RecordingStartBoundary start;
  start.begin(100, 200);
  ASSERT_TRUE(start.select(300));
  start.begin(400, 500);
  EXPECT_FALSE(start.epoch().has_value());
  EXPECT_FALSE(start.select(499));
  EXPECT_FALSE(start.epoch().has_value());
  ASSERT_TRUE(start.select(600));
  EXPECT_EQ(*start.epoch(), 600);
  EXPECT_FALSE(start.select(599));
  EXPECT_EQ(*start.epoch(), 600);
}

// #466 / T2.9. Stop Record while a STREAM stays up. The stop sync carries
// stop-recording-session followed by start-program-output{destinations:[rtmp]}
// with no "recording" - a repeated desired-state assertion the shell sends on
// every sync. MediaCore treated recordingStatus_ "stopping" as "the recording
// no longer owns the encoder generation", so it called encoder->start(). That
// bumps the sink generation and AsyncEncoderSink resets the snapshot with no
// recording lifecycle, so the old generation's Stop barrier finalized the file
// and had nowhere to publish `completed`: recording.status sat at "stopping"
// for the rest of the show.
//
// The file was always fine - the barrier is FIFO ahead of the new Start. What
// broke is the truthful-lifecycle contract (CLAUDE.md, "Destination lifecycle
// is TRUTHFUL"): neither the operator nor a support bundle could say whether
// the recording finalized.
//
// The restart itself is the defect, so the restart is what this asserts. A
// status assertion cannot see it: the stub encoder publishes no lifecycle, so
// the visible symptom only appears with the real AsyncEncoderSink. Counting
// start() pins the cause at the level the fix lives on, and has the second
// benefit the fix buys - the live stream no longer eats a reconnect and a
// keyframe every time the operator stops Record.
namespace {
class StartCountingEncoder final : public corevideo::modules::IEncoderSink {
 public:
  StartCountingEncoder(std::unique_ptr<corevideo::modules::IEncoderSink> inner, int* starts)
      : inner_(std::move(inner)), starts_(starts) {}
  void configureRecording(const corevideo::modules::RecordingSessionRequest& request) override {
    inner_->configureRecording(request);
  }
  corevideo::modules::OutputSession start(const std::vector<std::string>& destinations,
                                          const std::vector<std::string>& isoParticipantIds) override {
    ++*starts_;
    return inner_->start(destinations, isoParticipantIds);
  }
  void submit(const corevideo::modules::ProgramFrame& frame) override { inner_->submit(frame); }
  corevideo::modules::OutputSession session() const override { return inner_->session(); }

 private:
  std::unique_ptr<corevideo::modules::IEncoderSink> inner_;
  int* starts_;
};
}  // namespace

TEST(EncoderRecordingSession, StoppingRecordWhileAStreamStaysUpDoesNotRestartTheEncoder) {
  int starts = 0;
  auto modules = corevideo::modules::createStubModules();
  modules.encoder = std::make_unique<StartCountingEncoder>(std::move(modules.encoder), &starts);
  corevideo::core::MediaCore mediaCore(std::move(modules));

  mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "set-recording-targets"},
          {"targetFolder", "Recordings/CoreVideo Pro/tests"},
          {"filenamePrefix", "stop-with-stream"},
          {"format", "mp4"},
          {"quality", "medium"},
      },
      corevideo::rpc::Json::Object{
          {"type", "start-program-output"},
          {"destinations", corevideo::rpc::Json::Array{"recording", "rtmp://127.0.0.1/live/key"}},
      },
      corevideo::rpc::Json::Object{
          {"type", "start-recording-session"},
          {"sessionId", "session-stop-with-stream"},
          {"startedAtMs", 100},
      },
  });
  const int startsBeforeStop = starts;

  // The operator stops Record only. The stream is still desired, so the very
  // same sync re-asserts the remaining destination - and every later sync
  // re-asserts it again while the writer is still finalizing.
  mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "stop-recording-session"},
          {"reason", "Operator stopped recording."},
      },
      corevideo::rpc::Json::Object{
          {"type", "start-program-output"},
          {"destinations", corevideo::rpc::Json::Array{"rtmp://127.0.0.1/live/key"}},
      },
  });
  mediaCore.applyCommands(corevideo::rpc::Json::Array{
      corevideo::rpc::Json::Object{
          {"type", "start-program-output"},
          {"destinations", corevideo::rpc::Json::Array{"rtmp://127.0.0.1/live/key"}},
      },
  });

  EXPECT_EQ(starts, startsBeforeStop)
      << "the stream's desired-state re-assertion restarted the encoder while the "
         "recording was still finalizing, which is what erases its lifecycle";
}

TEST(EncoderRecordingSession, RecordingDepthReachesConsumerAndRefusalRetainsPreviousSetting) {
  auto modules = corevideo::modules::createStubModules();
  auto encoder = std::make_unique<RequestCapturingSink>();
  auto* captured = encoder.get();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore core(std::move(modules));
  core.applyCommands(corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
      {"type", "set-recording-targets"}, {"writeQueueDepth", 14}}});
  EXPECT_EQ(captured->lastRequest.writeQueueDepth, 14);
  core.applyCommands(corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
      {"type", "set-recording-targets"}, {"writeQueueDepth", 31}}});
  EXPECT_EQ(captured->lastRequest.writeQueueDepth, 14);
  const auto snapshot = core.sessionState();
  const auto* recording = snapshot.get("recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_NE(recording->getString("queueSettingWarning").find("refused"), std::string::npos);
}

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
namespace {
// Reads a recording back through Media Foundation: the presentation time of
// the first bright picture and of the first audible sample. The writer adds no
// edit list (checked below) and MF reports the file's own sample times, so
// these are the times any player presents them at.
struct FlashBeep { double flashMs = -1; double beepMs = -1; };
FlashBeep readFlashAndBeep(const std::filesystem::path& path) {
  FlashBeep result;
  if (FAILED(MFStartup(MF_VERSION))) return result;
  {
    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    if (SUCCEEDED(MFCreateSourceReaderFromURL(path.wstring().c_str(), nullptr, &reader))) {
      Microsoft::WRL::ComPtr<IMFMediaType> pcm, nv12;
      MFCreateMediaType(&pcm);
      pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
      pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
      reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, pcm.Get());
      MFCreateMediaType(&nv12);
      nv12->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
      nv12->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
      reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, nv12.Get());
      Microsoft::WRL::ComPtr<IMFMediaType> audioType;
      UINT32 channels = 1, rate = 48000;
      if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &audioType))) {
        audioType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        audioType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
      }
      const auto scan = [&](DWORD stream, auto&& inspect) {
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(stream, TRUE);
        PROPVARIANT start; PropVariantInit(&start); start.vt = VT_I8; start.hVal.QuadPart = 0;
        reader->SetCurrentPosition(GUID_NULL, start);
        for (int guard = 0; guard < 100000; ++guard) {
          DWORD flags = 0; LONGLONG time = 0;
          Microsoft::WRL::ComPtr<IMFSample> sample;
          if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, &time, &sample)) ||
              (flags & MF_SOURCE_READERF_ENDOFSTREAM)) return;
          if (!sample) continue;
          Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
          BYTE* bytes = nullptr; DWORD length = 0;
          if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&bytes, nullptr, &length))) return;
          const bool done = inspect(time, bytes, length);
          buffer->Unlock();
          if (done) return;
        }
      };
      scan(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), [&](LONGLONG time, const BYTE* bytes, DWORD length) {
        const auto* samples = reinterpret_cast<const float*>(bytes);
        const size_t frames = length / sizeof(float) / channels;
        for (size_t i = 0; i < frames; ++i) {
          if (std::abs(samples[i * channels]) > 0.1f) { result.beepMs = time / 1e4 + i * 1000.0 / rate; return true; }
        }
        return false;
      });
      scan(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), [&](LONGLONG time, const BYTE* bytes, DWORD length) {
        uint64_t sum = 0; const DWORD luma = length * 2 / 3;
        for (DWORD i = 0; i < luma; i += 61) sum += bytes[i];
        if (sum / (luma / 61 + 1) > 128) { result.flashMs = time / 1e4; return true; }
        return false;
      });
    }
  }
  MFShutdown();
  return result;
}
}  // namespace

// #1409, the writer half: Program and an ISO each get a white frame and a
// beep stamped at the same timeline instant (1.000 s after the first frame).
// Read back, picture and sound must land together: the recording writers add
// no A/V offset of their own (no AAC priming left in the file, no edit list
// needed), so a clip that reaches them in sync stays in sync. With
// COREVIDEO_KEEP_AVSYNC_RECORDING=1 the files are kept for an ffmpeg check.
TEST(EncoderRecordingSession, MediaFoundationProgramAndIsoKeepAFlashAndBeepTogether) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
  if (!encoder) return;
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto dir = fs::temp_directory_path() / ("corevideo-avsync-1409-" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(dir, ec);
  corevideo::modules::RecordingSessionRequest request;
  request.sessionId = "avsync-1409"; request.targetFolder = dir.string();
  request.filenamePrefix = "avsync"; request.format = "mp4"; request.quality = "high";
  request.width = 640; request.height = 360; request.fps = 30;
  request.videoCodec = "h264"; request.audioCodec = "aac"; request.audioBitrateKbps = 160;
  request.targetBitrateMbps = 4;
  request.isoSources = {{"zoom:A", "Guest", true}};
  encoder->configureRecording(request);
  encoder->start({"recording"}, {});

  const int64_t base = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  constexpr int64_t kFrame100ns = 333333;  // 30 fps
  constexpr int kFlashFrame = 30;           // 1.000 s (999.999 ms on the 100 ns grid)
  constexpr int kBeepSample = 48000;        // 1.000 s
  int64_t nextFrame = 0;
  for (int block = 0; block < 80; ++block) {  // 1.6 s of 20 ms audio blocks
    const int64_t blockStart = base + block * 200000;
    while (base + nextFrame * kFrame100ns <= blockStart) {
      const bool flash = nextFrame == kFlashFrame;
      corevideo::modules::ProgramFrame frame;
      frame.width = 640; frame.height = 360; frame.frameNumber = nextFrame + 1;
      frame.timelineTimestamp100ns = base + nextFrame * kFrame100ns;
      frame.preview.width = 640; frame.preview.height = 360;
      frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, flash ? 0xF0 : 0x10);
      encoder->submit(frame);
      auto iso = makeIsoI420("zoom:A", 640, 360, nextFrame + 1, flash ? 235 : 16);
      iso.timelineTimestamp100ns = frame.timelineTimestamp100ns;
      encoder->submitIsoVideo({iso});
      ++nextFrame;
    }
    // A 1 kHz square beep from sample 48000 for 100 ms; silence elsewhere.
    std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.f);
    corevideo::modules::IsoSourceAudio mono;
    mono.sourceId = "zoom:A"; mono.frameCount = 960; mono.channels = 1; mono.sampleRate = 48000;
    mono.pcm.assign(960, 0.f);
    for (int i = 0; i < 960; ++i) {
      const int sample = block * 960 + i;
      if (sample < kBeepSample || sample >= kBeepSample + 4800) continue;
      const float value = ((sample - kBeepSample) / 24) % 2 == 0 ? 0.5f : -0.5f;
      mono.pcm[static_cast<size_t>(i)] = value;
      stereo[static_cast<size_t>(i) * 2] = stereo[static_cast<size_t>(i) * 2 + 1] = value;
    }
    encoder->submitAudioAt(stereo.data(), 960, 2, 48000, blockStart);
    mono.timelineTimestamp100ns = blockStart;
    encoder->submitIsoAudio({mono});
  }
  const auto session = encoder->session();
  EXPECT_TRUE(session.recordingWarning.empty()) << session.recordingWarning;
  encoder->stopRecording();
  encoder.reset();
  ASSERT_FALSE(session.recordingSessionDir.empty());
  const fs::path sessionDir(session.recordingSessionDir);
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(sessionDir, ec)) {
    if (entry.path().extension() == ".mp4") files.push_back(entry.path());
  }
  ASSERT_EQ(files.size(), 2u) << "expected Program and one ISO in " << sessionDir.string();
  for (const auto& file : files) {
    EXPECT_EQ(fileAsciiCount(file, "elst"), 0u) << file.string() << " carries an edit list";
    const auto measured = readFlashAndBeep(file);
    std::fprintf(stderr, "[avsync-1409] %s flash %.3f ms beep %.3f ms (audio %+.3f ms)\n",
                 file.filename().string().c_str(), measured.flashMs, measured.beepMs, measured.beepMs - measured.flashMs);
    ASSERT_TRUE(measured.flashMs >= 0) << file.string() << ": no flash";
    ASSERT_TRUE(measured.beepMs >= 0) << file.string() << ": no beep";
    EXPECT_TRUE(std::abs(measured.flashMs - 1000.0) <= 1.0) << file.string() << " flash at " << measured.flashMs;
    EXPECT_TRUE(std::abs(measured.beepMs - 1000.0) <= 1.0) << file.string() << " beep at " << measured.beepMs;
  }
  const char* keep = std::getenv("COREVIDEO_KEEP_AVSYNC_RECORDING");
  if (keep == nullptr || std::string(keep) != "1") fs::remove_all(dir, ec);
  else std::fprintf(stderr, "[avsync-1409] kept %s\n", sessionDir.string().c_str());
}

// Trial output watermark (Task 7 fix round 1, I-1): a Program recording with no
// NV12 tap (any size but the 1080p tap, MediaCore.cpp configureRecording) muxes
// the thumbnail. On a trial that must be the marked `outputPreview`, never the
// clean `preview` (the Studio thumbnail); licensed it is `preview`, unchanged.
// Here the clean thumbnail is dark and the marked one bright, so a bright
// picture in the file proves which one was muxed.
TEST(EncoderRecordingSession, MediaFoundationThumbnailRecordingMuxesTheMarkedThumbnailOnATrial) {
  const corevideo::testing::ForcedEncoderCapacity ampleCapacity;
  namespace fs = std::filesystem;
  const auto record = [](bool trial, double& flashMs) {
    flashMs = -2;
    auto encoder = corevideo::modules::createMediaFoundationEncoderSink();
    if (!encoder) return false;
    std::error_code ec;
    const auto dir = fs::temp_directory_path() / (trial ? "corevideo-wm-thumb-trial" : "corevideo-wm-thumb-licensed");
    fs::remove_all(dir, ec);
    corevideo::modules::RecordingSessionRequest request;
    request.sessionId = trial ? "wm-thumb-trial" : "wm-thumb-licensed"; request.targetFolder = dir.string();
    request.filenamePrefix = "thumb"; request.format = "mp4"; request.quality = "high";
    request.width = 640; request.height = 360; request.fps = 30;
    request.videoCodec = "h264"; request.audioCodec = "aac"; request.audioBitrateKbps = 160;
    request.targetBitrateMbps = 4;
    request.programNv12 = false;  // a non-1080p recording: no tap, the thumbnail path
    encoder->configureRecording(request);
    encoder->start({"recording"}, {});
    const int64_t base = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
    int64_t nextFrame = 0;
    for (int block = 0; block < 50; ++block) {  // 1 s of 20 ms audio blocks
      const int64_t blockStart = base + block * 200000;
      while (base + nextFrame * 333333 <= blockStart) {
        corevideo::modules::ProgramFrame frame;
        frame.width = 640; frame.height = 360; frame.frameNumber = nextFrame + 1;
        frame.timelineTimestamp100ns = base + nextFrame * 333333;
        frame.preview.width = 640; frame.preview.height = 360;
        frame.preview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0x10);  // clean: dark
        if (trial) {
          frame.outputPreview.width = 640; frame.outputPreview.height = 360;
          frame.outputPreview.bgra.assign(static_cast<size_t>(640) * 360 * 4, 0xF0);  // marked: bright
        }
        encoder->submit(frame);
        ++nextFrame;
      }
      std::vector<float> stereo(static_cast<size_t>(960) * 2, 0.f);
      encoder->submitAudioAt(stereo.data(), 960, 2, 48000, blockStart);
    }
    const auto session = encoder->session();
    encoder->stopRecording();
    encoder.reset();
    bool found = false;
    for (const auto& entry : fs::directory_iterator(session.recordingSessionDir, ec)) {
      if (entry.path().extension() != ".mp4") continue;
      flashMs = readFlashAndBeep(entry.path()).flashMs;
      found = true;
    }
    fs::remove_all(dir, ec);
    return found && session.recordingVideoFrameCount > 0;
  };
  double trialFlash = -2, licensedFlash = -2;
  if (!record(true, trialFlash)) return;  // Media Foundation unavailable
  ASSERT_TRUE(record(false, licensedFlash));
  EXPECT_GE(trialFlash, 0.0) << "the trial recording muxed the clean thumbnail";
  EXPECT_LT(licensedFlash, 0.0) << "the licensed recording did not mux the clean thumbnail";
}

#endif
