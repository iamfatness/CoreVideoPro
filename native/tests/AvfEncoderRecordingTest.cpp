// AVFoundation/VideoToolbox recording encoder tests (increment 1: program
// A+V). Compiled only under COREVIDEO_WITH_AVF_ENCODER; when the factory
// returns null (adapter compiled out) the tests log + early-return green —
// the repo's skip idiom (the vendored gtest has no GTEST_SKIP).

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_AVF_ENCODER

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <sstream>
#include <filesystem>
#include <future>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <CoreVideo/CoreVideo.h>

#include "AvfMp4Decode.h"
#include "core/MediaCore.h"
#include "modules/AsyncEncoderSink.h"
#include "modules/DeliveryCounterPattern.h"
#include "modules/Interfaces.h"

namespace {

using namespace corevideo::modules;
namespace fs = std::filesystem;

#define MAKE_ENCODER_OR_SKIP(var)                                            \
  auto var = createAVFoundationEncoderSink();                                \
  if (!var) {                                                                \
    std::fprintf(stderr, "[avf-test] skipping: factory returned null\n");    \
    return;                                                                  \
  }

RecordingSessionRequest testRequest(const std::string& folder) {
  RecordingSessionRequest request;
  request.sessionId = "avf-test-session";
  request.targetFolder = folder;
  request.filenamePrefix = "avftest";
  request.format = "mp4";
  request.width = 640;
  request.height = 360;
  request.fps = 30;
  request.targetBitrateMbps = 4.0;
  request.audioBitrateKbps = 160;
  return request;
}

ProgramFrame frameWithFullBgra(int64_t frameNumber, int width, int height) {
  ProgramFrame frame;
  frame.frameNumber = frameNumber;
  frame.width = width;
  frame.height = height;
  frame.programFullBgra.width = width;
  frame.programFullBgra.height = height;
  frame.programFullBgra.bgra.assign(static_cast<size_t>(width) * height * 4u, 0);
  // Non-uniform content so the encoder has something real to compress.
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const size_t offset = (static_cast<size_t>(y) * width + x) * 4u;
      frame.programFullBgra.bgra[offset + 0] = static_cast<uint8_t>(x & 0xff);
      frame.programFullBgra.bgra[offset + 1] = static_cast<uint8_t>(y & 0xff);
      frame.programFullBgra.bgra[offset + 2] = static_cast<uint8_t>((x + y + frameNumber) & 0xff);
      frame.programFullBgra.bgra[offset + 3] = 0xff;
    }
  }
  return frame;
}

std::vector<float> tonePcm(int frameCount, int channels) {
  std::vector<float> pcm(static_cast<size_t>(frameCount) * channels);
  for (int i = 0; i < frameCount; ++i) {
    const float sample = 0.25f * static_cast<float>((i % 96) - 48) / 48.f;
    for (int ch = 0; ch < channels; ++ch) {
      pcm[static_cast<size_t>(i) * channels + ch] = sample;
    }
  }
  return pcm;
}

fs::path freshTempDir(const std::string& tag) {
  const auto dir = fs::temp_directory_path() / ("avf-encoder-test-" + tag);
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

void recordSomeAv(IEncoderSink& encoder, int frames) {
  for (int i = 1; i <= frames; ++i) {
    encoder.submit(frameWithFullBgra(i, 640, 360));
    const auto pcm = tonePcm(960, 2);
    encoder.submitAudio(pcm.data(), 960, 2, 48000);
  }
}

TEST(AvfEncoderRecording, SequentialProgramTakesKeepBothRecordedPictures) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("separate-takes");
  auto request = testRequest(dir.string());
  for (const auto* format : {"mp4", "mov"}) {
    request.format = format;
    std::vector<std::string> paths;
    for (int take = 0; take < 2; ++take) {
      request.sessionId = "take-" + std::to_string(take);
      encoder->configureRecording(request);
      const auto started = encoder->start({"recording"}, {});
      ASSERT_EQ(started.recordingStatus, "recording");
      auto frame = frameWithFullBgra(1, request.width, request.height);
      // Distinct pictures establish which take survived, even if both files decode.
      std::fill(frame.programFullBgra.bgra.begin(), frame.programFullBgra.bgra.end(), take ? 224 : 32);
      encoder->submit(frame);
      encoder->stopRecording();
      const auto stopped = encoder->session();
      ASSERT_EQ(stopped.recordingStatus, "stopped");
      ASSERT_EQ(stopped.recordingArtifactPath, started.recordingArtifactPath);
      paths.push_back(stopped.recordingArtifactPath);
    }
    EXPECT_EQ(fs::path(paths.front()), dir / ("avftest-program-0." + request.format));
    ASSERT_NE(paths[0], paths[1]) << "the second take reused the first take's filename";
    for (int take = 0; take < 2; ++take) {
      const auto decoded = corevideo::testing::decodeMp4VideoToBgra(paths[take]);
      ASSERT_TRUE(decoded.error.empty()) << decoded.error;
      ASSERT_EQ(decoded.frames.size(), 1u);
      const auto level = decoded.frames.front()[0];
      EXPECT_TRUE(take ? level > 180 : level < 80) << "wrong take at " << paths[take];
    }
  }
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, FailedSecondTakeDoesNotPublishTheFirstTakesProgramPath) {
  MAKE_ENCODER_OR_SKIP(encoder);
  auto* writer = encoder.get();
  auto modules = createStubModules();
  modules.encoder = std::move(encoder);
  corevideo::core::MediaCore core(std::move(modules));
  const auto dir = freshTempDir("failed-take-snapshot");
  using Json = corevideo::rpc::Json;
  const auto start = [&](const char* id, const char* codec) {
    return core.applyCommands(Json::Array{
        Json::Object{{"type", "set-recording-targets"}, {"targetFolder", dir.string()},
                     {"filenamePrefix", "show"}, {"format", "mp4"},
                     {"renderProfile", Json::Object{{"width", 640}, {"height", 360}, {"codec", codec}}}},
        Json::Object{{"type", "start-recording-session"}, {"sessionId", id}}});
  };

  const auto first = start("first", "h264");
  const auto path = (dir / "show-program-0.mp4").string();
  ASSERT_NE(first.get("recording"), nullptr);
  ASSERT_EQ(first.get("recording")->getString("programPath"), path);
  writer->submit(frameWithFullBgra(1000, 640, 360));
  (void)core.applyCommand(Json::Object{{"type", "stop-recording-session"}});

  const auto second = start("second", "av1");
  ASSERT_EQ(writer->session().recordingStatus, "failed");
  ASSERT_TRUE(writer->session().recordingArtifactPath.empty());
  const auto* recording = second.get("recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getString("sessionId"), "second");
  EXPECT_TRUE(recording->getString("artifactPath").empty());
  EXPECT_TRUE(recording->getString("programPath").empty()) << "failed take advertises the first take's file";
  ASSERT_NE(recording->get("streams"), nullptr);
  const auto& streams = recording->get("streams")->asArray();
  ASSERT_FALSE(streams.empty());
  EXPECT_EQ(streams.front().getString("kind"), "program");
  EXPECT_TRUE(streams.front().getString("path").empty());
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(path);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  EXPECT_FALSE(decoded.frames.empty());
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, SimultaneousProgramStartsCannotOverwriteOneAnother) {
  MAKE_ENCODER_OR_SKIP(left);
  MAKE_ENCODER_OR_SKIP(right);
  const auto dir = freshTempDir("racing-takes");
  const auto request = testRequest(dir.string());
  left->configureRecording(request);
  right->configureRecording(request);
  std::promise<void> go;
  auto signal = go.get_future().share();
  auto start = [&](IEncoderSink& sink) {
    signal.wait();
    return sink.start({"recording"}, {});
  };
  auto pending = std::async(std::launch::async, start, std::ref(*left));
  go.set_value();
  const auto rightStart = start(*right);
  const auto leftStart = pending.get();
  ASSERT_EQ(leftStart.recordingStatus, "recording");
  ASSERT_EQ(rightStart.recordingStatus, "recording");
  const std::vector<std::string> paths{leftStart.recordingArtifactPath, rightStart.recordingArtifactPath};
  ASSERT_NE(paths[0], paths[1]) << "two live writers own one path";
  left->submit(frameWithFullBgra(1, 640, 360));
  right->submit(frameWithFullBgra(1, 640, 360));
  left->stopRecording();
  right->stopRecording();
  for (const auto& path : paths) {
    const auto decoded = corevideo::testing::decodeMp4VideoToBgra(path);
    ASSERT_TRUE(decoded.error.empty()) << decoded.error;
    EXPECT_EQ(decoded.frames.size(), 1u);
  }
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, APreexistingLinkAndDirectoryRemainUntouched) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("occupied-names");
  const auto link = dir / "avftest-program-0.mp4";
  const auto occupied = dir / "avftest-program-1.mp4";
  const auto target = dir / "missing-link-target";
  fs::create_symlink(target, link);
  fs::create_directory(occupied);
  encoder->configureRecording(testRequest(dir.string()));
  const auto started = encoder->start({"recording"}, {});
  ASSERT_EQ(started.recordingStatus, "recording");
  EXPECT_EQ(fs::path(started.recordingArtifactPath), dir / "avftest-program-2.mp4");
  encoder->submit(frameWithFullBgra(1, 640, 360));
  encoder->stopRecording();
  EXPECT_EQ(fs::read_symlink(link), target);
  EXPECT_FALSE(fs::exists(target));
  EXPECT_TRUE(fs::is_directory(occupied));
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, RecordsProgramAvToPlayableFile) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("basic");
  encoder->configureRecording(testRequest(dir.string()));
  const auto started = encoder->start({"recording"}, {});
  EXPECT_TRUE(started.active);
  EXPECT_EQ(started.encoderName, "videotoolbox");
  EXPECT_EQ(started.recordingStatus, "recording");
  // The full-resolution fix: the writer records at the REQUESTED size, fed by
  // programFullBgra — never a 320x180 thumbnail into a larger container.
  EXPECT_EQ(started.recordingWidth, 640);
  EXPECT_EQ(started.recordingHeight, 360);

  recordSomeAv(*encoder, 30);
  encoder->stopRecording();

  const auto session = encoder->session();
  EXPECT_EQ(session.recordingStatus, "stopped");
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_GT(session.recordingAudioPacketCount, 0);
  EXPECT_GT(session.recordingAudioSampleCount, 0);
  EXPECT_TRUE(session.recordingWarning.empty());
  ASSERT_FALSE(session.recordingArtifactPath.empty());
  std::error_code ec;
  const auto size = fs::file_size(session.recordingArtifactPath, ec);
  EXPECT_FALSE(ec);
  EXPECT_GT(size, 0u);
  fs::remove_all(dir);
}

