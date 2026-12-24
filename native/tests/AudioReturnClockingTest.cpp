// Audio return device output (#1538 spec §6.2): ring, adaptive resampler, drift controller and the output thread,
// all against a fake device clock. No test here opens a real audio device.

#include "modules/AudioReturnClocking.h"
#include "modules/AudioReturnDeviceOutput.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using corevideo::modules::AdaptiveResampler;
using corevideo::modules::AudioReturnDriftController;
using corevideo::modules::AudioReturnRing;

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;

std::vector<float> ramp(size_t frames, float start) {
  std::vector<float> out(frames * 2);
  for (size_t i = 0; i < frames; ++i) out[i * 2] = out[i * 2 + 1] = start + static_cast<float>(i);
  return out;
}

// One simulated show: the worker pushes 960 frames every 20 ms of CVP time; a device whose clock runs `ppm` fast
// pulls `period` device frames per period through the resampler under the controller. Returns the fill (ms) and the
// controller after `seconds`; fills `underruns`.
struct ClockRun {
  double minFillMs = 1e9;
  double maxFillMs = 0;
  double driftPpm = 0;
  int64_t underrunFrames = 0;
  std::vector<float> output;
};

ClockRun runClock(double ppm, double seconds, double settleSeconds, double toneHz = 0.0, size_t period = 480,
                  double jitterMs = 0.0) {
  uint32_t lcg = 12345;  // deterministic worker scheduling jitter
  const auto jitter = [&] { lcg = lcg * 1664525u + 1013904223u; return jitterMs * 1e-3 * ((lcg >> 8) / 16777216.0 * 2.0 - 1.0); };
  double writeAt = 0.020 + jitter();
  AudioReturnRing ring(48000);
  const double target = 0.040 * kRate;
  AudioReturnDriftController controller(kRate, target);
  AdaptiveResampler resampler;
  const AdaptiveResampler::Pull pull = [&](float* out, size_t frames) { return ring.read(out, frames); };
  ClockRun run;
  uint64_t producedFrames = 0;
  double cvpTime = 0.0;      // seconds of CVP clock already produced
  double deviceTime = 0.0;   // CVP seconds at which the device takes its next period
  const double devicePeriodSeconds = static_cast<double>(period) / (kRate * (1.0 + ppm * 1e-6));
  std::vector<float> block(period * 2);
  // Prime to target.
  bool primed = false;
  while (deviceTime < seconds) {
    while (writeAt <= deviceTime) {
      std::vector<float> tick(960 * 2);
      for (size_t i = 0; i < 960; ++i) {
        const double t = static_cast<double>(producedFrames + i) / kRate;
        tick[i * 2] = tick[i * 2 + 1] = toneHz > 0 ? static_cast<float>(0.5 * std::sin(2 * kPi * toneHz * t)) : 0.25f;
      }
      cvpTime += 0.020;
      ring.write(tick.data(), 960, static_cast<int64_t>(writeAt * 1e9));
      writeAt = cvpTime + 0.020 + jitter();
      producedFrames += 960;
    }
    if (!primed && ring.fillFrames() >= target) {
      primed = true;
      controller.reset();
    }
    if (primed) {
      const double fill = ring.continuousFillFrames(static_cast<int64_t>(deviceTime * 1e9), kRate) +
                          static_cast<double>(resampler.bufferedFrames());
      const double correction = controller.update(fill, static_cast<double>(period));
      size_t shortFrames = 0;
      resampler.process(block.data(), period, 1.0 + correction * 1e-6, pull, shortFrames);
      if (deviceTime >= settleSeconds) {
        run.underrunFrames += static_cast<int64_t>(shortFrames);
        const double fillMs = 1000.0 * controller.smoothedFillFrames() / kRate;
        run.minFillMs = std::min(run.minFillMs, fillMs);
        run.maxFillMs = std::max(run.maxFillMs, fillMs);
        run.output.insert(run.output.end(), block.begin(), block.end());
      }
    }
    deviceTime += devicePeriodSeconds;
  }
  run.driftPpm = controller.driftPpm();
  std::printf("[return-clock] device %+.0f ppm period %zu: fill %.2f..%.2f ms (target 40), drift %.1f ppm, underrun %lld frames\n",
              ppm, period, run.minFillMs, run.maxFillMs, run.driftPpm, static_cast<long long>(run.underrunFrames));
  return run;
}

}  // namespace

