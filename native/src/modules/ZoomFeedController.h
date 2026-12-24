#pragma once

// The Zoom feed (#1538 phase 2, docs/reference/zoom-feed.md): a second CVP Zoom
// engine that joins meeting B as a guest (or a second Zoom account), sends
// Program and a return bus, and brings B's sound back as the `zoom-feed` source.
//
// The controller owns the feed's own ZoomEngineRuntime (role Feed: its own
// corevideo-zoom-engine process, IPC token, pipes and SHM names) and its own
// worker thread. Nothing here shares a lock, a thread or a process with the main
// meeting's runtime, so a feed engine that crashes, hangs or exits can only turn
// the feed's own state to "error".
//
// Threading: join()/leave()/state() never take coreMutex and never block on the
// engine (the worker does the blocking join). publishedState(), live() and
// returnBusId() read a copy under the controller's own small mutex and are safe
// under coreMutex.

#include "modules/Interfaces.h"
#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomFeedOutbound.h"
#include "rpc/Json.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <chrono>

namespace corevideo::modules {

class ZoomFeedController {
 public:
  using RuntimeFactory = std::function<std::unique_ptr<ZoomEngineRuntime>()>;

  // `makeRuntime` builds the feed runtime on first join (tests pass one whose
  // process client is a fake). `refreshIntervalMs` paces the worker's state poll.
  explicit ZoomFeedController(RuntimeFactory makeRuntime, int refreshIntervalMs = 250);
  ~ZoomFeedController();

  ZoomFeedController(const ZoomFeedController&) = delete;
  ZoomFeedController& operator=(const ZoomFeedController&) = delete;

  // Validates the request synchronously ({ok:false, error} and no state change
  // when invalid), then hands the join to the worker. Returns {ok, zoomFeed}.
  // Payload: meetingUrl | meetingNumber, passcode?, displayName, returnBusId
  // ("ret-1".."ret-4", default "ret-1"), sdkJwt?, userZak? (a second account's,
  // never the operator's).
  [[nodiscard]] rpc::Json join(const rpc::Json& payload);
  // Leaves (or cancels a join in progress). Idempotent. Returns {ok, zoomFeed}.
  [[nodiscard]] rpc::Json leave();
  // "zoom-feed-join" -> join(payload), "zoom-feed-leave" -> leave().
  [[nodiscard]] rpc::Json command(const std::string& type, const rpc::Json& payload);

  // The `zoomFeed` state node, copied under the controller's own mutex.
  [[nodiscard]] rpc::Json publishedState() const;
  [[nodiscard]] bool live() const { return live_.load(std::memory_order_acquire); }
  [[nodiscard]] std::string returnBusId() const;

  // The outbound media writer while the feed is live (else null). A copy of a
  // shared_ptr under the controller's own mutex: safe under coreMutex.
  [[nodiscard]] std::shared_ptr<ZoomFeedOutbound> outbound() const;
  // Meeting B's mixed audio since the last poll, as mixer source "zoom-feed"
  // (engine mutex of the FEED runtime: call it outside coreMutex, like
  // MediaCore::pollZoomAudioUnlocked). nullopt when nothing arrived.
  [[nodiscard]] std::optional<AudioFrame> pollAudio(std::int64_t timestampMs);

  // Re-reads the runtime (engine mutex; never call under coreMutex) and
  // republishes. The worker calls it every refreshIntervalMs while not off.
  void refresh();

  // TEST SEAMS.
  [[nodiscard]] ZoomEngineRuntime* runtimeForTest();
  // Marks the feed live on `returnBusId` with `outbound` (may be null), with no
  // engine: the audio engine's half of the feed in isolation.
  void setLiveForTest(const std::string& returnBusId, std::shared_ptr<ZoomFeedOutbound> outbound);
  // Blocks until the worker has no queued request (bounded).
  bool waitIdleForTest(int timeoutMs);

 private:
  struct Request {
    enum class Kind { Join, Leave } kind = Kind::Join;
    rpc::Json payload;
    std::uint64_t generation = 0;
  };

  void workerLoop();
  void runJoin(const Request& request);
  void runLeave();
  void publishLocked();
  // Feed live: the outbound regions for the engine's token, B's mixed audio
  // subscribed (raw media requested). Worker thread, no controller lock held.
  void ensureFeedMediaUnlocked(ZoomEngineRuntime& runtime);
  [[nodiscard]] static std::string mapMeetingState(const std::string& meetingState);

  RuntimeFactory makeRuntime_;
  const int refreshIntervalMs_;

  // The runtime is created once (first join) and lives until the controller
  // dies. Only the worker and refresh() call into it.
  std::unique_ptr<ZoomEngineRuntime> runtime_;
  std::mutex runtimeMutex_;  // guards runtime_ creation; never held across a join

  mutable std::mutex mutex_;  // guards everything below
  std::condition_variable cv_;
  std::optional<Request> pending_;
  bool busy_ = false;
  bool stopping_ = false;
  std::atomic<std::uint64_t> generation_{0};
  std::atomic<bool> live_{false};

  std::string status_ = "off";
  std::string error_;
  std::string meetingId_;
  std::string displayName_;
  std::string returnBusId_ = "ret-1";
  bool signedIn_ = false;
  bool engineRunning_ = false;
  std::shared_ptr<ZoomFeedOutbound> outbound_;
  std::string audioBack_ = "off";  // off | waiting | receiving
  std::chrono::steady_clock::time_point lastAudioBackAt_{};
  bool rawMediaActive_ = false;
  // The feed engine's last feed_state line (snake_case), or empty.
  rpc::Json engineState_;
  rpc::Json published_;

  std::thread worker_;
};

}  // namespace corevideo::modules
