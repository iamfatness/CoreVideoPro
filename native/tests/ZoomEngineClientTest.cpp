#include "modules/ZoomEngineClient.h"
#include "rpc/Json.h"

#include "engine-ipc.h"
#include "iso-video-ring.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace {

struct IsoRingFixture {
  std::vector<uint64_t> storage = std::vector<uint64_t>((zoom_iso::bytes + 7) / 8);
  void* view() { return storage.data(); }
  void write(uint32_t id, uint32_t epoch = 7) {
    uint8_t y[4] = {uint8_t(id), uint8_t(id), uint8_t(id), uint8_t(id)};
    uint8_t u = 128, v = 128;
    EXPECT_TRUE(zoom_iso::write(view(), storage.size() * 8, epoch, id, 2, 2, y, &u, &v, id * 1000));
  }
};

TEST(ZoomIsoVideoRing, CatchupPreservesEverySourceIdentityPixelsAndCaptureTime) {
  IsoRingFixture ring;
  ring.write(100); ring.write(102); ring.write(104);
  uint32_t next = 0;
  std::vector<corevideo::modules::ZoomIsoVideoArrival> out;
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes, 7, next, "camera", 42, false, out), 0u);
  ASSERT_EQ(out.size(), 3u); EXPECT_EQ(next, 3u);
  for (size_t i = 0; i < out.size(); ++i) {
    EXPECT_EQ(out[i].frame.frameId, 100u + i * 2); EXPECT_EQ(out[i].captured100ns, (100u + i * 2) * 1000);
    EXPECT_EQ(out[i].frame.i420[0], 100u + i * 2); EXPECT_EQ(out[i].frame.i420Width, 2u);
  }
  out.clear();
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes, 7, next, "camera", 42, false, out), 0u);
  EXPECT_TRUE(out.empty());
}

TEST(ZoomIsoVideoRing, OverflowAndUnfinishedSlotsAreLossNotSuccessfulFrames) {
  IsoRingFixture ring;
  for (uint32_t i = 2; i <= 12; i += 2) ring.write(i);
  uint32_t next = 0;
  std::vector<corevideo::modules::ZoomIsoVideoArrival> out;
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes, 7, next, "camera", 42, false, out), 2u);
  ASSERT_EQ(out.size(), 4u); EXPECT_EQ(out.front().frame.frameId, 6u); EXPECT_EQ(out.back().frame.frameId, 12u);
  ring.write(14);
  zoom_iso::store(zoom_iso::slot(ring.view(), 6)->publication, 13);
  out.clear();
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes, 7, next, "camera", 42, false, out), 1u);
  EXPECT_TRUE(out.empty()); EXPECT_EQ(next, 7u);
}

TEST(ZoomIsoVideoRing, ReArmRequiresTheRequestedEpochAndRejectsOldPixels) {
  IsoRingFixture ring; ring.write(20);
  uint32_t next = 0;
  std::vector<corevideo::modules::ZoomIsoVideoArrival> out;
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes, 8, next, "camera", 42, false, out), 0u);
  EXPECT_TRUE(out.empty()); EXPECT_EQ(next, 0u);
  ring.write(24, 8);
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes, 8, next, "camera", 42, false, out), 0u);
  ASSERT_EQ(out.size(), 1u); EXPECT_EQ(out[0].frame.frameId, 24u);
}

TEST(ZoomIsoVideoRing, LossReasonsDistinguishReaderLagPublicationAndInvalidPayload) {
  IsoRingFixture ring;
  for (uint32_t id = 2; id <= 12; id += 2) ring.write(id);
  zoom_iso::store(zoom_iso::slot(ring.view(), 2)->publication, 5); // write in progress
  zoom_iso::slot(ring.view(), 3)->captured100ns = 0; // stable but invalid
  uint32_t next = 0;
  std::vector<corevideo::modules::ZoomIsoVideoArrival> out;
  corevideo::modules::ZoomIsoRingReadEvidence evidence;
  EXPECT_EQ(corevideo::modules::readZoomEngineIsoVideoRing(ring.view(), zoom_iso::bytes,
      7, next, "camera", 42, false, out, &evidence), 4u);
  EXPECT_EQ(evidence.overwritten, 2u);
  EXPECT_EQ(evidence.publicationChanged, 1u);
  EXPECT_EQ(evidence.invalidPayload, 1u);
  EXPECT_EQ(evidence.maximumBacklog, 6u);
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0].frame.frameId, 10u);
  EXPECT_EQ(out[1].frame.frameId, 12u);
  EXPECT_EQ(next, 6u);
}