TEST(AudioReturnClocking, RingWriteNeverBlocksAndCountsOverrun) {
  AudioReturnRing ring(100);
  const auto first = ramp(80, 0);
  EXPECT_EQ(ring.write(first.data(), 80), 80u);
  const auto second = ramp(50, 1000);
  EXPECT_EQ(ring.write(second.data(), 50), 20u) << "only what fits is taken";
  EXPECT_EQ(ring.overrunFrames(), 30);
  EXPECT_EQ(ring.fillFrames(), 100u);
  std::vector<float> out(100 * 2);
  EXPECT_EQ(ring.read(out.data(), 100), 100u);
  EXPECT_EQ(out[0], 0.0f) << "the unread audio was never overwritten";
  EXPECT_EQ(out[80 * 2], 1000.0f);
}

TEST(AudioReturnClocking, RingReadShortReturnsWhatItHas) {
  AudioReturnRing ring(64);
  const auto pcm = ramp(10, 5);
  ring.write(pcm.data(), 10);
  std::vector<float> out(32 * 2, -1.0f);
  EXPECT_EQ(ring.read(out.data(), 32), 10u);
  EXPECT_EQ(out[9 * 2], 14.0f);
  EXPECT_EQ(ring.fillFrames(), 0u);
  ring.write(pcm.data(), 10);
  EXPECT_EQ(ring.discard(4), 4u);
  EXPECT_EQ(ring.fillFrames(), 6u);
}

TEST(AudioReturnClocking, ResamplerAtUnityIsTransparent) {
  AudioReturnRing ring(4096);
  const auto pcm = ramp(2000, 0);
  ring.write(pcm.data(), 2000);
  AdaptiveResampler resampler;
  std::vector<float> out(1000 * 2);
  size_t shortFrames = 0;
  resampler.process(out.data(), 1000, 1.0, [&](float* d, size_t n) { return ring.read(d, n); }, shortFrames);
  EXPECT_EQ(shortFrames, 0u);
  // Output frame k is input frame k+1 (one frame of interpolation history), exactly, at ratio 1.
  for (size_t k = 0; k < 1000; ++k) EXPECT_NEAR(out[k * 2], static_cast<float>(k + 1), 1e-4) << k;
}

TEST(AudioReturnClocking, ResamplerReportsTheShortTailAsSilence) {
  AudioReturnRing ring(4096);
  const auto pcm = ramp(100, 1);
  ring.write(pcm.data(), 100);
  AdaptiveResampler resampler;
  std::vector<float> out(200 * 2, 7.0f);
  size_t shortFrames = 0;
  const size_t produced =
      resampler.process(out.data(), 200, 1.0, [&](float* d, size_t n) { return ring.read(d, n); }, shortFrames);
  EXPECT_EQ(produced + shortFrames, 200u);
  EXPECT_GT(shortFrames, 0u);
  EXPECT_EQ(out[199 * 2], 0.0f);
}

// Spec §6.2: CVP is master; the device runs 200 ppm fast. The ring holds its target, the drift reads +200 ppm and
// no frame underruns once settled.
TEST(AudioReturnClocking, ControllerHoldsFillAgainstFastDevice) {
  const auto run = runClock(200.0, 180.0, 60.0);
  EXPECT_EQ(run.underrunFrames, 0);
  EXPECT_GT(run.minFillMs, 38.0);
  EXPECT_LT(run.maxFillMs, 42.0);
  EXPECT_NEAR(run.driftPpm, 200.0, 20.0);
}

