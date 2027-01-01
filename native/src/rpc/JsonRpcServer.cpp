#include "core/BoundedAsyncLog.h"
#include "rpc/BoundedResponseLane.h"
#include "rpc/ResourceEventLane.h"
#include "rpc/ResponseAssemblyLane.h"
#include "modules/ProgramFramePreview.h"
#include <array>
#include "rpc/JsonRpcServer.h"

#include "core/LockHoldGuardrail.h"
#include "core/RenderTickPhases.h"
#include "modules/EngineMutexGuardrail.h"
#include "core/ScopedVideoScheduling.h"
#include "core/AnchoredFrameDeadlineTracker.h"
#include "rpc/CommandMailbox.h"
#include "modules/ZoomCommsRelay.h"
#include "contracts/Lifecycle.h"
#include "compositor/AdvancedGrade.h"
#include <random>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <avrt.h>
#include <timeapi.h>
#endif

namespace corevideo::rpc {
namespace {

Json requestId(const Json& request) {
  const Json* id = request.get("id");
  return id ? *id : Json("unknown");
}

bool hasType(const Json& request, const std::string& type) {
  return request.getString("type") == type;
}

Json::Array commandBatch(const Json& request) {
  const Json* commands = request.get("commands");
  if (commands && commands->isArray()) {
    return commands->asArray();
  }
  return Json::Array{request};
}

// #1048: names the command behind an over-budget cmd.handle hold.
class CommandHoldDetail final : public core::LockHoldDetail {
 public:
  explicit CommandHoldDetail(const std::string& type) : type_(type) {}
  [[nodiscard]] std::string describe(long long) const override { return "command=" + type_.substr(0, 80); }

