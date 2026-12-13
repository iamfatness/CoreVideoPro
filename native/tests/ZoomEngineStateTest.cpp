#include "modules/ZoomEngineClient.h"
#include "modules/ZoomEngineState.h"

#include <gtest/gtest.h>

namespace {

corevideo::modules::ZoomEngineEvent eventFrom(const std::string& line) {
  auto event = corevideo::modules::parseZoomEngineEvent(line);
  EXPECT_TRUE(event.has_value());
  return event.value_or(corevideo::modules::ZoomEngineEvent{});
}

}  // namespace

TEST(ZoomEngineRuntimeState, RosterKnowledgeDistinguishesExplicitEmptyFromLostEngine) {
  corevideo::modules::ZoomEngineRuntimeState state;
  EXPECT_FALSE(state.hasAuthoritativeRoster());
  state.apply(eventFrom(R"({"cmd":"joined"})"), 0);
  EXPECT_FALSE(state.hasAuthoritativeRoster());
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"test"}]})"), 1);
  EXPECT_TRUE(state.hasAuthoritativeRoster());
  state.apply(eventFrom(R"({"cmd":"left"})"), 2);
  EXPECT_TRUE(state.hasAuthoritativeRoster());
  EXPECT_TRUE(state.participantIds().empty());
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"stale"}]})"), 3);
  EXPECT_TRUE(state.participantIds().empty());
  state.apply(eventFrom(R"({"cmd":"error","stage":"engine_disconnected","message":"test"})"), 4);
  EXPECT_FALSE(state.hasAuthoritativeRoster());
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":2,"roster_revision":1,"participants":[]})"), 5);
  EXPECT_TRUE(state.hasAuthoritativeRoster());
  EXPECT_TRUE(state.participantIds().empty());
  state.reset();
  EXPECT_FALSE(state.hasAuthoritativeRoster());
}

TEST(ZoomEngineRuntimeState, RetainsBoundedSubscriptionResponsesWithoutChangingDelivery) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"joined"})"), 0);
  state.apply(eventFrom(R"({"cmd":"debug","stage":"auth","message":"secret"})"), 1);
  state.apply(eventFrom(R"({"cmd":"debug","stage":"set_resolution","source_uuid":"camera-42","participant_id":42,"code":0,"resolution":2,"message":"must not retain"})"), 100);
  state.apply(eventFrom(R"({"cmd":"debug","stage":"video_subscribe","source_uuid":"camera-42","participant_id":42,"code":0,"resolution":2})"), 101);
  state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"camera-42","participant_id":42,"w":1280,"h":720})"), 102);
  auto evidence = state.subscriptionSdkEvidence();
  const auto* events = evidence.get("events");
  ASSERT_NE(events, nullptr);
  ASSERT_EQ(events->asArray().size(), 2u);
  EXPECT_EQ(events->asArray()[0].getNumber("sdkCode"), 0);
  EXPECT_EQ(events->asArray()[0].getNumber("resolution"), 2);
  EXPECT_EQ(events->asArray()[0].getNumber("observedMonotonicMs"), 100);
  EXPECT_EQ(events->asArray()[0].get("message"), nullptr);
  // A successful 1080p request is not evidence that the SDK delivered 1080p.
  ASSERT_EQ(state.snapshot().subscriptions.size(), 1u);
  EXPECT_EQ(state.snapshot().subscriptions[0].width, 1280u);
  for (int i = 0; i < 70; ++i)
    state.apply(eventFrom(R"({"cmd":"debug","stage":"video_subscribe","code":7,"resolution":2})"), 200 + i);
  evidence = state.subscriptionSdkEvidence();
  EXPECT_EQ(evidence.get("events")->asArray().size(), 64u);
  EXPECT_EQ(evidence.getNumber("dropped"), 8);
  EXPECT_EQ(evidence.get("events")->asArray().front().getNumber("sequence"), 9);
  state.apply(eventFrom(R"({"cmd":"left"})"), 300);
  EXPECT_TRUE(state.subscriptionSdkEvidence().get("events")->asArray().empty());
  EXPECT_EQ(state.subscriptionSdkEvidence().getNumber("dropped"), 0);
}

TEST(ZoomEngineRuntimeState, MapsEngineEventsToSpineRosterState) {
  corevideo::modules::ZoomEngineRuntimeState state;

  state.apply(eventFrom(R"({"cmd":"ready"})"), 0);
  state.apply(eventFrom(R"({"cmd":"auth_ok"})"), 0);
  state.apply(eventFrom(R"({"cmd":"joined"})"), 0);
  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Sophia Martinez","has_video":true,"is_talking":false,"is_muted":false,"is_sharing_screen":false},{"id":77,"name":"David Chen","has_video":true,"is_talking":false,"is_muted":true,"is_sharing_screen":true,"network_quality":"recovering"}]})"), 0);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 100);

  const auto snapshot = state.snapshot();
  EXPECT_EQ(snapshot.meetingState, "in-meeting");
  // Muted challengers cannot displace the stable incumbent.
  EXPECT_EQ(snapshot.activeSpeakerId, "42");
  EXPECT_EQ(snapshot.screenShareParticipantId, "77");
  ASSERT_TRUE(snapshot.participants.size() == 2u);
  EXPECT_EQ(snapshot.participants[0].id, 42u);
  EXPECT_EQ(snapshot.participants[1].displayName, "David Chen");
  EXPECT_TRUE(snapshot.events.size() >= 4u);

  const auto participants = state.participantsJson();
  ASSERT_TRUE(participants.size() == 2u);
  EXPECT_EQ(participants[0].getString("sdkUserId"), "42");
  EXPECT_EQ(participants[0].getString("displayName"), "Sophia Martinez");
  EXPECT_TRUE(participants[0].get("videoOn")->asBool());
  EXPECT_FALSE(participants[0].get("muted")->asBool());
  EXPECT_TRUE(participants[0].get("talking")->asBool());
  EXPECT_EQ(participants[1].getString("sdkUserId"), "77");
  EXPECT_TRUE(participants[1].get("muted")->asBool());
  EXPECT_FALSE(participants[1].get("talking")->asBool());
  EXPECT_TRUE(participants[1].get("sharingScreen")->asBool());
  // #765: no invented meter, and network quality only where the SDK measured it.
  EXPECT_EQ(participants[0].get("audioLevel"), nullptr);
  EXPECT_EQ(participants[0].get("networkQuality"), nullptr);
  EXPECT_EQ(participants[1].getString("networkQuality"), "recovering");
}

