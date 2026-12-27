#include "core/LockHoldGuardrail.h"
#include "core/MediaCore.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"
#include "rpc/CommandMailbox.h"
#include "modules/EngineMutexGuardrail.h"
#include "modules/ZoomEngineClient.h"
#include "modules/ZoomEngineRuntime.h"
#include <thread>
#include "core/CoreStateCapture.h"
#include <future>
#include <latch>
#include <chrono>
#include <condition_variable>
#include <mutex>

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <cstdint>

#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
// #907: a latch the server never reaches must FAIL the test within a bound, not
// hang the whole CTest job until its timeout (which names no test).
template <class Latch>
bool waitForLatch(Latch& latch, std::chrono::seconds bound = std::chrono::seconds(30)) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (!latch.try_wait()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}
}  // namespace

TEST(JsonRpcServer, StalledResponseAssemblyDoesNotHoldRenderLockAndCapturesRemainOrdered) {
  // This injects response contention, not GPU cold-start latency. Use the same
  // deterministic compositor in production and stub build configurations.
  class ProgramProgressCompositor final : public corevideo::modules::ICompositor {
   public:
    explicit ProgramProgressCompositor(std::unique_ptr<ICompositor> inner) : inner_(std::move(inner)) {}
    std::string rendererName() const override { return inner_->rendererName(); }
    corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
        const std::vector<corevideo::modules::VideoFrame>& frames) override {
      auto result = inner_->render(plan, frames);
      {
        std::lock_guard lock(mutex_);
        ++completed_;
      }
      changed_.notify_all();
      return result;
    }
    uint64_t completedFrames() {
      std::lock_guard lock(mutex_);
      return completed_;
    }
    bool waitForFrames(uint64_t target) {
      std::unique_lock lock(mutex_);
      // A deadlock backstop, never a required frame rate for the CI host.
      return changed_.wait_for(lock, std::chrono::seconds(30), [&] { return completed_ >= target; });
    }

   private:
    std::unique_ptr<ICompositor> inner_;
    std::mutex mutex_;
    std::condition_variable changed_;
    uint64_t completed_ = 0;
  };
  auto modules = corevideo::modules::createStubModules();
  auto progress = std::make_unique<ProgramProgressCompositor>(std::move(modules.compositor));
  auto* observer = progress.get();
  modules.compositor = std::move(progress);
  corevideo::core::MediaCore core(std::move(modules));
  std::latch entered{1}, release{1};
  std::atomic<int> assemblies{0};
  corevideo::rpc::JsonRpcServer server(core, {}, [&](const corevideo::core::CoreStateCapture& capture,
      corevideo::core::SnapshotProjection kind) {
    if (++assemblies == 1) { entered.count_down(); release.wait(); }
    return capture.assemble(kind);
  });
  std::istringstream input("{\"id\":1,\"type\":\"snapshot\"}\n{\"id\":2,\"type\":\"snapshot\"}\n{\"id\":3,\"type\":\"snapshot\"}\n{\"id\":4,\"type\":\"get-output-session\"}\n");
  std::ostringstream output;
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  if (!waitForLatch(entered)) { release.count_down(); run.get(); ASSERT_TRUE(false) << "response assembly was never reached"; }
  // Three commands saturate the executing/pending capture slots. Command three
  // waits for capacity without owning coreMutex; render must continue here.
  const auto target = observer->completedFrames() + 6;
  const bool progressed = observer->waitForFrames(target);
  release.count_down();
  run.get();
  ASSERT_TRUE(progressed) << "Program stopped while response assembly was stalled";
  std::map<int, corevideo::rpc::Json> responses;
  std::istringstream lines(output.str()); std::string line;
  while (std::getline(lines, line)) {
    auto parsed = corevideo::rpc::Json::parse(line);
    if (parsed && parsed->get("id") && parsed->get("id")->isNumber())
      responses.emplace(static_cast<int>(parsed->getNumber("id")), *parsed);
  }
  ASSERT_EQ(responses.size(), 4u);
  ASSERT_NE(responses[4].get("session"), nullptr);
  const auto first = responses[1].get("snapshot")->getNumber("programFrameCount");
  const auto third = responses[3].get("snapshot")->getNumber("programFrameCount");
  EXPECT_GT(third - first, 5);
  EXPECT_EQ(assemblies.load(), 4);
}

// mac-show-drill CI failures (cb1989fd, 1e1f0f4b, #1289/#1293/#1298): the Metal
// compositor built its pipeline (a runtime shader compile) inside the FIRST
// display tick, under coreMutex. On a cold shader cache that one hold was
// 1.6-4.2 s on the CI runner, and the drill's first command waited behind it.
// The warm-up now runs on the render thread before its clock starts, outside
// coreMutex. Held here indefinitely, it must neither delay a command nor let a
// render tick run ahead of it. No timing: a command that needed the lock the
// warm-up held would never be answered while the warm-up is held.
TEST(JsonRpcServer, CompositorWarmUpRunsBeforeTheRenderClockWithoutHoldingTheCoreLock) {
  class WarmUpGatedCompositor final : public corevideo::modules::ICompositor {
   public:
    explicit WarmUpGatedCompositor(std::unique_ptr<ICompositor> inner) : inner_(std::move(inner)) {}
    std::string rendererName() const override { return inner_->rendererName(); }
    void warmUp() override {
      ++warmUps;
      entered.count_down();
      release.wait();
      inner_->warmUp();
      warmed.store(true);
    }
    corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
        const std::vector<corevideo::modules::VideoFrame>& frames) override {
      if (!warmed.load()) ++rendersBeforeWarmUp;
      return inner_->render(plan, frames);
    }
    std::latch entered{1}, release{1};
    std::atomic<int> warmUps{0};
    std::atomic<int> rendersBeforeWarmUp{0};
    std::atomic<bool> warmed{false};

   private:
    std::unique_ptr<ICompositor> inner_;
  };
  struct ResponseObserver : std::stringbuf {
    std::mutex mutex;
    std::condition_variable changed;
    std::string text;
    std::streamsize xsputn(const char* data, std::streamsize count) override {
      {
        std::lock_guard lock(mutex);
        text.append(data, static_cast<size_t>(count));
      }
      changed.notify_all();
      return std::stringbuf::xsputn(data, count);
    }
    bool waitForResponse(int id) {
      const std::string key = "\"id\":" + std::to_string(id);
      std::unique_lock lock(mutex);
      // A deadlock backstop, never a latency budget.
      return changed.wait_for(lock, std::chrono::seconds(30), [&] {
        return text.find(key + ",") != std::string::npos || text.find(key + "}") != std::string::npos;
      });
    }
  } observer;
  auto modules = corevideo::modules::createStubModules();
  auto gated = std::make_unique<WarmUpGatedCompositor>(std::move(modules.compositor));
  auto* compositor = gated.get();
  modules.compositor = std::move(gated);
  corevideo::core::MediaCore core(std::move(modules));
  corevideo::rpc::JsonRpcServer server(core);
  std::istringstream input("{\"id\":1,\"type\":\"media-core-sync\",\"elapsedMs\":0,\"commands\":[]}\n");
  std::ostream output(&observer);
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  if (!waitForLatch(compositor->entered)) {
    compositor->release.count_down();
    run.get();
    ASSERT_TRUE(false) << "the render thread never warmed the compositor up";
  }
  const bool answeredDuringWarmUp = observer.waitForResponse(1);
  const int rendersDuringWarmUp = compositor->rendersBeforeWarmUp.load();
  compositor->release.count_down();
  run.get();
  EXPECT_TRUE(answeredDuringWarmUp) << "a command waited for the compositor warm-up: it ran under coreMutex";
  EXPECT_EQ(rendersDuringWarmUp, 0) << "a render tick ran before the compositor was warm";
  EXPECT_EQ(compositor->rendersBeforeWarmUp.load(), 0);
  EXPECT_EQ(compositor->warmUps.load(), 1) << "the warm-up runs once per render thread";
}

TEST(JsonRpcServer, SlowWriterPreservesAcceptedResponsesWithoutHoldingRenderLock) {
  struct GatedBuffer : std::stringbuf {
    std::latch entered{1}, release{1};
    bool first = true;
    std::streamsize xsputn(const char* text, std::streamsize count) override {
      if (first) { first = false; entered.count_down(); release.wait(); }
      return std::stringbuf::xsputn(text, count);
    }
  } buffer;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  std::ostringstream commands;
  for (int i = 1; i <= 64; ++i) commands << "{\"id\":" << i << ",\"type\":\"snapshot\"}\n";
  std::istringstream input(commands.str()); std::ostream output(&buffer);
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  if (!waitForLatch(buffer.entered)) { buffer.release.count_down(); run.get(); ASSERT_TRUE(false) << "writer was never reached"; }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  buffer.release.count_down(); run.get();
  std::map<int, double> frames;
  std::istringstream lines(buffer.str()); std::string line;
  while (std::getline(lines, line)) {
    auto value = corevideo::rpc::Json::parse(line);
    if (value && value->get("snapshot") && value->get("id")->isNumber())
      frames.emplace(static_cast<int>(value->getNumber("id")), value->get("snapshot")->getNumber("programFrameCount"));
  }
  ASSERT_EQ(frames.size(), 64u);
  EXPECT_GT(frames.at(64) - frames.at(1), 5);
}

TEST(JsonRpcServer, SoftwarePreviewKeepsPublishingDuringStalledResponseAssembly) {
  struct PreviewObserver : std::stringbuf {
    std::atomic<bool> received{false};
    std::streamsize xsputn(const char* text, std::streamsize count) override {
      if (std::string_view(text, static_cast<size_t>(count)).find("\"program-frame-preview\"") != std::string_view::npos)
        received = true;
      return std::stringbuf::xsputn(text, count);
    }
  } observer;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  std::latch entered{1}, release{1};
  corevideo::rpc::JsonRpcServer server(core, {}, [&](const corevideo::core::CoreStateCapture& capture,
      corevideo::core::SnapshotProjection kind) {
    entered.count_down(); release.wait(); return capture.assemble(kind);
  });
  std::istringstream input("{\"id\":1,\"type\":\"snapshot\"}\n"); std::ostream output(&observer);
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  if (!waitForLatch(entered)) { release.count_down(); run.get(); ASSERT_TRUE(false) << "response assembly was never reached"; }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!observer.received && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const bool receivedWhileBlocked = observer.received;
  release.count_down(); run.get();
  EXPECT_TRUE(receivedWhileBlocked);
}

