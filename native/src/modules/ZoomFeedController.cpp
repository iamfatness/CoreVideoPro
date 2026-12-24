#include "modules/ZoomFeedController.h"

#include "modules/AudioReturnBus.h"
#include "modules/ZoomMeetingId.h"

#include <chrono>
#include <utility>

namespace corevideo::modules {
namespace {

constexpr std::size_t kMaxDisplayNameLength = 64;

std::string trim(std::string value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const auto last = value.find_last_not_of(" \t\r\n");
  return value.substr(first, last - first + 1);
}

rpc::Json reply(bool ok, const std::string& error, rpc::Json state) {
  rpc::Json::Object object{{"ok", ok}, {"zoomFeed", std::move(state)}};
  if (!ok) object.emplace("error", error);
  return object;
}

}  // namespace

ZoomFeedController::ZoomFeedController(RuntimeFactory makeRuntime, int refreshIntervalMs)
    : makeRuntime_(std::move(makeRuntime)), refreshIntervalMs_(refreshIntervalMs > 0 ? refreshIntervalMs : 250) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    publishLocked();
  }
  worker_ = std::thread([this] { workerLoop(); });
}

ZoomFeedController::~ZoomFeedController() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    pending_.reset();
  }
  generation_.fetch_add(1, std::memory_order_acq_rel);  // cancels a join in progress
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
  // The runtime's destructor terminates the feed engine process (its own
  // kill-on-close job); the main meeting's runtime is a different object.
  std::lock_guard<std::mutex> lock(runtimeMutex_);
  runtime_.reset();
}

std::string ZoomFeedController::mapMeetingState(const std::string& meetingState) {
  if (meetingState == "in_meeting" || meetingState == "in-meeting") return "live";
  if (meetingState == "waiting_room") return "waiting_room";
  if (meetingState == "error") return "error";
  return {};
}

rpc::Json ZoomFeedController::join(const rpc::Json& payload) {
  const auto link = trim(payload.getString("meetingUrl"));
  auto meetingId = meetingIdFromJoinInput(payload.getString("meetingNumber"), link);
  if (meetingId.empty() && !link.empty()) meetingId = meetingIdFromJoinInput(link, "");
  const auto displayName = trim(payload.getString("displayName", "CoreVideo Pro"));
  const auto returnBusId = payload.getString("returnBusId", "ret-1");

  std::string error;
  if (meetingId.empty()) error = "Enter a Zoom meeting link or ID.";
  else if (displayName.empty()) error = "Enter a display name.";
  else if (displayName.size() > kMaxDisplayNameLength) error = "Display name is too long.";
  else if (!isAudioReturnBusId(returnBusId)) error = "Pick a return bus.";

  std::lock_guard<std::mutex> lock(mutex_);
  if (!error.empty()) return reply(false, error, published_);
  if (stopping_) return reply(false, "Zoom feed is shutting down.", published_);
  if (status_ != "off" && status_ != "error") {
    return reply(false, "Leave the Zoom feed before joining again.", published_);
  }

  rpc::Json::Object runtimePayload{
      {"meetingNumber", meetingId},
      {"meetingUrl", link},
      {"displayName", displayName},
  };
  if (const auto passcode = payload.getString("passcode"); !passcode.empty())
    runtimePayload.emplace("passcode", passcode);
  if (const auto jwt = payload.getString("sdkJwt"); !jwt.empty()) runtimePayload.emplace("sdkJwt", jwt);
  const auto zak = payload.getString("userZak");
  if (!zak.empty()) runtimePayload.emplace("userZak", zak);

  status_ = "joining";
  error_.clear();
  meetingId_ = meetingId;
  displayName_ = displayName;
  returnBusId_ = returnBusId;
  signedIn_ = !zak.empty();
  live_.store(false, std::memory_order_release);
  const auto generation = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
  pending_ = Request{Request::Kind::Join, rpc::Json(std::move(runtimePayload)), generation};
  publishLocked();
  cv_.notify_all();
  return reply(true, {}, published_);
}

rpc::Json ZoomFeedController::command(const std::string& type, const rpc::Json& payload) {
  if (type == "zoom-feed-join") return join(payload);
  if (type == "zoom-feed-leave") return leave();
  std::lock_guard<std::mutex> lock(mutex_);
  return reply(false, "Unknown Zoom feed command.", published_);
}

