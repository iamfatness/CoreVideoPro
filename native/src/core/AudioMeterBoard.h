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
#include <atomic>
#include <memory>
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
  // ---- command thread ---------------------------------------------------------

  // Makes sure `count` full strip meters exist, allocating any missing ones on
  // the CALLER's thread (MediaCore calls this when the mixer's channel list is
  // synced, on the command thread), so the 20 ms audio worker does not allocate
  // ~1.3 MB per new strip. Meters are never freed: a pruned strip's meter goes
  // back to the pool and is reused (reset without reallocating).
  //
  // A strip that leaves keeps its meter for kPruneTicks (5 s) before it returns
  // to the pool, so a strip REPLACED within that time needs a second meter.
  // The target is therefore max(strips, meters in use) + kStripMeterHeadroom:
  // every strip still holding a meter (awaiting prune) is covered, plus room for
  // replacements the worker has not noticed yet when this runs.
  static constexpr size_t kStripMeterHeadroom = 2;

  void reserveStripMeters(size_t strips, int sampleRate) {
    const double rate = sampleRate > 0 ? static_cast<double>(sampleRate) : 48000.0;
    const size_t count = std::max(strips, metersInUse_.load(std::memory_order_relaxed)) + kStripMeterHeadroom;
    while (ownedStripMeters_.load(std::memory_order_relaxed) < count) {
      auto meter = std::make_unique<modules::AudioStripMeter>(rate);
      std::lock_guard lock(poolMutex_);
      pool_.push_back(std::move(meter));
      ownedStripMeters_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  [[nodiscard]] size_t ownedStripMeters() const { return ownedStripMeters_.load(std::memory_order_relaxed); }
  [[nodiscard]] size_t workerAllocations() const { return workerAllocations_.load(std::memory_order_relaxed); }
  [[nodiscard]] size_t metersInUse() const { return metersInUse_.load(std::memory_order_relaxed); }

  // ---- audio worker side (single thread) -----------------------------------

  // Measures one strip's (post-fader) signal for this tick.
  void observeStrip(const std::string& id, const float* interleaved, size_t frames, int channels, int sampleRate) {
    auto& live = touch(strips_, id, sampleRate, true);
    full(live, sampleRate).process(interleaved, frames, channels);
  }

  // A strip that contributed nothing this tick (muted, solo-excluded): its
  // post-fader output is `frames` of digital silence, a measurement. Cheap
  // path: no filtering, the windows just advance.
  void observeStripSilence(const std::string& id, size_t frames, int sampleRate) {
    if (frames == 0) return;
    auto& live = touch(strips_, id, sampleRate, true);
    full(live, sampleRate).processSilence(frames);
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
    live.level.processLevels(interleaved, frames, channels);
    live.level.noteTruePeak(truePeakLinear);
  }

  // Measures one bus for this tick. `loudness` = run the BS.1770 / true-peak
  // meter too (a pooled strip meter); otherwise only peak and RMS, with no
  // loudness rings at all.
  void observeBus(const std::string& id, const float* interleaved, size_t frames, int channels, int sampleRate,
                  bool loudness, std::optional<double> integratedLufs = std::nullopt) {
    auto& live = touch(buses_, id, sampleRate, loudness);
    live.integratedLufs = integratedLufs;
    if (loudness) {
      full(live, sampleRate).process(interleaved, frames, channels);
    } else {
      live.level.processLevels(interleaved, frames, channels);
    }
  }

  // Closes the tick: strips seen before but silent this tick are fed digital
  // silence for `tickFrames` frames (their windows keep sliding in real time);
  // meters unseen for kPruneTicks are dropped (their full meter returns to the
  // pool). Then the tick is merged into the pending frame under the lock.
  void endTick(size_t tickFrames, const AudioMonitorFeedState& monitor) {
    for (auto it = strips_.begin(); it != strips_.end();) {
      auto& meter = it->second;
      if (!meter.seenThisTick) {
        if (++meter.absentTicks > kPruneTicks) {
          release(meter);
          it = strips_.erase(it);
          continue;
        }
        if (meter.full) meter.full->processSilence(tickFrames);  // cheap path: no filtering
        meter.input.processLevelSilence(tickFrames);
      }
      ++it;
    }
    for (auto it = buses_.begin(); it != buses_.end();) {
      if (!it->second.seenThisTick && ++it->second.absentTicks > kPruneTicks) {
        release(it->second);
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
    std::unique_ptr<modules::AudioStripMeter> full;  // strips / loudness buses only, pooled
    modules::AudioLevelMeter level;                  // level-only buses, supplied-loudness buses
    modules::AudioLevelMeter input;                  // strips: pre-fader levels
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
    if (sampleRate > 0) workerSampleRate_ = sampleRate;
    live.loudness = loudness;
    live.supplied = false;
    live.seenThisTick = true;
    live.absentTicks = 0;
    return live;
  }

  // The live meter's full strip meter: from the pool (allocated off this
  // thread by reserveStripMeters); allocated here only when the pool is dry
  // (a headless caller, or more strips than the console declared), counted.
  modules::AudioStripMeter& full(LiveMeter& live, int sampleRate) {
    const double rate = sampleRate > 0 ? static_cast<double>(sampleRate) : 48000.0;
    if (!live.full) {
      {
        std::lock_guard lock(poolMutex_);
        if (!pool_.empty()) {
          live.full = std::move(pool_.back());
          pool_.pop_back();
        }
      }
      metersInUse_.fetch_add(1, std::memory_order_relaxed);
      if (!live.full) {
        live.full = std::make_unique<modules::AudioStripMeter>(rate);
        ownedStripMeters_.fetch_add(1, std::memory_order_relaxed);
        workerAllocations_.fetch_add(1, std::memory_order_relaxed);
      } else {
        live.full->reset(rate);  // same sizes: no reallocation
      }
    } else if (live.full->sampleRateHz() != rate) {
      live.full->reset(rate);
    }
    return *live.full;
  }

  void release(LiveMeter& live) {
    if (!live.full) return;
    metersInUse_.fetch_sub(1, std::memory_order_relaxed);
    std::lock_guard lock(poolMutex_);
    pool_.push_back(std::move(live.full));
  }

  static void mergeInto(std::map<std::string, LiveMeter>& live, std::map<std::string, Accumulated>& pending) {
    for (auto& [id, meter] : live) {
      if (!meter.seenThisTick && !meter.full) continue;  // a level-only bus absent this tick
      auto window = meter.full ? meter.full->takeWindow() : meter.level.takeWindow();
      if (meter.full && meter.supplied) {
        // A bus that moved from measured to supplied loudness keeps both windows honest.
        const auto supplied = meter.level.takeWindow();
        window.peakLinear = std::max(window.peakLinear, supplied.peakLinear);
        window.sumSquares += supplied.sumSquares;
        window.samples += supplied.samples;
        window.truePeakLinear = std::max(window.truePeakLinear, supplied.truePeakLinear);
      }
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
      } else if (meter.loudness && meter.full) {
        slot.lufsM = meter.full->momentaryLufs();
        slot.lufsS = meter.full->shortTermLufs();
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
  // The strip-meter pool: filled by reserveStripMeters (command thread) and by
  // pruned strips (worker); taken by the worker. Never shrinks.
  std::mutex poolMutex_;
  std::vector<std::unique_ptr<modules::AudioStripMeter>> pool_;
  std::atomic<size_t> ownedStripMeters_{0};
  std::atomic<size_t> workerAllocations_{0};
  std::atomic<size_t> metersInUse_{0};  // full meters held by live strips/buses (awaiting prune included)
  // Shared with the pump under mutex_.
  std::mutex mutex_;
  Pending pending_;
  std::map<std::string, Accumulated> pendingStrips_;
  std::map<std::string, Accumulated> pendingBuses_;
  std::uint64_t seq_ = 0;
  int sampleRate_ = 48000;
};

}  // namespace corevideo::core
