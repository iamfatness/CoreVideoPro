#pragma once

// Per-strip loudness meter for the fast meters channel (remote A1, CVP Remote
// protocol v0 section 3). One instance per metered signal, owned by the audio
// worker. Streaming and allocation-free in steady state:
//
//   - sample peak and RMS: accumulated over the samples fed since the last
//     takeWindow() (the publisher's frame window, ~40 ms at 25 Hz);
//   - momentary (400 ms) and short-term (3 s) loudness, ITU-R BS.1770-4 /
//     EBU Tech 3341: the K-weighting filters run continuously across blocks,
//     and the K-weighted energy is summed into 10 ms sub-blocks, so the 400 ms
//     and 3 s windows slide in 10 ms steps (Tech 3341 asks for >= 10 Hz);
//   - true peak: 4x oversampled (BS.1770-4 Annex 2) with the same 32-tap Hann
//     windowed-sinc polyphase kernel as the master meter and limiter
//     (AudioMastering.h), streaming across blocks so a peak that straddles a
//     block edge keeps its full interpolation context.
//
// Channel model: the meter measures STEREO. A mono source is measured as the
// two identical channels it becomes on a stereo bus at centre pan (BS.1770 sums
// both channels, so a mono source reads +3 LU against the same signal measured
// as a single channel). That is the loudness the source contributes to the
// program, which is what the A1 is staging. Wider sources use their first two
// channels, the same rule mixRoutedBuses applies.
//
// Honesty rules: momentary is unavailable (nullopt) until 400 ms of signal has
// been fed, short-term until 3 s. Digital silence measures the floor
// (kAudioDbfsFloor), it is never reported as "unavailable".

#include "modules/AudioDsp.h"
#include "modules/AudioMastering.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace corevideo::modules {

// What the meter measured since the previous takeWindow(). Linear magnitudes;
// samples == 0 means nothing was fed in the window.
struct AudioMeterWindow {
  double peakLinear = 0.0;      // max |sample| over both channels
  double sumSquares = 0.0;      // sum of squares over both channels
  std::uint64_t samples = 0;    // number of samples in sumSquares (frames * 2)
  double truePeakLinear = 0.0;  // max 4x-oversampled magnitude over both channels
};

class AudioStripMeter {
 public:
  explicit AudioStripMeter(double sampleRate = 48000.0) { reset(sampleRate); }