 private:
  const std::string& type_;
};

Json meterValue(const std::optional<double>& value) {
  if (!value || !std::isfinite(*value)) return Json(nullptr);
  return Json(std::round(*value * 64.0) / 64.0);
}

}  // namespace

Json audioMeterFrameJson(const core::AudioMeterFrame& frame) {
  Json::Array strips;
  strips.reserve(frame.strips.size());
  for (const auto& reading : frame.strips) {
    strips.emplace_back(Json::Object{{"sourceId", reading.id},
                                     {"peakDbfs", meterValue(reading.peakDbfs)},
                                     {"rmsDbfs", meterValue(reading.rmsDbfs)},
                                     {"lufsM", meterValue(reading.lufsM)},
                                     {"lufsS", meterValue(reading.lufsS)},
                                     {"truePeakDbfs", meterValue(reading.truePeakDbfs)},
                                     {"inputPeakDbfs", meterValue(reading.inputPeakDbfs)},
                                     {"inputRmsDbfs", meterValue(reading.inputRmsDbfs)}});
  }
  Json::Array buses;
  buses.reserve(frame.buses.size());
  for (const auto& reading : frame.buses) {
    buses.emplace_back(Json::Object{{"busId", reading.id},
                                    {"peakDbfs", meterValue(reading.peakDbfs)},
                                    {"rmsDbfs", meterValue(reading.rmsDbfs)},
                                    {"lufsM", meterValue(reading.lufsM)},
                                    {"lufsS", meterValue(reading.lufsS)},
                                    {"lufsI", meterValue(reading.lufsI)},
                                    {"truePeakDbfs", meterValue(reading.truePeakDbfs)}});
  }
  const double windowMs = frame.sampleRate > 0
      ? std::round(static_cast<double>(frame.windowFrames) * 1000.0 / frame.sampleRate) : 0.0;
  return Json::Object{
      {"type", "audio-meters"},
      {"seq", static_cast<double>(frame.seq)},
      {"ticks", static_cast<double>(frame.ticks)},
      {"windowMs", windowMs},
      {"strips", std::move(strips)},
      {"buses", std::move(buses)},
      {"remoteMonitor", Json::Object{{"busId", std::string(core::kRemoteMonitorBusId)},
                                     {"source", frame.monitor.source},
                               {"pflSourceId", frame.monitor.pflSourceId.empty()
                                                   ? Json(nullptr) : Json(frame.monitor.pflSourceId)},
                               {"pflLive", frame.monitor.pflLive}}},
  };
}

JsonRpcServer::JsonRpcServer(core::MediaCore& mediaCore, JoinHandler joinHandler, SnapshotAssembler assembler, ResourceFormatter formatter, WriterWaitTestHooks writerWaitHooks)
    : mediaCore_(mediaCore), joinHandler_(std::move(joinHandler)), snapshotAssembler_(std::move(assembler)), resourceFormatter_(std::move(formatter)), writerWaitHooks_(std::move(writerWaitHooks)) {
  std::random_device random;
  processEpoch_ = std::to_string(random()) + "-" + std::to_string(random());
}

Json JsonRpcServer::handshake() const {
  return Json::Object{
      {"id", "handshake"},
      {"ok", true},
      {"type", "handshake"},
      {"profile", mediaCore_.profile()},
      {"protocolVersion", contracts::toJson(contracts::ProtocolVersion{1, 0})},
      {"processEpoch", processEpoch_},
  };
}

Json JsonRpcServer::spineSyncResponse(const Json& id, const Json& snapshot) const {
  return success(id, Json::Object{
                         {"type", "zoom-media-spine-sync"},
                         {"spineSnapshot", snapshot},
                         {"zoom", snapshot},
                     });
}

Json JsonRpcServer::finishDeferredEngineSpine(const DeferredEngineSpine& deferred) {
  // Runs on the command thread with coreMutex RELEASED, before the next
  // command is dequeued, so command order is unchanged. A render tick may run
  // between the two halves, exactly as one may run between two commands.
  auto snapshot = mediaCore_.syncZoomEngineSpineUnlocked(*deferred.payload, deferred.elapsedMs);
  // The engine is configured once at startup; nullopt would mean it was
  // unconfigured between the halves. Answer with no snapshot (the engine
  // itself answers null when unconfigured) rather than touch the stub spine
  // without coreMutex.
  return spineSyncResponse(deferred.id, snapshot ? *snapshot : Json(nullptr));
}

std::optional<Json> JsonRpcServer::handleCommsWithoutCore(const Json& request) {
  const std::string type = request.getString("type");
  if (!modules::isCommsVerb(type)) return std::nullopt;  // the locked path answers unknown types
  if (const auto* version = request.get("protocolVersion"); version && !contracts::validateProtocolVersion(*version))
    return std::nullopt;
  const Json* payload = request.get("payload");
  const Json empty = Json::Object{};
  const auto result = mediaCore_.zoomCommsCommandUnlocked(type, payload && payload->isObject() ? *payload : empty);
  const auto* ok = result.get("ok");
  if (!ok || !ok->asBool()) return failure(requestId(request), "comms-refused", result.getString("error"));
  return success(requestId(request), Json::Object{{"type", type}});
}

std::optional<Json> JsonRpcServer::handleZoomFeedWithoutCore(const Json& request) {
  const std::string type = request.getString("type");
  if (type != "zoom-feed-join" && type != "zoom-feed-leave") return std::nullopt;
  if (const auto* version = request.get("protocolVersion"); version && !contracts::validateProtocolVersion(*version))
    return std::nullopt;  // the locked path answers incompatible-protocol
  const Json* payload = request.get("payload");
  const Json empty = Json::Object{};
  const auto result = mediaCore_.zoomFeedCommandUnlocked(type, payload && payload->isObject() ? *payload : empty);
  const auto* ok = result.get("ok");
  const auto* state = result.get("zoomFeed");
  if (!ok || !ok->asBool()) return failure(requestId(request), "zoom-feed-refused", result.getString("error"));
  return success(requestId(request), Json::Object{{"type", type}, {"zoomFeed", state ? *state : Json(nullptr)}});
}

std::optional<Json> JsonRpcServer::handleWithoutCore(const Json& request) {
  if (!hasType(request, "zoom-snapshot")) return std::nullopt;
  if (const auto* version = request.get("protocolVersion"); version && !contracts::validateProtocolVersion(*version))
    return std::nullopt;  // the locked path answers incompatible-protocol
  auto snapshot = mediaCore_.zoomEngineSnapshotUnlocked();
  if (!snapshot) return std::nullopt;  // stub snapshot: coreMutex state
  return success(requestId(request), Json::Object{
                                         {"type", "zoom-snapshot"},
                                         {"snapshot", std::move(*snapshot)},
                                     });
}

std::optional<Json> JsonRpcServer::handleThumbnailFetchWithoutCore(const Json& request) {
  if (!hasType(request, "graphics-template-thumbnail-fetch")) return std::nullopt;
  if (const auto* version = request.get("protocolVersion"); version && !contracts::validateProtocolVersion(*version))
    return std::nullopt;  // the locked path answers incompatible-protocol
  const Json id = requestId(request);
  // 1..16 keys, each a short content-hash token. The fetch bound stays 16 keys
  // while pictures grew to 32 KiB (W5): 16 x base64(32 KiB) = 699,072 bytes of
  // pixels, so the whole reply (keys of at most 128 characters, revision, size,
  // backend) stays under 768 KiB (native FetchReplyOfSixteenMaxSizePicturesStaysUnder768KiB).
  static_assert(graphics::GraphicsInstanceThumbnails::kMaxFetchKeys *
          graphics::GraphicsInstanceThumbnails::base64Size(graphics::GraphicsInstanceThumbnails::kMaxPngBytes) == 699072,
      "thumbnail fetch pixels: 16 x base64(32 KiB)");
  static_assert(graphics::GraphicsInstanceThumbnails::kMaxFetchKeys *
          (graphics::GraphicsInstanceThumbnails::base64Size(graphics::GraphicsInstanceThumbnails::kMaxPngBytes) + 512) < 768 * 1024,
      "a thumbnail fetch reply (pixels plus up to 512 bytes of fields per key) must stay under 768 KiB");
  const Json* keys = request.get("keys");
  if (!keys || !keys->isArray() || keys->asArray().empty() ||
      keys->asArray().size() > graphics::GraphicsInstanceThumbnails::kMaxFetchKeys)
    return failure(id, "invalid-thumbnail-fetch", "keys must list 1 to 16 thumbnail keys.");
  std::vector<std::string> wanted;
  for (const auto& key : keys->asArray()) {
    const bool token = key.isString() && !key.asString().empty() && key.asString().size() <= 128 &&
        std::all_of(key.asString().begin(), key.asString().end(),
            [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; });
    if (!token) return failure(id, "invalid-thumbnail-fetch", "Each thumbnail key must be a short token.");
    wanted.push_back(key.asString());
  }
  // Shared leases copied under the cache's own lock; the reply is serialized
  // by the caller with no lock held.
  const auto fetched = mediaCore_.graphicsThumbnailsUnlocked(wanted);
  Json::Array thumbnails, missing;
  for (const auto& entry : fetched)
    thumbnails.emplace_back(Json::Object{{"key", entry.key}, {"revision", double(entry.revision)}, {"width", entry.width},
        {"height", entry.height}, {"backend", entry.backend}, {"pngBase64", entry.pngBase64}});
  for (const auto& key : wanted)
    if (std::none_of(fetched.begin(), fetched.end(), [&](const auto& entry) { return entry.key == key; }) &&
        std::none_of(missing.begin(), missing.end(), [&](const Json& seen) { return seen.asString() == key; }))
      missing.emplace_back(key);
  return success(id, Json::Object{{"type", "graphics-template-thumbnail-fetch"}, {"thumbnails", std::move(thumbnails)},
      {"missing", std::move(missing)}});
}

std::optional<Json> JsonRpcServer::handleTemplateCatalogFetchWithoutCore(const Json& request) {
  if (!hasType(request, "graphics-template-catalog-fetch")) return std::nullopt;
  if (const auto* version = request.get("protocolVersion"); version && !contracts::validateProtocolVersion(*version))
    return std::nullopt;  // the locked path answers incompatible-protocol
  const Json id = requestId(request);
  // 1..8 {templateId, templateVersion} keys, the rows the summary says moved.
  const Json* templates = request.get("templates");
  if (!templates || !templates->isArray() || templates->asArray().empty() ||
      templates->asArray().size() > graphics::GraphicsTemplateRegistry::kMaxCatalogFetch)
    return failure(id, "invalid-template-catalog-fetch", "templates must list 1 to 8 {templateId, templateVersion} keys.");
  std::vector<std::pair<std::string, int>> wanted;
  for (const auto& key : templates->asArray()) {
    const Json* templateId = key.isObject() ? key.get("templateId") : nullptr;
    const Json* templateVersion = key.isObject() ? key.get("templateVersion") : nullptr;
    const bool valid = templateId && templateId->isString() && !templateId->asString().empty() && templateId->asString().size() <= 128 &&
        templateVersion && templateVersion->isNumber() && templateVersion->asNumber() >= 1 && templateVersion->asNumber() <= 1'000'000 &&
        templateVersion->asNumber() == static_cast<double>(static_cast<int>(templateVersion->asNumber()));
    if (!valid) return failure(id, "invalid-template-catalog-fetch", "Each key needs a short templateId and a whole templateVersion of 1 or more.");
    wanted.emplace_back(templateId->asString(), static_cast<int>(templateVersion->asNumber()));
  }
  // Shared leases from the published catalog; the caller serializes the reply
  // with no lock held.
  const auto fetched = mediaCore_.graphicsTemplateCatalogUnlocked(wanted);
  Json::Array rows, missing;
  for (const auto& entry : fetched.rows)
    rows.emplace_back(Json::Object{{"templateId", entry.templateId}, {"templateVersion", entry.templateVersion},
        {"revision", double(entry.revision)}, {"row", entry.row}});
  for (const auto& key : fetched.missing)
    missing.emplace_back(Json::Object{{"templateId", key.first}, {"templateVersion", key.second}});
  return success(id, Json::Object{{"type", "graphics-template-catalog-fetch"}, {"templatesRevision", double(fetched.revision)},
      {"templates", std::move(rows)}, {"missing", std::move(missing)}});
}

Json JsonRpcServer::handle(const Json& request) {
  const Json id = requestId(request);
  const std::string type = request.getString("type");
  if (const auto* version = request.get("protocolVersion"); version && !contracts::validateProtocolVersion(*version)) {
    return failure(id, "incompatible-protocol", "Unsupported protocol version; this core supports major 1.");
  }
  if (type.empty()) {
    return failure(id, "protocol-error", "Request is missing a type field.");
  }

  // P2 launch window (L2 landing I1): any command other than handshake/ping
  // closes it. A licensed shell adopts the core's bootstrap line and never
  // sends a handshake, so without this a later handshake could mark a running
  // licensed show. A trial shell always handshakes first.
  if (!hasType(request, "handshake") && !hasType(request, "ping")) mediaCore_.closeOutputWatermarkLaunchWindow();

  if (hasType(request, "handshake")) {
    // Spec 8.2: a watermark appears only at launch. Asking for it after the
    // window closed is refused (asking again while it is already on is not).
    const Json* askedWatermark = request.get("outputWatermark");
    if (askedWatermark && askedWatermark->isString() && askedWatermark->asString() == "trial" &&
        !mediaCore_.outputWatermarkLaunchWindowOpen() && !mediaCore_.outputWatermarkEngaged()) {
      return failure(id, "watermark-only-at-launch",
                     "The trial watermark can only be turned on at launch, before any output or command.");
    }
    Json::Object reply{{"type", "handshake"}, {"profile", mediaCore_.profile()},
        {"protocolVersion", contracts::toJson(contracts::ProtocolVersion{1, 0})}, {"processEpoch", processEpoch_}};
    // F.0: a shell that fetches the template catalog by revision opts in here
    // (the WinUI shell); its snapshots then carry only the catalog summary. A
    // shell that does not (the Mac shell) keeps the full catalog. Sticky.
    if (request.getString("graphicsCatalog") == "fetch") {
      // A client that reads an omitted templateVersion as N (1, or 2 since the packs moved to version 2) says so; the
      // reply echoes the N the core honours, and rows at version N leave templateVersion out.
      const int defaultVersion = int(request.getNumber("graphicsCatalogDefaultVersion"));
      const bool known = graphics::isGraphicsCatalogDefaultVersion(defaultVersion);
      mediaCore_.setGraphicsTemplateCatalogByFetch(true, known ? defaultVersion : 0);
      if (known) reply["graphicsCatalogDefaultVersion"] = defaultVersion;
      reply["graphicsCatalog"] = "fetch";
    }
    // Platform phase 2 (P2): "outputWatermark":"trial" asks for the trial output
    // watermark. The first handshake decides while the launch window is open
    // (absent = off); after it closed, asking is refused above. The reply echoes
    // "trial" | "off" | "unsupported" when asked, or while it is on; a plain
    // handshake reply is unchanged.
    const Json* outputWatermark = request.get("outputWatermark");
    mediaCore_.setOutputWatermarkAtLaunch(outputWatermark && outputWatermark->isString() &&
                                          outputWatermark->asString() == "trial");
    if (outputWatermark || mediaCore_.outputWatermarkState() != compositor::OutputWatermarkState::Off)
      reply["outputWatermark"] = mediaCore_.outputWatermarkHandshakeEcho();
    return success(id, std::move(reply));
  }

  if (hasType(request, "ping")) {
    return success(id, Json::Object{{"type", "ping"}});
  }

  // The live loop answers these before taking coreMutex; direct callers too.
  if (auto comms = handleCommsWithoutCore(request)) return std::move(*comms);
  if (auto feed = handleZoomFeedWithoutCore(request)) return std::move(*feed);
  if (auto thumbnails = handleThumbnailFetchWithoutCore(request)) return std::move(*thumbnails);
  if (auto catalog = handleTemplateCatalogFetchWithoutCore(request)) return std::move(*catalog);

  if (hasType(request, "zoom-media-spine-sync")) {
    const Json* payload = request.get("spinePayload");
    if (!payload) {
      payload = request.get("payload");
    }
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "Zoom media spine sync request must include payload.");
    }
    const double elapsedMs = request.get("elapsedMs") ? request.get("elapsedMs")->asNumber() : 0;
    if (engineSpineDeferral_ && mediaCore_.zoomEngineConfigured()) {
      // #1048 C1 (live loop only): apply the core half now, under coreMutex;
      // the engine half runs after the release (finishDeferredEngineSpine).
      mediaCore_.applyZoomSpineCoreState(*payload);
      // Points into the request, which outlives finishDeferredEngineSpine (the
      // loop owns it); no copy of the spine payload under coreMutex.
      *engineSpineDeferral_ = DeferredEngineSpine{id, payload, elapsedMs};
      return Json(nullptr);
    }
    return spineSyncResponse(id, mediaCore_.syncZoomMediaSpine(*payload, elapsedMs));
  }

  if (hasType(request, "zoom-join")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "zoom-join requires a payload.");
    }
    if (mediaCore_.zoomJoinRequiresMissingEngine()) {
      // #741: a real build with no engine used to "join" a two-person stub meeting.
      return failure(id, "zoom-engine-not-configured",
                     "No Zoom engine is configured for this media core (COREVIDEO_ZOOM_ENGINE_PATH is unset), "
                     "so Join is refused. Reinstall or repair the Zoom runtime.");
    }
    return success(id, Json::Object{
                           {"type", "zoom-join"},
                           {"snapshot", mediaCore_.joinZoom(*payload)},
                       });
  }

  if (hasType(request, "zoom-leave") || hasType(request, "zoom-cancel")) {
    return success(id, Json::Object{
                           {"type", "zoom-leave"},
                           {"snapshot", mediaCore_.leaveZoom()},
                       });
  }

  // Capture-off: stop Zoom raw media (recording indicator + frames) while
  // staying in the meeting. Non-blocking — the engine command is enqueued for
  // ZoomEngineRuntime's sender thread, so handling this under coreMutex is
  // sub-ms; the snapshot carries the engine-reported `rawMediaActive`.
  if (hasType(request, "zoom-stop-capture")) {
    return success(id, Json::Object{
                           {"type", "zoom-stop-capture"},
                           {"snapshot", mediaCore_.stopZoomCapture()},
                       });
  }

  if (hasType(request, "zoom-snapshot")) {
    return success(id, Json::Object{
                           {"type", "zoom-snapshot"},
                           {"snapshot", mediaCore_.zoomSnapshot()},
                       });
  }

  if (hasType(request, "media-core-sync") || hasType(request, "native-media-core-sync") || request.get("commands")) {
    const double elapsedMs = request.get("elapsedMs") ? request.get("elapsedMs")->asNumber() : 0.0;
    return success(id, Json::Object{
                           {"type", hasType(request, "media-core-sync") ? "media-core-sync" : "native-media-core-sync"},
                           {"snapshot", mediaCore_.applyCommands(commandBatch(request), elapsedMs)},
                       });
  }

  if (hasType(request, "snapshot")) {
    return success(id, Json::Object{{"snapshot", mediaCore_.sessionState()}});
  }

  if (hasType(request, "get-output-health")) {
    return success(id, Json::Object{{"health", mediaCore_.health()}});
  }

  if (hasType(request, "get-output-session")) {
    return success(id, Json::Object{{"session", mediaCore_.sessionState()}});
  }

  if (hasType(request, "list-capture-devices")) {
    return success(id, Json::Object{{"type", "capture-devices"}, {"devices", mediaCore_.captureDevices()}});
  }

  if (hasType(request, "select-capture-input")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "select-capture-input requires a payload.");
    }
    return success(id, Json::Object{{"type", "capture-devices"}, {"devices", mediaCore_.selectCaptureInput(payload->getString("deviceId"), payload->getString("inputId"))}});
  }

  if (hasType(request, "set-capture-audio-sync-offset")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "set-capture-audio-sync-offset requires a payload.");
    }
    const Json* offset = payload->get("offsetMs");
    return success(id, Json::Object{{"type", "capture-devices"}, {"devices", mediaCore_.setCaptureAudioSyncOffset(payload->getString("deviceId"), offset ? static_cast<int>(offset->asNumber()) : 0)}});
  }

  if (hasType(request, "set-zoom-guest-av-sync-offset")) {
    const Json* payload = request.get("payload");
    const auto participantId = payload ? payload->getString("participantId") : std::string();
    const Json* offset = payload ? payload->get("offsetMs") : nullptr;
    // zoom-mix, zoom-share-audio (#1460) and zoom-feed (#1538) are synthetic Zoom audio, not guests.
    if (!payload || !payload->isObject() || participantId.empty() || participantId == "zoom-mix" ||
        participantId == "zoom-share-audio" || participantId == "zoom-feed" || participantId.find(':') != std::string::npos || !offset || !offset->isNumber() ||
        !std::isfinite(offset->asNumber())) {
      return failure(id, "protocol-error", "set-zoom-guest-av-sync-offset requires a bare Zoom participantId and numeric offsetMs.");
    }
    const int requested = static_cast<int>(std::clamp(offset->asNumber(), -200.0, 200.0));
    return success(id, Json::Object{{"type", "zoom-guest-av-sync-offset"},
        {"setting", mediaCore_.setZoomGuestAvSyncOffset(participantId, requested)}});
  }

  if (hasType(request, "register-grade-document")) {
    const auto ref = request.getString("documentRef");
    if (ref.size()!=64) return failure(id,"protocol-error","Invalid grade document reference.");
    if (modules::GradeDocuments::find(ref)) return success(id,Json::Object{{"present",true}});
    const auto raw = request.getString("documentJson");
    if(raw.empty()) return success(id,Json::Object{{"present",false}});
    if(raw.size()>2000000) return failure(id,"protocol-error","Grade document exceeds 2 MB.");
    const auto digest=modules::hashing::sha256(reinterpret_cast<const uint8_t*>(raw.data()),raw.size());
    std::ostringstream hash; hash<<std::hex<<std::setfill('0'); for(auto b:digest) hash<<std::setw(2)<<int(b);
    const auto node=Json::parse(raw); std::shared_ptr<const modules::AdvancedGradeDocument> doc;
    if(hash.str()!=ref || !node || !modules::readAdvancedGrade(*node,doc) || !doc) return failure(id,"protocol-error","Invalid grade document content.");
    modules::GradeDocuments::remember(ref,std::move(doc)); return success(id,Json::Object{{"present",true}});
  }
  if (hasType(request, "query-source-grade")) {
    // Root-level (like set-source-grade). Renderer-independent: the stub answers too.
    const auto* sourceId = request.get("sourceId");
    if (!sourceId || !sourceId->isString() || sourceId->asString().empty() || sourceId->asString().size() > 256)
      return failure(id, "protocol-error", "query-source-grade requires a sourceId of 1-256 bytes.");
    return success(id, mediaCore_.querySourceGrade(sourceId->asString()).asObject());
  }
  if (hasType(request, "set-source-grade")) {
    return success(id, mediaCore_.applySourceGrade(request).asObject());
  }
  if (hasType(request, "set-source-preview-demand")) {
    if (!mediaCore_.configureSourcePreviewDemand(request))
      return failure(id, "protocol-error", "Source preview demand requires enabled=true/false.");
    return success(id, Json::Object{{"type", "source-preview-control"}, {"accepted", true}});
  }
  if (hasType(request, "set-output-watermark")) {
    // P2: the watermark can only be turned off here, and then for good in this
    // process (spec 8.2: a watermark appears only at launch).
    const Json* enabled = request.get("enabled");
    if (!enabled || !enabled->isBool())
      return failure(id, "protocol-error", "set-output-watermark needs enabled=false.");
    if (enabled->asBool())
      return failure(id, "watermark-only-at-launch",
                     "The output watermark is set only at launch (the handshake); it can only be turned off.");
    mediaCore_.clearOutputWatermark();
    return success(id, Json::Object{
        {"type", "set-output-watermark"},
        {"state", std::string(compositor::outputWatermarkStateName(mediaCore_.outputWatermarkState()))}});
  }
  if (hasType(request, "set-multiview-output")) {
    // Remote multiview spike. A refused request is a protocol failure with the
    // reason; an accepted one returns at once (the output starts on its own
    // worker) and reports progress in compositor.multiviewOutput.
    auto result = mediaCore_.configureMultiviewOutput(request);
    const auto* accepted = result.get("accepted");
    if (!accepted || !accepted->asBool())
      return failure(id, result.getString("reason", "protocol-error"), result.getString("message"));
    return success(id, Json::Object{{"type", "multiview-output"},
                                    {"accepted", true},
                                    {"multiviewOutput", result.get("multiviewOutput") ? *result.get("multiviewOutput") : Json()}});
  }
  if (hasType(request, "set-remote-video-output")) {
    // CVP Remote video (WHIP). Same shape as set-multiview-output: a refused
    // request is a protocol failure with the reason; an accepted one returns at
    // once and reports progress in compositor.remoteVideoOutput. The bearer
    // token is never echoed.
    auto result = mediaCore_.configureRemoteVideoOutput(request);
    const auto* accepted = result.get("accepted");
    if (!accepted || !accepted->asBool())
      return failure(id, result.getString("reason", "protocol-error"), result.getString("message"));
    return success(id, Json::Object{{"type", "remote-video-output"},
                                    {"accepted", true},
                                    {"requestRevision", result.get("requestRevision") ? *result.get("requestRevision") : Json()},
                                    {"remoteVideoOutput", result.get("remoteVideoOutput") ? *result.get("remoteVideoOutput") : Json()}});
  }
  if (hasType(request, "set-graphics-key-preview-demand")) {
    int64_t granted = 0;
    if (!mediaCore_.configureGraphicsKeyPreviewDemand(request, &granted))
      return failure(id, "protocol-error", "Graphics key preview demand requires leaseMs >= 0 (capped at 3000).");
    return success(id, Json::Object{{"type", "graphics-key-preview-demand-leased"},
                                    {"leaseMs", static_cast<double>(granted)},
                                    {"state", std::string(mediaCore_.graphicsKeyPreviewStateName())}});
  }
  if (hasType(request, "set-grade-preview")) {
    bool overloaded = false;
    if (!mediaCore_.configureGradePreview(request, &overloaded))
      return overloaded
          ? failure(id, "grade-preview-overloaded", "Grading preview preparation or event capacity is busy; retry after pending work drains.")
          : failure(id, "protocol-error", "Invalid grading preview identity or revision.");
    return success(id, Json::Object{{"type", "grade-preview-control"}, {"accepted", true}});
  }

  if (hasType(request, "connect-capture-device")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "connect-capture-device requires a payload.");
    }
    return success(id, Json::Object{{"type", "capture-devices"},
                                    {"devices", mediaCore_.connectCaptureDevice(
                                                    payload->getString("deviceId"),
                                                    payload->getString("outputSourceId"))}});
  }

  if (hasType(request, "disconnect-capture-device")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "disconnect-capture-device requires a payload.");
    }
    return success(id, Json::Object{{"type", "capture-devices"}, {"devices", mediaCore_.disconnectCaptureDevice(payload->getString("deviceId"))}});
  }

  if (hasType(request, "register-capture-shm")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "register-capture-shm requires a payload.");
    }
    mediaCore_.registerCaptureShm(
        payload->getString("deviceId"),
        payload->getString("shmName"),
        static_cast<int>(payload->getNumber("width")),
        static_cast<int>(payload->getNumber("height")));
    return success(id, Json::Object{{"type", "ack"}});
  }

  if (hasType(request, "browser-add")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "browser-add requires a payload.");
    }
    std::string error;
    const Json state = mediaCore_.addBrowserSource(*payload, error);
    if (!error.empty()) {
      return failure(id, "browser-error", error);
    }
    return success(id, Json::Object{{"type", "browser-sources"}, {"browserSources", state}});
  }

  if (hasType(request, "browser-remove")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "browser-remove requires a payload.");
    }
    std::string error;
    const Json state = mediaCore_.removeBrowserSource(payload->getString("browserId"), error);
    if (!error.empty()) {
      return failure(id, "browser-error", error);
    }
    return success(id, Json::Object{{"type", "browser-sources"}, {"browserSources", state}});
  }

  // OGraf lane 2 Task 7: each ograf-* request replies at once (the outcome follows
  // as an ograf-action-result event).
  if (hasType(request, "ograf-source-add") || hasType(request, "ograf-source-remove") ||
      hasType(request, "ograf-load") || hasType(request, "ograf-play") || hasType(request, "ograf-stop") ||
      hasType(request, "ograf-update") || hasType(request, "ograf-custom") || hasType(request, "ograf-dispose") ||
      hasType(request, "ograf-clear")) {
    const Json* payload = request.get("payload");
    const Json empty(Json::Object{});
    Json reply = mediaCore_.ografCommand(request.getString("type"), payload && payload->isObject() ? *payload : empty);
    Json::Object body = reply.asObject();
    body["type"] = Json("ograf-result");
    return success(id, std::move(body));
  }

  if (hasType(request, "browser-reload")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "browser-reload requires a payload.");
    }
    std::string error;
    const Json state = mediaCore_.reloadBrowserSource(payload->getString("browserId"), error);
    if (!error.empty()) {
      return failure(id, "browser-error", error);
    }
    return success(id, Json::Object{{"type", "browser-sources"}, {"browserSources", state}});
  }

  if (hasType(request, "unregister-capture-shm")) {
    const Json* payload = request.get("payload");
    if (!payload || !payload->isObject()) {
      return failure(id, "protocol-error", "unregister-capture-shm requires a payload.");
    }
    mediaCore_.unregisterCaptureShm(payload->getString("deviceId"));
    return success(id, Json::Object{{"type", "ack"}});
  }

  // A2: state pull needs a REAL response payload (the base64 blob), so it gets
  // a dedicated route instead of the applyCommands snapshot path. Control
  // plane: the state round trip runs on this command thread against the
  // host's dedicated state events, never the audio exchange.
  if (hasType(request, "get-vst-state")) {
    const Json state = mediaCore_.getVstInsertState(request);
    const std::string error = state.getString("error");
    if (!error.empty()) {
      return failure(id, "vst-state-error", error);
    }
    return success(id, Json::Object{{"type", "vst-state"}, {"state", state}});
  }

  // A2: slider drags send set-vst-param at gesture rate — a cheap ack instead
  // of a full snapshot rebuild per tick. Both handlers touch only the plugin
  // host leaf mutexes (no coreMutex), so they are safe on this thread.
  if (hasType(request, "set-vst-param")) {
    mediaCore_.setVstInsertParam(request);
    return success(id, Json::Object{{"type", "ack"}});
  }
  if (hasType(request, "set-vst-state")) {
    mediaCore_.setVstInsertState(request);
    return success(id, Json::Object{{"type", "ack"}});
  }

  // A1 regression guard (owner-reported "Open controls shows no plugin UI,
  // ever"): the shell sends open-vst-editor (and can send scan-vst-plugins) as
  // a TOP-LEVEL request, not inside a media-core-sync commands batch. Before
  // these types were routed here the request fell through to the
  // protocol-error below — a silently swallowed rejection, so the editor
  // command never reached MediaCore::openVstPluginEditor. (set-vst-param /
  // set-vst-state have their own cheap-ack routes above.)
  if (hasType(request, "start-program-output") || hasType(request, "load-scene-graph") ||
      hasType(request, "set-overlay-asset") ||
      hasType(request, "open-vst-editor") || hasType(request, "scan-vst-plugins") ||
      hasType(request, "graphics-instance-create") || hasType(request, "graphics-instance-update") ||
      hasType(request, "graphics-instance-cue") || hasType(request, "graphics-instance-trigger") ||
      hasType(request, "graphics-automation-configure") || hasType(request, "graphics-automation-control") || hasType(request, "graphics-authority-set") || hasType(request, "graphics-instance-remove") || hasType(request, "graphics-program-clear") ||
      hasType(request, "graphics-clock-control") || hasType(request, "graphics-template-install") || hasType(request, "graphics-template-list") ||
      hasType(request, "graphics-template-remove") || hasType(request, "graphics-slots-configure") ||
      hasType(request, "graphics-cut-ties") || hasType(request, "graphics-group-trigger") ||
      hasType(request, "graphics-template-thumbnail")) {
    return success(id, Json::Object{{"snapshot", mediaCore_.applyCommands(commandBatch(request))}});
  }

  return failure(id, "protocol-error", "Unsupported native media-core command: " + type);
}

