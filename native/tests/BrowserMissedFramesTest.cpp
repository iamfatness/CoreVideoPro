// #1609: an animating browser page whose frame Chromium skipped was answered
// NoChange by the host and counted as a harmless hold. modules/BrowserMissedFrames.h
// decides, when a gap closes, whether its NoChange ticks were missed frames (Late)
// or the page stopping (Held). The core and the CEF host both run it.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/BrowserMissedFrames.h"

#include <cstdint>
#include <string>

using corevideo::modules::browserring::MissedFrames;
using corevideo::modules::browserring::MissedFramesVerdict;
using corevideo::modules::browserring::PageTick;

namespace {

struct Totals {
  int64_t held = 0;
  int64_t late = 0;
  int64_t missed = 0;
  void add(const MissedFramesVerdict& v) {
    held += v.held;
    late += v.late;
    missed += v.missed;
  }
};

// Plays a pattern: P = painted, H = no change, L = no answer.
Totals play(MissedFrames& frames, const std::string& pattern) {
  Totals totals;
  for (const char c : pattern) {
    const PageTick tick = c == 'P' ? PageTick::Painted : c == 'H' ? PageTick::NoChange : PageTick::NoAnswer;
    totals.add(frames.onTick(tick));
  }
  return totals;
}

std::string repeat(char c, int n) { return std::string(static_cast<std::size_t>(n), c); }

}  // namespace

// The #1609 defect: an animating page, one frame Chromium never painted, then the
// page paints again. Late (and Missed), not Held.
TEST(BrowserMissedFrames, AnimatingPageSkippedFrameCountsLate) {
  MissedFrames frames;
  const Totals t = play(frames, repeat('P', 60) + "H" + repeat('P', 60));
  EXPECT_EQ(t.held, 0);
  EXPECT_EQ(t.late, 1);
  EXPECT_EQ(t.missed, 1);
}

// The verdict is held back while the gap is open: nothing counts on the NoChange
// tick itself, everything counts when the paint closes the gap.
TEST(BrowserMissedFrames, GapIsDecidedWhenItCloses) {
  MissedFrames frames;
  play(frames, repeat('P', MissedFrames::kAnimatingTicks));
  const MissedFramesVerdict onGap = frames.onTick(PageTick::NoChange);
  EXPECT_EQ(onGap.held + onGap.late, 0);
  EXPECT_TRUE(frames.inGap());
  EXPECT_EQ(frames.pendingHeld(), 1);
  const MissedFramesVerdict onClose = frames.onTick(PageTick::Painted);
  EXPECT_EQ(onClose.late, 1);
  EXPECT_EQ(onClose.missed, 1);
  EXPECT_FALSE(frames.inGap());
}

// A static page (it painted once, then nothing changes) is Held on every tick, at
// once, never Late.
TEST(BrowserMissedFrames, StaticPageIsHeld) {
  MissedFrames frames;
  const Totals t = play(frames, "P" + repeat('H', 600));
  EXPECT_EQ(t.held, 600);
  EXPECT_EQ(t.late, 0);
  EXPECT_EQ(t.missed, 0);
}

// An animation that ends: the first no-paint ticks are pending, then the gap runs
// past kMaxGapTicks and every one of them counts Held. No false Late at all.
TEST(BrowserMissedFrames, AnimationThatEndsCountsNoLate) {
  MissedFrames frames;
  const Totals t = play(frames, repeat('P', 120) + repeat('H', 600));
  EXPECT_EQ(t.held, 600);
  EXPECT_EQ(t.late, 0);
  EXPECT_EQ(t.missed, 0);
  EXPECT_FALSE(frames.inGap());
  EXPECT_EQ(frames.pendingHeld(), 0);
}

// The boundary: kMaxGapTicks NoChange ticks then a paint = missed frames; one more
// tick = the animation ended (and a paint after it is a new change, not a miss).
TEST(BrowserMissedFrames, GapLongerThanTheLimitIsTheAnimationEnding) {
  MissedFrames atLimit;
  const Totals a = play(atLimit, repeat('P', 30) + repeat('H', MissedFrames::kMaxGapTicks) + "P");
  EXPECT_EQ(a.late, MissedFrames::kMaxGapTicks);
  EXPECT_EQ(a.held, 0);

  MissedFrames pastLimit;
  const Totals b = play(pastLimit, repeat('P', 30) + repeat('H', MissedFrames::kMaxGapTicks + 1) + "P");
  EXPECT_EQ(b.late, 0);
  EXPECT_EQ(b.held, MissedFrames::kMaxGapTicks + 1);
}

// A page that paints every other tick (30 fps on a 60 fps Program) or 5 of 6 (a
// 50 fps video) is never "animating": its own cadence is Held, never Late.
TEST(BrowserMissedFrames, LowerCadencePageIsHeldNotLate) {
  MissedFrames thirty;
  std::string half;
  for (int i = 0; i < 300; ++i) half += "PH";
  const Totals a = play(thirty, half);
  EXPECT_EQ(a.held, 300);
  EXPECT_EQ(a.late, 0);

  MissedFrames fifty;
  std::string fiveOfSix;
  for (int i = 0; i < 100; ++i) fiveOfSix += "PPPPPH";
  const Totals b = play(fifty, fiveOfSix);
  EXPECT_EQ(b.held, 100);
  EXPECT_EQ(b.late, 0);
}

// It must have painted on each of the last kAnimatingTicks ticks: one fewer and
// the gap is the page's own rest.
TEST(BrowserMissedFrames, AnimatingNeedsTheFullPaintedRun) {
  MissedFrames shortRun;
  const Totals a = play(shortRun, "H" + repeat('P', MissedFrames::kAnimatingTicks - 1) + "HP");
  EXPECT_EQ(a.late, 0);
  EXPECT_EQ(a.held, 2);

  MissedFrames fullRun;
  const Totals b = play(fullRun, "H" + repeat('P', MissedFrames::kAnimatingTicks) + "HP");
  EXPECT_EQ(b.late, 1);
  EXPECT_EQ(b.held, 1);
}

// #1609's machine-wide stall: one NoChange plus one unanswered begin frame, then
// the page paints. Both count Late; only the NoChange is a "missed" frame (the
// no-answer was always Late).
TEST(BrowserMissedFrames, NoChangePlusNoAnswerOnAnAnimatingPageAreBothLate) {
  MissedFrames frames;
  const Totals t = play(frames, repeat('P', 60) + "HL" + repeat('P', 60));
  EXPECT_EQ(t.held, 0);
  EXPECT_EQ(t.late, 2);
  EXPECT_EQ(t.missed, 1);

  MissedFrames reversed;
  const Totals r = play(reversed, repeat('P', 60) + "LH" + repeat('P', 60));
  EXPECT_EQ(r.late, 2);
  EXPECT_EQ(r.missed, 1);
}

// No answer stays Late at once, animating or not (unchanged from before #1609).
TEST(BrowserMissedFrames, NoAnswerIsAlwaysLateAtOnce) {
  MissedFrames frames;
  EXPECT_EQ(frames.onTick(PageTick::NoAnswer).late, 1);
  play(frames, repeat('P', 20));
  EXPECT_EQ(frames.onTick(PageTick::NoAnswer).late, 1);
}

// After a missed frame the page must paint a full run again before the next gap
// counts as missed: a burst of misses on a stalled box counts its first one Late
// and the rest Held (documented undercount), never the reverse.
TEST(BrowserMissedFrames, AfterAMissThePageMustReArm) {
  MissedFrames frames;
  const Totals t = play(frames, repeat('P', 20) + "HPPH" + repeat('P', 20));
  EXPECT_EQ(t.late, 1);
  EXPECT_EQ(t.held, 1);
}

// A host restart mid-gap: nothing says the page resumed, so pending holds count
// Held, and the page starts over (not animating).
TEST(BrowserMissedFrames, FlushCountsPendingAsHeldAndForgetsThePage) {
  MissedFrames frames;
  play(frames, repeat('P', 20) + "HH");
  const MissedFramesVerdict flushed = frames.flush();
  EXPECT_EQ(flushed.held, 2);
  EXPECT_EQ(flushed.late, 0);
  EXPECT_FALSE(frames.animating());
  const Totals after = play(frames, "HP");
  EXPECT_EQ(after.held, 1);
  EXPECT_EQ(after.late, 0);
}

// Known limit, pinned so a change is deliberate: an animation that rests for no
// more than kMaxGapTicks ticks and then changes again is indistinguishable from
// skipped frames, and counts Late.
TEST(BrowserMissedFrames, ShortRestBetweenAnimationsCountsLate) {
  MissedFrames frames;
  const Totals t = play(frames, repeat('P', 30) + repeat('H', 3) + repeat('P', 30));
  EXPECT_EQ(t.late, 3);
  EXPECT_EQ(t.held, 0);
}
