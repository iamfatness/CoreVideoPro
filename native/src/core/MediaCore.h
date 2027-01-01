#pragma once
#include "ograf/OgrafAdapterHost.h"
#include "ograf/OgrafCatalog.h"
#include "ograf/OgrafController.h"
#include "ograf/OgrafMediaTranscode.h"
#include "core/ProgramBlackout.h"
#include "core/ColourSample.h"
#include "core/ResourceEventStaging.h"
#include "graphics/GraphicsInstances.h"

#include "core/SourcePreviewDemand.h"
#include "modules/GraphicsKeyPreview.h"
#include "core/SourceSheetPlan.h"
#include "compositor/TilesMembership.h"
#include "compositor/TilesHoldEpisodeLog.h"
#include "compositor/TilesPlanAnimation.h"
#include "compositor/SmartMove.h"
#include "compositor/FramingGlide.h"
#include "core/TilesWallSource.h"
#include "core/GradePreviewController.h"
#include "core/SourceGradeState.h"
#include "core/Director.h"
#include "core/AudioOutputObservation.h"
#include "core/AudioMeterFrame.h"
#include "core/MonitorShedPolicy.h"
#include "core/RenderWorkDistribution.h"
#include "core/RenderTimingWindow.h"
#include "core/OutputLifecyclePolicy.h"
#include "core/FollowSpeakerHold.h"
#include "core/ScreenShareHold.h"
#include "core/SpeakerFloor.h"
#include "core/RouteSourcePolicy.h"
#include "core/BarsToneSource.h"
#include "core/RenderedPlacement.h"
#include "core/RenderedProgramSources.h"
#include "core/PendingTakeTally.h"
#include "modules/SourceVideoDemand.h"
#include "core/RenderedSceneAttributionPolicy.h"
#include "core/ProgramSourceAdmissionLog.h"
#include "core/SourceBus.h"
#include "core/IsoVideoIngress.h"
#include "core/IsoDeparture.h"
#include "core/AudioRouteControlState.h"
#include "core/MediaTransports.h"
#include "core/SourceContinuityLedger.h"
#include "core/SourceRegistry.h"
#include "core/TakeRecordPolicy.h"
#include "core/ProgramAudioDelay.h"
#include "core/GuestAvSync.h"
#include "core/PluginHostScan.h"
#include "modules/BrowserSourceHostAdapter.h"
#include "modules/PluginHostClient.h"
#include "modules/PluginHostRespawnPolicy.h"
#include "modules/AudioDsp.h"
#include "modules/AudioMastering.h"
#include "modules/AudioReturnBus.h"
#include "modules/AudioReturnDeviceOutput.h"
#include "modules/VirtualCameraPublisher.h"
#include "modules/MultiviewSrtOutput.h"
#include "modules/RemoteAudioTap.h"
#include "modules/WhipPublisher.h"
#include "modules/Interfaces.h"
#include "modules/StillMediaFrameCache.h"
#include "modules/ZoomEngineRuntime.h"
#include "modules/ZoomFeedController.h"
#include "rpc/Json.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace corevideo::core {

class AudioMeterBoard;

// Tiles wall layer (T1, docs/2026-08-15-corevideo-tiles-T1-core-wall):
// declared at namespace scope (NOT nested in MediaCore, unlike SceneRouteState)
// because MediaCore::tilesLayerForTest() returns a const reference to it from
// the public section, which needs the type complete at that point in the
// single-pass class parse — a nested definition further down (beside
// SceneRouteState) would still be an incomplete type there and fail to compile.
struct TilesStyle {
  std::string tileAspect = "16:9";     // 16:9|4:3|5:4|1:1|3:4|9:16|custom
  double customAspectRatio = 16.0 / 9.0;
  double gutterPercent = 0.741;
  double marginPercent = 0.741;
  std::string backgroundColor = "#000000";
  std::string backgroundSourceId;
  bool manualFill = false;
  bool animateLayout = false;
  int animationDurationMs = 350;
  // #1073: one name line per member tile, in the scene lower-third style
  // (compositor/TilesNameLine.h). Wire key "nameEachTile".
  bool nameEachTile = false;
  modules::TilesDecoration decoration;
};

struct TilesMemberOverride {
  bool hasRect = false;
  modules::CompositorLayerRect rect{0.f, 0.f, 1.f, 1.f};
  float cropLeftPercent = 0.f;
  float cropRightPercent = 0.f;
  bool hasZ = false;
  int z = 0;
};

struct TilesLayerState {
  float opacity = 1.f;
  bool transparentBackground = false;
  bool present = false;
  std::string layerId;
  int order = 0;
  // NOTE the namespace: MediaCore.h is in `corevideo::core`, the rect type is
  // in `corevideo::modules`. Both CompositorLayerRect and the compositor's
  // LayerRect are {x, y, width, height} floats with identical layout, so
  // braced conversion between them in Task 4 is safe — but the qualification
  // is not optional and will not compile without it.
  modules::CompositorLayerRect rect{0.f, 0.f, 1.f, 1.f};
  std::vector<std::string> members;   // ordered "zoom:<pid>" / "capture:<id>"
  TilesStyle style;
  std::map<std::string, TilesMemberOverride> overrides;
};

class CoreStateCapture;
enum class SnapshotProjection { Session, Health, Profile };

