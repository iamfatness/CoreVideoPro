#pragma once

#include "modules/MultiviewEncodeTap.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

// CVP Remote (review of #1494). The encode taps a compositor owner was given,
// handed to the ONE compositor that draws its multiview: the owner itself when
// monitors run inline, or the isolated monitor worker's backend compositor.
//
// Laws, each enforced here rather than by callers:
//  - One exporter per set (claimExporter). A second compositor cannot export the
//    same taps, so two exporters can never publish to one tap.
//  - One lane per tap. A tap already on a lane is refused for another.
//  - A tap that leaves its lane stops advertising at once, on the owner's
//    thread (assign clears its publication), and the exporter can never publish
//    to it again (publishIfCurrent checks under the same mutex). So a replaced
//    or removed tap is never left advertising a handle, even when the exporter
//    has not run since.
//  - The exporter sees a change with one acquire load (revision) per pass and
//    only takes the mutex when something changed.
//
// Lock order: this set's mutex, then the tap's own leaf mutex. Nothing here
// waits for GPU work or for the exporter.

namespace corevideo::modules {

class MultiviewEncodeTapSet {
 public:
  using Taps = std::array<std::shared_ptr<MultiviewEncodeTap>, kMultiviewEncoderLanes>;

  // --- owner side (any thread) -------------------------------------------------
  // Puts `tap` on `lane` (nullptr clears the lane). The tap it replaces stops
  // advertising before this returns. False when `lane` is out of range or `tap`
  // already sits on another lane.
  bool assign(size_t lane, std::shared_ptr<MultiviewEncodeTap> tap) {
    if (lane >= kMultiviewEncoderLanes) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return assignLocked(lane, std::move(tap));
  }

  // Puts `tap` on the first free lane from `firstLane`. Returns the lane, or -1
  // when every lane is taken or the tap is already on one.
  int add(std::shared_ptr<MultiviewEncodeTap> tap, size_t firstLane = 1) {
    if (!tap) return -1;
    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t lane = firstLane; lane < taps_.size(); ++lane) {
      if (!taps_[lane]) return assignLocked(lane, std::move(tap)) ? static_cast<int>(lane) : -1;
    }
    return -1;
  }

  // --- exporter side (the one compositor that draws the multiview) ------------
  // True for the first caller only.
  [[nodiscard]] bool claimExporter() { return !claimed_.exchange(true, std::memory_order_acq_rel); }

  // Lock-free change check: compare with the revision of the last snapshot.
  [[nodiscard]] uint64_t revision() const { return revision_.load(std::memory_order_acquire); }

  [[nodiscard]] Taps snapshot(uint64_t& revision) const {
    std::lock_guard<std::mutex> lock(mutex_);
    revision = revision_.load(std::memory_order_relaxed);
    return taps_;
  }

  // Publishes only while `tap` is still `lane`'s tap. Called when the export's
  // handle or size changes, never per pass.
  bool publishIfCurrent(size_t lane, const std::shared_ptr<MultiviewEncodeTap>& tap, std::string handleHex,
                        int width, int height, std::shared_ptr<std::atomic<int64_t>> publishedFrameNumber) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!tap || lane >= taps_.size() || taps_[lane] != tap) return false;
    tap->publish(std::move(handleHex), width, height, std::move(publishedFrameNumber));
    return true;
  }

  // Withdraws `tap`'s publication while it is still `lane`'s tap. A tap that
  // left the lane was already withdrawn by assign, and may since sit on another
  // lane with an export of its own, so it is left alone.
  bool clearIfCurrent(size_t lane, const std::shared_ptr<MultiviewEncodeTap>& tap) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!tap || lane >= taps_.size() || taps_[lane] != tap) return false;
    tap->clearPublication();
    return true;
  }

 private:
  bool assignLocked(size_t lane, std::shared_ptr<MultiviewEncodeTap> tap) {
    if (taps_[lane] == tap) return true;
    if (tap) {
      for (size_t other = 0; other < taps_.size(); ++other)
        if (other != lane && taps_[other] == tap) return false;
    }
    if (taps_[lane]) taps_[lane]->clearPublication();
    taps_[lane] = std::move(tap);
    revision_.fetch_add(1, std::memory_order_release);
    return true;
  }

  mutable std::mutex mutex_;
  Taps taps_{};
  std::atomic<uint64_t> revision_{0};
  std::atomic<bool> claimed_{false};
};

}  // namespace corevideo::modules
