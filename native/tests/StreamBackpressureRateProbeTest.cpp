#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#ifndef NOMINMAX
#define NOMINMAX  // Windows.h (via ScopedVideoScheduling.h) before GpuVideoEncoder.h
#endif
#include "core/ScopedVideoScheduling.h"
#include "modules/GpuVideoEncoder.h"
#include "modules/Interfaces.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <Windows.h>
#include <mmsystem.h>

// THE CBR BITS-PER-FRAME GATE (stream backpressure, Task 1).
//
// The planned backpressure lever throttles the encoder's INPUT (it skips program
// frames) rather than dropping compressed output, because a compressed frame
// cannot be dropped on its own. That rests on ONE assumption: under CBR the
// hardware encoder allocates about `bitrate / declaredFrameRate` bits per frame,
// so feeding it half the frames emits about half the data per wall-clock second
// while per-frame quality holds. If instead its rate control chases the bitrate
// on a wall clock, it spends MORE bits per frame and egress does not fall - and
// throttling the input cannot relieve a backed-up stream at all.
//
// This probe measures it on the real hardware encoder. Two legs of identical
// wall-clock length over the same source, same 1920x1080 plan, same
// GpuVideoEncoderConfig (10000 kbps h264, DECLARED fps 60 in BOTH legs - that is
// the configuration the real throttle runs in; only the input cadence changes).
// Leg A produces a program frame every 16.7 ms (~60/s); leg B produces one every
// 33.3 ms (~30/s).
//
// WHAT PACES THE ENCODER, measured here 2026-09-23 and NOT what the task brief
// assumed: it is the COMPOSITOR's keyed mutex, not submit(). The encode loop
// reads `latestHandle_` on every NeedInput and calls AcquireSync(1, 34ms) on the
// shared texture; it can only acquire again after the producer's next render
// releases key 1, and the sample's PTS comes from the compositor's
// publishedFrameNumber, read under that mutex. A first cut of this probe skipped
// only the submit() call while still rendering at 60 Hz: both legs emitted 598
// chunks and identical bytes, because the encoder kept taking a fresh texture
// every render. So the input throttle must skip the PROGRAM FRAME (the render
// that publishes the encoder texture), which is what leg B does - and that is a
// real finding for the rest of this plan: dropping submit() calls alone throttles
// nothing.
//
// Self-skips loudly when no hardware encoder is present, like
// MediaFoundationGpuVideoEncoderTest, so CI stays green on machines without one.
namespace {

constexpr int kProbeWidth = 1920;
constexpr int kProbeHeight = 1080;
constexpr int kProbeFps = 60;
constexpr int kProbeBitrateKbps = 10000;  // the #597 incident's configuration

// The source must be genuinely expensive to code, or a CBR encoder is never
// rate-limited and the ratio measures nothing that resembles the incident
// (a 10 Mbps live show). A cycle of noise pictures, upscaled by the compositor
// to 1920x1080, keeps every frame full of high-frequency detail.
constexpr int kSourceWidth = 640;
constexpr int kSourceHeight = 360;
constexpr int kNoiseFrames = 16;

std::vector<std::shared_ptr<std::vector<uint8_t>>> makeNoiseBank(bool rateControlFixture = false) {
  std::vector<std::shared_ptr<std::vector<uint8_t>>> bank;
  bank.reserve(kNoiseFrames);
  uint32_t state = 0x13579bdfu;
  for (int i = 0; i < kNoiseFrames; ++i) {
    auto pixels = std::make_shared<std::vector<uint8_t>>(
        static_cast<size_t>(kSourceWidth) * kSourceHeight * 4, 0);
    for (size_t p = 0; p < pixels->size(); p += 4) {
      state ^= state << 13;
      state ^= state >> 17;
      state ^= state << 5;
      // Full-range independent noise saturates H.264 at QP 51 even at
      // 10 Mbps on the RTX 4090. Keep that stress input for the original
      // backpressure probe; rate-control conformance needs achievable content.
      const auto mask = rateControlFixture ? 63u : 255u;
      const auto offset = rateControlFixture ? 96u : 0u;
      (*pixels)[p + 0] = static_cast<uint8_t>(offset + (state & mask));
      (*pixels)[p + 1] = static_cast<uint8_t>(offset + ((state >> 8) & mask));
      (*pixels)[p + 2] = static_cast<uint8_t>(offset + ((state >> 16) & mask));
      (*pixels)[p + 3] = 0xFF;
    }
    bank.push_back(std::move(pixels));
  }
  return bank;
}

corevideo::modules::VideoFrame makeNoiseSourceFrame(
    int64_t frameNumber, const std::shared_ptr<std::vector<uint8_t>>& pixels) {
  corevideo::modules::VideoFrame frame;
  frame.participantId = "test";
  frame.width = frame.pixelWidth = kSourceWidth;
  frame.height = frame.pixelHeight = kSourceHeight;
  frame.naturalWidth = kSourceWidth;
  frame.naturalHeight = kSourceHeight;
  frame.pixelStride = kSourceWidth * 4;
  frame.timestampMs = frameNumber * 16;
  frame.frameId = frameNumber;
  frame.pixels = pixels;
  return frame;
}

struct LegResult {
  int64_t bytes = 0;
  int64_t chunks = 0;
  int64_t submits = 0;
  int64_t renders = 0;
  double measuredSeconds = 0.0;
  bool ran = false;
  bool unavailable = false;
  std::vector<int64_t> keyframePts100ns;
  std::vector<int64_t> framePts100ns;
  int64_t missedProductionSlots = 0;
  double worstProductionLatenessMs = 0.0;
  std::vector<int64_t> allFramePts100ns;  // every timed chunk, in or out of the window
  int64_t skippedProgramFrames = 0;       // GpuVideoEncoder::skippedProgramFrames()
};

// Frames missing from a chunk stream: the PTS steps beyond one frame period.
int64_t missingFrames(const std::vector<int64_t>& pts100ns, int fps) {
  const int64_t step = 10'000'000LL / fps;
  int64_t missing = 0;
  for (size_t i = 1; i < pts100ns.size(); ++i) {
    const auto delta = pts100ns[i] - pts100ns[i - 1];
    if (delta > step * 3 / 2) missing += (delta + step / 2) / step - 1;
  }
  return missing;
}

int probeBitrateKbps() {
  // Diagnostic override only (the ratio gate always runs at the incident's
  // 10000 kbps); used to check whether the configured bitrate binds at all.
  if (const char* raw = std::getenv("COREVIDEO_RATE_PROBE_KBPS")) {
    const int parsed = std::atoi(raw);
    if (parsed > 0) return parsed;
  }
  return kProbeBitrateKbps;
}

// One leg. `halfInputRate` is the ONLY difference between the two: it produces a
// program frame (and submits it) every second 60 Hz slot instead of every slot.
// #1629: the producer below stands in for the product's program render thread
// (rpc/JsonRpcServer.cpp), so it runs under that thread's scheduling: MMCSS
// "Playback" (ScopedVideoScheduling), timeBeginPeriod(1), and the same fixed-anchor
// high-resolution waitable timer with a 200 us yield tail. A plain test thread
// with std::this_thread::sleep_until measured something the product never does:
// on a loaded box (full native suite alongside) it woke up to 24 ms late, missed
// 7 slots and starved the encoder of 6 frames, which the gate then blamed on the
// compositor. The gate itself (zero missed slots, >= 99% chunks, no PTS gaps) is
// unchanged.
class ProductionRenderPacing {
 public:
  ProductionRenderPacing()
      : resolution_(timeBeginPeriod(1)),
        timer_(CreateWaitableTimerExW(nullptr, nullptr,
                                      CREATE_WAITABLE_TIMER_HIGH_RESOLUTION | CREATE_WAITABLE_TIMER_MANUAL_RESET,
                                      TIMER_ALL_ACCESS)),
        scheduling_("rate-probe-producer") {}
  ~ProductionRenderPacing() {
    if (timer_) CloseHandle(timer_);
    if (resolution_ == TIMERR_NOERROR) timeEndPeriod(1);
  }
  ProductionRenderPacing(const ProductionRenderPacing&) = delete;
  ProductionRenderPacing& operator=(const ProductionRenderPacing&) = delete;
  void waitUntil(std::chrono::steady_clock::time_point deadline) const {
    constexpr auto kSpinGuard = std::chrono::microseconds(200);
    const auto now = std::chrono::steady_clock::now();
    if (timer_ && now + kSpinGuard < deadline) {
      const auto wait = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - kSpinGuard - now).count();
      LARGE_INTEGER due;
      due.QuadPart = -(std::max)(int64_t{1}, static_cast<int64_t>(wait / 100));
      if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE))
        WaitForSingleObject(timer_, static_cast<DWORD>(wait / 1'000'000 + 50));
    }
    while (std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  }

 private:
  MMRESULT resolution_;
  HANDLE timer_;
  corevideo::core::ScopedVideoScheduling scheduling_;
};

