// MetalCompositorAdapter wired to MetalProgramBuffer behind
// COREVIDEO_MAC_PROGRAM_BUFFER=1 (macOS Program buffer S3, part 2). Real
// device, real GPU completion, real delivery thread.
//
// Clock: the delivery tests put the compositor's buffer on ManualDeliveryClock
// (ProgramDeliveryTestClock.h) through the startup-only waiter-factory seam.
// They render, wait for the real GPU however slow it is, then advance past
// each deadline. They used to run on the real clock and failed on the macOS CI
// runner, whose paravirtual GPU completed frames after their real-time deadlines.
//
// Expected deadlines are computed here from the documented rule (deadline of
// slot s at depth d = anchor + ceil((s + d) * 1e9 / 60)), never by calling the
// timeline under test. Fixture constants ("degraded", "graphics-preparing",
// "live") are literals, not values read back from the buffer.

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <Metal/Metal.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "compositor/CompositorFaultInjection.h"
#include "compositor/MetalProgramBuffer.h"
#include "compositor/MetalProgramBufferTestAccess.h"
#include "ProgramDeliveryTestClock.h"
#include "modules/Interfaces.h"

namespace {

using namespace corevideo::modules;
using corevideo::compositor::MetalProgramBufferTestAccess;
using corevideo::testing::eventually;
using corevideo::testing::ManualDeliveryClock;

constexpr const char* kGate = "COREVIDEO_MAC_PROGRAM_BUFFER";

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
    std::this_thread::sleep_for(std::chrono::nanoseconds(remaining > 1'000'000 ? remaining / 2 : remaining));
  }
}

std::int64_t periodsNs(std::int64_t n) { return (n * 1'000'000'000 + 59) / 60; }  // ceil(n * 1e9 / 60)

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

bool hasWarning(const ProgramFrame& frame, const std::string& warning) {
  return std::find(frame.warnings.begin(), frame.warnings.end(), warning) != frame.warnings.end();
}

CompositorRenderPlanLayer solidLayer(const std::string& id) {
  CompositorRenderPlanLayer layer;
  layer.layerId = "layer:" + id;
  layer.kind = "participant-video";
  layer.participantId = id;
  layer.sourceId = "zoom:" + id;
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.order = 0;
  return layer;
}

CompositorRenderPlanLayer overlayLayer(const std::string& id) {
  CompositorRenderPlanLayer layer;
  layer.layerId = "overlay:" + id;
  layer.kind = "overlay-lower-third";
  layer.rect = {0.f, 0.5f, 1.f, 0.5f};
  layer.order = 10;
  layer.hasOverlayContent = true;
  layer.overlay.text = "ADA OTIENO";
  layer.overlay.title = "AETHELRED LABS";
  layer.overlay.brandColor = "#ff0000";
  layer.overlay.brandBackgroundColor = "#0c1118";
  layer.overlay.keyPhase = "on-air";
  layer.overlay.keyProgress = 1.f;
  return layer;
}

// 1920x1080 (the buffer's slot size), light display tick.
CompositorRenderPlan plainPlan(const std::string& id) {
  CompositorRenderPlan plan;
  plan.renderPlanId = id;
  plan.width = 1920;
  plan.height = 1080;
  plan.skipCpuReadback = true;
  plan.layers.push_back(solidLayer("bg"));
  return plan;
}

// The overlay preparation worker can be BLOCKED (hard 1.5 s timeout), so a
// cold raster is guaranteed rather than raced.
std::atomic<bool> gPrepareBlocked{false};
std::mutex gPrepareMutex;
std::condition_variable gPrepareCv;
void prepareHook() {
  std::unique_lock<std::mutex> lock(gPrepareMutex);
  gPrepareCv.wait_for(lock, std::chrono::milliseconds(1500), [] { return !gPrepareBlocked.load(); });
}
// Declare AFTER the compositor: destroyed first, so a blocked worker is released before the join.
struct PrepareBlockScope {
  PrepareBlockScope() {
    gPrepareBlocked = true;
    corevideo::compositor::setOverlayRasterPrepareHookForTest(&prepareHook);
  }
  ~PrepareBlockScope() {
    {
      std::lock_guard<std::mutex> lock(gPrepareMutex);
      gPrepareBlocked = false;
    }
    gPrepareCv.notify_all();
    corevideo::compositor::setOverlayRasterPrepareHookForTest(nullptr);
  }
};

struct GateGuard {
  std::function<void()> release;
  ~GateGuard() {
    if (release) release();
  }
};

// The vendored gtest has no fixtures: every test starts with this guard, which
// unsets the gate on entry and on exit (assertions throw, so RAII).
struct GateEnvGuard {
  GateEnvGuard() { unsetenv(kGate); }
  ~GateEnvGuard() { unsetenv(kGate); }
};

// Null (logged) when the machine has no usable Metal device.
std::unique_ptr<ICompositor> make() {
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device) {
    std::fprintf(stderr, "[ SKIPPED ] no Metal device\n");
    return nullptr;
  }
  return createMetalCompositor();
}

ProgramFrame renderTimed(ICompositor& c, const CompositorRenderPlan& plan, std::int64_t slot, std::int64_t anchor) {
  c.setProgramProductionTiming(slot, anchor);
  return c.render(plan, {});
}

// While alive, every Program buffer the compositor prepares runs on a fresh
// ManualDeliveryClock (owned by that buffer). `clock` is the latest one.
struct ManualClockScope {
  ManualDeliveryClock* clock = nullptr;
  ManualClockScope() {
    MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest([this] {
      auto made = std::make_unique<ManualDeliveryClock>();
      clock = made.get();
      return std::unique_ptr<corevideo::core::IProgramDeliveryWaiter>(std::move(made));
    });
  }
  ~ManualClockScope() { MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest(nullptr); }
};

constexpr int kGpuTimeoutMs = 10'000;  // real-time ceiling for the GPU, never asserted on

bool gpuDone(ICompositor& c, std::uint64_t completions) {
  auto buffer = MetalProgramBufferTestAccess::of(c);
  return buffer && MetalProgramBufferTestAccess::waitForCompletions(*buffer, completions, kGpuTimeoutMs);
}

// Advance to `ns` and wait until the delivery thread has delivered EXACTLY
// `delivered` frames (time does not move again, so the count cannot run on).
bool advanceAndDeliver(ICompositor& c, ManualDeliveryClock& clock, std::int64_t ns, std::uint64_t delivered) {
  clock.advanceTo(ns);
  return eventually([&] { return c.programBufferDiagnostics().delivered >= delivered; }) &&
         c.programBufferDiagnostics().delivered == delivered;
}


// 1280x720: a mid-session canvas resize (Task 6).
CompositorRenderPlan sizedPlan(const std::string& id, int width, int height) {
  auto plan = plainPlan(id);
  plan.width = width;
  plan.height = height;
  return plan;
}

// Forwards to a clock the test scope owns, so the scope can move every
// generation's clock even after that generation's buffer is destroyed.
class ForwardingWaiter final : public corevideo::core::IProgramDeliveryWaiter {
 public:
  explicit ForwardingWaiter(std::shared_ptr<ManualDeliveryClock> clock) : clock_(std::move(clock)) {}
  std::int64_t nowNs() override { return clock_->nowNs(); }
  void waitUntil(std::int64_t deadlineNs) override { clock_->waitUntil(deadlineNs); }
  void waitIdle() override { clock_->waitIdle(); }
  void wake() override { clock_->wake(); }

 private:
  std::shared_ptr<ManualDeliveryClock> clock_;
};

// Every Program buffer the compositor creates (startup and each resize
// generation) runs on its own ManualDeliveryClock, all moved together; each
// starts at the scope's current time. Records the thread each buffer was
// created on, and can hold creation number `holdFrom` and later until
// released (a preparation that takes as long as the test wants).
struct GenerationClockScope {
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<std::shared_ptr<ManualDeliveryClock>> clocks;
  std::vector<std::thread::id> creators;
  std::int64_t now = ManualDeliveryClock::kStartNs;
  int holdFrom = -1;
  bool released = false;
  int holding = 0;  // creations currently held
  bool isHolding() {
    std::lock_guard<std::mutex> lock(mutex);
    return holding > 0;
  }

  explicit GenerationClockScope(int holdCreationFrom = -1) : holdFrom(holdCreationFrom) {
    MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest([this] {
      std::unique_lock<std::mutex> lock(mutex);
      const int index = static_cast<int>(clocks.size());
      if (holdFrom >= 0 && index >= holdFrom) {
        ++holding;
        cv.wait(lock, [this] { return released; });
        --holding;
      }
      auto clock = std::make_shared<ManualDeliveryClock>();
      clock->advanceTo(now);
      clocks.push_back(clock);
      creators.push_back(std::this_thread::get_id());
      return std::unique_ptr<corevideo::core::IProgramDeliveryWaiter>(new ForwardingWaiter(clock));
    });
  }
  ~GenerationClockScope() {
    release();
    MetalProgramBufferTestAccess::setDeliveryWaiterFactoryForTest(nullptr);
  }
  void release() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      released = true;
    }
    cv.notify_all();
  }
  void advanceAll(std::int64_t ns) {
    std::lock_guard<std::mutex> lock(mutex);
    now = ns;
    for (auto& clock : clocks) clock->advanceTo(ns);
  }
  std::size_t created() {
    std::lock_guard<std::mutex> lock(mutex);
    return clocks.size();
  }
  std::thread::id creator(std::size_t i) {
    std::lock_guard<std::mutex> lock(mutex);
    return i < creators.size() ? creators[i] : std::thread::id{};
  }
};

