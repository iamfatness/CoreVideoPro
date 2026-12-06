#pragma once
#include "core/ProgramPlayoutTimeline.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace corevideo::core {

// Portable Program-buffer schedule: admission, readiness and the deadline
// decision, with every missed slot attributed to exactly one reason. Shared by
// the macOS (Metal) Program buffer; mirrors the Windows rules in
// D3DProgramBuffer.h. Not thread-safe: the owning adapter guards it with one
// leaf lock. Nothing allocates after construction.
//
// Miss attribution: slots refused NoCapacity or GenerationChange are remembered
// in a fixed ring of `capacity` entries and later counted under that reason.
// Slots refused AnchorMismatch, NotMonotonic or Expired are deliberately not
// remembered; when their deadline passes they are counted NeverProduced.
// The ring keeps at most one entry per slot, the most recent refusal. A refused
// slot may still be admitted later (refusal does not advance the monotonic
// floor; GenerationChange in particular does not block admission). A successful
// admission erases the slot's ring entry, so from then on its fate is the
// ticket's: an abandoned retry counts NeverProduced, not the old refusal.
//
// Ticket lifetime (ruling R-buf2, Windows parity: a Writing slot is never freed):
// a ticket decided while still Admitted stays held until submitted() or
// abandon(), because the renderer may still be writing its surface. A late
// submit then holds it until gpuCompleted().
//
// lateGpuCompletions counts every GPU completion that arrives after its slot was
// decided without delivery, whatever the miss reason, including a slot missed as
// CompletionPending (signalled, handler not yet run) and a late submit of an
// Admitted miss. (Whether CompletionPending should feed gpuNotReady is parked
// for Task 3.)
//
// firstMiss / latestMiss name the lowest / highest missed slot of the decide
// that first / most recently missed, with that slot's own reason. A delivered
// slot is never named. countUnskippedHostSleep records slot -1 (no slot).
//
// Ring limits: the refused-slot ring has `capacity` entries. When more slots are
// refused than the ring holds before their deadlines pass, the oldest entries
// are overwritten and those slots are counted NeverProduced, not under their
// refusal reason. refuse() does not check expiry, so it may record a slot whose
// deadline has already been decided; that entry is never counted as a miss (the
// slot was counted when it was decided) and only occupies a ring entry until it
// is overwritten. The refusal and its overflow are still counted.
//
// A submitted ticket abandoned before its slot is decided is not a late
// completion: its slot counts NeverProduced, and its GPU completion, whenever it
// arrives, does not count lateGpuCompletions.
//
// A gpuCompleted() that arrives before submitted() (the Metal completion handler
// can win that race) is held and applied when submitted() arrives; it is never
// dropped, so the watchdog cannot later fail a healthy ticket. A ready() after
// it is held too and applied right after it, so the frame can still deliver at
// its deadline. A held completion that finished by the slot's deadline is not a
// late completion even if submitted() lands after the decision (that slot still
// misses: the decision saw an unsubmitted ticket). A held failed completion
// still fails the schedule if the ticket is abandoned instead of submitted.
//
// Readiness is judged at the deadline, not when decide() runs (ruling, Task 3
// review): a target delivers only if it is Ready, readyNs <= its deadline and
// it is outside any host-sleep interval. A frame completed after its deadline
// is never delivered, even if the delivery thread decides late. Otherwise a
// Ready or GpuComplete ticket whose GPU completed after its deadline misses as
// GpuLate (deadlineMisses and lateGpuCompletions both count, since the
// completion has already arrived), and one whose GPU was on time but whose
// ready() came after the deadline misses as PreparationLate. A skipped Ready
// ticket that was ready in time keeps PublicationLate.
//
// Leases: retain() succeeds only while the ticket is not Free and its revision
// is unchanged, so a late caller can never pin a slot that has been reused. A
// ticket becomes Free only after its GPU work completed (if submitted), it was
// submitted or abandoned, and every lease of every kind was released.
//
// Failure (fail(), a GPU error, or the watchdog): the failing ticket is
// quarantined and never becomes Free again. If its slot was not yet decided it
// counts one misses[Failed] and one underrun; a slot the timeline has already
// passed (for example an abandoned ticket's, counted NeverProduced) is never
// counted again. After failure, decide() returns
// Idle and admit() refuses Stopped. The first failure wins.
//
// Watchdog: any ticket whose GPU work was submitted and has not completed
// within 2 s of its submission fails the schedule with GpuTimeout. That includes
// a Terminal ticket whose slot was already decided as a miss, and a ticket
// submitted late (after its slot was decided); submittedNs is kept on both paths.
//
// Stop and failure: stop() is idempotent. After stop or failure no misses,
// underruns, overflows, refusals other than Stopped, FIFO drops or late
// completions are counted (spec 6.11). Counters already recorded are kept.
// submitted(), gpuCompleted(), abandon() and release() keep working so in-flight
// tickets drain: every undecided live ticket is retired at stop/failure and is
// freed once it is submitted-and-completed or abandoned, and its leases released.

