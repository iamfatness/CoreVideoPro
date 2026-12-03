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
// - Metal completion handlers: gpuCompleted + ready.
//
// One leaf lock guards the schedule; no other lock is ever taken while it is
// held. The FIFO / latest / graveyard have their own mutex, which the delivery
// thread holds only to move shared_ptrs and stamp integers.

#import <Metal/Metal.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "core/ProgramBufferSchedule.h"
#include "core/ProgramDeliveryClock.h"
#include "modules/Interfaces.h"

namespace corevideo::compositor {

// The waiter the Metal compositor hands to MetalProgramBuffer::create: the
// steady waiter, unless a test installed a factory through
// MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest.
std::unique_ptr<core::IProgramDeliveryWaiter> makeProgramDeliveryWaiter();

struct MetalProgramBufferConfig {
  int depth = 3;
  int width = 1920;
  int height = 1080;
  std::uint64_t generation = 1;
};

class MetalProgramBufferTestAccess;

class MetalProgramBuffer {
 public:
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
  // waiter cap, and from Task 6 up to 2 s for in-flight command buffers).
  // Never drop the last reference on the render thread or under coreMutex
  // (Task 4): call beginStop() there and release the buffer elsewhere.
  ~MetalProgramBuffer();
  MetalProgramBuffer(const MetalProgramBuffer&) = delete;
  MetalProgramBuffer& operator=(const MetalProgramBuffer&) = delete;

  // Render thread; never blocks. Nullopt when the schedule refuses the slot.
  std::optional<Slot> beginFrame(std::int64_t productionSlot, std::int64_t anchorNs);
  // Call after `frame` holds its final content and BEFORE [commandBuffer commit].
  // The buffer never edits the frame's content afterwards.
  void commitFrame(const Slot& slot, id<MTLCommandBuffer> commandBuffer, modules::ProgramFrame frame);
  void abandonFrame(const Slot& slot);

  // Newest delivered frame, stamped like take(). False before the first delivery.
  bool latest(modules::ProgramFrame& out) const;
  // FIFO pop; waits up to timeoutMs in every state, stopped and failed included.
  bool take(modules::ProgramFrame& out, int timeoutMs);
  modules::ProgramBufferDiagnostics diagnostics() const;

  // Non-blocking; safe on the render thread under coreMutex.
  void beginStop();
  // Blocking: joins the delivery thread. Never call it on the render thread.
  // Safe to call from several threads; later callers return once joined.
  void finishStop();
  // beginStop(); finishStop(). Idempotent.
  void stop();

  bool matches(int width, int height, int depth) const;
  int slotCount() const;
  std::size_t slotBytes() const;

  struct Shared;  // defined in the .mm

 private:
  friend class MetalProgramBufferTestAccess;
  MetalProgramBuffer() = default;
  void deliveryLoop();

  std::shared_ptr<Shared> shared_;
  std::shared_ptr<core::IProgramDeliveryWaiter> waiter_;  // also Shared::clock
  std::mutex stopMutex_;  // serialises finishStop()'s join
  std::thread delivery_;
  std::thread::id deliveryId_;
  MetalProgramBufferConfig config_;
};

}  // namespace corevideo::compositor