class MediaCore {
  friend class CoreStateCapture;
 public:
  using SnapshotDeferrer = std::function<rpc::Json(std::unique_ptr<CoreStateCapture>, SnapshotProjection)>;
  void setSnapshotDeferrer(SnapshotDeferrer deferrer) { snapshotDeferrer_ = std::move(deferrer); }
  // #1705: the request the command loop is about to apply (steady and UTC ms); the
  // graphics layer keeps it with the exit a Hide starts (programExitTiming).
  void noteRequestReceived(const graphics::GraphicsInstances::RequestStamp& stamp) { graphicsInstances_.setRequestStamp(stamp); }
  // #1705: the reply path, from the threads that own it (no coreMutex): the response
  // assembler reports each reply it built, the stdout writer each response it wrote (by
  // the steady ms it was queued at). The render tick matches them (FIFO) and hands them
  // to the graphics layer.
  void noteReplyAssembled(double requestReceivedMs, const graphics::GraphicsInstances::ReplyStamp& reply) {
    if (requestReceivedMs <= 0) return;
    std::lock_guard<std::mutex> lock(replyStampsMutex_);
    replyStamps_.emplace_back(requestReceivedMs, reply);
    while (replyStamps_.size() > 64) replyStamps_.pop_front();
  }
  // Stdout writer thread: response `sequence` (its queue position) reached the pipe.
  // Lock-free and allocation-free (a fixed ring, seqlock-published).
  void noteResponseWritten(uint64_t sequence, double writtenMs) noexcept {
    auto& slot = writtenRing_[sequence % writtenRing_.size()];
    slot.sequence.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    slot.atMs.store(writtenMs, std::memory_order_relaxed);
    slot.sequence.store(sequence, std::memory_order_release);
  }
  // Production startup only (main.cpp): the built-in style packs under
  // graphicsPacksDirectory() join the graphics catalog (slice 11).
  bool loadBuiltInGraphicsPacks(const std::string& dir) { return graphicsInstances_.loadBuiltInPacks(dir); }
  // Row thumbnail pixels for graphics-template-thumbnail-fetch (P2 Task 12).
  // Called WITHOUT coreMutex by the RPC loop: it reads only the thumbnail
  // cache under that cache's own lock (graphicsInstances_ lives as long as
  // the core), so a cosmetic fetch never queues for the core lock.
  std::vector<graphics::GraphicsInstanceThumbnails::Fetched> graphicsThumbnailsUnlocked(const std::vector<std::string>& keys) const {
    return graphicsInstances_.fetchThumbnails(keys);
  }
  // Finish task F.0: full template catalog rows for graphics-template-catalog-fetch.
  // Called WITHOUT coreMutex by the RPC loop: it reads only the registry's
  // published lease (an atomic load), so the fetch never queues for the core lock.
  graphics::GraphicsTemplateRegistry::CatalogFetch graphicsTemplateCatalogUnlocked(
      const std::vector<std::pair<std::string, int>>& keys) const {
    return graphicsInstances_.fetchTemplateCatalog(keys);
  }
  // The handshake opt-in ("graphicsCatalog":"fetch"): snapshots carry the
  // catalog summary and templatesRevision instead of the full rows. Under coreMutex.
  void setGraphicsTemplateCatalogByFetch(bool byFetch, int defaultVersion = 0) {
    graphicsInstances_.setTemplateCatalogByFetch(byFetch, defaultVersion);
  }
  // Trial output watermark (platform phase 2, contract P2; compositor/OutputWatermark.h).
  // Launch-only. The launch window closes at the FIRST of: an explicit
  // handshake (this call), the first command other than handshake/ping
  // (JsonRpcServer::handle), and the first Program frame delivered to an
  // output (closeOutputWatermarkLaunchWindow). While it is open, true hands
  // compositor::trialWatermarkImage() to the compositor and the encoder (ISO
  // feeds) and marks every CPU fallback thumbnail MediaCore fans out; false, or
  // any call after it closed, changes nothing. A core that is never launched
  // with true loads no image and calls no watermark seam, so licensed and
  // default outputs stay byte-identical. Returns the state.
  compositor::OutputWatermarkState setOutputWatermarkAtLaunch(bool trial);
  // Closes the launch window without deciding trial (idempotent, any thread).
  void closeOutputWatermarkLaunchWindow() { outputWatermarkDecided_.store(true, std::memory_order_release); }
  [[nodiscard]] bool outputWatermarkLaunchWindowOpen() const {
    return !outputWatermarkDecided_.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool outputWatermarkEngaged() const { return outputWatermarkEngaged_; }
  // set-output-watermark {enabled:false}: hands nullptr to both (only when the
  // watermark was on) and closes the launch window, so nothing can set it again
  // in this process. A running show's outputs only go from marked to clean.
  void clearOutputWatermark();
  // Off unless launched with the watermark; Unsupported when the compositor has
  // no stage; otherwise the compositor's own On / Unavailable.
  [[nodiscard]] compositor::OutputWatermarkState outputWatermarkState() const;
  // The handshake echo: "trial" (launched with it, stage present), "unsupported", or "off".
  [[nodiscard]] std::string outputWatermarkHandshakeEcho() const;
  // Snapshot compositor.outputWatermark: {state, reason?}; reason is the warning
  // output-watermark-unavailable when the stage failed open.
  [[nodiscard]] rpc::Json outputWatermarkFact() const;
  explicit MediaCore(modules::ModuleSet modules = modules::createDefaultModules());
  // Clears the compositor's vcam sink before members are destroyed (see the
  // definition — the publisher outlives nothing without it).
  ~MediaCore();

  [[nodiscard]] rpc::Json profile() const;
  [[nodiscard]] rpc::Json sessionState() const;
  [[nodiscard]] rpc::Json health() const;
  [[nodiscard]] rpc::Json captureDevices() const;
  [[nodiscard]] rpc::Json selectCaptureInput(const std::string& deviceId, const std::string& inputId);
  [[nodiscard]] rpc::Json setCaptureAudioSyncOffset(const std::string& deviceId, int offsetMs);
  [[nodiscard]] rpc::Json setZoomGuestAvSyncOffset(const std::string& participantId, int offsetMs);
  [[nodiscard]] rpc::Json connectCaptureDevice(const std::string& deviceId,
                                               const std::string& outputSourceId = std::string());
  [[nodiscard]] rpc::Json disconnectCaptureDevice(const std::string& deviceId);
  void registerCaptureShm(const std::string& deviceId, const std::string& shmName, int width, int height);
  void unregisterCaptureShm(const std::string& deviceId);
  // Browser sources (docs/capture-sources-spec.md Phase BR, slice BR-1). Each adds a
  // dedicated corevideo-browser-host.exe subprocess (CEF on Windows, WKWebView on Mac) whose frames ride the
  // capture ingest seam keyed "capture:browser:<n>". Returns the browserSources state
  // (with per-source health) on success; a Json string error message on rejection.
  [[nodiscard]] rpc::Json addBrowserSource(const rpc::Json& payload, std::string& error);
  [[nodiscard]] rpc::Json removeBrowserSource(const std::string& browserId, std::string& error);
  [[nodiscard]] rpc::Json reloadBrowserSource(const std::string& browserId, std::string& error);
  [[nodiscard]] rpc::Json browserSourcesState() const;
  // OGraf lane 2 Task 7: the ograf-* requests (ograf-source-add/remove, ograf-load,
  // ograf-play/stop/update/custom, ograf-dispose/clear). Each replies at once with
  // {ok, statusCode, statusMessage, instanceId?, pairedInstanceId?, actionSeq?};
  // the graphic's outcome follows as an ograf-action-result event and in the
  // snapshot's ograf node (recentActions).
  [[nodiscard]] rpc::Json ografCommand(const std::string& type, const rpc::Json& payload);
  [[nodiscard]] rpc::Json ografState() const;
  // ograf-action-result events (own lock, never coreMutex): JsonRpcServer's resource pump.
  [[nodiscard]] std::vector<rpc::Json> drainOgrafEvents();
  [[nodiscard]] ograf::OgrafController* ografForTest() { return ograf_.get(); }
  [[nodiscard]] rpc::Json joinZoom(const rpc::Json& payload, const std::function<bool()>& cancelled = {});
  // True when a real Zoom engine subprocess is configured. Lock-free (the
  // runtime pointer and its executable path are fixed at construction). The
  // RPC server uses this to route zoom-join AROUND coreMutex: in this mode
  // joinZoom is a pure runtime passthrough that blocks for seconds (process
  // spawn + SDK auth + join handshake) and must not freeze the render thread.
  [[nodiscard]] bool zoomEngineConfigured() const;
  // True when zoom-join must be refused: this module set does not permit the stub
  // meeting and no engine is configured (#741).
  [[nodiscard]] bool zoomJoinRequiresMissingEngine() const;
  // Non-empty when this core cannot record for real: the encoder adapter was built
  // but did not construct, so only the counting stub is present (#762).
  [[nodiscard]] std::string recordingEncoderUnavailableReason() const;
  [[nodiscard]] rpc::Json leaveZoom();
  // Capture-off (rpc "zoom-stop-capture"): stops Zoom raw media in the engine
  // (StopRawRecording clears the participant-facing recording indicator +
  // unsubscribe_all stops frames) while STAYING in the meeting. Non-blocking:
  // the engine command rides ZoomEngineRuntime's sender thread.
  [[nodiscard]] rpc::Json stopZoomCapture();
  [[nodiscard]] rpc::Json zoomSnapshot() const;
  // #478 R2/N2, #1387: who a follow-speaker (`active-speaker`) route shows this
  // tick — frame-validated, "" for nobody. `boxedGuests`: participant ids that
  // already have their own box in this scene (one person per plan), never shown
  // twice. See the .cpp and core/FollowSpeakerHold.h.
  [[nodiscard]] std::string followSpeakerForRoutes(const std::vector<modules::VideoFrame>& videoFrames,
      const std::unordered_set<std::string>& boxedGuests = {}) const;
  [[nodiscard]] rpc::Json syncZoomMediaSpine(const rpc::Json& payload, double elapsedMs);
  // #1048 C1: the two halves of syncZoomMediaSpine, for the live command lane.
  // The core half (multiview layout + preview scene) runs under coreMutex; the
  // engine half (ZoomEngineRuntime::syncSpine: subscription diff + spine
  // snapshot JSON, all under the engine mutex) runs after coreMutex is
  // released. syncZoomMediaSpine() still runs both inline for direct callers.
  void applyZoomSpineCoreState(const rpc::Json& payload);
  // Engine half. Touches only zoomEngineRuntime_ (created once, never reset),
  // so it is safe without coreMutex. nullopt when no engine is configured
  // (the stub spine needs coreMutex: use syncZoomMediaSpine).
  [[nodiscard]] std::optional<rpc::Json> syncZoomEngineSpineUnlocked(const rpc::Json& payload, double elapsedMs);
  // #1048 C2: zoom-snapshot's answer when an engine is configured, a pure
  // engine read made without coreMutex. nullopt = no engine (stub snapshot
  // reads coreMutex state: use zoomSnapshot()).
  [[nodiscard]] std::optional<rpc::Json> zoomEngineSnapshotUnlocked() const;
  // Comms (Zoom talkback): one comms-* request, answered without coreMutex
  // (the engine runtime takes only its own mutex). {"ok":bool,"error"?}.
  [[nodiscard]] rpc::Json zoomCommsCommandUnlocked(const std::string& type, const rpc::Json& payload);
  // The Zoom feed (#1538 phase 2, docs/reference/zoom-feed.md): zoom-feed-join /
  // zoom-feed-leave, answered without coreMutex (the controller has its own
  // mutex and worker). {"ok":bool,"error"?,"zoomFeed":{...}}.
  [[nodiscard]] rpc::Json zoomFeedCommandUnlocked(const std::string& type, const rpc::Json& payload);
  // The published `zoomFeed` state node (the controller's own small mutex;
  // safe under coreMutex, never touches the feed engine).
  [[nodiscard]] rpc::Json zoomFeedState() const;
  [[nodiscard]] modules::ZoomFeedController* zoomFeedForTest() { return zoomFeed_.get(); }
  [[nodiscard]] modules::BrowserSourceHostAdapter* browserSourcesForTest() { return browserSources_.get(); }
  // The stub (no engine) spine half; coreMutex state.
  [[nodiscard]] rpc::Json syncStubZoomSpine(const rpc::Json& payload, double elapsedMs);
  // Also carries the pending program-tally-fact (#1426): the Zoom-frame stdout
  // lane drains without coreMutex, and so does the tally fact.
  [[nodiscard]] std::vector<rpc::Json> drainZoomVideoFrameEvents();
  [[nodiscard]] std::vector<rpc::Json> drainProgramFramePreviewEvents();
  [[nodiscard]] std::unique_ptr<modules::ProgramFrame> drainProgramPreviewJob();
  // Set before starting, and after joining, the live server's preview pump.
  void setProgramPreviewPumpActive(bool active) { programPreviewPumpActive_ = active; }
  // Encoder pump calls outside coreMutex; retains only the encoded thumbnail.
  void publishEncodedProgramPreview(rpc::Json preview);
  [[nodiscard]] std::vector<rpc::Json> drainProgramSharedTextureEvents();
  [[nodiscard]] std::vector<rpc::Json> drainParticipantSharedTextureEvents();
  [[nodiscard]] SourceGradeState::EventBatch captureGradePreviewEvents() { return sourceGrades_.captureAnnotations(gradePreviews_.drain()); }
  [[nodiscard]] std::vector<rpc::Json> drainGradePreviewEvents() { return captureGradePreviewEvents().assemble(); }
  [[nodiscard]] std::vector<rpc::Json> drainResourceEvents() { return pendingResourceEvents_.drain(); }
  [[nodiscard]] rpc::Json applySourceGrade(const rpc::Json& command);
  // G0: {present, sourceEpoch, revision} from the last render tick (SourceGradeState::query).
  [[nodiscard]] rpc::Json querySourceGrade(const std::string& sourceId) const;
  bool configureSourcePreviewDemand(const rpc::Json& command);
  // set-multiview-output {enabled, url, bitrateKbps, fps} (remote multiview
  // spike, docs/reference/remote-multiview-spike.md). Never takes coreMutex
  // and never waits for the encoder or FFmpeg: the output's own worker applies
  // it. Returns {accepted, reason?, message?, multiviewOutput}.
  [[nodiscard]] rpc::Json configureMultiviewOutput(const rpc::Json& request);
  // The snapshot node (compositor.multiviewOutput). Leaf mutex only.
  [[nodiscard]] rpc::Json multiviewOutputState() const;
  // Dev/spike only: COREVIDEO_MULTIVIEW_OUTPUT_URL (plus optional
  // COREVIDEO_MULTIVIEW_OUTPUT_KBPS / _FPS) enables the output at startup, so a
  // full app run can be measured without any shell control.
  void startMultiviewOutputFromEnvironment();
  // set-remote-video-output {enabled, whipUrl, bearerToken?, fps, videoKbps,
  // tracks} (CVP Remote video, docs/reference/remote-video-whip.md). Same
  // contract as set-multiview-output: never takes coreMutex, never waits for
  // the network, shares the ONE multiview encode with the SRT output.
  // Returns {accepted, reason?, message?, remoteVideoOutput}.
  [[nodiscard]] rpc::Json configureRemoteVideoOutput(const rpc::Json& request);
  // The snapshot node (compositor.remoteVideoOutput). Leaf mutex only.
  [[nodiscard]] rpc::Json remoteVideoOutputState() const;
  // Studio key preview lease (set-graphics-key-preview-demand {leaseMs}).
  // False for a missing, non-numeric, negative or non-finite leaseMs;
  // otherwise renews (capped at 3000 ms) or, for 0, releases at once and
  // reports the lease actually granted in `grantedMs`.
  bool configureGraphicsKeyPreviewDemand(const rpc::Json& command, int64_t* grantedMs = nullptr);
  // "off" | "starting" | "live" | "unsupported" (snapshot graphicsKeyPreview.state).
  [[nodiscard]] const char* graphicsKeyPreviewStateName() const;
  bool configureGradePreview(const rpc::Json& command, bool* overloaded = nullptr);
  // Publishes an in-flight Designer revision that settled on the worker
  // (GradePreviewController::observe), then admits the waiting draft
  // (promote). Called under coreMutex off the render thread by the RPC
  // resource pump; returns how many drafts were admitted.
  size_t promoteGradePreviews();
  [[nodiscard]] std::vector<rpc::Json> drainMultiviewSharedTextureEvents();
  [[nodiscard]] std::vector<rpc::Json> drainPreviewSharedTextureEvents();
  [[nodiscard]] rpc::Json applyCommand(const rpc::Json& command);
  [[nodiscard]] rpc::Json applyCommands(const rpc::Json::Array& commands, double elapsedMs = 0.0);

  // Light, video-only render tick for the operator program display. Renders the
  // GPU compositor and emits the shared-texture handle, but skips the audio mix,
  // monitor/output senders, encoder submit and base64 preview readback — i.e. no
  // blocking I/O — driven at ~60fps by the dedicated display worker under
  // coreMutex. Live command batches apply state without rendering; the next
  // display tick publishes the corresponding frame. Audio/output has its own worker.
  // TESTS / DIRECT CALLERS ONLY: prepares the engine inputs inline (so under
  // whatever lock the caller holds), then forwards to the 3-argument overload.
  // The production render loop (JsonRpcServer) must call the 3-argument form
  // with inputs prepared BEFORE it takes coreMutex (#1037).
  void renderDisplayTick(int64_t productionSlot = -1, int64_t productionAnchorNs = 0);

  // #1037: everything the render tick needs from the Zoom engine roster,
  // read BEFORE coreMutex (prepareRenderEngineInputsUnlocked).
  struct RenderEngineInputs {
    bool engineConfigured = false;
    bool valid = false;                      // a pre-read happened (false = never read)
    std::uint64_t speakerEpoch = 0;          // read BEFORE the view (L3 order)
    std::uint64_t rosterSpeakerEpoch = 0;    // speakerEpoch if unchanged across the view, else 0
    std::vector<modules::ZoomEngineParticipant> floorRoster;
    std::string directedSpeakerId;
    // #1048 D17: steady-clock ns taken just BEFORE the roster view was read.
    // Guest A/V trims applied at or after it are never pruned against it.
    std::int64_t rosterReadStartedNs = 0;
    // #1049 fetch-before-lock: the frame group (R1 pollCompositorVideoFrames,
    // R2 latestDecodedVideoFrames, R5 appendCpuVideoFrames) read here, with
    // coreMutex free, instead of inside the tick. Valid for the tick only if
    // the engine's session epoch is still `framesSpeakerEpoch` (a leave, Engine
    // off or new engine process moves it; such frames are dropped).
    bool framesPrefetched = false;
    std::uint64_t framesSpeakerEpoch = 0;
    std::vector<modules::VideoFrame> compositorFrames;  // R1
    std::vector<modules::VideoFrame> decodedFrames;     // R2
    std::vector<modules::VideoFrame> cpuArrivalFrames;  // R5
  };
  // #1037: read BEFORE coreMutex, for the same reason as pollZoomAudioUnlocked
  // (ZoomEngineRuntime::mutex_ is held across roster events and the ingest
  // poll). Touches only zoomEngineRuntime_ (created once, never reset).
  [[nodiscard]] RenderEngineInputs prepareRenderEngineInputsUnlocked();
  // The production render tick. Opens ForbidEngineMutexScope("render.display-tick").
  void renderDisplayTick(int64_t productionSlot, int64_t productionAnchorNs, RenderEngineInputs inputs);
  // #1049: where the render tick fetches Zoom frames. true (default) = in the
  // pre-read (before coreMutex; the frame group leaves the hold), false =
  // inside the tick under coreMutex (the #1037 order, kept as a rollback).
  // COREVIDEO_RENDER_FRAME_FETCH=before-lock|under-lock overrides it at
  // construction.
  [[nodiscard]] bool renderFrameFetchBeforeLock() const {
    return renderFrameFetchBeforeLock_.load(std::memory_order_relaxed);
  }
  // QA harness / tests: switch the order between ticks (render thread idle).
  void setRenderFrameFetchBeforeLockForTest(bool beforeLock) {
    renderFrameFetchBeforeLock_.store(beforeLock, std::memory_order_relaxed);
  }
  // #1049: Zoom frame age at the moment the render tick consumes a NEW frame
  // under coreMutex (consume time - ingest observedAt, ns), the same point in
  // both fetch orders. Sampled once per frame per participant; bounded.
  // OFF by default: the production tick pays one relaxed atomic load and one
  // acquire load (verbose flag) and returns, with no clock read and no
  // allocation. Verbose diagnostics or this QA/test switch turn it on.
  void setZoomFrameAgeSamplingForTest(bool enabled) {
    zoomFrameAgeSampling_.store(enabled, std::memory_order_relaxed);
  }
  [[nodiscard]] std::vector<std::int64_t> takeZoomFrameAgeSamplesNsForTest();
  [[nodiscard]] std::size_t zoomFrameAgeTrackedParticipantsForTest() const {
    return zoomFrameAgeLastFrameId_.size();
  }
  void observeZoomFrameAgeAtConsume(const std::vector<modules::VideoFrame>& frames);

  // Phase 2 audio/output decouple. The audio mix, routed-bus matrix, monitor
  // device render, BS.1770 loudness, encoder submit, output-sender network sync
  // and recording mux are heavy / blocking and previously ran on the command
  // thread inside the full renderSyntheticTick(videoOnly=false). renderAudioOutputTick
  // runs that work on a dedicated worker thread instead, using a gather→work→publish
  // handoff so the render thread (which holds only `coreMutex`) is never blocked by
  // it: the worker takes `coreMutex` only briefly to gather inputs / publish results,
  // and `audioOutputMutex_` (NEVER both at once) for the long DSP/IO span. The passed
  // `coreMutex` is the JsonRpcServer's single big lock; lock order is
  // coreMutex(outer) → audioOutputMutex_(inner). Call WITHOUT either lock held.
  void renderAudioOutputTick(std::mutex& coreMutex);
  // Program VIDEO out on the video cadence (60Hz), so recordings/senders are not
  // sampled through the audio worker's 20ms grid. Call setVideoOutputTickRunning
  // before driving it, or the audio worker will submit video too.
  void renderVideoOutputTick(std::mutex& coreMutex);
  // #597 Lever A. Take the MAX input divisor across the active GPU-direct
  // senders and drive the compositor with it when - and only when - it changes.
  //
  // MAX, and per ENCODER rather than per destination: ONE encoder shared
  // texture feeds every GPU-direct destination, so the spec's "one struggling
  // destination must not throttle a healthy sibling" cannot hold for this
  // lever while a single encoder serves them all. A healthy sibling IS
  // throttled by a struggling one. That is a real limitation of this slice,
  // named rather than hidden; Lever B (the GOP-tail queue discard) stays
  // genuinely per destination, and that is where the constraint still binds.
  // Wake the video-out tick after a render. MUST be called with coreMutex
  // RELEASED — notifying under it wakes a thread that instantly blocks on it.
  void notifyProgramFramePublished() { videoOutCv_.notify_one(); }
  // ISO VIDEO out, SIGNALLED BY ISO FRAME ARRIVAL — never by Program cadence.
  //
  // ISO used to be submitted inside renderVideoOutputTick, gated on
  // `programSubmitted`. That made a Program-paced 60Hz sampler read an
  // independently-published 60Hz producer: the same frame-pairing bug the
  // Program video tick was rewritten to avoid (see the comment above the CV
  // wait in renderVideoOutputTick — a 60Hz sampler on a 60Hz producer muxed
  // 51.7fps). Measured on ISO before this change: 29.0fps ISO at a ~30fps
  // source but only 50.1-52.9 at ~60 and 45.2 at ~240 — NON-MONOTONIC, a
  // faster source produced FEWER stem frames, with 15-22% of submissions
  // rejected as duplicate (sourceId, frameId) by the sink.
  //
  // The fix is the same one Program got: stop sampling, start draining. The
  // render gather APPENDS each newly-seen (sourceId, frameId) to an
  // accumulating queue and bumps a sequence; this worker waits on that
  // sequence and drains EVERYTHING pending. A drain that runs late costs
  // latency, never frames.
  //
  // Runs on its OWN thread so ISO can never delay Program production, Program
  // audio or Program playout (rule 6). It takes only IsoVideoIngress's leaf
  // mutex (nothing under it takes coreMutex or audioOutputMutex_) and then the
  // async encoder sink's own queue mutex, whose writer already gives Program
  // weighted priority over ISO. Call WITHOUT coreMutex held.
  void renderIsoVideoTick();
  // Wake the ISO video tick after a render published ISO frames. MUST be
  // called with coreMutex RELEASED, for the same reason as the Program notify.
  void notifyIsoVideoPublished() { isoVideoIngress_.notify(); }
  // Render pacer telemetry arrives from JsonRpcServer's render thread outside
  // coreMutex. Keep a monotonic atomic total so UI/support evidence cannot lose
  // the 120-frame summaries that are printed and then reset in the log loop.
  void reportRenderDeadlineMisses(int64_t count) {
    if (count > 0) {
      renderDeadlineMisses_.fetch_add(count, std::memory_order_relaxed);
    }
  }
  // Always-on, allocation-free worker evidence. These observations are updated
  // after a worker completes an iteration, so a blocking GPU/DSP/output call
  // leaves an increasing progress age instead of a stale "live" boolean.
  void reportRenderWorkerStarted();
  // Render thread, ONCE, before its clock starts and WITHOUT coreMutex: builds
  // the compositor's GPU pipeline (ICompositor::warmUp) so its cold-start shader
  // compile is never a coreMutex hold. Touches only the compositor, whose
  // pipeline build is internally synchronized, and nothing else in MediaCore.
  void warmUpRenderUnlocked();
  void reportRenderWorkerProgress(int64_t completedSlots, int64_t skippedSlots,
                                  int64_t deadlineMisses, int64_t maximumLatenessNs,
                                  int64_t lockWaitNs, int64_t workNs, int64_t drainNs);
  // The Studio footer's RENDER cell (core/RenderTimingWindow.h): one display tick's time from its start to the end of
  // renderDisplayTick, and the deadline misses that tick caused. Render worker only, with coreMutex released.
  void reportRenderTickTiming(int64_t tickNs, int64_t deadlineMisses);
  void reportAudioWorkerStarted();
  void reportAudioWorkerProgress(int64_t workNs);
  void reportAudioWorkerReanchor(int64_t discardedTimelineNs);
  // The audio worker's SCHEDULED start of the tick about to run (its absolute
  // 20 ms deadline grid, steady_clock in 100 ns). Unlike now() at gather, it
  // carries no scheduling lateness, so the stream clock anchors on it (#538 S8).
  void setAudioTickScheduled100ns(int64_t scheduled100ns) {
    audioTickScheduled100ns_.store(scheduled100ns, std::memory_order_relaxed);
  }
  void stopProgramDelivery() {
    if (modules_.compositor) modules_.compositor->stopProgramDelivery();
  }
  void reportVideoOutputWorkerStarted();
  void reportVideoOutputWorkerProgress(int64_t workNs);
  void setVideoOutputTickRunning(bool running) {
    videoOutputTickRunning_.store(running, std::memory_order_release);
  }
  // Enables live worker ownership: audio/output drives renderAudioOutputTick and
  // the display worker drives video rendering. Command batches and startup command
  // helpers stop rendering synthetic ticks, including nonempty batches and polls.
  // Direct/unit-test callers leave this false so applyCommands stays synchronous.
  void enableAudioOutputWorker();

  // Deterministic on-device AI director: derives the richer signal bundle from
  // the core's current state (participant feeds, audio metrics, screen share,
  // feed health) and returns a scene recommendation (ruleId, recommendedSceneId,
  // confidence, rationale). Pure read of state; mutates nothing.
  [[nodiscard]] DirectorSignals deriveDirectorSignals() const;
  [[nodiscard]] DirectorRecommendation recommendAutoProduction() const;

  // Real-time PCM taps produced by the routing-matrix bus mix each tick, for the
  // outputs to consume (program encode, ISO record). The program tap is the
  // stereo "master" bus; ISO taps are the "iso-*" buses. Interleaved stereo
  // float in [-1, 1]; empty until a synced routing matrix routes PCM-bearing
  // sources to a bus.
  [[nodiscard]] const std::vector<float>& programAudioTapPcm() const;
  [[nodiscard]] std::vector<std::string> routedAudioBusIds() const;
  [[nodiscard]] const std::vector<float>& audioBusTapPcm(const std::string& busId) const;

  // Fast meters channel (remote A1): the per-strip / per-bus meter frame the
  // audio worker accumulated since the previous take, or nullopt when it has
  // not ticked since. Thread-safe and lock-light: takes only the meter board's
  // own mutex (never coreMutex or audioOutputMutex_). See AudioMeterBoard.h.
  [[nodiscard]] std::optional<AudioMeterFrame> takeAudioMeterFrame();
  // Tests: full strip meters the audio worker had to allocate itself (0 when the
  // command thread reserved them), and how many exist.
  [[nodiscard]] size_t audioMeterWorkerAllocationsForTest() const;
  // Audio return device outputs (#1538): tests inject a fake endpoint; a real device is never opened by a test.
  void setAudioReturnEndpointFactoryForTest(modules::AudioRenderEndpointFactory factory) {
    audioReturnEndpointFactory_ = std::move(factory);
  }
  [[nodiscard]] size_t audioMeterOwnedStripMetersForTest() const;
  // Tests: the WHIP publisher's audio taps (program and the remote monitor bus rmon).
  [[nodiscard]] std::shared_ptr<modules::RemoteAudioTaps> remoteAudioTapsForTest() const { return remoteAudioTaps_; }

  // Test seam for the still-media decode path (WIC is Windows-only, so the
  // stub/cross-platform tests inject a fake decoder). Call before loading
  // scenes; recreates the cache with the given decoder + byte budget.
  void setStillImageDecoderForTest(std::unique_ptr<modules::IStillImageDecoder> decoder,
                                   size_t cacheBudgetBytes = modules::StillMediaFrameCache::kDefaultCacheBudgetBytes);
  [[nodiscard]] modules::StillMediaFrameCache* stillMediaCacheForTest() { return stillMediaCache_.get(); }
  // Test seam: replace the OS virtual-camera publisher (the Windows MF camera +
  // SHM slot, or the macOS CMIO sink) with a test double, so a unit test that
  // enables the camera never opens the real device a live CoreVideo serves.
  // Call before sync-virtual-camera. Same rules as setStillImageDecoderForTest:
  // no env var, command or wire field reaches it; only native/tests/ call it.
  void setVirtualCameraPublisherForTest(std::unique_ptr<modules::IVirtualCameraPublisher> publisher);
  [[nodiscard]] modules::ZoomEngineRuntime* zoomEngineRuntimeForTest() { return zoomEngineRuntime_.get(); }

  // Test seam (#535 slice 0): register an ISource with the core's SourceBus.
  // Nothing outside native/tests/ calls this — production has no registered
  // sources, so the bus stays empty and the ingest in renderSyntheticTick is a
  // guarded no-op.
  // Drops the default no-meeting slate and installs these sources instead.
  // An empty list leaves no Zoom slate. Test-only, same rules as addSourceForTest.
  void useZoomSourcesForTest(std::vector<std::shared_ptr<core::ISource>> sources);
  void addSourceForTest(std::shared_ptr<core::ISource> source);

  // Test seam (#535 slice 3b): the media transport owner, or nullptr when the
  // module set carries no decoder factory (the stub build). Same law as
  // setStillImageDecoderForTest — nothing outside native/tests/ calls it.
  [[nodiscard]] core::MediaTransports* mediaTransportsForTest() { return mediaTransports_.get(); }

  // Test seam: the last program frame this core rendered (whatever the stub
  // compositor filled `preview` with). Same law as setStillImageDecoderForTest
  // — nothing outside native/tests/ calls it.
  [[nodiscard]] const modules::ProgramFrame& lastProgramFrameForTest() const { return lastProgramFrame_; }

  // Test seam (lossless cold cut): the `[take-cold-hold] cap` lines the last
  // cold-cut hold logged when it reached its cap (empty when it released on
  // readiness). The same text goes to nativeLogf. Nothing outside native/tests/
  // calls it.
  [[nodiscard]] const std::vector<std::string>& coldHoldCapLinesForTest() const { return coldHoldCapLines_; }
  // Test seam (lossless cold cut, #1628): the steady clock (ns) the cold-media
  // hold measures its 750 ms cap on. The cap is a wall-clock rule in the
  // product; a test that judges release-on-readiness pins this clock so a slow
  // fixture on a loaded box cannot hit the cap, and a cap test advances it
  // instead of sleeping. An empty function restores the steady clock. Set it
  // before the Take it applies to. Nothing outside native/tests/ calls it.
  void setColdHoldClockForTest(std::function<int64_t()> clock) { coldHoldClockForTest_ = std::move(clock); }
  // Test seam (Smart move, #1421): the `[take-smart-move]` gate lines (clear
  // cap reached, watchdog released held entrances) since the core started.
  // The same text goes to nativeLogf. Nothing outside native/tests/ calls it.
  [[nodiscard]] const std::vector<std::string>& smartMoveGateLinesForTest() const { return smartMoveGateLines_; }
  // Test seam: raises the Smart move entrance gate with no Take, the one state
  // only a defect reaches (Settle always releases first), so the watchdog can
  // be proved. Nothing outside native/tests/ calls it.
  void holdGraphicsEntrancesForTest() {
    graphicsInstances_.holdEntrances();
    smartMoveGateHeldMs_ = 0.0;
  }
  // Test seams (lossless cold cut, Task 6): the multiview tiles (tally) as the
  // monitor pass builds them, and the speaker floor's people. Nothing outside
  // native/tests/ calls them.
  [[nodiscard]] std::vector<modules::MultiviewTileRect> multiviewTilesForTest() const {
    return buildMultiviewTiles({});
  }
  [[nodiscard]] std::vector<FloorPerson> speakerFloorForTest() const { return speakerFloor_.snapshot(0); }

  // Test seam (T1.6): the source ids that own persistent channel DSP state —
  // proves the "media" pre-sum runs ONE strip chain instead of one per clip.
  // Worker-domain map; only the single-threaded test path may call this.
  [[nodiscard]] std::vector<std::string> channelDspStateIdsForTest() const {
    std::vector<std::string> ids;
    for (const auto& [id, state] : channelDspStates_) {
      (void)state;
      ids.push_back(id);
    }
    return ids;
  }

  // T1: the PROGRAM-bus tiles wall parsed off the load-scene-graph command,
  // and the scene validation warnings a bad/unrecognised value gets recorded
  // into (loud, never silent — see parseTilesLayer in MediaCore.cpp).
  const TilesLayerState& tilesLayerForTest() const { return tilesLayer_; }
  // Task 4 review fix (C3): the PREVIEW bus's own wall (applyPreviewScene),
  // now a SEPARATE field from tilesLayer_ above — see previewTilesLayer_'s
  // declaration for why sharing one field was a live-show bug, not just a
  // test-seam gap.
  const TilesLayerState& previewTilesLayerForTest() const { return previewTilesLayer_; }
  // The take record's proof that a wall did not restart across a Take: read
  // via the const find() (never forWall(), which would insert a wall on a
  // mere read). An unknown wall reports generation 0 — true, not a guess.
  // Also the test seam: the headline #448 regression test reads this directly
  // to assert a mid-animation Take does not bump the wall's generation.
  [[nodiscard]] uint64_t tilesWallGeneration(const std::string& wallId) const;
  // Task 4: the SourceRegistry snapshot, for tests asserting the wall's own
  // Kind::Composed registration/release — the same snapshot() a real consumer
  // (a future ShowPlanGenerator) would read.
  [[nodiscard]] std::shared_ptr<const core::SourceRegistry::Snapshot> sourceRegistrySnapshotForTest() const {
    return sourceRegistry_.snapshot();
  }
  // Bars & tone (#1429): whether the built-in source is on the bus (routed on
  // Program, Preview, a held Take's outgoing scene or the Show Inputs wall),
  // whether its tone is live (on Program only), and the tone level.
  struct BarsToneStateForTest {
    bool onBus = false;
    bool toneLive = false;
    double levelDbfs = -20.0;
  };
  [[nodiscard]] BarsToneStateForTest barsToneStateForTest() const {
    return {barsToneOnBus_, barsTone_ && barsTone_->toneLive(), barsToneLevelDbfs_};
  }
  const std::vector<std::string>& sceneValidationWarningsForTest() const {
    return sceneValidationWarnings_;
  }
  // Task 4: injects the per-member frame-age snapshot the wall expansion
  // consults to decide who is drawn (compositor::admitTilesMembers). In
  // production this is populated from the live videoFrames gather each render
  // tick (see renderSyntheticTick); tests drive it directly since a unit test
  // has no real decoded frames to age.
  //
  // Also refreshes lastRenderPlanForTest()'s cached plan. A full render tick
  // (renderSyntheticTick) would immediately re-derive tilesMemberFrameAges_
  // from the live videoFrames gather and overwrite what this call just set
  // (empty in a bare test core, with no real source) before the plan is even
  // built -- so this calls buildCompositorRenderPlan directly, the same
  // production builder the tick uses, without going through that gather.
  // Tests call this AFTER loading the scene and expect lastRenderPlanForTest()
  // to reflect it immediately, with no further command in between.
  void setTilesMemberFrameAgesForTest(std::vector<compositor::TilesMemberFrameAge> ages) {
    tilesMemberFrameAges_ = std::move(ages);
    lastRenderPlan_ = buildCompositorRenderPlan({});
  }
  // buildRenderPlanForScene takes 10+ arguments (MediaCore.cpp) — do NOT try to
  // call it directly from a test. This exposes what the render tick actually
  // built (assigned at the buildCompositorRenderPlan call site), so the test
  // observes the production path's own output rather than a fabricated call.
  const modules::CompositorRenderPlan& lastRenderPlanForTest() const {
    return lastRenderPlan_;
  }

  // A2 (round-2 PR 2): param bridge + state persistence commands, called by
  // JsonRpcServer's dedicated routes (hence public). All control-plane — they
  // touch only leaf mutexes and the client's dedicated param/state events,
  // NEVER the realtime audio req/done exchange.
  void setVstInsertParam(const rpc::Json& command);
  // Pull command: fetches the plugin's CURRENT component state fresh from the
  // isolated host; returns {stateBase64,bytes} or {error} — loud, never a
  // silent default blob.
  [[nodiscard]] rpc::Json getVstInsertState(const rpc::Json& command);
  // Caches a saved state blob per selection query and injects it into every
  // host generation that has not received it yet — including after each
  // respawn (closes "respawn loses state"). Injection retries on scan
  // completion + host launch, so pushing states before the first scan
  // resolves is safe.
  void setVstInsertState(const rpc::Json& command);
  // Injection worker body (detached threads + the serve launch thread call
  // it; never the audio worker, never under coreMutex).
  void injectPendingVstStates();

 private:
  // Trial output watermark (P2). Under coreMutex. Decided = the launch window is
  // closed (first handshake, or a clear); engaged = the image was handed over
  // and not yet taken back.
  std::atomic<bool> outputWatermarkDecided_{false};
  bool outputWatermarkEngaged_ = false;
  // The image for the CPU fallback thumbnails (L2 landing C1): set at launch on
  // a trial, nullptr on clear. std::atomic_load/store only: the buffered video
  // output tick reads it without coreMutex. Licensed: always null.
  std::shared_ptr<const compositor::WatermarkImage> outputThumbnailWatermark_;
  // Trial: markOutputThumbnail(frame) with the image above. Licensed: one
  // atomic load of a null pointer, no copy.
  void markOutputThumbnailForTrial(modules::ProgramFrame& frame) const;
  // Batch commands apply in order, then capture one response. Building and
  // discarding a full session snapshot per command repeatedly takes module locks.
  void applyCommandMutation(const rpc::Json& command);
  void loadSceneGraph(const rpc::Json& command);
  // Scene ties (P3): reports the on-air Program scene to the graphics funnel.
  // During a cold-media hold the outgoing scene is still on air (unsettled).
  // Called at the end of loadSceneGraph and on the render tick after the
  // cold-media release, both under the core lock; a repeated id is a no-op.
  void syncGraphicsProgramScene();
  void setOverlayAsset(const rpc::Json& command);
  void setColorGrade(const rpc::Json& command);
  void setSourcePolicy(const rpc::Json& command);
  void setOutputProfile(const rpc::Json& command);
  void startProgramOutput(const rpc::Json& command);
  void prepareEncoderSession(const rpc::Json& command);
  void startEncoderSession(const rpc::Json& command);
  void stopEncoderSession(const rpc::Json& command);
  void failOutputSender(const rpc::Json& command);
  void recoverOutputSender(const rpc::Json& command);
  void setRecordingTargets(const rpc::Json& command);
  void startRecordingSession(const rpc::Json& command);
  void stopRecordingSession(const rpc::Json& command);
  void failRecordingSession(const rpc::Json& command);
  void recoverRecordingSession(const rpc::Json& command);
  void configureEncoderRecordingRequest();
  // #1521: a recording of width x height takes the Program buffer's sized NV12 when
  // the compositor supplies it and the size is not 1920x1080 (that size uses the 1080p
  // tap). #1612: ANY such size, not only the canvas - the tap is made at the
  // recording's size, scaled from whatever size Program renders, so the recording is
  // never the 320x180 preview and never skips frames when the canvas changes. Even
  // dimensions only (NV12).
  [[nodiscard]] bool programSizeNv12Recording(int width, int height) const {
    return modules_.compositor && modules_.compositor->suppliesProgramSizeNv12() &&
           !(width == 1920 && height == 1080) &&
           width > 0 && height > 0 && width % 2 == 0 && height % 2 == 0;
  }
  // Read the ISO source selection from a recording command: prefers
  // `isoSourceIds` (scheme-qualified `zoom:<pid>`/`capture:<id>`), falls back to
  // legacy `isoParticipantIds` (bare ids). Returns the RAW list as given.
  [[nodiscard]] std::vector<std::string> readIsoSourceIds(const rpc::Json& command) const;
  // Normalize a raw ISO id to its canonical form: a bare (scheme-less) id is a
  // Zoom participant, so `zoom:<id>`; anything already scheme-qualified is kept.
  [[nodiscard]] static std::string normalizeIsoSourceId(const std::string& rawId);
  // Resolve a canonical ISO source id to a human display name (Zoom userId →
  // roster displayName; `capture:<id>` → the capture device name, or a browser
  // source's URL host; ISO-3). Falls back to the bare id tail.
  [[nodiscard]] std::string resolveIsoDisplayName(
      const std::string& sourceId, const modules::ZoomParticipantDisplayNames* zoomNames) const;
  // #1073: the name a Tiles member's name line shows. The shell's
  // set-source-policy displayName first (the Sources name, the same text the
  // failed slate and the scene lower third carry), then the render tick's
  // pre-read roster for a zoom: member. Empty means "no name known" and the
  // tile stays unlabelled; nothing is invented. Render-path cheap: two map
  // lookups, no snapshot, no engine round-trip.
  [[nodiscard]] std::string tilesMemberDisplayName(const std::string& sourceId) const;
  // ISO-3 audio pairing: does this ISO source carry its own audio stem? A Zoom
  // participant always does; a `capture:<id>` source does ONLY when the operator
  // paired an audio input to that capture device (captureAudioSources_). A pure
  // camera → false → a VIDEO-ONLY ISO (no all-silence audio track).
  [[nodiscard]] bool isoSourceHasAudio(const std::string& sourceId) const;
  // The current ISO selection as canonical scheme-qualified ids (`zoom:<pid>` /
  // `capture:<id>`), for the snapshot `isoSourceIds` mirror.
  void syncParticipantAudioMix(const rpc::Json& command);
  void syncVirtualCamera(const rpc::Json& command);
  void installCompositorVcamSink();
  void syncAudioMonitor(const rpc::Json& command);
  void setAudioMonitorControl(const rpc::Json& command);
  // VST host P1 (docs/vst-host-spec.md): operator-initiated plugin discovery.
  // Runs `corevideo-plugin-host --scan` on a detached thread; results live
  // behind pluginHostMutex_ (a leaf lock — held briefly by the thread and by
  // snapshot export, never around any other lock).
  void startPluginHostScan();
  // P2b-2: idempotent async start of the resident serve host (worker-safe:
  // only flips an atomic + detaches a starter thread).
  void ensurePluginHostServeStarted();
  void openVstPluginEditor(const rpc::Json& command);
  // P2c: resolves a "vst:<name>" insert query against the scan results.
  // Worker-safe: takes only the leaf pluginHostMutex_, briefly. Failures are
  // recorded (snapshot serve.lastError) + logged rate-capped — loud, never fake.
  [[nodiscard]] VstInsertSelection resolveVstInsertForWorker(const std::string& query);
  [[nodiscard]] rpc::Json pluginHostState() const;
  void syncAudioRoutingMatrix(const rpc::Json& command);
  void setAudioRouteControl(const rpc::Json& command);
  void applyAudioRouteOverrides();
  void syncCaptureAudioSources(const rpc::Json& command);
  void pushCaptionCue(const rpc::Json& command);
  void setCaptionEnabled(const rpc::Json& command);
  void setBrandKit(const rpc::Json& command);
  void setMediaPlayback(const rpc::Json& command);
  // #535 slice 3b: the operator's one-shot pause/play on a Program clip.
  // Selection (set-media-playback) and transport are separate gestures now —
  // this one names the ASSET and is refused (loudly, state unchanged) when the
  // asset has no transport, is a loop, or is not on Program.
  void setMediaTransport(const rpc::Json& command);
  void setMultiviewLayout(const rpc::Json& command);
  // Handles the configure-multiviewer command: stores the user-selected layout
  // mode, tile count, and the label/tally/meters/clock toggles, which the next
  // multiview composite reads. Unknown fields are ignored gracefully.
  void configureMultiviewer(const rpc::Json& command);
  // Parses + applies a multiview layout node ({canvasWidth,canvasHeight,cols,rows,
  // sources:[...]}) shared by the standalone set-multiview-layout command AND the
  // frequent zoom-media-spine-sync `multiview` object. Cheap signature compare:
  // only rebuilds multiviewSources_/dims and resets the structural-emit flag when
  // the layout content actually changed. Returns true when it applied a change.
  bool applyMultiviewLayout(const rpc::Json& layout);
  // Applies a preview-scene node ({sceneId, routes:[...], background, colorGrade,
  // overlays:[...]}) carried by the set-preview-scene command AND the frequent
  // zoom-media-spine-sync `previewScene` object. Cheap signature compare (mirrors
  // applyMultiviewLayout): only rebuilds the preview scene state and forces the
  // next preview composite when the content actually changed. Returns true when it
  // applied a change.
  bool applyPreviewScene(const rpc::Json& previewScene);
  // Recomputes the union of still-image media routes across the PROGRAM and
  // PREVIEW scenes and hands it to the still-media cache (which decodes on its
  // own background thread — never under coreMutex). Called from both scene
  // parse sites; cheap (string scan + leaf-mutex publish, no file I/O).
  void syncStillMediaDesired();
  // #535 slice 3b. Recomputes the DESIRED SET of media transports (non-still
  // routes + scene backgrounds, Program and Preview) from the scene graphs and
  // hands it to mediaTransports_->apply(), which owns one decoder per source id
  // and returns the bus membership changes. COMMAND THREAD ONLY — called from
  // the same two scene parse sites as syncStillMediaDesired(), never from a
  // render or audio tick.
  void syncMediaTransportsDesired();
  void configureSrtIngestSources(const rpc::Json& command);
  void configureRtmpIngestSources(const rpc::Json& command);
  void simulateBreakoutRoomChange(const rpc::Json& command);
  void setZoomSourceRoster(const rpc::Json& command);
  void setActiveSpeaker(const rpc::Json& command);
  void setScreenShareSource(const rpc::Json& command);
  // `inputs` = the #1037 engine pre-read. nullopt (the command-lane / test
  // path, N10) prepares it inline; the production display tick passes it in.
  // `programSlot` = the Program content slot of a display tick (-1: command lane
  // / test). Browser hosts are clocked from it (nextBrowserProgramSlot).
  void renderSyntheticTick(bool videoOnly = false, int64_t mediaPresentationTime100ns = -1,
                           std::optional<RenderEngineInputs> inputs = std::nullopt, int64_t programSlot = -1);
  // The slot browser hosts render next (OGraf lane 1 Task 5): the Program slot
  // + 1 (the host ignores 0), strictly increasing across every tick even when
  // the cadence re-anchors or a direct caller passes none.
  uint64_t nextBrowserProgramSlot(int64_t programSlot) {
    const uint64_t candidate = programSlot >= 0 ? static_cast<uint64_t>(programSlot) + 1 : 0;
    browserProgramSlot_ = (std::max)(browserProgramSlot_ + 1, candidate);
    return browserProgramSlot_;
  }
  // #1037: the multiview/monitor tally speaker. Engine: the tick's pre-read
  // (never a full snapshot under coreMutex). Stub: unchanged.
  [[nodiscard]] std::string tallySpeakerId() const;
  // C03: any Program route with mode "screen-share" (ScreenShareHold rule 2).
  [[nodiscard]] bool programHasShareRoute() const;
  // C03: the scene a Take transition is still showing as OUTGOING (a fade, dip
  // or wipe in progress, or a cut waiting on cold media), "" when none.
  [[nodiscard]] std::string transitionOutgoingSceneId() const;
  void enqueueProgramFramePreviewEvent();
  void enqueueProgramSharedTextureEvent();
  void enqueueParticipantSharedTextureEvents();
  // Enqueues a multiview-shared-texture event, but only when the multiview
  // structure (handle/dimensions/tile identity+geometry) changes or on the
  // first emit (cold start) — never per-frame. The active-speaker border is
  // baked into the texture in-core, so a speaker change alone does not re-emit
  // (avoids the WinUI churn that the per-tile path crashed on).
  void enqueueMultiviewSharedTextureEvent();
  // Enqueues a preview-shared-texture event whenever a fresh preview handle is
  // present. The handle is tiny (like the program one) so it is emitted every
  // render to drive the preview GPU present at the full render rate.
  void enqueuePreviewSharedTextureEvent();
  void enqueueGraphicsKeyPreviewSharedTextureEvent();
  void updateProgramLoudnessMeter(const std::vector<float>& interleaved, int channels, int sampleRate);
  // monitorBusId / monitorPflSourceId / remoteMonitor* of sync-audio-routing-matrix.
  void applyMonitorSelections(const rpc::Json& command);
  // Parses the routing sync's `returns` (#1538) into audioReturns_; returns warnings.
  std::vector<std::string> applyAudioReturns(const rpc::Json& command);
  [[nodiscard]] rpc::Json captureDevicesState() const;
  [[nodiscard]] rpc::Json zoomReadinessState() const;
  [[nodiscard]] rpc::Json zoomEvidenceState() const;

  struct SceneRouteState {
    std::string routeId;
    std::string mode;
    std::string participantId;
    // Optional operator identity link for capture routes. Zoom routes always
    // derive person identity from their Zoom user id in SpeakerFloor.
    std::string personId;
    std::string captureDeviceId;
    std::string mediaAssetId;
    std::string mediaAssetName;
    std::string mediaAssetKind;
    std::string mediaAssetPath;
    // NO mediaPlaybackKey / mediaAssetPlaying (#535 slice 3b): play state is a
    // MediaTransports decision made at command time from bus membership, not
    // something a route asserts. Both are still SENT by older shells and are
    // read by nobody — silently ignored, never refused.
    bool mediaAssetLoop = false;
    bool workspaceAuthored = false;
    float rectX = 0.f;
    float rectY = 0.f;
    float rectWidth = 0.f;
    float rectHeight = 0.f;
    int zIndex = 0;
    bool hasRect = false;
    std::string fitMode = "fill";
    // "none" by default: borders are opt-in styling; PROGRAM (and the vcam/
    // recording/stream outputs downstream of it) must composite clean.
    std::string borderStyle = "none";
    std::string borderColor = "#44C1A1";
    float borderThickness = 2.f;
    // The route's framing as the scene graph states it (the glide's target).
    float sourceScale = 1.f;
    float sourceOffsetX = 0.f;
    float sourceOffsetY = 0.f;
    // CVP Remote eased framing (docs/reference/source-fit-modes.md "Framing glide"):
    // the running glide, if any. Inactive = the plan draws sourceScale/Offset
    // as-is. The wire's framingGlideMs is a per-load instruction, not stored.
    compositor::FramingGlide framingGlide;
    [[nodiscard]] compositor::RouteFraming framing() const {
      return compositor::RouteFraming{sourceScale, sourceOffsetX, sourceOffsetY};
    }
    // Per-layer opacity (scenes redesign S1): the compositor has always
    // supported CompositorRenderPlanLayer.opacity; this carries it through the
    // scene graph so the UI can finally reach it.
    float opacity = 1.f;
    bool hasColorGrade = false;
    modules::CompositorColorGrade colorGrade;
    bool hasChromaKey = false;
    modules::CompositorChromaKey chromaKey;
  };

  struct SceneBackgroundState {
    bool enabled = false;
    std::string mediaAssetId;
    std::string mediaAssetName;
    std::string mediaAssetKind;
    std::string mediaAssetPath;
    // NO `playing` (#535 slice 3b): a scene background always loops, so its
    // transport is live on either bus. The wire field is ignored.
  };

  [[nodiscard]] modules::CompositorRenderPlan buildCompositorRenderPlan(const std::vector<modules::VideoFrame>& videoFrames) const;
  // Sibling of buildCompositorRenderPlan that lays out the multiview grid: one
  // layer per layout entry placed in an aspect-aware grid cell, with an
  // active-speaker border on the layer whose participant matches the core's
  // current activeSpeakerId. Reuses the same source-id conventions as the
  // program plan so resolveLayers/frameForParticipant match the same frames.
  [[nodiscard]] modules::CompositorRenderPlan buildMultiviewRenderPlan(const std::vector<modules::VideoFrame>& videoFrames) const;
  // Sources Phase 2 (S6): the source sheet plan for this tick's frames (cell N = slot N+1),
  // annotated with bus health, dropout held (a monitoring surface), per-source grades on.
  [[nodiscard]] modules::CompositorRenderPlan buildSourceSheetPlan(const std::vector<modules::VideoFrame>& videoFrames) const;
  void submitIsolatedMonitorTick(const modules::CompositorRenderPlan& renderPlan,
      const std::vector<modules::VideoFrame>& videoFrames, int64_t sequence);
  // Builds the per-tile rect list (geometry + role + tally + label) for the
  // current multiview layout mode, matching the geometry buildMultiviewRenderPlan
  // places its layers into. Includes the PGM/PVW cells for the pgmPvw modes.
  [[nodiscard]] std::vector<modules::MultiviewTileRect> buildMultiviewTiles(const std::string& activeSpeakerId) const;
  // Advances the overlay animation clock and each overlay's keyPhase progress by
  // one render tick, retiring overlays whose building-out animation has settled.
  void advanceOverlayAnimation(double frameIntervalMs);

  modules::ModuleSet modules_;
  std::string sceneId_ = "unloaded";
  std::vector<std::string> commandProtocolFailures_;
  rpc::Json shellZoomRoster_;
  std::string shellActiveSpeakerId_;
  std::string shellScreenShareParticipantId_;
  std::vector<SceneRouteState> sceneRoutes_;
  SceneBackgroundState sceneBackground_;
  // T1: the parsed PROGRAM-bus tiles wall layer (present==false when the
  // current scene carries none — reset every load-scene-graph sync so a wall
  // from a PRIOR scene can never survive a sync that omits it).
  //
  // Task 4 review fix (C3): this used to be ALSO written by applyPreviewScene
  // — a single field shared by both buses, read unconditionally by
  // buildRenderPlanForScene. Since applyPreviewScene rides the frequent spine
  // sync (not just an operator action), the first preview sync carrying no
  // `tiles` silently wiped the live PROGRAM wall mid-show, and one carrying a
  // DIFFERENT wall put a preview-only wall on air. previewTilesLayer_ below is
  // now the preview bus's own copy; buildRenderPlanForScene takes the wall to
  // expand as an explicit parameter (mirroring sceneRoutes), so each bus can
  // only ever see its own.
  TilesLayerState tilesLayer_;
  // Task 4 review fix (C3): the PREVIEW bus's own tiles wall, parsed by
  // applyPreviewScene. See tilesLayer_ above for why this must be a SEPARATE
  // field rather than shared.
  TilesLayerState previewTilesLayer_;
  // One animation per WALL, not per bus (#448). See core/TilesWallSource.h for
  // why the per-bus pair and its hand-off were wrong.
  core::TilesWallSources tilesWallSources_;
  // Task 4: the wall is the first real consumer of SourceRegistry. Registered
  // as Kind::Composed the tick a wall becomes live, released the tick nothing
  // names it any longer - the SAME "referenced by a live scene" lifetime
  // tilesWallSources_ already implements (releaseAllExcept above), one level
  // up. registeredWallIds_ is the idempotence guard: add() answers Conflict on
  // a repeat, so without it every render tick for a live wall would take the
  // registry mutex and get refused - a per-tick cost for a value that only
  // actually changes on liveness transitions.
  //
  // kCoreProcessEpoch is a fixed label, not a fresh-per-instance token: a wall
  // has no provider process to fence (SourceRegistry::removeComposed erases it
  // outright instead of tombstoning by epoch), so nothing here ever calls
  // retireProcessEpoch against it, and a stable constant is honest - it names
  // "this core process," not an incarnation that could be replaced mid-run.
  static constexpr const char* kCoreProcessEpoch = "core-process";
  core::SourceRegistry sourceRegistry_{"core-registry"};
  std::unique_ptr<core::SourceBus> sourceBus_;
  // Bars & tone (#1429): created the first time something routes it, then kept
  // for the core's life so the picture is generated once per canvas size and
  // the tone phase never restarts. It sits on sourceBus_ only while something
  // routes it (syncBarsToneDesired), so an unused Bars & tone changes nothing on
  // Program, outputs or the snapshot, and costs no allocation.
  std::shared_ptr<core::BarsToneSource> barsTone_;
  bool barsToneOnBus_ = false;
  double barsToneLevelDbfs_ = -20.0;
  void syncBarsToneDesired();
  void setBarsTone(const rpc::Json& command);
  bool defaultZoomSlate_ = true;
  // DECLARED AFTER sourceBus_ ON PURPOSE, so it is DESTROYED FIRST. Every
  // kind-"media" bus source holds a shared_ptr to one of its entries, and the
  // transports' destructor joins the decoder workers — tearing the bus down
  // first would leave workers running against a half-destroyed owner.
  // Null when the module set carries no decoder factory (the stub build).
  std::unique_ptr<core::MediaTransports> mediaTransports_;
  std::unordered_set<std::string> registeredWallIds_;
  // Wall ids SourceRegistry refuses on their SPELLING (over kMaxIdBytes), which
  // no retry can ever change. Skipped outright: a failed add is deliberately not
  // remembered as registered, so without this a permanently-Invalid id would
  // take the registry mutex and log on EVERY render tick.
  std::unordered_set<std::string> unregisterableWallIds_;
  // Wall ids whose RETRYABLE registration failure has already been logged once.
  // The retry itself is kept (it is a liveness-transition cost); only the line
  // is bounded, because an unbounded render-tick line rolls the diagnosis out
  // of the bounded log it exists to land in. Both sets are pruned with
  // registeredWallIds_ when a wall stops being live.
  std::unordered_set<std::string> warnedWallRegistrationIds_;
  // Task 4: per-member frame-age snapshot for the wall expansion, refreshed
  // every render tick from the live videoFrames gather (renderSyntheticTick,
  // under coreMutex — geometry bookkeeping, not pixel work). Covers members of
  // EITHER bus's wall (sourceIds are globally unique, so sharing this list is
  // safe and avoids computing it twice).
  std::vector<compositor::TilesMemberFrameAge> tilesMemberFrameAges_;
  // Task 4 review fix (I4): per-sourceId "when did this member's frame last
  // ACTUALLY change" bookkeeping, keyed off frameId rather than a producer's
  // re-stamped timestampMs (every frame producer in this codebase re-stamps
  // `timestampMs` with the current tick's clock even when re-serving a held/
  // frozen frame — see ZoomEngineRuntime.cpp and the capture adapters — so
  // `frameTimestampMs - frame.timestampMs` is ~0 for ANY live-but-frozen
  // source and the staleness filter (Task 3) could never actually fire). A
  // frameId only advances on a genuinely new frame (the ISO dedup relies on
  // the same property), so this is the source of truth for "is this member's
  // picture actually moving." Erased when a member stops appearing in
  // videoFrames at all, so a later return starts fresh rather than replaying
  // stale history.
  struct TilesFrameFreshness {
    bool everSeen = false;
    int64_t lastFrameId = -1;
    int64_t lastChangedTickMs = 0;
    // #1074: per-episode `[tiles-hold]` log latch (compositor/TilesHoldEpisodeLog.h).
    compositor::TilesHoldEpisodeLog holdLog;
  };
  std::unordered_map<std::string, TilesFrameFreshness> tilesFrameFreshness_;
  // Task 4: the render plan the render tick actually built, cached for
  // lastRenderPlanForTest() and for the sessionState() `tiles` node — both
  // read the CORE's own produced layers rather than re-deriving with the
  // solver, so a test/consumer can never observe a plan the compositor did
  // not also receive.
  modules::CompositorRenderPlan lastRenderPlan_;
  int lastPreviewPlanLayerCount_ = 0;
  int routeCount_ = 0;
  int overlayCount_ = 0;
  std::unordered_set<std::string> overlayIds_;
  // Rich overlay-asset payloads captured from set-overlay-asset, carried into
  // the compositor render plan for real text/image/keyer rendering. Keyed by
  // overlayId; insertionOrder preserves a stable, deterministic z-order.
  struct OverlayAssetState {
    std::string overlayId;
    std::string text;
    std::string imageUri;
    std::string sourceId;
    std::string sourceName;
    std::string position = "lower-third";
    std::string title;
    std::string org;
    std::string keyPosition = "lower-left";
    std::string keyPhase = "on-air";
    std::string keyer = "downstream";
    int buildInMs = 420;
    int buildOutMs = 420;
    int insertionOrder = 0;
    // Animation clock: the keyPhase the layer is animating toward, and the
    // monotonically-advanced progress [0,1] within the current phase.
    float keyProgress = 0.f;
    // Generic overlays disabled directly by the native protocol retire when
    // their build-out completes. Shell-timed lower thirds remain as a fully
    // transparent, settled building-out layer until the shell sends its final
    // explicit hidden command. This prevents a late scene sync from recreating
    // the key for one frame at the transition boundary.
    bool retireAfterBuildOut = false;
  };

  // Smart move (#1421): the Clear phase cap (Slow 600 ms at 2x pack speed) and
  // the entrance gate watchdog's slack past Clear cap + T.
  static constexpr double kSmartMoveMaxClearMs = 1200.0;
  static constexpr double kSmartMoveGateWatchdogSlackMs = 250.0;
  struct TakeTransitionState {
    bool active = false;
    std::string operationId;
    int64_t revision = 0;
    std::string mode = "cut";
    std::string direction = "left-to-right";
    std::string dipColor = "#000000";
    double durationMs = 300.0;
    double elapsedMs = 0.0;
    std::string outgoingSceneId;
    std::vector<SceneRouteState> outgoingRoutes;
    SceneBackgroundState outgoingBackground;
    TilesLayerState outgoingTiles;
    modules::CompositorColorGrade outgoingColorGrade;
    std::map<std::string, OverlayAssetState> outgoingOverlays;
    bool outgoingCaptionEnabled = false;
    std::string outgoingCaptionText;
    std::string outgoingCaptionSpeaker;
    bool pendingSceneLoad = false;
    bool outgoingWasHeld = false;
    // An ordinary Take's cued graphics ride the cut that puts its scene on air
    // (Task 6). Set at the press, cleared by promoteTakeRidersIfDue: at the
    // scene load when nothing is cold, else at the hold's release. A second
    // Take during a hold keeps it set, so the riders promote once, at the
    // cut that actually happens.
    bool promoteRidersAtCut = false;
    // A cold clip is cued on its existing transport while the outgoing Program
    // scene stays on air. The cut is released when every cold clip has its first
    // decoded picture AND its first audio window (lossless cold cut, owner ruling
    // 2026-12-11), and every cold audio bed its first audio window; or at the cap.
    bool waitingForColdMedia = false;
    // #1416 Finding A: the hold's release takes TWO render ticks, like a warm
    // Take (Resume at the press, cut on the next tick). The tick that finds the
    // cold sources ready (or hits the cap) Resumes their transports and still
    // shows the outgoing shot; the next tick cuts. Frame 0 then goes on air when
    // the clip's clock is at it, not one tick early (it used to stay on air one
    // extra output frame). True only on that first tick.
    bool coldReleaseDue = false;
    int64_t coldMediaStartedNs = 0;
    std::vector<std::string> coldMediaSourceIds;      // picture + audio
    std::vector<std::string> coldAudioOnlySourceIds;  // audio beds: audio only
    // The cold sources NOT yet ready, published as takeTransition.coldSourceIds
    // (Task 7: the shell names exactly what the hold waits for). The whole cold
    // list at the Take command (nothing checked yet); each held render tick
    // narrows it to the sources still waiting; empty when nothing is held.
    std::vector<std::string> waitingSourceIds;
    // Smart move (#1421, mode "smart-move"). Clear: graphics leaving at the cut
    // play their exit while Program holds the outgoing look; the move's clock
    // (elapsedMs) runs only once clearRemainingMs reaches 0. smartMoveClearMs is
    // the Clear time actually spent (the snapshot's and log line's clearMs).
    double clearRemainingMs = 0;
    double smartMoveClearMs = 0;
    // The box Program last drew per rule identity, on a re-Take mid-move;
    // empty means "from the outgoing plan as drawn".
    std::map<std::string, modules::CompositorLayerRect> smartMoveFrom;
    // Matched once per Take on the render tick's first moving frame and reused
    // by every plan build (compose() re-validates it by identity, so a plan
    // that changed mid-move falls back to a fresh match).
    std::vector<compositor::smart_move::Match> smartMoveMatches;
    compositor::smart_move::Summary smartMoveSummary;
    bool smartMoveLogged = false;
  };
  // "clearing" / "moving" / "settled" for a Smart move Take; nullptr for any
  // other mode. Published as takeTransition.phase.
  [[nodiscard]] static const char* smartMovePhaseOf(const TakeTransitionState& state);
  [[nodiscard]] const char* smartMovePhase() const { return smartMovePhaseOf(takeTransition_); }
  // True while a Smart move Take owns Program (hold, Clear or move): the
  // program Tiles wall is not advanced and the outgoing wall is kept.
  [[nodiscard]] bool smartMoveComposing() const {
    return takeTransition_.active && takeTransition_.mode == "smart-move";
  }
  // The render tick's once-per-Take match on the first moving frame: caches
  // smartMoveMatches, records smartMoveSummary and logs [take-smart-move].
  void observeSmartMoveStart(const std::vector<modules::VideoFrame>& videoFrames);
  // Builds the outgoing side of a non-cut Take and readies both sides for
  // combining: Scene-pass graphics, (Smart move) the outgoing wall's latest
  // geometry read-only, grades baked, ids namespaced take-out:/take-in:.
  [[nodiscard]] modules::CompositorRenderPlan prepareTakeSides(
      modules::CompositorRenderPlan& incoming, const std::vector<modules::VideoFrame>& videoFrames) const;
  // Program's own scene plan before the Take transition (Scene-pass graphics
  // included), as buildCompositorRenderPlan starts it.
  [[nodiscard]] modules::CompositorRenderPlan buildProgramScenePlan(
      const std::vector<modules::VideoFrame>& videoFrames) const;
  // Lossless cold cut, Task 6: what Program actually shows. While a cold Take
  // holds (waitingForColdMedia) that is the outgoing scene, whose routes the
  // held frames render; otherwise the loaded scene. sceneId_/sceneRoutes_ keep
  // meaning the LOADED scene (the shell compares sceneId to what it sent).
  // Tally, the snapshot's onAirSceneId and the speaker floor read these.
  [[nodiscard]] const std::vector<SceneRouteState>& onAirRoutes() const {
    return takeTransition_.waitingForColdMedia ? takeTransition_.outgoingRoutes : sceneRoutes_;
  }

 public:
  // #1609: the browser sources Program shows, from the routes really on air (a
  // cold Take's held outgoing scene; otherwise the loaded scene), one per source.
  [[nodiscard]] static std::vector<modules::SourceVideoDemand> browserProgramDemands(
      const std::vector<SceneRouteState>& onAirRoutes);
  [[nodiscard]] std::vector<modules::SourceVideoDemand> browserProgramDemandsForTest() const {
    return browserProgramDemands(onAirRoutes());
  }

 private:
  [[nodiscard]] const std::string& onAirSceneId() const {
    return takeTransition_.waitingForColdMedia ? takeTransition_.outgoingSceneId : sceneId_;
  }
  // Promotes the Take's cued graphics (its riders) when a Take left them
  // pending and no cold hold is on: at the press for a warm Take, at the
  // release for a held one (Task 6). Call before syncGraphicsProgramScene so
  // the cut sees its riders.
  void promoteTakeRidersIfDue();

  struct GuardedLayoutTake {
    std::string operationId, coreEpoch, sceneId;
    uint64_t previewRevision = 0;
    bool keepProgramScene = false, playOutOthers = false;
    std::vector<graphics::GraphicsInstances::LayoutCue> cues;
    rpc::Json::Array commands;
    std::vector<std::string> coldSources;           // picture + audio
    std::vector<std::string> coldAudioOnlySources;  // audio beds: audio only
    // #1417: what the snapshot's takeTransition reports while this layout warms
    // (its own begin-take-transition, applied only at the commit): status
    // "warming" and the cold sources still waiting, like an ordinary cold Take.
    std::string mode;
    double durationMs = 0;
    int64_t revision = 0;
    std::vector<std::string> waitingSources;
    double warmupMs = 0;
    bool ready = false;
  };

  // Lossless cold cut: what `sourceId` still lacks before a cold cut may land —
  // "picture", "audio", "picture+audio", or empty when ready. A bed (`needsPicture`
  // false) waits for its audio only. Audio readiness is MediaTransports::firstAudioReady.
  std::string coldSourceWaiting(const std::string& sourceId, bool needsPicture,
                                const std::vector<modules::VideoFrame>& frames) const;
  bool coldSourcesReady(const std::vector<std::string>& clips, const std::vector<std::string>& beds,
                        const std::vector<modules::VideoFrame>& frames) const;
  // The render-tick release predicate for takeTransition_'s cold hold.
  bool coldMediaReady(const std::vector<modules::VideoFrame>& frames) const;
  // The cold hold's sources that still lack their picture and/or first audio,
  // clips first, then beds, in load order. Empty = the hold may release.
  std::vector<std::string> coldSourcesWaiting(const std::vector<modules::VideoFrame>& frames) const;
  bool handleGuardedLayoutBatch(const rpc::Json::Array& commands);
  void observeGuardedLayoutWarmup(const std::vector<modules::VideoFrame>& frames, double elapsedMs);
  std::string validateGuardedLayout(const GuardedLayoutTake& take) const;
  void commitGuardedLayout(GuardedLayoutTake take);
  void recordLayoutTake(const std::string& id, const std::string& disposition, const std::string& reason = {});
  std::optional<GuardedLayoutTake> pendingLayoutTake_;
  std::deque<rpc::Json> layoutTakeReceipts_;
  bool committingLayoutTake_ = false;
  uint64_t previewSceneRevision_ = 0;

  void beginTakeTransition(const rpc::Json& command);
  // Smart move (#1421): does this begin-take-transition hold the incoming
  // look's graphics entrances until Settle (mode smart-move with a running
  // clock)? Read by beginTakeTransition and by a guarded layout's commit.
  [[nodiscard]] static bool takeHoldsEntrances(const rpc::Json& command);
  // Smart move Clear, armed right after the cut (the scene load when nothing
  // is cold, else the cold release): Program holds the outgoing look while
  // the graphics leaving at the cut play their exit, capped at
  // kSmartMoveMaxClearMs. No-op for any other mode.
  void armSmartMoveClear();
  // Smart move re-Take (#1421, spec 5.5): the box Program last drew for each
  // rule identity (smart_move::drawnBoxes over lastRenderPlan_). Empty when
  // that plan is not this Take's (a stale cache, or no Program wall).
  [[nodiscard]] std::map<std::string, modules::CompositorLayerRect> smartMoveDrawnBoxes() const;
  void advanceTakeTransition(double frameIntervalMs);
  // One render-clock step of every on-air route's framing glide (no allocation).
  void advanceFramingGlides(double frameIntervalMs);
  // load-scene-graph, same-scene reload: each route's glide from its unique,
  // same-occupant predecessor (see the .cpp). glideMs / routeIdOnWire are this
  // load's per-route instructions, by route index.
  void carryFramingGlides(const std::vector<SceneRouteState>& previousRoutes,
                          const std::vector<double>& glideMs, const std::vector<bool>& routeIdOnWire);
  [[nodiscard]] modules::CompositorRenderPlan applyTakeTransition(
      modules::CompositorRenderPlan incoming,
      const std::vector<modules::VideoFrame>& videoFrames) const;
  std::map<std::string, OverlayAssetState> overlayAssets_;
  int overlayInsertionCounter_ = 0;
  // Shared render-plan builder parameterized on the scene state, so the PROGRAM
  // (active-scene members) and PREVIEW (preview-scene members) paths produce the
  // identical layer layout from their own state. Declared here (not with the other
  // build* methods) so OverlayAssetState/SceneRouteState are already in scope.
  // Brand-kit styling is global and still read from members inside.
  [[nodiscard]] modules::CompositorRenderPlan buildRenderPlanForScene(
      const std::string& sceneId,
      int routeCount,
      int overlayCount,
      const SceneBackgroundState& background,
      const std::vector<SceneRouteState>& routes,
      const modules::CompositorColorGrade& colorGrade,
      const std::map<std::string, OverlayAssetState>& overlays,
      bool captionEnabled,
      const std::string& captionText,
      const std::string& captionSpeaker,
      const std::vector<modules::VideoFrame>& videoFrames,
      // Task 4 review fix (C3): explicit per-bus wall, mirroring how `routes`
      // is already per-bus rather than a shared member. The PROGRAM caller
      // passes tilesLayer_, the PREVIEW caller passes previewTilesLayer_ —
      // never the same field for both.
      const TilesLayerState& wall) const;
  // Builds the render plan for the PREVIEW scene from the preview-scene members,
  // mirroring buildCompositorRenderPlan for the program scene.
  [[nodiscard]] modules::CompositorRenderPlan buildPreviewCompositorRenderPlan(const std::vector<modules::VideoFrame>& videoFrames,
      bool rehearsal = false) const;
  void tickGradeMonitors(const std::vector<modules::VideoFrame>& frames);
  // True when a preview scene with at least one route/overlay/background is set, so
  // the render tick knows to run the (opt-in) third preview composite.
  [[nodiscard]] bool hasPreviewScene() const;
  // Monotonic compositor animation clock (ms), advanced each render tick, that
  // drives overlay keyPhase progress deterministically.
  graphics::GraphicsInstances graphicsInstances_;
  // #1705: Program frames the output worker took from the Program buffer, with the
  // steady ms it took them (it runs without coreMutex); the render tick hands them to
  // graphicsInstances_.noteDelivered under coreMutex.
  // Output worker: each Program frame it took from the buffer, in a fixed ring indexed by
  // frame number (seqlock-published: no lock, no allocation on the output path). The
  // render tick reads the slot of each exit's start frame under coreMutex.
  struct StampSlot {
    std::atomic<int64_t> frame{0};
    std::atomic<uint64_t> sequence{0};
    std::atomic<double> atMs{0};
  };
  std::array<StampSlot, 256> deliveredRing_{};
  std::array<StampSlot, 256> writtenRing_{};  // by response sequence
  static bool readStamp(const StampSlot& slot, int64_t frame, uint64_t sequence, double& atMs) noexcept {
    const auto key = [&] { return frame != 0 ? slot.frame.load(std::memory_order_acquire)
                                             : static_cast<int64_t>(slot.sequence.load(std::memory_order_acquire)); };
    const int64_t want = frame != 0 ? frame : static_cast<int64_t>(sequence);
    if (key() != want) return false;
    atMs = slot.atMs.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    return key() == want && atMs > 0;
  }
  std::mutex replyStampsMutex_;  // the response assembler's replies (not the output path)
  std::deque<std::pair<double, graphics::GraphicsInstances::ReplyStamp>> replyStamps_;
  double tickStartMs_ = 0, tickPlanBuiltMs_ = 0;  // #1705: this render tick
  double overlayAnimationClockMs_ = 0.0;
  TakeTransitionState takeTransition_;
  std::vector<std::string> coldHoldCapLines_;  // see coldHoldCapLinesForTest()
  std::function<int64_t()> coldHoldClockForTest_;  // see setColdHoldClockForTest(); empty in the product
  [[nodiscard]] int64_t coldHoldNowNs() const;
  // Smart move gate (#1421): Program time the entrance gate has been held
  // since the cut (cold-hold ticks are not counted); the watchdog releases at
  // kSmartMoveMaxClearMs + T + kSmartMoveGateWatchdogSlackMs.
  double smartMoveGateHeldMs_ = 0.0;
  std::vector<std::string> smartMoveGateLines_;  // see smartMoveGateLinesForTest()
  ProgramBlackout programBlackout_;
  std::string outputProfileId_ = "canvas-1080p60";
  std::string outputResolution_ = "1920x1080";
  // The Program canvas: set-output-profile only (#1612). The stream profile
  // never writes it: a stream render size is the stream's own and is scaled
  // from Program (streamOutputWidth_/Height_), so the canvas the operator chose
  // is the canvas that runs, with or without outputs.
  int outputWidth_ = 1920;
  int outputHeight_ = 1080;
  // The stream render size from start-program-output's streamOutputProfile,
  // given to the rtmp/srt/hls senders. 0 = encode at the Program size.
  int streamOutputWidth_ = 0;
  int streamOutputHeight_ = 0;
  int outputFps_ = 60;
  double outputTargetBitrateMbps_ = 8.2;
  std::string streamVideoCodec_ = "h264";
  int recordingOutputWidth_ = 1920;
  bool recordingProgramSizeNv12_ = false;  // #1521: the running recording muxes programSizeNv12
  int recordingProgramSizeNv12Width_ = 0;   // #1612: ... at this size
  int recordingProgramSizeNv12Height_ = 0;
  int recordingOutputHeight_ = 1080;
  int recordingOutputFps_ = 60;
  double recordingTargetBitrateMbps_ = 8.2;
  int recordingAudioBitrateKbps_ = 192;
  int recordingWriteQueueDepth_ = 10;
  std::string recordingQueueSettingWarning_;
  std::string recordingVideoCodec_ = "h264";
  std::vector<modules::OutputDestinationSettings> outputDestinationSettings_;
  modules::CompositorColorGrade colorGrade_;
  std::vector<std::string> sceneValidationWarnings_;
  // bus health on air (#535 slice 4a): per-source dropout policy + display
  // name, set via set-source-policy and echoed on sources[]. Keyed by the
  // SAME frame key annotateLayerSource looks up (a zoom: id has its "zoom:"
  // prefix stripped before it is stored, matching resolveRouteSource's
  // participantId convention).
  struct SourcePolicy {
    std::string dropoutPolicy = "hold";
    std::string displayName;
  };
  std::unordered_map<std::string, SourcePolicy> sourcePolicies_;
  // #1073: the last placed name line per Tiles member, so a steady wall does
  // not re-derive the band geometry and re-copy the appearance every tick on
  // every bus. Keyed by member id; hit only when tile rect, insets, name and
  // style are all unchanged. mutable: buildRenderPlanForScene is const, and
  // this is a pure memo of its own output. Pruned to the members of the walls
  // being built (bounded by 2 x 64 entries).
  struct TilesNameLineMemo {
    modules::CompositorLayerRect tileRect{};
    float insetX = 0.f, insetY = 0.f;
    std::string name;
    compositor::LowerThirdAppearance style;
    compositor::TilesNameLinePlacement placed;
  };
  mutable std::unordered_map<std::string, TilesNameLineMemo> tilesNameLineMemo_;
  // Resolves the layer's frame key (participantId, else sourceId, else
  // "media:" + mediaAssetId) and fills sourceHealth/dropoutPolicy/
  // sourceDisplayName from sourceBus_ / sourcePolicies_. Called once per
  // non-overlay, non-fill layer at plan build (see Global Constraints,
  // #535 slice 4a). videoFrames empty (a frameless plan build) leaves
  // sourceHealth "" when the key is not on the bus.
  void annotateLayerSource(modules::CompositorRenderPlanLayer& layer,
                            const std::vector<modules::VideoFrame>& videoFrames,
                            int64_t nowNs) const;
  // ---- PREVIEW scene (the preview composite bus) ----
  // Parallel to the active/program scene members above. Synced via set-preview-scene
  // (and the spine `previewScene` object), composited into previewSharedTexture on
  // the light render tick. previewSceneActive_ flips true once a scene is set;
  // previewSceneSignature_ dedups the sync (mirrors multiviewLayoutSignature_).
  bool previewSceneActive_ = false;
  std::string previewSceneId_ = "unloaded";
  std::vector<SceneRouteState> previewSceneRoutes_;
  SceneBackgroundState previewSceneBackground_;
  int previewRouteCount_ = 0;
  int previewOverlayCount_ = 0;
  modules::CompositorColorGrade previewColorGrade_;
  SourcePreviewDemand sourcePreviewDemand_;
  // Studio key preview (graphics 1.3.0): the shell's lease, the texture the
  // compositor last published for it, and the identity of the last fact sent.
  modules::GraphicsKeyPreviewLease graphicsKeyPreviewLease_;
  modules::ProgramFrameSharedTexture graphicsKeyPreviewTexture_;
  uint64_t graphicsKeyPreviewEpoch_ = 0;
  std::string graphicsKeyPreviewEmittedIdentity_;
  GradePreviewController gradePreviews_;
  SourceGradeState sourceGrades_;
  std::map<std::string, OverlayAssetState> previewOverlayAssets_;
  std::string previewSceneSignature_;
  // Structural signature (handle + dims) of the last emitted preview-shared-texture
  // event, so it is emitted only on structural change (and once at cold start) —
  // the live pixels flow through the stable keyed-mutex texture, presented
  // continuously by the host (mirrors the multiview event gating).
  uint32_t lastPreviewStructureSignature_ = 0;
  bool previewStructureEmitted_ = false;
  int64_t mixedAudioFrameCount_ = 0;
  std::map<std::string, std::vector<float>> routedBusPcm_;
  // Continuous K-weighting and bounded rolling energies for the master meter.
  modules::Bs1770IntegratedMeter programIntegratedMeter_{48000.0};
  double programLufsMomentary_ = -120.0;
  double programLufsShortTerm_ = -120.0;
  double programLufsIntegrated_ = -120.0;
  double programTruePeakDbfs_ = -120.0;
  // Streaming true-peak detector state (B2): sinc history persists across
  // 20ms chunks so inter-sample peaks straddling a block edge are measured
  // correctly (the finite-buffer meter misreads there). Worker-only, under
  // audioOutputMutex_ like the loudness members above.
  modules::StreamingTruePeakMeterState programTruePeakMeterL_;
  // The raw (unheld) true peak of the last program chunk, for the fast meters.
  double programTruePeakTickLinear_ = 0.0;
  // An all-muted routed console's program this tick: zeros the program meter
  // measures (worker domain; keeps its capacity).
  std::vector<float> programSilencePcm_;
  modules::StreamingTruePeakMeterState programTruePeakMeterR_;
  std::chrono::steady_clock::time_point lastLoudnessCompute_{};
  modules::ProgramFrame lastProgramFrame_;
  int64_t lastProducedFrameNumber_ = 0;
  // The compositor's own Program tick as of the last COMPOSITED Program frame (written on
  // every render(), buffered or not), published as `compositedProgramTick` when the
  // compositor declares it (ICompositor::providesProgramTick). Unlike lastProgramFrame_
  // (with the buffer on: the delivered frame, refreshed only when the buffer's peek
  // succeeds) it is an observation of Program compositing, so a QA judge can bound a
  // recording by it. Not a delivered-frame identity; distinct from deliverySequence.
  int64_t compositedProgramTick_ = 0;
  bool compositorProvidesProgramTick_ = false;
  std::string lastProgramTextureIdentity_;
  RenderedProgramSources renderedProgramSources_;
  // The same attribution for the Preview plan the core last BUILT for a render (Sources
  // Phase 2, Task 6): the shell's PVW tally reads it instead of its own Preview routes.
  RenderedProgramSources renderedPreviewSources_;
  // Where each video layer of those two plans was drawn (RenderedPlacement.h): the snapshot's
  // programPlacement / previewPlacement, read by CVP Remote framing.
  RenderedPlacement programPlacement_;
  RenderedPlacement previewPlacement_;
  // Panelist tally (#1426). The render tick compares the two revisions with the
  // last pair it staged; only when one moved does it build one
  // program-tally-fact (latest wins) under tallyFactMutex_, a leaf lock the
  // Zoom-frame pump takes to drain it. Never coreMutex on the drain side.
  void stageProgramTallyFactIfMoved();
  void armPendingTakeTally(const std::string& incomingSceneId);
  uint64_t tallyStagedProgramRevision_ = 0;
  uint64_t tallyStagedPreviewRevision_ = 0;
  // Fix round 1: the Take's incoming sources stay on the tally's Preview bus until the DELIVERED
  // Program shows them (PendingTakeTally.h). The fact's and the snapshot's preview bus is
  // tallyPreview_ (rendered Preview + pending), with its own revision. The previous rendered
  // Preview is kept so a Take armed after Preview already re-rendered still finds its scene.
  PendingTakeTally pendingTakeTally_;
  TallyPreviewBus tallyPreview_;
  bool tallyPendingArmed_ = false;
  std::string tallyPriorPreviewSceneId_, tallyCurrentPreviewSceneId_;
  std::vector<std::string> tallyPriorPreviewSources_, tallyCurrentPreviewSources_;
  std::mutex tallyFactMutex_;
  std::optional<rpc::Json> pendingTallyFact_;
  std::atomic<bool> tallyFactPending_{false};
  // Whether `programFrame.sceneId` is currently attributed to a delivery, and how
  // long it has been since one advanced. See RenderedSceneAttributionPolicy — the
  // buffered path used to keep asserting the last attribution forever.
  std::int64_t attributedDeliverySequence_ = -1;
  int renderedSceneAttributionTicks_ = 0;
  // Render thread: names a source Program keeps refusing (owner report 2026-12-24).
  ProgramSourceAdmissionLog programSourceAdmissionLog_;
  const char* renderedSceneAttributionState_ = "unknown";

  // ONE STRUCTURED RECORD PER TAKE (operator action, never per frame).
  //
  // Armed by loadSceneGraph when the scene id actually changes — that IS the
  // take on the wire, since Take is a client-side scene swap that sends one sync
  // — and completed on the first program render tick afterwards, which is the
  // only place the "after" half exists. Emitted to the bounded process log (so a
  // support bundle carries it) and kept as a short ring in the snapshot.
  struct TakeRecord {
    std::string fromSceneId, toSceneId;
    std::string fromRenderPlanId, toRenderPlanId;
    std::string operationId, mode;
    std::int64_t revision = 0;
    std::vector<std::string> fromLayerIds, toLayerIds;
    // FRAME source ids (layer.participantId, else sourceId — frameKeyForLayer) of the outgoing
    // Program plan UNION the outgoing Preview plan — a Take promotes Preview,
    // so that is where the operator last saw the incoming sources — and their
    // SourceContinuityLedger state at arm time.
    std::vector<std::string> fromSourceIds;
    std::map<std::string, SourceContinuity> continuityBefore;
    // renderTickCounter_ when armed: a source counts as RUNNING at arm time when
    // its ledger lastSeenTick is within absentTicksBeforeRestart of this.
    std::int64_t armedAtTick = 0;
    std::string fromWallKey, toWallKey;
    bool hadWallBefore = false;
    bool completed = false;
    TakeRecordPolicy::Observation observation;
    TakeRecordPolicy::Verdict verdict;
    std::uint64_t subscriptionChurnAtArm = 0;
    double armedAtMs = 0.0;
    std::int64_t armedAtFrame = 0;
  };
  static constexpr std::size_t kTakeRecordRing = 8;
  std::optional<TakeRecord> pendingTakeRecord_;
  std::deque<TakeRecord> takeRecords_;
  // Per-source restart evidence, fed from every render tick's final gather.
  SourceContinuityLedger sourceContinuity_;
  std::int64_t renderTickCounter_ = 0;
  void armTakeRecord(const std::string& toSceneId);
  // `frames` is THIS tick's final gather (media frames included): a source the
  // take brought on air with no frame in it counts as missing.
  void completeTakeRecord(const modules::CompositorRenderPlan& programPlan,
                          bool wallContinuous,
                          const std::vector<modules::VideoFrame>& frames);
  static std::vector<std::string> renderPlanSourceIds(const modules::CompositorRenderPlan& plan);
  // Lock-free mirror of lastProgramFrame_.frameNumber for the audio worker's
  // pre-lock engine poll (see pollZoomAudioUnlocked).
  std::atomic<std::int64_t> lastProgramFrameNumberAtomic_{0};
  std::string encoderLifecycleStatus_ = "idle";
  std::string encoderLastTransition_ = "Encoder session idle.";
  double encoderPreparedAtMs_ = 0;
  double encoderStartedAtMs_ = 0;
  double encoderStoppedAtMs_ = 0;
  std::string recordingSessionId_;
  int64_t recordingCaptureEpoch100ns_ = 0;
  std::string recordingStatus_ = "stopped";
  std::string recordingWriterStatus_ = "stopped";
  std::string recordingTargetFolder_ = "Recordings/CoreVideo Pro/native-core";
  std::string recordingFilenamePrefix_ = "program";
  std::string recordingFormat_ = "mp4";
  std::string recordingQuality_ = "high";
  // Raw ISO source-id selection from the command (accepts `isoSourceIds` with
  // `zoom:<pid>`/`capture:<id>`, back-compat `isoParticipantIds` bare ids). The
  // canonical id + roster display name are resolved at request-build time.
  std::vector<std::string> recordingIsoParticipantIds_;
  core::IsoDepartureTracker isoDepartureTracker_;
  double recordingStartedAtMs_ = 0;
  int recordingFailureCount_ = 0;
  int recordingRecoveryCount_ = 0;
  std::string recordingError_;
  std::string recordingWarning_;
  std::string recordingLastFailure_;
  std::string recordingLastRecovery_;
  std::unique_ptr<modules::ZoomEngineRuntime> zoomEngineRuntime_;
  // The Zoom feed's own engine slot (#1538 phase 2). A separate runtime and
  // process; nothing in it is shared with zoomEngineRuntime_.
  std::unique_ptr<modules::ZoomFeedController> zoomFeed_;
  // Owned directly (not inside ModuleSet) so the browser commands and snapshot
  // telemetry have typed access, and so the stub-module test path exercises the
  // same code. Frames merge into the capture-frame stream each render tick.
  std::unique_ptr<modules::BrowserSourceHostAdapter> browserSources_ =
      modules::createBrowserSourceHostAdapter();
  uint64_t browserProgramSlot_ = 0;  // render thread (under coreMutex)
  // OGraf lane 2 (Tasks 5-7): declared after browserSources_, so destroyed first.
  // The controller's lock order is coreMutex -> controller -> adapter; nothing
  // takes coreMutex while holding the controller's lock.
  void initOgraf();
  void ensureOgrafTicker();
  void appendOgrafLayers(modules::CompositorRenderPlan& plan, const std::vector<modules::VideoFrame>& videoFrames,
                         const char* kind) const;
  std::unique_ptr<ograf::OgrafMediaTranscode> ografTranscode_;  // before the catalog (it points here)
  std::shared_ptr<ograf::OgrafCatalog> ografCatalog_;
  std::unique_ptr<ograf::OgrafAdapterHost> ografHost_;
  std::unique_ptr<ograf::OgrafController> ograf_;
  std::thread ografTicker_;
  std::atomic<bool> ografStop_{false};
  std::mutex ografEventsMutex_;
  std::vector<rpc::Json> ografEvents_;
  // Persistent decoded still-image frames for media routes (logos/bugs), keyed
  // "media:<assetId>". Decode runs on the cache's own worker thread; the render
  // gather only does cheap shared_ptr copies (see StillMediaFrameCache.h).
  std::unique_ptr<modules::StillMediaFrameCache> stillMediaCache_ =
      std::make_unique<modules::StillMediaFrameCache>();
  std::unique_ptr<modules::IVirtualCameraPublisher> virtualCamera_ = modules::createVirtualCameraPublisher();
  // Remote multiview spike. The tap exists from construction (the compositor
  // holds it before the first render); the output and its worker thread only
  // once set-multiview-output is first sent. Declared after modules_, so the
  // encoder stops before the compositor and its export go away.
  std::shared_ptr<modules::MultiviewEncodeTap> multiviewEncodeTap_ = std::make_shared<modules::MultiviewEncodeTap>();
  // CVP Remote: the second encoder export lane, so an output with a different
  // profile gets its own encode session instead of degrading the first.
  std::shared_ptr<modules::MultiviewEncodeTap> multiviewEncodeTapLane2_ = std::make_shared<modules::MultiviewEncodeTap>();
  mutable std::mutex multiviewOutputMutex_;
  // CVP Remote video: ONE hardware encode of the multiview, shared by the SRT
  // output and the WHIP publisher (created on first use, under the mutex
  // above). Declared before both so they detach before it stops.
  std::shared_ptr<modules::MultiviewEncodeHub> multiviewEncodeHub_;
  std::unique_ptr<modules::MultiviewSrtOutput> multiviewOutput_;
  // Read-only Program and A1-monitor taps for the WHIP audio tracks. The audio
  // worker pushes (wait-free) only while a published track wants a bus.
  std::shared_ptr<modules::RemoteAudioTaps> remoteAudioTaps_ = std::make_shared<modules::RemoteAudioTaps>();
  std::unique_ptr<modules::WhipPublisher> remoteVideoOutput_;
  [[nodiscard]] std::shared_ptr<modules::MultiviewEncodeHub> multiviewEncodeHubLocked();
  bool virtualCameraEnabled_ = false;
  // The compositor pushes the tap at render cadence, so the output worker must
  // not publish it too (that would double every frame).
  bool compositorPublishesVcam_ = false;
  // Set while a 60Hz video tick is driving program video out; the audio worker
  // then submits audio only. Atomic: read by the audio worker, written by the
  // server thread that owns the tick's lifetime.
  std::atomic<bool> videoOutputTickRunning_{false};
  // True while the senders have destinations. Lets the video tick run one more
  // time after outputs clear, so the stop-carrying sync() is actually delivered.
  std::atomic<bool> senderSyncActive_{false};
  std::atomic<int64_t> renderDeadlineMisses_{0};
  std::atomic<int64_t> audioTickScheduled100ns_{0};
  std::atomic<int64_t> renderWorkerGeneration_{0};
  std::atomic<int64_t> renderWorkerCompletedSlots_{0};
  std::atomic<int64_t> renderWorkerSkippedSlots_{0};
  std::atomic<int64_t> renderWorkerDeadlineMisses_{0};
  std::atomic<int64_t> renderWorkerMaximumLatenessNs_{0};
  std::atomic<int64_t> renderWorkerLastProgressNs_{0};
  std::atomic<int64_t> renderWorkerLockWaitTotalNs_{0};
  std::atomic<int64_t> renderWorkerLockWaitMaximumNs_{0};
  std::atomic<int64_t> renderWorkerWorkTotalNs_{0};
  std::atomic<int64_t> renderWorkerWorkMaximumNs_{0};
  RenderWorkDistribution renderWorkDistribution_;
  RenderTimingWindow renderTimingWindow_;
  std::atomic<int64_t> renderWorkerDrainTotalNs_{0};
  std::atomic<int64_t> renderWorkerDrainMaximumNs_{0};
  std::atomic<int64_t> audioWorkerGeneration_{0};
  std::atomic<int64_t> audioWorkerCompletedTicks_{0};
  std::atomic<int64_t> audioWorkerLastProgressNs_{0};
  std::atomic<int64_t> audioWorkerWorkTotalNs_{0};
  std::atomic<int64_t> audioWorkerWorkMaximumNs_{0};
  std::atomic<int64_t> audioWorkerReanchors_{0};
  std::atomic<int64_t> audioWorkerDiscardedTimelineNs_{0};
  // Cumulative, monotonic count of interleaved PCM samples PERMANENTLY lost at
  // the per-source feed FIFO cap (AudioFeedState::shedSamples), summed over
  // every source for the life of the process. Never decreases and is never
  // reset: the qualification harness treats any reset as a failure, and a shed
  // is real audio no consumer will ever receive (rule 4 - no hidden repair).
  std::atomic<int64_t> audioWorkerLostSamples_{0};
  std::atomic<int64_t> videoOutputWorkerGeneration_{0};
  std::atomic<int64_t> videoOutputWorkerCompletedTicks_{0};
  std::atomic<int64_t> videoOutputWorkerLastProgressNs_{0};
  std::atomic<int64_t> videoOutputWorkerWorkTotalNs_{0};
  std::atomic<int64_t> videoOutputWorkerWorkMaximumNs_{0};
  // The newest program NV12 tap. Video owns output submission independently of
  // audio; this small mutex protects only the shared immutable tap reference and
  // dimensions, never DSP, encoder or sender work.
  mutable std::mutex programNv12Mutex_;
  // takeVcamNv12 hands out each generation once, so exactly one caller may take.
  // Edge-trigger state for the video tick (coreMutex-guarded): the last program
  // frame it published, so a tick with nothing new costs one comparison instead
  // of a ProgramFrame copy and a duplicate submit.
  int64_t lastVideoOutFrameNumber_ = -1;
  // Destinations the tick last synced. A change must reach the senders even on a
  // tick with no new frame — that is how they get STOPPED.
  std::vector<std::string> lastVideoOutDestinations_;
  struct ProgramOutputConfiguration {
    std::vector<std::string> destinations;
    std::vector<modules::OutputDestinationSettings> settings;
    bool expectsAudio = false;
  };
  // Commands atomically publish owning configuration. Delivery never waits for
  // a render-held coreMutex, including when propagating Stop.
  // Use the shared_ptr atomic free functions for libc++ versions that do not
  // implement the C++20 atomic<shared_ptr> specialization. Every concurrent
  // access to this pointer must use those functions.
  std::shared_ptr<const ProgramOutputConfiguration> programOutputConfiguration_;
  void publishProgramOutputConfiguration();
  // ISO-1 (cadence): the ACCUMULATING queue of ISO source frames awaiting
  // submission, appended by the render gather and drained whole by
  // renderIsoVideoTick. Deliberately a queue and not a latest-value slot: a
  // latest-value slot read on a second, independent 60Hz clock is exactly the
  // sampling bug this replaced (see renderIsoVideoTick).
  //
  core::IsoVideoIngress isoVideoIngress_;
  std::atomic<uint64_t> bufferedOutputSequenceGaps_{0};
  int64_t lastBufferedDeliverySequence_ = 0;
  // Program-frame publish signal. The render thread bumps the counter and
  // notifies; the video-out tick waits on it instead of polling, so it wakes
  // once per real frame rather than acquiring coreMutex on a timer.
  std::atomic<uint64_t> programPublishSeq_{0};
  std::condition_variable videoOutCv_;
  std::mutex videoOutWaitMutex_;
  uint64_t lastVideoOutPublishSeq_ = 0;
  // Unbuffered video-out only: the publish sequence of the Program frame the
  // tick last COPIED (read under coreMutex, where the render thread bumps it),
  // and how many publishes were replaced before the tick took them while an
  // output was wanted (core::coalescedProgramFrames). Video-out thread writes
  // the sequence; the counter is read by the snapshot.
  uint64_t lastVideoOutCopiedPublishSeq_ = 0;
  std::atomic<uint64_t> videoOutputCoalescedFrames_{0};
  std::shared_ptr<const std::vector<std::uint8_t>> latestProgramNv12_;
  // NDI graphics key: a reusable all-zero key the output worker sends when no
  // fresh graphics readback exists (stale, GraphicsKeyRing). Output worker
  // only, under videoOutputMutex_.
  std::shared_ptr<const std::vector<std::uint8_t>> transparentGraphicsKey_;
  int latestProgramNv12Width_ = 0;
  int latestProgramNv12Height_ = 0;
  bool zoomJoined_ = false;
  mutable int zoomSnapshotTick_ = 0;
  // Recently directed speakers for follow-speaker routes, scoped to one meeting
  // (#478 N2). Written only from plan builds, which run under coreMutex.
  mutable FollowSpeakerHold followSpeakerHold_;
  // C03: the screen-share route binding and the owner's hold-last-picture rule.
  // Observed once per render tick (bus tap, before any plan); read by every plan
  // build through bind(sceneId). Under coreMutex. See core/ScreenShareHold.h.
  ScreenShareHold screenShareHold_;
  // #1037: the last render tick's engine pre-read (coreMutex state). Every
  // roster/speaker consumer on the render tick and the command lane reads it.
  RenderEngineInputs renderEngineInputs_;
  // #1049 (see renderFrameFetchBeforeLock()). Default before-lock: the A/B
  // measured no median frame-age cost (|delta| <= 0.14 ms) and a lower hold
  // under engine-mutex contention. under-lock is the rollback lever.
  std::atomic<bool> renderFrameFetchBeforeLock_{true};
  // #1049 frame age at consume (render thread, under coreMutex).
  std::atomic<bool> zoomFrameAgeSampling_{false};
  std::vector<std::int64_t> zoomFrameAgeSamplesNs_;
  std::unordered_map<std::string, std::int64_t> zoomFrameAgeLastFrameId_;
  std::uint64_t zoomFrameAgeEpoch_ = 0;  // the session the last-id map belongs to
  std::chrono::steady_clock::time_point zoomFrameAgeWindowStart_{};
  // #1037 R3: the Zoom half of the video consumer demand the render tick
  // computed, applied to the engine by the NEXT tick's pre-read (coreMutex
  // free). Accessed ONLY through std::atomic_load/store_explicit, the same
  // pattern as programOutputConfiguration_.
  std::shared_ptr<const std::vector<modules::SourceVideoDemand>> engineVideoDemand_;
  SpeakerFloor speakerFloor_;
  DirectorPolicy directorPolicy_;
  // Command/render/gather state under coreMutex. A changed speaker epoch drops
  // every manual setting so a recycled Zoom user id cannot inherit it.
  std::map<std::string, int> zoomGuestAvOffsets_;
  // #1048 D17: steady-clock ns each trim in zoomGuestAvOffsets_ was applied.
  std::map<std::string, std::int64_t> zoomGuestAvAppliedAtNs_;
  std::uint64_t zoomGuestAvEpoch_ = 0;
  std::uint64_t zoomGuestAvRevision_ = 0;
  GuestAvSyncVideo zoomGuestAvVideo_;
  void observeZoomGuestAvEpoch();
  // Moves on every stub join/leave, standing in for the engine's speaker epoch.
  std::uint64_t zoomStubEpoch_ = 0;
  std::uint64_t zoomStubJoinEpoch_ = 0;  // C03: moves on a stub JOIN only
  std::string zoomDisplayName_ = "Guest Producer";
  std::string breakoutRoomId_ = "main";
  std::string breakoutRoomName_ = "Main room";
  struct ParticipantAudioChannelInput {
    std::string participantId;
    bool muted = false;
    bool noiseSuppression = false;
    double manualGainDb = 0;
    bool hasManualGain = false;
    double pan = 0;
    bool solo = false;
    std::vector<std::string> pluginInserts;
    // C5b: per-insert parameter overrides {insertName -> {param -> value}};
    // missing entries mean the DSP defaults.
    std::map<std::string, std::map<std::string, double>> insertSettings;
  };
  std::vector<ParticipantAudioChannelInput> audioChannels_;
  bool audioLimiterEnabled_ = true;
  modules::MasteringParams masteringParams_;          // set under coreMutex (sync command)
  modules::MasteringState masteringState_;            // touched ONLY under audioOutputMutex_
  double audioMasteringRideDb_ = 0.0;                 // published telemetry (coreMutex)
  bool audioMonitorEnabled_ = false;
  std::string audioMonitorDeviceId_;
  std::string audioMonitorDeviceName_;
  double audioMonitorVolume_ = 0.0;
  std::string audioMonitorControlEpoch_;
  std::uint64_t audioMonitorControlRevision_ = 0;
  rpc::Json audioMonitorControlResult_;
  std::map<std::string, rpc::Json> audioMonitorOperationResults_;
  std::deque<std::string> audioMonitorOperationOrder_;
  std::string audioMonitorStatus_ = "muted";
  int64_t audioMonitorFramesPlayed_ = 0;
  int64_t asyncMonitorAcceptedBaseline_ = 0;
  int64_t audioMonitorQueueDroppedFrames_ = 0;
  std::uint64_t audioMonitorIntentRevision_ = 0;
  int64_t audioMonitorUnderruns_ = 0;  // cumulative device-dry gaps (spec R5)
  modules::MonitorDeliveryEvidence audioMonitorDeliveryEvidence_;
  bool audioMonitorFeedbackRisk_ = false;  // monitor endpoint == loopback endpoint (spec R6)
  // C7b: latest per-source compressor GR (published from the worker; read by
  // the audioMixSession export under audioOutputMutex_).
  std::map<std::string, double> audioCompGainReductionDbBySource_;
  // C7c: persistent per-source DSP state (audioOutputMutex_ domain — built and
  // consumed only inside runAudioOutputWork). Without this, biquads/envelopes
  // restart every 20ms block = audible buzz (owner-reported mic distortion).
  std::map<std::string, modules::ChannelDspState> channelDspStates_;
  // T1.6: the "media" pre-sum — every `media:*` clip without its own strip/send
  // summed (stereo, mono upmixed) into ONE routed source before the strip
  // (core/AudioControlSourcePolicy.h). Worker domain (audioOutputMutex_); the
  // buffer keeps its capacity across ticks, so the steady state allocates nothing.
  std::vector<float> mediaPreSumPcm_;
  // Pre-fader listen feed: the PFL source as stereo, rebuilt each tick for the
  // monitor output only (worker domain; keeps capacity across ticks).
  std::vector<float> monitorPflFeedPcm_;
  // Fast meters (remote A1). Worker-side meter state plus the pending frame the
  // RPC meter pump takes; see AudioMeterBoard.h for its locking. Held by pointer
  // so this header does not pull in the meter DSP.
  std::unique_ptr<AudioMeterBoard> audioMeterBoard_;
  // The pre-sum's measured input level (published from the worker like
  // audioCompGainReductionDbBySource_), metered on the "media" strip.
  bool mediaPreSumMetered_ = false;
  double mediaPreSumRmsLevel_ = 0.0;
  double mediaPreSumPeakLevel_ = 0.0;
  // C7d: per-bus limiter gain state (same block-continuity requirement).
  std::map<std::string, modules::LimiterState> busLimiterGains_;
  // Bus-send re-limit state: summing a bus into a target can exceed the
  // target's already-limited ceiling; the post-sum pass needs its own
  // persistent gain (worker domain, same continuity law as above).
  std::map<std::string, modules::LimiterState> busSendLimiterGains_;
  // Spec 4.2: per-source sample-steady feed FIFOs (worker domain).
  std::map<std::string, modules::AudioFeedState> audioFeedStates_;
  // Mix-ingest resampler states (worker domain): every source lands on the
  // bus rate before any sum (Zoom SDK delivers 32k; the mic is 48k).
  std::map<std::string, modules::LinearResampleState> audioResampleStates_;
  // Click-hunt hold-last guards: consecutive empty control-plane syncs seen
  // while live state was non-empty (adopt a true clear-all after 25).
  int emptyRoutingSyncStreak_ = 0;
  int emptyMixSyncStreak_ = 0;
  std::string audioMonitorWarning_;
  // VST host P1: scan results behind a dedicated leaf mutex (the detached scan
  // thread cannot take coreMutex, which the server owns).
  // P2b-2: the live transport client. exchange() runs in the audio worker
  // (audioOutputMutex_ span, single caller); start() runs on a detached
  // starter (ready_ is atomic) - NEVER spawned from the worker.
  modules::PluginHostClient pluginHostClient_;
  std::atomic<bool> pluginHostServeStarting_{false};
  mutable std::mutex pluginHostMutex_;
  std::string pluginHostStatus_ = "absent";  // absent|scanning|ready|error
  std::vector<PluginHostPluginInfo> pluginHostPlugins_;
  bool pluginHostScanInFlight_ = false;
  // P2c: last "vst:" insert-name resolution failure ("" = resolving fine),
  // surfaced as pluginHost.serve.lastError so a typo'd insert name is a
  // 10-second diagnosis, not silence.
  std::string pluginHostInsertError_;
  bool pluginHostScanAutoKicked_ = false;  // one-shot scan kick from the worker path
  // A1: serve respawn backoff (5→10→20→40→60s, give up after 5 consecutive
  // failures → insert stays loudly auto-bypassed). Guarded by pluginHostMutex_;
  // operator actions (new selection, "Open controls") reset the ladder.
  modules::PluginHostRespawnPolicy pluginHostRespawnPolicy_;
  std::string pluginHostLastSelectionKey_;
  bool pluginHostGaveUpAnnounced_ = false;  // one-shot stderr on give-up
  // A2: saved component-state blobs per "vst:" selection QUERY (the shell's
  // persistence key), injected into each host generation exactly once.
  // Guarded by pluginHostMutex_ (leaf). injectedHostGeneration tracks the
  // pluginHostClient_.startCount() the blob last landed in, so a respawned
  // host (new generation) gets it re-pushed.
  struct VstSavedState {
    std::vector<uint8_t> blob;
    int64_t injectedHostGeneration = 0;  // 0 = never injected
  };
  std::map<std::string, VstSavedState> vstSavedStates_;
  // A2: snapshot param surface cache — rebuilt ONLY when a host param
  // generation moved (never per snapshot tick). Guarded by pluginHostMutex_.
  mutable rpc::Json cachedVstParamsJson_ = rpc::Json::Array{};
  mutable uint32_t cachedVstParamsListGeneration_ = 0;
  mutable uint32_t cachedVstParamsValuesGeneration_ = 0;
  struct AudioRoutingSendInput {
    std::string sourceId;
    std::string busId;
    double gainDb = 0;
    std::vector<std::string> busPluginInserts;
  };
  std::vector<AudioRoutingSendInput> audioRoutingSends_;
  AudioRouteControlState audioRouteControl_{"route-uninitialized"};
  // Bus OUTPUT routing (mixer topology): an aux/custom bus's mix summed into a
  // fixed destination bus, like a subgroup feeding the master on a real desk.
  // Without these, aux buses were metered dead ends (owner 2026-07-12).
  struct AudioBusSendInput {
    std::string fromBusId;
    std::string toBusId;
    double gainDb = 0;
  };
  std::vector<AudioBusSendInput> audioBusSends_;
  // Audio return buses ret-1..ret-4 (#1538, docs/reference/audio-returns.md):
  // the configured returns, set by the routing sync under coreMutex.
  std::vector<modules::AudioReturnConfig> audioReturns_;
  // Worker-domain (audioOutputMutex_) state per return: its own copy of the
  // master chain state, the level it applied last block, its integrated meter.
  struct AudioReturnWorkerState {
    modules::MasteringState mastering;
    double appliedLevelLinear = -1.0;
    modules::Bs1770IntegratedMeter integrated{48000.0};
  };
  std::array<AudioReturnWorkerState, modules::kAudioReturnBusIds.size()> returnWorkerStates_;
  // Audio return device outputs (#1538 spec 6.2): at most one per return bus, keyed by bus id, and one per device.
  // Started and retired on the command thread under coreMutex; a retired output is stopped (joined) on a detached
  // thread, never under the lock. The worker pushes each tick's return PCM through the work item's shared_ptr copies
  // (a wait-free ring write).
  struct AudioReturnOutputSlot {
    std::shared_ptr<modules::AudioReturnDeviceOutput> output;
    std::string deviceId;
    std::string deviceName;
  };
  std::map<std::string, AudioReturnOutputSlot> audioReturnOutputs_;
  modules::AudioRenderEndpointFactory audioReturnEndpointFactory_ = modules::defaultAudioRenderEndpointFactory();
  void setAudioReturnOutput(const rpc::Json& command);
  std::vector<float> returnMeterLeft_;  // worker scratch for the return meters
  std::vector<float> returnMeterRight_;
  // PFL/listen: when set, the monitor renders THIS bus instead of "mon".
  std::string monitorListenBusId_;
  // Pre-fader listen (remote A1): when set, the monitor output renders THIS
  // source's pre-fader signal instead of the listened bus / "mon". Exactly one
  // at a time by construction. Monitor-only: never enters a bus.
  std::string monitorPflSourceId_;
  // The REMOTE monitor bus "rmon" (owner ruling 2026-12-19): what remote A1
  // clients hear. Its own selection; the local monitor never follows it.
  // Bus id ("" = Program/master) or a PFL source id.
  std::string remoteMonitorBusId_;
  std::string remoteMonitorPflSourceId_;
  // Per-source/channel hold-last: previous non-empty config + absence streaks
  // (partial syncs during shell row-rebuild churn must not unroute live audio).
  std::vector<AudioRoutingSendInput> previousRoutingSends_;
  std::map<std::string, int> absentRoutingSourceStreaks_;
  std::vector<ParticipantAudioChannelInput> previousAudioChannels_;
  std::map<std::string, int> absentMixChannelStreaks_;
  std::vector<std::string> audioRoutingWarnings_;
  bool audioRoutingSynced_ = false;
  std::vector<std::string> outputDestinations_;

  // PR22 sender lifecycle. The adapters report cumulative counters and a status
  // string; freshness is a function of TIME, which needs one place that
  // remembers when each destination last moved. Guarded by coreMutex — the only
  // reader/writer is CoreStateCapture::outputSenderSessionState(), protected by
  // snapshotProjectionMutex_ outside coreMutex. The decision is pure;
  // this holds nothing but the observed evidence.
  struct SenderLifecycleEvidence {
    int64_t lastFramesSent = 0;
    int64_t lastProgressMs = 0;
    bool everProduced = false;
    // The last TERMINAL outcome for this destination, retained after the sender
    // goes quiet so a support bundle exported after the show still names how the
    // stream ended instead of an anonymous "idle".
    std::optional<contracts::OutputLifecycle> terminal;
  };
  mutable std::map<std::string, SenderLifecycleEvidence> senderLifecycles_;

  // ---- Phase 2 audio/output decouple (gather → work → publish) ----
  // Per-tick inputs gathered under `coreMutex` (plain-data copies + freshly polled
  // audio frames + a copy of the current program frame for the encoder/output).
  ProgramAudioDelay programOutputAudioDelay_;
  ProgramAudioDelay streamOutputAudioDelay_;
  // The Zoom feed's return, delayed like Program recording audio (#1538 phase 2).
  ProgramAudioDelay zoomFeedAudioDelay_;
  static constexpr const char* kZoomFeedSourceId = "zoom-feed";
  // Audio-worker state, owned only under audioOutputMutex_.
  GuestAvSyncAudio zoomGuestAvAudio_;
  struct AudioOutputWorkItem {
    bool valid = false;
    std::uint64_t controlRevision = 0;
    int64_t outputTimestamp100ns = 0;
    // Grid time of this block for the shared stream clock; outputTimestamp100ns
    // when no paced worker drives the tick (direct/unit-test callers).
    int64_t outputScheduled100ns = 0;
    int programBufferFrames = 0;
    int64_t frameIntervalMs = 16;
    std::vector<modules::AudioFrame> audioFrames;
    std::map<std::string, int> zoomGuestAvOffsets;
    std::uint64_t zoomGuestAvEpoch = 0;
    std::vector<ParticipantAudioChannelInput> channels;
    std::vector<AudioRoutingSendInput> routingSends;
    bool routingSynced = false;  // An explicit all-muted matrix still owns the buses.
    std::vector<AudioBusSendInput> busSends;  // bus -> bus outputs (aux/subgroup routing)
    std::vector<modules::AudioReturnConfig> returns;  // ret-1..ret-4 (#1538)
    // Return device outputs to feed this tick: bus id + output (#1538 spec 6.2).
    std::vector<std::pair<std::string, std::shared_ptr<modules::AudioReturnDeviceOutput>>> returnOutputs;
    // The Zoom feed while live (#1538 phase 2): the return it sends and its writer.
    std::string zoomFeedReturnBusId;
    std::shared_ptr<modules::ZoomFeedOutbound> zoomFeedOutbound;
    std::string monitorListenBusId;           // PFL: monitor auditions this bus (else "mon")
    std::string monitorPflSourceId;           // pre-fader listen: monitor renders this source only
    std::string remoteMonitorBusId;           // rmon: this bus ("" = master)
    std::string remoteMonitorPflSourceId;     // rmon: this source pre-fader (outranks the bus)
    bool limiterEnabled = true;  // spec 4.4: toggle now controls the bus limiter
    modules::MasteringParams masteringParams;  // mastering-chain-spec M1
    bool audioMonitorEnabled = false;
    std::uint64_t monitorIntentRevision = 0;
    double audioMonitorVolume = 0.0;
    // Resolved endpoint ids of ACTIVE loopback capture sources, gathered under
    // coreMutex; the monitor block compares them against the monitor's own
    // resolved endpoint to flag a feedback loop (spec R6).
    std::vector<std::string> loopbackCaptureEndpointIds;
    bool recordingActive = false;
    std::vector<std::string> recordingIsoParticipantIds;
    // #1030: selected Zoom ISO sources whose participant has left the meeting
    // roster this tick (canonical ids). Their stems are not silence-filled.
    std::unordered_set<std::string> departedIsoSourceIds;
    // Per-source ISO video for this tick (ISO-1), zero-copy shared_ptr refs
    // snapshotted from IsoVideoIngress under coreMutex at gather.
    std::vector<modules::IsoSourceVideoFrame> isoSources;
    std::vector<std::string> outputDestinations;
    std::vector<modules::OutputDestinationSettings> outputDestinationSettings;
    modules::ProgramFrame programFrame;
    int64_t tickId = 0;
  };
  // Results produced under `audioOutputMutex_` and published back under `coreMutex`.
  struct AudioOutputResults {
    bool valid = false;
    double masteringRideDb = 0.0;  // telemetry (never a setting - law 5)
    std::map<std::string, std::vector<float>> routedBusPcm;
    int64_t mixedFrameCount = 0;
    bool monitorTouched = false;  // only overwrite monitor status when the monitor ran
    std::string monitorStatus;
    std::string monitorWarning;
    int64_t monitorFramesPlayedDelta = 0;
    int64_t monitorFramesPlayedTotal = -1;
    int64_t monitorQueueDroppedFrames = 0;
    std::uint64_t monitorIntentRevision = 0;
    int64_t monitorUnderruns = 0;  // cumulative device-dry gaps (spec R5)
    modules::MonitorDeliveryEvidence monitorDeliveryEvidence;
    bool monitorFeedbackRisk = false;
    // C7b: per-source compressor gain reduction this tick (dB, >0 only).
    std::map<std::string, double> compGainReductionDbBySource;
    // T1.6: the "media" pre-sum's measured input level this tick.
    bool mediaPreSumMetered = false;
    double mediaPreSumRmsLevel = 0.0;
    double mediaPreSumPeakLevel = 0.0;
    bool recordingActive = false;
    // Encoder-side recording warning (e.g. "Media Foundation dropped program
    // audio: ..."), published into recordingWarning_ so the snapshot's
    // `recording.warning` surfaces encoder failures. Before this, a recording
    // muxing ZERO audio packets showed a clean recording section for its whole
    // duration (2026-07-13 alpha-blocking zero-audio bug).
    std::string recordingWarning;
  };
  // Gather reads `coreMutex`-domain state (members + zoom/capture/media modules);
  // run touches ONLY `audioOutputMutex_`-domain modules (mixer/monitorOutput/encoder/
  // outputSender) + the BS.1770 loudness members; publish writes `coreMutex`-domain
  // published members. The caller owns the locking (so the same trio serves both the
  // worker — phased/locked — and the synchronous test path — single-threaded, no locks).
  [[nodiscard]] std::vector<modules::AudioFrame> pollZoomAudioUnlocked();
  // #1030: the meeting roster's ids for ISO departure, read BEFORE coreMutex
  // for the same reason as pollZoomAudioUnlocked (the engine mutex is held
  // across event handling and the ingest poll). nullopt = no engine.
  [[nodiscard]] std::optional<std::unordered_set<std::string>> readZoomRosterIdsUnlocked();
  [[nodiscard]] AudioOutputWorkItem gatherAudioOutputWork(
      std::vector<modules::AudioFrame> prePolledZoomAudio,
      std::optional<std::unordered_set<std::string>> prePolledRosterIds = std::nullopt);
  [[nodiscard]] AudioOutputResults runAudioOutputWork(AudioOutputWorkItem& work);
  void publishAudioOutputResults(const AudioOutputResults& results);
  // INNER lock guarding the audio/output module state (mixer, monitorOutput, encoder,
  // outputSender) + the BS.1770 loudness accumulators. Lock order: coreMutex → this.
  mutable std::mutex audioOutputMutex_;
  mutable std::mutex snapshotProjectionMutex_;
  SnapshotDeferrer snapshotDeferrer_;
  rpc::Json encodedPreview_;
  mutable std::mutex encodedPreviewMutex_;
  // Eyedropper (graphics styles slice 3): a frozen copy of the Program thumbnail and the last pick.
  ColourSample colourSample_;
  void applyColourSample(const rpc::Json& command);
  std::unique_ptr<modules::ProgramFrame> pendingProgramPreviewJob_;
  bool programPreviewPumpActive_ = false;
  mutable AudioObservationStore audioObservations_;
  std::uint64_t appliedControlRevision_ = 0;
  void captureAudioObservation(AudioOutputObservation& observation, const AudioOutputResults* results = nullptr) const;
  void captureObservationMemory(AudioOutputObservation& observation) const;
  [[nodiscard]] AudioObservationStore::View audioObservation() const;
  // Video encoder/sender submission must never make the 20 ms audio worker wait.
  // The concrete sinks are asynchronous/thread-safe; this lock only serializes
  // video ticks with each other.
  mutable std::mutex videoOutputMutex_;
  // Set once (before threads start) when a dedicated worker drives the audio/output
  // tick; flips the command-thread path to video-only. Plain bool: written before the
  // worker/render/command threads exist, then only read.
  bool audioWorkerActive_ = false;
  // Monotonic worker tick id (diagnostics; the single worker runs phases sequentially
  // so results can never reorder — they are dropped, never reordered, on overrun).
  int64_t audioOutputTickId_ = 0;
  struct CaptureAudioSourceInput {
    std::string captureDeviceId;
    std::string audioDeviceId;
    std::string audioDeviceName;
    std::string audioSourceKind = "none";
    std::string nativeAudioDeviceId;
    std::string audioDriverName;
    int audioSyncOffsetMs = 0;
    bool embedded = false;
  };
  std::vector<CaptureAudioSourceInput> captureAudioSources_;
  std::vector<modules::CaptureAudioSourceConfig> lastCaptureAudioSourceConfigs_;
  bool captureAudioSourcesSynced_ = false;
  bool captionEnabled_ = true;
  std::string captionText_;
  std::string captionSpeaker_;
  double captionAtMs_ = 0;
  std::vector<std::string> captionWarnings_;
  std::string brandName_ = "CoreVideo Pro House";
  std::string brandColor_ = "#44c1a1";
  std::string brandAccentColor_ = "#f0a85c";
  std::string brandBackgroundColor_ = "#0c1118";
  std::string brandFontFamily_ = "Inter";
  compositor::LowerThirdAppearance lowerThirdAppearance_;
  std::vector<std::string> brandWarnings_;
  std::string mediaPlaybackAssetId_;
  std::string mediaPlaybackAssetName_;
  std::string mediaPlaybackAssetKind_;
  std::string mediaPlaybackAssetPath_;
  std::vector<std::string> mediaPlaybackWarnings_;
  // Ordered multiview layout (the Show Input roster the WinUI sends via
  // set-multiview-layout). Each entry is one tile; kind selects which feed the
  // grid cell samples. Empty until a layout is set, which keeps the multiview
  // pass (a second GPU composite) entirely opt-in.
  struct MultiviewSource {
    std::string sourceId;
    std::string kind;  // participant | capture | media
    std::string participantId;
    std::string captureDeviceId;
    std::string mediaAssetId;
    // Additive (Sources Phase 2, Task 5): a media slot's file, so a still that only the
    // wall shows is decoded. Windows sends neither; empty keeps the route-only behaviour.
    std::string mediaAssetPath;
    std::string mediaAssetKind;
    int slot = 0;
    std::string label;
  };
  std::vector<MultiviewSource> multiviewSources_;
  int multiviewCanvasWidth_ = 1920;
  int multiviewCanvasHeight_ = 1080;
  // User-selectable multiviewer configuration (configure-multiviewer command).
  // layoutMode: "grid" | "pgmPvwTop" | "pgmPvwLarge" | "pgmPvwSide".
  std::string multiviewLayoutMode_ = "grid";
  int multiviewTileCount_ = 16;  // Show Input capacity (owner ruling 2026-11-13)
  bool multiviewShowLabels_ = true;
  bool multiviewShowTally_ = true;
  bool multiviewShowMeters_ = true;
  bool multiviewShowClock_ = true;
  // Content signature of the currently-applied multiview layout. The spine sync calls
  // applyMultiviewLayout every tick; this lets it cheaply skip the clear/rebuild +
  // structural-emit reset when the layout has not actually changed.
  std::string multiviewLayoutSignature_;
  // #478 N4: the shell's "no video: subscription limit" notices for the PGM / PVW
  // cells (a bus source the video budget left out). Empty = nothing to say.
  std::string multiviewProgramNotice_;
  std::string multiviewPreviewNotice_;
  // Structural signature of the last emitted multiview event, so the event is
  // emitted only on structural change (and once at cold start).
  uint32_t lastMultiviewStructureSignature_ = 0;
  bool multiviewStructureEmitted_ = false;
  std::uint64_t multiviewTickCounter_ = 0;
  // Published multiview identity, held across throttled composites.
  modules::ProgramFrameSharedTexture lastMultiviewTexture_;
  std::vector<modules::MultiviewTileRect> lastMultiviewTiles_;
  int lastMultiviewWidth_ = 0;
  int lastMultiviewHeight_ = 0;
  // T1.4 monitor load-shedding (core/MonitorShedPolicy.h). Program always
  // renders; under sustained overload the multiview + preview passes run on
  // every 2nd / 3rd tick. Mutated only by the render tick, read by
  // sessionState — both under coreMutex, so plain fields.
  MonitorShedPolicy monitorShed_;
  // Most recent measured CPU-submission cost of each monitor pass, refreshed
  // only on ticks where that pass actually ran (0 when the pass is not
  // configured). Their sum is the policy's monitorCycleCostNs.
  int64_t lastMultiviewPassNs_ = 0;
  int64_t lastPreviewPassNs_ = 0;
  // S6 source sheet (non-isolated compositors, i.e. Metal): published as `sourceSheet`.
  struct SourceSheetState {
    bool active = false;
    modules::ProgramFrameSharedTexture texture;
    std::vector<SourceSheetCell> cells;
  };
  SourceSheetState sourceSheet_;
  int64_t lastSourceSheetPassNs_ = 0;
  // Published preview identity, held across shed ticks — the same reason as
  // lastMultiviewTexture_ above: the program frame is rebuilt every tick, and a
  // skipped composite must never publish an EMPTY preview handle.
  modules::ProgramFrameSharedTexture lastPreviewTexture_;
  int lastPreviewWidth_ = 0;
  int lastPreviewHeight_ = 0;
  std::vector<rpc::Json> pendingProgramFramePreviewEvents_;
  ResourceEventStaging pendingResourceEvents_;
  // #652 test trace: match the fake engine's white source frame to the exact
  // buffered Program frame that reaches the shared-texture publish path.
  std::deque<int64_t> avSyncWhiteProducedFrames_;
  int64_t avSyncLastSourceVideoClap100ns_ = 0;
  int64_t avSyncLastSourceAudioClap100ns_ = 0;
  int64_t avSyncLastDisplayClap100ns_ = 0;
  // Throttles base64 program-preview/shared-texture stdout events so they don't
  // flood the RPC channel and starve command responses (see JsonRpcServer::run).
  std::chrono::steady_clock::time_point lastFrameEventEmit_{};
};

}  // namespace corevideo::core
