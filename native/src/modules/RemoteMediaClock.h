#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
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
  static constexpr int kFrameSamples = 960;  // 20 ms, the default frame
  static constexpr int64_t kResyncNs = 20'000'000;

  struct Frame {
    std::vector<float> pcm;  // frameSamples() * kChannels, interleaved
    int64_t firstSampleSteadyNs = 0;
  };

  // frameSamples per track: kProgramOpusFrameSamples (960, 20 ms) for Program, kMonitorOpusFrameSamples (480,
  // 10 ms) for the A1 monitor; RTP timestamps then advance by that many samples per frame.
  explicit OpusFrameAssembler(int frameSamples = kFrameSamples) : frameSamples_(frameSamples > 0 ? frameSamples : kFrameSamples) {}
  [[nodiscard]] int frameSamples() const { return frameSamples_; }

  // Returns the number of complete frames appended to `out` (allocates a Frame each: tests and tools).
  int push(const float* interleaved, int frames, int64_t blockStartSteadyNs, std::vector<Frame>& out) {
    return pushEach(interleaved, frames, blockStartSteadyNs, [&](const float* pcm, int64_t firstSampleNs) {
      Frame frame;
      frame.pcm.assign(pcm, pcm + static_cast<size_t>(frameSamples_) * kChannels);
      frame.firstSampleSteadyNs = firstSampleNs;
      out.push_back(std::move(frame));
    });
  }

  // The hot path: calls onFrame(pcm, firstSampleSteadyNs) for each complete frame, reading straight from the
  // pending buffer (no Frame, no allocation once the buffer has grown to its working size).
  template <class OnFrame>
  int pushEach(const float* interleaved, int frames, int64_t blockStartSteadyNs, OnFrame&& onFrame) {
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
    const size_t frameFloats = static_cast<size_t>(frameSamples_) * kChannels;
    size_t consumed = 0;
    while (pending_.size() - consumed >= frameFloats) {
      onFrame(pending_.data() + consumed, anchorNs_ + samplesToNs(samplesSinceAnchor_));
      samplesSinceAnchor_ += frameSamples_;
      consumed += frameFloats;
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

  int frameSamples_ = kFrameSamples;
  bool anchored_ = false;
  int64_t anchorNs_ = 0;
  int64_t samplesSinceAnchor_ = 0;  // samples already emitted as frames since the anchor
  std::vector<float> pending_;
  uint64_t resyncs_ = 0;
};

// Opus frame sizes per WHIP audio track (48 kHz samples). The A1 monitor uses 10 ms frames: half the framing
// delay, and smaller packets the receiver can play out sooner. Program keeps 20 ms: it is lip-synced with the
// multiview through RTP time (one sync group), so the browser holds it to the picture anyway.
inline constexpr int kMonitorOpusFrameSamples = 480;
inline constexpr int kProgramOpusFrameSamples = 960;

// Puts encoded audio on the wire on its own media clock instead of whenever the producer hands it over.
// The audio worker and the publisher's threads deliver frames in bursts (rehearsal 2026-12-20: Opus left after
// each video batch, 11-27 ms apart for 20 ms frames, and the browser's audio jitter buffer settled at ~80 ms).
// Each frame is due at its first sample's media time plus the producer's lateness. Lateness is sampled once
// per producer BLOCK (noteBlock: one 20 ms audio-worker tick, however many frames it makes), and the estimate is
// the 95th percentile over the last kWindow blocks (2 s), capped at kMaxOffsetNs, recomputed once per block: a
// steady stream leaves on a steady grid, and a stall of a few blocks moves neither the stream nor (through
// Program's sync group) the picture. A frame that arrives after its due time goes at once; wire order is media
// order.
// No allocation after construction: packets live in a fixed slot pool (kSlots x the largest Opus packet).
// Not thread-safe: the publisher's audio thread is its only user.
class AudioPacer {
 public:
  static constexpr int64_t kMaxOffsetNs = 60'000'000;  // never hold audio longer than this
  static constexpr size_t kWindow = 100;               // producer blocks (2 s of 20 ms ticks)
  static constexpr size_t kPercentile = 95;            // offset = this percentile of producer lateness
  static constexpr size_t kSlots = 64;                 // 640 ms of 10 ms frames
  static constexpr size_t kMaxPacketBytes = 1275;      // RFC 6716: the largest Opus packet

  struct Packet {
    std::array<unsigned char, kMaxPacketBytes> bytes{};
    size_t size = 0;
    int64_t firstSampleSteadyNs = 0;
    int64_t dueNs = 0;
  };

  // One producer block (its first sample's media time) became available at arrivalNs: one lateness sample,
  // and the offset is recomputed (once per block, never per frame).
  void noteBlock(int64_t blockStartSteadyNs, int64_t arrivalNs) {
    noteLateness(std::clamp<int64_t>(arrivalNs - blockStartSteadyNs, 0, kMaxOffsetNs));
  }

  // Copies one encoded frame that became available at arrivalNs into the pool; returns its due time, or -1
  // when the packet is larger than any Opus packet (refused, counted). A full pool drops its oldest packet
  // (already 640 ms stale; counted).
  int64_t add(int64_t firstSampleSteadyNs, int64_t arrivalNs, const unsigned char* data, size_t size) {
    if (!data || size == 0 || size > kMaxPacketBytes) {
      ++refused_;
      return -1;
    }
    // Due at its media time plus the producer's lateness; never before it exists (a late frame: due on arrival).
    int64_t due = std::max(firstSampleSteadyNs + offsetNs_, arrivalNs);
    if (count_ > 0) due = std::max(due, slots_[(head_ + count_ - 1) % kSlots].dueNs);  // media order is wire order
    if (count_ == kSlots) {
      pop();
      ++overflowed_;
    }
    Packet& slot = slots_[(head_ + count_) % kSlots];
    std::memcpy(slot.bytes.data(), data, size);
    slot.size = size;
    slot.firstSampleSteadyNs = firstSampleSteadyNs;
    slot.dueNs = due;
    ++count_;
    return due;
  }

  // The oldest packet if it is due at nowNs (send it, then pop()), else nullptr.
  [[nodiscard]] const Packet* peekDue(int64_t nowNs) const {
    return count_ > 0 && slots_[head_].dueNs <= nowNs ? &slots_[head_] : nullptr;
  }
  void pop() {
    if (count_ == 0) return;
    head_ = (head_ + 1) % kSlots;
    --count_;
  }

  [[nodiscard]] int64_t nextDueNs() const { return count_ > 0 ? slots_[head_].dueNs : INT64_MAX; }
  [[nodiscard]] int64_t offsetNs() const { return offsetNs_; }
  [[nodiscard]] size_t queued() const { return count_; }
  [[nodiscard]] uint64_t refused() const { return refused_; }
  [[nodiscard]] uint64_t overflowed() const { return overflowed_; }

  // Forgets the queue and the lateness history (not connected, a new session).
  void reset() {
    head_ = count_ = 0;
    lateCount_ = lateNext_ = 0;
    offsetNs_ = 0;
  }

 private:
  void noteLateness(int64_t lateness) {
    lateness_[lateNext_] = lateness;
    lateNext_ = (lateNext_ + 1) % kWindow;
    if (lateCount_ < kWindow) ++lateCount_;
    std::copy_n(lateness_.begin(), lateCount_, scratch_.begin());
    const size_t k = ((lateCount_ - 1) * kPercentile + 99) / 100;  // rounded up: with few samples, the max
    std::nth_element(scratch_.begin(), scratch_.begin() + static_cast<std::ptrdiff_t>(k),
                     scratch_.begin() + static_cast<std::ptrdiff_t>(lateCount_));
    offsetNs_ = scratch_[k];
  }

  std::array<Packet, kSlots> slots_{};
  size_t head_ = 0, count_ = 0;
  std::array<int64_t, kWindow> lateness_{};
  std::array<int64_t, kWindow> scratch_{};
  size_t lateCount_ = 0, lateNext_ = 0;
  int64_t offsetNs_ = 0;
  uint64_t refused_ = 0, overflowed_ = 0;
};

// When the publisher's audio thread wakes next (steady ns), or nullopt: only on a notify (a ring push, a session
// or ownership change, exit). Nothing owned and nothing to send -> no timeout at all. Otherwise the next due
// packet (only while connected: a disconnected publisher drops its queue) or, as a guard against a lost ring
// notify, the next expected block; never sooner than kAudioMinWaitNs, so the thread cannot spin.
struct AudioWakeInputs {
  int64_t nowNs = 0;
  bool owned = false;          // the publisher drains at least one tap
  bool connected = false;      // packets may be sent
  int64_t nextDueNs = INT64_MAX;
  int64_t lastBlockArrivalNs = 0;
  int64_t blockNs = 20'000'000;  // the audio worker's tick
};
inline constexpr int64_t kAudioBlockSlackNs = 5'000'000;
inline constexpr int64_t kAudioFallbackWaitNs = 20'000'000;
inline constexpr int64_t kAudioMinWaitNs = 1'000'000;

[[nodiscard]] inline std::optional<int64_t> audioWakeDeadline(const AudioWakeInputs& in) {
  int64_t deadline = INT64_MAX;
  if (in.connected && in.nextDueNs != INT64_MAX) deadline = in.nextDueNs;
  if (in.owned) {
    int64_t expected = in.lastBlockArrivalNs > 0 ? in.lastBlockArrivalNs + in.blockNs + kAudioBlockSlackNs : 0;
    if (expected <= in.nowNs) expected = in.nowNs + kAudioFallbackWaitNs;
    deadline = std::min(deadline, expected);
  }
  if (deadline == INT64_MAX) return std::nullopt;
  return std::max(deadline, in.nowNs + kAudioMinWaitNs);
}

}  // namespace corevideo::modules
