#pragma once

// TEST SEAM for MetalProgramBuffer (the CompositorFaultInjection.h posture):
// only native/tests calls these. No env var, command, config key or wire field
// reaches them.

#import <IOSurface/IOSurface.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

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
  // The Metal compositor's Program buffer (implemented in MetalCompositorAdapter.mm);
  // null for another compositor, with the gate off, or after a failed prepare.
  static std::shared_ptr<MetalProgramBuffer> of(modules::ICompositor&);
};

}  // namespace corevideo::compositor
