// MetalProgramBuffer: see MetalProgramBuffer.h. The schedule rules live in
// core::ProgramBufferSchedule; this file owns the Metal resources, the
// delivery thread and the take()/latest() hand-off.

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL

#include "compositor/MetalProgramBuffer.h"
#include "compositor/MetalProgramBufferTestAccess.h"

#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <os/lock.h>
#include <pthread.h>
#include <pthread/qos.h>

#include <array>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace corevideo::compositor {

namespace {

using core::ProgramBufferSchedule;
using core::ProgramDecision;
using core::ProgramLeaseKind;
using core::ProgramTicket;
using FramePtr = std::shared_ptr<const modules::ProgramFrame>;

// Capacity is at most 64 (schedule bound), so the graveyard is at most 128.
constexpr int kMaxGraveyard = 128;

struct UnfairLockGuard {
  explicit UnfairLockGuard(os_unfair_lock& l) : lock(l) { os_unfair_lock_lock(&lock); }
  ~UnfairLockGuard() { os_unfair_lock_unlock(&lock); }
  os_unfair_lock& lock;
};

}  // namespace

struct MetalProgramBuffer::Shared {
  struct SlotResource {
    IOSurfaceRef surface = nullptr;
    id<MTLTexture> texture = nil;
    std::uint32_t iosurfaceId = 0;
  };
  struct Delivered {
    FramePtr frame;
    std::uint64_t deliverySequence = 0;
    std::int64_t deliveredAt100ns = 0;
    std::int64_t timelineTimestamp100ns = 0;
    std::int64_t productionSlot = -1;
    std::int64_t productionAnchorNs = 0;
    int ticketIndex = -1;
  };

  Shared(int depth, int capacity) : schedule(depth, capacity) {}
  ~Shared() {
    // Releases Metal objects only; never joins anything.
    for (auto& slot : slots) {
      slot.texture = nil;
      if (slot.surface) CFRelease(slot.surface);
      slot.surface = nullptr;
    }
  }

  id<MTLDevice> device = nil;
  id<MTLSharedEvent> event = nil;
  // THE one clock (review carry b): completion stamps, submission stamps and
  // the delivery thread's decisions all read it, so a waiter on another clock
  // domain (Task 5) can never make an on-time completion look late. Shared so
  // a completion handler that outlives the buffer can still read it.
  std::shared_ptr<core::IProgramDeliveryWaiter> clock;
  std::vector<SlotResource> slots;
  int depth = 3;
  int width = 0, height = 0;
  std::uint64_t generation = 0;

  // ---- guarded by `lock` (the leaf lock) ----
  os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
  ProgramBufferSchedule schedule;
  std::vector<FramePtr> stored;               // per ticket index: the committed frame
  std::vector<std::int64_t> storedAnchorNs;   // per ticket index
  std::vector<std::int64_t> slotProduction;   // per ticket index: last admitted production slot
  std::uint64_t nextSignal = 0;
  bool anyDecided = false;
  std::uint64_t deliveredPublished = 0;       // delivered AND in the FIFO (what diagnostics reports)
  bool stopRequested = false;
  bool stopFinished = false;
  // Set by the delivery thread when it decides Idle (nothing scheduled) and is
  // about to wait up to kMaxProgramDeliveryWaitNs; cleared the next time it
  // takes the lock. Any admission that sees it set wakes the waiter (review
  // carry a), not only the first admission.
  bool deliveryIdle = false;
  std::atomic<std::uint64_t> completions{0};  // completion handlers finished (test observation)
  id<MTLSharedEvent> holdEvent = nil;         // test seam, one-shot
  id<MTLBuffer> holdScratch = nil;            // test seam: the gated work's target
  std::int64_t retainOnDeliverSlot = -1;      // test seam
  ProgramTicket displayTicket;                // test seam: the Display-leased ticket

  // ---- guarded by `takeMutex` ----
  mutable std::mutex takeMutex;
  std::condition_variable takeCv;
  std::vector<Delivered> fifo;  // ring of deliveredFifoCapacity(depth)
  int fifoHead = 0, fifoCount = 0;
  Delivered latest;
  std::vector<FramePtr> graveyard;  // ring of 2 * capacity; drained by beginFrame and take()
  int graveCount = 0;
  std::vector<FramePtr> parked;     // release-build fallback when the graveyard is full

