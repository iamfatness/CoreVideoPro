#pragma once
#include <array>
#include <chrono>
#include <cstddef>
#include <deque>
#include <optional>
#include <utility>

namespace corevideo::modules {
// The Zoom audio feed primes three 20 ms blocks and retains two after emitting.
// The oldest sample in the emitted block is three ticks old (the retained
// two ticks plus the current 20 ms capture block). Video uses that same content
// age, independent of source/render rates.
inline constexpr std::size_t kZoomAudioPrimeTicks = 3;
inline constexpr auto kZoomVideoReserve = std::chrono::milliseconds(20 * kZoomAudioPrimeTicks);
inline constexpr std::size_t kZoomVideoQueueCapacity = 12; // reserve + phase headroom at 120 fps

// Bound both retained images and latency when the producer outruns rendering.
template<class Frame>
std::size_t pushZoomVideo(std::deque<Frame>& queued, Frame frame) {
  queued.push_back(std::move(frame));
  if (queued.size() <= kZoomVideoQueueCapacity) return 0;
  queued.pop_front();
  return 1;
}

// The Mac camera render clock runs at 60 Hz. Tolerate one render period
// plus short publication jitter while retaining the audio-matched age floor.
class ZoomMacCameraPlayout {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  static constexpr auto kRenderPeriod = std::chrono::microseconds(16667);
  static constexpr auto kPhaseAllowance = kRenderPeriod + std::chrono::milliseconds(8);

  void observe(TimePoint observedAt) {
    if (count_ != 0 && observedAt < samples_[(next_ + samples_.size() - 1) % samples_.size()]) {
      next_ = 0;
      count_ = 0;
    }
    samples_[next_] = observedAt;
    next_ = (next_ + 1) % samples_.size();
    if (count_ < samples_.size()) ++count_;
  }

  bool canRecover(TimePoint now) {
    const auto last = std::exchange(lastRender_, now);
    if (!last || now - *last > kRenderPeriod * 3 / 2 || count_ < 5) return false;
    // Span several publications to absorb pair clustering. At 60 Hz eight
    // intervals give this comparison about 9 ms of endpoint jitter tolerance.
    const int intervals = count_ == samples_.size() ? 8 : 4;
    const auto newest = (next_ + samples_.size() - 1) % samples_.size();
    const auto oldest = (newest + samples_.size() - intervals) % samples_.size();
    const auto measured = samples_[newest] - samples_[oldest];
    return measured >= std::chrono::microseconds(15500) * intervals;
  }

 private:
  std::array<TimePoint, 9> samples_{};
  std::size_t next_ = 0;
  std::size_t count_ = 0;
  std::optional<TimePoint> lastRender_;
};

// A faster renderer holds its last image until the reserve makes a new frame
// eligible. Mac cameras on cadence can consume the oldest due frame within the
// phase allowance; otherwise coalesce to newest due to shed accumulated delay.
template<class Frame, class TimePoint>
std::size_t takeDueZoomVideo(std::deque<Frame>& queued, TimePoint now, Frame& current,
                            ZoomMacCameraPlayout* camera = nullptr) {
  std::size_t skipped = 0;
  const auto cutoff = now - kZoomVideoReserve;
  const bool canRecover = camera && camera->canRecover(now) && !queued.empty() &&
      cutoff - queued.front().observedAt <= ZoomMacCameraPlayout::kPhaseAllowance;
  while (!canRecover && queued.size() > 1 && queued[1].observedAt <= cutoff) {
    queued.pop_front();
    ++skipped;
  }
  if (!queued.empty() && queued.front().observedAt <= cutoff) {
    current = std::move(queued.front());
    queued.pop_front();
  }
  return skipped;
}
} // namespace corevideo::modules
