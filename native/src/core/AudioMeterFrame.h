#pragma once

// The fast meters channel's frame (remote A1; CVP Remote protocol v0 section 3).
// Plain data only, so MediaCore.h can name it without the meter DSP headers;
// the producer is AudioMeterBoard.h, the wire format rpc::audioMeterFrameJson.
// docs/reference/audio-pfl-and-meters.md.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace corevideo::core {

// 38 ms = 26.3 Hz: the contract is "at least 25 Hz", and an absolute-deadline
// pump at exactly 40 ms measures a hair under 25 Hz whenever its last wake is late.
inline constexpr auto kAudioMeterFrameInterval = std::chrono::milliseconds(38);

// The meter pump's schedule (rpc/JsonRpcServer.cpp): absolute deadlines one
// interval apart, so a late wake is made up by a shorter next sleep and the
// long-run rate is exactly 1 / kAudioMeterFrameInterval. A wake more than
// kAudioMeterStallResume late (a stalled process) resumes from now instead of
// bursting the frames it missed. Pure, so the cadence is unit-tested on a
// simulated clock (AudioMeterChannel.*); the wall-clock check is realtime-tagged.
inline constexpr auto kAudioMeterStallResume = std::chrono::milliseconds(200);

template <typename TimePoint>
[[nodiscard]] TimePoint nextAudioMeterDeadline(TimePoint previousDeadline, TimePoint now) {
  const TimePoint next = previousDeadline + kAudioMeterFrameInterval;
  return now - next > kAudioMeterStallResume ? now : next;
}

// The remote monitor bus (owner ruling 2026-12-19): what remote A1 clients
// hear, driven only by remote audio.monitor.source.set. A read-only tap like
// every bus: MediaCore::audioBusTapPcm(kRemoteMonitorBusId), interleaved
// stereo float at the bus rate. No send can target it.
inline constexpr std::string_view kRemoteMonitorBusId = "rmon";
// The WHIP monitor-audio track (#1476) reads this bus by its own constant,
// modules::kRemoteMonitorBusId (RemoteAudioTap.h); AudioPflMeterTest pins the two equal.

struct AudioMeterReading {
  std::string id;
  std::optional<double> peakDbfs;
  std::optional<double> rmsDbfs;
  std::optional<double> lufsM;
  std::optional<double> lufsS;
  std::optional<double> lufsI;  // buses only (master: the program integrated meter)
  std::optional<double> truePeakDbfs;
  // Strips only: the PRE-fader input level (the signal PFL plays), peak and
  // RMS over the same window. The fields above are post-fader.
  std::optional<double> inputPeakDbfs;
  std::optional<double> inputRmsDbfs;
};

// What the remote monitor bus (rmon) carried in the frame's last tick.
struct AudioMonitorFeedState {
  std::string source = "pgm";  // "pgm" | "bus:<busId>" | "pfl:<sourceId>"
  std::string pflSourceId;     // the requested PFL source ("" = none)
  bool pflLive = false;        // the PFL source delivered PCM in the last tick
};

struct AudioMeterFrame {
  std::uint64_t seq = 0;
  std::uint64_t ticks = 0;          // audio worker ticks folded into this frame
  std::uint64_t windowFrames = 0;   // audio frames (per channel) the window covers
  int sampleRate = 48000;
  std::vector<AudioMeterReading> strips;
  std::vector<AudioMeterReading> buses;
  AudioMonitorFeedState monitor;
};

}  // namespace corevideo::core