  void reset(double sampleRate) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    stage1_ = bs1770Stage1(sampleRate_);
    stage2_ = bs1770Stage2(sampleRate_);
    kL1_ = kL2_ = kR1_ = kR2_ = AudioBiquadState{};
    subBlockFrames_ = std::max<size_t>(1, static_cast<size_t>(std::llround(sampleRate_ / 100.0)));
    subEnergy_ = 0.0;
    subFill_ = 0;
    energies_.fill(0.0);
    energyPos_ = 0;
    energyFilled_ = 0;
    momentarySum_ = shortSum_ = 0.0;
    window_ = AudioMeterWindow{};
    historyL_.fill(0.0f);
    historyR_.fill(0.0f);
    framesFed_ = 0;
    const auto& taps = truePeakPolyphaseTaps();
    for (int sub = 0; sub < kTruePeakOversample; ++sub) {
      for (int tap = 0; tap < kTruePeakTaps; ++tap) {
        taps_[static_cast<size_t>(sub)][static_cast<size_t>(tap)] =
            static_cast<float>(taps[static_cast<size_t>(sub)][static_cast<size_t>(tap)]);
      }
    }
  }

  [[nodiscard]] double sampleRateHz() const { return sampleRate_; }

  // Feeds `frames` interleaved frames of `channels` channels (1 = mono,
  // measured as identical L/R; >2 = first two channels).
  void process(const float* interleaved, size_t frames, int channels) {
    if (interleaved == nullptr || frames == 0 || channels <= 0) {
      return;
    }
    const size_t stride = static_cast<size_t>(channels);
    const bool mono = channels == 1;
    scratchL_.resize(kHistory + frames);
    scratchR_.resize(mono ? 0 : kHistory + frames);
    std::copy(historyL_.begin(), historyL_.end(), scratchL_.begin());
    if (!mono) std::copy(historyR_.begin(), historyR_.end(), scratchR_.begin());

    double peak = window_.peakLinear;
    double sumSquares = 0.0;
    for (size_t frame = 0; frame < frames; ++frame) {
      const float left = interleaved[frame * stride];
      const float right = mono ? left : interleaved[frame * stride + 1];
      scratchL_[kHistory + frame] = left;
      if (!mono) scratchR_[kHistory + frame] = right;
      const double l = static_cast<double>(left);
      const double r = static_cast<double>(right);
      peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
      sumSquares += l * l + r * r;
      const double wl = biquadProcessSample(stage2_, kL2_, biquadProcessSample(stage1_, kL1_, l));
      // Mono: the right channel is the left one, so its K-weighted value is too.
      const double wr = mono ? wl : biquadProcessSample(stage2_, kR2_, biquadProcessSample(stage1_, kR1_, r));
      addEnergy(wl * wl + wr * wr);
    }
    if (mono) {
      // Keep the right-channel filter state identical to the left one so a
      // later stereo block on the same strip continues without a step.
      kR1_ = kL1_;
      kR2_ = kL2_;
    }
    window_.peakLinear = peak;
    window_.sumSquares += sumSquares;
    window_.samples += static_cast<std::uint64_t>(frames) * 2u;
    const double tpL = truePeakOver(scratchL_, frames);
    const double tpR = mono ? tpL : truePeakOver(scratchR_, frames);
    window_.truePeakLinear = std::max(window_.truePeakLinear, std::max(tpL, tpR));
    std::copy(scratchL_.end() - static_cast<std::ptrdiff_t>(kHistory), scratchL_.end(), historyL_.begin());
    if (mono) {
      historyR_ = historyL_;
    } else {
      std::copy(scratchR_.end() - static_cast<std::ptrdiff_t>(kHistory), scratchR_.end(), historyR_.begin());
    }
    framesFed_ += frames;
  }

  // Level-only metering (a bus metered for peak and RMS): no K-weighting and no
  // oversampling, so its loudness and true peak stay unmeasured, never stale.
  void processLevels(const float* interleaved, size_t frames, int channels) {
    if (interleaved == nullptr || frames == 0 || channels <= 0) {
      return;
    }
    const size_t stride = static_cast<size_t>(channels);
    const bool mono = channels == 1;
    double peak = window_.peakLinear;
    double sumSquares = 0.0;
    for (size_t frame = 0; frame < frames; ++frame) {
      const double l = static_cast<double>(interleaved[frame * stride]);
      const double r = mono ? l : static_cast<double>(interleaved[frame * stride + 1]);
      peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
      sumSquares += l * l + r * r;
    }
    window_.peakLinear = peak;
    window_.sumSquares += sumSquares;
    window_.samples += static_cast<std::uint64_t>(frames) * 2u;
    framesFed_ += frames;
  }

  // Digital silence for `frames` frames: a source that delivered nothing this
  // tick (Zoom gates ISO streams between talk bursts) is silent, and its
  // windows must keep sliding in real time.
  void processSilence(size_t frames) {
    if (frames == 0) return;
    silence_.assign(frames, 0.0f);
    process(silence_.data(), frames, 1);
  }

  [[nodiscard]] std::uint64_t framesFed() const { return framesFed_; }

  // Momentary loudness (400 ms), nullopt until 400 ms has been fed.
  [[nodiscard]] std::optional<double> momentaryLufs() const {
    if (energyFilled_ < kMomentarySubBlocks) return std::nullopt;
    return lufsOf(momentarySum_, kMomentarySubBlocks);
  }

  // Short-term loudness (3 s), nullopt until 3 s has been fed.
  [[nodiscard]] std::optional<double> shortTermLufs() const {
    if (energyFilled_ < kShortTermSubBlocks) return std::nullopt;
    return lufsOf(shortSum_, kShortTermSubBlocks);
  }

  // Returns and clears what was measured since the previous call.
  AudioMeterWindow takeWindow() {
    const AudioMeterWindow taken = window_;
    window_ = AudioMeterWindow{};
    return taken;
  }

 private:
  static constexpr size_t kMomentarySubBlocks = 40;   // 400 ms of 10 ms sub-blocks
  static constexpr size_t kShortTermSubBlocks = 300;  // 3 s
  static constexpr size_t kHistory = static_cast<size_t>(kTruePeakTaps - 1);

  void addEnergy(double energy) {
    subEnergy_ += energy;
    if (++subFill_ < subBlockFrames_) return;
    const double completed = subEnergy_;
    subEnergy_ = 0.0;
    subFill_ = 0;
    // Slide both windows by one 10 ms sub-block. The momentary window is the
    // newest 40 entries of the same 300-entry ring.
    const size_t momentaryLeaving = (energyPos_ + kShortTermSubBlocks - kMomentarySubBlocks) % kShortTermSubBlocks;
    if (energyFilled_ >= kMomentarySubBlocks) momentarySum_ -= energies_[momentaryLeaving];
    if (energyFilled_ >= kShortTermSubBlocks) shortSum_ -= energies_[energyPos_];
    energies_[energyPos_] = completed;
    momentarySum_ += completed;
    shortSum_ += completed;
    energyPos_ = (energyPos_ + 1) % kShortTermSubBlocks;
    if (energyFilled_ < kShortTermSubBlocks) ++energyFilled_;
    // Re-sum periodically so the running sums never drift from float error.
    if (energyPos_ == 0) resum();
  }

  void resum() {
    momentarySum_ = 0.0;
    shortSum_ = 0.0;
    const size_t filled = std::min(energyFilled_, kShortTermSubBlocks);
    for (size_t index = 0; index < filled; ++index) {
      const size_t slot = (energyPos_ + kShortTermSubBlocks - 1 - index) % kShortTermSubBlocks;
      shortSum_ += energies_[slot];
      if (index < kMomentarySubBlocks) momentarySum_ += energies_[slot];
    }
  }

  [[nodiscard]] double lufsOf(double energySum, size_t subBlocks) const {
    const double meanSquare = energySum / static_cast<double>(subBlocks * subBlockFrames_);
    if (!(meanSquare > 0.0)) return kAudioDbfsFloor;
    return std::max(kAudioDbfsFloor, -0.691 + 10.0 * std::log10(meanSquare));
  }

  // Max 4x-oversampled magnitude over the new samples in `buffer`, which holds
  // kHistory samples of context followed by `frames` new samples. The interval
  // evaluated for new sample j is [j - 16, j - 15]: it trails the input by the
  // sinc half-width (0.33 ms at 48 kHz), as in streamingTruePeakBlockLinear.
  [[nodiscard]] double truePeakOver(const std::vector<float>& buffer, size_t frames) const {
    float maxMagnitude = 0.0f;
    const float* data = buffer.data();
    for (size_t frame = 0; frame < frames; ++frame) {
      const float* window = data + frame;  // taps j-31 .. j
      float magnitude = std::fabs(window[kTruePeakHalfTaps - 1]);  // phase 0 = the sample itself
      for (int sub = 1; sub < kTruePeakOversample; ++sub) {
        const auto& coefficients = taps_[static_cast<size_t>(sub)];
        float accum = 0.0f;
        for (int tap = 0; tap < kTruePeakTaps; ++tap) {
          accum += window[tap] * coefficients[static_cast<size_t>(tap)];
        }
        magnitude = std::max(magnitude, std::fabs(accum));
      }
      maxMagnitude = std::max(maxMagnitude, magnitude);
    }
    return static_cast<double>(maxMagnitude);
  }

  double sampleRate_ = 48000.0;
  AudioBiquadCoefficients stage1_;
  AudioBiquadCoefficients stage2_;
  AudioBiquadState kL1_, kL2_, kR1_, kR2_;
  size_t subBlockFrames_ = 480;
  double subEnergy_ = 0.0;
  size_t subFill_ = 0;
  std::array<double, kShortTermSubBlocks> energies_{};
  size_t energyPos_ = 0;
  size_t energyFilled_ = 0;
  double momentarySum_ = 0.0;
  double shortSum_ = 0.0;
  AudioMeterWindow window_;
  std::array<float, kHistory> historyL_{};
  std::array<float, kHistory> historyR_{};
  std::vector<float> scratchL_;
  std::vector<float> scratchR_;
  std::vector<float> silence_;
  std::array<std::array<float, kTruePeakTaps>, kTruePeakOversample> taps_{};
  std::uint64_t framesFed_ = 0;
};

}  // namespace corevideo::modules
