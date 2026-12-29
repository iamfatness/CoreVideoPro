#include "core/BoundedAsyncLog.h"
#include "core/RenderTickPhases.h"
#include "compositor/TilesDecorationParams.h"
// Metal GPU compositor adapter — the macOS twin of D3D11CompositorAdapter.
//
// Mirrors the D3D11 adapter's structure deliberately (resolveLayers ->
// drawLayer per layer -> readbacks) so the two stay reviewable side by side;
// the portable geometry/raster helpers (CompositorLayout.h, OverlayTileRaster,
// ProgramFramePreview) are shared, not duplicated. M1 scope (see
// docs/mac-port-phase3-metal-compositor.md): program render() at full layer
// parity. renderMultiview/renderPreview/takeVcamNv12 keep their interface
// defaults until M2/M3.
//
// Differences from the D3D11 adapter, all deliberate:
//  - Overlay layers composite CoreTextOverlayRaster's prepared texture (the
//    CompositorOverlayRaster twin, Metal graphics backend G1): rastered with
//    Core Text on a preparation worker, premultiplied, uploaded once, cached
//    by content. The render thread never rasters; a cold overlay draws the
//    Windows fallback (band + accent bar) until its texture is published.
//  - The render target uses storageModeShared (Apple-silicon unified memory),
//    so the CPU readbacks are a plain getBytes after waitUntilCompleted — no
//    staging-texture dance. fullProgramReadback fills ProgramFrame::
//    programFullBgra (the recording/encoder feed). The virtual camera has its
//    own GPU NV12 tap under COREVIDEO_WITH_MAC_VIRTUALCAM (vcamNv12Tap).
//  - programPixelSignature hashes the preview pixels (the stub's semantics)
//    rather than a center-pixel staging read.

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL

#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>

#include "compositor/CompositorFaultInjection.h"
#include "compositor/CompositorLayout.h"
#include "compositor/CompositorShaderParams.h"
#include "compositor/AdvancedGrade.h"
#include "compositor/MetalCompositorShaders.h"
#include "compositor/MetalGradePreview.h"
#include "modules/DeliveryCounterPattern.h"
#include "modules/Interfaces.h"
#include "modules/MonitorFrameAdmission.h"
#include "compositor/CoreTextOverlayRaster.h"
#include "compositor/OverlayRasterRetention.h"
#include "graphics/GraphicsCrawl.h"
#include "graphics/GraphicsMotion.h"
#include "graphics/GraphicsTemplate.h"
#include "modules/OverlayTileRaster.h"
#include "modules/ProgramFramePreview.h"
#include "compositor/MetalPixelBufferTextures.h"
#include "compositor/MetalCompositorLibrary.h"
#include "compositor/MetalBackdropBlur.h"  // P9 true backdrop blur ("glass")
#include "compositor/FitBlur.h"            // #1383 Fit + blur (the same blur, confined to a layer box)
#include "compositor/FocusBlur.h"          // #1420 focus pull (the same blur, one run's own atlas slice)
#include "compositor/MetalCompositorTestHooks.h"
#include "compositor/SourceUploadRing.h"
#include "compositor/MetalProgramBuffer.h"
#include "compositor/MetalProgramBufferTestAccess.h"
#include "core/ProgramBufferSchedule.h"
#include "core/ProgramDeliveryClock.h"

#include <cstdlib>
#include <optional>
#include <string_view>

// Tiles N1 seam (MetalTilesPixels.ABrokenEffectStillCompilesACleanLibrary):
// the library compile + clean-shader fallback, callable from a test.
id<MTLLibrary> compileMetalCompositorLibrary(id<MTLDevice> device, const char* source,
                                             bool& effectsAvailable, std::string& error) {
  effectsAvailable = true;
  NSError* nsError = nil;
  id<MTLLibrary> library = [device newLibraryWithSource:[NSString stringWithUTF8String:source]
                                                options:nil
                                                  error:&nsError];
  if (!library) {
    effectsAvailable = false;
    NSString* clean = [@"#define COREVIDEO_DISABLE_TILES_EFFECT 1\n" stringByAppendingString:
        [NSString stringWithUTF8String:source]];
    library = [device newLibraryWithSource:clean options:nil error:&nsError];
    if (library) ::corevideo::core::nativeLogf("[tiles] shader effect unavailable; rendering clean tiles.\n");
  }
  if (!library) error = nsError ? nsError.localizedDescription.UTF8String : "no diagnostics";
  return library;
}

bool metalCompositorLibraryFallbackForTest(const char* source, bool& effectsAvailable) {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return false;
    std::string error;
    return compileMetalCompositorLibrary(device, source, effectsAvailable, error) != nil;
  }
}

namespace corevideo::compositor {
namespace {
std::atomic<bool> g_tiledSourceUploadsForTest{false};
}  // namespace
void setMetalTiledSourceUploadsForTest(bool tiled) {
  g_tiledSourceUploadsForTest.store(tiled, std::memory_order_relaxed);
}
}  // namespace corevideo::compositor

namespace corevideo::modules {
namespace {

// Read once per new ring slot (never per frame).
bool tiledSourceUploadsForced() {
  return compositor::g_tiledSourceUploadsForTest.load(std::memory_order_relaxed);
}

bool frameHasContent(const VideoFrame& frame) {
  // A zero-copy media frame (N4) is content: its picture is an IOSurface.
  return frame.hasPixels() || frame.hasI420() || compositor::MetalPixelBufferTextures::canSample(frame);
}

uint32_t previewPixelSignature(const ProgramFramePreviewPixels& preview) {
  uint32_t hash = 2166136261u;  // FNV-1a 32
  for (const uint8_t byte : preview.bgra) {
    hash ^= byte;
    hash *= 16777619u;
  }
  return hash;
}

// Marks, per thread, that the Program-buffer lock is held (test observation:
// no frame is copied or destroyed under it).
thread_local bool tHoldingProgramBufferLock = false;
struct ProgramBufferLock {
  explicit ProgramBufferLock(std::mutex& m) : guard(m) { tHoldingProgramBufferLock = true; }
  ~ProgramBufferLock() { tHoldingProgramBufferLock = false; }
  std::lock_guard<std::mutex> guard;
};

class MetalCompositor final : public ICompositor {
  // Task 9 instrumentation: the pass a compositor cost is charged to.
  using MonitorPass = core::RenderTickPhases::MonitorPass;

 public:
  explicit MetalCompositor(bool previewOnly = false)
      : previewMailbox_(previewOnly ? nullptr : std::make_shared<PreviewMailbox>()),
        gradePreview_(previewOnly ? nullptr : MetalGradePreview::create()) {}

  ~MetalCompositor() override {
    // The Program buffer's stop joins its delivery thread. The compositor is
    // destroyed by its owner (never on the render thread, never under
    // coreMutex), so this is where the blocking half runs (review carry c).
    stopProgramBuffers();
    stopPreviewWorker();
#if COREVIDEO_WITH_MAC_VIRTUALCAM
    stopVcamTap();
#endif
    tapStop_.store(true, std::memory_order_release);
    if (tapWake_) {
      dispatch_semaphore_signal(tapWake_);
    }
    if (tapThread_.joinable()) {
      tapThread_.join();
    }
    if (encRingThread_.joinable()) {
      encRingThread_.join();
    }
    releaseEncoderRing();
    program_.release();
    multiview_.release();
    preview_.release();
  }

  std::string rendererName() const override { return "metal"; }

  // Metal graphics backend G2: templates are rastered by CoreTextOverlayRaster,
  // and this adapter emits the facts GraphicsInstances consumes (5.9), so the
  // core's graphics-* gate and the graphics-instances capability open.
  bool supportsGraphicsInstances() const override { return true; }

  // ── macOS Program buffer (S3), gated by COREVIDEO_MAC_PROGRAM_BUFFER=1 ─────
  // Startup only. The gate is latched here, compared as a string (exactly
  // "1"); a later env change has no effect.
  void configureProgramBuffer(int frames) override {
    const char* gate = std::getenv("COREVIDEO_MAC_PROGRAM_BUFFER");
    bufferEnabled_ = gate != nullptr && std::string_view(gate) == "1";
    requestedDepth_ = core::normalizeProgramBufferDepth(frames);
  }

  // Startup only, before the render clock starts (Interfaces.h). Produces no
  // frame. A mid-session size change is a resize (Task 6), handled by render().
  void prepareProgramBuffer(int width, int height) override {
    if (!bufferEnabled_) return;
    preparer_.start();
    retirer_.start();
    if (programBuffer_ && programBuffer_->matches(width, height, requestedDepth_)) return;
    std::shared_ptr<compositor::MetalProgramBuffer> previous;
    if (programBuffer_) {
      // Never dropped here (carry c): parked, stopped and released off the
      // render thread by stopProgramDelivery() or the destructor.
      programBuffer_->beginStop();
      previous = programBuffer_;
    }
    std::string error;
    std::shared_ptr<compositor::MetalProgramBuffer> made;
    const auto generation = ++programBufferGeneration_;
    // With the gate on, THIS is where the pipeline is built (outside coreMutex,
    // but on the RPC thread before the command loop starts), and the render
    // thread's warmUp() finds it built. The resize preparer reads device_ only
    // after this (its jobs are posted by render ticks that follow).
    if (!ensurePipeline("program buffer preparation, on the RPC thread before the command loop")) {
      error = "Metal pipeline unavailable: " + pipelineError_;
    } else {
      // Review round 1 (finding 5): the monitor queue and its glass scratch
      // (a second blur shader library) exist only with the buffer on.
      ensureMonitorResources();
      compositor::MetalProgramBufferConfig config;
      config.depth = requestedDepth_;
      config.width = width;
      config.height = height;
      config.generation = generation;
      config.displayExport = true;  // Stage 2 Task 3: the Program monitor follows delivered slots
      config.monitorLease = true;   // Stage 2 Task 5: the multiview PGM cell samples delivered slots
      made = compositor::MetalProgramBuffer::create(device_, config, compositor::makeProgramDeliveryWaiter(), error);
      if (made) {
        made->shareLogKeys(logKeys_);  // one host-sleep line per sleep, not per generation
        startPreviewWorker();
      }
    }
    {
      ProgramBufferLock guard(bufferMutex_);
      if (previous) retiredProgramBuffers_.push_back(previous);
      programBuffer_ = made;
      bufferGeneration_ = generation;
    }
    if (!made)
      ::corevideo::core::nativeLogf("[program-buffer-failure] stage=prepare generation=%llu slot=-1 error=%s\n",
                                    static_cast<unsigned long long>(generation), error.c_str());
  }

  // Non-zero after a failure too (spec 6.11): the audio delay never changes mid-session.
  int programBufferFrames() const override { return bufferEnabled_ ? requestedDepth_ : 0; }
  // render() stamps programTick_ on every frame (strictly increasing per composite).
  bool providesProgramTick() const override { return true; }

  // RENDER THREAD ONLY (MediaCore's render tick). The render thread is the
  // only writer of programBuffer_ once the clock runs, so it reads it without
  // bufferMutex_: the per-tick peek never waits on that lock, and it holds no
  // buffer reference of its own (it must never drop a buffer's last reference).
  bool latestDeliveredProgramFrame(ProgramFrame& out) const override {
    return programBuffer_ ? programBuffer_->latest(out) : false;
  }

