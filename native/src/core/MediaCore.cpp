#include "modules/OutputFfmpegProcess.h"
#include "ograf/OgrafLayers.h"
#include "core/BrowserSourceState.h"
#include "core/BoundedAsyncLog.h"
#include "modules/RecordingQueuePolicy.h"
#include "core/MediaCore.h"
#include "core/MultiviewFeed.h"
#include "core/CoreStateCapture.h"
#include "core/AudioObservationFootprint.h"
#include "core/DeliveryTrace.h"
#include "modules/MonitorInputEvidence.h"
#include "core/SystemMemoryPolicy.h"

#include "compositor/CompositorLayout.h"
#include "compositor/AdvancedGrade.h"
#include "compositor/TilesLayout.h"
#include "compositor/TilesPinnedLayout.h"
#include "compositor/TilesMembership.h"
#include "compositor/TilesNameLine.h"
#include "core/AudioControlSourcePolicy.h"
#include "core/AudioMeterBoard.h"
#include "core/ControlCommandPolicy.h"
#include "contracts/Lifecycle.h"
#include "core/SourceAudioIngress.h"
#include "core/SourceVideoIngress.h"
#include "core/CaptureBusRoster.h"
#include "core/AvSyncClapProbe.h"
#include "core/ZoomBusRoster.h"
#include "core/ZoomShareBus.h"
#include "modules/ZoomShareFrameKey.h"
#include "core/LockHoldGuardrail.h"
#include "core/CompositorPassStatsFormat.h"
#include "core/RenderTickPhases.h"
#include "core/ProgramPublishCoalescing.h"
#include "core/Protocol.h"
#include "core/RouteSourcePolicy.h"
#include "core/SpeakerFloor.h"
#include "modules/AudioDsp.h"
#include "modules/AsyncEncoderSink.h"
#include "modules/AsyncOutputSender.h"
#include "modules/GraphicsKeyPixels.h"  // kNdiGraphicsKeyDestination
#include "modules/AsyncAudioMonitorOutput.h"
#include "core/SyntheticZoomSlateSource.h"
#include "modules/ProgramFramePreview.h"
#if !defined(_WIN32)
#include "modules/PosixExecutableLocator.h"
#endif


#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace corevideo::core {

namespace {
// #1056: per-phase attribution of the production display tick (see
// RenderTickPhases.h). No-ops unless the render loop installed a recorder on
// this thread, so command-lane and test ticks record nothing.
using TickPhase = ::corevideo::core::RenderTickPhases::Phase;
inline void markTickPhase(TickPhase phase) { ::corevideo::core::RenderTickPhases::markCurrent(phase); }
// Task 9 (mac monitor-lock study §3): splits the inline `monitors` phase into
// MonitorDetail timers. macOS only: Metal runs monitors inline under coreMutex,
// D3D11 normally runs them on MonitorRenderWorker, and its rare inline fallback
// must not change a Windows attribution line, so the timers compile out there.
// Off the production render thread (no recorder installed) no clock is read.
#if defined(__APPLE__)
constexpr bool kRecordMonitorDetail = true;
#else
constexpr bool kRecordMonitorDetail = false;
#endif
using MonitorDetail = ::corevideo::core::RenderTickPhases::MonitorDetail;
class MonitorDetailTimer {
 public:
  MonitorDetailTimer()
      : active_(kRecordMonitorDetail && ::corevideo::core::RenderTickPhases::recordingMonitorDetail()) {
    if (active_) last_ = std::chrono::steady_clock::now();
  }
  // Charges the time since the previous lap (or construction) to `detail`.
  void lap(MonitorDetail detail) {
    if (!active_) return;
    const auto now = std::chrono::steady_clock::now();
    ::corevideo::core::RenderTickPhases::addMonitorDetailCurrent(
        detail, std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_).count());
    last_ = now;
  }
  // Restarts the lap without charging anything (skips untimed work).
  void restart() {
    if (active_) last_ = std::chrono::steady_clock::now();
  }

 private:
  bool active_;
  std::chrono::steady_clock::time_point last_{};
};
// One frame-group engine call: on exit, charges the time since the previous
// mark to `phase` and records how much of it was spent waiting for the
// engine mutex on this thread.
class FrameGroupCallTiming {
 public:
  explicit FrameGroupCallTiming(TickPhase phase)
      : phase_(phase), waitBefore_(::corevideo::modules::EngineMutexGuardrail::threadWaitNs()) {}
  ~FrameGroupCallTiming() {
    if (auto* phases = ::corevideo::core::RenderTickPhases::current()) {
      phases->addEngineWait(phase_, ::corevideo::modules::EngineMutexGuardrail::threadWaitNs() - waitBefore_);
      phases->mark(phase_);
    }
  }
  FrameGroupCallTiming(const FrameGroupCallTiming&) = delete;
  FrameGroupCallTiming& operator=(const FrameGroupCallTiming&) = delete;

 private:
  TickPhase phase_;
  std::int64_t waitBefore_;
};
}  // namespace

namespace {
rpc::Json recordingWriteQueueJson(const modules::RecordingWriteQueueEvidence& q) {
  if (!q.observed) return nullptr;
  return rpc::Json::Object{
      {"depth", static_cast<double>(q.depth)}, {"highWater", static_cast<double>(q.highWater)},
      {"queued", static_cast<double>(q.queued)}, {"accepted", static_cast<double>(q.accepted)},
      {"completedCalls", static_cast<double>(q.completed)}, {"dropped", static_cast<double>(q.dropped)},
      {"startupDropped", static_cast<double>(q.startupDropped)},
      {"droppedAudio", static_cast<double>(q.droppedAudio)}, {"startupDroppedAudio", static_cast<double>(q.startupDroppedAudio)},
      {"queuedAudioSamples", static_cast<double>(q.queuedAudioSamples)},
      {"highWaterBytes", static_cast<double>(q.highWaterBytes)}, {"oldestQueuedAgeMs", static_cast<double>(q.oldestQueuedAgeMs)},
      {"lastOverflowReason", q.lastOverflowReason}};
}

constexpr int64_t kStaleCaptureAudioAgeMs = 1000;
// The stub Zoom session's (constant) directed speaker.
constexpr const char* kStubActiveSpeakerId = "operator-1";

rpc::Json::Array stringArray(const std::vector<std::string>& values) {
  rpc::Json::Array result;
  for (const auto& value : values) {
    result.emplace_back(value);
  }
  return result;
}

int64_t monotonicMs() {
  return static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

int64_t monotonic100ns() {
  return static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

bool avSyncTraceEnabled() {
  static const bool enabled = [] {
    const char* value = std::getenv("COREVIDEO_AV_SYNC_TRACE");
    return value != nullptr && std::string_view(value) == "1";
  }();
  return enabled;
}

// WASAPI's capture-client QPC timestamps are expressed in 100 ns units. Use
// that same clock domain for the Program texture publish marker.
int64_t avSyncQpc100ns() {
#ifdef _WIN32
  LARGE_INTEGER counter{}, frequency{};
  if (::QueryPerformanceCounter(&counter) && ::QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0) {
    return static_cast<int64_t>((static_cast<long double>(counter.QuadPart) * 10'000'000.0L) /
                                static_cast<long double>(frequency.QuadPart));
  }
#endif
  return monotonic100ns();
}

// Key parameters are normalized: a value outside 0..1 is a caller bug, and
// clamping keeps the shader's smoothstep well-formed.
float clampUnit(double value) {
  return static_cast<float>(value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value));
}

float clampColorGradeAxis(double value) {
  return static_cast<float>(std::max(-100.0, std::min(100.0, value)));
}

modules::CompositorColorGrade readColorGrade(const rpc::Json& value) {
  auto result = modules::CompositorColorGrade{
      clampColorGradeAxis(value.getNumber("exposure", 0.0)),
      clampColorGradeAxis(value.getNumber("contrast", 0.0)),
      clampColorGradeAxis(value.getNumber("saturation", 0.0)),
      clampColorGradeAxis(value.getNumber("temperature", 0.0)),
      value.getString("lut", "none"),
  };
  if (const auto* advanced = value.get("advanced")) modules::readAdvancedGrade(*advanced, result.advanced);
  return result;
}

std::string normalizeVideoCodec(const std::string& codec, const std::string& fallback);

std::vector<modules::OutputDestinationSettings> readOutputDestinationSettings(const rpc::Json& command) {
  std::vector<modules::OutputDestinationSettings> result;
  const auto* settings = command.get("destinationSettings");
  if (!settings || !settings->isArray()) {
    return result;
  }

  for (const auto& value : settings->asArray()) {
    if (!value.isObject()) {
      continue;
    }
    modules::OutputDestinationSettings destination;
    destination.id = value.getString("id");
    destination.label = value.getString("label");
    destination.protocol = value.getString("protocol");
    destination.url = value.getString("url");
    destination.streamKey = value.getString("streamKey");
    destination.ffmpegBinDirectory = value.getString("ffmpegBinDirectory");
    destination.mode = value.getString("mode");
    destination.host = value.getString("host");
    destination.port = static_cast<int>(value.getNumber("port", destination.port));
    destination.latencyMs = static_cast<int>(value.getNumber("latencyMs", destination.latencyMs));
    destination.latencyUs = static_cast<int>(value.getNumber("latencyUs", destination.latencyUs));
    destination.passphrase = value.getString("passphrase");
    destination.keyLength = static_cast<int>(value.getNumber("keyLength", destination.keyLength));
    destination.streamId = value.getString("streamId");
    destination.ndiName = value.getString("ndiName");
    destination.ndiGroup = value.getString("ndiGroup");
    destination.sizeExplicit = value.get("width") != nullptr && value.get("height") != nullptr;
    if (destination.sizeExplicit) {
      destination.width = std::clamp(static_cast<int>(value.getNumber("width", 0)), 320, 3840) & ~1;
      destination.height = std::clamp(static_cast<int>(value.getNumber("height", 0)), 180, 2160) & ~1;
    }
    destination.fpsExplicit = value.get("fps") != nullptr;
    destination.fps = static_cast<int>(value.getNumber("fps", destination.fps));
    destination.targetBitrateExplicit = value.get("targetBitrateMbps") != nullptr;
    destination.targetBitrateMbps = value.getNumber("targetBitrateMbps", destination.targetBitrateMbps);
    destination.audioBitrateKbps =
        std::max(32, std::min(512, static_cast<int>(value.getNumber("audioBitrateKbps", destination.audioBitrateKbps))));
    destination.videoCodecExplicit = value.get("videoCodec") != nullptr;
    destination.videoCodec = normalizeVideoCodec(value.getString("videoCodec", destination.videoCodec), destination.videoCodec);
    destination.encoderMode = value.getString("encoderMode", destination.encoderMode);
    destination.keyframeIntervalSeconds =
        std::max(0.5, std::min(10.0, value.getNumber("keyframeIntervalSeconds", destination.keyframeIntervalSeconds)));
    destination.rateControl = value.getString("rateControl", destination.rateControl);
    destination.h264Profile = value.getString("h264Profile", destination.h264Profile);
    destination.bFrames =
        std::max(0, std::min(4, static_cast<int>(value.getNumber("bFrames", destination.bFrames))));
    if (const auto* enhanced = value.get("allowEnhancedRtmp")) {
      destination.allowEnhancedRtmp = enhanced->asBool(destination.allowEnhancedRtmp);
    }
    if (destination.id.empty() && destination.protocol.empty() && destination.url.empty() &&
        destination.host.empty() && destination.ndiName.empty()) {
      continue;
    }
    result.push_back(std::move(destination));
  }
  return result;
}

rpc::Json captureDeviceJson(const modules::CaptureDeviceInfo& device) {
  rpc::Json::Array inputs;
  for (size_t index = 0; index < device.inputIds.size(); ++index) {
    inputs.emplace_back(rpc::Json::Object{
        {"id", device.inputIds[index]},
        {"label", index < device.inputLabels.size() ? device.inputLabels[index] : device.inputIds[index]},
        {"hasEmbeddedAudio", index < device.inputHasEmbeddedAudio.size() ? device.inputHasEmbeddedAudio[index] : true},
    });
  }

  rpc::Json::Object result{
      {"id", device.id},
      {"vendor", device.vendor.empty() ? "blackmagic" : device.vendor},
      {"name", device.name},
      {"inputs", inputs},
      {"selectedInputId", device.selectedInputId},
      {"resolution", rpc::Json::Object{{"width", device.width}, {"height", device.height}}},
      {"frameRate", device.frameRate},
      {"connectionState", device.connectionState},
      {"signalPresent", device.signalPresent},
      {"droppedFrames", static_cast<double>(device.droppedFrames)},
      {"audioSyncOffsetMs", device.audioSyncOffsetMs},
  };
  if (!device.warning.empty()) {
    result.emplace("warning", device.warning);
  }
  if (device.decodedFrames) result.emplace("decodedFrames", static_cast<double>(*device.decodedFrames));
  if (device.isoCpuArrivals) {
    const auto& a = *device.isoCpuArrivals;
    result.emplace("isoCpuArrivals", rpc::Json::Object{
        {"sourceId", a.sourceId}, {"observed", static_cast<double>(a.observed)},
        {"demanded", a.demanded}, {"accepted", static_cast<double>(a.accepted)},
        {"drained", static_cast<double>(a.drained)}, {"overflowed", static_cast<double>(a.overflowed)},
        {"released", static_cast<double>(a.released)}, {"pending", static_cast<double>(a.pending)},
        {"bytes", static_cast<double>(a.bytes)}});
  }
  if (device.decodedAudioSamples) result.emplace("decodedAudioSamples", static_cast<double>(*device.decodedAudioSamples));
  if (device.lastFrameAgeMs) result.emplace("lastFrameAgeMs", static_cast<double>(*device.lastFrameAgeMs));
  if (device.decoderFailures) result.emplace("decoderFailures", static_cast<double>(*device.decoderFailures));
  if (device.codecDecodeErrors) result.emplace("codecDecodeErrors", static_cast<double>(*device.codecDecodeErrors));
  if (device.packetDecodeErrors) result.emplace("packetDecodeErrors", static_cast<double>(*device.packetDecodeErrors));
  if (device.vendor == "srt") {
    result.emplace("rttMs", device.rttMs ? rpc::Json(*device.rttMs) : rpc::Json(nullptr));
    result.emplace("rttStatus", device.rttMs ? "measured" : "unavailable: FFmpeg owns SRT socket");
  }
  // OS-level device identity (UVC symbolic link) so the shell can correlate a
  // core-enumerated device with its own WinRT enumeration.
  if (!device.nativeDeviceId.empty()) {
    result.emplace("nativeDeviceId", device.nativeDeviceId);
  }
  return result;
}

rpc::Json::Array captureDeviceArray(const std::vector<modules::CaptureDeviceInfo>& devices) {
  rpc::Json::Array result;
  for (const auto& device : devices) {
    result.emplace_back(captureDeviceJson(device));
  }
  return result;
}

int clampIntValue(int value, int minValue, int maxValue) {
  return std::max(minValue, std::min(maxValue, value));
}

std::string normalizeVideoCodec(const std::string& codec, const std::string& fallback) {
  if (codec == "h264" || codec == "h265" || codec == "av1") {
    return codec;
  }
  if (codec == "hevc") {
    return "h265";
  }
  return fallback.empty() ? "h264" : fallback;
}

rpc::Json outputProfileJson(
    const std::string& profileId,
    const std::string& resolution,
    int width,
    int height,
    int fps,
    double targetBitrateMbps) {
  return rpc::Json::Object{
      {"profileId", profileId},
      {"resolution", resolution},
      {"width", width},
      {"height", height},
      {"fps", fps},
      {"targetBitrateMbps", targetBitrateMbps},
  };
}

void applyRecordingProfile(
    const rpc::Json& profile,
    int& width,
    int& height,
    int& fps,
    double& targetBitrateMbps,
    std::string& codec) {
  width = clampIntValue(static_cast<int>(profile.getNumber("width", width)), 320, 3840);
  height = clampIntValue(static_cast<int>(profile.getNumber("height", height)), 180, 2160);
  fps = clampIntValue(static_cast<int>(profile.getNumber("fps", fps)), 1, 120);
  targetBitrateMbps = std::max(0.5, std::min(80.0, profile.getNumber("targetBitrateMbps", targetBitrateMbps)));
  codec = normalizeVideoCodec(profile.getString("codec", codec), codec);
}

const rpc::Json* findParticipant(const rpc::Json::Array& participants, const std::string& participantId) {
  auto found = std::find_if(participants.begin(), participants.end(), [&](const rpc::Json& participant) {
    return participant.getString("sdkUserId") == participantId;
  });
  return found == participants.end() ? nullptr : &*found;
}

bool readinessCheckBlocked(const rpc::Json& payload, const std::string& checkId) {
  const rpc::Json* readiness = payload.get("readiness");
  const rpc::Json* checks = readiness ? readiness->get("checks") : nullptr;
  if (!checks || !checks->isArray()) {
    return false;
  }

  return std::any_of(checks->asArray().begin(), checks->asArray().end(), [&](const rpc::Json& check) {
    return check.getString("id") == checkId && check.getString("status") == "blocked";
  });
}

std::string rawMediaDisabledWarningFor(const rpc::Json& payload, const std::string& kind) {
  if (kind == "participant-video" && readinessCheckBlocked(payload, "raw-video")) {
    return "participant-video callbacks are not enabled in the Zoom SDK helper.";
  }

  if (kind == "participant-audio" && readinessCheckBlocked(payload, "raw-audio")) {
    return "participant-audio callbacks are not enabled in the Zoom SDK helper.";
  }

  if (kind == "screen-share" && readinessCheckBlocked(payload, "raw-share")) {
    return "screen-share callbacks are not enabled in the Zoom SDK helper.";
  }

  return {};
}

rpc::Json::Array uniqueWarnings(const rpc::Json::Array& payloadWarnings, const rpc::Json::Array& subscriptionWarnings) {
  std::set<std::string> seen;
  rpc::Json::Array result;
  for (const auto& warning : payloadWarnings) {
    if (warning.isString() && seen.insert(warning.asString()).second) {
      result.emplace_back(warning.asString());
    }
  }
  for (const auto& warning : subscriptionWarnings) {
    if (warning.isString() && seen.insert(warning.asString()).second) {
      result.emplace_back(warning.asString());
    }
  }
  return result;
}

}  // namespace

MediaCore::MediaCore(modules::ModuleSet modules)
    : modules_(std::move(modules)), zoomEngineRuntime_(std::make_unique<modules::ZoomEngineRuntime>(modules_.cpuSourcePreparation)),
      zoomFeed_(std::make_unique<modules::ZoomFeedController>([] {
        return std::make_unique<modules::ZoomEngineRuntime>(nullptr, modules::ZoomEngineRole::Feed);
      })) {
  audioMeterBoard_ = std::make_unique<AudioMeterBoard>();
  // QA only: read COREVIDEO_QA_FORCE_COMMIT_FREE_MB now, so an armed switch is logged at startup.
  (void)qaForcedCommitFreeBytes();
  // #1049: the render frame-group fetch order. The default (before-lock) was
  // decided by the A/B recorded in the #1037 design doc's #1049 addendum
  // (docs/superpowers/specs/2026-10-23-render-gather-engine-mutex-design.md).
  if (const char* order = std::getenv("COREVIDEO_RENDER_FRAME_FETCH")) {
    const std::string value(order);
    if (value == "before-lock") renderFrameFetchBeforeLock_.store(true);
    else if (value == "under-lock") renderFrameFetchBeforeLock_.store(false);
  }
  std::random_device random;
  audioMonitorControlEpoch_ = "monitor-" + std::to_string(monotonicMs()) + "-" +
                              std::to_string(random());
  audioRouteControl_ = AudioRouteControlState("audio-route-" + std::to_string(monotonicMs()) + "-" +
                                               std::to_string(random()));
  // #535 slice 0: the source bus. Since slice 1 (Zoom video) and slice 2
  // (capture), the bus carries every live Zoom participant and every
  // connected capture device in production — it is no longer test-only. The
  // render-tick ingest guard (sourceBus_ && !sourceBus_->empty()) is a cheap
  // early-out for the no-source case (no meeting, no capture device), not a
  // production-vs-test switch.
  sourceBus_ = std::make_unique<core::SourceBus>();
  sourceBus_->add(std::make_shared<core::SyntheticZoomSlateSource>());
  // #535 slice 3b: the media transport owner. One decoder per media source id,
  // created and retired by apply() from the command-time desired set. Null when
  // the build has no media decoder (the stub), which is what every media path
  // below tests for.
  if (modules_.mediaDecoderFactory) {
    mediaTransports_ = std::make_unique<core::MediaTransports>(modules_.mediaDecoderFactory, modules_.cpuSourcePreparation);
    mediaTransports_->setDecodeCanvas(outputWidth_, outputHeight_);  // #1670: software decode size cap
  }
  if (modules_.cpuSourcePreparation)
    browserSources_ = modules::createBrowserSourceHostAdapter(modules_.cpuSourcePreparation);
  // Windows: browser frames are GPU textures opened and copied on the
  // compositor's own device (OGraf lane 1 Task 5). Null elsewhere.
  if (modules_.compositor) browserSources_->setRenderTarget(modules_.compositor->programVideoConsumer());
  initOgraf();
  if (modules_.cpuSourcePreparation)
    stillMediaCache_ = std::make_unique<modules::StillMediaFrameCache>(modules::createPlatformStillImageDecoder(),
        modules::StillMediaFrameCache::kDefaultCacheBudgetBytes, modules_.cpuSourcePreparation);
  // Put the virtual camera on the RENDER cadence. Publishing it from the ~50Hz
  // output worker capped a 60fps program at 50fps everywhere. The sink runs on
  // the compositor's tap thread; publishNv12 is internally locked and no-ops
  // until start() has run, so no enabled-flag is read across threads here.
  if (modules_.compositor && modules_.compositor->publishesVcamFrames()) {
    compositorPublishesVcam_ = true;
    installCompositorVcamSink();
  }
  if (modules_.compositor) {
    modules_.compositor->setMultiviewEncodeTap(multiviewEncodeTap_);
    modules_.compositor->addMultiviewEncodeTap(multiviewEncodeTapLane2_);
  }
  startMultiviewOutputFromEnvironment();
}

void MediaCore::installCompositorVcamSink() {
  auto* publisher = virtualCamera_.get();
  modules_.compositor->setIdentifiedVcamFrameSink(
      [publisher](modules::ICompositor::VcamFrameBuffer nv12, int width, int height,
                  int64_t programSequence, int64_t deliveredAt100ns) {
        try {
          publisher->publishNv12Identified(std::move(nv12), width, height, programSequence, deliveredAt100ns);
        } catch (...) {
        }
      });
}

void MediaCore::setVirtualCameraPublisherForTest(std::unique_ptr<modules::IVirtualCameraPublisher> publisher) {
  if (!publisher) return;
  // Re-point the compositor's tap at the replacement FIRST (setting the sink
  // waits for any in-flight call), then let the old publisher go. The default
  // publisher's constructor has no side effects (start() opens the OS camera),
  // so a test that swaps before enabling never touches a real camera.
  std::swap(virtualCamera_, publisher);
  if (compositorPublishesVcam_) installCompositorVcamSink();
  if (virtualCameraEnabled_) publisher->stop();
}

std::optional<AudioMeterFrame> MediaCore::takeAudioMeterFrame() { return audioMeterBoard_->take(); }
size_t MediaCore::audioMeterWorkerAllocationsForTest() const { return audioMeterBoard_->workerAllocations(); }
size_t MediaCore::audioMeterOwnedStripMetersForTest() const { return audioMeterBoard_->ownedStripMeters(); }

MediaCore::~MediaCore() {
  ografStop_ = true;
  if (ografTicker_.joinable()) ografTicker_.join();
  if (browserSources_) browserSources_->setOgrafTargetEvents({});
  // TEARDOWN BARRIER, not a courtesy. modules_ is declared BEFORE virtualCamera_,
  // so the publisher is destroyed FIRST while the compositor's tap thread is
  // still alive — a captured raw pointer would dangle. Clearing the sink blocks
  // until any in-flight publish returns.
  if (modules_.compositor) {
    modules_.compositor->setVcamFrameSink(nullptr);
  }
}

rpc::Json MediaCore::profile() const {
  auto capture = std::make_unique<CoreStateCapture>(*this);
  if (snapshotDeferrer_) return snapshotDeferrer_(std::move(capture), SnapshotProjection::Profile);
  return capture->assemble(SnapshotProjection::Profile);
}



rpc::Json MediaCore::health() const {
  auto capture = std::make_unique<CoreStateCapture>(*this);
  if (snapshotDeferrer_) return snapshotDeferrer_(std::move(capture), SnapshotProjection::Health);
  return capture->assemble(SnapshotProjection::Health);
}



rpc::Json MediaCore::captureDevices() const {
  return captureDevicesState();
}

rpc::Json MediaCore::selectCaptureInput(const std::string& deviceId, const std::string& inputId) {
  modules::ICaptureDeviceLifecycle& lifecycle = *modules_.captureDevice;
  return captureDeviceArray(lifecycle.selectInput(deviceId, inputId));
}

rpc::Json MediaCore::setCaptureAudioSyncOffset(const std::string& deviceId, int offsetMs) {
  modules::ICaptureDeviceLifecycle& lifecycle = *modules_.captureDevice;
  return captureDeviceArray(lifecycle.setAudioSyncOffset(deviceId, offsetMs));
}

void MediaCore::observeZoomGuestAvEpoch() {
  const auto epoch = zoomEngineRuntime_ && zoomEngineRuntime_->configured()
      ? zoomEngineRuntime_->speakerEpoch() : zoomStubEpoch_;
  if (epoch == zoomGuestAvEpoch_) return;
  zoomGuestAvOffsets_.clear();
  zoomGuestAvAppliedAtNs_.clear();
  zoomGuestAvVideo_.observeEpoch(epoch);
  zoomGuestAvEpoch_ = epoch;
  ++zoomGuestAvRevision_;
}

rpc::Json MediaCore::setZoomGuestAvSyncOffset(const std::string& participantId, int offsetMs) {
  observeZoomGuestAvEpoch();
  const int applied = clampGuestAvOffsetMs(offsetMs);
  if (applied == 0) {
    zoomGuestAvOffsets_.erase(participantId);
    zoomGuestAvAppliedAtNs_.erase(participantId);
  } else {
    zoomGuestAvOffsets_[participantId] = applied;
    zoomGuestAvAppliedAtNs_[participantId] = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  ++zoomGuestAvRevision_;
  return rpc::Json::Object{{"participantId", participantId}, {"offsetMs", applied},
                           {"speakerEpoch", static_cast<double>(zoomGuestAvEpoch_)},
                           {"revision", static_cast<double>(zoomGuestAvRevision_)}};
}

rpc::Json MediaCore::connectCaptureDevice(const std::string& deviceId,
                                          const std::string& outputSourceId) {
  modules::ICaptureDeviceLifecycle& lifecycle = *modules_.captureDevice;
  return captureDeviceArray(
      outputSourceId.empty() ? lifecycle.connect(deviceId)
                             : lifecycle.connect(deviceId, outputSourceId));
}

rpc::Json MediaCore::disconnectCaptureDevice(const std::string& deviceId) {
  ::corevideo::core::nativeLogf("[lifecycle] disconnect capture %s\n", deviceId.c_str());
  modules::ICaptureDeviceLifecycle& lifecycle = *modules_.captureDevice;
  auto devices = lifecycle.disconnect(deviceId);
  const auto sourceId = deviceId.starts_with("capture:") ? deviceId : "capture:" + deviceId;
  const auto* capture = dynamic_cast<const core::CaptureDeviceSource*>(sourceBus_->sourceFor(sourceId));
  if (capture && capture->tombstoneOrder() != 0) {
    core::discardHeldCaptureFrame(*sourceBus_, sourceId);
  }
  return captureDeviceArray(devices);
}

void MediaCore::registerCaptureShm(const std::string& deviceId, const std::string& shmName, int width, int height) {
  modules_.captureDevice->registerCaptureBuffer(deviceId, shmName, width, height);
}

void MediaCore::unregisterCaptureShm(const std::string& deviceId) {
  modules_.captureDevice->unregisterCaptureBuffer(deviceId);
}

rpc::Json MediaCore::addBrowserSource(const rpc::Json& payload, std::string& error) {
  const std::string url = payload.getString("url");
  const int width = static_cast<int>(payload.getNumber("width", 1920));
  const int height = static_cast<int>(payload.getNumber("height", 1080));
  const int fps = static_cast<int>(payload.getNumber("fps", 30));
  const std::string id = browserSources_->addSource(url, width, height, fps, error);
  if (id.empty()) {
    return rpc::Json(nullptr);
  }
  return browserSourcesState();
}

rpc::Json MediaCore::removeBrowserSource(const std::string& browserId, std::string& error) {
  if (!browserSources_->removeSource(browserId)) {
    error = "Unknown browser source '" + browserId + "'.";
    return rpc::Json(nullptr);
  }
  return browserSourcesState();
}

rpc::Json MediaCore::reloadBrowserSource(const std::string& browserId, std::string& error) {
  if (!browserSources_->reloadSource(browserId, error)) {
    return rpc::Json(nullptr);
  }
  return browserSourcesState();
}

rpc::Json MediaCore::browserSourcesState() const {
  return browserSourcesJson(browserSources_->telemetry());
}

bool MediaCore::zoomEngineConfigured() const {
  return zoomEngineRuntime_ && zoomEngineRuntime_->configured();
}

bool MediaCore::zoomJoinRequiresMissingEngine() const {
  return !modules_.permitStubZoomSession && !zoomEngineConfigured();
}

std::string MediaCore::recordingEncoderUnavailableReason() const {
  const auto it = modules_.capabilityConstruction.find("program-recording");
  if (it == modules_.capabilityConstruction.end() || it->second.state != "failed-to-construct") {
    return {};
  }
  return "No recording encoder: the Media Foundation encoder did not start on this machine (" +
         it->second.detail + "). Record would report a recording and write no file.";
}

rpc::Json MediaCore::joinZoom(const rpc::Json& payload, const std::function<bool()>& cancelled) {
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    return zoomEngineRuntime_->join(payload, cancelled);
  }

  zoomJoined_ = true;
  ++zoomStubEpoch_;
  ++zoomStubJoinEpoch_;
  const std::string displayName = payload.getString("displayName", zoomDisplayName_);
  if (!displayName.empty()) {
    zoomDisplayName_ = displayName;
  }
  ++zoomSnapshotTick_;
  return zoomSnapshot();
}

rpc::Json MediaCore::leaveZoom() {
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    return zoomEngineRuntime_->leave();
  }

  zoomJoined_ = false;
  ++zoomStubEpoch_;
  ++zoomSnapshotTick_;
  return zoomSnapshot();
}

rpc::Json MediaCore::stopZoomCapture() {
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    return zoomEngineRuntime_->stopCapture();
  }

  // Stub path: capture-off is NOT a leave — the meeting stays joined.
  ++zoomSnapshotTick_;
  return zoomSnapshot();
}

std::string MediaCore::followSpeakerForRoutes(const std::vector<modules::VideoFrame>& videoFrames,
                                              const std::unordered_set<std::string>& boxedGuests) const {
  // #478 R2 + N2, #1387: a follow-speaker route shows the DIRECTED speaker (the
  // director's choice among the shell's sources) while they have a content frame
  // in this tick's gather; otherwise the most recent previously directed guest
  // who is still eligible, still in the meeting and has one; otherwise nobody
  // (the caller renders the layer empty, never a slate). The bus keeps the last
  // picture of every remembered guest (keepAlive, in the render gather), so a
  // held guest whose video stops keeps the spot through their dropout policy.
  // The history is forgotten when the engine's speaker epoch moves (join, leave,
  // Engine off, a new engine process). See core/FollowSpeakerHold.h.
  std::string current;
  std::uint64_t epoch = 0;
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    // L3: the EPOCH first. join() runs off coreMutex; reading the id first could record
    // the previous meeting's speaker under the new meeting's epoch.
    // #1037 R6: both from the tick's pre-read, taken in that order before coreMutex.
    epoch = renderEngineInputs_.speakerEpoch;
    current = renderEngineInputs_.directedSpeakerId;
  } else {
    // N6: the stub's speaker is a constant; never build a whole stub snapshot per tick.
    current = zoomJoined_ ? kStubActiveSpeakerId : "";
    epoch = zoomStubEpoch_;
  }
  followSpeakerHold_.observe(epoch, current);
  const bool engineLive = zoomEngineRuntime_ && zoomEngineRuntime_->configured();
  const auto& roster = renderEngineInputs_.floorRoster;
  const auto hasFrame = [&videoFrames](const std::string& id) {
    return std::any_of(videoFrames.begin(), videoFrames.end(), [&id](const modules::VideoFrame& frame) {
      return frame.participantId == id && frame.hasContent();
    });
  };
  const auto eligible = [&roster, &boxedGuests](const std::string& id) {
    // A guest with their own box in this scene: the follow spot holds the last
    // OTHER speaker (#1387) instead of being refused the person slot (empty).
    if (boxedGuests.count(id) != 0) return false;
    // A fixed host camera can stay warm after the operator excludes it. That frame
    // must never bring the host back through the director's previous-shot fallback.
    // Owner ruling 2026-12-08 (3): a guest removed from the show (no longer a source)
    // leaves the spot now, even though the bus may still hold their picture.
    return !std::any_of(roster.begin(), roster.end(), [&id](const auto& p) {
      return (p.isHost || p.isMe || p.directorExcluded || !p.directorSource) && std::to_string(p.id) == id;
    });
  };
  // A guest is held only while still in the meeting (owner ruling 2026-12-08 (2):
  // a guest who left is replaced at once). An empty pre-read roster is unknown, an
  // SDK gap, not "everyone left" (a real leave of the meeting moves the epoch).
  const auto present = [engineLive, &roster](const std::string& id) {
    if (!engineLive || roster.empty()) return true;
    return std::any_of(roster.begin(), roster.end(),
                       [&id](const auto& p) { return std::to_string(p.id) == id; });
  };
  return followSpeakerHold_.pick(hasFrame, eligible, present);
}

std::string MediaCore::transitionOutgoingSceneId() const {
  const bool fading = takeTransition_.active && takeTransition_.mode != "cut";
  return fading || takeTransition_.waitingForColdMedia ? takeTransition_.outgoingSceneId : std::string{};
}

bool MediaCore::programHasShareRoute() const {
  return std::any_of(sceneRoutes_.begin(), sceneRoutes_.end(),
                     [](const SceneRouteState& route) { return route.mode == "screen-share"; });
}

std::string MediaCore::tallySpeakerId() const {
  // #1037 R7-R9: never build a full roster snapshot under coreMutex for one id.
  if (renderEngineInputs_.engineConfigured) return renderEngineInputs_.directedSpeakerId;
  return zoomSnapshot().getString("activeSpeakerId");
}

rpc::Json MediaCore::zoomSnapshot() const {
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    return zoomEngineRuntime_->snapshot();
  }

  ++zoomSnapshotTick_;
  if (!zoomJoined_) {
    return rpc::Json::Object{
        {"meetingState", "idle"},
        {"readiness", zoomReadinessState()},
        {"evidence", zoomEvidenceState()},
        {"participants", rpc::Json::Array{}},
        {"tick", zoomSnapshotTick_},
    };
  }

  const std::string speaker = !shellActiveSpeakerId_.empty()
      ? shellActiveSpeakerId_
      : std::string(kStubActiveSpeakerId);
  rpc::Json::Array participants = !shellZoomRoster_.isNull() && shellZoomRoster_.isArray() && !shellZoomRoster_.asArray().empty()
      ? shellZoomRoster_.asArray()
      : rpc::Json::Array{
           rpc::Json::Object{
               {"userId", "operator-1"},
               {"displayName", zoomDisplayName_},
               {"role", "Host"},
               {"videoOn", true},
               {"muted", false},
               {"talking", true},
           },
           rpc::Json::Object{
               {"userId", "guest-1"},
               {"displayName", "Guest 1"},
               {"role", "Guest"},
               {"videoOn", true},
               {"muted", false},
               {"talking", false},
           },
       };
  return rpc::Json::Object{
      {"meetingState", "in_meeting"},
      {"activeSpeakerId", speaker},
      {"screenShareParticipantId", shellScreenShareParticipantId_},
      {"caption", ""},
      {"readiness", zoomReadinessState()},
      {"evidence", zoomEvidenceState()},
      {"tick", zoomSnapshotTick_},
      {"participants", std::move(participants)},
  };
}

void MediaCore::setZoomSourceRoster(const rpc::Json& command) {
  const auto* sources = command.get("sources");
  shellZoomRoster_ = sources && sources->isArray() ? *sources : rpc::Json::Array{};
}

void MediaCore::setActiveSpeaker(const rpc::Json& command) {
  shellActiveSpeakerId_ = command.getString("participantId");
}

void MediaCore::setScreenShareSource(const rpc::Json& command) {
  shellScreenShareParticipantId_ = command.getString("participantId");
}

rpc::Json MediaCore::sessionState() const {
  auto capture = std::make_unique<CoreStateCapture>(*this);
  if (snapshotDeferrer_) return snapshotDeferrer_(std::move(capture), SnapshotProjection::Session);
  return capture->assemble(SnapshotProjection::Session);
}

rpc::Json MediaCore::syncZoomMediaSpine(const rpc::Json& payload, double elapsedMs) {
  applyZoomSpineCoreState(payload);
  if (auto engine = syncZoomEngineSpineUnlocked(payload, elapsedMs)) return std::move(*engine);
  return payload.get("captureRefresh") ? rpc::Json(nullptr) : syncStubZoomSpine(payload, elapsedMs);
}

std::optional<rpc::Json> MediaCore::syncZoomEngineSpineUnlocked(const rpc::Json& payload, double elapsedMs) {
  if (!zoomEngineRuntime_ || !zoomEngineRuntime_->configured()) return std::nullopt;
  return zoomEngineRuntime_->syncSpine(payload, elapsedMs);
}

rpc::Json MediaCore::zoomFeedCommandUnlocked(const std::string& type, const rpc::Json& payload) {
  // Dispatched by the controller: these are lock-free RPC requests, not
  // media-core-sync commands (ContractParity scans this file's command branches).
  if (!zoomFeed_) return rpc::Json::Object{{"ok", false}, {"error", "Zoom feed is not available."}};
  return zoomFeed_->command(type, payload);
}

rpc::Json MediaCore::zoomFeedState() const {
  return zoomFeed_ ? zoomFeed_->publishedState() : rpc::Json(rpc::Json::Object{{"status", "off"}});
}

rpc::Json MediaCore::zoomCommsCommandUnlocked(const std::string& type, const rpc::Json& payload) {
  // zoomEngineRuntime_ is created once in the constructor and never reset.
  if (!zoomEngineRuntime_ || !zoomEngineRuntime_->configured())
    return rpc::Json::Object{{"ok", false}, {"error", "No Zoom engine is configured, so Comms is unavailable."}};
  return zoomEngineRuntime_->commsCommand(type, payload);
}

std::optional<rpc::Json> MediaCore::zoomEngineSnapshotUnlocked() const {
  if (!zoomEngineRuntime_ || !zoomEngineRuntime_->configured()) return std::nullopt;
  return zoomEngineRuntime_->snapshot();
}

void MediaCore::applyZoomSpineCoreState(const rpc::Json& payload) {
  if (payload.get("captureRefresh")) return;
  // Deliver the GPU multiview layout on this frequent, reliable channel. The production sync's
  // set-multiview-layout fires only on user actions (and sends an EMPTY layout at startup), so
  // the multiview never gets the live Show Input roster from it. applyMultiviewLayout dedups by
  // content signature, so re-applying every spine tick does NOT churn multiviewSources_ unless
  // the layout actually changed. Done BEFORE the runtime delegate so it works on both the stub
  // and the real-engine paths (the multiview lives in MediaCore, not the Zoom runtime).
  if (const rpc::Json* multiview = payload.get("multiview"); multiview && multiview->isObject()) {
    if (applyMultiviewLayout(*multiview)) {
      ::corevideo::core::nativeVerboseLogf("[multiview] set-multiview-layout received: %zu sources (spine)\n",
                   multiviewSources_.size());
    }
  }

  // Deliver the PREVIEW scene on the same frequent, reliable channel (the production
  // sync's set-preview-scene fires only on user actions). applyPreviewScene dedups by
  // content signature, so re-applying every spine tick does NOT churn preview state
  // unless the scene actually changed. Done BEFORE the runtime delegate so it works on
  // both the stub and the real-engine paths (the preview bus lives in MediaCore).
  if (const rpc::Json* previewScene = payload.get("previewScene"); previewScene && previewScene->isObject()) {
    if (applyPreviewScene(*previewScene)) {
      ::corevideo::core::nativeVerboseLogf("[preview] set-preview-scene received: %d routes (spine)\n", previewRouteCount_);
    }
  }
}

rpc::Json MediaCore::syncStubZoomSpine(const rpc::Json& payload, double elapsedMs) {
  const rpc::Json* participantsNode = payload.get("participants");
  const rpc::Json* subscriptionsNode = payload.get("subscriptions");
  const auto& participants = participantsNode && participantsNode->isArray() ? participantsNode->asArray() : rpc::Json::Array{};
  const auto& requestedSubscriptions = subscriptionsNode && subscriptionsNode->isArray() ? subscriptionsNode->asArray() : rpc::Json::Array{};
  const int frameTick = std::max(1, static_cast<int>(std::floor(elapsedMs / 33.0)));
  const int audioTick = std::max(1, static_cast<int>(std::floor(elapsedMs / 20.0)));

  rpc::Json::Array subscriptions;
  rpc::Json::Array subscriptionWarnings;
  int subscribedVideoFeeds = 0;
  int audioPacketsObserved = 0;
  for (const auto& request : requestedSubscriptions) {
    const std::string participantId = request.getString("participantId");
    const std::string kind = request.getString("kind");
    const std::string purpose = request.getString("purpose");
    const rpc::Json* participant = findParticipant(participants, participantId);
    const std::string rawMediaWarning = rawMediaDisabledWarningFor(payload, kind);
    const rpc::Json* videoOn = participant ? participant->get("videoOn") : nullptr;
    const bool videoOff = participant && (kind == "participant-video" || kind == "screen-share") && videoOn && !videoOn->asBool();
    // #765: "low" only when the SDK reported it; an absent value is unknown, not a resolution claim.
    const bool lowResolution = participant && participant->getString("networkQuality") == "low";
    const std::string warning = !rawMediaWarning.empty()
                                    ? rawMediaWarning
                                    : !participant ? participantId + " is not in the Zoom SDK roster."
                                                   : videoOff ? participant->getString("displayName") + " video is off."
                                                              : lowResolution ? participant->getString("displayName") +
                                                                                    " raw media subscribed below target resolution."
                                                                              : "";
    const bool failed = !participant || !rawMediaWarning.empty() || videoOff;
    const std::string status = failed ? "failed" : lowResolution ? "degraded" : "subscribed";
    const std::string lastResultCode = !participant ? "participant-missing"
                                      : !rawMediaWarning.empty() ? "raw-media-disabled"
                                      : videoOff ? "video-off"
                                      : lowResolution ? "low-resolution"
                                      : "ok";
    const int framesReceived = kind == "participant-audio" || failed ? 0 : frameTick;
    const int audioPacketsReceived = kind == "participant-audio" && !failed ? audioTick : 0;
    if (!failed && kind == "participant-video") {
      ++subscribedVideoFeeds;
    }
    audioPacketsObserved += audioPacketsReceived;
    if (!warning.empty()) {
      subscriptionWarnings.emplace_back(warning);
    }

    rpc::Json::Object subscription{
        {"participantId", participantId},
        {"kind", kind},
        {"purpose", purpose},
        {"priority", request.get("priority") ? *request.get("priority") : rpc::Json(0)},
        {"subscriptionId", kind + ":" + participantId + ":" + purpose},
        {"status", status},
        {"lastResultCode", lastResultCode},
        {"deliveredWidth", framesReceived == 0 ? 0 : kind == "screen-share" ? 1920 : lowResolution ? 640 : 1280},
        {"deliveredHeight", framesReceived == 0 ? 0 : kind == "screen-share" ? 1080 : lowResolution ? 360 : 720},
        {"deliveredFps", framesReceived == 0 ? 0 : kind == "screen-share" ? 30 : lowResolution ? 15 : 30},
        {"framesReceived", framesReceived},
        {"audioPacketsReceived", audioPacketsReceived},
        {"lastFrameAtMs", framesReceived == 0 ? -1.0 : elapsedMs},
        {"lastFrameAgeMs", framesReceived == 0 ? -1.0 : 0.0},
        {"lastFrameId", framesReceived},
        {"frameFresh", framesReceived > 0},
    };
    if (participant) {
      subscription.emplace("displayName", participant->getString("displayName"));
    }
    if (!warning.empty()) {
      subscription.emplace("warning", warning);
    }
    subscriptions.emplace_back(std::move(subscription));
  }

  const rpc::Json* recording = payload.get("recording");
  const bool recordingActive = recording && recording->isObject();
  const std::string sdkVersion = payload.get("readiness") ? payload.get("readiness")->getString("sdkVersion", "unknown") : "unknown";
  const bool blocked = payload.get("blocked") && payload.get("blocked")->asBool();
  const auto payloadWarnings = payload.get("warnings") && payload.get("warnings")->isArray() ? payload.get("warnings")->asArray() : rpc::Json::Array{};

  const rpc::Json::Object recordingSnapshot{
      {"session",
       recordingActive ? rpc::Json(rpc::Json::Object{
                         {"sessionId", "native-zoom-spine-" + std::to_string(static_cast<int>(elapsedMs))},
                         {"active", true},
                         {"status", payloadWarnings.empty() ? "recording" : "warning"},
                         {"targetFolder", recording->getString("targetFolder")},
                         {"filenamePrefix", recording->getString("filenamePrefix")},
                         {"format", recording->getString("format")},
                         {"quality", recording->getString("quality")},
                     })
                     : rpc::Json(nullptr)},
      {"evidence",
       rpc::Json::Object{
           {"programFramesWritten", recordingActive && subscribedVideoFeeds > 0 ? frameTick : 0},
           {"isoFramesWritten", recordingActive ? static_cast<int>((recording->get("isoParticipantIds") ? recording->get("isoParticipantIds")->asArray().size() : 0) * frameTick) : 0},
           {"audioPacketsObserved", audioPacketsObserved},
           {"subscribedVideoFeeds", subscribedVideoFeeds},
       }},
  };

  const auto activeSpeaker = std::find_if(participants.begin(), participants.end(), [](const rpc::Json& participant) {
    const rpc::Json* talking = participant.get("talking");
    return talking && talking->asBool();
  });
  const auto screenShare = std::find_if(participants.begin(), participants.end(), [](const rpc::Json& participant) {
    const rpc::Json* sharing = participant.get("sharingScreen");
    return sharing && sharing->asBool();
  });

  rpc::Json::Object snapshot{
      {"meetingState", blocked ? "error" : "in-meeting"},
      {"sdkVersion", sdkVersion},
      {"participantCount", static_cast<int>(participants.size())},
      {"participants", participants},
      {"subscriptions", subscriptions},
      {"recording", recordingSnapshot},
      {"warnings", uniqueWarnings(payloadWarnings, subscriptionWarnings)},
      {"events", rpc::Json::Array{"Zoom media spine payload accepted by native media core stub.", payload.getString("summary")}},
  };
  if (activeSpeaker != participants.end()) {
    snapshot.emplace("activeSpeakerId", activeSpeaker->getString("sdkUserId"));
  }
  if (screenShare != participants.end()) {
    snapshot.emplace("screenShareParticipantId", screenShare->getString("sdkUserId"));
  }
  return snapshot;
}

std::vector<rpc::Json> MediaCore::drainZoomVideoFrameEvents() {
  // THREAD-SAFE (no core lock required): zoomEngineRuntime_ is created once in the
  // constructor and never reset; drainFrameEvents takes its own mutex and returns
  // empty when nothing is pending (including before configure). This lets a dedicated
  // pump thread drain Zoom frames WITHOUT contending on the core lock â€” the
  // media-core-sync command holds that lock 50-100ms and was starving the drain,
  // causing the Zoom feed to buffer (~360ms) and drop unevenly.
  auto events = zoomEngineRuntime_->drainFrameEvents();
  // Panelist tally (#1426): the same lane as zoom-roster-fact. The atomic keeps
  // the ~8 ms pump off the leaf mutex while nothing moved.
  if (tallyFactPending_.exchange(false, std::memory_order_acq_rel)) {
    std::lock_guard<std::mutex> lock(tallyFactMutex_);
    if (pendingTallyFact_) {
      events.push_back(std::move(*pendingTallyFact_));
      pendingTallyFact_.reset();
    }
  }
  return events;
}

void MediaCore::armPendingTakeTally(const std::string& incomingSceneId) {
  // Command thread, under coreMutex, at the Take's scene load (before sceneId_ moves). Every Take takes
  // what Preview showed: the incoming scene's sources are what Preview last RENDERED for it. When the
  // Preview already re-rendered another scene (a separate sync), the one before it is used.
  std::vector<std::string> sources;
  if (renderedPreviewSources_.sceneId() == incomingSceneId) sources = renderedPreviewSources_.distinctSourceIds();
  else if (tallyCurrentPreviewSceneId_ == incomingSceneId) sources = tallyCurrentPreviewSources_;
  else if (tallyPriorPreviewSceneId_ == incomingSceneId) sources = tallyPriorPreviewSources_;
  pendingTakeTally_.arm(incomingSceneId, std::move(sources));
  tallyPendingArmed_ = true;
}

void MediaCore::stageProgramTallyFactIfMoved() {
  // Render thread, end of tick. The steady-state cost is these compares; the pending Take's work
  // runs only between a Take press and the moment the delivered Program shows the incoming scene.
  const auto programRevision = renderedProgramSources_.revision();
  const auto previewRevision = renderedPreviewSources_.revision();
  bool pendingMoved = tallyPendingArmed_;
  tallyPendingArmed_ = false;
  if (!pendingTakeTally_.empty()) {
    const bool transitionRunning = takeTransition_.active || takeTransition_.waitingForColdMedia;
    pendingMoved = pendingTakeTally_.observe(sceneId_, renderedProgramSources_.sceneId(),
                                             renderedProgramSources_.distinctSourceIds(), transitionRunning) ||
                   pendingMoved;
  }
  if (programRevision == tallyStagedProgramRevision_ && previewRevision == tallyStagedPreviewRevision_ &&
      !pendingMoved)
    return;
  const bool programMoved = programRevision != tallyStagedProgramRevision_;
  tallyStagedProgramRevision_ = programRevision;
  auto previewIds = renderedPreviewSources_.distinctSourceIds();
  if (previewRevision != tallyStagedPreviewRevision_) {
    tallyStagedPreviewRevision_ = previewRevision;
    if (renderedPreviewSources_.sceneId() != tallyCurrentPreviewSceneId_) {
      tallyPriorPreviewSceneId_ = std::move(tallyCurrentPreviewSceneId_);
      tallyPriorPreviewSources_ = std::move(tallyCurrentPreviewSources_);
    }
    tallyCurrentPreviewSceneId_ = renderedPreviewSources_.sceneId();
    tallyCurrentPreviewSources_ = previewIds;
  }
  (void)tallyPreview_.update(renderedPreviewSources_.sceneId(), previewIds, pendingTakeTally_.sources());
  rpc::Json::Array programIds;
  for (auto& id : renderedProgramSources_.distinctSourceIds()) programIds.emplace_back(std::move(id));
  rpc::Json::Array tallyPreviewIds;
  for (const auto& id : tallyPreview_.sources()) tallyPreviewIds.emplace_back(id);
  // Latency span (fix round 2): steady_clock is QueryPerformanceCounter on Windows, the shell's and the probe's
  // clock. deliveredQpcMs is when the Program buffer delivered the frame this attribution follows (only when
  // Program moved and the buffer stamped it); stagedQpcMs is now, the end of the tick that noticed it.
  rpc::Json::Object programBus{{"revision", static_cast<double>(programRevision)},
                               {"sceneId", renderedProgramSources_.sceneId()},
                               {"sources", std::move(programIds)}};
  if (programMoved && lastProgramFrame_.deliveredAt100ns > 0)
    programBus.emplace("deliveredQpcMs", static_cast<double>(lastProgramFrame_.deliveredAt100ns) / 10'000.0);
  const double stagedQpcMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
  rpc::Json fact = rpc::Json::Object{
      {"type", "program-tally-fact"},
      {"coreEpoch", graphicsInstances_.epoch()},
      {"stagedQpcMs", stagedQpcMs},
      {"program", std::move(programBus)},
      // Rendered Preview plus the pending Take's incoming sources, on its own revision.
      {"preview", rpc::Json::Object{{"revision", static_cast<double>(tallyPreview_.revision())},
                                    {"sceneId", tallyPreview_.sceneId()},
                                    {"sources", std::move(tallyPreviewIds)}}}};
  {
    std::lock_guard<std::mutex> lock(tallyFactMutex_);
    pendingTallyFact_ = std::move(fact);  // latest wins: both buses are whole lists
  }
  tallyFactPending_.store(true, std::memory_order_release);
}

std::vector<rpc::Json> MediaCore::drainProgramFramePreviewEvents() {
  auto events = std::move(pendingProgramFramePreviewEvents_);
  pendingProgramFramePreviewEvents_.clear();
  return events;
}

std::vector<rpc::Json> MediaCore::drainProgramSharedTextureEvents() {
  return pendingResourceEvents_.drain(ResourceEventStaging::Kind::Program);
}

std::vector<rpc::Json> MediaCore::drainParticipantSharedTextureEvents() {
  return pendingResourceEvents_.drain(ResourceEventStaging::Kind::Participant);
}

std::vector<rpc::Json> MediaCore::drainMultiviewSharedTextureEvents() {
  return pendingResourceEvents_.drain(ResourceEventStaging::Kind::Multiview);
}

std::vector<rpc::Json> MediaCore::drainPreviewSharedTextureEvents() {
  return pendingResourceEvents_.drain(ResourceEventStaging::Kind::Preview);
}

void MediaCore::enqueueProgramFramePreviewEvent() {
  if (programPreviewPumpActive_) {
    // Only a small, optional preview is retained, never full Program pixels or
    // a GPU resource. Replaceable thumbnails have one pending job.
    if (lastProgramFrame_.preview.bgra.size() > 1024 * 1024) return;
    auto job = std::make_unique<modules::ProgramFrame>();
    job->preview = std::move(lastProgramFrame_.preview);
    job->frameNumber = lastProgramFrame_.frameNumber;
    job->renderPlanId = lastProgramFrame_.renderPlanId;
    job->renderer = lastProgramFrame_.renderer;
    job->health = lastProgramFrame_.health;
    job->layerCount = lastProgramFrame_.layerCount;
    job->programPixelSignature = lastProgramFrame_.programPixelSignature;
    job->renderPlanSignature = lastProgramFrame_.renderPlanSignature;
    job->warnings = lastProgramFrame_.warnings;
    pendingProgramPreviewJob_ = std::move(job);
    return;
  }
  const auto event = modules::programFramePreviewEvent(lastProgramFrame_);
  if (!event.isNull()) {
    pendingProgramFramePreviewEvents_.emplace_back(event);
  }
}

std::unique_ptr<modules::ProgramFrame> MediaCore::drainProgramPreviewJob() {
  return std::move(pendingProgramPreviewJob_);
}
void MediaCore::publishEncodedProgramPreview(rpc::Json preview) {
  { std::lock_guard lock(encodedPreviewMutex_); std::swap(encodedPreview_, preview); }
  // Old encoded bytes retire outside the cache publication mutex.
}

// colour-sample {action: freeze|pick|release, source: "program", x, y, frameNumber, requestId}
// (graphics styles slice 3). Freeze copies the newest Program thumbnail the core
// already reads back (the encoded preview while the preview pump runs, else the
// last frame's preview); pick reads that frozen copy. Outcomes are reported in
// the colourSample node's lastError.
void MediaCore::applyColourSample(const rpc::Json& command) {
  const auto action = command.getString("action");
  std::string error;
  if (action == "freeze") {
    if (command.getString("source", "program") != "program") error = "colour-sample-source-unsupported";
    else {
      int width = 0, height = 0; uint64_t frameNumber = 0; std::vector<uint8_t> bgra;
      {
        std::lock_guard lock(encodedPreviewMutex_);
        if (encodedPreview_.isObject()) {
          width = int(encodedPreview_.getNumber("width", 0)); height = int(encodedPreview_.getNumber("height", 0));
          frameNumber = uint64_t(encodedPreview_.getNumber("frameNumber", 0));
          bgra = modules::base64Decode(encodedPreview_.getString("bgraBase64"));
        }
      }
      if (bgra.empty() && !lastProgramFrame_.preview.bgra.empty()) {
        width = lastProgramFrame_.preview.width; height = lastProgramFrame_.preview.height;
        frameNumber = lastProgramFrame_.frameNumber; bgra = lastProgramFrame_.preview.bgra;
      }
      colourSample_.freeze("program", frameNumber, width, height, std::move(bgra),
          [](const uint8_t* data, size_t size) { return modules::base64Encode(data, size); }, error);
    }
  } else if (action == "pick") {
    const auto requestId = command.getString("requestId");
    if (requestId.empty() || requestId.size() > 64) error = "colour-sample-request-id";
    else colourSample_.pick(command.getNumber("x", -1), command.getNumber("y", -1),
        uint64_t(command.getNumber("frameNumber", -1)), requestId, error);
  } else if (action == "release") {
    colourSample_.release();
  } else error = "colour-sample-action";
  if (!error.empty() && (error == "colour-sample-source-unsupported" || error == "colour-sample-action" || error == "colour-sample-request-id"))
    colourSample_.refuse(error);
  // Only a malformed command is a protocol failure; an empty Program or a changed frame is an
  // ordinary outcome the shell reads from colourSample.lastError.
  if (error == "colour-sample-action" || error == "colour-sample-request-id") commandProtocolFailures_.push_back(error);
}

void MediaCore::enqueueProgramSharedTextureEvent() {
  // Stable texture pixels update on the delivery thread. Emit only structural
  // changes, not a JSON message for every frame.
  const auto& texture = lastProgramFrame_.sharedTexture;
  if (!ResourceEventStaging::valid(texture)) return;
  const auto identity = texture.sharedHandleHex + ":" + std::to_string(texture.iosurfaceId) +
      ":" + std::to_string(texture.width) + ":" + std::to_string(texture.height);
  if (identity == lastProgramTextureIdentity_) return;
  if (pendingResourceEvents_.admit(ResourceEventStaging::Kind::Program,
      ResourceEventStaging::bound(texture), [&] { return modules::programSharedTextureEvent(lastProgramFrame_); }))
    lastProgramTextureIdentity_ = identity;
}

void MediaCore::enqueueParticipantSharedTextureEvents() {
  for (const auto& texture : lastProgramFrame_.participantSharedTextures) {
    if (texture.participantId.empty() || texture.sharedHandleHex.empty() || texture.width <= 0 || texture.height <= 0) continue;
    pendingResourceEvents_.admit(ResourceEventStaging::Kind::Participant,
        ResourceEventStaging::bound(texture), [&] {
          modules::ProgramFrame frame; frame.frameNumber = lastProgramFrame_.frameNumber;
          frame.participantSharedTextures.push_back(texture);
          auto events = modules::participantSharedTextureEvents(frame);
          return std::move(events.front());
        });
  }
}

void MediaCore::enqueueMultiviewSharedTextureEvent() {
  if (!ResourceEventStaging::valid(lastProgramFrame_.multiviewSharedTexture)) return;
  // Include the speaker flag: the Sources inspector uses this metadata for its
  // talking border. The event still emits only when a tile fact changes.
  uint32_t signature = 2166136261u;
  auto mix = [&signature](const std::string& value) {
    for (const unsigned char ch : value) {
      signature ^= ch;
      signature *= 16777619u;
    }
    signature ^= 0xffu;
    signature *= 16777619u;
  };
  auto mixInt = [&signature](int value) {
    for (int shift = 0; shift < 32; shift += 8) {
      signature ^= static_cast<uint8_t>((static_cast<uint32_t>(value) >> shift) & 0xffu);
      signature *= 16777619u;
    }
  };
  mix(lastProgramFrame_.multiviewSharedTexture.sharedHandleHex);
  mixInt(lastProgramFrame_.multiviewWidth);
  mixInt(lastProgramFrame_.multiviewHeight);
  for (const auto& tile : lastProgramFrame_.multiviewTiles) {
    mix(tile.sourceId);
    mix(tile.participantId);
    mix(tile.label);
    mix(tile.role);
    // Tally is a low-frequency user action (a source taken to program/preview),
    // not frame-rate churn, so include it so the overlay re-renders the tally.
    mix(tile.tally);
    mixInt(tile.activeSpeaker ? 1 : 0);
    mixInt(tile.slot);
    mixInt(static_cast<int>(std::lround(tile.x * 10000.f)));
    mixInt(static_cast<int>(std::lround(tile.y * 10000.f)));
    mixInt(static_cast<int>(std::lround(tile.w * 10000.f)));
    mixInt(static_cast<int>(std::lround(tile.h * 10000.f)));
  }
  if (signature == 0u) {
    signature = 1u;
  }
  if (multiviewStructureEmitted_ && signature == lastMultiviewStructureSignature_) {
    return;
  }
  if (pendingResourceEvents_.admit(ResourceEventStaging::Kind::Multiview,
      ResourceEventStaging::bound(lastProgramFrame_.multiviewSharedTexture, &lastProgramFrame_.multiviewTiles),
      [&] { return modules::multiviewSharedTextureEvent(lastProgramFrame_); })) {
    lastMultiviewStructureSignature_ = signature;
    multiviewStructureEmitted_ = true;
  }
}

void MediaCore::enqueuePreviewSharedTextureEvent() {
  const auto& texture = lastProgramFrame_.previewSharedTexture;
  if (!ResourceEventStaging::valid(texture)) return;
  // Emit only on structural change (handle/dims) or cold start â€” the live pixels
  // flow through the stable keyed-mutex texture, presented continuously by the
  // host, so a per-frame event would only flood the pipe (see the program event).
  uint32_t signature = 2166136261u;
  auto mix = [&signature](const std::string& value) {
    for (const unsigned char ch : value) {
      signature ^= ch;
      signature *= 16777619u;
    }
    signature ^= 0xffu;
    signature *= 16777619u;
  };
  auto mixInt = [&signature](uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
      signature ^= static_cast<uint8_t>((value >> shift) & 0xffu);
      signature *= 16777619u;
    }
  };
  mix(texture.sharedHandleHex);
  mixInt(texture.iosurfaceId);
  mixInt(texture.width);
  mixInt(texture.height);
  if (signature == 0u) {
    signature = 1u;
  }
  if (previewStructureEmitted_ && signature == lastPreviewStructureSignature_) {
    return;
  }
  if (pendingResourceEvents_.admit(ResourceEventStaging::Kind::Preview,
      ResourceEventStaging::bound(lastProgramFrame_.previewSharedTexture),
      [&] { return modules::previewSharedTextureEvent(lastProgramFrame_); })) {
    lastPreviewStructureSignature_ = signature;
    previewStructureEmitted_ = true;
  }
}

rpc::Json MediaCore::applyCommands(const rpc::Json::Array& commands, double elapsedMs) {
  commandProtocolFailures_.clear();
  const auto frameNumberBefore = lastProgramFrame_.frameNumber;
  const auto tCmd0 = std::chrono::steady_clock::now();
  if (!handleGuardedLayoutBatch(commands)) for (const auto& command : commands) {
    const auto ci0 = std::chrono::steady_clock::now();
    applyCommandMutation(command);
    ++appliedControlRevision_;
    const auto cms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ci0).count();
    if (cms >= 10) {
      ::corevideo::core::nativeLogf("[cmd] '%s' %lldms\n", command.getString("type").c_str(),
                   static_cast<long long>(cms));
    }
  }
  const auto tCmd1 = std::chrono::steady_clock::now();

  // Live workers own media cadence. Commands publish their applied state now;
  // rendered frame evidence changes on the next display tick. Rendering here
  // duplicates GPU work under coreMutex and advances animations between ticks.
  // Preserve synthetic elapsed-time stepping for direct callers without workers.
  int additionalTicks = 0;
  if (!audioWorkerActive_) {
    const int targetTicks = elapsedMs > 0.0 ? std::max(1, static_cast<int>(std::floor(elapsedMs / 33.0))) : 1;
    const auto ticksAlreadyRendered = static_cast<int>(lastProgramFrame_.frameNumber - frameNumberBefore);
    additionalTicks = elapsedMs > 0.0 ? std::max(0, targetTicks - ticksAlreadyRendered) : 1;
  }
  for (int tick = 0; tick < additionalTicks; ++tick) {
    renderSyntheticTick();
  }
  const auto tRender = std::chrono::steady_clock::now();
  auto state = sessionState();
  const auto tState = std::chrono::steady_clock::now();

  const auto cmdMs = std::chrono::duration_cast<std::chrono::milliseconds>(tCmd1 - tCmd0).count();
  const auto renderMs = std::chrono::duration_cast<std::chrono::milliseconds>(tRender - tCmd1).count();
  const auto stateMs = std::chrono::duration_cast<std::chrono::milliseconds>(tState - tRender).count();
  if (cmdMs + renderMs + stateMs >= 30) {
    ::corevideo::core::nativeLogf("[applyCommands] %zu cmds=%lldms render(%dticks)=%lldms snapshot=%lldms\n",
                 commands.size(), static_cast<long long>(cmdMs), additionalTicks,
                 static_cast<long long>(renderMs), static_cast<long long>(stateMs));
  }
  return state;
}

rpc::Json MediaCore::applyCommand(const rpc::Json& command) {
  commandProtocolFailures_.clear();
  if (!handleGuardedLayoutBatch({command})) {
    applyCommandMutation(command);
    ++appliedControlRevision_;
  }
  return sessionState();
}

bool MediaCore::configureSourcePreviewDemand(const rpc::Json& command) {
  const auto* enabled = command.get("enabled");
  if (!enabled || !enabled->isBool()) return false;
  sourcePreviewDemand_.set(enabled->asBool());
  return true;
}

bool MediaCore::configureGraphicsKeyPreviewDemand(const rpc::Json& command, int64_t* grantedMs) {
  const auto* lease = command.get("leaseMs");
  if (!lease || !lease->isNumber()) return false;
  const double requested = lease->asNumber();
  if (!std::isfinite(requested) || requested < 0) return false;
  const auto ms = requested >= static_cast<double>(modules::GraphicsKeyPreviewLease::kMaxLeaseMs)
      ? modules::GraphicsKeyPreviewLease::kMaxLeaseMs : static_cast<int64_t>(requested);
  graphicsKeyPreviewLease_.renew(ms);
  if (grantedMs) *grantedMs = ms;
  return true;
}

const char* MediaCore::graphicsKeyPreviewStateName() const {
  if (!modules_.compositor || !modules_.compositor->supportsGraphicsKeyPreview()) return "unsupported";
  if (!graphicsKeyPreviewLease_.active()) return "off";
  return ResourceEventStaging::valid(graphicsKeyPreviewTexture_) ? "live" : "starting";
}

// Same path as the source preview shared textures (ResourceEventStaging), and
// like the Preview event only on structural change: the pixels flow through
// the stable keyed-mutex texture. A new exporter is a new epoch.
void MediaCore::enqueueGraphicsKeyPreviewSharedTextureEvent() {
  const auto& texture = graphicsKeyPreviewTexture_;
  if (!ResourceEventStaging::valid(texture)) return;
  const auto identity = texture.sharedHandleHex + ":" + std::to_string(texture.width) + ":" +
      std::to_string(texture.height) + ":" + std::to_string(graphicsKeyPreviewEpoch_);
  if (identity == graphicsKeyPreviewEmittedIdentity_) return;
  if (pendingResourceEvents_.admit(ResourceEventStaging::Kind::GraphicsKeyPreview, ResourceEventStaging::bound(texture), [&] {
        return rpc::Json(rpc::Json::Object{
            {"type", "graphics-key-preview-shared-texture"},  // == kGraphicsKeyPreviewSharedTextureFact
            {"sharedHandleHex", texture.sharedHandleHex},
            {"width", texture.width},
            {"height", texture.height},
            {"format", texture.format.empty() ? "B8G8R8A8_UNORM" : texture.format},
            {"frameNumber", static_cast<double>(texture.frameNumber)},
            {"epoch", static_cast<double>(graphicsKeyPreviewEpoch_)},
        });
      }))
    graphicsKeyPreviewEmittedIdentity_ = identity;
}

size_t MediaCore::promoteGradePreviews() {
  const auto now = GradePreviewController::Clock::now();
  gradePreviews_.observe(*modules_.compositor, now);
  if (!gradePreviews_.waiting()) return 0;
  const auto admitted = gradePreviews_.promote(now,
      [this](const rpc::Json& draft, bool& busy) { return graphicsInstances_.authoringPreview(draft, &busy); });
  if (admitted) gradePreviews_.submitAuthored(*modules_.compositor, now);
  return admitted;
}

bool MediaCore::configureGradePreview(const rpc::Json& command, bool* overloaded) {
  if (overloaded) *overloaded = false;
  if (command.get("renewOnly") && command.get("renewOnly")->asBool()) return gradePreviews_.renew(command);
  const auto* grade = command.get("grade");
  if (grade) if (const auto* advanced = grade->get("advanced")) {
    std::shared_ptr<const modules::AdvancedGradeDocument> validated;
    if (!modules::readAdvancedGrade(*advanced, validated)) return false;
  }
  const auto refusedBefore = gradePreviews_.eventsRefused();
  const auto admittedBefore = gradePreviews_.admittedCount();
  bool draftBusy = false;
  const bool accepted = gradePreviews_.configure(command, grade ? readColorGrade(*grade) : modules::CompositorColorGrade{},
      modules_.compositor->supportsGradePreview(), GradePreviewController::Clock::now(),
      [this, &draftBusy](const rpc::Json& draft) { return graphicsInstances_.authoringPreview(draft, &draftBusy); });
  if (overloaded) *overloaded = !accepted && (draftBusy || gradePreviews_.eventsRefused() != refusedBefore);
  // A newly admitted authored revision goes to the worker now, not at the next tick.
  if (accepted && gradePreviews_.admittedCount() != admittedBefore)
    gradePreviews_.submitAuthored(*modules_.compositor, GradePreviewController::Clock::now());
  return accepted;
}
rpc::Json MediaCore::applySourceGrade(const rpc::Json& command) {
  if(modules_.compositor->rendererName()=="software") return rpc::Json::Object{{"accepted",false},{"reason","native-source-grade-not-built"}};
  const auto* grade=command.get("grade"); if(!grade || !grade->isObject()) return rpc::Json::Object{{"accepted",false},{"reason","missing-grade"}};
  for(const char* axis:{"exposure","contrast","saturation","temperature"}) if(const auto* value=grade->get(axis)) {
    if(!value->isNumber() || !std::isfinite(value->asNumber()) || std::abs(value->asNumber())>100) return rpc::Json::Object{{"accepted",false},{"reason","invalid-basic-grade"}};
  }
  const auto look=grade->getString("lut","none");
  if(look!="none" && look!="neutral" && look!="warm-film" && look!="cool-broadcast" && look!="punch") return rpc::Json::Object{{"accepted",false},{"reason","unsupported-look"}};
  if(const auto* advanced=grade->get("advanced")) {std::shared_ptr<const modules::AdvancedGradeDocument> doc;
    if(!modules::readAdvancedGrade(*advanced,doc)) return rpc::Json::Object{{"accepted",false},{"reason","invalid-advanced-grade"}};}
  return sourceGrades_.apply(command,readColorGrade(*grade));
}

rpc::Json MediaCore::querySourceGrade(const std::string& sourceId) const {
  const auto q = sourceGrades_.query(sourceId);
  return rpc::Json::Object{{"present", q.present}, {"sourceEpoch", double(q.sourceEpoch)}, {"revision", double(q.revision)}};
}

void MediaCore::applyCommandMutation(const rpc::Json& command) {
  // Validate every nested grade before mutating any part of a scene/batch entry.
  const auto validate = [&](const auto& self, const rpc::Json& node) -> bool {
    if (node.isArray()) { for (const auto& child : node.asArray()) if (!self(self, child)) return false; }
    if (node.isObject()) for (const auto& item : node.asObject()) {
      if (item.first == "advanced") {
        std::shared_ptr<const modules::AdvancedGradeDocument> parsed;
        if (!modules::readAdvancedGrade(item.second, parsed)) return false;
      } else if (!self(self, item.second)) return false;
    }
    return true;
  };
  if (!validate(validate, command)) { commandProtocolFailures_.push_back("invalid-advanced-grade"); return; }
  const std::string type = command.getString("type");
  if (type.rfind("graphics-", 0) == 0) {
    if (!modules_.compositor->supportsGraphicsInstances()) {
      commandProtocolFailures_.push_back("graphics-instance-backend-not-built");
    } else if (!graphicsInstances_.apply(command)) commandProtocolFailures_.push_back("graphics-request-refused");
  } else if (type == "program-blackout") {
    if (const auto* enabled = command.get("enabled"); enabled && enabled->isBool())
      programBlackout_.set(enabled->asBool(), command.getNumber("durationMs", 300));
  } else if (type == "begin-take-transition") {
    beginTakeTransition(command);
  } else if (type == "load-scene-graph") {
    loadSceneGraph(command);
  } else if (type == "set-preview-scene") {
    applyPreviewScene(command);
  } else if (type == "set-bars-tone") {
    setBarsTone(command);
  } else if (type == "set-overlay-asset") {
    setOverlayAsset(command);
  } else if (type == "set-color-grade") {
    setColorGrade(command);
  } else if (type == "colour-sample") {
    applyColourSample(command);
  } else if (type == "set-source-preview-demand") {
    if (!configureSourcePreviewDemand(command)) commandProtocolFailures_.push_back("invalid-source-preview-demand");
  } else if (type == "set-graphics-key-preview-demand") {
    if (!configureGraphicsKeyPreviewDemand(command)) commandProtocolFailures_.push_back("invalid-graphics-key-preview-demand");
  } else if (type == "set-zoom-thumbnail-demand") {
    const auto* enabled = command.get("enabled");
    if (enabled && enabled->isBool()) zoomEngineRuntime_->setThumbnailDemand(enabled->asBool());
    else commandProtocolFailures_.push_back("invalid-zoom-thumbnail-demand");
  } else if (type == "set-grade-preview") {
    bool overloaded = false;
    if (!configureGradePreview(command, &overloaded))
      commandProtocolFailures_.push_back(overloaded ? "grade-preview-overloaded" : "invalid-grade-preview");
  } else if (type == "set-source-policy") {
    setSourcePolicy(command);
  } else if (type == "set-output-profile") {
    setOutputProfile(command);
  } else if (type == "start-program-output") {
    startProgramOutput(command);
  } else if (type == "prepare-encoder-session") {
    prepareEncoderSession(command);
  } else if (type == "start-encoder-session") {
    startEncoderSession(command);
  } else if (type == "stop-encoder-session") {
    stopEncoderSession(command);
  } else if (type == "fail-output-sender") {
    failOutputSender(command);
  } else if (type == "recover-output-sender") {
    recoverOutputSender(command);
  } else if (type == "set-recording-targets") {
    setRecordingTargets(command);
  } else if (type == "start-recording-session") {
    startRecordingSession(command);
  } else if (type == "stop-recording-session") {
    stopRecordingSession(command);
  } else if (type == "fail-recording-session") {
    failRecordingSession(command);
  } else if (type == "recover-recording-session") {
    recoverRecordingSession(command);
  } else if (type == "sync-participant-audio-mix") {
    syncParticipantAudioMix(command);
  } else if (type == "sync-virtual-camera") {
    syncVirtualCamera(command);
  } else if (type == "set-audio-return-output") {
    setAudioReturnOutput(command);
  } else if (type == "sync-audio-monitor") {
    // Legacy full sync initializes a fresh core. After the first revisioned
    // monitor edit, it must not overwrite the accepted state on a later batch.
    if (audioMonitorControlRevision_ == 0) syncAudioMonitor(command);
  } else if (type == "set-audio-monitor-control") {
    setAudioMonitorControl(command);
  } else if (type == "scan-vst-plugins") {
    startPluginHostScan();
  } else if (type == "open-vst-editor") {
    openVstPluginEditor(command);
  } else if (type == "set-vst-param") {
    setVstInsertParam(command);
  } else if (type == "set-vst-state") {
    setVstInsertState(command);
  } else if (type == "sync-audio-routing-matrix") {
    syncAudioRoutingMatrix(command);
  } else if (type == "set-audio-route-control") {
    setAudioRouteControl(command);
  } else if (type == "sync-capture-audio-sources") {
    syncCaptureAudioSources(command);
  } else if (type == "push-caption-cue") {
    pushCaptionCue(command);
  } else if (type == "set-caption-enabled") {
    setCaptionEnabled(command);
  } else if (type == "set-brand-kit") {
    setBrandKit(command);
  } else if (type == "set-media-playback") {
    setMediaPlayback(command);
  } else if (type == "set-media-transport") {
    setMediaTransport(command);
  } else if (type == "set-multiview-layout") {
    setMultiviewLayout(command);
    ::corevideo::core::nativeVerboseLogf("[multiview] set-multiview-layout received: %zu sources\n",
                 multiviewSources_.size());
  } else if (type == "configure-multiviewer") {
    configureMultiviewer(command);
  } else if (type == "configure-srt-ingest-sources") {
    configureSrtIngestSources(command);
  } else if (type == "configure-rtmp-ingest-sources") {
    configureRtmpIngestSources(command);
  } else if (type == "browser-add") {
    std::string error;
    (void)addBrowserSource(command, error);
    if (!error.empty()) {
      ::corevideo::core::nativeLogf("[browser] browser-add REJECTED: %s\n", error.c_str());
    }
  } else if (type == "browser-remove") {
    std::string error;
    (void)removeBrowserSource(command.getString("browserId"), error);
    if (!error.empty()) {
      ::corevideo::core::nativeLogf("[browser] browser-remove REJECTED: %s\n", error.c_str());
    }
  } else if (type == "browser-reload") {
    std::string error;
    (void)reloadBrowserSource(command.getString("browserId"), error);
    if (!error.empty()) {
      ::corevideo::core::nativeLogf("[browser] browser-reload REJECTED: %s\n", error.c_str());
    }
#if COREVIDEO_STUB
  } else if (type == "simulate-breakout-room-change") {
    simulateBreakoutRoomChange(command);
#endif
  } else if (type == "set-zoom-source-roster") {
    setZoomSourceRoster(command);
  } else if (type == "set-active-speaker") {
    setActiveSpeaker(command);
  } else if (type == "set-screen-share-source") {
    setScreenShareSource(command);
  } else if (type == "set-director-policy") {
    if (!DirectorPolicy::read(command, directorPolicy_)) {
      commandProtocolFailures_.push_back("set-director-policy: invalid policy");
      return;
    }
  } else if (type == "recommend-auto-production") {
    // Pure query: the recommendation is derived from current state and surfaced
    // in the snapshot (see autoProductionState()), so there is nothing to mutate.
  } else if (type == "set-verbose-diagnostics") {
    const bool enabled = command.get("enabled") && command.get("enabled")->asBool();
    ::corevideo::core::setNativeVerboseLoggingEnabled(enabled);
    ::corevideo::core::nativeLogf("[diagnostics] verbose logging %s by operator\n",
                                 enabled ? "enabled" : "disabled");
  } else {
    commandProtocolFailures_.push_back(type.empty() ? "(missing type)" : type);
    ::corevideo::core::nativeLogf("[cmd] rejected unknown command '%s'\n", type.c_str());
    return;
  }
  publishProgramOutputConfiguration();
}

namespace {
int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

void updateAtomicMaximum(std::atomic<int64_t>& destination, int64_t value) {
  auto current = destination.load(std::memory_order_relaxed);
  while (current < value &&
         !destination.compare_exchange_weak(current, value, std::memory_order_relaxed)) {}
}
}  // namespace

int64_t MediaCore::coldHoldNowNs() const {
  return coldHoldClockForTest_ ? coldHoldClockForTest_() : steadyNowNs();
}

void MediaCore::warmUpRenderUnlocked() {
  if (modules_.compositor) modules_.compositor->warmUp();
}

void MediaCore::reportRenderWorkerStarted() {
  renderWorkerGeneration_.fetch_add(1, std::memory_order_relaxed);
  renderWorkerLastProgressNs_.store(0, std::memory_order_relaxed);
}

void MediaCore::reportRenderWorkerProgress(int64_t completedSlots, int64_t skippedSlots,
                                           int64_t deadlineMisses, int64_t maximumLatenessNs,
                                           int64_t lockWaitNs, int64_t workNs, int64_t drainNs) {
  renderWorkerCompletedSlots_.store(completedSlots, std::memory_order_relaxed);
  renderWorkerSkippedSlots_.store(skippedSlots, std::memory_order_relaxed);
  // Keep the worker's CPU-completion misses distinct from the legacy aggregate,
  // which also includes explicitly skipped slots reported after cadence advance.
  // Overwriting the aggregate here would make a cumulative loss counter go down.
  renderWorkerDeadlineMisses_.store(deadlineMisses, std::memory_order_relaxed);
  updateAtomicMaximum(renderWorkerMaximumLatenessNs_, maximumLatenessNs);
  renderWorkerLockWaitTotalNs_.fetch_add((std::max)(int64_t{0}, lockWaitNs), std::memory_order_relaxed);
  renderWorkerWorkTotalNs_.fetch_add((std::max)(int64_t{0}, workNs), std::memory_order_relaxed);
  renderWorkDistribution_.record(workNs);
  renderWorkerDrainTotalNs_.fetch_add((std::max)(int64_t{0}, drainNs), std::memory_order_relaxed);
  updateAtomicMaximum(renderWorkerLockWaitMaximumNs_, lockWaitNs);
  updateAtomicMaximum(renderWorkerWorkMaximumNs_, workNs);
  updateAtomicMaximum(renderWorkerDrainMaximumNs_, drainNs);
  renderWorkerLastProgressNs_.store(steadyNowNs(), std::memory_order_release);
}

void MediaCore::reportRenderTickTiming(int64_t tickNs, int64_t deadlineMisses) {
  renderTimingWindow_.record(steadyNowNs(), tickNs, deadlineMisses);
}

void MediaCore::reportAudioWorkerStarted() {
  audioWorkerGeneration_.fetch_add(1, std::memory_order_relaxed);
  audioWorkerLastProgressNs_.store(0, std::memory_order_relaxed);
}

void MediaCore::reportAudioWorkerProgress(int64_t workNs) {
  audioWorkerCompletedTicks_.fetch_add(1, std::memory_order_relaxed);
  audioWorkerWorkTotalNs_.fetch_add((std::max)(int64_t{0}, workNs), std::memory_order_relaxed);
  updateAtomicMaximum(audioWorkerWorkMaximumNs_, workNs);
  audioWorkerLastProgressNs_.store(steadyNowNs(), std::memory_order_release);
}

void MediaCore::reportAudioWorkerReanchor(int64_t discardedTimelineNs) {
  audioWorkerReanchors_.fetch_add(1, std::memory_order_relaxed);
  audioWorkerDiscardedTimelineNs_.fetch_add(
      (std::max)(int64_t{0}, discardedTimelineNs), std::memory_order_relaxed);
}

void MediaCore::reportVideoOutputWorkerStarted() {
  videoOutputWorkerGeneration_.fetch_add(1, std::memory_order_relaxed);
  videoOutputWorkerLastProgressNs_.store(0, std::memory_order_relaxed);
}

void MediaCore::reportVideoOutputWorkerProgress(int64_t workNs) {
  videoOutputWorkerCompletedTicks_.fetch_add(1, std::memory_order_relaxed);
  videoOutputWorkerWorkTotalNs_.fetch_add((std::max)(int64_t{0}, workNs), std::memory_order_relaxed);
  updateAtomicMaximum(videoOutputWorkerWorkMaximumNs_, workNs);
  videoOutputWorkerLastProgressNs_.store(steadyNowNs(), std::memory_order_release);
}

void MediaCore::beginTakeTransition(const rpc::Json& command) {
  TakeTransitionState next;
  next.operationId = command.getString("operationId");
  next.revision = static_cast<int64_t>(command.getNumber("revision", 0.0));
  next.mode = command.getString("mode", "cut");
  if (next.mode != "fade" && next.mode != "dip" && next.mode != "wipe" && next.mode != "smart-move") {
    next.mode = "cut";
  }
  next.durationMs = (std::max)(0.0, (std::min)(5000.0, command.getNumber("durationMs", 300.0)));
  next.direction = command.getString("direction", "left-to-right");
  next.dipColor = command.getString("dipColor", "#000000");
  // A Smart move that has not drawn its first moving frame (cold hold, Clear,
  // or not rendered yet) still shows its outgoing look on Program.
  const bool smartMoveOutgoingOnAir = smartMoveComposing() && !takeTransition_.smartMoveLogged;
  if (takeTransition_.waitingForColdMedia || smartMoveOutgoingOnAir) {
    // A second Take during warmup, or during a Smart move's Clear, starts from
    // what is still on air, not the first incoming scene that has never
    // reached Program (spec 5.5).
    next.outgoingSceneId = takeTransition_.outgoingSceneId;
    next.outgoingRoutes = takeTransition_.outgoingRoutes;
    next.outgoingBackground = takeTransition_.outgoingBackground;
    next.outgoingTiles = takeTransition_.outgoingTiles;
    next.outgoingColorGrade = takeTransition_.outgoingColorGrade;
    next.outgoingOverlays = takeTransition_.outgoingOverlays;
    next.outgoingCaptionEnabled = takeTransition_.outgoingCaptionEnabled;
    next.outgoingCaptionText = takeTransition_.outgoingCaptionText;
    next.outgoingCaptionSpeaker = takeTransition_.outgoingCaptionSpeaker;
    next.outgoingWasHeld = true;
    // The hold and Clear draw the outgoing look at smartMoveFrom (placeAt),
    // so those boxes are what Program shows: a Smart move re-Take keeps them.
    if (next.mode == "smart-move") next.smartMoveFrom = takeTransition_.smartMoveFrom;
  } else {
    // A Smart move re-Take mid-move starts from the boxes Program last drew,
    // not from the scene's settled boxes (spec 5.5). The old Take's leavers
    // (take-out:) are dropped; only what persists is carried.
    if (next.mode == "smart-move" && smartMoveComposing()) next.smartMoveFrom = smartMoveDrawnBoxes();
    next.outgoingSceneId = sceneId_;
    next.outgoingRoutes = sceneRoutes_;
    next.outgoingBackground = sceneBackground_;
    next.outgoingTiles = tilesLayer_;
    next.outgoingColorGrade = colorGrade_;
    next.outgoingOverlays = overlayAssets_;
    next.outgoingCaptionEnabled = captionEnabled_;
    next.outgoingCaptionText = captionText_;
    next.outgoingCaptionSpeaker = captionSpeaker_;
  }
  next.pendingSceneLoad = true;
  next.active = next.mode != "cut" && next.durationMs > 0.0;
  // Cued graphics ride the Take: ready, opted-in cues go to Program and leave
  // Preview, so the operator's Preview is the truth of the next Take. They go
  // at the cut that puts this Take's scene on air (Task 6): the scene load
  // promotes them when nothing is cold (no added delay), a cold hold's release
  // otherwise, so a rider never draws over the held outgoing shot. A guarded
  // layout Take commits its own riders (commitLayoutTake).
  next.promoteRidersAtCut = !committingLayoutTake_;
  takeTransition_ = std::move(next);
  // Smart move (#1421): the incoming look's tie entries and this Take's
  // graphics wait, undrawn, for the move to settle. Any other Take opens the
  // gate at once, so an entrance held by an earlier Smart move is never
  // stranded (a re-Take, a Cut). A Smart move re-Take keeps entrances already
  // held; the new cut re-judges them and the new Settle releases them.
  if (takeHoldsEntrances(command)) {
    graphicsInstances_.holdEntrances();
    smartMoveGateHeldMs_ = 0.0;
  } else {
    graphicsInstances_.releaseEntrances();
  }
}

std::map<std::string, modules::CompositorLayerRect> MediaCore::smartMoveDrawnBoxes() const {
  // lastRenderPlan_ is cached only while Program has a wall; its id names the
  // Take that built it, so a plan from before this Take is never read.
  const std::string planPrefix =
      "take:" + takeTransition_.operationId + ":" + std::to_string(takeTransition_.revision) + ":";
  if (!tilesLayer_.present || lastRenderPlan_.renderPlanId.compare(0, planPrefix.size(), planPrefix) != 0) {
    return {};
  }
  return compositor::smart_move::drawnBoxes(lastRenderPlan_.layers);
}

bool MediaCore::takeHoldsEntrances(const rpc::Json& command) {
  // The same mode and clock rules as beginTakeTransition: a zero-length Smart
  // move never runs, so it never settles, so it never holds.
  return command.getString("mode", "cut") == "smart-move" &&
         (std::min)(5000.0, command.getNumber("durationMs", 300.0)) > 0.0;
}

void MediaCore::armSmartMoveClear() {
  if (!smartMoveComposing() || takeTransition_.waitingForColdMedia) return;
  const double exits = graphicsInstances_.exitRemainingMs();
  takeTransition_.clearRemainingMs = (std::min)(kSmartMoveMaxClearMs, exits);
  // The watchdog counts from the cut: Clear, the move and one settle frame.
  smartMoveGateHeldMs_ = 0.0;
  if (exits > kSmartMoveMaxClearMs) {
    smartMoveGateLines_.push_back("[take-smart-move] clear cap " +
        std::to_string(static_cast<int>(kSmartMoveMaxClearMs)) + " ms op=" + takeTransition_.operationId +
        " exitMs=" + std::to_string(static_cast<int>(std::lround(exits))) + "\n");
    if (smartMoveGateLines_.size() > 16) smartMoveGateLines_.erase(smartMoveGateLines_.begin());
    ::corevideo::core::nativeLogf("%s", smartMoveGateLines_.back().c_str());
  }
}

void MediaCore::promoteTakeRidersIfDue() {
  if (!takeTransition_.promoteRidersAtCut || takeTransition_.waitingForColdMedia) return;
  takeTransition_.promoteRidersAtCut = false;
  graphicsInstances_.promoteCuedForTake();
}

void MediaCore::publishProgramOutputConfiguration() {
  auto config = std::make_shared<ProgramOutputConfiguration>();
  config->destinations = outputDestinations_;
  config->settings = outputDestinationSettings_;
  config->expectsAudio = !audioRoutingSends_.empty();
  std::atomic_store_explicit(
      &programOutputConfiguration_,
      std::shared_ptr<const ProgramOutputConfiguration>(std::move(config)),
      std::memory_order_release);
}

DirectorSignals MediaCore::deriveDirectorSignals() const {
  // Derive the richer director signal bundle from the core's current state. This
  // mirrors the pure summarizers in src/engine/directorSignals.ts: we treat the
  // participants whose video is on as the "live" feeds the director reasons over,
  // and derive conversational dynamics, engagement, and feed-health roll-ups from
  // the same roster the renderer would.
  DirectorSignals signals;

  const auto capture = zoomSnapshot();
  const rpc::Json* participants = capture.get("participants");
  if (!participants || !participants->isArray()) {
    return signals;
  }

  int liveCount = 0;
  int degradedCount = 0;
  int activeContributorCount = 0;
  int talkingCount = 0;
  std::string lastTalkingId;

  for (const auto& participant : participants->asArray()) {
    if (!participant.isObject()) {
      continue;
    }
    const bool videoOn = participant.get("videoOn") && participant.get("videoOn")->asBool();
    const bool muted = participant.get("muted") && participant.get("muted")->asBool();
    const auto* rawTalking = participant.get("rawTalking");
    const bool talking = rawTalking ? rawTalking->asBool() :
        (participant.get("talking") && participant.get("talking")->asBool());
    const bool sharingScreen = participant.get("sharingScreen") && participant.get("sharingScreen")->asBool();
    // #765: only the SDK-measured network quality counts. Absent means
    // unknown and is never treated as "good" (or as degraded). The roster
    // carries no audio level any more; nothing here may invent one.
    const std::string networkQuality = participant.getString("networkQuality");

    if (sharingScreen) {
      signals.screenShareActive = true;
      signals.screenShareHasSharer = true;
      if (signals.screenShareSharerName.empty()) {
        signals.screenShareSharerName = participant.getString("displayName");
      }
    }

    // A "live" feed is one whose video is on (i.e. not video-off).
    if (!videoOn) {
      continue;
    }
    ++liveCount;
    if (networkQuality == "recovering" || networkQuality == "low") {
      ++degradedCount;
    }
    if (!muted || talking) {
      ++activeContributorCount;
    }
    if (talking) {
      ++talkingCount;
      lastTalkingId = participant.getString("userId");
    }
  }

  signals.liveCount = liveCount;
  signals.degradedCount = degradedCount;
  signals.activeContributorCount = activeContributorCount;
  signals.hasDominantSpeaker = talkingCount == 1;
  signals.crossTalk = talkingCount >= 2;
  return signals;
}

DirectorRecommendation MediaCore::recommendAutoProduction() const {
  const auto nowMs = static_cast<std::uint64_t>(monotonicMs());
  return recommendScene(deriveDirectorSignals(), speakerFloor_.snapshot(nowMs), nowMs, directorPolicy_);
}



rpc::Json MediaCore::zoomReadinessState() const {
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    const auto capture = zoomEngineRuntime_->snapshot();
    const std::string meetingState = capture.getString("meetingState", "unknown");
    const std::string sdkVersion = capture.getString("sdkVersion", "external");
    return rpc::Json::Object{
        {"status", meetingState == "error" ? "blocked" : "ready"},
        {"mode", "runtime"},
        {"sdkAvailable", true},
        {"sdkVersion", sdkVersion},
        {"meetingState", meetingState},
        {"checks",
         rpc::Json::Array{
             rpc::Json::Object{{"id", "zoom-engine-runtime"}, {"status", "ready"}, {"label", "Zoom engine runtime configured"}},
         }},
    };
  }

  if (zoomJoinRequiresMissingEngine()) {
    return rpc::Json::Object{
        {"status", "blocked"},
        {"mode", "no-engine"},
        {"sdkAvailable", false},
        {"sdkVersion", ""},
        {"meetingState", "idle"},
        {"checks",
         rpc::Json::Array{
             rpc::Json::Object{{"id", "zoom-engine-runtime"}, {"status", "blocked"},
                               {"label", "COREVIDEO_ZOOM_ENGINE_PATH is not set: no Zoom engine, so Join is refused"}},
         }},
    };
  }

  return rpc::Json::Object{
      {"status", "ready"},
      {"mode", "stub"},
      {"sdkAvailable", false},
      {"sdkVersion", "stub"},
      {"meetingState", zoomJoined_ ? "in_meeting" : "idle"},
      {"checks",
       rpc::Json::Array{
           rpc::Json::Object{{"id", "zoom-sdk"}, {"status", "stubbed"}, {"label", "Real Zoom SDK not required for native-core Studio readiness"}},
           rpc::Json::Object{{"id", "raw-video"}, {"status", "synthetic"}, {"label", "Synthetic participant video evidence available"}},
           rpc::Json::Object{{"id", "raw-audio"}, {"status", "synthetic"}, {"label", "Synthetic participant audio evidence available"}},
       }},
  };
}

rpc::Json MediaCore::zoomEvidenceState() const {
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    const auto capture = zoomEngineRuntime_->snapshot();
    const auto* participants = capture.get("participants");
    const auto participantCount = participants && participants->isArray() ? static_cast<int>(participants->asArray().size()) : 0;
    return rpc::Json::Object{
        {"source", "zoom-engine-runtime"},
        {"synthetic", false},
        {"joined", capture.getString("meetingState") == "in-meeting" || capture.getString("meetingState") == "in_meeting"},
        {"participantCount", participantCount},
        {"snapshotTick", capture.get("tick") ? *capture.get("tick") : rpc::Json(0)},
    };
  }

  return rpc::Json::Object{
      {"source", "native-core-stub"},
      {"synthetic", true},
      {"joined", zoomJoined_},
      {"participantCount", zoomJoined_ ? 2 : 0},
      {"videoFeeds", zoomJoined_ ? 2 : 0},
      {"audioFeeds", zoomJoined_ ? 2 : 0},
      {"activeSpeakerId", zoomJoined_ ? kStubActiveSpeakerId : ""},
      {"snapshotTick", zoomSnapshotTick_},
  };
}



void MediaCore::simulateBreakoutRoomChange(const rpc::Json& command) {
  const std::string roomId = command.getString("breakoutRoomId");
  const std::string roomName = command.getString("breakoutRoomName");
  if (!roomId.empty()) {
    breakoutRoomId_ = roomId;
  }
  if (!roomName.empty()) {
    breakoutRoomName_ = roomName;
  }
}

void MediaCore::setColorGrade(const rpc::Json& command) {
  colorGrade_ = readColorGrade(command);
}

void MediaCore::setOutputProfile(const rpc::Json& command) {
  outputWidth_ = clampIntValue(static_cast<int>(command.getNumber("width", outputWidth_)), 320, 3840);
  outputHeight_ = clampIntValue(static_cast<int>(command.getNumber("height", outputHeight_)), 180, 2160);
  outputFps_ = clampIntValue(static_cast<int>(command.getNumber("fps", outputFps_)), 1, 120);
  outputTargetBitrateMbps_ = std::max(0.5, std::min(80.0, command.getNumber("targetBitrateMbps", outputTargetBitrateMbps_)));
  const std::string codec = command.getString("codec", streamVideoCodec_);
  if (codec == "h264" || codec == "h265" || codec == "hevc" || codec == "av1") {
    streamVideoCodec_ = codec == "hevc" ? "h265" : codec;
  }
  outputResolution_ = command.getString("resolution", std::to_string(outputWidth_) + "x" + std::to_string(outputHeight_));
  if (outputResolution_.empty()) {
    outputResolution_ = std::to_string(outputWidth_) + "x" + std::to_string(outputHeight_);
  }
  outputProfileId_ = command.getString("profileId", outputProfileId_);
  if (outputProfileId_.empty()) {
    outputProfileId_ = "canvas-" + outputResolution_ + "-" + std::to_string(outputFps_);
  }
  syncBarsToneDesired();  // Bars & tone follows the canvas size (regenerated only on change)
  // #1670: a clip on the software (FFmpeg) path decodes at its own size capped
  // at the canvas; the next open of a clip uses the new canvas.
  if (mediaTransports_) mediaTransports_->setDecodeCanvas(outputWidth_, outputHeight_);
  // OGraf targets render at the Program canvas size: a change restarts them and
  // their instances recover at their step (OgrafController::onCanvasSize).
  if (ograf_) ograf_->onCanvasSize(outputWidth_, outputHeight_, static_cast<double>(outputFps_));
}

void MediaCore::initOgraf() {
  ografCatalog_ = std::make_shared<ograf::OgrafCatalog>(ograf::defaultOgrafCacheRoot());
  ografHost_ = std::make_unique<ograf::OgrafAdapterHost>(*browserSources_, ografCatalog_->cacheRoot());
  ograf_ = std::make_unique<ograf::OgrafController>(
      ografCatalog_, *ografHost_,
      [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
      },
      [](uint64_t& freeMb) {
        const auto sample = core::sampleSystemMemory();
        freeMb = sample.commitAvailableBytes / (1024ull * 1024ull);
        return core::classifySystemMemory(sample);
      });
  ograf_->onCanvasSize(outputWidth_, outputHeight_, static_cast<double>(outputFps_));
  ograf_->onActionResult = [this](const std::string& instanceId, const ograf::ActionOutcome& outcome) {
    rpc::Json::Object event{{"type", "ograf-action-result"},
                            {"instanceId", instanceId},
                            {"seq", static_cast<double>(outcome.seq)},
                            {"method", outcome.method},
                            {"statusCode", outcome.statusCode},
                            {"statusMessage", outcome.statusMessage}};
    if (outcome.currentStep) event["currentStep"] = *outcome.currentStep;
    std::lock_guard lock(ografEventsMutex_);
    if (ografEvents_.size() >= 256) ografEvents_.erase(ografEvents_.begin());  // a wake-up: readers use recentActions
    ografEvents_.emplace_back(std::move(event));
  };
  ograf::OgrafController* controller = ograf_.get();
  modules::BrowserSourceHostAdapter::OgrafTargetEvents events;
  events.onMessage = [controller](const std::string& target, const std::string& json) {
    controller->onChannelMessage(target, json);
  };
  events.onGeneration = [controller](const std::string& target, uint64_t generation) {
    controller->onHostGeneration(target, generation);
  };
  events.onGaveUp = [controller](const std::string& target, const std::string& reason) {
    controller->onHostGaveUp(target, reason);
  };
  browserSources_->setOgrafTargetEvents(std::move(events));
}

// The supervisor for OGraf: timeouts, the catalog rescan and the targets'
// frame counters, every 250 ms. Started by the first ograf-* request.
void MediaCore::ensureOgrafTicker() {
  if (ografTicker_.joinable()) return;
  // Task 7b (made with the first ograf-* request): WebM copies of MP4 media, with the FFmpeg the outputs use.
  const std::string ffmpeg = modules::resolveOutputFfmpegExecutable("");
  ografTranscode_ = std::make_unique<ograf::OgrafMediaTranscode>(
      std::filesystem::path(std::u8string(ffmpeg.begin(), ffmpeg.end())));
  ografCatalog_->setMediaTranscoder(ografTranscode_.get());
  ografTicker_ = std::thread([this] {
    while (!ografStop_.load()) {
      const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
      ograf_->tick(now);
      for (const auto& item : browserSources_->telemetry()) {
        if (item.kind != "ograf-target") continue;
        ograf::OgrafController::TargetTelemetry telemetry;
        telemetry.health = item.health;
        telemetry.lastError = item.lastError;
        telemetry.generation = item.generation;
        telemetry.framesPainted = item.framesPainted;
        telemetry.framesHeld = item.framesHeld;
        telemetry.framesLate = item.framesLate;
        telemetry.framesDropped = item.framesDropped;
        telemetry.restartCount = item.restartCount;
        ograf_->setTargetTelemetry(item.id.substr(std::string("ograf:").size()), telemetry);
      }
      for (int i = 0; i < 25 && !ografStop_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  });
}

rpc::Json MediaCore::ografCommand(const std::string& type, const rpc::Json& payload) {
  ensureOgrafTicker();
  const auto optionalInt = [&](const char* key) -> std::optional<int> {
    const auto* value = payload.get(key);
    if (!value || !value->isNumber()) return std::nullopt;
    return static_cast<int>(value->asNumber());
  };
  const auto data = [&](const char* key) { const auto* value = payload.get(key); return value ? *value : rpc::Json(); };
  const bool skip = payload.get("skipAnimation") && payload.get("skipAnimation")->asBool();
  // A lambda, not a string compare on the type: these are requests (kCoreRequestTypes), not
  // applyCommand branches, and ContractParity reads every such compare in this file as a branch.
  const auto is = [&type](std::string_view name) { return type == name; };
  ograf::CommandResult result;
  if (is("ograf-source-add")) result = ograf_->addSource(payload.getString("path"));
  else if (is("ograf-source-remove")) result = ograf_->removeSource(payload.getString("sourceId"));
  else if (is("ograf-load"))
    result = ograf_->load(payload.getString("target"), payload.getString("graphicId"), data("data"),
                          payload.getString("revision"), payload.getString("instanceId"));
  else if (is("ograf-play"))
    result = ograf_->play(payload.getString("instanceId"), optionalInt("goto"), optionalInt("delta"), skip);
  else if (is("ograf-stop")) result = ograf_->stop(payload.getString("instanceId"), skip);
  else if (is("ograf-update")) result = ograf_->update(payload.getString("instanceId"), data("data"), skip);
  else if (is("ograf-custom"))
    result = ograf_->custom(payload.getString("instanceId"), payload.getString("actionId"), data("payload"), skip);
  else if (is("ograf-dispose")) result = ograf_->dispose(payload.getString("instanceId"));
  else if (is("ograf-clear")) result = ograf_->clear(payload.getString("target"));
  else result = ograf::CommandResult{false, 400, "unknown request " + type};
  if (!result.ok) ::corevideo::core::nativeLogf("[ograf] %s refused %d: %s\n", type.c_str(), result.statusCode,
                                              result.statusMessage.c_str());
  rpc::Json::Object reply{{"ok", result.ok}, {"statusCode", result.statusCode}, {"statusMessage", result.statusMessage}};
  if (!result.instanceId.empty()) reply["instanceId"] = result.instanceId;
  if (!result.pairedInstanceId.empty()) reply["pairedInstanceId"] = result.pairedInstanceId;
  if (result.actionSeq != 0) reply["actionSeq"] = static_cast<double>(result.actionSeq);
  return rpc::Json(std::move(reply));
}

rpc::Json MediaCore::ografState() const { return ograf_ ? ograf_->snapshotNode() : rpc::Json(); }

std::vector<rpc::Json> MediaCore::drainOgrafEvents() {
  std::lock_guard lock(ografEventsMutex_);
  std::vector<rpc::Json> events;
  events.swap(ografEvents_);
  return events;
}

// OGraf targets of `kind` whose host has a picture this tick (spec §8.3). A
// target without one draws nothing: never a slate over Program.
void MediaCore::appendOgrafLayers(modules::CompositorRenderPlan& plan,
                                  const std::vector<modules::VideoFrame>& videoFrames, const char* kind) const {
  if (!ograf_) return;
  std::vector<std::string> live;
  for (const auto& target : ograf_->liveTargets(kind)) {
    const std::string key = "ograf:" + target;
    const bool pictured = std::any_of(videoFrames.begin(), videoFrames.end(), [&](const modules::VideoFrame& frame) {
      return frame.participantId == key && frame.hasContent();
    });
    if (pictured) live.push_back(target);
  }
  ograf::appendOgrafLayers(plan.layers, kind, live, outputWidth_, outputHeight_);
}

namespace {

// Tiles style tokens the wall understands. An unrecognised token is a legal
// string we did not expect, so fall back loudly rather than guess a shape.
std::string normalizeTileAspect(const std::string& value, bool* fellBack) {
  static const char* kKnown[] = {"16:9", "4:3", "5:4", "1:1", "3:4", "9:16", "custom"};
  for (const char* known : kKnown) {
    if (value == known) {
      return value;
    }
  }
  *fellBack = !value.empty();
  return "16:9";
}

// Appends `message` only if it is not already present. `sceneValidationWarnings_`
// is cleared per load-scene-graph but NOT per applyPreviewScene, and
// applyPreviewScene rides the REPEATING spine sync — so a warning pushed there
// unconditionally would grow without bound on a scene-flip loop (Magic Scene
// runs at ~1/s). Dedupe makes every warning site idempotent regardless of which
// path reaches it.
void pushSceneWarningOnce(std::vector<std::string>& warnings, std::string message) {
  if (std::find(warnings.begin(), warnings.end(), message) != warnings.end()) {
    return;
  }
  warnings.push_back(std::move(message));
}

// A scene carrying BOTH ordinary routes and a tiles wall interleaves them: the
// core emits route layers and the wall into ONE shared order namespace
// (tiles-bg at wall.order, tile #i at wall.order + 1 + i), so a route at order
// 2 sorts between tile 1 and tile 3 and composites a full-canvas cell over
// individual wall tiles — on PROGRAM, and therefore in the virtual camera,
// every recording and every stream.
//
// The shell cannot produce this shape any more (BuildProductionSyncContext
// serialises an EMPTY route list for a DynamicGallery scene, by construction),
// and the behaviour is pinned by TilesRenderPlan.RoutesAndAWallShareOneOrder
// Namespace — but the WIRE still accepts it from any producer, silently. Say
// so out loud, so future drift is audible instead of latent.
void warnIfRoutesAndWallCollide(bool wallPresent,
                                size_t routeCount,
                                const char* busLabel,
                                std::vector<std::string>& warnings) {
  if (!wallPresent || routeCount == 0) {
    return;
  }
  pushSceneWarningOnce(
      warnings,
      std::string("Scene carries BOTH ") + std::to_string(routeCount) + " route(s) and a tiles wall on the " +
          busLabel + " bus; they share one layer-order namespace and will interleave. "
          "A gallery scene should contribute no routes.");
}

TilesLayerState parseTilesLayer(const rpc::Json& node, std::vector<std::string>* warnings) {
  TilesLayerState tiles;
  tiles.present = true;
  tiles.layerId = node.getString("layerId");
  tiles.order = static_cast<int>(node.getNumber("order", 0.0));
  const double wallOpacity = node.getNumber("opacity", 1.0);
  tiles.opacity = static_cast<float>(std::isfinite(wallOpacity) ? std::clamp(wallOpacity, 0.0, 1.0) : 1.0);
  tiles.transparentBackground = node.get("transparentBackground") && node.get("transparentBackground")->asBool();
  if (const auto* style = node.get("style"); style && style->isObject()) {
    tiles.style.manualFill = style->getString("fillMode", "auto") == "manual";
    tiles.style.backgroundSourceId = style->getString("backgroundSourceId");
    tiles.style.animateLayout = style->get("animateLayout") && style->get("animateLayout")->asBool();
    tiles.style.nameEachTile = style->get("nameEachTile") && style->get("nameEachTile")->asBool();
    const double duration = style->getNumber("animationDurationMs", 350.0);
    tiles.style.animationDurationMs = static_cast<int>(std::isfinite(duration) ? std::clamp(duration, 100.0, 2000.0) : 350.0);
  }
  if (const rpc::Json* rect = node.get("rect"); rect && rect->isObject()) {
    tiles.rect = {static_cast<float>(rect->getNumber("x", 0.0)),
                  static_cast<float>(rect->getNumber("y", 0.0)),
                  static_cast<float>(rect->getNumber("w", 1.0)),
                  static_cast<float>(rect->getNumber("h", 1.0))};
  }
  if (const rpc::Json* members = node.get("members"); members && members->isArray()) {
    int memberIndex = 0;
    for (const auto& member : members->asArray()) {
      if (tiles.members.size() >= 64) break;
      const std::string id = member.asString();
      if (!id.empty() || (tiles.style.manualFill && member.isString())) {
        tiles.members.push_back(id);
      } else if (!member.isString()) {
        warnings->push_back("Tiles layer member " + std::to_string(memberIndex) +
                             " is not a string; dropping it.");
      } else {
        warnings->push_back("Tiles layer member " + std::to_string(memberIndex) +
                             " is an empty string; dropping it.");
      }
      ++memberIndex;
    }
  }
  if (const rpc::Json* style = node.get("style"); style && style->isObject()) {
    bool aspectFellBack = false;
    auto& decoration = tiles.style.decoration;
    decoration.enabled = true;
    const auto bounded = [&](const char* key, double fallback, double maximum) {
      const double value = style->getNumber(key, fallback);
      return static_cast<float>(std::isfinite(value) ? std::clamp(value, 0.0, maximum) : fallback);
    };
    decoration.borderWidth = bounded("borderThickness", 0.0, 64.0);
    decoration.radius = style->getString("borderShape", "square") == "rounded"
        ? bounded("cornerRadius", 16.0, 128.0) : 0.f;
    decoration.borderColor = style->getString("borderColor", "#000000");
    decoration.glowColor = style->getString("glowColor", "#FFFFFF");
    decoration.glowSize = bounded("glowSize", 0.0, 128.0);
    decoration.glowIntensity = bounded("glowIntensity", 100.0, 100.0) / 100.f;
    decoration.glowSoftness = bounded("glowSoftness", 0.0, 100.0) / 100.f;
    tiles.style.tileAspect = normalizeTileAspect(style->getString("tileAspect"), &aspectFellBack);
    if (aspectFellBack) {
      warnings->push_back("Tiles layer requested an unknown tile aspect; using 16:9.");
    }
    tiles.style.customAspectRatio = style->getNumber("customAspectRatio", 16.0 / 9.0);
    tiles.style.gutterPercent = style->getNumber("gutterPercent", 0.741);
    tiles.style.marginPercent = style->getNumber("marginPercent", 0.741);
    const std::string background = style->getString("backgroundColor");
    if (!background.empty()) {
      tiles.style.backgroundColor = background;
    }
  }
  if (const auto* overrides = node.get("overrides"); overrides && overrides->isObject()) {
    for (const auto& [id, value] : overrides->asObject()) {
      if (tiles.overrides.size() >= 64) break;
      if (id.empty() || !value.isObject()) continue;
      TilesMemberOverride item;
      if (const auto* rect = value.get("rect"); rect && rect->isObject()) {
        const double x = rect->getNumber("x"), y = rect->getNumber("y");
        const double w = rect->getNumber("w"), h = rect->getNumber("h");
        if (std::isfinite(x) && std::isfinite(y) && std::isfinite(w) && std::isfinite(h) &&
            x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= 1.000001 && y + h <= 1.000001) {
          item.hasRect = true;
          item.rect = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h)};
        }
      }
      const double left = value.getNumber("cropLeftPercent"), right = value.getNumber("cropRightPercent");
      const double safeLeft = std::isfinite(left) ? std::max(0.0, left) : 0.0;
      const double safeRight = std::isfinite(right) ? std::max(0.0, right) : 0.0;
      const double largest = std::max(safeLeft, safeRight);
      const double ratioSum = largest > 0 ? safeLeft / largest + safeRight / largest : 0;
      const double scale = largest > 0 && largest > 90.0 / ratioSum ? (90.0 / largest) / ratioSum : 1.0;
      item.cropLeftPercent = static_cast<float>(safeLeft * scale);
      item.cropRightPercent = static_cast<float>(safeRight * scale);
      if (const auto* z = value.get("z"); z && z->isNumber() && std::isfinite(z->asNumber())) {
        item.hasZ = true;
        item.z = static_cast<int>(std::clamp(z->asNumber(), 0.0, 63.0));
      }
      tiles.overrides.emplace(id, item);
    }
  }
  return tiles;
}

}  // namespace

// #535 slice 4a: policy is keyed by the SAME frame key annotateLayerSource
// resolves at plan build (a zoom:<pid> source stores under the raw <pid>;
// capture:<id> and media:<id> are stored verbatim, matching the Wire's
// canonical-id → frame-key mapping).
//
// R2 (final review, #535 slice 4a): a dropout POLICY is Zoom-only this
// slice — capture liveness (signalPresent) hasn't been wired to a stall
// decision yet, so a capture/media "black" policy would be acting on a
// health signal that doesn't mean what it means for Zoom. displayName is
// NOT gated the same way: the failed slate needs a name for capture sources
// too (R5), so a name is stored for ANY id, only the policy is refused for
// a non-"zoom:" id.
void MediaCore::setSourcePolicy(const rpc::Json& command) {
  const std::string sourceId = command.getString("sourceId");
  if (sourceId.empty()) {
    return;
  }
  const bool isZoom = sourceId.rfind("zoom:", 0) == 0;
  const std::string key = isZoom ? sourceId.substr(5) : sourceId;
  // PRESENT-OR-KEEP, exactly like displayName below: a re-sent set-source-policy
  // that carries only displayName (or omits dropoutPolicy for any other reason)
  // must never reset a previously-set policy back to "hold" — the shell
  // re-sends every persisted policy on each production sync, and fields it
  // does not know about yet (or intentionally leaves alone) must not clobber
  // state another sync already established.
  if (const rpc::Json* dropoutPolicy = command.get("dropoutPolicy"); dropoutPolicy && dropoutPolicy->isString()) {
    if (!isZoom && !sourceId.starts_with("capture:")) {
      // loadSceneGraph clears sceneValidationWarnings_ (see its own clear()
      // call) — a set-source-policy that runs BEFORE the scene command in a
      // batch has this warning wiped by that clear. applyCommands runs
      // commands in the order given, so callers must put set-source-policy
      // AFTER load-scene-graph in the batch (as this file's own tests do).
      pushSceneWarningOnce(sceneValidationWarnings_,
          "set-source-policy: only zoom:<pid> and capture:<id> sources take a dropout policy (" + sourceId + ")");
    } else {
      const std::string policy = dropoutPolicy->asString();
      if (policy != "hold" && policy != "black") {
        pushSceneWarningOnce(sceneValidationWarnings_,
            "set-source-policy: unknown dropoutPolicy '" + policy + "' for " + sourceId);
      } else {
        sourcePolicies_[key].dropoutPolicy = policy;
      }
    }
  }
  if (const rpc::Json* displayName = command.get("displayName"); displayName && displayName->isString()) {
    sourcePolicies_[key].displayName = displayName->asString();
  }
}

// #535 slice 4a: the layer's frame key is the same key the compositors
// already look up (Global Constraints, "Frame key per layer"). Present on
// the bus wins outright; absent falls back to "warming"/"failed" based on
// whether this tick's videoFrames subscribed the key, unless videoFrames is
// itself empty (a frameless plan build), which leaves sourceHealth "" rather
// than guessing "failed" with nothing to judge by.
void MediaCore::annotateLayerSource(modules::CompositorRenderPlanLayer& layer,
                                     const std::vector<modules::VideoFrame>& videoFrames,
                                     int64_t nowNs) const {
  const std::string key = !layer.participantId.empty()
      ? layer.participantId
      : (layer.sourceId.empty() ? "media:" + layer.mediaAssetId : layer.sourceId);
  // sourceBus_ is constructed in the ctor and never reset (see its member
  // comment), so this is a single query, not two branches duplicating the
  // same frames-scan fallback.
  // Zoom uses its established frame-age rule. Capture changes on-air
  // health only when its adapter reports a liveness observation.
  const auto busStatus = sourceBus_ ? sourceBus_->onAirStatusFor(key, nowNs) : std::nullopt;
  if (busStatus && busStatus->capture) {
    layer.sourceHealth = core::sourceHealthName(busStatus->capture->decision.health);
  } else if (busStatus) {
    if (busStatus->kind == "zoom-share") {
      // C03: a share's health follows the engine's share STATE, not picture
      // motion (a live static slide sends no new frames for minutes): the live
      // share is producing, so no dropout policy ever fires on it; anything
      // else bound to a share key is the held picture: stalled-and-held.
      layer.sourceHealth = core::sourceHealthName(key == screenShareHold_.liveKey()
                                                      ? core::SourceHealth::Producing
                                                      : core::SourceHealth::Stalled);
    } else {
      const bool zoomStalled = busStatus->kind == "zoom" && busStatus->sinceLastNewFrameNs >= core::kOnAirStallNs;
      layer.sourceHealth = zoomStalled ? core::sourceHealthName(core::SourceHealth::Stalled)
                                        : core::sourceHealthName(core::SourceHealth::Producing);
    }
  } else if (!videoFrames.empty()) {
    const bool subscribed = std::any_of(videoFrames.begin(), videoFrames.end(),
        [&](const modules::VideoFrame& frame) { return frame.participantId == key; });
    layer.sourceHealth = subscribed ? "warming" : "failed";
  } else {
    layer.sourceHealth.clear();
  }
  if (const auto it = sourcePolicies_.find(key); it != sourcePolicies_.end()) {
    // Store capture policy before the adapter starts reporting. A legacy
    // adapter continues to draw and report the existing hold behavior.
    if (!key.starts_with("capture:") || (busStatus && busStatus->capture)) {
      layer.dropoutPolicy = it->second.dropoutPolicy;
    }
    layer.sourceDisplayName = it->second.displayName;
  }
}

namespace {

std::vector<std::string> renderPlanLayerIds(const modules::CompositorRenderPlan& plan) {
  std::vector<std::string> ids;
  ids.reserve(plan.layers.size());
  for (const auto& layer : plan.layers) ids.push_back(layer.layerId);
  return ids;
}

// The key a layer's frame is matched by in the gather — the compositor matches
// frames by participantId, and the SourceContinuityLedger is keyed by the
// frame's participantId. A Zoom layer carries sourceId "zoom:<pid>" but its
// frames carry the BARE pid, so sourceId is the wrong key for it; media and
// backgrounds have no participantId and are keyed by sourceId; capture carries
// participantId == sourceId. One helper, so the take record's two id sites
// (renderPlanSourceIds and the missing-source check) can never disagree.
const std::string& frameKeyForLayer(const modules::CompositorRenderPlanLayer& layer) {
  return !layer.participantId.empty() ? layer.participantId : layer.sourceId;
}

std::string joinLayerIds(const std::vector<std::string>& ids) {
  std::string joined;
  for (const auto& id : ids) {
    if (!joined.empty()) joined += ",";
    joined += id;
  }
  return joined;
}

}  // namespace

std::vector<std::string> MediaCore::renderPlanSourceIds(const modules::CompositorRenderPlan& plan) {
  // FRAME keys (frameKeyForLayer) — what a VideoFrame carries as participantId
  // and the SourceContinuityLedger is keyed by. A layer with no source (a
  // colour slab) has no clock to judge.
  std::vector<std::string> ids;
  for (const auto& layer : plan.layers) {
    const auto& id = frameKeyForLayer(layer);
    if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
  }
  return ids;
}





void MediaCore::armTakeRecord(const std::string& toSceneId) {
  // Per operator action. The outgoing plan is built ONCE here, on the command
  // thread, so the render tick pays nothing for the "before" half.
  TakeRecord record;
  const bool heldOutgoing = takeTransition_.outgoingWasHeld;
  record.fromSceneId = heldOutgoing ? takeTransition_.outgoingSceneId : sceneId_;
  record.toSceneId = toSceneId;
  const auto& onAirWall = heldOutgoing ? takeTransition_.outgoingTiles : tilesLayer_;
  record.hadWallBefore = onAirWall.present;
  record.fromWallKey = onAirWall.present ? record.fromSceneId + ":" + onAirWall.layerId : std::string();
  const auto outgoing = heldOutgoing ? buildRenderPlanForScene(
      takeTransition_.outgoingSceneId,
      static_cast<int>(takeTransition_.outgoingRoutes.size()),
      static_cast<int>(takeTransition_.outgoingOverlays.size()),
      takeTransition_.outgoingBackground, takeTransition_.outgoingRoutes,
      takeTransition_.outgoingColorGrade, takeTransition_.outgoingOverlays,
      takeTransition_.outgoingCaptionEnabled, takeTransition_.outgoingCaptionText,
      takeTransition_.outgoingCaptionSpeaker, {}, takeTransition_.outgoingTiles)
      : buildCompositorRenderPlan({});
  record.fromRenderPlanId = outgoing.renderPlanId;
  record.fromLayerIds = renderPlanLayerIds(outgoing);
  // The sources "before" the take are Program's AND Preview's: a Take promotes
  // Preview, so a source the operator watched there and is now cutting to must
  // be judged against its clock as of now, not treated as new.
  record.fromSourceIds = renderPlanSourceIds(outgoing);
  if (hasPreviewScene()) {
    for (auto& id : renderPlanSourceIds(buildPreviewCompositorRenderPlan({}))) {
      if (std::find(record.fromSourceIds.begin(), record.fromSourceIds.end(), id) ==
          record.fromSourceIds.end()) {
        record.fromSourceIds.push_back(std::move(id));
      }
    }
  }
  record.continuityBefore = sourceContinuity_.snapshot(record.fromSourceIds);
  record.armedAtTick = renderTickCounter_;
  record.armedAtFrame = lastProducedFrameNumber_;
  record.armedAtMs = static_cast<double>(monotonicMs());
  record.subscriptionChurnAtArm =
      zoomEngineRuntime_ ? zoomEngineRuntime_->subscriptionChurnTotal() : 0;
  // An unfinished record is replaced, not queued: a second Take before the first
  // one rendered means the first never reached air as its own frame.
  pendingTakeRecord_ = std::move(record);
}

uint64_t MediaCore::tilesWallGeneration(const std::string& wallId) const {
  const auto* wall = tilesWallSources_.find(wallId);
  return wall ? wall->generation() : 0;
}

void MediaCore::completeTakeRecord(const modules::CompositorRenderPlan& programPlan,
                                   bool wallContinuous,
                                   const std::vector<modules::VideoFrame>& frames) {
  if (!pendingTakeRecord_) return;
  TakeRecord record = std::move(*pendingTakeRecord_);
  pendingTakeRecord_.reset();

  record.toRenderPlanId = programPlan.renderPlanId;
  record.toLayerIds = renderPlanLayerIds(programPlan);
  record.toWallKey = tilesLayer_.present ? sceneId_ + ":" + tilesLayer_.layerId : std::string();
  record.operationId = takeTransition_.operationId;
  record.revision = takeTransition_.revision;
  record.mode = takeTransition_.mode;

  const std::string liveBackgroundLayerId = "tiles-source-bg:" + tilesLayer_.layerId;
  record.observation.hasWallAfter = tilesLayer_.present;
  record.observation.wallContinuous = wallContinuous;
  record.observation.liveBackgroundExpected =
      tilesLayer_.present && !tilesLayer_.style.backgroundSourceId.empty() &&
      tilesLayer_.style.backgroundSourceId != tilesLayer_.layerId;
  record.observation.liveBackgroundEmitted =
      std::any_of(programPlan.layers.begin(), programPlan.layers.end(),
                  [&](const auto& layer) { return layer.layerId == liveBackgroundLayerId; });
  const std::uint64_t churnNow =
      zoomEngineRuntime_ ? zoomEngineRuntime_->subscriptionChurnTotal() : 0;
  record.observation.subscriptionChurnDelta =
      churnNow > record.subscriptionChurnAtArm ? churnNow - record.subscriptionChurnAtArm : 0;

  // Per-source continuity across the take. The ledger has already observed
  // THIS tick's frames (the call site runs after the observe loop), so the
  // "after" generation is the one the first program frame was composited from.
  const auto toSourceIds = renderPlanSourceIds(programPlan);
  const auto continuityAfter = sourceContinuity_.snapshot(toSourceIds);
  for (const auto& id : toSourceIds) {
    const auto before = record.continuityBefore.find(id);
    const auto after = continuityAfter.find(id);
    if (before == record.continuityBefore.end() || after == continuityAfter.end()) continue;
    record.observation.sharedSources.push_back({id, before->second.generation, after->second.generation,
                                                before->second.lastFrameId, after->second.lastFrameId});
  }
  // A source the take brought on air with no frame on its first program tick
  // is a cold start on air — but only where a frame was EXPECTED: a media
  // layer (its decoder owes us a picture) or a source that was RUNNING when the
  // take was armed. "Running" means seen within the ledger's own restart window
  // of the arm tick; the ledger keeps a source's entry forever, so "ever seen"
  // would call a guest whose camera went off minutes ago a cold start the take
  // caused. A guest who simply has no video is not a rebuild.
  const std::int64_t runningSinceTick =
      record.armedAtTick - SourceContinuityLedger::absentTicksBeforeRestart;
  for (const auto& layer : programPlan.layers) {
    const auto& id = frameKeyForLayer(layer);
    if (id.empty()) continue;
    auto& missing = record.observation.sourcesMissingOnFirstFrame;
    if (std::find(missing.begin(), missing.end(), id) != missing.end()) continue;
    const auto before = record.continuityBefore.find(id);
    const bool runningAtArm =
        before != record.continuityBefore.end() && before->second.lastSeenTick >= runningSinceTick;
    const bool expected = !layer.mediaAssetId.empty() || runningAtArm;
    if (!expected) continue;
    // Content only: a metadata-only frame (a Zoom roster entry with no
    // pixels and no I420) puts nothing on air, so it is not "a frame".
    const bool hasFrame = std::any_of(frames.begin(), frames.end(), [&](const auto& frame) {
      return frame.participantId == id && frame.hasContent();
    });
    if (!hasFrame) missing.push_back(id);
  }
  record.verdict = TakeRecordPolicy::evaluate(record.observation);
  record.completed = true;

  // Bounded async log: the support bundle already collects the process log, and
  // the write itself is queued off this thread. One line per Take, so it is on by
  // default without competing with media work.
  nativeLogf(
      "[take] from=%s to=%s op=%s rev=%lld mode=%s planFrom=%s planTo=%s wall=%s verdict=%s "
      "wallKeyFrom=%s wallKeyTo=%s bgExpected=%d bgEmitted=%d churn=%llu layersFrom=%zu "
      "layersTo=%zu ids=[%s] restarted=[%s] missing=[%s]\n",
      record.fromSceneId.c_str(), record.toSceneId.c_str(), record.operationId.c_str(),
      static_cast<long long>(record.revision), record.mode.c_str(),
      record.fromRenderPlanId.c_str(), record.toRenderPlanId.c_str(), record.verdict.wall,
      record.verdict.verdict, record.fromWallKey.c_str(), record.toWallKey.c_str(),
      record.observation.liveBackgroundExpected ? 1 : 0,
      record.observation.liveBackgroundEmitted ? 1 : 0,
      static_cast<unsigned long long>(record.observation.subscriptionChurnDelta),
      record.fromLayerIds.size(), record.toLayerIds.size(),
      joinLayerIds(record.toLayerIds).c_str(),
      joinLayerIds(record.verdict.restartedSources).c_str(),
      joinLayerIds(record.verdict.missingSources).c_str());

  takeRecords_.push_back(std::move(record));
  while (takeRecords_.size() > kTakeRecordRing) takeRecords_.pop_front();
}

void MediaCore::loadSceneGraph(const rpc::Json& command) {
  const bool isTakeSceneLoad = takeTransition_.pendingSceneLoad;
  takeTransition_.pendingSceneLoad = false;
  // Arm the take record BEFORE any scene state moves — the "before" half only
  // exists here. Take is a client-side scene swap that sends ONE sync, so a
  // scene id that actually changed IS the operator's Take on this wire.
  {
    const auto incomingSceneId = command.getString("sceneId", "unloaded");
    const auto& currentOnAirId = takeTransition_.outgoingWasHeld ? takeTransition_.outgoingSceneId : sceneId_;
    if (!incomingSceneId.empty() && incomingSceneId != "unloaded" && incomingSceneId != currentOnAirId) {
      armTakeRecord(incomingSceneId);
      armPendingTakeTally(incomingSceneId);
    }
  }
  takeTransition_.outgoingWasHeld = false;
  const std::string previousSceneId = sceneId_;
  sceneId_ = command.getString("sceneId", "unloaded");
  sceneValidationWarnings_.clear();
  if (sceneId_.empty() || sceneId_ == "unloaded") {
    sceneId_ = "unloaded";
    sceneValidationWarnings_.push_back("Scene graph command is missing sceneId.");
  }
  // Eased framing (docs/reference/source-fit-modes.md "Framing glide"): a reload of the
  // SAME scene keeps the outgoing routes for this call only, so a route whose
  // framing moved can glide from what is on air. Any other load (a Take — even
  // to the same scene id — or the first load) clears exactly as before and
  // never glides.
  const bool sameSceneReload = !isTakeSceneLoad && sceneId_ != "unloaded" && sceneId_ == previousSceneId;
  // This load's per-route glide instruction (framingGlideMs) and whether the
  // wire named the route; read below, never stored on the route.
  std::vector<double> loadGlideMs;
  std::vector<bool> loadRouteIdOnWire;
  std::vector<SceneRouteState> previousRoutes;
  if (sameSceneReload) {
    previousRoutes.swap(sceneRoutes_);
  } else {
    sceneRoutes_.clear();
  }
  sceneBackground_ = {};
  // T1: reset every load — a scene that previously carried a wall must not
  // keep it when this sync omits the `tiles` node (the stale-state class
  // this codebase has been bitten by before; see the one-shot/respawn rule).
  tilesLayer_ = {};
  if (const rpc::Json* background = command.get("background"); background && background->isObject()) {
    sceneBackground_.mediaAssetId = background->getString("mediaAssetId");
    sceneBackground_.mediaAssetName = background->getString("mediaAssetName");
    sceneBackground_.mediaAssetKind = background->getString("mediaAssetKind");
    sceneBackground_.mediaAssetPath = background->getString("mediaAssetPath");
    sceneBackground_.enabled = !sceneBackground_.mediaAssetId.empty() && !sceneBackground_.mediaAssetPath.empty();
    if (!sceneBackground_.enabled && !sceneBackground_.mediaAssetId.empty()) {
      sceneValidationWarnings_.push_back("Scene background " + sceneBackground_.mediaAssetId + " is missing an asset path.");
    }
  }
  const rpc::Json* routes = command.get("routes");
  if (routes && routes->isArray()) {
    int routeIndex = 0;
    for (const auto& route : routes->asArray()) {
      SceneRouteState state;
      state.routeId = route.getString("routeId");
      if (sameSceneReload) {
        loadRouteIdOnWire.push_back(!state.routeId.empty());
        loadGlideMs.push_back(compositor::clampFramingGlideMs(route.getNumber("framingGlideMs", 0.0)));
      }
      state.mode = route.getString("mode");
      state.participantId = route.getString("participantId");
      state.personId = route.getString("personId");
      state.captureDeviceId = route.getString("captureDeviceId");
      state.mediaAssetId = route.getString("mediaAssetId");
      state.mediaAssetName = route.getString("mediaAssetName");
      state.mediaAssetKind = route.getString("mediaAssetKind");
      state.mediaAssetPath = route.getString("mediaAssetPath");
      // `mediaPlaybackKey` / `mediaAssetPlaying` are DELIBERATELY NOT READ
      // (#535 slice 3b). Older shells still send them; a core that acted on
      // them would fight the command-time transport decision, and refusing
      // them would break the rollout. Ignored, silently.
      // Operator "loop" for a routed asset (shell: MediaRoutePlaybackService.IsLoopingAsset).
      state.mediaAssetLoop = route.get("mediaAssetLoop") && route.get("mediaAssetLoop")->asBool();
      state.workspaceAuthored = route.get("workspaceAuthored") && route.get("workspaceAuthored")->asBool();
      state.zIndex = static_cast<int>(route.getNumber("zIndex", static_cast<double>(routeIndex)));
      const rpc::Json* rect = route.get("rect");
      if (rect && rect->isObject()) {
        state.rectX = static_cast<float>(rect->getNumber("x", 0.0));
        state.rectY = static_cast<float>(rect->getNumber("y", 0.0));
        state.rectWidth = static_cast<float>(rect->getNumber("width", 1.0));
        state.rectHeight = static_cast<float>(rect->getNumber("height", 1.0));
        state.hasRect = state.rectWidth > 0.f && state.rectHeight > 0.f;
      }
      // fit / fill / stretch / fit-blur (#1383); anything else is the "fill" default.
      state.fitMode = compositor::normalizeRouteFitMode(route.getString("fitMode", "fill"));
      // Default "none": PROGRAM (and everything downstream of it — virtual
      // camera, recordings, streams) must composite clean unless the operator
      // explicitly opts a route into a border.
      state.borderStyle = route.getString("borderStyle", "none");
      if (state.borderStyle != "none" && state.borderStyle != "solid" && state.borderStyle != "accent" &&
          state.borderStyle != "program" && state.borderStyle != "warning") {
        state.borderStyle = "none";
      }
      state.borderColor = route.getString("borderColor", "#44C1A1");
      state.borderThickness = static_cast<float>((std::max)(0.0, (std::min)(12.0, route.getNumber("borderThickness", 2.0))));
      state.sourceScale = static_cast<float>((std::max)(0.25, (std::min)(4.0, route.getNumber("sourceScale", 1.0))));
      state.sourceOffsetX = static_cast<float>((std::max)(-1.0, (std::min)(1.0, route.getNumber("sourceOffsetX", 0.0))));
      state.sourceOffsetY = static_cast<float>((std::max)(-1.0, (std::min)(1.0, route.getNumber("sourceOffsetY", 0.0))));
      state.opacity = static_cast<float>((std::max)(0.0, (std::min)(1.0, route.getNumber("opacity", 1.0))));
      if (const rpc::Json* chromaKey = route.get("chromaKey"); chromaKey && chromaKey->isObject()) {
        // Enabled must be EXPLICIT: a route carrying key settings the operator
        // has switched off must not key. Absent `enabled` means on, so a caller
        // that sends settings at all is asking for them.
        const rpc::Json* enabled = chromaKey->get("enabled");
        state.hasChromaKey = !enabled || enabled->asBool();
        state.chromaKey.keyR = clampUnit(chromaKey->getNumber("keyR", 0.0));
        state.chromaKey.keyG = clampUnit(chromaKey->getNumber("keyG", 1.0));
        state.chromaKey.keyB = clampUnit(chromaKey->getNumber("keyB", 0.0));
        state.chromaKey.similarity = clampUnit(chromaKey->getNumber("similarity", 0.4));
        state.chromaKey.smoothness = clampUnit(chromaKey->getNumber("smoothness", 0.1));
        state.chromaKey.spill = clampUnit(chromaKey->getNumber("spill", 0.2));
      }
      if (const rpc::Json* colorGrade = route.get("colorGrade"); colorGrade && colorGrade->isObject()) {
        state.hasColorGrade = true;
        state.colorGrade = readColorGrade(*colorGrade);
      }
      if (state.routeId.empty()) {
        sceneValidationWarnings_.push_back("Scene route " + std::to_string(routeIndex) + " is missing routeId.");
        state.routeId = "invalid-route-" + std::to_string(routeIndex);
      }
      if (state.mode.empty()) {
        sceneValidationWarnings_.push_back("Scene route " + state.routeId + " is missing mode.");
        state.mode = "fixed";
      } else if (state.mode != "fixed" && state.mode != "active-speaker" && state.mode != "screen-share" && state.mode != "capture-input") {
        sceneValidationWarnings_.push_back("Scene route " + state.routeId + " has unsupported mode " + state.mode + ".");
        state.mode = "fixed";
      }
      if (!state.mediaAssetId.empty() && state.mediaAssetPath.empty()) {
        sceneValidationWarnings_.push_back("Scene route " + state.routeId + " media asset " + state.mediaAssetId + " is missing an asset path.");
      }
      sceneRoutes_.push_back(std::move(state));
      ++routeIndex;
    }
  } else if (routes) {
    sceneValidationWarnings_.push_back("Scene graph routes must be an array.");
  }
  routeCount_ = static_cast<int>(sceneRoutes_.size());
  if (sameSceneReload) carryFramingGlides(previousRoutes, loadGlideMs, loadRouteIdOnWire);
  if (const rpc::Json* tiles = command.get("tiles"); tiles && tiles->isObject()) {
    tilesLayer_ = parseTilesLayer(*tiles, &sceneValidationWarnings_);
  }
  warnIfRoutesAndWallCollide(tilesLayer_.present, sceneRoutes_.size(), "program", sceneValidationWarnings_);
  // #449 + lossless cold cut (owner ruling 2026-12-11): a never-cued clip has
  // neither its first picture nor its first audio on the Take command. Keep the
  // outgoing Program scene on air while its one existing media transport cues
  // (and primes its audio) asynchronously; the render tick releases the cut when
  // both are ready, so the clip is seen and heard from its start. A cued clip is
  // already primed and releases on the very next render tick. Every mode holds:
  // a fade, dip or wipe starts at the release tick (advanceTakeTransition does
  // not run its clock while the hold is on), so it never reveals a warming slate.
  takeTransition_.coldMediaSourceIds.clear();
  takeTransition_.coldAudioOnlySourceIds.clear();
  if (!committingLayoutTake_ && isTakeSceneLoad && takeTransition_.outgoingSceneId != "unloaded" &&
      takeTransition_.outgoingSceneId != sceneId_) {
    for (const auto& route : sceneRoutes_) {
      if (route.mediaAssetId.empty() || route.mediaAssetPath.empty() ||
          modules::isStillImageMediaAsset(route.mediaAssetKind, route.mediaAssetPath)) continue;
      // An audio bed draws nothing (see buildRenderPlanForScene), so it waits
      // for its first audio only. A bed whose file is missing never waits: a
      // failed audio open is audio-ready (MediaTransports::firstAudioReady).
      (modules::isAudioOnlyMediaAsset(route.mediaAssetKind, route.mediaAssetPath)
           ? takeTransition_.coldAudioOnlySourceIds
           : takeTransition_.coldMediaSourceIds).push_back("media:" + route.mediaAssetId);
    }
    if (sceneBackground_.enabled &&
        !modules::isStillImageMediaAsset(sceneBackground_.mediaAssetKind, sceneBackground_.mediaAssetPath)) {
      // A background is silent on every decoder and never primes, so it is
      // audio-ready at once: it waits for its picture only.
      takeTransition_.coldMediaSourceIds.push_back("background:" + sceneBackground_.mediaAssetId);
    }
  }
  takeTransition_.waitingForColdMedia =
      !takeTransition_.coldMediaSourceIds.empty() || !takeTransition_.coldAudioOnlySourceIds.empty();
  takeTransition_.waitingSourceIds = takeTransition_.coldMediaSourceIds;
  takeTransition_.waitingSourceIds.insert(takeTransition_.waitingSourceIds.end(),
      takeTransition_.coldAudioOnlySourceIds.begin(), takeTransition_.coldAudioOnlySourceIds.end());
  if (takeTransition_.waitingForColdMedia) coldHoldCapLines_.clear();
  takeTransition_.coldMediaStartedNs = takeTransition_.waitingForColdMedia ? coldHoldNowNs() : 0;
  syncStillMediaDesired();
  syncMediaTransportsDesired();
  // Task 7 (rounds 2-3): after the hold-semantics sync above has applied the
  // Take's desired rows (a relinked path or loop change Reopens its entry and
  // discards the old picture and primed audio), leave out every source that is
  // ready NOW: a transport with a selected picture (not a bed) and its first
  // audio. A source with no transport is never ready (a bed must exist before
  // firstAudioReady means anything). If nothing is left, the Take holds
  // nothing: re-sync without the hold so the warm sources go Live in this same
  // command, report no "warming", and cut on the next render tick.
  if (takeTransition_.waitingForColdMedia) {
    const auto readyNow = [this](const std::string& id, bool needsPicture) {
      return mediaTransports_ && mediaTransports_->hasSource(id) &&
             (!needsPicture || mediaTransports_->firstPictureReady(id)) && mediaTransports_->firstAudioReady(id);
    };
    const auto dropReady = [&](std::vector<std::string>& ids, bool needsPicture) {
      ids.erase(std::remove_if(ids.begin(), ids.end(),
                               [&](const std::string& id) { return readyNow(id, needsPicture); }),
                ids.end());
    };
    dropReady(takeTransition_.coldMediaSourceIds, true);
    dropReady(takeTransition_.coldAudioOnlySourceIds, false);
    takeTransition_.waitingSourceIds = takeTransition_.coldMediaSourceIds;
    takeTransition_.waitingSourceIds.insert(takeTransition_.waitingSourceIds.end(),
        takeTransition_.coldAudioOnlySourceIds.begin(), takeTransition_.coldAudioOnlySourceIds.end());
    if (takeTransition_.waitingSourceIds.empty()) {
      takeTransition_.waitingForColdMedia = false;
      takeTransition_.coldMediaStartedNs = 0;
      syncStillMediaDesired();
      syncMediaTransportsDesired();
    }
  }
  // Nothing cold: the Take's riders go now, before the cut sees them. Held:
  // they wait for the release (render tick), with the scene-tie cut.
  promoteTakeRidersIfDue();
  syncGraphicsProgramScene();
  // Smart move (#1421): the cut happened here (nothing cold), so its Clear is
  // armed from the exits it just started. A held Take arms at its release.
  if (isTakeSceneLoad && !takeTransition_.waitingForColdMedia) armSmartMoveClear();
}

std::string MediaCore::coldSourceWaiting(const std::string& sourceId, bool needsPicture,
                                         const std::vector<modules::VideoFrame>& frames) const {
  // #1413: the picture must be THIS decoder's. A transport restarted behind its
  // held frame (RestartCued) still gathers that frame, but it is the earlier
  // run's, so firstPictureReady() (fresh pictures only) decides.
  const bool picture = !needsPicture ||
      (std::any_of(frames.begin(), frames.end(),
           [&sourceId](const modules::VideoFrame& frame) {
             return frame.participantId == sourceId && frame.hasContent();
           }) &&
       (!mediaTransports_ || !mediaTransports_->hasSource(sourceId) ||
        mediaTransports_->firstPictureReady(sourceId)));
  // A decoder that cannot report audio readiness, a clip with no audio track or
  // whose audio cannot open, and an unknown id are all audio-ready (never waited on).
  const bool audio = !mediaTransports_ || mediaTransports_->firstAudioReady(sourceId);
  if (picture && audio) return {};
  return !picture && !audio ? "picture+audio" : (!picture ? "picture" : "audio");
}

bool MediaCore::coldSourcesReady(const std::vector<std::string>& clips, const std::vector<std::string>& beds,
                                 const std::vector<modules::VideoFrame>& frames) const {
  return std::all_of(clips.begin(), clips.end(),
             [&](const std::string& id) { return coldSourceWaiting(id, true, frames).empty(); }) &&
         std::all_of(beds.begin(), beds.end(),
             [&](const std::string& id) { return coldSourceWaiting(id, false, frames).empty(); });
}

bool MediaCore::coldMediaReady(const std::vector<modules::VideoFrame>& frames) const {
  return coldSourcesReady(takeTransition_.coldMediaSourceIds, takeTransition_.coldAudioOnlySourceIds, frames);
}

std::vector<std::string> MediaCore::coldSourcesWaiting(const std::vector<modules::VideoFrame>& frames) const {
  std::vector<std::string> waiting;
  for (const auto& id : takeTransition_.coldMediaSourceIds)
    if (!coldSourceWaiting(id, true, frames).empty()) waiting.push_back(id);
  for (const auto& id : takeTransition_.coldAudioOnlySourceIds)
    if (!coldSourceWaiting(id, false, frames).empty()) waiting.push_back(id);
  return waiting;
}

void MediaCore::syncGraphicsProgramScene() {
  graphicsInstances_.observeProgramScene(
      takeTransition_.waitingForColdMedia ? takeTransition_.outgoingSceneId : sceneId_,
      !takeTransition_.waitingForColdMedia);
}

void MediaCore::syncStillMediaDesired() {
  if (!stillMediaCache_) {
    return;
  }
  std::vector<modules::StillMediaFrameCache::StillRequest> desired;
  const auto addRoutes = [&desired](const std::vector<SceneRouteState>& routes,
                                    const std::string& sourcePrefix) {
    for (const auto& route : routes) {
      if (route.mediaAssetId.empty() || route.mediaAssetPath.empty()) {
        continue;
      }
      if (!modules::isStillImageMediaAsset(route.mediaAssetKind, route.mediaAssetPath)) {
        continue;  // video media routes keep the existing playout path
      }
      desired.push_back({sourcePrefix + route.mediaAssetId,
                         modules::normalizeMediaAssetPath(route.mediaAssetPath)});
    }
  };
  // One key per still on both buses (persistent-sources spec §2): a still has
  // no playback position, so Preview and Program share `media:<asset>`. The
  // cache keeps the first request per key, so a still on both buses is ONE entry.
  addRoutes(sceneRoutes_, "media:");
  addRoutes(previewSceneRoutes_, "media:");
  // The outgoing scene is drawn while a cold hold waits and through a running
  // fade/dip/wipe (#1410): its stills stay decoded until it leaves Program.
  if (takeTransition_.waitingForColdMedia || takeTransition_.active) {
    addRoutes(takeTransition_.outgoingRoutes, "media:");
  }
  // Sources Phase 2, Task 5: a still that sits in a Show Input slot is on the wall even
  // when no scene routes it. Same key as a routed still (one cache entry for both). A clip
  // is never decoded here: it has transport state the wall does not own (plan D10).
  for (const auto& source : multiviewSources_) {
    if (source.kind != "media" || source.mediaAssetId.empty() || source.mediaAssetPath.empty()) continue;
    if (!modules::isStillImageMediaAsset(source.mediaAssetKind, source.mediaAssetPath)) continue;
    desired.push_back({"media:" + source.mediaAssetId, modules::normalizeMediaAssetPath(source.mediaAssetPath)});
  }
  stillMediaCache_->setDesired(std::move(desired));
}

// Bars & tone (#1429). The source joins the bus only while something names it:
// a Program, Preview or held-Take route (`capture-input`, captureDeviceId
// "builtin.bars") or the Show Inputs wall. Its tone is live only while it is on
// Program (the outgoing scene while a cold Take is held), the same rule as a
// media clip's Cued/Live audio. Called from every route / wall / canvas change,
// never per tick; the picture is regenerated only when the canvas size changes.
void MediaCore::syncBarsToneDesired() {
  if (!sourceBus_) return;
  const auto names = [](const std::vector<SceneRouteState>& routes) {
    return std::any_of(routes.begin(), routes.end(), [](const SceneRouteState& route) {
      return route.mode == "capture-input" && route.mediaAssetId.empty() &&
             route.captureDeviceId == core::kBarsToneCaptureDeviceId;
    });
  };
  const bool held = takeTransition_.waitingForColdMedia;
  const bool onProgram = names(held ? takeTransition_.outgoingRoutes : sceneRoutes_);
  const bool incomingHeld = held && names(sceneRoutes_);
  const bool onPreview = previewSceneActive_ && names(previewSceneRoutes_);
  const bool onWall = std::any_of(multiviewSources_.begin(), multiviewSources_.end(),
      [](const MultiviewSource& source) {
        return source.sourceId == core::kBarsToneSourceId ||
               (source.kind == "capture" && source.captureDeviceId == core::kBarsToneCaptureDeviceId);
      });
  const bool wanted = onProgram || incomingHeld || onPreview || onWall;
  if (wanted) {
    if (!barsTone_) {
      barsTone_ = std::make_shared<core::BarsToneSource>(outputWidth_, outputHeight_,
                                                         modules_.cpuSourcePreparation);
      barsTone_->setToneLevelDbfs(barsToneLevelDbfs_);
    }
    barsTone_->setCanvasSize(outputWidth_, outputHeight_);
  }
  if (barsTone_) barsTone_->setToneLive(onProgram);
  if (wanted && !barsToneOnBus_) {
    sourceBus_->add(barsTone_);
    ::corevideo::core::nativeLogf("[bars-tone] on bus program=%d preview=%d wall=%d %dx%d\n",
                                  onProgram ? 1 : 0, onPreview ? 1 : 0, onWall ? 1 : 0, outputWidth_, outputHeight_);
  } else if (!wanted && barsToneOnBus_) {
    sourceBus_->remove(core::kBarsToneSourceId);
    ::corevideo::core::nativeLogf("[bars-tone] off bus\n");
  }
  barsToneOnBus_ = wanted;
}

void MediaCore::setBarsTone(const rpc::Json& command) {
  const rpc::Json* level = command.get("levelDbfs");
  if (!level || !level->isNumber()) {
    pushSceneWarningOnce(sceneValidationWarnings_, "set-bars-tone: levelDbfs must be -20 or -18");
    return;
  }
  const double dbfs = level->asNumber();
  if (dbfs != -20.0 && dbfs != -18.0) {
    pushSceneWarningOnce(sceneValidationWarnings_,
        "set-bars-tone: levelDbfs must be -20 or -18 (got " + std::to_string(dbfs) + ")");
    return;
  }
  barsToneLevelDbfs_ = dbfs;
  if (barsTone_) barsTone_->setToneLevelDbfs(dbfs);
}

void MediaCore::syncMediaTransportsDesired() {
  syncBarsToneDesired();
  if (!mediaTransports_ || !sourceBus_) return;
  // HAZARD, named rather than guessed at: the desired set is keyed by SOURCE
  // ID (`media:<assetId>` / `background:<assetId>`), so two routes carrying the
  // SAME mediaAssetId with DIFFERENT paths — the same bin row repointed on one
  // bus but not the other, or two rows that share an id by accident — collapse
  // to one entry and the LAST one written wins the path. MediaTransports then
  // sees a path change on an existing id and takes `Reopen`: a live Program
  // clip is retired and restarted from 0 on the OTHER bus's file. `loop` is
  // OR-ed (below) precisely because it has no single right answer either, but
  // a path cannot be OR-ed. Only the flags are safe to merge; if duplicate ids
  // with divergent paths ever become real, this needs a loud refusal, not a
  // silent last-write-wins.
  std::map<std::string, core::MediaTransportDesired> desired;
  // `held`: the rows of the incoming scene of a held cold Take. An id that the
  // outgoing Program scene or Preview did not already add is marked holdCued,
  // so a loop/background waits Cued (silent, on its first frame) and Resumes
  // from its beginning at the cut. One those buses carry keeps rolling.
  const auto rowFor = [&](const std::string& id, bool held) -> core::MediaTransportDesired& {
    const auto [it, inserted] = desired.try_emplace(id);
    if (inserted && held) it->second.holdCued = true;
    return it->second;
  };
  const auto addRoutes = [&](const std::vector<SceneRouteState>& routes, bool program, bool held = false) {
    for (const auto& r : routes) {
      if (r.mediaAssetId.empty() || r.mediaAssetPath.empty()) continue;
      if (modules::isStillImageMediaAsset(r.mediaAssetKind, r.mediaAssetPath)) continue;  // stills: the cache
      auto& d = rowFor("media:" + r.mediaAssetId, held);
      d.sourceId = "media:" + r.mediaAssetId;
      d.assetId = r.mediaAssetId;
      d.kind = r.mediaAssetKind;
      d.path = modules::normalizeMediaAssetPath(r.mediaAssetPath);
      d.loop = d.loop || r.mediaAssetLoop;
      (program ? d.onProgram : d.onPreview) = true;
    }
  };
  // A scene background always LOOPS, so it is live on either bus (except held,
  // above); its `playing` flag is deliberately not read (Task 4 deletes the field).
  const auto addBackground = [&](const SceneBackgroundState& bg, bool program, bool held = false) {
    if (!bg.enabled) return;
    auto& d = rowFor("background:" + bg.mediaAssetId, held);
    d.sourceId = "background:" + bg.mediaAssetId;
    d.assetId = bg.mediaAssetId;
    d.kind = bg.mediaAssetKind;
    d.path = modules::normalizeMediaAssetPath(bg.mediaAssetPath);
    d.loop = true;
    (program ? d.onProgram : d.onPreview) = true;
  };
  if (takeTransition_.waitingForColdMedia && !takeTransition_.coldReleaseDue) {
    // A Cued decoder prepares its first frame without feeding Program audio.
    // Keep outgoing media Live until the visual cut is actually released.
    // Outgoing and Preview first, so the incoming rows know which ids are
    // already rolling there (those are never holdCued).
    addRoutes(takeTransition_.outgoingRoutes, true);
    addBackground(takeTransition_.outgoingBackground, true);
    if (previewSceneActive_) {
      addRoutes(previewSceneRoutes_, false);
      addBackground(previewSceneBackground_, false);
    }
    addRoutes(sceneRoutes_, false, /*held=*/true);
    addBackground(sceneBackground_, false, /*held=*/true);
  } else {
    addRoutes(sceneRoutes_, true);
    addBackground(sceneBackground_, true);
    if (previewSceneActive_) {
      addRoutes(previewSceneRoutes_, false);
      addBackground(previewSceneBackground_, false);
    }
    // #1410: the OUTGOING scene is still on Program while a fade, dip or wipe
    // runs (and on the release tick of a cold hold, which still draws it), so
    // its clips stay Live on Program, rolling or held on their last frame, until
    // it leaves. Dropping them at the press restarted a clip going back to
    // Preview behind a frozen picture, and released one leaving both buses, so
    // a long fade drew its warming slate. advanceTakeTransition re-syncs when
    // the transition completes.
    if (takeTransition_.active || takeTransition_.coldReleaseDue) {
      addRoutes(takeTransition_.outgoingRoutes, true);
      addBackground(takeTransition_.outgoingBackground, true);
    }
  }
  std::vector<core::MediaTransportDesired> rows;
  rows.reserve(desired.size());
  for (auto& entry : desired) rows.push_back(std::move(entry.second));
  const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  for (const auto& change : mediaTransports_->apply(rows, nowNs)) {
    if (change.added) {
      sourceBus_->add(std::make_shared<core::MediaAssetSource>(change.sourceId, change.entry));
    } else {
      sourceBus_->remove(change.sourceId);
    }
  }
}

void MediaCore::setStillImageDecoderForTest(std::unique_ptr<modules::IStillImageDecoder> decoder,
                                            size_t cacheBudgetBytes) {
  stillMediaCache_ =
      std::make_unique<modules::StillMediaFrameCache>(std::move(decoder), cacheBudgetBytes, modules_.cpuSourcePreparation);
  syncStillMediaDesired();
}

void MediaCore::useZoomSourcesForTest(std::vector<std::shared_ptr<core::ISource>> sources) {
  defaultZoomSlate_ = false;
  if (!sourceBus_) return;
  for (const auto& id : sourceBus_->sourceIds()) {
    const auto* source = sourceBus_->sourceFor(id);
    if (source && source->descriptor().kind == "zoom-slate") sourceBus_->remove(id);
  }
  for (auto& source : sources) sourceBus_->add(std::move(source));
}

void MediaCore::addSourceForTest(std::shared_ptr<core::ISource> source) {
  // TEST-ONLY seam, called single-threaded directly by native/tests/ (no
  // JsonRpcServer, no coreMutex held). This is NOT a claim that sourceBus_ is
  // empty in production — since slices 1-2 it is not: live Zoom participants
  // (ZoomParticipantSource) and connected capture devices (CaptureDeviceSource)
  // both live on it during a real show. No lock is needed here because every
  // production access to sourceBus_ (sessionState()'s snapshot read and
  // renderSyntheticTick's ingest/sync) is already serialized by coreMutex,
  // held by the caller (JsonRpcServer's command/render dispatch) — this test
  // seam is safe only because it BYPASSES that serialization by construction
  // (it is the sole caller, run before any tick), not because the bus is
  // otherwise unused.
  if (sourceBus_) sourceBus_->add(std::move(source));
}

void MediaCore::setOverlayAsset(const rpc::Json& command) {
  const std::string overlayId = command.getString("overlayId", "overlay:" + std::to_string(overlayIds_.size() + 1));
  if (command.get("enabled") && !command.get("enabled")->asBool()) {
    overlayIds_.erase(overlayId);
    if (auto existing = overlayAssets_.find(overlayId); existing != overlayAssets_.end()) {
      const auto* requestedPhase = command.get("keyPhase");
      const bool explicitlyHidden = requestedPhase && requestedPhase->isString() &&
                                    requestedPhase->asString() == "hidden";
      if (explicitlyHidden) {
        // The shell already presented and timed the building-out phase. Its
        // final hidden command is a retirement acknowledgement, not a request
        // to start another native build-out.
        overlayAssets_.erase(existing);
        overlayCount_ = static_cast<int>(overlayIds_.size());
        return;
      }
      // Animate the overlay out rather than dropping it instantly; the render
      // tick retires it once the building-out animation has settled. Only START the
      // build-out once: the shell re-sends enabled=false on every sync while the key is
      // hidden, and resetting keyProgress each time restarted the slide-out every tick =
      // a "double bounce" when the operator takes the lower third out. If it is already
      // building out, leave it alone so it plays once and retires.
      if (existing->second.keyPhase != "building-out") {
        existing->second.keyPhase = "building-out";
        existing->second.keyProgress = 0.f;
      }
      existing->second.retireAfterBuildOut = true;
    }
    overlayCount_ = static_cast<int>(overlayIds_.size());
    return;
  }

  overlayIds_.insert(overlayId);
  auto& asset = overlayAssets_[overlayId];
  const bool isNew = asset.overlayId.empty();
  asset.overlayId = overlayId;
  if (isNew) {
    asset.insertionOrder = overlayInsertionCounter_++;
    // A freshly enabled overlay animates in.
    asset.keyPhase = "building-in";
    asset.keyProgress = 0.f;
  }
  asset.retireAfterBuildOut = false;
  asset.text = command.getString("text", asset.text);
  asset.imageUri = command.getString("imageUri", asset.imageUri);
  asset.sourceId = command.getString("sourceId", asset.sourceId);
  asset.sourceName = command.getString("sourceName", asset.sourceName);
  asset.position = command.getString("position", asset.position);
  asset.title = command.getString("title", asset.title);
  asset.org = command.getString("org", asset.org);
  asset.keyPosition = command.getString("keyPosition", asset.keyPosition);
  asset.keyer = command.getString("keyer", asset.keyer);
  asset.buildInMs = clampIntValue(static_cast<int>(command.getNumber("buildInMs", asset.buildInMs)), 50, 2000);
  asset.buildOutMs = clampIntValue(static_cast<int>(command.getNumber("buildOutMs", asset.buildOutMs)), 50, 2000);
  // An explicit keyPhase from the command overrides the auto in/out animation.
  if (const auto* phase = command.get("keyPhase"); phase && phase->isString()) {
    const std::string requested = phase->asString();
    if (requested != asset.keyPhase) {
      asset.keyPhase = requested;
      asset.keyProgress = 0.f;
    }
  }
  overlayCount_ = static_cast<int>(overlayIds_.size());
}

std::vector<modules::SourceVideoDemand> MediaCore::browserProgramDemands(const std::vector<SceneRouteState>& onAir) {
  std::vector<modules::SourceVideoDemand> demands;
  for (const auto& route : onAir) {
    // A browser source composited by a capture-input route. A Web page graphic
    // keyed on air reaches the core the same way (the shell's
    // BrowserOverlayProgramService adds its route), so it counts too.
    if (route.mode != "capture-input" || !route.mediaAssetId.empty() || route.captureDeviceId.rfind("browser:", 0) != 0) {
      continue;
    }
    const std::string id = "capture:" + route.captureDeviceId;
    if (std::any_of(demands.begin(), demands.end(), [&id](const auto& demand) { return demand.sourceId == id; })) continue;
    demands.push_back({id, modules::SourceVideoConsumer::Program, "program", modules::SourceVideoRepresentation::Gpu});
  }
  return demands;
}

void MediaCore::startProgramOutput(const rpc::Json& command) {
  if (const rpc::Json* streamProfile = command.get("streamOutputProfile"); streamProfile && streamProfile->isObject()) {
    // #1612: the stream render size is the STREAM's, never the canvas. This used
    // to write outputWidth_/outputHeight_ (the Program canvas) on every sync that
    // carried an output, right after set-output-profile wrote the canvas: Program
    // ran at the stream size while Settings showed the canvas, and a 4K stream
    // profile with a 1080p Program sent YouTube a black picture.
    if (streamProfile->get("width") && streamProfile->get("height")) {
      streamOutputWidth_ = clampIntValue(static_cast<int>(streamProfile->getNumber("width", 1920)), 320, 3840) & ~1;
      streamOutputHeight_ = clampIntValue(static_cast<int>(streamProfile->getNumber("height", 1080)), 180, 2160) & ~1;
    }
    outputFps_ = clampIntValue(static_cast<int>(streamProfile->getNumber("fps", outputFps_)), 1, 120);
    outputTargetBitrateMbps_ = std::max(0.5, std::min(80.0, streamProfile->getNumber("targetBitrateMbps", outputTargetBitrateMbps_)));
    streamVideoCodec_ = normalizeVideoCodec(streamProfile->getString("codec", streamVideoCodec_), streamVideoCodec_);
  }
  if (const rpc::Json* recordingProfile = command.get("recordingOutputProfile"); recordingProfile && recordingProfile->isObject()) {
    applyRecordingProfile(
        *recordingProfile,
        recordingOutputWidth_,
        recordingOutputHeight_,
        recordingOutputFps_,
        recordingTargetBitrateMbps_,
        recordingVideoCodec_);
  }
  outputDestinations_ = command.getStringArray("destinations");
  outputDestinationSettings_ = readOutputDestinationSettings(command);
  for (auto& destination : outputDestinationSettings_) {
    destination.programBufferFrames = modules_.compositor->programBufferFrames();
    // #1612: every stream sender encodes at the stream render size, scaled from
    // whatever size Program renders (a destination's own size wins).
    const bool streamProtocol = destination.id == "rtmp" || destination.id == "srt" || destination.id == "hls" ||
        destination.protocol == "rtmp" || destination.protocol == "rtmps" || destination.protocol == "srt" ||
        destination.protocol == "hls";
    if (streamProtocol && !destination.sizeExplicit) {
      destination.width = streamOutputWidth_;
      destination.height = streamOutputHeight_;
    }
    if (destination.id == "rtmp" || destination.protocol == "rtmp" || destination.protocol == "rtmps") {
      // #606: the destination's own field wins, as it already does for SRT. The stream
      // profile only fills what the destination left unset. This used to overwrite all
      // three unconditionally, so a caller asking for H.265 per destination got H.264
      // with no refusal and no warning: the silent-downgrade path the sender's own
      // refusal rule never saw, because H.264 is what the sender was asked for.
      if (!destination.fpsExplicit) destination.fps = outputFps_;
      if (!destination.targetBitrateExplicit) destination.targetBitrateMbps = outputTargetBitrateMbps_;
      if (!destination.videoCodecExplicit) {
        destination.videoCodec = streamVideoCodec_;
      } else if (destination.videoCodec != streamVideoCodec_) {
        ::corevideo::core::nativeLogf(
            "[output] destination %s keeps videoCodec=%s; streamOutputProfile says %s and does not override a destination's own codec\n",
            destination.id.c_str(), destination.videoCodec.c_str(), streamVideoCodec_.c_str());
      }
    }
  }
  if (command.get("isoSourceIds") || command.get("isoParticipantIds")) {
    recordingIsoParticipantIds_ = readIsoSourceIds(command);
  }
  // #466 / T2.9. "stopping" still OWNS the generation. A recording's Stop
  // barrier finalizes on the generation it recorded on, and publishes the
  // terminal lifecycle there. Treating "stopping" as released let a repeated
  // start-program-output carrying only the remaining stream destination call
  // encoder->start(), bump the sink generation and reset the snapshot — so the
  // barrier finalized the file correctly and had nowhere to report it, leaving
  // recording.status at "stopping" for the rest of the show. Ownership ends
  // when the barrier publishes a terminal state, not when Stop is requested.
  // It also stops the stream eating a needless reconnect and keyframe every
  // time the operator stops Record.
  const bool recordingOwnsEncoderGeneration =
      recordingStatus_ == "recording" || recordingStatus_ == "stopping";
  if (!recordingOwnsEncoderGeneration) {
    // Encoder module mutation: guard against the audio/output worker's concurrent
    // encoder->submit/session in runAudioOutputWork. coreMutex(outer)â†’this(inner).
    std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
    if (!dynamic_cast<modules::AsyncEncoderSink*>(modules_.encoder.get())) audioLock.lock();
    // #1644: the recording output stays ARMED (outputDestinations_ keeps it) but
    // no writer opens until start-recording-session. A writer opened here never
    // got Program audio (recordingActive needs a session): its MP4 sink held
    // ~1.8 GB of raw 1080p60 video over 15 s, then failed preparation. In the
    // shell's batch (start-program-output + start-recording-session) it also cost
    // an extra writer open/close at every Record. The encoder starts with the
    // stream destinations only. One case skips it: the list armed ONLY recording
    // and the encoder runs no stream, so there is nothing to start or stop (and
    // the previous take's terminal state stays visible). An empty list, or a
    // stream being removed, still resets the encoder as before.
    const auto requested = command.getStringArray("destinations");
    auto encoderDestinations = requested;
    encoderDestinations.erase(std::remove(encoderDestinations.begin(), encoderDestinations.end(), "recording"),
                              encoderDestinations.end());
    const auto running = modules_.encoder->session().destinations;
    const bool encoderRunsStream = std::any_of(running.begin(), running.end(),
                                               [](const std::string& destination) { return destination != "recording"; });
    const bool onlyArmsRecording = !requested.empty() && encoderDestinations.empty();
    if (!onlyArmsRecording || encoderRunsStream) {
      configureEncoderRecordingRequest();
      modules_.encoder->start(encoderDestinations, recordingIsoParticipantIds_);
    }
  }
  // start-program-output is a repeated desired-state assertion. Once a recording
  // owns the encoder generation, restarting here closes and recreates every
  // Program/ISO writer. Scene, Preview, Take, and roster sync must only update
  // output routing while the active recording generation keeps running.
  if (encoderLifecycleStatus_ == "idle" || encoderLifecycleStatus_ == "prepared" || encoderLifecycleStatus_ == "stopped") {
    encoderLifecycleStatus_ = "encoding";
    encoderLastTransition_ = "Program output encoder session started.";
  }
  // In the live server the render thread (which now does the program-frame readback
  // once output is active) + the audio/output worker produce the frame/encode; the
  // command-thread render here would only repeat a blocking CPU readback under
  // coreMutex (a [cmd] held-lock blip). Render synchronously ONLY for direct/test
  // callers (no worker) so applyCommand still returns a frame-fresh snapshot.
  if (!audioWorkerActive_) {
    renderSyntheticTick();
  }
}

void MediaCore::prepareEncoderSession(const rpc::Json& command) {
  encoderLifecycleStatus_ = "prepared";
  encoderPreparedAtMs_ = command.get("preparedAtMs") ? command.get("preparedAtMs")->asNumber() : encoderPreparedAtMs_;
  encoderLastTransition_ = command.getString("reason", "Program output encoder session prepared.");
}

void MediaCore::startEncoderSession(const rpc::Json& command) {
  encoderLifecycleStatus_ = "encoding";
  encoderStartedAtMs_ = command.get("startedAtMs") ? command.get("startedAtMs")->asNumber() : encoderStartedAtMs_;
  encoderLastTransition_ = "Program output encoder session started.";
}

void MediaCore::stopEncoderSession(const rpc::Json& command) {
  encoderLifecycleStatus_ = "stopped";
  encoderStoppedAtMs_ = command.get("stoppedAtMs") ? command.get("stoppedAtMs")->asNumber() : encoderStoppedAtMs_;
  encoderLastTransition_ = command.getString("reason", "Program output encoder session stopped.");
  outputDestinations_.clear();
  outputDestinationSettings_.clear();
}

void MediaCore::failOutputSender(const rpc::Json& command) {
  // Asynchronous sender owns its command lane; synchronous adapters retain serialization.
  std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
  if (!dynamic_cast<modules::AsyncOutputSender*>(modules_.outputSender.get())) audioLock.lock();
  modules_.outputSender->fail(command.getString("destination"), command.getString("message", "Output sender failed."), command.get("failedAtMs") ? command.get("failedAtMs")->asNumber() : 0);
}

void MediaCore::recoverOutputSender(const rpc::Json& command) {
  // Asynchronous sender owns its command lane; synchronous adapters retain serialization.
  std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
  if (!dynamic_cast<modules::AsyncOutputSender*>(modules_.outputSender.get())) audioLock.lock();
  modules_.outputSender->recover(command.getString("destination"), command.get("recoveredAtMs") ? command.get("recoveredAtMs")->asNumber() : 0, command.getString("reason", ""));
}

void MediaCore::setRecordingTargets(const rpc::Json& command) {
  recordingTargetFolder_ = command.getString("targetFolder", recordingTargetFolder_);
  recordingFilenamePrefix_ = command.getString("filenamePrefix", recordingFilenamePrefix_);
  recordingFormat_ = command.getString("format", recordingFormat_);
  recordingQuality_ = command.getString("quality", recordingQuality_);
  recordingTargetBitrateMbps_ = std::max(0.5, std::min(80.0, command.getNumber("targetBitrateMbps", recordingTargetBitrateMbps_)));
  recordingAudioBitrateKbps_ =
      std::max(32, std::min(512, static_cast<int>(command.getNumber("audioBitrateKbps", recordingAudioBitrateKbps_))));
  if (const rpc::Json* renderProfile = command.get("renderProfile"); renderProfile && renderProfile->isObject()) {
    applyRecordingProfile(
        *renderProfile,
        recordingOutputWidth_,
        recordingOutputHeight_,
        recordingOutputFps_,
        recordingTargetBitrateMbps_,
        recordingVideoCodec_);
  }
  if (command.get("isoSourceIds") || command.get("isoParticipantIds")) {
    recordingIsoParticipantIds_ = readIsoSourceIds(command);
  }
  if (command.get("writeQueueDepth")) {
    const auto value = command.getNumber("writeQueueDepth", 0);
    std::vector<std::string> ids;
    for (const auto& id : recordingIsoParticipantIds_) ids.push_back(normalizeIsoSourceId(id));
    const int width = recordingOutputWidth_ > 0 ? recordingOutputWidth_ : outputWidth_;
    const int height = recordingOutputHeight_ > 0 ? recordingOutputHeight_ : outputHeight_;
    const bool nv12 = (modules_.compositor && modules_.compositor->suppliesProgramNv12() && width == 1920 && height == 1080) ||
                      programSizeNv12Recording(width, height);
    if (value >= 4 && value <= 30 && value == std::floor(value) &&
        modules::RecordingQueuePolicy::accepts(static_cast<int>(value), width, height, nv12, ids)) {
      recordingWriteQueueDepth_ = static_cast<int>(value);
      recordingQueueSettingWarning_.clear();
    } else {
      recordingQueueSettingWarning_ = "Recording queue depth refused: use 4–30 frames within the 512 MiB recording retention budget. Previous depth retained.";
    }
  }
  {
    // encoder->configureRecording mutation: guard against the worker's encoder use.
    std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
    if (!dynamic_cast<modules::AsyncEncoderSink*>(modules_.encoder.get())) audioLock.lock();
    configureEncoderRecordingRequest();
  }
}

void MediaCore::startRecordingSession(const rpc::Json& command) {
  // IDEMPOTENT per sessionId. start-recording-session rides the shell's
  // REPEATING sync channel (BuildSyncCommands emits it on every batch while
  // recording), and this handler used to restart the writer — new session
  // folder, new MP4, all counters reset — on every delivery. With Magic Scene
  // auto-direct flipping the preview scene ~1/s, a live meeting produced ONE
  // 1-second recording shard PER SECOND (193 folders in ~3 minutes, none
  // playable as a show). A repeated start for the session that is ALREADY
  // recording is the sync channel re-asserting state, not an operator action:
  // drop it. A stop (or a different sessionId) still restarts normally —
  // matching the dedup-by-signature law every other repeated command follows.
  const auto incomingSessionId = command.getString("sessionId", "");
  if (const auto reason = recordingEncoderUnavailableReason(); !reason.empty()) {
    // #762: a stub encoder in a real build must not look like a recording.
    recordingSessionId_ = incomingSessionId;
    recordingStatus_ = "failed";
    recordingWriterStatus_ = "failed";
    recordingError_ = reason;
    recordingLastFailure_ = reason;
    ++recordingFailureCount_;
    return;
  }
  if (recordingStatus_ == "recording" && !incomingSessionId.empty() &&
      incomingSessionId == recordingSessionId_) {
    static std::map<std::string, std::int64_t> s_dedupLogCount;
    if (s_dedupLogCount[incomingSessionId]++ == 0) {
      ::corevideo::core::nativeLogf("[recording] start-recording-session '%s' repeated while already "
                   "recording — deduped (the writer keeps its session)\n",
                   incomingSessionId.c_str());
    }
    return;
  }
  recordingCaptureEpoch100ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  setRecordingTargets(command);
  recordingSessionId_ = command.getString("sessionId", recordingSessionId_.empty() ? "native-recording-session" : recordingSessionId_);
  recordingStartedAtMs_ = command.get("startedAtMs") ? command.get("startedAtMs")->asNumber() : recordingStartedAtMs_;
  recordingFailureCount_ = 0;
  recordingRecoveryCount_ = 0;
  recordingStatus_ = "recording";
  recordingWriterStatus_ = "writing";
  recordingError_.clear();
  recordingWarning_.clear();
  recordingLastFailure_.clear();
  recordingLastRecovery_.clear();
  {
    // Encoder module mutation (configureRecording + session + start): guard against
    // the worker's encoder use. setRecordingTargets above locked+released its own
    // configure call (not nested); this is a fresh, non-nested acquisition.
    std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
    if (!dynamic_cast<modules::AsyncEncoderSink*>(modules_.encoder.get())) audioLock.lock();
    configureEncoderRecordingRequest();
    auto encoderSession = modules_.encoder->session();
    auto destinations = encoderSession.destinations;
    if (std::find(destinations.begin(), destinations.end(), "recording") == destinations.end()) {
      destinations.push_back("recording");
    }
    modules_.encoder->start(destinations, recordingIsoParticipantIds_);
  }
  if (encoderLifecycleStatus_ != "encoding") {
    encoderLifecycleStatus_ = "encoding";
    encoderLastTransition_ = "Recording session started encoder.";
  }
  // See startProgramOutput: skip the redundant blocking command-thread render in the
  // live server (worker + render thread own it); keep it for direct/test callers.
  if (!audioWorkerActive_) {
    renderSyntheticTick();
  }
}

void MediaCore::stopRecordingSession(const rpc::Json& command) {
  // Desired-state synchronization also sends Stop before any recording exists.
  // That idle assertion has no barrier/lifecycle to complete and must not claim
  // finalization or take ownership of the shared encoder generation (#859).
  std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
    if (!dynamic_cast<modules::AsyncEncoderSink*>(modules_.encoder.get())) audioLock.lock();
  const auto before = modules_.encoder->session();
  const bool sinkHasRecording = before.lifecycle.has_value() ||
      std::find(before.destinations.begin(), before.destinations.end(), "recording") != before.destinations.end();
  if (recordingStatus_ == "stopped" && recordingSessionId_.empty() && !sinkHasRecording) return;

  // A real Stop begins finalization; only the writer's observed result can
  // claim completion. AsyncEncoderSink owns its FIFO barrier and terminal state.
  recordingStatus_ = "stopping";
  recordingWriterStatus_ = "finalizing";
  recordingWarning_ = command.getString("reason", "");
  modules_.encoder->stopRecording();
  const auto after = modules_.encoder->session();
  // Synchronous sinks have no lifecycle callback. Their returned stopped state
  // is completion evidence; do not leave the fallback stuck in finalizing.
  if (!after.lifecycle && after.recordingStatus == "stopped") {
    recordingStatus_ = "stopped";
    recordingWriterStatus_ = "stopped";
  }
}

void MediaCore::failRecordingSession(const rpc::Json& command) {
  recordingStatus_ = "failed";
  recordingWriterStatus_ = "failed";
  recordingError_ = command.getString("message", "Recording writer failed.");
  recordingLastFailure_ = recordingError_;
  ++recordingFailureCount_;
}

void MediaCore::recoverRecordingSession(const rpc::Json& command) {
  recordingStatus_ = "recording";
  recordingWriterStatus_ = "writing";
  recordingError_.clear();
  recordingWarning_ = command.getString("reason", recordingWarning_);
  recordingLastRecovery_ = recordingWarning_;
  ++recordingRecoveryCount_;
}

void MediaCore::configureEncoderRecordingRequest() {
  // PRECONDITION: the caller holds audioOutputMutex_ (this mutates encoder state via
  // modules_.encoder->configureRecording). All callers â€” startProgramOutput,
  // setRecordingTargets, startRecordingSession â€” acquire it around the call.
  modules::RecordingSessionRequest request;
  request.captureEpoch100ns = recordingCaptureEpoch100ns_;
  request.writeQueueDepth = recordingWriteQueueDepth_;
  request.sessionId = recordingSessionId_.empty() ? "native-recording-session" : recordingSessionId_;
  request.targetFolder = recordingTargetFolder_;
  request.filenamePrefix = recordingFilenamePrefix_;
  request.format = recordingFormat_;
  request.quality = recordingQuality_;
  request.isoParticipantIds = recordingIsoParticipantIds_;
  // ISO-1: canonical id + roster display name per selected source, so the writer
  // names files ISO-01-<SafeName>.mp4 (spec §5) instead of a per-meeting id.
  request.isoSources.clear();
  request.isoSources.reserve(recordingIsoParticipantIds_.size());
  const auto zoomNames = zoomEngineConfigured() ? zoomEngineRuntime_->participantDisplayNames() : nullptr;
  const auto [zoomWidth, zoomHeight] = zoomEngineRuntime_->cameraMaxDimensions();
  for (const auto& rawId : recordingIsoParticipantIds_) {
    const std::string sourceId = normalizeIsoSourceId(rawId);
    // ISO-3: hasAudio is the capture audio-pairing decision — a pure-video
    // capture source gets a VIDEO-ONLY ISO (no all-silence AAC track).
    const bool isZoomCamera = sourceId.rfind("zoom:", 0) == 0;
    request.isoSources.push_back({sourceId, resolveIsoDisplayName(sourceId, zoomNames.get()),
                                  isoSourceHasAudio(sourceId), isZoomCamera ? zoomWidth : 0,
                                  isZoomCamera ? zoomHeight : 0});
  }
  request.width = recordingOutputWidth_ > 0 ? recordingOutputWidth_ : (lastProgramFrame_.width > 0 ? lastProgramFrame_.width : outputWidth_);
  request.height = recordingOutputHeight_ > 0 ? recordingOutputHeight_ : (lastProgramFrame_.height > 0 ? lastProgramFrame_.height : outputHeight_);
  request.fps = recordingOutputFps_ > 0 ? recordingOutputFps_ : outputFps_;
  request.videoCodec = normalizeVideoCodec(recordingVideoCodec_, "h264");
  request.audioCodec = "aac";
  request.audioBitrateKbps = std::max(32, std::min(512, recordingAudioBitrateKbps_));
  request.targetBitrateMbps = static_cast<int>(std::max(1.0, recordingTargetBitrateMbps_));
  // Mux the program from the full-resolution NV12 tap instead of the 320x180
  // preview thumbnail (the corner-tile defect). The 1080p tap is a dedicated
  // 1920x1080 scale-blit, so it serves a 1080p recording only.
  request.programNv12 = modules_.compositor && modules_.compositor->suppliesProgramNv12() &&
                        request.width == 1920 && request.height == 1080;
  // #1521 / #1612: every other size records from the Program buffer's sized NV12,
  // made at THIS recording's size and scaled from whatever size Program renders
  // (canvas-and-output-sizes.md). Only a compositor without the buffer falls back.
  request.programSizeNv12 = programSizeNv12Recording(request.width, request.height);
  recordingProgramSizeNv12_ = request.programSizeNv12;
  recordingProgramSizeNv12Width_ = request.programSizeNv12 ? request.width : 0;
  recordingProgramSizeNv12Height_ = request.programSizeNv12 ? request.height : 0;
  modules_.encoder->configureRecording(request);
}

std::vector<std::string> MediaCore::readIsoSourceIds(const rpc::Json& command) const {
  // Prefer the ISO-1 scheme-qualified list; fall back to the legacy bare-id list.
  if (command.get("isoSourceIds")) {
    return command.getStringArray("isoSourceIds");
  }
  return command.getStringArray("isoParticipantIds");
}

std::string MediaCore::normalizeIsoSourceId(const std::string& rawId) {
  if (rawId.empty() || rawId.find(':') != std::string::npos) {
    return rawId;  // already scheme-qualified (zoom:/capture:/media:)
  }
  return "zoom:" + rawId;  // bare id = a Zoom participant (back-compat)
}

std::string MediaCore::tilesMemberDisplayName(const std::string& sourceId) const {
  const bool isZoom = sourceId.rfind("zoom:", 0) == 0;
  const std::string key = isZoom ? sourceId.substr(5) : sourceId;
  if (const auto it = sourcePolicies_.find(key); it != sourcePolicies_.end() && !it->second.displayName.empty()) {
    return it->second.displayName;
  }
  if (isZoom && renderEngineInputs_.engineConfigured && renderEngineInputs_.valid) {
    for (const auto& participant : renderEngineInputs_.floorRoster) {
      if (participant.id != 0 && std::to_string(participant.id) == key) {
        return participant.displayName;
      }
    }
  }
  return {};
}

std::string MediaCore::resolveIsoDisplayName(
    const std::string& sourceId, const modules::ZoomParticipantDisplayNames* zoomNames) const {
  // Strip the scheme to get the underlying id.
  const auto colon = sourceId.find(':');
  const std::string scheme = colon == std::string::npos ? "" : sourceId.substr(0, colon);
  const std::string bareId = colon == std::string::npos ? sourceId : sourceId.substr(colon + 1);
  if (scheme == "zoom" || scheme.empty()) {
    if (zoomEngineConfigured()) {
      // Roster changes can precede the next display tick. Use one immutable
      // name view for this recording request without taking the engine mutex.
      if (zoomNames) {
        const auto participant = zoomNames->find(bareId);
        if (participant != zoomNames->end()) {
          return participant->second.empty() ? "Zoom User " + bareId : participant->second;
        }
      }
    } else {
      const auto snapshot = zoomSnapshot();
      if (const rpc::Json* participants = snapshot.get("participants"); participants && participants->isArray()) {
        for (const auto& participant : participants->asArray()) {
          if (participant.getString("userId") == bareId) {
            const std::string name = participant.getString("displayName");
            if (!name.empty()) {
              return name;
            }
          }
        }
      }
    }
  } else if (scheme == "capture") {
    // ISO-3: a capture source id is `capture:<deviceId>` (UVC / screen / window)
    // or `capture:browser:<n>`. Resolve the friendly device name so post sees
    // `ISO-NN-<CameraName>.mp4`, not a hashed device id. Browser sources carry a
    // URL; the rest are enumerated capture devices (match by id OR OS device id).
    if (bareId.rfind("browser:", 0) == 0) {
      for (const auto& item : browserSources_->telemetry()) {
        if ("browser:" + item.id == bareId && !item.url.empty()) {
          return item.url;  // sanitized to a safe fragment at file-open
        }
      }
    }
    if (modules_.captureDevice) {
      for (const auto& device : modules_.captureDevice->enumerate()) {
        if ((device.id == bareId || device.nativeDeviceId == bareId) && !device.name.empty()) {
          return device.name;
        }
      }
    }
    // Fall back to a paired audio device name if one was configured (a capture
    // card that presents only through its audio input still reads better named).
    for (const auto& source : captureAudioSources_) {
      if (source.captureDeviceId == bareId && !source.audioDeviceName.empty()) {
        return source.audioDeviceName;
      }
    }
  }
  return bareId.empty() ? sourceId : bareId;
}

bool MediaCore::isoSourceHasAudio(const std::string& sourceId) const {
  const auto colon = sourceId.find(':');
  const std::string scheme = colon == std::string::npos ? "" : sourceId.substr(0, colon);
  const std::string bareId = colon == std::string::npos ? sourceId : sourceId.substr(colon + 1);
  // A Zoom participant always carries its own isolate_audio stem (silence-filled
  // when gated) — the ISO-2 self-contained-A+V shape.
  if (scheme == "zoom" || scheme.empty()) {
    return true;
  }
  // ISO-3 capture: audio only when the operator paired a real audio input to
  // THIS capture device (Elgato-class embedded audio, or a mic assigned to the
  // camera). A pure camera (no paired audio) and browser sources (no page audio
  // in BR-1) → VIDEO-ONLY ISO, no all-silence AAC track.
  if (scheme == "capture") {
    for (const auto& source : captureAudioSources_) {
      if (source.captureDeviceId == bareId && source.audioSourceKind != "none" &&
          !source.audioDeviceId.empty()) {
        return true;
      }
    }
  }
  return false;
}



void MediaCore::syncParticipantAudioMix(const rpc::Json& command) {
  audioLimiterEnabled_ = !command.get("limiterEnabled") || command.get("limiterEnabled")->asBool();
  // Mastering chain (docs/mastering-chain-spec.md M1) - settings ride the same
  // sync command; telemetry (ride dB) goes OUT via the snapshot, never echoed
  // back into settings (law 5).
  if (const rpc::Json* mastering = command.get("mastering")) {
    modules::MasteringParams params;
    params.enabled = mastering->get("enabled") && mastering->get("enabled")->asBool();
    if (const auto* v = mastering->get("targetLufs")) params.targetLufs = v->asNumber();
    if (const auto* v = mastering->get("ceilingDbfs")) params.ceilingDbfs = v->asNumber();
    if (const auto* v = mastering->get("glueAmount")) params.glueAmount = v->asNumber();
    if (const auto* v = mastering->get("maxRideDb")) params.maxRideDb = v->asNumber();
    if (const auto* v = mastering->get("inputGainDb")) params.inputGainDb = v->asNumber();
    if (const auto* v = mastering->get("highPassHz")) params.highPassHz = v->asNumber();
    if (const auto* v = mastering->get("lowPassHz")) params.lowPassHz = v->asNumber();
    if (const auto* v = mastering->get("lowShelfDb")) params.lowShelfDb = v->asNumber();
    if (const auto* v = mastering->get("presenceDb")) params.presenceDb = v->asNumber();
    if (const auto* v = mastering->get("highShelfDb")) params.highShelfDb = v->asNumber();
    if (const auto* v = mastering->get("stereoWidth")) params.stereoWidth = v->asNumber();
    // B1 glue dynamics + multiband (master-vst-round2-spec §B1). Absent fields
    // keep the struct defaults, which equal the pre-B1 fixed values.
    if (const auto* v = mastering->get("glueRatio")) params.glueRatio = v->asNumber();
    if (const auto* v = mastering->get("glueAttackMs")) params.glueAttackMs = v->asNumber();
    if (const auto* v = mastering->get("glueReleaseMs")) params.glueReleaseMs = v->asNumber();
    if (const auto* v = mastering->get("glueMakeupDb")) params.glueMakeupDb = v->asNumber();
    if (const auto* v = mastering->get("glueMultiband")) params.glueMultiband = v->asBool();
    if (const auto* v = mastering->get("glueBandLowDb")) params.glueBandLowDb = v->asNumber();
    if (const auto* v = mastering->get("glueBandMidDb")) params.glueBandMidDb = v->asNumber();
    if (const auto* v = mastering->get("glueBandHighDb")) params.glueBandHighDb = v->asNumber();
    if (params.enabled != masteringParams_.enabled || params.targetLufs != masteringParams_.targetLufs) {
      ::corevideo::core::nativeLogf("[mastering] enabled=%d target=%.1f ceiling=%.1f glue=%.2f maxRide=%.1f\n",
                   params.enabled ? 1 : 0, params.targetLufs, params.ceilingDbfs, params.glueAmount,
                   params.maxRideDb);
    }
    masteringParams_ = params;
  }
  const rpc::Json* channels = command.get("channels");
  // HOLD-LAST guard (same measured shell churn as the routing matrix): an
  // empty channel list mid-show would strip gain/pan/inserts off live audio
  // for a tick. Hold the last non-empty list; adopt empty only if it persists.
  const bool incomingEmpty = !channels || !channels->isArray() || channels->asArray().empty();
  if (incomingEmpty && !audioChannels_.empty()) {
    ++emptyMixSyncStreak_;
    if (emptyMixSyncStreak_ < 25) {
      return;
    }
  }
  if (!incomingEmpty) {
    emptyMixSyncStreak_ = 0;
  } else {
    previousAudioChannels_.clear();
    absentMixChannelStreaks_.clear();
  }

  audioChannels_.clear();
  if (!channels || !channels->isArray()) {
    return;
  }
  for (const auto& channel : channels->asArray()) {
    ParticipantAudioChannelInput input;
    input.participantId = channel.getString("participantId");
    // `inputLevel` is deliberately NOT read (#764): the strip meters off the
    // measured PCM, never off a level the shell sends.
    input.muted = channel.get("muted") && channel.get("muted")->asBool();
    input.noiseSuppression = channel.get("noiseSuppression") && channel.get("noiseSuppression")->asBool();
    if (const rpc::Json* manualGain = channel.get("manualGainDb")) {
      input.manualGainDb = std::max(-24.0, std::min(24.0, manualGain->asNumber()));
      input.hasManualGain = true;
    }
    if (const rpc::Json* pan = channel.get("pan")) {
      input.pan = std::max(-1.0, std::min(1.0, pan->asNumber()));
    }
    input.solo = channel.get("solo") && channel.get("solo")->asBool();
    input.pluginInserts = channel.getStringArray("pluginInserts");
    // C5b: per-insert parameter overrides (gate threshold, EQ freqs, comp
    // ratioâ€¦). Unknown keys are carried and ignored by the chain.
    if (const rpc::Json* settings = channel.get("insertSettings"); settings != nullptr && settings->isObject()) {
      for (const auto& [insertName, params] : settings->asObject()) {
        if (!params.isObject()) {
          continue;
        }
        auto& target = input.insertSettings[insertName];
        for (const auto& [key, value] : params.asObject()) {
          if (value.isNumber()) {
            target[key] = value.asNumber();
          }
        }
      }
    }
    if (!input.participantId.empty()) {
      audioChannels_.push_back(std::move(input));
    }
  }
  // PER-CHANNEL hold-last (same measured partial-sync churn as the routing
  // matrix): a channel absent from this sync keeps its previous gain/pan/
  // inserts until the absence persists; present channels take the new values.
  {
    std::set<std::string> incomingChannels;
    for (const auto& channel : audioChannels_) {
      incomingChannels.insert(channel.participantId);
      absentMixChannelStreaks_.erase(channel.participantId);
    }
    for (const auto& previous : previousAudioChannels_) {
      if (incomingChannels.find(previous.participantId) != incomingChannels.end()) {
        continue;
      }
      if (absentMixChannelStreaks_[previous.participantId] < 25) {
        audioChannels_.push_back(previous);
      }
    }
    for (auto it = absentMixChannelStreaks_.begin(); it != absentMixChannelStreaks_.end();) {
      if (incomingChannels.find(it->first) == incomingChannels.end()) {
        ++it->second;
      }
      it = it->second > 30 ? absentMixChannelStreaks_.erase(it) : std::next(it);
    }
    previousAudioChannels_ = audioChannels_;
  }
  // Fast meters: one full strip meter per strip (~1.3 MB of loudness rings
  // each) is allocated HERE, on the command thread, never on the 20 ms audio
  // worker. The board reuses meters and never frees them.
  audioMeterBoard_->reserveStripMeters(audioChannels_.size() + audioReturns_.size(),
                                       modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000);
  // Audio-only command: in the live server the audio/output worker re-mixes on its
  // own cadence, so the command thread must not run a blocking render+readback here.
  // Direct/test callers (no worker) render synchronously so the returned snapshot
  // reflects the new mix immediately.
  if (!audioWorkerActive_) {
    renderSyntheticTick();
  }
}

// Virtual Camera (docs/virtual-camera-spec.md V2): enable/disable the system
// webcam output. On enable the publisher creates the SHM slot and (Windows dev
// build) registers MFCreateVirtualCamera; the output tick then publishes the
// program frame as NV12. Idempotent.
void MediaCore::syncVirtualCamera(const rpc::Json& command) {
  const bool on = !command.get("on") || command.get("on")->asBool();
  // The DLL's media type is FIXED at 1920x1080@60 NV12 (MediaSource.h). The
  // publisher MUST write that exact size or the DLL rejects the frame on a dims
  // mismatch and falls back to the slate. So we ignore any width/height/fps the
  // shell sends and pin the vcam to the DLL's native format. (If we ever make the
  // DLL media type dynamic, thread the negotiated size back here instead.)
  const int width = 1920;
  const int height = 1080;
  const int fps = 60;
  const bool mirror = command.get("mirror") && command.get("mirror")->asBool();
  const std::string deviceName = command.get("deviceName") ? command.get("deviceName")->asString() : "";

  virtualCamera_->setMirror(mirror);
#if defined(__APPLE__)
  // macOS: the Mac backend's mirrorAppliedUpstream() contract — the mirror is
  // done on the GPU inside the compositor's NV12 tap (roadmap M9.2). Default
  // no-op on any compositor without that tap.
  if (modules_.compositor) modules_.compositor->setVcamMirror(mirror);
#endif
  virtualCamera_->setFramerEnabled(command.get("framerEnabled") && command.get("framerEnabled")->asBool());
  virtualCamera_->setDeviceName(deviceName);
  if (on && !virtualCameraEnabled_) {
    virtualCamera_->start(width, height, fps);
    virtualCameraEnabled_ = true;
    ::corevideo::core::nativeLogf("[virtualcam] enable requested %dx%d@%d mirror=%d\n", width, height, fps,
                 mirror ? 1 : 0);
  } else if (!on && virtualCameraEnabled_) {
    virtualCamera_->stop();
    virtualCameraEnabled_ = false;
    ::corevideo::core::nativeLogf("[virtualcam] disable requested\n");
  }
}





void MediaCore::setAudioMonitorControl(const rpc::Json& command) {
  const auto operationId = command.getString("operationId");
  const bool valid = contracts::validateControlOperationIdentity(command);
  const auto found = audioMonitorOperationResults_.find(operationId);
  const auto expectedRevision = valid
      ? static_cast<std::uint64_t>(command.getNumber("expectedRevision")) : 0;
  const auto decision = decideControlCommand(
      valid, found != audioMonitorOperationResults_.end(),
      audioMonitorControlEpoch_, audioMonitorControlRevision_,
      command.getString("authorityEpoch"), expectedRevision);
  if (decision == ControlCommandDecision::Duplicate) {
    audioMonitorControlResult_ = found->second;
    return;
  }

  const char* status = decision == ControlCommandDecision::Apply ? "applied" :
                       decision == ControlCommandDecision::Conflict ? "conflict" : "invalid";
  if (decision == ControlCommandDecision::Apply) {
    syncAudioMonitor(command);
    ++audioMonitorControlRevision_;
  }
  audioMonitorControlResult_ = rpc::Json::Object{
      {"operationId", operationId},
      {"status", status},
      {"authorityEpoch", audioMonitorControlEpoch_},
      {"revision", static_cast<double>(audioMonitorControlRevision_)},
      {"expectedRevision", static_cast<double>(expectedRevision)},
  };
  if (valid) {
    audioMonitorOperationResults_[operationId] = audioMonitorControlResult_;
    audioMonitorOperationOrder_.push_back(operationId);
    if (audioMonitorOperationOrder_.size() > 32) {
      audioMonitorOperationResults_.erase(audioMonitorOperationOrder_.front());
      audioMonitorOperationOrder_.pop_front();
    }
  }
}

void MediaCore::syncAudioMonitor(const rpc::Json& command) {
  // Only direct, single-owner callers use the synchronous adapter. The live
  // wrapper queues device intent; no device call or DSP work lock is taken.
  std::unique_lock<std::mutex> audioLock(audioOutputMutex_, std::defer_lock);
  if (!audioWorkerActive_) audioLock.lock();
  const bool changed = audioMonitorEnabled_ != (command.get("enabled") && command.get("enabled")->asBool()) ||
      audioMonitorDeviceId_ != command.getString("deviceId") ||
      audioMonitorVolume_ != std::clamp(command.getNumber("volume", audioMonitorVolume_), 0.0, 1.0);
  if (changed) ++audioMonitorIntentRevision_;
  audioMonitorEnabled_ = command.get("enabled") && command.get("enabled")->asBool();
  audioMonitorDeviceId_ = command.getString("deviceId");
  audioMonitorDeviceName_ = command.getString("deviceName");
  audioMonitorVolume_ = std::max(0.0, std::min(1.0, command.getNumber("volume", audioMonitorVolume_)));
  audioMonitorWarning_.clear();
  // Useful while diagnosing UI-vs-core monitor disagreements, but this command
  // rides the repeating state sync and must stay off during a production show.
  ::corevideo::core::nativeVerboseLogf("[monitor] sync: enabled=%d device=%s volume=%.2f\n",
                                      audioMonitorEnabled_ ? 1 : 0,
                                      audioMonitorDeviceName_.c_str(), audioMonitorVolume_);

  if (!audioMonitorEnabled_) {
    if (modules_.monitorOutput) {
      modules_.monitorOutput->stop();
    }
    audioMonitorStatus_ = modules_.monitorOutput && modules_.monitorOutput->preparing() ? "stopping" : "muted";
    return;
  }

  // Open (or re-target) the real render endpoint for the selected device. An
  // empty device id intentionally means "system default"; the WASAPI adapter
  // resolves that to the current default render endpoint.
  if (audioMonitorDeviceName_.empty() && audioMonitorDeviceId_.empty()) {
    audioMonitorDeviceName_ = "System default output";
  }

  // The mixer describes the source bus format; the output adapter converts to
  // the device's own mix format.
  if (modules_.monitorOutput) {
    const auto view = audioWorkerActive_ ? audioObservations_.acquire() : AudioObservationStore::View{};
    const int sampleRate = audioWorkerActive_
        ? (view.payload ? view.payload->value.monitorSampleRate : 48000)
        : modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000;
    const int channels = audioWorkerActive_
        ? (view.payload ? view.payload->value.monitorChannels : 2)
        : modules_.mixer ? modules_.mixer->monitorBusChannels() : 2;
    if (!modules_.monitorOutput->start(audioMonitorDeviceId_, sampleRate, channels)) {
      if (modules_.monitorOutput->preparing()) { audioMonitorStatus_ = "preparing"; return; }
      audioMonitorStatus_ = "unavailable";
      const auto outputWarnings = modules_.monitorOutput->warnings();
      audioMonitorWarning_ = outputWarnings.empty()
                                 ? "Native audio monitor output device could not be opened."
                                 : outputWarnings.front();
      return;
    }
  }

  audioMonitorStatus_ = modules_.monitorOutput && !modules_.monitorOutput->hardwareOutput()
                            ? "stub-monitor"
                            : mixedAudioFrameCount_ > 0 ? "playing" : "armed";
}

namespace {

bool sameCaptureAudioSourceConfig(const modules::CaptureAudioSourceConfig& left,
                                  const modules::CaptureAudioSourceConfig& right) {
  return left.captureDeviceId == right.captureDeviceId &&
         left.audioDeviceId == right.audioDeviceId &&
         left.audioDeviceName == right.audioDeviceName &&
         left.audioSourceKind == right.audioSourceKind &&
         left.nativeAudioDeviceId == right.nativeAudioDeviceId &&
         left.audioDriverName == right.audioDriverName &&
         left.audioSyncOffsetMs == right.audioSyncOffsetMs &&
         left.embedded == right.embedded;
}

bool sameCaptureAudioSourceConfigs(const std::vector<modules::CaptureAudioSourceConfig>& left,
                                   const std::vector<modules::CaptureAudioSourceConfig>& right) {
  return left.size() == right.size() &&
         std::equal(left.begin(), left.end(), right.begin(), sameCaptureAudioSourceConfig);
}

constexpr double kMinAudioRoutingGainDb = -60.0;
constexpr double kMaxAudioRoutingGainDb = 10.0;

bool isAudioRoutingBus(const std::string& busId) {
  static const std::array<std::string_view, 15> kBuses = {
      "master", "pgm-l", "pgm-r", "iso-1", "iso-2", "iso-3", "iso-4", "iso-5",
      "iso-6",  "iso-7", "iso-8", "mon",   "stream", "aux-1", "aux-2"};
  if (busId.rfind("bus-", 0) == 0) {
    return true;
  }
  // Return buses ret-1..ret-4 (#1538): crosspoint and listen targets only;
  // the bus-send filter below keeps them out of every bus-to-bus send.
  if (modules::isAudioReturnBusId(busId)) {
    return true;
  }
  return std::any_of(kBuses.begin(), kBuses.end(), [&](std::string_view bus) { return bus == busId; });
}

}  // namespace

void MediaCore::syncAudioRoutingMatrix(const rpc::Json& command) {
  // The monitor selections ride this command but are not routing: apply them
  // FIRST, so the hold-last guard and the no-sends return below can never drop
  // a listen / PFL / remote-monitor change.
  applyMonitorSelections(command);
  // Return buses (#1538) ride this command too and are applied before the
  // hold-last guard for the same reason: a blank sends list never drops them.
  std::vector<std::string> returnWarnings = applyAudioReturns(command);
  const rpc::Json* sends = command.get("sends");
  // HOLD-LAST guard (click-hunt 2026-07-05, measured on the rig): the shell
  // transiently syncs an EMPTY matrix during row-rebuild windows (~1/s), and
  // clearing here unrouted live audio for a tick — a 20ms hole in the MON bus
  // per episode, audible as clicking/warble. A live mixer must never hard-drop
  // audio on a blank control-plane sync: keep the last non-empty matrix and
  // only adopt an empty one after it persists (a real clear-all keeps sending
  // empty and wins after ~1s).
  const bool incomingEmpty = !sends || !sends->isArray() || sends->asArray().empty();
  if (incomingEmpty && !audioRoutingSends_.empty()) {
    ++emptyRoutingSyncStreak_;
    if (emptyRoutingSyncStreak_ < 25) {
      return;  // transient blank: hold the live routing
    }
  }
  if (!incomingEmpty) {
    emptyRoutingSyncStreak_ = 0;
  } else {
    // Adopting a persistent clear-all: the per-source hold must not
    // resurrect the routes we are deliberately dropping.
    previousRoutingSends_.clear();
    absentRoutingSourceStreaks_.clear();
  }

  audioRoutingSends_.clear();
  audioRoutingWarnings_.clear();
  audioRoutingSynced_ = true;

  if (!sends || !sends->isArray()) {
    return;
  }

  std::set<std::string> seenCrosspoints;
  std::set<std::string> requestedSources;
  std::set<std::string> routedSources;
  std::set<std::string> warningSet;
  std::vector<std::string> warnings;

  auto addWarning = [&](const std::string& warning) {
    if (warningSet.insert(warning).second) {
      warnings.push_back(warning);
    }
  };

  for (const auto& send : sends->asArray()) {
    std::string sourceId = send.getString("sourceId");
    if (!sourceId.empty()) {
      requestedSources.insert(sourceId);
    }
    if (sourceId.empty()) {
      addWarning("Audio routing send is missing a sourceId.");
      continue;
    }

    const std::string busId = send.getString("busId");
    if (!isAudioRoutingBus(busId)) {
      addWarning("Audio routing send for " + sourceId + " targets unknown bus " + busId + ".");
      continue;
    }

    const std::string key = sourceId + ":" + busId;
    if (!seenCrosspoints.insert(key).second) {
      addWarning("Audio routing send " + sourceId + " -> " + busId + " is duplicated; keeping the first value.");
      continue;
    }

    const double rawGain = send.get("gainDb") ? send.get("gainDb")->asNumber() : 0.0;
    if (rawGain < kMinAudioRoutingGainDb || rawGain > kMaxAudioRoutingGainDb) {
      std::ostringstream gainWarning;
      gainWarning << "Audio routing gain " << rawGain << " dB for " << sourceId << " -> " << busId
                  << " is outside [-60, 10] dB; clamped.";
      addWarning(gainWarning.str());
    }

    AudioRoutingSendInput input;
    input.sourceId = sourceId;
    input.busId = busId;
    input.gainDb = std::max(kMinAudioRoutingGainDb, std::min(kMaxAudioRoutingGainDb, rawGain));
    input.busPluginInserts = send.getStringArray("busPluginInserts");
    routedSources.insert(sourceId);
    audioRoutingSends_.push_back(std::move(input));
  }

  for (const auto& sourceId : requestedSources) {
    if (routedSources.find(sourceId) == routedSources.end()) {
      addWarning("Audio routing source " + sourceId + " is routed to no bus.");
    }
  }

  // PER-SOURCE hold-last (rig-measured: PARTIAL syncs — mic missing, media
  // present — still punctured live audio 34x/min after the empty-sync guard).
  // A source absent from this sync keeps its previous sends until the absence
  // PERSISTS (~0.5s of consecutive syncs); then the removal is adopted.
  // Sources present in the sync always take the new values and reset.
  const std::set<std::string> incomingSources = routedSources;
  for (const auto& sourceId : incomingSources) {
    absentRoutingSourceStreaks_.erase(sourceId);
  }
  for (const auto& previous : previousRoutingSends_) {
    if (incomingSources.find(previous.sourceId) != incomingSources.end()) {
      continue;  // present: new config wins
    }
    if (absentRoutingSourceStreaks_[previous.sourceId] < 25) {
      audioRoutingSends_.push_back(previous);
    }
  }
  for (auto it = absentRoutingSourceStreaks_.begin(); it != absentRoutingSourceStreaks_.end();) {
    if (incomingSources.find(it->first) == incomingSources.end()) {
      ++it->second;
    }
    it = it->second > 30 ? absentRoutingSourceStreaks_.erase(it) : std::next(it);  // adopted: forget
  }
  applyAudioRouteOverrides();
  previousRoutingSends_ = audioRoutingSends_;

  // Bus OUTPUT routing (mixer topology): aux/custom buses can send their mix
  // into the fixed program buses, like subgroups on a real desk. Only
  // removable buses (aux-/bus-) may be sources — the fixed set as sources
  // would allow cycles; fixed-bus targets keep the graph acyclic by
  // construction.
  audioBusSends_.clear();
  if (const rpc::Json* busSends = command.get("busSends"); busSends != nullptr && busSends->isArray()) {
    static const std::array<std::string_view, 5> kBusSendTargets = {"master", "pgm-l", "pgm-r",
                                                                    "stream", "mon"};
    for (const auto& send : busSends->asArray()) {
      const std::string fromBusId = send.getString("fromBusId");
      const std::string toBusId = send.getString("toBusId");
      const bool fromRemovable = fromBusId.rfind("aux-", 0) == 0 || fromBusId.rfind("bus-", 0) == 0;
      const bool toFixed = std::any_of(kBusSendTargets.begin(), kBusSendTargets.end(),
                                       [&](std::string_view bus) { return bus == toBusId; });
      if (!fromRemovable || !toFixed) {
        addWarning("Bus send " + fromBusId + " -> " + toBusId +
                   " rejected (only aux/custom buses may feed the fixed program buses).");
        continue;
      }
      AudioBusSendInput input;
      input.fromBusId = fromBusId;
      input.toBusId = toBusId;
      const double rawGain = send.get("gainDb") ? send.get("gainDb")->asNumber() : 0.0;
      input.gainDb = std::max(kMinAudioRoutingGainDb, std::min(kMaxAudioRoutingGainDb, rawGain));
      audioBusSends_.push_back(std::move(input));
    }
  }

  for (auto& warning : returnWarnings) addWarning(warning);
  audioRoutingWarnings_ = std::move(warnings);
}

namespace {
// Stopping an output joins its device thread, which can sit in a driver call: never under coreMutex.
void retireAudioReturnOutput(std::shared_ptr<modules::AudioReturnDeviceOutput> output) {
  if (!output) return;
  std::thread([retired = std::move(output)] { retired->stop(); }).detach();
}
}  // namespace

void MediaCore::setAudioReturnOutput(const rpc::Json& command) {
  const std::string busId = command.getString("busId");
  if (!modules::isAudioReturnBusId(busId)) {
    ::corevideo::core::nativeLogf("[audio-return-out] rejected: '%s' is not a return bus\n", busId.c_str());
    return;
  }
  const rpc::Json* enabled = command.get("enabled");
  const bool on = enabled != nullptr && enabled->isBool() && enabled->asBool();
  const std::string deviceId = command.getString("deviceId");
  const std::string deviceName = command.getString("deviceName");
  const auto current = audioReturnOutputs_.find(busId);
  if (!on || deviceId.empty()) {
    if (current != audioReturnOutputs_.end()) {
      ::corevideo::core::nativeLogf("[audio-return-out] %s off\n", busId.c_str());
      retireAudioReturnOutput(std::move(current->second.output));
      audioReturnOutputs_.erase(current);
    }
    return;
  }
  if (current != audioReturnOutputs_.end() && current->second.deviceId == deviceId) return;  // already playing there
  // One output per device: a device another return plays into is moved, never opened twice.
  for (auto it = audioReturnOutputs_.begin(); it != audioReturnOutputs_.end();) {
    if (it->first == busId || it->second.deviceId == deviceId) {
      retireAudioReturnOutput(std::move(it->second.output));
      it = audioReturnOutputs_.erase(it);
    } else {
      ++it;
    }
  }
  auto output = std::make_shared<modules::AudioReturnDeviceOutput>(audioReturnEndpointFactory_);
  output->start(busId, deviceId, deviceName);
  ::corevideo::core::nativeLogf("[audio-return-out] %s -> '%s' starting\n", busId.c_str(), deviceName.c_str());
  audioReturnOutputs_[busId] = {std::move(output), deviceId, deviceName};
}

std::vector<std::string> MediaCore::applyAudioReturns(const rpc::Json& command) {
  std::vector<std::string> warnings;
  std::vector<modules::AudioReturnConfig> returns;
  if (const rpc::Json* list = command.get("returns"); list != nullptr && list->isArray()) {
    for (const auto& entry : list->asArray()) {
      modules::AudioReturnConfig config;
      config.busId = entry.getString("busId");
      if (!modules::isAudioReturnBusId(config.busId)) {
        warnings.push_back("Audio return " + config.busId + " is not a return bus (ret-1..ret-4); skipped.");
        continue;
      }
      if (std::any_of(returns.begin(), returns.end(), [&](const auto& r) { return r.busId == config.busId; })) {
        warnings.push_back("Audio return " + config.busId + " is duplicated; keeping the first.");
        continue;
      }
      const auto mode = modules::parseAudioReturnMode(entry.getString("mode"));
      if (!mode) warnings.push_back("Audio return " + config.busId + " has an unknown mode; using program-minus.");
      config.mode = mode.value_or(modules::AudioReturnMode::ProgramMinus);
      config.excludeStripIds = entry.getStringArray("exclude");
      const auto* level = entry.get("levelDb");
      const double levelDb =
          level != nullptr && level->isNumber() && std::isfinite(level->asNumber()) ? level->asNumber() : 0.0;
      config.levelDb = std::max(kMinAudioRoutingGainDb, std::min(kMaxAudioRoutingGainDb, levelDb));
      config.muted = entry.get("muted") != nullptr && entry.get("muted")->isBool() && entry.get("muted")->asBool();
      returns.push_back(std::move(config));
    }
  }
  const bool countChanged = returns.size() != audioReturns_.size();
  audioReturns_ = std::move(returns);
  // Each return is metered with loudness: its full meter is reserved here, on
  // the command thread, never on the audio worker.
  if (countChanged) {
    audioMeterBoard_->reserveStripMeters(audioChannels_.size() + audioReturns_.size(),
                                         modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000);
  }
  return warnings;
}

void MediaCore::applyMonitorSelections(const rpc::Json& command) {
  const auto boundedId = [](std::string id, const char* what) {
    if (id.size() > 256) {
      ::corevideo::core::nativeLogf("[audio] %s source id longer than 256 characters; cleared\n", what);
      id.clear();
    }
    return id;
  };
  // Local monitor listen: the monitor auditions this bus instead of "mon".
  // Empty or unknown = the normal monitor bus.
  const std::string listenBusId = command.getString("monitorBusId");
  monitorListenBusId_ = isAudioRoutingBus(listenBusId) ? listenBusId : std::string();
  // Local pre-fader listen: one source id, or empty for none. A single field,
  // so "exactly one PFL at a time" holds by construction. It selects what the
  // LOCAL MONITOR OUTPUT renders and nothing else: no bus, send, mute or solo
  // changes (docs/reference/audio-pfl-and-meters.md).
  monitorPflSourceId_ = boundedId(command.getString("monitorPflSourceId"), "local PFL");
  // The REMOTE monitor bus "rmon": its own selection, never the local
  // monitor's. Bus: a routing bus id, or empty for Program.
  const std::string remoteBusId = command.getString("remoteMonitorBusId");
  remoteMonitorBusId_ = isAudioRoutingBus(remoteBusId) ? remoteBusId : std::string();
  remoteMonitorPflSourceId_ = boundedId(command.getString("remoteMonitorPflSourceId"), "remote monitor PFL");
}

void MediaCore::setAudioRouteControl(const rpc::Json& command) {
  const auto* enabled = command.get("enabled");
  const auto* gain = command.get("gainDb");
  const bool validPayload = !command.getString("sourceId").empty() &&
      isAudioRoutingBus(command.getString("busId")) && enabled && enabled->isBool() &&
      gain && gain->isNumber() && std::isfinite(gain->asNumber()) &&
      gain->asNumber() >= kMinAudioRoutingGainDb && gain->asNumber() <= kMaxAudioRoutingGainDb;
  if (!audioRouteControl_.submit(command, validPayload)) return;
  audioRoutingSynced_ = true;
  applyAudioRouteOverrides();
  previousRoutingSends_ = audioRoutingSends_;
}

void MediaCore::applyAudioRouteOverrides() {
  for (const auto& [key, override] : audioRouteControl_.overrides()) {
    std::vector<std::string> inserts;
    for (const auto& send : audioRoutingSends_) {
      if (send.sourceId == key.first && send.busId == key.second) {
        inserts = send.busPluginInserts;
        break;
      }
    }
    std::erase_if(audioRoutingSends_, [&](const AudioRoutingSendInput& send) {
      return send.sourceId == key.first && send.busId == key.second;
    });
    if (override.enabled) {
      audioRoutingSends_.push_back({key.first, key.second, override.gainDb, std::move(inserts)});
    }
  }
}

void MediaCore::syncCaptureAudioSources(const rpc::Json& command) {
  captureAudioSources_.clear();
  captureAudioSourcesSynced_ = true;
  std::vector<modules::CaptureAudioSourceConfig> moduleSources;

  const rpc::Json* sources = command.get("sources");
  if (!sources || !sources->isArray()) {
    if (modules_.audioCapture) {
      if (!sameCaptureAudioSourceConfigs(lastCaptureAudioSourceConfigs_, moduleSources)) {
        modules_.audioCapture->configure(moduleSources);
        lastCaptureAudioSourceConfigs_ = moduleSources;
      }
    }
    return;
  }

  for (const auto& source : sources->asArray()) {
    CaptureAudioSourceInput input;
    input.captureDeviceId = source.getString("captureDeviceId");
    if (input.captureDeviceId.empty()) {
      continue;
    }

    input.audioDeviceId = source.getString("audioDeviceId");
    input.audioDeviceName = source.getString("audioDeviceName");
    input.audioSourceKind = source.getString("audioSourceKind");
    if (input.audioSourceKind.empty()) {
      input.audioSourceKind = input.audioDeviceId.empty() ? "none" : "wasapi-input";
    }
    input.nativeAudioDeviceId = source.getString("nativeAudioDeviceId");
    input.audioDriverName = source.getString("audioDriverName");
    input.embedded = source.get("embedded") && source.get("embedded")->asBool();
    input.audioSyncOffsetMs = static_cast<int>(source.get("audioSyncOffsetMs")
                                                   ? source.get("audioSyncOffsetMs")->asNumber()
                                                   : 0);
    input.audioSyncOffsetMs = std::max(-500, std::min(500, input.audioSyncOffsetMs));
    moduleSources.push_back(modules::CaptureAudioSourceConfig{
        input.captureDeviceId,
        input.audioDeviceId,
        input.audioDeviceName,
        input.audioSourceKind,
        input.nativeAudioDeviceId,
        input.audioDriverName,
        input.audioSyncOffsetMs,
        input.embedded});
    captureAudioSources_.push_back(std::move(input));
  }
  if (modules_.audioCapture) {
    if (!sameCaptureAudioSourceConfigs(lastCaptureAudioSourceConfigs_, moduleSources)) {
      modules_.audioCapture->configure(moduleSources);
      lastCaptureAudioSourceConfigs_ = moduleSources;
    }
  }
}

void MediaCore::pushCaptionCue(const rpc::Json& command) {
  captionWarnings_.clear();
  // P1 (Caption row Hide): an explicit clear takes the caption off Program. Empty text without
  // clear stays a refused no-op, so a malformed push can never blank a caption by accident.
  if (const auto* clear = command.get("clear"); clear && clear->asBool()) {
    captionText_.clear();
    captionSpeaker_.clear();
    captionAtMs_ = 0;
    return;
  }
  const std::string text = command.getString("text");
  if (text.empty()) {
    captionWarnings_.push_back("Caption cue ignored because text was empty.");
    return;
  }
  captionText_ = text;
  captionSpeaker_ = command.getString("speaker");
  captionAtMs_ = command.get("atMs") ? command.get("atMs")->asNumber() : 0;
  if (text.size() > 96) {
    captionWarnings_.push_back("Caption line is long; compact mode enabled.");
  }
}

void MediaCore::setCaptionEnabled(const rpc::Json& command) {
  captionEnabled_ = !(command.get("enabled") && !command.get("enabled")->asBool());
  captionWarnings_.clear();
  if (!captionEnabled_) {
    captionWarnings_.push_back("Caption track disabled.");
  }
}

void MediaCore::setBrandKit(const rpc::Json& command) {
  brandWarnings_.clear();
  if (const auto* style=command.get("lowerThirdAppearance")) {
    if (style->isNull()) lowerThirdAppearance_={};
    else if (style->isObject()) {
      const auto candidate=compositor::LowerThirdAppearance::parse(*style);
      if (candidate.valid()) lowerThirdAppearance_=candidate;
      else brandWarnings_.push_back("Invalid lower-third appearance; previous look retained.");
    }
  }
  // #764: only the fields the compositor actually applies are kept. logoText,
  // lowerThirdStyle, captionStyle and defaultOverlayBehavior were stored and
  // echoed only (no bug label is ever drawn), so they are neither read nor
  // published any more.
  brandName_ = command.getString("name", brandName_);
  brandColor_ = command.getString("brandColor", brandColor_);
  brandAccentColor_ = command.getString("accentColor", brandAccentColor_);
  brandBackgroundColor_ = command.getString("backgroundColor", brandBackgroundColor_);
  brandFontFamily_ = command.getString("fontFamily", brandFontFamily_);
}

// #535 slice 3b: SELECTION ONLY. `playing` and `mediaPlaybackKey` still ride
// this command from older shells and are IGNORED - the real play state of an
// asset is its transport state (mediaPlaybackState() reads it there), and a
// key is no longer part of any decoder identity. Silently ignored, never
// refused: an old shell and a new core overlap during a rollout.
void MediaCore::setMediaPlayback(const rpc::Json& command) {
  mediaPlaybackWarnings_.clear();
  const std::string mediaAssetId = command.getString("mediaAssetId");
  if (mediaAssetId.empty()) {
    mediaPlaybackAssetId_.clear();
    mediaPlaybackAssetName_.clear();
    mediaPlaybackAssetKind_.clear();
    mediaPlaybackAssetPath_.clear();
    mediaPlaybackWarnings_.push_back("Media playback command had no media asset id.");
    return;
  }

  const std::string mediaAssetName = command.getString("mediaAssetName");
  const std::string mediaAssetPath = command.getString("mediaAssetPath");
  if (mediaAssetName.empty()) {
    mediaPlaybackWarnings_.push_back(mediaAssetId + " media asset has no name and may not be present in the media bin.");
  }
  if (mediaAssetPath.empty()) {
    mediaPlaybackWarnings_.push_back(mediaAssetId + " media asset has no file path; Program playback cannot decode it.");
  }

  mediaPlaybackAssetId_ = mediaAssetId;
  mediaPlaybackAssetName_ = mediaAssetName.empty() ? mediaAssetId : mediaAssetName;
  mediaPlaybackAssetKind_ = command.getString("mediaAssetKind");
  mediaPlaybackAssetPath_ = mediaAssetPath;
}

// #535 slice 3b: the operator transport. One shot, one asset, no membership
// change - syncMediaTransportsDesired() is deliberately NOT called, because
// pause/play moves the STATE of a transport, never which sources are on the
// bus. A refusal leaves the transport exactly as it was and says why in
// sceneValidationWarnings_, deduped the way applyPreviewScene dedupes its own
// pushes: this command can ride a repeating channel and an unconditional push
// would grow that vector without bound.
void MediaCore::setMediaTransport(const rpc::Json& command) {
  const std::string mediaAssetId = command.getString("mediaAssetId");
  if (mediaAssetId.empty()) {
    pushSceneWarningOnce(sceneValidationWarnings_, "set-media-transport: command had no mediaAssetId.");
    return;
  }
  const std::string action = command.getString("action");
  if (action != "pause" && action != "play") {
    pushSceneWarningOnce(sceneValidationWarnings_,
        "set-media-transport: unknown action '" + action + "' for " + mediaAssetId + " (expected pause|play).");
    return;
  }
  if (!mediaTransports_) {
    pushSceneWarningOnce(sceneValidationWarnings_,
        "set-media-transport: no media transports are running (" + mediaAssetId + ").");
    return;
  }
  std::string reason;
  if (!mediaTransports_->operatorAction(
          mediaAssetId, action == "pause" ? core::MediaOperatorAction::Pause : core::MediaOperatorAction::Play,
          reason)) {
    pushSceneWarningOnce(sceneValidationWarnings_, reason);
  }
}

void MediaCore::setMultiviewLayout(const rpc::Json& command) {
  // The standalone set-multiview-layout command IS a layout node; share the parse/apply
  // path with the frequent zoom-media-spine-sync `multiview` object.
  applyMultiviewLayout(command);
}

void MediaCore::configureMultiviewer(const rpc::Json& command) {
  // User-selectable multiviewer configuration. Only recognized fields are read;
  // unknown fields are ignored gracefully. A layout-mode change is structural, so
  // reset the structural-emit flag to force the next render to re-emit the tiles.
  const std::string requestedMode = command.getString("layoutMode", multiviewLayoutMode_);
  std::string mode = requestedMode;
  if (mode != "grid" && mode != "pgmPvwTop" && mode != "pgmPvwLarge" && mode != "pgmPvwSide") {
    mode = "grid";
  }
  if (mode != multiviewLayoutMode_) {
    multiviewLayoutMode_ = mode;
    multiviewStructureEmitted_ = false;
  }
  if (command.get("tileCount")) {
    const int requested = static_cast<int>(command.getNumber("tileCount", multiviewTileCount_));
    const int clamped = std::max(1, std::min(16, requested));
    if (clamped != multiviewTileCount_) {
      multiviewTileCount_ = clamped;
      multiviewStructureEmitted_ = false;
    }
  }
  if (command.get("showLabels")) {
    multiviewShowLabels_ = command.get("showLabels")->asBool();
  }
  if (command.get("showTally")) {
    multiviewShowTally_ = command.get("showTally")->asBool();
  }
  if (command.get("showMeters")) {
    multiviewShowMeters_ = command.get("showMeters")->asBool();
  }
  if (command.get("showClock")) {
    multiviewShowClock_ = command.get("showClock")->asBool();
  }
}

bool MediaCore::applyMultiviewLayout(const rpc::Json& layout) {
  // The WinUI sends the ordered Show Input roster: each entry is one multiview
  // tile (sourceId/kind/participantId|captureDeviceId|mediaAssetId, slot, label)
  // plus the multiview canvas dimensions. An empty/absent sources array clears
  // the layout, which turns the second (multiview) GPU composite pass off.
  const int canvasWidth = static_cast<int>(layout.getNumber("canvasWidth", 0));
  const int canvasHeight = static_cast<int>(layout.getNumber("canvasHeight", 0));
  const int resolvedWidth = canvasWidth > 0 ? canvasWidth : outputWidth_;
  const int resolvedHeight = canvasHeight > 0 ? canvasHeight : outputHeight_;

  // Parse into a temp vector first + build a cheap content signature, so the per-spine-tick
  // call can skip the clear/rebuild + structural-emit reset when nothing changed.
  std::vector<MultiviewSource> parsed;
  std::string signature = std::to_string(resolvedWidth) + "x" + std::to_string(resolvedHeight) + ";";
  const auto* sources = layout.get("sources");
  if (sources && sources->isArray()) {
    int autoSlot = 0;
    for (const auto& entry : sources->asArray()) {
      if (!entry.isObject()) {
        continue;
      }
      MultiviewSource source;
      source.sourceId = entry.getString("sourceId");
      source.kind = entry.getString("kind");
      source.participantId = entry.getString("participantId");
      source.captureDeviceId = entry.getString("captureDeviceId");
      source.mediaAssetId = entry.getString("mediaAssetId");
      source.mediaAssetPath = entry.getString("mediaAssetPath");
      source.mediaAssetKind = entry.getString("mediaAssetKind");
      source.label = entry.getString("label");
      source.slot = entry.get("slot") ? static_cast<int>(entry.getNumber("slot", autoSlot)) : autoSlot;
      signature += std::to_string(source.slot) + ":" + source.kind + ":" + source.sourceId + ":" +
                   source.participantId + ":" + source.captureDeviceId + ":" + source.mediaAssetId + ":" +
                   source.mediaAssetPath + ":" + source.mediaAssetKind + ":" + source.label + "|";
      parsed.push_back(std::move(source));
      ++autoSlot;
    }
  }

  // #478 N4: the PGM/PVW cells carry the bus's subscription-limit notice. They
  // ride the layout signature, so a notice appearing or clearing is applied once.
  const std::string programNotice = layout.getString("programNotice");
  const std::string previewNotice = layout.getString("previewNotice");
  signature += "#pgm:" + programNotice + "#pvw:" + previewNotice;

  if (signature == multiviewLayoutSignature_) {
    // Unchanged layout â€” do NOT churn multiviewSources_ or reset the structural-emit flag.
    return false;
  }

  multiviewLayoutSignature_ = std::move(signature);
  multiviewSources_ = std::move(parsed);
  multiviewProgramNotice_ = programNotice;
  multiviewPreviewNotice_ = previewNotice;
  multiviewCanvasWidth_ = resolvedWidth;
  multiviewCanvasHeight_ = resolvedHeight;
  // A layout change is a structural change; force the next render's event emit.
  multiviewStructureEmitted_ = false;
  // A still in a slot is decoded for the wall even when no scene routes it.
  syncStillMediaDesired();
  syncBarsToneDesired();
  return true;
}

bool MediaCore::applyPreviewScene(const rpc::Json& previewScene) {
  // The WinUI sends the PREVIEW scene node â€” the same shape as load-scene-graph
  // ({sceneId, background, routes[], colorGrade, overlays[]}) â€” carried either by
  // the set-preview-scene command or the frequent spine `previewScene` object.
  // Parse into temps + build a cheap content signature so a re-send of an unchanged
  // scene is a no-op (mirrors applyMultiviewLayout â€” never churns state on repeats).
  const std::string sceneId = previewScene.getString("sceneId", "unloaded");
  std::string signature = "s:" + sceneId + ";";

  SceneBackgroundState background;
  if (const rpc::Json* bg = previewScene.get("background"); bg && bg->isObject()) {
    background.mediaAssetId = bg->getString("mediaAssetId");
    background.mediaAssetName = bg->getString("mediaAssetName");
    background.mediaAssetKind = bg->getString("mediaAssetKind");
    background.mediaAssetPath = bg->getString("mediaAssetPath");
    background.enabled = !background.mediaAssetId.empty() && !background.mediaAssetPath.empty();
  }
  signature += "bg:" + background.mediaAssetId + ":" + background.mediaAssetPath + ";";

  modules::CompositorColorGrade colorGrade;
  if (const rpc::Json* grade = previewScene.get("colorGrade"); grade && grade->isObject()) {
    colorGrade = readColorGrade(*grade);
  }
  signature += "advanced:" + (colorGrade.advanced ? colorGrade.advanced->content : "") + ";";
  signature += "cg:" + std::to_string(colorGrade.exposure) + "," + std::to_string(colorGrade.contrast) + "," +
               std::to_string(colorGrade.saturation) + "," + std::to_string(colorGrade.temperature) + ":" + colorGrade.lut + ";";

  std::vector<SceneRouteState> routes;
  if (const rpc::Json* routesNode = previewScene.get("routes"); routesNode && routesNode->isArray()) {
    int routeIndex = 0;
    for (const auto& route : routesNode->asArray()) {
      SceneRouteState state;
      state.routeId = route.getString("routeId");
      state.mode = route.getString("mode", "fixed");
      state.participantId = route.getString("participantId");
      state.personId = route.getString("personId");
      state.captureDeviceId = route.getString("captureDeviceId");
      state.mediaAssetId = route.getString("mediaAssetId");
      state.mediaAssetName = route.getString("mediaAssetName");
      state.mediaAssetKind = route.getString("mediaAssetKind");
      state.mediaAssetPath = route.getString("mediaAssetPath");
      // Ignored here too, for the same reason as the load-scene-graph site.
      // Operator "loop" for a routed asset (shell: MediaRoutePlaybackService.IsLoopingAsset).
      state.mediaAssetLoop = route.get("mediaAssetLoop") && route.get("mediaAssetLoop")->asBool();
      state.workspaceAuthored = route.get("workspaceAuthored") && route.get("workspaceAuthored")->asBool();
      state.zIndex = static_cast<int>(route.getNumber("zIndex", static_cast<double>(routeIndex)));
      if (const rpc::Json* rect = route.get("rect"); rect && rect->isObject()) {
        state.rectX = static_cast<float>(rect->getNumber("x", 0.0));
        state.rectY = static_cast<float>(rect->getNumber("y", 0.0));
        state.rectWidth = static_cast<float>(rect->getNumber("width", 1.0));
        state.rectHeight = static_cast<float>(rect->getNumber("height", 1.0));
        state.hasRect = state.rectWidth > 0.f && state.rectHeight > 0.f;
      }
      // fit / fill / stretch / fit-blur (#1383); anything else is the "fill" default.
      state.fitMode = compositor::normalizeRouteFitMode(route.getString("fitMode", "fill"));
      state.borderStyle = route.getString("borderStyle", "none");
      state.borderColor = route.getString("borderColor", "#44C1A1");
      state.borderThickness = static_cast<float>((std::max)(0.0, (std::min)(12.0, route.getNumber("borderThickness", 2.0))));
      state.sourceScale = static_cast<float>((std::max)(0.25, (std::min)(4.0, route.getNumber("sourceScale", 1.0))));
      state.sourceOffsetX = static_cast<float>((std::max)(-1.0, (std::min)(1.0, route.getNumber("sourceOffsetX", 0.0))));
      state.sourceOffsetY = static_cast<float>((std::max)(-1.0, (std::min)(1.0, route.getNumber("sourceOffsetY", 0.0))));
      state.opacity = static_cast<float>((std::max)(0.0, (std::min)(1.0, route.getNumber("opacity", 1.0))));
      if (const rpc::Json* cg = route.get("colorGrade"); cg && cg->isObject()) {
        state.hasColorGrade = true;
        state.colorGrade = readColorGrade(*cg);
        signature += "route-grade:" + cg->stringify() + ";";
      }
      if (state.routeId.empty()) {
        state.routeId = "preview-route-" + std::to_string(routeIndex);
      }
      // #884: framing edits must invalidate Preview even when source identity
      // and placement stay unchanged. Otherwise changing the source appears
      // to be required before the previously edited framing reaches pixels.
      signature += "r:" + state.routeId + ":" + std::to_string(state.zIndex) + ":" + state.mode + ":" + state.participantId + ":" +
                   state.captureDeviceId + ":" + state.personId + ":" + state.mediaAssetId + ":" + state.mediaAssetPath + ":" +
                   (state.mediaAssetLoop ? "l" : "o") + ":" + state.fitMode + ":" +
                   std::to_string(state.rectX) + "," + std::to_string(state.rectY) + "," +
                   std::to_string(state.rectWidth) + "," + std::to_string(state.rectHeight) + "," +
                   std::to_string(state.opacity) + ":" + std::to_string(state.sourceScale) + "," +
                   std::to_string(state.sourceOffsetX) + "," + std::to_string(state.sourceOffsetY) + ":" +
                   state.borderStyle + ":" + state.borderColor + ":" + std::to_string(state.borderThickness) + "|";
      routes.push_back(std::move(state));
      ++routeIndex;
    }
  }

  // Preview overlays (optional): rendered statically at the on-air phase (no
  // independent animation clock â€” the preview bus mirrors structure, not motion).
  std::map<std::string, OverlayAssetState> overlays;
  if (const rpc::Json* overlaysNode = previewScene.get("overlays"); overlaysNode && overlaysNode->isArray()) {
    int overlayOrder = 0;
    for (const auto& ov : overlaysNode->asArray()) {
      if (!ov.isObject() || (ov.get("enabled") && !ov.get("enabled")->asBool())) {
        continue;
      }
      OverlayAssetState asset;
      asset.overlayId = ov.getString("overlayId", "preview-overlay:" + std::to_string(overlayOrder));
      asset.text = ov.getString("text");
      asset.imageUri = ov.getString("imageUri");
      asset.sourceId = ov.getString("sourceId");
      asset.sourceName = ov.getString("sourceName");
      asset.position = ov.getString("position", "lower-third");
      asset.title = ov.getString("title");
      asset.org = ov.getString("org");
      asset.keyPosition = ov.getString("keyPosition", "lower-left");
      asset.keyer = ov.getString("keyer", "downstream");
      asset.keyPhase = "on-air";
      asset.keyProgress = 1.f;
      asset.insertionOrder = overlayOrder++;
      signature += "o:" + asset.overlayId + ":" + asset.position + ":" + asset.title + ":" + asset.text + "|";
      overlays.emplace(asset.overlayId, std::move(asset));
    }
  }

  // T1: parsed like a local (mirroring routes/background/overlays above) --
  // NOT written into previewTilesLayer_ directly here -- so a re-send of an
  // unchanged preview scene stays a no-op via the signature check below, and
  // its content folds into the signature so a `tiles`-only change is never
  // mistaken for "unchanged". Reset-then-parse: a preview scene that
  // previously had a wall must not keep it once a sync's `tiles` node is gone
  // -- same stale-state class as the load-scene-graph reset above. Task 4
  // review fix (C3): this used to parse into the SAME field load-scene-graph
  // writes (tilesLayer_) -- a single field shared by both buses; it now
  // assigns previewTilesLayer_ below, the preview bus's own copy.
  TilesLayerState tiles;
  if (const rpc::Json* tilesNode = previewScene.get("tiles"); tilesNode && tilesNode->isObject()) {
    tiles = parseTilesLayer(*tilesNode, &sceneValidationWarnings_);
  }
  // Deduped (pushSceneWarningOnce) — this runs on the REPEATING spine sync,
  // before the signature early-return below, so an unconditional push would
  // grow sceneValidationWarnings_ without bound.
  warnIfRoutesAndWallCollide(tiles.present, routes.size(), "preview", sceneValidationWarnings_);
  signature += "tiles:" + std::to_string(tiles.present) + ":" + std::to_string(tiles.opacity) + ":" +
               std::to_string(tiles.transparentBackground) + ":" + tiles.layerId + ":" +
               std::to_string(tiles.order) + ":" + std::to_string(tiles.rect.x) + "," +
               std::to_string(tiles.rect.y) + "," + std::to_string(tiles.rect.width) + "," +
               std::to_string(tiles.rect.height) + ":" + tiles.style.tileAspect + ":" +
               std::to_string(tiles.style.gutterPercent) + "," + std::to_string(tiles.style.marginPercent) +
               "," + std::to_string(tiles.style.customAspectRatio) + ":" + tiles.style.backgroundColor + ":";
  const auto& decoration = tiles.style.decoration;
  signature += std::string(tiles.style.manualFill ? "manual:" : "auto:") +
      (tiles.style.animateLayout ? "animate:" : "static:") + std::to_string(tiles.style.animationDurationMs) + ":" +
      (tiles.style.nameEachTile ? "names:" : "nonames:");
  signature += tiles.style.backgroundSourceId + ":";
  for (const auto& [id, item] : tiles.overrides) {
    signature += id + ":" + std::to_string(item.hasRect) + ":" + std::to_string(item.rect.x) + ":" +
        std::to_string(item.rect.y) + ":" + std::to_string(item.rect.width) + ":" + std::to_string(item.rect.height) + ":" +
        std::to_string(item.cropLeftPercent) + ":" + std::to_string(item.cropRightPercent) + ":" +
        std::to_string(item.hasZ) + ":" + std::to_string(item.z) + ";";
  }
  signature += "decoration:" + std::to_string(decoration.borderWidth) + ":" +
      std::to_string(decoration.radius) + ":" + decoration.borderColor + ":" +
      std::to_string(decoration.glowSize) + ":" + std::to_string(decoration.glowIntensity) + ":" +
      std::to_string(decoration.glowSoftness) + ":" + decoration.glowColor + ":";
  for (const auto& member : tiles.members) {
    signature += member + ",";
  }
  signature += ";";

  if (previewSceneActive_ && signature == previewSceneSignature_) {
    return false;  // Unchanged â€” do not churn preview state.
  }

  previewSceneSignature_ = std::move(signature);
  ++previewSceneRevision_;
  previewSceneId_ = sceneId;
  previewSceneRoutes_ = std::move(routes);
  previewSceneBackground_ = std::move(background);
  previewColorGrade_ = colorGrade;
  previewOverlayAssets_ = std::move(overlays);
  previewRouteCount_ = static_cast<int>(previewSceneRoutes_.size());
  previewOverlayCount_ = static_cast<int>(previewOverlayAssets_.size());
  // Task 4 review fix (C3): this used to write the SAME field
  // load-scene-graph writes (tilesLayer_), and applyPreviewScene rides the
  // frequent spine sync — so the first preview sync carrying no `tiles` wiped
  // the live PROGRAM wall mid-show, and one carrying a different wall put a
  // preview-only wall on PROGRAM air. previewTilesLayer_ is the preview bus's
  // own field; buildRenderPlanForScene is handed the right one per bus.
  previewTilesLayer_ = std::move(tiles);
  previewSceneActive_ = true;
  // Scene ties (P3 Task 4): Preview shows the tied graphics the Take will bring.
  graphicsInstances_.observePreviewScene(previewSceneId_);
  // A preview-scene change is structural; force the next render's event re-emit.
  previewStructureEmitted_ = false;
  syncStillMediaDesired();
  syncMediaTransportsDesired();
  return true;
}

namespace {

// #535 slice 4a final review, R3: the "black" dropout policy is a PROGRAM-only
// cut. Preview and multiview must keep showing the held (last) frame for a
// stalled source regardless of its stored policy, so the operator can watch
// for recovery instead of losing the picture on the monitoring surfaces too —
// only the actual on-air Program pass (buildCompositorRenderPlan) ever reads
// the real per-source policy. Applied AFTER annotateLayerSource has already
// set the real policy from sourcePolicies_, so this is strictly an override,
// never a skip of the annotation itself (sourceHealth/displayName still need
// to be correct on these monitoring planes for the failed-slate name, R5).
void holdDropoutForMonitoring(modules::CompositorRenderPlan& plan) {
  for (auto& layer : plan.layers) {
    layer.dropoutPolicy = "hold";
  }
}

void appendMultiviewScene(modules::CompositorRenderPlan& multiview,
                          modules::CompositorRenderPlan& scene,
                          const compositor::LayerRect& cell, const char* prefix, int& order) {
  const auto placeInCell = [&](const modules::CompositorLayerRect& rect) -> modules::CompositorLayerRect {
    return {cell.x + rect.x * cell.width, cell.y + rect.y * cell.height,
            rect.width * cell.width, rect.height * cell.height};
  };
  const float decorationScale = std::min(cell.width * multiview.width / std::max(1, scene.width),
                                         cell.height * multiview.height / std::max(1, scene.height));
  std::stable_sort(scene.layers.begin(), scene.layers.end(),
      [](const auto& a, const auto& b) { return a.order < b.order; });
  for (auto& layer : scene.layers) {
    const modules::CompositorLayerRect canvas;
    const auto& clip = layer.hasClipRect ? layer.clipRect : canvas;
    // Fill framing can extend video beyond its slot. Glows and animated
    // overlays deliberately extend past their authored rects.
    const bool extendsRect = layer.tilesDecoration.glowPass ||
        (layer.hasOverlayContent && modules::compositorLayerIsOverlay(layer));
    const auto& bounds = extendsRect ? canvas : layer.rect;
    const float left = std::max({0.f, bounds.x, clip.x});
    const float top = std::max({0.f, bounds.y, clip.y});
    const float right = std::min({1.f, bounds.x + bounds.width, clip.x + clip.width});
    const float bottom = std::min({1.f, bounds.y + bounds.height, clip.y + clip.height});
    layer.rect = placeInCell(layer.rect);
    layer.hasClipRect = true;
    layer.clipRect = placeInCell({left, top, std::max(0.f, right - left), std::max(0.f, bottom - top)});
    // A zero-area normalized clip at a fractional pixel can round out to a
    // one-pixel scissor. Keep the layer present without drawing that pixel.
    if (right <= left || bottom <= top) layer.opacity = 0.f;
    if (!layer.hasColorGrade) {
      layer.colorGrade = scene.colorGrade;
      layer.hasColorGrade = true;
    }
    layer.layerId = prefix + layer.layerId;
    layer.tilesDecoration.borderWidth *= decorationScale;
    layer.tilesDecoration.radius *= decorationScale;
    layer.tilesDecoration.glowSize *= decorationScale;
    layer.order = order++;
    layer.borderStyle = "none";
    layer.borderThickness = 0.f;
    multiview.layers.push_back(std::move(layer));
  }
}

}  // namespace

modules::CompositorRenderPlan MediaCore::buildSourceSheetPlan(const std::vector<modules::VideoFrame>& videoFrames) const {
  std::vector<SourceSheetInput> inputs;
  inputs.reserve(multiviewSources_.size());
  for (const auto& source : multiviewSources_) {
    inputs.push_back({source.slot, resolveMultiviewFeed(source.kind, source.sourceId, source.participantId,
                                                        source.captureDeviceId, source.mediaAssetId)});
  }
  auto plan = buildSourceSheetRenderPlan(inputs);
  const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  for (auto& layer : plan.layers) annotateLayerSource(layer, videoFrames, nowNs);
  holdDropoutForMonitoring(plan);          // the row shows the source, never a dropout black
  sourceGrades_.applyTo(plan, videoFrames);  // per-source grade on; no program look, no key
  return plan;
}

modules::CompositorRenderPlan MediaCore::buildMultiviewRenderPlan(const std::vector<modules::VideoFrame>& videoFrames) const {
  modules::CompositorRenderPlan renderPlan;
  renderPlan.sceneId = sceneId_;
  renderPlan.width = multiviewCanvasWidth_ > 0 ? multiviewCanvasWidth_ : outputWidth_;
  renderPlan.height = multiviewCanvasHeight_ > 0 ? multiviewCanvasHeight_ : outputHeight_;
  renderPlan.fps = outputFps_;
  renderPlan.colorGrade = colorGrade_;

  // #535 slice 4a: multiview tiles draw through the SAME compositor path
  // (renderMultiview) as Program/Preview, and "failed = dark slate WITH the
  // source name" exists precisely so a dead source is identifiable on the
  // multiview at a glance — so these tiles need the same annotation.
  const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();

  const float mvCanvasW = static_cast<float>(renderPlan.width > 0 ? renderPlan.width : 1920);
  const float mvCanvasH = static_cast<float>(renderPlan.height > 0 ? renderPlan.height : 1080);

  const std::string activeSpeakerId = tallySpeakerId();
  const int totalSources = static_cast<int>(multiviewSources_.size());
  const bool pgmPvw = multiviewLayoutMode_ != "grid";
  // Grid shows every source; the pgmPvw modes show up to tileCount source tiles.
  const int sourceCount = pgmPvw ? (std::min)(totalSources, (std::max)(1, multiviewTileCount_)) : totalSources;
  const auto layout = compositor::computeMultiviewLayout(multiviewLayoutMode_, sourceCount);
  renderPlan.renderPlanId = "multiview:" + multiviewLayoutMode_ + ":" + std::to_string(sourceCount);

  int order = 0;

  if (layout.hasProgramPreview) {
    const auto pgmRect = compositor::centeredAspectRect(layout.programCell, mvCanvasW, mvCanvasH);
    const auto pvwRect = compositor::centeredAspectRect(layout.previewCell, mvCanvasW, mvCanvasH);

    // Buffered Program samples the delivered frame. The fallback remaps the
    // current scene, as Preview still does. Sharing both completed bus frames
    // would also preserve frame timing and decoration sampling.
    if (modules_.compositor->programBufferFrames() > 0) {
      // Always retain the cell geometry, even when the current scene is empty.
      // The compositor samples the delivered Program texture from this marker.
      modules::CompositorRenderPlanLayer marker;
      marker.layerId = "multiview-pgm:buffer-cell";
      marker.rect = {pgmRect.x, pgmRect.y, pgmRect.width, pgmRect.height};
      marker.hasClipRect = true;
      marker.clipRect = marker.rect;
      marker.order = order++;
      marker.borderStyle = "none";
      renderPlan.layers.push_back(std::move(marker));
    } else {
      auto programPlan = buildCompositorRenderPlan(videoFrames);
      // Read the animator already advanced for this wall. Program remains the
      // animation authority for a wall shared across buses (#448). Not during
      // a Smart move: Program draws the move's own geometry.
      if (const auto* wall = smartMoveComposing() ? nullptr : tilesWallSources_.find(tilesLayer_.layerId)) {
        wall->applyLatest(programPlan, tilesLayer_.layerId);
      }
      renderPlan.layers.reserve(programPlan.layers.size() + static_cast<size_t>(sourceCount) + 1);
      appendMultiviewScene(renderPlan, programPlan, pgmRect, "multiview-pgm:", order);
    }

    // The Preview cell stays empty until a scene is cued. When both buses
    // carry the same Tiles wall, they read the same animator.
    if (hasPreviewScene()) {
      auto previewPlan = buildPreviewCompositorRenderPlan(videoFrames);
      if (const auto* wall = tilesWallSources_.find(previewTilesLayer_.layerId)) {
        wall->applyLatest(previewPlan, previewTilesLayer_.layerId);
      }
      appendMultiviewScene(renderPlan, previewPlan, pvwRect, "multiview-pvw:", order);
    }
  }

  // Source tiles: one centered-16:9 layer per source cell.
  const int placed = (std::min)(sourceCount, static_cast<int>(layout.sourceCells.size()));
  for (int index = 0; index < placed; ++index) {
    const auto& source = multiviewSources_[static_cast<size_t>(index)];
    const auto feed = resolveMultiviewFeed(source.kind, source.sourceId, source.participantId,
                                           source.captureDeviceId, source.mediaAssetId);
    modules::CompositorRenderPlanLayer layer;
    layer.layerId = "multiview:" + (source.sourceId.empty() ? std::to_string(index) : source.sourceId);
    layer.kind = feed.kind;
    layer.sourceId = feed.sourceId;
    layer.participantId = feed.participantId;
    layer.mediaAssetId = feed.mediaAssetId;
    const auto tileRect = compositor::centeredAspectRect(layout.sourceCells[static_cast<size_t>(index)], mvCanvasW, mvCanvasH);
    layer.rect = {tileRect.x, tileRect.y, tileRect.width, tileRect.height};
    layer.fitMode = "fit";

    // Active-speaker border baked into the texture (no consumer churn). The rest
    // get a thin neutral accent so tiles read as distinct cells.
    const bool isActiveSpeaker = !source.participantId.empty() && source.participantId == activeSpeakerId;
    if (isActiveSpeaker) {
      layer.borderStyle = "program";
      layer.borderColor = "#f5a623";
      layer.borderThickness = 6.f;
    } else {
      layer.borderStyle = "accent";
      layer.borderColor = "#3ddc97";
      layer.borderThickness = 2.f;
    }
    layer.order = order++;
    // #535 slice 4a fix round 2: the old guard (participantId/mediaAssetId
    // non-empty) skipped resolveMultiviewFeed's sourceId-only feeds (the
    // `else` branch above, reached when a multiview entry names neither a
    // capture device, media asset, nor participant) — those still deserve a
    // slate. No MV tile ever sets hasFillColor (it is a deliberately
    // sourceless flag for wall backgrounds/blank routes only), so every real
    // tile is annotated; the key rule in annotateLayerSource already handles
    // a sourceId-only tile by falling back to layer.sourceId.
    if (!layer.hasFillColor) {
      annotateLayerSource(layer, videoFrames, nowNs);
    }
    renderPlan.layers.push_back(std::move(layer));
  }

  // R3: multiview is a monitoring surface — every layer here keeps the held
  // frame regardless of the stored per-source policy. Round 2 correction:
  // this covers the PVW mirror cell (a no-op re-application — its layers
  // already went through this in buildPreviewCompositorRenderPlan) and the
  // source tiles just built above. It does NOT cover the PGM mirror cell in
  // the LIVE path (`programBufferFrames() > 0`): that cell is a single
  // texture-sampling marker layer with no per-source annotation at all — it
  // literally samples the already-delivered Program texture, so it correctly
  // MIRRORS Program (including a real black cut) by construction, not via
  // this override. Only the cold-start fallback branch just above (no
  // program buffer yet: the `else` that calls `buildCompositorRenderPlan`
  // and recomposes real layers) is a genuine per-layer PGM recompose this
  // call actually holds.
  holdDropoutForMonitoring(renderPlan);
  sourceGrades_.applyTo(renderPlan,videoFrames);
  return renderPlan;
}

std::vector<modules::MultiviewTileRect> MediaCore::buildMultiviewTiles(const std::string& activeSpeakerId) const {
  std::vector<modules::MultiviewTileRect> tiles;
  const int width = multiviewCanvasWidth_ > 0 ? multiviewCanvasWidth_ : outputWidth_;
  const int height = multiviewCanvasHeight_ > 0 ? multiviewCanvasHeight_ : outputHeight_;
  const float mvCanvasW = static_cast<float>(width > 0 ? width : 1920);
  const float mvCanvasH = static_cast<float>(height > 0 ? height : 1080);

  const int totalSources = static_cast<int>(multiviewSources_.size());
  const bool pgmPvw = multiviewLayoutMode_ != "grid";
  const int sourceCount = pgmPvw ? (std::min)(totalSources, (std::max)(1, multiviewTileCount_)) : totalSources;
  const auto layout = compositor::computeMultiviewLayout(multiviewLayoutMode_, sourceCount);

  // Program-route identities for source tally. A source tile whose feed matches a
  // program route reads tally "pgm". The core has no preview bus yet, so source
  // tiles never read "pvw" (TODO: refine once a core preview program exists).
  // What Program shows: the outgoing scene while a cold Take holds (Task 6).
  std::set<std::string> programKeys;
  for (const auto& route : onAirRoutes()) {
    if (!route.participantId.empty()) programKeys.insert("p:" + route.participantId);
    if (!route.captureDeviceId.empty()) programKeys.insert("c:" + route.captureDeviceId);
    if (!route.mediaAssetId.empty()) programKeys.insert("m:" + route.mediaAssetId);
  }

  auto assignRect = [&](modules::MultiviewTileRect& tile, const compositor::LayerRect& cell) {
    const auto r = compositor::centeredAspectRect(cell, mvCanvasW, mvCanvasH);
    tile.x = r.x;
    tile.y = r.y;
    tile.w = r.width;
    tile.h = r.height;
  };

  tiles.reserve(static_cast<size_t>(sourceCount) + 2);

  if (layout.hasProgramPreview) {
    modules::MultiviewTileRect pgm;
    pgm.role = "pgm";
    pgm.tally = "pgm";
    // " \xC2\xB7 " is a UTF-8 middle dot, spelled as bytes so it never depends on
    // the compiler's execution character set.
    pgm.label = multiviewProgramNotice_.empty() ? std::string("Program")
                                                : "Program \xC2\xB7 " + multiviewProgramNotice_;
    pgm.slot = -2;
    assignRect(pgm, layout.programCell);
    tiles.push_back(std::move(pgm));

    modules::MultiviewTileRect pvw;
    pvw.role = "pvw";
    pvw.tally = "pvw";
    pvw.label = multiviewPreviewNotice_.empty() ? std::string("Preview")
                                                : "Preview \xC2\xB7 " + multiviewPreviewNotice_;
    pvw.slot = -1;
    // The PVW cell renders the live preview composite (buildMultiviewRenderPlan),
    // not a specific roster source, so it carries no pinned sourceId/participantId
    // â€” clicking it is a no-op rather than cueing an arbitrary source. (It used to
    // pin multiviewSources_.front(), a fixed first-source feed that never swapped.)
    assignRect(pvw, layout.previewCell);
    tiles.push_back(std::move(pvw));
  }

  const int placed = (std::min)(sourceCount, static_cast<int>(layout.sourceCells.size()));
  for (int index = 0; index < placed; ++index) {
    const auto& source = multiviewSources_[static_cast<size_t>(index)];
    const auto feed = resolveMultiviewFeed(source.kind, source.sourceId, source.participantId,
                                           source.captureDeviceId, source.mediaAssetId);
    modules::MultiviewTileRect tile;
    tile.sourceId = feed.sourceId.empty() ? source.sourceId : feed.sourceId;
    tile.participantId = source.participantId;
    tile.slot = source.slot;
    tile.label = source.label;
    tile.role = "source";
    tile.activeSpeaker = !source.participantId.empty() && source.participantId == activeSpeakerId;

    std::string key;
    if (source.kind == "media" && !source.mediaAssetId.empty()) {
      key = "m:" + source.mediaAssetId;
    } else if (source.kind == "capture" && !source.captureDeviceId.empty()) {
      key = "c:" + source.captureDeviceId;
    } else if (!source.participantId.empty()) {
      key = "p:" + source.participantId;
    }
    tile.tally = (!key.empty() && programKeys.count(key) > 0) ? "pgm" : "none";
    assignRect(tile, layout.sourceCells[static_cast<size_t>(index)]);
    tiles.push_back(std::move(tile));
  }

  return tiles;
}

void MediaCore::configureSrtIngestSources(const rpc::Json& command) {
  std::vector<modules::SrtIngestSourceConfig> configs;
  const auto* sources = command.get("sources");
  if (!sources || !sources->isArray()) {
    (void)modules_.captureDevice->configureSrtIngestSources(configs);
    return;
  }

  configs.reserve(sources->asArray().size());
  for (const auto& source : sources->asArray()) {
    modules::SrtIngestSourceConfig config;
    config.id = source.getString("id");
    config.deviceId = source.getString("deviceId");
    config.name = source.getString("name");
    config.mode = source.getString("mode", "listener");
    config.host = source.getString("host", "0.0.0.0");
    config.port = static_cast<int>(source.getNumber("port", 10000));
    config.latencyMs = static_cast<int>(source.getNumber("latencyMs", 120));
    config.streamId = source.getString("streamId");
    config.passphrase = source.getString("passphrase");
    if (config.deviceId.empty()) {
      config.deviceId = config.id;
    }
    if (config.name.empty()) {
      config.name = config.deviceId;
    }
    configs.push_back(std::move(config));
  }
  (void)modules_.captureDevice->configureSrtIngestSources(configs);
}

void MediaCore::configureRtmpIngestSources(const rpc::Json& command) {
  std::vector<modules::RtmpIngestSourceConfig> configs;
  const auto* sources = command.get("sources");
  if (sources && sources->isArray()) {
    configs.reserve(sources->asArray().size());
    for (const auto& source : sources->asArray()) {
      modules::RtmpIngestSourceConfig config;
      config.id = source.getString("id");
      config.deviceId = source.getString("deviceId");
      config.name = source.getString("name");
      config.url = source.getString("url");
      if (config.deviceId.empty()) config.deviceId = config.id;
      if (config.name.empty()) config.name = config.deviceId;
      configs.push_back(std::move(config));
    }
  }
  (void)modules_.captureDevice->configureRtmpIngestSources(configs);
}

namespace {

int clampInt(int value, int minValue, int maxValue) {
  return std::max(minValue, std::min(maxValue, value));
}

double clampDouble(double value, double minValue, double maxValue) {
  return std::max(minValue, std::min(maxValue, value));
}

int calculateSmartGainDb(int inputLevel) {
  const int delta = 68 - inputLevel;
  if (delta > 28) return 6;
  if (delta > 14) return 3;
  if (delta < -12) return -4;
  if (delta < -4) return -2;
  return 0;
}

std::string audioStatusFor(bool muted, int gainDb) {
  if (muted) return "muted";
  if (gainDb > 0) return "boosting";
  if (gainDb < 0) return "ducking";
  return "balanced";
}


std::string protocolAudioStatusForDsp(const modules::AudioParticipantMixMetrics& participant) {
  if (participant.muted) return "muted";
  if (participant.noiseSuppressionActive) return "cleaning";
  if (participant.gainDb > 0) return "boosting";
  if (participant.gainDb < 0) return "ducking";
  return "balanced";
}

}  // namespace



void MediaCore::updateProgramLoudnessMeter(const std::vector<float>& interleaved, int channels, int sampleRate) {
  if (interleaved.empty() || channels <= 0 || sampleRate <= 0) {
    return;  // no new program signal this tick; hold the last meter values
  }
  const size_t frames = interleaved.size() / static_cast<size_t>(channels);
  if (frames == 0) {
    return;
  }

  std::vector<float> chunkL(frames);
  std::vector<float> chunkR(frames);
  for (size_t index = 0; index < frames; ++index) {
    chunkL[index] = interleaved[index * static_cast<size_t>(channels)];
    chunkR[index] = channels == 1 ? chunkL[index] : interleaved[index * static_cast<size_t>(channels) + 1];
  }

  const double rate = static_cast<double>(sampleRate);
  // Integrated loudness: feed the continuous BS.1770 meter, which forms 400 ms
  // gating blocks (100 ms hop) and applies the absolute (-70 LUFS) then relative
  // (-10 LU) gates per the spec.
  if (programIntegratedMeter_.sampleRateHz() != rate) {
    programIntegratedMeter_.reset(rate);
  }
  programIntegratedMeter_.process(chunkL.data(), chunkR.data(), frames);

  // The continuous K-weighted stream already supplies both windows. Never
  // re-filter three seconds of history on the 20 ms audio deadline for meters.
  programLufsMomentary_ = programIntegratedMeter_.momentaryLufs();
  programLufsShortTerm_ = programIntegratedMeter_.shortTermLufs();
  // True peak: STREAMING 4x-oversampled detector (B2). The old per-chunk
  // computeTruePeakDbfs zero-padded both block edges, so inter-sample peaks
  // near/straddling a 20ms boundary were misread (~+0.4 dB over-report on
  // ISP-heavy content — #309 verification note). The streaming state keeps the
  // sinc history across chunks; display still holds a slowly-decaying peak.
  const double chunkTruePeak =
      std::max(modules::streamingTruePeakBlockDbfs(programTruePeakMeterL_, chunkL.data(), frames),
               modules::streamingTruePeakBlockDbfs(programTruePeakMeterR_, chunkR.data(), frames));
  programTruePeakDbfs_ = std::max(chunkTruePeak, programTruePeakDbfs_ - 0.5);
  programTruePeakTickLinear_ = modules::dbfsToLinear(chunkTruePeak);  // raw, for the fast meters
  programLufsIntegrated_ = programIntegratedMeter_.integratedLufs();
  virtualCamera_->setProgramLoudness(programLufsShortTerm_, programIntegratedMeter_.shortTermReady());
}





const std::vector<float>& MediaCore::programAudioTapPcm() const {
  return audioBusTapPcm("master");
}

std::vector<std::string> MediaCore::routedAudioBusIds() const {
  std::vector<std::string> ids;
  ids.reserve(routedBusPcm_.size());
  for (const auto& [busId, pcm] : routedBusPcm_) {
    if (!pcm.empty() && busId != kRemoteMonitorBusId) {  // rmon is a monitor feed, not a routed bus
      ids.push_back(busId);
    }
  }
  return ids;
}

const std::vector<float>& MediaCore::audioBusTapPcm(const std::string& busId) const {
  static const std::vector<float> kEmptyTap;
  const auto found = routedBusPcm_.find(busId);
  return found == routedBusPcm_.end() ? kEmptyTap : found->second;
}













// PR22: a destination's state and terminal outcome, decided purely.
//
// The adapters (RTMP/SRT/NDI) publish cumulative counters and a status string.
// "Is it still producing?" is a question about TIME, which none of them track,
// so the freshness evidence is remembered here and the DECISION is delegated to
// core::SenderLifecyclePolicy — the same rule the recording writer obeys, with
// the same declared staleness budget. A stream that dies mid-show therefore
// decays out of `producing` on its own instead of reporting the last status the
// adapter happened to write.




rpc::Json MediaCore::captureDevicesState() const {
  auto devices = modules_.captureDevice->enumerate();
  // Browser sources present as capture devices (kind "browser") so the shell's
  // Sources pickers list them exactly like screens.
  auto browserDevices = browserSources_->enumerate();
  devices.insert(devices.end(), browserDevices.begin(), browserDevices.end());
  return captureDeviceArray(devices);
}



void MediaCore::advanceOverlayAnimation(double frameIntervalMs) {
  overlayAnimationClockMs_ += frameIntervalMs;
  std::vector<std::string> retired;
  for (auto& [overlayId, asset] : overlayAssets_) {
    if (asset.keyPhase == "building-in" || asset.keyPhase == "building-out") {
      // The shell and compositor must share one timing contract. Using the old
      // fixed 420 ms clock here while the shell waited for the operator's
      // buildInMs/buildOutMs caused the core to settle/retire a key early and
      // then recreate it on the next phase command -- the visible bounce.
      const double phaseDurationMs = static_cast<double>(
          asset.keyPhase == "building-in" ? asset.buildInMs : asset.buildOutMs);
      const float step = phaseDurationMs > 0.0
                             ? static_cast<float>(frameIntervalMs / phaseDurationMs)
                             : 1.f;
      asset.keyProgress = std::min(1.f, asset.keyProgress + step);
      if (asset.keyProgress >= 1.f) {
        if (asset.keyPhase == "building-in") {
          asset.keyPhase = "on-air";
          asset.keyProgress = 1.f;
        } else if (asset.retireAfterBuildOut) {
          // Native-owned build-out settled -> retire the asset entirely.
          retired.push_back(overlayId);
        } else {
          // Shell-owned lower-third build-out has settled. Keep one invisible
          // layer until the explicit hidden command arrives. Repeated scene
          // syncs can now update this same stable layer instead of recreating a
          // fresh key and flashing it back on screen.
          asset.keyProgress = 1.f;
        }
      }
    } else {
      asset.keyProgress = 1.f;
    }
  }
  for (const auto& overlayId : retired) {
    overlayAssets_.erase(overlayId);
    overlayIds_.erase(overlayId);
  }
  overlayCount_ = static_cast<int>(overlayIds_.size());
}

modules::CompositorRenderPlan MediaCore::buildProgramScenePlan(const std::vector<modules::VideoFrame>& videoFrames) const {
  auto plan = buildRenderPlanForScene(sceneId_, routeCount_, overlayCount_, sceneBackground_, sceneRoutes_,
                                      colorGrade_, overlayAssets_, captionEnabled_, captionText_, captionSpeaker_,
                                      videoFrames, tilesLayer_);
  plan.warnings.insert(plan.warnings.end(), sceneValidationWarnings_.begin(), sceneValidationWarnings_.end());
  graphicsInstances_.append(plan, false, videoFrames, graphics::GraphicsInstances::ScopePass::Scene);
  return plan;
}

modules::CompositorRenderPlan MediaCore::buildCompositorRenderPlan(const std::vector<modules::VideoFrame>& videoFrames) const {
  auto plan = applyTakeTransition(buildProgramScenePlan(videoFrames), videoFrames);
  graphicsInstances_.append(plan, false, videoFrames, graphics::GraphicsInstances::ScopePass::Global);
  appendOgrafLayers(plan, videoFrames, "program");
  programBlackout_.append(plan);
  return plan;
}

modules::CompositorRenderPlan MediaCore::applyTakeTransition(
    modules::CompositorRenderPlan incoming,
    const std::vector<modules::VideoFrame>& videoFrames) const {
  if (takeTransition_.waitingForColdMedia) {
    auto outgoing = buildRenderPlanForScene(
        takeTransition_.outgoingSceneId,
        static_cast<int>(takeTransition_.outgoingRoutes.size()),
        static_cast<int>(takeTransition_.outgoingOverlays.size()),
        takeTransition_.outgoingBackground, takeTransition_.outgoingRoutes,
        takeTransition_.outgoingColorGrade, takeTransition_.outgoingOverlays,
        takeTransition_.outgoingCaptionEnabled, takeTransition_.outgoingCaptionText,
        takeTransition_.outgoingCaptionSpeaker, videoFrames, takeTransition_.outgoingTiles);
    graphicsInstances_.append(outgoing, false, videoFrames, graphics::GraphicsInstances::ScopePass::Scene);
    // A Smart move re-Take taken mid-move holds the picture Program last drew.
    compositor::smart_move::placeAt(takeTransition_.smartMoveFrom, outgoing.layers);
    return outgoing;
  }
  if (!takeTransition_.active || takeTransition_.mode == "cut") {
    return incoming;
  }

  const float progress = static_cast<float>((std::max)(0.0, (std::min)(
      1.0, takeTransition_.durationMs > 0.0
          ? takeTransition_.elapsedMs / takeTransition_.durationMs
          : 1.0)));
  auto outgoing = prepareTakeSides(incoming, videoFrames);

  auto scaleOpacity = [](std::vector<modules::CompositorRenderPlanLayer>& layers, float amount) {
    for (auto& layer : layers) {
      layer.opacity = (std::max)(0.f, (std::min)(1.f, layer.opacity * amount));
    }
  };

  modules::CompositorRenderPlan combined = incoming;
  combined.renderPlanId = "take:" + takeTransition_.operationId + ":" +
      std::to_string(takeTransition_.revision) + ":" + incoming.renderPlanId;
  combined.layers.clear();
  combined.layers.reserve(outgoing.layers.size() + incoming.layers.size() + 1);

  if (takeTransition_.mode == "smart-move") {
    // Clear: graphics leaving at the cut play their exit over the outgoing look,
    // drawn exactly (as the cold hold does). Then the move (spec 5.3), from the
    // match cached on the first moving frame when there is one.
    if (takeTransition_.clearRemainingMs > 0.0) {
      combined.layers = std::move(outgoing.layers);
      // A re-Take mid-move clears over the picture Program last drew.
      compositor::smart_move::placeAt(takeTransition_.smartMoveFrom, combined.layers);
    } else if (takeTransition_.smartMoveLogged) {
      (void)compositor::smart_move::compose(takeTransition_.smartMoveMatches, std::move(outgoing.layers),
          std::move(incoming.layers), takeTransition_.elapsedMs, takeTransition_.durationMs,
          takeTransition_.smartMoveFrom, combined.layers);
    } else {
      (void)compositor::smart_move::compose(std::move(outgoing.layers), std::move(incoming.layers),
          takeTransition_.elapsedMs, takeTransition_.durationMs, takeTransition_.smartMoveFrom, combined.layers);
    }
  } else if (takeTransition_.mode == "fade") {
    scaleOpacity(outgoing.layers, 1.f - progress);
    scaleOpacity(incoming.layers, progress);
    combined.layers.insert(combined.layers.end(), outgoing.layers.begin(), outgoing.layers.end());
    combined.layers.insert(combined.layers.end(), incoming.layers.begin(), incoming.layers.end());
  } else if (takeTransition_.mode == "dip") {
    const float incomingAmount = progress <= 0.5f ? 0.f : (progress - 0.5f) * 2.f;
    combined.layers.insert(combined.layers.end(), outgoing.layers.begin(), outgoing.layers.end());
    modules::CompositorRenderPlanLayer dip;
    dip.layerId = "take-dip:" + takeTransition_.operationId;
    dip.kind = "tiles-background";
    dip.order = 100000;
    dip.rect = {0.f, 0.f, 1.f, 1.f};
    dip.hasFillColor = true;
    dip.fillColor = takeTransition_.dipColor;
    dip.opacity = (std::min)(1.f, progress * 2.f);
    combined.layers.push_back(std::move(dip));
    scaleOpacity(incoming.layers, incomingAmount);
    for (auto& layer : incoming.layers) layer.order += 100000;
    combined.layers.insert(combined.layers.end(), incoming.layers.begin(), incoming.layers.end());
  } else {
    modules::CompositorLayerRect reveal{0.f, 0.f, progress, 1.f};
    if (takeTransition_.direction == "right-to-left") {
      reveal.x = 1.f - progress;
    } else if (takeTransition_.direction == "top-to-bottom") {
      reveal = {0.f, 0.f, 1.f, progress};
    } else if (takeTransition_.direction == "bottom-to-top") {
      reveal = {0.f, 1.f - progress, 1.f, progress};
    }
    for (auto& layer : incoming.layers) {
      if (layer.hasClipRect) {
        const float left = (std::max)(layer.clipRect.x, reveal.x);
        const float top = (std::max)(layer.clipRect.y, reveal.y);
        const float right = (std::min)(layer.clipRect.x + layer.clipRect.width, reveal.x + reveal.width);
        const float bottom = (std::min)(layer.clipRect.y + layer.clipRect.height, reveal.y + reveal.height);
        layer.clipRect = {left, top, (std::max)(0.f, right - left), (std::max)(0.f, bottom - top)};
      } else {
        layer.hasClipRect = true;
        layer.clipRect = reveal;
      }
    }
    combined.layers.insert(combined.layers.end(), outgoing.layers.begin(), outgoing.layers.end());
    combined.layers.insert(combined.layers.end(), incoming.layers.begin(), incoming.layers.end());
  }
  combined.warnings.insert(combined.warnings.end(), outgoing.warnings.begin(), outgoing.warnings.end());
  return combined;
}

void MediaCore::carryFramingGlides(const std::vector<SceneRouteState>& previousRoutes,
                                   const std::vector<double>& glideMs, const std::vector<bool>& routeIdOnWire) {
  const auto count = [](const std::vector<SceneRouteState>& routes, const std::string& routeId) {
    return std::count_if(routes.begin(), routes.end(), [&](const SceneRouteState& r) { return r.routeId == routeId; });
  };
  for (std::size_t i = 0; i < sceneRoutes_.size() && i < glideMs.size(); ++i) {
    auto& route = sceneRoutes_[i];
    // Continuity needs ONE unambiguous route: a wire routeId, unique in both
    // graphs. Anything else applies at once.
    if (!routeIdOnWire[i] || count(sceneRoutes_, route.routeId) != 1 || count(previousRoutes, route.routeId) != 1) continue;
    const auto prior = std::find_if(previousRoutes.begin(), previousRoutes.end(),
        [&](const SceneRouteState& r) { return r.routeId == route.routeId; });
    // A new occupant never glides from the previous person's framing.
    if (prior->mode != route.mode || prior->participantId != route.participantId || prior->personId != route.personId ||
        prior->captureDeviceId != route.captureDeviceId || prior->mediaAssetId != route.mediaAssetId ||
        prior->mediaAssetPath != route.mediaAssetPath) continue;
    route.framingGlide = compositor::retargetFramingGlide(prior->framingGlide, prior->framing(), route.framing(), glideMs[i]);
  }
}

void MediaCore::advanceFramingGlides(double frameIntervalMs) {
  // Render clock, for the frame just drawn (called before the Take state
  // advances, so it reads what that frame showed): a glide's first frame shows
  // t = 0, and a glide's clock runs only while Program draws its route — the
  // outgoing copy through a Take or cold hold, not the incoming scene in Clear.
  const auto drawn = compositor::programSidesDrawn(takeTransition_.active, takeTransition_.mode,
      takeTransition_.waitingForColdMedia, takeTransition_.clearRemainingMs);
  if (drawn.incoming)
    for (auto& route : sceneRoutes_) route.framingGlide.advance(frameIntervalMs);
  if (drawn.outgoing)
    for (auto& route : takeTransition_.outgoingRoutes) route.framingGlide.advance(frameIntervalMs);
}

void MediaCore::advanceTakeTransition(double frameIntervalMs) {
  // A transition to cold media starts when the hold releases: elapsedMs stays 0
  // through the hold, is 0 on the first released frame, and advances from there.
  const double step = (std::max)(0.0, frameIntervalMs);
  // Smart move gate watchdog (#1421): Settle releases held entrances long
  // before this; reaching it is a defect, so it logs loudly. Cold-hold ticks
  // are not counted (the cut has not happened).
  if (graphicsInstances_.entrancesHeld() && !takeTransition_.waitingForColdMedia) {
    smartMoveGateHeldMs_ += step;
    if (smartMoveGateHeldMs_ >= kSmartMoveMaxClearMs + takeTransition_.durationMs + kSmartMoveGateWatchdogSlackMs) {
      graphicsInstances_.releaseEntrances();
      smartMoveGateLines_.push_back("[take-smart-move] watchdog released held entrances op=" +
          takeTransition_.operationId + " heldMs=" + std::to_string(static_cast<int>(std::lround(smartMoveGateHeldMs_))) + "\n");
      if (smartMoveGateLines_.size() > 16) smartMoveGateLines_.erase(smartMoveGateLines_.begin());
      ::corevideo::core::nativeLogf("%s", smartMoveGateLines_.back().c_str());
      smartMoveGateHeldMs_ = 0.0;
    }
  }
  if (!takeTransition_.active || takeTransition_.waitingForColdMedia) return;
  if (takeTransition_.mode == "smart-move") {
    // Clear runs first; the move's clock starts on the frame after it ends, so
    // the first moving frame is drawn at elapsedMs 0 (from the drawn boxes).
    if (takeTransition_.clearRemainingMs > 0.0) {
      const double spent = (std::min)(takeTransition_.clearRemainingMs, step);
      takeTransition_.clearRemainingMs -= spent;
      takeTransition_.smartMoveClearMs += spent;
      // A long tick (a stall, over 100 ms) that ends Clear carries its leftover
      // into the move, as the gate watchdog above counts the whole tick. An
      // ordinary frame's remainder is dropped so the first moving frame is
      // still drawn at elapsedMs 0.
      const double leftover = step - spent;
      if (takeTransition_.clearRemainingMs > 0.0 || step <= 100.0 || leftover <= 0.0) return;
      takeTransition_.elapsedMs = (std::min)(takeTransition_.durationMs, leftover);
      return;
    }
    // The move's last frame is drawn AT T (s(T) = 1 exactly), and Settle is the
    // tick after it, so the first settled frame repeats that frame's geometry.
    if (takeTransition_.elapsedMs < takeTransition_.durationMs) {
      takeTransition_.elapsedMs = (std::min)(takeTransition_.durationMs, takeTransition_.elapsedMs + step);
      return;
    }
  } else {
    takeTransition_.elapsedMs = (std::min)(takeTransition_.durationMs, takeTransition_.elapsedMs + step);
    if (takeTransition_.elapsedMs < takeTransition_.durationMs) return;
  }
  takeTransition_.active = false;
  // Settle: the held entrances start now, so they play on the first settled
  // frame (the next render), never over the move.
  if (takeTransition_.mode == "smart-move") graphicsInstances_.releaseEntrances();
  takeTransition_.outgoingRoutes.clear();
  takeTransition_.outgoingOverlays.clear();
  takeTransition_.outgoingTiles = {};
  takeTransition_.smartMoveMatches.clear();
  // #1410: the outgoing scene has left Program: its clips and stills go now
  // (back to Cued on Preview, or released), not at the press.
  syncStillMediaDesired();
  syncMediaTransportsDesired();
}

const char* MediaCore::smartMovePhaseOf(const TakeTransitionState& state) {
  if (state.mode != "smart-move") return nullptr;
  if (!state.active) return "settled";
  // A cold hold keeps the outgoing look on Program exactly, as Clear does;
  // nothing moves until the release and Clear are over.
  return state.waitingForColdMedia || state.clearRemainingMs > 0.0 ? "clearing" : "moving";
}

modules::CompositorRenderPlan MediaCore::prepareTakeSides(
    modules::CompositorRenderPlan& incoming, const std::vector<modules::VideoFrame>& videoFrames) const {
  auto outgoing = buildRenderPlanForScene(
      takeTransition_.outgoingSceneId,
      static_cast<int>(takeTransition_.outgoingRoutes.size()),
      static_cast<int>(takeTransition_.outgoingOverlays.size()),
      takeTransition_.outgoingBackground,
      takeTransition_.outgoingRoutes,
      takeTransition_.outgoingColorGrade,
      takeTransition_.outgoingOverlays,
      takeTransition_.outgoingCaptionEnabled,
      takeTransition_.outgoingCaptionText,
      takeTransition_.outgoingCaptionSpeaker,
      videoFrames,
      takeTransition_.outgoingTiles);

  graphicsInstances_.append(outgoing, false, videoFrames, graphics::GraphicsInstances::ScopePass::Scene);

  // Smart move moves boxes from where the outgoing wall DREW them: its latest
  // sampled geometry, read only (the wall is never advanced here).
  if (takeTransition_.mode == "smart-move" && takeTransition_.outgoingTiles.present) {
    if (const auto* wall = tilesWallSources_.find(takeTransition_.outgoingTiles.layerId)) {
      wall->applyLatest(outgoing, takeTransition_.outgoingTiles.layerId);
    }
  }

  // One combined plan has one global grade. Bake each scene's global grade into
  // the layers that do not already carry a route-specific grade, then neutralize
  // the combined global value so outgoing and incoming retain their own look.
  auto bakeSceneGrade = [](modules::CompositorRenderPlan& plan) {
    for (auto& layer : plan.layers) {
      if (!layer.hasColorGrade) {
        layer.hasColorGrade = true;
        layer.colorGrade = plan.colorGrade;
      }
    }
    plan.colorGrade = {};
  };
  bakeSceneGrade(outgoing);
  bakeSceneGrade(incoming);

  auto namespaceLayers = [](std::vector<modules::CompositorRenderPlanLayer>& layers,
                            const std::string& prefix, int orderOffset) {
    for (auto& layer : layers) {
      layer.layerId = prefix + layer.layerId;
      layer.order += orderOffset;
    }
  };

  namespaceLayers(outgoing.layers, "take-out:", 0);
  namespaceLayers(incoming.layers, "take-in:", 100000);
  return outgoing;
}

void MediaCore::observeSmartMoveStart(const std::vector<modules::VideoFrame>& videoFrames) {
  auto& take = takeTransition_;
  if (!smartMoveComposing() || take.waitingForColdMedia || take.clearRemainingMs > 0.0 || take.smartMoveLogged) {
    return;
  }
  // Once per Take, never per frame: one extra build of both sides, one match.
  auto incoming = buildProgramScenePlan(videoFrames);
  auto outgoing = prepareTakeSides(incoming, videoFrames);
  take.smartMoveMatches = compositor::smart_move::matchTake(outgoing.layers, incoming.layers);
  std::vector<modules::CompositorRenderPlanLayer> scratch;
  take.smartMoveSummary = compositor::smart_move::compose(take.smartMoveMatches, std::move(outgoing.layers),
      std::move(incoming.layers), 0.0, take.durationMs, take.smartMoveFrom, scratch);
  take.smartMoveLogged = true;
  const auto& summary = take.smartMoveSummary;
  ::corevideo::core::nativeLogf(
      "[take-smart-move] op=%s matched=%d in=%d out=%d faded=%d stayed=%d clearMs=%d T=%d\n",
      take.operationId.c_str(), summary.matched, summary.slidIn, summary.slidOut, summary.faded, summary.stayed,
      static_cast<int>(std::lround(take.smartMoveClearMs)), static_cast<int>(std::lround(take.durationMs)));
}

modules::CompositorRenderPlan MediaCore::buildPreviewCompositorRenderPlan(const std::vector<modules::VideoFrame>& videoFrames, bool rehearsal) const {
  // The preview scene composites its own routes/background/overlays/grade. Captions
  // are a program broadcast element, so the preview bus renders no caption band.
  auto plan = previewSceneActive_ ? buildRenderPlanForScene(previewSceneId_, previewRouteCount_, previewOverlayCount_,
                                      previewSceneBackground_, previewSceneRoutes_, previewColorGrade_,
                                      previewOverlayAssets_, /*captionEnabled=*/false, std::string{}, std::string{},
                                      videoFrames, previewTilesLayer_) : modules::CompositorRenderPlan{};
  if (!previewSceneActive_) {
    // A standalone graphics cue must not turn the legacy default source gallery
    // into a new preview subscription. Its canvas has no video reference until
    // the operator selects a Preview scene.
    plan.renderPlanId = "graphics-cue";
    plan.width = outputWidth_; plan.height = outputHeight_; plan.fps = outputFps_;
  }
  // PERSISTENT SOURCES (spec 2026-09-10 §2): Preview and Program address the
  // SAME media source, with NO exception since #535 slice 3b. The paused clip
  // cue used to keep a "preview:" namespace of its own, because the poster and
  // Program's rolling copy were two decoders at two playback positions. They
  // are ONE transport entry now (one id, one decoder, one clock) whose Cued /
  // Live state is decided at command time, so a second namespace would split
  // the very source the slice exists to keep whole.
  // R3: preview keeps the held frame — never a black cut — regardless of the
  // stored per-source policy; only the real Program pass reads it.
  graphicsInstances_.append(plan, true, videoFrames, rehearsal ? graphics::GraphicsInstances::ScopePass::Rehearsal : graphics::GraphicsInstances::ScopePass::All);
  appendOgrafLayers(plan, videoFrames, "preview");
  holdDropoutForMonitoring(plan);
  return plan;
}

bool MediaCore::hasPreviewScene() const {
  // Composite the preview bus whenever a preview scene has been synced with at least one
  // layer. Compositing single-source previews too (not just multi-layer) keeps the WinUI
  // logic simple and CORRECT: the composite is stable/always-on once a scene is set, so a
  // multi-layerâ†’single-source preview switch never strands the consumer on a stale texture
  // (the preview-shared-texture event is structural-change-gated and never re-emits an
  // "off" state). Live video still requires a per-frame recomposite regardless, so gating
  // out the single-source case would not save the per-frame GPU pass anyway.
  if (graphicsInstances_.hasCue()) return true;
  if (!previewSceneActive_) {
    return false;
  }
  // Re-review finding B: the wall COUNTS as a layer. This tally used to be
  // routes + background + overlays only, so a CoreVideo Tiles preview scene
  // was invisible to it — and with gallery routes now guaranteed empty at
  // serialization time (BuildProductionSyncContext), a Tiles preview with no
  // media background and no overlay scored ZERO. The third composite never
  // ran, the preview shared-texture handle was cleared, and the shell fell
  // back to the single-source preview path: the operator's preview monitor
  // simply never showed the wall it was about to take. That is the gap
  // MediaCoreCommandBuilderTests.TilesNodeRidesSetPreviewSceneToo believes it
  // is protecting — the node was arriving; nothing composited it.
  //
  // `.present`, not `present && !members.empty()`, deliberately — the same
  // gate as buildRenderPlanForScene's wallActive (finding A). A configured
  // wall ALWAYS emits at least its background layer, so it always contributes
  // exactly one layer here; using the members-aware form would make the
  // preview go dark in precisely the all-cameras-off state finding A exists
  // to fix, and would put the two gates back out of agreement.
  const int wallLayers = previewTilesLayer_.present ? 1 : 0;
  const int layerCount = previewRouteCount_ + (previewSceneBackground_.enabled ? 1 : 0) +
                         static_cast<int>(previewOverlayAssets_.size()) + wallLayers;
  return layerCount >= 1;
}

modules::CompositorRenderPlan MediaCore::buildRenderPlanForScene(
    const std::string& sceneId,
    int routeCount,
    int overlayCount,
    const SceneBackgroundState& sceneBackground,
    const std::vector<SceneRouteState>& sceneRoutes,
    const modules::CompositorColorGrade& colorGrade,
    const std::map<std::string, OverlayAssetState>& overlayAssets,
    bool captionEnabled,
    const std::string& captionText,
    const std::string& captionSpeaker,
    const std::vector<modules::VideoFrame>& videoFrames,
    const TilesLayerState& wall) const {
  modules::CompositorRenderPlan renderPlan;
  renderPlan.renderPlanId = sceneId + ":" + std::to_string(routeCount) + ":" + std::to_string(overlayCount);
  renderPlan.sceneId = sceneId;
  renderPlan.width = outputWidth_;
  renderPlan.height = outputHeight_;
  renderPlan.fps = outputFps_;
  renderPlan.colorGrade = colorGrade;
  // #535 slice 4a: one clock read per plan build, shared by every
  // annotateLayerSource call below (never per-frame/per-layer).
  const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();

  // A CONFIGURED WALL OWNS THIS SCENE'S VIDEO LAYERS — with or without members.
  //
  // This used to read `wall.present && !wall.members.empty()`, on the theory
  // that a members-less `tiles` node should "render exactly like no wall".
  // That is wrong, and wrong in the on-air direction (re-review finding A,
  // same family as the empty-plan defect below).
  // `TilesLayerPayloadBuilder.Build` emits `members: []` whenever every guest
  // is video-off or the roster is momentarily empty — an ORDINARY meeting
  // state, not an edge case. With the old gate, a live Tiles scene where all
  // cameras go off stopped suppressing the legacy full-canvas fallback AND
  // stopped emitting its background, so PROGRAM (and therefore the virtual
  // camera, every recording and every stream) showed an improvised grid of
  // every decoded source. The shell can no longer accidentally mask it either:
  // a gallery scene now serialises an EMPTY route list by construction, so
  // `sceneRoutes` is empty and the fallback branch is exactly what runs.
  //
  // A configured wall with nobody live shows its BACKGROUND. That is the rule
  // the background-above-the-admission-gate fix established; `wall.present` is
  // the gate that actually expresses it.
  // Regression test: TilesRenderPlan.AMemberLessWallStillOwnsTheSceneAndEmitsItsBackground.
  const bool wallActive = wall.present;
  SpeakerFloor speakerFloor;
  // Identity links belong to sources, not layer order. A capture alias declared
  // on a later route must also apply to an earlier route using that camera.
  for (const auto& route : sceneRoutes) {
    if (route.mode == "capture-input" && !route.captureDeviceId.empty() && !route.personId.empty())
      speakerFloor.observeSource("capture:" + route.captureDeviceId, route.personId);
  }

  int videoLayerIndex = 0;
  const int videoLayerCount = routeCount > 0 ? routeCount : static_cast<int>(videoFrames.size());
  if (sceneBackground.enabled) {
    modules::CompositorRenderPlanLayer layer;
    layer.layerId = "background:" + sceneBackground.mediaAssetId;
    layer.kind = "media-background";
    layer.sourceId = layer.layerId;
    layer.mediaAssetId = sceneBackground.mediaAssetId;
    layer.mediaAssetName = sceneBackground.mediaAssetName;
    layer.mediaAssetKind = sceneBackground.mediaAssetKind;
    layer.mediaAssetPath = sceneBackground.mediaAssetPath;
    layer.mediaAssetLoop = true;
    layer.order = -100;
    layer.rect = {0.f, 0.f, 1.f, 1.f};
    layer.fitMode = "fill";
    layer.sourceScale = 1.f;
    layer.sourceOffsetX = 0.f;
    layer.sourceOffsetY = 0.f;
    layer.borderStyle = "none";
    layer.borderThickness = 0.f;
    // #535 slice 4a: layer.sourceId ("background:<assetId>") IS the bus key —
    // since slice 3b the media bus source IS the transport entry, and
    // MediaTransports::selectVideo stamps the frame's participantId from the
    // transport's own sourceId, which is this same string for backgrounds.
    // annotateLayerSource's key rule already falls back to sourceId when
    // participantId is empty.
    annotateLayerSource(layer, videoFrames, nowNs);
    renderPlan.layers.push_back(std::move(layer));
  }
  if (!sceneRoutes.empty()) {
    renderPlan.layers.reserve(static_cast<size_t>(sceneRoutes.size() + overlayCount));
    // Resolved once per plan, and only when a follow-speaker route needs it.
    const bool hasFollowSpeakerRoute = std::any_of(sceneRoutes.begin(), sceneRoutes.end(), [](const auto& route) {
      return route.mode == "active-speaker" && route.participantId.empty() &&
             route.captureDeviceId.empty() && route.mediaAssetId.empty();
    });
    // L1: only a tick that HAS frames can bind anyone (the binding is frame-validated),
    // so a frameless plan build — the audio worker's `buildCompositorRenderPlan({})`,
    // `sessionState`, `armTakeRecord` — skips the lookup and never takes
    // ZoomEngineRuntime::mutex_ under coreMutex for nothing (the audio gather was
    // cleaned of exactly that pattern). With no frames the layer renders empty anyway.
    // #1387: one person per plan. A guest with their own fixed box in this scene
    // would be refused the follow route's person slot (an EMPTY spot), or would
    // take it first and empty their own box. The follow spot skips them and holds
    // the last other speaker. Workspace-authored routes may deliberately reuse a
    // feed, so only boxes the refusal below would apply to count.
    std::unordered_set<std::string> boxedGuests;
    if (hasFollowSpeakerRoute && !videoFrames.empty()) {
      const bool legacyFollowRoute = std::any_of(sceneRoutes.begin(), sceneRoutes.end(), [](const auto& route) {
        return route.mode == "active-speaker" && route.participantId.empty() &&
               route.captureDeviceId.empty() && route.mediaAssetId.empty() && !route.workspaceAuthored;
      });
      for (const auto& route : sceneRoutes) {
        if (route.mode == "active-speaker" && route.participantId.empty()) continue;
        if (!legacyFollowRoute && route.workspaceAuthored) continue;
        const auto fixed = resolveRouteSource({route.mode, route.mediaAssetId, route.mediaAssetPath,
            route.captureDeviceId, route.participantId, {}, {}});
        if (fixed.kind == "participant-video" && !fixed.participantId.empty())
          boxedGuests.insert(fixed.participantId);
      }
    }
    const std::string directedSpeaker = hasFollowSpeakerRoute && !videoFrames.empty()
                                            ? followSpeakerForRoutes(videoFrames, boxedGuests)
                                            : std::string{};
    // C03: needs no frames, so the frameless builds (armTakeRecord, sessionState,
    // the audio worker) name the share too.
    const std::string screenShareFrameKey = screenShareHold_.bind(sceneId);
    for (const auto& route : sceneRoutes) {
      modules::CompositorRenderPlanLayer layer;
      layer.layerId = "route:" + route.routeId;
      auto binding = resolveRouteSource({route.mode, route.mediaAssetId, route.mediaAssetPath,
          route.captureDeviceId, route.participantId, directedSpeaker, screenShareFrameKey});
      bool duplicatePerson = false;
      if (binding.kind == "participant-video" && !binding.sourceId.empty()) {
        speakerFloor.observeSource(binding.sourceId, route.personId);
        // Explicit workspace instances reuse a feed without another capture/subscription.
        // Legacy/automatic routes retain the one-person-slot safety policy.
        if (!route.workspaceAuthored && !speakerFloor.claimPersonSlot(binding.sourceId)) {
          duplicatePerson = true;
          renderPlan.warnings.push_back("Duplicate person slot refused: route:" + route.routeId);
          binding.sourceId.clear();
          binding.participantId.clear();
        }
      }
      layer.kind = binding.kind;
      layer.sourceId = binding.sourceId;
      layer.participantId = binding.participantId;
      layer.order = videoLayerIndex;
      if (!route.mediaAssetId.empty() && !route.mediaAssetPath.empty()) {
        layer.mediaAssetId = route.mediaAssetId;
        layer.mediaAssetName = route.mediaAssetName;
        layer.mediaAssetKind = route.mediaAssetKind;
        layer.mediaAssetPath = route.mediaAssetPath;
        layer.mediaAssetLoop = route.mediaAssetLoop;
      }
      if (route.hasRect) {
        layer.rect = {route.rectX, route.rectY, route.rectWidth, route.rectHeight};
        layer.order = route.zIndex;
      } else {
        const auto layout = compositor::gridCell((std::max)(1, videoLayerCount), videoLayerIndex);
        layer.rect = {layout.x, layout.y, layout.width, layout.height};
        layer.order = videoLayerIndex;
      }
      layer.fitMode = route.fitMode;
      // Scene borders are an explicit operator choice and therefore belong in
      // Program, Preview, recordings, streams, and virtual-camera output.
      layer.borderStyle = route.borderStyle;
      layer.borderColor = route.borderColor;
      layer.borderThickness = route.borderThickness;
      // A running framing glide draws its eased value; otherwise (every route
      // that never glides) the route's own framing, bit for bit.
      const auto framing = route.framingGlide.current(route.framing());
      layer.sourceScale = framing.scale;
      layer.sourceOffsetX = framing.offsetX;
      layer.sourceOffsetY = framing.offsetY;
      layer.opacity = route.opacity;
      layer.hasColorGrade = route.hasColorGrade;
      layer.colorGrade = route.colorGrade;
      layer.hasChromaKey = route.hasChromaKey;
      layer.chromaKey = route.chromaKey;
      const bool audioOnly = !route.mediaAssetId.empty() && !route.mediaAssetPath.empty() &&
                             modules::isAudioOnlyMediaAsset(route.mediaAssetKind, route.mediaAssetPath);
      if (audioOnly) {
        // An AUDIO BED has no picture, so its layer must never draw anything on
        // Program, in ANY state: not the warming slate before its reader opens,
        // not the failed slate when its file is missing or unreadable (lane-beds
        // review). Decided HERE, once, so D3D11, Metal and the CPU preview all
        // agree: the layer stays in the plan (an empty plan is not "draw
        // nothing", CLAUDE.md) as a transparent sourceless fill, which every
        // compositor resolves through its hasFillColor branch. The asset id and
        // path are cleared on the LAYER only: those are what send a compositor
        // looking for a frame and a health slate. The bed's transport, its audio
        // and its warnings come from sceneRoutes_ (syncMediaTransportsDesired),
        // not from this plan, so it still plays and a failure still reaches
        // renderPlan.warnings. sourceId stays so the layer still names its source.
        layer.mediaAssetId.clear();
        layer.mediaAssetPath.clear();
        layer.participantId.clear();
        layer.hasFillColor = true;
        layer.fillColor = "#00000000";
        layer.opacity = 0.f;
        layer.sourceHealth.clear();
      } else if (binding.sourceId.empty() && binding.participantId.empty() &&
          (route.mediaAssetId.empty() || duplicatePerson)) {
        // #480: a route with no source renders BLANK — a fully transparent fill.
        // An unbound layer would paint the default grey, a bound-but-frameless
        // one a colour slab, and the old positional fallback a random source,
        // all on Program. Follow-speaker with nobody directed lands here too.
        layer.hasFillColor = true;
        layer.fillColor = "#00000000";
        layer.opacity = 0.f;
      } else {
        annotateLayerSource(layer, videoFrames, nowNs);
        // C03: the owner's rule — a HELD share keeps its last picture on Program
        // whatever per-source dropout policy is set; its health stays truthful
        // (stalled once its frames stopped, see annotateLayerSource).
        if (binding.kind == "screen-share" && screenShareHold_.holding() &&
            binding.participantId == screenShareHold_.heldKey()) {
          layer.dropoutPolicy = "hold";
        }
      }
      renderPlan.layers.push_back(std::move(layer));
      ++videoLayerIndex;
    }
  } else if (!videoFrames.empty() && !wallActive) {
    // Task 4 review fix (C2): this legacy "no routes -> show whatever frames
    // arrived" fallback pre-dates the tiles wall and used to fire regardless
    // of it. With `routes:[]` + `tiles` (the exact shape the wall's own
    // scene-sync helper sends, and what T5 is specced to produce), it emitted
    // one full-canvas layer per decoded frame at order 0..N-1, which
    // interleaves with the wall's own tiles-bg(order 0)/tile:*(1..N) layers
    // after sortCompositorRenderPlan — full-canvas cells compositing OVER
    // individual wall tiles. A configured wall (`wall.present`, regardless of
    // members or current admission — see wallActive above) now owns this
    // scene's video layers exclusively.
    renderPlan.layers.reserve(videoFrames.size());
    for (size_t index = 0; index < videoFrames.size(); ++index) {
      speakerFloor.observeSource("zoom:" + videoFrames[index].participantId);
      if (!speakerFloor.claimPersonSlot("zoom:" + videoFrames[index].participantId)) {
        renderPlan.warnings.push_back("Duplicate person slot refused: fallback video frame.");
        continue;
      }
      modules::CompositorRenderPlanLayer layer;
      layer.layerId = "zoom:" + videoFrames[index].participantId;
      layer.kind = "participant-video";
      layer.participantId = videoFrames[index].participantId;
      layer.sourceId = "zoom:" + layer.participantId;
      layer.order = static_cast<int>(index);
      const auto layout = compositor::gridCell(static_cast<int>(videoFrames.size()), static_cast<int>(index));
      layer.rect = {layout.x, layout.y, layout.width, layout.height};
      annotateLayerSource(layer, videoFrames, nowNs);
      renderPlan.layers.push_back(std::move(layer));
    }
  }

  // T1: expand the tiles wall into per-tile render-plan layers, once per
  // render tick (buildRenderPlanForScene runs every tick already; this adds
  // no new frequency). This is deliberate — it is what lets a later task
  // animate the wall: the rects simply differ each frame, with no new command
  // required. N layers inside ONE composited texture is the multiview
  // pattern already established in this codebase; it is NOT the retired
  // per-tile-XAML-swap-chain pattern (CoreMessagingXP 0xc000027b).
  //
  // wallActive is `wall.present` — the SAME gate that suppresses the legacy
  // fallback above, so the two can never disagree. A members-less wall falls
  // through to the background-only plan below (finding A); it must never fall
  // back to "render exactly like no wall", which is what put an improvised
  // grid on air.
  if (wallActive) {
    const int tilesBaseOrder = wall.order;
    // A SCENE MEDIA BACKGROUND WINS OVER THE WALL'S SOLID COLOUR (owner report,
    // live meeting 2026-08-16: "supersource background doesn't load on tiles
    // scene"). The scene background is emitted above at order -100; the wall's
    // background is an OPAQUE solid at order 0 across wall.rect, which defaults
    // to the whole canvas — so it sorted on top and painted the operator's
    // SuperSource backdrop out entirely. Before T1 a gallery scene emitted no
    // such layer, so this is a T1 regression, not a pre-existing gap.
    //
    // When the scene carries a background, IT is the wall's ground and the
    // configured colour is not painted. That matches the reference product,
    // where the background source draws over the background colour.
    //
    // The CRITICAL "a wallActive wall never emits an empty plan" rule still
    // holds either way: with a scene background the media-background layer is
    // in the plan, without one the tiles background below is.
    const bool wallPaintsItsOwnBackground = !sceneBackground.enabled;

    // Whole-branch review fix (CRITICAL, on-air): the background layer is
    // emitted for EVERY active wall — BEFORE the admitted-members gate below,
    // never inside it.
    //
    // This block used to sit inside `if (!admitted.empty())`, so a wall whose
    // members were ALL stale (or whose first frames had simply not landed yet
    // — true transiently on every single Tiles take) produced an EMPTY render
    // plan: the legacy full-canvas fallback above is deliberately suppressed
    // while a wall is active, and nothing else contributed a layer. An empty
    // `renderPlan.layers` is not "draw nothing" to any of the three
    // compositors — D3D11CompositorAdapter::resolveLayers,
    // ProgramFramePreview's buildProgramFramePreview, and
    // MetalCompositorAdapter::resolveLayers each carry their OWN
    // `layers.empty()` fallback that improvises one full-canvas grid cell per
    // DECODED FRAME. PROGRAM would then show a grid of whatever the core
    // happened to be decoding — sources that are not on the wall at all, or
    // exactly the frozen members the staleness veto had just rejected — and
    // PROGRAM is inherited by the virtual camera, every recording and every
    // stream. An active wall must therefore ALWAYS put at least its own
    // background on the plan, so the plan is never empty and those three
    // fallbacks can never fire under a wall.
    // Regression test: TilesRenderPlan.AnAllStaleWallStillEmitsItsBackground.
    if (wallPaintsItsOwnBackground) {
    modules::CompositorRenderPlanLayer background;
    background.layerId = "tiles-bg:" + wall.layerId;
    background.kind = "tiles-background";
    background.sourceId = background.layerId;
    background.order = tilesBaseOrder;
    background.rect = wall.rect;
    background.fitMode = "fill";
    // Task 4 review fix (I5): borderColor is NEVER read as a fill — with
    // borderStyle="none"/thickness 0 nothing draws it, and a layer with no
    // matching frame (this one has neither participantId nor mediaAssetId)
    // renders the compositor's default mid-grey ResolvedLayer::color
    // instead. hasFillColor/fillColor are the field both the D3D11 path and
    // the CPU preview path actually read for a sourceless solid layer.
    background.hasFillColor = true;
    background.fillColor = wall.transparentBackground ? "#00000000" : wall.style.backgroundColor;
    background.opacity = wall.opacity;
    background.borderColor = wall.style.backgroundColor;
    background.borderStyle = "none";
    background.borderThickness = 0.f;
    renderPlan.layers.push_back(std::move(background));
    }

    // A live background feed is drawn under tiles. An unavailable source leaves
    // the solid/scene background intact; it must never trigger fallback guests.
    //
    // THE BACKGROUND IS HELD ACROSS A STALE BEAT (owner report, live broadcast
    // 2026-09-09: "Tiles background still refreshing on cut to program, that
    // should be seamless"). This gate used to be admitTilesMembers — the SAME
    // kTilesStaleFrameMs admission the tiles go through — so one beat of the
    // background source's frameId not advancing dropped the layer entirely,
    // program fell through to the solid colour or the scene background, and the
    // picture popped back when frames resumed. tilesBackgroundSourceIsDrawable
    // asks the question that actually applies to a backdrop instead: is a real
    // frame for this source present in THIS tick's gather? A frozen backdrop is
    // indistinguishable from a live one; its disappearance is a full-frame
    // colour change on air. kTilesStaleFrameMs itself is untouched — it is
    // shared with tile admission and moving it would change wall membership for
    // every source. Full reasoning, and why a stale TILE is still refused, sits
    // on the predicate in compositor/TilesMembership.h.
    //
    // Nothing is fabricated: hasFrame is false for a source that never arrived
    // or has departed, so those keep today's behaviour exactly, and the layer
    // below always carries a non-empty participantId so a sourceless route
    // cannot be invented here (#480 made empty routes render BLANK).
    // Regression tests: TilesRenderPlan.AWallsLiveBackgroundSurvivesATakeAcrossAStaleBeat,
    // ABackgroundSourceThatNeverArrivedIsNeverFabricated,
    // ADepartedBackgroundSourceIsReleasedNotHeld.
    if (!wall.style.backgroundSourceId.empty() && wall.style.backgroundSourceId != wall.layerId &&
        compositor::tilesBackgroundSourceIsDrawable(wall.style.backgroundSourceId, tilesMemberFrameAges_)) {
      modules::CompositorRenderPlanLayer background;
      background.layerId = "tiles-source-bg:" + wall.layerId;
      background.kind = "participant-video";
      background.sourceId = wall.style.backgroundSourceId;
      background.participantId = background.sourceId.rfind("zoom:", 0) == 0 ? background.sourceId.substr(5) : background.sourceId;
      background.rect = wall.rect;
      background.opacity = wall.opacity;
      background.order = tilesBaseOrder;
      background.fitMode = "fill";
      annotateLayerSource(background, videoFrames, nowNs);
      renderPlan.layers.push_back(std::move(background));
    }
    // #1074: a member past kTilesStaleFrameMs is HELD (still admitted, its
    // last picture kept, labelled below) until kTilesHoldWindowMs; see
    // compositor/TilesMembership.h for the rule and why the window is bounded.
    const auto admission = compositor::admitTilesMembersWithHold(wall.members, tilesMemberFrameAges_);
    const auto& admitted = admission.admitted;
    const auto& slots = wall.style.manualFill ? wall.members : admitted;
    std::unordered_set<std::string> drawn;
    if (!admitted.empty()) {
      const double canvasAspect = outputHeight_ > 0
          ? static_cast<double>(outputWidth_) / static_cast<double>(outputHeight_)
          : 16.0 / 9.0;
      // Task 4 review fix (M9): the solver's canvasAspectRatio describes the
      // space the RESULT rects live in — the wall's own rect, not the full
      // canvas. Handing it the raw canvas aspect is only correct while the
      // wall rect happens to BE the full canvas (today's only configuration);
      // a partial wall rect (a future task) would otherwise solve tiles for
      // the wrong aspect and squash them once mapped into the narrower rect.
      const double wallAspect = wall.rect.height > 0.f
          ? canvasAspect * static_cast<double>(wall.rect.width) / static_cast<double>(wall.rect.height)
          : canvasAspect;
      std::vector<compositor::LayerRect> pinned;
      size_t gridCount = slots.size();
      for (const auto& id : slots) {
        if (const auto found = wall.overrides.find(id); found != wall.overrides.end() && found->second.hasRect) {
          const auto& r = found->second.rect;
          pinned.push_back({r.x, r.y, r.width, r.height});
          --gridCount;
        }
      }
      const auto freeRect = compositor::tilesLargestFreeRect(pinned);
      const double freeAspect = freeRect.height > 0.f ? wallAspect * freeRect.width / freeRect.height : wallAspect;
      const auto gridRects = compositor::solveTilesLayout(
          static_cast<int>(gridCount), freeAspect, wall.style.tileAspect,
          wall.style.customAspectRatio, wall.style.gutterPercent,
          wall.style.marginPercent);
      size_t gridIndex = 0;
      for (size_t index = 0; index < slots.size(); ++index) {
        const auto item = wall.overrides.find(slots[index]);
        const bool isPinned = item != wall.overrides.end() && item->second.hasRect;
        compositor::LayerRect tileRect;
        if (isPinned) {
          const auto& r = item->second.rect;
          tileRect = {r.x, r.y, r.width, r.height};
        } else {
          if (gridIndex >= gridRects.size()) continue;
          const auto& r = gridRects[gridIndex++];
          tileRect = {freeRect.x + r.x * freeRect.width, freeRect.y + r.y * freeRect.height,
                      r.width * freeRect.width, r.height * freeRect.height};
          if (tileRect.width <= 0.f || tileRect.height <= 0.f) continue;
        }
        if (slots[index].empty() || std::find(admitted.begin(), admitted.end(), slots[index]) == admitted.end() ||
            !drawn.insert(slots[index]).second) continue;
        speakerFloor.observeSource(slots[index]);
        if (!speakerFloor.claimPersonSlot(slots[index])) {
          renderPlan.warnings.push_back("Duplicate person slot refused: tile:" + slots[index]);
          continue;
        }
        modules::CompositorRenderPlanLayer layer;
        layer.layerId = "tile:" + slots[index];
        layer.kind = "participant-video";
        layer.sourceId = slots[index];
        // Tile rects are solved in the WALL's own normalized space; map them
        // into canvas space so a wall can occupy part of the canvas beside
        // other layers (wall.rect defaults to the full canvas).
        layer.rect = {wall.rect.x + tileRect.x * wall.rect.width,
                      wall.rect.y + tileRect.y * wall.rect.height,
                      tileRect.width * wall.rect.width,
                      tileRect.height * wall.rect.height};
        layer.order = tilesBaseOrder + 1 + static_cast<int>(index);
        // Fill, never letterbox — keeps a wall of mixed-aspect cameras even;
        // a tile narrower than its camera crops the sides instead of adding bars.
        layer.fitMode = "fill";
        // Generic scene-border strokes stay disabled: Tiles uses its dedicated
        // canvas-pixel decoration for inset border, rounded mask, and glow.
        layer.borderStyle = "none";
        layer.borderThickness = 0.f;
        int tileOrder = static_cast<int>(index);
        if (const auto found = wall.overrides.find(slots[index]); found != wall.overrides.end()) {
          const auto& item = found->second;
          if (item.hasRect) layer.rect = {wall.rect.x + item.rect.x * wall.rect.width,
              wall.rect.y + item.rect.y * wall.rect.height, item.rect.width * wall.rect.width, item.rect.height * wall.rect.height};
          layer.sourceCropLeftPercent = item.cropLeftPercent;
          layer.sourceCropRightPercent = item.cropRightPercent;
          if (item.hasZ) tileOrder = item.z;
        }
        layer.order = tilesBaseOrder + 1 + tileOrder;
        layer.opacity = wall.opacity;
        layer.tilesDecoration = wall.style.decoration;
        if (layer.tilesDecoration.glowSize > 0.f && layer.tilesDecoration.glowIntensity > 0.f) {
          auto glow = layer;
          glow.layerId = "tiles-glow:" + slots[index];
          glow.kind = "tiles-glow";
          glow.sourceId.clear();
          glow.tilesDecoration.glowPass = true;
          glow.order = tilesBaseOrder + 1 + tileOrder;
          layer.order = tilesBaseOrder + 65 + tileOrder;
          renderPlan.layers.push_back(std::move(glow));
        }
        // Task 4 review fix (C1): strip ONLY a leading "zoom:" — capture:/
        // browser: members keep their FULL scheme-qualified id as
        // participantId, matching how the route path builds it
        // (`layer.participantId = "capture:" + route.captureDeviceId;`
        // above) and how capture/browser producers stamp VideoFrame::
        // participantId (WinUiCaptureDeviceAdapter.cpp / BrowserSourceHost
        // Adapter.cpp both set it to the full "capture:<id>"). The compositor
        // matches layers to frames by EXACT participantId
        // (frameForParticipant); stripping everything before the first colon
        // turned "capture:dev-1" into "dev-1", which matches nothing —
        // drawing a permanent solid placeholder — and silently, because
        // warnUnmatchedCaptureLayer only fires for keys starting "capture:"/
        // "media:", and "dev-1" starts with neither.
        if (slots[index].rfind("zoom:", 0) == 0) {
          layer.participantId = slots[index].substr(5);
        } else {
          layer.participantId = slots[index];
        }
        annotateLayerSource(layer, videoFrames, nowNs);
        const compositor::LayerRect canvasTileRect{layer.rect.x, layer.rect.y, layer.rect.width, layer.rect.height};
        // #1074: label a held slot. The compositor already renders the last
        // picture (or black, per the source's dropout policy) for a layer
        // whose frame is present but stale; this flag only makes the hold
        // visible in the snapshot. A linear find: `held` is a short subset
        // of a wall that is at most a few dozen members.
        layer.tilesHeld = std::find(admission.held.begin(), admission.held.end(), slots[index]) !=
                          admission.held.end();
        renderPlan.layers.push_back(std::move(layer));

        // #1073: the tile's name line. ONE ordinary overlay layer per named
        // member, drawn by the same lower-third raster as the scene key
        // (CompositorOverlayRaster via hasOverlayContent + appearance), placed
        // inside this tile by compositor/TilesNameLine.h. Suppressed when the
        // tile is too small for a readable line, and when no name is known
        // (tilesMemberDisplayName returns empty: nothing is invented). The
        // layer id shares the member id so TilesPlanAnimation::applyLatest
        // can move and fade it with its tile. Bounded by the members list
        // (<= 64, parseTilesLayer) like the tiles themselves.
        if (wall.style.nameEachTile) {
          const std::string name = tilesMemberDisplayName(slots[index]);
          if (!name.empty()) {
            // Inset from the tile edge: the grid gutter, or the decoration's
            // border stroke plus the bite of a rounded corner, whichever is
            // larger (tilesNameInsetPx; both decoration values are canvas px).
            // Pinned tiles use their own rect (canvasTileRect already is it).
            const double gutterWall = wall.style.gutterPercent <= 0.0
                ? 0.0 : std::clamp(1.0 / (100.0 / wall.style.gutterPercent), 0.0, 0.1);
            const double canvasH = std::max(1, outputHeight_), canvasW = std::max(1, outputWidth_);
            const double insetYPx = compositor::tilesNameInsetPx(gutterWall * wall.rect.height * canvasH,
                wall.style.decoration.borderWidth, wall.style.decoration.radius);
            const double insetXPx = compositor::tilesNameInsetPx(gutterWall / wallAspect * wall.rect.width * canvasW,
                wall.style.decoration.borderWidth, wall.style.decoration.radius);
            const float insetY = static_cast<float>(insetYPx / canvasH);
            const float insetX = static_cast<float>(insetXPx / canvasW);
            // Memo: a steady wall re-emits the same band every tick on every
            // bus; only recompute when something that feeds the geometry moved.
            auto& memo = tilesNameLineMemo_[slots[index]];
            const bool memoHit = memo.name == name && memo.insetX == insetX && memo.insetY == insetY &&
                memo.tileRect.x == canvasTileRect.x && memo.tileRect.y == canvasTileRect.y &&
                memo.tileRect.width == canvasTileRect.width && memo.tileRect.height == canvasTileRect.height &&
                memo.style == lowerThirdAppearance_;
            if (!memoHit) {
              memo.name = name; memo.insetX = insetX; memo.insetY = insetY;
              memo.tileRect = {canvasTileRect.x, canvasTileRect.y, canvasTileRect.width, canvasTileRect.height};
              memo.style = lowerThirdAppearance_;
              memo.placed = compositor::placeTilesNameLine(canvasTileRect, insetX, insetY, lowerThirdAppearance_, canvasAspect);
            }
            const auto& placed = memo.placed;
            if (placed.shown) {
              modules::CompositorRenderPlanLayer nameLayer;
              nameLayer.layerId = "tile-name:" + slots[index];
              nameLayer.kind = "overlay";
              nameLayer.sourceId = slots[index];
              // Above every tile and glow of this wall (tiles sit at +1/+65).
              nameLayer.order = tilesBaseOrder + 129 + tileOrder;
              nameLayer.rect = {placed.rect.x, placed.rect.y, placed.rect.width, placed.rect.height};
              nameLayer.opacity = wall.opacity;
              nameLayer.fitMode = "fill";
              nameLayer.borderStyle = "none";
              nameLayer.borderThickness = 0.f;
              nameLayer.hasOverlayContent = true;
              nameLayer.overlay.appearance = placed.appearance;
              nameLayer.overlay.title = name;          // top line only
              nameLayer.overlay.keyPosition = placed.appearance.anchor;
              nameLayer.overlay.keyPhase = "on-air";   // the TILE's entrance animates it
              nameLayer.overlay.keyProgress = 1.f;
              nameLayer.overlay.keyer = "downstream";
              nameLayer.overlay.holdLastRaster = true;  // previous raster, never a bare bar, while preparing
              nameLayer.overlay.brandColor = brandColor_;
              nameLayer.overlay.brandAccentColor = brandAccentColor_;
              nameLayer.overlay.brandBackgroundColor = brandBackgroundColor_;
              nameLayer.overlay.fontFamily = placed.appearance.fontFamily;
              renderPlan.layers.push_back(std::move(nameLayer));
            }
          }
        }
      }
      // Bounded memo: both buses' walls share it (<= 64 members each), so it
      // is only swept when it outgrows that, dropping members this wall did
      // not draw. The other bus simply re-derives its lines next tick.
      if (tilesNameLineMemo_.size() > 128) {
        for (auto it = tilesNameLineMemo_.begin(); it != tilesNameLineMemo_.end();) {
          it = drawn.contains(it->first) ? std::next(it) : tilesNameLineMemo_.erase(it);
        }
      }
    }
  }

  // Emit overlay layers from the captured overlay assets in stable insertion
  // order, carrying their real text/image/keyer payload + animated key phase so
  // the compositor can raster them. Overlays with no captured asset (legacy
  // count-only state) fall back to a placeholder lower-third / brand bug.
  std::vector<const OverlayAssetState*> orderedOverlays;
  orderedOverlays.reserve(overlayAssets.size());
  for (const auto& [overlayId, asset] : overlayAssets) {
    orderedOverlays.push_back(&asset);
  }
  std::stable_sort(
      orderedOverlays.begin(),
      orderedOverlays.end(),
      [](const OverlayAssetState* left, const OverlayAssetState* right) {
        return left->insertionOrder < right->insertionOrder;
      });

  auto resolveOverlayLayout = [](const std::string& position) -> compositor::LayerRect {
    if (position == "top-right" || position == "upper-left") {
      return compositor::topRightOverlay();
    }
    return compositor::lowerThirdOverlay();
  };

  int overlayLayerIndex = 0;
  for (const auto* asset : orderedOverlays) {
    modules::CompositorRenderPlanLayer layer;
    const bool isLowerThird = asset->position == "lower-third" || asset->position == "bottom-right";
    if (isLowerThird && !asset->sourceId.empty() &&
        std::none_of(renderPlan.layers.begin(), renderPlan.layers.end(), [&](const auto& video) {
          return !video.hasOverlayContent && video.opacity > 0.f &&
              (video.kind == "participant-video" || video.kind == "screen-share" || video.kind == "media-video") &&
              (video.sourceId == asset->sourceId || video.participantId == asset->sourceId);
        })) {
      // A Take must not show the previous guest's name while the shell waits
      // for rendered-source telemetry. Count this asset so the legacy fallback
      // below cannot replace a deliberately suppressed key with a placeholder.
      ++overlayLayerIndex;
      continue;
    }
    layer.layerId = "overlay:" + asset->overlayId + (isLowerThird ? ":lower-third" : ":bug");
    layer.sourceId = asset->sourceId;
    layer.kind = "overlay";
    layer.order = static_cast<int>(renderPlan.layers.size());
    const auto layout = resolveOverlayLayout(asset->position);
    layer.rect = {layout.x, layout.y, layout.width, layout.height};
    if (isLowerThird && lowerThirdAppearance_.enabled) {
      const auto& a=lowerThirdAppearance_;
      const float height=std::min(.4f,float((a.nameSize+a.titleSize+a.padding*3)/1080.));
      const float w=float(std::min(a.width,1.-a.safeOffsetX));
      const bool right=a.anchor.find("right")!=std::string::npos;
      const bool top=a.anchor.find("upper")!=std::string::npos;
      layer.rect={right?1.f-float(a.safeOffsetX)-w:float(a.safeOffsetX),top?float(a.safeOffsetY):1.f-float(a.safeOffsetY)-height,w,height};
      layer.overlay.appearance=a;
    }
    layer.opacity = 0.92f;
    layer.hasOverlayContent = true;
    if (isLowerThird && lowerThirdAppearance_.enabled) layer.opacity=1.f;
    layer.overlay.title = asset->title;
    layer.overlay.org = asset->org;
    layer.overlay.text = asset->text;
    layer.overlay.imageUri = asset->imageUri;
    layer.overlay.keyPosition = asset->keyPosition;
    if (isLowerThird && lowerThirdAppearance_.enabled) layer.overlay.keyPosition=lowerThirdAppearance_.anchor;
    layer.overlay.keyPhase = asset->keyPhase;
    layer.overlay.keyer = asset->keyer;
    layer.overlay.keyProgress = asset->keyProgress;
    layer.overlay.brandColor = brandColor_;
    layer.overlay.brandAccentColor = brandAccentColor_;
    layer.overlay.brandBackgroundColor = brandBackgroundColor_;
    layer.overlay.fontFamily = brandFontFamily_;
    renderPlan.layers.push_back(std::move(layer));
    ++overlayLayerIndex;
  }

  // Legacy fallback: if overlays were tracked as a bare count without captured
  // asset payloads, keep the prior placeholder placement so existing callers
  // and tests still see overlay layers.
  for (int legacyIndex = overlayLayerIndex; legacyIndex < overlayCount; ++legacyIndex) {
    modules::CompositorRenderPlanLayer layer;
    layer.layerId = legacyIndex == 0 ? "overlay:lower-third" : "overlay:brand-bug";
    layer.kind = "overlay";
    layer.order = static_cast<int>(renderPlan.layers.size());
    const auto layout = legacyIndex == 0 ? compositor::lowerThirdOverlay() : compositor::topRightOverlay();
    layer.rect = {layout.x, layout.y, layout.width, layout.height};
    layer.opacity = 0.92f;
    renderPlan.layers.push_back(std::move(layer));
  }

  // Caption band: a styled lower band carrying the active caption text + speaker
  // attribution when captions are enabled and a cue is present.
  if (captionEnabled && !captionText.empty()) {
    modules::CompositorRenderPlanLayer layer;
    layer.layerId = "overlay:caption";
    layer.kind = "overlay";
    layer.order = static_cast<int>(renderPlan.layers.size());
    layer.rect = {0.08f, 0.86f, 0.84f, 0.10f};
    layer.opacity = 0.95f;
    layer.hasOverlayContent = true;
    layer.overlay.isCaption = true;
    layer.overlay.text = captionText;
    layer.overlay.speaker = captionSpeaker;
    layer.overlay.keyPosition = "lower-left";
    layer.overlay.keyPhase = "on-air";
    layer.overlay.keyProgress = 1.f;
    layer.overlay.keyer = "downstream";
    layer.overlay.brandColor = brandColor_;
    layer.overlay.brandAccentColor = brandAccentColor_;
    layer.overlay.brandBackgroundColor = brandBackgroundColor_;
    layer.overlay.fontFamily = brandFontFamily_;
    renderPlan.layers.push_back(std::move(layer));
  }

  sourceGrades_.applyTo(renderPlan,videoFrames);
  return renderPlan;
}

void MediaCore::observeZoomFrameAgeAtConsume(const std::vector<modules::VideoFrame>& frames) {
  // #1049: the age of each NEW Zoom frame when the tick consumes it under
  // coreMutex. This point is the same in both fetch orders, so the A/B
  // compares like with like (the engine's own [zoom-latency] line samples at
  // selection, which in the before-lock order precedes the coreMutex wait).
  // Default path: off. No clock read, no allocation, no map lookup.
  const bool forTest = zoomFrameAgeSampling_.load(std::memory_order_relaxed);
  if (!forTest && !::corevideo::core::nativeVerboseLoggingEnabled()) return;
  // The last-id map belongs to one engine session; a new session (or an
  // unexpectedly large roster) starts it over, so it can never grow forever.
  constexpr std::size_t kMaxTrackedParticipants = 256;
  if (renderEngineInputs_.speakerEpoch != zoomFrameAgeEpoch_ ||
      zoomFrameAgeLastFrameId_.size() > kMaxTrackedParticipants) {
    zoomFrameAgeLastFrameId_.clear();
    zoomFrameAgeEpoch_ = renderEngineInputs_.speakerEpoch;
  }
  const auto now = std::chrono::steady_clock::now();
  const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
  constexpr std::size_t kMaxSamples = 20000;
  for (const auto& frame : frames) {
    if (frame.captureTimestamp100ns <= 0 || frame.participantId.empty()) continue;
    auto& last = zoomFrameAgeLastFrameId_[frame.participantId];
    if (last == frame.frameId) continue;
    last = frame.frameId;
    if (zoomFrameAgeSamplesNs_.size() < kMaxSamples)
      zoomFrameAgeSamplesNs_.push_back(nowNs - frame.captureTimestamp100ns * 100);
  }
  if (zoomFrameAgeWindowStart_ == std::chrono::steady_clock::time_point{}) zoomFrameAgeWindowStart_ = now;
  if (now - zoomFrameAgeWindowStart_ < std::chrono::seconds(2)) return;
  // A QA/test reader drains the samples itself; only the verbose-only
  // production path logs and clears them per window.
  if (!forTest && !zoomFrameAgeSamplesNs_.empty()) {
    auto sorted = zoomFrameAgeSamplesNs_;
    std::sort(sorted.begin(), sorted.end());
    ::corevideo::core::nativeVerboseLogf(
        "[zoom-frame-age] at-consume p50=%.1fms p99=%.1fms max=%.1fms n=%zu order=%s\n",
        sorted[sorted.size() / 2] / 1e6, sorted[sorted.size() * 99 / 100] / 1e6, sorted.back() / 1e6,
        sorted.size(), renderFrameFetchBeforeLock() ? "before-lock" : "under-lock");
    zoomFrameAgeSamplesNs_.clear();
  } else if (zoomFrameAgeSamplesNs_.size() >= kMaxSamples) {
    zoomFrameAgeSamplesNs_.clear();
  }
  zoomFrameAgeWindowStart_ = now;
}

MediaCore::RenderEngineInputs MediaCore::prepareRenderEngineInputsUnlocked() {
  // #1037: the render tick's only roster/speaker read, made with coreMutex
  // FREE. zoomEngineRuntime_ is created once in the constructor and never
  // reset, so calling it unlocked is safe (the pollZoomAudioUnlocked
  // argument). Touch NO coreMutex-domain state here.
  RenderEngineInputs inputs;
  inputs.valid = true;
  if (!zoomEngineRuntime_ || !zoomEngineRuntime_->configured()) return inputs;
  inputs.engineConfigured = true;
  // R3: the demand the previous tick published (see renderSyntheticTick).
  if (const auto demand = std::atomic_load_explicit(&engineVideoDemand_, std::memory_order_acquire))
    zoomEngineRuntime_->setVideoConsumerDemand(*demand);
  // L3: the EPOCH first, then the view, then the epoch again. The graphics
  // binding only trusts a roster read entirely inside one speaker epoch.
  const auto before = zoomEngineRuntime_->speakerEpoch();
  inputs.rosterReadStartedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  auto view = zoomEngineRuntime_->renderViewIfConfigured();
  const auto after = zoomEngineRuntime_->speakerEpoch();
  inputs.speakerEpoch = before;
  inputs.rosterSpeakerEpoch = before == after ? before : 0;
  if (view) {
    inputs.floorRoster = std::move(view->floorParticipants);
    inputs.directedSpeakerId = std::move(view->directedSpeakerId);
  }
  // C03: the roster above and the frame group below are two separate engine-
  // mutex holds. ROSTER FIRST, FRAMES LAST is load-bearing for the screen
  // share: the engine keeps "the reported sharer's slot holds no frame of an
  // earlier share" at every instant (ZoomEngineRuntime::applyEvent), and a
  // slot only ever moves to a newer share, so frames read AFTER a roster are
  // never older than it. Frames read before the roster could pair a restarted
  // sharer with their previous share's picture for a tick.
  if (renderFrameFetchBeforeLock()) {
    // #1049: the frame group, LAST, so the frames are as young as a pre-read
    // allows. Timestamps are restamped inside the tick (frameTimestampMs is
    // coreMutex state). The epoch is read before the fetch: a session change
    // after it invalidates these frames (renderSyntheticTick drops them).
    inputs.framesSpeakerEpoch = zoomEngineRuntime_->speakerEpoch();
    inputs.compositorFrames = zoomEngineRuntime_->pollCompositorVideoFrames(0);
    inputs.decodedFrames = zoomEngineRuntime_->latestDecodedVideoFrames(0);
    zoomEngineRuntime_->appendCpuVideoFrames(inputs.cpuArrivalFrames);
    inputs.framesPrefetched = true;
  }
  return inputs;
}

std::vector<std::int64_t> MediaCore::takeZoomFrameAgeSamplesNsForTest() {
  auto samples = std::move(zoomFrameAgeSamplesNs_);
  zoomFrameAgeSamplesNs_.clear();
  return samples;
}

void MediaCore::renderDisplayTick(int64_t productionSlot, int64_t productionAnchorNs) {
  // Tests and direct callers only (see MediaCore.h): the production render
  // loop prepares the inputs before it takes coreMutex.
  renderDisplayTick(productionSlot, productionAnchorNs, prepareRenderEngineInputsUnlocked());
}

void MediaCore::renderDisplayTick(int64_t productionSlot, int64_t productionAnchorNs,
                                  RenderEngineInputs inputs) {
  tickStartMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
  modules_.compositor->setProgramProductionTiming(productionSlot, productionAnchorNs);
  modules_.compositor->beginMonitorTick(!multiviewSources_.empty() || multiviewLayoutMode_ != "grid");
  // Sample file media on the scheduled content slot, before Program buffering.
  // Work earlier in the render tick must not move source-frame selection.
  const auto mediaPresentationTime100ns = productionSlot >= 0 && productionAnchorNs > 0
      ? (productionAnchorNs + (productionSlot / 60) * 1'000'000'000 +
         ((productionSlot % 60) * 1'000'000'000 + 59) / 60) / 100
      : -1;
  {
    // #1037 guardrail: this is the whole production render tick, under
    // coreMutex. Any Zoom engine mutex acquisition in here outside a named
    // AllowEngineMutexScope is counted and fails MediaCoreRenderGather.
    modules::ForbidEngineMutexScope noEngineMutex("render.display-tick");
    renderSyntheticTick(/*videoOnly=*/true, mediaPresentationTime100ns, std::move(inputs), productionSlot);
  }
  static int64_t s_displayTickCount = 0;
  static auto s_displayTickStamp = std::chrono::steady_clock::now();
  if (::corevideo::core::nativeVerboseLoggingEnabled() && ++s_displayTickCount % 120 == 0) {
    const auto now = std::chrono::steady_clock::now();
    const double sec = std::chrono::duration<double>(now - s_displayTickStamp).count();
    ::corevideo::core::nativeVerboseLogf("[render] displayTick #%lld %.1f fps (content render rate)\n",
                 static_cast<long long>(s_displayTickCount), sec > 0.0 ? 120.0 / sec : 0.0);
    s_displayTickStamp = now;
  }
}

void MediaCore::renderSyntheticTick(bool videoOnly, int64_t mediaPresentationTime100ns,
                                    std::optional<RenderEngineInputs> inputs, int64_t programSlot) {
  // #1037: one home for this tick's engine inputs. The command-lane/test
  // callers (no pre-read) prepare inline, outside any guardrail scope.
  renderEngineInputs_ = inputs ? std::move(*inputs) : prepareRenderEngineInputsUnlocked();
  markTickPhase(TickPhase::Setup);
  // T1.4: the monitor load-shedding policy needs this tick's total render cost
  // on EVERY tick, not just when verbose stage diagnostics are on. One clock
  // read here and a few around the monitor passes below; nothing else.
  const auto tickStartTp = std::chrono::steady_clock::now();
  if (mediaPresentationTime100ns < 0) {
    mediaPresentationTime100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  }
  const auto frameIntervalMs = static_cast<int64_t>(std::max(1.0, std::round(1000.0 / std::max(1, outputFps_))));
  const auto frameTimestampMs = (lastProducedFrameNumber_ + 1) * frameIntervalMs;
  // Stage timing for the ~60fps display tick (videoOnly only): attributes the
  // render-thread coreMutex hold to ingest / plan / program / multiview /
  // preview so a long tick in the rig log says WHERE the time went. Averaged
  // over 120 ticks (~2s) and logged alongside the compositor's source-texture
  // upload counters (which prove the per-source cache is deduping uploads).
  static int64_t s_stageIngestUs = 0;
  static int64_t s_stagePlanUs = 0;
  static int64_t s_stageProgramUs = 0;
  static int64_t s_stageMultiviewUs = 0;
  static int64_t s_stagePreviewUs = 0;
  static int64_t s_stageEmitUs = 0;
  // Ingest sub-attribution: at 10x1080p the ingest stage dominates the tick, and
  // "ingest" alone doesn't say whether the cost is the engine tap, the per-source
  // polls, or the roster merge. Each is a different fix.
  static int64_t s_subFetchUs = 0;
  static int64_t s_subStoreUs = 0;
  static int64_t s_subTapUs = 0;
  static int64_t s_subPollUs = 0;
  static int64_t s_subMergeUs = 0;
  static int s_stageTicks = 0;
  // Preserve the stage breakdown of the slowest individual tick, not just
  // averages that hide a texture-allocation/readback spike among cheap frames.
  const bool collectStageDiagnostics = videoOnly && ::corevideo::core::nativeVerboseLoggingEnabled();
  std::array<int64_t, 6> tickStages{}; // ingest, plan, program, multiview, preview, emit
  auto stageMark = collectStageDiagnostics ? std::chrono::steady_clock::now()
                                           : std::chrono::steady_clock::time_point{};
  const auto markStage = [&stageMark, &tickStages, collectStageDiagnostics](int64_t& acc, size_t stage) {
    if (!collectStageDiagnostics) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - stageMark).count();
    acc += elapsed;
    tickStages[stage] += elapsed;
    stageMark = now;
  };
  // Tap the latest decoded Zoom frames (raw I420 planes) and feed them into
  // the per-participant source bus (#535 slice 1) instead of the
  // RealZoomCaptureSource — syncZoomParticipantSources adds/updates/removes
  // one ZoomParticipantSource per participant, keyed by the SAME
  // participantId this loop always used. Reading them here does NOT drain
  // the stdout/event queue that feeds the multiview tiles.
  // The engine's subscription roster, polled ONCE per tick: it gates the bus
  // removals in the tap (a participant the engine still lists keeps their last
  // frame across a subscription gap, see ZoomBusRoster.h) and is the same
  // roster the merge below starts from.
  std::vector<modules::VideoFrame> engineFrames;
  // #1387: the guests a follow-speaker spot may still hold (this meeting only; at
  // most FollowSpeakerHold::kMaxRemembered). The bus keeps their last picture and
  // the gather keeps it past the engine roster, so the spot holds them through
  // their dropout policy instead of going empty. Pure state, no engine call.
  std::unordered_set<std::string> followSpeakerKeep;
  {
    const auto keepEpoch = zoomEngineRuntime_ && zoomEngineRuntime_->configured()
        ? renderEngineInputs_.speakerEpoch : zoomStubEpoch_;
    for (auto& id : followSpeakerHold_.keepAlive(keepEpoch)) followSpeakerKeep.insert(std::move(id));
  }
  // #1049: frames fetched by the pre-read (before coreMutex) are used only
  // while the engine session they came from is still current.
  const bool framesPrefetched = renderEngineInputs_.framesPrefetched && zoomEngineRuntime_ &&
      zoomEngineRuntime_->speakerEpoch() == renderEngineInputs_.framesSpeakerEpoch;
  const auto restamp = [frameTimestampMs](std::vector<modules::VideoFrame>& frames) {
    for (auto& frame : frames) frame.timestampMs = frameTimestampMs;
    return std::move(frames);
  };
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    if (framesPrefetched) {
      engineFrames = restamp(renderEngineInputs_.compositorFrames);
    } else if (!renderEngineInputs_.framesPrefetched) {
      // #1037 R1, under-lock order (COREVIDEO_RENDER_FRAME_FETCH=under-lock).
      modules::AllowEngineMutexScope frameGroup("render.frame-group under-lock order #1049");
      FrameGroupCallTiming timing(TickPhase::R1Poll);
      engineFrames = zoomEngineRuntime_->pollCompositorVideoFrames(frameTimestampMs);
    }
  }
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    auto decoded = [&]() -> std::vector<modules::VideoFrame> {
      if (framesPrefetched) return restamp(renderEngineInputs_.decodedFrames);
      // A prefetch from a session that has since ended carries no frames.
      if (renderEngineInputs_.framesPrefetched) return {};
      // #1037 R2, under-lock order (frame sync runs against now()).
      modules::AllowEngineMutexScope frameGroup("render.frame-group under-lock order #1049");
      FrameGroupCallTiming timing(TickPhase::R2Decoded);
      return zoomEngineRuntime_->latestDecodedVideoFrames(frameTimestampMs);
    }();
    observeZoomFrameAgeAtConsume(decoded);
    markStage(s_subFetchUs, 0);
    std::vector<modules::VideoFrame> zoomFrames;
    std::vector<modules::VideoFrame> shareFrames;
    zoomFrames.reserve(decoded.size());
    for (const auto& frame : decoded) {
      // C03: a share frame ("share:<pid>") is its own bus kind (zoom-share),
      // never a Zoom camera source.
      if (modules::isZoomShareFrameKey(frame.participantId)) {
        if (frame.hasI420() || frame.hasPixels()) shareFrames.push_back(frame);
        continue;
      }
      // Only frames carrying real content are fed to the bus — a metadata-only
      // entry (neither representation set) is never produced by
      // latestDecodedVideoFrames today, but the check mirrors the exact
      // hasI420()/hasPixels() gate the old ingestI420Frame/ingestFrame calls
      // used. A plain struct copy carries every field (participantId, the
      // zero-copy I420 shared_ptr or BGRA payload, dims, frameId,
      // timestampMs) exactly as RealZoomCaptureSource used to store it.
      if (frame.hasI420() || frame.hasPixels()) {
        if (avSyncTraceEnabled() && isWhiteClapFrame(frame, "101")) {
          const int64_t now100ns = avSyncQpc100ns();
          if (now100ns - avSyncLastSourceVideoClap100ns_ > 10'000'000) {
            avSyncLastSourceVideoClap100ns_ = now100ns;
            ::corevideo::core::nativeLogf(
                "[av-sync] source-video qpc100ns=%lld frame=%lld\n",
                static_cast<long long>(now100ns), static_cast<long long>(frame.frameId));
          }
        }
        zoomFrames.push_back(frame);
      }
    }
    // Split the per-frame collection from the destruction of `decoded` (which
    // releases each shared I420 buffer) so a long tap says which one it is.
    markStage(s_subStoreUs, 0);
    if (sourceBus_) {
      std::unordered_set<std::string> engineRoster;
      engineRoster.reserve(engineFrames.size());
      for (const auto& f : engineFrames) engineRoster.insert(f.participantId);
      core::syncZoomParticipantSources(*sourceBus_, zoomFrames, engineRoster, followSpeakerKeep);
    }
    // C03: the live share is the ENGINE-REPORTED sharer's share (roster
    // is_sharing_screen, from the tick's pre-read) when its frame is retained in
    // THIS tick's decoded group, however old: a static slide sends no new
    // frames and is still an active share. See liveShareKeyFor. No
    // ZoomEngineRuntime::mutex_ under coreMutex: the roster and the group were
    // pre-read and joinEpoch() is an atomic. The hold decides what screen-share
    // routes bind and which share the bus must keep.
    std::string reportedSharer;
    for (const auto& participant : renderEngineInputs_.floorRoster) {
      if (participant.isSharingScreen) {
        reportedSharer = std::to_string(participant.id);
        break;
      }
    }
    const auto liveShareKey = liveShareKeyFor(reportedSharer, [&shareFrames](const std::string& key) {
      return std::any_of(shareFrames.begin(), shareFrames.end(),
                         [&key](const modules::VideoFrame& frame) { return frame.participantId == key; });
    });
    screenShareHold_.observe(sceneId_, programHasShareRoute(), liveShareKey,
                             transitionOutgoingSceneId(), zoomEngineRuntime_->joinEpoch());
    if (sourceBus_) {
      core::syncZoomShareSources(*sourceBus_, shareFrames, screenShareHold_.heldKey());
      screenShareHold_.setHeldFrameAvailable(!screenShareHold_.heldKey().empty() &&
                                             sourceBus_->contains(screenShareHold_.heldKey()));
    }
  }
  markTickPhase(TickPhase::BusTap);

  // With a REAL Zoom engine configured, suppress only the SYNTHETIC FALLBACK
  // tiles (RealZoomCaptureSource falls back to the wrapped synthetic source
  // when it holds no real frames): the animated placeholders upload
  // ~16MB/frame under coreMutex (measured 26ms/tick on the Metal path). The
  // earlier all-or-nothing gate here also discarded the REAL decoded engine
  // frames ingested just above — live meetings rendered blank on macOS.
  // Real Zoom frames now arrive via the source-bus ingest below (fed by the
  // tap above); a bus with nothing fed for this tick yields no Zoom frames,
  // so an empty videoFrames here is unchanged on-air (#535 slice 1).
  markStage(s_subTapUs, 0);
  const bool engineLive = zoomEngineRuntime_ && zoomEngineRuntime_->configured();
  if (engineLive) {
    if (sourceBus_->contains("zoom-slate")) sourceBus_->remove("zoom-slate");
  } else if (defaultZoomSlate_ && sourceBus_ && !sourceBus_->contains("zoom-slate")) {
    sourceBus_->add(std::make_shared<core::SyntheticZoomSlateSource>());
  }
  // Capture devices deliver their held picture onto the bus. The render tick
  // no longer pulls pollVideoFrames. Browser sources are still polled; they
  // are not capture devices.
  core::CaptureVideoToSourceBus captureVideo(*sourceBus_);
  std::vector<modules::SourceVideoDemand> captureDemands;
  if (recordingStatus_ == "recording" || recordingStatus_ == "warning") {
    for (const auto& id : recordingIsoParticipantIds_)
      captureDemands.push_back({normalizeIsoSourceId(id), modules::SourceVideoConsumer::Iso,
          "recording", modules::SourceVideoRepresentation::Cpu});
  }
  modules_.captureDevice->setVideoConsumerDemand(captureDemands);
  // #1600: an ISO of a browser source needs CPU pixels; the ring frame has none.
  // #1609: the browser adapter also learns which sources Program shows, so a
  // repeat that reaches Program before its host is steady is counted
  // (BrowserSourceHostAdapter). Only the scene really on air counts (a cold
  // Take's held outgoing scene, never the incoming one before it airs): a frame
  // that never aired must never be counted.
  std::vector<modules::SourceVideoDemand> browserDemands = captureDemands;
  for (auto& demand : browserProgramDemands(onAirRoutes())) browserDemands.push_back(std::move(demand));
  browserSources_->setVideoConsumerDemand(browserDemands);
  // #1037 R3: the engine half is applied by the NEXT tick's pre-read, with
  // coreMutex free. One tick (16.7 ms) late; re-armed every tick (no dedupe:
  // leave() clears the engine's arrival queues).
  if (engineLive) {
    std::atomic_store_explicit(&engineVideoDemand_,
        std::make_shared<const std::vector<modules::SourceVideoDemand>>(captureDemands),
        std::memory_order_release);
  }
  modules_.captureDevice->deliverVideo(captureVideo, frameTimestampMs);
  std::vector<modules::VideoFrame> browserFrames;
  if (!browserSources_->empty()) {
    // OGraf lane 1 Task 5: SAMPLE the outcome for the previous slot, THEN ring
    // this slot's doorbell. The control block holds only the newest outcome, so
    // ringing first would let a fast host overwrite slot N-1 with N and the tick
    // would read Late. Neither call waits on a host.
    const uint64_t browserSlot = nextBrowserProgramSlot(programSlot);
    browserFrames = browserSources_->pollVideoFrames(frameTimestampMs, browserSlot);
    browserSources_->beginFrame(browserSlot, mediaPresentationTime100ns);
  }
  markStage(s_subPollUs, 0);
  markTickPhase(TickPhase::CapturePoll);
  // Adapter polling stays here; the source-bus roster, ingest, partition and
  // draw-order merge are owned by the focused ingress unit.
  const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  auto videoFrames = core::gatherSourceVideo(*sourceBus_, mediaTransports_.get(),
      engineFrames, browserFrames, engineLive, mediaPresentationTime100ns, nowNs, followSpeakerKeep);
  if (!engineLive) {
    // C03, no engine: the shell's set-screen-share-source names the sharer; a
    // content frame under "share:<pid>" in this gather makes that share live.
    // The shell's sharer is the state signal here (it mirrors the roster's
    // sharingScreen); the share's last frame counts however old (static slide).
    const auto liveShareKey = liveShareKeyFor(shellScreenShareParticipantId_, [&videoFrames](const std::string& key) {
      return std::any_of(videoFrames.begin(), videoFrames.end(), [&key](const modules::VideoFrame& frame) {
        return frame.participantId == key && frame.hasContent();
      });
    });
    screenShareHold_.observe(sceneId_, programHasShareRoute(), liveShareKey,
                             transitionOutgoingSceneId(), zoomStubJoinEpoch_);
    // Nothing keeps a no-engine share on the bus: a hold whose picture left the
    // gather binds nothing, so its layer renders blank, never a slate.
    const auto& heldKey = screenShareHold_.heldKey();
    screenShareHold_.setHeldFrameAvailable(!heldKey.empty() &&
        std::any_of(videoFrames.begin(), videoFrames.end(), [&heldKey](const modules::VideoFrame& frame) {
          return frame.participantId == heldKey && frame.hasContent();
        }));
  }
  // Manual Zoom guest video trim runs once on the source collection before
  // Preview, Program, multiview and ISO branch. No pixels cross into the shell.
  observeZoomGuestAvEpoch();
  zoomGuestAvVideo_.apply(videoFrames, zoomGuestAvOffsets_, nowNs / 1'000'000);
  markStage(s_subMergeUs, 0);
  markTickPhase(TickPhase::Gather);
  // Still-image media routes (logos/bugs): inject the persistent decoded frames
  // (keyed "media:<assetId>") so program, preview bus and multiview all match
  // them like any other source frame. Cheap by construction — shared_ptr copies
  // of cached buffers with stable frameIds (zero per-tick pixel work; the WIC
  // decode ran on the cache's background thread). Until a decode completes the
  // layer keeps the existing placeholder.
  if (stillMediaCache_) {
    auto stillFrames = stillMediaCache_->collectFrames(frameTimestampMs);
    core::appendStillSourceVideo(*sourceBus_, stillFrames,
        mediaPresentationTime100ns, nowNs, videoFrames);
  } else {
    // No still-media cache (cannot happen today) — clear any stale "still" bus
    // sources rather than let them linger silently forever.
    core::appendStillSourceVideo(*sourceBus_, {},
        mediaPresentationTime100ns, nowNs, videoFrames);
  }
  if (takeTransition_.waitingForColdMedia) {
    // Every cold clip has its first picture AND first audio window, every cold
    // bed its first audio window (lossless cold cut, owner ruling 2026-12-11).
    // One pass: the sources still waiting are both the release predicate and
    // the snapshot's takeTransition.coldSourceIds (Task 7).
    // #1416 Finding A: the release is two ticks. The tick that finds the cold
    // sources ready (or reaches the cap) Resumes them and keeps the outgoing
    // shot (coldReleaseDue); this, the next tick, cuts.
    if (takeTransition_.coldReleaseDue) {
      takeTransition_.coldReleaseDue = false;
      takeTransition_.waitingForColdMedia = false;
      takeTransition_.coldMediaSourceIds.clear();
      takeTransition_.coldAudioOnlySourceIds.clear();
      takeTransition_.waitingSourceIds.clear();
      syncStillMediaDesired();
      syncMediaTransportsDesired();
      // The hold is over: the incoming scene is now on air. Its Take's riders
      // join it on this frame (Task 6), then the scene-tie cut.
      promoteTakeRidersIfDue();
      syncGraphicsProgramScene();
      // Smart move (#1421): the real cut is now, so Clear starts now.
      armSmartMoveClear();
    } else {
      takeTransition_.waitingSourceIds = coldSourcesWaiting(videoFrames);
      const bool ready = takeTransition_.waitingSourceIds.empty();
      // The cap covers the measured worst first picture (498 ms, 1080p AV1). At
      // the cap the cut lands with whatever is ready, and says what was not.
      constexpr int64_t kMaxColdMediaHoldNs = 750'000'000;
      if (ready || coldHoldNowNs() - takeTransition_.coldMediaStartedNs >= kMaxColdMediaHoldNs) {
        if (!ready) {
          coldHoldCapLines_.clear();
          const auto logCap = [&](const std::vector<std::string>& ids, bool needsPicture) {
            for (const auto& id : ids) {
              const auto waiting = coldSourceWaiting(id, needsPicture, videoFrames);
              if (waiting.empty()) continue;
              coldHoldCapLines_.push_back("[take-cold-hold] cap source=" + id + " waiting=" + waiting + "\n");
              ::corevideo::core::nativeLogf("%s", coldHoldCapLines_.back().c_str());
            }
          };
          logCap(takeTransition_.coldMediaSourceIds, true);
          logCap(takeTransition_.coldAudioOnlySourceIds, false);
        }
        // Resume the incoming sources now (their clocks start on the audio
        // grid); this tick still draws the outgoing shot. The cut is next tick.
        takeTransition_.coldReleaseDue = true;
        takeTransition_.waitingSourceIds.clear();
        syncMediaTransportsDesired();
      }
    }
  } else if (takeTransition_.promoteRidersAtCut) {
    // A Take whose scene load never came: its riders go on this tick, before
    // any frame renders, as they did at the press before Task 6. The shell
    // batches begin-take-transition with load-scene-graph in one sync
    // (MediaCoreCommandBuilder.BuildSyncCommands), so this fallback only
    // covers a scene load that never comes.
    promoteTakeRidersIfDue();
  }
  // Observe the floor on the render tick, after source-bus ingest has proved
  // which Zoom/capture feeds carry actual content. The recommendation path
  // reads this ledger only; a query never mutates it or Takes Program.
  {
    std::vector<FloorObservation> observations;
    const auto hasContent = [&videoFrames](const std::string& id) {
      return std::any_of(videoFrames.begin(), videoFrames.end(),
          [&id](const modules::VideoFrame& frame) {
            return frame.participantId == id && frame.hasContent();
          });
    };
    // Read already-accepted native metadata, never enumerate devices or consult
    // the shell on the render path. A reconnect changes video identity, not the
    // stable source label. The view is copied only if catalog metadata changes.
    const auto captureLabel = [this](const std::string& id) -> std::string_view {
      const auto found = sourcePolicies_.find(id);
      return found != sourcePolicies_.end() && !found->second.displayName.empty()
          ? std::string_view(found->second.displayName) : std::string_view(id);
    };
    if (engineLive) {
      // #1037 R4: the roster pre-read before coreMutex, bracketed by the
      // speaker epoch (rosterSpeakerEpoch is 0 if the epoch moved across it).
      const auto& roster = renderEngineInputs_.floorRoster;
      graphicsInstances_.observeSources(roster, renderEngineInputs_.rosterSpeakerEpoch, videoFrames, captureLabel);
      // A manual trim belongs to this participant incarnation, not to a
      // numeric SDK id that a later join could reuse inside the same meeting.
      if (!zoomGuestAvOffsets_.empty()) {
        std::unordered_set<std::string> presentIds;
        presentIds.reserve(roster.size());
        for (const auto& participant : roster) {
          if (participant.id != 0) presentIds.insert(std::to_string(participant.id));
        }
        for (auto it = zoomGuestAvOffsets_.begin(); it != zoomGuestAvOffsets_.end();) {
          // #1048 D17: the roster was read before this tick's coreMutex wait.
          // A trim applied after that read may be for a participant who
          // joined during the wait; only a later roster can retire it.
          const auto appliedAt = zoomGuestAvAppliedAtNs_.find(it->first);
          const bool appliedBeforeRead = appliedAt == zoomGuestAvAppliedAtNs_.end() ||
                                         appliedAt->second < renderEngineInputs_.rosterReadStartedNs;
          if (!presentIds.count(it->first) && appliedBeforeRead) {
            if (appliedAt != zoomGuestAvAppliedAtNs_.end()) zoomGuestAvAppliedAtNs_.erase(appliedAt);
            it = zoomGuestAvOffsets_.erase(it);
            ++zoomGuestAvRevision_;
          }
          else ++it;
        }
      }
      observations.reserve(roster.size());
      for (const auto& participant : roster) {
        if (participant.id == 0) continue;
        const auto id = std::to_string(participant.id);
        observations.push_back({"zoom:" + id, {},
            participant.isHost || participant.isMe || participant.directorExcluded,
            hasContent(id), participant.isTalking});
      }
    } else {
      graphicsInstances_.observeSources({}, 0, videoFrames, captureLabel);
      const auto capture = zoomSnapshot();
      const auto* roster = capture.get("participants");
      if (roster && roster->isArray()) for (const auto& participant : roster->asArray()) {
        if (!participant.isObject()) continue;
        const auto id = participant.getString("userId");
        if (id.empty()) continue;
        const auto role = participant.getString("role");
        observations.push_back({"zoom:" + id, {}, role == "Host" || role == "host",
            hasContent(id) || (participant.get("videoOn") && participant.get("videoOn")->asBool()),
            participant.get("talking") && participant.get("talking")->asBool()});
      }
    }
    const auto captureLinked = [&observations, &videoFrames](const std::vector<SceneRouteState>& routes) {
      for (const auto& route : routes) {
        if (route.mode != "capture-input" || route.captureDeviceId.empty() || route.personId.empty()) continue;
        const auto sourceId = "capture:" + route.captureDeviceId;
        observations.push_back({sourceId, route.personId, false,
            std::any_of(videoFrames.begin(), videoFrames.end(), [&sourceId](const modules::VideoFrame& frame) {
              return frame.participantId == sourceId && frame.hasContent();
            }), false});
      }
    };
    // The scene on air: the outgoing one while a cold Take holds (Task 6).
    captureLinked(onAirRoutes());
    captureLinked(previewSceneRoutes_);
    // #1037: the epoch the roster above was read under (read before it, L3).
    const auto epoch = engineLive ? renderEngineInputs_.speakerEpoch : zoomStubEpoch_;
    speakerFloor_.observeFrame(epoch, static_cast<std::uint64_t>(monotonicMs()), observations);
  }
  // Conversion has its own bounded arrival stream. Metadata/ref transfers only:
  // no readback or conversion may run on this gather/Program thread.
  auto captureCpuFrames = modules_.captureDevice->takeCpuVideoFrames();
  // #1600: browser frames converted for an ISO off the render thread (Windows ring).
  if (auto browserCpu = browserSources_->takeCpuVideoFrames(); !browserCpu.empty())
    captureCpuFrames.insert(captureCpuFrames.end(), std::make_move_iterator(browserCpu.begin()),
                            std::make_move_iterator(browserCpu.end()));
  markTickPhase(TickPhase::StillsFloor);
  if (engineLive && framesPrefetched) {
    captureCpuFrames.insert(captureCpuFrames.end(),
        std::make_move_iterator(renderEngineInputs_.cpuArrivalFrames.begin()),
        std::make_move_iterator(renderEngineInputs_.cpuArrivalFrames.end()));
    renderEngineInputs_.cpuArrivalFrames.clear();
  } else if (engineLive && !renderEngineInputs_.framesPrefetched) {
    // #1037 R5, under-lock order (ISO CPU arrival transfer).
    modules::AllowEngineMutexScope frameGroup("render.frame-group under-lock order #1049");
    FrameGroupCallTiming timing(TickPhase::R5CpuArrival);
    zoomEngineRuntime_->appendCpuVideoFrames(captureCpuFrames);
  }
  markTickPhase(TickPhase::IsoTransfer);
  if ((recordingStatus_ == "recording" || recordingStatus_ == "warning") &&
      !recordingIsoParticipantIds_.empty()) {
    isoVideoIngress_.observe(recordingIsoParticipantIds_, videoFrames, std::move(captureCpuFrames), monotonic100ns(),
        engineLive && modules::ZoomEngineRuntime::independentIsoVideoSupported(),
        videoOutputTickRunning_.load(std::memory_order_acquire)
            ? IsoVideoIngress::Delivery::Worker : IsoVideoIngress::Delivery::Direct);
  } else { isoVideoIngress_.clear(); }
  markStage(s_stageIngestUs, 0);
  markTickPhase(TickPhase::IsoIngress);

  // Audio frames are polled in gatherAudioOutputWork() (the audio/output half), not
  // here: the audio mix / routing / monitor / loudness / encoder / output / recording
  // work has moved off the render+command thread onto renderAudioOutputTick (Phase 2).

  // Advance the overlay animation clock before building the render plan so the
  // compositor reflects this tick's keyPhase progress. The same render plan
  // also tells media sources which scene media layers are active so their audio
  // reaches the mixer in the same tick as their video.
  advanceOverlayAnimation(static_cast<double>(frameIntervalMs));

  // T1 (Task 4): refresh the wall's per-member frame-age snapshot from the SAME
  // videoFrames gather the render plan is about to consult, immediately before
  // building the plan. Geometry bookkeeping under the same lock scope as the
  // rest of this tick — no pixel work. Covers members of EITHER bus's wall
  // (sourceIds are globally unique, so one combined pass is cheaper and
  // simpler than computing it twice).
  // Smart move (#1421): the outgoing wall is drawn every frame of the move, so
  // its members (a person leaving, sliding out) are admitted from the same
  // gather; without this a member only the outgoing wall names has no age and
  // vanishes instead of sliding.
  const TilesLayerState* smartMoveOutgoingWall =
      smartMoveComposing() && takeTransition_.outgoingTiles.present ? &takeTransition_.outgoingTiles : nullptr;
  const bool anyWallActive = tilesLayer_.present || previewTilesLayer_.present || smartMoveOutgoingWall != nullptr;
  if (anyWallActive) {
    std::vector<std::string> combinedMembers;
    std::unordered_set<std::string> seenMembers;
    combinedMembers.reserve(tilesLayer_.members.size() + previewTilesLayer_.members.size());
    for (const auto& member : tilesLayer_.members) {
      if (seenMembers.insert(member).second) {
        combinedMembers.push_back(member);
      }
    }
    for (const auto& member : previewTilesLayer_.members) {
      if (seenMembers.insert(member).second) {
        combinedMembers.push_back(member);
      }
    }
    if (smartMoveOutgoingWall != nullptr) {
      for (const auto& member : smartMoveOutgoingWall->members) {
        if (seenMembers.insert(member).second) combinedMembers.push_back(member);
      }
    }
    for (const TilesLayerState* wall :
         std::initializer_list<const TilesLayerState*>{&tilesLayer_, &previewTilesLayer_, smartMoveOutgoingWall}) {
      if (wall == nullptr) continue;
      if (wall->present && !wall->style.backgroundSourceId.empty() && seenMembers.insert(wall->style.backgroundSourceId).second)
        combinedMembers.push_back(wall->style.backgroundSourceId);
    }
    tilesMemberFrameAges_.clear();
    tilesMemberFrameAges_.reserve(combinedMembers.size());
    for (const auto& member : combinedMembers) {
      compositor::TilesMemberFrameAge age;
      age.sourceId = member;
      // Task 4 review fix (M7): compare in place instead of building a fresh
      // "zoom:"+pid std::string per (member, frame) pair — this ran up to
      // ~(member count * frame count) allocations every tick under coreMutex.
      // capture:/browser: frames already carry their scheme in participantId
      // (mirrors the ISO source-key convention above); a bare Zoom
      // participantId is compared against member's "zoom:" prefix + tail.
      const modules::VideoFrame* matched = nullptr;
      for (const auto& frame : videoFrames) {
        const std::string& pid = frame.participantId;
        const bool matches = pid.find(':') != std::string::npos
            ? pid == member
            : member.size() == pid.size() + 5 && member.compare(0, 5, "zoom:") == 0 &&
                  member.compare(5, std::string::npos, pid) == 0;
        if (matches) {
          matched = &frame;
          break;
        }
      }
      if (matched != nullptr && matched->hasContent()) {
        age.hasFrame = true;
        // Task 4 review fix (I4): every frame producer in this codebase
        // re-stamps VideoFrame::timestampMs with the CURRENT tick's clock even
        // when re-serving a held/frozen frame (see ZoomEngineRuntime.cpp,
        // the capture adapters), so `frameTimestampMs - frame.timestampMs`
        // was ~0 for anything that has EVER decoded — the staleness filter
        // (Task 3) could never actually fire, and a frozen-but-subscribed
        // guest would keep a frozen tile on the wall forever. frameId only
        // advances on a genuinely NEW frame (the ISO dedup a few lines above
        // relies on the same property), so age is tracked from the tick at
        // which this member's frameId last actually CHANGED, not from the
        // frame's own (unreliable) timestamp.
        auto& freshness = tilesFrameFreshness_[member];
        if (!freshness.everSeen || freshness.lastFrameId != matched->frameId) {
          freshness.everSeen = true;
          freshness.lastFrameId = matched->frameId;
          freshness.lastChangedTickMs = frameTimestampMs;
        }
        age.lastFrameAgeMs = std::max<int64_t>(0, frameTimestampMs - freshness.lastChangedTickMs);
        // #1074: one `[tiles-hold]` line per EPISODE (held once, dropped
        // always, recovered only after a drop), never per tick and never per
        // Fresh/Held flip of a degraded feed; see TilesHoldEpisodeLog.h. Only
        // Zoom members can be Held or age out (tilesMemberAgesOut), so local
        // members never log here. No allocation: member is a reference into
        // combinedMembers.
        if (const char* label = freshness.holdLog.observe(compositor::classifyTilesMember(age), frameTimestampMs)) {
          ::corevideo::core::nativeLogf("[tiles-hold] %s %s ageMs=%lld\n", member.c_str(), label,
                                        static_cast<long long>(age.lastFrameAgeMs));
        }
      } else {
        age.hasFrame = false;
        // The member has no real-content frame at all this tick (departed or
        // never arrived) — forget its freshness history so a LATER return
        // starts fresh at age 0 rather than replaying a stale frameId's
        // elapsed time. A member that was being HELD and whose frame then
        // left the gather (video-off, departure, un-route) is dropped at
        // once; say so, since the snapshot's `held` label disappears with it.
        if (const auto it = tilesFrameFreshness_.find(member);
            it != tilesFrameFreshness_.end() && it->second.holdLog.heldAnnounced()) {
          ::corevideo::core::nativeLogf("[tiles-hold] %s dropped reason=no-frame\n", member.c_str());
        }
        tilesFrameFreshness_.erase(member);
      }
      tilesMemberFrameAges_.push_back(age);
    }
  } else {
    if (!tilesMemberFrameAges_.empty()) {
      tilesMemberFrameAges_.clear();
    }
    if (!tilesFrameFreshness_.empty()) {
      tilesFrameFreshness_.clear();
    }
  }

  sourceGrades_.observe(videoFrames);
  observeGuardedLayoutWarmup(videoFrames, static_cast<double>(frameIntervalMs));
  graphicsInstances_.advanceCrawls();
  observeSmartMoveStart(videoFrames);
  auto renderPlan = buildCompositorRenderPlan(videoFrames);
  tickPlanBuiltMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const double animationNowMs = static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count()) / 1000.0;
  // THE TAKE HAND-OFF (owner report 2026-09-09: a gallery taken from preview to
  // program must be a CUT to something already rendered, never a redraw).
  // TransportCoordinator.TakeAsync swaps ActiveSceneId/PreviewSceneId and sends
  // ONE sync, so the program wall id becomes the id preview held on the
  // previous tick — the SAME wall (#448: one animator per wall, not per bus),
  // so there is nothing to hand over: both buses sample the same object, and a
  // cut changes only which bus is looking at it.
  const std::string programWallId = tilesLayer_.layerId;
  const std::string previewWallId = previewTilesLayer_.layerId;
  const bool programPresent = tilesLayer_.present;
  const bool programEnabled = tilesLayer_.style.animateLayout;
  const bool previewPresent = previewTilesLayer_.present && hasPreviewScene();
  const bool previewEnabled = previewTilesLayer_.style.animateLayout;
  // Review round 2: ONE ADVANCE PER WALL PER TICK, true by construction rather
  // than by a chain of conditions. Round 1 fixed the freeze (Finding B) and the
  // stale-geometry retention (Finding C) separately, and their combination
  // advanced the SAME shared object TWICE in one tick whenever both buses named
  // it with contradictory `enabled` (Program false / Preview true, or vice
  // versa): once with enabled=false (a real reset, since it had a key to lose)
  // and again with enabled=true (a SECOND reset, since the first call just
  // cleared key_) — generation +2/tick with no actual animation, and Preview's
  // geometry re-adopted from scratch on every tick. `sameWall` decides whether
  // there is one object or two to advance this tick; when it is one, there is
  // exactly one advance() call to carry the decision (see Finding 2 below for
  // which bus's `enabled` that call uses).
  // Review round 3, Finding 3: no `!programWallId.empty()` term — two empty
  // ids are the SAME map entry (TilesWallSources keys on the string), so
  // excluding them re-opens the two-advance-on-one-object path this whole
  // restructure exists to close. It has no generation effect (an empty
  // wallKey never trips `key_ != wallKey` or the idempotent guard's
  // `!key_.empty()`), but the shape is wrong regardless.
  const bool sameWall = programPresent && previewPresent && programWallId == previewWallId;
  // The take record's proof that this wall did not restart across the take:
  // its generation before this tick's advance, compared after (equal ==
  // continuous). Read via the const find() (never forWall(), which would
  // insert on a mere read) — an unknown wall has never animated and reports
  // 0, which is true, not a guess. "Continuous" also requires the wall to have
  // EXISTED before this tick — a wall id seen for the first time starts at
  // generation 0, and with the idempotent guard below a disabled first call
  // also reports "did not reset" (nothing to reset), so raw generation
  // equality alone would misread a brand-new wall as continuous.
  bool wallContinuous = false;
  if (programPresent) {
    const auto* existingWall = tilesWallSources_.find(programWallId);
    const bool wallExistedBefore = existingWall != nullptr;
    const uint64_t generationBefore = existingWall ? existingWall->generation() : 0;
    // advance() runs UNCONDITIONALLY whenever the wall is present — never
    // additionally gated on `enabled` — and lets `enabled` decide reset-vs-
    // sample INSIDE advance() (the idempotent guard there makes a repeated
    // disabled tick a harmless no-op, not a tick-counter). Gating the call
    // itself on `enabled` left a disabled wall's `sampled_` retained forever:
    // the multiview PGM cell and the preview composite (both read via
    // applyLatest, which does not know about "enabled") kept applying stale
    // animated geometry the Program plan itself no longer carried.
    // Review round 3, Finding 2 (RULING): Program wins for a shared wall.
    // `enabled = programEnabled || previewEnabled` let a PREVIEW-side toggle
    // start motion on PROGRAM for a shared wall with no take involved, since
    // the shared advance samples straight into the program `renderPlan`. This
    // codebase's bedrock rule is that an off-air Preview look never changes
    // what is on air (CLAUDE.md: "an off-air Preview look can never take
    // video ... from a Program source") — the preview scene is an
    // operator-editable draft (S2b), so a draft edit reaching Program is a
    // live-show hazard, and Program is inherited by the virtual camera, every
    // recording and every stream. Do not restore the OR.
    //
    // This is cost-free thanks to the Finding C fix: a disabled shared wall
    // still resets every tick (idempotently after the first), `sampled_`
    // clears, and `applyLatest` no-ops on the mismatched `key_` — so Preview
    // falls back to raw (non-animated) plan geometry rather than stale rects.
    // Preview simply does not animate; nothing on air moves because of an
    // off-air edit.
    const bool enabled = programEnabled;
    // Smart move (#1421): while a Smart move owns Program the plan carries the
    // take's namespaced layers, not this wall's tiles; advancing would feed the
    // animator a tileless (or the outgoing wall's) plan. Nothing is called, so
    // the generation does not move; the first settled frame adopts the wall
    // where the move left it.
    if (!smartMoveComposing()) {
      tilesWallSources_.forWall(programWallId).advance(renderPlan, programWallId,
          programPresent, enabled, tilesLayer_.style.animationDurationMs, animationNowMs);
    }
    wallContinuous = wallExistedBefore && tilesWallGeneration(programWallId) == generationBefore;
  }
  // Advance Preview on the SAME render clock even when its wall is empty, so
  // snapshot/prefetch builds cannot change entry/departure animation state —
  // but ONLY when it names a wall DIFFERENT from Program's (a genuinely
  // separate object). When `sameWall`, the program branch above already
  // advanced this exact object once this tick (with Program's `enabled` —
  // Finding 2) — a second call here would be the round-2 double-advance bug.
  if (previewPresent && !sameWall) {
    // Review round 3, Finding 1: build the deep preview plan ONLY when
    // advance() will actually read it. `advance()` returns at its very first
    // line when `!enabled`, before touching the plan at all — the same class
    // of waste the "Task 4 review fix (I6)" comment below exists to prevent.
    // A disabled preview wall (animateLayout=false, the DEFAULT) with a
    // different id from Program used to pay a full buildRenderPlanForScene
    // deep build (a layer vector, ~13 strings per layer, the paused-clip-cue
    // pass) under coreMutex, EVERY tick, for nothing.
    //
    // Review round 4, Finding 1: the disabled branch used to pass the
    // PROGRAM `renderPlan` here — safe only because advance() returns before
    // ever reading `plan` on the disabled path, an invariant that lives in a
    // different file from this call and would silently start rewriting
    // Program's `tile:*` layer rects/opacity (the exact object handed to
    // compositor->render() and cached into lastRenderPlan_) the moment that
    // early return is reordered. releaseIfIdle() takes no plan and cannot
    // ever read one, so the hazard does not exist rather than being merely
    // documented.
    if (previewEnabled) {
      auto previewAnimationPlan = buildPreviewCompositorRenderPlan(videoFrames);
      tilesWallSources_.forWall(previewWallId).advance(previewAnimationPlan, previewWallId,
          true, true, previewTilesLayer_.style.animationDurationMs, animationNowMs);
    } else {
      tilesWallSources_.forWall(previewWallId).releaseIfIdle();
    }
  }
  // Lifetime: release any wall no live scene still names (parent spec section 2).
  std::vector<std::string> liveWallIds;
  if (tilesLayer_.present) liveWallIds.push_back(programWallId);
  if (previewTilesLayer_.present) liveWallIds.push_back(previewWallId);
  // A Smart move reads the outgoing wall's drawn geometry every frame of the
  // move, so it stays alive (not registered, not advanced) until Settle.
  if (smartMoveComposing() && takeTransition_.outgoingTiles.present &&
      std::find(liveWallIds.begin(), liveWallIds.end(), takeTransition_.outgoingTiles.layerId) == liveWallIds.end()) {
    auto retained = liveWallIds;
    retained.push_back(takeTransition_.outgoingTiles.layerId);
    tilesWallSources_.releaseAllExcept(retained);
  } else {
    tilesWallSources_.releaseAllExcept(liveWallIds);
  }
  // Task 4: the wall is a SOURCE (parent spec section 2), so it registers like
  // one — the first real consumer of SourceRegistry's Kind::Composed. Its
  // lifetime mirrors tilesWallSources_'s own exactly (same liveWallIds set,
  // same "named by a live scene" rule), one level up. registeredWallIds_ is
  // the idempotence guard: add() answers Conflict on a repeat, so without it
  // a live wall's steady-state tick would take the registry mutex and get
  // refused every single frame — this keeps that cost to liveness
  // TRANSITIONS only. A composed registration carries no externalId (a wall
  // has no SDK handle) and never claims a subscription state — see
  // SourceRegistry::Kind::Composed and validRegistration.
  for (const auto& wallId : liveWallIds) {
    // A deferred edge case from Task 3 (forWall admits an empty wall id):
    // skip it here rather than registering a nameless source that
    // validRegistration would refuse as Invalid anyway.
    if (wallId.empty()) continue;
    // Final-review finding: an id validRegistration refuses on its SPELLING can
    // never become valid, yet a failed add is deliberately NOT remembered as
    // registered (below) - so the retry that exists for transient failures
    // turned a permanent refusal into a registry-mutex acquisition plus a log
    // line on every single render tick. Skip those, once and loudly, against the
    // registry's own declared bound rather than a second copy of the number.
    if (unregisterableWallIds_.contains(wallId)) continue;
    if (wallId.size() > SourceRegistry::kMaxIdBytes) {
      unregisterableWallIds_.insert(wallId);
      ::corevideo::core::nativeLogf(
          "[source-registry] wall id of %zu bytes exceeds the %zu-byte limit and can never "
          "register; not retrying\n",
          wallId.size(), static_cast<std::size_t>(SourceRegistry::kMaxIdBytes));
      continue;
    }
    // Review round 1, Finding 3: check-then-insert, not insert-and-read-.second.
    // unordered_set::insert on an already-present key is not guaranteed
    // allocation-free on every implementation (MSVC's has historically built
    // the node before discovering the duplicate) — this file's render-path
    // allocation rule should hold BY CONSTRUCTION, not by implementation detail.
    if (registeredWallIds_.contains(wallId)) continue;
    SourceRegistry::Registration registration;
    registration.sourceId = {wallId};
    registration.kind = SourceRegistry::Kind::Composed;
    registration.displayName = "Tiles wall " + wallId;
    registration.processEpoch = kCoreProcessEpoch;
    const auto mutation = sourceRegistry_.add(std::move(registration));
    if (mutation.result == SourceRegistry::Result::Applied) {
      registeredWallIds_.insert(wallId);
    } else {
      // Review round 1, Finding 2: do NOT remember this id as registered on
      // failure — Invalid (e.g. an over-length wire layerId, or a retired
      // processEpoch) is genuinely reachable, not just Conflict/Exhausted, and
      // a wall that fails to register must be RETRIED on the next liveness
      // transition, not silently abandoned for the rest of its life. Loud,
      // since a wall invisible to the registry is invisible to any future
      // registry consumer too.
      // RETRYABLE (Conflict / Exhausted / a retired epoch): the retry above
      // stands, but say it ONCE per id - see warnedWallRegistrationIds_.
      if (warnedWallRegistrationIds_.insert(wallId).second) {
        ::corevideo::core::nativeLogf("[source-registry] wall '%s' failed to register (result=%d)\n",
                   wallId.c_str(), static_cast<int>(mutation.result));
      }
    }
  }
  // Release from the registry whatever the sweep above just released from
  // tilesWallSources_. A wall has no provider process to fence, so this is a
  // genuine erase (SourceRegistry::removeComposed), not a tombstone — and the
  // id must come out of registeredWallIds_ too, or a wall recreated under the
  // same scene id would find add() answering Conflict against a guard entry
  // for a wall that no longer exists in the registry at all.
  for (auto it = registeredWallIds_.begin(); it != registeredWallIds_.end();) {
    if (std::find(liveWallIds.begin(), liveWallIds.end(), *it) != liveWallIds.end()) {
      ++it;
      continue;
    }
    sourceRegistry_.removeComposed(SourceId{*it});
    it = registeredWallIds_.erase(it);
  }
  // The two failure-side guards are pruned on the SAME rule, or a wall refused
  // once and then legitimately re-cued under a corrected id would stay skipped
  // (unregisterableWallIds_) or silent (warnedWallRegistrationIds_) for the life
  // of the process. This is also what bounds both sets by the live wall set.
  for (auto* guard : {&unregisterableWallIds_, &warnedWallRegistrationIds_}) {
    for (auto it = guard->begin(); it != guard->end();) {
      it = std::find(liveWallIds.begin(), liveWallIds.end(), *it) == liveWallIds.end()
               ? guard->erase(it)
               : std::next(it);
    }
  }
  // Task 4: cache the plan the render tick actually built — lastRenderPlanForTest()
  // and the sessionState() `tiles` node both read THIS, so a consumer can never
  // observe a wall the compositor did not also receive (see modules_.compositor->
  // render(renderPlan, videoFrames) below, which takes this same renderPlan).
  //
  // Task 4 review fix (I6): this used to run unconditionally — a full deep
  // copy of every layer (13 std::strings + overlay/grade/chroma payload each)
  // under coreMutex, every tick, for the ~100% of scenes with no PROGRAM wall.
  // Gated on the PROGRAM wall specifically (not anyWallActive above): every
  // reader of lastRenderPlan_ (lastRenderPlanForTest, the sessionState()
  // `tiles` node) is ITSELF gated on tilesLayer_.present, so a stale cached
  // plan from a since-removed wall is never observed by anything.
  //
  // Re-review finding A: the gate is `.present` ALONE, matching
  // buildRenderPlanForScene's wallActive. A members-less wall still emits a
  // real plan (its background), and caching it is what makes that plan
  // observable — with the old `&& !members.empty()` gate, the exact state the
  // finding is about (every camera off) would have been invisible to
  // lastRenderPlanForTest() and to the snapshot. The copy still only happens
  // for a Tiles scene, so the perf rationale is unchanged.
  if (tilesLayer_.present) {
    lastRenderPlan_ = renderPlan;
  }
  // (The take record is completed further down, AFTER media frames join the
  // gather — see "First program plan after a Take".)
  // On the light display tick, tell the compositor to skip the blocking GPU->CPU
  // readbacks (base64 preview + pixel signature) â€” only the GPU shared texture is
  // needed on screen, and the per-frame CPU Map otherwise caps the render rate.
  // EXCEPTION: when an output/encoder/recording session is active, the encoder
  // submit (on the audio/output worker) needs the composed CPU pixels, so do the
  // readback even on the light tick while streaming/recording. With no output
  // active (the common case, incl. the perf soak) the light tick stays readback-free.
  const bool outputActive = (encoderLifecycleStatus_ == "encoding") ||
                            recordingStatus_ == "recording" || recordingStatus_ == "warning";
  // Buffered D3D outputs receive identity-tagged full-resolution NV12 from the
  // preparation worker; recording must not re-enable synchronous thumbnail
  // readback on the producer and consume its frame budget.
  renderPlan.skipCpuReadback = videoOnly ?
      (modules_.compositor->programBufferFrames() > 0 || !outputActive) : false;
  // The virtual camera is an output too, but it wants NATIVE resolution (it serves
  // a real webcam), not the 320x180 UI thumbnail. Gate the dedicated full-res
  // program tap on the vcam being enabled (on the macOS vcam backend that is the
  // GPU NV12 tap, vcamNv12Tap, below — never the BGRA readback). Independent of
  // skipCpuReadback so the light 60fps display tick still skips the small preview.
  // Streaming needs the same GPU tap as the virtual camera. RTMP previously
  // consumed `ProgramFrame::preview` (a 320x180 UI thumbnail), so YouTube saw
  // the connection but could not render the declared 4K program correctly.
  // The tap scales on-GPU to 1080p and converts to NV12 on its own thread.
#if defined(__APPLE__) && defined(COREVIDEO_WITH_MAC_VIRTUALCAM) && COREVIDEO_WITH_MAC_VIRTUALCAM
  // macOS virtual camera (roadmap M9.2): the camera is fed ONLY by the Metal
  // compositor's GPU NV12 tap (resize + mirror + BT.709 limited on the GPU, a single
  // 3 MB memcpy of finished NV12 on the tap thread). Enabling it must NOT arm
  // the 8 MB BGRA full-program readback — that stays for recording/encoding.
  renderPlan.vcamNv12Tap = virtualCameraEnabled_;
  renderPlan.fullProgramReadback = outputActive ||
      ((recordingStatus_ == "recording" || recordingStatus_ == "warning") &&
       modules_.compositor->wantsFullProgramReadbackForRecording());
#else
  // The Zoom feed (#1538 phase 2) reads the same Program NV12 tap as the
  // virtual camera, so it arms the tap too (the feed is Windows-only for now).
  renderPlan.fullProgramReadback = virtualCameraEnabled_ || outputActive || (zoomFeed_ && zoomFeed_->live()) ||
      ((recordingStatus_ == "recording" || recordingStatus_ == "warning") &&
       modules_.compositor->wantsFullProgramReadbackForRecording());
#endif
  // #1521: the Program buffer's Program-size NV12, only while the recording that asked
  // for it is running (configureEncoderRecordingRequest decides recordingProgramSizeNv12_).
  renderPlan.programSizeNv12 = recordingProgramSizeNv12_ &&
      (recordingStatus_ == "recording" || recordingStatus_ == "warning");
  renderPlan.programSizeNv12Width = renderPlan.programSizeNv12 ? recordingProgramSizeNv12Width_ : 0;
  renderPlan.programSizeNv12Height = renderPlan.programSizeNv12 ? recordingProgramSizeNv12Height_ : 0;
  // Phase 4 O4b: the GPU-direct stream encoder's texture, only while a
  // stream destination (rtmp/srt/hls) is in the output set.
  renderPlan.encoderTextureExport = std::any_of(outputDestinations_.begin(), outputDestinations_.end(),
      [](const std::string& d) { return d == "rtmp" || d == "srt" || d == "hls"; });
  // NDI graphics key: only while the operator's destination list carries it.
  // The compositor frees the key target and its reader thread the first tick
  // this reads false again, so an idle destination costs nothing.
  renderPlan.graphicsKeyReadback = std::find(outputDestinations_.begin(), outputDestinations_.end(),
      std::string(modules::kNdiGraphicsKeyDestination)) != outputDestinations_.end();
  // Key and fill are one raster: the key is published at the NDI Program fill's size.
  renderPlan.graphicsKeyOutputWidth = modules::kProgramNv12TapWidth;
  renderPlan.graphicsKeyOutputHeight = modules::kProgramNv12TapHeight;
  // Studio key preview: only while the shell's lease is live (3 s past its last
  // renewal at most). The first tick it reads false the compositor retires the
  // preview target and exporter. Never a Program-targeted change.
  renderPlan.graphicsKeyPreview = modules_.compositor->supportsGraphicsKeyPreview() &&
      graphicsKeyPreviewLease_.active();

  // #535 slice 3b: media frames already arrived with the EARLY bus ingest above
  // (their transport entries are fed from the command-time desired set, not
  // from this plan), so nothing is polled here. What remains is failure
  // honesty: fold the transports' warnings into the render plan so they reach
  // snapshot diagnostics.
  if (mediaTransports_) {
    for (const auto& warning : mediaTransports_->warnings()) {
      if (std::find(renderPlan.warnings.begin(), renderPlan.warnings.end(), warning) == renderPlan.warnings.end()) {
        renderPlan.warnings.push_back(warning);
      }
    }
  }
  // Failure honesty: surface still-media decode failures (missing file, bad
  // image) in the render-plan warnings so they reach snapshot diagnostics —
  // the stderr side is rate-limited inside the cache.
  if (stillMediaCache_) {
    for (const auto& warning : stillMediaCache_->warnings()) {
      if (std::find(renderPlan.warnings.begin(), renderPlan.warnings.end(), warning) == renderPlan.warnings.end()) {
        renderPlan.warnings.push_back(warning);
      }
    }
  }
  // Per-source restart evidence. `videoFrames` is final here — Zoom, capture,
  // stills AND this tick's media frames — so every source the compositor is
  // about to draw is observed on every tick it is drawn. Strings and ints only.
  ++renderTickCounter_;
  for (const auto& frame : videoFrames) {
    // A metadata-only frame (Zoom roster entry: no pixels, no I420) is not
    // evidence the source is running — observing it would keep a dead
    // source "continuous" and count it as having had a frame.
    if (!frame.hasContent()) continue;
    sourceContinuity_.observe(frame.participantId, frame.frameId, renderTickCounter_);
  }
  sourceContinuity_.endTick(renderTickCounter_);
  // First program plan after a Take: this is the only tick where the "after"
  // half of the take record exists. Per operator action, not per frame. It
  // must run AFTER the media poll and the observe loop above: media frames
  // (a scene's background and foreground) only join the gather after the plan
  // is built, and judging continuity or "had a frame" before they arrive would
  // call every media source missing and read the previous tick's generations.
  if (pendingTakeRecord_ && !takeTransition_.waitingForColdMedia) {
    completeTakeRecord(renderPlan, wallContinuous, videoFrames);
  }
  // The independent monitor owner needs this tick's immutable input/plan
  // payload before current Program work can stall. Its buffered Program image
  // is acquired by beginMonitorTick(), from the earlier scheduled slot.
  if (modules_.compositor->hasIsolatedMonitors())
    submitIsolatedMonitorTick(renderPlan, videoFrames, lastProducedFrameNumber_ + 1);
  markStage(s_stagePlanUs, 1);
  markTickPhase(TickPhase::Plan);
  auto producedFrame = modules_.compositor->render(renderPlan, videoFrames);
  applyForcedProgramPreparationFailures(producedFrame.sourceAdmissions);
  for (const auto& line : programSourceAdmissionLog_.observe(producedFrame.sourceAdmissions))
    nativeLogf("%s", line.c_str());
  compositorProvidesProgramTick_ = modules_.compositor->providesProgramTick();
  if (compositorProvidesProgramTick_) compositedProgramTick_ = producedFrame.programTick;
  if (renderPlan.graphicsKeyPreview) {
    uint64_t epoch = 0;
    auto texture = modules_.compositor->graphicsKeyPreviewTexture(epoch);
    if (ResourceEventStaging::valid(texture)) {
      graphicsKeyPreviewTexture_ = std::move(texture);
      graphicsKeyPreviewEpoch_ = epoch;
    }
  } else if (!graphicsKeyPreviewTexture_.sharedHandleHex.empty()) {
    graphicsKeyPreviewTexture_ = {};  // retired with the lease; a new lease re-announces
    graphicsKeyPreviewEmittedIdentity_.clear();
  }
  // Tile plates (P4): presence from the Program plan as rendered, after the
  // Tiles wall advance; the next tick's plates fade from it.
  graphicsInstances_.observeTiles(renderPlan, &videoFrames);
  graphicsInstances_.noteTick(producedFrame.frameNumber, tickStartMs_, tickPlanBuiltMs_);
  graphicsInstances_.observe(producedFrame);
  {  // #1705: replies built and written since the last tick. A reply was queued between its
     // serialization and the end of its enqueue; the first write queued in that span is it.
    std::deque<std::pair<double, graphics::GraphicsInstances::ReplyStamp>> ready;
    {
      std::lock_guard<std::mutex> stampLock(replyStampsMutex_);
      for (auto it = replyStamps_.begin(); it != replyStamps_.end();) {
        auto& reply = it->second;
        double writtenMs = 0;
        if (reply.responseSequence > 0 && readStamp(writtenRing_[reply.responseSequence % writtenRing_.size()], 0,
                                                    reply.responseSequence, writtenMs))
          reply.writtenMs = writtenMs;
        if (reply.writtenMs > 0) { ready.push_back(*it); it = replyStamps_.erase(it); } else ++it;
      }
    }
    for (const auto& [receivedMs, reply] : ready) graphicsInstances_.noteReply(receivedMs, reply);
  }
  // #1705/#1716: an exit's start frame or an entrance's first frame left the Program buffer (the output worker's ring).
  for (const auto number : graphicsInstances_.framesAwaitingDelivery()) {
    double atMs = 0;
    if (readStamp(deliveredRing_[static_cast<size_t>(number) % deliveredRing_.size()], number, 0, atMs))
      graphicsInstances_.noteDelivered(number, atMs);
  }
  producedFrame.releaseGraphicsPreparationLeases();
  if (avSyncTraceEnabled() && hasWhiteClapSource(videoFrames, "101")) {
    avSyncWhiteProducedFrames_.push_back(producedFrame.frameNumber);
    if (avSyncWhiteProducedFrames_.size() > 32) avSyncWhiteProducedFrames_.pop_front();
  }
  advanceFramingGlides(static_cast<double>(frameIntervalMs));
  advanceTakeTransition(static_cast<double>(frameIntervalMs));
  programBlackout_.noteRendered(producedFrame.frameNumber);  // the first frame after an FTB change
  programBlackout_.advance(static_cast<double>(frameIntervalMs));
  lastProducedFrameNumber_ = producedFrame.frameNumber;
  if (modules_.compositor->programBufferFrames() > 0) {
    // Rendering queues owned pixels; only scheduled delivery advances Program.
    //
    // THE STALE SCENE STAMP (live show 2026-09-09). `latestDeliveredProgramFrame`
    // is a PEEK: it hands back the same delivered frame on every call until the
    // buffer's delivery thread advances it, and the buffer deliberately refuses
    // to advance it when the export it is paired with was busy. So "a frame came
    // back" was never evidence that Program moved — and when nothing came back at
    // all there was no branch here, so the attribution was simply never written
    // again. `programFrame.sceneId` sat on the pre-take scene for 15+ seconds
    // while Program composited the new one, and never caught up.
    //
    // The delivery SEQUENCE is what says a new frame reached air. Everything
    // else is the pure RenderedSceneAttributionPolicy.
    modules::ProgramFrame delivered;
    const bool peeked = modules_.compositor->latestDeliveredProgramFrame(delivered);
    bool deliveryAdvanced = false;
    if (peeked) {
      deliveryAdvanced = delivered.deliverySequence != attributedDeliverySequence_;
      lastProgramFrame_ = std::move(delivered);
    }
    if (deliveryAdvanced) {
      attributedDeliverySequence_ = lastProgramFrame_.deliverySequence;
      renderedSceneAttributionTicks_ = 0;
    } else if (renderedSceneAttributionTicks_ < 1'000'000) {
      ++renderedSceneAttributionTicks_;
    }
    const auto decision = RenderedSceneAttributionPolicy::evaluate(
        deliveryAdvanced,
        deliveryAdvanced && lastProgramFrame_.renderPlanEvidence != nullptr,
        renderedSceneAttributionTicks_);
    renderedSceneAttributionState_ = decision.state;
    if (decision.action == RenderedSceneAttributionPolicy::Action::Follow) {
      renderedProgramSources_.publish(*lastProgramFrame_.renderPlanEvidence);
      programPlacement_.publish(*lastProgramFrame_.renderPlanEvidence);
    } else if (decision.action == RenderedSceneAttributionPolicy::Action::Forget) {
      renderedProgramSources_.invalidate();
      programPlacement_.invalidate();
    }
  } else {
  lastProgramFrame_ = std::move(producedFrame);
  renderedSceneAttributionTicks_ = 0;
  if ((lastProgramFrame_.gpuComposed || !lastProgramFrame_.preview.bgra.empty()) &&
      lastProgramFrame_.frameNumber > 0 && lastProgramFrame_.health != "failed" &&
      lastProgramFrame_.renderPlanId == renderPlan.renderPlanId) {
    renderedProgramSources_.publish(renderPlan);
    programPlacement_.publish(renderPlan);
    renderedSceneAttributionState_ = "live";
  } else {
    // The returned frame now owns the snapshot identity. Never attach source
    // or overlay proof from an older successful frame to this failed frame.
    renderedProgramSources_.invalidate();
    programPlacement_.invalidate();
    renderedSceneAttributionState_ = "unknown";
  }
  }
  if (avSyncTraceEnabled() && !lastProgramFrame_.sharedTexture.sharedHandleHex.empty() &&
      std::find(avSyncWhiteProducedFrames_.begin(), avSyncWhiteProducedFrames_.end(),
                lastProgramFrame_.frameNumber) != avSyncWhiteProducedFrames_.end()) {
    const int64_t now100ns = avSyncQpc100ns();
    if (now100ns - avSyncLastDisplayClap100ns_ > 10'000'000) {
      avSyncLastDisplayClap100ns_ = now100ns;
      ::corevideo::core::nativeLogf(
          "[av-sync] program-publish qpc100ns=%lld frame=%lld delivery=%lld produced100ns=%lld delivered100ns=%lld\n",
          static_cast<long long>(now100ns), static_cast<long long>(lastProgramFrame_.frameNumber),
          static_cast<long long>(lastProgramFrame_.deliverySequence),
          static_cast<long long>(lastProgramFrame_.producedAt100ns),
          static_cast<long long>(lastProgramFrame_.deliveredAt100ns));
    }
  }
  // Mirrored for the audio worker's PRE-LOCK engine poll: it needs a frame
  // number to stamp audio with, but must not take coreMutex to read one.
  lastProgramFrameNumberAtomic_.store(lastProducedFrameNumber_,
                                      std::memory_order_relaxed);
  tickGradeMonitors(videoFrames);
  // Mark a new program frame for the video-out tick. Only the COUNTER moves here
  // (atomic, free); the wakeup itself is deliberately NOT sent under coreMutex —
  // the caller sends it via notifyProgramFramePublished() after releasing the
  // lock, because notifying inside it wakes a thread that immediately blocks on
  // the very lock we still hold (measured: operator command p99 51ms -> 107ms).
  programPublishSeq_.fetch_add(1, std::memory_order_release);
  if (!videoOnly && lastProgramFrame_.preview.bgra.empty()) {
    fillSyntheticProgramFramePreview(lastProgramFrame_.preview, renderPlan, videoFrames, lastProgramFrame_);
  }
  // Trial (L2 landing C1): whoever drew the thumbnail (the compositor, or the
  // synthetic composite above), the outputs' fallback copy carries the mark.
  // `preview` stays clean for the Studio thumbnail and colour sample.
  markOutputThumbnailForTrial(lastProgramFrame_);
  markStage(s_stageProgramUs, 2);
  markTickPhase(TickPhase::Program);
  const auto monitorStartTp = std::chrono::steady_clock::now();
  if (modules_.compositor->hasIsolatedMonitors()) {
    if (const auto result = modules_.compositor->latestMonitors()) {
      lastProgramFrame_.participantSharedTextures = result->sources;
      lastProgramFrame_.multiviewSharedTexture = result->multiview;
      lastProgramFrame_.multiviewTiles = result->tiles;
      lastProgramFrame_.multiviewWidth = result->multiview.width;
      lastProgramFrame_.multiviewHeight = result->multiview.height;
      lastProgramFrame_.previewSharedTexture = result->preview;
      lastProgramFrame_.previewWidth = result->preview.width;
      lastProgramFrame_.previewHeight = result->preview.height;
    }
    // Worker pressure is measured by its own mailbox counters. Its GPU/CPU
    // time is not work on this thread and cannot drive Program's shed policy.
    lastMultiviewPassNs_ = lastPreviewPassNs_ = 0;
    markStage(s_stageMultiviewUs, 3);
  } else {
  // Second GPU composite: the whole multiview grid into ONE keyed-mutex shared
  // texture (mirrors the program shared texture). Opt-in â€” only when a layout is
  // set. Reuses the same videoFrames, so Zoom + capture tiles work for free, and
  // stays on the light videoOnly tick (no CPU readback).
  // Render whenever there are sources OR the layout has PGM/PVW cells: an
  // operator with nothing assigned yet must still see the program and preview
  // buses (every hardware multiviewer shows them from power-on). Gating the
  // whole pass on sources left the mac shell with a black box and no P/P.
  const bool multiviewHasProgramPreview = multiviewLayoutMode_ != "grid";
  // The multiviewer is a MONITOR WALL, not the program bus: compositing it on
  // every 60fps tick (it builds the full program AND preview plans, then runs
  // a second GPU pass) pushed coreMutex holds to 20-35ms and starved the RPC
  // queue until commands timed out. ~20fps is indistinguishable on a wall and
  // gives the lock back. The FIRST tick always renders so the buses appear
  // immediately, and a structural change forces one too.
  ++multiviewTickCounter_;
  // Multiview composite cadence. This was every 3rd tick (~19fps on a 57fps
  // render) because an UNOPTIMIZED build made the second GPU pass part of a
  // 27ms lock hold that starved the RPC queue. On the optimized build the whole
  // tick is ~4.6ms under a full 8x1080p60 wall, so the throttle now only costs
  // the operator a choppy monitor wall for no benefit — a production multiviewer
  // is expected to run at full rate. Kept as a named constant so it can be
  // raised again if a slower machine ever needs it.
  constexpr int kMultiviewTickDivisor = 1;
  // T1.4 MONITOR LOAD-SHEDDING. Program `render()` and both monitor passes
  // share this thread and one D3D immediate context, so a monitor pass that
  // overruns takes its time straight out of Program (measured, unmitigated: a
  // sustained 25ms Preview stall cost Program ~36% of its frames, 121 -> 77 per
  // 2s — MonitorRenderFaultInjectionTest).
  // `kMultiviewTickDivisor` stays the HEALTHY cadence; the policy multiplies
  // it by 1/2/3 when the tick cannot fit the Program frame budget, and the
  // SAME divisor applies to the preview pass below. Program always renders.
  // The two passes run on different phases of the cycle (multiview on 0,
  // preview on 1) so a shed cycle spreads the monitor cost over its ticks
  // instead of stacking both passes on one. Structural changes and the first
  // tick still render immediately (the *StructureEmitted_ gates).
  const auto monitorDivisor = static_cast<std::uint64_t>(kMultiviewTickDivisor * monitorShed_.divisor());
  const bool multiviewActive = !multiviewSources_.empty() || multiviewHasProgramPreview;
  const bool multiviewDue = !multiviewStructureEmitted_ ||
                            (multiviewTickCounter_ % monitorDivisor) == 0;
  if (multiviewActive && multiviewDue) {
    MonitorDetailTimer multiviewTimer;
    auto multiviewPlan = buildMultiviewRenderPlan(videoFrames);
    multiviewPlan.skipCpuReadback = true;
    multiviewTimer.lap(MonitorDetail::MvPlan);
    lastProgramFrame_.multiviewSharedTexture = modules_.compositor->renderMultiview(multiviewPlan, videoFrames);
    multiviewTimer.lap(MonitorDetail::MvRender);
    lastProgramFrame_.multiviewWidth = multiviewPlan.width;
    lastProgramFrame_.multiviewHeight = multiviewPlan.height;
    static bool loggedMultiview = false;
    if (!loggedMultiview) {
      loggedMultiview = true;
      ::corevideo::core::nativeLogf("[multiview] composite: sources=%zu layers=%zu handle='%s' %dx%d\n",
                   multiviewSources_.size(), multiviewPlan.layers.size(),
                   lastProgramFrame_.multiviewSharedTexture.sharedHandleHex.c_str(),
                   multiviewPlan.width, multiviewPlan.height);
    }
    // Per-tile rects (geometry + role + tally + label) for the active layout mode.
    // buildMultiviewTiles derives the same cell geometry buildMultiviewRenderPlan
    // placed its layers into, plus the PGM/PVW cells for the pgmPvw modes.
    multiviewTimer.restart();
    const std::string activeSpeakerId = tallySpeakerId();
    lastProgramFrame_.multiviewTiles = buildMultiviewTiles(activeSpeakerId);
    multiviewTimer.lap(MonitorDetail::MvTiles);
    // Cache for the throttled ticks below.
    lastMultiviewTexture_ = lastProgramFrame_.multiviewSharedTexture;
    lastMultiviewTiles_ = lastProgramFrame_.multiviewTiles;
    lastMultiviewWidth_ = lastProgramFrame_.multiviewWidth;
    lastMultiviewHeight_ = lastProgramFrame_.multiviewHeight;
    // A compositor that exports no multiview handle never sets
    // multiviewStructureEmitted_, so `multiviewDue` forces this pass EVERY tick:
    // the shed cannot touch it. Its cost is not sheddable and must not drive the
    // decision (it would pin the divisor up while shedding nothing).
    const bool multiviewSheddable = !lastMultiviewTexture_.sharedHandleHex.empty() ||
                                    lastMultiviewTexture_.iosurfaceId != 0;
    lastMultiviewPassNs_ = multiviewSheddable
        ? std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - monitorStartTp).count()
        : 0;
  } else if (lastMultiviewTexture_.iosurfaceId != 0 ||
             !lastMultiviewTexture_.sharedHandleHex.empty()) {
    // Throttled tick: the program frame is rebuilt every tick, so without this
    // the multiview texture and tiles read EMPTY on 2 of every 3 ticks. A
    // consumer sampling the snapshot then saw no wall at all (a fresh shell
    // connecting to a running core got a permanently black multiviewer, since
    // the EVENT only fires on structural change). The composite is throttled;
    // its published identity must not be.
    lastProgramFrame_.multiviewSharedTexture = lastMultiviewTexture_;
    lastProgramFrame_.multiviewTiles = lastMultiviewTiles_;
    lastProgramFrame_.multiviewWidth = lastMultiviewWidth_;
    lastProgramFrame_.multiviewHeight = lastMultiviewHeight_;
  }
  if (!multiviewActive) {
    lastMultiviewPassNs_ = 0;
  }
  markStage(s_stageMultiviewUs, 3);
  // Third GPU composite: the PREVIEW scene into its OWN keyed-mutex shared texture
  // (mirrors the program shared texture). Opt-in â€” only for a genuinely multi-layer
  // preview scene (a single passthrough source stays on the cheap WinUI single-source
  // path). Reuses the same videoFrames, stays on the light videoOnly tick (no CPU
  // readback), and never touches the audio/output lock.
  const bool previewActive = hasPreviewScene();
  modules_.compositor->beginPreviewTick(previewActive, previewSceneRevision_);
  const bool previewCached = lastPreviewTexture_.iosurfaceId != 0 ||
                             !lastPreviewTexture_.sharedHandleHex.empty();
  // Phase 1 of the shed cycle (see the multiview block). At divisor 1 this is
  // `% 1 == 0`, i.e. every tick — the pre-T1.4 behaviour exactly. Nothing
  // cached yet (first composite, or a compositor that exports no handle) also
  // forces the pass, so a shed can never strand the preview on nothing.
  const bool previewDue = !previewStructureEmitted_ || !previewCached ||
                          (multiviewTickCounter_ % monitorDivisor) == (1u % monitorDivisor);
  if (previewActive && previewDue) {
    const auto previewStartTp = std::chrono::steady_clock::now();
    MonitorDetailTimer previewTimer;
    auto previewPlan = buildPreviewCompositorRenderPlan(videoFrames);
    lastPreviewPlanLayerCount_ = static_cast<int>(previewPlan.layers.size());
    renderedPreviewSources_.publish(previewPlan);
    // Read-only: use find(), never forWall() — a preview scene with no wall
    // has an empty layerId, and forWall("") would insert a phantom map node
    // (allocate + free) under coreMutex on every such render tick.
    if (const auto* wall = tilesWallSources_.find(previewTilesLayer_.layerId)) {
      wall->applyLatest(previewPlan, previewTilesLayer_.layerId);
    }
    previewPlacement_.publish(previewPlan);
    previewPlan.skipCpuReadback = true;
    previewTimer.lap(MonitorDetail::PvPlan);
    lastProgramFrame_.previewSharedTexture = modules_.compositor->renderPreview(previewPlan, videoFrames);
    previewTimer.lap(MonitorDetail::PvRender);
    lastProgramFrame_.previewWidth = previewPlan.width;
    lastProgramFrame_.previewHeight = previewPlan.height;
    static bool loggedPreview = false;
    if (!loggedPreview) {
      loggedPreview = true;
      ::corevideo::core::nativeLogf("[preview] composite: routes=%d layers=%zu handle='%s' %dx%d\n",
                   previewRouteCount_, previewPlan.layers.size(),
                   lastProgramFrame_.previewSharedTexture.sharedHandleHex.c_str(),
                   previewPlan.width, previewPlan.height);
    }
    // Cache for the shed ticks below.
    lastPreviewTexture_ = lastProgramFrame_.previewSharedTexture;
    lastPreviewWidth_ = lastProgramFrame_.previewWidth;
    lastPreviewHeight_ = lastProgramFrame_.previewHeight;
    // Same rule as multiview: with no exported handle `!previewCached` forces
    // the pass on every tick, so it is not sheddable and its cost must not feed
    // the decision.
    const bool previewSheddable = !lastPreviewTexture_.sharedHandleHex.empty() ||
                                  lastPreviewTexture_.iosurfaceId != 0;
    lastPreviewPassNs_ = previewSheddable
        ? std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - previewStartTp).count()
        : 0;
  } else if (previewActive) {
    // Shed tick: the composite is skipped, its published identity is not —
    // exactly the multiview rule above. Without this the preview handle reads
    // EMPTY on every skipped tick, and a consumer sampling the snapshot (or a
    // fresh shell connecting mid-shed) loses the preview monitor.
    lastProgramFrame_.previewSharedTexture = lastPreviewTexture_;
    lastProgramFrame_.previewWidth = lastPreviewWidth_;
    lastProgramFrame_.previewHeight = lastPreviewHeight_;
  } else {
    renderedPreviewSources_.invalidate();
    previewPlacement_.invalidate();
    lastPreviewPassNs_ = 0;
    lastPreviewTexture_ = {};
    lastPreviewWidth_ = 0;
    lastPreviewHeight_ = 0;
    if (lastProgramFrame_.previewSharedTexture.width != 0) {
      // Preview scene retired / became single-source: clear the handle so the WinUI
      // falls back to the single-source preview path and the event re-emits on return.
      lastProgramFrame_.previewSharedTexture = {};
      lastProgramFrame_.previewWidth = 0;
      lastProgramFrame_.previewHeight = 0;
      previewStructureEmitted_ = false;
    }
  }
  // Fourth pass (Sources Phase 2, S6): the SOURCE SHEET, only while the Sources tab holds
  // the 3 s demand lease and the wall has a source. Every 4th monitor cycle on its own phase
  // (2) so it never stacks on the multiview (0) or Preview (1) pass; the first one renders at
  // once. The Metal pass does not wait for the GPU. Its CPU time joins the shed cost as a
  // quarter (it runs on one tick in four). With demand off there is no target and no pass.
  const bool sheetActive = sourcePreviewDemand_.active() && !multiviewSources_.empty();
  if (sheetActive) {
    const auto sheetDivisor = monitorDivisor * 4;
    const bool sheetDue = !sourceSheet_.active || (multiviewTickCounter_ % sheetDivisor) == (2u % sheetDivisor);
    if (sheetDue) {
      const auto sheetStartTp = std::chrono::steady_clock::now();
      MonitorDetailTimer sheetTimer;
      auto sheetPlan = buildSourceSheetPlan(videoFrames);
      const auto texture = modules_.compositor->renderSourceSheet(sheetPlan, videoFrames);
      sourceSheet_.active = true;
      sourceSheet_.texture = texture;
      sourceSheet_.cells = sourceSheetCells(sheetPlan, videoFrames);
      sheetTimer.lap(MonitorDetail::Sheet);
      const bool exported = texture.iosurfaceId != 0 || !texture.sharedHandleHex.empty();
      lastSourceSheetPassNs_ = exported
          ? std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - sheetStartTp).count()
          : 0;
    }
  } else if (sourceSheet_.active) {
    sourceSheet_ = {};
    lastSourceSheetPassNs_ = 0;
  }
  }
  const auto monitorEndTp = std::chrono::steady_clock::now();
  markStage(s_stagePreviewUs, 4);
  markTickPhase(TickPhase::Monitors);
  if (collectStageDiagnostics && ++s_stageTicks >= 120) {
    const auto buffer = modules_.compositor->programBufferDiagnostics();
    if (buffer.activeFrames > 0 || buffer.status == "failed") {
      ::corevideo::core::nativeVerboseLogf("[program-buffer] status=%s depth=%d occupancy=%d produced=%llu delivered=%llu underruns=%llu overflows=%llu gpuNotReady=%llu deadlineMisses=%llu displayUnconsumed=%llu displayBusy=%llu outputSequenceGaps=%llu presentationVerified=0 destinationCompletionVerified=0\n",
          buffer.status.c_str(), buffer.activeFrames, buffer.occupancy,
          static_cast<unsigned long long>(buffer.produced), static_cast<unsigned long long>(buffer.delivered),
          static_cast<unsigned long long>(buffer.underruns), static_cast<unsigned long long>(buffer.overflows),
          static_cast<unsigned long long>(buffer.gpuNotReady), static_cast<unsigned long long>(buffer.deadlineMisses),
          static_cast<unsigned long long>(buffer.displayUnconsumed), static_cast<unsigned long long>(buffer.displayBusy),
          static_cast<unsigned long long>(bufferedOutputSequenceGaps_.load()));
    }
    // Delta the cumulative compositor upload counters so the line reads as
    // "uploads in the last ~2s window".
    static modules::CompositorSourceTexStats s_lastTexStats;
    const auto texStats = modules_.compositor->sourceTexStats();
    // Task 9: GPU time + per-pass uploads, "" unless the compositor reports them (Metal).
    char passStatsSuffix[160];
    formatCompositorPassStatsSuffix(passStatsSuffix, sizeof(passStatsSuffix), texStats, s_lastTexStats);
    // s_stageIngestUs now holds only the ingest TAIL (still-media + ISO snapshot);
    // the tap/poll/merge sub-marks consumed the rest, so report their sum as the
    // stage total and break it out beside it.
    const int64_t ingestTotalUs =
        s_stageIngestUs + s_subFetchUs + s_subStoreUs + s_subTapUs + s_subPollUs + s_subMergeUs;
    ::corevideo::core::nativeVerboseLogf("[render] stages avg-ms ingest=%.2f (fetch=%.2f store=%.2f rel=%.2f poll=%.2f merge=%.2f) "
                 "plan=%.2f program=%.2f multiview=%.2f preview=%.2f emit=%.2f"
                 "  source-tex uploads=%lld hits=%lld creates=%lld scratch=%lld zerocopy=%lld%s\n",
                 ingestTotalUs / (s_stageTicks * 1000.0),
                 s_subFetchUs / (s_stageTicks * 1000.0), s_subStoreUs / (s_stageTicks * 1000.0),
                 s_subTapUs / (s_stageTicks * 1000.0), s_subPollUs / (s_stageTicks * 1000.0),
                 s_subMergeUs / (s_stageTicks * 1000.0), s_stagePlanUs / (s_stageTicks * 1000.0),
                 s_stageProgramUs / (s_stageTicks * 1000.0), s_stageMultiviewUs / (s_stageTicks * 1000.0),
                 s_stagePreviewUs / (s_stageTicks * 1000.0),
                 s_stageEmitUs / (s_stageTicks * 1000.0),
                 static_cast<long long>(texStats.cachedUploads - s_lastTexStats.cachedUploads),
                 static_cast<long long>(texStats.cacheHits - s_lastTexStats.cacheHits),
                 static_cast<long long>(texStats.textureCreates - s_lastTexStats.textureCreates),
                 static_cast<long long>(texStats.scratchUploads - s_lastTexStats.scratchUploads),
                 static_cast<long long>(texStats.zeroCopyBinds - s_lastTexStats.zeroCopyBinds),
                 passStatsSuffix);
    s_lastTexStats = texStats;
    s_stageIngestUs = s_stagePlanUs = s_stageProgramUs = s_stageMultiviewUs = s_stagePreviewUs = 0;
    s_stageEmitUs = 0;
    s_subFetchUs = s_subStoreUs = s_subTapUs = s_subPollUs = s_subMergeUs = 0;
    s_stageTicks = 0;
  }
  // Throttle the base64 preview/shared-texture events to ~10fps. They are only a
  // UI thumbnail, but at full render rate (~60fps) the base64 BGRA payloads
  // saturate stdout and starve RPC command responses (host then times out and
  // the channel looks dead). Recording/streaming still use the full-rate frame.
  {
    const auto nowTp = std::chrono::steady_clock::now();
    // The shared-texture handle is tiny (a handle + dimensions) â€” emit it on every
    // render so the GPU program present runs at the full render rate (~60fps).
    enqueueProgramSharedTextureEvent();
    // Per-participant GPU textures for the legacy multiview tiles (tiny handles).
    enqueueParticipantSharedTextureEvents();
    // The multiview shared-texture event is emitted only on structural change
    // (and once at cold start), so this is safe to call every render.
    enqueueMultiviewSharedTextureEvent();
    // The preview shared-texture event is likewise emitted only on structural
    // change (handle/dims) â€” the live pixels flow through the keyed-mutex texture.
    enqueuePreviewSharedTextureEvent();
    // Studio key preview: announced once per exporter, only while leased.
    enqueueGraphicsKeyPreviewSharedTextureEvent();
    // Queue only an already-produced small preview. Software compositors also
    // produce it on display ticks; GPU display ticks need no new readback.
    if (!lastProgramFrame_.preview.bgra.empty() &&
        nowTp - lastFrameEventEmit_ >= std::chrono::milliseconds(33)) {
      enqueueProgramFramePreviewEvent();
      lastFrameEventEmit_ = nowTp;
    }
    markStage(s_stageEmitUs, 5);
  }
  // T1.4: feed the monitor load-shedding policy. Display ticks only — they are
  // the paced 60Hz production timeline the budget describes. A synthetic full
  // tick (a direct caller with no render worker) carries CPU readback and audio
  // work that is not render cost, and would only make ordinary unit tests
  // timing-dependent. A few integer ops under the lock we already hold; the log
  // line is per STATE CHANGE, never per tick.
  if (videoOnly) {
    const auto tickEndTp = std::chrono::steady_clock::now();
    MonitorShedObservation shedObservation;
    shedObservation.budgetNs = 1'000'000'000LL / std::max(1, outputFps_);
    shedObservation.programCostNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(tickEndTp - tickStartTp).count() -
        std::chrono::duration_cast<std::chrono::nanoseconds>(monitorEndTp - monitorStartTp).count();
    shedObservation.monitorCycleCostNs = lastMultiviewPassNs_ + lastPreviewPassNs_ + lastSourceSheetPassNs_ / 4;
    const auto transition = monitorShed_.observe(shedObservation);
    if (transition != MonitorShedTransition::None) {
      // Grading Phase 2 (P4): optional analysis (Metal grade previews) slows by the same divisor.
      modules_.compositor->setMonitorShedDivisor(monitorShed_.divisor());
      ::corevideo::core::nativeLogf(
          "[monitor-shed] %s divisor=%d level=%d reason=%s programMs=%.2f monitorCycleMs=%.2f "
          "budgetMs=%.2f entered=%lld shedTicks=%lld\n",
          MonitorShedPolicy::transitionName(transition), monitorShed_.divisor(), monitorShed_.level(),
          monitorShed_.lastReason(), shedObservation.programCostNs / 1e6,
          shedObservation.monitorCycleCostNs / 1e6, shedObservation.budgetNs / 1e6,
          static_cast<long long>(monitorShed_.enteredCount()),
          static_cast<long long>(monitorShed_.shedTicks()));
    }
  }
  if (collectStageDiagnostics) {
    static std::array<int64_t, 6> peakStages{};
    static int64_t peakUs = 0;
    static int windowTicks = 0;
    int64_t totalUs = 0;
    for (const auto stageUs : tickStages) totalUs += stageUs;
    if (totalUs > peakUs) { peakUs = totalUs; peakStages = tickStages; }
    if (++windowTicks >= 120) {
      ::corevideo::core::nativeVerboseLogf("[render] slowest-tick total=%.2fms ingest=%.2f plan=%.2f program=%.2f multiview=%.2f preview=%.2f emit=%.2f (120 ticks; excludes lock wait)\n",
          peakUs / 1000.0, peakStages[0] / 1000.0, peakStages[1] / 1000.0,
          peakStages[2] / 1000.0, peakStages[3] / 1000.0, peakStages[4] / 1000.0, peakStages[5] / 1000.0);
      peakUs = 0;
      windowTicks = 0;
    }
  }
  // The audio/output half (mixer->mix, routed-bus matrix + insert chains,
  // monitorOutput->render, BS.1770 loudness, encoder->submit/submitAudio,
  // outputSender->sync, recording mux) runs on the dedicated worker thread via
  // renderAudioOutputTick when audioWorkerActive_ (the live server). It is then a
  // no-op here so the render/command threads never run it under coreMutex. Direct
  // callers (unit tests) keep it synchronous + single-threaded so applyCommands /
  // applyCommand still publish audio/output results into the returned snapshot.
  if (!videoOnly && !audioWorkerActive_) {
    // Single-threaded test/sync path: already under coreMutex and nothing else
    // is running, so there is no contention to avoid — poll inline.
    auto work = gatherAudioOutputWork(pollZoomAudioUnlocked(), readZoomRosterIdsUnlocked());
    const auto results = runAudioOutputWork(work);
    publishAudioOutputResults(results);
  }
  // Both rendered-source instances are final for this tick (Program from the
  // delivered frame, Preview from the plan built for it, isolated or not).
  stageProgramTallyFactIfMoved();
  markTickPhase(TickPhase::Emit);
}

void MediaCore::captureAudioObservation(AudioOutputObservation& observation, const AudioOutputResults* results) const {
  observation.busTaps.clear();
  const auto& buses = results ? results->routedBusPcm : routedBusPcm_;
  for (const auto& [id, pcm] : buses) {
    // rmon is a monitor feed, not a routed bus: it must not count as routed
    // PCM in the snapshot's bus taps (the "no routed PCM" diagnostic).
    if (id == kRemoteMonitorBusId) continue;
    observation.busTaps.push_back({id, pcm.size(), modules::computeSamplePeakDbfs(pcm.data(), pcm.size()),
        modules::computeRmsDbfs(pcm.data(), pcm.size())});
  }
  observation.encoder = modules_.encoder->session();
  observation.sender = modules_.outputSender->session();
  observation.mixer = modules_.mixer->session();
  observation.monitorSampleRate = modules_.mixer->monitorBusSampleRate();
  observation.monitorChannels = modules_.mixer->monitorBusChannels();
  observation.momentaryLufs = programLufsMomentary_;
  observation.shortTermLufs = programLufsShortTerm_;
  observation.integratedLufs = programLufsIntegrated_;
  observation.truePeakDbfs = programTruePeakDbfs_;
  observation.windowMs = static_cast<int>(programIntegratedMeter_.windowSamples() * 1000 / programIntegratedMeter_.sampleRateHz());
  observation.fallbackMonitorFrames = static_cast<int>(modules_.mixer->monitorBusPcm().size() /
      static_cast<size_t>(std::max(1, modules_.mixer->monitorBusChannels())));
}

void MediaCore::captureObservationMemory(AudioOutputObservation& observation) const {
  const auto current = audioObservations_.acquire();
  if (current.payload) {
    observation.memory = current.payload->value.memory;
    observation.memoryLevel = current.payload->value.memoryLevel;
    observation.memorySampledAtNs = current.payload->value.memorySampledAtNs;
  }
  const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (observation.memorySampledAtNs != 0 && nowNs - observation.memorySampledAtNs < 1'000'000'000) return;
  const auto previous = observation.memoryLevel;
  observation.memory = sampleSystemMemory();
  observation.memoryLevel = classifySystemMemory(observation.memory, previous);
  observation.memorySampledAtNs = nowNs;
  if (observation.memoryLevel != previous && !(previous == SystemMemoryLevel::Unknown && observation.memoryLevel == SystemMemoryLevel::Ok)) {
    nativeLogf("[system-memory] %s: %llu MB of %llu MB committable memory remains\n",
        systemMemoryLevelName(observation.memoryLevel),
        static_cast<unsigned long long>(observation.memory.commitAvailableBytes / (1024 * 1024)),
        static_cast<unsigned long long>(observation.memory.commitLimitBytes / (1024 * 1024)));
  }
}

AudioObservationStore::View MediaCore::audioObservation() const {
  if (!audioWorkerActive_) {
    // Explicit single-owner mode, before live threads exist. Never used to
    // repair a missing or stale observation in a running server.
    audioObservations_.publish(appliedControlRevision_, [&](auto& observation) {
      captureObservationMemory(observation);
      captureAudioObservation(observation);
      return audioObservationBytes(observation);
    });
  }
  return audioObservations_.acquire();
}

void MediaCore::enableAudioOutputWorker() {
  if (audioWorkerActive_) return;
  if (modules_.monitorOutput && !dynamic_cast<modules::AsyncAudioMonitorOutput*>(modules_.monitorOutput.get())) {
    asyncMonitorAcceptedBaseline_ = audioMonitorFramesPlayed_;
    modules_.monitorOutput = std::make_unique<modules::AsyncAudioMonitorOutput>(std::move(modules_.monitorOutput));
    if (audioMonitorEnabled_)
      modules_.monitorOutput->start(audioMonitorDeviceId_, modules_.mixer->monitorBusSampleRate(), modules_.mixer->monitorBusChannels());
  }
  // Latch before the first worker renders. Engine/capture toggles do not change
  // this; a new native process is required to apply a different buffer depth.
  const auto* configured = std::getenv("COREVIDEO_PROGRAM_BUFFER_FRAMES");
  const int frames = configured && std::string_view(configured) == "2" ? 2 : 3;
  modules_.compositor->configureProgramBuffer(frames);
  modules_.compositor->prepareProgramBuffer(outputWidth_, outputHeight_);
  publishProgramOutputConfiguration();
  audioWorkerActive_ = true;
}

// Gather the per-tick audio/output inputs. Caller holds coreMutex (or is the
// single-threaded test path). Polls the audio sources (zoom/engine/capture/media),
// copies the plain-data control state the worker reads, and snapshots the current
// program frame for the encoder/output. Touches only coreMutex-domain state.
// Poll the Zoom sources for audio WITHOUT holding coreMutex.
//
// This used to run inside gatherAudioOutputWork, i.e. under coreMutex — and
// ZoomEngineRuntime::pollCompositorAudioFrames takes the engine's own mutex_,
// which the video ingest thread holds on its 2ms poll. So the audio worker sat
// on the BIG lock waiting for the engine lock: measured worst 8.5ms against a
// sub-ms budget, while every other part of the gather stayed under 0.03ms.
// Averages hid it completely (0.16ms mean).
//
// Both pollers own their own mutexes (RealZoomCaptureSource::mutex_ and
// ZoomEngineRuntime::mutex_) and zoomEngineRuntime_ is created once in the
// constructor and never reset, so calling them unlocked is safe — the same
// reasoning that already lets drainZoomVideoFrameEvents run off the core lock.
std::vector<modules::AudioFrame> MediaCore::pollZoomAudioUnlocked() {
  // Zoom PCM that is not from the engine is produced by sources on the bus
  // and drained under the lock by ingestSourceAudio. Only the engine poll
  // stays here: it takes the engine mutex and must not run under coreMutex.
  std::vector<modules::AudioFrame> audioFrames;
  if (zoomEngineRuntime_ && zoomEngineRuntime_->configured()) {
    // Frame number from the atomic mirror rather than lastProgramFrame_: one
    // render tick of staleness is irrelevant here (this is a synthetic
    // monotonic stamp, not a wall clock, and the worker already runs at 50Hz
    // against a 60Hz render), and reading it under the lock is the very thing
    // being removed.
    const auto frameNumber = lastProgramFrameNumberAtomic_.load(std::memory_order_relaxed);
    auto engineAudioFrames = zoomEngineRuntime_->pollCompositorAudioFrames((frameNumber + 1) * 20);
    if (!engineAudioFrames.empty()) {
      if (avSyncTraceEnabled()) {
        for (const auto& frame : engineAudioFrames) {
          // The fake meeting-audio subscription carries participant id 0;
          // per-guest ISO can carry 101. Only the synthetic full-scale burst
          // qualifies, regardless of which subscribed channel delivered it.
          const bool burst = std::any_of(frame.pcm.begin(), frame.pcm.end(),
                                         [](float sample) { return std::abs(sample) > 0.7f; });
          if (!burst) continue;
          const int64_t now100ns = avSyncQpc100ns();
          if (now100ns - avSyncLastSourceAudioClap100ns_ > 10'000'000) {
            avSyncLastSourceAudioClap100ns_ = now100ns;
            ::corevideo::core::nativeLogf("[av-sync] source-audio qpc100ns=%lld\n",
                                          static_cast<long long>(now100ns));
          }
        }
      }
      audioFrames = std::move(engineAudioFrames);
    }
  }
  // The Zoom feed's meeting B (#1538 phase 2): its mix as source "zoom-feed".
  // The FEED runtime's engine mutex, never the main one's, never coreMutex.
  if (zoomFeed_) {
    const auto frameNumber = lastProgramFrameNumberAtomic_.load(std::memory_order_relaxed);
    if (auto feedFrame = zoomFeed_->pollAudio((frameNumber + 1) * 20)) audioFrames.push_back(std::move(*feedFrame));
  }
  return audioFrames;
}

std::optional<std::unordered_set<std::string>> MediaCore::readZoomRosterIdsUnlocked() {
  if (!zoomEngineRuntime_) return std::nullopt;
  auto ids = zoomEngineRuntime_->rosterIdsIfConfigured();
  if (!ids) return std::nullopt;
  std::unordered_set<std::string> result;
  result.reserve(ids->size());
  for (const auto id : *ids)
    if (id != 0) result.insert(std::to_string(id));
  return result;
}

MediaCore::AudioOutputWorkItem MediaCore::gatherAudioOutputWork(
    std::vector<modules::AudioFrame> prePolledZoomAudio,
    std::optional<std::unordered_set<std::string>> prePolledRosterIds) {
  // #1030 guardrail: this runs under coreMutex on a sub-ms budget. Any engine
  // mutex acquisition in here is counted (EngineMutexGuardrail) and fails
  // MediaCoreCommandTest's gather guardrail test.
  modules::ForbidEngineMutexScope noEngineMutex("audio.gather");
  AudioOutputWorkItem work;
  work.controlRevision = appliedControlRevision_;
  work.valid = true;
  work.outputTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  const auto scheduled100ns = audioTickScheduled100ns_.load(std::memory_order_relaxed);
  work.outputScheduled100ns = scheduled100ns > 0 ? scheduled100ns : work.outputTimestamp100ns;
  work.programBufferFrames = modules_.compositor->programBufferFrames();
  work.frameIntervalMs = static_cast<int64_t>(std::max(1.0, std::round(1000.0 / std::max(1, outputFps_))));
  const auto frameTimestampMs = static_cast<int64_t>(lastProducedFrameNumber_ + 1) * work.frameIntervalMs;

  // Adapter PCM crosses the same source bus before any mixer/output consumer.
  auto audioFrames = core::ingestSourceAudio(*sourceBus_, std::move(prePolledZoomAudio),
      modules_.audioCapture.get(), modules_.captureDevice.get(), mediaTransports_.get(),
      lastCaptureAudioSourceConfigs_, frameTimestampMs,
      work.outputTimestamp100ns, work.outputTimestamp100ns * 100, work.outputScheduled100ns);

  // One contiguous PCM frame per source per tick: multiple 10ms packets drained
  // in one tick must CONCATENATE, not overlap-sum in the bus mixers (spec R3).
  work.audioFrames = modules::coalescePcmAudioFramesBySource(std::move(audioFrames));
  observeZoomGuestAvEpoch();
  work.zoomGuestAvOffsets = zoomGuestAvOffsets_;
  work.zoomGuestAvEpoch = zoomGuestAvEpoch_;
  work.channels = audioChannels_;
  work.routingSends = audioRoutingSends_;
  work.routingSynced = audioRoutingSynced_;
  work.busSends = audioBusSends_;
  work.returns = audioReturns_;
  // The Zoom feed (#1538 phase 2): the return that feeds meeting B never
  // carries B's own sound. Its exclude list gains the "zoom-feed" strip (which
  // also keeps an aux carrying it out); runAudioOutputWork drops a manual
  // crosspoint from it. Atomic and a small-mutex copy: no engine lock here.
  if (zoomFeed_ && zoomFeed_->live()) {
    work.zoomFeedReturnBusId = zoomFeed_->returnBusId();
    work.zoomFeedOutbound = zoomFeed_->outbound();
    for (auto& ret : work.returns) {
      if (ret.busId == work.zoomFeedReturnBusId && !modules::audioReturnExcludes(ret, kZoomFeedSourceId))
        ret.excludeStripIds.push_back(kZoomFeedSourceId);
    }
  }
  for (const auto& [busId, slot] : audioReturnOutputs_) work.returnOutputs.emplace_back(busId, slot.output);
  work.monitorListenBusId = monitorListenBusId_;
  work.monitorPflSourceId = monitorPflSourceId_;
  work.remoteMonitorBusId = remoteMonitorBusId_;
  work.remoteMonitorPflSourceId = remoteMonitorPflSourceId_;
  work.limiterEnabled = audioLimiterEnabled_;
  work.masteringParams = masteringParams_;
  work.audioMonitorEnabled = audioMonitorEnabled_;
  work.monitorIntentRevision = audioMonitorIntentRevision_;
  work.audioMonitorVolume = audioMonitorVolume_;
  // Feedback-guard inputs (spec R6): the resolved endpoints of every ACTIVE
  // loopback capture source, compared in the monitor block against the
  // endpoint the monitor actually opened.
  if (modules_.audioCapture) {
    for (const auto& metric : modules_.audioCapture->metrics()) {
      if (metric.streaming && !metric.endpointId.empty() &&
          metric.audioSourceKind.find("loopback") != std::string::npos) {
        work.loopbackCaptureEndpointIds.push_back(metric.endpointId);
      }
    }
  }
  work.recordingActive = (recordingStatus_ == "recording" || recordingStatus_ == "warning");
  work.recordingIsoParticipantIds = recordingIsoParticipantIds_;
  // #1030: a Zoom ISO participant who left the meeting must stop being
  // silence-filled. Writing silence to a stem whose video had stopped grew the
  // file forever and wedged its Media Foundation writer. The roster is the
  // departure signal (the same one the shell logs as roster-drop). It was read
  // by the caller BEFORE coreMutex; nothing here touches the engine mutex.
  if (work.recordingActive && !recordingIsoParticipantIds_.empty()) {
    std::vector<std::string> selected;
    selected.reserve(recordingIsoParticipantIds_.size());
    for (const auto& id : recordingIsoParticipantIds_) selected.push_back(normalizeIsoSourceId(id));
    work.departedIsoSourceIds = isoDepartureTracker_.observe(selected, prePolledRosterIds);
  } else { isoDepartureTracker_.clear(); }
  // ISO-1: pick the selected sources' latest frames (snapshotted under coreMutex
  // above in the render gather) into the work item — zero-copy shared_ptr refs.
  // ONLY for the direct/test path. When a video tick is running it owns the ISO
  // submit (renderVideoOutputTick, beside Program) from pendingIsoVideoSources_,
  // and gathering here as well would both waste coreMutex hold time and risk a
  // double submission that the sink's (sourceId, frameId) dedup would silently
  // absorb. The two producers are mutually exclusive on this one flag, exactly
  // as the Program submit is.
  if (!videoOutputTickRunning_.load(std::memory_order_acquire) && work.recordingActive &&
      !recordingIsoParticipantIds_.empty()) {
    work.isoSources = isoVideoIngress_.latest(recordingIsoParticipantIds_);
  }
  work.outputDestinations = outputDestinations_;
  work.outputDestinationSettings = outputDestinationSettings_;
  work.programFrame = lastProgramFrame_;
  markOutputThumbnailForTrial(work.programFrame);
  work.tickId = ++audioOutputTickId_;
  return work;
}

// Run the heavy/blocking audio + output DSP/IO. Caller holds audioOutputMutex_ (or is
// the single-threaded test path). Touches only audioOutputMutex_-domain modules
// (mixer / monitorOutput / encoder / outputSender) + the BS.1770 loudness members,
// never coreMutex-domain published members â€” all results go into the returned struct.
MediaCore::AudioOutputResults MediaCore::runAudioOutputWork(AudioOutputWorkItem& work) {
  AudioOutputResults results;
  if (!work.valid) {
    return results;
  }
  results.valid = true;
  results.recordingActive = work.recordingActive;

  // Spec 4.2: absorb capture-vs-tick phase jitter so every downstream block
  // (buses, monitor, encoder) is exactly one tick of samples per source -
  // variable 480/960 blocks were audible as raw-path distortion.
  modules::steadyAudioFrameFeed(work.audioFrames, audioFeedStates_);

  // AUDIO LOSS IS EVIDENCE, NOT A LOG LINE (rule 4). steadyAudioFrameFeed sheds
  // at the per-source FIFO cap when this worker under-ticks; those interleaved
  // samples are permanently gone from the recording mux, the stream and the
  // monitor. Fold the per-source deltas into one cumulative session counter so
  // `sessionState().realtimeEvidence.audio.audioLostSamples` can be differenced across a
  // qualification interval. Delta-based, so the total is monotonic even if a
  // source state is ever pruned and recreated; it counts PERMANENT loss only,
  // never transient FIFO occupancy. audioFeedStates_ is audioOutputMutex_-owned,
  // so this runs on the worker that owns it and publishes through an atomic.
  int64_t shedDelta = 0;
  for (auto& [sourceId, state] : audioFeedStates_) {
    (void)sourceId;
    if (state.shedSamples > state.shedSamplesPublished) {
      shedDelta += static_cast<int64_t>(state.shedSamples - state.shedSamplesPublished);
      state.shedSamplesPublished = state.shedSamples;
    }
  }
  if (shedDelta > 0) {
    audioWorkerLostSamples_.fetch_add(shedDelta, std::memory_order_relaxed);
  }

  // Canonical bus rate for every source BEFORE any mixing (Zoom-source buzz:
  // 32k PCM summed raw into the 48k bus = wrong speed + per-tick shortfall).
  {
    const int busRate = modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000;
    for (auto& frame : work.audioFrames) {
      if (!frame.pcm.empty() && frame.channels > 0 && frame.sampleRate > 0 && frame.sampleRate != busRate) {
        modules::resampleLinearTo(frame.pcm, frame.channels, frame.sampleRate, busRate,
                                  audioResampleStates_[frame.participantId]);
        frame.sampleRate = busRate;
        frame.sampleCount = static_cast<int>(frame.pcm.size() / static_cast<size_t>(frame.channels));
      }
    }
  }

  // Source-specific PCM trim precedes every consumer, including the raw ISO
  // tap below. Its history belongs to the audio worker and resets by epoch.
  zoomGuestAvAudio_.observeEpoch(work.zoomGuestAvEpoch);
  zoomGuestAvAudio_.apply(work.audioFrames, work.zoomGuestAvOffsets);

  // DEBUG TAP (env-gated): dump the mic PCM entering the mix and the MON bus
  // leaving it as raw float32 - the decisive click-hunt instrument. Set
  // COREVIDEO_AUDIO_DEBUG_DIR to enable; files append per process run.
  // Tap files stay OPEN across ticks: per-tick fopen/fclose x many files cost
  // ~13ms/tick on the audio worker (soak run 16: work=17ms, 42/50 ticks) -
  // the Heisenberg lesson, structural edition. Diagnostic-only; OS closes at
  // process exit.
  static const auto debugTapFile = [](const std::string& path) -> FILE* {
    static std::map<std::string, FILE*> files;
    auto it = files.find(path);
    if (it == files.end()) {
      it = files.emplace(path, std::fopen(path.c_str(), "ab")).first;
    }
    return it->second;
  };
  static const char* debugDir = std::getenv("COREVIDEO_AUDIO_DEBUG_DIR");
  if (debugDir != nullptr) {
    for (const auto& frame : work.audioFrames) {
      if (!frame.pcm.empty()) {
        const std::string path = std::string(debugDir) + "/tap-in-" + frame.participantId + ".f32";
        if (FILE* file = debugTapFile(path)) {
          std::fwrite(frame.pcm.data(), sizeof(float), frame.pcm.size(), file);
        }
      }
    }
  }

  const bool verboseDiagnostics = ::corevideo::core::nativeVerboseLoggingEnabled();
  const auto tMix0 = verboseDiagnostics ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
  results.mixedFrameCount = modules_.mixer->mix(work.audioFrames);
  const auto mixMs = verboseDiagnostics
      ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tMix0).count()
      : 0LL;
  if (verboseDiagnostics && mixMs >= 30) ::corevideo::core::nativeVerboseLogf("[audio] mixer->mix %lldms (%zu frames)\n", static_cast<long long>(mixMs), work.audioFrames.size());

  // A3 (latency compensation, owner decision: COMPENSATE): the active
  // plugin's reported latency, valid only while the host is genuinely
  // processing. Channel-level alignment delays every source WITHOUT a
  // host-handled insert by this amount so a plugin-hosting sibling channel is
  // not late against the rest of its bus. Cross-BUS alignment needs per-path
  // latency attribution the single-slot telemetry cannot express yet — the
  // honest scope note lives in docs/master-vst-round2-spec.md §A3.
  // COREVIDEO_VST_LATENCY_ALIGN=0 disables the delay wiring (telemetry stays).
  static const bool vstLatencyAlignEnabled = [] {
    const char* flag = std::getenv("COREVIDEO_VST_LATENCY_ALIGN");
    return flag == nullptr || flag[0] != '0';
  }();
  uint32_t vstActiveLatencySamples = 0;
  bool anyChannelVstInsert = false;
  bool anyBusVstInsert = false;
  {
    for (const auto& channel : work.channels) {
      for (const auto& insert : channel.pluginInserts) {
        if (isHostHandledInsertName(insert)) {
          anyChannelVstInsert = true;
          break;
        }
      }
      if (anyChannelVstInsert) break;
    }
    for (const auto& send : work.routingSends) {
      for (const auto& insert : send.busPluginInserts) {
        if (isHostHandledInsertName(insert)) {
          anyBusVstInsert = true;
          break;
        }
      }
      if (anyBusVstInsert) break;
    }
    if ((anyChannelVstInsert || anyBusVstInsert) && pluginHostClient_.ready() &&
        pluginHostClient_.statusCode() == corevideo::pluginhost::kHostStatusPluginActive) {
      vstActiveLatencySamples = pluginHostClient_.latencySamples();
    }
  }

  // Pre-fader listen and the fast strip meters read each routed source's
  // PRE-STRIP signal: the PCM below, after the bus-rate resample, the guest
  // A/V sync trim and the "media" pre-sum, before the channel strip (fader,
  // pan, mute, solo, inserts). Pointers only; nothing here feeds a bus.
  struct PreStripTap {
    const std::string* sourceId = nullptr;
    const std::vector<float>* pcm = nullptr;
    int channels = 0;
    // The channel strip this source is mixed through, resolved exactly as
    // addRoutedSource resolves it (exact id, then the alias: a media clip ->
    // "media"); null = no strip. Meters and PFL key on it.
    const std::string* stripId = nullptr;
  };
  std::vector<PreStripTap> preStripTaps;
  preStripTaps.reserve(work.audioFrames.size() + 1);
  // Each strip's POST-fader output (what it contributes to the buses), moved
  // out of mixRoutedBuses after the sends were summed: the strip meters.
  std::map<std::string, std::vector<float>> postFaderStrips;

  // Routed-bus matrix mix over the real PCM into a LOCAL bus map (published later).
  {
    std::vector<modules::RoutedAudioSource> routedSources;
    routedSources.reserve(work.audioFrames.size() + 1);
    // T1.6 (core/AudioControlSourcePolicy.h): linear scans, no per-tick sets —
    // the channel and send lists are a console's worth of rows.
    const auto findStrip = [&work](std::string_view id) -> const ParticipantAudioChannelInput* {
      for (const auto& channel : work.channels) {
        if (channel.participantId == id) {
          return &channel;
        }
      }
      return nullptr;
    };
    // The strip a source is mixed through: addRoutedSource's exact-then-alias rule.
    const auto stripIdFor = [&](const std::string& sourceId) -> const std::string* {
      const ParticipantAudioChannelInput* strip = findStrip(sourceId);
      if (strip == nullptr) {
        const std::string_view controlId = audioControlSourceIdFor(sourceId);
        if (controlId != sourceId) strip = findStrip(controlId);
      }
      return strip != nullptr ? &strip->participantId : nullptr;
    };
    const auto hasSendFor = [&work](std::string_view id) {
      for (const auto& send : work.routingSends) {
        if (send.sourceId == id) {
          return true;
        }
      }
      return false;
    };
    // Builds one routed source through its strip (exact first, then the alias
    // strip) and the FADER LAW. `sourceId` names the source on the buses.
    const auto addRoutedSource = [&](const std::string& sourceId, const std::vector<float>* pcm, int channels) {
      modules::RoutedAudioSource source;
      source.sourceId = sourceId;
      source.pcm = pcm;
      source.channels = channels;
      const ParticipantAudioChannelInput* strip = findStrip(sourceId);
      if (strip == nullptr) {
        const std::string_view controlId = audioControlSourceIdFor(sourceId);
        if (controlId != sourceId) {
          strip = findStrip(controlId);
        }
      }
      const bool hasStrip = strip != nullptr;
      if (hasStrip) {
        const auto& channel = *strip;
        source.muted = channel.muted;
        source.solo = channel.solo;
        source.pan = channel.pan;
        source.gainLinear = modules::dbfsToLinear(channel.hasManualGain ? channel.manualGainDb : 0.0);
        // Spec 4.4: the strip's insert chain + noise suppression now PROCESS
        // (previously stored/exported only). Pointer into work.channels,
        // which outlives the mix call.
        source.inserts = &channel.pluginInserts;
        source.insertSettings = &channel.insertSettings;  // C5b params
        // C7c continuity, keyed by the routed source id (the "media" pre-sum
        // owns ONE state; per-asset entries never accumulate).
        source.dspState = &channelDspStates_[sourceId];
        if (debugDir != nullptr) {
          ::corevideo::core::nativeVerboseLogf("[dsp] %s state=%p env=%.5f gain=%.5f hold=%zu\n",
                       sourceId.c_str(), static_cast<void*>(source.dspState),
                       source.dspState->gateEnvelope, source.dspState->gateGain,
                       source.dspState->gateHoldRemaining);
        }
        source.noiseSuppression = channel.noiseSuppression;
        source.sampleRate = modules_.mixer->monitorBusSampleRate();
        // A3: sources whose own chain hosts the plugin already carry its
        // latency; every OTHER source gets the compensating delay.
        if (vstLatencyAlignEnabled && anyChannelVstInsert && vstActiveLatencySamples > 0) {
          bool hostsPlugin = false;
          for (const auto& insert : channel.pluginInserts) {
            if (isHostHandledInsertName(insert)) {
              hostsPlugin = true;
              break;
            }
          }
          source.alignDelayFrames = hostsPlugin ? 0 : vstActiveLatencySamples;
        }
      }
      // THE FADER LAW (owner rule, 2026-08-09): no audio source reaches ANY bus
      // without a fader. A routed source with no channel strip used to sum into
      // master unmuted at unity — which is why "mute everything" did not silence
      // the master: the audible path (the Zoom meeting mix) had no strip at all.
      // When the operator has a console (channels synced), a strip-less source
      // is DROPPED from the bus mix, loudly, so the leak names itself. Headless
      // callers (validators, scripts) sync no channels and keep unity behavior.
      if (!hasStrip && !work.channels.empty()) {
        static std::map<std::string, std::int64_t> s_lastWarn;
        auto& warned = s_lastWarn[sourceId];
        const auto warningCount = warned++;
        // Severity is decided by the ROUTING truth, not a mode flag (#518): a
        // source with sends that names it but no strip is the real leak the
        // FADER LAW exists to catch — loud. A source with NO sends reaching no
        // bus is the operator's routing choice, not a fault: perGuestIso's
        // zoom-mix is deliberately unrouted while the per-guest sources carry
        // the show. Logging that as a dropped "FADER LAW" fault trained readers
        // to ignore the line; it is INFO. The master meter, not this line, is
        // the silent-stream detector. Strings only computed when logging.
        if (warningCount == 0 || warningCount % 250 == 0) {
          if (hasSendFor(sourceId)) {
            if (warningCount == 0) {
              ::corevideo::core::nativeLogf("[audio] FADER LAW: routed source '%s' has NO channel strip — "
                           "dropped from the bus mix (add a fader to make it audible)\n",
                           sourceId.c_str());
            } else {  // ~every 5s at 50Hz when detailed diagnostics are enabled
              ::corevideo::core::nativeVerboseLogf("[audio] FADER LAW persists: routed source '%s' has NO "
                           "channel strip — dropped from the bus mix\n",
                           sourceId.c_str());
            }
          } else {
            if (warningCount == 0) {
              ::corevideo::core::nativeLogf("[audio] source '%s' is unrouted (no sends) — not on any bus "
                           "(expected unless it should be on air; route it to make it audible)\n",
                           sourceId.c_str());
            } else {
              ::corevideo::core::nativeVerboseLogf("[audio] source '%s' remains unrouted (no sends) — "
                           "not on any bus\n",
                           sourceId.c_str());
            }
          }
        }
        return;
      }
      // A3: sources with no channel-strip entry still need the compensating
      // delay (they sum into the same buses); give them their persistent DSP
      // state so the delay line survives across ticks.
      if (vstLatencyAlignEnabled && anyChannelVstInsert && vstActiveLatencySamples > 0 &&
          source.dspState == nullptr) {
        source.dspState = &channelDspStates_[sourceId];
        source.alignDelayFrames = vstActiveLatencySamples;
      }
      routedSources.push_back(std::move(source));
    };

    // T1.6: fold every aliased media clip into ONE "media" source (stereo,
    // mono upmixed, first two channels of anything wider — the same rule
    // mixRoutedBuses applies). The strip then runs gate/compressor/inserts/VST
    // once on the combined signal, and the existing "media" sends route it.
    size_t preSumFrames = 0;
    bool preSumActive = false;
    // A clip with its own strip but no send row of its own is still routed by
    // the "media" row (below). Empty in every shell-shaped show: no allocation.
    std::vector<const std::string*> stripOnlyMediaClips;
    for (const auto& frame : work.audioFrames) {
      if (frame.pcm.empty() || frame.channels <= 0) {
        continue;
      }
      const bool hasOwnStrip = findStrip(frame.participantId) != nullptr;
      const bool hasOwnSend = hasSendFor(frame.participantId);
      if (!joinsMediaAudioPreSum(frame.participantId, hasOwnStrip, hasOwnSend)) {
        if (hasOwnStrip && !hasOwnSend && isMediaClipAudioSourceId(frame.participantId)) {
          stripOnlyMediaClips.push_back(&frame.participantId);
        }
        preStripTaps.push_back({&frame.participantId, &frame.pcm, frame.channels, stripIdFor(frame.participantId)});
        addRoutedSource(frame.participantId, &frame.pcm, frame.channels);
        continue;
      }
      const size_t frames = frame.pcm.size() / static_cast<size_t>(frame.channels);
      if (!preSumActive) {
        preSumActive = true;
        mediaPreSumPcm_.assign(frames * 2, 0.0f);  // keeps capacity: no steady-state allocation
        preSumFrames = frames;
      } else if (frames > preSumFrames) {
        mediaPreSumPcm_.resize(frames * 2, 0.0f);
        preSumFrames = frames;
      }
      const size_t channels = static_cast<size_t>(frame.channels);
      for (size_t index = 0; index < frames; ++index) {
        const float left = frame.pcm[index * channels];
        const float right = channels == 1 ? left : frame.pcm[index * channels + 1];
        mediaPreSumPcm_[index * 2] += left;
        mediaPreSumPcm_[index * 2 + 1] += right;
      }
    }
    if (preSumActive) {
      // Input meter for the "media" strip: the summed pre-strip level, the same
      // pre-fader measurement every other strip reads from its own PCM.
      results.mediaPreSumMetered = true;
      results.mediaPreSumRmsLevel =
          modules::dbfsToLinear(modules::computeRmsDbfs(mediaPreSumPcm_.data(), mediaPreSumPcm_.size()));
      results.mediaPreSumPeakLevel =
          modules::dbfsToLinear(modules::computeSamplePeakDbfs(mediaPreSumPcm_.data(), mediaPreSumPcm_.size()));
      static const std::string kMediaPreSumSourceId(kMediaAudioControlSourceId);
      preStripTaps.push_back({&kMediaPreSumSourceId, &mediaPreSumPcm_, 2, stripIdFor(kMediaPreSumSourceId)});
      addRoutedSource(kMediaPreSumSourceId, &mediaPreSumPcm_, 2);
    }
    if (debugDir != nullptr) {
      const std::string path = std::string(debugDir) + "/tap-structure.txt";
      if (FILE* file = debugTapFile(path)) {
        for (const auto& src : routedSources) {
          std::string inserts;
          if (src.inserts != nullptr) {
            for (const auto& name : *src.inserts) {
              inserts += name + "+";
            }
          }
          std::fprintf(file, "%s f=%zu ch=%d ns=%d g=%.4f mu=%d ins=%s | ", src.sourceId.c_str(),
                       src.pcm != nullptr ? src.pcm->size() / static_cast<size_t>(src.channels > 0 ? src.channels : 1) : 0,
                       src.channels, src.noiseSuppression ? 1 : 0, src.gainLinear, src.muted ? 1 : 0,
                       inserts.c_str());
        }
        std::fprintf(file, "sends=%zu chans=%zu\n", work.routingSends.size(), work.channels.size());
      }
    }
    std::vector<modules::RoutedAudioCrosspoint> crosspoints;
    crosspoints.reserve(work.routingSends.size());
    for (const auto& send : work.routingSends) {
      crosspoints.push_back({send.sourceId, send.busId, modules::dbfsToLinear(send.gainDb)});
      if (!stripOnlyMediaClips.empty() && send.sourceId == kMediaAudioControlSourceId) {
        for (const auto* clipId : stripOnlyMediaClips) {
          crosspoints.push_back({*clipId, send.busId, modules::dbfsToLinear(send.gainDb)});
        }
      }
    }
    // Return buses (#1538): a Program-minus return mirrors every master
    // crosspoint whose strip it does not exclude, so mixRoutedBuses sums it
    // from the same post-strip PCM as master, in this tick. Explicit sends
    // into a Program-minus return are dropped (they would double a source);
    // a manual return keeps exactly its own crosspoints.
    const auto returnStripOf = [&](const std::string& sourceId) {
      const std::string* stripId = stripIdFor(sourceId);
      return stripId != nullptr ? *stripId : sourceId;
    };
    if (!work.returns.empty()) {
      const auto isProgramMinusReturn = [&](const std::string& busId) {
        return std::any_of(work.returns.begin(), work.returns.end(), [&](const auto& ret) {
          return ret.busId == busId && ret.mode == modules::AudioReturnMode::ProgramMinus;
        });
      };
      std::erase_if(crosspoints, [&](const auto& crosspoint) { return isProgramMinusReturn(crosspoint.busId); });
      const auto programCrosspoints = crosspoints;
      for (const auto& ret : work.returns) {
        if (ret.mode != modules::AudioReturnMode::ProgramMinus) continue;
        auto mirrored = modules::programMinusCrosspoints(programCrosspoints, ret, returnStripOf);
        crosspoints.insert(crosspoints.end(), mirrored.begin(), mirrored.end());
      }
    }
    // The Zoom feed's return never takes the Zoom feed strip, even from an
    // operator crosspoint in manual mode.
    if (!work.zoomFeedReturnBusId.empty()) {
      std::erase_if(crosspoints, [&](const auto& crosspoint) {
        return crosspoint.busId == work.zoomFeedReturnBusId && returnStripOf(crosspoint.sourceId) == kZoomFeedSourceId;
      });
    }
    // One fail-open bridge hook for both channel and bus chains. A recognized
    // host insert always returns true even when unresolved/loading/failed so
    // no built-in name matcher can accidentally reinterpret it. PCM is copied
    // back only after a completed isolated-host exchange.
    const auto processExternalInsert = [this](const std::string& insertName,
                                              std::vector<float>& pcm,
                                              double sampleRate) -> bool {
      if (!isHostHandledInsertName(insertName)) {
        return false;
      }

      const std::string vstQuery = vstSelectionQueryFromInsertName(insertName);
      VstInsertSelection selection;
      selection.resolved = true;  // legacy host-test names select test gain
      if (!vstQuery.empty()) {
        selection = resolveVstInsertForWorker(vstQuery);
      }
      if (!selection.resolved || pcm.empty()) {
        return true;  // recognized, safely bypassed
      }
      if (pluginHostClient_.ready()) {
        pluginHostClient_.exchange(
            pcm.data(), pcm.size(), 2, static_cast<int>(sampleRate), 4,
            selection.bundleId, selection.className);
      } else {
        ensurePluginHostServeStarted();
      }
      return true;
    };
    const auto tMrb0 = verboseDiagnostics ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    results.routedBusPcm = modules::mixRoutedBuses(routedSources, crosspoints, work.limiterEnabled,
                                                   &results.compGainReductionDbBySource, &busLimiterGains_,
                                                   processExternalInsert, &postFaderStrips);
    std::map<std::string, std::vector<std::string>> busInserts;
    for (const auto& send : work.routingSends) {
      if (!send.busPluginInserts.empty()) {
        busInserts[send.busId] = send.busPluginInserts;
      }
    }
    const auto applyOrderedBusInserts = [&](const std::string& busId) {
      auto pcmIt = results.routedBusPcm.find(busId);
      const auto insertsIt = busInserts.find(busId);
      if (pcmIt == results.routedBusPcm.end() || pcmIt->second.empty() || insertsIt == busInserts.end()) {
        return;
      }
      for (const auto& insert : insertsIt->second) {
        if (processExternalInsert(insert, pcmIt->second, 48000.0)) {
          continue;
        }
        modules::applyBusInsertChain(pcmIt->second.data(), pcmIt->second.size(), 48000.0, {insert});
      }
    };
    // BUS OUTPUT ROUTING (mixer topology): aux/custom bus mixes sum into their
    // destinations in two passes around the mastering block. Pass 1 (targets
    // = "master") runs BEFORE mastering so an aux feeding the program is
    // mastered with it and inherits everywhere. Pass 2 (all other targets)
    // runs AFTER the mastering-inherit so a monitor-only cue send survives
    // the inherit's overwrite of mon/stream. Touched targets are re-limited —
    // summing can exceed the per-bus ceiling from mixRoutedBuses.
    std::vector<modules::AudioBusSend> preMasterSends;
    std::vector<modules::AudioBusSend> postMasterSends;
    for (const auto& send : work.busSends) {
      modules::AudioBusSend converted{send.fromBusId, send.toBusId, modules::dbfsToLinear(send.gainDb)};
      (send.toBusId == "master" ? preMasterSends : postMasterSends).push_back(std::move(converted));
    }
    const auto relimitTouchedBuses = [&](const std::set<std::string>& touched) {
      for (const auto& busId : touched) {
        auto& pcm = results.routedBusPcm[busId];
        if (pcm.empty()) {
          continue;
        }
        if (work.limiterEnabled) {
          modules::applySmoothedPeakLimiter(pcm.data(), pcm.size(), 2, -1.0, 60.0, 48000.0,
                                            &busSendLimiterGains_[busId]);
        } else {
          for (auto& sample : pcm) {
            sample = std::max(-1.0f, std::min(1.0f, sample));
          }
        }
      }
    };
    if (!preMasterSends.empty()) {
      relimitTouchedBuses(modules::applyBusSends(results.routedBusPcm, preMasterSends));
    }
    // The master insert chain must run BEFORE Program/Stream/Monitor inherit
    // the master signal. The previous post-copy placement processed a dead-end
    // master buffer while the outgoing program retained the unprocessed PCM.
    applyOrderedBusInserts("master");
    // Mastering chain on the MASTER bus (M1). Topology CONFIRMED by owner
    // 2026-07-06: master and program L/R carry the SAME signal - the chain
    // applies once and pgm-l/pgm-r inherit the processed master.
    if (work.masteringParams.enabled) {
      auto master = results.routedBusPcm.find("master");
      if (master != results.routedBusPcm.end() && master->second.size() >= 2) {
        results.masteringRideDb = modules::processMasteringChain(
            masteringState_, work.masteringParams, master->second.data(),
            master->second.size() / 2, 48000.0);
        // ONE program signal (owner topology): every program-facing bus
        // inherits the mastered master - program L/R, the STREAM bus (what
        // the encoder broadcasts), and MON (what the operator hears; without
        // this the chain was inaudible at the monitor - owner-reported).
        static int s_masteringLogTick = 0;
        if (++s_masteringLogTick % 250 == 1) {
          ::corevideo::core::nativeVerboseLogf("[mastering] ride=%.2fdB avg=%.1fLUFS target=%.1f\n",
                       results.masteringRideDb, masteringState_.loudnessAvgLufs,
                       work.masteringParams.targetLufs);
        }
      }
    }
    // Return buses (#1538), after Program's own chain: each return runs a copy
    // of it (the same settings, its own state), so the far side hears Program's
    // level. A Program-minus return also takes each aux that feeds master,
    // unless that aux carries a strip the return excludes (it would leak).
    // Then the return's level and mute. A configured return is always a full
    // tick, silence when nothing reaches it, so its meter and its device
    // output never see a gap.
    if (!work.returns.empty()) {
      size_t returnFrames = 0;
      for (const auto& [busId, pcm] : results.routedBusPcm) {
        (void)busId;
        returnFrames = std::max(returnFrames, pcm.size() / 2);
      }
      if (returnFrames == 0) {
        returnFrames = static_cast<size_t>(
            std::max(1, (modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000) / 50));
      }
      const auto masterInserts = busInserts.find("master");
      for (const auto& ret : work.returns) {
        const int index = modules::audioReturnIndex(ret.busId);
        if (index < 0) continue;
        auto& state = returnWorkerStates_[static_cast<size_t>(index)];
        if (ret.mode == modules::AudioReturnMode::ProgramMinus && !preMasterSends.empty()) {
          std::vector<modules::AudioBusSend> mirrored;
          for (const auto& busSend : preMasterSends) {
            if (!modules::busCarriesExcludedStrip(crosspoints, busSend.fromBusId, ret, returnStripOf)) {
              mirrored.push_back({busSend.fromBusId, ret.busId, busSend.gainLinear});
            }
          }
          if (!mirrored.empty()) relimitTouchedBuses(modules::applyBusSends(results.routedBusPcm, mirrored));
        }
        auto& pcm = results.routedBusPcm[ret.busId];
        if (pcm.size() < returnFrames * 2) pcm.resize(returnFrames * 2, 0.0f);
        if (masterInserts != busInserts.end()) {
          // Built-in master inserts only: an isolated-host plugin is one
          // instance with one state, and belongs to Program.
          for (const auto& insert : masterInserts->second) {
            if (!isHostHandledInsertName(insert)) {
              modules::applyBusInsertChain(pcm.data(), pcm.size(), 48000.0, {insert});
            }
          }
        }
        if (work.masteringParams.enabled) {
          (void)modules::processMasteringChain(state.mastering, work.masteringParams, pcm.data(), pcm.size() / 2,
                                               48000.0);
        }
        modules::applyReturnLevel(pcm.data(), pcm.size() / 2, ret.muted ? 0.0 : modules::dbfsToLinear(ret.levelDb),
                                  state.appliedLevelLinear);
      }
    }
    // MASTER is the default program signal even when the built-in mastering
    // chain is bypassed. An explicitly routed STREAM or MON bus is a deliberate
    // matrix override and must retain its own mix; only missing/empty program
    // buses inherit the processed master.
    if (const auto master = results.routedBusPcm.find("master");
        master != results.routedBusPcm.end() && !master->second.empty()) {
      const auto inheritWhenUnrouted = [&](const std::string& busId) {
        auto target = results.routedBusPcm.find(busId);
        if (target == results.routedBusPcm.end() || target->second.empty()) {
          results.routedBusPcm[busId] = master->second;
        }
      };
      inheritWhenUnrouted("pgm-l");
      inheritWhenUnrouted("pgm-r");
      inheritWhenUnrouted("stream");
      inheritWhenUnrouted("mon");
    }
    // Bus sends pass 2: non-master targets, after the mastering-inherit so a
    // cue/aux send into MON or STREAM is not wiped by the inherit copy.
    if (!postMasterSends.empty()) {
      relimitTouchedBuses(modules::applyBusSends(results.routedBusPcm, postMasterSends));
    }
    const auto tBic0 = verboseDiagnostics ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    for (const auto& [busId, inserts] : busInserts) {
      if (busId != "master" && !inserts.empty()) {
        applyOrderedBusInserts(busId);
      }
    }
    const auto bicMs = verboseDiagnostics
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tBic0).count()
        : 0LL;
    if (verboseDiagnostics && bicMs >= 20) {
      ::corevideo::core::nativeVerboseLogf("[audio] busInsertChains %lldms\n", static_cast<long long>(bicMs));
    }
    if (debugDir != nullptr) {
      const auto monTap = results.routedBusPcm.find("mon");
      if (monTap != results.routedBusPcm.end() && !monTap->second.empty()) {
        const std::string path = std::string(debugDir) + "/tap-mon.f32";
        if (FILE* file = debugTapFile(path)) {
          std::fwrite(monTap->second.data(), sizeof(float), monTap->second.size(), file);
        }
      }
      if (monTap != results.routedBusPcm.end()) {
        const std::string sizesPath = std::string(debugDir) + "/tap-mon-sizes.txt";
        if (FILE* file = debugTapFile(sizesPath)) {
          std::fprintf(file, "%zu\n", monTap->second.size() / 2);
        }
      }
    }
    const auto mrbMs = verboseDiagnostics
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tMrb0).count()
        : 0LL;
    if (verboseDiagnostics && mrbMs >= 20) ::corevideo::core::nativeVerboseLogf("[audio] mixRoutedBuses %lldms (%zu src, %zu sends)\n", static_cast<long long>(mrbMs), routedSources.size(), work.routingSends.size());
  }

  // ---- Pre-fader listen, the remote monitor bus, fast strip meters ---------
  // Runs AFTER every program bus is final and only READS the pre-strip taps.
  // Local PFL writes monitorPflFeedPcm_ (the local monitor output only); the
  // remote A1's selection builds "rmon", a monitor-only bus no send can target
  // (isAudioRoutingBus excludes it). Neither writes any other bus, so Program /
  // stream / record / ISO / aux / mon are byte-identical whatever PFL or
  // remote selection is active (AudioPflMeterTest proves it).
  const int meterSampleRate = modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000;
  size_t tickFrames = 0;
  for (const auto& [busId, pcm] : results.routedBusPcm) {
    (void)busId;
    tickFrames = std::max(tickFrames, pcm.size() / 2);
  }
  for (const auto& tap : preStripTaps) {
    tickFrames = std::max(tickFrames, tap.pcm->size() / static_cast<size_t>(std::max(1, tap.channels)));
  }
  // Group the taps by the strip they are mixed through (a media clip with its
  // own send rides the "media" strip beside the pre-sum): one meter and one
  // PFL per strip. Headless callers (no console) key on the source id.
  std::map<std::string, std::vector<const PreStripTap*>> stripTaps;
  for (const auto& tap : preStripTaps) {
    if (tap.channels <= 0 || tap.pcm->empty()) continue;
    if (tap.stripId != nullptr) {
      stripTaps[*tap.stripId].push_back(&tap);
    } else if (work.channels.empty()) {
      stripTaps[*tap.sourceId].push_back(&tap);
    }
  }
  // Sums a strip's taps as stereo (mono duplicated, wider sources' first two
  // channels: the mixRoutedBuses rule) into `out`; one tap is a plain copy.
  const auto stereoSum = [](const std::vector<const PreStripTap*>& taps, std::vector<float>& out) {
    size_t frames = 0;
    for (const auto* tap : taps) frames = std::max(frames, tap->pcm->size() / static_cast<size_t>(tap->channels));
    out.assign(frames * 2, 0.0f);
    for (const auto* tap : taps) {
      const size_t channels = static_cast<size_t>(tap->channels);
      const size_t tapFrames = tap->pcm->size() / channels;
      for (size_t index = 0; index < tapFrames; ++index) {
        const float left = (*tap->pcm)[index * channels];
        const float right = channels == 1 ? left : (*tap->pcm)[index * channels + 1];
        out[index * 2] += left;
        out[index * 2 + 1] += right;
      }
    }
  };
  // A PFL feed: the strip's pre-strip PCM as stereo at centre pan, unity gain:
  // pre-fader, pre-pan, pre-mute, pre-solo, pre-inserts (PRE-processing, owner
  // ruling 2026-12-19). A strip with no PCM this tick (absent, or a Zoom stream
  // gated between talk bursts) is that silence, never a fallback to Program,
  // which would flip the listener between two signals tick by tick.
  const auto buildPflFeed = [&](const std::string& stripId, std::vector<float>& feed) {
    const auto found = stripTaps.find(stripId);
    if (found == stripTaps.end()) {
      feed.assign(tickFrames * 2, 0.0f);
      return false;
    }
    stereoSum(found->second, feed);
    return true;
  };
  const bool pflSelected = !work.monitorPflSourceId.empty();
  if (pflSelected) (void)buildPflFeed(work.monitorPflSourceId, monitorPflFeedPcm_);

  // "rmon", the remote monitor bus (owner ruling 2026-12-19). Remote clients'
  // audio.monitor.source.set drives it; the local monitor (mon, local listen,
  // local Solo) never follows it. pgm = the PROGRAM signal (the same source
  // the loudness meter reads: the routed master, else, with no console, the
  // mixer's default program mix), a bus id = that bus, pfl:<id> = the strip
  // pre-fader. A selected bus that is silent this tick is silence on rmon.
  // Read-only tap for the WebRTC monitor track: audioBusTapPcm(kRemoteMonitorBusId).
  AudioMonitorFeedState remoteFeed;
  remoteFeed.pflSourceId = work.remoteMonitorPflSourceId;
  // Built only while someone listens: a remote client picked a monitor source,
  // or the WHIP monitor-audio track is enabled. Otherwise there is no rmon at
  // all (no copy per tick, nothing in the meters).
  const bool remoteMonitorUsed = !work.remoteMonitorPflSourceId.empty() || !work.remoteMonitorBusId.empty() ||
                                 remoteAudioTaps_->monitor.wanted.load(std::memory_order_relaxed);
  if (remoteMonitorUsed) {
    std::vector<float> rmon;
    if (!work.remoteMonitorPflSourceId.empty()) {
      remoteFeed.source = "pfl:" + work.remoteMonitorPflSourceId;
      remoteFeed.pflLive = buildPflFeed(work.remoteMonitorPflSourceId, rmon);
    } else if (!work.remoteMonitorBusId.empty()) {
      remoteFeed.source = "bus:" + work.remoteMonitorBusId;
      const auto found = results.routedBusPcm.find(work.remoteMonitorBusId);
      if (found != results.routedBusPcm.end() && !found->second.empty()) rmon = found->second;
    } else {
      const auto master = results.routedBusPcm.find("master");
      if (master != results.routedBusPcm.end() && !master->second.empty()) {
        rmon = master->second;
      } else if (!work.routingSynced && modules_.mixer) {
        // No console: Program is the mixer's default mix (mono or stereo).
        const auto& program = modules_.mixer->monitorBusPcm();
        const size_t channels = static_cast<size_t>(std::max(1, modules_.mixer->monitorBusChannels()));
        const size_t frames = program.size() / channels;
        rmon.resize(frames * 2);
        for (size_t index = 0; index < frames; ++index) {
          rmon[index * 2] = program[index * channels];
          rmon[index * 2 + 1] = channels == 1 ? program[index * channels] : program[index * channels + 1];
        }
      }
    }
    const size_t frames = std::max(tickFrames, rmon.size() / 2);
    if (rmon.empty()) rmon.assign(frames * 2, 0.0f);  // a silent selection is silence
    if (!rmon.empty()) results.routedBusPcm[std::string(kRemoteMonitorBusId)] = std::move(rmon);
  }

  // Strip meters are POST-fader (owner ruling 2026-12-19): what each strip
  // contributes, after fader, pan, mute, solo and its inserts. A muted or
  // solo-excluded strip contributed silence, and meters it (cheap path). The
  // pre-fader input (the signal PFL plays) is metered for peak and RMS too,
  // as the separately named input* fields.
  std::vector<float> groupScratch;
  for (const auto& [stripId, taps] : stripTaps) {
    size_t frames = 0;
    for (const auto* tap : taps) frames = std::max(frames, tap->pcm->size() / static_cast<size_t>(tap->channels));
    // Post-fader: the strip outputs mixRoutedBuses produced for these sources.
    std::vector<const std::vector<float>*> posts;
    for (const auto* tap : taps) {
      const auto post = postFaderStrips.find(*tap->sourceId);
      if (post != postFaderStrips.end() && !post->second.empty()) posts.push_back(&post->second);
    }
    if (posts.size() == 1) {
      audioMeterBoard_->observeStrip(stripId, posts.front()->data(), posts.front()->size() / 2, 2, meterSampleRate);
    } else if (!posts.empty()) {
      size_t postFrames = 0;
      for (const auto* post : posts) postFrames = std::max(postFrames, post->size() / 2);
      groupScratch.assign(postFrames * 2, 0.0f);
      for (const auto* post : posts)
        for (size_t index = 0; index < post->size(); ++index) groupScratch[index] += (*post)[index];
      audioMeterBoard_->observeStrip(stripId, groupScratch.data(), postFrames, 2, meterSampleRate);
    } else {
      audioMeterBoard_->observeStripSilence(stripId, frames, meterSampleRate);
    }
    if (taps.size() == 1) {
      audioMeterBoard_->observeStripInput(stripId, taps.front()->pcm->data(), frames, taps.front()->channels);
    } else {
      stereoSum(taps, groupScratch);
      audioMeterBoard_->observeStripInput(stripId, groupScratch.data(), groupScratch.size() / 2, 2);
    }
  }

  // LOCAL bus tap lookups over the freshly-mixed routedBusPcm (NOT the published member).
  static const std::vector<float> kEmptyTap;
  const auto localBusTap = [&](const std::string& busId) -> const std::vector<float>& {
    const auto found = results.routedBusPcm.find(busId);
    return found == results.routedBusPcm.end() ? kEmptyTap : found->second;
  };
  const auto& localProgramTap = localBusTap("master");
  // CVP Remote video (WHIP): read-only taps of the Program mix and of the
  // REMOTE monitor bus (kRemoteMonitorBusId, `rmon`: never the local `mon`),
  // stamped with this block's grid time on the shared stream clock. The
  // Program tap is UNDELAYED because the multiview it is lip-synced with is the
  // live render, not the buffered Program output. Wait-free; a pass only while
  // a published track wants the bus (RemoteAudioTap.h).
  if (remoteAudioTaps_->program.wanted.load(std::memory_order_relaxed) && localProgramTap.size() >= 2) {
    remoteAudioTaps_->program.push(localProgramTap.data(), static_cast<int>(localProgramTap.size() / 2), 2,
                                   modules_.mixer->monitorBusSampleRate(), work.outputScheduled100ns * 100);
  }
  if (remoteAudioTaps_->monitor.wanted.load(std::memory_order_relaxed)) {
    const auto& monitorTap = localBusTap(modules::kRemoteMonitorBusId);
    if (monitorTap.size() >= 2) {
      remoteAudioTaps_->monitor.push(monitorTap.data(), static_cast<int>(monitorTap.size() / 2), 2,
                                     modules_.mixer->monitorBusSampleRate(), work.outputScheduled100ns * 100);
    }
  }

  results.monitorIntentRevision = work.monitorIntentRevision;
  if (modules_.monitorOutput)
    modules_.monitorOutput->setIntentionalSilence(!work.audioMonitorEnabled || work.audioMonitorVolume <= 0.0);
  results.monitorFramesPlayedTotal = modules_.monitorOutput ? modules_.monitorOutput->acceptedFrameCount() : -1;
  results.monitorQueueDroppedFrames = modules_.monitorOutput ? modules_.monitorOutput->droppedFrameCount() : 0;
  if (!work.audioMonitorEnabled) {
    results.monitorTouched = true;
    results.monitorStatus = modules_.monitorOutput && modules_.monitorOutput->preparing() ? "stopping" : "muted";
  }
  if (work.audioMonitorEnabled) {
    results.monitorTouched = true;
    if (work.audioMonitorVolume <= 0.0) {
      results.monitorStatus = "volume-zero";
    } else if (!modules_.monitorOutput || !modules_.monitorOutput->active()) {
      results.monitorStatus = modules_.monitorOutput && modules_.monitorOutput->preparing() ? "preparing" : "unavailable";
      if (results.monitorStatus != "preparing") results.monitorWarning = "Native audio monitor output device is not open.";
    } else {
      // PFL/listen: when the operator auditions a specific bus, the monitor
      // renders THAT bus; empty listen id = the normal MON bus. Falls back to
      // MON (then the legacy mixer monitor mix) when the listened bus is
      // silent this tick, so soloing an empty aux never mutes the headphones
      // into confusion — the status label reports what is actually playing.
      // Pre-fader listen outranks both: while a PFL source is selected the
      // monitor renders monitorPflFeedPcm_ (built above, never a bus).
      const auto& listenBus =
          work.monitorListenBusId.empty() ? kEmptyTap : localBusTap(work.monitorListenBusId);
      const auto& routedMonitorBus = pflSelected        ? monitorPflFeedPcm_
                                     : !listenBus.empty() ? listenBus
                                                          : localBusTap("mon");
      const bool hasRoutedMonitorBus = !routedMonitorBus.empty();
      // A ROUTED CONSOLE NEVER FALLS BACK TO THE UNMUTED SUM. The legacy
      // DevSafeAudioMixer bus is every PCM frame summed with no strips, mutes,
      // or routing — a headless-only convenience. When routing sends exist, an
      // empty/silent mon bus means the operator MUTED things: falling back here
      // played the raw unmuted mix the moment every strip was muted (live
      // meeting, 2026-08-09 — "muted all sources and still hear the output").
      // Silence is the correct sound of an all-muted console.
      const bool consoleRouted = work.routingSynced;
      const auto& monitorBus = hasRoutedMonitorBus          ? routedMonitorBus
                               : consoleRouted || pflSelected ? kEmptyTap
                                                              : modules_.mixer->monitorBusPcm();
      const int channels = hasRoutedMonitorBus ? 2 : std::max(1, modules_.mixer->monitorBusChannels());
      const int frameCount = static_cast<int>(monitorBus.size() / static_cast<size_t>(channels));
      if (frameCount <= 0) {
        results.monitorStatus = "armed";
        results.monitorWarning = "Audio monitor is armed but no PCM reached the MON bus or fallback monitor mix.";
      } else if (modules_.monitorOutput->render(monitorBus.data(), frameCount, channels, work.audioMonitorVolume)) {
        results.monitorStatus = !modules_.monitorOutput->deviceDeliveryObserved() ? "queued" :
            modules_.monitorOutput->hardwareOutput() ? "playing" : "stub-monitor";
        if (modules_.monitorOutput->acceptedFrameCount() < 0) results.monitorFramesPlayedDelta += frameCount;
      } else {
        results.monitorStatus = "dropping";
        const auto outputWarnings = modules_.monitorOutput->warnings();
        results.monitorWarning = outputWarnings.empty()
                                     ? "Native audio monitor accepted no frames this tick; endpoint buffer may be full."
                                     : outputWarnings.back();
      }
      // Feedback guard (spec R6): the out-of-box config loopback-captures the
      // default render endpoint â€” if the monitor plays into that SAME endpoint,
      // its output re-enters the mix. Endpoint ids are GUID paths; compare
      // case-insensitively.
      const auto monitorEndpoint = modules_.monitorOutput->resolvedEndpointId();
      if (!monitorEndpoint.empty()) {
        const auto equalsIgnoreCase = [](const std::string& a, const std::string& b) {
          return a.size() == b.size() &&
                 std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) ==
                          std::tolower(static_cast<unsigned char>(y));
                 });
        };
        for (const auto& loopbackEndpoint : work.loopbackCaptureEndpointIds) {
          if (equalsIgnoreCase(loopbackEndpoint, monitorEndpoint)) {
            results.monitorFeedbackRisk = true;
            const std::string feedbackWarning =
                "Monitor output plays into the same endpoint the local loopback source captures â€” "
                "feedback loop. Pick a different monitor device or disable the local audio source.";
            results.monitorWarning = results.monitorWarning.empty()
                                         ? feedbackWarning
                                         : results.monitorWarning + " " + feedbackWarning;
            break;
          }
        }
      }
    }
  }

  // Raw device evidence remains measured in every intent state. Muting never
  // substitutes a default zero, and the async owner supplies its actual age.
  if (modules_.monitorOutput) {
    results.monitorDeliveryEvidence = modules_.monitorOutput->deliveryEvidence();
    results.monitorUnderruns = results.monitorDeliveryEvidence.rawEvents;
  }

  // BS.1770 master loudness over the program audio (routed master bus, else the
  // mixer's default program mix). Mutates the loudness members in place under
  // audioOutputMutex_; masterMeterState reads them under the same lock.
  {
    // Routed console -> never meter the legacy unmuted sum (see the monitor
    // fallback note above). All-muted must read as silence on the master meter.
    static const std::vector<float> kEmptyLoudnessTap;
    const bool loudnessConsoleRouted = work.routingSynced;
    // An all-muted routed console has no master PCM this tick: the program
    // IS digital silence, and is measured as such (the floor), never held at
    // the last loud value and never reported as unavailable.
    if (localProgramTap.empty() && loudnessConsoleRouted && tickFrames > 0) {
      programSilencePcm_.assign(tickFrames * 2, 0.0f);
    } else {
      programSilencePcm_.clear();
    }
    const std::vector<float>& programAudio =
        !localProgramTap.empty()    ? localProgramTap
        : !programSilencePcm_.empty() ? programSilencePcm_
        : loudnessConsoleRouted     ? kEmptyLoudnessTap
                                    : modules_.mixer->monitorBusPcm();
    const int meterChannels =
        !localProgramTap.empty() || !programSilencePcm_.empty() ? 2 : modules_.mixer->monitorBusChannels();
    updateProgramLoudnessMeter(programAudio, meterChannels, modules_.mixer->monitorBusSampleRate());

    // Fast bus meters (remote A1). Master = the same program signal the
    // BS.1770 master meter reads, with full loudness + true peak; its
    // integrated value is the program meter's once one 400 ms gating block
    // exists. Every other bus is metered for peak and RMS only (LUFS null).
    // The master's loudness and true peak ARE the program meter's (measured
    // once, above): momentary / integrated once 400 ms has been fed,
    // short-term once 3 s has. Peak and RMS come from the same program PCM.
    const bool momentaryReady =
        programIntegratedMeter_.windowSamples() >= static_cast<size_t>(0.4 * meterSampleRate);
    const auto ready = [](bool ok, double value) { return ok ? std::optional<double>(value) : std::nullopt; };
    const auto lufsM = ready(momentaryReady, programLufsMomentary_);
    const auto lufsS = ready(programIntegratedMeter_.shortTermReady(), programLufsShortTerm_);
    const auto lufsI = ready(momentaryReady, programLufsIntegrated_);
    if (!programAudio.empty() && meterChannels > 0) {
      audioMeterBoard_->observeBusMeasured("master", programAudio.data(),
                                          programAudio.size() / static_cast<size_t>(meterChannels), meterChannels,
                                          meterSampleRate, lufsM, lufsS, lufsI, programTruePeakTickLinear_);
    }
    for (const auto& [busId, pcm] : results.routedBusPcm) {
      if (busId == "master" || pcm.empty()) continue;
      const int returnIndex = modules::audioReturnIndex(busId);
      if (returnIndex < 0) {
        audioMeterBoard_->observeBus(busId, pcm.data(), pcm.size() / 2, 2, meterSampleRate, false);
        continue;
      }
      // A return is metered like Program: LUFS M/S, true peak (the pooled
      // full meter) and its own integrated loudness.
      auto& integrated = returnWorkerStates_[static_cast<size_t>(returnIndex)].integrated;
      if (integrated.sampleRateHz() != static_cast<double>(meterSampleRate)) integrated.reset(meterSampleRate);
      const size_t frames = pcm.size() / 2;
      returnMeterLeft_.resize(frames);
      returnMeterRight_.resize(frames);
      for (size_t index = 0; index < frames; ++index) {
        returnMeterLeft_[index] = pcm[index * 2];
        returnMeterRight_[index] = pcm[index * 2 + 1];
      }
      integrated.process(returnMeterLeft_.data(), returnMeterRight_.data(), frames);
      const bool integratedReady = integrated.windowSamples() >= static_cast<size_t>(0.4 * meterSampleRate);
      audioMeterBoard_->observeBus(busId, pcm.data(), frames, 2, meterSampleRate, true,
                                   ready(integratedReady, integrated.integratedLufs()));
    }
    audioMeterBoard_->endTick(tickFrames, remoteFeed);
  }

  // Return device outputs (#1538 spec 6.2): each output's return PCM for this tick, a wait-free ring write. The
  // device thread does the rest; a missing or stalled device never reaches this worker.
  for (const auto& [busId, output] : work.returnOutputs) {
    const auto found = results.routedBusPcm.find(busId);
    if (found != results.routedBusPcm.end() && found->second.size() >= 2) {
      output->push(found->second.data(), found->second.size() / 2);
    }
  }

  // The Zoom feed's mic (#1538 phase 2): its return, delayed by the Program
  // buffer exactly like Program recording audio (programOutputAudioDelay_), so
  // it lines up with the buffered Program picture the feed sends, stamped with
  // this tick. A wait-free ring write; the engine paces it.
  if (work.zoomFeedOutbound) {
    static const std::vector<float> kNoReturn;
    const auto found = results.routedBusPcm.find(work.zoomFeedReturnBusId);
    const auto& returnPcm = found != results.routedBusPcm.end() ? found->second : kNoReturn;
    const int rate = modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000;
    const auto& delayed = zoomFeedAudioDelay_.process(returnPcm, 2, rate, work.programBufferFrames, rate / 50);
    if (rate == 48000 && delayed.size() >= 2)
      work.zoomFeedOutbound->pushAudio(delayed.data(), delayed.size() / 2, work.outputTimestamp100ns);
  }

  // Fetch the compositor's full-program 1080p NV12 tap ONCE per tick and share it
  // with the recorder, RTMP and the virtual camera. The tap owns the slow GPU
  // work; this worker only copies the latest ~3MB frame and never maps the render
  // device. It must be taken BEFORE the encoder submit below: the recorder muxes
  // from this buffer (RecordingSessionRequest::programNv12), and attaching it only
  // to the senders' copy is what left recordings muxing the 320x180 preview.
  // THE TAP IS TAKEN BY THE VIDEO TICK, NOT HERE. takeVcamNv12 yields each tap
  // generation exactly ONCE, so two callers would starve each other; the 60Hz
  // renderVideoOutputTick owns the take and leaves the newest frame in
  // latestProgramNv12_. The tiny tap-reference lock is independent of DSP and
  // output I/O, so video can never hold the audio worker's scheduling lock.
  bool hasNewProgramNv12 = false;
  std::shared_ptr<const std::vector<std::uint8_t>> latestProgramNv12;
  int latestProgramNv12Width = 0;
  int latestProgramNv12Height = 0;
  {
    std::lock_guard<std::mutex> tapLock(programNv12Mutex_);
    latestProgramNv12 = latestProgramNv12_;
    latestProgramNv12Width = latestProgramNv12Width_;
    latestProgramNv12Height = latestProgramNv12Height_;
  }
  if (latestProgramNv12 && !latestProgramNv12->empty() &&
      latestProgramNv12Width > 0 && latestProgramNv12Height > 0) {
    hasNewProgramNv12 = true;
    work.programFrame.programNv12Width = latestProgramNv12Width;
    work.programFrame.programNv12Height = latestProgramNv12Height;
    work.programFrame.programNv12Shared = latestProgramNv12;
  }

  // PROGRAM VIDEO IS SUBMITTED BY THE VIDEO TICK when one is running. This
  // worker paces on a 20ms AUDIO grid (960 samples at 48k), and submitting video
  // here muxed the program at ~51fps while the compositor produced 60 — measured
  // 755 frames over 14.83s in a container declaring 60. Video PTS is wall-clock
  // (RecordingPtsClock::videoPts) and deduped by frameNumber, so submitting on a
  // separate, faster tick cannot drift the A/V relationship; it just stops
  // dropping ~10 frameNumbers a second. Audio still leaves from this worker.
  const int64_t videoTimelineTimestamp100ns = monotonic100ns();
  // ISO VIDEO IS SUBMITTED BY THE VIDEO TICK TOO, and for the same reason: on
  // this 20ms grid every ISO stem was sampled at 50Hz, so a 60fps source could
  // never write more than ~50 distinct frames per second into its own MP4 —
  // about 17% of its motion, gone. AsyncEncoderSink dedups by
  // (sourceId, frameId), which stops resubmit spam but cannot recover a frame
  // this grid never sampled. ISO PTS is wall-clock and deduped by frame id
  // exactly like Program, so a faster tick cannot drift A/V; it only stops
  // dropping frames. Both submits are gated on the SAME flag, so exactly one
  // producer is ever live.
  if (!videoOutputTickRunning_.load(std::memory_order_acquire)) {
    work.programFrame.timelineTimestamp100ns = videoTimelineTimestamp100ns;
    // P2 launch window: a Program frame reaching an output closes it.
    if (work.recordingActive || !work.outputDestinations.empty()) closeOutputWatermarkLaunchWindow();
    modules_.encoder->submit(work.programFrame);
    // ISO-1: each selected source's OWN video into its own MP4 (rides the same
    // AsyncEncoderSink, so ISO disk I/O can never wedge the 4ms audio deadline —
    // drop-to-latest under back-pressure, never program A/V). Program above is
    // priority-1, submitted first, and unaffected by ISO.
    if (!work.isoSources.empty()) {
      for (auto& source : work.isoSources) {
        source.timelineTimestamp100ns = videoTimelineTimestamp100ns;
      }
      modules_.encoder->submitIsoVideo(work.isoSources);
    }
  }
  auto outputDestinations = work.outputDestinations;
  outputDestinations.erase(
      std::remove(outputDestinations.begin(), outputDestinations.end(), std::string("recording")),
      outputDestinations.end());
  const std::vector<float>& streamBusAudio = localBusTap("stream");
  // Routed console -> silence, never the legacy unmuted sum (monitor note above).
  static const std::vector<float> kEmptyStreamTap;
  const bool streamConsoleRouted = work.routingSynced;
  const std::vector<float>& undelayedStreamAudio =
      !streamBusAudio.empty()    ? streamBusAudio
      : !localProgramTap.empty() ? localProgramTap
      : streamConsoleRouted      ? kEmptyStreamTap
                                 : modules_.mixer->monitorBusPcm();
  const int outputAudioChannels =
      !streamBusAudio.empty() || !localProgramTap.empty() ? 2 : modules_.mixer->monitorBusChannels();
  const int outputSampleRate = modules_.mixer->monitorBusSampleRate();
  const auto& outputProgramAudio = streamOutputAudioDelay_.process(undelayedStreamAudio,
      outputAudioChannels, outputSampleRate, work.programBufferFrames, outputSampleRate / 50);
  // Advance the record/master delay even while not recording so a newly armed
  // output begins with the same delayed content as the already buffered video.
  static const std::vector<float> kEmptyProgramOutput;
  const auto& undelayedProgramAudio = !localProgramTap.empty() ? localProgramTap
      : work.routingSynced ? kEmptyProgramOutput : modules_.mixer->monitorBusPcm();
  const int programOutputChannels = !localProgramTap.empty() ? 2 : modules_.mixer->monitorBusChannels();
  const auto& delayedProgramAudio = programOutputAudioDelay_.process(undelayedProgramAudio,
      programOutputChannels, outputSampleRate, work.programBufferFrames, outputSampleRate / 50);
  // PROGRAM AUDIO OUT. The senders' VIDEO rides the 60Hz video tick
  // (renderVideoOutputTick calls sync); only the PCM leaves from here, on the
  // cadence that actually produces it. FFmpeg takes video and audio through two
  // separate inputs, so they never had to arrive in one call — and while they
  // did, the whole stream was paced by this 20ms audio grid.
  if (videoOutputTickRunning_.load(std::memory_order_acquire)) {
    if (!outputDestinations.empty() && !outputProgramAudio.empty()) {
      try {
        modules_.outputSender->submitAudioAt(outputProgramAudio, outputAudioChannels,
                                             modules_.mixer->monitorBusSampleRate(),
                                             work.outputScheduled100ns);
      } catch (...) {
        // Sender health is reported by the video tick's sync; never let an audio
        // push take down the audio worker.
      }
    }
  } else {
    // No video tick (direct/unit-test callers): keep the original single-call
    // path so applyCommands stays synchronous and self-contained.
    const auto failOutputSenderSync = [&](const std::string& message) {
      const auto destination =
          std::find(outputDestinations.begin(), outputDestinations.end(), "rtmp") != outputDestinations.end()
              ? "rtmp"
              : !outputDestinations.empty() ? outputDestinations.front() : std::string("stream");
      try {
        modules_.outputSender->fail(destination, message,
                                    static_cast<double>(work.programFrame.frameNumber * 33));
      } catch (...) {
      }
    };
    const auto& outputProgramFrame = work.programFrame;
    const auto tOut0 = std::chrono::steady_clock::now();
    try {
      // Wall time, never frameNumber — a frameNumber clock advanced with the
      // tick rate and pushed a declared 30fps stream at nearly 50.
      //
      // MUTUALLY EXCLUSIVE WITH THE VIDEO TICK'S OWN EPOCH (the identical
      // function-local static in renderVideoOutputTick). This call site is the
      // `else` of `videoOutputTickRunning_`, so exactly one of the two epochs
      // ever initialises in a given process. #597 task 7 keys the RTMP/SRT
      // sender's restart floor on this `elapsedMs`, so a future change that let
      // BOTH sync sites run would feed that floor two unrelated epochs. If you
      // do that, give the sender its own clock first.
      static const auto outputClockEpoch = std::chrono::steady_clock::now();
      const double outputElapsedMs = static_cast<double>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - outputClockEpoch)
              .count());
      (void)modules_.outputSender->sync(
          outputDestinations,
          &outputProgramFrame,
          outputElapsedMs,
          work.outputDestinationSettings,
          outputProgramAudio.empty() ? nullptr : &outputProgramAudio,
          outputAudioChannels,
          modules_.mixer->monitorBusSampleRate());
      const auto outMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - tOut0)
                             .count();
      if (outMs >= 20) {
        ::corevideo::core::nativeVerboseLogf("[outputSender] sync %lldms dests=%zu\n",
                     static_cast<long long>(outMs), outputDestinations.size());
      }
    } catch (const std::exception& ex) {
      failOutputSenderSync(std::string("Output sender failed during sync: ") + ex.what());
    } catch (...) {
      failOutputSenderSync("Output sender failed during sync.");
    }
  }
  // Virtual Camera: publish the program frame to the SHM slot the OS reads.
  //
  // FALLBACK PATH ONLY. This worker ticks at ~50Hz — an AUDIO constant (960
  // samples at 48k) — so publishing here capped a 60fps program at 50fps on
  // every output and added up to 20ms of quantisation. Compositors that can push
  // the tap at the render cadence do so through ICompositor::setVcamFrameSink
  // (wired in the constructor); this runs only for those that cannot, and must
  // never run alongside them or every frame is published twice.
  if (virtualCameraEnabled_ && hasNewProgramNv12 && !compositorPublishesVcam_) {
    try {
      virtualCamera_->publishNv12(latestProgramNv12->data(), latestProgramNv12Width,
                                  latestProgramNv12Height);
    } catch (...) {
    }
  }
  if (work.recordingActive) {
    // Routed console -> record silence when all-muted, never the legacy
    // unmuted sum (monitor note above).
    const auto& programAudio = delayedProgramAudio;
    const int audioChannels = programOutputChannels;
    if (!programAudio.empty() && audioChannels > 0) {
      // A3: the recording PTS clock latches this at the session's first audio
      // buffer — with a latency-reporting plugin anywhere in the program path
      // (channel via alignment, bus/master directly), the whole program mix is
      // content-late by that amount and the muxed audio timeline reflects it.
      modules_.encoder->setAudioContentLatencySamples(static_cast<int>(vstActiveLatencySamples));
      modules_.encoder->submitAudioAt(programAudio.data(),
                                    static_cast<int>(programAudio.size() / static_cast<size_t>(audioChannels)),
                                    audioChannels, modules_.mixer->monitorBusSampleRate(), work.outputTimestamp100ns);
    }
    // ISO-2: per-source RAW-STEM audio → each ISO's own MP4 (self-contained A+V).
    // The stem is work.audioFrames[i].pcm — each source's isolated PCM, resampled
    // to the bus rate at gather but tapped BEFORE the channel-strip DSP and the
    // bus mix (RoutedAudioSource.pcm is a const pointer into these buffers; the
    // DSP runs on copies inside mixRoutedBuses), matching the owner's raw-stem
    // decision. Submitted every tick for EVERY selected source: a source with no
    // PCM this tick (Zoom gates non-active speakers) rides an EMPTY entry so the
    // sink silence-fills its stem to the shared epoch and it never drifts (§2c).
    // Rides AsyncEncoderSink like the video — disk pressure drops ISO audio to
    // silence-filled gaps, never program audio (spec §9).
    if (!recordingIsoParticipantIds_.empty()) {
      std::map<std::string, const modules::AudioFrame*> stemByCanonicalId;
      for (const auto& frame : work.audioFrames) {
        if (frame.pcm.empty() || frame.channels <= 0) {
          continue;
        }
        const std::string key = frame.participantId.find(':') != std::string::npos
                                    ? frame.participantId
                                    : "zoom:" + frame.participantId;
        stemByCanonicalId[key] = &frame;
      }
      std::vector<modules::IsoSourceAudio> isoAudio;
      isoAudio.reserve(recordingIsoParticipantIds_.size());
      // Timestamp the tick on the realtime audio worker, before AsyncEncoderSink
      // queues it behind up to eight video encoders. Every ISO in this tick uses
      // the same capture-time boundary so queue latency cannot become silence.
      const int64_t timelineTimestamp100ns = monotonic100ns();
      for (const auto& rawId : recordingIsoParticipantIds_) {
        const std::string sourceId = normalizeIsoSourceId(rawId);
        modules::IsoSourceAudio stem;
        stem.sourceId = sourceId;
        stem.timelineTimestamp100ns = timelineTimestamp100ns;
        stem.departed = work.departedIsoSourceIds.count(sourceId) > 0;
        const auto it = stemByCanonicalId.find(sourceId);
        if (it != stemByCanonicalId.end()) {
          const modules::AudioFrame& frame = *it->second;
          stem.pcm = frame.pcm;  // raw stem copy (small; safe across threads)
          stem.channels = frame.channels;
          stem.sampleRate = frame.sampleRate;
          stem.frameCount = static_cast<int>(frame.pcm.size() / static_cast<size_t>(frame.channels));
        } else {
          stem.channels = 0;  // no audio this tick → silence-fill
          stem.frameCount = 0;
          stem.sampleRate = modules_.mixer ? modules_.mixer->monitorBusSampleRate() : 48000;
        }
        isoAudio.push_back(std::move(stem));
      }
      if (!isoAudio.empty()) {
        modules_.encoder->submitIsoAudio(isoAudio);
      }
    }
    const auto encoderSession = modules_.encoder->session();
    // Surface the encoder's recording warning (published into recordingWarning_
    // → snapshot recording.warning). Without this an audio WriteSample failure
    // lived only in encoderSession.warnings and the recording section looked
    // healthy while muxing a video-only MP4.
    results.recordingWarning = encoderSession.recordingWarning;
  }
  return results;
}

// Publish the worker results back into the coreMutex-domain members that
// sessionState() reads. Caller holds coreMutex (or is the single-threaded test path).
void MediaCore::publishAudioOutputResults(const AudioOutputResults& results) {
  if (!results.valid) {
    return;
  }
  routedBusPcm_ = results.routedBusPcm;
  audioMasteringRideDb_ = results.masteringRideDb;
  mixedAudioFrameCount_ = results.mixedFrameCount;
  audioCompGainReductionDbBySource_ = std::move(results.compGainReductionDbBySource);
  mediaPreSumMetered_ = results.mediaPreSumMetered;
  mediaPreSumRmsLevel_ = results.mediaPreSumRmsLevel;
  mediaPreSumPeakLevel_ = results.mediaPreSumPeakLevel;
  if (results.monitorTouched && results.monitorIntentRevision == audioMonitorIntentRevision_) {
    audioMonitorStatus_ = results.monitorStatus;
    audioMonitorWarning_ = results.monitorWarning;
    if (results.monitorFramesPlayedTotal >= 0)
      audioMonitorFramesPlayed_ = std::max(audioMonitorFramesPlayed_, asyncMonitorAcceptedBaseline_ + results.monitorFramesPlayedTotal);
    else audioMonitorFramesPlayed_ += results.monitorFramesPlayedDelta;
    audioMonitorQueueDroppedFrames_ = results.monitorQueueDroppedFrames;
    audioMonitorUnderruns_ = results.monitorUnderruns;
    audioMonitorDeliveryEvidence_ = results.monitorDeliveryEvidence;
    audioMonitorFeedbackRisk_ = results.monitorFeedbackRisk;
  }
  if (results.recordingActive) {
    if (!results.recordingWarning.empty() && recordingWarning_ != results.recordingWarning) {
      // Encoder-side failure (e.g. dropped program audio) becomes the visible
      // recording warning. Log once per distinct warning — this is the loud
      // half of the guarantee that a video-only recording cannot look healthy.
      recordingWarning_ = results.recordingWarning;
      ::corevideo::core::nativeLogf("[recording] warning: %s\n", recordingWarning_.c_str());
    }
  }
}

// Worker entry point: gather (brief coreMutex) â†’ work (audioOutputMutex_ only) â†’
// publish (brief coreMutex). The render thread takes ONLY coreMutex and so is never
// blocked by the long DSP/IO span; the worker never holds both locks at once.
// PROGRAM VIDEO OUT, on the VIDEO cadence.
//
// Everything that leaves this app used to be sampled by the ~50Hz audio/output
// worker, whose 20ms period is an audio constant (960 samples at 48k, spec 4.2)
// with a hard-won absolute-deadline pacer behind it. Gating video on it capped a
// 60fps program at ~51fps in recordings. Raising that worker to 60Hz would break
// the audio block contract, so video gets its own tick.
//
// Lock discipline: coreMutex (brief snapshot), then videoOutputMutex_ for video
// fan-out. Video never takes audioOutputMutex_: even a slow encoder/sender queue
// cannot steal a 20 ms audio deadline. The async sinks provide their own queue
// synchronization for concurrent audio/video submissions.
void MediaCore::renderVideoOutputTick(std::mutex& coreMutex) {
  const bool buffered = modules_.compositor->programBufferFrames() > 0;
  modules::ProgramFrame frame;
  std::vector<std::string> senderDestinations;
  std::vector<modules::OutputDestinationSettings> senderSettings;
  bool feedOnlyTick = false;  // only the Zoom feed wants Program this tick
  bool senderExpectsAudio = false;
  bool bufferedFrameAvailable = false;
  if (buffered) {
    bufferedFrameAvailable = modules_.compositor->takeDeliveredProgramFrame(frame, 20);
    if (bufferedFrameAvailable && frame.frameNumber > 0) {  // #1705: when each frame left the buffer
      // Lock-free and allocation-free: a fixed ring slot, seqlock-published.
      auto& slot = deliveredRing_[static_cast<size_t>(frame.frameNumber) % deliveredRing_.size()];
      slot.frame.store(0, std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_release);
      slot.atMs.store(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                      std::memory_order_relaxed);
      slot.frame.store(frame.frameNumber, std::memory_order_release);
    }
    const auto config = std::atomic_load_explicit(
        &programOutputConfiguration_, std::memory_order_acquire);
    if (config) {
      senderDestinations = config->destinations;
      senderSettings = config->settings;
      senderExpectsAudio = config->expectsAudio;
    }
    const bool destinationsChanged = senderDestinations != lastVideoOutDestinations_;
    if (!bufferedFrameAvailable && !destinationsChanged) return;
    lastVideoOutDestinations_ = senderDestinations;
    if (bufferedFrameAvailable) {
      if (lastBufferedDeliverySequence_ > 0 && frame.deliverySequence > lastBufferedDeliverySequence_ + 1)
        bufferedOutputSequenceGaps_.fetch_add(frame.deliverySequence - lastBufferedDeliverySequence_ - 1);
      lastBufferedDeliverySequence_ = frame.deliverySequence;
    }
  } else {
  // Block until the compositor publishes a new program frame. The bounded wait
  // is a liveness floor, not a cadence: it lets the tick re-evaluate output
  // state (and deliver a sender stop) when the program is idle.
  {
    std::unique_lock<std::mutex> wait(videoOutWaitMutex_);
    const auto seen = lastVideoOutPublishSeq_;
    videoOutCv_.wait_for(wait, std::chrono::milliseconds(20), [&] {
      return programPublishSeq_.load(std::memory_order_acquire) != seen;
    });
    lastVideoOutPublishSeq_ = programPublishSeq_.load(std::memory_order_acquire);
  }
  {
    std::lock_guard<std::mutex> lock(coreMutex);
    ScopedLockHoldTimer holdTimer("video.gather", LockHoldGuardrail::kDefaultBudgetUs);
    const bool outputsWanted = !outputDestinations_.empty() || virtualCameraEnabled_ ||
                               recordingStatus_ == "recording" || recordingStatus_ == "warning";
    // The Zoom feed (#1538 phase 2) takes Program from this tick too.
    const bool feedWanted = zoomFeed_ && zoomFeed_->live();
    const bool wanted = outputsWanted || feedWanted;
    feedOnlyTick = feedWanted && !outputsWanted && !senderSyncActive_.load(std::memory_order_acquire);
    // Count Program frames replaced before this tick copied the latest one.
    // programPublishSeq_ is bumped under coreMutex together with
    // lastProgramFrame_, so the value read here belongs to the frame copied
    // below. Counted only while an output is wanted; the sequence is tracked
    // regardless so an idle stretch is never counted when outputs return.
    {
      const uint64_t publishSeq = programPublishSeq_.load(std::memory_order_acquire);
      if (wanted) {
        videoOutputCoalescedFrames_.fetch_add(
            coalescedProgramFrames(lastVideoOutCopiedPublishSeq_, publishSeq),
            std::memory_order_relaxed);
      }
      lastVideoOutCopiedPublishSeq_ = publishSeq;
    }
    // Keep ticking one more time after the last destination goes away: the
    // senders are STOPPED by a sync() carrying no destinations, so returning
    // early the instant outputs clear would strand a live stream running.
    if (!wanted && !senderSyncActive_.load(std::memory_order_acquire)) {
      return;
    }
    // EDGE-TRIGGERED on a new program frame, and this is what makes the tick
    // correct rather than lucky (see the CV wait above). A 60Hz sampler reading
    // a 60Hz producer is the frame-pairing problem the Zoom ingest synchroniser
    // exists to fix, and it measured as a 51.7fps recording of a 60fps program.
    //
    // A DESTINATION CHANGE also has to get through, even with no new frame: the
    // senders are started and STOPPED by sync(), so gating purely on frames
    // would strand a live stream running after outputs clear.
    const bool newFrame = lastProgramFrame_.frameNumber != lastVideoOutFrameNumber_;
    const bool destinationsChanged = outputDestinations_ != lastVideoOutDestinations_;
    if (!newFrame && !destinationsChanged) {
      return;
    }
    lastVideoOutFrameNumber_ = lastProgramFrame_.frameNumber;
    lastVideoOutDestinations_ = outputDestinations_;
    senderDestinations = outputDestinations_;
    senderSettings = outputDestinationSettings_;
    // An explicit matrix owns the stream audio clock even when every send is
    // muted. Keep the PCM track alive with silence instead of reopening FFmpeg.
    senderExpectsAudio = audioRoutingSynced_;
    // Carries preview/dims/frameNumber/warnings, so a compositor with no NV12
    // tap still submits exactly what the old path submitted.
    frame = lastProgramFrame_;
  }
  }
  std::lock_guard<std::mutex> lock(videoOutputMutex_);
  int tapWidth = 0;
  int tapHeight = 0;
  std::shared_ptr<const std::vector<std::uint8_t>> latestProgramNv12;
  if (buffered) {
    // The packet owns the NV12 produced from this exact GPU frame. Never pair
    // delayed metadata with the legacy untagged latest-frame tap.
    latestProgramNv12 = frame.programNv12Shared;
    tapWidth = frame.programNv12Width;
    tapHeight = frame.programNv12Height;
    if (bufferedFrameAvailable) {
      std::lock_guard<std::mutex> tapLock(programNv12Mutex_);
      latestProgramNv12_ = latestProgramNv12;
      latestProgramNv12Width_ = tapWidth;
      latestProgramNv12Height_ = tapHeight;
    }
  } else if (modules_.compositor->takeVcamNv12Shared(latestProgramNv12, tapWidth, tapHeight)) {
    std::lock_guard<std::mutex> tapLock(programNv12Mutex_);
    latestProgramNv12_ = latestProgramNv12;
    latestProgramNv12Width_ = tapWidth;
    latestProgramNv12Height_ = tapHeight;
  } else {
    std::lock_guard<std::mutex> tapLock(programNv12Mutex_);
    latestProgramNv12 = latestProgramNv12_;
    tapWidth = latestProgramNv12Width_;
    tapHeight = latestProgramNv12Height_;
  }
  if (latestProgramNv12 && !latestProgramNv12->empty() && tapWidth > 0 && tapHeight > 0) {
    frame.programNv12Width = tapWidth;
    frame.programNv12Height = tapHeight;
    frame.programNv12Shared = latestProgramNv12;
  }
  // NDI graphics key: the key that was rendered WITH this Program frame. With
  // a Program buffer, `frame` is the delayed frame and its frameNumber picks
  // the matching readback from the compositor's ring, so graphics never lead
  // Program by the buffer depth. No fresh readback for 250 ms (rig failure,
  // Map failures, render stall) stamps a transparent key marked stale: the
  // sender reports key-stale instead of holding the last graphic on air.
  if (std::find(senderDestinations.begin(), senderDestinations.end(),
                std::string(modules::kNdiGraphicsKeyDestination)) != senderDestinations.end()) {
    modules::GraphicsKeySelection keySelection;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (modules_.compositor->selectGraphicsKey(frame.frameNumber, nowMs, keySelection)) {
      modules::stampGraphicsKey(frame, keySelection, transparentGraphicsKey_);
    }
  }
  if (!buffered) frame.timelineTimestamp100ns = monotonic100ns();
  const bool programSubmitted = !buffered || bufferedFrameAvailable;
  // The Zoom feed's picture (#1538 phase 2): the same Program NV12 tap every
  // output reads, with the frame's timeline stamp (the feed's audio carries the
  // matching tick stamp). A latest-wins hand-off; the feed's writer thread does
  // the 30 fps pick and the I420 conversion, never this tick or coreMutex.
  if (programSubmitted && zoomFeed_ && frame.programNv12Shared) {
    if (auto outbound = zoomFeed_->outbound()) {
      outbound->offerVideo(frame.programNv12Shared, frame.programNv12Width, frame.programNv12Height,
                           frame.timelineTimestamp100ns);
    }
  }
  // Trial (L2 landing C1): the frame every output below reads, buffered packet
  // or not, carries the marked fallback thumbnail. Licensed: one atomic load.
  markOutputThumbnailForTrial(frame);
  // P2 launch window: a Program frame reaching an output closes it.
  if (programSubmitted && !senderDestinations.empty()) closeOutputWatermarkLaunchWindow();
  if (programSubmitted) modules_.encoder->submit(frame);

  // ISO video is NOT submitted here. It used to be, gated on `programSubmitted`
  // — which made this Program-paced tick a second, independent 60Hz sampler
  // reading the render thread's 60Hz ISO publication. Two free-running 60Hz
  // clocks beat against each other and 15-22% of ISO submissions were rejected
  // as duplicates; a ~240fps source wrote FEWER stem frames than a ~30fps one.
  // ISO now has its own signalled worker driven by frame arrival
  // (renderIsoVideoTick), which also keeps ISO encode entirely off the Program
  // output path (rule 6).

  // Network senders: VIDEO on this cadence. Audio is pushed separately by the
  // audio worker (outputSender->submitAudio) because FFmpeg takes the two
  // through separate inputs. "recording" is an encoder destination, not a sender.
  senderDestinations.erase(
      std::remove(senderDestinations.begin(), senderDestinations.end(), std::string("recording")),
      senderDestinations.end());
  // A tick that runs only for the Zoom feed has no sender to start or stop.
  if (feedOnlyTick) return;
  senderSyncActive_.store(!senderDestinations.empty(), std::memory_order_release);
  const auto failOutputSenderSync = [&](const std::string& message) {
    const auto destination =
        std::find(senderDestinations.begin(), senderDestinations.end(), "rtmp") != senderDestinations.end()
            ? "rtmp"
            : !senderDestinations.empty() ? senderDestinations.front() : std::string("stream");
    try {
      modules_.outputSender->fail(destination, message, 0.0);
    } catch (...) {
    }
  };
  try {
    // Pacing follows WALL TIME, never ProgramFrame::frameNumber: a frameNumber
    // clock advanced with the tick rate and pushed a declared 30fps stream at
    // nearly 50, which YouTube accepts and then closes seconds later.
    static const auto outputClockEpoch = std::chrono::steady_clock::now();
    const double outputElapsedMs = static_cast<double>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - outputClockEpoch)
            .count());
    // Carry the audio LAYOUT (never the PCM — that rides submitAudio on the
    // audio worker). The sender bakes its audio input into the FFmpeg argument
    // list, so it has to know on the FIRST sync whether real audio is coming;
    // learning it later means a restart, and a restarted SRT caller is refused
    // by a listener that already accepted one.
    const int declaredChannels = senderExpectsAudio ? 2 : 0;
    // Program buses are canonical 48 kHz. Reading the mutable mixer from the
    // independent video thread would reintroduce an audio-domain data race.
    const int declaredSampleRate = senderExpectsAudio ? 48000 : 0;
    (void)modules_.outputSender->sync(
        senderDestinations, (!buffered || bufferedFrameAvailable) ? &frame : nullptr, outputElapsedMs,
        senderSettings, nullptr, declaredChannels, declaredSampleRate);
    // The shared encoder receives every Program frame. A destination's
    // backpressure state may discard only its own queued packets; it cannot
    // reduce the compositor export cadence for healthy siblings.
  } catch (const std::exception& ex) {
    failOutputSenderSync(std::string("Output sender failed during sync: ") + ex.what());
  } catch (...) {
    failOutputSenderSync("Output sender failed during sync.");
  }
}

// ISO VIDEO OUT, driven by ISO FRAME ARRIVAL.
//
// See the header for why this exists at all. The shape is deliberately the same
// one that fixed Program: WAIT on a publication sequence, then DRAIN everything
// pending. It never samples, so a late wake costs latency and never frames.
//
// Locks: IsoVideoIngress's leaf mutex only, released before encoder submit.
// Never coreMutex, never audioOutputMutex_, so nothing here can delay Program
// production, Program audio or Program playout. Downstream, the async sink's
// writer already gives Program items weighted priority over ISO items, so a
// burst of ISO submissions cannot displace Program work either.
void MediaCore::renderIsoVideoTick() {
  auto submission = isoVideoIngress_.drain();
  if (!submission.empty()) modules_.encoder->submitIsoVideo(submission);
}

void MediaCore::renderAudioOutputTick(std::mutex& coreMutex) {
  // OUTSIDE the lock: blocking on the engine mutex while holding coreMutex is
  // what put this site 8x over its sub-ms budget.
  auto zoomAudio = pollZoomAudioUnlocked();
  auto rosterIds = readZoomRosterIdsUnlocked();
  AudioOutputWorkItem work;
  {
    std::lock_guard<std::mutex> lock(coreMutex);
    // Increment 6 guardrail: gather/publish are the worker's only coreMutex
    // holds and are budgeted sub-ms â€” the long DSP/IO span below runs under
    // audioOutputMutex_ only. An over-budget hold here means blocking work
    // crept back under the big lock.
    ScopedLockHoldTimer holdTimer("audio.gather", LockHoldGuardrail::kDefaultBudgetUs);
    work = gatherAudioOutputWork(std::move(zoomAudio), std::move(rosterIds));
  }
  AudioOutputResults results;
  {
    std::lock_guard<std::mutex> lock(audioOutputMutex_);
    results = runAudioOutputWork(work);
  }
  audioObservations_.publish(work.controlRevision, [&](auto& observation) {
    captureObservationMemory(observation);
    {
      std::lock_guard<std::mutex> lock(audioOutputMutex_);
      captureAudioObservation(observation, &results);
    }
    return audioObservationBytes(observation);
  });
  {
    std::lock_guard<std::mutex> lock(coreMutex);
    ScopedLockHoldTimer holdTimer("audio.publish", LockHoldGuardrail::kDefaultBudgetUs);
    publishAudioOutputResults(results);
  }
}

// ---- VST host P1 (docs/vst-host-spec.md) ------------------------------------

namespace {
std::string resolvePluginHostExecutablePath() {
  if (const char* fromEnv = std::getenv("COREVIDEO_PLUGIN_HOST_PATH"); fromEnv != nullptr && fromEnv[0] != '\0') {
#if !defined(_WIN32)
    // A shipped core: only a host inside its own bundle (ShippedBuildPolicy.h).
    return modules::posix_exec::acceptHelperEnvironmentPath(fromEnv);
#else
    return fromEnv;
#endif
  }
#ifdef _WIN32
  char modulePath[MAX_PATH] = {};
  if (::GetModuleFileNameA(nullptr, modulePath, MAX_PATH) > 0) {
    std::string path(modulePath);
    const auto slash = path.find_last_of("\\/");
    if (slash != std::string::npos) {
      const std::string sibling = path.substr(0, slash + 1) + "corevideo-plugin-host.exe";
      if (::GetFileAttributesA(sibling.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return sibling;
      }
    }
  }
#endif
  return {};
}
}  // namespace

void MediaCore::startPluginHostScan() {
  {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    if (pluginHostScanInFlight_) {
      return;
    }
    pluginHostScanInFlight_ = true;
    pluginHostStatus_ = "scanning";
  }

  // Detached: process spawn + directory walk can take hundreds of ms â€” never
  // inside cmd.handle's coreMutex budget. MediaCore lives for the process
  // lifetime, so capturing `this` is safe.
  std::thread([this] {
    const auto exePath = resolvePluginHostExecutablePath();
    std::string status;
    std::vector<PluginHostPluginInfo> plugins;
    if (exePath.empty()) {
      status = "absent";
    } else {
      const auto output = runPluginHostScan(exePath);
      if (output.empty()) {
        status = "error";
      } else {
        plugins = parsePluginScanOutput(output);
        status = "probing";
      }
    }

    {
      std::lock_guard<std::mutex> lock(pluginHostMutex_);
      pluginHostPlugins_ = plugins;
      pluginHostStatus_ = status;
      if (status != "probing") {
        pluginHostScanInFlight_ = false;
        return;
      }
    }

    // P2a: probe each plugin in ITS OWN host process (one crashing plugin
    // cannot poison the rest â€” nonzero exit IS the fail verdict), publishing
    // verdicts incrementally so the browser fills in as probes complete.
    // Still on this detached thread â€” never inside a lock domain.
    for (size_t index = 0; index < plugins.size(); ++index) {
      const auto probeOutput = runPluginHostProcess(exePath, {"--probe", plugins[index].id});
      const auto verdict = parsePluginProbeResult(probeOutput);

      std::lock_guard<std::mutex> lock(pluginHostMutex_);
      if (index < pluginHostPlugins_.size() && pluginHostPlugins_[index].id == plugins[index].id) {
        pluginHostPlugins_[index].probe = verdict.pass ? "pass" : "fail";
        if (!verdict.vendor.empty() && pluginHostPlugins_[index].vendor.empty()) {
          pluginHostPlugins_[index].vendor = verdict.vendor;
        }
        // P2c: the audio classes are what "vst:<name>" insert names select.
        pluginHostPlugins_[index].classNames = verdict.classNames;
      }
    }

    {
      std::lock_guard<std::mutex> lock(pluginHostMutex_);
      pluginHostStatus_ = "ready";
      pluginHostScanInFlight_ = false;
    }
    // A2: saved states pushed BEFORE the scan resolved (the shell restores
    // them at startup) can resolve now — inject any still pending.
    injectPendingVstStates();
  }).detach();
}

namespace {
int64_t pluginHostSteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}  // namespace

void MediaCore::ensurePluginHostServeStarted() {
  bool expected = false;
  if (!pluginHostServeStarting_.compare_exchange_strong(expected, true)) {
    return;  // starter already ran (or is running)
  }
  // A1: respawns ride the house backoff ladder (5→10→20→40→60s, give up after
  // 5 consecutive failed retries) so a crash-on-load plugin cannot hot-loop
  // CreateProcess during a show. The policy lives under pluginHostMutex_ — a
  // tiny leaf the worker already takes per tick in resolveVstInsertForWorker.
  bool allowed = false;
  {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    allowed = pluginHostRespawnPolicy_.requestStart(pluginHostSteadyNowMs());
    if (!allowed && pluginHostRespawnPolicy_.gaveUp() && !pluginHostGaveUpAnnounced_) {
      pluginHostGaveUpAnnounced_ = true;
      ::corevideo::core::nativeLogf("[plugin-host] serve respawn GAVE UP after %d consecutive failures; VST inserts "
                   "stay BYPASSED (audio unprocessed) until the plug-in is re-selected\n",
                   pluginHostRespawnPolicy_.consecutiveFailures());
    }
  }
  if (!allowed) {
    pluginHostServeStarting_.store(false, std::memory_order_release);
    return;
  }
  // Detached: CreateProcess + kernel-object setup never runs in the audio
  // worker; the worker bypasses until ready() flips.
  std::thread([this] {
    const auto exePath = resolvePluginHostExecutablePath();
    bool launched = false;
    if (!exePath.empty()) {
      launched = pluginHostClient_.start(
          exePath, "serve-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    }
    {
      std::lock_guard<std::mutex> lock(pluginHostMutex_);
      pluginHostRespawnPolicy_.onLaunchResult(pluginHostSteadyNowMs(), launched);
    }
    if (!launched) {
      ::corevideo::core::nativeLogf("[plugin-host] serve launch FAILED (%s)\n",
                   exePath.empty() ? "corevideo-plugin-host.exe not found" : exePath.c_str());
    } else {
      // A2: every fresh host generation (first launch AND respawns) gets the
      // saved states re-pushed — a respawned host must not run default state.
      injectPendingVstStates();
    }
    // Allow a new starter after launch failure or a later isolated-host exit.
    // The audio worker observes ready()==false and requests a replacement;
    // program audio stays fail-open while that happens.
    pluginHostServeStarting_.store(false, std::memory_order_release);
  }).detach();
}

void MediaCore::openVstPluginEditor(const rpc::Json& command) {
  const std::string selectionName = command.getString("selection");
  const std::string query = vstSelectionQueryFromInsertName(selectionName);
  if (query.empty()) {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    pluginHostInsertError_ = "cannot open controls: no VST3 plug-in selected";
    return;
  }
  {
    // Operator action: clicking "Open controls" resets the respawn ladder so a
    // gave-up host is always recoverable without an app restart (spec A1).
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    pluginHostRespawnPolicy_.reset();
    pluginHostGaveUpAnnounced_ = false;
  }
  const VstInsertSelection selection = resolveVstInsertForWorker(query);
  if (!selection.resolved) return;
  if (pluginHostClient_.ready() && pluginHostClient_.hostAlive()) {
    pluginHostClient_.requestEditor(selection.bundleId, selection.className);
    return;
  }
  ensurePluginHostServeStarted();
  // Opening controls is control-plane work, never the audio worker. Give the
  // isolated host a short launch window and then signal its dedicated editor
  // event; audio continues fail-open throughout.
  std::thread([this, selection] {
    for (int attempt = 0; attempt < 40; ++attempt) {
      if (pluginHostClient_.ready() && pluginHostClient_.hostAlive()) {
        pluginHostClient_.requestEditor(selection.bundleId, selection.className);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    pluginHostInsertError_ = "isolated VST3 host did not start for the editor";
  }).detach();
}

void MediaCore::setVstInsertParam(const rpc::Json& command) {
  const std::string selectionName = command.getString("selection");
  const std::string query = vstSelectionQueryFromInsertName(selectionName);
  if (query.empty()) {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    pluginHostInsertError_ = "cannot set a parameter: no VST3 plug-in selected";
    return;
  }
  const auto paramId = static_cast<uint32_t>(command.getNumber("paramId", 0));
  double normalized = command.getNumber("normalized", 0.0);
  normalized = std::max(0.0, std::min(1.0, normalized));
  const VstInsertSelection selection = resolveVstInsertForWorker(query);
  if (!selection.resolved) {
    return;  // resolveVstInsertForWorker already surfaced the loud error
  }
  if (!pluginHostClient_.ready() || !pluginHostClient_.hostAlive() ||
      !pluginHostClient_.setParam(selection.bundleId, selection.className, paramId, normalized)) {
    // No silent drops: the host is down — kick the (backoff-gated) respawn so
    // the next slider move lands; saved state restores the value either way.
    ensurePluginHostServeStarted();
  }
}

rpc::Json MediaCore::getVstInsertState(const rpc::Json& command) {
  const std::string selectionName = command.getString("selection");
  const std::string query = vstSelectionQueryFromInsertName(selectionName);
  const auto failed = [](const std::string& message) {
    return rpc::Json(rpc::Json::Object{{"error", message}});
  };
  if (query.empty()) {
    return failed("cannot capture state: no VST3 plug-in selected");
  }
  const VstInsertSelection selection = resolveVstInsertForWorker(query);
  if (!selection.resolved) {
    return failed(selection.error);
  }
  if (!pluginHostClient_.ready() || !pluginHostClient_.hostAlive()) {
    return failed("isolated VST3 host is not running");
  }
  std::vector<uint8_t> blob;
  std::string error;
  if (!pluginHostClient_.getState(selection.bundleId, selection.className, &blob, &error)) {
    return failed(error.empty() ? "state capture failed" : error);
  }
  return rpc::Json(rpc::Json::Object{
      {"stateBase64", modules::base64Encode(blob.data(), blob.size())},
      {"bytes", static_cast<double>(blob.size())},
  });
}

void MediaCore::setVstInsertState(const rpc::Json& command) {
  const std::string selectionName = command.getString("selection");
  const std::string query = vstSelectionQueryFromInsertName(selectionName);
  const std::string stateBase64 = command.getString("stateBase64");
  if (query.empty()) {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    pluginHostInsertError_ = "cannot restore state: no VST3 plug-in selected";
    return;
  }
  std::vector<uint8_t> blob = modules::base64Decode(stateBase64);
  if (blob.empty() && !stateBase64.empty()) {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    pluginHostInsertError_ = "saved state for '" + query + "' is not valid base64; restore skipped";
    ::corevideo::core::nativeLogf("[plugin-host] %s\n", pluginHostInsertError_.c_str());
    return;
  }
  {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    VstSavedState& saved = vstSavedStates_[query];
    saved.blob = std::move(blob);
    saved.injectedHostGeneration = 0;  // new blob: every generation needs it
  }
  // Immediate attempt when the host is already running; otherwise the scan /
  // serve-launch triggers retry it. Detached: injection does state round
  // trips (ms-to-seconds when the host must load the plugin first).
  std::thread([this] { injectPendingVstStates(); }).detach();
}

void MediaCore::injectPendingVstStates() {
  if (!pluginHostClient_.ready() || !pluginHostClient_.hostAlive()) {
    return;  // retried on the next launch/scan trigger
  }
  const int64_t hostGeneration = pluginHostClient_.startCount();
  struct PendingInjection {
    std::string query;
    std::vector<uint8_t> blob;
  };
  std::vector<PendingInjection> pending;
  {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    for (auto& [query, saved] : vstSavedStates_) {
      if (saved.injectedHostGeneration != hostGeneration && !saved.blob.empty()) {
        pending.push_back({query, saved.blob});
      }
    }
  }
  for (auto& entry : pending) {
    const VstInsertSelection selection = resolveVstInsertForWorker(entry.query);
    if (!selection.resolved) {
      continue;  // scan not ready yet — the scan-complete trigger retries
    }
    std::string error;
    if (pluginHostClient_.setState(selection.bundleId, selection.className, entry.blob, &error)) {
      std::lock_guard<std::mutex> lock(pluginHostMutex_);
      auto found = vstSavedStates_.find(entry.query);
      if (found != vstSavedStates_.end()) {
        found->second.injectedHostGeneration = hostGeneration;
      }
    } else {
      // LOUD: restore failure = chip status via serve.lastError, never a
      // silent default state.
      std::lock_guard<std::mutex> lock(pluginHostMutex_);
      pluginHostInsertError_ = "saved state restore for '" + entry.query + "' failed: " + error;
      ::corevideo::core::nativeLogf("[plugin-host] %s\n", pluginHostInsertError_.c_str());
    }
  }
}

VstInsertSelection MediaCore::resolveVstInsertForWorker(const std::string& query) {
  VstInsertSelection selection;
  bool kickScan = false;
  {
    std::lock_guard<std::mutex> lock(pluginHostMutex_);
    selection = resolveVstInsertSelection(query, pluginHostPlugins_);
    pluginHostInsertError_ = selection.resolved ? std::string{} : selection.error;
    if (selection.resolved) {
      // A NEW selection is an operator action: reset the respawn ladder so a
      // crash-looped previous plug-in never blocks trying a different one.
      const std::string selectionKey = selection.bundleId + "\x1f" + selection.className;
      if (selectionKey != pluginHostLastSelectionKey_) {
        pluginHostLastSelectionKey_ = selectionKey;
        pluginHostRespawnPolicy_.reset();
        pluginHostGaveUpAnnounced_ = false;
      }
    }
    if (!selection.resolved && pluginHostStatus_ == "absent" && !pluginHostScanAutoKicked_) {
      // No scan has ever run but the operator named a plugin: kick ONE scan
      // (async, detached) so the insert self-heals once results land.
      pluginHostScanAutoKicked_ = true;
      kickScan = true;
    }
  }
  if (kickScan) {
    startPluginHostScan();
  }
  if (!selection.resolved) {
    // Rate-capped (~5s at the 50Hz worker): loud, not spammy.
    static std::atomic<int> s_resolveLogTick{0};
    if (s_resolveLogTick.fetch_add(1, std::memory_order_relaxed) % 250 == 0) {
      ::corevideo::core::nativeLogf("[plugin-host] vst insert BYPASSED: %s\n", selection.error.c_str());
    }
  }
  return selection;
}

rpc::Json MediaCore::pluginHostState() const {
  std::lock_guard<std::mutex> lock(pluginHostMutex_);
  rpc::Json::Array plugins;
  for (const auto& plugin : pluginHostPlugins_) {
    rpc::Json::Array classNames;
    for (const auto& className : plugin.classNames) {
      classNames.emplace_back(className);
    }
    plugins.emplace_back(rpc::Json::Object{
        {"id", plugin.id},
        {"name", plugin.name},
        {"vendor", plugin.vendor},
        {"probe", plugin.probe},
        {"classNames", classNames},
    });
  }
  // P2c failure honesty: a core-side selection error (typo'd insert name, no
  // scan) outranks the host-side status; otherwise report what the host
  // actually did (active plugin, or its load/process error). A respawn
  // give-up outranks both — the insert is auto-bypassed and only an operator
  // action recovers it, so the message must never be masked (it is DERIVED
  // from policy state here, not stored, because the worker rewrites
  // pluginHostInsertError_ every tick).
  std::string lastError =
      !pluginHostInsertError_.empty() ? pluginHostInsertError_ : pluginHostClient_.lastError();
  if (pluginHostRespawnPolicy_.gaveUp()) {
    lastError = "isolated VST3 host crashed repeatedly; plug-in bypassed — re-select it or "
                "reopen its controls to retry";
  }
  // A2: the published param surface, generation-gated — the Json array is
  // rebuilt ONLY when the host bumped a param generation (list change or an
  // actual value change), never per snapshot tick. Callers hold
  // pluginHostMutex_ (this function), which guards the cache members.
  const modules::VstPublishedParams publishedParams = pluginHostClient_.params();
  if (publishedParams.listGeneration != cachedVstParamsListGeneration_ ||
      publishedParams.valuesGeneration != cachedVstParamsValuesGeneration_) {
    cachedVstParamsListGeneration_ = publishedParams.listGeneration;
    cachedVstParamsValuesGeneration_ = publishedParams.valuesGeneration;
    rpc::Json::Array paramsJson;
    paramsJson.reserve(publishedParams.entries.size());
    for (const auto& param : publishedParams.entries) {
      paramsJson.emplace_back(rpc::Json::Object{
          {"id", static_cast<double>(param.id)},
          {"title", param.title},
          {"units", param.units},
          {"display", param.display},
          {"stepCount", static_cast<double>(param.stepCount)},
          {"normalized", param.normalized},
      });
    }
    cachedVstParamsJson_ = std::move(paramsJson);
  }
  const uint32_t latencySamples = pluginHostClient_.latencySamples();
  return rpc::Json::Object{
      {"status", pluginHostStatus_},
      {"plugins", plugins},
      // P2b-2: the live serve transport, when running.
      {"serve", rpc::Json::Object{
                    {"running", pluginHostClient_.ready() && pluginHostClient_.hostAlive()},
                    {"exchanges", static_cast<double>(pluginHostClient_.exchanges())},
                    {"deadlineMisses", static_cast<double>(pluginHostClient_.deadlineMisses())},
                    {"activePlugin", pluginHostClient_.activePlugin()},
                    {"statusCode", static_cast<double>(pluginHostClient_.statusCode())},
                    {"lastError", lastError},
                    {"editorStatusCode", static_cast<double>(pluginHostClient_.editorStatusCode())},
                    {"editorActivePlugin", pluginHostClient_.editorActivePlugin()},
                    {"editorLastError", pluginHostClient_.editorLastError()},
                    // A3: the active plugin's reported latency (0 = none) —
                    // feeds the per-insert badge and the PTS compensation.
                    {"latencySamples", static_cast<double>(latencySamples)},
                    {"latencyMs", static_cast<double>(latencySamples) / 48.0},
                    // A2: generic param surface for the ACTIVE selection.
                    {"paramPluginClass", publishedParams.pluginClass},
                    {"paramTotalCount", static_cast<double>(publishedParams.totalCount)},
                    {"paramListGeneration", static_cast<double>(publishedParams.listGeneration)},
                    {"paramValuesGeneration", static_cast<double>(publishedParams.valuesGeneration)},
                    {"params", cachedVstParamsJson_},
                    // A1: respawn backoff telemetry (attempts = consecutive
                    // failed respawns; gaveUp = auto-bypassed until reset).
                    {"respawn", rpc::Json::Object{
                                    {"attempts", static_cast<double>(
                                                     pluginHostRespawnPolicy_.consecutiveFailures())},
                                    {"gaveUp", pluginHostRespawnPolicy_.gaveUp()},
                                }},
                }},
  };
}


}  // namespace corevideo::core