corevideo::rpc::Json parseCommand(const std::string& line) {
  auto parsed = corevideo::rpc::Json::parse(line);
  EXPECT_TRUE(parsed.has_value());
  return parsed.value_or(nullptr);
}

std::vector<std::uint8_t> makeI420SharedMemory(std::uint32_t width, std::uint32_t height, std::uint8_t y, std::uint8_t u, std::uint8_t v) {
  const auto size = corevideo::modules::zoomEngineI420FrameByteSize(width, height);
  std::vector<std::uint8_t> memory(size);
  ShmFrameHeader header{};
  header.sequence = 2;
  header.width = width;
  header.height = height;
  header.y_len = width * height;
  std::memcpy(memory.data(), &header, sizeof(header));
  auto* yPlane = memory.data() + sizeof(ShmFrameHeader);
  auto* uPlane = yPlane + header.y_len;
  auto* vPlane = uPlane + header.y_len / 4;
  std::fill(yPlane, yPlane + header.y_len, y);
  std::fill(uPlane, uPlane + header.y_len / 4, u);
  std::fill(vPlane, vPlane + header.y_len / 4, v);
  return memory;
}

}  // namespace

TEST(ZoomEngineClient, BuildsInitJoinAndLifecycleCommands) {
  const auto jwtInit = parseCommand(corevideo::modules::buildZoomEngineInitCommand({
      "sdk-jwt",
      "public-key",
  }));
  EXPECT_EQ(jwtInit.getString("cmd"), "init");
  EXPECT_EQ(jwtInit.getString("jwt"), "sdk-jwt");
  EXPECT_TRUE(jwtInit.getString("public_app_key").empty());

  const auto publicInit = parseCommand(corevideo::modules::buildZoomEngineInitCommand({
      "",
      "public-key",
  }));
  EXPECT_EQ(publicInit.getString("cmd"), "init");
  EXPECT_TRUE(publicInit.getString("jwt").empty());
  EXPECT_EQ(publicInit.getString("public_app_key"), "public-key");

  const auto join = parseCommand(corevideo::modules::buildZoomEngineJoinCommand({
      "123456789",
      "passcode",
      "CoreVideo Producer",
      "on-behalf",
      "zak",
      "app-privilege",
  }));
  EXPECT_EQ(join.getString("cmd"), "join");
  EXPECT_EQ(join.getString("meeting_id"), "123456789");
  EXPECT_EQ(join.getString("display_name"), "CoreVideo Producer");
  EXPECT_EQ(join.getString("passcode"), "passcode");
  EXPECT_EQ(join.getString("on_behalf_token"), "on-behalf");
  EXPECT_EQ(join.getString("user_zak"), "zak");
  EXPECT_EQ(join.getString("app_privilege_token"), "app-privilege");

  EXPECT_EQ(parseCommand(corevideo::modules::buildZoomEngineLeaveCommand()).getString("cmd"), "leave");
  EXPECT_EQ(parseCommand(corevideo::modules::buildZoomEngineStartMediaCommand()).getString("cmd"), "start_media");
  EXPECT_EQ(parseCommand(corevideo::modules::buildZoomEngineStopMediaCommand()).getString("cmd"), "stop_media");
  EXPECT_EQ(parseCommand(corevideo::modules::buildZoomEngineQuitCommand()).getString("cmd"), "quit");
}