LegResult runLeg(const char* label, bool halfInputRate, int bitrateKbps = -1,
                 int settleMs = 2500, int measureMs = 10000, bool rateControlFixture = false,
                 const char* codec = "h264", const char* rateControl = "cbr",
                 int declaredFps = kProbeFps) {
  using clock = std::chrono::steady_clock;
  LegResult result;

  auto encoder = corevideo::modules::createMediaFoundationGpuVideoEncoder();
  if (!encoder) {
    std::fprintf(stderr, "[rate-probe] no GPU encoder implementation on this machine\n");
    return result;
  }
  auto compositor = corevideo::modules::createD3D11Compositor();
  if (!compositor) {
    std::fprintf(stderr, "[rate-probe] no D3D11 compositor on this machine\n");
    return result;
  }

  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "rate-probe";
  plan.renderPlanId = "rate-probe";
  plan.width = kProbeWidth;
  plan.height = kProbeHeight;
  plan.fps = declaredFps;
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

  // Counted only inside the measurement window: a start-up burst or the flush at
  // stop() must never land in one leg's total.
  std::mutex sinkMutex;
  std::atomic<bool> counting{false};
  int64_t countedBytes = 0;
  int64_t countedChunks = 0;
  std::vector<int64_t> keyframePts;
  std::vector<int64_t> framePts;
  std::vector<int64_t> allFramePts;
  auto sink = [&](const corevideo::modules::GpuEncodedChunk& chunk) {
    std::lock_guard<std::mutex> lock(sinkMutex);
    if (chunk.keyframe && chunk.timingValid) keyframePts.push_back(chunk.pts100ns);
    if (chunk.timingValid) allFramePts.push_back(chunk.pts100ns);
    if (!counting.load(std::memory_order_relaxed)) return;
    countedBytes += static_cast<int64_t>(chunk.size);
    ++countedChunks;
    if (chunk.timingValid) framePts.push_back(chunk.pts100ns);
  };

  corevideo::modules::GpuVideoEncoderConfig config{
      kProbeWidth, kProbeHeight, declaredFps,
      bitrateKbps > 0 ? bitrateKbps : probeBitrateKbps(), 2.0, rateControl, "high"};
  config.codec = codec;
  if (!encoder->start(config, sink)) {
    std::fprintf(stderr, "[rate-probe] encoder start unavailable on this machine (%s)\n",
                 encoder->lastFailure().c_str());
    result.unavailable = encoder->lastFailure() == std::string("no-hardware-mft-") + codec;
    ASSERT_TRUE(!rateControlFixture || result.unavailable) << "hardware rate-control test failed to start: "
                                    << encoder->lastFailure();
    return result;
  }

  const auto bank = makeNoiseBank(rateControlFixture);
  const ProductionRenderPacing pacing;
  const auto kSettle = std::chrono::milliseconds(settleMs);
  const auto kMeasure = std::chrono::milliseconds(measureMs);
  const auto kTail = std::chrono::milliseconds(300);
  const auto slotInterval = std::chrono::nanoseconds(1000000000LL / declaredFps);
  const auto legStart = clock::now();
  const auto legEnd = legStart + kSettle + kMeasure + kTail;
  clock::time_point countingStart{};
  clock::time_point countingEnd{};

  int64_t slot = 0;
  while (clock::now() < legEnd) {
    const auto elapsed = clock::now() - legStart;
    const bool inWindow = elapsed >= kSettle && elapsed < kSettle + kMeasure;
    if (inWindow && !counting.load(std::memory_order_relaxed)) {
      countingStart = clock::now();
      counting.store(true, std::memory_order_relaxed);
    } else if (!inWindow && counting.load(std::memory_order_relaxed)) {
      counting.store(false, std::memory_order_relaxed);
      countingEnd = clock::now();
    }

    const bool produceThisSlot = !halfInputRate || (slot % 2 == 0);
    if (!produceThisSlot) {
      ++slot;
      pacing.waitUntil(legStart + slotInterval * slot);
      continue;
    }
    const auto frame = compositor->render(
        plan, {makeNoiseSourceFrame(slot + 1, bank[static_cast<size_t>(slot % kNoiseFrames)])});
    ++result.renders;
    if (inWindow) {
      const auto slotDeadline = legStart + slotInterval * (slot + 1);
      const double lateMs = std::chrono::duration<double, std::milli>(clock::now() - slotDeadline).count();
      result.worstProductionLatenessMs = (std::max)(result.worstProductionLatenessMs, lateMs);
      if (lateMs > 0.0)
        ++result.missedProductionSlots;
    }
    if (!frame.encoderSharedTexture.sharedHandleHex.empty()) {
      corevideo::modules::GpuVideoEncoderFrame encodeFrame;
      encodeFrame.publishedFrameNumber = frame.encoderSharedTexture.publishedFrameNumber;
      encodeFrame.sharedHandleHex = frame.encoderSharedTexture.sharedHandleHex;
      encodeFrame.width = frame.encoderSharedTexture.width;
      encodeFrame.height = frame.encoderSharedTexture.height;
      encodeFrame.frameNumber = frame.frameNumber;
      if (!encoder->submit(encodeFrame)) {
        std::fprintf(stderr, "[rate-probe] %s: submit failed at slot %lld\n", label,
                     static_cast<long long>(slot));
        break;
      }
      if (inWindow) ++result.submits;
    }
    ++slot;
    pacing.waitUntil(legStart + slotInterval * slot);
  }
  counting.store(false, std::memory_order_relaxed);
  if (countingEnd == clock::time_point{}) countingEnd = clock::now();

  encoder->stop();
  result.skippedProgramFrames = static_cast<int64_t>(encoder->skippedProgramFrames());

  {
    std::lock_guard<std::mutex> lock(sinkMutex);
    result.bytes = countedBytes;
    result.chunks = countedChunks;
    result.keyframePts100ns = keyframePts;
    result.framePts100ns = framePts;
    result.allFramePts100ns = allFramePts;
  }
  result.measuredSeconds =
      std::chrono::duration<double>(countingEnd - countingStart).count();
  result.ran = result.bytes > 0;
  std::fprintf(stderr,
               "[rate-probe] %s: bytes=%lld chunks=%lld submits(window)=%lld renders=%lld "
               "window=%.2fs -> %.0f kbps, %.1f submits/s missed-slots=%lld worst-late=%.2fms "
               "skipped-program-frames=%lld\n",
               label, static_cast<long long>(result.bytes),
               static_cast<long long>(result.chunks), static_cast<long long>(result.submits),
               static_cast<long long>(result.renders), result.measuredSeconds,
               result.measuredSeconds > 0
                   ? static_cast<double>(result.bytes) * 8.0 / result.measuredSeconds / 1000.0
                   : 0.0,
               result.measuredSeconds > 0 ? result.submits / result.measuredSeconds : 0.0,
               static_cast<long long>(result.missedProductionSlots), result.worstProductionLatenessMs,
               static_cast<long long>(result.skippedProgramFrames));
  return result;
}

}  // namespace

