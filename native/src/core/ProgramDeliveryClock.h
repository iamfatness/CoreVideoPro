#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>

namespace corevideo::core {

// ---- Host clock domains (Task 5) -------------------------------------------
//
// Plain portable C++ (this header compiles on Windows too): no designated
// initializers, no __int128. Every tick/ns conversion splits the multiply so
// no intermediate can exceed 64 bits, and saturates instead of wrapping:
//   value * mul / div  ==  (value / div) * mul  +  ((value % div) * mul) / div
// where (value % div) < div <= 2^32 - 1 and mul <= 2^32 - 1, so the second
// product is < 2^64; the first is checked against UINT64_MAX / mul before it
// is formed. Deadline deltas are formed in unsigned arithmetic only after
// checking deadline > pair, so no signed subtraction can overflow either.

// The kernel's tick rate: ns = ticks * numer / denom (mach_timebase_info;
// 125/3 on Apple Silicon, i.e. 24 MHz). A zero field is treated as 1.
struct HostTimebase {
  std::uint32_t numer = 1, denom = 1;
};

// steady_clock ns and host ticks sampled back to back (steady FIRST, see
// steadyDeadlineToHostTicks).
struct ClockPair {
  std::int64_t steadyNs = 0;
  std::uint64_t hostTicks = 0;
};

// One sample of the two host clocks: the absolute clock (stops while the
// machine sleeps: mach_absolute_time) and the continuous clock (keeps
// counting: mach_continuous_time), with their shared timebase.
struct HostClockSample {
  std::uint64_t absoluteTicks = 0;
  std::uint64_t continuousTicks = 0;
  HostTimebase timebase;
};

namespace detail {

inline std::uint64_t saturatingAdd(std::uint64_t a, std::uint64_t b) {
  return a > std::numeric_limits<std::uint64_t>::max() - b ? std::numeric_limits<std::uint64_t>::max() : a + b;
}

// value * mul / div, rounded down (roundUp false) or up, saturating at UINT64_MAX.
inline std::uint64_t scaleSplit(std::uint64_t value, std::uint32_t mulIn, std::uint32_t divIn, bool roundUp) {
  const std::uint64_t mul = mulIn == 0 ? 1 : mulIn;
  const std::uint64_t div = divIn == 0 ? 1 : divIn;
  const std::uint64_t q = value / div;
  const std::uint64_t r = value % div;
  if (q != 0 && q > std::numeric_limits<std::uint64_t>::max() / mul) return std::numeric_limits<std::uint64_t>::max();
  const std::uint64_t whole = q * mul;
  const std::uint64_t part = r * mul;  // < div * mul <= (2^32 - 1)^2 < 2^64
  std::uint64_t frac = part / div;
  if (roundUp && part % div != 0) ++frac;
  return saturatingAdd(whole, frac);
}

}  // namespace detail

// Host ticks -> ns, rounded down.
inline std::uint64_t hostTicksToNs(std::uint64_t ticks, HostTimebase tb) {
  return detail::scaleSplit(ticks, tb.numer, tb.denom, /*roundUp*/ false);
}
// ns -> host ticks, rounded UP (a wake target is never early).
inline std::uint64_t nsToHostTicksCeil(std::uint64_t ns, HostTimebase tb) {
  return detail::scaleSplit(ns, tb.denom, tb.numer, /*roundUp*/ true);
}

// The host-tick instant of a steady_clock deadline, through a ClockPair.
// Rounds UP, so a wake at the result is never before the deadline. A
// deadline at or before pair.steadyNs returns pair.hostTicks (already due).
// Saturates at UINT64_MAX rather than wrapping into the past.
//
// The pair must be sampled steady FIRST, host second: then the host sample is
// taken a little after the steady one, and the target lands that little LATE,
// never early. (Host first would make every target early by the gap.)
inline std::uint64_t steadyDeadlineToHostTicks(std::int64_t deadlineNs, ClockPair pair, HostTimebase tb) {
  if (deadlineNs <= pair.steadyNs) return pair.hostTicks;
  // deadline > steadyNs, so this unsigned difference is the exact delta (<= 2^64 - 1).
  const std::uint64_t deltaNs = static_cast<std::uint64_t>(deadlineNs) - static_cast<std::uint64_t>(pair.steadyNs);
  return detail::saturatingAdd(pair.hostTicks, nsToHostTicksCeil(deltaNs, tb));
}

// Detects host sleep from the two host clocks: (continuous - absolute) grows
// only while the machine sleeps. observe() returns true when that gap grew by
// >= kMinJumpNs since the previous call; the first call primes and returns
// false. lastJumpNs() is the growth that last fired (time spent asleep).
class SleepDiscontinuityDetector {
 public:
  static constexpr std::int64_t kMinJumpNs = 1'000'000;

