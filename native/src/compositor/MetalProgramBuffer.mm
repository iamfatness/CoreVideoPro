// MetalProgramBuffer: see MetalProgramBuffer.h. The schedule rules live in
// core::ProgramBufferSchedule; this file owns the Metal resources, the
// delivery thread and the take()/latest() hand-off.

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL

#include "compositor/MetalProgramBuffer.h"
#include "compositor/MetalProgramBufferTestAccess.h"
#include "core/BoundedAsyncLog.h"
#include "core/MachDeliveryWaiter.h"

#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <os/lock.h>
#include <pthread.h>
#include <pthread/qos.h>

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace corevideo::compositor {

namespace {

using core::ProgramBufferSchedule;
using core::ProgramDecision;
using core::ProgramLeaseKind;
using core::ProgramMissReason;
using core::ProgramTicket;
using FramePtr = std::shared_ptr<const modules::ProgramFrame>;

// Capacity is at most 64 (schedule bound), so the graveyard is at most 128.
constexpr int kMaxGraveyard = 128;

// Host-sleep log key before any sleep was logged.
constexpr std::int64_t kNoSleepLogged = std::numeric_limits<std::int64_t>::min();

// finishStop()'s bound on command buffers still in flight (spec: up to 2 s).
constexpr auto kStopGpuWait = std::chrono::seconds(2);

// Test observation: completion handlers that ran after their buffer's stop()
// had returned (MetalProgramBufferTestAccess::lateHandlerRuns).
std::atomic<std::uint64_t> g_lateHandlerRuns{0};
// Test observation: successful create() calls (MetalProgramBufferTestAccess::buffersCreated).
std::atomic<std::uint64_t> g_buffersCreated{0};
// Test observers (MetalProgramBufferTestAccess::setFrameObserversForTest):
// called on every frame copy handed out (stamp) and every stored frame's
// destruction. Null outside native/tests.
std::atomic<void (*)()> g_onStamp{nullptr};
std::atomic<void (*)()> g_onFrameDestroy{nullptr};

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
    // Stage 2 Task 8 (review round 1): the recording derivative travels with the
    // FIFO entry only (never latest/displayed/the export mailbox), moved out of
    // the slot's store at Deliver.
    std::shared_ptr<const void> recording;
  };

  Shared(int depth, int capacity) : schedule(depth, capacity) {}
  ~Shared() {
    // Releases Metal objects only; never joins anything.
    for (auto& slot : slots) {
      slot.texture = nil;
      if (slot.surface) CFRelease(slot.surface);
      slot.surface = nullptr;
    }
    displayTexture = nil;
    displayQueue = nil;
    if (displaySurface) CFRelease(displaySurface);
    displaySurface = nullptr;
  }

  id<MTLDevice> device = nil;
  id<MTLSharedEvent> event = nil;
  // THE one clock (review carry b): completion stamps, submission stamps and
  // the delivery thread's decisions all read it, so a waiter on another clock
  // domain (Task 5) can never make an on-time completion look late. Shared so
  // a completion handler that outlives the buffer can still read it.
  std::shared_ptr<core::IProgramDeliveryWaiter> clock;
  std::vector<SlotResource> slots;
  std::shared_ptr<MetalRecordingPool> recordingPool;  // Stage 2 Task 8; immutable after create()
  int depth = 3;
  int width = 0, height = 0;
  std::uint64_t generation = 0;

  // ---- guarded by `lock` (the leaf lock) ----
  os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
  ProgramBufferSchedule schedule;
  std::vector<FramePtr> stored;               // per ticket index: the committed frame
  // Stage 2 Task 8 (review round 1): per ticket index, the committed frame's
  // recording derivative, kept OUT of `stored` so a slot waiting for reuse pins
  // no pool buffer. Moved (never copied, never destroyed) into the FIFO entry at
  // Deliver; moved to the graveyard at a Miss.
  std::vector<std::shared_ptr<const void>> storedRecording;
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
  std::uint64_t sequenceBase = 0;              // resize: the predecessor's deliveries
  std::atomic<std::uint64_t> completions{0};  // completion handlers finished (test observation)
  std::atomic<bool> failNextCompletion{false};  // test seam (spec 6.15): one-shot GPU error
  id<MTLSharedEvent> holdEvent = nil;         // test seam, one-shot
  id<MTLBuffer> holdScratch = nil;            // test seam: the gated work's target
  std::int64_t retainOnDeliverSlot = -1;      // test seam
  std::atomic<bool> holdPublish{false};       // test seam: delivery thread pauses after a Deliver decision
  std::atomic<bool> publishHeld{false};       // test seam: it is paused there
  ProgramTicket displayTicket;                // test seam: the Display-leased ticket
  core::WakeLatenessStats wake;               // delivery-thread wake lateness (Task 5)
  // Display export (Stage 2 Task 3), guarded by `lock`. exportBusy is true from
  // the delivery thread's Display retain until the export thread's release.
  bool exportBusy = false;
  std::uint64_t displayBusy = 0;            // a Deliver found the export busy (Windows meaning; export only)
  std::uint64_t displayExported = 0;        // exports that completed
  std::uint64_t displayExportFailures = 0;  // exports that failed (or never reached the GPU)
  std::uint64_t displayExportTimeouts = 0;  // copies still running when the export's wait ran out (R-B2)
  // Task 7 review round 1 (I1): offers are counted in the same lock section as
  // the exported-or-busy decision, so settled <= offered in every snapshot; an
  // export a stop abandons is counted once, so a resize settles every offer.
  std::uint64_t displayOffered = 0;         // a Deliver offered its slot to the export
  std::uint64_t displayExportAbandoned = 0;  // abandoned at stop (mailbox, test pause, or late on the GPU)
  // Review round 2 (Minor C), guarded by `lock`: set when the adapter took the
  // final totals; a later abandon goes to lateAbandonSink (set at create()).
  bool totalsFinal = false;
  std::shared_ptr<std::atomic<std::uint64_t>> lateAbandonSink;
  void countAbandonLocked() {
    if (totalsFinal && lateAbandonSink) lateAbandonSink->fetch_add(1, std::memory_order_relaxed);
    else ++displayExportAbandoned;
  }
  // Monitor image (Stage 2 Task 5; review round 1, R-B1), guarded by `lock`.
  // monitorTicket is the NEWEST delivered slot (the one a new read samples).
  // Readers are counted PER TICKET, and monitorHeld[i] is the ticket whose
  // Monitor lease the monitor logic holds at index i (invalid: none). A Deliver
  // always moves monitorTicket; the old ticket's lease is released at once if
  // it has no reader, else by its last endMonitorRead. Both vectors are sized
  // to the slot count at create() and never reallocated.
  bool monitorLease = false;                // immutable after create()
  ProgramTicket monitorTicket;
  std::vector<int> monitorReaders;          // per ticket index
  std::vector<ProgramTicket> monitorHeld;   // per ticket index
  std::uint64_t monitorReadBusy = 0;        // a Deliver found a read in flight on the old slot
  std::uint64_t monitorOverReleases = 0;    // an endMonitorRead with no read counted (must stay 0)
  std::uint64_t monitorSequence = 0;
  std::int64_t monitorFrameNumber = 0;
  std::int64_t monitorDeliveredAt100ns = 0;
  std::uint64_t hostSleepsObserved = 0;       // detector fires (test observation)
  // Host-sleep detection state (review fix 2): shared by the delivery loop and
  // beginStop(), so a sleep is observed once per buffer whichever sees it first.
  core::SleepDiscontinuityDetector sleepDetector;
  std::int64_t hostSleepPendingGapNs = 0;     // (continuous - absolute) after the last pending sleep
  // Host sleeps detected but not yet logged (Task 5), summed until the next flush.
  std::uint64_t hostSleepPendingEvents = 0;
  std::int64_t hostSleepPendingNs = 0;
  std::int64_t hostSleepPendingSlots = 0;
  std::atomic<bool> hostSleepLogPending{false};  // cheap check before taking the lock
  std::atomic<bool> policyLogged{false};         // review fix 3: refused policy logged once

  // Outside every lock: a host-clock sample and now() that agree. A sleep that
  // lands between the host read and now() would otherwise be decided by that
  // pass under ordinary reasons (review fix 1), so the host clocks are read
  // again after now() and the triple is retaken if the (continuous - absolute)
  // gap moved by a sleep's worth in between. A sleep is a rare event; a few
  // retries bound it. False: this waiter has no host clocks.
  bool sampleHostClocks(core::HostClockSample& host, std::int64_t& now) {
    for (int attempt = 0;; ++attempt) {
      core::HostClockSample before;
      if (!clock->hostClocks(before)) {
        now = clock->nowNs();
        return false;
      }
      now = clock->nowNs();
      if (!clock->hostClocks(host)) return false;
      const std::int64_t moved =
          core::SleepDiscontinuityDetector::gapOf(host.absoluteTicks, host.continuousTicks, host.timebase) -
          core::SleepDiscontinuityDetector::gapOf(before.absoluteTicks, before.continuousTicks, before.timebase);
      if (moved < core::SleepDiscontinuityDetector::kMinJumpNs || attempt >= 3) return true;
    }
  }

  // Under `lock`: feeds the detector and, on a sleep, makes exactly one of the
  // two schedule calls (fixed by kSteadyClockAdvancesDuringSleep) and queues the
  // log line. Returns whether a sleep was observed.
  bool observeHostSleepLocked(const core::HostClockSample& host, std::int64_t now) {
    if (!sleepDetector.observe(host.absoluteTicks, host.continuousTicks, host.timebase)) return false;
    const std::int64_t sleptNs = sleepDetector.lastJumpNs();
    const std::int64_t slots = core::hostSleepSlotsAt60Hz(sleptNs);
    if constexpr (core::kSteadyClockAdvancesDuringSleep) {
      schedule.relabelHostSleep(now - sleptNs, now);  // Outcome A: takeDue skips them; this names them
    } else {
      schedule.countUnskippedHostSleep(slots);  // Outcome B: nothing skipped in the steady domain
    }
    ++hostSleepsObserved;
    ++hostSleepPendingEvents;
    hostSleepPendingNs += sleptNs;
    hostSleepPendingSlots += slots;
    hostSleepPendingGapNs = sleepDetector.gapNs();
    hostSleepLogPending.store(true, std::memory_order_release);
    return true;
  }

  // Any thread except the delivery thread: one line if the waiter's
  // time-constraint policy was refused.
  // Once per Program (the adapter's shared keys: once per process), not once
  // per generation.
  void flushPolicyLog() {
    if (policyLogged.load(std::memory_order_acquire)) return;
    int code = 0;
    if (!clock->realtimePolicyRefused(code) || policyLogged.exchange(true)) return;
    if (logKeysNow()->policyRefusalLogged.exchange(true, std::memory_order_acq_rel)) return;
    emit("[program-buffer] realtime-policy refused kern_return=" + std::to_string(code));
  }

  std::shared_ptr<MetalProgramBuffer::LogKeys> logKeysNow() {
    std::lock_guard<std::mutex> guard(logMutex);
    return logKeys;
  }

  // ---- command buffers committed with a handler that has not run yet ----
  std::mutex flightMutex;
  std::condition_variable flightCv;
  int inFlight = 0;
  bool stopWaited = false;               // finishStop's GPU wait ran (guarded by flightMutex)
  int quarantined = 0;                   // in flight when that wait gave up (guarded by flightMutex)
  std::atomic<bool> stopReturned{false};  // finishStop has returned at least once

  // ---- log lines this buffer emitted (never on the delivery thread) ----
  std::atomic<bool> failureLogged{false};
  std::mutex logMutex;
  std::vector<std::string> logLines;  // test observation, bounded
  // The post-sleep gap of the last host sleep logged by any generation sharing
  // this key (MetalProgramBuffer::shareHostSleepLogKey). Guarded by logMutex.
  std::shared_ptr<MetalProgramBuffer::LogKeys> logKeys = std::make_shared<MetalProgramBuffer::LogKeys>();
  std::thread::id lastLogThread;

  void emit(const std::string& line) {
    ::corevideo::core::nativeLogf("%s\n", line.c_str());
    std::lock_guard<std::mutex> guard(logMutex);
    if (logLines.size() < 64) logLines.push_back(line);  // test observation, bounded (one line per host sleep)
    lastLogThread = std::this_thread::get_id();
  }

  // Any thread except the delivery thread: one line per detected host sleep.
  void flushHostSleepLog() {
    if (!hostSleepLogPending.load(std::memory_order_acquire)) return;
    std::uint64_t events = 0;
    std::int64_t sleptNs = 0, slots = 0, gapNs = 0;
    {
      UnfairLockGuard guard(lock);
      events = hostSleepPendingEvents;
      sleptNs = hostSleepPendingNs;
      slots = hostSleepPendingSlots;
      gapNs = hostSleepPendingGapNs;
      hostSleepPendingEvents = 0;
      hostSleepPendingNs = 0;
      hostSleepPendingSlots = 0;
      hostSleepLogPending.store(false, std::memory_order_release);
    }
    if (events == 0) return;  // another thread logged it first
    {
      // Once per sleep, not once per generation: another generation of this
      // Program that observed the same sleep saw the same post-sleep gap. The
      // key only moves forward (compare-exchange), so two generations flushing
      // at once log once, and an older sleep flushed after a newer one was
      // logged prints nothing. Gaps are >= 0, so the subtraction cannot overflow.
      const std::shared_ptr<MetalProgramBuffer::LogKeys> keys = logKeysNow();
      std::int64_t last = keys->lastSleepGapNs.load(std::memory_order_acquire);
      for (;;) {
        if (last != kNoSleepLogged && gapNs - last < core::SleepDiscontinuityDetector::kMinJumpNs) return;
        if (keys->lastSleepGapNs.compare_exchange_weak(last, gapNs, std::memory_order_acq_rel)) break;
      }
    }
    char line[160];
    std::snprintf(line, sizeof(line), "[program-buffer] host-sleep slept_ns=%lld slots=%lld outcome=%s",
                  static_cast<long long>(sleptNs), static_cast<long long>(slots),
                  core::kSteadyClockAdvancesDuringSleep ? "A" : "B");
    if (events > 1) {
      // Several sleeps between two polls: still one line, with the sum and the count.
      char suffix[48];
      std::snprintf(suffix, sizeof(suffix), " sleeps=%llu", static_cast<unsigned long long>(events));
      emit(std::string(line) + suffix);
      return;
    }
    emit(line);
  }

  // Any thread except the delivery thread (which never logs or formats): the
  // first caller after a failure emits its one line.
  void flushFailureLog() {
    if (failureLogged.load(std::memory_order_acquire)) return;
    core::ProgramFailure failure = core::ProgramFailure::None;
    std::int64_t slot = -1;
    {
      UnfairLockGuard guard(lock);
      failure = schedule.failure();
      slot = schedule.failureSlot();
    }
    if (failure == core::ProgramFailure::None || failureLogged.exchange(true)) return;
    const char* stage = failure == core::ProgramFailure::GpuError     ? "gpu-error"
                        : failure == core::ProgramFailure::GpuTimeout ? "gpu-timeout"
                                                                      : "internal";
    char line[160];
    std::snprintf(line, sizeof(line), "[program-buffer-failure] stage=%s generation=%llu slot=%lld", stage,
                  static_cast<unsigned long long>(generation), static_cast<long long>(slot));
    emit(line);
  }

  // ---- display export resources (Stage 2 Task 3); immutable after create() ----
  bool displayExport = false;
  IOSurfaceRef displaySurface = nullptr;  // GLOBAL: the shell looks it up by id
  id<MTLTexture> displayTexture = nil;
  std::uint32_t displayIosurfaceId = 0;
  id<MTLCommandQueue> displayQueue = nil;  // the export's own queue, never the render queue
  std::atomic<bool> exportStopFlag{false};   // set by finishStop after the delivery join
  std::atomic<bool> holdExport{false};       // test seam: pause before the next blit
  std::atomic<bool> failNextExport{false};   // test seam: next export fails
  std::atomic<int> exportTimeoutMs{2000};    // the export thread's wait for one copy (test seam may shorten it)
  id<MTLSharedEvent> holdBlitEvent = nil;    // test seam, one-shot (guarded by `lock`): the next copy waits on it

  // ---- guarded by `takeMutex` ----
  mutable std::mutex takeMutex;
  std::condition_variable takeCv;
  std::vector<Delivered> fifo;  // ring of deliveredFifoCapacity(depth)
  int fifoHead = 0, fifoCount = 0;
  Delivered latest;
  std::vector<FramePtr> graveyard;  // ring of 2 * capacity; drained by beginFrame and take()
  int graveCount = 0;
  // Task 8: recording derivatives displaced on the delivery thread (a FIFO
  // overflow, a missed slot), released by drainGraveyard on another thread.
  std::vector<std::shared_ptr<const void>> recordingGraveyard;
  int recordingGraveCount = 0;
  std::vector<FramePtr> parked;     // release-build fallback when the graveyard is full
  // Display export (Stage 2 Task 3). The mailbox is filled only by the delivery
  // thread, only while the export is idle (so it is always empty then: nothing
  // is overwritten, no frame dies on the delivery thread), and emptied by the
  // export thread. `displayed` is written only by the export thread.
  struct ExportJob {
    ProgramTicket ticket;
    Delivered entry;
    bool full = false;
  };
  ExportJob exportMailbox;
  Delivered displayed;          // the frame whose pixels the display surface holds
  bool exportStop = false;      // finishStop: no entry can arrive any more
  std::condition_variable exportCv;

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

  // Delivery thread, under takeMutex: a recording derivative is never released
  // here (the bound is 2 x capacity, one per FIFO overflow or miss between drains).
  void buryRecording(std::shared_ptr<const void>&& p) {
    if (!p) return;
    if (recordingGraveCount < static_cast<int>(recordingGraveyard.size())) {
      recordingGraveyard[static_cast<std::size_t>(recordingGraveCount++)] = std::move(p);
      return;
    }
    assert(false && "MetalProgramBuffer recording graveyard full: the bound is by construction");
    new std::shared_ptr<const void>(std::move(p));  // leak rather than release on this thread
  }

  // Any thread but the delivery thread: destroys displaced frames after unlocking.
  void drainGraveyard() {
    std::array<FramePtr, kMaxGraveyard> local;
    std::array<std::shared_ptr<const void>, kMaxGraveyard> localRecording;
    int n = 0;
    {
      std::lock_guard<std::mutex> guard(takeMutex);
      for (int i = 0; i < graveCount; ++i) local[static_cast<std::size_t>(n++)] = std::move(graveyard[i]);
      graveCount = 0;
      for (int i = 0; i < recordingGraveCount && i < kMaxGraveyard; ++i)
        localRecording[static_cast<std::size_t>(i)] = std::move(recordingGraveyard[i]);
      recordingGraveCount = 0;
      for (auto& p : parked)
        if (p && n < kMaxGraveyard) local[static_cast<std::size_t>(n++)] = std::move(p);
    }
    // `local` destroys the frames here, outside every lock.
  }

  // Under `lock`: releases the Monitor lease the monitor logic holds at `index`.
  void releaseMonitorLocked(int index) {
    auto& held = monitorHeld[static_cast<std::size_t>(index)];
    if (!held.valid()) return;
    schedule.release(held, ProgramLeaseKind::Monitor);
    held = ProgramTicket{};
  }

  // Export thread (Stage 2 Task 3; review round 1, R-B2). Encodes and commits
  // the copy of the job's slot into the display texture. On commit the job
  // belongs to the copy's COMPLETION HANDLER, which is the one place that
  // publishes it as `displayed`, releases its Display lease and marks the
  // export idle, however late it runs: a copy that outlives the export's wait
  // keeps its slot leased (never rewritten under it) and the export busy (no
  // second copy races it into the display texture). The handler holds `self`
  // (Shared), never the buffer. Returns false when nothing reached the GPU; the
  // caller then releases. `done` is signalled by the handler.
  bool commitBlit(const std::shared_ptr<Shared>& self, ExportJob&& job, dispatch_semaphore_t done) {
    @autoreleasepool {
      id<MTLCommandBuffer> commandBuffer = [displayQueue commandBuffer];
      if (!commandBuffer) return false;
      id<MTLSharedEvent> hold = nil;
      {
        UnfairLockGuard guard(lock);
        hold = holdBlitEvent;
        holdBlitEvent = nil;
      }
      // Test seam only: the copy (real work after the wait) is held on the GPU.
      if (hold) [commandBuffer encodeWaitForEvent:hold value:1];
      id<MTLBlitCommandEncoder> blit = [commandBuffer blitCommandEncoder];
      [blit copyFromTexture:slots[static_cast<std::size_t>(job.ticket.index)].texture toTexture:displayTexture];
      [blit endEncoding];
      auto owned = std::make_shared<ExportJob>(std::move(job));
      // A block captures a C++ REFERENCE by reference: copy it, so the handler
      // owns Shared even after the export thread (and its `self`) is gone.
      std::shared_ptr<Shared> keep = self;
      [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        const std::shared_ptr<Shared>& self = keep;
        const bool injected = self->failNextExport.exchange(false, std::memory_order_acq_rel);
        const bool ok = cb.status == MTLCommandBufferStatusCompleted && !injected;
        // After finishStop asked the export to stop, a late copy publishes
        // nothing and counts nothing (abandoned, like an entry never blitted).
        const bool stopping = self->exportStopFlag.load(std::memory_order_acquire);
        if (ok && !stopping) {
          std::lock_guard<std::mutex> guard(self->takeMutex);
          std::swap(self->displayed, owned->entry);  // the displaced frame leaves in `owned`
        }
        {
          UnfairLockGuard guard(self->lock);
          if (!stopping) {
            if (ok) ++self->displayExported;
            else ++self->displayExportFailures;
          } else {
            self->countAbandonLocked();  // counted once; publishes nothing
          }
          // The one release of this Display lease (header: LEASE INVARIANT).
          self->schedule.release(owned->ticket, ProgramLeaseKind::Display);
          self->exportBusy = false;
        }
        {
          std::lock_guard<std::mutex> guard(self->flightMutex);
          --self->inFlight;
        }
        self->flightCv.notify_all();
        dispatch_semaphore_signal(done);
        // The displaced (or abandoned) frame dies here, on a Metal thread, unlocked;
        // the block keeps only an empty job.
        { ExportJob dying = std::move(*owned); }
      }];
      {
        // Counted in flight like a Program command buffer, so finishStop's
        // bounded wait covers a copy that is still running and quarantines it.
        std::lock_guard<std::mutex> guard(flightMutex);
        ++inFlight;
      }
      [commandBuffer commit];
      return true;
    }
  }

  void exportLoop(const std::shared_ptr<Shared>& self) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    for (;;) {
      ExportJob job;
      {
        std::unique_lock<std::mutex> guard(takeMutex);
        exportCv.wait(guard, [&] { return exportMailbox.full || exportStop; });
        if (!exportMailbox.full) return;  // stopping with nothing held
        job = std::move(exportMailbox);
        exportMailbox = ExportJob{};
      }
      // Test seam only: pause before the blit; a stop abandons the pause.
      while (holdExport.load(std::memory_order_acquire) && !exportStopFlag.load(std::memory_order_acquire))
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      const bool stopping = exportStopFlag.load(std::memory_order_acquire);
      const ProgramTicket ticket = job.ticket;
      // One semaphore per export: a late signal can never be taken as the next export's.
      dispatch_semaphore_t done = dispatch_semaphore_create(0);
      if (stopping || !commitBlit(self, std::move(job), done)) {
        // Nothing reached the GPU: this thread is the one release.
        UnfairLockGuard guard(lock);
        if (!stopping) ++displayExportFailures;
        else countAbandonLocked();  // abandoned at stop: not a failure, counted once
        schedule.release(ticket, ProgramLeaseKind::Display);
        exportBusy = false;
        continue;  // `job` (never displayed) dies here, unlocked
      }
      // Bounded wait, for the count only: the handler releases. A stop ends the wait early.
      const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(exportTimeoutMs.load());
      bool completed = false;
      while (!completed && !exportStopFlag.load(std::memory_order_acquire)) {
        completed = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC)) == 0;
        if (!completed && std::chrono::steady_clock::now() >= until) {
          UnfairLockGuard guard(lock);
          ++displayExportTimeouts;  // the copy keeps its lease and the export stays busy until it completes
          break;
        }
      }
    }
  }

  static MetalProgramBuffer::DeliveredRef toRef(Delivered&& entry, const std::shared_ptr<Shared>& self) {
    MetalProgramBuffer::DeliveredRef ref;
    ref.frame = std::move(entry.frame);
    ref.owner = self;
    ref.deliverySequence = entry.deliverySequence;
    ref.deliveredAt100ns = entry.deliveredAt100ns;
    ref.timelineTimestamp100ns = entry.timelineTimestamp100ns;
    ref.productionSlot = entry.productionSlot;
    ref.productionAnchorNs = entry.productionAnchorNs;
    ref.recording = std::move(entry.recording);
    return ref;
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
  shared->recordingGraveyard.resize(static_cast<std::size_t>(2 * capacity));
  shared->storedRecording.resize(static_cast<std::size_t>(capacity));
  shared->parked.resize(static_cast<std::size_t>(capacity));
  shared->slots.resize(static_cast<std::size_t>(capacity));
  shared->monitorReaders.assign(static_cast<std::size_t>(capacity), 0);
  shared->monitorHeld.assign(static_cast<std::size_t>(capacity), ProgramTicket{});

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
    if (config.displayExport) {
      // GLOBAL (deprecated, but REQUIRED for the shell's IOSurfaceLookup by id:
      // the same rule as the adapter's ensureTarget). One per generation (G1).
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      NSDictionary* properties = @{
        (__bridge NSString*)kIOSurfaceWidth : @(config.width),
        (__bridge NSString*)kIOSurfaceHeight : @(config.height),
        (__bridge NSString*)kIOSurfaceBytesPerElement : @4,
        (__bridge NSString*)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
        (__bridge NSString*)kIOSurfaceIsGlobal : @YES,
      };
#pragma clang diagnostic pop
      shared->displaySurface = IOSurfaceCreate((__bridge CFDictionaryRef)properties);
      if (!shared->displaySurface) {
        error = "IOSurfaceCreate failed for the Program display surface";
        return nullptr;
      }
      shared->displayIosurfaceId = IOSurfaceGetID(shared->displaySurface);
      MTLTextureDescriptor* desc =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                             width:static_cast<NSUInteger>(config.width)
                                                            height:static_cast<NSUInteger>(config.height)
                                                         mipmapped:NO];
      desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
      desc.storageMode = MTLStorageModeShared;
      shared->displayTexture = [device newTextureWithDescriptor:desc iosurface:shared->displaySurface plane:0];
      shared->displayQueue = [device newCommandQueue];
      if (!shared->displayTexture || !shared->displayQueue) {
        error = "Program display export resources unavailable";
        return nullptr;
      }
      shared->displayExport = true;
      shared->lateAbandonSink = config.lateAbandonSink;
    }
    shared->monitorLease = config.monitorLease;
    if (config.recordingPool) {
      shared->recordingPool = MetalRecordingPool::create(device, config.width, config.height,
                                                         core::recordingPoolCapacity(depth), error);
      if (!shared->recordingPool) {
        error = "Program recording pool: " + error;
        return nullptr;
      }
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
  // Holds Shared (never the buffer); joined by finishStop() after the delivery thread.
  if (buffer->shared_->displayExport)
    buffer->export_ = std::thread([shared = buffer->shared_] { shared->exportLoop(shared); });
  g_buffersCreated.fetch_add(1, std::memory_order_relaxed);
  return buffer;
}