void JsonRpcServer::run(std::istream& input, std::ostream& output) {
  // Decoupled I/O: a dedicated reader thread keeps draining stdin (so the host's
  // writes never block on a full OS pipe), a dedicated writer thread serializes
  // all stdout (so a slow consumer can never stall processing), and this thread
  // owns all command handling (preserving single-threaded access to mediaCore_).
  // Previously this was one synchronous read->handle->write->flush loop, so a
  // blocking handler or a full stdout buffer would stop reading stdin and
  // deadlock the entire host<->core channel.
  //
  // CRITICAL: untie the input stream from the output stream. By default std::cin
  // is tied to std::cout, so every getline() first flushes cout. When stdout is
  // backed up (host reading slower than the frame stream), the reader thread's
  // getline would block on that flush and stop draining stdin — re-creating the
  // deadlock this threading exists to prevent. sync_with_stdio(false) also drops
  // the C stdio sync overhead on this hot path.
  std::ios_base::sync_with_stdio(false);
  input.tie(nullptr);
  // Two output lanes on one writer: command responses (high priority) are never
  // stuck behind the high-rate frame-preview stream (low priority, bounded and
  // droppable). Frame events are pumped on a throttled cadence off the per-command
  // path so command throughput stays high even while the compositor streams at
  // 60fps. Sharing one stdout channel without this lets frame data starve RPC
  // responses, so the host's commands time out and the channel appears dead.
  // Keep the preview queue SHALLOW: it is latest-wins (drop-oldest below), so a deep
  // queue just adds latency — the monitor would show frames seconds behind reality.
  // A few frames absorbs jitter while keeping the live feed low-latency.
  constexpr std::size_t kMaxPendingFrameEvents = 6;
  constexpr auto kFramePumpInterval = std::chrono::milliseconds(33);  // ~30fps (kept: faster starves RPC)

  std::mutex outMx;
  std::condition_variable outCv;
  // INSTRUMENTATION: each queued message carries its enqueue timestamp so the
  // writer can report a response's "sojourn" (enqueue -> actually written). This is
  // the key signal that distinguishes "the core was slow to handle" (queue-wait +
  // handle, measured on the command loop below) from "the response was generated
  // fast but stuck in the output queue / blocked in flush() because the stdout pipe
  // is backed up by the high-rate base64 frame stream and a slow consumer".
  using Stamp = std::chrono::steady_clock::time_point;
  ResourceEventLane outResources;
  BoundedResponseLane outHi;  // command responses / failures, depth-capped
  std::deque<std::pair<std::string, Stamp>> outLo;  // frame-preview events (droppable)
  std::atomic<bool> stopping{false};
  std::atomic<bool> writerStopping{false};
  std::uint64_t resourceCancelled = 0, resourceOversized = 0; // resource pump, then joined final drain
  std::uint64_t resourceFormatted = 0, formatTotalUs = 0, formatMaxUs = 0, admissionTotalUs = 0, admissionMaxUs = 0;

  uint64_t responsesQueued = 0;   // #1705: under outMx; a response's position in outHi
  uint64_t responsesWritten = 0;  // the writer thread's count of outHi responses written
  auto enqueueResponse = [&](std::string message) -> uint64_t {
    if (message.size() > BoundedResponseLane::kMaxMessageBytes) {
      const auto parsed = Json::parse(message);
      const auto id = parsed && parsed->get("id") ? *parsed->get("id") : Json("unknown");
      message = failure(id, "response-too-large",
          "Response exceeds 4 MiB. Accepted mutations remain applied; request status again.").stringify();
    }
    uint64_t sequence = 0;
    {
      std::unique_lock<std::mutex> lock(outMx);
      outCv.wait(lock, [&] { return outHi.canPush(message.size()); });
      outHi.push(std::move(message)); // capacity reserved; never drop accepted ACKs
      sequence = ++responsesQueued;
    }
    outCv.notify_all();
    return sequence;
  };
  auto enqueueFrame = [&](std::string message) {
    std::string retired;
    {
      std::lock_guard<std::mutex> lock(outMx);
      if (outLo.size() >= kMaxPendingFrameEvents) {
        retired = std::move(outLo.front().first);
        outLo.pop_front();  // retire the discarded thumbnail after unlocking
      }
      outLo.emplace_back(std::move(message), std::chrono::steady_clock::now());
    }
    outCv.notify_all();
  };

  auto enqueueResource = [&](const Json& event) {
    const auto formatStart = std::chrono::steady_clock::now();
    const auto key = event.getString("type") + ":" + event.getString("participantId") + ":" + event.getString("instanceId");
    auto message = resourceFormatter_ ? resourceFormatter_(event) : event.stringify(); // never coreMutex or outMx
    const auto formatUs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - formatStart).count());
    ++resourceFormatted; formatTotalUs += formatUs; formatMaxUs = (std::max)(formatMaxUs, formatUs);
    if (key.size() > 1024 || message.size() + key.size() > ResourceEventLane::ByteBudget) {
      ++resourceOversized;
      ::corevideo::core::nativeLogf("[rpc] structural event refused oversized key_bytes=%zu bytes=%zu\n", key.size(), message.size());
      return;
    }
    ResourceEventLane::PushResult result;
    std::uint64_t refused = 0;
    const auto admissionStart = std::chrono::steady_clock::now();
    auto accountAdmissionWait = [&] {
      const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - admissionStart).count());
      admissionTotalUs += elapsed; admissionMaxUs = (std::max)(admissionMaxUs, elapsed);
    };
    {
      std::unique_lock<std::mutex> lock(outMx);
      if (!outResources.waitForCapacity(key, message.size(), lock, outCv, [&] { return stopping.load(); })) {
        ++resourceCancelled;
        accountAdmissionWait();
        return; // terminal cancellation; message retires after lock destruction
      }
      result = outResources.push(key, std::move(message));
      refused = outResources.refused();
    }
    accountAdmissionWait();
    if (!result.admitted) {
      ::corevideo::core::nativeLogf("[rpc] structural event refused count=%llu key=%s\n",
          static_cast<unsigned long long>(refused), key.c_str());
    }
    outCv.notify_all(); // result retires old/rejected bytes after the mailbox lock
  };

  std::thread writer([&] {
    std::unique_lock<std::mutex> lock(outMx);
    for (;;) {
      outCv.wait(lock, [&] {
        const bool ready = !outHi.empty() || !outResources.empty() || !outLo.empty() || writerStopping.load();
        if (!ready && writerWaitHooks_.beforeWait) writerWaitHooks_.beforeWait(outCv);
        return ready;
      });
      while (!outHi.empty() || !outResources.empty() || !outLo.empty()) {
        std::string message;
        Stamp enqueuedAt;
        bool isResponse;
        std::size_t hiDepth = outHi.size();
        std::size_t loDepth = outLo.size();
        if (!outHi.empty()) {
          auto item = outHi.popFront();
          message = std::move(item.first);
          enqueuedAt = item.second;
          isResponse = true;
        } else if (!outResources.empty()) {
          auto item = outResources.popFront();
          message = std::move(item.message);
          enqueuedAt = item.stamp;
          isResponse = false;
        } else {
          message = std::move(outLo.front().first);
          enqueuedAt = outLo.front().second;
          outLo.pop_front();
          isResponse = false;
        }
        lock.unlock();
        outCv.notify_all(); // wake off-lock response producers after dequeue
        const auto wStart = std::chrono::steady_clock::now();
        const auto sojournMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(wStart - enqueuedAt).count();
        output << message << '\n';
        output.flush();
        const auto flushedAt = std::chrono::steady_clock::now();
        if (isResponse) {  // #1705: response `responsesWritten` (its queue position) reached the pipe
          mediaCore_.noteResponseWritten(++responsesWritten,
                                         std::chrono::duration<double, std::milli>(flushedAt.time_since_epoch()).count());
        }
        const auto flushMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 flushedAt - wStart)
                                 .count();
        // A response that sat >500ms before it could be written, or any single
        // write that blocked >200ms in flush(), means the stdout pipe is the
        // bottleneck (slow consumer / frame flood), NOT the core's handler.
        if ((isResponse && sojournMs >= 500) || flushMs >= 200) {
          ::corevideo::core::nativeLogf("[writer] %s sojourn=%lldms flush=%lldms bytes=%zu hiDepth=%zu loDepth=%zu\n",
                       isResponse ? "RESPONSE" : "frame", static_cast<long long>(sojournMs),
                       static_cast<long long>(flushMs), message.size(), hiDepth, loDepth);
        }
        if (isResponse) {
          ::corevideo::core::nativeVerboseLogf("[writer-timing] sojourn_us=%lld flush_us=%lld bytes=%zu\n",
              static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(wStart - enqueuedAt).count()),
              static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(flushedAt - wStart).count()),
              message.size());
        }
        lock.lock();
      }
      if (writerStopping.load() && outHi.empty() && outResources.empty() && outLo.empty()) {
        break;
      }
    }
  });

  std::mutex inMx;
  std::condition_variable inCv;
  CommandMailbox inQ;
  std::atomic<bool> inputClosed{false};
  // The reader parses once, rejects overload explicitly, and never guesses command
  // types from text inside a payload. getline's individual-line limit is handled
  // below before JSON parsing; queued wire storage has a separate byte bound.
  std::thread reader([&] {
    std::string line;
    // A 1 MiB VST state blob grows under base64; leave room for its envelope.
    constexpr std::size_t maxLineBytes = 4 * 1024 * 1024;
    while (input.good()) {
      line.clear();
      bool oversized = false;
      char ch;
      while (input.get(ch) && ch != '\n') {
        if (line.size() < maxLineBytes) line.push_back(ch);
        else oversized = true;
      }
      if (oversized) {
        enqueueResponse(failure(Json("unknown"), "request-too-large", "Control request exceeds 4 MiB.").stringify());
        continue;
      }
      if (line.empty()) continue;
      std::string error;
      auto request = Json::parse(line, &error);
      if (!request) {
        enqueueResponse(failure(Json("unknown"), "protocol-error", error).stringify());
        continue;
      }
      std::optional<Json> superseded;
      CommandMailbox::Result result;
      {
        std::lock_guard<std::mutex> lock(inMx);
        result = inQ.push({*request, line.size(), std::chrono::steady_clock::now()}, superseded);
      }
      if (result == CommandMailbox::Result::overloaded) {
        enqueueResponse(failure(requestId(*request), "control-overloaded", "Command mailbox is full; request was not accepted.").stringify());
      } else if (superseded) {
        enqueueResponse(success(requestId(*superseded), Json::Object{
            {"type", superseded->getString("type")}, {"superseded", true}}).stringify());
      }
      inCv.notify_one();
    }
    {
      std::lock_guard<std::mutex> lock(inMx);
      inputClosed.store(true);
    }
    inCv.notify_one();
  });

  enqueueResponse(handshake().stringify());

  // The render thread, this command loop, and the audio/output worker (below) touch
  // MediaCore. coreMutex serializes fast in-memory state + the GPU/video path; the
  // worker additionally uses MediaCore's own audioOutputMutex_ for the long DSP/IO
  // span (held NEVER together with coreMutex), so the render thread — which takes
  // ONLY coreMutex — is never blocked by audio mix / monitor / encoder / output I/O.
  //
  // LOCK ORDER (docs/phase2-threading-plan.md §6; violating it is a deadlock):
  //   coreMutex → audioOutputMutex_                      (audio/output control plane)
  //   coreMutex → ZoomEngineRuntime::mutex_ → ::sendMutex_ (spine sync / engine ops)
  // audioOutputMutex_ and the ZoomEngineRuntime locks are never held together, and
  // the audio worker / engine sender thread never hold coreMutex across blocking
  // work. Engine pipe writes happen ONLY on the runtime's dedicated sender thread
  // (increment 3) — no engine I/O ever runs under coreMutex.
  std::mutex coreMutex;
  // Give an already-waiting command the next lock acquisition. This replaces
  // a fixed post-render sleep, which consumed frame time even with no command.
  // Both callers run on the single RPC loop thread; multiple command workers
  // would require a waiter count instead of this single-waiter flag.
  std::atomic<bool> commandWaitingForCore{false};
  std::condition_variable coreHandoff;
  const auto lockCommandCore = [&] {
    commandWaitingForCore.store(true, std::memory_order_release);
    std::unique_lock<std::mutex> lock(coreMutex);
    commandWaitingForCore.store(false, std::memory_order_release);
    coreHandoff.notify_one();
    return lock;
  };

  // Flip MediaCore to worker mode: the heavy audio/output half no longer runs on the
  // command thread inside renderSyntheticTick — the audioOutputThread below drives it.
  // (Set before any thread starts so the bool is published before concurrent reads.)
  mediaCore_.setProgramPreviewPumpActive(true);
  mediaCore_.enableAudioOutputWorker();

  // Dedicated render thread: drives the light, video-only display render (GPU
  // compositor + tiny shared-texture handle, no audio/encoder/output I/O) at
  // ~60fps, fully decoupled from command handling and the blocking output/encoder
  // path so neither can stall the on-screen program. The blocking GPU readback is
  // already skipped on this path, so the lock is held only ~1ms per frame.
  std::thread renderThread([&] {
    core::ScopedVideoScheduling scheduling("program-render");
    mediaCore_.reportRenderWorkerStarted();
    // Cold start, BEFORE the clock and OUTSIDE coreMutex: the compositor's
    // pipeline build (Metal: a runtime shader compile) used to run inside the
    // first display tick, i.e. under coreMutex. With a cold shader cache that
    // hold measured 1.6-4.2 s on the macOS CI runner (`[render] STALL ...
    // slot=0 program=1822035us`) and every command sent meanwhile waited for
    // it. Commands are served normally while this runs; the first tick simply
    // starts after it. No frame is produced here.
    mediaCore_.warmUpRenderUnlocked();
    long long frames = 0;
    long long lockWaitUs = 0;
    long long renderUs = 0;
    long long drainUs = 0;
    auto rateStamp = std::chrono::steady_clock::now();
    // FIXED-CADENCE pacing. The deadline used to be `t0 + budget` with t0 read at
    // the top of EVERY iteration, so each frame's overshoot silently became the
    // next frame's start: a pure relative deadline that can only ever lose time.
    // Measured 17.27ms/frame => 57.9fps on a tick with 10ms of headroom — the
    // render was never the problem, the clock was. Accumulate from a fixed anchor
    // so a late frame is followed by a SHORTER wait and the average holds 60,
    // with bounded catch-up (same discipline as the audio worker's pacer) so a
    // genuinely overrunning tick can't build unpayable debt.
    constexpr long long kFrameBudgetUs = 16666;  // legacy interval diagnostic only
    constexpr int kMaxCatchUpFrames = 3;
    // Preserve the legacy late-interval diagnostic for log compatibility. It
    // counts gaps >1.5 periods, not exact dropped output frames. Anchored CPU
    // completion deadlines below count smaller overruns and skipped slots too.
    long long lateFrames = 0;
    long long worstFrameUs = 0;
    auto lastFrameStart = std::chrono::steady_clock::now();
    const auto cadenceAnchor = std::chrono::steady_clock::now();
    core::AnchoredFrameDeadlineTracker cadence;
    const auto elapsedNs = [&] {
      return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - cadenceAnchor).count());
    };
    const auto reportCadence = [&](const char* phase) {
      if (!::corevideo::core::nativeVerboseLoggingEnabled()) return;
      ::corevideo::core::nativeVerboseLogf("[render-deadlines] metricVersion=anchored-deadline-v1 stage=cpu-submission phase=%s elapsedNs=%lld completedSlots=%lld deadlineMisses=%lld skippedSlots=%lld maxLatenessNs=%lld gpuCompletionVerified=0 outputDeliveryVerified=0\n",
          phase, static_cast<long long>(elapsedNs()), static_cast<long long>(cadence.completedSlots()),
          static_cast<long long>(cadence.deadlineMisses()), static_cast<long long>(cadence.skippedSlots()),
          static_cast<long long>(cadence.maximumCompletionLatenessNs()));
    };
    reportCadence("begin");
