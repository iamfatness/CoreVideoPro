#pragma once
#include "modules/SourceVideoDemand.h"
#include "modules/MonitorDeliveryEvidence.h"
#include "compositor/ScopeRoi.h"
#include "compositor/LowerThirdAppearance.h"
#include "compositor/OutputWatermark.h"
#include "graphics/GraphicsPreparedResource.h"
#include "graphics/GraphicsMotion.h"

#include "contracts/Lifecycle.h"
#include "modules/ProgramAacEncoder.h"
#include "modules/GpuVideoFrame.h"
#include "modules/CpuSourceGpuView.h"

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace corevideo::graphics { struct GraphicsTemplateInput; struct GraphicsAsset; }
namespace corevideo::modules {
struct MultiviewEncodeTap;
class CpuSourcePreparation;
class CapturePresentationWindow;
class ReadyCapturePublication;
struct D3DVideoConsumer;  // D3DVideoFrame.h (Windows D3D11 only)

enum class CaptureLivenessState : uint8_t { Unreported, Live, Lost };

enum class CaptureLossReason : uint8_t {
  None, DeviceRemoved, DeviceInvalidated, StreamError, EndOfStream,
  ReaderFailed, ShellReaderLost, ShellStopped
};

struct CaptureLiveness {
  CaptureLivenessState state = CaptureLivenessState::Unreported;
  bool cadenceTrusted = false;
  int64_t lastSampleNs = 0;
  int64_t lostAtNs = 0;
  CaptureLossReason reason = CaptureLossReason::None;
};

struct VideoFrame {
  std::string participantId;
  int width = 0;
  int height = 0;
  // Natural uncropped source dimensions. These can differ from pixelWidth /
  // pixelHeight when a capture or preview path delivers a downscaled frame.
  // Framing and pan/zoom use these dimensions so source XY is resolved against
  // the original feed, not a preview-sized intermediate crop.
  int naturalWidth = 0;
  int naturalHeight = 0;
  int64_t timestampMs = 0;
  // Optional decoded pixel payload. When present, `pixels` holds tightly packed
  // BGRA bytes for a `pixelWidth` x `pixelHeight` image with `pixelStride` bytes
  // per row. The buffer is shared so VideoFrame stays cheap to copy as it flows
  // through pollVideoFrames -> render plan -> compositor. When empty, callers
  // fall back to the synthetic solid-color slate keyed by participantId.
  std::shared_ptr<const std::vector<uint8_t>> pixels;
  int pixelWidth = 0;
  int pixelHeight = 0;
  int pixelStride = 0;
  int64_t frameId = 0;
  // Optional I420 (YUV 4:2:0 planar, full-range BT.709) payload. When present,
  // the GPU compositor uploads the Y/U/V planes to single-channel textures and
  // converts to RGB in the pixel shader (no CPU per-pixel I420->BGRA convert).
  // Planes are tightly packed: Y (i420Width*i420Height) then U then V
  // ((i420Width/2)*(i420Height/2) each). i420Width/i420Height are the (even)
  // luma dimensions. Carried alongside `pixels` above; a frame may carry either
  // representation (Zoom participants now flow through as I420 so the convert
  // happens on the GPU).
  std::shared_ptr<const std::vector<uint8_t>> i420;
  int i420Width = 0;
  int i420Height = 0;
  // Color-space hints for the GPU YUV->RGB conversion of the I420 payload.
  // Defaults preserve the historical Zoom behavior (full-range BT.709). The
  // native UVC capture adapter sets these from the negotiated Media Foundation
  // media type (cameras typically deliver limited-range/studio-swing YUV, and
  // SD devices are BT.601) so the compositor shader expands the range and picks
  // the matrix per frame instead of washing out camera blacks.
  bool i420FullRange = true;
  bool i420Bt601 = false;
  std::shared_ptr<const GpuVideoFrame> gpuPixels;
  // Resolved after authoritative source reserve/guest trim selection. The CPU
  // descriptor only holds a weak GPU publication, so ISO cannot pin the pool.
  std::shared_ptr<CpuSourceGpuView> preparedGpu;
  // Bounded capture-owned arrivals for a scheduled selection inside Program's
  // existing preparation interval. Neither the shell nor ISO consumes it.
  std::shared_ptr<CapturePresentationWindow> capturePresentation;
  std::shared_ptr<ReadyCapturePublication> readyCapture;
  // Same source identity in a separate optional pool. Monitor requests must
  // never retain the production capture lease while waiting for their worker.
  std::shared_ptr<const GpuVideoFrame> monitorGpuPixels;
  // Native capture identity/time, retained across independent representations.
  // Zero means a legacy source whose timeline is stamped at gather.
  uint64_t sourceEpoch = 0;
  uint64_t sourceGeneration = 0;  // Authoritative Zoom roster or source-bus video incarnation.
  int64_t captureTimestamp100ns = 0;
  // #1669: nonzero when Program presents this (earlier) capture arrival in place
  // of the scheduled one, which was late: the frame id it stands in for. The
  // admission evidence reports it as "held" / "capture-arrival-late" (#1038).
  int64_t captureHeldForFrameId = 0;
  CaptureLiveness captureLiveness;
  [[nodiscard]] bool hasGpuPixels() const {
    return gpuPixels && gpuPixels->width > 0 && gpuPixels->height > 0;
  }
  [[nodiscard]] bool hasContent() const { return hasPixels() || hasI420() || hasGpuPixels(); }
  [[nodiscard]] bool hasPixels() const {
    return pixels && pixelWidth > 0 && pixelHeight > 0 && pixelStride >= pixelWidth * 4 &&
           pixels->size() >= static_cast<size_t>(pixelStride) * static_cast<size_t>(pixelHeight);
  }
  [[nodiscard]] bool hasI420() const {
    if (!i420 || i420Width <= 0 || i420Height <= 0) {
      return false;
    }
    if ((i420Width & 1) != 0 || (i420Height & 1) != 0) {
      return false;
    }
    const size_t yLen = static_cast<size_t>(i420Width) * static_cast<size_t>(i420Height);
    return i420->size() >= yLen + (yLen / 4) * 2;
  }
};

// One selected ISO source's video for a single encoder tick (ISO-1). Carries a
// zero-copy VideoFrame (the frame's I420/BGRA payload is a shared_ptr, so this
// whole struct is cheap to copy across the coreMutex → audio worker → async
// encoder thread hops — NO pixel copy under any lock). `sourceId` is the
// canonical ISO id (`zoom:<pid>` today; `capture:<id>` in ISO-3); `displayName`
// is informational (the authoritative roster name + file path are assigned at
// recording start on the RecordingSessionRequest).
struct IsoSourceVideoFrame {
  std::string sourceId;
  std::string displayName;
  VideoFrame frame;
  // Submission time in the same steady-clock/100ns domain as ProgramFrame and
  // IsoSourceAudio. The async writer must stamp media from capture/submission
  // time, never from however long this source waited behind other ISO encoders.
  int64_t timelineTimestamp100ns = 0;
};

// One selected ISO source's RAW-STEM audio for a single encoder tick (ISO-2).
// `pcm` is the source's isolated, interleaved float PCM in [-1, 1] tapped
// PRE-channel-strip-DSP and PRE-bus-mix (owner decision: raw stems for post) —
// resampled to the recording bus rate at gather but otherwise untouched. When
// the source delivered NO audio this tick (Zoom gates non-active speakers), the
// entry is submitted with an EMPTY `pcm`/`frameCount == 0`: the sink then
// silence-fills that stem to its epoch-anchored expected sample position so the
// stem stays time-aligned to program and never drifts (spec §2c). `sourceId`
// maps to the same per-source ISO writer as the video (`zoom:<pid>`).
struct IsoSourceAudio {
  std::string sourceId;
  std::vector<float> pcm;  // interleaved; size == frameCount * channels (may be empty)
  int frameCount = 0;
  int channels = 0;
  int sampleRate = 48000;
  // Capture/submission time on std::chrono::steady_clock, expressed as 100ns
  // ticks since that clock's epoch. The encoder is asynchronous: using the
  // writer-thread processing time turns queue latency into muxed silence and
  // makes ISO files longer than Program under multi-encoder load. Zero is
  // accepted for direct/test callers and makes the sink sample its clock.
  int64_t timelineTimestamp100ns = 0;
  // #1030: the source has LEFT (a Zoom participant no longer in the meeting
  // roster). The sink must not silence-fill a departed source's stem: that
  // grew the file forever and, with no sibling video, wedged the writer. Real
  // PCM is still written if any arrives; a source that returns resumes its
  // stem and the clock bridges the gap with silence at that point.
  bool departed = false;
};

struct AudioFrame {
  std::string participantId;
  int sampleRate = 48000;
  int channels = 1;
  int64_t timestampMs = 0;
  int sampleCount = 960;
  double rmsLevel = 0.0;
  double peakLevel = 0.0;
  double noiseFloorDb = -60.0;
  bool voiceActive = true;
  // Zoom raw audio arrives as 10 ms SDK packets while the program mixer runs
  // on a 20 ms clock. Those independent clocks need a permanent one-tick
  // cushion, just like Zoom video keeps a one-frame sync cushion. Producers
  // that set this flag opt into full-tick priming in steadyAudioFrameFeed;
  // local/media/capture sources keep their existing zero-latency behavior.
  bool requiresSteadyFeedPriming = false;
  // Optional interleaved float PCM payload in full-scale range [-1, 1] with
  // `channels` channels (so `pcm.size()` is `sampleCount * channels` when
  // present). When non-empty, the audio DSP core measures real RMS/peak from
  // these samples; when empty, callers fall back to the `rmsLevel`/`peakLevel`
  // metadata above. Defaulted empty so every existing producer stays valid.
  std::vector<float> pcm;
};

struct AudioParticipantMixMetrics {
  std::string participantId;
  int inputLevel = 0;
  int outputLevel = 0;
  int gainDb = 0;
  double rmsLevel = 0.0;
  double peakLevel = 0.0;
  double noiseFloorDb = -60.0;
  bool noiseSuppressionActive = false;
  bool limiterActive = false;
  bool underrunDetected = false;
  bool clippingDetected = false;
  bool silenceDetected = false;
  bool muted = false;
  int64_t avSyncOffsetMs = 0;
  int64_t timingDriftMs = 0;
  int64_t framesMixed = 0;
  std::string status = "idle";
};

struct AudioMixMetrics {
  std::string status = "idle";
  int masterLevel = 0;
  double loudnessLufs = -60.0;
  bool limiterActive = false;
  int64_t mixedFrameCount = 0;
  int participantCount = 0;
  int underrunCount = 0;
  int clippingCount = 0;
  int silenceCount = 0;
  int64_t maxAbsAvSyncOffsetMs = 0;
  std::vector<AudioParticipantMixMetrics> participants;
  std::vector<std::string> warnings;
  std::string summary = "Audio mix idle.";
};

struct ProgramFramePreviewPixels {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> bgra;
};

struct ProgramFrameSharedTexture {
  // Windows: a keyed-mutex DXGI shared HANDLE in hex. Empty on macOS.
  std::string sharedHandleHex;
  // macOS: the global IOSurface ID of the IOSurface backing the compositor's
  // render target (IOSurfaceGetID; the shell resolves it with IOSurfaceLookup).
  // 0 on Windows. A texture is "present" when EITHER identifier is set — the
  // two are platform-exclusive siblings, never both set.
  uint32_t iosurfaceId = 0;
  int width = 0;
  int height = 0;
  std::string format = "B8G8R8A8_UNORM";
  int64_t frameNumber = 0;
  // Optional in-process encoder metadata; not serialized to the shell.
  std::shared_ptr<std::atomic<int64_t>> publishedFrameNumber;
};

// Per-participant GPU shared texture for the multiview tiles — same keyed-mutex
// shared-handle mechanism as the program texture, but one per participant so the
// WinUI tiles present on the GPU instead of decoding base64 thumbnails on the UI
// thread. (Legacy per-tile path; superseded by the core-composited multiview.)
struct ParticipantSharedTexture {
  std::string participantId;
  std::string sharedHandleHex;
  // macOS only (grading Phase 2, G5): the global IOSurface id of a Metal grade-preview or scope
  // surface. 0 on Windows, where sharedHandleHex is the identity; never both set.
  uint32_t iosurfaceId = 0;
  int width = 0;
  int height = 0;
  std::string format = "B8G8R8A8_UNORM";
  int64_t frameNumber = 0;
  uint64_t sourceEpoch = 0;
  uint64_t sourceGeneration = 0;
};

// One tile of the core-composited multiview grid. Geometry (x,y,w,h) is
// normalized [0,1] against the multiview canvas, mirroring the program layer
// rects, so the WinUI consumer can place click targets through the same
// letterbox transform the single multiview swap chain uses. `slot` is the
// ordered position from the layout command; `activeSpeaker` is baked into the
// texture border in-core (no consumer churn) and surfaced here informationally.
struct MultiviewTileRect {
  std::string sourceId;
  std::string participantId;
  int slot = 0;
  float x = 0.f;
  float y = 0.f;
  float w = 0.f;
  float h = 0.f;
  bool activeSpeaker = false;
  std::string label;
  // Tile semantics for the user-selectable multiviewer layouts. `role` is the
  // cell kind ("pgm" | "pvw" | "source"); `tally` is the source's live status
  // ("pgm" if routed to the program scene, "pvw" if in preview, else "none").
  // The pgm/pvw cells carry role/tally "pgm"/"pvw" and label "Program"/"Preview".
  std::string role = "source";
  std::string tally = "none";
};

struct CompositorRenderPlan;

// gpuNotReady keeps one name on both platforms (owner Q4) but counts different
// events. D3D11: a slot whose GPU work or keyed-mutex copy was not ready when
// delivery or preparation needed it. Metal: a GPU completion that arrived after
// its slot had already been decided without delivery (the schedule's
// lateGpuCompletions), whatever that slot's miss reason was.
enum class ProgramBufferInitializationFailure { None, OutOfMemory, Failed };

struct ProgramBufferDiagnostics {
  ProgramBufferInitializationFailure initializationFailure = ProgramBufferInitializationFailure::None;
  // requestedFrames: the operator's setting. effectiveFrames: the depth Program
  // runs at for the current canvas (#1640: at least 3 above 1080p,
  // modules/ProgramBufferDepth.h); 0 when Program is not buffered.
  int requestedFrames = 3;
  int effectiveFrames = 0;
  int activeFrames = 0;
  int capacity = 0;
  int occupancy = 0;
  uint64_t produced = 0, delivered = 0, underruns = 0, overflows = 0;
  // #1674: missed slots delivered as an explicit repeat of the last picture
  // (ProgramFrame::programBufferHeld), so every output keeps its frame grid.
  uint64_t heldDeliveries = 0;
  // #1674: deliveries across every Program buffer of this run (D3D11; a live
  // resize replaces the buffer and `delivered` starts again with it).
  uint64_t deliveredTotal = 0;
  uint64_t gpuNotReady = 0, deadlineMisses = 0;
  uint64_t displayUnconsumed = 0, displayBusy = 0;
  uint64_t prepared = 0;
  // #1655: taps (1080p NV12 / Program-size NV12) staged late for frames already in
  // flight when an output was armed, and those skipped because delivery was too
  // close (Program shown; that frame went without the tap).
  uint64_t lateNv12 = 0, lateNv12Skipped = 0;
  bool lateNv12Measured = false;  // only the D3D11 Program buffer publishes the two above
  double lastQueueWaitMs = 0, maxQueueWaitMs = 0;
  double lastPreparationMs = 0, maxPreparationMs = 0;
  uint64_t generation = 0;
  std::string status = "unsupported";
  // #1612 live resize (D3D11): canvas changes served without a gap, frames the
  // outputs took from a retiring buffer after its replacement became current,
  // and whether a replacement is being built right now. Cumulative per process
  // (the per-generation counters above restart with each buffer).
  uint64_t liveResizes = 0, retiringFramesTaken = 0;
  bool resizeBuilding = false;
  bool liveResizeMeasured = false;  // the three fields above are published only when set
  // --- Task 7 (additive; D3D11 leaves every field below at its default) ---
  // True only when the producer measures the fields below (the Metal Program
  // buffer). False (D3D11, gated-off Metal) means none of them is published:
  // absent evidence is never reported as a healthy zero.
  bool telemetryMeasured = false;
  // Each missed slot counted once, under one reason (core::ProgramMissReason).
  uint64_t missNeverProduced = 0, missGpuLate = 0, missCompletionPending = 0, missPreparationLate = 0,
           missPublicationLate = 0, missNoCapacity = 0, missGenerationChange = 0, missHostSleep = 0,
           missFailed = 0;
  // The first / most recent miss: slot and camelCase reason ("gpuLate", ...).
  // An empty reason means no miss yet. A host-sleep miss may carry slot -1.
  int64_t firstMissSlot = -1, latestMissSlot = -1;
  std::string firstMissReason, latestMissReason;
  // True only when a real-time scheduling policy was applied to the delivery thread.
  bool realtimePolicyApplied = false;
  uint64_t slotBytes = 0;  // width x height x 4 x slot count of the current generation
  // Delivery-thread wake lateness. Published only when wakeLatenessMeasured.
  bool wakeLatenessMeasured = false;
  double wakeLatenessP99Ms = 0, wakeLatenessMaxMs = 0;
  // --- macOS Stage 2 Task 3 (additive; D3D11 leaves both at 0 and nothing
  // publishes them yet: Task 7 does, only when telemetryMeasured) ---
  // Display exports (delivered slot -> the shell's Program monitor surface)
  // that completed, and that failed or timed out.
  uint64_t displayExported = 0, displayExportFailures = 0;
  // --- macOS Stage 2 review round 1 (R-B5; additive; D3D11 leaves every field
  // below at its default and nothing publishes them unless telemetryMeasured) ---
  // displayBusy split: a Deliver that found the export busy, and one that found
  // a monitor read still in flight on the PGM cell's slot (the lease moved anyway).
  uint64_t displayExportBusy = 0, monitorReadBusy = 0;
  // Display copies still running when the export's 2 s wait ran out (the lease
  // stays held until the copy completes).
  uint64_t displayExportTimeouts = 0;
  // Lease releases of a lease that was not held (must stay 0).
  uint64_t leaseOverReleases = 0;
  // Monitor passes skipped because that kind's in-flight slot was busy.
  uint64_t monitorPassesSkippedMultiview = 0, monitorPassesSkippedPreview = 0, monitorPassesSkippedSheet = 0;
  // Blocking GPU waits on the render thread (waitUntilCompleted and blocking
  // in-flight waits). Must stay 0 while buffered.
  uint64_t renderThreadGpuWaits = 0;
  // Fallback (program_) passes skipped because no in-flight slot was free, by
  // why the render was not buffered: untimed, refused by the schedule, or a
  // resize in progress. The slot they would have produced is a miss with its own reason.
  uint64_t renderPassesSkippedNoInflightUntimed = 0, renderPassesSkippedNoInflightRefused = 0,
           renderPassesSkippedNoInflightGenerationChange = 0;
  // Source uploads that took the transient scratch-texture fallback.
  uint64_t scratchUploads = 0;
  // Age of the multiview PGM cell's picture when it was last drawn (buffer
  // clock). Published only when pgmCellAgeMeasured (a pass drew a picture).
  bool pgmCellAgeMeasured = false;
  double pgmCellAgeMs = 0;
};

struct ProgramSourceAdmission {
  uint64_t requestedLifetime = 0, actualLifetime = 0;
  std::string sourceId, state, reason;
  uint64_t requestedEpoch = 0, actualEpoch = 0;
  int64_t requestedFrameId = 0, actualFrameId = -1;
  int64_t requestedCapture100ns = 0, actualCapture100ns = 0;
  int64_t formatTransitionAgeFrames = -1;
};

// Graphics preparation/adoption evidence. "draw-submitted" records a native draw
// submission, not GPU completion or physical receiver/display delivery.
struct GraphicsFrameFact {
  std::string instanceId;
  uint64_t revision = 0;
  std::string state, reason;
  std::shared_ptr<const graphics::GraphicsPreparedResource> preparedResource;
  std::array<uint8_t,32> requestedContentHash{};
  bool hasRequestedContentHash=false;
  // Optional SHARED reason text (Metal graphics backend G2 review): a raster
  // warning carried by reference so a per-frame fact does not copy it. When
  // set it takes precedence over `reason`. Readers use reasonText().
  std::shared_ptr<const std::string> sharedReason;
  const std::string& reasonText() const { return sharedReason ? *sharedReason : reason; }
  // A "draw-submitted" fact for a graphic drawn in its exit motion (the plan
  // layer's graphicsExiting): GraphicsInstances takes the first one after a Hide
  // as the Program frame its exit started (programExitStartFrame).
  bool exiting = false;
};

// NDI graphics key: one straight-alpha BGRA readback of the graphics-only
// composite, tagged with the compositor frame number that produced it and the
// steady-clock millisecond it was published (GraphicsKeyRing, GraphicsKeyPixels.h).
struct GraphicsKeyFrame {
  std::shared_ptr<const std::vector<uint8_t>> bgra;
  int width = 0;
  int height = 0;
  int64_t frameNumber = -1;
  int64_t publishedMs = 0;
};
// The key chosen for one Program frame. `stale` = no fresh readback within
// kGraphicsKeyStaleAfterMs: send a transparent key, never the last graphic.
struct GraphicsKeySelection {
  GraphicsKeyFrame frame;
  bool stale = false;
  bool exact = false;
};

// The Windows Program NV12 tap (D3DProgramBuffer): every NDI Program fill, the
// virtual camera and the 1080p senders take Program scaled to this size. The
// NDI graphics key is published at the same size (graphicsKeyOutputWidth).
inline constexpr int kProgramNv12TapWidth = 1920;
inline constexpr int kProgramNv12TapHeight = 1080;

struct ProgramFrame {
  int width = 1920;
  int height = 1080;
  int layerCount = 0;
  int64_t frameNumber = 0;
  std::string renderPlanId;
  std::string renderer = "software";
  bool gpuComposed = false;
  std::string health = "live";
  uint32_t programPixelSignature = 0;
  uint32_t renderPlanSignature = 0;
  std::vector<std::string> warnings;
  std::vector<GraphicsFrameFact> graphicsFacts;
  void releaseGraphicsPreparationLeases() {
    for (auto& fact : graphicsFacts) fact.preparedResource.reset();
  }
  ProgramFramePreviewPixels preview;
  // Trial output watermark (docs/reference/output-watermark.md): `preview` with
  // the mark, for the OUTPUT fallbacks that mux the thumbnail when no
  // full-resolution tap exists (programOutputFallbackPixels below). `preview`
  // itself stays clean: it is the Studio thumbnail. Empty when licensed (no
  // copy, no blend), so every output then reads `preview` exactly as before.
  ProgramFramePreviewPixels outputPreview;
  // Full-resolution program BGRA (width x height) for the virtual camera, so it
  // serves native 1080p with no upscale. Populated only when the render plan
  // sets fullProgramReadback (vcam enabled); empty otherwise. `preview` above
  // stays the small 320x180 UI thumbnail.
  ProgramFramePreviewPixels programFullBgra;
  // Latest full-program GPU tap converted to NV12 on the compositor's
  // dedicated device/thread. Network senders consume this directly so live
  // output is 1080p program video, not the 320x180 UI thumbnail.
  int programNv12Width = 0;
  int programNv12Height = 0;
  std::vector<uint8_t> programNv12;
  // Zero-copy ownership path for the Windows program tap. ProgramFrame is copied
  // into recorder and sender queues every frame; sharing this immutable 1080p
  // buffer avoids several redundant ~3 MB copies per output. The vector above
  // remains as the compatibility and test path.
  std::shared_ptr<const std::vector<uint8_t>> programNv12Shared;
  [[nodiscard]] const std::vector<uint8_t>& programNv12Bytes() const noexcept {
    return programNv12Shared ? *programNv12Shared : programNv12;
  }
  // #1521: the Program at its own size (e.g. 3840x2160) as packed NV12, from the
  // Windows Program buffer. Produced only while a recording larger than the 1080p
  // tap above asks for it (CompositorRenderPlan::programSizeNv12); empty otherwise.
  int programSizeNv12Width = 0;
  int programSizeNv12Height = 0;
  std::shared_ptr<const std::vector<uint8_t>> programSizeNv12Shared;
  // NDI graphics key (titler spec Phase 1, "NDI fill+key"): the on-air native
  // graphics layer ALONE, composited over transparency at Program size and
  // read back as packed BGRA with STRAIGHT (non-premultiplied) alpha, which is
  // how an NDI BGRA frame carries key+fill in one stream. Populated by the
  // output worker from ICompositor::selectGraphicsKey only while the
  // "ndi-graphics" destination is active; empty otherwise. Program pixels never
  // appear in it (see GraphicsKeyPixels.h for the layer rule and the unpremultiply).
  int graphicsKeyWidth = 0;
  int graphicsKeyHeight = 0;
  std::shared_ptr<const std::vector<uint8_t>> graphicsKeyBgraShared;
  // The compositor frame that produced the key (-1 for a transparent stand-in)
  // and whether it IS a transparent stand-in because no fresh key arrived.
  int64_t graphicsKeyFrameNumber = -1;
  bool graphicsKeyStale = false;
  ProgramFrameSharedTexture sharedTexture;
  // Dedicated GPU keyed-mutex DXGI shared texture for hardware H.264 encode.
  // Separate from sharedTexture so sender encode does not contend with WinUI frame
  // consumption while the sender runs at encoder cadence.
  // macOS (Phase 4 O4b): instead an in-process IOSurface from the Metal
  // compositor's three-slot encoder ring (iosurfaceId set, sharedHandleHex
  // empty); publishedFrameNumber is stored when the blit into that slot
  // COMPLETES on the GPU, so the encoder never reads a half-written slot.
  ProgramFrameSharedTexture encoderSharedTexture;
  std::vector<ParticipantSharedTexture> participantSharedTextures;
  // Core-composited multiview grid: one keyed-mutex DXGI shared texture holding
  // the whole grid (mirrors `sharedTexture`), plus the per-tile rects and the
  // canvas dimensions the rects are normalized against. Empty handle when no
  // multiview layout is set.
  ProgramFrameSharedTexture multiviewSharedTexture;
  std::vector<MultiviewTileRect> multiviewTiles;
  int multiviewWidth = 0;
  int multiviewHeight = 0;
  // Core-composited PREVIEW bus: the full previewed scene (routes + overlays +
  // background + grade) composited into its OWN keyed-mutex DXGI shared texture,
  // mirroring `sharedTexture` (program). Empty handle when no preview scene is set,
  // in which case the WinUI falls back to the single-source preview path.
  ProgramFrameSharedTexture previewSharedTexture;
  int previewWidth = 0;
  int previewHeight = 0;
  // Submission time on std::chrono::steady_clock, expressed as 100ns ticks.
  // Kept at the tail to preserve existing positional aggregate initializers.
  // Recording sinks use it instead of writer-thread time so encoder/disk queue
  // latency cannot stretch the Program video timeline away from audio.
  int64_t timelineTimestamp100ns = 0;
  int64_t deliverySequence = 0;
  int64_t producedAt100ns = 0;
  int64_t deliveredAt100ns = 0;
  int64_t productionSlot = -1;
  int64_t productionAnchorNs = 0;
  // #1674: the Program buffer had no picture ready for this slot at its deadline
  // and delivers the last picture again for it, so every output keeps a
  // continuous frame grid. Each output writes/sends it as a repeat and counts it
  // as a held frame (#1038). heldFromSlot is the slot whose picture this repeats.
  bool programBufferHeld = false;
  int64_t heldFromSlot = -1;
  // The Program clock SLOT this frame was composed for, 1-based on the render
  // loop's fixed 60 Hz grid. Unlike frameNumber (which counts renders) it keeps
  // the slots a late render loop skipped, so a stream timestamp made from it
  // stays on the audio clock. Set by the Metal compositor; 0 = not provided
  // (D3D11, whose Program buffer accounts skipped slots with ProgramSlotClock).
  int64_t programTick = 0;
  // Retain GPU resources and attribution for this exact buffered frame.
  std::shared_ptr<const void> gpuOwner;
  std::shared_ptr<const CompositorRenderPlan> renderPlanEvidence;
  bool cpuSourceReadyOnly = false;
  std::vector<ProgramSourceAdmission> sourceAdmissions;
  // Empty for compositions that must use the recorded Program picture in an edit.
  std::string recordingIsoSourceId;
};

// The CPU picture an OUTPUT (recording, NDI Program, the raw stream) falls back
// to when no NV12 tap is on the frame: the full-resolution BGRA when present,
// else the thumbnail (programOutputThumbnail: marked on a trial, `outputPreview`;
// clean when licensed).
// Output adapters call this; they never read `preview` directly (a test scans
// for that), because `preview` is the Studio thumbnail and stays clean.
inline const ProgramFramePreviewPixels& programOutputThumbnail(const ProgramFrame& frame) {
  return frame.outputPreview.bgra.empty() ? frame.preview : frame.outputPreview;
}

// Trial only (L2 landing C1): makes the frame's output thumbnail the marked
// copy of `preview` (blendBgraPremultiplied at watermarkPlacement of the
// thumbnail's own size). Does nothing when outputPreview is already set or
// there is no usable preview; `preview` itself is never touched. Every
// producer of a frame that reaches an output calls it (the D3D11 compositor,
// and MediaCore for its synthetic thumbnail and every frame it fans out), so a
// CPU fallback is marked whoever drew the thumbnail. Returns true when it marked.
inline bool markOutputThumbnail(ProgramFrame& frame, const compositor::WatermarkImage& image) {
  const auto& preview = frame.preview;
  if (!frame.outputPreview.bgra.empty() || preview.width <= 0 || preview.height <= 0 ||
      preview.bgra.size() < static_cast<size_t>(preview.width) * preview.height * 4)
    return false;
  frame.outputPreview = preview;
  compositor::blendBgraPremultiplied(image, compositor::watermarkPlacement(preview.width, preview.height, image.width,
                                                                           image.height),
                                     frame.outputPreview.bgra.data(), preview.width * 4, preview.width,
                                     preview.height);
  return true;
}
inline const ProgramFramePreviewPixels& programOutputFallbackPixels(const ProgramFrame& frame) {
  if (!frame.programFullBgra.bgra.empty() && frame.programFullBgra.width > 0 && frame.programFullBgra.height > 0)
    return frame.programFullBgra;
  return programOutputThumbnail(frame);
}

// The tick a stream timestamps this frame with (see ProgramFrame::programTick).
[[nodiscard]] inline int64_t programClockTick(const ProgramFrame& frame) {
  return frame.programTick > 0 ? frame.programTick : frame.frameNumber;
}

struct CompositorLayerRect {
  float x = 0.f;
  float y = 0.f;
  float width = 1.f;
  float height = 1.f;
};

struct GradeCurvePoint { float x = 0.f, y = 0.f; };
struct GradeCubeLut {
  int size = 0;
  float domainMin[3]{0,0,0}, domainMax[3]{1,1,1};
  std::vector<float> rgba;
  std::string hash;
};
struct GradeOperation {
  std::string id, kind;
  bool enabled = true;
  float intensity = 1.f, exposureStops = 0.f, contrast = 1.f, pivot = .5f;
  float saturation = 1.f, temperature = 0.f, tint = 0.f, lift = 0.f, gamma = 1.f, gain = 1.f;
  std::vector<std::vector<GradeCurvePoint>> curves;
  std::shared_ptr<const GradeCubeLut> cube;
};
struct AdvancedGradeDocument {
  bool bypass = false;
  float intensity = 1.f;
  std::vector<GradeOperation> operations;
  // Validated canonical content is also the GPU-resource/cache identity.
  std::string content;
};
struct CompositorColorGrade {
  float exposure = 0.f;
  float contrast = 0.f;
  float saturation = 0.f;
  float temperature = 0.f;
  // Named legacy look, not an imported LUT file. Retain it on the plan so
  // export caches and both GPU adapters see the same operator selection.
  std::string lut = "none";
  std::shared_ptr<const AdvancedGradeDocument> advanced;
};

// Per-layer chroma key (the green/blue screen keyer).
//
// The core advertised a "chroma-key" capability — and listed it as REQUIRED —
// while implementing none of it: the only command carrying a chromaKey payload
// discarded it (the since-removed setParticipantTransform took an UNNAMED rpc::Json), there were
// no key fields on the render plan, and neither shader had keying math. Anything
// gating on that capability got a true answer that meant nothing.
//
// `similarity` is the chroma distance at which a pixel becomes fully
// transparent; `smoothness` widens the transition either side of it so edges do
// not alias; `spill` pulls the key hue out of surviving pixels (green fringing
// on hair and shoulders). All normalized 0..1.
struct CompositorChromaKey {
  float keyR = 0.f;
  float keyG = 1.f;   // green screen by default
  float keyB = 0.f;
  float similarity = 0.4f;
  float smoothness = 0.1f;
  float spill = 0.2f;
};

// Overlay-raster payload for an overlay/lower-third/caption layer. These fields
// are internal to the compositor render plan (built in MediaCore, consumed by
// the compositor adapters) and are NOT serialized over the wire, so they do not
// have a TS protocol mirror. The source command fields (set-overlay-asset /
// push-caption-cue / set-brand-kit) already exist in both protocol mirrors.
struct CompositorOverlayContent {
  compositor::LowerThirdAppearance appearance;
  std::string title;        // Lower-third title line (e.g. speaker name).
  std::string org;          // Lower-third secondary line (e.g. organization).
  std::string text;         // Free-form overlay text / caption body.
  std::string speaker;      // Caption speaker attribution.
  std::string imageUri;     // Image overlay source (decoded via WIC on Windows).
  std::string keyPosition = "lower-left";  // lower-left | upper-left.
  // Animation phase: hidden | building-in | on-air | building-out. Drives the
  // animated transform/alpha keying applied per frame.
  std::string keyPhase = "on-air";
  // Keyer placement relative to the program: upstream composites under the
  // sources, downstream composites on top of them.
  std::string keyer = "downstream";
  // Normalized [0,1] animation progress within the current keyPhase, advanced
  // by the compositor's animation clock. 0 = phase just entered, 1 = settled.
  float keyProgress = 1.f;
  bool isCaption = false;   // True for caption layers (lower band styling).
  // #1073: a Tiles per-tile name line. While its DirectWrite raster is still
  // preparing the compositor draws the layer's PREVIOUS raster (scaled
  // through the viewport) or nothing at all, never the legacy bare accent
  // bar, and keeps the last ready raster per layer (OverlayRasterRetention).
  bool holdLastRaster = false;
  // BrandKit styling resolved at plan-build time (#RRGGBB / #RRGGBBAA).
  std::string brandColor = "#44c1a1";
  std::string brandAccentColor = "#f0a85c";
  std::string brandBackgroundColor = "#0c1118";
  std::string fontFamily = "Inter";
  std::array<uint8_t, 32> graphicsContentHash{};
  bool hasGraphicsContentHash = false;
  std::optional<CompositorLayerRect> graphicsAuthoringRect;
  std::shared_ptr<const graphics::GraphicsTemplateInput> graphicsTemplate;
  std::optional<graphics::GraphicsMotionState> graphicsMotion;
  std::optional<double> graphicsCrawlDistance;
  std::shared_ptr<const graphics::GraphicsAsset> graphicsImage;
};

// Canvas-pixel Tiles decoration; disabled for every ordinary scene layer.
struct TilesDecoration {
  bool enabled = false;
  bool glowPass = false;
  float borderWidth = 0.f;
  float radius = 0.f;
  std::string borderColor = "#000000";
  float glowSize = 0.f;
  float glowIntensity = 1.f;
  float glowSoftness = 0.f;
  std::string glowColor = "#FFFFFF";
};

enum class RehearsalNameRole : uint8_t { None, TileName, SoloName, LowerThird };

struct CompositorRenderPlanLayer {
  std::string layerId;
  std::string kind;
  std::string sourceId;
  std::string participantId;
  int order = 0;
  CompositorLayerRect rect;
  float opacity = 1.f;
  std::string fitMode = "fill";
  // "none" by default: borders are opt-in styling (multiview tiles set theirs
  // explicitly); a defaulted layer must never bake chrome into PROGRAM.
  std::string borderStyle = "none";
  std::string borderColor = "#44C1A1";
  float borderThickness = 2.f;
  TilesDecoration tilesDecoration;
  float sourceCropLeftPercent = 0.f;
  float sourceCropRightPercent = 0.f;
  float sourceScale = 1.f;
  float sourceOffsetX = 0.f;
  float sourceOffsetY = 0.f;
  std::string mediaAssetId;
  std::string mediaAssetName;
  std::string mediaAssetKind;
  std::string mediaAssetPath;
  // Backgrounds are continuous show elements; stingers/clips remain one-shot.
  // Kept on the shared render layer so SuperSource and Tiles use the same
  // playback contract rather than inventing independent loop controls.
  bool mediaAssetLoop = false;
  bool hasColorGrade = false;
  CompositorColorGrade colorGrade;
  // Keying is per-LAYER, not per-participant: the same camera can be keyed in
  // one scene and not another, which a per-participant model cannot express.
  bool hasChromaKey = false;
  CompositorChromaKey chromaKey;
  // Set for overlay/lower-third/caption layers. Empty (default) for video
  // sources, which leaves overlay rendering on the prior solid-fill fallback.
  bool hasOverlayContent = false;
  CompositorOverlayContent overlay;
  // Optional hard viewport boundary for a remapped composite. Multiview PGM/PVW
  // layers use this so animated overlays cannot escape their monitor cell.
  bool hasClipRect = false;
  CompositorLayerRect clipRect;
  // Explicit solid-fill colour for a layer with no source frame at all (e.g.
  // the tiles wall background). Both the D3D11 compositor (resolveLayers) and
  // the CPU preview path (buildProgramFramePreview) honor this when set,
  // parsing it with the same compositor::parseHexColorRgba() used for
  // brand/border colors elsewhere. A layer with a real participant/media
  // source ignores this and uses its frame (or the bus-health slate —
  // warming/failed, #535 slice 4a) instead — this is ONLY for layers that are
  // deliberately sourceless.
  bool hasFillColor = false;
  std::string fillColor = "#808080";
  // Program's Fade to black (core::ProgramBlackout::append). It is drawn over
  // EVERY other layer, graphics and captions included, at any opacity:
  // sortCompositorRenderPlan ranks it above every semantic depth. Recognised
  // by this flag, never by its layer id, which the multiview PGM cell remaps.
  bool programBlackout = false;
  // bus health on air (#535 slice 4a): filled by MediaCore at plan build;
  // compositors resolve slate/black/frame from these, never from the id.
  std::string sourceHealth;
  std::string dropoutPolicy = "hold";
  std::string sourceDisplayName;
  // #1074: a Tiles member whose newest frame is past kTilesStaleFrameMs but
  // inside kTilesHoldWindowMs. The slot keeps its last picture; the snapshot
  // `tiles.members[].held` labels it so a stall is never a silent pass.
  bool tilesHeld = false;
  std::string graphicsInstanceId;
  uint64_t graphicsRevision = 0;
  bool graphicsAwaitingEntrance = false;
  // The instance is drawn in its exit motion on this frame (GraphicsInstances::append);
  // the compositor carries it on the draw-submitted fact (GraphicsFrameFact::exiting).
  bool graphicsExiting = false;
  RehearsalNameRole rehearsalNameRole = RehearsalNameRole::None;
  std::shared_ptr<const graphics::GraphicsPreparedResource> graphicsPreparedResource;
  std::string graphicsBoundParticipantId;
  uint64_t graphicsBoundSourceGeneration = 0;
  std::string graphicsTileLayerId; // P4: the tile layer a plate rides
};

struct CompositorRenderPlan {
  bool observeGraphicsSubjects = false;
  std::map<std::string, CompositorColorGrade> sourceGrades;
  std::string renderPlanId;
  std::string sceneId;
  int width = 1920;
  int height = 1080;
  int fps = 30;
  CompositorColorGrade colorGrade;
  std::vector<CompositorRenderPlanLayer> layers;
  std::vector<CompositorRenderPlanLayer> graphicsPreparations;
  std::vector<std::string> warnings;
  // When true, the compositor skips the blocking GPU->CPU readbacks (base64
  // preview + pixel signature) and only updates the GPU shared texture. Set for
  // the light ~60fps display tick; those readbacks (a CPU Map that stalls the
  // pipeline every frame) are only needed for the throttled base64 thumbnail.
  bool skipCpuReadback = false;
  // When true, the compositor also reads back the program at FULL resolution
  // (BGRA) into ProgramFrame::programFullBgra. Set for outputs/recording, and
  // (everywhere except the macOS vcam backend, which uses vcamNv12Tap below)
  // when the virtual camera is enabled. Independent of skipCpuReadback (which
  // only gates the small preview + pixel signature).
  bool fullProgramReadback = false;
  // #1521: also convert each buffered Program frame to NV12 into
  // ProgramFrame::programSizeNv12*. MediaCore sets it only while a recording other
  // than 1920x1080 is running on a compositor that suppliesProgramSizeNv12().
  // #1612: at programSizeNv12Width x programSizeNv12Height, the RECORDING's size,
  // scaled from Program up or down (0 x 0 = the Program size).
  bool programSizeNv12 = false;
  int programSizeNv12Width = 0;
  int programSizeNv12Height = 0;
  // macOS virtual camera only (COREVIDEO_WITH_MAC_VIRTUALCAM, roadmap M9.2):
  // when true, the Metal compositor runs its GPU NV12 tap (resize + mirror +
  // BT.709 limited (#1452) in one compute pass) after the program pass on EVERY tick and pushes
  // the finished 1920x1080 NV12 to the identified vcam sink. It does NOT arm the
  // 8 MB BGRA full-program readback above. MediaCore sets it only under
  // __APPLE__ + COREVIDEO_WITH_MAC_VIRTUALCAM; every other compositor ignores it,
  // so it is inert on Windows.
  bool vcamNv12Tap = false;
  // Phase 4 O4b: export the dedicated encoder texture (Metal: an IOSurface
  // ring blitted after every Program pass) for the GPU-direct stream encoder.
  // MediaCore sets it only while an rtmp/srt/hls destination is in the output
  // set. The D3D11 compositor ignores it (it exports on fullProgramReadback).
  bool encoderTextureExport = false;
  // When true, the GPU compositor ALSO composites the native graphics
  // instances on this plan (layers with a graphicsInstanceId) into their own
  // transparent BGRA target and publishes it, straight-alpha, through
  // ICompositor::selectGraphicsKey for the NDI graphics-key sender.
  // Set by MediaCore only while the "ndi-graphics" destination is active; the
  // Program target is untouched either way.
  bool graphicsKeyReadback = false;
  // The size the NDI graphics key is published at (0 = the canvas). A downstream
  // keyer lines key and fill up pixel for pixel, so MediaCore sets it to the NDI
  // Program fill's size (kProgramNv12TapWidth x kProgramNv12TapHeight): the
  // finished key is scaled to it with the same full-frame linear sample the fill
  // tap takes from Program, on the same render tick, so both follow a canvas
  // change on the same frame.
  int graphicsKeyOutputWidth = 0;
  int graphicsKeyOutputHeight = 0;
  // Studio key preview (graphics 1.3.0): while the shell holds the lease
  // (set-graphics-key-preview-demand, at most 3 s past its last renewal), the
  // GPU compositor also publishes a 480x270 picture of what the key carries
  // through ICompositor::graphicsKeyPreviewTexture, at most every second
  // Program frame. With it off, the preview target and exporter are retired
  // on the next tick. Program's target and pass are untouched either way.
  bool graphicsKeyPreview = false;
};

// Per-ISO-writer health (ISO-1). One node per selected ISO source, surfaced in
// the recording snapshot streams[] and folded into recording.warning so a
// video-only-broken ISO is as loud as a video-only program was (#286). Populated
// by the Media Foundation sink from its per-source writers.
struct RecordingWriteQueueEvidence {
  bool observed = false;
  uint64_t depth = 0, highWater = 0, queued = 0, accepted = 0, completed = 0;
  uint64_t dropped = 0, startupDropped = 0, droppedAudio = 0, startupDroppedAudio = 0;
  uint64_t queuedAudioSamples = 0, highWaterBytes = 0;
  int64_t oldestQueuedAgeMs = 0;
  const char* lastOverflowReason = "none";
  // #1656: the policy this file's queue runs with (steady audio limit in samples,
  // steady hold), so the wiring from the writer is observable.
  uint64_t audioSampleCapacity = 0;
  int64_t steadyHoldMs = 0;
};

struct IsoStreamStatus {
  std::optional<int64_t> muxVideoFrameCount; // committed samples, including A/V tail padding
  // #1030: pictures re-submitted while this file's video was stalled (part of
  // muxVideoFrameCount, never of videoFrameCount), and real frames placed onto
  // a held slot. The ISO pixel judge excuses exactly heldVideoFrameCount repeats.
  int64_t heldVideoFrameCount = 0;
  // #1636: audio samples Media Foundation refused with a type error, then
  // accepted: on a plain retry (nothing lost), or after the stream's input
  // type was re-applied (an AAC encoder restart, which discards the part of a
  // frame it had buffered: up to 21.3 ms of audio each).
  int64_t audioTypeRetries = 0;
  int64_t audioEncoderRestarts = 0;
  // #1636: the Finalize encoder drain ended on its stall bound instead of
  // reaching the last received sample (Finalize then drained the rest).
  bool finalizeDrainStalled = false;
  int64_t videoFramesPlacedAtHold = 0;
  // Close-time A/V tail hold (one repeat of the last picture at Finalize).
  int64_t tailVideoFrameCount = 0;
  RecordingWriteQueueEvidence writeQueue;
  uint64_t droppedVideoFrames = 0, droppedAudioPackets = 0;
  uint64_t queuedVideoFrames = 0, queuedAudioPackets = 0;
  uint64_t videoWorkUs = 0, audioWorkUs = 0, maximumWorkUs = 0;
  std::string sourceId;
  std::string displayName;
  std::string path;
  std::string kind = "iso";
  int64_t videoFrameCount = 0;
  int64_t audioSampleCount = 0;  // 0 until ISO-2 muxes per-source audio
  int64_t bytesWritten = 0;
  bool trackOpen = false;        // the writer opened + began writing its video track
  // #935: MEASURED from the encoder MFT the sink writer actually instantiated
  // (Mp4Writer readback at BeginWriting): "hardware" | "software"; empty until
  // the writer has begun. plannedEncoderPath is what arm-time placement asked for.
  std::string encoderPath;
  std::string plannedEncoderPath;
  std::string fallbackReason;    // e.g. hardware-capacity-exhausted
  std::string warning;           // per-source open/write failure (empty = healthy)
  int isoIndex = 0;              // #935: 1-based, matches ISO-NN in the file name; 0 = not an ISO
};

// #935: the arm-time ISO admission verdict, structured, so no reader has to
// parse recording.warning. Every field is copied from IsoAdmissionVerdict /
// IsoCapacitySource / the probe summary; nothing is derived.
struct IsoAdmissionStatus {
  std::string decision;          // "admit" | "admit-with-warning" | "refuse-iso"
  std::string code;              // verdict.code, e.g. "iso-encoder-software-spill"
  std::string message;           // verdict.message, verbatim (same text as recording.warning)
  int hardwareCount = 0;
  int softwareCount = 0;
  int unplacedCount = 0;
  int admissibleIsoCount = -1;   // -1 = unknown, published as null
  bool probed = false;
  std::string probeStatus;       // IsoCapacitySource::status
  std::string capacity;          // probe.describe()
  std::string workload;          // probeKey.describe()
  // #1656: what Record found for its workload's probe: "not-started" | "cached" |
  // "preempted". Readers use this, never the capacity text.
  std::string armWaitOutcome = "not-started";
};

struct OutputSession {
  RecordingWriteQueueEvidence programWriteQueue;
  bool active = false;
  // Present only when the sink reports observed writer lifecycle.
  std::optional<contracts::OutputLifecycle> lifecycle;
  std::vector<std::string> destinations;
  std::vector<std::string> isoParticipantIds;
  // Per-session subfolder + manifest (ISO-1 folder scheme, spec §5). Empty for
  // the stub / non-MF sinks.
  std::string recordingSessionDir;
  std::string recordingManifestPath;
  // Real per-ISO-writer health from the Media Foundation sink (empty on the
  // stub, where the snapshot synthesizes ISO nodes from the selected ids).
  std::vector<IsoStreamStatus> isoStreams;
  // #935: absent when no ISO was selected (or ISO was refused before placement).
  std::optional<IsoAdmissionStatus> isoAdmission;
  int64_t encodedFrameCount = 0;
  std::string encoderName = "software-counting";
  std::string codec = "h264";
  int targetBitrateMbps = 10;
  // A real hardware-capable encoder is configured and hardware MFTs are
  // REQUESTED. Not evidence of what Program uses: see programEncoderPath.
  bool hardwareAccelerated = false;
  // #935: MEASURED Program encoder ("hardware" | "software"), read back from the
  // MFT the Program sink writer instantiated; empty until Program began writing.
  std::string programEncoderPath;
  // Cumulative Program video write work (independent writer lane only).
  std::optional<uint64_t> programVideoWorkUs;
  std::string recordingSessionId;
  std::string recordingStatus = "idle";
  std::string recordingTargetFolder;
  std::string recordingFilenamePrefix;
  std::string recordingFormat;
  std::string recordingQuality;
  std::string recordingArtifactPath;
  int64_t recordingBytesWritten = 0;
  int64_t recordingProgramBytesWritten = 0;
  int64_t recordingDurationMs = 0;
  int64_t recordingVideoFrameCount = 0;
  // Scheduled Program slots absent between accepted real samples. Overlaps
  // encoder queue losses; do not sum the counters. Head/tail are unverified.
  int64_t recordingProgramMissingFrames = 0;
  bool recordingProgramContinuityObserved = false;
  int64_t recordingVideoPrerollFrameCount = 0;
  int64_t recordingVideoTailFrameCount = 0;
  int64_t recordingVideoHeldFrameCount = 0;  // #1030 Program held pictures
  int64_t recordingMuxVideoFrameCount = 0;
  int64_t recordingRequestedAt100ns = 0;
  int64_t recordingWriterReadyAt100ns = 0;
  int64_t recordingMuxEpoch100ns = 0;
  int64_t recordingStartupDroppedAudioPackets = 0;
  int64_t recordingAudioPrerollSampleCount = 0;
  int64_t recordingAudioTailSampleCount = 0;
  int64_t recordingLastFrameNumber = 0;
  int recordingWidth = 0;
  int recordingHeight = 0;
  int recordingFps = 0;
  std::string recordingContainerFormat;
  std::string recordingVideoCodec;
  std::string recordingAudioCodec;
  int recordingAudioBitrateKbps = 0;
  int64_t recordingAudioPacketCount = 0;
  int64_t recordingAudioSampleCount = 0;
  int recordingAudioChannels = 0;
  int recordingAudioSampleRate = 0;
  bool recordingMetadataValid = false;
  std::string recordingWarning;
  std::string recordingError;
  // Truth from the async writer queue. These are cumulative for the encoder
  // session and let the UI/support bundle surface back-pressure that was
  // previously visible only in stderr logs.
  int64_t encoderQueueDroppedVideoFrames = 0;
  int64_t encoderQueueDroppedAudioPackets = 0;
  // Video shed while the recording writer was still applying its SYNCHRONOUS
  // open (95-250ms on Windows). Kept out of encoderQueueDroppedVideoFrames for
  // the same reason recordingStartupDroppedAudioPackets is kept out of the
  // audio counter: it is a clipped head, not steady-state loss, and folding the
  // two together made every clean run report drops to a fail-closed judge.
  int64_t recordingStartupDroppedVideoFrames = 0;
  // #1636: Program's, as IsoStreamStatus::audioTypeRetries / audioEncoderRestarts.
  int64_t recordingAudioTypeRetries = 0;
  int64_t recordingAudioEncoderRestarts = 0;
};

// One selected ISO source at recording start: the canonical id + the roster
// display name used to sanitize the on-disk file name (spec §5). Resolved in
// MediaCore (roster lookup) so post-production sees `ISO-01-<Name>.mp4`, not a
// per-meeting participant id.
struct IsoSourceSelection {
  std::string sourceId;      // `zoom:<pid>` (ISO-1) or `capture:<id>` (ISO-3)
  std::string displayName;   // roster / device name (sanitized at file-open)
  // ISO-3 capture audio-pairing rule: a Zoom participant always has audio (its
  // `isolate_audio` stem). A `capture:<id>` source has audio ONLY when the
  // operator paired an audio input to that capture device (Elgato-class embedded
  // audio / a mic assigned to the camera via sync-capture-audio-sources); a pure
  // camera with no paired audio is a VIDEO-ONLY ISO (no all-silence AAC track).
  // Resolved in MediaCore from captureAudioSources_ at request-build time. When
  // false, the ISO writer opens WITHOUT an audio stream.
  bool hasAudio = true;
  // Fixed recording canvas for a Zoom camera. Zero keeps source-native sizing.
  int targetWidth = 0;
  int targetHeight = 0;
};

struct RecordingSessionRequest {
  // File buffering, independent of the live 2–3 frame presentation buffer.
  // Captured at Record start; updates while recording apply to the next take.
  int writeQueueDepth = 10;
  // Steady-clock capture boundary; zero retains legacy first-media epoch.
  int64_t captureEpoch100ns = 0;
  std::string sessionId = "native-recording-session";
  std::string targetFolder = "Recordings/CoreVideo Pro/native-core";
  std::string filenamePrefix = "program";
  std::string format = "mp4";
  std::string quality = "high";
  // Legacy flat id list (back-compat: bare participant ids). Prefer isoSources
  // below, which carries display names for the ISO-1 folder/name scheme.
  std::vector<std::string> isoParticipantIds;
  std::vector<IsoSourceSelection> isoSources;
  int width = 1920;
  int height = 1080;
  int fps = 30;
  std::string videoCodec = "h264";
  std::string audioCodec = "aac";
  int audioBitrateKbps = 192;
  int targetBitrateMbps = 10;
  // Mux the program from ProgramFrame::programNv12 (the full-resolution GPU tap)
  // instead of the 320x180 `preview` thumbnail. Set by MediaCore only when the
  // compositor actually supplies that tap AND the requested recording size
  // matches it exactly — writing a differently-sized buffer into the writer is
  // precisely the defect this exists to fix. See ICompositor::suppliesProgramNv12.
  bool programNv12 = false;
  // #1521: mux the program from ProgramFrame::programSizeNv12 (the Program buffer's
  // sized NV12) for a recording other than 1080p. Set by MediaCore only when the
  // compositor suppliesProgramSizeNv12(). #1612: the tap is made at the recording's
  // size, scaled from whatever size Program renders, so a canvas change neither
  // resizes nor blanks the recording; a frame whose tap has another size (the
  // recording size changed mid-file) is skipped and counted. Exclusive with
  // programNv12.
  bool programSizeNv12 = false;
};

// PR19 supervisor state for one destination. Declared here (rather than in the
// supervisor header) only because it rides on OutputSender; the supervisor owns
// every value in it.
struct OutputSupervisorState {
  // Monotonic per-destination run generation. Bumped on every restart and on
  // every operator re-arm, so a stale event from a retired child is rejectable.
  std::uint64_t generation = 0;
  // FRESH evidence at read time: accepted units advanced within the staleness
  // budget. Never a latch, never "we launched it".
  bool healthy = false;
  // The ladder ran out (or the failure was terminal). The destination stays
  // published as failed until an operator re-arms it.
  bool gaveUp = false;
  int consecutiveFailures = 0;
  int restarts = 0;
  std::int64_t nextAttemptInMs = 0;
  std::int64_t lastProgressAgeMs = -1;  // -1 = nothing has ever been accepted
  std::int64_t acceptedUnits = 0;
  // Evidence discarded because it belonged to a retired generation, and replies
  // discarded because they were malformed. Both are counted rather than hidden.
  std::int64_t staleEventsRejected = 0;
  std::int64_t malformedObservations = 0;
  std::string failureClass = "none";  // none | retryable | terminal
  std::string reason;
  // TRUE = this destination's media path runs inside corevideo-native.exe and a
  // wedge in it cannot be released (NDI today). Published so the residual risk
  // is visible in a bundle instead of being an implementation detail.
  // #1718: the writer is stuck while the transport delivers (reported, not restarted).
  bool writerStalled = false;
  bool inProcessRisk = false;
  bool interruptible = false;
};

// #597: the backpressure policy's view of THIS destination. Published
// UNCONDITIONALLY for a GPU-direct sender (the multiviewer-node rule: a node
// that vanishes in the case worth detecting is the mistake). A stream quietly
// running at 15 fps is the same class of defect as a silent codec downgrade.
// Absent means this destination is not on the GPU-direct path and has no
// bitstream queue to observe, which is NOT the same as "healthy" - never read
// an absent value as divisor 1 evidence.
//
// `divisor` is the destination's historical pressure recommendation (1-4).
// It is not applied to the shared encoder texture. Queued-packet drops and
// recovery are local to this destination; actual compositor export cadence
// and any shed frames are published at realtimeEvidence.encoderExport.
struct OutputBackpressureState {
  // This destination's pressure state, not the rate the compositor exports.
  // The snapshot publishes the actual `appliedDivisor` separately.
  int divisor = 1;
  // 0 = no sustained pressure; up to kMaxDivisor - 1. Always divisor - 1.
  int level = 0;
  // Wall-clock age (ms) of the oldest chunk still queued for send, AS OF THE
  // OBSERVATION THAT DROVE THIS TICK'S DECISION - not necessarily the queue's
  // current state a moment later. On a tick where Lever B fires, this is
  // re-read AFTER the discard (see observeStreamBackpressure()), so it and
  // `queuedChunks` below describe the SAME instant rather than a pre-discard/
  // post-discard mismatch.
  std::int64_t bufferedMs = 0;
  std::int64_t queuedChunks = 0;
  // A chunk leaves the queue before the blocking FFmpeg pipe write begins.
  // These separate measurements expose that otherwise invisible interval.
  // inFlightWriteMs is zero between writes; maxWriteMs and slowWriteCount are
  // cumulative for this stream run. They are observations, not policy inputs.
  std::int64_t inFlightWriteMs = 0;
  std::int64_t maxWriteMs = 0;
  std::int64_t slowWriteCount = 0;
  // Times throttling was ENGAGED (1 -> 2). Steps within a throttle do not count.
  std::int64_t enteredCount = 0;
  // Cumulative chunks Lever B (the GOP-tail discard) has dropped from THIS
  // destination's queue. Per-stream-run: reset alongside the policy object
  // whenever this destination stops (see the `!wantsRtmp` stop path).
  // ONE discard EVENT (see discardEvents below) can drop MANY chunks - a
  // whole GOP tail at once - so discardedChunks >= discardEvents always, and
  // discardedChunks / discardEvents is the mean GOP tail length discarded.
  // They are deliberately two different counters, not a duplicate: discardEvents
  // answers "how many times did Lever B fire", discardedChunks answers "how
  // much video did it actually cost".
  std::int64_t discardedChunks = 0;
  // Cumulative GOP-tail discard events fired. See discardedChunks above for
  // how the two diverge.
  std::int64_t discardEvents = 0;
  // Why the divisor or discard state last changed:
  // "none" | "buffered-above-threshold" | "recovered" | "backlog-discard".
  // A static string literal from StreamBackpressurePolicy - never heap-owned,
  // so publishing it every tick (the 60 Hz output path, one GPU-direct sender)
  // costs no allocation.
  //
  // FINAL-REVIEW FINDING 12, said rather than changed: BOTH LEVERS WRITE THIS
  // ONE FIELD. On a tick where Lever B discards AND the divisor steps, the
  // policy's discard branch and its divisor ladder both assign `lastReason_`
  // in the same observe() call, and the ladder wins - so the published reason
  // reads "buffered-above-threshold" and the discard that happened on that same
  // tick is invisible HERE. Nothing is lost: `discardEvents` and
  // `discardedChunks` still count it, and the `[stream-backpressure] discard`
  // log line still names it. Do not read an absent "backlog-discard" as
  // evidence no discard occurred on that tick; read the counters.
  const char* lastReason = "none";
  // The bufferedMs observed on the tick that caused the last change.
  std::int64_t lastTransitionBufferedMs = 0;
  // Bumped every time the underlying StreamBackpressurePolicy is RECONSTRUCTED
  // (the `!wantsRtmp` stop path) - i.e. every time the per-run counters above
  // reset to zero. The node itself goes ABSENT between the stop and the next
  // GPU-direct tick, but that gap is invisible across a poll interval (the
  // shell polls at 250ms); `runId` gives a consumer that DID catch two
  // consecutive readings a way to tell "these counters are continuous, they
  // can only have grown" (same runId) from "a reset happened between these
  // two readings, do not diff them" (different runId) even without observing
  // the absence in between.
  std::int64_t runId = 0;
  // #597 fix round 3. Why `discardedChunks` and `discardEvents` can disagree,
  // carried NEXT TO THEM so a reader of the snapshot meets the explanation
  // where they meet the numbers.
  //
  // FINAL-REVIEW FINDING 11: this was a `std::string`, so a ~300-byte
  // allocation and copy rode every sync tick - and every OutputSenderSession
  // copy through AsyncOutputSender's snapshot mutex and into sessionState() -
  // two lines below the comment justifying `lastReason` as a `const char*`
  // precisely to avoid that. It is a compile-time constant sentence; it is now
  // typed as one.
  const char* discardCounterNote = "";
  // Wall-clock elapsedMs (the same clock every other OutputSender timestamp on
  // this destination uses - see startedAtMs/stoppedAtMs) at the moment this
  // state was last written by observeStreamBackpressure(). sync() has several
  // early-return paths above the Lever A/B observation (missing settings,
  // missing endpoint, no runtime, no frame yet, no program pixels yet); this
  // node is NOT refreshed on those ticks and snapshot() re-serves the same
  // struct - observedAtMs is what lets a consumer tell that a freeze happened,
  // the "a peek is not an observation" rule applied here.
  double observedAtMs = 0;
};

struct OutputSender {
  std::string senderId;
  std::string destination;
  std::string status = "idle";
  double startedAtMs = 0;
  double stoppedAtMs = 0;
  int64_t lastFrameNumber = 0;
  int64_t framesSent = 0;
  // Program frames the wall-clock video pacer (RtmpVideoFramePacer) refused in
  // this run. Counted only while the wall pacer paces (chooseStreamVideoPacing
  // == WallClock); on the Program tick grid it stays 0, since that grid's
  // refusals are repeated ticks or intended decimation, not lost pictures.
  // Diagnostic only: below the Program rate it includes intended decimation;
  // at the Program rate every count is a frame that never reached the
  // encoder. Reset wherever framesSent is.
  int64_t framesPacerRejected = 0;
  // #1674: Program-buffer held repeats (ProgramFrame::programBufferHeld) this
  // sender wrote/sent as a repeated picture in the current run. Each is a held
  // frame on this output, counted (#1038). Reset wherever framesSent is.
  int64_t programHeldFrames = 0;
  // #1707: how this destination's last stop ended. The final sent count (video
  // units written to FFmpeg: encoded access units on the GPU path, raw frames
  // on the CPU path) and whether every queued frame was written before the
  // transport closed. Set by each stop of a running stream, kept until the next.
  struct LastStop {
    int64_t videoUnitsWritten = 0;
    int64_t queuedChunksDiscarded = 0;  // encoded units still queued when the drain gave up
    bool drainTimedOut = false;         // the writer did not finish its queue within the bound
    bool ffmpegTerminated = false;      // FFmpeg had not exited (flushed) within the bound and was ended
    int64_t holdMs = 0;                 // SRT: the hold this stop planned after the last picture (interrupt() ends it early)
    int64_t lastVideoUnitBytes = 0;     // GPU path: size of the last picture written
    int64_t stopMs = 0;
  };
  std::optional<LastStop> lastStop;
  int retryCount = 0;
  // #759: the FFmpeg senders' own word on whether their transport is open
  // (FFmpeg reported its output open this run). false while a launched child
  // is still connecting - frames accepted into its pipe are not yet on any
  // wire. Unset for adapters that cannot say (NDI) and while nothing runs.
  std::optional<bool> transportOpen;
  // Set ONLY by an adapter that measured it (#519). The RTMP/SRT FFmpeg path
  // and NDI measure no transport latency, so they leave it unset and the
  // snapshot omits the key rather than publishing a constant.
  std::optional<int> latencyMs;
  double bitrateMbps = 6.0;
  std::string warning;
  std::string destinationHealth = "starting";
  std::string lastResultCode = "waiting-for-frame";
  std::string lastError;
  // Bytes this adapter actually handed to its transport in the current run:
  // for the FFmpeg senders every byte written to the child's stdin pipe (raw
  // video, encoded bitstream or transport-stream audio), for NDI the UYVY
  // frame bytes submitted to libNDI. Measured, never estimated (#519). Local
  // acceptance only; remote receipt still requires ingest/receiver evidence.
  int64_t bytesSent = 0;
  // Compressed video accepted by this destination's FFmpeg input pipe; the
  // per-packet view of the same measured writes.
  struct MuxInputVideo {
    int64_t payloadBytes = 0;
    int64_t packets = 0;
    double mbps = 0;
    double fps = 0;
    int64_t lastWriteAgeMs = -1;
  };
  std::optional<MuxInputVideo> muxInputVideo;
  // #1612: does the encoded video carry Program? EncodedPictureWatch over the
  // last 3 s (GPU-direct senders): unknown | ok | static | blank. "blank" (#1679:
  // encoding while no Program pictures reach the encoder, never a small encode) also
  // degrades destinationHealth and raises operatorAlerts.outputsWithoutPicture.
  struct VideoPicture {
    std::string state = "unknown";
    double bytesPerFrame = 0;
    double floorBytesPerFrame = 0;
    double programChangingRatio = 0;
    // #1679: Program pictures taken into the encoder per encoded frame over the
    // window (-1 = no evidence). Under 0.1 while encoding is "blank".
    double programFlowRatio = -1;
    int encodeWidth = 0;
    int encodeHeight = 0;
    // Program frames the GPU encoder held the previous picture over (counted,
    // GpuVideoEncoder::skippedProgramFrames) for this run.
    int64_t heldFrames = 0;
    // #1684 / #538: pictures the encoder absorbed when the delivery grid moved
    // back onto slots already encoded (GpuVideoEncoder::absorbedProgramFrames).
    int64_t absorbedFrames = 0;
  };
  std::optional<VideoPicture> videoPicture;
  // #538 Slice 8: how this destination's FFmpeg is fed, and the core-stamped
  // clock it carries. Snapshot evidence, because the process log is lossy.
  struct StreamClock {
    std::string muxInput;              // unified-ts | two-input | silent-pcm | raw-fallback
    int64_t firstVideoPts100ns = -1;   // TS epoch: the first written IDR
    int64_t firstAudioPts100ns = -1;   // first AAC unit at/after that IDR
    int64_t audioUnits = 0;            // AAC access units written into the TS
    int64_t audioRefused = 0;          // out of order / before the epoch
    int64_t audioUnanchored = 0;       // no session anchor yet: dropped, never re-timed
    int64_t videoSlotShift = 0;        // slots video PTS follows the delivery grid by
    int64_t videoSlotShifts = 0;       // times the grid moved (render stalls) this process
  };
  std::optional<StreamClock> streamClock;
  // Phase 4 O4e: the encode path the LAST start actually took (not the one it
  // wanted: an encoder that failed to start reads cpu-fallback with its reason).
  // Null until a start decided it. Additive on every platform.
  struct EncodePath {
    std::string path;    // gpu-direct | cpu-fallback
    std::string reason;  // GpuEncodePathPolicy / chooseStreamEncodePath reason
    std::string codec;   // the codec sent: h264 | hevc | av1
    // #1612 (review of #1615): what the picture is made from and its size.
    // gpu-direct reads the Program texture ("program", at the Program size);
    // cpu-fallback reads the 1080p NV12 tap ("tap", 1920x1080) and FFmpeg scales
    // it to the encoded size - a 4K CPU stream is an upscale of 1080p.
    std::string source;  // program | tap
    int sourceWidth = 0;
    int sourceHeight = 0;
    int encodeWidth = 0;
    int encodeHeight = 0;
  };
  std::optional<EncodePath> encodePath;
  // C15 Task 8 (IO-24): an https HLS sender's last start, "verified" when the
  // origin's certificate is checked (HlsTlsPolicy.h), else "unverified". Empty
  // for every other sender: the snapshot then omits the field.
  std::string tlsVerification;
  int64_t audioFramesSent = 0;
  int64_t audioBytesSent = 0;
  uint64_t droppedAudioPackets = 0;  // destination-local AAC queue shed
  int audioChannels = 0;
  int audioSampleRate = 0;
  std::string sendArtifactPath;
  int64_t sendBytesWritten = 0;
  std::string runtimeDetail;
  // POSIX: whether the transport child (ffmpeg) runs under corevideo-child-guard,
  // i.e. dies with the core even on SIGKILL. Absent = not applicable / not
  // launched yet (Windows uses a job object and never sets it).
  std::optional<bool> childGuarded;
  // PR22: every destination carries a lifecycle and a terminal outcome. Before
  // this an RTMP/SRT/NDI stream that died mid-show had NOTHING an operator or a
  // support bundle could read as a state — only free-text adapter status
  // strings that no consumer agreed on. Recording had per-stream outcomes;
  // senders had none. Populated centrally by MediaCore from the pure
  // core::SenderLifecyclePolicy, so the three adapters keep exactly one status
  // machine each instead of gaining a second.
  std::optional<contracts::OutputLifecycle> lifecycle;
  // PR19: the output supervisor's view of this destination — its process/run
  // generation, whether it is healthy on FRESH evidence (accepted units
  // advancing, not a launch), where it sits on the restart ladder, and whether
  // its media path is actually isolated from ours. Published verbatim into
  // sessionState so a support bundle from a machine we cannot see says which
  // destination failed, how often, and why we stopped restarting it.
  // Populated by modules::SupervisedOutputSender; absent when a build wires an
  // output sender without a supervisor (unit tests, the synthetic sender).
  std::optional<OutputSupervisorState> supervisor;
  // #597 Lever A. Set by the sender on every sync while it is running
  // GPU-direct; absent on the raw CPU path (which already drops stale frames
  // and is deliberately untouched by this lever) and on a sender that has not
  // started. MediaCore reads it and drives ICompositor::setEncoderExportDivisor.
  std::optional<OutputBackpressureState> backpressure;
  // AsyncOutputSender's own worker, independent of FFmpeg pipe writes. A
  // destination can stop accepting sync/audio while the encoder's separate
  // thread continues to write video; pipe telemetry alone misses that pause.
  struct AsyncWorkerState {
    std::string operation = "idle";
    std::string stage;
    std::int64_t operationAgeMs = 0;
    std::int64_t queuedItems = 0;
    std::int64_t droppedSyncs = 0;
    // #1683: syncs submitted to / sent by this worker over the last full second,
    // the oldest Program audio still waiting in its queue, and whether it is
    // behind (AsyncOutputSender::kBehind*).
    std::int64_t syncsSubmittedLastSecond = 0;
    std::int64_t syncsSentLastSecond = 0;
    std::int64_t pendingAudioMs = 0;
    bool behind = false;
    // Review of #1688: Program audio this worker dropped to its 5 s backlog cap.
    std::int64_t droppedAudioMs = 0;
  };
  std::optional<AsyncWorkerState> asyncWorker;
};

struct OutputSenderSession {
  std::string status = "idle";
  int activeSenderCount = 0;
  std::vector<OutputSender> senders;
  std::vector<std::string> warnings;
};

// GPU-direct input-frame acceptance can run ahead of a blocked mux pipe. Once
// measured compressed writes exist, those writes are the progress clock for
// lifecycle and supervision. Other adapters retain their existing counters.
[[nodiscard]] inline int64_t outputSenderProgressUnits(const OutputSender& sender) {
  return sender.muxInputVideo ? sender.muxInputVideo->payloadBytes
                              : sender.framesSent + sender.audioFramesSent;
}

struct OutputDestinationSettings {
  std::string id;
  std::string label;
  std::string protocol;
  std::string url;
  std::string streamKey;
  std::string ffmpegBinDirectory;
  std::string mode;
  std::string host;
  int port = 0;
  int latencyMs = 0;
  int latencyUs = 0;
  std::string passphrase;
  int keyLength = 0;
  std::string streamId;
  std::string ndiName;
  std::string ndiGroup;
  int fps = 30;
  // #1612: the destination's render size. The sender encodes at this size,
  // scaled up or down from whatever size Program renders. 0 = the Program size.
  // startProgramOutput fills it from streamOutputProfile unless the destination
  // carried its own (sizeExplicit).
  int width = 0;
  int height = 0;
  bool sizeExplicit = false;
  // Active Program buffer depth. The GPU-direct stream taps live pixels while
  // its audio tap is delayed for the buffered recording path.
  int programBufferFrames = 0;
  double targetBitrateMbps = 6.0;
  int audioBitrateKbps = 160;
  std::string videoCodec = "h264";
  // Set when the destination itself carried the field (#606). startProgramOutput
  // fills an unset field from streamOutputProfile and never overwrites a set one.
  bool fpsExplicit = false;
  bool targetBitrateExplicit = false;
  bool videoCodecExplicit = false;
  std::string encoderMode = "auto";
  double keyframeIntervalSeconds = 2.0;
  std::string rateControl = "cbr";
  std::string h264Profile = "high";
  int bFrames = 2;
  // Opt in to enhanced-RTMP (E-RTMP) so H.265/AV1 can ride the FLV transport
  // instead of being downgraded to H.264. Defaulted off so the guaranteed
  // H.264 + AAC baseline stays the safe default.
  bool allowEnhancedRtmp = false;
};

struct CaptureDeviceInfo {
  struct CpuArrivalEvidence {
    std::string sourceId;
    bool demanded = false;
    uint64_t observed = 0, accepted = 0, drained = 0, overflowed = 0, released = 0;
    size_t pending = 0, bytes = 0;
  };
  std::string id;
  std::string name;
  std::string kind;
  std::string vendor;
  std::vector<std::string> inputIds;
  std::vector<std::string> inputLabels;
  std::vector<bool> inputHasEmbeddedAudio;
  std::string selectedInputId;
  int width = 1920;
  int height = 1080;
  int frameRate = 30;
  std::string connectionState = "detected";
  bool signalPresent = false;
  int64_t droppedFrames = 0;
  int audioSyncOffsetMs = 0;
  std::string warning;
  // The underlying OS device identity (Windows device-interface symbolic link
  // for UVC devices). Lets the WinUI shell correlate a core-enumerated device
  // with its own WinRT enumeration even when the hashed stable ids disagree
  // (e.g. symbolic-link casing differences). Empty for devices that have no
  // OS-level identity (stub/virtual devices).
  std::string nativeDeviceId;
  std::optional<int64_t> decodedFrames;
  std::optional<int64_t> decodedAudioSamples;
  std::optional<int64_t> lastFrameAgeMs;
  std::optional<int64_t> decoderFailures;
  std::optional<int64_t> codecDecodeErrors;
  std::optional<int64_t> packetDecodeErrors;
  std::optional<double> rttMs;
  std::optional<CpuArrivalEvidence> isoCpuArrivals;
};

struct CaptureAudioSourceConfig {
  std::string captureDeviceId;
  std::string audioDeviceId;
  std::string audioDeviceName;
  std::string audioSourceKind = "none";
  std::string nativeAudioDeviceId;
  std::string audioDriverName;
  int audioSyncOffsetMs = 0;
  bool embedded = false;
};

struct CaptureAudioSourceMetrics {
  std::string captureDeviceId;
  std::string sourceId;
  std::string audioSourceKind;
  bool streaming = false;
  int64_t framesReceived = 0;
  int64_t emptyPacketPolls = 0;
  int sampleRate = 0;
  int channels = 0;
  std::string endpointId;
  std::string endpointName;
  std::string lastError;
  std::string warning;
  double peakDbfs = -120.0;
  double rmsDbfs = -120.0;
  bool signalPresent = false;
  int64_t framesRendered = 0;
  int64_t queuedFrames = 0;
  int64_t underrunCount = 0;
  int64_t startedAtMs = 0;
  int64_t lastFrameAtMs = 0;
  int64_t stoppedAtMs = 0;
};

struct SrtIngestSourceConfig {
  std::string id;
  std::string deviceId;
  std::string name;
  std::string mode = "listener";
  std::string host = "0.0.0.0";
  int port = 10000;
  int latencyMs = 120;
  std::string streamId;
  std::string passphrase;
};

struct RtmpIngestSourceConfig {
  std::string id;
  std::string deviceId;
  std::string name;
  std::string url;
};

class IAudioCaptureSource {
 public:
  virtual ~IAudioCaptureSource() = default;
  virtual void configure(const std::vector<CaptureAudioSourceConfig>& sources) = 0;
  virtual std::vector<AudioFrame> pollAudioFrames(int64_t timestampMs) = 0;
  [[nodiscard]] virtual std::vector<std::string> warnings() const { return {}; }
  [[nodiscard]] virtual std::vector<CaptureAudioSourceMetrics> metrics() const { return {}; }
};

// Cumulative source-pixel upload accounting for the GPU compositor's per-source
// texture cache. A source drawn in several passes (program + multiview + preview
// + participant export) must cost ONE upload per new frame, not one per draw —
// tests and rig telemetry assert that through these counters.
struct CompositorSourceTexStats {
  uint64_t cachedUploads = 0;   // source planes copied into a cached per-source texture
  uint64_t cacheHits = 0;       // draws served from the cache with no upload
  uint64_t textureCreates = 0;  // per-source GPU texture set (re)creations
  uint64_t scratchUploads = 0;  // legacy shared-scratch uploads (frames with no stable source id)
  uint64_t zeroCopyBinds = 0;   // native GPU images wrapped as a texture with NO upload (Metal IOSurface, N4)
  // Task 9 instrumentation (Metal only). D3D11 leaves passTimingsReported false
  // and the `[render] stages` line prints none of these, so it is unchanged.
  bool passTimingsReported = false;
  std::array<uint64_t, 4> uploadsByPass{};  // cachedUploads split: program, multiview, preview, source sheet
  uint64_t gpuProgramNs = 0;          // sum of GPUEndTime - GPUStartTime, Program command buffers
  uint64_t gpuProgramBuffers = 0;     // Program command buffers measured
  uint64_t gpuMultiviewNs = 0;        // the same for multiview command buffers
  uint64_t gpuMultiviewBuffers = 0;
};

// One immutable monitor job. Geometry/tally and pixels travel together; a late
// result must never be decorated with the next render tick's tile metadata.
enum class SourceMonitorConsumer { PreviewFallback, Inspector, Popout };
struct SourceMonitorDemand {
  std::string sourceId;
  SourceMonitorConsumer consumer = SourceMonitorConsumer::PreviewFallback;
  std::string instance;
};
struct GradePreviewDemand {
  std::string instanceId, sourceId;
  int64_t revision = 0;
  CompositorColorGrade grade;
  bool scopesEnabled = false, scopesOriginal = false, compareOriginal = false;
  int histogramMode = 1, waveformMode = 1, scopeView = 0;
  compositor::ScopeRoi scopeRoi;
  std::optional<CompositorOverlayContent> lowerThirdPreview;
  std::string lowerThirdPreviewSignature;
  std::string playMode;
  // Template-time elapsed: wall time since Play times playSpeed (animations.speed).
  double playElapsedMs = 0;
  double playSpeed = 1;
  // Present only on the private graphics monitor. The row's exact live instance IDs
  // are replaced by the draft in the monitor copy of the Preview scene.
  std::optional<std::vector<std::string>> rehearsalReplace;
};
struct GradePreviewSurface {
  GradePreviewDemand demand;
  uint64_t sourceEpoch = 0;
  int64_t sourceFrameId = 0, captureTimestamp100ns = 0;
  ParticipantSharedTexture texture;
  std::string status = "unavailable", reason;
  // Authored canvas diagnostics: the private compile and the overlay raster
  // preparation (layout + raster + upload) behind this revision's texture.
  double compileMs = 0, rasterMs = 0;
  struct Scopes {
    ParticipantSharedTexture texture;
    uint64_t sourceEpoch = 0;
    int64_t sourceFrameId = 0, captureTimestamp100ns = 0, revision = 0;
    bool original = false;
    compositor::ScopeRoi roi;
    compositor::ScopeRoiPixels roiPixels;
    std::string status = "preparing";
  } scopes;
};
struct MonitorCancellationState {
  std::atomic<uint64_t> epoch{0};
  std::atomic<bool> stopped{false};
};
struct ProgramDisplayObservation;
struct MonitorRenderRequest {
  // Immutable completed copy passed from the deadline owner to the monitor renderer.
  bool programCopyPrepared = false;
  bool programCopyOnly = false;
  int64_t programCopySlot = -1;
  std::shared_ptr<const GpuVideoFrame> readyProgramImage;
  std::shared_ptr<const ProgramDisplayObservation> readyProgramObservation;
  int64_t submittedNs = 0, workerStartedNs = 0, inputsPreparedNs = 0;
  int64_t producerStartedNs = 0, producerPreparedNs = 0;
  std::function<bool(ProgramFrameSharedTexture&, std::shared_ptr<const void>&)> acquireDeliveredProgram;
  int64_t sequence = 0;
  int64_t captureSlot = -1, captureAnchorNs = 0;
  int64_t programDisplayTargetNs = 0, programDisplayDeadlineNs = 0;
  int64_t programDisplayOffset100ns = 166666;
  CompositorRenderPlan programPlan;
  CompositorRenderPlan multiviewPlan;
  CompositorRenderPlan previewPlan;
  std::vector<VideoFrame> frames;
  std::vector<std::string> unavailableInputs;
  std::vector<MultiviewTileRect> tiles;
  std::vector<SourceMonitorDemand> sourceExports;
  std::vector<GradePreviewDemand> gradePreviews;
  bool multiviewActive = false;
  bool previewActive = false;
  bool bufferedProgram = false;
  ProgramFrameSharedTexture deliveredProgram;
  std::shared_ptr<const void> deliveredProgramOwner;
  std::shared_ptr<const MonitorCancellationState> cancellation;
  uint64_t cancellationEpoch = 0;
  bool cancelled() const {
    return cancellation && (cancellation->stopped.load(std::memory_order_relaxed) ||
        cancellation->epoch.load(std::memory_order_relaxed) != cancellationEpoch);
  }
};

struct MonitorInputObservation {
  std::string sourceId, state, reason;
  uint64_t sourceEpoch = 0, requestedEpoch = 0;
  int64_t frameId = 0, captureTimestamp100ns = 0;
};
enum class ProgramDisplayReason : uint32_t {
  None, ReadCapacity, QueryCreate, QueryRead, Import, TextureCreate, SrvCreate, FailedReader, Deadline, Cancelled
};
struct ProgramDisplayIncident {
  int64_t observedNs = 0, oldestReadAgeNs = 0;
  int64_t targetNs = 0, deadlineNs = 0;
  uint64_t requested = 0, copied = 0, generation = 0, completedSequence = 0;
  uint64_t pendingSequences[2] = {};
  uint64_t pendingGenerations[2] = {}, completedGeneration = 0;
  uint64_t subjectSequence = 0, subjectGeneration = 0;
  int64_t pendingAgesNs[2] = {};
  int64_t hresult = 0, deviceHresult = 0;
  uint32_t stage = 0, slot = 0, width = 0, height = 0, pending = 0;
  uint32_t pollFlags = 0;
  ProgramDisplayReason reason = ProgramDisplayReason::None;
  bool importCached = false;
};
struct ProgramDisplayObservation {
  bool observed = false;
  int64_t presentationOffset100ns = 166666;
  uint64_t generation = 0, requestedSequence = 0, copiedSequence = 0;
  int64_t frameNumber = 0, timelineTimestamp100ns = 0, age100ns = 0;
  uint64_t copies = 0, completedCopies = 0, reused = 0, refused = 0, skipped = 0, reordered = 0;
  int capacity = 0, gpuReads = 0;
  uint64_t allocatedBytes = 0;
  uint64_t readerEpoch = 0;
  int readerReadLimit = 2;
  std::array<uint64_t, 10> refusalReasons{};
  uint64_t capacityPressures = 0, admittedAfterPressure = 0, flushingPollRetirements = 0, lateSubmissions = 0;
  uint64_t gpuDeadlineCompletedReads = 0, gpuReadinessDeadlineMisses = 0;
  int64_t completionMaximumObservedAgeNs = 0;
  int64_t retryTotalNs = 0, retryMaximumNs = 0;
  uint64_t notReadyPolls = 0, traceOverwritten = 0, traceCaptureFailures = 0;
  int64_t lastHresult = 0;
  std::shared_ptr<const std::vector<ProgramDisplayIncident>> incidentTrace;
  std::string state = "unavailable";
};
struct MonitorRenderResult {
  int64_t completedAtNs = 0; // Actual immutable result publication, not observer wake time.
  uint64_t exportRetirementPending = 0, exportRetirementBytes = 0, exportRetirementRefused = 0;
  int64_t sequence = 0;
  ProgramFrameSharedTexture multiview;
  ProgramFrameSharedTexture preview;
  std::vector<MultiviewTileRect> tiles;
  std::vector<ParticipantSharedTexture> sources;
  std::vector<GradePreviewSurface> gradePreviews;
  // Cumulative private grade/rehearsal worker source texture allocations and uploads.
  uint64_t sourceTextureCreates = 0, sourceTextureUploads = 0;
  double workMs = 0;
  // An authored preview in this result is still preparing on an asynchronous
  // owner (private template compile, overlay raster, decoupled export). The
  // worker re-runs the same request shortly instead of waiting for the next
  // submission (perf/designer-live-preview). Bounded by the worker.
  bool retrySoon = false;
  uint64_t readyInputs = 0, heldInputs = 0, unavailableInputs = 0;
  uint64_t retainedInputs = 0, retainedInputBytes = 0, retentionRefusals = 0;
  std::vector<MonitorInputObservation> inputs;
  ProgramDisplayObservation programDisplay;
  // Live reader diagnosis is independent of the older exported canvas identity.
  ProgramDisplayObservation programDisplayReader;
};

struct MonitorRenderDiagnostics {
  static constexpr size_t InputCapacity = 64;
  static constexpr uint64_t InputByteBudget = 256ull * 1024 * 1024;
  bool enabled = false;
  uint64_t submitted = 0, completed = 0, superseded = 0, failed = 0;
  int pending = 0;
  int64_t lastSequence = 0;
  double lastWorkMs = 0;
  // Unknown for older/unsupported compositors. enabled retains its historical
  // meaning (worker exists), independently of backend readiness.
  std::string requestedMode = "unknown", effectiveMode = "unknown";
  std::string selectionSource = "unknown", readiness = "unavailable";
  std::string failureReason;
  uint64_t readyInputs = 0, heldInputs = 0, unavailableInputs = 0;
  uint64_t retainedInputs = 0, retainedInputBytes = 0, retentionRefusals = 0;
};

// The adapter a GPU compositor renders on (#1660). `software` is a software
// rasterizer (WARP, the "Microsoft Basic Render Driver" a GPU-less VM or CI
// runner gets): the renderer is still d3d11 and keeps its contract, only slower.
struct RendererAdapter {
  std::string name;  // empty when the compositor has no GPU adapter
  bool software = false;
};

class ICompositor {
 public:
  virtual ~ICompositor() = default;
  virtual std::string rendererName() const = 0;
  [[nodiscard]] virtual RendererAdapter rendererAdapter() const { return {}; }
  virtual ProgramFrame render(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) = 0;
  [[nodiscard]] virtual bool hasIsolatedMonitors() const { return false; }
  virtual void submitMonitors(MonitorRenderRequest /*request*/) {}
  [[nodiscard]] virtual std::shared_ptr<const MonitorRenderResult> latestMonitors() const { return {}; }
  [[nodiscard]] virtual MonitorRenderDiagnostics monitorDiagnostics() const { return {}; }
  [[nodiscard]] virtual bool supportsGradePreview() const { return false; }
  virtual void submitGradePreviews(MonitorRenderRequest /*request*/) {}
  [[nodiscard]] virtual std::shared_ptr<const MonitorRenderResult> latestGradePreviews() const { return {}; }
  [[nodiscard]] virtual MonitorRenderDiagnostics gradePreviewDiagnostics() const { return {}; }
  // The monitor load-shedding divisor (core/MonitorShedPolicy.h), handed over on each transition
  // (1 = healthy). Optional analysis work (Metal grade previews) gives way by it; the default
  // ignores it, so a compositor that does not override is unchanged (grading Phase 2, P4).
  virtual void setMonitorShedDivisor(int /*divisor*/) {}
  // Startup-only configuration. Unsupported compositors report zero active
  // frames, so consumers must not introduce an unmatched audio delay.
  virtual void configureProgramBuffer(int /*frames*/) {}
  // Terminal lifecycle barrier: call only after the render producer has joined.
  // Stops scheduled delivery without releasing resources retained by consumers.
  virtual void stopProgramDelivery() {}
  // Allocate startup resources before the render clock starts. No frames or
  // delivery timestamps may be produced by this call. Resize stays on render.
  virtual void prepareProgramBuffer(int /*width*/, int /*height*/) {}
  // Build the GPU pipeline (device, shader compile, pipeline states) ahead of
  // the first render. Called ONCE by the render thread before its clock starts
  // and OUTSIDE coreMutex, so a cold shader compile never becomes a lock hold
  // every command waits behind. Produces no frame. render() must still work
  // (building lazily) when this was never called. Default: nothing to warm.
  virtual void warmUp() {}
  virtual void setProgramProductionTiming(int64_t /*slot*/, int64_t /*anchorNs*/) {}
  virtual void beginMonitorTick(bool /*multiviewActive*/) {}
  // An isolated Preview can fence queued work even when the next pass is shed or absent.
  virtual void beginPreviewTick(bool /*active*/, uint64_t /*sceneRevision*/) {}
  [[nodiscard]] virtual int programBufferFrames() const { return 0; }
  // True when render() stamps ProgramFrame::programTick (strictly increasing per composite):
  // the core then publishes it as `compositedProgramTick`. Metal only; D3D11 accounts skipped
  // slots with ProgramSlotClock instead and keeps its snapshot shape.
  [[nodiscard]] virtual bool providesProgramTick() const { return false; }
  virtual bool latestDeliveredProgramFrame(ProgramFrame& /*out*/) const { return false; }
  virtual bool takeDeliveredProgramFrame(ProgramFrame& /*out*/, int /*timeoutMs*/) { return false; }
  [[nodiscard]] virtual ProgramBufferDiagnostics programBufferDiagnostics() const { return {}; }
  // Virtual camera: the render thread does a cheap GPU->GPU copy of the program
  // into a keyed-mutex shared texture (via the render plan's fullProgramReadback
  // flag); a dedicated device+thread reads it back AND converts it to NV12 off
  // the render/audio hot paths. This hands the caller (the audio/output worker)
  // the latest NV12 frame with a cheap ~3MB copy. Returns false when no new frame
  // is available. Defaulted to no-op so the software/stub compositor stays valid;
  // only the GPU adapter implements it.
  virtual bool takeVcamNv12(std::vector<uint8_t>& outNv12, int& width, int& height) {
    (void)outNv12;
    (void)width;
    (void)height;
    return false;
  }
  // Ownership-preserving output fan-out. D3D11 returns its immutable tap buffer
  // directly so recorder, stream and virtual camera can share it. Older
  // compositors bridge through their existing copy-out implementation.
  virtual bool takeVcamNv12Shared(std::shared_ptr<const std::vector<uint8_t>>& outNv12,
                                  int& width, int& height) {
    std::vector<uint8_t> copy;
    if (!takeVcamNv12(copy, width, height)) return false;
    outNv12 = std::make_shared<const std::vector<uint8_t>>(std::move(copy));
    return true;
  }
  // NDI graphics key. Does this compositor produce the graphics-only key at
  // all (plan flag graphicsKeyReadback)? Only the D3D11 adapter does; module
  // composition reports ndi-graphics-output as omitted everywhere else, so the
  // shell never offers a key that would only ever send nothing.
  [[nodiscard]] virtual bool supportsGraphicsKey() const { return false; }
  // The straight-alpha BGRA key for Program frame `programFrameNumber` (the
  // newest readback produced at or before it, so a buffered/delayed Program
  // gets the graphics that were on air WITH it), from a dedicated
  // device+thread readback. False while the key is warming or not requested;
  // a selection with `stale` set means "no fresh readback for 250 ms: send a
  // transparent key". See GraphicsKeyRing in GraphicsKeyPixels.h.
  virtual bool selectGraphicsKey(int64_t /*programFrameNumber*/, int64_t /*nowMs*/, GraphicsKeySelection& /*out*/) {
    return false;
  }
  // Is the key's GPU target / reader rig currently alive? Test and diagnostics
  // seam: it must read false once a plan stops asking for the key.
  [[nodiscard]] virtual bool graphicsKeyActive() const { return false; }
  // Studio key preview (plan flag graphicsKeyPreview). Only the D3D11 adapter
  // produces it; MediaCore reports state "unsupported" everywhere else.
  [[nodiscard]] virtual bool supportsGraphicsKeyPreview() const { return false; }
  // The preview's shell-facing shared texture once its deferred exporter is
  // ready and has published a frame; empty otherwise. `epoch` names the
  // exporter generation (a new exporter is a new handle). Render thread only.
  [[nodiscard]] virtual ProgramFrameSharedTexture graphicsKeyPreviewTexture(uint64_t& epoch) const {
    epoch = 0;
    return {};
  }
  // Test and diagnostics seam: what the preview currently holds and has done.
  struct GraphicsKeyPreviewObservation {
    bool targetAllocated = false;     // the 480x270 preview target
    bool exporterAllocated = false;   // its D3DDecoupledExport
    bool exporterReady = false;
    bool exporterCreatedOffCallerThread = false;  // Creation::Deferred, measured
    uint64_t draws = 0;               // passes that drew graphics
    uint64_t clears = 0;              // passes that cleared to transparent
    uint64_t exports = 0;             // frames handed to the exporter
    uint64_t allocations = 0;         // preview targets created
  };
  [[nodiscard]] virtual GraphicsKeyPreviewObservation graphicsKeyPreviewObservation() const { return {}; }
  // Composites the multiview grid into a second keyed-mutex DXGI shared texture
  // (the whole grid in one texture, the OBS/broadcast-multiviewer model) and
  // returns its handle/dimensions. Defaulted to an empty texture so the
  // software/stub compositor stays valid; only the GPU adapter implements it.
  virtual ProgramFrameSharedTexture renderMultiview(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) {
    (void)renderPlan;
    (void)frames;
    return {};
  }
  // Composites the PREVIEW scene into a third keyed-mutex DXGI shared texture
  // (its own render target, mirroring renderMultiview) and returns its handle/
  // dimensions. Defaulted to an empty texture so the software/stub compositor
  // stays valid; only the GPU adapter implements it.
  // Sources Phase 2 (S6): the source sheet, a fixed 4x4 grid where cell N is Show Input
  // slot N+1, rendered only while the Sources tab holds the demand lease. Default: no
  // texture (a compositor without it leaves the rows on their placeholder).
  virtual ProgramFrameSharedTexture renderSourceSheet(const CompositorRenderPlan& /*renderPlan*/,
                                                      const std::vector<VideoFrame>& /*frames*/) {
    return {};
  }
  virtual ProgramFrameSharedTexture renderPreview(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) {
    (void)renderPlan;
    (void)frames;
    return {};
  }
  // Upload accounting for the per-source texture cache. Defaulted to zeros so
  // the software/stub compositor stays valid; only the GPU adapter tracks it.
  [[nodiscard]] virtual CompositorSourceTexStats sourceTexStats() const { return {}; }
  // Windows D3D11: the Program compositor's own device as a GPU video consumer
  // (D3DVideoFrame.h). A source adapter that imports textures from another
  // process opens them on this device and emits images with a view for this
  // consumer (browser sources, OGraf lane 1 Task 5). Null when the compositor
  // takes no GPU source images (software, Metal, GPU ingress off).
  [[nodiscard]] virtual std::shared_ptr<D3DVideoConsumer> programVideoConsumer() const { return {}; }
  [[nodiscard]] virtual bool supportsGraphicsInstances() const { return false; }
  // True when the encoder should receive the FULL-resolution program
  // (ProgramFrame::programFullBgra) while recording. Default false: on
  // Windows the D3D11 path serves recording from the vcam tap economics and
  // setting fullProgramReadback would spin that tap for nothing. The Metal
  // adapter returns true — on Apple-silicon shared memory the full readback
  // is a cheap getBytes, and it is what lets the recording encoder mux
  // native-resolution program instead of the 320x180 preview.
  [[nodiscard]] virtual bool wantsFullProgramReadbackForRecording() const { return false; }