  // Delivery thread, under takeMutex: never destroys `p` here.
  void bury(FramePtr&& p, int ticketIndex) {
    if (!p) return;
    if (graveCount < static_cast<int>(graveyard.size())) {
      graveyard[static_cast<std::size_t>(graveCount++)] = std::move(p);
      return;
    }
    assert(false && "MetalProgramBuffer graveyard full: the bound is by construction");
    if (ticketIndex >= 0 && ticketIndex < static_cast<int>(parked.size()) && !parked[ticketIndex]) {
      parked[static_cast<std::size_t>(ticketIndex)] = std::move(p);
      return;
    }
    // Beyond the proven bound twice over: leak rather than free on this thread.
    new FramePtr(std::move(p));
  }

  // Any thread but the delivery thread: destroys displaced frames after unlocking.
  void drainGraveyard() {
    std::array<FramePtr, kMaxGraveyard> local;
    int n = 0;
    {
      std::lock_guard<std::mutex> guard(takeMutex);
      for (int i = 0; i < graveCount; ++i) local[static_cast<std::size_t>(n++)] = std::move(graveyard[i]);
      graveCount = 0;
      for (auto& p : parked)
        if (p && n < kMaxGraveyard) local[static_cast<std::size_t>(n++)] = std::move(p);
    }
    // `local` destroys the frames here, outside every lock.
  }

  void stamp(modules::ProgramFrame& out, const Delivered& entry, const std::shared_ptr<Shared>& self) const {
    out = *entry.frame;
    out.deliverySequence = static_cast<std::int64_t>(entry.deliverySequence);
    out.deliveredAt100ns = entry.deliveredAt100ns;
    out.timelineTimestamp100ns = entry.timelineTimestamp100ns;
    out.productionSlot = entry.productionSlot;
    out.productionAnchorNs = entry.productionAnchorNs;
    out.gpuOwner = self;
  }
};

std::shared_ptr<MetalProgramBuffer> MetalProgramBuffer::create(id<MTLDevice> device,
                                                               const MetalProgramBufferConfig& config,
                                                               std::unique_ptr<core::IProgramDeliveryWaiter> waiter,
                                                               std::string& error) {
  if (!device) {
    error = "no Metal device";
    return nullptr;
  }
  if (!waiter) {
    error = "no delivery waiter";
    return nullptr;
  }
  if (config.width <= 0 || config.height <= 0) {
    error = "invalid Program buffer size";
    return nullptr;
  }
  const int depth = core::normalizeProgramBufferDepth(config.depth);
  const int capacity = core::programSlotCapacity(depth);
  std::shared_ptr<Shared> shared;
  try {
    shared = std::make_shared<Shared>(depth, capacity);
  } catch (const std::exception& ex) {
    error = std::string("Program buffer schedule: ") + ex.what();
    return nullptr;
  }
  shared->depth = depth;
  shared->width = config.width;
  shared->height = config.height;
  shared->generation = config.generation;
  shared->stored.resize(static_cast<std::size_t>(capacity));
  shared->storedAnchorNs.assign(static_cast<std::size_t>(capacity), 0);
  shared->slotProduction.assign(static_cast<std::size_t>(capacity), -1);
  shared->fifo.resize(static_cast<std::size_t>(core::deliveredFifoCapacity(depth)));
  shared->graveyard.resize(static_cast<std::size_t>(2 * capacity));
  shared->parked.resize(static_cast<std::size_t>(capacity));
  shared->slots.resize(static_cast<std::size_t>(capacity));

  @autoreleasepool {
    for (int i = 0; i < capacity; ++i) {
      // In-process only: no kIOSurfaceIsGlobal.
      NSDictionary* properties = @{
        (__bridge NSString*)kIOSurfaceWidth : @(config.width),
        (__bridge NSString*)kIOSurfaceHeight : @(config.height),
        (__bridge NSString*)kIOSurfaceBytesPerElement : @4,
        (__bridge NSString*)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
      };
      auto& slot = shared->slots[static_cast<std::size_t>(i)];
      slot.surface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
      if (!slot.surface) {
        error = "IOSurfaceCreate failed for Program buffer slot " + std::to_string(i);
        return nullptr;
      }
      slot.iosurfaceId = IOSurfaceGetID(slot.surface);
      MTLTextureDescriptor* desc =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                             width:static_cast<NSUInteger>(config.width)
                                                            height:static_cast<NSUInteger>(config.height)
                                                         mipmapped:NO];
      desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      desc.storageMode = MTLStorageModeShared;
      slot.texture = [device newTextureWithDescriptor:desc iosurface:slot.surface plane:0];
      if (!slot.texture) {
        error = "MTLTexture creation failed for Program buffer slot " + std::to_string(i);
        return nullptr;
      }
    }
    shared->device = device;
    shared->event = [device newSharedEvent];
    if (!shared->event) {
      error = "MTLSharedEvent creation failed";
      return nullptr;
    }
  }

  std::shared_ptr<MetalProgramBuffer> buffer(new MetalProgramBuffer());
  std::shared_ptr<core::IProgramDeliveryWaiter> clock(std::move(waiter));
  shared->clock = clock;
  buffer->shared_ = std::move(shared);
  buffer->waiter_ = std::move(clock);
  buffer->config_ = config;
  buffer->config_.depth = depth;
  buffer->delivery_ = std::thread([raw = buffer.get()] { raw->deliveryLoop(); });
  buffer->deliveryId_ = buffer->delivery_.get_id();
  return buffer;
}