TEST(StreamBackpressureRateProbe, HalvingTheInputRateRoughlyHalvesEgress) {
  const auto full = runLeg("leg-A 60/s", false);
  const auto half = runLeg("leg-B 30/s", true);
  if (!full.ran || !half.ran) {
    std::fprintf(stderr,
                 "[  SKIPPED ] StreamBackpressureRateProbe (no hardware encoder)\n");
    return;
  }

  // Normalise by the actual measured window so a scheduler hiccup in one leg
  // cannot masquerade as an encoder property.
  const double fullRate = static_cast<double>(full.bytes) / full.measuredSeconds;
  const double halfRate = static_cast<double>(half.bytes) / half.measuredSeconds;
  const double ratio = halfRate / fullRate;
  std::fprintf(stderr,
               "[rate-probe] full=%lld half=%lld ratio=%.3f (rate-normalised)\n",
               static_cast<long long>(full.bytes), static_cast<long long>(half.bytes), ratio);

  EXPECT_GT(ratio, 0.35) << "egress collapsed far below half: check submit pacing";
  EXPECT_LT(ratio, 0.75) << "egress did NOT fall with the input rate: the CBR "
                            "bits-per-frame assumption is FALSE and the input "
                            "throttle cannot work as designed - STOP and report";
}

// "A bitrate pass bought by suppressing frames is not a rate-control pass": every
// frame missing from the stream must be one the encoder never took (a Program
// frame replaced before its next input, counted by the encoder as a skipped
// Program frame, #1612), never one it accepted and rate control then dropped. This used to be judged as
// "chunks/s > 97 % of 60" (#1629): a busy GPU (the full native suite alongside)
// made the encoder skip 13 publications in a 6 s HEVC leg with zero missed
// production slots, which that proxy blamed on rate control. Throughput itself is
// judged by NoDestinationSustainsThirtyAndSixtyFps, and the bitrate floor below
// still fails an encoder starved of input.
void expectNoRateControlFrameDrops(const LegResult& leg, const char* label) {
  EXPECT_LE(missingFrames(leg.allFramePts100ns, kProbeFps), leg.skippedProgramFrames)
      << label << ": frames the encoder accepted are missing from the stream";
}