  bool takeDeliveredProgramFrame(ProgramFrame& out, int timeoutMs) override {
    // The current generation's take() blocks up to timeoutMs, so it runs on a copy, outside bufferMutex_ plus coreMutex
    // (the render thread's swap must never wait for it). The video-output
    // thread holds no coreMutex here, and a retired buffer's last reference is
    // only ever dropped after its finishStop(), when the destructor no longer blocks.
    std::shared_ptr<compositor::MetalProgramBuffer> buffer;
    compositor::MetalProgramBuffer::DeliveredRef older;
    {
      ProgramBufferLock guard(bufferMutex_);
      // Older generations first, oldest first: frames a retired generation
      // delivered but nobody had taken (carryover_), then those still in a
      // retiring generation's FIFO. So the consumer receives every delivered
      // frame once, in delivery order, across a resize. Under the lock only
      // references move: no frame is copied or destroyed here.
      if (!carryover_.empty()) {
        older = std::move(carryover_.front());
        carryover_.pop_front();
      } else {
        for (const auto& retiring : retiring_)
          if (retiring->takeRef(older)) break;
      }
      if (!older.valid()) buffer = programBuffer_;
    }
    if (older.valid()) {
      compositor::MetalProgramBuffer::stamp(out, older);  // the copy, unlocked
      return true;  // `older` is released here, on the consumer thread, unlocked
    }
    if (buffer) return buffer->take(out, timeoutMs);
    // D3D11 parity: no buffer still honours the consumer's timeout.
    if (timeoutMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
    return false;
  }

  // The current generation's diagnostics plus every earlier generation's final
  // counters (retiredTotals) and the live counters of generations still
  // stopping, so a resize never makes delivered/underruns go backwards.
  ProgramBufferDiagnostics programBufferDiagnostics() const override {
    if (!bufferEnabled_) return {};  // exactly today's Metal answer (requestedFrames 3, "unsupported")
    ProgramBufferLock guard(bufferMutex_);
    ProgramBufferDiagnostics d;
    if (programBuffer_) {
      d = programBuffer_->diagnosticsQuiet();  // no logging under the lock
    } else {
      d.requestedFrames = programBufferFrames();
      d.status = "failed";
      d.generation = bufferGeneration_;
    }
    // Newest to oldest (retiring_ is in retirement order, retiredTotals_ is
    // older than all of it), so the first miss ends up the oldest generation's.
    for (auto it = retiring_.rbegin(); it != retiring_.rend(); ++it)
      addCounters(d, (*it)->diagnosticsQuiet(), Generation::Older);
    addCounters(d, retiredTotals_, Generation::Older);
    if (!programBuffer_) d.telemetryMeasured = true;  // the counts above are measured; no slots exist
    // Review round 1 (R-B5): the compositor's own counters. They live on the
    // compositor, not on a generation, so they are cumulative across a resize.
    d.monitorPassesSkippedMultiview = monitorPassesSkipped_[0].load(std::memory_order_relaxed);
    d.monitorPassesSkippedPreview = monitorPassesSkipped_[1].load(std::memory_order_relaxed) +
        previewMailbox_->skipped.load(std::memory_order_relaxed);
    d.monitorPassesSkippedSheet = monitorPassesSkipped_[2].load(std::memory_order_relaxed);
    d.renderThreadGpuWaits = renderThreadGpuWaits_.load(std::memory_order_relaxed);
    const auto skippedBy = [this](FallbackReason reason) {
      return renderPassesSkippedNoInflight_[static_cast<std::size_t>(reason)].load(std::memory_order_relaxed);
    };
    d.renderPassesSkippedNoInflightUntimed = skippedBy(FallbackReason::Untimed);
    d.renderPassesSkippedNoInflightRefused = skippedBy(FallbackReason::Refused);
    d.renderPassesSkippedNoInflightGenerationChange = skippedBy(FallbackReason::GenerationChange);
    d.scratchUploads = scratchUploadsTotal_.load(std::memory_order_relaxed);
    d.pgmCellAgeMeasured = pgmCellAgeMeasured_.load(std::memory_order_relaxed);
    d.pgmCellAgeMs =
        d.pgmCellAgeMeasured ? static_cast<double>(lastPgmCellAge100ns_.load(std::memory_order_relaxed)) / 1e4 : 0.0;
    // Task 5: wake lateness is cumulative across generations like the counts
    // (a resize never forgets a late wake). realtimePolicyApplied stays the
    // current generation's: it describes the delivery thread running now.
    compositor::MetalProgramBuffer::applyWakeLateness(d, wakeLatenessLocked());
    return d;
  }

  // bufferMutex_ held: every generation's wake lateness merged.
  core::WakeLatenessStats wakeLatenessLocked() const {
    core::WakeLatenessStats all = retiredWake_;
    if (programBuffer_) all.merge(programBuffer_->wakeLateness());
    for (const auto& retiring : retiring_) all.merge(retiring->wakeLateness());
    return all;
  }

  // Terminal barrier, called after the render producer joined (never on the
  // render thread or under coreMutex): the blocking stop is allowed here.
  void stopProgramDelivery() override {
    stopProgramBuffers();
    stopPreviewWorker();
  }

  void setProgramProductionTiming(int64_t slot, int64_t anchorNs) override {
    productionSlot_ = slot;
    productionAnchorNs_ = anchorNs;
  }

  ProgramFrame render(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) override {
    // programTarget_ points at program_ again however render() exits, a throw
    // included (Task 4 review): a stale slot view must never reach the next tick.
    struct ProgramTargetReset {
      PassTarget*& target;
      PassTarget* program;
      ~ProgramTargetReset() { target = program; }
    } programTargetReset{programTarget_, &program_};
    ++frameNumber_;
    // The render loop's slot (1-based), so skipped slots stay in the stream
    // timestamps; strictly increasing for callers that give no new slot.
    programTick_ = (std::max)(programTick_ + 1, productionSlot_ + 1);
    retainedOverlayRasters_.prune(static_cast<uint64_t>(frameNumber_));
    const auto deterministicPlan = sortCompositorRenderPlan(renderPlan);
    ProgramFrame frame;
    frame.width = deterministicPlan.width;
    frame.height = deterministicPlan.height;
    frame.layerCount = deterministicPlan.layers.empty() ? static_cast<int>(frames.size())
                                                        : static_cast<int>(deterministicPlan.layers.size());
    frame.frameNumber = frameNumber_;
    frame.programTick = programTick_;
    frame.renderPlanId = deterministicPlan.renderPlanId;
    frame.renderer = "metal";
    frame.health = deterministicPlan.warnings.empty() ? "live" : "degraded";
    frame.warnings = deterministicPlan.warnings;
    frame.renderPlanSignature = renderPlanSignature(deterministicPlan);

    if (!ensurePipeline()) {
      encExporting_.store(false, std::memory_order_release);
      frame.health = "degraded";
      frame.warnings.push_back("Metal compositor unavailable: " + pipelineError_);
      return frame;
    }
    if (!ensureTarget(program_, deterministicPlan.width, deterministicPlan.height)) {
      encExporting_.store(false, std::memory_order_release);
      frame.health = "degraded";
      return frame;
    }
    // Buffered Program (gate on, timed, same size as the slots): the pass
    // renders into a schedule-admitted slot. Refused or untimed: program_,
    // exactly as today, and the frame is not queued. A size change starts a
    // new generation off this thread (Task 6); until it is ready, timed
    // renders go to program_ and are refused as GenerationChange.
    const bool timed = productionSlot_ >= 0 && productionAnchorNs_ > 0;
    if (bufferEnabled_) maintainProgramBufferGeneration(timed);
    compositor::MetalProgramBuffer* const activeBuffer = programBuffer_.get();
    // Failed (GPU error, watchdog, failed preparation): loud and never
    // recovered. Program keeps rendering into program_, degraded.
    const bool programBufferDown = bufferEnabled_ && (!activeBuffer || activeBuffer->failed());
    if (programBufferDown && activeBuffer) activeBuffer->flushFailureLog();  // once; no lock held
    // Stage 2 Task 4: the monitor passes that follow this render (MediaCore calls
    // them on this thread, after render) never wait on the GPU while the buffer
    // is enabled and not failed. Gate off and failed keep today's waits exactly.
    // Latched here (render already read failed()), so a monitor pass takes no lock.
    monitorsUnwaited_ = bufferEnabled_ && !programBufferDown;
    BufferedProgramPass buffered(activeBuffer);
    // Review round 1 (R-B3): while buffered, a pass that goes to program_ (not
    // timed, refused by the schedule, or during a resize) takes the in-flight
    // slot WITHOUT waiting; none free, it is skipped and counted by this reason.
    FallbackReason fallbackReason = FallbackReason::Untimed;
    if (bufferEnabled_ && activeBuffer && timed && !resizePending_ && !programBufferDown &&
        activeBuffer->matches(program_.width, program_.height, requestedDepth_)) {
      buffered.slot = activeBuffer->beginFrame(productionSlot_, productionAnchorNs_);
      fallbackReason = FallbackReason::Refused;
    } else if (timed) {
      fallbackReason = FallbackReason::GenerationChange;  // resize pending, or the slots no longer match
    }
    programFallbackNonBlocking_ = monitorsUnwaited_ && !buffered.slot;
    programFallbackReason_ = fallbackReason;
    programPassSkipped_ = false;
    if (timed) {
      lastTimedSlot_ = productionSlot_;
      lastTimedAnchorNs_ = productionAnchorNs_;
    }
    if (buffered.slot) {
      slotTarget_.texture = buffered.slot->texture;
      slotTarget_.iosurface = nullptr;  // owned by the buffer; never released here
      slotTarget_.iosurfaceId = buffered.slot->iosurfaceId;
      slotTarget_.width = program_.width;
      slotTarget_.height = program_.height;
      programTarget_ = &slotTarget_;
    } else {
      programTarget_ = &program_;
    }
    targetWidth_ = programTarget().width;
    targetHeight_ = programTarget().height;
    // P9 glass scratch is reserved with the Program target (reuses what it
    // has; allocates only on a size change), never by a glass graphic on air.
    if (backdropBlur_.ready()) backdropBlur_.reserve(device_, targetWidth_, targetHeight_);
    // Stage 2 Task 4: the monitor queue's own glass scratch, reserved here too
    // (never by a glass graphic in a monitor pass), only while the monitors
    // encode on their own queue.
    if (monitorsUnwaited_ && monitorBackdropBlur_.ready())
      monitorBackdropBlur_.reserve(device_, targetWidth_, targetHeight_);
    backdropFailedThisFrame_ = false;
    fitBlurFailedThisFrame_ = false;
    focusFailedThisFrame_ = false;
    // The LIGHT display tick (skipCpuReadback) does NO readbacks and NO GPU
    // wait — an 8MB full-res readback under coreMutex at 60fps held the lock
    // at ~86%+ duty and starved every RPC request (sampled root cause of the
    // shell's request timeouts). fullProgramReadback is honored on the
    // throttled FULL renders only, which is also what feeds the encoder.
    // Stage 2 Task 3 (G4): an ADMITTED slot never takes the full tick, whatever
    // the plan says: no thumbnail/signature readback, no full-res tap and no
    // GPU wait of the slot on the render thread. Outputs consume the delivered
    // frame; the shell's monitor reads the display export.
    const bool fullTick = !renderPlan.skipCpuReadback && !buffered.slot;
    overlayRaster_.beginFrame();
    // Facts (draw-submitted, composition-eligible, ready, subject draws) are
    // collected on the PROGRAM pass only, as on Windows.
    traceFrame_ = &frame;
    currentPass_ = MonitorPass::Program;
    if (buffered.slot) {
      // Commit after build (review B2): encoded now, committed once the frame
      // below is final, so a degraded frame is delivered as degraded.
      buffered.commandBuffer = renderPassInto(programTarget(), deterministicPlan, frames,
                                              /*waitForCompletion=*/false, /*deferCommit=*/true);
    } else {
      renderPassInto(program_, deterministicPlan, frames, /*waitForCompletion=*/fullTick);
    }
    programFallbackNonBlocking_ = false;
    traceFrame_ = nullptr;
    if (programPassSkipped_) frame.warnings.push_back("program-pass-skipped-no-inflight");
    // Same frame warnings as D3D11CompositorAdapter::render: an overlay still
    // preparing (or failed) is named on the Program frame and degrades health.
    if (backdropFailedThisFrame_) frame.warnings.push_back("graphics-backdrop-unavailable");
    // #1383: a Fit + blur layer whose blur could not run drew plain fit bars.
    if (fitBlurFailedThisFrame_) frame.warnings.push_back("source-fit-blur-unavailable");
    // #1420: a focus run whose blur could not run drew sharp instead, and says so.
    if (focusFailedThisFrame_) frame.warnings.push_back("graphics-focus-unavailable");
    backdropFailedThisFrame_ = false;
    fitBlurFailedThisFrame_ = false;
    focusFailedThisFrame_ = false;
    if (programBufferDown) frame.warnings.push_back("program-buffer-failed");
    if (overlayRaster_.pendingThisFrame()) frame.warnings.push_back("graphics-preparing");
    if (overlayRaster_.failedThisFrame()) frame.warnings.push_back("graphics-preparation-failed");
    if (!frame.warnings.empty()) frame.health = "degraded";
    // Admit accepted Program resource work before private/Cue requests. These
    // nonblocking preparations do not turn a healthy Program into degradation
    // (D3D11CompositorAdapter::render parity).
    for (const auto& candidate : deterministicPlan.graphicsPreparations) {
      const auto& r = candidate.rect;
      overlayRaster_.rasterOverlayTexture(device_, candidate.overlay, {r.x, r.y, r.width, r.height}, targetWidth_,
                                          targetHeight_, candidate.layerId, true, candidate.graphicsPreparedResource);
      // The warning travels by reference (sharedReason): Segoe UI is the
      // default family, so nearly every graphic carries the Selawik
      // substitution warning, and copying it would allocate per graphic per
      // frame on the render thread.
      frame.graphicsFacts.push_back({candidate.graphicsInstanceId, candidate.graphicsRevision,
          overlayRaster_.preparationState(), {}, overlayRaster_.preparedResource(),
          candidate.overlay.graphicsContentHash, candidate.overlay.hasGraphicsContentHash,
          overlayRaster_.sharedWarning()});
    }
    overlayRaster_.beginFrame();
    // Graphics automation reads the plan it was composed from.
    if (renderPlan.observeGraphicsSubjects)
      frame.renderPlanEvidence = std::make_shared<const CompositorRenderPlan>(deterministicPlan);
#if COREVIDEO_WITH_MAC_VIRTUALCAM
    // EVERY tick, light ticks included: the camera is a 60 fps per-frame
    // output, and the light display tick IS the 60 Hz tick. No CPU wait here.
    // A skipped fallback pass (R-B3) composed nothing: no output gets program_'s
    // previous picture again (no output repeats or pads).
    if (renderPlan.vcamNv12Tap && !buffered.slot && !programPassSkipped_) {
      dispatchVcamTap();
    }
#endif

    frame.gpuComposed = !programPassSkipped_;
    if (buffered.slot) {
      // The frame is complete: hand a copy to the buffer, then commit. The
      // taps below encode on the same queue after this commit, so they read
      // this frame's pixels from the slot. The shell-facing Program surface is
      // the buffer's display export of DELIVERED slots (Stage 2 Task 3), which
      // latestDeliveredProgramFrame() names; this produced frame carries none.
      buffered.commit(frame);
#if COREVIDEO_WITH_MAC_VIRTUALCAM
      if (renderPlan.vcamNv12Tap) dispatchVcamTap();
#endif
    } else if (!programPassSkipped_) {
      frame.sharedTexture.iosurfaceId = program_.iosurfaceId;
      frame.sharedTexture.width = program_.width;
      frame.sharedTexture.height = program_.height;
      frame.sharedTexture.frameNumber = frame.frameNumber;
    }
    // Phase 4 O4b: the GPU-direct stream encoder's texture, on fast and full
    // ticks alike (the stream is a 60 fps output). Never waits on the GPU.
    if (!programPassSkipped_) exportEncoderTexture(frame, renderPlan.encoderTextureExport);
    // While an output/encoder session keeps every tick "full", cap the CPU
    // cost: readbacks every 2nd call (a 30fps encoder feed from a 60fps
    // render) and MOVE the full-res buffer instead of copying it. The
    // remaining alloc churn is bounded; the proper GPU-tap analogue is the
    // follow-up perf pass (docs/mac-port-phase4-swiftui-shell.md).
    // GPU→CPU readbacks from the full-res IOSurface target cost ~20ms for
    // 8MB (uncached memory — the repo's "minimize readback bytes" law; this
    // saturated coreMutex whenever the encoder was armed). The GPU downscales
    // program → 320x180 and the CPU reads 57KB. programFullBgra is
    // deliberately NOT filled: the encoder falls back to the preview exactly
    // like the Windows sink today; the full-res feed returns with the
    // GPU-tap analogue (documented follow-up in the Phase 4 spec).
    if (fullTick && !programPassSkipped_) {
      readPreviewViaGpuDownscale(frame.preview);
      frame.programPixelSignature = previewPixelSignature(frame.preview);
      if (renderPlan.fullProgramReadback) {
        harvestAndKickFullResTap(frame);
      }
    }

    // Evict cached source textures no pass has sampled recently (participant
    // left / source unrouted). Same 300-program-frame policy as D3D11.
    constexpr int64_t kSourceTexEvictAfterFrames = 300;
    for (auto it = sourceTextures_.begin(); it != sourceTextures_.end();) {
      it = (frameNumber_ - it->second.lastUsedFrame > kSourceTexEvictAfterFrames)
               ? sourceTextures_.erase(it)
               : std::next(it);
    }
    programTarget_ = &program_;
    return frame;
  }

  // ── Phase 4 O4b: the encoder IOSurface ring ─────────────────────────────
  // D3: a ring of three BGRA IOSurfaces, blitted from Program after the Program
  // pass while a stream destination is active. In-process IOSurfaceLookup finds
  // a NON-global surface (Task 0 row E-1), so the deprecated kIOSurfaceIsGlobal
  // the shell-facing Program surface needs is not used here. The VideoToolbox
  // encoder holds a slot's use count while it encodes; a slot in use is never
  // rewritten, and a tick with all three in use exports nothing (a counted shed).
  bool encoderExporting() const override { return encExporting_.load(std::memory_order_acquire); }
  bool supportsEncoderTextureExport() const override { return true; }
  std::int64_t encoderExportShedFrames() const override { return encShed_.load(std::memory_order_acquire); }

  CompositorSourceTexStats sourceTexStats() const override {
    CompositorSourceTexStats stats = stats_;
    stats.passTimingsReported = true;
    stats.gpuProgramNs = gpuPassTimes_->programNs.load(std::memory_order_relaxed);
    stats.gpuProgramBuffers = gpuPassTimes_->programBuffers.load(std::memory_order_relaxed);
    stats.gpuMultiviewNs = gpuPassTimes_->multiviewNs.load(std::memory_order_relaxed);
    stats.gpuMultiviewBuffers = gpuPassTimes_->multiviewBuffers.load(std::memory_order_relaxed);
    return stats;
  }

  bool wantsFullProgramReadbackForRecording() const override { return true; }

#if COREVIDEO_WITH_MAC_VIRTUALCAM
  // ── macOS virtual camera: GPU NV12 tap (roadmap M9.2) ──────────────────────
  // The sink runs on the vcam tap thread holding NO compositor lock. Setting or
  // clearing it waits for any in-flight call (MediaCore's teardown barrier).
  void setVcamFrameSink(VcamFrameSink sink) override {
    std::lock_guard<std::mutex> lock(vcamSinkMutex_);
    vcamSink_ = std::move(sink);
    identifiedVcamSink_ = {};
    vcamSinkPresent_.store(static_cast<bool>(vcamSink_), std::memory_order_release);
  }
  void setIdentifiedVcamFrameSink(IdentifiedVcamFrameSink sink) override {
    std::lock_guard<std::mutex> lock(vcamSinkMutex_);
    vcamSink_ = {};
    identifiedVcamSink_ = std::move(sink);
    vcamSinkPresent_.store(static_cast<bool>(identifiedVcamSink_), std::memory_order_release);
  }
  [[nodiscard]] bool publishesVcamFrames() const override { return true; }
  void setVcamMirror(bool mirror) override { vcamMirror_.store(mirror, std::memory_order_release); }
  [[nodiscard]] uint64_t vcamDispatchSkipped() const override {
    return vcamShared_->skipped.load(std::memory_order_acquire);
  }
  // Carried fix (Task 7): a failed preparation is permanent for this
  // compositor (the camera can never produce a frame), so it is reported, not
  // just logged once. MediaCore folds it into the virtualCamera snapshot.
  [[nodiscard]] std::string vcamTapWarning() const override {
    if (vcamPrepState_.load(std::memory_order_acquire) != kVcamPrepFailed) return {};
    return "CAMERA_TAP_PREP_FAILED: the GPU camera tap could not be prepared; restart CoreVideo Pro.";
  }
#endif

  // Second compositor pass: the whole multiview grid into its own
  // IOSurface-backed texture (the OBS/broadcast-multiviewer model). Mirrors
  // the D3D11 renderMultiview: saves/restores the program pass's canvas dims
  // so the draw helpers and the next render() are unaffected.
  ProgramFrameSharedTexture renderMultiview(const CompositorRenderPlan& renderPlan,
                                            const std::vector<VideoFrame>& frames) override {
    return renderSecondaryPass(multiview_, renderPlan, frames, /*waitForCompletion=*/true, MonitorPass::Multiview);
  }

  // Private per-source grade previews and scopes (grading Phase 2, G5/G6): delegated whole to
  // MetalGradePreview, which renders on its own thread, queue and textures, never this one's.
  bool supportsGradePreview() const override { return gradePreview_ != nullptr; }
  void submitGradePreviews(MonitorRenderRequest request) override {
    if (gradePreview_) gradePreview_->submit(std::move(request));
  }
  std::shared_ptr<const MonitorRenderResult> latestGradePreviews() const override {
    return gradePreview_ ? gradePreview_->latest() : nullptr;
  }
  MonitorRenderDiagnostics gradePreviewDiagnostics() const override {
    return gradePreview_ ? gradePreview_->diagnostics() : MonitorRenderDiagnostics{};
  }
  void setMonitorShedDivisor(int divisor) override {
    if (gradePreview_) gradePreview_->setMonitorShedDivisor(divisor);
  }

  void beginPreviewTick(bool active, std::uint64_t sceneRevision) override {
    if (!bufferEnabled_ || (previewActive_ == active && previewRevision_ == sceneRevision)) return;
    previewActive_ = active;
    previewRevision_ = sceneRevision;
    previewMailbox_->epoch->fetch_add(1, std::memory_order_release);
  }

  // Third compositor pass: the PREVIEW scene into its own IOSurface-backed
  // texture, identical machinery to renderMultiview.
  ProgramFrameSharedTexture renderPreview(const CompositorRenderPlan& renderPlan,
                                          const std::vector<VideoFrame>& frames) override {
    if (monitorsUnwaited_ && monitorQueue_) return submitPreview(renderPlan, frames);
    if (previewBuffered_) {
      previewBuffered_ = false;
      previewMailbox_->epoch->fetch_add(1, std::memory_order_release);
    }
    return renderSecondaryPass(preview_, renderPlan, frames, /*waitForCompletion=*/true, MonitorPass::Preview);
  }

  // Sources Phase 2 (S6): the source sheet into its own IOSurface. Not waited: like the
  // Program IOSurface, the shell samples it as-is, and a thumbnail must not block the
  // render thread on the GPU.
  ProgramFrameSharedTexture renderSourceSheet(const CompositorRenderPlan& renderPlan,
                                              const std::vector<VideoFrame>& frames) override {
    return renderSecondaryPass(sourceSheet_, renderPlan, frames, /*waitForCompletion=*/false, MonitorPass::Sheet);
  }

 private:
  struct ResolvedLayer {
    CompositorRenderPlanLayer plan;
    uint32_t color = 0xff444444;
    const VideoFrame* frame = nullptr;
  };

  // Task 9b (F1a): a CPU source's pixels live in a small ring of slots. A slot
  // is ONE shared MTLBuffer with linear textures over it (one per plane), so an
  // upload is a plain memcpy instead of replaceRegion's tiled swizzle. Each slot
  // carries a fence of the command buffers that sampled it
  // (compositor/SourceUploadRing.h): a slot is written only once all of them
  // completed, so an upload can never tear a frame the GPU is still reading,
  // whatever any pass waits for. The ring grows lazily (a ring the GPU drains
  // between uploads stays one slot) up to kSourceRingMaxSlots; past that the
  // upload waits for the oldest slot's readers.
  static constexpr int kSourceRingMaxSlots = 3;
  using SourceFence = compositor::SourceSlotFence<id<MTLCommandBuffer>, 8>;
  struct SourceSlot {
    id<MTLBuffer> buffer;  // nil for a tiled (replaceRegion) slot
    id<MTLTexture> bgra;
    id<MTLTexture> y;
    id<MTLTexture> u;
    id<MTLTexture> v;
    std::array<size_t, 3> offset{};
    std::array<size_t, 3> rowBytes{};
    int64_t frameId = -1;
  };

  struct SourceTex {
    // What a pass binds: the CURRENT slot's textures, or (zero-copy) the
    // decoder's IOSurface texture in `bgra`.
    id<MTLTexture> bgra;
    id<MTLTexture> y;
    id<MTLTexture> u;
    id<MTLTexture> v;
    int64_t frameId = -1;
    bool isI420 = false;
    int width = 0;
    int height = 0;
    int64_t lastUsedFrame = 0;
    // Zero-copy (N4): the source's current IOSurface binding; `bgra` is its
    // texture. Never uploaded into: a CPU frame for this source recreates.
    std::shared_ptr<compositor::PixelBufferBinding> zeroCopy;
    std::array<SourceSlot, kSourceRingMaxSlots> slots;
    std::array<SourceFence, kSourceRingMaxSlots> fences{};
    int slotCount = 0;
    int current = -1;
  };

  static bool commandBufferDone(id<MTLCommandBuffer> commandBuffer) {
    return commandBuffer == nil || commandBuffer.status >= MTLCommandBufferStatusCompleted;
  }

  // A render pass target backed by an IOSurface, so the composited result is
  // shareable cross-process by global ID (the macOS sibling of the keyed-mutex
  // DXGI shared texture; the shell resolves it with IOSurfaceLookup). The
  // IOSurfaceRef is a CF object ARC does not manage — released explicitly on
  // recreate and in the destructor.
  struct PassTarget {
    id<MTLTexture> texture;
    IOSurfaceRef iosurface = nullptr;
    uint32_t iosurfaceId = 0;
    int width = 0;
    int height = 0;
    // Bumped by every (re)allocation in ensureTarget. IOSurface ids are reused
    // by the kernel, so the id alone cannot tell a resized surface from the old.
    uint64_t allocation = 0;

    void release() {
      texture = nil;
      if (iosurface) {
        CFRelease(iosurface);
        iosurface = nullptr;
      }
      iosurfaceId = 0;
      width = 0;
      height = 0;
    }
  };

  // Every reader of this tick's Program pixels goes through here: the current
  // buffer slot during a buffered render(), program_ otherwise.
  PassTarget& programTarget() { return *programTarget_; }

  // Stage 2 Task 3 (test observation): a tap encoding a read of the LIVE
  // Program target during a render() whose slot the buffer admitted. Every
  // output must take the delivered frame under the buffer, so these stay 0.
  void noteBufferedLiveRead(std::uint64_t& counter) {
    if (programTarget_ == &slotTarget_) ++counter;
  }

  // One buffered Program pass (render thread). Every admitted ticket ends in
  // commitFrame (submitted) or abandonFrame on every path, an exception
  // included (review carry d); an encoded command buffer is always committed,
  // or its source-ring fences and zero-copy leases would never clear.
  struct BufferedProgramPass {
    explicit BufferedProgramPass(compositor::MetalProgramBuffer* b) : buffer(b) {}
    BufferedProgramPass(const BufferedProgramPass&) = delete;
    BufferedProgramPass& operator=(const BufferedProgramPass&) = delete;
    ~BufferedProgramPass() {
      if (!slot || committed) return;
      buffer->abandonFrame(*slot);
      if (commandBuffer) [commandBuffer commit];
    }
    void commit(const ProgramFrame& frame) {
      if (!commandBuffer) return;  // nothing encoded: the destructor abandons
      buffer->commitFrame(*slot, commandBuffer, frame);  // a copy; final content
      committed = true;
      [commandBuffer commit];
    }
    compositor::MetalProgramBuffer* buffer;
    std::optional<compositor::MetalProgramBuffer::Slot> slot;
    id<MTLCommandBuffer> commandBuffer = nil;
    bool committed = false;
  };

  // ── Program buffer generations (Task 6: resize) ────────────────────────
  // Render thread. A slot-size change posts a preparation job to the
  // PREPARER; until it completes, timed renders go to program_ and are refused
  // on the old buffer as GenerationChange. When the job is done the render
  // thread swaps pointers, beginStop()s the old buffer (non-blocking) and posts
  // it to the RETIRER, which runs finishStop() (up to 2 s of GPU work), hands
  // the frames it delivered but nobody took to the consumer (carryover_) and
  // drops it. Two workers, so a new preparation never waits behind an old
  // generation's 2 s finishStop. The render thread never waits on the GPU,
  // never joins a thread and never drops a buffer's last reference here.
  // A failed preparation leaves the Program buffer failed; the slots lost in
  // that window are then never counted as misses (MetalProgramBuffer.h).
  struct JobWorker {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::function<void()>> jobs;
    bool stopped = false;
    bool runQueuedOnStop = true;
    std::thread thread;

    void start() {
      std::lock_guard<std::mutex> guard(mutex);
      if (thread.joinable() || stopped) return;
      thread = std::thread([this] { loop(); });
    }
    bool post(std::function<void()> job) {
      {
        std::lock_guard<std::mutex> guard(mutex);
        if (!thread.joinable() || stopped) return false;
        jobs.push_back(std::move(job));
      }
      cv.notify_one();
      return true;
    }
    bool stopping() {
      std::lock_guard<std::mutex> guard(mutex);
      return stopped;
    }
    // runQueued=false discards jobs not yet started (a running one finishes).
    void stop(bool runQueued) {
      {
        std::lock_guard<std::mutex> guard(mutex);
        stopped = true;
        runQueuedOnStop = runQueued;
        if (!runQueued) jobs.clear();
      }
      cv.notify_all();
      if (thread.joinable()) thread.join();
    }
    void loop() {
      for (;;) {
        std::function<void()> job;
        {
          std::unique_lock<std::mutex> lock(mutex);
          cv.wait(lock, [this] { return stopped || !jobs.empty(); });
          if (jobs.empty() || (stopped && !runQueuedOnStop)) return;
          job = std::move(jobs.front());
          jobs.pop_front();
        }
        job();
      }
    }
  };

  void maintainProgramBufferGeneration(bool timed) {
    if (!programBuffer_) return;  // never prepared, or failed: stays down (D4 parity)
    if (resizePending_ && preparedReady_.load(std::memory_order_acquire)) swapToPreparedBuffer(timed);
    if (!programBuffer_) return;
    if (!resizePending_ && !programBuffer_->failed() &&
        !programBuffer_->matches(program_.width, program_.height, requestedDepth_))
      startResize();
    if (resizePending_ && timed) programBuffer_->refuseSlot(productionSlot_);
  }

  void startResize() {
    compositor::MetalProgramBufferConfig config;
    config.depth = requestedDepth_;
    config.width = program_.width;
    config.height = program_.height;
    config.generation = programBufferGeneration_ + 1;
    config.displayExport = true;  // every generation exports to its own display surface (G1)
    config.monitorLease = true;
    if (!preparer_.post([this, config] { prepareGenerationJob(config); }))
      return;  // the preparer is stopped (after stopProgramDelivery): stay on this buffer
    ++programBufferGeneration_;
    resizePending_ = true;
    // Once per resize (Task 4 review: the size-mismatch fallback is logged and
    // counted). The renders it sends to program_ are counted as GenerationChange
    // refusals on the old buffer.
    ::corevideo::core::nativeLogf(
        "[program-buffer] resize generation=%llu %dx%d: preparing off the render thread; timed Program renders "
        "go unbuffered (GenerationChange) until it is ready\n",
        static_cast<unsigned long long>(config.generation), config.width, config.height);
  }

  // Preparer: allocation and thread start happen here, never on the render
  // thread. A shutdown that began before create() skips it.
  void prepareGenerationJob(compositor::MetalProgramBufferConfig config) {
    std::string error;
    std::shared_ptr<compositor::MetalProgramBuffer> made;
    if (failNextPreparationForTest_.exchange(false, std::memory_order_acq_rel)) {
      error = "test-injected preparation failure";
    } else {
      auto waiter = compositor::makeProgramDeliveryWaiter();
      // Held across create(): stopProgramBuffers takes it to mark the shutdown,
      // so once shutdown began no create() can start (a running one finishes first).
      std::lock_guard<std::mutex> createGuard(createMutex_);
      if (shutdownBegun_) return;  // never create a generation nobody will use
      made = compositor::MetalProgramBuffer::create(device_, config, std::move(waiter), error);
      if (made) made->shareLogKeys(logKeys_);
    }
    {
      std::lock_guard<std::mutex> guard(preparedMutex_);
      preparedBuffer_ = std::move(made);
      preparedError_ = error;
    }
    preparedReady_.store(true, std::memory_order_release);
  }

  void swapToPreparedBuffer(bool timed) {
    std::shared_ptr<compositor::MetalProgramBuffer> next;
    std::string error;
    {
      std::lock_guard<std::mutex> guard(preparedMutex_);
      next = std::move(preparedBuffer_);
      error = std::move(preparedError_);
      preparedReady_.store(false, std::memory_order_relaxed);
    }
    resizePending_ = false;
    std::shared_ptr<compositor::MetalProgramBuffer> old = programBuffer_;
    if (old->failed()) {
      // The old generation failed while the new one was being prepared. A
      // failure never silently recovers: keep the failed buffer, retire the new one.
      if (next) {
        next->beginStop();
        retireBuffer(std::move(next));
      }
      return;
    }
    old->beginStop();  // non-blocking; from here the old schedule counts nothing
    if (next) {
      // The new generation takes over exactly the slots the old one will never
      // decide (frames lost to the stop, refusals still ahead), each under its
      // own reason; a slot the render loop skipped stays NeverProduced. It
      // continues the delivery sequence.
      std::array<core::ProgramLostSlot, 128> lost;
      const std::size_t lostCount = old->lostAtStop(lost.data(), lost.size());
      const auto undecided = old->nextUndecidedSlot();
      const std::int64_t firstSlot = undecided ? *undecided : (lostCount > 0 ? lost[0].slot : -1);
      // A host sleep the old generation observed (beginStop observes one it had
      // not yet woken for) travels with the hand-over: its slots are HostSleep.
      std::int64_t sleepFrom = 0, sleepTo = -1;
      if (!old->hostSleepWindow(sleepFrom, sleepTo)) sleepTo = -1;
      next->inheritFromPredecessor(firstSlot, timed ? productionAnchorNs_ : lastTimedAnchorNs_, lost.data(),
                                   lostCount, old->deliverySequenceEnd(), sleepFrom, sleepTo);
    } else {
      ::corevideo::core::nativeLogf("[program-buffer-failure] stage=prepare generation=%llu slot=%lld error=%s\n",
                                    static_cast<unsigned long long>(programBufferGeneration_),
                                    static_cast<long long>(timed ? productionSlot_ : -1), error.c_str());
    }
    {
      ProgramBufferLock guard(bufferMutex_);
      programBuffer_ = std::move(next);
      bufferGeneration_ = programBufferGeneration_;
    }
    retireBuffer(std::move(old));
  }

  // Render thread: `buffer` has had beginStop(). Parks it in retiring_ (its
  // counters stay in the diagnostics and the consumer still takes its frames)
  // and posts its finishStop to the retirer. The render thread's reference
  // goes away here, but retiring_ still holds one.
  void retireBuffer(std::shared_ptr<compositor::MetalProgramBuffer> buffer) {
    compositor::MetalProgramBuffer* raw = buffer.get();
    {
      ProgramBufferLock guard(bufferMutex_);
      retiring_.push_back(std::move(buffer));
    }
    // If the retirer is stopped (stopProgramDelivery ran), stopProgramBuffers() finishes it.
    retirer_.post([this, raw] { finishRetiringJob(raw); });
  }

  // Retirer: the blocking half of a retirement.
  void finishRetiringJob(compositor::MetalProgramBuffer* raw) {
    std::shared_ptr<compositor::MetalProgramBuffer> mine;
    {
      ProgramBufferLock guard(bufferMutex_);
      for (const auto& retiring : retiring_)
        if (retiring.get() == raw) mine = retiring;
    }
    if (!mine) return;
    mine->finishStop();
    // Reserved before the lock, so nothing below allocates while it is held.
    std::vector<compositor::MetalProgramBuffer::DeliveredRef> undelivered;
    undelivered.reserve(static_cast<std::size_t>(core::deliveredFifoCapacity(requestedDepth_)));
    std::vector<compositor::MetalProgramBuffer::DeliveredRef> dropped;
    std::shared_ptr<compositor::MetalProgramBuffer> failTarget;
    core::ProgramFailure failReason = core::ProgramFailure::None;
    {
      ProgramBufferLock guard(bufferMutex_);
      // A GPU error in one of its frames still in flight at the swap, or a
      // command buffer hung past finishStop's 2 s (quarantined: a GPU timeout),
      // fails the generation that replaced it (same GPU, same queue): a resize
      // never recovers from a GPU fault silently. Applied (and logged) below,
      // outside the lock.
      if (programBuffer_ && programBuffer_.get() != raw) {
        if (mine->failed()) failReason = mine->failure();
        else if (mine->quarantinedAtStop() > 0) failReason = core::ProgramFailure::GpuTimeout;
        if (failReason != core::ProgramFailure::None) failTarget = programBuffer_;
      }
      // Frames it delivered (and counted) but nobody took, a frame decided just
      // before its stop included: the consumer still receives them, in order,
      // ahead of every newer generation's frames. References only move here.
      mine->drainDeliveredRefs(undelivered);
      for (auto& ref : undelivered) carryover_.push_back(std::move(ref));
      const std::size_t cap = carryoverCapForTest_ > 0
                                  ? carryoverCapForTest_
                                  : static_cast<std::size_t>(2 * core::deliveredFifoCapacity(requestedDepth_));
      while (carryover_.size() > cap) {  // no consumer for a long time: bounded, counted like a FIFO drop
        dropped.push_back(std::move(carryover_.front()));  // destroyed below, unlocked
        carryover_.pop_front();
        ++retiredTotals_.overflows;
      }
      addCounters(retiredTotals_, mine->diagnosticsQuiet(), Generation::Newer);  // final: its thread is joined
      const auto counters = mine->scheduleCounters();
      for (std::size_t i = 0; i < retiredMisses_.size(); ++i) retiredMisses_[i] += counters.misses[i];
      retiredWake_.merge(mine->wakeLateness());  // final too
      for (auto it = retiring_.begin(); it != retiring_.end(); ++it) {
        if (it->get() == raw) {
          retiring_.erase(it);
          break;
        }
      }
    }
    // A failed target may have been retired meanwhile; then its own retirement
    // passes the failure on again.
    if (failTarget) failTarget->failFromPredecessor(failReason);
    dropped.clear();     // frame destruction: retirer thread, no lock held
    failTarget.reset();
    // `mine` is dropped here, on the retirer, after finishStop.
  }

  // Which generation `from` is relative to `into`. Counts simply add; the miss
  // records keep the OLDEST generation's first miss and the NEWEST one's latest
  // miss (production slots run on across generations). realtimePolicyApplied
  // and slotBytes stay `into`'s: they describe the current generation. Wake
  // lateness is merged separately from the raw stats (wakeLatenessLocked), since
  // a p99 cannot be added.
  enum class Generation { Older, Newer };
  static void addCounters(ProgramBufferDiagnostics& into, const ProgramBufferDiagnostics& from, Generation which) {
    into.produced += from.produced;
    into.delivered += from.delivered;
    into.underruns += from.underruns;
    into.overflows += from.overflows;
    into.gpuNotReady += from.gpuNotReady;
    into.deadlineMisses += from.deadlineMisses;
    into.displayUnconsumed += from.displayUnconsumed;
    into.displayBusy += from.displayBusy;
    into.displayExported += from.displayExported;
    into.displayExportFailures += from.displayExportFailures;
    into.displayExportBusy += from.displayExportBusy;
    into.monitorReadBusy += from.monitorReadBusy;
    into.displayExportTimeouts += from.displayExportTimeouts;
    into.leaseOverReleases += from.leaseOverReleases;
    into.missNeverProduced += from.missNeverProduced;
    into.missGpuLate += from.missGpuLate;
    into.missCompletionPending += from.missCompletionPending;
    into.missPreparationLate += from.missPreparationLate;
    into.missPublicationLate += from.missPublicationLate;
    into.missNoCapacity += from.missNoCapacity;
    into.missGenerationChange += from.missGenerationChange;
    into.missHostSleep += from.missHostSleep;
    into.missFailed += from.missFailed;
    const bool fromHasMiss = !from.firstMissReason.empty();
    const bool intoHasMiss = !into.firstMissReason.empty();
    if (fromHasMiss && (which == Generation::Older || !intoHasMiss)) {
      into.firstMissSlot = from.firstMissSlot;
      into.firstMissReason = from.firstMissReason;
    }
    if (fromHasMiss && (which == Generation::Newer || !intoHasMiss)) {
      into.latestMissSlot = from.latestMissSlot;
      into.latestMissReason = from.latestMissReason;
    }
  }

  // Blocking (joins delivery threads and both workers): owner thread only,
  // never render/coreMutex.
  void stopProgramBuffers() {
    {
      std::lock_guard<std::mutex> createGuard(createMutex_);  // waits for a create() already running
      shutdownBegun_ = true;
    }
    preparer_.stop(/*runQueued*/ false);  // a queued preparation is never created
    retirer_.stop(/*runQueued*/ true);    // every queued retirement finishes
    std::shared_ptr<compositor::MetalProgramBuffer> prepared;
    {
      std::lock_guard<std::mutex> guard(preparedMutex_);
      prepared = std::move(preparedBuffer_);
    }
    if (prepared) prepared->stop();
    std::shared_ptr<compositor::MetalProgramBuffer> current;
    std::vector<std::shared_ptr<compositor::MetalProgramBuffer>> retiring;
    {
      ProgramBufferLock guard(bufferMutex_);
      current = programBuffer_;
      retiring = retiring_;
    }
    if (current) current->stop();
    for (auto& buffer : retiring) finishRetiringJob(buffer.get());
    for (auto& retired : retiredProgramBuffers_) retired->stop();
    retiredProgramBuffers_.clear();
  }

  friend class compositor::MetalProgramBufferTestAccess;

  // ── pipeline ───────────────────────────────────────────────────────────────

  // Built ONCE per compositor: the Metal device, the compositor shader library
  // (a runtime compile through MTLCompilerService), four render pipeline states
  // and the P9 glass pass. With a cold shader cache this is the single most
  // expensive thing the compositor ever does: ~0.3 s on an M-series Mac, and
  // 1.6-4.2 s on the CI runner's paravirtual GPU, where it showed up as the
  // mac-show-drill's `[render] STALL ... slot=0 program=1.8 s` under coreMutex.
  // warmUp() runs it on the render thread BEFORE the render clock starts and
  // outside coreMutex; render() still builds lazily if nobody warmed up. The
  // mutex makes a warm-up racing a render (tests) build exactly once; the
  // atomic is the per-frame fast path.
  bool ensurePipeline(const char* context = "lazily, inside the first render") {
    if (pipelineReady_.load(std::memory_order_acquire)) {
      return true;
    }
    std::lock_guard<std::mutex> lock(pipelineInitMutex_);
    if (pipelineReady_.load(std::memory_order_relaxed)) {
      return true;
    }
    if (pipelineFailed_) {
      return false;
    }
    const auto buildStart = std::chrono::steady_clock::now();
    const bool built = buildPipelineLocked();
    ::corevideo::compositor::noteMetalPipelineBuildForTest();
    ::corevideo::core::nativeLogf("[compositor] Metal pipeline %s in %.1f ms (%s)\n", built ? "built" : "FAILED",
                                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - buildStart).count(),
                                  context);
    return built;
  }

