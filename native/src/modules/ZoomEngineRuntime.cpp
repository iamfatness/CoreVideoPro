#include "core/BoundedAsyncLog.h"
#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomCommsRelay.h"
#include "modules/ZoomHandoffCpuScope.h"
#include "modules/ZoomIsoReadProfile.h"
#include "modules/QaIsoIdentity.h"
#include "modules/ZoomMeetingId.h"
#include "modules/I420SourcePreparation.h"

#include "config/ZoomMeetingSdkConfig.h"
#include "engine-ipc.h"
#include "iso-video-ring.h"
#include "modules/LumaRangeProbe.h"
#include "modules/ProgramFramePreview.h"
#include "modules/ZoomShareFrameKey.h"
#include "modules/ZoomSubscriptionResolutionPolicy.h"
#if defined(__APPLE__)
#include "modules/HelperSignature.h"
#endif
#if !defined(_WIN32)
#include "modules/PosixExecutableLocator.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <set>
#include <unordered_set>
#include <iterator>
#include <thread>

namespace corevideo::modules {
namespace {

std::string envString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string{};
}

int envInt(const char* name, int fallback) {
  const auto value = envString(name);
  if (value.empty()) {
    return fallback;
  }
  try {
    return (std::max)(0, std::stoi(value));
  } catch (...) {
    return fallback;
  }
}

std::string participantIdString(std::uint32_t id) {
  return id == 0 ? std::string{} : std::to_string(id);
}

// Diagnostic comparison only: same binary, payloads and buffer bounds, with
// either the former combined batch or shared ISO worker retained as controls.
std::string isoReaderMode() {
  static const auto mode = [] {
    if (!iso_profile::enabled()) return std::string("per-source");
    const auto value = envString("COREVIDEO_QA_ISO_READER_MODE");
    return value == "combined" || value == "shared-iso" ? value : std::string("per-source");
  }();
  return mode;
}

std::uint64_t monotonicMs() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

rpc::Json::Array stringArray(const std::vector<std::string>& values) {
  rpc::Json::Array result;
  for (const auto& value : values) {
    result.emplace_back(value);
  }
  return result;
}

constexpr double kFrameStaleAfterMs = 1000.0;
std::atomic<uint64_t> nextVideoSourceEpoch{1};

}  // namespace

ZoomEngineRuntime::ZoomEngineRuntime(std::shared_ptr<CpuSourcePreparation> preparation, ZoomEngineRole role)
    : role_(role), config_(loadConfigForRole()), startedAt_(std::chrono::steady_clock::now()),
      profileVideoHandoff_(envString("COREVIDEO_QA_ZOOM_HANDOFF_TIMING") == "1") {
  configuredMirror_.store(!config_.executablePath.empty(), std::memory_order_release);
  if (profileVideoHandoff_) ::corevideo::core::nativeLogf(
      "[zoom-handoff-scope-v1] enabled=1 clock=steady-nanoseconds threshold_ns=8000000\n");
  // Frame sync is ON by default (owner decision 2026-08-06: behave like a
  // hardware switcher input). COREVIDEO_FRAME_SYNC=0 trades the smoothness back
  // for one frame of latency — keep it working, it is the A/B control.
  frameSyncEnabled_ = envInt("COREVIDEO_FRAME_SYNC", 1) != 0;
  i420Preparation_ = std::move(preparation);
  if (!i420Preparation_ && envString("COREVIDEO_CPU_SOURCE_PREPARATION") == "1")
    i420Preparation_ = std::make_shared<CpuSourcePreparation>(true);
}

ZoomEngineRuntime::~ZoomEngineRuntime() {
  // Stop the video-ingest thread FIRST: it takes mutex_ briefly and touches
  // SHM regions that teardown below releases.
  beginShutdown();
  if (videoIngestThread_.joinable()) {
    videoIngestThread_.join();
  }
  for (auto& reader : isoIngestThreads_)
    if (reader.joinable()) reader.join();
  // Order matters: (1) stop the sender and drop anything still queued (the
  // process is going away — plan semantics: drop + log, never replay), but do
  // NOT join yet; (2) stopReader() terminates the engine process, which breaks
  // the pipe and unblocks a send that is mid-write on a wedged pipe; (3) only
  // then can the sender thread be joined without risking a hang.
  signalSenderStopAndDropQueue();
  stopReader();
  if (sender_.joinable()) {
    sender_.join();
  }
}

void ZoomEngineRuntime::beginShutdown() {
  std::lock_guard<EngineMutex> lock(mutex_);
  // The reader can still finish an in-flight event until stopReader joins it.
  // Publish terminal state before clearing the run flag, so that event cannot
  // replace the still-joinable ingest thread. All joins remain outside mutex_.
  shuttingDown_ = true;
  videoIngestRun_.store(false, std::memory_order_release);
}

ZoomEngineRuntime::Config ZoomEngineRuntime::loadConfig() {
  Config config;
  config.executablePath = envString("COREVIDEO_ZOOM_ENGINE_PATH");
  config.sdkJwt = envString("COREVIDEO_ZOOM_SDK_JWT");
  config.publicAppKey = envString("COREVIDEO_ZOOM_PUBLIC_APP_KEY");
  if (config.publicAppKey.empty()) {
    config.publicAppKey = config::kEmbeddedZoomPublicAppKey;
  }
  config.passcode = envString("COREVIDEO_ZOOM_MEETING_PASSCODE");
  config.onBehalfToken = envString("COREVIDEO_ZOOM_ON_BEHALF_TOKEN");
  config.userZak = envString("COREVIDEO_ZOOM_USER_ZAK");
  config.appPrivilegeToken = envString("COREVIDEO_ZOOM_APP_PRIVILEGE_TOKEN");
  config.connectTimeoutMs = envInt("COREVIDEO_ZOOM_ENGINE_CONNECT_TIMEOUT_MS", config.connectTimeoutMs);
  config.joinWaitMs = envInt("COREVIDEO_ZOOM_JOIN_WAIT_MS", config.joinWaitMs);
  return config;
}

ZoomEngineRuntime::Config ZoomEngineRuntime::loadConfigForRole() const {
  Config config = loadConfig();
  if (role_ == ZoomEngineRole::Feed) {
    // The feed joins as a guest or as a second account (payload userZak).
    // The operator's own identity would hit account-busy-elsewhere.
    config.userZak.clear();
    config.onBehalfToken.clear();
    config.appPrivilegeToken.clear();
  }
  return config;
}

std::pair<int, int> ZoomEngineRuntime::cameraMaxDimensions() const {
  const int tier = cameraMaxResolution_.load(std::memory_order_relaxed);
  if (tier == ZoomSubscriptionResolutionPolicy::k360P) return {640, 360};
  if (tier == ZoomSubscriptionResolutionPolicy::k720P) return {1280, 720};
  return {1920, 1080};
}

bool ZoomEngineRuntime::configured() const {
  // #1030: lock-free. MediaCore asks this under coreMutex on the sub-ms audio
  // gather; taking mutex_ there (held across event handling and the ingest
  // poll) is the 8.5 ms stall pollZoomAudioUnlocked exists to avoid. The
  // mirror is refreshed wherever config_ is (re)loaded.
  ZoomHandoffCpuScope timing(profileVideoHandoff_, "configured");
  timing.acquired();
  return configuredMirror_.load(std::memory_order_acquire);
}

void ZoomEngineRuntime::applyJoinCredentialsFromPayload(const rpc::Json& payload) {
  std::lock_guard<EngineMutex> lock(mutex_);
  config_ = loadConfigForRole();
  configuredMirror_.store(!config_.executablePath.empty(), std::memory_order_release);
  const auto payloadJwt = payload.getString("sdkJwt");
  const auto payloadZak = payload.getString("userZak");
  if (!payloadJwt.empty()) {
    config_.sdkJwt = payloadJwt;
    // Broker JWT auth replaces embedded public-app-key auth.
    config_.publicAppKey.clear();
  }
  if (!payloadZak.empty()) {
    config_.userZak = payloadZak;
  }
  if (!payloadJwt.empty() && initialized_) {
    if (process_ && process_->running()) {
      enqueueEngineSendLocked("leave", buildZoomEngineLeaveCommand());
    }
    state_.reset();
    initialized_ = false;
    mediaStarted_ = false;
    clearDecodedFramesLocked();
  isoArrivalQueues_.clear();
  isoRingReaders_.clear();
    pendingAudio_.clear();
    closeAudioStreamsLocked();
  closeVideoStreamsLocked();
    sentSubscriptions_.clear();  // a fresh join must re-subscribe from scratch
    resetSubscriptionChurnLocked();
  }
}

