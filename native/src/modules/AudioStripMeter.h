#pragma once

// Per-strip loudness meter for the fast meters channel (remote A1, CVP Remote
// protocol v0 section 3). One instance per metered signal, owned by the audio
// worker. A thin window over the engine's existing meters, so every loudness
// number in the product comes from the same code:
//
//   - momentary (400 ms) and short-term (3 s) loudness: Bs1770IntegratedMeter
//     (AudioDsp.h), ITU-R BS.1770-4 / EBU Tech 3341, the program meter's class;
//   - true peak: StreamingTruePeakMeterState (AudioMastering.h), 4x oversampled,
//     the master meter's streaming detector, one state per channel;
//   - sample peak and RMS over the samples fed since the last takeWindow()
//     (the publisher's frame window, ~38 ms).
//
// Channel model: STEREO. A mono source is measured as the two identical
// channels it becomes on a stereo bus at centre pan (BS.1770 sums both, so it
// reads +3 LU against the same signal measured as one channel): the loudness
// it contributes to the program. Wider sources use their first two channels.
//
// Honesty: momentary is unavailable (nullopt) until 400 ms has been fed,
// short-term until 3 s. Digital silence measures the floor (kAudioDbfsFloor).
// processSilence is the cheap path for muted / absent strips: no filtering.

#include "modules/AudioDsp.h"
#include "modules/AudioMastering.h"

#include <algorithm>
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

// Peak / RMS only (a level-only bus, a strip's pre-fader input, the master
// whose loudness the program meter supplies). Allocation-free: no loudness
// rings, so meters that never need LUFS never carry ~1.3 MB of them.
class AudioLevelMeter {
 public:
  void processLevels(const float* interleaved, size_t frames, int channels) {
    if (interleaved == nullptr || frames == 0 || channels <= 0) return;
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
  }
  void processLevelSilence(size_t frames) { window_.samples += static_cast<std::uint64_t>(frames) * 2u; }
  // A true peak measured elsewhere (the program meter's own detector).
  void noteTruePeak(double linear) { window_.truePeakLinear = std::max(window_.truePeakLinear, linear); }
  AudioMeterWindow takeWindow() {
    const AudioMeterWindow taken = window_;
    window_ = AudioMeterWindow{};
    return taken;
  }

 private:
  AudioMeterWindow window_;
};

// Full strip meter: levels + BS.1770 M/S + true peak. Owns ~1.3 MB of loudness
// rings (the 3 s window at sample resolution), so AudioMeterBoard pools these
// and allocates them off the audio thread (reserveStripMeters).
class AudioStripMeter {
 public:
  explicit AudioStripMeter(double sampleRate = 48000.0) : loudness_(sampleRate, /*trackIntegrated=*/false) {
    reset(sampleRate);
  }

  void reset(double sampleRate) {
    loudness_.reset(sampleRate);
    momentaryFrames_ = static_cast<size_t>(std::llround(0.400 * loudness_.sampleRateHz()));
    truePeakL_ = StreamingTruePeakMeterState{};
    truePeakR_ = StreamingTruePeakMeterState{};
    window_ = AudioMeterWindow{};
    framesFed_ = 0;
  }

  [[nodiscard]] double sampleRateHz() const { return loudness_.sampleRateHz(); }

  // Feeds `frames` interleaved frames of `channels` channels (1 = mono,
  // measured as identical L/R; >2 = first two channels). Full measurement.
  void process(const float* interleaved, size_t frames, int channels) {
    if (interleaved == nullptr || frames == 0 || channels <= 0) return;
    const bool mono = channels == 1;
    deinterleave(interleaved, frames, channels);
    const float* left = left_.data();
    const float* right = mono ? left : right_.data();
    accumulateLevels(left, right, frames);
    loudness_.process(left, right, frames);
    const double tpL = streamingTruePeakBlockLinear(truePeakL_, left, frames);
    double tpR = tpL;
    if (mono) {
      truePeakR_ = truePeakL_;  // identical channels: identical detector state
    } else {
      tpR = streamingTruePeakBlockLinear(truePeakR_, right, frames);
    }
    window_.truePeakLinear = std::max(window_.truePeakLinear, std::max(tpL, tpR));
    framesFed_ += frames;
  }

  // Digital silence for `frames` frames, the cheap path (a muted strip's
  // post-fader output, a strip that delivered nothing this tick): no filters,
  // the loudness windows and the true-peak stream just advance.
  void processSilence(size_t frames) {
    if (frames == 0) return;
    loudness_.processSilence(frames);
    const double tpL = streamingTruePeakSilenceLinear(truePeakL_, frames);
    const double tpR = streamingTruePeakSilenceLinear(truePeakR_, frames);
    window_.truePeakLinear = std::max(window_.truePeakLinear, std::max(tpL, tpR));
    window_.samples += static_cast<std::uint64_t>(frames) * 2u;
    framesFed_ += frames;
  }

  [[nodiscard]] std::uint64_t framesFed() const { return framesFed_; }

  // Momentary loudness (400 ms), nullopt until 400 ms has been fed.
  [[nodiscard]] std::optional<double> momentaryLufs() const {
    if (loudness_.windowSamples() < momentaryFrames_) return std::nullopt;
    return loudness_.momentaryLufs();
  }

  // Short-term loudness (3 s), nullopt until 3 s has been fed.
  [[nodiscard]] std::optional<double> shortTermLufs() const {
    if (!loudness_.shortTermReady()) return std::nullopt;
    return loudness_.shortTermLufs();
  }

  // Returns and clears what was measured since the previous call.
  AudioMeterWindow takeWindow() {
    const AudioMeterWindow taken = window_;
    window_ = AudioMeterWindow{};
    return taken;
  }

 private:
  void deinterleave(const float* interleaved, size_t frames, int channels) {
    const size_t stride = static_cast<size_t>(channels);
    left_.resize(frames);
    if (channels > 1) right_.resize(frames);
    for (size_t frame = 0; frame < frames; ++frame) {
      left_[frame] = interleaved[frame * stride];
      if (channels > 1) right_[frame] = interleaved[frame * stride + 1];
    }
  }

  void accumulateLevels(const float* left, const float* right, size_t frames) {
    double peak = window_.peakLinear;
    double sumSquares = 0.0;
    for (size_t frame = 0; frame < frames; ++frame) {
      const double l = static_cast<double>(left[frame]);
      const double r = static_cast<double>(right[frame]);
      peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
      sumSquares += l * l + r * r;
    }
    window_.peakLinear = peak;
    window_.sumSquares += sumSquares;
    window_.samples += static_cast<std::uint64_t>(frames) * 2u;
  }

  Bs1770IntegratedMeter loudness_;
  size_t momentaryFrames_ = 19200;
  StreamingTruePeakMeterState truePeakL_;
  StreamingTruePeakMeterState truePeakR_;
  AudioMeterWindow window_;
  std::vector<float> left_;
  std::vector<float> right_;
  std::uint64_t framesFed_ = 0;
};

}  // namespace corevideo::modules