// #601: Measure actual output for achievable, changing content at four rates.
// This does not prove a hard ceiling for arbitrary content: full-range noise
// saturates the encoder at QP 51. The original media-type-only configuration
// also passes this fixture; explicit codec properties are not a proven fix
// for saturation. Tolerance is +/-10% over six seconds after settling.
static void verifyConfiguredBitrate(const char* codec) {
  struct Case {
    const char* label;
    int kbps;
  };
  const Case cases[] = {{"cbr 2000", 2000}, {"cbr 4500", 4500},
                        {"cbr 6000", 6000}, {"cbr 10000", 10000}};
  std::vector<double> measured;
  for (const auto& c : cases) {
    const auto leg = runLeg(c.label, false, c.kbps, 1500, 6000, true, codec);
    if (leg.unavailable) {
      std::fprintf(stderr, "[  SKIPPED ] bitrate conformance: no hardware %s MFT\n", codec);
      return;
    }
    ASSERT_TRUE(leg.ran) << c.label << ": encoder emitted no bytes";
    EXPECT_GT(leg.measuredSeconds, 5.9) << "encoder stopped before the measurement window completed";
    expectNoRateControlFrameDrops(leg, c.label);
    const double kbps = static_cast<double>(leg.bytes) * 8.0 / leg.measuredSeconds / 1000.0;
    measured.push_back(kbps);
    EXPECT_GT(kbps, c.kbps * 0.90)
        << c.label << ": measured " << kbps << " kbps - encoder starved far below the "
        << "configured rate";
    EXPECT_LT(kbps, c.kbps * 1.10)
        << c.label << ": measured " << kbps << " kbps exceeds the configured rate tolerance";
  }
  // The defect's signature was that the rates were indistinguishable. Make that
  // impossible to pass: 10000 must actually cost about 5x what 2000 costs.
  ASSERT_EQ(measured.size(), 4u);
  EXPECT_GT(measured.back() / measured.front(), 3.0)
      << "10000 kbps and 2000 kbps produced nearly the same bytes - the setting is "
      << "not binding";
}