// Regression: the host (System.Text.Json default encoder) escapes non-ASCII and
// HTML-sensitive characters as \uXXXX. These appear in the larger media-core-sync
// (multiview layout labels) and zoom-media-spine-sync (roster) payloads — e.g. the
// "·" in a "Guest · Live" label. The parser used to throw "Unsupported JSON escape
// sequence" on \u, so every such request was answered with id="unknown", the bridge
// never matched the real id, and the request timed out at 4s. The parser must decode
// \u (including surrogate pairs) to UTF-8.
TEST(Json, ParsesUnicodeEscapesIncludingSurrogatePairs) {
  std::string error;

  // U+00B7 MIDDLE DOT -> UTF-8 0xC2 0xB7; U+002B '+'.
  auto basic = corevideo::rpc::Json::parse("{\"label\":\"Guest \\u00b7 Live \\u002B1\"}", &error);
  ASSERT_TRUE(basic.has_value()) << error;
  EXPECT_EQ(basic->getString("label"), std::string("Guest \xC2\xB7 Live +1"));

  // Surrogate pair: U+1F600 GRINNING FACE -> UTF-8 0xF0 0x9F 0x98 0x80.
  auto emoji = corevideo::rpc::Json::parse("{\"e\":\"\\uD83D\\uDE00\"}", &error);
  ASSERT_TRUE(emoji.has_value()) << error;
  EXPECT_EQ(emoji->getString("e"), std::string("\xF0\x9F\x98\x80"));
}

TEST(JsonRpcServer, EmitsHandshakeBeforeReadingInput) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  std::istringstream input;
  std::ostringstream output;

  server.run(input, output);

  std::string error;
  std::istringstream messages(output.str());
  std::string firstMessage;
  ASSERT_TRUE(static_cast<bool>(std::getline(messages, firstMessage)));
  auto line = corevideo::rpc::Json::parse(firstMessage, &error);
  ASSERT_TRUE(line.has_value()) << error;
  EXPECT_EQ(line->getString("id"), "handshake");
  EXPECT_TRUE(line->get("ok")->asBool());
  ASSERT_NE(line->get("profile"), nullptr);
#if COREVIDEO_WITH_D3D11
  EXPECT_EQ(line->get("profile")->getString("name"), "CoreVideo Pro Native Media Core");
  EXPECT_EQ(line->get("profile")->getString("renderer"), "d3d11");
#elif COREVIDEO_WITH_METAL
  EXPECT_EQ(line->get("profile")->getString("name"), "CoreVideo Pro Native Media Core");
  EXPECT_EQ(line->get("profile")->getString("renderer"), "metal");
#else
  EXPECT_EQ(line->get("profile")->getString("name"), "CoreVideo Pro Native Media Core Stub");
#endif
}

TEST(JsonRpcServer, MediaCoreSyncRecordingProofIsBackedByWriterReportedMedia) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "recording-proof-sync"},
      {"type", "media-core-sync"},
      {"elapsedMs", 1000},
      {"commands",
       corevideo::rpc::Json::Array{
           corevideo::rpc::Json::Object{
               {"type", "load-scene-graph"},
               {"sceneId", "recording-proof"},
               {"routes", corevideo::rpc::Json::Array{
                              corevideo::rpc::Json::Object{
                                  {"routeId", "program"},
                                  {"mode", "fixed"},
                                  {"audioRole", "mix"},
                                  {"participantId", "speaker-1"},
                              },
                          }},
           },
           corevideo::rpc::Json::Object{
               {"type", "start-program-output"},
               {"destinations", corevideo::rpc::Json::Array{"recording"}},
               {"isoParticipantIds", corevideo::rpc::Json::Array{"speaker-1"}},
           },
           corevideo::rpc::Json::Object{
               {"type", "set-recording-targets"},
               {"targetFolder", "Recordings/CoreVideo Pro/native-proof"},
               {"filenamePrefix", "alpha-proof"},
               {"format", "mp4"},
               {"quality", "high"},
               {"isoParticipantIds", corevideo::rpc::Json::Array{"speaker-1"}},
           },
           corevideo::rpc::Json::Object{
               {"type", "start-recording-session"},
               {"sessionId", "alpha-proof-speaker-1"},
               {"startedAtMs", 1000},
           },
       }},
  });

  ASSERT_TRUE(response.get("ok")->asBool());
  const auto* recording = response.get("snapshot")->get("recording");
  ASSERT_NE(recording, nullptr);
  EXPECT_EQ(recording->getString("status"), "recording");
  const auto* proof = recording->get("proof");
  ASSERT_NE(proof, nullptr);
  // The portable compositor/writer can synchronously accept its deterministic
  // placeholder Program frames and generated silence before this snapshot, while
  // the platform writer may still be pending. Elapsed RPC time is never evidence:
  // any non-zero duration must be backed by writer-reported video or audio media.
  const auto durationMs = proof->get("durationMs")->asNumber();
  const auto audioSampleCount = proof->get("audioSampleCount")->asNumber();
  const auto programFrameCount = proof->get("programFrameCount")->asNumber();
  if (programFrameCount > 0 || audioSampleCount > 0) {
    EXPECT_GT(durationMs, 0);
  } else {
    EXPECT_EQ(durationMs, 0);
  }
  EXPECT_GE(programFrameCount, 0);
  EXPECT_EQ(proof->get("isoFrameCount")->asNumber(), 0);
  // Container/codec metadata can be valid before media arrives; only frame,
  // duration, and byte counters are evidence of accepted samples.
  EXPECT_TRUE(proof->get("metadataValid")->asBool());
  EXPECT_EQ(proof->getString("containerFormat"), "mp4");
}

TEST(JsonRpcServer, HandlesMediaCoreSyncRequestEnvelope) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "core-sync-1"},
      {"type", "media-core-sync"},
      {"elapsedMs", 66},
      {"commands",
       corevideo::rpc::Json::Array{
           corevideo::rpc::Json::Object{
               {"type", "start-program-output"},
               {"destinations", corevideo::rpc::Json::Array{"recording"}},
               {"isoParticipantIds", corevideo::rpc::Json::Array{}},
           },
       }},
  });

  EXPECT_EQ(response.getString("id"), "core-sync-1");
  EXPECT_TRUE(response.get("ok")->asBool());
  EXPECT_EQ(response.getString("type"), "media-core-sync");
  ASSERT_NE(response.get("snapshot"), nullptr);
  // #1644: [recording] without a session is ARMED, not encoding: no writer opens.
  EXPECT_FALSE(response.get("snapshot")->get("active")->asBool());
  EXPECT_EQ(response.get("snapshot")->getString("meetingState"), "idle");
  EXPECT_EQ(response.get("snapshot")->getString("breakoutRoomId"), "main");
  EXPECT_EQ(response.get("snapshot")->getString("breakoutRoomName"), "Main room");
}

#if COREVIDEO_STUB
// The breakout simulator is stub-tier only (#741).
TEST(JsonRpcServer, SimulatesBreakoutRoomChangeOnSyncCommand) {
  // Stub module set: these exercise the stub Zoom session, which a real core no
  // longer offers (#741).
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(mediaCore);
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "core-sync-room"},
      {"type", "media-core-sync"},
      {"elapsedMs", 120},
      {"commands",
       corevideo::rpc::Json::Array{
           corevideo::rpc::Json::Object{
               {"type", "simulate-breakout-room-change"},
               {"breakoutRoomId", "customer-panel"},
               {"breakoutRoomName", "Customer panel"},
           },
           corevideo::rpc::Json::Object{
               {"type", "start-program-output"},
               {"destinations", corevideo::rpc::Json::Array{"recording"}},
               {"isoParticipantIds", corevideo::rpc::Json::Array{}},
           },
       }},
  });

  ASSERT_NE(response.get("snapshot"), nullptr);
  EXPECT_EQ(response.get("snapshot")->getString("breakoutRoomId"), "customer-panel");
  EXPECT_EQ(response.get("snapshot")->getString("breakoutRoomName"), "Customer panel");
}
#endif

TEST(JsonRpcServer, PreservesIdAndAcksStartProgramOutput) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "agent-a-1"},
      {"type", "start-program-output"},
      {"destinations", corevideo::rpc::Json::Array{"recording", "rtmp"}},
      {"isoParticipantIds", corevideo::rpc::Json::Array{"participant-1"}},
  });

  EXPECT_EQ(response.getString("id"), "agent-a-1");
  EXPECT_TRUE(response.get("ok")->asBool());
  ASSERT_NE(response.get("snapshot"), nullptr);
  const auto* health = response.get("snapshot")->get("health");
  ASSERT_NE(health, nullptr);
  EXPECT_EQ(health->getString("status"), "live");
  // A frame reaches the encoder. On the Metal core the full-resolution Program
  // tap is published one frame late by its own thread, and the AVF recorder
  // skips a tick without it rather than recording the 320x180 preview (2026-11-22
  // settings quick wins, review #6) — so drive display ticks until a REAL frame
  // has been encoded instead of counting whatever the arming tick carried.
  // The display tick renders (and kicks the tap); the output tick submits to
  // the encoder (renderAudioOutputTick, no dedicated video tick in a test).
  std::mutex coreMutex;
  double encoded = health->get("encodedFrameCount")->asNumber();
  for (int tick = 0; tick < 60 && encoded < 1; ++tick) {
    mediaCore.renderDisplayTick();
    mediaCore.renderAudioOutputTick(coreMutex);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto polled = server.handle(corevideo::rpc::Json::Object{{"id", "poll"}, {"type", "snapshot"}});
    const auto* snapshot = polled.get("snapshot");
    const auto* polledHealth = snapshot ? snapshot->get("health") : nullptr;
    if (polledHealth && polledHealth->get("encodedFrameCount")) {
      encoded = polledHealth->get("encodedFrameCount")->asNumber();
    }
  }
  EXPECT_GE(encoded, 1);
}

TEST(JsonRpcServer, ParsesLineDelimitedJsonRequests) {
  // Stub module set: these exercise the stub Zoom session, which a real core no
  // longer offers (#741).
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(mediaCore);
  std::istringstream input("{\"id\":\"one\",\"type\":\"get-output-health\"}\n");
  std::ostringstream output;

  server.run(input, output);

  std::istringstream lines(output.str());
  std::string handshakeLine;
  ASSERT_TRUE(std::getline(lines, handshakeLine));
  // The threaded server's render thread may interleave frame events between
  // the handshake and the command response, so scan for the line that echoes
  // our request id instead of assuming it is the next line.
  std::optional<corevideo::rpc::Json> response;
  std::string line;
  while (std::getline(lines, line)) {
    auto parsed = corevideo::rpc::Json::parse(line);
    if (parsed.has_value() && parsed->getString("id") == "one") {
      response = std::move(parsed);
      break;
    }
  }
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->getString("id"), "one");
  EXPECT_TRUE(response->get("ok")->asBool());
  const auto* health = response->get("health");
  ASSERT_NE(health, nullptr);
  ASSERT_NE(health->get("zoom"), nullptr);
  EXPECT_EQ(health->get("zoom")->get("readiness")->getString("status"), "ready");
  EXPECT_EQ(health->get("zoom")->get("readiness")->getString("mode"), "stub");
  EXPECT_TRUE(health->get("zoom")->get("evidence")->get("synthetic")->asBool());
}

