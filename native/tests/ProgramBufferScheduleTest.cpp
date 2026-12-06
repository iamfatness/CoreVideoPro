#include "core/ProgramBufferSchedule.h"
#include <gtest/gtest.h>
#include <cstdint>
#include <random>
#include <stdexcept>
// The in-tree gtest shim (tests/gtest/gtest.h) has no exception macros.
#ifndef EXPECT_THROW
#define EXPECT_THROW(statement, exception_type)                                  \
  do {                                                                           \
    bool cvThrewExpected = false;                                                \
    try { (void)(statement); } catch (const exception_type&) { cvThrewExpected = true; } catch (...) {} \
    EXPECT_TRUE(cvThrewExpected) << #statement " did not throw " #exception_type; \
  } while (0)
#endif
#ifndef EXPECT_NO_THROW
#define EXPECT_NO_THROW(statement)                                               \
  do {                                                                           \
    bool cvThrew = false;                                                        \
    try { (void)(statement); } catch (...) { cvThrew = true; }                   \
    EXPECT_FALSE(cvThrew) << #statement " threw";                                \
  } while (0)
#endif
using namespace corevideo::core;
using K = ProgramDecision::Kind;
namespace {
size_t r(ProgramMissReason x) { return static_cast<size_t>(x); }
size_t a(ProgramAdmitRefusal x) { return static_cast<size_t>(x); }
ProgramTicket readyAt(ProgramBufferSchedule& s, int64_t slot, uint64_t signal, int64_t anchor = 1000) {
  auto adm = s.admit(slot, anchor);
  EXPECT_EQ(adm.refusal, ProgramAdmitRefusal::None);
  s.submitted(adm.ticket, signal, 0);
  s.gpuCompleted(adm.ticket, 1, true);
  s.ready(adm.ticket, 1);
  return adm.ticket;
}
}  // namespace

TEST(ProgramBufferSchedule, DepthNormalizesOnlyToTwoOrThreeAndCapacityFollowsDepth) {
  EXPECT_EQ(normalizeProgramBufferDepth(2), 2);
  EXPECT_EQ(normalizeProgramBufferDepth(3), 3);
  EXPECT_EQ(normalizeProgramBufferDepth(1), 3);  // depth 1 is out of scope (owner, 2026-12-02)
  EXPECT_EQ(normalizeProgramBufferDepth(0), 3);
  EXPECT_EQ(normalizeProgramBufferDepth(4), 3);
  // depth + 5 + 2 (Stage 2 review round 1, R-B1: the Monitor lease can pin two
  // slots, so the headroom is 1 writing + 1 Display + 2 Monitor + 1 spare).
  EXPECT_EQ(programSlotCapacity(2), 9);
  EXPECT_EQ(programSlotCapacity(3), 10);
  EXPECT_EQ(deliveredFifoCapacity(3), 5);
  // Stage 2 Task 8 (review round 1): the recording pool covers every holder
  // (literals): depth + 1 composed and undelivered, the FIFO (depth + 2), one
  // graveyard victim, one on the output thread, the sink queue (6), one being
  // appended, the tail hold + VideoToolbox (2, measured + 1). Recording pins no
  // slot, so programSlotCapacity is unchanged by it.
  EXPECT_EQ(recordingPoolCapacity(3), 4 + 5 + 1 + 1 + 6 + 1 + 2);
  EXPECT_EQ(recordingPoolCapacity(2), 3 + 4 + 1 + 1 + 6 + 1 + 2);
}

