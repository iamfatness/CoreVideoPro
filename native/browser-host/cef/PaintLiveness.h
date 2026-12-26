#pragma once

// Is CEF still able to paint this browser? (#1607; OGraf lane 1, #1571.)
//
// Killing Chromium's GPU process freezes an off-screen browser for good: Chromium
// relaunches the GPU process and the page keeps compositing, but CEF's shared
// texture paints come from a viz FrameSinkVideoCapturer that lived in the old GPU
// process and is never reattached, so OnAcceleratedPaint never fires again. CEF
// has no callback for that (OnRenderProcessTerminated covers renderers only), and
// "no paint" is also what a healthy static page looks like.
//
// So the host asks. CefBrowserHost::Invalidate(PET_VIEW) makes the capturer
// re-deliver the current frame even when nothing changed, so a healthy page, static
// or not, answers it with a paint. This state machine, driven from every begin
// frame on the CEF UI thread, decides when to ask and when to give up:
//   - armed by the first paint (a host that never painted is the core's 30 s
//     first-paint rule, not this);
//   - after kIdleBeforeProbeMs with no paint it probes, and repeats every
//     kProbeRepeatMs while unanswered;
//   - no paint within kDeadAfterFirstProbeMs of the first probe: dead (the host
//     exits 9, kExitGpuLost, and the core restarts it with backoff);
//   - a gap of more than kUiStallMs between begin frames (a UI thread stall, or the
//     core's render loop pausing its doorbell) restarts the timers: silence nobody
//     asked for is not evidence;
//   - a GPU process relaunch (CefBrowserProcessHandler::OnBeforeChildProcessLaunch
//     sees a second --type=gpu-process) probes at the next begin frame, so a lost
//     GPU process is found in about 2 s, not 3.5 s.
// Pure (no CEF, no Windows): tests/BrowserPaintLivenessTest.cpp.

#include <cstdint>

namespace corevideo::browserhost {

class PaintLiveness {
 public:
  static constexpr int64_t kIdleBeforeProbeMs = 1500;
  static constexpr int64_t kProbeRepeatMs = 300;
  static constexpr int64_t kDeadAfterFirstProbeMs = 2000;
  static constexpr int64_t kUiStallMs = 500;
  // A probe unanswered this long: the shown frame may be stale, so the host
  // publishes None (Late) instead of NoChange until the page paints again.
  static constexpr int64_t kStaleAfterProbeMs = 500;

  enum class Action { None, Probe, Dead };

  // A paint landed (any paint, answering a probe or not).
  void onPaint(int64_t nowMs) {
    if (probing()) {
      ++answered_;
      const int64_t waited = nowMs - firstProbeMs_;
      if (waited > slowestAnswerMs_) slowestAnswerMs_ = waited;
    }
    armed_ = true;
    lastPaintMs_ = nowMs;
    firstProbeMs_ = 0;
    nextProbeMs_ = 0;
    relaunchHint_ = false;
  }

  // Chromium launched a GPU process again (the first one died).
  void onGpuRelaunch() { relaunchHint_ = true; }

  // Every begin frame, before it is sent. Probe = call Invalidate(PET_VIEW) now.
  Action onBeginFrame(int64_t nowMs) {
    const int64_t previous = lastBeginMs_;
    lastBeginMs_ = nowMs;
    if (!armed_) return Action::None;
    if (previous != 0 && nowMs - previous > kUiStallMs) {
      // A stall: start over from now. A pending relaunch hint survives it.
      ++stalls_;
      lastPaintMs_ = nowMs;
      firstProbeMs_ = 0;
      nextProbeMs_ = 0;
      if (!relaunchHint_) return Action::None;
    }
    if (probing()) {
      if (nowMs - firstProbeMs_ >= kDeadAfterFirstProbeMs) {
        dead_ = true;
        return Action::Dead;
      }
      if (nowMs >= nextProbeMs_) {
        nextProbeMs_ = nowMs + kProbeRepeatMs;
        ++repeats_;
        return Action::Probe;
      }
      return Action::None;
    }
    if (relaunchHint_ || nowMs - lastPaintMs_ >= kIdleBeforeProbeMs) {
      if (relaunchHint_) ++hinted_;
      relaunchHint_ = false;
      firstProbeMs_ = nowMs;
      nextProbeMs_ = nowMs + kProbeRepeatMs;
      ++probes_;
      return Action::Probe;
    }
    return Action::None;
  }

  // A probe has been outstanding long enough that the shown frame may be stale.
  [[nodiscard]] bool stale(int64_t nowMs) const {
    return probing() && nowMs - firstProbeMs_ >= kStaleAfterProbeMs;
  }
  [[nodiscard]] bool probing() const { return firstProbeMs_ != 0; }
  [[nodiscard]] bool armed() const { return armed_; }
  [[nodiscard]] bool dead() const { return dead_; }

  // Probe rounds started (a round ends with a paint or death).
  [[nodiscard]] uint64_t probes() const { return probes_; }
  // Rounds a paint answered.
  [[nodiscard]] uint64_t answered() const { return answered_; }
  // Repeat probes: each is a probe that went kProbeRepeatMs unanswered. A healthy
  // page answers the first one (the self-test asserts 0 on a static page).
  [[nodiscard]] uint64_t probeTimeouts() const { return repeats_; }
  // Rounds the GPU relaunch hint started.
  [[nodiscard]] uint64_t hinted() const { return hinted_; }
  [[nodiscard]] uint64_t stalls() const { return stalls_; }
  // The longest probe -> paint wait of an answered round.
  [[nodiscard]] int64_t slowestAnswerMs() const { return slowestAnswerMs_; }

 private:
  bool armed_ = false;
  bool dead_ = false;
  bool relaunchHint_ = false;
  int64_t lastPaintMs_ = 0;
  int64_t lastBeginMs_ = 0;
  int64_t firstProbeMs_ = 0;  // 0 = not probing
  int64_t nextProbeMs_ = 0;
  uint64_t probes_ = 0;
  uint64_t answered_ = 0;
  uint64_t repeats_ = 0;
  uint64_t hinted_ = 0;
  uint64_t stalls_ = 0;
  int64_t slowestAnswerMs_ = 0;
};

}  // namespace corevideo::browserhost
