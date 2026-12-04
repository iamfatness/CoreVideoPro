// MetalProgramBuffer (S3, part 1): slots on a real Metal device, readiness
// proven by real GPU completion (a held command buffer really completes late,
// never faked), scheduled delivery on a real thread.
//
// Expected deadlines are computed here with integer arithmetic from the
// documented rule (deadline of slot s at depth d = anchor + ceil((s + d) * 1e9
// / 60)), never by calling the timeline under test.
//
// Clock: the scheduling tests run on ManualDeliveryClock
// (ProgramDeliveryTestClock.h). Time moves only when a test advances it, and
// completion stamps come from the same clock. A test commits, waits for the
// real GPU to finish however long it takes, then advances past a deadline
// and waits for the delivery thread to act. So these tests prove the
// schedule's rules independent of GPU speed and machine load. (They used to
// run on the real clock and failed on the macOS CI runner, whose paravirtual
// GPU completed frames after their real-time deadlines.) Real time appears
// only as generous ceilings on waits, never in an assertion. The exceptions:
// - StopLatencyStaysWithinOneWaiterCap measures real stop latency. It runs
//   under the `realtime` ctest label.
// - Two strict wall-clock bounds are opt-in via COREVIDEO_TIMING_TESTS=1.

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ProgramDeliveryTestClock.h"
#include "compositor/MetalProgramBuffer.h"
#include "compositor/MetalProgramBufferTestAccess.h"
#include "graphics/GraphicsPreparedResource.h"

namespace {

using corevideo::compositor::MetalProgramBuffer;
using corevideo::compositor::MetalProgramBufferConfig;
using corevideo::compositor::MetalProgramBufferTestAccess;
using corevideo::modules::ProgramFrame;
using corevideo::testing::eventually;
using corevideo::testing::ManualDeliveryClock;

constexpr int kGpuTimeoutMs = 10'000;  // real-time ceiling for the GPU, never asserted on

std::int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// macOS timer leeway grows with the timeout, so sleep half the remaining time per step.
void sleepUntilNs(std::int64_t ns) {
  for (;;) {
    const std::int64_t now = steadyNowNs();
    if (now >= ns) return;
    const std::int64_t remaining = ns - now;
    const std::int64_t step = remaining > 1'000'000 ? remaining / 2 : remaining;
    std::this_thread::sleep_for(std::chrono::nanoseconds(step));
  }
}

// ceil(n * 1e9 / 60) in integers.
std::int64_t periodsNs(std::int64_t n) { return (n * 1'000'000'000 + 59) / 60; }
std::int64_t expectedDeadline(std::int64_t anchor, std::int64_t slot, int depth) {
  return anchor + periodsNs(slot + depth);
}
std::int64_t productionTime(std::int64_t anchor, std::int64_t slot) { return anchor + periodsNs(slot); }

// Models Task 5's mach_wait_until waiter: wake() cannot interrupt a wait, so
// every wait runs to min(deadline, now + cap) in real time.
class UninterruptibleWaiter final : public corevideo::core::IProgramDeliveryWaiter {
 public:
  explicit UninterruptibleWaiter(std::int64_t capNs) : capNs_(capNs) {}
  std::int64_t nowNs() override { return steadyNowNs(); }
  void waitUntil(std::int64_t deadlineNs) override { sleepUntilNs(std::min(deadlineNs, steadyNowNs() + capNs_)); }
  void wake() override {}

 private:
  std::int64_t capNs_;
};

// The repo's opt-in for wall-clock bounds a loaded machine cannot hold
// (MonitorRenderFaultInjectionTest.cpp).
bool timingMeasurementsEnabled() {
  const char* raw = std::getenv("COREVIDEO_TIMING_TESTS");
  return raw != nullptr && std::string(raw) == "1";
}
std::chrono::nanoseconds timingBound(const char* name, std::chrono::nanoseconds strict,
                                     std::chrono::nanoseconds loadTolerant) {
  if (timingMeasurementsEnabled()) return strict;
  std::fprintf(stderr, "[timing-test] %s: strict %lld us bound SKIPPED, asserting %lld us "
                       "(run on a QUIET machine with COREVIDEO_TIMING_TESTS=1)\n",
               name, static_cast<long long>(strict.count() / 1000), static_cast<long long>(loadTolerant.count() / 1000));
  return loadTolerant;
}

struct Rig {
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
  std::shared_ptr<MetalProgramBuffer> buffer;
  ManualDeliveryClock* clock = nullptr;  // owned by the buffer; null on a real-time rig
};

// The vendored gtest predates GTEST_SKIP: a machine without a usable Metal
// device logs the reason and returns green (MetalCompositorTest.cpp pattern).
bool makeRigWith(Rig& rig, int depth, std::unique_ptr<corevideo::core::IProgramDeliveryWaiter> waiter,
                 bool displayExport = false) {
  rig.device = MTLCreateSystemDefaultDevice();
  if (!rig.device) {
    std::fprintf(stderr, "[ SKIPPED ] no Metal device\n");
    return false;
  }
  rig.queue = [rig.device newCommandQueue];
  std::string error;
  MetalProgramBufferConfig config;
  config.depth = depth;
  config.displayExport = displayExport;
  rig.buffer = MetalProgramBuffer::create(rig.device, config, std::move(waiter), error);
  if (!rig.buffer) throw std::runtime_error("MetalProgramBuffer::create failed: " + error);
  return true;
}
bool makeManualRig(Rig& rig, int depth = 3, bool gated = false, bool displayExport = false) {
  auto clock = std::make_unique<ManualDeliveryClock>(gated);
  rig.clock = clock.get();
  return makeRigWith(rig, depth, std::move(clock), displayExport);
}

#define MANUAL_RIG_OR_SKIP(rig, ...)         \
  Rig rig;                                   \
  if (!makeManualRig(rig, ##__VA_ARGS__)) return

struct Rgba {
  double r, g, b, a;
};

ProgramFrame frameFor(std::int64_t slot) {
  ProgramFrame frame;
  frame.frameNumber = slot + 1;
  frame.programTick = slot + 1;
  frame.gpuComposed = true;
  return frame;
}

// beginFrame, clear `slot.texture` to `rgba`, commitFrame, commit.
std::optional<MetalProgramBuffer::Slot> commitSolid(Rig& rig, std::int64_t slot, std::int64_t anchor, Rgba rgba,
                                                    ProgramFrame frame) {
  auto s = rig.buffer->beginFrame(slot, anchor);
  if (!s) return std::nullopt;
  id<MTLCommandBuffer> cb = [rig.queue commandBuffer];
  MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = s->texture;
  pass.colorAttachments[0].loadAction = MTLLoadActionClear;
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  pass.colorAttachments[0].clearColor = MTLClearColorMake(rgba.r, rgba.g, rgba.b, rgba.a);
  id<MTLRenderCommandEncoder> encoder = [cb renderCommandEncoderWithDescriptor:pass];
  [encoder endEncoding];
  rig.buffer->commitFrame(*s, cb, std::move(frame));
  [cb commit];
  return s;
}
std::optional<MetalProgramBuffer::Slot> commitSolid(Rig& rig, std::int64_t slot, std::int64_t anchor,
                                                    Rgba rgba = {0, 0, 1, 1}) {
  return commitSolid(rig, slot, anchor, rgba, frameFor(slot));
}

bool gpuDone(Rig& rig, std::uint64_t completions) {
  return MetalProgramBufferTestAccess::waitForCompletions(*rig.buffer, completions, kGpuTimeoutMs);
}

// Advance the clock to `ns` and wait until the delivery thread has delivered
// EXACTLY `delivered` frames (time does not move again, so the count cannot run on).
bool advanceAndDeliver(Rig& rig, std::int64_t ns, std::uint64_t delivered) {
  rig.clock->advanceTo(ns);
  return eventually([&] { return rig.buffer->diagnostics().delivered >= delivered; }) &&
         rig.buffer->diagnostics().delivered == delivered;
}

// Releases a held GPU gate however the test exits (an assertion throws).
struct GateGuard {
  std::function<void()> release;
  ~GateGuard() {
    if (release) release();
  }
  void now() {
    if (release) release();
    release = nullptr;
  }
};

// Opens a gated clock however the test exits, so the buffer's destructor can join.
// Declare it AFTER the rig: it is destroyed first.
struct OpenClockOnExit {
  ManualDeliveryClock* clock;
  ~OpenClockOnExit() {
    if (clock) clock->open();
  }
};

}  // namespace

TEST(MetalProgramBuffer, DeliversEachCommittedFrameOnceInSlotOrderAtItsDeadline) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 6; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  ASSERT_TRUE(gpuDone(rig, 6));
  for (int i = 0; i < 6; ++i) {
    const auto deadline = expectedDeadline(anchor, i, 3);
    // Decided 5 ms after the deadline (a late wake): the frame was ready in time,
    // so it is delivered, and it is stamped with its DEADLINE, not the wake.
    rig.clock->advanceTo(deadline + 5'000'000);
    ProgramFrame f;
    ASSERT_TRUE(rig.buffer->take(f, 5000)) << "take " << i;
    EXPECT_EQ(f.deliverySequence, i + 1) << "take " << i;
    EXPECT_EQ(f.productionSlot, i) << "take " << i;
    EXPECT_EQ(f.programTick, i + 1) << "take " << i;
    EXPECT_EQ(f.timelineTimestamp100ns, deadline / 100) << "take " << i;
    EXPECT_TRUE((f.deliveredAt100ns + 1) * 100 > deadline) << "take " << i << " delivered early";
    EXPECT_EQ(f.sharedTexture.iosurfaceId, 0u);
    EXPECT_TRUE(f.gpuOwner != nullptr);
  }
  rig.buffer->stop();
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.delivered, 6u);
  EXPECT_EQ(d.underruns, 0u);
  EXPECT_EQ(d.capacity, 10);  // programSlotCapacity(3) (review round 1: two Monitor pins)
}

TEST(MetalProgramBuffer, HeldGpuCompletionIsAMissNeverALateDelivery) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  // Slot 2 queues behind held slot 1 on the same queue. On the controlled clock
  // it has all the time the real GPU needs, so it is the brief's slot 2 again
  // (the slot 4 workaround was only needed on the real clock).
  ASSERT_TRUE(commitSolid(rig, 2, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 1));  // slot 0 only: the rest are held

  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 0, 3), 1));
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 0));
  EXPECT_EQ(f.productionSlot, 0);

  // Slot 1's deadline passes with its GPU work still held: decided as a miss.
  rig.clock->advanceTo(expectedDeadline(anchor, 1, 3) + 1'000'000);
  ASSERT_TRUE(eventually([&] { return rig.buffer->diagnostics().deadlineMisses >= 1; }));
  gate.now();  // slot 1 now completes, provably after its deadline; slot 2 behind it
  ASSERT_TRUE(gpuDone(rig, 3));

  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 2, 3), 2));
  ASSERT_TRUE(rig.buffer->take(f, 0));
  EXPECT_EQ(f.productionSlot, 2) << "got slot " << f.productionSlot
                                 << ": slot 1 completed after its deadline and must never be delivered";
  rig.buffer->stop();
  EXPECT_FALSE(rig.buffer->take(f, 0));
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.deadlineMisses, 1u);
  EXPECT_EQ(d.underruns, 1u);
  EXPECT_EQ(d.gpuNotReady, 1u);
  EXPECT_EQ(d.delivered, 2u);
}