// Stage 2 review round 1 (R-B1): the slot budget is the sum of every holder at
// its bound, and the schedule really admits that many. Literals, not the code
// under test: 1 slot being written, 1 Display (one export, held until its blit
// completes, R-B2), 2 Monitor (the newest delivered slot plus one an in-flight
// monitor read still samples), 2 Encoder (Task 9), 1 spare for a late GPU
// completion.
TEST(ProgramBufferSchedule, TheSlotBudgetHoldsEveryLeaseAtItsBoundPlusTheSpare) {
  EXPECT_EQ(kDisplaySlotPins, 1);
  EXPECT_EQ(kMonitorSlotPins, 2);
  EXPECT_EQ(kEncoderSlotHeadroom, 2);
  EXPECT_EQ(kProgramSlotHeadroom, 1 + 1 + 2 + 1);
  for (const int depth : {2, 3}) {
    ProgramBufferSchedule s(depth, programSlotCapacity(depth));
    // Five delivered slots pinned at their bounds: 1 Display, 2 Monitor, 2 Encoder.
    const ProgramLeaseKind pins[] = {ProgramLeaseKind::Display, ProgramLeaseKind::Monitor, ProgramLeaseKind::Monitor,
                                     ProgramLeaseKind::Encoder, ProgramLeaseKind::Encoder};
    std::int64_t slot = 0;
    for (const auto kind : pins) {
      const auto t = readyAt(s, slot, static_cast<uint64_t>(slot) + 1);
      const auto d = s.decide(s.slotDeadlineNs(slot), 1'000);
      ASSERT_EQ(d.kind, K::Deliver) << "depth " << depth << " slot " << slot;
      ASSERT_TRUE(s.retain(t, kind));
      s.release(t, ProgramLeaseKind::Delivered);
      ++slot;
    }
    // `depth` frames waiting for their deadlines, one being written.
    for (int i = 0; i < depth; ++i, ++slot) {
      const auto adm = s.admit(slot, 1000);
      ASSERT_EQ(adm.refusal, ProgramAdmitRefusal::None) << "depth " << depth << " slot " << slot;
      s.submitted(adm.ticket, static_cast<uint64_t>(slot) + 1, 0);
    }
    ASSERT_EQ(s.admit(slot++, 1000).refusal, ProgramAdmitRefusal::None) << "the slot being written";
    // The spare: one more command buffer may complete late and keep its slot.
    EXPECT_EQ(s.admit(slot++, 1000).refusal, ProgramAdmitRefusal::None) << "depth " << depth << ": the spare";
    EXPECT_EQ(s.admit(slot++, 1000).refusal, ProgramAdmitRefusal::NoCapacity) << "depth " << depth << ": beyond the budget";
    EXPECT_EQ(s.counters().occupancy, programSlotCapacity(depth));
    EXPECT_EQ(s.counters().leaseOverReleases, 0u);
  }
}

// Stage 2 review round 1 (finding 5): a release of a lease that is not held (a
// double release, or a stale ticket whose slot was already freed) still clamps
// at zero, but it is COUNTED, so a double release cannot hide in a test.
TEST(ProgramBufferSchedule, AReleaseOfALeaseNotHeldIsCountedAsAnOverRelease) {
  ProgramBufferSchedule s(3, 8);
  const auto t = readyAt(s, 0, 1);
  ASSERT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);
  ASSERT_TRUE(s.retain(t, ProgramLeaseKind::Display));
  s.release(t, ProgramLeaseKind::Display);
  EXPECT_EQ(s.counters().leaseOverReleases, 0u) << "a held lease released once";
  s.release(t, ProgramLeaseKind::Display);
  EXPECT_EQ(s.counters().leaseOverReleases, 1u) << "the second release of the same lease";
  EXPECT_FALSE(s.isFree(t.index)) << "the clamp kept the Delivered lease";
  s.release(t, ProgramLeaseKind::Delivered);
  EXPECT_TRUE(s.isFree(t.index));
  s.release(t, ProgramLeaseKind::Delivered);
  EXPECT_EQ(s.counters().leaseOverReleases, 2u) << "a release on a freed (stale) ticket";
  s.stop();
  s.release(t, ProgramLeaseKind::Monitor);
  EXPECT_EQ(s.counters().leaseOverReleases, 3u) << "counted after stop too: it is a defect, not a miss";
}
TEST(ProgramBufferSchedule, DeliversReadyFrameExactlyAtItsDeadline) {
  ProgramBufferSchedule s(3, 8);
  const auto adm = s.admit(0, 1000);
  EXPECT_EQ(adm.deadlineNs, 50'001'000);
  s.submitted(adm.ticket, 1, 2000); s.gpuCompleted(adm.ticket, 10'000'000, true); s.ready(adm.ticket, 10'000'000);
  auto d = s.decide(50'000'999, 1);
  EXPECT_EQ(d.kind, K::Wait); EXPECT_EQ(d.untilNs, 50'001'000);
  d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, K::Deliver);
  EXPECT_EQ(d.slot, 0); EXPECT_EQ(d.deadlineNs, 50'001'000); EXPECT_EQ(d.deliverySequence, 1u);
  s.release(d.ticket, ProgramLeaseKind::Delivered);
  EXPECT_EQ(s.counters().delivered, 1u); EXPECT_EQ(s.counters().underruns, 0u);
  EXPECT_EQ(s.counters().occupancy, 0);
}
TEST(ProgramBufferSchedule, GpuNotFinishedAtDeadlineIsGpuLateAndNeverDeliveredLater) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  auto d = s.decide(50'001'000, 0);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::GpuLate);
  s.gpuCompleted(t, 55'000'000, true); s.ready(t, 55'000'000);
  d = s.decide(60'000'000, 1);
  EXPECT_EQ(d.kind, K::Wait); EXPECT_EQ(d.untilNs, 66'667'667);
  // Decide the NEXT deadline too: a late Ready ticket must not be handed out for slot 1.
  d = s.decide(66'667'667, 1);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 1); EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
  const auto c = s.counters();
  EXPECT_EQ(c.delivered, 0u); EXPECT_EQ(c.underruns, 2u); EXPECT_EQ(c.deadlineMisses, 1u);
  EXPECT_EQ(c.lateGpuCompletions, 1u); EXPECT_EQ(c.overflows, 1u); EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, SignalledButHandlerNotRunIsCompletionPendingNotADeadlineMiss) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 7, 0);
  const auto d = s.decide(50'001'000, 7);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::CompletionPending);
  EXPECT_EQ(s.counters().deadlineMisses, 0u);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::CompletionPending)], 1u);
}
TEST(ProgramBufferSchedule, GpuCompleteButNotReadyIsPreparationLate) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0); s.gpuCompleted(t, 2, true);
  EXPECT_EQ(s.decide(50'001'000, 1).reason, ProgramMissReason::PreparationLate);
}
TEST(ProgramBufferSchedule, ReadyFrameDecidedAtTheNextDeadlineIsPublicationLate) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto d = s.decide(66'667'667, 1);  // late wake: slot 0 skipped, slot 1 is the target
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.slot, 1); EXPECT_EQ(d.skippedSlots, 1);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::PublicationLate)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 1u);
  EXPECT_EQ(c.underruns, 2u); EXPECT_EQ(c.overflows, 1u); EXPECT_EQ(c.delivered, 0u);
}
TEST(ProgramBufferSchedule, StallLongerThanDepthCountsEverySkippedSlot) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto d = s.decide(150'001'000, 1);
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.slot, 6); EXPECT_EQ(d.skippedSlots, 6);
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 7u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::PublicationLate)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 6u);
  EXPECT_EQ(*s.nextDeadlineNs(), 166'667'667);  // anchor never moved
}
TEST(ProgramBufferSchedule, OverrunShorterThanDepthIsAbsorbed) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  s.gpuCompleted(t, 45'000'000, true); s.ready(t, 45'000'000);  // about 2.7 periods late, before the deadline
  EXPECT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);
  EXPECT_EQ(s.counters().underruns, 0u);
}
TEST(ProgramBufferSchedule, AdmissionRefusalsAreCountedByReason) {
  ProgramBufferSchedule s(3, 4);
  EXPECT_EQ(s.admit(-1, 1000).refusal, ProgramAdmitRefusal::NoTiming);
  EXPECT_EQ(s.admit(0, 0).refusal, ProgramAdmitRefusal::NoTiming);
  for (int64_t slot = 0; slot < 4; ++slot) EXPECT_EQ(s.admit(slot, 1000).refusal, ProgramAdmitRefusal::None);
  EXPECT_EQ(s.admit(3, 1000).refusal, ProgramAdmitRefusal::NotMonotonic);
  EXPECT_EQ(s.admit(4, 2000).refusal, ProgramAdmitRefusal::AnchorMismatch);
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  const auto c = s.counters();
  EXPECT_EQ(c.refusals[a(ProgramAdmitRefusal::NoTiming)], 2u);
  EXPECT_EQ(c.overflows, 3u);  // NotMonotonic + AnchorMismatch + NoCapacity; NoTiming is not an overflow
  EXPECT_EQ(c.admitted, 4u);
}
TEST(ProgramBufferSchedule, UnavailableMaskSkipsInUseSlotsAndAnExpiredSlotIsRefused) {
  ProgramBufferSchedule s(3, 8);
  const auto first = s.admit(0, 1000, /*unavailable*/ 0b1);
  EXPECT_EQ(first.ticket.index, 1);
  (void)s.decide(150'001'000, 0);  // decides through slot 6
  EXPECT_EQ(s.admit(5, 1000).refusal, ProgramAdmitRefusal::Expired);
}
TEST(ProgramBufferSchedule, NoCapacityMissIsAttributedToTheRefusedSlot) {
  ProgramBufferSchedule s(3, 4);
  for (int64_t slot = 0; slot < 4; ++slot) s.submitted(s.admit(slot, 1000).ticket, slot + 1, 0);
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  (void)s.decide(116'667'667, 0);  // deadline(4) = 1000 + ceil(7e9/60) = 116'667'667
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::NoCapacity)], 1u);
}
TEST(ProgramBufferSchedule, TwoFrameDepthUsesItsOwnDeadlines) {
  ProgramBufferSchedule s(2, 7);
  const auto adm = s.admit(0, 1);
  EXPECT_EQ(adm.deadlineNs, 33'333'335);
  s.submitted(adm.ticket, 1, 0); s.gpuCompleted(adm.ticket, 1, true); s.ready(adm.ticket, 1);
  EXPECT_EQ(s.decide(33'333'334, 1).kind, K::Wait);
  EXPECT_EQ(s.decide(33'333'335, 1).kind, K::Deliver);
}
TEST(ProgramBufferSchedule, ADepthTheTimelineWouldRewriteIsRefusedLoudly) {
  EXPECT_THROW(ProgramBufferSchedule(1, 8), std::invalid_argument);  // timeline maps 1 -> 3
  EXPECT_THROW(ProgramBufferSchedule(4, 9), std::invalid_argument);
  EXPECT_NO_THROW(ProgramBufferSchedule(2, 7));
}
TEST(ProgramBufferSchedule, TwoRefusedSlotsInOneWindowKeepTheirOwnReason) {
  ProgramBufferSchedule s(3, 4);
  for (int64_t slot = 0; slot < 4; ++slot) s.submitted(s.admit(slot, 1000).ticket, slot + 1, 0);
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  EXPECT_EQ(s.admit(5, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  const auto d = s.decide(133'334'334, 0);  // deadline(5) = 1000 + ceil(8e9/60); slots 0..4 skipped
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 5); EXPECT_EQ(d.reason, ProgramMissReason::NoCapacity);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::NoCapacity)], 2u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::GpuLate)], 4u);
  EXPECT_EQ(c.underruns, 6u);
}
TEST(ProgramBufferSchedule, GenerationChangeRefusalIsItsOwnMissReason) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  s.refuse(1, ProgramAdmitRefusal::GenerationChange);
  const auto first = s.decide(50'001'000, 1);
  ASSERT_EQ(first.kind, K::Deliver); s.release(first.ticket, ProgramLeaseKind::Delivered);
  const auto d = s.decide(66'667'667, 1);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::GenerationChange);
  EXPECT_EQ(s.counters().refusals[a(ProgramAdmitRefusal::GenerationChange)], 1u);
  EXPECT_EQ(s.counters().overflows, 1u);
}
TEST(ProgramBufferSchedule, SleptSlotsAreHostSleepUnderrunsAndTheAnchorStays) {  // outcome A
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto first = s.decide(50'001'000, 1);
  ASSERT_EQ(first.kind, K::Deliver); s.release(first.ticket, ProgramLeaseKind::Delivered);
  readyAt(s, 1, 2);                              // ready, but its deadline (66'667'667) falls in the sleep
  s.relabelHostSleep(60'000'000, 150'000'000);   // covers deadlines of slots 1..5, not slot 6 (150'001'000)
  const auto d = s.decide(150'001'000, 2);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 6); EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::HostSleep)], 5u);   // slots 1..5, including the Ready slot 1
  EXPECT_EQ(c.misses[r(ProgramMissReason::PublicationLate)], 0u);
  EXPECT_EQ(c.underruns, 6u); EXPECT_EQ(c.delivered, 1u);
  EXPECT_EQ(*s.nextDeadlineNs(), 166'667'667);              // anchor 1000 unchanged, no restart
}
TEST(ProgramBufferSchedule, UnskippedSleepIsCountedWithoutMovingTheTimeline) {  // outcome B
  ProgramBufferSchedule s(3, 8);
  s.countUnskippedHostSleep(300);                // before the first admission: ignored
  EXPECT_EQ(s.counters().underruns, 0u);
  readyAt(s, 0, 1);
  s.countUnskippedHostSleep(300);
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 300u); EXPECT_EQ(c.misses[r(ProgramMissReason::HostSleep)], 300u);
  EXPECT_EQ(*s.nextDeadlineNs(), 50'001'000);
  EXPECT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);  // the frame before the sleep still delivers
}
TEST(ProgramBufferSchedule, ReconciliationHoldsForEveryOutcomeMix) {
  enum Outcome { ReadyOnTime, GpuLateOutcome, CompletionPendingOutcome, NeverProducedOutcome };
  for (const int depth : {2, 3}) {
    ProgramBufferSchedule s(depth, programSlotCapacity(depth));
    std::mt19937 rng(1234);
    std::uniform_int_distribution<int> pick(0, 3);
    constexpr int64_t kSlots = 600;
    constexpr int64_t kAnchor = 1000;
    uint64_t expectedDelivered = 0;
    uint64_t signalled = 0;
    // Slot 0 is always admitted so the timeline starts at slot 0 and all 600 slots are decided.
    for (int64_t slot = 0; slot < kSlots; ++slot) {
      const auto outcome = slot == 0 ? ReadyOnTime : static_cast<Outcome>(pick(rng));
      const uint64_t signal = static_cast<uint64_t>(slot) + 1;
      ProgramTicket t;
      if (outcome != NeverProducedOutcome) {
        const auto adm = s.admit(slot, kAnchor);
        ASSERT_EQ(adm.refusal, ProgramAdmitRefusal::None) << "depth " << depth << " slot " << slot;
        t = adm.ticket;
        s.submitted(t, signal, 0);
      }
      if (outcome == ReadyOnTime) {
        ++expectedDelivered;
        s.gpuCompleted(t, 1, true);
        s.ready(t, 1);
        signalled = signal;
      } else if (outcome == CompletionPendingOutcome) {
        signalled = signal;  // the GPU signalled, the completion handler has not run
      }
      const auto d = s.decide(s.slotDeadlineNs(slot), signalled);
      ASSERT_NE(d.kind, K::Wait) << "depth " << depth << " slot " << slot;
      EXPECT_EQ(d.slot, slot) << "depth " << depth;
      if (d.kind == K::Deliver) s.release(d.ticket, ProgramLeaseKind::Delivered);
      if (outcome == GpuLateOutcome || outcome == CompletionPendingOutcome) {
        s.gpuCompleted(t, s.slotDeadlineNs(slot) + 1, true);
        signalled = signal;
      }
    }
    const auto c = s.counters();
    uint64_t missSum = 0;
    for (const auto m : c.misses) missSum += m;
    EXPECT_EQ(c.delivered, expectedDelivered) << "depth " << depth << " delivered " << c.delivered;
    EXPECT_EQ(c.delivered + c.underruns, static_cast<uint64_t>(kSlots));
    EXPECT_EQ(missSum, c.underruns);
    EXPECT_EQ(c.occupancy, 0);
  }
}
TEST(ProgramBufferSchedule, SixtyMinutesOfSlotsKeepExactRationalDeadlines) {
  ProgramBufferSchedule s(3, 8);
  constexpr int64_t kSlots = 216'000;
  int64_t lastDelivered = -1;
  for (int64_t slot = 0; slot < kSlots; ++slot) {
    const auto adm = s.admit(slot, 1);
    ASSERT_EQ(adm.refusal, ProgramAdmitRefusal::None) << "slot " << slot;
    s.submitted(adm.ticket, static_cast<uint64_t>(slot) + 1, 0);
    s.gpuCompleted(adm.ticket, 0, true);
    s.ready(adm.ticket, 0);
    const auto d = s.decide(s.slotDeadlineNs(slot), static_cast<uint64_t>(slot) + 1);
    ASSERT_EQ(d.kind, K::Deliver) << "slot " << slot;
    lastDelivered = d.deadlineNs;
    s.release(d.ticket, ProgramLeaseKind::Delivered);
  }
  const auto c = s.counters();
  EXPECT_EQ(c.delivered, 216'000u);
  EXPECT_EQ(c.underruns, 0u);
  EXPECT_EQ(lastDelivered, 3'600'033'333'335);
}
TEST(ProgramBufferSchedule, AReadyTargetDueDuringSleepIsNotDelivered) {
  // A Ready ticket is the decide TARGET, and its deadline lies inside the pending
  // host-sleep interval: a frame due while the Mac slept is never delivered late.
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  s.relabelHostSleep(40'000'000, 50'001'000);  // covers deadline(0) = 50'001'000 exactly
  const auto d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 0); EXPECT_EQ(d.reason, ProgramMissReason::HostSleep);
  const auto c = s.counters();
  EXPECT_EQ(c.delivered, 0u); EXPECT_EQ(c.underruns, 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::HostSleep)], 1u); EXPECT_EQ(c.overflows, 1u);
}
TEST(ProgramBufferSchedule, MissRecordsNeverNameTheDeliveredSlot) {
  // Slot 0 admitted but never submitted, slot 1 never produced, slot 2 Ready and delivered.
  ProgramBufferSchedule s(3, 8);
  (void)s.admit(0, 1000);
  readyAt(s, 2, 1);
  const auto d = s.decide(s.slotDeadlineNs(2), 1);
  ASSERT_EQ(d.kind, K::Deliver); EXPECT_EQ(d.slot, 2);
  const auto c = s.counters();
  ASSERT_TRUE(c.anyMiss);
  EXPECT_EQ(c.firstMiss.slot, 0); EXPECT_EQ(c.firstMiss.reason, ProgramMissReason::GpuLate);
  EXPECT_EQ(c.firstMiss.deadlineNs, s.slotDeadlineNs(0));
  EXPECT_EQ(c.latestMiss.slot, 1); EXPECT_EQ(c.latestMiss.reason, ProgramMissReason::NeverProduced);
  EXPECT_EQ(c.latestMiss.deadlineNs, s.slotDeadlineNs(1));
  EXPECT_EQ(c.latestMiss.observedNs, s.slotDeadlineNs(2));
}
TEST(ProgramBufferSchedule, LatestMissOfAMissedTargetCarriesTheDecisionReason) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(1, 1000).ticket;  // timeline starts at slot 1
  s.submitted(t, 9, 0);
  readyAt(s, 2, 1);
  // Late wake straight to slot 3: slot 1 CompletionPending, slot 2 PublicationLate, slot 3 NeverProduced.
  const auto d = s.decide(s.slotDeadlineNs(3), 9);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 3);
  const auto c = s.counters();
  EXPECT_EQ(c.firstMiss.slot, 1); EXPECT_EQ(c.firstMiss.reason, ProgramMissReason::CompletionPending);
  EXPECT_EQ(c.latestMiss.slot, 3); EXPECT_EQ(c.latestMiss.reason, d.reason);
  EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
}
TEST(ProgramBufferSchedule, SleepMissRecordsNameTheSleptSlots) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  const auto first = s.decide(50'001'000, 1);
  ASSERT_EQ(first.kind, K::Deliver); s.release(first.ticket, ProgramLeaseKind::Delivered);
  s.relabelHostSleep(60'000'000, 150'000'000);  // slots 1..5
  readyAt(s, 6, 2);
  const auto d = s.decide(150'001'000, 2);
  ASSERT_EQ(d.kind, K::Deliver); EXPECT_EQ(d.slot, 6);
  const auto c = s.counters();
  EXPECT_EQ(c.firstMiss.slot, 1); EXPECT_EQ(c.firstMiss.reason, ProgramMissReason::HostSleep);
  EXPECT_EQ(c.latestMiss.slot, 5); EXPECT_EQ(c.latestMiss.reason, ProgramMissReason::HostSleep);
}
TEST(ProgramBufferSchedule, AnAdmittedTicketStaysHeldUntilSubmittedOrAbandoned) {
  // Ruling R-buf2 (Windows parity: a Writing slot is never freed): the renderer may
  // still be writing an admitted ticket's surface after its slot was decided.
  ProgramBufferSchedule s(3, 4);
  const auto a = s.admit(0, 1000).ticket;
  const auto d = s.decide(s.slotDeadlineNs(0), 0);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::GpuLate);
  EXPECT_FALSE(s.isFree(a.index));
  EXPECT_EQ(s.counters().occupancy, 1);
  for (int64_t slot = 1; slot <= 3; ++slot) {
    const auto adm = s.admit(slot, 1000);
    ASSERT_EQ(adm.refusal, ProgramAdmitRefusal::None);
    EXPECT_NE(adm.ticket.index, a.index);
  }
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);  // index a is still held
  // A late submit keeps it held until the GPU finishes, and counts as a late completion.
  s.submitted(a, 1, 0);
  EXPECT_FALSE(s.isFree(a.index));
  s.gpuCompleted(a, 1, true);
  EXPECT_TRUE(s.isFree(a.index));
  EXPECT_EQ(s.counters().lateGpuCompletions, 1u);
  EXPECT_EQ(s.counters().overflows, 2u);  // the missed slot 0 once, the NoCapacity refusal once
  // Abandon releases a decided, never-submitted ticket immediately.
  ProgramBufferSchedule s2(3, 4);
  const auto b = s2.admit(0, 1000).ticket;
  (void)s2.decide(s2.slotDeadlineNs(0), 0);
  EXPECT_FALSE(s2.isFree(b.index));
  s2.abandon(b);
  EXPECT_TRUE(s2.isFree(b.index));
}
TEST(ProgramBufferSchedule, ARefusedSlotAdmittedOnRetryAndAbandonedIsNeverProduced) {
  ProgramBufferSchedule s(3, 4);
  ProgramTicket t[4];
  for (int i = 0; i < 4; ++i) { t[i] = s.admit(i, 1000).ticket; s.submitted(t[i], i + 1, 0); }
  EXPECT_EQ(s.admit(4, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  s.abandon(t[3]); s.gpuCompleted(t[3], 0, true);
  const auto retry = s.admit(4, 1000);
  ASSERT_EQ(retry.refusal, ProgramAdmitRefusal::None);
  s.abandon(retry.ticket);
  const auto d = s.decide(s.slotDeadlineNs(4), 0);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::NoCapacity)], 0u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 2u);  // abandoned slot 3 and slot 4
  EXPECT_EQ(c.misses[r(ProgramMissReason::GpuLate)], 3u);
  EXPECT_EQ(c.underruns, 5u);
}
TEST(ProgramBufferSchedule, ADuplicateRefusedSlotTakesItsMostRecentReason) {
  // The same slot is refused twice: GenerationChange first, NoCapacity later. The later
  // refusal is the one that describes why the slot was finally not produced.
  ProgramBufferSchedule s(3, 4);
  readyAt(s, 0, 1);
  s.refuse(5, ProgramAdmitRefusal::GenerationChange);
  for (int i = 1; i <= 3; ++i) ASSERT_EQ(s.admit(i, 1000).refusal, ProgramAdmitRefusal::None);
  EXPECT_EQ(s.admit(5, 1000).refusal, ProgramAdmitRefusal::NoCapacity);
  const auto d = s.decide(s.slotDeadlineNs(5), 0);
  ASSERT_EQ(d.kind, K::Miss); EXPECT_EQ(d.slot, 5);
  EXPECT_EQ(d.reason, ProgramMissReason::NoCapacity);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::NoCapacity)], 1u);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::GenerationChange)], 0u);
}