rpc::Json ZoomFeedController::leave() {
  // The retired writer dies after the lock is released (it joins a thread).
  std::shared_ptr<ZoomFeedOutbound> retired;
  std::lock_guard<std::mutex> lock(mutex_);
  const bool wasOff = status_ == "off" && !busy_ && !pending_;
  const auto generation = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
  live_.store(false, std::memory_order_release);
  status_ = "off";
  error_.clear();
  engineState_ = rpc::Json();
  retired = std::move(outbound_);
  lastAudioBackAt_ = {};
  if (!wasOff) {
    pending_ = Request{Request::Kind::Leave, rpc::Json(rpc::Json::Object{}), generation};
    cv_.notify_all();
  }
  publishLocked();
  return reply(true, {}, published_);
}

rpc::Json ZoomFeedController::publishedState() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return published_;
}

std::string ZoomFeedController::returnBusId() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return returnBusId_;
}

std::shared_ptr<ZoomFeedOutbound> ZoomFeedController::outbound() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return status_ == "live" ? outbound_ : nullptr;
}

std::optional<AudioFrame> ZoomFeedController::pollAudio(std::int64_t timestampMs) {
  ZoomEngineRuntime* runtime = nullptr;
  {
    std::lock_guard<std::mutex> lock(runtimeMutex_);
    runtime = runtime_.get();
  }
  if (runtime == nullptr || !live() || !runtime->configured()) return std::nullopt;
  // The feed runtime's meeting mix (meeting B, our own voice not in it). Its
  // roster placeholders are not sources of this show and are dropped.
  auto frames = runtime->pollCompositorAudioFrames(timestampMs);
  for (auto& frame : frames) {
    if (frame.participantId != "zoom-mix" || frame.pcm.empty()) continue;
    frame.participantId = "zoom-feed";
    std::lock_guard<std::mutex> lock(mutex_);
    lastAudioBackAt_ = std::chrono::steady_clock::now();
    return std::move(frame);
  }
  return std::nullopt;
}

void ZoomFeedController::setLiveForTest(const std::string& returnBusId, std::shared_ptr<ZoomFeedOutbound> outbound) {
  std::lock_guard<std::mutex> lock(mutex_);
  status_ = "live";
  returnBusId_ = returnBusId;
  outbound_ = std::move(outbound);
  live_.store(true, std::memory_order_release);
  publishLocked();
}

ZoomEngineRuntime* ZoomFeedController::runtimeForTest() {
  std::lock_guard<std::mutex> lock(runtimeMutex_);
  if (!runtime_ && makeRuntime_) runtime_ = makeRuntime_();
  return runtime_.get();
}

bool ZoomFeedController::waitIdleForTest(int timeoutMs) {
  std::unique_lock<std::mutex> lock(mutex_);
  return cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return !pending_ && !busy_; });
}

namespace {

double numberOr(const rpc::Json& object, const char* key, double fallback = 0.0) {
  const auto* value = object.isObject() ? object.get(key) : nullptr;
  return value && value->isNumber() ? value->asNumber() : fallback;
}

std::string windowState(const rpc::Json& object, const char* key) {
  const auto value = object.isObject() ? object.getString(key) : std::string();
  return value == "ready" || value == "sending" ? value : std::string("off");
}

}  // namespace