TEST(MetalProgramBuffer, RetainedSlotKeepsItsPixelsAfterLaterRenders) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  MetalProgramBufferTestAccess::armRetainOnDeliver(*rig.buffer, 0);
  ASSERT_TRUE(commitSolid(rig, 0, anchor, {1, 0, 0, 1}).has_value());
  ASSERT_TRUE(gpuDone(rig, 1));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 0, 3), 1));
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 0));
  EXPECT_EQ(f.productionSlot, 0);
  // Slots 1..12 in other colours: each is delivered and freed before the next,
  // so the free slots are reused over and over while slot 0 stays retained.
  const Rgba others[] = {{0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 1}};
  for (int s = 1; s <= 12; ++s) {
    rig.clock->advanceTo(productionTime(anchor, s));
    ASSERT_TRUE(commitSolid(rig, s, anchor, others[s % 3]).has_value()) << "slot " << s;
    ASSERT_TRUE(gpuDone(rig, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
    ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, s, 3), static_cast<std::uint64_t>(s) + 1))
        << "slot " << s;
    ASSERT_TRUE(rig.buffer->take(f, 0)) << "slot " << s;
    EXPECT_EQ(f.productionSlot, s);
  }
  EXPECT_EQ(MetalProgramBufferTestAccess::centerPixel(*rig.buffer, 0), 0xFFFF0000u);
  MetalProgramBufferTestAccess::releaseDelivered(*rig.buffer, 0);
  rig.buffer->stop();
}

TEST(MetalProgramBuffer, NoFreeSlotRefusesImmediatelyWithoutBlocking) {
  MANUAL_RIG_OR_SKIP(rig);  // the clock never moves: no deadline passes, no miss counts an overflow
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  const int capacity = rig.buffer->slotCount();  // programSlotCapacity(3): every slot, then one more
  for (int s = 0; s < capacity; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  const auto t0 = std::chrono::steady_clock::now();
  const auto refused = rig.buffer->beginFrame(capacity, anchor);
  const auto elapsed = std::chrono::steady_clock::now() - t0;
  EXPECT_FALSE(refused.has_value());
  // A refusal that blocked would wait on the held GPU (indefinitely here).
  EXPECT_TRUE(elapsed < timingBound("NoFreeSlot refusal", std::chrono::milliseconds(2), std::chrono::milliseconds(50)));
  EXPECT_EQ(rig.buffer->diagnostics().overflows, 1u);
  gate.now();
  rig.buffer->stop();
}

TEST(MetalProgramBuffer, StalledConsumerDropsOldestAndNeverPinsSlots) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  // The render loop's pacing on the controlled clock: slot s is committed at its
  // production time, which is also slot s-3's deadline (depth 3). Nothing takes.
  for (int s = 0; s < 30; ++s) {
    if (s >= 3) ASSERT_TRUE(advanceAndDeliver(rig, productionTime(anchor, s), static_cast<std::uint64_t>(s) - 2));
    ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s << " refused";
    ASSERT_TRUE(gpuDone(rig, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
  }
  for (int s = 27; s < 30; ++s)
    ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, s, 3), static_cast<std::uint64_t>(s) + 1));
  rig.buffer->stop();
  ProgramFrame f;
  for (int seq = 26; seq <= 30; ++seq) {
    ASSERT_TRUE(rig.buffer->take(f, 0)) << "sequence " << seq;
    EXPECT_EQ(f.deliverySequence, seq);
  }
  EXPECT_FALSE(rig.buffer->take(f, 0));
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.delivered, 30u);
  EXPECT_EQ(d.overflows, 25u);
  EXPECT_EQ(d.underruns, 0u);
}