TEST(AudioReturnClocking, ControllerHoldsFillAgainstSlowDevice) {
  const auto run = runClock(-300.0, 180.0, 60.0);
  EXPECT_EQ(run.underrunFrames, 0);
  EXPECT_GT(run.minFillMs, 38.0);
  EXPECT_LT(run.maxFillMs, 42.0);
  EXPECT_NEAR(run.driftPpm, -300.0, 30.0);
}

TEST(AudioReturnClocking, ControllerHoldsFillWithAnExclusiveShortPeriod) {
  const auto run = runClock(150.0, 120.0, 60.0, 0.0, 144);  // 3 ms periods
  EXPECT_EQ(run.underrunFrames, 0);
  EXPECT_NEAR(run.driftPpm, 150.0, 20.0);
}

// The worker is not a metronome: its tick lands up to 4 ms early or late. The fill stays put and nothing underruns.
TEST(AudioReturnClocking, ControllerToleratesWorkerJitter) {
  const auto run = runClock(250.0, 180.0, 60.0, 0.0, 480, 4.0);
  EXPECT_EQ(run.underrunFrames, 0);
  EXPECT_GT(run.minFillMs, 37.0);
  EXPECT_LT(run.maxFillMs, 43.0);
  EXPECT_NEAR(run.driftPpm, 250.0, 25.0);
}

// The correction must not audibly damage the signal: a 1 kHz tone resampled at a fixed 200 ppm stays clean (the
// interpolation itself; the controller's ratio moves far slower than the tone).
TEST(AudioReturnClocking, ToneSurvivesResampling) {
  AudioReturnRing ring(3 * 48000);
  std::vector<float> tone(2 * 48000 * 2);
  for (size_t i = 0; i < 2 * 48000; ++i)
    tone[i * 2] = tone[i * 2 + 1] = static_cast<float>(0.5 * std::sin(2 * kPi * 1000.0 * static_cast<double>(i) / kRate));
  ring.write(tone.data(), 2 * 48000);
  AdaptiveResampler resampler;
  const double ratio = 1.0 + 200e-6;
  std::vector<float> out(48000 * 2);
  size_t shortFrames = 0;
  resampler.process(out.data(), 48000, ratio, [&](float* d, size_t n) { return ring.read(d, n); }, shortFrames);
  ASSERT_EQ(shortFrames, 0u);
  // Least-squares fit of the expected tone (1 kHz * ratio per output sample), residual = THD+N.
  const double hz = 1000.0 * ratio;
  double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0;
  for (size_t i = 100; i < 48000; ++i) {
    const double phase = 2 * kPi * hz * static_cast<double>(i) / kRate;
    const double sn = std::sin(phase), cs = std::cos(phase), y = out[i * 2];
    ss += sn * sn; sc += sn * cs; cc += cs * cs; ys += y * sn; yc += y * cs;
  }
  const double det = ss * cc - sc * sc;
  const double a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
  double signal = 0, residual = 0;
  for (size_t i = 100; i < 48000; ++i) {
    const double phase = 2 * kPi * hz * static_cast<double>(i) / kRate;
    const double fit = a * std::sin(phase) + b * std::cos(phase);
    signal += fit * fit;
    residual += (out[i * 2] - fit) * (out[i * 2] - fit);
  }
  const double thdn = 10.0 * std::log10(residual / signal);
  std::printf("[return-clock] 1 kHz resampled at +200 ppm: amplitude %.4f, THD+N %.1f dB\n", std::sqrt(a * a + b * b), thdn);
  EXPECT_NEAR(std::sqrt(a * a + b * b), 0.5, 0.005);
  EXPECT_LT(thdn, -60.0);
}

// ---- The output thread against a fake endpoint -------------------------------------------------------------------