TEST(JsonRpcServer, WriterStopCannotBeLostBetweenPredicateAndWait) {
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  std::atomic<std::condition_variable*> wake{nullptr};
  std::atomic<bool> arm{false}, paused{false}, reachedRace{false};
  std::latch beforeWait{1}, releaseWait{1}, stopAttempted{1}, stopPublished{1};
  const auto await = [](std::latch& signal, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!signal.try_wait() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return signal.try_wait();
  };
  corevideo::rpc::JsonRpcServer::WriterWaitTestHooks hooks;
  hooks.beforeWait = [&](std::condition_variable& cv) {
    wake.store(&cv);
    if (arm.load() && !paused.exchange(true)) {
      // The writer already saw a false predicate and still owns outMx here.
      beforeWait.count_down();
      releaseWait.wait();
    }
  };
  hooks.stop = [&](bool published) {
    if (published) { stopPublished.count_down(); return; }
    arm.store(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!beforeWait.try_wait() && std::chrono::steady_clock::now() < deadline) {
      if (auto* cv = wake.load()) cv->notify_all();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    reachedRace.store(beforeWait.try_wait());
    stopAttempted.count_down();
  };
  corevideo::rpc::JsonRpcServer server(mediaCore, {}, {}, {}, std::move(hooks));
  std::istringstream input("{\"id\":\"shutdown-race\",\"type\":\"get-output-health\"}\n");
  std::ostringstream output;
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  const bool attempted = await(stopAttempted, std::chrono::seconds(4));
  // Correct publication must wait for the writer's mutex. With the old code,
  // stop+notify finish while it is paused and that notification is lost.
  const bool publishedBeforeWaitReleased = await(stopPublished, std::chrono::milliseconds(250));
  releaseWait.count_down();
  const bool exitedWithoutRescue = run.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  if (!exitedWithoutRescue) {
    // A stuck async future cannot unwind safely. Fail this owned test process
    // promptly, without touching a condition variable whose scope might end.
    // _Exit also avoids CRT crash dialogs and destructors joining the hang.
    std::fprintf(stderr, "RPC writer shutdown test exceeded two seconds; premature_stop_publication=%u.\n",
        publishedBeforeWaitReleased ? 1u : 0u);
    std::fflush(stderr);
    std::_Exit(1);
  }
  run.get();
  EXPECT_TRUE(attempted);
  EXPECT_TRUE(reachedRace.load());
  EXPECT_FALSE(publishedBeforeWaitReleased);
  EXPECT_TRUE(exitedWithoutRescue);
  std::istringstream lines(output.str());
  std::string line;
  bool responseFound = false;
  while (std::getline(lines, line)) {
    auto response = corevideo::rpc::Json::parse(line);
    if (response && response->getString("id") == "shutdown-race") {
      responseFound = true;
      EXPECT_TRUE(response->get("ok")->asBool());
      ASSERT_NE(response->get("health"), nullptr);
    }
  }
  EXPECT_TRUE(responseFound);
}

TEST(JsonRpcServer, HandlesZoomMediaSpineSyncRequest) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "zoom-spine-1"},
      {"type", "zoom-media-spine-sync"},
      {"elapsedMs", 66},
      {"payload",
       corevideo::rpc::Json::Object{
           {"readiness",
            corevideo::rpc::Json::Object{
                {"status", "ready"},
                {"platform", "windows"},
                {"sdkVersion", "7.0.5"},
                {"checks", corevideo::rpc::Json::Array{}},
            }},
           {"participants",
            corevideo::rpc::Json::Array{
                corevideo::rpc::Json::Object{
                    {"sdkUserId", "sdk-presenter"},
                    {"displayName", "Andre Wallace"},
                    {"role", "panelist"},
                    {"videoOn", true},
                    {"muted", false},
                    {"talking", true},
                    {"sharingScreen", false},
                },
            }},
           {"subscriptions",
            corevideo::rpc::Json::Array{
                corevideo::rpc::Json::Object{{"participantId", "sdk-presenter"}, {"kind", "participant-video"}, {"purpose", "program"}, {"priority", 1}},
                corevideo::rpc::Json::Object{{"participantId", "sdk-presenter"}, {"kind", "participant-audio"}, {"purpose", "mix"}, {"priority", 2}},
            }},
           {"recording",
            corevideo::rpc::Json::Object{
                {"targetFolder", "Recordings"},
                {"filenamePrefix", "zoom-spine"},
                {"format", "mp4"},
                {"quality", "high"},
                {"isoParticipantIds", corevideo::rpc::Json::Array{"sdk-presenter"}},
            }},
           {"blocked", false},
           {"warnings", corevideo::rpc::Json::Array{}},
           {"summary", "1 Zoom participant, 1 video and 1 audio raw Zoom subscriptions planned."},
       }},
  });

  EXPECT_EQ(response.getString("id"), "zoom-spine-1");
  EXPECT_TRUE(response.get("ok")->asBool());
  EXPECT_EQ(response.getString("type"), "zoom-media-spine-sync");
  const auto* spineSnapshot = response.get("spineSnapshot");
  ASSERT_NE(spineSnapshot, nullptr);
  EXPECT_EQ(spineSnapshot->getString("meetingState"), "in-meeting");
  EXPECT_EQ(spineSnapshot->getString("activeSpeakerId"), "sdk-presenter");
  const auto& subscriptions = spineSnapshot->get("subscriptions")->asArray();
  ASSERT_EQ(subscriptions.size(), 2u);
  EXPECT_EQ(subscriptions[0].get("deliveredWidth")->asNumber(), 1280);
  EXPECT_EQ(subscriptions[0].get("deliveredHeight")->asNumber(), 720);
  EXPECT_EQ(subscriptions[0].get("deliveredFps")->asNumber(), 30);
  EXPECT_EQ(subscriptions[0].get("lastFrameAgeMs")->asNumber(), 0);
  EXPECT_TRUE(subscriptions[0].get("frameFresh")->asBool());
  EXPECT_EQ(spineSnapshot->get("recording")->get("evidence")->get("subscribedVideoFeeds")->asNumber(), 1);
  EXPECT_GE(spineSnapshot->get("recording")->get("evidence")->get("programFramesWritten")->asNumber(), 1);
}

TEST(JsonRpcServer, HandlesZoomLifecycleRequests) {
  // Stub module set: these exercise the stub Zoom session, which a real core no
  // longer offers (#741).
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(mediaCore);

  const auto joined = server.handle(corevideo::rpc::Json::Object{
      {"id", "zoom-join-1"},
      {"type", "zoom-join"},
      {"payload",
       corevideo::rpc::Json::Object{
           {"meetingUrl", "https://zoom.us/j/123456789"},
           {"displayName", "Operator"},
           {"webinar", false},
       }},
  });
  EXPECT_EQ(joined.getString("id"), "zoom-join-1");
  EXPECT_TRUE(joined.get("ok")->asBool());
  EXPECT_EQ(joined.getString("type"), "zoom-join");
  ASSERT_NE(joined.get("snapshot"), nullptr);
  EXPECT_EQ(joined.get("snapshot")->getString("meetingState"), "in_meeting");
  EXPECT_EQ(joined.get("snapshot")->getString("activeSpeakerId"), "operator-1");
  ASSERT_TRUE(joined.get("snapshot")->get("participants")->asArray().size() >= 2);
  EXPECT_EQ(joined.get("snapshot")->get("participants")->asArray()[0].getString("displayName"), "Operator");

  const auto snapshot = server.handle(corevideo::rpc::Json::Object{
      {"id", "zoom-snapshot-1"},
      {"type", "zoom-snapshot"},
  });
  EXPECT_EQ(snapshot.getString("id"), "zoom-snapshot-1");
  EXPECT_TRUE(snapshot.get("ok")->asBool());
  EXPECT_EQ(snapshot.getString("type"), "zoom-snapshot");
  EXPECT_EQ(snapshot.get("snapshot")->getString("meetingState"), "in_meeting");
  EXPECT_EQ(snapshot.get("snapshot")->get("readiness")->getString("status"), "ready");
  EXPECT_EQ(snapshot.get("snapshot")->get("readiness")->getString("mode"), "stub");
  EXPECT_FALSE(snapshot.get("snapshot")->get("readiness")->get("sdkAvailable")->asBool());
  EXPECT_TRUE(snapshot.get("snapshot")->get("evidence")->get("synthetic")->asBool());
  EXPECT_EQ(snapshot.get("snapshot")->get("evidence")->get("participantCount")->asNumber(), 2);

  // Capture-off dispatch: zoom-stop-capture stops raw media but is NOT a
  // leave — the meeting stays joined and the participants stay in the snapshot.
  const auto stoppedCapture = server.handle(corevideo::rpc::Json::Object{
      {"id", "zoom-stop-capture-1"},
      {"type", "zoom-stop-capture"},
  });
  EXPECT_EQ(stoppedCapture.getString("id"), "zoom-stop-capture-1");
  EXPECT_TRUE(stoppedCapture.get("ok")->asBool());
  EXPECT_EQ(stoppedCapture.getString("type"), "zoom-stop-capture");
  EXPECT_EQ(stoppedCapture.get("snapshot")->getString("meetingState"), "in_meeting");
  EXPECT_FALSE(stoppedCapture.get("snapshot")->get("participants")->asArray().empty());

  const auto left = server.handle(corevideo::rpc::Json::Object{
      {"id", "zoom-leave-1"},
      {"type", "zoom-leave"},
  });
  EXPECT_EQ(left.getString("id"), "zoom-leave-1");
  EXPECT_TRUE(left.get("ok")->asBool());
  EXPECT_EQ(left.getString("type"), "zoom-leave");
  EXPECT_EQ(left.get("snapshot")->getString("meetingState"), "idle");
  EXPECT_TRUE(left.get("snapshot")->get("participants")->asArray().empty());
}