TEST(MetalProgramBuffer, StopIsIdempotentKeepsCountersAndTakeStillHonoursItsTimeout) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 2));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 0, 3), 1));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 1, 3), 2));
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 0));
  ASSERT_TRUE(rig.buffer->take(f, 0));
  rig.buffer->stop();
  rig.buffer->stop();
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.status, std::string("stopped"));
  EXPECT_EQ(d.activeFrames, 0);
  EXPECT_EQ(d.delivered, 2u);
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(rig.buffer->take(f, 20));
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(18));  // a lower bound: load-proof
  EXPECT_FALSE(rig.buffer->beginFrame(2, anchor).has_value());
}

// Structural: the delivery thread is held inside a wait that ignores wake()
// (the mach_wait_until case) on a deadline ~10 s away. Stop must complete as
// soon as that ONE wait returns. It needs no deadline to pass and no further
// wait, and it cannot complete while the wait is still held.
TEST(MetalProgramBuffer, StopIsBoundedByOneWaiterReturn) {
  MANUAL_RIG_OR_SKIP(rig, 3, /*gated*/ true);
  OpenClockOnExit opener{rig.clock};
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 10'000'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 1));
  ASSERT_TRUE(eventually([&] { return rig.clock->waiting(); }));
  const auto returnedBefore = rig.clock->waitsReturned();
  auto stopped = std::async(std::launch::async, [&] { rig.buffer->stop(); });
  // Held wait: stop cannot have finished (it must join the thread).
  EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
  rig.clock->releaseOne();
  ASSERT_EQ(stopped.wait_for(std::chrono::seconds(5)), std::future_status::ready)
      << "stop did not complete after the delivery thread's wait returned";
  EXPECT_EQ(rig.clock->waitsReturned(), returnedBefore + 1) << "stop needed more than one waiter return";
}

// REAL-TIME (ctest label `realtime`): the end-to-end path the manual-clock tests
// replace, with the production steady waiter, the real clock and real GPU timing.
// It is the only buffer test that would catch a bug in real deadline waiting.
// A slow (paravirtual) GPU misses these deadlines, so CI excludes it; the
// release ctest runs it.
TEST(MetalProgramBuffer, RealClockDeliversOnSchedule) {
  Rig rig;
  if (!makeRigWith(rig, 3, corevideo::core::makeSteadyDeliveryWaiter())) return;
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  for (int s = 0; s < 6; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  for (int i = 0; i < 6; ++i) {
    ProgramFrame f;
    ASSERT_TRUE(rig.buffer->take(f, 200)) << "take " << i;
    const auto deadline = expectedDeadline(anchor, i, 3);
    EXPECT_EQ(f.deliverySequence, i + 1) << "take " << i;
    EXPECT_EQ(f.productionSlot, i) << "take " << i;
    EXPECT_EQ(f.programTick, i + 1) << "take " << i;
    EXPECT_EQ(f.timelineTimestamp100ns, deadline / 100) << "take " << i;
    EXPECT_TRUE((f.deliveredAt100ns + 1) * 100 > deadline) << "take " << i << " delivered early";
    EXPECT_EQ(f.sharedTexture.iosurfaceId, 0u);
    EXPECT_TRUE(f.gpuOwner != nullptr);
  }
  rig.buffer->stop();
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.delivered, 6u);
  EXPECT_EQ(d.underruns, 0u);
}

// REAL-TIME MEASUREMENT (ctest label `realtime`): with the production cap and a
// waiter that ignores wake(), stop latency is at most one 20 ms wait.
// StopIsBoundedByOneWaiterReturn proves the logic. This proves the wall-clock
// number, which a loaded or virtualised runner cannot hold (it failed on the
// macOS CI runner).
TEST(MetalProgramBuffer, StopLatencyStaysWithinOneWaiterCap) {
  Rig rig;
  if (!makeRigWith(rig, 3, std::make_unique<UninterruptibleWaiter>(corevideo::core::kMaxProgramDeliveryWaitNs)))
    return;
  const std::int64_t anchor = steadyNowNs() + 10'000'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  std::this_thread::sleep_for(std::chrono::milliseconds(30));  // the thread is now waiting on ~10 s
  const auto t0 = std::chrono::steady_clock::now();
  rig.buffer->stop();
  const auto took = std::chrono::steady_clock::now() - t0;
  EXPECT_TRUE(took < std::chrono::milliseconds(50))
      << "stop took " << std::chrono::duration_cast<std::chrono::microseconds>(took).count() << " us";
}

// The steady waiter's own contract: never block longer than the 20 ms cap per call.
// The bound is 25x the cap and catches the failure mode (a 10 s wait).
TEST(MetalProgramBuffer, SteadyWaiterCapsEveryWait) {
  auto waiter = corevideo::core::makeSteadyDeliveryWaiter();
  auto t0 = std::chrono::steady_clock::now();
  waiter->waitUntil(waiter->nowNs() + 10'000'000'000);
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) << "waitUntil ignored its cap";
  t0 = std::chrono::steady_clock::now();
  waiter->waitIdle();
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) << "waitIdle ignored its cap";
}

namespace {
struct DestructorLog {
  std::mutex mutex;
  std::vector<std::thread::id> ids;
};
}  // namespace

// Stage 2 Task 3: also with the display export on, where the delivery thread
// hands every delivered frame to the export thread and the export thread
// replaces `displayed` (its displaced frame must die there, never here).
TEST(MetalProgramBuffer, DeliveryThreadNeverRunsAFrameDestructor) {
  for (const bool displayExport : {false, true}) {
  auto log = std::make_shared<DestructorLog>();
  log->ids.reserve(64);
  std::thread::id deliveryId;
  {
    MANUAL_RIG_OR_SKIP(rig, 3, /*gated*/ false, displayExport);
    deliveryId = MetalProgramBufferTestAccess::deliveryThreadId(*rig.buffer);
    const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
    // Paced like the render loop (see StalledConsumer...), nothing taken: 25 FIFO
    // drops and 30 `latest` replacements happen on the delivery thread.
    // With the export on, it is held for slots 6..19, so `displayed` keeps an
    // old frame whose slot is reused meanwhile: `displayed` is then that
    // frame's LAST reference, and it must die on the export thread.
    std::function<void()> releaseExport;
    for (int s = 0; s < 30; ++s) {
      if (displayExport && s == 6) {
        ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::displayExported(*rig.buffer) >= 1; }));
        releaseExport = MetalProgramBufferTestAccess::holdDisplayExport(*rig.buffer);
      }
      if (releaseExport && s == 20) {
        releaseExport();
        releaseExport = nullptr;
      }
      ProgramFrame frame = frameFor(s);
      frame.renderPlanEvidence = std::shared_ptr<const corevideo::modules::CompositorRenderPlan>(
          new corevideo::modules::CompositorRenderPlan(), [log](const corevideo::modules::CompositorRenderPlan* p) {
            {
              std::lock_guard<std::mutex> lock(log->mutex);
              log->ids.push_back(std::this_thread::get_id());
            }
            delete p;
          });
      if (s >= 3) ASSERT_TRUE(advanceAndDeliver(rig, productionTime(anchor, s), static_cast<std::uint64_t>(s) - 2));
      ASSERT_TRUE(commitSolid(rig, s, anchor, {0, 0, 1, 1}, std::move(frame)).has_value()) << "slot " << s;
      ASSERT_TRUE(gpuDone(rig, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
    }
    for (int s = 27; s < 30; ++s)
      ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, s, 3), static_cast<std::uint64_t>(s) + 1));
    ProgramFrame f;
    while (rig.buffer->take(f, 0)) {
    }
    f = ProgramFrame{};
    rig.buffer->stop();
  }
  std::lock_guard<std::mutex> lock(log->mutex);
  EXPECT_EQ(log->ids.size(), 30u) << "displayExport " << displayExport;
  for (const auto& id : log->ids)
    EXPECT_TRUE(id != deliveryId) << "a frame destructor ran on the delivery thread (displayExport " << displayExport << ")";
  }
}

