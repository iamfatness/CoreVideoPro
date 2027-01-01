#pragma once

// PR19 — the DECISION half of the output supervisor, as a pure state machine.
//
// One destination failing must not take a show down on a machine we cannot see.
// Everything about *when* to restart a destination, *when* to stop trying, and
// *whether a destination is actually healthy* lives here: value in, value out,
// injected clock, no threads, no processes, no sleeps. The mechanism half
// (threads, generations, adapter calls) is OutputDestinationSupervisor.h.
//
// ---------------------------------------------------------------------------
// The ladder: the house ladder, not a fifth one
// ---------------------------------------------------------------------------
// BrowserHostRestartPolicy, PluginHostRespawnPolicy, ShowEngineRestartPolicy and
// MediaCoreSupervisor already agree, so this adopts them verbatim rather than
// inventing a variant an operator would have to learn separately:
//
//   * escalating backoff 5 -> 10 -> 20 -> 40 -> 60 s,
//   * GIVE UP after 5 consecutive failures — leave the destination loudly
//     failed rather than churning a restart loop for the rest of the show,
//   * reset the budget after a healthy RUN (not a healthy moment),
//   * an operator action always clears give-up (recover / re-arm).
//
// ---------------------------------------------------------------------------
// What "healthy" means for a DESTINATION
// ---------------------------------------------------------------------------
// Rule 7 is binding: an acknowledgement or a first frame does not establish
// ongoing health. The four existing supervisors each pick the freshest evidence
// their child can produce — a real browser frame, a 30 s run, handshake plus a
// 60 s run, the engine's own status. A destination's equivalent is:
//
//     ACCEPTED UNITS ADVANCING, RE-EVALUATED AT READ TIME.
//
// `acceptedUnits` is compressed video bytes written to the local FFmpeg input
// when a GPU sender reports them. Input-frame and PCM counters can advance
// while a blocked muxer takes no video. Other adapters use their accepted video
// plus audio frames until they can report a stronger local boundary. A launched FFmpeg child, an
// NDIlib_send_create that returned non-null, or a status string reading "live"
// are all *launches*, and each of them has already been observed to persist
// after the destination stopped working. This counter detects a blocked local
// mux input; it cannot prove remote receipt.
//
// It is deliberately NOT destination receipt: nothing local can prove an RTMP
// ingest is still accepting. It is local acceptance, which is the strongest
// evidence available in-process, and the adapters already label it honestly
// ("these counters prove local FFmpeg input acceptance, not destination
// receipt"). The supervisor therefore claims exactly that much and no more.
//
// Two different time budgets, because they answer two different questions:
//
//   kProgressStaleMs (1000 ms) — "is it producing RIGHT NOW?" This is the same
//     declared number as core::kProducingProgressStaleMs / the qualification
//     policy's encoderQueueAgeMs. Health and the truthful lifecycle must agree
//     on the instant a destination stops producing, so this is not a new
//     threshold; it is the existing one, reused.
//
//   kStalledRestartMs (5000 ms) — "is it coming back on its own?" Restarting an
//     encoder child on a 1.2 s hiccup is worse than the hiccup: it costs a
//     reconnect and a keyframe. A destination decays out of `producing` at one
//     second (visible immediately, honestly) and is only *acted on* at five.
//
//   kHealthyRunMs (30000 ms) — "has it earned its budget back?" Same number as
//     PluginHostRespawnPolicy. A run resets the failure streak only if it is
//     BOTH producing at this instant AND has been alive this long. A restart
//     that produces one frame and dies must climb the ladder, not reset it.
//
//   kStartGraceMs (15000 ms) — "did it ever come up?" A destination that has
//     never produced a single unit within the grace after its generation began
//     is a failed start, not a slow one. FFmpeg's connect plus the first
//     keyframe fits comfortably inside this.
//
// ---------------------------------------------------------------------------
// Terminal failures bypass the ladder
// ---------------------------------------------------------------------------
// The show engine's exit 78 is the model: a configuration the destination will
// reject again is not worth five retries at escalating cost. An unreachable
// endpoint is retryable — the network may come back. An inadmissible
// configuration (missing endpoint, invalid settings, an illegal NDI source
// name, an absent runtime, a protocol this build does not carry) is not: the
// only thing that can change it is an operator, and an operator action is
// exactly what clears give-up. Terminal failures go straight to gave-up with
// their reason, without burning the retry budget or waiting out a backoff.