// Advance every clock to `ns` and wait until exactly `decided` slots have been
// decided in total, across generations (delivered + underruns: each slot is
// one or the other, once). Moving one deadline at a time keeps the delivery
// thread from skipping slots it simply had no time to reach.
bool advanceAndDecide(ICompositor& c, GenerationClockScope& clocks, std::int64_t ns, std::uint64_t decided) {
  clocks.advanceAll(ns);
  const auto total = [&] {
    const auto d = c.programBufferDiagnostics();
    return d.delivered + d.underruns;
  };
  return eventually([&] { return total() >= decided; }) && total() == decided;
}

std::int64_t elapsedNs(std::chrono::steady_clock::time_point since) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - since).count();
}

using corevideo::core::ProgramMissReason;

#define COMPOSITOR_OR_SKIP(var) \
  auto var = make();            \
  if (!var) return

}  // namespace

TEST(MetalProgramBufferAdapter, GateOffIsUnsupportedAndUnchanged) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  EXPECT_EQ(c->programBufferFrames(), 0);
  EXPECT_EQ(MetalProgramBufferTestAccess::of(*c), nullptr);
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "unsupported");
  EXPECT_EQ(d.capacity, 0);
  EXPECT_EQ(d.requestedFrames, 3);  // today's default, unchanged
  EXPECT_FALSE(d.telemetryMeasured) << "gated off: no Task 7 field is published";
  std::uint32_t surface = 0;
  for (int s = 0; s < 3; ++s) {
    const auto frame = renderTimed(*c, plainPlan("gate-off"), s, steadyNowNs());
    ASSERT_TRUE(frame.gpuComposed);
    ASSERT_NE(frame.sharedTexture.iosurfaceId, 0u) << "render " << s;
    if (s == 0) surface = frame.sharedTexture.iosurfaceId;
    EXPECT_EQ(frame.sharedTexture.iosurfaceId, surface) << "render " << s << ": program_ must stay stable";
  }
  ProgramFrame f;
  const auto start = std::chrono::steady_clock::now();
  EXPECT_FALSE(c->takeDeliveredProgramFrame(f, 20));
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(18));
}

TEST(MetalProgramBufferAdapter, GateIsLatchedAtConfigure) {
  GateEnvGuard env;
  {
    COMPOSITOR_OR_SKIP(c);
    c->configureProgramBuffer(3);
    setenv(kGate, "1", 1);
    EXPECT_EQ(c->programBufferFrames(), 0);
  }
  unsetenv(kGate);
  {
    COMPOSITOR_OR_SKIP(c);
    setenv(kGate, "true", 1);
    c->configureProgramBuffer(3);
    EXPECT_EQ(c->programBufferFrames(), 0) << "only exactly \"1\" opens the gate";
  }
}

TEST(MetalProgramBufferAdapter, GateOnDeliversRenderedSlotsOnTheScheduleTimeline) {
  GateEnvGuard env;
  ManualClockScope clockScope;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(2);
  ASSERT_EQ(c->programBufferFrames(), 2);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_NE(clockScope.clock, nullptr);
  auto& clock = *clockScope.clock;
  auto d = c->programBufferDiagnostics();
  ASSERT_EQ(d.status, "priming");
  ASSERT_EQ(d.capacity, 7);
  // Capacity is 7, so 8 back-to-back renders would refuse slot 7: each slot is
  // rendered at its production time on the controlled clock, which at depth 2
  // is also slot s-2's deadline. The delivered FIFO holds depth + 2 = 4 frames,
  // so frames are taken as the renders go (taking all 8 only afterwards would
  // see the FIFO drop the oldest two by design).
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::vector<ProgramFrame> taken;
  ProgramFrame pending;
  for (int s = 0; s < 8; ++s) {
    if (s >= 2) ASSERT_TRUE(advanceAndDeliver(*c, clock, anchor + periodsNs(s), static_cast<std::uint64_t>(s) - 1));
    const auto frame = renderTimed(*c, plainPlan("gate-on"), s, anchor);
    ASSERT_TRUE(frame.gpuComposed) << "slot " << s;
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
    while (c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  }
  for (int s = 6; s < 8; ++s)
    ASSERT_TRUE(advanceAndDeliver(*c, clock, anchor + periodsNs(s + 2), static_cast<std::uint64_t>(s) + 1));
  while (c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  ASSERT_EQ(taken.size(), 8u);
  std::int64_t lastFrameNumber = 0;
  for (int s = 0; s < 8; ++s) {
    const ProgramFrame& f = taken[static_cast<std::size_t>(s)];
    EXPECT_EQ(f.productionSlot, s) << "take " << s;
    EXPECT_EQ(f.productionAnchorNs, anchor);
    EXPECT_EQ(f.programTick, s + 1);
    EXPECT_GT(f.frameNumber, lastFrameNumber) << "take " << s;
    lastFrameNumber = f.frameNumber;
    EXPECT_EQ(f.timelineTimestamp100ns, (anchor + periodsNs(s + 2)) / 100) << "take " << s;
    EXPECT_EQ(f.sharedTexture.iosurfaceId, 0u);
  }
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.delivered, 8u);
  // Confirmatory (mutation 4 in the brief): no stream is enabled, so the
  // encoder ring is untouched under the gate.
  EXPECT_FALSE(c->encoderExporting());
  EXPECT_EQ(c->encoderExportShedFrames(), 0);
}

// REAL-TIME (ctest label `realtime`): the gate-on path end to end with the real
// makeProgramDeliveryWaiter() (no test factory), the real clock and real GPU
// timing. CI excludes it (a paravirtual GPU misses real deadlines); the release
// ctest runs it.
TEST(MetalProgramBufferAdapter, RealClockDeliversRenderedSlotsOnSchedule) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(2);
  ASSERT_EQ(c->programBufferFrames(), 2);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_EQ(c->programBufferDiagnostics().status, "priming");
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  std::vector<ProgramFrame> taken;
  ProgramFrame pending;
  for (int s = 0; s < 8; ++s) {
    sleepUntilNs(anchor + periodsNs(s));  // capacity 7: render each slot at its production time
    const auto frame = renderTimed(*c, plainPlan("real-clock"), s, anchor);
    ASSERT_TRUE(frame.gpuComposed) << "slot " << s;
    while (c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  }
  while (taken.size() < 8 && c->takeDeliveredProgramFrame(pending, 500)) taken.push_back(pending);
  ASSERT_EQ(taken.size(), 8u);
  for (int s = 0; s < 8; ++s) {
    const ProgramFrame& f = taken[static_cast<std::size_t>(s)];
    EXPECT_EQ(f.productionSlot, s) << "take " << s;
    EXPECT_EQ(f.timelineTimestamp100ns, (anchor + periodsNs(s + 2)) / 100) << "take " << s;
  }
  c->stopProgramDelivery();
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.delivered, 8u);
  EXPECT_EQ(d.underruns, 0u);
}

