#pragma once
// The per-output Program delivery ledger (macOS Program buffer spec 6.12, S8
// skeleton; Stage 2 Task 7). Shared code: portable C++17, header-only, no
// platform headers, no allocation.
//
// One row per output that consumes the DELIVERED Program frame. For each
// delivered slot an enabled output is `eligible`; it is `accepted` when the
// call that hands the frame to that output returns; it is `completed` only by
// the output's own evidence (setCompleted, with the evidence named), and every
// loss is a drop under one reason. The reconciliation the spec asks for is
//   eligible = completed + sum(drops) + inFlight
// and inFlight is only stated when completion is measured. Nothing here
// publishes a count it did not observe: an unmeasured completion is reported as
// such (completedMeasured == false), never as 0.
//
// Threading: every field is an atomic. One writer thread per method group
// (eligible/accepted/dropped/setEnabled from the video output thread;
// setCompleted/setConsumerDrops from ONE thread that reads the output's own
// counter), any number of readers.
//
// Ordering (review round 1). Every write that settles a slot (a drop, a
// completion) happens after that slot's `eligible`, and is stored with release.
// row() loads the settled fields with acquire FIRST and `eligible` LAST, so a
// snapshot never sees more settled than eligible unless something is wrong; when
// it does, that is a defect: counted (inFlightDefects) and published as an
// unknown inFlight, never clamped to a quiet 0. `accepted` is stored with release
// after its lateness and loaded with acquire before it, so a reader that sees an
// accept sees its lateness.
//
// Sessions (review rounds 1-2). Enabling a disabled output starts a new session
// (a new session(id) number, moved BEFORE the reset). setCompleted /
// setConsumerDrops present the session they belong to. Every field they write
// after their session check is tagged with that session: the completion
// (completed, completionEvidence), each consumer-drop total, and the consumer's
// first-failure record (they write no last sequence and no max/min). row()
// publishes a tagged value only when its tag is the current session.
//
// THE GUARANTEE: a stale write (one whose session has ended, including one that
// passed its check and lost a race with a disable/enable) may land in storage
// but is never published; it is counted in staleSessionWrites().
//
// The first failure has two single-writer records, one per writer thread (the
// video thread's: missed deadlines and drops, claimed once per session; the
// setter thread's: consumer drops, the earliest delivery sequence the consumer
// reported, Task 8), each published seqlock-style under its session tag. row() shows the earlier of the current session's two (by
// delivery sequence; the video thread's on a tie).
//
// Consistency (review round 2). row() reads enabled and the session before
// and after the fields; if either changed (a disable/enable overlapped the
// snapshot) the row is marked !consistent: its counts are not published for
// that snapshot and no defect is counted.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace corevideo::core {

enum class ProgramOutputId : std::uint8_t { Recording, Rtmp, Srt, Hls, Ndi, VirtualCamera, Display, MultiviewPgm, Count };

inline const char* programOutputName(ProgramOutputId id) {
  switch (id) {
    case ProgramOutputId::Recording: return "recording";
    case ProgramOutputId::Rtmp: return "rtmp";
    case ProgramOutputId::Srt: return "srt";
    case ProgramOutputId::Hls: return "hls";
    case ProgramOutputId::Ndi: return "ndi";
    case ProgramOutputId::VirtualCamera: return "virtualCamera";
    case ProgramOutputId::Display: return "display";
    case ProgramOutputId::MultiviewPgm: return "multiviewPgm";
    case ProgramOutputId::Count: break;
  }
  return "";
}

// Retired (review round 1): the consumer's generation stopped with the slot
// still in its hands (a display export abandoned by a resize or a stop).
enum class ProgramOutputDrop : std::uint8_t {
  NoPicture, PoolExhausted, ConsumerQueueFull, ConsumerNotReady, EncoderBusy, AppendFailed, PacerRejected, Retired, Count
};

