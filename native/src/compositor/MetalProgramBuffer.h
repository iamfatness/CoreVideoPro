#pragma once

// macOS Program buffer (S3, part 1): a fixed pool of in-process IOSurface
// slots, readiness proven by GPU completion, and a delivery thread that hands
// each frame to a bounded FIFO at its scheduled deadline. The rules (admission,
// deadline decision, miss attribution, leases) live in the portable
// core::ProgramBufferSchedule; this class owns the Metal resources, the threads
// and the hand-off. Objective-C++ only.
//
// Threads:
// - render thread: beginFrame / commitFrame / abandonFrame / beginStop /
//   diagnostics. None of them blocks on a slot, the GPU or a consumer.
// - delivery thread (owned here, joined by finishStop): decide, deliver, count.
//   It never allocates, logs, encodes Metal work or runs a ProgramFrame
//   destructor (displaced frames go to a fixed graveyard ring that the render
//   thread and take() drain).
// - consumer: take / latest.
// - Metal completion handlers: gpuCompleted + ready. They hold
//   shared_ptr<Shared>, never the buffer, so a handler that runs after the
//   buffer is destroyed touches no freed memory.
//
// Resize (Task 6): the Metal compositor replaces a buffer whose slot size no
// longer matches with a new generation prepared off the render thread. The new
// generation inherits the old one's undecided slots (lostAtStop /
// inheritFromPredecessor), the consumer still receives every frame the old one
// delivered (drainDeliveredRefs), and a failure in the old generation fails the new
// one. If the PREPARATION fails, there is no new generation: the Program
// buffer is failed, and the slots lost in the preparation window (refused as
// GenerationChange but not yet decided) are never counted as misses, because
// after a failure nothing is counted (spec 6.11). Their refusals stay counted.
//
// Failure (Task 6): a command buffer whose status is not Completed, or the 2 s
// watchdog, fails the buffer for good: activeFrames 0, status "failed", every
// admission refused, no automatic rebuild. One line names it,
// `[program-buffer-failure] stage=gpu-error|gpu-timeout generation=N slot=S`,
// emitted by the first non-delivery thread that observes the failure (a
// completion handler, beginFrame, take, diagnostics or finishStop), never by
// the delivery thread.
//
// Telemetry (Task 7): diagnostics() also carries the schedule's per-reason miss
// counts, the first / latest miss (slot + camelCase reason), and slotBytes
// (width x height x 4 x slot count). The adapter adds these across generations
// (MetalCompositor::addCounters).
//
// Delivery clock (Task 5): on Apple the waiter is the Mach waiter
// (core/MachDeliveryWaiter.h): time-constraint policy on the delivery thread,
// mach_wait_until on host ticks. realtimePolicyApplied is the waiter's real
// result. After every wait that reached its deadline, or should have (the
// deadline was within one 20 ms waiter cap when it began), the delivery thread
// records now - deadline into a WakeLatenessStats (wakeLateness()); a capped
// wait with its deadline still ahead is not a deadline wake. diagnostics()
// publishes p99 / max once there is at least one sample (wakeLatenessMeasured).
//
// Host sleep (Task 5; owner decision 2026-12-02, review B1): slept slots are
// underruns with reason HostSleep; the anchor is unchanged and nothing
// restarts. Each loop, BEFORE the stop check and decide, the delivery thread
// takes a host-clock sample and now() that agree (the host clocks are read
// before and after now(), and the triple is retaken if a sleep landed in
// between: otherwise that pass would decide the slept slots under ordinary
// reasons and the next pass's window would land on awake slots; with the
// retake, a sleep is either wholly before the sample or caught next pass with
// a window that covers it), and feeds it to the buffer's
// SleepDiscontinuityDetector. When it fires it calls exactly one of
// schedule.relabelHostSleep(now - slept, now) (Outcome A) or
// countUnskippedHostSleep(...) (Outcome B), fixed by
// core::kSteadyClockAdvancesDuringSleep; that wake is not recorded as wake
// lateness. beginStop() observes too, before stopping, so a resize swap on the
// first tick after a wake hands the window to the successor
// (hostSleepWindow() -> inheritFromPredecessor), which names those slots
// HostSleep even though it never saw the sleep; the stopped generation counts
// nothing, so the sleep is counted once. The line `[program-buffer] host-sleep
// slept_ns=N slots=S outcome=A|B` is emitted once per sleep (generations
// sharing a log key dedupe on the post-sleep continuous-absolute gap) by the
// next non-delivery thread that calls diagnostics(), beginFrame() or take()
// (slots: slept time at 60 Hz; misses.hostSleep is the exact count). A refused
// time-constraint policy is logged once the same way:
// `[program-buffer] realtime-policy refused kern_return=N`.
//
// One leaf lock guards the schedule; no other lock is ever taken while it is
// held. The FIFO / latest / graveyard have their own mutex, which the delivery
// thread holds only to move shared_ptrs and stamp integers.
//
// Display export (Stage 2 Task 3, S4; config.displayExport): one GLOBAL BGRA
// IOSurface of the slot size per generation (the shell's Program monitor
// surface), written by an EXPORT THREAD on its own command queue from delivered
// slots. It is never the adapter's program_ (G1: program_ still takes
// untimed, refused and failed renders, whose pixels were never delivered).
// - Delivery thread, in the leaf-lock section that runs decide(): on Deliver,
//   if the export is idle it retains the ticket's Display lease (BEFORE its
//   Delivered lease is released) and marks the export busy; otherwise it counts
//   displayBusy (Windows meaning: an export refused because it was busy). After
//   the FIFO push, in the same take-mutex section, it puts {ticket, frame} in a
//   one-entry mailbox (empty by construction: the export is idle) and notifies.
//   It allocates nothing and never drops a frame's last reference.
// - Export thread: blits the slot into the display texture and commits. The
//   copy's COMPLETION HANDLER (holding Shared, never the buffer) is what
//   finishes the export, however late (review round 1, R-B2): Completed: the
//   frame becomes `displayed` (under the take mutex), displayExported + 1;
//   error: displayExportFailures + 1, `displayed` unchanged; either way the
//   Display lease is released and the export marked idle (one leaf-lock
//   section). The export thread waits up to 2 s only to COUNT a late copy
//   (displayExportTimeouts): it never releases a committed copy's lease, so a
//   copy still running keeps its slot from being rewritten under it and keeps
//   the export busy (no second copy races it into the display texture), and
//   latest() never names a frame whose copy has not completed. The frame a
//   completed copy displaced dies on that Metal thread, unlocked.
// - LEASE INVARIANT: the export holds at most one Display lease, taken only by
//   the delivery thread while the export is idle and released exactly once:
//   by the copy's completion handler, or by the export thread for an entry that
//   never reached the GPU (no command buffer, or abandoned at stop). Stop,
//   failure, a resize (the old generation's finishStop) and a host sleep all
//   reach one of those; nothing else releases it. A consumer never holds it:
//   the shell samples the display surface, not the slot.
// - finishStop() joins the delivery thread first (so no entry can arrive
//   later), then tells the export thread to stop (a held test pause is
//   abandoned; a copy's wait ends early) and joins it. beginStop() never waits
//   for it. A copy still running is in flight like a Program command buffer:
//   finishStop's bounded 2 s wait covers it, and if it is still running then
//   it is QUARANTINED (counted in quarantinedAtStop and the stop line): its
//   slot keeps the Display lease and is never freed or reused until the copy
//   completes; the late handler then releases the lease and counts nothing.
// - latest() returns `displayed` (false before the first completed export),
//   stamped like take(), with sharedTexture = the display surface. take() is
//   unchanged (its frames carry sharedTexture.iosurfaceId 0).
//
// Monitor image (Stage 2 Task 5, S4; config.monitorLease; review round 1,
// R-B1): the multiview PGM cell samples a DELIVERED slot under the Monitor lease.
// - Delivery thread, same leaf-lock section as the Display retain: EVERY
//   Deliver retains this ticket's Monitor lease (before Delivered is released)
//   and makes it the newest monitor slot. The previous newest slot's lease is
//   released at once if no read samples it; otherwise it is kept (and
//   monitorReadBusy counted) until that slot's last endMonitorRead. Readers are
//   counted PER TICKET, so a read always samples the slot it began with and the
//   PGM cell follows every delivery even when reads overlap every delivery.
// - beginMonitorRead (render thread, inside a monitor pass) hands out the
//   newest slot's texture and counts a reader on it; endMonitorRead (the pass's
//   Metal completion handler, any thread) uncounts it and, if that slot is no
//   longer the newest and has no other reader, releases its lease.
// - PIN BUDGET (core::kMonitorSlotPins == 2): the newest slot plus one older
//   slot an in-flight read still samples. beginMonitorRead refuses a new read
//   while an older slot still has a reader, so a third pin cannot arise.
// - LEASE INVARIANT: each Monitor lease is retained only on the delivery thread
//   at Deliver and released exactly once: at the next Deliver (no reader), by
//   its last endMonitorRead (a reader outlived one or more deliveries), or by
//   finishStop() for the newest slot (at once, or at its last endMonitorRead).
//   Stop, failure, a resize (the old generation's finishStop) and a host sleep
//   reach one of those. Every successful beginMonitorRead is matched by exactly
//   one endMonitorRead (the adapter ends it from the pass's completion handler,
//   or at once if the pass never gets that far); an extra end is clamped and
//   counted in leaseOverReleases.
//
// Recording derivative (Stage 2 Task 8, S5a; config.recordingPool): each
// generation owns a MetalRecordingPool (core::recordingPoolCapacity(depth) BGRA
// pixel buffers at the slot size), created in create(), so at startup or on the
// resize preparer, never on the render thread. The adapter blits an admitted
// slot into a pool buffer inside the slot's command buffer, before commitFrame,
// and the frame carries it (ProgramFrame::recordingPixelBuffer) through the
// FIFO, the carry-over and every copy. Recording holds NO lease: a stalled
// recorder exhausts only the pool (counted: recordingPoolExhausted), never a
// slot. The pool outlives the generation through its outstanding buffers.