TEST(MetalProgramBufferAdapter, DeliveredPacketCarriesTheRenderedFramesHealthWarningsAndEvidence) {
  GateEnvGuard env;
  ManualClockScope clockScope;
  COMPOSITOR_OR_SKIP(c);
  PrepareBlockScope blocked;  // after the compositor: released before its worker joins
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_NE(clockScope.clock, nullptr);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;

  auto plan0 = plainPlan("plan-slot-0");
  plan0.layers.push_back(overlayLayer("lt"));
  plan0.observeGraphicsSubjects = true;
  const auto r0 = renderTimed(*c, plan0, 0, anchor);
  ASSERT_TRUE(hasWarning(r0, "graphics-preparing"));
  ASSERT_EQ(r0.health, "degraded");
  const auto r1 = renderTimed(*c, plainPlan("plan-slot-1"), 1, anchor);
  ASSERT_EQ(r1.health, "live");

  ASSERT_TRUE(gpuDone(*c, 2));
  ProgramFrame f0, f1;
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, anchor + periodsNs(3), 1));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, anchor + periodsNs(4), 2));
  ASSERT_TRUE(c->takeDeliveredProgramFrame(f0, 0));
  ASSERT_TRUE(c->takeDeliveredProgramFrame(f1, 0));
  ASSERT_EQ(f0.productionSlot, 0);
  EXPECT_EQ(f0.health, "degraded");
  EXPECT_EQ(f0.health, r0.health);
  EXPECT_EQ(f0.warnings, r0.warnings);
  EXPECT_TRUE(hasWarning(f0, "graphics-preparing"));
  ASSERT_NE(f0.renderPlanEvidence, nullptr);
  EXPECT_EQ(f0.renderPlanEvidence->renderPlanId, r0.renderPlanId);
  EXPECT_EQ(f0.renderPlanId, "plan-slot-0");
  EXPECT_EQ(f0.graphicsFacts.size(), r0.graphicsFacts.size());
  ASSERT_EQ(f1.productionSlot, 1);
  EXPECT_EQ(f1.health, "live");
}

TEST(MetalProgramBufferAdapter, DepthOtherThanTwoNormalizesToThree) {
  GateEnvGuard env;
  setenv(kGate, "1", 1);
  {
    COMPOSITOR_OR_SKIP(c);
    c->configureProgramBuffer(5);
    EXPECT_EQ(c->programBufferFrames(), 3);
  }
  {
    COMPOSITOR_OR_SKIP(c);
    c->configureProgramBuffer(1);
    EXPECT_EQ(c->programBufferFrames(), 3);
  }
}

TEST(MetalProgramBufferAdapter, UntimedRenderStillRendersAndIsNotQueued) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const auto before = c->programBufferDiagnostics().produced;
  const auto frame = renderTimed(*c, plainPlan("untimed"), -1, 0);
  EXPECT_TRUE(frame.gpuComposed);
  EXPECT_NE(frame.sharedTexture.iosurfaceId, 0u) << "an untimed render uses program_, as today";
  EXPECT_EQ(c->programBufferDiagnostics().produced, before);
  ProgramFrame f;
  EXPECT_FALSE(c->takeDeliveredProgramFrame(f, 20));
}

TEST(MetalProgramBufferAdapter, BufferedProgramPassNeverWaitsOnTheInflightSemaphore) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(buffer, nullptr);
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*buffer)};
  // Far anchor: no slot expires while the GPU is held.
  const std::int64_t anchor = steadyNowNs() + 500'000'000;
  const auto bound = timingBound("BufferedProgramPassNeverWaits", std::chrono::milliseconds(10),
                                 std::chrono::milliseconds(200));  // the old path blocks ~1 s at the 4th
  for (int s = 0; s < 5; ++s) {
    const auto start = std::chrono::steady_clock::now();
    const auto frame = renderTimed(*c, plainPlan("held"), s, anchor);
    const auto took = std::chrono::steady_clock::now() - start;
    ASSERT_TRUE(frame.gpuComposed);
    EXPECT_LT(took, bound) << "render " << s << " took "
                           << std::chrono::duration_cast<std::chrono::microseconds>(took).count() << " us";
  }
  EXPECT_EQ(c->programBufferDiagnostics().produced, 5u);
}

TEST(MetalProgramBufferAdapter, StopProgramDeliveryStopsAndKeepsDepth) {
  GateEnvGuard env;
  ManualClockScope clockScope;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(2);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_NE(clockScope.clock, nullptr);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("stop"), 0, anchor);
  renderTimed(*c, plainPlan("stop"), 1, anchor);
  ASSERT_TRUE(gpuDone(*c, 2));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, anchor + periodsNs(2), 1));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, anchor + periodsNs(3), 2));
  ProgramFrame f;
  ASSERT_TRUE(c->takeDeliveredProgramFrame(f, 0));
  ASSERT_TRUE(c->takeDeliveredProgramFrame(f, 0));
  c->stopProgramDelivery();
  EXPECT_EQ(c->programBufferDiagnostics().status, "stopped");
  EXPECT_EQ(c->programBufferFrames(), 2);
}

// ── Task 6: failure and resize ──────────────────────────────────────────────

// A GPU error fails the buffer for good: the configured depth (and so the
// audio delay) stays, Program keeps rendering into program_, degraded and named.
TEST(MetalProgramBufferAdapter, GpuErrorKeepsDepthAndDegradesHealth) {
  GateEnvGuard env;
  ManualClockScope clockScope;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(buffer, nullptr);
  MetalProgramBufferTestAccess::failNextCompletion(*buffer);
  buffer.reset();
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("gpu-error"), 0, anchor);
  // The failure arrives from the completion handler, asynchronously.
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().status == "failed"; }));
  ProgramFrame last;
  for (int s = 1; s <= 2; ++s) last = renderTimed(*c, plainPlan("gpu-error"), s, anchor);
  EXPECT_EQ(c->programBufferFrames(), 3);
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "failed");
  EXPECT_EQ(d.activeFrames, 0);
  EXPECT_EQ(d.underruns, 1u);
  EXPECT_TRUE(last.gpuComposed);
  EXPECT_TRUE(hasWarning(last, "program-buffer-failed"));
  EXPECT_EQ(last.health, "degraded");
  EXPECT_NE(last.sharedTexture.iosurfaceId, 0u) << "a failed buffer renders into program_";
  EXPECT_EQ(c->programBufferDiagnostics().produced, 1u) << "nothing is admitted after the failure";
}