TEST(ZoomEngineClient, BuildsVideoAudioAndUnsubscribeCommands) {
  const corevideo::modules::ZoomEngineSubscribeCommand request{
      "source-123",
      42,
      2,
      "screenshare",
      true,
      false,
  };

  const auto subscribe = parseCommand(corevideo::modules::buildZoomEngineSubscribeCommand(request));
  EXPECT_EQ(subscribe.getString("cmd"), "subscribe");
  EXPECT_EQ(subscribe.getString("source_uuid"), "source-123");
  EXPECT_EQ(subscribe.get("participant_id")->asNumber(), 42);
  EXPECT_EQ(subscribe.get("resolution")->asNumber(), 2);
  EXPECT_EQ(subscribe.getString("mode"), "screenshare");
  EXPECT_TRUE(subscribe.get("isolate_audio")->asBool());

  const auto audio = parseCommand(corevideo::modules::buildZoomEngineSubscribeAudioCommand(request));
  EXPECT_EQ(audio.getString("cmd"), "subscribe_audio");
  EXPECT_EQ(audio.getString("source_uuid"), "source-123");
  EXPECT_EQ(audio.get("participant_id")->asNumber(), 42);
  EXPECT_TRUE(audio.get("isolate_audio")->asBool());

  const auto unsubscribe = parseCommand(corevideo::modules::buildZoomEngineUnsubscribeCommand("source-123"));
  EXPECT_EQ(unsubscribe.getString("cmd"), "unsubscribe");
  EXPECT_EQ(unsubscribe.getString("source_uuid"), "source-123");
}

TEST(ZoomEngineClient, ParsesFrameAudioParticipantAndSpeakerEvents) {
  const auto frame = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"frame","source_uuid":"source-123","participant_id":42,"w":1280,"h":720})");
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->kind, corevideo::modules::ZoomEngineEventKind::Frame);
  EXPECT_TRUE(frame->ok);
  EXPECT_EQ(frame->sourceUuid, "source-123");
  EXPECT_EQ(frame->participantId, 42u);
  EXPECT_EQ(frame->width, 1280u);
  EXPECT_EQ(frame->height, 720u);

  const auto audio = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"audio","source_uuid":"source-123","participant_id":42,"byte_len":960})");
  ASSERT_TRUE(audio.has_value());
  EXPECT_EQ(audio->kind, corevideo::modules::ZoomEngineEventKind::Audio);
  EXPECT_EQ(audio->byteLength, 960u);

  // #465: mix is keyed at synthetic id 0. Parsing must keep participant_id 0
  // (uintField returns 0 for both missing and zero; ingest distinguishes mix
  // by sourceUuid, so the parsed id has to survive).
  const auto mix = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"audio","source_uuid":"meeting-audio-0-program","participant_id":0,"byte_len":960})");
  ASSERT_TRUE(mix.has_value());
  EXPECT_EQ(mix->kind, corevideo::modules::ZoomEngineEventKind::Audio);
  EXPECT_EQ(mix->sourceUuid, "meeting-audio-0-program");
  EXPECT_EQ(mix->participantId, 0u);
  EXPECT_EQ(mix->byteLength, 960u);

  const auto participants = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"participants","active_speaker_id":42,"participants":[{"id":42,"name":"Sophia \"Host\"","persistent_id":"host-pid","has_video":true,"is_talking":true,"is_muted":false,"is_sharing_screen":true,"is_host":true,"is_me":true,"network_quality":"low"},{"id":77,"name":"David Chen","has_video":false,"is_talking":false,"is_muted":true,"is_sharing_screen":false}]})");
  ASSERT_TRUE(participants.has_value());
  EXPECT_EQ(participants->kind, corevideo::modules::ZoomEngineEventKind::Participants);
  EXPECT_EQ(participants->activeSpeakerId, 42u);
  EXPECT_EQ(participants->participantCount, 2u);
  ASSERT_TRUE(participants->participants.size() == 2u);
  EXPECT_EQ(participants->participants[0].id, 42u);
  EXPECT_EQ(participants->participants[0].displayName, "Sophia \"Host\"");
  EXPECT_EQ(participants->participants[0].persistentId, "host-pid");
  EXPECT_TRUE(participants->participants[0].hasVideo);
  EXPECT_TRUE(participants->participants[0].isTalking);
  EXPECT_FALSE(participants->participants[0].isMuted);
  EXPECT_TRUE(participants->participants[0].isSharingScreen);
  EXPECT_TRUE(participants->participants[0].isHost);
  EXPECT_TRUE(participants->participants[0].isMe);
  EXPECT_EQ(participants->participants[1].id, 77u);
  EXPECT_EQ(participants->participants[1].displayName, "David Chen");
  EXPECT_FALSE(participants->participants[1].hasVideo);
  EXPECT_FALSE(participants->participants[1].isTalking);
  EXPECT_TRUE(participants->participants[1].isMuted);
  EXPECT_FALSE(participants->participants[1].isSharingScreen);
  EXPECT_FALSE(participants->participants[1].isHost);
  // #765: network quality is carried only when the SDK reported it.
  EXPECT_EQ(participants->participants[0].networkQuality, "low");
  EXPECT_TRUE(participants->participants[1].networkQuality.empty());

  const auto speaker = corevideo::modules::parseZoomEngineEvent(R"({"cmd":"active_speaker","participant_id":77})");
  ASSERT_TRUE(speaker.has_value());
  EXPECT_EQ(speaker->kind, corevideo::modules::ZoomEngineEventKind::ActiveSpeaker);
  EXPECT_EQ(speaker->participantId, 77u);
}