inline const char* programOutputDropName(ProgramOutputDrop drop) {
  switch (drop) {
    case ProgramOutputDrop::NoPicture: return "noPicture";
    case ProgramOutputDrop::PoolExhausted: return "poolExhausted";
    case ProgramOutputDrop::ConsumerQueueFull: return "consumerQueueFull";
    case ProgramOutputDrop::ConsumerNotReady: return "consumerNotReady";
    case ProgramOutputDrop::EncoderBusy: return "encoderBusy";
    case ProgramOutputDrop::AppendFailed: return "appendFailed";
    case ProgramOutputDrop::PacerRejected: return "pacerRejected";
    case ProgramOutputDrop::Retired: return "retired";
    case ProgramOutputDrop::Count: break;
  }
  return "";
}

// One 60 Hz period, rounded up: an output must accept a slot before the next
// slot's deadline (spec 6.7, decision D8). The only place this number appears.
inline constexpr std::int64_t kProgramOutputAcceptBudget100ns = 166'667;

// Test-only seams (structural rule: nothing outside native/tests sets them; no
// env, command or config reaches them). Null is disarmed; production pays one
// relaxed load per setter call and per row read.
struct ProgramOutputLedgerFaultInjection {
  using Hook = void (*)(void* context);
  // Between a setter's session check and its writes.
  static inline std::atomic<Hook> afterSessionCheck{nullptr};
  // In row(), between the settled fields and the eligible read.
  static inline std::atomic<Hook> duringRowReset{nullptr};
  static inline std::atomic<Hook> duringRowRead{nullptr};
  static inline std::atomic<void*> context{nullptr};
};

inline constexpr std::size_t kProgramOutputCount = static_cast<std::size_t>(ProgramOutputId::Count);
inline constexpr std::size_t kProgramOutputDropCount = static_cast<std::size_t>(ProgramOutputDrop::Count);

struct ProgramOutputRow {
  bool enabled = false;
  std::uint64_t eligible = 0, accepted = 0, completed = 0, missedDeadline = 0;
  std::array<std::uint64_t, kProgramOutputDropCount> drops{};
  std::int64_t maxLateness100ns = 0;  // meaningful only when accepted > 0
  std::int64_t firstFailureSequence = -1;
  const char* firstFailureReason = "";
  std::int64_t lastSequence = 0;
  bool completedMeasured = false;
  const char* completionEvidence = "unverified";
  // False when a disable/enable overlapped the read: the counts belong to no
  // single session and are not published (review round 2).
  bool consistent = true;

  std::uint64_t dropTotal() const {
    std::uint64_t total = 0;
    for (const auto count : drops) total += count;
    return total;
  }
  std::uint64_t settled() const { return (completedMeasured ? completed : 0) + dropTotal(); }
  // A defect (see the ordering note above), never a reading to clamp.
  bool settledExceedsEligible() const { return settled() > eligible; }
  // inFlight is stated only when completion is measured and the row reconciles.
  bool inFlightKnown() const { return completedMeasured && !settledExceedsEligible(); }
  // eligible - completed - sum(drops) when inFlightKnown(); 0 otherwise (the
  // caller publishes null then).
  std::uint64_t inFlight() const { return inFlightKnown() ? eligible - settled() : 0; }
};

class ProgramOutputLedger {
 public:
  ProgramOutputLedger() = default;
  ProgramOutputLedger(const ProgramOutputLedger&) = delete;
  ProgramOutputLedger& operator=(const ProgramOutputLedger&) = delete;

