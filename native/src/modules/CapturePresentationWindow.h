#pragma once
#include "modules/Interfaces.h"
#include "modules/ProgramSourceAdmission.h"
#include "core/BoundedAsyncLog.h"
#include <array>
#include <limits>

namespace corevideo::modules {
// Capture owns at most three original arrivals, matching its preparation pool.
// This is history/lookahead for the existing preparation interval, not another
// playout delay: a choice made in slot N resolves before composition in N+1.
// The source clock chooses an identity, never whichever image happens to be
// latest when the render thread reaches its poll. A choice still missing when
// Program's capped readiness wait ends (#1669) is presented as a counted hold of
// the arrival before it, and the clock steps back (resolveLate); a choice the
// source skipped resolves to the next arrival; with no other arrival of the
// same source it stays absent.
class CapturePresentationWindow {
 public:
  static constexpr size_t kCapacity = 3;
  static bool supportedRate(int numerator, int denominator) {
    // This first consumer qualifies 60 and 60000/1001 capture. Other native
    // rates retain their existing selection until their phase model is tested.
    return numerator > 0 && numerator <= 240000 && denominator > 0 && denominator <= 10000 &&
        (static_cast<int64_t>(numerator) == 60LL * denominator ||
         static_cast<int64_t>(numerator) * 1001 == 60000LL * denominator);
  }
  struct Choice { uint64_t generation = 0, epoch = 0; int64_t frameId = 0; };
  struct Clock {
    uint64_t generation = 0;
    int64_t firstId = 0, firstSlot = 0, lastSlot = 0, anchor = 0;
    bool initialized = false;
  };
  void configure(int numerator, int denominator) {
    std::lock_guard<std::mutex> lock(writerMutex_);
    state_.numerator = numerator; state_.denominator = denominator;
    reset();
    expose();
  }
  void publish(VideoFrame frame) {
    frame.capturePresentation.reset(); // no owner -> descriptor -> owner cycle
    frame.monitorGpuPixels.reset();
    std::lock_guard<std::mutex> lock(writerMutex_);
    if (state_.latestEpoch != frame.sourceEpoch || (state_.latestId && frame.frameId <= state_.latestId)) reset();
    state_.latestEpoch = frame.sourceEpoch; state_.latestId = frame.frameId;
    state_.arrivals[state_.write++ % kCapacity] = std::move(frame);
    expose();
  }
  std::optional<Choice> choose(const VideoFrame& observed, int64_t slot, int64_t anchorNs) {
    return chooseForConsumer(observed, slot, anchorNs, clock_, true);
  }
  std::optional<Choice> chooseForConsumer(const VideoFrame& observed, int64_t slot, int64_t anchorNs,
      Clock& clock, bool production = false) const {
    const auto state = std::atomic_load(&published_);
    if (!state || !supportedRate(state->numerator, state->denominator) || slot < 0 || anchorNs <= 0 ||
        observed.sourceEpoch != state->latestEpoch || observed.frameId <= 0) return {};
    if (!clock.initialized || clock.generation != state->generation || anchorNs != clock.anchor || slot < clock.lastSlot) {
      clock.anchor = anchorNs; clock.firstSlot = slot; clock.firstId = state->latestId;
      clock.initialized = true; clock.generation = state->generation;
      core::nativeLogf("[capture-cadence] role=%s source=%s observed=%lld head=%lld slot=%lld\n",
          production ? "program" : "monitor", observed.participantId.c_str(),
          static_cast<long long>(observed.frameId), static_cast<long long>(state->latestId), static_cast<long long>(slot));
    }
    clock.lastSlot = slot;
    const int64_t delta = slot - clock.firstSlot;
    if (delta > (std::numeric_limits<int64_t>::max)() / state->numerator) return {};
    const int64_t scaled = delta * state->numerator, divisor = 60LL * state->denominator;
    // Sample the source clock at this production slot. Rounding forward names
    // a future capture instead: near a 59.94/60 phase boundary, ordinary camera
    // arrival jitter plus GPU preparation can then exceed the reserved budget.
    // Floor places the required rate-conversion hold at the beginning of the
    // cycle, keeping preparation lookahead inside the original output deadline.
    const int64_t advance = scaled / divisor;
    if (clock.firstId > (std::numeric_limits<int64_t>::max)() - advance) return {};
    const auto id = clock.firstId + advance;
    // Demand is allowed to name the next arrival before capture publishes it.
    // The same preparation owner then prepares that exact frame on arrival.
    if (production && observed.preparedGpu && observed.preparedGpu->demand) {
      const auto& demand = observed.preparedGpu->demand;
      auto old = demand->selectedFrameId.load();
      while (old < id && !demand->selectedFrameId.compare_exchange_weak(old, id)) {}
      demand->lastDemand100ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count() / 100);
    }
    return Choice{state->generation, state->latestEpoch, id};
  }
  std::optional<VideoFrame> resolve(Choice choice, bool final = true) {
    auto result = resolveForConsumer(choice);
    if (result) consecutiveLateHolds_ = 0;  // #1669: the production choice arrived
    else if (final) clock_.initialized = false;
    return result;
  }
  // #1669: the production choice did not resolve by the time Program's capped
  // readiness wait ran out. Decides what Program presents instead:
  //
  // - Skipped. A newer arrival of the same generation and epoch exists, so the
  //   named frame will never come (ids only grow; capture cards drop frames).
  //   Returns the oldest arrival after it (a real, newer picture, held=false) and
  //   moves the clock forward to it. Neither a hold nor a black frame.
  // - Late. Returns the newest arrival before it for Program to present as a
  //   counted hold (held=true), and moves the clock back by the same distance so
  //   the next slot names the late arrival: one repeat per realignment, and a
  //   source a little slower than its declared rate never accumulates lateness.
  //   A source that stops publishing is held for at most kProgramHeldExpiryTicks
  //   consecutive late choices, then this returns nothing and Program shows the
  //   layer unavailable (hold, then black: owner dropout ruling 2026-09-19). The
  //   clock keeps naming the arrival after the newest one, so the first frame
  //   that resumes resolves at once and clears the count.
  // - Neither (a replaced source): nothing, and the clock re-anchors, as resolve() does.
  struct LateResolution { VideoFrame frame; bool held = false; };
  std::optional<LateResolution> resolveLate(Choice choice) {
    const bool sameClock = clock_.initialized && clock_.generation == choice.generation;
    if (auto after = oldestArrivalAfter(choice)) {
      if (sameClock) clock_.firstId += after->frameId - choice.frameId;
      consecutiveLateHolds_ = 0;
      ++skippedChoices_;
      return LateResolution{std::move(*after), false};
    }
    auto held = newestArrivalBefore(choice);
    if (!held) {
      clock_.initialized = false;
      consecutiveLateHolds_ = 0;
      return {};
    }
    if (sameClock) clock_.firstId -= choice.frameId - held->frameId;
    if (consecutiveLateHolds_ >= kProgramHeldExpiryTicks) return {};
    ++consecutiveLateHolds_;
    ++lateHolds_;
    return LateResolution{std::move(*held), true};
  }
  [[nodiscard]] uint64_t skippedChoices() const { return skippedChoices_; }
  [[nodiscard]] uint64_t lateHolds() const { return lateHolds_; }
  [[nodiscard]] int64_t consecutiveLateHolds() const { return consecutiveLateHolds_; }
  std::optional<VideoFrame> newestArrivalBefore(Choice choice) const {
    const auto state = std::atomic_load(&published_);
    if (!state || choice.generation != state->generation || choice.epoch != state->latestEpoch) return {};
    const VideoFrame* newest = nullptr;
    for (const auto& frame : state->arrivals)
      if (frame.sourceEpoch == choice.epoch && frame.frameId > 0 && frame.frameId < choice.frameId &&
          (!newest || frame.frameId > newest->frameId))
        newest = &frame;
    if (!newest) return {};
    return *newest;
  }
  std::optional<VideoFrame> oldestArrivalAfter(Choice choice) const {
    const auto state = std::atomic_load(&published_);
    if (!state || choice.generation != state->generation || choice.epoch != state->latestEpoch) return {};
    const VideoFrame* oldest = nullptr;
    for (const auto& frame : state->arrivals)
      if (frame.sourceEpoch == choice.epoch && frame.frameId > choice.frameId &&
          (!oldest || frame.frameId < oldest->frameId))
        oldest = &frame;
    if (!oldest) return {};
    return *oldest;
  }
  std::optional<VideoFrame> resolveForConsumer(Choice choice) const {
    const auto state = std::atomic_load(&published_);
    if (!state || choice.generation != state->generation || choice.epoch != state->latestEpoch) return {};
    for (const auto& frame : state->arrivals)
      if (frame.frameId == choice.frameId && frame.sourceEpoch == choice.epoch) return frame;
    return {};
  }
 private:
  struct State {
    std::array<VideoFrame, kCapacity> arrivals;
    size_t write = 0;
    int numerator = 0, denominator = 0;
    uint64_t generation = 0, latestEpoch = 0;
    int64_t latestId = 0;
  };
  void expose() { std::atomic_store(&published_, std::make_shared<const State>(state_)); }
  void reset() {
    for (auto& frame : state_.arrivals) frame = {};
    state_.write = 0; state_.latestEpoch = 0; state_.latestId = 0; ++state_.generation;
  }
  // Capture serializes only its own publication/configuration. Program reads an
  // immutable three-arrival snapshot. Each consumer exclusively owns its clock.
  std::mutex writerMutex_;
  State state_;
  std::shared_ptr<const State> published_;
  Clock clock_;
  uint64_t lateHolds_ = 0;             // render thread only, like clock_
  int64_t consecutiveLateHolds_ = 0;   // render thread only
  uint64_t skippedChoices_ = 0;        // render thread only
};
}