rpc::Json ZoomEngineRuntime::join(const rpc::Json& payload, const std::function<bool()>& cancelled) {
  if (!configured()) {
    return nullptr;
  }

  if (cancelled && cancelled()) return nullptr;
  // Validate before retiring a live meeting: an invalid Join must not disconnect
  // a show. In particular, do not reuse its existing in-meeting success below.
  const auto meetingId = meetingIdFromJoinInput(
      payload.getString("meetingNumber"), payload.getString("meetingUrl"));
  if (meetingId.empty()) {
    std::lock_guard<EngineMutex> lock(mutex_);
    if (cancelled && cancelled()) return nullptr;
    return rpc::Json::Object{
        {"meetingState", "error"},
        {"participants", rpc::Json::Array{}},
        {"tick", ++fallbackTick_},
        {"warnings", rpc::Json::Array{"Zoom join request did not include a numeric meeting id."}},
    };
  }
  bool replacingActiveMeeting;
  {
    std::lock_guard<EngineMutex> lock(mutex_);
    replacingActiveMeeting = state_.meetingState() == "in-meeting" || state_.meetingState() == "waiting_room";
  }
  if (replacingActiveMeeting) {
    // The SDK's implicit Leave during Join unsubscribes every raw-video target.
    // Treat replacement exactly like explicit Leave/Join: discard the old caches
    // and subscription ledger, then fence callbacks by retiring the helper below.
    // Keep captureRequested_ so Engine On re-arms media in the new meeting.
    (void)leave();
  }
  speakerEpoch_.fetch_add(1, std::memory_order_relaxed);  // a join is a new meeting
  joinEpoch_.fetch_add(1, std::memory_order_relaxed);
  bool restart;
  {
    std::lock_guard<EngineMutex> lock(mutex_);
    // C03: a new meeting never inherits a share picture. An operator Leave
    // already cleared every slot, but a meeting the ENGINE ended (host ended
    // it, removed, network) only resets the roster, and Zoom reuses user ids:
    // the same id sharing in the next meeting would find the last meeting's
    // slide in its slot. Share generations cannot rule that out across a
    // fresh engine process (they restart), so the join drops share slots,
    // queues and stream registrations; the first Frame event re-registers.
    for (auto it = latestDecodedFrames_.begin(); it != latestDecodedFrames_.end();) {
      const auto slot = it++;
      if (isZoomShareFrameKey(slot->first)) retireDecodedFrameLocked(slot->first);
    }
    std::erase_if(videoStreams_, [](const auto& entry) { return isZoomShareStream(entry.first); });
    restart = restartBeforeJoin_;
    lateJoinTruthGeneration_ = 0;  // a new join owns the warnings from here
    if (restart) {
      ++processGeneration_;
      purgeQueuedEngineSendsLocked("join after retired helper");
    }
  }
  if (restart) {
    // Rejoin uses a fresh SDK process. Old callbacks have no operation identity,
    // so they must be retired before accepting results for the next meeting.
    stopReader(); // no coreMutex or runtime mutex held while terminating/joining
    std::lock_guard<EngineMutex> lock(mutex_);
    process_.reset();
    initialized_ = false;
    state_.reset();
    restartBeforeJoin_ = false;
  }
  if (cancelled && cancelled()) return nullptr;
  applyJoinCredentialsFromPayload(payload);

  // The preference is latched by a valid join, before subscriptions are built.
  // Sources edits never enter this path while the current meeting is live.
  int cameraMax = ZoomSubscriptionResolutionPolicy::k1080P;
  if (const auto* requested = payload.get("cameraMaxResolution"); requested &&
      requested->isNumber() && std::isfinite(requested->asNumber())) {
    cameraMax = ZoomSubscriptionResolutionPolicy::clampCameraMax(
        static_cast<int>(std::clamp(requested->asNumber(), 0.0, 2.0)));
  }
  int cameraMaxFps = 60;
  if (const auto* requested = payload.get("cameraMaxFps"); requested &&
      requested->isNumber() && std::isfinite(requested->asNumber())) {
    cameraMaxFps = ZoomCameraFrameRatePolicy::clamp(
        static_cast<int>(std::clamp(requested->asNumber(), 0.0, 60.0)));
  }
  {
    std::lock_guard<EngineMutex> lock(mutex_);
    cameraMaxResolution_.store(cameraMax, std::memory_order_relaxed);
    cameraMaxFps_ = cameraMaxFps;
  }

  if (!ensureStarted(cancelled)) {
    std::lock_guard<EngineMutex> lock(mutex_);
    if (cancelled && cancelled()) return nullptr;
    return rawCaptureSnapshotLocked();
  }

  bool waitForAuth = false;
  {
    std::lock_guard<EngineMutex> lock(mutex_);
    if (cancelled && cancelled()) return nullptr;
    acceptJoinEvents_ = true;
    if (!process_ || !process_->running()) {
      return rawCaptureSnapshotLocked();
    }

    if (!initialized_) {
      ZoomEngineInitCommand initCommand;
      if (!config_.sdkJwt.empty()) {
        initCommand.jwt = config_.sdkJwt;
      } else if (!config_.publicAppKey.empty()) {
        initCommand.publicAppKey = config_.publicAppKey;
      }
      // Async send (increment 3): the sender thread owns the pipe write. A send
      // failure is applied by the sender as an Error event with stage "init",
      // which the auth wait loop below observes (meetingState == "error").
      // The in-app fake-engine probes and the QA control-API join send the synthetic JWT: only the synthetic
      // engine may accept it (its auth_ok carries "synthetic":true; the real engine never does).
      state_.requireSyntheticEngine(config_.sdkJwt == "synthetic");
      enqueueEngineSendLocked("init", buildZoomEngineInitCommand(initCommand));
      initialized_ = true;
      waitForAuth = true;
    }
  }

  if (waitForAuth) {
    bool authReady = false;
    const auto authDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config_.joinWaitMs);
    while (std::chrono::steady_clock::now() < authDeadline) {
      {
        std::lock_guard<EngineMutex> lock(mutex_);
        if (cancelled && cancelled()) return nullptr;
        if (state_.sdkAuthenticated()) {
          authReady = true;
          break;
        }
        if (state_.snapshot().meetingState == "error") {
          return rawCaptureSnapshotLocked();
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!authReady) {
      std::lock_guard<EngineMutex> lock(mutex_);
      if (cancelled && cancelled()) return nullptr;
      retireTimedOutJoinLocked("auth", "Timed out waiting for Zoom SDK authentication.");
      return rawCaptureSnapshotLocked();
    }
  }

  {
    std::lock_guard<EngineMutex> lock(mutex_);
    if (cancelled && cancelled()) return nullptr;
    ZoomEngineJoinCommand command;
    command.meetingId = meetingId;
    command.displayName = payload.getString("displayName", "CoreVideo Pro");
    command.passcode = payload.getString("passcode", config_.passcode);
    if (command.passcode.empty()) {
      command.passcode = passcodeFromJoinUrl(payload.getString("meetingUrl"));
    }
    command.onBehalfToken = config_.onBehalfToken;
    const auto payloadZak = payload.getString("userZak");
    command.userZak = !payloadZak.empty() ? payloadZak : config_.userZak;
    command.appPrivilegeToken = config_.appPrivilegeToken;
    // #475. Read from the JOIN PAYLOAD, never from config_: the operator's
    // "join and end my other Zoom session" is one explicit answer to one
    // collision. Storing it would let a later join silently evict their own
    // Zoom client from a meeting they meant to stay in.
    if (const rpc::Json* takeover = payload.get("endOtherMeeting"); takeover && role_ == ZoomEngineRole::Main) {
      command.endOtherMeeting = takeover->asBool(false);
    }
    command.feed = role_ == ZoomEngineRole::Feed;
    // Async send: a failed pipe write surfaces as an Error event (stage "join")
    // from the sender thread; the wait loop below returns on meetingState "error".
    enqueueEngineSendLocked("join", buildZoomEngineJoinCommand(command));
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config_.joinWaitMs);
  for (;;) {
    {
      std::lock_guard<EngineMutex> lock(mutex_);
      if (cancelled && cancelled()) return nullptr;
      const auto& state = state_.meetingState();
      if (state == "in-meeting" || state == "waiting_room" || state == "error" || !acceptJoinEvents_) {
        return rawCaptureSnapshotLocked();
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        retireTimedOutJoinLocked("join", "Timed out waiting for Zoom meeting join result.");
        return rawCaptureSnapshotLocked();
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

void ZoomEngineRuntime::retireTimedOutJoinLocked(const char* stage, const char* message) {
  // SDK callbacks carry no join identity. Quarantine this helper immediately;
  // the next explicit join terminates it outside the runtime lock before restart.
  acceptJoinEvents_ = false;
  restartBeforeJoin_ = true;
  lateJoinTruthGeneration_ = processGeneration_;
  ++processGeneration_;
  purgeQueuedEngineSendsLocked("join timeout");
  state_.apply({ZoomEngineEventKind::Error, "error", "", stage, message});
}

rpc::Json ZoomEngineRuntime::leave() {
  if (!configured()) {
    return nullptr;
  }

  std::lock_guard<EngineMutex> lock(mutex_);
  acceptJoinEvents_ = false;
  restartBeforeJoin_ = true;
  lateJoinTruthGeneration_ = 0;
  if (process_ && process_->running()) {
    enqueueEngineSendLocked("leave", buildZoomEngineLeaveCommand());
  }
  // The operator's Leave is an authoritative empty-roster barrier. A plain
  // reset discards its meeting generation and revision, so the shell rejects
  // the resulting revision-zero snapshot and keeps stale participant strips.
  state_.apply({ZoomEngineEventKind::Left});
  clearMeetingMediaLocked();
  ++fallbackTick_;
  return rawCaptureSnapshotLocked();
}

void ZoomEngineRuntime::clearMeetingMediaLocked() {
  mediaStarted_ = false;
  clearDecodedFramesLocked();
  isoArrivalQueues_.clear();
  isoRingReaders_.clear();
  pendingAudio_.clear();
  closeAudioStreamsLocked();
  closeVideoStreamsLocked();
  sentSubscriptions_.clear();  // a rejoin must re-subscribe from scratch
  resetSubscriptionChurnLocked();
  clearCommsLocked();
  feedState_.reset();
  pendingFrameEvents_.clear();
  pendingSourceFormatEvents_.clear();
}

rpc::Json ZoomEngineRuntime::stopCapture() {
  if (!configured()) {
    return nullptr;
  }

  std::lock_guard<EngineMutex> lock(mutex_);
  // Operator no longer wants raw capture; a later spine sync with
  // startCapture=true (or a Joined event) re-arms via ensureMediaStartedLocked.
  captureRequested_ = false;
  ++captureGeneration_;
  if (process_ && process_->running()) {
    enqueueEngineSendLocked("stop_media", buildZoomEngineStopMediaCommand());
  }
  mediaStarted_ = false;
  // The engine's stop_raw_media unsubscribes EVERY source; forget the dedup map
  // so a fresh capture-on re-sends every subscribe instead of assuming the old
  // ones survived (they did not).
  sentSubscriptions_.clear();
  resetSubscriptionChurnLocked();
  return rawCaptureSnapshotLocked();
}

rpc::Json ZoomEngineRuntime::snapshot() {
  if (!configured()) {
    return nullptr;
  }

  std::lock_guard<EngineMutex> lock(mutex_);
  return rawCaptureSnapshotLocked();
}

rpc::Json ZoomEngineRuntime::syncSpine(const rpc::Json& payload, double elapsedMs) {
  if (!configured()) {
    return nullptr;
  }

  std::lock_guard<EngineMutex> lock(mutex_);
  // Raw capture (StartRawRecording / recording-privilege request) must wait for an
  // explicit operator action — the Studio "Engine On" toggle sets startCapture.
  // Previously this started unconditionally on the first spine sync after join,
  // which fired the Zoom recording-rights request the moment the meeting joined.
  if (const auto* refresh = payload.get("captureRefresh")) {
    // The refresh never acquires authority to start raw capture. A Stop, new
    // capture, or changed roster invalidates an already queued host refresh.
    const auto epoch = std::to_string(processGeneration_) + ":" +
                       std::to_string(state_.meetingGeneration()) + ":" + instanceToken_;
    if (!captureRequested_ || !refresh->isObject() ||
        refresh->getString("rosterEpoch") != epoch ||
        refresh->getString("captureGeneration") != std::to_string(captureGeneration_) ||
        refresh->getNumber("rosterRevision", -1) != static_cast<double>(state_.rosterRevision())) {
      return nullptr;
    }
  } else {
    const auto* startCapture = payload.get("startCapture");
    const bool requested = startCapture && startCapture->asBool(false);
    if (requested != captureRequested_) ++captureGeneration_;
    captureRequested_ = requested;
  }
  if (captureRequested_) {
    (void)ensureMediaStartedLocked();
  }
  // #478 R1: the shell names its SOURCES (routes, Tiles members of a scene on a
  // bus, in-show wall slots, ISO guests). The speaker director follows the talker
  // only among them. A non-source never has a subscription, so it could never
  // pass the director's fresh-frame gate and would otherwise deadlock it. An
  // absent key (older shell) leaves every roster participant eligible.
  if (const rpc::Json* sources = payload.get("sourceParticipantIds"); sources && sources->isArray()) {
    std::vector<std::uint32_t> sourceIds;
    for (const auto& entry : sources->asArray()) {
      try {
        sourceIds.push_back(static_cast<std::uint32_t>(std::stoul(entry.asString())));
      } catch (...) {
      }
    }
    state_.setSpeakerSources(true, std::move(sourceIds), monotonicMs());
  }
  if (const rpc::Json* exclusions = payload.get("directorExcludedParticipantIds");
      exclusions && exclusions->isArray()) {
    std::vector<std::uint32_t> excludedIds;
    for (const auto& entry : exclusions->asArray()) {
      try {
        excludedIds.push_back(static_cast<std::uint32_t>(std::stoul(entry.asString())));
      } catch (...) {
      }
    }
    state_.setSpeakerExclusions(std::move(excludedIds), monotonicMs());
  }
  if (const auto* control = payload.get("speakerControl"); control && !payload.get("captureRefresh")) {
    const auto epoch = std::to_string(processGeneration_) + ":" +
                       std::to_string(state_.meetingGeneration()) + ":" + instanceToken_;
    const auto nowUtc = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto expires = control->getNumber("expiresAtMs", 0);
    if (control->getString("rosterEpoch") == epoch && state_.meetingGeneration() != 0 &&
        expires >= nowUtc && expires <= nowUtc + 10000)
      state_.applySpeakerControl(*control, monotonicMs());
  }
  const rpc::Json* subscriptions = payload.get("subscriptions");
  if (process_ && process_->running() && subscriptions && subscriptions->isArray()) {
    // Build THIS tick's desired subscription set, sending a subscribe command ONLY
    // for new or resolution-changed entries (not every tick — see sentSubscriptions_).
    std::map<std::string, int> desired;
    // The 1080P concurrency cap is applied in the payload's (budget) order.
    ZoomSubscriptionResolutionPolicy::Budget fullResolution(cameraMaxResolution_.load(std::memory_order_relaxed));
    for (const auto& request : subscriptions->asArray()) {
      const auto participantId = request.getString("participantId");
      if (participantId.empty()) {
        continue;
      }
      ZoomEngineSubscribeCommand command;
      try {
        command.participantId = static_cast<std::uint32_t>(std::stoul(participantId));
      } catch (...) {
        continue;
      }
      const auto kind = request.getString("kind");
      const auto purpose = request.getString("purpose");
      // Video identity must survive Preview -> Program promotion. Including
      // purpose in the UUID tore down the warmed SHM subscription on every
      // Take, exactly when the operator needed its retained latest frame.
      if (kind == "participant-video") {
        command.sourceUuid = kind + "-" + participantId + "-camera";
      } else if (kind == "screen-share") {
        command.sourceUuid = kind + "-" + participantId + "-share";
      } else {
        command.sourceUuid = kind + "-" + participantId + "-" + purpose;
      }
      command.mode = kind == "screen-share" ? "screenshare" : "";
      const auto existing = sentSubscriptions_.find(command.sourceUuid);
      // One join-scoped camera ceiling across Program, Preview, tiles, wall,
      // multiview and ISO. A cue never changes the requested camera tier;
      // screen share retains its independent 1080p request. At the default
      // 1080p ceiling, the existing 8-camera budget still demotes overflow.
      // Audio subscriptions have no resolution concept; key them at -1 so a video
      // and an audio subscription for the same source don't alias.
      // #1460: screen-share-audio is an AUDIO kind; without it here the core
      // sent a video subscribe for the share-audio target.
      const bool isAudioSubscription =
          kind == "participant-audio" || kind == "meeting-audio" || kind == "screen-share-audio";
      command.resolution = isAudioSubscription ? ZoomSubscriptionResolutionPolicy::k720P
                                               : fullResolution.resolve(kind, purpose);
      const int subscriptionKey = isAudioSubscription ? -1 : command.resolution;
      desired[command.sourceUuid] = subscriptionKey;

      // Classify BEFORE the dedup short-circuit, so a source that stayed put is
      // recorded as such and a resolution flip is recorded as the teardown it is.
      {
        auto& ledger = subscriptionChurn_[command.sourceUuid];
        const auto change = ZoomSubscriptionChurnPolicy::classifySubscribe({
            existing != sentSubscriptions_.end(),
            existing != sentSubscriptions_.end() ? existing->second : -1,
            subscriptionKey,
            ledger.generation > 0,
        });
        ledger.participantId = participantId;
        ledger.kind = kind;
        ledger.purpose = purpose;
        ledger.resolution = subscriptionKey;
        ledger.subscribed = true;
        if (ZoomSubscriptionChurnPolicy::advancesGeneration(change)) {
          ++ledger.generation;
          ledger.lastReason = ZoomSubscriptionChurnPolicy::reason(change);
          ledger.lastChangeMs = elapsedMs;
          if (ZoomSubscriptionChurnPolicy::countsAsChurn(change)) {
            ++ledger.churn;
            subscriptionChurnTotal_.fetch_add(1, std::memory_order_relaxed);
          }
        }
      }
      if (existing != sentSubscriptions_.end() && existing->second == subscriptionKey) {
        continue;  // already subscribed at this resolution — don't re-send
      }
      // Increment 3: ENQUEUE for the dedicated sender thread instead of writing
      // the pipe here — syncSpine runs under coreMutex (via MediaCore), and a
      // slow/wedged engine pipe must never extend that hold. The dedup map is
      // updated at enqueue time; the single FIFO sender preserves order, so
      // "marked sent" still means "delivered exactly once, in order".
      if (isAudioSubscription) {
        // ISO audio: each participant's audio target carries THAT participant's
        // one-way stream, so the mixer gets a real per-channel signal (faders,
        // mutes, meters per participant). Without isolate every target receives
        // the same meeting mix N times over.
        command.isolateAudio = kind == "participant-audio";
        // #1460: the share target is filled by the engine's share-audio
        // callback, whoever is sharing (participantId stays the synthetic 0).
        command.shareAudio = kind == "screen-share-audio";
        enqueueEngineSendLocked("subscribe", buildZoomEngineSubscribeAudioCommand(command));
      } else {
        enqueueEngineSendLocked("subscribe", buildZoomEngineSubscribeCommand(command));
      }
      sentSubscriptions_[command.sourceUuid] = subscriptionKey;
    }

    fullResolutionDemoted_ = fullResolution.demoted();

    // The participants the shell's video budget left out (#478). A retire is a cap
    // eviction only for these; a camera that went off is `video-off`; any other
    // in-meeting drop is an operator un-route.
    std::set<std::string> overBudgetParticipants;
    if (const rpc::Json* shortfall = payload.get("videoSubscriptionShortfall");
        shortfall && shortfall->isArray()) {
      for (const auto& entry : shortfall->asArray()) {
        if (entry.isObject()) {
          overBudgetParticipants.insert(entry.getString("participantId"));
        }
      }
    }

    // Unsubscribe sources that were active but are no longer requested (participant
    // left / dropped from the show), then forget them.
    // C03: retirement is by decoded-frame KEY (participant id for a camera,
    // "share:<pid>" for a screen share), so the sharer's camera and their share
    // retire independently and neither erases the other's last frame.
    std::set<std::string> retiredVideoKeys;
    for (auto it = sentSubscriptions_.begin(); it != sentSubscriptions_.end();) {
      if (desired.find(it->first) == desired.end()) {
        // Record WHY this source stopped being subscribed. A participant still
        // in the meeting whose subscription went away was pushed out of the
        // requested set (the cap-reordering hazard); one that is gone from the
        // roster simply left. The two look identical downstream — frames stop —
        // and only this distinction separates a product defect from a departure.
        if (auto ledger = subscriptionChurn_.find(it->first); ledger != subscriptionChurn_.end()) {
          std::uint32_t numericId = 0;
          bool numeric = false;
          try {
            numericId = static_cast<std::uint32_t>(std::stoul(ledger->second.participantId));
            numeric = true;
          } catch (...) {
          }
          const bool isVideo = ledger->second.kind == "participant-video";
          const bool inMeeting = numeric && state_.hasParticipant(numericId);
          const auto change = ZoomSubscriptionChurnPolicy::classifyRetire(
              inMeeting,
              isVideo && overBudgetParticipants.count(ledger->second.participantId) > 0,
              isVideo && inMeeting && !state_.participantHasVideo(numericId));
          ledger->second.subscribed = false;
          ++ledger->second.generation;
          ledger->second.lastReason = ZoomSubscriptionChurnPolicy::reason(change);
          ledger->second.lastChangeMs = elapsedMs;
          ++ledger->second.churn;
          subscriptionChurnTotal_.fetch_add(1, std::memory_order_relaxed);
        }
        const auto stream = videoStreams_.find(it->first);
        if (stream != videoStreams_.end()) {
          retiredVideoKeys.insert(
              zoomDecodedFrameKey(stream->first, std::to_string(stream->second.participantId)));
          videoStreams_.erase(stream);
        }
        if (it->first == shareStreamUuid_) {
          // #1460: the engine destroys the share target on unsubscribe and a
          // later share writes a FRESH ring whose counter restarts at 0. Close
          // our reader and forget its cursor, or the next share is read from a
          // dead mapping (or from the old cursor) and is silent or clipped.
          closeAudioStreamLocked(shareStreamUuid_);
          pendingAudio_.erase("zoom-share-audio");
          shareStreamUuid_.clear();
        }
        enqueueEngineSendLocked("unsubscribe", buildZoomEngineUnsubscribeCommand(it->first));
        it = sentSubscriptions_.erase(it);
      } else {
        ++it;
      }
    }

    // A decoded frame is intentionally retained between render ticks, but it must
    // not outlive its Zoom subscription. Otherwise a departed participant, or a
    // show slot that was reassigned, keeps painting that participant's final frame
    // indefinitely. Retire the participant-level caches only after all removals so
    // a second still-active video stream with the same decoded KEY can keep them.
    for (const auto& key : retiredVideoKeys) {
      const bool hasActiveVideoStream = std::any_of(
          videoStreams_.begin(), videoStreams_.end(),
          [&](const auto& entry) {
            return desired.find(entry.first) != desired.end() &&
                   zoomDecodedFrameKey(entry.first, std::to_string(entry.second.participantId)) == key;
          });
      if (hasActiveVideoStream) {
        continue;
      }
      retireDecodedFrameLocked(key);
      // ISO queues and ring readers are keyed by the numeric participant id and
      // belong to the CAMERA; a share stream never feeds or resets them.
      if (!isZoomShareFrameKey(key)) {
        const auto& participantId = key;
        if (const auto queue = isoArrivalQueues_.find(participantId); queue != isoArrivalQueues_.end()) {
          queue->second->require(false); queue->second->require(true);
        }
        if (const auto ring = isoRingReaders_.find(participantId); ring != isoRingReaders_.end()) {
          ring->second.region.reset(); ring->second.next = 0;
        }
      }
    }
  }
  state_.refreshFrameFreshness(runtimeElapsedMs(), kFrameStaleAfterMs);
  return spineSnapshotLocked(payload, elapsedMs);
}

std::vector<VideoFrame> ZoomEngineRuntime::pollCompositorVideoFrames(int64_t timestampMs) {
  // Frames are ingested by the dedicated video-ingest thread; this poll just
  // returns published state (pixel work on the render tick collapsed the
  // audio worker to 8 ticks/s in soak run 15).
  ZoomHandoffCpuScope timing(profileVideoHandoff_, "poll-compositor");
  std::lock_guard<EngineMutex> lock(mutex_);
  timing.acquired();
  return state_.pollCompositorVideoFrames(timestampMs);
}

std::vector<AudioFrame> ZoomEngineRuntime::pollCompositorAudioFrames(int64_t timestampMs) {
  std::lock_guard<EngineMutex> lock(mutex_);
  // Z2b: steady-state ring drains happen HERE at the poll cadence (50Hz),
  // with regions held open - decoupled from pipe-event timing entirely.
  for (auto& [uuid, ref] : audioStreams_) {
    drainAudioStreamLocked(uuid, ref);
  }
  auto frames = state_.pollCompositorAudioFrames(timestampMs);
  for (auto& frame : frames) {
    // Zoom delivers 10 ms raw packets into a 20 ms program clock. Opt every
    // Zoom channel (meeting mix and participant ISO) into the full-tick feed
    // cushion; other audio producers keep their zero-latency behavior.
    frame.requiresSteadyFeedPriming = true;
  }
  // Overlay real decoded PCM: a participant with pending audio gets ONE
  // coalesced PCM frame (all samples ingested since the last poll), replacing
  // the metadata-only placeholder the state emits from packet counters.
  // Participants without pending PCM keep their placeholder so the mixer
  // roster stays complete (their meters just hold at silence).
  for (auto& [participantId, pending] : pendingAudio_) {
    if (pending.pcm.empty() || pending.channels <= 0 || pending.sampleRate <= 0) {
      continue;
    }
    AudioFrame frame;
    frame.participantId = participantId;
    frame.sampleRate = pending.sampleRate;
    frame.channels = pending.channels;
    frame.timestampMs = timestampMs;
    frame.sampleCount = static_cast<int>(pending.pcm.size() / static_cast<std::size_t>(pending.channels));
    frame.requiresSteadyFeedPriming = true;
    frame.pcm = std::move(pending.pcm);
    pending.pcm.clear();  // defined-empty after the move
    const auto existing = std::find_if(frames.begin(), frames.end(), [&](const AudioFrame& candidate) {
      return candidate.participantId == frame.participantId;
    });
    if (existing != frames.end()) {
      *existing = std::move(frame);
    } else {
      frames.push_back(std::move(frame));
    }
  }
  return frames;
}

std::vector<rpc::Json> ZoomEngineRuntime::drainFrameEvents() {
  std::lock_guard<EngineMutex> lock(mutex_);
  auto events = std::move(pendingFrameEvents_);
  pendingFrameEvents_.clear();
  for (auto& [_, fact] : pendingSourceFormatEvents_) events.push_back(std::move(fact));
  pendingSourceFormatEvents_.clear();
  if (pendingRosterFact_) {
    events.push_back(std::move(*pendingRosterFact_));
    pendingRosterFact_.reset();
  }
  // Comms: latest-wins, repeated each second while held (this lane may drop).
  const double nowMs = runtimeElapsedMs();
  if (commsDirty_ || (commsState_ && nowMs - commsLastEmitMs_ >= 1000.0)) {
    commsDirty_ = false;
    commsLastEmitMs_ = nowMs;
    events.push_back(rpc::Json::Object{{"type", "zoom-comms-state"},
                                       {"comms", commsState_ ? *commsState_ : rpc::Json(nullptr)}});
  }
  return events;
}

void ZoomEngineRuntime::clearCommsLocked() {
  if (!commsState_) return;
  commsState_.reset();
  commsDirty_ = true;  // one comms:null fact tells the shell to drop it
}

std::optional<rpc::Json> ZoomEngineRuntime::feedEngineState() const {
  std::lock_guard<EngineMutex> lock(mutex_);
  return feedState_;
}

std::optional<rpc::Json> ZoomEngineRuntime::commsState() const {
  std::lock_guard<EngineMutex> lock(mutex_);
  return commsState_;
}

rpc::Json ZoomEngineRuntime::commsCommand(const std::string& type, const rpc::Json& payload) {
  std::lock_guard<EngineMutex> lock(mutex_);
  const bool inMeeting = state_.meetingState() == "in-meeting";
  auto result = buildCommsEngineLine(type, payload, inMeeting, commsState_ ? &*commsState_ : nullptr);
  if (!result.error.empty()) return rpc::Json::Object{{"ok", false}, {"error", result.error}};
  if (!process_ || !process_->running()) {
    // Nothing can be keyed without an engine, so a release has nothing to
    // undo: it succeeds. Anything else says why.
    const auto* on = payload.get("on");
    const bool release = type == "comms-release-all" ||
                         ((type == "comms-key" || type == "comms-latch" || type == "comms-private") && on &&
                          on->isBool() && !on->asBool());
    if (release) return rpc::Json::Object{{"ok", true}};
    return rpc::Json::Object{{"ok", false}, {"error", "The Zoom engine is not running. Join a meeting first."}};
  }
  enqueueEngineSendLocked("comms", std::move(result.engineLine));
  return rpc::Json::Object{{"ok", true}};
}

void ZoomEngineRuntime::setVideoConsumerDemand(const std::vector<SourceVideoDemand>& demands) {
  if (!independentIsoVideoSupported()) return;
  std::lock_guard<EngineMutex> lock(mutex_);
  std::unordered_set<std::string> ids;
  for (const auto& demand : demands)
    if (demand.representation == SourceVideoRepresentation::Cpu && demand.sourceId.rfind("zoom:", 0) == 0)
      ids.insert(demand.sourceId.substr(5));
  for (auto it = isoArrivalQueues_.begin(); it != isoArrivalQueues_.end();) {
    if (!ids.count(it->first)) {
      enqueueEngineSendLocked("iso_video", rpc::Json(rpc::Json::Object{{"cmd", "iso_video"}, {"source_uuid", "participant-video-" + it->first + "-camera"}, {"epoch", 0}}).stringify());
      isoRingReaders_.erase(it->first); it = isoArrivalQueues_.erase(it);
    } else ++it;
  }
  for (const auto& id : ids) {
    if (!isoArrivalQueues_.contains(id) && isoArrivalQueues_.size() >= kIsoReaderCount) {
      ::corevideo::core::nativeLogf("[zoom-iso] refused CPU arrival demand beyond eight sources\n");
      continue;
    }
    auto& queue = isoArrivalQueues_[id];
    if (!queue) {
      queue = std::make_unique<CpuIsoArrivalQueue>();
      static std::atomic<uint32_t> nextEpoch{0};
      auto& ring = isoRingReaders_[id]; ring.epoch = ++nextEpoch;
      // Stable ownership until demand is retired. Re-sorting participants on
      // each poll could let two workers race the same cursor during re-arm.
      uint32_t worker = 0;
      while (std::any_of(isoRingReaders_.begin(), isoRingReaders_.end(), [&](const auto& entry) {
        return entry.first != id && entry.second.worker == worker;
      })) ++worker;
      ring.worker = worker;
      enqueueEngineSendLocked("iso_video", rpc::Json(rpc::Json::Object{{"cmd", "iso_video"}, {"source_uuid", "participant-video-" + id + "-camera"}, {"epoch", static_cast<double>(ring.epoch)}}).stringify());
    }
    queue->require(true);
  }
}

void ZoomEngineRuntime::appendCpuVideoFrames(std::vector<VideoFrame>& destination) {
  std::lock_guard<EngineMutex> lock(mutex_);
  for (auto& [_, queue] : isoArrivalQueues_) {
    auto frames = queue->take();
    destination.insert(destination.end(), std::make_move_iterator(frames.begin()), std::make_move_iterator(frames.end()));
  }
}

void ZoomEngineRuntime::publishDecodedFrameLocked(const std::string& key, DecodedFrame incoming) {
  DecodedFrame& decoded = latestDecodedFrames_[key];
  ++slotPublished_;
  if (frameSyncEnabled_) {
    // Preserve source order throughout the reserve, including during recovery.
    auto& sync = frameSync_[key];
#if defined(__APPLE__)
    if (!isZoomShareFrameKey(key)) {
      const auto& previous = sync.frames.empty() ? decoded : sync.frames.back();
      if (previous.sourceEpoch != incoming.sourceEpoch ||
          previous.sourceGeneration != incoming.sourceGeneration) {
        sync.cameraPlayout = {};
      }
      sync.cameraPlayout.observe(incoming.observedAt);
    }
#endif
    slotQueueEvicted_ += pushZoomVideo(sync.frames, std::move(incoming));
  } else {
    if (decoded.i420 && !decoded.fetched) ++slotReplaced_;
    decoded = std::move(incoming);
  }
}

void ZoomEngineRuntime::retireDecodedFrameLocked(const std::string& key) {
  if (const auto queue = frameSync_.find(key); queue != frameSync_.end()) {
    slotRetired_ += queue->second.frames.size();
    frameSync_.erase(queue);
  }
  if (const auto slot = latestDecodedFrames_.find(key); slot != latestDecodedFrames_.end()) {
    if (slot->second.i420 && !slot->second.fetched) ++slotRetired_;
    latestDecodedFrames_.erase(slot);
  }
}

long long ZoomEngineRuntime::pendingDecodedFramesLocked() const {
  long long pending = 0;
  for (const auto& entry : frameSync_) pending += entry.second.frames.size();
  for (const auto& entry : latestDecodedFrames_) {
    if (entry.second.i420 && !entry.second.fetched) ++pending;
  }
  return pending;
}

void ZoomEngineRuntime::clearDecodedFramesLocked() {
  slotRetired_ += pendingDecodedFramesLocked();
  latestDecodedFrames_.clear();
  frameSync_.clear();
}

std::vector<VideoFrame> ZoomEngineRuntime::latestDecodedVideoFrames(int64_t timestampMs) {
  ZoomHandoffCpuScope timing(profileVideoHandoff_, "latest-decoded");
  std::lock_guard<EngineMutex> lock(mutex_);
  timing.acquired();
  // INGEST -> RENDER HANDOFF LATENCY. This is called from the render thread, so
  // `now - observedAt` is exactly how long a decoded frame waited between the
  // ingest thread seeing it in shared memory and the compositor picking it up.
  // Report the age of each first fetch. The SHM write before observation is
  // outside this measurement.
  const auto nowTp = std::chrono::steady_clock::now();

  std::vector<VideoFrame> frames;
  frames.reserve(latestDecodedFrames_.size());
  for (auto& [participantId, decoded] : latestDecodedFrames_) {
    if (frameSyncEnabled_) {
      auto& sync = frameSync_[participantId];
      ZoomMacCameraPlayout* camera = nullptr;
#if defined(__APPLE__)
      if (!isZoomShareFrameKey(participantId) && (sync.frames.empty() ||
          (sync.frames.front().sourceEpoch == sync.frames.back().sourceEpoch &&
           sync.frames.front().sourceGeneration == sync.frames.back().sourceGeneration))) {
        camera = &sync.cameraPlayout;
      }
#endif
      slotCoalesced_ += takeDueZoomVideo(sync.frames, nowTp, decoded, camera);
    }
    if (!decoded.i420 || decoded.width <= 0 || decoded.height <= 0) {
      continue;
    }
    // Slot accounting: is this a frame the compositor has not seen, or the same
    // one re-served because nothing new arrived since the last tick?
    if (decoded.fetched) {
      ++slotStarved_;
    } else {
      ++slotFresh_;
      decoded.fetched = true;
      if (decoded.observedAt != std::chrono::steady_clock::time_point{}) {
        handoffLatencySamples_.push_back(
            std::chrono::duration<double, std::milli>(nowTp - decoded.observedAt).count());
      }
    }
    VideoFrame frame;
    frame.participantId = participantId;
    frame.width = decoded.width;
    frame.height = decoded.height;
    frame.naturalWidth = decoded.width;
    frame.naturalHeight = decoded.height;
    frame.timestampMs = timestampMs;
    frame.i420 = decoded.i420;
    frame.i420Width = decoded.width;
    frame.i420Height = decoded.height;
    frame.frameId = decoded.frameId;
    frame.sourceEpoch = decoded.sourceEpoch;
    frame.sourceGeneration = decoded.sourceGeneration;
    frame.captureTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        decoded.observedAt.time_since_epoch()).count() / 100;
    frame.preparedGpu = decoded.preparedGpu;
    frames.push_back(std::move(frame));
  }

  const double windowSec = std::chrono::duration<double>(nowTp - handoffWindowBegan_).count();
  if (windowSec >= 2.0 || handoffLatencySamples_.size() > 20000) {
    auto& samples = handoffLatencySamples_;
    if (!samples.empty()) {
      std::sort(samples.begin(), samples.end());
      const auto at = [&](double q) {
        return samples[static_cast<std::size_t>(q * (samples.size() - 1))];
      };
      ::corevideo::core::nativeVerboseLogf("[zoom-latency] ingest->render p50=%.1fms p99=%.1fms max=%.1fms "
                   "(n=%zu, +<=2ms upstream poll)\n",
                   at(0.50), at(0.99), samples.back(), samples.size());
    }
    const auto pending = pendingDecodedFramesLocked();
    if (slotPublished_ || slotFresh_ || slotStarved_ || slotRetired_ || pending || slotPendingAtStart_) {
      const auto overwritten = slotQueueEvicted_ + slotCoalesced_ + slotReplaced_;
      ::corevideo::core::nativeVerboseLogf("[zoom-slot] published=%lld fresh=%lld overwritten=%lld (%.1f%%) "
                   "starved=%lld over %.2fs evicted=%lld coalesced=%lld replaced=%lld retired=%lld "
                   "pending_start=%lld pending_end=%lld\n",
                   slotPublished_, slotFresh_, overwritten,
                   slotPublished_ > 0 ? 100.0 * overwritten / slotPublished_ : 0.0,
                   slotStarved_, windowSec, slotQueueEvicted_, slotCoalesced_, slotReplaced_,
                   slotRetired_, slotPendingAtStart_, pending);
    }
    slotPublished_ = 0;
    slotQueueEvicted_ = 0;
    slotCoalesced_ = 0;
    slotReplaced_ = 0;
    slotRetired_ = 0;
    slotPendingAtStart_ = pending;
    slotFresh_ = 0;
    slotStarved_ = 0;
    samples.clear();
    handoffWindowBegan_ = nowTp;
  }
  return frames;
}

bool ZoomEngineRuntime::ensureStarted(const std::function<bool()>& cancelled) {
  std::shared_ptr<ZoomEngineProcessClient> client;
  std::string executablePath;
  int connectTimeoutMs = 0;
  std::uint64_t generationAtStart = 0;
  {
    std::lock_guard<EngineMutex> lock(mutex_);
    if (process_ && process_->running()) {
      return true;
    }

    // New engine process: retire lines queued for the previous (dead) process —
    // drop + log, never replay them into the new pipe — and forget per-process
    // session state so the new engine is re-initialized, re-media-started, and
    // re-subscribed from scratch.
    ++processGeneration_;
    generationAtStart = processGeneration_;
    purgeQueuedEngineSendsLocked("engine restart");
    sentSubscriptions_.clear();
    resetSubscriptionChurnLocked();
    mediaStarted_ = false;
    clearCommsLocked();
    client = std::make_shared<ZoomEngineProcessClient>();
    executablePath = config_.executablePath;
    connectTimeoutMs = config_.connectTimeoutMs;
  }
#if !defined(_WIN32)
  // A shipped core starts only an engine inside its own bundle (ShippedBuildPolicy.h); anything else
  // becomes "" here, at the one real spawn, and the start fails with the launch error below.
  executablePath = posix_exec::acceptHelperEnvironmentPath(executablePath.c_str());
#endif

  // BLOCKING: CreateProcess + engine IPC connect (seconds; bounded by
  // connectTimeoutMs). Runs with NO runtime lock held so the render/audio
  // threads' per-tick frame polls (which take mutex_) never stall behind the
  // spawn — the studio keeps compositing while the engine boots. Together with
  // the RPC server routing zoom-join around coreMutex, this closes the
  // "whole studio freezes for the length of every join" P0.
#if defined(__APPLE__)
  // A shipped core verifies the engine at its spawn. A check that only TIMED OUT (not a real refusal) is
  // retried once, after the timed-out verification finishes or 30 s; the join status says so meanwhile.
  std::string startError;
  const bool started = helper_signature::startWithTimeoutRetry(
      [&](std::string& error) {
        helper_signature::ObserveVerification observe(engineVerificationStartedMs_);
        if (client->start({executablePath, connectTimeoutMs, {}, cancelled, engineArgumentsForRole(role_)})) return true;
        error = client->lastError();
        client = std::make_shared<ZoomEngineProcessClient>();  // a fresh client for the one retry
        return false;
      },
      [this](bool retrying) { engineCheckRetrying_.store(retrying); }, std::chrono::seconds(30), cancelled, startError);
#else
  const bool started = client->start({executablePath, connectTimeoutMs, {}, cancelled, engineArgumentsForRole(role_)});
  const std::string startError = started ? std::string() : client->lastError();
#endif

  std::unique_lock<EngineMutex> lock(mutex_);
  if ((cancelled && cancelled()) || processGeneration_ != generationAtStart) {
    // Superseded mid-start (test process installed / another restart): discard
    // the freshly spawned process rather than clobbering the newer one.
    lock.unlock();
    client->terminate();
    return false;
  }
  if (!started) {
    state_.apply({ZoomEngineEventKind::Error, "error", "", "launch", startError});
    return false;
  }
  process_ = std::move(client);
  // Record the token the client generated so frame SHM reads target the same
  // per-instance region names the engine writes.
  instanceToken_ = process_->instanceToken();
  initialized_ = false;
  startReaderLocked();
  startSenderLocked();
  return true;
}

void ZoomEngineRuntime::startReaderLocked() {
  if (readerRunning_) {
    return;
  }
  readerRunning_ = true;
  reader_ = std::thread([this]() { readerLoop(); });
}

void ZoomEngineRuntime::readerLoop() {
  while (true) {
    std::shared_ptr<ZoomEngineProcessClient> process;
    std::uint64_t generation;
    {
      std::lock_guard<EngineMutex> lock(mutex_);
      // A timeout-retired helper is still read, but only so its late join
      // verdict can replace the timeout text (applyEvent takes nothing else).
      const bool lateTruthOnly = restartBeforeJoin_ && lateJoinTruthGeneration_ != 0;
      if (!readerRunning_ || (restartBeforeJoin_ && !lateTruthOnly) || !process_) {
        return;
      }
      if (!process_->running()) {
        if (!lateTruthOnly) {
          reportEngineLossLocked("Zoom SDK helper exited unexpectedly. Rejoin the meeting to restore Zoom media.");
        }
        return;
      }
      process = process_;
      generation = lateTruthOnly ? lateJoinTruthGeneration_ : processGeneration_;
    }

    auto event = process->readEvent();
    if (!event) {
      std::lock_guard<EngineMutex> lock(mutex_);
      if (readerRunning_ && !restartBeforeJoin_ && generation == processGeneration_) {
        reportEngineLossLocked("Zoom SDK helper connection lost. Rejoin the meeting to restore Zoom media.");
      }
      return;
    }
    applyEvent(*event, generation);
  }
}

std::string ZoomEngineRuntime::instanceTokenForFeed() {
  std::lock_guard<EngineMutex> lock(mutex_);
  return process_ && process_->running() ? instanceToken_ : std::string();
}

bool ZoomEngineRuntime::engineProcessRunning() {
  std::lock_guard<EngineMutex> lock(mutex_);
  return process_ && process_->running();
}

void ZoomEngineRuntime::reportEngineLossForTest(const std::string& message) {
  std::lock_guard<EngineMutex> lock(mutex_);
  reportEngineLossLocked(message);
}

void ZoomEngineRuntime::reportEngineLossLocked(const std::string& message) {
  state_.apply({ZoomEngineEventKind::Error, "error", "", "engine_disconnected", message});
  restartBeforeJoin_ = true;
  acceptJoinEvents_ = false;
  initialized_ = false;
  mediaStarted_ = false;
  ++processGeneration_; // reject video/audio work captured before helper loss
  clearDecodedFramesLocked();
  isoArrivalQueues_.clear();
  isoRingReaders_.clear();
  pendingAudio_.clear();
  closeAudioStreamsLocked();
  closeVideoStreamsLocked();
  purgeQueuedEngineSendsLocked("helper connection lost");
  clearCommsLocked();
  feedState_.reset();
  ::corevideo::core::nativeLogf("[zoom-engine] %s\n", message.c_str());
}

void ZoomEngineRuntime::applyEvent(const ZoomEngineEvent& event, std::optional<std::uint64_t> generation) {
  std::lock_guard<EngineMutex> lock(mutex_);
  if (!shuttingDown_ && restartBeforeJoin_ && lateJoinTruthGeneration_ != 0 && generation &&
      *generation == lateJoinTruthGeneration_) {
    // The ONE thing a timeout-retired helper may still tell us: why the join
    // it was running failed. Joined/roster/media from it stay quarantined.
    if (state_.applyLateJoinFailure(event)) {
      lateJoinTruthGeneration_ = 0;
    }
    return;
  }
  if (shuttingDown_ || restartBeforeJoin_ || (generation && *generation != processGeneration_)) return;
  const bool waiting = state_.meetingState() == "waiting_room";
  if (waiting && (event.kind == ZoomEngineEventKind::Participants ||
                  event.kind == ZoomEngineEventKind::ActiveSpeaker || event.kind == ZoomEngineEventKind::Frame ||
                  event.kind == ZoomEngineEventKind::Audio || event.kind == ZoomEngineEventKind::RawMediaStatus)) return;
  if (event.kind == ZoomEngineEventKind::FeedState) {
    if (event.feedState) feedState_ = *event.feedState;
    return;
  }
  if (event.kind == ZoomEngineEventKind::CommsState) {
    // Comms reports never touch the meeting/roster state machine.
    if (event.commsState) {
      if (auto comms = commsStateForNode(*event.commsState)) {
        commsState_ = std::move(*comms);
        commsDirty_ = true;
      }
    }
    return;
  }
  if (event.kind == ZoomEngineEventKind::Joined && !acceptJoinEvents_) {
    // An SDK callback may arrive after Leave was accepted. Keep the current
    // snapshot left and reassert leave rather than reviving capture.
    enqueueEngineSendLocked("leave", buildZoomEngineLeaveCommand());
    return;
  }
  const bool rejectedJoin = state_.meetingState() != "in-meeting" && ZoomEngineRuntimeState::isJoinFailure(event);
  const bool enteredWaitingRoom = !waiting && event.kind == ZoomEngineEventKind::WaitingRoom;
  const bool rosterEvent = rejectedJoin || enteredWaitingRoom || (waiting && event.kind == ZoomEngineEventKind::Joined) ||
                           event.kind == ZoomEngineEventKind::Participants ||
                           event.kind == ZoomEngineEventKind::Left;
  // #1037: detect a roster change by generation/revision. This used to build
  // two full state_.snapshot() copies per roster event while holding mutex_,
  // which the render tick's frame group (and, before #1037, its roster read)
  // waits on.
  const auto generationBefore = state_.meetingGeneration();
  const auto revisionBefore = state_.rosterRevision();
  const auto sharerBefore = rosterEvent ? state_.sharingParticipantId() : 0;
  if (rejectedJoin) {
    // Disconnecting/Ended callbacks carry no attempt ID. Publish their empty
    // roster now and retire this helper before they can erase the SDK verdict.
    state_.apply({ZoomEngineEventKind::Left});
  }
  if (rejectedJoin || (waiting && event.kind == ZoomEngineEventKind::Left)) {
    acceptJoinEvents_ = false;
    restartBeforeJoin_ = true;
  }
  if (enteredWaitingRoom || rejectedJoin) clearMeetingMediaLocked();
  state_.apply(event);
  if (rosterEvent) {
    // C03 SHARE GENERATIONS (review round 4). Share frames (shared memory +
    // a Frame event) and the roster travel separately, and the engines do not
    // order them: the Mac engine stamps frames with a new sharer before it
    // sends the roster naming them. The round-3 rule here ("the roster says
    // this person (re)started: erase their slot") therefore erased the NEW
    // share's first frame whenever it beat the roster, and on a static slide
    // no second frame ever came. Nothing in the core can tell that frame from
    // a leftover of the person's previous share by arrival order alone, so the
    // ENGINE says it: it counts every change of its one active sharer (start,
    // stop, switch, restart) and puts that count on each share Frame event
    // and on each roster.
    //
    // Invariant kept under mutex_, for every order the three can arrive in:
    //   while the roster names sharer S at generation G, the slot "share:S"
    //   is empty or holds a frame ingested under generation >= G.
    // So the consumer's rule stays "the reported sharer's retained frame is
    // live" (liveShareKeyFor), and a frame of an earlier share is never live.
    // It is kept at three points:
    //   1. here: a roster naming (S, G) drops share:S frames older than G;
    //   2. enqueueFrameEventLocked: a Frame event with a new generation drops
    //      older frames of that sharer, rejects in-flight copies (sourceEpoch)
    //      and forces a re-read, which by then holds that frame or a newer
    //      one (the engine writes shared memory BEFORE the event);
    //   3. publishVideoFrameLocked: content attributed to a generation older
    //      than the roster's for that sharer is not published at all.
    // A Program hold is unaffected: it keeps its own copy on the source bus.
    const auto sharerAfter = state_.sharingParticipantId();
    if (state_.sharingGeneration() != 0) {
      dropShareFramesOlderThanLocked(sharerAfter, state_.sharingGeneration());
    } else if (sharerAfter != 0 && sharerAfter != sharerBefore) {
      // An OLDER ENGINE (no share_generation on the wire; a current engine's
      // generation is >= 1 whenever anyone shares). Keep the round-3 rule for
      // it: the roster reports a (re)start, so this person's retained share
      // frame is dropped. That still loses a first frame that beat its roster
      // (the round-4 defect, unfixable without the generation), but an old
      // slide is never shown as the new share.
      const auto key = std::string(kZoomShareKeyPrefix) + std::to_string(sharerAfter);
      retireDecodedFrameLocked(key);
    }
  }
  if (rosterEvent && (state_.meetingGeneration() != generationBefore ||
                      state_.rosterRevision() != revisionBefore)) {
    pendingRosterFact_ = rpc::Json::Object{
        {"type", "zoom-roster-fact"}, {"roster", rawCaptureSnapshotLocked()}};
  }
  if (event.kind == ZoomEngineEventKind::Joined) {
    // Only auto-start raw media on join if the operator already enabled capture
    // (Engine On). Otherwise wait — syncSpine starts it when startCapture is set.
    if (captureRequested_) {
      (void)ensureMediaStartedLocked();
    }
  }
  if (event.kind == ZoomEngineEventKind::Frame) {
    enqueueFrameEventLocked(event);
  }
  if (event.kind == ZoomEngineEventKind::Audio) {
    ingestAudioEventLocked(event);
  }
}

void ZoomEngineRuntime::dropShareFramesOlderThanLocked(std::uint32_t participantId, std::uint64_t shareGeneration) {
  if (participantId == 0 || shareGeneration == 0) return;
  const auto key = std::string(kZoomShareKeyPrefix) + std::to_string(participantId);
  bool queued = false;
  if (const auto sync = frameSync_.find(key); sync != frameSync_.end()) {
    auto& frames = sync->second.frames;
    slotRetired_ += std::erase_if(frames, [&](const DecodedFrame& frame) {
      return frame.shareGeneration < shareGeneration;
    });
    queued = !frames.empty();
    if (!queued) frameSync_.erase(sync);
  }
  if (const auto slot = latestDecodedFrames_.find(key);
      slot != latestDecodedFrames_.end() && slot->second.shareGeneration < shareGeneration) {
    // The fetch walks latestDecodedFrames_, so a current frame still waiting
    // in the frame-sync queue needs its (now empty) slot entry kept.
    if (slot->second.i420 && !slot->second.fetched) ++slotRetired_;
    if (queued) slot->second = {};
    else latestDecodedFrames_.erase(slot);
  }
}

bool ZoomEngineRuntime::shareFrameIsStaleLocked(std::uint32_t participantId, std::uint64_t shareGeneration) const {
  return participantId != 0 && state_.sharingParticipantId() == participantId &&
         shareGeneration < state_.sharingGeneration();
}

void ZoomEngineRuntime::applyEngineEventForTest(const ZoomEngineEvent& event) { applyEvent(event); }

std::vector<std::string> ZoomEngineRuntime::isoArrivalDemandIdsForTest() {
  std::lock_guard<EngineMutex> lock(mutex_);
  std::vector<std::string> ids;
  for (const auto& entry : isoArrivalQueues_) ids.push_back(entry.first);
  std::sort(ids.begin(), ids.end());
  return ids;
}

void ZoomEngineRuntime::publishDecodedVideoFrameForTest(const std::string& participantId, std::int64_t frameId,
    std::shared_ptr<const std::vector<std::uint8_t>> i420, int width, int height,
    std::chrono::steady_clock::time_point observedAt) {
  publishDecodedVideoFrameForTest(participantId, frameId, std::move(i420), width, height, observedAt, 0);
}

void ZoomEngineRuntime::publishDecodedVideoFrameForTest(const std::string& participantId, std::int64_t frameId,
    std::shared_ptr<const std::vector<std::uint8_t>> i420, int width, int height,
    std::chrono::steady_clock::time_point observedAt, std::uint64_t shareGeneration) {
  std::lock_guard<EngineMutex> lock(mutex_);
  DecodedFrame incoming;
  incoming.i420 = std::move(i420);
  incoming.observedAt = observedAt;
  incoming.width = width;
  incoming.height = height;
  incoming.frameId = frameId;
  incoming.sourceEpoch = 1;
  incoming.sourceGeneration = 1;
  incoming.shareGeneration = shareGeneration;
  publishDecodedFrameLocked(participantId, std::move(incoming));
}

void ZoomEngineRuntime::publishDecodedVideoFrameForTest(const std::string& sourceUuid,
    const std::string& participantId, std::int64_t frameId,
    std::shared_ptr<const std::vector<std::uint8_t>> i420, int width, int height,
    std::chrono::steady_clock::time_point observedAt) {
  // A share stream registered by a Frame event publishes as the ingest does:
  // attributed to that event's sharer and generation, refused when stale.
  std::uint64_t shareGeneration = 0;
  if (isZoomShareStream(sourceUuid)) {
    std::lock_guard<EngineMutex> lock(mutex_);
    if (const auto stream = videoStreams_.find(sourceUuid); stream != videoStreams_.end()) {
      shareGeneration = stream->second.shareGeneration;
      if (shareFrameIsStaleLocked(stream->second.participantId, shareGeneration)) return;
    }
  }
  publishDecodedVideoFrameForTest(zoomDecodedFrameKey(sourceUuid, participantId), frameId, std::move(i420),
                                  width, height, observedAt, shareGeneration);
}

void ZoomEngineRuntime::retireDecodedVideoFrameForTest(const std::string& key) {
  std::lock_guard<EngineMutex> lock(mutex_);
  retireDecodedFrameLocked(key);
}

void ZoomEngineRuntime::stopReader() {
  std::shared_ptr<ZoomEngineProcessClient> process;
  {
    std::lock_guard<EngineMutex> lock(mutex_);
    readerRunning_ = false;
    process = std::move(process_);
  }
  if (process) process->terminate();
  if (reader_.joinable()) {
    reader_.join();
  }
}

void ZoomEngineRuntime::startSenderLocked() {
  std::lock_guard<std::mutex> sendLock(sendMutex_);
  if (senderRunning_) {
    return;
  }
  senderRunning_ = true;
  // One sender for the runtime's lifetime: it does not depend on any particular
  // process instance (each queued line carries its own generation + the process
  // is re-resolved per line), so it survives engine restarts.
  sender_ = std::thread([this]() { senderLoop(); });
}

// Dedicated sender thread (phase 2 increment 3): the ONLY place engine stdin is
// written. Pops one line at a time (FIFO — ordering to the engine is preserved)
// and performs the potentially blocking pipe write with NO locks held, so a
// slow/wedged engine pipe blocks only this thread — never coreMutex, never
// mutex_, never the spine/command path.
void ZoomEngineRuntime::senderLoop() {
  for (;;) {
    PendingEngineSend item;
    {
      std::unique_lock<std::mutex> sendLock(sendMutex_);
      sendCv_.wait(sendLock, [&] { return !senderRunning_ || !sendQueue_.empty(); });
      if (!senderRunning_) {
        // Shutdown: drop whatever is still queued (the process is going away).
        if (!sendQueue_.empty()) {
          noteDroppedEngineSends(sendQueue_.size(), "shutdown");
          sendQueue_.clear();
        }
        return;
      }
      item = std::move(sendQueue_.front());
      sendQueue_.pop_front();
    }

    // Resolve the target process under mutex_ (brief; no I/O). The shared_ptr
    // copy keeps the client alive across the unlocked write even if the process
    // is replaced concurrently by a restart.
    std::shared_ptr<ZoomEngineProcessClient> process;
    {
      std::lock_guard<EngineMutex> lock(mutex_);
      if (item.generation == processGeneration_ && process_) {
        process = process_;
      }
    }
    if (!process || !process->running()) {
      // The process this line was built for died or was replaced: drop + log
      // (plan increment 3 semantics — never replay into a different process).
      noteDroppedEngineSends(1, "dead or replaced engine process");
      continue;
    }

    // Blocking pipe I/O — deliberately outside every lock. Concurrent
    // process_->stop() during shutdown is the same benign teardown race the
    // reader thread has always had with its unlocked readEvent(): the client
    // object is kept alive by the shared_ptr, and process termination makes the
    // in-flight write fail rather than hang.
    const bool sent = process->sendLine(item.line);
    if (!sent) {
      applyEvent({ZoomEngineEventKind::Error, "error", "", item.context, process->lastError()}, item.generation);
    }
  }
}

void ZoomEngineRuntime::signalSenderStopAndDropQueue() {
  {
    std::lock_guard<std::mutex> sendLock(sendMutex_);
    senderRunning_ = false;
    if (!sendQueue_.empty()) {
      noteDroppedEngineSends(sendQueue_.size(), "shutdown");
      sendQueue_.clear();
    }
  }
  sendCv_.notify_all();
}

void ZoomEngineRuntime::enqueueEngineSendLocked(std::string context, std::string line) {
  if (!process_) {
    return;
  }
  {
    std::lock_guard<std::mutex> sendLock(sendMutex_);
    if (!senderRunning_) {
      noteDroppedEngineSends(1, "sender not running");
      return;
    }
    // Safety valve: with subscription dedup the steady-state queue is tiny; it
    // only grows without bound if the engine pipe is wedged, and then the whole
    // engine session is already broken — drop the OLDEST line (and log) rather
    // than grow forever. A restart clears the queue and re-subscribes anyway.
    constexpr std::size_t kMaxQueuedEngineSends = 1024;
    if (sendQueue_.size() >= kMaxQueuedEngineSends) {
      noteDroppedEngineSends(1, "queue overflow (wedged engine pipe?)");
      sendQueue_.pop_front();
    }
    sendQueue_.push_back({std::move(line), std::move(context), processGeneration_});
  }
  sendCv_.notify_one();
}

void ZoomEngineRuntime::purgeQueuedEngineSendsLocked(const char* reason) {
  std::size_t purged = 0;
  {
    std::lock_guard<std::mutex> sendLock(sendMutex_);
    for (auto it = sendQueue_.begin(); it != sendQueue_.end();) {
      if (it->generation != processGeneration_) {
        it = sendQueue_.erase(it);
        ++purged;
      } else {
        ++it;
      }
    }
  }
  if (purged > 0) {
    noteDroppedEngineSends(purged, reason);
  }
}

void ZoomEngineRuntime::noteDroppedEngineSends(std::size_t count, const char* reason) {
  const auto total = droppedEngineSends_.fetch_add(count) + count;
  ::corevideo::core::nativeLogf("[zoom-engine] dropped %zu queued engine send(s): %s (total dropped %llu)\n",
               count, reason, static_cast<unsigned long long>(total));
}

void ZoomEngineRuntime::installEngineProcessForTest(std::shared_ptr<ZoomEngineProcessClient> process) {
  std::lock_guard<EngineMutex> lock(mutex_);
  ++processGeneration_;
  purgeQueuedEngineSendsLocked("engine restart");
  sentSubscriptions_.clear();
  resetSubscriptionChurnLocked();
  mediaStarted_ = false;
  process_ = std::move(process);
  initialized_ = true;
  startSenderLocked();
}

std::size_t ZoomEngineRuntime::pendingEngineSendCountForTest() {
  std::lock_guard<std::mutex> sendLock(sendMutex_);
  return sendQueue_.size();
}

std::uint64_t ZoomEngineRuntime::droppedEngineSendCountForTest() const {
  return droppedEngineSends_.load();
}

std::string ZoomEngineRuntime::directedSpeakerId() {
  if (!configured()) {
    return {};
  }
  std::lock_guard<EngineMutex> lock(mutex_);
  return state_.directedSpeakerIdString();
}

std::optional<std::vector<std::uint32_t>> ZoomEngineRuntime::rosterIdsIfConfigured() {
  std::lock_guard<EngineMutex> lock(mutex_);
  if (config_.executablePath.empty() || !state_.hasAuthoritativeRoster()) return std::nullopt;
  return state_.participantIds();
}

std::optional<ZoomRenderView> ZoomEngineRuntime::renderViewIfConfigured() {
  if (!configured()) return std::nullopt;
  std::lock_guard<EngineMutex> lock(mutex_);
  // The multiview/monitor tally used to read the speaker from a full snapshot,
  // which advances the (purely time-driven) director first. Keep that tick.
  state_.advanceActiveSpeaker(monotonicMs());
  return ZoomRenderView{state_.floorParticipants(), state_.directedSpeakerIdString()};
}

std::vector<ZoomEngineParticipant> ZoomEngineRuntime::floorParticipants() {
  if (!configured()) return {};
  std::lock_guard<EngineMutex> lock(mutex_);
  return state_.floorParticipants();
}

void ZoomEngineRuntime::resetSubscriptionChurnLocked() {
  // Every path that resets the subscription set is a meeting-session boundary
  // (join, leave, Engine off, a new engine process): forget speaker history.
  speakerEpoch_.fetch_add(1, std::memory_order_relaxed);
  fullResolutionDemoted_ = 0;
  subscriptionChurn_.clear();
  subscriptionChurnTotal_.store(0, std::memory_order_relaxed);
}

rpc::Json ZoomEngineRuntime::subscriptionChurnState() {
  std::lock_guard<EngineMutex> lock(mutex_);
  // Keep the three video-delivery boundaries visible in the same diagnostic
  // snapshot: engine frame beacons, the shared-memory writer sequence, and the
  // last sequence the core actually published. A subscribed source can retain
  // its roster/intent while one of these boundaries stops advancing.
  const auto runtime = state_.snapshot();
  const double nowMs = static_cast<double>(runtimeElapsedMs());
  rpc::Json::Array sources;
  std::uint64_t resolutionChanges = 0, evictions = 0, unrouted = 0, videoOff = 0, departures = 0,
                subscribed = 0;
  for (const auto& [sourceUuid, entry] : subscriptionChurn_) {
    if (entry.subscribed) ++subscribed;
    if (entry.lastReason == "resolution-change") ++resolutionChanges;
    if (entry.lastReason == "cap-eviction") ++evictions;
    if (entry.lastReason == "unrouted") ++unrouted;
    if (entry.lastReason == "video-off") ++videoOff;
    if (entry.lastReason == "departure") ++departures;
    rpc::Json::Object source{
        {"sourceUuid", sourceUuid},
        {"participantId", entry.participantId},
        {"kind", entry.kind},
        {"purpose", entry.purpose},
        {"resolution", entry.resolution},
        {"subscribed", entry.subscribed},
        {"generation", static_cast<double>(entry.generation)},
        {"churn", static_cast<double>(entry.churn)},
        {"lastReason", entry.lastReason},
        {"lastChangeMs", entry.lastChangeMs},
    };
    if (entry.kind == "participant-video") {
      if (const auto stream = videoStreams_.find(sourceUuid); stream != videoStreams_.end()) {
        source.emplace("receivedWidth", static_cast<int>(stream->second.width));
        source.emplace("receivedHeight", static_cast<int>(stream->second.height));
      }
      if (const auto queue = isoArrivalQueues_.find(entry.participantId); queue != isoArrivalQueues_.end()) {
        const auto q = queue->second->stats();
        source.emplace("isoCpuArrivals", rpc::Json::Object{
            {"sourceId", "zoom:" + entry.participantId}, {"demanded", q.demanded},
            {"observed", static_cast<double>(q.observed)}, {"accepted", static_cast<double>(q.accepted)},
            {"drained", static_cast<double>(q.drained)}, {"overflowed", static_cast<double>(q.overflowed)},
            {"released", static_cast<double>(q.released)}, {"pending", static_cast<double>(q.pending)},
            {"bytes", static_cast<double>(q.bytes)}});
        if (const auto ring = isoRingReaders_.find(entry.participantId); ring != isoRingReaders_.end()) {
          const auto* region = static_cast<const ShmRegion*>(ring->second.region.get());
          const auto* header = region ? static_cast<const zoom_iso::Header*>(region->ptr) : nullptr;
          const bool observed = header && zoom_iso::load(header->epoch) == ring->second.epoch;
          source.emplace("isoRing", rpc::Json::Object{
              {"observed", observed}, {"epoch", static_cast<double>(ring->second.epoch)},
              {"written", observed ? static_cast<double>(zoom_iso::load(header->written)) : 0.0},
              {"next", static_cast<double>(ring->second.next)}, {"lost", static_cast<double>(ring->second.lost)},
              {"lostOverwritten", static_cast<double>(ring->second.reads.overwritten)},
              {"lostPublicationChanged", static_cast<double>(ring->second.reads.publicationChanged)},
              {"lostInvalidPayload", static_cast<double>(ring->second.reads.invalidPayload)},
              {"lostFormatRejected", static_cast<double>(ring->second.formatRejected)},
              {"maximumBacklog", static_cast<double>(ring->second.reads.maximumBacklog)},
              {"maximumDispatchUs", static_cast<double>(ring->second.maximumDispatchUs)},
              {"maximumCopyUs", static_cast<double>(ring->second.maximumCopyUs)}});
          source.emplace("readProfile", iso_profile::snapshot(entry.participantId + ":iso"));
          source.emplace("latestCopyProfile", iso_profile::snapshot(entry.participantId + ":latest"));
          source.emplace("readerMode", isoReaderMode());
          source.emplace("readerProfile", iso_profile::snapshot(isoReaderMode() == "combined" ? "latest" :
              "iso-worker:" + std::to_string(isoReaderMode() == "shared-iso" ? -1 : static_cast<int>(ring->second.worker))));
          source.emplace("latestReaderProfile", iso_profile::snapshot("latest"));
        }
      }
      const std::string sourceId = sourceUuid;
      const auto stats = std::find_if(runtime.subscriptions.begin(), runtime.subscriptions.end(),
                                     [&sourceId](const auto& item) { return item.sourceUuid == sourceId; });
      if (stats != runtime.subscriptions.end()) {
        source.emplace("engineFrameBeacons", static_cast<double>(stats->framesReceived));
        source.emplace("coreFramesIngested", static_cast<double>(stats->framesIngested));
        source.emplace("lastCoreFrameAgeMs", stats->lastFrameAtMs < 0.0
                                                  ? -1.0 : (std::max)(0.0, nowMs - stats->lastFrameAtMs));
        source.emplace("malformedFrameCount", static_cast<double>(stats->malformedFrameCount));
      }
      if (const auto stream = videoStreams_.find(sourceUuid); stream != videoStreams_.end()) {
        source.emplace("readerSequence", static_cast<double>(stream->second.lastSequence));
        const auto* region = static_cast<const ShmRegion*>(stream->second.regionOpaque.get());
        source.emplace("sharedMemoryMapped", region != nullptr);
        if (region) {
          source.emplace("writerSequence", static_cast<double>(
              readZoomEngineI420FrameSequence(region->ptr, region->size)));
        }
      }
    }
    sources.emplace_back(std::move(source));
  }
  return rpc::Json::Object{
      {"engine", true},
      {"sourceCount", static_cast<double>(subscriptionChurn_.size())},
      {"subscribedCount", static_cast<double>(subscribed)},
      {"totalChurn", static_cast<double>(subscriptionChurnTotal_.load(std::memory_order_relaxed))},
      {"lastResolutionChanges", static_cast<double>(resolutionChanges)},
      {"lastCapEvictions", static_cast<double>(evictions)},
      {"lastUnrouted", static_cast<double>(unrouted)},
      {"lastVideoOff", static_cast<double>(videoOff)},
      {"fullResolutionCap",
       static_cast<double>(ZoomSubscriptionResolutionPolicy::kMaxConcurrentFullResolutionCameras)},
      {"fullResolutionDemoted", static_cast<double>(fullResolutionDemoted_)},
      {"cameraMaxResolution", cameraMaxResolution_.load(std::memory_order_relaxed)},
      {"cameraMaxFps", cameraMaxFps_},
      {"lastDepartures", static_cast<double>(departures)},
      {"sdkSubscriptionEvidence", state_.subscriptionSdkEvidence()},
      {"sources", sources},
  };
}
rpc::Json ZoomEngineRuntime::rawCaptureSnapshotLocked() {
  ++fallbackTick_;
  state_.advanceActiveSpeaker(monotonicMs());
  const auto snapshot = state_.snapshot();
  rpc::Json::Array participants;
  for (const auto& participant : snapshot.participants) {
    // No `audioLevel`: the engine has no per-user level and the old
    // talking-flag constant was a fake meter (#765). Measured participant
    // meters live in audioMixSession.participants.
    rpc::Json::Object entry{
        {"userId", participantIdString(participant.id)},
        {"displayName", participant.displayName.empty() ? "Zoom User " + participantIdString(participant.id) : participant.displayName},
        {"persistentId", participant.persistentId},
        {"sourceGeneration", static_cast<double>(participant.sourceGeneration)},
        {"role", participant.isHost ? "Host" : "Guest"},
        {"isMe", participant.isMe},
        {"directorExcluded", participant.directorExcluded},
        {"rawTalking", participant.isTalking},
        {"muted", participant.isMuted},
        {"videoOn", participant.hasVideo},
        {"talking", participant.isTalking || participantIdString(participant.id) == snapshot.activeSpeakerId},
        {"sharingScreen", participant.isSharingScreen},
    };
    if (!participant.networkQuality.empty()) {
      entry.emplace("networkQuality", participant.networkQuality);
    }
    participants.emplace_back(std::move(entry));
  }

  rpc::Json::Object result{
      {"meetingState", snapshot.meetingState == "in-meeting" ? "in_meeting" : snapshot.meetingState},
      {"participants", participants},
      {"rosterEpoch", std::to_string(processGeneration_) + ":" +
                          std::to_string(snapshot.meetingGeneration) + ":" + instanceToken_},
      {"rosterRevision", static_cast<double>(snapshot.rosterRevision)},
      {"captureGeneration", captureRequested_ ? std::to_string(captureGeneration_) : ""},
      {"speakerControl", state_.speakerControlStatus()},
      {"tick", fallbackTick_},
      // Engine-reported truth (raw_media_status events), NOT the last command
      // sent: the shell's Capture state/status reads this.
      {"rawMediaActive", snapshot.rawMediaActive},
  };
  if (!snapshot.activeSpeakerId.empty()) {
    result.emplace("activeSpeakerId", snapshot.activeSpeakerId);
  }
  if (!snapshot.warnings.empty()) {
    result.emplace("warnings", stringArray(snapshot.warnings));
  }
  // A shipped core checking the engine's signature: "checking" past 2 s, "retrying" during the one retry.
  if (const auto check = engineCheckStatus(); !check.empty()) {
    result.emplace("engineCheck", check);
  }
  return result;
}

rpc::Json ZoomEngineRuntime::spineSnapshotLocked(const rpc::Json& payload, double elapsedMs) {
  state_.advanceActiveSpeaker(monotonicMs());
  const auto runtime = state_.snapshot();
  rpc::Json::Array subscriptions;
  const rpc::Json* requested = payload.get("subscriptions");
  if (requested && requested->isArray()) {
    for (const auto& request : requested->asArray()) {
      const auto participantId = request.getString("participantId");
      auto found = std::find_if(runtime.subscriptions.begin(), runtime.subscriptions.end(), [&](const auto& stats) {
        return stats.participantId == participantId && stats.kind == request.getString("kind");
      });
      const bool hasStats = found != runtime.subscriptions.end();
      subscriptions.emplace_back(rpc::Json::Object{
          {"participantId", participantId},
          {"sourceGeneration", hasStats ? static_cast<double>(found->sourceGeneration) : 0.0},
          {"kind", request.getString("kind")},
          {"purpose", request.getString("purpose")},
          {"priority", request.get("priority") ? *request.get("priority") : rpc::Json(0)},
          {"subscriptionId", request.getString("kind") + ":" + participantId + ":" + request.getString("purpose")},
          {"status", hasStats ? "subscribed" : "pending"},
          {"lastResultCode", hasStats ? "ok" : "pending"},
          {"deliveredWidth", hasStats ? static_cast<int>(found->width) : 0},
          {"deliveredHeight", hasStats ? static_cast<int>(found->height) : 0},
          {"deliveredFps", hasStats ? measuredDeliveredFps(*found) : 0},
          {"framesReceived", hasStats ? static_cast<int>(found->framesReceived) : 0},
          {"audioPacketsReceived", hasStats ? static_cast<int>(found->audioPacketsReceived) : 0},
          {"firstFrameAtMs", hasStats ? found->firstFrameAtMs : -1.0},
          {"lastFrameAtMs", hasStats ? found->lastFrameAtMs : -1.0},
          {"firstFrameDelayMs", hasStats ? found->firstFrameDelayMs : -1.0},
          {"lastFrameAgeMs", hasStats ? found->lastFrameAgeMs : -1.0},
          {"lastFrameId", hasStats ? static_cast<int>(found->lastFrameId) : 0},
          {"frameFresh", hasStats ? found->frameFresh : false},
          {"staleFrameCount", hasStats ? static_cast<int>(found->staleFrameCount) : 0},
          {"malformedFrameCount", hasStats ? static_cast<int>(found->malformedFrameCount) : 0},
      });
    }
  }

  return rpc::Json::Object{
      {"meetingState", runtime.meetingState},
      {"sdkVersion", "zoom-engine"},
      {"rawMediaActive", runtime.rawMediaActive},
      {"participantCount", static_cast<int>(runtime.participants.size())},
      {"activeSpeakerId", runtime.activeSpeakerId},
      {"screenShareParticipantId", runtime.screenShareParticipantId},
      {"participants", state_.participantsJson()},
      {"rosterEpoch", std::to_string(processGeneration_) + ":" +
                          std::to_string(runtime.meetingGeneration) + ":" + instanceToken_},
      {"rosterRevision", static_cast<double>(runtime.rosterRevision)},
      {"captureGeneration", captureRequested_ ? std::to_string(captureGeneration_) : ""},
      {"subscriptions", subscriptions},
      {"recording",
       rpc::Json::Object{
           {"evidence",
            rpc::Json::Object{
                {"programFramesWritten", 0},
                {"isoFramesWritten", 0},
                {"audioPacketsObserved", 0},
                {"subscribedVideoFeeds", static_cast<int>(runtime.subscriptions.size())},
            }},
       }},
      {"warnings", stringArray(runtime.warnings)},
      {"events", stringArray(runtime.events)},
  };
}

bool ZoomEngineRuntime::ensureMediaStartedLocked() {
  if (mediaStarted_ || !process_ || !process_->running()) {
    return mediaStarted_;
  }
  if (state_.snapshot().meetingState != "in-meeting") {
    return false;
  }
  // Async send; optimistic. If the pipe write later fails, the sender applies an
  // Error event (stage "start_media"), and a process restart resets mediaStarted_
  // in ensureStarted.
  enqueueEngineSendLocked("start_media", buildZoomEngineStartMediaCommand());
  mediaStarted_ = true;
  return true;
}

void ZoomEngineRuntime::enqueueFrameEventLocked(const ZoomEngineEvent& event) {
  if (event.sourceUuid.empty() || event.participantId == 0 || event.width == 0 || event.height == 0) {
    state_.recordFrameIngestFailure(event.sourceUuid, event.participantId, "frame event missing source, participant, width, or height");
    return;
  }
  // Video-beacon fix: the event REGISTERS the stream (and primes an immediate
  // read); steady-state frame reads happen on the render poll with the region
  // held open, gated by a header-sequence peek. Per-event full-frame copies
  // under the core lock were the measured queue-drowning source
  // (zoom-media-spine-sync queueWait 3.7s in soak run 10).
  auto& ref = videoStreams_[event.sourceUuid];
  const bool shareStream = isZoomShareStream(event.sourceUuid);
  const auto sourceGeneration = state_.sourceGenerationForParticipant(event.participantId);
  const bool retiredSource = ref.sourceGeneration != sourceGeneration || ref.participantId != event.participantId;
  // C03: a share stream follows "whoever is sharing", so its participant can
  // change under one uuid. The old sharer's "share:<old>" slot must not be left
  // behind, or Program would keep (or later resurface) the previous share.
  if (shareStream && ref.participantId != 0 && ref.participantId != event.participantId) {
    const auto oldKey = zoomDecodedFrameKey(event.sourceUuid, std::to_string(ref.participantId));
    retireDecodedFrameLocked(oldKey);
  }
  if (!ref.preparationLifetime || retiredSource)
    ref.preparationLifetime = nextVideoSourceEpoch.fetch_add(1);
  if (ref.width != event.width || ref.height != event.height ||
      ref.sourceGeneration != sourceGeneration || ref.participantId != event.participantId) {
    ref.regionOpaque.reset();  // shared_ptr deleter closes the mapping
    ref.lastSequence = 0;
    ref.frameRateBudget = {};
    ref.sourceEpoch = nextVideoSourceEpoch.fetch_add(1);
    if (retiredSource && !shareStream) {  // ISO queues belong to the camera
      if (const auto queue = isoArrivalQueues_.find(std::to_string(event.participantId)); queue != isoArrivalQueues_.end()) {
        queue->second->require(false);
        queue->second->require(true);
      }
    }
  }
  // `>`: generations only move forward within one engine process (streams are
  // dropped at leave, engine loss and join), so an out-of-order older event
  // can never move the attribution backwards.
  if (shareStream && event.shareGeneration > ref.shareGeneration) {
    // C03: frames of a NEW share (see applyEvent). Whatever this sharer's
    // slot still holds from an earlier share goes; a copy already in flight
    // is rejected by the epoch; and the region is re-read from scratch: the
    // engine wrote this event's frame before sending the event, so that read
    // returns this frame or a newer one, never an older one.
    dropShareFramesOlderThanLocked(event.participantId, event.shareGeneration);
    ref.lastSequence = 0;
    ref.sourceEpoch = nextVideoSourceEpoch.fetch_add(1);
    ref.shareGeneration = event.shareGeneration;
  }
  ref.participantId = event.participantId;
  ref.sourceGeneration = sourceGeneration;
  ref.width = event.width;
  ref.height = event.height;
  ensureVideoIngestThreadLocked();
}

void ZoomEngineRuntime::ensureVideoIngestThreadLocked() {
  if (shuttingDown_ || videoIngestThread_.joinable()) {
    return;
  }
  videoIngestRun_.store(true, std::memory_order_release);
  videoIngestThread_ = std::thread([this] { videoIngestLoop(); });
  const auto mode = isoReaderMode();
  if (mode == "combined") return;
  if (mode == "shared-iso") {
    isoIngestThreads_[0] = std::thread([this] { isoIngestLoop(-1); });
    return;
  }
  for (size_t worker = 0; worker < isoIngestThreads_.size(); ++worker)
    isoIngestThreads_[worker] = std::thread([this, worker] { isoIngestLoop(static_cast<int>(worker)); });
}

void ZoomEngineRuntime::videoIngestLoop() {
  // Poll interval is pure ADDED LATENCY: a frame written to shared memory sits
  // unseen for up to this long before the ingest thread notices it. At 8ms that
  // was ~4ms average of dead time on every source, on a 16.7ms frame budget.
  // The locked peek is a 16-byte sequence read per stream and the expensive
  // snapshot only runs when a sequence actually changed, so polling faster costs
  // almost nothing: 2ms bounds the miss at ~1ms average (measured: no change in
  // render cost, ingest stage stays ~0.05ms).
  constexpr auto kVideoIngestPollMs = std::chrono::milliseconds(2);
  while (videoIngestRun_.load(std::memory_order_acquire)) {
    iso_profile::Scope iteration("latest", iso_profile::Iteration);
    drainVideoStreamsThreePhase({}, {}, isoReaderMode() == "combined" ? VideoDrain::Both : VideoDrain::Latest);
    iso_profile::Scope sleeping("latest", iso_profile::Sleep);
    std::this_thread::sleep_for(kVideoIngestPollMs);
  }
}

void ZoomEngineRuntime::isoIngestLoop(int worker) {
  const auto label = "iso-worker:" + std::to_string(worker);
  while (videoIngestRun_.load(std::memory_order_acquire)) {
    iso_profile::Scope iteration(label, iso_profile::Iteration);
    drainVideoStreamsThreePhase({}, {}, VideoDrain::Iso, worker);
    iso_profile::Scope sleeping(label, iso_profile::Sleep);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

void ZoomEngineRuntime::drainVideoStreamsThreePhase(const std::function<void()>& afterCapture,
                                                  const std::function<void()>& beforePublish,
                                                  VideoDrain branch, int isoWorker) {
  // Phase 1 (locked, cheap): open missing regions, peek sequences, collect
  // the streams that have a NEW complete frame. shared_ptr region holders let
  // phase 2 read safely even if a leave/reset drops the stream meanwhile.
  struct SnapshotJob {
    std::string uuid;
    std::shared_ptr<void> holder;
    ShmRegion* region = nullptr;
    std::uint32_t participantId = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t sequence = 0;
    bool buildThumbnail = false;
    bool probeLumaRange = false;
    std::uint64_t generation = 0;
    std::uint64_t sourceEpoch = 0;
    std::uint64_t preparationLifetime = 0;
    std::uint64_t sourceGeneration = 0;
    std::shared_ptr<void> ringHolder;
    uint32_t ringEpoch = 0, ringNext = 0;
    std::chrono::steady_clock::time_point ringCapturedAt{};
  };
  // Thumbnail-event pace: ~2/s per participant is plenty for the shell's roster
  // thumbs; the full-res I420 tap below feeds the compositor EVERY frame.
  constexpr std::int64_t kThumbnailEmitIntervalMs = 500;
  std::vector<SnapshotJob> jobs;
  const auto profileLabel = branch == VideoDrain::Iso ? "iso-worker:" + std::to_string(isoWorker) : "latest";
  {
    iso_profile::Scope waiting(profileLabel, iso_profile::CaptureWait);
    std::lock_guard<EngineMutex> lock(mutex_);
    waiting.finish();
    iso_profile::Scope holding(profileLabel, iso_profile::CaptureHold);
    for (auto& [uuid, ref] : videoStreams_) {
      if (branch == VideoDrain::Iso && isoWorker >= 0) {
        const auto reader = isoRingReaders_.find(std::to_string(ref.participantId));
        if (reader == isoRingReaders_.end() || reader->second.worker != static_cast<uint32_t>(isoWorker)) continue;
      }
      if (ref.participantId == 0 || (branch == VideoDrain::Iso ? !ref.preparationLifetime : (ref.width == 0 || ref.height == 0))) {
        continue;
      }
      if (branch != VideoDrain::Iso && !ref.regionOpaque) {
        auto* opened = new ShmRegion();
        if (!shm_region_open_read(*opened, zoomEngineVideoSharedMemoryName(uuid, instanceToken_),
                                  zoomEngineI420FrameByteSize(ref.width, ref.height))) {
          delete opened;
          // LOUD past ~2s of consecutive failures (this path polls at render
          // rate). "Not created yet" is normal for the first few polls; a
          // stream that has announced dimensions but stays unmappable is a
          // frozen source, and this used to retry in complete silence.
          if (++ref.regionOpenFailures == 120 || ref.regionOpenFailures % 600 == 0) {
            ::corevideo::core::nativeLogf("[zoom-ingest] %s: video shm STILL unmappable after %d polls "
                         "(%ux%u announced) — source is frozen, engine region missing or undersized\n",
                         uuid.c_str(), ref.regionOpenFailures, ref.width, ref.height);
          }
          continue;  // retry next poll
        }
        ref.regionOpenFailures = 0;
        ref.regionOpaque = std::shared_ptr<void>(opened, [](void* pointer) {
          auto* region = static_cast<ShmRegion*>(pointer);
          shm_region_destroy(*region);
          delete region;
        });
      }
      auto* region = static_cast<ShmRegion*>(ref.regionOpaque.get());
      const auto sequence = branch != VideoDrain::Iso && region
          ? readZoomEngineI420FrameSequence(region->ptr, region->size) : 0;
      const auto nowMs = runtimeElapsedMs();
      // A share never emits a thumbnail (keyed by participant, it would replace
      // the camera's roster thumb), so it never pays to build one either (C03).
      const bool buildThumbnail = !isZoomShareStream(uuid) && thumbnailDemand_.load(std::memory_order_relaxed) &&
          (ref.lastThumbnailEmitMs < 0 || nowMs - ref.lastThumbnailEmitMs >= kThumbnailEmitIntervalMs);
      if (sequence && !(sequence & 1u) && sequence != ref.lastSequence)
        jobs.push_back({uuid, ref.regionOpaque, region, ref.participantId, ref.width, ref.height, sequence,
                        buildThumbnail, !ref.lumaRangeProbed, processGeneration_, ref.sourceEpoch, ref.preparationLifetime, ref.sourceGeneration});
      // ISO has its own job/cursor. Missing or slow ISO must never freeze Program.
      // The demand arms this exact camera UUID. Other streams for the same
      // participant (share, or a retired auto stand-in) must not reuse its
      // already-mapped ring/cursor and publish the same pictures again.
      if (branch != VideoDrain::Latest && process_ &&
          uuid == "participant-video-" + std::to_string(ref.participantId) + "-camera" &&
          isoArrivalQueues_.contains(std::to_string(ref.participantId))) {
        auto& ring = isoRingReaders_.at(std::to_string(ref.participantId));
        if (!ring.region) {
          auto opened = std::make_unique<ShmRegion>();
          if (shm_region_open_read(*opened, zoomEngineVideoSharedMemoryName(uuid, instanceToken_) + "-iso", zoomEngineIsoVideoRingByteSize()))
            ring.region = std::shared_ptr<void>(opened.release(), [](void* p) { auto* r = static_cast<ShmRegion*>(p); shm_region_destroy(*r); delete r; });
        }
        if (!ring.region) continue;
        const auto* header = static_cast<const zoom_iso::Header*>(static_cast<const ShmRegion*>(ring.region.get())->ptr);
        if (zoom_iso::load(header->epoch) != ring.epoch || zoom_iso::load(header->written) == ring.next) continue;
        jobs.push_back({uuid, ref.regionOpaque, region, ref.participantId, ref.width, ref.height, sequence,
                        false, false, processGeneration_, ref.sourceEpoch, ref.preparationLifetime, ref.sourceGeneration});
        jobs.back().ringHolder = ring.region; jobs.back().ringEpoch = ring.epoch; jobs.back().ringNext = ring.next;
        jobs.back().ringCapturedAt = std::chrono::steady_clock::now();
      }
    }
  }

  if (afterCapture) afterCapture();
  // Phase 2 (UNLOCKED, heavy): full I420 copy + thumbnail conversion per new
  // frame. The seqlock inside the snapshot re-validates against tearing.
  struct SnapshotResult {
    SnapshotJob job;
    std::optional<ZoomEngineRgbaFrame> frame;
    std::shared_ptr<const std::vector<std::uint8_t>> i420Shared;
    std::chrono::steady_clock::time_point observedAt{};
    LumaRangeProbe lumaRange;
    std::shared_ptr<CpuSourceGpuView> preparedGpu;
    rpc::Json thumbnailEvent;
    uint32_t ringNext = 0;
    size_t ringLost = 0;
    ZoomIsoRingReadEvidence ringReads;
    uint64_t ringDispatchUs = 0, ringCopyUs = 0;
  };
  std::vector<SnapshotResult> results;
  results.reserve(jobs.size());
  for (auto& job : jobs) {
    const auto firstResult = results.size();
    if (job.ringHolder) {
      const auto* region = static_cast<const ShmRegion*>(job.ringHolder.get());
      std::vector<ZoomIsoVideoArrival> arrivals;
      auto next = job.ringNext;
      ZoomIsoRingReadEvidence reads;
      const auto copyStarted = std::chrono::steady_clock::now();
      const auto lost = readZoomEngineIsoVideoRing(region->ptr, region->size, job.ringEpoch,
          next, job.uuid, job.participantId, job.buildThumbnail, arrivals, &reads);
      const auto copyFinished = std::chrono::steady_clock::now();
      if (arrivals.empty() && !lost) continue; // awaiting the requested helper epoch
      for (auto& arrival : arrivals) {
        results.push_back({job, std::move(arrival.frame)});
        results.back().observedAt = std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(arrival.captured100ns * 100)));
      }
      if (results.size() == firstResult) results.push_back({job, std::nullopt});
      for (auto i = firstResult; i < results.size(); ++i) results[i].ringNext = next;
      results[firstResult].ringLost = lost;
      results[firstResult].ringReads = reads;
      results[firstResult].ringDispatchUs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(copyStarted - job.ringCapturedAt).count());
      results[firstResult].ringCopyUs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(copyFinished - copyStarted).count());
    } else {
      results.push_back({job, readZoomEngineI420FrameSnapshot(job.region->ptr, job.region->size, job.uuid,
          job.participantId, 640, 360, job.buildThumbnail)});
      results.back().observedAt = std::chrono::steady_clock::now();
    }
    for (auto index = firstResult; index < results.size(); ++index) {
    auto& thumbnailResult = results[index];
    if (thumbnailResult.frame && !thumbnailResult.frame->rgba.empty()) {
      ZoomHandoffCpuScope thumbnailTiming(profileVideoHandoff_, "thumbnail-package-off-lock");
      const auto thumbnailStarted = thumbnailTiming.thumbnailStarted();
      const auto& frame = *thumbnailResult.frame;
      thumbnailResult.thumbnailEvent = rpc::Json::Object{
          {"type", "zoom-video-frame"}, {"frame", rpc::Json::Object{
          {"participantId", frame.participantId}, {"width", static_cast<int>(frame.width)},
          {"height", static_cast<int>(frame.height)}, {"frameId", static_cast<int>(frame.frameId)},
          {"observedAtMs", runtimeElapsedMs()},
          {"emitWallMs", static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::system_clock::now().time_since_epoch()).count())},
          {"bgraBase64", base64Encode(frame.rgba.data(), frame.rgba.size())}}}};
      thumbnailTiming.thumbnailFinished(thumbnailStarted);
    }
    // Take ownership of the decoded I420 into its shared buffer HERE, while
    // UNLOCKED. This used to happen in the publish phase under mutex_, where it
    // copy-constructed the whole plane set (~3.1MB per 1080p participant). The
    // render thread calls latestDecodedVideoFrames() while holding coreMutex, so
    // it blocked behind that memcpy — ~7ms of a 10x1080p tick, 12ms while
    // recording. Moving it out leaves the publish phase a pointer store, which
    // is what "Phase 3 (locked, cheap)" always claimed to be.
    auto& result = thumbnailResult;
    if (result.frame && !result.frame->i420.empty()) {
      if (job.ringHolder && qaIsoCounterEnabled())
        paintDeliveryCounter(result.frame->i420.data(), result.frame->i420.size(),
            result.frame->i420Width, result.frame->i420Height, result.frame->i420Width,
            static_cast<uint32_t>(result.frame->frameId));
      result.i420Shared =
          std::make_shared<const std::vector<std::uint8_t>>(std::move(result.frame->i420));
      if (i420Preparation_ && !job.ringHolder) {
        iso_profile::Scope preparing(profileLabel, iso_profile::Prepare);
        // Keyed like the decoded slot so a share and its sharer's camera never
        // supersede each other's prepared GPU view (C03).
        result.preparedGpu = i420Preparation_->offer(zoomDecodedFrameKey(job.uuid, result.frame->participantId),
          job.sourceEpoch, result.frame->frameId,
          std::chrono::duration_cast<std::chrono::nanoseconds>(result.observedAt.time_since_epoch()).count() / 100,
          result.frame->i420Width, result.frame->i420Height, result.i420Shared, job.preparationLifetime);
      }
      if (job.probeLumaRange && result.i420Shared->size() >=
                                    static_cast<std::size_t>(job.width) * job.height) {
        result.lumaRange = probeLumaRange(result.i420Shared->data(), job.width, job.height,
                                          job.width, 8);
      }
    }
    }
  }

  if (beforePublish) beforePublish();
  // Phase 3 (locked, cheap): publish only into the captured stream generation.
  ZoomHandoffCpuScope timing(profileVideoHandoff_, "publish-batch");
  iso_profile::Scope waiting(profileLabel, iso_profile::PublishWait);
  std::lock_guard<EngineMutex> lock(mutex_);
  waiting.finish();
  iso_profile::Scope holding(profileLabel, iso_profile::PublishHold);
  timing.acquired();
  const auto rejectStale = [&] {
    ++staleVideoPublications_;
    if (staleVideoPublications_ == 1 || staleVideoPublications_ % 100 == 0)
      ::corevideo::core::nativeLogf("[zoom-ingest] stale publication rejected count=%llu; obsolete copy discarded\n",
          static_cast<unsigned long long>(staleVideoPublications_));
  };
  for (auto& result : results) {
    auto stream = videoStreams_.find(result.job.uuid);
    const bool iso = bool(result.job.ringHolder);
    if (shuttingDown_ || restartBeforeJoin_ || result.job.generation != processGeneration_ ||
        stream == videoStreams_.end() ||
        stream->second.participantId != result.job.participantId ||
        (iso ? (stream->second.preparationLifetime != result.job.preparationLifetime ||
                stream->second.sourceGeneration != result.job.sourceGeneration) :
               (stream->second.regionOpaque != result.job.holder ||
                stream->second.sourceEpoch != result.job.sourceEpoch ||
                stream->second.width != result.job.width || stream->second.height != result.job.height))) {
      rejectStale();
      continue;  // leave, resize, remap, or helper retirement while copying
    }
    if (result.job.ringHolder) {
      const auto it = isoRingReaders_.find(std::to_string(result.job.participantId));
      if (it == isoRingReaders_.end() || it->second.epoch != result.job.ringEpoch || it->second.region != result.job.ringHolder) {
        rejectStale(); continue;
      }
      it->second.next = result.ringNext;
      it->second.lost += result.ringLost;
      it->second.reads.overwritten += result.ringReads.overwritten;
      it->second.reads.publicationChanged += result.ringReads.publicationChanged;
      it->second.reads.invalidPayload += result.ringReads.invalidPayload;
      it->second.reads.maximumBacklog = (std::max)(it->second.reads.maximumBacklog, result.ringReads.maximumBacklog);
      it->second.maximumDispatchUs = (std::max)(it->second.maximumDispatchUs, result.ringDispatchUs);
      it->second.maximumCopyUs = (std::max)(it->second.maximumCopyUs, result.ringCopyUs);
    }
    if (!result.frame) {
      state_.recordFrameIngestFailure(result.job.uuid, result.job.participantId,
                                      "shared memory snapshot was incomplete, stale, or malformed");
      continue;
    }
    // ISO frames have a validated, self-describing header. A latest-picture
    // remap/format beacon cannot invalidate the same participant's arrivals.
    if ((!iso && (result.frame->i420Width != result.job.width || result.frame->i420Height != result.job.height)) ||
        result.frame->participantId != participantIdString(result.job.participantId)) {
      if (result.job.ringHolder) {
        auto& ring = isoRingReaders_.at(std::to_string(result.job.participantId));
        ++ring.lost; ++ring.formatRejected;
      }
      rejectStale();
      continue; // A resized SHM header arrived before its matching stream beacon.
    }
    // The writer may advance between the cheap peek and the validated copy.
    // Consume the sequence we actually copied, never the earlier peek.
    if (!result.job.ringHolder) stream->second.lastSequence = static_cast<std::uint32_t>(result.frame->frameId);
    if (result.job.probeLumaRange && result.lumaRange.sampled > 0) {
      stream->second.lumaRangeProbed = true;
      ::corevideo::core::nativeLogf("[zoom-color] source=%s participant=%u requested=bt709-full "
                   "luma_min=%u luma_max=%u below16=%u above235=%u sampled=%u\n",
                   result.job.uuid.c_str(), result.job.participantId,
                   static_cast<unsigned>(result.lumaRange.minimum),
                   static_cast<unsigned>(result.lumaRange.maximum),
                   result.lumaRange.below16, result.lumaRange.above235,
                   result.lumaRange.sampled);
    }
    publishVideoFrameLocked(result.job.uuid, stream->second, *result.frame,
                            std::move(result.i420Shared), result.observedAt, std::move(result.preparedGpu), std::move(result.thumbnailEvent), &timing, bool(result.job.ringHolder));
    ++videoPublishedSinceLog_;
  }
  const auto now = std::chrono::steady_clock::now();
  const double seconds = std::chrono::duration<double>(now - videoPublishLogStamp_).count();
  if (seconds >= 2.0) {
    ::corevideo::core::nativeVerboseLogf("[zoom-ingest] %.0f frames/s accepted into core; stale_publications=%llu\n",
        videoPublishedSinceLog_ / seconds, static_cast<unsigned long long>(staleVideoPublications_));
    videoPublishedSinceLog_ = 0;
    videoPublishLogStamp_ = now;
  }
}

