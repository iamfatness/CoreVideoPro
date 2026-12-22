#include "core/MediaCore.h"
#include "core/MultiviewFeed.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace corevideo::core {

void MediaCore::tickGradeMonitors(const std::vector<modules::VideoFrame>& frames) {
  gradePreviews_.tick(frames, *modules_.compositor, lastProducedFrameNumber_, GradePreviewController::Clock::now(), [&] {
    auto plan = buildPreviewCompositorRenderPlan(frames, true);
    if (const auto* wall = tilesWallSources_.find(previewTilesLayer_.layerId))
      wall->applyLatest(plan, previewTilesLayer_.layerId);
    return plan;
  });
}

// Assemble only refs, plans and bounded export demand. Pixels remain on the
// independent monitor owner; Program rendering never gates this dispatch.
void MediaCore::submitIsolatedMonitorTick(const modules::CompositorRenderPlan& renderPlan,
    const std::vector<modules::VideoFrame>& videoFrames, int64_t sequence) {
  modules::MonitorRenderRequest request;
  request.sequence = sequence;
  request.programPlan = renderPlan;
  request.frames = videoFrames;
  request.multiviewActive = !multiviewSources_.empty() || multiviewLayoutMode_ != "grid";
  request.previewActive = hasPreviewScene();
  // WinUI presents Program/Preview/Multiview composites. Its only individual
  // GPU-source consumer is the legacy Preview fallback before a scene sync;
  // scene-editor layers consume CPU thumbnails. Keep that compatibility
  // demand until a composite Preview takes ownership, then stop those exports.
  if (!request.previewActive) {
    for (const auto& frame : videoFrames)
      request.sourceExports.push_back({frame.participantId,
          modules::SourceMonitorConsumer::PreviewFallback, "preview-fallback"});
  }
  // Sources inspectors need identity-safe full-source exports even while
  // composite Preview is active. Bound demand to the 16 assigned input rows
  // (Show Input capacity, owner ruling 2026-11-13); never export every
  // participant. programPlan carries off-air source grades.
  constexpr int kMaxInspectorRows = 16;
  int inspectorRows = 0;
  for (const auto& source : multiviewSources_) {
    if (!sourcePreviewDemand_.active() || inspectorRows++ >= kMaxInspectorRows) break;
    const auto feed = resolveMultiviewFeed(source.kind, source.sourceId, source.participantId,
        source.captureDeviceId, source.mediaAssetId);
    const auto nativeId = feed.participantId.empty() ? feed.sourceId : feed.participantId;
    if (nativeId.empty()) continue;
    if (std::none_of(request.sourceExports.begin(), request.sourceExports.end(),
        [&](const auto& demand) { return demand.sourceId == nativeId; }))
      request.sourceExports.push_back({nativeId, modules::SourceMonitorConsumer::Inspector,
          "source-thumbnail:" + feed.sourceId});
  }
  if (request.multiviewActive) {
    request.multiviewPlan = buildMultiviewRenderPlan(videoFrames);
    request.multiviewPlan.skipCpuReadback = true;
    request.tiles = buildMultiviewTiles(tallySpeakerId());
  }
  if (request.previewActive) {
    request.previewPlan = buildPreviewCompositorRenderPlan(videoFrames);
    if (const auto* wall = tilesWallSources_.find(previewTilesLayer_.layerId))
      wall->applyLatest(request.previewPlan, previewTilesLayer_.layerId);
    request.previewPlan.skipCpuReadback = true;
    lastPreviewPlanLayerCount_ = static_cast<int>(request.previewPlan.layers.size());
    renderedPreviewSources_.publish(request.previewPlan);
    previewPlacement_.publish(request.previewPlan);
  } else {
    renderedPreviewSources_.invalidate();
    previewPlacement_.invalidate();
  }
  modules_.compositor->submitMonitors(std::move(request));
}

// ---- Remote multiview spike: set-multiview-output ---------------------------