void ZoomFeedController::publishLocked() {
  const bool engineUp = status_ != "off" && engineState_.isObject();
  const rpc::Json& e = engineState_;
  rpc::Json::Object node{
      {"mic", engineUp ? windowState(e, "mic") : std::string("off")},
      {"video", engineUp ? windowState(e, "video") : std::string("off")},
      {"sendWidth", engineUp ? numberOr(e, "send_width") : 0.0},
      {"sendHeight", engineUp ? numberOr(e, "send_height") : 0.0},
      {"sendFps", engineUp ? numberOr(e, "send_fps") : 0.0},
      {"suggestWidth", engineUp ? numberOr(e, "suggest_width") : 0.0},
      {"suggestHeight", engineUp ? numberOr(e, "suggest_height") : 0.0},
      {"suggestFps", engineUp ? numberOr(e, "suggest_fps") : 0.0},
      {"audio", rpc::Json::Object{
          {"blocksWritten", outbound_ ? static_cast<double>(outbound_->counters().audioBlocks) : 0.0},
          {"ticks", numberOr(e, "audio_ticks")},
          {"sends", numberOr(e, "audio_sends")},
          {"underruns", numberOr(e, "audio_underruns")},
          {"underrunTicks", numberOr(e, "audio_underrun_ticks")},
          {"gatedTicks", numberOr(e, "audio_gated")},
          {"dropped", numberOr(e, "audio_dropped")},
          {"lost", numberOr(e, "audio_lost")},
          {"sendErrors", numberOr(e, "audio_send_errors")},
          {"maxLateMs", numberOr(e, "audio_max_late_ms")},
      }},
      {"videoFrames", rpc::Json::Object{
          {"written", outbound_ ? static_cast<double>(outbound_->counters().videoWritten) : 0.0},
          {"read", numberOr(e, "video_read")},
          {"sent", numberOr(e, "video_sent")},
          {"skipped", numberOr(e, "video_skipped")},
          {"dropped", numberOr(e, "video_dropped")},
          {"sendErrors", numberOr(e, "video_send_errors")},
      }},
      {"avOffsetMs", numberOr(e, "av_offset_ms")},
      {"audioBack", status_ == "live" ? audioBack_ : std::string("off")},
      {"status", status_},
      {"error", error_},
      {"meetingId", meetingId_},
      {"displayName", displayName_},
      {"returnBusId", returnBusId_},
      {"account", signedIn_ ? "signed-in" : "guest"},
      {"engineRunning", engineRunning_},
  };
  published_ = rpc::Json(std::move(node));
}

void ZoomFeedController::refresh() {
  ZoomEngineRuntime* runtime = nullptr;
  {
    std::lock_guard<std::mutex> lock(runtimeMutex_);
    runtime = runtime_.get();
  }
  if (runtime == nullptr) return;
  const auto generation = generation_.load(std::memory_order_acquire);
  // Engine mutex only; no controller lock is held across it.
  const auto snapshot = runtime->snapshot();
  const bool running = runtime->engineProcessRunning();
  auto engineState = runtime->feedEngineState();
  const bool inMeeting = mapMeetingState(snapshot.getString("meetingState")) == "live";
  if (inMeeting && running && live()) ensureFeedMediaUnlocked(*runtime);
  const auto* rawMedia = snapshot.get("rawMediaActive");
  std::lock_guard<std::mutex> lock(mutex_);
  if (generation != generation_.load(std::memory_order_acquire)) return;  // a newer request owns the state
  engineRunning_ = running;
  engineState_ = engineState ? std::move(*engineState) : rpc::Json();
  rawMediaActive_ = rawMedia && rawMedia->asBool(false);
  // B's sound: "receiving" while its mix arrived in the last second, else
  // "waiting" (no recording permission in B yet, or nobody speaking).
  audioBack_ = lastAudioBackAt_.time_since_epoch().count() != 0 &&
                       std::chrono::steady_clock::now() - lastAudioBackAt_ < std::chrono::seconds(1)
                   ? "receiving"
                   : "waiting";
  if (status_ == "off" || busy_) {
    publishLocked();
    return;
  }
  const auto mapped = mapMeetingState(snapshot.getString("meetingState"));
  if (!running && status_ != "error") {
    status_ = "error";
    error_ = "Feed engine stopped.";
  } else if (mapped == "error") {
    status_ = "error";
    const auto* warnings = snapshot.get("warnings");
    error_ = warnings && warnings->isArray() && !warnings->asArray().empty() && warnings->asArray().back().isString()
                 ? warnings->asArray().back().asString()
                 : std::string("Zoom feed failed.");
  } else if (!mapped.empty()) {
    status_ = mapped;
  } else if (status_ == "live" || status_ == "waiting_room") {
    // The meeting ended under the feed (host ended it, removed, network).
    status_ = "error";
    error_ = "Left the meeting.";
  }
  live_.store(status_ == "live", std::memory_order_release);
  publishLocked();
}