#import <Metal/Metal.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "compositor/MetalRecordingPool.h"
#include "core/ProgramBufferSchedule.h"
#include "core/ProgramDeliveryClock.h"
#include "modules/Interfaces.h"

namespace corevideo::compositor {

// The waiter the Metal compositor hands to MetalProgramBuffer::create: the
// Mach waiter (core::makeMachDeliveryWaiter), unless a test installed a factory
// through MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest.
std::unique_ptr<core::IProgramDeliveryWaiter> makeProgramDeliveryWaiter();

struct MetalProgramBufferConfig {
  int depth = 3;
  int width = 1920;
  int height = 1080;
  std::uint64_t generation = 1;
  // Stage 2 Task 3: allocate the display surface, its texture and its command
  // queue, and start the export thread (see the header comment).
  bool displayExport = false;
  // Stage 2 Task 5: keep the Monitor lease on the newest delivered slot for the
  // multiview PGM cell (beginMonitorRead / endMonitorRead).
  bool monitorLease = false;
  // Task 7 review round 2 (Minor C): owned by the adapter. A display export a
  // stop abandoned, whose late completion lands AFTER the adapter took this
  // generation's final totals (finalDiagnostics), is credited here instead, so
  // it is counted exactly once.
  std::shared_ptr<std::atomic<std::uint64_t>> lateAbandonSink;
  // Stage 2 Task 8 (S5a): allocate this generation's recording derivative pool
  // (core::recordingPoolCapacity(depth) BGRA pixel buffers at the slot size)
  // with the generation. The adapter blits admitted slots into it while a
  // recording runs; the pool outlives the generation through its leases.
  bool recordingPool = false;
};

class MetalProgramBufferTestAccess;

class MetalProgramBuffer {
 public:
  struct Shared;  // defined in the .mm
  struct Slot {
    core::ProgramTicket ticket;
    id<MTLTexture> texture = nil;
    std::uint32_t iosurfaceId = 0;
  };

