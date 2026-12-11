#include "core/FollowSpeakerHold.h"
#include "core/RouteSourcePolicy.h"
#include <gtest/gtest.h>

#include <set>
#include <string>
#include <vector>

using corevideo::core::resolveRouteSource;

TEST(RouteSourcePolicy, FixedGuestSurvivesMissingFrameAndRosterReorder) {
  const auto binding = resolveRouteSource({"fixed", {}, {}, {}, "guest-7"});
  EXPECT_EQ(binding.participantId, "guest-7");
  EXPECT_EQ(binding.sourceId, "zoom:guest-7");
}

TEST(RouteSourcePolicy, CaptureInputUsesExactNamespacedFrameIdentity) {
  const auto binding = resolveRouteSource({"capture-input", {}, {}, "camera-2", "guest-7"});
  EXPECT_EQ(binding.participantId, "capture:camera-2");
  EXPECT_EQ(binding.sourceId, "capture:camera-2");
}

TEST(RouteSourcePolicy, ValidMediaTakesPrecedenceOverCaptureAndParticipant) {
  const auto binding = resolveRouteSource({"capture-input", "clip-1", "clip.mp4", "camera-2", "guest-7", {}});
  EXPECT_EQ(binding.kind, "media-video");
  EXPECT_EQ(binding.sourceId, "media:clip-1");
  EXPECT_TRUE(binding.participantId.empty());
}

TEST(RouteSourcePolicy, IncompleteMediaKeepsExistingParticipantBinding) {
  const auto binding = resolveRouteSource({"fixed", "clip-1", {}, {}, "guest-7", {}});
  EXPECT_EQ(binding.kind, "participant-video");
  EXPECT_EQ(binding.sourceId, "zoom:guest-7");
}

// C03: a screen-share route binds the SHARE frame ("share:<pid>"), never the
// sharer's camera, even if a participant id rides the route.
TEST(RouteSourcePolicy, AScreenShareRouteBindsTheShareFrameNeverTheSharersCamera) {
  const auto bound = resolveRouteSource({"screen-share", {}, {}, {}, "guest-7", {}, "share:42"});
  EXPECT_EQ(bound.kind, "screen-share");
  EXPECT_EQ(bound.participantId, "share:42");
  EXPECT_EQ(bound.sourceId, "share:42");
  const auto nobody = resolveRouteSource({"screen-share", {}, {}, {}, "guest-7", {}, {}});
  EXPECT_EQ(nobody.kind, "screen-share");
  EXPECT_TRUE(nobody.participantId.empty());
  EXPECT_TRUE(nobody.sourceId.empty());
}
TEST(RouteSourcePolicy, AShareKeyNeverLeaksIntoAnotherMode) {
  for (const auto* mode : {"fixed", "active-speaker", "capture-input"}) {
    const auto binding = resolveRouteSource({mode, {}, {}, {}, {}, {}, "share:42"});
    EXPECT_TRUE(binding.sourceId.empty()) << mode;
  }
}

TEST(RouteSourcePolicy, AnUnassignedRouteBindsNothingNeverAPositionalGuest) {
  for (const auto* mode : {"fixed", "none", "capture-input", "screen-share"}) {
    const auto binding = resolveRouteSource({mode, {}, {}, {}, {}, {}, {}});
    EXPECT_TRUE(binding.sourceId.empty()) << mode;
    EXPECT_TRUE(binding.participantId.empty()) << mode;
  }
}

// #478 R2: a follow-speaker route shows the DIRECTED speaker, never the frame that
// happens to sit at its route index (the positional fallback, ordered by uuid).
TEST(RouteSourcePolicy, AFollowSpeakerRouteBindsTheDirectedSpeakerNeverAPositionalSource) {
  const auto directed = resolveRouteSource({"active-speaker", {}, {}, {}, {}, "speaker"});
  EXPECT_EQ(directed.participantId, "speaker");
  EXPECT_EQ(directed.sourceId, "zoom:speaker");

  // Nobody directed yet: bind NOTHING rather than a random source.
  const auto nobody = resolveRouteSource({"active-speaker", {}, {}, {}, {}, {}});
  EXPECT_TRUE(nobody.participantId.empty());
  EXPECT_TRUE(nobody.sourceId.empty());

  // A follow route that names a guest explicitly still shows that guest.
  const auto named = resolveRouteSource({"active-speaker", {}, {}, {}, "guest-7", "speaker"});
  EXPECT_EQ(named.participantId, "guest-7");
}

TEST(RouteSourcePolicy, MissingGuestWithoutAssignmentOrFallbackRemainsUnbound) {
  const auto binding = resolveRouteSource({"fixed", {}, {}, {}, {}, {}});
  EXPECT_TRUE(binding.sourceId.empty());
  EXPECT_TRUE(binding.participantId.empty());
}

// #478 N2: a follow route binds only a speaker with a frame THIS tick, falls back to
// the most recent previously directed speaker who has one, and forgets everything
// when the meeting session changes.
namespace {
struct Frames {
  std::set<std::string> ids;
  bool operator()(const std::string& id) const { return ids.count(id) > 0; }
};
}  // namespace

TEST(FollowSpeakerHold, BindsTheDirectedSpeakerOnlyWhileTheyHaveAFrame) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  EXPECT_EQ(hold.pick(Frames{{"alice", "bob"}}), "alice");
  hold.observe(1, "bob");
  EXPECT_EQ(hold.pick(Frames{{"alice", "bob"}}), "bob");
}

