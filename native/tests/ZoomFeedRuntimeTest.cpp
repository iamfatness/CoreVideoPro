// The Zoom feed's engine slot (#1538 phase 2, docs/reference/zoom-feed.md):
// the feed role of ZoomEngineRuntime, the ZoomFeedController, and the proof
// that a feed engine crash leaves the main meeting's runtime untouched.

#include "core/MediaCore.h"
#include "modules/Interfaces.h"
#include "rpc/JsonRpcServer.h"
#include "modules/ZoomEngineClient.h"
#include "modules/ZoomEngineProcess.h"
#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomFeedController.h"

#include "engine-ipc.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

using corevideo::modules::ZoomEngineEventKind;
using corevideo::modules::ZoomEngineRole;
using corevideo::modules::ZoomEngineRuntime;
using corevideo::modules::ZoomFeedController;
using corevideo::rpc::Json;

void setEnvVar(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value ? value : "");
#else
  if (value) setenv(name, value, 1);
  else unsetenv(name);
#endif
}

struct ScopedEnv {
  ScopedEnv(const char* name, const char* value) : name_(name) { setEnvVar(name, value); }
  ~ScopedEnv() { setEnvVar(name_, nullptr); }
  const char* name_;
};

// Records every line the runtime's sender thread writes; can report the
// process as dead (a crashed engine).
class FakeFeedProcessClient : public corevideo::modules::ZoomEngineProcessClient {
 public:
  bool sendLine(const std::string& line) override {
    std::lock_guard<std::mutex> lock(mx_);
    lines_.push_back(line);
    cv_.notify_all();
    return true;
  }
  [[nodiscard]] bool running() const override { return running_.load(); }
  void stop() override {
    running_.store(false);
    ++stops_;
  }
  [[nodiscard]] std::string lastError() const override { return "fake engine pipe error"; }
  void setRunning(bool value) { running_.store(value); }
  bool waitForLineContaining(const std::string& needle, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mx_);
    return cv_.wait_for(lock, timeout, [&] {
      for (const auto& line : lines_)
        if (line.find(needle) != std::string::npos) return true;
      return false;
    });
  }
  [[nodiscard]] std::vector<std::string> lines() const {
    std::lock_guard<std::mutex> lock(mx_);
    return lines_;
  }
  [[nodiscard]] int stops() const { return stops_.load(); }

 private:
  mutable std::mutex mx_;
  std::condition_variable cv_;
  std::vector<std::string> lines_;
  std::atomic<bool> running_{true};
  std::atomic<int> stops_{0};
};

std::string joinLineFor(ZoomEngineRole role, const Json& payload) {
  ZoomEngineRuntime runtime(nullptr, role);
  auto fake = std::make_shared<FakeFeedProcessClient>();
  runtime.installEngineProcessForTest(fake);
  Json result;
  std::thread joiner([&] { result = runtime.join(payload); });
  const bool sent = fake->waitForLineContaining("\"cmd\":\"join\"", std::chrono::seconds(3));
  runtime.applyEngineEventForTest({ZoomEngineEventKind::Joined});
  joiner.join();
  EXPECT_TRUE(sent);
  for (const auto& line : fake->lines())
    if (line.find("\"cmd\":\"join\"") != std::string::npos) return line;
  return {};
}

}  // namespace

TEST(ZoomFeedRuntime, FeedJoinLineCarriesFeedAndNoTakeover) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  const auto line = joinLineFor(ZoomEngineRole::Feed, Json::Object{
      {"meetingNumber", "123456789"}, {"displayName", "CVP Feed"}, {"endOtherMeeting", true}});
  EXPECT_NE(line.find("\"feed\":true"), std::string::npos) << line;
  EXPECT_NE(line.find("\"display_name\":\"CVP Feed\""), std::string::npos) << line;
  EXPECT_EQ(line.find("end_other_meeting"), std::string::npos) << line;
}

TEST(ZoomFeedRuntime, FeedIgnoresOperatorZakFromEnvironment) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ScopedEnv zak("COREVIDEO_ZOOM_USER_ZAK", "operator-zak");
  ScopedEnv behalf("COREVIDEO_ZOOM_ON_BEHALF_TOKEN", "operator-obf");
  const auto line = joinLineFor(ZoomEngineRole::Feed, Json::Object{{"meetingNumber", "123456789"}});
  EXPECT_EQ(line.find("user_zak"), std::string::npos) << line;
  EXPECT_EQ(line.find("on_behalf_token"), std::string::npos) << line;
}