MetalProgramBuffer::~MetalProgramBuffer() {
  stop();
  if (!shared_) return;
  // Break every remaining frame reference on this thread. Shared itself may
  // outlive us (completion handlers in flight, frames handed out via gpuOwner).
  std::vector<FramePtr> stored;
  Shared::Delivered latest, displayed, mailbox;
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
    displayed = std::move(shared_->displayed);
    mailbox = std::move(shared_->exportMailbox.entry);  // empty after finishStop; defensive
  }
  shared_->drainGraveyard();
}

std::optional<MetalProgramBuffer::Slot> MetalProgramBuffer::beginFrame(std::int64_t productionSlot,
                                                                       std::int64_t anchorNs) {
  auto& s = *shared_;
  s.drainGraveyard();
  s.flushFailureLog();
  s.flushHostSleepLog();
  s.flushPolicyLog();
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
  // Task 8 (review round 1): the derivative is held beside the stored frame.
  std::shared_ptr<const void> recording = std::move(frame.recordingPixelBuffer);
  // A plain deleter plus the test observer (null in production).
  FramePtr stored(new modules::ProgramFrame(std::move(frame)), [](const modules::ProgramFrame* p) {
    if (auto observe = g_onFrameDestroy.load(std::memory_order_acquire)) observe();
    delete p;
  });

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
  // The handler holds Shared, never the buffer: it may run after the buffer is
  // destroyed (finishStop's wait is bounded), and then touches only Shared.
  std::shared_ptr<Shared> keep = shared_;
  const ProgramTicket ticket = slot.ticket;
  {
    std::lock_guard<std::mutex> guard(s.flightMutex);
    ++s.inFlight;
  }
  [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> cb) {
    const std::int64_t now = keep->clock->nowNs();
    const bool injected = keep->failNextCompletion.exchange(false, std::memory_order_acq_rel);
    const bool ok = cb.status == MTLCommandBufferStatusCompleted && !injected;
    {
      UnfairLockGuard guard(keep->lock);
      keep->schedule.gpuCompleted(ticket, now, ok);
      if (ok) keep->schedule.ready(ticket, now);  // S3: no derivatives, GPU-ready is Ready
    }
    if (!ok) keep->flushFailureLog();  // a Metal completion thread, never the delivery thread
    if (keep->stopReturned.load(std::memory_order_acquire))
      g_lateHandlerRuns.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> guard(keep->flightMutex);
      --keep->inFlight;
    }
    keep->flightCv.notify_all();
    keep->completions.fetch_add(1, std::memory_order_release);
  }];

  FramePtr displaced;
  std::shared_ptr<const void> displacedRecording;
  {
    UnfairLockGuard guard(s.lock);
    s.schedule.submitted(ticket, signal, s.clock->nowNs());
    displaced = std::move(s.stored[static_cast<std::size_t>(ticket.index)]);
    s.stored[static_cast<std::size_t>(ticket.index)] = std::move(stored);
    displacedRecording = std::move(s.storedRecording[static_cast<std::size_t>(ticket.index)]);
    s.storedRecording[static_cast<std::size_t>(ticket.index)] = std::move(recording);
  }
  // `displaced` (a frame from this slot's previous use) and any derivative it
  // left (normally none: it moved out at Deliver or Miss) are released here,
  // unlocked, on the render thread.
}