TEST(FollowSpeakerHold, ASpeakerDroppedFromTheSourcesMidTalkFallsBackToThePreviousSpeaker) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  hold.observe(1, "bob");
  // An off-air change drops bob from the sources: the director releases him (nobody is
  // directed) and his video is retired in the same tick, so he has no frame.
  hold.observe(1, "");
  EXPECT_EQ(hold.pick(Frames{{"alice"}}), "alice");
  // Nobody remembered has a frame: bind NOBODY (the layer renders empty).
  EXPECT_EQ(hold.pick(Frames{{"carol"}}), "");
}

TEST(FollowSpeakerHold, ASpeakerWhoLeavesIsNeverBoundWhileTheDirectorStillHoldsThem) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  hold.observe(1, "bob");
  // bob leaves: the director may still name him, but with no picture to show he is
  // never bound (no slate); and since #1387 a guest missing from the roster is never
  // held at all (ADirectedGuestWhoLeftTheMeetingIsNotHeld).
  hold.observe(1, "bob");
  EXPECT_EQ(hold.pick(Frames{{"alice"}}), "alice");
}

TEST(FollowSpeakerHold, TheNextMeetingForgetsEveryoneEvenAReusedIdWithAFrame) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "16778240");
  EXPECT_EQ(hold.pick(Frames{{"16778240"}}), "16778240");
  // Leave, then the next meeting (the epoch moves). Zoom reused 16778240 for a DIFFERENT
  // person who is a source here and has a frame: never bound until actually directed.
  hold.observe(2, "");
  EXPECT_EQ(hold.pick(Frames{{"16778240"}}), "");
  EXPECT_TRUE(hold.remembered().empty());
  hold.observe(2, "16778240");
  EXPECT_EQ(hold.pick(Frames{{"16778240"}}), "16778240");
}

// #1387 (owner rule 2026-12-07): "Hold the last active speaker who isn't the host in
// the active-speaker spot and don't drop them from the view." The binding stays
// frame-validated (no picture, no binding: never a slate on Program), but it now
// knows who is still eligible and who is still in the meeting.
namespace {
struct Ids {
  std::set<std::string> ids;
  bool operator()(const std::string& id) const { return ids.count(id) > 0; }
};
struct Not {
  std::set<std::string> ids;
  bool operator()(const std::string& id) const { return ids.count(id) == 0; }
};
}  // namespace

// Owner ruling 2026-12-08 (2): a guest who LEFT the meeting is replaced at once,
// even while the director still names them; the bus may still hold their picture.
TEST(FollowSpeakerHold, ADirectedGuestWhoLeftTheMeetingIsNotHeld) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  hold.observe(1, "bob");
  EXPECT_EQ(hold.pick(Ids{{"alice", "bob"}}, Not{}, Ids{{"alice"}}), "alice");
  EXPECT_EQ(hold.pick(Ids{{"alice", "bob"}}, Not{}, Ids{}), "");
}

TEST(FollowSpeakerHold, APreviousGuestWhoLeftTheMeetingIsNeverHeld) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  hold.observe(1, "bob");
  // The director let bob go (his grace ran out) and nobody is directed. His last
  // picture may still be retained, but he is no longer in the meeting.
  hold.observe(1, "");
  EXPECT_EQ(hold.pick(Ids{{"alice", "bob"}}, Not{}, Ids{{"alice"}}), "alice");
  EXPECT_EQ(hold.pick(Ids{{"alice", "bob"}}, Not{}, Ids{}), "");
}

TEST(FollowSpeakerHold, AnIneligibleGuestIsSkippedForTheLastEligibleOne) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  hold.observe(1, "bob");
  // bob became the host / was excluded / already has his own box in this scene.
  EXPECT_EQ(hold.pick(Ids{{"alice", "bob"}}, Not{{"bob"}}, Ids{{"alice", "bob"}}), "alice");
  EXPECT_EQ(hold.pick(Ids{{"alice", "bob"}}, Not{{"alice", "bob"}}, Ids{{"alice", "bob"}}), "");
}

TEST(FollowSpeakerHold, ANewGuestWithoutAPictureNeverDisplacesTheHeldOne) {
  corevideo::core::FollowSpeakerHold hold;
  hold.observe(1, "alice");
  hold.observe(1, "carol");  // directed, but no picture yet: no slate on Program
  EXPECT_EQ(hold.pick(Ids{{"alice"}}, Not{}, Ids{{"alice", "carol"}}), "alice");
  EXPECT_EQ(hold.pick(Ids{{"alice", "carol"}}, Not{}, Ids{{"alice", "carol"}}), "carol");
}

TEST(FollowSpeakerHold, TheBusKeepsOnlyThisMeetingsRememberedGuests) {
  corevideo::core::FollowSpeakerHold hold;
  EXPECT_TRUE(hold.keepAlive(0).empty());
  hold.observe(1, "alice");
  hold.observe(1, "bob");
  EXPECT_EQ(hold.keepAlive(1), (std::vector<std::string>{"bob", "alice"}));
  // A different epoch than the one remembered: keep nobody (never a reused id).
  EXPECT_TRUE(hold.keepAlive(2).empty());
  hold.observe(2, "");
  EXPECT_TRUE(hold.keepAlive(2).empty());
}