// The operator's MOV choice used to be ignored: every file was .mp4.
std::string containerBrand(const std::string& path) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return {};
  char header[12] = {};
  const size_t read = std::fread(header, 1, sizeof(header), file);
  std::fclose(file);
  if (read < 12 || std::string(header + 4, 4) != "ftyp") return {};
  return std::string(header + 8, 4);
}

TEST(AvfEncoderRecording, MovFormatWritesAQuickTimeMovie) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("mov");
  auto request = testRequest(dir.string());
  request.format = "mov";
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {});
  recordSomeAv(*encoder, 20);
  encoder->stopRecording();
  const auto session = encoder->session();
  EXPECT_EQ(session.recordingStatus, "stopped");
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  ASSERT_FALSE(session.recordingArtifactPath.empty());
  EXPECT_EQ(fs::path(session.recordingArtifactPath).extension(), ".mov");
  EXPECT_EQ(containerBrand(session.recordingArtifactPath), "qt  ");

  // MP4 stays MP4.
  auto mp4 = createAVFoundationEncoderSink();
  const auto mp4Dir = freshTempDir("mp4-brand");
  mp4->configureRecording(testRequest(mp4Dir.string()));
  (void)mp4->start({"recording"}, {});
  recordSomeAv(*mp4, 20);
  mp4->stopRecording();
  const auto mp4Path = mp4->session().recordingArtifactPath;
  EXPECT_EQ(fs::path(mp4Path).extension(), ".mp4");
  EXPECT_NE(containerBrand(mp4Path), "qt  ");
  fs::remove_all(dir);
  fs::remove_all(mp4Dir);
}

TEST(AvfEncoderRecording, DoubleStartStillMuxesAudio) {
  // The #286 mirror: the live flow calls start() twice per recording
  // (start-program-output arms it, start-recording-session restarts it). The
  // second session's writer must be rebuilt from nothing, keeping its audio.
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("doublestart");
  encoder->configureRecording(testRequest(dir.string()));
  (void)encoder->start({"recording"}, {});
  recordSomeAv(*encoder, 5);
  (void)encoder->start({"recording"}, {});
  recordSomeAv(*encoder, 20);
  encoder->stopRecording();

  const auto session = encoder->session();
  EXPECT_EQ(session.recordingStatus, "stopped");
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_GT(session.recordingAudioPacketCount, 0);
  EXPECT_TRUE(session.recordingWarning.empty());
  fs::remove_all(dir);
}

// Review #6 (2026-11-22): a tick without the full-resolution Program (the Metal
// tap has not published yet — always the first tick after arming) used to write
// the 320x180 preview thumbnail; since O2 scales, that thumbnail would be
// UPSCALED into the recording. It is skipped instead: the file never carries a
// picture that is not Program. Mutation: restore the preview fallback -> red.
TEST(AvfEncoderRecording, NeverRecordsThePreviewThumbnail) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("no-thumbnail");
  encoder->configureRecording(testRequest(dir.string()));
  (void)encoder->start({"recording"}, {});
  ProgramFrame thumbnailOnly;
  thumbnailOnly.frameNumber = 1;
  thumbnailOnly.preview.width = 320;
  thumbnailOnly.preview.height = 180;
  thumbnailOnly.preview.bgra.assign(320u * 180u * 4u, 0x40);
  encoder->submit(thumbnailOnly);
  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 0) << "a thumbnail-only tick wrote a frame";
  encoder->submit(frameWithFullBgra(2, 640, 360));
  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 1) << "the full Program frame is recorded";
  encoder->stopRecording();
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, BadTargetFolderFailsLoudly) {
  MAKE_ENCODER_OR_SKIP(encoder);
  auto request = testRequest("/dev/null/not-a-directory");
  encoder->configureRecording(request);
  const auto started = encoder->start({"recording"}, {});
  EXPECT_EQ(started.recordingStatus, "failed");
  EXPECT_FALSE(started.recordingWarning.empty());
  // Submits after a failed open must not crash or resurrect the session.
  recordSomeAv(*encoder, 3);
  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 0);
}

TEST(AvfEncoderRecording, NonRecordingDestinationsStayIdle) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("idle");
  encoder->configureRecording(testRequest(dir.string()));
  const auto started = encoder->start({"streaming"}, {});
  EXPECT_TRUE(started.active);
  EXPECT_EQ(started.recordingStatus, "idle");
  recordSomeAv(*encoder, 3);
  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 0);
  fs::remove_all(dir);
}

VideoFrame isoI420Frame(const std::string& sourceId, int64_t frameId, uint8_t yValue) {
  VideoFrame frame;
  frame.participantId = sourceId;
  frame.frameId = frameId;
  frame.i420Width = 320;
  frame.i420Height = 180;
  const size_t yLen = 320u * 180u;
  auto planes = std::make_shared<std::vector<uint8_t>>(yLen + (yLen / 4) * 2, yValue);
  frame.i420 = std::move(planes);
  return frame;
}

