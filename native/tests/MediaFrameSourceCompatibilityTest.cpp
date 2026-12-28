#include "modules/Interfaces.h"
#include "modules/MediaVideoPresentation.h"
#include "core/MediaTransports.h"
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
#include "modules/D3DVideoFrame.h"
#include <dxgi1_4.h>
#include <psapi.h>
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <vector>
#include <thread>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cmath>

TEST(MediaFrameSourceCompatibility, DecodesConfiguredProductionMov) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const char* configuredPath = std::getenv("COREVIDEO_TEST_PRODUCTION_MOV");
  if (configuredPath == nullptr || *configuredPath == '\0') {
    return;  // Opt-in integration evidence; unit/CI machines need no media fixture.
  }

  auto source = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  ASSERT_TRUE(source != nullptr);
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video";
  request.sourceId = "media:production-mov";
  request.assetId = "production-mov";
  request.assetKind = "stinger";
  request.assetPath = configuredPath;
  request.playing = true;
  request.loop = true;

  std::vector<corevideo::modules::VideoFrame> frames;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (frames.empty() && std::chrono::steady_clock::now() < deadline) {
    frames = source->pollMediaFrames(request, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (frames.empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }

  ASSERT_TRUE(!frames.empty());
  EXPECT_TRUE(frames.front().hasPixels());
  // #1670: the software path decodes at the clip's own size capped at the
  // canvas; with no canvas in the request that is the core's default 1080p.
  EXPECT_GT(frames.front().pixelWidth, 0);
  EXPECT_LE(frames.front().pixelWidth, 1920);
  EXPECT_LE(frames.front().pixelHeight, 1080);
  EXPECT_EQ(frames.front().pixelStride, frames.front().pixelWidth * 4);
  EXPECT_TRUE(source->warnings().empty());

  const auto firstFrameId = frames.front().frameId;
  const auto advanceDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (frames.front().frameId <= firstFrameId &&
         std::chrono::steady_clock::now() < advanceDeadline) {
    auto next = source->pollMediaFrames(request, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (!next.empty()) {
      frames = std::move(next);
    }
    if (frames.front().frameId <= firstFrameId) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
  EXPECT_GT(frames.front().frameId, firstFrameId);

  // A caller can supply the fixture's frame count to turn this smoke test
  // into a real loop-boundary proof. The check remains opt-in because large
  // production backdrops can take several seconds of wall time at -re speed.
  const char* configuredLoopFrameCount =
      std::getenv("COREVIDEO_TEST_PRODUCTION_MOV_FIRST_LOOP_FRAMES");
  if (configuredLoopFrameCount != nullptr && *configuredLoopFrameCount != '\0') {
    const auto firstLoopFrameCount = std::strtoull(configuredLoopFrameCount, nullptr, 10);
    ASSERT_TRUE(firstLoopFrameCount > 0);
    const auto loopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (frames.front().frameId <= firstLoopFrameCount &&
           std::chrono::steady_clock::now() < loopDeadline) {
      auto next = source->pollMediaFrames(request, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
      if (!next.empty()) {
        frames = std::move(next);
      }
      if (frames.front().frameId <= firstLoopFrameCount) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    }
    EXPECT_GT(frames.front().frameId, firstLoopFrameCount);
    EXPECT_TRUE(source->warnings().empty());
  }

  // This fixture is a video-only production backdrop. Lack of an audio stream
  // is valid media, not an operator warning.
  const auto audio = source->pollMediaAudioFrames(request, 33);
  EXPECT_TRUE(audio.empty());
  EXPECT_TRUE(source->warnings().empty());
#endif
}

TEST(MediaFrameSourceCompatibility, DecodedAudioUsesCanonicalLayerRoutingIdentity) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  // A tiny real PCM WAV exercises the MF decoder without an external fixture,
  // ffmpeg process, or a mock that could duplicate the identity bug.
  const auto path = std::filesystem::temp_directory_path() / ("corevideo-audio-identity-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
  struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); } } cleanup{path};
  {
    std::ofstream file(path, std::ios::binary);
    const auto word = [&](uint32_t value, int bytes) {
      for (int n = 0; n < bytes; ++n) file.put(static_cast<char>((value >> (n * 8)) & 255));
    };
    constexpr uint32_t samples = 4800, dataBytes = samples * 2;
    file.write("RIFF", 4); word(36 + dataBytes, 4); file.write("WAVEfmt ", 8);
    word(16, 4); word(1, 2); word(1, 2); word(48000, 4); word(96000, 4); word(2, 2); word(16, 2);
    file.write("data", 4); word(dataBytes, 4);
    for (uint32_t n = 0; n < samples; ++n) word(n % 48 < 24 ? 8192 : static_cast<uint16_t>(-8192), 2);
    ASSERT_TRUE(file.good());
  }
  auto source = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  ASSERT_TRUE(source != nullptr);
  corevideo::modules::MediaDecodeRequest explicitRequest;
  explicitRequest.kind = "media-video"; explicitRequest.assetId = "asset-one";
  explicitRequest.sourceId = "media:custom-route"; explicitRequest.assetPath = path.string();
  explicitRequest.playing = true;
  auto fallbackRequest = explicitRequest;
  fallbackRequest.sourceId.clear(); fallbackRequest.assetId = "asset-two";
  std::vector<corevideo::modules::AudioFrame> frames;
  bool sawExplicit = false, sawFallback = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while ((!sawExplicit || !sawFallback) && std::chrono::steady_clock::now() < deadline) {
    for (const auto& clip : {explicitRequest, fallbackRequest})
    for (auto& frame : source->pollMediaAudioFrames(clip, 100)) {
      if (frame.participantId == "media:custom-route" && !sawExplicit) { frames.push_back(frame); sawExplicit = true; }
      if (frame.participantId == "media:asset-two" && !sawFallback) { frames.push_back(frame); sawFallback = true; }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(sawExplicit && sawFallback);
  if (frames.size() != 2u) return;
  if (frames[0].participantId != "media:custom-route") std::swap(frames[0], frames[1]);
  EXPECT_EQ(frames[0].participantId, "media:custom-route");
  EXPECT_EQ(frames[1].participantId, "media:asset-two");
  for (const auto& frame : frames) {
    EXPECT_TRUE(frame.sampleCount > 0);
    EXPECT_TRUE(!frame.pcm.empty());
    bool nonSilent = false;
    for (const auto sample : frame.pcm) nonSilent = nonSilent || sample > 0.01f || sample < -0.01f;
    EXPECT_TRUE(nonSilent);
  }
#endif
}

TEST(MediaFrameSourceCompatibility, ConfiguredFlashFixtureKeepsAllVideoPulseEdgesAtSourceCadence) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto* fixture = std::getenv("COREVIDEO_TEST_FLASH_BEEP");
  if (!fixture || !*fixture) return; // Explicit real1080p60 H264 fixture from the recorded A/V harness.
  auto source = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  ASSERT_TRUE(source != nullptr);
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.sourceId = "media:flash-probe"; request.assetId = "flash-probe";
  request.assetPath = fixture; request.playing = true;
  const auto anchor = std::chrono::steady_clock::now();
  std::vector<double> starts, widths;
  bool white = false;
  for (int tick = 0; tick < 540; ++tick) {
    const auto scheduled = anchor + std::chrono::nanoseconds(tick * 1000000000LL / 60);
    std::this_thread::sleep_until(scheduled);
    const auto pts = std::chrono::duration_cast<std::chrono::nanoseconds>(scheduled.time_since_epoch()).count() / 100;
    const auto frames = source->pollMediaFramesAt100ns(request, pts);
    if (frames.empty()) continue;
    const auto& frame = frames.front();
    ASSERT_TRUE(frame.hasPixels());
    const auto center = static_cast<size_t>(frame.pixelHeight / 2) * frame.pixelStride + static_cast<size_t>(frame.pixelWidth / 2) * 4;
    const bool currentWhite = (*frame.pixels)[center] >= 180;
    const double elapsed = tick / 60.0;
    if (currentWhite && !white) starts.push_back(elapsed);
    if (!currentWhite && white) widths.push_back(elapsed - starts.back());
    white = currentWhite;
  }
  const double relativeStarts[] = {0, 0.5, 1.2, 2.0, 2.9, 3.9, 5.0, 6.2};
  for (size_t i = 0; i < starts.size(); ++i)
    std::fprintf(stderr, "[media-source-edge] pulse=%zu onset=%.6f width=%.6f\n", i, starts[i], i < widths.size() ? widths[i] : -1.0);
  std::fprintf(stderr, "[media-source-edge] onset_count=%zu width_count=%zu\n", starts.size(), widths.size());
  EXPECT_EQ(starts.size(), 8u); EXPECT_EQ(widths.size(), 8u);
  for (size_t i = 0; i < starts.size() && i < 8; ++i) {
    EXPECT_TRUE(std::abs((starts[i] - starts[0]) - relativeStarts[i]) <= 1.0 / 60 + 0.000001)
        << "pulse=" << i << " relative_onset=" << starts[i] - starts[0];
  }
  for (size_t i = 0; i < widths.size() && i < 8; ++i) {
    EXPECT_TRUE(std::abs(widths[i] - (i + 1) * 0.1) <= 1.0 / 60 + 0.000001)
        << "pulse=" << i << " width=" << widths[i];
  }
  EXPECT_TRUE(source->warnings().empty());
#endif
}

// #1321. The Media Foundation decoder says when its clip audio has really
// ended. Its audio reader is asynchronous: a poll with no sample ready comes
// back empty while the reader is still decoding, and the transport used to end
// a clip on that empty poll once the video was done, cutting the rest of its
// audio. mediaAudioEnded() is false while the reader is open and has not
// reported end of stream, and true once it has. With no reader (never opened,
// a failed open) it is true: the transport keeps its old rule there.
TEST(MediaFrameSourceCompatibility, MediaFoundationReportsTheRealEndOfClipAudio) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto path = std::filesystem::temp_directory_path() / ("corevideo-audio-end-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
  struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); } } cleanup{path};
  constexpr uint32_t kSamples = 48000 * 3 / 10;  // 300 ms, stereo 16-bit
  {
    std::ofstream file(path, std::ios::binary);
    const auto word = [&](uint32_t value, int bytes) {
      for (int n = 0; n < bytes; ++n) file.put(static_cast<char>((value >> (n * 8)) & 255));
    };
    constexpr uint32_t dataBytes = kSamples * 4;
    file.write("RIFF", 4); word(36 + dataBytes, 4); file.write("WAVEfmt ", 8);
    word(16, 4); word(1, 2); word(2, 2); word(48000, 4); word(192000, 4); word(4, 2); word(16, 2);
    file.write("data", 4); word(dataBytes, 4);
    for (uint32_t n = 0; n < kSamples; ++n) {
      const auto value = n % 48 < 24 ? 8192u : static_cast<uint16_t>(-8192);
      word(value, 2); word(value, 2);
    }
    ASSERT_TRUE(file.good());
  }
  auto source = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  ASSERT_TRUE(source != nullptr);
  auto* prefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(source.get());
  ASSERT_TRUE(prefetch != nullptr);
  EXPECT_TRUE(prefetch->mediaAudioEnded()) << "no clip yet: nothing to wait for";

  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.assetId = "audio-end";
  request.sourceId = "media:audio-end"; request.assetPath = path.string();
  request.playing = true;
  // Poll on a 20 ms media grid, giving the asynchronous reader real time to
  // decode between polls.
  int64_t nowMs = 1'000'000;
  int windows = 0;
  bool sawNotEndedWhileProducing = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!prefetch->mediaAudioEnded() || windows == 0) {
    ASSERT_TRUE(std::chrono::steady_clock::now() < deadline) << "the reader never reported the end of its audio";
    const auto frames = source->pollMediaAudioFrames(request, nowMs);
    if (!frames.empty()) {
      ++windows; nowMs += 20;
      if (!prefetch->mediaAudioEnded()) sawNotEndedWhileProducing = true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  // The tail window can be emitted by the poll that reads the end of stream.
  EXPECT_TRUE(sawNotEndedWhileProducing) << "the decoder said its audio had ended while it was still producing";
  EXPECT_GE(windows, 14) << "the clip's 300 ms of audio was not delivered before the end was reported";
  EXPECT_TRUE(source->pollMediaAudioFrames(request, nowMs).empty()) << "audio after the reported end";
  EXPECT_TRUE(prefetch->mediaAudioEnded());

  // A failed open has no reader to wait for: the old rule applies.
  auto missing = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  auto* missingPrefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(missing.get());
  ASSERT_TRUE(missingPrefetch != nullptr);
  auto missingRequest = request;
  missingRequest.assetId = "missing"; missingRequest.sourceId = "media:missing";
  missingRequest.assetPath = (path.string() + ".does-not-exist.wav");
  EXPECT_TRUE(missing->pollMediaAudioFrames(missingRequest, 1'000'000).empty());
  EXPECT_TRUE(missingPrefetch->mediaAudioEnded()) << "a failed open must not hold a clip Live";
#endif
}

// #1322 on the real Windows decoder. A clip cued in Preview primes its Media
// Foundation audio reader (an MF open is 95-250 ms) and emits nothing; the
// first playing poll after the Take then returns the clip's FIRST window,
// starting at media sample 0. Without priming, that poll finds a reader that
// is only now opening and the clip's start is cut at the clock position.
// The WAV's samples carry a timecode: sample n holds ((n / 48) + 1) * 8, so a
// decoded float of v means media millisecond round(v * 4096) - 1.
TEST(MediaFrameSourceCompatibility, MediaFoundationPrimedWhileCuedIsHeardFromItsFirstSample) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto path = std::filesystem::temp_directory_path() / ("corevideo-audio-prime-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
  struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); } } cleanup{path};
  constexpr uint32_t kSamples = 48000 / 2;  // 500 ms, stereo 16-bit
  {
    std::ofstream file(path, std::ios::binary);
    const auto word = [&](uint32_t value, int bytes) {
      for (int n = 0; n < bytes; ++n) file.put(static_cast<char>((value >> (n * 8)) & 255));
    };
    constexpr uint32_t dataBytes = kSamples * 4;
    file.write("RIFF", 4); word(36 + dataBytes, 4); file.write("WAVEfmt ", 8);
    word(16, 4); word(1, 2); word(2, 2); word(48000, 4); word(192000, 4); word(4, 2); word(16, 2);
    file.write("data", 4); word(dataBytes, 4);
    for (uint32_t n = 0; n < kSamples; ++n) { const uint32_t value = (n / 48 + 1) * 8; word(value, 2); word(value, 2); }
    ASSERT_TRUE(file.good());
  }
  const auto firstMs = [](const corevideo::modules::AudioFrame& frame) {
    for (size_t i = 0; i < frame.pcm.size(); i += 2)
      if (frame.pcm[i] != 0.f) return static_cast<int>(std::lround(frame.pcm[i] * 4096.f)) - 1;
    return -1;
  };
  const auto steadyMs = [] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  };
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.assetId = "audio-prime";
  request.sourceId = "media:audio-prime"; request.assetPath = path.string();

  auto source = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  auto* prefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(source.get());
  ASSERT_TRUE(prefetch != nullptr);
  EXPECT_FALSE(prefetch->mediaAudioReady()) << "a decoder with no clip open reported audio ready";
  // Cued: the owner syncs the paused clock, then primes on every pass.
  request.playing = false;
  prefetch->syncMediaClock(request, steadyMs());
  EXPECT_FALSE(prefetch->mediaAudioReady()) << "audio reported ready before the first prime";
  bool audioReady = false;
  for (const auto until = steadyMs() + 400; steadyMs() < until;) {
    prefetch->primeMediaAudio(request);
    audioReady = audioReady || prefetch->mediaAudioReady();
    EXPECT_TRUE(source->pollMediaAudioFrames(request, steadyMs()).empty()) << "a cued clip emitted audio";
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(audioReady) << "audio never reported ready within the prime loop";
  // The Take: the clock starts on a slot, and that slot is polled at once.
  request.playing = true;
  const auto takeMs = steadyMs();
  prefetch->syncMediaClock(request, takeMs);
  const auto first = source->pollMediaAudioFrames(request, takeMs);
  ASSERT_EQ(first.size(), 1u) << "no window ready on the first poll after the Take: the reader was not primed";
  const int heard = firstMs(first.front());
  std::fprintf(stderr, "[mf-prime] first window after the Take starts at media ms %d\n", heard);
  EXPECT_EQ(heard, 0) << "the clip's first " << heard << " ms were lost on the Take";
  // And the clip keeps going from there.
  const auto second = source->pollMediaAudioFrames(request, takeMs + 20);
  if (!second.empty()) EXPECT_EQ(firstMs(second.front()), 20);

  // A cold start (never primed) on the same file, for comparison: the first
  // poll finds the asynchronous reader still opening.
  auto cold = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  auto* coldPrefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(cold.get());
  ASSERT_TRUE(coldPrefetch != nullptr);
  auto coldRequest = request;
  coldRequest.assetId = "audio-cold"; coldRequest.sourceId = "media:audio-cold";
  const auto coldStart = steadyMs();
  coldPrefetch->syncMediaClock(coldRequest, coldStart);
  int64_t coldReadyAfterMs = -1;
  for (const auto until = coldStart + 2000; coldReadyAfterMs < 0 && steadyMs() < until;) {
    if (!cold->pollMediaAudioFrames(coldRequest, coldStart).empty()) coldReadyAfterMs = steadyMs() - coldStart;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  std::fprintf(stderr, "[mf-prime] a cold start on the same file has its first window %lld ms after go-live (the open time a live grid loses)\n", static_cast<long long>(coldReadyAfterMs));
#endif
}

// OPT-IN MEASUREMENT, NOT A CHECK (#1404 follow-up): how long a COLD CUT of a real clip takes to show its
// first picture and to be heard, through the production path (MediaTransports + the Media Foundation
// decoder factory, the real steady clock, an audio pacer popping on a fixed 20 ms grid like the audio
// worker). On a cold cut the clip clock starts at the cut (on the next grid slot since #1404), so the
// time to the first audio window is the head of the clip's sound that is skipped, and the time to the
// first picture is how long Program shows no frame of it. Runs only with COREVIDEO_MEASURE_CLIP_OPEN set
// to '|'-separated paths (COREVIDEO_MEASURE_CLIP_RUNS, default 5; COREVIDEO_MEASURE_CLIP_MODE=hold models the app's
// hold path: cue first, Take lands on picture+audio ready capped at 750 ms, then Resume); each run is a new source on a new
// transport. Files are only read.
TEST(MediaFrameSourceCompatibility, MeasureColdCutOpenTimesOfRealClips) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const char* list = std::getenv("COREVIDEO_MEASURE_CLIP_OPEN");
  if (!list || !*list) return;
  const char* runsText = std::getenv("COREVIDEO_MEASURE_CLIP_RUNS");
  const int runs = runsText ? (std::max)(1, std::atoi(runsText)) : 5;
  const auto steadyMs = [] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  };
  std::vector<std::string> paths;
  for (std::string rest = list; !rest.empty();) {
    const auto bar = rest.find('|');
    paths.push_back(rest.substr(0, bar));
    rest = bar == std::string::npos ? std::string{} : rest.substr(bar + 1);
  }
  const char* modeText = std::getenv("COREVIDEO_MEASURE_CLIP_MODE");
  const bool holdMode = modeText && std::string(modeText) == "hold";
  int serial = 0;
  for (const auto& path : paths) {
    for (int run = 1; run <= runs; ++run) {
      corevideo::core::MediaTransports transports(corevideo::modules::createMediaFoundationMediaDecoderFactory());
      // The pacer: pops on a fixed 20 ms grid, as the audio worker does, before and after the cut.
      std::atomic<bool> stop{false};
      std::atomic<int64_t> firstWindowAt{0}, firstAudibleAt{0};
      std::thread pacer([&] {
        int64_t tick = steadyMs();
        while (!stop.load()) {
          for (const auto& frame : transports.popAudio(tick)) {
            int64_t zero = 0;
            firstWindowAt.compare_exchange_strong(zero, steadyMs());
            bool audible = false;
            for (const float v : frame.pcm) if (v != 0.f) { audible = true; break; }
            zero = 0;
            if (audible) firstAudibleAt.compare_exchange_strong(zero, steadyMs());
          }
          tick += 20;
          while (steadyMs() < tick && !stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(70));  // the grid is running before the cut
      corevideo::core::MediaTransportDesired desired;
      desired.assetId = "measure-" + std::to_string(++serial);
      desired.sourceId = "media:" + desired.assetId;
      desired.path = path; desired.kind = "video"; desired.onProgram = !holdMode;
      desired.onPreview = holdMode;
      const auto cutAt = steadyMs();
      auto opened = transports.apply({desired}, 0);
      int64_t firstPictureAt = 0;
      if (holdMode) {
        // The app's hold path: the clip is CUED (Preview, not Program) with the pacer running; the Take
        // waits until a selected picture AND the first audio are ready (capped at 750 ms), then the clip
        // goes Live (Resume) and the pacer's first popped window / first audible window is timed from it.
        constexpr int64_t kCapMs = 750;
        int64_t readyAt = 0;
        bool capped = false;
        if (opened.size() == 1u) {
          auto entry = opened.front().entry;
          for (;;) {
            const auto now = steadyMs();
            // The render tick selects the cued poster; do it here so a picture is selected.
            (void)corevideo::core::MediaTransports::selectVideo(*entry, now * 10000);
            if (transports.firstPictureReady(desired.sourceId) && transports.firstAudioReady(desired.sourceId)) { readyAt = now; break; }
            if (now - cutAt >= kCapMs) { capped = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
          const bool picture = transports.firstPictureReady(desired.sourceId);
          const bool audio = transports.hasSource(desired.sourceId) && transports.firstAudioReady(desired.sourceId);
          const long long takeLands = capped ? kCapMs : static_cast<long long>(readyAt - cutAt);
          desired.onProgram = true; desired.onPreview = false;
          const auto resumeAt = steadyMs();
          (void)transports.apply({desired}, 0);
          for (const auto until = resumeAt + 1500; steadyMs() < until;) {
            (void)corevideo::core::MediaTransports::selectVideo(*entry, steadyMs() * 10000);
            if (firstWindowAt.load() && firstAudibleAt.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
          }
          stop.store(true);
          pacer.join();
          const auto after = [&](int64_t at) { return at ? static_cast<long long>(at - resumeAt) : -1LL; };
          std::fprintf(stderr, "[clip-open] mode=hold run=%d take_lands_ms=%lld capped=%d picture_ready=%d audio_ready=%d first_window_ms_after_live=%lld first_audible_ms_after_live=%lld file=%s\n",
                       run, takeLands, capped ? 1 : 0, picture ? 1 : 0, audio ? 1 : 0, after(firstWindowAt.load()), after(firstAudibleAt.load()), path.c_str());
        } else {
          stop.store(true);
          pacer.join();
          std::fprintf(stderr, "[clip-open] mode=hold run=%d did not open file=%s\n", run, path.c_str());
        }
        for (const auto& warning : transports.warnings()) std::fprintf(stderr, "[clip-open]   warning: %s\n", warning.c_str());
        (void)transports.apply({}, 0);
        continue;
      }
      if (opened.size() == 1u) {
        auto entry = opened.front().entry;
        for (const auto until = cutAt + 4000; steadyMs() < until;) {
          if (!firstPictureAt) {
            const auto frame = corevideo::core::MediaTransports::selectVideo(*entry, steadyMs() * 10000);
            if (frame && frame->hasContent()) firstPictureAt = steadyMs();
          }
          if (firstPictureAt && firstWindowAt.load() && firstAudibleAt.load()) break;
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      }
      stop.store(true);
      pacer.join();
      const auto since = [&](int64_t at) { return at ? static_cast<long long>(at - cutAt) : -1LL; };
      std::fprintf(stderr, "[clip-open] mode=live run=%d first_picture_ms=%lld first_audio_window_ms=%lld first_audible_ms=%lld file=%s\n",
                   run, since(firstPictureAt), since(firstWindowAt.load()), since(firstAudibleAt.load()), path.c_str());
      for (const auto& warning : transports.warnings()) std::fprintf(stderr, "[clip-open]   warning: %s\n", warning.c_str());
      (void)transports.apply({}, 0);
    }
  }
#endif
}

// #1409 opt-in measurement: the A/V offset of real flash + beep clips through
// the Windows media decoder, on a synthetic clock (exact, not timed). For each
// clip in COREVIDEO_MEASURE_AVSYNC_CLIP ('|'-separated), prints every flash's
// due time, the nearest beep's first audible sample and the offset (positive =
// audio late). Reads the first COREVIDEO_MEASURE_AVSYNC_SECONDS (default 8) s.
TEST(MediaFrameSourceCompatibility, MeasureAvSyncOfRealFlashBeepClips) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const char* list = std::getenv("COREVIDEO_MEASURE_AVSYNC_CLIP");
  if (!list || !*list) return;
  const char* secondsText = std::getenv("COREVIDEO_MEASURE_AVSYNC_SECONDS");
  const int64_t seconds = secondsText ? (std::max)(1, std::atoi(secondsText)) : 8;
  for (std::string rest = list; !rest.empty();) {
    const auto bar = rest.find('|');
    const std::string path = rest.substr(0, bar);
    rest = bar == std::string::npos ? std::string{} : rest.substr(bar + 1);
    auto decoder = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
    ASSERT_NE(decoder, nullptr);
    auto* prefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(decoder.get());
    ASSERT_NE(prefetch, nullptr);
    corevideo::modules::MediaDecodeRequest request;
    request.kind = "media-video"; request.sourceId = "media:avsync"; request.assetId = "avsync";
    request.assetKind = "video"; request.assetPath = path; request.playing = true;
    constexpr int64_t t0Ms = 1'000'000;
    std::vector<double> flashes, beeps;
    bool bright = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    double lastDue = 0;
    while (lastDue < seconds * 1000.0 && !prefetch->mediaEnded() && std::chrono::steady_clock::now() < deadline) {
      for (const auto& scheduled : prefetch->prefetchMediaVideo(request, t0Ms)) {
        const auto& pixels = scheduled.frame.pixels;
        if (!pixels || pixels->empty()) continue;
        uint64_t sum = 0; size_t count = 0;
        for (size_t i = 1; i < pixels->size(); i += 4 * 61) { sum += (*pixels)[i]; ++count; }
        const double due = (scheduled.due100ns - t0Ms * 10000) / 10000.0;
        lastDue = due;
        const bool now = count && sum / count > 128;
        if (now && !bright) flashes.push_back(due);
        bright = now;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    int64_t lastLoud = -1'000'000;
    for (int64_t window = 0; window < seconds * 50; ++window) {
      std::vector<corevideo::modules::AudioFrame> frames;
      deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (frames.empty() && std::chrono::steady_clock::now() < deadline) {
        frames = decoder->pollMediaAudioFrames(request, t0Ms + window * 20);
        if (frames.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (frames.empty()) break;
      const auto& pcm = frames.front().pcm;
      for (size_t i = 0; i < pcm.size() / 2; ++i) {
        const int64_t sample = window * 960 + static_cast<int64_t>(i);
        if (std::abs(pcm[i * 2]) > 0.0316f) {  // -30 dBFS
          if (sample - lastLoud > 4800) beeps.push_back(sample / 48.0);
          lastLoud = sample;
        }
      }
    }
    std::fprintf(stderr, "[avsync-measure] %s: %zu flashes, %zu beeps\n", path.c_str(), flashes.size(), beeps.size());
    for (const auto flash : flashes) {
      double nearest = -1;
      for (const auto beep : beeps) if (nearest < 0 || std::abs(beep - flash) < std::abs(nearest - flash)) nearest = beep;
      if (nearest >= 0 && std::abs(nearest - flash) < 300)
        std::fprintf(stderr, "[avsync-measure]   flash %9.3f ms  beep %9.3f ms  audio %+7.3f ms\n", flash, nearest, nearest - flash);
    }
    if (flashes.empty() && !beeps.empty()) std::fprintf(stderr, "[avsync-measure]   first audible sample %.3f ms\n", beeps.front());
  }
#endif
}

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
// #1577 / #1407 fixtures: real clips made by FFmpeg. No FFmpeg, no fixture:
// these tests print why and pass, like the opt-in media tests above.
namespace audio_proxy_test {
std::string findFfmpeg() {
  for (const char* variable : {"COREVIDEO_FFMPEG_BIN_DIR", "FFMPEG_BIN_DIR"}) {
    if (const char* dir = std::getenv(variable); dir && *dir) {
      const auto candidate = std::filesystem::path(dir) / "ffmpeg.exe";
      if (std::filesystem::exists(candidate)) return candidate.string();
    }
  }
  const std::filesystem::path fallback = "C:/ffmpeg/bin/ffmpeg.exe";
  return std::filesystem::exists(fallback) ? fallback.string() : std::string{};
}

// Runs FFmpeg with `arguments`; true when it exited 0.
bool runFfmpeg(const std::string& ffmpeg, const std::string& arguments) {
  const std::string command = "\"\"" + ffmpeg + "\" -nostdin -hide_banner -loglevel error -y " + arguments + "\"";
  return std::system(command.c_str()) == 0;
}

struct ScopedEnvironment {
  std::string name;
  std::string previous;
  bool had = false;
  ScopedEnvironment(const char* variable, const std::string& value) : name(variable) {
    if (const char* old = std::getenv(variable)) { previous = old; had = true; }
    _putenv_s(variable, value.c_str());
  }
  ~ScopedEnvironment() { _putenv_s(name.c_str(), had ? previous.c_str() : ""); }
};

struct Folder {
  std::filesystem::path path;
  explicit Folder(const char* stem) {
    path = std::filesystem::temp_directory_path() /
           (std::string(stem) + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
  }
  ~Folder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};

size_t wavCount(const std::filesystem::path& folder) {
  size_t count = 0;
  std::error_code error;
  for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
    if (it->path().extension() == ".wav") ++count;
  return count;
}

struct PlayResult {
  int windows = 0;
  float peak = 0.f;
  bool sawConverting = false;
  corevideo::modules::MediaAudioStatus finalStatus = corevideo::modules::MediaAudioStatus::Unknown;
  std::vector<std::string> warnings;
};

// Plays a clip's audio on a 20 ms grid (one window per poll that has one)
// until `wantWindows` windows have arrived or `timeout` passes.
PlayResult playAudio(const std::string& path, int wantWindows, std::chrono::seconds timeout) {
  PlayResult result;
  auto decoder = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  auto* prefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(decoder.get());
  if (!prefetch) return result;
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.assetId = "proxy-clip"; request.sourceId = "media:proxy-clip";
  request.assetPath = path; request.playing = true;
  int64_t nowMs = 1'000'000;
  prefetch->syncMediaClock(request, nowMs);
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (result.windows < wantWindows && std::chrono::steady_clock::now() < deadline) {
    const auto frames = decoder->pollMediaAudioFrames(request, nowMs);
    const auto status = prefetch->mediaAudioStatus();
    result.sawConverting = result.sawConverting || status == corevideo::modules::MediaAudioStatus::Converting;
    for (const auto& warning : decoder->warnings()) result.warnings.push_back(warning);
    if (!frames.empty()) {
      ++result.windows;
      nowMs += 20;
      for (const float sample : frames.front().pcm) result.peak = (std::max)(result.peak, std::abs(sample));
    }
    // A silent clip (no audio track, or no decoder) never produces a window:
    // once it says so, stop.
    if (status == corevideo::modules::MediaAudioStatus::None ||
        status == corevideo::modules::MediaAudioStatus::Unavailable) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  result.finalStatus = prefetch->mediaAudioStatus();
  return result;
}

std::string clipArguments(const std::string& audioCodec, const std::filesystem::path& out, int seconds) {
  const auto d = std::to_string(seconds);
  return "-f lavfi -i \"sine=frequency=1000:sample_rate=48000:duration=" + d + "\" " +
         "-f lavfi -i \"color=c=blue:s=320x240:r=30:d=" + d + "\" -map 1:v -map 0:a -c:v mpeg4 -c:a " + audioCodec +
         " -shortest \"" + out.string() + "\"";
}
}  // namespace audio_proxy_test
#endif

// #1577 / #1407. Media Foundation opens an MP4's video but refuses its float
// PCM audio (an OBS recording), and the clip used to play SILENT with nothing
// on the A1 page. The decoder now converts the audio once (FFmpeg, off the
// media worker) and plays the WAV through the same Media Foundation reader.
TEST(MediaFrameSourceCompatibility, FloatPcmMp4PlaysThroughTheFfmpegAudioProxy) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  using namespace audio_proxy_test;
  using corevideo::modules::MediaAudioStatus;
  const auto ffmpeg = findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[audio-proxy] skipped: FFmpeg not found\n"); return; }
  Folder folder("corevideo-audio-proxy-mf-");
  ScopedEnvironment cache("COREVIDEO_MEDIA_CACHE_DIR", (folder.path / "cache").string());
  ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR", std::filesystem::path(ffmpeg).parent_path().string());
  const auto clip = folder.path / "obs like f32.mp4";
  ASSERT_TRUE(runFfmpeg(ffmpeg, clipArguments("pcm_f32le", clip, 2)));

  const auto first = playAudio(clip.string(), 25, std::chrono::seconds(20));
  std::fprintf(stderr, "[audio-proxy] f32 mp4: windows=%d peak=%.4f sawConverting=%d final=%s\n", first.windows,
               first.peak, first.sawConverting ? 1 : 0, corevideo::modules::mediaAudioStatusName(first.finalStatus));
  EXPECT_TRUE(first.sawConverting) << "the clip's audio did not go through the proxy (did Media Foundation accept it?)";
  EXPECT_GE(first.windows, 25) << "no audio after the conversion";
  EXPECT_GT(first.peak, 0.05f) << "the converted audio is silent";
  EXPECT_TRUE(first.finalStatus == MediaAudioStatus::Ok);
  EXPECT_TRUE(first.warnings.empty()) << (first.warnings.empty() ? std::string() : first.warnings.front());
  EXPECT_EQ(wavCount(folder.path / "cache"), 1u) << "the proxy WAV is not in the cache folder";

  // Cued again (a new decoder, as after a restart): the finished WAV is reused,
  // so the clip is never converting and plays at once.
  const auto again = playAudio(clip.string(), 5, std::chrono::seconds(5));
  EXPECT_FALSE(again.sawConverting) << "the cached proxy was not reused";
  EXPECT_GE(again.windows, 5);
  EXPECT_GT(again.peak, 0.05f);
  EXPECT_EQ(wavCount(folder.path / "cache"), 1u);
#endif
}

// A clip with no audio track is silent by nature: status None, no warning, no
// conversion. And a normal AAC clip still plays through Media Foundation.
TEST(MediaFrameSourceCompatibility, NoAudioTrackIsNoneAndAacNeedsNoProxy) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  using namespace audio_proxy_test;
  using corevideo::modules::MediaAudioStatus;
  const auto ffmpeg = findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[audio-proxy] skipped: FFmpeg not found\n"); return; }
  Folder folder("corevideo-audio-proxy-none-");
  ScopedEnvironment cache("COREVIDEO_MEDIA_CACHE_DIR", (folder.path / "cache").string());
  const auto silent = folder.path / "video-only.mp4";
  ASSERT_TRUE(runFfmpeg(ffmpeg, "-f lavfi -i \"color=c=red:s=320x240:r=30:d=1\" -c:v mpeg4 \"" + silent.string() + "\""));
  const auto none = playAudio(silent.string(), 1, std::chrono::seconds(5));
  EXPECT_TRUE(none.finalStatus == MediaAudioStatus::None) << corevideo::modules::mediaAudioStatusName(none.finalStatus);
  EXPECT_EQ(none.windows, 0);
  EXPECT_TRUE(none.warnings.empty()) << "a clip with no audio track warned";
  EXPECT_FALSE(none.sawConverting);

  const auto aac = folder.path / "aac.mp4";
  ASSERT_TRUE(runFfmpeg(ffmpeg, clipArguments("aac", aac, 2)));
  const auto played = playAudio(aac.string(), 25, std::chrono::seconds(10));
  std::fprintf(stderr, "[audio-proxy] aac mp4: windows=%d peak=%.4f final=%s\n", played.windows, played.peak,
               corevideo::modules::mediaAudioStatusName(played.finalStatus));
  EXPECT_GE(played.windows, 25);
  EXPECT_GT(played.peak, 0.05f);
  EXPECT_TRUE(played.finalStatus == MediaAudioStatus::Ok);
  EXPECT_FALSE(played.sawConverting) << "an AAC clip went through the proxy";
  EXPECT_EQ(wavCount(folder.path / "cache"), 0u);
#endif
}

// Nothing can play it: an unreadable "clip", and a refused one with no FFmpeg
// to convert it. Both say Unavailable (the strip shows it) and warn.
TEST(MediaFrameSourceCompatibility, AudioNoDecoderCanPlayIsUnavailable) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  using namespace audio_proxy_test;
  using corevideo::modules::MediaAudioStatus;
  const auto ffmpeg = findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[audio-proxy] skipped: FFmpeg not found\n"); return; }
  Folder folder("corevideo-audio-proxy-unavailable-");
  ScopedEnvironment cache("COREVIDEO_MEDIA_CACHE_DIR", (folder.path / "cache").string());
  {
    ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR", std::filesystem::path(ffmpeg).parent_path().string());
    const auto garbage = folder.path / "not-a-clip.mp4";
    { std::ofstream file(garbage, std::ios::binary); file << std::string(4096, 'Z'); }
    const auto result = playAudio(garbage.string(), 1, std::chrono::seconds(20));
    std::fprintf(stderr, "[audio-proxy] garbage: final=%s\n", corevideo::modules::mediaAudioStatusName(result.finalStatus));
    EXPECT_TRUE(result.finalStatus == MediaAudioStatus::Unavailable);
    EXPECT_EQ(result.windows, 0);
    EXPECT_FALSE(result.warnings.empty()) << "unplayable audio did not warn";
  }
  {
    // No FFmpeg anywhere: an empty configured folder and an empty PATH. The
    // fixture is made first, with FFmpeg's absolute path.
    const auto clip = folder.path / "f32-no-ffmpeg.mp4";
    ASSERT_TRUE(runFfmpeg(ffmpeg, clipArguments("pcm_f32le", clip, 1)));
    const auto empty = folder.path / "no-ffmpeg";
    std::filesystem::create_directories(empty);
    ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR", empty.string());
    ScopedEnvironment altDir("FFMPEG_BIN_DIR", empty.string());
    ScopedEnvironment path("PATH", empty.string());
    const auto result = playAudio(clip.string(), 1, std::chrono::seconds(10));
    std::fprintf(stderr, "[audio-proxy] no ffmpeg: final=%s\n", corevideo::modules::mediaAudioStatusName(result.finalStatus));
    EXPECT_TRUE(result.finalStatus == MediaAudioStatus::Unavailable);
    bool named = false;
    for (const auto& warning : result.warnings) named = named || warning.find("FFmpeg was not found") != std::string::npos;
    EXPECT_TRUE(named) << "the warning does not say FFmpeg is missing";
  }
#endif
}

// #1577 opt-in evidence: real clips' audio through the production decoder.
// COREVIDEO_MEASURE_AUDIO_PEAK = '|'-separated paths; prints per clip the
// status, windows and peak dBFS over COREVIDEO_MEASURE_AUDIO_SECONDS (default
// 10). Files are only read; the proxy goes to the media cache folder.
TEST(MediaFrameSourceCompatibility, MeasureAudioPeakOfRealClips) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const char* list = std::getenv("COREVIDEO_MEASURE_AUDIO_PEAK");
  if (!list || !*list) return;
  const char* secondsText = std::getenv("COREVIDEO_MEASURE_AUDIO_SECONDS");
  const int seconds = secondsText ? (std::max)(1, std::atoi(secondsText)) : 10;
  for (std::string rest = list; !rest.empty();) {
    const auto bar = rest.find('|');
    const std::string path = rest.substr(0, bar);
    rest = bar == std::string::npos ? std::string{} : rest.substr(bar + 1);
    const auto started = std::chrono::steady_clock::now();
    const auto result = audio_proxy_test::playAudio(path, seconds * 50, std::chrono::seconds(120));
    const double peakDb = result.peak > 0 ? 20.0 * std::log10(result.peak) : -999.0;
    std::fprintf(stderr, "[audio-peak] status=%s converting_seen=%d windows=%d peak=%.4f (%.1f dBFS) wall=%lld ms file=%s\n",
                 corevideo::modules::mediaAudioStatusName(result.finalStatus), result.sawConverting ? 1 : 0,
                 result.windows, result.peak, peakDb,
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - started).count()),
                 path.c_str());
    if (!result.warnings.empty()) std::fprintf(stderr, "[audio-peak]   warning: %s\n", result.warnings.front().c_str());
  }
#endif
}

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
// #1590: hardware clip decode. With a GPU compositor registered (a
// D3DVideoConsumer on a real adapter), the Windows decoder hands DXVA frames
// to the compositor as GPU images: no CPU pixels, the same pictures and the
// same presentation times as the CPU path. Fixtures are made by FFmpeg; no
// FFmpeg, no encoder or no hardware adapter: the test prints why and passes.
namespace gpu_decode_test {
using Microsoft::WRL::ComPtr;
using corevideo::modules::MediaVideoDecode;

struct Consumer {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  std::shared_ptr<corevideo::modules::D3DVideoConsumer> registration;
  std::string adapter;
  void unregister() { registration.reset(); }
  bool reregister() {
    registration = corevideo::modules::D3DVideoConsumers::add(device.Get());
    return registration != nullptr;
  }
};

// A compositor stand-in on the default hardware adapter. Null on a machine
// whose only adapter is the Basic Render Driver (it has no video decoder).
std::unique_ptr<Consumer> hardwareConsumer() {
  auto consumer = std::make_unique<Consumer>();
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                               D3D11_SDK_VERSION, &consumer->device, nullptr, &consumer->context))) return nullptr;
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC desc{};
  if (FAILED(consumer->device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc)))
    return nullptr;
  if (desc.VendorId == 0x1414) return nullptr;  // Microsoft Basic Render Driver
  for (const wchar_t* c = desc.Description; *c; ++c) consumer->adapter.push_back(*c < 0x80 ? static_cast<char>(*c) : '?');
  if (!consumer->reregister()) return nullptr;
  return consumer;
}

struct Sample {
  int64_t frameId = 0;
  int64_t due100ns = 0;
  int width = 0, height = 0;
  bool gpu = false, cpu = false;
  uint8_t bgr[3]{};
};

// The centre pixel of a GPU frame, read through the consumer's own view of
// the shared texture (exactly what the compositor samples).
bool readGpuCentre(Consumer& consumer, const corevideo::modules::GpuVideoFrame& gpu, uint8_t bgr[3]) {
  if (!consumer.registration) return false;
  const auto* image = dynamic_cast<const corevideo::modules::D3DVideoImage*>(&gpu);
  const auto* view = image ? image->view(consumer.registration->id) : nullptr;
  if (!view) return false;
  D3D11_TEXTURE2D_DESC desc{};
  view->texture->GetDesc(&desc);
  D3D11_TEXTURE2D_DESC stagingDesc{};
  stagingDesc.Width = stagingDesc.Height = 1; stagingDesc.MipLevels = stagingDesc.ArraySize = 1;
  stagingDesc.Format = desc.Format; stagingDesc.SampleDesc.Count = 1;
  stagingDesc.Usage = D3D11_USAGE_STAGING; stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(consumer.device->CreateTexture2D(&stagingDesc, nullptr, &staging))) return false;
  const D3D11_BOX box{desc.Width / 2, desc.Height / 2, 0, desc.Width / 2 + 1, desc.Height / 2 + 1, 1};
  consumer.context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, view->texture.Get(), 0, &box);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(consumer.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
  const auto* pixel = static_cast<const uint8_t*>(mapped.pData);
  bgr[0] = pixel[0]; bgr[1] = pixel[1]; bgr[2] = pixel[2];
  consumer.context->Unmap(staging.Get(), 0);
  return true;
}

struct Decoded {
  std::vector<Sample> samples;
  MediaVideoDecode decode = MediaVideoDecode::Unknown;
  std::string reason;
  std::vector<std::string> warnings;
  bool readFailed = false;
};

// Plays a clip through the production decoder's prefetch path (what the
// media worker calls) and records every new frame. Frames are released as
// soon as they are read, as the presentation queue does. `afterFrame(n)` runs
// once n frames have been recorded (a test changes the world mid-clip).
Decoded decodeClip(const std::string& path, Consumer* consumer, size_t maxFrames,
                   const std::function<void(size_t)>& afterFrame = {}, bool loop = false,
                   int canvasWidth = 0, int canvasHeight = 0) {
  Decoded result;
  auto decoder = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  auto* prefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(decoder.get());
  if (!prefetch) return result;
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.assetId = "gpu-clip"; request.sourceId = "media:gpu-clip";
  request.assetPath = path; request.playing = true; request.loop = loop;
  request.canvasWidth = canvasWidth; request.canvasHeight = canvasHeight;
  const int64_t nowMs = 1'000'000;
  prefetch->syncMediaClock(request, nowMs);
  int64_t lastId = 0;
  for (const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
       result.samples.size() < maxFrames && std::chrono::steady_clock::now() < deadline;) {
    const auto frames = prefetch->prefetchMediaVideo(request, nowMs);
    for (const auto& warning : decoder->warnings()) result.warnings.push_back(warning);
    for (const auto& scheduled : frames) {
      const auto& frame = scheduled.frame;
      if (frame.frameId == lastId) continue;
      lastId = frame.frameId;
      Sample sample;
      sample.frameId = frame.frameId;
      sample.due100ns = scheduled.due100ns;
      sample.gpu = frame.hasGpuPixels();
      sample.cpu = frame.hasPixels();
      if (sample.cpu) {
        sample.width = frame.pixelWidth; sample.height = frame.pixelHeight;
        const auto centre = static_cast<size_t>(frame.pixelHeight / 2) * frame.pixelStride +
                            static_cast<size_t>(frame.pixelWidth / 2) * 4;
        for (int c = 0; c < 3; ++c) sample.bgr[c] = (*frame.pixels)[centre + c];
      } else if (sample.gpu) {
        sample.width = frame.gpuPixels->width; sample.height = frame.gpuPixels->height;
        if (!consumer || !readGpuCentre(*consumer, *frame.gpuPixels, sample.bgr)) result.readFailed = true;
      }
      result.samples.push_back(sample);
      if (afterFrame) afterFrame(result.samples.size());
    }
    if (prefetch->mediaEnded()) break;
    if (frames.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  result.decode = prefetch->mediaVideoDecode();
  result.reason = prefetch->mediaVideoDecodeReason();
  return result;
}

// A refusal that says this machine's decoder cannot do it (not a defect of
// the GPU path): the codec has no GPU output here, or no GPU compositor.
bool decoderCapabilityRefusal(const std::string& reason) {
  return reason.find("no NV12/P010 decoder output") != std::string::npos ||
         reason.find("system-memory frames") != std::string::npos ||
         reason.find("did not open") != std::string::npos || reason.find("BT.2020 needs") != std::string::npos;
}

struct Fixture {
  int width = 1280, height = 720;
  std::string tags = "-colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv";
  std::string pixelFormat = "yuv420p";
  int seconds = 2;
  // Media Foundation's CPU converter is itself off for this fixture (full
  // range: up to 9 levels from FFmpeg's reference, it clips dark chroma).
  // Judge the GPU against FFmpeg at frames 0, 2, 30 and 59 instead, within 2;
  // the CPU path's own error is printed, not asserted.
  bool judgeAgainstFfmpeg = false;
};

// FFmpeg's RGB for the centre of frame `n` (range and matrix from the file's tags).
bool ffmpegCentre(const std::string& ffmpeg, const std::filesystem::path& clip, int n, const Fixture& fixture,
                  uint8_t rgb[3]) {
  const auto raw = clip.parent_path() / ("ref-" + std::to_string(n) + ".rgb");
  const std::string filter = "select=eq(n\\," + std::to_string(n) + "),crop=2:2:" + std::to_string(fixture.width / 2) +
                             ":" + std::to_string(fixture.height / 2) + ",scale=out_range=pc,format=rgb24";
  if (!audio_proxy_test::runFfmpeg(ffmpeg, "-i \"" + clip.string() + "\" -vf \"" + filter +
                                               "\" -frames:v 1 -f rawvideo \"" + raw.string() + "\"")) return false;
  std::ifstream in(raw, std::ios::binary);
  char bytes[3]{};
  if (!in.read(bytes, 3)) return false;
  for (int c = 0; c < 3; ++c) rgb[c] = static_cast<uint8_t>(bytes[c]);
  return true;
}

// A luma ramp (frame N is 40 + 3N) over a fixed tint, so every frame has its
// own picture and a reordered or repeated frame shows.
bool makeRampClip(const std::string& ffmpeg, const std::vector<std::string>& encoders, const std::filesystem::path& out,
                  const Fixture& fixture, std::string& used) {
  const std::string source = "-f lavfi -i \"color=c=black:s=" + std::to_string(fixture.width) + "x" +
                             std::to_string(fixture.height) + ":r=30:d=" + std::to_string(fixture.seconds) +
                             ",format=yuv420p,geq=lum='40+3*mod(N,60)':cb=100:cr=170\" ";
  const std::string tags = " -pix_fmt " + fixture.pixelFormat + " " + fixture.tags + " ";
  for (const auto& encoder : encoders) {
    if (audio_proxy_test::runFfmpeg(ffmpeg, source + encoder + tags + "\"" + out.string() + "\"")) {
      used = encoder;
      return true;
    }
  }
  return false;
}

// The GPU path against the CPU path on the same file: same frame count, same
// due times (presentation order and timestamps, edit list included), the
// same pictures within rounding, and on the GPU path no CPU pixels at all.
// A machine whose decoder cannot give GPU frames for the codec skips the
// comparison (and says why); any other software result fails.
void expectGpuMatchesCpu(const char* codec, const std::vector<std::string>& encoders, const Fixture& fixture = {}) {
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] %s skipped: FFmpeg not found\n", codec); return; }
  auto consumer = hardwareConsumer();
  if (!consumer) { std::fprintf(stderr, "[gpu-decode] %s skipped: no hardware D3D11 adapter\n", codec); return; }
  audio_proxy_test::Folder folder("cvp-gpu-decode-");
  const auto clip = folder.path / (std::string(codec) + "-ramp.mp4");
  std::string encoder;
  if (!makeRampClip(ffmpeg, encoders, clip, fixture, encoder)) {
    std::fprintf(stderr, "[gpu-decode] %s skipped: no FFmpeg encoder\n", codec);
    return;
  }
  consumer->unregister();  // CPU first, with no compositor consumer registered
  const auto cpu = decodeClip(clip.string(), nullptr, 60);
  ASSERT_TRUE(consumer->reregister());
  if (cpu.samples.empty()) {
    std::fprintf(stderr, "[gpu-decode] %s skipped: Media Foundation has no decoder for it\n", codec);
    return;
  }
  const auto gpu = decodeClip(clip.string(), consumer.get(), 60);
  std::fprintf(stderr, "[gpu-decode] %s encoder=\"%s\" adapter=\"%s\" cpu: %zu frames decode=%s; gpu: %zu frames decode=%s%s%s\n",
               codec, encoder.c_str(), consumer->adapter.c_str(), cpu.samples.size(),
               corevideo::modules::mediaVideoDecodeName(cpu.decode), gpu.samples.size(),
               corevideo::modules::mediaVideoDecodeName(gpu.decode), gpu.reason.empty() ? "" : " reason=",
               gpu.reason.c_str());
  EXPECT_EQ(cpu.decode, MediaVideoDecode::Software);
  if (gpu.decode != MediaVideoDecode::Hardware && decoderCapabilityRefusal(gpu.reason)) {
    std::fprintf(stderr, "[gpu-decode] %s GPU comparison skipped: %s\n", codec, gpu.reason.c_str());
    return;
  }
  ASSERT_EQ(gpu.decode, MediaVideoDecode::Hardware) << codec << ": " << gpu.reason;
  EXPECT_TRUE(gpu.warnings.empty()) << (gpu.warnings.empty() ? "" : gpu.warnings.front());
  EXPECT_FALSE(gpu.readFailed) << "a GPU frame had no view for the compositor's device";
  ASSERT_EQ(gpu.samples.size(), cpu.samples.size());
  EXPECT_EQ(gpu.samples.size(), 60u);
  int worst = 0;
  for (size_t i = 0; i < gpu.samples.size(); ++i) {
    const auto& g = gpu.samples[i];
    const auto& c = cpu.samples[i];
    EXPECT_TRUE(g.gpu && !g.cpu) << "frame " << i << " carried CPU pixels on the GPU path";
    EXPECT_TRUE(c.cpu) << "frame " << i;
    EXPECT_EQ(g.width, fixture.width);
    EXPECT_EQ(g.height, fixture.height);
    EXPECT_EQ(g.due100ns - gpu.samples.front().due100ns, c.due100ns - cpu.samples.front().due100ns)
        << "frame " << i << " presentation time differs";
    for (int ch = 0; ch < 3; ++ch) {
      const int delta = std::abs(int(g.bgr[ch]) - int(c.bgr[ch]));
      worst = (std::max)(worst, delta);
      if (!fixture.judgeAgainstFfmpeg) EXPECT_LE(delta, 4)
          << "frame " << i << " channel " << ch << " gpu=" << int(g.bgr[ch]) << " cpu=" << int(c.bgr[ch]);
    }
    if (i > 0) EXPECT_GE(int(g.bgr[1]), int(gpu.samples[i - 1].bgr[1])) << "the ramp is not rising at frame " << i;
  }
  if (fixture.judgeAgainstFfmpeg) {
    for (const int n : {0, 2, 30, 59}) {
      uint8_t ref[3]{};
      ASSERT_TRUE(ffmpegCentre(ffmpeg, clip, n, fixture, ref));
      const auto& g = gpu.samples[n];
      const auto& c = cpu.samples[n];
      std::fprintf(stderr, "[gpu-decode] %s frame %d rgb: ffmpeg=(%u,%u,%u) gpu=(%u,%u,%u) cpu=(%u,%u,%u)\n", codec, n,
                   ref[0], ref[1], ref[2], g.bgr[2], g.bgr[1], g.bgr[0], c.bgr[2], c.bgr[1], c.bgr[0]);
      for (int ch = 0; ch < 3; ++ch)
        EXPECT_LE(std::abs(int(g.bgr[2 - ch]) - int(ref[ch])), 2) << "frame " << n << " rgb channel " << ch;
    }
  }
  std::fprintf(stderr, "[gpu-decode] %s first rgb=(%u,%u,%u) last rgb=(%u,%u,%u) worst channel delta vs CPU=%d\n", codec,
               gpu.samples.front().bgr[2], gpu.samples.front().bgr[1], gpu.samples.front().bgr[0],
               gpu.samples.back().bgr[2], gpu.samples.back().bgr[1], gpu.samples.back().bgr[0], worst);
}

const std::vector<std::string> kH264 = {"-c:v h264_nvenc -rc constqp -qp 14 -bf 2 -g 30", "-c:v libopenh264 -b:v 20M",
                                        "-c:v h264_mf -b:v 20M"};
}  // namespace gpu_decode_test
#endif

TEST(MediaFrameSourceCompatibility, H264DecodesOnTheGpuToGpuFramesMatchingTheCpuPath) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  gpu_decode_test::expectGpuMatchesCpu("h264", gpu_decode_test::kH264);
#endif
}

