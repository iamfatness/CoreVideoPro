#pragma once

// Audio return device output clocking (#1538 spec §6.2, docs/reference/audio-returns.md "Device output").
//
// CVP's audio clock is the master. The audio worker writes each tick's return PCM into an AudioReturnRing (wait-free,
// never blocks: a full ring drops the incoming frames and counts them). The device thread reads the ring through an
// AdaptiveResampler whose ratio an AudioReturnDriftController steers so the ring holds its target fill against the
// device clock. The controller's steady-state correction is the measured drift. Pure and clock-free: the tests drive
// it with a fake device clock.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace corevideo::modules {

// Single-producer single-consumer ring of interleaved stereo float frames.
class AudioReturnRing {
 public:
  explicit AudioReturnRing(size_t capacityFrames) : capacity_(std::max<size_t>(capacityFrames, 1)), data_(capacity_ * 2) {}

  [[nodiscard]] size_t capacityFrames() const { return capacity_; }

  // Producer. Writes what fits; the rest is dropped and counted (never blocks, never overwrites unread audio).
  // `nowNs` (steady clock) stamps the write so the consumer can measure a smooth fill (continuousFillFrames).
  size_t write(const float* stereo, size_t frames, int64_t nowNs = 0) {
    const size_t head = head_.load(std::memory_order_relaxed);
    const size_t tail = tail_.load(std::memory_order_acquire);
    const size_t free = capacity_ - (head - tail);
    const size_t accepted = std::min(frames, free);
    for (size_t index = 0; index < accepted; ++index) {
      const size_t slot = (head + index) % capacity_;
      data_[slot * 2] = stereo[index * 2];
      data_[slot * 2 + 1] = stereo[index * 2 + 1];
    }
    head_.store(head + accepted, std::memory_order_release);
    lastWriteNs_.store(nowNs, std::memory_order_release);
    if (accepted < frames) overrunFrames_.fetch_add(static_cast<int64_t>(frames - accepted), std::memory_order_relaxed);
    return accepted;
  }

  // Consumer. Reads up to `frames`; returns how many were read.
  size_t read(float* stereo, size_t frames) {
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t available = std::min(frames, head - tail);
    for (size_t index = 0; index < available; ++index) {
      const size_t slot = (tail + index) % capacity_;
      stereo[index * 2] = data_[slot * 2];
      stereo[index * 2 + 1] = data_[slot * 2 + 1];
    }
    tail_.store(tail + available, std::memory_order_release);
    return available;
  }

  // Consumer. Drops up to `frames` unread frames (latency bound after a device stall); returns how many.
  size_t discard(size_t frames) {
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t dropped = std::min(frames, head - tail);
    tail_.store(tail + dropped, std::memory_order_release);
    return dropped;
  }

  [[nodiscard]] size_t fillFrames() const {
    return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
  }
  [[nodiscard]] int64_t overrunFrames() const { return overrunFrames_.load(std::memory_order_relaxed); }

  // The fill as if the producer wrote continuously: the worker writes a 20 ms block per tick, so the raw fill is a
  // sawtooth whose phase against the device period beats slowly (minutes at a few hundred ppm) and no filter can
  // remove it. Adding the audio the producer has made since its last write (sampleRate x elapsed, at most 40 ms)
  // straightens it.
  [[nodiscard]] double continuousFillFrames(int64_t nowNs, double sampleRate) const {
    const int64_t last = lastWriteNs_.load(std::memory_order_acquire);
    const double fill = static_cast<double>(fillFrames());
    if (last <= 0 || nowNs <= last) return fill;
    const double elapsed = std::min(0.040, static_cast<double>(nowNs - last) * 1e-9);
    return fill + elapsed * sampleRate;
  }

 private:
  const size_t capacity_;
  std::vector<float> data_;
  std::atomic<size_t> head_{0};
  std::atomic<size_t> tail_{0};
  std::atomic<int64_t> overrunFrames_{0};
  std::atomic<int64_t> lastWriteNs_{0};
};

// Cubic Hermite (Catmull-Rom) resampler over a pull source. `ratio` = input frames consumed per output frame.
class AdaptiveResampler {
 public:
  using Pull = std::function<size_t(float* stereo, size_t frames)>;

