#pragma once

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

#include "modules/GpuVideoEncoder.h"
#include "modules/Interfaces.h"
#include "modules/ProgramAacEncoder.h"

namespace corevideo::modules {

// The one Program stream clock (#538 Slice 8).
//
// Video time is the Program tick (programClockTick: the render slot on macOS,
// the compositor frame number on Windows): the hardware encoder stamps tick N at
// N * 10'000'000 / R, where R is GpuVideoEncoder::programTickRate. R is the
// 60 Hz Program rate for VideoToolbox, never the destination's fps - a 30 fps
// destination encodes every other tick. (MediaFoundationGpuVideoEncoder still
// uses the destination fps as R, which is only right at 60.) Every `fps` below
// is that R; the video and audio sides must be given the same value.
// AAC time is the shared encoder's accepted-sample count at 48 kHz. Both
// counters are exact; what they lacked was a common origin. Before this slice
// each FFmpeg process started its two inputs at zero and aligned them by which
// packet happened to reach the pipe first (plus a three-packet startup trim).
//
// This clock fixes the relation once per stream session, in the core, the same
// way the recording aligns its tracks: the Program frame carries its steady-
// clock timeline time (ProgramFrame::timelineTimestamp100ns) and the audio
// block carries the audio worker's (AudioOutputWorkItem::outputTimestamp100ns).
// At the session's first PCM block the latest frame N (timeline T_v) and the
// block (first sample S, timeline T_a) give the anchor
//   programTime(S) = N / fps + (T_a - T_v)
// and every later AAC packet is stamped
//   N / fps + (T_a - T_v) + (sampleIndex - S) / 48000
// so audio advances by samples only. (A frame-number-only anchor quantized
// this to a whole frame per session; measured 3-19 ms RTMP-record spread.)
// Mute and dropout already feed exact silent samples, so they continue the
// same count. A destination reconnect or a fresh IDR does not touch this clock;
// only the end of the whole stream session (no RTMP/SRT/HLS destination
// requested) does, because the AAC sample counter then stops while compositor
// frames keep advancing.
//
// Threading: observeProgramFrame runs on the video tick; beginAudioBlock and
// stamp run on the audio worker. The latest-frame pair is read under a mutex
// that is only ever held for a copy.
class ProgramStreamClock {
 public:
  // Video tick. `frameNumber` is the Program frame handed to the encoder this
  // tick and `timeline100ns` its steady-clock timeline time (0 if unknown);
  // `sessionActive` is whether any shared-stream destination is requested.
  void observeProgramFrame(int64_t frameNumber, int64_t timeline100ns, bool sessionActive) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!sessionActive) {
      if (active_) ++generation_;
      active_ = false;
      return;
    }
    active_ = true;
    if (frameNumber > 0) {
      latestFrame_ = frameNumber;
      latestTimeline100ns_ = timeline100ns;
    }
  }

  // The Program frame handed to the senders this tick (nullptr: none).
  void observeProgramFrame(const ProgramFrame* frame, bool sessionActive) {
    observeProgramFrame(frame ? programClockTick(*frame) : 0, frame ? frame->timelineTimestamp100ns : 0,
                        sessionActive);
  }

  // Audio worker, before encoding a PCM block whose first sample is
  // `firstSample` in the AAC encoder's accepted-sample count and whose
  // steady-clock timeline time is `timeline100ns` (0 if unknown). The first
  // block of a session (after any video frame is known) fixes the anchor.
  void beginAudioBlock(int64_t firstSample, int64_t timeline100ns) {
    int64_t frame = 0, frameTimeline = 0;
    uint64_t generation = 0;
    bool active = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      frame = latestFrame_;
      frameTimeline = latestTimeline100ns_;
      generation = generation_;
      active = active_;
    }
    if (anchored_ && anchorGeneration_ == generation) return;
    if (frame <= 0 || !active) {
      anchored_ = false;
      return;
    }
    anchored_ = true;
    anchorGeneration_ = generation;
    anchorFrame_ = frame;
    anchorSample_ = firstSample;
    anchorOffset100ns_ = timeline100ns > 0 && frameTimeline > 0 ? timeline100ns - frameTimeline : 0;
    anchorLogPending_ = true;
    anchorFrameTimeline100ns_ = frameTimeline;
    anchorAudioTimeline100ns_ = timeline100ns;
  }

  // Audio worker: the anchor taken by the last beginAudioBlock, once, for the log.
  struct AnchorEvidence { int64_t frame, sample, offset100ns, frameTimeline100ns, audioTimeline100ns; };
  bool takeAnchorEvidence(AnchorEvidence& evidence) {
    if (!anchorLogPending_) return false;
    anchorLogPending_ = false;
    evidence = {anchorFrame_, anchorSample_, anchorOffset100ns_, anchorFrameTimeline100ns_, anchorAudioTimeline100ns_};
    return true;
  }

  // Audio worker. Leaves the packet unanchored (anchorFrameNumber < 0) until a
  // session anchor exists; muxers drop such packets rather than invent time.
  void stamp(ProgramAacPacket& packet) const {
    packet.anchorFrameNumber = anchored_ ? anchorFrame_ : -1;
    packet.anchorSampleIndex = anchorSample_;
    packet.anchorOffset100ns = anchorOffset100ns_;
    packet.anchorFrameTimeline100ns = anchorFrameTimeline100ns_;
  }

  [[nodiscard]] bool anchored() const { return anchored_; }

 private:
  std::mutex mutex_;
  int64_t latestFrame_ = 0;
  int64_t latestTimeline100ns_ = 0;
  bool active_ = false;
  uint64_t generation_ = 0;
  // Audio worker only.
  bool anchored_ = false;
  uint64_t anchorGeneration_ = 0;
  int64_t anchorFrame_ = 0;
  int64_t anchorSample_ = 0;
  int64_t anchorOffset100ns_ = 0;
  bool anchorLogPending_ = false;
  int64_t anchorFrameTimeline100ns_ = 0;
  int64_t anchorAudioTimeline100ns_ = 0;
};