// Structural: beginStop() returns while the delivery thread is provably still
// inside a wait that ignores wake(). A join would block until that wait is
// released, which the test does only after beginStop() has returned (or 5 s).
TEST(MetalProgramBuffer, BeginStopIsNonBlockingAndCountsNothingAfter) {
  MANUAL_RIG_OR_SKIP(rig, 3, /*gated*/ true);
  OpenClockOnExit opener{rig.clock};
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(eventually([&] { return rig.clock->waiting(); }));
  auto begun = std::async(std::launch::async, [&] {
    const auto t0 = std::chrono::steady_clock::now();
    rig.buffer->beginStop();
    return std::chrono::steady_clock::now() - t0;
  });
  const bool returned = begun.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
  const bool stillWaiting = rig.clock->waiting();
  if (!returned) rig.clock->open();  // unblock a joining beginStop so the test can finish
  ASSERT_TRUE(returned) << "beginStop() blocked on the delivery thread";
  EXPECT_TRUE(stillWaiting);
  const auto took = begun.get();
  if (timingMeasurementsEnabled())
    EXPECT_TRUE(took < std::chrono::milliseconds(1))
        << "beginStop took " << std::chrono::duration_cast<std::chrono::microseconds>(took).count() << " us";
  const auto underrunsAtStop = rig.buffer->diagnostics().underruns;
  rig.clock->advanceTo(expectedDeadline(anchor, 3, 3) + 2'000'000);  // four deadlines pass after the stop
  rig.clock->open();
  gate.now();
  rig.buffer->finishStop();
  EXPECT_EQ(rig.buffer->diagnostics().underruns, underrunsAtStop);
  EXPECT_EQ(rig.buffer->diagnostics().status, std::string("stopped"));
}

TEST(MetalProgramBuffer, BufferDoesNotRetainGraphicsPreparationLeases) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::weak_ptr<const corevideo::graphics::GraphicsPreparedResource> weak;
  {
    ProgramFrame frame = frameFor(0);
    corevideo::modules::GraphicsFrameFact fact;
    fact.preparedResource = std::make_shared<const corevideo::graphics::GraphicsPreparedResource>();
    weak = fact.preparedResource;
    frame.graphicsFacts.push_back(std::move(fact));
    ASSERT_TRUE(commitSolid(rig, 0, anchor, {0, 0, 1, 1}, std::move(frame)).has_value());
  }
  EXPECT_TRUE(weak.expired());
  rig.buffer->stop();
}

TEST(MetalProgramBuffer, ASlotWhoseSurfaceIsInUseIsNeverChosen) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  IOSurfaceRef surface0 = MetalProgramBufferTestAccess::surface(*rig.buffer, 0);
  ASSERT_TRUE(surface0 != nullptr);
  IOSurfaceIncrementUseCount(surface0);
  auto slot = rig.buffer->beginFrame(0, anchor);
  IOSurfaceDecrementUseCount(surface0);
  ASSERT_TRUE(slot.has_value());
  EXPECT_NE(slot->ticket.index, 0) << "a slot whose IOSurface is in use was chosen";
  rig.buffer->abandonFrame(*slot);
  rig.buffer->stop();
}

// Review carry (a): the delivery waiter is woken by ANY admission attempt made
// while the delivery thread sits in its Idle wait, not only by the first
// successful one. With this schedule, Idle means "no timeline yet", and a
// REFUSED first admission still creates the timeline. Without the wake, the
// thread sleeps through its idle wait with slot 0's deadline already set.
// Here the idle wait lasts up to 30 s unless woken, and the test allows 5 s,
// so "woken late" is a deterministic failure on any machine.
TEST(MetalProgramBuffer, AnAdmissionWhileTheDeliveryThreadIsIdleWakesItEvenWhenRefused) {
  MANUAL_RIG_OR_SKIP(rig, 2);
  rig.clock->setIdleCap(std::chrono::seconds(30));
  // Wait until the thread is inside a wait that STARTED after the cap change
  // (an earlier one has the default 20 ms cap and would mask a missing wake).
  const auto startedAtCapChange = rig.clock->waitsStarted();
  ASSERT_TRUE(eventually([&] { return rig.clock->waiting() && rig.clock->waitsStarted() > startedAtCapChange; }));
  const int capacity = rig.buffer->slotCount();
  for (int i = 0; i < capacity; ++i) IOSurfaceIncrementUseCount(MetalProgramBufferTestAccess::surface(*rig.buffer, i));
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 10'000'000;
  const auto refused = rig.buffer->beginFrame(0, anchor);
  for (int i = 0; i < capacity; ++i) IOSurfaceDecrementUseCount(MetalProgramBufferTestAccess::surface(*rig.buffer, i));
  ASSERT_FALSE(refused.has_value()) << "every surface was in use";
  // Slot 0 (refused, never produced) must be counted once its deadline passes,
  // not after the 30 s idle wait.
  rig.clock->advanceTo(expectedDeadline(anchor, 0, 2));
  EXPECT_TRUE(eventually([&] { return rig.buffer->diagnostics().underruns >= 1; }))
      << "the delivery thread slept through the admission";
  rig.buffer->stop();
}

// Review carry (b): completion and submission stamps come from the waiter's
// clock, the same one the delivery thread decides with. The manual clock's
// domain starts at 1 s while steady_clock reads days of uptime, so a
// steady_clock completion stamp would land after every deadline and no frame
// would ever be delivered.
TEST(MetalProgramBuffer, CompletionStampsUseTheDeliveryWaitersClock) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 2));
  rig.clock->advanceTo(expectedDeadline(anchor, 0, 3));
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 5000)) << "an on-time frame was judged late: two clock domains";
  EXPECT_EQ(f.productionSlot, 0);
  EXPECT_EQ(f.timelineTimestamp100ns, expectedDeadline(anchor, 0, 3) / 100);
  rig.clock->advanceTo(expectedDeadline(anchor, 1, 3));
  ASSERT_TRUE(rig.buffer->take(f, 5000));
  EXPECT_EQ(f.productionSlot, 1);
  rig.buffer->stop();
  EXPECT_EQ(rig.buffer->diagnostics().underruns, 0u);
}

// ── Task 6: failure, watchdog, bounded stop ─────────────────────────────────