  bool observe(std::uint64_t absoluteTicks, std::uint64_t continuousTicks, HostTimebase tb) {
    const std::int64_t gapNs = gapOf(absoluteTicks, continuousTicks, tb);
    const bool primed = primed_;
    const std::int64_t previous = gapNs_;
    // The gap never decreases while awake; a smaller one is a stale sample
    // (taken before a sleep another caller already observed). Ignore it, or
    // the next current sample would fire the same sleep again.
    if (primed && gapNs < previous) return false;
    primed_ = true;
    gapNs_ = gapNs;
    if (!primed || gapNs - previous < kMinJumpNs) return false;  // gap >= 0 and previous >= 0: no overflow
    lastJumpNs_ = gapNs - previous;
    return true;
  }
  std::int64_t lastJumpNs() const { return lastJumpNs_; }
  // (continuous - absolute) at the last observe(), in ns: constant while the
  // machine is awake, so two observers of one sleep see the same value after it.
  std::int64_t gapNs() const { return gapNs_; }
  // The gap of a sample, as observe() computes it.
  static std::int64_t gapOf(std::uint64_t absoluteTicks, std::uint64_t continuousTicks, HostTimebase tb) {
    const std::uint64_t gapTicks = continuousTicks > absoluteTicks ? continuousTicks - absoluteTicks : 0;
    const std::uint64_t ns = hostTicksToNs(gapTicks, tb);
    return ns > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
               ? std::numeric_limits<std::int64_t>::max()
               : static_cast<std::int64_t>(ns);
  }

 private:
  bool primed_ = false;
  std::int64_t gapNs_ = 0;
  std::int64_t lastJumpNs_ = 0;
};

// Wake lateness (now - deadline, ns) in fixed power-of-two buckets; no
// allocation, trivially copyable, so it can be copied out under a leaf lock.
// Bucket 0 holds on-time and early wakes (<= 0 ns, upper bound 0); bucket
// k >= 1 holds (2^(k-2), 2^(k-1)] ns, upper bound 2^(k-1). A percentile is
// the upper bound of the bucket holding the ceil(p * count)-th sample in
// ascending order. maxNs() is exact. Empty: count 0, maxNs 0, every
// percentile 0 (callers publish nothing until count() > 0).
class WakeLatenessStats {
 public:
  static constexpr int kBuckets = 65;

  void record(std::int64_t latenessNs) {
    ++buckets_[static_cast<std::size_t>(bucketOf(latenessNs))];
    ++count_;
    if (latenessNs < 0) ++early_;
    if (count_ == 1 || latenessNs > max_) max_ = latenessNs;
  }
  // Adds every sample of `other` (the cross-generation total).
  void merge(const WakeLatenessStats& other) {
    if (other.count_ == 0) return;
    for (int i = 0; i < kBuckets; ++i) buckets_[static_cast<std::size_t>(i)] += other.buckets_[static_cast<std::size_t>(i)];
    if (count_ == 0 || other.max_ > max_) max_ = other.max_;
    count_ += other.count_;
    early_ += other.early_;
  }
  std::uint64_t count() const { return count_; }
  std::uint64_t earlyWakes() const { return early_; }
  std::int64_t maxNs() const { return count_ == 0 ? 0 : max_; }
  std::int64_t percentileUpperBoundNs(double p) const {
    if (count_ == 0) return 0;
    double wanted = std::ceil(p * static_cast<double>(count_) - 1e-9);  // tolerate p * count landing a hair above an integer
    if (!(wanted >= 1.0)) wanted = 1.0;
    const std::uint64_t rank = wanted >= static_cast<double>(count_) ? count_ : static_cast<std::uint64_t>(wanted);
    std::uint64_t seen = 0;
    for (int i = 0; i < kBuckets; ++i) {
      seen += buckets_[static_cast<std::size_t>(i)];
      if (seen >= rank) return upperBound(i);
    }
    return upperBound(kBuckets - 1);
  }

 private:
  static int bucketOf(std::int64_t ns) {
    if (ns <= 0) return 0;
    // ceil(log2(ns)) without floating point: the smallest k with 2^k >= ns.
    int k = 0;
    while (k < 63 && (std::uint64_t{1} << k) < static_cast<std::uint64_t>(ns)) ++k;
    return k + 1;  // 1..64
  }
  static std::int64_t upperBound(int bucket) {
    if (bucket <= 0) return 0;
    const int k = bucket - 1;  // 0..63
    if (k >= 63) return std::numeric_limits<std::int64_t>::max();
    return static_cast<std::int64_t>(std::uint64_t{1} << k);
  }