MetalProgramBuffer::~MetalProgramBuffer() {
  stop();
  if (!shared_) return;
  // Break every remaining frame reference on this thread. Shared itself may
  // outlive us (completion handlers in flight, frames handed out via gpuOwner).
  std::vector<FramePtr> stored;
  Shared::Delivered latest;
  std::vector<Shared::Delivered> fifo;
  {
    UnfairLockGuard guard(shared_->lock);
    stored.swap(shared_->stored);
  }
  {
    std::lock_guard<std::mutex> guard(shared_->takeMutex);
    fifo.swap(shared_->fifo);
    shared_->fifoCount = 0;
    latest = std::move(shared_->latest);
  }
  shared_->drainGraveyard();
}

std::optional<MetalProgramBuffer::Slot> MetalProgramBuffer::beginFrame(std::int64_t productionSlot,
                                                                       std::int64_t anchorNs) {
  auto& s = *shared_;
  s.drainGraveyard();
  std::uint64_t unavailable = 0;
  for (std::size_t i = 0; i < s.slots.size(); ++i)
    if (IOSurfaceIsInUse(s.slots[i].surface)) unavailable |= std::uint64_t{1} << i;
  core::ProgramAdmission admission;
  bool wake = false;
  {
    UnfairLockGuard guard(s.lock);
    // Any admission attempt while the delivery thread sits in its Idle wait,
    // refused ones included: a refusal can create the timeline too.
    wake = s.deliveryIdle;
    s.deliveryIdle = false;
    admission = s.schedule.admit(productionSlot, anchorNs, unavailable);
    if (admission.ticket.valid()) {
      s.slotProduction[static_cast<std::size_t>(admission.ticket.index)] = productionSlot;
      s.storedAnchorNs[static_cast<std::size_t>(admission.ticket.index)] = anchorNs;
    }
  }
  if (wake) waiter_->wake();  // leave the idle wait early (the wake latches)
  if (!admission.ticket.valid()) return std::nullopt;
  const auto& res = s.slots[static_cast<std::size_t>(admission.ticket.index)];
  return Slot{admission.ticket, res.texture, res.iosurfaceId};
}