  // Enabling a disabled output starts a new session: every count of that row
  // returns to 0 and session(id) moves. Enabling an enabled one changes nothing.
  // Disabling keeps the last session's counts for reading and ignores every
  // write until re-enabled.
  void setEnabled(ProgramOutputId id, bool enabled) {
    Row& r = at(id);
    const bool was = r.enabled.load(std::memory_order_relaxed);
    if (enabled == was) return;
    if (enabled) {
      // The new session number first: from here on a write tagged with the old
      // one is invisible, whatever the reset below has reached.
      r.session.fetch_add(1, std::memory_order_acq_rel);
      // Task 7 review N1 (RULE, keep it): a release fence between the new
      // session number and the reset. The fetch_add's own release orders only
      // what came BEFORE it; the relaxed reset stores below could otherwise
      // become visible first on a weakly ordered CPU (Apple Silicon), and a
      // reader could see `eligible` back at 0 and still read the OLD session on
      // both of its checks, publishing a reset row as consistent. With the
      // fence, a reader whose acquire load of `eligible` sees a reset value
      // also sees the new session on its closing check (row() re-reads it after
      // an acquire fence) and marks the snapshot !consistent.
      std::atomic_thread_fence(std::memory_order_release);
      reset(r);
    }
    r.enabled.store(enabled, std::memory_order_release);
    if (enabled) r.publishedSession.store(r.session.load(std::memory_order_relaxed), std::memory_order_release);
  }

  // The current session of this output (moves on every enable).
  std::uint64_t session(ProgramOutputId id) const { return at(id).session.load(std::memory_order_acquire); }

  void eligible(ProgramOutputId id, std::int64_t deliverySequence) {
    Row& r = at(id);
    if (!r.enabled.load(std::memory_order_acquire)) return;
    r.eligible.fetch_add(1, std::memory_order_release);
    noteSequence(r, deliverySequence);
  }

  // Lateness = acceptedAt - timeline (the slot's scheduled deadline, both on the
  // steady clock in 100 ns units). Strictly greater than the budget is a miss.
  void accepted(ProgramOutputId id, std::int64_t deliverySequence, std::int64_t timelineTimestamp100ns,
                std::int64_t acceptedAt100ns) {
    Row& r = at(id);
    if (!r.enabled.load(std::memory_order_acquire)) return;
    const std::int64_t lateness = acceptedAt100ns - timelineTimestamp100ns;
    const std::uint64_t before = r.accepted.load(std::memory_order_relaxed);  // single writer for this group
    if (before == 0 || lateness > r.maxLateness100ns.load(std::memory_order_relaxed))
      r.maxLateness100ns.store(lateness, std::memory_order_relaxed);
    if (lateness > kProgramOutputAcceptBudget100ns) r.missedDeadline.fetch_add(1, std::memory_order_relaxed);
    r.accepted.store(before + 1, std::memory_order_release);  // publishes the lateness above
    noteSequence(r, deliverySequence);
    if (lateness > kProgramOutputAcceptBudget100ns)
      claim(r.videoFailure, r.session.load(std::memory_order_relaxed), deliverySequence, "missedDeadline");
  }

  void dropped(ProgramOutputId id, ProgramOutputDrop reason, std::int64_t deliverySequence, std::uint64_t count = 1) {
    Row& r = at(id);
    if (!r.enabled.load(std::memory_order_acquire) || count == 0 || reason >= ProgramOutputDrop::Count) return;
    r.drops[static_cast<std::size_t>(reason)].fetch_add(count, std::memory_order_release);
    noteSequence(r, deliverySequence);
    claim(r.videoFailure, r.session.load(std::memory_order_relaxed), deliverySequence, programOutputDropName(reason));
  }

  // The bounded Stop drain can end before the final admitted slots arrive.
  // Settle them once at the barrier. They have no delivery sequence yet.
  void retireUndelivered(ProgramOutputId id, std::uint64_t count) {
    Row& r = at(id);
    if (!r.enabled.load(std::memory_order_acquire)) return;
    r.eligible.fetch_add(count, std::memory_order_release);
    r.drops[static_cast<std::size_t>(ProgramOutputDrop::Retired)].fetch_add(count, std::memory_order_release);
  }