void ZoomEngineRuntime::publishVideoFrameLocked(
    const std::string& uuid, VideoStreamRef& ref, const ZoomEngineRgbaFrame& frame,
    std::shared_ptr<const std::vector<std::uint8_t>> i420,
    std::chrono::steady_clock::time_point observedAt, std::shared_ptr<CpuSourceGpuView> preparedGpu,
    rpc::Json thumbnailEvent, ZoomHandoffCpuScope* timing, bool isoOnly) {
  // C03: a share's decoded slot is "share:<pid>", never the sharer's camera
  // slot. The format fact and the thumbnail event are keyed by participant id
  // and describe the CAMERA, so a share writes neither; ISO is camera-only.
  const bool shareStream = isZoomShareStream(uuid);
  if (isoOnly && shareStream) {
    return;
  }
  // C03: content read before its own Frame event is attributed to the previous
  // generation. When the roster already names this sharer at a newer one, it
  // is not published (see applyEvent); the event re-reads it.
  if (shareStream && shareFrameIsStaleLocked(ref.participantId, ref.shareGeneration)) {
    return;
  }
  if (isoOnly) {
    if (auto it = isoArrivalQueues_.find(frame.participantId); it != isoArrivalQueues_.end()) {
      VideoFrame arrival;
      arrival.participantId = frame.participantId;
      arrival.width = arrival.i420Width = static_cast<int>(frame.i420Width);
      arrival.height = arrival.i420Height = static_cast<int>(frame.i420Height);
      // Recording identity follows the participant lifetime, independently of
      // texture generations created for latest-picture format changes.
      arrival.frameId = frame.frameId; arrival.sourceEpoch = ref.preparationLifetime;
      arrival.sourceGeneration = ref.sourceGeneration; arrival.i420 = std::move(i420);
      arrival.captureTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(observedAt.time_since_epoch()).count() / 100;
      if (qaIsoCounterEnabled())
        traceQaIsoArrival("zoom:" + arrival.participantId, arrival.sourceEpoch, arrival.frameId,
            arrival.captureTimestamp100ns, arrival.width, arrival.height);
      it->second->offer(arrival);
    }
    return;
  }
  state_.recordFrameIngestSuccess(uuid, ref.participantId, ref.width, ref.height, frame.frameId,
                                  runtimeElapsedMs(), ref.sourceGeneration);

  // The inspector needs the negotiated source format when the ingest observes
  // it, rather than waiting for the next 500 ms spine snapshot. Coalesce to
  // five small facts/s/source; snapshots still repair dropped facts and stalls.
  const auto formatAtMs = runtimeElapsedMs();
  if (!shareStream && (ref.lastFormatEmitMs < 0 || formatAtMs - ref.lastFormatEmitMs >= 200)) {
    ref.lastFormatEmitMs = formatAtMs;
    const auto snapshot = state_.snapshot();
    const auto stats = std::find_if(snapshot.subscriptions.begin(), snapshot.subscriptions.end(),
        [&](const auto& item) { return item.sourceUuid == uuid; });
    if (stats != snapshot.subscriptions.end() && measuredDeliveredFps(*stats) > 0) {
      pendingSourceFormatEvents_.insert_or_assign(stats->participantId, rpc::Json::Object{
          {"type", "zoom-source-format"},
          {"format", rpc::Json::Object{
              {"participantId", stats->participantId},
              {"rosterEpoch", std::to_string(processGeneration_) + ":" +
                                  std::to_string(snapshot.meetingGeneration) + ":" + instanceToken_},
              {"sourceGeneration", static_cast<double>(stats->sourceGeneration)},
              {"width", static_cast<int>(stats->width)},
              {"height", static_cast<int>(stats->height)},
              {"fps", measuredDeliveredFps(*stats)},
              {"frameId", static_cast<int>(stats->lastFrameId)},
              {"frameAtMs", stats->lastFrameAtMs},
          }},
      });
    }
  }

  // The Format fact above tracks frames delivered by Zoom. The optional
  // operator ceiling applies only to local camera playout; it cannot change
  // Zoom transport or decoder cadence. Screen share is independent.
  if (uuid.rfind("participant-video-", 0) == 0 &&
      !ref.frameRateBudget.accept(static_cast<double>(formatAtMs), cameraMaxFps_))
    return;

  // Tap the full-resolution I420 planes for the compositor without disturbing
  // the stdout/event queue below that feeds the WinUI multiview tiles.
  if (!frame.participantId.empty() && frame.i420Width > 0 && frame.i420Height > 0 && i420 &&
      !i420->empty()) {
    const auto decodedKey = zoomDecodedFrameKey(uuid, frame.participantId);
    DecodedFrame incoming;
    incoming.i420 = std::move(i420);
    incoming.observedAt = observedAt;
    incoming.width = static_cast<int>(frame.i420Width);
    incoming.height = static_cast<int>(frame.i420Height);
    incoming.frameId = static_cast<std::int64_t>(frame.frameId);
    incoming.sourceEpoch = ref.sourceEpoch;
    incoming.sourceGeneration = ref.sourceGeneration;
    incoming.shareGeneration = shareStream ? ref.shareGeneration : 0;
    incoming.preparedGpu = std::move(preparedGpu);

    publishDecodedFrameLocked(decodedKey, std::move(incoming));
  }

  // Thumbnail-throttled frames carry only the I420 tap (above) — no event. The
  // pace decision lives in the phase-1 peek (VideoStreamRef.lastThumbnailEmitMs).
  if (frame.rgba.empty() || shareStream) {
    return;
  }
  ref.lastThumbnailEmitMs = runtimeElapsedMs();

  // LATEST-WINS cap (see the pre-beacon history: unbounded, this queue once
  // accumulated tens of seconds of stale frames).
  constexpr std::size_t kMaxPendingZoomFrameEvents = 16;
  if (pendingFrameEvents_.size() >= kMaxPendingZoomFrameEvents) {
    pendingFrameEvents_.erase(pendingFrameEvents_.begin());
  }
  pendingFrameEvents_.emplace_back(std::move(thumbnailEvent));
}