TEST(ZoomEngineClient, ParsesRawMediaStatusEvents) {
  // Capture-off truth channel: the engine emits raw_media_status whenever raw
  // recording actually starts/stops; the runtime mirrors it into the snapshot's
  // `rawMediaActive` so the shell shows engine-reported state.
  const auto stopped = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"raw_media_status","active":false,"reason":"capture-off"})");
  ASSERT_TRUE(stopped.has_value());
  EXPECT_EQ(stopped->kind, corevideo::modules::ZoomEngineEventKind::RawMediaStatus);
  EXPECT_TRUE(stopped->ok);
  EXPECT_FALSE(stopped->rawMediaActive);
  EXPECT_EQ(stopped->message, "capture-off");

  const auto started = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"raw_media_status","active":true,"reason":"manual_start"})");
  ASSERT_TRUE(started.has_value());
  EXPECT_EQ(started->kind, corevideo::modules::ZoomEngineEventKind::RawMediaStatus);
  EXPECT_TRUE(started->rawMediaActive);
}

TEST(ZoomEngineClient, ParsesImmediateJoinFailureAsErrorEvent) {
  const auto event = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"error","stage":"join","msg":"join_failed","code":3,"reason":"SDKERR_UNAUTHENTICATION"})");

  ASSERT_TRUE(event.has_value());
  EXPECT_EQ(event->kind, corevideo::modules::ZoomEngineEventKind::Error);
  EXPECT_FALSE(event->ok);
  EXPECT_EQ(event->stage, "join");
  EXPECT_EQ(event->message, "join_failed: SDKERR_UNAUTHENTICATION");
}

TEST(ZoomEngineClient, ParsesFailureAndDebugEvents) {
  const auto authFail = corevideo::modules::parseZoomEngineEvent(R"({"cmd":"auth_fail","stage":"sdk_auth","code":7})");
  ASSERT_TRUE(authFail.has_value());
  EXPECT_EQ(authFail->kind, corevideo::modules::ZoomEngineEventKind::AuthFail);
  EXPECT_FALSE(authFail->ok);
  EXPECT_EQ(authFail->stage, "sdk_auth");

  const auto debug = corevideo::modules::parseZoomEngineEvent(R"({"cmd":"debug","stage":"video_subscribe","source_uuid":"a"})");
  ASSERT_TRUE(debug.has_value());
  EXPECT_EQ(debug->kind, corevideo::modules::ZoomEngineEventKind::Debug);
  EXPECT_TRUE(debug->ok);
  EXPECT_EQ(debug->stage, "video_subscribe");

  EXPECT_FALSE(corevideo::modules::parseZoomEngineEvent("not-json").has_value());
}

