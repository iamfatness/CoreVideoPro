#include "graphics/GraphicsCrawl.h"
#include "modules/GraphicsRehearsalPlan.h"
#include "graphics/GraphicsTemplateDraft.h"
#include "compositor/AdvancedGrade.h"
#include "core/FrameAllocation.h"
#include "core/BoundedAsyncLog.h"
#include "modules/Interfaces.h"
#include "modules/CpuPreparationSelection.h"
#include "modules/PreparedProgramComposition.h"

// The GPU compositor is intentionally a dev-machine adapter. COREVIDEO_STUB
// builds must stay portable and resolve this factory to nullptr unless all
// three gates are explicit: non-stub, dev adapters, and D3D11.
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d2d1.h>
#include <d3d11.h>
#include <d3d11_4.h>  // ID3D11Multithread (thread-safe immediate context)
#include <d3dcompiler.h>
#include <dwrite.h>
#include <dxgi.h>
#include <wincodec.h>

#include "compositor/ComPtrLite.h"
#include "compositor/CompositorLayout.h"
#include "compositor/CompositorFaultInjection.h"  // test-only monitor-pass stall seam (G2)
#include "compositor/CompositorOverlayRaster.h"  // extracted DirectWrite/WIC/D2D overlay raster
#include "compositor/OverlayRasterRetention.h"  // #1073: last ready raster per name-line layer
#include "compositor/TilesDecorationParams.h"
#include "compositor/CompositorShaders.h"  // extracted HLSL shader sources + pure shader/format helpers
#include "compositor/D3DGradeScopes.h"
#include "compositor/D3D11BackdropBlur.h"  // P9 true backdrop blur ("glass")
#include "compositor/FitBlur.h"            // #1383 Fit + blur (the same blur, confined to a layer box)
#include "compositor/FocusBlur.h"          // #1420 focus pull (the same blur, one run's own atlas slice)
#include "modules/OverlayTileRaster.h"
#include "modules/ProgramFramePreview.h"
#include "modules/VirtualCameraFrame.h"  // nv12FrameSize (vcam tap NV12 buffer layout)
#include "modules/ProgramBufferDepth.h"
#include "modules/D3DProgramBuffer.h"
#include "modules/D3DOutputWatermark.h"  // trial output watermark stage (Task 7)
#include "modules/D3DProgramCopyOwner.h"
#include "modules/ProgramMonitorDispatch.h"
#include "modules/D3DDecoupledExport.h"
#include "modules/MultiviewEncodeTap.h"  // remote multiview spike: encoder export
#include "modules/MultiviewEncodeTapSet.h"  // the one exporter of the owner's encode taps
#include "modules/D3D11CompositorTestSeams.h"
#include "modules/D3DGraphicsKeyTap.h"  // NDI graphics key: off-thread straight-alpha readback
#include "modules/GraphicsKeyPixels.h"  // which layers are key content
#include "modules/GraphicsKeyPreview.h"  // Studio key preview: lease cadence
#include "modules/BoundedResourceRetirement.h"
#include "modules/MonitorRenderWorker.h"
#include "modules/MonitorFrameAdmission.h"
#include "modules/ProgramSourceAdmission.h"
#include "core/DeliveryTrace.h"
#include "core/RenderTickPhases.h"
#include "modules/D3DVideoFrame.h"
#include "modules/D3DI420VideoFrame.h"
#include "modules/DeliveryCounterPattern.h"

#include <algorithm>
#include <deque>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <sstream>
#include <utility>
#include <stdexcept>

namespace corevideo::modules {
namespace {

// failMonitorBackendsAfterClaimForTest: monitor backends left to fail right after claiming.
std::atomic<int> gMonitorBackendFaultsForTest{0};

// NOTE: ComPtrLite (the move-only COM RAII wrapper) now lives in
// compositor/ComPtrLite.h so it is shared with CompositorOverlayRaster. The
// UTF-8->UTF-16 widenUtf8 and d2dColorFromArgb helpers moved with the overlay
// raster into CompositorOverlayRaster.cpp (their only callers). Move-only.

// NOTE: The HLSL shader source strings (kCompositor*Shader / kVcamNv12*Shader),
// the LayerShaderConstants cbuffer layout, the YuvShaderParams descriptor +
// yuvShaderParamsForFrame / applyYuvParams helpers, and the compileShader
// wrapper now live in compositor/CompositorShaders.h so the shader-string
// cluster is a self-contained unit (move-only refactor, no behavior change).
// They keep their exact names and namespace (corevideo::modules), so references
// below are unchanged.

// A frame is drawable when it carries either decoded BGRA pixels or raw I420
// planes (the GPU converts the latter in-shader).
bool frameHasContent(const VideoFrame& frame) {
  return frame.hasContent();
}

// True when a color grade is a no-op (every axis neutral). The per-participant
// export path uses this to keep its fast copy for the common ungraded source and
// only pay the extra shader pass when a grade actually needs to be baked in.
bool gradeIsIdentity(const CompositorColorGrade& grade) {
  return colorGradeIsIdentity(grade);
}

uint32_t rgbaToSignature(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

std::string handleToHex(HANDLE handle) {
  if (!handle) {
    return {};
  }
  std::ostringstream stream;
  stream << "0x" << std::hex << std::uppercase << reinterpret_cast<uintptr_t>(handle);
  return stream.str();
}

// CPU wall time around API calls only: this does not measure GPU completion or
// presentation deadlines. Disabled scopes never read the clock.
struct CpuStageScope {
  using Clock = std::chrono::steady_clock;
  long long* sum;
  Clock::time_point start{};
  CpuStageScope(bool enabled, long long& target) : sum(enabled ? &target : nullptr) {
    if (sum) start = Clock::now();
  }
  ~CpuStageScope() {
    if (sum) *sum += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
  }
};

class D3D11Compositor final : public ICompositor {
  friend MonitorBackendForTest corevideo::modules::createD3D11MonitorBackendForTest(
      std::shared_ptr<MultiviewEncodeTapSet>);

 public:
  D3D11Compositor(ComPtrLite<ID3D11Device> device, ComPtrLite<ID3D11DeviceContext> context,
                  bool isolateMonitors = false, bool monitorBackend = false, bool enableGpuIngress = false,
                  std::string selectionSource = "constructor", std::string requestedMode = {},
                  bool prepareCpuSources = false, std::shared_ptr<MultiviewEncodeTapSet> encodeTaps = nullptr)
      : device_(std::move(device)), context_(std::move(context)), monitorBackend_(monitorBackend),
        monitorSelectionSource_(std::move(selectionSource)),
        monitorRequestedMode_(requestedMode.empty() ? (isolateMonitors ? "isolated" : "inline") : std::move(requestedMode)) {
    initializePipeline();
    // CVP Remote encode taps (MultiviewEncodeTapSet.h). An owner keeps the set its setters write.
    // Exactly one compositor claims it and exports the taps: the owner when monitors run inline,
    // else the isolated monitor backend that draws the multiview (handed the set below). The owner
    // of isolated monitors never claims it, so two compositors cannot publish to one tap.
    // The claim is a member: a constructor that throws after this line releases it, so a rebuilt
    // backend can claim the set again. Adoption has one point per thread: render() on an inline
    // owner, the monitor worker's maintenance on a backend.
    if (!monitorBackend) encodeTaps_ = std::make_shared<MultiviewEncodeTapSet>();
    if (isolateMonitors) encodeTaps_->noteNoExporter("the monitor renderer has not started");
    claimEncodeTaps(monitorBackend ? encodeTaps : (isolateMonitors ? nullptr : encodeTaps_));
    adoptsEncodeTapsInRender_ = !monitorBackend && encodeTapClaim_;
    if (monitorBackend && gMonitorBackendFaultsForTest.load() > 0 && gMonitorBackendFaultsForTest.fetch_sub(1) > 0)
      throw std::runtime_error("monitor backend failed after claiming its encode taps (test fault)");
    const char* counterPattern = std::getenv("COREVIDEO_QA_PROGRAM_COUNTER");
    if (counterPattern && std::string(counterPattern) == "1") {
      if (FAILED(context_->QueryInterface(IID_PPV_ARGS(qaCounterContext_.put()))))
        throw std::runtime_error("QA counter requires D3D11.1 ClearView");
      core::nativeLogf("[delivery-counter] QA synthetic pixel markers enabled\n");
    }
    const char* gpuCapture = std::getenv("COREVIDEO_GPU_CAPTURE");
    const bool cpuPreparation = cpuPreparationEnabled(prepareCpuSources);
    strictCpuSources_ = cpuPreparation && !monitorBackend;
    const char* budget = std::getenv("COREVIDEO_PREPARE_PROGRAM_WITHIN_BUDGET");
    sourceBudgetEnabled_ = strictCpuSources_ && (!budget || std::string(budget) != "0");
    if (enableGpuIngress || (gpuCapture && std::string(gpuCapture) == "1") ||
        cpuPreparation) {
      gpuConsumer_ = D3DVideoConsumers::add(device_.get(), monitorBackend);
    }
    // Graphics read immutable textures even when source GPU ingress is off.
    // Allocate completion queries before production, independently of ingest.
    gpuReadLeases_ = std::make_unique<D3DVideoReadLeases>(device_.get(), context_.get());
    if (isolateMonitors || !monitorBackend) {
      ComPtrLite<IDXGIDevice> dxgi;
      auto adapter = std::make_shared<ComPtrLite<IDXGIAdapter>>();
      if (FAILED(device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put()))) ||
          FAILED(dxgi->GetAdapter(adapter->put()))) throw std::runtime_error("monitor adapter unavailable");
      // Backend initialization, all immediate-context calls and destruction run
      // on this worker. Never fall back to synchronous monitor work on Program.
      auto backend = std::make_shared<std::unique_ptr<D3D11Compositor>>();
      MonitorRenderWorker::Render renderMonitor =
          [adapter, backend, gpuIngress = gpuConsumer_ != nullptr || isolateMonitors,
           taps = isolateMonitors ? encodeTaps_ : nullptr](const MonitorRenderRequest& request) {
            if (!*backend) {
              try {
                ComPtrLite<ID3D11Device> device;
                ComPtrLite<ID3D11DeviceContext> context;
                if (FAILED(D3D11CreateDevice(adapter->get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                    device.put(), nullptr, context.put()))) throw std::runtime_error("monitor device unavailable");
                *backend = std::make_unique<D3D11Compositor>(std::move(device), std::move(context), false, true, gpuIngress,
                                                             "constructor", std::string{}, false, taps);
              } catch (const std::exception& error) {
                // Remote video fails with this reason (no-multiview-exporter), never a silent wait.
                if (taps) taps->noteNoExporter(std::string("the monitor renderer could not start: ") + error.what());
                throw;
              }
            }
            return (*backend)->renderMonitorBatch(request);
          };
      // Register the monitor device even before a capture has its first private
      // monitor copy; otherwise admission and device creation wait on each other.
      if (isolateMonitors) {
        auxiliaryMonitorWorker_ = std::make_unique<MonitorRenderWorker>(renderMonitor, [renderMonitor] {
          MonitorRenderRequest warm;
          warm.sequence = -1; warm.multiviewActive = warm.previewActive = true;
          warm.programCopyPrepared = true;
          warm.multiviewPlan.skipCpuReadback = warm.previewPlan.skipCpuReadback = true;
          renderMonitor(warm);
        }, [backend] {
          MonitorRenderWorker::MaintenanceResult result;
          if (*backend && (*backend)->gpuReadLeases_)
            result.pending = (*backend)->gpuReadLeases_->retire();
          // The backend's one encode-tap adoption point: after every batch, and when the owner
          // wakes this worker on a change, so an idle monitor wall still retires a removed or
          // replaced tap's export.
          if (*backend && (*backend)->adoptEncodeTaps()) result.pending = true;
          return result;
        }, true, MonitorRenderWorker::DeadlineRole::Monitor);
        auto copyOwner = std::make_shared<std::unique_ptr<D3DProgramCopyOwner>>();
        auto* auxiliary = auxiliaryMonitorWorker_.get();
        monitorWorker_ = std::make_unique<MonitorRenderWorker>(
            [this, copyOwner, auxiliary](const MonitorRenderRequest& request) {
          if (!*copyOwner) throw std::runtime_error("Program copy owner unavailable");
          auto copied = (*copyOwner)->copy(request);
          if (request.programCopyOnly && !request.cancelled()) {
            auto joined = programMonitorDispatch_.offer(request.programCopySlot, std::move(copied), true);
            if (joined.superseded) auxiliary->refuse();
            if (joined.ready) auxiliary->submit(std::move(*joined.ready));
          } else if (!request.programCopyOnly) auxiliary->submit(std::move(copied));
          MonitorRenderResult result;
          result.programDisplayReader = (*copyOwner)->observation();
          return result;
        }, [copyOwner, adapter, auxiliary] {
          if (!auxiliary->waitForInitialization(std::chrono::seconds(2)))
            throw std::runtime_error("monitor renderer initialization failed");
          *copyOwner = std::make_unique<D3DProgramCopyOwner>(adapter->get());
        }, [copyOwner] {
          MonitorRenderWorker::MaintenanceResult result;
          if (*copyOwner) {
            result.pending = (*copyOwner)->retire();
            result.programDisplay = (*copyOwner)->observation();
          }
          return result;
        }, false, MonitorRenderWorker::DeadlineRole::ProgramCopy);
        core::nativeLogf("[monitor-worker] isolation=enabled pending_capacity=1\n");
      }
      if (!monitorBackend) {
        auto gradeBackend = std::make_shared<std::unique_ptr<D3D11Compositor>>();
        gradeWorker_ = std::make_unique<MonitorRenderWorker>(
            [adapter, gradeBackend](const MonitorRenderRequest& request) {
          if (request.gradePreviews.empty()) {
            gradeBackend->reset(); // release devices/exports on their owner, never Program
            return MonitorRenderResult{};
          }
          if (!*gradeBackend) {
            ComPtrLite<ID3D11Device> device;
            ComPtrLite<ID3D11DeviceContext> context;
            if (FAILED(D3D11CreateDevice(adapter->get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                device.put(), nullptr, context.put()))) throw std::runtime_error("grade device unavailable");
            *gradeBackend = std::make_unique<D3D11Compositor>(std::move(device), std::move(context), false, true, true);
          }
          return (*gradeBackend)->renderGradeBatch(request);
        });
      }
    }
  }

  ~D3D11Compositor() override {
    stopProgramDelivery();
    gradeWorker_.reset();
    monitorWorker_.reset();
    auxiliaryMonitorWorker_.reset();  // the monitor backend withdraws its own encode exports
    withdrawEncodeTapExports();
    if (pendingComposition_) pendingComposition_->buffer->cancelComposition(pendingComposition_->reservation);
    pendingComposition_.reset();
    gpuReadLeases_.reset();
    { std::lock_guard<std::mutex> lock(programBufferMutex_); programBuffer_.reset(); retiringProgramBuffers_.clear(); }
    servingProgramFrames_.store(0, std::memory_order_relaxed);
    waitForResizeWorkers();
    reapProgramBufferRetirements(true);  // #1729: a replaced Program buffer released off the render thread
    releaseGraphicsKey();
    reapGraphicsKeyRetirements(true);  // #1720: a tap retired mid-build finishes before the device goes
    stopVcamTap();
  }

  void stopProgramDelivery() override {
    // Render production has ceased. Stop the scheduled consumer before monitor
    // cleanup can wait, without releasing textures those owners may still hold.
    nextProgramBufferAttempt_ = {};
    std::shared_ptr<D3DProgramBuffer> buffer;
    {
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      programBufferFailure_.reset();
      buffer = programBuffer_;
    }
    if (buffer) buffer->stop();
    for (const auto& retiring : retiringProgramBuffersCopy()) retiring->stop();
    if (pendingComposition_ && pendingComposition_->buffer != buffer)
      pendingComposition_->buffer->stop();
  }

  std::string rendererName() const override { return "d3d11"; }
  RendererAdapter rendererAdapter() const override { return rendererAdapter_; }
  void setRendererAdapter(RendererAdapter adapter) { rendererAdapter_ = std::move(adapter); }
  // The monitor backend never hands its device out: browser frames reach it as
  // monitorGpuPixels (BrowserFrameRingReader.h).
  std::shared_ptr<D3DVideoConsumer> programVideoConsumer() const override {
    return gpuConsumer_ && !gpuConsumer_->monitor ? gpuConsumer_ : nullptr;
  }
  bool supportsGraphicsInstances() const override { return true; }
  bool supportsGradePreview() const override { return gradeWorker_ != nullptr; }
  void submitGradePreviews(MonitorRenderRequest request) override {
    if (!gradeWorker_) return;
    prepareMonitorFrames(request);
    gradeWorker_->submit(std::move(request));
  }
  std::shared_ptr<const MonitorRenderResult> latestGradePreviews() const override {
    return gradeWorker_ ? gradeWorker_->latest() : nullptr;
  }
  MonitorRenderDiagnostics gradePreviewDiagnostics() const override {
    return gradeWorker_ ? gradeWorker_->diagnostics() : MonitorRenderDiagnostics{};
  }
  bool hasIsolatedMonitors() const override { return monitorWorker_ != nullptr; }
  void submitMonitors(MonitorRenderRequest request) override {
    if (!monitorWorker_) return;
    request.captureSlot = programProductionSlot_;
    request.captureAnchorNs = programProductionAnchorNs_;
    request.producerStartedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    prepareMonitorFrames(request);
    request.producerPreparedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (earlyProgramCopySlot_ >= 0 && earlyProgramCopySlot_ == programProductionSlot_ && request.multiviewActive) {
      request.bufferedProgram = programBufferFrames() > 0;
      auto joined = programMonitorDispatch_.offer(earlyProgramCopyKey_, std::move(request), false);
      if (joined.superseded) auxiliaryMonitorWorker_->refuse();
      if (joined.ready) auxiliaryMonitorWorker_->submit(std::move(*joined.ready));
    } else {
      programMonitorDispatch_.discardThrough(earlyProgramCopyKey_);
      prepareProgramCopy(request);
      monitorWorker_->submit(std::move(request));
    }
  }
  void beginMonitorTick(bool multiviewActive) override {
    earlyProgramCopySlot_ = -1;
    if (!multiviewActive) programMonitorDispatch_.discardThrough(earlyProgramCopyKey_);
    if (!monitorWorker_ || !multiviewActive || programProductionSlot_ < programBufferFrames() + 1) return;
    MonitorRenderRequest request;
    request.sequence = programProductionSlot_;
    request.programCopySlot = ++earlyProgramCopyKey_;
    request.multiviewActive = request.programCopyOnly = true;
    request.producerStartedNs = request.producerPreparedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    prepareProgramCopy(request);
    if (!request.acquireDeliveredProgram) return;
    earlyProgramCopySlot_ = programProductionSlot_;
    monitorWorker_->submit(std::move(request));
  }
  void prepareProgramCopy(MonitorRenderRequest& request) {
    request.bufferedProgram = programBufferFrames() > 0;
    request.programDisplayOffset100ns = 0;
    if (programProductionSlot_ >= 0 && programProductionAnchorNs_ > 0) {
      const int depth = programBufferFrames();
      const core::ProgramPlayoutTimeline timeline(depth, programProductionAnchorNs_);
      request.programDisplayTargetNs = timeline.deadlineNs(programProductionSlot_ - depth);
      request.programDisplayDeadlineNs = timeline.deadlineNs(programProductionSlot_ - depth + 1);
    }
    if (auto buffer = currentProgramBuffer(); buffer && request.multiviewActive) {
      buffer->multiview(request.deliveredProgram, request.deliveredProgramOwner, programProductionSlot_, false, D3DProgramBuffer::DisplaySlot::Current);
      if (programProductionSlot_ >= programBufferFrames() && request.programDisplayDeadlineNs > 0)
        request.acquireDeliveredProgram = [buffer, slot = programProductionSlot_](auto& texture, auto& owner) {
          return buffer->multiview(texture, owner, slot, true, D3DProgramBuffer::DisplaySlot::Current);
        };
    }
  }
  std::shared_ptr<const MonitorRenderResult> latestMonitors() const override {
    auto result = auxiliaryMonitorWorker_ ? auxiliaryMonitorWorker_->latest() : nullptr;
    const auto copy = monitorWorker_ ? monitorWorker_->latest() : nullptr;
    if (result && copy) {
      auto combined = std::make_shared<MonitorRenderResult>(*result);
      combined->programDisplayReader = copy->programDisplayReader;
      return combined;
    }
    return result;
  }
  MonitorRenderDiagnostics monitorDiagnostics() const override {
    auto result = auxiliaryMonitorWorker_ ? auxiliaryMonitorWorker_->diagnostics() : MonitorRenderDiagnostics{};
    if (monitorWorker_) {
      const auto copy = monitorWorker_->diagnostics();
      result.failed += copy.failed;
      if (copy.readiness != "ready") { result.readiness = copy.readiness; result.failureReason = copy.failureReason; }
    }
    result.requestedMode = monitorRequestedMode_;
    result.effectiveMode = monitorWorker_ ? "isolated" : "inline";
    result.selectionSource = monitorSelectionSource_;
    if (!monitorWorker_) result.readiness = "ready";
    if (monitorRequestedMode_ == "invalid") result.failureReason = "invalid-monitor-override";
    return result;
  }
  void configureProgramBuffer(int frames) override { requestedProgramFrames_.store(normalizedProgramBufferFrames(frames)); }
  void prepareProgramBuffer(int width, int height) override {
    // JsonRpcServer prewarms before creating the render worker. Once it
    // starts, only that worker creates or retries the Program buffer. Cold
    // device, texture and shader creation must not consume slot zero's lead.
    if (monitorWorker_) (void)monitorWorker_->waitForInitialization(std::chrono::seconds(2));
    if (width > 0 && height > 0 && ensureRenderTarget(width, height))
      (void)ensureProgramBuffer(width, height);
  }
  // #1640: the depth Program runs at: the serving buffer's, else the depth for
  // the canvas last asked for (at least 3 above 1080p). 0 = not buffered.
  int programBufferFrames() const override {
    const int configured = requestedProgramFrames_.load();
    if (configured <= 0) return 0;
    if (const int serving = servingProgramFrames_.load(std::memory_order_relaxed); serving > 0) return serving;
    return effectiveProgramBufferFrames(configured, targetProgramWidth_.load(std::memory_order_relaxed),
                                        targetProgramHeight_.load(std::memory_order_relaxed));
  }
  int programBufferFramesFor(int width, int height) const {
    return effectiveProgramBufferFrames(requestedProgramFrames_.load(), width, height);
  }
  void setProgramProductionTiming(int64_t slot, int64_t anchorNs) override {
    programProductionSlot_ = slot; programProductionAnchorNs_ = anchorNs;
  }
  bool latestDeliveredProgramFrame(ProgramFrame& frame) const override {
    auto buffer = currentProgramBuffer();
    if (buffer && buffer->latest(frame)) return true;
    const auto retiring = retiringProgramBuffersCopy();  // newest first: its picture is the latest
    for (auto it = retiring.rbegin(); it != retiring.rend(); ++it)
      if ((*it)->latest(frame)) return true;
    return false;
  }
  bool takeDeliveredProgramFrame(ProgramFrame& frame, int timeoutMs) override {
    // #1612 live resize: the buffers canvas changes replaced are drained first,
    // oldest first, so the outputs see every frame each still held, then the
    // new size. #1685: a second change before the first drains queues behind it.
    while (auto retiring = retiringProgramBuffer()) {
      if (retiring->take(frame, 0)) { noteRetiringFrameTaken(); return true; }
      if (retiring->holdsUntakenFrames()) return retiring->take(frame, timeoutMs) ? (noteRetiringFrameTaken(), true) : false;
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      if (!retiringProgramBuffers_.empty() && retiringProgramBuffers_.front() == retiring) {
        retireCounters(*retiring);
        retiringProgramBuffers_.pop_front();
        // #1674: its successor may not have published yet (a late first
        // frame); keep the drained buffer's last picture for its repeats.
        const auto& successor = retiringProgramBuffers_.empty() ? programBuffer_ : retiringProgramBuffers_.front();
        if (auto last = retiring->latestPicture(); last && successor) successor->setPredecessorFrame(std::move(last));
      }
    }
    auto buffer = currentProgramBuffer();
    if (buffer) return buffer->take(frame, timeoutMs);
    std::this_thread::sleep_for(std::chrono::milliseconds((std::max)(0, timeoutMs)));
    return false;
  }
  ProgramBufferDiagnostics programBufferDiagnostics() const override {
    std::shared_ptr<D3DProgramBuffer> buffer;
    std::deque<std::shared_ptr<D3DProgramBuffer>> retiring;
    uint64_t retiredHeld = 0, retiredDelivered = 0;
    {
      // #1674: the current buffer, the retiring one and the retired totals are
      // read in ONE hold, so a live resize between reads cannot count a buffer
      // twice (or not at all).
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      if (programBufferFailure_) return *programBufferFailure_;
      buffer = programBuffer_;
      retiring = retiringProgramBuffers_;
      retiredHeld = retiredHeldDeliveries_; retiredDelivered = retiredDelivered_;
    }
    if (buffer) {
      auto diagnostics = buffer->diagnostics();
      diagnostics.requestedFrames = requestedProgramFrames_.load();
      diagnostics.effectiveFrames = buffer->depth();
      diagnostics.liveResizes = liveResizesPublished_.load(std::memory_order_relaxed);
      diagnostics.retiringFramesTaken = retiringFramesTaken_.load(std::memory_order_relaxed);
      diagnostics.resizeBuilding = resizeBuildingPublished_.load(std::memory_order_relaxed);
      diagnostics.liveResizeMeasured = true;
      // #1674: heldDeliveries and deliveredTotal count across every Program
      // buffer this compositor ran (a live resize replaces the buffer and its
      // own counters start again), so a drill's before/after delta is exact.
      diagnostics.deliveredTotal = diagnostics.delivered + retiredDelivered;
      diagnostics.heldDeliveries += retiredHeld;
      for (const auto& draining : retiring) {
        const auto r = draining->diagnostics();
        diagnostics.deliveredTotal += r.delivered;
        diagnostics.heldDeliveries += r.heldDeliveries;
      }
      return diagnostics;
    }
    ProgramBufferDiagnostics state; state.requestedFrames = requestedProgramFrames_.load();
    state.effectiveFrames = programBufferFrames();
    state.status = programBufferFrames() > 0 ? "priming" : "unsupported"; return state;
  }