void MetalProgramBuffer::commitFrame(const Slot& slot, id<MTLCommandBuffer> commandBuffer,
                                     modules::ProgramFrame frame) {
  auto& s = *shared_;
  // The buffer keeps no graphics preparation lease, no export texture and no
  // thumbnail; it never edits the frame's content after this point.
  frame.releaseGraphicsPreparationLeases();
  frame.sharedTexture = {};
  frame.encoderSharedTexture = {};
  frame.preview = {};
  frame.gpuOwner.reset();  // take()/latest() set it on the copy they hand out
  frame.productionSlot = slot.ticket.slot;
  auto stored = std::make_shared<const modules::ProgramFrame>(std::move(frame));

  std::uint64_t signal = 0;
  id<MTLSharedEvent> hold = nil;
  id<MTLBuffer> holdScratch = nil;
  {
    UnfairLockGuard guard(s.lock);
    signal = ++s.nextSignal;
    hold = s.holdEvent;
    holdScratch = s.holdScratch;
    s.holdEvent = nil;
    s.holdScratch = nil;
  }
  if (hold) {
    // Test seam only. A wait is honoured by the GPU work encoded AFTER it; a
    // trailing wait (or one followed by an empty encoder) was observed not to
    // hold completion, so the wait gates a real 4-byte fill.
    [commandBuffer encodeWaitForEvent:hold value:1];
    id<MTLBlitCommandEncoder> gated = [commandBuffer blitCommandEncoder];
    [gated fillBuffer:holdScratch range:NSMakeRange(0, 4) value:0xAB];
    [gated endEncoding];
  }
  [commandBuffer encodeSignalEvent:s.event value:signal];
  std::shared_ptr<Shared> keep = shared_;
  const ProgramTicket ticket = slot.ticket;
  [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> cb) {
    const std::int64_t now = keep->clock->nowNs();
    const bool ok = cb.status == MTLCommandBufferStatusCompleted;
    UnfairLockGuard guard(keep->lock);
    keep->schedule.gpuCompleted(ticket, now, ok);
    if (ok) keep->schedule.ready(ticket, now);  // S3: no derivatives, GPU-ready is Ready
    keep->completions.fetch_add(1, std::memory_order_release);
  }];

  FramePtr displaced;
  {
    UnfairLockGuard guard(s.lock);
    s.schedule.submitted(ticket, signal, s.clock->nowNs());
    displaced = std::move(s.stored[static_cast<std::size_t>(ticket.index)]);
    s.stored[static_cast<std::size_t>(ticket.index)] = std::move(stored);
  }
  // `displaced` (a frame from this slot's previous use) is destroyed here, unlocked.
}

void MetalProgramBuffer::abandonFrame(const Slot& slot) {
  UnfairLockGuard guard(shared_->lock);
  shared_->schedule.abandon(slot.ticket);
}

void MetalProgramBuffer::deliveryLoop() {
  // Deadline-critical thread. The waiter bounds timer leeway (see
  // SteadyDeliveryWaiter); Task 5's waiter adds the realtime policy.
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  auto& s = *shared_;
  for (;;) {
    const std::int64_t now = waiter_->nowNs();
    const std::uint64_t signalled = s.event.signaledValue;
    ProgramDecision decision;
    FramePtr frame;
    std::int64_t anchor = 0;
    {
      UnfairLockGuard guard(s.lock);
      if (s.stopRequested) break;
      s.schedule.checkWatchdog(now);
      decision = s.schedule.decide(now, signalled);
      s.deliveryIdle = decision.kind == ProgramDecision::Kind::Idle;
      if (decision.kind == ProgramDecision::Kind::Deliver || decision.kind == ProgramDecision::Kind::Miss)
        s.anyDecided = true;
      if (decision.kind == ProgramDecision::Kind::Deliver) {
        const auto index = static_cast<std::size_t>(decision.ticket.index);
        frame = s.stored[index];  // a copy: the slot's field keeps its own reference
        anchor = s.storedAnchorNs[index];
      }
    }
    switch (decision.kind) {
      case ProgramDecision::Kind::Idle:
        waiter_->waitIdle();
        break;
      case ProgramDecision::Kind::Wait:
        waiter_->waitUntil(decision.untilNs);
        break;
      case ProgramDecision::Kind::Miss:
        break;  // counters already moved
      case ProgramDecision::Kind::Deliver: {
        // FIFO entries hold the frame only, never a slot lease (E2).
        Shared::Delivered entry;
        entry.deliverySequence = decision.deliverySequence;
        entry.deliveredAt100ns = now / 100;
        entry.timelineTimestamp100ns = decision.deadlineNs / 100;
        entry.productionSlot = decision.slot;
        entry.productionAnchorNs = anchor;
        entry.ticketIndex = decision.ticket.index;
        bool dropped = false;
        {
          std::lock_guard<std::mutex> guard(s.takeMutex);
          const int cap = static_cast<int>(s.fifo.size());
          if (s.fifoCount == cap) {
            auto& oldest = s.fifo[static_cast<std::size_t>(s.fifoHead)];
            s.bury(std::move(oldest.frame), oldest.ticketIndex);
            s.fifoHead = (s.fifoHead + 1) % cap;
            --s.fifoCount;
            dropped = true;
          }
          const int tail = (s.fifoHead + s.fifoCount) % cap;
          auto& dst = s.fifo[static_cast<std::size_t>(tail)];
          dst = entry;
          dst.frame = frame;
          ++s.fifoCount;
          s.bury(std::move(s.latest.frame), s.latest.ticketIndex);
          s.latest = entry;
          s.latest.frame = std::move(frame);
        }
        s.takeCv.notify_one();
        {
          UnfairLockGuard guard(s.lock);
          if (dropped) s.schedule.countFifoDrop();
          ++s.deliveredPublished;  // counted only once take() can see the frame
          if (s.retainOnDeliverSlot == decision.slot && s.schedule.retain(decision.ticket, ProgramLeaseKind::Display)) {
            s.displayTicket = decision.ticket;
            s.retainOnDeliverSlot = -1;
          }
          s.schedule.release(decision.ticket, ProgramLeaseKind::Delivered);
        }
        break;
      }
    }
  }
}