#include <algorithm>
#include <cstdint>
#include <string>

namespace corevideo::modules {

enum class DestinationFailureClass {
  None,
  Retryable,
  Terminal,
};

[[nodiscard]] inline const char* toString(DestinationFailureClass value) {
  switch (value) {
    case DestinationFailureClass::Retryable:
      return "retryable";
    case DestinationFailureClass::Terminal:
      return "terminal";
    case DestinationFailureClass::None:
    default:
      return "none";
  }
}

// The adapters' `lastResultCode` vocabulary, partitioned by "will retrying this
// plausibly produce a different answer?". Anything unrecognised is treated as
// RETRYABLE: guessing "terminal" would silently stop protecting a destination,
// which is the failure this whole item exists to prevent.
[[nodiscard]] inline bool isTerminalResultCode(const std::string& code) {
  return code == "endpoint-missing" ||            // nothing to connect to
         code == "rtmp-settings-missing" ||       // no configuration at all
         code == "rtmp-settings-invalid" ||       // configuration the sender rejects
         code == "hls-settings-missing" ||        // no HLS playlist destination
         code == "hls-settings-invalid" ||        // URL/codec rejected before launch
         code == "source-name-invalid" ||         // NDI name the SDK will reject again
         code == "runtime-missing" ||             // FFmpeg / libNDI is not installed
         code == "ffmpeg-missing" ||              // the executable is not there
         code == "unsupported-kind" ||            // this build does not carry it
         // 2026-09-20, the stream-start admission: a codec the transport cannot
         // carry, or that this machine has no hardware encoder for, is settings
         // the operator must change - retrying re-decides the same way forever.
         // gpu-encoder-start-failed is deliberately NOT here: a start fault can
         // be transient (a session another app held, a driver hiccup).
         code == "enhanced-rtmp-required" ||      // E-RTMP is off in Stream settings
         code == "no-hardware-encoder" ||         // this machine cannot encode that codec
         // 2026-09-20: the encoder starts and runs but the stream it produces is
         // not deliverable (AV1's near-empty access units). A configuration
         // refusal, not a fault - retrying re-decides it identically forever.
         code == "codec-not-deliverable" ||       // it encodes; the stream is unusable
         (code.size() > 19 /*strlen("-output-unavailable")*/ &&
          code.compare(code.size() - 19, 19, "-output-unavailable") == 0);
}

struct DestinationObservation {
  // The operator has this destination selected. False means "not running by
  // design": never a fault, and never a restart.
  bool desiredActive = false;
  // The adapter published a record for this destination this cycle. False means
  // no evidence arrived (a wedged writer publishes nothing new) — which is NOT
  // itself a fault, because staleness is judged on acceptedUnits, not on
  // whether a snapshot happened to be produced.
  bool observed = false;
  // Cumulative accepted video + audio units for the CURRENT generation. Only
  // this can establish health.
  std::int64_t acceptedUnits = 0;
  // #1718: bytes the transport has taken, read LIVE from the adapter without its
  // writer thread (-1: the adapter cannot say). The snapshot that carries
  // acceptedUnits is published by that thread, so a writer stalled in one call
  // freezes it while the transport keeps delivering.
  std::int64_t transportUnits = -1;
  std::string status;             // adapter status: idle/starting/live/warning/failed/stopped
  std::string destinationHealth;  // adapter health: starting/ok/warning/failed/stopped
  std::string lastResultCode;
  std::string lastError;
  std::int64_t nowMs = 0;
};

// #597 FINAL REVIEW, FINDING 1 - A DESTINATION SERVING ITS OWN RESTART-FLOOR
// BACKOFF IS **WAITING**, NOT FAILING.
//
// `RtmpOutputSenderAdapter`'s TransportRestartFloor refuses to re-open a
// transport before its ladder rung elapses, and while it serves that rung it
// publishes `status="failed"` / `destinationHealth="failed"` /
// `lastResultCode="ffmpeg-retry-backoff"` - the only vocabulary it had for "not
// delivering". The supervisor classed that as Retryable, armed a fault, and
// gave up after kMaxConsecutiveFailures, leaving the destination dead until the
// operator re-armed it. This branch RAISED the rungs from 1-30 s to 5-60 s, so
// the floor that exists to protect the encoder became a new path from
// "congested link" to "stream off, operator intervention required", with the
// exposure window grown two- to sixfold.
//
// It was first deferred as issue #603 on the grounds that fixing it changes
// give-up semantics. That reasoning does not survive the fact that this branch
// made the defect materially worse rather than merely leaving it alone, so the
// distinction is drawn here instead: a destination whose own bounded retry is
// pending accrues NO fault of any kind - not from `status`, not from progress
// staleness, and not from the start grace. It is managing its own retry on a
// ladder that is itself bounded and observable, and the supervisor standing a
// second ladder on top of it is double-counting one failure.
//
// DELIBERATELY NARROW: nothing else changes. A fault already armed keeps its
// rung and still fires; the terminal-code bypass, the healthy-run budget
// return and give-up are untouched; and the moment the adapter publishes any
// other result code the ordinary rules apply again. An UNKNOWN code is still
// RETRYABLE - this list only ever grows by an explicit decision that the
// adapter is already retrying on its own bounded ladder.
[[nodiscard]] inline bool isSelfManagedRetryResultCode(const std::string& code) {
  return code == "ffmpeg-retry-backoff";
}

// #1316: the adapter's own bounded ladder (TransportRestartFloor) ran out: it
// failed kMaxConsecutiveFailures runs in a row and has stopped re-opening. The
// supervisor gives up with the adapter's sentence rather than restarting a
// destination its own restart authority has already given up on.
inline constexpr const char* kAdapterRetriesExhaustedCode = "ffmpeg-retries-exhausted";

[[nodiscard]] inline bool isAdapterGaveUpResultCode(const std::string& code) {
  return code == kAdapterRetriesExhaustedCode;
}

enum class SupervisorAction {
  None,
  Restart,  // bump the generation and re-open this destination NOW
  GiveUp,   // stop trying; publish it as failed until an operator intervenes
};

struct DestinationSupervisorDecision {
  SupervisorAction action = SupervisorAction::None;
  // Fresh evidence at THIS instant, not a latch.
  bool healthy = false;
  DestinationFailureClass failureClass = DestinationFailureClass::None;
  std::string reason;
  // #1718: the snapshot is stale past the restart bound but the transport is
  // still delivering: the destination's writer thread is stuck in a call. Not a
  // restart (that would end a working stream; an SRT listener takes one caller);
  // the supervisor reports it loudly instead.
  bool writerStalled = false;
};

class OutputDestinationSupervisorPolicy {
 public:
  static constexpr int kMaxConsecutiveFailures = 5;
  static constexpr std::int64_t kBaseBackoffMs = 5000;
  static constexpr std::int64_t kMaxBackoffMs = 60000;
  static constexpr std::int64_t kHealthyRunMs = 30000;
  static constexpr std::int64_t kProgressStaleMs = 1000;
  static constexpr std::int64_t kStalledRestartMs = 5000;
  // #1718 review: a stuck writer on a delivering transport is reported, not
  // restarted, but only this long. Past it the ordinary fault is armed whatever
  // the transport says: a writer stuck for half a minute is broken either way.
  static constexpr std::int64_t kStalledWriterCeilingMs = 30000;
  static constexpr std::int64_t kStartGraceMs = 15000;
  // #612: how long the supervisor will stand off for an adapter's self-managed
  // retry before treating the latched code as stale. The adapter's own ladder
  // tops out at kMaxBackoffMs per rung, so one full rung plus the start grace
  // is the longest a live retry can legitimately go without a fresh result.
  static constexpr std::int64_t kSelfManagedRetryStandoffMaxMs = kMaxBackoffMs + kStartGraceMs;