  // Allocates programSlotCapacity(depth) BGRA IOSurface slots and one shared
  // event, and starts the delivery thread (idle until the first admission).
  // `waiter` is also the ONE clock: completion and submission stamps read its
  // nowNs(), so it must be callable from any thread.
  // Starts no clock and produces no frame. Null with `error` set on failure.
  static std::shared_ptr<MetalProgramBuffer> create(id<MTLDevice> device, const MetalProgramBufferConfig& config,
                                                    std::unique_ptr<core::IProgramDeliveryWaiter> waiter,
                                                    std::string& error);
  // BLOCKS: runs stop(), which joins the delivery thread (up to one 20 ms
  // waiter cap) and waits up to 2 s for in-flight command buffers. Never drop
  // the last reference on the render thread or under coreMutex (Task 4): call
  // beginStop() there and release the buffer elsewhere. Once finishStop() has
  // returned, the destructor no longer blocks.
  ~MetalProgramBuffer();
  MetalProgramBuffer(const MetalProgramBuffer&) = delete;
  MetalProgramBuffer& operator=(const MetalProgramBuffer&) = delete;

  // Render thread; never blocks. Nullopt when the schedule refuses the slot.
  std::optional<Slot> beginFrame(std::int64_t productionSlot, std::int64_t anchorNs);
  // Call after `frame` holds its final content and BEFORE [commandBuffer commit].
  // The buffer never edits the frame's content afterwards.
  void commitFrame(const Slot& slot, id<MTLCommandBuffer> commandBuffer, modules::ProgramFrame frame);
  void abandonFrame(const Slot& slot);
  // Resize (Task 6), render thread, never blocks: the render for this slot went
  // to program_ because a new generation is being prepared. Counted as a
  // GenerationChange refusal (and, at its deadline, a GenerationChange miss).
  void refuseSlot(std::int64_t productionSlot);
  // Resize, on the REPLACEMENT before its first admission: it takes over the
  // slots its stopped predecessor will never decide (the predecessor's
  // lostAtStop(), see ProgramBufferSchedule::inheritLostSlots), starting its
  // timeline at firstSlot, and continues its delivery sequence, so
  // deliverySequence never restarts across generations.
  // Host sleep across the hand-over (review fix 2): [hostSleepFromNs,
  // hostSleepToNs] is the predecessor's pending host-sleep window
  // (hostSleepWindow()), relabelled here in the same leaf-lock section, so the
  // successor names those slots HostSleep even if it never saw the sleep.
  // to < from means none.
  void inheritFromPredecessor(std::int64_t firstSlot, std::int64_t anchorNs, const core::ProgramLostSlot* lost,
                              std::size_t lostCount, std::uint64_t deliverySequenceBase,
                              std::int64_t hostSleepFromNs = 0, std::int64_t hostSleepToNs = -1);
  // The host-sleep window this buffer's schedule still has pending (not yet
  // reached by a decide), e.g. one observed by beginStop(). False if none.
  bool hostSleepWindow(std::int64_t& fromNs, std::int64_t& toNs) const;
  // One set of log keys per Program: the adapter (one per core process)
  // shares one across all its generations, so a sleep two generations both
  // observe is logged once, an older sleep flushed after a newer one is not
  // logged at all, and a refused policy is logged once. A standalone buffer
  // has its own. Set before the buffer is used.
  struct LogKeys {
    std::atomic<std::int64_t> lastSleepGapNs{std::numeric_limits<std::int64_t>::min()};  // monotonic
    std::atomic<bool> policyRefusalLogged{false};
  };
  static std::shared_ptr<LogKeys> makeLogKeys();
  void shareLogKeys(std::shared_ptr<LogKeys> keys);
  // After beginStop(): the slots this buffer will never decide but had a stake in.
  std::size_t lostAtStop(core::ProgramLostSlot* out, std::size_t max) const;
  // After finishStop(): the command buffers it gave up waiting for (0 if none).
  int quarantinedAtStop() const;
  // A delivered frame BY REFERENCE, with its delivery stamps. Moving one never
  // copies or destroys a frame, so it may be moved under any lock; stamp()
  // (the copy) and the reference's destruction belong outside every lock.
  struct DeliveredRef {
    std::shared_ptr<const modules::ProgramFrame> frame;
    std::shared_ptr<const void> owner;  // becomes gpuOwner: keeps the slots alive
    std::uint64_t deliverySequence = 0;
    std::int64_t deliveredAt100ns = 0;
    std::int64_t timelineTimestamp100ns = 0;
    std::int64_t productionSlot = -1;
    std::int64_t productionAnchorNs = 0;
    // Task 8 (review round 1): the packet's recording derivative (FIFO entries
    // and carry-over only; latest() never has one). Released with the ref.
    std::shared_ptr<const void> recording;
    bool valid() const { return frame != nullptr; }
  };
  // The copy take()/latest() hand out: the frame's content plus its stamps.
  static void stamp(modules::ProgramFrame& out, const DeliveredRef& ref);
  // Non-blocking FIFO pop by reference (moves only; destroys no frame). False if empty.
  bool takeRef(DeliveredRef& out);
  // After finishStop(): appends every frame still in the delivered FIFO
  // (delivered and counted, never taken), oldest first, by reference (moves
  // only; reserve deliveredFifoCapacity(depth) first and nothing allocates).
  // Lets a resize hand them to the consumer instead of discarding them.
  std::size_t drainDeliveredRefs(std::vector<DeliveredRef>& out);
  // diagnostics() without emitting a pending failure line (safe under a caller's lock).
  modules::ProgramBufferDiagnostics diagnosticsQuiet() const;
  // diagnosticsQuiet() for a retired generation's FINAL totals: in the same lock
  // section, any later abandon is credited to config.lateAbandonSink instead.
  modules::ProgramBufferDiagnostics finalDiagnostics() const;

