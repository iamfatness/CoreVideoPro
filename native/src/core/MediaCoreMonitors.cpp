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
  } else {
    renderedPreviewSources_.invalidate();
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
      {"submitted", static_cast<double>(s.submitted)},
      {"sessions", rpc::Json::Object{
          {"liveGpuEncoders", static_cast<double>(s.liveGpuEncoders)},
          {"recordingActive", s.recordingActive},
          {"probeCeiling", s.probeSessionCeiling},
          {"probeStatus", s.probeStatus},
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
      multiviewOutput_ = std::make_unique<modules::MultiviewSrtOutput>(multiviewEncodeTap_);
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

}  // namespace corevideo::core