TEST(MediaFrameSourceCompatibility, Av1DecodesOnTheGpuToGpuFramesMatchingTheCpuPath) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  gpu_decode_test::expectGpuMatchesCpu("av1", {"-c:v av1_nvenc -rc constqp -qp 20 -g 30",
                                               "-c:v libsvtav1 -crf 18 -preset 10 -g 30",
                                               "-c:v libaom-av1 -crf 18 -cpu-used 8 -g 30"});
#endif
}

// Colour: the GPU conversion is the CPU path's (matrix and range only, no
// change of primaries). SD BT.601 studio range, full-range BT.709, and a
// 10-bit (P010) HEVC clip, each against the CPU path within the same 4.
TEST(MediaFrameSourceCompatibility, Bt601StudioRangeH264MatchesTheCpuPathOnTheGpu) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  gpu_decode_test::Fixture fixture;
  fixture.width = 640; fixture.height = 480;
  fixture.tags = "-colorspace smpte170m -color_primaries smpte170m -color_trc smpte170m -color_range tv";
  gpu_decode_test::expectGpuMatchesCpu("h264-480p-bt601", gpu_decode_test::kH264, fixture);
#endif
}

TEST(MediaFrameSourceCompatibility, FullRangeH264MatchesTheCpuPathOnTheGpu) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  gpu_decode_test::Fixture fixture;
  fixture.tags = "-colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range pc";
  fixture.judgeAgainstFfmpeg = true;
  gpu_decode_test::expectGpuMatchesCpu("h264-full-range", gpu_decode_test::kH264, fixture);