  // The output's own completion counter for `session`, read at snapshot time.
  // `evidence` must be a string literal (it is published as is). Returns false,
  // and counts it, when the output is disabled or `session` is not current.
  bool setCompleted(ProgramOutputId id, std::uint64_t session, std::uint64_t completedThisSession,
                    const char* evidence) {
    Row& r = at(id);
    if (!current(r, session)) return stale();
    afterSessionCheck();
    r.completedSession.store(0, std::memory_order_relaxed);  // seqlock: invalid while writing
    std::atomic_thread_fence(std::memory_order_release);
    r.completionEvidence.store(evidence ? evidence : "unverified", std::memory_order_relaxed);
    r.completed.store(completedThisSession, std::memory_order_relaxed);
    r.completedSession.store(session, std::memory_order_release);  // publishes both above
    // It landed tagged with its own session: if that session ended meanwhile the
    // value is never published, and the write is counted as stale.
    if (!current(r, session)) return stale();
    return true;
  }

  // A loss the consumer counts itself (a sink queue drop): absolute for
  // `session`, not incremental. `firstDropSequence` is the delivery sequence of
  // the first frame the consumer lost under `reason` in this session, as the
  // consumer recorded it (Task 8, review N2: never inferred here from the video
  // thread's last sequence). The consumer's first failure is the EARLIEST
  // sequence reported with a non-zero total, so a reason reported later can
  // still name an earlier frame. A sequence <= 0 means the consumer does not
  // know it: the drops count, and no first failure is claimed from them.
  // Returns false, and counts it, when disabled or `session` is not current.
  bool setConsumerDrops(ProgramOutputId id, std::uint64_t session, ProgramOutputDrop reason,
                        std::uint64_t totalThisSession, std::int64_t firstDropSequence) {
    Row& r = at(id);
    if (reason >= ProgramOutputDrop::Count) return false;
    if (!current(r, session)) return stale();
    afterSessionCheck();
    const auto i = static_cast<std::size_t>(reason);
    r.consumerDropsSession[i].store(0, std::memory_order_relaxed);  // seqlock: invalid while writing
    std::atomic_thread_fence(std::memory_order_release);
    r.consumerDrops[i].store(totalThisSession, std::memory_order_relaxed);
    r.consumerDropsSession[i].store(session, std::memory_order_release);
    if (totalThisSession > 0 && firstDropSequence > 0)
      claimEarliest(r.consumerFailure, session, firstDropSequence, programOutputDropName(reason));
    if (!current(r, session)) return stale();  // landed under an ended session: never published
    return true;
  }

