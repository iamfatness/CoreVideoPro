#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

// One media clock for every track of the remote video output
// (docs/reference/remote-video-whip.md, "A/V sync").
//
// Every timestamp the publisher puts on the wire comes from the process steady
// clock, the clock the core already uses for both halves of a picture's life:
//   - video: the compositor's submit time of the multiview pass that the
//     access unit encodes (MultiviewEncodeTap::noteSubmit), and
//   - audio: the audio worker's grid time for the block (outputScheduled100ns,
//     the shared stream clock the RTMP/SRT sender already uses).
// RemoteMediaClock maps that one clock onto each RTP clock (90 kHz video,
// 48 kHz Opus) from a shared epoch, and gives RTCP sender reports the RTP time
// of "now" on the same mapping. A browser lip-syncs tracks by those sender
// reports, so audio and video that left the core at the same steady instant
// play together. (libdatachannel's stock RtcpSrReporter pairs NTP "now" with
// the LAST packet's timestamp, which is late by each track's own send delay,
// about 6 ms for video and 20-40 ms for audio: a built-in A/V skew.)

namespace corevideo::modules {

[[nodiscard]] inline int64_t remoteSteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

class RemoteMediaClock {
 public:
  RemoteMediaClock() = default;
  explicit RemoteMediaClock(int64_t epochSteadyNs) : epochNs_(epochSteadyNs) {}

  [[nodiscard]] int64_t epochNs() const { return epochNs_; }

  // RTP timestamp (mod 2^32) of `steadyNs` on a `clockRate` Hz clock that read
  // `base` at the epoch. Times before the epoch wrap backwards correctly.
  [[nodiscard]] uint32_t rtp(int64_t steadyNs, uint32_t clockRate, uint32_t base) const {
    const int64_t delta = steadyNs - epochNs_;
    // floor(delta * rate / 1e9) without overflow for spans of many days.
    const int64_t seconds = delta >= 0 ? delta / 1'000'000'000 : -((-delta + 999'999'999) / 1'000'000'000);
    const int64_t remNs = delta - seconds * 1'000'000'000;
    const int64_t ticks = seconds * static_cast<int64_t>(clockRate) +
                          remNs * static_cast<int64_t>(clockRate) / 1'000'000'000;
    return base + static_cast<uint32_t>(static_cast<uint64_t>(ticks));
  }

 private:
  int64_t epochNs_ = 0;
};

// NTP timestamp (RFC 3550: seconds since 1900 in 32.32 fixed point) of the
// system clock now.
[[nodiscard]] inline uint64_t remoteNtpNow() {
  const auto now = std::chrono::system_clock::now();
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
  const uint64_t seconds = static_cast<uint64_t>(ns / 1'000'000'000) + 2'208'988'800ull;
  const uint64_t fraction = (static_cast<uint64_t>(ns % 1'000'000'000) << 32) / 1'000'000'000ull;
  return (seconds << 32) | fraction;
}

// Cuts the audio worker's blocks (any length, interleaved stereo float at
// 48 kHz) into 20 ms Opus frames, each with the steady time of its FIRST sample.
//
// A block's time is the audio worker's scheduled tick start
// (outputScheduled100ns), which is the time of the block's FIRST sample: the
// convention the shipping stream sender's shared clock uses (#538), and the one
// that lines the audio up with a multiview pass submitted at the same instant.
// Consecutive blocks continue the running sample count (so RTP timestamps
// advance by exactly 960 per frame, never by jittery wall time) as long as each
// block lands within `kResyncNs` of where the count says it should. A larger
// gap (the tap dropped blocks, the worker stalled) or overlap restarts the
// count at the block's own time: the receiver sees a timestamp jump, which RTP
// expresses as a gap, never as samples played early or late.
class OpusFrameAssembler {
 public:
  static constexpr int kSampleRate = 48000;
  static constexpr int kChannels = 2;
  static constexpr int kFrameSamples = 960;  // 20 ms
  static constexpr int64_t kResyncNs = 20'000'000;

  struct Frame {
    std::vector<float> pcm;  // kFrameSamples * kChannels, interleaved
    int64_t firstSampleSteadyNs = 0;
  };

  // Returns the number of complete frames appended to `out`.
  int push(const float* interleaved, int frames, int64_t blockStartSteadyNs, std::vector<Frame>& out) {
    if (!interleaved || frames <= 0) return 0;
    const int64_t blockStartNs = blockStartSteadyNs;
    if (!anchored_) {
      restart(blockStartNs);
    } else {
      const int64_t expectedNs = anchorNs_ + samplesToNs(samplesSinceAnchor_ + static_cast<int64_t>(pending_.size() / kChannels));
      if (std::llabs(blockStartNs - expectedNs) > kResyncNs) {
        ++resyncs_;
        restart(blockStartNs);
      }
    }
    pending_.insert(pending_.end(), interleaved, interleaved + static_cast<size_t>(frames) * kChannels);
    int made = 0;
    const size_t frameFloats = static_cast<size_t>(kFrameSamples) * kChannels;
    size_t consumed = 0;
    while (pending_.size() - consumed >= frameFloats) {
      Frame frame;
      frame.pcm.assign(pending_.begin() + static_cast<std::ptrdiff_t>(consumed),
                       pending_.begin() + static_cast<std::ptrdiff_t>(consumed + frameFloats));
      frame.firstSampleSteadyNs = anchorNs_ + samplesToNs(samplesSinceAnchor_);
      samplesSinceAnchor_ += kFrameSamples;
      consumed += frameFloats;
      out.push_back(std::move(frame));
      ++made;
    }
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
    return made;
  }

  void reset() {
    anchored_ = false;
    pending_.clear();
    samplesSinceAnchor_ = 0;
  }

  [[nodiscard]] uint64_t resyncs() const { return resyncs_; }

 private:
  static int64_t samplesToNs(int64_t samples) { return samples * 1'000'000'000LL / kSampleRate; }
  void restart(int64_t startNs) {
    // A partial frame from before the discontinuity cannot be stamped honestly.
    pending_.clear();
    anchorNs_ = startNs;
    samplesSinceAnchor_ = 0;
    anchored_ = true;
  }

  bool anchored_ = false;
  int64_t anchorNs_ = 0;
  int64_t samplesSinceAnchor_ = 0;  // samples already emitted as frames since the anchor
  std::vector<float> pending_;
  uint64_t resyncs_ = 0;
};

}  // namespace corevideo::modules