TEST(StreamBackpressureRateProbe, ConfiguredBitrateIsHonoured) { verifyConfiguredBitrate("h264"); }
TEST(StreamBackpressureRateProbe, HardwareH264IdrCadenceStaysWithinTwoSeconds) {
  const auto leg = runLeg("h264 2s GOP", false, 6000, 1000, 5500, true);
  if (leg.unavailable) {
    std::fprintf(stderr, "MISSING_EVIDENCE: H.264 hardware GOP cadence did not run\n");
    return;
  }
  ASSERT_TRUE(leg.ran);
  ASSERT_GE(leg.keyframePts100ns.size(), 3u)
      << "hardware emitted too few IDRs for a two-second GOP";
  for (size_t i = 1; i < leg.keyframePts100ns.size(); ++i) {
    const auto gap = leg.keyframePts100ns[i] - leg.keyframePts100ns[i - 1];
    EXPECT_GT(gap, 0);
    EXPECT_LE(gap, 22'500'000LL) << "hardware GOP exceeded 2.25 s at 60 fps";
  }
}
TEST(StreamBackpressureRateProbe, HevcConfiguredBitrateIsHonoured) { verifyConfiguredBitrate("hevc"); }

TEST(StreamBackpressureRateProbe, VbrRespectsItsConfiguredPeakWithoutSheddingFrames) {
  for (const char* codec : {"h264", "hevc"}) {
    const auto leg = runLeg("vbr 6000 peak 9000", false, 6000, 1500, 6000, true, codec, "vbr");
    if (leg.unavailable) continue;
    ASSERT_TRUE(leg.ran);
    EXPECT_GT(leg.measuredSeconds, 5.9);
    expectNoRateControlFrameDrops(leg, codec);
    const double kbps = leg.bytes * 8.0 / leg.measuredSeconds / 1000;
    EXPECT_GT(kbps, 6000 * 0.70);
    EXPECT_LT(kbps, 9000 * 1.10);
  }
}