TEST(JsonRpcServer, HandlesCaptureDeviceBridgeRequests) {
  // The stub module set: its fake DeckLink/AJA pair is the device list this
  // exercises. A real core no longer carries that pair (#739).
  corevideo::core::MediaCore mediaCore(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(mediaCore);

  const auto listed = server.handle(corevideo::rpc::Json::Object{
      {"id", "capture-list-1"},
      {"type", "list-capture-devices"},
  });
  EXPECT_EQ(listed.getString("id"), "capture-list-1");
  EXPECT_TRUE(listed.get("ok")->asBool());
  EXPECT_EQ(listed.getString("type"), "capture-devices");
  ASSERT_NE(listed.get("devices"), nullptr);
  EXPECT_GE(listed.get("devices")->asArray().size(), 2);
  const auto deckLinkId = listed.get("devices")->asArray()[0].getString("id");
  const auto ajaId = listed.get("devices")->asArray()[1].getString("id");

  const auto selected = server.handle(corevideo::rpc::Json::Object{
      {"id", "capture-select-1"},
      {"type", "select-capture-input"},
      {"payload", corevideo::rpc::Json::Object{{"deviceId", deckLinkId}, {"inputId", "hdmi-1"}}},
  });
  EXPECT_TRUE(selected.get("ok")->asBool());
  EXPECT_EQ(selected.get("devices")->asArray()[0].getString("selectedInputId"), "hdmi-1");

  const auto offset = server.handle(corevideo::rpc::Json::Object{
      {"id", "capture-offset-1"},
      {"type", "set-capture-audio-sync-offset"},
      {"payload", corevideo::rpc::Json::Object{{"deviceId", deckLinkId}, {"offsetMs", 1200}}},
  });
  EXPECT_TRUE(offset.get("ok")->asBool());
  EXPECT_EQ(offset.get("devices")->asArray()[0].get("audioSyncOffsetMs")->asNumber(), 500);

  const auto connected = server.handle(corevideo::rpc::Json::Object{
      {"id", "capture-connect-1"},
      {"type", "connect-capture-device"},
      {"payload", corevideo::rpc::Json::Object{{"deviceId", ajaId}}},
  });
  EXPECT_TRUE(connected.get("ok")->asBool());
  EXPECT_EQ(connected.get("devices")->asArray()[1].getString("connectionState"), "connected");
}

TEST(JsonRpcServer, ZoomGuestSyncCommandClampsAndPublishesAppliedFact) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto bad = server.handle(corevideo::rpc::Json::Object{
      {"id", "bad-sync"}, {"type", "set-zoom-guest-av-sync-offset"},
      {"payload", corevideo::rpc::Json::Object{{"participantId", "capture:1"}, {"offsetMs", 30}}}});
  EXPECT_FALSE(bad.get("ok")->asBool());

  const auto changed = server.handle(corevideo::rpc::Json::Object{
      {"id", "sync"}, {"type", "set-zoom-guest-av-sync-offset"},
      {"payload", corevideo::rpc::Json::Object{{"participantId", "101"}, {"offsetMs", -300}}}});
  ASSERT_TRUE(changed.get("ok")->asBool());
  EXPECT_EQ(changed.get("setting")->getNumber("offsetMs"), -200);
  EXPECT_GT(changed.get("setting")->getNumber("revision"), 0);
  const auto state = core.sessionState();
  ASSERT_EQ(state.get("zoomGuestAvSync")->asArray().size(), 1u);
  EXPECT_EQ(state.get("zoomGuestAvSync")->asArray()[0].getString("participantId"), "101");
  EXPECT_EQ(state.getNumber("zoomGuestAvSyncRevision"),
            changed.get("setting")->getNumber("revision"));

  // Meeting ids are session-local. A later join must never inherit this trim.
  (void)core.joinZoom(corevideo::rpc::Json::Object{{"displayName", "test"}});
  core.renderDisplayTick();
  EXPECT_TRUE(core.sessionState().get("zoomGuestAvSync")->asArray().empty());
}

// #1460: the meeting mix and the screen-share audio are synthetic Zoom audio
// sources, not guests: a guest lip-sync trim must never key on either.
TEST(JsonRpcServer, ZoomGuestSyncRejectsSyntheticZoomAudioSources) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  for (const char* synthetic : {"zoom-mix", "zoom-share-audio"}) {
    const auto rejected = server.handle(corevideo::rpc::Json::Object{
        {"id", "synthetic-sync"}, {"type", "set-zoom-guest-av-sync-offset"},
        {"payload", corevideo::rpc::Json::Object{{"participantId", synthetic}, {"offsetMs", 30}}}});
    EXPECT_FALSE(rejected.get("ok")->asBool()) << synthetic;
  }
  EXPECT_TRUE(core.sessionState().get("zoomGuestAvSync")->asArray().empty());
}

// A1 regression (owner-reported "Open controls never shows a plugin UI"): the
// shell sends open-vst-editor as a TOP-LEVEL request. handle() used to reject
// it with "Unsupported native media-core command" — and the shell discarded the
// ok:false response, so the defect was a silent no-op. The request must route
// into MediaCore::handleCommand and the resolution failure must surface LOUDLY
// in pluginHost.serve.lastError (never silence).
// (scan-vst-plugins rides the same routing branch; it is not driven end-to-end
// here because a real scan would spawn probe processes from a unit test.)
TEST(JsonRpcServer, TopLevelOpenVstEditorRoutesToMediaCore) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);

  // A non-"vst:" selection fails in openVstPluginEditor BEFORE any scan
  // auto-kick or host spawn — deterministic and thread-free for a unit test.
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "open-editor-1"},
      {"type", "open-vst-editor"},
      {"selection", "gate"},
  });
  EXPECT_EQ(response.getString("id"), "open-editor-1");
  ASSERT_NE(response.get("ok"), nullptr);
  EXPECT_TRUE(response.get("ok")->asBool()) << response.stringify();
  ASSERT_NE(response.get("snapshot"), nullptr);

  const auto* mixSession = response.get("snapshot")->get("audioMixSession");
  ASSERT_NE(mixSession, nullptr);
  const auto* pluginHost = mixSession->get("pluginHost");
  ASSERT_NE(pluginHost, nullptr);
  const auto* serve = pluginHost->get("serve");
  ASSERT_NE(serve, nullptr);
  EXPECT_NE(serve->getString("lastError").find("cannot open controls"), std::string::npos)
      << serve->stringify();
}

// Phase 2 increment 6: the coreMutex hold-duration guardrail must be wired into
// the live server loop — handling a command under coreMutex records a hold at
// the sanctioned "cmd.handle" site (and the render thread at
// "render.display-tick"). This also runs the whole multi-threaded server under
// the native-stub-tsan CI job, exercising the guardrail registry concurrently
// with the render/audio/zoom-pump threads.
TEST(JsonRpcServer, RecordsCoreLockHoldGuardrailStatsForHandledCommands) {
  corevideo::core::LockHoldGuardrail::resetForTest();
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  std::istringstream input(
      "{\"id\":\"p1\",\"type\":\"ping\"}\n"
      "{\"id\":\"s1\",\"type\":\"media-core-sync\",\"elapsedMs\":33}\n");
  std::ostringstream output;

  server.run(input, output);

  const auto stats = corevideo::core::LockHoldGuardrail::statsForSite("cmd.handle");
  EXPECT_GE(stats.holds, 2u);
  // No hard assertion on overBudget: the budget is telemetry (rate-capped
  // warnings), never a test failure — especially under TSan's slowdown.
}

// Under a command backlog the loop coalesces stale media-core-sync batches
// (skips the expensive apply for a sync that already has a newer one queued) so
// it reaches level-triggered control commands like stop-recording promptly. The
// non-negotiable invariant coalescing must never break: EVERY request still gets
// exactly one response echoing its id (a dropped response = a bridge timeout).
TEST(JsonRpcServer, CoalescedSyncBacklogStillAnswersEveryRequest) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);

  // A burst of syncs (distinct ids) so several are queued at once — that is when
  // coalescing may fire. Whether or not it does, all must be answered.
  std::string in;
  const int kSyncs = 24;
  for (int i = 0; i < kSyncs; ++i) {
    in += "{\"id\":\"sync-" + std::to_string(i) +
          "\",\"type\":\"media-core-sync\",\"elapsedMs\":33}\n";
  }
  std::istringstream input(in);
  std::ostringstream output;

  server.run(input, output);

  // Every sync-<i> id must appear at least once in the responses.
  const std::string out = output.str();
  for (int i = 0; i < kSyncs; ++i) {
    const std::string needle = "\"sync-" + std::to_string(i) + "\"";
    EXPECT_NE(out.find(needle), std::string::npos)
        << "no response for sync-" << i << " (coalescing dropped a request)";
  }
}

// Last-writer-wins after coalescing: the NEWEST sync is never coalesced (nothing
// is queued behind it), so its control command is fully applied even when every
// earlier sync in the burst was skipped. Here a burst of "not recording" syncs is
// followed by a final "start recording" sync; its response must show recording
// active — proving the newest control state takes effect through the backlog.
TEST(JsonRpcServer, CoalescedSyncAppliesNewestControlState) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);

  auto stopSync = [](const std::string& id) {
    return "{\"id\":\"" + id +
           "\",\"type\":\"media-core-sync\",\"elapsedMs\":33,\"commands\":["
           "{\"type\":\"stop-recording-session\",\"reason\":\"idle\"}]}\n";
  };
  const std::string startSync =
      "{\"id\":\"s-start\",\"type\":\"media-core-sync\",\"elapsedMs\":33,\"commands\":["
      "{\"type\":\"set-recording-targets\",\"targetFolder\":\"rec\",\"filenamePrefix\":\"show\","
      "\"format\":\"mp4\",\"quality\":\"medium\"},"
      "{\"type\":\"start-recording-session\",\"sessionId\":\"show-program\",\"targetFolder\":\"rec\","
      "\"filenamePrefix\":\"show\",\"format\":\"mp4\",\"quality\":\"medium\"}]}\n";

  std::string in;
  for (int i = 0; i < 12; ++i) {
    in += stopSync("s" + std::to_string(i));
  }
  in += startSync;  // newest sync: never coalesced, must take effect
  std::istringstream input(in);
  std::ostringstream output;

  server.run(input, output);

  // Read the final start sync's OWN response and confirm recording is active.
  const std::string out = output.str();
  const auto pos = out.rfind("\"s-start\"");
  ASSERT_NE(pos, std::string::npos);
  const auto lineStart = out.rfind('\n', pos);
  const auto lineEnd = out.find('\n', pos);
  const std::string line = out.substr(
      lineStart == std::string::npos ? 0 : lineStart + 1,
      (lineEnd == std::string::npos ? out.size() : lineEnd) -
          (lineStart == std::string::npos ? 0 : lineStart + 1));
  std::string error;
  auto response = corevideo::rpc::Json::parse(line, &error);
  ASSERT_TRUE(response.has_value()) << error << " line=" << line;
  const auto* snapshot = response->get("snapshot");
  ASSERT_NE(snapshot, nullptr);
  const auto* recording = snapshot->get("recording");
  ASSERT_NE(recording, nullptr) << "newest start-recording sync was not applied";
  const auto* active = recording->get("active");
  ASSERT_NE(active, nullptr);
  EXPECT_TRUE(active->asBool());
}

