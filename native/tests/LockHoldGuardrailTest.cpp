#include "core/CompositorPassStatsFormat.h"
#include "core/LockHoldGuardrail.h"
#include "core/RenderTickPhases.h"
#include "modules/EngineMutexGuardrail.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

using corevideo::core::LockHoldGuardrail;
using corevideo::core::ScopedLockHoldTimer;

// Phase 2 increment 6: the coreMutex hold-duration guardrail. Semantics under
// test: per-site telemetry counters, the sub-ms default budget, sanctioned
// long-hold budgets, and the rate-capped warning (never a hard failure by
// default — strict mode is opt-in via COREVIDEO_LOCK_GUARDRAIL_STRICT).

TEST(LockHoldGuardrail, UnderBudgetHoldCountsButNeverWarns) {
  LockHoldGuardrail::resetForTest();

  EXPECT_FALSE(LockHoldGuardrail::recordHold("test.under", 500, LockHoldGuardrail::kDefaultBudgetUs));
  EXPECT_FALSE(LockHoldGuardrail::recordHold("test.under", 999, LockHoldGuardrail::kDefaultBudgetUs));

  const auto stats = LockHoldGuardrail::statsForSite("test.under");
  EXPECT_EQ(stats.holds, 2u);
  EXPECT_EQ(stats.overBudget, 0u);
  EXPECT_EQ(stats.warningsLogged, 0u);
  EXPECT_EQ(stats.worstHeldUs, 999);
}