// Spec 6.15 fault seam: a completion with an error status fails the buffer for
// good. Loud (one line, not from the delivery thread), counted once, and it
// never comes back by itself.
TEST(MetalProgramBuffer, GpuErrorFailsLoudlyAndStaysDown) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  const auto deliveryId = MetalProgramBufferTestAccess::deliveryThreadId(*rig.buffer);
  MetalProgramBufferTestAccess::failNextCompletion(*rig.buffer);
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 1));
  auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.status, std::string("failed"));
  EXPECT_EQ(d.activeFrames, 0);
  EXPECT_EQ(d.underruns, 1u);
  EXPECT_FALSE(rig.buffer->beginFrame(1, anchor).has_value());
  ProgramFrame f;
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(rig.buffer->take(f, 20));
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(18));  // a lower bound: load-proof
  const auto lines = MetalProgramBufferTestAccess::logLines(*rig.buffer);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0], std::string("[program-buffer-failure] stage=gpu-error generation=1 slot=0"));
  EXPECT_TRUE(MetalProgramBufferTestAccess::lastLogThread(*rig.buffer) != deliveryId);
  // Stays down: later deadlines count nothing more, a later commit is refused,
  // the line is not repeated.
  rig.clock->advanceTo(expectedDeadline(anchor, 6, 3));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  EXPECT_FALSE(commitSolid(rig, 7, anchor).has_value());
  rig.buffer->stop();
  d = rig.buffer->diagnostics();
  EXPECT_EQ(d.status, std::string("failed"));
  EXPECT_EQ(d.underruns, 1u);
  EXPECT_EQ(d.delivered, 0u);
  EXPECT_EQ(MetalProgramBufferTestAccess::logLines(*rig.buffer).size(), 1u);
}

// The 2 s watchdog runs on the delivery clock, so the controlled clock proves it
// without a 2 s real wait (and without depending on how fast the GPU is).
TEST(MetalProgramBuffer, WatchdogQuarantinesAfterTwoSeconds) {
  MANUAL_RIG_OR_SKIP(rig);
  // Far anchor: no deadline passes before the watchdog, so slot 0 is still
  // undecided when it fails and counts exactly one (Failed) underrun.
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 3'000'000'000;
  const auto deliveryId = MetalProgramBufferTestAccess::deliveryThreadId(*rig.buffer);
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());  // submitted at kStartNs
  // One nanosecond short of 2 s: not yet.
  rig.clock->advanceTo(ManualDeliveryClock::kStartNs + corevideo::core::kProgramGpuWatchdogNs - 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  EXPECT_NE(rig.buffer->diagnostics().status, std::string("failed")) << "the watchdog fired before 2 s";
  rig.clock->advanceTo(ManualDeliveryClock::kStartNs + corevideo::core::kProgramGpuWatchdogNs);
  ASSERT_TRUE(eventually([&] { return rig.buffer->diagnostics().status == "failed"; }));
  const auto lines = MetalProgramBufferTestAccess::logLines(*rig.buffer);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0], std::string("[program-buffer-failure] stage=gpu-timeout generation=1 slot=0"));
  EXPECT_TRUE(MetalProgramBufferTestAccess::lastLogThread(*rig.buffer) != deliveryId);
  // The held command buffer completes long after the watchdog: no crash, no
  // recovery, nothing reallocated, and its slot is never handed out again.
  gate.now();
  ASSERT_TRUE(gpuDone(rig, 1));
  EXPECT_EQ(rig.buffer->slotCount(), 10);
  EXPECT_FALSE(rig.buffer->beginFrame(200, anchor).has_value());
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.status, std::string("failed"));
  EXPECT_EQ(d.activeFrames, 0);
  EXPECT_EQ(d.underruns, 1u) << "the failed slot is counted exactly once";
  rig.buffer->stop();
}

// stop() with GPU work held is bounded (2 s, then quarantine), and handlers
// that run after the buffer is destroyed touch only Shared. Run under ASan once
// (task 6 step 4): a handler capturing the buffer itself is a use-after-free.
TEST(MetalProgramBuffer, StopWithGpuWorkInFlightIsBoundedAndLateHandlerIsSafe) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  for (int s = 0; s < 3; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  const auto lateBefore = MetalProgramBufferTestAccess::lateHandlerRuns();
  auto stopped = std::async(std::launch::async, [&] {
    const auto t0 = std::chrono::steady_clock::now();
    rig.buffer->stop();
    return std::chrono::steady_clock::now() - t0;
  });
  if (stopped.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
    gate.now();  // unblock an unbounded stop so the test can finish
    stopped.wait();
    ASSERT_TRUE(false) << "stop() did not return within 10 s with GPU work held";
  }
  const auto took = stopped.get();
  EXPECT_TRUE(took >= std::chrono::milliseconds(1900)) << "stop did not wait for the in-flight GPU work";
  EXPECT_TRUE(took < timingBound("StopWithGpuWorkInFlight", std::chrono::milliseconds(2200), std::chrono::seconds(5)))
      << "stop took " << std::chrono::duration_cast<std::chrono::milliseconds>(took).count() << " ms";
  const auto lines = MetalProgramBufferTestAccess::logLines(*rig.buffer);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0], std::string("[program-buffer] stop quarantined=3"));
  EXPECT_EQ(rig.buffer->diagnostics().status, std::string("stopped"));
  rig.buffer.reset();  // destroy the buffer with its handlers still pending
  gate.now();
  EXPECT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::lateHandlerRuns() >= lateBefore + 3; },
                         std::chrono::milliseconds(kGpuTimeoutMs)));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(MetalProgramBufferTestAccess::lateHandlerRuns(), lateBefore + 3);
}

// A stop with nothing in flight does not wait and logs nothing.
TEST(MetalProgramBuffer, StopWithNothingInFlightNeitherWaitsNorQuarantines) {
  MANUAL_RIG_OR_SKIP(rig);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 1));
  const auto t0 = std::chrono::steady_clock::now();
  rig.buffer->stop();
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(1500));
  EXPECT_TRUE(MetalProgramBufferTestAccess::logLines(*rig.buffer).empty());
}

// Resize hand-over (Task 6): the replacement continues the delivery sequence
// and counts the slots its stopped predecessor never decided.
TEST(MetalProgramBuffer, AReplacementContinuesTheSequenceAndCountsInheritedSlots) {
  MANUAL_RIG_OR_SKIP(rig, 2);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  const corevideo::core::ProgramLostSlot lost[] = {{3, corevideo::core::ProgramMissReason::GenerationChange},
                                                   {4, corevideo::core::ProgramMissReason::GenerationChange}};
  rig.buffer->inheritFromPredecessor(3, anchor, lost, 2, 41);
  ASSERT_TRUE(commitSolid(rig, 5, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 1));
  rig.clock->advanceTo(expectedDeadline(anchor, 5, 2));
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 5000));
  EXPECT_EQ(f.productionSlot, 5);
  EXPECT_EQ(f.deliverySequence, 42);
  const auto c = rig.buffer->scheduleCounters();
  EXPECT_EQ(c.misses[static_cast<std::size_t>(corevideo::core::ProgramMissReason::GenerationChange)], 2u);
  EXPECT_EQ(rig.buffer->diagnostics().underruns, 2u);
  EXPECT_EQ(rig.buffer->deliverySequenceEnd(), 42u);
  rig.buffer->stop();
}