#ifdef _WIN32
    // Raise the system timer resolution to 1ms so sub-frame sleeps in this loop are
    // accurate. The Windows default (~15.6ms) rounds any sleep up to a full tick, which
    // capped the 60fps-budget pace at ~33-45fps regardless of how cheap the render was.
    timeBeginPeriod(1);
#endif
    while (!stopping.load()) {
      const auto t0 = std::chrono::steady_clock::now();
      int64_t tickLockWaitNs = 0;
      int64_t tickWorkNs = 0;
      int64_t tickDrainNs = 0;
      {
        // Explicit long long: microseconds::rep is `long` on Linux/GCC and
        // `long long` on MSVC, so an `auto` here makes the std::max below a
        // deduction failure that breaks the Linux build only.
        const long long intervalUs = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::microseconds>(t0 - lastFrameStart).count());
        if (intervalUs > kFrameBudgetUs * 3 / 2) {
          ++lateFrames;
        }
        worstFrameUs = (std::max)(worstFrameUs, intervalUs);
        lastFrameStart = t0;
      }
      // #1037: everything the render tick needs from the Zoom engine roster is
      // read HERE, with coreMutex free. Taking ZoomEngineRuntime::mutex_ under
      // coreMutex stalls every command and the audio gather behind it. Only the
      // frame-selection group still takes it inside the tick (sanctioned).
      // #1056: the pre-read's own engine-mutex wait (the frame group runs here
      // since #1049), reported apart from the hold.
      const auto preReadWaitBefore = modules::EngineMutexGuardrail::threadWaitNs();
      auto engineInputs = mediaCore_.prepareRenderEngineInputsUnlocked();
      const auto tPreRead = std::chrono::steady_clock::now();
      const auto preReadEngineWaitNs = modules::EngineMutexGuardrail::threadWaitNs() - preReadWaitBefore;
      // #1056: per-phase attribution of this tick. Outlives the hold timer
      // (whose destructor formats it for an over-budget hold) and the lock
      // scope (a late tick with an in-budget hold is attributed below).
      core::RenderTickPhases tickPhases;
      std::int64_t tickHoldNs = 0;
      std::chrono::steady_clock::time_point tickEnd{};
      {
        std::unique_lock<std::mutex> lock(coreMutex);
        coreHandoff.wait(lock, [&] {
          return !commandWaitingForCore.load(std::memory_order_acquire) || stopping.load();
        });
        if (stopping.load()) break;
        // Increment 6 guardrail: sanctioned long-hold site — the video-only GPU
        // tick typically holds ~1-2ms; warn (rate-capped) past half a frame.
        core::ScopedLockHoldTimer holdGuard("render.display-tick",
                                            core::LockHoldGuardrail::kRenderTickBudgetUs, &tickPhases);
        const auto t1 = std::chrono::steady_clock::now();
        tickPhases.begin(holdGuard.startedAt());
        tickPhases.setSlot(cadence.slotIndex());
        tickPhases.setOutsideHold(
            std::chrono::duration_cast<std::chrono::nanoseconds>(tPreRead - t0).count(), preReadEngineWaitNs,
            std::chrono::duration_cast<std::chrono::nanoseconds>(holdGuard.startedAt() - tPreRead).count());
        core::RenderTickPhases::Scope tickPhaseScope(tickPhases);
        mediaCore_.renderDisplayTick(cadence.slotIndex(),
            std::chrono::duration_cast<std::chrono::nanoseconds>(cadenceAnchor.time_since_epoch()).count(),
            std::move(engineInputs));
        // Surface events are drained by the off-lock resource pump. Rendering
        // never formats JSON or enters the stdout mailbox.
        const auto tDrain = std::chrono::steady_clock::now();
        const auto t2 = std::chrono::steady_clock::now();
        tickEnd = t2;
        tickHoldNs = std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - holdGuard.startedAt()).count();
        tickLockWaitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
        tickWorkNs = std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t1).count();
        tickDrainNs = std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - tDrain).count();
        lockWaitUs += std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
        renderUs += std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count();
        drainUs += std::chrono::duration_cast<std::chrono::microseconds>(t2 - tDrain).count();
        // The 120-frame average below can hide a single multi-second stall; surface
        // any individual coreMutex acquire or render tick that blocks > 200ms.
        const auto holdLockMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        const auto holdRenderMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
        if (holdLockMs >= 200 || holdRenderMs >= 200) {
          ::corevideo::core::nativeLogf("[render] STALL lockWait=%lldms render=%lldms\n",
                       static_cast<long long>(holdLockMs), static_cast<long long>(holdRenderMs));
        }
      }
      // Wake the program-video-out worker HERE — coreMutex is released. Doing it
      // inside the scope above woke a thread that immediately blocked on the lock
      // we still held, and cost operator command p99 51ms -> 107ms.
      mediaCore_.notifyProgramFramePublished();
      // Same rule, same reason: the ISO submit worker is signalled by ISO frame
      // ARRIVAL (this render), never by Program submission, and the wake goes
      // out with coreMutex released.
      mediaCore_.notifyIsoVideoPublished();
      const auto previousMisses = cadence.deadlineMisses();
      cadence.recordCompletion(elapsedNs());
      const auto newMisses = cadence.deadlineMisses() - previousMisses;
      mediaCore_.reportRenderDeadlineMisses(newMisses);
      // #1056 review: a tick that was late while its HOLD stayed in budget
      // (pre-read blocked on the engine mutex, or a long coreMutex wait) gets
      // the same attribution line; the hold guardrail alone would miss it.
      {
        constexpr std::int64_t kFramePeriodNs = 16'666'667;
        const auto tickNs = std::chrono::duration_cast<std::chrono::nanoseconds>(tickEnd - t0).count();
        if (const char* reason = core::RenderTickPhases::frameAttributionReason(
                tickNs, tickHoldNs, core::LockHoldGuardrail::kRenderTickBudgetUs * 1000, kFramePeriodNs,
                newMisses > 0)) {
          (void)core::LockHoldGuardrail::recordLateTick("render.late-tick", reason, tickNs / 1000,
                                                       tickHoldNs / 1000, kFramePeriodNs / 1000, tickPhases);
        }
      }
      // Command fairness is handled by coreHandoff above. The pacer uses only
      // remaining deadline slack; never add six milliseconds to a costly frame.
      if (++frames >= 120) {
        const auto now = std::chrono::steady_clock::now();
        const double sec = std::chrono::duration<double>(now - rateStamp).count();
        reportCadence("sample");
        ::corevideo::core::nativeVerboseLogf("[render] %.1ffps  lockWait=%.1fms  render=%.1fms  drain=%.1fms  "
                     "dropped=%lld  worst=%.1fms  (avg/frame over %lld)\n",
                     sec > 0 ? frames / sec : 0.0, lockWaitUs / (frames * 1000.0),
                     renderUs / (frames * 1000.0), drainUs / (frames * 1000.0),
                     lateFrames, worstFrameUs / 1000.0, frames);
        frames = 0;
        lockWaitUs = 0;
        renderUs = 0;
        drainUs = 0;
        lateFrames = 0;
        worstFrameUs = 0;
        rateStamp = now;
      }
      // Precise 60fps pacer. sleep_for alone overshoots ~1-2ms even at
      // timeBeginPeriod(1), which capped a 12-13ms render tick at ~55fps. The old
      // solution slept then SPUN the final 1.5ms (yield loop) - 60x/s that is ~9% of a
      // core of pure spin, and during a system stress test (vcam + browser + DAW) it
      // showed up as OTHER apps' audio glitching. A high-resolution waitable timer
      // (Win10 1803+) gives ~0.5ms wakeup precision without burning the CPU; only a
      // ~200us yield tail remains to absorb the residual jitter. Heavy iterations
      // (work >= budget) blow past the deadline and run flat out, as before.
      const auto deadline = cadenceAnchor + std::chrono::nanoseconds(cadence.nextDeadlineOffsetNs());