// The only place a requested depth is narrowed. Depth 1 is out of scope.
int normalizeProgramBufferDepth(int requested);

// Holder inventory (spec 6.2, G8; macOS Stage 2 Task 3, restated by review
// round 1, R-B1). Beyond the `depth` slots waiting for their deadlines:
// 1 slot being written, kDisplaySlotPins (the display export holds one Display
// lease until its blit COMPLETES, even after a timeout, R-B2),
// kMonitorSlotPins (the multiview PGM cell: the Monitor lease always moves to
// the newest delivered slot, and the slot an in-flight monitor read still
// samples keeps its lease until that read ends, so two slots can be pinned at
// once), and 1 spare for a command buffer that completes late and keeps its
// slot (spec 6.4). Plus kEncoderSlotHeadroom for the stream encoder's leases.
// Without the spare, one late GPU completion while a stream, the export and
// both monitor pins are held would refuse the next render.
// Memory (1080p BGRA, 8'294'400 bytes a slot): depth 3 = 10 slots = 82.9 MB,
// depth 2 = 9 slots = 74.6 MB, per generation (plus one display surface).
constexpr int kDisplaySlotPins = 1;
constexpr int kMonitorSlotPins = 2;
constexpr int kProgramSlotHeadroom = 1 + kDisplaySlotPins + kMonitorSlotPins + 1;
constexpr int kEncoderSlotHeadroom = 2;
constexpr int programSlotCapacity(int depth) { return depth + kProgramSlotHeadroom + kEncoderSlotHeadroom; }
constexpr int deliveredFifoCapacity(int depth) { return depth + 2; }
// Stage 2 Task 8 (S5a): the recording derivative pool. Recording never holds a
// slot (G8): the slot's command buffer blits the Program into one of these
// pixel buffers, which then travels with the delivered packet only (review
// round 1: it is moved out of the slot's store at Deliver or at a Miss, and
// latest()/the displayed frame/MediaCore's lastProgramFrame_ never carry it).
// Every simultaneous holder at its bound:
//  - slots composed and not yet delivered: depth, plus the one being rendered
//    (recordingSlotsInFlight);
//  - the delivered FIFO: deliveredFifoCapacity(depth);
//  - a FIFO-overflow victim waiting in the graveyard for the render thread: 1;
//  - the frame in the video output thread's hands: 1;
//  - the recorder's queue (AsyncEncoderSink::Options::maxVideoQueue): 6;
//  - the writer: the frame being appended, the last appended picture it keeps
//    for the tail hold, and what AVAssetWriter / VideoToolbox still retain while
//    encoding (kRecorderWriterRetains, measured; see its comment).
inline constexpr int kRecorderQueueDepth = 6;
// Retains beyond the frame being appended: the writer's tail-hold picture (1)
// plus what VideoToolbox keeps while encoding. MEASURED (Task 8 review round 1,
// 2026-12-03, this Mac, 1080p60 H.264 through the production AsyncEncoderSink ->
// AVFoundation path, 600 frames at the Program rate, peak sampled every 200 us,
// MetalProgramBufferOutputs.DISABLED_RecordingWriterRetentionReport, two runs):
// peak held by queue + writer = 2 = the frame handed over + the tail hold, so
// VideoToolbox's own retention was never observed above 0. Tail hold 1 + the
// measured 0 + 1 tick of margin (the plan's measured-plus-one rule) = 2.
inline constexpr int kRecorderWriterRetains = 2;
constexpr int recordingSlotsInFlight(int depth) { return depth + 1; }
constexpr int recordingPoolCapacity(int depth) {
  return recordingSlotsInFlight(depth) + deliveredFifoCapacity(depth) + 1 /*graveyard*/ + 1 /*output thread*/ +
         kRecorderQueueDepth + 1 /*being appended*/ + kRecorderWriterRetains;
}

enum class ProgramAdmitRefusal : std::uint8_t {
  None, Stopped, NoTiming, AnchorMismatch, Expired, NotMonotonic, NoCapacity,
  GenerationChange,  // recorded only through refuse(), by the adapter during a resize
  Count
};

enum class ProgramMissReason : std::uint8_t {
  NeverProduced, GpuLate, CompletionPending, PreparationLate, PublicationLate, NoCapacity,
  GenerationChange,
  HostSleep,  // slot deadline passed while the host slept
  Failed, Count
};