// The old generation's GPU work is held for the whole swap: its finishStop
// (up to 2 s) runs on the worker, never in render().
TEST(MetalProgramBufferAdapter, ResizeNeverBlocksTheRenderThreadOnTheOldBuffersGpuWork) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> oldBuffer = MetalProgramBufferTestAccess::of(*c);
  ASSERT_FALSE(oldBuffer.expired());
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*oldBuffer.lock())};
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  const auto bound = timingBound("ResizeNeverBlocks", std::chrono::milliseconds(10), std::chrono::milliseconds(200));
  std::uint64_t lastDelivered = 0, lastUnderruns = 0;
  auto checkMonotone = [&](int s) {
    const auto d = c->programBufferDiagnostics();
    EXPECT_GE(d.delivered, lastDelivered) << "render " << s;
    EXPECT_GE(d.underruns, lastUnderruns) << "render " << s;
    lastDelivered = d.delivered;
    lastUnderruns = d.underruns;
  };
  renderTimed(*c, plainPlan("held"), 0, anchor);  // its GPU work is held
  checkMonotone(0);
  auto start = std::chrono::steady_clock::now();
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);  // starts the preparation
  std::int64_t worstNs = elapsedNs(start);
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  for (int s = 2; s <= 5; ++s) {  // slot 2 swaps; 2..5 render into the new generation
    start = std::chrono::steady_clock::now();
    renderTimed(*c, sizedPlan("resize", 1280, 720), s, anchor);
    worstNs = (std::max)(worstNs, elapsedNs(start));
    checkMonotone(s);
  }
  EXPECT_LT(std::chrono::nanoseconds(worstNs), bound) << "worst render() " << worstNs / 1000 << " us";
  EXPECT_EQ(c->programBufferDiagnostics().generation, 2u);
  // The old buffer's retirement is still waiting on its held command buffer:
  // every render above returned while it did.
  if (auto old = oldBuffer.lock()) EXPECT_EQ(old->diagnostics().status, "stopping");
  gate.release();
  gate.release = nullptr;
  ASSERT_TRUE(gpuDone(*c, 4));  // the new generation's slots 2..5
  for (int s = 0; s <= 5; ++s)
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s + 3), static_cast<std::uint64_t>(s) + 1)) << s;
  EXPECT_EQ(c->programBufferDiagnostics().delivered, 4u);
  checkMonotone(6);
  // Slot 0 (held, never decided by the old generation) and slot 1 (rendered
  // unbuffered while preparing) were lost to the generation change.
  EXPECT_EQ(MetalProgramBufferTestAccess::missesOf(*c, ProgramMissReason::GenerationChange), 2u);
  EXPECT_EQ(c->programBufferDiagnostics().underruns, 2u);
  EXPECT_TRUE(eventually([&] { return oldBuffer.expired(); })) << "the worker never released the old generation";
}

TEST(MetalProgramBufferAdapter, ResizeStartsANewGenerationPreparedOffTheRenderThread) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_EQ(c->programBufferDiagnostics().generation, 1u);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 3; ++s) {
    renderTimed(*c, plainPlan("gen-1"), s, anchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1));
  }
  for (int s = 0; s < 3; ++s)
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s + 3), static_cast<std::uint64_t>(s) + 1)) << s;
  ASSERT_EQ(c->programBufferDiagnostics().delivered, 3u);
  ProgramFrame kept;  // an old-generation packet, held across the resize
  ASSERT_TRUE(c->takeDeliveredProgramFrame(kept, 0));
  ASSERT_EQ(kept.width, 1920);
  const auto bound = timingBound("ResizeStartsANewGeneration", std::chrono::milliseconds(10),
                                 std::chrono::milliseconds(200));
  std::int64_t worstNs = 0;
  std::uint64_t newRenders = 0;
  bool sawNew = false;
  ProgramFrame pending;
  for (int s = 5; s < 40 && !sawNew; ++s) {
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s), static_cast<std::uint64_t>(s) - 2)) << "slot " << s;
    const auto start = std::chrono::steady_clock::now();
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    worstNs = (std::max)(worstNs, elapsedNs(start));
    if (s == 5) ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
    if (c->programBufferDiagnostics().generation == 2) ASSERT_TRUE(gpuDone(*c, ++newRenders)) << "slot " << s;
    while (c->takeDeliveredProgramFrame(pending, 0)) sawNew = sawNew || pending.width == 1280;
  }
  ASSERT_TRUE(sawNew) << "no 1280-wide frame was delivered";
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.generation, 2u);
  EXPECT_EQ(d.status, "running") << "the diagnostics are the new generation's";
  EXPECT_LT(std::chrono::nanoseconds(worstNs), bound) << "worst render() " << worstNs / 1000 << " us";
  ASSERT_EQ(clocks.created(), 2u);
  EXPECT_TRUE(clocks.creator(1) != std::this_thread::get_id()) << "the new generation was created on the render thread";
  EXPECT_TRUE(kept.gpuOwner != nullptr);
  EXPECT_EQ(kept.width, 1920);
}

// Exact accounting across a swap whose preparation takes as long as the test
// says: every slot is delivered or counted exactly once, the lost ones as
// GenerationChange, and the delivery sequence runs on without restarting.
TEST(MetalProgramBufferAdapter, ResizeCountsEverySlotExactlyOnceAcrossTheSwap) {  // review items: exact + skipped slots
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::vector<ProgramFrame> taken;
  ProgramFrame pending;
  auto drain = [&] {
    while (c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  };
  // Paced like the render loop: slot s at its production time, which is slot
  // s-3's deadline; wait until every deadline so far is decided.
  auto pace = [&](int s) {
    if (s < 3) clocks.advanceAll(anchor + periodsNs(s));
    else ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s), static_cast<std::uint64_t>(s) - 2)) << "slot " << s;
  };
  for (int s = 0; s < 6; ++s) {
    pace(s);
    renderTimed(*c, plainPlan("gen-1"), s, anchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1));
    drain();
  }
  // The preparation is held: every render is refused (GenerationChange). Slots
  // 8 and 11 are never rendered (render overruns): NeverProduced, whether the
  // old generation decides them (8) or the new one inherits them (11).
  for (int s = 6; s < 12; ++s) {
    pace(s);
    if (s == 8 || s == 11) continue;
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    EXPECT_EQ(c->programBufferDiagnostics().generation, 1u) << "slot " << s;
    drain();
  }
  clocks.release();
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  const int m = 12;  // the first render into the new generation
  for (int s = m; s < m + 5; ++s) {
    pace(s);
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    ASSERT_EQ(c->programBufferDiagnostics().generation, 2u) << "slot " << s;
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s - m) + 1)) << "slot " << s;
    drain();
  }
  for (int s = m + 2; s < m + 5; ++s)
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s + 3), static_cast<std::uint64_t>(s) + 1)) << s;
  drain();
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.delivered, 11u);
  EXPECT_EQ(d.underruns, static_cast<std::uint64_t>(m - 6)) << "slots 6..11, once each";
  EXPECT_EQ(MetalProgramBufferTestAccess::missesOf(*c, ProgramMissReason::GenerationChange), 4u)
      << "slots 6, 7, 9, 10: rendered while preparing";
  EXPECT_EQ(MetalProgramBufferTestAccess::missesOf(*c, ProgramMissReason::NeverProduced), 2u)
      << "slots 8 and 11: never rendered";
  ASSERT_EQ(taken.size(), 11u);
  for (std::size_t i = 0; i < taken.size(); ++i) {
    EXPECT_EQ(taken[i].deliverySequence, static_cast<std::int64_t>(i) + 1) << "take " << i;
    const std::int64_t expectedSlot = i < 6 ? static_cast<std::int64_t>(i) : m + static_cast<std::int64_t>(i) - 6;
    EXPECT_EQ(taken[i].productionSlot, expectedSlot) << "take " << i;
    EXPECT_EQ(taken[i].width, i < 6 ? 1920 : 1280) << "take " << i;
  }
}