void MetalProgramBuffer::abandonFrame(const Slot& slot) {
  UnfairLockGuard guard(shared_->lock);
  shared_->schedule.abandon(slot.ticket);
}

void MetalProgramBuffer::refuseSlot(std::int64_t productionSlot) {
  auto& s = *shared_;
  bool wake = false;
  {
    UnfairLockGuard guard(s.lock);
    wake = s.deliveryIdle;
    s.deliveryIdle = false;
    s.schedule.refuse(productionSlot, core::ProgramAdmitRefusal::GenerationChange);
  }
  if (wake) waiter_->wake();
}

bool MetalProgramBuffer::hostSleepWindow(std::int64_t& fromNs, std::int64_t& toNs) const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->schedule.pendingHostSleep(fromNs, toNs);
}

std::shared_ptr<MetalProgramBuffer::LogKeys> MetalProgramBuffer::makeLogKeys() { return std::make_shared<LogKeys>(); }

void MetalProgramBuffer::shareLogKeys(std::shared_ptr<LogKeys> keys) {
  if (!keys) return;
  std::lock_guard<std::mutex> guard(shared_->logMutex);
  shared_->logKeys = std::move(keys);
}

void MetalProgramBuffer::inheritFromPredecessor(std::int64_t firstSlot, std::int64_t anchorNs,
                                                const core::ProgramLostSlot* lost, std::size_t lostCount,
                                                std::uint64_t deliverySequenceBase, std::int64_t hostSleepFromNs,
                                                std::int64_t hostSleepToNs) {
  auto& s = *shared_;
  bool wake = false;
  {
    UnfairLockGuard guard(s.lock);
    s.sequenceBase = deliverySequenceBase;
    s.schedule.inheritLostSlots(firstSlot, anchorNs, lost, lostCount);
    // Before the delivery thread can decide them (same lock section).
    if (hostSleepToNs >= hostSleepFromNs) s.schedule.relabelHostSleep(hostSleepFromNs, hostSleepToNs);
    wake = s.deliveryIdle;  // the timeline may exist now: leave the idle wait
    s.deliveryIdle = false;
  }
  if (wake) waiter_->wake();
}