void ZoomFeedController::runJoin(const Request& request) {
  ZoomEngineRuntime* runtime = nullptr;
  {
    std::lock_guard<std::mutex> lock(runtimeMutex_);
    if (!runtime_ && makeRuntime_) runtime_ = makeRuntime_();
    runtime = runtime_.get();
  }
  const auto cancelled = [this, generation = request.generation] {
    return generation_.load(std::memory_order_acquire) != generation;
  };
  rpc::Json snapshot;
  std::string failure;
  if (runtime == nullptr || !runtime->configured()) {
    failure = "Zoom engine is not available.";
  } else {
    try {
      snapshot = runtime->join(request.payload, cancelled);
    } catch (const std::exception& ex) {
      failure = std::string("Zoom feed join failed: ") + ex.what();
    } catch (...) {
      failure = "Zoom feed join failed.";
    }
  }
  const bool running = runtime != nullptr && runtime->engineProcessRunning();
  if (running && snapshot.isObject() && mapMeetingState(snapshot.getString("meetingState")) == "live")
    ensureFeedMediaUnlocked(*runtime);
  std::lock_guard<std::mutex> lock(mutex_);
  if (cancelled()) return;
  engineRunning_ = running;
  if (!failure.empty()) {
    status_ = "error";
    error_ = failure;
  } else {
    const auto mapped = mapMeetingState(snapshot.isObject() ? snapshot.getString("meetingState") : std::string());
    if (mapped == "live" || mapped == "waiting_room") {
      status_ = mapped;
    } else {
      status_ = "error";
      const auto* warnings = snapshot.isObject() ? snapshot.get("warnings") : nullptr;
      error_ = warnings && warnings->isArray() && !warnings->asArray().empty() && warnings->asArray().back().isString()
                   ? warnings->asArray().back().asString()
                   : std::string("Zoom feed join failed.");
    }
  }
  live_.store(status_ == "live", std::memory_order_release);
  publishLocked();
}

void ZoomFeedController::ensureFeedMediaUnlocked(ZoomEngineRuntime& runtime) {
  // The outbound regions are named from the feed engine's IPC token; a new
  // engine process (new token) gets new regions. Created on this worker,
  // never under the controller's lock.
  const auto token = runtime.instanceTokenForFeed();
  if (!token.empty()) {
    std::shared_ptr<ZoomFeedOutbound> current;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      current = outbound_;
    }
    if (!current || current->instanceToken() != token) {
      auto fresh = std::make_shared<ZoomFeedOutbound>(token);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        std::swap(outbound_, fresh);
      }
      // `fresh` now holds the old writer: it joins its thread and unmaps its
      // regions here, never under mutex_ (gather reads outbound() under coreMutex).
      current.reset();
    }
  }
  // Meeting B's mixed audio, with raw media started (B's host may have to
  // grant recording first). The runtime dedups: a repeat is free.
  (void)runtime.syncSpine(rpc::Json::Object{
      {"startCapture", true},
      {"subscriptions", rpc::Json::Array{rpc::Json::Object{
          {"participantId", "0"}, {"kind", "meeting-audio"}, {"purpose", "program"}, {"priority", 1}}}},
  }, 0.0);
}

void ZoomFeedController::runLeave() {
  ZoomEngineRuntime* runtime = nullptr;
  {
    std::lock_guard<std::mutex> lock(runtimeMutex_);
    runtime = runtime_.get();
  }
  if (runtime != nullptr && runtime->configured()) (void)runtime->leave();
}

void ZoomFeedController::workerLoop() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    cv_.wait_for(lock, std::chrono::milliseconds(refreshIntervalMs_), [&] { return stopping_ || pending_.has_value(); });
    if (stopping_) return;
    if (pending_) {
      const Request request = std::move(*pending_);
      pending_.reset();
      busy_ = true;
      lock.unlock();
      if (request.kind == Request::Kind::Join) runJoin(request);
      else runLeave();
      lock.lock();
      busy_ = false;
      cv_.notify_all();
      continue;
    }
    if (status_ == "off" && !engineRunning_) continue;
    lock.unlock();
    refresh();
    lock.lock();
  }
}

}  // namespace corevideo::modules
