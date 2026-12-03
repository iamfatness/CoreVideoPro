#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>

namespace corevideo::core {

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
  virtual bool realtimePolicyApplied() const { return false; }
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