  // Does this compositor publish the full-resolution program as NV12
  // (ProgramFrame::programNv12)? The D3D11 adapter does — that tap is what feeds
  // the virtual camera and RTMP — while Metal publishes programFullBgra instead.
  // Recording uses it to mux real program pixels rather than the 320x180
  // preview; without it the whole show lands in a corner of a black frame.
  [[nodiscard]] virtual bool suppliesProgramNv12() const { return false; }
  // #1521: can this compositor fill ProgramFrame::programSizeNv12 when the render plan
  // asks (CompositorRenderPlan::programSizeNv12)? D3D11: while its Program buffer is
  // configured. Everyone else: false, and a larger recording keeps its old path.
  [[nodiscard]] virtual bool suppliesProgramSizeNv12() const { return false; }

  // PUSH the program tap at the RENDER cadence instead of waiting to be polled.
  //
  // The virtual camera used to be published by the ~50Hz audio/output worker,
  // which polls takeVcamNv12 once per tick. That worker's 20ms period is an
  // AUDIO constant (960 samples at 48k), and gating video on it meant a 60fps
  // program reached every output at 50fps — measured 2026-08-07: render thread
  // 59.7fps, output worker 49.7Hz, virtual camera published 50.0fps. That is 10
  // discarded frames a second AND up to 20ms of quantisation on a path whose
  // whole budget is one 16.7ms frame.
  //
  // The sink is invoked on the tap thread the moment a new NV12 frame exists,
  // holding NO compositor lock. The callee must be cheap and must not block on
  // the render thread. Setting or clearing the sink waits for any in-flight
  // call, so clear it before the callee is destroyed.
  // Ownership is shared so the tap can hand the same immutable NV12 frame to
  // multiple outputs without a 3 MB memcpy on its cadence. In particular, the
  // virtual-camera publisher queues this buffer to its own latest-frame worker;
  // a slow Windows Frame Server consumer must never pace streaming/recording.
  using VcamFrameBuffer = std::shared_ptr<const std::vector<std::uint8_t>>;
  using VcamFrameSink = std::function<void(VcamFrameBuffer nv12, int width, int height)>;
  using IdentifiedVcamFrameSink = std::function<void(VcamFrameBuffer nv12, int width, int height,
                                                     int64_t programSequence, int64_t deliveredAt100ns)>;
  virtual void setVcamFrameSink(VcamFrameSink /*sink*/) {}
  // Remote multiview spike (set-multiview-output, MultiviewEncodeTap.h): while
  // the tap is enabled, the multiview pass also feeds a dedicated encoder
  // export at the tap's fps. Any thread, any time; nullptr clears the lane. A
  // replaced or cleared tap stops advertising its export before this returns.
  // Exported by the one compositor that draws the multiview (MultiviewEncodeTapSet.h).
  virtual void setMultiviewEncodeTap(std::shared_ptr<MultiviewEncodeTap> /*tap*/) {}
  // CVP Remote (MultiviewEncodeHub): a further, independent encoder export lane
  // (up to kMultiviewEncoderLanes in all), so two encode sessions with
  // different profiles never share a keyed mutex. Refused (logged) when every
  // lane is taken or the tap already has a lane.
  virtual void addMultiviewEncodeTap(std::shared_ptr<MultiviewEncodeTap> /*tap*/) {}
  virtual void setIdentifiedVcamFrameSink(IdentifiedVcamFrameSink sink) {
    if (!sink) { setVcamFrameSink({}); return; }
    setVcamFrameSink([sink = std::move(sink)](VcamFrameBuffer bytes, int width, int height) {
      sink(std::move(bytes), width, height, 0, 0); // identity unavailable on older adapters
    });
  }
  // Does this compositor push frames to that sink? When it does, MediaCore must
  // NOT also publish from the output worker or every frame is published twice.
  [[nodiscard]] virtual bool publishesVcamFrames() const { return false; }
  // macOS virtual camera: mirror the vcam tap horizontally ON THE GPU (the
  // Mac backend's mirrorAppliedUpstream() contract). Default no-op: the
  // Windows publisher mirrors on its own path and never calls this.
  virtual void setVcamMirror(bool /*mirror*/) {}
  // Vcam tap dispatches skipped because both NV12 buffers were busy. Every
  // skip is a lost camera frame (per-frame delivery rule). 0 for compositors
  // without a GPU vcam tap.
  [[nodiscard]] virtual uint64_t vcamDispatchSkipped() const { return 0; }
  // macOS virtual camera: "" while the GPU vcam tap is healthy (or absent);
  // otherwise a warning beginning "CAMERA_TAP_PREP_FAILED:" (kernel compile or
  // buffer allocation failed, so no camera frame will ever be produced).
  // MediaCore folds it into the virtualCamera snapshot on the Mac backend only.
  [[nodiscard]] virtual std::string vcamTapWarning() const { return {}; }