TEST(ZoomFeedRuntime, FeedUsesSecondAccountZakFromPayload) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  const auto line = joinLineFor(ZoomEngineRole::Feed,
      Json::Object{{"meetingNumber", "123456789"}, {"userZak", "feed-account-zak"}});
  EXPECT_NE(line.find("\"user_zak\":\"feed-account-zak\""), std::string::npos) << line;
}

TEST(ZoomFeedRuntime, MainJoinLineUnchanged) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ScopedEnv zak("COREVIDEO_ZOOM_USER_ZAK", "operator-zak");
  const auto line = joinLineFor(ZoomEngineRole::Main,
      Json::Object{{"meetingNumber", "123456789"}, {"endOtherMeeting", true}});
  EXPECT_EQ(line.find("\"feed\""), std::string::npos) << line;
  EXPECT_NE(line.find("\"end_other_meeting\":true"), std::string::npos) << line;
  EXPECT_NE(line.find("\"user_zak\":\"operator-zak\""), std::string::npos) << line;
}

TEST(ZoomFeedRuntime, FeedProcessArgumentsIncludeFeedFlag) {
  EXPECT_EQ(ZoomEngineRuntime::engineArgumentsForRole(ZoomEngineRole::Feed), std::vector<std::string>{"--feed"});
  EXPECT_TRUE(ZoomEngineRuntime::engineArgumentsForRole(ZoomEngineRole::Main).empty());
  corevideo::modules::ZoomEngineProcessOptions options;
  options.executablePath = "C:/x/corevideo-zoom-engine.exe";
  options.extraArguments = ZoomEngineRuntime::engineArgumentsForRole(ZoomEngineRole::Feed);
  EXPECT_EQ(corevideo::modules::zoomEngineCommandLine(options, "tok-1"),
            "\"C:/x/corevideo-zoom-engine.exe\" --ipc-token tok-1 --feed");
}

TEST(ZoomFeedRuntime, FeedAndMainUseDifferentInstanceTokens) {
  const auto main = corevideo::modules::makeZoomEngineInstanceToken();
  const auto feed = corevideo::modules::makeZoomEngineInstanceToken();
  EXPECT_NE(main, feed);
  EXPECT_NE(ipc_shm_prefix(main), ipc_shm_prefix(feed));
#if defined(_WIN32)
  EXPECT_NE(ipc_pipe_p2e(main), ipc_pipe_p2e(feed));
#endif
}

namespace {

// A controller whose runtime talks to a fake process, created on first join.
struct FeedHarness {
  std::shared_ptr<FakeFeedProcessClient> fake = std::make_shared<FakeFeedProcessClient>();
  std::unique_ptr<ZoomFeedController> controller;
  explicit FeedHarness(int refreshMs = 20) {
    auto process = fake;
    controller = std::make_unique<ZoomFeedController>([process] {
      auto runtime = std::make_unique<ZoomEngineRuntime>(nullptr, ZoomEngineRole::Feed);
      runtime->installEngineProcessForTest(process);
      return runtime;
    }, refreshMs);
  }
  void joinLive(const Json& payload) {
    const auto reply = controller->join(payload);
    ASSERT_TRUE(reply.get("ok") && reply.get("ok")->asBool()) << reply.stringify();
    ASSERT_TRUE(fake->waitForLineContaining("\"cmd\":\"join\"", std::chrono::seconds(3)));
    controller->runtimeForTest()->applyEngineEventForTest({ZoomEngineEventKind::Joined});
    ASSERT_TRUE(controller->waitIdleForTest(5000));
  }
};

std::string statusOf(const ZoomFeedController& controller) {
  return controller.publishedState().getString("status");
}

bool waitForStatus(const ZoomFeedController& controller, const std::string& status, int timeoutMs) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    if (statusOf(controller) == status) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return statusOf(controller) == status;
}

// The main runtime's state, minus the snapshot tick (it counts reads).
std::string mainFingerprint(ZoomEngineRuntime& runtime) {
  auto snapshot = runtime.snapshot().asObject();
  snapshot.erase("tick");
  return Json(snapshot).stringify();
}

}  // namespace