TEST(ZoomEngineRuntimeState, PreservesUtf8ParticipantIdentityAcrossIpcJson) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Elena Kovač — 東京","has_video":true,"is_talking":true,"is_muted":false}]})"),
      0);

  const auto snapshot = state.snapshot();
  ASSERT_EQ(snapshot.participants.size(), 1u);
  EXPECT_EQ(snapshot.participants[0].displayName, "Elena Kovač — 東京");
  const auto participants = state.participantsJson();
  ASSERT_EQ(participants.size(), 1u);
  EXPECT_EQ(participants[0].getString("displayName"), "Elena Kovač — 東京");
}

TEST(ZoomEngineRuntimeState, VersionedRosterRejectsLateMuteAndOldMeeting) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"Guest","is_muted":true}]})"), 1);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"participants":[{"id":42,"name":"Guest","is_muted":false}]})"), 2);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"Guest","is_muted":true}]})"), 3);
  ASSERT_EQ(state.snapshot().participants.size(), 1u);
  EXPECT_FALSE(state.snapshot().participants[0].isMuted);
  EXPECT_EQ(state.snapshot().rosterRevision, 2u);

  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":2,"roster_revision":1,"participants":[{"id":42,"name":"New guest","is_muted":false}]})"), 4);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":3,"participants":[{"id":42,"name":"Old guest","is_muted":true}]})"), 5);
  ASSERT_EQ(state.snapshot().participants.size(), 1u);
  EXPECT_EQ(state.snapshot().participants[0].displayName, "New guest");
  EXPECT_FALSE(state.snapshot().participants[0].isMuted);
  EXPECT_EQ(state.snapshot().meetingGeneration, 2u);

  state.apply(eventFrom(R"({"cmd":"left"})"), 6);
  EXPECT_TRUE(state.snapshot().participants.empty());
  EXPECT_EQ(state.snapshot().rosterRevision, 2u);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":2,"roster_revision":1,"participants":[{"id":42,"name":"Late guest","is_muted":true}]})"), 7);
  EXPECT_TRUE(state.snapshot().participants.empty());
}

TEST(ZoomEngineRuntimeState, ReusedSdkIdGetsNewSourceIncarnation) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"First","persistent_id":"first","is_muted":true}]})"), 1);
  const auto first = state.snapshot().participants.at(0).sourceGeneration;
  ASSERT_GT(first, 0u);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"participants":[{"id":42,"name":"First","persistent_id":"first","is_muted":false}]})"), 2);
  EXPECT_EQ(state.snapshot().participants.at(0).sourceGeneration, first);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":3,"participants":[]})"), 3);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":4,"participants":[{"id":42,"name":"Second","persistent_id":"second","is_muted":false}]})"), 4);
  const auto second = state.snapshot().participants.at(0).sourceGeneration;
  EXPECT_GT(second, first);
  EXPECT_EQ(state.participantsJson().at(0).getString("displayName"), "Second");
  state.recordFrameIngestSuccess("old-stream", 42, 640, 360, 1, 5.0, first);
  EXPECT_EQ(state.snapshot().subscriptions.at(0).sourceGeneration, first);
  state.recordFrameIngestSuccess("old-stream", 42, 1280, 720, 2, 6.0, second);
  EXPECT_EQ(state.snapshot().subscriptions.at(0).sourceGeneration, second);
  EXPECT_EQ(state.snapshot().subscriptions.at(0).framesIngested, 1u);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"participants":[{"id":42,"name":"First","is_muted":true}]})"), 5);
  EXPECT_EQ(state.participantsJson().at(0).getString("displayName"), "Second");
}

TEST(ZoomEngineRuntimeState, DebouncesActiveSpeakerAndHonorsIncumbentHold) {
  corevideo::modules::ZoomEngineRuntimeState state;
  const auto roster = eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_muted":false},{"id":77,"name":"Guest","has_video":true,"is_talking":false,"is_muted":false}]})");
  state.apply(roster, 1'000);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 1'100);

  state.advanceActiveSpeaker(1'700);  // sensitivity met, hold not met
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");

  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 1'800.0);
  state.advanceActiveSpeaker(3'000);  // both windows met
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
}

TEST(ZoomEngineRuntimeState, HostTalkingKeepsGuestWithFreshFrame) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_muted":false,"is_host":true},{"id":77,"name":"Guest","has_video":true,"is_talking":false,"is_muted":false}]})"), 1'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "");
  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 1'001.0);
  state.advanceActiveSpeaker(1'002);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":42})"), 1'100);
  state.advanceActiveSpeaker(10'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":2,"roster_revision":1,"active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_host":true}]})"), 11'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "");
}