  // 5s, 10s, 20s, 40s, capped at 60s — identical to the four existing ladders.
  [[nodiscard]] static std::int64_t backoffMsForFailureCount(int consecutiveFailures) {
    if (consecutiveFailures <= 0) {
      return kBaseBackoffMs;
    }
    const int shift = (std::min)(consecutiveFailures, 30);
    const std::int64_t scaled = kBaseBackoffMs * (std::int64_t{1} << shift);
    return scaled < kBaseBackoffMs ? kMaxBackoffMs : (std::min)(scaled, kMaxBackoffMs);
  }

  [[nodiscard]] static DestinationFailureClass classify(const DestinationObservation& o) {
    // Finding 1: waiting out a bounded self-managed retry is not a fault. See
    // isSelfManagedRetryResultCode above for why this is drawn here rather than
    // left to #603.
    if (isSelfManagedRetryResultCode(o.lastResultCode)) {
      return DestinationFailureClass::None;
    }
    const bool failed = o.status == "failed" || o.destinationHealth == "failed";
    // `warning` + a terminal result code is the shape the adapters use for an
    // inadmissible configuration (runtime-missing, source-name-invalid): they
    // report it as a warning because the show keeps running without that
    // destination. It is still a configuration that will be rejected again.
    if (isTerminalResultCode(o.lastResultCode) && (failed || o.status == "warning")) {
      return DestinationFailureClass::Terminal;
    }
    if (failed) {
      return DestinationFailureClass::Retryable;
    }
    return DestinationFailureClass::None;
  }

