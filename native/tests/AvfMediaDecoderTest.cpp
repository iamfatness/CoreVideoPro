#include "AvfMediaFixtures.h"
#include "modules/Interfaces.h"
#include "modules/MediaClipDecoder.h"
#include "modules/MediaVideoPresentation.h"
#include "modules/PixelBufferVideoFrame.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <memory>
#include <thread>
#include <vector>

// The reader seam's Apple side. Deliberately not in Interfaces.h (production
// reaches it only through createAvFoundationMediaDecoderFactory); declared here
// so the reader CONTRACT can be driven directly.
namespace corevideo::modules {
std::shared_ptr<IClipReaderFactory> createAvFoundationClipReaderFactory();
uint64_t avfMediaDecoderCpuFrameCopiesForTest();
}

using namespace corevideo;
namespace {
int64_t steadyMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::filesystem::path tmp(const std::string& name) {
  return std::filesystem::temp_directory_path() /
         ("corevideo-avf-" + std::to_string(steadyMs()) + "-" + name);
}
struct Cleanup { std::filesystem::path p; ~Cleanup() { std::error_code e; std::filesystem::remove(p, e); } };
modules::MediaDecodeRequest req(const std::filesystem::path& p, bool playing, bool loop = false) {
  modules::MediaDecodeRequest r;
  r.kind = "media-video"; r.sourceId = "media:fx"; r.assetId = "fx"; r.assetKind = "stinger";
  r.assetPath = p.string(); r.playing = playing; r.loop = loop;
  return r;
}
std::vector<modules::VideoFrame> pollUntilFrame(modules::IMediaDecoder& d,
    const modules::MediaDecodeRequest& r, int timeoutMs = 3000) {
  const auto deadline = steadyMs() + timeoutMs;
  while (steadyMs() < deadline) {
    auto f = d.pollMediaFrames(r, steadyMs());
    if (!f.empty()) return f;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return {};
}
std::array<int, 4> px(const modules::VideoFrame& f, int x, int y) {
  const size_t o = static_cast<size_t>(y) * f.pixelStride + static_cast<size_t>(x) * 4;
  return {(*f.pixels)[o], (*f.pixels)[o + 1], (*f.pixels)[o + 2], (*f.pixels)[o + 3]};
}
}  // namespace

TEST(AvfMediaDecoder, TheFactoryIsLiveAndTheCapabilityIsAvailable) {
  ASSERT_TRUE(static_cast<bool>(modules::createAvFoundationMediaDecoderFactory()));
  auto modulesSet = modules::createDefaultModules();
  ASSERT_TRUE(static_cast<bool>(modulesSet.mediaDecoderFactory));
  EXPECT_EQ(modulesSet.capabilityConstruction["media-clip-playback"].state, "available");
}

TEST(AvfMediaDecoder, ACuePosterIsTheFirstFrameAndOpaque) {
  // Fixture: 640x360 @30, 10 red frames then 10 blue. Red = BGRA(0x20,0x20,0xE0).
  const auto p = tmp("cue.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 640, 360, 30, {{10, 0x20, 0x20, 0xE0}, {10, 0xE0, 0x20, 0x20}}), "");
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  const auto f = pollUntilFrame(*d, req(p, false));
  ASSERT_EQ(f.size(), 1u);
  EXPECT_EQ(f[0].width, 640); EXPECT_EQ(f[0].height, 360); EXPECT_EQ(f[0].pixelStride, 640 * 4);
  const auto centre = px(f[0], 320, 180);
  EXPECT_NEAR(centre[2], 0xE0, 8); EXPECT_NEAR(centre[0], 0x20, 8);
  for (size_t o = 3; o < f[0].pixels->size(); o += 4) ASSERT_EQ((*f[0].pixels)[o], 0xff) << "opaque codec";
  EXPECT_TRUE(d->warnings().empty());
}

TEST(AvfMediaDecoder, Bt709LimitedBarsDecodeToTheirKnownRgb) {
  // Independent oracle: the quadrants' Y/Cb/Cr are fixture constants; expected RGB is the
  // BT.709 limited-range inverse, computed by hand. Margins that discriminate the failure modes:
  // full-range decoding moves black to ~16 and white to ~235 (16 off); a BT.601 matrix moves
  // green's R to ~20 (20 off). Tolerance 6 < both margins.
  // Mutation results on macOS 26.3 / M3 Max (rule 7): decoding 4:2:0 with a BT.601 matrix on the CPU
  // goes RED here. Dropping AVVideoColorPropertiesKey from the reader's output settings, or asking it
  // for a BT.601 matrix, stays GREEN: VideoToolbox converts by the SOURCE's tagged matrix either way.
  // So that key is CONFIRMATORY on this OS (rule 8), not what this test pins; the test pins the pixels.
  const auto p = tmp("bars.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeBt709BarsClip(p, 10, 30), "");
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  const auto f = pollUntilFrame(*d, req(p, false));
  ASSERT_EQ(f.size(), 1u);
  const auto black = px(f[0], 16, 16), white = px(f[0], 48, 16), green = px(f[0], 16, 48), red = px(f[0], 48, 48);
  for (int ch = 0; ch < 3; ++ch) { EXPECT_NEAR(black[ch], 0, 6); EXPECT_NEAR(white[ch], 255, 6); }
  EXPECT_NEAR(green[2], 0, 6); EXPECT_NEAR(green[1], 255, 6); EXPECT_NEAR(green[0], 0, 6);
  EXPECT_NEAR(red[2], 255, 6); EXPECT_NEAR(red[1], 0, 6); EXPECT_NEAR(red[0], 0, 6);
}

TEST(AvfMediaDecoder, AProRes4444AlphaClipReachesTheOwnerAsStraightAlpha) {
  // Source pixel BGRA(0, 0, 200, 128), straight. Premultiplied output would read R ~100.
  const auto p = tmp("alpha.mov"); Cleanup c{p};
  const auto written = corevideo::testing::writeFlatColourClip(p, 64, 64, 30, {{10, 0, 0, 200, 128}}, /*prores4444=*/true);
  ASSERT_EQ(written, "") << "the alpha fixture could not be written on this OS: " << written;
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  const auto f = pollUntilFrame(*d, req(p, false));
  ASSERT_EQ(f.size(), 1u);
  const auto v = px(f[0], 32, 32);
  EXPECT_NEAR(v[3], 128, 4); EXPECT_NEAR(v[2], 200, 6);
}

TEST(AvfMediaDecoder, PlayPauseResumeOnTheRealClockContinuesTheClip) {
  // The Windows oracle (MediaFoundationMediaFrameSource.PausingMidPlayback…, now re-gated) on the
  // prefetch path the owner actually uses. Fixture: 2 s @30, 60 frames.
  const auto p = tmp("pause.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 128, 72, 30, {{30, 0x20, 0x20, 0xE0}, {30, 0xE0, 0x20, 0x20}}), "");
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
  ASSERT_NE(pre, nullptr);
  auto r = req(p, true);
  pre->syncMediaClock(r, steadyMs());
  int64_t held = 0;
  for (auto deadline = steadyMs() + 3000; held < 5 && steadyMs() < deadline;) {
    for (auto& s : pre->prefetchMediaVideo(r, steadyMs())) held = s.frame.frameId;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_GE(held, 5); ASSERT_LT(held, 50);
  r.playing = false; pre->syncMediaClock(r, steadyMs());
  for (auto end = steadyMs() + 300; steadyMs() < end;) {
    const auto f = d->pollMediaFrames(r, steadyMs());
    ASSERT_EQ(f.size(), 1u); EXPECT_EQ(f[0].frameId, held);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  r.playing = true; pre->syncMediaClock(r, steadyMs());
  int64_t next = held;
  for (auto deadline = steadyMs() + 2000; next == held && steadyMs() < deadline;) {
    for (auto& s : pre->prefetchMediaVideo(r, steadyMs())) next = s.frame.frameId;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(next, held + 1) << "the next frame of the same reader, not a reopen and not a skip";
}

TEST(AvfMediaDecoder, AClipEndsOnItsLastFrame) {
  const auto p = tmp("short.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 64, 64, 30, {{30, 0x40, 0x40, 0x40}}), "");   // 1 s
  {
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
    auto r = req(p, true); pre->syncMediaClock(r, steadyMs());
    for (auto deadline = steadyMs() + 3000; !pre->mediaEnded() && steadyMs() < deadline;) {
      (void)pre->prefetchMediaVideo(r, steadyMs());
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_TRUE(pre->mediaEnded());
    EXPECT_EQ(pre->mediaDurationMs(), 1000);
    const auto held = d->pollMediaFrames(r, steadyMs());
    ASSERT_EQ(held.size(), 1u); EXPECT_EQ(held[0].frameId, 30);
  }
}

// A real-clock cost claim (#1403): split from AClipEndsOnItsLastFrame and run under the `realtime`
// ctest label (native/CMakeLists.txt). A stalled shared macOS VM measured an 85 ms seam (main-red
// 2026-12-11; 45 ms on the run before). The loop rules are proven on a manual clock in the main ctest
// (MediaClipDecoder.ALoopPreopensItsNextReaderAndAdvancesTheOffset, AudioWindowsAreContiguousAcrossALoopSeam)
// and the Mac loop keeping going in AvfMediaPixelTest.ALoopingVideoBackgroundKeepsChangingPastItsEnd.
TEST(AvfMediaDecoder, ALoopSeamCostsAtMostOneExtraFramePeriodOnTheRealClock) {
  const auto p = tmp("short-loop.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 64, 64, 30, {{30, 0x40, 0x40, 0x40}}), "");   // 1 s
  {
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
    auto r = req(p, true, /*loop=*/true); pre->syncMediaClock(r, steadyMs());
    // Consume at presentation pace through MediaVideoPresentation, exactly as the owner does,
    // and measure the longest wall gap between new on-air frames across 2.5 s (2 seams).
    modules::MediaVideoPresentation presentation;
    int64_t lastId = 0, lastChangeMs = steadyMs(), worstGapMs = 0, newFrames = 0;
    for (auto end = steadyMs() + 2500; steadyMs() < end;) {
      if (presentation.hasRoom()) for (auto& s : pre->prefetchMediaVideo(r, steadyMs())) presentation.push(std::move(s));
      const auto& on = presentation.select(steadyMs() * 10000);
      if (on.hasPixels() && on.frameId != lastId) {
        if (lastId != 0) worstGapMs = std::max(worstGapMs, steadyMs() - lastChangeMs);
        lastId = on.frameId; lastChangeMs = steadyMs(); ++newFrames;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::fprintf(stderr, "[avf-loop-seam] worst gap %lld ms over %lld frames\n",
                 static_cast<long long>(worstGapMs), static_cast<long long>(newFrames));
    EXPECT_FALSE(pre->mediaEnded());
    EXPECT_GE(newFrames, 66) << "2.5 s @30 = 75 frames; a stalled seam loses many";
    EXPECT_LE(worstGapMs, 67) << "the seam may cost at most one extra frame period (2 x 33.3 ms)";
  }
}

TEST(AvfMediaDecoder, MissingAndUnsupportedFilesFailLoudly) {
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  const auto missing = tmp("absent.mp4");
  EXPECT_TRUE(pollUntilFrame(*d, req(missing, true), 1500).empty());
  ASSERT_FALSE(d->warnings().empty());
  EXPECT_EQ(d->warnings()[0].rfind("Media asset fx could not be opened for Program playback: ", 0), 0u);
  EXPECT_NE(d->warnings()[0].find("does not exist"), std::string::npos);
  const auto webm = tmp("clip.webm"); Cleanup c{webm};
  { std::ofstream(webm) << "not really webm"; }
  auto w = modules::createAvFoundationMediaDecoderFactory()();
  EXPECT_TRUE(pollUntilFrame(*w, req(webm, false), 1500).empty());
  ASSERT_FALSE(w->warnings().empty());
  EXPECT_NE(w->warnings()[0].find("WebM playback on Mac needs FFmpeg"), std::string::npos);
}

TEST(AvfMediaDecoder, DestroyingMidReadNeverCallsBackIntoARetiredDecoder) {
  const auto p = tmp("churn.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 640, 360, 60, {{120, 0x30, 0x60, 0x90}}), "");
  auto alive = std::make_shared<std::atomic<bool>>(true);
  auto lateWakes = std::make_shared<std::atomic<int>>(0);
  for (int i = 0; i < 50; ++i) {
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
    auto token = std::make_shared<std::atomic<bool>>(true);
    pre->setMediaWakeCallback([token, lateWakes] { if (!token->load()) lateWakes->fetch_add(1); });
    auto r = req(p, true); pre->syncMediaClock(r, steadyMs());
    for (int k = 0; k < i % 7; ++k) (void)pre->prefetchMediaVideo(r, steadyMs());
    d.reset();
    token->store(false);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(lateWakes->load(), 0);
}

TEST(AvfMediaDecoder, SixteenDecodersOpenAndEachDeliversAFrame) {
  // MediaTransports' cap is 16 (MediaTransports.h:552). If VideoToolbox refuses earlier, this
  // must fail with the decoder's own warning, which is what the operator would see.
  const auto p = tmp("sixteen.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 1920, 1080, 30, {{30, 0x50, 0x50, 0x50}}), "");
  std::vector<std::unique_ptr<modules::IMediaDecoder>> decoders;
  for (int i = 0; i < 16; ++i) decoders.push_back(modules::createAvFoundationMediaDecoderFactory()());
  for (int i = 0; i < 16; ++i) {
    const auto f = pollUntilFrame(*decoders[i], req(p, false), 5000);
    EXPECT_EQ(f.size(), 1u) << "decoder " << i << ": "
        << (decoders[i]->warnings().empty() ? std::string("no warning") : decoders[i]->warnings()[0]);
  }
}

TEST(AvfMediaDecoder, AReaderNeverWakesAfterItsDestructorReturns) {
  // The reader contract itself (MediaClipDecoder.h: "no callback may run after the destructor
  // returns"), driven with nothing in front of the reader.
  // CONFIRMATORY (rule 8), and said so because the named mutation did NOT go red: with the queue
  // drain removed (3 runs), and with the drain and the wake's cancelled check both removed, this test
  // and DestroyingMidReadNeverCallsBackIntoARetiredDecoder stayed green on an M3 Max. Three layers
  // overlap (cancelReading + the cancelled flag at the top of each decode, the drain, and
  // MediaClipDecoder clearing its relay first); the window the drain closes — a decode already past
  // its cancelled check when the destructor returns — is microseconds wide and no test here hits it.
  // The drain is correct by construction, not by this assertion.
  const auto p = tmp("reader-churn.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 640, 360, 60, {{120, 0x30, 0x60, 0x90}}), "");
  const auto readers = modules::createAvFoundationClipReaderFactory();
  ASSERT_NE(readers, nullptr);
  auto lateWakes = std::make_shared<std::atomic<int>>(0);
  int samplesTaken = 0;
  for (int i = 0; i < 50; ++i) {
    auto alive = std::make_shared<std::atomic<bool>>(true);
    std::string error;
    auto reader = readers->openVideo(p.string(), [alive, lateWakes] { if (!alive->load()) lateWakes->fetch_add(1); }, error);
    ASSERT_NE(reader, nullptr);
    // i % 7 == 0 destroys it while it is still opening; the others mid-stream, each take having
    // just scheduled the next decode on the reader's queue.
    for (int k = 0; k < i % 7; ++k) {
      modules::ClipVideoSample sample;
      for (auto deadline = steadyMs() + 3000; steadyMs() < deadline;) {
        if (reader->take(sample, error) == modules::ClipReadStatus::Ready) { ++samplesTaken; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    reader.reset();
    alive->store(false);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_EQ(samplesTaken, 147) << "fixture fact: sum of i % 7 for i in 0..49; fewer means takes timed out";
  EXPECT_EQ(lateWakes->load(), 0);
}

// CI crash 2026-11-24 (PR #1242's native-metal-macos, and reproduced on main):
// the destructor called -[AVAssetReader cancelReading] on the OWNER's thread
// while decodeNext was inside -[AVAssetReaderOutput copyNextSampleBuffer] on
// the reader's queue. AVAssetReader does not support those two concurrently:
// EXC_BAD_ACCESS in FigSimpleMutexUnlock under copyNextSampleBuffer, about one
// AvfMediaPixel run in five. This forces the overlap: 1080p samples (a slow
// read), destroy right after a take() has scheduled the next decode, many times.
// Red = the process crashes; there is no softer signal for a use-after-free.
TEST(AvfMediaDecoder, DestroyingDuringAReadNeverRacesTheReaderItself) {
  const auto p = tmp("reader-race.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p, 1920, 1080, 60, {{90, 0x20, 0x40, 0x80}}), "");
  const auto readers = modules::createAvFoundationClipReaderFactory();
  ASSERT_NE(readers, nullptr);
  int samplesBeforeDestroy = 0;
  for (int i = 0; i < 300; ++i) {
    std::string error;
    auto reader = readers->openVideo(p.string(), [] {}, error);
    ASSERT_NE(reader, nullptr) << error;
    modules::ClipVideoSample sample;
    for (auto deadline = steadyMs() + 3000; steadyMs() < deadline;) {
      if (reader->take(sample, error) == modules::ClipReadStatus::Ready) { ++samplesBeforeDestroy; break; }
      std::this_thread::yield();
    }
    reader.reset();  // the take() above just queued a decode: destroy while it reads
  }
  EXPECT_EQ(samplesBeforeDestroy, 300) << "fixture invariant: every reader delivered a sample before it was destroyed";
}

TEST(AvfMediaDecoder, A440HzClipDecodesTo440HzStereoAt48k) {
  // Fixture: 3 s of H.264 + AAC, a 440 Hz sine at amplitude 0.5 on both channels.
  const auto p = tmp("tone.mp4"); Cleanup c{p};
  const auto toneWritten = corevideo::testing::writeToneClip(p.string(), 3, 440.0);
  ASSERT_EQ(toneWritten, "") << toneWritten;
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
  ASSERT_NE(pre, nullptr);
  auto r = req(p, true);
  const auto startMs = steadyMs();
  pre->syncMediaClock(r, startMs);
  // One second of windows on the owner's cadence: a 20 ms audio slot, video polled too. The slots
  // are media-time slots (start + n * 20 ms), each asked for once the wall clock reaches it, so the
  // windows are contiguous and the left channel can be judged as one signal.
  std::vector<float> left;
  float peak = 0.f;
  int windows = 0;
  for (int slot = 10; slot < 60; ++slot) {  // 0.2 s .. 1.2 s: clear of the AAC encoder's start-up ramp
    const auto slotMs = startMs + slot * 20;
    std::vector<modules::AudioFrame> frames;
    for (const auto deadline = slotMs + 2000; steadyMs() < deadline;) {
      if (steadyMs() >= slotMs) {
        (void)pre->prefetchMediaVideo(r, steadyMs());
        frames = d->pollMediaAudioFrames(r, slotMs);
        if (!frames.empty()) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(frames.size(), 1u) << "slot " << slot << " produced no window";
    const auto& frame = frames.front();
    ASSERT_EQ(frame.sampleRate, 48000); ASSERT_EQ(frame.channels, 2); ASSERT_EQ(frame.sampleCount, 960);
    ASSERT_EQ(frame.pcm.size(), 1920u);
    ++windows;
    for (size_t i = 0; i < frame.pcm.size(); i += 2) {
      left.push_back(frame.pcm[i]);
      peak = (std::max)(peak, std::abs(frame.pcm[i]));
    }
  }
  ASSERT_EQ(windows, 50);
  ASSERT_EQ(left.size(), 48000u) << "fixture fact: 50 windows of 960 frames is exactly one second";
  EXPECT_GT(peak, 0.1f);
  int crossings = 0;
  for (size_t i = 1; i < left.size(); ++i) {
    if ((left[i - 1] < 0.f) != (left[i] < 0.f)) ++crossings;
  }
  EXPECT_NEAR(crossings / 2.0, 440.0, 10.0) << "the tone, not noise and not a resampled pitch";
  EXPECT_TRUE(d->warnings().empty());
}

// #1214. The owner must deliver a non-looping clip's audio to its end. The
// baseline is the SAME decoder read alone on the owner's 20 ms slot cadence
// until it has nothing left, which proves the file's audio runs to its end.
// The REAL MediaTransports owner is then judged on the TAIL: the playback
// position (the decoder's clock, published in the snapshot) at which its last
// audible window was delivered must be within one window of the media's end.
// The window COUNT is not the judge: the owner's audio starts a window or two
// late on a cold AVFoundation open (its demand clock runs from the open), which
// is a start-up property and not this defect.
//
// The test plays the audio CONSUMER, and it must be a lossless one. The
// owner's demand clock (MediaAudioDemandClock) drops windows a late consumer
// missed, by design, so media audio never falls behind video. A wall-clock
// consumer that stalls 20+ ms inside the clip's last 40 ms (a loaded CI VM)
// therefore loses the tail and reads exactly like this defect (#1220 CI:
// "last audible window at position 955"). Both consumers below demand
// consecutive 20 ms slots on a virtual clock that never runs ahead of the
// wall clock and never jumps a slot, catching up one slot per pass after a
// stall, so only the owner's delivery is judged.
#include "core/MediaTransports.h"
namespace {
bool audible(const modules::AudioFrame& frame) {
  return std::any_of(frame.pcm.begin(), frame.pcm.end(), [](float v) { return v != 0.f; });
}
}  // namespace

TEST(AvfMediaDecoder, TheOwnerDeliversANonLoopingClipsAudioToItsEnd) {
  const auto p = tmp("tone-end.mp4"); Cleanup c{p};
  const auto written = corevideo::testing::writeToneClip(p.string(), 1, 440.0);
  ASSERT_EQ(written, "") << written;

  int baseline = 0;
  {
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
    ASSERT_NE(pre, nullptr);
    auto r = req(p, true);
    const auto startMs = steadyMs();
    pre->syncMediaClock(r, startMs);
    int silentSlots = 0;
    for (int slot = 0; slot < 150 && silentSlots < 10; ++slot) {
      const auto slotMs = startMs + slot * 20;
      std::vector<modules::AudioFrame> frames;
      // A slot reached late (the test thread was descheduled) still gets its full wait.
      for (const auto deadline = (std::max)(slotMs, steadyMs()) + 300; steadyMs() < deadline;) {
        if (steadyMs() >= slotMs) {
          (void)pre->prefetchMediaVideo(r, steadyMs());
          frames = d->pollMediaAudioFrames(r, slotMs);
          if (!frames.empty()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (!frames.empty() && audible(frames.front())) { ++baseline; silentSlots = 0; } else if (baseline > 0) ++silentSlots;
    }
  }
  ASSERT_GE(baseline, 49) << "fixture fact: the file holds a 1 s tone, 50 windows of 20 ms";

  core::MediaTransports t(modules::createAvFoundationMediaDecoderFactory());
  core::MediaTransportDesired desired;
  desired.sourceId = "media:fx"; desired.assetId = "fx"; desired.path = p.string(); desired.kind = "stinger";
  desired.onProgram = true;
  auto opened = t.apply({desired}, 0);
  ASSERT_EQ(opened.size(), 1u);
  auto e = opened.front().entry;
  int delivered = 0;
  int64_t endedAtMs = -1, durationMs = -1, lastAudibleAtPositionMs = -1, positionWhenEnded = -1;
  int64_t demandMs = -1;  // the lossless consumer's clock: the first pop anchors it, then +20 ms per slot
  for (const auto deadline = steadyMs() + 5000; steadyMs() < deadline;) {
    const auto now = steadyMs();
    if (demandMs < 0) demandMs = now; else if (demandMs + 20 <= now) demandMs += 20;
    (void)core::MediaTransports::selectVideo(*e, now * 10000);
    int64_t position = -1;
    bool ended = false;
    for (const auto& row : t.snapshot()) {
      if (row.sourceId != "media:fx") continue;
      ended = row.state == core::MediaTransportState::Ended;
      position = row.positionMs;
      if (row.durationMs > 0) durationMs = row.durationMs;
    }
    for (const auto& window : t.popAudio(demandMs)) {
      if (audible(window)) { ++delivered; lastAudibleAtPositionMs = position; }
    }
    if (ended && endedAtMs < 0) { endedAtMs = now; positionWhenEnded = lastAudibleAtPositionMs; }
    if (endedAtMs >= 0 && now - endedAtMs > 300) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::fprintf(stderr, "[avf-clip-end] audible windows: decoder alone %d, owner %d; last audible window at "
               "position %lld ms (%lld when Ended) of %lld ms\n", baseline, delivered,
               static_cast<long long>(lastAudibleAtPositionMs), static_cast<long long>(positionWhenEnded),
               static_cast<long long>(durationMs));
  ASSERT_GE(endedAtMs, 0) << "the clip never reached Ended";
  ASSERT_EQ(durationMs, 1000) << "fixture fact";
  // The last window starts at that position and covers 20 ms; one more window of slack for the
  // snapshot's position being sampled by the worker, not at the pop.
  EXPECT_GE(lastAudibleAtPositionMs, durationMs - 40) << "the owner cut the clip's audio tail";
  EXPECT_EQ(positionWhenEnded, lastAudibleAtPositionMs) << "audio was still delivered after Ended";
}

// AUDIO THAT OUTLASTS ITS VIDEO PLAYS TO ITS LAST WINDOW, WITHOUT A GAP,
// THROUGH THE REAL DECODER
// (audio-tail investigation, 2026-12-03). The video reader reaches EOS first;
// the owner must hold the clip Live until the AVFoundation AUDIO reader reports
// its own end (MediaClipDecoder::mediaAudioEnded), never on an empty poll while
// that reader is still decoding asynchronously. REAL CLOCK, so ctest label
// `realtime` (native/CMakeLists.txt COREVIDEO_REALTIME_TEST_FILTER): a stalled
// VM can still underrun a window anywhere. The consumer is the production
// pacer's: consecutive 20 ms slots on their scheduled times, catching up back
// to back after a stall. Fixture: 1 s of H.264 video, 1.3 s of 440 Hz AAC.
TEST(AvfMediaDecoder, AClipWhoseAudioOutlastsItsVideoPlaysToItsLastWindowWithoutAGapOnTheRealClock) {
  const auto p = tmp("tone-long-audio.mp4"); Cleanup c{p};
  const auto written = corevideo::testing::writeToneClip(p.string(), 1, 440.0, /*audioMillis=*/1300);
  ASSERT_EQ(written, "") << written;

  // The decoder alone, one slot at a time with a generous wait per slot: how
  // many audible 20 ms windows this file really holds (AAC priming and the
  // last partial packet make that a little under 65).
  int baseline = 0;
  {
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
    ASSERT_NE(pre, nullptr);
    auto r = req(p, true);
    const auto startMs = steadyMs();
    pre->syncMediaClock(r, startMs);
    int silentSlots = 0;
    for (int slot = 0; slot < 150 && silentSlots < 10; ++slot) {
      const auto slotMs = startMs + slot * 20;
      std::vector<modules::AudioFrame> frames;
      for (const auto deadline = (std::max)(slotMs, steadyMs()) + 300; steadyMs() < deadline;) {
        if (steadyMs() >= slotMs) {
          (void)pre->prefetchMediaVideo(r, steadyMs());
          frames = d->pollMediaAudioFrames(r, slotMs);
          if (!frames.empty()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (!frames.empty() && audible(frames.front())) { ++baseline; silentSlots = 0; } else if (baseline > 0) ++silentSlots;
    }
  }
  ASSERT_GE(baseline, 60) << "fixture fact: the file holds 1.3 s of tone, 65 windows of 20 ms";

  core::MediaTransports t(modules::createAvFoundationMediaDecoderFactory());
  core::MediaTransportDesired desired;
  desired.sourceId = "media:fx"; desired.assetId = "fx"; desired.path = p.string(); desired.kind = "stinger";
  desired.onProgram = true;
  auto opened = t.apply({desired}, 0);
  ASSERT_EQ(opened.size(), 1u);
  auto e = opened.front().entry;
  int audible = 0, audibleAfterVideoEnd = 0;
  std::vector<bool> windows;  // every window the owner handed over, in order: audible or silent
  bool sawVideoEnd = false;
  int64_t lastFrameId = -1, lastNewFrameAtMs = -1, endedAtMs = -1;
  int64_t durationMs = -1, lastAudibleAtPositionMs = -1;
  int64_t demandMs = -1;
  for (const auto deadline = steadyMs() + 6000; steadyMs() < deadline;) {
    const auto now = steadyMs();
    if (const auto frame = core::MediaTransports::selectVideo(*e, now * 10000)) {
      if (frame->frameId != lastFrameId) { lastFrameId = frame->frameId; lastNewFrameAtMs = now; }
    }
    // The picture stops changing at the video's end; audio heard 200+ ms
    // after that can only be the part that outlasts the video.
    sawVideoEnd = sawVideoEnd || (lastNewFrameAtMs > 0 && now - lastNewFrameAtMs > 200);
    int64_t position = -1;
    bool ended = false;
    for (const auto& row : t.snapshot()) {
      if (row.sourceId != "media:fx") continue;
      ended = row.state == core::MediaTransportState::Ended;
      position = row.positionMs;
      if (row.durationMs > 0) durationMs = row.durationMs;
    }
    if (demandMs < 0) demandMs = now - 20;
    while (demandMs + 20 <= now) {
      demandMs += 20;
      for (const auto& window : t.popAudio(demandMs)) {
        windows.push_back(::audible(window));
        if (::audible(window)) {
          ++audible;
          lastAudibleAtPositionMs = position;
          if (sawVideoEnd) ++audibleAfterVideoEnd;
        }
      }
    }
    if (ended && endedAtMs < 0) endedAtMs = now;
    if (endedAtMs >= 0 && now - endedAtMs > 300) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const auto first = std::find(windows.begin(), windows.end(), true);
  const auto last = std::find(windows.rbegin(), windows.rend(), true).base();
  const int silentInside = first < last ? static_cast<int>(std::count(first, last, false)) : 0;
  const int heardSpan = first < last ? static_cast<int>(last - first) : 0;
  std::fprintf(stderr, "[avf-long-audio] audible windows: decoder alone %d, owner %d (%d after the picture stopped), "
               "%d silent between the first and last heard; last audible window at position %lld of %lld ms\n",
               baseline, audible, audibleAfterVideoEnd, silentInside,
               static_cast<long long>(lastAudibleAtPositionMs), static_cast<long long>(durationMs));
  ASSERT_GE(endedAtMs, 0) << "the clip never reached Ended";
  ASSERT_EQ(durationMs, 1300) << "fixture fact: the asset lasts as long as its audio";
  // (b) From the first window heard to the end: no gap, and the last window
  // is the decoder's last (within one window for itself and one for the
  // position being sampled by the worker, not at the pop — the bound
  // TheOwnerDeliversANonLoopingClipsAudioToItsEnd uses).
  EXPECT_EQ(silentInside, 0) << "a window between the first and last heard was silent";
  EXPECT_GE(lastAudibleAtPositionMs, durationMs - 40) << "the owner cut the audio that outlasts the video";
  // (a) KNOWN OPEN DEFECT, issue to be filed: the clip's first audio window
  // is not heard on a cold open (popAudio serves no slot before the first
  // window exists). At most ONE window may be lost, and only at the start:
  // with (b) holding, everything the decoder holds but the owner did not hand
  // over is before the first window heard.
  EXPECT_LE(baseline - heardSpan, 1) << "more than the first window was lost at the start";
  EXPECT_GE(audibleAfterVideoEnd, 3) << "fixture: no audio was heard after the video ended";
}

// N3 (plan 2026-11-21 Task 1). An audio bed (.m4a AAC and .wav LPCM, no video
// track) decodes: its picture is a transparent 2x2 frame, nothing warns, its
// duration is the audio track's, and its tone comes out.
TEST(AvfMediaDecoder, AnAudioOnlyFileDecodesItsToneAndHasNoVideoWarning) {
  for (const char* name : {"bed.m4a", "bed.wav"}) {
    const auto p = tmp(name); Cleanup c{p};
    const auto written = corevideo::testing::writeToneOnlyAudio(p.string(), 1000, 440.0);
    ASSERT_EQ(written, "") << name << ": " << written;
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
    ASSERT_NE(pre, nullptr);
    auto r = req(p, true);
    r.assetKind = "audio-bed";
    const auto startMs = steadyMs();
    pre->syncMediaClock(r, startMs);
    const auto frames = pollUntilFrame(*d, r);
    ASSERT_EQ(frames.size(), 1u) << name << ": an audio bed still presents a (transparent) picture";
    ASSERT_TRUE(frames[0].hasPixels());
    EXPECT_EQ(frames[0].pixelWidth, 2);
    for (const auto byte : *frames[0].pixels) ASSERT_EQ(byte, 0) << name;
    float peak = 0.f;
    for (int slot = 5; slot < 30; ++slot) {
      const auto slotMs = startMs + slot * 20;
      for (const auto deadline = slotMs + 2000; steadyMs() < deadline;) {
        if (steadyMs() >= slotMs) {
          const auto windows = d->pollMediaAudioFrames(r, slotMs);
          if (!windows.empty()) {
            for (const auto v : windows.front().pcm) peak = (std::max)(peak, std::abs(v));
            break;
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    EXPECT_GT(peak, 0.3f) << name << ": the tone came out";
    EXPECT_NEAR(static_cast<double>(pre->mediaDurationMs()), 1000.0, 30.0) << name;
    EXPECT_FALSE(pre->mediaHasVideo()) << name;
    const auto warnings = d->warnings();
    EXPECT_TRUE(warnings.empty()) << name << ": " << (warnings.empty() ? "" : warnings.front());
  }
}

// N3 (plan 2026-11-21 Task 2). A clip recorded with a rotation in its track's
// preferredTransform (a phone held upright) decodes upright at its DISPLAY
// size. Fixture: storage 64x36, quadrants TL RED, TR GREEN, BL BLUE, BR WHITE.
// Expected display quadrants are derived from the transform by hand (plan):
//   90  -> 36x64, display TL BLUE, TR RED, BL WHITE, BR GREEN
//   180 -> 64x36, display TL WHITE, TR BLUE, BL GREEN, BR RED
//   0   -> 64x36, unchanged
TEST(AvfMediaDecoder, APortraitPhoneClipDecodesUprightAtItsDisplaySize) {
  using Bgr = std::array<int, 3>;
  const Bgr red{0x20, 0x20, 0xE0}, green{0x20, 0xE0, 0x20}, blue{0xE0, 0x20, 0x20}, white{0xD0, 0xD0, 0xD0};
  struct Case { int degrees, width, height; Bgr tl, tr, bl, br; };
  const Case cases[] = {{90, 36, 64, blue, red, white, green},
                        {180, 64, 36, white, blue, green, red},
                        {0, 64, 36, red, green, blue, white}};
  for (const auto& k : cases) {
    const auto p = tmp("rot" + std::to_string(k.degrees) + ".mp4"); Cleanup c{p};
    const auto written = corevideo::testing::writeQuadrantClip(p.string(), 64, 36, k.degrees);
    ASSERT_EQ(written, "") << written;
    auto d = modules::createAvFoundationMediaDecoderFactory()();
    const auto f = pollUntilFrame(*d, req(p, false));
    ASSERT_EQ(f.size(), 1u) << k.degrees;
    EXPECT_EQ(f[0].pixelWidth, k.width) << k.degrees << " degrees";
    EXPECT_EQ(f[0].pixelHeight, k.height) << k.degrees << " degrees";
    if (f[0].pixelWidth != k.width || f[0].pixelHeight != k.height) continue;
    const auto check = [&](int x, int y, const Bgr& want, const char* where) {
      const auto v = px(f[0], x, y);
      for (int ch = 0; ch < 3; ++ch) {
        EXPECT_NEAR(v[ch], want[ch], 24) << k.degrees << " degrees, display " << where << " channel " << ch;
      }
    };
    check(k.width / 4, k.height / 4, k.tl, "TL");
    check(3 * k.width / 4, k.height / 4, k.tr, "TR");
    check(k.width / 4, 3 * k.height / 4, k.bl, "BL");
    check(3 * k.width / 4, 3 * k.height / 4, k.br, "BR");
    EXPECT_TRUE(d->warnings().empty()) << k.degrees;
  }
}

// ---------------------------------------------------------------------------
// Review round (2026-11-22), items 1 and 4. A rotated track used to go through
// AVAssetReaderVideoCompositionOutput, which (a) forces alpha to 255, so a
// rotated ProRes 4444 lower-third became an opaque rectangle on air, and (b)
// renders at a composition frameDuration taken from minFrameDuration, so one
// close pair of timestamps in a variable-frame-rate phone clip multiplied the
// frames decoded. Rotation now happens per decoded sample on the GPU.
// ---------------------------------------------------------------------------
namespace {
// BGRA at display (x, y) of a frame from either factory: CPU pixels, or the
// zero-copy frame's retained CVPixelBuffer.
std::array<int, 4> pixelAt(const modules::VideoFrame& f, int x, int y) {
  if (f.hasPixels()) return px(f, x, y);
  const auto* image = dynamic_cast<const modules::PixelBufferVideoFrame*>(f.gpuPixels.get());
  if (!image) return {-1, -1, -1, -1};
  CVPixelBufferRef buffer = image->pixelBuffer();
  CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
  const auto* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
  const uint8_t* p = base + static_cast<size_t>(y) * CVPixelBufferGetBytesPerRow(buffer) + static_cast<size_t>(x) * 4u;
  std::array<int, 4> out{p[0], p[1], p[2], p[3]};
  CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
  return out;
}
int frameWidth(const modules::VideoFrame& f) { return f.hasPixels() ? f.pixelWidth : (f.gpuPixels ? f.gpuPixels->width : 0); }
int frameHeight(const modules::VideoFrame& f) { return f.hasPixels() ? f.pixelHeight : (f.gpuPixels ? f.gpuPixels->height : 0); }
}  // namespace

TEST(AvfMediaDecoder, ARotatedAlphaClipStaysUprightAndKeepsItsStraightAlpha) {
  // ProRes 4444, storage 64x36, 90 degrees clockwise, every pixel at straight alpha 0x80.
  // Opaque output reads alpha 255; premultiplied output reads the colour channels halved.
  using Bgr = std::array<int, 3>;
  const Bgr red{0x20, 0x20, 0xE0}, green{0x20, 0xE0, 0x20}, blue{0xE0, 0x20, 0x20}, white{0xD0, 0xD0, 0xD0};
  const auto p = tmp("rot90-alpha.mov"); Cleanup c{p};
  corevideo::testing::QuadrantClip options;
  options.alpha = 0x80;
  const auto written = corevideo::testing::writeQuadrantClip(p.string(), 64, 36, 90, options);
  ASSERT_EQ(written, "") << "the alpha fixture could not be written on this OS: " << written;
  struct Factory { const char* name; std::function<std::unique_ptr<modules::IMediaDecoder>()> make; };
  const Factory factories[] = {{"bgra", modules::createAvFoundationMediaDecoderFactory()},
                               {"zero-copy", modules::createAvFoundationZeroCopyMediaDecoderFactory()}};
  for (const auto& factory : factories) {
    auto d = factory.make();
    const auto f = pollUntilFrame(*d, req(p, false));
    ASSERT_EQ(f.size(), 1u) << factory.name;
    ASSERT_EQ(frameWidth(f[0]), 36) << factory.name;
    ASSERT_EQ(frameHeight(f[0]), 64) << factory.name;
    struct Probe { int x, y; Bgr want; const char* where; };
    const Probe probes[] = {{9, 16, blue, "TL"}, {27, 16, red, "TR"}, {9, 48, white, "BL"}, {27, 48, green, "BR"}};
    for (const auto& probe : probes) {
      const auto v = pixelAt(f[0], probe.x, probe.y);
      std::fprintf(stderr, "[rotated-alpha] %s %s BGRA(%d,%d,%d,%d)\n", factory.name, probe.where, v[0], v[1], v[2], v[3]);
      EXPECT_NEAR(v[3], 0x80, 4) << factory.name << " " << probe.where << ": alpha";
      for (int ch = 0; ch < 3; ++ch) {
        EXPECT_NEAR(v[ch], probe.want[ch], 24) << factory.name << " " << probe.where << " channel " << ch;
      }
    }
    EXPECT_TRUE(d->warnings().empty()) << factory.name;
  }
}

TEST(AvfMediaDecoder, AVariableFrameRateRotatedClipDecodesOneFramePerSourceSample) {
  // 16 samples at a nominal 30 fps, except that sample 2 lands 1 ms after sample 1,
  // the way a phone's timestamps jitter. Every sample must come out once, upright,
  // and nothing in between: a composition timed off minFrameDuration renders a
  // frame per millisecond here (~500 for a half-second clip).
  constexpr int kSamples = 16;
  corevideo::testing::QuadrantClip options;
  options.frames = kSamples;
  options.prores = true;  // intra-only, so the 1 ms pair survives the writer (see AvfMediaFixtures.h)
  for (int i = 0; i < kSamples; ++i) options.ptsMs.push_back(i <= 1 ? i * 33 : (i == 2 ? 34 : (i - 1) * 33 + 1));
  const auto p = tmp("rot90-vfr.mov"); Cleanup c{p};
  const auto written = corevideo::testing::writeQuadrantClip(p.string(), 64, 36, 90, options);
  ASSERT_EQ(written, "") << written;
  auto d = modules::createAvFoundationMediaDecoderFactory()();
  auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(d.get());
  ASSERT_NE(pre, nullptr);
  const auto r = req(p, true);
  pre->syncMediaClock(r, steadyMs());
  std::vector<int64_t> ids;
  int width = 0, height = 0;
  for (auto deadline = steadyMs() + 8000; steadyMs() < deadline && ids.size() < 2000;) {
    auto got = pre->prefetchMediaVideo(r, steadyMs());
    if (got.empty()) {
      if (pre->mediaEnded()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    if (!ids.empty() && got.front().frame.frameId == ids.back()) continue;
    ids.push_back(got.front().frame.frameId);
    width = got.front().frame.pixelWidth; height = got.front().frame.pixelHeight;
  }
  std::fprintf(stderr, "[vfr] %zu frames for %d samples, %dx%d\n", ids.size(), kSamples, width, height);
  EXPECT_TRUE(pre->mediaEnded()) << "the clip never reached its end";
  EXPECT_EQ(static_cast<int>(ids.size()), kSamples) << "decoded frames for " << kSamples << " source samples";
  EXPECT_EQ(width, 36);
  EXPECT_EQ(height, 64);
}

// ---------------------------------------------------------------------------
// N4 (plan 2026-11-21 Task 6). THE ZERO-COPY DECODER hands over the decoder's
// own IOSurface-backed buffer: no CPU BGRA copy, and a buffer it handed over is
// never recycled while a frame still refers to it.
// ---------------------------------------------------------------------------
namespace {
// Centre pixel of a zero-copy frame, read through its retained CVPixelBuffer.
std::array<int, 4> zeroCopyCentre(const modules::VideoFrame& f) {
  const auto* image = dynamic_cast<const modules::PixelBufferVideoFrame*>(f.gpuPixels.get());
  if (!image) return {-1, -1, -1, -1};
  CVPixelBufferRef buffer = image->pixelBuffer();
  CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
  const auto* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
  const size_t stride = CVPixelBufferGetBytesPerRow(buffer);
  const uint8_t* p = base + (CVPixelBufferGetHeight(buffer) / 2) * stride + (CVPixelBufferGetWidth(buffer) / 2) * 4u;
  std::array<int, 4> out{p[0], p[1], p[2], p[3]};
  CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
  return out;
}
// Decodes frames as fast as the reader allows (prefetch: one new sample per call).
std::vector<modules::VideoFrame> rollFrames(modules::IMediaDecoder& d, const modules::MediaDecodeRequest& r, int count) {
  auto* pre = dynamic_cast<modules::IMediaVideoPrefetch*>(&d);
  std::vector<modules::VideoFrame> frames;
  if (!pre) return frames;
  pre->syncMediaClock(r, steadyMs());
  for (const auto deadline = steadyMs() + 8000; steadyMs() < deadline && static_cast<int>(frames.size()) < count;) {
    auto got = pre->prefetchMediaVideo(r, steadyMs());
    if (got.empty()) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
    frames.push_back(std::move(got.front().frame));
  }
  return frames;
}
}  // namespace

TEST(AvfMediaDecoder, ZeroCopyFramesCarryTheDecodersSurfaceAndCopyNothing) {
  // Fixture: 640x360 @30, 30 RED frames.
  const auto p = tmp("zc.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p.string(), 640, 360, 30, {{30, 0x20, 0x20, 0xE0}}), "");
  const auto copiesBefore = modules::avfMediaDecoderCpuFrameCopiesForTest();
  auto d = modules::createAvFoundationZeroCopyMediaDecoderFactory()();
  ASSERT_NE(d, nullptr);
  const auto frames = rollFrames(*d, req(p, true), 30);
  ASSERT_EQ(frames.size(), 30u) << "the zero-copy decoder did not roll the clip";
  for (const auto& f : frames) {
    ASSERT_TRUE(f.hasGpuPixels()) << "frame " << f.frameId;
    ASSERT_FALSE(f.hasPixels()) << "frame " << f.frameId << " carries a CPU copy";
    ASSERT_EQ(f.gpuPixels->backend, modules::GpuVideoFrame::Backend::AppleIOSurfaceBgra);
    EXPECT_EQ(f.width, 640); EXPECT_EQ(f.height, 360);
  }
  const auto centre = zeroCopyCentre(frames.back());
  EXPECT_NEAR(centre[2], 0xE0, 12) << "the surface holds the clip's picture";
  EXPECT_EQ(modules::avfMediaDecoderCpuFrameCopiesForTest(), copiesBefore) << "a frame was copied into CPU BGRA";
  EXPECT_TRUE(d->warnings().empty());
}

// A frame the decoder handed over is never overwritten by later decodes: the
// buffer stays out of the decoder's pool while the frame holds it. Fixture:
// 45 one-frame segments, frame i has B = 0x20 + 4*i (distinct per frame).
TEST(AvfMediaDecoder, AHeldZeroCopyFrameIsNeverOverwrittenByLaterDecodes) {
  std::vector<corevideo::testing::FlatSegment> segments;
  for (int i = 0; i < 45; ++i) segments.push_back({1, static_cast<uint8_t>(0x20 + 4 * i), 0x40, 0x60});
  const auto p = tmp("zc-held.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p.string(), 320, 180, 30, segments), "");
  auto d = modules::createAvFoundationZeroCopyMediaDecoderFactory()();
  auto first = rollFrames(*d, req(p, true), 5);
  ASSERT_EQ(first.size(), 5u);
  // Hold frames 2, 3 and 4 and note what each shows NOW.
  std::vector<modules::VideoFrame> held(first.begin() + 2, first.begin() + 5);
  std::vector<std::array<int, 4>> was;
  for (const auto& f : held) was.push_back(zeroCopyCentre(f));
  first.clear();
  auto later = rollFrames(*d, req(p, true), 40);
  ASSERT_EQ(later.size(), 40u) << "holding three frames starved the decoder";
  const auto last = zeroCopyCentre(later.back());
  later.clear();
  for (size_t i = 0; i < held.size(); ++i) {
    const auto now = zeroCopyCentre(held[i]);
    EXPECT_EQ(now, was[i]) << "held frame " << held[i].frameId << " was overwritten (B " << was[i][0] << " -> " << now[0] << ")";
    EXPECT_NEAR(now[0], 0x20 + 4 * (2 + static_cast<int>(i)), 6) << "held frame " << i << " is not its own picture";
  }
  EXPECT_GT(std::abs(last[0] - was[0][0]), 100) << "fixture: the last frame differs from the held ones";
}

// N4 (plan default P5): with a Metal compositor the default modules decode
// zero-copy (and say so in the capability detail); the decoder they build
// hands over IOSurface frames, not CPU pixels.
TEST(AvfMediaDecoder, TheDefaultModulesDecodeZeroCopyWithAMetalCompositor) {
  auto modulesSet = modules::createDefaultModules();
  ASSERT_TRUE(static_cast<bool>(modulesSet.mediaDecoderFactory));
  const bool metal = modulesSet.compositor && modulesSet.compositor->rendererName() == "metal";
  EXPECT_EQ(modulesSet.capabilityConstruction["media-clip-playback"].detail, metal ? "zero-copy" : "");
  const auto p = tmp("zc-default.mp4"); Cleanup c{p};
  ASSERT_EQ(corevideo::testing::writeFlatColourClip(p.string(), 64, 64, 30, {{10, 0x20, 0x20, 0xE0}}), "");
  auto d = modulesSet.mediaDecoderFactory();
  const auto f = pollUntilFrame(*d, req(p, false));
  ASSERT_EQ(f.size(), 1u);
  EXPECT_EQ(f[0].hasGpuPixels(), metal) << "metal=" << metal;
  EXPECT_EQ(f[0].hasPixels(), !metal) << "metal=" << metal;
}