// #1387 (owner rule 2026-12-07): hold the last guest who spoke. The host talking
// over a guest who has since muted or turned their camera off must not hand the
// spot to a different guest who never took the floor; only another GUEST taking
// the floor (past sensitivity and hold) moves it.
TEST(ZoomEngineRuntimeState, HostTalkingNeverHandsTheSpotToAGuestWhoDidNotSpeak) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"Host","has_video":true,"is_host":true},{"id":77,"name":"Ana","has_video":true},{"id":88,"name":"Ben","has_video":true}]})"), 1'000);
  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 1'001.0);
  state.recordFrameIngestSuccess("participant-video-88-camera", 88, 1280, 720, 1, 1'001.0);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 1'010);
  ASSERT_EQ(state.snapshot().activeSpeakerId, "77");

  // Ana mutes and turns her camera off; the host talks for a long time.
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_host":true},{"id":77,"name":"Ana","has_video":false,"is_muted":true},{"id":88,"name":"Ben","has_video":true}]})"), 5'000);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":42})"), 5'100);
  state.advanceActiveSpeaker(20'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77") << "the host talking handed the spot to a silent guest";

  // Ben actually takes the floor: he gets the spot once sensitivity and hold pass.
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":88})"), 20'100);
  state.advanceActiveSpeaker(20'200);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
  state.advanceActiveSpeaker(23'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "88");
}

// #1387 owner ruling 2026-12-08 (2): a held guest who LEAVES the meeting is replaced
// at once. "Left" means missing from a delivered roster; an EMPTY roster (an SDK
// gap) is not a leave and keeps the 60 s grace.
TEST(ZoomEngineRuntimeState, AGuestWhoLeavesTheRosterIsReleasedAtOnceButARosterGapIsNot) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"Host","has_video":true,"is_host":true},{"id":77,"name":"Ana","has_video":true},{"id":88,"name":"Ben","has_video":true}]})"), 1'000);
  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 1'001.0);
  state.recordFrameIngestSuccess("participant-video-88-camera", 88, 1280, 720, 1, 1'001.0);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 1'010);
  ASSERT_EQ(state.snapshot().activeSpeakerId, "77");

  // An empty roster is a gap, not a departure: Ana keeps the spot.
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"participants":[]})"), 2'000);
  state.advanceActiveSpeaker(30'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");

  // Ana is missing from a delivered roster: she left. The spot moves at once to the
  // next eligible guest with a picture (Ben), never waiting out the grace.
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":3,"participants":[{"id":42,"name":"Host","has_video":true,"is_host":true},{"id":88,"name":"Ben","has_video":true}]})"), 31'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "88") << "a departed guest held the spot";
}