  // #597 Lever A: FEED THE ENCODER FEWER FRAMES, at the one place that actually
  // paces it. The hardware encoder's thread advances on the KEYED MUTEX of the
  // encoder shared texture - it acquires, encodes, releases, and can only
  // acquire again once the compositor's next export releases a new frame. Task 1
  // measured this directly: skipping only the sender's submit() while still
  // exporting every render left the stream byte-identical (ratio 0.998), while
  // halving the EXPORT rate halved egress (0.500). So the throttle lives here,
  // in the producer, not in the sender.
  //
  // At divisor d this compositor exports the encoder texture on RENDER FRAME
  // NUMBERS divisible by d and holds the rest, so the resulting encoder input
  // rate is programFps / d - NOT a fixed 60/30/20/15 ladder.
  //
  // FINAL-REVIEW FINDING 9: that ladder was stated as an invariant here, in
  // CLAUDE.md and - load-bearingly - in the spec's justification for
  // kMaxDivisor ("15 fps is the lowest frame rate worth putting on air"). It is
  // only true AT A 60 fps PROGRAM. `startProgramOutput` clamps `outputFps_` to
  // 1-120, so at a 30 fps program the same ladder is 30 / 15 / 10 / 7.5 fps and
  // the floor's whole justification is gone. Say the function, not one of its
  // values: divisor 1/2/3/4 feeds programFps / 1, / 2, / 3, / 4 - which IS
  // 60/30/20/15 at the 60 fps program this product targets, and is the number
  // to recompute for any other configured rate.
  //
  // The encoder's DECLARED frame rate never changes, so bits-per-frame - and
  // with it per-frame quality - is untouched.
  //
  // Legacy/test control. Production stream congestion must not call this:
  // the encoder texture serves all destinations and stays at full cadence.
  // Defaulted to a no-op for Metal and stub compositors.
  virtual void setEncoderExportDivisor(int /*divisor*/) {}