TEST(ZoomFeedRuntime, FeedEngineCrashLeavesMainRuntimeUntouched) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  // Meeting A: the operator's main runtime, joined with three guests.
  ZoomEngineRuntime main;
  auto mainProcess = std::make_shared<FakeFeedProcessClient>();
  main.installEngineProcessForTest(mainProcess);
  main.applyEngineEventForTest({ZoomEngineEventKind::Joined});
  const auto roster = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"participants","participants":[{"id":11,"name":"A"},{"id":12,"name":"B"},{"id":13,"name":"C"}]})");
  ASSERT_TRUE(roster);
  main.applyEngineEventForTest(*roster);
  ASSERT_EQ(main.snapshot().getString("meetingState"), "in_meeting");
  const auto before = mainFingerprint(main);
  const auto mainLinesBefore = mainProcess->lines();

  // Meeting B: the feed, live.
  FeedHarness feed;
  feed.joinLive(Json::Object{{"meetingUrl", "https://zoom.us/j/987654321?pwd=x"}, {"displayName", "CVP"}});
  ASSERT_EQ(statusOf(*feed.controller), "live");
  EXPECT_TRUE(feed.controller->live());

  // The feed engine dies.
  feed.fake->setRunning(false);
  feed.controller->runtimeForTest()->reportEngineLossForTest("Zoom SDK helper exited unexpectedly.");
  ASSERT_TRUE(waitForStatus(*feed.controller, "error", 2000)) << feed.controller->publishedState().stringify();
  EXPECT_FALSE(feed.controller->live());
  EXPECT_EQ(feed.controller->publishedState().getString("error"), "Feed engine stopped.");
  EXPECT_FALSE(feed.controller->publishedState().get("engineRunning")->asBool());

  // Meeting A is exactly as it was: state, process, and nothing written to it.
  EXPECT_EQ(mainFingerprint(main), before);
  EXPECT_TRUE(mainProcess->running());
  EXPECT_EQ(mainProcess->stops(), 0);
  EXPECT_EQ(mainProcess->lines(), mainLinesBefore);
  EXPECT_TRUE(main.engineProcessRunning());

  // Tearing the feed down entirely still leaves meeting A alone.
  feed.controller.reset();
  EXPECT_EQ(mainFingerprint(main), before);
  EXPECT_EQ(mainProcess->stops(), 0);
}

TEST(ZoomFeedRuntime, FeedStateEventIsParsedAndHeld) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  const auto event = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"feed_state","mic":"sending","video":"ready","send_width":1280,"send_height":720,"send_fps":30,)"
      R"("suggest_width":1280,"suggest_height":720,"suggest_fps":30,"audio_ticks":500,"audio_sends":498,)"
      R"("audio_underruns":2,"audio_underrun_ticks":3,"audio_gated":2,"audio_dropped":0,"audio_lost":0,)"
      R"("audio_send_errors":0,"audio_max_late_ms":1.5,"video_read":300,"video_sent":299,"video_skipped":1,)"
      R"("video_dropped":0,"video_send_errors":0,"av_offset_ms":12.5})");
  ASSERT_TRUE(event);
  EXPECT_EQ(event->kind, ZoomEngineEventKind::FeedState);
  FeedHarness feed;
  feed.joinLive(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "CVP"}});
  feed.controller->runtimeForTest()->applyEngineEventForTest(*event);
  ASSERT_TRUE(feed.controller->runtimeForTest()->feedEngineState().has_value());
  feed.controller->refresh();
  const auto state = feed.controller->publishedState();
  EXPECT_EQ(state.getString("mic"), "sending");
  EXPECT_EQ(state.getString("video"), "ready");
  EXPECT_EQ(state.getNumber("sendWidth", 0), 1280);
  EXPECT_EQ(state.getNumber("sendHeight", 0), 720);
  EXPECT_EQ(state.getNumber("sendFps", 0), 30);
  EXPECT_EQ(state.get("audio")->getNumber("underruns", -1), 2);
  EXPECT_EQ(state.get("videoFrames")->getNumber("sent", -1), 299);
  EXPECT_EQ(state.getNumber("avOffsetMs", 0), 12.5);
  // Leave forgets it: an off feed shows nothing sending.
  (void)feed.controller->leave();
  EXPECT_EQ(feed.controller->publishedState().getString("mic"), "off");
}