void ZoomEngineRuntime::ingestAudioEventLocked(const ZoomEngineEvent& event) {
  // Two Zoom audio stream kinds (owner requirement 2026-07-05):
  //  - ISO per-participant streams ("participant-audio-*", isolate_audio) -
  //    NOTE Zoom gates these server-side (silence suppression: packets stop
  //    and resume between talk bursts), so they are inherently choppy for
  //    non-active speakers.
  //  - The MEETING MIX ("meeting-audio-*", its own raw-audio target) -
  //    continuous, Zoom-processed program audio.
  //    Ingested as the dedicated "zoom-mix" source so it gets its own
  //    mixer row and routing without depending on any video subscription.
  const bool isIso = event.sourceUuid.rfind("participant-audio-", 0) == 0;
  const bool isMix = event.sourceUuid.rfind("meeting-audio-", 0) == 0;
  //  - #1460: SCREEN-SHARE AUDIO ("screen-share-audio-*", share_audio) - the
  //    sharer's computer sound, ingested as the dedicated "zoom-share-audio"
  //    source. Keyed by the subscription, never by the sharer: the beacon's
  //    participant id is the synthetic 0 (a diagnostic sharer id may appear),
  //    and a sharer change continues on the same ring under the same key.
  const bool isShare = event.sourceUuid.rfind("screen-share-audio-", 0) == 0;
  // Mix is keyed at synthetic participant id 0 (#465): Zoom's mixed callback
  // has no user id, and dropping pid==0 left zoom-mix with no PCM. Isolate
  // still requires a real Zoom user id.
  if (event.byteLength == 0 || (!isIso && !isMix && !isShare) ||
      (event.participantId == 0 && isIso)) {
    return;
  }
  // #1460: a share-audio event the engine wrote before it saw our unsubscribe
  // can arrive after it. Re-registering would reopen the dying ring (replaying
  // the ended share) and leave the next share on that dead mapping and cursor.
  if (isShare && sentSubscriptions_.find(event.sourceUuid) == sentSubscriptions_.end()) {
    return;
  }

  // Z2b: the pipe event only REGISTERS the stream (and primes an immediate
  // drain); steady-state draining happens on the 50Hz poll with the region
  // held open - the per-event open/drain/close cycle lost hundreds of
  // packets per source at 500 events/s (soak-measured).
  if (isMix && event.sourceUuid != mixStreamUuid_) {
    // ONE live mix stream at a time. Production now keys mix at a stable
    // synthetic id, so roster order no longer churns the uuid; handover still
    // applies if the uuid ever changes while commands cross the engine pipe.
    // Never interleave two mix rings into zoom-mix.
    // draining into pendingAudio_["zoom-mix"] interleave two different
    // signals packet-by-packet (soak run 11: phase chaos at every packet
    // seam). Speaker changes hand the mix over sequentially instead.
    if (!mixStreamUuid_.empty()) {
      closeAudioStreamLocked(mixStreamUuid_);
    }
    mixStreamUuid_ = event.sourceUuid;
  }
  if (isShare && event.sourceUuid != shareStreamUuid_) {
    // #1460: ONE live share-audio stream, the same handover rule as the mix.
    if (!shareStreamUuid_.empty()) {
      closeAudioStreamLocked(shareStreamUuid_);
    }
    shareStreamUuid_ = event.sourceUuid;
  }
  auto& ref = audioStreams_[event.sourceUuid];
  ref.pendingKey = isIso   ? std::to_string(event.participantId)
                   : isMix ? std::string("zoom-mix")
                           : std::string("zoom-share-audio");
  drainAudioStreamLocked(event.sourceUuid, ref);
}