  // The actual compositor export divisor and cumulative shed frames. Stream
  // congestion leaves these at 1/0; per-destination packet drops are reported
  // on each sender. D3D11 retains a test seam for explicit divisor drills.
  //
  // encoderExportShedFrames() is CUMULATIVE FOR THE LIFE OF THE PROCESS - it is
  // never reset when a stream stops, unlike the per-sender counters beside it
  // in OutputBackpressureState (divisor/enteredCount/discardedChunks/discardEvents
  // are all per-run). A consumer computing "this show shed N frames" must diff
  // it itself across the run boundary; reading it directly includes every
  // previous run's sheds.
  [[nodiscard]] virtual int encoderExportDivisor() const { return 1; }
  [[nodiscard]] virtual std::int64_t encoderExportShedFrames() const { return 0; }
  // Was this compositor exporting the dedicated encoder texture on its last
  // render tick (the last tick's `renderPlan.fullProgramReadback`)? This is not
  // "a stream is live" - `fullProgramReadback` is
  // `virtualCameraEnabled_ || outputActive || recording` (see MediaCore.cpp),
  // so `exporting` reads true with only the virtual camera on, or only a
  // recording running, and NO stream at all. It answers exactly one question:
  // "is SOMETHING consuming the encoder texture right now" - which is enough
  // tell whether the encoder texture is currently in use, independently of
  // destination queue pressure. Defaulted false so Metal/stub read as not
  // exporting, which is the honest answer for a compositor that never does.
  [[nodiscard]] virtual bool encoderExporting() const { return false; }
  // Phase 4 O4e: does this compositor produce ProgramFrame::encoderSharedTexture
  // at all (D3D11: a keyed-mutex texture; Metal: the IOSurface ring)? Feeds the
  // gpu-direct-stream-encode capability. Stub/software compositors: false.
  [[nodiscard]] virtual bool supportsEncoderTextureExport() const { return false; }