// Meeting B's mix comes back as the "zoom-feed" source; the feed subscribes it
// (raw media requested) as soon as it is in the meeting.
TEST(ZoomFeedRuntime, FeedMixAudioArrivesAsZoomFeedSource) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  FeedHarness feed;
  feed.joinLive(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "CVP"}});
  EXPECT_TRUE(feed.fake->waitForLineContaining("\"cmd\":\"start_media\"", std::chrono::seconds(3)));
  ASSERT_TRUE(feed.fake->waitForLineContaining("meeting-audio-0-program", std::chrono::seconds(3)));
  feed.controller->refresh();
  EXPECT_EQ(feed.controller->publishedState().getString("audioBack"), "waiting");

  const std::string uuid = "meeting-audio-0-program";
  ShmRegion region{};
  ASSERT_TRUE(shm_region_create(region, corevideo::modules::zoomEngineAudioSharedMemoryName(uuid),
                                corevideo::modules::zoomEngineAudioRingByteSize()));
  std::memset(region.ptr, 0, sizeof(ShmAudioRingHeader));
  auto* header = static_cast<ShmAudioRingHeader*>(region.ptr);
  header->magic = kAudioRingMagic;
  header->slot_count = kAudioRingSlots;
  header->slot_payload = kAudioRingSlotPayload;
  const std::vector<std::int16_t> samples(4, 8192);
  auto* slotBase = static_cast<char*>(region.ptr) + sizeof(ShmAudioRingHeader);
  auto* slot = reinterpret_cast<ShmAudioRingSlot*>(slotBase);
  slot->sample_rate = 48000;
  slot->channels = 1;
  slot->byte_len = 8;
  std::memcpy(slotBase + sizeof(ShmAudioRingSlot), samples.data(), 8);
  slot->seq = 2;
  header->write_counter = 1;

  corevideo::modules::ZoomEngineEvent beacon;
  beacon.kind = ZoomEngineEventKind::Audio;
  beacon.command = "audio";
  beacon.sourceUuid = uuid;
  beacon.byteLength = 8;
  feed.controller->runtimeForTest()->applyEngineEventForTest(beacon);
  const auto frame = feed.controller->pollAudio(100);
  ASSERT_TRUE(frame.has_value()) << "B's mix did not reach the mixer";
  EXPECT_EQ(frame->participantId, "zoom-feed");
  ASSERT_EQ(frame->pcm.size(), 4u);
  EXPECT_EQ(frame->pcm[0], 0.25f);
  feed.controller->refresh();
  EXPECT_EQ(feed.controller->publishedState().getString("audioBack"), "receiving");
  EXPECT_FALSE(feed.controller->pollAudio(120).has_value()) << "nothing new, no frame (no roster placeholders)";
  shm_region_destroy(region);
}

TEST(ZoomFeedRuntime, FeedJoinValidatesBeforeQueuing) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  FeedHarness feed;
  const auto expectRefused = [&](const Json& payload, const std::string& error) {
    const auto reply = feed.controller->join(payload);
    EXPECT_FALSE(reply.get("ok")->asBool()) << reply.stringify();
    EXPECT_EQ(reply.getString("error"), error);
    EXPECT_EQ(statusOf(*feed.controller), "off");
  };
  expectRefused(Json::Object{{"meetingUrl", "https://zoom.us/my/room"}, {"displayName", "CVP"}},
                "Enter a Zoom meeting link or ID.");
  expectRefused(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "   "}}, "Enter a display name.");
  expectRefused(Json::Object{{"meetingNumber", "123456789"}, {"displayName", std::string(65, 'x')}},
                "Display name is too long.");
  expectRefused(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "CVP"}, {"returnBusId", "ret-9"}},
                "Pick a return bus.");
  ASSERT_TRUE(feed.controller->waitIdleForTest(1000));
  EXPECT_TRUE(feed.fake->lines().empty());
}

TEST(ZoomFeedRuntime, FeedJoinAcceptsBareMeetingIdAndPublishesItsSettings) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  FeedHarness feed;
  feed.joinLive(Json::Object{{"meetingUrl", "987 654 321"}, {"displayName", " Studio B "}, {"returnBusId", "ret-3"}});
  const auto state = feed.controller->publishedState();
  EXPECT_EQ(state.getString("status"), "live");
  EXPECT_EQ(state.getString("meetingId"), "987654321");
  EXPECT_EQ(state.getString("displayName"), "Studio B");
  EXPECT_EQ(state.getString("returnBusId"), "ret-3");
  EXPECT_EQ(state.getString("account"), "guest");
  EXPECT_EQ(feed.controller->returnBusId(), "ret-3");
}