namespace {

rpc::Json multiviewOutputJson(const modules::MultiviewOutputStatus& s) {
  return rpc::Json::Object{
      {"enabled", s.enabled},
      {"state", s.state},
      {"waitingFor", s.waitingFor},
      {"reason", s.reason},
      {"error", s.error},
      {"url", s.url},
      {"codec", s.codec},
      {"width", s.width},
      {"height", s.height},
      {"sourceWidth", s.sourceWidth},
      {"sourceHeight", s.sourceHeight},
      {"fps", s.fps},
      {"bitrateKbps", s.bitrateKbps},
      {"fpsOut", s.fpsOut},
      {"kbpsOut", s.kbpsOut},
      {"encodeMs", rpc::Json::Object{{"avg", s.encodeMsAvg}, {"p95", s.encodeMsP95}, {"max", s.encodeMsMax}}},
      {"stalled", s.stalled},
      {"framesEncoded", static_cast<double>(s.framesEncoded)},
      {"bytesSent", static_cast<double>(s.bytesSent)},
      {"drops", rpc::Json::Object{
          {"submitRefused", static_cast<double>(s.submitRefused)},
          {"unreadReplaced", static_cast<double>(s.unreadReplaced)},
          {"muxDropped", static_cast<double>(s.muxDropped)},
      }},
      {"passes", static_cast<double>(s.passes)},
      {"exporter", rpc::Json::Object{{"state", s.exporter}, {"reason", s.exporterReason}}},
      {"submitted", static_cast<double>(s.submitted)},
      {"sessions", rpc::Json::Object{
          {"liveGpuEncoders", static_cast<double>(s.liveGpuEncoders)},
          {"recordingActive", s.recordingActive},
          {"probeCeiling", s.probeSessionCeiling},
          {"probeStatus", s.probeStatus},
          {"sharedEncodeConsumers", s.sharedConsumers},
      }},
      {"muxerLog", s.muxerLog},
  };
}

}  // namespace

rpc::Json MediaCore::configureMultiviewOutput(const rpc::Json& request) {
  const rpc::Json* payload = request.get("payload");
  const rpc::Json& args = payload && payload->isObject() ? *payload : request;
  modules::MultiviewOutputRequest parsed;
  const auto* enabled = args.get("enabled");
  if (!enabled || !enabled->isBool()) {
    return rpc::Json::Object{{"accepted", false}, {"reason", "missing-enabled"},
                             {"message", "set-multiview-output needs enabled=true/false."}};
  }
  parsed.enabled = enabled->asBool();
  parsed.url = args.getString("url");
  const auto number = [&](const char* key, int fallback) {
    const auto* value = args.get(key);
    if (!value || !value->isNumber() || !std::isfinite(value->asNumber())) return fallback;
    return static_cast<int>(value->asNumber());
  };
  parsed.bitrateKbps = number("bitrateKbps", parsed.bitrateKbps);
  parsed.fps = number("fps", parsed.fps);
  parsed.width = number("width", parsed.width);
  parsed.height = number("height", parsed.height);
  parsed.pictureWaitMs = number("pictureWaitMs", parsed.pictureWaitMs);
  modules::MultiviewOutputValidation validation;
  rpc::Json state;
  {
    std::lock_guard<std::mutex> lock(multiviewOutputMutex_);
    if (!multiviewOutput_) {
      if (!parsed.enabled) {
        return rpc::Json::Object{{"accepted", true},
                                 {"multiviewOutput", multiviewOutputJson(modules::MultiviewOutputStatus{})}};
      }
      multiviewOutput_ = std::make_unique<modules::MultiviewSrtOutput>(multiviewEncodeHubLocked());
    }
    validation = multiviewOutput_->configure(parsed);
    state = multiviewOutputJson(multiviewOutput_->status());
  }
  if (!validation.ok) {
    return rpc::Json::Object{{"accepted", false}, {"reason", validation.reason}, {"message", validation.message},
                             {"multiviewOutput", std::move(state)}};
  }
  // The state is the one before the worker applied this request: the caller
  // polls the snapshot (compositor.multiviewOutput) for starting -> live/failed.
  return rpc::Json::Object{{"accepted", true}, {"multiviewOutput", std::move(state)}};
}

rpc::Json MediaCore::multiviewOutputState() const {
  std::lock_guard<std::mutex> lock(multiviewOutputMutex_);
  return multiviewOutputJson(multiviewOutput_ ? multiviewOutput_->status() : modules::MultiviewOutputStatus{});
}