  // The destination's generation has just (re)started. Clears per-run evidence
  // but never the failure streak — that is what makes the ladder a ladder.
  void onGenerationStarted(std::int64_t nowMs) {
    generationStartedMs_ = nowMs;
    acceptedUnits_ = 0;
    everProduced_ = false;
    lastProgressMs_ = 0;
    transportUnits_ = -1;
    lastTransportProgressMs_ = -1;
    faultPending_ = false;
    gaveUpAnnounced_ = gaveUp_;
    standoffSinceMs_ = -1;
  }

  // Operator intervention: recover / re-select / re-arm. Always recoverable
  // without an app restart.
  void reset(std::int64_t nowMs) {
    failures_ = 0;
    gaveUp_ = false;
    gaveUpAnnounced_ = false;
    terminalReason_.clear();
    adapterGaveUpReason_.clear();
    nextAttemptAtMs_ = 0;
    onGenerationStarted(nowMs);
  }

  [[nodiscard]] DestinationSupervisorDecision observe(const DestinationObservation& o) {
    DestinationSupervisorDecision decision;

    if (!o.desiredActive) {
      // Not running by design. Hold the streak (an operator toggling a broken
      // destination off and on again goes through reset(), not through here),
      // but never fault and never restart.
      faultPending_ = false;
      decision.healthy = false;
      return decision;
    }

    if (o.observed) {
      if (o.acceptedUnits > acceptedUnits_) {
        acceptedUnits_ = o.acceptedUnits;
        lastProgressMs_ = o.nowMs;
        everProduced_ = true;
      } else if (o.acceptedUnits < acceptedUnits_) {
        // Counters went backwards: the adapter restarted itself underneath us.
        // That is a new run, not progress.
        acceptedUnits_ = o.acceptedUnits;
        everProduced_ = o.acceptedUnits > 0;
        lastProgressMs_ = o.acceptedUnits > 0 ? o.nowMs : 0;
      }
    }

    // #1718: live transport progress, independent of the snapshot.
    if (o.transportUnits >= 0) {
      if (transportUnits_ >= 0 && o.transportUnits > transportUnits_) lastTransportProgressMs_ = o.nowMs;
      transportUnits_ = o.transportUnits;
    }
    const bool transportDelivering =
        lastTransportProgressMs_ >= 0 && o.nowMs - lastTransportProgressMs_ <= kProgressStaleMs;

    const std::int64_t sinceProgressMs = progressAgeMs(o.nowMs);
    decision.healthy = everProduced_ && sinceProgressMs >= 0 && sinceProgressMs <= kProgressStaleMs;
    decision.failureClass = classify(o);

    // A healthy RUN — producing now, and producing for long enough — returns the
    // budget. A healthy instant does not.
    //
    // #597 task 7 round 1, finding 1: AND IT MUST NOT RELEASE A PENDING FAULT'S
    // RUNG. This branch zeroed `nextAttemptAtMs_` while `faultPending_` stayed
    // true, and the restart gate below fires on `nowMs >= nextAttemptAtMs_` —
    // so the fault restarted on the NEXT 250 ms tick against a 5,000 ms rung.
    // The preconditions are the ordinary shape of a mid-show failure, because
    // `decision.healthy` is decided from acceptedUnits FRESHNESS (1 s) and not
    // from `status`: a destination that fails while its last accepted unit is
    // under a second old is `failed` and `healthy` in the same observation.
    // That is the incident's otherwise unexplained 21:09:10.088 restart, 0.78 s
    // after the 21:09:09.306 queue overflow it names. The budget still returns
    // on a healthy run — just not while a fault is waiting out its rung.
    if (decision.healthy && !faultPending_ && o.nowMs - generationStartedMs_ >= kHealthyRunMs) {
      failures_ = 0;
      nextAttemptAtMs_ = 0;
    }

    if (gaveUp_) {
      decision.failureClass = terminalReason_.empty() ? decision.failureClass : DestinationFailureClass::Terminal;
      decision.reason = giveUpReason();
      if (!gaveUpAnnounced_) {
        gaveUpAnnounced_ = true;
        decision.action = SupervisorAction::GiveUp;
      }
      return decision;
    }

    if (o.observed && isAdapterGaveUpResultCode(o.lastResultCode)) {
      // #1316: the adapter's own ladder is spent. Its sentence already says why
      // and how many times; restarting it here would start a second ladder.
      gaveUp_ = true;
      gaveUpAnnounced_ = true;
      faultPending_ = false;
      adapterGaveUpReason_ = o.lastError.empty() ? o.lastResultCode : o.lastError;
      decision.failureClass = DestinationFailureClass::Retryable;
      decision.action = SupervisorAction::GiveUp;
      decision.reason = giveUpReason();
      return decision;
    }

    if (decision.failureClass == DestinationFailureClass::Terminal) {
      // Bypass the ladder entirely: five retries of a configuration that will be
      // rejected five times is five wasted reconnects and a misleading log.
      gaveUp_ = true;
      gaveUpAnnounced_ = true;
      terminalReason_ = o.lastError.empty() ? o.lastResultCode : o.lastError;
      decision.action = SupervisorAction::GiveUp;
      decision.reason = giveUpReason();
      return decision;
    }

    // Finding 1, the other half. Classing the backoff as None is not enough on
    // its own: a destination serving a 60 s rung accepts no units, so the
    // `stopped accepting output for Ns` branch below would arm a fault after
    // 5 s and the `never accepted output` branch after 15 s - the same walk to
    // give-up by a different door. While the adapter's own bounded retry is
    // pending, NO fault is armed at all.
    // #612: the stand-off is keyed on a result code the adapter LATCHES, and the
    // supervisor polls far more often than the adapter refreshes it. Two holes:
    // give-up for a genuinely dead destination depended on which value the
    // observer happened to see, and if frames stopped reaching the sender
    // mid-rung the latched code was never refreshed, so nothing ended the
    // stand-off. So the stand-off is now (a) FRESH: it needs this cycle's
    // record, not a remembered one; and (b) BOUNDED: it cannot outlive the
    // longest rung the adapter's own ladder can serve. Either failing hands the
    // observation back to the ordinary fault rules, which escalate.
    bool servingSelfManagedRetry = o.observed && isSelfManagedRetryResultCode(o.lastResultCode);
    if (servingSelfManagedRetry) {
      if (standoffSinceMs_ < 0) standoffSinceMs_ = o.nowMs;
      // Progress ends a stand-off: the adapter is through its rung.
      if (sinceProgressMs >= 0 && sinceProgressMs <= kProgressStaleMs) standoffSinceMs_ = o.nowMs;
      if (o.nowMs - standoffSinceMs_ > kSelfManagedRetryStandoffMaxMs) {
        servingSelfManagedRetry = false;
        if (decision.failureClass == DestinationFailureClass::None) {
          decision.failureClass = DestinationFailureClass::Retryable;
        }
      }
    } else if (!isSelfManagedRetryResultCode(o.lastResultCode)) {
      standoffSinceMs_ = -1;
    }
    if (servingSelfManagedRetry && !faultPending_) {
      // Say so, so a support bundle shows standing off rather than silence.
      decision.reason = "Destination is serving its own bounded restart backoff (" +
                        o.lastResultCode + "); the supervisor is standing off.";
    }
    if (!faultPending_ && !servingSelfManagedRetry) {
      std::string faultReason;
      if (standoffSinceMs_ >= 0 && isSelfManagedRetryResultCode(o.lastResultCode)) {
        faultReason = "Destination reported its own retry backoff (" + o.lastResultCode + ") for " +
                      std::to_string((o.nowMs - standoffSinceMs_) / 1000) +
                      "s without producing; the stand-off has expired.";
      } else if (decision.failureClass == DestinationFailureClass::Retryable) {
        faultReason = o.lastError.empty()
                          ? ("Destination reported a failure (" + o.lastResultCode + ").")
                          : o.lastError;
      } else if (everProduced_ && sinceProgressMs > kStalledRestartMs && transportDelivering &&
                 sinceProgressMs <= kStalledWriterCeilingMs) {
        // #1718: not a fault. The writer is stuck; the stream (its video) is not.
        decision.writerStalled = true;
        decision.reason = "Destination writer stalled for " + std::to_string(sinceProgressMs / 1000) +
                          "s while the transport is still delivering video; not restarting a working "
                          "stream (restart at " + std::to_string(kStalledWriterCeilingMs / 1000) + "s).";
      } else if (everProduced_ && sinceProgressMs > kStalledWriterCeilingMs && transportDelivering) {
        faultReason = "Destination writer stalled for " + std::to_string(sinceProgressMs / 1000) +
                      "s, past the " + std::to_string(kStalledWriterCeilingMs / 1000) +
                      "s ceiling, while the transport still delivered; restarting.";
      } else if (everProduced_ && sinceProgressMs > kStalledRestartMs) {
        faultReason = "Destination stopped accepting output for " +
                      std::to_string(sinceProgressMs / 1000) + "s without being asked to stop.";
      } else if (!everProduced_ && o.nowMs - generationStartedMs_ > kStartGraceMs) {
        faultReason = "Destination never accepted output within " +
                      std::to_string(kStartGraceMs / 1000) + "s of starting.";
      }
      if (!faultReason.empty()) {
        faultPending_ = true;
        pendingReason_ = std::move(faultReason);
        armRetryAfterFailure(o.nowMs);
        if (gaveUp_) {
          decision.action = SupervisorAction::GiveUp;
          decision.reason = giveUpReason();
          return decision;
        }
      }
    }

    if (faultPending_ && o.nowMs >= nextAttemptAtMs_) {
      faultPending_ = false;
      decision.action = SupervisorAction::Restart;
      decision.reason = pendingReason_;
      ++restarts_;
      // The caller opens a new generation and calls onGenerationStarted().
    } else if (faultPending_) {
      decision.reason = pendingReason_;
    }
    return decision;
  }