TEST(ZoomFeedRuntime, FeedLeaveIsIdempotentAndResetsToOff) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  FeedHarness feed;
  EXPECT_TRUE(feed.controller->leave().get("ok")->asBool());  // nothing to leave
  feed.joinLive(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "CVP"}});
  ASSERT_EQ(statusOf(*feed.controller), "live");
  EXPECT_TRUE(feed.controller->leave().get("ok")->asBool());
  EXPECT_EQ(statusOf(*feed.controller), "off");
  ASSERT_TRUE(feed.controller->waitIdleForTest(3000));
  EXPECT_TRUE(feed.fake->waitForLineContaining("\"cmd\":\"leave\"", std::chrono::seconds(3)));
  EXPECT_TRUE(feed.controller->leave().get("ok")->asBool());
  EXPECT_EQ(statusOf(*feed.controller), "off");
  EXPECT_FALSE(feed.controller->live());
}

TEST(ZoomFeedRuntime, FeedWithoutAnEngineIsAnError) {
  setEnvVar("COREVIDEO_ZOOM_ENGINE_PATH", nullptr);
  ZoomFeedController controller([] { return std::make_unique<ZoomEngineRuntime>(nullptr, ZoomEngineRole::Feed); }, 20);
  ASSERT_TRUE(controller.join(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "CVP"}}).get("ok")->asBool());
  ASSERT_TRUE(controller.waitIdleForTest(3000));
  EXPECT_EQ(statusOf(controller), "error");
  EXPECT_EQ(controller.publishedState().getString("error"), "Zoom engine is not available.");
}

