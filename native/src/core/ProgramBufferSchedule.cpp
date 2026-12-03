#include "core/ProgramBufferSchedule.h"

#include <cassert>
#include <stdexcept>

namespace corevideo::core {

int normalizeProgramBufferDepth(int requested) { return requested == 2 ? 2 : 3; }

namespace {
constexpr int kMaxCapacity = 64;
std::size_t idx(ProgramMissReason r) { return static_cast<std::size_t>(r); }
std::size_t idx(ProgramAdmitRefusal r) { return static_cast<std::size_t>(r); }
std::size_t idx(ProgramLeaseKind k) { return static_cast<std::size_t>(k); }
}  // namespace

ProgramBufferSchedule::ProgramBufferSchedule(int depth, int capacity)
    : depth_(depth), capacity_(capacity) {
  // The timeline silently maps any depth other than 2 to 3; refuse that loudly.
  if (ProgramPlayoutTimeline(depth, 1).bufferFrames() != depth)
    throw std::invalid_argument("ProgramBufferSchedule: depth not representable by the timeline");
  if (capacity < depth + 1 || capacity > kMaxCapacity)
    throw std::invalid_argument("ProgramBufferSchedule: capacity out of range");
  tickets_.resize(static_cast<std::size_t>(capacity));
  refused_.resize(static_cast<std::size_t>(capacity));
}

ProgramBufferSchedule::Ticket* ProgramBufferSchedule::lookup(const ProgramTicket& t) {
  if (t.index < 0 || t.index >= capacity_) return nullptr;
  auto& ticket = tickets_[static_cast<std::size_t>(t.index)];
  if (ticket.state == State::Free || ticket.revision != t.revision) return nullptr;
  return &ticket;
}

void ProgramBufferSchedule::refuseAdmission(ProgramAdmitRefusal reason, bool overflow) {
  ++counters_.refusals[idx(reason)];
  if (overflow) ++counters_.overflows;
}

void ProgramBufferSchedule::rememberRefusedSlot(std::int64_t slot, ProgramMissReason reason) {
  refused_[static_cast<std::size_t>(refusedHead_)] = RefusedSlot{slot, reason};
  refusedHead_ = (refusedHead_ + 1) % capacity_;
}

ProgramAdmission ProgramBufferSchedule::admit(std::int64_t productionSlot, std::int64_t anchorNs,
                                              std::uint64_t unavailableMask) {
  ProgramAdmission out;
  auto refuse = [&](ProgramAdmitRefusal reason, bool overflow) {
    refuseAdmission(reason, overflow);
    out.refusal = reason;
    return out;
  };
  if (productionSlot < 0 || anchorNs <= 0) return refuse(ProgramAdmitRefusal::NoTiming, false);
  if (stopped_) return refuse(ProgramAdmitRefusal::Stopped, false);
  if (!timeline_) timeline_.emplace(depth_, anchorNs, productionSlot);
  if (anchorNs != timeline_->anchorNs()) return refuse(ProgramAdmitRefusal::AnchorMismatch, true);
  if (timeline_->isExpired(productionSlot)) return refuse(ProgramAdmitRefusal::Expired, true);
  if (productionSlot <= lastAdmittedSlot_) return refuse(ProgramAdmitRefusal::NotMonotonic, true);

  int chosen = -1;
  for (int i = 0; i < capacity_; ++i) {
    if (tickets_[static_cast<std::size_t>(i)].state != State::Free) continue;
    if ((unavailableMask >> i) & 1u) continue;
    chosen = i;
    break;
  }
  if (chosen < 0) {
    rememberRefusedSlot(productionSlot, ProgramMissReason::NoCapacity);
    return refuse(ProgramAdmitRefusal::NoCapacity, true);
  }

  auto& ticket = tickets_[static_cast<std::size_t>(chosen)];
  const auto revision = ticket.revision + 1;
  ticket = Ticket{};
  ticket.state = State::Admitted;
  ticket.revision = revision;
  ticket.slot = productionSlot;
  lastAdmittedSlot_ = productionSlot;
  ++counters_.admitted;
  ++counters_.occupancy;
  out.ticket = ProgramTicket{chosen, revision, productionSlot};
  out.deadlineNs = timeline_->deadlineNs(productionSlot);
  return out;
}

void ProgramBufferSchedule::submitted(const ProgramTicket& t, std::uint64_t gpuSignalValue,
                                      std::int64_t /*submittedNs*/) {
  auto* ticket = lookup(t);
  if (!ticket || ticket->state != State::Admitted) return;
  ticket->state = State::Submitted;
  ticket->signal = gpuSignalValue;
  ticket->wasSubmitted = true;
  ++counters_.submitted;
}

void ProgramBufferSchedule::gpuCompleted(const ProgramTicket& t, std::int64_t /*completedNs*/,
                                         bool /*ok: failure handling arrives with Task 2*/) {
  auto* ticket = lookup(t);
  if (!ticket || !ticket->wasSubmitted || ticket->gpuDone) return;
  ticket->gpuDone = true;
  if (ticket->state == State::Submitted) {
    ticket->state = State::GpuComplete;
    return;
  }
  if (ticket->state == State::Terminal) {
    if (ticket->slotDecided) ++counters_.lateGpuCompletions;
    tryFree(*ticket);
  }
}

void ProgramBufferSchedule::ready(const ProgramTicket& t, std::int64_t /*readyNs*/) {
  auto* ticket = lookup(t);
  if (!ticket || ticket->state != State::GpuComplete) return;
  ticket->state = State::Ready;
}

void ProgramBufferSchedule::abandon(const ProgramTicket& t) {
  auto* ticket = lookup(t);
  if (!ticket) return;
  switch (ticket->state) {
    case State::Admitted: case State::Submitted: case State::GpuComplete: case State::Ready:
      ticket->state = State::Terminal;  // its slot will count NeverProduced
      tryFree(*ticket);
      break;
    default:
      break;
  }
}

void ProgramBufferSchedule::tryFree(Ticket& ticket) {
  if (ticket.state != State::Terminal) return;
  if (ticket.wasSubmitted && !ticket.gpuDone) return;
  for (const auto lease : ticket.leases)
    if (lease > 0) return;
  ticket.state = State::Free;
  --counters_.occupancy;
}

void ProgramBufferSchedule::release(const ProgramTicket& t, ProgramLeaseKind kind) {
  auto* ticket = lookup(t);
  if (!ticket || kind != ProgramLeaseKind::Delivered) return;  // other kinds arrive with Task 2
  auto& lease = ticket->leases[idx(kind)];
  if (lease <= 0) return;
  --lease;
  if (ticket->state == State::Delivering) ticket->state = State::Terminal;
  tryFree(*ticket);
}

void ProgramBufferSchedule::countFifoDrop() {
  ++counters_.fifoDrops;
  ++counters_.overflows;
}

void ProgramBufferSchedule::refuse(std::int64_t productionSlot, ProgramAdmitRefusal reason) {
  assert(reason == ProgramAdmitRefusal::GenerationChange);
  if (reason != ProgramAdmitRefusal::GenerationChange) return;
  refuseAdmission(reason, true);
  rememberRefusedSlot(productionSlot, ProgramMissReason::GenerationChange);
}

void ProgramBufferSchedule::relabelHostSleep(std::int64_t fromNs, std::int64_t toNs) {
  if (toNs < fromNs) return;
  if (!hostSleepPending_) {
    hostSleepPending_ = true;
    hostSleepFromNs_ = fromNs;
    hostSleepToNs_ = toNs;
    return;
  }
  if (fromNs < hostSleepFromNs_) hostSleepFromNs_ = fromNs;
  if (toNs > hostSleepToNs_) hostSleepToNs_ = toNs;
}

void ProgramBufferSchedule::countUnskippedHostSleep(std::int64_t slots) {
  if (!timeline_ || stopped_ || slots <= 0) return;
  recordMiss(-1, 0, ProgramMissReason::HostSleep, static_cast<std::uint64_t>(slots));
  counters_.underruns += static_cast<std::uint64_t>(slots);
}

void ProgramBufferSchedule::recordMiss(std::int64_t slot, std::int64_t nowNs,
                                       ProgramMissReason reason, std::uint64_t count) {
  if (count == 0) return;
  counters_.misses[idx(reason)] += count;
  ProgramMissRecord record{slot, slot >= 0 && timeline_ ? timeline_->deadlineNs(slot) : 0, nowNs, reason};
  if (!counters_.anyMiss) {
    counters_.anyMiss = true;
    counters_.firstMiss = record;
  }
  counters_.latestMiss = record;
}

ProgramMissReason ProgramBufferSchedule::ticketMissReason(const Ticket& ticket,
                                                          std::uint64_t gpuSignalledValue) const {
  switch (ticket.state) {
    case State::Ready: return ProgramMissReason::PublicationLate;
    case State::GpuComplete: return ProgramMissReason::PreparationLate;
    case State::Submitted:
      return gpuSignalledValue >= ticket.signal ? ProgramMissReason::CompletionPending
                                                : ProgramMissReason::GpuLate;
    default: return ProgramMissReason::GpuLate;  // Admitted, never submitted
  }
}

ProgramDecision ProgramBufferSchedule::decide(std::int64_t nowNs, std::uint64_t gpuSignalledValue) {
  ProgramDecision out;
  if (!timeline_ || stopped_) return out;
  const auto nextDeadline = timeline_->nextDeadlineNs();
  if (nowNs < nextDeadline) {
    out.kind = ProgramDecision::Kind::Wait;
    out.untilNs = nextDeadline;
    return out;
  }
  const auto due = timeline_->takeDue(nowNs);
  if (!due) {  // unreachable while now >= nextDeadline; kept defensive
    out.kind = ProgramDecision::Kind::Wait;
    out.untilNs = timeline_->nextDeadlineNs();
    return out;
  }
  const std::int64_t target = due->slot;
  const std::int64_t first = target - due->skippedSlots;
  out.slot = target;
  out.deadlineNs = due->deadlineNs;
  out.skippedSlots = due->skippedSlots;

  // Host-sleep slots in [first, target]: deadlines are monotone in slot, so the
  // covered range is contiguous and found by binary search, O(log skipped).
  std::int64_t sleepLo = 0, sleepHi = -1;  // empty by default
  if (hostSleepPending_) {
    std::int64_t lo = first, hi = target + 1;  // first slot with deadline >= from
    while (lo < hi) {
      const auto mid = lo + (hi - lo) / 2;
      if (timeline_->deadlineNs(mid) >= hostSleepFromNs_) hi = mid; else lo = mid + 1;
    }
    sleepLo = lo;
    lo = first; hi = target + 1;  // first slot with deadline > to
    while (lo < hi) {
      const auto mid = lo + (hi - lo) / 2;
      if (timeline_->deadlineNs(mid) > hostSleepToNs_) hi = mid; else lo = mid + 1;
    }
    sleepHi = lo - 1;
  }
  const auto inSleep = [&](std::int64_t slot) { return slot >= sleepLo && slot <= sleepHi; };
  const std::uint64_t sleepCount = sleepHi >= sleepLo ? static_cast<std::uint64_t>(sleepHi - sleepLo + 1) : 0;

  // Target first: a Ready ticket outside any sleep interval delivers.
  Ticket* targetTicket = nullptr;
  int targetIndex = -1;
  for (int i = 0; i < capacity_; ++i) {
    auto& t = tickets_[static_cast<std::size_t>(i)];
    if (t.slotDecided || t.slot != target) continue;
    if (t.state == State::Admitted || t.state == State::Submitted ||
        t.state == State::GpuComplete || t.state == State::Ready) {
      targetTicket = &t;
      targetIndex = i;
      break;
    }
  }
  const bool deliver = targetTicket && targetTicket->state == State::Ready && !inSleep(target);
  const std::uint64_t totalMissed = static_cast<std::uint64_t>(due->skippedSlots) + (deliver ? 0 : 1);

  // Classify every live ticket whose slot was reached: O(capacity).
  std::uint64_t attributed = 0;
  std::uint64_t decidedMask = 0;  // tickets whose slot this decide reached (capacity <= 64)
  bool targetReasonSet = false;
  for (int i = 0; i < capacity_; ++i) {
    auto& t = tickets_[static_cast<std::size_t>(i)];
    if (t.slotDecided || t.slot < first || t.slot > target) continue;
    if (!(t.state == State::Admitted || t.state == State::Submitted ||
          t.state == State::GpuComplete || t.state == State::Ready)) continue;
    t.slotDecided = true;
    decidedMask |= std::uint64_t{1} << i;
    if (deliver && i == targetIndex) continue;
    const bool slept = inSleep(t.slot);
    const auto reason = slept ? ProgramMissReason::HostSleep : ticketMissReason(t, gpuSignalledValue);
    if (!slept) {
      recordMiss(t.slot, nowNs, reason, 1);
      ++attributed;
      if (reason == ProgramMissReason::GpuLate) ++counters_.deadlineMisses;
    }
    if (t.slot == target) { out.reason = reason; targetReasonSet = true; }
    t.state = State::Terminal;
    ++counters_.overflows;
    tryFree(t);
  }

  // Refused slots with no ticket, outside the sleep interval: O(capacity^2) worst
  // case over a ring of at most 64 entries, independent of the skipped count.
  for (int r = 0; r < capacity_; ++r) {
    const auto& entry = refused_[static_cast<std::size_t>(r)];
    if (entry.slot < first || entry.slot > target || inSleep(entry.slot)) continue;
    bool duplicate = false;
    for (int q = 0; q < r && !duplicate; ++q) duplicate = refused_[static_cast<std::size_t>(q)].slot == entry.slot;
    if (duplicate) continue;
    bool hadTicket = false;
    for (int i = 0; i < capacity_ && !hadTicket; ++i)
      hadTicket = ((decidedMask >> i) & 1u) && tickets_[static_cast<std::size_t>(i)].slot == entry.slot;
    if (hadTicket) continue;
    recordMiss(entry.slot, nowNs, entry.reason, 1);
    ++attributed;
    if (entry.slot == target) { out.reason = entry.reason; targetReasonSet = true; }
  }

  // Host-sleep slots (whatever their ticket state), then the rest NeverProduced.
  recordMiss(sleepLo, nowNs, ProgramMissReason::HostSleep, sleepCount);
  if (!targetReasonSet && !deliver && inSleep(target)) {
    out.reason = ProgramMissReason::HostSleep;
    targetReasonSet = true;
  }
  const std::uint64_t neverProduced = totalMissed - attributed - sleepCount;
  recordMiss(target, nowNs, ProgramMissReason::NeverProduced, neverProduced);
  if (!targetReasonSet) out.reason = ProgramMissReason::NeverProduced;

  if (deliver) {
    targetTicket->state = State::Delivering;
    ++targetTicket->leases[idx(ProgramLeaseKind::Delivered)];
    out.kind = ProgramDecision::Kind::Deliver;
    out.ticket = ProgramTicket{targetIndex, targetTicket->revision, target};
    out.deliverySequence = ++counters_.delivered;
    counters_.underruns += static_cast<std::uint64_t>(due->skippedSlots);
  } else {
    out.kind = ProgramDecision::Kind::Miss;
    counters_.underruns += static_cast<std::uint64_t>(due->skippedSlots) + 1;
  }

  if (hostSleepPending_ && timeline_->nextDeadlineNs() > hostSleepToNs_) hostSleepPending_ = false;
  return out;
}

std::optional<std::int64_t> ProgramBufferSchedule::nextDeadlineNs() const {
  if (!timeline_) return std::nullopt;
  return timeline_->nextDeadlineNs();
}

std::int64_t ProgramBufferSchedule::slotDeadlineNs(std::int64_t slot) const {
  return timeline_ ? timeline_->deadlineNs(slot) : 0;
}

bool ProgramBufferSchedule::isFree(int index) const {
  if (index < 0 || index >= capacity_) return false;
  return tickets_[static_cast<std::size_t>(index)].state == State::Free;
}

ProgramScheduleCounters ProgramBufferSchedule::counters() const { return counters_; }

}  // namespace corevideo::core