 public:
  void warmUp() override { ensurePipeline("warm-up, before the render clock and outside coreMutex"); }

 private:
  bool buildPipelineLocked() {
    device_ = MTLCreateSystemDefaultDevice();
    if (!device_) {
      return fail("no Metal device");
    }
    queue_ = [device_ newCommandQueue];
    // Stage 2 Task 4: the monitor passes' own queue (and its glass scratch) are
    // built by ensureMonitorResources(), only when the Program buffer is
    // prepared (gate on). Gate off, neither exists.
    pixelBufferTextures_ = std::make_unique<compositor::MetalPixelBufferTextures>(device_);
    std::string libraryError;
    id<MTLLibrary> library = compileMetalCompositorLibrary(device_, kMetalCompositorShaderSource,
                                                           tilesEffectsAvailable_, libraryError);
    if (!library) {
      return fail(std::string("shader compile failed: ") + libraryError);
    }
    id<MTLFunction> vertexFn = [library newFunctionWithName:@"compositorVertex"];
    if (!vertexFn) {
      return fail("missing compositorVertex");
    }
    solidPipeline_ = makePipeline(library, vertexFn, @"compositorSolid", /*premultiplied=*/false);
    texturedPipeline_ = makePipeline(library, vertexFn, @"compositorTextured", false);
    i420Pipeline_ = makePipeline(library, vertexFn, @"compositorI420", false);
    overlayPipeline_ = makePipeline(library, vertexFn, @"compositorOverlay", /*premultiplied=*/true);
    if (!solidPipeline_ || !texturedPipeline_ || !i420Pipeline_ || !overlayPipeline_) {
      return fail(pipelineError_.empty() ? "pipeline creation failed" : pipelineError_);
    }
    MTLSamplerDescriptor* samplerDesc = [[MTLSamplerDescriptor alloc] init];
    samplerDesc.minFilter = MTLSamplerMinMagFilterLinear;
    samplerDesc.magFilter = MTLSamplerMinMagFilterLinear;
    samplerDesc.sAddressMode = MTLSamplerAddressModeClampToEdge;
    samplerDesc.tAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler_ = [device_ newSamplerStateWithDescriptor:samplerDesc];
    // P9 glass: compiled once with the pipeline. A failure leaves Program
    // working; a glass plate then degrades its frame with a named warning.
    std::string backdropError;
    if (!backdropBlur_.initialize(device_, backdropError))
      ::corevideo::core::nativeLogf("[backdrop] glass pass unavailable: %s\n", backdropError.c_str());
    // Published LAST (release): a render that sees ready sees every object above.
    pipelineReady_.store(true, std::memory_order_release);
    return true;
  }

  // Gate on only (prepareProgramBuffer, before the render clock; idempotent):
  // the monitor passes' own queue, and a second glass instance (its own scratch
  // planes) for passes encoded on it. Metal's automatic hazard tracking does not
  // order work across command queues, so Program (queue_) and a monitor glass
  // plate must never share the blur scratch.
  void ensureMonitorResources() {
    std::lock_guard<std::mutex> lock(pipelineInitMutex_);
    if (monitorQueue_ || !device_) return;
    monitorQueue_ = [device_ newCommandQueue];
    std::string monitorBackdropError;
    if (!monitorBackdropBlur_.initialize(device_, monitorBackdropError))
      ::corevideo::core::nativeLogf("[backdrop] monitor glass pass unavailable: %s\n", monitorBackdropError.c_str());
  }

  bool fail(const std::string& why) {
    pipelineFailed_ = true;
    pipelineError_ = why;
    ::corevideo::core::nativeLogf("[compositor] Metal pipeline unavailable: %s\n", why.c_str());
    return false;
  }

  id<MTLRenderPipelineState> makePipeline(id<MTLLibrary> library,
                                          id<MTLFunction> vertexFn,
                                          NSString* fragmentName,
                                          bool premultiplied) {
    id<MTLFunction> fragmentFn = [library newFunctionWithName:fragmentName];
    if (!fragmentFn) {
      pipelineError_ = std::string("missing fragment fn ") + fragmentName.UTF8String;
      return nil;
    }
    MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
    desc.vertexFunction = vertexFn;
    desc.fragmentFunction = fragmentFn;
    auto* color = desc.colorAttachments[0];
    color.pixelFormat = MTLPixelFormatBGRA8Unorm;
    color.blendingEnabled = YES;
    // Straight alpha (SrcAlpha, 1-SrcAlpha) for content; premultiplied
    // (One, 1-SrcAlpha) for the overlay raster — the same two blend states the
    // D3D11 adapter keeps.
    color.sourceRGBBlendFactor = premultiplied ? MTLBlendFactorOne : MTLBlendFactorSourceAlpha;
    color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    NSError* error = nil;
    id<MTLRenderPipelineState> state = [device_ newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!state && error) {
      pipelineError_ = error.localizedDescription.UTF8String;
    }
    return state;
  }

  bool ensureTarget(PassTarget& target, int width, int height) {
    width = std::max(16, width);
    height = std::max(16, height);
    if (target.texture && target.width == width && target.height == height) {
      return true;
    }
    target.release();
    // kIOSurfaceIsGlobal is deprecated but REQUIRED for the shell's
    // IOSurfaceLookup-by-ID: without it the lookup fails cross-process and
    // every monitor renders black while the core composites perfectly.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    NSDictionary* properties = @{
      (__bridge NSString*)kIOSurfaceWidth : @(width),
      (__bridge NSString*)kIOSurfaceHeight : @(height),
      (__bridge NSString*)kIOSurfaceBytesPerElement : @4,
      (__bridge NSString*)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
      (__bridge NSString*)kIOSurfaceIsGlobal : @YES,
    };
#pragma clang diagnostic pop
    target.iosurface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
    if (!target.iosurface) {
      return false;
    }
    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:static_cast<NSUInteger>(width)
                                                          height:static_cast<NSUInteger>(height)
                                                       mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    // IOSurface-backed textures live in unified/shared memory: getBytes
    // readbacks stay cheap, and the surface is shareable by global ID.
    desc.storageMode = MTLStorageModeShared;
    target.texture = [device_ newTextureWithDescriptor:desc
                                             iosurface:target.iosurface
                                                 plane:0];
    if (!target.texture) {
      target.release();
      return false;
    }
    target.iosurfaceId = IOSurfaceGetID(target.iosurface);
    target.width = width;
    target.height = height;
    ++target.allocation;
    return true;
  }

  // Program → small BGRA target (plain shared storage, not IOSurface) with
  // the textured pipeline at identity grade; CPU reads ~57KB.
  void readPreviewViaGpuDownscale(ProgramFramePreviewPixels& preview) {
    int previewWidth = 0;
    int previewHeight = 0;
    computeProgramFramePreviewSize(targetWidth_, targetHeight_, previewWidth, previewHeight);
    if (previewWidth <= 0 || previewHeight <= 0) {
      return;
    }
    if (!previewScaleTex_ || previewScaleWidth_ != previewWidth ||
        previewScaleHeight_ != previewHeight) {
      MTLTextureDescriptor* desc = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                       width:static_cast<NSUInteger>(previewWidth)
                                      height:static_cast<NSUInteger>(previewHeight)
                                   mipmapped:NO];
      desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      desc.storageMode = MTLStorageModeShared;
      previewScaleTex_ = [device_ newTextureWithDescriptor:desc];
      previewScaleWidth_ = previewWidth;
      previewScaleHeight_ = previewHeight;
    }
    if (!previewScaleTex_) {
      return;
    }
    @autoreleasepool {
      id<MTLCommandBuffer> commandBuffer = [queue_ commandBuffer];
      MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = previewScaleTex_;
      pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> encoder =
          [commandBuffer renderCommandEncoderWithDescriptor:pass];
      LayerShaderConstants constants{};
      constants.color[0] = constants.color[1] = constants.color[2] = constants.color[3] = 1.f;
      constants.uvScale[0] = constants.uvScale[1] = 1.f;
      [encoder setRenderPipelineState:texturedPipeline_];
      [encoder setFragmentBytes:&constants length:sizeof(constants) atIndex:0];
      [encoder setFragmentTexture:programTarget().texture atIndex:0];
      noteBufferedLiveRead(bufferedLiveReads_.preview);
      [encoder setFragmentSamplerState:sampler_ atIndex:0];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [encoder endEncoding];
      [commandBuffer commit];
      renderThreadGpuWaits_.fetch_add(1, std::memory_order_relaxed);
      [commandBuffer waitUntilCompleted];
    }
    preview.width = previewScaleWidth_;
    preview.height = previewScaleHeight_;
    preview.bgra.resize(static_cast<size_t>(previewScaleWidth_) * previewScaleHeight_ * 4u);
    [previewScaleTex_ getBytes:preview.bgra.data()
                   bytesPerRow:static_cast<NSUInteger>(previewScaleWidth_) * 4
                    fromRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(previewScaleWidth_),
                                               static_cast<NSUInteger>(previewScaleHeight_))
                   mipmapLevel:0];
  }

  // The GPU-tap analogue (Windows vcamTapLoop economics, Metal-shaped):
  // the render tick ONLY kicks a GPU blit program->tap texture; a dedicated
  // tap THREAD does the CPU readback off every core lock and publishes the
  // finished buffer; the next full tick SWAPS it into programFullBgra
  // (vector swap — zero copies under coreMutex). One frame of latency,
  // no stalls. (First attempt did getBytes inline under coreMutex and
  // starved requests again — 8MB CPU reads never belong on the core lock.)
  void harvestAndKickFullResTap(ProgramFrame& frame) {
    if (!tapTex_ || tapWidth_ != targetWidth_ || tapHeight_ != targetHeight_) {
      MTLTextureDescriptor* desc = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                       width:static_cast<NSUInteger>(targetWidth_)
                                      height:static_cast<NSUInteger>(targetHeight_)
                                   mipmapped:NO];
      desc.usage = MTLTextureUsageShaderRead;
      desc.storageMode = MTLStorageModeShared;
      tapTex_ = [device_ newTextureWithDescriptor:desc];
      tapWidth_ = targetWidth_;
      tapHeight_ = targetHeight_;
    }
    if (!tapTex_) {
      return;
    }
    ensureTapThread();
    {
      std::lock_guard<std::mutex> lock(tapMutex_);
      if (tapPublishedGeneration_ != tapConsumedGeneration_ && !tapPublished_.empty()) {
        frame.programFullBgra.width = tapWidth_;
        frame.programFullBgra.height = tapHeight_;
        frame.programFullBgra.bgra.swap(tapPublished_);
        tapConsumedGeneration_ = tapPublishedGeneration_;
      }
    }
    @autoreleasepool {
      id<MTLCommandBuffer> commandBuffer = [queue_ commandBuffer];
      id<MTLBlitCommandEncoder> blit = [commandBuffer blitCommandEncoder];
      [blit copyFromTexture:programTarget().texture toTexture:tapTex_];
      noteBufferedLiveRead(bufferedLiveReads_.fullRes);
      [blit endEncoding];
      __block dispatch_semaphore_t wake = tapWake_;
      [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
        dispatch_semaphore_signal(wake);
      }];
      [commandBuffer commit];
    }
  }

  static constexpr int kEncoderRingSize = 3;
  static constexpr int64_t kSlotBeingRewritten = -2;
  enum EncoderRingState : int { kEncRingNone = 0, kEncRingBuilding, kEncRingReady, kEncRingFailed };
  struct EncoderSlot {
    IOSurfaceRef surface = nullptr;
    id<MTLTexture> texture = nil;
    std::shared_ptr<std::atomic<int64_t>> published;
  };

  // Runs on encRingThread_ only. The render thread reads the ring only after
  // observing kEncRingReady (acquire).
  bool buildEncoderRing(id<MTLDevice> device, int width, int height) {
    @autoreleasepool {
      for (int i = 0; i < kEncoderRingSize; ++i) {
        NSDictionary* properties = @{
          (__bridge NSString*)kIOSurfaceWidth : @(width),
          (__bridge NSString*)kIOSurfaceHeight : @(height),
          (__bridge NSString*)kIOSurfaceBytesPerElement : @4,
          (__bridge NSString*)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
        };
        EncoderSlot& slot = encRing_[i];
        slot.surface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
        if (!slot.surface) return false;
        MTLTextureDescriptor* desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                               width:static_cast<NSUInteger>(width)
                                                              height:static_cast<NSUInteger>(height)
                                                           mipmapped:NO];
        desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        desc.storageMode = MTLStorageModeShared;
        slot.texture = [device newTextureWithDescriptor:desc iosurface:slot.surface plane:0];
        if (!slot.texture) return false;
        slot.published = std::make_shared<std::atomic<int64_t>>(-1);
      }
      return true;
    }
  }

  void releaseEncoderRing() {
    for (auto& slot : encRing_) {
      slot.texture = nil;
      if (slot.surface) CFRelease(slot.surface);
      slot.surface = nullptr;
      slot.published.reset();
    }
    encRingWidth_ = 0;
    encRingHeight_ = 0;
  }

  // Render thread. Never blocks on the GPU.
  void exportEncoderTexture(ProgramFrame& frame, bool wanted) {
    // One store per tick (review): a reader on the snapshot thread must never
    // see a transient false mid-render while the stream is healthy.
    const bool exported = exportEncoderTextureOnce(frame, wanted);
    encExporting_.store(exported, std::memory_order_release);
  }

  bool exportEncoderTextureOnce(ProgramFrame& frame, bool wanted) {
    int state = encRingState_.load(std::memory_order_acquire);
    if (state == kEncRingBuilding) return false;  // preparing: not exported, not a shed
    if (!wanted || !programTarget().texture) {
      // An idle export costs nothing: free the ring the first tick it is unwanted.
      if (state == kEncRingReady || state == kEncRingFailed) {
        if (encRingThread_.joinable()) encRingThread_.join();
        releaseEncoderRing();
        encRingState_.store(kEncRingNone, std::memory_order_release);
      }
      return false;
    }
    const bool sizeChanged = encRingWidth_ != programTarget().width || encRingHeight_ != programTarget().height;
    if ((state == kEncRingReady || state == kEncRingFailed) && sizeChanged) {
      if (encRingThread_.joinable()) encRingThread_.join();
      releaseEncoderRing();
      state = kEncRingNone;
      encRingState_.store(kEncRingNone, std::memory_order_release);
    }
    if (state == kEncRingFailed) return false;  // logged once by the builder; retried on a size change
    if (state == kEncRingNone) {
      if (encRingThread_.joinable()) encRingThread_.join();
      encRingWidth_ = programTarget().width;
      encRingHeight_ = programTarget().height;
      encRingState_.store(kEncRingBuilding, std::memory_order_release);
      id<MTLDevice> device = device_;
      const int width = programTarget().width;
      const int height = programTarget().height;
      encRingThread_ = std::thread([this, device, width, height] {
        const bool ok = buildEncoderRing(device, width, height);
        if (!ok) {
          ::corevideo::core::nativeLogf("[gpu-encode] metal encoder ring unavailable (%dx%d)\n", width, height);
        }
        encRingState_.store(ok ? kEncRingReady : kEncRingFailed, std::memory_order_release);
      });
      return false;
    }
    int chosen = -1;
    for (int k = 0; k < kEncoderRingSize; ++k) {
      const int index = (encNext_ + k) % kEncoderRingSize;
      if (!IOSurfaceIsInUse(encRing_[index].surface)) {
        chosen = index;
        break;
      }
    }
    if (chosen < 0) {
      encShed_.fetch_add(1, std::memory_order_acq_rel);
      return false;
    }
    EncoderSlot& slot = encRing_[chosen];
    const int64_t number = frame.frameNumber;
    auto published = slot.published;
    // Review: until this rewrite COMPLETES the slot must not still advertise
    // the frame it held, or a backlogged encoder would read it mid-blit under
    // the old frame's timestamp. -2 can never equal a frame number.
    published->store(kSlotBeingRewritten, std::memory_order_release);
    @autoreleasepool {
      id<MTLCommandBuffer> commandBuffer = [queue_ commandBuffer];
      id<MTLBlitCommandEncoder> blit = [commandBuffer blitCommandEncoder];
      [blit copyFromTexture:programTarget().texture toTexture:slot.texture];
      noteBufferedLiveRead(bufferedLiveReads_.encoder);
      [blit endEncoding];
      // Published on COMPLETION, never at commit: the encoder waits for this
      // number (up to 34 ms) before it reads the slot.
      [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
        published->store(number, std::memory_order_release);
      }];
      [commandBuffer commit];
    }
    frame.encoderSharedTexture.sharedHandleHex.clear();
    frame.encoderSharedTexture.iosurfaceId = IOSurfaceGetID(slot.surface);
    frame.encoderSharedTexture.width = encRingWidth_;
    frame.encoderSharedTexture.height = encRingHeight_;
    frame.encoderSharedTexture.format = "B8G8R8A8_UNORM";
    frame.encoderSharedTexture.frameNumber = number;
    frame.encoderSharedTexture.publishedFrameNumber = published;
    encNext_ = (chosen + 1) % kEncoderRingSize;
    return true;
  }

  void ensureTapThread() {
    if (tapThread_.joinable()) {
      return;
    }
    tapWake_ = dispatch_semaphore_create(0);
    tapStop_ = false;
    tapThread_ = std::thread([this] {
      std::vector<uint8_t> scratch;
      while (!tapStop_.load(std::memory_order_acquire)) {
        dispatch_semaphore_wait(tapWake_, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 4));
        if (tapStop_.load(std::memory_order_acquire)) {
          break;
        }
        id<MTLTexture> texture = tapTex_;
        const int width = tapWidth_;
        const int height = tapHeight_;
        if (!texture || width <= 0 || height <= 0) {
          continue;
        }
        scratch.resize(static_cast<size_t>(width) * height * 4u);
        [texture getBytes:scratch.data()
              bytesPerRow:static_cast<NSUInteger>(width) * 4
               fromRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(width),
                                          static_cast<NSUInteger>(height))
              mipmapLevel:0];
        std::lock_guard<std::mutex> lock(tapMutex_);
        tapPublished_.swap(scratch);
        ++tapPublishedGeneration_;
      }
    });
  }

