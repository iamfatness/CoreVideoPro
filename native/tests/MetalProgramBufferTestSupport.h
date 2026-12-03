// Helpers shared by the Metal Program-buffer adapter tests (moved verbatim out
// of MetalProgramBufferAdapterTest.mm; `inline` added, nothing else changed).
#pragma once

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <Metal/Metal.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>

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

inline std::int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

inline CompositorRenderPlanLayer solidLayer(const std::string& id) {
  CompositorRenderPlanLayer layer;
  layer.layerId = "layer:" + id;
  layer.kind = "participant-video";
  layer.participantId = id;
  layer.sourceId = "zoom:" + id;
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.order = 0;
  return layer;
}


// 1920x1080 (the buffer's slot size), light display tick.
inline CompositorRenderPlan plainPlan(const std::string& id) {
  CompositorRenderPlan plan;
  plan.renderPlanId = id;
  plan.width = 1920;
  plan.height = 1080;
  plan.skipCpuReadback = true;
  plan.layers.push_back(solidLayer("bg"));
  return plan;
}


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
inline std::unique_ptr<ICompositor> make() {
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device) {
    std::fprintf(stderr, "[ SKIPPED ] no Metal device\n");
    return nullptr;
  }
  return createMetalCompositor();
}

inline ProgramFrame renderTimed(ICompositor& c, const CompositorRenderPlan& plan, std::int64_t slot, std::int64_t anchor) {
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

inline bool gpuDone(ICompositor& c, std::uint64_t completions) {
  auto buffer = MetalProgramBufferTestAccess::of(c);
  return buffer && MetalProgramBufferTestAccess::waitForCompletions(*buffer, completions, kGpuTimeoutMs);
}

// Advance to `ns` and wait until the delivery thread has delivered EXACTLY
// `delivered` frames (time does not move again, so the count cannot run on).
inline bool advanceAndDeliver(ICompositor& c, ManualDeliveryClock& clock, std::int64_t ns, std::uint64_t delivered) {
  clock.advanceTo(ns);
  return eventually([&] { return c.programBufferDiagnostics().delivered >= delivered; }) &&
         c.programBufferDiagnostics().delivered == delivered;
}


// 1280x720: a mid-session canvas resize (Task 6).
inline CompositorRenderPlan sizedPlan(const std::string& id, int width, int height) {
  auto plan = plainPlan(id);
  plan.width = width;
  plan.height = height;
  return plan;
}

// ceil(n * 1e9 / 60) in integers (moved from MetalProgramBufferAdapterTest.mm).
inline std::int64_t periodsNs(std::int64_t n) { return (n * 1'000'000'000 + 59) / 60; }

// Moved verbatim from MetalProgramBufferAdapterTest.mm (Stage 2 Task 3 reuses
// them for a resize with the display export); `inline` added on the function.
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
inline bool advanceAndDecide(ICompositor& c, GenerationClockScope& clocks, std::int64_t ns, std::uint64_t decided) {
  clocks.advanceAll(ns);
  const auto total = [&] {
    const auto d = c.programBufferDiagnostics();
    return d.delivered + d.underruns;
  };
  return eventually([&] { return total() >= decided; }) && total() == decided;
}

}  // namespace

#define COMPOSITOR_OR_SKIP(var) \
  auto var = make();            \
  if (!var) return

#endif