  // Trial output watermark (platform phase 2, contract P2; compositor/OutputWatermark.h).
  // A compositor with a stage (D3D11, Task 7) returns true, marks every output tap
  // (vcam, encoder texture, program-buffer NV12, NDI key) and never the display
  // texture, monitors or the Studio pixel signature. setOutputWatermark is called
  // only by MediaCore: once with the image at launch, once with nullptr to clear
  // it for good. The defaults have no stage: nothing is marked and the state is
  // Off; MediaCore reports a launched watermark on such a compositor as Unsupported.
  // Thread safety: setOutputWatermark is called on the command thread (MediaCore,
  // under coreMutex) while the render thread runs, and outputWatermarkState may be
  // read from any thread while the render thread changes it (Unavailable). Both
  // must be thread-safe without a lock on the render path: store the image
  // atomically and let the render thread adopt it at the start of its next frame
  // (D3D11: std::atomic_store + a revision counter; state in an atomic).
  [[nodiscard]] virtual bool supportsOutputWatermark() const { return false; }
  virtual void setOutputWatermark(std::shared_ptr<const compositor::WatermarkImage> /*image*/) {}
  [[nodiscard]] virtual compositor::OutputWatermarkState outputWatermarkState() const {
    return compositor::OutputWatermarkState::Off;
  }
};

// One clip, for the one decoder MediaTransports owns per source. Play, pause,
// and loop are properties of that clip. The compositor plan is not a decode
// request: a plan layer never carries play state.
struct MediaDecodeRequest {
  std::string kind;  // "media-video" or "media-background"
  std::string sourceId;
  std::string assetId;
  std::string assetKind;
  std::string assetPath;
  bool playing = false;
  bool loop = false;
  // #1670: the Program canvas (0 = not known yet: the core's default canvas).
  // A clip on the software (FFmpeg) path decodes at its own size capped at
  // this (MediaSoftwareDecodeSize.h); the GPU path ignores it.
  int canvasWidth = 0;
  int canvasHeight = 0;
};

class IMediaDecoder {
 public:
  virtual ~IMediaDecoder() = default;
  virtual std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t timestampMs) = 0;
  // Exact monotonic presentation time for scheduled media. Legacy adapters
  // retain their millisecond contract through this additive default.
  virtual std::vector<VideoFrame> pollMediaFramesAt100ns(const MediaDecodeRequest& request, int64_t timestamp100ns) {
    return pollMediaFrames(request, timestamp100ns / 10000);
  }
  virtual std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest& request, int64_t timestampMs) {
    (void)request;
    (void)timestampMs;
    return {};
  }
  [[nodiscard]] virtual std::vector<std::string> warnings() const { return {}; }
};