// ---- Task 2: leases, failure, watchdog and stop ----
TEST(ProgramBufferSchedule, TicketIsFreeOnlyAfterGpuCompletionAndEveryLease) {
  ProgramBufferSchedule s(3, 8);
  const auto t = readyAt(s, 0, 1);
  const auto d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, ProgramDecision::Kind::Deliver);
  s.retain(t, ProgramLeaseKind::Display);
  s.release(t, ProgramLeaseKind::Delivered);
  EXPECT_FALSE(s.isFree(t.index));
  s.release(t, ProgramLeaseKind::Display);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, LateCommandBufferKeepsItsSlotUntilItCompletes) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  (void)s.decide(50'001'000, 0);
  EXPECT_FALSE(s.isFree(t.index));
  s.gpuCompleted(t, 70'000'000, true);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, GpuErrorFailsCountsOneMissAndQuarantinesTheSlot) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  s.gpuCompleted(t, 2, /*ok*/ false);
  EXPECT_TRUE(s.failed()); EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::Failed)], 1u);
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_EQ(s.decide(500'000'000, 1).kind, ProgramDecision::Kind::Idle);
  EXPECT_EQ(s.counters().underruns, 1u);  // nothing counted after failure
  EXPECT_EQ(s.admit(1, 1000).refusal, ProgramAdmitRefusal::Stopped);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, WatchdogFailsAtExactlyTwoSecondsWithoutCompletion) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 1'000'000);
  EXPECT_FALSE(s.checkWatchdog(2'000'999'999));
  EXPECT_TRUE(s.checkWatchdog(2'001'000'000));
  EXPECT_EQ(s.failure(), ProgramFailure::GpuTimeout);
  s.gpuCompleted(t, 3'000'000'000, true);  // completion after quarantine
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, WatchdogCoversACommandBufferWhoseSlotWasAlreadyDecided) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 1'000'000);
  ASSERT_EQ(s.decide(50'001'000, 0).kind, ProgramDecision::Kind::Miss);  // Terminal, GPU still running
  EXPECT_TRUE(s.checkWatchdog(2'001'000'000));
  EXPECT_EQ(s.failure(), ProgramFailure::GpuTimeout);
  EXPECT_EQ(s.counters().underruns, 1u);  // slot already decided: no second (Failed) underrun
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, StopRejectsAdmissionKeepsCountersAndCountsNothingMore) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1); (void)s.decide(50'001'000, 1);
  s.stop(); s.stop();
  EXPECT_EQ(s.admit(1, 1000).refusal, ProgramAdmitRefusal::Stopped);
  EXPECT_EQ(s.decide(900'000'000, 1).kind, ProgramDecision::Kind::Idle);
  EXPECT_EQ(s.counters().delivered, 1u); EXPECT_EQ(s.counters().underruns, 0u);
}
TEST(ProgramBufferSchedule, RetainOfAFreedOrReusedTicketIsRefused) {
  ProgramBufferSchedule s(3, 8);
  const auto t = readyAt(s, 0, 1);
  const auto d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, ProgramDecision::Kind::Deliver);
  s.release(d.ticket, ProgramLeaseKind::Delivered);   // now Free
  EXPECT_FALSE(s.retain(t, ProgramLeaseKind::Display));
  EXPECT_TRUE(s.isFree(t.index));
  const auto again = s.admit(1, 1000, ~(uint64_t{1} << t.index));  // force reuse of the same index
  ASSERT_EQ(again.ticket.index, t.index);
  EXPECT_FALSE(s.retain(t, ProgramLeaseKind::Display));             // stale revision
  EXPECT_TRUE(s.retain(again.ticket, ProgramLeaseKind::Display));
}

// Carried from the Task 1 review.
TEST(ProgramBufferSchedule, WatchdogTimesALateSubmitFromItsOwnSubmission) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;                         // still Admitted at its deadline
  ASSERT_EQ(s.decide(50'001'000, 0).kind, K::Miss);
  s.submitted(t, 1, 60'000'000);                                  // late submit (R-buf2)
  EXPECT_FALSE(s.checkWatchdog(60'000'000 + kProgramGpuWatchdogNs - 1));
  EXPECT_TRUE(s.checkWatchdog(60'000'000 + kProgramGpuWatchdogNs));
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, SubmittedAndAbandonKeepWorkingAfterStop) {
  ProgramBufferSchedule s(3, 8);
  const auto submittedLater = s.admit(0, 1000).ticket;
  const auto abandonedLater = s.admit(1, 1000).ticket;
  const auto readyBeforeStop = readyAt(s, 2, 3);
  s.stop();
  EXPECT_TRUE(s.isFree(readyBeforeStop.index));   // undecided, complete, unleased: drained at stop
  EXPECT_FALSE(s.isFree(submittedLater.index));   // the renderer may still be writing it
  EXPECT_FALSE(s.isFree(abandonedLater.index));
  s.submitted(submittedLater, 1, 5);
  EXPECT_FALSE(s.isFree(submittedLater.index));   // GPU still running
  s.gpuCompleted(submittedLater, 6, true);
  EXPECT_TRUE(s.isFree(submittedLater.index));
  s.abandon(abandonedLater);
  EXPECT_TRUE(s.isFree(abandonedLater.index));
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 0u); EXPECT_EQ(c.lateGpuCompletions, 0u); EXPECT_EQ(c.overflows, 0u);
  EXPECT_EQ(c.occupancy, 0);
}
TEST(ProgramBufferSchedule, AWatchdogTimeoutAfterStopQuarantinesButCountsNothing) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0);
  s.stop();
  EXPECT_TRUE(s.checkWatchdog(kProgramGpuWatchdogNs));
  EXPECT_EQ(s.counters().underruns, 0u);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::Failed)], 0u);
  s.gpuCompleted(t, kProgramGpuWatchdogNs + 1, true);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, DeliveringEndsOnlyWhenTheDeliveredLeaseIsReleased) {
  ProgramBufferSchedule s(3, 8);
  const auto t = readyAt(s, 0, 1);
  ASSERT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);
  ASSERT_TRUE(s.retain(t, ProgramLeaseKind::Encoder));
  s.release(t, ProgramLeaseKind::Encoder);
  s.release(t, ProgramLeaseKind::Monitor);  // not held: ignored
  EXPECT_FALSE(s.isFree(t.index));
  s.release(t, ProgramLeaseKind::Delivered);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, ASecondFailureKeepsTheFirstAndCountsOnce) {
  ProgramBufferSchedule s(3, 8);
  const auto a0 = s.admit(0, 1000).ticket; s.submitted(a0, 1, 0);
  const auto a1 = s.admit(1, 1000).ticket; s.submitted(a1, 2, 0);
  s.gpuCompleted(a0, 1, false);
  s.gpuCompleted(a1, 2, false);
  EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::Failed)], 1u);
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_FALSE(s.isFree(a0.index)); EXPECT_FALSE(s.isFree(a1.index));
  EXPECT_FALSE(s.checkWatchdog(10 * kProgramGpuWatchdogNs));  // already failed
}