#endif
}

TEST(MediaFrameSourceCompatibility, TenBitHevcMatchesTheCpuPathOnTheGpu) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  gpu_decode_test::Fixture fixture;
  fixture.pixelFormat = "p010le";
  gpu_decode_test::expectGpuMatchesCpu("hevc-10bit", {"-c:v hevc_nvenc -profile:v main10 -rc constqp -qp 14 -g 30",
                                                      "-c:v libkvazaar -b:v 20M"},
                                       fixture);
#endif
}

// A codec with no Media Foundation decoder (ProRes, as in the owner's .mov
// backdrops): with a GPU compositor present the clip still plays, through the
// FFmpeg fallback, and says software with its reason. A clip with no GPU
// compositor at all (headless) plays on Media Foundation's CPU path and says
// "no GPU compositor". Note: "hardware" means the decoder handed D3D11
// frames; on an RTX 4090 Media Foundation does that even for MPEG-4 Part 2
// and Motion JPEG.
TEST(MediaFrameSourceCompatibility, CodecWithoutAGpuDecoderFallsBackToSoftwareAndSaysSo) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] fallback skipped: FFmpeg not found\n"); return; }
  auto consumer = gpu_decode_test::hardwareConsumer();
  if (!consumer) { std::fprintf(stderr, "[gpu-decode] fallback skipped: no hardware D3D11 adapter\n"); return; }
  audio_proxy_test::ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR",
                                                std::filesystem::path(ffmpeg).parent_path().string());
  audio_proxy_test::Folder folder("cvp-gpu-fallback-");
  const auto prores = folder.path / "prores.mov";
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg, "-f lavfi -i \"color=c=0x808080:s=320x240:r=30:d=1\" -c:v prores_ks \"" +
                                                      prores.string() + "\""));
  const auto decoded = gpu_decode_test::decodeClip(prores.string(), consumer.get(), 5);
  ASSERT_FALSE(decoded.samples.empty());
  EXPECT_EQ(decoded.decode, corevideo::modules::MediaVideoDecode::Software);
  EXPECT_NE(decoded.reason.find("FFmpeg fallback"), std::string::npos) << decoded.reason;
  for (const auto& sample : decoded.samples) {
    EXPECT_TRUE(sample.cpu);
    EXPECT_FALSE(sample.gpu);
    EXPECT_NEAR(sample.bgr[1], 128, 6);
  }
  consumer.reset();
  const auto clip = folder.path / "mpeg4.mp4";
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg, "-f lavfi -i \"color=c=0x808080:s=320x240:r=30:d=1\" -c:v mpeg4 \"" +
                                                      clip.string() + "\""));
  const auto headless = gpu_decode_test::decodeClip(clip.string(), nullptr, 5);
  ASSERT_FALSE(headless.samples.empty());
  EXPECT_EQ(headless.decode, corevideo::modules::MediaVideoDecode::Software);
  EXPECT_EQ(headless.reason, "no GPU compositor");