#if COREVIDEO_WITH_MAC_VIRTUALCAM
  // ── vcam GPU NV12 tap ──────────────────────────────────────────────────────
  //
  // Render thread: encode vcamBgraToNv12 (program texture -> one of four shared
  // NV12 MTLBuffers) into its own command buffer right after the program pass
  // and commit; never waits. The completion handler marks the dispatch done
  // and wakes the tap thread. Tap thread: copies the finished NV12 ONCE into an
  // immutable shared buffer (the only CPU work: a 3,110,400-byte memcpy), frees
  // the GPU buffer, then calls the sink. Dispatches are delivered strictly in
  // dispatch order (FIFO), never by completion-handler arrival order.
  //
  // Everything the completion handler touches lives in VcamTapShared, owned by
  // shared_ptr, so a handler firing after the compositor is gone touches
  // nothing freed.
  //
  // FOUR buffers, not the plan's two (fix round 1, controller ruling): the
  // program pass lets 3 command buffers be in flight without blocking
  // (renderPassInto), so under GPU backlog up to 3 tap dispatches can be
  // pending at once, plus one being copied. Two buffers skipped a frame Program
  // still delivered as soon as GPU latency passed ~2 frames — and every skip is
  // a lost camera frame under the per-frame delivery rule. ~12 MB.
  //
  // The kernel compile and the buffer allocation run on a PREPARATION thread
  // the first time a plan asks for the tap (i.e. the tick after the camera is
  // enabled), never on the render thread: a shader compile there cost the
  // first tick ~34 ms. Until preparation finishes, ticks do not dispatch and
  // are NOT counted as skips — the camera stream has not started yet, so the
  // first delivered programSequence simply starts later (no gap inside the
  // stream).
  static constexpr int kVcamWidth = 1920;
  static constexpr int kVcamHeight = 1080;
  static constexpr size_t kVcamNv12Bytes = static_cast<size_t>(kVcamWidth) * kVcamHeight * 3 / 2;
  static constexpr int kVcamBufferCount = 4;
  static constexpr uint64_t kVcamLogEveryFrames = 600;

  enum class VcamSlotState { Free, Gpu, Copying };

  struct VcamPending {
    int slot = 0;
    int64_t sequence = 0;
    bool completed = false;
    bool gpuError = false;
    double gpuMs = 0.0;
  };

  struct VcamTapShared {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::shared_ptr<VcamPending>> fifo;
    VcamSlotState slots[kVcamBufferCount] = {};  // all Free
    bool stop = false;
    std::atomic<uint64_t> skipped{0};
  };

  struct VcamNv12ParamsHost {
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t mirror;
    uint32_t exact;
  };

  enum VcamPrepState : int { kVcamPrepNotStarted = 0, kVcamPrepRunning, kVcamPrepReady, kVcamPrepFailed };

  // Runs on vcamPrepThread_ only. Writes vcamPipeline_/vcamBuffers_, which the
  // render and tap threads read only after observing kVcamPrepReady (acquire).
  bool buildVcamPipeline(id<MTLDevice> device) {
    @autoreleasepool {
      ::corevideo::compositor::invokeVcamTapPrepareHook();
      if (::corevideo::compositor::vcamTapPrepFailureArmed()) {
        ::corevideo::core::nativeLogf("[virtualcam] mac gpu tap unavailable: forced by test\n");
        return false;
      }
      NSError* error = nil;
      id<MTLLibrary> library =
          [device newLibraryWithSource:[NSString stringWithUTF8String:kVcamNv12KernelSource]
                               options:nil
                                 error:&error];
      id<MTLFunction> function = library ? [library newFunctionWithName:@"vcamBgraToNv12"] : nil;
      id<MTLComputePipelineState> pipeline =
          function ? [device newComputePipelineStateWithFunction:function error:&error] : nil;
      bool ok = pipeline != nil;
      for (int i = 0; i < kVcamBufferCount && ok; ++i) {
        vcamBuffers_[i] = [device newBufferWithLength:kVcamNv12Bytes options:MTLResourceStorageModeShared];
        ok = vcamBuffers_[i] != nil;
      }
      if (!ok) {
        ::corevideo::core::nativeLogf("[virtualcam] mac gpu tap unavailable: %s\n",
                                      error ? error.localizedDescription.UTF8String : "no diagnostics");
        return false;
      }
      vcamPipeline_ = pipeline;
      return true;
    }
  }

  // Render thread. Never blocks: kicks preparation once, then reports whether
  // the tap may dispatch this tick.
  bool vcamTapReady() {
    const int state = vcamPrepState_.load(std::memory_order_acquire);
    if (state == kVcamPrepReady) {
      return true;
    }
    if (state == kVcamPrepNotStarted) {
      vcamPrepState_.store(kVcamPrepRunning, std::memory_order_release);
      id<MTLDevice> device = device_;
      vcamPrepThread_ = std::thread([this, device] {
        const bool ok = buildVcamPipeline(device);
        vcamPrepState_.store(ok ? kVcamPrepReady : kVcamPrepFailed, std::memory_order_release);
      });
    }
    return false;
  }

  void dispatchVcamTap() {
    if (!vcamSinkPresent_.load(std::memory_order_acquire) || !programTarget().texture) {
      return;
    }
    if (!vcamTapReady()) {
      return;
    }
    ensureVcamTapThread();
    auto shared = vcamShared_;
    auto pending = std::make_shared<VcamPending>();
    pending->sequence = frameNumber_;
    {
      std::lock_guard<std::mutex> lock(shared->mutex);
      int slot = -1;
      for (int i = 0; i < kVcamBufferCount; ++i) {
        if (shared->slots[i] == VcamSlotState::Free) {
          slot = i;
          break;
        }
      }
      if (slot < 0) {
        // Every buffer busy (GPU still writing / tap still copying). This is a
        // lost camera frame — counted, logged, never hidden.
        const uint64_t skipped = shared->skipped.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (skipped == 1 || skipped % 60 == 0) {
          ::corevideo::core::nativeLogf("[virtualcam] mac gpu tap skipped dispatch (all NV12 buffers busy) frame %lld skipped %llu\n",
                                        static_cast<long long>(frameNumber_),
                                        static_cast<unsigned long long>(skipped));
        }
        return;
      }
      shared->slots[slot] = VcamSlotState::Gpu;
      pending->slot = slot;
      shared->fifo.push_back(pending);
    }
    const VcamNv12ParamsHost params{
        static_cast<uint32_t>(programTarget().width), static_cast<uint32_t>(programTarget().height),
        vcamMirror_.load(std::memory_order_acquire) ? 1u : 0u,
        (programTarget().width == kVcamWidth && programTarget().height == kVcamHeight) ? 1u : 0u};
    @autoreleasepool {
      id<MTLCommandBuffer> commandBuffer = [queue_ commandBuffer];
      id<MTLComputeCommandEncoder> encoder = [commandBuffer computeCommandEncoder];
      [encoder setComputePipelineState:vcamPipeline_];
      [encoder setTexture:programTarget().texture atIndex:0];
      noteBufferedLiveRead(bufferedLiveReads_.camera);
      [encoder setBuffer:vcamBuffers_[pending->slot] offset:0 atIndex:0];
      [encoder setBytes:&params length:sizeof(params) atIndex:1];
      [encoder dispatchThreads:MTLSizeMake(kVcamWidth / 2, kVcamHeight / 2, 1)
          threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
      [encoder endEncoding];
      [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        std::lock_guard<std::mutex> lock(shared->mutex);
        pending->completed = true;
        pending->gpuError = completed.status != MTLCommandBufferStatusCompleted;
        pending->gpuMs = (completed.GPUEndTime - completed.GPUStartTime) * 1000.0;
        shared->cv.notify_all();
      }];
      [commandBuffer commit];
    }
  }

  void ensureVcamTapThread() {
    if (vcamThread_.joinable()) {
      return;
    }
    auto shared = vcamShared_;
    // Started only after preparation is Ready, so vcamBuffers_ is final here.
    vcamThread_ = std::thread([this, shared] {
      uint64_t windowFrames = 0;
      double gpuSum = 0, gpuMax = 0, copySum = 0, copyMax = 0;
      int64_t windowFirstSequence = 0;
      auto windowStart = std::chrono::steady_clock::now();
      for (;;) {
        std::shared_ptr<VcamPending> next;
        {
          std::unique_lock<std::mutex> lock(shared->mutex);
          shared->cv.wait(lock, [&] {
            return shared->stop || (!shared->fifo.empty() && shared->fifo.front()->completed);
          });
          if (shared->stop) {
            return;
          }
          next = shared->fifo.front();
          shared->fifo.pop_front();
          shared->slots[next->slot] = VcamSlotState::Copying;
        }
        ICompositor::VcamFrameBuffer frame;
        double copyMs = 0;
        if (!next->gpuError) {
          const auto copyStart = std::chrono::steady_clock::now();
          const auto* bytes = static_cast<const uint8_t*>(vcamBuffers_[next->slot].contents);
          frame = std::make_shared<const std::vector<uint8_t>>(bytes, bytes + kVcamNv12Bytes);
          copyMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copyStart).count();
        }
        {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->slots[next->slot] = VcamSlotState::Free;
        }
        if (!frame) {
          ::corevideo::core::nativeLogf("[virtualcam] mac gpu tap command buffer failed; frame %lld lost\n",
                                        static_cast<long long>(next->sequence));
          continue;
        }
        {
          std::lock_guard<std::mutex> lock(vcamSinkMutex_);
          if (identifiedVcamSink_) {
            identifiedVcamSink_(frame, kVcamWidth, kVcamHeight, next->sequence, 0);
          } else if (vcamSink_) {
            vcamSink_(frame, kVcamWidth, kVcamHeight);
          }
        }
        if (windowFrames == 0) {
          windowFirstSequence = next->sequence;
          windowStart = std::chrono::steady_clock::now();
        }
        ++windowFrames;
        gpuSum += next->gpuMs;
        gpuMax = std::max(gpuMax, next->gpuMs);
        copySum += copyMs;
        copyMax = std::max(copyMax, copyMs);
        if (windowFrames == kVcamLogEveryFrames) {
          ::corevideo::core::nativeVerboseLogf(
              "[virtualcam] mac gpu tap gpu %.3f ms copy %.3f ms skipped %llu (600 frames) max gpu %.3f ms copy %.3f ms seq %lld-%lld span %.1f ms\n",
              gpuSum / windowFrames, copySum / windowFrames,
              static_cast<unsigned long long>(shared->skipped.load(std::memory_order_acquire)), gpuMax, copyMax,
              static_cast<long long>(windowFirstSequence), static_cast<long long>(next->sequence),
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - windowStart).count());
          windowFrames = 0;
          gpuSum = gpuMax = copySum = copyMax = 0;
        }
      }
    });
  }

  void stopVcamTap() {
    if (vcamPrepThread_.joinable()) {
      vcamPrepThread_.join();
    }
    {
      std::lock_guard<std::mutex> lock(vcamShared_->mutex);
      vcamShared_->stop = true;
    }
    vcamShared_->cv.notify_all();
    if (vcamThread_.joinable()) {
      vcamThread_.join();
    }
  }