// Windows scenarios driven through the portable schedule. Each row names the
// Windows test or code line it mirrors and asserts fixture counter constants.
namespace {
struct WindowsScenario {
  const char* name;
  const char* mirrors;
  const char* coveredElsewhere;  // non-null: not a schedule property; tested where named
  int depth;
  void (*drive)(ProgramBufferSchedule&);
  uint64_t delivered, underruns, overflows;
};
const WindowsScenario kWindowsScenarios[] = {
  {"LateReadyHeadDoesNotStealTheFollowingDeadline", "D3DProgramBufferTest.cpp:996", nullptr, 2,
   [](ProgramBufferSchedule& s) {
     const auto t0 = s.admit(0, 1000).ticket; s.submitted(t0, 1, 0); s.gpuCompleted(t0, 1, true);
     const auto t1 = readyAt(s, 1, 2);
     const auto t2 = readyAt(s, 2, 3);
     const auto d0 = s.decide(s.slotDeadlineNs(0), 3);       // slot 0 prepared late
     EXPECT_EQ(d0.kind, K::Miss); EXPECT_EQ(d0.reason, ProgramMissReason::PreparationLate);
     s.ready(t0, s.slotDeadlineNs(0) + 2'000'000);            // ready after deadline(0): ignored
     const auto d1 = s.decide(s.slotDeadlineNs(1), 3);
     EXPECT_EQ(d1.kind, K::Deliver); EXPECT_EQ(d1.slot, 1); EXPECT_EQ(d1.deliverySequence, 1u);
     EXPECT_EQ(d1.ticket.index, t1.index);
     s.release(d1.ticket, ProgramLeaseKind::Delivered);
     const auto d2 = s.decide(s.slotDeadlineNs(2), 3);
     EXPECT_EQ(d2.kind, K::Deliver); EXPECT_EQ(d2.slot, 2); EXPECT_EQ(d2.deliverySequence, 2u);
     EXPECT_EQ(d2.ticket.index, t2.index);
   },
   2, 1, 1},
  {"FailedProducerKeepsEmptyOutputReadsPaced", "D3DProgramBufferTest.cpp:1046", "Metal, Task 3", 3,
   nullptr, 0, 0, 0},
  {"ExplicitStopPreservesRealMissesAndCeasesFurtherAdmission", "D3DProgramBufferTest.cpp:86", nullptr, 3,
   [](ProgramBufferSchedule& s) {
     readyAt(s, 0, 1);
     EXPECT_EQ(s.decide(s.slotDeadlineNs(0), 1).kind, K::Deliver);
     EXPECT_EQ(s.decide(s.slotDeadlineNs(1), 1).kind, K::Miss);  // real starvation before stop
     s.stop();
     EXPECT_EQ(s.admit(2, 1000).refusal, ProgramAdmitRefusal::Stopped);
     EXPECT_EQ(s.decide(s.slotDeadlineNs(100), 1).kind, K::Idle);
     s.stop();
   },
   1, 1, 0},
  {"ExpiredBeforePrepareRetirement", "D3DProgramBuffer.h:538-561", nullptr, 3,
   [](ProgramBufferSchedule& s) {
     const auto t0 = s.admit(0, 1000).ticket; s.submitted(t0, 1, 0);
     EXPECT_EQ(s.decide(s.slotDeadlineNs(0), 0).kind, K::Miss);  // expired while Submitted
     s.gpuCompleted(t0, s.slotDeadlineNs(0) + 1, true);           // retired: no second underrun
     EXPECT_TRUE(s.isFree(t0.index));
     readyAt(s, 1, 2);
     EXPECT_EQ(s.decide(s.slotDeadlineNs(1), 2).kind, K::Deliver);
   },
   1, 1, 1},
  {"FifoDropCountsAnOverflow", "D3DProgramBuffer.h:731", nullptr, 3,
   [](ProgramBufferSchedule& s) {
     readyAt(s, 0, 1);
     EXPECT_EQ(s.decide(s.slotDeadlineNs(0), 1).kind, K::Deliver);
     s.countFifoDrop();
     EXPECT_EQ(s.counters().fifoDrops, 1u);
   },
   1, 0, 1},
};
}  // namespace