VideoFrame isoBgraFrame(const std::string& sourceId, int64_t frameId) {
  VideoFrame frame;
  frame.participantId = sourceId;
  frame.frameId = frameId;
  frame.pixelWidth = 256;
  frame.pixelHeight = 144;
  frame.pixelStride = 256 * 4;
  frame.pixels = std::make_shared<std::vector<uint8_t>>(256u * 144u * 4u, 0x80);
  return frame;
}

RecordingSessionRequest isoRequest(const std::string& folder) {
  auto request = testRequest(folder);
  IsoSourceSelection alice;
  alice.sourceId = "zoom:101";
  alice.displayName = "Alice";
  alice.hasAudio = true;
  IsoSourceSelection bob;
  bob.sourceId = "capture:cam1";
  bob.displayName = "Bob Jones";
  bob.hasAudio = false;  // video-only capture ISO: no fabricated stem
  request.isoSources = {alice, bob};
  return request;
}

TEST(AvfEncoderRecording, IsoTakesOwnSeparateDirectoriesAndManifests) {
  MAKE_ENCODER_OR_SKIP(first);
  MAKE_ENCODER_OR_SKIP(second);
  const auto dir = freshTempDir("iso-session-collision");
  auto request = isoRequest(dir.string());
  request.sessionId = "first";
  first->configureRecording(request);
  const auto a = first->start({"recording"}, {"zoom:101", "capture:cam1"});
  request.sessionId = "second";
  second->configureRecording(request);
  const auto b = second->start({"recording"}, {"zoom:101", "capture:cam1"});
  ASSERT_EQ(a.recordingStatus, "recording");
  ASSERT_EQ(b.recordingStatus, "recording");
  ASSERT_NE(a.recordingSessionDir, b.recordingSessionDir);
  for (const auto& session : {a, b}) {
    EXPECT_EQ(fs::path(session.recordingArtifactPath), fs::path(session.recordingSessionDir) / "Program.mp4");
    std::ifstream manifest(fs::path(session.recordingSessionDir) / "manifest.json");
    std::ostringstream contents;
    contents << manifest.rdbuf();
    EXPECT_NE(contents.str().find("\"sessionId\":\"" + session.recordingSessionId + "\""), std::string::npos);
  }
  first->submit(frameWithFullBgra(1, 640, 360));
  second->submit(frameWithFullBgra(1, 640, 360));
  first->stopRecording();
  second->stopRecording();
  fs::remove_all(dir);
}

// The Windows per-file design on the Mac recorder: with independent ISO
// writers on, each file is fed from its own worker and queue, and Stop writes
// everything that was accepted before the file closes.
TEST(AvfEncoderRecording, IndependentIsoWritersWriteEveryAcceptedFrameBeforeStop) {
  MAKE_ENCODER_OR_SKIP(encoder);
  encoder->enableIndependentIsoWriters();
  ASSERT_TRUE(encoder->supportsIndependentRecordingQueues());
  const auto dir = freshTempDir("iso-workers");
  encoder->configureRecording(isoRequest(dir.string()));
  const auto started = encoder->start({"recording"}, {"zoom:101", "capture:cam1"});
  EXPECT_EQ(started.recordingStatus, "recording");

  constexpr int kFrames = 20;
  for (int i = 1; i <= kFrames; ++i) {
    encoder->submit(frameWithFullBgra(i, 640, 360));
    const auto pcm = tonePcm(960, 2);
    encoder->submitAudio(pcm.data(), 960, 2, 48000);
    std::vector<IsoSourceVideoFrame> iso;
    iso.push_back({"zoom:101", "Alice", isoI420Frame("zoom:101", i, 90)});
    iso.push_back({"capture:cam1", "Bob Jones", isoBgraFrame("capture:cam1", i)});
    encoder->submitIsoVideo(iso);
    // Feed at the real 60 fps rate. Each file's queue holds ten frames once
    // its first picture is written; a burst faster than the encoder can ever
    // run would overflow it, and that drop is the queue working as designed.
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  encoder->stopRecording();

  const auto session = encoder->session();
  EXPECT_EQ(session.recordingStatus, "stopped");
  ASSERT_EQ(session.isoStreams.size(), 2u);
  for (const auto& stream : session.isoStreams) {
    EXPECT_TRUE(stream.trackOpen) << stream.sourceId;
    EXPECT_TRUE(stream.warning.empty()) << stream.warning;
    EXPECT_TRUE(stream.writeQueue.observed) << stream.sourceId;
    EXPECT_EQ(stream.writeQueue.depth, 10u) << "the default write-queue depth";
    EXPECT_EQ(stream.writeQueue.accepted, static_cast<uint64_t>(kFrames)) << stream.sourceId;
    EXPECT_EQ(stream.writeQueue.completed, static_cast<uint64_t>(kFrames)) << stream.sourceId;
    EXPECT_EQ(stream.writeQueue.queued, 0u) << stream.sourceId;
    EXPECT_EQ(stream.droppedVideoFrames, 0u) << stream.sourceId;
    EXPECT_EQ(stream.videoFrameCount, kFrames) << stream.sourceId;
    std::error_code ec;
    EXPECT_GT(std::filesystem::file_size(stream.path, ec), 0u) << stream.path;
  }
  // A second take starts clean workers and files.
  const auto again = encoder->start({"recording"}, {"zoom:101", "capture:cam1"});
  EXPECT_EQ(again.recordingStatus, "recording");
  encoder->stopRecording();
  std::filesystem::remove_all(dir);
}

// Files beyond the hardware encoder's ISO slots encode in software, and each
// file says which path it was given.
TEST(AvfEncoderRecording, IsoFilesBeyondTheHardwareSlotsEncodeInSoftware) {
  ::setenv("COREVIDEO_MAC_HARDWARE_ISO_SLOTS", "1", 1);
  struct Restore { ~Restore() { ::unsetenv("COREVIDEO_MAC_HARDWARE_ISO_SLOTS"); } } restore;
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-placement");
  encoder->configureRecording(isoRequest(dir.string()));
  const auto started = encoder->start({"recording"}, {"zoom:101", "capture:cam1"});
  EXPECT_EQ(started.recordingStatus, "recording");
  for (int i = 1; i <= 20; ++i) {
    encoder->submit(frameWithFullBgra(i, 640, 360));
    std::vector<IsoSourceVideoFrame> iso;
    iso.push_back({"zoom:101", "Alice", isoI420Frame("zoom:101", i, 90)});
    iso.push_back({"capture:cam1", "Bob Jones", isoBgraFrame("capture:cam1", i)});
    encoder->submitIsoVideo(iso);
  }
  encoder->stopRecording();
  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 2u);
  int software = 0;
  for (const auto& stream : session.isoStreams) {
    EXPECT_TRUE(stream.warning.empty()) << stream.warning;
    EXPECT_GT(stream.videoFrameCount, 0) << stream.sourceId;
    EXPECT_EQ(stream.encoderPath, stream.plannedEncoderPath) << stream.sourceId;
    const bool second = stream.isoIndex == 2;
    EXPECT_EQ(stream.plannedEncoderPath, second ? "software" : "hardware") << stream.sourceId;
    EXPECT_EQ(stream.fallbackReason, second ? "hardware-encoder-budget" : "") << stream.sourceId;
    if (stream.encoderPath == "software") {
      ++software;
      const auto decoded = corevideo::testing::decodeMp4VideoToBgra(stream.path);
      EXPECT_GT(decoded.frames.size(), 0u) << "the software-encoded file must decode: " << decoded.error;
    }
  }
  EXPECT_EQ(software, 1);
  std::filesystem::remove_all(dir);
}

