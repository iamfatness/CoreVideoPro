// #1607: killing Chromium's GPU process froze a browser source while it reported
// live. The CEF host now asks CEF to repaint (Invalidate) when the page goes quiet
// and exits 9 when nothing answers. browser-host/cef/PaintLiveness.h decides when
// to ask and when to give up; these tests drive it with a fake clock at 60 fps.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "cef/PaintLiveness.h"

#include <cstdint>

using corevideo::browserhost::PaintLiveness;
using Action = PaintLiveness::Action;

namespace {

constexpr int64_t kStart = 1'000'000;  // any nonzero steady-clock time
constexpr int64_t kFrameMs = 16;       // ~60 fps begin frames

}  // namespace

// A host that has never painted is the core's 30 s first-paint rule, not this:
// no probe, no death, however long it stays silent.
TEST(BrowserPaintLiveness, NeverProbesBeforeTheFirstPaint) {
  PaintLiveness liveness;
  for (int64_t t = kStart; t < kStart + 60'000; t += kFrameMs) {
    EXPECT_EQ(liveness.onBeginFrame(t), Action::None);
  }
  EXPECT_FALSE(liveness.armed());
  EXPECT_EQ(liveness.probes(), 0u);
}

// An animating page paints every begin frame: never probed.
TEST(BrowserPaintLiveness, AnAnimatingPageIsNeverProbed) {
  PaintLiveness liveness;
  for (int64_t t = kStart; t < kStart + 60'000; t += kFrameMs) {
    EXPECT_EQ(liveness.onBeginFrame(t), Action::None);
    liveness.onPaint(t + 4);
  }
  EXPECT_EQ(liveness.probes(), 0u);
}

// A healthy static page answers every probe (Invalidate re-delivers the current
// frame), so 60 s of it is probed about every 1.5 s and never dies.
TEST(BrowserPaintLiveness, AStaticPageAnswersEveryProbeForSixtySeconds) {
  PaintLiveness liveness;
  liveness.onBeginFrame(kStart);
  liveness.onPaint(kStart + 4);  // the page's one and only change
  int probes = 0;
  bool answerNext = false;
  for (int64_t t = kStart + kFrameMs; t < kStart + 60'000; t += kFrameMs) {
    if (answerNext) {
      liveness.onPaint(t - 10);  // the probe's repaint, within the frame
      answerNext = false;
    }
    const Action action = liveness.onBeginFrame(t);
    EXPECT_NE(action, Action::Dead) << "at +" << (t - kStart) << " ms";
    if (action == Action::Probe) {
      ++probes;
      answerNext = true;
    }
  }
  EXPECT_GE(probes, 35);  // 60 s / (1.5 s idle + one frame)
  EXPECT_EQ(liveness.probes(), static_cast<uint64_t>(probes));
  EXPECT_GE(liveness.answered() + 1, liveness.probes());  // the last may still be in flight
  EXPECT_EQ(liveness.probeTimeouts(), 0u);
  EXPECT_FALSE(liveness.dead());
}

// Paints stop (the GPU process died): first probe after 1.5 s idle, repeats every
// 300 ms, dead 2 s after the first probe. The shown frame counts as stale once a
// probe has waited 500 ms.
TEST(BrowserPaintLiveness, DeadTwoSecondsAfterAnUnansweredProbe) {
  PaintLiveness liveness;
  int64_t t = kStart;
  for (; t < kStart + 1000; t += kFrameMs) {
    liveness.onBeginFrame(t);
    liveness.onPaint(t + 4);
  }
  const int64_t lastPaint = t - kFrameMs + 4;
  int64_t firstProbe = 0;
  int64_t deadAt = 0;
  int probes = 0;
  for (; t < kStart + 10'000 && deadAt == 0; t += kFrameMs) {
    const Action action = liveness.onBeginFrame(t);
    if (action == Action::Probe) {
      if (firstProbe == 0) firstProbe = t;
      ++probes;
    }
    if (action == Action::Dead) deadAt = t;
    if (firstProbe != 0 && deadAt == 0) {
      EXPECT_EQ(liveness.stale(t), t - firstProbe >= PaintLiveness::kStaleAfterProbeMs);
    }
  }
  ASSERT_NE(firstProbe, 0);
  ASSERT_NE(deadAt, 0);
  EXPECT_GE(firstProbe - lastPaint, PaintLiveness::kIdleBeforeProbeMs);
  EXPECT_LT(firstProbe - lastPaint, PaintLiveness::kIdleBeforeProbeMs + 2 * kFrameMs);
  EXPECT_GE(deadAt - firstProbe, PaintLiveness::kDeadAfterFirstProbeMs);
  EXPECT_LT(deadAt - firstProbe, PaintLiveness::kDeadAfterFirstProbeMs + 2 * kFrameMs);
  // 1 first probe + a repeat every 300 ms until 2 s: 7 in all.
  EXPECT_EQ(probes, 7);
  EXPECT_EQ(liveness.probeTimeouts(), 6u);
  EXPECT_TRUE(liveness.dead());
}