TEST(CommandMailbox, BoundsBytesAndReservesStopCapacity) {
  using namespace corevideo::rpc;
  CommandMailbox mailbox(4, 1024, 1);
  std::optional<Json> replaced;
  const auto push = [&](Json request, std::size_t bytes = 100) {
    return mailbox.push({std::move(request), bytes, std::chrono::steady_clock::now()}, replaced);
  };
  for (int i = 0; i < 3; ++i) EXPECT_EQ(push(Json::Object{{"type", "ping"}}), CommandMailbox::Result::accepted);
  EXPECT_EQ(push(Json::Object{{"type", "ping"}}), CommandMailbox::Result::overloaded);
  EXPECT_EQ(push(Json::Object{{"type", "zoom-leave"}}), CommandMailbox::Result::accepted);
  EXPECT_EQ(mailbox.size(), 4u);
  EXPECT_EQ(mailbox.bytes(), 400u);
  EXPECT_EQ(push(Json::Object{{"type", "zoom-leave"}}), CommandMailbox::Result::overloaded);
  mailbox.pop(); mailbox.pop(); mailbox.pop(); mailbox.pop();
  EXPECT_EQ(mailbox.bytes(), 0u);
  EXPECT_EQ(push(Json::Object{{"type", "ping"}}, 1000), CommandMailbox::Result::overloaded);
  EXPECT_EQ(push(Json::Object{{"type", "zoom-leave"}}, 1000), CommandMailbox::Result::accepted);
}

TEST(CommandMailbox, CoalescingRequiresExplicitStateAndNeverDropsEmbeddedActions) {
  using namespace corevideo::rpc;
  CommandMailbox mailbox;
  std::optional<Json> replaced;
  auto state = [](const char* id, const char* command = "load-scene-graph") -> Json {
    return Json::Object{{"id", id}, {"type", "media-core-sync"}, {"replaceableFullState", true},
        {"coalescingKey", "production"}, {"commands", Json::Array{Json::Object{{"type", command}}}}};
  };
  const auto push = [&](Json request) { return mailbox.push({request, 100, std::chrono::steady_clock::now()}, replaced); };
  EXPECT_EQ(push(state("old")), CommandMailbox::Result::accepted);
  EXPECT_EQ(push(state("new")), CommandMailbox::Result::superseded);
  ASSERT_TRUE(replaced);
  EXPECT_EQ(replaced->getString("id"), "old");
  EXPECT_EQ(mailbox.size(), 1u);
  EXPECT_EQ(mailbox.bytes(), 100u);
  EXPECT_EQ(push(state("take", "start-program-output")), CommandMailbox::Result::accepted);
  EXPECT_EQ(push(state("after")), CommandMailbox::Result::accepted);
  EXPECT_EQ(mailbox.size(), 3u);
  EXPECT_FALSE(CommandMailbox::replaceable(Json::Object{{"type", "ping"}, {"label", "media-core-sync"}}));
  EXPECT_FALSE(CommandMailbox::replaceable(Json::Object{{"type", "media-core-sync"}, {"commands", Json::Array{}}}));
  EXPECT_FALSE(CommandMailbox::replaceable(state("unknown", "future-command")));
}

TEST(JsonRpcServer, ProtocolVersionIsAdditiveAndRejectsUnsupportedMajor) {
  using namespace corevideo::rpc;
  corevideo::core::MediaCore core;
  JsonRpcServer server(core);
  const auto handshake = server.handshake();
  ASSERT_NE(handshake.get("protocolVersion"), nullptr);
  EXPECT_EQ(handshake.get("protocolVersion")->getNumber("major"), 1);
  EXPECT_FALSE(handshake.getString("processEpoch").empty());
  EXPECT_TRUE(server.handle(Json::Object{{"id", "old"}, {"type", "ping"}}).get("ok")->asBool());
  const auto response = server.handle(Json::Object{{"id", "new"}, {"type", "ping"},
      {"protocolVersion", Json::Object{{"major", 2}, {"minor", 0}}}});
  EXPECT_FALSE(response.get("ok")->asBool());
  EXPECT_NE(response.stringify().find("incompatible-protocol"), std::string::npos);
}

TEST(JsonRpcServer, DelayedJoinDoesNotBlockCommandsAndCancellationAnswersOriginalId) {
  using namespace corevideo::rpc;
  corevideo::core::MediaCore core;
  JsonRpcServer server(core, [](const Json&, const std::function<bool()>& cancelled) -> Json {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!cancelled() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Json::Object{{"meetingState", "in_meeting"}}; // late success must be discarded
  });
  std::istringstream input(
      "{\"id\":\"join\",\"type\":\"zoom-join\",\"payload\":{}}\n"
      "{\"id\":\"ping\",\"type\":\"ping\"}\n"
      "{\"id\":\"leave\",\"type\":\"zoom-leave\"}\n");
  std::ostringstream output;
  const auto start = std::chrono::steady_clock::now();
  server.run(input, output);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
  const auto text = output.str();
  EXPECT_NE(text.find("\"id\":\"ping\""), std::string::npos);
  EXPECT_NE(text.find("operation-cancelled"), std::string::npos);
  EXPECT_EQ(text.find("in_meeting"), std::string::npos);
}

TEST(JsonRpcServer, AsyncJoinAcknowledgesOnceAndPublishesIdentifiedCompletion) {
  using namespace corevideo::rpc;
  corevideo::core::MediaCore core;
  JsonRpcServer server(core, [](const Json&, const std::function<bool()>& cancelled) -> Json {
    while (!cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return Json::Object{{"meetingState", "in_meeting"}};
  });
  std::istringstream input("{\"id\":\"join\",\"type\":\"zoom-join\",\"asyncOperation\":true,\"payload\":{}}\n");
  std::ostringstream output;
  server.run(input, output);
  std::istringstream lines(output.str());
  std::string line, operationId;
  int acknowledgements = 0, completions = 0;
  while (std::getline(lines, line)) {
    const auto message = Json::parse(line);
    ASSERT_TRUE(message.has_value());
    if (message->getString("id") == "join") {
      ++acknowledgements;
      ASSERT_NE(message->get("operation"), nullptr);
      operationId = message->get("operation")->getString("operationId");
      EXPECT_EQ(message->get("operation")->getString("state"), "accepted");
    }
    if (message->getString("type") == "operation-completed") {
      ++completions;
      ASSERT_NE(message->get("operation"), nullptr);
      EXPECT_EQ(message->get("operation")->getString("operationId"), operationId);
      EXPECT_EQ(message->get("operation")->getString("state"), "cancelled");
      EXPECT_EQ(message->get("operation")->getString("processEpoch"), server.handshake().getString("processEpoch"));
    }
  }
  EXPECT_EQ(acknowledgements, 1);
  EXPECT_EQ(completions, 1);
}

#if !COREVIDEO_STUB
// #741: a real core with no Zoom engine refuses Join instead of serving a stub meeting.
TEST(JsonRpcServer, ARealCoreWithNoZoomEngineRefusesJoin) {
  corevideo::core::MediaCore mediaCore;
  if (mediaCore.zoomEngineConfigured()) {
    std::fprintf(stderr, "[zoom-engine] SKIPPED ARealCoreWithNoZoomEngineRefusesJoin (COREVIDEO_ZOOM_ENGINE_PATH is set)\n");
    return;
  }
  corevideo::rpc::JsonRpcServer server(mediaCore);
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "join-1"},
      {"type", "zoom-join"},
      {"payload", corevideo::rpc::Json::Object{{"meetingNumber", "123"}}},
  });
  EXPECT_FALSE(response.get("ok")->asBool());
  EXPECT_EQ(response.get("error")->getString("code"), "zoom-engine-not-configured");
  const auto state = mediaCore.sessionState();
  EXPECT_EQ(state.getString("meetingState"), "idle");
  EXPECT_TRUE(state.get("participants")->asArray().empty());
  EXPECT_EQ(state.get("zoom")->get("readiness")->getString("status"), "blocked");
  EXPECT_EQ(state.get("zoom")->get("readiness")->getString("mode"), "no-engine");
}

TEST(JsonRpcServer, ARealCoreIgnoresTheBreakoutSimulator) {
  corevideo::core::MediaCore mediaCore;
  corevideo::rpc::JsonRpcServer server(mediaCore);
  const auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "sync-1"},
      {"type", "media-core-sync"},
      {"elapsedMs", 10},
      {"commands", corevideo::rpc::Json::Array{corevideo::rpc::Json::Object{
          {"type", "simulate-breakout-room-change"}, {"breakoutRoomId", "room-7"}, {"breakoutRoomName", "Room 7"}}}},
  });
  EXPECT_EQ(mediaCore.sessionState().getString("breakoutRoomId"), "main");
}
#endif

TEST(GradePreviewRpc, StubRoundTripsSmallAckAndExplicitUnavailableWithoutRendering) {
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  corevideo::rpc::JsonRpcServer server(core);
  const auto apply=server.handle(corevideo::rpc::Json::Object{{"id","apply"},{"type","set-source-grade"},
      {"sourceId","speaker-1"},{"sourceEpoch",0},{"expectedRevision",0},{"grade",corevideo::rpc::Json::Object{{"lut","none"}}}});
  EXPECT_TRUE(apply.get("ok")->asBool());EXPECT_FALSE(apply.get("accepted")->asBool());
  EXPECT_EQ(apply.getString("reason"),"native-source-grade-not-built");
  auto response = server.handle(corevideo::rpc::Json::Object{
      {"id", "grade"}, {"type", "set-grade-preview"}, {"instanceId", "editor"},
      {"sourceId", "speaker-1"}, {"revision", 1}, {"grade", corevideo::rpc::Json::Object{{"lut", "warm-film"}}}});
  EXPECT_TRUE(response.get("ok")->asBool());
  auto events = core.drainGradePreviewEvents(); ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getString("status"), "unavailable");
  EXPECT_EQ(events[0].getString("reason"), "native-grade-preview-not-built");
}

TEST(GradePreviewRpc, ValidPressureIsOverloadedAndCannotMaskLaterInvalidIdentity) {
  using namespace corevideo;
  core::MediaCore core(modules::createStubModules()); rpc::JsonRpcServer server(core);
  const auto request = [](int revision) {
    return rpc::Json::Object{{"id", "grade"}, {"type", "set-grade-preview"},
        {"instanceId", "editor"}, {"sourceId", "speaker-1"}, {"revision", revision}};
  };
  for (int i = 0; i < 16; ++i) EXPECT_TRUE(server.handle(request(i)).get("ok")->asBool());
  auto overloaded = server.handle(request(16));
  EXPECT_FALSE(overloaded.get("ok")->asBool());
  EXPECT_EQ(overloaded.get("error")->getString("code"), "grade-preview-overloaded");
  auto invalid = request(17); invalid["instanceId"] = "";
  auto rejected = server.handle(invalid);
  EXPECT_FALSE(rejected.get("ok")->asBool()); EXPECT_EQ(rejected.get("error")->getString("code"), "protocol-error");
  const auto snapshot = core.sessionState();
  EXPECT_GT(snapshot.get("gradePreview")->getNumber("eventsRefused"), 0);
  EXPECT_GT(snapshot.get("gradePreview")->getNumber("eventOwnedByteBound"), 0);
  (void)core.drainGradePreviewEvents();
  EXPECT_TRUE(server.handle(request(16)).get("ok")->asBool());
}