// #1387 owner ruling 2026-12-08 (3): a guest the operator removes from the show
// (no longer a source) leaves the spot NOW, and the spot moves to the next
// eligible guest with a picture.
TEST(ZoomEngineRuntimeState, AGuestRemovedFromTheSourcesLeavesTheSpotForTheNextGuest) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"Host","has_video":true,"is_host":true},{"id":77,"name":"Ana","has_video":true},{"id":88,"name":"Ben","has_video":true}]})"), 1'000);
  state.setSpeakerSources(true, {77, 88}, 1'000);
  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 1'001.0);
  state.recordFrameIngestSuccess("participant-video-88-camera", 88, 1280, 720, 1, 1'001.0);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 1'010);
  ASSERT_EQ(state.snapshot().activeSpeakerId, "77");
  state.setSpeakerSources(true, {88}, 2'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "88");
}

// #1387 owner ruling 2026-12-08 (4): the operator's pin ("hold guest") survives the
// pinned guest muting or turning the camera off; only the operator releases it
// (or the guest leaves, is excluded, or is removed from the show).
TEST(ZoomEngineRuntimeState, TheOperatorPinSurvivesMuteAndCameraOffUntilReleased) {
  using corevideo::rpc::Json;
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":42,"name":"Host","has_video":true,"is_host":true},{"id":77,"name":"Ana","has_video":true},{"id":88,"name":"Ben","has_video":true}]})"), 1'000);
  state.setSpeakerSources(true, {77, 88}, 1'000);
  for (uint32_t id : {77u, 88u})
    state.recordFrameIngestSuccess("participant-video-" + std::to_string(id) + "-camera", id, 640, 360, 1, 1'001);
  state.applySpeakerControl(Json::Object{{"serial", 1}, {"action", "hold"}, {"participant", 77},
      {"sourceGeneration", static_cast<double>(state.sourceGenerationForParticipant(77))}}, 1'002);
  ASSERT_EQ(state.speakerControlStatus().getString("heldGuest"), "77");

  state.apply(eventFrom(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"active_speaker_id":88,"participants":[{"id":42,"name":"Host","has_video":true,"is_host":true},{"id":77,"name":"Ana","has_video":false,"is_muted":true},{"id":88,"name":"Ben","has_video":true,"is_talking":true}]})"), 2'000);
  state.advanceActiveSpeaker(20'000);
  EXPECT_EQ(state.speakerControlStatus().getString("heldGuest"), "77") << "mute/camera-off released the pin";
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");

  state.applySpeakerControl(Json::Object{{"serial", 2}, {"action", "follow"}}, 20'001);
  state.advanceActiveSpeaker(23'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "88");

  // A pin on a guest who is then removed from the show is dropped.
  state.applySpeakerControl(Json::Object{{"serial", 3}, {"action", "hold"}, {"participant", 88},
      {"sourceGeneration", static_cast<double>(state.sourceGenerationForParticipant(88))}}, 23'001);
  ASSERT_EQ(state.speakerControlStatus().getString("heldGuest"), "88");
  state.setSpeakerSources(true, {77}, 23'002);
  EXPECT_EQ(state.speakerControlStatus().getString("heldGuest"), "");
}

TEST(ZoomEngineRuntimeState, OperatorHoldAndResumeRespectSourceGenerationAndShotTiming) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"active_speaker_id":42,"participants":[{"id":42,"has_video":true,"is_talking":true},{"id":77,"has_video":true}]})"), 1000);
  state.setSpeakerSources(true, {42, 77}, 1000);
  for (uint32_t id : {42u, 77u})
    state.recordFrameIngestSuccess("participant-video-" + std::to_string(id) + "-camera", id, 640, 360, 1, 1001);
  const auto generation = state.sourceGenerationForParticipant(77);
  using corevideo::rpc::Json;
  Json::Object pin{{"serial", 2}, {"action", "hold"}, {"participant", 77},
                   {"sourceGeneration", static_cast<double>(generation)}};
  state.applySpeakerControl(Json::Object{{"serial",1},{"action","timing"},{"sensitivityMs",100},{"holdMs",500}}, 1001);
  state.applySpeakerControl(pin, 1002);
  EXPECT_EQ(state.speakerControlStatus().getString("heldGuest"), "77");
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":42})"), 1100);
  state.advanceActiveSpeaker(3500);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
  state.applySpeakerControl(Json::Object{{"serial",3},{"action","follow"}}, 3501);
  state.applySpeakerControl(pin, 3502);
  state.advanceActiveSpeaker(3599);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
  state.advanceActiveSpeaker(3602);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");
  pin["serial"] = 4;
  pin["sourceGeneration"] = static_cast<double>(generation + 1);
  state.applySpeakerControl(pin, 3603);
  EXPECT_FALSE(state.speakerControlStatus().getString("error").empty());
  EXPECT_EQ(state.speakerControlStatus().getString("heldGuest"), "");
}

TEST(ZoomEngineRuntimeState, OperatorCanExcludeMultipleGuestsWithoutExcludingAReusedMeetingId) {
  using corevideo::rpc::Json;
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"active_speaker_id":42,"participants":[{"id":42,"has_video":true},{"id":77,"has_video":true}]})"), 1000);
  state.setSpeakerSources(true, {42,77}, 1000);
  for (uint32_t id : {42u, 77u})
    state.recordFrameIngestSuccess("participant-video-" + std::to_string(id) + "-camera", id, 640, 360, 1, 1001);
  int serial = 0;
  auto command = [&](const char* action, uint32_t id, uint64_t generation) {
    ++serial;
    state.applySpeakerControl(Json::Object{{"action",action},{"serial",serial},{"participant",static_cast<double>(id)},
        {"sourceGeneration",static_cast<double>(generation)}}, 1010 + serial);
  };
  const auto hostGeneration = state.sourceGenerationForParticipant(42);
  command("hold", 42, hostGeneration);
  command("exclude", 42, hostGeneration);
  EXPECT_EQ(state.speakerControlStatus().getString("heldGuest"), "");
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
  state.setSpeakerExclusions({}, 1020); // ordinary shell refresh
  command("hold", 42, hostGeneration);
  EXPECT_FALSE(state.speakerControlStatus().getString("error").empty());
  command("exclude", 77, state.sourceGenerationForParticipant(77));
  EXPECT_EQ(state.snapshot().activeSpeakerId, "");
  command("include", 42, hostGeneration);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");
  command("exclude", 42, hostGeneration);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":2,"participants":[]})"), 1030);
  state.apply(eventFrom(R"({"cmd":"participants","meeting_generation":1,"roster_revision":3,"active_speaker_id":42,"participants":[{"id":42,"has_video":true}]})"), 1040);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");
  command("exclude", 42, hostGeneration);
  EXPECT_FALSE(state.speakerControlStatus().getString("error").empty());
}