#ifdef _WIN32
      static thread_local HANDLE pacerTimer = ::CreateWaitableTimerExW(
          nullptr, nullptr,
          CREATE_WAITABLE_TIMER_HIGH_RESOLUTION | CREATE_WAITABLE_TIMER_MANUAL_RESET,
          TIMER_ALL_ACCESS);
      // 200us tail. The old 500us guard existed to mask the RELATIVE-deadline pacer:
      // with `deadline = t0 + budget` every overshoot became the next frame's start,
      // so a 200us guard measured 58.7fps and 500us was needed to "re-lock" 60. The
      // deadline is now accumulated from a fixed anchor (above), which reclaims that
      // time by construction, so the guard no longer has drift to hide. Re-measured
      // on the owner's rig at 8x1080p60, 3 interleaved 40s drill runs each:
      //   500us -> 59.9/60.0/60.0 fps, 0 dropped, 64.1/63.3/64.5 s core CPU
      //   200us -> 60.0/60.0/60.0 fps, 0 dropped, 60.7/60.7/55.7 s core CPU
      // Same delivery (90-91%) and coreMutex over-budget (1-2%) either way; the CPU
      // ranges do not overlap. That reclaimed spin is in the exact loop implicated in
      // glitching OTHER apps' audio during the virtual-camera work, so it is worth
      // real money. Do not raise this without re-running the drill — and never raise
      // it to paper over a pacing bug again.
      constexpr auto kSpinGuardUs = std::chrono::microseconds(200);
      auto nowPace = std::chrono::steady_clock::now();
      if (pacerTimer != nullptr && nowPace + kSpinGuardUs < deadline) {
        const auto waitUs =
            std::chrono::duration_cast<std::chrono::microseconds>(deadline - nowPace) -
            kSpinGuardUs;
        LARGE_INTEGER due;
        due.QuadPart = -(waitUs.count() * 10);  // relative, 100ns ticks
        if (::SetWaitableTimer(pacerTimer, &due, 0, nullptr, nullptr, FALSE)) {
          ::WaitForSingleObject(pacerTimer, 20);
        }
      } else if (nowPace + std::chrono::microseconds(1500) < deadline) {
        std::this_thread::sleep_for((deadline - nowPace) - std::chrono::microseconds(1500));
      }
#else
      constexpr auto kSpinGuardUs = std::chrono::microseconds(1500);
      auto nowPace = std::chrono::steady_clock::now();
      if (nowPace + kSpinGuardUs < deadline) {
        std::this_thread::sleep_for((deadline - nowPace) - kSpinGuardUs);
      }