 private:
  modules::ProgramBufferDiagnostics collectDiagnostics(bool markFinal) const;

 public:
  // Emits a pending failure line now (any thread but the delivery thread).
  void flushFailureLog();
  // The first slot this buffer has not decided (nullopt before its timeline
  // exists). Final once beginStop() has returned.
  std::optional<std::int64_t> nextUndecidedSlot() const;
  // The base plus every delivery decided so far. Final once beginStop() has returned.
  std::uint64_t deliverySequenceEnd() const;
  core::ProgramScheduleCounters scheduleCounters() const;
  bool failed() const;
  core::ProgramFailure failure() const;
  // Resize: a retired generation of this Program failed after the swap (a GPU
  // error in a frame still in flight). The failure carries over to this one,
  // so a resize never recovers from it silently. Not from the delivery thread.
  void failFromPredecessor(core::ProgramFailure reason);
  std::uint64_t generation() const { return config_.generation; }

  // Display export off: the newest delivered frame, stamped like take(); false
  // before the first delivery. Display export on (Task 3): the newest frame
  // whose display export COMPLETED, stamped like take(), with sharedTexture
  // naming the display surface; false before the first completed export.
  bool latest(modules::ProgramFrame& out) const;

  // Stage 2 Task 5: the slot the multiview PGM cell samples.
  struct MonitorImage {
    id<MTLTexture> texture = nil;          // the slot texture under the Monitor lease
    std::int64_t frameNumber = 0;
    std::uint64_t deliverySequence = 0;
    std::int64_t deliveredAt100ns = 0;     // the buffer clock's delivery stamp
    std::int64_t age100ns = 0;             // buffer clock at beginMonitorRead minus deliveredAt100ns
    int ticketIndex = -1;                  // the slot whose reader count this read holds
    std::shared_ptr<Shared> owner;         // keeps the slot resources alive; endMonitorRead needs it
  };
  // Render thread, never blocks. False before the first delivery, after
  // beginStop() and after a failure. On true, exactly one endMonitorRead(out)
  // must follow, from any thread (the monitor pass's completion handler).
  bool beginMonitorRead(MonitorImage& out);
  // Any thread; touches only image.owner (the buffer may be gone by then).
  static void endMonitorRead(const MonitorImage& image);
  // FIFO pop; waits up to timeoutMs in every state, stopped and failed included.
  bool take(modules::ProgramFrame& out, int timeoutMs);
  modules::ProgramBufferDiagnostics diagnostics() const;
  // Task 5. The delivery waiter's time-constraint policy result.
  bool realtimePolicyApplied() const;
  // Task 5. A copy of the delivery thread's wake-lateness record (any thread).
  core::WakeLatenessStats wakeLateness() const;
  // Emits a pending host-sleep line now (any thread but the delivery thread).
  void flushHostSleepLog();
  // Publishes `stats` into `d`: wakeLatenessMeasured once there is a sample,
  // p99 (bucket upper bound) and exact max in ms. The adapter calls it with the
  // stats of every generation merged.
  static void applyWakeLateness(modules::ProgramBufferDiagnostics& d, const core::WakeLatenessStats& stats);