#endif  // COREVIDEO_WITH_MAC_VIRTUALCAM

  void readTargetBgra() {
    readbackBgra_.resize(static_cast<size_t>(programTarget().width) * static_cast<size_t>(programTarget().height) * 4u);
    [programTarget().texture getBytes:readbackBgra_.data()
                   bytesPerRow:static_cast<NSUInteger>(programTarget().width) * 4
                    fromRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(programTarget().width),
                                               static_cast<NSUInteger>(programTarget().height))
                   mipmapLevel:0];
  }

  // Shared pass body: clear + resolve + draw every layer into the target.
  // Callers set targetWidth_/targetHeight_ (the draw helpers' canvas dims)
  // BEFORE calling and restore them afterwards for secondary passes.
  // deferCommit (buffered Program pass only): the command buffer is returned
  // UNCOMMITTED, with the GPU-timing handler added, and takes no in-flight
  // slot: slot availability is its back-pressure (spec 6.4). The caller
  // commits it once the frame is built. Otherwise returns nil (committed).
  // monitor (Stage 2 Task 4, buffered monitor passes only): encode on the
  // monitor queue, take no blocking in-flight wait (the caller already holds one
  // of its kind's kMetalMonitorInflightPerKind slots, released by the completion
  // handler), never wait for completion, and stamp the target's completed frame
  // number on completion.
  struct PreviewGpuCompletion {
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    std::atomic<bool> succeeded{false};
    std::shared_ptr<std::atomic<std::uint64_t>> epoch;
    std::uint64_t submittedEpoch = 0;

    bool current() const {
      return epoch->load(std::memory_order_acquire) == submittedEpoch;
    }
  };

  struct MonitorEncode {
    id<MTLCommandQueue> queue = nil;
    dispatch_semaphore_t acquired = nullptr;
    std::shared_ptr<std::atomic<int64_t>> completedFrame;
    int64_t frameNumber = 0;
    std::shared_ptr<PreviewGpuCompletion> previewCompletion;
  };
  id<MTLCommandBuffer> renderPassInto(PassTarget& target,
                                      const CompositorRenderPlan& deterministicPlan,
                                      const std::vector<VideoFrame>& frames,
                                      bool waitForCompletion,
                                      bool deferCommit = false,
                                      const MonitorEncode* monitor = nullptr) {
    id<MTLCommandBuffer> deferred = nil;
    // Task 9 instrumentation: upload / inflight-wait / gpu-wait / encode for
    // this pass, charged to the render thread's installed tick. Off that
    // thread (tests, command lane) no clock is read.
    const bool timed = core::RenderTickPhases::recordingMonitorDetail();
    const auto passStart = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    passUploadNs_ = 0;
    std::int64_t inflightWaitNs = 0;
    std::int64_t gpuWaitNs = 0;
    const MonitorPass passKind = currentPass_;
    // Stage 2 Task 5: a monitor read begun by this pass (drawPgmBufferCell) is
    // ended exactly once: by the completion handler that claims it below, or
    // here if the pass exits before that (a throw).
    struct EndUnclaimedMonitorRead {
      std::optional<compositor::MetalProgramBuffer::MonitorImage>& read;
      ~EndUnclaimedMonitorRead() {
        if (read) compositor::MetalProgramBuffer::endMonitorRead(*read);
        read.reset();
      }
    } endUnclaimedMonitorRead{pendingMonitorRead_};
    pendingMonitorRead_.reset();
    // Review round 1 (R-B3): the buffered fallback pass takes its in-flight
    // slot BEFORE encoding, without waiting. None free: nothing is encoded (so
    // no source-ring fence names a command buffer that never commits), the
    // pass is counted by reason, and render() marks the frame. The slot it
    // would have produced is decided by the schedule like any other miss.
    const bool nonBlockingInflight =
        programFallbackNonBlocking_ && passKind == MonitorPass::Program && !deferCommit && !monitor;
    if (nonBlockingInflight && dispatch_semaphore_wait(inflight_, DISPATCH_TIME_NOW) != 0) {
      programPassSkipped_ = true;
      renderPassesSkippedNoInflight_[static_cast<std::size_t>(programFallbackReason_)].fetch_add(
          1, std::memory_order_relaxed);
      return nil;
    }
    @autoreleasepool {
      id<MTLCommandBuffer> commandBuffer = [(monitor ? monitor->queue : queue_) commandBuffer];
      if (monitor && !commandBuffer) {
        dispatch_semaphore_signal(monitor->acquired);
        if (monitor->previewCompletion) dispatch_semaphore_signal(monitor->previewCompletion->ready);
        return nil;
      }
      if (monitor && monitorPassHolds_->armed.load(std::memory_order_relaxed)) {
        // Test seam only (armMonitorPassHoldsForTest): no lock in the product.
        id<MTLSharedEvent> hold = nil;
        {
          std::lock_guard<std::mutex> guard(monitorPassHolds_->mutex);
          if (monitorPassHolds_->armed.load(std::memory_order_relaxed)) {
            hold = [device_ newSharedEvent];
            monitorPassHolds_->events.push_back(hold);
          }
        }
        if (hold) [commandBuffer encodeWaitForEvent:hold value:1];
      }
      // Leases every zero-copy surface this pass samples until the GPU is done.
      if (pixelBufferTextures_) pixelBufferTextures_->beginPass(commandBuffer);
      MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = target.texture;
      pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      pass.colorAttachments[0].clearColor = MTLClearColorMake(0.047, 0.067, 0.094, 1.0);
      id<MTLRenderCommandEncoder> encoder = [commandBuffer renderCommandEncoderWithDescriptor:pass];
      graphicsSourceDrawCount_ = 0;  // the bound-source record is per pass
      // P9 glass splits the pass (drawBackdrops): it needs the command buffer
      // and the target, and may hand back a fresh encoder.
      passCommandBuffer_ = commandBuffer;
      passTarget_ = target.texture;
      const auto layers = resolveLayers(deterministicPlan, frames);
      for (const auto& layer : layers) {
        drawLayer(encoder, layer, deterministicPlan);
      }
      // QA only (COREVIDEO_QA_PROGRAM_COUNTER=1, latched at creation): the
      // Program pass alone, after the last layer, so it can never reach a
      // monitor surface and never changes a pass when the switch is off.
      if (qaCounter_ && passKind == MonitorPass::Program) drawDeliveryCounter(encoder);
      passCommandBuffer_ = nil;
      passTarget_ = nil;
      [encoder endEncoding];
      // Bounded in-flight pacing (classic triple buffering): the light 60fps
      // display tick must not CPU-block (a ~26ms wait held coreMutex at ~99%
      // duty and starved every RPC request), but committing with NO pacing
      // floods the queue unboundedly and a later readback wait queues behind
      // thousands of buffers (observed: first request answered, all later
      // ones starved). Acquire one of 3 in-flight slots before commit; the
      // completion handler releases it.
      const auto inflightStart = timed ? std::chrono::steady_clock::now() : passStart;
      if (!deferCommit && !monitor && !nonBlockingInflight) {
        renderThreadGpuWaits_.fetch_add(1, std::memory_order_relaxed);
        dispatch_semaphore_wait(inflight_, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC));
      }
      if (timed) inflightWaitNs = nanosSince(inflightStart);
      dispatch_semaphore_t inflight = monitor ? monitor->acquired : (deferCommit ? nullptr : inflight_);
      std::shared_ptr<std::atomic<int64_t>> completedFrame = monitor ? monitor->completedFrame : nullptr;
      const int64_t encodedFrame = monitor ? monitor->frameNumber : 0;
      std::shared_ptr<std::atomic<uint64_t>> monitorCompletions =
          passKind == MonitorPass::Program ? nullptr : monitorPassesCompleted_;
      // Claimed by the handler: the read ends when the GPU is done with the slot.
      const std::optional<compositor::MetalProgramBuffer::MonitorImage> monitorRead = std::move(pendingMonitorRead_);
      pendingMonitorRead_.reset();
      // GPU truth for the Program and multiview buffers (Task 9): the GPU's
      // own start/end stamps, summed for the [render] stages window average.
      std::shared_ptr<GpuPassTimes> gpuTimes =
          (passKind == MonitorPass::Program || passKind == MonitorPass::Multiview) ? gpuPassTimes_ : nullptr;
      const bool multiviewPass = passKind == MonitorPass::Multiview;
      const auto previewCompletion = monitor ? monitor->previewCompletion : nullptr;
      [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        if (monitorRead) compositor::MetalProgramBuffer::endMonitorRead(*monitorRead);  // Task 5: the slot is free to swap
        if (completedFrame) completedFrame->store(encodedFrame, std::memory_order_release);  // G2: identity on completion
        if (monitorCompletions) monitorCompletions->fetch_add(1, std::memory_order_release);
        if (inflight) dispatch_semaphore_signal(inflight);
        if (previewCompletion) {
          previewCompletion->succeeded.store(completed.status == MTLCommandBufferStatusCompleted,
                                            std::memory_order_release);
          dispatch_semaphore_signal(previewCompletion->ready);
        }
        if (gpuTimes) {
          const double seconds = completed.GPUEndTime - completed.GPUStartTime;
          const auto ns = seconds > 0 ? static_cast<uint64_t>(seconds * 1e9) : 0;
          (multiviewPass ? gpuTimes->multiviewNs : gpuTimes->programNs).fetch_add(ns, std::memory_order_relaxed);
          (multiviewPass ? gpuTimes->multiviewBuffers : gpuTimes->programBuffers)
              .fetch_add(1, std::memory_order_relaxed);
        }
      }];
      if (deferCommit) {
        deferred = commandBuffer;
      } else {
        [commandBuffer commit];
      }
      // Block fully only when the caller needs completed pixels (CPU
      // readbacks / secondary-surface consumers).
      if (waitForCompletion && !deferCommit && !monitor) {
        const auto gpuWaitStart = timed ? std::chrono::steady_clock::now() : passStart;
        renderThreadGpuWaits_.fetch_add(1, std::memory_order_relaxed);
        [commandBuffer waitUntilCompleted];
        if (timed) gpuWaitNs = nanosSince(gpuWaitStart);
      }
    }
    if (timed) {
      using Detail = core::RenderTickPhases::MonitorDetail;
      const auto totalNs = nanosSince(passStart);
      core::RenderTickPhases::addMonitorDetailCurrent(Detail::Upload, passUploadNs_, passKind);
      core::RenderTickPhases::addMonitorDetailCurrent(Detail::InflightWait, inflightWaitNs, passKind);
      core::RenderTickPhases::addMonitorDetailCurrent(Detail::GpuWait, gpuWaitNs, passKind);
      core::RenderTickPhases::addMonitorDetailCurrent(
          Detail::Encode, totalNs - passUploadNs_ - inflightWaitNs - gpuWaitNs, passKind);
    }
    return deferred;
  }

  static std::int64_t nanosSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
  }

  // Stage 2 Task 4: what a buffered monitor pass publishes for its target. The
  // surface id is stable; frameNumber is the frame of the LAST pass that
  // COMPLETED on it (G2), stored by that pass's completion handler.
  // Review round 1 (finding 5): the completed frame belongs to ONE surface: a
  // target resize (a new IOSurface) starts a new counter, so a pass that
  // completed on the old surface never lends its frame number to the new one,
  // which reads 0 until its own first pass completes.
  struct MonitorSurface {
    std::shared_ptr<std::atomic<int64_t>> completedFrame = std::make_shared<std::atomic<int64_t>>(0);
    uint64_t completedAllocation = 0;  // render thread: the target allocation completedFrame counts for
    ProgramFrameSharedTexture published;  // render thread: the last surface returned
  };
  MonitorSurface& monitorSurfaceFor(MonitorPass pass) {
    return pass == MonitorPass::Multiview ? multiviewSurface_ : pass == MonitorPass::Preview ? previewSurface_ : sheetSurface_;
  }

  struct PreviewJob {
    CompositorRenderPlan plan;
    std::vector<VideoFrame> frames;
    std::uint64_t epoch = 0;
    int64_t frameNumber = 0;
  };

  struct PreviewPublication {
    ProgramFrameSharedTexture info;
    id<MTLTexture> texture = nil;
    std::uint64_t epoch = 0;
  };

  struct PreviewMailbox {
    // Capture only this mailbox and the private renderer in the worker. A
    // quarantined worker may outlive the publishing compositor.
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable exited;
    std::atomic<bool> stopping{false};
    bool workerExited = false;  // under mutex, after private renderer destruction
    std::shared_ptr<std::atomic<std::uint64_t>> epoch = std::make_shared<std::atomic<std::uint64_t>>(0);
    std::optional<PreviewJob> pending;
    std::optional<PreviewPublication> completed;
    std::atomic<std::uint64_t> skipped{0};
    std::atomic<std::uint64_t> submissions{0};
    std::atomic<std::uint64_t> publications{0};
  };

  void startPreviewWorker() {
    if (previewWorker_.joinable() || !monitorQueue_) return;
    try {
      // Own all mutable render state. Only immutable pipelines and the monitor
      // command queue are shared; cross-queue Program resources never enter this context.
      auto renderer = std::make_unique<MetalCompositor>(/*previewOnly=*/true);
      renderer->device_ = device_;
      renderer->monitorQueue_ = monitorQueue_;
      renderer->solidPipeline_ = solidPipeline_;
      renderer->texturedPipeline_ = texturedPipeline_;
      renderer->i420Pipeline_ = i420Pipeline_;
      renderer->overlayPipeline_ = overlayPipeline_;
      renderer->sampler_ = sampler_;
      renderer->tilesEffectsAvailable_ = tilesEffectsAvailable_;
      renderer->pixelBufferTextures_ = std::make_unique<compositor::MetalPixelBufferTextures>(device_);
      renderer->monitorPassHolds_ = monitorPassHolds_;
      renderer->monitorPassesCompleted_ = monitorPassesCompleted_;
      renderer->monitorsUnwaited_ = true;
      std::string error;
      if (!renderer->monitorBackdropBlur_.initialize(device_, error))
        ::corevideo::core::nativeLogf("[backdrop] Preview glass pass unavailable: %s\n", error.c_str());
      renderer->pipelineReady_.store(true, std::memory_order_release);
      previewWorker_ = std::thread([mailbox = previewMailbox_, renderer = std::move(renderer)]() mutable {
        @autoreleasepool {
          try {
            runPreviewWorker(*mailbox, *renderer);
          } catch (const std::exception& error) {
            if (!mailbox->stopping.load(std::memory_order_acquire))
              ::corevideo::core::nativeLogf("[compositor] Preview worker failed: %s\n", error.what());
          }
          renderer.reset();
          // Release payloads outside the mailbox lock before reporting exit.
          std::optional<PreviewJob> pending;
          std::optional<PreviewPublication> completed;
          {
            std::lock_guard<std::mutex> lock(mailbox->mutex);
            mailbox->stopping.store(true, std::memory_order_release);
            pending.swap(mailbox->pending);
            completed.swap(mailbox->completed);
          }
        }
        {
          std::lock_guard<std::mutex> lock(mailbox->mutex);
          mailbox->workerExited = true;
        }
        mailbox->exited.notify_one();
      });
    } catch (const std::exception& error) {
      ::corevideo::core::nativeLogf("[compositor] Preview worker unavailable: %s\n", error.what());
    }
  }

  void stopPreviewWorker() {
    if (!previewWorker_.joinable()) return;
    auto& mailbox = *previewMailbox_;
    {
      std::lock_guard<std::mutex> lock(mailbox.mutex);
      mailbox.stopping.store(true, std::memory_order_release);
      mailbox.epoch->fetch_add(1, std::memory_order_release);
    }
    mailbox.wake.notify_one();
    // A waiting worker checks every 5 ms; 100 ms gives it several frame periods
    // to unwind ordinary work. A wedged optional encode/cache must not hold quit.
    constexpr auto kPreviewShutdownWait = std::chrono::milliseconds(100);
    bool exited = false;
    {
      std::unique_lock<std::mutex> lock(mailbox.mutex);
      exited = mailbox.exited.wait_for(lock, kPreviewShutdownWait, [&] { return mailbox.workerExited; });
    }
    if (exited) previewWorker_.join();
    else {
      previewWorker_.detach();
      ::corevideo::core::nativeLogf("[compositor] Preview worker quarantined at shutdown\n");
    }
  }

  ProgramFrameSharedTexture submitPreview(const CompositorRenderPlan& plan, const std::vector<VideoFrame>& frames) {
    auto& mailbox = *previewMailbox_;
    if (!previewBuffered_ || previewBufferGeneration_ != bufferGeneration_ ||
        previewWidth_ != plan.width || previewHeight_ != plan.height || previewScene_ != plan.sceneId) {
      previewBuffered_ = true;
      previewBufferGeneration_ = bufferGeneration_;
      previewWidth_ = plan.width;
      previewHeight_ = plan.height;
      previewScene_ = plan.sceneId;
      mailbox.epoch->fetch_add(1, std::memory_order_release);
    }
    const auto epoch = mailbox.epoch->load(std::memory_order_relaxed);
    auto& skipped = monitorPassesSkipped_[monitorKindIndex(MonitorPass::Preview)];
    if (!previewWorker_.joinable() || mailbox.stopping.load(std::memory_order_acquire)) {
      skipped.fetch_add(1, std::memory_order_relaxed);
      return previewPublished_.info;
    }
    std::optional<PreviewPublication> previous;
    std::optional<PreviewJob> previousPending;
    {
      std::unique_lock<std::mutex> lock(mailbox.mutex, std::try_to_lock);
      if (!lock.owns_lock() || mailbox.stopping.load(std::memory_order_acquire)) {
        skipped.fetch_add(1, std::memory_order_relaxed);
        return previewPublished_.info;
      }
      if (mailbox.completed) {
        previous.swap(mailbox.completed);
        if (previous->epoch == epoch) std::swap(previewPublished_, *previous);
      }
      previousPending.swap(mailbox.pending);
      if (previousPending) skipped.fetch_add(1, std::memory_order_relaxed);
      auto& job = mailbox.pending.emplace(PreviewJob{plan, {}, epoch, frameNumber_});
      job.frames.reserve(frames.size());
      // CPU buffers and Mac decoder CVPixelBuffers have immutable, retained backing.
      // Optional Preview work never holds a prepared Program view or capture timeline.
      for (const auto& source : frames) {
        if (!monitorPlanNeedsFrame(plan, source)) continue;
        auto& frame = job.frames.emplace_back(source);
        frame.preparedGpu.reset();
        frame.capturePresentation.reset();
        frame.readyCapture.reset();
        frame.monitorGpuPixels.reset();
        if (frame.gpuPixels && frame.gpuPixels->backend != GpuVideoFrame::Backend::AppleIOSurfaceBgra)
          frame.gpuPixels.reset();
      }
    }
    mailbox.wake.notify_one();
    return previewPublished_.info;
  }

  static void runPreviewWorker(PreviewMailbox& mailbox, MetalCompositor& renderer) {
    std::uint64_t renderedEpoch = 0;
    for (;;) {
      std::optional<PreviewJob> job;
      {
        std::unique_lock<std::mutex> lock(mailbox.mutex);
        mailbox.wake.wait(lock, [&mailbox] { return mailbox.stopping.load() || mailbox.pending.has_value(); });
        if (mailbox.stopping.load()) return;
        job.swap(mailbox.pending);
      }
      @autoreleasepool {
        auto completed = std::make_shared<PreviewGpuCompletion>();
        completed->epoch = mailbox.epoch;
        completed->submittedEpoch = job->epoch;
        if (!completed->current()) {
          mailbox.skipped.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        if (renderedEpoch != job->epoch) {
          // A new epoch has its own surface and source cache, even at the same dimensions.
          renderer.preview_.release();
          renderer.sourceTextures_.clear();
          renderedEpoch = job->epoch;
        }
        renderer.frameNumber_ = job->frameNumber;
        renderer.retainedOverlayRasters_.prune(static_cast<std::uint64_t>(renderer.frameNumber_));
        auto surface = renderer.renderSecondaryPass(renderer.preview_, job->plan, job->frames,
                                                     false, MonitorPass::Preview, completed);
        if (surface.iosurfaceId == 0) {
          mailbox.skipped.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        mailbox.submissions.fetch_add(1, std::memory_order_release);
        // The worker owns at most one GPU submission. Shutdown can break the wait;
        // Metal and the completion handler own all of the outstanding GPU resources.
        while (dispatch_semaphore_wait(completed->ready, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_MSEC)) != 0) {
          if (mailbox.stopping.load(std::memory_order_acquire)) return;
        }
        for (auto it = renderer.sourceTextures_.begin(); it != renderer.sourceTextures_.end();) {
          it = (renderer.frameNumber_ - it->second.lastUsedFrame > 300 || it->second.zeroCopy)
                   ? renderer.sourceTextures_.erase(it)
                   : std::next(it);
        }
        if (!completed->succeeded.load(std::memory_order_acquire) || !completed->current()) {
          mailbox.skipped.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
        surface.frameNumber = job->frameNumber;
        std::optional<PreviewPublication> oldPublication;
        {
          std::lock_guard<std::mutex> lock(mailbox.mutex);
          if (mailbox.stopping.load(std::memory_order_acquire) || !completed->current()) continue;
          oldPublication.swap(mailbox.completed);
          mailbox.completed.emplace(PreviewPublication{surface, renderer.preview_.texture, job->epoch});
          mailbox.publications.fetch_add(1, std::memory_order_release);
        }
      }
    }
  }

  ProgramFrameSharedTexture renderSecondaryPass(PassTarget& target,
                                                const CompositorRenderPlan& renderPlan,
                                                const std::vector<VideoFrame>& frames,
                                                bool waitForCompletion,
                                                MonitorPass pass,
                                                std::shared_ptr<PreviewGpuCompletion> previewCompletion = {}) {
    // The monitor fault seam (test-only, inert in a shipped build: see
    // compositor/CompositorFaultInjection.h), D3D11 parity. Gate on or off.
    if (pass != MonitorPass::Sheet && compositor::monitorRenderStallArmed()) {
      compositor::invokeMonitorRenderStall(pass == MonitorPass::Multiview ? compositor::MonitorPass::Multiview
                                                                          : compositor::MonitorPass::Preview);
    }
    ProgramFrameSharedTexture out;
    if (previewCompletion && !previewCompletion->current()) return out;
    if (!ensurePipeline()) {
      return out;
    }
    // Buffered (Stage 2 Task 4): bounded and never waited. With no in-flight
    // slot free the pass is SKIPPED: nothing is encoded, it is counted, and the
    // target's last surface is republished (the shell keeps sampling it).
    // Review round 1 (R-B4): each pass KIND has its own in-flight slot and its
    // own skip counter, so a slow monitor can only skip itself (multiview,
    // which MediaCore calls first, can no longer take preview's slot).
    const bool unwaited = monitorsUnwaited_ && monitorQueue_ != nil;
    MonitorSurface& surface = monitorSurfaceFor(pass);
    const auto kind = static_cast<std::size_t>(monitorKindIndex(pass));
    dispatch_semaphore_t kindInflight = monitorInflight_[kind];
    if (unwaited && dispatch_semaphore_wait(kindInflight, DISPATCH_TIME_NOW) != 0) {
      monitorPassesSkipped_[kind].fetch_add(1, std::memory_order_relaxed);
      // The last surface this target published, with its last COMPLETED frame;
      // none (all zero) before its first encoded pass, never an id-0 surface
      // carrying a frame number.
      if (surface.published.iosurfaceId == 0) return out;
      out = surface.published;
      out.frameNumber = surface.completedFrame->load(std::memory_order_acquire);
      return out;
    }
    // From here an unwaited pass holds one in-flight slot: every early return
    // gives it back; an encoded pass gives it back from its completion handler.
    const auto deterministicPlan = sortCompositorRenderPlan(renderPlan);
    if (deterministicPlan.width <= 0 || deterministicPlan.height <= 0 ||
        !ensureTarget(target, deterministicPlan.width, deterministicPlan.height)) {
      if (unwaited) dispatch_semaphore_signal(kindInflight);
      return out;
    }
    const int savedWidth = targetWidth_;
    const int savedHeight = targetHeight_;
    targetWidth_ = target.width;
    targetHeight_ = target.height;
    // Monitor passes share the raster (and its cache) but report nothing.
    overlayRaster_.beginFrame();
    currentPass_ = pass;
    if (unwaited && surface.completedAllocation != target.allocation) {
      // A new surface (first pass, or the target was resized): a fresh counter.
      // Allocates only when the target itself was just reallocated.
      surface.completedFrame = std::make_shared<std::atomic<int64_t>>(0);
      surface.completedAllocation = target.allocation;
    }
    pgmCellDrawnThisPass_ = false;
    if (unwaited) {
      const MonitorEncode monitor{monitorQueue_, kindInflight, surface.completedFrame, frameNumber_, previewCompletion};
      if (previewCompletion && monitorBackdropBlur_.ready()) {
        monitorBackdropBlur_.reserve(device_, target.width, target.height);
      }
      struct OnMonitorQueue {  // reset however the pass exits, a throw included
        bool& flag;
        explicit OnMonitorQueue(bool& f) : flag(f) { flag = true; }
        ~OnMonitorQueue() { flag = false; }
      } onMonitorQueue{encodingOnMonitorQueue_};
      renderPassInto(target, deterministicPlan, frames, /*waitForCompletion=*/false, /*deferCommit=*/false, &monitor);
    } else {
      renderPassInto(target, deterministicPlan, frames, waitForCompletion);
    }
    currentPass_ = MonitorPass::Program;
    overlayRaster_.beginFrame();
    targetWidth_ = savedWidth;
    targetHeight_ = savedHeight;
    out.iosurfaceId = target.iosurfaceId;
    out.width = target.width;
    out.height = target.height;
    out.frameNumber = unwaited ? surface.completedFrame->load(std::memory_order_acquire) : frameNumber_;
    surface.published = out;
    // R-B5: the PGM cell's picture age, as of the multiview pass that last drew
    // (absent when that pass drew no picture).
    if (pass == MonitorPass::Multiview) pgmCellAgeMeasured_.store(pgmCellDrawnThisPass_, std::memory_order_relaxed);
    return out;
  }

  // ── layer resolution (mirrors D3D11CompositorAdapter::resolveLayers) ───────

  static const VideoFrame* frameForParticipant(const std::vector<VideoFrame>& frames,
                                               const std::string& participantId) {
    for (const auto& frame : frames) {
      if (frame.participantId == participantId && frameHasContent(frame)) {
        return &frame;
      }
    }
    return nullptr;
  }

  void warnUnmatchedCaptureLayer(const std::string& sourceKey,
                                 const std::vector<VideoFrame>& frames) const {
    const bool warnable = sourceKey.rfind("capture:", 0) == 0 || sourceKey.rfind("media:", 0) == 0;
    if (!warnable) {
      return;
    }
    const int64_t nowMs = static_cast<int64_t>([NSDate date].timeIntervalSince1970 * 1000.0);
    auto& last = unmatchedLayerWarnings_[sourceKey];
    if (nowMs - last < 5000) {
      return;
    }
    last = nowMs;
    std::string available;
    for (const auto& frame : frames) {
      if (!available.empty()) {
        available += ", ";
      }
      available += frame.participantId;
    }
    ::corevideo::core::nativeLogf("[compositor] layer %s has NO matching frame (available: %s)\n",
                 sourceKey.c_str(), available.c_str());
  }

  std::vector<ResolvedLayer> resolveLayers(const CompositorRenderPlan& renderPlan,
                                           const std::vector<VideoFrame>& frames) const {
    std::vector<ResolvedLayer> layers;
    if (!renderPlan.layers.empty()) {
      layers.reserve(renderPlan.layers.size());
      int videoIndex = 0;
      const int videoLayerCount = static_cast<int>(std::count_if(
          renderPlan.layers.begin(), renderPlan.layers.end(),
          [](const CompositorRenderPlanLayer& layer) { return !compositorLayerIsOverlay(layer); }));
      for (auto planLayer : renderPlan.layers) {
        ResolvedLayer layer;
        layer.plan = std::move(planLayer);
        if (layer.plan.rect.width <= 0.f || layer.plan.rect.height <= 0.f) {
          if (compositorLayerIsOverlay(layer.plan)) {
            const auto layout = compositorLayerIsLowerThird(layer.plan) ? compositor::lowerThirdOverlay()
                                                                        : compositor::topRightOverlay();
            layer.plan.rect = {layout.x, layout.y, layout.width, layout.height};
          } else {
            const auto layout = compositor::gridCell((std::max)(1, videoLayerCount), videoIndex);
            layer.plan.rect = {layout.x, layout.y, layout.width, layout.height};
            ++videoIndex;
          }
        }
        if (compositorLayerIsOverlay(layer.plan)) {
          layer.color = 0xff2a3548;
        } else if (!layer.plan.participantId.empty()) {
          // bus health on air (#535 slice 4a): the ONE resolution rule, not a
          // per-kind placeholder. See CompositorLayout.h slateColorFor/blackOnStalled.
          layer.color = compositor::slateColorFor(layer.plan.sourceHealth);
          layer.frame = frameForParticipant(frames, layer.plan.participantId);
          if (layer.frame == nullptr) {
            warnUnmatchedCaptureLayer(layer.plan.participantId, frames);
          }
        } else if (!layer.plan.mediaAssetId.empty()) {
          layer.color = compositor::slateColorFor(layer.plan.sourceHealth);
          const std::string frameSourceId =
              layer.plan.sourceId.empty() ? "media:" + layer.plan.mediaAssetId : layer.plan.sourceId;
          layer.frame = frameForParticipant(frames, frameSourceId);
          if (layer.frame == nullptr) {
            warnUnmatchedCaptureLayer(frameSourceId, frames);
          }
        }
        // hasFillColor: a DELIBERATELY SOURCELESS solid layer — the Tiles wall
        // background (`tiles-bg:<layerId>`) and fade-to-black
        // (ProgramBlackout::append). Mirrors the D3D11 resolveLayers branch and
        // ProgramFramePreview.cpp: never resolves to a frame; paints the parsed
        // fillColor instead of the default mid-grey ResolvedLayer::color. The
        // former KNOWN GAP (Mac FTB faded to 0x44 grey) is closed; proven by
        // MetalCompositor.FadeToBlackProducesBlackPixelsAndRestoresHeldVideo and
        // MetalCompositor.SourcelessFillColorLayerPaintsItsParsedColour.
        else if (layer.plan.hasFillColor) {
          layer.color = compositor::parseHexColorRgba(layer.plan.fillColor, 0xff808080u);
        } else if (videoIndex > 0 && videoIndex - 1 < static_cast<int>(frames.size())) {
          // Legacy positional fallback (a layer with no participantId/mediaAssetId
          // at all, matched by index) — I-4: pink is retired for every kind, so
          // this resolves by the same one rule as every other layer.
          const auto& fallbackFrame = frames[static_cast<size_t>(videoIndex - 1)];
          layer.color = compositor::slateColorFor(layer.plan.sourceHealth);
          if (frameHasContent(fallbackFrame)) {
            layer.frame = &fallbackFrame;
          }
        }

        // Content frame present but the source is stalled and the operator's
        // per-source policy is "black": draw solid black, frame ignored. Must
        // run after the frame resolution above and before drawLayer, which
        // branches solid-vs-textured on layer.frame — mirrors the D3D11/CPU
        // preview rule exactly.
        if (!compositorLayerIsOverlay(layer.plan) && compositor::suppressFrameFor(layer.plan.sourceHealth)) {
          layer.frame = nullptr;
          layer.color = compositor::kFailedSlateRgba;
        } else if (!compositorLayerIsOverlay(layer.plan) && layer.frame != nullptr && frameHasContent(*layer.frame) &&
            compositor::blackOnStalled(layer.plan.sourceHealth, layer.plan.dropoutPolicy)) {
          layer.frame = nullptr;
          layer.color = compositor::kDropoutBlackRgba;
        }
        layers.push_back(std::move(layer));
      }
      return layers;
    }

    layers.reserve(frames.size());
    const int count = static_cast<int>(frames.size());
    for (int index = 0; index < count; ++index) {
      ResolvedLayer layer;
      layer.plan.layerId = "fallback:" + std::to_string(index);
      layer.plan.kind = "participant-video";
      layer.plan.participantId = frames[static_cast<size_t>(index)].participantId;
      layer.plan.sourceId = "zoom:" + layer.plan.participantId;
      layer.plan.order = index;
      const auto layout = compositor::gridCell((std::max)(1, count), index);
      layer.plan.rect = {layout.x, layout.y, layout.width, layout.height};
      // bus health on air (#535 slice 4a), I-4: this is the empty-render-plan
      // improvised grid fallback (no CompositorRenderPlanLayer at all, so no
      // sourceHealth to read) — pink is retired for every kind, so this
      // resolves to the warming slate like every other frameless layer.
      layer.color = compositor::kWarmingSlateRgba;
      if (frameHasContent(frames[static_cast<size_t>(index)])) {
        layer.frame = &frames[static_cast<size_t>(index)];
      }
      layers.push_back(std::move(layer));
    }
    return layers;
  }

  // ── draw helpers (mirrors the D3D11 viewport/scissor/constants flow) ───────

  void setViewportFromRect(id<MTLRenderCommandEncoder> encoder, const compositor::LayerRect& rect) {
    MTLViewport viewport{};
    viewport.originX = rect.x * static_cast<double>(targetWidth_);
    viewport.originY = rect.y * static_cast<double>(targetHeight_);
    viewport.width = std::max(0.f, rect.width) * static_cast<double>(targetWidth_);
    viewport.height = std::max(0.f, rect.height) * static_cast<double>(targetHeight_);
    viewport.znear = 0.0;
    viewport.zfar = 1.0;
    [encoder setViewport:viewport];
  }

  void setScissorFromRect(id<MTLRenderCommandEncoder> encoder, const compositor::LayerRect& rect) {
    const long left = std::clamp<long>(
        static_cast<long>(std::floor(rect.x * static_cast<float>(targetWidth_))), 0, targetWidth_);
    const long top = std::clamp<long>(
        static_cast<long>(std::floor(rect.y * static_cast<float>(targetHeight_))), 0, targetHeight_);
    const long right = std::clamp<long>(
        static_cast<long>(std::ceil((rect.x + rect.width) * static_cast<float>(targetWidth_))), 0,
        targetWidth_);
    const long bottom = std::clamp<long>(
        static_cast<long>(std::ceil((rect.y + rect.height) * static_cast<float>(targetHeight_))), 0,
        targetHeight_);
    MTLScissorRect scissor{};
    scissor.x = static_cast<NSUInteger>(left);
    scissor.y = static_cast<NSUInteger>(top);
    scissor.width = static_cast<NSUInteger>(std::max(0L, right - left));
    scissor.height = static_cast<NSUInteger>(std::max(0L, bottom - top));
    [encoder setScissorRect:scissor];
  }

  void resetScissor(id<MTLRenderCommandEncoder> encoder) {
    MTLScissorRect scissor{0, 0, static_cast<NSUInteger>(targetWidth_),
                           static_cast<NSUInteger>(targetHeight_)};
    [encoder setScissorRect:scissor];
  }

  void setLayerConstants(id<MTLRenderCommandEncoder> encoder,
                         const ResolvedLayer& layer,
                         const CompositorRenderPlan& renderPlan,
                         uint32_t colorArgb,
                         float alpha,
                         float uvScaleX,
                         float uvScaleY,
                         float uvOffsetX,
                         float uvOffsetY,
                         const float* revealEdge = nullptr) {
    LayerShaderConstants constants{};
    constants.color[0] = static_cast<float>((colorArgb >> 16) & 0xff) / 255.f;
    constants.color[1] = static_cast<float>((colorArgb >> 8) & 0xff) / 255.f;
    constants.color[2] = static_cast<float>(colorArgb & 0xff) / 255.f;
    constants.color[3] = alpha;
    const auto grade = layer.plan.hasColorGrade ? layer.plan.colorGrade : renderPlan.colorGrade;
    applyColorGradeParams(&constants, grade);
    const auto advanced = advancedGradeConstants(grade);
    [encoder setFragmentBytes:&advanced length:sizeof(advanced) atIndex:1];
    [encoder setFragmentTexture:gradeCurveTexture(grade) atIndex:3];
    for (size_t i=0;i<8;++i) [encoder setFragmentTexture:gradeCubeTexture(grade,i) atIndex:4+i];
    constants.uvScale[0] = uvScaleX;
    constants.uvScale[1] = uvScaleY;
    constants.uvOffset[0] = uvOffsetX;
    constants.uvOffset[1] = uvOffsetY;
    // Chroma key is per-layer only — there is deliberately no render-plan-wide
    // fallback, because keying every layer including backgrounds and overlays
    // is never what an operator means.
    if (layer.plan.hasChromaKey) {
      const auto& key = layer.plan.chromaKey;
      constants.chromaKeyColor[0] = key.keyR;
      constants.chromaKeyColor[1] = key.keyG;
      constants.chromaKeyColor[2] = key.keyB;
      constants.chromaKeyColor[3] = 1.f;  // enable
      constants.chromaKeyParams[0] = key.similarity;
      constants.chromaKeyParams[1] = key.smoothness;
      constants.chromaKeyParams[2] = key.spill;
    }
    applyYuvParams(&constants, yuvShaderParamsForFrame(layer.frame));
    if (tilesEffectsAvailable_) applyTilesDecoration(constants, layer.plan, targetWidth_, targetHeight_);
    if (revealEdge) std::memcpy(constants.revealEdge, revealEdge, sizeof(constants.revealEdge));
    [encoder setFragmentBytes:&constants length:sizeof(constants) atIndex:0];
  }

  // QA Program counter (port of D3D11CompositorAdapter::drawDeliveryCounter).
  // Identity is programTick_ (the render loop's slot), not frameNumber_ (the
  // render count): a slot the render loop skipped leaves a gap in the tick an
  // output decodes, where a render count would hide it (G13). Rows [0, 32) are
  // white for a set bit; the bottom 32 rows carry the complement. Opaque solid
  // rects through the existing solid pipeline, scissored per cell; the plan and
  // layer are members default-constructed once, so no colour grade applies and
  // nothing is allocated per frame.
  void drawDeliveryCounter(id<MTLRenderCommandEncoder> encoder) {
    const int cellWidth = (targetWidth_ / modules::kDeliveryCounterCells) & ~1;
    if (cellWidth < 4 || targetHeight_ < 64) return;
    const auto tick = static_cast<uint32_t>(programTick_);
    for (int cell = 0; cell < modules::kDeliveryCounterCells; ++cell) {
      const bool bit = modules::deliveryCounterBit(tick, cell);
      drawCounterRect(encoder, cell * cellWidth, 0, cellWidth, 32, bit);
      drawCounterRect(encoder, cell * cellWidth, targetHeight_ - 32, cellWidth, 32, !bit);
    }
  }

  void drawCounterRect(id<MTLRenderCommandEncoder> encoder, int x, int y, int w, int h, bool white) {
    MTLViewport viewport{};
    viewport.originX = x;
    viewport.originY = y;
    viewport.width = w;
    viewport.height = h;
    viewport.znear = 0.0;
    viewport.zfar = 1.0;
    [encoder setViewport:viewport];
    MTLScissorRect scissor{static_cast<NSUInteger>(x), static_cast<NSUInteger>(y), static_cast<NSUInteger>(w),
                           static_cast<NSUInteger>(h)};
    [encoder setScissorRect:scissor];
    setLayerConstants(encoder, qaCounterLayer_, qaCounterPlan_, white ? 0xffffffffu : 0xff000000u, 1.f, 1.f, 1.f, 0.f,
                      0.f);
    [encoder setRenderPipelineState:solidPipeline_];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  }

  void drawSolidQuad(id<MTLRenderCommandEncoder> encoder,
                     const ResolvedLayer& layer,
                     const CompositorRenderPlan& renderPlan,
                     const compositor::LayerRect& rect,
                     uint32_t colorArgb,
                     float alpha) {
    if (rect.width <= 0.f || rect.height <= 0.f || alpha <= 0.f) {
      return;
    }
    setViewportFromRect(encoder, rect);
    setLayerConstants(encoder, layer, renderPlan, colorArgb, alpha, 1.f, 1.f, 0.f, 0.f);
    [encoder setRenderPipelineState:solidPipeline_];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  }

  void drawBorderPass(id<MTLRenderCommandEncoder> encoder,
                      const ResolvedLayer& layer,
                      const CompositorRenderPlan& renderPlan,
                      const compositor::LayerRect& rect,
                      const compositor::BorderFraming& border,
                      float alpha) {
    if (!border.visible || alpha <= 0.f) {
      return;
    }
    const float smaller = std::min(rect.width, rect.height);
    float stroke = border.thickness * smaller;
    stroke = std::max(stroke, 1.f / static_cast<float>(std::max(targetWidth_, targetHeight_)));
    const float strokeX = std::min(stroke, rect.width * 0.5f);
    const float strokeY = std::min(stroke, rect.height * 0.5f);
    const uint32_t color = border.colorRgba;
    const float borderAlpha =
        std::clamp(alpha * (static_cast<float>((color >> 24) & 0xff) / 255.f), 0.f, 1.f);
    drawSolidQuad(encoder, layer, renderPlan, {rect.x, rect.y, rect.width, strokeY}, color, borderAlpha);
    drawSolidQuad(encoder, layer, renderPlan,
                  {rect.x, rect.y + rect.height - strokeY, rect.width, strokeY}, color, borderAlpha);
    drawSolidQuad(encoder, layer, renderPlan, {rect.x, rect.y, strokeX, rect.height}, color, borderAlpha);
    drawSolidQuad(encoder, layer, renderPlan,
                  {rect.x + rect.width - strokeX, rect.y, strokeX, rect.height}, color, borderAlpha);
  }

  // ── texture uploads + per-source cache ─────────────────────────────────────

  id<MTLTexture> makeTexture(MTLPixelFormat format, int width, int height) {
    MTLTextureDescriptor* desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                           width:static_cast<NSUInteger>(width)
                                                          height:static_cast<NSUInteger>(height)
                                                       mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeShared;
    ++stats_.textureCreates;
    return [device_ newTextureWithDescriptor:desc];
  }

  static void uploadRegion(id<MTLTexture> texture, const uint8_t* bytes, int width, int height, int stride) {
    [texture replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(width),
                                           static_cast<NSUInteger>(height))
               mipmapLevel:0
                 withBytes:bytes
               bytesPerRow:static_cast<NSUInteger>(stride)];
  }

  // Returns the cache entry for a frame with a stable source id, uploading only
  // when the frame content advanced (one upload per new frame regardless of how
  // many passes draw it). Frames without a stable id take a scratch upload.
  SourceTex* acquireSourceTex(const VideoFrame& frame) {
    if (frame.participantId.empty()) {
      return nullptr;
    }
    auto& tex = sourceTextures_[frame.participantId];
    tex.lastUsedFrame = frameNumber_;
    if (pixelBufferTextures_ && compositor::MetalPixelBufferTextures::canSample(frame)) {
      return acquireZeroCopyTex(frame, tex);
    }
    const bool isI420 = frame.hasI420();
    const int width = isI420 ? frame.i420Width : frame.pixelWidth;
    const int height = isI420 ? frame.i420Height : frame.pixelHeight;
    const bool needsCreate =
        tex.zeroCopy != nullptr ||  // never upload into a decoder's IOSurface
        tex.isI420 != isI420 || tex.width != width || tex.height != height || tex.slotCount == 0;
    if (needsCreate) {
      // A resolution / format change drops the old ring outright: any command
      // buffer still sampling it retains those textures until it completes.
      tex = SourceTex{};
      tex.lastUsedFrame = frameNumber_;
      tex.isI420 = isI420;
      tex.width = width;
      tex.height = height;
    }
    if (tex.frameId == frame.frameId && !needsCreate) {
      ++stats_.cacheHits;
      return recordSourceRead(tex) ? &tex : nullptr;
    }
    const bool timed = core::RenderTickPhases::recordingMonitorDetail();
    const auto uploadStart = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const int slotIndex = acquireUploadSlot(tex);
    if (slotIndex < 0) {
      return nullptr;  // drawLayer falls back to a transient scratch upload
    }
    SourceSlot& slot = tex.slots[static_cast<size_t>(slotIndex)];
    if (isI420) {
      const uint8_t* yPlane = frame.i420->data();
      const uint8_t* uPlane = yPlane + static_cast<size_t>(width) * static_cast<size_t>(height);
      const uint8_t* vPlane =
          uPlane + static_cast<size_t>(width / 2) * static_cast<size_t>(height / 2);
      uploadPlane(slot, 0, slot.y, yPlane, width, height, width, 1);
      uploadPlane(slot, 1, slot.u, uPlane, width / 2, height / 2, width / 2, 1);
      uploadPlane(slot, 2, slot.v, vPlane, width / 2, height / 2, width / 2, 1);
    } else {
      uploadPlane(slot, 0, slot.bgra, frame.pixels->data(), width, height, frame.pixelStride, 4);
    }
    slot.frameId = frame.frameId;
    tex.fences[static_cast<size_t>(slotIndex)].writeSeq = ++sourceUploadSeq_;
    tex.current = slotIndex;
    tex.bgra = slot.bgra;
    tex.y = slot.y;
    tex.u = slot.u;
    tex.v = slot.v;
    tex.frameId = frame.frameId;
    ++stats_.cachedUploads;
    // Charged to the pass that paid (the cache is per adapter, so the first
    // pass to draw a new frame uploads it). Program is index 0.
    ++stats_.uploadsByPass[static_cast<size_t>(currentPass_) - 1];
    if (timed) {
      passUploadNs_ += nanosSince(uploadStart);
      core::RenderTickPhases::addMonitorDetailCurrent(core::RenderTickPhases::MonitorDetail::UploadCount, 1,
                                                      currentPass_);
    }
    return recordSourceRead(tex) ? &tex : nullptr;
  }

  // Records the pass being encoded as a reader of the source's current slot
  // BEFORE the slot is bound, so the slot stays fenced until that command
  // buffer completes. Returns false only if it cannot be fenced (then the
  // caller must not bind it).
  bool recordSourceRead(SourceTex& tex) {
    if (tex.current < 0) return false;
    if (passCommandBuffer_ == nil) return true;  // not inside a pass: nothing samples it
    auto& fence = tex.fences[static_cast<size_t>(tex.current)];
    if (fence.addReader(passCommandBuffer_, commandBufferDone)) return true;
    // Buffered (Stage 2 Task 4, G3): never wait on the render thread. The caller
    // takes the scratch-upload fallback (drawLayer) for this pass instead.
    if (monitorsUnwaited_) return false;
    // Eight passes still pending on one slot: wait for the oldest one that is
    // not this (uncommitted) pass, then record.
    // DEADLOCK HAZARD (Program buffer, Task 4 review): a buffered Program pass
    // (renderPassInto deferCommit) is a reader of every slot it sampled and stays
    // UNCOMMITTED after its pass ends (passCommandBuffer_ is nil again) until
    // render() commits it once the frame is built. waitUntilCompleted on it would
    // never return. Nothing in render() records a source read or uploads between
    // the buffered pass and its commit; keep it that way, or exclude that
    // command buffer here and in acquireUploadSlot.
    for (size_t i = 0; i < fence.count; ++i) {
      if (fence.readers[i] != passCommandBuffer_) {
        renderThreadGpuWaits_.fetch_add(1, std::memory_order_relaxed);
        [fence.readers[i] waitUntilCompleted];
        ++sourceRingWaits_;
        break;
      }
    }
    return fence.addReader(passCommandBuffer_, commandBufferDone);
  }

  // The ring slot a new frame is written into, per the ownership rule
  // (compositor/SourceUploadRing.h). -1 when no slot can be made or freed.
  int acquireUploadSlot(SourceTex& tex) {
    const auto choice =
        compositor::chooseUploadSlot(tex.fences, tex.slotCount, tex.current, kSourceRingMaxSlots, commandBufferDone);
    auto& fence = tex.fences[static_cast<size_t>(choice.slot)];
    switch (choice.action) {
      case compositor::UploadSlotAction::Write:
        return choice.slot;
      case compositor::UploadSlotAction::Grow:
        if (!makeSourceSlot(tex, tex.slots[static_cast<size_t>(choice.slot)])) return -1;
        tex.slotCount = choice.slot + 1;
        fence = SourceFence{};
        ++sourceRingGrows_;
        return choice.slot;
      case compositor::UploadSlotAction::Wait:
        // Every slot is still being sampled. Wait for the GPU rather than tear
        // a frame in flight. The pass being encoded cannot be waited on (it is
        // not committed): that slot is skipped for a scratch upload instead.
        // The same holds for a buffered Program pass between its end and its
        // commit in render() (see recordSourceRead): no upload may run there.
        for (size_t i = 0; i < fence.count; ++i) {
          if (fence.readers[i] == passCommandBuffer_) return -1;
        }
        // Buffered (Stage 2 Task 4, G3): never wait on the render thread; this
        // frame's pixels take the scratch-upload fallback in drawLayer.
        if (monitorsUnwaited_) return -1;
        renderThreadGpuWaits_.fetch_add(1, std::memory_order_relaxed);
        for (size_t i = 0; i < fence.count; ++i) [fence.readers[i] waitUntilCompleted];
        fence.prune(commandBufferDone);
        ++sourceRingWaits_;
        if (sourceRingWaits_ == 1 || sourceRingWaits_ % 600 == 0) {
          ::corevideo::core::nativeLogf("[compositor] source upload ring full: waited for the GPU (%llu waits)\n",
                                        static_cast<unsigned long long>(sourceRingWaits_));
        }
        return choice.slot;
    }
    return -1;
  }

  static size_t alignUp(size_t value, size_t alignment) {
    return alignment > 1 ? (value + alignment - 1) / alignment * alignment : value;
  }

  // One slot: a single shared buffer holding every plane, each plane a linear
  // texture at an aligned offset and row pitch. Falls back to tiled textures
  // (replaceRegion uploads) if the device refuses a linear texture.
  bool makeSourceSlot(const SourceTex& tex, SourceSlot& slot) {
    slot = SourceSlot{};
    const MTLPixelFormat format = tex.isI420 ? MTLPixelFormatR8Unorm : MTLPixelFormatBGRA8Unorm;
    const size_t bytesPerPixel = tex.isI420 ? 1 : 4;
    const int planes = tex.isI420 ? 3 : 1;
    const std::array<int, 3> planeWidth{tex.width, tex.width / 2, tex.width / 2};
    const std::array<int, 3> planeHeight{tex.height, tex.height / 2, tex.height / 2};
    for (int p = 0; p < planes; ++p) {
      if (planeWidth[static_cast<size_t>(p)] <= 0 || planeHeight[static_cast<size_t>(p)] <= 0) return false;
    }
    std::array<id<MTLTexture>, 3> textures{};
    if (!tiledSourceUploadsForced()) {
      const size_t alignment = std::max<size_t>(1, [device_ minimumLinearTextureAlignmentForPixelFormat:format]);
      size_t total = 0;
      for (int p = 0; p < planes; ++p) {
        const auto i = static_cast<size_t>(p);
        slot.offset[i] = alignUp(total, alignment);
        slot.rowBytes[i] = alignUp(static_cast<size_t>(planeWidth[i]) * bytesPerPixel, alignment);
        total = slot.offset[i] + slot.rowBytes[i] * static_cast<size_t>(planeHeight[i]);
      }
      slot.buffer = [device_ newBufferWithLength:total options:MTLResourceStorageModeShared];
      bool ok = slot.buffer != nil;
      for (int p = 0; ok && p < planes; ++p) {
        const auto i = static_cast<size_t>(p);
        MTLTextureDescriptor* desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                               width:static_cast<NSUInteger>(planeWidth[i])
                                                              height:static_cast<NSUInteger>(planeHeight[i])
                                                           mipmapped:NO];
        desc.usage = MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        textures[i] = [slot.buffer newTextureWithDescriptor:desc offset:slot.offset[i] bytesPerRow:slot.rowBytes[i]];
        ok = textures[i] != nil;
        ++stats_.textureCreates;
      }
      if (!ok) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true))
          ::corevideo::core::nativeLogf("[compositor] linear source textures unavailable; using tiled uploads\n");
        slot = SourceSlot{};
        textures = {};
      }
    }
    if (!slot.buffer) {
      for (int p = 0; p < planes; ++p) {
        const auto i = static_cast<size_t>(p);
        textures[i] = makeTexture(format, planeWidth[i], planeHeight[i]);
        if (!textures[i]) return false;
      }
    }
    if (tex.isI420) {
      slot.y = textures[0];
      slot.u = textures[1];
      slot.v = textures[2];
    } else {
      slot.bgra = textures[0];
    }
    return true;
  }

  // Copies one plane into its slot: a memcpy into the linear buffer (one call
  // when the pitches match, else per row), or replaceRegion for a tiled slot.
  static void uploadPlane(SourceSlot& slot, size_t plane, id<MTLTexture> texture, const uint8_t* bytes, int width,
                          int height, int stride, size_t bytesPerPixel) {
    if (!slot.buffer) {
      uploadRegion(texture, bytes, width, height, stride);
      return;
    }
    auto* dst = static_cast<uint8_t*>(slot.buffer.contents) + slot.offset[plane];
    const size_t dstPitch = slot.rowBytes[plane];
    const size_t rowBytes = static_cast<size_t>(width) * bytesPerPixel;
    const auto srcPitch = static_cast<size_t>(stride);
    if (dstPitch == srcPitch && srcPitch == rowBytes) {
      std::memcpy(dst, bytes, rowBytes * static_cast<size_t>(height));
      return;
    }
    for (int row = 0; row < height; ++row) {
      std::memcpy(dst + static_cast<size_t>(row) * dstPitch, bytes + static_cast<size_t>(row) * srcPitch, rowBytes);
    }
  }

 public:
  compositor::MetalSourceRingDiagnostics sourceRingDiagnosticsForTest(const std::string& participantId) {
    compositor::MetalSourceRingDiagnostics out;
    out.ringWaits = sourceRingWaits_;
    out.ringGrows = sourceRingGrows_;
    const auto it = sourceTextures_.find(participantId);
    if (it == sourceTextures_.end()) return out;
    auto& tex = it->second;
    out.found = true;
    out.slotCount = tex.slotCount;
    out.currentSlot = tex.current;
    out.linear = tex.slotCount > 0 && tex.slots[0].buffer != nil;
    for (int i = 0; i < tex.slotCount; ++i) {
      auto& fence = tex.fences[static_cast<size_t>(i)];
      fence.prune(commandBufferDone);
      out.slotFrameIds.push_back(tex.slots[static_cast<size_t>(i)].frameId);
      out.slotPendingReaders.push_back(static_cast<int>(fence.count));
    }
    return out;
  }

  // Commits a command buffer that blocks this compositor's queue until the
  // returned function is called (a deliberately slow GPU, for the ring tests).
  std::function<void()> stallQueueForTest() {
    if (!ensurePipeline()) return {};
    id<MTLSharedEvent> event = [device_ newSharedEvent];
    id<MTLCommandBuffer> commandBuffer = [queue_ commandBuffer];
    [commandBuffer encodeWaitForEvent:event value:1];
    [commandBuffer commit];
    return [event]() { event.signaledValue = 1; };
  }

  compositor::BufferedLiveReads bufferedLiveReadsSnapshotForTest() const { return bufferedLiveReads_; }

  // Stage 2 Task 4 (test seams).
  std::function<void()> stallMonitorQueueForTest() {
    if (!ensurePipeline() || !monitorQueue_) return {};
    id<MTLSharedEvent> event = [device_ newSharedEvent];
    id<MTLCommandBuffer> commandBuffer = [monitorQueue_ commandBuffer];
    [commandBuffer encodeWaitForEvent:event value:1];
    [commandBuffer commit];
    return [event]() { event.signaledValue = 1; };
  }
  std::uint64_t renderThreadGpuWaitsForTest() const { return renderThreadGpuWaits_.load(std::memory_order_relaxed); }
  std::uint64_t monitorPassesSkippedForTest() const {
    std::uint64_t total = 0;
    for (const auto& skipped : monitorPassesSkipped_) total += skipped.load(std::memory_order_relaxed);
    return total + previewMailbox_->skipped.load(std::memory_order_relaxed);
  }
  std::uint64_t previewSubmissionsForTest() const {
    return previewMailbox_->submissions.load(std::memory_order_acquire);
  }
  std::uint64_t previewPublicationsForTest() const {
    return previewMailbox_->publications.load(std::memory_order_acquire);
  }
  bool previewWorkerExitedForTest() const {
    std::lock_guard<std::mutex> lock(previewMailbox_->mutex);
    return previewMailbox_->workerExited;
  }
  compositor::MetalMonitorResources monitorResourcesForTest() const {
    return {monitorQueue_ != nil, monitorBackdropBlur_.ready()};
  }
  // Review round 1 (R-B4 test seam): while armed, every monitor pass encodes a
  // wait on its own event at the start of its command buffer; the test
  // completes them one at a time, oldest first (one queue runs in order).
  void armMonitorPassHoldsForTest(bool armed) {
    std::deque<id<MTLSharedEvent>> release;
    {
      std::lock_guard<std::mutex> guard(monitorPassHolds_->mutex);
      monitorPassHolds_->armed.store(armed, std::memory_order_relaxed);
      if (!armed) release.swap(monitorPassHolds_->events);
    }
    for (id<MTLSharedEvent> event : release) event.signaledValue = 1;
  }
  bool releaseOldestMonitorPassHoldForTest() {
    id<MTLSharedEvent> event = nil;
    {
      std::lock_guard<std::mutex> guard(monitorPassHolds_->mutex);
      if (monitorPassHolds_->events.empty()) return false;
      event = monitorPassHolds_->events.front();
      monitorPassHolds_->events.pop_front();
    }
    event.signaledValue = 1;
    return true;
  }
  bool waitForMonitorPassesForTest(std::uint64_t completed, int timeoutMs) const {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (monitorPassesCompleted_->load(std::memory_order_acquire) < completed) {
      if (std::chrono::steady_clock::now() >= until) return false;
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
  }

 private:

  // ZERO-COPY (N4): the decoder's IOSurface wrapped as the source texture, no
  // upload. The binding is leased to the current pass by bind(); the cache
  // entry only remembers it so a held frame is not re-wrapped every pass.
  SourceTex* acquireZeroCopyTex(const VideoFrame& frame, SourceTex& tex) {
    auto binding = pixelBufferTextures_->bind(frame, tex.zeroCopy);
    if (!binding) {
      tex = SourceTex{};
      tex.lastUsedFrame = frameNumber_;
      return nullptr;  // the layer shows its slate, never a stale picture
    }
    if (binding == tex.zeroCopy) {
      ++stats_.cacheHits;
    } else {
      ++stats_.zeroCopyBinds;
      tex = SourceTex{};
      tex.lastUsedFrame = frameNumber_;
      tex.zeroCopy = binding;
      tex.bgra = binding->texture;
      tex.width = frame.gpuPixels->width;
      tex.height = frame.gpuPixels->height;
    }
    tex.frameId = frame.frameId;
    return &tex;
  }

  bool uploadScratchTex(const VideoFrame& frame, SourceTex& out) {
    if (!frame.hasPixels() && !frame.hasI420()) return false;  // a zero-copy frame is never uploaded
    out.isI420 = frame.hasI420();
    if (out.isI420) {
      out.width = frame.i420Width;
      out.height = frame.i420Height;
      out.y = makeTexture(MTLPixelFormatR8Unorm, out.width, out.height);
      out.u = makeTexture(MTLPixelFormatR8Unorm, out.width / 2, out.height / 2);
      out.v = makeTexture(MTLPixelFormatR8Unorm, out.width / 2, out.height / 2);
      if (!out.y || !out.u || !out.v) {
        return false;
      }
      const uint8_t* yPlane = frame.i420->data();
      const uint8_t* uPlane = yPlane + static_cast<size_t>(out.width) * static_cast<size_t>(out.height);
      const uint8_t* vPlane =
          uPlane + static_cast<size_t>(out.width / 2) * static_cast<size_t>(out.height / 2);
      uploadRegion(out.y, yPlane, out.width, out.height, out.width);
      uploadRegion(out.u, uPlane, out.width / 2, out.height / 2, out.width / 2);
      uploadRegion(out.v, vPlane, out.width / 2, out.height / 2, out.width / 2);
      return true;
    }
    out.width = frame.pixelWidth;
    out.height = frame.pixelHeight;
    out.bgra = makeTexture(MTLPixelFormatBGRA8Unorm, out.width, out.height);
    if (!out.bgra) {
      return false;
    }
    uploadRegion(out.bgra, frame.pixels->data(), out.width, out.height, frame.pixelStride);
    return true;
  }

  // ── layer draw ─────────────────────────────────────────────────────────────

  // `encoder` is a reference: a glass plate (drawBackdrops) ends it and
  // replaces it with a fresh encoder on the same target.
  void drawLayer(id<MTLRenderCommandEncoder> __strong& encoder,
                 const ResolvedLayer& layer,
                 const CompositorRenderPlan& renderPlan) {
    const compositor::LayerRect rect{layer.plan.rect.x, layer.plan.rect.y, layer.plan.rect.width,
                                     layer.plan.rect.height};
    const float layerAlpha = compositorLayerOpacity(layer.plan);

    // Stage 2 Task 5: MediaCore's buffered PGM-cell marker (emitted only when
    // programBufferFrames() > 0). It draws the DELIVERED slot under the Monitor
    // lease, never Program's live target or the newest rendered slot; with no
    // image (before the first delivery, after a stop or a failure) it draws
    // nothing and the cell keeps the clear colour.
    if (layer.plan.layerId == kPgmBufferCellLayerId) {
      drawPgmBufferCell(encoder, layer.plan, rect);
      return;
    }

    if (layer.plan.tilesDecoration.enabled && layer.plan.tilesDecoration.glowPass) {
      if (!tilesEffectsAvailable_) return;
      const auto expanded = tilesGlowRect(layer.plan, targetWidth_, targetHeight_);
      if (layer.plan.hasClipRect)
        setScissorFromRect(encoder, {layer.plan.clipRect.x, layer.plan.clipRect.y, layer.plan.clipRect.width, layer.plan.clipRect.height});
      drawSolidQuad(encoder, layer, renderPlan, expanded, 0xffffffffu, layerAlpha);
      resetScissor(encoder);
      return;
    }

    if (layer.plan.hasOverlayContent && compositorLayerIsOverlay(layer.plan)) {
      const bool composited = drawOverlayLayer(encoder, layer, renderPlan, rect, layerAlpha);
      if (traceFrame_ && composited && !layer.plan.graphicsInstanceId.empty()) {
        const auto resource = overlayRaster_.preparedResource();
        if (resource && resource != layer.plan.graphicsPreparedResource)
          traceFrame_->graphicsFacts.push_back({layer.plan.graphicsInstanceId, layer.plan.graphicsRevision, "ready", "", resource});
        traceFrame_->graphicsFacts.push_back({layer.plan.graphicsInstanceId, layer.plan.graphicsRevision, "draw-submitted", ""});
        traceFrame_->graphicsFacts.back().exiting = layer.plan.graphicsExiting;
      }
      return;
    }

    int sourceWidth = renderPlan.width > 0 ? renderPlan.width : 16;
    int sourceHeight = renderPlan.height > 0 ? renderPlan.height : 9;
    if (layer.frame != nullptr) {
      sourceWidth = layer.frame->naturalWidth > 0
                        ? layer.frame->naturalWidth
                        : layer.frame->width > 0
                              ? layer.frame->width
                              : layer.frame->pixelWidth > 0 ? layer.frame->pixelWidth : sourceWidth;
      sourceHeight = layer.frame->naturalHeight > 0
                         ? layer.frame->naturalHeight
                         : layer.frame->height > 0
                               ? layer.frame->height
                               : layer.frame->pixelHeight > 0 ? layer.frame->pixelHeight : sourceHeight;
    }
    const compositor::LayerRect aspectRect{0.f, 0.f, rect.width * static_cast<float>(targetWidth_),
                                           rect.height * static_cast<float>(targetHeight_)};
    const auto framing = compositor::computeSourceFraming(sourceWidth, sourceHeight, aspectRect,
                                                          layer.plan.fitMode, layer.plan.sourceScale,
                                                          layer.plan.sourceOffsetX,
                                                          layer.plan.sourceOffsetY, layer.plan.sourceCropLeftPercent, layer.plan.sourceCropRightPercent);

    const auto imageRectOf = [&](const compositor::SourceFraming& f) {
      const float fracX = aspectRect.width > 0.f ? f.imageX / aspectRect.width : 0.f;
      const float fracY = aspectRect.height > 0.f ? f.imageY / aspectRect.height : 0.f;
      const float fracW = aspectRect.width > 0.f ? f.imageW / aspectRect.width : 1.f;
      const float fracH = aspectRect.height > 0.f ? f.imageH / aspectRect.height : 1.f;
      return compositor::LayerRect{rect.x + fracX * rect.width, rect.y + fracY * rect.height, fracW * rect.width,
                                   fracH * rect.height};
    };
    const compositor::LayerRect imageRect = imageRectOf(framing);
    const auto crop = compositor::sourceCropInterval(layer.plan.sourceCropLeftPercent, layer.plan.sourceCropRightPercent);

    const bool isI420 = layer.frame != nullptr && layer.frame->hasI420();
    SourceTex* sourceTex = layer.frame != nullptr ? acquireSourceTex(*layer.frame) : nullptr;
    // Frames without a stable source id (no participantId) can't ride the
    // cache; give them a transient upload so their pixels still render (the
    // D3D11 shared-scratch analog).
    SourceTex scratch;
    if (sourceTex == nullptr && layer.frame != nullptr && frameHasContent(*layer.frame) &&
        uploadScratchTex(*layer.frame, scratch)) {
      sourceTex = &scratch;
      ++stats_.scratchUploads;
      scratchUploadsTotal_.fetch_add(1, std::memory_order_relaxed);  // published (R-B5)
    }
    const auto bindSource = [&](id<MTLRenderCommandEncoder> target) {
      if (sourceTex != nullptr) {
        [target setFragmentSamplerState:sampler_ atIndex:0];
        if (isI420) {
          [target setRenderPipelineState:i420Pipeline_];
          [target setFragmentTexture:sourceTex->y atIndex:0];
          [target setFragmentTexture:sourceTex->u atIndex:1];
          [target setFragmentTexture:sourceTex->v atIndex:2];
        } else {
          [target setRenderPipelineState:texturedPipeline_];
          [target setFragmentTexture:sourceTex->bgra atIndex:0];
        }
      } else {
        [target setRenderPipelineState:solidPipeline_];
      }
    };
    const compositor::LayerRect clip = layer.plan.hasClipRect
        ? compositor::LayerRect{layer.plan.clipRect.x, layer.plan.clipRect.y,
                                layer.plan.clipRect.width, layer.plan.clipRect.height}
        : rect;

    // #1383 Fit + blur (compositor/FitBlur.h), the D3D11 drawLayer's three
    // stages: (a) "fill"-framed source scissored to the box, (b) the glass
    // pass with its loads confined to the box (it ends this encoder and the
    // pass continues in a fresh one, as drawBackdrops does), (c) the sharp
    // "fit" pass below. If the pass cannot run: fit's plain bars plus the
    // named warning, never a sharp or fake fill.
    compositor::BackdropDraw fitBlurDraw;
    MetalBackdropBlur& fitBlurPass = encodingOnMonitorQueue_ ? monitorBackdropBlur_ : backdropBlur_;
    bool fitBlur = false;
    if (compositor::isFitBlurMode(layer.plan.fitMode) && framing.hasLetterbox && sourceTex != nullptr && layerAlpha > 0.f) {
      fitBlur = compositor::resolveFitBlurDraw(clip, layerAlpha, targetWidth_, targetHeight_, fitBlurDraw) &&
          passCommandBuffer_ && passTarget_ && fitBlurPass.ready() &&
          fitBlurPass.reserve(device_, targetWidth_, targetHeight_);
      if (!fitBlur) fitBlurFailedThisFrame_ = true;
    }
    // Apply the layer's wipe or cell clip to both the backing and the image (#1368).
    setScissorFromRect(encoder, clip);
    if (framing.hasLetterbox && !fitBlur) {
      drawSolidQuad(encoder, layer, renderPlan, rect, 0xff05080cu, layerAlpha);
    }
    if (fitBlur) {
      const auto fill = compositor::computeSourceFraming(
          sourceWidth, sourceHeight, aspectRect, "fill", layer.plan.sourceScale, layer.plan.sourceOffsetX,
          layer.plan.sourceOffsetY, layer.plan.sourceCropLeftPercent, layer.plan.sourceCropRightPercent);
      setViewportFromRect(encoder, imageRectOf(fill));
      setLayerConstants(encoder, layer, renderPlan, layer.color, layerAlpha, crop.width, 1.f, crop.left, 0.f);
      bindSource(encoder);
      setScissorFromRect(encoder, clip);
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [encoder endEncoding];
      encoder = nil;
      const bool blurred = fitBlurPass.apply(passCommandBuffer_, passTarget_, fitBlurDraw);
      MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = passTarget_;
      pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      encoder = [passCommandBuffer_ renderCommandEncoderWithDescriptor:pass];
      setScissorFromRect(encoder, clip);
      if (!blurred) {
        fitBlurFailedThisFrame_ = true;
        drawSolidQuad(encoder, layer, renderPlan, rect, 0xff05080cu, layerAlpha);
      }
    }

    // Main content pass. The image viewport can extend beyond the layer clip
    // in fill mode; scissor = slot (or the explicit clipRect for remapped
    // composites and wipes).
    setViewportFromRect(encoder, imageRect);
    setLayerConstants(encoder, layer, renderPlan, layer.color, layerAlpha, crop.width, 1.f, crop.left, 0.f);
    bindSource(encoder);
    setScissorFromRect(encoder, clip);
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    resetScissor(encoder);

    // Graphics source binding (D3D11 parity): record which source generation
    // was ACTUALLY drawn textured this pass, so a bound graphic draws only over
    // its own guest's pixels; and publish subject draws for automation.
    const bool textured = sourceTex != nullptr;
    const bool subjectKind = layer.plan.kind == "participant-video" || layer.plan.kind == "screen-share";
    if (textured && layer.frame && layer.frame->sourceGeneration && subjectKind && layerAlpha > 0)
      recordGraphicsSourceDraw(*layer.frame);
    if (traceFrame_ && renderPlan.observeGraphicsSubjects && textured && layer.frame && layerAlpha > 0 && subjectKind &&
        traceFrame_->graphicsFacts.size() < 128) {
      const bool sharing = layer.plan.kind == "screen-share" ||
          layer.frame->participantId.rfind("capture:screen:", 0) == 0 ||
          layer.frame->participantId.rfind("capture:window:", 0) == 0;
      const char* state = sharing ? "share-draw-submitted" : "source-draw-submitted";
      const auto identity = "source:" + layer.frame->participantId;
      if (std::none_of(traceFrame_->graphicsFacts.begin(), traceFrame_->graphicsFacts.end(), [&](const auto& fact) {
            return fact.state == state && fact.instanceId == identity && fact.revision == layer.frame->sourceGeneration;
          }))
        traceFrame_->graphicsFacts.push_back({identity, layer.frame->sourceGeneration, state, ""});
    }

    // bus health on air (#535 slice 4a, R4): a failed OR stalled-with-no-frame
    // source's slate carries its display name so an operator can tell WHICH
    // source died at a glance (D3D11 drawFailedSlateName parity).
    if (layer.frame == nullptr &&
        (layer.plan.sourceHealth == "failed" || layer.plan.sourceHealth == "stalled")) {
      drawFailedSlateName(encoder, layer, renderPlan, rect, layerAlpha);
    }

    const auto border = compositor::computeBorderFraming(layer.plan.borderStyle, layer.plan.borderColor,
                                                         layer.plan.borderThickness);
    drawBorderPass(encoder, layer, renderPlan, rect, border, layerAlpha);
  }

  // Stage 2 Task 5. The marker's id, exactly as MediaCore::buildMultiviewRenderPlan emits it.
  static constexpr std::string_view kPgmBufferCellLayerId = "multiview-pgm:buffer-cell";

  // One monitor read per pass: begun at the first marker, ended by that pass's
  // completion handler (renderPassInto), so the Monitor lease is not swapped
  // while the GPU may still sample the slot. Textured pipeline, identity grade
  // (the default-constructed QA layer/plan carry no grade), stretched into the
  // cell (the cell is the Program aspect, centeredAspectRect).
  void drawPgmBufferCell(id<MTLRenderCommandEncoder> encoder, const CompositorRenderPlanLayer& plan,
                         const compositor::LayerRect& rect) {
    if (!pendingMonitorRead_) {
      compositor::MetalProgramBuffer::MonitorImage image;
      if (!programBuffer_ || !programBuffer_->beginMonitorRead(image)) return;
      lastPgmCellSequence_ = image.deliverySequence;
      lastPgmCellAge100ns_.store(image.age100ns, std::memory_order_relaxed);
      pendingMonitorRead_ = std::move(image);
    }
    pgmCellDrawnThisPass_ = true;
    setViewportFromRect(encoder, rect);
    setLayerConstants(encoder, qaCounterLayer_, qaCounterPlan_, 0xffffffffu, 1.f, 1.f, 1.f, 0.f, 0.f);
    [encoder setRenderPipelineState:texturedPipeline_];
    [encoder setFragmentTexture:pendingMonitorRead_->texture atIndex:0];
    [encoder setFragmentSamplerState:sampler_ atIndex:0];
    setScissorFromRect(encoder, plan.hasClipRect ? compositor::LayerRect{plan.clipRect.x, plan.clipRect.y,
                                                                         plan.clipRect.width, plan.clipRect.height}
                                                 : rect);
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    resetScissor(encoder);
  }

  // The slate name as a SMALL LABEL anchored bottom-left of the layer, not
  // the full-canvas lower-third band a bare overlay content would raster.
  // Mirrors D3D11CompositorAdapter::drawFailedSlateName: height 8% of the
  // layer; width capped at 40% of it or a rough text-width ESTIMATE (~55% of
  // the line height per glyph plus breathing room); brandColor = the slate
  // colour so the lower-third accent bar is invisible against it; the raster
  // paints no band for plain content, so there is no plate. Prepared by the
  // same async raster; while it prepares the colour-only slate shows.
  void drawFailedSlateName(id<MTLRenderCommandEncoder> encoder,
                           const ResolvedLayer& layer,
                           const CompositorRenderPlan& renderPlan,
                           const compositor::LayerRect& rect,
                           float layerAlpha) {
    const std::string& name = layer.plan.sourceDisplayName;
    if (name.empty()) {
      return;
    }
    const float labelHeight = rect.height * 0.08f;
    if (labelHeight <= 0.f || rect.width <= 0.f) {
      return;
    }
    const float labelHeightPx = labelHeight * static_cast<float>(targetHeight_);
    const float estTextWidthPx = labelHeightPx * 0.55f * static_cast<float>(name.size()) + labelHeightPx;
    const float estTextWidthFrac =
        targetWidth_ > 0 ? estTextWidthPx / static_cast<float>(targetWidth_) : rect.width;
    const float labelWidth = std::min(rect.width * 0.4f, estTextWidthFrac);
    if (labelWidth <= 0.f) {
      return;
    }
    const compositor::LayerRect labelRect{rect.x, rect.y + rect.height - labelHeight, labelWidth, labelHeight};
    char hexBuf[8];
    std::snprintf(hexBuf, sizeof(hexBuf), "#%06x", compositor::kFailedSlateRgba & 0xffffffu);
    // Built per draw, as on Windows. Every string is short (small-string
    // storage) unless the display name is long; the raster lookup is a hit.
    CompositorOverlayContent content;
    content.title = name;
    content.brandColor = hexBuf;
    id<MTLTexture> texture =
        overlayRaster_.rasterOverlayTexture(device_, content, labelRect, targetWidth_, targetHeight_);
    if (!texture) {
      return;
    }
    const compositor::LayerRect clip = layer.plan.hasClipRect
        ? compositor::LayerRect{layer.plan.clipRect.x, layer.plan.clipRect.y,
                                layer.plan.clipRect.width, layer.plan.clipRect.height}
        : rect;
    drawOverlayTexture(encoder, layer, renderPlan, texture, labelRect, clip, layerAlpha);
    resetScissor(encoder);
  }

  // Returns true when a prepared raster was composited (the draw-submitted
  // fact). Mirrors D3D11CompositorAdapter::drawOverlayLayer.
  bool drawOverlayLayer(id<MTLRenderCommandEncoder> __strong& encoder,
                        const ResolvedLayer& layer,
                        const CompositorRenderPlan& renderPlan,
                        const compositor::LayerRect& rect,
                        float layerAlpha) {
    // A bound graphic draws only when its source was drawn this pass at the
    // bound generation: never over a replaced or stale guest.
    if (layer.plan.graphicsBoundSourceGeneration &&
        !hasGraphicsSourceDraw(layer.plan.graphicsBoundParticipantId, layer.plan.graphicsBoundSourceGeneration))
      return false;
    const auto& overlay = layer.plan.overlay;
    const auto key = compositor::computeOverlayKeyTransform(overlay.keyPhase, overlay.keyProgress,
                                                            overlay.keyPosition, rect.height);
    if (!key.visible || key.alpha <= 0.001f) {
      return false;
    }
    const float alpha = std::clamp(layerAlpha * key.alpha, 0.f, 1.f);
    if (alpha <= 0.f) {
      return false;
    }

    compositor::LayerRect animated = rect;
    animated.x += key.slideX;
    animated.y += key.slideY;
    const float centerX = animated.x + animated.width * 0.5f;
    const float centerY = animated.y + animated.height * 0.5f;
    animated.width *= key.contentScale;
    animated.height *= key.contentScale;
    animated.x = centerX - animated.width * 0.5f;
    animated.y = centerY - animated.height * 0.5f;

    const uint32_t background = compositor::parseHexColorRgba(overlay.brandBackgroundColor, 0xff0c1118u);
    const uint32_t accent = compositor::parseHexColorRgba(overlay.brandColor, 0xff44c1a1u);
    const compositor::LayerRect clip = layer.plan.hasClipRect
        ? compositor::LayerRect{layer.plan.clipRect.x, layer.plan.clipRect.y,
                                layer.plan.clipRect.width, layer.plan.clipRect.height}
        : compositor::LayerRect{0.f, 0.f, 1.f, 1.f};

    // Instance revisions become visible only after their complete raster
    // exists (strict); legacy overlays draw the fallback while they prepare.
    id<MTLTexture> overlayTex = overlayRaster_.rasterOverlayTexture(
        device_, overlay, rect, targetWidth_, targetHeight_, {}, !layer.plan.graphicsInstanceId.empty(),
        layer.plan.graphicsPreparedResource);
    if (overlay.holdLastRaster) {
      // #1073 Tiles name line (D3D11CompositorAdapter.cpp parity): a reflow
      // resizes every band at once and preparation is bounded, so "preparing"
      // can last several frames on a big wall. Draw the layer's previous
      // raster (the viewport scales it to the new band) until the new one is
      // ready, and never the bare accent bar: a tick with no text is worse
      // than a name a few frames old. The lease keeps the texture alive.
      const int widthPx = static_cast<int>(std::lround(double(rect.width) * targetWidth_));
      const int heightPx = static_cast<int>(std::lround(double(rect.height) * targetHeight_));
      const void* drawable = retainedOverlayRasters_.resolve(
          layer.plan.layerId, overlayTex ? (__bridge const void*)overlayTex : nullptr,
          overlayTex ? overlayRaster_.lease() : nullptr, widthPx, heightPx,
          static_cast<uint64_t>(frameNumber_));
      overlayTex = drawable ? (__bridge id<MTLTexture>)drawable : nil;
      if (!overlayTex) return false;
    }
    if (!layer.plan.graphicsInstanceId.empty() && !overlayTex) return false;
    if (layer.plan.graphicsAwaitingEntrance) {
      if (traceFrame_)
        traceFrame_->graphicsFacts.push_back({layer.plan.graphicsInstanceId, layer.plan.graphicsRevision, "composition-eligible", ""});
      return false;
    }

    // P9 glass: blur the Program already beneath each plate before any of the
    // graphic's own pixels land on it (D3D11CompositorAdapter parity). Read
    // the plate list now: it belongs to the raster adopted above.
    if (overlayTex && !overlay.holdLastRaster) {
      if (const auto backdrops = overlayRaster_.activeBackdrops())
        drawBackdrops(encoder, *backdrops, overlay, animated, clip, alpha);
    }

    // Brand band quad: only when the raster does not paint the band itself
    // (an appearance-styled lower third paints its own rounded band). Drawing
    // both doubled the band and showed the quad round the rounded corners.
    setScissorFromRect(encoder, clip);
    if (!overlay.appearance.enabled || overlay.isCaption) {
      drawSolidQuad(encoder, layer, renderPlan, animated, background, alpha);
    }

    // Composite the prepared raster over the band. Sizing/caching uses the
    // un-animated rect so a build-in/out sweep scales the SAME cached texture.
    bool composited = false;
    if (overlayTex && overlayRaster_.activeRuns() && !overlay.holdLastRaster) {
      composited = drawOverlayRuns(encoder, layer, renderPlan, overlayTex, *overlayRaster_.activeRuns(), animated, clip, alpha);
    } else if (overlayTex) {
      drawOverlayTexture(encoder, layer, renderPlan, overlayTex, animated, clip, alpha);
      composited = true;
    } else {
      setScissorFromRect(encoder, clip);
      if (overlay.isCaption) {
        drawSolidQuad(encoder, layer, renderPlan,
                      {animated.x, animated.y, animated.width, animated.height * 0.10f}, accent, alpha);
      } else {
        drawSolidQuad(encoder, layer, renderPlan,
                      {animated.x, animated.y, animated.width * 0.04f, animated.height}, accent, alpha);
      }
    }
    resetScissor(encoder);
    return composited;
  }

  // P9 true backdrop blur (compositor/BackdropBlur.h, MetalBackdropBlur): the
  // twin of D3D11CompositorAdapter::drawBackdrops. Metal cannot read the
  // attachment it renders to, so the pass ends `encoder`, encodes the blur and
  // composite, and continues in a fresh encoder that loads the target.
  void drawBackdrops(id<MTLRenderCommandEncoder> __strong& encoder, const graphics::GraphicsBackdropSet& backdrops,
                     const CompositorOverlayContent& overlay, const compositor::LayerRect& animated,
                     const compositor::LayerRect& clip, float alpha) {
    if (backdrops.plates.empty() || !passCommandBuffer_ || !passTarget_) return;
    const auto state = overlay.graphicsMotion.value_or(graphics::GraphicsMotionState{});
    bool split = false;
    for (const auto& plate : backdrops.plates) {
      compositor::BackdropDraw draw;
      if (!compositor::resolveBackdropDraw(plate, backdrops, state, animated, clip, alpha, targetWidth_, targetHeight_, draw))
        continue;
      if (!split) { [encoder endEncoding]; encoder = nil; split = true; }
      // Grows only for a secondary target larger than Program (once).
      // A pass on the monitor queue uses the monitor queue's scratch (Task 4).
      MetalBackdropBlur& blur = encodingOnMonitorQueue_ ? monitorBackdropBlur_ : backdropBlur_;
      const bool ok = blur.ready() && blur.reserve(device_, targetWidth_, targetHeight_) &&
          blur.apply(passCommandBuffer_, passTarget_, draw);
      if (!ok) backdropFailedThisFrame_ = true;
    }
    if (!split) return;
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = passTarget_;
    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    encoder = [passCommandBuffer_ renderCommandEncoderWithDescriptor:pass];
    resetScissor(encoder);
  }

  // Spec 5.8: an atlas raster draws each run from its slice. Motion and crawl
  // are core decisions (overlay.graphicsMotion, overlay.graphicsCrawlDistance);
  // the math is the shared headers', so this is the D3D11 loop with Metal's
  // three state calls. A crawl scroll is a per-frame destination change over a
  // static atlas: no re-raster while it runs. `encoder` is a reference: a run
  // that is blurring (#1420 focus pull, drawFocusRun) ends it and replaces it
  // with a fresh encoder on the same target; every run sets all of its state.
  bool drawOverlayRuns(id<MTLRenderCommandEncoder> __strong& encoder,
                       const ResolvedLayer& layer,
                       const CompositorRenderPlan& renderPlan,
                       id<MTLTexture> atlas,
                       const graphics::GraphicsRunLayout& layout,
                       const compositor::LayerRect& animated,
                       const compositor::LayerRect& clip,
                       float alpha) {
    const auto& overlay = layer.plan.overlay;
    if (!layout.drawing || layout.width <= 0 || layout.height <= 0 || layout.atlasWidth <= 0 || layout.atlasHeight <= 0)
      return false;
    bool composited = false;
    const auto state = overlay.graphicsMotion.value_or(graphics::GraphicsMotionState{});
    const auto toRect = [&](const graphics::GraphicsBox& box) {
      return compositor::LayerRect{animated.x + float(box.x / layout.width) * animated.width,
                                   animated.y + float(box.y / layout.height) * animated.height,
                                   float(box.width / layout.width) * animated.width,
                                   float(box.height / layout.height) * animated.height};
    };
    // Run geometry (motion, P5 reveal edge, P7 loops, crawl) is the shared
    // graphics::placeRun, the same call the D3D11 loop makes.
    graphics::GraphicsRunPlacement placement;
    for (size_t i = 0; i < layout.runs.size() && i < layout.slices.size(); ++i) {
      if (!graphics::placeRun(layout, i, state, overlay.graphicsCrawlDistance, placement)) continue;
      const auto& slice = layout.slices[i];
      const auto destination = toRect(placement.destination);
      if (destination.width <= 0 || destination.height <= 0) continue;
      auto scissor = clip;
      if (placement.mask) {
        const auto bounds = toRect(*placement.mask);
        const float x = std::max(clip.x, bounds.x), y = std::max(clip.y, bounds.y);
        scissor = {x, y, std::min(clip.x + clip.width, bounds.x + bounds.width) - x,
                   std::min(clip.y + clip.height, bounds.y + bounds.height) - y};
      }
      if (scissor.width <= 0 || scissor.height <= 0) continue;
      float revealEdge[4];
      graphics::revealEdgeConstants(placement.edge, layout.width, layout.height, animated.x, animated.y,
                                    animated.width, animated.height, int(targetWidth_), int(targetHeight_), revealEdge);
      // #1420 focus pull: only a run blurring by at least kFocusBlurMinBlurPx
      // does any focus work; every other run takes the sharp draw below.
      if (compositor::focusBlurRuns(placement.blurPx) &&
          drawFocusRun(encoder, atlas, layout, i, placement, destination, scissor, alpha * float(placement.opacity),
                       revealEdge)) {
        composited = true;
        continue;
      }
      setScissorFromRect(encoder, scissor);
      setViewportFromRect(encoder, destination);
      setLayerConstants(encoder, layer, renderPlan, 0xffffffffu, alpha * float(placement.opacity),
                        float(slice.width) / layout.atlasWidth, float(slice.height) / layout.atlasHeight,
                        float(slice.x) / layout.atlasWidth, float(slice.y) / layout.atlasHeight, revealEdge);
      [encoder setRenderPipelineState:overlayPipeline_];
      [encoder setFragmentTexture:atlas atIndex:0];
      [encoder setFragmentSamplerState:sampler_ atIndex:0];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      composited = true;
    }
    return composited;
  }

  // #1420 focus pull (compositor/FocusBlur.h, MetalBackdropBlur::applyRun):
  // draws run `run` as a blur of its OWN atlas slice (never the target beneath
  // it). Metal cannot render while a compute pass reads, so, like
  // drawBackdrops, this ends `encoder`, encodes the blur and composite, and
  // continues in a fresh encoder that loads the target. False when the run
  // should draw sharp: nothing to blur (resolve declines), or the pass cannot
  // run, which also marks the frame `graphics-focus-unavailable`. Called only
  // while the run blurs.
  //
  // Coverage (carry T7-c1): Metal's sharp run draw is the full-screen triangle
  // clipped to a fractional viewport, so every edge, right and bottom included,
  // follows the pixel-centre rule; the composite's own centre test therefore
  // covers exactly its pixels and no D3D11-style viewport-scissor truncation
  // applies (measured: MetalFocusBlur.FocusPassHonoursTheMaskAndRevealEdge).
  bool drawFocusRun(id<MTLRenderCommandEncoder> __strong& encoder, id<MTLTexture> atlas,
                    const graphics::GraphicsRunLayout& layout, size_t run, const graphics::GraphicsRunPlacement& placement,
                    const compositor::LayerRect& destination, const compositor::LayerRect& scissor, float opacity,
                    const float revealEdge[4]) {
    compositor::FocusBlurDraw focus;
    if (!compositor::resolveFocusBlurDraw(layout, run, placement, destination, scissor, opacity, revealEdge, targetWidth_,
                                          targetHeight_, focus))
      return false;
    if (focus.bounds.empty()) return true;  // the sharp draw would cover no pixel either
    // A pass on the monitor queue uses the monitor queue's scratch (Stage 2 Task 4).
    MetalBackdropBlur& pass = encodingOnMonitorQueue_ ? monitorBackdropBlur_ : backdropBlur_;
    // Grows the scratch only for a secondary target larger than Program (once).
    if (!passCommandBuffer_ || !passTarget_ || !atlas || compositor::focusBlurUnavailableForTest() || !pass.ready() ||
        !pass.reserve(device_, targetWidth_, targetHeight_)) {
      focusFailedThisFrame_ = true;
      return false;
    }
    [encoder endEncoding];
    encoder = nil;
    const bool ok = pass.applyRun(passCommandBuffer_, atlas, passTarget_, focus);
    if (!ok) focusFailedThisFrame_ = true;
    MTLRenderPassDescriptor* next = [MTLRenderPassDescriptor renderPassDescriptor];
    next.colorAttachments[0].texture = passTarget_;
    next.colorAttachments[0].loadAction = MTLLoadActionLoad;
    next.colorAttachments[0].storeAction = MTLStoreActionStore;
    encoder = [passCommandBuffer_ renderCommandEncoderWithDescriptor:next];
    resetScissor(encoder);
    return ok;
  }

  void recordGraphicsSourceDraw(const VideoFrame& frame) {
    if (frame.participantId.size() > 512) return;
    for (size_t i = 0; i < graphicsSourceDrawCount_; ++i) {
      if (graphicsSourceDraws_[i].id != frame.participantId) continue;
      if (graphicsSourceDraws_[i].generation != frame.sourceGeneration) graphicsSourceDraws_[i].generation = 0;
      return;
    }
    if (graphicsSourceDrawCount_ < graphicsSourceDraws_.size()) {
      auto& draw = graphicsSourceDraws_[graphicsSourceDrawCount_++];
      draw.id = frame.participantId;
      draw.generation = frame.sourceGeneration;
    }
  }
  bool hasGraphicsSourceDraw(const std::string& id, uint64_t generation) const {
    for (size_t i = 0; i < graphicsSourceDrawCount_; ++i)
      if (graphicsSourceDraws_[i].id == id && graphicsSourceDraws_[i].generation == generation) return true;
    return false;
  }

  // One premultiplied (One, 1-SrcAlpha) draw of a prepared overlay texture
  // into `destination`, scissored to `clip`.
  void drawOverlayTexture(id<MTLRenderCommandEncoder> encoder,
                          const ResolvedLayer& layer,
                          const CompositorRenderPlan& renderPlan,
                          id<MTLTexture> texture,
                          const compositor::LayerRect& destination,
                          const compositor::LayerRect& clip,
                          float alpha) {
    setScissorFromRect(encoder, clip);
    setViewportFromRect(encoder, destination);
    setLayerConstants(encoder, layer, renderPlan, 0xffffffffu, alpha, 1.f, 1.f, 0.f, 0.f);
    [encoder setRenderPipelineState:overlayPipeline_];
    [encoder setFragmentTexture:texture atIndex:0];
    [encoder setFragmentSamplerState:sampler_ atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  }

  // ── members ────────────────────────────────────────────────────────────────

  std::map<std::string, id<MTLTexture>> gradeCurveTextures_;
  id<MTLTexture> gradeCurveTexture(const CompositorColorGrade& grade) {
    if (!grade.advanced || grade.advanced->bypass || grade.advanced->operations.empty()) return nil;
    const auto& key = grade.advanced->content;
    auto found = gradeCurveTextures_.find(key);
    if (found != gradeCurveTextures_.end()) return found->second;
    auto samples = compileGradeCurves(grade);
    auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG32Float width:16 height:32 mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeShared;
    id<MTLTexture> texture = [device_ newTextureWithDescriptor:desc];
    if (!texture) return nil;
    [texture replaceRegion:MTLRegionMake2D(0,0,16,32) mipmapLevel:0 withBytes:samples.data() bytesPerRow:16*2*sizeof(float)];
    if (gradeCurveTextures_.size() >= 64) gradeCurveTextures_.erase(gradeCurveTextures_.begin());
    gradeCurveTextures_.emplace(key, texture);
    return texture;
  }
  std::map<std::string,id<MTLTexture>> gradeCubeTextures_;
  id<MTLTexture> gradeCubeTexture(const CompositorColorGrade& grade, size_t index) {
    if (!grade.advanced || grade.advanced->bypass || index >= grade.advanced->operations.size()) return nil;
    const auto& cube = grade.advanced->operations[index].cube;
    if (!cube) return nil;
    const auto found = gradeCubeTextures_.find(cube->hash);
    if (found != gradeCubeTextures_.end()) return found->second;
    MTLTextureDescriptor* desc = [MTLTextureDescriptor new];
    desc.textureType = MTLTextureType3D; desc.pixelFormat = MTLPixelFormatRGBA32Float;
    desc.width = desc.height = desc.depth = cube->size; desc.mipmapLevelCount = 1;
    desc.usage = MTLTextureUsageShaderRead; desc.storageMode = MTLStorageModeShared;
    id<MTLTexture> texture = [device_ newTextureWithDescriptor:desc];
    if (!texture) return nil;
    [texture replaceRegion:MTLRegionMake3D(0,0,0,cube->size,cube->size,cube->size) mipmapLevel:0 slice:0 withBytes:cube->rgba.data() bytesPerRow:cube->size*16 bytesPerImage:cube->size*cube->size*16];
    if (gradeCubeTextures_.size() >= 64) gradeCubeTextures_.erase(gradeCubeTextures_.begin());
    gradeCubeTextures_.emplace(cube->hash,texture); return texture;
  }
  id<MTLDevice> device_ = nil;
  std::unique_ptr<compositor::MetalPixelBufferTextures> pixelBufferTextures_;
  id<MTLCommandQueue> queue_ = nil;
  id<MTLRenderPipelineState> solidPipeline_ = nil;
  id<MTLRenderPipelineState> texturedPipeline_ = nil;
  id<MTLRenderPipelineState> i420Pipeline_ = nil;
  id<MTLRenderPipelineState> overlayPipeline_ = nil;
  id<MTLSamplerState> sampler_ = nil;
  dispatch_semaphore_t inflight_ = dispatch_semaphore_create(3);
  // Stage 2 Task 4 (render thread unless noted): the buffered monitor passes.
  id<MTLCommandQueue> monitorQueue_ = nil;
  // Review round 1 (R-B4): one in-flight slot per monitor pass kind
  // (multiview, preview, sheet), each kMetalMonitorInflightPerKind deep.
  static int monitorKindIndex(MonitorPass pass) {
    return pass == MonitorPass::Multiview ? 0 : pass == MonitorPass::Preview ? 1 : 2;
  }
  std::array<dispatch_semaphore_t, 3> monitorInflight_{
      dispatch_semaphore_create(compositor::kMetalMonitorInflightPerKind),
      dispatch_semaphore_create(compositor::kMetalMonitorInflightPerKind),
      dispatch_semaphore_create(compositor::kMetalMonitorInflightPerKind)};
  bool monitorsUnwaited_ = false;              // latched by render(): buffer enabled and not failed
  // Published counters (R-B5): written on the render thread, read by
  // programBufferDiagnostics() on any thread. Relaxed atomics: no lock.
  std::array<std::atomic<std::uint64_t>, 3> monitorPassesSkipped_{};  // per kind: its slot busy, nothing encoded
  std::atomic<std::uint64_t> renderThreadGpuWaits_{0};  // waitUntilCompleted + blocking semaphore waits
  // R-B3: why a render went to program_ (render thread), and its skips by that reason.
  enum class FallbackReason : std::uint8_t { Untimed, Refused, GenerationChange, Count };
  bool programFallbackNonBlocking_ = false;
  FallbackReason programFallbackReason_ = FallbackReason::Untimed;
  bool programPassSkipped_ = false;
  std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(FallbackReason::Count)> renderPassesSkippedNoInflight_{};
  std::atomic<std::uint64_t> scratchUploadsTotal_{0};
  // Test seam (armMonitorPassHoldsForTest); never armed in the product.
  struct MonitorPassHolds {
    std::mutex mutex;
    std::atomic<bool> armed{false};
    std::deque<id<MTLSharedEvent>> events;
  };
  std::shared_ptr<MonitorPassHolds> monitorPassHolds_ = std::make_shared<MonitorPassHolds>();
  mutable std::unordered_map<std::string, int64_t> unmatchedLayerWarnings_;
  // Completion handlers (any thread): monitor passes completed (test observation).
  std::shared_ptr<std::atomic<uint64_t>> monitorPassesCompleted_ = std::make_shared<std::atomic<uint64_t>>(0);
  // Preview's render caller only try-locks this two-job mailbox. Published
  // texture ownership outlives a worker resize until its replacement is harvested.
  const std::shared_ptr<PreviewMailbox> previewMailbox_;
  std::thread previewWorker_;
  PreviewPublication previewPublished_;
  bool previewBuffered_ = false, previewActive_ = false;
  std::uint64_t previewBufferGeneration_ = 0, previewRevision_ = 0;
  int previewWidth_ = 0, previewHeight_ = 0;
  std::string previewScene_;
  PassTarget program_;
  // macOS Program buffer (S3). Gate and depth latched by configureProgramBuffer.
  // programBuffer_ is written by prepareProgramBuffer (startup) and by the
  // render thread's resize swap, always under bufferMutex_; the render thread
  // reads it without the lock (it is the only writer once the clock runs),
  // every other thread under it. Lock order: coreMutex -> bufferMutex_ -> the
  // buffer's leaf lock (and its take mutex); preparedMutex_ is never held with bufferMutex_.
  bool bufferEnabled_ = false;
  int requestedDepth_ = 3;
  int64_t productionAnchorNs_ = 0;  // render thread
  uint64_t programBufferGeneration_ = 0;  // render thread (startup: prepare): the newest generation started
  mutable std::mutex bufferMutex_;
  std::shared_ptr<compositor::MetalProgramBuffer> programBuffer_;
  uint64_t bufferGeneration_ = 0;  // bufferMutex_: programBuffer_'s generation (reported when it is null)
  std::vector<std::shared_ptr<compositor::MetalProgramBuffer>> retiring_;  // bufferMutex_: beginStop()ped, finishStop pending
  ProgramBufferDiagnostics retiredTotals_;  // bufferMutex_: final counters of every retired generation
  // bufferMutex_: the retired generations' miss reasons (Task 7 reports them).
  std::array<std::uint64_t, static_cast<std::size_t>(core::ProgramMissReason::Count)> retiredMisses_{};
  core::WakeLatenessStats retiredWake_;  // bufferMutex_: wake lateness of every retired generation
  // Shared by every generation (set at creation, before its thread logs): one
  // host-sleep line per sleep and one refused-policy line per process.
  const std::shared_ptr<compositor::MetalProgramBuffer::LogKeys> logKeys_ = compositor::MetalProgramBuffer::makeLogKeys();
  std::vector<std::shared_ptr<compositor::MetalProgramBuffer>> retiredProgramBuffers_;  // startup re-prepare only
  // Resize (render thread unless noted).
  bool resizePending_ = false;
  int64_t lastTimedSlot_ = -1;
  int64_t lastTimedAnchorNs_ = 0;
  std::atomic<bool> preparedReady_{false};
  std::atomic<bool> failNextPreparationForTest_{false};  // test seam
  std::mutex preparedMutex_;  // the preparer's result
  std::shared_ptr<compositor::MetalProgramBuffer> preparedBuffer_;
  std::string preparedError_;
  // bufferMutex_: retired generations' delivered, untaken frames, BY REFERENCE
  // (copied and destroyed only outside the lock).
  std::deque<compositor::MetalProgramBuffer::DeliveredRef> carryover_;
  std::size_t carryoverCapForTest_ = 0;  // test seam (bufferMutex_)
  // create() never starts once shutdown began (stopProgramBuffers sets it under createMutex_).
  std::mutex createMutex_;
  bool shutdownBegun_ = false;
  JobWorker preparer_;
  JobWorker retirer_;
  PassTarget slotTarget_;  // a view of the current slot; owns nothing (never release()d)
  compositor::BufferedLiveReads bufferedLiveReads_;  // render thread (test observation)
  PassTarget* programTarget_ = &program_;
  PassTarget multiview_;
  PassTarget preview_;
  PassTarget sourceSheet_;  // Sources Phase 2 (S6)
  MonitorSurface multiviewSurface_, previewSurface_, sheetSurface_;  // Stage 2 Task 4
  // Canvas dims the draw helpers are currently pointed at (the program pass's
  // dims except inside a secondary pass, which saves/restores them).
  int targetWidth_ = 0;
  int targetHeight_ = 0;
  std::atomic<bool> pipelineReady_{false};
  std::mutex pipelineInitMutex_;
  bool pipelineFailed_ = false;  // guarded by pipelineInitMutex_
  bool tilesEffectsAvailable_ = true;
  std::string pipelineError_;
  int64_t frameNumber_ = 0;
  int64_t productionSlot_ = -1;  // render thread
  int64_t programTick_ = 0;
  // QA Program counter: latched once when the compositor is created, compared
  // as a string. No setting, wire field or control action reaches it.
  static bool latchQaCounter() {
    const char* raw = std::getenv("COREVIDEO_QA_PROGRAM_COUNTER");
    const bool on = raw != nullptr && std::string_view(raw) == "1";
    if (on) ::corevideo::core::nativeLogf("[delivery-counter] QA synthetic pixel markers enabled\n");
    return on;
  }
  const bool qaCounter_ = latchQaCounter();
  ResolvedLayer qaCounterLayer_;
  CompositorRenderPlan qaCounterPlan_;
  uint64_t fullTickCounter_ = 0;
  id<MTLTexture> previewScaleTex_ = nil;
  int previewScaleWidth_ = 0;
  int previewScaleHeight_ = 0;
  EncoderSlot encRing_[kEncoderRingSize];
  int encRingWidth_ = 0;
  int encRingHeight_ = 0;
  int encNext_ = 0;
  std::atomic<int> encRingState_{kEncRingNone};
  std::thread encRingThread_;
  std::atomic<bool> encExporting_{false};
  std::atomic<std::int64_t> encShed_{0};
  id<MTLTexture> tapTex_ = nil;
  int tapWidth_ = 0;
  int tapHeight_ = 0;
  std::thread tapThread_;
  std::atomic<bool> tapStop_{false};
  dispatch_semaphore_t tapWake_ = nil;
  std::mutex tapMutex_;
  std::vector<uint8_t> tapPublished_;
  uint64_t tapPublishedGeneration_ = 0;
  uint64_t tapConsumedGeneration_ = 0;
  std::vector<uint8_t> readbackBgra_;
#if COREVIDEO_WITH_MAC_VIRTUALCAM
  id<MTLComputePipelineState> vcamPipeline_ = nil;
  id<MTLBuffer> vcamBuffers_[kVcamBufferCount] = {};
  std::atomic<int> vcamPrepState_{kVcamPrepNotStarted};
  std::thread vcamPrepThread_;
  std::shared_ptr<VcamTapShared> vcamShared_ = std::make_shared<VcamTapShared>();
  std::thread vcamThread_;
  std::atomic<bool> vcamMirror_{false};
  std::atomic<bool> vcamSinkPresent_{false};
  std::mutex vcamSinkMutex_;
  VcamFrameSink vcamSink_;
  IdentifiedVcamFrameSink identifiedVcamSink_;
#endif
  std::unordered_map<std::string, SourceTex> sourceTextures_;
  // Task 9b source upload ring (render thread): the write sequence that orders
  // slots by age, and how often the ring had to grow or wait for the GPU.
  uint64_t sourceUploadSeq_ = 0;
  uint64_t sourceRingWaits_ = 0;
  uint64_t sourceRingGrows_ = 0;
  std::unique_ptr<MetalGradePreview> gradePreview_;
  CompositorSourceTexStats stats_;
  // Task 9 instrumentation. The pass renderPassInto is drawing (tags uploads
  // and per-pass detail), the current pass's upload time, and the GPU time the
  // completed handlers record (shared: a handler can outlive a pass).
  MonitorPass currentPass_ = MonitorPass::Program;
  std::int64_t passUploadNs_ = 0;
  struct GpuPassTimes {
    std::atomic<uint64_t> programNs{0};
    std::atomic<uint64_t> programBuffers{0};
    std::atomic<uint64_t> multiviewNs{0};
    std::atomic<uint64_t> multiviewBuffers{0};
  };
  std::shared_ptr<GpuPassTimes> gpuPassTimes_ = std::make_shared<GpuPassTimes>();
  // Previous ready raster per holdLastRaster layer (bridged texture pointer
  // kept alive by the raster lease stored beside it).
  compositor::OverlayRasterRetention<const void> retainedOverlayRasters_;
  // Program pass only: where drawLayer pushes graphics facts (null otherwise).
  ProgramFrame* traceFrame_ = nullptr;
  // Fixed-size per-pass record of drawn sources (no per-tick allocation once
  // each slot's id string has capacity), D3D11 graphicsSourceDraws_ parity.
  struct GraphicsSourceDraw { std::string id; uint64_t generation = 0; };
  std::array<GraphicsSourceDraw, 256> graphicsSourceDraws_;
  size_t graphicsSourceDrawCount_ = 0;
  // Last member: its preparation worker joins first on destruction. It holds
  // its own strong device reference per request, so device_ order is moot.
  CoreTextOverlayRaster overlayRaster_;
  MetalBackdropBlur backdropBlur_;
  MetalBackdropBlur monitorBackdropBlur_;  // Stage 2 Task 4: scratch for passes on monitorQueue_
  bool encodingOnMonitorQueue_ = false;    // render thread: a monitor pass is encoding on monitorQueue_
  // Stage 2 Task 5 (render thread): the monitor read the pass being encoded
  // began, and the identity and age of the last image the PGM cell drew (kept
  // for diagnostics; not published).
  std::optional<compositor::MetalProgramBuffer::MonitorImage> pendingMonitorRead_;
  std::uint64_t lastPgmCellSequence_ = 0;
  std::atomic<std::int64_t> lastPgmCellAge100ns_{0};  // published as pgmCellAgeMs (R-B5)
  std::atomic<bool> pgmCellAgeMeasured_{false};       // the last multiview pass drew a picture
  bool pgmCellDrawnThisPass_ = false;                 // render thread
  bool backdropFailedThisFrame_ = false;
  bool fitBlurFailedThisFrame_ = false;  // #1383, reported like backdropFailedThisFrame_
  bool focusFailedThisFrame_ = false;    // #1420, reported like backdropFailedThisFrame_
  id<MTLCommandBuffer> passCommandBuffer_ = nil;  // set only inside renderPassInto
  id<MTLTexture> passTarget_ = nil;
};

}  // namespace