// Which Program ticks a destination slower than the Program clock encodes: the
// first tick seen in each destination frame period of the ABSOLUTE tick grid
// (every even tick for 30 on 60). Decided from ticks, never from wall time - a
// wall-clock pacer fed a jittered 60 Hz tick picks frames 1, 3, 1, 3 apart. A
// skipped or coalesced tick moves the pick to the next one and leaves an honest
// timestamp hole. The grid is absolute so destinations sharing one encoder pick
// the same pictures. One owner thread.
class ProgramCadenceDecimator {
 public:
  [[nodiscard]] bool shouldEncode(int64_t tick, int tickRate, int fps) {
    const int64_t period = tick * (std::max)(1, fps) / (std::max)(1, tickRate);
    // A tick that went backwards is a restarted clock, not a repeat.
    if (initialized_ && tick >= lastTick_ && period <= lastPeriod_) return false;
    initialized_ = true;
    lastTick_ = tick;
    lastPeriod_ = period;
    return true;
  }
  void reset() { initialized_ = false; }

 private:
  bool initialized_ = false;
  int64_t lastTick_ = 0;
  int64_t lastPeriod_ = 0;
};

// Which pacer picks a stream destination's pictures.
//
// ProgramTicks whenever the picture's timestamp IS its Program tick: a GPU-
// direct encoder whose tick rate is the Program clock stamps tick N at N / R,
// so admitting a tick can neither move a timestamp nor run the stream faster
// than the tick grid, and wall-clock arrival jitter is irrelevant. That holds
// below the Program rate (the decimator picks one tick per period) and AT it
// (each new tick is a picture; repeats are refused) - but at the Program rate
// only when the frame carries a real Program tick (Metal) and the encoder
// runs on the Program clock. Mac 1.0.0 measurement A: a 60 fps destination on
// the 60 Hz Program went through the wall pacer and lost 2-152 of 1800
// frames in 30 s.
//
// WallClock otherwise: the raw path (FFmpeg stamps raw frames N/fps), a frame
// whose tick is only a render count (D3D11: programTick 0, frameNumber counts
// renders), and an encoder that reports the destination fps as its tick rate
// (MediaFoundation) - there an equal rate says nothing about the Program
// clock, and taking every frame would push a 30 fps stream to 60.
enum class StreamVideoPacing { ProgramTicks, WallClock };

[[nodiscard]] inline StreamVideoPacing chooseStreamVideoPacing(bool gpuDirect, int encoderTickRate, int fps,
                                                               bool frameHasProgramTick) {
  if (!gpuDirect) return StreamVideoPacing::WallClock;
  if (encoderTickRate > fps) return StreamVideoPacing::ProgramTicks;
  if (frameHasProgramTick && encoderTickRate == fps && encoderTickRate == kProgramTickRate)
    return StreamVideoPacing::ProgramTicks;
  return StreamVideoPacing::WallClock;
}