TEST(ProgramBufferSchedule, WindowsScenarioTable) {
  for (const auto& row : kWindowsScenarios) {
    if (row.coveredElsewhere) {
      EXPECT_TRUE(row.drive == nullptr) << row.name;
      continue;
    }
    ProgramBufferSchedule s(row.depth, programSlotCapacity(row.depth));
    row.drive(s);
    const auto c = s.counters();
    EXPECT_EQ(c.delivered, row.delivered) << row.name << " (" << row.mirrors << ")";
    EXPECT_EQ(c.underruns, row.underruns) << row.name << " (" << row.mirrors << ")";
    EXPECT_EQ(c.overflows, row.overflows) << row.name << " (" << row.mirrors << ")";
  }
}

// Review of d2d19084.
TEST(ProgramBufferSchedule, AWatchdogOnAnAbandonedTicketWhoseSlotPassedCountsNoSecondUnderrun) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 1'000'000); s.abandon(t);
  ASSERT_EQ(s.decide(s.slotDeadlineNs(0), 0).kind, K::Miss);  // NeverProduced
  EXPECT_TRUE(s.checkWatchdog(1'000'000 + kProgramGpuWatchdogNs));
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::Failed)], 0u);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, AGpuErrorOnAnAbandonedTicketWhoseSlotPassedCountsNoSecondUnderrun) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket; s.submitted(t, 1, 0); s.abandon(t);
  ASSERT_EQ(s.decide(s.slotDeadlineNs(0), 0).kind, K::Miss);
  s.gpuCompleted(t, s.slotDeadlineNs(0) + 1, false);
  EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
  const auto c = s.counters();
  EXPECT_EQ(c.underruns, 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::Failed)], 0u);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, ACompletionBeforeSubmittedIsAcceptedNotDropped) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  s.gpuCompleted(t, 5, true);   // the completion handler won the race with submitted()
  s.submitted(t, 1, 0);
  EXPECT_FALSE(s.checkWatchdog(10 * kProgramGpuWatchdogNs));
  EXPECT_FALSE(s.failed());
  s.ready(t, 6);
  const auto d = s.decide(s.slotDeadlineNs(0), 1);
  ASSERT_EQ(d.kind, K::Deliver);
  s.release(d.ticket, ProgramLeaseKind::Delivered);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, AnEarlyFailedCompletionFailsOnceSubmitted) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  s.gpuCompleted(t, 5, false);
  s.submitted(t, 1, 0);
  EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::Failed)], 1u);
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_FALSE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, AfterStopOnlyStoppedRefusalsAreCounted) {
  ProgramBufferSchedule s(3, 8);
  (void)s.admit(0, 1000);
  s.stop();
  EXPECT_EQ(s.admit(-1, 0).refusal, ProgramAdmitRefusal::Stopped);
  EXPECT_EQ(s.counters().refusals[a(ProgramAdmitRefusal::NoTiming)], 0u);
  EXPECT_EQ(s.counters().refusals[a(ProgramAdmitRefusal::Stopped)], 1u);
}