TEST(AvfEncoderRecording, IsoWritersProduceIndependentFilesWithManifest) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso");
  encoder->configureRecording(isoRequest(dir.string()));
  const auto started = encoder->start({"recording"}, {"zoom:101", "capture:cam1"});
  EXPECT_EQ(started.recordingStatus, "recording");
  ASSERT_FALSE(started.recordingSessionDir.empty());
  ASSERT_FALSE(started.recordingManifestPath.empty());

  for (int i = 1; i <= 20; ++i) {
    encoder->submit(frameWithFullBgra(i, 640, 360));
    const auto pcm = tonePcm(960, 2);
    encoder->submitAudio(pcm.data(), 960, 2, 48000);
    std::vector<IsoSourceVideoFrame> iso;
    iso.push_back({"zoom:101", "Alice", isoI420Frame("zoom:101", i, 90)});
    iso.push_back({"capture:cam1", "Bob Jones", isoBgraFrame("capture:cam1", i)});
    encoder->submitIsoVideo(iso);
    IsoSourceAudio stem;
    stem.sourceId = "zoom:101";
    stem.pcm = tonePcm(960, 1);
    stem.frameCount = 960;
    stem.channels = 1;
    encoder->submitIsoAudio({stem});
  }
  encoder->stopRecording();

  const auto session = encoder->session();
  // Program never regressed by ISO work.
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_GT(session.recordingAudioPacketCount, 0);
  ASSERT_EQ(session.isoStreams.size(), 2u);
  namespace fs = std::filesystem;
  int64_t zoomAudio = 0;
  for (const auto& stream : session.isoStreams) {
    EXPECT_TRUE(stream.trackOpen) << stream.sourceId;
    EXPECT_GT(stream.videoFrameCount, 0) << stream.sourceId;
    EXPECT_TRUE(stream.warning.empty()) << stream.warning;
    std::error_code ec;
    EXPECT_GT(fs::file_size(stream.path, ec), 0u) << stream.path;
    const auto filename = fs::path(stream.path).filename().string();
    if (stream.sourceId == "zoom:101") {
      EXPECT_EQ(filename.rfind("ISO-", 0), 0u);
      EXPECT_NE(filename.find("Alice"), std::string::npos);
      zoomAudio = stream.audioSampleCount;
    } else {
      EXPECT_NE(filename.find("Bob-Jones"), std::string::npos);
      // Video-only ISO: NO fabricated audio track.
      EXPECT_EQ(stream.audioSampleCount, 0);
    }
  }
  EXPECT_GT(zoomAudio, 0);
  std::error_code ec;
  EXPECT_GT(fs::file_size(session.recordingManifestPath, ec), 0u);
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, IsoGappedStemSilenceFillsToSharedEpoch) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-gap");
  auto request = isoRequest(dir.string());
  request.isoSources.resize(1);  // Alice only
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {"zoom:101"});

  // Open the writer with a first frame, deliver one audio burst, then submit
  // EMPTY stems (Zoom gating) for several ticks, then a resumed burst.
  std::vector<IsoSourceVideoFrame> iso;
  iso.push_back({"zoom:101", "Alice", isoI420Frame("zoom:101", 1, 120)});
  encoder->submitIsoVideo(iso);
  IsoSourceAudio real;
  real.sourceId = "zoom:101";
  real.pcm = tonePcm(960, 1);
  real.frameCount = 960;
  real.channels = 1;
  encoder->submitIsoAudio({real});
  IsoSourceAudio gap;
  gap.sourceId = "zoom:101";  // empty pcm/frameCount==0 = the gating signal
  for (int i = 0; i < 5; ++i) {
    encoder->submitIsoAudio({gap});
  }
  encoder->submitIsoAudio({real});
  encoder->stopRecording();

  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  // The stem accumulated real + silence samples ≥ two real bursts; the
  // wall-anchored position math itself is pinned by the portable
  // RecordingPtsClock tests — here we prove the sink WIRES it (silence was
  // actually written between the bursts, so the count exceeds 2*960).
  EXPECT_GE(session.isoStreams[0].audioSampleCount, 2 * 960);
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, IsoRefusedLoudlyOnBadSessionFolder) {
  MAKE_ENCODER_OR_SKIP(encoder);
  auto request = isoRequest("/dev/null/nope");
  encoder->configureRecording(request);
  const auto started = encoder->start({"recording"}, {"zoom:101", "capture:cam1"});
  EXPECT_EQ(started.recordingStatus, "failed");
  EXPECT_FALSE(started.recordingWarning.empty());
}

TEST(AvfEncoderRecording, IsoPerSourceDedupSkipsResubmittedFrames) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-dedup");
  auto request = isoRequest(dir.string());
  request.isoSources.resize(1);
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {"zoom:101"});
  std::vector<IsoSourceVideoFrame> iso;
  iso.push_back({"zoom:101", "Alice", isoI420Frame("zoom:101", 7, 60)});
  // The worker resubmits the latest frame every tick; same frameId must mux ONCE.
  for (int i = 0; i < 6; ++i) {
    encoder->submitIsoVideo(iso);
  }
  encoder->stopRecording();
  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  EXPECT_EQ(session.isoStreams[0].videoFrameCount, 1);
  fs::remove_all(dir);
}

// #1030/#1183 (Windows rule, MediaFoundationEncoderAdapter submitIsoAudio):
// once the core marks a Zoom ISO departed, its silence-only ticks are neither
// queued nor written, so the file ends at its last real media and finalizes
// with the real duration instead of growing with silence until Stop. Real
// PCM from a returning source resumes the SAME file and the clock bridges the
// gap with silence at that point.
namespace {
IsoSourceAudio stemTick(const std::string& id, bool real, bool departed, int64_t timeline) {
  IsoSourceAudio stem;
  stem.sourceId = id;
  stem.timelineTimestamp100ns = timeline;
  stem.departed = departed;
  stem.channels = 1;
  if (real) {
    stem.pcm = tonePcm(960, 1);
    stem.frameCount = 960;
  }
  return stem;
}

RecordingSessionRequest twoZoomIsoRequest(const std::string& folder) {
  auto request = testRequest(folder);
  IsoSourceSelection alice;
  alice.sourceId = "zoom:101";
  alice.displayName = "Alice";
  alice.hasAudio = true;
  IsoSourceSelection carol;
  carol.sourceId = "zoom:102";
  carol.displayName = "Carol";
  carol.hasAudio = true;
  request.isoSources = {alice, carol};
  return request;
}

// Synthetic timeline: the sink stamps media from timelineTimestamp100ns (same
// steady-clock/100ns domain as its own now100ns()), so durations depend on the
// tick index, never on how fast the host (or a VM software encoder) runs.
int64_t steadyNow100ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
}
constexpr int64_t kTick100ns = 200000;  // 20 ms

// One 20 ms tick of a live two-guest show: Carol always live; Alice live or not.
void departureTick(IEncoderSink& encoder, int64_t& frameId, int64_t base, int tickIndex,
                   bool aliceLive, bool aliceDeparted) {
  ++frameId;
  const int64_t ts = base + static_cast<int64_t>(tickIndex) * kTick100ns;
  std::vector<IsoSourceVideoFrame> video;
  video.push_back({"zoom:102", "Carol", isoI420Frame("zoom:102", frameId, 100), ts});
  // A departed guest delivers no new pictures; the worker resubmits the last
  // frame (same id), which the per-source dedup swallows.
  video.push_back({"zoom:101", "Alice", isoI420Frame("zoom:101", aliceLive ? frameId : 1, 90), ts});
  encoder.submitIsoVideo(video);
  encoder.submitIsoAudio({stemTick("zoom:101", aliceLive, aliceDeparted, ts),
                          stemTick("zoom:102", true, false, ts)});
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

const IsoStreamStatus& isoStatus(const OutputSession& s, const std::string& id) {
  for (const auto& st : s.isoStreams) if (st.sourceId == id) return st;
  static const IsoStreamStatus none;
  return none;
}
}  // namespace