// A late answer still saves it: a paint 1.9 s into probing ends the round.
TEST(BrowserPaintLiveness, ALateAnswerEndsTheRound) {
  PaintLiveness liveness;
  liveness.onBeginFrame(kStart);
  liveness.onPaint(kStart);
  int64_t firstProbe = 0;
  for (int64_t t = kStart + kFrameMs; t < kStart + 20'000; t += kFrameMs) {
    const Action action = liveness.onBeginFrame(t);
    ASSERT_NE(action, Action::Dead) << "at +" << (t - kStart) << " ms";
    if (action == Action::Probe && firstProbe == 0) firstProbe = t;
    if (firstProbe != 0 && t - firstProbe >= 1900) {
      liveness.onPaint(t);
      break;
    }
  }
  EXPECT_FALSE(liveness.probing());
  EXPECT_FALSE(liveness.stale(kStart + 30'000));
  EXPECT_EQ(liveness.answered(), 1u);
  EXPECT_GE(liveness.slowestAnswerMs(), 1900);
}

// A gap between begin frames (a UI thread stall, or the core's render loop
// pausing its doorbell) is not evidence: the timers start over from it.
TEST(BrowserPaintLiveness, AUiStallResetsTheTimers) {
  PaintLiveness liveness;
  liveness.onBeginFrame(kStart);
  liveness.onPaint(kStart);
  // Probing has started and run 1.5 s unanswered...
  int64_t t = kStart + kFrameMs;
  int64_t firstProbe = 0;
  for (; t < kStart + 10'000; t += kFrameMs) {
    if (liveness.onBeginFrame(t) == Action::Probe && firstProbe == 0) firstProbe = t;
    if (firstProbe != 0 && t - firstProbe >= 1500) break;
  }
  ASSERT_TRUE(liveness.probing());
  // ...then the UI thread stalls for 3 s (more than the 2 s death window).
  t += 3000;
  EXPECT_EQ(liveness.onBeginFrame(t), Action::None);
  EXPECT_FALSE(liveness.probing());
  EXPECT_EQ(liveness.stalls(), 1u);
  // Timers start over: the next probe only after a fresh 1.5 s idle.
  const int64_t resumed = t;
  int64_t nextProbe = 0;
  for (t += kFrameMs; t < resumed + 5000 && nextProbe == 0; t += kFrameMs) {
    const Action action = liveness.onBeginFrame(t);
    EXPECT_NE(action, Action::Dead);
    if (action == Action::Probe) nextProbe = t;
  }
  EXPECT_GE(nextProbe - resumed, PaintLiveness::kIdleBeforeProbeMs);
}

// A relaunched GPU process (OnBeforeChildProcessLaunch sees a second
// --type=gpu-process) probes at the very next begin frame, even on an animating
// page whose last paint was a frame ago, so a lost GPU process is found in ~2 s.
TEST(BrowserPaintLiveness, TheGpuRelaunchHintProbesImmediately) {
  PaintLiveness liveness;
  int64_t t = kStart;
  for (; t < kStart + 1000; t += kFrameMs) {
    liveness.onBeginFrame(t);
    liveness.onPaint(t + 4);
  }
  liveness.onGpuRelaunch();
  const int64_t hinted = t;
  EXPECT_EQ(liveness.onBeginFrame(t), Action::Probe);
  EXPECT_EQ(liveness.hinted(), 1u);
  int64_t deadAt = 0;
  for (t += kFrameMs; t < hinted + 5000 && deadAt == 0; t += kFrameMs) {
    if (liveness.onBeginFrame(t) == Action::Dead) deadAt = t;
  }
  ASSERT_NE(deadAt, 0);
  EXPECT_LT(deadAt - hinted, PaintLiveness::kDeadAfterFirstProbeMs + 2 * kFrameMs);
}

// The hint on a GPU relaunch that heals (paints come back) is just one answered probe.
TEST(BrowserPaintLiveness, AnAnsweredHintIsHarmless) {
  PaintLiveness liveness;
  liveness.onBeginFrame(kStart);
  liveness.onPaint(kStart + 4);
  liveness.onGpuRelaunch();
  EXPECT_EQ(liveness.onBeginFrame(kStart + kFrameMs), Action::Probe);
  liveness.onPaint(kStart + kFrameMs + 6);
  EXPECT_FALSE(liveness.probing());
  for (int64_t t = kStart + 2 * kFrameMs; t < kStart + 1000; t += kFrameMs) {
    EXPECT_EQ(liveness.onBeginFrame(t), Action::None);
    liveness.onPaint(t + 4);
  }
  EXPECT_EQ(liveness.answered(), 1u);
}