// Re-review of 44ed8ac1: the completion handler (gpuCompleted then ready) can
// run entirely before submitted() is recorded.
TEST(ProgramBufferSchedule, AnEarlyReadyIsHeldAndTheFrameDeliversAtItsDeadline) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  s.gpuCompleted(t, 5, true);
  s.ready(t, 6);
  s.submitted(t, 1, 7);
  const auto d = s.decide(s.slotDeadlineNs(0), 1);  // exactly at the deadline
  ASSERT_EQ(d.kind, K::Deliver);
  EXPECT_EQ(d.slot, 0);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::PreparationLate)], 0u);
  EXPECT_EQ(s.counters().underruns, 0u);
}
TEST(ProgramBufferSchedule, AnEarlyCompletionBeforeTheDeadlineIsNotALateCompletion) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  const auto deadline = s.slotDeadlineNs(0);
  s.gpuCompleted(t, deadline - 1, true);
  s.ready(t, deadline - 1);
  ASSERT_EQ(s.decide(deadline, 1).kind, K::Miss);  // submitted() not yet recorded
  s.submitted(t, 1, deadline + 1);
  EXPECT_EQ(s.counters().lateGpuCompletions, 0u);
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, AHeldFailedCompletionStillFailsWhenTheTicketIsAbandoned) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  s.gpuCompleted(t, 5, false);
  s.abandon(t);
  EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
  EXPECT_EQ(s.counters().underruns, 1u);
  EXPECT_EQ(s.counters().misses[r(ProgramMissReason::Failed)], 1u);
  EXPECT_FALSE(s.isFree(t.index));
}