TEST(ZoomEngineClient, SubscriptionEvidenceKeepsUnknownDistinctFromSdkSuccess) {
  const auto success = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"debug","stage":"set_resolution","participant_id":42,"code":0,"resolution":2})");
  ASSERT_TRUE(success);
  EXPECT_EQ(success->sdkCode, 0);
  EXPECT_EQ(success->resolution, 2);
  const auto missing = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"debug","stage":"set_resolution","code":"0","resolution":99,"requested":1.5})");
  ASSERT_TRUE(missing);
  EXPECT_FALSE(missing->sdkCode.has_value());
  EXPECT_FALSE(missing->resolution.has_value());
  EXPECT_FALSE(missing->requestedResolution.has_value());
  const auto fallback = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"debug","stage":"video_resolution_downgraded","requested":2,"actual":1})");
  ASSERT_TRUE(fallback);
  EXPECT_EQ(fallback->requestedResolution, 2);
  EXPECT_EQ(fallback->actualResolution, 1);
  EXPECT_FALSE(fallback->sdkCode.has_value());
}

TEST(ZoomEngineClient, MirrorsSharedMemoryNamesAndSizes) {
  EXPECT_EQ(corevideo::modules::zoomEngineVideoSharedMemoryName("source-123"), "ZoomObsPlugin_source-123");
  EXPECT_EQ(corevideo::modules::zoomEngineAudioSharedMemoryName("source-123"), "ZoomObsPlugin_source-123_audio");
  EXPECT_EQ(corevideo::modules::zoomEngineI420FrameByteSize(1280, 720), static_cast<std::size_t>(16 + 1280 * 720 + 1280 * 720 / 2));
  EXPECT_EQ(corevideo::modules::zoomEnginePcmAudioByteSize(960), static_cast<std::size_t>(16 + 960));
}

TEST(ZoomEngineClient, InstanceTokenScopesSharedMemoryNames) {
  // A non-empty token isolates this app instance's SHM regions; an empty token
  // reproduces the legacy fixed names (so un-tokenised callers are unchanged).
  EXPECT_EQ(corevideo::modules::zoomEngineVideoSharedMemoryName("source-123", "4242-0"),
            "ZoomObsPlugin_4242-0_source-123");
  EXPECT_EQ(corevideo::modules::zoomEngineAudioSharedMemoryName("source-123", "4242-0"),
            "ZoomObsPlugin_4242-0_source-123_audio");
  EXPECT_EQ(corevideo::modules::zoomEngineVideoSharedMemoryName("source-123", ""),
            "ZoomObsPlugin_source-123");
}

TEST(EngineIpc, InstanceTokenScopesPipeSocketAndShmNames) {
  // Empty token => legacy base names.
  EXPECT_EQ(ipc_shm_prefix(""), "ZoomObsPlugin_");
  // Non-empty token => "<base>_<token>_" so no two instances (and not the OBS
  // zoom plugin on the bare base name) can rendezvous on the same object.
  EXPECT_EQ(ipc_shm_prefix("4242-0"), "ZoomObsPlugin_4242-0_");
#if defined(WIN32)
  EXPECT_EQ(ipc_pipe_p2e(""), "\\\\.\\pipe\\ZoomObsPlugin_P2E");
  EXPECT_EQ(ipc_pipe_e2p(""), "\\\\.\\pipe\\ZoomObsPlugin_E2P");
  EXPECT_EQ(ipc_pipe_p2e("4242-0"), "\\\\.\\pipe\\ZoomObsPlugin_4242-0_P2E");
  EXPECT_EQ(ipc_pipe_e2p("4242-0"), "\\\\.\\pipe\\ZoomObsPlugin_4242-0_E2P");
  EXPECT_NE(ipc_pipe_p2e("4242-0"), ipc_pipe_p2e(""));
#else
  EXPECT_EQ(ipc_sock_p2e(""), "/tmp/ZoomObsPlugin_P2E.sock");
  EXPECT_EQ(ipc_sock_p2e("4242-0"), "/tmp/ZoomObsPlugin_4242-0_P2E.sock");
#endif
}