// Frame numbers count RENDERED frames; the program buffer's delivery grid
// counts SLOTS. A render stall (a take opening media, a GPU hiccup) leaves slots
// with no new frame, so every later frame is delivered N slots later than its
// number says: K = timeline - frame/fps steps up by N slot durations. Measured
// 2026-09-30: a 6-slot startup stall shifted a stream's video 100 ms against its
// sample-counted audio for the rest of the session; the recording (stamped by
// delivery time) was unaffected. Muxers add the slots K moved since the audio
// anchor to the encoder's frame-number PTS, so a stall becomes a PTS gap in the
// video instead of a permanent A/V offset.
//
// Observe only BUFFERED frames: their timeline is the exact delivery deadline.
// An unbuffered frame's timeline is tick arrival and carries jitter, not slots.
class ProgramSlotClock {
 public:
  void observe(int64_t frame, int64_t timeline100ns, int fps) {
    if (frame <= 0 || timeline100ns <= 0 || fps <= 0) return;
    const int64_t k = timeline100ns - frame * 10'000'000LL / fps;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!steps_.empty()) {
      if (frame <= steps_.back().first) return;
      if (std::llabs(k - steps_.back().second) * 2 * fps < 10'000'000LL) return;  // same slot
    }
    steps_.push_back({frame, k});
    while (steps_.size() > 64) steps_.pop_front();
  }

  // K in effect for `frame`: the latest step at or before it (the newest known
  // step when `frame` has not been delivered yet). nullopt before any frame.
  [[nodiscard]] std::optional<int64_t> kFor(int64_t frame) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (steps_.empty()) return std::nullopt;
    for (auto it = steps_.rbegin(); it != steps_.rend(); ++it)
      if (it->first <= frame) return it->second;
    return steps_.front().second;
  }

  void reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    steps_.clear();
  }

 private:
  mutable std::mutex mutex_;
  std::deque<std::pair<int64_t, int64_t>> steps_;  // (first frame, K)
};

// Whole slots the delivery grid has moved for a frame whose K is `k100ns`,
// relative to the K the audio anchored on (`anchorK100ns`).
[[nodiscard]] inline int64_t slotsSinceAnchor(int64_t k100ns, int64_t anchorK100ns, int fps) {
  if (fps <= 0) return 0;
  const int64_t delta = (k100ns - anchorK100ns) * fps;
  return (delta >= 0 ? delta + 5'000'000LL : delta - 5'000'000LL) / 10'000'000LL;
}

// #1684 / #538 (coordinator decisions 2026-12-28): ONE delivery grid per encoder
// session. Every destination sharing a GPU encoder subscribes to the same encoded
// pictures, so the grid offset folded into them must be the session's, derived
// from the shared Program delivery timeline - never one destination's audio
// anchor (the pool lets only one destination's submit through per frame, so a
// per-destination offset reached the encoder for one destination only). The
// session anchors on the first buffered frame it sees; offsetFor(frame) is the
// whole slots the grid has moved since then (forward: a render stall; back: its
// lateness recovered). A destination whose audio anchored on another K adds the
// CONSTANT slotsSinceAnchor(sessionAnchorK, its anchor K) at its own mux.
// Thread-safe (the slot clock locks; the anchor is set once).
class ProgramGridClock {
 public:
  // A buffered frame's delivery deadline (0 = unbuffered: ignored).
  void observe(int64_t frame, int64_t timeline100ns, int fps) {
    if (frame <= 0 || timeline100ns <= 0 || fps <= 0) return;
    slots_.observe(frame, timeline100ns, fps);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!anchored_) {
      if (const auto k = slots_.kFor(frame)) {
        anchorK100ns_ = *k;
        anchored_ = true;
      }
    }
  }
  [[nodiscard]] std::optional<int64_t> anchorK100ns() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return anchored_ ? std::optional<int64_t>(anchorK100ns_) : std::nullopt;
  }
  // Whole slots the grid has moved since the session anchor, in effect for `frame`.
  [[nodiscard]] int64_t offsetFor(int64_t frame, int fps) const {
    const auto anchor = anchorK100ns();
    const auto k = slots_.kFor(frame);
    if (!anchor || !k) return 0;
    return slotsSinceAnchor(*k, *anchor, fps);
  }
  void reset() {
    slots_.reset();
    std::lock_guard<std::mutex> lock(mutex_);
    anchored_ = false;
    anchorK100ns_ = 0;
  }

 private:
  ProgramSlotClock slots_;
  mutable std::mutex mutex_;
  bool anchored_ = false;
  int64_t anchorK100ns_ = 0;
};