  [[nodiscard]] bool gaveUp() const { return gaveUp_; }
  [[nodiscard]] int consecutiveFailures() const { return failures_; }
  [[nodiscard]] int restarts() const { return restarts_; }
  [[nodiscard]] bool faultPending() const { return faultPending_; }
  [[nodiscard]] std::int64_t nextAttemptAtMs() const { return nextAttemptAtMs_; }
  [[nodiscard]] bool everProduced() const { return everProduced_; }
  [[nodiscard]] std::string giveUpReason() const {
    if (!gaveUp_) return {};
    if (!terminalReason_.empty()) {
      return "Destination configuration was rejected and will be rejected again: " + terminalReason_ +
             ". Fix it and re-arm the destination.";
    }
    if (!adapterGaveUpReason_.empty()) return adapterGaveUpReason_;
    return "Destination failed " + std::to_string(kMaxConsecutiveFailures) +
           " times in a row and will not be restarted again: " + pendingReason_ +
           " Re-arm the destination to try again.";
  }

  // -1 when nothing has ever been accepted (never "fresh", whatever the clock).
  [[nodiscard]] std::int64_t progressAgeMs(std::int64_t nowMs) const {
    if (!everProduced_) return -1;
    if (nowMs < lastProgressMs_) return 0;  // clock went backwards: do not accuse
    return nowMs - lastProgressMs_;
  }