TEST(EngineIpc, ParsesIpcTokenFromArgv) {
  const char* spaced[] = {"engine.exe", "--ipc-token", "1234-5"};
  EXPECT_EQ(ipc_token_from_args(3, const_cast<char**>(spaced)), "1234-5");
  const char* equals[] = {"engine.exe", "--ipc-token=9876-2"};
  EXPECT_EQ(ipc_token_from_args(2, const_cast<char**>(equals)), "9876-2");
  const char* none[] = {"engine.exe"};
  EXPECT_EQ(ipc_token_from_args(1, const_cast<char**>(none)), "");
  // A trailing flag with no value must not read out of bounds.
  const char* dangling[] = {"engine.exe", "--ipc-token"};
  EXPECT_EQ(ipc_token_from_args(2, const_cast<char**>(dangling)), "");
}

TEST(ZoomEngineClient, ReadsI420SharedMemoryIntoRgbaThumbnail) {
  auto memory = makeI420SharedMemory(4, 2, 255, 128, 128);
  const auto frame = corevideo::modules::readZoomEngineI420FrameSnapshot(
      memory.data(),
      memory.size(),
      "source-123",
      42,
      2,
      2);

  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->sourceUuid, "source-123");
  EXPECT_EQ(frame->participantId, "42");
  EXPECT_EQ(frame->width, 2u);
  EXPECT_EQ(frame->height, 1u);
  EXPECT_EQ(frame->frameId, 2u);
  ASSERT_TRUE(frame->rgba.size() == 8u);
  EXPECT_TRUE(frame->rgba[0] >= 250);
  EXPECT_TRUE(frame->rgba[1] >= 250);
  EXPECT_TRUE(frame->rgba[2] >= 250);
  EXPECT_EQ(frame->rgba[3], 255);
}

// Thumbnail pacing (2026-07-19 system-audio clicking): throttled reads skip the
// RGBA convert but MUST still deliver the full-res I420 planes — the compositor
// path is per-frame, only the shell thumbnail event is paced.
TEST(ZoomEngineClient, SkipsTheRgbaThumbnailWhenNotRequestedButKeepsI420) {
  auto memory = makeI420SharedMemory(4, 2, 255, 128, 128);
  const auto frame = corevideo::modules::readZoomEngineI420FrameSnapshot(
      memory.data(),
      memory.size(),
      "source-123",
      42,
      2,
      2,
      /*buildThumbnail=*/false);

  ASSERT_TRUE(frame.has_value());
  EXPECT_TRUE(frame->rgba.empty());
  EXPECT_EQ(frame->i420Width, 4u);
  EXPECT_EQ(frame->i420Height, 2u);
  EXPECT_EQ(frame->i420.size(), 4u * 2u + (4u * 2u / 4u) * 2u);
  EXPECT_EQ(frame->frameId, 2u);
}

TEST(ZoomEngineClient, RejectsIncompleteOrInProgressSharedMemoryFrames) {
  auto memory = makeI420SharedMemory(4, 2, 16, 128, 128);
  EXPECT_FALSE(corevideo::modules::readZoomEngineI420FrameSnapshot(memory.data(), sizeof(ShmFrameHeader) + 1, "source", 1, 4, 2).has_value());

  auto* header = reinterpret_cast<ShmFrameHeader*>(memory.data());
  header->sequence = 3;
  EXPECT_FALSE(corevideo::modules::readZoomEngineI420FrameSnapshot(memory.data(), memory.size(), "source", 1, 4, 2).has_value());

  header->sequence = 4;
  header->y_len = 1;
  EXPECT_FALSE(corevideo::modules::readZoomEngineI420FrameSnapshot(memory.data(), memory.size(), "source", 1, 4, 2).has_value());
}

