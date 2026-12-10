// macOS Program buffer Stage 2, Task 7 (S8 skeleton): the per-output delivery
// ledger. Pure and portable; the production path (MediaCore::renderVideoOutputTick
// -> sessionState) is covered in ProgramBufferIntegrationTest.cpp.
#include "core/ProgramOutputLedger.h"

#include <gtest/gtest.h>

using corevideo::core::ProgramOutputDrop;
using corevideo::core::ProgramOutputId;
using corevideo::core::ProgramOutputLedger;
using corevideo::core::programOutputDropName;
using corevideo::core::programOutputName;

TEST(ProgramOutputLedger, CountsLatenessDropsAndInFlightForOneSession) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Recording;
  l.eligible(id, 1);                                   // disabled: ignored
  l.setEnabled(id, true);
  for (std::int64_t s = 1; s <= 5; ++s) l.eligible(id, s);
  const auto t = [](std::int64_t s) { return 10'700'000 + (s - 1) * 166'667; };
  l.accepted(id, 1, t(1), t(1) + 100'000);
  l.accepted(id, 2, t(2), t(2) + 166'667);             // exactly on the budget: not a miss
  l.accepted(id, 3, t(3), t(3) + 166'668);             // 100 ns over: a miss
  l.accepted(id, 4, t(4), t(4) + 1);
  l.dropped(id, ProgramOutputDrop::NoPicture, 5);
  auto r = l.row(id);
  EXPECT_EQ(r.eligible, 5u); EXPECT_EQ(r.accepted, 4u); EXPECT_EQ(r.missedDeadline, 1u);
  EXPECT_EQ(r.maxLateness100ns, 166'668); EXPECT_EQ(r.lastSequence, 5);
  EXPECT_EQ(r.firstFailureSequence, 3); EXPECT_STREQ(r.firstFailureReason, "missedDeadline");
  EXPECT_FALSE(r.completedMeasured); EXPECT_EQ(r.inFlight(), 0u); EXPECT_STREQ(r.completionEvidence, "unverified");
  // Review round 1 (M2): completion is reported against the session it belongs to.
  EXPECT_TRUE(l.setCompleted(id, l.session(id), 3, "writer-append"));
  r = l.row(id);
  EXPECT_EQ(r.completed, 3u); EXPECT_EQ(r.inFlight(), 1u);   // 5 eligible - 3 completed - 1 dropped
  EXPECT_TRUE(r.inFlightKnown());
  l.setEnabled(id, false); l.setEnabled(id, true);
  EXPECT_EQ(l.row(id).eligible, 0u); EXPECT_EQ(l.row(id).firstFailureSequence, -1);
}

TEST(ProgramOutputLedger, NamesAreStable) {
  EXPECT_STREQ(programOutputName(ProgramOutputId::VirtualCamera), "virtualCamera");
  EXPECT_STREQ(programOutputName(ProgramOutputId::MultiviewPgm), "multiviewPgm");
}

TEST(ProgramOutputLedger, EveryOutputAndDropHasItsContractName) {
  const char* outputs[] = {"recording", "rtmp", "srt", "hls", "ndi", "virtualCamera", "display", "multiviewPgm"};
  for (std::size_t i = 0; i < static_cast<std::size_t>(ProgramOutputId::Count); ++i)
    EXPECT_STREQ(programOutputName(static_cast<ProgramOutputId>(i)), outputs[i]);
  const char* drops[] = {"noPicture", "poolExhausted", "consumerQueueFull", "consumerNotReady",
                         "encoderBusy", "appendFailed", "pacerRejected", "retired"};
  for (std::size_t i = 0; i < static_cast<std::size_t>(ProgramOutputDrop::Count); ++i)
    EXPECT_STREQ(programOutputDropName(static_cast<ProgramOutputDrop>(i)), drops[i]);
}

// A drop is the first failure when it comes before any missed deadline, and a
// consumer-counted loss is absolute (setConsumerDrops replaces, never adds).
TEST(ProgramOutputLedger, AFirstDropIsTheFirstFailureAndConsumerDropsAreAbsolute) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Rtmp;
  l.setEnabled(id, true);
  l.eligible(id, 7); l.eligible(id, 8);
  l.dropped(id, ProgramOutputDrop::EncoderBusy, 7);
  l.accepted(id, 8, 0, 10'000'000);                     // 1 s late: a miss, but not the first failure
  auto r = l.row(id);
  EXPECT_EQ(r.firstFailureSequence, 7); EXPECT_STREQ(r.firstFailureReason, "encoderBusy");
  EXPECT_EQ(r.missedDeadline, 1u);
  l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::ConsumerQueueFull, 4, 8);
  l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::ConsumerQueueFull, 4, 8);
  r = l.row(id);
  EXPECT_EQ(r.drops[static_cast<std::size_t>(ProgramOutputDrop::ConsumerQueueFull)], 4u);
  EXPECT_EQ(r.drops[static_cast<std::size_t>(ProgramOutputDrop::EncoderBusy)], 1u);
  // A disabled output ignores every write and keeps its last session for reading.
  l.setEnabled(id, false);
  l.eligible(id, 9); l.accepted(id, 9, 0, 1); l.dropped(id, ProgramOutputDrop::NoPicture, 9);
  r = l.row(id);
  EXPECT_FALSE(r.enabled); EXPECT_EQ(r.eligible, 2u); EXPECT_EQ(r.accepted, 1u); EXPECT_EQ(r.lastSequence, 8);
}

// Enabling an output that is already enabled is not a new session.
TEST(ProgramOutputLedger, ReEnablingAnEnabledOutputKeepsItsCounts) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Ndi;
  l.setEnabled(id, true);
  l.eligible(id, 1);
  l.setEnabled(id, true);
  EXPECT_EQ(l.row(id).eligible, 1u);
}