// Carried from the Task 4 review: a failed startup preparation is loud, keeps
// the depth, renders degraded into program_, and is never retried by a resize.
TEST(MetalProgramBufferAdapter, FailedStartupPrepareKeepsDepthAndDegradesAndNeverRetries) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(0, 0);  // an impossible slot size: MetalProgramBuffer::create fails
  EXPECT_EQ(MetalProgramBufferTestAccess::of(*c), nullptr);
  EXPECT_EQ(c->programBufferFrames(), 3);
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "failed");
  EXPECT_EQ(d.requestedFrames, 3);
  EXPECT_EQ(d.activeFrames, 0);
  EXPECT_EQ(d.generation, 1u);
  const std::int64_t anchor = steadyNowNs() + 20'000'000;
  const auto frame = renderTimed(*c, plainPlan("prepare-failed"), 0, anchor);
  EXPECT_TRUE(frame.gpuComposed);
  EXPECT_TRUE(hasWarning(frame, "program-buffer-failed"));
  EXPECT_EQ(frame.health, "degraded");
  EXPECT_NE(frame.sharedTexture.iosurfaceId, 0u);
  renderTimed(*c, sizedPlan("prepare-failed", 1280, 720), 1, anchor);
  EXPECT_EQ(MetalProgramBufferTestAccess::of(*c), nullptr) << "a resize rebuilt a failed buffer";
  EXPECT_FALSE(MetalProgramBufferTestAccess::resizePrepared(*c));
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "failed");
  EXPECT_EQ(d.generation, 1u);
  ProgramFrame f;
  const auto start = std::chrono::steady_clock::now();
  EXPECT_FALSE(c->takeDeliveredProgramFrame(f, 20));
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(18));
}

// A resize whose preparation fails: the buffer goes down for good, counters
// already recorded are kept, and nothing rebuilds it later.
TEST(MetalProgramBufferAdapter, FailedResizePreparationStaysDownAndKeepsCounters) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("gen-1"), 0, anchor);
  ASSERT_TRUE(gpuDone(*c, 1));
  clocks.advanceAll(anchor + periodsNs(3));
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().delivered == 1; }));
  MetalProgramBufferTestAccess::failNextPreparation(*c);
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  const auto swapped = renderTimed(*c, sizedPlan("resize", 1280, 720), 2, anchor);
  EXPECT_TRUE(hasWarning(swapped, "program-buffer-failed"));
  EXPECT_EQ(swapped.health, "degraded");
  EXPECT_EQ(MetalProgramBufferTestAccess::of(*c), nullptr);
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "failed");
  EXPECT_EQ(d.generation, 2u);
  EXPECT_EQ(c->programBufferFrames(), 3);
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().delivered == 1; }));
  // Back to the original size, and another size: no automatic rebuild.
  renderTimed(*c, plainPlan("after"), 3, anchor);
  renderTimed(*c, sizedPlan("after", 640, 360), 4, anchor);
  EXPECT_FALSE(MetalProgramBufferTestAccess::resizePrepared(*c));
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "failed");
  EXPECT_EQ(d.generation, 2u);
  EXPECT_EQ(d.delivered, 1u) << "a failed resize must not lose the counters already recorded";
  EXPECT_EQ(clocks.created(), 1u);
}

// The old generation fails while the new one is being prepared: the failure
// stands. Swapping in the fresh buffer would be a silent recovery.
TEST(MetalProgramBufferAdapter, AFailureDuringAResizeIsNotRecoveredByTheNewGeneration) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const auto old = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(old, nullptr);
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*old)};
  MetalProgramBufferTestAccess::failNextCompletion(*old);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("held"), 0, anchor);                    // held, and will fail
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);       // starts the (held) preparation
  gate.release();
  gate.release = nullptr;
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().status == "failed"; }));
  clocks.release();
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  const auto frame = renderTimed(*c, sizedPlan("resize", 1280, 720), 2, anchor);  // the swap point
  EXPECT_TRUE(hasWarning(frame, "program-buffer-failed"));
  EXPECT_EQ(MetalProgramBufferTestAccess::of(*c), old) << "a failed generation was replaced";
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "failed");
  EXPECT_EQ(d.generation, 1u);
  renderTimed(*c, sizedPlan("resize", 1280, 720), 3, anchor);
  EXPECT_FALSE(MetalProgramBufferTestAccess::resizePrepared(*c));
  EXPECT_EQ(MetalProgramBufferTestAccess::of(*c), old);
}

// The old generation's frame still in flight at the swap fails on the GPU after
// the swap: the generation that replaced it fails too (never a silent recovery).
TEST(MetalProgramBufferAdapter, AGpuErrorInARetiringGenerationFailsTheCurrentOne) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const auto old = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(old, nullptr);
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*old)};
  MetalProgramBufferTestAccess::failNextCompletion(*old);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("held"), 0, anchor);  // held, and will fail
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  renderTimed(*c, sizedPlan("resize", 1280, 720), 2, anchor);  // swap: the old frame is still held
  ASSERT_EQ(c->programBufferDiagnostics().generation, 2u);
  EXPECT_NE(c->programBufferDiagnostics().status, "failed");
  gate.release();
  gate.release = nullptr;
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().status == "failed"; }))
      << "the new generation ran on after the old one's GPU error";
  const auto frame = renderTimed(*c, sizedPlan("resize", 1280, 720), 3, anchor);
  EXPECT_TRUE(hasWarning(frame, "program-buffer-failed"));
  EXPECT_EQ(c->programBufferDiagnostics().generation, 2u);
  EXPECT_EQ(c->programBufferFrames(), 3);
}

// Review item 1: frames the old generation delivered (and counted) but nobody
// took at the swap, including one decided just before beginStop() and
// published after it, still reach the consumer, in order, with no sequence gap.
TEST(MetalProgramBufferAdapter, DeliveredButUntakenFramesReachTheConsumerAcrossTheSwap) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> oldBuffer = MetalProgramBufferTestAccess::of(*c);
  std::vector<ProgramFrame> taken;
  ProgramFrame pending;
  auto pace = [&](int s) {
    if (s < 3) clocks.advanceAll(anchor + periodsNs(s));
    else ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s), static_cast<std::uint64_t>(s) - 2)) << s;
  };
  for (int s = 0; s < 6; ++s) {
    pace(s);
    renderTimed(*c, plainPlan("gen-1"), s, anchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1));
    // Take slots 0..2 only; 3.. stay in the FIFO.
    while (taken.size() < 3 && c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  }
  for (int s = 6; s < 8; ++s) {  // preparation held: refused
    pace(s);
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
  }
  // Slot 5's deadline: the old delivery thread decides Deliver, then is held
  // before publishing it.
  const auto releasePublish = MetalProgramBufferTestAccess::holdNextPublish(*oldBuffer.lock());
  clocks.advanceAll(anchor + periodsNs(8));
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::publishHeld(*oldBuffer.lock()); }));
  clocks.release();
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  renderTimed(*c, sizedPlan("gen-2", 1280, 720), 8, anchor);  // the swap: beginStop with slot 5 mid-publish
  ASSERT_EQ(c->programBufferDiagnostics().generation, 2u);
  ASSERT_TRUE(gpuDone(*c, 1));
  releasePublish();
  ASSERT_TRUE(eventually([&] { return oldBuffer.expired(); })) << "the old generation was never retired";
  ASSERT_TRUE(eventually([&] {
    const auto d = c->programBufferDiagnostics();
    return d.delivered + d.underruns == 6;
  }));
  for (int s = 9; s < 12; ++s) {
    pace(s);
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) - 7));
  }
  for (int s = 9; s < 12; ++s)
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s + 3), static_cast<std::uint64_t>(s) + 1)) << s;
  while (c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  const auto d = c->programBufferDiagnostics();
  ASSERT_EQ(d.delivered, 10u);  // 0..5 and 8..11
  EXPECT_EQ(d.underruns, 2u);   // 6, 7
  ASSERT_EQ(taken.size(), 10u) << "a delivered frame never reached the consumer";
  for (std::size_t i = 0; i < taken.size(); ++i) {
    EXPECT_EQ(taken[i].deliverySequence, static_cast<std::int64_t>(i) + 1) << "take " << i;
    EXPECT_EQ(taken[i].productionSlot, i < 6 ? static_cast<std::int64_t>(i) : static_cast<std::int64_t>(i) + 2)
        << "take " << i;
    EXPECT_TRUE(taken[i].gpuOwner != nullptr) << "take " << i;
  }
}