// #1048 C1/C2: with a Zoom engine configured, the command lane runs
// zoom-media-spine-sync's engine half (ZoomEngineRuntime::syncSpine) and the
// whole of zoom-snapshot with coreMutex RELEASED. The loop gates both commands
// with ForbidEngineMutexScope("cmd.handle"), so any engine mutex acquisition
// left under coreMutex is counted. Command order is preserved: the spine's
// engine half lands before the next command is handled.
namespace {
void setServerTestEnv(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value ? value : "");
#else
  if (value) setenv(name, value, 1); else unsetenv(name);
#endif
}
}  // namespace

TEST(JsonRpcServer, WaitingRoomJoinReturnsRunningOrCompletesAsyncOnAdmission) {
  using namespace corevideo::rpc;
  using namespace corevideo::modules;
  // Keep stdin open until the reply is written. EOF cancels an active join.
  struct Input : std::stringbuf {
    Input(std::string line, std::latch& reply) : std::stringbuf(std::move(line)), reply(reply) {}
    std::latch& reply;
    int_type underflow() override {
      (void)waitForLatch(reply, std::chrono::seconds(5));
      return traits_type::eof();
    }
  };
  struct Output : std::stringbuf {
    std::string terminal;
    std::latch reply{1};
    std::streamsize xsputn(const char* data, std::streamsize n) override {
      auto written = std::stringbuf::xsputn(data, n);
      if (!reply.try_wait() && std::string_view(data, n).find(terminal) != std::string_view::npos)
        reply.count_down();
      return written;
    }
  };
  for (bool async : {false, true}) {
    setServerTestEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
    corevideo::core::MediaCore core(corevideo::modules::createStubModules());
    setServerTestEnv("COREVIDEO_ZOOM_ENGINE_PATH", nullptr);
    auto* runtime = core.zoomEngineRuntimeForTest();
    JsonRpcServer server(core, [&](const Json&, const std::function<bool()>&) -> Json {
      runtime->applyEngineEventForTest({ZoomEngineEventKind::WaitingRoom});
      auto waiting = runtime->snapshot();
      if (async) runtime->applyEngineEventForTest({ZoomEngineEventKind::Joined});
      return waiting;
    });
    Output buffer;
    buffer.terminal = async ? "\"type\":\"operation-completed\"" : "\"id\":\"join\"";
    Input command(Json(Json::Object{{"id", "join"}, {"type", "zoom-join"},
        {"payload", Json::Object{}}, {"asyncOperation", async}}).stringify() + "\n", buffer.reply);
    std::istream input(&command);
    std::ostream output(&buffer);
    server.run(input, output);
    std::istringstream lines(buffer.str());
    std::string line, operationId;
    int replies = 0, completions = 0;
    while (std::getline(lines, line)) {
      auto message = Json::parse(line).value();
      if (message.getString("id") == "join") {
        ++replies;
        operationId = message.get("operation")->getString("operationId");
        EXPECT_EQ(message.get("operation")->getString("state"), async ? "accepted" : "running");
        if (!async) EXPECT_EQ(message.get("snapshot")->getString("meetingState"), "waiting_room");
      }
      if (message.getString("type") == "operation-completed") {
        ++completions;
        EXPECT_EQ(message.get("operation")->getString("operationId"), operationId);
        EXPECT_EQ(message.get("operation")->getString("state"), "completed");
        EXPECT_EQ(message.get("result")->get("snapshot")->getString("meetingState"), "in_meeting");
      }
    }
    EXPECT_EQ(replies, 1);
    EXPECT_EQ(completions, async ? 1 : 0);
  }
}

TEST(JsonRpcServer, SessionAndHealthUseOneZoomRosterPerResponse) {
  using corevideo::core::SnapshotProjection;
  using corevideo::modules::EngineMutexGuardrail;
  using corevideo::rpc::Json;
  setServerTestEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  setServerTestEnv("COREVIDEO_ZOOM_ENGINE_PATH", nullptr);
  ASSERT_TRUE(core.zoomEngineConfigured());
  const auto event = corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":1,"name":"Host"},{"id":2,"name":"Guest"}]})");
  ASSERT_TRUE(event);
  core.zoomEngineRuntimeForTest()->applyEngineEventForTest(*event);

  struct ObservedProjection {
    SnapshotProjection kind;
    std::uint64_t engineAcquisitions;
    Json response;
  };
  std::vector<ObservedProjection> assembled;
  const auto guardBefore = EngineMutexGuardrail::forbiddenAcquisitions().load();
  corevideo::rpc::JsonRpcServer server(core, {}, [&](const corevideo::core::CoreStateCapture& capture,
      SnapshotProjection kind) {
    const auto before = EngineMutexGuardrail::threadAcquisitions();
    auto result = capture.assemble(kind);
    assembled.push_back({kind, EngineMutexGuardrail::threadAcquisitions() - before, result});
    return result;
  });
  std::istringstream input(
      R"({"id":1,"type":"snapshot"})" "\n"
      R"({"id":2,"type":"get-output-session"})" "\n"
      R"({"id":3,"type":"get-output-health"})" "\n"
      R"({"id":4,"type":"media-core-sync","commands":[]})" "\n");
  std::ostringstream output;
  server.run(input, output);

  ASSERT_EQ(assembled.size(), 4u) << output.str();
  EXPECT_EQ(assembled[0].kind, SnapshotProjection::Session);
  EXPECT_EQ(assembled[1].kind, SnapshotProjection::Session);
  EXPECT_EQ(assembled[2].kind, SnapshotProjection::Health);
  EXPECT_EQ(assembled[3].kind, SnapshotProjection::Session);
  for (const auto& projection : assembled) {
    const bool isSession = projection.kind == SnapshotProjection::Session;
    // Session also reads the independent subscription churn diagnostic.
    EXPECT_EQ(projection.engineAcquisitions, isSession ? 2u : 1u)
        << "engine mutex acquisitions: " << projection.engineAcquisitions;
    const auto* zoom = projection.response.get("zoom");
    const auto* evidence = zoom ? zoom->get("evidence") : nullptr;
    ASSERT_TRUE(evidence);
    EXPECT_EQ(evidence->getNumber("participantCount"), 2);
    if (isSession) {
      const auto* participants = projection.response.get("participants");
      ASSERT_TRUE(participants && participants->isArray());
      EXPECT_EQ(participants->asArray().size(), 2u);
      EXPECT_EQ(projection.response.getNumber("rosterRevision"), 1);
      const auto* health = projection.response.get("health");
      const auto* healthZoom = health ? health->get("zoom") : nullptr;
      ASSERT_TRUE(healthZoom);
      EXPECT_EQ(healthZoom->stringify(), zoom->stringify());
      const auto* realtime = projection.response.get("realtimeEvidence");
      ASSERT_TRUE(realtime);
      EXPECT_EQ(realtime->getNumber("zoomEngineForbiddenAcquisitions", -1), static_cast<double>(guardBefore));
    }
  }
  EXPECT_EQ(EngineMutexGuardrail::forbiddenAcquisitions().load(), guardBefore);
}

TEST(JsonRpcServer, SpineSyncAndZoomSnapshotRunTheirEngineWorkWithoutCoreMutex) {
  using corevideo::rpc::Json;
  setServerTestEnv("COREVIDEO_ZOOM_ENGINE_PATH", "C:/fake/corevideo-zoom-engine.exe");
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  setServerTestEnv("COREVIDEO_ZOOM_ENGINE_PATH", nullptr);
  ASSERT_TRUE(core.zoomEngineConfigured());
  auto* runtime = core.zoomEngineRuntimeForTest();
  runtime->applyEngineEventForTest(*corevideo::modules::parseZoomEngineEvent(
      R"({"cmd":"participants","meeting_generation":1,"roster_revision":1,"participants":[{"id":1,"name":"Host"},{"id":2,"name":"Guest"}]})"));

  Json::Array tiles;
  for (int i = 0; i < 2; ++i)
    tiles.emplace_back(Json::Object{{"sourceId", "zoom:" + std::to_string(i + 1)}, {"kind", "participant"},
        {"participantId", std::to_string(i + 1)}, {"slot", i}, {"label", "Tile"}});
  const Json spine = Json::Object{{"id", "spine"}, {"type", "zoom-media-spine-sync"}, {"elapsedMs", 33},
      {"payload", Json::Object{
          {"multiview", Json::Object{{"canvasWidth", 1920}, {"canvasHeight", 1080}, {"sources", tiles}}},
          {"subscriptions", Json::Array{}},
          {"directorExcludedParticipantIds", Json::Array{std::string("2")}}}}};
  std::istringstream input(spine.stringify() + "\n" +
                           R"({"id":"zsnap","type":"zoom-snapshot"})" "\n");
  std::ostringstream output;

  const auto guardBefore = corevideo::modules::EngineMutexGuardrail::forbiddenAcquisitions().load();
  {
    corevideo::rpc::JsonRpcServer server(core);
    server.run(input, output);
  }
  EXPECT_EQ(corevideo::modules::EngineMutexGuardrail::forbiddenAcquisitions().load(), guardBefore)
      << "zoom-media-spine-sync / zoom-snapshot took the Zoom engine mutex under coreMutex";

  std::map<std::string, Json> responses;
  std::istringstream lines(output.str());
  std::string line;
  while (std::getline(lines, line)) {
    auto parsed = Json::parse(line);
    if (parsed && parsed->get("id") && parsed->get("id")->isString())
      responses.emplace(parsed->getString("id"), *parsed);
  }
  ASSERT_EQ(responses.count("spine"), 1u);
  ASSERT_EQ(responses.count("zsnap"), 1u);
  const auto& spineResponse = responses["spine"];
  EXPECT_TRUE(spineResponse.get("ok")->asBool()) << spineResponse.stringify();
  EXPECT_EQ(spineResponse.getString("type"), "zoom-media-spine-sync");
  ASSERT_NE(spineResponse.get("spineSnapshot"), nullptr);
  EXPECT_TRUE(spineResponse.get("spineSnapshot")->isObject()) << "the engine half must still answer";
  ASSERT_NE(spineResponse.get("zoom"), nullptr);
  EXPECT_TRUE(spineResponse.get("zoom")->isObject());

  // The core half (multiview layout) still applied under coreMutex.
  const auto session = core.sessionState();
  ASSERT_NE(session.get("multiviewer"), nullptr);
  EXPECT_EQ(session.get("multiviewer")->getNumber("sourceCount"), 2);

  // Ordering: the snapshot requested AFTER the spine sync sees its exclusion.
  const auto& snapshotResponse = responses["zsnap"];
  EXPECT_TRUE(snapshotResponse.get("ok")->asBool());
  const auto* participants = snapshotResponse.get("snapshot") ? snapshotResponse.get("snapshot")->get("participants") : nullptr;
  ASSERT_TRUE(participants && participants->isArray()) << snapshotResponse.stringify();
  bool sawExcluded = false;
  for (const auto& participant : participants->asArray()) {
    if (participant.getString("userId") == "2") sawExcluded = participant.get("directorExcluded") &&
                                                                  participant.get("directorExcluded")->asBool();
  }
  EXPECT_TRUE(sawExcluded) << "the spine's engine half must land before the next command: "
                           << snapshotResponse.stringify();

  // The gate is live: handle() called directly (tests/direct callers) still does
  // both halves inline, and an engine call inside the forbidden scope counts.
  {
    corevideo::modules::ForbidEngineMutexScope forbidden("test.cmd.handle");
    corevideo::rpc::JsonRpcServer direct(core);
    (void)direct.handle(Json::Object{{"id", "z2"}, {"type", "zoom-snapshot"}});
  }
  EXPECT_GT(corevideo::modules::EngineMutexGuardrail::forbiddenAcquisitions().load(), guardBefore);
}

