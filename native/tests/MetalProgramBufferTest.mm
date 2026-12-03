// MetalProgramBuffer (S3, part 1): slots on a real Metal device, readiness
// proven by real GPU completion (a held command buffer really completes late,
// never faked), scheduled delivery on a real thread.
//
// Expected deadlines are computed here with integer arithmetic from the
// documented rule (deadline of slot s at depth d = anchor + ceil((s + d) * 1e9
// / 60)), never by calling the timeline under test.
//
// Timing note: these tests run on the real clock. Each one leaves the delivery
// thread at least ~16 ms of slack (one 60 Hz period) between the event it
// waits for and the next deadline that would change a counter, and the tests
// that assert "no underrun" stop the buffer right after their last expected
// delivery. A machine that stalls the test thread for more than a frame period
// can still fail them; that is load, not the property under test.

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "compositor/MetalProgramBuffer.h"
#include "compositor/MetalProgramBufferTestAccess.h"
#include "graphics/GraphicsPreparedResource.h"

namespace {

using corevideo::compositor::MetalProgramBuffer;
using corevideo::compositor::MetalProgramBufferConfig;
using corevideo::compositor::MetalProgramBufferTestAccess;
using corevideo::modules::ProgramFrame;

std::int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// macOS timer leeway grows with the timeout (a 30 ms sleep was observed to
// return ~7 ms late), so sleep half the remaining time per step.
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
// every wait runs to min(deadline, now + cap). With the production cap (20 ms)
// stop latency comes from the cap alone. A longer cap amplifies what a join on
// the render thread would cost, so a blocking beginStop() is caught with a
// load-tolerant bound.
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
// (MonitorRenderFaultInjectionTest.cpp). By default a looser bound that still
// catches the failure mode is asserted and the strict one is announced as skipped.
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
};

// The vendored gtest predates GTEST_SKIP: a machine without a usable Metal
// device logs the reason and returns green (MetalCompositorTest.cpp pattern).
bool makeRig(Rig& rig, int depth = 3, std::int64_t uninterruptibleCapNs = 0) {
  rig.device = MTLCreateSystemDefaultDevice();
  if (!rig.device) {
    std::fprintf(stderr, "[ SKIPPED ] no Metal device\n");
    return false;
  }
  rig.queue = [rig.device newCommandQueue];
  std::string error;
  MetalProgramBufferConfig config;
  config.depth = depth;
  std::unique_ptr<corevideo::core::IProgramDeliveryWaiter> waiter;
  if (uninterruptibleCapNs > 0) waiter = std::make_unique<UninterruptibleWaiter>(uninterruptibleCapNs);
  else waiter = corevideo::core::makeSteadyDeliveryWaiter();
  rig.buffer = MetalProgramBuffer::create(rig.device, config, std::move(waiter), error);
  if (!rig.buffer) throw std::runtime_error("MetalProgramBuffer::create failed: " + error);
  return true;
}

#define RIG_OR_SKIP(rig, ...)          \
  Rig rig;                             \
  if (!makeRig(rig, ##__VA_ARGS__)) return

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

// Poll diagnostics until `delivered` reaches n (2 s cap).
bool waitDelivered(MetalProgramBuffer& buffer, std::uint64_t n) {
  const auto cap = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < cap) {
    if (buffer.diagnostics().delivered >= n) return true;
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  return buffer.diagnostics().delivered >= n;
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

}  // namespace

TEST(MetalProgramBuffer, DeliversEachCommittedFrameOnceInSlotOrderAtItsDeadline) {
  RIG_OR_SKIP(rig);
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
  EXPECT_EQ(d.capacity, 8);
}

TEST(MetalProgramBuffer, HeldGpuCompletionIsAMissNeverALateDelivery) {
  RIG_OR_SKIP(rig);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  // Slot 4, not 2: slot 4 queues behind held slot 1 and needs ~50 ms of slack,
  // because a GPU resuming from a CPU-signalled event was measured at 7.7-13.9 ms
  // (too close to one 16.7 ms period). Slots 2 and 3 are never produced.
  ASSERT_TRUE(commitSolid(rig, 4, anchor).has_value());

  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 200));
  EXPECT_EQ(f.productionSlot, 0);
  // Release slot 1's gate once its slot has been decided as a miss, so its
  // completion is provably late (the brief's "2 ms after deadline(1)", made
  // exact).
  sleepUntilNs(expectedDeadline(anchor, 1, 3) - 1'000'000);
  const auto spinCap = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (rig.buffer->diagnostics().deadlineMisses < 1 && std::chrono::steady_clock::now() < spinCap)
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  ASSERT_TRUE(steadyNowNs() >= expectedDeadline(anchor, 1, 3));
  const std::int64_t releasedAt = steadyNowNs();
  gate.now();
  const bool second = rig.buffer->take(f, 200);
  const auto mid = rig.buffer->diagnostics();
  ASSERT_TRUE(second) << "no second delivery; released " << (releasedAt - expectedDeadline(anchor, 1, 3)) / 1000
                      << " us after deadline(1); delivered " << mid.delivered << " underruns " << mid.underruns
                      << " gpuNotReady " << mid.gpuNotReady << " deadlineMisses " << mid.deadlineMisses;
  EXPECT_EQ(f.productionSlot, 4) << "got slot " << f.productionSlot
                                 << ": slot 1 completed after its deadline and must never be delivered";
  rig.buffer->stop();
  EXPECT_FALSE(rig.buffer->take(f, 0));
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.deadlineMisses, 1u);
  EXPECT_EQ(d.underruns, 3u);  // slot 1 (GPU late), slots 2 and 3 (never produced)
  EXPECT_EQ(d.gpuNotReady, 1u);
  EXPECT_EQ(d.delivered, 2u);
}

