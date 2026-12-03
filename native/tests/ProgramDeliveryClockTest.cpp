// Task 5 (macOS Program buffer, S2): the portable clock-domain arithmetic of
// core/ProgramDeliveryClock.h (steady deadline -> host ticks, the host-sleep
// detector, wake-lateness buckets) and, on Apple, the Mach delivery waiter.
//
// The portable cases run on every platform. The Mac waiter cases use the real
// clock: MachWaiterNeverWakesEarlyAndReportsItsPolicy and
// MachWaiterLatchedWakeCutsTheNextWaitShort run under the ctest label
// `realtime` (native/CMakeLists.txt); the DISABLED_ reports are measurements,
// run by hand with --gtest_also_run_disabled_tests.

#include "core/ProgramDeliveryClock.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

#if defined(__APPLE__)
#include <mach/mach_time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "core/MachDeliveryWaiter.h"
#endif

using corevideo::core::ClockPair;
using corevideo::core::HostTimebase;
using corevideo::core::SleepDiscontinuityDetector;
using corevideo::core::steadyDeadlineToHostTicks;
using corevideo::core::WakeLatenessStats;

TEST(ProgramDeliveryClock, DeadlineConvertsToHostTicksRoundingUp) {
  const ClockPair pair{1'000'000'000, 24'000'000};
  EXPECT_EQ(steadyDeadlineToHostTicks(1'016'666'667, pair, {125, 3}), 24'400'001u);  // 50'000'001/125 = 400'000.008 -> 400'001
  EXPECT_EQ(steadyDeadlineToHostTicks(1'016'666'667, pair, {1, 1}), 40'666'667u);
  EXPECT_EQ(steadyDeadlineToHostTicks(999'999'999, pair, {125, 3}), 24'000'000u);  // already due
}

// Step 3: no 64-bit overflow for deadlines up to 10 days ahead, with the Apple
// Silicon timebase and with an adversarial one (denominator near 2^32, where a
// naive delta * denom wraps after ~4.3 s).
TEST(ProgramDeliveryClock, DeadlineConversionDoesNotOverflowTenDaysAhead) {
  constexpr std::int64_t kTenDaysNs = 10LL * 24 * 3600 * 1'000'000'000LL;
  const ClockPair pair{5'000'000'000, 7'000'000'000};
  // 864e12 ns * 3 / 125 = 20'736'000'000'000 ticks exactly.
  EXPECT_EQ(steadyDeadlineToHostTicks(pair.steadyNs + kTenDaysNs, pair, {125, 3}),
            7'000'000'000u + 20'736'000'000'000u);
  // numer 1, denom 4'000'000'000: 864e12 * 4e9 = 3.456e24 ticks (> 2^64): saturates, never wraps.
  EXPECT_EQ(steadyDeadlineToHostTicks(pair.steadyNs + kTenDaysNs, pair, {1, 4'000'000'000u}),
            std::numeric_limits<std::uint64_t>::max());
  // numer 4'000'000'000, denom 4'000'000'001 (ratio ~1): 10 days stays exact and rounds up.
  // 864e12 * 4000000001 / 4e9 = 864e12 + 216'000 exactly (delta * denom alone would be ~3.5e24).
  EXPECT_EQ(steadyDeadlineToHostTicks(pair.steadyNs + kTenDaysNs, pair, {4'000'000'000u, 4'000'000'001u}),
            7'000'000'000u + 864'000'000'000'000u + 216'000u);
  // The widest delta the int64 domain allows (deadline INT64_MAX, pair at INT64_MIN).
  const ClockPair far{std::numeric_limits<std::int64_t>::min(), 0};
  EXPECT_EQ(steadyDeadlineToHostTicks(std::numeric_limits<std::int64_t>::max(), far, {1, 1}),
            std::numeric_limits<std::uint64_t>::max());
  // Host ticks near the top saturate instead of wrapping to a deadline in the past.
  const ClockPair high{0, std::numeric_limits<std::uint64_t>::max() - 10};
  EXPECT_EQ(steadyDeadlineToHostTicks(1'000, high, {1, 1}), std::numeric_limits<std::uint64_t>::max());
}

TEST(ProgramDeliveryClock, SleepDetectorFiresOnlyWhenContinuousTimeOutrunsAbsolute) {
  SleepDiscontinuityDetector d;
  EXPECT_FALSE(d.observe(0, 0, {1, 1}));
  EXPECT_FALSE(d.observe(16'666'667, 16'666'667, {1, 1}));
  EXPECT_FALSE(d.observe(33'333'334, 33'333'334 + 999'999, {1, 1}));
  EXPECT_TRUE(d.observe(50'000'000, 5'050'000'000, {1, 1}));
  EXPECT_EQ(d.lastJumpNs(), 5'000'000'000 - 999'999);
}

// The detector converts the tick gap to ns with the timebase (24 MHz on Apple
// Silicon: 125/3 ns per tick), and fires once per sleep, not on every later call.
TEST(ProgramDeliveryClock, SleepDetectorConvertsTicksAndFiresOncePerSleep) {
  SleepDiscontinuityDetector d;
  EXPECT_FALSE(d.observe(1'000, 1'000, {125, 3}));
  EXPECT_FALSE(d.observe(2'000, 2'000 + 23'999, {125, 3}));  // 23'999 ticks = 999'958 ns: below 1 ms
  EXPECT_TRUE(d.observe(3'000, 3'000 + 24'000 + 23'999, {125, 3}));
  EXPECT_EQ(d.lastJumpNs(), 1'000'000);  // 24'000 ticks
  EXPECT_FALSE(d.observe(4'000, 4'000 + 24'000 + 23'999, {125, 3})) << "the same gap again is not a new sleep";
  EXPECT_EQ(d.lastJumpNs(), 1'000'000) << "a non-firing call keeps the last jump";
}

// Review fixes 2: a stale (pre-sleep) sample observed after the sleep was
// already seen (beginStop on one thread, the delivery loop on another) must not
// move the stored gap backwards, or the next current sample fires the same
// sleep again.
TEST(ProgramDeliveryClock, SleepDetectorNeverMovesItsGapBackwards) {
  SleepDiscontinuityDetector d;
  EXPECT_FALSE(d.observe(1'000, 1'000, {1, 1}));
  EXPECT_TRUE(d.observe(2'000, 2'000 + 5'000'000'000, {1, 1}));
  EXPECT_EQ(d.lastJumpNs(), 5'000'000'000);
  EXPECT_FALSE(d.observe(1'500, 1'500, {1, 1})) << "a stale pre-sleep sample is not a sleep";
  EXPECT_EQ(d.gapNs(), 5'000'000'000) << "the stored gap moved backwards";
  EXPECT_FALSE(d.observe(3'000, 3'000 + 5'000'000'000, {1, 1})) << "the same sleep fired twice";
  EXPECT_TRUE(d.observe(4'000, 4'000 + 7'000'000'000, {1, 1})) << "a real later sleep still fires";
  EXPECT_EQ(d.lastJumpNs(), 2'000'000'000);
}

TEST(ProgramDeliveryClock, WakeLatenessStatsUseBucketUpperBoundsAndExactMax) {
  WakeLatenessStats s;
  for (int i = 0; i < 98; ++i) s.record(100'000);
  s.record(2'000'000); s.record(9'000'000); s.record(-5);
  EXPECT_EQ(s.count(), 101u); EXPECT_EQ(s.earlyWakes(), 1u); EXPECT_EQ(s.maxNs(), 9'000'000);
  EXPECT_EQ(s.percentileUpperBoundNs(0.50), 131'072);
  EXPECT_EQ(s.percentileUpperBoundNs(0.99), 2'097'152);
}

// Cumulative across Program-buffer generations (the adapter merges a retired
// generation's stats into the current one's): merging is the same as having
// recorded every sample into one.
TEST(ProgramDeliveryClock, WakeLatenessStatsMergeLikeOneStream) {
  WakeLatenessStats a, b, all;
  for (int i = 0; i < 50; ++i) {
    a.record(100'000);
    all.record(100'000);
  }
  for (const std::int64_t v : {std::int64_t{-3}, std::int64_t{0}, std::int64_t{1}, std::int64_t{7'000'000}}) {
    b.record(v);
    all.record(v);
  }
  WakeLatenessStats merged = a;
  merged.merge(b);
  EXPECT_EQ(merged.count(), all.count());
  EXPECT_EQ(merged.earlyWakes(), 1u);
  EXPECT_EQ(merged.maxNs(), 7'000'000);
  for (const double p : {0.01, 0.5, 0.9, 0.99, 1.0}) EXPECT_EQ(merged.percentileUpperBoundNs(p), all.percentileUpperBoundNs(p)) << p;
  // Bucket edges: 0 and early wakes share the "on time or early" bucket (upper bound 0); 1 ns is bucket (0, 1].
  WakeLatenessStats edges;
  edges.record(0);
  EXPECT_EQ(edges.percentileUpperBoundNs(1.0), 0);
  edges.record(1);
  EXPECT_EQ(edges.percentileUpperBoundNs(1.0), 1);
  edges.record(131'072);  // exactly a power of two: its own bucket's upper bound
  EXPECT_EQ(edges.percentileUpperBoundNs(1.0), 131'072);
  edges.record(131'073);
  EXPECT_EQ(edges.percentileUpperBoundNs(1.0), 262'144);
  // Empty: nothing measured. Never a negative or garbage bound.
  WakeLatenessStats empty;
  EXPECT_EQ(empty.count(), 0u);
  EXPECT_EQ(empty.maxNs(), 0);
  EXPECT_EQ(empty.percentileUpperBoundNs(0.99), 0);
}

// Outcome B's count: slept ns at 60 Hz, without overflowing for long sleeps.
TEST(ProgramDeliveryClock, HostSleepSlotCountIsSixtyPerSecondWithoutOverflow) {
  EXPECT_EQ(corevideo::core::hostSleepSlotsAt60Hz(0), 0);
  EXPECT_EQ(corevideo::core::hostSleepSlotsAt60Hz(1'000'000'000), 60);
  EXPECT_EQ(corevideo::core::hostSleepSlotsAt60Hz(60'500'000'000), 3630);
  // A year asleep: 31'536'000 s * 60. (sleptNs * 60 alone would overflow past ~4.9 years; this must not.)
  EXPECT_EQ(corevideo::core::hostSleepSlotsAt60Hz(std::numeric_limits<std::int64_t>::max()),
            std::numeric_limits<std::int64_t>::max() / 1'000'000'000 * 60 +
                (std::numeric_limits<std::int64_t>::max() % 1'000'000'000) * 60 / 1'000'000'000);
}

#if defined(__APPLE__)

namespace {
constexpr std::int64_t kPeriodNs = 16'666'667;
}  // namespace

// The waiter's own contract with the 20 ms cap: never block longer than one
// cap per call, so a stop is noticed even though mach_wait_until cannot be
// interrupted. The bound is 25x the cap and catches the failure mode (a 10 s
// wait). Runs on its own thread: the waiter changes its caller's scheduling policy.
TEST(ProgramDeliveryClock, MachWaiterCapsEveryWait) {
  std::int64_t waitUntilMs = -1, waitIdleMs = -1;
  std::thread([&] {
    auto waiter = corevideo::core::makeMachDeliveryWaiter();
    auto t0 = std::chrono::steady_clock::now();
    waiter->waitUntil(waiter->nowNs() + 10'000'000'000);
    waitUntilMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    t0 = std::chrono::steady_clock::now();
    waiter->waitIdle();
    waitIdleMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  }).join();
  EXPECT_GE(waitUntilMs, 0);
  EXPECT_LT(waitUntilMs, 500) << "waitUntil ignored its cap: " << waitUntilMs << " ms";
  EXPECT_LT(waitIdleMs, 500) << "waitIdle ignored its cap: " << waitIdleMs << " ms";
}

// The waiter's clock is steady_clock (the render anchor's domain), and its
// host clocks are the two Mach clocks with the kernel's timebase.
TEST(ProgramDeliveryClock, MachWaiterReadsSteadyAndBothMachClocks) {
  auto waiter = corevideo::core::makeMachDeliveryWaiter();
  const std::int64_t before = corevideo::core::detail::steadyNowNs();
  const std::int64_t now = waiter->nowNs();
  const std::int64_t after = corevideo::core::detail::steadyNowNs();
  EXPECT_GE(now, before);
  EXPECT_LE(now, after);
  mach_timebase_info_data_t tb{};
  ASSERT_EQ(mach_timebase_info(&tb), KERN_SUCCESS);
  const std::uint64_t absBefore = mach_absolute_time();
  const std::uint64_t contBefore = mach_continuous_time();
  corevideo::core::HostClockSample sample;
  ASSERT_TRUE(waiter->hostClocks(sample));
  EXPECT_EQ(sample.timebase.numer, tb.numer);
  EXPECT_EQ(sample.timebase.denom, tb.denom);
  EXPECT_GE(sample.absoluteTicks, absBefore);
  EXPECT_GE(sample.continuousTicks, contBefore);
  EXPECT_GE(sample.continuousTicks, sample.absoluteTicks) << "continuous time includes time asleep";
  EXPECT_FALSE(waiter->realtimePolicyApplied()) << "nothing has waited yet";
}

// REAL-TIME (ctest label `realtime`): 60 waits to deadlines one period apart.
// Every return is at or after its deadline on steady_clock (the conversion
// rounds up and the pair is sampled steady-first), and the time-constraint
// policy was applied. A false policy result is a finding to report.
TEST(ProgramDeliveryClock, MachWaiterNeverWakesEarlyAndReportsItsPolicy) {
  std::vector<std::int64_t> earlyBy;
  bool applied = false;
  std::thread([&] {
    auto waiter = corevideo::core::makeMachDeliveryWaiter();
    std::int64_t deadline = waiter->nowNs() + kPeriodNs;
    for (int i = 0; i < 60; ++i, deadline += kPeriodNs) {
      waiter->waitUntil(deadline);
      const std::int64_t now = corevideo::core::detail::steadyNowNs();
      if (now < deadline) earlyBy.push_back(deadline - now);
    }
    applied = waiter->realtimePolicyApplied();
  }).join();
  EXPECT_TRUE(earlyBy.empty()) << earlyBy.size() << " early wakes, first by " << (earlyBy.empty() ? 0 : earlyBy[0]) << " ns";
  EXPECT_TRUE(applied) << "THREAD_TIME_CONSTRAINT_POLICY was refused";
}

// REAL-TIME (ctest label `realtime`): a wake() latched before a wait cuts it short.
TEST(ProgramDeliveryClock, MachWaiterLatchedWakeCutsTheNextWaitShort) {
  std::int64_t tookNs = -1;
  std::thread([&] {
    auto waiter = corevideo::core::makeMachDeliveryWaiter();
    waiter->wake();
    const std::int64_t t0 = waiter->nowNs();
    waiter->waitUntil(t0 + 19'000'000);
    tookNs = waiter->nowNs() - t0;
  }).join();
  EXPECT_GE(tookNs, 0);
  EXPECT_LT(tookNs, 10'000'000) << "a latched wake did not cut the wait short: " << tookNs << " ns";
}

// MEASUREMENT (run by hand): 3600 one-period waits; prints p50/p99/max lateness.
TEST(ProgramDeliveryClock, DISABLED_MachWaiterWakeLatencyReport) {
  WakeLatenessStats stats;
  bool applied = false;
  std::thread([&] {
    auto waiter = corevideo::core::makeMachDeliveryWaiter();
    std::int64_t deadline = waiter->nowNs() + kPeriodNs;
    for (int i = 0; i < 3600; ++i, deadline += kPeriodNs) {
      waiter->waitUntil(deadline);
      stats.record(waiter->nowNs() - deadline);
    }
    applied = waiter->realtimePolicyApplied();
  }).join();
  std::printf("[wake-latency] waits=%llu early=%llu p50<=%lld ns p99<=%lld ns max=%lld ns realtimePolicyApplied=%d\n",
              static_cast<unsigned long long>(stats.count()), static_cast<unsigned long long>(stats.earlyWakes()),
              static_cast<long long>(stats.percentileUpperBoundNs(0.50)),
              static_cast<long long>(stats.percentileUpperBoundNs(0.99)), static_cast<long long>(stats.maxNs()),
              applied ? 1 : 0);
  EXPECT_EQ(stats.count(), 3600u);
  EXPECT_EQ(stats.earlyWakes(), 0u);
}

// MEASUREMENT (run by hand): steady_clock against mach_absolute_time and
// mach_continuous_time every 100 ms for 10 s; prints the offsets and drift.
TEST(ProgramDeliveryClock, DISABLED_SteadyVersusHostClocksReport) {
  mach_timebase_info_data_t tb{};
  ASSERT_EQ(mach_timebase_info(&tb), KERN_SUCCESS);
  const HostTimebase timebase{tb.numer, tb.denom};
  struct Sample {
    std::int64_t steady, absolute, continuous;
  };
  std::vector<Sample> samples;
  for (int i = 0; i <= 100; ++i) {
    const std::int64_t steady = corevideo::core::detail::steadyNowNs();
    const std::uint64_t absTicks = mach_absolute_time();
    const std::uint64_t contTicks = mach_continuous_time();
    samples.push_back({steady, static_cast<std::int64_t>(corevideo::core::hostTicksToNs(absTicks, timebase)),
                       static_cast<std::int64_t>(corevideo::core::hostTicksToNs(contTicks, timebase))});
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  const Sample& a = samples.front();
  const Sample& b = samples.back();
  std::printf("[clock-report] timebase=%u/%u span_steady_ns=%lld\n", tb.numer, tb.denom,
              static_cast<long long>(b.steady - a.steady));
  std::printf("[clock-report] offset steady-absolute start=%lld ns end=%lld ns drift=%lld ns\n",
              static_cast<long long>(a.steady - a.absolute), static_cast<long long>(b.steady - b.absolute),
              static_cast<long long>((b.steady - b.absolute) - (a.steady - a.absolute)));
  std::printf("[clock-report] offset steady-continuous start=%lld ns end=%lld ns drift=%lld ns\n",
              static_cast<long long>(a.steady - a.continuous), static_cast<long long>(b.steady - b.continuous),
              static_cast<long long>((b.steady - b.continuous) - (a.steady - a.continuous)));
  std::int64_t maxJitter = 0;
  for (const auto& s : samples)
    maxJitter = std::max<std::int64_t>(maxJitter, std::abs((s.steady - s.continuous) - (a.steady - a.continuous)));
  std::printf("[clock-report] max |steady-continuous offset change| over the run=%lld ns\n",
              static_cast<long long>(maxJitter));
  EXPECT_EQ(samples.size(), 101u);
}

#endif  // __APPLE__
