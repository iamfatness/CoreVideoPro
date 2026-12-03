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

#endif
