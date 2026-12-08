#include "core/ProgramBufferSchedule.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace corevideo::core {

int normalizeProgramBufferDepth(int requested) { return requested == 2 ? 2 : 3; }

const char* programMissReasonName(ProgramMissReason reason) {
  switch (reason) {
    case ProgramMissReason::NeverProduced: return "neverProduced";
    case ProgramMissReason::GpuLate: return "gpuLate";
    case ProgramMissReason::CompletionPending: return "completionPending";
    case ProgramMissReason::PreparationLate: return "preparationLate";
    case ProgramMissReason::PublicationLate: return "publicationLate";
    case ProgramMissReason::NoCapacity: return "noCapacity";
    case ProgramMissReason::GenerationChange: return "generationChange";
    case ProgramMissReason::HostSleep: return "hostSleep";
    case ProgramMissReason::Failed: return "failed";
    case ProgramMissReason::Count: break;
  }
  return "unknown";
}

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
  undecidedAtStop_.reserve(static_cast<std::size_t>(capacity));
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

void ProgramBufferSchedule::forgetRefusedSlot(std::int64_t slot) {
  for (auto& entry : refused_)
    if (entry.slot == slot) entry.slot = -1;
}

void ProgramBufferSchedule::rememberRefusedSlot(std::int64_t slot, ProgramMissReason reason) {
  forgetRefusedSlot(slot);  // at most one entry per slot: the most recent refusal wins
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
  if (!counting()) return refuse(ProgramAdmitRefusal::Stopped, false);  // only Stopped after stop/failure
  if (productionSlot < 0 || anchorNs <= 0) return refuse(ProgramAdmitRefusal::NoTiming, false);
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
  forgetRefusedSlot(productionSlot);  // the slot now has a ticket; its fate is the ticket's
  ++counters_.admitted;
  ++counters_.occupancy;
  out.ticket = ProgramTicket{chosen, revision, productionSlot};
  out.deadlineNs = timeline_->deadlineNs(productionSlot);
  return out;
}

void ProgramBufferSchedule::submitted(const ProgramTicket& t, std::uint64_t gpuSignalValue,
                                      std::int64_t submittedNs) {
  auto* ticket = lookup(t);
  if (!ticket || ticket->wasSubmitted || ticket->abandoned) return;
  if (ticket->state == State::Admitted) {
    ticket->state = State::Submitted;
  } else if (ticket->state != State::Terminal) {
    return;
  }
  // A Terminal ticket here was decided while Admitted: it stays Terminal and is
  // released once this late GPU work completes.
  ticket->signal = gpuSignalValue;
  ticket->submittedNs = submittedNs;  // kept on the late-submit path too (watchdog)
  ticket->wasSubmitted = true;
  ++counters_.submitted;
  if (ticket->earlyCompletion) {  // the completion handler ran before submitted()
    ticket->earlyCompletion = false;
    applyCompletion(*ticket, ticket->earlyCompletedNs, ticket->earlyCompletionOk, /*early*/ true);
    if (ticket->earlyReady && ticket->state == State::GpuComplete) {
      ticket->state = State::Ready;
      ticket->readyNs = ticket->earlyReadyNs;
    }
    ticket->earlyReady = false;
  }
}

void ProgramBufferSchedule::gpuCompleted(const ProgramTicket& t, std::int64_t completedNs, bool ok) {
  auto* ticket = lookup(t);
  if (!ticket || ticket->gpuDone) return;
  if (!ticket->wasSubmitted) {
    // Accepted early: Metal may run the completion handler before the encoder
    // thread records submitted(). Applied when submitted() arrives.
    if (ticket->abandoned || ticket->earlyCompletion) return;
    ticket->earlyCompletion = true;
    ticket->earlyCompletionOk = ok;
    ticket->earlyCompletedNs = completedNs;
    return;
  }
  applyCompletion(*ticket, completedNs, ok, /*early*/ false);
}

void ProgramBufferSchedule::applyCompletion(Ticket& ticket, std::int64_t completedNs, bool ok, bool early) {
  ticket.gpuDone = true;
  ticket.gpuCompletedNs = completedNs;
  if (!ok) {
    failTicket(&ticket, ProgramFailure::GpuError, completedNs);
    return;
  }
  if (ticket.state == State::Submitted) {
    ticket.state = State::GpuComplete;
    return;
  }
  if (ticket.state == State::Terminal) {
    // A held early completion is late only if it finished after the slot's
    // deadline; the slot was missed because submitted() was recorded late.
    const bool late = ticket.slotDecided &&
                      (!early || !timeline_ || completedNs > timeline_->deadlineNs(ticket.slot));
    if (late && counting()) ++counters_.lateGpuCompletions;
    tryFree(ticket);
  }
}