// Review item 2: two resizes in quick succession, three generations, exact
// accounting: every slot delivered once or counted once, the sequence unbroken.
TEST(MetalProgramBufferAdapter, TwoResizesInQuickSuccessionCountEverySlotOnce) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::vector<ProgramFrame> taken;
  ProgramFrame pending;
  auto drain = [&] {
    while (c->takeDeliveredProgramFrame(pending, 0)) taken.push_back(pending);
  };
  auto pace = [&](int s) {
    if (s < 3) clocks.advanceAll(anchor + periodsNs(s));
    else ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s), static_cast<std::uint64_t>(s) - 2)) << s;
  };
  for (int s = 0; s < 6; ++s) {
    pace(s);
    renderTimed(*c, plainPlan("gen-1"), s, anchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1));
    drain();
  }
  for (int s = 6; s < 8; ++s) {
    pace(s);
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    drain();
  }
  clocks.release();
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  pace(8);
  renderTimed(*c, sizedPlan("gen-2", 1280, 720), 8, anchor);  // generation 2
  ASSERT_EQ(c->programBufferDiagnostics().generation, 2u);
  ASSERT_TRUE(gpuDone(*c, 1));
  drain();
  int s = 9;
  std::uint64_t gen3Renders = 0;
  int last = -1;
  for (; s < 60; ++s) {  // the second resize starts on the very next render
    pace(s);
    renderTimed(*c, sizedPlan("gen-3", 640, 360), s, anchor);
    if (c->programBufferDiagnostics().generation == 3) {
      ASSERT_TRUE(gpuDone(*c, ++gen3Renders)) << s;
      if (gen3Renders == 4) {
        last = s;
        break;
      }
    }
    drain();
  }
  ASSERT_GT(last, 0) << "generation 3 never arrived";
  for (int k = last - 2; k <= last; ++k)
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(k + 3), static_cast<std::uint64_t>(k) + 1)) << k;
  drain();
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.generation, 3u);
  EXPECT_EQ(d.delivered + d.underruns, static_cast<std::uint64_t>(last) + 1) << "every slot once";
  EXPECT_EQ(MetalProgramBufferTestAccess::missesOf(*c, ProgramMissReason::GenerationChange), d.underruns)
      << "every missed slot was lost to a generation change";
  EXPECT_GE(d.delivered, 6u + 4u);
  ASSERT_EQ(taken.size(), d.delivered);
  for (std::size_t i = 0; i < taken.size(); ++i) {
    EXPECT_EQ(taken[i].deliverySequence, static_cast<std::int64_t>(i) + 1) << "take " << i;
    if (i > 0) EXPECT_GT(taken[i].productionSlot, taken[i - 1].productionSlot) << "take " << i;
  }
  EXPECT_EQ(taken.back().width, 640);
}

// Review item 3: a command buffer of a retiring generation that hangs past
// finishStop's 2 s is a GPU timeout, and it fails the CURRENT generation.
// (Real time: the 2 s quarantine is a real-time bound.)
TEST(MetalProgramBufferAdapter, AHungCommandBufferInARetiringGenerationFailsTheCurrentOne) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const auto old = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(old, nullptr);
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*old)};
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("held"), 0, anchor);
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  renderTimed(*c, sizedPlan("resize", 1280, 720), 2, anchor);  // swap; the old frame stays held
  const auto current = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(current, old);
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().status == "failed"; },
                         std::chrono::milliseconds(10'000)))
      << "a quarantined command buffer of the old generation did not fail the current one";
  const auto lines = MetalProgramBufferTestAccess::logLines(*current);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0], std::string("[program-buffer-failure] stage=gpu-timeout generation=2 slot=-1"));
  const auto frame = renderTimed(*c, sizedPlan("resize", 1280, 720), 3, anchor);
  EXPECT_TRUE(hasWarning(frame, "program-buffer-failed"));
}

// Review item 5: a new preparation never waits behind an old generation's
// finishStop (which can take 2 s).
TEST(MetalProgramBufferAdapter, APreparationNeverQueuesBehindAnOldGenerationsStop) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> gen1 = MetalProgramBufferTestAccess::of(*c);
  GateGuard gate{MetalProgramBufferTestAccess::holdGpu(*gen1.lock())};
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("held"), 0, anchor);  // generation 1's finishStop will wait on this
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  renderTimed(*c, sizedPlan("resize", 1280, 720), 2, anchor);  // generation 2; generation 1 retiring (held)
  renderTimed(*c, sizedPlan("resize", 640, 360), 3, anchor);   // generation 3 preparation
  const bool prepared = eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); },
                                   std::chrono::milliseconds(1500));
  const auto stillRetiring = gen1.lock();
  const bool gen1Stopping = stillRetiring && stillRetiring->diagnostics().status == "stopping";
  gate.release();  // before finishStop's 2 s quarantine
  gate.release = nullptr;
  EXPECT_TRUE(prepared) << "generation 3 was not prepared while generation 1 was still stopping";
  EXPECT_TRUE(gen1Stopping) << "generation 1's finishStop had already returned: the check proved nothing";
}

// Review item 5: shutdown never runs create() for a preparation it cut short.
TEST(MetalProgramBufferAdapter, ShutdownNeverCreatesAPendingPreparation) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("gen-1"), 0, anchor);
  renderTimed(*c, sizedPlan("resize", 1280, 720), 1, anchor);  // the preparation starts and is held
  ASSERT_TRUE(eventually([&] { return clocks.isHolding(); }));
  const auto createdBefore = MetalProgramBufferTestAccess::buffersCreated();
  auto stopped = std::async(std::launch::async, [&] { c->stopProgramDelivery(); });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));  // stop is now waiting for the preparer
  clocks.release();
  ASSERT_EQ(stopped.wait_for(std::chrono::seconds(10)), std::future_status::ready);
  EXPECT_EQ(MetalProgramBufferTestAccess::buffersCreated(), createdBefore)
      << "shutdown created a generation nobody will use";
  EXPECT_FALSE(MetalProgramBufferTestAccess::resizePrepared(*c));
  EXPECT_EQ(c->programBufferDiagnostics().status, "stopped");
}

// ── Re-review: the carry-over moves references under bufferMutex_ only ──────
namespace {
std::atomic<int> gCopiesUnderLock{0}, gDestroysUnderLock{0}, gCopies{0}, gDestroys{0};
void countCopy() {
  ++gCopies;
  if (MetalProgramBufferTestAccess::holdingAdapterBufferLock()) ++gCopiesUnderLock;
}
void countDestroy() {
  ++gDestroys;
  if (MetalProgramBufferTestAccess::holdingAdapterBufferLock()) ++gDestroysUnderLock;
}
struct FrameObserverScope {
  FrameObserverScope(void (*onStamp)(), void (*onDestroy)()) {
    MetalProgramBufferTestAccess::setFrameObserversForTest(onStamp, onDestroy);
  }
  ~FrameObserverScope() { MetalProgramBufferTestAccess::setFrameObserversForTest(nullptr, nullptr); }
};

// Renders gen-1 slots 0..4 (delivered, never taken: the FIFO is full), then a
// held resize (slots 5..7 refused) and the swap at slot 8. Fails the test (with
// a failed assertion) if any step does not happen.
void runUntakenSwap(ICompositor& c, GenerationClockScope& clocks, std::int64_t anchor) {
  auto pace = [&](int s) {
    if (s < 3) clocks.advanceAll(anchor + periodsNs(s));
    else ASSERT_TRUE(advanceAndDecide(c, clocks, anchor + periodsNs(s), static_cast<std::uint64_t>(s) - 2)) << s;
  };
  for (int s = 0; s < 5; ++s) {
    pace(s);
    renderTimed(c, plainPlan("gen-1"), s, anchor);
    ASSERT_TRUE(gpuDone(c, static_cast<std::uint64_t>(s) + 1));
  }
  for (int s = 5; s < 8; ++s) {
    pace(s);
    renderTimed(c, sizedPlan("gen-2", 1280, 720), s, anchor);
  }
  clocks.release();
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(c); }));
  pace(8);
  renderTimed(c, sizedPlan("gen-2", 1280, 720), 8, anchor);
  ASSERT_EQ(c.programBufferDiagnostics().generation, 2u);
}
}  // namespace