TEST(ZoomEngineRuntimeState, SelfAndOperatorExcludedPeopleNeverTakeFollowSpeaker) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Me","has_video":true,"is_talking":true,"is_me":true},{"id":77,"name":"Excluded","has_video":true},{"id":88,"name":"Guest","has_video":true}]})"), 1'000);
  state.setSpeakerExclusions({77}, 1'001);
  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 1'002.0);
  state.recordFrameIngestSuccess("participant-video-88-camera", 88, 1280, 720, 1, 1'002.0);
  state.advanceActiveSpeaker(1'003);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "88");
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 2'000);
  state.advanceActiveSpeaker(10'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "88");
}

// #478 R1: the director follows the talker only among the shell's SOURCES.
TEST(ZoomEngineRuntimeState, DirectsOnlyAmongSourcesAndReleasesANonSourceIncumbent) {
  corevideo::modules::ZoomEngineRuntimeState state;
  // 42 (not a source) talks first and fills the vacancy; 77 is on the wall.
  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_muted":false},{"id":77,"name":"Guest","has_video":true,"is_talking":false,"is_muted":false}]})"), 1'000);
  ASSERT_EQ(state.snapshot().activeSpeakerId, "42");

  state.setSpeakerSources(true, {77}, 1'100);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "");  // a non-source incumbent is released

  // 42 keeps talking: never directed again.
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":42})"), 1'200);
  state.advanceActiveSpeaker(10'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "");

  // The source talks: directed (vacancy, so no hold to wait out).
  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 10'001.0);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 10'002);
  state.advanceActiveSpeaker(10'003);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");

  // Lifting the filter restores the old rule.
  state.setSpeakerSources(false, {}, 10'004);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
}

TEST(ZoomEngineRuntimeState, RetainsIncumbentUntilChallengerHasAFreshFrame) {
  corevideo::modules::ZoomEngineRuntimeState state;
  const auto roster = eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_muted":false},{"id":77,"name":"Guest","has_video":true,"is_talking":false,"is_muted":false}]})");
  state.apply(roster, 1'000);
  state.apply(eventFrom(R"({"cmd":"active_speaker","participant_id":77})"), 1'100);

  state.advanceActiveSpeaker(4'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");

  state.recordFrameIngestSuccess("participant-video-77-camera", 77, 1280, 720, 1, 4'001.0);
  state.advanceActiveSpeaker(4'002);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "77");
}

TEST(ZoomEngineRuntimeState, KeepsIncumbentThroughMuteVideoOffAndBriefRosterLoss) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Host","has_video":true,"is_talking":true,"is_muted":false}]})"), 1'000);
  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":0,"participants":[{"id":42,"name":"Host","has_video":false,"is_talking":false,"is_muted":true}]})"), 2'000);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");

  state.apply(eventFrom(R"({"cmd":"participants","active_speaker_id":0,"participants":[]})"), 3'000);
  state.advanceActiveSpeaker(62'999);
  EXPECT_EQ(state.snapshot().activeSpeakerId, "42");
}

TEST(ZoomEngineRuntimeState, TracksFrameAudioAndErrorEvidence) {
  corevideo::modules::ZoomEngineRuntimeState state;

  state.apply(eventFrom(R"({"cmd":"joined"})"));
  state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"source-1","participant_id":42,"w":1280,"h":720})"));
  state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"source-1","participant_id":42,"w":1280,"h":720})"));
  state.apply(eventFrom(R"({"cmd":"audio","source_uuid":"source-1","participant_id":42,"byte_len":960})"));
  state.apply(eventFrom(R"({"cmd":"error","msg":"raw_data_unavailable"})"));

  const auto snapshot = state.snapshot();
  // A mid-meeting engine error is EVIDENCE (a warning), not a state change:
  // demoting to "error" made the shell read "not in a meeting" while live
  // (owner-hit: raw_media_start_failed while the record privilege was
  // pending). Pre-join errors still move the state to "error".
  EXPECT_EQ(snapshot.meetingState, "in-meeting");
  ASSERT_TRUE(snapshot.subscriptions.size() == 2u);
  EXPECT_EQ(snapshot.subscriptions[0].participantId, "42");
  EXPECT_EQ(snapshot.subscriptions[0].kind, "participant-video");
  EXPECT_EQ(snapshot.subscriptions[0].framesReceived, 2u);
  EXPECT_EQ(snapshot.subscriptions[0].width, 1280u);
  EXPECT_EQ(snapshot.subscriptions[1].kind, "participant-audio");
  EXPECT_EQ(snapshot.subscriptions[1].audioPacketsReceived, 1u);
  ASSERT_TRUE(snapshot.warnings.size() == 1u);
  EXPECT_EQ(snapshot.warnings[0], "raw_data_unavailable");
}

TEST(ZoomEngineRuntimeState, ImmediateJoinFailureMovesSnapshotToError) {
  corevideo::modules::ZoomEngineRuntimeState state;

  state.apply(eventFrom(R"({"cmd":"auth_ok"})"));
  state.apply(eventFrom(R"({"cmd":"error","stage":"join","msg":"join_failed","code":3,"reason":"SDKERR_UNAUTHENTICATION"})"));

  const auto snapshot = state.snapshot();
  EXPECT_EQ(snapshot.meetingState, "error");
  ASSERT_TRUE(snapshot.warnings.size() == 1u);
  EXPECT_EQ(snapshot.warnings[0], "join_failed: SDKERR_UNAUTHENTICATION");
}

TEST(ZoomEngineRuntimeState, TracksFrameFreshnessAndFirstFrameTimingPerParticipant) {
  corevideo::modules::ZoomEngineRuntimeState state;

  state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"source-1","participant_id":42,"w":1280,"h":720})"));
  state.recordFrameIngestSuccess("source-1", 42, 320, 180, 10, 125.0);
  state.refreshFrameFreshness(900.0, 1000.0);

  auto snapshot = state.snapshot();
  ASSERT_TRUE(snapshot.subscriptions.size() == 1u);
  EXPECT_EQ(snapshot.subscriptions[0].participantId, "42");
  EXPECT_EQ(snapshot.subscriptions[0].firstFrameAtMs, 125.0);
  EXPECT_EQ(snapshot.subscriptions[0].firstFrameDelayMs, 125.0);
  EXPECT_EQ(snapshot.subscriptions[0].lastFrameAtMs, 125.0);
  EXPECT_EQ(snapshot.subscriptions[0].lastFrameAgeMs, 775.0);
  EXPECT_EQ(snapshot.subscriptions[0].lastFrameId, 10u);
  EXPECT_TRUE(snapshot.subscriptions[0].frameFresh);
  EXPECT_TRUE(snapshot.warnings.empty());

  state.refreshFrameFreshness(1200.0, 1000.0);
  snapshot = state.snapshot();
  ASSERT_TRUE(snapshot.subscriptions.size() == 1u);
  EXPECT_FALSE(snapshot.subscriptions[0].frameFresh);
  EXPECT_EQ(snapshot.subscriptions[0].lastFrameAgeMs, 1075.0);
  ASSERT_TRUE(snapshot.warnings.size() == 1u);
  EXPECT_NE(snapshot.warnings[0].find("stale"), std::string::npos);
}

TEST(ZoomEngineRuntimeState, CountsRepeatedAndMalformedSharedMemoryFrames) {
  corevideo::modules::ZoomEngineRuntimeState state;

  state.recordFrameIngestSuccess("source-1", 42, 320, 180, 22, 100.0);
  state.recordFrameIngestSuccess("source-1", 42, 320, 180, 22, 133.0);
  state.recordFrameIngestFailure("source-1", 42, "shared memory snapshot was incomplete");

  const auto snapshot = state.snapshot();
  ASSERT_TRUE(snapshot.subscriptions.size() == 1u);
  EXPECT_EQ(snapshot.subscriptions[0].staleFrameCount, 1u);
  EXPECT_EQ(snapshot.subscriptions[0].malformedFrameCount, 1u);
  EXPECT_FALSE(snapshot.subscriptions[0].frameFresh);
  ASSERT_TRUE(snapshot.warnings.size() == 2u);
  EXPECT_NE(snapshot.warnings[0].find("repeated stale frame 22"), std::string::npos);
  EXPECT_NE(snapshot.warnings[1].find("malformed or unavailable"), std::string::npos);
}

TEST(ZoomEngineRuntimeState, ExposesCompositorVideoFramesFromSubscriptionStats) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"src-1","participant_id":42,"width":1280,"height":720})"));
  const auto frames = state.pollCompositorVideoFrames(99);
  ASSERT_TRUE(frames.size() == 1u);
  EXPECT_EQ(frames[0].participantId, "42");
  EXPECT_EQ(frames[0].width, 1280);
  EXPECT_EQ(frames[0].height, 720);
  EXPECT_EQ(frames[0].timestampMs, 99);
}