// Ruling (Task 3 review): a frame completed after its deadline is NEVER
// delivered, even when the decision runs later than the deadline.
TEST(ProgramBufferSchedule, AFrameCompletedAfterItsDeadlineMissesEvenWhenDecidedLater) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  const auto deadline = s.slotDeadlineNs(0);
  s.submitted(t, 1, 2000);
  s.gpuCompleted(t, deadline + 1, true);
  s.ready(t, deadline + 1);
  const auto d = s.decide(deadline + 2'000'000, 1);  // the delivery thread woke 2 ms late
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::GpuLate);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::GpuLate)], 1u);
  EXPECT_EQ(c.deadlineMisses, 1u);
  EXPECT_EQ(c.lateGpuCompletions, 1u);
  EXPECT_EQ(c.underruns, 1u);
  EXPECT_EQ(c.delivered, 0u);
  EXPECT_TRUE(s.isFree(t.index));
}
TEST(ProgramBufferSchedule, AFrameCompletedExactlyAtItsDeadlineDeliversWhenDecidedLater) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  const auto deadline = s.slotDeadlineNs(0);
  s.submitted(t, 1, 2000);
  s.gpuCompleted(t, deadline, true);
  s.ready(t, deadline);
  const auto d = s.decide(deadline + 2'000'000, 1);
  ASSERT_EQ(d.kind, K::Deliver);
  EXPECT_EQ(s.counters().lateGpuCompletions, 0u);
  EXPECT_EQ(s.counters().underruns, 0u);
}
TEST(ProgramBufferSchedule, GpuOnTimeButReadyAfterTheDeadlineIsPreparationLate) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  const auto deadline = s.slotDeadlineNs(0);
  s.submitted(t, 1, 2000);
  s.gpuCompleted(t, deadline - 5, true);
  s.ready(t, deadline + 1);
  const auto d = s.decide(deadline + 2'000'000, 1);
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::PreparationLate);
  EXPECT_EQ(s.counters().deadlineMisses, 0u);
  EXPECT_EQ(s.counters().lateGpuCompletions, 0u);
  EXPECT_EQ(s.counters().underruns, 1u);
}
TEST(ProgramBufferSchedule, AnEarlyCompletionAfterTheDeadlineKeepsItsTimesThroughSubmitted) {
  // The completion handler won the race with submitted(); its times must survive.
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  const auto deadline = s.slotDeadlineNs(0);
  s.gpuCompleted(t, deadline + 1, true);
  s.ready(t, deadline + 1);
  s.submitted(t, 1, 2000);
  const auto d = s.decide(deadline + 2'000'000, 1);
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::GpuLate);
  EXPECT_EQ(s.counters().lateGpuCompletions, 1u);
}
TEST(ProgramBufferSchedule, AnEarlyReadyAfterTheDeadlineKeepsItsTimeThroughSubmitted) {
  ProgramBufferSchedule s(3, 8);
  const auto t = s.admit(0, 1000).ticket;
  const auto deadline = s.slotDeadlineNs(0);
  s.gpuCompleted(t, deadline - 5, true);
  s.ready(t, deadline + 1);
  s.submitted(t, 1, 2000);
  const auto d = s.decide(deadline + 2'000'000, 1);
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::PreparationLate);
}

