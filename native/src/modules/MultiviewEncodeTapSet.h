#pragma once

#include "modules/MultiviewEncodeTap.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

// CVP Remote (review of #1494). The encode taps a compositor owner was given,
// handed to the ONE compositor that draws its multiview: the owner itself when
// monitors run inline, or the isolated monitor worker's backend compositor.
//
// Laws, each enforced here rather than by callers:
//  - One exporter per set at a time (Claim). The claim is released when its
//    holder is destroyed, including a holder whose constructor threw, so a
//    rebuilt compositor can claim the set again.
//  - One lane per tap. A tap already on a lane is refused for another.
//  - Every change to a lane (assign, clear, re-assign) moves that lane's
//    generation. The exporter follows generations, not tap identity, so
//    A -> none -> A before it adopts still starts the lane over.
//  - A tap that leaves its lane stops advertising at once, on the owner's
//    thread, and the exporter can only publish for the lane's current
//    generation (publishIfCurrent checks under the same mutex). So a replaced
//    or removed tap is never left advertising a handle.
//  - Every tap reports who exports it (MultiviewEncodeTap::exporterStatus):
//    none, with the reason, while nothing claims the set. Outputs fail with
//    that reason instead of a silent wait.
//  - The exporter sees a change with one acquire load (revision) and takes the
//    mutex only when something changed.
//
// Lock order: this set's mutex, then the tap's own leaf mutex. Nothing here
// waits for GPU work or for the exporter.

namespace corevideo::modules {

class MultiviewEncodeTapSet {
 public:
  using Taps = std::array<std::shared_ptr<MultiviewEncodeTap>, kMultiviewEncoderLanes>;
  using Generations = std::array<uint64_t, kMultiviewEncoderLanes>;
  struct Snapshot {
    Taps taps{};
    Generations generations{};
    uint64_t revision = 0;
  };
  enum class Assignment { Changed, Unchanged, Refused };

  // The exporter's hold on a set. Move-only; releasing it (destruction) tells
  // the taps nothing exports them any more.
  class Claim {
   public:
    Claim() = default;
    Claim(Claim&& other) noexcept : set_(std::move(other.set_)) {}
    Claim& operator=(Claim&& other) noexcept {
      if (this != &other) { release(); set_ = std::move(other.set_); }
      return *this;
    }
    Claim(const Claim&) = delete;
    Claim& operator=(const Claim&) = delete;
    ~Claim() { release(); }
    explicit operator bool() const { return set_ != nullptr; }
    MultiviewEncodeTapSet& operator*() const { return *set_; }
    MultiviewEncodeTapSet* operator->() const { return set_.get(); }
    void release() {
      if (set_) set_->releaseExporter();
      set_.reset();
    }

   private:
    friend class MultiviewEncodeTapSet;
    explicit Claim(std::shared_ptr<MultiviewEncodeTapSet> set) : set_(std::move(set)) {}
    std::shared_ptr<MultiviewEncodeTapSet> set_;
  };

  // --- owner side (any thread) -------------------------------------------------
  // Puts `tap` on `lane` (nullptr clears the lane). The tap it replaces stops
  // advertising before this returns. Refused when `lane` is out of range or
  // `tap` already sits on another lane.
  Assignment assign(size_t lane, std::shared_ptr<MultiviewEncodeTap> tap) {
    if (lane >= kMultiviewEncoderLanes) return Assignment::Refused;
    std::lock_guard<std::mutex> lock(mutex_);
    return assignLocked(lane, std::move(tap));
  }

  // Puts `tap` on the first free lane from `firstLane`. Returns the lane, or -1
  // when every lane is taken or the tap is already on one.
  int add(std::shared_ptr<MultiviewEncodeTap> tap, size_t firstLane = 1) {
    if (!tap) return -1;
    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t lane = firstLane; lane < taps_.size(); ++lane) {
      if (!taps_[lane])
        return assignLocked(lane, std::move(tap)) == Assignment::Changed ? static_cast<int>(lane) : -1;
    }
    return -1;
  }

  // Why nothing exports these taps (while unclaimed): reported on every tap.
  void noteNoExporter(std::string reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    noExporterReason_ = std::move(reason);
    if (claimed_) return;
    for (const auto& tap : taps_)
      if (tap) tap->setExporter(MultiviewEncodeTap::Exporter::None, noExporterReason_);
  }

  // --- exporter side (the one compositor that draws the multiview) ------------
  // An empty claim when another compositor holds the set.
  static Claim claimExporter(const std::shared_ptr<MultiviewEncodeTapSet>& set) {
    if (!set) return {};
    std::lock_guard<std::mutex> lock(set->mutex_);
    if (set->claimed_) return {};
    set->claimed_ = true;
    for (const auto& tap : set->taps_)
      if (tap) tap->setExporter(MultiviewEncodeTap::Exporter::Ready, {});
    return Claim(set);
  }

  [[nodiscard]] bool claimed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return claimed_;
  }

  // Lock-free change check: compare with the revision of the last snapshot.
  [[nodiscard]] uint64_t revision() const { return revision_.load(std::memory_order_acquire); }

  [[nodiscard]] Snapshot snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return Snapshot{taps_, generations_, revision_.load(std::memory_order_relaxed)};
  }

  // Publishes only while `generation` is still `lane`'s current assignment.
  // Called when the export's handle or size changes, never per pass.
  bool publishIfCurrent(size_t lane, uint64_t generation, std::string handleHex, int width, int height,
                        std::shared_ptr<std::atomic<int64_t>> publishedFrameNumber) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lane >= taps_.size() || !taps_[lane] || generations_[lane] != generation) return false;
    taps_[lane]->publish(std::move(handleHex), width, height, std::move(publishedFrameNumber));
    return true;
  }

  // Withdraws the publication of `lane`'s tap while `generation` is current. A
  // tap that left the lane was already withdrawn by assign.
  bool clearIfCurrent(size_t lane, uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lane >= taps_.size() || !taps_[lane] || generations_[lane] != generation) return false;
    taps_[lane]->clearPublication();
    return true;
  }

 private:
  Assignment assignLocked(size_t lane, std::shared_ptr<MultiviewEncodeTap> tap) {
    if (taps_[lane] == tap) return Assignment::Unchanged;
    if (tap) {
      for (size_t other = 0; other < taps_.size(); ++other)
        if (other != lane && taps_[other] == tap) return Assignment::Refused;
    }
    if (taps_[lane]) {
      taps_[lane]->clearPublication();
      taps_[lane]->setExporter(MultiviewEncodeTap::Exporter::None, "removed from its encoder lane");
    }
    if (tap) {
      if (claimed_) tap->setExporter(MultiviewEncodeTap::Exporter::Ready, {});
      else tap->setExporter(MultiviewEncodeTap::Exporter::None, noExporterReason_);
    }
    taps_[lane] = std::move(tap);
    generations_[lane] = revision_.fetch_add(1, std::memory_order_release) + 1;
    return Assignment::Changed;
  }

  void releaseExporter() {
    std::lock_guard<std::mutex> lock(mutex_);
    claimed_ = false;
    noExporterReason_ = "the compositor that drew the multiview for the encoder stopped";
    for (const auto& tap : taps_)
      if (tap) tap->setExporter(MultiviewEncodeTap::Exporter::None, noExporterReason_);
  }

  mutable std::mutex mutex_;
  Taps taps_{};
  Generations generations_{};
  std::atomic<uint64_t> revision_{0};
  bool claimed_ = false;
  std::string noExporterReason_ = "no compositor draws the multiview for the encoder";
};

}  // namespace corevideo::modules