void ProgramBufferSchedule::ready(const ProgramTicket& t, std::int64_t readyNs) {
  auto* ticket = lookup(t);
  if (!ticket) return;
  if (!ticket->wasSubmitted && ticket->earlyCompletion && ticket->earlyCompletionOk) {
    ticket->earlyReady = true;  // the completion handler ran before submitted(); applied there
    ticket->earlyReadyNs = readyNs;
    return;
  }
  if (ticket->state != State::GpuComplete) return;
  ticket->state = State::Ready;
  ticket->readyNs = readyNs;
}

void ProgramBufferSchedule::abandon(const ProgramTicket& t) {
  auto* ticket = lookup(t);
  if (!ticket) return;
  if (!ticket->wasSubmitted && ticket->earlyCompletion && !ticket->earlyCompletionOk) {
    // A held GPU error is never discarded by abandoning the ticket: fail and
    // quarantine before the ticket could be freed.
    ticket->abandoned = true;
    ticket->earlyCompletion = false;
    ticket->gpuDone = true;
    failTicket(ticket, ProgramFailure::GpuError, ticket->earlyCompletedNs);
    if (ticket->state != State::Delivering) ticket->state = State::Terminal;
    return;
  }
  switch (ticket->state) {
    case State::Admitted: case State::Submitted: case State::GpuComplete: case State::Ready:
      ticket->abandoned = true;
      ticket->state = State::Terminal;  // its slot will count NeverProduced
      tryFree(*ticket);
      break;
    case State::Terminal:  // decided while Admitted: the renderer gives the surface back
      ticket->abandoned = true;
      tryFree(*ticket);
      break;
    default:
      break;
  }
}

void ProgramBufferSchedule::tryFree(Ticket& ticket) {
  if (ticket.state != State::Terminal || ticket.quarantined) return;
  // Never submitted and never abandoned: the renderer may still be writing it.
  if (!ticket.wasSubmitted && !ticket.abandoned) return;
  if (ticket.wasSubmitted && !ticket.gpuDone) return;
  for (const auto lease : ticket.leases)
    if (lease > 0) return;
  ticket.state = State::Free;
  --counters_.occupancy;
}

bool ProgramBufferSchedule::retain(const ProgramTicket& t, ProgramLeaseKind kind) {
  if (kind >= ProgramLeaseKind::Count) return false;
  auto* ticket = lookup(t);  // null for a Free or reused (stale-revision) ticket
  if (!ticket) return false;
  ++ticket->leases[idx(kind)];
  return true;
}

void ProgramBufferSchedule::release(const ProgramTicket& t, ProgramLeaseKind kind) {
  if (kind >= ProgramLeaseKind::Count) return;
  auto* ticket = lookup(t);
  if (!ticket) {
    ++counters_.leaseOverReleases;  // the ticket was freed (or reused): this lease was already released
    return;
  }
  auto& lease = ticket->leases[idx(kind)];
  if (lease <= 0) {
    ++counters_.leaseOverReleases;
    return;
  }
  --lease;
  if (ticket->state == State::Delivering && ticket->leases[idx(ProgramLeaseKind::Delivered)] == 0)
    ticket->state = State::Terminal;
  tryFree(*ticket);
}

bool ProgramBufferSchedule::checkWatchdog(std::int64_t nowNs) {
  bool failedNow = false;
  for (auto& ticket : tickets_) {
    if (ticket.state == State::Free || ticket.quarantined) continue;
    if (!ticket.wasSubmitted || ticket.gpuDone) continue;  // any state, Terminal included
    if (nowNs - ticket.submittedNs < kProgramGpuWatchdogNs) continue;
    const bool wasFailed = failed();
    failTicket(&ticket, ProgramFailure::GpuTimeout, nowNs);
    if (!wasFailed && failed()) failedNow = true;
  }
  return failedNow;
}

void ProgramBufferSchedule::fail(ProgramFailure reason, std::int64_t nowNs) {
  failTicket(nullptr, reason, nowNs);
}

void ProgramBufferSchedule::failTicket(Ticket* ticket, ProgramFailure reason, std::int64_t nowNs) {
  if (reason == ProgramFailure::None) return;
  if (ticket) ticket->quarantined = true;  // never Free again
  if (failed()) return;                    // the first failure wins
  // A slot the timeline has passed was already counted exactly once (an abandoned
  // ticket's slot as NeverProduced), so it never adds a second, Failed underrun.
  if (ticket && !ticket->slotDecided && !stopped_ && timeline_ && !timeline_->isExpired(ticket->slot)) {
    ticket->slotDecided = true;
    ++counters_.misses[idx(ProgramMissReason::Failed)];
    ++counters_.underruns;
    const ProgramMissRecord record{ticket->slot, timeline_->deadlineNs(ticket->slot), nowNs,
                                   ProgramMissReason::Failed};
    noteMissRecords(record, record);
  }
  failure_ = reason;
  failureSlot_ = ticket ? ticket->slot : -1;
  retireUndecided();
}