  ProgramOutputRow row(ProgramOutputId id) const {
    const Row& r = at(id);
    ProgramOutputRow out;
    // The new session is reserved before its counters reset. Until enabled
    // and published below, even a reader wholly inside that interval must
    // reject the mixture of old drops and a reset eligible count.
    const auto published = r.publishedSession.load(std::memory_order_acquire);
    const std::uint64_t session = r.session.load(std::memory_order_acquire);
    const bool enabledBefore = r.enabled.load(std::memory_order_acquire);
    // Settled fields first (acquire), eligible last: see the ordering note.
    // Session 0 is "never enabled": no tag can belong to it.
    if (session != 0) {
      const std::uint64_t tag = r.completedSession.load(std::memory_order_acquire);
      const std::uint64_t completed = r.completed.load(std::memory_order_relaxed);
      const char* evidence = r.completionEvidence.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (tag == session && r.completedSession.load(std::memory_order_relaxed) == session) {
        out.completedMeasured = true;
        out.completed = completed;
        out.completionEvidence = evidence;
      }
    }
    for (std::size_t i = 0; i < kProgramOutputDropCount; ++i) {
      out.drops[i] = r.drops[i].load(std::memory_order_acquire);
      if (session == 0) continue;
      const std::uint64_t tag = r.consumerDropsSession[i].load(std::memory_order_acquire);
      const std::uint64_t consumer = r.consumerDrops[i].load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (tag == session && r.consumerDropsSession[i].load(std::memory_order_relaxed) == session)
        out.drops[i] += consumer;
    }
    out.accepted = r.accepted.load(std::memory_order_acquire);  // before its lateness
    out.maxLateness100ns = r.maxLateness100ns.load(std::memory_order_relaxed);
    out.missedDeadline = r.missedDeadline.load(std::memory_order_relaxed);
    std::int64_t videoSequence = -1, consumerSequence = -1;
    const char* videoReason = "";
    const char* consumerReason = "";
    const bool video = read(r.videoFailure, session, videoSequence, videoReason);
    const bool consumer = read(r.consumerFailure, session, consumerSequence, consumerReason);
    if (video && (!consumer || videoSequence <= consumerSequence)) {
      out.firstFailureSequence = videoSequence;
      out.firstFailureReason = videoReason;
    } else if (consumer) {
      out.firstFailureSequence = consumerSequence;
      out.firstFailureReason = consumerReason;
    }
    out.lastSequence = r.lastSequence.load(std::memory_order_relaxed);
    if (auto hook = ProgramOutputLedgerFaultInjection::duringRowRead.load(std::memory_order_relaxed))
      hook(ProgramOutputLedgerFaultInjection::context.load(std::memory_order_relaxed));
    out.eligible = r.eligible.load(std::memory_order_acquire);
    std::atomic_thread_fence(std::memory_order_acquire);
    out.enabled = r.enabled.load(std::memory_order_relaxed);
    // Task 8 review round 1: a row that stayed disabled (a closed recording take)
    // is consistent too: its last session's counts, unchanged during the read.
    out.consistent = published == session && enabledBefore == out.enabled && r.session.load(std::memory_order_relaxed) == session;
    // A defect only in a snapshot that belongs to one live session.
    if (out.consistent && out.settledExceedsEligible()) noteInFlightDefect();
    return out;
  }

  // Snapshots that found more settled than eligible on a row (must stay 0).
  // Callers that build a row from other counters (the display row) report
  // theirs through noteInFlightDefect().
  std::uint64_t inFlightDefects() const { return inFlightDefects_.load(std::memory_order_relaxed); }
  void noteInFlightDefect() const { inFlightDefects_.fetch_add(1, std::memory_order_relaxed); }
  // Session writes dropped because their session had ended (or the output was off).
  std::uint64_t staleSessionWrites() const { return staleSessionWrites_.load(std::memory_order_relaxed); }

 private:
  // One first-failure record, written by ONE thread, published seqlock-style:
  // `session` is 0 while it is written and the claiming session after.
  struct FailureRecord {
    std::atomic<std::uint64_t> claimed{0};  // the writer's own: the last session it claimed for
    std::atomic<std::uint64_t> session{0};
    std::atomic<std::int64_t> sequence{-1};
    std::atomic<const char*> reason{""};
  };
  struct Row {
    std::atomic<bool> enabled{false};
    std::atomic<std::uint64_t> publishedSession{0};
    std::atomic<std::uint64_t> session{0};
    std::atomic<std::uint64_t> eligible{0}, accepted{0}, missedDeadline{0};
    std::array<std::atomic<std::uint64_t>, kProgramOutputDropCount> drops{};
    std::atomic<std::int64_t> maxLateness100ns{0};
    FailureRecord videoFailure, consumerFailure;  // one writer each
    std::atomic<std::int64_t> lastSequence{0};
    // Session-tagged values (setCompleted / setConsumerDrops). Sessions start
    // at 1 (the first enable), so an untouched tag (0) means "not reported".
    std::atomic<std::uint64_t> completed{0}, completedSession{0};
    std::atomic<const char*> completionEvidence{"unverified"};
    std::array<std::atomic<std::uint64_t>, kProgramOutputDropCount> consumerDrops{}, consumerDropsSession{};
  };