class IAudioMixer {
 public:
  virtual ~IAudioMixer() = default;
  virtual int64_t mix(const std::vector<AudioFrame>& frames) = 0;
  virtual AudioMixMetrics session() const = 0;
  // Most recent monitor (MON) bus as interleaved float PCM in [-1, 1] with
  // `monitorBusChannels()` channels at `monitorBusSampleRate()` Hz. Empty when
  // the last mix carried no real PCM signal (e.g. metadata-only frames), in
  // which case the monitor output stays armed but silent. Defaulted here so
  // mixers that have not yet grown a real bus tap stay valid.
  [[nodiscard]] virtual const std::vector<float>& monitorBusPcm() const {
    static const std::vector<float> kEmptyBus;
    return kEmptyBus;
  }
  [[nodiscard]] virtual int monitorBusSampleRate() const { return 48000; }
  [[nodiscard]] virtual int monitorBusChannels() const { return 2; }
};

// Real-time playout of the monitor (MON) bus to a host render device. The
// renderer never touches this directly; MediaCore opens it from the
// `sync-audio-monitor` command and pushes the mixer's monitor bus each tick.
// The default build wires a safe in-memory stub; a dev-gated WASAPI adapter
// drives a real Windows endpoint (createWasapiMonitorOutput, see below).
class IAudioMonitorOutput {
 public:
  virtual ~IAudioMonitorOutput() = default;
  // Opens (or re-targets) the render endpoint for `deviceId` ("" = system
  // default). `sampleRate`/`channels` describe the source bus; the adapter
  // converts to the device's own mix format. Returns true when a render
  // endpoint is ready. Idempotent for an already-open identical device.
  virtual bool start(const std::string& deviceId, int sampleRate, int channels) = 0;
  virtual void stop() = 0;
  // Submits `frameCount` interleaved sample-frames of `channels` float samples
  // in [-1, 1], scaled by linear `volume`. Returns true when the samples were
  // accepted by the endpoint. Real-time: may drop overflow rather than block.
  virtual bool render(const float* interleaved, int frameCount, int channels, double volume) = 0;
  [[nodiscard]] virtual bool active() const = 0;
  [[nodiscard]] virtual bool hardwareOutput() const { return false; }
  // Async device owners distinguish accepted intent from endpoint readiness.
  [[nodiscard]] virtual bool preparing() const { return false; }
  // -1 retains synchronous adapters' per-render acceptance accounting.
  [[nodiscard]] virtual std::int64_t acceptedFrameCount() const { return -1; }
  [[nodiscard]] virtual std::int64_t droppedFrameCount() const { return 0; }
  [[nodiscard]] virtual bool deviceDeliveryObserved() const { return active(); }
  [[nodiscard]] virtual std::string deviceName() const = 0;
  [[nodiscard]] virtual std::vector<std::string> warnings() const = 0;
  // Raw times the endpoint ran dry between fills. WASAPI inserts silence;
  // audibility depends on intent and content. Classification never deletes
  // these events (audio overhaul spec R5). Defaulted for the stub.
  [[nodiscard]] virtual std::int64_t underrunCount() const { return 0; }
  // Annotation only: never changes PCM, ring depth or endpoint ownership.
  virtual void setIntentionalSilence(bool) {}
  [[nodiscard]] virtual MonitorDeliveryEvidence deliveryEvidence() const {
    MonitorDeliveryEvidence value;
    value.rawEvents = underrunCount();
    value.observedAt100ns = monitorEvidenceNow100ns();
    return value; // legacy raw counter; event classification is unsupported
  }
  // The RESOLVED endpoint id of the device actually opened (IMMDevice::GetId),
  // which differs from the requested id when "" resolved to the OS default.
  // Compared against loopback capture endpoints to detect the monitor feeding
  // the very endpoint the loopback records (feedback loop — spec R6).
  [[nodiscard]] virtual std::string resolvedEndpointId() const { return {}; }
};