// Review round 1 (I1): more settled than eligible is a defect. It is counted and
// the row says inFlight is unknown; it is never published as a quiet 0.
TEST(ProgramOutputLedger, MoreSettledThanEligibleIsACountedDefectNotZero) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Recording;
  l.setEnabled(id, true);
  l.eligible(id, 1);
  ASSERT_TRUE(l.setCompleted(id, l.session(id), 2, "writer-append"));
  EXPECT_EQ(l.inFlightDefects(), 0u);
  const auto r = l.row(id);
  EXPECT_TRUE(r.settledExceedsEligible());
  EXPECT_FALSE(r.inFlightKnown());
  EXPECT_EQ(l.inFlightDefects(), 1u) << "the read that saw it counted it";
}

// Review round 1 (M2): a write presenting a previous session's token is dropped
// and counted, so a disable/enable between the check and the write can never
// put the old session's values into the new one.
TEST(ProgramOutputLedger, AStaleSessionsWritesAreDroppedAndCounted) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Recording;
  l.setEnabled(id, true);
  const auto first = l.session(id);
  l.eligible(id, 1);
  l.setEnabled(id, false); l.setEnabled(id, true);
  const auto second = l.session(id);
  EXPECT_NE(first, second);
  EXPECT_FALSE(l.setCompleted(id, first, 5, "writer-append"));
  EXPECT_FALSE(l.setConsumerDrops(id, first, ProgramOutputDrop::ConsumerQueueFull, 3, 1));
  auto r = l.row(id);
  EXPECT_FALSE(r.completedMeasured);
  EXPECT_EQ(r.drops[static_cast<std::size_t>(ProgramOutputDrop::ConsumerQueueFull)], 0u);
  EXPECT_EQ(r.firstFailureSequence, -1);
  EXPECT_EQ(l.staleSessionWrites(), 2u);
  EXPECT_TRUE(l.setCompleted(id, second, 0, "writer-append"));
  EXPECT_TRUE(l.row(id).completedMeasured);
  // A write accepted for a session stops counting the moment that session ends,
  // even with no reset of its fields: values are tagged with their session.
  ASSERT_TRUE(l.setConsumerDrops(id, second, ProgramOutputDrop::ConsumerQueueFull, 7, 1));
  l.setEnabled(id, false); l.setEnabled(id, true);
  r = l.row(id);
  EXPECT_FALSE(r.completedMeasured);
  EXPECT_EQ(r.drops[static_cast<std::size_t>(ProgramOutputDrop::ConsumerQueueFull)], 0u);
  // A disabled output takes no session write either.
  l.setEnabled(id, false);
  EXPECT_FALSE(l.setCompleted(id, l.session(id), 1, "writer-append"));
}