void MediaCore::startMultiviewOutputFromEnvironment() {
  // Dev drive of the WHIP publisher without a shell or gateway:
  // COREVIDEO_REMOTE_VIDEO_WHIP_URL (+ _TOKEN, _FPS, _KBPS).
  if (const char* whip = std::getenv("COREVIDEO_REMOTE_VIDEO_WHIP_URL"); whip && *whip) {
    rpc::Json::Object remote{{"enabled", true}, {"whipUrl", std::string(whip)}};
    if (const char* token = std::getenv("COREVIDEO_REMOTE_VIDEO_TOKEN"); token && *token)
      remote["bearerToken"] = std::string(token);
    if (const char* fps = std::getenv("COREVIDEO_REMOTE_VIDEO_FPS"); fps && *fps) remote["fps"] = std::atof(fps);
    if (const char* kbps = std::getenv("COREVIDEO_REMOTE_VIDEO_KBPS"); kbps && *kbps)
      remote["videoKbps"] = std::atof(kbps);
    // Before the shell gives the core Show Inputs: wait for the picture as long as it takes.
    remote["pictureWaitMs"] = -1.0;
    const auto result = configureRemoteVideoOutput(rpc::Json(std::move(remote)));
    const auto* accepted = result.get("accepted");
    ::corevideo::core::nativeLogf("[remote-video] COREVIDEO_REMOTE_VIDEO_WHIP_URL set at startup: accepted=%d %s\n",
                                  accepted && accepted->asBool() ? 1 : 0, result.getString("message").c_str());
  }
  const char* url = std::getenv("COREVIDEO_MULTIVIEW_OUTPUT_URL");
  if (!url || !*url) return;
  rpc::Json::Object request{{"enabled", true}, {"url", std::string(url)}};
  if (const char* kbps = std::getenv("COREVIDEO_MULTIVIEW_OUTPUT_KBPS"); kbps && *kbps)
    request["bitrateKbps"] = std::atof(kbps);
  if (const char* fps = std::getenv("COREVIDEO_MULTIVIEW_OUTPUT_FPS"); fps && *fps)
    request["fps"] = std::atof(fps);
  // The core starts long before the shell gives it Show Inputs: wait for the
  // first multiview picture as long as it takes, logging every 10 s.
  request["pictureWaitMs"] = static_cast<double>(modules::kMultiviewWaitForever);
  const auto result = configureMultiviewOutput(rpc::Json(std::move(request)));
  const auto* accepted = result.get("accepted");
  ::corevideo::core::nativeLogf("[multiview-output] COREVIDEO_MULTIVIEW_OUTPUT_URL set at startup: accepted=%d %s\n",
                                accepted && accepted->asBool() ? 1 : 0, result.getString("message").c_str());
}

// ---- CVP Remote video: set-remote-video-output (WHIP) -----------------------

namespace {

rpc::Json remoteVideoJson(const modules::RemoteVideoOutputStatus& s) {
  rpc::Json::Array tracks;
  for (const auto& t : s.tracks) tracks.emplace_back(t);
  return rpc::Json::Object{
      {"revision", static_cast<double>(s.revision)},
      {"retryable", s.retryable},
      {"enabled", s.enabled},
      {"available", s.webrtcAvailable},
      {"state", s.state},
      {"reason", s.reason},
      {"error", s.error},
      {"whipUrl", s.whipUrl},
      {"sessionUrl", s.sessionUrl},
      // Whether a token is set, never the token.
      {"bearerToken", s.bearerTokenSet ? "set" : "none"},
      {"fps", s.fps},
      {"videoKbps", s.videoKbps},
      {"targetKbps", s.targetKbps},
      {"tracks", rpc::Json(std::move(tracks))},
      {"pcState", s.pcState},
      {"iceState", s.iceState},
      {"videoKbpsOut", s.videoKbpsOut},
      {"audioKbpsOut", s.audioKbpsOut},
      {"videoFpsOut", s.videoFpsOut},
      {"rttMs", s.rttMs},
      {"packetLossPct", s.packetLossPct},
      {"cumulativeLost", static_cast<double>(s.cumulativeLost)},
      {"feedback", rpc::Json::Object{
          {"nack", static_cast<double>(s.nackCount)},
          {"nackLostPackets", static_cast<double>(s.nackLostPackets)},
          {"pli", static_cast<double>(s.pliCount)},
          {"fir", static_cast<double>(s.firCount)},
          {"rembKbps", static_cast<double>(s.rembKbps)},
          {"keyframeRequests", static_cast<double>(s.keyframeRequests)},
      }},
      {"encodeMs", rpc::Json::Object{{"avg", s.encodeMsAvg}, {"p95", s.encodeMsP95}, {"max", s.encodeMsMax}}},
      {"sent", rpc::Json::Object{
          {"videoFrames", static_cast<double>(s.videoFramesSent)},
          {"programAudioFrames", static_cast<double>(s.programAudioFramesSent)},
          {"monitorAudioFrames", static_cast<double>(s.monitorAudioFramesSent)},
      }},
      {"drops", rpc::Json::Object{
          {"videoQueueOverflow", static_cast<double>(s.droppedVideoQueueOverflow)},
          {"videoWaitingForIdr", static_cast<double>(s.droppedVideoWaitingForIdr)},
          {"videoNotConnected", static_cast<double>(s.droppedVideoNotConnected)},
          {"videoSendFailed", static_cast<double>(s.droppedVideoSendFailed)},
          {"audioRingFull", static_cast<double>(s.droppedAudioRingFull)},
          {"audioNotConnected", static_cast<double>(s.droppedAudioNotConnected)},
          {"audioBadFormat", static_cast<double>(s.droppedAudioBadFormat)},
          {"audioTrackClosed", static_cast<double>(s.droppedAudioTrackClosed)},
          {"audioPacerOverflow", static_cast<double>(s.droppedAudioPacerOverflow)},
          {"audioPacerRefused", static_cast<double>(s.droppedAudioPacerRefused)},
          {"audioSendFailed", static_cast<double>(s.droppedAudioSendFailed)},
          {"testLoss", static_cast<double>(s.droppedTestLoss)},
      }},
      {"encoderCallbackMaxUs", s.encoderCallbackMaxUs},
      {"sessions", rpc::Json::Object{
          {"liveGpuEncoders", static_cast<double>(s.liveGpuEncoders)},
          {"sharedEncodeConsumers", s.sharedEncodeConsumers},
          {"sharedEncode", s.sharedEncode},
          {"recordingActive", s.recordingActive},
          {"probeCeiling", s.probeSessionCeiling},
          {"bitrateChangesRefused", static_cast<double>(s.bitrateChangesRefused)},
      }},
      {"connects", static_cast<double>(s.connects)},
      {"reconnects", static_cast<double>(s.reconnects)},
      {"nextRetryInMs", static_cast<double>(s.nextRetryInMs)},
      {"connectMs", static_cast<double>(s.connectMs)},
  };
}

modules::RemoteVideoOutputStatus offRemoteVideoStatus() {
  modules::RemoteVideoOutputStatus s;
  s.webrtcAvailable = modules::WhipPublisher::available();
  return s;
}

}  // namespace

