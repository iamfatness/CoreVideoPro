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

// The only place a requested depth is narrowed. Depth 1 is out of scope.
int normalizeProgramBufferDepth(int requested);

constexpr int kProgramSlotHeadroom = 3;
constexpr int kEncoderSlotHeadroom = 2;
constexpr int programSlotCapacity(int depth) { return depth + kProgramSlotHeadroom + kEncoderSlotHeadroom; }
constexpr int deliveredFifoCapacity(int depth) { return depth + 2; }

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

enum class ProgramLeaseKind : std::uint8_t { Delivered, Display, Encoder, Monitor, Count };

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
  void release(const ProgramTicket&, ProgramLeaseKind);
  void countFifoDrop();
  // Only GenerationChange is valid here.
  void refuse(std::int64_t productionSlot, ProgramAdmitRefusal reason);
  // Outcome A (steady_clock advances in sleep): slots whose deadline lies in
  // [fromNs, toNs] are classified HostSleep at the next decide that reaches them.
  void relabelHostSleep(std::int64_t fromNs, std::int64_t toNs);
  // Outcome B (steady_clock stops in sleep): counts `slots` HostSleep underruns
  // now, without touching the timeline.
  void countUnskippedHostSleep(std::int64_t slots);

  std::optional<std::int64_t> nextDeadlineNs() const;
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
  ProgramMissReason ticketMissReason(const Ticket&, std::uint64_t gpuSignalledValue) const;

  const int depth_;
  const int capacity_;
  std::optional<ProgramPlayoutTimeline> timeline_;
  std::vector<Ticket> tickets_;
  std::vector<RefusedSlot> refused_;
  int refusedHead_ = 0;
  bool stopped_ = false;  // set by stop() (Task 2)
  std::int64_t lastAdmittedSlot_ = -1;
  bool hostSleepPending_ = false;
  std::int64_t hostSleepFromNs_ = 0, hostSleepToNs_ = 0;
  ProgramScheduleCounters counters_;
};

}  // namespace corevideo::core