bool MetalProgramBuffer::latest(modules::ProgramFrame& out) const {
  Shared::Delivered entry;
  {
    std::lock_guard<std::mutex> guard(shared_->takeMutex);
    entry = shared_->latest;
  }
  if (!entry.frame) return false;
  shared_->stamp(out, entry, shared_);
  return true;
}

bool MetalProgramBuffer::take(modules::ProgramFrame& out, int timeoutMs) {
  auto& s = *shared_;
  s.drainGraveyard();
  Shared::Delivered entry;
  {
    std::unique_lock<std::mutex> lock(s.takeMutex);
    if (!s.takeCv.wait_for(lock, std::chrono::milliseconds(timeoutMs < 0 ? 0 : timeoutMs),
                           [&] { return s.fifoCount > 0; }))
      return false;
    const int cap = static_cast<int>(s.fifo.size());
    entry = std::move(s.fifo[static_cast<std::size_t>(s.fifoHead)]);
    s.fifoHead = (s.fifoHead + 1) % cap;
    --s.fifoCount;
  }
  s.stamp(out, entry, shared_);  // the copy happens unlocked
  return true;
}

modules::ProgramBufferDiagnostics MetalProgramBuffer::diagnostics() const {
  auto& s = *shared_;
  core::ProgramScheduleCounters c;
  std::uint64_t delivered = 0;
  bool failed = false, stopRequested = false, stopFinished = false, anyDecided = false;
  {
    UnfairLockGuard guard(s.lock);
    c = s.schedule.counters();
    delivered = s.deliveredPublished;
    failed = s.schedule.failed();
    stopRequested = s.stopRequested;
    stopFinished = s.stopFinished;
    anyDecided = s.anyDecided;
  }
  modules::ProgramBufferDiagnostics d;
  d.requestedFrames = s.depth;
  d.capacity = static_cast<int>(s.slots.size());
  d.occupancy = c.occupancy;
  d.produced = c.submitted;
  d.delivered = delivered;
  d.underruns = c.underruns;
  d.overflows = c.overflows;
  d.deadlineMisses = c.deadlineMisses;
  d.gpuNotReady = c.lateGpuCompletions;
  d.generation = s.generation;
  if (failed) d.status = "failed";
  else if (stopFinished) d.status = "stopped";
  else if (stopRequested) d.status = "stopping";
  else if (anyDecided) d.status = "running";
  else d.status = "priming";
  d.activeFrames = (d.status == "priming" || d.status == "running") ? s.depth : 0;
  return d;
}

void MetalProgramBuffer::beginStop() {
  {
    UnfairLockGuard guard(shared_->lock);
    shared_->schedule.stop();
    shared_->stopRequested = true;
  }
  waiter_->wake();
}

void MetalProgramBuffer::finishStop() {
  std::lock_guard<std::mutex> joinGuard(stopMutex_);
  if (delivery_.joinable()) delivery_.join();
  UnfairLockGuard guard(shared_->lock);
  shared_->stopFinished = true;
}

void MetalProgramBuffer::stop() {
  if (!shared_) return;
  beginStop();
  finishStop();
}

bool MetalProgramBuffer::matches(int width, int height, int depth) const {
  return width == shared_->width && height == shared_->height &&
         core::normalizeProgramBufferDepth(depth) == shared_->depth;
}

int MetalProgramBuffer::slotCount() const { return static_cast<int>(shared_->slots.size()); }

std::size_t MetalProgramBuffer::slotBytes() const {
  if (shared_->slots.empty() || !shared_->slots[0].surface) return 0;
  return IOSurfaceGetAllocSize(shared_->slots[0].surface);
}