TEST(AvfEncoderRecording, DepartedIsoFinalizesAtItsRealDurationWhileSiblingKeepsGrowing) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-departed");
  encoder->configureRecording(twoZoomIsoRequest(dir.string()));
  (void)encoder->start({"recording"}, {"zoom:101", "zoom:102"});
  int64_t frameId = 1;
  const int64_t base = steadyNow100ns();
  int tick = 0;
  for (int i = 0; i < 25; ++i) departureTick(*encoder, frameId, base, tick++, true, false);   // together: 0.5 s
  for (int i = 0; i < 125; ++i) departureTick(*encoder, frameId, base, tick++, false, true);  // Alice gone: to 3.0 s
  encoder->stopRecording();

  const auto session = encoder->session();
  const auto& alice = isoStatus(session, "zoom:101");
  const auto& carol = isoStatus(session, "zoom:102");
  EXPECT_TRUE(alice.warning.empty()) << alice.warning;
  const auto aliceSecs = corevideo::testing::mp4DurationSeconds(alice.path);
  const auto carolSecs = corevideo::testing::mp4DurationSeconds(carol.path);
  std::ostringstream m;
  m << "aliceSecs=" << aliceSecs << " carolSecs=" << carolSecs
    << " alice{video=" << alice.videoFrameCount << " audio=" << alice.audioSampleCount
    << " droppedVideo=" << alice.droppedVideoFrames << " droppedAudio=" << alice.droppedAudioPackets
    << "} carol{video=" << carol.videoFrameCount << " audio=" << carol.audioSampleCount
    << " droppedVideo=" << carol.droppedVideoFrames << " droppedAudio=" << carol.droppedAudioPackets << "}";
  std::fprintf(stderr, "[departed-iso] %s\n", m.str().c_str());
  EXPECT_GE(aliceSecs, 0.3) << m.str();
  EXPECT_LE(aliceSecs, 0.9) << "departed ISO kept growing with silence until Stop: " << m.str();
  EXPECT_GE(carolSecs, 2.6) << "the present guest must keep recording: " << m.str();
  // The discriminating property: Alice stopped growing while Carol kept going.
  EXPECT_LT(aliceSecs, carolSecs - 1.5) << m.str();
  // Audio counts are PCM submitted (25 live ticks vs 150), not wall time.
  EXPECT_LT(alice.audioSampleCount, 48000 * 1.4) << m.str();
  EXPECT_GT(carol.audioSampleCount, 48000 * 2.4) << m.str();
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(alice.path);
  EXPECT_TRUE(decoded.error.empty()) << decoded.error;  // finalized and playable
  EXPECT_GT(decoded.frames.size(), 0u);
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, DepartedIsoThatReturnsResumesTheSameFileAndBridgesTheGap) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-returned");
  encoder->configureRecording(twoZoomIsoRequest(dir.string()));
  (void)encoder->start({"recording"}, {"zoom:101", "zoom:102"});
  int64_t frameId = 1;
  const int64_t base = steadyNow100ns();
  int tick = 0;
  for (int i = 0; i < 25; ++i) departureTick(*encoder, frameId, base, tick++, true, false);
  const auto atDeparture = isoStatus(encoder->session(), "zoom:101").audioSampleCount;
  for (int i = 0; i < 50; ++i) departureTick(*encoder, frameId, base, tick++, false, true);       // ~1 s gone
  EXPECT_EQ(isoStatus(encoder->session(), "zoom:101").audioSampleCount, atDeparture)
      << "no silence while departed";
  for (int i = 0; i < 25; ++i) departureTick(*encoder, frameId, base, tick++, true, false);  // back
  encoder->stopRecording();

  const auto session = encoder->session();
  const auto& alice = isoStatus(session, "zoom:101");
  EXPECT_TRUE(alice.warning.empty()) << alice.warning;
  // Same path, one file: it spans the whole take because the gap was bridged.
  EXPECT_EQ(fs::path(alice.path).filename().string().rfind("ISO-01-Alice", 0), 0u);
  EXPECT_GT(corevideo::testing::mp4DurationSeconds(alice.path), 1.8);
  EXPECT_GT(alice.audioSampleCount, atDeparture + 48000 * 0.8) << "gap not bridged on return";
  fs::remove_all(dir);
}

// I420 frame whose bottom-right quadrant is white and everything else dark grey.
VideoFrame isoQuadrantI420(const std::string& sourceId, int64_t frameId, int width, int height) {
  VideoFrame frame;
  frame.participantId = sourceId;
  frame.frameId = frameId;
  frame.i420Width = width;
  frame.i420Height = height;
  const size_t yLen = static_cast<size_t>(width) * height;
  auto planes = std::make_shared<std::vector<uint8_t>>(yLen + yLen / 2, 128);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      (*planes)[static_cast<size_t>(y) * width + x] = (x >= width / 2 && y >= height / 2) ? 235 : 60;
    }
  }
  frame.i420 = std::move(planes);
  return frame;
}

// #1203 (Windows 219ca1db): a Zoom camera ISO opens at the SELECTED resolution,
// not at whatever its first frame happens to be, and later frames of another
// size are scaled (aspect-fit), never cropped.
TEST(AvfEncoderRecording, ZoomIsoOpensAtSelectedSizeAndScalesLaterFramesWithoutCropping) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-selected-size");
  auto request = testRequest(dir.string());
  IsoSourceSelection guest;
  guest.sourceId = "zoom:1";
  guest.displayName = "Guest";
  guest.hasAudio = false;
  guest.targetWidth = 1280;
  guest.targetHeight = 720;
  request.isoSources = {guest};
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {"zoom:1"});

  // First delivered frame is 640x360 (a guest still on a low tier), the rest 1080p.
  for (int i = 1; i <= 12; ++i) {
    encoder->submit(frameWithFullBgra(i, 640, 360));
    const bool low = i == 1;
    encoder->submitIsoVideo({{"zoom:1", "Guest",
                              isoQuadrantI420("zoom:1", i, low ? 640 : 1920, low ? 360 : 1080)}});
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
  }
  encoder->stopRecording();
  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  ASSERT_TRUE(session.isoStreams[0].warning.empty()) << session.isoStreams[0].warning;
  ASSERT_GT(session.isoStreams[0].videoFrameCount, 2);

  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(session.isoStreams[0].path);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  EXPECT_EQ(decoded.width, 1280);
  EXPECT_EQ(decoded.height, 720);
  ASSERT_GT(decoded.frames.size(), 2u);
  const auto& last = decoded.frames.back();
  const auto luma = [&](int x, int y) {
    const size_t o = (static_cast<size_t>(y) * decoded.width + x) * 4u;
    return (last[o] + last[o + 1] + last[o + 2]) / 3;
  };
  // The white quadrant survives the scale (it is absent under a top-left crop).
  EXPECT_GT(luma(960, 540), 180) << "bottom-right quadrant missing: frame was cropped";
  EXPECT_LT(luma(320, 180), 110) << "top-left quadrant should stay dark";
  EXPECT_LT(luma(960, 180), 110);
  EXPECT_LT(luma(320, 540), 110);
  fs::remove_all(dir);
}

// Windows ruling: no BGRA scaler, so a size change after open is refused with a
// named warning instead of being cropped into the file.
TEST(AvfEncoderRecording, BgraIsoSizeChangeAfterOpenIsRefusedNotCropped) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("iso-bgra-resize");
  auto request = isoRequest(dir.string());
  request.isoSources = {request.isoSources[1]};  // capture:cam1 (BGRA, video-only)
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {"capture:cam1"});
  encoder->submitIsoVideo({{"capture:cam1", "Bob Jones", isoBgraFrame("capture:cam1", 1)}});
  auto bigger = isoBgraFrame("capture:cam1", 2);
  bigger.pixelWidth = 512;
  bigger.pixelHeight = 288;
  bigger.pixelStride = 512 * 4;
  bigger.pixels = std::make_shared<std::vector<uint8_t>>(512u * 288u * 4u, 0x80);
  encoder->submitIsoVideo({{"capture:cam1", "Bob Jones", bigger}});
  encoder->stopRecording();
  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  EXPECT_EQ(session.isoStreams[0].videoFrameCount, 1);
  EXPECT_NE(session.isoStreams[0].warning.find("changed size 512x288"), std::string::npos)
      << session.isoStreams[0].warning;
  // The warning reaches the triage summary and support bundle: it names the source id, never the
  // guest (a bare display name cannot be scrubbed downstream). Same for the session-wide warning.
  EXPECT_NE(session.isoStreams[0].warning.find("capture:cam1"), std::string::npos) << session.isoStreams[0].warning;
  EXPECT_EQ(session.isoStreams[0].warning.find("Bob"), std::string::npos) << session.isoStreams[0].warning;
  EXPECT_EQ(session.recordingWarning.find("Bob"), std::string::npos) << session.recordingWarning;
  fs::remove_all(dir);
}

}  // namespace