namespace {

struct FakeDeviceState {
  std::mutex mutex;
  bool failOpen = false;
  bool lost = false;
  bool stall = false;
  int opens = 0;
  int64_t written = 0;
};

class FakeEndpoint final : public corevideo::modules::IAudioRenderEndpoint {
 public:
  explicit FakeEndpoint(std::shared_ptr<FakeDeviceState> state) : state_(std::move(state)) {}
  bool open(const std::string&, corevideo::modules::AudioRenderFormat& format, std::string& error) override {
    std::lock_guard lock(state_->mutex);
    ++state_->opens;
    if (state_->failOpen) {
      error = "Device not found.";
      return false;
    }
    format.sampleRate = 48000;
    format.periodFrames = 480;
    format.bufferFrames = 960;
    format.exclusive = true;
    format.deviceName = "Fake interface";
    return true;
  }
  bool waitForPeriod(int) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::lock_guard lock(state_->mutex);
    return !state_->stall;
  }
  bool writableFrames(size_t& frames, std::string& error) override {
    std::lock_guard lock(state_->mutex);
    if (state_->lost) {
      error = "Device removed.";
      return false;
    }
    frames = 480;
    return true;
  }
  size_t queuedFrames() const override { return 480; }
  bool write(const float*, size_t frames, std::string&) override {
    std::lock_guard lock(state_->mutex);
    state_->written += static_cast<int64_t>(frames);
    return true;
  }
  void close() override {}

 private:
  std::shared_ptr<FakeDeviceState> state_;
};

corevideo::modules::AudioRenderEndpointFactory fakeFactory(const std::shared_ptr<FakeDeviceState>& state) {
  return [state] { return std::make_unique<FakeEndpoint>(state); };
}

template <typename Predicate>
bool waitFor(Predicate predicate, int ms = 5000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

}  // namespace