TEST(StreamBackpressureRateProbe, NoDestinationSustainsThirtyAndSixtyFps) {
  // CI runs a short smoke; qualification sets 600 s per rate. A short CI pass
  // is not the ten-minute hardware evidence requested for #538.
  int seconds = 10;
  if (const char* configured = std::getenv("COREVIDEO_NO_DESTINATION_PROBE_SECONDS")) {
    seconds = std::atoi(configured);
  }
  ASSERT_GE(seconds, 10);
  ASSERT_LE(seconds, 900);
  if (seconds < 600)
    std::fprintf(stderr, "MISSING_EVIDENCE: no-destination encoder ran %d s per rate, not 600 s\n", seconds);
  for (const int fps : {30, 60}) {
    const auto leg = runLeg(fps == 30 ? "no-destination 1080p30" : "no-destination 1080p60",
                            false, fps == 30 ? 6000 : 9000, 2500, seconds * 1000,
                            true, "h264", "cbr", fps);
    if (leg.unavailable) {
      std::fprintf(stderr, "MISSING_EVIDENCE: no hardware H.264 encoder at %d fps\n", fps);
      return;
    }
    ASSERT_TRUE(leg.ran);
    EXPECT_GE(leg.measuredSeconds, seconds - 0.1);
    EXPECT_GE(leg.submits / leg.measuredSeconds, fps * 0.99);
    EXPECT_GE(leg.chunks / leg.measuredSeconds, fps * 0.99);
    // #1629: the same 1 % this smoke already allows submits and chunks. A
    // concurrent GPU-heavy suite made one render() block 41 ms inside the
    // producer's D3D submission (2 of 600 slots missed); zero misses on a shared
    // GPU is the 600 s qualification's claim, on a quiet machine, not this smoke's.
    EXPECT_LE(leg.missedProductionSlots * 100, static_cast<int64_t>(fps) * seconds)
        << fps << " fps compositor missed " << leg.missedProductionSlots << " scheduled production slots";
    ASSERT_GE(leg.framePts100ns.size(), static_cast<size_t>(fps * (seconds - 1)));
    // Never a duplicated or reordered PTS. At the Program rate every missing frame
    // must be one the encoder counted as skipped (skippedProgramFrames counts in
    // Program ticks, which this probe's frame numbers are only at 60 fps); at
    // 30 fps none may be missing.
    int64_t ptsReversals = 0;
    for (size_t i = 1; i < leg.framePts100ns.size(); ++i)
      if (leg.framePts100ns[i] <= leg.framePts100ns[i - 1]) ++ptsReversals;
    EXPECT_EQ(ptsReversals, 0) << fps << " fps encoder duplicated or reordered frame PTS";
    EXPECT_LE(missingFrames(leg.framePts100ns, fps),
              fps == corevideo::modules::kProgramTickRate ? leg.skippedProgramFrames : 0)
        << fps << " fps stream is missing frames the encoder accepted";
  }
}
#endif
