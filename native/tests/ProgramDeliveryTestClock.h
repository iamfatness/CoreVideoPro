#pragma once

// A controlled clock for Program-buffer tests (IProgramDeliveryWaiter).
//
// Time moves only when the test calls advanceTo(). The buffer stamps GPU
// completion and submission with this clock too, so how long the real GPU takes
// (a paravirtual CI GPU was measured at ~43 ms for a 1.3 ms pass) can never
// make a frame late: a test commits, waits for the completion handlers
// (MetalProgramBufferTestAccess::waitForCompletions), then advances past the
// deadline and waits for the delivery thread to act on it. Every assertion is
// then about the schedule's rules, not about the machine's speed.
//
// Normal mode honours the waiter contract: a wait returns when the clock
// reaches its deadline, on wake(), or after 20 ms of real time (so stop stays
// bounded). Gated mode ignores deadlines and wake(): every wait blocks until
// the test calls releaseOne() (or open()), which makes "the delivery thread is
// still inside its wait" an observable state rather than a race.
//
// Host clocks (Task 5), off unless enableHostClocks(): timebase 1/1, the
// continuous clock is now() and the absolute clock is now() minus the time
// spent in simulated host sleeps. hostSleep(ns) moves now() and the continuous
// clock forward by ns together and leaves the absolute clock where it was,
// exactly what a Mac that slept does (Outcome A, measured 2026-12-03), in ONE
// step under the clock's mutex: a reader that samples the host clocks before
// now() can never see the sleep in one and not the other.
// setRealtimePolicyApplied() sets what realtimePolicyApplied() reports.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>

#include "core/ProgramDeliveryClock.h"

namespace corevideo::testing {

class ManualDeliveryClock final : public core::IProgramDeliveryWaiter {
 public:
  // Deliberately far from steady_clock's domain, so a stamp taken on the wrong
  // clock reads wildly late or early.
  static constexpr std::int64_t kStartNs = 1'000'000'000;

  explicit ManualDeliveryClock(bool gated = false) : gated_(gated) {}
  // Real-time ceiling of an idle wait (normal mode). Lengthen it to make "an
  // admission did not wake the idle thread" a deterministic failure.
  void setIdleCap(std::chrono::nanoseconds cap) {
    std::lock_guard<std::mutex> lock(mutex_);
    idleCap_ = cap;
  }

  std::int64_t nowNs() override {
    std::lock_guard<std::mutex> lock(mutex_);
    return now_;
  }
  void waitUntil(std::int64_t deadlineNs) override { wait(deadlineNs); }
  void waitIdle() override { wait(std::numeric_limits<std::int64_t>::max()); }
  void wake() override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      woken_ = true;
    }
    cv_.notify_all();
  }

  void advanceTo(std::int64_t ns) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (ns > now_) now_ = ns;
    }
    cv_.notify_all();
  }
  void enableHostClocks() {
    std::lock_guard<std::mutex> lock(mutex_);
    hostClocks_ = true;
  }
  // A host sleep of `sleptNs`: see the header comment.
  void hostSleep(std::int64_t sleptNs) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      now_ += sleptNs;
      sleptNs_ += sleptNs;
    }
    cv_.notify_all();
  }
  bool hostClocks(core::HostClockSample& out) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!hostClocks_) return false;
    out.absoluteTicks = static_cast<std::uint64_t>(now_ - sleptNs_);
    out.continuousTicks = static_cast<std::uint64_t>(now_);
    out.timebase = core::HostTimebase{1, 1};
    return true;
  }
  void setRealtimePolicyApplied(bool applied) { realtime_.store(applied, std::memory_order_release); }
  bool realtimePolicyApplied() const override { return realtime_.load(std::memory_order_acquire); }

  // Gated mode: let exactly one wait return.
  void releaseOne() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++releases_;
    }
    cv_.notify_all();
  }
  // Gated mode: stop gating (every wait behaves as in normal mode from now on).
  void open() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      gated_ = false;
    }
    cv_.notify_all();
  }
  // True while a thread is blocked inside a wait.
  bool waiting() {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiting_ > 0;
  }
  std::uint64_t waitsStarted() {
    std::lock_guard<std::mutex> lock(mutex_);
    return started_;
  }
  std::uint64_t waitsReturned() {
    std::lock_guard<std::mutex> lock(mutex_);
    return returned_;
  }

 private:
  void wait(std::int64_t deadlineNs) {
    std::unique_lock<std::mutex> lock(mutex_);
    ++waiting_;
    ++started_;
    if (gated_) {
      cv_.wait(lock, [this] { return releases_ > 0 || !gated_; });
      if (releases_ > 0) --releases_;
    } else {
      const bool idle = deadlineNs == std::numeric_limits<std::int64_t>::max();
      cv_.wait_for(lock, idle ? idleCap_ : std::chrono::nanoseconds(core::kMaxProgramDeliveryWaitNs),
                   [&] { return woken_ || now_ >= deadlineNs || gated_; });
    }
    woken_ = false;
    --waiting_;
    ++returned_;
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::int64_t now_ = kStartNs;
  bool gated_;
  bool woken_ = false;
  int waiting_ = 0;
  std::uint64_t releases_ = 0;
  std::uint64_t returned_ = 0;
  std::uint64_t started_ = 0;
  std::chrono::nanoseconds idleCap_{core::kMaxProgramDeliveryWaitNs};
  bool hostClocks_ = false;
  std::int64_t sleptNs_ = 0;
  std::atomic<bool> realtime_{false};
};

// Polls `done` (real time) until it holds or `timeout` passes. Real time is
// only ever a ceiling here, never part of what is asserted.
inline bool eventually(const std::function<bool()>& done,
                       std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
  const auto until = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    if (done()) return true;
    if (std::chrono::steady_clock::now() >= until) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
}

}  // namespace corevideo::testing