// Review round 1 (M1): lateness is published only once an accept is visible.
// accepted is stored with release AFTER maxLateness, and row() loads accepted
// with acquire BEFORE maxLateness, so a reader that sees accepted >= 1 sees that
// accept's lateness (the publish rule maps accepted == 0 to null).
TEST(ProgramOutputLedger, TheFirstAcceptsLatenessIsVisibleWithIt) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Srt;
  l.setEnabled(id, true);
  EXPECT_EQ(l.row(id).accepted, 0u);
  l.eligible(id, 1);
  l.accepted(id, 1, 1'000, 51'000);
  const auto r = l.row(id);
  EXPECT_EQ(r.accepted, 1u);
  EXPECT_EQ(r.maxLateness100ns, 50'000);
}

// ---- Task 7 review round 2 ---------------------------------------------------
namespace {
using corevideo::core::ProgramOutputLedgerFaultInjection;
struct HookGuard {
  ~HookGuard() {
    ProgramOutputLedgerFaultInjection::afterSessionCheck.store(nullptr);
    ProgramOutputLedgerFaultInjection::duringRowReset.store(nullptr);
    ProgramOutputLedgerFaultInjection::duringRowRead.store(nullptr);
    ProgramOutputLedgerFaultInjection::context.store(nullptr);
  }
};
ProgramOutputId g_hookId = ProgramOutputId::Rtmp;
// What the video thread does between a setter's session check and its write
// (or between a snapshot's settled reads and its eligible read): re-enable.
void reEnable(void* context) {
  auto* ledger = static_cast<ProgramOutputLedger*>(context);
  ledger->setEnabled(g_hookId, false);
  ledger->setEnabled(g_hookId, true);
}
}  // namespace

// M2: a consumer drop that passed its session check and lands after a re-enable
// (the interleaving driven by the test seam) publishes nothing in the new
// session: no drop, no first failure; it is counted as a stale write.
TEST(ProgramOutputLedger, AStaleSetterRacingAReEnableNeverPublishesInTheNewSession) {
  HookGuard guard;
  ProgramOutputLedger l; const auto id = ProgramOutputId::Rtmp; g_hookId = id;
  l.setEnabled(id, true);
  const auto first = l.session(id);
  l.eligible(id, 4);
  ProgramOutputLedgerFaultInjection::context.store(&l);
  ProgramOutputLedgerFaultInjection::afterSessionCheck.store(&reEnable);
  EXPECT_FALSE(l.setConsumerDrops(id, first, ProgramOutputDrop::ConsumerQueueFull, 3, 4));
  ProgramOutputLedgerFaultInjection::afterSessionCheck.store(nullptr);
  EXPECT_NE(l.session(id), first);
  auto r = l.row(id);
  EXPECT_EQ(r.firstFailureSequence, -1) << "the old session's failure surfaced in the new one";
  EXPECT_STREQ(r.firstFailureReason, "");
  EXPECT_EQ(r.drops[static_cast<std::size_t>(ProgramOutputDrop::ConsumerQueueFull)], 0u);
  EXPECT_EQ(l.staleSessionWrites(), 1u);
  // The same for a completion.
  const auto second = l.session(id);
  ProgramOutputLedgerFaultInjection::afterSessionCheck.store(&reEnable);
  EXPECT_FALSE(l.setCompleted(id, second, 9, "writer-append"));
  ProgramOutputLedgerFaultInjection::afterSessionCheck.store(nullptr);
  r = l.row(id);
  EXPECT_FALSE(r.completedMeasured);
  EXPECT_EQ(l.staleSessionWrites(), 2u);
  // A failure in the new session is still recorded normally.
  l.eligible(id, 11);
  l.dropped(id, ProgramOutputDrop::EncoderBusy, 11);
  r = l.row(id);
  EXPECT_EQ(r.firstFailureSequence, 11);
  EXPECT_STREQ(r.firstFailureReason, "encoderBusy");
}

// A consumer failure in the current session is published, and the earlier of the
// two writers' failures is the first one.
TEST(ProgramOutputLedger, TheEarlierOfTheTwoWritersFailuresIsFirst) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Ndi;
  l.setEnabled(id, true);
  l.eligible(id, 3);
  ASSERT_TRUE(l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::ConsumerQueueFull, 1, 3));
  l.eligible(id, 4);
  l.dropped(id, ProgramOutputDrop::NoPicture, 4);
  const auto r = l.row(id);
  EXPECT_EQ(r.firstFailureSequence, 3);
  EXPECT_STREQ(r.firstFailureReason, "consumerQueueFull");
}