  Row& at(ProgramOutputId id) { return rows_[index(id)]; }
  const Row& at(ProgramOutputId id) const { return rows_[index(id)]; }
  static std::size_t index(ProgramOutputId id) {
    const auto i = static_cast<std::size_t>(id);
    return i < kProgramOutputCount ? i : 0;
  }
  static bool current(const Row& r, std::uint64_t session) {
    return r.enabled.load(std::memory_order_acquire) && r.session.load(std::memory_order_acquire) == session;
  }
  bool stale() {
    staleSessionWrites_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  // Only the video-thread counters: every session-tagged value (completion,
  // consumer drops, both failure records) is hidden by the new session number.
  static void reset(Row& r) {
    r.eligible.store(0, std::memory_order_relaxed);
    if (auto hook = ProgramOutputLedgerFaultInjection::duringRowReset.load(std::memory_order_relaxed))
      hook(ProgramOutputLedgerFaultInjection::context.load(std::memory_order_relaxed));
    r.accepted.store(0, std::memory_order_relaxed);
    r.missedDeadline.store(0, std::memory_order_relaxed);
    for (auto& drop : r.drops) drop.store(0, std::memory_order_relaxed);
    r.maxLateness100ns.store(0, std::memory_order_relaxed);
    r.lastSequence.store(0, std::memory_order_relaxed);  // the failure records are hidden by the new session
  }

  static void noteSequence(Row& r, std::int64_t sequence) {
    if (sequence > r.lastSequence.load(std::memory_order_relaxed))
      r.lastSequence.store(sequence, std::memory_order_relaxed);
  }

  // First failure of `session` for this record's writer: claimed once; a claim
  // for an older session than one already claimed (a stale writer) is refused.
  static void claim(FailureRecord& f, std::uint64_t session, std::int64_t sequence, const char* reason) {
    if (session == 0 || f.claimed.load(std::memory_order_relaxed) >= session) return;
    f.claimed.store(session, std::memory_order_relaxed);
    f.session.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    f.sequence.store(sequence, std::memory_order_relaxed);
    f.reason.store(reason, std::memory_order_relaxed);
    f.session.store(session, std::memory_order_release);
  }
  // The setter thread's record (single writer): the earliest sequence reported
  // for `session`. A report for an older session than one already claimed (a
  // stale writer) is refused; within the session only an earlier sequence
  // rewrites it.
  static void claimEarliest(FailureRecord& f, std::uint64_t session, std::int64_t sequence, const char* reason) {
    if (session == 0) return;
    const std::uint64_t claimed = f.claimed.load(std::memory_order_relaxed);
    if (claimed > session) return;
    if (claimed == session && f.sequence.load(std::memory_order_relaxed) <= sequence) return;
    f.claimed.store(session, std::memory_order_relaxed);
    f.session.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    f.sequence.store(sequence, std::memory_order_relaxed);
    f.reason.store(reason, std::memory_order_relaxed);
    f.session.store(session, std::memory_order_release);
  }
  static bool read(const FailureRecord& f, std::uint64_t session, std::int64_t& sequence, const char*& reason) {
    if (session == 0) return false;
    const std::uint64_t tag = f.session.load(std::memory_order_acquire);
    const std::int64_t s = f.sequence.load(std::memory_order_relaxed);
    const char* why = f.reason.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (tag != session || f.session.load(std::memory_order_relaxed) != session) return false;
    sequence = s;
    reason = why;
    return true;
  }
  static void afterSessionCheck() {
    if (auto hook = ProgramOutputLedgerFaultInjection::afterSessionCheck.load(std::memory_order_relaxed))
      hook(ProgramOutputLedgerFaultInjection::context.load(std::memory_order_relaxed));
  }

  std::array<Row, kProgramOutputCount> rows_{};
  mutable std::atomic<std::uint64_t> inFlightDefects_{0};
  std::atomic<std::uint64_t> staleSessionWrites_{0};
};

}  // namespace corevideo::core