TEST(JsonRpcServer, TerminalShutdownStopsProgramDeliveryBeforeWriterRetirement) {
  class ShutdownCompositor final : public corevideo::modules::ICompositor {
   public:
    std::atomic<bool> stopped{false}, renderedAfterStop{false}, rendering{false};
    bool stoppedDuringRender = false;
    std::string rendererName() const override { return "shutdown-observer"; }
    corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan&,
        const std::vector<corevideo::modules::VideoFrame>&) override {
      rendering = true;
      if (stopped) renderedAfterStop = true;
      rendering = false;
      return {};
    }
    void stopProgramDelivery() override {
      stoppedDuringRender = rendering.load();
      stopped = true;
    }
  };
  auto modules = corevideo::modules::createStubModules();
  auto compositor = std::make_unique<ShutdownCompositor>();
  auto* observer = compositor.get();
  modules.compositor = std::move(compositor);
  corevideo::core::MediaCore core(std::move(modules));
  bool writerStopped = false, deliveryStoppedBeforeWriter = false;
  corevideo::rpc::JsonRpcServer::WriterWaitTestHooks hooks;
  hooks.stop = [&](bool published) {
    if (!published) { writerStopped = true; deliveryStoppedBeforeWriter = observer->stopped; }
  };
  corevideo::rpc::JsonRpcServer server(core, {}, {}, {}, hooks);
  std::istringstream input("{\"id\":\"shutdown\",\"type\":\"get-output-health\"}\n");
  std::ostringstream output;
  server.run(input, output);
  EXPECT_TRUE(writerStopped);
  EXPECT_TRUE(deliveryStoppedBeforeWriter);
  EXPECT_TRUE(observer->stopped.load());
  EXPECT_FALSE(observer->stoppedDuringRender);
  EXPECT_FALSE(observer->renderedAfterStop.load());
}

// Graphics operate P2 Task 12: row thumbnail pixels ride their own request,
// answered without coreMutex and without a response-assembly slot, so a
// thumbnail fetch never queues behind (or ahead of) an operator's command
// for the core lock. The snapshot carries only thumbnail metadata.
TEST(JsonRpcServer, ThumbnailFetchIsAnsweredWithoutCoreMutexOrAResponseAssemblySlot) {
  struct Recorder : std::stringbuf {
    std::mutex mutex; std::condition_variable changed; std::string text;
    std::streamsize xsputn(const char* data, std::streamsize count) override {
      { std::lock_guard lock(mutex); text.append(data, static_cast<size_t>(count)); }
      changed.notify_all();
      return count;
    }
    int overflow(int ch) override {
      if (ch != EOF) { const char c = static_cast<char>(ch); xsputn(&c, 1); }
      return ch;
    }
    bool waitFor(const std::string& needle) {
      std::unique_lock lock(mutex);
      return changed.wait_for(lock, std::chrono::seconds(30), [&] { return text.find(needle) != std::string::npos; });
    }
    std::string all() { std::lock_guard lock(mutex); return text; }
  } buffer;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  std::latch entered{1}, release{1};
  std::atomic<int> assemblies{0};
  corevideo::rpc::JsonRpcServer server(core, {}, [&](const corevideo::core::CoreStateCapture& capture,
      corevideo::core::SnapshotProjection kind) {
    if (++assemblies == 1) { entered.count_down(); release.wait(); }
    return capture.assemble(kind);
  });
  std::istringstream input(
      "{\"id\":1,\"type\":\"snapshot\"}\n"
      "{\"id\":2,\"type\":\"snapshot\"}\n"
      "{\"id\":3,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":[\"abc123\"]}\n"
      "{\"id\":4,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":[]}\n"
      "{\"id\":5,\"type\":\"snapshot\"}\n");
  std::ostream output(&buffer);
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  if (!waitForLatch(entered)) { release.count_down(); run.get(); ASSERT_TRUE(false) << "response assembly was never reached"; }
  // Snapshot 1 is stalled in assembly and snapshot 2 holds the pending slot:
  // a command that needed a slot (or coreMutex after one) would wait here.
  const bool answered = buffer.waitFor("\"id\":4");
  const auto beforeRelease = buffer.all();
  release.count_down();
  run.get();
  ASSERT_TRUE(answered) << "a thumbnail fetch waited behind response assembly";
  EXPECT_EQ(std::string::npos, beforeRelease.find("\"id\":1,")) << beforeRelease;
  std::map<int, corevideo::rpc::Json> responses;
  std::istringstream lines(buffer.all()); std::string line;
  while (std::getline(lines, line)) {
    auto parsed = corevideo::rpc::Json::parse(line);
    if (parsed && parsed->get("id") && parsed->get("id")->isNumber())
      responses.emplace(static_cast<int>(parsed->getNumber("id")), *parsed);
  }
  ASSERT_EQ(5u, responses.size());
  const auto& fetched = responses[3];
  EXPECT_TRUE(fetched.get("ok")->asBool());
  EXPECT_EQ("graphics-template-thumbnail-fetch", fetched.getString("type"));
  ASSERT_NE(nullptr, fetched.get("thumbnails"));
  EXPECT_TRUE(fetched.get("thumbnails")->asArray().empty());
  ASSERT_NE(nullptr, fetched.get("missing"));
  ASSERT_EQ(1u, fetched.get("missing")->asArray().size());
  EXPECT_EQ("abc123", fetched.get("missing")->asArray().front().asString());
  EXPECT_EQ(nullptr, fetched.get("snapshot")) << "a fetch reply carries no snapshot";
  const auto& refused = responses[4];
  EXPECT_FALSE(refused.get("ok")->asBool());
  EXPECT_EQ("invalid-thumbnail-fetch", refused.get("error")->getString("code"));
}