 private:
  void armRetryAfterFailure(std::int64_t nowMs) {
    if (failures_ >= kMaxConsecutiveFailures) {
      gaveUp_ = true;
      gaveUpAnnounced_ = true;
      return;
    }
    nextAttemptAtMs_ = nowMs + backoffMsForFailureCount(failures_);
    failures_ += 1;
  }

  int failures_ = 0;
  int restarts_ = 0;
  bool gaveUp_ = false;
  bool gaveUpAnnounced_ = false;
  bool faultPending_ = false;
  bool everProduced_ = false;
  std::int64_t acceptedUnits_ = 0;
  std::int64_t lastProgressMs_ = 0;
  std::int64_t transportUnits_ = -1;           // #1718: last live transport reading
  std::int64_t lastTransportProgressMs_ = -1;  // when it last grew; -1: not seen growing
  std::int64_t generationStartedMs_ = 0;
  std::int64_t nextAttemptAtMs_ = 0;
  // When the current stand-off for a self-managed retry began; -1 when none.
  std::int64_t standoffSinceMs_ = -1;
  std::string pendingReason_;
  std::string terminalReason_;
  std::string adapterGaveUpReason_;  // #1316: the adapter's own give-up sentence
};

// ---------------------------------------------------------------------------
// #597 — THE RESTART FLOOR
// ---------------------------------------------------------------------------
// The supervisor above is not the only thing that can rebuild a destination.
// An adapter that re-opens its OWN transport from the media tick (the RTMP/SRT
// sender's ensureFfmpegProcess is the one in this tree) is a second restart
// authority, and on 2026-09-22 it rebuilt the encoder EIGHT times in eighteen
// seconds, 2.5–3.5 s apart, while only two of those rebuilds carried an
// `[outputSupervisor] restarting` line. The ladder was not "not applied" — it
// was not consulted, because the restarts were never the supervisor's.
//
// This is the ladder, in a form such an authority can hold. Two rules, and the
// second is the one the incident broke:
//
//   * THE FLOOR IS THE HOUSE LADDER'S CURRENT RUNG — 5, 10, 20, 40, 60 s. Two
//     opens of one destination are never closer together than that. The old
//     adapter-local backoff started at ONE second, below the first rung.
//   * A RUN RETURNS THE BUDGET ONLY AFTER kHealthyRunMs (30 s) OF ACCEPTING.
//     The old adapter-local backoff was cleared by the FIRST accepted frame, so
//     a destination that came up, took one frame and died reset the ladder to
//     rung one every single time — which is exactly the shape the policy header
//     above already forbids for the supervisor ("A restart that produces one
//     frame and dies must climb the ladder, not reset it").
//
// Pure, injected clock, no threads. The caller supplies a monotonic millisecond
// clock; the sender uses the same `elapsedMs` it already paces video with.
class TransportRestartFloor {
 public:
  // True when a (re)open is admissible at nowMs. Always true before the first
  // failure, so a destination's FIRST open is never delayed.
  [[nodiscard]] bool mayOpenAt(std::int64_t nowMs) const { return nowMs >= floorUntilMs_; }