TEST(MetalProgramBuffer, RetainedSlotKeepsItsPixelsAfterLaterRenders) {
  RIG_OR_SKIP(rig);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  MetalProgramBufferTestAccess::armRetainOnDeliver(*rig.buffer, 0);
  ASSERT_TRUE(commitSolid(rig, 0, anchor, {1, 0, 0, 1}).has_value());
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 200));
  EXPECT_EQ(f.productionSlot, 0);
  const Rgba others[] = {{0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 1}};
  for (int s = 1; s <= 12; ++s) {
    sleepUntilNs(productionTime(anchor, s));
    ASSERT_TRUE(commitSolid(rig, s, anchor, others[s % 3]).has_value()) << "slot " << s;
    rig.buffer->take(f, 0);  // consume whatever has been delivered so far
  }
  ASSERT_TRUE(waitDelivered(*rig.buffer, 13));
  while (rig.buffer->take(f, 0)) {
  }
  EXPECT_EQ(MetalProgramBufferTestAccess::centerPixel(*rig.buffer, 0), 0xFFFF0000u);
  MetalProgramBufferTestAccess::releaseDelivered(*rig.buffer, 0);
  rig.buffer->stop();
}

TEST(MetalProgramBuffer, NoFreeSlotRefusesImmediatelyWithoutBlocking) {
  RIG_OR_SKIP(rig);
  // A far anchor (500 ms) so no deadline passes while the slots are committed:
  // a missed slot would also count an overflow. The property is unchanged.
  const std::int64_t anchor = steadyNowNs() + 500'000'000;
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  for (int s = 0; s < 8; ++s) ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s;
  const auto t0 = std::chrono::steady_clock::now();
  const auto refused = rig.buffer->beginFrame(8, anchor);
  const auto elapsed = std::chrono::steady_clock::now() - t0;
  EXPECT_FALSE(refused.has_value());
  // A refusal that blocked would wait on the held GPU (indefinitely here).
  EXPECT_TRUE(elapsed < timingBound("NoFreeSlot refusal", std::chrono::milliseconds(2), std::chrono::milliseconds(50)));
  EXPECT_EQ(rig.buffer->diagnostics().overflows, 1u);
  gate.now();
  rig.buffer->stop();
}

TEST(MetalProgramBuffer, StalledConsumerDropsOldestAndNeverPinsSlots) {
  RIG_OR_SKIP(rig);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  for (int s = 0; s < 30; ++s) {
    sleepUntilNs(productionTime(anchor, s));
    ASSERT_TRUE(commitSolid(rig, s, anchor).has_value()) << "slot " << s << " refused";
  }
  ASSERT_TRUE(waitDelivered(*rig.buffer, 30));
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
  RIG_OR_SKIP(rig);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 200));
  ASSERT_TRUE(rig.buffer->take(f, 200));
  rig.buffer->stop();
  rig.buffer->stop();
  const auto d = rig.buffer->diagnostics();
  EXPECT_EQ(d.status, std::string("stopped"));
  EXPECT_EQ(d.activeFrames, 0);
  EXPECT_EQ(d.delivered, 2u);
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(rig.buffer->take(f, 20));
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(18));
  EXPECT_FALSE(rig.buffer->beginFrame(2, anchor).has_value());
}