// Task 5: the delivery thread records `now - deadline` after every wait that
// either reached its deadline or should have (the deadline was within one
// waiter cap when the wait began). A wait that returned at the 20 ms cap
// with its deadline still further away is not a deadline wake and is not
// recorded. The gated clock makes each wake a deliberate step.
TEST(MetalProgramBuffer, WakeLatenessIsRecordedOnEveryDeadlineWake) {
  MANUAL_RIG_OR_SKIP(rig, 3, /*gated*/ true);
  OpenClockOnExit open{rig.clock};
  auto d = rig.buffer->diagnostics();
  EXPECT_FALSE(d.wakeLatenessMeasured) << "no deadline wake yet: nothing to publish";
  EXPECT_FALSE(d.realtimePolicyApplied) << "this waiter applied no time-constraint policy";
  rig.clock->setRealtimePolicyApplied(true);
  EXPECT_TRUE(rig.buffer->diagnostics().realtimePolicyApplied) << "the waiter's own result is published";
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 2));
  const std::int64_t d0 = expectedDeadline(anchor, 0, 3);
  const std::int64_t d1 = expectedDeadline(anchor, 1, 3);
  // Leave the idle wait; the thread now waits on slot 0's deadline, 70 ms away.
  ASSERT_TRUE(eventually([&] { return rig.clock->waiting(); }));
  const auto started = rig.clock->waitsStarted();
  rig.clock->releaseOne();
  ASSERT_TRUE(eventually([&] { return rig.clock->waitsStarted() > started && rig.clock->waiting(); }));
  // A cap-bounded return (deadline still 70 ms away) is not a deadline wake.
  rig.clock->releaseOne();
  ASSERT_TRUE(eventually([&] { return rig.clock->waitsStarted() > started + 1 && rig.clock->waiting(); }));
  EXPECT_EQ(rig.buffer->wakeLateness().count(), 0u) << "a capped wait was recorded";
  // Woken 3 ms after slot 0's deadline.
  rig.clock->advanceTo(d0 + 3'000'000);
  rig.clock->releaseOne();
  ASSERT_TRUE(eventually([&] { return rig.buffer->diagnostics().delivered == 1 && rig.clock->waiting(); }));
  auto stats = rig.buffer->wakeLateness();
  EXPECT_EQ(stats.count(), 1u);
  EXPECT_EQ(stats.maxNs(), 3'000'000);
  EXPECT_EQ(stats.earlyWakes(), 0u);
  d = rig.buffer->diagnostics();
  EXPECT_TRUE(d.wakeLatenessMeasured);
  EXPECT_NEAR(d.wakeLatenessMaxMs, 3.0, 1e-9);
  EXPECT_NEAR(d.wakeLatenessP99Ms, 4.194304, 1e-9) << "3 ms lies in the (2^21, 2^22] ns bucket";
  // Returned 13.7 ms before slot 1's deadline (within one cap): an early wake, recorded.
  const auto beforeEarly = rig.clock->waitsStarted();
  rig.clock->releaseOne();
  ASSERT_TRUE(eventually([&] { return rig.clock->waitsStarted() > beforeEarly && rig.clock->waiting(); }));
  stats = rig.buffer->wakeLateness();
  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.earlyWakes(), 1u);
  // On time for slot 1.
  rig.clock->advanceTo(d1);
  rig.clock->releaseOne();
  ASSERT_TRUE(eventually([&] { return rig.buffer->diagnostics().delivered == 2; }));
  stats = rig.buffer->wakeLateness();
  EXPECT_EQ(stats.count(), 3u);
  EXPECT_EQ(stats.maxNs(), 3'000'000);
  rig.clock->open();
  rig.buffer->stop();
}

// Task 5, host sleep (owner decision 2026-12-02, review B1; Outcome A measured
// 2026-12-03: steady_clock advances across a Mac sleep). The Mac sleeps for
// 1 s after slot 0 is delivered: the slots whose deadlines fell inside the
// sleep (1..60, two of them rendered and ready) are underruns named HostSleep,
// nothing else; the anchor is unchanged and there is no restart, so slot 61
// is delivered on the original timeline. One log line names the sleep, from
// a diagnostics poll (never the delivery thread). The wake across the sleep
// is host sleep, not scheduler lateness, so it is not recorded as lateness.
TEST(MetalProgramBuffer, HostSleepSlotsAreUnderrunsNamedHostSleepAndLoggedOnce) {
  MANUAL_RIG_OR_SKIP(rig);
  rig.clock->enableHostClocks();
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 3; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  ASSERT_TRUE(gpuDone(rig, 3));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 0, 3), 1));
  ASSERT_EQ(rig.buffer->diagnostics().underruns, 0u);
  rig.clock->hostSleep(1'000'000'000);
  ASSERT_TRUE(eventually([&] { return rig.buffer->scheduleCounters().underruns >= 60; }));
  const auto threadId = MetalProgramBufferTestAccess::deliveryThreadId(*rig.buffer);
  auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.underruns, 60u);
  EXPECT_EQ(d.missHostSleep, 60u) << "every slot whose deadline fell inside the sleep";
  EXPECT_EQ(d.missNeverProduced, 0u);
  EXPECT_EQ(d.missGpuLate, 0u);
  EXPECT_EQ(d.firstMissSlot, 1);
  EXPECT_EQ(d.firstMissReason, "hostSleep");
  EXPECT_EQ(d.generation, 1u);
  EXPECT_EQ(d.status, "running");
  (void)rig.buffer->diagnostics();  // a second poll logs nothing more
  int sleepLines = 0;
  for (const auto& line : MetalProgramBufferTestAccess::logLines(*rig.buffer)) {
    if (line.rfind("[program-buffer] host-sleep", 0) != 0) continue;
    ++sleepLines;
    EXPECT_EQ(line, "[program-buffer] host-sleep slept_ns=1000000000 slots=60 outcome=A");
  }
  EXPECT_EQ(sleepLines, 1);
  EXPECT_NE(MetalProgramBufferTestAccess::lastLogThread(*rig.buffer), threadId) << "the delivery thread logged";
  EXPECT_LT(rig.buffer->wakeLateness().maxNs(), 100'000'000) << "the sleep itself was recorded as wake lateness";
  // Delivery resumes on the unchanged anchor.
  ASSERT_TRUE(commitSolid(rig, 61, anchor).has_value());
  ASSERT_TRUE(gpuDone(rig, 4));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 61, 3), 2));
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 0));
  EXPECT_EQ(f.productionSlot, 0);
  ASSERT_TRUE(rig.buffer->take(f, 0));
  EXPECT_EQ(f.productionSlot, 61);
  EXPECT_EQ(f.timelineTimestamp100ns, expectedDeadline(anchor, 61, 3) / 100);
  d = rig.buffer->diagnostics();
  EXPECT_EQ(d.underruns, 60u) << "flat after the wake";
  EXPECT_EQ(d.generation, 1u);
  rig.buffer->stop();
}

namespace {
int hostSleepLines(MetalProgramBuffer& buffer) {
  int n = 0;
  for (const auto& line : MetalProgramBufferTestAccess::logLines(buffer))
    if (line.rfind("[program-buffer] host-sleep", 0) == 0) ++n;
  return n;
}
}  // namespace

// Review fix 1: the sleep lands between the delivery thread's host-clock read
// and its now(). Without a consistent sample, that pass decides the slept
// slots under ordinary reasons (NeverProduced, ...) and the next pass's window
// lands on awake slots. With it, every slot inside the sleep is HostSleep.
namespace {
void expectSleepNamedHostSleepWhenArmed(Rig& rig, bool afterNow) {
  rig.clock->enableHostClocks();
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 3; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  ASSERT_TRUE(gpuDone(rig, 3));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 0, 3), 1));
  if (afterNow) rig.clock->armHostSleepAfterNextNow(1'000'000'000);
  else rig.clock->armHostSleepAfterNextHostSample(1'000'000'000);
  ASSERT_TRUE(eventually([&] { return rig.buffer->scheduleCounters().underruns >= 60; }));
  const auto passes = rig.clock->waitsStarted();
  ASSERT_TRUE(eventually([&] { return rig.clock->waitsStarted() >= passes + 3; }));
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.underruns, 60u);
  EXPECT_EQ(d.missHostSleep, 60u);
  EXPECT_EQ(d.missNeverProduced, 0u);
  rig.buffer->stop();
}
}  // namespace

