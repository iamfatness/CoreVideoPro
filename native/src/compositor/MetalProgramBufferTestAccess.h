#pragma once

// TEST SEAM for MetalProgramBuffer (the CompositorFaultInjection.h posture):
// only native/tests calls these. No env var, command, config key or wire field
// reaches them.

#import <IOSurface/IOSurface.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "compositor/MetalProgramBuffer.h"

namespace corevideo::compositor {

class MetalProgramBufferTestAccess {
 public:
  // One-shot: the NEXT commitFrame encodes a wait on a test event before its
  // signal. Calling the returned function releases it. One command queue runs
  // in commit order, so every later command buffer on that queue waits too.
  static std::function<void()> holdGpu(MetalProgramBuffer&);
  // When `productionSlot` is delivered, the delivery thread retains a Display
  // lease on it before releasing Delivered (how S4's display export holds a slot).
  static void armRetainOnDeliver(MetalProgramBuffer&, std::int64_t productionSlot);
  static void releaseDelivered(MetalProgramBuffer&, std::int64_t productionSlot);
  static std::thread::id deliveryThreadId(MetalProgramBuffer&);
  // The 4 BGRA bytes at the centre of the slot holding `productionSlot`, as a
  // little-endian uint32_t load (opaque red reads 0xFFFF0000). 0 if none.
  static std::uint32_t centerPixel(MetalProgramBuffer&, std::int64_t productionSlot);
  // Row `y` of the slot holding `productionSlot`: width * 4 BGRA bytes, empty if
  // no slot holds it or y is out of range (QA counter tests read the band rows).
  static std::vector<std::uint8_t> bgraRow(MetalProgramBuffer&, std::int64_t productionSlot, int y);
  // The IOSurface behind slot index `index` (not retained).
  static IOSurfaceRef surface(MetalProgramBuffer&, int index);
  // Waits (real time, up to timeoutMs) until `count` completion handlers have
  // finished, i.e. their gpuCompleted/ready stamps are in the schedule. Lets a
  // test on a controlled clock wait for the GPU however slow it is.
  static bool waitForCompletions(MetalProgramBuffer&, std::uint64_t count, int timeoutMs);
  // Startup-only seam: makeProgramDeliveryWaiter() returns factory() while set
  // (null restores the steady waiter). Used to put the compositor's buffer on a
  // controlled test clock.
  static void setDeliveryWaiterFactoryForTest(std::function<std::unique_ptr<core::IProgramDeliveryWaiter>()> factory);
  // Fault seam (spec 6.15): the next completion handler to run treats its
  // command buffer as failed (status other than Completed).
  static void failNextCompletion(MetalProgramBuffer&);
  // Process-wide: completion handlers that ran after their buffer's stop() returned.
  static std::uint64_t lateHandlerRuns();
  // The lines this buffer logged (failure, stop quarantine), in order, and the
  // thread that logged the last one.
  // The delivery thread pauses after its next Deliver decision, before it
  // publishes the frame, until the returned function runs. publishHeld() is
  // true while it is paused there.
  static std::function<void()> holdNextPublish(MetalProgramBuffer&);
  static bool publishHeld(MetalProgramBuffer&);
  // Process-wide observers (null to clear): onStamp runs on every frame copy
  // handed out, onFrameDestroy on every stored frame's destruction, on the
  // thread that does it.
  static void setFrameObserversForTest(void (*onStamp)(), void (*onFrameDestroy)());
  // True while the calling thread holds the Metal compositor's Program-buffer
  // lock (bufferMutex_); implemented in MetalCompositorAdapter.mm.
  static bool holdingAdapterBufferLock();
  // The compositor's carry-over bound (frames); 0 restores the default.
  static void setCarryoverCapForTest(modules::ICompositor&, std::size_t cap);
  // Process-wide: successful MetalProgramBuffer::create calls.
  static std::uint64_t buffersCreated();
  static std::vector<std::string> logLines(MetalProgramBuffer&);
  // Host sleeps this buffer's detector has fired for (delivery loop or beginStop).
  static std::uint64_t hostSleepsObserved(MetalProgramBuffer&);
  static std::thread::id lastLogThread(MetalProgramBuffer&);
  // The Metal compositor's Program buffer (implemented in MetalCompositorAdapter.mm);
  // null for another compositor, with the gate off, or after a failed prepare.
  static std::shared_ptr<MetalProgramBuffer> of(modules::ICompositor&);
  // Resize (Task 6), implemented in MetalCompositorAdapter.mm:
  // true while a prepared generation waits for the render thread to swap it in;
  static bool resizePrepared(modules::ICompositor&);
  // the next preparation job fails instead of creating a buffer;
  static void failNextPreparation(modules::ICompositor&);
  // misses of `reason` summed over every generation (retired, retiring, current).
  static std::uint64_t missesOf(modules::ICompositor&, core::ProgramMissReason reason);
  // Task 7: the adapter's cross-generation merge of two diagnostics, `from`
  // being the older (true) or newer (false) generation of the two.
  static void addGenerationDiagnostics(modules::ProgramBufferDiagnostics& into,
                                       const modules::ProgramBufferDiagnostics& from, bool fromIsOlder);
  // Task 5, implemented in MetalCompositorAdapter.mm: wake lateness of every
  // generation merged (what the diagnostics publish), and of the retired ones only.
  static core::WakeLatenessStats wakeLatenessOf(modules::ICompositor&);
  static core::WakeLatenessStats retiredWakeLatenessOf(modules::ICompositor&);
  // Stage 2 Task 3 (display export). While the returned function has not run,
  // the export thread pauses before its next blit (a stop abandons the pause).
  static std::function<void()> holdDisplayExport(MetalProgramBuffer&);
  // Completed display exports of this buffer.
  static std::uint64_t displayExported(MetalProgramBuffer&);
  // The display surface's global IOSurface id (0 without a display export).
  static std::uint32_t displaySurfaceId(MetalProgramBuffer&);
  // One-shot: the next display export is treated as a failed command buffer.
  static void failNextDisplayExport(MetalProgramBuffer&);
  // Stage 2 Task 5: the delivery sequence of the slot holding the Monitor lease
  // (the multiview PGM cell's image), 0 if none.
  static std::uint64_t monitorSequence(MetalProgramBuffer&);
  // Review round 1 (R-B2). One-shot: the NEXT display copy waits on the GPU
  // until the returned function runs (an encoded event wait before the copy).
  static std::function<void()> holdDisplayBlit(MetalProgramBuffer&);
  // The export thread's wait for one copy before it counts a timeout (default 2000 ms).
  static void setDisplayExportTimeoutMsForTest(MetalProgramBuffer&, int ms);
  // Stage 2 Task 8, implemented in MetalCompositorAdapter.mm. One-shot: the
  // NEXT recording derivative blit waits on the GPU until the returned function
  // runs (an encoded event wait before the copy, in the slot's command buffer).
  // Call on the render (test) thread before render().
  static std::function<void()> holdRecordingCopy(modules::ICompositor&);
  // Review round 1 (R-B1): slots whose Monitor lease is held right now.
  static int monitorPinnedSlots(MetalProgramBuffer&);
};

}  // namespace corevideo::compositor