// No frame is copied or destroyed while bufferMutex_ is held: the carry-over
// drain, its overflow, take() from a retired generation and the diagnostics
// move references only.
TEST(MetalProgramBufferAdapter, NoFrameIsCopiedOrDestroyedUnderTheProgramBufferLock) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  MetalProgramBufferTestAccess::setCarryoverCapForTest(*c, 2);  // 5 untaken frames: 3 dropped
  gCopiesUnderLock = gDestroysUnderLock = gCopies = gDestroys = 0;
  FrameObserverScope observers(&countCopy, &countDestroy);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> oldBuffer = MetalProgramBufferTestAccess::of(*c);
  runUntakenSwap(*c, clocks, anchor);
  ASSERT_TRUE(eventually([&] { return oldBuffer.expired(); }));
  ProgramFrame f;
  int taken = 0;
  while (c->takeDeliveredProgramFrame(f, 0)) ++taken;
  EXPECT_EQ(taken, 2) << "the carry-over keeps its bound";
  EXPECT_GE(c->programBufferDiagnostics().overflows, 3u) << "the dropped frames are counted";
  c->stopProgramDelivery();
  EXPECT_GT(gCopies.load(), 0) << "the copy observer never ran";
  EXPECT_GT(gDestroys.load(), 0) << "the destroy observer never ran";
  EXPECT_EQ(gCopiesUnderLock.load(), 0) << "a frame was copied under bufferMutex_";
  EXPECT_EQ(gDestroysUnderLock.load(), 0) << "a frame was destroyed under bufferMutex_";
}

namespace {
std::atomic<bool> gSlowCopyArmed{false};
std::atomic<bool> gInSlowCopy{false};
std::thread::id gSlowCopyThread;
void slowCopy() {
  if (!gSlowCopyArmed.load() || std::this_thread::get_id() != gSlowCopyThread) return;
  gInSlowCopy = true;
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  gInSlowCopy = false;
}
}  // namespace

// The render tick (its peek at the latest frame, render() and the snapshot's
// diagnostics) never waits while a carry-over frame is being copied for the
// consumer, however long that copy takes.
TEST(MetalProgramBufferAdapter, ARenderTickIsNotDelayedByACarryOverCopy) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> oldBuffer = MetalProgramBufferTestAccess::of(*c);
  runUntakenSwap(*c, clocks, anchor);
  ASSERT_TRUE(eventually([&] { return oldBuffer.expired(); }));  // its 5 frames are in the carry-over
  FrameObserverScope observers(&slowCopy, nullptr);
  gSlowCopyArmed = false;
  auto consumer = std::async(std::launch::async, [&] {
    gSlowCopyThread = std::this_thread::get_id();
    gSlowCopyArmed = true;
    ProgramFrame f;
    return c->takeDeliveredProgramFrame(f, 0);
  });
  ASSERT_TRUE(eventually([] { return gInSlowCopy.load(); }));
  const auto bound = timingBound("RenderTickNotDelayedByCarryOver", std::chrono::milliseconds(10),
                                 std::chrono::milliseconds(150));  // the copy holds for 300 ms
  ProgramFrame peek;
  auto start = std::chrono::steady_clock::now();
  c->latestDeliveredProgramFrame(peek);
  EXPECT_LT(std::chrono::steady_clock::now() - start, bound) << "the latest-frame peek waited";
  start = std::chrono::steady_clock::now();
  renderTimed(*c, sizedPlan("gen-2", 1280, 720), 9, anchor);
  EXPECT_LT(std::chrono::steady_clock::now() - start, bound) << "render() waited";
  start = std::chrono::steady_clock::now();
  (void)c->programBufferDiagnostics();
  EXPECT_LT(std::chrono::steady_clock::now() - start, bound) << "the diagnostics waited";
  EXPECT_TRUE(gInSlowCopy.load()) << "the copy ended before the checks: they proved nothing";
  EXPECT_TRUE(consumer.get());
  gSlowCopyArmed = false;
}


// Task 7: the Metal diagnostics carry the schedule's per-reason miss counts,
// the first / latest miss and the slot memory. Task 5: they also carry the
// delivery waiter's real time-constraint policy result and the measured wake
// lateness (unmeasured, so unpublished, only until the first deadline wake).
TEST(MetalProgramBufferAdapter, DiagnosticsCarryMissReasonsAndSlotBytes) {
  GateEnvGuard env;
  ManualClockScope clockScope;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(2);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_NE(clockScope.clock, nullptr);
  auto& clock = *clockScope.clock;
  auto d = c->programBufferDiagnostics();
  ASSERT_EQ(d.status, "priming");
  EXPECT_TRUE(d.telemetryMeasured);
  EXPECT_EQ(d.slotBytes, 1920ull * 1080ull * 4ull * 7ull) << "depth 2: 7 slots of 1920x1080 BGRA";
  EXPECT_FALSE(d.realtimePolicyApplied) << "this waiter has applied no time-constraint policy";
  EXPECT_FALSE(d.wakeLatenessMeasured) << "no deadline wake yet: nothing measured, nothing published";
  clock.setRealtimePolicyApplied(true);
  EXPECT_TRUE(c->programBufferDiagnostics().realtimePolicyApplied) << "the delivery waiter's own result is published";
  EXPECT_TRUE(d.firstMissReason.empty());
  EXPECT_TRUE(d.latestMissReason.empty());
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  renderTimed(*c, plainPlan("slot-0"), 0, anchor);
  ASSERT_TRUE(gpuDone(*c, 1));
  ASSERT_TRUE(advanceAndDeliver(*c, clock, anchor + periodsNs(2), 1));
  // Slot 1 is never rendered (a render overrun); slot 2 is.
  renderTimed(*c, plainPlan("slot-2"), 2, anchor);
  ASSERT_TRUE(gpuDone(*c, 2));
  ASSERT_TRUE(advanceAndDeliver(*c, clock, anchor + periodsNs(4), 2));
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.underruns, 1u);
  EXPECT_EQ(d.missNeverProduced, 1u);
  EXPECT_EQ(d.firstMissSlot, 1);
  EXPECT_EQ(d.firstMissReason, "neverProduced");
  EXPECT_EQ(d.latestMissSlot, 1);
  EXPECT_EQ(d.latestMissReason, "neverProduced");
  const std::uint64_t byReason[] = {d.missNeverProduced, d.missGpuLate, d.missCompletionPending,
                                    d.missPreparationLate, d.missPublicationLate, d.missNoCapacity,
                                    d.missGenerationChange, d.missHostSleep, d.missFailed};
  std::uint64_t sum = 0;
  for (int i = 0; i < static_cast<int>(ProgramMissReason::Count); ++i) {
    EXPECT_EQ(byReason[i], MetalProgramBufferTestAccess::missesOf(*c, static_cast<ProgramMissReason>(i))) << "reason " << i;
    sum += byReason[i];
  }
  EXPECT_EQ(sum, d.underruns) << "every underrun has exactly one reason";
  // Measured now: slot 0's wait reached its deadline exactly (lateness 0).
  const auto buffer = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(buffer, nullptr);
  const auto stats = buffer->wakeLateness();
  EXPECT_TRUE(d.wakeLatenessMeasured);
  EXPECT_GE(stats.count(), 1u);
  EXPECT_GE(stats.maxNs(), 0);
  EXPECT_NEAR(d.wakeLatenessMaxMs, static_cast<double>(stats.maxNs()) / 1e6, 1e-9);
  EXPECT_GE(d.wakeLatenessP99Ms, 0.0);
}