std::unique_ptr<ICompositor> createMetalCompositor() {
  return std::make_unique<MetalCompositor>();
}

}  // namespace corevideo::modules

namespace corevideo::compositor {

MetalSourceRingDiagnostics metalSourceRingForTest(modules::ICompositor& compositor, const std::string& participantId) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->sourceRingDiagnosticsForTest(participantId) : MetalSourceRingDiagnostics{};
}

std::function<void()> stallMetalCompositorQueueForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->stallQueueForTest() : std::function<void()>{};
}

std::function<void()> stallMetalMonitorQueueForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->stallMonitorQueueForTest() : std::function<void()>{};
}

std::uint64_t metalPreviewSubmissionsForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->previewSubmissionsForTest() : 0;
}

std::uint64_t metalPreviewPublicationsForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->previewPublicationsForTest() : 0;
}

bool metalPreviewWorkerExitedForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal && metal->previewWorkerExitedForTest();
}

MetalMonitorResources metalMonitorResourcesForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->monitorResourcesForTest() : MetalMonitorResources{};
}

void armMetalMonitorPassHoldsForTest(modules::ICompositor& compositor, bool armed) {
  if (auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor)) metal->armMonitorPassHoldsForTest(armed);
}

bool releaseOldestMetalMonitorPassHoldForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal && metal->releaseOldestMonitorPassHoldForTest();
}

