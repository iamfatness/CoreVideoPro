#pragma once

#include "core/FrameAllocation.h"
#include "core/BoundedAsyncLog.h"
#include "core/DeliveryTrace.h"
#include "core/ScopedVideoScheduling.h"
#include "core/SystemMemoryPolicy.h"

// Windows-only implementation, included by the D3D adapter after the SDK headers.
#include "compositor/ComPtrLite.h"
#include "compositor/CompositorShaders.h"
#include "compositor/CompositorFaultInjection.h"
#include "modules/Interfaces.h"
#include "modules/D3DProgramDisplaySnapshots.h"
#include "modules/D3DOutputWatermark.h"
#include "modules/ProgramPreparationTiming.h"
#include "modules/ProgramSourceAdmission.h"  // kProgramHeldExpiryTicks
#include "core/ProgramPlayoutTimeline.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <functional>
#include <algorithm>
#include <string>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>
#include <limits>
#include <optional>

namespace corevideo::modules {

// Producer and preparation hand off the input with keys 0/1. Preparation
// makes an immutable snapshot and proves GPU completion. Delivery uses no D3D
// calls; two bounded optional readers retain the snapshot until their GPU reads
// complete. No worker calls into the render immediate context.
class D3DProgramBuffer {
  friend struct D3DProgramBufferTestAccess;
 public:
  D3DProgramBuffer(ID3D11Device* producer, int width, int height, int depth, uint64_t generation,
      std::function<void(const ProgramFrame&)> delivered)
      : width_(width), height_(height), depth_(depth == 2 ? 2 : 3), deliveredCallback_(std::move(delivered)) {
    static std::atomic<uint64_t> nextTraceEpoch{0};
    traceEpoch_ = ++nextTraceEpoch;
    diagnostics_.requestedFrames = depth_;
    diagnostics_.lateNv12Measured = true;  // #1655
    diagnostics_.generation = generation;
    diagnostics_.capacity = depth_ + 3;
    try {
      if (!initialize(producer)) return;
    } catch (const std::bad_alloc&) {
      initializationStep("cpu-bookkeeping", E_OUTOFMEMORY);
      return;
    }
    diagnostics_.activeFrames = depth_;
    diagnostics_.status = "priming";
    // Auto-reset. Delivery waits on this together with a high-resolution timer
    // because condition_variable::wait_until is quantized to milliseconds and
    // was starting publication after the frame deadline.
    wakeEvent_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    prepareTimer_ = ::CreateWaitableTimerExW(nullptr, nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    try {
      prepareThread_ = std::thread([this] { try { prepareLoop(); } catch (...) { fail("prepare-worker"); } });
      shellThread_ = std::thread([this] { exportLoop(shellBranch_, true); });
      multiviewThread_ = std::thread([this] { exportLoop(multiviewBranch_, false); });
      deliveryThread_ = std::thread([this] { try { deliveryLoop(); } catch (...) { fail("delivery-worker"); } });
    } catch (...) {
      fail("start-workers", ProgramBufferInitializationFailure::Failed);
      if (prepareThread_.joinable()) prepareThread_.join();
      if (shellThread_.joinable()) shellThread_.join();
      if (multiviewThread_.joinable()) multiviewThread_.join();
      initialized_ = false;
    }
  }
  ~D3DProgramBuffer() {
    stop();
    if (wakeEvent_) ::CloseHandle(wakeEvent_);
    if (prepareTimer_) ::CloseHandle(prepareTimer_);
  }
  // Explicit owner teardown, never an inference from starvation. Join before
  // other compositor owners retire, but retain textures/leases until destruction.
  // Called by the owning thread, not from a buffer worker or delivery callback.
  void stop() {
    std::call_once(stopOnce_, [this] {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        if (diagnostics_.status != "failed") diagnostics_.status = "stopping";
      }
      notifyChanged();
      if (prepareThread_.joinable()) prepareThread_.join();
      if (deliveryThread_.joinable()) deliveryThread_.join();
      if (shellThread_.joinable()) shellThread_.join();
      if (multiviewThread_.joinable()) multiviewThread_.join();
      std::lock_guard<std::mutex> lock(mutex_);
      diagnostics_.activeFrames = 0;
      if (diagnostics_.status != "failed") diagnostics_.status = "stopped";
    });
  }
  // Validity describes startup. Runtime worker faults keep their existing
  // terminal status and device recovery paths; they do not re-enter allocation.
  bool valid() const { return initialized_; }
  bool dimensions(int width, int height, int depth) const {
    return width == width_ && height == height_ && depth == depth_;
  }
  int width() const { return width_; }
  int height() const { return height_; }
  int depth() const { return depth_; }
  // #1612 live resize: does this (retiring) buffer still hold a frame an output
  // has not taken - submitted, preparing, ready or delivered? Outputs drain a
  // retiring buffer before reading its replacement, so a canvas change never
  // drops the frames already in flight.
  // #1612/#1674: a live resize replaced this buffer. It still delivers the
  // frames it holds, and repeats only its own reserved slots it misses (never
  // a slot after its last one, which belongs to its replacement), so it drains.
  // Its boundary is fixed here: every slot it produced or already delivered (a
  // repeat before retirement included) stays its own; it delivers nothing later.
  void beginRetiring() {
    std::lock_guard<std::mutex> lock(mutex_);
    retiring_ = true;
    // A replacement retired before its own first picture (a second live change
    // while it is still at its seam) still owns its predecessor's slots' far
    // side: its boundary is never below its predecessor's.
    ownedThroughSlot_ = (std::max)({lastProducedSlot_, lastDeliveredSlot_, predecessorLastSlot_});
  }
  // #1674: the buffer this one replaced at a live resize. Every slot has one
  // owner: the predecessor owns its slots up to its last produced one (final:
  // the compositor reserves only in this buffer from now on) and repeats its
  // own misses while it drains; this buffer owns every later slot. Until this
  // buffer publishes a picture of its own, its repeats copy the predecessor's
  // latest delivered picture, starting right after the predecessor's last slot
  // (the seam), so the outputs see neither a hole nor a slot twice.
  void setPredecessor(std::weak_ptr<D3DProgramBuffer> predecessor) {
    int64_t boundary = -1;
    if (auto locked = predecessor.lock()) boundary = locked->ownedThroughSlot();  // before taking ours
    std::lock_guard<std::mutex> lock(mutex_);
    predecessor_ = std::move(predecessor);
    predecessorLastSlot_ = (std::max)(predecessorLastSlot_, boundary);
  }
  // A synchronous rebuild destroys the old buffer first, so it hands over that
  // buffer's last delivered picture instead of a live predecessor (and the
  // compositor hands a drained, released predecessor's last picture the same way).
  void setPredecessorFrame(std::shared_ptr<const ProgramFrame> frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (frame) predecessorLastSlot_ = (std::max)(predecessorLastSlot_, frame->productionSlot);
    predecessorFrame_ = std::move(frame);
  }
  int64_t lastProducedSlot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastProducedSlot_;
  }
  // #1685: the last slot this buffer owns: fixed at retirement, else every slot
  // it has produced or delivered so far.
  int64_t ownedThroughSlot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return retiring_ ? ownedThroughSlot_ : (std::max)({lastProducedSlot_, lastDeliveredSlot_, predecessorLastSlot_});
  }
  std::shared_ptr<const ProgramFrame> lastPublishedFrame() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastPublished_;
  }
  // #1686 review: the picture a successor's repeats copy: the last one this
  // buffer delivered or was seeded with, else (a buffer retired before it ran)
  // its own predecessor's, down the chain. One buffer's lock at a time, always
  // newer to older, so a chain of live resizes cannot deadlock.
  std::shared_ptr<const ProgramFrame> latestPicture() const {
    std::shared_ptr<D3DProgramBuffer> predecessor;
    std::shared_ptr<const ProgramFrame> handed;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (lastPublished_) return lastPublished_;
      predecessor = predecessor_.lock();
      handed = predecessorFrame_;
    }
    if (predecessor)
      if (auto picture = predecessor->latestPicture()) return picture;
    return handed;
  }
  bool holdsUntakenFrames() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!delivered_.empty() || !delivery_.empty() || !submitted_.empty()) return true;
    // #1685: a retiring buffer still owes the outputs its own slots up to its
    // boundary (one whose composition was cancelled is repeated at its
    // deadline), so it is not drained until that deadline has passed.
    return retiring_ && !stopped_ && lastDeliveredSlot_ < ownedThroughSlot_ && timeline_ &&
           now100ns() * 100 < timeline_->deadlineNs(ownedThroughSlot_ + 2);
  }
  struct CompositionReservation { size_t index = 0; uint64_t revision = 0; };
  std::optional<CompositionReservation> reserveComposition(ProgramFrame frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_ || !initialized_ || frame.productionSlot < 0 || frame.productionAnchorNs <= 0) return {};
    if (!timeline_) {
      timeline_ = std::make_unique<core::ProgramPlayoutTimeline>(depth_, frame.productionAnchorNs, frame.productionSlot);
      firstFrameNumber_ = frame.frameNumber;
    }
    if (timeline_->isExpired(frame.productionSlot) || frame.productionSlot <= lastProducedSlot_) { ++diagnostics_.overflows; return {}; }
    // One pre-composition job consumes a real existing pool credit. No new
    // pixel storage, queue capacity, presentation delay or timeline is added.
    for (const auto& slot : slots_) if (slot->state == State::AwaitingSources) { ++diagnostics_.overflows; return {}; }
    for (size_t index = 0; index < slots_.size(); ++index) {
      auto& slot = *slots_[index];
      if (slot.state != State::Free || slot.lateBusy) continue;  // #1666 review: pinned
      slot.state = State::AwaitingSources; slot.reservation = ++nextCompositionReservation_;
      slot.compositionCopyStarted = false;
      slot.productionSlot = frame.productionSlot; slot.frame = std::move(frame);
      lastProducedSlot_ = slot.productionSlot; delivery_.push_back(&slot);
      diagnostics_.occupancy = static_cast<int>(delivery_.size());
      notifyChanged();
      return CompositionReservation{index, slot.reservation};
    }
    ++diagnostics_.overflows; return {};
  }
  bool claimComposition(const CompositionReservation& reservation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_ || reservation.index >= slots_.size()) return false;
    auto& slot = *slots_[reservation.index];
    if (slot.reservation != reservation.revision || slot.state != State::AwaitingSources ||
        timeline_->isExpired(slot.productionSlot) || now100ns() * 100 >= timeline_->deadlineNs(slot.productionSlot)) return false;
    slot.state = State::Writing; return true;
  }
  void cancelComposition(const CompositionReservation& reservation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (reservation.index >= slots_.size()) return;
    auto* slot = slots_[reservation.index].get();
    if (slot->reservation != reservation.revision ||
        (slot->state != State::AwaitingSources && !(slot->state == State::Writing && !slot->compositionCopyStarted))) return;
    delivery_.erase(std::remove(delivery_.begin(), delivery_.end(), slot), delivery_.end());
    slot->state = State::Free; diagnostics_.occupancy = static_cast<int>(delivery_.size());
    notifyChanged();
  }
  // displayTexture is what the display, the multiview and the shell read.
  // outputTexture is what the slot NV12 (every output tap) reads. When they are
  // the same texture (licensed) the slot behaves exactly as before: one copy,
  // one texture. A distinct outputTexture (the trial watermark stage's copy)
  // is copied into the slot's own output texture, allocated on the first such
  // frame, and only when this frame produces NV12. Returns false when that
  // output copy could not be carried: the NV12 then reads the clean display
  // copy and the frame carries output-watermark-unavailable (fail open).
  // programSizeNv12 (#1521): also convert this frame to NV12 at sizeWidth x sizeHeight
  // into ProgramFrame::programSizeNv12* (a recording that is not 1080p). #1612: that is
  // the RECORDING's size, scaled from this buffer's Program size up or down, so a
  // recording keeps its own size whatever the canvas is; 0 x 0 = the buffer's size.
  // Its textures are allocated on the preparation device the first time it is asked
  // for, and again when the requested size changes.
  bool submit(ID3D11DeviceContext* producer, ID3D11Texture2D* displayTexture, ID3D11Texture2D* outputTexture,
      ProgramFrame frame, bool nv12, const CompositionReservation* reserved = nullptr, bool programSizeNv12 = false,
      int sizeWidth = 0, int sizeHeight = 0) {
    const bool carryOutput = nv12 && outputTexture && outputTexture != displayTexture;
    // A frame this buffer does not take (overflow, refusal) is not a success:
    // once the output copy is latched unavailable, every trial frame fails open.
    const bool untakenResult = !(carryOutput && outputCopyUnavailable_);
    Slot* slot = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopped_ || !initialized_) return untakenResult;
      if (reserved) {
        if (reserved->index >= slots_.size()) return untakenResult;
        slot = slots_[reserved->index].get();
        if (slot->reservation != reserved->revision || slot->state != State::Writing ||
            slot->productionSlot != frame.productionSlot) {
          core::nativeLogf("[program-composition-refused] reservation=%llu actual=%llu state=%d slot=%lld frame_slot=%lld\n",
              static_cast<unsigned long long>(reserved->revision), static_cast<unsigned long long>(slot->reservation),
              static_cast<int>(slot->state), static_cast<long long>(slot->productionSlot), static_cast<long long>(frame.productionSlot));
          return untakenResult;
        }
      } else {
      if (!timeline_) {
        timeline_ = std::make_unique<core::ProgramPlayoutTimeline>(depth_,
            frame.productionAnchorNs > 0 ? frame.productionAnchorNs : frame.producedAt100ns * 100,
            frame.productionSlot >= 0 ? frame.productionSlot : 0);
        firstFrameNumber_ = frame.frameNumber;
      }
      const auto productionSlot = frame.productionSlot >= 0 ? frame.productionSlot : frame.frameNumber - firstFrameNumber_;
      if (timeline_->isExpired(productionSlot) || productionSlot <= lastProducedSlot_) { ++diagnostics_.overflows; return untakenResult; }
      for (auto& candidate : slots_) if (candidate->state == State::Free && !candidate->lateBusy) {
        slot = candidate.get(); slot->state = State::Writing; slot->productionSlot = productionSlot; break;
      }
      if (!slot) { ++diagnostics_.overflows; return untakenResult; }
      lastProducedSlot_ = productionSlot;
      }
    }
    if (slot->producerMutex->AcquireSync(0, 0) != S_OK) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (reserved && (slot->reservation != reserved->revision || slot->state != State::Writing)) return untakenResult;
      if (reserved) delivery_.erase(std::remove(delivery_.begin(), delivery_.end(), slot), delivery_.end());
      slot->state = State::Free; ++diagnostics_.gpuNotReady;
      diagnostics_.occupancy = static_cast<int>(delivery_.size()); return untakenResult;
    }
    // The slot is Writing: this producer thread owns its output fields.
    const bool carried = carryOutput && ensureSlotOutput(producer, *slot) &&
        slot->outputProducerMutex->AcquireSync(0, 0) == S_OK;
    if (reserved) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (slot->reservation != reserved->revision || slot->state != State::Writing) {
        if (carried) slot->outputProducerMutex->ReleaseSync(0);
        slot->producerMutex->ReleaseSync(0); return !carryOutput || carried;
      }
      slot->compositionCopyStarted = true;
    }
    producer->CopyResource(slot->producerTexture.get(), displayTexture);
    if (carried) {
      producer->CopyResource(slot->outputProducerTexture.get(), outputTexture);
      slot->outputProducerMutex->ReleaseSync(1);
    }
    slot->producerMutex->ReleaseSync(1);
    if (carryOutput && !carried) {
      if (std::find(frame.warnings.begin(), frame.warnings.end(), compositor::kOutputWatermarkUnavailableWarning) ==
          frame.warnings.end())
        frame.warnings.push_back(compositor::kOutputWatermarkUnavailableWarning);
      frame.health = "degraded";
    }
    // The producer's existing end-of-pass Flush submits this copy. No new
    // blocking flush or readback is introduced on the producer here.
    {
      std::lock_guard<std::mutex> lock(mutex_);
      trace(frame, core::DeliveryStage::ProgramSubmitted);
      slot->frame = std::move(frame);
      slot->needsNv12 = nv12;
      const int tapWidth = sizeWidth > 0 && sizeHeight > 0 ? sizeWidth : width_;
      const int tapHeight = sizeWidth > 0 && sizeHeight > 0 ? sizeHeight : height_;
      slot->needsSizeNv12 = programSizeNv12 && tapWidth % 2 == 0 && tapHeight % 2 == 0;
      slot->sizeNv12Width = tapWidth;
      slot->sizeNv12Height = tapHeight;
      slot->nv12Staged = slot->sizeNv12Staged = false;
      slot->lateNv12 = slot->lateSizeNv12 = false;
      // #1655: an output armed now also needs the frames already in flight. They
      // were composed before the arm but are delivered after it, inside the take
      // (the operator was watching them on Program when pressing Record). A slot
      // not yet prepared just gains the tap; a prepared one gets it late, on the
      // preparation thread, before delivery (see serviceLateNv12).
      const bool nv12Armed = nv12 && !lastNv12Wanted_;
      const bool sizeArmed = slot->needsSizeNv12 && !lastSizeNv12Wanted_;
      if (nv12Armed || sizeArmed) {
        for (auto* pending : delivery_) {
          if (pending == slot) continue;
          if (pending->state == State::Submitted) {
            if (nv12Armed) pending->needsNv12 = true;
            if (sizeArmed) {
              pending->needsSizeNv12 = true;
              pending->sizeNv12Width = tapWidth; pending->sizeNv12Height = tapHeight;
            }
          } else if (pending->state == State::Preparing || pending->state == State::Ready ||
                     pending->state == State::Delivering) {
            // Review round 3 of #1666: a tap whose late pass is already in flight is
            // not flagged again (arm -> disarm -> arm while it runs would repeat the
            // pass and count it twice).
            if (nv12Armed && !pending->nv12Staged && !pending->lateNv12InFlight) pending->lateNv12 = true;
            if (sizeArmed && !pending->sizeNv12Staged && !pending->lateSizeInFlight) {
              pending->lateSizeNv12 = true;
              pending->lateSizeWidth = tapWidth; pending->lateSizeHeight = tapHeight;
            }
          }
        }
      }
      lastNv12Wanted_ = nv12;
      lastSizeNv12Wanted_ = slot->needsSizeNv12;
      slot->outputCarried = carried;
      slot->submittedAt = std::chrono::steady_clock::now();
      slot->state = State::Submitted;
      submitted_.push_back(slot);
      if (!reserved) delivery_.push_back(slot);
      ++diagnostics_.produced;
      diagnostics_.occupancy = static_cast<int>(delivery_.size());
    }
    notifyChanged();
    return !carryOutput || carried;
  }
  bool latest(ProgramFrame& frame) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!latest_) return false;
    frame = *latest_;
    return true;
  }
  bool take(ProgramFrame& frame, int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    // The output worker relies on this bounded wait for its cadence. A failed
    // producer must not turn empty reads into a tight loop. Shutdown is still
    // bounded by the caller's timeout; zero-time polling remains nonblocking.
    changed_.wait_for(lock, std::chrono::milliseconds((std::max)(0, timeoutMs)), [&] { return !delivered_.empty(); });
    if (delivered_.empty()) return false;
    frame = std::move(delivered_.front()); delivered_.pop_front(); return true;
  }
  enum class DisplaySlot { Previous, Current };
  bool multiview(ProgramFrameSharedTexture& texture, std::shared_ptr<const void>& owner,
      int64_t productionSlot = -1, bool exact = false, DisplaySlot selection = DisplaySlot::Previous) const {
    std::lock_guard<std::mutex> lock(mutex_);
    // Target the submitting render's scheduled slot, not its variable CPU
    // arrival time. The dedicated copy owner can wait for this slot's completed
    // publication until the existing next-slot deadline. Selecting the previous
    // slot here adds a frame even when the current delivered image is ready.
    // Inline readers have no waiting owner and retain their preceding-slot policy.
    const int offset = selection == DisplaySlot::Current ? 0 : 1;
    const auto target = productionSlot >= 0 && timeline_
        ? timeline_->deadlineNs(productionSlot - depth_ - offset) / 100
        : now100ns() - offset * D3DProgramDisplaySnapshots::PresentationOffset100ns;
    return displaySnapshots_.select(target, texture, owner, exact);
  }
  ProgramBufferDiagnostics diagnostics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return diagnostics_;
  }

 private:
  uint64_t traceEpoch_ = 0;
  void trace(const ProgramFrame& frame, core::DeliveryStage stage,
                    core::DeliveryReason reason = core::DeliveryReason::None,
                    int64_t gpuReadyNs = 0, int64_t deadlineNs = 0) {
    core::DeliveryTraceEvent event;
    event.stage = stage; event.reason = reason; event.programSequence = frame.frameNumber;
    event.sourceEpoch = traceEpoch_; // Process-unique Program-buffer instance.
    event.layoutTag = frame.renderPlanSignature;
    event.programGpuReadyNs = gpuReadyNs; event.programDeadlineNs = deadlineNs;
    core::recordDeliveryTrace(event);
  }
  void fail(const char* stage, ProgramBufferInitializationFailure failure = ProgramBufferInitializationFailure::None) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      diagnostics_.status = "failed";
      if (failure != ProgramBufferInitializationFailure::None) diagnostics_.initializationFailure = failure;
      diagnostics_.activeFrames = 0;
      stopped_ = true;
    }
    ::corevideo::core::nativeLogf("[program-buffer-failure] stage=%s prepare_device_hr=0x%08lx shell_export_device_hr=0x%08lx\n",
        stage, static_cast<unsigned long>(prepareDevice_ ? prepareDevice_->GetDeviceRemovedReason() : E_FAIL),
        static_cast<unsigned long>(shellBranch_.device ? shellBranch_.device->GetDeviceRemovedReason() : E_FAIL));
    notifyChanged();
  }
  void notifyChanged() {
    changed_.notify_all();
    if (wakeEvent_) ::SetEvent(wakeEvent_);
  }
  enum class State { Free, Writing, Submitted, Preparing, Ready, Delivering, Exporting, AwaitingSources };
  struct Slot {
    State state = State::Free;
    ComPtrLite<ID3D11Texture2D> producerTexture, prepareTexture;
    ComPtrLite<IDXGIKeyedMutex> producerMutex, prepareMutex;
    ComPtrLite<ID3D11ShaderResourceView> sourceView;
    // Trial watermark only (submit's outputTexture): the output copy the NV12
    // reads, with the same keyed handoff as the display copy above. Allocated
    // on the slot's first trial frame; never on a licensed one.
    ComPtrLite<ID3D11Texture2D> outputProducerTexture, outputPrepareTexture;
    ComPtrLite<IDXGIKeyedMutex> outputProducerMutex, outputPrepareMutex;
    ComPtrLite<ID3D11ShaderResourceView> outputSourceView;
    bool outputCarried = false;  // this submission's NV12 reads the output copy
    // Immutable while either optional branch holds a read lease. Preparation
    // verifies the snapshot copy; each reader verifies completion before reuse.
    ComPtrLite<ID3D11Texture2D> snapshot, shellSnapshot, multiviewSnapshot;
    unsigned readers = 0;
    ProgramFrame frame;
    bool needsNv12 = false;
    // Preparation owns this reusable allocation. A retained output lease makes
    // it immutable, so replace it instead of overwriting a consumer's pixels.
    core::SharedFrameBytes reusableNv12;
    ComPtrLite<ID3D11Texture2D> yRead, uvRead;
    // #1521: the Program-size NV12 (width_ x height_), staged and read like the 1080p
    // tap above. Allocated on the first frame that asks; this frame asked when set.
    bool needsSizeNv12 = false;
    int sizeNv12Width = 0, sizeNv12Height = 0;   // the size this frame asked for (#1612)
    // #1655: what preparation actually staged, and a tap requested AFTER this slot
    // was prepared (an output armed while it was in flight). Guarded by mutex_.
    bool nv12Staged = false, sizeNv12Staged = false;
    bool lateNv12 = false, lateSizeNv12 = false;
    int lateSizeWidth = 0, lateSizeHeight = 0;
    // #1666 review: late work in flight on the preparation thread. The slot (its
    // staging textures, its frame) is pinned: submit() never reuses it meanwhile.
    bool lateBusy = false;
    bool lateNv12InFlight = false, lateSizeInFlight = false;  // which taps that pass serves
    int sizeReadWidth = 0, sizeReadHeight = 0;   // the size sizeYRead/sizeUvRead were made at
    core::SharedFrameBytes reusableSizeNv12;
    ComPtrLite<ID3D11Texture2D> sizeYRead, sizeUvRead;
    ComPtrLite<ID3D11Query> prepareComplete;
    int64_t productionSlot = 0;
    uint64_t reservation = 0;
    bool compositionCopyStarted = false;
    std::chrono::steady_clock::time_point submittedAt{};
    std::chrono::steady_clock::time_point preparingAt{};
    std::chrono::steady_clock::time_point readyAt{};
  };
  // Retained by every published frame, so replacing the buffer cannot destroy
  // the shell's exported resource while its last delivered metadata is leased.
  struct Output {
    ComPtrLite<ID3D11Texture2D> texture;
    ComPtrLite<IDXGIKeyedMutex> mutex;
    std::string handle;
  };
  struct ExportBranch {
    ComPtrLite<ID3D11Device> device;
    ComPtrLite<ID3D11DeviceContext> context;
    ComPtrLite<ID3D11Query> complete;
    Slot* pending = nullptr;
    std::shared_ptr<const ProgramFrame> frame;
    bool busy = false, failed = false;
    uint64_t refused = 0, outputBusy = 0, unconsumed = 0, completed = 0;
    int64_t maxApiNs = 0, maxAcquireNs = 0, maxCopyNs = 0, maxFlushNs = 0, maxQueryNs = 0;
    std::chrono::steady_clock::time_point lastTrace{};
  };
  // Installed only before submission by hardware fault tests.
  std::function<void(bool)> beforeExport_;
  std::function<void(int64_t)> beforePrepare_; // Hardware fault tests, before submission only.
  std::function<bool(int64_t)> deferPrepareCompletion_; // Fault test; never supplies fake GPU completion.
  // Test only, installed before submission: the late-tap stages for a slot (#1666
  // review point 5). Never changes an outcome itself; a test may hold a real key or
  // let real time pass in it.
  enum class LateNv12Stage { BeforeAcquire, BeforeAttach, Finished };
  std::function<void(int64_t, LateNv12Stage)> lateNv12Stage_;
  // Fault test only, installed before submission: a late read of this tap fails with
  // this HRESULT (DXGI_ERROR_DEVICE_REMOVED takes the removed-device path).
  // The seam also sees the pass's one map end time (steady-clock ns), shared by both taps.
  enum class LateTap { Nv12, Size };
  std::function<HRESULT(int64_t, LateTap, int64_t)> lateNv12Fault_;
  // Fault test only: after a REAL release of this key (so keys stay balanced), the
  // late path treats it as failed with the returned HRESULT.
  enum class LateKey { Slot, Output };
  std::function<HRESULT(int64_t, LateKey)> lateReleaseFault_;
  // Test only, set before submission: the preparation time kept free before a frame
  // still to prepare (kPreparationNeedNs in production).
  int64_t preparationNeedNs_ = kPreparationNeedNs;
  static int64_t now100ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  }
  static HRESULT makeDevice(IDXGIAdapter* adapter, ComPtrLite<ID3D11Device>& device,
      ComPtrLite<ID3D11DeviceContext>& context) {
    return D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        device.put(), nullptr, context.put());
  }
  static HRESULT share(ID3D11Texture2D* texture, HANDLE& handle, ComPtrLite<IDXGIKeyedMutex>& mutex) {
    ComPtrLite<IDXGIResource> resource;
    auto hr = texture->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(resource.put()));
    if (FAILED(hr)) return hr;
    hr = resource->GetSharedHandle(&handle);
    if (FAILED(hr)) return hr;
    if (!handle) return E_HANDLE;
    return texture->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(mutex.put()));
  }
  bool initializationStep(const char* step, HRESULT hr, int slot = -1, ID3D11Device* producer = nullptr) {
    noteInitializationStep(step);
    if (SUCCEEDED(hr)) return true;
    const auto memory = core::sampleSystemMemory();
    const auto level = core::classifySystemMemory(memory);
    const auto isMemoryError = [](HRESULT code) {
      return code == E_OUTOFMEMORY || code == HRESULT_FROM_WIN32(ERROR_COMMITMENT_LIMIT) ||
          code == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
    };
    const auto producerReason = producer ? producer->GetDeviceRemovedReason() : S_OK;
    const auto prepareReason = prepareDevice_ ? prepareDevice_->GetDeviceRemovedReason() : S_OK;
    const auto shellReason = shellBranch_.device ? shellBranch_.device->GetDeviceRemovedReason() : S_OK;
    const auto multiviewReason = multiviewBranch_.device ? multiviewBranch_.device->GetDeviceRemovedReason() : S_OK;
    const bool lowMemory = isMemoryError(hr) || isMemoryError(producerReason) || isMemoryError(prepareReason) ||
        isMemoryError(shellReason) || isMemoryError(multiviewReason) ||
        level == core::SystemMemoryLevel::Low || level == core::SystemMemoryLevel::Critical;
    diagnostics_.initializationFailure = lowMemory ? ProgramBufferInitializationFailure::OutOfMemory
                                                 : ProgramBufferInitializationFailure::Failed;
    diagnostics_.status = "failed";
    stopped_ = true;
    ::corevideo::core::nativeLogf("[program-buffer-failure] stage=initialize step=%s generation=%llu slot=%d hr=0x%08lx "
        "producer_device_hr=0x%08lx prepare_device_hr=0x%08lx shell_export_device_hr=0x%08lx multiview_device_hr=0x%08lx "
        "memory=%s commit_available_mb=%llu\n",
        step, static_cast<unsigned long long>(diagnostics_.generation), slot, static_cast<unsigned long>(hr),
        static_cast<unsigned long>(producerReason), static_cast<unsigned long>(prepareReason),
        static_cast<unsigned long>(shellReason), static_cast<unsigned long>(multiviewReason),
        core::systemMemoryLevelName(level), static_cast<unsigned long long>(memory.commitAvailableBytes / (1024 * 1024)));
    return false;
  }
  // Producer thread, slot Writing. The first failure latches the WHOLE buffer
  // generation: every slot then fails open the same way (clean NV12, the
  // warning), so the outputs never alternate marked and clean, and the failure
  // is logged once. A new buffer generation (resize, restart) tries again.
  bool ensureSlotOutput(ID3D11DeviceContext* producerContext, Slot& slot) {
    if (outputCopyUnavailable_) return false;
    if (slot.outputProducerTexture) return true;
    const auto started = std::chrono::steady_clock::now();
    ComPtrLite<ID3D11Device> producer;
    producerContext->GetDevice(producer.put());
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width_; desc.Height = height_; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    HANDLE handle = nullptr;
    HRESULT hr = outputWatermarkFaultArmed(kWatermarkFaultSlotOutput) ? E_OUTOFMEMORY
        : producer ? producer->CreateTexture2D(&desc, nullptr, slot.outputProducerTexture.put()) : E_POINTER;
    if (SUCCEEDED(hr)) hr = share(slot.outputProducerTexture.get(), handle, slot.outputProducerMutex);
    if (SUCCEEDED(hr)) hr = prepareDevice_->OpenSharedResource(handle, __uuidof(ID3D11Texture2D),
        reinterpret_cast<void**>(slot.outputPrepareTexture.put()));
    if (SUCCEEDED(hr)) hr = slot.outputPrepareTexture->QueryInterface(__uuidof(IDXGIKeyedMutex),
        reinterpret_cast<void**>(slot.outputPrepareMutex.put()));
    if (SUCCEEDED(hr)) hr = prepareDevice_->CreateShaderResourceView(slot.outputPrepareTexture.get(), nullptr,
        slot.outputSourceView.put());
    if (FAILED(hr)) {
      slot.outputProducerTexture = {}; slot.outputPrepareTexture = {};
      slot.outputProducerMutex = {}; slot.outputPrepareMutex = {}; slot.outputSourceView = {};
      outputCopyUnavailable_ = true;
      ::corevideo::core::nativeLogf("[output-watermark] program-buffer output copy failed hr=0x%08lx generation=%llu; this buffer's NV12 stays clean\n",
          static_cast<unsigned long>(hr), static_cast<unsigned long long>(diagnostics_.generation));
      return false;
    }
    outputWatermarkCountersForTest().slotOutputTextures.fetch_add(1, std::memory_order_relaxed);
    // Once per slot per buffer generation, trial only: keep the render-thread cost visible.
    ::corevideo::core::nativeLogf("[output-watermark] program-buffer slot output texture %dx%d generation=%llu cost_us=%lld\n",
        width_, height_, static_cast<unsigned long long>(diagnostics_.generation), static_cast<long long>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count()));
    return true;
  }
  // #1674: where a build's time goes. A live resize builds the replacement on a
  // worker while Program keeps running; the build has stalled the render
  // thread's GPU submission 30-50 ms and lost slots. Each step's time (the D3D
  // call is evaluated before initializationStep runs) is summed by name and the
  // slowest are logged once per build. CPU timestamps only.
  void noteInitializationStep(const char* step) {
    const auto now = std::chrono::steady_clock::now();
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now - initStepAt_).count();
    initStepAt_ = now;
    for (auto& entry : initSteps_) if (entry.first == step) { entry.second += us; return; }
    initSteps_.emplace_back(step, us);
  }
  bool initialize(ID3D11Device* producer) {
    const auto started = std::chrono::steady_clock::now();
    initStepAt_ = started;
    initSteps_.clear();
    const bool ok = initializeSteps(producer);
    auto steps = initSteps_;
    std::sort(steps.begin(), steps.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string top;
    for (size_t i = 0; i < steps.size() && i < 6; ++i)
      top += " " + steps[i].first + "=" + std::to_string(steps[i].second / 1000) + "." + std::to_string((steps[i].second % 1000) / 100);
    ::corevideo::core::nativeLogf("[program-buffer-build] %dx%d depth=%d ok=%d total_ms=%lld slowest_ms:%s\n", width_, height_,
        depth_, ok ? 1 : 0, static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count()), top.c_str());
    return ok;
  }
  bool initializeSteps(ID3D11Device* producer) {
    ComPtrLite<IDXGIDevice> dxgi;
    ComPtrLite<IDXGIAdapter> adapter;
    if (!initializationStep("producer-dxgi", producer->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put()))) ||
        !initializationStep("producer-adapter", dxgi->GetAdapter(adapter.put())) ||
        !initializationStep("prepare-device", makeDevice(adapter.get(), prepareDevice_, prepareContext_)) ||
        !initializationStep("shell-device", makeDevice(adapter.get(), shellBranch_.device, shellBranch_.context)) ||
        !initializationStep("multiview-device", makeDevice(adapter.get(), multiviewBranch_.device, multiviewBranch_.context))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width_; desc.Height = height_; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    const auto textureFault = compositor::programBufferTextureFaultSlot().load(std::memory_order_acquire);
    for (int i = 0; i < diagnostics_.capacity; ++i) {
      auto slot = std::make_unique<Slot>();
      HANDLE handle = nullptr;
      auto textureResult = textureFault ? textureFault(i) : S_OK;
      if (SUCCEEDED(textureResult)) textureResult = producer->CreateTexture2D(&desc, nullptr, slot->producerTexture.put());
      if (!initializationStep("producer-texture", textureResult, i, producer) ||
          !initializationStep("producer-share", share(slot->producerTexture.get(), handle, slot->producerMutex), i) ||
          !initializationStep("prepare-import", prepareDevice_->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(slot->prepareTexture.put())), i) ||
          !initializationStep("prepare-mutex", slot->prepareTexture->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(slot->prepareMutex.put())), i) ||
          !initializationStep("prepare-view", prepareDevice_->CreateShaderResourceView(slot->prepareTexture.get(), nullptr, slot->sourceView.put()), i)) return false;
      auto snapshotDesc = desc;
      snapshotDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
      ComPtrLite<IDXGIResource> resource;
      handle = nullptr;
      if (!initializationStep("snapshot-texture", prepareDevice_->CreateTexture2D(&snapshotDesc, nullptr, slot->snapshot.put()), i) ||
          !initializationStep("snapshot-resource", slot->snapshot->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(resource.put())), i) ||
          !initializationStep("snapshot-handle", resource->GetSharedHandle(&handle), i) ||
          !initializationStep("snapshot-no-handle", handle ? S_OK : E_HANDLE, i) ||
          !initializationStep("shell-import", shellBranch_.device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(slot->shellSnapshot.put())), i) ||
          !initializationStep("multiview-import", multiviewBranch_.device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(slot->multiviewSnapshot.put())), i)) return false;
      slots_.push_back(std::move(slot));
    }
    output_ = std::make_shared<Output>();
    HANDLE handle = nullptr;
    if (!initializationStep("shell-output-texture", shellBranch_.device->CreateTexture2D(&desc, nullptr, output_->texture.put())) ||
        !initializationStep("shell-output-share", share(output_->texture.get(), handle, output_->mutex))) return false;
    char encoded[32]; std::snprintf(encoded, sizeof(encoded), "0x%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(handle)));
    output_->handle = encoded;
    HRESULT displayFailure = E_FAIL;
    if (!displaySnapshots_.initialize(multiviewBranch_.device.get(), width_, height_, diagnostics_.generation, &displayFailure))
      return initializationStep("display-snapshots", displayFailure);
    if (!initializeNv12()) return false;
    D3D11_QUERY_DESC complete{D3D11_QUERY_EVENT, 0};
    for (int i = 0; i < diagnostics_.capacity; ++i)
      if (!initializationStep("prepare-query", prepareDevice_->CreateQuery(&complete, slots_[i]->prepareComplete.put()), i)) return false;
    if (!initializationStep("shell-query", shellBranch_.device->CreateQuery(&complete, shellBranch_.complete.put())) ||
        !initializationStep("multiview-query", multiviewBranch_.device->CreateQuery(&complete, multiviewBranch_.complete.put()))) return false;
    initialized_ = true;
    return true;
  }
  bool initializeNv12() {
    std::string error;
    HRESULT hr = S_OK;
    const auto vs = compileShader(kCompositorVertexShader, "main", "vs_5_0", error, &hr);
    if (!initializationStep("nv12-compile-vertex", hr)) return false;
    const auto y = compileShader(kVcamNv12YPixelShader, "main", "ps_5_0", error, &hr);
    if (!initializationStep("nv12-compile-y", hr)) return false;
    const auto uv = compileShader(kVcamNv12UvPixelShader, "main", "ps_5_0", error, &hr);
    if (!initializationStep("nv12-compile-uv", hr)) return false;
    const auto boxY = compileShader(kNv12BoxYPixelShader, "main", "ps_5_0", error, &hr);
    if (!initializationStep("nv12-compile-box-y", hr)) return false;
    const auto boxUv = compileShader(kNv12BoxUvPixelShader, "main", "ps_5_0", error, &hr);
    if (!initializationStep("nv12-compile-box-uv", hr) ||
        !initializationStep("nv12-box-y-shader", prepareDevice_->CreatePixelShader(boxY->GetBufferPointer(), boxY->GetBufferSize(), nullptr, psBoxY_.put())) ||
        !initializationStep("nv12-box-uv-shader", prepareDevice_->CreatePixelShader(boxUv->GetBufferPointer(), boxUv->GetBufferSize(), nullptr, psBoxUv_.put())) ||
        !initializationStep("nv12-vertex-shader", prepareDevice_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, vs_.put())) ||
        !initializationStep("nv12-y-shader", prepareDevice_->CreatePixelShader(y->GetBufferPointer(), y->GetBufferSize(), nullptr, psY_.put())) ||
        !initializationStep("nv12-uv-shader", prepareDevice_->CreatePixelShader(uv->GetBufferPointer(), uv->GetBufferSize(), nullptr, psUv_.put()))) return false;
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    if (!initializationStep("nv12-sampler", prepareDevice_->CreateSamplerState(&sampler, sampler_.put()))) return false;
    auto make = [&](int w, int h, DXGI_FORMAT format, bool staging, ComPtrLite<ID3D11Texture2D>& texture) {
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = w; desc.Height = h; desc.MipLevels = desc.ArraySize = 1;
      desc.Format = format; desc.SampleDesc.Count = 1;
      desc.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
      desc.BindFlags = staging ? 0 : D3D11_BIND_RENDER_TARGET;
      desc.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
      return prepareDevice_->CreateTexture2D(&desc, nullptr, texture.put());
    };
    // Same 1080p GPU NV12 tap as the existing output path; Program export keeps
    // its native resolution, and GPU sampling scales only the output tap.
    for (int i = 0; i < diagnostics_.capacity; ++i) {
      if (!initializationStep("nv12-y-staging", make(kProgramNv12TapWidth, kProgramNv12TapHeight, DXGI_FORMAT_R8_UNORM, true, slots_[i]->yRead), i) ||
          !initializationStep("nv12-uv-staging", make(kProgramNv12TapWidth / 2, kProgramNv12TapHeight / 2, DXGI_FORMAT_R8G8_UNORM, true, slots_[i]->uvRead), i)) return false;
    }
    return initializationStep("nv12-y-texture", make(kProgramNv12TapWidth, kProgramNv12TapHeight, DXGI_FORMAT_R8_UNORM, false, y_)) &&
        initializationStep("nv12-uv-texture", make(kProgramNv12TapWidth / 2, kProgramNv12TapHeight / 2, DXGI_FORMAT_R8G8_UNORM, false, uv_)) &&
        initializationStep("nv12-y-view", prepareDevice_->CreateRenderTargetView(y_.get(), nullptr, yView_.put())) &&
        initializationStep("nv12-uv-view", prepareDevice_->CreateRenderTargetView(uv_.get(), nullptr, uvView_.put()));
  }
  bool waitForPreparationPoll() {
    // A condition-variable 100 us wait is rounded to the system timer tick.
    // Repeating it for Map and GetData consumed the small Program buffer lead.
    // This timer belongs only to the preparation worker; never share a timer
    // with delivery, where resetting it would change the playout deadline.
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopped_) return false;
    }
    LARGE_INTEGER due; due.QuadPart = -1000;
    if (prepareTimer_ && ::SetWaitableTimer(prepareTimer_, &due, 0, nullptr, nullptr, FALSE)) {
      ::WaitForSingleObject(prepareTimer_, 3);
      std::lock_guard<std::mutex> lock(mutex_);
      return !stopped_;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    return !changed_.wait_for(lock, std::chrono::microseconds(100), [&] { return stopped_; });
  }
  // #1521: the Program-size NV12 render targets and this slot's staging pair, created
  // on the preparation device the first time a frame asks. False (and logged once)
  // when they cannot be made; the frame is then delivered without that tap.
  bool ensureSizeNv12(Slot& slot, int w, int h) {
    if (sizeNv12State_ < 0) {
      // Review of #1615: an allocation failure (low memory) is retried every
      // kSizeNv12RetryInterval, never latched off for the rest of the show. The
      // recording counts every frame without the tap meanwhile.
      if (std::chrono::steady_clock::now() < sizeNv12RetryAt_) return false;
      sizeYView_ = {}; sizeUvView_ = {}; sizeY_ = {}; sizeUv_ = {};
      sizeNv12State_ = 0;
      ++sizeNv12Retries_;
      ::corevideo::core::nativeLogf("[program-buffer-retry] stage=size-nv12 attempt=%d\n", sizeNv12Retries_);
    }
    if (w <= 0 || h <= 0) return false;
    auto make = [&](int tw, int th, DXGI_FORMAT format, bool staging, ComPtrLite<ID3D11Texture2D>& texture) {
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = tw; desc.Height = th; desc.MipLevels = desc.ArraySize = 1;
      desc.Format = format; desc.SampleDesc.Count = 1;
      desc.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
      desc.BindFlags = staging ? 0 : D3D11_BIND_RENDER_TARGET;
      desc.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
      return prepareDevice_->CreateTexture2D(&desc, nullptr, texture.put());
    };
    HRESULT hr = S_OK;
    if (sizeNv12State_ == 1 && (sizeTargetWidth_ != w || sizeTargetHeight_ != h)) {
      // #1612: the recording asked for another size; one target pair at a time.
      sizeYView_ = {}; sizeUvView_ = {}; sizeY_ = {}; sizeUv_ = {};
      sizeNv12State_ = 0;
    }
    if (sizeNv12State_ == 0) {
      if (FAILED(hr = make(w, h, DXGI_FORMAT_R8_UNORM, false, sizeY_)) ||
          FAILED(hr = make(w / 2, h / 2, DXGI_FORMAT_R8G8_UNORM, false, sizeUv_)) ||
          FAILED(hr = prepareDevice_->CreateRenderTargetView(sizeY_.get(), nullptr, sizeYView_.put())) ||
          FAILED(hr = prepareDevice_->CreateRenderTargetView(sizeUv_.get(), nullptr, sizeUvView_.put()))) {
        sizeNv12State_ = -1;
        sizeNv12RetryAt_ = std::chrono::steady_clock::now() + kSizeNv12RetryInterval;
        ::corevideo::core::nativeLogf("[program-buffer-failure] stage=size-nv12-targets %dx%d hr=0x%08lx; sized NV12 off, retry in 2 s\n",
            w, h, static_cast<unsigned long>(hr));
        return false;
      }
      sizeTargetWidth_ = w; sizeTargetHeight_ = h;
      sizeNv12State_ = 1;
    }
    if (slot.sizeYRead && slot.sizeUvRead && slot.sizeReadWidth == w && slot.sizeReadHeight == h) return true;
    slot.sizeYRead = {}; slot.sizeUvRead = {};
    if (FAILED(hr = make(w, h, DXGI_FORMAT_R8_UNORM, true, slot.sizeYRead)) ||
        FAILED(hr = make(w / 2, h / 2, DXGI_FORMAT_R8G8_UNORM, true, slot.sizeUvRead))) {
      slot.sizeYRead = {}; slot.sizeUvRead = {}; slot.sizeReadWidth = slot.sizeReadHeight = 0;
      sizeNv12State_ = -1;
      sizeNv12RetryAt_ = std::chrono::steady_clock::now() + kSizeNv12RetryInterval;
      ::corevideo::core::nativeLogf("[program-buffer-failure] stage=size-nv12-staging %dx%d hr=0x%08lx; sized NV12 off, retry in 2 s\n",
          w, h, static_cast<unsigned long>(hr));
      return false;
    }
    slot.sizeReadWidth = w; slot.sizeReadHeight = h;
    return true;
  }
  struct StagedTaps { bool nv12 = false, size = false; };
  StagedTaps submitNv12(Slot& slot, bool doNv12, bool doSize, int sizeWidth, int sizeHeight) {
    auto* context = prepareContext_.get();
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.get(), nullptr, 0);
    ID3D11ShaderResourceView* source[] = {slot.outputCarried ? slot.outputSourceView.get() : slot.sourceView.get()};
    ID3D11SamplerState* sampler[] = {sampler_.get()};
    context->PSSetShaderResources(0, 1, source); context->PSSetSamplers(0, 1, sampler);
    auto draw = [&](ID3D11RenderTargetView* target, ID3D11PixelShader* shader, float width, float height) {
      context->OMSetRenderTargets(1, &target, nullptr);
      D3D11_VIEWPORT viewport{0, 0, width, height, 0, 1};
      context->RSSetViewports(1, &viewport); context->PSSetShader(shader, nullptr, 0); context->Draw(3, 0);
    };
    if (doNv12) {
      draw(yView_.get(), psY_.get(), kProgramNv12TapWidth, kProgramNv12TapHeight);
      draw(uvView_.get(), psUv_.get(), kProgramNv12TapWidth / 2, kProgramNv12TapHeight / 2);
    }
    if (doSize && !ensureSizeNv12(slot, sizeWidth, sizeHeight)) doSize = false;
    if (doSize) {
      // The shaders sample the whole Program with a linear sampler, so a target of
      // another size is the Program scaled to it (#1612), like the 1080p tap above.
      // Box-filtered (review of #1615): a 4K Program into a 720p recording is a 3:1
      // downscale that one linear sample per pixel would alias.
      draw(sizeYView_.get(), psBoxY_.get(), static_cast<float>(sizeTargetWidth_), static_cast<float>(sizeTargetHeight_));
      draw(sizeUvView_.get(), psBoxUv_.get(), static_cast<float>(sizeTargetWidth_ / 2), static_cast<float>(sizeTargetHeight_ / 2));
    }
    ID3D11ShaderResourceView* none[] = {nullptr}; context->PSSetShaderResources(0, 1, none);
    if (doNv12) { context->CopyResource(slot.yRead.get(), y_.get()); context->CopyResource(slot.uvRead.get(), uv_.get()); }
    if (doSize) {
      context->CopyResource(slot.sizeYRead.get(), sizeY_.get()); context->CopyResource(slot.sizeUvRead.get(), sizeUv_.get());
    }
    return {doNv12, doSize};
  }
  // #1655 / reviews of #1666: stage and read a tap requested after this slot was
  // prepared, and attach it only to the SAME frame while it is still unpublished.
  // Runs on the preparation thread (it owns prepareContext_). The caller pinned the
  // slot (lateBusy) under mutex_; the Pin below unpins it on every exit, an
  // exception included, so it is never stranded. Nothing here writes a slot field
  // without mutex_, and the tap flags are parameters, never slot state. Key 0 of an
  // undelivered slot is free (the producer reacquires it only once the slot is Free)
  // and is held only while the GPU commands are recorded; a failed release fails
  // the buffer like preparation does. All of the work (staging, flush, both maps)
  // ends by endNs, which the caller set to leave this slot's publication margin and
  // every frame still to prepare its preparation time. Outcomes are counted PER TAP:
  // each requested tap is either attached (lateNv12) or skipped (lateNv12Skipped).
  // A removed device fails the buffer.
  void runLateNv12(Slot& slot, int64_t identity, int64_t frameNumber, bool nv12, bool size,
                   int sizeWidth, int sizeHeight, int64_t endNs) {
    static core::FrameAllocationFailures allocationFailures("program-buffer-late-nv12");
    struct FinishedHook {
      D3DProgramBuffer& buffer; int64_t identity;
      ~FinishedHook() { if (buffer.lateNv12Stage_) buffer.lateNv12Stage_(identity, LateNv12Stage::Finished); }
    } finishedHook{*this, identity};
    struct Pin {
      D3DProgramBuffer& buffer; Slot& slot; bool held = true;
      void clear() { slot.lateBusy = slot.lateNv12InFlight = slot.lateSizeInFlight = false; }
      void releaseLocked() { clear(); held = false; }  // mutex_ held by the caller
      ~Pin() { if (held) { std::lock_guard<std::mutex> lock(buffer.mutex_); clear(); } }
    } pin{*this, slot};
    if (lateNv12Stage_) lateNv12Stage_(identity, LateNv12Stage::BeforeAcquire);
    const uint64_t requested = (nv12 ? 1u : 0u) + (size ? 1u : 0u);
    const auto skipAll = [&](const char* reason) {
      std::lock_guard<std::mutex> lock(mutex_);
      pin.releaseLocked();
      diagnostics_.lateNv12Skipped += requested;
      ::corevideo::core::nativeLogf("[program-buffer-late-nv12] slot=%lld not served: %s\n",
                                    static_cast<long long>(identity), reason);
    };
    if (slot.prepareMutex->AcquireSync(0, 0) != S_OK) { skipAll("slot key busy"); return; }
    const auto release = [&](IDXGIKeyedMutex* key, LateKey which) {
      const HRESULT hr = key->ReleaseSync(0);
      return hr == S_OK && (!lateReleaseFault_ || lateReleaseFault_(identity, which) == S_OK);
    };
    if (slot.outputCarried && slot.outputPrepareMutex->AcquireSync(0, 0) != S_OK) {
      const bool released = release(slot.prepareMutex.get(), LateKey::Slot);
      skipAll(released ? "output key busy" : "slot key release failed");
      if (!released) fail("late-nv12-release");
      return;
    }
    const auto staged = submitNv12(slot, nv12, size, sizeWidth, sizeHeight);
    const bool outputReleased = !slot.outputCarried || release(slot.outputPrepareMutex.get(), LateKey::Output);
    const bool slotReleased = release(slot.prepareMutex.get(), LateKey::Slot);
    if (!outputReleased || !slotReleased) {
      skipAll("key release failed");
      fail(outputReleased ? "late-nv12-release" : "late-nv12-output-release");
      return;
    }
    prepareContext_->Flush();
    // Re-checked after staging; both maps share the one end time.
    if (endNs - now100ns() * 100 < kMinLateWorkNs) { skipAll("deadline too close after staging"); return; }
    const auto mapDeadline = std::chrono::steady_clock::time_point(
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(endNs)));
    const HRESULT nv12Fault = lateNv12Fault_ && staged.nv12 ? lateNv12Fault_(identity, LateTap::Nv12, endNs) : S_OK;
    const HRESULT sizeFault = lateNv12Fault_ && staged.size ? lateNv12Fault_(identity, LateTap::Size, endNs) : S_OK;
    core::SharedFrameBytes nv12Bytes, sizeBytes;  // fresh: never a buffer an output holds
    const bool readNv12Ok = staged.nv12 && SUCCEEDED(nv12Fault) &&
        readNv12Pair(slot.yRead.get(), slot.uvRead.get(), kProgramNv12TapWidth, kProgramNv12TapHeight, nv12Bytes, allocationFailures, mapDeadline);
    const int readW = slot.sizeReadWidth, readH = slot.sizeReadHeight;
    const bool readSizeOk = staged.size && SUCCEEDED(sizeFault) && readW > 0 && readH > 0 &&
        readNv12Pair(slot.sizeYRead.get(), slot.sizeUvRead.get(), readW, readH, sizeBytes, allocationFailures, mapDeadline);
    if ((staged.nv12 && !readNv12Ok) || (staged.size && !readSizeOk)) {
      const bool removed = FAILED(prepareDevice_->GetDeviceRemovedReason()) ||
          nv12Fault == DXGI_ERROR_DEVICE_REMOVED || sizeFault == DXGI_ERROR_DEVICE_REMOVED;
      if (removed) {
        skipAll("device removed");
        fail("late-nv12-device-removed");
        return;
      }
    }
    if (lateNv12Stage_) lateNv12Stage_(identity, LateNv12Stage::BeforeAttach);
    std::lock_guard<std::mutex> lock(mutex_);
    pin.releaseLocked();
    const bool unpublished = slot.state == State::Preparing || slot.state == State::Ready ||
        (slot.state == State::Delivering && std::find(delivery_.begin(), delivery_.end(), &slot) != delivery_.end());
    const bool sameFrame = slot.productionSlot == identity && slot.frame.frameNumber == frameNumber;
    uint64_t attached = 0;
    if (unpublished && sameFrame) {
      if (readNv12Ok) {
        slot.frame.programNv12Shared = nv12Bytes;
        slot.frame.programNv12Width = kProgramNv12TapWidth; slot.frame.programNv12Height = kProgramNv12TapHeight;
        slot.nv12Staged = true;
        slot.lateNv12 = false;
        ++attached;
      }
      if (readSizeOk) {
        slot.frame.programSizeNv12Shared = sizeBytes;
        slot.frame.programSizeNv12Width = readW; slot.frame.programSizeNv12Height = readH;
        slot.sizeNv12Staged = true;
        slot.lateSizeNv12 = false;
        ++attached;
      }
    }
    diagnostics_.lateNv12 += attached;
    diagnostics_.lateNv12Skipped += requested - attached;
  }
  // A late pass must END 4 ms before its slot's publication and have at least 4 ms
  // of work left to start (or to map): it needs 8 ms before the deadline in all.
  static constexpr int64_t kLateEndBeforeDeadlineNs = 4000000;
  static constexpr int64_t kMinLateWorkNs = 4000000;
  static constexpr int64_t kPreparationNeedNs = 12000000; // kept free before a frame still to prepare
  // #1655 / reviews of #1666: late taps for slots past preparation (Ready, or
  // Delivering while waiting for their deadline), earliest delivery first. Display
  // first: a frame already Preparing (queued while the previous one completed)
  // still owes its completion and readback, so late work waits until it is done.
  // Every frame still to prepare keeps kPreparationNeedNs before its deadline: the
  // whole late pass must END by then (when that is too close, late work waits for
  // that frame's preparation), and 4 ms before this slot's own publication. A slot without
  // that time keeps its picture on Program and goes without the tap (counted per
  // tap). Called with mutex_ held; returns with it held.
  bool serviceLateNv12(std::unique_lock<std::mutex>& lock) {
    if (!timeline_) return false;
    const auto nowNs = now100ns() * 100;
    int64_t nextEndNs = (std::numeric_limits<int64_t>::max)();
    for (auto* pending : submitted_) {
      if (pending->state == State::Preparing) return false;
      if (pending->state == State::Submitted)
        nextEndNs = (std::min)(nextEndNs, timeline_->deadlineNs(pending->productionSlot) - preparationNeedNs_);
    }
    if (nextEndNs - nowNs < kMinLateWorkNs) return false;  // the next frame's preparation comes first
    for (auto* slot : delivery_) {
      if ((slot->state != State::Ready && slot->state != State::Delivering) ||
          !(slot->lateNv12 || slot->lateSizeNv12)) continue;
      const bool nv12 = slot->lateNv12, size = slot->lateSizeNv12;
      const int w = slot->lateSizeWidth, h = slot->lateSizeHeight;
      slot->lateNv12 = slot->lateSizeNv12 = false;
      const int64_t slotEndNs = timeline_->deadlineNs(slot->productionSlot) - kLateEndBeforeDeadlineNs;
      if (slotEndNs - nowNs < kMinLateWorkNs) {
        diagnostics_.lateNv12Skipped += (nv12 ? 1u : 0u) + (size ? 1u : 0u);
        continue;
      }
      slot->lateBusy = true;
      slot->lateNv12InFlight = nv12; slot->lateSizeInFlight = size;
      const auto identity = slot->productionSlot;
      const auto frameNumber = slot->frame.frameNumber;
      lock.unlock();
      runLateNv12(*slot, identity, frameNumber, nv12, size, w, h, (std::min)(slotEndNs, nextEndNs));
      lock.lock();
      notifyChanged();
      return true;
    }
    return false;
  }
  // A slot leaving delivery (published or retired) with a late tap never served:
  // that frame went without it. Counted per tap, never silent. Called with mutex_ held.
  void dropPendingLateNv12(Slot& slot) {
    diagnostics_.lateNv12Skipped += (slot.lateNv12 ? 1u : 0u) + (slot.lateSizeNv12 ? 1u : 0u);
    slot.lateNv12 = slot.lateSizeNv12 = false;
  }
  bool hasLateNv12() const {
    for (const auto* slot : delivery_)
      if ((slot->state == State::Ready || slot->state == State::Delivering) && (slot->lateNv12 || slot->lateSizeNv12))
        return true;
    return false;
  }
  bool readNv12(Slot& slot) {
    static core::FrameAllocationFailures allocationFailures("program-buffer-nv12");
    if (!readNv12Pair(slot.yRead.get(), slot.uvRead.get(), kProgramNv12TapWidth, kProgramNv12TapHeight, slot.reusableNv12, allocationFailures)) return false;
    slot.frame.programNv12Shared = slot.reusableNv12;
    slot.frame.programNv12Width = kProgramNv12TapWidth; slot.frame.programNv12Height = kProgramNv12TapHeight;
    return true;
  }
  // #1521: never blocks delivery. A failed Program-size read leaves the frame without
  // that tap (the recording skips it and counts it); the 1080p consumers are untouched.
  bool readSizeNv12(Slot& slot) {
    static core::FrameAllocationFailures allocationFailures("program-buffer-size-nv12");
    const int w = slot.sizeReadWidth, h = slot.sizeReadHeight;
    if (w <= 0 || h <= 0) return false;
    if (!readNv12Pair(slot.sizeYRead.get(), slot.sizeUvRead.get(), w, h, slot.reusableSizeNv12, allocationFailures)) return false;
    slot.frame.programSizeNv12Shared = slot.reusableSizeNv12;
    slot.frame.programSizeNv12Width = w; slot.frame.programSizeNv12Height = h;
    return true;
  }
  // Reads a staged NV12 pair (width x height luma, half-size interleaved chroma) into a
  // packed buffer. A buffer an output still holds is replaced, never overwritten.
  bool readNv12Pair(ID3D11Texture2D* yRead, ID3D11Texture2D* uvRead, int width, int height,
      core::SharedFrameBytes& reusable, core::FrameAllocationFailures& allocationFailures,
      std::optional<std::chrono::steady_clock::time_point> mapDeadline = std::nullopt) {
    auto* context = prepareContext_.get();
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u / 2u;
    if (!reusable || reusable.use_count() != 1)
      reusable = core::tryMakeFrameBuffer(bytes);
    auto pixels = reusable;
    if (!pixels) {
      // #728: no NV12 tap for this frame; the same outcome as a failed readback.
      allocationFailures.note(bytes);
      return false;
    }
    auto copy = [&](ID3D11Texture2D* texture, int rows, size_t offset) {
      D3D11_MAPPED_SUBRESOURCE mapped{};
      // #1666 review: a late pass shares ONE end time across both planes and both taps.
      const auto limit = mapDeadline ? *mapDeadline : std::chrono::steady_clock::now() + std::chrono::seconds(2);
      for (;;) {
        // No application mutex spans a D3D call. GPU backpressure must not
        // strand shutdown in an uninterruptible staging readback.
        const auto result = context->Map(texture, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (SUCCEEDED(result)) break;
        if (result != DXGI_ERROR_WAS_STILL_DRAWING || std::chrono::steady_clock::now() >= limit) {
          ::corevideo::core::nativeLogf("[program-buffer-failure] stage=nv12-map rows=%d hr=0x%08lx device_hr=0x%08lx timeout=%d\n",
              rows, static_cast<unsigned long>(result),
              static_cast<unsigned long>(prepareDevice_->GetDeviceRemovedReason()),
              result == DXGI_ERROR_WAS_STILL_DRAWING);
          return false;
        }
        if (!waitForPreparationPoll()) return false;
      }
      // Both planes are `width` bytes a row: luma, and interleaved UV at half width.
      const size_t rowBytes = static_cast<size_t>(width);
      for (int row = 0; row < rows; ++row) std::memcpy(pixels->data() + offset + static_cast<size_t>(row) * rowBytes,
          static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch, rowBytes);
      context->Unmap(texture, 0); return true;
    };
    return copy(yRead, height, 0) && copy(uvRead, height / 2, static_cast<size_t>(width) * static_cast<size_t>(height));
  }
  bool submitPreparation(Slot& slot) {
    if (slot.prepareMutex->AcquireSync(1, 0) != S_OK) return false;
    if (slot.outputCarried && slot.outputPrepareMutex->AcquireSync(1, 0) != S_OK) {
      slot.prepareMutex->ReleaseSync(1);  // hand it back unchanged; retried like a busy key
      return false;
    }
    if (beforePrepare_) beforePrepare_(slot.productionSlot);
    if (slot.needsNv12 || slot.needsSizeNv12) {
      const auto staged = submitNv12(slot, slot.needsNv12, slot.needsSizeNv12, slot.sizeNv12Width, slot.sizeNv12Height);
      slot.needsSizeNv12 = staged.size;
    }
    prepareContext_->CopyResource(slot.snapshot.get(), slot.prepareTexture.get());
    if (slot.outputCarried && slot.outputPrepareMutex->ReleaseSync(0) != S_OK) { fail("prepare-output-release"); return false; }
    if (slot.prepareMutex->ReleaseSync(0) != S_OK) { fail("prepare-release"); return false; }
    prepareContext_->End(slot.prepareComplete.get());
    prepareContext_->Flush();
    return true;
  }
  void submitFollowingPreparation() {
    Slot* following = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopped_) return;
      for (auto* candidate : submitted_) {
        if (candidate->state == State::Submitted && !timeline_->isExpired(candidate->productionSlot)) {
          following = candidate;
          following->state = State::Preparing;
          following->preparingAt = std::chrono::steady_clock::now();
          break;
        }
      }
    }
    if (following && !submitPreparation(*following)) {
      std::lock_guard<std::mutex> lock(mutex_);
      following->state = State::Submitted;
      ++diagnostics_.gpuNotReady;
    }
  }
  bool completePreparation(Slot& slot) {
    const auto limit = slot.preparingAt + std::chrono::seconds(2);
    for (;;) {
      BOOL complete = FALSE;
      // Allow GetData to flush this preparation-only context. On the NVIDIA
      // keyed handoff path an explicit Flush alone did not make a DONOTFLUSH
      // event observable; hardware tests stalled until the query could flush.
      const auto result = prepareContext_->GetData(slot.prepareComplete.get(), &complete,
          sizeof(complete), 0);
      if (result == S_OK && complete &&
          (!deferPrepareCompletion_ || !deferPrepareCompletion_(slot.productionSlot))) return true;
      if (FAILED(result) || std::chrono::steady_clock::now() >= limit) {
        ::corevideo::core::nativeLogf("[program-buffer-failure] stage=prepare-query hr=0x%08lx device_hr=0x%08lx timeout=%d\n",
            static_cast<unsigned long>(result), static_cast<unsigned long>(prepareDevice_->GetDeviceRemovedReason()),
            !FAILED(result));
        return false;
      }
      // Submit the next retained frame while this GPU query is pending. Each
      // slot owns its staging resources and fence, so this cannot overwrite
      // unread pixels. Completion/readback still retires strictly in order.
      submitFollowingPreparation();
      if (!waitForPreparationPoll()) return false;
    }
  }
  void prepareLoop() {
    core::ScopedVideoScheduling scheduling("program-preparation");
    for (;;) {
      Slot* slot;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return stopped_ || !submitted_.empty() || hasLateNv12(); });
        if (stopped_) return;
        if (serviceLateNv12(lock)) continue;  // #1655: earlier deliveries first
        if (submitted_.empty()) continue;
        slot = submitted_.front();
        // A frame whose deadline already passed cannot be published. Spending
        // the NV12 readback on it is what kept the next, still-viable frame
        // behind after a single miss: retirement used to happen only once this
        // slot reached Ready. Hand the key back and move on.
        if (slot->state == State::Submitted && timeline_->isExpired(slot->productionSlot)) {
          lock.unlock();
          bool held = slot->prepareMutex->AcquireSync(1, 0) == S_OK;
          if (held && slot->outputCarried && slot->outputPrepareMutex->AcquireSync(1, 0) != S_OK) {
            slot->prepareMutex->ReleaseSync(1);
            held = false;
          }
          if (held && slot->outputCarried) slot->outputPrepareMutex->ReleaseSync(0);
          if (held) slot->prepareMutex->ReleaseSync(0);
          lock.lock();
          if (stopped_) return;
          if (!held) {
            ++diagnostics_.gpuNotReady;
            changed_.wait_for(lock, std::chrono::milliseconds(1), [&] { return stopped_; });
            if (stopped_) return;
            continue;
          }
          submitted_.pop_front();
          for (auto it = delivery_.begin(); it != delivery_.end(); ++it) {
            if (*it == slot) { delivery_.erase(it); break; }
          }
          slot->state = State::Free;
          ++diagnostics_.overflows;
          diagnostics_.occupancy = static_cast<int>(delivery_.size());
          const auto now = std::chrono::steady_clock::now();
          if (lastExpiredSkipLog_.time_since_epoch().count() == 0 || now - lastExpiredSkipLog_ >= std::chrono::seconds(1)) {
            lastExpiredSkipLog_ = now;
            ::corevideo::core::nativeLogf("[program-buffer-miss] stage=expired-before-prepare slot=%lld\n",
                static_cast<long long>(slot->productionSlot));
          }
          notifyChanged();
          continue;
        }
        if (slot->state == State::Submitted) slot->preparingAt = std::chrono::steady_clock::now();
        diagnostics_.lastQueueWaitMs = std::chrono::duration<double, std::milli>(
            slot->preparingAt - slot->submittedAt).count();
        diagnostics_.maxQueueWaitMs = (std::max)(diagnostics_.maxQueueWaitMs, diagnostics_.lastQueueWaitMs);
      }
      bool alreadyQueued;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        alreadyQueued = slot->state == State::Preparing;
        slot->state = State::Preparing;
      }
      if (!alreadyQueued && !submitPreparation(*slot)) {
        std::unique_lock<std::mutex> lock(mutex_); ++diagnostics_.gpuNotReady;
        slot->state = State::Submitted;
        changed_.wait_for(lock, std::chrono::milliseconds(1), [&] { return stopped_; });
        if (stopped_) return;
        continue;
      }
      const auto prepareBegin = slot->preparingAt;
      const bool gpuReady = completePreparation(*slot);
      const auto gpuAt = std::chrono::steady_clock::now();
      const bool nv12Read = gpuReady && slot->needsNv12 && readNv12(*slot);
      const bool ready = gpuReady && (!slot->needsNv12 || nv12Read);
      const bool sizeRead = ready && slot->needsSizeNv12 && readSizeNv12(*slot);
      {
        // #1655: a tap armed while this slot was being prepared is served once it
        // is Ready, by serviceLateNv12, only when the next preparation has slack.
        // What preparation already staged needs no late pass.
        std::lock_guard<std::mutex> lock(mutex_);
        slot->nv12Staged = slot->nv12Staged || nv12Read;
        slot->sizeNv12Staged = slot->sizeNv12Staged || sizeRead;
        if (slot->nv12Staged) slot->lateNv12 = false;
        if (slot->sizeNv12Staged) slot->lateSizeNv12 = false;
      }
      const auto completedAt = std::chrono::steady_clock::now();
      // #1669: every preparation feeds a 10 s window logged as p50/p95/max; the
      // old line logged only slots of 10 ms or more, so its "median" was of outliers.
      if (const auto line = preparationTiming_.add(
              std::chrono::duration_cast<std::chrono::microseconds>(gpuAt - prepareBegin).count(),
              std::chrono::duration_cast<std::chrono::microseconds>(completedAt - gpuAt).count(), completedAt))
        ::corevideo::core::nativeLogf("%s", line->c_str());
      {
        std::lock_guard<std::mutex> lock(mutex_);
        diagnostics_.lastPreparationMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - prepareBegin).count();
        diagnostics_.maxPreparationMs = (std::max)(diagnostics_.maxPreparationMs, diagnostics_.lastPreparationMs);
        ++diagnostics_.prepared;
        submitted_.pop_front();
        slot->readyAt = std::chrono::steady_clock::now();
        if (ready) trace(slot->frame, core::DeliveryStage::ProgramGpuReady, core::DeliveryReason::None,
            std::chrono::duration_cast<std::chrono::nanoseconds>(gpuAt.time_since_epoch()).count(),
            timeline_ ? timeline_->deadlineNs(slot->productionSlot) : 0);
        else trace(slot->frame, core::DeliveryStage::ProgramMiss, core::DeliveryReason::Failed);
        slot->state = State::Ready;
        // Delivery also retires expired ready slots, returning key 0 exactly once.
        if (!ready) { diagnostics_.status = "failed"; diagnostics_.activeFrames = 0; stopped_ = true; }
      }
      prepareContext_->Flush();
      notifyChanged();
      if (!ready) return;
    }
  }
  // #1674: a slot that reaches its deadline with no ready picture is still
  // delivered, as an explicit repeat of the last delivered picture flagged
  // programBufferHeld, for every slot the deadline covered (bounded). Each output
  // writes/sends it as a repeat and counts it, so no output ever sees a hole in
  // its frame grid. Before #1674 the slot was simply skipped: recording and the
  // GPU encoder counted it, NDI and the raw FFmpeg path did not. Delivery owner
  // thread, mutex_ held (released around the delivery callback, as below).
  // #1674: until this buffer publishes its own picture, a repeat copies the
  // predecessor's latest delivered picture (the predecessor still delivers its
  // own slots while it drains). Our mutex is held; the predecessor never takes
  // it, so locking its own is safe.
  void refreshSeed() {
    if (ownPublished_) return;
    std::shared_ptr<const ProgramFrame> latest;
    if (auto predecessor = predecessor_.lock()) latest = predecessor->latestPicture();
    if (!latest) latest = predecessorFrame_;
    if (latest && latest != seedSource_) { seedSource_ = latest; lastPublished_ = std::move(latest); }
  }
  // The first slot this buffer may still deliver as a repeat: never one it
  // delivered, never one its predecessor owns.
  int64_t firstRepeatableSlot() const {
    return (std::max)(lastDeliveredSlot_ + 1, predecessorLastSlot_ + 1);
  }
  // The seam: nothing delivered yet and a predecessor whose last slot is known.
  // A retiring buffer still covers its own seam (clipped to its boundary by the
  // caller): one retired before its first picture owes those slots (#1686 review).
  bool atSeam() const { return lastDeliveredSlot_ < 0 && predecessorLastSlot_ >= 0; }
  void deliverHeldSlots(std::unique_lock<std::mutex>& lock, const core::ProgramPlayoutTimeline::DueSlot& due) {
    refreshSeed();
    if (!lastPublished_) return;  // nothing delivered yet: nothing to repeat
    // A producer that stopped is an outage, not a late frame: hold for at most
    // kProgramHeldExpiryTicks consecutive slots (the bound Program's source
    // holds use), then the slots go undelivered and count as underruns only.
    // Every slot the deadline covered is repeated (a long stall too), up to the
    // consecutive-repeat cap; the delivered queue keeps such a burst whole.
    int64_t last = due.slot;
    // A retiring buffer repeats only its own slots; later ones are its replacement's.
    if (retiring_) last = (std::min)(last, ownedThroughSlot_);
    int64_t first = atSeam() ? predecessorLastSlot_ + 1
                             : due.slot - (std::min<int64_t>)(due.skippedSlots + 1, kProgramHeldExpiryTicks) + 1;
    first = (std::max)({first, firstRepeatableSlot(), last - kProgramHeldExpiryTicks + 1});
    if (first <= last) deliverHeldRange(lock, first, last);
  }
  // The outputs' queue: at most depth_ + 2 real pictures (a stalled consumer
  // loses the oldest, as before) and, separately, at most
  // kProgramHeldExpiryTicks held repeats (copies sharing a picture's bytes), so
  // a burst of repeats (a long miss, a seam) is never trimmed by the real
  // picture that follows it before the outputs take it (#1674).
  void makeRoomInDelivered(bool pushingHeld) {
    size_t held = 0;
    for (const auto& queued : delivered_) held += queued.programBufferHeld ? 1 : 0;
    size_t real = delivered_.size() - held;
    while (!delivered_.empty() && (pushingHeld ? held >= static_cast<size_t>(kProgramHeldExpiryTicks)
                                               : real >= static_cast<size_t>(depth_ + 2))) {
      if (delivered_.front().programBufferHeld) --held; else --real;
      delivered_.pop_front();
      ++diagnostics_.overflows;
    }
  }
  void deliverHeldRange(std::unique_lock<std::mutex>& lock, int64_t firstSlot, int64_t lastSlot) {
    for (int64_t slotIndex = firstSlot; slotIndex <= lastSlot && !stopped_; ++slotIndex) {
      // #1685: the lock is dropped around each callback; a live resize may have
      // retired this buffer meanwhile, fixing a boundary below this range.
      if (retiring_ && slotIndex > ownedThroughSlot_) return;
      if (consecutiveHeld_ >= kProgramHeldExpiryTicks) return;
      ++consecutiveHeld_;
      auto held = std::make_shared<ProgramFrame>(*lastPublished_);
      if (!lastPublished_->programBufferHeld) held->heldFromSlot = lastPublished_->productionSlot;
      held->programBufferHeld = true;
      held->productionSlot = slotIndex;
      lastDeliveredSlot_ = slotIndex;
      held->deliverySequence = static_cast<int64_t>(++diagnostics_.delivered);
      held->deliveredAt100ns = now100ns();
      held->timelineTimestamp100ns = timeline_->deadlineNs(slotIndex) / 100;
      held->sharedTexture = {};  // display snapshots keep their own last picture
      ++diagnostics_.heldDeliveries;
      std::shared_ptr<const ProgramFrame> published = std::move(held);
      lastPublished_ = published;
      makeRoomInDelivered(true);
      delivered_.push_back(*published);
      trace(*published, core::DeliveryStage::ProgramDelivered, core::DeliveryReason::Held);
      notifyChanged();
      lock.unlock();
      if (deliveredCallback_) deliveredCallback_(*published);
      lock.lock();
    }
  }
  // condition_variable::wait_until rounds to milliseconds and then sleeps, which
  // the render pacer already measured as a 1-2ms overshoot at timeBeginPeriod(1)
  // and several milliseconds under GPU load. Wake early when the slot becomes
  // Ready, and wake at the deadline from a high-resolution timer.
  template <typename Pred>
  void waitUntilPrecise(std::unique_lock<std::mutex>& lock,
                        std::chrono::steady_clock::time_point deadline,
                        HANDLE timer, Pred pred) {
    while (!pred()) {
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) return;
      if (!timer || !wakeEvent_) {
        changed_.wait_until(lock, deadline, pred);
        return;
      }
      const auto remain100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count() / 100;
      LARGE_INTEGER due;
      due.QuadPart = remain100ns > 0 ? -remain100ns : -1;
      if (!::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        changed_.wait_until(lock, deadline, pred);
        return;
      }
      lock.unlock();
      HANDLE handles[2] = {timer, wakeEvent_};
      ::WaitForMultipleObjects(2, handles, FALSE, 50);
      lock.lock();
    }
  }
  void deliveryLoop() {
    core::ScopedVideoScheduling scheduling("program-delivery");
    const HANDLE timer = ::CreateWaitableTimerExW(
        nullptr, nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION | CREATE_WAITABLE_TIMER_MANUAL_RESET,
        TIMER_ALL_ACCESS);
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [&] { return stopped_ || !delivery_.empty(); });
    if (stopped_) {
      if (timer) ::CloseHandle(timer);
      return;
    }
    diagnostics_.status = "running";
    while (!stopped_) {
      while (!delivery_.empty() && (delivery_.front()->state == State::Ready || delivery_.front()->state == State::AwaitingSources) && timeline_->isExpired(delivery_.front()->productionSlot)) {
        auto* expired = delivery_.front();
        trace(expired->frame, core::DeliveryStage::ProgramMiss, core::DeliveryReason::Failed);
        dropPendingLateNv12(*expired);
        expired->state = State::Free; delivery_.pop_front(); ++diagnostics_.overflows;
        diagnostics_.occupancy = static_cast<int>(delivery_.size());
      }
      const auto targetSlot = timeline_->nextSlot();
      const auto deadline = std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::nanoseconds(timeline_->nextDeadlineNs())));
      waitUntilPrecise(lock, deadline, timer, [&] {
        return stopped_ || (!delivery_.empty() && delivery_.front()->state == State::Ready &&
            (delivery_.front()->productionSlot == targetSlot || timeline_->isExpired(delivery_.front()->productionSlot)));
      });
      if (stopped_) break;
      // A previous slot can complete while we wait for the next deadline.
      // Retire it now, then wait for the same target; do not charge another miss.
      if (!delivery_.empty() && delivery_.front()->state == State::Ready &&
          timeline_->isExpired(delivery_.front()->productionSlot)) continue;
      if (delivery_.empty() || delivery_.front()->state != State::Ready || delivery_.front()->productionSlot != targetSlot) {
        if (const auto due = timeline_->takeDue(now100ns() * 100)) {
          diagnostics_.underruns += due->skippedSlots + 1;
          core::DeliveryTraceEvent missed;
          missed.stage = core::DeliveryStage::ProgramMiss;
          missed.reason = core::DeliveryReason::Unavailable;
          missed.sourceEpoch = traceEpoch_;
          missed.programSequence = firstFrameNumber_ + targetSlot;
          core::recordDeliveryTrace(missed);
          const auto* front = delivery_.empty() ? nullptr : delivery_.front();
          const auto observed = std::chrono::steady_clock::now();
          const auto ageNs = [&](std::chrono::steady_clock::time_point since) {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(observed - since).count());
          };
          ::corevideo::core::nativeLogf("[program-buffer-miss] stage=source target=%lld front=%lld state=%d skipped=%lld late_ns=%lld submitted_age_ns=%lld preparing_age_ns=%lld ready_age_ns=%lld\n",
              static_cast<long long>(targetSlot), front ? static_cast<long long>(front->productionSlot) : -1LL,
              front ? static_cast<int>(front->state) : -1, static_cast<long long>(due->skippedSlots),
              static_cast<long long>(now100ns() * 100 - due->deadlineNs),
              front ? ageNs(front->submittedAt) : -1LL,
              front && front->state == State::Preparing ? ageNs(front->preparingAt) : -1LL,
              front && front->state == State::Ready ? ageNs(front->readyAt) : -1LL);
          deliverHeldSlots(lock, *due);
        }
        continue;
      }
      // No D3D calls on the delivery clock: Ready proves preparation and the
      // immutable snapshot completed. Optional publication has separate owners.
      auto* slot = delivery_.front(); slot->state = State::Delivering;
      if (!stopped_) waitUntilPrecise(lock, deadline, timer, [&] { return stopped_; });
      if (stopped_) break;
      const auto due = timeline_->takeDue(now100ns() * 100);
      const bool current = due && due->slot == slot->productionSlot;
      if (due) diagnostics_.underruns += due->skippedSlots;
      const bool deliveryExpired = now100ns() * 100 >= timeline_->deadlineNs(slot->productionSlot + 1);
      if (!current || deliveryExpired) {
        trace(slot->frame, core::DeliveryStage::ProgramMiss, core::DeliveryReason::Failed);
        if (current || due) ++diagnostics_.underruns;
        ::corevideo::core::nativeLogf("[program-buffer-miss] stage=publish slot=%lld current=%d expired=%d optional_export_on_delivery=0\n",
            static_cast<long long>(slot->productionSlot), current, deliveryExpired);
        dropPendingLateNv12(*slot);
        delivery_.pop_front(); slot->state = State::Free; ++diagnostics_.overflows;
        diagnostics_.occupancy = static_cast<int>(delivery_.size());
        if (due) deliverHeldSlots(lock, *due);
        continue;
      }
      dropPendingLateNv12(*slot);
      // #1674 seam: this buffer's first picture follows its predecessor's last
      // slot; repeat the predecessor's latest picture over any slot between.
      if (atSeam()) {
        refreshSeed();
        const auto first = (std::max)(predecessorLastSlot_ + 1, slot->productionSlot - kProgramHeldExpiryTicks);
        if (lastPublished_ && first < slot->productionSlot) deliverHeldRange(lock, first, slot->productionSlot - 1);
        if (stopped_) break;
      }
      slot->frame.deliverySequence = ++diagnostics_.delivered;
      slot->frame.deliveredAt100ns = now100ns();
      slot->frame.timelineTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline.time_since_epoch()).count() / 100;
      slot->frame.gpuOwner = output_;
      slot->frame.sharedTexture = {}; // Optional snapshots publish independently.
      auto published = std::make_shared<const ProgramFrame>(std::move(slot->frame));
      lastPublished_ = published;
      ownPublished_ = true;
      lastDeliveredSlot_ = published->productionSlot;
      consecutiveHeld_ = 0;
      auto offer = [&](ExportBranch& branch) {
        if (branch.busy || branch.failed) { ++diagnostics_.displayBusy; ++branch.refused; return; }
        branch.busy = true; branch.pending = slot; branch.frame = published; ++slot->readers;
      };
      offer(shellBranch_); offer(multiviewBranch_);
      makeRoomInDelivered(false);
      delivered_.push_back(*published);
      trace(*published, core::DeliveryStage::ProgramDelivered);
      delivery_.pop_front(); slot->state = slot->readers ? State::Exporting : State::Free;
      diagnostics_.occupancy = static_cast<int>(delivery_.size());
      notifyChanged();
      lock.unlock();
      if (deliveredCallback_) deliveredCallback_(*published);
      lock.lock();
    }
    if (timer) ::CloseHandle(timer);
  }
  void exportLoop(ExportBranch& branch, bool shell) {
    try {
      for (;;) {
        Slot* slot;
        std::shared_ptr<const ProgramFrame> frame;
        {
          std::unique_lock<std::mutex> lock(mutex_);
          changed_.wait(lock, [&] { return stopped_ || branch.pending; });
          if (stopped_) return;
          slot = std::exchange(branch.pending, nullptr); frame = std::move(branch.frame);
        }
        const auto apiBegin = std::chrono::steady_clock::now();
        if (beforeExport_) beforeExport_(shell);
        auto output = output_;
        std::shared_ptr<D3DProgramDisplaySnapshots::Snapshot> display;
        if (!shell) {
          std::lock_guard<std::mutex> lock(mutex_);
          display = displaySnapshots_.reserve();
        }
        const auto acquireBegin = std::chrono::steady_clock::now();
        bool unconsumed = false;
        bool held = shell ? output->mutex->AcquireSync(0, 0) == S_OK : static_cast<bool>(display);
        if (shell && !held) { held = output->mutex->AcquireSync(1, 0) == S_OK; unconsumed = held; }
        const auto acquireEnd = std::chrono::steady_clock::now();
        int64_t copyNs = 0, flushNs = 0, queryNs = 0;
        bool ready = !held;
        const auto started = std::chrono::steady_clock::now();
        if (held) {
          branch.context->CopyResource(shell ? output->texture.get() : display->texture.get(),
              shell ? slot->shellSnapshot.get() : slot->multiviewSnapshot.get());
          const auto copyEnd = std::chrono::steady_clock::now();
          branch.context->End(branch.complete.get()); branch.context->Flush();
          const auto flushEnd = std::chrono::steady_clock::now();
          copyNs = std::chrono::duration_cast<std::chrono::nanoseconds>(copyEnd - started).count();
          flushNs = std::chrono::duration_cast<std::chrono::nanoseconds>(flushEnd - copyEnd).count();
          const auto limit = started + std::chrono::seconds(2);
          for (;;) {
            BOOL done = FALSE;
            const auto hr = branch.context->GetData(branch.complete.get(), &done, sizeof(done), 0);
            if (hr == S_OK && done) { ready = true; break; }
            if (FAILED(hr) || std::chrono::steady_clock::now() >= limit) break;
            std::this_thread::sleep_for(std::chrono::microseconds(100));
          }
          queryNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - flushEnd).count();
        }
        std::shared_ptr<ProgramFrame> snapshot;
        if (shell && held && ready) {
          // Optional allocation/copy cannot hold the delivery clock's mutex.
          snapshot = std::make_shared<ProgramFrame>(*frame);
          snapshot->gpuOwner = output;
          snapshot->sharedTexture = {output->handle, 0, width_, height_, "B8G8R8A8_UNORM", frame->frameNumber};
        }
        // Expose shell pixels before metadata. Internal display publications are
        // immutable and have no keyed ownership to race with their reader.
        if (shell && held) output->mutex->ReleaseSync(ready ? 1 : 0);
        if (!shell && held && ready) D3DProgramDisplaySnapshots::stamp(display, *frame);
        {
          std::lock_guard<std::mutex> lock(mutex_);
          if (unconsumed) { ++diagnostics_.displayUnconsumed; ++branch.unconsumed; }
          if (!held) { ++diagnostics_.displayBusy; ++branch.outputBusy; }
          const auto ended = std::chrono::steady_clock::now();
          branch.maxApiNs = (std::max)(branch.maxApiNs, static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(ended - apiBegin).count()));
          branch.maxAcquireNs = (std::max)(branch.maxAcquireNs, static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(acquireEnd - acquireBegin).count()));
          branch.maxCopyNs = (std::max)(branch.maxCopyNs, copyNs);
          branch.maxFlushNs = (std::max)(branch.maxFlushNs, flushNs);
          branch.maxQueryNs = (std::max)(branch.maxQueryNs, queryNs);
          if (held && ready) ++branch.completed;
          if (branch.lastTrace.time_since_epoch().count() == 0 || ended - branch.lastTrace >= std::chrono::seconds(1)) {
            ::corevideo::core::nativeVerboseLogf("[program-buffer-export] branch=%s frame=%lld generation=%llu completed=%llu refused=%llu busy=%llu unconsumed=%llu max_api_ns=%lld max_acquire_ns=%lld max_copy_ns=%lld max_end_flush_ns=%lld max_query_wait_ns=%lld gpu_read_completed=%d display_presentation_verified=0\n",
                shell ? "shell" : "multiview", static_cast<long long>(frame->frameNumber),
                static_cast<unsigned long long>(diagnostics_.generation), static_cast<unsigned long long>(branch.completed),
                static_cast<unsigned long long>(branch.refused), static_cast<unsigned long long>(branch.outputBusy),
                static_cast<unsigned long long>(branch.unconsumed), static_cast<long long>(branch.maxApiNs), static_cast<long long>(branch.maxAcquireNs),
                static_cast<long long>(branch.maxCopyNs), static_cast<long long>(branch.maxFlushNs),
                static_cast<long long>(branch.maxQueryNs), held && ready);
            branch.lastTrace = ended;
          }
          if (held && ready) {
            if (shell) latest_ = std::move(snapshot);
            else displaySnapshots_.publish(display);
          }
          if (ready) {
            if (--slot->readers == 0) slot->state = State::Free;
            branch.busy = false;
          } else {
            if (display) display->quarantined = true;
            // Unknown GPU completion quarantines this lease; never reuse it.
            branch.failed = true;
            ::corevideo::core::nativeLogf("[program-buffer-export-failure] branch=%s frame=%lld source_quarantined=1\n",
                shell ? "shell" : "multiview", static_cast<long long>(frame->frameNumber));
          }
        }
        notifyChanged();
        if (!ready) return;
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(mutex_);
      branch.failed = true; // An uncertain read keeps its source lease quarantined.
      ::corevideo::core::nativeLogf("[program-buffer-export-failure] branch=%s exception=1 source_quarantined=1\n", shell ? "shell" : "multiview");
    }
  }
  int width_, height_, depth_;
  bool initialized_ = false, stopped_ = false;
  bool outputCopyUnavailable_ = false;  // producer thread only (ensureSlotOutput)
  mutable std::mutex mutex_;
  std::once_flag stopOnce_;
  std::condition_variable changed_;
  ProgramBufferDiagnostics diagnostics_;
  std::vector<std::unique_ptr<Slot>> slots_;
  std::deque<Slot*> submitted_, delivery_;
  // #1655: the taps the previous submit asked for, to see an output being armed.
  bool lastNv12Wanted_ = false, lastSizeNv12Wanted_ = false;
  std::deque<ProgramFrame> delivered_;
  std::unique_ptr<core::ProgramPlayoutTimeline> timeline_;
  int64_t lastProducedSlot_ = -1;
  int64_t firstFrameNumber_ = 0;
  uint64_t nextCompositionReservation_ = 0;
  std::shared_ptr<const ProgramFrame> latest_;
  ExportBranch shellBranch_, multiviewBranch_;
  std::shared_ptr<Output> output_;
  D3DProgramDisplaySnapshots displaySnapshots_;
  std::function<void(const ProgramFrame&)> deliveredCallback_;
  std::thread prepareThread_, deliveryThread_, shellThread_, multiviewThread_;
  HANDLE wakeEvent_ = nullptr;
  HANDLE prepareTimer_ = nullptr;
  ProgramPreparationTiming preparationTiming_;  // #1669, preparation thread only
  std::shared_ptr<const ProgramFrame> lastPublished_;  // #1674: delivery thread, under mutex_
  int64_t consecutiveHeld_ = 0;                        // #1674: held repeats since the last real picture
  bool retiring_ = false;                              // #1674: under mutex_
  std::weak_ptr<D3DProgramBuffer> predecessor_;        // #1674: under mutex_
  std::shared_ptr<const ProgramFrame> predecessorFrame_;  // #1674: under mutex_ (synchronous rebuild)
  std::shared_ptr<const ProgramFrame> seedSource_;        // #1674: the predecessor picture last seeded from
  int64_t predecessorLastSlot_ = -1;                      // #1674: the predecessor's last produced slot (its own)
  int64_t lastDeliveredSlot_ = -1;                        // #1674: our last delivered slot, real or repeat
  bool ownPublished_ = false;                             // #1674: a picture of our own was delivered
  int64_t ownedThroughSlot_ = -1;                         // #1685: our last owned slot, fixed at retirement
  std::chrono::steady_clock::time_point initStepAt_{};     // #1674: build-step timing (constructing thread)
  std::vector<std::pair<std::string, int64_t>> initSteps_;
  std::chrono::steady_clock::time_point lastExpiredSkipLog_{};
  ComPtrLite<ID3D11Device> prepareDevice_;
  ComPtrLite<ID3D11DeviceContext> prepareContext_;
  ComPtrLite<ID3D11VertexShader> vs_;
  ComPtrLite<ID3D11PixelShader> psY_, psUv_;
  ComPtrLite<ID3D11PixelShader> psBoxY_, psBoxUv_;  // the sized tap's box-filtered variants
  ComPtrLite<ID3D11SamplerState> sampler_;
  ComPtrLite<ID3D11Texture2D> y_, uv_;
  ComPtrLite<ID3D11RenderTargetView> yView_, uvView_;
  // #1521: Program-size NV12 targets, created by the preparation worker on first use.
  // sizeNv12State_: 0 not yet, 1 ready, -1 allocation failed (logged; retried every 2 s, never
  // per frame, so a failure cannot turn into a per-frame allocation storm).
  ComPtrLite<ID3D11Texture2D> sizeY_, sizeUv_;
  ComPtrLite<ID3D11RenderTargetView> sizeYView_, sizeUvView_;
  int sizeNv12State_ = 0;
  std::chrono::steady_clock::time_point sizeNv12RetryAt_{};
  int sizeNv12Retries_ = 0;
  static constexpr std::chrono::seconds kSizeNv12RetryInterval{2};
  int sizeTargetWidth_ = 0, sizeTargetHeight_ = 0;  // sizeY_'s size (#1612: the recording's)
};
}  // namespace corevideo::modules