// Task 7 across a resize: the counts stay cumulative (a new generation adds,
// never resets), the first miss is still the OLD generation's, the latest is
// the new one's, and slotBytes is the current generation's memory. Same
// scenario as ResizeCountsEverySlotExactlyOnceAcrossTheSwap.
TEST(MetalProgramBufferAdapter, ResizeKeepsMissTelemetryCumulative) {
  GateEnvGuard env;
  GenerationClockScope clocks(/*holdCreationFrom*/ 1);
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> oldBuffer = MetalProgramBufferTestAccess::of(*c);
  ASSERT_FALSE(oldBuffer.expired());
  EXPECT_EQ(c->programBufferDiagnostics().slotBytes, 1920ull * 1080ull * 4ull * 8ull);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  ProgramFrame pending;
  auto drain = [&] {
    while (c->takeDeliveredProgramFrame(pending, 0)) {}
  };
  // Slot 0 is decided 5 ms after its deadline (still delivered: it was ready),
  // so generation 1 carries a 5 ms wake; every later decision is exact.
  constexpr std::int64_t kGen1LateNs = 5'000'000;
  auto pace = [&](int s) {
    if (s < 3) clocks.advanceAll(anchor + periodsNs(s));
    else
      ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s) + (s == 3 ? kGen1LateNs : 0),
                                   static_cast<std::uint64_t>(s) - 2))
          << "slot " << s;
  };
  for (int s = 0; s < 6; ++s) {
    pace(s);
    renderTimed(*c, plainPlan("gen-1"), s, anchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1));
    drain();
  }
  for (int s = 6; s < 12; ++s) {  // preparation held: 6, 7, 9, 10 refused; 8, 11 never rendered
    pace(s);
    if (s == 8 || s == 11) continue;
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    drain();
  }
  auto mid = c->programBufferDiagnostics();
  ASSERT_EQ(mid.generation, 1u);
  EXPECT_EQ(mid.firstMissSlot, 6);
  EXPECT_EQ(mid.firstMissReason, "generationChange");
  clocks.release();
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  const int m = 12;
  for (int s = m; s < m + 5; ++s) {
    pace(s);
    renderTimed(*c, sizedPlan("gen-2", 1280, 720), s, anchor);
    ASSERT_EQ(c->programBufferDiagnostics().generation, 2u) << "slot " << s;
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s - m) + 1)) << "slot " << s;
    drain();
  }
  for (int s = m + 2; s < m + 5; ++s)
    ASSERT_TRUE(advanceAndDecide(*c, clocks, anchor + periodsNs(s + 3), static_cast<std::uint64_t>(s) + 1)) << s;
  drain();
  // Read once the old generation is fully retired: its record lives only in
  // the adapter's retired totals now.
  ASSERT_TRUE(eventually([&] { return oldBuffer.expired(); })) << "the retirer never released generation 1";
  const auto d = c->programBufferDiagnostics();
  EXPECT_TRUE(d.telemetryMeasured);
  EXPECT_EQ(d.underruns, 6u);
  EXPECT_EQ(d.missGenerationChange, 4u) << "slots 6, 7, 9, 10";
  EXPECT_EQ(d.missNeverProduced, 2u) << "slots 8, 11";
  EXPECT_EQ(d.missGenerationChange, MetalProgramBufferTestAccess::missesOf(*c, ProgramMissReason::GenerationChange));
  EXPECT_EQ(d.missNeverProduced, MetalProgramBufferTestAccess::missesOf(*c, ProgramMissReason::NeverProduced));
  EXPECT_EQ(d.firstMissSlot, 6) << "the first miss belongs to the retired generation";
  EXPECT_EQ(d.firstMissReason, "generationChange");
  EXPECT_EQ(d.latestMissSlot, 11);
  EXPECT_EQ(d.latestMissReason, "neverProduced");
  EXPECT_EQ(d.slotBytes, 1280ull * 720ull * 4ull * 8ull) << "the current generation's slots only";
  // Task 5: wake lateness is cumulative across generations too. The retired
  // generation's samples stay in, and the published max is the max over all.
  const auto current = MetalProgramBufferTestAccess::of(*c)->wakeLateness();  // read BEFORE the total: it only grows
  const auto retired = MetalProgramBufferTestAccess::retiredWakeLatenessOf(*c);
  const auto all = MetalProgramBufferTestAccess::wakeLatenessOf(*c);
  EXPECT_GT(retired.count(), 0u) << "generation 1 woke for its deadlines";
  EXPECT_GE(all.count(), retired.count() + current.count()) << "a generation's samples were dropped";
  EXPECT_EQ(retired.maxNs(), kGen1LateNs);
  EXPECT_LT(current.maxNs(), kGen1LateNs) << "generation 2 only ever woke exactly on time (or early)";
  EXPECT_EQ(all.maxNs(), kGen1LateNs);
  EXPECT_TRUE(d.wakeLatenessMeasured);
  EXPECT_NEAR(d.wakeLatenessMaxMs, 5.0, 1e-9) << "the retired generation's late wake is still published";
}


// Task 7: the cross-generation merge, order by order. Counts add; the first
// miss is the OLDER generation's, the latest the NEWER one's; a generation
// with no miss changes neither record.
TEST(MetalProgramBufferAdapter, GenerationMergeKeepsOldestFirstAndNewestLatestMiss) {
  auto gen = [](std::int64_t first, const char* firstReason, std::int64_t latest, const char* latestReason) {
    ProgramBufferDiagnostics d;
    d.telemetryMeasured = true;
    d.missGpuLate = 1;
    d.missHostSleep = 2;
    d.firstMissSlot = first;
    d.firstMissReason = firstReason;
    d.latestMissSlot = latest;
    d.latestMissReason = latestReason;
    return d;
  };
  const auto g1 = gen(3, "neverProduced", 5, "gpuLate");
  const auto g2 = gen(9, "generationChange", 12, "noCapacity");
  ProgramBufferDiagnostics clean;  // a generation that never missed
  clean.missGpuLate = 0;
  // Reading newest first (current, then older ones), as programBufferDiagnostics() does.
  auto read = g2;
  MetalProgramBufferTestAccess::addGenerationDiagnostics(read, g1, /*fromIsOlder*/ true);
  EXPECT_EQ(read.missGpuLate, 2u);
  EXPECT_EQ(read.missHostSleep, 4u);
  EXPECT_EQ(read.firstMissSlot, 3);
  EXPECT_EQ(read.firstMissReason, "neverProduced");
  EXPECT_EQ(read.latestMissSlot, 12);
  EXPECT_EQ(read.latestMissReason, "noCapacity");
  // Accumulating oldest first (retired totals, then each newly retired one).
  ProgramBufferDiagnostics totals;
  MetalProgramBufferTestAccess::addGenerationDiagnostics(totals, g1, /*fromIsOlder*/ false);
  MetalProgramBufferTestAccess::addGenerationDiagnostics(totals, g2, /*fromIsOlder*/ false);
  MetalProgramBufferTestAccess::addGenerationDiagnostics(totals, clean, /*fromIsOlder*/ false);
  EXPECT_EQ(totals.firstMissSlot, 3);
  EXPECT_EQ(totals.firstMissReason, "neverProduced");
  EXPECT_EQ(totals.latestMissSlot, 12);
  EXPECT_EQ(totals.latestMissReason, "noCapacity");
  // A current generation with no miss reads the older generation's records.
  auto current = clean;
  MetalProgramBufferTestAccess::addGenerationDiagnostics(current, totals, /*fromIsOlder*/ true);
  EXPECT_EQ(current.firstMissSlot, 3);
  EXPECT_EQ(current.latestMissSlot, 12);
  EXPECT_EQ(current.latestMissReason, "noCapacity");
}

#endif