// #1690 follow-up: one destination's CONSTANT offset to its encoder's session
// grid (ProgramGridClock): slotsSinceAnchor(session anchor K, this destination's
// audio anchor K), latched once per stream run and never a per-frame correction.
//
// Threads and locks. beginRun() and noteSessionAnchor() run on the sender thread;
// shiftSlots() runs on the encoder sink thread while the sender holds its
// bitstream queue lock. Everything here is atomic, so the sink thread never calls
// into the encoder. Lock order: the shared encoder pool's lock may be held while a
// sink takes the bitstream lock (an encoder can publish synchronously inside
// submit), so the bitstream lock must NEVER be held while taking the pool lock:
// the session's anchor (a pool call) is read on the sender thread, outside it.
class SessionGridShift {
 public:
  static constexpr int64_t kNone = INT64_MIN;

  // A new stream run: forget the session anchor and the latch.
  void beginRun(bool encoderKeepsGrid) {
    gridSession_.store(encoderKeepsGrid, std::memory_order_release);
    sessionAnchorK_.store(kNone, std::memory_order_release);
    latchedSlots_.store(kNone, std::memory_order_release);
    announced_.store(false, std::memory_order_release);
  }
  // Sink thread: true exactly once per run, for the one log line of the latch.
  [[nodiscard]] bool takeAnnouncement() { return !announced_.exchange(true, std::memory_order_acq_rel); }
  [[nodiscard]] bool gridSession() const { return gridSession_.load(std::memory_order_acquire); }
  [[nodiscard]] bool needsSessionAnchor() const {
    return gridSession() && sessionAnchorK_.load(std::memory_order_acquire) == kNone;
  }
  // Sender thread, outside the bitstream lock: the encoder's session anchor once it has one.
  void noteSessionAnchor(std::optional<int64_t> sessionK) {
    if (sessionK && gridSession()) sessionAnchorK_.store(*sessionK, std::memory_order_release);
  }
  // Sink thread: the constant slots for this run, latched on the first call that
  // has both anchors (`audioAnchorK` == kNone: this destination has none yet);
  // nullopt before that, and always on a run whose encoder keeps no grid.
  [[nodiscard]] std::optional<int64_t> shiftSlots(int64_t audioAnchorK, int fps) {
    if (!gridSession()) return std::nullopt;
    if (const int64_t latched = latchedSlots_.load(std::memory_order_acquire); latched != kNone) return latched;
    const int64_t sessionK = sessionAnchorK_.load(std::memory_order_acquire);
    if (sessionK == kNone || audioAnchorK == kNone) return std::nullopt;
    const int64_t slots = slotsSinceAnchor(sessionK, audioAnchorK, fps);
    latchedSlots_.store(slots, std::memory_order_release);
    return slots;
  }

 private:
  std::atomic<bool> gridSession_{false};
  std::atomic<int64_t> sessionAnchorK_{kNone};
  std::atomic<int64_t> latchedSlots_{kNone};
  std::atomic<bool> announced_{false};
};

// The anchor's own K, from a stamped AAC packet (nullopt if unanchored).
[[nodiscard]] inline std::optional<int64_t> anchorK100ns(const ProgramAacPacket& packet, int fps) {
  if (packet.anchorFrameNumber < 0 || packet.anchorFrameTimeline100ns <= 0 || fps <= 0) return std::nullopt;
  return packet.anchorFrameTimeline100ns - packet.anchorFrameNumber * 10'000'000LL / fps;
}

// Program-clock presentation time of an anchored AAC packet, in the same
// 100 ns units and frame-number origin as the hardware video encoder's PTS.
// Returns false for an unanchored packet.
[[nodiscard]] inline bool programAudioPts100ns(const ProgramAacPacket& packet, int fps, int64_t& pts100ns) {
  if (packet.anchorFrameNumber < 0 || fps <= 0) return false;
  pts100ns = packet.anchorFrameNumber * 10'000'000LL / fps + packet.anchorOffset100ns +
             (packet.sampleIndex - packet.anchorSampleIndex) * 10'000'000LL / 48'000;
  return true;
}

}  // namespace corevideo::modules