std::size_t MetalProgramBuffer::lostAtStop(core::ProgramLostSlot* out, std::size_t max) const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->schedule.lostAtStop(out, max);
}

int MetalProgramBuffer::quarantinedAtStop() const {
  std::lock_guard<std::mutex> guard(shared_->flightMutex);
  return shared_->quarantined;
}

void MetalProgramBuffer::stamp(modules::ProgramFrame& out, const DeliveredRef& ref) {
  out = *ref.frame;
  out.deliverySequence = static_cast<std::int64_t>(ref.deliverySequence);
  out.deliveredAt100ns = ref.deliveredAt100ns;
  out.timelineTimestamp100ns = ref.timelineTimestamp100ns;
  out.productionSlot = ref.productionSlot;
  out.productionAnchorNs = ref.productionAnchorNs;
  out.gpuOwner = ref.owner;
  out.recordingPixelBuffer = ref.recording;  // Task 8: only a take()n packet (or carry-over) has one
  if (auto observe = g_onStamp.load(std::memory_order_acquire)) observe();
}

bool MetalProgramBuffer::takeRef(DeliveredRef& out) {
  auto& s = *shared_;
  Shared::Delivered entry;
  {
    std::lock_guard<std::mutex> guard(s.takeMutex);
    if (s.fifoCount == 0) return false;
    const int cap = static_cast<int>(s.fifo.size());
    entry = std::move(s.fifo[static_cast<std::size_t>(s.fifoHead)]);
    s.fifoHead = (s.fifoHead + 1) % cap;
    --s.fifoCount;
  }
  out = Shared::toRef(std::move(entry), shared_);
  return true;
}