std::shared_ptr<modules::MultiviewEncodeHub> MediaCore::multiviewEncodeHubLocked() {
  if (!multiviewEncodeHub_)
    multiviewEncodeHub_ = std::make_shared<modules::MultiviewEncodeHub>(
        std::vector<std::shared_ptr<modules::MultiviewEncodeTap>>{multiviewEncodeTap_, multiviewEncodeTapLane2_});
  return multiviewEncodeHub_;
}

rpc::Json MediaCore::configureRemoteVideoOutput(const rpc::Json& request) {
  const rpc::Json* payload = request.get("payload");
  const rpc::Json& args = payload && payload->isObject() ? *payload : request;
  const auto* enabled = args.get("enabled");
  if (!enabled || !enabled->isBool()) {
    return rpc::Json::Object{{"accepted", false}, {"reason", "missing-enabled"},
                             {"message", "set-remote-video-output needs enabled=true/false."}};
  }
  modules::RemoteVideoOutputRequest parsed;
  parsed.enabled = enabled->asBool();
  parsed.whipUrl = args.getString("whipUrl");
  parsed.bearerToken = args.getString("bearerToken");
  const auto number = [&](const char* key, int fallback) {
    const auto* value = args.get(key);
    if (!value || !value->isNumber() || !std::isfinite(value->asNumber())) return fallback;
    return static_cast<int>(value->asNumber());
  };
  parsed.fps = number("fps", parsed.fps);
  parsed.videoKbps = number("videoKbps", parsed.videoKbps);
  parsed.width = number("width", parsed.width);
  parsed.height = number("height", parsed.height);
  parsed.pictureWaitMs = number("pictureWaitMs", parsed.pictureWaitMs);
  if (const auto* tracks = args.get("tracks"); tracks && tracks->isArray()) {
    parsed.multiview = parsed.programAudio = parsed.monitorAudio = false;
    for (const auto& track : tracks->asArray()) {
      const std::string name = track.isString() ? track.asString() : std::string();
      if (name == "multiview") parsed.multiview = true;
      else if (name == "pgm-audio") parsed.programAudio = true;
      else if (name == "monitor-audio") parsed.monitorAudio = true;
      else
        return rpc::Json::Object{{"accepted", false}, {"reason", "invalid-track"},
                                 {"message", "tracks may name only multiview, pgm-audio and monitor-audio."}};
    }
  }
  parsed.iceServers = args.getStringArray("iceServers");
  modules::RemoteVideoValidation validation;
  rpc::Json state;
  {
    std::lock_guard<std::mutex> lock(multiviewOutputMutex_);
    if (!remoteVideoOutput_) {
      if (!parsed.enabled) {
        return rpc::Json::Object{{"accepted", true}, {"remoteVideoOutput", remoteVideoJson(offRemoteVideoStatus())}};
      }
      modules::WhipPublisherOptions options;
      options.hub = multiviewEncodeHubLocked();
      options.audioTaps = remoteAudioTaps_;
      remoteVideoOutput_ = std::make_unique<modules::WhipPublisher>(std::move(options));
    }
    validation = remoteVideoOutput_->configure(parsed);
    state = remoteVideoJson(remoteVideoOutput_->status());
  }
  parsed.bearerToken.assign(parsed.bearerToken.size(), '\0');
  if (!validation.ok) {
    return rpc::Json::Object{{"accepted", false}, {"reason", validation.reason}, {"message", validation.message},
                             {"remoteVideoOutput", std::move(state)}};
  }
  // Progress (starting -> connecting -> live / reconnecting / failed) is in the
  // snapshot at compositor.remoteVideoOutput.
  return rpc::Json::Object{{"accepted", true},
                           {"requestRevision", static_cast<double>(validation.revision)},
                           {"remoteVideoOutput", std::move(state)}};
}