// ── O2 (2026-11-22 settings quick wins): scale not crop, HEVC, honest AV1 ──

namespace {

// A Program frame whose bottom-right quadrant is bright (BGRA 230) and the rest
// dark (BGRA 30). Fixture invariant: every check samples a quadrant CENTRE, so
// the scaler's edge filtering never decides a verdict.
ProgramFrame quadrantProgramFrame(int64_t frameNumber, int width, int height) {
  ProgramFrame frame;
  frame.frameNumber = frameNumber;
  frame.width = width;
  frame.height = height;
  frame.programFullBgra.width = width;
  frame.programFullBgra.height = height;
  frame.programFullBgra.bgra.assign(static_cast<size_t>(width) * height * 4u, 30);
  for (int y = height / 2; y < height; ++y) {
    for (int x = width / 2; x < width; ++x) {
      const size_t o = (static_cast<size_t>(y) * width + x) * 4u;
      frame.programFullBgra.bgra[o + 0] = frame.programFullBgra.bgra[o + 1] = frame.programFullBgra.bgra[o + 2] = 230;
      frame.programFullBgra.bgra[o + 3] = 255;
    }
  }
  return frame;
}

int lumaAt(const corevideo::testing::DecodedMp4Video& decoded, int x, int y) {
  const auto& last = decoded.frames.back();
  const size_t o = (static_cast<size_t>(y) * decoded.width + x) * 4u;
  return (last[o] + last[o + 1] + last[o + 2]) / 3;
}

std::string recordProgram(IEncoderSink& encoder, const std::string& folder, int srcW, int srcH,
                          const std::string& codec = "h264") {
  auto request = testRequest(folder);  // writer 640x360
  request.videoCodec = codec;
  encoder.configureRecording(request);
  (void)encoder.start({"recording"}, {});
  for (int i = 1; i <= 12; ++i) {
    encoder.submit(quadrantProgramFrame(i, srcW, srcH));
    const auto pcm = tonePcm(960, 2);
    encoder.submitAudio(pcm.data(), 960, 2, 48000);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  encoder.stopRecording();
  return encoder.session().recordingArtifactPath;
}

bool fileContains(const std::string& path, const std::string& needle) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return false;
  std::string bytes;
  char chunk[65536];
  size_t read = 0;
  while ((read = std::fread(chunk, 1, sizeof(chunk), file)) > 0) bytes.append(chunk, read);
  std::fclose(file);
  return bytes.find(needle) != std::string::npos;
}

}  // namespace

// A 1280x720 Program into a 640x360 recording is scaled: the bright quadrant
// lands bottom-right. Mutation: restore the top-left crop -> the crop shows only
// the source's dark top-left quadrant, so (480,270) reads dark -> red.
TEST(AvfEncoderRecording, ProgramScalesToTheRequestedSizeWithoutCropping) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("o2-scale");
  const auto path = recordProgram(*encoder, dir.string(), 1280, 720);
  ASSERT_FALSE(path.empty());
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(path);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  ASSERT_EQ(decoded.width, 640);
  ASSERT_EQ(decoded.height, 360);
  ASSERT_FALSE(decoded.frames.empty());
  EXPECT_GT(lumaAt(decoded, 480, 270), 180) << "bottom-right quadrant missing: Program was cropped";
  EXPECT_LT(lumaAt(decoded, 160, 90), 80);
  EXPECT_LT(lumaAt(decoded, 480, 90), 80);
  EXPECT_LT(lumaAt(decoded, 160, 270), 80);
  fs::remove_all(dir);
}

// A 4:3 source (960x720) into 16:9 (640x360) is letterboxed: fit 480x360 centred,
// so x<80 and x>=560 are black bars. Mutation: stretch to the full width -> the
// bars carry picture -> red.
TEST(AvfEncoderRecording, ProgramLetterboxesAnotherAspect) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("o2-letterbox");
  const auto path = recordProgram(*encoder, dir.string(), 960, 720);
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(path);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  ASSERT_FALSE(decoded.frames.empty());
  EXPECT_LT(lumaAt(decoded, 40, 270), 20) << "left bar should be black";
  EXPECT_LT(lumaAt(decoded, 600, 270), 20) << "right bar should be black";
  EXPECT_GT(lumaAt(decoded, 440, 270), 180) << "bright quadrant inside the fitted picture";
  EXPECT_GT(lumaAt(decoded, 200, 90), 20) << "the dark source picture is not a bar";
  fs::remove_all(dir);
}

// H.265 is honoured and written as an hvc1 track; the session says h265.
// Mutation: ignore the codec (always H.264) -> no hvc1 box, session h264 -> red.
TEST(AvfEncoderRecording, HevcRecordingWritesAnHvc1Track) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("o2-hevc");
  const auto path = recordProgram(*encoder, dir.string(), 640, 360, "h265");
  const auto session = encoder->session();
  ASSERT_EQ(session.recordingStatus, "stopped") << session.recordingWarning;
  EXPECT_GT(session.recordingVideoFrameCount, 0);
  EXPECT_EQ(session.recordingVideoCodec, "h265");
  EXPECT_EQ(session.codec, "h265") << "recording.encoder.codec must name the codec written (review #3)";
  EXPECT_TRUE(fileContains(path, "hvc1")) << "no hvc1 sample entry: the track is not HEVC";
  EXPECT_FALSE(fileContains(path, "avc1")) << "an H.264 track was written for an H.265 request";
  fs::remove_all(dir);
}

// AV1 is refused at open, loudly, and nothing is written as H.264.
// Mutation: fall back to H.264 -> the take records and the status is not failed -> red.
TEST(AvfEncoderRecording, Av1RecordingIsRefusedLoudly) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("o2-av1");
  auto request = testRequest(dir.string());
  request.videoCodec = "av1";
  encoder->configureRecording(request);
  const auto started = encoder->start({"recording"}, {});
  EXPECT_EQ(started.recordingStatus, "failed");
  EXPECT_NE(started.recordingWarning.find("AV1"), std::string::npos) << started.recordingWarning;
  recordSomeAv(*encoder, 3);
  EXPECT_EQ(encoder->session().recordingVideoFrameCount, 0);
  bool anyMedia = false;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const auto ext = it->path().extension();
    anyMedia = anyMedia || ext == ".mp4" || ext == ".mov";
  }
  EXPECT_FALSE(anyMedia) << "an AV1 refusal must not leave a media file behind";
  fs::remove_all(dir);
}

// The session reports the real container. Mutation: the "mp4" literal -> red.
TEST(AvfEncoderRecording, MovReportsItsRealContainerAndCodec) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("o2-mov-report");
  auto request = testRequest(dir.string());
  request.format = "mov";
  encoder->configureRecording(request);
  const auto started = encoder->start({"recording"}, {});
  EXPECT_EQ(started.recordingFormat, "mov");
  EXPECT_EQ(started.recordingContainerFormat, "mov");
  EXPECT_EQ(started.recordingVideoCodec, "h264");
  EXPECT_EQ(started.codec, "h264");
  encoder->stopRecording();
  fs::remove_all(dir);
}