std::size_t MetalProgramBuffer::drainDeliveredRefs(std::vector<DeliveredRef>& out) {
  auto& s = *shared_;
  std::size_t n = 0;
  std::lock_guard<std::mutex> guard(s.takeMutex);
  const int cap = static_cast<int>(s.fifo.size());
  while (s.fifoCount > 0) {
    out.push_back(Shared::toRef(std::move(s.fifo[static_cast<std::size_t>(s.fifoHead)]), shared_));
    s.fifoHead = (s.fifoHead + 1) % cap;
    --s.fifoCount;
    ++n;
  }
  return n;
}

void MetalProgramBuffer::flushFailureLog() { shared_->flushFailureLog(); }

void MetalProgramBuffer::flushHostSleepLog() { shared_->flushHostSleepLog(); }

bool MetalProgramBuffer::realtimePolicyApplied() const { return shared_->clock->realtimePolicyApplied(); }

void MetalProgramBuffer::applyWakeLateness(modules::ProgramBufferDiagnostics& d, const core::WakeLatenessStats& stats) {
  d.wakeLatenessMeasured = stats.count() > 0;
  d.wakeLatenessP99Ms = d.wakeLatenessMeasured ? static_cast<double>(stats.percentileUpperBoundNs(0.99)) / 1e6 : 0.0;
  d.wakeLatenessMaxMs = d.wakeLatenessMeasured ? static_cast<double>(stats.maxNs()) / 1e6 : 0.0;
}

core::WakeLatenessStats MetalProgramBuffer::wakeLateness() const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->wake;  // trivially copyable, no allocation
}

std::optional<std::int64_t> MetalProgramBuffer::nextUndecidedSlot() const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->schedule.nextUndecidedSlot();
}

std::uint64_t MetalProgramBuffer::deliverySequenceEnd() const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->sequenceBase + shared_->schedule.counters().delivered;
}

core::ProgramScheduleCounters MetalProgramBuffer::scheduleCounters() const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->schedule.counters();
}

bool MetalProgramBuffer::failed() const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->schedule.failed();
}

core::ProgramFailure MetalProgramBuffer::failure() const {
  UnfairLockGuard guard(shared_->lock);
  return shared_->schedule.failure();
}

void MetalProgramBuffer::failFromPredecessor(core::ProgramFailure reason) {
  if (reason == core::ProgramFailure::None) return;
  {
    UnfairLockGuard guard(shared_->lock);
    shared_->schedule.fail(reason, shared_->clock->nowNs());
  }
  shared_->flushFailureLog();
}