  ProgramFrame render(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) override {
    if (adoptsEncodeTapsInRender_) adoptEncodeTaps();  // the inline owner's one adoption point
    if (!sourceBudgetEnabled_ || programBufferFrames() <= 0 || programProductionSlot_ < 0 || programProductionAnchorNs_ <= 0)
      return renderImmediate(renderPlan, frames);
    auto buffer = ensureProgramBuffer(renderPlan.width, renderPlan.height, /*allowLiveResize=*/true);
    // #1612 live resize: while the buffer at the new canvas size is built off this
    // thread, Program keeps composing at the size of the buffer that serves the
    // outputs, so no slot is lost and no output sees a frame of the wrong size.
    // The switch happens on the first tick the new buffer is ready.
    const CompositorRenderPlan* plan = &renderPlan;
    CompositorRenderPlan servingPlan;
    if (buffer && (buffer->width() != renderPlan.width || buffer->height() != renderPlan.height)) {
      servingPlan = renderPlan;
      servingPlan.width = buffer->width();
      servingPlan.height = buffer->height();
      plan = &servingPlan;
    }
    ProgramFrame produced;
    produced.width = plan->width; produced.height = plan->height;
    produced.frameNumber = frameNumber_; produced.renderer = "d3d11"; produced.health = "warming";
    // A composition reserved on the buffer a live resize just retired still
    // completes there (it is drained by the outputs before the new buffer).
    const bool pendingOnRetiring = pendingComposition_ && isRetiring(pendingComposition_->buffer);
    if (pendingComposition_ && pendingComposition_->buffer != buffer && !pendingOnRetiring) {
      pendingComposition_->buffer->cancelComposition(pendingComposition_->reservation);
      auto replaced = std::move(pendingComposition_->buffer);
      pendingComposition_.reset();
      releaseReplacedProgramBuffer(std::move(replaced));
    }
    if (!buffer) return produced;
    // Finish the previous choice before advancing demand to a newer CPU token.
    // The original output anchor/deadline remains owned by its existing slot.
    if (pendingComposition_) {
      auto job = std::move(*pendingComposition_); pendingComposition_.reset();
      if (job.buffer->claimComposition(job.reservation)) {
        // A fixed next-tick poll can precede a selected upload's completion even
        // though the original output slot still has ample composition budget.
        // Yield inside that budget, with no mutex or GPU read lease. A
        // capture-clock source is waited for no longer than
        // kProgramSourceReadinessWaitNs (#1669): this runs under coreMutex, and
        // the depth-derived budget let a 59.94 capture hold the render thread for
        // most of a frame on every tick at depth 3. CPU-prepared sources keep it.
        core::RenderTickPhases::markCurrent(core::RenderTickPhases::Phase::Program);
        (void)job.inputs.waitForSources(programBufferFrames(),
            [] { return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                     std::chrono::steady_clock::now().time_since_epoch()).count()); },
            [this](int64_t remainingNs) { sourceReadinessWait_.pause(remainingNs); });
        core::RenderTickPhases::markCurrent(core::RenderTickPhases::Phase::ProgramReadyWait);
        // A missing source is an unavailable layer, not permission to drop
        // the entire Program slot. Admission retains the failed identity and
        // reports degraded output; it cannot label old pixels as current. A
        // late capture is presented as a counted hold of its previous arrival.
        (void)job.inputs.resolveCaptures();
        noteProgramCaptureHolds(job.inputs);
        for (const auto& pending : job.inputs.captureChoices) {
          const auto& source = job.inputs.frames[pending.index];
          core::DeliveryTraceEvent event;
          event.stage = core::DeliveryStage::SourceRequested; event.programSequence = job.inputs.sequence;
          event.layoutTag = renderPlanSignature(job.inputs.plan);
          event.sourceTag = core::deliveryTraceTag(source.participantId); event.sourceEpoch = source.sourceEpoch;
          event.sourceFrameId = source.frameId; event.sourceObservation100ns = source.captureTimestamp100ns;
          core::recordDeliveryTrace(event);
        }
        const auto slot = programProductionSlot_, anchor = programProductionAnchorNs_;
        activeComposition_ = std::make_pair(job.buffer, job.reservation);
        programProductionSlot_ = job.inputs.productionSlot; programProductionAnchorNs_ = job.inputs.anchorNs;
        frameNumber_ = job.inputs.sequence - 1;
        try { produced = renderImmediate(job.inputs.plan, job.inputs.frames); }
        catch (...) {
          job.buffer->cancelComposition(job.reservation); // only unused credits can retire
          activeComposition_.reset(); programProductionSlot_ = slot; programProductionAnchorNs_ = anchor;
          throw;
        }
        job.buffer->cancelComposition(job.reservation); // no-op after actual GPU submission
        activeComposition_.reset(); programProductionSlot_ = slot; programProductionAnchorNs_ = anchor;
      } else job.buffer->cancelComposition(job.reservation);
      if (job.buffer != buffer) releaseReplacedProgramBuffer(std::move(job.buffer));
    }
    // Freeze the actual resolved sources, including legacy positional layers.
    // Only source descriptors and existing GPU leases survive; no CPU pixels or
    // optional monitor slots are kept by this pre-composition reservation.
    auto frozen = sortCompositorRenderPlan(*plan);
    const auto resolved = resolveLayers(frozen, frames);
    frozen.layers.clear();
    std::vector<VideoFrame> chosen;
    for (const auto& layer : resolved) {
      auto plan = layer.plan;
      if (layer.frame && !compositorLayerIsOverlay(plan)) {
        plan.participantId = layer.frame->participantId;
        if (std::none_of(chosen.begin(), chosen.end(), [&](const auto& value) { return value.participantId == layer.frame->participantId; }))
          chosen.push_back(*layer.frame);
      }
      frozen.layers.push_back(std::move(plan));
    }
    const auto sequence = ++compositionInputSequence_;
    const auto signature = renderPlanSignature(frozen);
    auto inputs = PreparedProgramComposition::capture(std::move(frozen), std::move(chosen), sequence,
        programProductionSlot_, programProductionAnchorNs_);
    if (inputs) {
      ProgramFrame selected;
      selected.width = plan->width; selected.height = plan->height; selected.frameNumber = sequence;
      selected.productionSlot = programProductionSlot_; selected.productionAnchorNs = programProductionAnchorNs_;
      selected.renderPlanSignature = signature;
      if (auto reservation = buffer->reserveComposition(std::move(selected))) {
        for (const auto& layer : resolveLayers(inputs->plan, inputs->frames, true)) {
          if (!layer.frame || compositorLayerIsOverlay(layer.plan) || (layer.plan.tilesDecoration.enabled && layer.plan.tilesDecoration.glowPass)) continue;
          const auto index = static_cast<size_t>(layer.frame - inputs->frames.data());
          if (inputs->deferred(index)) continue; // exact capture observation arrives during the reserved preparation interval
          core::DeliveryTraceEvent event;
          event.stage = core::DeliveryStage::SourceRequested; event.programSequence = sequence; event.layoutTag = signature;
          event.sourceTag = core::deliveryTraceTag(layer.frame->participantId); event.sourceEpoch = layer.frame->sourceEpoch;
          event.sourceFrameId = layer.frame->frameId; event.sourceObservation100ns = layer.frame->captureTimestamp100ns;
          core::recordDeliveryTrace(event);
        }
        pendingComposition_ = PendingComposition{std::move(*inputs), buffer, *reservation};
      }
    }
    return produced;
  }

  // #1669: one line a second at most while Program presents late captures as
  // holds; the per-frame count is the admission evidence ("held",
  // "capture-arrival-late") every output counter already reads (#1038).
  void noteProgramCaptureHolds(const PreparedProgramComposition& inputs) {
    if (inputs.heldCaptures <= 0) return;
    programCaptureHolds_ += static_cast<uint64_t>(inputs.heldCaptures);
    const auto now = std::chrono::steady_clock::now();
    if (lastCaptureHoldLog_.time_since_epoch().count() != 0 && now - lastCaptureHoldLog_ < std::chrono::seconds(1)) return;
    lastCaptureHoldLog_ = now;
    for (const auto& frame : inputs.frames) {
      if (frame.captureHeldForFrameId <= 0) continue;
      core::nativeLogf("[program-capture-hold] source=%s late_frame=%lld presented=%lld slot=%lld holds=%llu\n",
          frame.participantId.c_str(), static_cast<long long>(frame.captureHeldForFrameId),
          static_cast<long long>(frame.frameId), static_cast<long long>(inputs.productionSlot),
          static_cast<unsigned long long>(programCaptureHolds_));
    }
  }

  ProgramFrame renderImmediate(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) {
    graphicsSourceDrawCount_ = 0;
    // Keep slow driver-stage evidence even when the operator has not enabled
    // verbose logging. CPU timestamps only; no GPU queries or extra flushes.
    const bool diagnosticTiming = true;
    const auto timingStart = diagnosticTiming ? std::chrono::steady_clock::now()
                                              : std::chrono::steady_clock::time_point{};
    auto stageStart = timingStart;
    auto stageUs = [&stageStart, diagnosticTiming]() {
      if (!diagnosticTiming) return 0LL;
      const auto now = std::chrono::steady_clock::now();
      const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - stageStart).count();
      stageStart = now;
      return static_cast<long long>(elapsed);
    };
    ++frameNumber_;
    adoptOutputWatermark();  // licensed: one atomic load, nothing else
    compositionInputSequence_ = (std::max)(compositionInputSequence_, frameNumber_);
    overlayRaster_.beginFrame();
    retainedOverlayRasters_.prune(frameNumber_);
    auto deterministicPlan = sortCompositorRenderPlan(renderPlan);
    // #1612 live resize on the inline path (render() without the source budget):
    // compose at the size of the buffer that serves the outputs while its
    // replacement is built off this thread (see adoptOrStartLiveResize).
    std::shared_ptr<D3DProgramBuffer> servingBuffer;
    if (!activeComposition_ && programBufferFrames() > 0 && pipelineReady_ && device_ &&
        deterministicPlan.width > 0 && deterministicPlan.height > 0) {
      servingBuffer = ensureProgramBuffer(deterministicPlan.width, deterministicPlan.height, /*allowLiveResize=*/true);
      if (servingBuffer && (servingBuffer->width() != deterministicPlan.width ||
                            servingBuffer->height() != deterministicPlan.height)) {
        deterministicPlan.width = servingBuffer->width();
        deterministicPlan.height = servingBuffer->height();
      }
    }
    ProgramFrame frame;
    frame.width = deterministicPlan.width;
    frame.height = deterministicPlan.height;
    frame.layerCount = deterministicPlan.layers.empty() ? static_cast<int>(frames.size()) : static_cast<int>(deterministicPlan.layers.size());
    frame.frameNumber = frameNumber_;
    frame.renderPlanId = deterministicPlan.renderPlanId;
    frame.renderer = "d3d11";
    frame.cpuSourceReadyOnly = strictCpuSources_;
    frame.health = deterministicPlan.warnings.empty() ? "live" : "degraded";
    frame.warnings = deterministicPlan.warnings;
    frame.renderPlanSignature = renderPlanSignature(deterministicPlan);

    if (!pipelineReady_ || !device_ || !context_) {
      return frame;
    }

    if (!ensureRenderTarget(deterministicPlan.width, deterministicPlan.height)) {
      frame.health = "degraded";
      return frame;
    }

    overlayRaster_.beginFrame();
    backdropFailedThisFrame_ = false;
    fitBlurFailedThisFrame_ = false;
    focusFailedThisFrame_ = false;
    const float background[4] = {0.047f, 0.067f, 0.094f, 1.f};
    ID3D11RenderTargetView* renderTargets[] = {renderTargetView_.get()};
    context_->OMSetRenderTargets(1, renderTargets, nullptr);
    context_->ClearRenderTargetView(renderTargetView_.get(), background);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());

    const auto setupUs = stageUs();
    const auto layers = resolveLayers(deterministicPlan, frames);
    const auto resolveUs = stageUs();
    long long uploadUs = 0;
    for (const auto& layer : layers) {
      drawLayer(layer, deterministicPlan, &uploadUs, strictCpuSources_ ? &frame : nullptr, &frame);
    }
    if (qaCounterContext_) drawDeliveryCounter();
    const auto drawUs = stageUs();

    frame.gpuComposed = true;
    if (backdropFailedThisFrame_) frame.warnings.push_back("graphics-backdrop-unavailable");
    backdropFailedThisFrame_ = false;
    // #1383: a Fit + blur layer whose blur could not run drew plain fit bars
    // instead (never a sharp or fake fill), and says so.
    if (fitBlurFailedThisFrame_) frame.warnings.push_back("source-fit-blur-unavailable");
    fitBlurFailedThisFrame_ = false;
    // #1420: a focus run whose blur could not run drew sharp instead, and says so.
    if (focusFailedThisFrame_) frame.warnings.push_back("graphics-focus-unavailable");
    focusFailedThisFrame_ = false;
    if (overlayRaster_.pendingThisFrame()) frame.warnings.push_back("graphics-preparing");
    if (overlayRaster_.failedThisFrame()) frame.warnings.push_back("graphics-preparation-failed");
    if (!frame.warnings.empty()) frame.health = "degraded";
    // Admit accepted Program resource work before private/Cue requests. These
    // nonblocking preparations do not turn a healthy Program into degradation.
    for (const auto& candidate : deterministicPlan.graphicsPreparations) {
      const auto& r = candidate.rect;
      overlayRaster_.rasterOverlayTexture(device_.get(), context_.get(), candidate.overlay,
          {r.x, r.y, r.width, r.height}, targetWidth_, targetHeight_, candidate.layerId, true,
          candidate.graphicsPreparedResource);
      // The warning travels by reference (sharedReason), as on Metal: copying
      // it would allocate per graphic per frame on the render thread (G2
      // review 2). Readers use GraphicsFrameFact::reasonText().
      frame.graphicsFacts.push_back({candidate.graphicsInstanceId, candidate.graphicsRevision,
          overlayRaster_.preparationState(), {}, overlayRaster_.preparedResource(),
          candidate.overlay.graphicsContentHash, candidate.overlay.hasGraphicsContentHash,
          overlayRaster_.sharedWarning()});
    }
    overlayRaster_.beginFrame();
    // NDI graphics key: the same resolved layers, graphics instances only, into
    // their own transparent target. Program's target above is already final and
    // is not touched; the pass costs the graphics draws a second time (their
    // rasters are content-cached) plus one GPU->GPU copy into the tap.
    bool keyComposited = false;
    keyMarkedThisFrame_ = keyMarkFailedThisFrame_ = false;
    if (renderPlan.graphicsKeyReadback) {
      keyComposited = renderGraphicsKeyPass(deterministicPlan, layers);
    } else if (graphicsKeyActive() || (graphicsKeyTarget_ && !renderPlan.graphicsKeyPreview)) {
      // Destination gone: free the reader rig (runs once). The key target stays
      // only while the Studio key preview still draws into it.
      releaseGraphicsKey(renderPlan.graphicsKeyPreview);
    }
    // Studio key preview: a 480x270 picture of what the key carries, only while
    // the shell holds the lease, at most every second Program frame. Lease gone:
    // target and exporter retire on this tick (the exporter off this thread).
    if (renderPlan.graphicsKeyPreview) {
      // A marked key target is not the clean key: the Studio key preview (an
      // operator monitor) redraws the clean composite instead of reusing it.
      renderGraphicsKeyPreview(deterministicPlan, layers, keyComposited && !keyMarkedThisFrame_);
    } else if (keyPreviewTarget_ || keyPreviewExport_) {
      releaseGraphicsKeyPreview();
    }
    // Trial output watermark (docs/reference/output-watermark.md): ONE output
    // source for this frame, decided after the composite and the key pass. The
    // virtual camera, the encoder texture and the Program-buffer NV12 read it;
    // the pixel signature, the preview, the display texture and the buffer's
    // display copy keep reading the clean renderTarget_. Licensed: it IS
    // renderTarget_ and nothing is copied.
    ID3D11Texture2D* outputSource = renderTarget_.get();
    if (watermarkImage_) outputSource = applyOutputWatermark(frame, renderPlan.fullProgramReadback);
    // The pixel-signature and base64 preview both do a blocking GPU->CPU Map
    // readback. On the light ~60fps display tick we skip them — only the GPU shared
    // texture is needed for the on-screen program, and stalling the CPU on a Map
    // every frame caps the render rate far below what the GPU can do.
    const bool buffered = programBufferFrames() > 0;
    if (!renderPlan.skipCpuReadback && !buffered) {
      frame.programPixelSignature = readProgramPixelSignature(deterministicPlan.width / 2, deterministicPlan.height / 2);
      frame.preview = readProgramFramePreview();
      if (watermarkImage_) markOutputPreview(frame);  // trial: the output fallbacks' thumbnail
    }
    const auto readbackUs = stageUs();
    if (renderPlan.fullProgramReadback && !buffered) {
      exportVcamSharedTexture(outputSource);  // fast GPU->GPU copy only; a dedicated device+thread reads it back
    } else if (vcamThread_.joinable()) {
      stopVcamTap();  // vcam disabled -> tear down the tap thread + second device so it
                      // stops spinning keyed-mutex waits that hitch the render (runs once)
    }
    // The GPU-direct encoder tap runs whenever the program is streamed, buffered
    // or not: when buffered, frame.encoderSharedTexture rides the program buffer to
    // the sender (the handle is stable and the copy is the latest composed frame,
    // so the stream taps live pixels rather than inheriting the buffer's delay).
    // #597 Lever A. The encoder's thread advances on the KEYED MUTEX - when this
    // export releases a new frame - NOT on the sender's submit(). Task 1 measured
    // it directly: skipping only submit() left the stream byte-identical (ratio
    // 0.998), while halving the export rate halved egress (0.500). So the throttle
    // lives here. Skipping the SUBMIT leaves the encoder waiting, which is exactly
    // the intended "fewer frames, same quality each".
    //
    // Only the SUBMIT is shed. The handle metadata is published on every frame -
    // see exportEncoderSharedTexture, where withholding it costs a full FFmpeg +
    // hardware-encoder restart per shed frame.
    // #597 Task 6 fix round 1, finding 9 (fix round 2, item 2: corrected
    // claim): this tick's OWN readback of whether the encoder texture is
    // being exported right now - published as
    // realtimeEvidence.encoderExport.exporting. `renderPlan.fullProgramReadback`
    // is `virtualCameraEnabled_ || outputActive || recording`, so this is
    // "is anything consuming the encoder texture", NOT "is a stream
    // throttled" - it reads true with only the vcam on and no stream at all.
    // See ICompositor::encoderExporting()'s doc comment for the full rule and
    // what it is actually good for (distinguishing a genuinely fresh divisor
    // of 1 from a stale non-1 divisor while something is still consuming the
    // texture).
    encoderExporting_.store(renderPlan.fullProgramReadback, std::memory_order_relaxed);
    prewarmEncoderExport();
    if (renderPlan.fullProgramReadback) {
      const int encoderExportDivisor = encoderExportDivisor_.load(std::memory_order_relaxed);
      const bool submitPixels =
          encoderExportDivisor <= 1 || (frame.frameNumber % encoderExportDivisor) == 0;
      exportEncoderSharedTexture(frame, submitPixels, outputSource);
    }
    const auto vcamUs = stageUs();
    if (!buffered) exportSharedTexture(frame);
    const auto sharedUs = stageUs();
    if (!monitorWorker_ && !strictCpuSources_) exportParticipantTextures(deterministicPlan, frames, frame);
    if (!monitorWorker_ && strictCpuSources_) {
      frame.health = "degraded";
      frame.warnings.push_back("source-exports-require-monitor-isolation");
    }
    const auto participantUs = stageUs();
    // Evict cached source textures no pass has sampled recently (participant
    // left / source unrouted). 300 program frames ≈ 5s at 60fps — long enough
    // that a source cycling through preview keeps its cache, short enough that
    // leavers free their GPU memory promptly. (Multiview/preview passes stamp
    // lastUsedFrame too; they run right after this render each tick.)
    constexpr int64_t kSourceTexEvictAfterFrames = 300;
    for (auto it = sourceTextures_.begin(); it != sourceTextures_.end();) {
      it = (frameNumber_ - it->second.lastUsedFrame > kSourceTexEvictAfterFrames)
               ? sourceTextures_.erase(it)
               : std::next(it);
    }
    const auto evictUs = stageUs();
    if (buffered) {
      auto buffer = activeComposition_ ? activeComposition_->first
                                       : servingBuffer ? servingBuffer : ensureProgramBuffer(frame.width, frame.height);
      frame.producedAt100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
      frame.productionSlot = programProductionSlot_; frame.productionAnchorNs = programProductionAnchorNs_;
      frame.renderPlanEvidence = std::make_shared<const CompositorRenderPlan>(std::move(deterministicPlan));
      if (buffer && !buffer->submit(context_.get(), renderTarget_.get(), outputSource, frame, renderPlan.fullProgramReadback,
          activeComposition_ ? &activeComposition_->second : nullptr, renderPlan.programSizeNv12,
          renderPlan.programSizeNv12Width, renderPlan.programSizeNv12Height))
        failOutputWatermarkFrame(frame, "program-buffer output copy unavailable");
    }
    else if(renderPlan.observeGraphicsSubjects) frame.renderPlanEvidence=std::make_shared<const CompositorRenderPlan>(deterministicPlan);
    // The frame's one watermark state, decided once all its taps are known.
    if (watermarkImage_) settleOutputWatermarkFrame();
    if (gpuReadLeases_) gpuReadLeases_->finish();
    context_->Flush();
    const auto flushUs = stageUs();
    const auto timingEnd = diagnosticTiming ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
    const auto totalUs = diagnosticTiming
        ? std::chrono::duration_cast<std::chrono::microseconds>(timingEnd - timingStart).count()
        : 0LL;
    // CPU wall time, including driver waits; this is not a GPU execution query.
    // No timers, queries, flushes or allocations are added to the GPU stream.
    if (diagnosticTiming && totalUs >= 8000) {
      ++slowProgramFrames_;
      worstSlowProgramUs_ = (std::max)(worstSlowProgramUs_, static_cast<long long>(totalUs));
      if (lastSlowProgramLog_.time_since_epoch().count() == 0 ||
          timingEnd - lastSlowProgramLog_ >= std::chrono::seconds(1)) {
        ::corevideo::core::nativeLogf("[d3d-program] frame=%lld total_us=%lld setup=%lld resolve=%lld upload=%lld draw=%lld readback=%lld vcam=%lld shared=%lld participants=%lld evict=%lld flush=%lld layers=%zu frames=%zu cpu_readback=%d full_readback=%d slow_count=%llu worst_us=%lld\n",
            static_cast<long long>(frameNumber_), static_cast<long long>(totalUs), setupUs, resolveUs,
            uploadUs, (std::max)(0LL, drawUs - uploadUs), readbackUs, vcamUs, sharedUs,
            participantUs, evictUs, flushUs, layers.size(), frames.size(), !renderPlan.skipCpuReadback,
            renderPlan.fullProgramReadback, static_cast<unsigned long long>(slowProgramFrames_), worstSlowProgramUs_);
        lastSlowProgramLog_ = timingEnd;
      }
    }
    return frame;
  }

  // Second compositor pass: render the whole multiview grid into its own
  // keyed-mutex DXGI shared texture, reusing the exact program pipeline +
  // resolveLayers/drawLayer path (so participant + capture tiles work for free).
  // Runs after render() each tick; saves/restores the shared targetWidth_/Height_
  // members the draw helpers read (risk #1 — corruption, not a crash) so the
  // program pass is never affected.
  ProgramFrameSharedTexture renderMultiview(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) override {
    graphicsSourceDrawCount_ = 0;
    ProgramFrameSharedTexture out;
    // G2 fault seam (test-only, inert in any shipped build — see
    // compositor/CompositorFaultInjection.h). One relaxed atomic bool per pass.
    if (::corevideo::compositor::monitorRenderStallArmed()) {
      ::corevideo::compositor::invokeMonitorRenderStall(::corevideo::compositor::MonitorPass::Multiview);
    }
    if (!pipelineReady_ || !device_ || !context_) {
      return out;
    }
    const bool profileEnabled = stageProfileEnabled();
    const auto profileStart = profileEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto deterministicPlan = sortCompositorRenderPlan(renderPlan);
    const int width = deterministicPlan.width;
    const int height = deterministicPlan.height;
    if (width <= 0 || height <= 0) {
      return out;
    }
    if (monitorBatch_) programDisplayReader_.checkpoint(26);
    if (!ensureMultiviewRenderTarget(width, height)) {
      return out;
    }

    if (monitorBatch_) programDisplayReader_.checkpoint(27);

    // Save the program pass's target dims and point the draw helpers at the
    // multiview canvas. Restored before returning so the next program render()
    // and its exportSharedTexture() see the original dimensions.
    const int savedWidth = targetWidth_;
    const int savedHeight = targetHeight_;
    targetWidth_ = width;
    targetHeight_ = height;

    const float background[4] = {0.047f, 0.067f, 0.094f, 1.f};
    ID3D11RenderTargetView* renderTargets[] = {multiviewRenderTargetView_.get()};
    context_->OMSetRenderTargets(1, renderTargets, nullptr);
    context_->ClearRenderTargetView(multiviewRenderTargetView_.get(), background);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());

    const auto layers = resolveLayers(deterministicPlan, frames);
    const bool bufferedProgram = monitorBatch_ ? monitorBufferedProgram_ : programBufferFrames() > 0;
    auto* deliveredView = bufferedProgram ?
        (monitorBatch_ ? monitorDeliveredView_ : retainedProgramForMultiview()) : nullptr;
    bool programPlaced = false;
    const auto drawStart = profileEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto uploadBefore = stageProfileNs_[MvUpload];
    profileMvActive_ = profileEnabled;
    for (const auto& layer : layers) {
      if (bufferedProgram && layer.plan.layerId.rfind("multiview-pgm:", 0) == 0) {
        if (!programPlaced && deliveredView && layer.plan.hasClipRect) {
          ResolvedLayer delivered;
          delivered.plan.layerId = "buffered-program";
          delivered.plan.kind = "participant-video";
          delivered.plan.rect = layer.plan.clipRect;
          delivered.plan.hasClipRect = true;
          delivered.plan.clipRect = layer.plan.clipRect;
          delivered.plan.borderStyle = "none";
          delivered.retainedProgram = deliveredView;
          drawLayer(delivered, deterministicPlan);
          programPlaced = true;
        }
        continue; // Never paint speculative current Program into the delayed bus.
      }
      drawLayer(layer, deterministicPlan);
    }
    profileMvActive_ = false;
    if (profileEnabled) {
      const auto drawNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - drawStart).count();
      stageProfileNs_[MvDraw] += std::max(0LL, static_cast<long long>(drawNs) - (stageProfileNs_[MvUpload] - uploadBefore));
    }
    if (monitorBatch_) programDisplayReader_.checkpoint(34);
    { CpuStageScope timing(profileEnabled, stageProfileNs_[MvShare]); exportMultiviewSharedTexture(out); }
    { CpuStageScope timing(profileEnabled, stageProfileNs_[MvShare]); exportMultiviewEncoderTexture(); }
    if (monitorBatch_) programDisplayReader_.checkpoint(35);

    targetWidth_ = savedWidth;
    targetHeight_ = savedHeight;
    if (gpuReadLeases_) gpuReadLeases_->finish();
    context_->Flush();
    if (profileEnabled) {
      const auto total = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - profileStart).count();
      stageProfileNs_[MvTotal] += total;
      stageProfileMvMaxNs_ = std::max(stageProfileMvMaxNs_, static_cast<long long>(total));
      ++stageProfileMvCalls_;
      logStageProfile();
    }
    return out;
  }

  // Third compositor pass: render the whole PREVIEW scene into its own keyed-mutex
  // DXGI shared texture, reusing the exact program pipeline + resolveLayers/drawLayer
  // path (identical to renderMultiview, just a different target). Runs after render()
  // each tick when a preview scene is set; saves/restores targetWidth_/Height_ so the
  // program pass is never affected.
  ProgramFrameSharedTexture renderPreview(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames) override {
    graphicsSourceDrawCount_ = 0;
    ProgramFrameSharedTexture out;
    // G2 fault seam (test-only, inert in any shipped build — see
    // compositor/CompositorFaultInjection.h). One relaxed atomic bool per pass.
    if (::corevideo::compositor::monitorRenderStallArmed()) {
      ::corevideo::compositor::invokeMonitorRenderStall(::corevideo::compositor::MonitorPass::Preview);
    }
    if (!pipelineReady_ || !device_ || !context_) {
      return out;
    }
    const auto deterministicPlan = sortCompositorRenderPlan(renderPlan);
    const int width = deterministicPlan.width;
    const int height = deterministicPlan.height;
    if (width <= 0 || height <= 0) {
      return out;
    }
    if (!ensurePreviewRenderTarget(width, height)) {
      return out;
    }

    const int savedWidth = targetWidth_;
    const int savedHeight = targetHeight_;
    targetWidth_ = width;
    targetHeight_ = height;

    const float background[4] = {0.047f, 0.067f, 0.094f, 1.f};
    ID3D11RenderTargetView* renderTargets[] = {previewRenderTargetView_.get()};
    context_->OMSetRenderTargets(1, renderTargets, nullptr);
    context_->ClearRenderTargetView(previewRenderTargetView_.get(), background);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());

    const auto layers = resolveLayers(deterministicPlan, frames);
    for (const auto& layer : layers) {
      drawLayer(layer, deterministicPlan);
    }

    exportPreviewSharedTexture(out);

    targetWidth_ = savedWidth;
    targetHeight_ = savedHeight;
    if (gpuReadLeases_) gpuReadLeases_->finish();
    context_->Flush();
    return out;
  }

  [[nodiscard]] CompositorSourceTexStats sourceTexStats() const override { return sourceTexStats_; }

 private:
  RendererAdapter rendererAdapter_;  // set once at creation, read by the handshake
  void drawDeliveryCounter() {
    const int cellWidth = (targetWidth_ / kDeliveryCounterCells) & ~1;
    if (cellWidth < 4 || targetHeight_ < 64) return;
    for (int cell = 0; cell < kDeliveryCounterCells; ++cell) {
      const bool bit = deliveryCounterBit(static_cast<uint32_t>(frameNumber_), cell);
      const float light[4] = {1, 1, 1, 1}, dark[4] = {0, 0, 0, 1};
      D3D11_RECT top{cell * cellWidth, 0, (cell + 1) * cellWidth, 32};
      D3D11_RECT bottom{cell * cellWidth, targetHeight_ - 32, (cell + 1) * cellWidth, targetHeight_};
      qaCounterContext_->ClearView(renderTargetView_.get(), bit ? light : dark, &top, 1);
      qaCounterContext_->ClearView(renderTargetView_.get(), bit ? dark : light, &bottom, 1);
    }
  }
  ComPtrLite<ID3D11DeviceContext1> qaCounterContext_;
  MonitorRenderResult renderMonitorBatch(const MonitorRenderRequest& request) {
    monitorBatch_ = true;
    monitorBufferedProgram_ = request.bufferedProgram;
    monitorProgram_ = request.deliveredProgram;
    monitorProgramOwner_ = request.deliveredProgramOwner;
    monitorRequest_ = &request;
    struct ClearRequest { const MonitorRenderRequest*& request; ~ClearRequest() { request = nullptr; } } clearRequest{monitorRequest_};
    monitorProgramTargetNs_ = request.programDisplayTargetNs;
    monitorProgramDeadlineNs_ = request.programDisplayDeadlineNs;
    frameNumber_ = request.sequence;
    MonitorRenderResult result;
    if (!request.programCopyPrepared && request.multiviewActive && request.bufferedProgram && request.acquireDeliveredProgram) {
      monitorProgram_ = {}; monitorProgramOwner_.reset();
      // The export branch can finish after producer dispatch but before this
      // request's deadline. Refresh this same timeline identity, not a newer one.
      for (;;) {
        if (request.cancelled()) break;
        if (request.acquireDeliveredProgram(monitorProgram_, monitorProgramOwner_)) break;
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now >= request.programDisplayDeadlineNs) break;
        std::this_thread::sleep_for(std::chrono::nanoseconds((std::min)(int64_t(100000), request.programDisplayDeadlineNs - now)));
      }
    }
    // The delivered Program identity has a fixed deadline. Admit its copy before
    // source exports, uploads/conversions and other optional monitor GPU work.
    monitorDeliveredView_ = nullptr;
    if (request.programCopyPrepared) {
      const auto image = std::dynamic_pointer_cast<const D3DVideoImage>(request.readyProgramImage);
      const auto* view = image && gpuConsumer_ ? image->view(gpuConsumer_->id) : nullptr;
      if (request.multiviewActive && request.bufferedProgram && view && gpuReadLeases_ && gpuReadLeases_->hold(image))
        monitorDeliveredView_ = view->srv.Get();
      if (request.multiviewActive && request.bufferedProgram && image && !monitorDeliveredView_)
        throw std::runtime_error("completed Program monitor view unavailable");
    } else {
      monitorDeliveredView_ = request.multiviewActive && request.bufferedProgram
          ? (request.acquireDeliveredProgram && !monitorProgramOwner_
              ? programDisplayReader_.publicationUnavailable(device_.get(), request)
              : retainedProgramForMultiview()) : nullptr;
      programDisplayReader_.checkpoint(11);
      if (request.multiviewActive && request.bufferedProgram)
        programDisplayReader_.completeBeforeAuxiliary(context_.get(), request);
    }
    ProgramFrame sources;
    sources.frameNumber = request.sequence;
    std::vector<VideoFrame> sourceExports;
    for (const auto& frame : request.frames) {
      if (std::any_of(request.sourceExports.begin(), request.sourceExports.end(),
          [&](const auto& demand) { return demand.sourceId == frame.participantId; }))
        sourceExports.push_back(frame);
    }
    exportParticipantTextures(request.programPlan, sourceExports, sources);
    result.sources = std::move(sources.participantSharedTextures);
    programDisplayReader_.checkpoint(12);
    if (request.multiviewActive) {
      monitorTileHistory_[request.sequence] = request.tiles;
      result.multiview = renderMultiview(request.multiviewPlan, request.frames);
      programDisplayHistory_[request.sequence] = request.programCopyPrepared
          ? (request.readyProgramObservation ? *request.readyProgramObservation : ProgramDisplayObservation{})
          : programDisplayReader_.observation();
      const auto displayMatch = programDisplayHistory_.find(result.multiview.frameNumber);
      if (displayMatch != programDisplayHistory_.end()) result.programDisplay = displayMatch->second;
      while (programDisplayHistory_.size() > 16) programDisplayHistory_.erase(programDisplayHistory_.begin());
      const auto match = monitorTileHistory_.find(result.multiview.frameNumber);
      if (match != monitorTileHistory_.end()) {
        result.tiles = match->second;
        lastMonitorTiles_ = result.tiles;
        lastMonitorTileSequence_ = match->first;
      } else if (result.multiview.frameNumber == lastMonitorTileSequence_) {
        result.tiles = lastMonitorTiles_;
      } else {
        // No attributable export yet. Never decorate unknown pixels with the
        // newest scene/tally. A later completed publication will fill the view.
        result.multiview = {};
      }
      while (monitorTileHistory_.size() > 16) monitorTileHistory_.erase(monitorTileHistory_.begin());
    } else {
      monitorTileHistory_.clear();
      programDisplayHistory_.clear();
      lastMonitorTiles_.clear();
      lastMonitorTileSequence_ = -1;
    }
    programDisplayReader_.checkpoint(13);
    if (request.previewActive) result.preview = renderPreview(request.previewPlan, request.frames);
    programDisplayReader_.checkpoint(14);
    for (auto it = sourceTextures_.begin(); it != sourceTextures_.end();) {
      const bool demanded = std::any_of(request.frames.begin(), request.frames.end(),
          [&](const auto& frame) { return frame.participantId == it->first; });
      // Optional cache references retire on this owner immediately when demand
      // ends. In-flight GPU reads keep their independent completion leases.
      it = (!demanded || frameNumber_ - it->second.lastUsedFrame > 300)
          ? sourceTextures_.erase(it) : std::next(it);
    }
    if (gpuReadLeases_) gpuReadLeases_->finish();
    programDisplayReader_.checkpoint(15);
    context_->Flush();
    programDisplayReader_.flushed();
    result.programDisplayReader = programDisplayReader_.observation();
    const auto retirement = exportRetirement_.observation();
    result.exportRetirementPending = retirement.pending;
    result.exportRetirementBytes = retirement.bytes;
    result.exportRetirementRefused = retirement.refused;
    monitorProgramOwner_.reset();
    return result;
  }
  MonitorRenderResult renderGradeBatch(const MonitorRenderRequest& request) {
    frameNumber_ = request.sequence;
    MonitorRenderResult result;
    CompositorRenderPlan plan;
    std::vector<VideoFrame> aliases;
    for (const auto& demand : request.gradePreviews) {
      GradePreviewSurface observation; observation.demand = demand;
      if (demand.lowerThirdPreview) {
        auto privateOverlay=*demand.lowerThirdPreview;
        double compileMs = 0;
        if(privateOverlay.graphicsTemplate && privateOverlay.graphicsTemplate->draft) {
          if (const auto publication = privateOverlay.graphicsTemplate->draft->poll(); publication && publication->key == privateOverlay.graphicsTemplate->draftKey)
            compileMs = publication->compileMs;
          std::string reason; auto resolved=graphics::resolveGraphicsTemplateInput(privateOverlay.graphicsTemplate,reason);
          if(!resolved) {
            observation.status=reason=="validating-private-template" ? "preparing" : "unavailable";
            if (observation.status == "preparing") result.retrySoon = true;
            observation.reason=reason; result.gradePreviews.push_back(std::move(observation)); continue;
          }
          privateOverlay.graphicsTemplate=std::move(resolved);
        }

        overlayRaster_.beginFrame();
        CompositorRenderPlan preview; preview.width=1920; preview.height=1080; preview.skipCpuReadback=true;
        if (demand.rehearsalReplace) {
          if (!request.previewActive) {
            observation.reason = "Select a scene on Studio Preview to rehearse this graphic.";
            result.gradePreviews.push_back(std::move(observation));
            continue;
          }
          preview = request.previewPlan;
          // The Designer monitor is HD. All scene rects, crops and tile-name
          // anchors are normalized and stay at their native aspect ratio.
          if (preview.width > 1920) {
            preview.height = std::max(1, int(std::lround(preview.height * 1920.0 / preview.width)));
            preview.width = 1920;
          }
          preview.skipCpuReadback = true;
        } else for (int i=0;i<3;++i) {
          CompositorRenderPlanLayer bg; bg.layerId="appearance-bg-"+std::to_string(i); bg.kind="background"; bg.order=i;
          bg.rect={float(i)/3,0,1.f/3,1}; bg.hasFillColor=true; bg.fillColor=i==0?"#101828":i==1?"#60758C":"#B8C6D4"; preview.layers.push_back(bg);
        }
        CompositorRenderPlanLayer key; key.layerId="appearance-preview"; key.kind="overlay"; key.order=3; key.hasOverlayContent=true; key.overlay=std::move(privateOverlay);
        const auto& a=key.overlay.appearance;
        const auto& definition=key.overlay.graphicsTemplate;
        const float h=definition ? float(definition->definition->height()/1080.) : float((a.nameSize+a.titleSize+a.padding*3)/1080.);
        const float w=definition ? float(definition->definition->width()/1920.) : float(std::min(a.width,1.-a.safeOffsetX));
        if (key.overlay.hasGraphicsContentHash) { key.graphicsInstanceId="authoring"; key.graphicsRevision=uint64_t(demand.revision)+1; }
        key.rect={float(a.safeOffsetX),1.f-float(a.safeOffsetY)-h,w,h};
        if (key.overlay.keyPosition.find("upper")!=std::string::npos) key.rect.y=float(a.safeOffsetY);
        if (key.overlay.keyPosition.find("right")!=std::string::npos) key.rect.x=1.f-float(a.safeOffsetX)-w;
        if (!a.enabled) {const auto legacy=compositor::lowerThirdOverlay();key.rect={legacy.x,legacy.y,legacy.width,legacy.height};key.opacity=.92f;}
        if (key.overlay.graphicsAuthoringRect && !definition) key.rect=*key.overlay.graphicsAuthoringRect;
        if (definition && definition->placement) {
          const auto& p=*definition->placement;
          const float ax=p.anchor.find("right")!=std::string::npos?1.f:p.anchor.find("left")!=std::string::npos?0.f:.5f;
          const float ay=p.anchor.find("upper")!=std::string::npos?0.f:p.anchor.find("lower")!=std::string::npos?1.f:.5f;
          key.rect.width*=float(p.scale); key.rect.height*=float(p.scale);
          key.rect.x=ax*(1-key.rect.width)+float(p.x/1920.); key.rect.y=ay*(1-key.rect.height)+float(p.y/1080.);
        }
        bool hidden = false;
        if (!demand.playMode.empty()) {
          const auto base = key.overlay.graphicsMotion.value_or(graphics::GraphicsMotionState{});
          const auto summary = definition && !definition->wholeGraphicMotion ?
              definition->definition->motionSummary() : graphics::GraphicsMotionSummary{};
          const double inMs = graphics::motionTotal(summary, base.graphicIn, true);
          const double outMs = graphics::motionTotal(summary, base.graphicOut, false);
          const auto motion = graphics::previewMotion(demand.playMode, demand.playElapsedMs,
              inMs, outMs, base.graphicIn, base.graphicOut);
          hidden = motion.phase == graphics::GraphicsMotionPhase::Hidden;
          if (summary.layered) {
            key.overlay.graphicsMotion = motion;
          } else if (motion.phase == graphics::GraphicsMotionPhase::In || motion.phase == graphics::GraphicsMotionPhase::Out) {
            graphics::GraphicsDrawing drawing;
            drawing.width = drawing.height = 1;
            const auto sample = graphics::sampleRun(drawing, -1, motion);
            key.rect.x += float(sample.transform.tx) * key.rect.width;
            key.rect.y += float(sample.transform.ty) * key.rect.height;
            key.opacity *= float(sample.opacity);
          }
          const double endMs = demand.playMode == "in" ? inMs :
              demand.playMode == "out" ? outMs + 500 : inMs + 1000 + outMs + 500;
          if (demand.playMode != "loop" && demand.playElapsedMs >= endMs) observation.demand.playMode.clear();
        }
        if (demand.rehearsalReplace) replaceRehearsalGraphic(preview, std::move(key), *demand.rehearsalReplace, hidden);
        else if (!hidden) preview.layers.push_back(std::move(key));
        observation.sourceEpoch = 1;
        observation.sourceFrameId = demand.playMode.empty() && !demand.rehearsalReplace ? demand.revision : request.sequence;
        observation.status = "ready";
        const std::vector<VideoFrame> noFrames;
        const auto image=renderPreview(preview, demand.rehearsalReplace ? request.frames : noFrames);
        observation.compileMs = compileMs; observation.rasterMs = overlayRaster_.activePrepareMs();
        if (overlayRaster_.failedThisFrame()) { observation.status="unavailable"; observation.reason=overlayRaster_.lastWarning(); }
        else if (overlayRaster_.pendingThisFrame()) { observation.status="preparing"; observation.reason="awaiting-native-appearance"; }
        appearanceHistory_[request.sequence]=observation;
        const auto stamp=appearanceHistory_.find(image.frameNumber);
        if (image.width>0 && stamp!=appearanceHistory_.end() && stamp->second.demand.instanceId==demand.instanceId && stamp->second.demand.revision==demand.revision) {
          observation=stamp->second;
          observation.texture.sharedHandleHex=image.sharedHandleHex; observation.texture.width=image.width; observation.texture.height=image.height;
          observation.texture.format=image.format; observation.texture.frameNumber=image.frameNumber;
        } else { observation.status="preparing"; observation.reason="awaiting-native-appearance"; }
        while (appearanceHistory_.size()>32) appearanceHistory_.erase(appearanceHistory_.begin());
        if (observation.status == "preparing") result.retrySoon = true;
        result.gradePreviews.push_back(std::move(observation)); continue;
      }
      const auto source = std::find_if(request.frames.begin(), request.frames.end(),
          [&](const auto& frame) { return frame.participantId == demand.sourceId; });
      if (source == request.frames.end() || !source->hasContent()) {
        observation.reason = "source-unavailable";
        result.gradePreviews.push_back(std::move(observation));
        continue;
      }
      const auto alias = "grade:" + demand.instanceId;
      auto& stamp = gradeStamps_[alias];
      if (!stamp.token || stamp.revision != demand.revision || stamp.sourceId != demand.sourceId ||
          stamp.epoch != source->sourceEpoch || stamp.frame != source->frameId) {
        stamp = {demand.sourceId, demand.revision, source->sourceEpoch, source->frameId, ++gradeToken_};
      }
      observation.sourceEpoch = source->sourceEpoch;
      observation.sourceFrameId = source->frameId;
      observation.captureTimestamp100ns = source->captureTimestamp100ns;
      observation.status = std::find(request.unavailableInputs.begin(), request.unavailableInputs.end(),
          demand.sourceId) == request.unavailableInputs.end() ? "ready" : "held";
      observation.reason = observation.status == "held" ? "source-unavailable" : "";
      gradeHistory_[{alias, stamp.token}] = observation;
      auto frame = *source; frame.participantId = alias; frame.frameId = stamp.token;
      aliases.push_back(std::move(frame));
      CompositorRenderPlanLayer layer;
      layer.participantId = alias; layer.sourceId = alias;
      layer.hasColorGrade = true; layer.colorGrade = demand.compareOriginal ? CompositorColorGrade{} : demand.grade;
      plan.layers.push_back(std::move(layer));
    }
    ProgramFrame exported;
    exportParticipantTextures(plan, aliases, exported);
    for (const auto& demand : request.gradePreviews) {
      if (!demand.scopesEnabled) { gradeScopes_.erase(demand.instanceId); gradeScopeFailures_.erase(demand.instanceId); continue; }
      const auto frame = std::find_if(aliases.begin(), aliases.end(), [&](const auto& f) { return f.participantId == "grade:" + demand.instanceId; });
      if (frame != aliases.end()) renderGradeScopes(demand, *frame);
    }
    for (const auto& texture : exported.participantSharedTextures) {
      const auto prior = gradeHistory_.find({texture.participantId, texture.frameNumber});
      if (prior == gradeHistory_.end()) continue; // no invented attribution for a pending copy
      auto observation = prior->second; observation.texture = texture;
      if (gradeScopeFailures_.count(observation.demand.instanceId)) observation.scopes.status = "unavailable";
      if (const auto scope = gradeScopes_.find(observation.demand.instanceId); scope != gradeScopes_.end() && !gradeScopeFailures_.count(observation.demand.instanceId)) {
        const auto image = scope->second.renderer.published();
        const auto stamp = scope->second.history.find(image.frameNumber);
        if (stamp != scope->second.history.end() && stamp->second.revision == observation.demand.revision && stamp->second.sourceEpoch == observation.sourceEpoch) {
          observation.scopes = stamp->second; observation.scopes.texture = image;
        }
      }
      result.gradePreviews.push_back(std::move(observation));
    }
    const auto demanded = [&](const std::string& alias) {
      return std::any_of(request.gradePreviews.begin(), request.gradePreviews.end(),
          [&](const auto& demand) { return "grade:" + demand.instanceId == alias; });
    };
    for (auto it = sourceTextures_.begin(); it != sourceTextures_.end();) {
      // Scene rehearsal draws real participant IDs. Keep the worker-owned
      // upload textures it actually drew, without pinning incoming GPU leases.
      const bool usedUpload = !it->second.gpuImage && it->second.lastUsedFrame == frameNumber_;
      it = usedUpload || demanded(it->first) ? std::next(it) : sourceTextures_.erase(it);
    }
    for (auto it = gradeStamps_.begin(); it != gradeStamps_.end();)
      it = demanded(it->first) ? std::next(it) : gradeStamps_.erase(it);
    for (auto it = gradeScopes_.begin(); it != gradeScopes_.end();)
      it = demanded("grade:" + it->first) ? std::next(it) : gradeScopes_.erase(it);
    for (auto it = gradeScopeFailures_.begin(); it != gradeScopeFailures_.end();)
      it = demanded("grade:" + *it) ? std::next(it) : gradeScopeFailures_.erase(it);
    for (auto it = gradeHistory_.begin(); it != gradeHistory_.end();)
      it = !demanded(it->first.first) || (gradeToken_ - it->first.second > 32 && gradeStamps_.at(it->first.first).token != it->first.second)
          ? gradeHistory_.erase(it) : std::next(it);
    if (gpuReadLeases_) gpuReadLeases_->finish();
    context_->Flush();
    result.sourceTextureCreates = sourceTexStats_.textureCreates;
    result.sourceTextureUploads = sourceTexStats_.cachedUploads;
    return result;
  }
  struct GradeStamp {
    std::string sourceId;
    int64_t revision = 0;
    uint64_t epoch = 0;
    int64_t frame = 0, token = 0;
  };
  int64_t gradeToken_ = 0;
  std::map<int64_t,GradePreviewSurface> appearanceHistory_;
  std::map<std::string, GradeStamp> gradeStamps_;
  std::map<std::pair<std::string, int64_t>, GradePreviewSurface> gradeHistory_;
  ProgramMonitorDispatch programMonitorDispatch_;
  int64_t earlyProgramCopySlot_ = -1;
  int64_t earlyProgramCopyKey_ = 0;
  std::unique_ptr<MonitorRenderWorker> monitorWorker_, auxiliaryMonitorWorker_, gradeWorker_;
  std::shared_ptr<D3DVideoConsumer> gpuConsumer_;
  std::unique_ptr<D3DVideoReadLeases> gpuReadLeases_;
  bool strictCpuSources_ = false;
  ProgramSourceAdmissionPolicy programAdmission_;
  bool monitorBatch_ = false, monitorBufferedProgram_ = false;
  ProgramFrameSharedTexture monitorProgram_;
  std::shared_ptr<const void> monitorProgramOwner_;
  std::map<int64_t, std::vector<MultiviewTileRect>> monitorTileHistory_;
  std::vector<MultiviewTileRect> lastMonitorTiles_;
  int64_t lastMonitorTileSequence_ = -1;
  struct ResolvedLayer {
    CompositorRenderPlanLayer plan;
    uint32_t color = 0xff808080;
    const VideoFrame* frame = nullptr;
    ID3D11ShaderResourceView* retainedProgram = nullptr;
  };
  std::shared_ptr<D3DProgramBuffer> currentProgramBuffer() const {
    std::lock_guard<std::mutex> lock(programBufferMutex_); return programBuffer_;
  }
  // The oldest buffer a live resize replaced that the outputs have not drained yet.
  std::shared_ptr<D3DProgramBuffer> retiringProgramBuffer() const {
    std::lock_guard<std::mutex> lock(programBufferMutex_);
    return retiringProgramBuffers_.empty() ? nullptr : retiringProgramBuffers_.front();
  }
  std::deque<std::shared_ptr<D3DProgramBuffer>> retiringProgramBuffersCopy() const {
    std::lock_guard<std::mutex> lock(programBufferMutex_); return retiringProgramBuffers_;
  }
  bool isRetiring(const std::shared_ptr<D3DProgramBuffer>& buffer) const {
    std::lock_guard<std::mutex> lock(programBufferMutex_);
    return std::find(retiringProgramBuffers_.begin(), retiringProgramBuffers_.end(), buffer) != retiringProgramBuffers_.end();
  }
  void noteRetiringFrameTaken() { retiringFramesTaken_.fetch_add(1, std::memory_order_relaxed); }

  // #1612 LIVE RESIZE WITHOUT A GAP. A canvas change used to rebuild the Program
  // buffer synchronously on this render thread: the old buffer and the frames it
  // still held were dropped, render() returned an empty "warming" frame while
  // the new one (several devices and textures) was created, and every output
  // missed those slots. Now a valid buffer of another size keeps serving while
  // its replacement is built on a worker thread (device creation only: the
  // producer device is free-threaded); render() composes at the serving
  // buffer's size meanwhile; on the first tick the replacement is ready it
  // becomes current and the old one RETIRES - its in-flight frames are taken by
  // the outputs before the new buffer's (takeDeliveredProgramFrame). The depth
  // follows the canvas in the same live rebuild (#1640). A failed buffer still
  // rebuilds synchronously; its last delivered picture seeds the replacement's
  // held repeats (#1674), as the serving buffer does for a live one.
  std::shared_ptr<D3DProgramBuffer> adoptOrStartLiveResize(const std::shared_ptr<D3DProgramBuffer>& serving,
                                                         int width, int height, int frames) {
    if (pendingResize_ && (pendingResize_->width != width || pendingResize_->height != height)) {
      // The canvas changed again before the last build finished: let that one
      // finish on its own (it owns its state) and start the size wanted now.
      abandonedResizes_.push_back(std::move(pendingResize_));
    }
    abandonedResizes_.erase(std::remove_if(abandonedResizes_.begin(), abandonedResizes_.end(),
        [](const std::shared_ptr<PendingResize>& r) { return r->done.load(std::memory_order_acquire); }),
        abandonedResizes_.end());
    if (!pendingResize_) {
      auto pending = std::make_shared<PendingResize>();
      pending->width = width; pending->height = height;
      pending->generation = ++programBufferGeneration_;
      pending->startedAt = std::chrono::steady_clock::now();
      ID3D11Device* device = device_.get();
      auto deliver = programBufferDeliveryCallback();
      pending->worker = std::thread([pending, device, frames, deliver] {
        try {
          pending->buffer = std::make_shared<D3DProgramBuffer>(device, pending->width, pending->height, frames,
                                                               pending->generation, deliver);
        } catch (...) { pending->buffer.reset(); }
        pending->done.store(true, std::memory_order_release);
      });
      pending->worker.detach();  // owns only `pending`; joined by its done flag
      pendingResize_ = std::move(pending);
      resizeBuildingPublished_.store(true, std::memory_order_relaxed);
      // A stream reading the encoder export switches with Program: pre-warm the
      // export at the new size now, so the switch does not wait up to 250 ms for it.
      if (encoderExport_)
        nextEncoderExport_ = std::make_unique<D3DDecoupledExport>(device_.get(), width, height, "encoder",
                                                                  D3DDecoupledExport::Creation::Deferred);
      ::corevideo::core::nativeLogf("[program-resize] %dx%d -> %dx%d building off the render thread\n",
          serving->width(), serving->height(), width, height);
      return serving;
    }
    if (!pendingResize_->done.load(std::memory_order_acquire)) return serving;
    auto ready = std::move(pendingResize_);
    const auto buildMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - ready->startedAt).count();
    if (!ready->buffer || !ready->buffer->valid()) {
      ::corevideo::core::nativeLogf("[program-resize] %dx%d build failed after %lld ms; rebuilding in place\n",
          width, height, static_cast<long long>(buildMs));
      return nullptr;  // the synchronous path below retries (and reports) as before
    }
    {
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      // #1685: a previous retiring buffer still undrained stays queued ahead of
      // this one (a rapid double canvas change): the outputs drain both, in order.
      retiringProgramBuffers_.push_back(serving);
      serving->beginRetiring();  // #1674: it drains, repeating only its own slots
      // #1674: a miss before its first frame repeats the serving picture. The
      // weak link follows its later deliveries while it drains; the copy covers
      // the release of a drained buffer before the replacement's first frame.
      if (auto last = serving->latestPicture()) ready->buffer->setPredecessorFrame(std::move(last));
      ready->buffer->setPredecessor(serving);
      programBuffer_ = ready->buffer;
      programBufferFailure_.reset();
    }
    // QA only (#1674): stall the render thread once at each adoption, so a drill
    // can prove the held-repeat path live at a canvas switch (the switch itself
    // no longer stalls). Read from COREVIDEO_QA_SWITCH_STALL_MS at construction;
    // the shell never sets it.
    if (qaSwitchStallMs_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(qaSwitchStallMs_));
    servingProgramFrames_.store(ready->buffer->depth(), std::memory_order_relaxed);
    if (ready->buffer->depth() != serving->depth()) {
      ::corevideo::core::nativeLogf("[program-buffer] depth %d -> %d frames at %dx%d (requested %d)\n", serving->depth(),
          ready->buffer->depth(), width, height, requestedProgramFrames_.load());
    }
    ++liveResizes_;
    liveResizesPublished_.store(liveResizes_, std::memory_order_relaxed);
    resizeBuildingPublished_.store(false, std::memory_order_relaxed);
    ::corevideo::core::nativeLogf("[program-resize] now %dx%d (built in %lld ms); %dx%d retires after its frames are taken\n",
        width, height, static_cast<long long>(buildMs), serving->width(), serving->height());
    return ready->buffer;
  }

  std::function<void(const ProgramFrame&)> programBufferDeliveryCallback() {
    return [this](const ProgramFrame& delivered) {
      if (!delivered.programNv12Shared) return;
      std::lock_guard<std::mutex> lock(vcamSinkMutex_);
      if (vcamSink_) vcamSink_(delivered.programNv12Shared, delivered.programNv12Width, delivered.programNv12Height);
      if (identifiedVcamSink_) identifiedVcamSink_(delivered.programNv12Shared,
          delivered.programNv12Width, delivered.programNv12Height, delivered.frameNumber, delivered.deliveredAt100ns);
    };
  }

  // allowLiveResize: only render() composes at the serving buffer's size; every
  // other caller needs a buffer of exactly this size (the synchronous path).
  std::shared_ptr<D3DProgramBuffer> ensureProgramBuffer(int width, int height, bool allowLiveResize = false) {
    auto buffer = currentProgramBuffer();
    // #1640: the depth follows the canvas (at least 3 above 1080p), so a live
    // canvas change across 1080p also changes the depth: the replacement is
    // built at the new size AND depth, the serving buffer is judged at its own.
    targetProgramWidth_.store(width, std::memory_order_relaxed);
    targetProgramHeight_.store(height, std::memory_order_relaxed);
    const int frames = programBufferFramesFor(width, height);
    if (buffer && buffer->valid() && buffer->dimensions(width, height, frames)) {
      if (pendingResize_) abandonedResizes_.push_back(std::move(pendingResize_));  // changed back before it was ready
      return buffer;
    }
    if (buffer && buffer->valid() &&
        buffer->dimensions(buffer->width(), buffer->height(), programBufferFramesFor(buffer->width(), buffer->height())) &&
        allowLiveResize && width > 0 && height > 0) {
      if (auto serving = adoptOrStartLiveResize(buffer, width, height, frames)) return serving;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < nextProgramBufferAttempt_) return {};

    // Retire the old generation before allocating its replacement. An
    // outstanding reader may finish with its existing lease.
    if (pendingComposition_) {
      pendingComposition_->buffer->cancelComposition(pendingComposition_->reservation);
      pendingComposition_.reset();
    }
    std::shared_ptr<const ProgramFrame> predecessorFrame;
    {
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      if (programBuffer_) {
        retireCounters(*programBuffer_);  // #1674
        predecessorFrame = programBuffer_->lastPublishedFrame();
      }
      programBuffer_.reset();
    }
    servingProgramFrames_.store(0, std::memory_order_relaxed);
    buffer.reset();

    const auto generation = ++programBufferGeneration_;
    const bool retrying = nextProgramBufferAttempt_ != std::chrono::steady_clock::time_point{};
    if (retrying) ::corevideo::core::nativeLogf("[program-buffer-retry] generation=%llu\n",
        static_cast<unsigned long long>(generation));
    ProgramBufferDiagnostics failure;
    try {
      buffer = std::make_shared<D3DProgramBuffer>(device_.get(), width, height, frames, generation,
          programBufferDeliveryCallback());
      if (predecessorFrame) buffer->setPredecessorFrame(std::move(predecessorFrame));  // #1674
      if (!buffer->valid()) {
        failure = buffer->diagnostics();
        failure.requestedFrames = requestedProgramFrames_.load();
        failure.effectiveFrames = frames;
        buffer.reset();  // Free partial GPU allocations during the retry delay.
      }
    } catch (const std::bad_alloc&) {
      failure.requestedFrames = requestedProgramFrames_.load();
      failure.effectiveFrames = frames;
      failure.generation = generation;
      failure.status = "failed";
      failure.initializationFailure = ProgramBufferInitializationFailure::OutOfMemory;
      ::corevideo::core::nativeLogf("[program-buffer-failure] stage=initialize step=buffer-storage generation=%llu slot=-1 hr=0x%08lx\n",
          static_cast<unsigned long long>(generation), static_cast<unsigned long>(E_OUTOFMEMORY));
      buffer.reset();
    }
    if (!buffer) {
      // Wait a full interval after a failed attempt, even if the allocation
      // itself took several display ticks.
      nextProgramBufferAttempt_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      programBufferFailure_ = std::move(failure);
      return {};
    }

    nextProgramBufferAttempt_ = {};
    {
      std::lock_guard<std::mutex> lock(programBufferMutex_);
      programBuffer_ = buffer;
      programBufferFailure_.reset();
    }
    servingProgramFrames_.store(buffer->depth(), std::memory_order_relaxed);
    if (retrying) ::corevideo::core::nativeLogf("[program-buffer-recovered] generation=%llu\n",
        static_cast<unsigned long long>(generation));
    return buffer;
  }
  ID3D11ShaderResourceView* retainedProgramForMultiview() {
    auto buffer = currentProgramBuffer();
    ProgramFrameSharedTexture exported;
    std::shared_ptr<const void> owner;
    if (monitorBatch_) {
      exported = monitorProgram_;
      owner = monitorProgramOwner_;
      if (exported.sharedHandleHex.empty()) owner.reset();
    } else if (buffer) buffer->multiview(exported, owner, programProductionSlot_);
    return programDisplayReader_.copy(device_.get(), context_.get(), owner,
        monitorBatch_ ? monitorProgramTargetNs_ : 0, monitorBatch_ ? monitorProgramDeadlineNs_ : 0,
        monitorBatch_ ? monitorRequest_ : nullptr);
  }

  // Per-participant keyed-mutex shared texture for the GPU multiview tiles.
  // Declared up here so member-function signatures (renderI420ToParticipantTexture)
  // can take it by reference.
  struct ParticipantTex {
    // Private (non-shared) convert target on the render device; the I420->BGRA /
    // graded-BGRA passes and the ungraded UpdateSubresource write here, then the
    // frame is submitted to the decoupled exporter (whose dedicated device owns the
    // shell-facing shared texture). This keeps the per-participant export's
    // consumer coupling off the render context (see D3DDecoupledExport).
    ComPtrLite<ID3D11Texture2D> local;
    ComPtrLite<ID3D11RenderTargetView> localRtv;
    std::unique_ptr<D3DDecoupledExport> exporter;
    int width = 0;
    int height = 0;
    int64_t lastFrameId = -1;  // skip re-uploading an unchanged (held) frame
    uint64_t lastSourceEpoch = 0;
    // Grade last baked into this export; re-upload if it changes even when the
    // frame is held (color-grade slider drag on a static source).
    CompositorColorGrade lastGrade;
  };
  struct GradeScopeWork {
    ParticipantTex input;
    ComPtrLite<ID3D11ShaderResourceView> view;
    D3DGradeScopes renderer;
    std::map<int64_t, GradePreviewSurface::Scopes> history;
  };
  std::map<std::string, GradeScopeWork> gradeScopes_;
  std::set<std::string> gradeScopeFailures_;
  static std::pair<int,int> scopeSourceDimensions(const VideoFrame& frame) {
    if (frame.hasI420()) return {frame.i420Width,frame.i420Height};
    if (frame.hasGpuPixels()) return {frame.gpuPixels->width,frame.gpuPixels->height};
    return {frame.pixelWidth>0?frame.pixelWidth:frame.width,frame.pixelHeight>0?frame.pixelHeight:frame.height};
  }
  void renderGradeScopes(const GradePreviewDemand& demand, const VideoFrame& frame) {
    auto& work = gradeScopes_[demand.instanceId];
    if (!work.input.local) {
      D3D11_TEXTURE2D_DESC desc{}; desc.Width = 256; desc.Height = 144; desc.MipLevels = desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device_->CreateTexture2D(&desc, nullptr, work.input.local.put())) ||
          FAILED(device_->CreateRenderTargetView(work.input.local.get(), nullptr, work.input.localRtv.put())) ||
          FAILED(device_->CreateShaderResourceView(work.input.local.get(), nullptr, work.view.put())) ||
          !work.renderer.initialize(device_.get())) { gradeScopeFailures_.insert(demand.instanceId); gradeScopes_.erase(demand.instanceId); return; }
    }
    const auto grade = demand.scopesOriginal ? CompositorColorGrade{} : demand.grade;
    const auto* source = acquireSourceTex(frame);
    const bool i420 = source ? source->isI420 : frame.hasI420();
    const bool rendered = i420 ? renderI420ToParticipantTexture(frame, work.input, 256, 144, grade, &demand.scopeRoi)
        : renderBgraToParticipantTexture(frame, work.input, 256, 144, grade, &demand.scopeRoi);
    if (!rendered || !work.renderer.render(context_.get(), work.view.get(), vertexShader_.get(),
        demand.histogramMode, demand.waveformMode, demand.scopeView, frame.frameId,
        demand.scopeRoi.enabled && demand.scopeRoi.shape=="circle")) { gradeScopeFailures_.insert(demand.instanceId); return; }
    gradeScopeFailures_.erase(demand.instanceId);
    const auto original = gradeHistory_.find({frame.participantId, frame.frameId});
    if (original == gradeHistory_.end()) return;
    GradePreviewSurface::Scopes stamp;
    stamp.sourceEpoch = original->second.sourceEpoch; stamp.sourceFrameId = original->second.sourceFrameId;
    stamp.captureTimestamp100ns = original->second.captureTimestamp100ns; stamp.revision = demand.revision;
    stamp.original = demand.scopesOriginal; stamp.status = original->second.status;
    const auto size=scopeSourceDimensions(frame);
    stamp.roi = demand.scopeRoi; stamp.roiPixels = demand.scopeRoi.pixels(size.first,size.second);
    work.history[frame.frameId] = stamp;
    const auto published = work.renderer.published().frameNumber;
    for (auto it = work.history.begin(); it != work.history.end();) {
      it = work.history.size() > 32 && it->first != published && it->first != frame.frameId ? work.history.erase(it) : std::next(it);
    }
  }

  static bool gradesEqual(const CompositorColorGrade& a, const CompositorColorGrade& b) {
    return colorGradesEqual(a, b);
  }

  // Per-source GPU texture cache entry. Every source with a stable identity
  // (participantId — Zoom participants AND capture sources carry one) gets its
  // OWN Y/U/V or BGRA texture set, uploaded only when the frame content changes
  // (frameId + buffer identity, the same held-frame dedup the participant export
  // uses). All composite passes (program, multiview, preview) and the export
  // converts sample the cached textures, so a source shown in several places
  // costs ONE upload per new frame instead of one ~3MB Map+memcpy per draw —
  // previously the dominant render-tick cost, and the shared scratch textures
  // additionally thrashed create/destroy whenever mixed-resolution sources
  // alternated draws.
  struct SourceTex {
    std::shared_ptr<const GpuVideoFrame> gpuImage;
    ComPtrLite<ID3D11Texture2D> y;
    ComPtrLite<ID3D11ShaderResourceView> ySrv;
    ComPtrLite<ID3D11Texture2D> u;
    ComPtrLite<ID3D11ShaderResourceView> uSrv;
    ComPtrLite<ID3D11Texture2D> v;
    ComPtrLite<ID3D11ShaderResourceView> vSrv;
    ComPtrLite<ID3D11Texture2D> bgra;
    ComPtrLite<ID3D11ShaderResourceView> bgraSrv;
    int width = 0;
    int height = 0;
    bool isI420 = false;
    int64_t lastFrameId = -1;
    uint64_t lastSourceEpoch = 0;
    // Identity backstop for frameId==0 sources: the zero-copy buffers are
    // immutable, so a pointer change means new content. Never dereferenced.
    const void* lastBuffer = nullptr;
    int64_t lastUsedFrame = 0;  // program frameNumber_ stamp for eviction
  };

  void initializePipeline() {
    std::string error;
    const auto vertexBlob = compileShader(kCompositorVertexShader, "main", "vs_5_0", error);
    if (!vertexBlob) {
      initError_ = "vertex shader: " + error;
      return;
    }
    const auto pixelBlob = compileTilesShader(kCompositorPixelShader, tilesEffectsAvailable_, error);
    if (!pixelBlob) {
      initError_ = "pixel shader: " + error;
      return;
    }

    if (FAILED(device_->CreateVertexShader(vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize(), nullptr, vertexShader_.put()))) {
      initError_ = "CreateVertexShader failed.";
      return;
    }
    if (FAILED(device_->CreatePixelShader(pixelBlob->GetBufferPointer(), pixelBlob->GetBufferSize(), nullptr, pixelShader_.put()))) {
      initError_ = "CreatePixelShader failed.";
      return;
    }
    const auto texturedPixelBlob = compileTilesShader(kCompositorTexturedPixelShader, tilesEffectsAvailable_, error);
    if (!texturedPixelBlob) {
      initError_ = "textured pixel shader: " + error;
      return;
    }
    if (FAILED(device_->CreatePixelShader(texturedPixelBlob->GetBufferPointer(), texturedPixelBlob->GetBufferSize(), nullptr, texturedPixelShader_.put()))) {
      initError_ = "CreatePixelShader (textured) failed.";
      return;
    }
    const auto yuvPixelBlob = compileTilesShader(kCompositorYuvPixelShader, tilesEffectsAvailable_, error);
    if (!yuvPixelBlob) {
      initError_ = "yuv pixel shader: " + error;
      return;
    }
    if (FAILED(device_->CreatePixelShader(yuvPixelBlob->GetBufferPointer(), yuvPixelBlob->GetBufferSize(), nullptr, yuvPixelShader_.put()))) {
      initError_ = "CreatePixelShader (yuv) failed.";
      return;
    }
    const auto overlayPixelBlob = compileShader(kCompositorOverlayPixelShader, "main", "ps_5_0", error);
    if (!overlayPixelBlob) {
      initError_ = "overlay pixel shader: " + error;
      return;
    }
    if (FAILED(device_->CreatePixelShader(overlayPixelBlob->GetBufferPointer(), overlayPixelBlob->GetBufferSize(), nullptr, overlayPixelShader_.put()))) {
      initError_ = "CreatePixelShader (overlay) failed.";
      return;
    }

    if (!tilesEffectsAvailable_)
      ::corevideo::core::nativeLogf("[tiles] shader effect unavailable; rendering clean tiles without border/radius/glow.\n");
    D3D11_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDesc.MinLOD = 0.f;
    samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&samplerDesc, samplerState_.put()))) {
      initError_ = "CreateSamplerState failed.";
      return;
    }

    D3D11_BUFFER_DESC constantDesc{};
    constantDesc.ByteWidth = sizeof(LayerShaderConstants);
    constantDesc.Usage = D3D11_USAGE_DYNAMIC;
    constantDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constantDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&constantDesc, nullptr, constantBuffer_.put()))) {
      initError_ = "CreateBuffer failed.";
      return;
    }

    D3D11_BLEND_DESC blendDesc{};
    blendDesc.RenderTarget[0].BlendEnable = TRUE;
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&blendDesc, blendState_.put()))) {
      initError_ = "CreateBlendState failed.";
      return;
    }
    // Premultiplied-alpha variant for the D2D overlay raster texture (D2D emits
    // premultiplied BGRA; blending it with SRC_ALPHA would double-multiply and
    // fringe the glyph edges).
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    if (FAILED(device_->CreateBlendState(&blendDesc, premultipliedBlendState_.put()))) {
      initError_ = "CreateBlendState (premultiplied) failed.";
      return;
    }
    // NDI graphics key under Fade to black: scales the finished key,
    // colour and alpha alike, by (1 - source alpha). Source colour is unused.
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    if (FAILED(device_->CreateBlendState(&blendDesc, keyFadeBlendState_.put()))) {
      initError_ = "CreateBlendState (key fade) failed.";
      return;
    }

    D3D11_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D11_FILL_SOLID;
    rasterDesc.CullMode = D3D11_CULL_NONE;
    if (FAILED(device_->CreateRasterizerState(&rasterDesc, rasterizerState_.put()))) {
      initError_ = "CreateRasterizerState failed.";
      return;
    }
    rasterDesc.ScissorEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&rasterDesc, scissorRasterizerState_.put()))) {
      initError_ = "CreateRasterizerState (scissor) failed.";
      return;
    }

    pipelineReady_ = true;
    // P9 glass: compiled once with the pipeline. A failure leaves Program
    // working; a glass plate then degrades its frame with a named warning.
    std::string backdropError;
    if (!backdropBlur_.initialize(device_.get(), backdropError))
      ::corevideo::core::nativeLogf("[backdrop] glass pass unavailable: %s\n", backdropError.c_str());
  }

  bool ensureRenderTarget(int width, int height) {
    if (width <= 0 || height <= 0) {
      return false;
    }
    if (renderTarget_ && targetWidth_ == width && targetHeight_ == height) {
      return true;
    }

    renderTarget_ = {};
    renderTargetView_ = {};
    stagingTexture_ = {};
    targetWidth_ = width;
    targetHeight_ = height;

    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(width);
    textureDesc.Height = static_cast<UINT>(height);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&textureDesc, nullptr, renderTarget_.put()))) {
      return false;
    }
    if (FAILED(device_->CreateRenderTargetView(renderTarget_.get(), nullptr, renderTargetView_.put()))) {
      return false;
    }

    // P9 glass scratch is reserved with the Program target (a size change, never
    // a frame), so a glass graphic going to air allocates nothing.
    if (backdropBlur_.ready() && !backdropBlur_.reserve(device_.get(), width, height))
      ::corevideo::core::nativeLogf("[backdrop] glass scratch reservation failed for %dx%d\n", width, height);

    textureDesc.Usage = D3D11_USAGE_STAGING;
    textureDesc.BindFlags = 0;
    textureDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device_->CreateTexture2D(&textureDesc, nullptr, stagingTexture_.put()));
  }

  std::vector<ResolvedLayer> resolveLayers(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames,
      bool frozenSources = false) const {
    std::vector<ResolvedLayer> layers;
    if (!renderPlan.layers.empty()) {
      layers.reserve(renderPlan.layers.size());
      int videoIndex = 0;
      const int videoLayerCount = static_cast<int>(std::count_if(
          renderPlan.layers.begin(),
          renderPlan.layers.end(),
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
          layer.frame = frameForParticipant(frames, layer.plan.participantId, frozenSources || activeComposition_.has_value());
          if (layer.frame == nullptr) {
            warnUnmatchedCaptureLayer(layer.plan.participantId, frames);
          }
        } else if (!layer.plan.mediaAssetId.empty()) {
          layer.color = compositor::slateColorFor(layer.plan.sourceHealth);
          const std::string frameSourceId = layer.plan.sourceId.empty() ? "media:" + layer.plan.mediaAssetId : layer.plan.sourceId;
          layer.frame = frameForParticipant(frames, frameSourceId, frozenSources || activeComposition_.has_value());
          if (layer.frame == nullptr) {
            warnUnmatchedCaptureLayer(frameSourceId, frames);
          }
        } else if (layer.plan.hasFillColor) {
          // A deliberately sourceless layer (e.g. the tiles wall background) —
          // never resolves to a frame; paints the parsed configured colour
          // instead of the default mid-grey ResolvedLayer::color.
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
        // branches solid-vs-textured on layer.frame.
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

  // Guardrail: a capture/media layer that resolves to NO frame renders the
  // bus-health slate (warming/failed, #535 slice 4a) instead of a real frame.
  // That is almost always a key mismatch (the layer's key matches no frame's)
  // or a dead feed / undecoded asset, and it used to fail SILENTLY — the
  // native-UVC key mismatch cost a multi-session hunt, and media layers had NO
  // warning at all. Make it loud: log, rate-limited per key, dumping the
  // available same-prefix frame keys so any mismatch is obvious at a glance.
  // capture:/media: sources only (Zoom participants legitimately come and go,
  // so a missing frame there is not necessarily a bug).
  static void warnUnmatchedCaptureLayer(const std::string& sourceKey,
                                        const std::vector<VideoFrame>& frames) {
    const bool isCapture = sourceKey.rfind("capture:", 0) == 0;
    const bool isMedia = sourceKey.rfind("media:", 0) == 0;
    if (!isCapture && !isMedia) {
      return;
    }
    static std::mutex logMutex;
    static std::map<std::string, int64_t> lastLogMs;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    {
      std::lock_guard<std::mutex> lock(logMutex);
      int64_t& last = lastLogMs[sourceKey];
      if (last != 0 && now - last < 5000) {
        return;
      }
      last = now;
    }
    const char* prefix = isCapture ? "capture:" : "media:";
    std::string available;
    for (const auto& frame : frames) {
      if (frame.participantId.rfind(prefix, 0) != 0) {
        continue;
      }
      if (!available.empty()) {
        available += ", ";
      }
      available += frame.participantId;
      if (!frameHasContent(frame)) {
        available += "(empty)";
      }
    }
    ::corevideo::core::nativeLogf("[compositor] %s layer '%s' has NO matching frame (placeholder tile) - "
                 "available %s frames: [%s]\n",
                 isCapture ? "capture" : "media", sourceKey.c_str(), prefix,
                 available.empty() ? "none" : available.c_str());
  }

  static const VideoFrame* frameForParticipant(const std::vector<VideoFrame>& frames, const std::string& participantId, bool frozenSources = false) {
    if (participantId.empty()) {
      return nullptr;
    }
    for (const auto& frame : frames) {
      if (frame.participantId == participantId && (frameHasContent(frame) ||
          (frozenSources && frame.sourceEpoch != 0 && frame.frameId > 0))) {
        return &frame;
      }
    }
    return nullptr;
  }

  // Sets a viewport from a normalized rect (clamped to the render target).
  void setViewportFromRect(const compositor::LayerRect& rect) {
    D3D11_VIEWPORT viewport{};
    viewport.TopLeftX = rect.x * static_cast<float>(targetWidth_);
    viewport.TopLeftY = rect.y * static_cast<float>(targetHeight_);
    viewport.Width = std::max(0.f, rect.width) * static_cast<float>(targetWidth_);
    viewport.Height = std::max(0.f, rect.height) * static_cast<float>(targetHeight_);
    viewport.MinDepth = 0.f;
    viewport.MaxDepth = 1.f;
    context_->RSSetViewports(1, &viewport);
  }

  void setScissorFromRect(const compositor::LayerRect& rect) {
    D3D11_RECT scissor{};
    scissor.left = std::clamp(
        static_cast<LONG>(std::floor(rect.x * static_cast<float>(targetWidth_))),
        0L,
        static_cast<LONG>(targetWidth_));
    scissor.top = std::clamp(
        static_cast<LONG>(std::floor(rect.y * static_cast<float>(targetHeight_))),
        0L,
        static_cast<LONG>(targetHeight_));
    scissor.right = std::clamp(
        static_cast<LONG>(std::ceil((rect.x + rect.width) * static_cast<float>(targetWidth_))),
        0L,
        static_cast<LONG>(targetWidth_));
    scissor.bottom = std::clamp(
        static_cast<LONG>(std::ceil((rect.y + rect.height) * static_cast<float>(targetHeight_))),
        0L,
        static_cast<LONG>(targetHeight_));
    context_->RSSetScissorRects(1, &scissor);
  }

  // Uploads the layer's color grade + an explicit color + UV transform into the
  // shared constant buffer. Returns false if the buffer could not be mapped.
  bool writeLayerConstants(
      const ResolvedLayer& layer,
      const CompositorRenderPlan& renderPlan,
      uint32_t colorArgb,
      float alpha,
      float uvScaleX,
      float uvScaleY,
      float uvOffsetX,
      float uvOffsetY,
      const float* revealEdge = nullptr) {
    if (!bindAdvancedGrade(layer.plan.hasColorGrade ? layer.plan.colorGrade : renderPlan.colorGrade)) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constantBuffer_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      return false;
    }
    auto* constants = static_cast<LayerShaderConstants*>(mapped.pData);
    *constants = {};
    constants->color[0] = static_cast<float>((colorArgb >> 16) & 0xff) / 255.f;
    constants->color[1] = static_cast<float>((colorArgb >> 8) & 0xff) / 255.f;
    constants->color[2] = static_cast<float>(colorArgb & 0xff) / 255.f;
    constants->color[3] = alpha;
    const auto grade = layer.plan.hasColorGrade ? layer.plan.colorGrade : renderPlan.colorGrade;
    applyColorGradeParams(constants, grade);
    constants->uvScale[0] = uvScaleX;
    constants->uvScale[1] = uvScaleY;
    constants->uvOffset[0] = uvOffsetX;
    constants->uvOffset[1] = uvOffsetY;
    applyYuvParams(constants, yuvShaderParamsForFrame(layer.frame));
    if (tilesEffectsAvailable_) applyTilesDecoration(*constants, layer.plan, targetWidth_, targetHeight_);
    if (revealEdge) std::memcpy(constants->revealEdge, revealEdge, sizeof(constants->revealEdge));
    context_->Unmap(constantBuffer_.get(), 0);
    ID3D11Buffer* buffers[] = {constantBuffer_.get()};
    context_->PSSetConstantBuffers(0, 1, buffers);
    return true;
  }

  // Draws a solid-color quad filling the current viewport (set the viewport to
  // the target rect before calling). Used for borders, letterbox bars, and
  // overlay backgrounds.
  void drawSolidQuad(
      const ResolvedLayer& layer,
      const CompositorRenderPlan& renderPlan,
      const compositor::LayerRect& rect,
      uint32_t colorArgb,
      float alpha) {
    if (rect.width <= 0.f || rect.height <= 0.f || alpha <= 0.f) {
      return;
    }
    setViewportFromRect(rect);
    if (!writeLayerConstants(layer, renderPlan, colorArgb, alpha, 1.f, 1.f, 0.f, 0.f)) {
      return;
    }
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->Draw(3, 0);
  }

  // Diagnostic tracer for the border pass — see the call site in drawBorderPass.
  // OFF unless COREVIDEO_BORDER_TRACE=1. Reports, per layer, the rect the border
  // is actually stroked around and the resulting stroke in CANVAS PIXELS.
  //
  // Note what this will show even on a healthy build: `stroke` is computed from
  // min(rect.width, rect.height) in NORMALIZED units, then applied to both axes —
  // but normalized X and Y map to different pixel scales on a 16:9 canvas, so the
  // left/right edges come out ~1.78x thicker than the top/bottom ones. That is a
  // real asymmetry in the existing math, not a misplacement; the trace prints both
  // so the two can be told apart.
  void traceBorderPass(
      const ResolvedLayer& layer,
      const compositor::LayerRect& rect,
      const compositor::BorderFraming& border,
      float strokeX,
      float strokeY) {
    static const bool enabled = [] {
      const char* v = std::getenv("COREVIDEO_BORDER_TRACE");
      return v != nullptr && v[0] == '1';
    }();
    if (!enabled) {
      return;
    }
    static std::mutex traceMutex;
    static std::map<std::string, std::chrono::steady_clock::time_point> lastLogged;
    const auto now = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(traceMutex);
      auto it = lastLogged.find(layer.plan.layerId);
      if (it != lastLogged.end() &&
          std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second).count() < 2000) {
        return;
      }
      lastLogged[layer.plan.layerId] = now;
    }
    std::fprintf(
        stderr,
        "[border-trace] layer=%s kind=%s style=%s thicknessRaw=%.2f "
        "rect=[%.4f %.4f %.4f %.4f] rectPx=[%.1f %.1f %.1fx%.1f] "
        "strokePx=[x=%.1f y=%.1f] color=%08x\n",
        layer.plan.layerId.c_str(),
        layer.plan.kind.c_str(),
        layer.plan.borderStyle.c_str(),
        static_cast<double>(layer.plan.borderThickness),
        static_cast<double>(rect.x), static_cast<double>(rect.y),
        static_cast<double>(rect.width), static_cast<double>(rect.height),
        static_cast<double>(rect.x) * targetWidth_,
        static_cast<double>(rect.y) * targetHeight_,
        static_cast<double>(rect.width) * targetWidth_,
        static_cast<double>(rect.height) * targetHeight_,
        static_cast<double>(strokeX) * targetWidth_,
        static_cast<double>(strokeY) * targetHeight_,
        border.colorRgba);
  }

  // Strokes a border around `rect` by drawing its four edge quads.
  void drawBorderPass(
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
    // Diagnostic, opt-in via COREVIDEO_BORDER_TRACE=1 (silent otherwise).
    // Prints what each border ACTUALLY strokes, so a "the tally border is in the
    // wrong place" report becomes a measurement instead of pixel-archaeology.
    // Rate-limited per layerId so a 60Hz wall cannot flood the log.
    traceBorderPass(layer, rect, border, strokeX, strokeY);
    const float borderAlpha = std::clamp(alpha * (static_cast<float>((color >> 24) & 0xff) / 255.f), 0.f, 1.f);
    drawSolidQuad(layer, renderPlan, {rect.x, rect.y, rect.width, strokeY}, color, borderAlpha);
    drawSolidQuad(layer, renderPlan, {rect.x, rect.y + rect.height - strokeY, rect.width, strokeY}, color, borderAlpha);
    drawSolidQuad(layer, renderPlan, {rect.x, rect.y, strokeX, rect.height}, color, borderAlpha);
    drawSolidQuad(layer, renderPlan, {rect.x + rect.width - strokeX, rect.y, strokeX, rect.height}, color, borderAlpha);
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
      draw.id = frame.participantId; draw.generation = frame.sourceGeneration;
    }
  }
  bool hasGraphicsSourceDraw(const std::string& id, uint64_t generation) const {
    for (size_t i = 0; i < graphicsSourceDrawCount_; ++i)
      if (graphicsSourceDraws_[i].id == id && graphicsSourceDraws_[i].generation == generation) return true;
    return false;
  }
  void drawLayer(const ResolvedLayer& requestedLayer, const CompositorRenderPlan& renderPlan, long long* uploadUs = nullptr, ProgramFrame* admission = nullptr, ProgramFrame* traceFrame = nullptr) {
    auto layer = requestedLayer;
    VideoFrame admittedImage;
    core::DeliveryReason traceReason = core::DeliveryReason::Ready;
    if (traceFrame && !activeComposition_ && requestedLayer.frame && !compositorLayerIsOverlay(layer.plan) &&
        !(layer.plan.tilesDecoration.enabled && layer.plan.tilesDecoration.glowPass)) {
      core::DeliveryTraceEvent requested;
      requested.stage = core::DeliveryStage::SourceRequested;
      requested.programSequence = frameNumber_; requested.layoutTag = traceFrame->renderPlanSignature;
      requested.sourceTag = core::deliveryTraceTag(requestedLayer.frame->participantId);
      requested.sourceEpoch = requestedLayer.frame->sourceEpoch;
      requested.sourceFrameId = requestedLayer.frame->frameId;
      requested.sourceObservation100ns = requestedLayer.frame->captureTimestamp100ns;
      core::recordDeliveryTrace(requested);
    }
    if (admission && layer.frame && !compositorLayerIsOverlay(layer.plan) &&
        !(layer.plan.tilesDecoration.enabled && layer.plan.tilesDecoration.glowPass)) {
      auto selected = programAdmission_.select(*layer.frame, frameNumber_, [&](const auto& gpu) {
        if (!gpuConsumer_ || !gpuReadLeases_) return false;
        bool compatible = false;
        if (auto planar = std::dynamic_pointer_cast<const D3DI420VideoImage>(gpu)) compatible = planar->view(gpuConsumer_->id) != nullptr;
        else if (auto bgra = std::dynamic_pointer_cast<const D3DVideoImage>(gpu)) compatible = bgra->view(gpuConsumer_->id) != nullptr;
        return compatible && gpuReadLeases_->hold(gpu);
      });
      traceReason = selected.evidence.state == "ready" ? core::DeliveryReason::Ready :
          selected.evidence.state == "held" ? core::DeliveryReason::Held : core::DeliveryReason::Unavailable;
      if (admission->sourceAdmissions.size() < ProgramSourceAdmissionPolicy::kMaxSources)
        admission->sourceAdmissions.push_back(selected.evidence);
      if (selected.evidence.state != "ready") {
        admission->health = "degraded";
        admission->warnings.push_back("source-preparation:" + selected.evidence.sourceId + ":" + selected.evidence.state + ":" + selected.evidence.reason);
      }
      admittedImage = std::move(selected.image); layer.frame = &admittedImage;
    }
    const compositor::LayerRect rect{
        layer.plan.rect.x, layer.plan.rect.y, layer.plan.rect.width, layer.plan.rect.height};
    const float layerAlpha = compositorLayerOpacity(layer.plan);

    if (layer.plan.tilesDecoration.enabled && layer.plan.tilesDecoration.glowPass) {
      if (!tilesEffectsAvailable_) return;
      const auto expanded = tilesGlowRect(layer.plan, targetWidth_, targetHeight_);
      if (layer.plan.hasClipRect) {
        context_->RSSetState(scissorRasterizerState_.get());
        setScissorFromRect({layer.plan.clipRect.x, layer.plan.clipRect.y, layer.plan.clipRect.width, layer.plan.clipRect.height});
      }
      drawSolidQuad(layer, renderPlan, expanded, 0xffffffffu, layerAlpha);
      context_->RSSetState(rasterizerState_.get());
      return;
    }

    // Overlay/lower-third/caption layers go through the raster stage.
    if (layer.plan.hasOverlayContent && compositorLayerIsOverlay(layer.plan)) {
      const bool composited = drawOverlayLayer(layer, renderPlan, rect, layerAlpha, traceFrame);
      if (traceFrame && composited && !layer.plan.graphicsInstanceId.empty()) {
        const auto resource = overlayRaster_.preparedResource();
        if (resource && resource != layer.plan.graphicsPreparedResource)
          traceFrame->graphicsFacts.push_back({layer.plan.graphicsInstanceId, layer.plan.graphicsRevision, "ready", "", resource});
        traceFrame->graphicsFacts.push_back({layer.plan.graphicsInstanceId, layer.plan.graphicsRevision, "draw-submitted", ""});
        traceFrame->graphicsFacts.back().exiting = layer.plan.graphicsExiting;
      }
      return;
    }

    // --- Item 8: per-source framing. ---
    // Compute the framing in canvas-pixel proportions so aspect comparisons are
    // correct (the rect is normalized to the canvas), then resolve the on-screen
    // content rect (letterbox) and the sampled source UV window (cover/zoom/pan).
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
    const compositor::LayerRect aspectRect{
        0.f,
        0.f,
        rect.width * static_cast<float>(targetWidth_),
        rect.height * static_cast<float>(targetHeight_)};
    const auto framing = compositor::computeSourceFraming(
        sourceWidth,
        sourceHeight,
        aspectRect,
        layer.plan.fitMode,
        layer.plan.sourceScale,
        layer.plan.sourceOffsetX,
        layer.plan.sourceOffsetY, layer.plan.sourceCropLeftPercent, layer.plan.sourceCropRightPercent);

    // The on-screen rectangle of a framing's full rendered source layer.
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

    // Prefer the GPU I420->RGB path for Zoom participants; fall back to the
    // BGRA textured path for capture/media frames, and to the solid-color shader
    // when the layer has no decoded pixels at all. Sources with a stable id bind
    // their cached per-source textures (uploaded only on content change); frames
    // without one (media layers) take the legacy shared-scratch upload.
    const auto uploadStart = uploadUs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    SourceTex* sourceTex = layer.frame != nullptr ? acquireSourceTex(*layer.frame, admission == nullptr) : nullptr;
    // A prepared BGRA view can coexist with the original I420 planes retained
    // for ISO. Select the shader from the admitted texture, not that CPU copy.
    const bool isI420 = sourceTex ? sourceTex->isI420 : layer.frame != nullptr && layer.frame->hasI420();
    const bool textured = layer.retainedProgram != nullptr || sourceTex != nullptr ||
        (admission == nullptr && layer.frame != nullptr &&
         (isI420 ? uploadLayerI420Texture(*layer.frame)
                 : (layer.frame->hasPixels() && uploadLayerTexture(*layer.frame))));
    if (uploadUs) {
      *uploadUs += std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - uploadStart).count();
    }
    const auto bindSource = [&] {
      if (textured) {
        ID3D11SamplerState* samplers[] = {samplerState_.get()};
        context_->PSSetSamplers(0, 1, samplers);
        if (isI420) {
          context_->PSSetShader(yuvPixelShader_.get(), nullptr, 0);
          ID3D11ShaderResourceView* views[] = {
              sourceTex ? sourceTex->ySrv.get() : yTextureView_.get(),
              sourceTex ? sourceTex->uSrv.get() : uTextureView_.get(),
              sourceTex ? sourceTex->vSrv.get() : vTextureView_.get()};
          context_->PSSetShaderResources(0, 3, views);
        } else {
          context_->PSSetShader(texturedPixelShader_.get(), nullptr, 0);
          ID3D11ShaderResourceView* views[] = {layer.retainedProgram ? layer.retainedProgram : sourceTex ? sourceTex->bgraSrv.get() : layerTextureView_.get()};
          context_->PSSetShaderResources(0, 1, views);
        }
      } else {
        context_->PSSetShader(pixelShader_.get(), nullptr, 0);
      }
    };

    // #1383 Fit + blur (compositor/FitBlur.h): (a) the source "fill"-framed
    // into the box, (b) the box blurred in place by the glass pass with its
    // loads confined to the box, (c) the sharp "fit" pass below. Without
    // pixels there is nothing to blur and the layer frames like "fit". If the
    // pass cannot run, the bars are fit's plain bars and the frame is
    // degraded with a named warning: never a sharp or fake fill.
    compositor::BackdropDraw fitBlurDraw;
    ComPtrLite<ID3D11RenderTargetView> fitBlurView;
    ComPtrLite<ID3D11Texture2D> fitBlurTexture;
    bool fitBlur = false;
    if (compositor::isFitBlurMode(layer.plan.fitMode) && framing.hasLetterbox && textured && layerAlpha > 0.f) {
      fitBlur = compositor::resolveFitBlurDraw(rect, layerAlpha, targetWidth_, targetHeight_, fitBlurDraw) &&
          boundTarget(fitBlurView, fitBlurTexture) && backdropBlur_.ready() &&
          backdropBlur_.reserve(device_.get(), targetWidth_, targetHeight_);
      if (!fitBlur) fitBlurFailedThisFrame_ = true;
    }
    // Letterbox bars: paint the full layer rect dark first when the content is
    // inset, so fit/contain shows bars (matching the CPU preview).
    if (framing.hasLetterbox && !fitBlur) {
      drawSolidQuad(layer, renderPlan, rect, 0xff05080cu, layerAlpha);
    }
    if (fitBlur) {
      const auto fill = compositor::computeSourceFraming(
          sourceWidth, sourceHeight, aspectRect, "fill", layer.plan.sourceScale, layer.plan.sourceOffsetX,
          layer.plan.sourceOffsetY, layer.plan.sourceCropLeftPercent, layer.plan.sourceCropRightPercent);
      setViewportFromRect(imageRectOf(fill));
      if (writeLayerConstants(layer, renderPlan, layer.color, layerAlpha, crop.width, 1.f, crop.left, 0.f)) {
        bindSource();
        context_->RSSetState(scissorRasterizerState_.get());
        setScissorFromRect(rect);
        context_->Draw(3, 0);
      }
      ID3D11ShaderResourceView* unbound[] = {nullptr, nullptr, nullptr};
      context_->PSSetShaderResources(0, isI420 ? 3 : 1, unbound);
      const bool blurred = backdropBlur_.apply(context_.get(), fitBlurTexture.get(), fitBlurView.get(), targetWidth_,
                                               targetHeight_, fitBlurDraw);
      restoreAfterBackdropPass(fitBlurView.get());
      if (!blurred) {
        fitBlurFailedThisFrame_ = true;
        drawSolidQuad(layer, renderPlan, rect, 0xff05080cu, layerAlpha);
      }
    }

    // Main content pass: viewport = full rendered source layer; scissor = slot.
    // This keeps source X/Y relative to the original layer, then clips the
    // result to the source box, matching a layer-based SuperSource model.
    setViewportFromRect(imageRect);
    if (!writeLayerConstants(layer, renderPlan, layer.color, layerAlpha, crop.width, 1.f, crop.left, 0.f)) {
      return;
    }
    bindSource();
    context_->RSSetState(scissorRasterizerState_.get());
    setScissorFromRect(rect);
    context_->Draw(3, 0);
    if (traceFrame && renderPlan.layers.size() == 1 && textured && layer.frame &&
        traceReason == core::DeliveryReason::Ready && !layer.retainedProgram &&
        !qaCounterContext_ && !layer.plan.tilesDecoration.enabled && !layer.plan.hasClipRect &&
        !layer.plan.hasChromaKey && layer.plan.borderStyle == "none" && layerAlpha == 1.f &&
        rect.x == 0.f && rect.y == 0.f && rect.width == 1.f && rect.height == 1.f &&
        sourceWidth * targetHeight_ == sourceHeight * targetWidth_ &&
        layer.plan.sourceScale == 1.f && layer.plan.sourceOffsetX == 0.f && layer.plan.sourceOffsetY == 0.f &&
        layer.plan.sourceCropLeftPercent == 0.f && layer.plan.sourceCropRightPercent == 0.f &&
        gradeIsIdentity(layer.plan.hasColorGrade ? layer.plan.colorGrade : renderPlan.colorGrade)) {
      traceFrame->recordingIsoSourceId = layer.plan.sourceId;
    }
    if (traceFrame && layer.frame) {
      core::DeliveryTraceEvent event;
      event.stage = core::DeliveryStage::SourceAdmitted;
      event.programSequence = frameNumber_; event.layoutTag = traceFrame->renderPlanSignature;
      event.sourceTag = core::deliveryTraceTag(layer.frame->participantId);
      event.sourceEpoch = layer.frame->sourceEpoch; event.sourceFrameId = layer.frame->frameId;
      event.sourceObservation100ns = layer.frame->captureTimestamp100ns;
      event.reason = textured ? traceReason : core::DeliveryReason::Unavailable;
      core::recordDeliveryTrace(event);
    }
    if (textured && layer.frame && layer.frame->sourceGeneration && (layer.plan.kind == "participant-video" || layer.plan.kind == "screen-share") && layerAlpha > 0)
      recordGraphicsSourceDraw(*layer.frame);
    if(traceFrame && renderPlan.observeGraphicsSubjects && textured && layer.frame && layerAlpha>0 &&
        (layer.plan.kind=="participant-video"||layer.plan.kind=="screen-share") && traceFrame->graphicsFacts.size()<128) {
      // Local screens/windows use the generic capture-input video layer. Their
      // actual drawn frame selector, not only Zoom's screen-share layer kind,
      // identifies presentation content for the explicit suppression policy.
      const bool sharing = layer.plan.kind == "screen-share" ||
          layer.frame->participantId.rfind("capture:screen:", 0) == 0 ||
          layer.frame->participantId.rfind("capture:window:", 0) == 0;
      const auto state=sharing?"share-draw-submitted":"source-draw-submitted";
      const auto identity="source:"+layer.frame->participantId;
      if(std::none_of(traceFrame->graphicsFacts.begin(),traceFrame->graphicsFacts.end(),[&](const auto& fact){return fact.state==state&&fact.instanceId==identity&&fact.revision==layer.frame->sourceGeneration;}))
        traceFrame->graphicsFacts.push_back({identity,layer.frame->sourceGeneration,state,""});
    }
    context_->RSSetState(rasterizerState_.get());
    if (textured) {
      ID3D11ShaderResourceView* nullViews[] = {nullptr, nullptr, nullptr};
      context_->PSSetShaderResources(0, isI420 ? 3 : 1, nullViews);
      context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    }

    // bus health on air (#535 slice 4a, R4): a failed OR stalled-with-no-frame
    // source's slate carries its display name so an operator can tell WHICH
    // source died at a glance. slateColorFor() already paints both the same
    // dark failed colour; this draws the matching name label for both.
    if (layer.frame == nullptr &&
        (layer.plan.sourceHealth == "failed" || layer.plan.sourceHealth == "stalled")) {
      drawFailedSlateName(layer, renderPlan, rect, layerAlpha);
    }

    // --- Item 8: border pass around the full layer rect. ---
    const auto border = compositor::computeBorderFraming(
        layer.plan.borderStyle, layer.plan.borderColor, layer.plan.borderThickness);
    drawBorderPass(layer, renderPlan, rect, border, layerAlpha);
  }

  // bus health on air (#535 slice 4a), I-1 (fix round 1): renders the failed
  // slate's source name as a SMALL LABEL anchored bottom-left of the layer —
  // NOT the full-canvas lower-third band a bare CompositorOverlayContent
  // would raster (default brand accent bar + ~34%-height headline). Width is
  // capped at 40% of the layer rect (or a rough text-width estimate, if
  // smaller); height is 8% of the layer rect. brandColor is set to the slate
  // colour so the lower-third's accent bar (normally brand-teal) is
  // invisible against it. Mirrors drawOverlayLayer's textured branch
  // (premultiplied blend + the overlay pixel shader, scissored to the layer/
  // clip rect like drawOverlayLayer does) but with no key-transform
  // animation — this is not an overlay layer. Skips silently if the raster
  // is unavailable (D2D/DirectWrite missing) — the colour-only slate still
  // shows on air.
  void drawFailedSlateName(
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
    // Rough text-width estimate: average glyph advance ~55% of the line
    // height for a typical UI font, plus a little breathing room either
    // side. This is an ESTIMATE, not a DirectWrite measurement — it only
    // needs to keep short names from reserving the full 40% cap.
    const float labelHeightPx = labelHeight * static_cast<float>(targetHeight_);
    const float estTextWidthPx = labelHeightPx * 0.55f * static_cast<float>(name.size()) + labelHeightPx;
    const float estTextWidthFrac = targetWidth_ > 0 ? estTextWidthPx / static_cast<float>(targetWidth_) : rect.width;
    const float maxLabelWidth = rect.width * 0.4f;
    const float labelWidth = (std::min)(maxLabelWidth, estTextWidthFrac);
    if (labelWidth <= 0.f) {
      return;
    }
    const compositor::LayerRect labelRect{
        rect.x,
        rect.y + rect.height - labelHeight,
        labelWidth,
        labelHeight,
    };

    char hexBuf[8];
    std::snprintf(hexBuf, sizeof(hexBuf), "#%06x", compositor::kFailedSlateRgba & 0xffffffu);
    CompositorOverlayContent content;
    content.title = name;
    content.brandColor = hexBuf;  // hides the lower-third accent bar against the slate
    // NOTE: brandBackgroundColor is NOT set here — the raster never paints a band
    // background from it (CompositorOverlayRaster clears to transparent and draws
    // only the accent bar + text; see the "band background is NOT painted here"
    // comment at its BeginDraw site), so there is no plate to blend.

    ID3D11ShaderResourceView* overlayView = overlayRaster_.rasterOverlayTexture(
        device_.get(), context_.get(), content, labelRect, targetWidth_, targetHeight_);
    if (overlayView == nullptr) return;
    if (!gpuReadLeases_ || !gpuReadLeases_->hold(overlayRaster_.lease())) {
      overlayRaster_.refuseGpuLease(); return;
    }

    const compositor::LayerRect clip = layer.plan.hasClipRect
        ? compositor::LayerRect{layer.plan.clipRect.x, layer.plan.clipRect.y,
                                layer.plan.clipRect.width, layer.plan.clipRect.height}
        : rect;
    context_->RSSetState(scissorRasterizerState_.get());
    setScissorFromRect(clip);
    setViewportFromRect(labelRect);
    if (!writeLayerConstants(layer, renderPlan, 0xffffffffu, layerAlpha, 1.f, 1.f, 0.f, 0.f)) {
      context_->RSSetState(rasterizerState_.get());
      return;
    }
    context_->OMSetBlendState(premultipliedBlendState_.get(), nullptr, 0xffffffffu);
    context_->PSSetShader(overlayPixelShader_.get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {overlayView};
    ID3D11SamplerState* samplers[] = {samplerState_.get()};
    context_->PSSetShaderResources(0, 1, views);
    context_->PSSetSamplers(0, 1, samplers);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* nullViews[] = {nullptr};
    context_->PSSetShaderResources(0, 1, nullViews);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());
  }

  // Preview Q&A blink (owner show 2026-12-25): a graphics instance in this plan that was not drawn is counted and
  // logged at most once per 10 s per compositor, with the count since the previous line. The isolated monitor
  // backend has its own device, so it rasters every graphic itself: the Program device's prepared picture is not
  // compatible there and cannot cover a missing raster the way it does on Program.
  void noteGraphicsUndrawn(const ResolvedLayer& layer, const char* reason) {
    ++graphicsUndrawn_;
    const auto now = std::chrono::steady_clock::now();
    if (graphicsUndrawnLoggedAt_ != std::chrono::steady_clock::time_point{} &&
        now - graphicsUndrawnLoggedAt_ < std::chrono::seconds(10)) return;
    graphicsUndrawnLoggedAt_ = now;
    core::nativeLogf("[graphics-undrawn] backend=%s layer=%s reason=%s state=%s frame=%lld count=%llu\n",
        monitorBackend_ ? "monitor" : "program", layer.plan.layerId.c_str(), reason, overlayRaster_.preparationState(),
        static_cast<long long>(frameNumber_), static_cast<unsigned long long>(graphicsUndrawn_ - graphicsUndrawnAtLog_));
    graphicsUndrawnAtLog_ = graphicsUndrawn_;
  }
  uint64_t graphicsUndrawn_ = 0, graphicsUndrawnAtLog_ = 0;
  std::chrono::steady_clock::time_point graphicsUndrawnLoggedAt_{};

  // --- Item 9: overlay/lower-third/caption raster stage. ---
  // Rasters the overlay's real content (DirectWrite text + WIC image) into a
  // immutable GPU texture prepared on the WIC/DirectWrite owner, then composites it with
  // the animated keyPhase transform. The texture is cached by content signature
  // (see rasterOverlayTexture) so the raster cost is paid only when the text,
  // brand styling, or target size changes — never per frame. Falls back to the
  // deterministic band + accent draw if D2D/DirectWrite is unavailable.
  bool drawOverlayLayer(
      const ResolvedLayer& layer,
      const CompositorRenderPlan& renderPlan,
      const compositor::LayerRect& rect,
      float layerAlpha, ProgramFrame* traceFrame = nullptr) {
    if (layer.plan.graphicsBoundSourceGeneration && !hasGraphicsSourceDraw(layer.plan.graphicsBoundParticipantId,
        layer.plan.graphicsBoundSourceGeneration)) return false;
    bool composited = false;
    const auto& overlay = layer.plan.overlay;
    const auto key = compositor::computeOverlayKeyTransform(
        overlay.keyPhase, overlay.keyProgress, overlay.keyPosition, rect.height);
    if (!key.visible || key.alpha <= 0.001f) {
      return false;
    }
    const float alpha = std::clamp(layerAlpha * key.alpha, 0.f, 1.f);
    if (alpha <= 0.f) {
      return false;
    }

    // Animated slide (and renderer-compatible scale) about the rect center.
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

    // Instance revisions become visible only after their complete raster exists.
    // Legacy overlay fallback remains compatible while it prepares.
    ID3D11ShaderResourceView* overlayView = overlayRaster_.rasterOverlayTexture(
        device_.get(), context_.get(), overlay, rect, targetWidth_, targetHeight_, {}, !layer.plan.graphicsInstanceId.empty(), layer.plan.graphicsPreparedResource);
    bool leaseRefused = false;
    if (overlayView && (!gpuReadLeases_ || !gpuReadLeases_->hold(overlayRaster_.lease()))) {
      overlayRaster_.refuseGpuLease(); overlayView = nullptr; leaseRefused = true;
    }
    if (overlay.holdLastRaster) {
      // #1073 Tiles name line: a reflow resizes every band at once and the
      // raster queue is bounded, so "preparing" can last several frames on a
      // big wall. Draw the layer's previous raster (the viewport scales it to
      // the new band) until the new one is ready, and never the bare accent
      // bar below: a tick with no text is worse than a name a few frames old.
      const auto widthPx = int(std::lround(double(rect.width) * targetWidth_));
      const auto heightPx = int(std::lround(double(rect.height) * targetHeight_));
      overlayView = retainedOverlayRasters_.resolve(layer.plan.layerId, overlayView,
          overlayView ? overlayRaster_.lease() : nullptr, widthPx, heightPx, frameNumber_);
      if (overlayView) {
        const auto* retained = retainedOverlayRasters_.find(layer.plan.layerId);
        if (!retained || !gpuReadLeases_ || !gpuReadLeases_->hold(retained->lease)) overlayView = nullptr;
      }
      if (!overlayView) return false;
    }
    if (!layer.plan.graphicsInstanceId.empty() && !overlayView) {
      noteGraphicsUndrawn(layer, leaseRefused ? "gpu-lease-refused" : "raster-unavailable");
      return false;
    }
    if (layer.plan.graphicsAwaitingEntrance) {
      if (traceFrame) traceFrame->graphicsFacts.push_back({layer.plan.graphicsInstanceId,layer.plan.graphicsRevision,"composition-eligible",""});
      return false;
    }

    // P9 glass: blur the Program already beneath each plate before any of the
    // graphic's own pixels land on it. Read the plate list now: it belongs to
    // the raster adopted above (the next raster call replaces it).
    if (overlayView && !overlay.holdLastRaster) {
      if (const auto backdrops = overlayRaster_.activeBackdrops())
        drawBackdrops(*backdrops, overlay, animated, clip, alpha);
    }

    // Brand-styled band background.
    context_->RSSetState(scissorRasterizerState_.get());
    setScissorFromRect(clip);
    if (!overlay.appearance.enabled || overlay.isCaption) drawSolidQuad(layer, renderPlan, animated, background, alpha);

    // If a DirectWrite/WIC raster is available, composite it over the band; the
    // texture carries the real text/image pixels. Otherwise fall back to the
    // accent bar so the overlay region is still non-uniform/brand-styled.
    // Sizing/caching uses the un-animated rect so a build-in/out animation
    // scales the SAME cached texture (via the viewport) instead of re-rastering
    // every frame of the key transition.
    if (overlayView) {
      context_->RSSetState(scissorRasterizerState_.get());
      context_->OMSetBlendState(premultipliedBlendState_.get(), nullptr, 0xffffffffu);
      context_->PSSetShader(overlayPixelShader_.get(), nullptr, 0);
      ID3D11ShaderResourceView* views[] = {overlayView};
      ID3D11SamplerState* samplers[] = {samplerState_.get()};
      context_->PSSetShaderResources(0, 1, views);
      context_->PSSetSamplers(0, 1, samplers);
      const auto draw = [&](const compositor::LayerRect& destination, const compositor::LayerRect& scissor,
                            float opacity, float u, float v, float x, float y, const float* revealEdge) {
        setScissorFromRect(scissor);
        setViewportFromRect(destination);
        if (writeLayerConstants(layer, renderPlan, 0xffffffffu, opacity, u, v, x, y, revealEdge)) {
          context_->Draw(3, 0);
          composited = true;
        }
      };
      if (const auto layout = overlayRaster_.activeRuns()) {
        // Run geometry (motion, P5 reveal edge, P7 loops, crawl) is the shared
        // graphics::placeRun; this loop only maps it to D3D11 state.
        const auto state = overlay.graphicsMotion.value_or(graphics::GraphicsMotionState{});
        const auto toRect = [&](const graphics::GraphicsBox& box) {
          return compositor::LayerRect{animated.x + float(box.x / layout->width) * animated.width,
              animated.y + float(box.y / layout->height) * animated.height,
              float(box.width / layout->width) * animated.width,
              float(box.height / layout->height) * animated.height};
        };
        graphics::GraphicsRunPlacement placement;
        for (size_t i = 0; i < layout->runs.size(); ++i) {
          if (!graphics::placeRun(*layout, i, state, overlay.graphicsCrawlDistance, placement)) continue;
          const auto& slice = layout->slices[i];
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
          graphics::revealEdgeConstants(placement.edge, layout->width, layout->height,
              animated.x, animated.y, animated.width, animated.height, int(targetWidth_), int(targetHeight_), revealEdge);
          // #1420 focus pull: only a run blurring by at least kFocusBlurMinBlurPx
          // does any focus work; every other run takes the sharp draw below.
          if (compositor::focusBlurRuns(placement.blurPx) &&
              drawFocusRun(*layout, i, placement, destination, scissor, alpha * float(placement.opacity), revealEdge,
                           overlayView)) {
            composited = true;
            continue;
          }
          draw(destination, scissor, alpha * float(placement.opacity),
              float(slice.width) / layout->atlasWidth, float(slice.height) / layout->atlasHeight,
              float(slice.x) / layout->atlasWidth, float(slice.y) / layout->atlasHeight, revealEdge);
        }
      } else {
        draw(animated, clip, alpha, 1.f, 1.f, 0.f, 0.f, nullptr);
      }
      ID3D11ShaderResourceView* nullViews[] = {nullptr};
      context_->PSSetShaderResources(0, 1, nullViews);
      context_->PSSetShader(pixelShader_.get(), nullptr, 0);
      context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    } else {
      context_->RSSetState(scissorRasterizerState_.get());
      setScissorFromRect(clip);
      // Accent bar: left edge for lower-thirds, top edge for captions.
      if (overlay.isCaption) {
        drawSolidQuad(layer, renderPlan, {animated.x, animated.y, animated.width, animated.height * 0.10f}, accent, alpha);
      } else {
        drawSolidQuad(layer, renderPlan, {animated.x, animated.y, animated.width * 0.04f, animated.height}, accent, alpha);
      }
    }
    context_->RSSetState(rasterizerState_.get());
    return composited;
  }

  // #1420 focus pull: draws run `run` as a blur of its OWN atlas slice (never
  // the target beneath it) into the bound target, then restores the overlay
  // run state the sharp loop relies on. False when the run should draw sharp:
  // nothing to blur (resolve declines), or the pass failed, which also marks
  // the frame `graphics-focus-unavailable`. Called only while the run blurs.
  bool drawFocusRun(const graphics::GraphicsRunLayout& layout, size_t run, const graphics::GraphicsRunPlacement& placement,
                    const compositor::LayerRect& destination, const compositor::LayerRect& scissor, float opacity,
                    const float revealEdge[4], ID3D11ShaderResourceView* atlas) {
    compositor::FocusBlurDraw focus;
    if (!compositor::resolveFocusBlurDraw(layout, run, placement, destination, scissor, opacity, revealEdge, targetWidth_,
                                          targetHeight_, focus))
      return false;
    // Cover exactly the sharp draw's pixels (its right/bottom edge is the viewport scissor).
    compositor::clipToD3D11ViewportScissor(focus);
    if (focus.bounds.empty()) return true;  // the sharp draw would cover no pixel either
    ComPtrLite<ID3D11RenderTargetView> view;
    context_->OMGetRenderTargets(1, view.put(), nullptr);  // adds the reference ComPtrLite releases
    // Grows the scratch only for a secondary target larger than Program (once).
    const bool ok = view && !compositor::focusBlurUnavailableForTest() && backdropBlur_.ready() &&
        backdropBlur_.reserve(device_.get(), targetWidth_, targetHeight_) &&
        backdropBlur_.applyRun(context_.get(), atlas, layout.atlasWidth, layout.atlasHeight, view.get(), targetWidth_,
                               targetHeight_, focus);
    if (!ok) focusFailedThisFrame_ = true;
    if (view) {
      // applyRun binds its own shaders and states: put back the overlay run's.
      restoreAfterBackdropPass(view.get());
      ID3D11ShaderResourceView* views[] = {atlas};
      context_->RSSetState(scissorRasterizerState_.get());
      context_->OMSetBlendState(premultipliedBlendState_.get(), nullptr, 0xffffffffu);
      context_->PSSetShader(overlayPixelShader_.get(), nullptr, 0);
      context_->PSSetShaderResources(0, 1, views);
    }
    return ok;
  }

  // P9 true backdrop blur (compositor/BackdropBlur.h, D3D11BackdropBlur). Runs
  // on whatever target this pass has bound (Program, Preview, multiview), so a
  // glass graphic looks the same on every monitor. Skipped in the NDI graphics
  // key pass: a key is composited downstream over pictures this core never
  // sees, so there is nothing true to blur; the plate's fill still keys.
  void drawBackdrops(const graphics::GraphicsBackdropSet& backdrops, const CompositorOverlayContent& overlay,
                     const compositor::LayerRect& animated, const compositor::LayerRect& clip, float alpha) {
    if (!backdropsEnabled_ || backdrops.plates.empty()) return;
    ComPtrLite<ID3D11RenderTargetView> view;
    ComPtrLite<ID3D11Texture2D> texture;
    boundTarget(view, texture);
    const auto state = overlay.graphicsMotion.value_or(graphics::GraphicsMotionState{});
    bool drew = false;
    for (const auto& plate : backdrops.plates) {
      compositor::BackdropDraw draw;
      if (!compositor::resolveBackdropDraw(plate, backdrops, state, animated, clip, alpha, targetWidth_, targetHeight_, draw))
        continue;
      // Grows only for a secondary target larger than Program (once).
      const bool ok = texture && backdropBlur_.ready() &&
          backdropBlur_.reserve(device_.get(), targetWidth_, targetHeight_) &&
          backdropBlur_.apply(context_.get(), texture.get(), view.get(), targetWidth_, targetHeight_, draw);
      if (!ok) backdropFailedThisFrame_ = true;
      drew = true;
    }
    if (!drew) return;
    restoreAfterBackdropPass(view.get());
  }

  // The render target this pass has bound (Program, Preview, multiview) and
  // its texture, for the backdrop pass to copy from. False when either is
  // missing (the pass then refuses and the caller degrades the frame).
  bool boundTarget(ComPtrLite<ID3D11RenderTargetView>& view, ComPtrLite<ID3D11Texture2D>& texture) {
    context_->OMGetRenderTargets(1, view.put(), nullptr);  // adds the reference ComPtrLite releases
    ComPtrLite<ID3D11Resource> resource;
    if (view) view->GetResource(resource.put());
    if (resource) resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put()));
    return view && texture;
  }

  // Restores the compositor's pipeline state after D3D11BackdropBlur::apply
  // (which binds its own shaders, states, viewport and constant buffer).
  void restoreAfterBackdropPass(ID3D11RenderTargetView* view) {
    if (view) {
      ID3D11RenderTargetView* targets[] = {view};
      context_->OMSetRenderTargets(1, targets, nullptr);
    }
    ID3D11Buffer* buffers[] = {constantBuffer_.get()};
    ID3D11SamplerState* samplers[] = {samplerState_.get()};
    context_->PSSetConstantBuffers(0, 1, buffers);
    context_->PSSetSamplers(0, 1, samplers);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());
  }

  // The DirectWrite/WIC/D2D overlay-texture raster (ensureOverlayRasterFactories
  // / decodeOverlayImage / drawOverlayTextLine / rasterOverlayTexture) now lives
  // in compositor/CompositorOverlayRaster.{h,cpp}; drawOverlayLayer above calls
  // overlayRaster_.rasterOverlayTexture(). A GPU read lease fences cache retirement.

  bool uploadLayerTexture(const VideoFrame& frame) {
    CpuStageScope timing(profileMvActive_, stageProfileNs_[MvUpload]);
    if (!frame.hasPixels()) {
      return false;
    }
    const int width = frame.pixelWidth;
    const int height = frame.pixelHeight;
    if (!layerTexture_ || layerTextureWidth_ != width || layerTextureHeight_ != height) {
      layerTexture_ = {};
      layerTextureView_ = {};
      layerTextureWidth_ = width;
      layerTextureHeight_ = height;
      if (!createBgraDynamicTexture(width, height, layerTexture_, layerTextureView_)) {
        layerTexture_ = {};
        layerTextureView_ = {};
        layerTextureWidth_ = 0;
        layerTextureHeight_ = 0;
        return false;
      }
    }

    if (!uploadBgraPixels(layerTexture_.get(), frame)) {
      return false;
    }
    ++sourceTexStats_.scratchUploads;
    return true;
  }

  // Creates a dynamic (CPU-writable) BGRA texture + SRV.
  bool createBgraDynamicTexture(int width, int height, ComPtrLite<ID3D11Texture2D>& texture,
                                ComPtrLite<ID3D11ShaderResourceView>& view) {
    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(width);
    textureDesc.Height = static_cast<UINT>(height);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DYNAMIC;
    textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&textureDesc, nullptr, texture.put()))) {
      return false;
    }
    if (FAILED(device_->CreateShaderResourceView(texture.get(), nullptr, view.put()))) {
      texture = {};
      return false;
    }
    return true;
  }

  // Maps a dynamic BGRA texture and copies the frame's pixel rows (honoring both
  // the source stride and the mapped RowPitch).
  bool uploadBgraPixels(ID3D11Texture2D* texture, const VideoFrame& frame) {
    const auto uploadStart = std::chrono::steady_clock::now();
    if (monitorBatch_) programDisplayReader_.checkpoint(30);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      return false;
    }
    if (monitorBatch_) programDisplayReader_.checkpoint(31);
    const auto mapEnd = std::chrono::steady_clock::now();
    const auto* source = frame.pixels->data();
    const auto sourceStride = static_cast<size_t>(frame.pixelStride);
    auto* destination = static_cast<uint8_t*>(mapped.pData);
    const size_t rowBytes = static_cast<size_t>(frame.pixelWidth) * 4u;
    for (int y = 0; y < frame.pixelHeight; ++y) {
      std::memcpy(destination + static_cast<size_t>(y) * mapped.RowPitch, source + static_cast<size_t>(y) * sourceStride, rowBytes);
    }
    if (monitorBatch_) programDisplayReader_.checkpoint(32);
    context_->Unmap(texture, 0);
    if (monitorBatch_) programDisplayReader_.checkpoint(33);
    const auto uploadEnd = std::chrono::steady_clock::now();
    if (uploadEnd - uploadStart >= std::chrono::milliseconds(4) &&
        uploadEnd - lastSlowUploadLog_ >= std::chrono::seconds(1)) {
      ::corevideo::core::nativeLogf("[d3d-bgra-upload] source=%s size=%dx%d map_us=%lld copy_unmap_us=%lld\n",
          frame.participantId.c_str(), frame.pixelWidth, frame.pixelHeight,
          static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(mapEnd - uploadStart).count()),
          static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(uploadEnd - mapEnd).count()));
      lastSlowUploadLog_ = uploadEnd;
    }
    return true;
  }

  // Creates a single-channel (R8_UNORM) dynamic texture + SRV for one I420 plane.
  bool createR8Texture(int width, int height, ComPtrLite<ID3D11Texture2D>& texture,
                       ComPtrLite<ID3D11ShaderResourceView>& view) {
    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(width);
    textureDesc.Height = static_cast<UINT>(height);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = DXGI_FORMAT_R8_UNORM;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DYNAMIC;
    textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&textureDesc, nullptr, texture.put()))) {
      return false;
    }
    if (FAILED(device_->CreateShaderResourceView(texture.get(), nullptr, view.put()))) {
      texture = {};
      return false;
    }
    return true;
  }

  // Maps a single-channel plane and copies it row by row (honoring RowPitch).
  bool uploadPlane(ID3D11Texture2D* texture, const uint8_t* source, int sourceStride, int width, int height) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      return false;
    }
    auto* destination = static_cast<uint8_t*>(mapped.pData);
    for (int y = 0; y < height; ++y) {
      std::memcpy(destination + static_cast<size_t>(y) * mapped.RowPitch,
                  source + static_cast<size_t>(y) * static_cast<size_t>(sourceStride),
                  static_cast<size_t>(width));
    }
    context_->Unmap(texture, 0);
    return true;
  }

  // Uploads a frame's I420 planes into the shared Y/U/V GPU textures (recreating
  // them when the dimensions change). The YUV pixel shader then converts to RGB.
  bool uploadLayerI420Texture(const VideoFrame& frame) {
    CpuStageScope timing(profileMvActive_, stageProfileNs_[MvUpload]);
    if (!frame.hasI420()) {
      return false;
    }
    const int width = frame.i420Width;
    const int height = frame.i420Height;
    const int chromaWidth = width / 2;
    const int chromaHeight = height / 2;
    if (!yTexture_ || yuvTextureWidth_ != width || yuvTextureHeight_ != height) {
      yTexture_ = {};
      yTextureView_ = {};
      uTexture_ = {};
      uTextureView_ = {};
      vTexture_ = {};
      vTextureView_ = {};
      yuvTextureWidth_ = 0;
      yuvTextureHeight_ = 0;
      if (!createR8Texture(width, height, yTexture_, yTextureView_) ||
          !createR8Texture(chromaWidth, chromaHeight, uTexture_, uTextureView_) ||
          !createR8Texture(chromaWidth, chromaHeight, vTexture_, vTextureView_)) {
        yTexture_ = {};
        uTexture_ = {};
        vTexture_ = {};
        return false;
      }
      yuvTextureWidth_ = width;
      yuvTextureHeight_ = height;
    }

    const auto* base = frame.i420->data();
    const auto yLength = static_cast<size_t>(width) * static_cast<size_t>(height);
    const auto* yPlane = base;
    const auto* uPlane = base + yLength;
    const auto* vPlane = uPlane + static_cast<size_t>(chromaWidth) * static_cast<size_t>(chromaHeight);
    if (!uploadPlane(yTexture_.get(), yPlane, width, width, height) ||
        !uploadPlane(uTexture_.get(), uPlane, chromaWidth, chromaWidth, chromaHeight) ||
        !uploadPlane(vTexture_.get(), vPlane, chromaWidth, chromaWidth, chromaHeight)) {
      return false;
    }
    ++sourceTexStats_.scratchUploads;
    return true;
  }

  // Resolves the cached per-source textures for `frame`, uploading its pixels
  // only when the content changed since the last upload. Returns nullptr when
  // the frame has no stable source identity (or the GPU resources fail) — the
  // caller then falls back to the shared scratch upload path.
  SourceTex* acquireSourceTex(const VideoFrame& frame, bool allowCpuUpload = true) {
    CpuStageScope timing(profileMvActive_, stageProfileNs_[MvUpload]);
    auto gpu = frame.gpuPixels;
    if (!gpu && frame.preparedGpu && gpuConsumer_ && !gpuConsumer_->monitor &&
        frame.preparedGpu->sourceId == frame.participantId && frame.preparedGpu->sourceEpoch == frame.sourceEpoch &&
        frame.preparedGpu->frameId == frame.frameId &&
        (!frame.hasI420() || (frame.preparedGpu->width == frame.i420Width && frame.preparedGpu->height == frame.i420Height)) &&
        frame.preparedGpu->captureTimestamp100ns == frame.captureTimestamp100ns)
      gpu = frame.preparedGpu->acquire(allowCpuUpload);
    if (!frame.participantId.empty() && gpu && gpuConsumer_ && gpuReadLeases_) {
      if (const auto planar = std::dynamic_pointer_cast<const D3DI420VideoImage>(gpu)) {
        const bool matches = planar->sourceId == frame.participantId && planar->sourceEpoch == frame.sourceEpoch &&
            planar->sourceFrameId == frame.frameId && planar->sourceCaptureTimestamp100ns == frame.captureTimestamp100ns;
        const auto* view = matches ? planar->view(gpuConsumer_->id) : nullptr;
        if (view && gpuReadLeases_->hold(planar)) {
          auto& entry = sourceTextures_[frame.participantId];
          if (entry.gpuImage != planar) {
            entry = SourceTex{}; entry.gpuImage = planar; entry.isI420 = true;
            for (size_t plane = 0; plane < 3; ++plane) {
              auto* texture = plane == 0 ? &entry.y : plane == 1 ? &entry.u : &entry.v;
              auto* srv = plane == 0 ? &entry.ySrv : plane == 1 ? &entry.uSrv : &entry.vSrv;
              view->textures[plane]->AddRef(); *texture->put() = view->textures[plane].Get();
              view->srvs[plane]->AddRef(); *srv->put() = view->srvs[plane].Get();
            }
            entry.width = planar->width; entry.height = planar->height;
          }
          if (frame.preparedGpu) frame.preparedGpu->consumed.store(true);
          entry.lastFrameId = frame.frameId; entry.lastUsedFrame = frameNumber_;
          ++sourceTexStats_.cacheHits;
          return &entry;
        }
      }
      const auto image = std::dynamic_pointer_cast<const D3DVideoImage>(gpu);
      const auto* view = image ? image->view(gpuConsumer_->id) : nullptr;
      if (view && gpuReadLeases_->hold(image)) {
        auto& entry = sourceTextures_[frame.participantId];
        if (entry.gpuImage != image) {
          entry = SourceTex{};
          entry.gpuImage = image;
          view->texture->AddRef(); *entry.bgra.put() = view->texture.Get();
          view->srv->AddRef(); *entry.bgraSrv.put() = view->srv.Get();
          entry.width = image->width; entry.height = image->height;
        }
        entry.lastFrameId = frame.frameId;
        entry.lastUsedFrame = frameNumber_;
        ++sourceTexStats_.cacheHits;
        return &entry;
      }
    }
    if (!allowCpuUpload) return nullptr;
    const bool isI420 = frame.hasI420();
    if (frame.participantId.empty() || (!isI420 && !frame.hasPixels())) {
      return nullptr;
    }
    const int width = isI420 ? frame.i420Width : frame.pixelWidth;
    const int height = isI420 ? frame.i420Height : frame.pixelHeight;
    auto& entry = sourceTextures_[frame.participantId];
    const bool haveTextures = isI420 ? static_cast<bool>(entry.y) : static_cast<bool>(entry.bgra);
    if (entry.gpuImage || !haveTextures || entry.width != width || entry.height != height || entry.isI420 != isI420) {
      entry = SourceTex{};
      bool created = false;
      if (isI420) {
        created = createR8Texture(width, height, entry.y, entry.ySrv) &&
                  createR8Texture(width / 2, height / 2, entry.u, entry.uSrv) &&
                  createR8Texture(width / 2, height / 2, entry.v, entry.vSrv);
      } else {
        created = createBgraDynamicTexture(width, height, entry.bgra, entry.bgraSrv);
      }
      if (!created) {
        sourceTextures_.erase(frame.participantId);
        return nullptr;
      }
      entry.width = width;
      entry.height = height;
      entry.isI420 = isI420;
      ++sourceTexStats_.textureCreates;
    }
    const void* buffer = isI420 ? static_cast<const void*>(frame.i420->data())
                                : static_cast<const void*>(frame.pixels->data());
    if (frame.sourceEpoch != entry.lastSourceEpoch || frame.frameId != entry.lastFrameId || buffer != entry.lastBuffer) {
      bool uploaded = false;
      if (isI420) {
        const auto* base = frame.i420->data();
        const int chromaWidth = width / 2;
        const int chromaHeight = height / 2;
        const auto yLength = static_cast<size_t>(width) * static_cast<size_t>(height);
        const auto* uPlane = base + yLength;
        const auto* vPlane = uPlane + static_cast<size_t>(chromaWidth) * static_cast<size_t>(chromaHeight);
        uploaded = uploadPlane(entry.y.get(), base, width, width, height) &&
                   uploadPlane(entry.u.get(), uPlane, chromaWidth, chromaWidth, chromaHeight) &&
                   uploadPlane(entry.v.get(), vPlane, chromaWidth, chromaWidth, chromaHeight);
      } else {
        uploaded = uploadBgraPixels(entry.bgra.get(), frame);
      }
      if (!uploaded) {
        sourceTextures_.erase(frame.participantId);
        return nullptr;
      }
      entry.lastFrameId = frame.frameId;
      entry.lastSourceEpoch = frame.sourceEpoch;
      entry.lastBuffer = buffer;
      ++sourceTexStats_.cachedUploads;
    } else {
      ++sourceTexStats_.cacheHits;
    }
    entry.lastUsedFrame = frameNumber_;
    return &entry;
  }

  // Writes neutral/identity layer constants (white opaque, no color grade,
  // identity UV) — used when rendering an I420 frame to a per-participant export
  // texture, where no framing or grade applies.
  // Writes white-opaque, identity-UV layer constants carrying `grade` — used by
  // the per-participant export passes. The *0.1 axis scaling MUST match
  // writeLayerConstants so a source graded in the program composite gets the
  // identical grade in its export texture (preview/multiview match program).
  bool writeGradeConstants(const CompositorColorGrade& grade, const VideoFrame* frame = nullptr, const compositor::ScopeRoi* roi = nullptr) {
    if (!bindAdvancedGrade(grade)) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constantBuffer_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      return false;
    }
    auto* constants = static_cast<LayerShaderConstants*>(mapped.pData);
    *constants = {};
    constants->color[0] = constants->color[1] = constants->color[2] = constants->color[3] = 1.f;
    applyColorGradeParams(constants, grade);
    constants->uvScale[0] = constants->uvScale[1] = 1.f;
    constants->uvOffset[0] = constants->uvOffset[1] = 0.f;
    if (roi && roi->enabled && frame && frame->width>0 && frame->height>0) {
      const auto size=scopeSourceDimensions(*frame);const auto r = roi->pixels(size.first,size.second);
      // Sample only inside the selected pixel centers; bilinear filtering must
      // never pull an adjacent, unselected pixel into a tiny ROI.
      constants->uvOffset[0] = float(r.x+.5)/size.first;
      constants->uvOffset[1] = float(r.y+.5)/size.second;
      constants->uvScale[0] = float(r.width-1)/size.first;
      constants->uvScale[1] = float(r.height-1)/size.second;
    }
    applyYuvParams(constants, yuvShaderParamsForFrame(frame));
    context_->Unmap(constantBuffer_.get(), 0);
    ID3D11Buffer* buffers[] = {constantBuffer_.get()};
    context_->PSSetConstantBuffers(0, 1, buffers);
    return true;
  }

  uint32_t readProgramPixelSignature(int x, int y) const {
    if (!renderTarget_ || !stagingTexture_ || !context_) {
      return 0;
    }
    context_->CopyResource(stagingTexture_.get(), renderTarget_.get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(stagingTexture_.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      return 0;
    }

    const auto* row = static_cast<const uint8_t*>(mapped.pData);
    const int clampedX = (std::max)(0, (std::min)(x, targetWidth_ - 1));
    const int clampedY = (std::max)(0, (std::min)(y, targetHeight_ - 1));
    const auto* pixel = row + static_cast<size_t>(clampedY) * mapped.RowPitch + static_cast<size_t>(clampedX) * 4u;
    const uint8_t b = pixel[0];
    const uint8_t g = pixel[1];
    const uint8_t r = pixel[2];
    const uint8_t a = pixel[3];
    context_->Unmap(stagingTexture_.get(), 0);
    return rgbaToSignature(r, g, b, a);
  }

  bool ensureSharedTexture(int width, int height) {
    if (width <= 0 || height <= 0) {
      return false;
    }
    if (sharedTexture_ && sharedWidth_ == width && sharedHeight_ == height) {
      return true;
    }

    sharedTexture_ = {};
    sharedKeyedMutex_ = {};
    sharedHandle_ = nullptr;
    sharedWidth_ = width;
    sharedHeight_ = height;

    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(width);
    textureDesc.Height = static_cast<UINT>(height);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    // Keyed mutex so the producer (this core) and the consumer (the WinUI shell)
    // never touch the texture concurrently across processes — unsynchronized
    // SHARED access caused the GPU to serialize/stall and the render rate to decay.
    textureDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (FAILED(device_->CreateTexture2D(&textureDesc, nullptr, sharedTexture_.put()))) {
      return false;
    }

    ComPtrLite<IDXGIResource> dxgiResource;
    if (FAILED(sharedTexture_->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(dxgiResource.put())))) {
      sharedTexture_ = {};
      return false;
    }

    HANDLE handle = nullptr;
    if (FAILED(dxgiResource->GetSharedHandle(&handle)) || !handle) {
      sharedTexture_ = {};
      return false;
    }

    if (FAILED(sharedTexture_->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(sharedKeyedMutex_.put())))) {
      sharedTexture_ = {};
      return false;
    }

    sharedHandle_ = handle;
    return true;
  }

  void exportSharedTexture(ProgramFrame& frame) {
    if (!renderTarget_ || !context_ || targetWidth_ <= 0 || targetHeight_ <= 0) {
      return;
    }
    if (!ensureSharedTexture(targetWidth_, targetHeight_)) {
      return;
    }

    // Producer side: acquire key 0, write, release key 1 (handing the texture to
    // the consumer). Non-blocking — if the consumer still holds it, keep this
    // frame in renderTarget_ and copy on the next tick rather than stalling.
    if (sharedKeyedMutex_) {
      if (sharedKeyedMutex_->AcquireSync(0, 0) != S_OK) {
        // Still publish the (unchanged) handle metadata so the consumer keeps the
        // last frame; just skip this copy.
        frame.sharedTexture.sharedHandleHex = handleToHex(sharedHandle_);
        frame.sharedTexture.width = targetWidth_;
        frame.sharedTexture.height = targetHeight_;
        frame.sharedTexture.format = "B8G8R8A8_UNORM";
        frame.sharedTexture.frameNumber = frame.frameNumber;
        return;
      }
    }
    context_->CopyResource(sharedTexture_.get(), renderTarget_.get());
    if (sharedKeyedMutex_) {
      // No explicit Flush — the keyed mutex orders the producer's copy before the
      // consumer's read on the GPU timeline; a per-frame Flush stalls the CPU.
      sharedKeyedMutex_->ReleaseSync(1);
    }
    frame.sharedTexture.sharedHandleHex = handleToHex(sharedHandle_);
    frame.sharedTexture.width = targetWidth_;
    frame.sharedTexture.height = targetHeight_;
    frame.sharedTexture.format = "B8G8R8A8_UNORM";
    frame.sharedTexture.frameNumber = frame.frameNumber;
  }

  // Publish the composed program to the hardware-encoder shared texture through
  // the decoupled exporter. A slow hardware-encode consumer no longer inserts a
  // GPU wait into the render context (see D3DDecoupledExport); the render context
  // only hands the frame to a fast internal slot.
  // THIS FUNCTION DOES TWO SEPARABLE THINGS, AND ONLY ONE OF THEM MAY BE SHED
  // (#597 Lever A, fix round 1):
  //
  //  - it SUBMITS pixels (`encoderExport_->submit`), which blits the program
  //    into the shared texture and releases key 1 of the keyed mutex. THAT is
  //    what advances the hardware encoder's thread, so withholding it IS the
  //    throttle, and it is exactly what Task 1 measured (halving the submit rate
  //    halved egress, 0.500);
  //  - it PUBLISHES the handle metadata onto the frame. The sender reads the
  //    mere PRESENCE of this handle as "GPU-direct is available"
  //    (`resolveGpuEncodePath` -> `chooseStreamEncodePath`), and
  //    `ensureFfmpegProcess` tears down FFmpeg AND the hardware encoder and
  //    relaunches both whenever that answer changes.
  //
  // A shed frame has not changed whether a GPU encoder texture exists, so the
  // metadata is published UNCONDITIONALLY. Withholding it would cost one full
  // encoder restart per shed frame - tens per second, where the incident this
  // whole sub-project exists to fix was eight restarts in twenty seconds - and
  // for H.265 the relaunch is admitted off the GPU path, refused by
  // StreamStartAdmission, and LATCHED, killing the stream for the rest of the
  // show. Pinned by RtmpOutputSenderBackpressure.AShedFrameNeverRestartsTheSendersEncodePath.
  void exportEncoderSharedTexture(ProgramFrame& frame, bool submitPixels, ID3D11Texture2D* source) {
    if (!renderTarget_ || !context_ || targetWidth_ <= 0 || targetHeight_ <= 0) {
      return;
    }
    {
      GpuSubmissionCpuScope readiness(profileGpuSubmission_, "encoder", 0, frame.frameNumber,
          GpuSubmissionCpuScope::Kind::Readiness);
      prewarmEncoderExport();
      readiness.boundary();
      // A stream's encode path is chosen from the handle on its STARTING frame, so
      // this caller cannot skip a frame the way a tile can. The export is normally
      // ready long before (prewarmEncoderExport runs every render); if a stream
      // starts within the ~20 ms it takes to create, wait for it here, bounded.
      // That is the cost this path always paid, now only in that one case.
      const bool ready = encoderExport_ && encoderExport_->waitUntilReady(std::chrono::milliseconds(250));
      readiness.boundary();
      if (!ready) {
        if (encoderExport_ && !encoderExport_->valid()) encoderExport_.reset();
        return;
      }
    }
    submitEncoderExport(frame, submitPixels, source);
  }

  // #724: creating the encoder export creates a D3D device, about 20 ms. Doing
  // that on the render thread at the moment a stream, a recording or the virtual
  // camera started cost Program two slots. It is created off this thread as soon
  // as there is a render target, and kept: one idle device and five Program-sized
  // textures while nothing consumes it.
  void prewarmEncoderExport() {
    if (!renderTarget_ || !device_ || targetWidth_ <= 0 || targetHeight_ <= 0) {
      return;
    }
    if (!encoderExport_ || !encoderExport_->dimensions(targetWidth_, targetHeight_)) {
      if (nextEncoderExport_ && nextEncoderExport_->dimensions(targetWidth_, targetHeight_))
        encoderExport_ = std::move(nextEncoderExport_);  // pre-warmed by the live resize
      else
        encoderExport_ = std::make_unique<D3DDecoupledExport>(device_.get(), targetWidth_, targetHeight_, "encoder",
                                                              D3DDecoupledExport::Creation::Deferred);
      // Task 6 residual (carried from Task 4's re-review): a dimension change
      // recreates encoderExport_ with a fresh internal frame counter, but
      // lastSubmittedEncoderFrameNumber_ is this render thread's own field and
      // survives the recreation untouched. Without this reset, a shed frame
      // right after a recreation would publish a frame number that was
      // submitted to the PREVIOUS exporter - no production reader depends on
      // that today, which is exactly why it must be fixed now rather than
      // when one is added.
      lastSubmittedEncoderFrameNumber_ = -1;
    }
  }

  void submitEncoderExport(ProgramFrame& frame, bool submitPixels, ID3D11Texture2D* source) {
    if (submitPixels && encoderExport_->submit(context_.get(), source, frame.frameNumber)) {
      lastSubmittedEncoderFrameNumber_ = frame.frameNumber;
    } else if (!submitPixels) {
      // #597 Task 6: this is the one place a frame is actually shed - count it
      // here, once, globally. (submit() returning false without a shed request
      // is D3DDecoupledExport's own pre-existing bounded-slot refusal, unrelated
      // to Lever A, and must not be counted as a shed - see the comment above
      // on frame.encoderSharedTexture.frameNumber.)
      if (encoderExportShedFrames_.load(std::memory_order_relaxed) < kEncoderExportShedFramesCeiling) {
        encoderExportShedFrames_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    frame.encoderSharedTexture.publishedFrameNumber = encoderExport_->publishedFrameNumber();
    frame.encoderSharedTexture.sharedHandleHex = handleToHex(encoderExport_->handle());
    frame.encoderSharedTexture.width = targetWidth_;
    frame.encoderSharedTexture.height = targetHeight_;
    frame.encoderSharedTexture.format = "B8G8R8A8_UNORM";
    // THE LAST ACTUALLY SUBMITTED NUMBER, never this frame's. A consumer keying
    // freshness on this field must not be told a frame arrived that the encoder
    // was never given - the whole point of shedding is that it was not.
    //
    // Tracked here rather than read from publishedFrameNumber(): that counter is
    // stored by D3DDecoupledExport's OWN export thread once the slot has been
    // pulled and republished, so it lags the render thread by an unbounded
    // amount and is not a synchronous answer to "did this render submit?".
    // Note it only advances when submit() actually SUCCEEDED - the exporter's
    // bounded slot drop is a pre-existing refusal, unrelated to Lever A, and
    // must not be reported as a submitted frame either.
    frame.encoderSharedTexture.frameNumber = lastSubmittedEncoderFrameNumber_;
  }

  // Export one keyed-mutex shared texture per participant for the multiview tiles,
  // so the WinUI tiles present on the GPU instead of decoding base64 on the UI
  // thread. Runs on the (single) render thread, reusing the compositor device/
  // context. The shared texture is BGRA (the cross-process consumer expects BGRA):
  // BGRA source frames are copied via UpdateSubresource; I420 source frames are
  // converted to BGRA on the GPU with the YUV shader (render into the texture's
  // render-target view). Producer acquires key 0 / writes / releases key 1;
  // non-blocking so a busy consumer just keeps the last frame.
  // Resolves the color grade the PROGRAM composite would apply to this source:
  // the source's own per-route grade if it carries one, otherwise the scene-global
  // grade. Sources that are not a current program layer fall back to the global
  // grade — what the program would apply to them if shown. Baking this into the
  // per-participant export makes the PREVIEW / multiview tiles (which present the
  // export texture) match the graded PROGRAM look for the very same source instead
  // of showing an ungraded, brighter/warmer copy.
  CompositorColorGrade effectiveParticipantGrade(const CompositorRenderPlan& plan, const VideoFrame& frame) const {
    if (const auto source=plan.sourceGrades.find(frame.participantId); source!=plan.sourceGrades.end()) return source->second;
    for (const auto& layer : plan.layers) {
      const bool matches =
          (!layer.participantId.empty() && layer.participantId == frame.participantId) ||
          (!layer.sourceId.empty() && layer.sourceId == frame.participantId);
      if (matches) {
        return layer.hasColorGrade ? layer.colorGrade : plan.colorGrade;
      }
    }
    return plan.colorGrade;
  }

  void exportParticipantTextures(const CompositorRenderPlan& renderPlan, const std::vector<VideoFrame>& frames, ProgramFrame& outFrame) {
    if (!device_ || !context_) {
      return;
    }
    const bool profileEnabled = stageProfileEnabled();
    const auto profileStart = profileEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    for (const auto& f : frames) {
      if (f.participantId.empty() || !frameHasContent(f)) {
        continue;
      }
      const CompositorColorGrade grade = effectiveParticipantGrade(renderPlan, f);
      // Determine the admitted GPU format without moving CPU uploads ahead
      // of the existing asynchronous exporter-readiness check below.
      SourceTex* admittedSource = acquireSourceTex(f, false);
      const bool useI420 = admittedSource ? admittedSource->isI420 : f.hasI420();
      const int width = admittedSource ? admittedSource->width : (useI420 ? f.i420Width : f.pixelWidth);
      const int height = admittedSource ? admittedSource->height : (useI420 ? f.i420Height : f.pixelHeight);
      if (participantTextures_.find(f.participantId) == participantTextures_.end() &&
          participantTextures_.size() >= MonitorRenderDiagnostics::InputCapacity) {
        exportRetirement_.noteRefusal(); continue;
      }
      auto& pt = participantTextures_[f.participantId];
      if (!pt.local || pt.width != width || pt.height != height) {
        // resize()/destruction joins the export worker, including deferred D3D
        // creation. Never do that on the Program/monitor owner during a frame.
        if (!retireParticipantExporter(pt)) continue;
        const auto createStart = std::chrono::steady_clock::now();
        const int oldWidth = pt.width, oldHeight = pt.height;
        pt = ParticipantTex{};
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        // Private convert target (not shared): RENDER_TARGET so the I420->BGRA
        // shader can render into it; SHADER_RESOURCE + UpdateSubresource for the
        // BGRA path. The shell-facing shared texture is owned by the exporter.
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, pt.local.put())) ||
            FAILED(device_->CreateRenderTargetView(pt.local.get(), nullptr, pt.localRtv.put()))) {
          participantTextures_.erase(f.participantId);
          continue;
        }
        // #724: a source's first export is created off the render thread.
        pt.exporter = std::make_unique<D3DDecoupledExport>(
            device_.get(), width, height, "participant", D3DDecoupledExport::Creation::Deferred);
        pt.width = width;
        pt.height = height;
        ::corevideo::core::nativeLogf("[d3d-participant-create] source=%s old=%dx%d new=%dx%d cost_us=%lld\n",
            f.participantId.c_str(), oldWidth, oldHeight, width, height,
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - createStart).count()));
      }
      if (!pt.exporter->valid()) {
        if (retireParticipantExporter(pt)) participantTextures_.erase(f.participantId);
        continue;
      }
      if (!pt.exporter->ready()) {
        // Still being created (a couple of frames). No tile handle yet and nothing
        // uploaded; lastFrameId is untouched, so the first ready frame uploads.
        continue;
      }
      // Only re-upload when the frame OR the effective grade changed. Capture frames
      // are now HELD and re-emitted every render tick (so the program composite never
      // starves -> no pink), but re-uploading an unchanged frame to the per-participant
      // export texture every tick cost ~15ms/tick (3+ capture + Zoom at 1080p) and
      // collapsed the render to ~11fps. The texture already holds these pixels; just
      // keep emitting the handle. The grade check additionally re-bakes when the
      // operator drags the color-grade sliders on a held/static source, so preview
      // keeps matching the graded program look.
      // Only re-convert when the frame OR grade changed (see the perf note above:
      // re-uploading a held frame every tick collapsed the render rate). When
      // unchanged, the exporter still holds the last frame, so we just re-publish
      // its stable handle. The convert renders into the PRIVATE target and the
      // frame is submitted to the exporter, whose dedicated device owns the
      // shell-facing texture — the render context never acquires a keyed mutex a
      // slow preview consumer might hold, so it can never stall here.
      const bool gradeChanged = !gradesEqual(grade, pt.lastGrade);
      const bool frameChanged = (f.frameId != pt.lastFrameId) || (f.sourceEpoch != pt.lastSourceEpoch) || gradeChanged;
      if (frameChanged && pt.local) {
        bool uploaded = false;
        ID3D11Texture2D* exportTexture = pt.local.get();
        if (useI420) {
          CpuStageScope timing(profileEnabled, stageProfileNs_[ParticipantConvert]);
          uploaded = renderI420ToParticipantTexture(f, pt, width, height, grade);
        } else if (gradeIsIdentity(grade)) {
          CpuStageScope timing(profileEnabled, stageProfileNs_[ParticipantCopy]);
          // Program/preview already upload this immutable frame into the source
          // cache. Reuse that GPU texture instead of uploading full BGRA pixels
          // a second time for the participant monitor (#517).
          if (auto* source = acquireSourceTex(f); source && source->bgra) {
            // The exporter already copies into its own slot. An intermediate
            // participant copy doubles GPU traffic for every full-size BGRA
            // capture/media frame without changing any pixels.
            exportTexture = source->bgra.get();
            uploaded = true;
          }
        } else {
          CpuStageScope timing(profileEnabled, stageProfileNs_[ParticipantConvert]);
          // Graded BGRA source: render through the textured grade shader so the
          // export carries the same look the program applies to this source.
          uploaded = renderBgraToParticipantTexture(f, pt, width, height, grade);
        }
        if (uploaded) {
          CpuStageScope timing(profileEnabled, stageProfileNs_[ParticipantRelease]);
          if (pt.exporter->submit(context_.get(), exportTexture, f.frameId, f.sourceEpoch)) {
            pt.lastFrameId = f.frameId;
            pt.lastSourceEpoch = f.sourceEpoch;
            pt.lastGrade = grade;
          }
        } else if (profileEnabled) {
          ++stageProfileUploadFailures_;
        }
      }
      const auto publication = pt.exporter->publication();
      if (publication.frameNumber < 0 || publication.sourceEpoch != f.sourceEpoch) continue;
      ParticipantSharedTexture info;
      info.participantId = f.participantId;
      info.sourceEpoch = publication.sourceEpoch;
      info.sourceGeneration = f.sourceGeneration;
      info.sharedHandleHex = handleToHex(publication.handle);
      info.width = pt.width;
      info.height = pt.height;
      info.frameNumber = publication.frameNumber;
      if (info.frameNumber < 0) continue;
      outFrame.participantSharedTextures.push_back(std::move(info));
    }
    // Drop textures for participants that are no longer delivering content.
    for (auto it = participantTextures_.begin(); it != participantTextures_.end();) {
      bool present = false;
      for (const auto& f : frames) {
        if (f.participantId == it->first && frameHasContent(f)) {
          present = true;
          break;
        }
      }
      if (present || !retireParticipantExporter(it->second)) { ++it; continue; }
      ::corevideo::core::nativeLogf("[d3d-participant-evict] source=%s\n", it->first.c_str());
      it = participantTextures_.erase(it);
    }
    if (profileEnabled) {
      const auto total = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - profileStart).count();
      stageProfileNs_[ParticipantTotal] += total;
      stageProfileParticipantMaxNs_ = std::max(stageProfileParticipantMaxNs_, static_cast<long long>(total));
      ++stageProfileParticipantCalls_;
      logStageProfile();
    }
  }
  bool retireParticipantExporter(ParticipantTex& participant) {
    return retireExporter(participant.exporter);
  }
  bool retireExporter(std::unique_ptr<D3DDecoupledExport>& exporter) {
    // Three handoff slots, private staging and shell output; texture payload
    // charge excludes driver/device overhead. Active entries remain separately owned.
    const auto bytes = exporter ? uint64_t((std::max)(exporter->width(), 0)) *
        uint64_t((std::max)(exporter->height(), 0)) * 4 * 5 : 0;
    return exportRetirement_.tryRetire(exporter, bytes);
  }

  // Converts a participant's I420 frame to BGRA on the GPU by rendering a
  // full-screen triangle with the YUV shader into the participant export
  // texture's render-target view. The caller holds the keyed-mutex lock. Returns
  // true when the convert was issued. Clobbers render state (render target,
  // viewport, shaders) — only called from exportParticipantTextures, which runs
  // after the program composite + share, so the next render() re-binds its state.
  bool renderI420ToParticipantTexture(const VideoFrame& frame, ParticipantTex& pt, int width, int height,
                                      const CompositorColorGrade& grade, const compositor::ScopeRoi* roi = nullptr) {
    if (!pt.localRtv) {
      return false;
    }
    // Sample the per-source cache (already uploaded by this tick's composite
    // passes when the source is on screen); fall back to the scratch upload.
    SourceTex* sourceTex = acquireSourceTex(frame);
    if (!sourceTex && !uploadLayerI420Texture(frame)) {
      return false;
    }
    if (!beginParticipantExportPass(pt, width, height, grade, &frame, roi)) {
      return false;
    }
    context_->PSSetShader(yuvPixelShader_.get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {
        sourceTex ? sourceTex->ySrv.get() : yTextureView_.get(),
        sourceTex ? sourceTex->uSrv.get() : uTextureView_.get(),
        sourceTex ? sourceTex->vSrv.get() : vTextureView_.get()};
    context_->PSSetShaderResources(0, 3, views);
    ID3D11SamplerState* samplers[] = {samplerState_.get()};
    context_->PSSetSamplers(0, 1, samplers);
    context_->Draw(3, 0);

    ID3D11ShaderResourceView* nullViews[] = {nullptr, nullptr, nullptr};
    context_->PSSetShaderResources(0, 3, nullViews);
    endParticipantExportPass();
    return true;
  }

  // Grade-baking variant of the BGRA export: instead of a raw UpdateSubresource
  // copy, render the decoded frame through the textured grade shader so a graded
  // capture/media source's export matches the program look (the raw-copy fast path
  // in exportParticipantTextures still handles the common ungraded case). Same
  // effective color pipeline the program's drawLayer BGRA path uses.
  bool renderBgraToParticipantTexture(const VideoFrame& frame, ParticipantTex& pt, int width, int height,
                                      const CompositorColorGrade& grade, const compositor::ScopeRoi* roi = nullptr) {
    if (!pt.localRtv) {
      return false;
    }
    SourceTex* sourceTex = acquireSourceTex(frame);
    if (!sourceTex && !uploadLayerTexture(frame)) {
      return false;
    }
    if (!beginParticipantExportPass(pt, width, height, grade, &frame, roi)) {
      return false;
    }
    context_->PSSetShader(texturedPixelShader_.get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {sourceTex ? sourceTex->bgraSrv.get() : layerTextureView_.get()};
    context_->PSSetShaderResources(0, 1, views);
    ID3D11SamplerState* samplers[] = {samplerState_.get()};
    context_->PSSetSamplers(0, 1, samplers);
    context_->Draw(3, 0);

    ID3D11ShaderResourceView* nullViews[] = {nullptr};
    context_->PSSetShaderResources(0, 1, nullViews);
    endParticipantExportPass();
    return true;
  }

  // Shared render-state setup for the per-participant export convert passes:
  // targets the export RTV, sets a full-texture viewport, binds the vertex shader,
  // opaque-overwrite blend (the export is a 1:1 copy) and identity-UV constants
  // carrying the source's effective color grade. Returns false (and unbinds the
  // target) if the constant upload fails.
  bool beginParticipantExportPass(ParticipantTex& pt, int width, int height, const CompositorColorGrade& grade,
                                  const VideoFrame* frame = nullptr, const compositor::ScopeRoi* roi = nullptr) {
    ID3D11RenderTargetView* renderTargets[] = {pt.localRtv.get()};
    context_->OMSetRenderTargets(1, renderTargets, nullptr);

    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(width);
    viewport.Height = static_cast<float>(height);
    viewport.MinDepth = 0.f;
    viewport.MaxDepth = 1.f;
    context_->RSSetViewports(1, &viewport);

    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->RSSetState(rasterizerState_.get());
    // Opaque overwrite (no source-over blend) — the export texture is a 1:1 copy.
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    if (!writeGradeConstants(grade, frame, roi)) {
      ID3D11RenderTargetView* nullTargets[] = {nullptr};
      context_->OMSetRenderTargets(1, nullTargets, nullptr);
      return false;
    }
    return true;
  }

  void endParticipantExportPass() {
    ID3D11RenderTargetView* nullTargets[] = {nullptr};
    context_->OMSetRenderTargets(1, nullTargets, nullptr);
    // Restore the blend state the program composite expects for the next frame.
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
  }

  // Multiview render target: mirrors ensureRenderTarget but with NO CPU staging
  // texture (the multiview path never does a GPU->CPU readback — it only exports
  // the GPU shared texture).
  bool ensureMultiviewRenderTarget(int width, int height) {
    if (width <= 0 || height <= 0) {
      return false;
    }
    if (multiviewRenderTarget_ && multiviewWidth_ == width && multiviewHeight_ == height) {
      return true;
    }

    multiviewRenderTarget_ = {};
    multiviewRenderTargetView_ = {};
    multiviewWidth_ = width;
    multiviewHeight_ = height;

    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(width);
    textureDesc.Height = static_cast<UINT>(height);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&textureDesc, nullptr, multiviewRenderTarget_.put()))) {
      return false;
    }
    return SUCCEEDED(device_->CreateRenderTargetView(multiviewRenderTarget_.get(), nullptr, multiviewRenderTargetView_.put()));
  }

  // Publish the multiview render target to its shell-facing shared texture through
  // the decoupled exporter, so the render immediate context never re-acquires a
  // keyed mutex a slow consumer still owns (see D3DDecoupledExport). The exporter
  // owns the shell-facing handle; the render context only hands the frame to a
  // fast internal slot.
  void exportMultiviewSharedTexture(ProgramFrameSharedTexture& out) {
    if (!multiviewRenderTarget_ || !context_ || multiviewWidth_ <= 0 || multiviewHeight_ <= 0) {
      return;
    }
    // #724: the exporter owns a D3D device, and creating one costs 13 to 21 ms. First
    // creation runs on the exporter's own thread. Retire resize ownership off
    // this owner too: resize() itself synchronously joins the prior worker.
    if (multiviewExport_ && !multiviewExport_->dimensions(multiviewWidth_, multiviewHeight_) &&
        !retireExporter(multiviewExport_)) return;
    if (!multiviewExport_) {
      multiviewExport_ = std::make_unique<D3DDecoupledExport>(device_.get(), multiviewWidth_, multiviewHeight_, "multiview",
                                                     D3DDecoupledExport::Creation::Deferred);
    }
    if (!multiviewExport_->valid()) { retireExporter(multiviewExport_); return; }
    if (!multiviewExport_->ready()) return;  // still being created: no handle for a pass or two
    multiviewExport_->submit(context_.get(), multiviewRenderTarget_.get(), frameNumber_);
    out.sharedHandleHex = handleToHex(multiviewExport_->handle());
    out.width = multiviewWidth_;
    out.height = multiviewHeight_;
    out.format = "B8G8R8A8_UNORM";
    out.frameNumber = multiviewExport_->publishedFrameNumber()->load(std::memory_order_acquire);
    if (out.frameNumber < 0) out = {};
  }

  // Remote multiview spike (set-multiview-output). While the tap is enabled,
  // hand every pass the cadence picks (the output's fps, not the render rate)
  // to a dedicated decoupled export that MultiviewSrtOutput's hardware encoder
  // opens. The same non-blocking primitives as exportMultiviewSharedTexture:
  // the render context only copies into a free internal slot; when the encoder
  // is behind there is no free slot and the pass is refused and counted,
  // never waited for. Disabled, the export is retired off this thread.
  struct MultiviewEncoderLane {
    std::shared_ptr<MultiviewEncodeTap> tap;
    std::unique_ptr<D3DDecoupledExport> exporter;
    MultiviewEncodeCadence cadence;
    HANDLE publishedHandle = nullptr;
    int64_t sequence = 0;
    uint64_t session = 0;
    uint64_t unreadBase = 0;
    MultiviewEncoderExportBackoff backoff;
    uint64_t attempt = 0;  // creations; a refused retirement is not a new failure
    // The set's assignment generation this lane follows (MultiviewEncodeTapSet): any change,
    // even A -> none -> A, starts the lane over.
    uint64_t generation = 0;
    // Held while `exporter` holds a shared texture for `tap` (MultiviewEncodeTap::liveExporters).
    MultiviewEncodeTap::LiveExport live;
    // The lane's assignment changed but retirement refused the old export: nothing more is
    // exported until adoptEncodeTaps retires it and starts the lane over.
    bool superseded = false;
  };

  // CVP Remote: up to kMultiviewEncoderLanes independent encoder exports of the
  // same multiview render target, one per encode session (MultiviewEncodeHub).
  // A keyed mutex has one consumer, so two encoders with different profiles
  // each need their own export. A lane whose tap is disabled costs nothing.
  void exportMultiviewEncoderTexture() {
    for (size_t index = 0; index < multiviewEncoderLanes_.size(); ++index) {
      auto& lane = multiviewEncoderLanes_[index];
      if (lane.tap && !lane.superseded) exportMultiviewEncoderLane(index, lane);
    }
  }

  void claimEncodeTaps(const std::shared_ptr<MultiviewEncodeTapSet>& taps) {
    if (!taps) return;
    encodeTapClaim_ = MultiviewEncodeTapSet::claimExporter(taps);
    if (!encodeTapClaim_)
      ::corevideo::core::nativeLogf("[multiview-output] encode taps already have an exporter; this compositor exports none\n");
  }

  // The exporting compositor's own thread: the render thread inline, the monitor worker isolated.
  // Applies the owner's tap changes, once per change (one acquire load otherwise). A lane whose tap
  // changed retires its export and starts over with nothing of the old tap's state: handle,
  // session, sequence, cadence, backoff, drop base. Returns true while a retirement was refused;
  // the next pass or maintenance retries it.
  bool adoptEncodeTaps() {
    if (!encodeTapClaim_) return false;
    if (!encodeTapAdoptionPending_ && encodeTapClaim_->revision() == adoptedEncodeTapRevision_) return false;
    const auto snapshot = encodeTapClaim_->snapshot();
    bool pending = false;
    for (size_t index = 0; index < multiviewEncoderLanes_.size(); ++index) {
      auto& lane = multiviewEncoderLanes_[index];
      if (lane.generation == snapshot.generations[index] && !lane.superseded) continue;
      // The set already withdrew the old tap's publication and refuses the old generation.
      if (!retireLaneExporter(lane)) { lane.superseded = true; pending = true; continue; }
      lane = MultiviewEncoderLane{};
      lane.tap = snapshot.taps[index];
      lane.generation = snapshot.generations[index];
    }
    adoptedEncodeTapRevision_ = snapshot.revision;
    encodeTapAdoptionPending_ = pending;
    return pending;
  }

  // Teardown: this compositor's exports die with it, so no consumer may be left a dead handle.
  // The exports go through bounded retirement (destroyed on its thread, never this owner's);
  // only a retirement still saturated after ~1 s is destroyed here, loudly.
  void withdrawEncodeTapExports() {
    for (size_t index = 0; index < multiviewEncoderLanes_.size(); ++index) {
      auto& lane = multiviewEncoderLanes_[index];
      if (lane.tap && encodeTapClaim_) encodeTapClaim_->clearIfCurrent(index, lane.generation);
      lane.publishedHandle = nullptr;
      for (int attempt = 0; lane.exporter && !retireExporter(lane.exporter) && attempt < 200; ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if (lane.exporter) {
        ::corevideo::core::nativeLogf("[multiview-output] lane %zu encoder export destroyed on its owner: retirement stayed saturated\n", index);
        lane.exporter.reset();
      }
      lane.live.reset();
    }
  }

  // Hands the lane's exporter to retirement; false (exporter kept) when retirement is saturated.
  bool retireLaneExporter(MultiviewEncoderLane& lane) {
    if (lane.exporter && !retireExporter(lane.exporter)) return false;
    lane.live.reset();
    return true;
  }

  void exportMultiviewEncoderLane(size_t index, MultiviewEncoderLane& lane) {
    auto* tap = lane.tap.get();
    if (!tap) return;
    if (!tap->enabled.load(std::memory_order_acquire)) {
      if (lane.exporter && retireLaneExporter(lane)) {
        lane.publishedHandle = nullptr;
        encodeTapClaim_->clearIfCurrent(index, lane.generation);
      }
      lane.cadence.reset();
      lane.backoff.reset();
      return;
    }
    if (!multiviewRenderTarget_ || !context_ || multiviewWidth_ <= 0 || multiviewHeight_ <= 0) return;
    // A new output session re-bases the exporter's cumulative counters.
    const auto session = tap->session.load(std::memory_order_acquire);
    if (session != lane.session) {
      lane.session = session;
      lane.unreadBase = lane.exporter ? lane.exporter->handoffDiagnostics().unreadReplaced : 0;
      lane.backoff.reset();
    }
    tap->passes.fetch_add(1, std::memory_order_relaxed);
    // A failed creation whose retirement was refused is retried before anything else, also after
    // the lane gave up. It never held a texture, so it is never counted live.
    if (lane.exporter && !lane.exporter->valid() && !retireLaneExporter(lane)) return;
    if (lane.backoff.gaveUp()) return;  // the output reports multiview-export-failed
    if (lane.exporter && !lane.exporter->dimensions(multiviewWidth_, multiviewHeight_)) {
      if (!retireLaneExporter(lane)) return;
      lane.publishedHandle = nullptr;
      encodeTapClaim_->clearIfCurrent(index, lane.generation);
    }
    const auto now = std::chrono::steady_clock::now();
    if (!lane.exporter) {
      if (!lane.backoff.mayAttempt(now)) return;
      lane.exporter = std::make_unique<D3DDecoupledExport>(device_.get(), multiviewWidth_, multiviewHeight_,
          "multiview-encoder", D3DDecoupledExport::Creation::Deferred);
      ++lane.attempt;
      lane.publishedHandle = nullptr;
      lane.sequence = 0;
      lane.unreadBase = 0;
      lane.cadence.reset();
    }
    if (!lane.exporter->valid()) {
      // Creation failed. Never retry on every pass: back off, then give up
      // loudly. Only a handle that was published is withdrawn, so a failure
      // before any publication causes no generation churn for the output.
      retireLaneExporter(lane);
      if (lane.publishedHandle) {
        lane.publishedHandle = nullptr;
        encodeTapClaim_->clearIfCurrent(index, lane.generation);
      }
      if (lane.backoff.noteFailure(now, lane.attempt)) {
        tap->exportFailed.store(true, std::memory_order_release);
        ::corevideo::core::nativeLogf("[multiview-output] encoder export could not be created %d times at %dx%d; giving up\n",
            lane.backoff.failures(), multiviewWidth_, multiviewHeight_);
      }
      return;
    }
    if (!lane.exporter->ready()) return;  // created off this thread; a pass or two
    if (!lane.live) lane.live = MultiviewEncodeTap::LiveExport(lane.tap);  // a shared texture now exists
    lane.backoff.noteSuccess();
    const HANDLE handle = lane.exporter->handle();
    if (handle && handle != lane.publishedHandle) {
      lane.publishedHandle = handle;
      encodeTapClaim_->publishIfCurrent(index, lane.generation, handleToHex(handle), multiviewWidth_,
                                        multiviewHeight_, lane.exporter->publishedFrameNumber());
    }
    if (!lane.cadence.due(now, tap->fps.load(std::memory_order_relaxed))) return;
    const int64_t sequence = lane.sequence;
    if (lane.exporter->submit(context_.get(), multiviewRenderTarget_.get(), sequence)) {
      tap->noteSubmit(sequence, MultiviewEncodeTap::steadyNowNs());
      ++lane.sequence;
      tap->submitted.fetch_add(1, std::memory_order_relaxed);
    } else {
      tap->submitRefused.fetch_add(1, std::memory_order_relaxed);
    }
    const auto unread = lane.exporter->handoffDiagnostics().unreadReplaced;
    tap->unreadReplaced.store(unread >= lane.unreadBase ? unread - lane.unreadBase : 0,
                              std::memory_order_relaxed);
  }

  // Preview render target: mirrors ensureMultiviewRenderTarget (no CPU staging —
  // the preview path never reads back; only the GPU shared texture is presented).
  bool ensurePreviewRenderTarget(int width, int height) {
    if (width <= 0 || height <= 0) {
      return false;
    }
    if (previewRenderTarget_ && previewWidth_ == width && previewHeight_ == height) {
      return true;
    }

    previewRenderTarget_ = {};
    previewRenderTargetView_ = {};
    previewWidth_ = width;
    previewHeight_ = height;

    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(width);
    textureDesc.Height = static_cast<UINT>(height);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&textureDesc, nullptr, previewRenderTarget_.put()))) {
      return false;
    }
    return SUCCEEDED(device_->CreateRenderTargetView(previewRenderTarget_.get(), nullptr, previewRenderTargetView_.put()));
  }

  // Preview publish through the decoupled exporter — same decoupling as multiview.
  void exportPreviewSharedTexture(ProgramFrameSharedTexture& out) {
    if (!previewRenderTarget_ || !context_ || previewWidth_ <= 0 || previewHeight_ <= 0) {
      return;
    }
    // #724: the exporter owns a D3D device, and creating one costs 13 to 21 ms. First
    // creation and retirement both stay off this owner's per-frame work.
    if (previewExport_ && !previewExport_->dimensions(previewWidth_, previewHeight_) &&
        !retireExporter(previewExport_)) return;
    if (!previewExport_) {
      previewExport_ = std::make_unique<D3DDecoupledExport>(device_.get(), previewWidth_, previewHeight_, "preview",
                                                     D3DDecoupledExport::Creation::Deferred);
    }
    if (!previewExport_->valid()) { retireExporter(previewExport_); return; }
    if (!previewExport_->ready()) return;  // still being created: no handle for a pass or two
    previewExport_->submit(context_.get(), previewRenderTarget_.get(), frameNumber_);
    out.sharedHandleHex = handleToHex(previewExport_->handle());
    out.width = previewWidth_;
    out.height = previewHeight_;
    out.format = "B8G8R8A8_UNORM";
    out.frameNumber = previewExport_->publishedFrameNumber()->load(std::memory_order_acquire);
    if (out.frameNumber < 0) out = {};
  }

  ProgramFramePreviewPixels readProgramFramePreview() const {
    ProgramFramePreviewPixels preview;
    if (!renderTarget_ || !stagingTexture_ || !context_ || targetWidth_ <= 0 || targetHeight_ <= 0) {
      return preview;
    }

    context_->CopyResource(stagingTexture_.get(), renderTarget_.get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(stagingTexture_.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      return preview;
    }

    downscaleBgraNearestNeighbor(
        static_cast<const uint8_t*>(mapped.pData),
        targetWidth_,
        targetHeight_,
        static_cast<int>(mapped.RowPitch),
        preview);
    context_->Unmap(stagingTexture_.get(), 0);
    return preview;
  }

  // RENDER THREAD (cheap, ~microseconds): copy the finished program frame into a
  // GPU-only keyed-mutex SHARED texture (GPU->GPU, no CPU read, no staging). A
  // second D3D device on a dedicated thread (vcamTapLoop) reads it back. Producer
  // side: acquire key 0, copy, release key 1. Non-blocking - if the tap still
  // holds it, skip this frame.
  void exportVcamSharedTexture(ID3D11Texture2D* source) {
    if (!renderTarget_ || !context_ || targetWidth_ <= 0 || targetHeight_ <= 0) {
      return;
    }
    // The shared texture is a FIXED 1920x1080 (the vcam's native format); the
    // program may be 4K. Downscale on the GPU here with a linear scale-blit, so
    // the render-thread copy and the tap readback are both 1080p (not 4K) - keeps
    // the render tick cheap (Take stays responsive) and the readback fast.
    if (!ensureVcamTap(kVcamOutW, kVcamOutH) || !vcamShared1Rtv_ || !vcamMutex1_) {
      return;
    }
    if (!ensureVcamSourceSrv(source)) {
      return;
    }
    if (vcamMutex1_->AcquireSync(0, 0) != S_OK) {
      return;  // tap holds it; keep this frame in renderTarget_, blit next tick
    }
    // Scale-blit: draw the full program (SRV) into the 1080p shared RTV. State
    // set here is re-established by the next render() tick (and the passes that
    // run after this one set their own), so no save/restore is needed - but we
    // must unbind the source SRV afterward so next frame can bind it as an RTV.
    ID3D11RenderTargetView* rtv = vcamShared1Rtv_.get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(kVcamOutW), static_cast<float>(kVcamOutH), 0.f, 1.f};
    context_->RSSetViewports(1, &vp);
    D3D11_RECT scissor{0, 0, kVcamOutW, kVcamOutH};
    context_->RSSetScissorRects(1, &scissor);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(texturedPixelShader_.get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[] = {vcamSourceSrv_.get()};
    context_->PSSetShaderResources(0, 1, srvs);
    ID3D11SamplerState* samplers[] = {samplerState_.get()};
    context_->PSSetSamplers(0, 1, samplers);
    writeVcamIdentityConstants();
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* nullSrv[] = {nullptr};
    context_->PSSetShaderResources(0, 1, nullSrv);
    vcamMutex1_->ReleaseSync(1);
    vcamNewFrame_.store(true, std::memory_order_release);
    vcamCv_.notify_one();
  }

  // (Re)creates the SRV over the output source (renderTarget_, or the trial
  // watermark stage's copy) so the scale-blit can sample the program. Rebuilt
  // when that texture changes (output-size change, watermark on or off).
  bool ensureVcamSourceSrv(ID3D11Texture2D* source) {
    if (vcamSourceSrv_ && vcamSourceSrvFrom_ == source) {
      return true;
    }
    vcamSourceSrv_ = {};
    vcamSourceSrvFrom_ = nullptr;
    if (!source) return false;
    if (FAILED(device_->CreateShaderResourceView(source, nullptr, vcamSourceSrv_.put()))) {
      return false;
    }
    vcamSourceSrvFrom_ = source;
    return true;
  }

  // Identity layer constants for the pass-through scale-blit (no grade, full UV).
  void writeVcamIdentityConstants() {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constantBuffer_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      return;
    }
    auto* c = static_cast<LayerShaderConstants*>(mapped.pData);
    *c = {};
    c->color[0] = c->color[1] = c->color[2] = c->color[3] = 1.f;
    c->exposure = c->contrast = c->saturation = c->temperature = 0.f;
    c->uvScale[0] = c->uvScale[1] = 1.f;
    c->uvOffset[0] = c->uvOffset[1] = 0.f;
    context_->Unmap(constantBuffer_.get(), 0);
    ID3D11Buffer* buffers[] = {constantBuffer_.get()};
    context_->PSSetConstantBuffers(0, 1, buffers);
  }

  // Lazily builds the vcam readback rig: a dedicated D3D device + a keyed-mutex
  // shared texture the render device writes and the tap device reads, plus the
  // tap thread. Rebuilt if the program size changes. Returns false on failure.
  bool ensureVcamTap(int width, int height) {
    if (vcamShared1_ && vcamTapW_ == width && vcamTapH_ == height) {
      return true;
    }
    stopVcamTap();  // tear down any prior-size rig first
    vcamTapW_ = width;
    vcamTapH_ = height;

    // Keyed-mutex shared texture on the RENDER device (producer).
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, vcamShared1_.put()))) {
      return false;
    }
    if (FAILED(device_->CreateRenderTargetView(vcamShared1_.get(), nullptr, vcamShared1Rtv_.put()))) {
      vcamShared1_ = {};
      return false;
    }
    ComPtrLite<IDXGIResource> dxgiRes;
    HANDLE shared = nullptr;
    if (FAILED(vcamShared1_->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(dxgiRes.put()))) ||
        FAILED(dxgiRes->GetSharedHandle(&shared)) || shared == nullptr ||
        FAILED(vcamShared1_->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(vcamMutex1_.put())))) {
      vcamShared1_ = {};
      vcamMutex1_ = {};
      return false;
    }

    // Second D3D device (consumer) - its own immediate context, so the slow read
    // never touches the render context (no multithread tax, no coreMutex).
    // On the render device's own adapter (as D3DProgramBuffer and
    // D3DDecoupledExport do): the shared texture only opens on that adapter.
    // The production render device is the default hardware adapter, so this is
    // the device it always was; a WARP render device (the watermark goldens)
    // gets a WARP tap device instead of one that cannot open its texture.
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    ComPtrLite<IDXGIDevice> vcamDxgi;
    ComPtrLite<IDXGIAdapter> vcamAdapter;
    if (FAILED(device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(vcamDxgi.put()))) ||
        FAILED(vcamDxgi->GetAdapter(vcamAdapter.put())) ||
        FAILED(D3D11CreateDevice(vcamAdapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                 vcamDevice2_.put(), &fl, vcamContext2_.put()))) {
      stopVcamTap();
      return false;
    }
    if (FAILED(vcamDevice2_->OpenSharedResource(shared, __uuidof(ID3D11Texture2D),
                                                reinterpret_cast<void**>(vcamShared2_.put()))) ||
        FAILED(vcamShared2_->QueryInterface(__uuidof(IDXGIKeyedMutex),
                                            reinterpret_cast<void**>(vcamMutex2_.put())))) {
      stopVcamTap();
      return false;
    }
    // GPU BGRA->NV12 convert rig, entirely on the SECOND device (see
    // kVcamNv12YPixelShader / kVcamNv12UvPixelShader): sample the shared BGRA,
    // render Y into an R8 target + interleaved UV into a half-res R8G8 target,
    // copy both into small stagings. The CPU readback shrinks to ~3MB of
    // finished NV12 with zero per-pixel CPU work.
    //
    // Source SRV: vcamShared1_ is created with BIND_SHADER_RESOURCE, so the
    // shared texture opened on this device normally supports a direct SRV. If
    // the driver refuses, fall back to a device2-local copy that carries the
    // shader-resource bind and sample that instead.
    vcamUseLocalCopy2_ = false;
    if (FAILED(vcamDevice2_->CreateShaderResourceView(vcamShared2_.get(), nullptr, vcamSrcSrv2_.put()))) {
      vcamSrcSrv2_ = {};
      D3D11_TEXTURE2D_DESC ldesc = desc;
      ldesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      ldesc.MiscFlags = 0;
      if (FAILED(vcamDevice2_->CreateTexture2D(&ldesc, nullptr, vcamLocal2_.put())) ||
          FAILED(vcamDevice2_->CreateShaderResourceView(vcamLocal2_.get(), nullptr, vcamSrcSrv2_.put()))) {
        stopVcamTap();
        return false;
      }
      vcamUseLocalCopy2_ = true;
    }
    std::string shaderError;
    const auto vsBlob = compileShader(kCompositorVertexShader, "main", "vs_5_0", shaderError);
    const auto psYBlob = compileShader(kVcamNv12YPixelShader, "main", "ps_5_0", shaderError);
    const auto psUvBlob = compileShader(kVcamNv12UvPixelShader, "main", "ps_5_0", shaderError);
    if (!vsBlob || !psYBlob || !psUvBlob ||
        FAILED(vcamDevice2_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                                nullptr, vcamVs2_.put())) ||
        FAILED(vcamDevice2_->CreatePixelShader(psYBlob->GetBufferPointer(), psYBlob->GetBufferSize(),
                                               nullptr, vcamPsY2_.put())) ||
        FAILED(vcamDevice2_->CreatePixelShader(psUvBlob->GetBufferPointer(), psUvBlob->GetBufferSize(),
                                               nullptr, vcamPsUV2_.put()))) {
      ::corevideo::core::nativeLogf("[vcam-tap] NV12 shader build failed: %s\n", shaderError.c_str());
      stopVcamTap();
      return false;
    }
    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;  // linear = the 2x2 chroma box average
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MinLOD = 0.f;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(vcamDevice2_->CreateSamplerState(&sampDesc, vcamSampler2_.put()))) {
      stopVcamTap();
      return false;
    }
    // Y/UV render targets + their CPU-read stagings (the ~3MB readback).
    const auto makeTex2 = [this](UINT tw, UINT th, DXGI_FORMAT fmt, bool staging,
                                 ComPtrLite<ID3D11Texture2D>& outTex) -> bool {
      D3D11_TEXTURE2D_DESC t{};
      t.Width = tw;
      t.Height = th;
      t.MipLevels = 1;
      t.ArraySize = 1;
      t.Format = fmt;
      t.SampleDesc.Count = 1;
      t.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
      t.BindFlags = staging ? 0u : D3D11_BIND_RENDER_TARGET;
      t.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0u;
      return SUCCEEDED(vcamDevice2_->CreateTexture2D(&t, nullptr, outTex.put()));
    };
    const UINT yw = static_cast<UINT>(width);
    const UINT yh = static_cast<UINT>(height);
    if (!makeTex2(yw, yh, DXGI_FORMAT_R8_UNORM, false, vcamTexY2_) ||
        FAILED(vcamDevice2_->CreateRenderTargetView(vcamTexY2_.get(), nullptr, vcamRtvY2_.put())) ||
        !makeTex2(yw / 2, yh / 2, DXGI_FORMAT_R8G8_UNORM, false, vcamTexUV2_) ||
        FAILED(vcamDevice2_->CreateRenderTargetView(vcamTexUV2_.get(), nullptr, vcamRtvUV2_.put())) ||
        !makeTex2(yw, yh, DXGI_FORMAT_R8_UNORM, true, vcamStagY2_) ||
        !makeTex2(yw / 2, yh / 2, DXGI_FORMAT_R8G8_UNORM, true, vcamStagUV2_)) {
      stopVcamTap();
      return false;
    }
    vcamTapStop_.store(false, std::memory_order_release);
    vcamThread_ = std::thread([this] { vcamTapLoop(); });
    ::corevideo::core::nativeLogf("[vcam-tap] rig built OK %dx%d (device2 + shared%s + GPU NV12 targets + stagings + thread)\n",
                 width, height, vcamUseLocalCopy2_ ? " via local copy" : " direct SRV");
    return true;
  }

  // DEDICATED TAP THREAD (own device): the BGRA->NV12 convert runs as two GPU
  // passes HERE (Y into R8, half-res UV into R8G8 - see kVcamNv12YPixelShader),
  // so the GPU->CPU readback is ~3MB of finished NV12 planes with zero per-pixel
  // CPU work, touching neither the render thread/coreMutex nor the audio worker.
  // The NV12 is stashed in vcamLatestNv12_; the output worker fetches it with a
  // cheap CPU copy via takeVcamNv12().
  void vcamTapLoop() {
    // Throughput work, not latency work: this thread still reads UNCACHED
    // (write-combined) staging memory - now ~3MB of NV12 instead of ~8MB of BGRA
    // plus a ~15ms scalar convert. Run it BELOW_NORMAL so under system pressure
    // it loses slices before the OS audio engine / other apps do: a dropped vcam
    // frame is invisible, system-wide audio glitching (owner's browser+DAW
    // stress test) is not.
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (!vcamTapStop_.load(std::memory_order_acquire)) {
      {
        std::unique_lock<std::mutex> lk(vcamCvMutex_);
        vcamCv_.wait_for(lk, std::chrono::milliseconds(16), [this] {
          return vcamNewFrame_.load(std::memory_order_acquire) ||
                 vcamTapStop_.load(std::memory_order_acquire);
        });
        vcamNewFrame_.store(false, std::memory_order_release);
      }
      if (vcamTapStop_.load(std::memory_order_acquire)) break;
      if (!vcamMutex2_ || !vcamShared2_ || !vcamContext2_ || !vcamSrcSrv2_ ||
          !vcamVs2_ || !vcamPsY2_ || !vcamPsUV2_ || !vcamSampler2_ ||
          !vcamTexY2_ || !vcamRtvY2_ || !vcamTexUV2_ || !vcamRtvUV2_ ||
          !vcamStagY2_ || !vcamStagUV2_) {
        continue;
      }
      if (vcamMutex2_->AcquireSync(1, 8) != S_OK) continue;  // producer still writing; try later
      ID3D11DeviceContext* ctx = vcamContext2_.get();
      // Release the keyed mutex as soon as every command that touches the shared
      // texture has been ISSUED (ReleaseSync queues in command order on this
      // context), so the render thread can produce the next frame while we map.
      bool released = false;
      if (vcamUseLocalCopy2_ && vcamLocal2_) {
        // Driver refused a direct SRV over the shared texture: copy into the
        // device2-local sampleable texture first (frees the producer sooner).
        ctx->CopyResource(vcamLocal2_.get(), vcamShared2_.get());
        vcamMutex2_->ReleaseSync(0);
        released = true;
      }
      // Two fullscreen-triangle passes on a fresh-default-state context (no
      // blend, no scissor, CULL_BACK is fine for the standard SV_VertexID
      // triangle): Y plane at full res, interleaved UV at half res.
      ctx->IASetInputLayout(nullptr);
      ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      ctx->VSSetShader(vcamVs2_.get(), nullptr, 0);
      ID3D11ShaderResourceView* srvs[] = {vcamSrcSrv2_.get()};
      ctx->PSSetShaderResources(0, 1, srvs);
      ID3D11SamplerState* samplers[] = {vcamSampler2_.get()};
      ctx->PSSetSamplers(0, 1, samplers);
      const int w = vcamTapW_;
      const int h = vcamTapH_;
      ID3D11RenderTargetView* rtvY = vcamRtvY2_.get();
      ctx->OMSetRenderTargets(1, &rtvY, nullptr);
      D3D11_VIEWPORT vpY{0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
      ctx->RSSetViewports(1, &vpY);
      ctx->PSSetShader(vcamPsY2_.get(), nullptr, 0);
      ctx->Draw(3, 0);
      ID3D11RenderTargetView* rtvUV = vcamRtvUV2_.get();
      ctx->OMSetRenderTargets(1, &rtvUV, nullptr);
      D3D11_VIEWPORT vpUV{0.f, 0.f, static_cast<float>(w / 2), static_cast<float>(h / 2), 0.f, 1.f};
      ctx->RSSetViewports(1, &vpUV);
      ctx->PSSetShader(vcamPsUV2_.get(), nullptr, 0);
      ctx->Draw(3, 0);
      ID3D11ShaderResourceView* nullSrv[] = {nullptr};
      ctx->PSSetShaderResources(0, 1, nullSrv);
      ID3D11RenderTargetView* nullRtv[] = {nullptr};
      ctx->OMSetRenderTargets(1, nullRtv, nullptr);
      ctx->CopyResource(vcamStagY2_.get(), vcamTexY2_.get());
      ctx->CopyResource(vcamStagUV2_.get(), vcamTexUV2_.get());
      if (!released) {
        vcamMutex2_->ReleaseSync(0);
      }
      // Read back the two small stagings into the publish buffer: Y plane rows,
      // then interleaved UV rows (NV12 layout), honoring each RowPitch. The Map
      // blocks until the draws/copies above complete.
      static core::FrameAllocationFailures allocationFailures("vcam-tap");
      auto nv12 = core::tryMakeFrameBuffer(nv12FrameSize(w, h));
      if (!nv12) {
        allocationFailures.note(nv12FrameSize(w, h));
        continue;  // #728: this tap frame is skipped; the CV wait still paces the loop
      }
      bool ok = false;
      D3D11_MAPPED_SUBRESOURCE mapY{};
      if (SUCCEEDED(ctx->Map(vcamStagY2_.get(), 0, D3D11_MAP_READ, 0, &mapY))) {
        const auto* srcY = static_cast<const uint8_t*>(mapY.pData);
        for (int row = 0; row < h; ++row) {
          std::memcpy(nv12->data() + static_cast<size_t>(row) * w,
                      srcY + static_cast<size_t>(row) * mapY.RowPitch,
                      static_cast<size_t>(w));
        }
        ctx->Unmap(vcamStagY2_.get(), 0);
        D3D11_MAPPED_SUBRESOURCE mapUV{};
        if (SUCCEEDED(ctx->Map(vcamStagUV2_.get(), 0, D3D11_MAP_READ, 0, &mapUV))) {
          uint8_t* dstUV = nv12->data() + static_cast<size_t>(w) * static_cast<size_t>(h);
          const auto* srcUV = static_cast<const uint8_t*>(mapUV.pData);
          for (int row = 0; row < h / 2; ++row) {
            std::memcpy(dstUV + static_cast<size_t>(row) * w,
                        srcUV + static_cast<size_t>(row) * mapUV.RowPitch,
                        static_cast<size_t>(w));  // (w/2) UV pairs = w bytes per row
          }
          ctx->Unmap(vcamStagUV2_.get(), 0);
          ok = true;
        }
      }
      if (ok) {
        // PUSH FIRST, then store. Publishing here is what puts the virtual camera
        // on the render cadence: the ~50Hz output worker used to poll for this
        // frame, so a 60fps program reached the camera at 50fps. Deliberately
        // OUTSIDE vcamNv12Mutex_ — the publish is a ~3MB memcpy, and holding the
        // handoff lock across it would stall the output worker's takeVcamNv12.
        {
          std::lock_guard<std::mutex> sinkLock(vcamSinkMutex_);
          if (vcamSink_) {
            vcamSink_(nv12, w, h);
          }
          if (identifiedVcamSink_) identifiedVcamSink_(nv12, w, h, 0, 0);
        }
        std::lock_guard<std::mutex> lock(vcamNv12Mutex_);
        vcamLatestW_ = w;
        vcamLatestH_ = h;
        vcamLatestNv12_ = std::move(nv12);
        ++vcamLatestGen_;
      } else if (!vcamTapErrorLogged_) {
        // Device removed / driver reset / TDR: skip frames (never crash, never
        // spin - the CV wait above still paces the loop); log ONCE per rig.
        ::corevideo::core::nativeLogf("[vcam-tap] GPU NV12 staging Map failed; skipping frames\n");
        vcamTapErrorLogged_ = true;
      }
    }
  }

  void stopVcamTap() {
    vcamTapStop_.store(true, std::memory_order_release);
    vcamCv_.notify_all();
    if (vcamThread_.joinable()) {
      vcamThread_.join();
    }
    vcamStagY2_ = {};
    vcamStagUV2_ = {};
    vcamRtvY2_ = {};
    vcamTexY2_ = {};
    vcamRtvUV2_ = {};
    vcamTexUV2_ = {};
    vcamSrcSrv2_ = {};
    vcamLocal2_ = {};
    vcamUseLocalCopy2_ = false;
    vcamSampler2_ = {};
    vcamVs2_ = {};
    vcamPsY2_ = {};
    vcamPsUV2_ = {};
    vcamTapErrorLogged_ = false;
    vcamShared2_ = {};
    vcamMutex2_ = {};
    vcamContext2_ = {};
    vcamDevice2_ = {};
    vcamShared1_ = {};
    vcamShared1Rtv_ = {};
    vcamMutex1_ = {};
    vcamSourceSrv_ = {};
    vcamSourceSrvFrom_ = nullptr;
    vcamTapW_ = 0;
    vcamTapH_ = 0;
  }

  // OUTPUT-WORKER THREAD (cheap): hand back the tap's most recent NV12 frame with
  // a plain ~3MB CPU copy - no GPU Map, no per-pixel conversion here, so it never
  // starves the audio/output worker. Returns false when there's no new frame
  // since the last take.
  // This adapter's full-resolution program tap is NV12 (there is no full BGRA
  // readback on Windows — that would be an 8MB/frame GPU->CPU Map). Recording
  // mixes from it via RecordingSessionRequest::programNv12.
  // #597 Lever A control plane. Called by MediaCore only when the value
  // CHANGES (a transition, never per frame), from the output tick rather than
  // the render thread - hence the relaxed atomic: the render thread reads it
  // once per frame and a one-frame-late adoption of a new divisor is harmless.
  void setEncoderExportDivisor(int divisor) override {
    encoderExportDivisor_.store((std::max)(1, divisor), std::memory_order_relaxed);
  }

  // #597 Task 6: the applied divisor and the shed count, published together at
  // realtimeEvidence.encoderExport. encoderExportShedFrames_ is bumped once,
  // on the render thread, exactly where exportEncoderSharedTexture() decides
  // NOT to submit - see the increment there.
  [[nodiscard]] int encoderExportDivisor() const override {
    return encoderExportDivisor_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::int64_t encoderExportShedFrames() const override {
    return encoderExportShedFrames_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] bool encoderExporting() const override {
    return encoderExporting_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] bool suppliesProgramNv12() const override { return true; }
  // #1521: the Program buffer converts to NV12 at Program size when the plan asks.
  // Unbuffered there is no such tap, and a larger recording keeps its old path.
  [[nodiscard]] bool suppliesProgramSizeNv12() const override { return programBufferFrames() > 0; }

  // Owner side, any thread. Only the set changes here; the one exporting compositor adopts the
  // change on its own thread. A replaced or cleared tap stops advertising before this returns, and
  // an idle isolated monitor worker is woken so the old export is retired without a monitor batch.
  void setMultiviewEncodeTap(std::shared_ptr<MultiviewEncodeTap> tap) override {
    if (!encodeTaps_) return;
    switch (encodeTaps_->assign(0, std::move(tap))) {
      case MultiviewEncodeTapSet::Assignment::Changed: encodeTapsChanged(); break;
      case MultiviewEncodeTapSet::Assignment::Unchanged: break;
      case MultiviewEncodeTapSet::Assignment::Refused:
        ::corevideo::core::nativeLogf("[multiview-output] encode tap refused: it already has a lane\n");
        break;
    }
  }

  void addMultiviewEncodeTap(std::shared_ptr<MultiviewEncodeTap> tap) override {
    if (!encodeTaps_ || !tap) return;
    if (encodeTaps_->add(std::move(tap)) >= 0) encodeTapsChanged();
    else ::corevideo::core::nativeLogf("[multiview-output] encode tap refused: no free encoder lane, or it already has one\n");
  }

  void encodeTapsChanged() {
    if (auxiliaryMonitorWorker_) auxiliaryMonitorWorker_->requestMaintenance();
  }

  void setVcamFrameSink(VcamFrameSink sink) override {
    // Blocks until any in-flight sink call returns, so clearing this is a safe
    // teardown barrier for the callee (MediaCore's publisher outlives the
    // compositor only if the sink is cleared first — see ~MediaCore).
    std::lock_guard<std::mutex> lock(vcamSinkMutex_);
    vcamSink_ = std::move(sink);
    identifiedVcamSink_ = {};
  }
  void setIdentifiedVcamFrameSink(IdentifiedVcamFrameSink sink) override {
    std::lock_guard<std::mutex> lock(vcamSinkMutex_);
    vcamSink_ = {};
    identifiedVcamSink_ = std::move(sink);
  }

  [[nodiscard]] bool publishesVcamFrames() const override { return true; }

  bool takeVcamNv12(std::vector<uint8_t>& outNv12, int& w, int& h) override {
    std::shared_ptr<const std::vector<uint8_t>> shared;
    if (!takeVcamNv12Shared(shared, w, h)) return false;
    outNv12 = *shared;
    return true;
  }

  // OUTPUT-WORKER THREAD: the straight-alpha key for one Program frame (see
  // renderGraphicsKeyPass / D3DGraphicsKeyTap / GraphicsKeyRing). The tap is
  // swapped on the render thread, so take the shared_ptr under its mutex first.
  bool supportsGraphicsKey() const override { return true; }
  // Phase 4 O4e: the keyed-mutex encoder texture (encoderExport_).
  bool supportsEncoderTextureExport() const override { return true; }
  // Trial output watermark (contract P2). setOutputWatermark is called from the
  // command thread (MediaCore, under coreMutex) and outputWatermarkState from
  // any thread: both touch only atomics. The render thread adopts a new image
  // at the start of its next renderImmediate (adoptOutputWatermark), so a frame
  // is never half marked and the render path takes no lock.
  bool supportsOutputWatermark() const override { return true; }
  void setOutputWatermark(std::shared_ptr<const compositor::WatermarkImage> image) override {
    const bool on = image != nullptr;
    std::atomic_store(&pendingWatermark_, std::move(image));
    watermarkState_.store(on ? compositor::OutputWatermarkState::On : compositor::OutputWatermarkState::Off,
                          std::memory_order_release);
    watermarkRevision_.fetch_add(1, std::memory_order_acq_rel);
  }
  compositor::OutputWatermarkState outputWatermarkState() const override {
    return watermarkState_.load(std::memory_order_acquire);
  }
  bool selectGraphicsKey(int64_t programFrameNumber, int64_t nowMs, GraphicsKeySelection& out) override {
    std::shared_ptr<D3DGraphicsKeyTap> tap;
    { std::lock_guard<std::mutex> lock(graphicsKeyTapMutex_); tap = graphicsKeyTap_; }
    return tap && tap->select(programFrameNumber, nowMs, out);
  }
  bool graphicsKeyActive() const override {
    std::lock_guard<std::mutex> lock(graphicsKeyTapMutex_);
    return graphicsKeyTap_ != nullptr;
  }
  bool supportsGraphicsKeyPreview() const override { return true; }
  ProgramFrameSharedTexture graphicsKeyPreviewTexture(uint64_t& epoch) const override {
    epoch = 0;
    ProgramFrameSharedTexture out;
    if (!keyPreviewExport_ || !keyPreviewExport_->ready()) return out;
    const auto frame = keyPreviewExport_->publishedFrameNumber()->load(std::memory_order_acquire);
    if (frame < 0 || !keyPreviewExport_->handle()) return out;
    out.sharedHandleHex = handleToHex(keyPreviewExport_->handle());
    out.width = kGraphicsKeyPreviewWidth;
    out.height = kGraphicsKeyPreviewHeight;
    out.format = "B8G8R8A8_UNORM";
    out.frameNumber = frame;
    epoch = keyPreviewEpoch_;
    return out;
  }
  GraphicsKeyPreviewObservation graphicsKeyPreviewObservation() const override {
    auto observation = keyPreviewObservation_;
    observation.targetAllocated = static_cast<bool>(keyPreviewTarget_);
    observation.exporterAllocated = static_cast<bool>(keyPreviewExport_);
    observation.exporterReady = keyPreviewExport_ && keyPreviewExport_->ready();
    observation.exporterCreatedOffCallerThread = observation.exporterReady &&
        keyPreviewExport_->creationThread() != keyPreviewExportCaller_;
    return observation;
  }

  bool takeVcamNv12Shared(std::shared_ptr<const std::vector<uint8_t>>& outNv12,
                          int& w, int& h) override {
    std::lock_guard<std::mutex> lock(vcamNv12Mutex_);
    if (!vcamLatestNv12_ || vcamLatestNv12_->empty() || vcamLatestGen_ == vcamLastTakenGen_) {
      return false;
    }
    vcamLastTakenGen_ = vcamLatestGen_;
    w = vcamLatestW_;
    h = vcamLatestH_;
    outNv12 = vcamLatestNv12_;
    return true;
  }

  ComPtrLite<ID3D11Device> device_;
  ComPtrLite<ID3D11DeviceContext> context_;
  // The isolated monitor backend (its own device): named by the undrawn-graphics diagnostic.
  const bool monitorBackend_ = false;
  ComPtrLite<ID3D11VertexShader> vertexShader_;
  bool tilesEffectsAvailable_ = true;
  ComPtrLite<ID3D11PixelShader> pixelShader_;
  ComPtrLite<ID3D11PixelShader> texturedPixelShader_;
  ComPtrLite<ID3D11PixelShader> yuvPixelShader_;
  ComPtrLite<ID3D11PixelShader> overlayPixelShader_;
  ComPtrLite<ID3D11SamplerState> samplerState_;
  ComPtrLite<ID3D11Buffer> constantBuffer_;
  struct AdvancedResource {
    uint64_t lastUse = 0;
    ComPtrLite<ID3D11Buffer> constants;
    ComPtrLite<ID3D11ShaderResourceView> curves;
    std::shared_ptr<ComPtrLite<ID3D11ShaderResourceView>> cubes[8];
  };
  std::map<std::string, AdvancedResource> advancedGrades_;
  uint64_t advancedResourceUse_ = 0;
  std::map<std::string, std::weak_ptr<ComPtrLite<ID3D11ShaderResourceView>>> gradeCubeCache_;
  bool bindAdvancedGrade(const CompositorColorGrade& grade) {
    if (!grade.advanced || grade.advanced->bypass) {
      ID3D11Buffer* empty[] = {nullptr}; context_->PSSetConstantBuffers(1, 1, empty);
      ID3D11ShaderResourceView* noTexture[] = {nullptr}; context_->PSSetShaderResources(3, 1, noTexture);
      ID3D11ShaderResourceView* noCubes[8]{}; context_->PSSetShaderResources(4,8,noCubes);
      return true;
    }
    const auto& key = grade.advanced->content;
    auto found = advancedGrades_.find(key);
    if (found == advancedGrades_.end()) {
      AdvancedResource resource;
      const auto constants = advancedGradeConstants(grade);
      D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(constants); bd.Usage = D3D11_USAGE_IMMUTABLE;
      bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = &constants;
      if (FAILED(device_->CreateBuffer(&bd, &data, resource.constants.put()))) return false;
      const auto samples = compileGradeCurves(grade);
      D3D11_TEXTURE2D_DESC td{}; td.Width = 16; td.Height = 32; td.MipLevels = td.ArraySize = 1;
      td.Format = DXGI_FORMAT_R32G32_FLOAT; td.SampleDesc.Count = 1;
      td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      data.pSysMem = samples.data(); data.SysMemPitch = 16 * 2 * sizeof(float);
      ComPtrLite<ID3D11Texture2D> texture;
      if (FAILED(device_->CreateTexture2D(&td, &data, texture.put())) ||
          FAILED(device_->CreateShaderResourceView(texture.get(), nullptr, resource.curves.put()))) return false;
      for (size_t i=0;i<grade.advanced->operations.size();++i) if (const auto& cube=grade.advanced->operations[i].cube) {
        if (const auto cached = gradeCubeCache_.find(cube->hash); cached != gradeCubeCache_.end()) resource.cubes[i] = cached->second.lock();
        if (resource.cubes[i]) continue;
        resource.cubes[i] = std::make_shared<ComPtrLite<ID3D11ShaderResourceView>>();
        D3D11_TEXTURE3D_DESC cd{}; cd.Width=cd.Height=cd.Depth=cube->size; cd.MipLevels=1;
        cd.Format=DXGI_FORMAT_R32G32B32A32_FLOAT; cd.Usage=D3D11_USAGE_IMMUTABLE; cd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        data.pSysMem=cube->rgba.data(); data.SysMemPitch=cube->size*4*sizeof(float); data.SysMemSlicePitch=cube->size*data.SysMemPitch;
        ComPtrLite<ID3D11Texture3D> lut;
        if (FAILED(device_->CreateTexture3D(&cd,&data,lut.put())) || FAILED(device_->CreateShaderResourceView(lut.get(),nullptr,resource.cubes[i]->put()))) return false;
        if (gradeCubeCache_.size() >= 64) gradeCubeCache_.erase(gradeCubeCache_.begin());
        gradeCubeCache_[cube->hash] = resource.cubes[i];
      }
      if (advancedGrades_.size() >= 64) advancedGrades_.erase(std::min_element(advancedGrades_.begin(),advancedGrades_.end(),
          [](const auto& a,const auto& b) { return a.second.lastUse < b.second.lastUse; }));
      found = advancedGrades_.emplace(key, std::move(resource)).first;
    }
    found->second.lastUse = ++advancedResourceUse_;
    ID3D11Buffer* buffers[] = {found->second.constants.get()}; context_->PSSetConstantBuffers(1, 1, buffers);
    ID3D11ShaderResourceView* views[] = {found->second.curves.get()}; context_->PSSetShaderResources(3, 1, views);
    ID3D11ShaderResourceView* cubes[8]{}; for(size_t i=0;i<8;++i) cubes[i]=found->second.cubes[i] ? found->second.cubes[i]->get() : nullptr;
    context_->PSSetShaderResources(4,8,cubes);
    ID3D11SamplerState* sampler[]={samplerState_.get()}; context_->PSSetSamplers(1,1,sampler);
    return true;
  }
  ComPtrLite<ID3D11BlendState> blendState_;
  ComPtrLite<ID3D11BlendState> premultipliedBlendState_;
  ComPtrLite<ID3D11BlendState> keyFadeBlendState_;
  ComPtrLite<ID3D11RasterizerState> rasterizerState_;
  struct GraphicsSourceDraw { std::string id; uint64_t generation = 0; };
  std::array<GraphicsSourceDraw, 256> graphicsSourceDraws_;
  size_t graphicsSourceDrawCount_ = 0;
  ComPtrLite<ID3D11RasterizerState> scissorRasterizerState_;
  ComPtrLite<ID3D11Texture2D> renderTarget_;
  ComPtrLite<ID3D11RenderTargetView> renderTargetView_;
  ComPtrLite<ID3D11Texture2D> stagingTexture_;
  // Virtual-camera readback rig (see exportVcamSharedTexture / vcamTapLoop). The
  // render device writes vcamShared1_ (fast GPU->GPU); a SECOND device converts
  // it to NV12 on the GPU and reads back ~3MB of planes via two stagings on a
  // dedicated thread, so the readback touches neither the render thread/
  // coreMutex nor the audio worker - and no per-pixel CPU convert exists at all.
  ComPtrLite<ID3D11Texture2D> vcamShared1_;   // render device, keyed-mutex shared (1080p)
  ComPtrLite<ID3D11RenderTargetView> vcamShared1Rtv_;
  ComPtrLite<IDXGIKeyedMutex> vcamMutex1_;
  ComPtrLite<ID3D11ShaderResourceView> vcamSourceSrv_;  // SRV of the output source (the 4K program)
  ID3D11Texture2D* vcamSourceSrvFrom_ = nullptr;        // detects a new output source texture
  ComPtrLite<ID3D11Device> vcamDevice2_;      // dedicated readback device
  ComPtrLite<ID3D11DeviceContext> vcamContext2_;
  ComPtrLite<ID3D11Texture2D> vcamShared2_;   // vcamShared1_ opened on device2
  ComPtrLite<IDXGIKeyedMutex> vcamMutex2_;
  // GPU BGRA->NV12 convert rig on device2 (tap thread only, see vcamTapLoop and
  // kVcamNv12YPixelShader): two fullscreen passes render the Y plane (R8) and
  // the half-res interleaved UV plane (R8G8), so the CPU readback is ~3MB of
  // finished NV12 instead of ~8MB of BGRA + a scalar per-pixel convert.
  ComPtrLite<ID3D11VertexShader> vcamVs2_;    // fullscreen triangle (SV_VertexID)
  ComPtrLite<ID3D11PixelShader> vcamPsY2_;    // luma pass
  ComPtrLite<ID3D11PixelShader> vcamPsUV2_;   // chroma pass (linear 2x2 average)
  ComPtrLite<ID3D11SamplerState> vcamSampler2_;
  ComPtrLite<ID3D11ShaderResourceView> vcamSrcSrv2_;  // over vcamShared2_ (or vcamLocal2_)
  ComPtrLite<ID3D11Texture2D> vcamLocal2_;    // fallback source copy if the shared texture can't be an SRV
  bool vcamUseLocalCopy2_ = false;
  ComPtrLite<ID3D11Texture2D> vcamTexY2_;     // 1920x1080 R8_UNORM render target
  ComPtrLite<ID3D11RenderTargetView> vcamRtvY2_;
  ComPtrLite<ID3D11Texture2D> vcamTexUV2_;    // 960x540 R8G8_UNORM render target
  ComPtrLite<ID3D11RenderTargetView> vcamRtvUV2_;
  ComPtrLite<ID3D11Texture2D> vcamStagY2_;    // CPU-read stagings (the ~3MB NV12 readback)
  ComPtrLite<ID3D11Texture2D> vcamStagUV2_;
  bool vcamTapErrorLogged_ = false;  // tap-thread only; log the GPU path failure ONCE per rig
  int vcamTapW_ = 0;
  int vcamTapH_ = 0;
  std::thread vcamThread_;
  std::atomic<bool> vcamTapStop_{true};
  std::atomic<bool> vcamNewFrame_{false};
  std::mutex vcamCvMutex_;
  std::condition_variable vcamCv_;
  // The virtual camera serves a fixed 1920x1080 (the DLL's NV12 media type); the
  // program may render larger (up to 4K), so the tap downscales to this.
  static constexpr int kVcamOutW = 1920;
  static constexpr int kVcamOutH = 1080;
  // The tap publishes GPU-converted NV12 into vcamLatestNv12_ (Y plane then
  // interleaved UV, w*h*3/2 bytes); the output worker copies it out cheaply via
  // takeVcamNv12.
  std::mutex vcamNv12Mutex_;
  // Set once by MediaCore, called on the tap thread. Its own mutex (never nested
  // with vcamNv12Mutex_) so a publish never blocks the polled handoff.
  std::mutex vcamSinkMutex_;
  VcamFrameSink vcamSink_;
  IdentifiedVcamFrameSink identifiedVcamSink_;
  std::shared_ptr<const std::vector<uint8_t>> vcamLatestNv12_;
  int vcamLatestW_ = 0;
  int vcamLatestH_ = 0;
  uint64_t vcamLatestGen_ = 0;
  uint64_t vcamLastTakenGen_ = 0;
  ComPtrLite<ID3D11Texture2D> sharedTexture_;
  ComPtrLite<IDXGIKeyedMutex> sharedKeyedMutex_;
  std::unique_ptr<D3DDecoupledExport> encoderExport_;
  // #1612 live resize: the encoder export at the size Program is about to switch
  // to, created (deferred) when the switch starts so the switch never waits for it.
  std::unique_ptr<D3DDecoupledExport> nextEncoderExport_;
  // Per-participant keyed-mutex shared textures for the GPU multiview tiles.
  // (ParticipantTex is declared near the top of the class.)
  BoundedResourceRetirement<D3DDecoupledExport> exportRetirement_{256ull * 1024 * 1024};
  std::map<std::string, ParticipantTex> participantTextures_;
  // Per-source texture cache (SourceTex is declared near the top of the class):
  // one Y/U/V or BGRA texture set per stable source id, shared by every
  // composite pass + the export converts; entries evicted in render() when
  // unused. The counters feed ICompositor::sourceTexStats().
  std::map<std::string, SourceTex> sourceTextures_;
  CompositorSourceTexStats sourceTexStats_;
  // Multiview pass: a second render target; its shell-facing shared texture is
  // published through the decoupled exporter (no CPU staging — multiview never
  // reads back). See D3DDecoupledExport for why the export is off the render context.
  ComPtrLite<ID3D11Texture2D> multiviewRenderTarget_;
  ComPtrLite<ID3D11RenderTargetView> multiviewRenderTargetView_;
  std::unique_ptr<D3DDecoupledExport> multiviewExport_;
  // Remote multiview spike (set-multiview-output): a SECOND export of the same
  // multiview render target for the hardware encoder. A keyed mutex has one
  // consumer, so the WinUI swap chain's export cannot also feed the encoder.
  // Exists only while the tap is enabled; fed at the tap's fps.
  std::array<MultiviewEncoderLane, kMultiviewEncoderLanes> multiviewEncoderLanes_{};
  // CVP Remote encode taps (MultiviewEncodeTapSet.h). encodeTaps_: the set an owner's setters write
  // (null on a backend). encodeTapClaim_: this compositor's hold on the set it exports, held by
  // exactly one compositor at a time: the owner inline, the monitor backend with isolated monitors
  // (rehearsal 2026-12-20: that backend draws the multiview, and remote video waited forever for a
  // picture). Released with this compositor, including when its constructor throws.
  std::shared_ptr<MultiviewEncodeTapSet> encodeTaps_;
  MultiviewEncodeTapSet::Claim encodeTapClaim_;
  bool adoptsEncodeTapsInRender_ = false;
  uint64_t adoptedEncodeTapRevision_ = 0;
  bool encodeTapAdoptionPending_ = false;
  // Preview pass: a third render target; its shell-facing shared texture is also
  // published through a decoupled exporter.
  ComPtrLite<ID3D11Texture2D> previewRenderTarget_;
  ComPtrLite<ID3D11RenderTargetView> previewRenderTargetView_;
  std::unique_ptr<D3DDecoupledExport> previewExport_;
  // NDI graphics key pass: a fourth render target (graphics instances only,
  // cleared to transparent, Program-sized so the shared viewport/scissor
  // helpers apply unchanged) and its off-thread straight-alpha reader. Both
  // exist only while a plan asks for graphicsKeyReadback.
  ComPtrLite<ID3D11Texture2D> graphicsKeyTarget_;
  ComPtrLite<ID3D11RenderTargetView> graphicsKeyTargetView_;
  int graphicsKeyWidth_ = 0;
  int graphicsKeyHeight_ = 0;
  mutable std::mutex graphicsKeyTapMutex_;
  std::shared_ptr<D3DGraphicsKeyTap> graphicsKeyTap_;
  // Render target backoff (same rule as the tap's): survives releaseGraphicsKey.
  GraphicsKeyRetryLatch graphicsKeyTargetLatch_;

  bool ensureGraphicsKeyTarget(int width, int height) {
    if (graphicsKeyTarget_ && graphicsKeyWidth_ == width && graphicsKeyHeight_ == height) return true;
    const auto now = D3DGraphicsKeyTap::steadyNowMs();
    if (!graphicsKeyTargetLatch_.shouldAttempt(width, height, now)) return false;
    graphicsKeyTarget_ = {};
    graphicsKeyTargetView_ = {};
    graphicsKeyWidth_ = width;
    graphicsKeyHeight_ = height;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, graphicsKeyTarget_.put())) ||
        FAILED(device_->CreateRenderTargetView(graphicsKeyTarget_.get(), nullptr, graphicsKeyTargetView_.put()))) {
      graphicsKeyTarget_ = {};
      graphicsKeyTargetView_ = {};
      if (graphicsKeyTargetLatch_.noteFailure(width, height, now)) {
        ::corevideo::core::nativeLogf("[graphics-key] key render target creation failed (%dx%d); retrying every %llds\n",
            width, height, static_cast<long long>(GraphicsKeyRetryLatch::kRetryAfterMs / 1000));
      }
      return false;
    }
    graphicsKeyTargetLatch_.noteSuccess();
    return true;
  }

  // #1720: a tap retired while its rig is still building (the key turned off within its
  // first frames) would join that build (up to ~90 ms) here, on the render thread. It is
  // released on a worker instead; the compositor's teardown joins those workers.
  struct GraphicsKeyRetirement {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
  };
  std::vector<GraphicsKeyRetirement> graphicsKeyRetirements_;  // render thread and teardown only
  void reapGraphicsKeyRetirements(bool all) {
    for (auto it = graphicsKeyRetirements_.begin(); it != graphicsKeyRetirements_.end();) {
      if (all || it->done->load(std::memory_order_acquire)) { it->thread.join(); it = graphicsKeyRetirements_.erase(it); }
      else ++it;
    }
  }
  // #1729: a live canvas change replaces the Program buffer. The replaced one is
  // freed when its last owner lets go, and freeing it stops and joins its four
  // workers and releases its textures: 21-31 ms measured. The outputs normally
  // let go last, on their delivery thread. When the render thread is late at the
  // adoption (a held tick), the outputs drain the replaced buffer first and the
  // render thread's cancelled composition held the last reference, so the free
  // ran under the render hold: 50 ms forced stall + 31 ms = 81 ms, near the
  // 3-frame catch-up bound (83 ms) that skips Program slots past it. A replaced
  // buffer the render thread would free is freed on a worker instead; the
  // compositor's teardown joins those workers.
  struct ProgramBufferRetirement {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
  };
  std::vector<ProgramBufferRetirement> programBufferRetirements_;  // render thread and teardown only
  void reapProgramBufferRetirements(bool all) {
    for (auto it = programBufferRetirements_.begin(); it != programBufferRetirements_.end();) {
      if (all || it->done->load(std::memory_order_acquire)) { it->thread.join(); it = programBufferRetirements_.erase(it); }
      else ++it;
    }
  }
  void releaseReplacedProgramBuffer(std::shared_ptr<D3DProgramBuffer> replaced) {
    reapProgramBufferRetirements(false);
    if (!replaced) return;
    // Always on a worker: another owner (an output still draining it) may let go
    // first, and then the worker's release is the last one.
    auto done = std::make_shared<std::atomic<bool>>(false);
    programBufferRetirements_.push_back({std::thread([retired = std::move(replaced), done]() mutable {
      retired.reset();
      done->store(true, std::memory_order_release);
    }), done});
  }
  void retireGraphicsKeyTap(std::shared_ptr<D3DGraphicsKeyTap> tap) {
    if (!tap) return;
    reapGraphicsKeyRetirements(false);
    if (!tap->building()) { tap.reset(); return; }  // joins the reader thread (prompt, as before)
    auto done = std::make_shared<std::atomic<bool>>(false);
    graphicsKeyRetirements_.push_back({std::thread([retired = std::move(tap), done]() mutable {
      retired.reset();
      done->store(true, std::memory_order_release);
    }), done});
  }

  // keepTarget: the Studio key preview still draws into the key target.
  void releaseGraphicsKey(bool keepTarget = false) {
    std::shared_ptr<D3DGraphicsKeyTap> retired;
    { std::lock_guard<std::mutex> lock(graphicsKeyTapMutex_); retired = std::exchange(graphicsKeyTap_, nullptr); }
    retireGraphicsKeyTap(std::move(retired));  // outside the handoff mutex; a tap mid-build goes to a worker
    if (keepTarget) return;
    graphicsKeyTarget_ = {};
    graphicsKeyTargetView_ = {};
    graphicsKeyWidth_ = 0;
    graphicsKeyHeight_ = 0;
    graphicsKeyOutputTarget_ = {};
    graphicsKeyOutputTargetView_ = {};
    graphicsKeyOutputWidth_ = 0;
    graphicsKeyOutputHeight_ = 0;
  }

  // RENDER THREAD, after the Program pass. Draws the graphics-instance layers
  // of the SAME resolved plan into the transparent key target with the same
  // pipeline state the Program pass used (so the key is pixel-for-pixel what
  // Program keyed over its picture), then hands the target to the tap. No
  // admission/trace frame: the Program pass already recorded both for these
  // layers, and this pass must never add a second "draw-submitted" fact.
  // Returns true when the key target now holds this frame's key composite.
  bool renderGraphicsKeyPass(const CompositorRenderPlan& plan, const std::vector<ResolvedLayer>& layers) {
    // The tap (and its ring) exists FIRST, even if the GPU target below cannot
    // be built: the ring is armed now, so any failure turns into a stale,
    // transparent key after 250 ms instead of the receiver holding its last
    // graphic.
    std::shared_ptr<D3DGraphicsKeyTap> tap;
    { std::lock_guard<std::mutex> lock(graphicsKeyTapMutex_); tap = graphicsKeyTap_; }
    if (!tap) {
      tap = std::make_shared<D3DGraphicsKeyTap>();
      std::lock_guard<std::mutex> lock(graphicsKeyTapMutex_);
      graphicsKeyTap_ = tap;
    }
    // Key and fill are one raster: the key is published at the fill's size
    // (plan.graphicsKeyOutputWidth/Height; 0 = the canvas).
    const int keyWidth = plan.graphicsKeyOutputWidth > 0 && plan.graphicsKeyOutputHeight > 0
        ? plan.graphicsKeyOutputWidth : targetWidth_;
    const int keyHeight = plan.graphicsKeyOutputWidth > 0 && plan.graphicsKeyOutputHeight > 0
        ? plan.graphicsKeyOutputHeight : targetHeight_;
    const bool scaled = keyWidth != targetWidth_ || keyHeight != targetHeight_;
    if (!ensureGraphicsKeyTarget(targetWidth_, targetHeight_)) return false;      // backoff + log once
    if (scaled && !ensureGraphicsKeyOutputTarget(keyWidth, keyHeight)) return false;
    // #1720: the rig (a reader device among it) is built off the render thread; until it lands this pass
    // skips the key, never the Program tick. Backoff + log once as before.
    if (!tap->ensureOffThread(device_.get(), keyWidth, keyHeight)) return false;
    drawGraphicsKeyComposite(plan, layers);
    // Trial: the key is an output too (owner, 2026-12-20). The mark is drawn
    // premultiplied over the premultiplied key; the tap publishes it in
    // straight alpha like every other key pixel. A failure leaves the key clean.
    if (watermarkImage_) {
      keyMarkedThisFrame_ = watermarkStage_ &&
          watermarkStage_->drawOnto(context_.get(), graphicsKeyTargetView_.get(), targetWidth_, targetHeight_);
      keyMarkFailedThisFrame_ = !keyMarkedThisFrame_;
      if (keyMarkedThisFrame_) restoreAfterOutputWatermark();
    }
    if (scaled) {
      // The finished key (premultiplied) scaled once to the fill's size with the
      // full-frame linear sample the Program NV12 tap takes: same aspect, same
      // filter, same frame. The tap publishes it straight-alpha as before.
      if (!drawGraphicsKeyScaled(graphicsKeyOutputTargetView_.get(), keyWidth, keyHeight)) return false;
      tap->submit(context_.get(), graphicsKeyOutputTarget_.get(), frameNumber_);
      return true;
    }
    tap->submit(context_.get(), graphicsKeyTarget_.get(), frameNumber_);
    return true;
  }

  // The key at the fill's size, when that is not the canvas (render thread).
  ComPtrLite<ID3D11Texture2D> graphicsKeyOutputTarget_;
  ComPtrLite<ID3D11RenderTargetView> graphicsKeyOutputTargetView_;
  int graphicsKeyOutputWidth_ = 0;
  int graphicsKeyOutputHeight_ = 0;
  GraphicsKeyRetryLatch graphicsKeyOutputTargetLatch_;

  bool ensureGraphicsKeyOutputTarget(int width, int height) {
    if (graphicsKeyOutputTarget_ && graphicsKeyOutputWidth_ == width && graphicsKeyOutputHeight_ == height) return true;
    const auto now = D3DGraphicsKeyTap::steadyNowMs();
    if (!graphicsKeyOutputTargetLatch_.shouldAttempt(width, height, now)) return false;
    graphicsKeyOutputTarget_ = {};
    graphicsKeyOutputTargetView_ = {};
    graphicsKeyOutputWidth_ = width;
    graphicsKeyOutputHeight_ = height;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, graphicsKeyOutputTarget_.put())) ||
        FAILED(device_->CreateRenderTargetView(graphicsKeyOutputTarget_.get(), nullptr, graphicsKeyOutputTargetView_.put()))) {
      graphicsKeyOutputTarget_ = {};
      graphicsKeyOutputTargetView_ = {};
      if (graphicsKeyOutputTargetLatch_.noteFailure(width, height, now)) {
        ::corevideo::core::nativeLogf("[graphics-key] key output target creation failed (%dx%d); retrying every %llds\n",
            width, height, static_cast<long long>(GraphicsKeyRetryLatch::kRetryAfterMs / 1000));
      }
      return false;
    }
    graphicsKeyOutputTargetLatch_.noteSuccess();
    return true;
  }

  // RENDER THREAD. An SRV over the finished key composite (recreated with the target).
  bool ensureGraphicsKeySourceView() {
    if (keyPreviewSourceFrom_ == graphicsKeyTarget_.get() && keyPreviewSourceView_) return true;
    keyPreviewSourceView_ = {};
    keyPreviewSourceFrom_ = nullptr;
    if (!graphicsKeyTarget_ ||
        FAILED(device_->CreateShaderResourceView(graphicsKeyTarget_.get(), nullptr, keyPreviewSourceView_.put()))) return false;
    keyPreviewSourceFrom_ = graphicsKeyTarget_.get();
    return true;
  }

  // RENDER THREAD. One premultiplied pass-through draw scales the finished key
  // (whole frame, linear sampler) into `target`: overlay shader (sampled * alpha
  // 1), ONE/INV_SRC_ALPHA over the cleared target, so the premultiplied alpha is
  // kept. Shared by the NDI key at the fill's size and the Studio key preview.
  bool drawGraphicsKeyScaled(ID3D11RenderTargetView* target, int width, int height) {
    if (!ensureGraphicsKeySourceView()) return false;
    const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
    context_->ClearRenderTargetView(target, transparent);
    const int savedWidth = targetWidth_, savedHeight = targetHeight_;
    targetWidth_ = width;
    targetHeight_ = height;
    ID3D11RenderTargetView* targets[] = {target};
    context_->OMSetRenderTargets(1, targets, nullptr);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->RSSetState(rasterizerState_.get());
    setViewportFromRect({0.f, 0.f, 1.f, 1.f});
    ResolvedLayer full;
    full.plan.layerId = "graphics-key-scaled";
    const CompositorRenderPlan neutral;  // no grade on a pass-through scale
    const bool constants = writeLayerConstants(full, neutral, 0xffffffffu, 1.f, 1.f, 1.f, 0.f, 0.f);
    if (constants) {
      context_->OMSetBlendState(premultipliedBlendState_.get(), nullptr, 0xffffffffu);
      context_->PSSetShader(overlayPixelShader_.get(), nullptr, 0);
      ID3D11ShaderResourceView* views[] = {keyPreviewSourceView_.get()};
      ID3D11SamplerState* samplers[] = {samplerState_.get()};
      context_->PSSetShaderResources(0, 1, views);
      context_->PSSetSamplers(0, 1, samplers);
      context_->Draw(3, 0);
      ID3D11ShaderResourceView* nullViews[] = {nullptr};
      context_->PSSetShaderResources(0, 1, nullViews);
      context_->PSSetShader(pixelShader_.get(), nullptr, 0);
      context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    }
    targetWidth_ = savedWidth;
    targetHeight_ = savedHeight;
    ID3D11RenderTargetView* programTargets[] = {renderTargetView_.get()};
    context_->OMSetRenderTargets(1, programTargets, nullptr);
    return constants;
  }

  // RENDER THREAD. The key composite itself, shared by the NDI key and the
  // Studio key preview so the preview is exactly what the key carries
  // (graphics instances only, backdrops off, Fade to black applied once to the
  // finished key). The caller has ensured graphicsKeyTarget_.
  void drawGraphicsKeyComposite(const CompositorRenderPlan& plan, const std::vector<ResolvedLayer>& layers) {
    const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
    ID3D11RenderTargetView* targets[] = {graphicsKeyTargetView_.get()};
    context_->OMSetRenderTargets(1, targets, nullptr);
    context_->ClearRenderTargetView(graphicsKeyTargetView_.get(), transparent);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());
    backdropsEnabled_ = false;  // P9: no true backdrop exists in a key (drawBackdrops)
    const ResolvedLayer* blackout = nullptr;
    for (const auto& layer : layers) {
      if (layer.plan.programBlackout) blackout = &layer;
      if (!graphicsKeyLayerSelected(layer.plan)) continue;
      drawLayer(layer, plan);
    }
    // The key is Program-derived: Fade to black takes the graphics off it too.
    // The FINISHED key (premultiplied fill and alpha) is scaled once by
    // (1 - black): dst *= 1 - srcAlpha. Fading each graphic separately made
    // overlapping graphics key too opaque mid-fade. Fully black -> transparent.
    if (blackout && keyFadeBlendState_) {
      const float black = compositorLayerOpacity(blackout->plan);
      context_->OMSetBlendState(keyFadeBlendState_.get(), nullptr, 0xffffffffu);
      drawSolidQuad(*blackout, plan, {0.f, 0.f, 1.f, 1.f}, 0xff000000u, black);
      context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    }
    backdropsEnabled_ = true;
    // Leave the Program target bound again for whatever follows this tick.
    ID3D11RenderTargetView* programTargets[] = {renderTargetView_.get()};
    context_->OMSetRenderTargets(1, programTargets, nullptr);
  }

  // Studio key preview (docs/reference/ndi-graphics-key.md, "Studio key
  // preview"). The graphics are composited at Program resolution into the key
  // target (or the NDI key's composite of this same frame is reused), then
  // scaled once into the 480x270 preview target and exported through a
  // deferred D3DDecoupledExport. Drawing the graphics straight into 480x270
  // would ask the overlay raster cache for a second, preview-sized raster of
  // every graphic: new preparation work and budget beside Program's rasters.
  ComPtrLite<ID3D11Texture2D> keyPreviewTarget_;
  ComPtrLite<ID3D11RenderTargetView> keyPreviewTargetView_;
  ComPtrLite<ID3D11ShaderResourceView> keyPreviewSourceView_;  // SRV over graphicsKeyTarget_
  ID3D11Texture2D* keyPreviewSourceFrom_ = nullptr;             // detects key target recreation
  std::unique_ptr<D3DDecoupledExport> keyPreviewExport_;
  std::thread::id keyPreviewExportCaller_;
  uint64_t keyPreviewEpoch_ = 0;
  GraphicsKeyPreviewCadence keyPreviewCadence_;
  GraphicsKeyPreviewObservation keyPreviewObservation_;

  // ---- Trial output watermark (Task 7; docs/reference/output-watermark.md) ----
  // Written by setOutputWatermark (command thread); read here on the render thread.
  std::shared_ptr<const compositor::WatermarkImage> pendingWatermark_;  // std::atomic_load/store only
  std::atomic<uint64_t> watermarkRevision_{0};
  std::atomic<compositor::OutputWatermarkState> watermarkState_{compositor::OutputWatermarkState::Off};
  // Render thread only.
  uint64_t adoptedWatermarkRevision_ = 0;
  std::shared_ptr<const compositor::WatermarkImage> watermarkImage_;  // null = licensed / cleared
  std::unique_ptr<D3DOutputWatermark> watermarkStage_;                // null while unavailable
  compositor::OutputWatermarkState loggedWatermarkState_ = compositor::OutputWatermarkState::Off;
  bool keyMarkedThisFrame_ = false, keyMarkFailedThisFrame_ = false;
  const char* watermarkFrameFailure_ = nullptr;  // this frame's first failure, if any

  // RENDER THREAD, the start of every renderImmediate. Licensed (never set, or
  // cleared and adopted): one atomic load and return.
  void adoptOutputWatermark() {
    const auto revision = watermarkRevision_.load(std::memory_order_acquire);
    if (revision == adoptedWatermarkRevision_) return;
    adoptedWatermarkRevision_ = revision;
    watermarkStage_.reset();
    watermarkImage_ = std::atomic_load(&pendingWatermark_);
    if (!watermarkImage_) {
      noteOutputWatermark(compositor::OutputWatermarkState::Off, "cleared");
      return;
    }
    auto stage = std::make_unique<D3DOutputWatermark>();
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    if (device_ && stage->prepare(device_.get(), *watermarkImage_, error)) {
      watermarkStage_ = std::move(stage);
      ::corevideo::core::nativeLogf("[output-watermark] stage prepared %dx%d image cost_us=%lld\n",
          watermarkImage_->width, watermarkImage_->height, static_cast<long long>(
              std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count()));
      noteOutputWatermark(compositor::OutputWatermarkState::On, "prepared");
    } else {
      noteOutputWatermark(compositor::OutputWatermarkState::Unavailable,
                          error.empty() ? "stage could not be prepared" : error.c_str());
    }
  }

  // One state per transition; one log line per transition (never per frame).
  void noteOutputWatermark(compositor::OutputWatermarkState state, const char* reason) {
    // A clear that raced ahead of this frame wins: never report On after Off was asked for.
    if (state != compositor::OutputWatermarkState::Off &&
        watermarkRevision_.load(std::memory_order_acquire) != adoptedWatermarkRevision_) return;
    watermarkState_.store(state, std::memory_order_release);
    if (state == loggedWatermarkState_) return;
    loggedWatermarkState_ = state;
    outputWatermarkCountersForTest().stateTransitionsLogged.fetch_add(1, std::memory_order_relaxed);
    ::corevideo::core::nativeLogf("[output-watermark] state=%s reason=%s frame=%lld\n",
        std::string(compositor::outputWatermarkStateName(state)).c_str(), reason, static_cast<long long>(frameNumber_));
  }

  // RENDER THREAD, trial only. Marks a copy of Program when an output tap will
  // read it this frame; fails open (clean source, loud warning). The state is
  // settled once at the end of the frame (settleOutputWatermarkFrame).
  ID3D11Texture2D* applyOutputWatermark(ProgramFrame& frame, bool outputsRead) {
    watermarkFrameFailure_ = nullptr;
    if (!watermarkStage_) { failOutputWatermarkFrame(frame, "stage not prepared"); return renderTarget_.get(); }
    if (keyMarkFailedThisFrame_) failOutputWatermarkFrame(frame, "key mark failed");
    if (!outputsRead) return renderTarget_.get();
    auto* marked = watermarkStage_->apply(context_.get(), renderTarget_.get(), targetWidth_, targetHeight_);
    restoreAfterOutputWatermark();
    if (marked) return marked;
    failOutputWatermarkFrame(frame, "apply failed");
    return renderTarget_.get();
  }

  // The frame carries the warning once, on the frame render() returns (and so,
  // buffered, on the delivered copy made after it), whatever failed.
  void failOutputWatermarkFrame(ProgramFrame& frame, const char* reason) {
    if (!watermarkFrameFailure_) watermarkFrameFailure_ = reason;
    if (std::find(frame.warnings.begin(), frame.warnings.end(), compositor::kOutputWatermarkUnavailableWarning) ==
        frame.warnings.end())
      frame.warnings.push_back(compositor::kOutputWatermarkUnavailableWarning);
    frame.health = "degraded";
  }

  // Once per trial frame: Unavailable while any tap of this frame failed open
  // (it stays Unavailable, one log line, until a frame succeeds), else On.
  void settleOutputWatermarkFrame() {
    if (watermarkFrameFailure_) noteOutputWatermark(compositor::OutputWatermarkState::Unavailable, watermarkFrameFailure_);
    else noteOutputWatermark(compositor::OutputWatermarkState::On, "marking");
    watermarkFrameFailure_ = nullptr;
  }

  // Trial only: the output fallbacks' thumbnail (ProgramFrame::outputPreview),
  // the clean preview plus the CPU reference blend at the thumbnail's own size.
  // `preview` itself stays clean (Studio thumbnail, colour sample).
  void markOutputPreview(ProgramFrame& frame) {
    frame.outputPreview = {};
    if (markOutputThumbnail(frame, *watermarkImage_))
      outputWatermarkCountersForTest().cpuPreviewMarks.fetch_add(1, std::memory_order_relaxed);
  }

  // The stage drew with its own pipeline: put back what the Program pass bound.
  void restoreAfterOutputWatermark() {
    ID3D11RenderTargetView* programTargets[] = {renderTargetView_.get()};
    context_->OMSetRenderTargets(1, programTargets, nullptr);
    context_->OMSetBlendState(blendState_.get(), nullptr, 0xffffffffu);
    context_->RSSetState(rasterizerState_.get());
    context_->VSSetShader(vertexShader_.get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.get(), nullptr, 0);
    ID3D11SamplerState* samplers[] = {samplerState_.get()};
    context_->PSSetSamplers(0, 1, samplers);
    const D3D11_VIEWPORT viewport{0.f, 0.f, static_cast<float>(targetWidth_), static_cast<float>(targetHeight_), 0.f, 1.f};
    context_->RSSetViewports(1, &viewport);
  }

  bool ensureGraphicsKeyPreviewTarget() {
    if (keyPreviewTarget_) return true;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kGraphicsKeyPreviewWidth;
    desc.Height = kGraphicsKeyPreviewHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, keyPreviewTarget_.put())) ||
        FAILED(device_->CreateRenderTargetView(keyPreviewTarget_.get(), nullptr, keyPreviewTargetView_.put()))) {
      keyPreviewTarget_ = {};
      keyPreviewTargetView_ = {};
      return false;
    }
    ++keyPreviewObservation_.allocations;
    return true;
  }

  // Lease gone. Runs on the first tick without the plan flag (and again on a
  // later tick only if the exporter could not be handed to retirement yet).
  void releaseGraphicsKeyPreview() {
    keyPreviewTarget_ = {};
    keyPreviewTargetView_ = {};
    keyPreviewSourceView_ = {};
    keyPreviewSourceFrom_ = nullptr;
    keyPreviewCadence_.reset();
    // Never destroy the exporter here: that joins its worker on this thread.
    // Bounded retirement owns the join; if it is full, retry next tick.
    if (keyPreviewExport_) (void)retireExporter(keyPreviewExport_);
  }

  void renderGraphicsKeyPreview(const CompositorRenderPlan& plan, const std::vector<ResolvedLayer>& layers,
                                bool keyComposited) {
    const bool graphicsOnProgram = std::any_of(layers.begin(), layers.end(),
        [](const ResolvedLayer& layer) { return graphicsKeyLayerSelected(layer.plan); });
    const auto action = keyPreviewCadence_.next(graphicsOnProgram);
    if (action == GraphicsKeyPreviewCadence::Action::Skip) return;
    if (!ensureGraphicsKeyPreviewTarget()) return;
    const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
    context_->ClearRenderTargetView(keyPreviewTargetView_.get(), transparent);
    if (action == GraphicsKeyPreviewCadence::Action::Draw) {
      if (!keyComposited) {
        if (!ensureGraphicsKeyTarget(targetWidth_, targetHeight_)) return;  // backoff + log once
        drawGraphicsKeyComposite(plan, layers);
      }
      // The finished key scaled once into the preview (premultiplied alpha kept).
      if (!drawGraphicsKeyScaled(keyPreviewTargetView_.get(), kGraphicsKeyPreviewWidth, kGraphicsKeyPreviewHeight)) return;
      ++keyPreviewObservation_.draws;
    } else {
      ++keyPreviewObservation_.clears;
    }
    // #724: creating the exporter creates a D3D device; Deferred does that on
    // the exporter's own thread. Until ready() the pass draws but exports
    // nothing, and the cadence repeats a pending transparent frame.
    if (!keyPreviewExport_) {
      keyPreviewExport_ = std::make_unique<D3DDecoupledExport>(device_.get(), kGraphicsKeyPreviewWidth,
          kGraphicsKeyPreviewHeight, "graphics-key-preview", D3DDecoupledExport::Creation::Deferred);
      keyPreviewExportCaller_ = std::this_thread::get_id();
      ++keyPreviewEpoch_;
    }
    if (!keyPreviewExport_->valid()) { (void)retireExporter(keyPreviewExport_); return; }
    if (!keyPreviewExport_->ready()) return;
    keyPreviewExport_->submit(context_.get(), keyPreviewTarget_.get(), frameNumber_);
    keyPreviewCadence_.exported(action == GraphicsKeyPreviewCadence::Action::Clear);
    ++keyPreviewObservation_.exports;
  }
  ComPtrLite<ID3D11Texture2D> layerTexture_;
  ComPtrLite<ID3D11ShaderResourceView> layerTextureView_;
  // I420 plane textures (R8_UNORM) shared by the program-composite draw and the
  // per-participant export convert; recreated when the source dimensions change.
  ComPtrLite<ID3D11Texture2D> yTexture_;
  ComPtrLite<ID3D11ShaderResourceView> yTextureView_;
  ComPtrLite<ID3D11Texture2D> uTexture_;
  ComPtrLite<ID3D11ShaderResourceView> uTextureView_;
  ComPtrLite<ID3D11Texture2D> vTexture_;
  ComPtrLite<ID3D11ShaderResourceView> vTextureView_;
  int yuvTextureWidth_ = 0;
  int yuvTextureHeight_ = 0;
  // DirectWrite/D2D overlay-texture raster (factories + content-signature
  // texture cache). Owns its own state; runs only on the render thread, driven
  // by drawOverlayLayer. Extracted move-only into CompositorOverlayRaster.
  CompositorOverlayRaster overlayRaster_;
  D3D11BackdropBlur backdropBlur_;
  bool backdropFailedThisFrame_ = false;
  bool fitBlurFailedThisFrame_ = false;  // #1383, reported like backdropFailedThisFrame_
  bool focusFailedThisFrame_ = false;    // #1420, reported like backdropFailedThisFrame_
  bool backdropsEnabled_ = true;  // false only inside renderGraphicsKeyPass
  // #1073: per-layer last ready raster for overlays flagged holdLastRaster
  // (Tiles name lines), keyed by the resolved layer id so the program,
  // preview and multiview-cell copies of one name retain independently.
  compositor::OverlayRasterRetention<ID3D11ShaderResourceView> retainedOverlayRasters_;
  int layerTextureWidth_ = 0;
  int layerTextureHeight_ = 0;
  HANDLE sharedHandle_ = nullptr;
  int sharedWidth_ = 0;
  int sharedHeight_ = 0;
  int multiviewWidth_ = 0;
  int multiviewHeight_ = 0;
  int previewWidth_ = 0;
  int previewHeight_ = 0;
  int targetWidth_ = 0;
  int targetHeight_ = 0;
  int64_t frameNumber_ = 0;
  std::atomic<int> encoderExportDivisor_{1};  // #597 Lever A; 1 = export every frame
  int64_t lastSubmittedEncoderFrameNumber_ = -1;  // render thread only; -1 = nothing yet
  // #597 Task 6: frames actually held back by the divisor above. Written only
  // on the render thread (exportEncoderSharedTexture), read from any thread via
  // encoderExportShedFrames() - a relaxed atomic, the same discipline as
  // encoderExportDivisor_. Saturates rather than wraps; a snapshot must never
  // see it go down.
  std::atomic<std::int64_t> encoderExportShedFrames_{0};
  static constexpr std::int64_t kEncoderExportShedFramesCeiling = INT64_C(1) << 62;
  // #597 Task 6 fix round 1, finding 9: this tick's own `renderPlan.fullProgramReadback`,
  // written every render() call (never just while streaming) so it reads false
  // promptly once a stream stops - see the write site and encoderExporting().
  std::atomic<bool> encoderExporting_{false};
  std::atomic<int> requestedProgramFrames_{0};    // the operator's 2 or 3 (0 = not buffered)
  std::atomic<int> servingProgramFrames_{0};      // the serving buffer's depth (#1640), 0 = none
  std::atomic<int> targetProgramWidth_{0};        // the canvas last asked for
  std::atomic<int> targetProgramHeight_{0};
  int64_t programProductionSlot_ = -1, programProductionAnchorNs_ = 0;
  struct PendingComposition {
    PreparedProgramComposition inputs;
    std::shared_ptr<D3DProgramBuffer> buffer;
    D3DProgramBuffer::CompositionReservation reservation;
  };
  std::optional<PendingComposition> pendingComposition_;
  std::optional<std::pair<std::shared_ptr<D3DProgramBuffer>, D3DProgramBuffer::CompositionReservation>> activeComposition_;
  int64_t compositionInputSequence_ = 0;
  bool sourceBudgetEnabled_ = false;
  mutable std::mutex programBufferMutex_;
  std::shared_ptr<D3DProgramBuffer> programBuffer_;
  // #1612 live resize: the buffers canvas changes replaced, oldest first, drained
  // by the outputs before programBuffer_ (programBufferMutex_).
  std::deque<std::shared_ptr<D3DProgramBuffer>> retiringProgramBuffers_;
  // #1674: final counters of buffers this compositor no longer reads (under programBufferMutex_).
  uint64_t retiredHeldDeliveries_ = 0, retiredDelivered_ = 0;
  // QA only (#1674): COREVIDEO_QA_SWITCH_STALL_MS, 0 = off. Bounded to 500 ms.
  // Ungated like its sibling QA hooks (COREVIDEO_QA_RECORDING_STALL_MS), but
  // never silent: a stray variable on a user's machine is logged at startup.
  int qaSwitchStallMs_ = [] {
    const char* value = std::getenv("COREVIDEO_QA_SWITCH_STALL_MS");
    const int ms = value ? std::atoi(value) : 0;
    const int bounded = ms > 0 ? (std::min)(ms, 500) : 0;
    if (bounded > 0)
      ::corevideo::core::nativeLogf("[qa] COREVIDEO_QA_SWITCH_STALL_MS=%d: the render thread stalls %d ms at every live canvas change\n",
          bounded, bounded);
    return bounded;
  }();
  void retireCounters(const D3DProgramBuffer& buffer) {
    const auto d = buffer.diagnostics();
    retiredHeldDeliveries_ += d.heldDeliveries;
    retiredDelivered_ += d.delivered;
  }
  struct PendingResize {
    int width = 0, height = 0;
    uint64_t generation = 0;
    std::chrono::steady_clock::time_point startedAt{};
    std::shared_ptr<D3DProgramBuffer> buffer;
    std::atomic<bool> done{false};
    std::thread worker;
  };
  std::shared_ptr<PendingResize> pendingResize_;                  // render thread only
  std::vector<std::shared_ptr<PendingResize>> abandonedResizes_;  // render thread only
  std::atomic<uint64_t> retiringFramesTaken_{0};
  uint64_t liveResizes_ = 0;
  std::atomic<uint64_t> liveResizesPublished_{0};
  std::atomic<bool> resizeBuildingPublished_{false};
  void waitForResizeWorkers() {
    // Detached builders own only their PendingResize; wait (bounded) so none
    // outlives the device they create resources on.
    if (pendingResize_) abandonedResizes_.push_back(std::move(pendingResize_));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (auto& r : abandonedResizes_)
      while (!r->done.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    for (auto& r : abandonedResizes_) if (r->buffer) r->buffer->stop();
    abandonedResizes_.clear();
  }
  std::optional<ProgramBufferDiagnostics> programBufferFailure_;
  std::chrono::steady_clock::time_point nextProgramBufferAttempt_{};  // compositor owner only
  const bool profileGpuSubmission_ = GpuSubmissionCpuScope::requested();
  uint64_t programBufferGeneration_ = 0;
  D3DProgramDisplayReader programDisplayReader_;
  D3DDeadlineWait sourceReadinessWait_;
  uint64_t programCaptureHolds_ = 0;                          // #1669, render thread only
  std::chrono::steady_clock::time_point lastCaptureHoldLog_{};
  int64_t monitorProgramTargetNs_ = 0, monitorProgramDeadlineNs_ = 0;
  const MonitorRenderRequest* monitorRequest_ = nullptr;
  ID3D11ShaderResourceView* monitorDeliveredView_ = nullptr; // Reader-owned, this owner thread only.
  std::map<int64_t, ProgramDisplayObservation> programDisplayHistory_;
  enum ProfileStage { ParticipantAcquire, ParticipantConvert, ParticipantCopy, ParticipantRelease, ParticipantTotal,
                      MvUpload, MvDraw, MvShare, MvTotal, ProfileStageCount };
  // Read dynamically so Health can enable/disable the profiler without a core
  // restart. This defaults false in BoundedAsyncLog.
  bool stageProfileEnabled() const { return true; }
  bool profileMvActive_ = false;
  std::array<long long, ProfileStageCount> stageProfileNs_{};
  std::uint64_t stageProfileParticipantCalls_ = 0, stageProfileMvCalls_ = 0;
  std::uint64_t stageProfileAcquireBusy_ = 0, stageProfileUploadFailures_ = 0;
  long long stageProfileParticipantMaxNs_ = 0, stageProfileMvMaxNs_ = 0;
  std::chrono::steady_clock::time_point stageProfileLastLog_{};
  void logStageProfile() {
    const auto now = std::chrono::steady_clock::now();
    if (stageProfileLastLog_.time_since_epoch().count() == 0) { stageProfileLastLog_ = now; return; }
    if (now - stageProfileLastLog_ < std::chrono::seconds(2)) return;
    const double seconds = std::chrono::duration<double>(now - stageProfileLastLog_).count();
    const auto avg = [&](ProfileStage stage, std::uint64_t calls) {
      return calls ? static_cast<double>(stageProfileNs_[stage]) / (1e6 * calls) : 0.0;
    };
    if (::corevideo::core::nativeVerboseLoggingEnabled() || stageProfileParticipantMaxNs_ >= 8'000'000 || stageProfileMvMaxNs_ >= 8'000'000)
    ::corevideo::core::nativeLogf(
        "[d3d-stage-cpu] window_s=%.3f participant_calls=%llu participant_avg_ms=%.3f participant_max_ms=%.3f "
        "participant_acquire_avg_ms=%.3f participant_upload_convert_avg_ms=%.3f participant_bgra_copy_avg_ms=%.3f "
        "participant_release_avg_ms=%.3f participant_acquire_busy=%llu participant_upload_failures=%llu mv_calls=%llu mv_avg_ms=%.3f mv_max_ms=%.3f "
        "mv_upload_avg_ms=%.3f mv_draw_excluding_upload_avg_ms=%.3f mv_share_avg_ms=%.3f gpu_completion_measured=0\n",
        seconds, static_cast<unsigned long long>(stageProfileParticipantCalls_),
        avg(ParticipantTotal, stageProfileParticipantCalls_), stageProfileParticipantMaxNs_ / 1e6,
        avg(ParticipantAcquire, stageProfileParticipantCalls_), avg(ParticipantConvert, stageProfileParticipantCalls_),
        avg(ParticipantCopy, stageProfileParticipantCalls_), avg(ParticipantRelease, stageProfileParticipantCalls_), static_cast<unsigned long long>(stageProfileAcquireBusy_),
        static_cast<unsigned long long>(stageProfileUploadFailures_), static_cast<unsigned long long>(stageProfileMvCalls_),
        avg(MvTotal, stageProfileMvCalls_), stageProfileMvMaxNs_ / 1e6,
        avg(MvUpload, stageProfileMvCalls_), avg(MvDraw, stageProfileMvCalls_), avg(MvShare, stageProfileMvCalls_));
    stageProfileNs_.fill(0);
    stageProfileParticipantCalls_ = stageProfileMvCalls_ = 0;
    stageProfileAcquireBusy_ = stageProfileUploadFailures_ = 0;
    stageProfileParticipantMaxNs_ = stageProfileMvMaxNs_ = 0;
    stageProfileLastLog_ = now;
  }
  std::chrono::steady_clock::time_point lastSlowProgramLog_{};
  std::chrono::steady_clock::time_point lastSlowUploadLog_{};
  uint64_t slowProgramFrames_ = 0;
  long long worstSlowProgramUs_ = 0;
  bool pipelineReady_ = false;
  std::string monitorSelectionSource_, monitorRequestedMode_;
  std::string initError_;
};

}  // namespace