// The camelCase name the snapshot publishes for a reason ("gpuLate", ...).
const char* programMissReasonName(ProgramMissReason reason);

enum class ProgramLeaseKind : std::uint8_t { Delivered, Display, Encoder, Monitor, Count };

enum class ProgramFailure : std::uint8_t { None, GpuError, GpuTimeout, Internal };

constexpr std::int64_t kProgramGpuWatchdogNs = 2'000'000'000;

struct ProgramTicket {
  int index = -1;
  std::uint64_t revision = 0;
  std::int64_t slot = -1;
  bool valid() const { return index >= 0; }
};

struct ProgramAdmission {
  ProgramTicket ticket;
  ProgramAdmitRefusal refusal = ProgramAdmitRefusal::None;
  std::int64_t deadlineNs = 0;
};

struct ProgramLostSlot {
  std::int64_t slot = -1;
  ProgramMissReason reason = ProgramMissReason::GenerationChange;
};

struct ProgramMissRecord {
  std::int64_t slot = -1, deadlineNs = 0, observedNs = 0;
  ProgramMissReason reason = ProgramMissReason::NeverProduced;
};

struct ProgramDecision {
  enum class Kind : std::uint8_t { Idle, Wait, Deliver, Miss } kind = Kind::Idle;
  ProgramTicket ticket;
  std::int64_t slot = -1, deadlineNs = 0, untilNs = 0, skippedSlots = 0;
  ProgramMissReason reason = ProgramMissReason::NeverProduced;
  std::uint64_t deliverySequence = 0;
};

struct ProgramScheduleCounters {
  std::uint64_t admitted = 0, submitted = 0, delivered = 0, underruns = 0, overflows = 0,
                deadlineMisses = 0, lateGpuCompletions = 0, fifoDrops = 0;
  // Review round 1 (finding 5): release() of a lease that is not held (a
  // double release, or a stale ticket). Clamped, never applied; must stay 0.
  // Counted after stop and failure too: it is a defect, not a miss.
  std::uint64_t leaseOverReleases = 0;
  std::array<std::uint64_t, static_cast<std::size_t>(ProgramMissReason::Count)> misses{};
  std::array<std::uint64_t, static_cast<std::size_t>(ProgramAdmitRefusal::Count)> refusals{};
  bool anyMiss = false;
  ProgramMissRecord firstMiss, latestMiss;
  int occupancy = 0;
};

class ProgramBufferSchedule {
 public:
  // `depth` must already be normalized; capacity must be in [depth + 1, 64].
  // Throws std::invalid_argument otherwise, including when the timeline would
  // silently rewrite the depth.
  ProgramBufferSchedule(int depth, int capacity);

  // Bit i of `unavailableMask` set means ticket i may not be chosen.
  ProgramAdmission admit(std::int64_t productionSlot, std::int64_t anchorNs,
                         std::uint64_t unavailableMask = 0);
  void submitted(const ProgramTicket&, std::uint64_t gpuSignalValue, std::int64_t submittedNs);
  void gpuCompleted(const ProgramTicket&, std::int64_t completedNs, bool ok);
  void ready(const ProgramTicket&, std::int64_t readyNs);
  void abandon(const ProgramTicket&);
  ProgramDecision decide(std::int64_t nowNs, std::uint64_t gpuSignalledValue);
  // Pins a live ticket. False for a Free or stale (reused) ticket.
  bool retain(const ProgramTicket&, ProgramLeaseKind);
  // Releasing a stale ticket, or a kind not held, changes nothing and counts
  // one leaseOverReleases.
  void release(const ProgramTicket&, ProgramLeaseKind);
  // True if this call failed the schedule with GpuTimeout.
  bool checkWatchdog(std::int64_t nowNs);
  void fail(ProgramFailure, std::int64_t nowNs);
  ProgramFailure failure() const { return failure_; }
  bool failed() const { return failure_ != ProgramFailure::None; }
  // The production slot of the ticket behind the first failure (GPU error or
  // watchdog); -1 for fail() without a ticket, or before any failure.
  std::int64_t failureSlot() const { return failureSlot_; }
  void stop();
  bool stopped() const { return stopped_; }
  void countFifoDrop();
  // Only GenerationChange is valid here.
  void refuse(std::int64_t productionSlot, ProgramAdmitRefusal reason);
  // Outcome A (steady_clock advances in sleep): slots whose deadline lies in
  // [fromNs, toNs] are classified HostSleep at the next decide that reaches them.
  void relabelHostSleep(std::int64_t fromNs, std::int64_t toNs);
  // Outcome B (steady_clock stops in sleep): counts `slots` HostSleep underruns
  // now, without touching the timeline.
  void countUnskippedHostSleep(std::int64_t slots);
  // The relabel window not yet passed by a decide (valid after stop() too, so
  // a resize can hand it to the successor). False when none is pending.
  bool pendingHostSleep(std::int64_t& fromNs, std::int64_t& toNs) const {
    if (!hostSleepPending_) return false;
    fromNs = hostSleepFromNs_;
    toNs = hostSleepToNs_;
    return true;
  }
  // Resize (Task 6). After stop(), the slots this schedule will now never
  // decide although it had a stake in them, sorted by slot: every live ticket
  // still undecided at stop() (a frame lost to the stop: GenerationChange) and
  // every refused slot still ahead of the timeline (its refusal reason,
  // GenerationChange or NoCapacity). A slot the renderer never offered is not
  // listed. Writes at most `max`; returns the number written.
  std::size_t lostAtStop(ProgramLostSlot* out, std::size_t max) const;
  // Resize: the replacement takes over from its stopped predecessor. Creates
  // the timeline at firstSlot (with anchorNs) when there is none, and
  // remembers each listed slot >= firstSlot with its reason, so it is counted
  // exactly once, here, under that reason; any other slot the timeline passes
  // before an admission (a render overrun) counts NeverProduced, as always. No
  // refusal or overflow is counted again (the predecessor counted them). At
  // most `capacity` listed slots (the latest) are remembered; an earlier one
  // still counts, as NeverProduced. firstSlot < 0 does nothing.
  void inheritLostSlots(std::int64_t firstSlot, std::int64_t anchorNs, const ProgramLostSlot* slots,
                        std::size_t count);