  [[nodiscard]] std::int64_t remainingMs(std::int64_t nowMs) const {
    return floorUntilMs_ > nowMs ? floorUntilMs_ - nowMs : 0;
  }

  // The transport failed. Climbs one rung and arms the floor against the rung
  // the streak has now reached.
  void noteFailure(std::int64_t nowMs) {
    runOpen_ = false;
    floorUntilMs_ = nowMs + OutputDestinationSupervisorPolicy::backoffMsForFailureCount(failures_);
    failures_ = (std::min)(failures_ + 1, OutputDestinationSupervisorPolicy::kMaxConsecutiveFailures);
  }

  // The transport was (re)opened at nowMs. Starts the healthy-run window; it
  // does NOT return any budget.
  void noteOpened(std::int64_t nowMs) {
    runOpen_ = true;
    runOpenedMs_ = nowMs;
  }

  // The transport accepted output. Returns the budget ONLY once this run has
  // been accepting for kHealthyRunMs — never on the first accepted frame.
  void noteAccepted(std::int64_t nowMs) {
    if (!runOpen_) return;
    if (nowMs - runOpenedMs_ < OutputDestinationSupervisorPolicy::kHealthyRunMs) return;
    failures_ = 0;
    floorUntilMs_ = 0;
  }

  // Operator / supervisor intervention: a recover(), a re-arm, or the stream
  // being switched off and on. Always clears the floor, exactly like
  // OutputDestinationSupervisorPolicy::reset().
  void clear() {
    failures_ = 0;
    floorUntilMs_ = 0;
    runOpen_ = false;
    runOpenedMs_ = 0;
  }

  [[nodiscard]] int consecutiveFailures() const { return failures_; }

  // #1316: the house ladder's give-up, held by the authority that actually does
  // the re-opening. Until 2027-01 this floor retried at the top rung FOREVER
  // ("give-up belongs to the supervisor"), and the supervisor never gave up
  // either: it stands off while the adapter serves its own backoff, and the few
  // units every doomed run accepted into FFmpeg's pipe ended each stand-off. The
  // owner's show of 2026-12-31 retried a refused YouTube connect every 10-60 s
  // for 15 minutes. Five consecutive failed runs (none of them a 30 s healthy
  // run) is the same budget the supervisor and every other house ladder spends.
  // Cleared only by clear(): an operator action or a settings apply.
  [[nodiscard]] bool exhausted() const {
    return failures_ >= OutputDestinationSupervisorPolicy::kMaxConsecutiveFailures;
  }

 private:
  int failures_ = 0;
  bool runOpen_ = false;
  std::int64_t runOpenedMs_ = 0;
  std::int64_t floorUntilMs_ = 0;
};

}  // namespace corevideo::modules