TEST(ZoomEngineRuntimeState, ClearsRosterAndSubscriptionsOnLeave) {
  corevideo::modules::ZoomEngineRuntimeState state;

  state.apply(eventFrom(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Sophia","has_video":true,"is_talking":true,"is_muted":false,"is_sharing_screen":false}]})"));
  state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"source-1","participant_id":42,"w":1280,"h":720})"));
  state.apply(eventFrom(R"({"cmd":"left"})"));

  const auto snapshot = state.snapshot();
  EXPECT_EQ(snapshot.meetingState, "idle");
  EXPECT_TRUE(snapshot.participants.empty());
  EXPECT_TRUE(snapshot.subscriptions.empty());
  EXPECT_EQ(snapshot.events.size(), 1u);
  EXPECT_EQ(snapshot.events[0], "Zoom meeting left.");
}

// #475. The engine now answers the SDK's join-time prompts instead of letting
// them hang, and reports WHY as a machine reason. The operator must not read
// that reason: "join_failed: account-busy-elsewhere" is not something anyone
// can act on. Live 2026-09-11 this case cost a 52 s wait and then said only
// "Timed out waiting for Zoom meeting join result."
TEST(ZoomEngineRuntimeState, ASameAccountCollisionReadsAsOperatorLanguage) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"account-busy-elsewhere"})"), 0);

  const auto snapshot = state.snapshot();
  EXPECT_EQ(snapshot.meetingState, "error");
  ASSERT_FALSE(snapshot.warnings.empty());
  const auto& warning = snapshot.warnings.back();
  EXPECT_NE(warning.find("already in this meeting"), std::string::npos) << warning;
  // It must name the way out, and it must not leak the wire reason.
  EXPECT_NE(warning.find("end my other Zoom session"), std::string::npos) << warning;
  EXPECT_EQ(warning.find("account-busy-elsewhere"), std::string::npos) << warning;
}

// An unmapped reason must still reach the operator verbatim. Swallowing it
// would recreate the silence this change exists to remove.
TEST(ZoomEngineRuntimeState, AnUnmappedJoinFailureIsStillReported) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(
      R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"SDKERR_SOMETHING_NEW"})"), 0);
  const auto snapshot = state.snapshot();
  ASSERT_FALSE(snapshot.warnings.empty());
  EXPECT_NE(snapshot.warnings.back().find("SDKERR_SOMETHING_NEW"), std::string::npos);
}

// Mac 1.0.0, 2026-11-15: the SDK's own join verdict (MeetingFailCode, spelled
// MEETING_FAIL_* by both engines) reached the warnings as raw wire text. The
// operator must read what to do, and an unmapped code must still be loud.
TEST(ZoomEngineRuntimeState, MeetingFailCodesReadAsOperatorLanguage) {
  const auto warningFor = [](const std::string& line) {
    corevideo::modules::ZoomEngineRuntimeState state;
    state.apply(eventFrom(line), 0);
    const auto snapshot = state.snapshot();
    EXPECT_EQ(snapshot.meetingState, "error");
    return snapshot.warnings.empty() ? std::string{} : snapshot.warnings.back();
  };
  EXPECT_EQ(warningFor(R"({"cmd":"error","msg":"meeting_failed","code":504,"reason":"MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING"})"),
            "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again.");
  EXPECT_EQ(warningFor(R"({"cmd":"error","msg":"meeting_failed","code":82,"reason":"MEETING_FAIL_NEED_SIGN_IN_FOR_PRIVATE_MEETING"})"),
            "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again.");
  EXPECT_NE(warningFor(R"({"cmd":"error","msg":"meeting_failed","code":4,"reason":"MEETING_FAIL_PASSWORD_ERR"})").find("passcode"),
            std::string::npos);
  EXPECT_NE(warningFor(R"({"cmd":"error","msg":"meeting_failed","code":7,"reason":"MEETING_FAIL_MEETING_NOT_START"})").find("not started"),
            std::string::npos);
  EXPECT_NE(warningFor(R"({"cmd":"error","msg":"meeting_failed","code":12,"reason":"MEETING_FAIL_CONFLOCKED"})").find("locked"),
            std::string::npos);
  // Unknown: verbatim, so a new SDK failure stays loud.
  EXPECT_EQ(warningFor(R"({"cmd":"error","msg":"meeting_failed","code":1,"reason":"MEETING_FAIL_CONNECTION_ERR"})"),
            "meeting_failed: MEETING_FAIL_CONNECTION_ERR");
}