namespace {

std::vector<std::uint8_t> makePcmAudioSharedMemory(std::uint32_t sampleRate,
                                                   std::uint16_t channels,
                                                   const std::vector<std::int16_t>& samples,
                                                   std::uint32_t sequence = 2) {
  const auto byteLength = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
  std::vector<std::uint8_t> memory(corevideo::modules::zoomEnginePcmAudioByteSize(byteLength));
  ShmAudioHeader header{};
  header.sequence = sequence;
  header.sample_rate = sampleRate;
  header.channels = channels;
  header.byte_len = byteLength;
  std::memcpy(memory.data(), &header, sizeof(header));
  std::memcpy(memory.data() + sizeof(ShmAudioHeader), samples.data(), byteLength);
  return memory;
}

}  // namespace

TEST(ZoomEngineClient, ReadsPcmAudioSnapshotAndConvertsToFloat) {
  const auto memory = makePcmAudioSharedMemory(48000, 1, {0, 16384, -16384, 32767});
  const auto chunk = corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), memory.size());
  ASSERT_TRUE(chunk.has_value());
  EXPECT_EQ(chunk->sampleRate, 48000);
  EXPECT_EQ(chunk->channels, 1);
  EXPECT_EQ(chunk->sequence, 2u);
  ASSERT_TRUE(chunk->pcm.size() == 4u);
  EXPECT_EQ(chunk->pcm[0], 0.0f);
  EXPECT_EQ(chunk->pcm[1], 0.5f);
  EXPECT_EQ(chunk->pcm[2], -0.5f);
  EXPECT_TRUE(chunk->pcm[3] > 0.99f && chunk->pcm[3] <= 1.0f);
}

TEST(ZoomEngineClient, RejectsTornOrMalformedPcmAudioSnapshots) {
  auto memory = makePcmAudioSharedMemory(48000, 2, {1, 2, 3, 4});

  // Region shorter than header + payload.
  EXPECT_FALSE(corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), sizeof(ShmAudioHeader) + 1).has_value());

  auto* header = reinterpret_cast<ShmAudioHeader*>(memory.data());
  // Odd sequence = engine mid-write; zero = never written.
  header->sequence = 3;
  EXPECT_FALSE(corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), memory.size()).has_value());
  header->sequence = 0;
  EXPECT_FALSE(corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), memory.size()).has_value());

  // byte_len not a whole number of interleaved int16 frames for the channels.
  header->sequence = 2;
  header->byte_len = 6;  // 1.5 stereo frames
  EXPECT_FALSE(corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), memory.size()).has_value());

  // Implausible format metadata.
  header->byte_len = 8;
  header->sample_rate = 1000;
  EXPECT_FALSE(corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), memory.size()).has_value());
  header->sample_rate = 48000;
  header->channels = 0;
  EXPECT_FALSE(corevideo::modules::readZoomEnginePcmAudioSnapshot(memory.data(), memory.size()).has_value());
}

TEST(ZoomEngineClient, AppendPcmChunkCoalescesDedupsAndCapsPendingAudio) {
  corevideo::modules::ZoomEnginePendingAudio pending;
  corevideo::modules::ZoomEnginePcmAudioChunk chunk;
  chunk.sequence = 2;
  chunk.sampleRate = 48000;
  chunk.channels = 1;
  chunk.pcm = {0.1f, 0.2f};

  EXPECT_TRUE(corevideo::modules::appendZoomEnginePcmChunk(pending, chunk, 48000));
  ASSERT_TRUE(pending.pcm.size() == 2u);

  // Same sequence again = the single-slot region was NOT rewritten between
  // events; the duplicate must not double those samples.
  EXPECT_FALSE(corevideo::modules::appendZoomEnginePcmChunk(pending, chunk, 48000));
  EXPECT_EQ(pending.pcm.size(), 2u);

  chunk.sequence = 4;
  chunk.pcm = {0.3f, 0.4f};
  EXPECT_TRUE(corevideo::modules::appendZoomEnginePcmChunk(pending, chunk, 48000));
  ASSERT_TRUE(pending.pcm.size() == 4u);
  EXPECT_EQ(pending.pcm[2], 0.3f);

  // Format change restarts the buffer at the new layout.
  chunk.sequence = 6;
  chunk.channels = 2;
  chunk.pcm = {0.5f, 0.6f};
  EXPECT_TRUE(corevideo::modules::appendZoomEnginePcmChunk(pending, chunk, 48000));
  EXPECT_EQ(pending.channels, 2);
  EXPECT_EQ(pending.pcm.size(), 2u);

  // Cap: only the newest maxSamplesPerChannel per channel survive; the oldest
  // interleaved frames are dropped and counted.
  chunk.sequence = 8;
  chunk.pcm = {1.0f, 1.1f, 1.2f, 1.3f};  // two more stereo frames
  EXPECT_TRUE(corevideo::modules::appendZoomEnginePcmChunk(pending, chunk, 2));
  EXPECT_EQ(pending.pcm.size(), 4u);  // capped at 2 frames x 2 channels
  EXPECT_EQ(pending.pcm[0], 1.0f);    // the 0.5/0.6 frame was dropped
  EXPECT_EQ(pending.droppedSamples, 1);
}