  // Non-blocking; safe on the render thread under coreMutex.
  void beginStop();
  // Blocking: joins the delivery thread, then waits up to 2 s (real time) for
  // command buffers still in flight. Any left after that are quarantined
  // (their slots are never reused; this buffer is stopped anyway) and logged
  // once as `[program-buffer] stop quarantined=K`. Never call it on the render
  // thread. Safe to call from several threads; later callers return once done.
  void finishStop();
  // beginStop(); finishStop(). Idempotent.
  void stop();

  // Stage 2 Task 8: this generation's recording pool (null unless
  // config.recordingPool). Render thread: acquire() for an admitted slot.
  MetalRecordingPool* recordingPool() const;

  bool matches(int width, int height, int depth) const;
  int slotCount() const;
  std::size_t slotBytes() const;

 private:
  friend class MetalProgramBufferTestAccess;
  MetalProgramBuffer() = default;
  void deliveryLoop();

  std::shared_ptr<Shared> shared_;
  std::shared_ptr<core::IProgramDeliveryWaiter> waiter_;  // also Shared::clock
  std::mutex stopMutex_;  // serialises finishStop()'s join
  std::thread delivery_;
  std::thread export_;  // Task 3: display export; joined by finishStop() after delivery_
  std::thread::id deliveryId_;
  MetalProgramBufferConfig config_;
};

}  // namespace corevideo::compositor
