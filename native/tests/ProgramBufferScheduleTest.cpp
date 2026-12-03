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
  EXPECT_EQ(programSlotCapacity(2), 7);
  EXPECT_EQ(programSlotCapacity(3), 8);
  EXPECT_EQ(deliveredFifoCapacity(3), 5);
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
