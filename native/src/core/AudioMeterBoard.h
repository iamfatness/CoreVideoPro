#pragma once

// Fast meters channel (remote A1; CVP Remote protocol v0 section 3).
//
// The audio worker measures every metered strip and bus once per tick
// (AudioStripMeter: peak, RMS, momentary/short-term BS.1770 loudness, 4x true
// peak) and folds the tick into a pending frame. The RPC meter pump takes that
// frame at a fixed cadence (kAudioMeterFrameInterval, ~26 Hz) and writes one
// `audio-meters` event. The two sides share only `mutex_`, held for a merge or
// a swap (no DSP, no I/O): the pump never touches coreMutex or
// audioOutputMutex_, so meters never wait for a snapshot, a command or the
// audio DSP, and the worker never waits for stdout.
//
// Every value is measured over the audio since the previous frame (peak, RMS,
// true peak) or is the meter's current sliding window (LUFS). A value the meter
// cannot honestly produce is nullopt and is written as JSON null: short-term
// before 3 s of signal, LUFS on a bus that is metered for level only, a bus or
// strip with no audio in the window.

#include "core/AudioMeterFrame.h"
#include "modules/AudioStripMeter.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace corevideo::core {

class AudioMeterBoard {
 public:
  // ---- audio worker side (single thread) -----------------------------------

  // Measures one strip's (post-fader) signal for this tick.
  void observeStrip(const std::string& id, const float* interleaved, size_t frames, int channels, int sampleRate) {
    observe(strips_, id, interleaved, frames, channels, sampleRate, true);
  }

  // A strip that contributed nothing this tick (muted, solo-excluded): its
  // post-fader output is `frames` of digital silence, a measurement. Cheap
  // path: no filtering, the windows just advance.
  void observeStripSilence(const std::string& id, size_t frames, int sampleRate) {
    if (frames == 0) return;
    auto& live = touch(strips_, id, sampleRate, true);
    live.meter.processSilence(frames);
  }

  // The strip's PRE-fader input for this tick, metered for peak and RMS only
  // (the separately named input* fields). Call after observeStrip/Silence.
  void observeStripInput(const std::string& id, const float* interleaved, size_t frames, int channels) {
    const auto found = strips_.find(id);
    if (found == strips_.end()) return;
    found->second.input.processLevels(interleaved, frames, channels);
  }

  // A bus whose loudness and true peak were already measured by the engine's
  // own meter (the master: the program BS.1770 meter and its streaming true
  // peak), so it is not measured twice. Peak and RMS are measured here.
  void observeBusMeasured(const std::string& id, const float* interleaved, size_t frames, int channels, int sampleRate,
                          std::optional<double> lufsM, std::optional<double> lufsS, std::optional<double> lufsI,
                          double truePeakLinear) {
    auto& live = touch(buses_, id, sampleRate, true);
    live.supplied = true;
    live.suppliedM = lufsM;
    live.suppliedS = lufsS;
    live.integratedLufs = lufsI;
    live.meter.processLevels(interleaved, frames, channels);
    live.meter.noteTruePeak(truePeakLinear);
  }

  // Measures one bus for this tick. `loudness` = run the BS.1770 / true-peak
  // meter too; otherwise only peak and RMS are measured.
  void observeBus(const std::string& id, const float* interleaved, size_t frames, int channels, int sampleRate,
                  bool loudness, std::optional<double> integratedLufs = std::nullopt) {
    auto& meter = observe(buses_, id, interleaved, frames, channels, sampleRate, loudness);
    meter.integratedLufs = integratedLufs;
  }

  // A bus that is genuinely silent this tick (an all-muted routed console's
  // master carries no PCM at all): its level is `frames` of digital silence;
  // its loudness is whatever the engine's meter says (nullopt = unavailable).
  void observeBusSilence(const std::string& id, size_t frames, int sampleRate,
                         std::optional<double> lufsM = std::nullopt, std::optional<double> lufsS = std::nullopt,
                         std::optional<double> lufsI = std::nullopt) {
    if (frames == 0) return;
    auto& live = touch(buses_, id, sampleRate, true);
    live.supplied = true;
    live.suppliedM = lufsM;
    live.suppliedS = lufsS;
    live.integratedLufs = lufsI;
    live.meter.processLevelSilence(frames);
  }

  // Closes the tick: strips seen before but silent this tick are fed digital
  // silence for `tickFrames` frames (their windows keep sliding in real time);
  // meters unseen for kPruneTicks are dropped. Then the tick is merged into the
  // pending frame under the lock.
  void endTick(size_t tickFrames, const AudioMonitorFeedState& monitor) {
    for (auto it = strips_.begin(); it != strips_.end();) {
      auto& meter = it->second;
      if (!meter.seenThisTick) {
        if (++meter.absentTicks > kPruneTicks) {
          it = strips_.erase(it);
          continue;
        }
        meter.meter.processSilence(tickFrames);   // cheap path: no filtering
        meter.input.processLevelSilence(tickFrames);
      }
      ++it;
    }
    for (auto it = buses_.begin(); it != buses_.end();) {
      if (!it->second.seenThisTick && ++it->second.absentTicks > kPruneTicks) {
        it = buses_.erase(it);
        continue;
      }
      ++it;
    }

    std::lock_guard lock(mutex_);
    sampleRate_ = workerSampleRate_;
    ++pending_.ticks;
    pending_.windowFrames += tickFrames;
    pending_.monitor = monitor;
    mergeInto(strips_, pendingStrips_);
    mergeInto(buses_, pendingBuses_);
    for (auto& [id, meter] : strips_) meter.seenThisTick = false;
    for (auto& [id, meter] : buses_) meter.seenThisTick = false;
  }

  // ---- meter pump side ------------------------------------------------------