  std::optional<std::int64_t> nextDeadlineNs() const;
  // The first slot no decide has reached yet; nullopt before the timeline exists.
  std::optional<std::int64_t> nextUndecidedSlot() const;
  std::int64_t slotDeadlineNs(std::int64_t slot) const;  // 0 before the first admission
  bool isFree(int index) const;
  ProgramScheduleCounters counters() const;
  int depth() const { return depth_; }
  int capacity() const { return capacity_; }

 private:
  enum class State : std::uint8_t { Free, Admitted, Submitted, GpuComplete, Ready, Delivering, Terminal };
  struct Ticket {
    State state = State::Free;
    std::uint64_t revision = 0;
    std::int64_t slot = -1;
    std::uint64_t signal = 0;
    bool wasSubmitted = false;
    bool gpuDone = false;
    bool slotDecided = false;
    bool abandoned = false;
    bool quarantined = false;
    bool earlyCompletion = false;  // gpuCompleted() arrived before submitted()
    bool earlyCompletionOk = false;
    bool earlyReady = false;       // ready() arrived after an early completion, before submitted()
    std::int64_t earlyCompletedNs = 0;
    std::int64_t earlyReadyNs = 0;
    std::int64_t submittedNs = 0;
    std::int64_t gpuCompletedNs = 0;  // set with gpuDone, early path included
    std::int64_t readyNs = 0;         // set when the ticket becomes Ready
    std::array<int, static_cast<std::size_t>(ProgramLeaseKind::Count)> leases{};
  };
  struct RefusedSlot {
    std::int64_t slot = -1;
    ProgramMissReason reason = ProgramMissReason::NeverProduced;
  };

  Ticket* lookup(const ProgramTicket&);
  void refuseAdmission(ProgramAdmitRefusal reason, bool overflow);
  void rememberRefusedSlot(std::int64_t slot, ProgramMissReason reason);
  void tryFree(Ticket&);
  void forgetRefusedSlot(std::int64_t slot);
  void noteMissRecords(const ProgramMissRecord& lowest, const ProgramMissRecord& highest);
  void applyCompletion(Ticket&, std::int64_t completedNs, bool ok, bool early);
  void failTicket(Ticket*, ProgramFailure, std::int64_t nowNs);
  void retireUndecided();
  bool counting() const { return !stopped_ && failure_ == ProgramFailure::None; }
  ProgramMissReason ticketMissReason(const Ticket&, std::uint64_t gpuSignalledValue) const;

  const int depth_;
  const int capacity_;
  std::optional<ProgramPlayoutTimeline> timeline_;
  std::vector<Ticket> tickets_;
  std::vector<RefusedSlot> refused_;
  int refusedHead_ = 0;
  bool stopped_ = false;
  ProgramFailure failure_ = ProgramFailure::None;
  std::int64_t failureSlot_ = -1;
  std::vector<std::int64_t> undecidedAtStop_;  // live, undecided ticket slots captured by stop()
  std::int64_t lastAdmittedSlot_ = -1;
  bool hostSleepPending_ = false;
  std::int64_t hostSleepFromNs_ = 0, hostSleepToNs_ = 0;
  ProgramScheduleCounters counters_;
};

}  // namespace corevideo::core