std::uint64_t metalRenderThreadGpuWaitsForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->renderThreadGpuWaitsForTest() : 0;
}

std::uint64_t metalMonitorPassesSkippedForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->monitorPassesSkippedForTest() : 0;
}

bool waitForMonitorPassesForTest(modules::ICompositor& compositor, std::uint64_t completed, int timeoutMs) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal && metal->waitForMonitorPassesForTest(completed, timeoutMs);
}

BufferedLiveReads bufferedLiveReadsForTest(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal ? metal->bufferedLiveReadsSnapshotForTest() : BufferedLiveReads{};
}

std::shared_ptr<MetalProgramBuffer> MetalProgramBufferTestAccess::of(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  if (!metal) return nullptr;
  modules::ProgramBufferLock guard(metal->bufferMutex_);
  return metal->programBuffer_;
}

bool MetalProgramBufferTestAccess::holdingAdapterBufferLock() { return modules::tHoldingProgramBufferLock; }

void MetalProgramBufferTestAccess::setCarryoverCapForTest(modules::ICompositor& compositor, std::size_t cap) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  if (!metal) return;
  modules::ProgramBufferLock guard(metal->bufferMutex_);
  metal->carryoverCapForTest_ = cap;
}

bool MetalProgramBufferTestAccess::resizePrepared(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  return metal && metal->preparedReady_.load(std::memory_order_acquire);
}