void ProgramBufferSchedule::stop() {
  if (stopped_) return;
  // Resize hand-over (lostAtStop): the frames this stop abandons.
  if (counting()) {
    for (const auto& ticket : tickets_) {
      if (ticket.slotDecided) continue;
      if (ticket.state == State::Admitted || ticket.state == State::Submitted ||
          ticket.state == State::GpuComplete || ticket.state == State::Ready)
        undecidedAtStop_.push_back(ticket.slot);
    }
  }
  stopped_ = true;
  retireUndecided();
}

void ProgramBufferSchedule::retireUndecided() {
  // No slot will be decided again: let in-flight tickets drain. A ticket stays
  // held until it is submitted-and-completed or abandoned, and its leases released.
  for (auto& ticket : tickets_) {
    switch (ticket.state) {
      case State::Admitted: case State::Submitted: case State::GpuComplete: case State::Ready:
        ticket.state = State::Terminal;
        tryFree(ticket);
        break;
      default:
        break;
    }
  }
}

void ProgramBufferSchedule::countFifoDrop() {
  if (!counting()) return;
  ++counters_.fifoDrops;
  ++counters_.overflows;
}

void ProgramBufferSchedule::refuse(std::int64_t productionSlot, ProgramAdmitRefusal reason) {
  assert(reason == ProgramAdmitRefusal::GenerationChange);
  if (reason != ProgramAdmitRefusal::GenerationChange || !counting()) return;
  refuseAdmission(reason, true);
  rememberRefusedSlot(productionSlot, ProgramMissReason::GenerationChange);
}

std::size_t ProgramBufferSchedule::lostAtStop(ProgramLostSlot* out, std::size_t max) const {
  if (!stopped_ || !out) return 0;
  std::size_t n = 0;
  const auto ahead = [&](std::int64_t slot) { return slot >= 0 && (!timeline_ || !timeline_->isExpired(slot)); };
  for (const auto slot : undecidedAtStop_)
    if (ahead(slot) && n < max) out[n++] = ProgramLostSlot{slot, ProgramMissReason::GenerationChange};
  for (const auto& entry : refused_)
    if (ahead(entry.slot) && n < max) out[n++] = ProgramLostSlot{entry.slot, entry.reason};
  std::sort(out, out + n, [](const ProgramLostSlot& a, const ProgramLostSlot& b) { return a.slot < b.slot; });
  return n;
}

void ProgramBufferSchedule::inheritLostSlots(std::int64_t firstSlot, std::int64_t anchorNs,
                                             const ProgramLostSlot* slots, std::size_t count) {
  if (firstSlot < 0 || anchorNs <= 0 || !counting()) return;
  if (!timeline_) timeline_.emplace(depth_, anchorNs, firstSlot);
  const std::size_t from = count > static_cast<std::size_t>(capacity_) ? count - static_cast<std::size_t>(capacity_) : 0;
  for (std::size_t i = from; i < count; ++i)
    if (slots[i].slot >= firstSlot && !timeline_->isExpired(slots[i].slot))
      rememberRefusedSlot(slots[i].slot, slots[i].reason);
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
  if (!timeline_ || !counting() || slots <= 0) return;
  counters_.misses[idx(ProgramMissReason::HostSleep)] += static_cast<std::uint64_t>(slots);
  // No slot was skipped on the timeline, so the record names no slot.
  noteMissRecords(ProgramMissRecord{-1, 0, 0, ProgramMissReason::HostSleep},
                  ProgramMissRecord{-1, 0, 0, ProgramMissReason::HostSleep});
  counters_.underruns += static_cast<std::uint64_t>(slots);
}

void ProgramBufferSchedule::noteMissRecords(const ProgramMissRecord& lowest,
                                            const ProgramMissRecord& highest) {
  if (!counters_.anyMiss) {
    counters_.anyMiss = true;
    counters_.firstMiss = lowest;
  }
  counters_.latestMiss = highest;
}