// O2 follow-up: the recording codec reaches the ISO writers too, so an operator
// who picks H.265 gets HEVC ISOs fed NV12 (Zoom). Prove that path writes real
// frames into an hvc1 track at the selected size — the HEVC test above only
// covers Program's BGRA input. Mutation: force ISO writers to H.264 -> no hvc1.
TEST(AvfEncoderRecording, HevcZoomIsoWritesNv12FramesIntoAnHvc1Track) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("o2-iso-hevc");
  auto request = testRequest(dir.string());
  request.videoCodec = "h265";
  IsoSourceSelection guest;
  guest.sourceId = "zoom:1";
  guest.displayName = "Guest";
  guest.hasAudio = false;
  guest.targetWidth = 1280;
  guest.targetHeight = 720;
  request.isoSources = {guest};
  encoder->configureRecording(request);
  (void)encoder->start({"recording"}, {"zoom:1"});
  for (int i = 1; i <= 12; ++i) {
    encoder->submit(frameWithFullBgra(i, 640, 360));
    encoder->submitIsoVideo({{"zoom:1", "Guest", isoQuadrantI420("zoom:1", i, 1920, 1080)}});
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
  }
  encoder->stopRecording();
  const auto session = encoder->session();
  ASSERT_EQ(session.isoStreams.size(), 1u);
  ASSERT_TRUE(session.isoStreams[0].warning.empty()) << session.isoStreams[0].warning;
  EXPECT_GT(session.isoStreams[0].videoFrameCount, 2);
  EXPECT_TRUE(fileContains(session.isoStreams[0].path, "hvc1")) << "the ISO track is not HEVC";
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(session.isoStreams[0].path);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  EXPECT_EQ(decoded.width, 1280);
  EXPECT_EQ(decoded.height, 720);
  ASSERT_FALSE(decoded.frames.empty());
  EXPECT_GT(lumaAt(decoded, 960, 540), 180) << "the scaled bright quadrant survived the HEVC encode";
  fs::remove_all(dir);
}

