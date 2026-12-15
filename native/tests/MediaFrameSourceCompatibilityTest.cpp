#include "modules/Interfaces.h"
#include "modules/MediaVideoPresentation.h"
#include "core/MediaTransports.h"

#include <gtest/gtest.h>

#include <algorithm>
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
  EXPECT_EQ(frames.front().pixelWidth, 1920);
  EXPECT_EQ(frames.front().pixelHeight, 1080);
  EXPECT_EQ(frames.front().pixelStride, 1920 * 4);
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
            if (frame && frame->hasPixels()) firstPictureAt = steadyMs();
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