// The later truth replaces the timeout; non-failure chatter does not.
TEST(ZoomEngineRuntimeState, ALateJoinFailureReplacesTheTimeoutWarning) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply({corevideo::modules::ZoomEngineEventKind::Error, "error", "", "join",
               "Timed out waiting for Zoom meeting join result."}, 0);
  EXPECT_FALSE(state.applyLateJoinFailure(eventFrom(R"({"cmd":"joined"})")));
  ASSERT_EQ(state.snapshot().warnings.size(), 1u);
  EXPECT_TRUE(state.applyLateJoinFailure(eventFrom(
      R"({"cmd":"error","msg":"meeting_failed","code":504,"reason":"MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING"})")));
  const auto snapshot = state.snapshot();
  EXPECT_EQ(snapshot.meetingState, "error");
  ASSERT_EQ(snapshot.warnings.size(), 1u);
  EXPECT_EQ(snapshot.warnings[0],
            "Zoom requires you to sign in to join this meeting. Use Sign in with Zoom, then join again.");
}

// Task 4 (source bus slice 2), fix round 1: the Sources page prints a
// per-feed fps from this field, and until now it was a constant 30
// regardless of what the engine actually delivered. measuredDeliveredFps
// must be driven from framesIngested (per DECODED frame, via
// recordFrameIngestSuccess alone), never from framesReceived — that field
// mirrors the engine's IPC "frame" event, which in production fires only on
// the first frame, a dimension change, and every 30th frame thereafter
// (~1/s at 30fps), not per decoded frame; measuring off it would report a
// 60fps feed as ~1-2fps.
TEST(ZoomEngineRuntimeState, MeasuredDeliveredFpsIsFramesOverElapsedSinceFirstFrame) {
  {
    // 61 frames over 1000 ms == 60 fps (61 - 1 == 60 intervals).
    corevideo::modules::ZoomEngineRuntimeState state;
    for (int i = 0; i <= 60; ++i) {
      state.recordFrameIngestSuccess("source-1", 42, 1280, 720, i + 1, i * 1000.0 / 60.0);
    }
    const auto snapshot = state.snapshot();
    ASSERT_EQ(snapshot.subscriptions.size(), 1u);
    EXPECT_EQ(corevideo::modules::measuredDeliveredFps(snapshot.subscriptions[0]), 60);

    // A beacon-style "frame" IPC event bumps framesReceived only; it must
    // not move the measured fps, which reads framesIngested.
    state.apply(eventFrom(R"({"cmd":"frame","source_uuid":"source-1","participant_id":42,"w":1280,"h":720})"));
    const auto afterBeacon = state.snapshot();
    ASSERT_EQ(afterBeacon.subscriptions.size(), 1u);
    EXPECT_EQ(afterBeacon.subscriptions[0].framesReceived, 1u);
    EXPECT_EQ(corevideo::modules::measuredDeliveredFps(afterBeacon.subscriptions[0]), 60);
  }
  {
    // A single ingested frame has no interval to measure.
    corevideo::modules::ZoomEngineRuntimeState state;
    state.recordFrameIngestSuccess("source-1", 42, 1280, 720, 1, 0.0);
    const auto snapshot = state.snapshot();
    ASSERT_EQ(snapshot.subscriptions.size(), 1u);
    EXPECT_EQ(corevideo::modules::measuredDeliveredFps(snapshot.subscriptions[0]), 0);
  }
  {
    // Two ingested frames 100 ms apart == 10 fps (1 interval / 0.1s).
    corevideo::modules::ZoomEngineRuntimeState state;
    state.recordFrameIngestSuccess("source-1", 42, 1280, 720, 1, 0.0);
    state.recordFrameIngestSuccess("source-1", 42, 1280, 720, 2, 100.0);
    const auto snapshot = state.snapshot();
    ASSERT_EQ(snapshot.subscriptions.size(), 1u);
    EXPECT_EQ(corevideo::modules::measuredDeliveredFps(snapshot.subscriptions[0]), 10);
  }
  {
    // A repeated stale frameId is not a new ingested frame and must not
    // count: three calls, but the middle one repeats frameId 1, so only
    // frameId 1 and frameId 2 are distinct ingests (10 fps over 100 ms),
    // not three frames.
    corevideo::modules::ZoomEngineRuntimeState state;
    state.recordFrameIngestSuccess("source-1", 42, 1280, 720, 1, 0.0);
    state.recordFrameIngestSuccess("source-1", 42, 1280, 720, 1, 50.0);
    state.recordFrameIngestSuccess("source-1", 42, 1280, 720, 2, 100.0);
    const auto snapshot = state.snapshot();
    ASSERT_EQ(snapshot.subscriptions.size(), 1u);
    EXPECT_EQ(snapshot.subscriptions[0].framesIngested, 2u);
    EXPECT_EQ(snapshot.subscriptions[0].staleFrameCount, 1u);
    EXPECT_EQ(corevideo::modules::measuredDeliveredFps(snapshot.subscriptions[0]), 10);
  }
}