// The same race with the sleep landing after now() but before the second host
// read: the pass must retake its sample rather than relabel a window ending at
// the pre-sleep now (awake slots), leaving the slept ones to ordinary reasons.
TEST(MetalProgramBuffer, AHostSleepLandingBetweenNowAndTheSecondHostSampleIsStillNamedHostSleep) {
  MANUAL_RIG_OR_SKIP(rig);
  expectSleepNamedHostSleepWhenArmed(rig, /*afterNow*/ true);
}

TEST(MetalProgramBuffer, AHostSleepLandingBetweenTheHostSampleAndNowIsStillNamedHostSleep) {
  MANUAL_RIG_OR_SKIP(rig);
  rig.clock->enableHostClocks();
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 3; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  ASSERT_TRUE(gpuDone(rig, 3));
  ASSERT_TRUE(advanceAndDeliver(rig, expectedDeadline(anchor, 0, 3), 1));
  rig.clock->armHostSleepAfterNextHostSample(1'000'000'000);
  ASSERT_TRUE(eventually([&] { return rig.buffer->scheduleCounters().underruns >= 60; }));
  // Let a few more passes run: a late relabel would show up as extra HostSleep misses.
  const auto passes = rig.clock->waitsStarted();
  ASSERT_TRUE(eventually([&] { return rig.clock->waitsStarted() >= passes + 3; }));
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.underruns, 60u);
  EXPECT_EQ(d.missHostSleep, 60u);
  EXPECT_EQ(d.missNeverProduced, 0u);
  EXPECT_EQ(hostSleepLines(*rig.buffer), 1);
  rig.buffer->stop();
}