void MetalProgramBufferTestAccess::failNextPreparation(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  if (metal) metal->failNextPreparationForTest_.store(true, std::memory_order_release);
}

std::uint64_t MetalProgramBufferTestAccess::missesOf(modules::ICompositor& compositor, core::ProgramMissReason reason) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  if (!metal) return 0;
  modules::ProgramBufferLock guard(metal->bufferMutex_);
  const auto index = static_cast<std::size_t>(reason);
  std::uint64_t total = metal->retiredMisses_[index];
  if (metal->programBuffer_) total += metal->programBuffer_->scheduleCounters().misses[index];
  for (const auto& retiring : metal->retiring_) total += retiring->scheduleCounters().misses[index];
  return total;
}

core::WakeLatenessStats MetalProgramBufferTestAccess::wakeLatenessOf(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  if (!metal) return {};
  modules::ProgramBufferLock guard(metal->bufferMutex_);
  return metal->wakeLatenessLocked();
}

core::WakeLatenessStats MetalProgramBufferTestAccess::retiredWakeLatenessOf(modules::ICompositor& compositor) {
  auto* metal = dynamic_cast<modules::MetalCompositor*>(&compositor);
  if (!metal) return {};
  modules::ProgramBufferLock guard(metal->bufferMutex_);
  return metal->retiredWake_;
}

void MetalProgramBufferTestAccess::addGenerationDiagnostics(modules::ProgramBufferDiagnostics& into,
                                                            const modules::ProgramBufferDiagnostics& from,
                                                            bool fromIsOlder) {
  modules::MetalCompositor::addCounters(into, from,
                                        fromIsOlder ? modules::MetalCompositor::Generation::Older
                                                    : modules::MetalCompositor::Generation::Newer);
}

}  // namespace corevideo::compositor

#else  // gate

#include <memory>

#include "modules/Interfaces.h"
#include "modules/MonitorFrameAdmission.h"

namespace corevideo::modules {

std::unique_ptr<ICompositor> createMetalCompositor() {
  return nullptr;
}

}  // namespace corevideo::modules

#include "compositor/MetalCompositorTestHooks.h"

namespace corevideo::compositor {
void setMetalTiledSourceUploadsForTest(bool) {}
MetalSourceRingDiagnostics metalSourceRingForTest(modules::ICompositor&, const std::string&) { return {}; }
std::function<void()> stallMetalCompositorQueueForTest(modules::ICompositor&) { return {}; }
BufferedLiveReads bufferedLiveReadsForTest(modules::ICompositor&) { return {}; }
std::function<void()> stallMetalMonitorQueueForTest(modules::ICompositor&) { return {}; }
std::uint64_t metalPreviewSubmissionsForTest(modules::ICompositor&) { return 0; }
std::uint64_t metalPreviewPublicationsForTest(modules::ICompositor&) { return 0; }
bool metalPreviewWorkerExitedForTest(modules::ICompositor&) { return false; }
MetalMonitorResources metalMonitorResourcesForTest(modules::ICompositor&) { return {}; }
void armMetalMonitorPassHoldsForTest(modules::ICompositor&, bool) {}
bool releaseOldestMetalMonitorPassHoldForTest(modules::ICompositor&) { return false; }
std::uint64_t metalRenderThreadGpuWaitsForTest(modules::ICompositor&) { return 0; }
std::uint64_t metalMonitorPassesSkippedForTest(modules::ICompositor&) { return 0; }
bool waitForMonitorPassesForTest(modules::ICompositor&, std::uint64_t, int) { return false; }
}  // namespace corevideo::compositor

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL
