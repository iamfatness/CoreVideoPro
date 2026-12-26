#pragma once

// Did an animating browser page miss a frame, or did it stop changing? (#1609)
//
// The CEF host answers a begin frame with NoChange when nothing painted within
// its 12 ms deadline. That is right for a static page (a counted hold passes the
// release gate, #1038), but it is also what the host sees when Chromium simply
// skipped a frame of a page that IS animating (a PC stall: #1609's Windows
// maintenance window). Program then repeats a frame of a moving picture, and that
// must count Late, not Held.
//
// At the moment the host answers, the two look the same: a missed frame and the
// first frame after an animation genuinely ends are both "no paint by the
// deadline". The ticks AFTER the gap tell them apart, so this classifier decides
// a hold when the gap closes, not when it happens:
//   - the page is animating when it painted on each of the last kAnimatingTicks
//     ticks (8: a page that paints every other tick, a 30 fps page on a 60 fps
//     Program, or a 50 fps video, never qualifies, so its own cadence stays Held);
//   - a gap (NoChange or no answer) that starts on an animating page is held back
//     (pending, not counted) for up to kMaxGapTicks ticks;
//   - a paint within those ticks closes the gap: every NoChange in it was a missed
//     frame -> Late (and Missed, a subset of Late for diagnostics);
//   - a gap longer than kMaxGapTicks means the animation ended: its NoChange
//     ticks count Held, so an animation that ends counts NO false Late;
//   - NoChange on a page that is not animating counts Held at once.
// A no-answer tick (Outcome::None, a torn read, a stale slot) is Late at once, as
// before; it also extends a gap, so "one NoChange plus one unanswered begin frame"
// (#1609's machine-wide stall) counts both Late.
//
// Known limits (documented in docs/reference/browser-sources.md):
//   - a page that animates, rests for at most kMaxGapTicks ticks and then changes
//     again counts that rest Late (the same ticks a skipped frame would show);
//   - a page that paints 8+ ticks in a row and then repeats one (a 59.94 fps
//     video on a 60 fps Program) counts the repeat Late: Program did repeat a
//     frame of a moving picture;
//   - a miss run longer than kMaxGapTicks on an animating page counts Held;
//   - counting lags by at most kMaxGapTicks ticks (pending holds), and flush()
//     counts whatever is pending as Held (a host that restarts mid-gap).
// The core (BrowserSourceHostAdapter::sampleRingLocked, once the host is steady)
// and the CEF host (FrameRingWriter: its `missed` counter, for logs and the
// self-test) both run it. Pure: tests/BrowserMissedFramesTest.cpp.

#include <cstdint>

namespace corevideo::modules::browserring {

// What one Program tick (core) or one begin frame (host) saw from the page.
enum class PageTick {
  Painted,   // a new picture (Fresh; also a fresh picture the core could not place)
  NoChange,  // the host answered "no change" (Held)
  NoAnswer,  // no outcome for the slot (Late)
};

// Counts to add for one tick. late includes missed.
struct MissedFramesVerdict {
  int64_t held = 0;
  int64_t late = 0;
  int64_t missed = 0;
};

class MissedFrames {
 public:
  static constexpr int kAnimatingTicks = 8;
  static constexpr int kMaxGapTicks = 6;

  MissedFramesVerdict onTick(PageTick tick) {
    MissedFramesVerdict verdict;
    switch (tick) {
      case PageTick::Painted:
        if (gap_ > 0) {
          // A paint closed a short gap on an animating page: Chromium skipped
          // those frames, the page did not stop.
          verdict.late = pendingHeld_;
          verdict.missed = pendingHeld_;
          pendingHeld_ = 0;
          gap_ = 0;
          paintedRun_ = 0;
        }
        if (paintedRun_ < kAnimatingTicks) ++paintedRun_;
        return verdict;
      case PageTick::NoChange:
        if (openOrExtendGap(verdict)) {
          // Counted as soon as the gap ends (closeLongGap) or a paint closes it.
          if (gap_ > 0) ++pendingHeld_;
          else verdict.held += 1;  // this tick ended an over-long gap
        } else {
          verdict.held = 1;
        }
        return verdict;
      case PageTick::NoAnswer:
        verdict.late = 1;
        openOrExtendGap(verdict);
        return verdict;
    }
    return verdict;
  }

  // Counts the pending holds as Held and forgets the page (a host restart, the
  // source leaving steady, removal). No evidence the page resumed: Held.
  MissedFramesVerdict flush() {
    MissedFramesVerdict verdict;
    verdict.held = pendingHeld_;
    pendingHeld_ = 0;
    gap_ = 0;
    paintedRun_ = 0;
    return verdict;
  }

  [[nodiscard]] bool animating() const { return paintedRun_ >= kAnimatingTicks; }
  [[nodiscard]] bool inGap() const { return gap_ > 0; }
  [[nodiscard]] int64_t pendingHeld() const { return pendingHeld_; }

 private:
  // A non-paint tick. True when the tick belongs to a gap on an animating page
  // (it opened one or extended one). When the tick makes the gap longer than
  // kMaxGapTicks, the animation ended: the pending holds go into `verdict.held`
  // and gap_ is 0 on return (the caller then counts its own tick).
  bool openOrExtendGap(MissedFramesVerdict& verdict) {
    if (gap_ == 0 && paintedRun_ < kAnimatingTicks) {
      paintedRun_ = 0;
      return false;
    }
    paintedRun_ = 0;
    if (++gap_ > kMaxGapTicks) {
      verdict.held += pendingHeld_;
      pendingHeld_ = 0;
      gap_ = 0;
    }
    return true;
  }

  int paintedRun_ = 0;       // consecutive Painted ticks, capped at kAnimatingTicks
  int gap_ = 0;              // ticks in the current gap on an animating page (0 = none)
  int64_t pendingHeld_ = 0;  // NoChange ticks in that gap, not counted yet
};

}  // namespace corevideo::modules::browserring