namespace {

// #1660: which adapter D3D_DRIVER_TYPE_HARDWARE handed the Program device. On a
// machine with no GPU driver (a hosted CI runner, a bare VM) it is WARP, the
// "Microsoft Basic Render Driver" (vendor 0x1414, device 0x8C).
RendererAdapter describeRendererAdapter(ID3D11Device* device) {
  RendererAdapter out;
  ComPtrLite<IDXGIDevice> dxgiDevice;
  ComPtrLite<IDXGIAdapter> adapter;
  ComPtrLite<IDXGIAdapter1> adapter1;
  if (!device || FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgiDevice.put()))) ||
      FAILED(dxgiDevice->GetAdapter(adapter.put())) ||
      FAILED(adapter->QueryInterface(__uuidof(IDXGIAdapter1), reinterpret_cast<void**>(adapter1.put())))) {
    return out;
  }
  DXGI_ADAPTER_DESC1 desc{};
  if (FAILED(adapter1->GetDesc1(&desc))) return out;
  const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
  if (bytes > 1) {
    out.name.resize(static_cast<size_t>(bytes - 1));
    ::WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, out.name.data(), bytes, nullptr, nullptr);
  }
  out.software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || (desc.VendorId == 0x1414 && desc.DeviceId == 0x8C);
  return out;
}

}  // namespace