// Task 6 (resize): a replacement buffer takes over the slots its stopped
// predecessor never decided. Each is counted once, by the replacement, under
// the reason it was lost for; the refusals were already counted by the old buffer.
TEST(ProgramBufferSchedule, InheritedSlotsKeepTheReasonTheyWereLostFor) {
  ProgramBufferSchedule s(3, 8);
  const ProgramLostSlot lost[] = {{2, ProgramMissReason::GenerationChange}, {4, ProgramMissReason::NoCapacity}};
  s.inheritLostSlots(2, 1000, lost, 2);
  ASSERT_TRUE(s.nextUndecidedSlot().has_value());
  EXPECT_EQ(*s.nextUndecidedSlot(), 2);
  readyAt(s, 5, 1);
  auto d = s.decide(83'334'334, 1);  // deadline of slot 2
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::GenerationChange);
  d = s.decide(100'001'000, 1);  // slot 3: never offered (a render overrun)
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::NeverProduced);
  d = s.decide(116'667'667, 1);  // slot 4
  ASSERT_EQ(d.kind, K::Miss);
  EXPECT_EQ(d.reason, ProgramMissReason::NoCapacity);
  d = s.decide(133'334'334, 1);  // slot 5
  ASSERT_EQ(d.kind, K::Deliver);
  const auto c = s.counters();
  EXPECT_EQ(c.misses[r(ProgramMissReason::GenerationChange)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NeverProduced)], 1u);
  EXPECT_EQ(c.misses[r(ProgramMissReason::NoCapacity)], 1u);
  EXPECT_EQ(c.underruns, 3u);
  EXPECT_EQ(c.refusals[a(ProgramAdmitRefusal::GenerationChange)], 0u) << "the old buffer counted the refusals";
  EXPECT_EQ(c.overflows, 0u);
}
TEST(ProgramBufferSchedule, LostAtStopListsUndecidedFramesAndRefusalsAheadButNotSkippedSlots) {
  ProgramBufferSchedule s(3, 8);
  readyAt(s, 0, 1);
  ASSERT_EQ(s.decide(50'001'000, 1).kind, K::Deliver);   // slot 0 delivered: not lost
  const auto t1 = s.admit(1, 1000).ticket;                // admitted, undecided: lost to the stop
  s.submitted(t1, 2, 0);
  s.refuse(2, ProgramAdmitRefusal::GenerationChange);     // refused, ahead: lost
  // slot 3 never offered: not listed
  s.refuse(4, ProgramAdmitRefusal::GenerationChange);
  ProgramLostSlot out[16];
  EXPECT_EQ(s.lostAtStop(out, 16), 0u) << "nothing is lost before stop()";
  s.stop();
  const auto n = s.lostAtStop(out, 16);
  ASSERT_EQ(n, 3u);
  EXPECT_EQ(out[0].slot, 1); EXPECT_EQ(out[0].reason, ProgramMissReason::GenerationChange);
  EXPECT_EQ(out[1].slot, 2); EXPECT_EQ(out[1].reason, ProgramMissReason::GenerationChange);
  EXPECT_EQ(out[2].slot, 4); EXPECT_EQ(out[2].reason, ProgramMissReason::GenerationChange);
}
TEST(ProgramBufferSchedule, InheritingFromNoSlotLeavesTheTimelineToTheFirstAdmission) {
  ProgramBufferSchedule s(3, 8);
  s.inheritLostSlots(-1, 1000, nullptr, 0);
  EXPECT_FALSE(s.nextUndecidedSlot().has_value());
  readyAt(s, 5, 1);
  EXPECT_EQ(*s.nextUndecidedSlot(), 5);
}
TEST(ProgramBufferSchedule, NextUndecidedSlotFollowsTheTimeline) {
  ProgramBufferSchedule s(3, 8);
  EXPECT_FALSE(s.nextUndecidedSlot().has_value());
  readyAt(s, 0, 1);
  EXPECT_EQ(*s.nextUndecidedSlot(), 0);
  const auto d = s.decide(50'001'000, 1);
  ASSERT_EQ(d.kind, K::Deliver);
  EXPECT_EQ(*s.nextUndecidedSlot(), 1);
}
TEST(ProgramBufferSchedule, FailureSlotNamesTheTicketThatFailedFirst) {
  {
    ProgramBufferSchedule s(3, 8);
    EXPECT_EQ(s.failureSlot(), -1);
    const auto t0 = s.admit(0, 1000).ticket;
    const auto t1 = s.admit(1, 1000).ticket;
    s.submitted(t0, 1, 0);
    s.submitted(t1, 2, 0);
    s.gpuCompleted(t1, 10, false);
    s.gpuCompleted(t0, 11, false);  // the first failure wins
    EXPECT_EQ(s.failure(), ProgramFailure::GpuError);
    EXPECT_EQ(s.failureSlot(), 1);
  }
  {
    ProgramBufferSchedule s(3, 8);
    const auto t = s.admit(0, 1000).ticket;
    s.submitted(t, 1, 5);
    EXPECT_TRUE(s.checkWatchdog(5 + kProgramGpuWatchdogNs));
    EXPECT_EQ(s.failure(), ProgramFailure::GpuTimeout);
    EXPECT_EQ(s.failureSlot(), 0);
  }
  {
    ProgramBufferSchedule s(3, 8);
    s.fail(ProgramFailure::Internal, 0);
    EXPECT_EQ(s.failureSlot(), -1);
  }
}

// Task 7: the snapshot's reason strings are exactly these camelCase names, one
// per reason (literals, not read back from the code under test).
TEST(ProgramBufferSchedule, MissReasonNamesAreTheSnapshotsCamelCaseNames) {
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::NeverProduced), "neverProduced");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::GpuLate), "gpuLate");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::CompletionPending), "completionPending");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::PreparationLate), "preparationLate");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::PublicationLate), "publicationLate");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::NoCapacity), "noCapacity");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::GenerationChange), "generationChange");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::HostSleep), "hostSleep");
  EXPECT_STREQ(programMissReasonName(ProgramMissReason::Failed), "failed");
  EXPECT_EQ(static_cast<int>(ProgramMissReason::Count), 9) << "a new reason needs a name and a snapshot key";
}