// #475. The operator's "join and end my other Zoom session" is an EXPLICIT
// per-join choice. It travels on the join command itself, never as engine
// state, so a takeover cannot leak into the next join and silently evict the
// operator's own Zoom client from a meeting they meant to stay in.
TEST(ZoomEngineClient, TheTakeoverChoiceRidesTheJoinCommandAndDefaultsOff) {
  corevideo::modules::ZoomEngineJoinCommand command;
  command.meetingId = "97682593786";

  const auto ordinary = parseCommand(corevideo::modules::buildZoomEngineJoinCommand(command));
  // Absent, not false: the engine reads the literal "end_other_meeting":true,
  // so an ordinary join can never be mistaken for a takeover.
  EXPECT_EQ(ordinary.get("end_other_meeting"), nullptr);

  command.endOtherMeeting = true;
  const auto takeover = parseCommand(corevideo::modules::buildZoomEngineJoinCommand(command));
  ASSERT_NE(takeover.get("end_other_meeting"), nullptr);
  EXPECT_TRUE(takeover.get("end_other_meeting")->asBool());
}

// HD-video enablement is the evidence that explains a 320x180-everywhere meeting,
// so it must reach the production log; ordinary debug telemetry must not.
TEST(ZoomEngineDebugLog, HdVideoEvidenceIsProductionLoggedButOrdinaryDebugIsNot) {
  using corevideo::modules::zoomEngineDebugLineIsProductionLogged;
  EXPECT_TRUE(zoomEngineDebugLineIsProductionLogged(
      R"({"cmd":"debug","stage":"enable_hd_video","code":0,"enabled":true})"));
  EXPECT_TRUE(zoomEngineDebugLineIsProductionLogged(
      R"({"cmd":"debug","stage":"create_setting_service_failed","code":-1})"));
  EXPECT_TRUE(zoomEngineDebugLineIsProductionLogged(
      R"({"cmd":"debug","stage":"video_range_classified"})"));
  // The Zoom feed's SDK verdicts are the owner's live evidence (#1538 phase 2).
  EXPECT_TRUE(zoomEngineDebugLineIsProductionLogged(
      R"({"cmd":"debug","stage":"feed_audio_setting","name":"EnableStereoAudio","code":0})"));
  EXPECT_TRUE(zoomEngineDebugLineIsProductionLogged(
      R"({"cmd":"debug","stage":"feed_video_initialize","suggest":"1280x720@30","caps":[]})"));
  EXPECT_FALSE(zoomEngineDebugLineIsProductionLogged(
      R"({"cmd":"debug","stage":"video_subscribe","code":0})"));
  EXPECT_FALSE(zoomEngineDebugLineIsProductionLogged(R"({"cmd":"debug","stage":"before_init_sdk"})"));
  auto event = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"debug","stage":"enable_hd_video","code":0,"enabled":true})");
  ASSERT_TRUE(event.has_value());
  EXPECT_EQ(event->kind, corevideo::modules::ZoomEngineEventKind::Debug);
}
