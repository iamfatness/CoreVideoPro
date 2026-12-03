// C03: what a screen-share route binds, and what Program holds after a share ends.
#include "core/ScreenShareHold.h"

#include <gtest/gtest.h>

#include <cstdint>

using corevideo::core::ScreenShareHold;

TEST(ScreenShareHold, ALiveShareBindsOnEveryScene) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42");
  EXPECT_EQ(hold.bind("pgm"), "share:42");
  EXPECT_EQ(hold.bind("pvw"), "share:42");
  EXPECT_FALSE(hold.holding());
}
TEST(ScreenShareHold, AnEndedShareIsHeldOnTheProgramSceneOnly) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  EXPECT_EQ(hold.bind("pgm"), "share:42");
  EXPECT_EQ(hold.bind("pvw"), "");
  EXPECT_TRUE(hold.holding());
  EXPECT_EQ(hold.heldKey(), "share:42");
}
TEST(ScreenShareHold, ChangingTheProgramSceneReleasesTheHold) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  hold.observe("other", true, "");
  EXPECT_EQ(hold.bind("other"), ""); EXPECT_EQ(hold.bind("pgm"), ""); EXPECT_EQ(hold.heldKey(), "");
}
TEST(ScreenShareHold, AProgramSceneWithoutAShareLayerHoldsNothing) {
  ScreenShareHold hold; hold.observe("pgm", false, "share:42"); hold.observe("pgm", false, "");
  EXPECT_EQ(hold.heldKey(), ""); EXPECT_EQ(hold.bind("pgm"), "");
}
TEST(ScreenShareHold, ANewSharerReplacesTheHeldPicture) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  hold.observe("pgm", true, "share:43");
  EXPECT_EQ(hold.bind("pgm"), "share:43"); EXPECT_EQ(hold.heldKey(), "share:43"); EXPECT_FALSE(hold.holding());
}
TEST(ScreenShareHold, TheHoldDoesNotExpireWithTime) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42");
  for (int tick = 0; tick < 36000; ++tick) hold.observe("pgm", true, "");
  EXPECT_EQ(hold.bind("pgm"), "share:42");
}
// Not in the plan's list, but the other half of rule 2: removing the share
// layer from the Program scene (same scene id) releases a hold already taken.
TEST(ScreenShareHold, RemovingTheShareLayerFromProgramReleasesAHeldPicture) {
  ScreenShareHold hold; hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  ASSERT_TRUE(hold.holding());
  hold.observe("pgm", false, "");
  EXPECT_EQ(hold.heldKey(), ""); EXPECT_FALSE(hold.holding()); EXPECT_EQ(hold.bind("pgm"), "");
}
TEST(ScreenShareHold, TheAccessorsNameTheLiveAndHeldState) {
  ScreenShareHold hold;
  EXPECT_EQ(hold.liveKey(), ""); EXPECT_EQ(hold.heldKey(), ""); EXPECT_EQ(hold.heldSceneId(), "");
  hold.observe("pgm", true, "share:42");
  EXPECT_EQ(hold.liveKey(), "share:42"); EXPECT_EQ(hold.heldSceneId(), "pgm");
  hold.observe("pgm", true, "");
  EXPECT_EQ(hold.liveKey(), ""); EXPECT_EQ(hold.heldSceneId(), "pgm");
}

// --- Review round 1 ---------------------------------------------------------
// The hold survives leave and Engine off, but never a NEW meeting (#478: never
// bind something from the previous meeting; Zoom reuses per-meeting user ids).
TEST(ScreenShareHold, ANewMeetingReleasesTheHoldButLeavingDoesNot) {
  ScreenShareHold hold;
  hold.observe("pgm", true, "share:42", {}, 1);
  hold.observe("pgm", true, "", {}, 1);  // share ended; still the same meeting (or left it)
  ASSERT_EQ(hold.bind("pgm"), "share:42");
  hold.observe("pgm", true, "", {}, 2);  // a new join, same Program scene id
  EXPECT_EQ(hold.heldKey(), "");
  EXPECT_EQ(hold.bind("pgm"), "");
  EXPECT_FALSE(hold.holding());
}
// A fade Take away from a held share keeps the hold for the OUTGOING scene
// until the transition completes, even when the incoming scene has no share.
TEST(ScreenShareHold, AFadeAwayKeepsTheHoldForTheOutgoingSceneUntilItCompletes) {
  ScreenShareHold hold;
  hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  hold.observe("next", false, "", "pgm");
  EXPECT_EQ(hold.bind("pgm"), "share:42") << "the fading-out layer must keep its picture";
  EXPECT_EQ(hold.bind("next"), "");
  EXPECT_EQ(hold.heldKey(), "share:42");
  hold.observe("next", false, "", "");  // transition complete
  EXPECT_EQ(hold.bind("pgm"), "");
  EXPECT_EQ(hold.heldKey(), "");
}
// A hold whose picture is not available (no frame for the key) binds nothing,
// so the layer takes the #480 blank branch instead of a slate.
TEST(ScreenShareHold, AHeldKeyWithNoPictureBindsNothing) {
  ScreenShareHold hold;
  hold.observe("pgm", true, "share:42"); hold.observe("pgm", true, "");
  hold.setHeldFrameAvailable(false);
  EXPECT_EQ(hold.bind("pgm"), "");
  EXPECT_EQ(hold.heldKey(), "share:42") << "the bus is still asked to keep it";
  EXPECT_FALSE(hold.heldFrameAvailable());
  hold.setHeldFrameAvailable(true);
  EXPECT_EQ(hold.bind("pgm"), "share:42");
}

using corevideo::core::ShareLiveness;
constexpr std::int64_t kMs = 1'000'000;
TEST(ShareLiveness, AShareIsLiveOnlyWhileItsFrameIdAdvances) {
  ShareLiveness live;
  live.beginTick(); live.see("share:42", 1, 0); live.endTick();
  EXPECT_EQ(live.freshestLiveKey(0), "share:42");
  // The decoded slot keeps re-serving frame 1: not an advance.
  live.beginTick(); live.see("share:42", 1, ShareLiveness::kLiveWindowNs - kMs); live.endTick();
  EXPECT_EQ(live.freshestLiveKey(ShareLiveness::kLiveWindowNs - kMs), "share:42");
  live.beginTick(); live.see("share:42", 1, ShareLiveness::kLiveWindowNs); live.endTick();
  EXPECT_EQ(live.freshestLiveKey(ShareLiveness::kLiveWindowNs), "") << "a stopped share is not live";
  live.beginTick(); live.see("share:42", 2, ShareLiveness::kLiveWindowNs + kMs); live.endTick();
  EXPECT_EQ(live.freshestLiveKey(ShareLiveness::kLiveWindowNs + kMs), "share:42") << "a new frame revives it";
}
TEST(ShareLiveness, TheAdvancingShareWinsNotTheAlphabeticallyFirst) {
  ShareLiveness live;
  live.beginTick(); live.see("share:42", 7, 0); live.see("share:43", 1, 0); live.endTick();
  for (std::int64_t t = 1; t <= 5; ++t) {
    live.beginTick(); live.see("share:42", 7, t * 16 * kMs); live.see("share:43", 1 + t, t * 16 * kMs); live.endTick();
  }
  EXPECT_EQ(live.freshestLiveKey(80 * kMs), "share:43");
}
TEST(ShareLiveness, AnAbsentShareIsForgotten) {
  ShareLiveness live;
  live.beginTick(); live.see("share:42", 1, 0); live.endTick();
  live.beginTick(); live.endTick();
  EXPECT_EQ(live.freshestLiveKey(kMs), "");
}