  std::array<std::uint64_t, kBuckets> buckets_{};
  std::uint64_t count_ = 0;
  std::uint64_t early_ = 0;
  std::int64_t max_ = 0;
};

// Outcome B's count: 60 Hz slots in `sleptNs`, split so sleptNs * 60 never
// overflows. Negative input counts 0.
inline std::int64_t hostSleepSlotsAt60Hz(std::int64_t sleptNs) {
  if (sleptNs <= 0) return 0;
  return sleptNs / 1'000'000'000 * 60 + (sleptNs % 1'000'000'000) * 60 / 1'000'000'000;
}

// The clock and sleep primitive the Program-buffer delivery thread runs on.
// Time is std::chrono::steady_clock nanoseconds since its epoch, the domain of
// the render anchor and every ProgramFrame timestamp.
//
// waitUntil(deadlineNs) returns at or after the deadline, or early after
// wake(). It never blocks longer than kMaxProgramDeliveryWaitNs per call, so a
// stop request is always noticed within that bound even if the implementation
// cannot be interrupted (mach_wait_until, Task 5). The caller loops and
// re-decides, so an early return is always safe.
constexpr std::int64_t kMaxProgramDeliveryWaitNs = 20'000'000;

class IProgramDeliveryWaiter {
 public:
  virtual ~IProgramDeliveryWaiter() = default;
  virtual std::int64_t nowNs() = 0;
  virtual void waitUntil(std::int64_t deadlineNs) = 0;
  virtual void wake() = 0;
  // True only once a real-time (time-constraint) scheduling policy was
  // applied to the thread that waits (Task 5's Mach waiter, on its first wait).
  virtual bool realtimePolicyApplied() const { return false; }
  // True when this waiter tried the real-time policy and the kernel refused it;
  // `kernReturn` is the kern_return_t. False when not tried, applied, or n/a.
  virtual bool realtimePolicyRefused(int& kernReturn) const {
    (void)kernReturn;
    return false;
  }
  // The host clocks for sleep detection (Task 5). False: this waiter has none,
  // and the delivery thread does no host-sleep detection. Any thread.
  virtual bool hostClocks(HostClockSample& out) {
    (void)out;
    return false;
  }
  // Nothing scheduled: one wait of up to kMaxProgramDeliveryWaitNs (or until
  // wake()). No precision is needed here, so implementations should not spend
  // extra wakes on it.
  virtual void waitIdle() { waitUntil(nowNs() + kMaxProgramDeliveryWaitNs); }
};

namespace detail {

inline std::int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Condition variable on steady_clock. wake() latches, so a wake that lands
// between two waits still cuts the next wait short.
//
// macOS applies timer leeway roughly proportional to the timeout: measured on
// an M-series Mac (AC power, normal power mode, user-interactive QoS) a single
// 16.7 ms wait returned a median 8.4 ms late, a 1 ms wait 0.23 ms late. So the
// wait halves the remaining time each step and makes only the last <= 1 ms in
// one go: about six wakes per 60 Hz period, final overshoot well under 1 ms.
class SteadyDeliveryWaiter final : public IProgramDeliveryWaiter {
 public:
  static constexpr std::int64_t kFinalStepNs = 1'000'000;

  std::int64_t nowNs() override { return steadyNowNs(); }

  void waitUntil(std::int64_t deadlineNs) override {
    const std::int64_t capNs = std::min(deadlineNs, steadyNowNs() + kMaxProgramDeliveryWaitNs);
    std::unique_lock<std::mutex> lock(mutex_);
    while (!woken_) {
      const std::int64_t now = steadyNowNs();
      if (now >= capNs) break;
      const std::int64_t remaining = capNs - now;
      const std::int64_t step = remaining > kFinalStepNs ? remaining / 2 : remaining;
      cv_.wait_until(lock, std::chrono::steady_clock::time_point(std::chrono::nanoseconds(now + step)));
    }
    woken_ = false;
  }

  void waitIdle() override {
    const auto until = std::chrono::steady_clock::time_point(
        std::chrono::nanoseconds(steadyNowNs() + kMaxProgramDeliveryWaitNs));
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_until(lock, until, [this] { return woken_; });  // a single wait: idle needs no precision
    woken_ = false;
  }

  void wake() override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      woken_ = true;
    }
    cv_.notify_one();
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool woken_ = false;
};

}  // namespace detail

inline std::unique_ptr<IProgramDeliveryWaiter> makeSteadyDeliveryWaiter() {
  return std::make_unique<detail::SteadyDeliveryWaiter>();
}

}  // namespace corevideo::core
