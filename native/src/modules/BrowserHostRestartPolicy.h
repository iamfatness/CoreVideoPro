#pragma once

// Restart/backoff policy for a corevideo-browser-host.exe supervisor — the same
// discipline as the shell's CaptureReaderStallPolicy (docs/operator-performance-plan):
// exponential backoff 5 -> 10 -> 20 -> 40 -> 60 s between restart attempts, GIVE UP
// after 5 consecutive failures (leave the source loudly "failed" and wait for an
// operator reload instead of churning forever), and reset the failure streak once
// the host has delivered frames for kHealthyResetMs with no failure in between
// (#1614 review: a host that paints once and then dies again, as on a GPU that
// keeps getting lost, must still reach give-up instead of restarting about every
// 15 s forever). Pure state machine (steady_clock injected as int64
// milliseconds) so it is unit-testable without processes or sleeps.

#include <cstdint>

namespace corevideo::modules {

class BrowserHostRestartPolicy {
 public:
  static constexpr int kMaxConsecutiveFailures = 5;
  // How long a host must stay healthy (frames arriving, no failure) before its
  // failure streak is forgotten.
  static constexpr int64_t kHealthyResetMs = 60000;

  // A spawn attempt failed OR the host process died before the streak reset.
  void onFailure(int64_t nowMs) {
    healthySinceMs_ = -1;
    if (consecutiveFailures_ < kMaxConsecutiveFailures) {
      ++consecutiveFailures_;
    }
    nextAttemptAtMs_ = nowMs + backoffDelayMs(consecutiveFailures_);
  }

  // The host's GPU device was removed (exit 8, a driver reset): restart at once
  // on the recovered device, but the failure still counts toward giving up, so
  // a device that keeps disappearing cannot respawn forever.
  void onFailureRetryNow() {
    healthySinceMs_ = -1;
    if (consecutiveFailures_ < kMaxConsecutiveFailures) {
      ++consecutiveFailures_;
    }
    nextAttemptAtMs_ = 0;
  }

  // An exit no restart can fix (isPermanentBrowserHostExit): give up at once.
  void onPermanentFailure() {
    healthySinceMs_ = -1;
    consecutiveFailures_ = kMaxConsecutiveFailures;
    nextAttemptAtMs_ = 0;
  }

  // A real frame landed. The streak is forgotten only after kHealthyResetMs of
  // frames since the first healthy frame after the last failure.
  void onHealthy(int64_t nowMs) {
    nextAttemptAtMs_ = 0;
    if (consecutiveFailures_ == 0) return;
    if (healthySinceMs_ < 0) healthySinceMs_ = nowMs;
    if (nowMs - healthySinceMs_ >= kHealthyResetMs) {
      consecutiveFailures_ = 0;
      healthySinceMs_ = -1;
    }
  }

  // Operator intervention (reload / re-add): clear give-up and retry immediately.
  void reset() {
    healthySinceMs_ = -1;
    consecutiveFailures_ = 0;
    nextAttemptAtMs_ = 0;
  }

  [[nodiscard]] bool gaveUp() const { return consecutiveFailures_ >= kMaxConsecutiveFailures; }

  [[nodiscard]] bool shouldAttemptRestart(int64_t nowMs) const {
    return !gaveUp() && nowMs >= nextAttemptAtMs_;
  }

  [[nodiscard]] int consecutiveFailures() const { return consecutiveFailures_; }

  [[nodiscard]] int64_t nextAttemptAtMs() const { return nextAttemptAtMs_; }

  // 5s, 10s, 20s, 40s, then capped at 60s.
  [[nodiscard]] static int64_t backoffDelayMs(int failureCount) {
    if (failureCount <= 1) {
      return 5000;
    }
    int64_t delay = 5000;
    for (int i = 1; i < failureCount && delay < 60000; ++i) {
      delay *= 2;
    }
    return delay < 60000 ? delay : 60000;
  }

 private:
  int consecutiveFailures_ = 0;
  int64_t nextAttemptAtMs_ = 0;
  int64_t healthySinceMs_ = -1;  // first healthy frame since the last failure; -1 = none
};

}  // namespace corevideo::modules
