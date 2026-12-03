#pragma once

// The macOS Program-buffer delivery waiter (Task 5): time-constraint thread
// policy plus mach_wait_until on host ticks. Plain C++ (Apple only); the
// portable arithmetic lives in core/ProgramDeliveryClock.h.

#include <memory>

#include "core/ProgramDeliveryClock.h"

namespace corevideo::core {

// Which host-sleep call the delivery thread makes (MetalProgramBuffer, Task 5
// "Host sleep"), fixed at compile time by a measurement:
//
//   true  = Outcome A: std::chrono::steady_clock ADVANCES across a host sleep,
//           so the slept slots are skipped in the steady domain by takeDue and
//           schedule.relabelHostSleep(now - sleptNs, now) names them HostSleep.
//   false = Outcome B: steady_clock STOPS in sleep; nothing is skipped, so
//           schedule.countUnskippedHostSleep(hostSleepSlotsAt60Hz(sleptNs))
//           counts them. Owner confirmation is needed before B ships (Q5):
//           output timestamps would show no gap for slots counted as missed.
//
// MEASURED 2026-12-03 (Step 0) on macOS 27.2.1 (26B131), Apple M3 Max: a
// sampler (clang++ -std=c++20 -O2; every 500 ms it read steady_clock,
// mach_absolute_time, mach_continuous_time and CLOCK_MONOTONIC_RAW, and
// printed the pair straddling any interval where continuous outran absolute
// by > 1 ms) observed three sleeps the machine took on its own on battery
// (maintenance sleep / dark wake, not a lid close). steady_clock delta
// 334104 / 911355 / 204956 ms, identical to the mach_continuous_time delta
// each time; mach_absolute_time delta 510 / 510 / 626 ms. Outcome A.
// Observed maintenance sleeps; lid-close sleep not yet measured.
inline constexpr bool kSteadyClockAdvancesDuringSleep = true;

// The time-constraint policy the waiter applies to its waiting thread on its
// first wait (THREAD_TIME_CONSTRAINT_POLICY, preemptible), in ns; converted to
// host ticks with the kernel timebase.
inline constexpr std::int64_t kDeliveryPolicyPeriodNs = 16'666'667;
inline constexpr std::int64_t kDeliveryPolicyComputationNs = 500'000;
inline constexpr std::int64_t kDeliveryPolicyConstraintNs = 1'000'000;

// Clock: steady_clock ns (the render anchor's domain). waitUntil(deadline):
// on the first wait from a thread, applies the time-constraint policy
// (realtimePolicyApplied() reports the result, realtimePolicyRefused() the
// kern_return_t of a refusal); returns at once if wake() was
// latched; otherwise samples a ClockPair (steady first, then
// mach_absolute_time) immediately before each sleep and calls
// mach_wait_until(min(deadline, now + 20 ms)) converted with
// steadyDeadlineToHostTicks (rounded up). It never returns before
// min(deadline, start + 20 ms) on steady_clock. wake() cannot interrupt a
// mach_wait_until in progress; the 20 ms cap bounds that. waitIdle() is a
// plain condition-variable wait (no precision needed) that wake() does cut
// short. hostClocks() reads mach_absolute_time and mach_continuous_time.
std::unique_ptr<IProgramDeliveryWaiter> makeMachDeliveryWaiter();

}  // namespace corevideo::core