TEST(LockHoldGuardrail, OverBudgetHoldCountsAndRateCapsWarnings) {
  LockHoldGuardrail::resetForTest();

  // A burst of over-budget holds inside one second must log at most a couple of
  // warnings (first occurrence + at most one per second), never one per hold.
  for (int i = 0; i < 200; ++i) {
    EXPECT_TRUE(LockHoldGuardrail::recordHold("test.over", 5'000, LockHoldGuardrail::kDefaultBudgetUs));
  }

  const auto stats = LockHoldGuardrail::statsForSite("test.over");
  EXPECT_EQ(stats.holds, 200u);
  EXPECT_EQ(stats.overBudget, 200u);
  EXPECT_GE(stats.warningsLogged, 1u);
  EXPECT_LE(stats.warningsLogged, 3u);  // rate cap: not one warning per hold
  EXPECT_EQ(stats.worstHeldUs, 5'000);
}

TEST(LockHoldGuardrail, OnlyRenderWorkRetainsTheLongerSanctionedBudget) {
  LockHoldGuardrail::resetForTest();

  // Projection/serialization moved off-lock; command capture no longer gets
  // the former 50ms exemption. Render work retains its explicit GPU budget.
  EXPECT_TRUE(LockHoldGuardrail::recordHold("test.cmd", 5'000, LockHoldGuardrail::kDefaultBudgetUs));
  EXPECT_TRUE(
      LockHoldGuardrail::recordHold("test.cmd", 5'000, LockHoldGuardrail::kCommandHandleBudgetUs));
  EXPECT_TRUE(LockHoldGuardrail::recordHold("test.pump", 2'000, LockHoldGuardrail::kFramePumpBudgetUs));
  EXPECT_FALSE(LockHoldGuardrail::recordHold("test.render", 5'000, LockHoldGuardrail::kRenderTickBudgetUs));
  EXPECT_TRUE(LockHoldGuardrail::recordHold("test.render", 9'000, LockHoldGuardrail::kRenderTickBudgetUs));
}

TEST(LockHoldGuardrail, SitesAreTrackedIndependently) {
  LockHoldGuardrail::resetForTest();

  (void)LockHoldGuardrail::recordHold("test.a", 10, LockHoldGuardrail::kDefaultBudgetUs);
  (void)LockHoldGuardrail::recordHold("test.b", 2'000, LockHoldGuardrail::kDefaultBudgetUs);

  EXPECT_EQ(LockHoldGuardrail::statsForSite("test.a").overBudget, 0u);
  EXPECT_EQ(LockHoldGuardrail::statsForSite("test.b").overBudget, 1u);
  EXPECT_EQ(LockHoldGuardrail::statsForSite("test.unknown").holds, 0u);
}

TEST(LockHoldGuardrail, ScopedTimerMeasuresRealHoldDuration) {
  LockHoldGuardrail::resetForTest();

  {
    ScopedLockHoldTimer timer("test.scoped", LockHoldGuardrail::kDefaultBudgetUs);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  const auto stats = LockHoldGuardrail::statsForSite("test.scoped");
  EXPECT_EQ(stats.holds, 1u);
  EXPECT_EQ(stats.overBudget, 1u);  // 5ms sleep > 1ms budget
  EXPECT_GE(stats.worstHeldUs, 4'000);
}

// #1056: an over-budget hold that carries a detail (the render tick's phase
// breakdown) logs WHERE the time went, on every over-budget hold up to one
// per second, and never formats the detail for an in-budget hold.
namespace {
class CountingDetail final : public corevideo::core::LockHoldDetail {
 public:
  std::string describe(long long heldUs) const override {
    ++calls;
    return "phases_us=[program=" + std::to_string(heldUs) + "]";
  }
  mutable int calls = 0;
};
}  // namespace

TEST(LockHoldGuardrail, OverBudgetHoldWithDetailRecordsItsAttribution) {
  LockHoldGuardrail::resetForTest();
  CountingDetail detail;

  EXPECT_FALSE(LockHoldGuardrail::recordHold("test.detail", 7'000, LockHoldGuardrail::kRenderTickBudgetUs, &detail));
  EXPECT_EQ(detail.calls, 0) << "an in-budget hold must not format its detail";
  EXPECT_EQ(LockHoldGuardrail::statsForSite("test.detail").attributionsLogged, 0u);

  EXPECT_TRUE(LockHoldGuardrail::recordHold("test.detail", 15'127, LockHoldGuardrail::kRenderTickBudgetUs, &detail));
  const auto stats = LockHoldGuardrail::statsForSite("test.detail");
  EXPECT_EQ(stats.attributionsLogged, 1u);
  EXPECT_NE(stats.lastAttribution.find("program=15127"), std::string::npos) << stats.lastAttribution;
  EXPECT_NE(stats.lastAttribution.find("held_us=15127"), std::string::npos) << stats.lastAttribution;
}

TEST(LockHoldGuardrail, AttributionIsRateCappedPerSecondNotPerMinute) {
  LockHoldGuardrail::resetForTest();
  CountingDetail detail;
  for (int i = 0; i < 200; ++i)
    (void)LockHoldGuardrail::recordHold("test.burst", 9'000, LockHoldGuardrail::kRenderTickBudgetUs, &detail);
  const auto stats = LockHoldGuardrail::statsForSite("test.burst");
  EXPECT_GE(stats.attributionsLogged, 1u);
  EXPECT_LE(stats.attributionsLogged, 2u) << "a burst inside one second logs one attribution, not one per hold";
  EXPECT_LE(detail.calls, 3) << "suppressed holds must not pay for formatting";
}

TEST(RenderTickPhases, DescribesEveryPhaseItsEngineWaitAndTheUnattributedRest) {
  using corevideo::core::RenderTickPhases;
  using Phase = RenderTickPhases::Phase;
  RenderTickPhases phases;
  const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(10);
  phases.begin(t0);
  phases.setSlot(172717);
  phases.setOutsideHold(/*preReadNs=*/400'000, /*preReadEngineWaitNs=*/300'000, /*lockWaitNs=*/2'000'000);
  phases.mark(Phase::R1Poll, t0 + std::chrono::microseconds(100));
  phases.mark(Phase::R2Decoded, t0 + std::chrono::microseconds(3'100));
  phases.addEngineWait(Phase::R2Decoded, 2'500'000);
  phases.mark(Phase::Program, t0 + std::chrono::microseconds(12'100));
  EXPECT_TRUE(phases.visited(Phase::R2Decoded));
  EXPECT_FALSE(phases.visited(Phase::R5CpuArrival));
  EXPECT_EQ(phases.attributedNs(), 12'100'000);
  EXPECT_EQ(phases.frameGroupEngineWaitNs(), 2'500'000);

  const auto text = phases.describe(15'127);
  EXPECT_NE(text.find("slot=172717"), std::string::npos) << text;
  EXPECT_NE(text.find("r1-poll=100/wait=0"), std::string::npos) << text;
  EXPECT_NE(text.find("r2-decoded=3000/wait=2500"), std::string::npos) << text;
  EXPECT_NE(text.find("program=9000"), std::string::npos) << text;
  EXPECT_NE(text.find("other_us=3027"), std::string::npos) << text;
  EXPECT_NE(text.find("frame_group_engine_wait_us=2500"), std::string::npos) << text;
  EXPECT_NE(text.find("pre-read=400 pre-read-engine-wait=300 lock-wait=2000"), std::string::npos) << text;
  EXPECT_EQ(text.find("setup="), std::string::npos) << "an empty phase is omitted: " << text;

  // begin() starts a fresh tick.
  phases.begin(t0);
  EXPECT_EQ(phases.attributedNs(), 0);
  EXPECT_FALSE(phases.visited(Phase::R2Decoded));
}

// #1669: the source-readiness wait inside the compositor is its own phase, so a
// long `program` can no longer hide a blocking wait on a capture arrival.
TEST(RenderTickPhases, ProgramReadyWaitIsReportedApartFromCompose) {
  using corevideo::core::RenderTickPhases;
  using Phase = RenderTickPhases::Phase;
  RenderTickPhases phases;
  const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(10);
  phases.begin(t0);
  phases.mark(Phase::Plan, t0 + std::chrono::microseconds(200));
  phases.mark(Phase::Program, t0 + std::chrono::microseconds(250));           // render() up to the wait
  phases.mark(Phase::ProgramReadyWait, t0 + std::chrono::microseconds(1'750)); // the capped wait
  phases.mark(Phase::Program, t0 + std::chrono::microseconds(3'750));         // compose + delivery
  EXPECT_EQ(phases.phaseNs(Phase::ProgramReadyWait), 1'500'000);
  EXPECT_EQ(phases.phaseNs(Phase::Program), 2'050'000);
  const auto text = phases.describe(3'750);
  EXPECT_NE(text.find("program-ready-wait=1500"), std::string::npos) << text;
  EXPECT_NE(text.find(" program=2050"), std::string::npos) << text;
}

TEST(RenderTickPhases, MarksOnlyReachTheInstanceInstalledOnThisThread) {
  using corevideo::core::RenderTickPhases;
  RenderTickPhases phases;
  phases.begin();
  RenderTickPhases::markCurrent(RenderTickPhases::Phase::Program);  // nothing installed
  EXPECT_FALSE(phases.visited(RenderTickPhases::Phase::Program));
  {
    RenderTickPhases::Scope scope(phases);
    std::thread other([] { RenderTickPhases::markCurrent(RenderTickPhases::Phase::Emit); });
    other.join();
    RenderTickPhases::markCurrent(RenderTickPhases::Phase::Program);
  }
  EXPECT_TRUE(phases.visited(RenderTickPhases::Phase::Program));
  EXPECT_FALSE(phases.visited(RenderTickPhases::Phase::Emit)) << "another thread must not mark this tick";
  EXPECT_EQ(RenderTickPhases::current(), nullptr);
}

// #1056: the engine mutex reports how long THIS thread waited for it, so a
// frame-group call's time splits into wait (contention) and body.
TEST(EngineMutexGuardrail, ContendedLockAccumulatesThisThreadsWait) {
  corevideo::modules::EngineMutex mutex;
  std::atomic<bool> held{false};
  std::thread owner([&] {
    std::lock_guard<corevideo::modules::EngineMutex> lock(mutex);
    held = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  });
  while (!held.load()) std::this_thread::yield();
  const auto before = corevideo::modules::EngineMutexGuardrail::threadWaitNs();
  { std::lock_guard<corevideo::modules::EngineMutex> lock(mutex); }
  const auto waited = corevideo::modules::EngineMutexGuardrail::threadWaitNs() - before;
  owner.join();
  EXPECT_GE(waited, 10'000'000) << "waited " << waited << " ns behind a 20 ms holder";

  const auto uncontended = corevideo::modules::EngineMutexGuardrail::threadWaitNs();
  { std::lock_guard<corevideo::modules::EngineMutex> lock(mutex); }
  EXPECT_EQ(corevideo::modules::EngineMutexGuardrail::threadWaitNs(), uncontended)
      << "an uncontended acquisition waits for nothing";
}

// #1056 review: a late tick whose HOLD stayed in budget (the pre-read blocked
// on the engine mutex, or a long coreMutex wait) is attributed too.
TEST(RenderTickPhases, LateTickWithAnInBudgetHoldStillNeedsAttribution) {
  using corevideo::core::RenderTickPhases;
  constexpr std::int64_t kBudget = 8'000'000, kPeriod = 16'666'667;
  const auto reason = [&](std::int64_t tick, std::int64_t hold, bool missed) {
    const char* r = RenderTickPhases::frameAttributionReason(tick, hold, kBudget, kPeriod, missed);
    return std::string(r ? r : "none");
  };
  // 10 ms pre-read engine wait + 3 ms hold + 5 ms lock wait: over the period.
  EXPECT_EQ(reason(18'000'000, 3'000'000, false), "over-frame-period");
  EXPECT_EQ(reason(9'000'000, 3'000'000, true), "deadline-miss");
  EXPECT_EQ(reason(9'000'000, 3'000'000, false), "none") << "an on-time tick is not attributed";
  EXPECT_EQ(reason(20'000'000, 9'000'000, true), "none")
      << "an over-budget hold is already attributed by the hold guardrail";
}

TEST(LockHoldGuardrail, LateTickAttributionNamesItsReasonAndIsRateCapped) {
  LockHoldGuardrail::resetForTest();
  corevideo::core::RenderTickPhases phases;
  phases.begin();
  phases.setOutsideHold(11'000'000, 10'000'000, 1'000'000);
  EXPECT_TRUE(LockHoldGuardrail::recordLateTick("test.late", "over-frame-period", 18'000, 3'000, 16'666, phases));
  for (int i = 0; i < 50; ++i)
    (void)LockHoldGuardrail::recordLateTick("test.late", "over-frame-period", 18'000, 3'000, 16'666, phases);
  const auto stats = LockHoldGuardrail::statsForSite("test.late");
  EXPECT_EQ(stats.overBudget, 51u);
  EXPECT_LE(stats.attributionsLogged, 2u);
  EXPECT_NE(stats.lastAttribution.find("reason=over-frame-period"), std::string::npos) << stats.lastAttribution;
  EXPECT_NE(stats.lastAttribution.find("tick_us=18000"), std::string::npos) << stats.lastAttribution;
  EXPECT_NE(stats.lastAttribution.find("pre-read-engine-wait=10000"), std::string::npos) << stats.lastAttribution;
}

// Task 9 (mac monitor-lock study §3): the monitors phase is split by a SEPARATE
// detail set, so `monitors` itself is unchanged. A tick that never records a
// detail must format exactly as before: Windows never records one, and its
// attribution lines stay byte-identical.
TEST(RenderTickPhases, ATickWithNoMonitorDetailFormatsExactlyAsBefore) {
  using corevideo::core::RenderTickPhases;
  using Phase = RenderTickPhases::Phase;
  RenderTickPhases phases;
  const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(10);
  phases.begin(t0);
  phases.setSlot(42);
  phases.setOutsideHold(1'000, 0, 3'000);
  phases.mark(Phase::Program, t0 + std::chrono::microseconds(700));
  phases.mark(Phase::Monitors, t0 + std::chrono::microseconds(8'700));
  EXPECT_EQ(phases.describe(9'000),
            "slot=42 phases_us=[program=700 monitors=8000] other_us=300 frame_group_engine_wait_us=0 "
            "outside_hold_us=[pre-read=1 pre-read-engine-wait=0 lock-wait=3]");
}

TEST(RenderTickPhases, MonitorDetailNamesEachTimerAndEachPassesAdapterCost) {
  using corevideo::core::RenderTickPhases;
  using Phase = RenderTickPhases::Phase;
  using Detail = RenderTickPhases::MonitorDetail;
  using Pass = RenderTickPhases::MonitorPass;
  RenderTickPhases phases;
  const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(10);
  phases.begin(t0);
  phases.setSlot(7);
  phases.mark(Phase::Monitors, t0 + std::chrono::microseconds(8'000));
  phases.addMonitorDetail(Detail::MvPlan, 120'000);
  phases.addMonitorDetail(Detail::MvRender, 5'200'000);
  phases.addMonitorDetail(Detail::PvRender, 700'000);
  phases.addMonitorDetail(Detail::Upload, 300'000, Pass::Program);
  phases.addMonitorDetail(Detail::UploadCount, 1, Pass::Program);
  // Two uploads in the multiview pass accumulate.
  phases.addMonitorDetail(Detail::Upload, 2'000'000, Pass::Multiview);
  phases.addMonitorDetail(Detail::Upload, 2'100'000, Pass::Multiview);
  phases.addMonitorDetail(Detail::UploadCount, 1, Pass::Multiview);
  phases.addMonitorDetail(Detail::UploadCount, 1, Pass::Multiview);
  phases.addMonitorDetail(Detail::GpuWait, 800'000, Pass::Multiview);
  phases.addMonitorDetail(Detail::Encode, 250'000, Pass::Multiview);
  phases.addMonitorDetail(Detail::InflightWait, 400, Pass::Preview);  // under 1 us: omitted
  phases.addMonitorDetail(Detail::Sheet, 0);                          // zero: omitted

  const auto text = phases.describe(8'000);
  const std::string expectedTail =
      " monitor_detail_us=[mv-plan=120 mv-render=5200 pv-render=700"
      " program.upload=300 program.upload-count=1"
      " mv.upload=4100 mv.upload-count=2 mv.gpu-wait=800 mv.encode=250]";
  ASSERT_GE(text.size(), expectedTail.size()) << text;
  EXPECT_EQ(text.substr(text.size() - expectedTail.size()), expectedTail) << text;
  EXPECT_NE(text.find("phases_us=[monitors=8000]"), std::string::npos) << "monitors itself is not split: " << text;
  EXPECT_EQ(phases.monitorDetail(Detail::UploadCount, Pass::Multiview), 2);

  // begin() starts a fresh tick with no detail.
  phases.begin(t0);
  EXPECT_EQ(phases.describe(0).find("monitor_detail_us"), std::string::npos);
}

TEST(RenderTickPhases, OnlyAnUploadCountStillPrintsTheDetail) {
  using corevideo::core::RenderTickPhases;
  RenderTickPhases phases;
  phases.begin();
  phases.addMonitorDetail(RenderTickPhases::MonitorDetail::UploadCount, 3, RenderTickPhases::MonitorPass::Preview);
  const auto text = phases.describe(0);
  EXPECT_NE(text.find(" monitor_detail_us=[pv.upload-count=3]"), std::string::npos) << text;
}

TEST(RenderTickPhases, MonitorDetailOnlyReachesTheInstanceInstalledOnThisThread) {
  using corevideo::core::RenderTickPhases;
  using Detail = RenderTickPhases::MonitorDetail;
  using Pass = RenderTickPhases::MonitorPass;
  RenderTickPhases phases;
  phases.begin();
  EXPECT_FALSE(RenderTickPhases::recordingMonitorDetail());
  RenderTickPhases::addMonitorDetailCurrent(Detail::GpuWait, 5'000'000, Pass::Multiview);  // nothing installed
  EXPECT_EQ(phases.monitorDetail(Detail::GpuWait, Pass::Multiview), 0);
  {
    RenderTickPhases::Scope scope(phases);
    EXPECT_TRUE(RenderTickPhases::recordingMonitorDetail());
    std::thread other([] {
      RenderTickPhases::addMonitorDetailCurrent(RenderTickPhases::MonitorDetail::Encode, 9'000'000,
                                                RenderTickPhases::MonitorPass::Preview);
    });
    other.join();
    RenderTickPhases::addMonitorDetailCurrent(Detail::GpuWait, 5'000'000, Pass::Multiview);
  }
  EXPECT_EQ(phases.monitorDetail(Detail::GpuWait, Pass::Multiview), 5'000'000);
  EXPECT_EQ(phases.monitorDetail(Detail::Encode, Pass::Preview), 0) << "another thread must not record";
}

// The `[render] stages` line gains GPU time and per-pass uploads only when the
// compositor reports them (Metal). D3D11 reports nothing and the line is unchanged.
TEST(CompositorPassStatsFormat, AnUnreportingCompositorAddsNothing) {
  corevideo::modules::CompositorSourceTexStats now, last;
  now.cachedUploads = 900;
  char buffer[256] = "sentinel";
  corevideo::core::formatCompositorPassStatsSuffix(buffer, sizeof(buffer), now, last);
  EXPECT_STREQ(buffer, "");
}

TEST(CompositorPassStatsFormat, ReportsWindowAverageGpuTimeAndPerPassUploads) {
  corevideo::modules::CompositorSourceTexStats last, now;
  last.passTimingsReported = now.passTimingsReported = true;
  last.uploadsByPass = {100, 700, 10, 0};
  now.uploadsByPass = {130, 1600, 22, 4};
  last.gpuProgramNs = 1'000'000;
  last.gpuProgramBuffers = 10;
  now.gpuProgramNs = 1'000'000 + 120 * 650'000;  // 120 buffers at 0.65 ms
  now.gpuProgramBuffers = 130;
  last.gpuMultiviewNs = 0;
  now.gpuMultiviewNs = 60 * 2'500'000;  // 60 buffers at 2.5 ms
  now.gpuMultiviewBuffers = 60;
  char buffer[256];
  corevideo::core::formatCompositorPassStatsSuffix(buffer, sizeof(buffer), now, last);
  EXPECT_STREQ(buffer, " gpu-program=0.65 gpu-mv=2.50 uploads[program=30 mv=900 pv=12 sheet=4]");
}

TEST(CompositorPassStatsFormat, AWindowWithNoCompletedBufferReadsZeroNotNan) {
  corevideo::modules::CompositorSourceTexStats last, now;
  last.passTimingsReported = now.passTimingsReported = true;
  char buffer[256];
  corevideo::core::formatCompositorPassStatsSuffix(buffer, sizeof(buffer), now, last);
  EXPECT_STREQ(buffer, " gpu-program=0.00 gpu-mv=0.00 uploads[program=0 mv=0 pv=0 sheet=0]");
}