// ── Stage 2 Task 8 (S5a): buffered frames carry their own picture ────────────
// Production path: AsyncEncoderSink::submit -> AVFoundationEncoderSink::submit
// (what MediaCore::renderVideoOutputTick calls with a delivered frame). The
// pixel buffers are built here the way the Metal recording pool makes them
// (IOSurface-backed BGRA at canvas size). No wall-clock assertion.
namespace {

constexpr int kRecW = 1920, kRecH = 1080;
constexpr int64_t kFirstDeadline100ns = 10'700'000;  // depth-3 slot 0 (plan fixture table)
constexpr int64_t kPeriod100ns = 166'667;

// Counter bands for `identity`: rows [0, 32) white for a set bit, the bottom 32
// rows the complement, mid-grey (128) elsewhere. White 255, black 0.
std::shared_ptr<const void> counterPixelBuffer(uint32_t identity) {
  CFDictionaryRef empty = CFDictionaryCreate(nullptr, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  const void* keys[] = {kCVPixelBufferIOSurfacePropertiesKey};
  const void* values[] = {empty};
  CFDictionaryRef attrs = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  CVPixelBufferRef buffer = nullptr;
  CVPixelBufferCreate(nullptr, kRecW, kRecH, kCVPixelFormatType_32BGRA, attrs, &buffer);
  CFRelease(attrs);
  CFRelease(empty);
  if (!buffer) return nullptr;
  CVPixelBufferLockBaseAddress(buffer, 0);
  auto* base = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
  const size_t stride = CVPixelBufferGetBytesPerRow(buffer);
  const int cellWidth = (kRecW / corevideo::modules::kDeliveryCounterCells) & ~1;
  for (int y = 0; y < kRecH; ++y) {
    uint8_t* row = base + static_cast<size_t>(y) * stride;
    for (int x = 0; x < kRecW; ++x) {
      uint8_t v = 128;
      const int cell = x / cellWidth;
      if (cell < corevideo::modules::kDeliveryCounterCells && (y < 32 || y >= kRecH - 32)) {
        const bool bit = corevideo::modules::deliveryCounterBit(identity, cell);
        v = (y < 32 ? bit : !bit) ? 255 : 0;
      }
      row[x * 4 + 0] = v; row[x * 4 + 1] = v; row[x * 4 + 2] = v; row[x * 4 + 3] = 255;
    }
  }
  CVPixelBufferUnlockBaseAddress(buffer, 0);
  return std::shared_ptr<const void>(buffer, [](const void* p) {
    CVPixelBufferRelease(static_cast<CVPixelBufferRef>(const_cast<void*>(p)));
  });
}

// The identity in a decoded BGRA frame, read from rows 16 and height-16 with a
// 128 threshold by the documented rule (cells 0/35 light, 1/34 dark, cell c in
// 2..33 is bit c-2; the bottom row is the complement). -1 if it does not decode.
int64_t decodedIdentity(const std::vector<uint8_t>& bgra, int width, int height) {
  const int cellWidth = (width / 36) & ~1;
  uint32_t value = 0;
  for (int cell = 0; cell < 36; ++cell) {
    const size_t x = static_cast<size_t>(cell * cellWidth + cellWidth / 2);
    const bool top = bgra[(static_cast<size_t>(16) * width + x) * 4 + 1] > 128;
    const bool bottom = bgra[(static_cast<size_t>(height - 16) * width + x) * 4 + 1] > 128;
    if (top == bottom) return -1;
    if (cell == 0 || cell == 35) { if (!top) return -1; }
    else if (cell == 1 || cell == 34) { if (top) return -1; }
    else if (top) value |= uint32_t{1} << (cell - 2);
  }
  return value;
}

ProgramFrame bufferedFrame(int64_t i, bool withPicture) {
  ProgramFrame frame;
  frame.width = kRecW;
  frame.height = kRecH;
  frame.frameNumber = frame.programTick = frame.deliverySequence = i;
  frame.timelineTimestamp100ns = kFirstDeadline100ns + (i - 1) * kPeriod100ns;
  frame.productionSlot = i - 1;
  frame.recordingTakeId = 1;  // composed for the take (review round 1: the stamp)
  if (withPicture) frame.recordingPixelBuffer = counterPixelBuffer(static_cast<uint32_t>(i));
  return frame;
}

RecordingSessionRequest bufferedRequest(const std::string& folder) {
  auto request = testRequest(folder);
  request.width = kRecW;
  request.height = kRecH;
  request.fps = 60;
  request.targetBitrateMbps = 12.0;
  return request;
}

// Through the async writer, one frame at a time (each drained before the next,
// so the queue never drops and the test measures the writer, not the queue),
// handed over at the Program rate as the video output thread does. Back to back
// (no pacing) the hardware encoder's input reports not-ready for a few frames
// and they are dropped and counted (measured: 4 of 30), which is the D8 rule
// working, not what these tests are about. Pacing only; nothing here asserts
// on time (30 frames = 0.5 s).
OutputSession recordThroughAsyncSink(const std::string& folder, const std::vector<ProgramFrame>& frames) {
  auto inner = createAVFoundationEncoderSink();
  if (!inner) return {};
  AsyncEncoderSink sink(std::move(inner));
  sink.configureRecording(bufferedRequest(folder));
  (void)sink.start({"recording"}, {});
  EXPECT_TRUE(sink.drainForTest(std::chrono::seconds(10)));
  auto next = std::chrono::steady_clock::now();
  for (const auto& frame : frames) {
    std::this_thread::sleep_until(next);
    next += std::chrono::microseconds(16'667);
    sink.submit(frame);
    EXPECT_TRUE(sink.drainForTest(std::chrono::seconds(10)));
  }
  sink.stopRecording();
  EXPECT_TRUE(sink.drainForTest(std::chrono::seconds(20)));
  return sink.session();
}

}  // namespace

TEST(AvfEncoderRecording, BufferedFramesAreMuxedOnceEachWithDeadlinePts) {
  if (!createAVFoundationEncoderSink()) return;
  const auto dir = freshTempDir("buffered-pts");
  std::vector<ProgramFrame> frames;
  for (int64_t i = 1; i <= 30; ++i) frames.push_back(bufferedFrame(i, true));
  ASSERT_EQ(frames.back().timelineTimestamp100ns, 15'533'343);
  const auto session = recordThroughAsyncSink(dir.string(), frames);
  frames.clear();  // the writer must not depend on the caller's references
  EXPECT_EQ(session.recordingDroppedNoPicture, 0);
  EXPECT_EQ(session.recordingDroppedNotReady, 0);
  EXPECT_EQ(session.recordingAppendFailures, 0);
  ASSERT_FALSE(session.recordingArtifactPath.empty());
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(session.recordingArtifactPath);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  ASSERT_EQ(decoded.width, kRecW);
  ASSERT_EQ(decoded.frames.size(), 30u);
  for (size_t k = 0; k < decoded.frames.size(); ++k)
    EXPECT_EQ(decodedIdentity(decoded.frames[k], decoded.width, decoded.height), static_cast<int64_t>(k) + 1)
        << "decoded frame " << k;
  const auto extents = corevideo::testing::mp4TrackExtents(session.recordingArtifactPath);
  ASSERT_TRUE(extents.video.present);
  EXPECT_EQ(extents.video.samples, 30u);
  // Presentation order (firstPts/lastPts are decode order). The container adds
  // a constant composition offset for B-frames; the SPAN is the deadlines'.
  ASSERT_EQ(extents.video.pts.size(), 30u);
  EXPECT_NEAR(extents.video.pts.back() - extents.video.pts.front(), 0.4833343, 0.001)
      << "PTS are the scheduled deadlines";
  for (size_t k = 1; k < extents.video.pts.size(); ++k)
    EXPECT_NEAR(extents.video.pts[k] - extents.video.pts[k - 1], 1.0 / 60.0, 0.001) << "sample " << k;
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, ABufferedFrameWithNoPictureIsCountedNotFilled) {
  if (!createAVFoundationEncoderSink()) return;
  const auto dir = freshTempDir("buffered-no-picture");
  std::vector<ProgramFrame> frames;
  for (int64_t i = 1; i <= 30; ++i) {
    const bool missing = i == 10 || i == 11;
    frames.push_back(bufferedFrame(i, !missing));
    if (missing) {  // a thumbnail is available, and must never be used
      frames.back().preview.width = 320;
      frames.back().preview.height = 180;
      frames.back().preview.bgra.assign(320u * 180u * 4u, 0xff);
    }
  }
  const auto session = recordThroughAsyncSink(dir.string(), frames);
  EXPECT_EQ(session.recordingDroppedNoPicture, 2);
  EXPECT_EQ(session.recordingFirstNoPictureSequence, 10);
  EXPECT_EQ(session.recordingDroppedNotReady, 0);
  EXPECT_EQ(session.recordingVideoFrameCount, 28);
  const auto decoded = corevideo::testing::decodeMp4VideoToBgra(session.recordingArtifactPath);
  ASSERT_TRUE(decoded.error.empty()) << decoded.error;
  ASSERT_EQ(decoded.frames.size(), 28u);
  std::vector<int64_t> identities;
  for (const auto& f : decoded.frames) {
    identities.push_back(decodedIdentity(f, decoded.width, decoded.height));
    const size_t centre = (static_cast<size_t>(decoded.height / 2) * decoded.width + decoded.width / 2) * 4;
    EXPECT_LT(f[centre + 1], 200) << "a white thumbnail reached the file";
  }
  std::vector<int64_t> expected;
  for (int64_t i = 1; i <= 30; ++i) if (i != 10 && i != 11) expected.push_back(i);
  EXPECT_EQ(identities, expected);
  const auto extents = corevideo::testing::mp4TrackExtents(session.recordingArtifactPath);
  EXPECT_EQ(extents.video.samples, 28u);
  ASSERT_EQ(extents.video.pts.size(), 28u);
  EXPECT_NEAR(extents.video.pts.back() - extents.video.pts.front(), 0.4833343, 0.001);
  // Identities 9 and 12 are decoded frames 8 and 9 (0-based): a PTS gap of three
  // periods, nothing padded into it.
  EXPECT_NEAR(extents.video.pts[9] - extents.video.pts[8], 0.0500001, 0.001) << "the lost slots are a PTS gap";
  EXPECT_NEAR(extents.video.pts[8] - extents.video.pts[7], 0.0166667, 0.001);
  fs::remove_all(dir);
}

TEST(AvfEncoderRecording, AnUnbufferedEmptyTapIsCountedAfterTheFirstFrame) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("unbuffered-empty-tap");
  encoder->configureRecording(testRequest(dir.string()));
  (void)encoder->start({"recording"}, {});
  for (int64_t i = 1; i <= 8; ++i) {
    ProgramFrame frame = (i == 1 || i == 5) ? ProgramFrame{} : frameWithFullBgra(i, 640, 360);
    frame.frameNumber = i;
    encoder->submit(frame);
  }
  const auto session = encoder->session();
  EXPECT_EQ(session.recordingDroppedNoPicture, 1) << "the first tick after start is by design empty; the fifth is a loss";
  EXPECT_EQ(session.recordingFirstNoPictureSequence, 0) << "an unbuffered frame carries no delivery sequence";
  EXPECT_EQ(session.recordingVideoFrameCount, 6);
  encoder->stopRecording();
  // start() resets the counters with the rest of the session.
  (void)encoder->start({"recording"}, {});
  EXPECT_EQ(encoder->session().recordingDroppedNoPicture, 0);
  encoder->stopRecording();
  fs::remove_all(dir);
}

// Review round 1 (spec 6.6, fix 4): a buffered slot that was not composed for
// the take (no stamp: composed before Start) is not the recording's: nothing is
// written and nothing counted. A stamped slot the pool refused is counted by the
// output thread, not here. A stamped slot the writer can give no presentation
// time (deadline before the take's epoch) is counted (noPts), and every frame
// handed to a take whose writer failed is counted (appendFailed).
TEST(AvfEncoderRecording, BufferedFramesOutsideTheTakeAreNotCountedAndUntimedOrFailedOnesAre) {
  MAKE_ENCODER_OR_SKIP(encoder);
  const auto dir = freshTempDir("buffered-loss-reasons");
  encoder->configureRecording(bufferedRequest(dir.string()));
  (void)encoder->start({"recording"}, {});
  auto unstamped = bufferedFrame(1, false);
  unstamped.recordingTakeId = 0;
  encoder->submit(unstamped);
  auto refused = bufferedFrame(2, false);
  refused.recordingDerivativeRefused = true;
  encoder->submit(refused);
  auto s = encoder->session();
  EXPECT_EQ(s.recordingDroppedNoPicture, 0) << "a slot composed before Start (or one the pool refused) counted here";
  encoder->submit(bufferedFrame(4, true));   // the epoch is frame 4's deadline
  encoder->submit(bufferedFrame(3, true));   // an earlier deadline: no presentation time
  s = encoder->session();
  EXPECT_EQ(s.recordingVideoFrameCount, 1);
  EXPECT_EQ(s.recordingDroppedNoPts, 1);
  EXPECT_EQ(s.recordingFirstNoPtsSequence, 3);
  encoder->stopRecording();
  // A take whose writer never opened: every frame handed to it is counted.
  auto failed = createAVFoundationEncoderSink();
  failed->configureRecording(testRequest("/dev/null/not-a-directory"));
  (void)failed->start({"recording"}, {});
  ASSERT_EQ(failed->session().recordingStatus, "failed");
  failed->submit(bufferedFrame(7, true));
  failed->submit(bufferedFrame(8, true));
  EXPECT_EQ(failed->session().recordingAppendFailures, 2);
  EXPECT_EQ(failed->session().recordingFirstAppendFailureSequence, 7);
  fs::remove_all(dir);
}

#endif  // COREVIDEO_WITH_AVF_ENCODER