ProgramMissReason ProgramBufferSchedule::ticketMissReason(const Ticket& ticket,
                                                          std::uint64_t gpuSignalledValue) const {
  if (timeline_ && (ticket.state == State::Ready || ticket.state == State::GpuComplete)) {
    // Judged at the deadline, not at the decision (the decision may run late).
    const auto deadline = timeline_->deadlineNs(ticket.slot);
    if (ticket.gpuCompletedNs > deadline) return ProgramMissReason::GpuLate;
    if (ticket.state == State::Ready && ticket.readyNs > deadline) return ProgramMissReason::PreparationLate;
  }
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
  if (!timeline_ || !counting()) return out;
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
  // Ready by the deadline, not merely by now: a late decision never delivers late.
  const bool deliver = targetTicket && targetTicket->state == State::Ready && !inSleep(target) &&
                       targetTicket->gpuCompletedNs <= due->deadlineNs &&
                       targetTicket->readyNs <= due->deadlineNs;
  const std::uint64_t totalMissed = static_cast<std::uint64_t>(due->skippedSlots) + (deliver ? 0 : 1);

  // Every missed slot is attributed exactly once. The lowest and highest missed
  // slots of this decide become firstMiss/latestMiss, so a delivered slot is never
  // named as missed and a missed target's record carries the decision's reason.
  std::int64_t lowSlot = -1, highSlot = -1;
  ProgramMissReason lowReason = ProgramMissReason::NeverProduced, highReason = lowReason;
  const auto note = [&](std::int64_t slot, ProgramMissReason reason) {
    if (lowSlot < 0 || slot < lowSlot) { lowSlot = slot; lowReason = reason; }
    if (highSlot < 0 || slot > highSlot) { highSlot = slot; highReason = reason; }
  };
  const auto count = [&](ProgramMissReason reason, std::uint64_t n) { counters_.misses[idx(reason)] += n; };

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
    if (!slept) {  // slept slots are counted in bulk below
      count(reason, 1);
      note(t.slot, reason);
      ++attributed;
      if (reason == ProgramMissReason::GpuLate) {
        ++counters_.deadlineMisses;
        // Its completion has already arrived, after the deadline.
        if (t.gpuDone) ++counters_.lateGpuCompletions;
      }
    }
    if (t.slot == target) { out.reason = reason; targetReasonSet = true; }
    t.state = State::Terminal;
    ++counters_.overflows;
    tryFree(t);
  }
  const auto decidedTicketAt = [&](std::int64_t slot) {
    for (int i = 0; i < capacity_; ++i)
      if (((decidedMask >> i) & 1u) && tickets_[static_cast<std::size_t>(i)].slot == slot) return true;
    return false;
  };

  // Refused slots with no ticket, outside the sleep interval. The ring holds at most
  // one entry per slot (the most recent refusal), so no deduplication is needed.
  std::uint64_t ringCountedMask = 0;
  for (int q = 0; q < capacity_; ++q) {
    const auto& entry = refused_[static_cast<std::size_t>(q)];
    if (entry.slot < first || entry.slot > target || inSleep(entry.slot)) continue;
    if (decidedTicketAt(entry.slot)) continue;
    ringCountedMask |= std::uint64_t{1} << q;
    count(entry.reason, 1);
    note(entry.slot, entry.reason);
    ++attributed;
    if (entry.slot == target) { out.reason = entry.reason; targetReasonSet = true; }
  }

  // Host-sleep slots (whatever their ticket state): a contiguous range.
  if (sleepCount > 0) {
    count(ProgramMissReason::HostSleep, sleepCount);
    note(sleepLo, ProgramMissReason::HostSleep);
    note(sleepHi, ProgramMissReason::HostSleep);
  }
  if (!targetReasonSet && !deliver && inSleep(target)) {
    out.reason = ProgramMissReason::HostSleep;
    targetReasonSet = true;
  }

  // The rest are NeverProduced. Their lowest and highest slots are found by walking
  // past attributed slots (at most 2 * capacity of them) and jumping the sleep range.
  const std::uint64_t neverProduced = totalMissed - attributed - sleepCount;
  if (neverProduced > 0) {
    count(ProgramMissReason::NeverProduced, neverProduced);
    const auto attributedAt = [&](std::int64_t slot) {
      if (deliver && slot == target) return true;
      if (decidedTicketAt(slot)) return true;
      for (int q = 0; q < capacity_; ++q)
        if (((ringCountedMask >> q) & 1u) && refused_[static_cast<std::size_t>(q)].slot == slot) return true;
      return false;
    };
    std::int64_t lo = first;
    while (lo <= target && (inSleep(lo) || attributedAt(lo))) lo = inSleep(lo) ? sleepHi + 1 : lo + 1;
    std::int64_t hi = target;
    while (hi >= first && (inSleep(hi) || attributedAt(hi))) hi = inSleep(hi) ? sleepLo - 1 : hi - 1;
    note(lo, ProgramMissReason::NeverProduced);
    note(hi, ProgramMissReason::NeverProduced);
  }
  if (!targetReasonSet) out.reason = ProgramMissReason::NeverProduced;

  if (lowSlot >= 0) {
    noteMissRecords(ProgramMissRecord{lowSlot, timeline_->deadlineNs(lowSlot), nowNs, lowReason},
                    ProgramMissRecord{highSlot, timeline_->deadlineNs(highSlot), nowNs, highReason});
  }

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

std::optional<std::int64_t> ProgramBufferSchedule::nextUndecidedSlot() const {
  if (!timeline_) return std::nullopt;
  return timeline_->nextSlot();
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