#endif
}

// #1670. The software (FFmpeg) path decodes at the clip's own size capped at
// the Program canvas. It was a fixed 1920x1080: the owner's 4K ProRes
// background on a 4K canvas decoded at 1080p and was upscaled 2x (soft), and
// a small clip was padded up to 1080p. ProRes is the codec the owner hit
// (Media Foundation has no decoder for it, 0xC00D5212).
TEST(MediaFrameSourceCompatibility, SoftwareFallbackDecodesAtTheClipsSizeCappedAtTheCanvas) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[software-size] skipped: FFmpeg not found\n"); return; }
  audio_proxy_test::ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR",
                                                std::filesystem::path(ffmpeg).parent_path().string());
  audio_proxy_test::Folder folder("cvp-software-size-");
  const auto prores = folder.path / "prores-640x360.mov";
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg, "-f lavfi -i \"color=c=0x808080:s=640x360:r=30:d=1\" -c:v prores_ks \"" +
                                                      prores.string() + "\""));
  // Smaller than the canvas: its own size, never padded up to the canvas.
  const auto native = gpu_decode_test::decodeClip(prores.string(), nullptr, 3, {}, false, 1920, 1080);
  ASSERT_FALSE(native.samples.empty());
  EXPECT_NE(native.reason.find("FFmpeg fallback at 640x360"), std::string::npos) << native.reason;
  for (const auto& sample : native.samples) {
    EXPECT_TRUE(sample.cpu);
    EXPECT_EQ(sample.width, 640);
    EXPECT_EQ(sample.height, 360);
    EXPECT_NEAR(sample.bgr[1], 128, 6);
  }
  // Larger than the canvas: capped at it, aspect kept.
  const auto capped = gpu_decode_test::decodeClip(prores.string(), nullptr, 3, {}, false, 320, 240);
  ASSERT_FALSE(capped.samples.empty());
  EXPECT_NE(capped.reason.find("FFmpeg fallback at 320x180"), std::string::npos) << capped.reason;
  for (const auto& sample : capped.samples) {
    EXPECT_EQ(sample.width, 320);
    EXPECT_EQ(sample.height, 180);
  }