// The cheap per-item view of a recording writer (#529).
//
// `OutputSession` is the FULL status, and for the Media Foundation sink
// producing it means rebuilding every per-ISO status record (two mutexes and
// two string-bearing structs per ISO writer) and copying the whole struct by
// value. `AsyncEncoderSink`'s writer thread asked for that after EVERY queue
// item — ~540/s at eight ISOs plus Program at 60fps — when all it needed per
// item was "did the writer move, and did it fail".
//
// Splitting the two questions is what lets the full status be read rarely
// WITHOUT any sink ever answering a read with stale numbers: a submit-then-read
// caller (EncoderRecordingSession's tests, and anything that asks session()
// directly) still gets exact, current counts.
struct EncoderProgress {
  int64_t videoFramesWritten = 0;
  int64_t audioPacketsWritten = 0;
  int64_t droppedVideo = 0;
  int64_t droppedAudio = 0;
  std::string error;
  std::string warning;
  // Real file adapters require all selected tracks to commit before the UI
  // reports Recording. Legacy adapters retain their existing progress contract.
  bool allRecordingWritersCommitted = true;
};

class IEncoderSink {
 public:
  // Called once by AsyncEncoderSink before media submission. Each ISO file
  // may own an independent ordered writer; direct synchronous callers retain
  // their existing behavior.
  virtual void enableIndependentIsoWriters() {}
  // Source-local dispatch budgets are safe only with independent file workers.
  // Other platform adapters retain their existing dispatch capacity until wired.
  [[nodiscard]] virtual bool supportsIndependentRecordingQueues() const { return false; }
  // #1030: true when the sink abandoned a file writer thread that is still
  // running and still references the sink. Its owner must then leak the sink
  // at teardown instead of destroying it under that thread.
  [[nodiscard]] virtual bool mustOutliveTeardown() const { return false; }
  // #1636: a count that advances while a recording close is still making
  // progress (its writers accepting samples, draining, finalizing). Any
  // thread. A sink that cannot tell returns a constant, and its close is then
  // judged by time alone.
  [[nodiscard]] virtual uint64_t closeProgress() const { return 0; }
  virtual ~IEncoderSink() = default;
  // Cheap progress, called once per queue item by the async writer thread.
  // The DEFAULT derives it from session(), so every existing sink stays correct
  // with no edit — it simply does not get the saving. A sink whose session() is
  // expensive (the Media Foundation one) overrides this to read the counters it
  // already maintains, without rebuilding anything.
  [[nodiscard]] virtual EncoderProgress progress() const {
    const auto snapshot = session();
    return EncoderProgress{snapshot.recordingVideoFrameCount, snapshot.recordingAudioPacketCount,
                           snapshot.encoderQueueDroppedVideoFrames,
                           snapshot.encoderQueueDroppedAudioPackets, snapshot.recordingError,
                           snapshot.recordingWarning};
  }
  virtual void configureRecording(const RecordingSessionRequest& request) = 0;
  virtual OutputSession start(const std::vector<std::string>& destinations, const std::vector<std::string>& isoParticipantIds) = 0;
  virtual void submit(const ProgramFrame& frame) = 0;
  // ISO-1: mux each selected source's OWN video into its own MP4 (mapped
  // sourceId → per-source writer), alongside the program submit above. The
  // frames carry zero-copy shared_ptr payloads (I420 for Zoom → NV12 encoder
  // input, no CPU color-convert under any lock; any convert happens on the
  // async encoder thread). Default no-op keeps non-recording / stub sinks valid.
  virtual void submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) { (void)sources; }
  // ISO-2: mux each selected source's OWN raw-stem audio into its own MP4 (the
  // same sourceId → per-source writer map as submitIsoVideo), so each ISO is a
  // self-contained A+V file. Submitted every tick for every selected source:
  // entries with real PCM mux it; entries with empty PCM silence-fill that
  // stem's timeline to the shared epoch (spec §2c) so a gated guest's ISO has
  // silence exactly where they were not talking, staying sample-aligned to
  // program. Rides AsyncEncoderSink like the video, so a slow disk drops ISO
  // audio (→ silence in the stem, timeline intact), never program audio, never
  // a worker stall. Default no-op keeps non-recording / stub sinks valid.
  virtual void submitIsoAudio(const std::vector<IsoSourceAudio>& sources) { (void)sources; }
  // Mux real program-audio PCM alongside the video frames. `interleaved` holds
  // `frameCount` sample-frames of `channels` float samples in [-1, 1] at
  // `sampleRate` Hz. Default no-op so encoders that don't yet handle audio stay
  // valid; the stub recording sink counts the muxed packets/samples so the
  // recording proof can assert real audio, not a synthetic frame counter.
  virtual void submitAudio(const float* interleaved, int frameCount, int channels, int sampleRate) {
    (void)interleaved;
    (void)frameCount;
    (void)channels;
    (void)sampleRate;
  }
  // Preserve the producer timestamp across asynchronous writers. Legacy sinks
  // retain their existing audio behavior through this default forwarding seam.
  virtual void submitAudioAt(const float* interleaved, int frameCount, int channels, int sampleRate,
                             int64_t timelineTimestamp100ns) {
    (void)timelineTimestamp100ns;
    submitAudio(interleaved, frameCount, channels, sampleRate);
  }
  // Recording-only sample identity, counted before admission. Default preserves
  // legacy adapters; independent Program writers use gaps to insert silence.
  virtual void submitRecordingAudioAt(const float* interleaved, int frameCount, int channels, int sampleRate,
                                      int64_t timestamp100ns, std::optional<uint64_t> samplePosition) {
    (void)samplePosition;
    submitAudioAt(interleaved, frameCount, channels, sampleRate, timestamp100ns);
  }
  // A3 (VST latency compensation): the program-audio content latency added by
  // an active out-of-process plugin, in samples at the program rate. The
  // recording PTS clock latches it at the FIRST audio buffer of a session so
  // the muxed audio timeline reflects the delayed content (A/V stays true).
  // Must be thread-safe (called from the audio worker; implementations store
  // an atomic). Default no-op keeps non-recording sinks valid.
  virtual void setAudioContentLatencySamples(int latencySamples) { (void)latencySamples; }
  // #1649: AsyncEncoderSink holds a take's frames while the writer opens and then
  // drains that backlog. True from the applied Start until the backlog is back
  // within its steady cap. A sink with its own startup budget keeps it until then,
  // so the burst cannot overflow the smaller steady budget. Thread-safe.
  virtual void setStartupBacklogPending(bool pending) { (void)pending; }
  // Trial output watermark on each ISO feed (platform phase 2, Task 8 blends it
  // with compositor::blendI420 at the feed's own size). Called by MediaCore only:
  // the image at launch, nullptr to clear it for good. Must be thread-safe (an
  // atomic shared_ptr store; read once per ISO frame). Default: no ISO marking.
  virtual void setIsoWatermark(std::shared_ptr<const compositor::WatermarkImage> image) { (void)image; }
  // Finalize any open recording container(s) — moov write + writer close — so
  // the artifact on disk is playable the moment the operator stops recording,
  // WITHOUT tearing down the encoder session (streaming destinations keep
  // running). Before this seam existed the MP4 was only finalized by the sink
  // destructor (process exit) or the next start(), leaving a stopped recording
  // unplayable while the app kept running. Default no-op keeps sinks without
  // recording writers valid.
  virtual void stopRecording() {}
  virtual OutputSession session() const = 0;
};