void MetalProgramBuffer::deliveryLoop() {
  // Deadline-critical thread. QoS user-interactive; on Apple the Mach waiter
  // also applies THREAD_TIME_CONSTRAINT_POLICY on its first wait (Task 5).
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  auto& s = *shared_;
  // The last Wait: its deadline and the clock when it began (wake lateness).
  bool waited = false;
  std::int64_t waitDeadline = 0, waitStartedAt = 0;
  for (;;) {
    // A consistent host-clock sample and now(), outside every lock.
    core::HostClockSample host;
    std::int64_t now = 0;
    const bool hasHostClocks = s.sampleHostClocks(host, now);
    const std::uint64_t signalled = s.event.signaledValue;
    ProgramDecision decision;
    FramePtr frame;
    std::shared_ptr<const void> recording;  // moved only; buried or handed to the FIFO, never released here
    std::int64_t anchor = 0;
    std::uint64_t sequenceBase = 0;
    bool exportThis = false;  // Stage 2 Task 3: this delivery goes to the display export
    {
      UnfairLockGuard guard(s.lock);
      // Before the stop check (review fix 2): a sleep seen on the wake that a
      // stop caused is still relabelled, so a resize hands its window on.
      const bool slept = hasHostClocks && s.observeHostSleepLocked(host, now);
      // A wake that reached its deadline, or should have (the deadline was
      // within one waiter cap). A wake across a host sleep is the sleep, not
      // lateness.
      if (waited && !slept && (now >= waitDeadline || waitDeadline - waitStartedAt <= core::kMaxProgramDeliveryWaitNs))
        s.wake.record(now - waitDeadline);
      waited = false;
      if (s.stopRequested) break;
      sequenceBase = s.sequenceBase;
      s.schedule.checkWatchdog(now);
      decision = s.schedule.decide(now, signalled);
      s.deliveryIdle = decision.kind == ProgramDecision::Kind::Idle;
      if (decision.kind == ProgramDecision::Kind::Deliver || decision.kind == ProgramDecision::Kind::Miss)
        s.anyDecided = true;
      // Task 8: a missed slot's derivative will never be delivered: off the slot
      // now (buried below), so it cannot pin a pool buffer until the slot is reused.
      if (decision.kind == ProgramDecision::Kind::Miss && decision.ticket.valid() &&
          decision.ticket.index < static_cast<int>(s.storedRecording.size()))
        recording = std::move(s.storedRecording[static_cast<std::size_t>(decision.ticket.index)]);
      if (decision.kind == ProgramDecision::Kind::Deliver) {
        const auto index = static_cast<std::size_t>(decision.ticket.index);
        frame = s.stored[index];  // a copy: the slot's field keeps its own reference
        recording = std::move(s.storedRecording[index]);  // Task 8: a move; the slot keeps none
        anchor = s.storedAnchorNs[index];
        if (s.displayExport) {
          ++s.displayOffered;  // same lock section as the exported-or-busy decision below
          // Display lease BEFORE the Delivered lease is released below, so the
          // slot can never be Free (and rewritten) while the export reads it.
          if (!s.exportBusy && s.schedule.retain(decision.ticket, ProgramLeaseKind::Display)) {
            s.exportBusy = true;
            exportThis = true;
          } else {
            ++s.displayBusy;
          }
        }
        if (s.monitorLease) {
          // Stage 2 Task 5, review round 1 (R-B1): EVERY delivery moves the
          // Monitor lease to the newest slot, so the PGM cell never freezes on
          // an old frame while monitor reads overlap every delivery. A read in
          // flight keeps sampling the slot it began with: that slot keeps its
          // lease until its last endMonitorRead (at most kMonitorSlotPins
          // slots pinned; beginMonitorRead enforces it). The new ticket is
          // retained before its Delivered lease is released below.
          if (s.monitorTicket.valid()) {
            const int old = s.monitorTicket.index;
            if (s.monitorReaders[static_cast<std::size_t>(old)] == 0) s.releaseMonitorLocked(old);
            else ++s.monitorReadBusy;  // retired with a reader: its last endMonitorRead releases it
          }
          s.monitorTicket = ProgramTicket{};
          if (s.schedule.retain(decision.ticket, ProgramLeaseKind::Monitor)) {
            s.monitorTicket = decision.ticket;
            s.monitorHeld[static_cast<std::size_t>(decision.ticket.index)] = decision.ticket;
            s.monitorSequence = sequenceBase + decision.deliverySequence;
            s.monitorFrameNumber = frame ? frame->frameNumber : 0;
            s.monitorDeliveredAt100ns = now / 100;
          }
        }
      }
    }
    switch (decision.kind) {
      case ProgramDecision::Kind::Idle:
        waiter_->waitIdle();
        break;
      case ProgramDecision::Kind::Wait:
        waited = true;
        waitDeadline = decision.untilNs;
        waitStartedAt = now;
        waiter_->waitUntil(decision.untilNs);
        break;
      case ProgramDecision::Kind::Miss:
        if (recording) {
          std::lock_guard<std::mutex> guard(s.takeMutex);
          s.buryRecording(std::move(recording));
        }
        break;  // counters already moved
      case ProgramDecision::Kind::Deliver: {
        // Test seam only (holdNextPublish): a frame decided before beginStop()
        // and published after it. Never armed outside native/tests.
        if (s.holdPublish.load(std::memory_order_acquire)) {
          s.publishHeld.store(true, std::memory_order_release);
          while (s.holdPublish.load(std::memory_order_acquire)) std::this_thread::yield();
          s.publishHeld.store(false, std::memory_order_release);
        }
        // FIFO entries hold the frame only, never a slot lease (E2).
        Shared::Delivered entry;
        entry.deliverySequence = sequenceBase + decision.deliverySequence;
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
            s.buryRecording(std::move(oldest.recording));
            s.fifoHead = (s.fifoHead + 1) % cap;
            --s.fifoCount;
            dropped = true;
          }
          const int tail = (s.fifoHead + s.fifoCount) % cap;
          auto& dst = s.fifo[static_cast<std::size_t>(tail)];
          dst = entry;
          dst.frame = frame;
          dst.recording = std::move(recording);  // only the FIFO entry carries it
          ++s.fifoCount;
          if (exportThis) {
            // Empty by construction (the export was idle): assigning destroys nothing.
            assert(!s.exportMailbox.full && !s.exportMailbox.entry.frame);
            s.exportMailbox.ticket = decision.ticket;
            s.exportMailbox.entry = entry;
            s.exportMailbox.entry.frame = frame;
            s.exportMailbox.full = true;
          }
          s.bury(std::move(s.latest.frame), s.latest.ticketIndex);
          s.latest = entry;
          s.latest.frame = std::move(frame);
        }
        s.takeCv.notify_one();
        if (exportThis) s.exportCv.notify_one();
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
  auto& s = *shared_;
  Shared::Delivered entry;
  {
    std::lock_guard<std::mutex> guard(s.takeMutex);
    entry = s.displayExport ? s.displayed : s.latest;  // a reference copy; no frame is copied here
  }
  if (!entry.frame) return false;
  stamp(out, Shared::toRef(std::move(entry), shared_));  // the copy, unlocked
  if (s.displayExport) {
    // The surface the shell samples; the frame keeps this generation (and so
    // the surface) alive through gpuOwner.
    out.sharedTexture.sharedHandleHex.clear();
    out.sharedTexture.iosurfaceId = s.displayIosurfaceId;
    out.sharedTexture.width = s.width;
    out.sharedTexture.height = s.height;
    out.sharedTexture.format = "B8G8R8A8_UNORM";
    out.sharedTexture.frameNumber = out.frameNumber;
    out.sharedTexture.publishedFrameNumber.reset();
  }
  return true;
}

bool MetalProgramBuffer::beginMonitorRead(MonitorImage& out) {
  auto& s = *shared_;
  int index = -1;
  {
    UnfairLockGuard guard(s.lock);
    if (!s.monitorTicket.valid() || s.stopRequested || s.schedule.failed()) return false;
    // The pin budget (kMonitorSlotPins == 2: the newest slot plus ONE retired
    // slot a read still samples). A new read while a retired slot still has a
    // reader could make a third pin at the next delivery, so it is refused.
    // Unreachable from MediaCore: only the multiview pass draws the PGM cell,
    // and it has one in-flight slot (R-B4), so its next read starts only after
    // the previous one ended.
    for (std::size_t i = 0; i < s.monitorHeld.size(); ++i)
      if (static_cast<int>(i) != s.monitorTicket.index && s.monitorHeld[i].valid() && s.monitorReaders[i] > 0)
        return false;
    index = s.monitorTicket.index;
    ++s.monitorReaders[static_cast<std::size_t>(index)];  // this slot keeps its lease until endMonitorRead
    out.ticketIndex = index;
    out.frameNumber = s.monitorFrameNumber;
    out.deliverySequence = s.monitorSequence;
    out.deliveredAt100ns = s.monitorDeliveredAt100ns;
  }
  out.texture = s.slots[static_cast<std::size_t>(index)].texture;  // immutable after create()
  out.owner = shared_;
  out.age100ns = s.clock->nowNs() / 100 - out.deliveredAt100ns;
  return true;
}

void MetalProgramBuffer::endMonitorRead(const MonitorImage& image) {
  if (!image.owner) return;
  auto& s = *image.owner;
  UnfairLockGuard guard(s.lock);
  const int index = image.ticketIndex;
  if (index < 0 || index >= static_cast<int>(s.monitorReaders.size()) ||
      s.monitorReaders[static_cast<std::size_t>(index)] <= 0) {
    ++s.monitorOverReleases;  // clamped; a double end is a defect the diagnostics name
    return;
  }
  auto& readers = s.monitorReaders[static_cast<std::size_t>(index)];
  --readers;
  // The last reader of a slot that is no longer the newest releases its lease.
  if (readers == 0 && !(s.monitorTicket.valid() && s.monitorTicket.index == index)) s.releaseMonitorLocked(index);
}

bool MetalProgramBuffer::take(modules::ProgramFrame& out, int timeoutMs) {
  auto& s = *shared_;
  s.drainGraveyard();
  s.flushFailureLog();
  s.flushHostSleepLog();
  s.flushPolicyLog();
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
  stamp(out, Shared::toRef(std::move(entry), shared_));  // the copy happens unlocked
  return true;
}

modules::ProgramBufferDiagnostics MetalProgramBuffer::diagnostics() const {
  shared_->flushFailureLog();
  shared_->flushHostSleepLog();
  shared_->flushPolicyLog();
  return diagnosticsQuiet();
}

modules::ProgramBufferDiagnostics MetalProgramBuffer::diagnosticsQuiet() const { return collectDiagnostics(false); }

modules::ProgramBufferDiagnostics MetalProgramBuffer::finalDiagnostics() const { return collectDiagnostics(true); }

modules::ProgramBufferDiagnostics MetalProgramBuffer::collectDiagnostics(bool markFinal) const {
  auto& s = *shared_;
  core::ProgramScheduleCounters c;
  std::uint64_t delivered = 0;
  bool failed = false, stopRequested = false, stopFinished = false, anyDecided = false;
  core::WakeLatenessStats wake;
  std::uint64_t displayBusy = 0, displayExported = 0, displayExportFailures = 0;
  std::uint64_t displayExportTimeouts = 0, monitorReadBusy = 0, monitorOverReleases = 0;
  std::uint64_t displayOffered = 0, displayExportAbandoned = 0;
  {
    UnfairLockGuard guard(s.lock);
    if (markFinal) s.totalsFinal = true;  // same section as the copy below: no abandon is lost or doubled
    displayBusy = s.displayBusy;
    displayExported = s.displayExported;
    displayExportFailures = s.displayExportFailures;
    displayExportTimeouts = s.displayExportTimeouts;
    displayOffered = s.displayOffered;
    displayExportAbandoned = s.displayExportAbandoned;
    monitorReadBusy = s.monitorReadBusy;
    monitorOverReleases = s.monitorOverReleases;
    c = s.schedule.counters();
    wake = s.wake;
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
  d.displayBusy = displayBusy;
  d.displayExported = displayExported;
  d.displayExportFailures = displayExportFailures;
  d.displayExportBusy = displayBusy;
  d.monitorReadBusy = monitorReadBusy;
  d.displayExportTimeouts = displayExportTimeouts;
  d.displayOffered = displayOffered;
  d.displayExportAbandoned = displayExportAbandoned;
  d.leaseOverReleases = c.leaseOverReleases + monitorOverReleases;
  if (failed) d.status = "failed";
  else if (stopFinished) d.status = "stopped";
  else if (stopRequested) d.status = "stopping";
  else if (anyDecided) d.status = "running";
  else d.status = "priming";
  d.activeFrames = (d.status == "priming" || d.status == "running") ? s.depth : 0;
  // Task 7 telemetry (built here, outside the lock).
  d.telemetryMeasured = true;
  // Stage 2 Task 7 (G5): fields this buffer cannot measure publish null, never 0.
  d.displayUnconsumedMeasured = false;  // no keyed mutex: the shell's consumption is invisible
  d.queueWaitMeasured = false;          // no such queue on Metal
  d.preparationMeasured = false;        // no preparation thread until Task 11
  const auto miss = [&c](ProgramMissReason reason) { return c.misses[static_cast<std::size_t>(reason)]; };
  d.missNeverProduced = miss(ProgramMissReason::NeverProduced);
  d.missGpuLate = miss(ProgramMissReason::GpuLate);
  d.missCompletionPending = miss(ProgramMissReason::CompletionPending);
  d.missPreparationLate = miss(ProgramMissReason::PreparationLate);
  d.missPublicationLate = miss(ProgramMissReason::PublicationLate);
  d.missNoCapacity = miss(ProgramMissReason::NoCapacity);
  d.missGenerationChange = miss(ProgramMissReason::GenerationChange);
  d.missHostSleep = miss(ProgramMissReason::HostSleep);
  d.missFailed = miss(ProgramMissReason::Failed);
  // Every reason name fits libc++'s short-string buffer (<= 22 chars), so
  // these strings never allocate, even when the adapter reads this under its
  // bufferMutex_.
  if (c.anyMiss) {
    d.firstMissSlot = c.firstMiss.slot;
    d.firstMissReason = core::programMissReasonName(c.firstMiss.reason);
    d.latestMissSlot = c.latestMiss.slot;
    d.latestMissReason = core::programMissReasonName(c.latestMiss.reason);
  }
  // The delivery waiter's real result (Task 5: the Mach waiter applies
  // THREAD_TIME_CONSTRAINT_POLICY on its first wait; false until then or if refused).
  d.realtimePolicyApplied = s.clock->realtimePolicyApplied();
  d.slotBytes = static_cast<std::uint64_t>(s.width) * static_cast<std::uint64_t>(s.height) * 4u *
                static_cast<std::uint64_t>(s.slots.size());
  // Stage 2 Task 8: the pool counts its own refusals (render thread).
  d.recordingPoolExhausted = s.recordingPool ? s.recordingPool->exhausted() : 0;
  applyWakeLateness(d, wake);
  return d;
}

MetalRecordingPool* MetalProgramBuffer::recordingPool() const { return shared_->recordingPool.get(); }

void MetalProgramBuffer::beginStop() {
  // Review fix 2: a stop on the first render tick after a host sleep (a resize
  // swap) may come before the delivery thread has woken to observe it. Observe
  // here first, so the relabel window is pending in the schedule when it stops
  // and the swap hands it to the successor (hostSleepWindow()).
  core::HostClockSample host;
  std::int64_t now = 0;
  const bool hasHostClocks = shared_->sampleHostClocks(host, now);
  {
    UnfairLockGuard guard(shared_->lock);
    if (hasHostClocks && !shared_->stopRequested) shared_->observeHostSleepLocked(host, now);
    shared_->schedule.stop();
    shared_->stopRequested = true;
  }
  waiter_->wake();
}

void MetalProgramBuffer::finishStop() {
  std::lock_guard<std::mutex> joinGuard(stopMutex_);
  if (delivery_.joinable()) delivery_.join();
  auto& s = *shared_;
  if (export_.joinable()) {
    // After the delivery join: no export entry can arrive any more. A held test
    // pause is abandoned; an entry not yet blitted is released, not exported.
    {
      std::lock_guard<std::mutex> guard(s.takeMutex);
      s.exportStop = true;
      s.exportStopFlag.store(true, std::memory_order_release);
    }
    s.exportCv.notify_all();
    export_.join();  // bounded: at most one blit's 2 s completion wait
  }
  {
    // Stage 2 Task 5 (R-B1): the newest slot's Monitor lease ends here (lease
    // invariant): at once if no read samples it, else at its last
    // endMonitorRead, exactly like a slot a later delivery retired.
    UnfairLockGuard guard(s.lock);
    if (s.monitorTicket.valid()) {
      const int index = s.monitorTicket.index;
      s.monitorTicket = ProgramTicket{};
      if (s.monitorReaders[static_cast<std::size_t>(index)] == 0) s.releaseMonitorLocked(index);
    }
  }
  int quarantined = 0;
  {
    // Bounded: a hung command buffer cannot hold shutdown (or a resize's
    // retirement) for longer than 2 s. Its handler, if it ever runs, holds
    // Shared and finds a stopped schedule.
    std::unique_lock<std::mutex> flight(s.flightMutex);
    if (!s.stopWaited) {
      s.stopWaited = true;
      if (!s.flightCv.wait_for(flight, kStopGpuWait, [&] { return s.inFlight == 0; })) quarantined = s.inFlight;
      s.quarantined = quarantined;
    }
  }
  {
    UnfairLockGuard guard(s.lock);
    s.stopFinished = true;
  }
  s.flushFailureLog();
  // The retirer is the last non-delivery thread a retiring generation sees
  // (the adapter reads it only with diagnosticsQuiet()): a sleep only it
  // observed (in beginStop) and a refused policy are logged here or never.
  s.flushHostSleepLog();
  s.flushPolicyLog();
  if (quarantined > 0) s.emit("[program-buffer] stop quarantined=" + std::to_string(quarantined));
  s.stopReturned.store(true, std::memory_order_release);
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
  return core::makeMachDeliveryWaiter();
}

// ---- test seam ----

void MetalProgramBufferTestAccess::failNextCompletion(MetalProgramBuffer& buffer) {
  buffer.shared_->failNextCompletion.store(true, std::memory_order_release);
}

void MetalProgramBufferTestAccess::setFrameObserversForTest(void (*onStamp)(), void (*onFrameDestroy)()) {
  g_onStamp.store(onStamp, std::memory_order_release);
  g_onFrameDestroy.store(onFrameDestroy, std::memory_order_release);
}

std::uint64_t MetalProgramBufferTestAccess::buffersCreated() {
  return g_buffersCreated.load(std::memory_order_relaxed);
}

std::uint64_t MetalProgramBufferTestAccess::lateHandlerRuns() {
  return g_lateHandlerRuns.load(std::memory_order_relaxed);
}

std::function<void()> MetalProgramBufferTestAccess::holdNextPublish(MetalProgramBuffer& buffer) {
  auto shared = buffer.shared_;
  shared->holdPublish.store(true, std::memory_order_release);
  return [shared] { shared->holdPublish.store(false, std::memory_order_release); };
}

bool MetalProgramBufferTestAccess::publishHeld(MetalProgramBuffer& buffer) {
  return buffer.shared_->publishHeld.load(std::memory_order_acquire);
}

std::vector<std::string> MetalProgramBufferTestAccess::logLines(MetalProgramBuffer& buffer) {
  std::lock_guard<std::mutex> guard(buffer.shared_->logMutex);
  return buffer.shared_->logLines;
}

std::uint64_t MetalProgramBufferTestAccess::hostSleepsObserved(MetalProgramBuffer& buffer) {
  UnfairLockGuard guard(buffer.shared_->lock);
  return buffer.shared_->hostSleepsObserved;
}

std::thread::id MetalProgramBufferTestAccess::lastLogThread(MetalProgramBuffer& buffer) {
  std::lock_guard<std::mutex> guard(buffer.shared_->logMutex);
  return buffer.shared_->lastLogThread;
}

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

std::vector<std::uint8_t> MetalProgramBufferTestAccess::bgraRow(MetalProgramBuffer& buffer, std::int64_t productionSlot, int y) {
  auto& s = *buffer.shared_;
  int index = -1;
  {
    UnfairLockGuard guard(s.lock);
    for (std::size_t i = 0; i < s.slotProduction.size(); ++i)
      if (s.slotProduction[i] == productionSlot) index = static_cast<int>(i);
  }
  if (index < 0 || y < 0 || y >= s.height) return {};
  std::vector<std::uint8_t> row(static_cast<std::size_t>(s.width) * 4);
  [s.slots[static_cast<std::size_t>(index)].texture
      getBytes:row.data()
   bytesPerRow:row.size()
    fromRegion:MTLRegionMake2D(0, static_cast<NSUInteger>(y), static_cast<NSUInteger>(s.width), 1)
   mipmapLevel:0];
  return row;
}

std::function<void()> MetalProgramBufferTestAccess::holdDisplayExport(MetalProgramBuffer& buffer) {
  auto shared = buffer.shared_;
  shared->holdExport.store(true, std::memory_order_release);
  return [shared] { shared->holdExport.store(false, std::memory_order_release); };
}

std::uint64_t MetalProgramBufferTestAccess::displayExported(MetalProgramBuffer& buffer) {
  UnfairLockGuard guard(buffer.shared_->lock);
  return buffer.shared_->displayExported;
}

std::uint32_t MetalProgramBufferTestAccess::displaySurfaceId(MetalProgramBuffer& buffer) {
  return buffer.shared_->displayIosurfaceId;
}

std::uint64_t MetalProgramBufferTestAccess::monitorSequence(MetalProgramBuffer& buffer) {
  UnfairLockGuard guard(buffer.shared_->lock);
  return buffer.shared_->monitorTicket.valid() ? buffer.shared_->monitorSequence : 0;
}

std::function<void()> MetalProgramBufferTestAccess::holdDisplayBlit(MetalProgramBuffer& buffer) {
  id<MTLSharedEvent> event = [buffer.shared_->device newSharedEvent];
  {
    UnfairLockGuard guard(buffer.shared_->lock);
    buffer.shared_->holdBlitEvent = event;
  }
  return [event] { event.signaledValue = 1; };
}

void MetalProgramBufferTestAccess::setDisplayExportTimeoutMsForTest(MetalProgramBuffer& buffer, int ms) {
  buffer.shared_->exportTimeoutMs.store(ms, std::memory_order_release);
}

int MetalProgramBufferTestAccess::monitorPinnedSlots(MetalProgramBuffer& buffer) {
  UnfairLockGuard guard(buffer.shared_->lock);
  int pinned = 0;
  for (const auto& held : buffer.shared_->monitorHeld) pinned += held.valid() ? 1 : 0;
  return pinned;
}

void MetalProgramBufferTestAccess::failNextDisplayExport(MetalProgramBuffer& buffer) {
  buffer.shared_->failNextExport.store(true, std::memory_order_release);
}

IOSurfaceRef MetalProgramBufferTestAccess::surface(MetalProgramBuffer& buffer, int index) {
  auto& s = *buffer.shared_;
  if (index < 0 || index >= static_cast<int>(s.slots.size())) return nullptr;
  return s.slots[static_cast<std::size_t>(index)].surface;
}

}  // namespace corevideo::compositor

#endif