// Minor A: a snapshot that overlaps a re-enable (old drops, new eligible = 0)
// is not a defect: the row is marked inconsistent and nothing is counted.
TEST(ProgramOutputLedger, ASnapshotOverlappingAReEnableIsInconsistentNotADefect) {
  HookGuard guard;
  ProgramOutputLedger l; const auto id = ProgramOutputId::Srt; g_hookId = id;
  l.setEnabled(id, true);
  for (std::int64_t s = 1; s <= 3; ++s) { l.eligible(id, s); l.dropped(id, ProgramOutputDrop::NoPicture, s); }
  ProgramOutputLedgerFaultInjection::context.store(&l);
  ProgramOutputLedgerFaultInjection::duringRowRead.store(&reEnable);
  const auto r = l.row(id);
  ProgramOutputLedgerFaultInjection::duringRowRead.store(nullptr);
  EXPECT_FALSE(r.consistent);
  EXPECT_EQ(l.inFlightDefects(), 0u) << "a reset overlapping a snapshot is not a defect";
  EXPECT_TRUE(l.row(id).consistent);
}

// Stage 2 Task 8 (Task 7 review N2): the consumer names the delivery sequence of
// the first frame it lost under each reason, so the first failure is the frame
// the consumer actually dropped, never the video thread's latest sequence at the
// moment the setter happened to run. The earliest reported sequence wins (a
// reason reported later can still name an earlier frame), and a report with no
// known sequence counts its drops but claims no first failure (nothing is
// claimed that was not measured).
TEST(ProgramOutputLedger, AConsumerFailureIsTheSequenceTheConsumerDropped) {
  ProgramOutputLedger l; const auto id = ProgramOutputId::Recording;
  l.setEnabled(id, true);
  for (std::int64_t s = 1; s <= 10; ++s) l.eligible(id, s);
  ASSERT_TRUE(l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::ConsumerNotReady, 1, 4));
  auto r = l.row(id);
  EXPECT_EQ(r.lastSequence, 10);
  EXPECT_EQ(r.firstFailureSequence, 4) << "the dropped frame, not the latest eligible one";
  EXPECT_STREQ(r.firstFailureReason, "consumerNotReady");
  ASSERT_TRUE(l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::NoPicture, 1, 2));
  r = l.row(id);
  EXPECT_EQ(r.firstFailureSequence, 2) << "a later report of an earlier loss moves the first failure";
  EXPECT_STREQ(r.firstFailureReason, "noPicture");
  ASSERT_TRUE(l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::AppendFailed, 1, 9));
  ASSERT_TRUE(l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::ConsumerNotReady, 2, 4));
  r = l.row(id);
  EXPECT_EQ(r.firstFailureSequence, 2);
  EXPECT_STREQ(r.firstFailureReason, "noPicture");
  EXPECT_EQ(r.dropTotal(), 4u);
  // A new session: an unknown sequence (0) counts, and claims nothing.
  l.setEnabled(id, false); l.setEnabled(id, true);
  l.eligible(id, 11);
  ASSERT_TRUE(l.setConsumerDrops(id, l.session(id), ProgramOutputDrop::ConsumerQueueFull, 1, 0));
  r = l.row(id);
  EXPECT_EQ(r.drops[static_cast<std::size_t>(ProgramOutputDrop::ConsumerQueueFull)], 1u);
  EXPECT_EQ(r.firstFailureSequence, -1) << "no measured sequence, no first failure";
  EXPECT_STREQ(r.firstFailureReason, "");
}

TEST(ProgramOutputLedger, SnapshotDuringReopenNeverPublishesThePartialReset) {
  HookGuard hooks;
  ProgramOutputLedger ledger;
  const auto id = ProgramOutputId::Recording;
  ledger.setEnabled(id, true);
  ledger.eligible(id, 1);
  ledger.dropped(id, ProgramOutputDrop::Retired, 1);
  ledger.setEnabled(id, false);
  EXPECT_TRUE(ledger.row(id).consistent);
  ProgramOutputLedgerFaultInjection::context.store(&ledger);
  ProgramOutputLedgerFaultInjection::duringRowReset.store([](void* context) {
    const auto row = static_cast<ProgramOutputLedger*>(context)->row(ProgramOutputId::Recording);
    EXPECT_FALSE(row.consistent);
  });
  ledger.setEnabled(id, true);
  EXPECT_EQ(ledger.inFlightDefects(), 0u);
}