  // Produces exactly `outFrames` frames. When the source runs dry the rest of the block is silence and
  // `shortFrames` says how many output frames had no input (an underrun). Returns the frames produced from input.
  size_t process(float* out, size_t outFrames, double ratio, const Pull& pull, size_t& shortFrames) {
    shortFrames = 0;
    for (size_t index = 0; index < outFrames; ++index) {
      // Need history_[0..3] = x[-1], x[0], x[1], x[2] around position_ in [0, 1).
      while (position_ >= 1.0) {
        if (!advance(pull)) {
          shortFrames = outFrames - index;
          std::fill(out + index * 2, out + outFrames * 2, 0.0f);
          return index;
        }
        position_ -= 1.0;
      }
      if (!primed_) {
        // First use: fill the four-sample history.
        for (int fill = 0; fill < 4; ++fill) {
          if (!advance(pull)) {
            shortFrames = outFrames - index;
            std::fill(out + index * 2, out + outFrames * 2, 0.0f);
            return index;
          }
        }
        primed_ = true;
      }
      const double t = position_;
      for (int channel = 0; channel < 2; ++channel) {
        const double xm1 = history_[0][channel], x0 = history_[1][channel], x1 = history_[2][channel],
                     x2 = history_[3][channel];
        const double c1 = 0.5 * (x1 - xm1);
        const double c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2;
        const double c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1);
        out[index * 2 + static_cast<size_t>(channel)] = static_cast<float>(((c3 * t + c2) * t + c1) * t + x0);
      }
      position_ += ratio;
    }
    return outFrames;
  }

  // After an underrun: start again from fresh input (no stale history across the gap).
  void reset() {
    primed_ = false;
    position_ = 0.0;
    pending_.clear();
    pendingRead_ = 0;
  }

  // Input frames held inside the resampler (history + read-ahead), part of the fill the controller steers.
  [[nodiscard]] size_t bufferedFrames() const { return pending_.size() / 2 - pendingRead_ + (primed_ ? 2 : 0); }

 private:
  bool advance(const Pull& pull) {
    if (pendingRead_ * 2 >= pending_.size()) {
      pending_.resize(kChunk * 2);
      const size_t got = pull(pending_.data(), kChunk);
      pending_.resize(got * 2);
      pendingRead_ = 0;
      if (got == 0) return false;
    }
    for (int slot = 0; slot < 3; ++slot) history_[slot] = history_[slot + 1];
    history_[3] = {pending_[pendingRead_ * 2], pending_[pendingRead_ * 2 + 1]};
    ++pendingRead_;
    return true;
  }

  static constexpr size_t kChunk = 64;
  std::array<std::array<double, 2>, 4> history_{};
  double position_ = 0.0;
  bool primed_ = false;
  std::vector<float> pending_;
  size_t pendingRead_ = 0;
};

// PI controller holding the ring at its target fill. Inputs once per device period: the fill (frames in the ring plus
// inside the resampler) and the period's length in frames. Output: the correction (ppm) the resampler applies on top
// of the nominal rate ratio. The integral term is the device clock's drift against CVP's clock.
class AudioReturnDriftController {
 public:
  static constexpr double kMaxCorrectionPpm = 1000.0;

  AudioReturnDriftController(double sampleRate, double targetFrames)
      : sampleRate_(sampleRate > 0 ? sampleRate : 48000.0), targetFrames_(targetFrames) {}

  void reset() {
    smoothedFill_ = -1.0;
    integral_ = 0.0;
    correctionPpm_ = 0.0;
    driftPpm_ = 0.0;
    driftPrimed_ = false;
  }

  // Returns the correction in ppm (positive = consume input faster).
  double update(double fillFrames, double periodFrames) {
    const double dt = std::max(1.0, periodFrames) / sampleRate_;
    // The worker writes 20 ms blocks, so the raw fill is a sawtooth: smooth it over ~0.5 s.
    const double alpha = 1.0 - std::exp(-dt / 0.5);
    smoothedFill_ = smoothedFill_ < 0.0 ? fillFrames : smoothedFill_ + alpha * (fillFrames - smoothedFill_);
    const double errorSeconds = (smoothedFill_ - targetFrames_) / sampleRate_;
    const double maxIntegral = kMaxCorrectionPpm * 1e-6 / kKi;
    integral_ = std::clamp(integral_ + errorSeconds * dt, -maxIntegral, maxIntegral);
    const double correction = kKp * errorSeconds + kKi * integral_;
    correctionPpm_ = std::clamp(correction * 1e6, -kMaxCorrectionPpm, kMaxCorrectionPpm);
    // The drift reading: the integral term averaged over ~10 s (worker jitter moves it tick to tick).
    const double drift = -kKi * integral_ * 1e6;
    const double driftAlpha = 1.0 - std::exp(-dt / 10.0);
    driftPpm_ = driftPrimed_ ? driftPpm_ + driftAlpha * (drift - driftPpm_) : drift;
    driftPrimed_ = true;
    return correctionPpm_;
  }

  [[nodiscard]] double correctionPpm() const { return correctionPpm_; }
  // The device clock against CVP's: +N ppm = the device runs N ppm fast (it needs the input stretched).
  [[nodiscard]] double driftPpm() const { return driftPpm_; }
  [[nodiscard]] double smoothedFillFrames() const { return std::max(0.0, smoothedFill_); }
  [[nodiscard]] double targetFrames() const { return targetFrames_; }

 private:
  // Critically damped (Kp^2 = 4 Ki): a 1 ms fill error asks for 300 ppm; a step of drift settles in ~30 s. The
  // smoothed fill ripple moves the rate by well under a cent.
  static constexpr double kKp = 0.3;
  static constexpr double kKi = 0.0225;
  double sampleRate_;
  double targetFrames_;
  double smoothedFill_ = -1.0;
  double integral_ = 0.0;
  double correctionPpm_ = 0.0;
  double driftPpm_ = 0.0;
  bool driftPrimed_ = false;
};

}  // namespace corevideo::modules