void ZoomEngineRuntime::closeAudioStreamLocked(const std::string& uuid) {
  auto stream = audioStreams_.find(uuid);
  if (stream == audioStreams_.end()) {
    return;
  }
  if (stream->second.regionOpaque != nullptr) {
    auto* stale = static_cast<ShmRegion*>(stream->second.regionOpaque);
    shm_region_destroy(*stale);
    delete stale;
  }
  audioStreams_.erase(stream);
}

// Z2b: drain every packet available in one stream's ring into its pending
// buffer. Called on the 50Hz poll with the region held OPEN - the previous
// per-pipe-event open/drain/close cycle could not keep up with 100 events/s
// per stream and the rings lapped the reader (soak-measured: hundreds of
// packets lost per source = tick-sized phase splices).
void ZoomEngineRuntime::drainAudioStreamLocked(const std::string& uuid, AudioStreamRef& ref) {
  if (ref.regionOpaque == nullptr) {
    auto* region = new ShmRegion();
    if (!shm_region_open_read(*region, zoomEngineAudioSharedMemoryName(uuid, instanceToken_),
                              zoomEngineAudioRingByteSize())) {
      delete region;
      return;  // ring not created yet; retry next poll
    }
    ref.regionOpaque = region;
  }
  auto* region = static_cast<ShmRegion*>(ref.regionOpaque);
  auto& pending = pendingAudio_[ref.pendingKey];
  std::vector<ZoomEnginePcmAudioChunk> chunks;
  const auto lost = readZoomEnginePcmAudioRing(region->ptr, region->size, pending.nextReadCounter, chunks);
  if (lost > 0) {
    const auto before = pending.lostPackets;
    pending.lostPackets += static_cast<std::int64_t>(lost);
    if (before == 0 || (before / 100) != (pending.lostPackets / 100)) {
      ::corevideo::core::nativeLogf("[zoom-audio] stream %s lost %zu packet(s) (total %lld)\n",
                   uuid.c_str(), lost, static_cast<long long>(pending.lostPackets));
    }
  }
  // Diagnostic ring tap (env-gated like the mix taps): chunk PCM exactly as
  // decoded off the ring, BEFORE pending/feed - splits writer/ring corruption
  // from downstream (phase forensics showed whole-packet skips with zero
  // counted losses; this tap decides which side of the ring they enter).
  static const char* ringTapDir = std::getenv("COREVIDEO_AUDIO_DEBUG_DIR");
  if (ringTapDir != nullptr && !chunks.empty()) {
    static std::map<std::string, FILE*> s_ringTapFiles;
    const std::string path = std::string(ringTapDir) + "/tap-ring-" + ref.pendingKey + ".f32";
    auto it = s_ringTapFiles.find(path);
    if (it == s_ringTapFiles.end()) {
      it = s_ringTapFiles.emplace(path, std::fopen(path.c_str(), "ab")).first;
    }
    if (FILE* file = it->second) {
      for (const auto& chunk : chunks) {
        std::fwrite(chunk.pcm.data(), sizeof(float), chunk.pcm.size(), file);
      }
    }
  }
  constexpr std::size_t kMaxPendingAudioSamplesPerChannel = 48000;
  for (const auto& chunk : chunks) {
    if (appendZoomEnginePcmChunk(pending, chunk, kMaxPendingAudioSamplesPerChannel)) {
      ++pending.ingestedChunks;
      if (pending.ingestedChunks == 1 || pending.ingestedChunks % 3000 == 0) {
        ::corevideo::core::nativeVerboseLogf("[zoom-audio] stream %s chunk #%lld rate=%d ch=%d pending=%zu\n",
                     uuid.c_str(), static_cast<long long>(pending.ingestedChunks), chunk.sampleRate,
                     chunk.channels, pending.pcm.size());
      }
    }
  }
}

void ZoomEngineRuntime::closeVideoStreamsLocked() {
  pendingSourceFormatEvents_.clear();
  // shared_ptr holders: the deleter destroys each region at last release
  // (possibly after an in-flight unlocked snapshot completes - safe).
  videoStreams_.clear();
}

void ZoomEngineRuntime::closeAudioStreamsLocked() {
  for (auto& [uuid, ref] : audioStreams_) {
    if (ref.regionOpaque != nullptr) {
      auto* region = static_cast<ShmRegion*>(ref.regionOpaque);
      shm_region_destroy(*region);
      delete region;
      ref.regionOpaque = nullptr;
    }
  }
  audioStreams_.clear();
}

double ZoomEngineRuntime::runtimeElapsedMs() const {
  return static_cast<double>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt_).count());
}

}  // namespace corevideo::modules

namespace corevideo::modules {
std::string ZoomEngineRuntime::engineCheckStatus() const {
#if defined(__APPLE__)
  const long long since = engineVerificationStartedMs_.load();
  return helper_signature::engineCheckLabel(engineCheckRetrying_.load(), since, helper_signature::steadyNowMs());
#else
  return {};
#endif
}
}  // namespace corevideo::modules