TEST(MetalProgramBuffer, StopIsBoundedWhileWaitingOnAFarDeadline) {
  RIG_OR_SKIP(rig, 3, corevideo::core::kMaxProgramDeliveryWaitNs);
  const std::int64_t anchor = steadyNowNs() + 10'000'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  std::this_thread::sleep_for(std::chrono::milliseconds(30));  // the thread is now waiting on ~10 s
  const auto t0 = std::chrono::steady_clock::now();
  rig.buffer->stop();
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(50));
}

namespace {
struct DestructorLog {
  std::mutex mutex;
  std::vector<std::thread::id> ids;
};
}  // namespace

TEST(MetalProgramBuffer, DeliveryThreadNeverRunsAFrameDestructor) {
  auto log = std::make_shared<DestructorLog>();
  log->ids.reserve(64);
  std::thread::id deliveryId;
  {
    RIG_OR_SKIP(rig);
    deliveryId = MetalProgramBufferTestAccess::deliveryThreadId(*rig.buffer);
    const std::int64_t anchor = steadyNowNs() + 20'000'000;
    for (int s = 0; s < 30; ++s) {
      ProgramFrame frame = frameFor(s);
      frame.renderPlanEvidence = std::shared_ptr<const corevideo::modules::CompositorRenderPlan>(
          new corevideo::modules::CompositorRenderPlan(), [log](const corevideo::modules::CompositorRenderPlan* p) {
            {
              std::lock_guard<std::mutex> lock(log->mutex);
              log->ids.push_back(std::this_thread::get_id());
            }
            delete p;
          });
      sleepUntilNs(productionTime(anchor, s));
      ASSERT_TRUE(commitSolid(rig, s, anchor, {0, 0, 1, 1}, std::move(frame)).has_value()) << "slot " << s;
    }
    ASSERT_TRUE(waitDelivered(*rig.buffer, 30));
    ProgramFrame f;
    while (rig.buffer->take(f, 0)) {
    }
    f = ProgramFrame{};
    rig.buffer->stop();
  }
  std::lock_guard<std::mutex> lock(log->mutex);
  EXPECT_EQ(log->ids.size(), 30u);
  for (const auto& id : log->ids) EXPECT_TRUE(id != deliveryId) << "a frame destructor ran on the delivery thread";
}

TEST(MetalProgramBuffer, BeginStopIsNonBlockingAndCountsNothingAfter) {
  // A 200 ms uninterruptible cap: the delivery thread sits in its wait for
  // deadline(0) (~70 ms after the anchor is taken), so a join inside beginStop()
  // would block for ~40 ms, well over the load-tolerant bound.
  RIG_OR_SKIP(rig, 3, 200'000'000);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*rig.buffer)};
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  sleepUntilNs(anchor + 10'000'000);  // past the first idle wait, into the deadline(0) wait
  const auto t0 = std::chrono::steady_clock::now();
  rig.buffer->beginStop();
  EXPECT_TRUE(std::chrono::steady_clock::now() - t0 <
              timingBound("beginStop", std::chrono::milliseconds(1), std::chrono::milliseconds(15)));
  const auto underrunsAtStop = rig.buffer->diagnostics().underruns;
  sleepUntilNs(expectedDeadline(anchor, 3, 3) + 2'000'000);
  EXPECT_EQ(rig.buffer->diagnostics().underruns, underrunsAtStop);
  gate.now();
  const auto t1 = std::chrono::steady_clock::now();
  rig.buffer->finishStop();
  EXPECT_TRUE(std::chrono::steady_clock::now() - t1 < std::chrono::milliseconds(2200));
}

TEST(MetalProgramBuffer, BufferDoesNotRetainGraphicsPreparationLeases) {
  RIG_OR_SKIP(rig);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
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
  RIG_OR_SKIP(rig);
  const std::int64_t anchor = steadyNowNs() + 500'000'000;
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
// successful one. With this schedule Idle means "no timeline yet", and a
// REFUSED first admission still creates the timeline, so without the wake the
// thread sleeps through its idle wait with slot 0's deadline already set.
// The waiter's idle wait lasts up to 1 s unless woken, which turns "woken late"
// into a deterministic failure.
namespace {
class LongIdleWaiter final : public corevideo::core::IProgramDeliveryWaiter {
 public:
  std::int64_t nowNs() override { return steadyNowNs(); }
  void waitUntil(std::int64_t deadlineNs) override { inner_->waitUntil(deadlineNs); }
  void waitIdle() override {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::seconds(1), [this] { return woken_; });
    woken_ = false;
  }
  void wake() override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      woken_ = true;
    }
    cv_.notify_all();
    inner_->wake();
  }

 private:
  std::unique_ptr<corevideo::core::IProgramDeliveryWaiter> inner_ = corevideo::core::makeSteadyDeliveryWaiter();
  std::mutex mutex_;
  std::condition_variable cv_;
  bool woken_ = false;
};