  // The frame accumulated since the previous take, or nullopt when the worker
  // has not ticked since (a stalled worker yields no frames: never a repeat).
  std::optional<AudioMeterFrame> take() {
    std::lock_guard lock(mutex_);
    if (pending_.ticks == 0) return std::nullopt;
    AudioMeterFrame frame;
    frame.seq = ++seq_;
    frame.ticks = pending_.ticks;
    frame.windowFrames = pending_.windowFrames;
    frame.sampleRate = sampleRate_;
    frame.monitor = pending_.monitor;
    frame.strips = readings(pendingStrips_);
    frame.buses = readings(pendingBuses_);
    pending_ = Pending{};
    pendingStrips_.clear();
    pendingBuses_.clear();
    return frame;
  }

  // Worker-side state size (tests / diagnostics).
  [[nodiscard]] size_t stripCount() const { return strips_.size(); }

 private:
  static constexpr int kPruneTicks = 250;  // 5 s at 50 Hz

  struct LiveMeter {
    modules::AudioStripMeter meter;
    modules::AudioStripMeter input;  // strips: pre-fader levels only (processLevels)
    bool loudness = true;
    bool supplied = false;  // loudness measured by the engine's own meter (master)
    std::optional<double> suppliedM;
    std::optional<double> suppliedS;
    bool seenThisTick = false;
    int absentTicks = 0;
    std::optional<double> integratedLufs;
  };
  struct Accumulated {
    modules::AudioMeterWindow window;
    modules::AudioMeterWindow input;
    std::optional<double> lufsM;
    std::optional<double> lufsS;
    std::optional<double> lufsI;
    bool loudness = false;
  };
  struct Pending {
    std::uint64_t ticks = 0;
    std::uint64_t windowFrames = 0;
    AudioMonitorFeedState monitor;
  };

  LiveMeter& touch(std::map<std::string, LiveMeter>& meters, const std::string& id, int sampleRate, bool loudness) {
    auto& live = meters[id];
    if (sampleRate > 0 && live.meter.sampleRateHz() != static_cast<double>(sampleRate)) {
      live.meter.reset(static_cast<double>(sampleRate));
    }
    if (sampleRate > 0) workerSampleRate_ = sampleRate;
    live.loudness = loudness;
    live.supplied = false;
    live.seenThisTick = true;
    live.absentTicks = 0;
    return live;
  }

  LiveMeter& observe(std::map<std::string, LiveMeter>& meters, const std::string& id, const float* interleaved,
                     size_t frames, int channels, int sampleRate, bool loudness) {
    auto& live = touch(meters, id, sampleRate, loudness);
    if (loudness) {
      live.meter.process(interleaved, frames, channels);
    } else {
      live.meter.processLevels(interleaved, frames, channels);  // peak + RMS only: no K-weighting, no 4x
    }
    return live;
  }

  static void mergeInto(std::map<std::string, LiveMeter>& live, std::map<std::string, Accumulated>& pending) {
    for (auto& [id, meter] : live) {
      if (!meter.seenThisTick && !meter.loudness) continue;  // a level-only bus absent this tick
      auto window = meter.meter.takeWindow();
      const auto input = meter.input.takeWindow();
      if (window.samples == 0) continue;
      auto& slot = pending[id];
      slot.input.peakLinear = std::max(slot.input.peakLinear, input.peakLinear);
      slot.input.sumSquares += input.sumSquares;
      slot.input.samples += input.samples;
      slot.window.peakLinear = std::max(slot.window.peakLinear, window.peakLinear);
      slot.window.sumSquares += window.sumSquares;
      slot.window.samples += window.samples;
      slot.window.truePeakLinear = std::max(slot.window.truePeakLinear, window.truePeakLinear);
      slot.loudness = meter.loudness;
      if (meter.supplied) {
        slot.lufsM = meter.suppliedM;
        slot.lufsS = meter.suppliedS;
      } else if (meter.loudness) {
        slot.lufsM = meter.meter.momentaryLufs();
        slot.lufsS = meter.meter.shortTermLufs();
      }
      slot.lufsI = meter.integratedLufs;
    }
  }

  static std::vector<AudioMeterReading> readings(const std::map<std::string, Accumulated>& pending) {
    std::vector<AudioMeterReading> out;
    out.reserve(pending.size());
    for (const auto& [id, value] : pending) {
      AudioMeterReading reading;
      reading.id = id;
      reading.peakDbfs = modules::linearToDbfs(value.window.peakLinear);
      reading.rmsDbfs = modules::linearToDbfs(
          std::sqrt(value.window.sumSquares / static_cast<double>(value.window.samples)));
      if (value.loudness) {
        reading.lufsM = value.lufsM;
        reading.lufsS = value.lufsS;
        reading.truePeakDbfs = modules::linearToDbfs(value.window.truePeakLinear);
      }
      reading.lufsI = value.lufsI;
      if (value.input.samples > 0) {
        reading.inputPeakDbfs = modules::linearToDbfs(value.input.peakLinear);
        reading.inputRmsDbfs = modules::linearToDbfs(
            std::sqrt(value.input.sumSquares / static_cast<double>(value.input.samples)));
      }
      out.push_back(std::move(reading));
    }
    return out;
  }

  // Worker-owned.
  std::map<std::string, LiveMeter> strips_;
  std::map<std::string, LiveMeter> buses_;
  int workerSampleRate_ = 48000;
  // Shared with the pump under mutex_.
  std::mutex mutex_;
  Pending pending_;
  std::map<std::string, Accumulated> pendingStrips_;
  std::map<std::string, Accumulated> pendingBuses_;
  std::uint64_t seq_ = 0;
  int sampleRate_ = 48000;
};

}  // namespace corevideo::core