namespace {
std::mutex& waiterFactoryMutex() {
  static std::mutex mutex;
  return mutex;
}
std::function<std::unique_ptr<core::IProgramDeliveryWaiter>()>& waiterFactory() {
  static std::function<std::unique_ptr<core::IProgramDeliveryWaiter>()> factory;
  return factory;
}
}  // namespace

std::unique_ptr<core::IProgramDeliveryWaiter> makeProgramDeliveryWaiter() {
  std::function<std::unique_ptr<core::IProgramDeliveryWaiter>()> factory;
  {
    std::lock_guard<std::mutex> guard(waiterFactoryMutex());
    factory = waiterFactory();
  }
  if (factory) {
    if (auto waiter = factory()) return waiter;
  }
  return core::makeSteadyDeliveryWaiter();
}

// ---- test seam ----

bool MetalProgramBufferTestAccess::waitForCompletions(MetalProgramBuffer& buffer, std::uint64_t count, int timeoutMs) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (;;) {
    if (buffer.shared_->completions.load(std::memory_order_acquire) >= count) return true;
    if (std::chrono::steady_clock::now() >= until) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
}

void MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest(
    std::function<std::unique_ptr<core::IProgramDeliveryWaiter>()> factory) {
  std::lock_guard<std::mutex> guard(waiterFactoryMutex());
  waiterFactory() = std::move(factory);
}

std::function<void()> MetalProgramBufferTestAccess::holdGpu(MetalProgramBuffer& buffer) {
  id<MTLSharedEvent> event = [buffer.shared_->device newSharedEvent];
  id<MTLBuffer> scratch = [buffer.shared_->device newBufferWithLength:16 options:MTLResourceStorageModeShared];
  {
    UnfairLockGuard guard(buffer.shared_->lock);
    buffer.shared_->holdEvent = event;
    buffer.shared_->holdScratch = scratch;
  }
  return [event] { event.signaledValue = 1; };
}

void MetalProgramBufferTestAccess::armRetainOnDeliver(MetalProgramBuffer& buffer, std::int64_t productionSlot) {
  UnfairLockGuard guard(buffer.shared_->lock);
  buffer.shared_->retainOnDeliverSlot = productionSlot;
}

void MetalProgramBufferTestAccess::releaseDelivered(MetalProgramBuffer& buffer, std::int64_t productionSlot) {
  UnfairLockGuard guard(buffer.shared_->lock);
  auto& s = *buffer.shared_;
  if (s.displayTicket.valid() && s.displayTicket.slot == productionSlot) {
    s.schedule.release(s.displayTicket, ProgramLeaseKind::Display);
    s.displayTicket = ProgramTicket{};
  }
}

std::thread::id MetalProgramBufferTestAccess::deliveryThreadId(MetalProgramBuffer& buffer) {
  return buffer.deliveryId_;
}

std::uint32_t MetalProgramBufferTestAccess::centerPixel(MetalProgramBuffer& buffer, std::int64_t productionSlot) {
  auto& s = *buffer.shared_;
  int index = -1;
  {
    UnfairLockGuard guard(s.lock);
    for (std::size_t i = 0; i < s.slotProduction.size(); ++i)
      if (s.slotProduction[i] == productionSlot) index = static_cast<int>(i);
  }
  if (index < 0) return 0;
  std::uint8_t px[4] = {};
  [s.slots[static_cast<std::size_t>(index)].texture
      getBytes:px
   bytesPerRow:4
    fromRegion:MTLRegionMake2D(static_cast<NSUInteger>(s.width / 2), static_cast<NSUInteger>(s.height / 2), 1, 1)
   mipmapLevel:0];
  return static_cast<std::uint32_t>(px[0]) | (static_cast<std::uint32_t>(px[1]) << 8) |
         (static_cast<std::uint32_t>(px[2]) << 16) | (static_cast<std::uint32_t>(px[3]) << 24);
}

IOSurfaceRef MetalProgramBufferTestAccess::surface(MetalProgramBuffer& buffer, int index) {
  auto& s = *buffer.shared_;
  if (index < 0 || index >= static_cast<int>(s.slots.size())) return nullptr;
  return s.slots[static_cast<std::size_t>(index)].surface;
}

}  // namespace corevideo::compositor

#endif