TEST(AudioReturnDeviceOutput, PushIsWaitFreeWhileTheDeviceStalls) {
  auto state = std::make_shared<FakeDeviceState>();
  state->stall = true;
  corevideo::modules::AudioReturnDeviceOutput output(fakeFactory(state));
  output.start("ret-1", "fake", "Fake interface");
  ASSERT_TRUE(waitFor([&] { return output.status().state == "running"; }));
  std::vector<float> tick(960 * 2, 0.1f);
  double worstMs = 0;
  for (int i = 0; i < 100; ++i) {  // 2 s of ticks: the 1 s ring fills and overflows
    const auto t0 = std::chrono::steady_clock::now();
    output.push(tick.data(), 960);
    worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  EXPECT_LT(worstMs, 5.0);
  EXPECT_GT(output.status().overrunFrames, 0) << "a full ring drops and counts, never blocks";
  output.stop();
  EXPECT_EQ(output.status().state, "off");
}

TEST(AudioReturnDeviceOutput, RunningOutputReportsLatencyAndCounters) {
  auto state = std::make_shared<FakeDeviceState>();
  corevideo::modules::AudioReturnDeviceOutput output(fakeFactory(state));
  output.start("ret-2", "fake", "Fake interface");
  std::atomic<bool> feeding{true};
  std::thread worker([&] {
    std::vector<float> tick(960 * 2, 0.1f);
    while (feeding) {
      output.push(tick.data(), 960);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  });
  ASSERT_TRUE(waitFor([&] { return output.status().latencyMs > 20.0; }));
  const auto status = output.status();
  std::printf("[return-out] latency %.1f ms underruns %lld overrun %lld\n", status.latencyMs,
              static_cast<long long>(status.underruns), static_cast<long long>(status.overrunFrames));
  feeding = false;
  worker.join();
  output.stop();
  EXPECT_EQ(status.busId, "ret-2");
  EXPECT_EQ(status.deviceName, "Fake interface");
  EXPECT_TRUE(status.exclusive);
  EXPECT_EQ(status.deviceSampleRate, 48000);
  EXPECT_GT(status.latencyMs, 20.0);
  EXPECT_LT(status.latencyMs, 200.0);
  EXPECT_GT(state->written, 0);
}

TEST(AudioReturnDeviceOutput, DeviceLossTurnsRedAndRetries) {
  auto state = std::make_shared<FakeDeviceState>();
  corevideo::modules::AudioReturnDeviceOutput output(fakeFactory(state));
  output.start("ret-1", "fake", "Fake interface");
  ASSERT_TRUE(waitFor([&] { return output.status().state == "running"; }));
  {
    std::lock_guard lock(state->mutex);
    state->lost = true;
    state->failOpen = true;
  }
  ASSERT_TRUE(waitFor([&] { return output.status().state == "error"; }));
  EXPECT_FALSE(output.status().error.empty());
  std::vector<float> tick(960 * 2, 0.1f);
  output.push(tick.data(), 960);  // the worker keeps ticking: nothing waits
  {
    std::lock_guard lock(state->mutex);
    state->lost = false;
    state->failOpen = false;
  }
  ASSERT_TRUE(waitFor([&] { return output.status().state == "running"; }, 8000)) << "retried and resumed";
  EXPECT_GE(output.status().retries, 1);
  output.stop();
}

// A pulled interface often just stops signalling: no event for a second turns the output red, and it retries.
TEST(AudioReturnDeviceOutput, ADeviceThatStopsSignallingTurnsRed) {
  auto state = std::make_shared<FakeDeviceState>();
  corevideo::modules::AudioReturnDeviceOutput output(fakeFactory(state));
  output.start("ret-1", "fake", "Fake interface");
  ASSERT_TRUE(waitFor([&] { return output.status().state == "running"; }));
  {
    std::lock_guard lock(state->mutex);
    state->stall = true;
  }
  ASSERT_TRUE(waitFor([&] { return output.status().state == "error"; }));
  EXPECT_EQ(output.status().error, "The audio device stopped responding.");
  {
    std::lock_guard lock(state->mutex);
    state->stall = false;
  }
  ASSERT_TRUE(waitFor([&] { return output.status().state == "running"; }, 8000));
  output.stop();
}

// An output started on a device another output is still closing gets it after a short retry, without an error.
TEST(AudioReturnDeviceOutput, AHeldDeviceAtStartIsRetriedQuickly) {
  auto state = std::make_shared<FakeDeviceState>();
  state->failOpen = true;
  corevideo::modules::AudioReturnDeviceOutput output(fakeFactory(state));
  output.start("ret-1", "fake", "Fake interface");
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  EXPECT_EQ(output.status().state, "starting");
  {
    std::lock_guard lock(state->mutex);
    state->failOpen = false;
  }
  ASSERT_TRUE(waitFor([&] { return output.status().state == "running"; }, 1000));
  output.stop();
}

TEST(AudioReturnDeviceOutput, AnOutputThatNeverStartedOpensNothing) {
  auto state = std::make_shared<FakeDeviceState>();
  {
    corevideo::modules::AudioReturnDeviceOutput output(fakeFactory(state));
    std::vector<float> tick(960 * 2, 0.1f);
    output.push(tick.data(), 960);
    EXPECT_EQ(output.status().state, "off");
  }
  EXPECT_EQ(state->opens, 0);
}

TEST(AudioReturnDeviceOutput, TargetFillCoversATickAndAPeriod) {
  EXPECT_EQ(corevideo::modules::AudioReturnDeviceOutput::targetFillFrames(144, 48000), 1584u);  // 20 + 3 + 10 ms
  EXPECT_EQ(corevideo::modules::AudioReturnDeviceOutput::targetFillFrames(0, 48000), 1440u);    // floor 30 ms
  EXPECT_EQ(corevideo::modules::AudioReturnDeviceOutput::targetFillFrames(441, 44100), 1920u);  // 10 ms at 44.1k
}