// Another clock domain: steady_clock minus 10 s. Waits are translated back.
class OffsetClockWaiter final : public corevideo::core::IProgramDeliveryWaiter {
 public:
  static constexpr std::int64_t kOffsetNs = 10'000'000'000;
  std::int64_t nowNs() override { return inner_->nowNs() - kOffsetNs; }
  void waitUntil(std::int64_t deadlineNs) override { inner_->waitUntil(deadlineNs + kOffsetNs); }
  void waitIdle() override { inner_->waitIdle(); }
  void wake() override { inner_->wake(); }

 private:
  std::unique_ptr<corevideo::core::IProgramDeliveryWaiter> inner_ = corevideo::core::makeSteadyDeliveryWaiter();
};

std::shared_ptr<MetalProgramBuffer> makeBuffer(Rig& rig, int depth,
                                               std::unique_ptr<corevideo::core::IProgramDeliveryWaiter> waiter) {
  rig.device = MTLCreateSystemDefaultDevice();
  if (!rig.device) {
    std::fprintf(stderr, "[ SKIPPED ] no Metal device\n");
    return nullptr;
  }
  rig.queue = [rig.device newCommandQueue];
  MetalProgramBufferConfig config;
  config.depth = depth;
  std::string error;
  rig.buffer = MetalProgramBuffer::create(rig.device, config, std::move(waiter), error);
  if (!rig.buffer) throw std::runtime_error("MetalProgramBuffer::create failed: " + error);
  return rig.buffer;
}
}  // namespace

TEST(MetalProgramBuffer, AnAdmissionWhileTheDeliveryThreadIsIdleWakesItEvenWhenRefused) {
  Rig rig;
  if (!makeBuffer(rig, 2, std::make_unique<LongIdleWaiter>())) return;
  // Let the delivery thread reach its idle wait.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const int capacity = rig.buffer->slotCount();
  for (int i = 0; i < capacity; ++i) IOSurfaceIncrementUseCount(MetalProgramBufferTestAccess::surface(*rig.buffer, i));
  const std::int64_t anchor = steadyNowNs() + 10'000'000;
  const auto refused = rig.buffer->beginFrame(0, anchor);
  for (int i = 0; i < capacity; ++i) IOSurfaceDecrementUseCount(MetalProgramBufferTestAccess::surface(*rig.buffer, i));
  ASSERT_FALSE(refused.has_value()) << "every surface was in use";
  // Slot 0 (refused, never produced) must be counted at its deadline, not
  // after the waiter's 1 s idle wait.
  sleepUntilNs(expectedDeadline(anchor, 0, 2) + 15'000'000);
  const auto d = rig.buffer->diagnostics();
  EXPECT_GE(d.underruns, 1u) << "the delivery thread slept through the admission";
  rig.buffer->stop();
}

// Review carry (b): completion and submission stamps come from the waiter's
// clock, the same one the delivery thread decides with. On a waiter whose
// domain is 10 s behind steady_clock, a steady_clock completion stamp would
// read 10 s after every deadline and no frame would ever deliver.
TEST(MetalProgramBuffer, CompletionStampsUseTheDeliveryWaitersClock) {
  Rig rig;
  auto waiter = std::make_unique<OffsetClockWaiter>();
  auto* clock = waiter.get();
  if (!makeBuffer(rig, 3, std::move(waiter))) return;
  const std::int64_t anchor = clock->nowNs() + 20'000'000;
  ASSERT_TRUE(commitSolid(rig, 0, anchor).has_value());
  ASSERT_TRUE(commitSolid(rig, 1, anchor).has_value());
  ProgramFrame f;
  ASSERT_TRUE(rig.buffer->take(f, 500)) << "an on-time frame was judged late: two clock domains";
  EXPECT_EQ(f.productionSlot, 0);
  EXPECT_EQ(f.timelineTimestamp100ns, expectedDeadline(anchor, 0, 3) / 100);
  ASSERT_TRUE(rig.buffer->take(f, 500));
  EXPECT_EQ(f.productionSlot, 1);
  rig.buffer->stop();
  EXPECT_EQ(rig.buffer->diagnostics().underruns, 0u);
}

#endif