class IOutputSender {
 public:
  virtual ~IOutputSender() = default;
  // Factory-time admission only. A constructed sender can still be unusable
  // when its FFmpeg or NDI runtime was not found. Query before wrapping it.
  virtual bool runtimeAvailableAtConstruction() const { return true; }
  // Push the program frame (and, optionally, the real program-audio mix) to the
  // active network destinations each tick. `programAudioPcm` is interleaved
  // float PCM in [-1, 1] with `audioChannels` channels at `audioSampleRate` Hz
  // (the F2 program-audio tap / master bus). Defaulted null so senders that do
  // not carry audio — and existing call sites — stay valid; the RTMP sender
  // muxes it as a real AAC track instead of its own silence (#1708).
  virtual OutputSenderSession sync(
      const std::vector<std::string>& destinations,
      const ProgramFrame* frame,
      double elapsedMs,
      const std::vector<OutputDestinationSettings>& destinationSettings = {},
      const std::vector<float>* programAudioPcm = nullptr,
      int audioChannels = 0,
      int audioSampleRate = 0) = 0;
  // Push program AUDIO alone, on the AUDIO cadence, decoupled from sync()'s video
  // cadence. Video and audio reach FFmpeg through SEPARATE inputs (a raw video
  // pipe and a PCM audio pipe), so they never needed to arrive together — but
  // carrying audio as a sync() argument tied both to one call, and that call was
  // the ~50Hz audio worker's. A 60fps program was therefore streamed at 50fps.
  // The video tick now calls sync() (video), the audio worker calls this.
  //
  // Senders that carry audio must treat "we have real audio" as STICKY state set
  // here, not as "this sync() call happened to carry PCM" — otherwise a video-only
  // sync looks like audio disappearing and restarts the encoder process.
  virtual void submitAudio(const std::vector<float>& /*pcm*/, int /*channels*/, int /*sampleRate*/) {}
  // The same block with the audio worker's steady-clock timeline time, which
  // the shared stream clock pairs with ProgramFrame::timelineTimestamp100ns to
  // anchor AAC to the compositor frame clock (#538 Slice 8). Legacy senders
  // keep their behavior through this default forwarding seam.
  virtual void submitAudioAt(const std::vector<float>& pcm, int channels, int sampleRate,
                             int64_t timelineTimestamp100ns) {
    (void)timelineTimestamp100ns;
    submitAudio(pcm, channels, sampleRate);
  }
  // Optional compressed Program audio. The composite encodes once and each
  // destination copies these same access units into its independent muxer.
  virtual void setSharedAacEnabled(bool /*enabled*/) {}
  virtual bool acceptsSharedAac() const { return false; }
  virtual void submitEncodedAudio(const ProgramAacPacket& /*packet*/) {}
  virtual OutputSenderSession fail(const std::string& destination, const std::string& message, double elapsedMs) = 0;
  virtual OutputSenderSession recover(const std::string& destination, double elapsedMs, const std::string& reason) = 0;
  // The destination's OWN SUPERVISOR restarting it automatically, as opposed to
  // recover(), which is the OPERATOR re-arming it. They were the same call until
  // #597 task 7 round 1, and a sender that holds its own restart floor cannot
  // treat them alike: a supervisor restart is precisely the restart the floor
  // exists to bound, while an operator is entitled to an immediate retry (the
  // house rule "an operator action always clears give-up"). The default forwards
  // to recover(), so every sender without a floor is unchanged - but the WRAPPER
  // LAW still applies: AsyncOutputSender / CompositeOutputSender /
  // SupervisedOutputSender must FORWARD it, or the distinction is silently
  // swallowed one layer up, which is the 1-arg connect() shape.
  virtual OutputSenderSession restartForSupervisor(const std::string& destination, double elapsedMs,
                                                   const std::string& reason) {
    return recover(destination, elapsedMs, reason);
  }
  virtual OutputSenderSession session() const = 0;
  // Optional lock-free stage of an in-flight sender call. AsyncOutputSender
  // reads this while its worker may be blocked; implementations must not take
  // a transport or state lock here.
  virtual const char* diagnosticStage() const { return ""; }
  // Non-blocking emergency cancellation used by the live async wrapper to
  // release a sender stuck in pipe/network I/O. Implementations should only
  // interrupt the transport here; normal state cleanup remains in sync().
  virtual void interrupt(const std::string&) {}
  // #1718: bytes this destination's transport has taken, read without the
  // sender's writer thread and without blocking (atomics only), so a supervisor
  // can tell a stuck writer from a dead stream. -1: not known for this sender.
  [[nodiscard]] virtual std::int64_t liveTransportProgressUnits(const std::string& /*destination*/) const {
    return -1;
  }
  // Test-only queue/encode-path seams are NOT on this interface: they live on
  // IBitstreamQueueTestAccess (BitstreamQueueTestAccess.h), reached through
  // createRtmpOutputSenderForTest() (#611).
};

// Session control for a capture adapter (#535 lifecycle slice). ISource stays
// delivery-only. Opening, selecting, offsetting, and retiring a device session
// is this contract. Frame polling is not: that remains on ICaptureDevice until
// the bus is the only consumer.
class ICaptureDeviceLifecycle {
 public:
  virtual ~ICaptureDeviceLifecycle() = default;
  virtual std::vector<CaptureDeviceInfo> enumerate() const = 0;
  virtual std::vector<CaptureDeviceInfo> selectInput(const std::string& deviceId, const std::string& inputId) = 0;
  virtual std::vector<CaptureDeviceInfo> setAudioSyncOffset(const std::string& deviceId, int offsetMs) = 0;
  virtual std::vector<CaptureDeviceInfo> connect(const std::string& deviceId) = 0;
  // Connect + emit this device's VideoFrames keyed by `outputSourceId` instead of
  // the adapter's own enumerated id. The shell (WinRT) and the core (Media
  // Foundation) hash the same physical camera to DIFFERENT stable ids, so without
  // this the native frame key never matches the shell's `capture:<shellId>`
  // routing and the tile stays a placeholder. Default: ignore the override and
  // connect normally (used by adapters whose ids already agree with the shell,
  // e.g. screen/window/SRT).
  virtual std::vector<CaptureDeviceInfo> connect(const std::string& deviceId,
                                                 const std::string& outputSourceId) {
    (void)outputSourceId;
    return connect(deviceId);
  }
  // Stop the device session and release its resources. Default no-op for
  // adapters without live sessions.
  virtual std::vector<CaptureDeviceInfo> disconnect(const std::string&) { return enumerate(); }
  virtual std::vector<CaptureDeviceInfo> configureSrtIngestSources(const std::vector<SrtIngestSourceConfig>&) { return enumerate(); }
  virtual std::vector<CaptureDeviceInfo> configureRtmpIngestSources(const std::vector<RtmpIngestSourceConfig>&) { return enumerate(); }
  // Shell-announced shared-memory session. Default no-op: only the WinUI bridge
  // maps a buffer. Callers must not cast to that adapter.
  virtual void registerCaptureBuffer(const std::string&, const std::string&, int, int) {}
  virtual void unregisterCaptureBuffer(const std::string&) {}
};

class ICaptureVideoConsumer {
 public:
  virtual ~ICaptureVideoConsumer() = default;
  virtual void publish(VideoFrame frame) = 0;
  virtual void end(const std::string& participantId) = 0;
};

class ICaptureAudioConsumer {
 public:
  virtual ~ICaptureAudioConsumer() = default;
  virtual void publish(AudioFrame frame) = 0;
};

struct CapturePreparationDiagnostics {
  bool enabled = false;
  std::string state = "unavailable", reason;
  uint64_t accepted = 0, refused = 0, prepared = 0, torn = 0, poolBusy = 0, failed = 0;
  size_t residentBytes = 0, budgetBytes = 0, active = 0, retiring = 0;
  uint64_t copyTotalNs = 0, copyMaximumNs = 0;
  std::string lastRefusalReason;
};

class ICaptureDevice : public ICaptureDeviceLifecycle {
 public:
  ~ICaptureDevice() override = default;
  // Complete replacement of the native representation demand snapshot. Legacy
  // adapters keep their existing CPU behavior; GPU capture may avoid readback
  // only after this explicit snapshot establishes that no CPU consumer exists.
  virtual void setVideoConsumerDemand(const std::vector<SourceVideoDemand>&) {}
  virtual CapturePreparationDiagnostics shmCapturePreparationDiagnostics() const { return {}; }
  // CPU recording arrivals are independent of the latest GPU preview/Program
  // slot. Drain all admitted frames, preserving their own identity and time.
  virtual std::vector<VideoFrame> takeCpuVideoFrames() { return {}; }
  // Publish what adapters have already pushed. The render tick does not pull
  // a frame vector. Video slots are re-published with this tick's timestamp so
  // a held picture stays on air and a frozen frameId can still age out.
  // Slots marked ended are removed. Audio packets are drained in order.
  void deliverVideo(ICaptureVideoConsumer& consumer, int64_t timestampMs) {
    captureVideoTick(timestampMs);
    std::vector<VideoFrame> frames;
    std::vector<std::string> ended;
    {
      std::lock_guard<std::mutex> lock(captureMailboxMutex_);
      for (auto it = videoSlots_.begin(); it != videoSlots_.end();) {
        if (it->second.ended) {
          ended.push_back(it->first);
          it = videoSlots_.erase(it);
        } else {
          frames.push_back(it->second.frame);
          ++it;
        }
      }
    }
    for (auto& frame : frames) {
      frame.timestampMs = timestampMs;
      consumer.publish(std::move(frame));
    }
    for (const auto& id : ended) consumer.end(id);
  }
  void deliverAudio(ICaptureAudioConsumer& consumer, int64_t timestampMs) {
    captureAudioTick(timestampMs);
    std::vector<AudioFrame> frames;
    {
      std::lock_guard<std::mutex> lock(captureMailboxMutex_);
      frames.swap(audioQueue_);
    }
    for (auto& frame : frames) consumer.publish(std::move(frame));
  }

 protected:
  // Adapters that learn about a frame only by looking (shared memory, a test
  // double) push during this hook. Adapters with their own arrival thread push
  // from that thread and leave the hook empty.
  virtual void captureVideoTick(int64_t) {}
  virtual void captureAudioTick(int64_t) {}

  void postVideo(VideoFrame frame) {
    const auto id = frame.participantId;
    std::lock_guard<std::mutex> lock(captureMailboxMutex_);
    videoSlots_[id] = VideoSlot{std::move(frame), false};
  }
  void postVideoEnd(const std::string& id) {
    std::lock_guard<std::mutex> lock(captureMailboxMutex_);
    auto& slot = videoSlots_[id];
    slot.ended = true;
    if (slot.frame.participantId.empty()) slot.frame.participantId = id;
  }
  // Replace the whole video set. Ids that disappeared are ended on the next deliver.
  void replaceVideo(std::vector<VideoFrame> frames) {
    std::unordered_set<std::string> live;
    std::lock_guard<std::mutex> lock(captureMailboxMutex_);
    for (auto& frame : frames) {
      auto id = frame.participantId;
      live.insert(id);
      videoSlots_[std::move(id)] = VideoSlot{std::move(frame), false};
    }
    for (auto& [id, slot] : videoSlots_) {
      if (!live.count(id)) slot.ended = true;
    }
  }
  void postAudio(AudioFrame frame) {
    std::lock_guard<std::mutex> lock(captureMailboxMutex_);
    audioQueue_.push_back(std::move(frame));
  }

 public:
  // Configured transport identities, including temporary PCM gaps. Must be a
  // cheap state snapshot, not device enumeration or network I/O.
  virtual std::vector<std::string> audioSourceIds() const { return {}; }

 private:
  struct VideoSlot {
    VideoFrame frame;
    bool ended = false;
  };
  std::mutex captureMailboxMutex_;
  std::map<std::string, VideoSlot> videoSlots_;
  std::vector<AudioFrame> audioQueue_;
};

struct ModuleSet {

  struct CapabilityConstruction {
    std::string state = "omitted";  // available | omitted | failed-to-construct
    std::string detail;
    std::string failureScope;  // "process" for in-process NDI; empty otherwise
  };
  // Recorded by the factory that actually attempted each adapter. The hello
  // profile consumes this, rather than guessing availability from build flags.
  std::map<std::string, CapabilityConstruction> capabilityConstruction;
  // False in a non-stub module set (#741): MediaCore then refuses zoom-join when no
  // Zoom engine is configured instead of serving its two-person stub meeting. The
  // stub set keeps it true, so tests and the CI stub tier still have a roster.
  bool permitStubZoomSession = true;

  std::unique_ptr<ICompositor> compositor;
  std::shared_ptr<CpuSourcePreparation> cpuSourcePreparation;
  // #535 slice 3b: the module set carries a DECODER FACTORY, not one
  // owner object. core::MediaTransports owns one decoder per media source
  // and calls this to open each. Empty on a platform with no media
  // decoder (and in the stub build), which is what MediaCore tests for.
  std::function<std::unique_ptr<IMediaDecoder>()> mediaDecoderFactory;
  std::unique_ptr<IAudioMixer> mixer;
  std::unique_ptr<IAudioMonitorOutput> monitorOutput;
  std::unique_ptr<IAudioCaptureSource> audioCapture;
  std::unique_ptr<IEncoderSink> encoder;
  std::unique_ptr<IOutputSender> outputSender;
  std::unique_ptr<ICaptureDevice> captureDevice;
};

ModuleSet createDefaultModules();
ModuleSet createStubModules();
// createDefaultModules(), but with the encoder wrapped in AsyncEncoderSink so its
// blocking disk I/O runs on a dedicated writer thread. This is for the LIVE process
// (main.cpp): the audio/output worker submits frames every tick, so a WriteSample
// stall must never collapse the worker or block stop-recording. Tests use
// createDefaultModules directly and keep the synchronous encoder.
ModuleSet createLiveServerModules();
std::unique_ptr<ICompositor> createD3D11Compositor(bool prepareCpuSources = false);
// The macOS Metal twin; returns nullptr unless COREVIDEO_WITH_METAL (mirrors
// the D3D11 null factory — each is non-null on at most one platform).
std::unique_ptr<ICompositor> createMetalCompositor();
// One MF decoder per call; empty on a build with no Media Foundation.
std::function<std::unique_ptr<IMediaDecoder>()> createMediaFoundationMediaDecoderFactory();
// One AVFoundation-backed MediaClipDecoder per call; empty unless COREVIDEO_WITH_AVF_MEDIA_DECODER.
std::function<std::unique_ptr<IMediaDecoder>()> createAvFoundationMediaDecoderFactory();
// The same decoder handing Metal the decoder's own IOSurface-backed buffer
// (no CPU BGRA copy, plan 2026-11-21 N4). Only for a Metal compositor: its
// frames carry no CPU pixels. Empty when the option is off.
std::function<std::unique_ptr<IMediaDecoder>()> createAvFoundationZeroCopyMediaDecoderFactory();
std::unique_ptr<IAudioMonitorOutput> createStubAudioMonitorOutput();
// macOS CoreAudio twins; nullptr unless COREVIDEO_WITH_COREAUDIO.
std::unique_ptr<IAudioMonitorOutput> createCoreAudioMonitorOutput();
std::unique_ptr<IAudioCaptureSource> createCoreAudioCaptureSource();
// macOS capture twins (AVFoundation cameras / ScreenCaptureKit screens+windows);
// nullptr unless COREVIDEO_WITH_AVF_CAPTURE / COREVIDEO_WITH_SCK.
std::unique_ptr<ICaptureDevice> createAvfCaptureDevice();
std::unique_ptr<ICaptureDevice> createSckScreenCaptureDevice();
std::unique_ptr<IAudioMonitorOutput> createWasapiMonitorOutput();
std::unique_ptr<IAudioCaptureSource> createStubAudioCaptureSource();
std::unique_ptr<IAudioCaptureSource> createWasapiAudioCaptureSource();
std::unique_ptr<IEncoderSink> createStubRecordingEncoderSink();
// The macOS AVFoundation/VideoToolbox twin; nullptr unless COREVIDEO_WITH_AVF_ENCODER.
std::unique_ptr<IEncoderSink> createAVFoundationEncoderSink();
std::unique_ptr<IEncoderSink> createMediaFoundationEncoderSink();
std::unique_ptr<IOutputSender> createRtmpOutputSender();
std::unique_ptr<IOutputSender> createSrtOutputSender();
// SRT delivery over the shared FFmpeg sender (same pipeline as RTMP, MPEG-TS
// container, srt:// endpoint). Defined in RtmpOutputSenderAdapter.cpp.
std::unique_ptr<IOutputSender> createFfmpegSrtOutputSender();
std::unique_ptr<IOutputSender> createHlsOutputSender();
std::unique_ptr<IOutputSender> createNdiOutputSender();
// Test seam: the Program NDI sender probing exactly `candidates` instead of the
// platform search list, so a test can model a machine with no NDI install.
// nullptr when NDI output is not built. Nothing outside native/tests calls it.
std::unique_ptr<IOutputSender> createNdiOutputSenderWithCandidatesForTest(std::vector<std::string> candidates);
// The NDI graphics-key sender: destination "ndi-graphics", a second libNDI
// source carrying ProgramFrame::graphicsKeyBgraShared as BGRA with straight
// alpha (fill+key in one stream) and no audio. Same runtime probe and build
// gate as createNdiOutputSender; nullptr when NDI output is not built.
std::unique_ptr<IOutputSender> createNdiGraphicsKeyOutputSender();
std::unique_ptr<ICaptureDevice> createSrtIngestCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation = {});
std::unique_ptr<ICaptureDevice> createRtmpIngestCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation = {});
std::unique_ptr<ICaptureDevice> createNdiReceiveCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation = {});
std::unique_ptr<ICaptureDevice> createDeckLinkCaptureDevice();
std::unique_ptr<ICaptureDevice> createAjaCaptureDevice();
// Native UVC webcam/capture-card ingest via Media Foundation (dev-gated behind
// COREVIDEO_WITH_UVC; returns nullptr otherwise). Enumerates VIDCAP devices,
// negotiates 1080p60-targeted formats (NV12/YUY2/MJPG), and delivers I420
// frames keyed "capture:<stableDeviceId>" straight into the compositor — no
// WinUI shared-memory hop. The WinUI bridge remains the fallback path and
// supersedes these frames for the same device id.
std::unique_ptr<ICaptureDevice> createUvcCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation = {});

// Screen capture via Windows.Graphics.Capture (docs/capture-sources-spec.md
// SC): monitors enumerate as "screen:<n>" capture devices; frames deliver as
// BGRA keyed "capture:screen:<n>". Dev-gated (COREVIDEO_WITH_WGC); nullptr
// when the flag is off.
std::unique_ptr<ICaptureDevice> createWgcScreenCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation = {});

}  // namespace corevideo::modules