#endif
      while (std::chrono::steady_clock::now() < deadline) {
        // Tiny tail to absorb timer overshoot; yield keeps it civil.
        std::this_thread::yield();
      }
      // Bounded catch-up preserves the original clock and accounts every slot
      // it abandons, rather than silently resetting the clock after a stall.
      const auto skippedNow = cadence.advance(elapsedNs(), kMaxCatchUpFrames);
      mediaCore_.reportRenderDeadlineMisses(skippedNow);
      // The Studio footer's RENDER cell: this tick's time to the end of the render (pre-read, lock wait, render) and the
      // misses it caused. Recorded with coreMutex released; summarised off-lock at snapshot assembly.
      if (tickEnd != std::chrono::steady_clock::time_point{}) {
        mediaCore_.reportRenderTickTiming(
            std::chrono::duration_cast<std::chrono::nanoseconds>(tickEnd - t0).count(), newMisses + skippedNow);
      }
      // Publish after advance so skipped-slot evidence includes this exact
      // iteration, including the final partial log window during shutdown.
      mediaCore_.reportRenderWorkerProgress(
          cadence.completedSlots(), cadence.skippedSlots(), cadence.deadlineMisses(),
          cadence.maximumCompletionLatenessNs(), tickLockWaitNs, tickWorkNs, tickDrainNs);
    }
    reportCadence("end"); // includes the final partial 120-frame window
  });

  // Move-only drain under a short, opportunistic core lock. Formatting, queue
  // contention and final event retirement stay on this optional worker. Surface
  // announcements have their own bounded latest-per-surface lane, independent
  // of the six-message disposable thumbnail queue.
  std::thread resourcePumpThread([&] {
    while (!stopping.load()) {
      std::vector<Json> resources;
      core::SourceGradeState::EventBatch grades;
      {
        std::unique_lock<std::mutex> lock(coreMutex, std::try_to_lock);
        if (lock.owns_lock()) {
          core::ScopedLockHoldTimer timer("rpc.resource-drain", core::LockHoldGuardrail::kDefaultBudgetUs);
          // A waiting Designer draft is admitted here, never on the render
          // thread: its preparation is the same bounded work a set-grade-preview
          // command does under this lock (measured ~0.1 ms).
          mediaCore_.promoteGradePreviews();
          resources = mediaCore_.drainResourceEvents();
          grades = mediaCore_.captureGradePreviewEvents();
        }
      }
      for (const auto& event : resources) enqueueResource(event);
      for (const auto& event : std::move(grades).assemble()) enqueueResource(event);
      for (const auto& event : mediaCore_.drainOgrafEvents()) enqueueResource(event);  // own lock, not coreMutex
      std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
  });

  // Dedicated Zoom-frame pump: drains the engine frame queue -> stdout on its own
  // ~8ms cadence and NEVER takes the core lock. The render and command threads both
  // contend on the core lock (media-core-sync holds it 50-100ms), which starved the
  // Zoom drain and made the feed buffer (~360ms) and drop unevenly.
  // drainZoomVideoFrameEvents is thread-safe (engine's own mutex); enqueueFrame uses
  // the output mutex, so this is safe to run concurrently.
  std::thread zoomPumpThread([&] {
    while (!stopping.load()) {
      for (const auto& event : mediaCore_.drainZoomVideoFrameEvents()) {
        enqueueFrame(event.stringify());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
  });

  // Dedicated audio/output worker (Phase 2 decouple): drives the audio mix, routed-bus
  // matrix, monitor device render, BS.1770 loudness, encoder submit, output-sender
  // network sync and recording mux on a steady ~20ms cadence — finer & steadier than
  // the old bursty 250ms poll (better for the monitor device, not a new glitch source:
  // it reuses the source-drain model, no new PCM ring buffer). renderAudioOutputTick
  // takes coreMutex only briefly (gather/publish) and audioOutputMutex_ for the long
  // DSP/IO span, NEVER both at once, so the render thread is never blocked by it.
  std::thread audioOutputThread([&] {
    mediaCore_.reportAudioWorkerStarted();
#ifdef _WIN32
    // The worker is the program audio clock, not background application work.
    // MMCSS protects its 20 ms deadline from render/UI/build pressure without
    // using an unbounded time-critical priority.
    DWORD audioTaskIndex = 0;
    HANDLE audioMmcss = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &audioTaskIndex);
    if (audioMmcss != nullptr) {
      (void)::AvSetMmThreadPriority(audioMmcss, AVRT_PRIORITY_HIGH);
    }
#endif
    constexpr long long kAudioBudgetUs = 20000;  // 50Hz
    long long ticks = 0;
    long long workUs = 0;
    auto rateStamp = std::chrono::steady_clock::now();
    // Absolute-deadline pacer (audio overhaul spec 4.2). The prior relative
    // sleep_for(budget - work) added the Windows sleep overshoot (~1ms even at
    // timeBeginPeriod(1)) to EVERY period, so the cadence could only approach
    // 50Hz from below — it measured 47.3 ticks/s, a chronic ~6% shortfall the
    // real-time WASAPI monitor endpoint turned into silent underruns. Advance a
    // fixed deadline grid instead: overshoot on one tick is reclaimed on the
    // next, so the long-run cadence locks at 50.0.
    //
    // BOUNDED CATCH-UP on a blown deadline (2026-07-13). The old policy
    // re-anchored the grid to now on every blown deadline, on the premise that
    // "audio sources are drained whole, so skipped grid slots carry no lost
    // samples". That premise is false downstream: steadyAudioFrameFeed emits
    // at most ONE tick of samples per tick and used to shed its FIFO past 6 ticks, so
    // every skipped slot permanently loses 20ms of real-time audio. Measured on
    // the recording mux: ~48.2 ticks/s → the MP4 audio track ran 3.1% short of
    // video (925ms drift over a 30s recording). Now a blown deadline runs the
    // next tick IMMEDIATELY (no sleep) until the grid is regained — each
    // catch-up tick still drains exactly one 960-frame block, so the spec-4.2
    // fixed block size (and every DSP invariant behind it) is untouched. Only
    // Only re-anchor after 500 ms. The feed now retains 640 ms, allowing ordinary
    // control/render stalls to run catch-up ticks and preserve every PCM block.
    constexpr long long kMaxCatchupBehindUs = kAudioBudgetUs * 25;
    long long reanchors = 0;
    auto lastReanchorLog = std::chrono::steady_clock::now();
    auto deadline = std::chrono::steady_clock::now();
    while (!stopping.load()) {
      const bool collectDiagnostics = ::corevideo::core::nativeVerboseLoggingEnabled();
      if (!collectDiagnostics) { ticks = 0; workUs = 0; }
      if (collectDiagnostics && ticks == 0) rateStamp = std::chrono::steady_clock::now();
      const auto t0 = std::chrono::steady_clock::now();
      mediaCore_.setAudioTickScheduled100ns(
          std::chrono::duration_cast<std::chrono::nanoseconds>(deadline.time_since_epoch()).count() / 100);
      mediaCore_.renderAudioOutputTick(coreMutex);
      const auto audioWorkNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - t0).count();
      mediaCore_.reportAudioWorkerProgress(audioWorkNs);
      if (collectDiagnostics) {
        workUs += audioWorkNs / 1000;
      }
      if (collectDiagnostics && ++ticks >= 120) {
        const auto now = std::chrono::steady_clock::now();
        const double sec = std::chrono::duration<double>(now - rateStamp).count();
        ::corevideo::core::nativeVerboseLogf("[audioOut] %.1f ticks/s  work=%.1fms  (avg over %lld)\n",
                     sec > 0 ? ticks / sec : 0.0, workUs / (ticks * 1000.0), ticks);
        ticks = 0;
        workUs = 0;
        rateStamp = now;
      }
      deadline += std::chrono::microseconds(kAudioBudgetUs);
      const auto now = std::chrono::steady_clock::now();
      if (deadline <= now) {
        if (now - deadline > std::chrono::microseconds(kMaxCatchupBehindUs)) {
          mediaCore_.reportAudioWorkerReanchor(
              std::chrono::duration_cast<std::chrono::nanoseconds>(now - deadline).count());
          deadline = now;  // hopelessly behind: re-anchor (audio WILL be shed)
          ++reanchors;
          if (now - lastReanchorLog > std::chrono::seconds(5)) {
            ::corevideo::core::nativeLogf("[audioOut] pacer re-anchored %lld time(s): worker >500ms behind, real-time audio shed\n",
                         reanchors);
            lastReanchorLog = now;
            reanchors = 0;
          }
        }
        // else: behind but recoverable — loop immediately (catch-up tick).
      } else {
        std::this_thread::sleep_until(deadline);
      }
    }
#ifdef _WIN32
    if (audioMmcss != nullptr) {
      ::AvRevertMmThreadCharacteristics(audioMmcss);
    }
#endif
  });

  // Dedicated PROGRAM VIDEO OUT worker. Everything leaving the app used to be
  // sampled by the audio worker above, whose 20ms period is an AUDIO constant —
  // so a 60fps program was recorded and streamed at ~51fps. Raising that worker
  // to 60Hz would break the 960-sample block contract (spec 4.2) that its pacer
  // exists to hold, so video gets its own grid at the OUTPUT frame rate.
  //
  // Same absolute-deadline pacer as the audio worker and for the same reason: a
  // relative sleep_for adds the Windows overshoot (~1ms even at
  // timeBeginPeriod(1)) to every period, which can only approach the target from
  // below. Unlike audio there is nothing to "catch up" — a late video tick has
  // no buffered samples to shed — so a blown deadline just re-anchors.
  mediaCore_.setVideoOutputTickRunning(true);
  std::thread videoOutputThread([&] {
    mediaCore_.reportVideoOutputWorkerStarted();
    // NO PACER. renderVideoOutputTick BLOCKS until the compositor publishes a new
    // program frame (bounded ~20ms so it can still re-evaluate output state when
    // the program is idle), so the wait IS the pacing. Two paced designs were
    // measured and both were wrong: at 60Hz the sampler aliased against the 60Hz
    // producer and muxed 51.7fps, and at 120Hz the extra coreMutex acquisitions
    // dropped the 8x1080p60 drill to 57.4fps with a 141ms command p99.
    long long ticks = 0;
    long long workUs = 0;
    auto rateStamp = std::chrono::steady_clock::now();
    while (!stopping.load()) {
      const bool collectDiagnostics = ::corevideo::core::nativeVerboseLoggingEnabled();
      if (!collectDiagnostics) { ticks = 0; workUs = 0; }
      if (collectDiagnostics && ticks == 0) rateStamp = std::chrono::steady_clock::now();
      const auto t0 = std::chrono::steady_clock::now();
      mediaCore_.renderVideoOutputTick(coreMutex);  // blocks until a new frame
      const auto videoOutputWorkNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - t0).count();
      mediaCore_.reportVideoOutputWorkerProgress(videoOutputWorkNs);
      if (collectDiagnostics) {
        workUs += videoOutputWorkNs / 1000;
      }
      if (collectDiagnostics && ++ticks >= 120) {
        const auto now = std::chrono::steady_clock::now();
        const double sec = std::chrono::duration<double>(now - rateStamp).count();
        // `work` here INCLUDES the wait for the next frame, so it tracks the
        // frame interval rather than the cost of a submit.
        ::corevideo::core::nativeVerboseLogf("[videoOut] %.1f ticks/s  work=%.1fms  (avg over %lld)\n",
                     sec > 0 ? ticks / sec : 0.0, workUs / (ticks * 1000.0), ticks);
        ticks = 0;
        workUs = 0;
        rateStamp = now;
      }
    }
  });

  // Dedicated ISO VIDEO submit worker. ISO used to ride the Program video tick
  // above, gated on a Program submit — so a second free-running 60Hz clock
  // sampled the render thread's 60Hz ISO publication and beat against it (ISO
  // measured 45-53fps for sources at 60-240fps, and NON-MONOTONICALLY: a faster
  // source wrote fewer stem frames). Its own thread means ISO is driven by ISO
  // frame arrival and can never delay Program production, audio or playout
  // (rule 6). NO PACER: renderIsoVideoTick blocks on the arrival signal with a
  // 20ms liveness floor, and drains everything pending rather than sampling.
  std::thread isoVideoThread([&] {
    while (!stopping.load()) {
      mediaCore_.renderIsoVideoTick();
    }
  });

  // One lifecycle worker owns potentially blocking join/auth. The command loop
  // keeps servicing Take/Stop/Leave; pending work is bounded to one join.
  std::mutex joinMx;
  std::condition_variable joinCv;
  std::optional<std::pair<Json, std::uint64_t>> pendingJoin;
  std::atomic<std::uint64_t> joinGeneration{0};
  bool joinWorkerStopping = false;
  bool joinBusy = false;
  std::thread joinWorker([&] {
    for (;;) {
      Json request;
      std::uint64_t generation;
      {
        std::unique_lock<std::mutex> lock(joinMx);
        joinCv.wait(lock, [&] { return joinWorkerStopping || pendingJoin.has_value(); });
        if (joinWorkerStopping && !pendingJoin) return;
        request = std::move(pendingJoin->first);
        generation = pendingJoin->second;
        pendingJoin.reset();
      }
      const auto cancelled = [&] { return joinGeneration.load() != generation; };
      const auto operationId = "zoom-join-" + std::to_string(generation);
      const bool async = request.get("asyncOperation") && request.get("asyncOperation")->asBool();
      Json response;
      try {
        auto snapshot = joinHandler_ ? joinHandler_(*request.get("payload"), cancelled) :
            mediaCore_.joinZoom(*request.get("payload"), cancelled);
        // Async clients already received their acknowledgement and expect one
        // terminal completion. A synchronous caller gets the waiting snapshot now.
        while (async && snapshot.getString("meetingState") == "waiting_room" && !cancelled()) {
          std::unique_lock lock(joinMx);
          joinCv.wait_for(lock, std::chrono::milliseconds(250), cancelled);
          lock.unlock();
          if (!cancelled()) snapshot = mediaCore_.zoomEngineSnapshotUnlocked().value_or(Json{});
        }
        if (cancelled()) {
          response = failure(requestId(request), "operation-cancelled", "Zoom join was cancelled.");
        } else {
          auto operation = contracts::OperationStatus{processEpoch_, operationId,
              snapshot.getString("meetingState") == "waiting_room" ? "running" :
              snapshot.getString("meetingState") == "in_meeting" ? "completed" : "failed", {}};
          response = success(requestId(request), Json::Object{{"type", "zoom-join"},
              {"snapshot", snapshot}, {"operation", contracts::toJson(operation)}});
        }
      } catch (const std::exception& error) {
        response = failure(requestId(request), "zoom-join-failed", error.what());
      } catch (...) {
        response = failure(requestId(request), "zoom-join-failed", "Zoom lifecycle worker failed.");
      }
      // Serialize final publication with Leave/cancel invalidation. A completion
      // cannot pass its generation check and then overtake an accepted Leave.
      std::lock_guard<std::mutex> completionLock(joinMx);
      if (cancelled()) response = failure(requestId(request), "operation-cancelled", "Zoom join was cancelled.");
      if (async) {
        const auto* ok = response.get("ok");
        const auto* snapshot = response.get("snapshot");
        const std::string state = cancelled() ? "cancelled" :
            (ok && ok->asBool() && snapshot && snapshot->getString("meetingState") == "in_meeting" ? "completed" : "failed");
        enqueueResponse(Json(Json::Object{{"type", "operation-completed"},
            {"operation", contracts::toJson(contracts::OperationStatus{processEpoch_, operationId, state, {}})},
            {"result", response}}).stringify());
      } else {
        enqueueResponse(response.stringify());
      }
      joinBusy = false;
    }
  });

  // Optional thumbnail work owns its pump, independently of command/response
  // pressure. No readback is requested; only an existing bounded preview moves.
  std::thread programPreviewPumpThread([&] {
    while (!stopping.load()) {
      const auto p0 = std::chrono::steady_clock::now();
      std::vector<Json> previewEvents;
      std::unique_ptr<modules::ProgramFrame> previewJob;
      {
        std::unique_lock<std::mutex> lock(coreMutex, std::try_to_lock);
        if (!lock.owns_lock()) {
          std::this_thread::sleep_until(p0 + kFramePumpInterval);
          continue;
        }
        // The drain moves owning JSON values and leaves the producer queue empty.
        core::ScopedLockHoldTimer holdGuard("cmd.frame-pump",
                                            core::LockHoldGuardrail::kFramePumpBudgetUs);
        previewEvents = mediaCore_.drainProgramFramePreviewEvents();
        previewJob = mediaCore_.drainProgramPreviewJob();
      }
      const auto drainedAt = std::chrono::steady_clock::now();
      if (previewJob) {
        auto preview = modules::programFramePreviewJson(*previewJob);
        mediaCore_.publishEncodedProgramPreview(preview);
        if (!preview.isNull()) previewEvents.emplace_back(Json::Object{{"type", "program-frame-preview"}, {"preview", std::move(preview)}});
      }
      for (const auto& event : previewEvents) {
        enqueueFrame(event.stringify());
      }
      const auto pumpMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - p0).count();
      // Distinguish lock acquisition/drain from serialization/writer queue work.
      if (pumpMs >= 200) {
        const auto drainMs = std::chrono::duration_cast<std::chrono::milliseconds>(drainedAt - p0).count();
        ::corevideo::core::nativeLogf("[pump] preview total=%lldms lockWaitAndDrain=%lldms serializeAndEnqueue=%lldms\n",
                     static_cast<long long>(pumpMs), static_cast<long long>(drainMs),
                     static_cast<long long>(pumpMs - drainMs));
      }
      std::this_thread::sleep_until(p0 + kFramePumpInterval);
    }
  });

  // Fast meters channel (remote A1): one `audio-meters` event per
  // kAudioMeterFrameInterval (25 Hz), measured over exactly the audio the
  // worker mixed since the previous frame. takeAudioMeterFrame() takes only
  // the meter board's own mutex — never coreMutex or audioOutputMutex_ — so a
  // slow snapshot, a command burst or the DSP span cannot delay a frame. The
  // event rides the latest-wins resource lane under one fixed key: a slow
  // stdout reader coalesces meter frames instead of queueing them, and a full
  // lane drops the frame rather than waiting (meters are disposable).
  std::thread audioMeterPumpThread([&] {
    static const std::string kMeterLaneKey = "audio-meters::";
    auto deadline = std::chrono::steady_clock::now();
    while (!stopping.load()) {
      deadline = core::nextAudioMeterDeadline(deadline, std::chrono::steady_clock::now());
      if (auto frame = mediaCore_.takeAudioMeterFrame()) {
        std::string message = audioMeterFrameJson(*frame).stringify();
        ResourceEventLane::PushResult result;  // retired bytes free after the lock
        {
          std::lock_guard<std::mutex> lock(outMx);
          if (outResources.canPush(kMeterLaneKey, message.size())) {
            result = outResources.push(kMeterLaneKey, std::move(message));
          }
        }
        if (result.admitted) outCv.notify_all();
      }
      std::this_thread::sleep_until(deadline);
    }
  });

  ResponseAssemblyLane assembly(snapshotAssembler_, enqueueResponse);
  {  // #1705: each reply's assembly, on the steady clock, for the latency trace
    const auto steadyMs = [](std::chrono::steady_clock::time_point at) {
      return std::chrono::duration<double, std::milli>(at.time_since_epoch()).count();
    };
    assembly.setObserver([this, steadyMs](const ResponseAssemblyLane::Job& job, auto started, auto projected,
                                          auto serialized, auto enqueued, uint64_t responseSequence) {
      if (job.requestReceivedMs <= 0) return;
      graphics::GraphicsInstances::ReplyStamp reply;
      reply.assembleStartMs = steadyMs(started); reply.projectedMs = steadyMs(projected);
      reply.serializedMs = steadyMs(serialized); reply.enqueuedMs = steadyMs(enqueued);
      reply.responseSequence = responseSequence;
      mediaCore_.noteReplyAssembled(job.requestReceivedMs, reply);
    });
  }
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(inMx);
      if (inQ.empty() && !inputClosed.load()) {
        inCv.wait_for(lock, std::chrono::milliseconds(10),
                      [&] { return !inQ.empty() || inputClosed.load(); });
      }
    }

    // Drain ALL queued commands before rendering so a burst (e.g. the Zoom join
    // sequence) is serviced immediately and is never paced by the display tick.
    for (;;) {
      std::optional<Json> request;
      Stamp enqueuedAt;
      {
        std::lock_guard<std::mutex> lock(inMx);
        if (inQ.empty()) break;
        auto entry = inQ.pop();
        request = std::move(entry.request);
        enqueuedAt = entry.enqueuedAt;
      }
      const auto dequeuedAt = std::chrono::steady_clock::now();
      const auto queueWaitMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(dequeuedAt - enqueuedAt).count();
      {
        const std::string reqType = request->getString("type");
        // P2 launch window (fix round 2, M-a): requests this loop answers
        // without handle() (comms-*, the graphics fetches, zoom-snapshot)
        // close it exactly as handle() does for every other command.
        if (reqType != "handshake" && reqType != "ping") mediaCore_.closeOutputWatermarkLaunchWindow();
        Json response;
        std::unique_ptr<core::CoreStateCapture> capture;
        core::SnapshotProjection projection = core::SnapshotProjection::Session;
        std::chrono::steady_clock::time_point h0, h1;
        std::optional<Json> lockFreeResponse;
        std::optional<DeferredEngineSpine> deferredSpine;
        bool handledWithoutCore = false;
        long long capacityWaitUs = 0, coreWaitUs = 0;
        if ((reqType == "zoom-leave" || reqType == "zoom-cancel") &&
            (!request->get("protocolVersion") || contracts::validateProtocolVersion(*request->get("protocolVersion")))) {
          std::lock_guard<std::mutex> lock(joinMx);
          ++joinGeneration; // invalidate auth/spawn/admission waits before applying Leave
          joinCv.notify_all();
        }
        if (reqType.rfind("comms-", 0) == 0) {
          // Comms (Zoom talkback): a talk key must not wait on coreMutex. The
          // engine runtime validates and queues the line under its own mutex;
          // no CoreStateCapture, so no response-assembly slot either.
          h0 = std::chrono::steady_clock::now();
          lockFreeResponse = handleCommsWithoutCore(*request);
          h1 = std::chrono::steady_clock::now();
        }
        if (reqType == "zoom-feed-join" || reqType == "zoom-feed-leave") {
          // The Zoom feed (#1538 phase 2): its controller validates and queues
          // under its own mutex; the blocking join runs on its own worker.
          h0 = std::chrono::steady_clock::now();
          lockFreeResponse = handleZoomFeedWithoutCore(*request);
          h1 = std::chrono::steady_clock::now();
        }
        if (reqType == "graphics-template-thumbnail-fetch") {
          // Graphics operate P2 Task 12: row thumbnail pixels are cosmetic.
          // The thumbnail cache answers under its own lock: no coreMutex, no
          // response-assembly slot, so an operator command never waits on one.
          h0 = std::chrono::steady_clock::now();
          lockFreeResponse = handleThumbnailFetchWithoutCore(*request);
          h1 = std::chrono::steady_clock::now();
        }
        if (reqType == "graphics-template-catalog-fetch") {
          // Finish task F.0: full template rows by revision. Read from the
          // registry's published lease: no coreMutex, no response-assembly
          // slot, so an operator command never waits on a catalog fetch.
          h0 = std::chrono::steady_clock::now();
          lockFreeResponse = handleTemplateCatalogFetchWithoutCore(*request);
          h1 = std::chrono::steady_clock::now();
        }
        if (reqType == "zoom-snapshot") {
          // #1048 C2: with an engine configured, zoom-snapshot is a pure engine
          // read (a full roster JSON under the engine mutex): answered here,
          // with no coreMutex. Without one it falls through to the locked path.
          // It bypasses assembly.waitForCapacity() on purpose: it carries no
          // CoreStateCapture, so it never occupies a response-assembly slot.
          h0 = std::chrono::steady_clock::now();
          lockFreeResponse = handleWithoutCore(*request);
          h1 = std::chrono::steady_clock::now();
        }
        if (reqType == "zoom-join" && (joinHandler_ || mediaCore_.zoomEngineConfigured()) &&
            request->get("payload") && request->get("payload")->isObject() &&
            (!request->get("protocolVersion") || contracts::validateProtocolVersion(*request->get("protocolVersion")))) {
          std::lock_guard<std::mutex> lock(joinMx);
          if (joinBusy) {
            enqueueResponse(failure(requestId(*request), "operation-in-progress",
                "A Zoom join is already in progress; cancel or leave before retrying.").stringify());
          } else {
            joinBusy = true;
            const auto generation = ++joinGeneration;
            if (request->get("asyncOperation") && request->get("asyncOperation")->asBool()) {
              enqueueResponse(success(requestId(*request), Json::Object{{"type", "zoom-join"},
                  {"operation", contracts::toJson(contracts::OperationStatus{processEpoch_,
                      "zoom-join-" + std::to_string(generation), "accepted", {}})}}).stringify());
            }
            pendingJoin = std::make_pair(*request, generation);
            joinCv.notify_one();
          }
          continue;
        } else if (reqType == "register-grade-document") {
          // Content parsing owns only the registry mutex; production does not wait.
          h0 = std::chrono::steady_clock::now(); response = handle(*request); h1 = std::chrono::steady_clock::now();
        } else if (lockFreeResponse) {
          handledWithoutCore = true;
          response = std::move(*lockFreeResponse);
        } else {
          // Backpressure is admitted before acquiring the render lock.
          const auto capacityStarted = std::chrono::steady_clock::now();
          assembly.waitForCapacity();
          const auto capacityFinished = std::chrono::steady_clock::now();
          auto lock = lockCommandCore();
          const auto coreAcquired = std::chrono::steady_clock::now();
          capacityWaitUs = std::chrono::duration_cast<std::chrono::microseconds>(capacityFinished - capacityStarted).count();
          coreWaitUs = std::chrono::duration_cast<std::chrono::microseconds>(coreAcquired - capacityFinished).count();
          // #1048: an over-budget command hold names its command type in the
          // [lock-hold-attribution] line (production; [command-lock] is verbose only).
          const CommandHoldDetail commandDetail(reqType);
          // Commands apply state and copy a snapshot under the lock; live render
          // cadence belongs to the display worker. Keep the existing budget as
          // a regression backstop above the 30ms [cmd] warning below.
          core::ScopedLockHoldTimer holdGuard("cmd.handle",
                                              core::LockHoldGuardrail::kCommandHandleBudgetUs, &commandDetail);
          // #1048: spine sync defers its engine work and the read-only
          // responses assemble after releasing coreMutex.
          std::optional<modules::ForbidEngineMutexScope> engineGate;
          if (reqType == "zoom-media-spine-sync" || reqType == "zoom-snapshot" ||
              reqType == "snapshot" || reqType == "get-output-session" || reqType == "get-output-health") {
            engineGate.emplace("cmd.handle");
          }
          h0 = std::chrono::steady_clock::now();
          {  // #1705: the request's own timing, for the latency trace of what it applies
            const auto steadyMs = [](std::chrono::steady_clock::time_point at) {
              return std::chrono::duration<double, std::milli>(at.time_since_epoch()).count();
            };
            const double utcNowMs = std::chrono::duration<double, std::milli>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            graphics::GraphicsInstances::RequestStamp stamp;
            stamp.receivedMs = steadyMs(enqueuedAt);
            stamp.receivedUtcMs = utcNowMs - (steadyMs(h0) - stamp.receivedMs);
            stamp.dequeuedMs = steadyMs(dequeuedAt);
            stamp.coreAcquiredMs = steadyMs(coreAcquired);
            mediaCore_.noteRequestReceived(stamp);
          }
          mediaCore_.setSnapshotDeferrer([&](std::unique_ptr<core::CoreStateCapture> value, core::SnapshotProjection kind) {
            capture = std::move(value); projection = kind; return Json(nullptr);
          });
          engineSpineDeferral_ = &deferredSpine;
          try { response = handle(*request); }
          catch (...) { engineSpineDeferral_ = nullptr; mediaCore_.setSnapshotDeferrer({}); throw; }
          engineSpineDeferral_ = nullptr;
          mediaCore_.setSnapshotDeferrer({});
          mediaCore_.noteRequestReceived({});  // #1705: a later Hide the core starts itself carries no request
          h1 = std::chrono::steady_clock::now();
        }
        // #1048 C1: coreMutex is released here; the spine's engine half runs now.
        // It is timed separately: it no longer counts as a lock hold, but a
        // slow syncSpine still stalls the command thread and must be visible.
        long long engineHalfUs = 0;
        if (deferredSpine) {
          const auto e0 = std::chrono::steady_clock::now();
          response = finishDeferredEngineSpine(*deferredSpine);
          engineHalfUs = std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - e0).count();
          if (engineHalfUs >= 30'000) {
            ::corevideo::core::nativeLogf("[cmd] '%s' engine half lock-free %lldms (render unaffected)\n",
                reqType.c_str(), engineHalfUs / 1000);
          }
        }
        const auto engineHalfMs = engineHalfUs / 1000;
        const auto heldMs = std::chrono::duration_cast<std::chrono::milliseconds>(h1 - h0).count();
        const auto heldUs = std::chrono::duration_cast<std::chrono::microseconds>(h1 - h0).count();
        ::corevideo::core::nativeVerboseLogf("[request-timing] type=%.80s queue_us=%lld capacity_us=%lld core_wait_us=%lld handle_us=%lld engine_us=%lld deferred=%u\n",
            reqType.c_str(), static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(dequeuedAt - enqueuedAt).count()),
            capacityWaitUs, coreWaitUs, static_cast<long long>(heldUs), engineHalfUs, capture ? 1u : 0u);
        if (heldUs > core::LockHoldGuardrail::kCommandHandleBudgetUs) {
          ::corevideo::core::nativeVerboseLogf("[command-lock] type=%.80s held_us=%lld engine_half_us=%lld capture_deferred=%u\n",
              reqType.c_str(), static_cast<long long>(heldUs), engineHalfUs, capture ? 1u : 0u);
        }
        const auto lockWaitMs = std::chrono::duration_cast<std::chrono::milliseconds>(h0 - dequeuedAt).count();
        if (heldMs >= 30) {
          const bool lockFree = handledWithoutCore || (reqType == "zoom-join" && mediaCore_.zoomEngineConfigured());
          ::corevideo::core::nativeLogf("[cmd] '%s' %s %lldms%s\n", reqType.c_str(),
                       lockFree ? "handled lock-free in" : "held core lock",
                       static_cast<long long>(heldMs), lockFree ? " (render unaffected)" : " (starves render)");
        }
        // The whole in-core latency for this request: time spent waiting in inQ +
        // waiting for coreMutex + handling. If this is small but the host still
        // times out, the delay is downstream in the writer/pipe (see [writer]).
        if (queueWaitMs + lockWaitMs + heldMs + engineHalfMs >= 500) {
          ::corevideo::core::nativeLogf("[req] '%s' queueWait=%lldms lockWait=%lldms handle=%lldms engineHalf=%lldms (total in-core=%lldms)\n",
                       reqType.c_str(), static_cast<long long>(queueWaitMs),
                       static_cast<long long>(lockWaitMs), static_cast<long long>(heldMs),
                       static_cast<long long>(engineHalfMs),
                       static_cast<long long>(queueWaitMs + lockWaitMs + heldMs + engineHalfMs));
        }
        // handle() returns an owning snapshot. Serialization can be expensive
        // for a full production sync, and does not need to block the renderer.
        if (capture) {
          const std::string field = projection == core::SnapshotProjection::Health ? "health" :
              projection == core::SnapshotProjection::Profile ? "profile" :
              reqType == "get-output-session" ? "session" : "snapshot";
          ResponseAssemblyLane::Job job{std::move(response), std::move(capture), projection, field};
          job.requestReceivedMs = std::chrono::duration<double, std::milli>(enqueuedAt.time_since_epoch()).count();
          assembly.submit(std::move(job));
          continue;
        }
        const auto serializeStart = std::chrono::steady_clock::now();
        auto responseStr = response.stringify();
        const auto serializeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - serializeStart).count();
        if (serializeMs >= 30) {
          ::corevideo::core::nativeLogf("[response] '%s' serialize=%lldms bytes=%zu (outside core lock)\n",
                       reqType.c_str(), static_cast<long long>(serializeMs), responseStr.size());
        }
        const auto serializedAt = std::chrono::steady_clock::now();
        const auto responseSequence = enqueueResponse(responseStr);
        {  // #1705: a reply serialized here (no deferred snapshot) is reported the same way
          const auto steadyMs = [](std::chrono::steady_clock::time_point at) {
            return std::chrono::duration<double, std::milli>(at.time_since_epoch()).count(); };
          graphics::GraphicsInstances::ReplyStamp reply;
          reply.assembleStartMs = reply.projectedMs = steadyMs(serializeStart);
          reply.serializedMs = steadyMs(serializedAt);
          reply.enqueuedMs = steadyMs(std::chrono::steady_clock::now());
          reply.responseSequence = responseSequence;
          mediaCore_.noteReplyAssembled(steadyMs(enqueuedAt), reply);
        }
      }
    }

    {
      std::lock_guard<std::mutex> lock(inMx);
      if (inQ.empty() && inputClosed.load()) {
        break;
      }
    }


  }

  {
    std::lock_guard<std::mutex> lock(joinMx);
    ++joinGeneration;
    joinWorkerStopping = true;
  }
  joinCv.notify_one();
  joinWorker.join(); // waits only for cancellation-aware spawn/auth teardown, never coreMutex
  assembly.finish(); // drain accepted responses while media owners still exist
  {
    // outResources waits on this predicate under outMx. Atomicity alone does
    // not prevent a notification being lost between its check and its wait.
    std::lock_guard<std::mutex> lock(outMx);
    stopping.store(true);
  }
  coreHandoff.notify_all();
  outCv.notify_all();
  if (renderThread.joinable()) {
    renderThread.join();
  }
  // The render producer is gone. Stop its scheduled consumer now, before
  // unrelated resource/output retirement can leave empty slots ticking.
  mediaCore_.stopProgramDelivery();
  if (resourcePumpThread.joinable()) resourcePumpThread.join();
  if (programPreviewPumpThread.joinable()) programPreviewPumpThread.join();
  if (audioMeterPumpThread.joinable()) audioMeterPumpThread.join();
  mediaCore_.setProgramPreviewPumpActive(false);
  if (zoomPumpThread.joinable()) {
    zoomPumpThread.join();
  }
  if (videoOutputThread.joinable()) {
    videoOutputThread.join();
  }
  mediaCore_.setVideoOutputTickRunning(false);
  if (isoVideoThread.joinable()) {
    // Bounded by the tick's own 20ms wait — it takes no lock the shutdown path holds.
    mediaCore_.notifyIsoVideoPublished();
    isoVideoThread.join();
  }
  if (audioOutputThread.joinable()) {
    audioOutputThread.join();
  }
  if (reader.joinable()) {
    reader.join();
  }
  // Every producer is joined. Transfer final accepted metadata before writer
  // termination; terminal saturation is explicitly cancelled, never waited on.
  for (const auto& event : mediaCore_.drainResourceEvents()) enqueueResource(event);
  for (const auto& event : mediaCore_.drainGradePreviewEvents()) enqueueResource(event);
  if (resourceCancelled || resourceOversized)
    ::corevideo::core::nativeLogf("[rpc] resource terminal-cancelled=%llu oversized=%llu\n",
        static_cast<unsigned long long>(resourceCancelled), static_cast<unsigned long long>(resourceOversized));
  ::corevideo::core::nativeLogf("[resource-pump] formatted=%llu format_total_us=%llu format_max_us=%llu mailbox_wait_total_us=%llu mailbox_wait_max_us=%llu\n",
      static_cast<unsigned long long>(resourceFormatted), static_cast<unsigned long long>(formatTotalUs),
      static_cast<unsigned long long>(formatMaxUs), static_cast<unsigned long long>(admissionTotalUs),
      static_cast<unsigned long long>(admissionMaxUs));
  if (writerWaitHooks_.stop) writerWaitHooks_.stop(false);
  {
    // Publish the terminal predicate under the writer's wait mutex. Otherwise
    // notify can land after a false predicate check but before wait releases it.
    std::lock_guard<std::mutex> lock(outMx);
    writerStopping.store(true);
  }
  outCv.notify_all();
  if (writerWaitHooks_.stop) writerWaitHooks_.stop(true);
  if (writer.joinable()) {
    writer.join();
  }
}

