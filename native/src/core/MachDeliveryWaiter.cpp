// MachDeliveryWaiter: see MachDeliveryWaiter.h.

#if defined(__APPLE__)

#include "core/MachDeliveryWaiter.h"

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace corevideo::core {

namespace {

HostTimebase kernelTimebase() {
  mach_timebase_info_data_t info{};
  if (mach_timebase_info(&info) != KERN_SUCCESS || info.numer == 0 || info.denom == 0) return HostTimebase{};
  HostTimebase tb;
  tb.numer = info.numer;
  tb.denom = info.denom;
  return tb;
}

class MachDeliveryWaiter final : public IProgramDeliveryWaiter {
 public:
  MachDeliveryWaiter() : timebase_(kernelTimebase()) {}

  std::int64_t nowNs() override { return detail::steadyNowNs(); }

  void waitUntil(std::int64_t deadlineNs) override {
    applyPolicyOnce();
    const std::int64_t start = detail::steadyNowNs();
    const std::int64_t target = deadlineNs < start + kMaxProgramDeliveryWaitNs ? deadlineNs : start + kMaxProgramDeliveryWaitNs;
    for (;;) {
      if (woken_.exchange(false, std::memory_order_acq_rel)) return;  // a latched wake cuts the wait short
      // Steady first, host second: the host sample is the later one, so the
      // converted target can only be late, never early.
      ClockPair pair;
      pair.steadyNs = detail::steadyNowNs();
      pair.hostTicks = mach_absolute_time();
      if (pair.steadyNs >= target) return;
      mach_wait_until(steadyDeadlineToHostTicks(target, pair, timebase_));
      // Rounding up makes an early return impossible in principle; the loop
      // re-checks on steady_clock anyway (an interrupted wait, a clock step).
    }
  }

  void waitIdle() override {
    applyPolicyOnce();
    const auto until = std::chrono::steady_clock::time_point(
        std::chrono::nanoseconds(detail::steadyNowNs() + kMaxProgramDeliveryWaitNs));
    std::unique_lock<std::mutex> lock(idleMutex_);
    idleCv_.wait_until(lock, until, [this] { return woken_.load(std::memory_order_acquire); });
    woken_.store(false, std::memory_order_release);
  }

  void wake() override {
    {
      std::lock_guard<std::mutex> lock(idleMutex_);
      woken_.store(true, std::memory_order_release);
    }
    idleCv_.notify_one();
  }

  bool realtimePolicyApplied() const override { return applied_.load(std::memory_order_acquire); }
  bool realtimePolicyRefused(int& kernReturn) const override {
    if (!attempted_.load(std::memory_order_acquire) || applied_.load(std::memory_order_acquire)) return false;
    kernReturn = result_.load(std::memory_order_acquire);
    return true;
  }

  bool hostClocks(HostClockSample& out) override {
    out.absoluteTicks = mach_absolute_time();
    out.continuousTicks = mach_continuous_time();
    out.timebase = timebase_;
    return true;
  }

 private:
  // Once per waiting thread (the delivery thread is the only caller in
  // production): THREAD_TIME_CONSTRAINT_POLICY, period one 60 Hz frame,
  // 0.5 ms of computation within a 1 ms constraint, preemptible.
  void applyPolicyOnce() {
    const std::thread::id self = std::this_thread::get_id();
    if (policyThread_ == self) return;
    policyThread_ = self;
    thread_time_constraint_policy_data_t policy{};
    policy.period = static_cast<uint32_t>(nsToHostTicksCeil(kDeliveryPolicyPeriodNs, timebase_));
    policy.computation = static_cast<uint32_t>(nsToHostTicksCeil(kDeliveryPolicyComputationNs, timebase_));
    policy.constraint = static_cast<uint32_t>(nsToHostTicksCeil(kDeliveryPolicyConstraintNs, timebase_));
    policy.preemptible = TRUE;
    const kern_return_t result =
        thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    result_.store(static_cast<int>(result), std::memory_order_release);
    applied_.store(result == KERN_SUCCESS, std::memory_order_release);
    attempted_.store(true, std::memory_order_release);
  }

  const HostTimebase timebase_;
  std::thread::id policyThread_;  // touched only by the waiting thread
  std::atomic<bool> applied_{false};
  std::atomic<bool> attempted_{false};
  std::atomic<int> result_{0};  // the kern_return_t of the attempt
  std::atomic<bool> woken_{false};
  std::mutex idleMutex_;
  std::condition_variable idleCv_;
};

}  // namespace

std::unique_ptr<IProgramDeliveryWaiter> makeMachDeliveryWaiter() { return std::make_unique<MachDeliveryWaiter>(); }

}  // namespace corevideo::core

#endif  // __APPLE__