// Review fix 2: a generation told to stop after a host sleep it had not yet
// observed (a resize swap on the first render tick after the wake). beginStop
// observes the sleep before stopping, so the window travels with the hand-over
// and the successor (created after the wake, so it never saw the sleep)
// counts the slept slots as HostSleep, once. The stopped generation counts
// nothing.
TEST(MetalProgramBuffer, AGenerationStoppedAfterAHostSleepHandsItsSleptSlotsOnAsHostSleep) {
  Rig a;
  if (!makeManualRig(a, 3, /*gated*/ true)) return;
  OpenClockOnExit openA{a.clock};
  a.clock->enableHostClocks();
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 3; ++s) ASSERT_TRUE(commitSolid(a, s, anchor).has_value()) << "slot " << s;
  ASSERT_TRUE(gpuDone(a, 3));
  ASSERT_TRUE(eventually([&] { return a.clock->waiting(); }));
  auto started = a.clock->waitsStarted();
  a.clock->releaseOne();  // leaves the idle wait (host clocks observed: primed)
  ASSERT_TRUE(eventually([&] { return a.clock->waitsStarted() > started && a.clock->waiting(); }));
  const std::int64_t d0 = expectedDeadline(anchor, 0, 3);
  a.clock->advanceTo(d0);
  a.clock->releaseOne();
  ASSERT_TRUE(eventually([&] { return a.buffer->diagnostics().delivered == 1 && a.clock->waiting(); }));
  // The Mac sleeps 1 s; A's delivery thread is still inside its (gated) wait.
  a.clock->hostSleep(1'000'000'000);
  a.buffer->beginStop();
  std::int64_t from = 0, to = -1;
  ASSERT_TRUE(a.buffer->hostSleepWindow(from, to)) << "beginStop did not observe the sleep";
  EXPECT_EQ(from, d0);
  EXPECT_EQ(to, d0 + 1'000'000'000);
  std::array<corevideo::core::ProgramLostSlot, 128> lost;
  const std::size_t lostCount = a.buffer->lostAtStop(lost.data(), lost.size());
  const auto first = a.buffer->nextUndecidedSlot();
  ASSERT_TRUE(first.has_value());
  // The successor is created after the wake: it never sees the sleep itself.
  Rig b;
  if (!makeManualRig(b, 3)) return;
  b.clock->advanceTo(d0 + 1'000'000'000);
  b.buffer->inheritFromPredecessor(*first, anchor, lost.data(), lostCount, a.buffer->deliverySequenceEnd(), from, to);
  ASSERT_TRUE(eventually([&] { return b.buffer->scheduleCounters().underruns >= 60; }));
  // Production path only: the adapter reads every generation with
  // diagnosticsQuiet() (no logging) and the retirer runs finishStop() on the
  // retiring one. Only A observed the sleep, so A's finishStop must log it.
  const auto db = b.buffer->diagnosticsQuiet();
  EXPECT_EQ(db.missHostSleep, 60u) << "slots 1..60, whose deadlines fell inside the sleep";
  EXPECT_EQ(db.missNeverProduced, 0u);
  EXPECT_EQ(db.missGenerationChange, 0u) << "slots 1 and 2 were lost to the stop, but inside the sleep";
  EXPECT_EQ(db.underruns, 60u);
  a.clock->open();
  a.buffer->finishStop();
  EXPECT_EQ(hostSleepLines(*a.buffer), 1) << "the retiring generation's host-sleep line was dropped";
  const auto da = a.buffer->diagnosticsQuiet();
  EXPECT_EQ(da.underruns, 0u) << "the stopped generation counts nothing: the sleep is counted once";
  EXPECT_EQ(da.missHostSleep + db.missHostSleep, 60u);
  EXPECT_EQ(hostSleepLines(*a.buffer) + hostSleepLines(*b.buffer), 1);
  b.buffer->stop();
}

// Review fix 2: two generations that both observe one sleep (a prepared
// successor already running when the Mac slept) share the adapter's log key,
// so the sleep is logged once, not once per generation. A later, different
// sleep is logged again.
TEST(MetalProgramBuffer, TwoGenerationsSeeingOneSleepLogItOnce) {
  Rig a, b;
  if (!makeManualRig(a) || !makeManualRig(b)) return;
  const auto keys = MetalProgramBuffer::makeLogKeys();
  a.buffer->shareLogKeys(keys);
  b.buffer->shareLogKeys(keys);
  for (Rig* r : {&a, &b}) {
    r->clock->enableHostClocks();
    const auto s0 = r->clock->waitsStarted();
    ASSERT_TRUE(eventually([&] { return r->clock->waitsStarted() >= s0 + 2; })) << "idle passes prime the detector";
  }
  const auto observed = [](Rig& r, std::uint64_t n) {
    return eventually([&] { return MetalProgramBufferTestAccess::hostSleepsObserved(*r.buffer) >= n; });
  };
  a.clock->hostSleep(1'000'000'000);
  b.clock->hostSleep(1'000'000'000);
  ASSERT_TRUE(observed(a, 1));
  ASSERT_TRUE(observed(b, 1));
  (void)a.buffer->diagnostics();
  (void)b.buffer->diagnostics();
  EXPECT_EQ(hostSleepLines(*a.buffer) + hostSleepLines(*b.buffer), 1);
  a.clock->hostSleep(2'000'000'000);
  b.clock->hostSleep(2'000'000'000);
  ASSERT_TRUE(observed(a, 2));
  ASSERT_TRUE(observed(b, 2));
  (void)a.buffer->diagnostics();
  (void)b.buffer->diagnostics();
  EXPECT_EQ(hostSleepLines(*a.buffer) + hostSleepLines(*b.buffer), 2);
  a.buffer->stop();
  b.buffer->stop();
}

// Review fix 3: a refused time-constraint policy is logged once, with its
// kern_return_t, off the delivery thread; realtimePolicyApplied stays false.
TEST(MetalProgramBuffer, ARefusedRealtimePolicyIsLoggedOnceOffTheDeliveryThread) {
  MANUAL_RIG_OR_SKIP(rig);
  rig.clock->setRealtimePolicyRefused(46);  // KERN_NOT_SUPPORTED
  const auto threadId = MetalProgramBufferTestAccess::deliveryThreadId(*rig.buffer);
  auto d = rig.buffer->diagnostics();
  (void)rig.buffer->diagnostics();
  EXPECT_FALSE(d.realtimePolicyApplied);
  int lines = 0;
  for (const auto& line : MetalProgramBufferTestAccess::logLines(*rig.buffer)) {
    if (line.rfind("[program-buffer] realtime-policy", 0) != 0) continue;
    ++lines;
    EXPECT_EQ(line, "[program-buffer] realtime-policy refused kern_return=46");
  }
  EXPECT_EQ(lines, 1);
  EXPECT_NE(MetalProgramBufferTestAccess::lastLogThread(*rig.buffer), threadId);
  rig.buffer->stop();
}

// Review fixes 2: the shared key is monotonic. A generation that flushes an
// OLDER sleep after a newer one was already logged prints nothing.
TEST(MetalProgramBuffer, ALateFlushOfAnOlderSleepDoesNotPrint) {
  Rig a, b;
  if (!makeManualRig(a) || !makeManualRig(b)) return;
  const auto keys = MetalProgramBuffer::makeLogKeys();
  a.buffer->shareLogKeys(keys);
  b.buffer->shareLogKeys(keys);
  for (Rig* r : {&a, &b}) {
    r->clock->enableHostClocks();
    const auto s0 = r->clock->waitsStarted();
    ASSERT_TRUE(eventually([&] { return r->clock->waitsStarted() >= s0 + 2; }));
  }
  const auto observed = [](Rig& r, std::uint64_t n) {
    return eventually([&] { return MetalProgramBufferTestAccess::hostSleepsObserved(*r.buffer) >= n; });
  };
  a.clock->hostSleep(1'000'000'000);  // A sees the first sleep only, and does not flush yet
  b.clock->hostSleep(1'000'000'000);
  ASSERT_TRUE(observed(a, 1));
  ASSERT_TRUE(observed(b, 1));
  b.clock->hostSleep(2'000'000'000);  // B also sees a second, later sleep
  ASSERT_TRUE(observed(b, 2));
  (void)b.buffer->diagnostics();      // B logs (both its sleeps, one line)
  ASSERT_EQ(hostSleepLines(*b.buffer), 1);
  (void)a.buffer->diagnostics();      // A's late flush of the older sleep
  EXPECT_EQ(hostSleepLines(*a.buffer), 0) << "an older sleep was logged after a newer one";
  a.buffer->stop();
  b.buffer->stop();
}

// Review fixes 2: a refused-policy line still pending when a generation
// retires is logged by finishStop() (the production retire path), and one
// Program logs it once, not once per generation.
TEST(MetalProgramBuffer, ARefusedPolicyIsLoggedAtRetireAndOncePerProgram) {
  Rig a, b;
  if (!makeManualRig(a) || !makeManualRig(b)) return;
  const auto keys = MetalProgramBuffer::makeLogKeys();
  a.buffer->shareLogKeys(keys);
  b.buffer->shareLogKeys(keys);
  a.clock->setRealtimePolicyRefused(46);
  b.clock->setRealtimePolicyRefused(46);
  a.buffer->stop();  // never polled: only the retire path can log it
  const auto lines = [](MetalProgramBuffer& buffer) {
    int n = 0;
    for (const auto& line : MetalProgramBufferTestAccess::logLines(buffer))
      if (line.rfind("[program-buffer] realtime-policy", 0) == 0) ++n;
    return n;
  };
  EXPECT_EQ(lines(*a.buffer), 1) << "the retiring generation's refused-policy line was dropped";
  (void)b.buffer->diagnostics();
  b.buffer->stop();
  EXPECT_EQ(lines(*a.buffer) + lines(*b.buffer), 1) << "logged once per generation, not once per Program";
}

// MEASUREMENT HARNESS (run by hand, engine-free): the real buffer on the
// production Mach waiter (makeProgramDeliveryWaiter), a 60 Hz render loop that
// derives its production slot from steady_clock like the core's render loop
// (so after a host sleep it resumes at the current slot), and a consumer that
// drains and polls diagnostics once a second (which emits any host-sleep line).
// COREVIDEO_SLEEP_HARNESS_SECONDS sets the duration (default 60). Prints the
// counters, the wake lateness and whether the time-constraint policy applied.
TEST(MetalProgramBuffer, DISABLED_RealClockHarnessReport) {
  Rig rig;
  if (!makeRigWith(rig, 3, corevideo::compositor::makeProgramDeliveryWaiter())) return;
  const char* raw = std::getenv("COREVIDEO_SLEEP_HARNESS_SECONDS");
  const std::int64_t seconds = raw ? std::max<std::int64_t>(1, std::atoll(raw)) : 60;
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  const std::int64_t end = anchor + seconds * 1'000'000'000;
  std::int64_t nextPoll = anchor + 1'000'000'000;
  std::int64_t lastSlot = -1;
  std::uint64_t committed = 0;
  ProgramFrame f;
  for (;;) {
    const std::int64_t now = steadyNowNs();
    if (now >= end) break;
    const std::int64_t slot = now < anchor ? 0 : (now - anchor) * 60 / 1'000'000'000;
    if (slot > lastSlot) {
      if (commitSolid(rig, slot, anchor).has_value()) ++committed;
      lastSlot = slot;
    }
    if (now >= nextPoll) {
      while (rig.buffer->take(f, 0)) {}
      (void)rig.buffer->diagnostics();
      nextPoll = now + 1'000'000'000;
    }
    sleepUntilNs(productionTime(anchor, lastSlot + 1));
  }
  while (rig.buffer->take(f, 0)) {}
  const auto d = rig.buffer->diagnostics();
  const auto wake = rig.buffer->wakeLateness();
  rig.buffer->stop();
  std::printf("[harness] seconds=%lld committed=%llu delivered=%llu underruns=%llu hostSleep=%llu neverProduced=%llu "
              "gpuLate=%llu realtimePolicyApplied=%d wakes=%llu early=%llu p50<=%lld ns p99<=%lld ns max=%lld ns\n",
              static_cast<long long>(seconds), static_cast<unsigned long long>(committed),
              static_cast<unsigned long long>(d.delivered), static_cast<unsigned long long>(d.underruns),
              static_cast<unsigned long long>(d.missHostSleep), static_cast<unsigned long long>(d.missNeverProduced),
              static_cast<unsigned long long>(d.missGpuLate), d.realtimePolicyApplied ? 1 : 0,
              static_cast<unsigned long long>(wake.count()), static_cast<unsigned long long>(wake.earlyWakes()),
              static_cast<long long>(wake.percentileUpperBoundNs(0.5)),
              static_cast<long long>(wake.percentileUpperBoundNs(0.99)), static_cast<long long>(wake.maxNs()));
  for (const auto& line : MetalProgramBufferTestAccess::logLines(*rig.buffer)) std::printf("[harness] log: %s\n", line.c_str());
  EXPECT_GT(d.delivered, 0u);
}

#endif