TEST(ZoomFeedRuntime, LeaveCancelsAJoinInProgress) {
  ScopedEnv path("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  ScopedEnv wait("COREVIDEO_ZOOM_JOIN_WAIT_MS", "30000");
  FeedHarness feed;
  ASSERT_TRUE(feed.controller->join(Json::Object{{"meetingNumber", "123456789"}, {"displayName", "CVP"}})
                  .get("ok")->asBool());
  ASSERT_TRUE(feed.fake->waitForLineContaining("\"cmd\":\"join\"", std::chrono::seconds(3)));
  EXPECT_EQ(statusOf(*feed.controller), "joining");
  const auto start = std::chrono::steady_clock::now();
  (void)feed.controller->leave();
  ASSERT_TRUE(feed.controller->waitIdleForTest(3000));
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
  EXPECT_EQ(statusOf(*feed.controller), "off");
}

TEST(ZoomFeedRuntime, SessionStateCarriesZoomFeed) {
  // Stub modules: no device, encoder or GPU probe is opened.
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  const auto state = core.sessionState();
  const auto* feed = state.get("zoomFeed");
  ASSERT_NE(feed, nullptr) << "sessionState has no zoomFeed node";
  EXPECT_EQ(feed->getString("status"), "off");
  EXPECT_EQ(feed->getString("returnBusId"), "ret-1");
  EXPECT_EQ(feed->getString("account"), "guest");
}

TEST(ZoomFeedRuntime, ZoomFeedCommandsAnsweredByTheFeedController) {
  // Stub modules: no device, encoder or GPU probe is opened.
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto refused = server.handle(Json::Object{
      {"id", "feed-1"}, {"type", "zoom-feed-join"},
      {"payload", Json::Object{{"meetingUrl", "not a meeting"}, {"displayName", "CVP"}}}});
  EXPECT_FALSE(refused.get("ok")->asBool()) << refused.stringify();
  EXPECT_NE(refused.stringify().find("zoom-feed-refused"), std::string::npos) << refused.stringify();
  const auto left = server.handle(Json::Object{{"id", "feed-2"}, {"type", "zoom-feed-leave"}});
  ASSERT_TRUE(left.get("ok")->asBool()) << left.stringify();
  EXPECT_EQ(left.getString("type"), "zoom-feed-leave");
  ASSERT_NE(left.get("zoomFeed"), nullptr);
  EXPECT_EQ(left.get("zoomFeed")->getString("status"), "off");
}

#if defined(_WIN32)
namespace {

std::filesystem::path fakeEngineNextToTests() {
  char buffer[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return {};
  const auto dir = std::filesystem::path(buffer).parent_path();
  for (const auto& candidate : {dir / "corevideo-zoom-engine-fake.exe", dir.parent_path() / "corevideo-zoom-engine-fake.exe"})
    if (std::filesystem::exists(candidate)) return candidate;
  return {};
}

}  // namespace

// Two real engine processes (the synthetic engine): killing the feed's leaves
// the main one alive and still answering on its own pipe.
TEST(ZoomFeedRuntime, FakeFeedEngineKilledMidShowLeavesMainEngine) {
  const auto engine = fakeEngineNextToTests();
  if (engine.empty()) {
    std::fprintf(stderr, "[zoom-feed] SKIPPED FakeFeedEngineKilledMidShowLeavesMainEngine "
                         "(corevideo-zoom-engine-fake.exe is not next to the test binary)\n");
    return;
  }
  corevideo::modules::ZoomEngineProcessClient mainEngine;
  corevideo::modules::ZoomEngineProcessClient feedEngine;
  corevideo::modules::ZoomEngineProcessOptions options;
  options.executablePath = engine.string();
  options.connectTimeoutMs = 10000;
  ASSERT_TRUE(mainEngine.start(options)) << mainEngine.lastError();
  options.extraArguments = ZoomEngineRuntime::engineArgumentsForRole(ZoomEngineRole::Feed);
  ASSERT_TRUE(feedEngine.start(options)) << feedEngine.lastError();
  ASSERT_NE(mainEngine.instanceToken(), feedEngine.instanceToken());

  const auto readUntil = [](corevideo::modules::ZoomEngineProcessClient& client, const std::string& needle) {
    for (int i = 0; i < 200; ++i) {
      const auto line = client.readLine();
      if (!line) return false;
      if (line->find(needle) != std::string::npos) return true;
    }
    return false;
  };
  ASSERT_TRUE(readUntil(mainEngine, "\"ready\""));
  ASSERT_TRUE(readUntil(feedEngine, "\"ready\""));

  feedEngine.terminate();  // the feed engine "crashes"
  EXPECT_FALSE(feedEngine.running());

  // The main engine still runs and answers on its own pipe.
  EXPECT_TRUE(mainEngine.running());
  ASSERT_TRUE(mainEngine.sendLine(R"({"cmd":"init","jwt":"synthetic"})" "\n"));
  EXPECT_TRUE(readUntil(mainEngine, "auth_ok"));
  mainEngine.stop();
}
#endif

#if defined(_WIN32)
// The synthetic engine runs the real feed send path (engine/feed/) once joined.
TEST(ZoomFeedRuntime, FakeFeedEngineReportsFeedState) {
  const auto engine = fakeEngineNextToTests();
  if (engine.empty()) {
    std::fprintf(stderr, "[zoom-feed] SKIPPED FakeFeedEngineReportsFeedState (no fake engine next to the tests)\n");
    return;
  }
  corevideo::modules::ZoomEngineProcessClient feedEngine;
  corevideo::modules::ZoomEngineProcessOptions options;
  options.executablePath = engine.string();
  options.connectTimeoutMs = 10000;
  options.extraArguments = ZoomEngineRuntime::engineArgumentsForRole(ZoomEngineRole::Feed);
  ASSERT_TRUE(feedEngine.start(options)) << feedEngine.lastError();
  ASSERT_TRUE(feedEngine.sendLine(R"({"cmd":"init","jwt":"synthetic"})"));
  ASSERT_TRUE(feedEngine.sendLine(R"({"cmd":"join","meeting_id":"123456789","display_name":"CVP","feed":true})"));
  bool sending = false;
  for (int i = 0; i < 400 && !sending; ++i) {
    const auto line = feedEngine.readLine();
    if (!line) break;
    sending = line->find("\"cmd\":\"feed_state\"") != std::string::npos &&
              line->find("\"mic\":\"sending\"") != std::string::npos &&
              line->find("\"send_width\":1920") != std::string::npos;
  }
  EXPECT_TRUE(sending) << "the feed engine never reported a sending mic at 1920 wide";
  feedEngine.stop();
}
#endif
