#include "core/ProgramPublishCoalescing.h"

#include "core/MediaCore.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

// Stage 1 of the uncounted stream loss (docs/superpowers/specs/
// 2026-11-27-mac-program-buffer-design.md section 3): the unbuffered
// video-out tick copies the LATEST published Program frame after a wake, so a
// frame replaced before the copy vanished with no counter.

TEST(ProgramPublishCoalescing, CountsOnlyFramesReplacedBeforeTheyWereTaken) {
  using corevideo::core::coalescedProgramFrames;
  EXPECT_EQ(coalescedProgramFrames(0, 5), 0u);   // first observation
  EXPECT_EQ(coalescedProgramFrames(5, 5), 0u);   // idle wake
  EXPECT_EQ(coalescedProgramFrames(5, 6), 0u);   // one new frame
  EXPECT_EQ(coalescedProgramFrames(5, 8), 2u);
  EXPECT_EQ(coalescedProgramFrames(8, 3), 0u);   // sequence restarted
}

// The node is read by the qualification harness, so it must exist on a fresh
// core: zero is the healthy reading, an absent key is not.
TEST(ProgramPublishCoalescing, TheSnapshotPublishesCoalescedFramesUnconditionally) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  const auto state = core.sessionState();
  const auto* evidence = state.get("realtimeEvidence");
  ASSERT_NE(evidence, nullptr);
  const auto* videoOutput = evidence->get("videoOutput");
  ASSERT_NE(videoOutput, nullptr);
  ASSERT_NE(videoOutput->get("coalescedFrames"), nullptr)
      << "realtimeEvidence.videoOutput.coalescedFrames must be published before any output starts";
  EXPECT_EQ(videoOutput->getNumber("coalescedFrames"), 0);
}

// Stage 2: RtmpVideoFramePacer rejections. A fresh sender record starts at
// zero, beside framesSent.
TEST(ProgramPublishCoalescing, ASenderRecordStartsWithNoPacerRejections) {
  corevideo::modules::OutputSender sender;
  EXPECT_EQ(sender.framesSent, 0);
  EXPECT_EQ(sender.framesPacerRejected, 0);
}