void JsonRpcServer::flushFrameEvents(std::ostream& output) {
  for (const auto& event : mediaCore_.drainZoomVideoFrameEvents()) {
    output << event.stringify() << '\n';
  }
  for (const auto& event : mediaCore_.drainProgramFramePreviewEvents()) {
    output << event.stringify() << '\n';
  }
  for (const auto& event : mediaCore_.drainProgramSharedTextureEvents()) {
    output << event.stringify() << '\n';
  }
  for (const auto& event : mediaCore_.drainParticipantSharedTextureEvents()) {
    output << event.stringify() << '\n';
  }
  for (const auto& event : mediaCore_.drainGradePreviewEvents()) {
    output << event.stringify() << '\n';
  }
  for (const auto& event : mediaCore_.drainMultiviewSharedTextureEvents()) {
    output << event.stringify() << '\n';
  }
  for (const auto& event : mediaCore_.drainPreviewSharedTextureEvents()) {
    output << event.stringify() << '\n';
  }
}

Json JsonRpcServer::success(const Json& id, Json::Object payload) const {
  payload.emplace("id", id);
  payload.emplace("ok", true);
  return payload;
}

Json JsonRpcServer::failure(const Json& id, std::string code, std::string message) const {
  return Json::Object{
      {"id", id},
      {"ok", false},
      {"error", Json::Object{{"code", std::move(code)}, {"message", std::move(message)}}},
  };
}

}  // namespace corevideo::rpc