TEST(JsonRpcServer, ThumbnailFetchRefusesMalformedOrTooManyKeys) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto code = [&](const std::string& request) {
    const auto reply = server.handle(*corevideo::rpc::Json::parse(request));
    return reply.get("ok")->asBool() ? std::string("ok") : reply.get("error")->getString("code");
  };
  std::string sixteen = "[", seventeen;
  for (int i = 0; i < 16; ++i) sixteen += (i ? ",\"k" : "\"k") + std::to_string(i) + "\"";
  seventeen = sixteen + ",\"k16\"]"; sixteen += "]";
  EXPECT_EQ("ok", code("{\"id\":1,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":" + sixteen + "}"));
  EXPECT_EQ("invalid-thumbnail-fetch", code("{\"id\":2,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":" + seventeen + "}"));
  EXPECT_EQ("invalid-thumbnail-fetch", code("{\"id\":3,\"type\":\"graphics-template-thumbnail-fetch\"}"));
  EXPECT_EQ("invalid-thumbnail-fetch", code("{\"id\":4,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":[1]}"));
  EXPECT_EQ("invalid-thumbnail-fetch", code("{\"id\":5,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":[\"\"]}"));
  EXPECT_EQ("invalid-thumbnail-fetch", code("{\"id\":6,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":[\"" + std::string(129, 'a') + "\"]}"));
  EXPECT_EQ("invalid-thumbnail-fetch", code("{\"id\":7,\"type\":\"graphics-template-thumbnail-fetch\",\"keys\":[\"a b\"]}"));
}

// Finish task F.0: the template catalog leaves every reply. A shell opts in at
// the handshake ("graphicsCatalog":"fetch"); from then on every snapshot names
// templatesRevision and a summary per row, and the full rows come from
// graphics-template-catalog-fetch, answered without coreMutex and without a
// response-assembly slot, like the thumbnail fetch. A shell that does not opt in
// (the Mac shell) keeps the full catalog in every snapshot.
TEST(JsonRpcServer, HandshakeOptInSwapsTheSnapshotCatalogForASummary) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto graphics = [&] {
    const auto reply = server.handle(corevideo::rpc::Json::Object{{"id", "sync"}, {"type", "media-core-sync"}, {"commands", corevideo::rpc::Json::Array{}}});
    EXPECT_TRUE(reply.get("ok")->asBool());
    return *reply.get("snapshot")->get("graphics");
  };
  const auto before = graphics();
  ASSERT_FALSE(before.get("templates")->asArray().empty());
  EXPECT_EQ(nullptr, before.get("templatesByFetch"));
  ASSERT_NE(nullptr, before.get("templatesRevision"));
  bool sawFullRow = false;
  for (const auto& row : before.get("templates")->asArray()) sawFullRow |= row.get("layers") != nullptr;
  EXPECT_TRUE(sawFullRow) << "a shell that never opted in keeps the full catalog";

  const auto plain = server.handle(corevideo::rpc::Json::Object{{"id", "handshake"}, {"type", "handshake"}});
  EXPECT_EQ(nullptr, plain.get("graphicsCatalog"));
  EXPECT_EQ(nullptr, graphics().get("templatesByFetch")) << "a plain handshake does not opt in";

  const auto optIn = server.handle(corevideo::rpc::Json::Object{{"id", "handshake"}, {"type", "handshake"}, {"graphicsCatalog", "fetch"}});
  ASSERT_TRUE(optIn.get("ok")->asBool());
  EXPECT_EQ("fetch", optIn.getString("graphicsCatalog"));
  const auto after = graphics();
  ASSERT_NE(nullptr, after.get("templatesByFetch"));
  EXPECT_TRUE(after.get("templatesByFetch")->asBool());
  EXPECT_EQ(before.get("templates")->asArray().size(), after.get("templates")->asArray().size());
  for (const auto& row : after.get("templates")->asArray()) {
    EXPECT_EQ(nullptr, row.get("layers")) << row.getString("templateId");
    EXPECT_GT(row.getNumber("revision"), 0) << row.getString("templateId");
  }
}

TEST(JsonRpcServer, CompactCatalogOmitsVersionOneOnlyForClientsThatReadTheDefault) {
  using corevideo::rpc::Json;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  // 0: no default; 1: the original convention; 2: the WinUI shell since the packs moved to version 2 (#1420 Task 12);
  // 7: unknown, so no default. The stub catalog is all version 1.
  for (int version : {0, 1, 2, 7, 0}) {
    auto hello = Json::Object{{"id","hello"},{"type","handshake"},{"graphicsCatalog","fetch"}};
    if (version) hello["graphicsCatalogDefaultVersion"] = version;
    const auto reply = server.handle(hello);
    const bool known = version == 1 || version == 2;
    const auto* echo = reply.get("result") ? reply.get("result")->get("graphicsCatalogDefaultVersion") : reply.get("graphicsCatalogDefaultVersion");
    EXPECT_EQ(known, echo != nullptr) << version;
    if (echo) EXPECT_EQ(version, int(echo->asNumber()));
    auto response = server.handle(Json::Object{{"id","sync"},{"type","media-core-sync"},{"commands",Json::Array{}}});
    const auto& rows = response.get("snapshot")->get("graphics")->get("templates")->asArray();
    ASSERT_FALSE(rows.empty());
    for (const auto& row : rows) {
      ASSERT_TRUE(row.get("templateVersion") == nullptr || row.getNumber("templateVersion") == 1) << row.stringify();
      EXPECT_EQ(row.get("templateVersion") == nullptr, version == 1) << version << ": " << row.stringify();
    }
  }
}
TEST(JsonRpcServer, TemplateCatalogFetchIsAnsweredWithoutCoreMutexOrAResponseAssemblySlot) {
  struct Recorder : std::stringbuf {
    std::mutex mutex; std::condition_variable changed; std::string text;
    std::streamsize xsputn(const char* data, std::streamsize count) override {
      { std::lock_guard lock(mutex); text.append(data, static_cast<size_t>(count)); }
      changed.notify_all();
      return count;
    }
    int overflow(int ch) override {
      if (ch != EOF) { const char c = static_cast<char>(ch); xsputn(&c, 1); }
      return ch;
    }
    bool waitFor(const std::string& needle) {
      std::unique_lock lock(mutex);
      return changed.wait_for(lock, std::chrono::seconds(30), [&] { return text.find(needle) != std::string::npos; });
    }
    std::string all() { std::lock_guard lock(mutex); return text; }
  } buffer;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  std::latch entered{1}, release{1};
  std::atomic<int> assemblies{0};
  corevideo::rpc::JsonRpcServer server(core, {}, [&](const corevideo::core::CoreStateCapture& capture,
      corevideo::core::SnapshotProjection kind) {
    if (++assemblies == 1) { entered.count_down(); release.wait(); }
    return capture.assemble(kind);
  });
  std::istringstream input(
      "{\"id\":1,\"type\":\"snapshot\"}\n"
      "{\"id\":2,\"type\":\"snapshot\"}\n"
      "{\"id\":3,\"type\":\"graphics-template-catalog-fetch\",\"templates\":[{\"templateId\":\"broadcast\",\"templateVersion\":1},{\"templateId\":\"nope\",\"templateVersion\":2}]}\n"
      "{\"id\":4,\"type\":\"graphics-template-catalog-fetch\",\"templates\":[]}\n"
      "{\"id\":5,\"type\":\"snapshot\"}\n");
  std::ostream output(&buffer);
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  if (!waitForLatch(entered)) { release.count_down(); run.get(); ASSERT_TRUE(false) << "response assembly was never reached"; }
  const bool answered = buffer.waitFor("\"id\":4");
  const auto beforeRelease = buffer.all();
  release.count_down();
  run.get();
  ASSERT_TRUE(answered) << "a catalog fetch waited behind response assembly";
  EXPECT_EQ(std::string::npos, beforeRelease.find("\"id\":1,")) << beforeRelease;
  std::map<int, corevideo::rpc::Json> responses;
  std::istringstream lines(buffer.all()); std::string line;
  while (std::getline(lines, line)) {
    auto parsed = corevideo::rpc::Json::parse(line);
    if (parsed && parsed->get("id") && parsed->get("id")->isNumber())
      responses.emplace(static_cast<int>(parsed->getNumber("id")), *parsed);
  }
  ASSERT_EQ(5u, responses.size());
  const auto& fetched = responses[3];
  ASSERT_TRUE(fetched.get("ok")->asBool()) << fetched.stringify();
  EXPECT_EQ("graphics-template-catalog-fetch", fetched.getString("type"));
  EXPECT_GT(fetched.getNumber("templatesRevision"), 0);
  ASSERT_NE(nullptr, fetched.get("templates"));
  ASSERT_EQ(1u, fetched.get("templates")->asArray().size());
  const auto& entry = fetched.get("templates")->asArray().front();
  EXPECT_EQ("broadcast", entry.getString("templateId"));
  EXPECT_EQ(1, entry.getNumber("templateVersion"));
  EXPECT_GT(entry.getNumber("revision"), 0);
  EXPECT_EQ("compatibility", entry.get("row")->getString("runtime"));
  ASSERT_EQ(1u, fetched.get("missing")->asArray().size());
  EXPECT_EQ("nope", fetched.get("missing")->asArray().front().getString("templateId"));
  EXPECT_EQ(2, fetched.get("missing")->asArray().front().getNumber("templateVersion"));
  EXPECT_EQ(nullptr, fetched.get("snapshot")) << "a fetch reply carries no snapshot";
  const auto& refused = responses[4];
  EXPECT_FALSE(refused.get("ok")->asBool());
  EXPECT_EQ("invalid-template-catalog-fetch", refused.get("error")->getString("code"));
}

TEST(JsonRpcServer, TemplateCatalogFetchRefusesMalformedOrTooManyKeys) {
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto code = [&](const std::string& request) {
    const auto reply = server.handle(*corevideo::rpc::Json::parse(request));
    return reply.get("ok")->asBool() ? std::string("ok") : reply.get("error")->getString("code");
  };
  const auto key = [](int i) { return "{\"templateId\":\"t" + std::to_string(i) + "\",\"templateVersion\":1}"; };
  std::string sixteen = "[", seventeen;
  for (int i = 0; i < 8; ++i) sixteen += (i ? "," : "") + key(i);
  seventeen = sixteen + "," + key(8) + "]"; sixteen += "]";  // the page is 8 keys
  const std::string type = "{\"id\":1,\"type\":\"graphics-template-catalog-fetch\"";
  EXPECT_EQ("ok", code(type + ",\"templates\":" + sixteen + "}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":" + seventeen + "}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + "}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":[\"broadcast\"]}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":[{\"templateId\":\"\",\"templateVersion\":1}]}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":[{\"templateId\":\"" + std::string(129, 'a') + "\",\"templateVersion\":1}]}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":[{\"templateId\":\"broadcast\"}]}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":[{\"templateId\":\"broadcast\",\"templateVersion\":0}]}"));
  EXPECT_EQ("invalid-template-catalog-fetch", code(type + ",\"templates\":[{\"templateId\":\"broadcast\",\"templateVersion\":1.5}]}"));
}

// Platform phase 2 (contract P2): the trial output watermark is decided at the
// handshake and only there. The stub core has no compositor stage, so it
// answers "unsupported"; turning it off is for good in that core process.
TEST(JsonRpcServer, HandshakeOutputWatermarkTrialEchoesState) {
  using corevideo::rpc::Json;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto reply = server.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  ASSERT_TRUE(reply.get("ok")->asBool()) << reply.stringify();
  EXPECT_EQ("handshake", reply.getString("type"));
  EXPECT_EQ("unsupported", reply.getString("outputWatermark"));
  const auto sync = server.handle(Json::Object{{"id", "sync"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
  const auto* fact = sync.get("snapshot")->get("compositor")->get("outputWatermark");
  ASSERT_NE(nullptr, fact);
  EXPECT_EQ("unsupported", fact->getString("state"));

  corevideo::core::MediaCore plainCore(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer plainServer(plainCore);
  const auto plain = plainServer.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}});
  EXPECT_EQ(nullptr, plain.get("outputWatermark")) << "absent = off, and the reply is unchanged";
  const auto off = plainServer.handle(Json::Object{{"id", "handshake2"}, {"type", "handshake"}, {"outputWatermark", "off"}});
  EXPECT_EQ("off", off.getString("outputWatermark"));
}

TEST(JsonRpcServer, SetOutputWatermarkEnabledTrueIsRefused) {
  using corevideo::rpc::Json;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  server.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}});
  const auto refused = server.handle(Json::Object{{"id", "on"}, {"type", "set-output-watermark"}, {"enabled", true}});
  ASSERT_FALSE(refused.get("ok")->asBool());
  EXPECT_EQ("watermark-only-at-launch", refused.get("error")->getString("code"));
  const auto malformed = server.handle(Json::Object{{"id", "bad"}, {"type", "set-output-watermark"}});
  ASSERT_FALSE(malformed.get("ok")->asBool());
  EXPECT_EQ("protocol-error", malformed.get("error")->getString("code"));
  const auto sync = server.handle(Json::Object{{"id", "sync"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
  EXPECT_EQ("off", sync.get("snapshot")->get("compositor")->get("outputWatermark")->getString("state"));
}

TEST(JsonRpcServer, SetOutputWatermarkFalseTurnsOffForGood) {
  using corevideo::rpc::Json;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  corevideo::rpc::JsonRpcServer server(core);
  const auto hello = server.handle(Json::Object{{"id", "handshake"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  EXPECT_EQ("unsupported", hello.getString("outputWatermark"));
  const auto off = server.handle(Json::Object{{"id", "off"}, {"type", "set-output-watermark"}, {"enabled", false}});
  ASSERT_TRUE(off.get("ok")->asBool()) << off.stringify();
  EXPECT_EQ("set-output-watermark", off.getString("type"));
  EXPECT_EQ("off", off.getString("state"));
  const auto snapshotState = [&] {
    const auto sync = server.handle(Json::Object{{"id", "sync"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
    return sync.get("snapshot")->get("compositor")->get("outputWatermark")->getString("state");
  };
  EXPECT_EQ("off", snapshotState());
  const auto later = server.handle(Json::Object{{"id", "handshake2"}, {"type", "handshake"}, {"outputWatermark", "trial"}});
  // L2 landing I1: asking for the watermark after the launch window closed is refused.
  ASSERT_FALSE(later.get("ok")->asBool()) << later.stringify();
  EXPECT_EQ("watermark-only-at-launch", later.get("error")->getString("code"));
  EXPECT_EQ("off", snapshotState());
  const auto on = server.handle(Json::Object{{"id", "on"}, {"type", "set-output-watermark"}, {"enabled", true}});
  EXPECT_EQ("watermark-only-at-launch", on.get("error")->getString("code"));
}
