// C03: what a screen-share route binds, and what Program holds after a share ends.
#include "core/ScreenShareHold.h"

#include <gtest/gtest.h>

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