std::unique_ptr<ICompositor> createD3D11Compositor(bool prepareCpuSources) {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL selectedFeatureLevel = D3D_FEATURE_LEVEL_11_0;
  constexpr D3D_FEATURE_LEVEL featureLevels[] = {
      D3D_FEATURE_LEVEL_11_1,
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
  };

  const HRESULT result = D3D11CreateDevice(
      nullptr,
      D3D_DRIVER_TYPE_HARDWARE,
      nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      featureLevels,
      static_cast<UINT>(std::size(featureLevels)),
      D3D11_SDK_VERSION,
      device.put(),
      &selectedFeatureLevel,
      context.put());

  if (FAILED(result) || !device || !context) {
    return nullptr;
  }

  const auto adapter = describeRendererAdapter(device.get());
  const char* isolate = std::getenv("COREVIDEO_ISOLATE_MONITORS");
  const bool isolated = isolate ? std::string(isolate) == "1" : cpuPreparationEnabled(prepareCpuSources);
  auto compositor = std::make_unique<D3D11Compositor>(std::move(device), std::move(context),
      isolated, false, false,
      isolate ? "override" : "default",
      !isolate ? (isolated ? "isolated" : "inline") :
          (std::string(isolate) == "0" ? "inline" :
          (std::string(isolate) == "1" ? "isolated" : "invalid")), prepareCpuSources);
  compositor->setRendererAdapter(adapter);
  return compositor;
}

MonitorBackendForTest createD3D11MonitorBackendForTest(std::shared_ptr<MultiviewEncodeTapSet> encodeTaps) {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
    throw std::runtime_error("monitor device unavailable");
  auto backend = std::make_unique<D3D11Compositor>(std::move(device), std::move(context), false, true, true,
                                                   "constructor", std::string{}, false, std::move(encodeTaps));
  auto* raw = backend.get();
  return MonitorBackendForTest{std::move(backend), [raw] { return raw->adoptEncodeTaps(); }};
}

void failMonitorBackendsAfterClaimForTest(int count) { gMonitorBackendFaultsForTest.store(count); }

std::unique_ptr<ICompositor> createD3D11WarpCompositorForTest() {
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
    return nullptr;
  return std::make_unique<D3D11Compositor>(std::move(device), std::move(context), false, false, false,
                                           "constructor", "inline", false);
}

}  // namespace corevideo::modules

#else

namespace corevideo::modules {

std::unique_ptr<ICompositor> createD3D11Compositor(bool) {
  return nullptr;
}

}  // namespace corevideo::modules

#endif