#endif
}

// #1670 review. A clip stored landscape with a 90 degree display matrix (a
// portrait phone recording): FFmpeg rotates it on decode, so the software path
// decodes its DISPLAY size (360x640), never H x W bytes read as W x H.
TEST(MediaFrameSourceCompatibility, ARotatedClipDecodesAtItsDisplaySizeOnTheSoftwarePath) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[software-size] rotation skipped: FFmpeg not found\n"); return; }
  audio_proxy_test::ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR",
                                                std::filesystem::path(ffmpeg).parent_path().string());
  audio_proxy_test::Folder folder("cvp-software-rotation-");
  const auto upright = folder.path / "upright.mov";
  const auto rotated = folder.path / "rotated.mov";
  // Left half green, right half grey: after a 90 degree turn the top is green.
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg, "-f lavfi -i \"color=c=0x808080:s=640x360:r=30:d=1\" -vf "
                                                  "\"drawbox=x=0:y=0:w=320:h=360:color=0x00ff00:t=fill\" -c:v prores_ks \"" +
                                                  upright.string() + "\""));
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg, "-display_rotation 90 -i \"" + upright.string() +
                                                  "\" -c copy \"" + rotated.string() + "\""));
  const auto portrait = gpu_decode_test::decodeClip(rotated.string(), nullptr, 3, {}, false, 1920, 1080);
  ASSERT_FALSE(portrait.samples.empty());
  EXPECT_NE(portrait.reason.find("FFmpeg fallback at 360x640"), std::string::npos) << portrait.reason;
  for (const auto& sample : portrait.samples) {
    EXPECT_EQ(sample.width, 360);
    EXPECT_EQ(sample.height, 640);
  }
  // Larger than a landscape canvas: fitted by its display shape, not distorted.
  const auto fitted = gpu_decode_test::decodeClip(rotated.string(), nullptr, 3, {}, false, 320, 240);
  ASSERT_FALSE(fitted.samples.empty());
  for (const auto& sample : fitted.samples) {
    EXPECT_EQ(sample.width, 135);
    EXPECT_EQ(sample.height, 240);
  }
#endif
}

// #1670 review (owner rule: a canvas change applies live, never a restart on
// air). A playing software-path clip keeps its frame size across a canvas
// change (no reopen, frame ids keep rising); a paused Preview poster is
// re-decoded at the new size at once; a playing clip takes the new size at its
// next open (a pause and resume).
TEST(MediaFrameSourceCompatibility, ACanvasChangeReachesTheSoftwarePathOnlyAtASafePoint) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[software-size] canvas change skipped: FFmpeg not found\n"); return; }
  audio_proxy_test::ScopedEnvironment ffmpegDir("COREVIDEO_FFMPEG_BIN_DIR",
                                                std::filesystem::path(ffmpeg).parent_path().string());
  audio_proxy_test::Folder folder("cvp-software-canvas-");
  const auto prores = folder.path / "prores-640x360.mov";
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg, "-f lavfi -i \"color=c=0x808080:s=640x360:r=30:d=10\" -c:v prores_ks \"" +
                                                      prores.string() + "\""));
  auto decoder = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  ASSERT_NE(decoder, nullptr);
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.assetId = "canvas-clip"; request.sourceId = "media:canvas-clip";
  request.assetPath = prores.string(); request.playing = false; request.loop = true;
  request.canvasWidth = 1920; request.canvasHeight = 1080;
  const auto nowMs = [] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  };
  // Polls until a frame of `width` x `height` with an id above `afterId` arrives.
  const auto waitForFrame = [&](int width, int height, int64_t afterId, int seconds = 8) {
    corevideo::modules::VideoFrame found;
    for (const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
         std::chrono::steady_clock::now() < deadline;) {
      const auto frames = decoder->pollMediaFrames(request, nowMs());
      if (!frames.empty() && frames.front().hasPixels() && frames.front().frameId > afterId &&
          frames.front().pixelWidth == width && frames.front().pixelHeight == height) {
        return frames.front();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return found;
  };

  // A Preview poster at 1080p is 640x360; the canvas drops to 320x240 while it
  // is cued: the poster is decoded again, 320x180, and the old one never vanishes.
  const auto poster = waitForFrame(640, 360, 0);
  ASSERT_TRUE(poster.hasPixels());
  request.canvasWidth = 320; request.canvasHeight = 240;
  bool vanished = false;
  corevideo::modules::VideoFrame smaller;
  for (const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
       !smaller.hasPixels() && std::chrono::steady_clock::now() < deadline;) {
    const auto frames = decoder->pollMediaFrames(request, nowMs());
    if (frames.empty() || !frames.front().hasPixels()) vanished = true;
    else if (frames.front().pixelWidth == 320) smaller = frames.front();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(smaller.hasPixels()) << "the cued poster never took the new canvas";
  EXPECT_EQ(smaller.pixelHeight, 180);
  EXPECT_FALSE(vanished) << "the cued poster went blank while it was decoded again";

  // Playing at 320x240: 320x180. The canvas goes back to 1080p while it plays:
  // the clip keeps 320x180 and keeps rolling (no restart on air).
  request.playing = true;
  const auto rolling = waitForFrame(320, 180, smaller.frameId);
  ASSERT_TRUE(rolling.hasPixels());
  request.canvasWidth = 1920; request.canvasHeight = 1080;
  int64_t lastId = rolling.frameId;
  int newFrames = 0;
  for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
       std::chrono::steady_clock::now() < until;) {
    const auto frames = decoder->pollMediaFrames(request, nowMs());
    if (!frames.empty() && frames.front().hasPixels()) {
      EXPECT_EQ(frames.front().pixelWidth, 320) << "a playing clip changed size mid-roll";
      EXPECT_GE(frames.front().frameId, lastId) << "a playing clip restarted";
      if (frames.front().frameId > lastId) ++newFrames;
      lastId = frames.front().frameId;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_GT(newFrames, 20) << "the clip stopped rolling after the canvas change";

  // Its next open (a pause and resume) takes the new canvas: 640x360.
  request.playing = false;
  for (int i = 0; i < 20; ++i) { (void)decoder->pollMediaFrames(request, nowMs()); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  request.playing = true;
  EXPECT_TRUE(waitForFrame(640, 360, lastId).hasPixels()) << "the resumed clip did not take the new canvas";
#endif
}

// A clip that opened before the Program compositor registered (software, "no
// GPU compositor") moves to the GPU once it does, mid-clip, with no frame
// lost or repeated: every frame due exactly one frame after the last.
TEST(MediaFrameSourceCompatibility, AClipOpenedBeforeTheCompositorMovesToTheGpuWhenItRegisters) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] retry skipped: FFmpeg not found\n"); return; }
  auto consumer = gpu_decode_test::hardwareConsumer();
  if (!consumer) { std::fprintf(stderr, "[gpu-decode] retry skipped: no hardware D3D11 adapter\n"); return; }
  audio_proxy_test::Folder folder("cvp-gpu-retry-");
  const auto clip = folder.path / "late-compositor.mp4";
  std::string encoder;
  gpu_decode_test::Fixture fixture;
  fixture.seconds = 3;
  ASSERT_TRUE(gpu_decode_test::makeRampClip(ffmpeg, gpu_decode_test::kH264, clip, fixture, encoder));
  consumer->unregister();
  const auto decoded = gpu_decode_test::decodeClip(clip.string(), consumer.get(), 90, [&](size_t frames) {
    if (frames == 10) ASSERT_TRUE(consumer->reregister());
  });
  ASSERT_EQ(decoded.samples.size(), 90u);
  EXPECT_EQ(decoded.decode, corevideo::modules::MediaVideoDecode::Hardware) << decoded.reason;
  size_t firstGpu = 0;
  while (firstGpu < decoded.samples.size() && !decoded.samples[firstGpu].gpu) ++firstGpu;
  std::fprintf(stderr, "[gpu-decode] late compositor: frames 0-%zu on the CPU, GPU from frame %zu\n",
               firstGpu ? firstGpu - 1 : 0, firstGpu);
  EXPECT_GE(firstGpu, 10u);
  EXPECT_LE(firstGpu, 14u) << "the clip did not move to the GPU soon after the compositor registered";
  for (size_t i = firstGpu; i < decoded.samples.size(); ++i) EXPECT_TRUE(decoded.samples[i].gpu) << "frame " << i;
  for (size_t i = 1; i < decoded.samples.size(); ++i) {
    const auto step = decoded.samples[i].due100ns - decoded.samples[i - 1].due100ns;
    EXPECT_NEAR(static_cast<double>(step), 333333.0, 2.0) << "frame " << i << " lost or repeated across the switch";
  }
  EXPECT_FALSE(decoded.readFailed);
#endif
}

// A looping GPU clip crosses its loop point by seeking its reader back (its
// DXVA decoder is kept): every frame due exactly one frame after the last,
// across three loop points, all on the GPU.
TEST(MediaFrameSourceCompatibility, AGpuLoopCrossesItsLoopPointWithoutLosingAFrame) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] loop skipped: FFmpeg not found\n"); return; }
  auto consumer = gpu_decode_test::hardwareConsumer();
  if (!consumer) { std::fprintf(stderr, "[gpu-decode] loop skipped: no hardware D3D11 adapter\n"); return; }
  audio_proxy_test::Folder folder("cvp-gpu-loop-");
  const auto clip = folder.path / "loop.mp4";
  std::string encoder;
  gpu_decode_test::Fixture fixture;
  fixture.seconds = 1;
  ASSERT_TRUE(gpu_decode_test::makeRampClip(ffmpeg, gpu_decode_test::kH264, clip, fixture, encoder));
  const auto decoded = gpu_decode_test::decodeClip(clip.string(), consumer.get(), 100, {}, true);
  ASSERT_EQ(decoded.samples.size(), 100u);
  EXPECT_EQ(decoded.decode, corevideo::modules::MediaVideoDecode::Hardware) << decoded.reason;
  for (size_t i = 0; i < decoded.samples.size(); ++i) EXPECT_TRUE(decoded.samples[i].gpu) << "frame " << i;
  for (size_t i = 1; i < decoded.samples.size(); ++i) {
    const auto step = decoded.samples[i].due100ns - decoded.samples[i - 1].due100ns;
    EXPECT_NEAR(static_cast<double>(step), 333333.0, 2.0) << "frame " << i << " lost or repeated at the loop point";
  }
  // The picture restarts at each loop point: frame 30 shows frame 0's ramp value.
  EXPECT_NEAR(decoded.samples[30].bgr[1], decoded.samples[0].bgr[1], 2);
  EXPECT_NEAR(decoded.samples[60].bgr[1], decoded.samples[0].bgr[1], 2);
#endif
}

// #1602: a clip's video reader reads only its video stream. Media Foundation
// selects every stream of a file by default and queues a selected stream's
// samples that are never read, without bound. Float PCM in MP4 is one sample
// per audio frame (48000 a second), so the video reader of such a clip (the
// owner's AV1 clip) grew the process by ~34 MB a second, and the queues slowed
// every other reader in the process: two 4K loops froze up to 1.8 s at each
// loop point, longer each loop. Decoding a 10 s clip with float PCM audio
// (480000 audio samples) must not grow the process by its unread audio, on
// the CPU path and on the GPU path.
TEST(MediaFrameSourceCompatibility, AVideoReaderDoesNotQueueTheClipsUnreadAudio) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] unread-audio skipped: FFmpeg not found\n"); return; }
  audio_proxy_test::Folder folder("cvp-unread-audio-");
  const auto clip = folder.path / "fpcm.mp4";
  bool made = false;
  for (const auto& encoder : gpu_decode_test::kH264) {
    made = audio_proxy_test::runFfmpeg(ffmpeg,
        "-f lavfi -i \"color=c=gray:s=640x360:r=30:d=10\" -f lavfi -i \"sine=f=440:r=48000:d=10\" -ac 2 " + encoder +
        " -pix_fmt yuv420p -c:a pcm_f32le \"" + clip.string() + "\"");
    if (made) break;
  }
  if (!made) { std::fprintf(stderr, "[gpu-decode] unread-audio skipped: no FFmpeg H.264 encoder\n"); return; }
  const auto privateMb = [] {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return static_cast<long long>(counters.PrivateUsage >> 20);
  };
  auto consumer = gpu_decode_test::hardwareConsumer();
  for (const bool gpu : {false, true}) {
    if (gpu && !consumer) { std::fprintf(stderr, "[gpu-decode] unread-audio GPU half skipped: no hardware adapter\n"); break; }
    if (consumer && !gpu) consumer->unregister();
    if (consumer && gpu) ASSERT_TRUE(consumer->reregister());
    // Measured from frame 60, once the reader, decoder and frame buffers exist:
    // from there on, reading the video alone allocates nothing that stays.
    long long base = -1, peak = -1;
    const auto decoded = gpu_decode_test::decodeClip(clip.string(), gpu ? consumer.get() : nullptr, 300, [&](size_t n) {
      if (n == 60) base = peak = privateMb();
      if (n > 60) peak = (std::max)(peak, privateMb());
    });
    std::fprintf(stderr, "[gpu-decode] unread-audio %s: %zu frames decode=%s, private %lld MB at frame 60, %lld MB peak after\n",
                 gpu ? "gpu" : "cpu", decoded.samples.size(), corevideo::modules::mediaVideoDecodeName(decoded.decode),
                 base, peak);
    ASSERT_GE(decoded.samples.size(), 290u);
    if (!gpu) {
      EXPECT_EQ(decoded.decode, corevideo::modules::MediaVideoDecode::Software);
    } else if (decoded.decode != corevideo::modules::MediaVideoDecode::Hardware) {
      // A CPU fallback is not a GPU pass: skip only when this machine's
      // decoder cannot give GPU frames (as the other GPU tests do), else fail.
      if (gpu_decode_test::decoderCapabilityRefusal(decoded.reason)) {
        std::fprintf(stderr, "[gpu-decode] unread-audio GPU half skipped: %s\n", decoded.reason.c_str());
        continue;
      }
      EXPECT_TRUE(false) << "the GPU half fell back to the CPU: " << decoded.reason;
      continue;
    }
    // Queued, the unread audio of the remaining 8 s is ~300 MB.
    EXPECT_LT(peak - base, 32) << (gpu ? "GPU" : "CPU") << " video reader queued the clip's unread audio";
  }
#endif
}

// #1602, the audio reader's half: a clip's audio reader reads only its audio
// stream. Before, it left the video selected and Media Foundation queued every
// video sample it never read (~4 MB/s for an AAC clip with AV1 video). An AAC
// clip with high-bitrate video (~80 MB over its 10 s), read audio-only through
// the production decoder, must not grow the process by its video.
TEST(MediaFrameSourceCompatibility, AnAudioReaderDoesNotQueueTheClipsUnreadVideo) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] unread-video skipped: FFmpeg not found\n"); return; }
  audio_proxy_test::Folder folder("cvp-unread-video-");
  const auto clip = folder.path / "noise-aac.mp4";
  // Noise does not compress: MPEG-4 Part 2 at q 1 is ~8 MB of video a second.
  ASSERT_TRUE(audio_proxy_test::runFfmpeg(ffmpeg,
      "-f lavfi -i \"nullsrc=s=640x360:r=30:d=10,geq=lum='random(1)*255':cb=128:cr=128\" "
      "-f lavfi -i \"sine=f=440:r=48000:d=10\" -ac 2 -c:v mpeg4 -q:v 1 -c:a aac -shortest \"" + clip.string() + "\""));
  const auto videoMb = static_cast<long long>(std::filesystem::file_size(clip) >> 20);
  const auto privateMb = [] {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return static_cast<long long>(counters.PrivateUsage >> 20);
  };
  auto source = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
  ASSERT_TRUE(source != nullptr);
  corevideo::modules::MediaDecodeRequest request;
  request.kind = "media-video"; request.assetId = "unread-video"; request.sourceId = "media:unread-video";
  request.assetPath = clip.string(); request.playing = true;
  // One 20 ms window per poll, the media clock stepped by hand so 10 s of
  // audio is read as fast as the reader decodes it. Measured from window 100
  // (2 s in), once the reader and its decoder exist.
  int64_t nowMs = 1'000'000;
  int windows = 0;
  long long base = -1, peak = -1;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (windows < 450 && std::chrono::steady_clock::now() < deadline) {
    if (source->pollMediaAudioFrames(request, nowMs).empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    ++windows; nowMs += 20;
    if (windows == 100) base = peak = privateMb();
    if (windows > 100) peak = (std::max)(peak, privateMb());
  }
  std::fprintf(stderr, "[gpu-decode] unread-video: %d audio windows, clip %lld MB, private %lld MB at window 100, "
               "%lld MB peak after\n", windows, videoMb, base, peak);
  ASSERT_GE(windows, 450) << "the clip's audio was not delivered";
  EXPECT_LT(peak - base, 24) << "the audio reader queued the clip's unread video";
#endif
}

// Resource scale: two 4K and four 1080p clips open at once share one decode
// device, each with its own five-slot pool, inside the 512 MB GPU frame
// budget. Every clip must be on the GPU, or refused loudly with
// "residency-budget" and the numbers.
TEST(MediaFrameSourceCompatibility, TwoUhdAndFourHdClipsAtOnceStayOnTheGpu) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const auto ffmpeg = audio_proxy_test::findFfmpeg();
  if (ffmpeg.empty()) { std::fprintf(stderr, "[gpu-decode] scale skipped: FFmpeg not found\n"); return; }
  auto consumer = gpu_decode_test::hardwareConsumer();
  if (!consumer) { std::fprintf(stderr, "[gpu-decode] scale skipped: no hardware D3D11 adapter\n"); return; }
  audio_proxy_test::Folder folder("cvp-gpu-scale-");
  std::vector<std::string> clips;
  for (int i = 0; i < 6; ++i) {
    gpu_decode_test::Fixture fixture;
    fixture.width = i < 2 ? 3840 : 1920;
    fixture.height = i < 2 ? 2160 : 1080;
    const auto path = folder.path / ("clip" + std::to_string(i) + ".mp4");
    std::string encoder;
    if (!gpu_decode_test::makeRampClip(ffmpeg, {"-c:v h264_nvenc -rc constqp -qp 20 -g 30", "-c:v h264_mf -b:v 40M"},
                                       path, fixture, encoder)) {
      std::fprintf(stderr, "[gpu-decode] scale skipped: no FFmpeg encoder for %dx%d\n", fixture.width, fixture.height);
      return;
    }
    clips.push_back(path.string());
  }
  const size_t before = corevideo::modules::D3DVideoImage::residentBytes.load();
  struct Open {
    std::unique_ptr<corevideo::modules::IMediaDecoder> decoder;
    corevideo::modules::IMediaVideoPrefetch* prefetch = nullptr;
    corevideo::modules::MediaDecodeRequest request;
    std::vector<corevideo::modules::VideoFrame> held;  // what a playout queue + on-air frame keep
    int64_t lastId = 0;
    int frames = 0, gpuFrames = 0;
  };
  std::vector<Open> open(clips.size());
  for (size_t i = 0; i < clips.size(); ++i) {
    auto& o = open[i];
    o.decoder = corevideo::modules::createMediaFoundationMediaDecoderFactory()();
    o.prefetch = dynamic_cast<corevideo::modules::IMediaVideoPrefetch*>(o.decoder.get());
    ASSERT_TRUE(o.prefetch != nullptr);
    o.request.kind = "media-video"; o.request.assetId = "scale-" + std::to_string(i);
    o.request.sourceId = "media:" + o.request.assetId; o.request.assetPath = clips[i]; o.request.playing = true;
    o.prefetch->syncMediaClock(o.request, 1'000'000);
  }
  size_t peak = before;
  for (const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
       std::chrono::steady_clock::now() < deadline;) {
    bool all = true;
    for (auto& o : open) {
      if (o.frames >= 45) continue;
      all = false;
      for (auto& scheduled : o.prefetch->prefetchMediaVideo(o.request, 1'000'000)) {
        if (scheduled.frame.frameId == o.lastId) continue;
        o.lastId = scheduled.frame.frameId;
        ++o.frames;
        if (scheduled.frame.hasGpuPixels()) ++o.gpuFrames;
        o.held.push_back(std::move(scheduled.frame));
        if (o.held.size() > 4) o.held.erase(o.held.begin());  // queue of 3 + the frame on air
      }
    }
    peak = (std::max)(peak, corevideo::modules::D3DVideoImage::residentBytes.load());
    if (all) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  int onGpu = 0;
  for (size_t i = 0; i < open.size(); ++i) {
    const auto decode = open[i].prefetch->mediaVideoDecode();
    const auto reason = open[i].prefetch->mediaVideoDecodeReason();
    std::fprintf(stderr, "[gpu-decode] scale clip %zu (%s): frames=%d gpu=%d decode=%s%s%s\n", i,
                 i < 2 ? "3840x2160" : "1920x1080", open[i].frames, open[i].gpuFrames,
                 corevideo::modules::mediaVideoDecodeName(decode), reason.empty() ? "" : " reason=", reason.c_str());
    EXPECT_EQ(open[i].frames, 45) << "clip " << i;
    if (decode == corevideo::modules::MediaVideoDecode::Hardware) {
      ++onGpu;
      EXPECT_EQ(open[i].gpuFrames, open[i].frames) << "clip " << i;
    } else {
      EXPECT_EQ(reason.rfind("residency-budget", 0), 0u) << "clip " << i << " left the GPU for: " << reason;
    }
  }
  std::fprintf(stderr, "[gpu-decode] scale: %d/6 clips on the GPU; GPU frame residency %zu MB before, %zu MB peak "
               "(budget 512 MB)\n", onGpu, before >> 20, peak >> 20);
  EXPECT_EQ(onGpu, 6);
#endif
}

// #1590 opt-in evidence: real-time playback of real clips through the media
// worker and a 60 Hz render tick, as on Program. COREVIDEO_MEASURE_PLAYBACK =
// '|'-separated paths (only read), COREVIDEO_MEASURE_PLAYBACK_SECONDS (default
// 60), COREVIDEO_MEASURE_PLAYBACK_CPU=1 measures the CPU path (no GPU
// compositor registered), COREVIDEO_MEASURE_PLAYBACK_TOGETHER=1 plays every
// listed clip at once (GPU load). Prints per clip decoded/s, presented/s,
// frames the presentation skipped (a frame id that jumps), the longest hold
// in render ticks, how often the queue ran dry, the audio windows that were
// late (a 20 ms pacer slot with no window once the clip's audio started),
// and the process CPU. On the GPU path it fails when a clip skips 1% or more
// of its frames (#1602).
TEST(MediaFrameSourceCompatibility, MeasureRealTimePlaybackOfConfiguredClips) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const char* list = std::getenv("COREVIDEO_MEASURE_PLAYBACK");
  if (!list || !*list) return;
  const char* secondsText = std::getenv("COREVIDEO_MEASURE_PLAYBACK_SECONDS");
  const int seconds = secondsText ? (std::max)(5, std::atoi(secondsText)) : 60;
  const char* cpuText = std::getenv("COREVIDEO_MEASURE_PLAYBACK_CPU");
  const bool cpuPath = cpuText && std::string(cpuText) == "1";
  const char* togetherText = std::getenv("COREVIDEO_MEASURE_PLAYBACK_TOGETHER");
  const bool together = togetherText && std::string(togetherText) == "1";
  const auto steadyMs = [] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  };
  const auto processCpuMs = [] {
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const auto ms = [](const FILETIME& t) {
      return static_cast<int64_t>(((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10000);
    };
    return ms(kernel) + ms(user);
  };
  std::unique_ptr<gpu_decode_test::Consumer> consumer;
  if (!cpuPath) {
    consumer = gpu_decode_test::hardwareConsumer();
    ASSERT_TRUE(consumer != nullptr) << "no hardware adapter for the GPU path";
  }
  std::vector<std::string> paths;
  for (std::string rest = list; !rest.empty();) {
    const auto bar = rest.find('|');
    paths.push_back(rest.substr(0, bar));
    rest = bar == std::string::npos ? std::string{} : rest.substr(bar + 1);
  }
  std::vector<std::vector<std::string>> groups;
  if (together) groups.push_back(paths);
  else for (const auto& path : paths) groups.push_back({path});
  int serial = 0;
  for (const auto& group : groups) {
    corevideo::core::MediaTransports transports(corevideo::modules::createMediaFoundationMediaDecoderFactory());
    struct Measured {
      std::string path, sourceId;
      std::shared_ptr<corevideo::core::MediaTransports::Entry> entry;
      corevideo::core::MediaTransports::Status start;
      int64_t lastId = 0, skipped = 0, held = 0, longestHold = 0, gpuFrames = 0, cpuFrames = 0;
      int64_t emptyQueue = 0, longestDecodeGapMs = 0, longestHoldAtMs = 0;
      std::string longHolds;  // every hold of 10+ ticks: "<start ms>+<ticks>"
      std::atomic<int64_t> audioWindows{0}, audioLate{0};
      std::atomic<bool> audioStarted{false}, measuring{false};
    };
    std::vector<std::unique_ptr<Measured>> clips;
    std::vector<corevideo::core::MediaTransportDesired> desired;
    for (const auto& path : group) {
      auto clip = std::make_unique<Measured>();
      clip->path = path;
      corevideo::core::MediaTransportDesired row;
      row.assetId = "playback-" + std::to_string(++serial);
      row.sourceId = clip->sourceId = "media:" + row.assetId;
      row.path = path; row.kind = "video"; row.onProgram = true; row.loop = true;
      desired.push_back(row);
      clips.push_back(std::move(clip));
    }
    std::atomic<bool> stop{false};
    std::thread pacer([&] {
      for (int64_t tick = steadyMs(); !stop.load(); tick += 20) {
        const auto windows = transports.popAudio(tick);
        for (auto& clip : clips) {
          const bool got = std::any_of(windows.begin(), windows.end(),
                                       [&](const auto& w) { return w.participantId == clip->sourceId; });
          if (got) clip->audioStarted.store(true);
          if (!clip->measuring.load()) continue;
          if (got) ++clip->audioWindows;
          else if (clip->audioStarted.load()) ++clip->audioLate;
        }
        while (steadyMs() < tick + 20 && !stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
    auto opened = transports.apply(desired, 0);
    if (opened.size() != clips.size()) {
      stop.store(true);
      pacer.join();
      EXPECT_TRUE(false) << "did not open every clip";
      continue;
    }
    for (auto& change : opened)
      for (auto& clip : clips)
        if (clip->sourceId == change.sourceId) clip->entry = change.entry;
    const auto rowOf = [&](const std::string& sourceId) {
      for (const auto& row : transports.snapshot())
        if (row.sourceId == sourceId) return row;
      return corevideo::core::MediaTransports::Status{};
    };
    // Program's render tick at 60 Hz. Warm up 2 s, then measure.
    const auto anchor = std::chrono::steady_clock::now();
    const auto tickAt = [&](int tick) { return anchor + std::chrono::nanoseconds(tick * 1000000000LL / 60); };
    const int warmTicks = 120, totalTicks = warmTicks + seconds * 60;
    int64_t startCpu = 0;
    // This process's local video memory (the consumer's adapter), every 10 s.
    std::string vram;
    const auto vramMb = [&]() -> long long {
      if (!consumer) return -1;
      Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
      Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
      Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
      DXGI_QUERY_VIDEO_MEMORY_INFO info{};
      if (FAILED(consumer->device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter.As(&adapter3)) ||
          FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return -1;
      return static_cast<long long>(info.CurrentUsage >> 20);
    };
    for (int tick = 0; tick < totalTicks; ++tick) {
      std::this_thread::sleep_until(tickAt(tick));
      const auto now100ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(tickAt(tick).time_since_epoch()).count() / 100;
      if (tick == warmTicks) startCpu = processCpuMs();
      if (tick >= warmTicks && (tick - warmTicks) % 600 == 0) vram += " " + std::to_string(vramMb());
      for (auto& clip : clips) {
        const auto frame = corevideo::core::MediaTransports::selectVideo(*clip->entry, now100ns);
        if (tick == warmTicks) {
          clip->start = rowOf(clip->sourceId);
          clip->lastId = frame ? frame->frameId : 0;
          clip->measuring.store(true);
        }
        if (tick <= warmTicks || !frame) continue;
        if (tick % 2 == 0) {  // the decoder side: is it keeping the queue fed?
          const auto now = rowOf(clip->sourceId);
          if (now.videoQueued == 0) ++clip->emptyQueue;
          clip->longestDecodeGapMs = (std::max)(clip->longestDecodeGapMs, now.lastDecodedAgeMs);
        }
        if (frame->frameId == clip->lastId) {
          if (++clip->held > clip->longestHold) {
            clip->longestHold = clip->held;
            clip->longestHoldAtMs = (tick - warmTicks) * 1000 / 60;  // into the measured window
          }
          continue;
        }
        if (frame->frameId > clip->lastId + 1) clip->skipped += frame->frameId - clip->lastId - 1;
        if (clip->held >= 10)
          clip->longHolds += " " + std::to_string((tick - warmTicks - clip->held) * 1000 / 60) + "+" +
                             std::to_string(clip->held);
        clip->lastId = frame->frameId;
        clip->held = 0;
        if (frame->hasGpuPixels()) ++clip->gpuFrames;
        if (frame->hasPixels()) ++clip->cpuFrames;
      }
    }
    const double cpuMs = static_cast<double>(processCpuMs() - startCpu);
    for (auto& clip : clips) clip->measuring.store(false);
    stop.store(true);
    pacer.join();
    const double window = seconds;
    for (auto& clip : clips) {
      const auto end = rowOf(clip->sourceId);
      std::fprintf(stderr,
                   "[playback] path=%s together=%zu decode=%s seconds=%d decoded_per_s=%.2f presented_per_s=%.2f "
                   "skipped=%lld longest_hold_ticks=%lld (at %lld ms) queue_empty=%lld/%d longest_decode_gap_ms=%lld "
                   "long_holds=[%s ] audio_windows=%lld audio_late=%lld gpu_frames=%lld cpu_frames=%lld process_cpu=%.1f%% of one core "
                   "file=%s%s%s\n",
                   cpuPath ? "cpu" : "gpu", clips.size(), corevideo::modules::mediaVideoDecodeName(end.videoDecode),
                   seconds, (end.decodedVideoFrames - clip->start.decodedVideoFrames) / window,
                   (end.presentedVideoFrames - clip->start.presentedVideoFrames) / window,
                   static_cast<long long>(clip->skipped), static_cast<long long>(clip->longestHold),
                   static_cast<long long>(clip->longestHoldAtMs), static_cast<long long>(clip->emptyQueue), seconds * 30,
                   static_cast<long long>(clip->longestDecodeGapMs), clip->longHolds.c_str(),
                   static_cast<long long>(clip->audioWindows.load()),
                   static_cast<long long>(clip->audioLate.load()), static_cast<long long>(clip->gpuFrames),
                   static_cast<long long>(clip->cpuFrames), cpuMs / (window * 10.0), clip->path.c_str(),
                   end.videoDecodeReason.empty() ? "" : " reason=", end.videoDecodeReason.c_str());
      // #1602 acceptance: on the GPU path every clip, alone or together,
      // presents with under 1% of its frames skipped.
      if (!cpuPath) {
        const auto presented = end.presentedVideoFrames - clip->start.presentedVideoFrames;
        EXPECT_LT(clip->skipped * 100, presented) << clip->path << ": " << clip->skipped << " of " << presented
                                                  << " frames skipped (long holds:" << clip->longHolds << " )";
      }
    }
    std::fprintf(stderr, "[playback] process VRAM MB every 10 s:%s\n", vram.c_str());
    for (const auto& warning : transports.warnings()) std::fprintf(stderr, "[playback]   warning: %s\n", warning.c_str());
    (void)transports.apply({}, 0);
  }
#endif
}

// #1590 opt-in evidence: how fast the production decoder delivers frames with
// no clock (the prefetch path pulled as fast as it returns them).
// COREVIDEO_MEASURE_DECODE_SPEED = '|'-separated paths; the first 600 frames.
TEST(MediaFrameSourceCompatibility, MeasureDecodeSpeedOfConfiguredClips) {
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER
  const char* list = std::getenv("COREVIDEO_MEASURE_DECODE_SPEED");
  if (!list || !*list) return;
  auto consumer = gpu_decode_test::hardwareConsumer();
  for (std::string rest = list; !rest.empty();) {
    const auto bar = rest.find('|');
    const std::string path = rest.substr(0, bar);
    rest = bar == std::string::npos ? std::string{} : rest.substr(bar + 1);
    for (const bool gpu : {false, true}) {
      if (!consumer && gpu) break;
      if (consumer && !gpu) consumer->unregister();
      if (consumer && gpu && !consumer->registration) consumer->reregister();
      const auto started = std::chrono::steady_clock::now();
      const auto decoded = gpu_decode_test::decodeClip(path, gpu ? consumer.get() : nullptr, 600);
      const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
      std::fprintf(stderr, "[decode-speed] decode=%s frames=%zu seconds=%.2f fps=%.1f file=%s\n",
                   corevideo::modules::mediaVideoDecodeName(decoded.decode), decoded.samples.size(), elapsed,
                   decoded.samples.size() / elapsed, path.c_str());
    }
  }
#endif
}
