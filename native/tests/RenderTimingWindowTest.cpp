// The Studio footer's RENDER cell (docs/reference/studio-status-strip.md): the core summarises the display ticks of about
// the last second as a p95 against the frame budget, with the deadline misses in that second. The render worker records
// one sample per tick with coreMutex released; snapshot assembly reads them off-lock.

#include "core/MediaCore.h"
#include "core/RenderTimingWindow.h"
#include "modules/Interfaces.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <thread>

namespace {
using corevideo::core::RenderTimingWindow;
constexpr std::int64_t kMs = 1'000'000;
}  // namespace

TEST(RenderTimingWindow, EmptyWindowHasNoSamples) {
  RenderTimingWindow window;
  const auto summary = window.summarize(10'000 * kMs);
  EXPECT_EQ(summary.samples, 0);
  EXPECT_EQ(summary.p95TickNs, 0);
  EXPECT_EQ(summary.deadlineMisses, 0);
  EXPECT_EQ(summary.windowNs, RenderTimingWindow::kDefaultWindowNs);
}

TEST(RenderTimingWindow, P95IsTheNearestRankOverTheLastSecond) {
  RenderTimingWindow window;
  // 60 ticks in the last second: 57 at 9 ms, then 3 slow ones (12, 14, 15 ms).
  const std::int64_t now = 50'000 * kMs;
  for (int i = 0; i < 57; ++i) window.record(now - (999 - i * 16) * kMs, 9 * kMs, 0);
  window.record(now - 30 * kMs, 12 * kMs, 0);
  window.record(now - 20 * kMs, 14 * kMs, 1);
  window.record(now - 10 * kMs, 15 * kMs, 2);
  const auto summary = window.summarize(now);
  EXPECT_EQ(summary.samples, 60);
  // rank = ceil(0.95 * 60) = 57: the 57th smallest is still 9 ms, so two slow ticks in 60 do not move the p95...
  EXPECT_EQ(summary.p95TickNs, 9 * kMs);
  EXPECT_EQ(summary.maxTickNs, 15 * kMs);
  EXPECT_EQ(summary.deadlineMisses, 3);

  // ...but a fourth does.
  window.record(now - 5 * kMs, 16 * kMs, 0);
  EXPECT_EQ(window.summarize(now).p95TickNs, 12 * kMs);
}

TEST(RenderTimingWindow, TicksOlderThanTheWindowDropOutAndRecoveryClears) {
  RenderTimingWindow window;
  const std::int64_t start = 1'000 * kMs;
  for (int i = 0; i < 60; ++i) window.record(start + i * 16 * kMs, 15 * kMs, 1);  // a bad second
  EXPECT_EQ(window.summarize(start + 60 * 16 * kMs).p95TickNs, 15 * kMs);
  EXPECT_EQ(window.summarize(start + 60 * 16 * kMs).deadlineMisses, 60);

  const std::int64_t later = start + 3'000 * kMs;
  for (int i = 0; i < 60; ++i) window.record(later + i * 16 * kMs, 6 * kMs, 0);  // recovered
  const auto summary = window.summarize(later + 60 * 16 * kMs);
  EXPECT_EQ(summary.samples, 60);
  EXPECT_EQ(summary.p95TickNs, 6 * kMs);
  EXPECT_EQ(summary.deadlineMisses, 0);
}

TEST(RenderTimingWindow, TheRingBoundsMemoryAndKeepsTheNewest) {
  RenderTimingWindow window;
  const std::int64_t now = 9'000 * kMs;
  const auto total = static_cast<int>(RenderTimingWindow::kCapacity) + 100;
  for (int i = 0; i < total; ++i) window.record(now - 900 * kMs + i * 1'000, i < 100 ? 40 * kMs : 5 * kMs, 0);
  const auto summary = window.summarize(now);
  EXPECT_EQ(summary.samples, static_cast<std::int64_t>(RenderTimingWindow::kCapacity));
  EXPECT_EQ(summary.maxTickNs, 5 * kMs);  // the 100 oldest (40 ms) were overwritten
}

TEST(RenderTimingWindow, AReaderRacingTheWriterNeverSeesATornSample) {
  RenderTimingWindow window;
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    std::int64_t t = 0;
    while (!stop.load(std::memory_order_relaxed)) {
      t += kMs;
      window.record(t, (t / kMs) % 2 == 0 ? 4 * kMs : 8 * kMs, 0);
    }
  });
  for (int i = 0; i < 2'000; ++i) {
    const auto summary = window.summarize(std::numeric_limits<std::int64_t>::max() / 2, std::numeric_limits<std::int64_t>::max() / 2);
    if (summary.samples > 0) {
      EXPECT_TRUE(summary.p95TickNs == 4 * kMs || summary.p95TickNs == 8 * kMs);
      EXPECT_LE(summary.maxTickNs, 8 * kMs);
    }
  }
  stop = true;
  writer.join();
}

TEST(RenderTimingWindow, TheSnapshotCarriesRenderTimingAgainstTheFrameBudget) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  core.reportRenderTickTiming(9 * kMs, 0);
  core.reportRenderTickTiming(11 * kMs, 1);
  const auto state = core.sessionState();
  const auto* timing = state.get("renderTiming");
  ASSERT_NE(timing, nullptr);
  EXPECT_EQ(timing->getNumber("samples"), 2.0);
  EXPECT_NEAR(timing->getNumber("tickP95Ms"), 11.0, 1e-9);
  EXPECT_NEAR(timing->getNumber("tickMaxMs"), 11.0, 1e-9);
  EXPECT_EQ(timing->getNumber("deadlineMisses"), 1.0);
  EXPECT_EQ(timing->getNumber("windowMs"), 1000.0);
  const auto* profile = state.get("outputProfile");
  ASSERT_NE(profile, nullptr);
  EXPECT_NEAR(timing->getNumber("budgetMs"), 1000.0 / profile->getNumber("fps"), 1e-9);
}