rpc::Json MediaCore::remoteVideoOutputState() const {
  std::lock_guard<std::mutex> lock(multiviewOutputMutex_);
  return remoteVideoJson(remoteVideoOutput_ ? remoteVideoOutput_->status() : offRemoteVideoStatus());
}

// ---- Trial output watermark (platform phase 2, contract P2) ------------------

compositor::OutputWatermarkState MediaCore::setOutputWatermarkAtLaunch(bool trial) {
  if (!outputWatermarkDecided_.exchange(true, std::memory_order_acq_rel)) {
    if (trial) {
      outputWatermarkEngaged_ = true;
      const auto image = compositor::trialWatermarkImage();
      std::atomic_store(&outputThumbnailWatermark_, image);
      if (modules_.compositor) modules_.compositor->setOutputWatermark(image);
      if (modules_.encoder) modules_.encoder->setIsoWatermark(image);
      ::corevideo::core::nativeLogf("[output-watermark] trial watermark on at launch (%s)\n",
                                    std::string(compositor::outputWatermarkStateName(outputWatermarkState())).c_str());
    }
  }
  return outputWatermarkState();
}

void MediaCore::clearOutputWatermark() {
  outputWatermarkDecided_.store(true, std::memory_order_release);
  if (!outputWatermarkEngaged_) return;
  outputWatermarkEngaged_ = false;
  std::atomic_store(&outputThumbnailWatermark_, std::shared_ptr<const compositor::WatermarkImage>());
  if (modules_.compositor) modules_.compositor->setOutputWatermark(nullptr);
  if (modules_.encoder) modules_.encoder->setIsoWatermark(nullptr);
  ::corevideo::core::nativeLogf("[output-watermark] cleared for the life of this core\n");
}

void MediaCore::markOutputThumbnailForTrial(modules::ProgramFrame& frame) const {
  const auto image = std::atomic_load(&outputThumbnailWatermark_);
  if (image) (void)modules::markOutputThumbnail(frame, *image);
}

compositor::OutputWatermarkState MediaCore::outputWatermarkState() const {
  if (!outputWatermarkEngaged_) return compositor::OutputWatermarkState::Off;
  if (!modules_.compositor || !modules_.compositor->supportsOutputWatermark())
    return compositor::OutputWatermarkState::Unsupported;
  return modules_.compositor->outputWatermarkState();
}

std::string MediaCore::outputWatermarkHandshakeEcho() const {
  switch (outputWatermarkState()) {
    case compositor::OutputWatermarkState::Off: return "off";
    case compositor::OutputWatermarkState::Unsupported: return "unsupported";
    case compositor::OutputWatermarkState::On:
    case compositor::OutputWatermarkState::Unavailable: break;
  }
  return "trial";
}

rpc::Json MediaCore::outputWatermarkFact() const {
  const auto state = outputWatermarkState();
  rpc::Json::Object fact{{"state", std::string(compositor::outputWatermarkStateName(state))}};
  if (state == compositor::OutputWatermarkState::Unavailable)
    fact["reason"] = std::string(compositor::kOutputWatermarkUnavailableWarning);
  return fact;
}

}  // namespace corevideo::core