TEST(ZoomEngineRuntimeState, HelperLossClearsConnectedAndRawMediaState) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"auth_ok"})"));
  state.apply(eventFrom(R"({"cmd":"joined"})"));
  state.apply(eventFrom(R"({"cmd":"raw_media_status","active":true})"));
  EXPECT_TRUE(state.snapshot().rawMediaActive);
  EXPECT_TRUE(state.sdkAuthenticated());
  state.apply(eventFrom(R"({"cmd":"error","stage":"engine_disconnected","message":"Zoom SDK helper exited unexpectedly. Rejoin the meeting."})"));
  const auto snapshot=state.snapshot();
  EXPECT_EQ(snapshot.meetingState,"error");
  EXPECT_FALSE(snapshot.rawMediaActive);
  EXPECT_FALSE(state.sdkAuthenticated());
  ASSERT_FALSE(snapshot.warnings.empty());
  EXPECT_NE(snapshot.warnings.back().find("Rejoin"),std::string::npos);
}
TEST(ZoomEngineRuntimeState, RecoverableMediaErrorKeepsMeetingConnected) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"joined"})"));
  state.apply(eventFrom(R"({"cmd":"error","stage":"raw_media_start_failed","message":"Privilege pending"})"));
  EXPECT_EQ(state.snapshot().meetingState,"in-meeting");
}

// ── Tier 0.13: the macOS engine answers the same-account prompt ─────────────
// main-macos.mm had no onEndOtherMeetingToJoinMeetingNotification at all, so a
// Mac join into a meeting the operator's own Zoom app was already in could not
// be recovered (and "Join and end my other Zoom session" had nothing to ask).
// The decision lives in the SDK-free end-other-meeting.h so it is testable here.
#include "end-other-meeting.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace {
std::string readMacEngineSource() {
  std::ifstream in(std::filesystem::path(COREVIDEO_REPO_ROOT) / "native" / "zoom-engine" / "engine" /
                   "main-macos.mm");
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}
}  // namespace

TEST(MacEngineEndOtherMeeting, TheTakeoverIsReadFromTheJoinLineTheCoreBuilds) {
  corevideo::modules::ZoomEngineJoinCommand command;
  command.meetingId = "97682593786";
  EXPECT_FALSE(engine_join::joinRequestsEndOtherMeeting(
      corevideo::modules::buildZoomEngineJoinCommand(command)));
  command.endOtherMeeting = true;
  EXPECT_TRUE(engine_join::joinRequestsEndOtherMeeting(
      corevideo::modules::buildZoomEngineJoinCommand(command)));
}

TEST(MacEngineEndOtherMeeting, TheDefaultAnswerCancelsAndReadsAsOperatorLanguage) {
  // Never end the operator's own meeting unless this join asked to.
  EXPECT_EQ(engine_join::answerEndOtherMeeting(false), engine_join::EndOtherMeetingAnswer::Cancel);
  EXPECT_EQ(engine_join::answerEndOtherMeeting(true), engine_join::EndOtherMeetingAnswer::EndOther);

  corevideo::modules::ZoomEngineRuntimeState cancelled;
  cancelled.apply(eventFrom(engine_join::endOtherMeetingEventLine(
      engine_join::EndOtherMeetingAnswer::Cancel)), 0);
  const auto refused = cancelled.snapshot();
  EXPECT_EQ(refused.meetingState, "error");
  ASSERT_FALSE(refused.warnings.empty());
  EXPECT_NE(refused.warnings.back().find("already in this meeting"), std::string::npos)
      << refused.warnings.back();
  EXPECT_NE(refused.warnings.back().find("Join and end my other Zoom session"), std::string::npos);

  // The takeover is a breadcrumb, never a failure.
  corevideo::modules::ZoomEngineRuntimeState ended;
  ended.apply(eventFrom(engine_join::endOtherMeetingEventLine(
      engine_join::EndOtherMeetingAnswer::EndOther)), 0);
  EXPECT_NE(ended.snapshot().meetingState, "error");
}

TEST(MacEngineEndOtherMeeting, TheMacEngineAnswersThePromptFromTheJoinLine) {
  const auto source = readMacEngineSource();
  ASSERT_FALSE(source.empty()) << "main-macos.mm not found next to the tests";
  // The delegate method the macOS SDK calls (ZoomSDKMeetingService.h).
  EXPECT_NE(source.find("- (void)onEndOtherMeetingToJoinMeetingNotification:"), std::string::npos);
  EXPECT_NE(source.find("engine_join::answerEndOtherMeeting("), std::string::npos);
  EXPECT_NE(source.find("engine_join::joinRequestsEndOtherMeeting(line)"), std::string::npos);
  // The SDK's own alert must not pre-empt (or auto-answer) the operator's choice.
  EXPECT_NE(source.find("hideEndOtherMeetingAlert = YES"), std::string::npos);
  EXPECT_NE(source.find("enableAutoEndOtherMeeting = NO"), std::string::npos);
}

// #1426 Task 8 fix round 2: a synthetic join (sdkJwt "synthetic", no Zoom sign-in) proceeds only when the engine
// identifies itself as the synthetic engine in its auth_ok. The real engine never sends the field, so a real engine
// renamed to the fake's file name is refused before any join is sent.
TEST(ZoomEngineRuntimeState, SyntheticJoinRefusesAnEngineThatDoesNotIdentifyAsSynthetic) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.requireSyntheticEngine(true);
  state.apply(eventFrom(R"({"cmd":"auth_ok"})"), 0);
  EXPECT_FALSE(state.sdkAuthenticated()) << "the real engine's auth_ok passed the synthetic gate";
  EXPECT_EQ(state.snapshot().meetingState, "error");
}

TEST(ZoomEngineRuntimeState, SyntheticJoinAcceptsTheSyntheticEngine) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.requireSyntheticEngine(true);
  state.apply(eventFrom(R"({"cmd":"auth_ok","synthetic":true})"), 0);
  EXPECT_TRUE(state.sdkAuthenticated());
}

TEST(ZoomEngineRuntimeState, AnOrdinaryJoinIgnoresTheSyntheticField) {
  corevideo::modules::ZoomEngineRuntimeState state;
  state.apply(eventFrom(R"({"cmd":"auth_ok"})"), 0);
  EXPECT_TRUE(state.sdkAuthenticated());
}
