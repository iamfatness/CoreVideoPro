#include "modules/Interfaces.h"
#include "MonitorTestMode.h"
#include <gtest/gtest.h>
#include <chrono>
#include <thread>
#include <cmath>
#include <vector>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <stdexcept>
#include <atomic>
#include <future>

#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <mmsystem.h>
#include "modules/D3DProgramBuffer.h"
#include "OverlayRasterContractCases.h"
#include "modules/D3DProgramCopyOwner.h"
#include "modules/MonitorRenderWorker.h"
#include "modules/MonitorInputEvidence.h"

namespace {
// JsonRpcServer negotiates this resolution before running the real render
// cadence. Filtered hardware tests must establish the same environment instead
// of depending on a previously run server test to leave the timer configured.
// #1674: once a test's producer stops, the buffer delivers held repeats of the
// last picture for later slots (a stopped producer is held for up to
// kProgramHeldExpiryTicks slots). A test that judges only the slots it rendered
// drains up to its last rendered slot and stops at the first later one.
template <class Compositor>
void drainUntilQuiet(Compositor& compositor, std::vector<corevideo::modules::ProgramFrame>& delivered) {
  corevideo::modules::ProgramFrame tail;
  while (compositor.takeDeliveredProgramFrame(tail, 400)) delivered.push_back(std::move(tail));
}

template <class Compositor>
void drainDeliveredBefore(Compositor& compositor, std::vector<corevideo::modules::ProgramFrame>& delivered, int64_t endSlot) {
  corevideo::modules::ProgramFrame tail;
  while (compositor.takeDeliveredProgramFrame(tail, 200)) {
    if (tail.productionSlot >= endSlot) break;
    delivered.push_back(std::move(tail));
  }
}

struct ProgramBufferTimerResolution {
  MMRESULT result = timeBeginPeriod(1);
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  ~ProgramBufferTimerResolution() { if (timer) CloseHandle(timer); if (result == TIMERR_NOERROR) timeEndPeriod(1); }
  void waitUntil(std::chrono::steady_clock::time_point target) {
    const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(target - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) return;
    LARGE_INTEGER due; due.QuadPart = -(std::max)(int64_t(1), (remaining + 99) / 100);
    const auto timeoutMs = static_cast<DWORD>((remaining + 999'999) / 1'000'000 + 50);
    if (!timer || !SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer, timeoutMs) != WAIT_OBJECT_0)
      throw std::runtime_error("phase fixture high-resolution wait failed");
  }
};
}

namespace corevideo::modules {
struct D3DProgramDisplayReaderTestAccess {
  static void fault(D3DProgramDisplayReader& reader,
      std::function<std::optional<HRESULT>(ProgramDisplayReason)> fault) { reader.fault_ = std::move(fault); }
  static void clock(D3DProgramDisplayReader& reader, std::function<int64_t()> clock) { reader.clock_ = std::move(clock); }
};
struct D3DProgramBufferTestAccess {
  static void beforeExport(D3DProgramBuffer& buffer, std::function<void(bool)> hook) { buffer.beforeExport_ = std::move(hook); }
  static void beforePrepare(D3DProgramBuffer& buffer, std::function<void(int64_t)> hook) { buffer.beforePrepare_ = std::move(hook); }
  static void deferPrepareCompletion(D3DProgramBuffer& buffer, std::function<bool(int64_t)> hook) { buffer.deferPrepareCompletion_ = std::move(hook); }
  static unsigned readLeases(D3DProgramBuffer& buffer) {
    std::lock_guard<std::mutex> lock(buffer.mutex_);
    unsigned leases = 0; for (const auto& slot : buffer.slots_) leases += slot->readers;
    return leases;
  }
  static void fail(D3DProgramBuffer& buffer) { buffer.fail("test-injected"); }
  // #1666 review point 5: observe (never fake) the late-tap path.
  enum class Late { BeforeAcquire, BeforeAttach, Finished };
  static void lateNv12Stage(D3DProgramBuffer& buffer, std::function<void(int64_t, Late)> hook) {
    buffer.lateNv12Stage_ = [hook = std::move(hook)](int64_t identity, D3DProgramBuffer::LateNv12Stage stage) {
      hook(identity, static_cast<Late>(static_cast<int>(stage)));
    };
  }
  static int64_t deadlineNs(D3DProgramBuffer& buffer, int64_t identity) {
    std::lock_guard<std::mutex> lock(buffer.mutex_);
    return buffer.timeline_->deadlineNs(identity);
  }
  // A REAL hold of the slot's preparation key 0, taken on the preparation thread
  // (call from the hook), so the late pass's own acquire genuinely fails.
  static bool holdPrepareKey(D3DProgramBuffer& buffer, int64_t identity) {
    auto* slot = find(buffer, identity);
    return slot && slot->prepareMutex->AcquireSync(0, 0) == S_OK;
  }
  static void releasePrepareKey(D3DProgramBuffer& buffer, int64_t identity) {
    if (auto* slot = find(buffer, identity)) slot->prepareMutex->ReleaseSync(0);
  }
  // The pinned (late work in flight) slot's production slot, or -1.
  static int64_t pinnedProductionSlot(D3DProgramBuffer& buffer) {
    std::lock_guard<std::mutex> lock(buffer.mutex_);
    for (const auto& slot : buffer.slots_) if (slot->lateBusy) return slot->productionSlot;
    return -1;
  }
  // Fault test: a late read of this tap fails with the returned HRESULT.
  enum class Tap { Nv12, Size };
  // The third argument is the pass's one map end time (steady-clock ns).
  static void lateNv12Fault(D3DProgramBuffer& buffer, std::function<HRESULT(int64_t, Tap, int64_t)> fault) {
    buffer.lateNv12Fault_ = [fault = std::move(fault)](int64_t identity, D3DProgramBuffer::LateTap tap, int64_t endNs) {
      return fault(identity, static_cast<Tap>(static_cast<int>(tap)), endNs);
    };
  }
  // Fault test: after the REAL release, the late path treats this key's release as failed.
  enum class Key { Slot, Output };
  static void lateReleaseFault(D3DProgramBuffer& buffer, std::function<HRESULT(int64_t, Key)> fault) {
    buffer.lateReleaseFault_ = [fault = std::move(fault)](int64_t identity, D3DProgramBuffer::LateKey key) {
      return fault(identity, static_cast<Key>(static_cast<int>(key)));
    };
  }
  static void preparationNeed(D3DProgramBuffer& buffer, int64_t ns) { buffer.preparationNeedNs_ = ns; }
  static int64_t lateEndBeforeDeadlineNs() { return D3DProgramBuffer::kLateEndBeforeDeadlineNs; }
  // A REAL hold of the slot's output (trial watermark) key 0; see holdPrepareKey.
  static bool holdOutputKey(D3DProgramBuffer& buffer, int64_t identity) {
    auto* slot = find(buffer, identity);
    return slot && slot->outputPrepareMutex && slot->outputPrepareMutex->AcquireSync(0, 0) == S_OK;
  }
  static void releaseOutputKey(D3DProgramBuffer& buffer, int64_t identity) {
    if (auto* slot = find(buffer, identity); slot && slot->outputPrepareMutex) slot->outputPrepareMutex->ReleaseSync(0);
  }
  static bool outputCarried(D3DProgramBuffer& buffer, int64_t identity) {
    auto* slot = find(buffer, identity);
    std::lock_guard<std::mutex> lock(buffer.mutex_);
    return slot && slot->outputCarried;
  }
  static bool preparing(D3DProgramBuffer& buffer, int64_t identity) {
    std::lock_guard<std::mutex> lock(buffer.mutex_);
    for (const auto& slot : buffer.slots_)
      if (slot->productionSlot == identity && slot->state == D3DProgramBuffer::State::Preparing) return true;
    return false;
  }
  static bool waitPrepared(D3DProgramBuffer& buffer, uint64_t count, std::chrono::milliseconds timeout) {
    const auto limit = std::chrono::steady_clock::now() + timeout;
    while (buffer.diagnostics().prepared < count) {
      if (std::chrono::steady_clock::now() >= limit) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }
 private:
  static D3DProgramBuffer::Slot* find(D3DProgramBuffer& buffer, int64_t identity) {
    std::lock_guard<std::mutex> lock(buffer.mutex_);
    for (const auto& slot : buffer.slots_) if (slot->productionSlot == identity) return slot.get();
    return nullptr;
  }
};
}

namespace {
struct ProgramStopFixture {
  corevideo::modules::ComPtrLite<ID3D11Device> device;
  corevideo::modules::ComPtrLite<ID3D11DeviceContext> context;
  corevideo::modules::ComPtrLite<ID3D11Texture2D> input;
  ProgramStopFixture() {
    ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, input.put())));
  }
  void submit(corevideo::modules::D3DProgramBuffer& buffer, int64_t slot = 0) {
    corevideo::modules::ProgramFrame frame;
    frame.frameNumber = slot + 1; frame.productionSlot = slot; frame.width = frame.height = 64;
    frame.productionAnchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        (std::chrono::steady_clock::now() + std::chrono::milliseconds(100)).time_since_epoch()).count();
    buffer.submit(context.get(), input.get(), input.get(), std::move(frame), false);
    context->Flush();
  }
};
}

namespace {
// #1674 direct-buffer helpers: a 64x64 input submitted for exact slots on one anchor.
struct HeldRepeatRig {
  ProgramStopFixture fixture;
  ProgramBufferTimerResolution timer;
  std::chrono::steady_clock::time_point anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
  int64_t anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  std::chrono::steady_clock::time_point at(int64_t slot) const {
    return anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60);
  }
  void submit(corevideo::modules::D3DProgramBuffer& buffer, int64_t slot) {
    timer.waitUntil(at(slot));
    corevideo::modules::ProgramFrame frame;
    frame.frameNumber = 1000 + slot; frame.productionSlot = slot; frame.productionAnchorNs = anchorNs;
    frame.width = frame.height = 64;
    buffer.submit(fixture.context.get(), fixture.input.get(), fixture.input.get(), std::move(frame), false);
    fixture.context->Flush();
  }
  // A slot whose deadline is still `lead` slots ahead (a buffer build or a drain
  // can take tens of ms, so a fixed slot number may already be in the past).
  int64_t futureSlot(int64_t lead = 6) const {
    const auto elapsed = std::chrono::steady_clock::now() - anchor;
    return (std::max<int64_t>)(0, std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() * 60 / 1'000'000'000LL) + lead;
  }
  static void takeFor(corevideo::modules::D3DProgramBuffer& buffer, std::vector<corevideo::modules::ProgramFrame>& out,
                      std::chrono::milliseconds duration) {
    const auto until = std::chrono::steady_clock::now() + duration;
    corevideo::modules::ProgramFrame frame;
    while (std::chrono::steady_clock::now() < until)
      if (buffer.take(frame, 20)) out.push_back(std::move(frame));
  }
};
}  // namespace

// #1674: a buffer a live resize replaced drains: it repeats only its own
// reserved slots it misses (here slot 10, reserved but never composed), never a
// slot after its last one (those belong to its replacement).
TEST(D3DProgramBuffer, ARetiringBufferRepeatsOnlyItsOwnSlots) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  D3DProgramBuffer buffer(rig.fixture.device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  std::vector<ProgramFrame> delivered;
  for (int64_t slot = 0; slot < 10; ++slot) rig.submit(buffer, slot);
  ProgramFrame reserved; reserved.frameNumber = 1010; reserved.productionSlot = 10;
  reserved.productionAnchorNs = rig.anchorNs; reserved.width = reserved.height = 64;
  ASSERT_TRUE(buffer.reserveComposition(std::move(reserved)).has_value());
  buffer.beginRetiring();
  HeldRepeatRig::takeFor(buffer, delivered, std::chrono::milliseconds(400));
  std::vector<int64_t> heldSlots;
  for (const auto& frame : delivered) if (frame.programBufferHeld) heldSlots.push_back(frame.productionSlot);
  ASSERT_EQ(heldSlots.size(), 1u) << "its own missed slot only";
  EXPECT_EQ(heldSlots.front(), 10);
  EXPECT_EQ(buffer.diagnostics().heldDeliveries, 1u);
  EXPECT_GT(buffer.diagnostics().underruns, 1u) << "the slots after its last one still count as misses";
}

// #1674: a producer that stops is held for exactly kProgramHeldExpiryTicks slots,
// then the slots go undelivered (an outage), counted as underruns only.
TEST(D3DProgramBuffer, AStoppedProducerIsHeldForTheCapThenIsAnOutage) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  D3DProgramBuffer buffer(rig.fixture.device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  std::vector<ProgramFrame> delivered;
  for (int64_t slot = 0; slot < 5; ++slot) rig.submit(buffer, slot);
  const auto capSeconds = static_cast<double>(kProgramHeldExpiryTicks) / 60.0;
  HeldRepeatRig::takeFor(buffer, delivered, std::chrono::milliseconds(static_cast<int>(capSeconds * 1000) + 900));
  int held = 0;
  for (const auto& frame : delivered) held += frame.programBufferHeld;
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(held, kProgramHeldExpiryTicks);
  EXPECT_EQ(diagnostics.heldDeliveries, static_cast<uint64_t>(kProgramHeldExpiryTicks));
  EXPECT_GT(diagnostics.underruns, static_cast<uint64_t>(kProgramHeldExpiryTicks)) << "the slots past the cap are an outage";
  for (const auto& frame : delivered)
    if (frame.programBufferHeld) { EXPECT_EQ(frame.heldFromSlot, 4); EXPECT_EQ(frame.frameNumber, 1004); }
}

// #1674: the replacement buffer misses its first slot (its producer is late at
// the swap): the repeat is its predecessor's last delivered picture.
TEST(D3DProgramBuffer, AMissBeforeTheFirstFrameRepeatsThePredecessorsPicture) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  auto previous = std::make_shared<D3DProgramBuffer>(rig.fixture.device.get(), 64, 64, 2, 1,
      std::function<void(const ProgramFrame&)>{});
  ASSERT_TRUE(previous->valid());
  std::vector<ProgramFrame> fromPrevious, fromNext;
  for (int64_t slot = 0; slot < 10; ++slot) rig.submit(*previous, slot);
  previous->beginRetiring();
  HeldRepeatRig::takeFor(*previous, fromPrevious, std::chrono::milliseconds(120));
  ASSERT_FALSE(fromPrevious.empty());
  D3DProgramBuffer next(rig.fixture.device.get(), 64, 64, 2, 2, {});
  ASSERT_TRUE(next.valid());
  next.setPredecessor(previous);
  // The first slot is reserved on time but its composition never comes; the rest are on time.
  // Outputs drain as the slots play out (the delivered queue is bounded).
  std::thread taker([&] { HeldRepeatRig::takeFor(next, fromNext, std::chrono::milliseconds(500)); });
  const int64_t missed = rig.futureSlot();
  rig.timer.waitUntil(rig.at(missed));
  ProgramFrame reserved; reserved.frameNumber = 1000 + missed; reserved.productionSlot = missed;
  reserved.productionAnchorNs = rig.anchorNs; reserved.width = reserved.height = 64;
  const bool reservedOk = next.reserveComposition(std::move(reserved)).has_value();
  for (int64_t slot = missed + 1; slot < missed + 10; ++slot) rig.submit(next, slot);
  taker.join();
  ASSERT_TRUE(reservedOk);
  const auto first = std::find_if(fromNext.begin(), fromNext.end(), [missed](const auto& f) { return f.productionSlot == missed; });
  ASSERT_NE(first, fromNext.end()) << "slot " << missed << " reached no output";
  EXPECT_TRUE(first->programBufferHeld);
  EXPECT_EQ(first->heldFromSlot, 9);
  EXPECT_EQ(first->frameNumber, 1009) << "the predecessor's last picture";
  EXPECT_GE(next.diagnostics().heldDeliveries, 1u);
}

// #1674 (forced-stall drill): the slots between the predecessor's last
// delivered picture and the replacement's first slot belonged to the
// predecessor, which retires and never repeats. The replacement covers them
// with the predecessor's picture, in order, before its own first picture.
TEST(D3DProgramBuffer, TheSeamBetweenBuffersIsRepeatedByTheReplacement) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  auto previous = std::make_shared<D3DProgramBuffer>(rig.fixture.device.get(), 64, 64, 2, 1,
      std::function<void(const ProgramFrame&)>{});
  ASSERT_TRUE(previous->valid());
  std::vector<ProgramFrame> fromPrevious, fromNext;
  for (int64_t slot = 0; slot < 10; ++slot) rig.submit(*previous, slot);
  previous->beginRetiring();
  HeldRepeatRig::takeFor(*previous, fromPrevious, std::chrono::milliseconds(120));
  ASSERT_FALSE(fromPrevious.empty());
  const auto lastPrevious = fromPrevious.back().productionSlot;
  ASSERT_EQ(lastPrevious, 9);
  D3DProgramBuffer next(rig.fixture.device.get(), 64, 64, 2, 2, {});
  ASSERT_TRUE(next.valid());
  next.setPredecessor(previous);
  std::thread taker([&] { HeldRepeatRig::takeFor(next, fromNext, std::chrono::milliseconds(400)); });
  const int64_t first = rig.futureSlot();
  for (int64_t slot = first; slot < first + 6; ++slot) rig.submit(next, slot);
  taker.join();
  ASSERT_FALSE(fromNext.empty());
  EXPECT_EQ(fromNext.front().productionSlot, lastPrevious + 1) << "the seam starts right after the predecessor";
  int real = 0;
  for (size_t i = 0; i < fromNext.size(); ++i) {
    const auto& frame = fromNext[i];
    if (i > 0) EXPECT_EQ(frame.productionSlot, fromNext[i - 1].productionSlot + 1) << "slot " << frame.productionSlot;
    if (frame.productionSlot < first) {
      EXPECT_TRUE(frame.programBufferHeld) << "seam slot " << frame.productionSlot;
      EXPECT_EQ(frame.frameNumber, 1009) << "the predecessor's last picture";
      EXPECT_EQ(frame.heldFromSlot, 9);
    }
    if (!frame.programBufferHeld) ++real;
  }
  EXPECT_GT(real, 0) << "the replacement's own pictures follow the seam";
  EXPECT_GE(next.diagnostics().heldDeliveries, static_cast<uint64_t>(first - lastPrevious - 1));
  EXPECT_EQ(next.diagnostics().overflows, 0u) << "the real picture after the seam never trims the seam's repeats";
}

// #1685: the seam against a predecessor still draining when it retires (its
// last slots are still in flight). The outputs drain it first, then the
// replacement: every slot once, in order, and the seam repeats the
// predecessor's LATEST picture, not the one it had delivered at retirement.
TEST(D3DProgramBuffer, TheSeamFollowsAPredecessorStillDraining) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  auto previous = std::make_shared<D3DProgramBuffer>(rig.fixture.device.get(), 64, 64, 2, 1,
      std::function<void(const ProgramFrame&)>{});
  D3DProgramBuffer next(rig.fixture.device.get(), 64, 64, 2, 2, {});  // built before the switch
  ASSERT_TRUE(previous->valid());
  ASSERT_TRUE(next.valid());
  std::vector<ProgramFrame> delivered;
  std::atomic<bool> running{true};
  std::thread outputs([&] {  // the compositor's order: the retiring buffer until drained, then the next
    ProgramFrame frame;
    while (running.load()) {
      if (previous->take(frame, 0)) { delivered.push_back(std::move(frame)); continue; }
      if (previous->holdsUntakenFrames()) { if (previous->take(frame, 5)) delivered.push_back(std::move(frame)); continue; }
      if (next.take(frame, 5)) delivered.push_back(std::move(frame));
    }
  });
  for (int64_t slot = 0; slot < 10; ++slot) rig.submit(*previous, slot);
  // Slots 8 and 9 are still in flight: the switch happens now.
  previous->beginRetiring();
  next.setPredecessor(previous);
  const int64_t first = rig.futureSlot(4);
  for (int64_t slot = first; slot < first + 6; ++slot) rig.submit(next, slot);
  rig.timer.waitUntil(rig.at(first + 12));
  running.store(false);
  outputs.join();
  std::vector<ProgramFrame> played;
  for (auto& frame : delivered) if (frame.productionSlot < first + 6) played.push_back(std::move(frame));
  ASSERT_FALSE(played.empty());
  std::string slots;
  for (const auto& frame : played) slots += std::to_string(frame.productionSlot) + (frame.programBufferHeld ? "h " : "r ");
  EXPECT_LT(played.front().productionSlot, 8) << "the predecessor's own slots come first; first=" << first << " played: " << slots;
  for (size_t i = 1; i < played.size(); ++i)
    EXPECT_EQ(played[i].productionSlot, played[i - 1].productionSlot + 1) << "after slot " << played[i - 1].productionSlot << " played: " << slots;
  for (const auto& frame : played) {
    if (frame.productionSlot >= 10 && frame.productionSlot < first) {
      EXPECT_TRUE(frame.programBufferHeld) << "seam slot " << frame.productionSlot;
      EXPECT_EQ(frame.frameNumber, 1009) << "the predecessor's latest picture";
    }
  }
}

// #1685: the retiring buffer's last reserved slot is cancelled (a late claim)
// with nothing left in its queues. It still owes that slot: the outputs keep it
// until the slot's deadline has passed, and it delivers the slot as a repeat.
TEST(D3DProgramBuffer, ARetiringBufferRepeatsItsCancelledLastSlotBeforeItIsDrained) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  D3DProgramBuffer buffer(rig.fixture.device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  for (int64_t slot = 0; slot < 10; ++slot) rig.submit(buffer, slot);
  ProgramFrame reserved; reserved.frameNumber = 1010; reserved.productionSlot = 10;
  reserved.productionAnchorNs = rig.anchorNs; reserved.width = reserved.height = 64;
  const auto reservation = buffer.reserveComposition(std::move(reserved));
  ASSERT_TRUE(reservation.has_value());
  buffer.cancelComposition(*reservation);
  buffer.beginRetiring();
  EXPECT_EQ(buffer.ownedThroughSlot(), 10);
  std::vector<ProgramFrame> delivered;
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  ProgramFrame frame;
  while (std::chrono::steady_clock::now() < limit) {  // the compositor's drain rule
    if (buffer.take(frame, 0)) { delivered.push_back(std::move(frame)); continue; }
    if (!buffer.holdsUntakenFrames()) break;
    if (buffer.take(frame, 5)) delivered.push_back(std::move(frame));
  }
  ASSERT_FALSE(delivered.empty());
  EXPECT_EQ(delivered.back().productionSlot, 10) << "the cancelled slot reached the outputs before the buffer drained";
  EXPECT_TRUE(delivered.back().programBufferHeld);
  EXPECT_EQ(delivered.back().frameNumber, 1009);
}

// #1685: a burst of repeats drops the lock around each delivery callback. A
// live resize that retires the buffer inside that window fixes its boundary;
// the rest of the burst lies past it (the replacement's) and is not delivered.
// The producer stops after slot 4. The callback for the first repeat (slot 5)
// blocks the delivery thread for 60 ms, so the next deadline covers several
// slots at once (a burst past the last produced slot); the first callback of
// that burst retires the buffer.
TEST(D3DProgramBuffer, ARetirementDuringABurstStopsItAtTheBoundary) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  D3DProgramBuffer* self = nullptr;
  std::atomic<int> heldSeen{0};
  std::atomic<int64_t> retiredAt{-1};
  D3DProgramBuffer buffer(rig.fixture.device.get(), 64, 64, 2, 1, [&](const ProgramFrame& frame) {
    if (!frame.programBufferHeld || !self) return;
    const int seen = heldSeen.fetch_add(1);
    if (seen == 0) std::this_thread::sleep_for(std::chrono::milliseconds(60));
    if (seen == 1) { retiredAt.store(frame.productionSlot); self->beginRetiring(); }  // adoption lands here
  });
  self = &buffer;
  ASSERT_TRUE(buffer.valid());
  std::vector<ProgramFrame> delivered;
  std::thread taker([&] { HeldRepeatRig::takeFor(buffer, delivered, std::chrono::milliseconds(400)); });
  for (int64_t slot = 0; slot < 5; ++slot) rig.submit(buffer, slot);
  taker.join();
  std::vector<int64_t> heldSlots;
  std::string slots;
  for (const auto& frame : delivered) {
    if (frame.programBufferHeld) heldSlots.push_back(frame.productionSlot);
    slots += std::to_string(frame.productionSlot) + (frame.programBufferHeld ? "h " : "r ");
  }
  ASSERT_GE(retiredAt.load(), 0) << "a second repeat was delivered: " << slots;
  EXPECT_EQ(buffer.ownedThroughSlot(), retiredAt.load());
  ASSERT_EQ(heldSlots.size(), 2u) << "nothing past the boundary fixed mid-burst; delivered: " << slots;
  EXPECT_EQ(heldSlots.back(), retiredAt.load());
  EXPECT_EQ(buffer.diagnostics().heldDeliveries, 2u);
}

// #1686 review: a double live change while the first replacement (B) is still
// at its seam, before any picture of its own. B's boundary never drops below its
// predecessor's, so C's seam starts right after the original buffer (A): the
// outputs, draining A, B, C in turn, see every slot once and in order, the seam
// repeating A's last picture.
TEST(D3DProgramBuffer, AReplacementRetiredAtItsSeamHandsTheSeamOn) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  auto a = std::make_shared<D3DProgramBuffer>(rig.fixture.device.get(), 64, 64, 2, 1,
      std::function<void(const ProgramFrame&)>{});
  auto b = std::make_shared<D3DProgramBuffer>(rig.fixture.device.get(), 64, 64, 2, 2,
      std::function<void(const ProgramFrame&)>{});
  D3DProgramBuffer c(rig.fixture.device.get(), 64, 64, 2, 3, {});
  ASSERT_TRUE(a->valid());
  ASSERT_TRUE(b->valid());
  ASSERT_TRUE(c.valid());
  std::vector<ProgramFrame> delivered;
  std::atomic<bool> running{true};
  std::thread outputs([&] {  // the compositor's drain order: A, then B, then C
    ProgramFrame frame;
    while (running.load()) {
      bool fromRetiring = false;
      for (auto* retiring : {a.get(), b.get()}) {
        if (retiring->take(frame, 0)) { delivered.push_back(std::move(frame)); fromRetiring = true; break; }
        if (retiring->holdsUntakenFrames()) {
          if (retiring->take(frame, 5)) delivered.push_back(std::move(frame));
          fromRetiring = true;
          break;
        }
      }
      if (!fromRetiring && c.take(frame, 5)) delivered.push_back(std::move(frame));
    }
  });
  for (int64_t slot = 0; slot < 10; ++slot) rig.submit(*a, slot);
  a->beginRetiring();
  b->setPredecessor(a);
  b->beginRetiring();  // the second change lands before B delivered anything
  const auto bBoundary = b->ownedThroughSlot();  // checked after the outputs thread joins
  c.setPredecessor(b);
  const int64_t first = rig.futureSlot(4);
  for (int64_t slot = first; slot < first + 6; ++slot) rig.submit(c, slot);
  rig.timer.waitUntil(rig.at(first + 12));
  running.store(false);
  outputs.join();
  EXPECT_EQ(bBoundary, 9) << "B's boundary is never below A's";
  std::vector<ProgramFrame> played;
  std::string slots;
  for (auto& frame : delivered)
    if (frame.productionSlot < first + 6) {
      slots += std::to_string(frame.productionSlot) + (frame.programBufferHeld ? "h " : "r ");
      played.push_back(std::move(frame));
    }
  ASSERT_FALSE(played.empty());
  EXPECT_LT(played.front().productionSlot, 8) << "first=" << first << " played: " << slots;
  for (size_t i = 1; i < played.size(); ++i)
    EXPECT_EQ(played[i].productionSlot, played[i - 1].productionSlot + 1) << "first=" << first << " played: " << slots;
  for (const auto& frame : played)
    if (frame.productionSlot >= 10 && frame.productionSlot < first) {
      EXPECT_TRUE(frame.programBufferHeld) << "seam slot " << frame.productionSlot;
      EXPECT_EQ(frame.frameNumber, 1009) << "A's last picture";
    }
}

// #1674: a synchronous rebuild hands over the old buffer's last picture.
TEST(D3DProgramBuffer, ASynchronousRebuildSeedsRepeatsWithTheOldPicture) {
  using namespace corevideo::modules;
  HeldRepeatRig rig;
  D3DProgramBuffer next(rig.fixture.device.get(), 64, 64, 2, 2, {});
  ASSERT_TRUE(next.valid());
  // The old buffer's last delivered picture: the slot just before the first one this buffer reserves.
  const int64_t missed = rig.futureSlot();
  auto seed = std::make_shared<ProgramFrame>();
  seed->frameNumber = 777; seed->productionSlot = missed - 1; seed->width = seed->height = 64;
  next.setPredecessorFrame(seed);
  std::vector<ProgramFrame> delivered;
  std::thread taker([&] { HeldRepeatRig::takeFor(next, delivered, std::chrono::milliseconds(400)); });
  rig.timer.waitUntil(rig.at(missed));
  ProgramFrame reserved; reserved.frameNumber = 1000 + missed; reserved.productionSlot = missed;
  reserved.productionAnchorNs = rig.anchorNs; reserved.width = reserved.height = 64;
  const bool reservedOk = next.reserveComposition(std::move(reserved)).has_value();
  for (int64_t slot = missed + 1; slot < missed + 6; ++slot) rig.submit(next, slot);
  taker.join();
  ASSERT_TRUE(reservedOk);
  std::string slots;
  for (const auto& frame : delivered) slots += std::to_string(frame.productionSlot) + (frame.programBufferHeld ? "h " : "r ");
  const auto first = std::find_if(delivered.begin(), delivered.end(), [missed](const auto& f) { return f.productionSlot == missed; });
  ASSERT_NE(first, delivered.end()) << "missed=" << missed << " delivered: " << slots;
  EXPECT_TRUE(first->programBufferHeld);
  EXPECT_EQ(first->frameNumber, 777);
  EXPECT_EQ(first->heldFromSlot, missed - 1);
}

TEST(D3DProgramBuffer, ExplicitStopPreservesRealMissesAndCeasesFurtherAdmission) {
  using namespace corevideo::modules;
  ProgramStopFixture fixture;
  std::atomic<unsigned> callbacks{0};
  auto buffer = std::make_unique<D3DProgramBuffer>(fixture.device.get(), 64, 64, 2, 1,
      [&](const ProgramFrame&) { ++callbacks; });
  ASSERT_TRUE(buffer->valid());
  fixture.submit(*buffer);
  ProgramFrame retained;
  ASSERT_TRUE(buffer->take(retained, 2000));
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!buffer->diagnostics().underruns && std::chrono::steady_clock::now() < limit)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_TRUE(buffer->diagnostics().underruns > 0); // Actual active starvation remains a failure.
  const auto before = buffer->diagnostics();
  buffer->stop();
  const auto stopped = buffer->diagnostics();
  const auto callbackCount = callbacks.load();
  EXPECT_TRUE(stopped.underruns >= before.underruns);
  EXPECT_EQ(stopped.status, "stopped");
  EXPECT_EQ(stopped.activeFrames, 0);
  fixture.submit(*buffer, 100);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto after = buffer->diagnostics();
  EXPECT_EQ(after.underruns, stopped.underruns);
  EXPECT_EQ(after.produced, stopped.produced);
  EXPECT_EQ(after.delivered, stopped.delivered);
  EXPECT_EQ(callbacks.load(), callbackCount);
  buffer->stop(); // A second owner stop and subsequent destructor are safe.
  ASSERT_TRUE(retained.gpuOwner != nullptr);
  std::weak_ptr<const void> resource = retained.gpuOwner;
  buffer.reset();
  EXPECT_FALSE(resource.expired());
  retained = {};
  EXPECT_TRUE(resource.expired());
}

TEST(D3DProgramBuffer, ExplicitStopWaitsForInFlightDeliveryCallback) {
  using namespace corevideo::modules;
  ProgramStopFixture fixture;
  std::promise<void> entered, release;
  auto enteredFuture = entered.get_future();
  auto releaseFuture = release.get_future().share();
  D3DProgramBuffer buffer(fixture.device.get(), 64, 64, 2, 1,
      [&](const ProgramFrame&) { entered.set_value(); releaseFuture.wait(); });
  ASSERT_TRUE(buffer.valid());
  fixture.submit(buffer);
  const bool callbackEntered = enteredFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  if (!callbackEntered) { release.set_value(); buffer.stop(); }
  ASSERT_TRUE(callbackEntered);
  auto stopping = std::async(std::launch::async, [&] { buffer.stop(); });
  const bool returnedEarly = stopping.wait_for(std::chrono::milliseconds(30)) == std::future_status::ready;
  release.set_value(); // Always unblock the owned callback before any assertion.
  stopping.get();
  EXPECT_FALSE(returnedEarly);
  EXPECT_EQ(buffer.diagnostics().status, "stopped");
}

TEST(D3DProgramBuffer, ExplicitStopDoesNotReclassifyAnExistingFailure) {
  using namespace corevideo::modules;
  ProgramStopFixture fixture;
  D3DProgramBuffer buffer(fixture.device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::fail(buffer);
  buffer.stop();
  EXPECT_EQ(buffer.diagnostics().status, "failed");
  EXPECT_EQ(buffer.diagnostics().activeFrames, 0);
}

TEST(D3DProgramBuffer, MultiviewSelectsCurrentDeliveredPixelsWithoutAnExtraFrameOffset) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> input, staging;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, input.put())));
  ASSERT_TRUE(SUCCEEDED(device->CreateRenderTargetView(input.get(), nullptr, target.put())));
  desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put())));
  D3DProgramBuffer buffer(device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  for (int slot = 0; slot < 2; ++slot) {
    const float value = (40.f + slot * 160.f) / 255.f;
    const float color[] = {value, value, value, 1};
    context->ClearRenderTargetView(target.get(), color);
    ProgramFrame frame; frame.frameNumber = slot + 1; frame.productionSlot = slot;
    frame.productionAnchorNs = anchorNs; frame.width = frame.height = 64;
    buffer.submit(context.get(), input.get(), input.get(), std::move(frame), false); context->Flush();
  }
  ProgramFrame delivered;
  ASSERT_TRUE(buffer.take(delivered, 1500)); ASSERT_EQ(delivered.frameNumber, 1);
  ASSERT_TRUE(buffer.take(delivered, 1500)); ASSERT_EQ(delivered.frameNumber, 2);
  ProgramFrameSharedTexture texture;
  std::shared_ptr<const void> owner;
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (std::chrono::steady_clock::now() < limit) {
    if (buffer.multiview(texture, owner, 3, true, D3DProgramBuffer::DisplaySlot::Current) && texture.frameNumber == 2) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(owner != nullptr); ASSERT_EQ(texture.frameNumber, 2);
  ComPtrLite<ID3D11Texture2D> imported;
  const auto handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(texture.sharedHandleHex, nullptr, 0)));
  ASSERT_TRUE(SUCCEEDED(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(imported.put()))));
  context->CopyResource(staging.get(), imported.get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
  const auto pixel = static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + 32 * 4];
  context->Unmap(staging.get(), 0);
  EXPECT_EQ(pixel, 200);
  owner.reset(); texture = {};
  EXPECT_FALSE(buffer.multiview(texture, owner, 4, true, D3DProgramBuffer::DisplaySlot::Current)); // No future or relabelled image.
  ASSERT_TRUE(buffer.multiview(texture, owner, 3, true)); // Inline compatibility keeps its earlier slot.
  EXPECT_EQ(texture.frameNumber, 1);
  EXPECT_EQ(buffer.diagnostics().capacity, 5);
  EXPECT_EQ(buffer.diagnostics().underruns, 0u);
}

TEST(D3DProgramBuffer, DeadlineCopiesContinueWhileOptionalOwnerIsBlockedAndKeepExactPixels) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> producer, monitor;
  ComPtrLite<ID3D11DeviceContext> producerContext, monitorContext;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, producerContext.put())));
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, monitor.put(), nullptr, monitorContext.put())));
  auto registration = D3DVideoConsumers::add(monitor.get(), true);
  ComPtrLite<IDXGIDevice> dxgi; ComPtrLite<IDXGIAdapter> adapter;
  ASSERT_TRUE(SUCCEEDED(producer->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put()))));
  ASSERT_TRUE(SUCCEEDED(dxgi->GetAdapter(adapter.put())));
  std::atomic<bool> entered{false}, released{false};
  std::atomic<int> firstPixel{-1}, lastPixel{-1};
  D3D11_TEXTURE2D_DESC desc{}; desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtrLite<ID3D11Texture2D> staging;
  ASSERT_TRUE(SUCCEEDED(monitor->CreateTexture2D(&desc, nullptr, staging.put())));
  MonitorRenderWorker optional([&](const MonitorRenderRequest& request) {
    if (!entered.exchange(true)) while (!released.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto image = std::dynamic_pointer_cast<const D3DVideoImage>(request.readyProgramImage);
    const auto* view = image ? image->view(registration->id) : nullptr;
    if (!view) throw std::runtime_error("completed Program view missing");
    monitorContext->CopyResource(staging.get(), view->texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(monitorContext->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) throw std::runtime_error("pixel read failed");
    const int pixel = static_cast<const uint8_t*>(mapped.pData)[0]; monitorContext->Unmap(staging.get(), 0);
    if (firstPixel.load() < 0) firstPixel.store(pixel);
    lastPixel.store(pixel);
    return MonitorRenderResult{};
  });
  struct Release { std::atomic<bool>& gate; ~Release() { gate.store(true); } } release{released};
  auto owner = std::make_shared<std::unique_ptr<D3DProgramCopyOwner>>();
  MonitorRenderWorker critical([&optional, owner](const MonitorRenderRequest& request) {
    optional.submit((*owner)->copy(request));
    MonitorRenderResult result; result.programDisplayReader = (*owner)->observation(); return result;
  }, [owner, &adapter] { *owner = std::make_unique<D3DProgramCopyOwner>(adapter.get(), 64, 64); }, {}, false);
  ASSERT_TRUE(critical.waitForInitialization(std::chrono::seconds(2)));
  D3DProgramDisplaySnapshots input; ASSERT_TRUE(input.initialize(producer.get(), 64, 64, 904));
  D3D11_QUERY_DESC queryDesc{D3D11_QUERY_EVENT, 0}; ComPtrLite<ID3D11Query> produced;
  ASSERT_TRUE(SUCCEEDED(producer->CreateQuery(&queryDesc, produced.put())));
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
  for (int n = 1; n <= 24; ++n) {
    const auto target = anchor + std::chrono::nanoseconds((n - 1) * 1000000000LL / 60);
    std::this_thread::sleep_until(target);
    auto slot = input.reserve(); ASSERT_TRUE(slot != nullptr);
    std::vector<uint8_t> pixels(64 * 64 * 4, static_cast<uint8_t>(n));
    producerContext->UpdateSubresource(slot->texture.get(), 0, nullptr, pixels.data(), 64 * 4, 0);
    producerContext->End(produced.get()); producerContext->Flush();
    BOOL ready = FALSE;
    const auto deadline = target + std::chrono::nanoseconds(1000000000LL / 60);
    while (producerContext->GetData(produced.get(), &ready, sizeof(ready), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE &&
        std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::microseconds(100));
    ASSERT_TRUE(ready);
    ProgramFrame frame; frame.deliverySequence = frame.frameNumber = n;
    frame.timelineTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(target.time_since_epoch()).count()/100;
    input.stamp(slot, frame);
    MonitorRenderRequest request; request.sequence = n; request.multiviewActive = request.bufferedProgram = true;
    request.programDisplayTargetNs = std::chrono::duration_cast<std::chrono::nanoseconds>(target.time_since_epoch()).count();
    request.programDisplayDeadlineNs = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline.time_since_epoch()).count();
    request.deliveredProgramOwner = slot; critical.submit(std::move(request));
    while ((!critical.latest() || critical.latest()->sequence < n) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    ASSERT_TRUE(critical.latest() && critical.latest()->sequence == n);
    const auto observed = critical.latest()->programDisplayReader;
    EXPECT_EQ(observed.copies, static_cast<uint64_t>(n)); EXPECT_EQ(observed.completedCopies, static_cast<uint64_t>(n));
    EXPECT_EQ(observed.refused, 0u); EXPECT_EQ(observed.skipped, 0u); EXPECT_EQ(observed.gpuReadinessDeadlineMisses, 0u);
  }
  ASSERT_TRUE(entered.load()); EXPECT_EQ(optional.diagnostics().completed, 0u);
  released.store(true);
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (lastPixel.load() != 24 && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_EQ(firstPixel.load(), 1); EXPECT_EQ(lastPixel.load(), 24); EXPECT_EQ(optional.diagnostics().failed, 0u);
}

TEST(D3DProgramBuffer, PrivateOutputPressureNeedsIndependentConsumerRetirementAndKeepsOriginalDeadline) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> producer, critical, monitor;
  ComPtrLite<ID3D11DeviceContext> producerContext, criticalContext, monitorContext;
  for (auto pair : {std::make_pair(&producer, &producerContext), std::make_pair(&critical, &criticalContext), std::make_pair(&monitor, &monitorContext)})
    ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, pair.first->put(), nullptr, pair.second->put())));
  auto criticalRegistration = D3DVideoConsumers::add(critical.get(), true);
  auto monitorRegistration = D3DVideoConsumers::add(monitor.get(), true);
  for (bool independentlyRetire : {false, true}) {
    D3DProgramDisplaySnapshots input; ASSERT_TRUE(input.initialize(producer.get(), 64, 64, 904));
    D3DProgramDisplayReader reader; reader.prewarm(critical.get(), criticalContext.get(), 64, 64, true);
    D3DVideoReadLeases leases(monitor.get(), monitorContext.get());
    D3D11_TEXTURE2D_DESC desc{}; desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtrLite<ID3D11Texture2D> sink;
    ASSERT_TRUE(SUCCEEDED(monitor->CreateTexture2D(&desc, nullptr, sink.put())));
    std::vector<std::shared_ptr<D3DProgramDisplaySnapshots::Snapshot>> inputs;
    for (int n = 1; n <= 3; ++n) {
      auto slot = input.reserve(); ASSERT_TRUE(slot != nullptr); inputs.push_back(slot);
      ProgramFrame frame; frame.frameNumber = frame.deliverySequence = n; input.stamp(slot, frame);
      reader.copy(critical.get(), criticalContext.get(), slot);
      MonitorRenderRequest request; request.programDisplayDeadlineNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
          (std::chrono::steady_clock::now()+std::chrono::seconds(1)).time_since_epoch()).count();
      reader.completeBeforeAuxiliary(criticalContext.get(), request);
      ASSERT_TRUE(reader.completedImage() != nullptr); ASSERT_TRUE(leases.hold(reader.completedImage()));
      const auto image = std::dynamic_pointer_cast<const D3DVideoImage>(reader.completedImage());
      const auto* view = image->view(monitorRegistration->id); ASSERT_TRUE(view != nullptr);
      monitorContext->CopyResource(sink.get(), view->texture.Get());
    }
    // All three destinations are held by an unfinished consumer batch, while
    // the critical input queries have already completed. No new image can make
    // the consumer's old lazy hold()-time polling run.
    EXPECT_EQ(reader.observation().gpuReads, 0);
    auto slot = input.reserve(); ASSERT_TRUE(slot != nullptr);
    ProgramFrame frame; frame.frameNumber = frame.deliverySequence = 4; input.stamp(slot, frame);
    std::future<void> release;
    if (independentlyRetire) release = std::async(std::launch::async, [&] {
      timer.waitUntil(std::chrono::steady_clock::now()+std::chrono::milliseconds(2));
      leases.finish(); monitorContext->Flush();
      const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(1);
      while (leases.retire() && std::chrono::steady_clock::now()<limit) timer.waitUntil(std::chrono::steady_clock::now()+std::chrono::microseconds(100));
    });
    const auto target = std::chrono::steady_clock::now();
    const auto targetNs = std::chrono::duration_cast<std::chrono::nanoseconds>(target.time_since_epoch()).count();
    MonitorRenderRequest request; request.programDisplayTargetNs = targetNs; request.programDisplayDeadlineNs = targetNs+10000000;
    reader.copy(critical.get(), criticalContext.get(), slot, targetNs, request.programDisplayDeadlineNs, &request);
    reader.completeBeforeAuxiliary(criticalContext.get(), request);
    if (release.valid()) release.get();
    else { leases.finish(); monitorContext->Flush(); while (leases.retire()) std::this_thread::sleep_for(std::chrono::microseconds(100)); }
    const auto observed = reader.observation();
    std::fprintf(stderr, "[private-output-pressure] independently_retire=%d copies=%llu refused=%llu pressures=%llu recovered=%llu wait_ns=%lld\n",
        independentlyRetire, static_cast<unsigned long long>(observed.copies), static_cast<unsigned long long>(observed.refused),
        static_cast<unsigned long long>(observed.capacityPressures), static_cast<unsigned long long>(observed.admittedAfterPressure),
        static_cast<long long>(observed.retryMaximumNs));
    EXPECT_EQ(observed.capacityPressures, 1u);
    EXPECT_EQ(observed.refused, independentlyRetire ? 0u : 1u);
    EXPECT_EQ(observed.copies, independentlyRetire ? 4u : 3u);
    EXPECT_EQ(observed.admittedAfterPressure, independentlyRetire ? 1u : 0u);
    EXPECT_EQ(observed.gpuReadinessDeadlineMisses, 0u);
  }
}

TEST(D3DProgramBuffer, DisplayReaderUsesSetupImportsForEverySlotWithoutCriticalDriverImport) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> producer, consumer;
  ComPtrLite<ID3D11DeviceContext> producerContext, consumerContext;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, producerContext.put())));
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, consumer.put(), nullptr, consumerContext.put())));
  auto registration = D3DVideoConsumers::add(consumer.get(), true);
  D3DProgramDisplaySnapshots pool; ASSERT_TRUE(pool.initialize(producer.get(), 64, 64, 945));
  D3DProgramDisplayReader reader; reader.prewarm(consumer.get(), consumerContext.get(), 64, 64);
  D3DProgramDisplayReaderTestAccess::fault(reader, [](ProgramDisplayReason reason) -> std::optional<HRESULT> {
    return reason == ProgramDisplayReason::Import ? std::optional<HRESULT>(E_FAIL) : std::nullopt;
  });
  D3D11_TEXTURE2D_DESC desc{}; desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtrLite<ID3D11Texture2D> staging;
  ASSERT_TRUE(SUCCEEDED(consumer->CreateTexture2D(&desc, nullptr, staging.put())));
  D3D11_QUERY_DESC queryDesc{D3D11_QUERY_EVENT, 0}; ComPtrLite<ID3D11Query> produced;
  ASSERT_TRUE(SUCCEEDED(producer->CreateQuery(&queryDesc, produced.put())));
  std::vector<std::shared_ptr<D3DProgramDisplaySnapshots::Snapshot>> leases;
  for (size_t index = 0; index < D3DProgramDisplaySnapshots::Capacity; ++index) {
    auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr); leases.push_back(slot);
    std::vector<uint8_t> pixels(64 * 64 * 4, static_cast<uint8_t>(17 + index));
    producerContext->UpdateSubresource(slot->texture.get(), 0, nullptr, pixels.data(), 64 * 4, 0);
    producerContext->End(produced.get()); producerContext->Flush();
    BOOL ready = FALSE; const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (producerContext->GetData(produced.get(), &ready, sizeof(ready), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE &&
        std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ASSERT_TRUE(ready);
    ProgramFrame frame; frame.deliverySequence = frame.frameNumber = index + 1; pool.stamp(slot, frame);
    auto* view = reader.copy(consumer.get(), consumerContext.get(), slot); ASSERT_TRUE(view != nullptr);
    ComPtrLite<ID3D11Resource> image; view->GetResource(image.put());
    consumerContext->CopyResource(staging.get(), image.get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    ASSERT_TRUE(SUCCEEDED(consumerContext->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
    EXPECT_EQ(static_cast<const uint8_t*>(mapped.pData)[0], static_cast<uint8_t>(17 + index));
    consumerContext->Unmap(staging.get(), 0); reader.retire(consumerContext.get(), 0);
  }
  EXPECT_EQ(reader.observation().copies, D3DProgramDisplaySnapshots::Capacity);
  EXPECT_EQ(reader.observation().refused, 0u);
}

TEST(D3DProgramBuffer, DisplayReaderAttributesEachResourceFailureAndExportsExactIncident) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 904));
  auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
  ProgramFrame frame; frame.deliverySequence = frame.frameNumber = 91;
  pool.stamp(slot, frame);
  std::shared_ptr<const void> owner = slot;
  for (auto reason : {ProgramDisplayReason::QueryCreate, ProgramDisplayReason::Import,
      ProgramDisplayReason::TextureCreate, ProgramDisplayReason::SrvCreate}) {
    D3DProgramDisplayReader reader;
    D3DProgramDisplayReaderTestAccess::fault(reader, [reason](ProgramDisplayReason actual) -> std::optional<HRESULT> {
      if (actual == reason) return E_OUTOFMEMORY;
      return {};
    });
    EXPECT_EQ(reader.copy(device.get(), context.get(), owner), nullptr);
    auto evidence = reader.observation();
    EXPECT_EQ(evidence.refused, 1u);
    EXPECT_EQ(evidence.refusalReasons[static_cast<size_t>(reason)], 1u);
    EXPECT_EQ(evidence.copies, 0u); EXPECT_EQ(evidence.gpuReads, 0);
    ASSERT_TRUE(evidence.incidentTrace != nullptr);
    const auto& event = evidence.incidentTrace->back();
    EXPECT_EQ(event.reason, reason); EXPECT_EQ(event.hresult, E_OUTOFMEMORY);
    EXPECT_EQ(event.requested, 91u); EXPECT_EQ(event.generation, 904u);
    EXPECT_EQ(event.width, 64u); EXPECT_EQ(event.deviceHresult, S_OK);
    auto result = std::make_shared<MonitorRenderResult>(); result->programDisplayReader = evidence;
    const auto json = programDisplayEvidence(result);
    EXPECT_EQ(json.get("latestReader")->getNumber("readerReadLimit"), 2);
    EXPECT_EQ(json.get("latestReader")->get("incidentTrace")->asArray().back().getString("requestedSequence"), "91");
    EXPECT_FALSE(json.get("observed")->asBool()); // No invented exported-image attribution.
    EXPECT_FALSE(json.get("displayPresentationVerified")->asBool());
    D3DProgramDisplayReaderTestAccess::fault(reader, {});
    if (reason != ProgramDisplayReason::QueryCreate) {
      EXPECT_NE(reader.copy(device.get(), context.get(), owner), nullptr);
      EXPECT_EQ(reader.observation().copies, 1u);
      EXPECT_EQ(reader.observation().refused, 1u);
      EXPECT_EQ(reader.observation().skipped, 0u);
      context->Flush();
    }
  }
}

TEST(D3DProgramBuffer, DisplayReaderCapacityRefusalRecordsPendingIdentitiesWithoutReleasingThem) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 905));
  D3DProgramDisplayReader reader;
  D3DProgramDisplayReaderTestAccess::fault(reader, [](ProgramDisplayReason reason) -> std::optional<HRESULT> {
    return reason == ProgramDisplayReason::QueryRead ? std::optional<HRESULT>(S_FALSE) : std::nullopt;
  });
  std::vector<std::shared_ptr<D3DProgramDisplaySnapshots::Snapshot>> slots;
  for (int i = 1; i <= 3; ++i) {
    auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
    ProgramFrame frame; frame.deliverySequence = frame.frameNumber = i;
    pool.stamp(slot, frame); slots.push_back(slot);
    reader.copy(device.get(), context.get(), slot);
  }
  const auto observation = reader.observation();
  EXPECT_EQ(observation.copies, 2u); EXPECT_EQ(observation.completedCopies, 0u);
  EXPECT_EQ(observation.refusalReasons[static_cast<size_t>(ProgramDisplayReason::ReadCapacity)], 1u);
  EXPECT_EQ(observation.notReadyPolls, 3u);
  ASSERT_TRUE(observation.incidentTrace != nullptr);
  const auto& incident = observation.incidentTrace->back();
  EXPECT_EQ(incident.pending, 2u); EXPECT_EQ(incident.requested, 3u);
  EXPECT_EQ(incident.pendingSequences[0], 1u); EXPECT_EQ(incident.pendingSequences[1], 2u);
  EXPECT_GE(incident.pendingAgesNs[0], 0);
  EXPECT_FALSE(slots[0]->quarantined.load()); // Retained, not prematurely recycled.
  // A genuine query failure is separately attributed and cannot release either lease.
  D3DProgramDisplayReaderTestAccess::fault(reader, [](ProgramDisplayReason reason) -> std::optional<HRESULT> {
    return reason == ProgramDisplayReason::QueryRead ? std::optional<HRESULT>(E_FAIL) : std::nullopt;
  });
  reader.retire(context.get());
  EXPECT_EQ(reader.observation().gpuReads, 2);
  EXPECT_EQ(reader.observation().refusalReasons[static_cast<size_t>(ProgramDisplayReason::QueryRead)], 1u);
  EXPECT_EQ(reader.observation().state, "failed");
  EXPECT_TRUE(slots[0]->quarantined.load());
  for (int i = 0; i < 600; ++i) reader.copy(device.get(), context.get(), slots[2]);
  EXPECT_EQ(reader.observation().incidentTrace->size(), D3DProgramDisplayReader::TraceCapacity);
  EXPECT_GT(reader.observation().traceOverwritten, 0u);
  EXPECT_EQ(reader.observation().traceCaptureFailures, 0u);
  EXPECT_EQ(reader.observation().refusalReasons[static_cast<size_t>(ProgramDisplayReason::FailedReader)], 600u);
  EXPECT_EQ(reader.observation().copies, 2u);
  context->Flush();
}

TEST(D3DProgramBuffer, DisplayReaderRetriesSameIdentityWithinOriginalDeadlineAndHonorsExpiryAndCancellation) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  auto pixel = [&](ID3D11ShaderResourceView* view) {
    ComPtrLite<ID3D11Resource> source;
    ComPtrLite<ID3D11Texture2D> texture, staging;
    view->GetResource(source.put());
    EXPECT_TRUE(SUCCEEDED(source->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put()))));
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    EXPECT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put())));
    context->CopyResource(staging.get(), texture.get()); context->Flush();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    EXPECT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const int value = static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + 32 * 4];
    context->Unmap(staging.get(), 0); return value;
  };
  // Functional clock, not a hardware timing qualification: the completion
  // seam controls observation availability; staging pixels independently prove
  // the real submitted copy. No simulated success releases a GPU-owned lease.
  for (int mode = 0; mode < 5; ++mode) { // legacy one-poll, delayed retry, expired, cancelled, immediate recheck
    D3DProgramDisplaySnapshots pool;
    ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 1000 + mode));
    D3DProgramDisplayReader reader;
    int64_t clock = 1000000000;
    const int64_t target = clock, deadline = clock + 16666667;
    D3DProgramDisplayReaderTestAccess::clock(reader, [&] { return clock; });
    D3DProgramDisplayReaderTestAccess::fault(reader, [](ProgramDisplayReason reason) -> std::optional<HRESULT> {
      return reason == ProgramDisplayReason::QueryRead ? std::optional<HRESULT>(S_FALSE) : std::nullopt;
    });
    std::vector<std::shared_ptr<D3DProgramDisplaySnapshots::Snapshot>> slots;
    ID3D11ShaderResourceView* view = nullptr;
    for (int sequence = 1; sequence <= 3; ++sequence) {
      auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
      std::vector<uint8_t> color(64 * 64 * 4, static_cast<uint8_t>(sequence * 60));
      for (size_t i = 3; i < color.size(); i += 4) color[i] = 255;
      context->UpdateSubresource(slot->texture.get(), 0, nullptr, color.data(), 256, 0);
      ProgramFrame frame; frame.frameNumber = frame.deliverySequence = sequence;
      pool.stamp(slot, frame); slots.push_back(slot);
      if (sequence < 3) view = reader.copy(device.get(), context.get(), slot);
    }
    ASSERT_TRUE(view != nullptr);
    EXPECT_EQ(pixel(view), 120); // Genuine completion, while query observation remains held.
    auto cancellation = std::make_shared<MonitorCancellationState>();
    MonitorRenderRequest request; request.cancellation = cancellation;
    unsigned polls = 0;
    D3DProgramDisplayReaderTestAccess::fault(reader, [&](ProgramDisplayReason reason) -> std::optional<HRESULT> {
      if (reason != ProgramDisplayReason::QueryRead) return {};
      ++polls;
      if (polls > 20) clock = deadline; // Broken progress cannot wedge the functional test.
      if (polls > 2 && mode == 2) clock = deadline;
      if (polls > 2 && mode == 3) cancellation->stopped = true;
      if (mode == 1 && polls > 4) return {}; // Real GetData, after two held admission/recheck polls.
      if (mode == 4 && polls > 2) return {}; // The pressure-only flushing recheck can retire real completed reads.
      return S_FALSE;
    });
    view = reader.copy(device.get(), context.get(), slots[2], target, mode == 0 ? 0 : deadline, &request);
    const auto evidence = reader.observation();
    EXPECT_EQ(evidence.capacityPressures, 1u);
    EXPECT_EQ(evidence.lateSubmissions, 0u);
    if (mode == 1 || mode == 4) {
      EXPECT_EQ(reader.copied(), 3u); EXPECT_EQ(pixel(view), 180);
      EXPECT_EQ(evidence.refused, 0u); EXPECT_EQ(evidence.skipped, 0u);
      EXPECT_EQ(evidence.admittedAfterPressure, 1u);
      EXPECT_EQ(evidence.gpuReads, 1);
      if (mode == 4) EXPECT_EQ(evidence.flushingPollRetirements, 2u);
    } else {
      EXPECT_EQ(reader.requested(), 3u); EXPECT_EQ(reader.copied(), 2u);
      EXPECT_EQ(pixel(view), 120); EXPECT_EQ(evidence.gpuReads, 2);
      const auto reason = mode == 0 ? ProgramDisplayReason::ReadCapacity :
          mode == 2 ? ProgramDisplayReason::Deadline : ProgramDisplayReason::Cancelled;
      EXPECT_EQ(evidence.refusalReasons[static_cast<size_t>(reason)], 1u);
      EXPECT_EQ(evidence.refused, mode == 3 ? 0u : 1u);
    }
    D3DProgramDisplayReaderTestAccess::fault(reader, {});
    reader.retire(context.get());
    EXPECT_EQ(reader.observation().gpuReads, 0);
    EXPECT_FALSE(slots[0]->quarantined.load());
  }
}

TEST(D3DProgramBuffer, DisplayReaderRetainsOneReadinessDeadlineFailureAfterLateRecovery) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 930));
  auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
  ProgramFrame frame; frame.frameNumber = frame.deliverySequence = 9; pool.stamp(slot, frame);
  D3DProgramDisplayReader reader;
  int64_t clock = 1000000000;
  const auto target = clock, deadline = clock + 16666667;
  D3DProgramDisplayReaderTestAccess::clock(reader, [&] { return clock; });
  ASSERT_TRUE(reader.copy(device.get(), context.get(), slot, target, deadline) != nullptr);
  D3DProgramDisplayReaderTestAccess::fault(reader, [](ProgramDisplayReason reason) -> std::optional<HRESULT> {
    return reason == ProgramDisplayReason::QueryRead ? std::optional<HRESULT>(S_FALSE) : std::nullopt;
  });
  clock = deadline;
  reader.retire(context.get()); reader.retire(context.get());
  auto evidence = reader.observation();
  EXPECT_EQ(evidence.gpuReadinessDeadlineMisses, 1u);
  EXPECT_EQ(evidence.completedCopies, 0u); EXPECT_EQ(evidence.gpuReads, 1);
  EXPECT_FALSE(slot->quarantined.load()); // Still leased; missed readiness cannot permit reuse.
  ASSERT_TRUE(evidence.incidentTrace != nullptr);
  bool attributed = false;
  for (const auto& event : *evidence.incidentTrace) if (event.stage == 9) {
    attributed = true;
    EXPECT_EQ(event.subjectSequence, 9u); EXPECT_EQ(event.subjectGeneration, 930u);
    EXPECT_EQ(event.deadlineNs, deadline); EXPECT_EQ(event.observedNs, deadline);
  }
  EXPECT_TRUE(attributed);
  D3DProgramDisplayReaderTestAccess::fault(reader, {});
  context->Flush(); ++clock;
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (reader.needsRetirement() && std::chrono::steady_clock::now() < limit) {
    reader.retire(context.get(), 0); std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  evidence = reader.observation();
  EXPECT_EQ(evidence.gpuReads, 0); EXPECT_EQ(evidence.completedCopies, 1u);
  EXPECT_EQ(evidence.gpuDeadlineCompletedReads, 1u);
  EXPECT_EQ(evidence.gpuReadinessDeadlineMisses, 1u); // Recovery cannot reset away the failed deadline.
}

TEST(D3DProgramBuffer, DisplayReaderCriticalCompletionUsesOriginalDeadlineAndHonorsCancellation) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 931));
  auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
  ProgramFrame frame; frame.frameNumber = frame.deliverySequence = 10; pool.stamp(slot, frame);
  D3DProgramDisplayReader reader;
  int64_t clock = 1000000000;
  D3DProgramDisplayReaderTestAccess::clock(reader, [&] { return clock; });
  MonitorRenderRequest request; request.programDisplayDeadlineNs = clock + 16666667;
  auto cancellation = std::make_shared<MonitorCancellationState>(); request.cancellation = cancellation;
  ASSERT_TRUE(reader.copy(device.get(), context.get(), slot, clock, request.programDisplayDeadlineNs, &request) != nullptr);
  int polls = 0;
  D3DProgramDisplayReaderTestAccess::fault(reader, [&](ProgramDisplayReason reason) -> std::optional<HRESULT> {
    if (reason != ProgramDisplayReason::QueryRead) return std::nullopt;
    ++polls; clock += 1000000; return S_FALSE;
  });
  cancellation->stopped.store(true);
  reader.completeBeforeAuxiliary(context.get(), request);
  EXPECT_EQ(polls, 0); EXPECT_EQ(reader.observation().gpuReads, 1);
  cancellation->stopped.store(false);
  reader.completeBeforeAuxiliary(context.get(), request);
  EXPECT_EQ(polls, 17); EXPECT_EQ(reader.observation().gpuReadinessDeadlineMisses, 1u);
  EXPECT_EQ(reader.observation().completedCopies, 0u); EXPECT_EQ(reader.refused(), 0u);
  EXPECT_EQ(request.programDisplayDeadlineNs, 1016666667);
  D3DProgramDisplayReaderTestAccess::fault(reader, {});
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (reader.needsRetirement() && std::chrono::steady_clock::now() < limit) {
    reader.retire(context.get(), 0); std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(reader.observation().gpuReads, 0);
  EXPECT_EQ(reader.observation().gpuReadinessDeadlineMisses, 1u);
}

TEST(D3DProgramBuffer, ExactDisplayPublicationCannotSubstituteAnOlderIdentity) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 932));
  auto old = pool.reserve(); ASSERT_TRUE(old != nullptr);
  ProgramFrame frame; frame.frameNumber = frame.deliverySequence = 4; frame.timelineTimestamp100ns = 100;
  pool.stamp(old, frame); pool.publish(old);
  ProgramFrameSharedTexture texture; std::shared_ptr<const void> owner;
  ASSERT_TRUE(pool.select(200, texture, owner)); EXPECT_EQ(texture.frameNumber, 4);
  texture = {}; owner.reset();
  EXPECT_FALSE(pool.select(200, texture, owner, true)); EXPECT_FALSE(owner);
  auto next = pool.reserve(); ASSERT_TRUE(next != nullptr);
  frame.frameNumber = frame.deliverySequence = 5; frame.timelineTimestamp100ns = 200;
  pool.stamp(next, frame); pool.publish(next);
  ASSERT_TRUE(pool.select(200, texture, owner, true)); EXPECT_EQ(texture.frameNumber, 5);
  EXPECT_EQ(owner.get(), next.get());
  D3DProgramDisplayReader reader;
  MonitorRenderRequest request; request.programDisplayDeadlineNs = 1;
  reader.publicationUnavailable(device.get(), request);
  EXPECT_EQ(reader.refused(), 1u); EXPECT_EQ(reader.observation().reused, 0u);
  EXPECT_EQ(reader.observation().refusalReasons[static_cast<size_t>(ProgramDisplayReason::Deadline)], 1u);
  ASSERT_TRUE(reader.observation().incidentTrace != nullptr);
  bool missingPublication = false;
  for (const auto& event : *reader.observation().incidentTrace) if (event.stage == 23) missingPublication = true;
  EXPECT_TRUE(missingPublication);
}

TEST(D3DProgramBuffer, DisplayReaderPrewarmCannotAdvertisePixelsBeforeARealCopy) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplayReader reader; reader.prewarm(device.get(), context.get(), 64, 64);
  EXPECT_FALSE(reader.observation().observed); EXPECT_EQ(reader.observation().copies, 0u);
  EXPECT_EQ(reader.copy(device.get(), context.get(), {}), nullptr);
  D3DProgramDisplaySnapshots pool; ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 933));
  auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
  ProgramFrame frame; frame.frameNumber = frame.deliverySequence = 11; pool.stamp(slot, frame);
  D3DProgramDisplayReaderTestAccess::fault(reader, [](ProgramDisplayReason reason) -> std::optional<HRESULT> {
    return reason == ProgramDisplayReason::Import ? std::optional<HRESULT>(E_FAIL) : std::nullopt;
  });
  EXPECT_EQ(reader.copy(device.get(), context.get(), slot), nullptr);
  EXPECT_FALSE(reader.observation().observed); EXPECT_EQ(reader.observation().copies, 0u);
  D3DProgramDisplayReaderTestAccess::fault(reader, {});
  ASSERT_TRUE(reader.copy(device.get(), context.get(), slot) != nullptr);
  EXPECT_TRUE(reader.observation().observed); EXPECT_EQ(reader.observation().copies, 1u);
  context->Flush();
  const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(2);
  while (reader.needsRetirement() && std::chrono::steady_clock::now() < limit) {
    reader.retire(context.get(), 0); std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(reader.observation().completedCopies, 1u);
}

TEST(D3DProgramBuffer, ImmutableDisplayLeaseSurvivesUnreadPublicationAndPoolExhaustion) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 19));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> input, staging;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, input.put())));
  ASSERT_TRUE(SUCCEEDED(device->CreateRenderTargetView(input.get(), nullptr, target.put())));
  desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put())));
  std::shared_ptr<const void> retained;
  ProgramFrameSharedTexture published;
  for (int sequence = 1; sequence <= 100; ++sequence) {
    auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
    const float color[] = {sequence / 255.f, sequence / 255.f, sequence / 255.f, 1};
    context->ClearRenderTargetView(target.get(), color);
    context->CopyResource(slot->texture.get(), input.get());
    context->CopyResource(staging.get(), slot->texture.get()); context->Flush();
    // A blocking staging map proves this test publication's GPU copy completed.
    D3D11_MAPPED_SUBRESOURCE mapped{};
    ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
    context->Unmap(staging.get(), 0);
    ProgramFrame frame; frame.frameNumber = frame.deliverySequence = sequence;
    frame.timelineTimestamp100ns = sequence * 166667;
    pool.stamp(slot, frame); pool.publish(slot);
    if (sequence == 1) ASSERT_TRUE(pool.select(frame.timelineTimestamp100ns, published, retained));
  }
  const auto held = std::static_pointer_cast<const D3DProgramDisplaySnapshots::Snapshot>(retained);
  EXPECT_EQ(held->frame.frameNumber, 1); EXPECT_EQ(held->generation, 19u);
  context->CopyResource(staging.get(), held->texture.get()); context->Flush();
  D3D11_MAPPED_SUBRESOURCE mapped{};
  ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
  EXPECT_EQ(static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + 32 * 4], 1);
  context->Unmap(staging.get(), 0);
  std::vector<std::shared_ptr<D3DProgramDisplaySnapshots::Snapshot>> writers;
  while (auto slot = pool.reserve()) writers.push_back(std::move(slot));
  // Held publication + two history slots + five reserved writers = eight.
  EXPECT_EQ(writers.size(), 5u);
  EXPECT_EQ(pool.reserve(), nullptr);
  writers.clear(); EXPECT_NE(pool.reserve(), nullptr);
}

TEST(D3DProgramBuffer, UnretiredMonitorGpuReadQuarantinesItsPublicationOnShutdown) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3DProgramDisplaySnapshots pool;
  ASSERT_TRUE(pool.initialize(device.get(), 64, 64, 41));
  auto slot = pool.reserve(); ASSERT_TRUE(slot != nullptr);
  const auto quarantinedSlot = slot->slot;
  ProgramFrame frame; frame.deliverySequence = frame.frameNumber = 1; frame.timelineTimestamp100ns = 1;
  pool.stamp(slot, frame); pool.publish(slot); // No producer GPU writes in this lifetime-only test.
  ProgramFrameSharedTexture texture;
  std::shared_ptr<const void> owner;
  ASSERT_TRUE(pool.select(1, texture, owner));
  {
    D3DProgramDisplayReader reader;
    ASSERT_TRUE(reader.copy(device.get(), context.get(), owner) != nullptr);
    EXPECT_EQ(reader.observation().gpuReads, 1);
    // Intentionally stop without flushing/polling completion. CPU publication
    // ownership must not be released into a reusable writer slot.
  }
  EXPECT_TRUE(slot->quarantined.load());
  owner.reset(); slot.reset();
  for (int n = 2; n < 30; ++n) {
    auto next = pool.reserve(); ASSERT_TRUE(next != nullptr);
    EXPECT_NE(next->slot, quarantinedSlot);
    frame.deliverySequence = frame.frameNumber = n; frame.timelineTimestamp100ns = n;
    pool.stamp(next, frame); pool.publish(next);
  }
  context->Flush();
}

TEST(D3DProgramBuffer, DisplayReaderRetiresOldGenerationAndReusesItsImageAcrossSlots) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> producer, consumer;
  ComPtrLite<ID3D11DeviceContext> writer, readerContext;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, writer.put())));
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, consumer.put(), nullptr, readerContext.put())));
  auto publish = [&](D3DProgramDisplaySnapshots& pool, int width, int sequence, int value) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width; desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtrLite<ID3D11Texture2D> source, staging;
    ComPtrLite<ID3D11RenderTargetView> target;
    if (FAILED(producer->CreateTexture2D(&desc, nullptr, source.put())) ||
        FAILED(producer->CreateRenderTargetView(source.get(), nullptr, target.put()))) return std::shared_ptr<const void>{};
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(producer->CreateTexture2D(&desc, nullptr, staging.put()))) return std::shared_ptr<const void>{};
    auto slot = pool.reserve(); if (!slot) return std::shared_ptr<const void>{};
    const float color[] = {value / 255.f, value / 255.f, value / 255.f, 1};
    writer->ClearRenderTargetView(target.get(), color);
    writer->CopyResource(slot->texture.get(), source.get());
    writer->CopyResource(staging.get(), slot->texture.get()); writer->Flush();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(writer->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return std::shared_ptr<const void>{};
    writer->Unmap(staging.get(), 0); // GPU publication is complete.
    ProgramFrame frame; frame.frameNumber = frame.deliverySequence = sequence;
    frame.timelineTimestamp100ns = sequence;
    pool.stamp(slot, frame); pool.publish(slot);
    ProgramFrameSharedTexture texture; std::shared_ptr<const void> owner;
    pool.select(sequence, texture, owner); return owner;
  };
  auto image = [](ID3D11ShaderResourceView* view) {
    ComPtrLite<ID3D11Resource> resource;
    ComPtrLite<ID3D11Texture2D> texture;
    if (view) { view->GetResource(resource.put()); resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put())); }
    return texture;
  };
  auto readPixel = [&](ID3D11Texture2D* texture, int width) {
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    if (desc.Width != static_cast<UINT>(width)) return -1;
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtrLite<ID3D11Texture2D> staging;
    if (FAILED(consumer->CreateTexture2D(&desc, nullptr, staging.put()))) return -1;
    readerContext->CopyResource(staging.get(), texture); readerContext->Flush();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(readerContext->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return -1;
    const int value = static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + (width / 2) * 4];
    readerContext->Unmap(staging.get(), 0); return value;
  };
  D3DProgramDisplayReader reader;
  auto oldPool = std::make_unique<D3DProgramDisplaySnapshots>();
  ASSERT_TRUE(oldPool->initialize(producer.get(), 64, 64, 51));
  auto oldOwner = publish(*oldPool, 64, 1, 51); ASSERT_TRUE(oldOwner != nullptr);
  std::weak_ptr<const void> oldLifetime = oldOwner;
  auto oldImage = image(reader.copy(consumer.get(), readerContext.get(), oldOwner));
  ASSERT_TRUE(oldImage.get() != nullptr);
  oldOwner.reset(); oldPool.reset(); // Reader's copy has not been flushed/polled.
  EXPECT_FALSE(oldLifetime.expired());
  D3DProgramDisplaySnapshots newPool;
  ASSERT_TRUE(newPool.initialize(producer.get(), 128, 64, 52));
  auto newOwner = publish(newPool, 128, 1, 204); ASSERT_TRUE(newOwner != nullptr);
  auto* resizedView = reader.copy(consumer.get(), readerContext.get(), newOwner);
  auto newImage = image(resizedView); ASSERT_TRUE(newImage.get() != nullptr);
  EXPECT_EQ(readPixel(oldImage.get(), 64), 51);
  EXPECT_EQ(readPixel(newImage.get(), 128), 204);
  reader.retire(readerContext.get());
  EXPECT_TRUE(oldLifetime.expired());
  EXPECT_EQ(reader.observation().generation, 52u);
  EXPECT_EQ(reader.observation().gpuReads, 0);
  auto nextOwner = publish(newPool, 128, 2, 134); ASSERT_TRUE(nextOwner != nullptr);
  EXPECT_EQ(reader.copy(consumer.get(), readerContext.get(), nextOwner), resizedView);
  EXPECT_EQ(readPixel(newImage.get(), 128), 134);
}

TEST(D3DProgramBuffer, CompositionReservationsReuseExistingCapacityAndRejectExpiredOrCancelledTickets) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      device.put(), nullptr, context.put())));
  D3DProgramBuffer buffer(device.get(), 64, 64, 2, 1, {}); ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ProgramFrame first; first.frameNumber = 1; first.productionSlot = 0; first.productionAnchorNs = anchorNs;
  auto cancelled = buffer.reserveComposition(first); ASSERT_TRUE(cancelled.has_value());
  auto next = first; next.frameNumber = 2; next.productionSlot = 1;
  EXPECT_FALSE(buffer.reserveComposition(next)); // a second pending source job is not another queue
  EXPECT_EQ(buffer.diagnostics().capacity, 5); EXPECT_EQ(buffer.diagnostics().occupancy, 1);
  buffer.cancelComposition(*cancelled);
  auto active = buffer.reserveComposition(next); ASSERT_TRUE(active.has_value());
  EXPECT_FALSE(buffer.claimComposition(*cancelled));
  buffer.cancelComposition(*cancelled);
  EXPECT_EQ(buffer.diagnostics().occupancy, 1); // old cancellation cannot release the replacement
  timer.waitUntil(anchor + std::chrono::nanoseconds(50'000'001));
  EXPECT_FALSE(buffer.claimComposition(*active)); // original two-frame deadline is never reset
  buffer.cancelComposition(*active);
  ProgramFrame missing;
  EXPECT_FALSE(buffer.take(missing, 1));
  EXPECT_EQ(buffer.diagnostics().capacity, 5);
  EXPECT_EQ(buffer.diagnostics().occupancy, 0);
}

TEST(D3DProgramBuffer, SubmitsNextFrameWhileEarlierGpuCompletionIsPending) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      device.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, source.put())));
  ASSERT_TRUE(SUCCEEDED(device->CreateRenderTargetView(source.get(), nullptr, target.put())));
  std::atomic<bool> secondSubmitted{false};
  D3DProgramBuffer buffer(device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::beforePrepare(buffer, [&](int64_t slot) {
    if (slot == 1) secondSubmitted.store(true);
  });
  D3DProgramBufferTestAccess::deferPrepareCompletion(buffer, [&](int64_t slot) {
    return slot == 0 && !secondSubmitted.load();
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  for (int slot = 0; slot < 2; ++slot) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    const float gray = (40.0f + slot * 80) / 255;
    const float color[] = {gray, gray, gray, 1};
    context->ClearRenderTargetView(target.get(), color);
    ProgramFrame frame; frame.frameNumber = slot + 1; frame.productionSlot = slot;
    frame.productionAnchorNs = anchorNs; frame.width = frame.height = 64;
    buffer.submit(context.get(), source.get(), source.get(), std::move(frame), true); context->Flush();
  }
  for (int slot = 0; slot < 2; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 100));
    EXPECT_EQ(frame.frameNumber, slot + 1);
    ASSERT_TRUE(frame.programNv12Shared != nullptr);
    const auto expected = static_cast<int>(std::lround(16.0 + 220.0 * (40 + slot * 80) / 256.0));
    EXPECT_TRUE(std::abs(static_cast<int>((*frame.programNv12Shared)[540 * 1920 + 960]) - expected) <= 2);
  }
  EXPECT_TRUE(secondSubmitted.load());
  EXPECT_EQ(buffer.diagnostics().underruns, 0u);
}

TEST(D3DProgramBuffer, SustainsFullSizeNv12PreparationAtSixtyHertz) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      device.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = 1920; desc.Height = 1080; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, source.put())));
  D3DProgramBuffer buffer(device.get(), 1920, 1080, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  std::vector<int64_t> identities;
  for (int slot = 0; slot < 180; ++slot) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(static_cast<int64_t>(slot) * 1'000'000'000 / 60));
    ProgramFrame frame; frame.frameNumber = slot + 1; frame.productionSlot = slot;
    frame.productionAnchorNs = anchorNs; frame.width = 1920; frame.height = 1080;
    buffer.submit(context.get(), source.get(), source.get(), std::move(frame), true);
    context->Flush();
    ProgramFrame delivered;
    while (buffer.take(delivered, 0)) identities.push_back(delivered.frameNumber);
  }
  // Drain the actual tail, then inspect before an intentionally stopped
  // producer creates idle underruns. Every submitted identity must arrive.
  ProgramFrame tail;
  while (identities.size() < 180 && buffer.take(tail, 100)) identities.push_back(tail.frameNumber);
  const auto diagnostics = buffer.diagnostics();
  std::cerr << "full-size Nv12 produced=" << diagnostics.produced
            << " delivered=" << diagnostics.delivered
            << " underruns=" << diagnostics.underruns
            << " overflows=" << diagnostics.overflows << '\n';
  EXPECT_EQ(identities.size(), 180u);
  for (size_t i = 0; i < identities.size(); ++i) EXPECT_EQ(identities[i], static_cast<int64_t>(i + 1));
  EXPECT_EQ(diagnostics.delivered, 180u);
  EXPECT_EQ(diagnostics.underruns, 0u);
  EXPECT_EQ(diagnostics.overflows, 0u);
}

namespace {
// #1521: a 3840x2160 buffer with a uniform grey frame per slot; submits ask for the Program-size NV12.
struct FourKBuffer {
  corevideo::modules::ComPtrLite<ID3D11Device> device;
  corevideo::modules::ComPtrLite<ID3D11DeviceContext> context;
  corevideo::modules::ComPtrLite<ID3D11Texture2D> source;
  corevideo::modules::ComPtrLite<ID3D11RenderTargetView> target;
  // A distinct output copy (the trial watermark stage's), for frames whose taps read it.
  corevideo::modules::ComPtrLite<ID3D11Texture2D> output;
  corevideo::modules::ComPtrLite<ID3D11RenderTargetView> outputTarget;
  FourKBuffer() {
    EXPECT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 3840; desc.Height = 2160; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    EXPECT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, source.put())));
    EXPECT_TRUE(SUCCEEDED(device->CreateRenderTargetView(source.get(), nullptr, target.put())));
    EXPECT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, output.put())));
    EXPECT_TRUE(SUCCEEDED(device->CreateRenderTargetView(output.get(), nullptr, outputTarget.put())));
  }
  void submit(corevideo::modules::D3DProgramBuffer& buffer, int slot, int64_t anchorNs, int gray, bool programSize,
              bool nv12 = true, bool carried = false) {
    const float g = gray / 255.0f;
    const float color[] = {g, g, g, 1};
    context->ClearRenderTargetView(target.get(), color);
    if (carried) context->ClearRenderTargetView(outputTarget.get(), color);
    corevideo::modules::ProgramFrame frame; frame.frameNumber = slot + 1; frame.productionSlot = slot;
    frame.productionAnchorNs = anchorNs; frame.width = 3840; frame.height = 2160;
    buffer.submit(context.get(), source.get(), carried ? output.get() : source.get(), std::move(frame), nv12, nullptr,
                  programSize);
    context->Flush();
  }
};

int expectedLuma(int gray) { return static_cast<int>(std::lround(16.0 + 220.0 * gray / 256.0)); }
}

TEST(D3DProgramBuffer, DeliversProgramSizeNv12OnlyWhenRequested) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  // Slots 0-1 do not ask and are DELIVERED before anyone asks; 2-3 ask. (#1655: a
  // frame still in flight when a tap is armed gets it too; see the test below.)
  std::vector<ProgramFrame> taken;
  for (int slot = 0; slot < 4; ++slot) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    if (slot == 2) {
      for (int i = 0; i < 2; ++i) { ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500)); taken.push_back(std::move(frame)); }
    }
    rig.submit(buffer, slot, anchorNs, 40 + slot * 40, slot >= 2);
  }
  for (int i = 0; i < 2; ++i) { ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500)); taken.push_back(std::move(frame)); }
  for (int slot = 0; slot < 4; ++slot) {
    ProgramFrame frame = taken[static_cast<size_t>(slot)];
    ASSERT_EQ(frame.frameNumber, slot + 1);
    const auto expected = static_cast<int>(std::lround(16.0 + 220.0 * (40 + slot * 40) / 256.0));
    ASSERT_TRUE(frame.programNv12Shared != nullptr);  // the 1080p tap is unchanged
    EXPECT_EQ(frame.programNv12Width, 1920);
    EXPECT_EQ(frame.programNv12Height, 1080);
    if (slot < 2) {
      EXPECT_TRUE(frame.programSizeNv12Shared == nullptr) << "slot " << slot;
      EXPECT_EQ(frame.programSizeNv12Width, 0);
      continue;
    }
    ASSERT_TRUE(frame.programSizeNv12Shared != nullptr) << "slot " << slot;
    EXPECT_EQ(frame.programSizeNv12Width, 3840);
    EXPECT_EQ(frame.programSizeNv12Height, 2160);
    ASSERT_EQ(frame.programSizeNv12Shared->size(), 3840u * 2160u * 3u / 2u);
    const auto& nv12 = *frame.programSizeNv12Shared;
    for (const size_t offset : {size_t{0}, size_t{1080 * 3840 + 1920}, size_t{2159 * 3840 + 3839}})
      EXPECT_TRUE(std::abs(static_cast<int>(nv12[offset]) - expected) <= 2) << "slot " << slot << " Y@" << offset << "=" << int(nv12[offset]);
    const size_t chroma = 3840u * 2160u + 540u * 3840u + 1920u;  // neutral grey: U and V near 128
    EXPECT_TRUE(std::abs(static_cast<int>(nv12[chroma]) - 128) <= 2);
    EXPECT_TRUE(std::abs(static_cast<int>(nv12[chroma + 1]) - 128) <= 2);
  }
  EXPECT_EQ(buffer.diagnostics().underruns, 0u);
}

// #1655: arming a tap (an output, or a recording's Program-size NV12) also serves the
// frames already in flight. They were composed before the arm and are delivered after
// it, inside the take; before this, the first take after arming lost them (2-3 frames
// at buffer depth 3). Each keeps ITS OWN picture: the late tap is converted from that
// slot's copy, not from whatever was rendered last.
namespace {
using Late = corevideo::modules::D3DProgramBufferTestAccess::Late;
// Three frames composed and PREPARED (Ready) with no tap armed, then the Record batch
// arms both taps on the fourth. False when the rig could not get there.
bool composeThreeThenArm(FourKBuffer& rig, corevideo::modules::D3DProgramBuffer& buffer, int64_t anchorNs) {
  using corevideo::modules::D3DProgramBufferTestAccess;
  for (int slot = 0; slot < 3; ++slot) rig.submit(buffer, slot, anchorNs, 40 + slot * 40, false, false);
  if (!D3DProgramBufferTestAccess::waitPrepared(buffer, 3, std::chrono::milliseconds(100))) return false;
  rig.submit(buffer, 3, anchorNs, 160, true, true);
  return true;
}
void expectTaps(const corevideo::modules::ProgramFrame& frame, int slot, bool expected) {
  const int luma = expectedLuma(40 + slot * 40);
  if (!expected) {
    EXPECT_TRUE(frame.programNv12Shared == nullptr) << "slot " << slot << ": no 1080p tap";
    EXPECT_TRUE(frame.programSizeNv12Shared == nullptr) << "slot " << slot << ": no sized tap";
    return;
  }
  ASSERT_TRUE(frame.programNv12Shared != nullptr) << "slot " << slot << ": 1080p tap";
  EXPECT_EQ(frame.programNv12Width, 1920);
  EXPECT_TRUE(std::abs(static_cast<int>((*frame.programNv12Shared)[540u * 1920u + 960u]) - luma) <= 2)
      << "slot " << slot << ": its own picture";
  ASSERT_TRUE(frame.programSizeNv12Shared != nullptr) << "slot " << slot << ": sized tap";
  EXPECT_EQ(frame.programSizeNv12Width, 3840);
  EXPECT_TRUE(std::abs(static_cast<int>((*frame.programSizeNv12Shared)[1080u * 3840u + 1920u]) - luma) <= 2)
      << "slot " << slot << ": its own picture";
}
}

TEST(D3DProgramBuffer, ArmingATapServesTheFramesAlreadyInFlight) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  std::atomic<int> attachStages{0};  // before the buffer: its threads call the hook
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t, Late stage) {
    if (stage == Late::BeforeAttach) ++attachStages;
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  for (int slot = 0; slot < 4; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, true);
  }
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12, 6u) << "the three prepared slots took the LATE path (2 taps each)";
  EXPECT_EQ(attachStages.load(), 3);
  EXPECT_EQ(diagnostics.lateNv12Skipped, 0u);
  EXPECT_EQ(diagnostics.underruns, 0u) << "serving the late taps never costs a Program frame";
}

// Review of #1666: a slot too close to its deadline after staging goes without the
// tap (counted), keeps its picture on Program, and costs no Program frame.
TEST(D3DProgramBuffer, ALateTapTooCloseToItsDeadlineIsSkippedAndCounted) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 0 || stage != Late::BeforeAcquire) return;
    // Real time passes: wake 5 ms before slot 0's deadline. A pass must end 4 ms
    // before publication with at least 4 ms of work left (8 ms in all).
    const auto wake = std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::nanoseconds(D3DProgramBufferTestAccess::deadlineNs(buffer, 0) - 5'000'000)));
    std::this_thread::sleep_until(wake);
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  std::vector<ProgramFrame> frames(4);
  for (int slot = 0; slot < 4; ++slot) {
    ASSERT_TRUE(buffer.take(frames[static_cast<size_t>(slot)], 500));
    ASSERT_EQ(frames[static_cast<size_t>(slot)].frameNumber, slot + 1);
  }
  expectTaps(frames[0], 0, false);
  expectTaps(frames[3], 3, true);
  const auto diagnostics = buffer.diagnostics();
  EXPECT_GE(diagnostics.lateNv12Skipped, 2u) << "slot 0's two taps are counted as skipped";
  EXPECT_EQ(diagnostics.lateNv12 + diagnostics.lateNv12Skipped, 6u) << "every late tap's outcome is counted";
  EXPECT_EQ(diagnostics.underruns, 0u);
}

// Review of #1666: the late pass's key acquire genuinely fails (slot 1's key 0 is
// held). That frame goes without the tap, counted; the others are served and the
// buffer keeps running.
TEST(D3DProgramBuffer, ALateTapWhoseSlotKeyIsBusyIsSkippedAndCounted) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  std::atomic<bool> held{false};  // before the buffer: its threads call the hook
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 1) return;
    if (stage == Late::BeforeAcquire) held = D3DProgramBufferTestAccess::holdPrepareKey(buffer, 1);
    if (stage == Late::Finished && held) D3DProgramBufferTestAccess::releasePrepareKey(buffer, 1);
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  for (int slot = 0; slot < 4; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, slot != 1);
  }
  EXPECT_TRUE(held.load()) << "the rig held slot 1's real key";
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12, 4u);
  EXPECT_EQ(diagnostics.lateNv12Skipped, 2u);
  EXPECT_EQ(diagnostics.underruns, 0u);
  EXPECT_NE(diagnostics.status, "failed");
  // The buffer keeps running, slot 1's key handed back.
  timer.waitUntil(anchor + std::chrono::nanoseconds(4 * 1'000'000'000LL / 60));
  rig.submit(buffer, 4, anchorNs, 200, true, true);
  ProgramFrame fifth; ASSERT_TRUE(buffer.take(fifth, 500));
  EXPECT_EQ(fifth.frameNumber, 5);
  EXPECT_TRUE(fifth.programNv12Shared != nullptr && fifth.programSizeNv12Shared != nullptr);
}

// Review of #1666: delivery never waits for a late tap. Slot 0's late pass is held
// (real time) after its staging until its frame is published; the tap is then
// dropped (counted), never attached to a published frame. Meanwhile the slot stays
// pinned: submits take every other slot and overflow rather than recycle it.
TEST(D3DProgramBuffer, ALateTapLosesToDeliveryAndItsSlotIsNeverRecycledMeanwhile) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  // Before the buffer: its threads call the hook until it is destroyed.
  std::atomic<bool> firstPublished{false};
  std::promise<void> pinnedAfterPublish, recycleChecked;
  auto pinnedFuture = pinnedAfterPublish.get_future();
  auto recycleCheckedFuture = recycleChecked.get_future().share();
  struct ReleaseOnExit { std::promise<void>& p; bool done = false; ~ReleaseOnExit() { if (!done) p.set_value(); } };
  ReleaseOnExit releaseOnExit{recycleChecked};
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, [&](const ProgramFrame& frame) {
    if (frame.frameNumber == 1) firstPublished = true;
  });
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 0 || stage != Late::BeforeAttach) return;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!firstPublished && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    pinnedAfterPublish.set_value();
    recycleCheckedFuture.wait_for(std::chrono::seconds(2));
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  ASSERT_EQ(pinnedFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
  ProgramFrame first; ASSERT_TRUE(buffer.take(first, 500));
  ASSERT_EQ(first.frameNumber, 1);
  expectTaps(first, 0, false);  // published on time, without waiting for the pass
  EXPECT_TRUE(firstPublished.load());
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), 0) << "published, still pinned";
  const auto overflowsBefore = buffer.diagnostics().overflows;
  for (int slot = 4; slot < 10; ++slot) rig.submit(buffer, slot, anchorNs, 200, true, true);
  EXPECT_GT(buffer.diagnostics().overflows, overflowsBefore) << "the pool ran out of unpinned slots";
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), 0) << "the pinned slot was never recycled";
  recycleChecked.set_value(); releaseOnExit.done = true;
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (D3DProgramBufferTestAccess::pinnedProductionSlot(buffer) != -1 && std::chrono::steady_clock::now() < limit)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), -1) << "the pass finished and unpinned";
  EXPECT_GE(buffer.diagnostics().lateNv12Skipped, 2u) << "both dropped taps are counted";
  buffer.stop();
}

// #1612 + review of #1615: the sized tap is made at the RECORDING's size (here the owner's
// 720p recording of a 4K canvas, a 3:1 downscale) and box-filtered. Program is 1-pixel
// black/white columns: a box over each 3-column footprint reads 1/3 or 2/3 grey; the old
// single linear sample landed on one column and read pure black or white (aliasing).
TEST(D3DProgramBuffer, TheSizedTapIsTheRecordingsSizeAndBoxFiltersADownscale) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  {
    std::vector<uint32_t> stripes(3840u * 2160u);
    for (size_t y = 0; y < 2160; ++y)
      for (size_t x = 0; x < 3840; ++x) stripes[y * 3840 + x] = (x % 2) ? 0xFFFFFFFFu : 0xFF000000u;
    rig.context->UpdateSubresource(rig.source.get(), 0, nullptr, stripes.data(), 3840 * 4, 0);
  }
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  std::this_thread::sleep_until(anchor);
  ProgramFrame submitted; submitted.frameNumber = 1; submitted.productionSlot = 0;
  submitted.productionAnchorNs = anchorNs; submitted.width = 3840; submitted.height = 2160;
  buffer.submit(rig.context.get(), rig.source.get(), rig.source.get(), std::move(submitted), true, nullptr, true, 1280, 720);
  rig.context->Flush();
  ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
  ASSERT_TRUE(frame.programSizeNv12Shared != nullptr);
  EXPECT_EQ(frame.programSizeNv12Width, 1280);
  EXPECT_EQ(frame.programSizeNv12Height, 720);
  ASSERT_EQ(frame.programSizeNv12Shared->size(), 1280u * 720u * 3u / 2u);
  const auto& nv12 = *frame.programSizeNv12Shared;
  int lo = 255, hi = 0;
  for (size_t x = 8; x < 1272; ++x) {
    const int y = nv12[360u * 1280u + x];
    lo = (std::min)(lo, y); hi = (std::max)(hi, y);
  }
  // Box: 16 + 219/3 = 89 and 16 + 2*219/3 = 162. Aliased: 16 and 235.
  EXPECT_TRUE(lo >= 70) << "darkest luma " << lo << ": a pixel saw one black column (aliased downscale)";
  EXPECT_TRUE(hi <= 185) << "brightest luma " << hi << ": a pixel saw one white column (aliased downscale)";
}

TEST(D3DProgramBuffer, SustainsProgramSizeNv12AtFourKSixtyHertz) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  std::vector<int64_t> identities;
  size_t sized = 0;
  for (int slot = 0; slot < 180; ++slot) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(static_cast<int64_t>(slot) * 1'000'000'000 / 60));
    rig.submit(buffer, slot, anchorNs, 64, true);
    ProgramFrame delivered;
    while (buffer.take(delivered, 0)) { identities.push_back(delivered.frameNumber); sized += delivered.programSizeNv12Shared != nullptr; }
  }
  ProgramFrame tail;
  while (identities.size() < 180 && buffer.take(tail, 100)) { identities.push_back(tail.frameNumber); sized += tail.programSizeNv12Shared != nullptr; }
  const auto diagnostics = buffer.diagnostics();
  std::cerr << "4K program-size Nv12 produced=" << diagnostics.produced << " delivered=" << diagnostics.delivered
            << " underruns=" << diagnostics.underruns << " overflows=" << diagnostics.overflows << " sized=" << sized << '\n';
  EXPECT_EQ(identities.size(), 180u);
  for (size_t i = 0; i < identities.size(); ++i) EXPECT_EQ(identities[i], static_cast<int64_t>(i + 1));
  EXPECT_EQ(sized, 180u);
  EXPECT_EQ(diagnostics.underruns, 0u);
  EXPECT_EQ(diagnostics.overflows, 0u);
}

TEST(D3DProgramBuffer, LateReadyHeadDoesNotStealTheFollowingDeadline) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      device.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, source.put())));
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(device->CreateRenderTargetView(source.get(), nullptr, target.put())));
  D3DProgramBuffer buffer(device.get(), 64, 64, 2, 1, {});
  ASSERT_TRUE(buffer.valid());
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  // The first real GPU preparation completes just AFTER its deadline, but
  // well BEFORE the next. Its loss must remain visible without losing slot 1.
  D3DProgramBufferTestAccess::beforePrepare(buffer, [anchor](int64_t slot) {
    if (slot == 0) std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(2 * 1000000000LL / 60 + 2000000));
  });
  for (int slot = 0; slot < 3; ++slot) {
    std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(slot * 1000000000LL / 60));
    const float gray = static_cast<float>(40 + slot * 60) / 255.f;
    const float color[] = {gray, gray, gray, 1.f};
    context->ClearRenderTargetView(target.get(), color);
    ProgramFrame frame; frame.width = frame.height = 64; frame.frameNumber = 100 + slot;
    frame.productionSlot = slot; frame.productionAnchorNs = anchorNs;
    frame.producedAt100ns = (anchorNs + slot * 1000000000LL / 60) / 100;
    buffer.submit(context.get(), source.get(), source.get(), frame, true); context->Flush();
  }
  ProgramFrame first, second;
  ASSERT_TRUE(buffer.take(first, 200));
  ASSERT_TRUE(buffer.take(second, 200));
  EXPECT_EQ(first.frameNumber, 101); EXPECT_EQ(second.frameNumber, 102);
  ASSERT_TRUE(first.programNv12Shared != nullptr);
  ASSERT_TRUE(second.programNv12Shared != nullptr);
  // Snapshot pixels must retain the actual independently delivered identities.
  const int firstY = static_cast<int>(std::lround(16.0 + 220.0 * 100 / 256.0));
  const int secondY = static_cast<int>(std::lround(16.0 + 220.0 * 160 / 256.0));
  EXPECT_TRUE(std::abs(static_cast<int>(first.programNv12Shared->front()) - firstY) <= 2);
  EXPECT_TRUE(std::abs(static_cast<int>(second.programNv12Shared->front()) - secondY) <= 2);
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.underruns, 1u); EXPECT_EQ(diagnostics.overflows, 1u);
}

TEST(D3DProgramBuffer, FailedProducerKeepsEmptyOutputReadsPaced) {
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
      device.put(), nullptr, context.put())));
  D3DProgramBuffer buffer(device.get(), 64, 64, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::fail(buffer);
  EXPECT_EQ(buffer.diagnostics().status, "failed");
  ProgramFrame frame;
  const auto started = std::chrono::steady_clock::now();
  for (int i = 0; i < 4; ++i) EXPECT_FALSE(buffer.take(frame, 20));
  const auto elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_GE(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 60);
  EXPECT_FALSE(buffer.take(frame, 0));
}

TEST(D3DProgramBuffer, StartupAllocationRetriesAndResumesGraphicsPreparation) {
  using namespace corevideo::modules;
  using Clock = std::chrono::steady_clock;
  ProgramBufferTimerResolution timer;
  auto compositor = createD3D11Compositor(true);
  ASSERT_TRUE(compositor != nullptr);
  if (!compositor) return;
  struct InitializationFault {
    static std::atomic<int>& attempts() {
      static std::atomic<int> value{0};
      return value;
    }
    static std::array<Clock::time_point, 3>& allocationTimes() {
      static std::array<Clock::time_point, 3> value{};
      return value;
    }
    static long failTwice(int slot) {
      if (slot != 2) return S_OK;
      const int attempt = attempts()++;
      if (attempt < 3) allocationTimes()[attempt] = Clock::now();
      return attempt < 2 ? E_OUTOFMEMORY : S_OK;
    }
    InitializationFault() {
      attempts() = 0;
      corevideo::compositor::setProgramBufferTextureFaultForTest(failTwice);
    }
    ~InitializationFault() { corevideo::compositor::setProgramBufferTextureFaultForTest(nullptr); }
  } fault;

  compositor->configureProgramBuffer(3);
  compositor->prepareProgramBuffer(320, 180);
  const auto anchor = Clock::now();
  EXPECT_EQ(compositor->programBufferDiagnostics().status, "failed");
  CompositorRenderPlan plan;
  plan.width = 320; plan.height = 180; plan.fps = 60; plan.skipCpuReadback = true;
  CompositorRenderPlanLayer candidate;
  candidate.layerId = "graphics:recovery";
  candidate.graphicsInstanceId = "recovery";
  candidate.graphicsRevision = 1;
  candidate.rect = {0.1, 0.7, 0.8, 0.2};
  candidate.overlay = overlayContract::legacyLowerThird("RECOVERY", "Program buffer");
  plan.graphicsPreparations.push_back(std::move(candidate));

  bool graphicsPreparing = false;
  bool graphicsReady = false;
  for (int slot = 0; slot < 300; ++slot) {
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    compositor->setProgramProductionTiming(slot,
        std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count());
    const auto frame = compositor->render(plan, {});
    const auto attempts = fault.attempts().load();
    const auto state = compositor->programBufferDiagnostics();
    if (attempts < 3) {
      EXPECT_EQ(state.status, "failed");
      EXPECT_EQ(state.initializationFailure, ProgramBufferInitializationFailure::OutOfMemory);
      EXPECT_TRUE(frame.graphicsFacts.empty());
    }
    for (const auto& fact : frame.graphicsFacts) {
      if (fact.instanceId != "recovery") continue;
      graphicsPreparing = graphicsPreparing || fact.state == "preparing";
      graphicsReady = graphicsReady || fact.state == "ready";
    }
    if (graphicsReady && state.delivered > 0) break;
  }
  EXPECT_EQ(fault.attempts().load(), 3);
  const auto& times = fault.allocationTimes();
  EXPECT_GE(times[1] - times[0], std::chrono::seconds(2));
  EXPECT_GE(times[2] - times[1], std::chrono::seconds(2));
  EXPECT_TRUE(graphicsPreparing);
  EXPECT_TRUE(graphicsReady);
  const auto recovered = compositor->programBufferDiagnostics();
  EXPECT_EQ(recovered.initializationFailure, ProgramBufferInitializationFailure::None);
  EXPECT_GT(recovered.delivered, 0u);

  // Teardown while a failed allocation is waiting must clear the active fault.
  fault.attempts() = 0;
  compositor->prepareProgramBuffer(640, 360);
  EXPECT_EQ(compositor->programBufferDiagnostics().initializationFailure, ProgramBufferInitializationFailure::OutOfMemory);
  compositor->stopProgramDelivery();
  EXPECT_EQ(compositor->programBufferDiagnostics().initializationFailure, ProgramBufferInitializationFailure::None);
}

TEST(D3DProgramBuffer, StartupPreparationAllocatesWithoutStartingDeliveryClock) {
  ProgramBufferTimerResolution timer;
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  compositor->configureProgramBuffer(3);
  compositor->prepareProgramBuffer(1920, 1080);
  const auto prepared = compositor->programBufferDiagnostics();
  EXPECT_TRUE(prepared.generation > 0);
  EXPECT_EQ(prepared.status, "priming");
  EXPECT_EQ(prepared.produced, 0u);
  EXPECT_EQ(prepared.delivered, 0u);
  // Startup can wait indefinitely for the worker: allocation cannot start a
  // hidden cadence or charge idle startup time as missed Program frames.
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  EXPECT_EQ(compositor->programBufferDiagnostics().underruns, 0u);
  corevideo::modules::ProgramFrame frame;
  EXPECT_FALSE(compositor->takeDeliveredProgramFrame(frame, 0));
  corevideo::modules::CompositorRenderPlan plan;
  plan.width = 1920; plan.height = 1080; plan.skipCpuReadback = true;
  (void)compositor->render(plan, {});
  EXPECT_EQ(compositor->programBufferDiagnostics().generation, prepared.generation);
  ASSERT_TRUE(compositor->takeDeliveredProgramFrame(frame, 1500));
  EXPECT_EQ(frame.width, 1920);
  EXPECT_EQ(frame.height, 1080);
}

TEST(D3DProgramBuffer, RetainsTaggedNv12AndDeliversWithoutFurtherRendering) {
  ProgramBufferTimerResolution timer;
  for (const int depth : {2, 3}) {
    auto compositor = corevideo::modules::createD3D11Compositor();
    ASSERT_TRUE(compositor != nullptr);
    compositor->configureProgramBuffer(depth);
    EXPECT_EQ(compositor->programBufferFrames(), depth);
    corevideo::modules::CompositorRenderPlan plan;
    plan.sceneId = "buffer-test"; plan.renderPlanId = "buffer-test:1";
    plan.width = 1920; plan.height = 1080; plan.fps = 60;
    plan.skipCpuReadback = true; plan.fullProgramReadback = true;
    corevideo::modules::CompositorRenderPlanLayer layer;
    layer.layerId = "route:test"; layer.kind = "participant-video";
    layer.participantId = "test"; layer.sourceId = "zoom:test"; layer.rect = {0, 0, 1, 1};
    plan.layers.push_back(layer);
    // Every producer frame carries a distinct, uniform grayscale BGRA value.
    // The NV12 luma below must match that frame's number, not a later tap cache.
    const auto grayForFrame = [](int64_t number) { return static_cast<uint8_t>(20 + number * 12); };
    const auto sourceFrame = [&](int64_t number) {
      corevideo::modules::VideoFrame source;
      source.participantId = "test";
      source.width = source.pixelWidth = 64; source.height = source.pixelHeight = 64;
      source.pixelStride = 64 * 4; source.frameId = number; source.timestampMs = number * 17;
      auto pixels = std::make_shared<std::vector<uint8_t>>(64u * 64u * 4u);
      const auto gray = grayForFrame(number);
      for (size_t i = 0; i < pixels->size(); i += 4) {
        (*pixels)[i] = (*pixels)[i + 1] = (*pixels)[i + 2] = gray; (*pixels)[i + 3] = 255;
      }
      source.pixels = std::move(pixels);
      return source;
    };
    std::vector<corevideo::modules::ProgramFrame> delivered;
    (void)compositor->render(plan, {sourceFrame(1)}); // Allocate/compile before cadence sampling.
    const auto anchor = std::chrono::steady_clock::now();
    for (int i = 1; i < 14; ++i) {
      std::this_thread::sleep_until(anchor + std::chrono::nanoseconds(i * 1000000000LL / 60));
      (void)compositor->render(plan, {sourceFrame(i + 1)});
      corevideo::modules::ProgramFrame frame;
      while (compositor->takeDeliveredProgramFrame(frame, 0)) delivered.push_back(std::move(frame));
    }
    // Stop producing: retained FIFO packets must still drain on their own
    // scheduled deadlines. This would fail a render-tick delay masquerading
    // as an independent delivery queue.
    corevideo::modules::ProgramFrame tail;
    ASSERT_TRUE(compositor->takeDeliveredProgramFrame(tail, 200));
    delivered.push_back(std::move(tail));
    ASSERT_TRUE(delivered.size() >= 4u);
    int64_t sequence = 0, frameNumber = 0, pts = 0;
    for (const auto& frame : delivered) {
      EXPECT_TRUE(frame.deliverySequence > sequence);
      EXPECT_TRUE(frame.frameNumber > frameNumber);
      EXPECT_TRUE(frame.timelineTimestamp100ns > pts);
      ASSERT_TRUE(frame.programNv12Shared != nullptr);
      EXPECT_EQ(frame.programNv12Shared->size(), 1920u * 1080u * 3u / 2u);
      EXPECT_EQ(frame.programNv12Width, 1920);
      EXPECT_EQ(frame.programNv12Height, 1080);
      const int expectedY = static_cast<int>(std::lround(16.0 + 220.0 * grayForFrame(frame.frameNumber) / 256.0));
      for (const size_t offset : {size_t{540 * 1920 + 960}, size_t{270 * 1920 + 480}, size_t{810 * 1920 + 1440}}) {
        const int actualY = (*frame.programNv12Shared)[offset];
        EXPECT_TRUE(std::abs(actualY - expectedY) <= 2)
            << "frame=" << frame.frameNumber << " expected Y=" << expectedY << " actual Y=" << actualY;
      }
      ASSERT_TRUE(frame.renderPlanEvidence != nullptr);
      EXPECT_EQ(frame.renderPlanEvidence->sceneId, "buffer-test");
      EXPECT_EQ(frame.renderPlanEvidence->layers.front().sourceId, "zoom:test");
      EXPECT_TRUE(frame.gpuOwner != nullptr);
      sequence = frame.deliverySequence; frameNumber = frame.frameNumber; pts = frame.timelineTimestamp100ns;
    }
    EXPECT_TRUE(delivered.front().programNv12Shared != delivered.back().programNv12Shared);
    auto retained = delivered.front().programNv12Shared;
    auto retainedGpu = delivered.front().gpuOwner;
    const auto retainedByte = retained->front();
    const auto previousGeneration = compositor->programBufferDiagnostics().generation;
    // A new resolution creates a fresh GPU resource generation mid-timeline.
    // Its first global production slot is 120, not zero; historical deadlines
    // must not become 120 fictitious underruns in this new queue.
    plan.width = 1280; plan.height = 720; plan.sceneId = "buffer-resized";
    const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t globalAnchor = nowNs + 1000000000LL - 2000000000LL;
    // #1612: the new size is built off the render thread; Program keeps composing at
    // the serving size until it is ready, then switches. Render until the switch and
    // two more ticks (the new buffer's first reservation composes on the next one).
    int64_t slot = 120;
    int64_t afterSwitch = -1;
    for (; slot < 300 && (afterSwitch < 0 || slot < afterSwitch + 3); ++slot) {
      compositor->setProgramProductionTiming(slot, globalAnchor);
      (void)compositor->render(plan, {sourceFrame(slot - 105)});
      if (afterSwitch < 0 && compositor->programBufferDiagnostics().liveResizes > 0) afterSwitch = slot;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(afterSwitch >= 120) << "the live resize never switched";
    EXPECT_EQ(compositor->programBufferDiagnostics().underruns, 0u);
    EXPECT_TRUE(compositor->programBufferDiagnostics().generation > previousGeneration);
    corevideo::modules::ProgramFrame resized;
    bool gotResized = false;
    for (int i = 0; i < 400 && !gotResized; ++i) {
      if (!compositor->takeDeliveredProgramFrame(resized, 50)) continue;
      gotResized = resized.width == 1280;
    }
    ASSERT_TRUE(gotResized);
    EXPECT_EQ(resized.width, 1280);
    EXPECT_EQ(resized.height, 720);
    EXPECT_TRUE(resized.productionSlot >= 120);
    EXPECT_EQ(resized.renderPlanEvidence->sceneId, "buffer-resized");
    EXPECT_TRUE(resized.gpuOwner != retainedGpu);
    EXPECT_EQ(retained->front(), retainedByte);
    compositor.reset(); // All owned packets remain valid after worker/device teardown.
    EXPECT_EQ(retained->front(), retainedByte);
  }
}
// #1612 (review of #1615): a live canvas change 1080p -> 4K -> 1080p while the outputs
// take frames on the Program clock. The new size is built off the render thread and
// the retired buffer is drained first, so the outputs see every Program frame, in
// order, with no gap at either switch, and every frame carries the 1080p tap.
TEST(D3DProgramBuffer, ALiveCanvasChangeDeliversEveryFrameInOrder) {
  ProgramBufferTimerResolution timer;
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  compositor->configureProgramBuffer(3);
  compositor->prepareProgramBuffer(1920, 1080);
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "live-resize"; plan.renderPlanId = "live-resize:1";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  std::vector<corevideo::modules::ProgramFrame> delivered;
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  for (int64_t slot = 0; slot < 240; ++slot) {
    if (slot == 60) { plan.width = 3840; plan.height = 2160; }
    if (slot == 150) { plan.width = 1920; plan.height = 1080; }
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    compositor->setProgramProductionTiming(slot, anchorNs);
    (void)compositor->render(plan, {});
    corevideo::modules::ProgramFrame frame;
    while (compositor->takeDeliveredProgramFrame(frame, 0)) delivered.push_back(std::move(frame));
    if (slot % 15 == 14) {
      const auto d = compositor->programBufferDiagnostics();
      std::fprintf(stderr, "[live-resize-test] slot=%lld gen=%llu underruns=%llu produced=%llu delivered=%llu taken=%zu\n",
          static_cast<long long>(slot), static_cast<unsigned long long>(d.generation), static_cast<unsigned long long>(d.underruns),
          static_cast<unsigned long long>(d.produced), static_cast<unsigned long long>(d.delivered), delivered.size());
    }
  }
  // Read before the tail: once production stops, later slots are only held repeats.
  const auto diagnostics = compositor->programBufferDiagnostics();
  drainDeliveredBefore(*compositor, delivered, 240);
  ASSERT_TRUE(delivered.size() > 200u) << delivered.size();
  int gaps = 0, wide = 0, backToHd = 0, missingTap = 0;
  for (size_t i = 1; i < delivered.size(); ++i) {
    if (delivered[i].productionSlot != delivered[i - 1].productionSlot + 1) ++gaps;
    if (!delivered[i].programNv12Shared || delivered[i].programNv12Width != 1920) ++missingTap;
    if (delivered[i].width == 3840) ++wide;
    if (wide > 0 && delivered[i].width == 1920) ++backToHd;
  }
  std::fprintf(stderr, "[live-resize-test] delivered=%zu gaps=%d 4k=%d liveResizes=%llu retiringTaken=%llu underruns=%llu\n",
      delivered.size(), gaps, wide, static_cast<unsigned long long>(diagnostics.liveResizes),
      static_cast<unsigned long long>(diagnostics.retiringFramesTaken), static_cast<unsigned long long>(diagnostics.underruns));
  EXPECT_EQ(diagnostics.liveResizes, 2u);
  EXPECT_EQ(diagnostics.underruns, 0u) << "the new buffer missed a delivery deadline";
  EXPECT_EQ(gaps, 0) << "a Program slot was lost at a live canvas change";
  EXPECT_EQ(missingTap, 0);
  EXPECT_TRUE(wide > 30);
  EXPECT_TRUE(backToHd > 30);
}

// #1640: above 1080p the Program buffer runs at least 3 frames, whatever the setting.
// With the setting at 2: 1080p runs 2, a live change to 4K rebuilds the buffer at 3
// (off the render thread, #1612), and back to 1080p runs 2 again. Every Program slot
// still reaches the outputs, in order, across both depth changes.
TEST(D3DProgramBuffer, TheDepthFollowsTheCanvasAcrossALiveChange) {
  ProgramBufferTimerResolution timer;
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  compositor->configureProgramBuffer(2);
  compositor->prepareProgramBuffer(1920, 1080);
  EXPECT_EQ(compositor->programBufferFrames(), 2);
  EXPECT_EQ(compositor->programBufferDiagnostics().requestedFrames, 2);
  EXPECT_EQ(compositor->programBufferDiagnostics().effectiveFrames, 2);
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "depth-follows"; plan.renderPlanId = "depth-follows:1";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  std::vector<corevideo::modules::ProgramFrame> delivered;
  int effectiveHd = 0, effective4k = 0, effectiveBack = 0;
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  // #1674: one forced miss in each of the three buffers' lives (the producer
  // skips that slot), so held repeats are counted across both live resizes.
  const std::set<int64_t> skipped{30, 110, 200};
  for (int64_t slot = 0; slot < 240; ++slot) {
    if (slot == 60) { plan.width = 3840; plan.height = 2160; }
    if (slot == 150) { plan.width = 1920; plan.height = 1080; }
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    if (!skipped.count(slot)) {
      compositor->setProgramProductionTiming(slot, anchorNs);
      (void)compositor->render(plan, {});
    }
    corevideo::modules::ProgramFrame frame;
    while (compositor->takeDeliveredProgramFrame(frame, 0)) delivered.push_back(std::move(frame));
    if (slot == 55) effectiveHd = compositor->programBufferDiagnostics().effectiveFrames;
    if (slot == 145) effective4k = compositor->programBufferDiagnostics().effectiveFrames;
    if (slot == 235) effectiveBack = compositor->programBufferDiagnostics().effectiveFrames;
  }
  // Production stopped at slot 240: drain everything, through the
  // kProgramHeldExpiryTicks repeats that follow, until nothing more arrives.
  drainUntilQuiet(*compositor, delivered);
  const auto diagnostics = compositor->programBufferDiagnostics();
  std::vector<corevideo::modules::ProgramFrame> rendered;
  for (auto& frame : delivered) if (frame.productionSlot < 240) rendered.push_back(frame);
  const auto trailing = delivered.size() - rendered.size();
  int heldAll = 0;
  for (const auto& frame : delivered) heldAll += frame.programBufferHeld;
  int consecutiveAtStop = 0;
  for (auto it = rendered.rbegin(); it != rendered.rend() && it->programBufferHeld; ++it) ++consecutiveAtStop;
  delivered = std::move(rendered);
  int gaps = 0, wide = 0, held = 0;
  for (size_t i = 1; i < delivered.size(); ++i) {
    if (delivered[i].productionSlot != delivered[i - 1].productionSlot + 1) ++gaps;
    if (delivered[i].width == 3840) ++wide;
  }
  for (const auto& frame : delivered) held += frame.programBufferHeld;
  std::fprintf(stderr, "[depth-follows-test] effective 1080p=%d 4k=%d back=%d delivered=%zu gaps=%d 4k=%d liveResizes=%llu underruns=%llu\n",
      effectiveHd, effective4k, effectiveBack, delivered.size(), gaps, wide,
      static_cast<unsigned long long>(diagnostics.liveResizes), static_cast<unsigned long long>(diagnostics.underruns));
  EXPECT_EQ(effectiveHd, 2);
  EXPECT_EQ(effective4k, 3);
  EXPECT_EQ(effectiveBack, 2);
  EXPECT_EQ(diagnostics.requestedFrames, 2);  // the setting never changes
  EXPECT_EQ(diagnostics.liveResizes, 2u);
  // #1674: a slot whose picture is late at a depth change (the replacement
  // buffer's build can stall the GPU for tens of ms under load) is delivered as
  // a counted held repeat, never a hole: every slot reaches the outputs.
  EXPECT_EQ(gaps, 0) << "a Program slot reached no output at a depth change";
  // Exact: every repeat delivered was counted, across the three buffers.
  EXPECT_EQ(static_cast<uint64_t>(heldAll), diagnostics.heldDeliveries) << "every held repeat is counted";
  for (const auto& frame : delivered)
    if (skipped.count(frame.productionSlot)) EXPECT_TRUE(frame.programBufferHeld) << "slot " << frame.productionSlot;
  EXPECT_GE(held, static_cast<int>(skipped.size()));
  // A stopped producer is held for the cap, then the slots go undelivered.
  EXPECT_EQ(trailing, static_cast<size_t>(corevideo::modules::kProgramHeldExpiryTicks - consecutiveAtStop));
  EXPECT_TRUE(wide > 30);
}

// #1685: a second live canvas change before the outputs drained the buffer
// the first one replaced (the outputs pause across both switches). Both
// replaced buffers drain in order: the first picture after the pause is still
// the original buffer's, never the first replacement's (which would mean the
// original buffer's last frames were let go).
TEST(D3DProgramBuffer, ADoubleLiveChangeBeforeTheFirstDrainsKeepsBothInOrder) {
  ProgramBufferTimerResolution timer;
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  compositor->configureProgramBuffer(2);
  compositor->prepareProgramBuffer(1920, 1080);
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "double-change"; plan.renderPlanId = "double-change:1";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  std::mutex deliveredMutex;
  std::vector<corevideo::modules::ProgramFrame> delivered;
  std::atomic<bool> producing{true}, draining{true};
  std::thread outputs([&] {
    corevideo::modules::ProgramFrame frame;
    while (producing.load()) {
      if (!draining.load()) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
      if (compositor->takeDeliveredProgramFrame(frame, 5)) {
        std::lock_guard<std::mutex> lock(deliveredMutex);
        delivered.push_back(std::move(frame));
      }
    }
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  int phase = 0;
  size_t resumedAt = 0;
  constexpr int64_t kSlots = 200;
  for (int64_t slot = 0; slot < kSlots; ++slot) {
    if (slot == 40) { draining.store(false); plan.width = 3840; plan.height = 2160; }
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    compositor->setProgramProductionTiming(slot, anchorNs);
    (void)compositor->render(plan, {});
    const auto resizes = compositor->programBufferDiagnostics().liveResizes;
    if (phase == 0 && slot >= 40 && resizes >= 1) { plan.width = 1920; plan.height = 1080; phase = 1; }
    if (phase == 1 && resizes >= 2) {
      { std::lock_guard<std::mutex> lock(deliveredMutex); resumedAt = delivered.size(); }
      draining.store(true);
      phase = 2;
    }
  }
  timer.waitUntil(anchor + std::chrono::nanoseconds((kSlots + 8) * 1'000'000'000LL / 60));
  producing.store(false);
  outputs.join();
  ASSERT_EQ(phase, 2) << "both live changes were adopted";
  EXPECT_EQ(compositor->programBufferDiagnostics().liveResizes, 2u);
  ASSERT_LT(resumedAt, delivered.size());
  int64_t first4k = -1;
  for (const auto& frame : delivered)
    if (frame.width == 3840 && (first4k < 0 || frame.productionSlot < first4k)) first4k = frame.productionSlot;
  ASSERT_GE(first4k, 0) << "the 4K buffer delivered";
  const auto& resumed = delivered[resumedAt];
  EXPECT_EQ(resumed.width, 1920) << "the original buffer still drains first after the second change";
  EXPECT_LT(resumed.productionSlot, first4k);
  for (size_t i = 1; i < delivered.size(); ++i)
    EXPECT_GT(delivered[i].productionSlot, delivered[i - 1].productionSlot) << "slot order at " << i;
  // The B -> C hop (the last 4K picture to the next one): no slot lost, none doubled.
  size_t lastWide = delivered.size();
  for (size_t i = 0; i < delivered.size(); ++i) if (delivered[i].width == 3840) lastWide = i;
  ASSERT_LT(lastWide + 1, delivered.size()) << "C delivered after B";
  EXPECT_EQ(delivered[lastWide + 1].productionSlot, delivered[lastWide].productionSlot + 1)
      << "the slot after B's last picture is C's first";
}

// #1686 review: a double live change with a render stall at each adoption (QA
// hook), the second requested as soon as the first is adopted, so the first
// replacement retires while still at its seam. The outputs drain on their own
// thread throughout: every Program slot reaches them once, in order.
TEST(D3DProgramBuffer, ADoubleLiveChangeWithAStallLosesNoSlot) {
  _putenv_s("COREVIDEO_QA_SWITCH_STALL_MS", "60");
  auto compositor = corevideo::modules::createD3D11Compositor();
  _putenv_s("COREVIDEO_QA_SWITCH_STALL_MS", "");
  ASSERT_TRUE(compositor != nullptr);
  ProgramBufferTimerResolution timer;
  compositor->configureProgramBuffer(2);
  compositor->prepareProgramBuffer(1920, 1080);
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "double-stall"; plan.renderPlanId = "double-stall:1";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  std::mutex deliveredMutex;
  std::vector<corevideo::modules::ProgramFrame> delivered;
  std::atomic<bool> producing{true};
  std::thread outputs([&] {
    corevideo::modules::ProgramFrame frame;
    while (producing.load())
      if (compositor->takeDeliveredProgramFrame(frame, 5)) {
        std::lock_guard<std::mutex> lock(deliveredMutex);
        delivered.push_back(std::move(frame));
      }
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  int phase = 0;
  constexpr int64_t kSlots = 200;
  for (int64_t slot = 0; slot < kSlots; ++slot) {
    if (slot == 40) { plan.width = 3840; plan.height = 2160; }
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    compositor->setProgramProductionTiming(slot, anchorNs);
    (void)compositor->render(plan, {});
    if (phase == 0 && slot >= 40 && compositor->programBufferDiagnostics().liveResizes >= 1) {
      plan.width = 1920; plan.height = 1080; phase = 1;
    }
  }
  timer.waitUntil(anchor + std::chrono::nanoseconds((kSlots + 8) * 1'000'000'000LL / 60));
  producing.store(false);
  outputs.join();
  const auto diagnostics = compositor->programBufferDiagnostics();
  EXPECT_EQ(diagnostics.liveResizes, 2u);
  std::vector<corevideo::modules::ProgramFrame> played;
  for (auto& frame : delivered) if (frame.productionSlot < kSlots) played.push_back(std::move(frame));
  ASSERT_FALSE(played.empty());
  int gaps = 0, held = 0;
  for (size_t i = 1; i < played.size(); ++i)
    if (played[i].productionSlot != played[i - 1].productionSlot + 1) {
      ++gaps;
      std::fprintf(stderr, "[double-stall-test] hole after slot %lld (next %lld)\n",
          static_cast<long long>(played[i - 1].productionSlot), static_cast<long long>(played[i].productionSlot));
    }
  for (const auto& frame : played) held += frame.programBufferHeld;
  EXPECT_EQ(gaps, 0) << "a Program slot was lost or doubled across a stalled double live change";
  EXPECT_GT(held, 0) << "the stalls forced counted repeats";
}

// #1674 (forced-stall drill): the render thread stalls at a live canvas
// change while the outputs keep draining on their own thread, so the replaced
// buffer drains and is released before the replacement's first frame. The
// replacement's misses must still repeat the last picture: no slot is a hole.
TEST(D3DProgramBuffer, AStallAtALiveChangeRepeatsTheReleasedBuffersPicture) {
  _putenv_s("COREVIDEO_QA_SWITCH_STALL_MS", "60");
  auto compositor = corevideo::modules::createD3D11Compositor();
  _putenv_s("COREVIDEO_QA_SWITCH_STALL_MS", "");
  ASSERT_TRUE(compositor != nullptr);
  ProgramBufferTimerResolution timer;
  compositor->configureProgramBuffer(2);
  compositor->prepareProgramBuffer(1920, 1080);
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "stall-at-switch"; plan.renderPlanId = "stall-at-switch:1";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  std::vector<corevideo::modules::ProgramFrame> delivered;
  std::atomic<bool> producing{true};
  std::thread outputs([&] {  // the outputs' own drain, as in production
    corevideo::modules::ProgramFrame frame;
    while (producing.load()) if (compositor->takeDeliveredProgramFrame(frame, 5)) delivered.push_back(std::move(frame));
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  constexpr int64_t kSlots = 180;
  for (int64_t slot = 0; slot < kSlots; ++slot) {
    if (slot == 40) { plan.width = 3840; plan.height = 2160; }
    if (slot == 110) { plan.width = 1920; plan.height = 1080; }
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    compositor->setProgramProductionTiming(slot, anchorNs);
    (void)compositor->render(plan, {});
  }
  // Let the last rendered slots deliver, then stop the outputs.
  timer.waitUntil(anchor + std::chrono::nanoseconds((kSlots + 6) * 1'000'000'000LL / 60));
  producing.store(false);
  outputs.join();
  const auto diagnostics = compositor->programBufferDiagnostics();
  std::vector<corevideo::modules::ProgramFrame> rendered;
  for (auto& frame : delivered) if (frame.productionSlot < kSlots) rendered.push_back(frame);
  int gaps = 0, held = 0;
  for (size_t i = 1; i < rendered.size(); ++i)
    if (rendered[i].productionSlot != rendered[i - 1].productionSlot + 1) {
      ++gaps;
      std::fprintf(stderr, "[stall-switch-test] hole after slot %lld (next %lld)\n",
          static_cast<long long>(rendered[i - 1].productionSlot), static_cast<long long>(rendered[i].productionSlot));
    }
  for (const auto& frame : rendered) held += frame.programBufferHeld;
  std::fprintf(stderr, "[stall-switch-test] delivered=%zu gaps=%d held=%d heldDeliveries=%llu underruns=%llu liveResizes=%llu\n",
      rendered.size(), gaps, held, static_cast<unsigned long long>(diagnostics.heldDeliveries),
      static_cast<unsigned long long>(diagnostics.underruns), static_cast<unsigned long long>(diagnostics.liveResizes));
  EXPECT_EQ(diagnostics.liveResizes, 2u);
  EXPECT_GT(diagnostics.underruns, 0u) << "the stall forced misses";
  EXPECT_GT(held, 0) << "the forced misses were repeated";
  EXPECT_EQ(gaps, 0) << "a Program slot reached no output at a stalled live change";
  for (const auto& frame : rendered)
    if (frame.programBufferHeld) EXPECT_GE(frame.heldFromSlot, 0) << "slot " << frame.productionSlot;
}

// #1674: a slot with no ready picture at its deadline (here: the producer
// skips rendering it) is delivered as an explicit repeat of the last picture,
// flagged and counted, on the same frame grid as every other slot.
TEST(D3DProgramBuffer, AMissedSlotIsDeliveredAsACountedHeldRepeat) {
  ProgramBufferTimerResolution timer;
  auto compositor = corevideo::modules::createD3D11Compositor();
  ASSERT_TRUE(compositor != nullptr);
  compositor->configureProgramBuffer(2);
  compositor->prepareProgramBuffer(1920, 1080);
  corevideo::modules::CompositorRenderPlan plan;
  plan.sceneId = "held-repeat"; plan.renderPlanId = "held-repeat:1";
  plan.width = 1920; plan.height = 1080; plan.fps = 60;
  plan.skipCpuReadback = true; plan.fullProgramReadback = true;
  std::vector<corevideo::modules::ProgramFrame> delivered;
  const std::set<int64_t> skipped{30, 41, 42};
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  for (int64_t slot = 0; slot < 90; ++slot) {
    timer.waitUntil(anchor + std::chrono::nanoseconds(slot * 1'000'000'000LL / 60));
    if (!skipped.count(slot)) {
      compositor->setProgramProductionTiming(slot, anchorNs);
      (void)compositor->render(plan, {});
    }
    corevideo::modules::ProgramFrame frame;
    while (compositor->takeDeliveredProgramFrame(frame, 0)) delivered.push_back(std::move(frame));
  }
  drainUntilQuiet(*compositor, delivered);
  const auto diagnostics = compositor->programBufferDiagnostics();
  int heldAll = 0;
  for (const auto& frame : delivered) heldAll += frame.programBufferHeld;
  std::vector<corevideo::modules::ProgramFrame> rendered;
  for (auto& frame : delivered) if (frame.productionSlot < 90) rendered.push_back(frame);
  const auto trailing = delivered.size() - rendered.size();
  int consecutiveAtStop = 0;
  for (auto it = rendered.rbegin(); it != rendered.rend() && it->programBufferHeld; ++it) ++consecutiveAtStop;
  delivered = std::move(rendered);
  std::map<int64_t, const corevideo::modules::ProgramFrame*> bySlot;
  int held = 0;
  for (size_t i = 0; i < delivered.size(); ++i) {
    bySlot[delivered[i].productionSlot] = &delivered[i];
    held += delivered[i].programBufferHeld;
    if (i) EXPECT_EQ(delivered[i].productionSlot, delivered[i - 1].productionSlot + 1) << "hole after slot "
        << delivered[i - 1].productionSlot;
    if (i) EXPECT_EQ(delivered[i].deliverySequence, delivered[i - 1].deliverySequence + 1);
  }
  for (const auto slot : skipped) {
    ASSERT_TRUE(bySlot.count(slot)) << "slot " << slot << " reached no output";
    const auto& frame = *bySlot[slot];
    EXPECT_TRUE(frame.programBufferHeld) << "slot " << slot;
    EXPECT_EQ(frame.heldFromSlot, slot == 30 ? 29 : 40) << "slot " << slot;
    ASSERT_TRUE(bySlot.count(frame.heldFromSlot));
    EXPECT_EQ(frame.programNv12Shared, bySlot[frame.heldFromSlot]->programNv12Shared)
        << "the repeat carries the same picture";
  }
  EXPECT_GE(held, 3);
  EXPECT_EQ(static_cast<uint64_t>(heldAll), diagnostics.heldDeliveries) << "every held repeat delivered is counted";
  EXPECT_EQ(trailing, static_cast<size_t>(corevideo::modules::kProgramHeldExpiryTicks - consecutiveAtStop))
      << "a stopped producer is held for exactly the cap";
}

// A 4K canvas set to 2 frames starts at 3; a 4K canvas set to 3 stays 3.
TEST(D3DProgramBuffer, AFourKCanvasStartsAtThreeFrames) {
  for (const int setting : {2, 3}) {
    auto compositor = corevideo::modules::createD3D11Compositor();
    ASSERT_TRUE(compositor != nullptr);
    compositor->configureProgramBuffer(setting);
    compositor->prepareProgramBuffer(3840, 2160);
    EXPECT_EQ(compositor->programBufferFrames(), 3) << "setting " << setting;
    const auto diagnostics = compositor->programBufferDiagnostics();
    EXPECT_EQ(diagnostics.requestedFrames, setting);
    EXPECT_EQ(diagnostics.effectiveFrames, 3);
    EXPECT_EQ(diagnostics.activeFrames, 3);
  }
}

// Read real multiview pixels, rather than inferring display progress from the
// independently delivered NV12 packets. Keep two fixed consumer phases.
#include <d3d11.h>
#include "compositor/ComPtrLite.h"
TEST(D3DProgramBuffer, MultiviewProgramPixelsAdvanceAtFixedConsumerPhases) {
  ProgramBufferTimerResolution timer;
  // This thread is the producer: run it as the product runs its render thread
  // (MMCSS Playback). On a loaded box a plain test thread was descheduled for
  // 85 ms, which no product thread could hide (#898).
  corevideo::core::ScopedVideoScheduling producerScheduling("phase-fixture-producer");
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  // #898: what this fixture judges, and how.
  //  - IDENTITY (zero tolerance, every tick): each monitor sequence completes, and the
  //    multiview pixel at the consumer phase is this tick's buffered Program canvas,
  //    or a HOLD of the previous canvas that the product itself labelled (display
  //    reader state "held" / GPU-readiness miss, or a Program-buffer underrun). A
  //    wrong, reordered or skipped canvas, or an unlabelled repeat, fails.
  //  - TIMING (Studio-cell tolerance, owner ruling 2026-10-22: Program monitor cells
  //    are a UX metric, hold <= 100 ms, omission <= 1 %; outputs stay zero-tolerance
  //    and are judged by their own fixtures): a monitor publication after its frame
  //    boundary, or a labelled hold, is an omission, counted over the whole run.
  // The completion waits use the owner's completion signal (result sequence) with a
  // liveness limit, never the frame boundary: on a shared box the boundary measured
  // OS/GPU scheduling (e.g. this harness's own 20 ms readback starting the next tick
  // after its deadline) and failed runs whose pictures were all correct.
  // Liveness only (a failure here is a hang, never a timing verdict): a cold
  // monitor device on a GPU shared with a game took over 2 s to publish.
  constexpr auto kLiveness = std::chrono::seconds(10);
  // Every Program-buffer counter that labels a picture the buffer did not deliver
  // on its slot: a hold the product reported, not one the fixture assumes.
  const auto bufferMisses = [](const corevideo::modules::ProgramBufferDiagnostics& d) {
    return d.underruns + d.overflows + d.displayBusy + d.displayUnconsumed + d.deadlineMisses + d.gpuNotReady;
  };
  int judgedTicks = 0, omissions = 0, longestHold = 0;
  for (const int depth : {2, 3}) for (const bool isolated : {false, true}) for (const int phaseMs : {2, 4, 10, 14}) {
    corevideo::test::MonitorTestMode mode(isolated);
    auto compositor = createD3D11Compositor();
    ASSERT_TRUE(compositor != nullptr);
    mode.verify(*compositor, "MultiviewProgramPixelsAdvanceAtFixedConsumerPhases");
    compositor->configureProgramBuffer(depth);
    CompositorRenderPlan program;
    program.sceneId = "phase-test"; program.renderPlanId = "phase-test";
    program.width = 1920; program.height = 1080; program.fps = 60; program.skipCpuReadback = true;
    CompositorRenderPlanLayer layer;
    layer.layerId = "route:test"; layer.kind = "participant-video"; layer.participantId = "test";
    layer.sourceId = "zoom:test"; layer.rect = {0, 0, 1, 1}; layer.borderStyle = "none";
    program.layers.push_back(layer);
    auto multiview = program;
    multiview.layers.front().layerId = "multiview-pgm:buffer-cell";
    multiview.layers.front().hasClipRect = true; multiview.layers.front().clipRect = {0, 0, 1, 1};
    compositor->prepareProgramBuffer(1920, 1080);
    (void)compositor->renderMultiview(multiview, {});
    if (isolated) {
      MonitorRenderRequest warm;
      warm.programPlan = program; warm.multiviewPlan = multiview; warm.multiviewActive = true;
      compositor->submitMonitors(std::move(warm));
      const auto limit = std::chrono::steady_clock::now() + kLiveness;
      while (!compositor->latestMonitors() && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      ASSERT_TRUE(compositor->latestMonitors() != nullptr);
    }
    int changes = 0, previous = -1, repeats = 0, gaps = 0, holds = 0, latePublications = 0, holdRun = 0;
    // An omission episode: consecutive ticks showing an OLDER canvas than due. It
    // must carry a product label on its first tick or the tick before it (a
    // Program-buffer miss shows one tick after the delivery it counted).
    bool previousTickLabelled = false, episodeLabelled = false;
    uint64_t lastBufferMisses = bufferMisses(compositor->programBufferDiagnostics());
    uint64_t lastGpuMisses = 0;
    const auto anchor = std::chrono::steady_clock::now();
    for (int n = 0; n < 120; ++n) {
      const auto tick = anchor + std::chrono::nanoseconds(n * 1000000000LL / 60);
      timer.waitUntil(tick);
      const auto tickStarted = std::chrono::steady_clock::now();
      compositor->setProgramProductionTiming(n,
          std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count());
      compositor->beginMonitorTick(true);
      VideoFrame source;
      source.participantId = "test"; source.width = source.pixelWidth = 64; source.height = source.pixelHeight = 64;
      source.pixelStride = 256; source.frameId = n + 1; source.timestampMs = n * 17;
      auto sourcePixels = std::make_shared<std::vector<uint8_t>>(64u * 64u * 4u, static_cast<uint8_t>(30 + n));
      for (size_t alpha = 3; alpha < sourcePixels->size(); alpha += 4) (*sourcePixels)[alpha] = 255;
      source.pixels = std::move(sourcePixels);
      auto monitorSubmitted = std::chrono::steady_clock::now();
      bool labelledHold = false, latePublication = false;
      if (isolated) {
        // Match MediaCore's #995 dispatch: this tick's immutable monitor payload
        // goes to its owner before current Program rendering can stall. The
        // MediaCore integration regression separately enforces that caller order.
        timer.waitUntil(tick + std::chrono::milliseconds(phaseMs));
        MonitorRenderRequest request;
        request.sequence = n + 1; request.programPlan = program; request.multiviewPlan = multiview;
        request.multiviewActive = true; request.frames = {source};
        monitorSubmitted = std::chrono::steady_clock::now();
        compositor->submitMonitors(std::move(request));
      }
      (void)compositor->render(program, {source});
      const auto productionReturned = std::chrono::steady_clock::now();
      if (!isolated) timer.waitUntil(tick + std::chrono::milliseconds(phaseMs));
      ProgramFrameSharedTexture exported;
      if (isolated) {
        ASSERT_TRUE(compositor->hasIsolatedMonitors());
        const auto waitStarted = std::chrono::steady_clock::now();
        // The original absolute frame boundary: a publication after it is an
        // omission (counted below), never a reason to stop waiting for the sequence.
        const auto limit = tick + std::chrono::nanoseconds(1000000000LL / 60);
        const auto livenessLimit = std::chrono::steady_clock::now() + kLiveness;
        std::shared_ptr<const MonitorRenderResult> result;
        for (;;) {
          result = compositor->latestMonitors();
          if (result && result->sequence >= n + 1) break;
          if (std::chrono::steady_clock::now() >= livenessLimit) break;
          std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        const auto deadlineNs = std::chrono::duration_cast<std::chrono::nanoseconds>(limit.time_since_epoch()).count();
        if (!result || result->sequence < n + 1 || result->completedAtNs > deadlineNs) {
          const auto now = std::chrono::steady_clock::now();
          const auto diagnostic = compositor->monitorDiagnostics();
          const auto us = [&](auto point) {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(point - tick).count());
          };
          std::fprintf(stderr,
              "[program-display-timeout] depth=%d isolated=%d phase_ms=%d tick=%d expected_sequence=%d observed_sequence=%lld "
              "tick_start_us=%lld production_return_us=%lld monitor_submit_us=%lld wait_start_us=%lld observed_us=%lld "
              "consumer_deadline_us=16666 wait_budget=absolute_frame_boundary "
              "monitor_submitted=%llu completed=%llu superseded=%llu failed=%llu pending=%d last_sequence=%lld last_work_ms=%.3f "
              "effective_mode=%s readiness=%s failure=%s\n",
              depth, isolated, phaseMs, n, n + 1, static_cast<long long>(result ? result->sequence : -1),
              us(tickStarted), us(productionReturned), us(monitorSubmitted), us(waitStarted), us(now),
              static_cast<unsigned long long>(diagnostic.submitted), static_cast<unsigned long long>(diagnostic.completed),
              static_cast<unsigned long long>(diagnostic.superseded), static_cast<unsigned long long>(diagnostic.failed),
              diagnostic.pending, static_cast<long long>(diagnostic.lastSequence), diagnostic.lastWorkMs,
              diagnostic.effectiveMode.c_str(), diagnostic.readiness.c_str(), diagnostic.failureReason.c_str());
        }
        if (result && result->completedAtNs > deadlineNs) {
          std::fprintf(stderr, "[program-display-publication-late] completed_us=%lld copied=%llu gpu_misses=%llu state=%s\n",
              static_cast<long long>((result->completedAtNs - std::chrono::duration_cast<std::chrono::nanoseconds>(tick.time_since_epoch()).count())/1000),
              static_cast<unsigned long long>(result->programDisplayReader.copiedSequence),
              static_cast<unsigned long long>(result->programDisplayReader.gpuReadinessDeadlineMisses), result->programDisplayReader.state.c_str());
        }
        ASSERT_TRUE(result && result->sequence >= n + 1 && result->completedAtNs > 0)
            << "depth=" << depth << " phase_ms=" << phaseMs << " tick=" << n
            << " expected_sequence=" << n + 1 << " observed_sequence=" << (result ? result->sequence : -1)
            << ": the isolated monitor never completed this sequence";
        latePublication = result->completedAtNs > deadlineNs;
        if (result->programDisplayReader.state == "held") labelledHold = true;
        if (result->programDisplayReader.gpuReadinessDeadlineMisses > lastGpuMisses) labelledHold = true;
        lastGpuMisses = result->programDisplayReader.gpuReadinessDeadlineMisses;
        if (phaseMs == 14 && n >= 20) {
          // The Program copy this tick's monitor result carries, once its owner
          // published it: the buffered slot exactly, or a labelled hold. (A wait on
          // the copy's own request sequence never ends when the buffer had no
          // delivered slot to copy, a labelled Program-buffer miss.)
          const auto& reader = result->programDisplayReader;
          const bool bufferMissed = bufferMisses(compositor->programBufferDiagnostics()) > lastBufferMisses;
          if (reader.state != "held" && !bufferMissed)
            EXPECT_EQ(reader.copiedSequence, static_cast<uint64_t>(n - depth + 1)) << "depth=" << depth << " tick=" << n;
          EXPECT_EQ(reader.presentationOffset100ns, 0);
        }
        exported = result->multiview;
      } else exported = compositor->renderMultiview(multiview, {source});
      const auto monitorReturned = std::chrono::steady_clock::now();
      // Aim at the same consumer phase. The completion wait above and the
      // keyed-mutex/readback below can pass this deadline: report actual timing
      // so pixel continuity cannot be mistaken for on-time presentation proof.
      timer.waitUntil(tick + std::chrono::milliseconds(16));
      const auto consumerStarted = std::chrono::steady_clock::now();
      if (exported.sharedHandleHex.empty()) continue;
      ComPtrLite<ID3D11Texture2D> texture, staging;
      ComPtrLite<IDXGIKeyedMutex> key;
      const auto handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(exported.sharedHandleHex, nullptr, 0)));
      ASSERT_TRUE(SUCCEEDED(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put()))));
      ASSERT_TRUE(SUCCEEDED(texture->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(key.put()))));
      // Liveness: the result is already published; key 1 waits only on the GPU.
      ASSERT_TRUE(key->AcquireSync(1, static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(kLiveness).count())) == S_OK);
      D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, staging.put())));
      context->CopyResource(staging.get(), texture.get()); context->Flush(); key->ReleaseSync(0);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
      const auto pixel = static_cast<const uint8_t*>(mapped.pData)[(desc.Height / 2) * mapped.RowPitch + (desc.Width / 2) * 4];
      context->Unmap(staging.get(), 0);
      const auto readbackComplete = std::chrono::steady_clock::now();
      const auto us = [&](auto point) {
        return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(point - tick).count());
      };
      std::fprintf(stderr, "[program-display-pixel] depth=%d isolated=%d phase_ms=%d tick=%d canvas=%lld pixel=%u "
          "tick_start_us=%lld production_return_us=%lld monitor_submit_us=%lld monitor_return_us=%lld "
          "consumer_start_us=%lld readback_complete_us=%lld consumer_deadline_us=16000\n",
          depth, isolated, phaseMs, n, static_cast<long long>(exported.frameNumber), unsigned(pixel),
          us(tickStarted), us(productionReturned), us(monitorSubmitted), us(monitorReturned), us(consumerStarted), us(readbackComplete));
      const auto bufferDiagnostics = compositor->programBufferDiagnostics();
      if (bufferMisses(bufferDiagnostics) > lastBufferMisses) labelledHold = true;
      lastBufferMisses = bufferMisses(bufferDiagnostics);
      if (n >= 20 && previous >= 0) {
        const unsigned expected = unsigned(30 + n - depth - (isolated ? 0 : 1));
        ++judgedTicks;
        // Identity: the canvas due, or (an omission) an older canvas no older than
        // the previous picture, inside a labelled episode. Never a newer canvas,
        // never a reorder, never an unlabelled omission.
        const bool older = pixel < expected && pixel >= unsigned(previous);
        if (holdRun == 0) episodeLabelled = labelledHold || previousTickLabelled;
        else episodeLabelled = episodeLabelled || labelledHold;
        if (pixel == expected) {
          ++changes;
          holdRun = 0;
          if (latePublication) { ++latePublications; ++omissions; }
        } else if (older && episodeLabelled) {
          ++holds; ++omissions; ++holdRun; longestHold = (std::max)(longestHold, holdRun);
          if (latePublication) ++latePublications;
        } else {
          EXPECT_TRUE(false) << "depth=" << depth << " isolated=" << isolated << " phase_ms=" << phaseMs << " tick=" << n
                        << ": multiview pixel " << unsigned(pixel) << ", expected canvas " << expected
                        << (older ? " (an unlabelled omission)" : " (a wrong or reordered canvas)")
                        << "; buffer underruns=" << bufferDiagnostics.underruns << " overflows=" << bufferDiagnostics.overflows
                        << " display_busy=" << bufferDiagnostics.displayBusy << " display_unconsumed=" << bufferDiagnostics.displayUnconsumed
                        << " deadline_misses=" << bufferDiagnostics.deadlineMisses << " gpu_not_ready=" << bufferDiagnostics.gpuNotReady
                        << " delivered=" << bufferDiagnostics.delivered;
          if (older) ++repeats; else ++gaps;
        }
      }
      previousTickLabelled = labelledHold;
      previous = pixel;
      ProgramFrame packet; while (compositor->takeDeliveredProgramFrame(packet, 0)) {}
    }
    std::fprintf(stderr, "[program-display-phase] depth=%d isolated=%d phase_ms=%d changes=%d repeats=%d gaps=%d "
        "labelled_holds=%d late_publications=%d\n",
        depth, isolated, phaseMs, changes, repeats, gaps, holds, latePublications);
    EXPECT_EQ(changes + holds, 100) << "phase_ms=" << phaseMs << " isolated=" << isolated;
    EXPECT_EQ(repeats, 0) << "phase_ms=" << phaseMs << " isolated=" << isolated << ": unlabelled omissions";
    EXPECT_EQ(gaps, 0) << "phase_ms=" << phaseMs << " isolated=" << isolated;
  }
  // Studio-cell tolerance over the whole run: omission ratio <= 1 %, hold <= 100 ms.
  // A judged tick is one omission when its picture was a labelled hold or its
  // monitor result was published after the frame boundary (never counted twice).
  std::fprintf(stderr, "[program-display-tolerance] judged=%d omissions=%d ratio=%.4f longest_hold_ticks=%d\n",
      judgedTicks, omissions, judgedTicks ? double(omissions) / judgedTicks : 0.0, longestHold);
  EXPECT_LE(omissions * 100, judgedTicks) << "Program monitor omission ratio above the Studio-cell 1 % tolerance";
  EXPECT_LE(longestHold, 6) << "a Program monitor hold exceeded the Studio-cell 100 ms tolerance";
}
TEST(D3DProgramBuffer, RetainedGpuOnlyFramesKeepTheirPixelsAfterProducerOverwrite) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> producer, consumer;
  ComPtrLite<ID3D11DeviceContext> producerContext, consumerContext;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, producerContext.put())));
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, consumer.put(), nullptr, consumerContext.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(producer->CreateTexture2D(&desc, nullptr, source.put())));
  ASSERT_TRUE(SUCCEEDED(producer->CreateRenderTargetView(source.get(), nullptr, target.put())));
  std::vector<int> pixels;
  int failures = 0;
  {
    auto readExport = [&](const ProgramFrame& frame) {
      // No test assertions on a worker: collect actual receiver pixels and
      // report failures only after the buffer has joined both workers.
      ComPtrLite<ID3D11Texture2D> exported, staging;
      ComPtrLite<IDXGIKeyedMutex> key;
      if (frame.sharedTexture.sharedHandleHex.empty()) { ++failures; return; }
      const auto handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(
          std::stoull(frame.sharedTexture.sharedHandleHex, nullptr, 0)));
      if (FAILED(consumer->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(exported.put()))) ||
          FAILED(exported->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(key.put()))) ||
          key->AcquireSync(1, 20) != S_OK) { ++failures; return; }
      auto stagingDesc = desc;
      stagingDesc.Usage = D3D11_USAGE_STAGING; stagingDesc.BindFlags = 0;
      stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(consumer->CreateTexture2D(&stagingDesc, nullptr, staging.put()))) {
        key->ReleaseSync(0); ++failures; return;
      }
      consumerContext->CopyResource(staging.get(), exported.get());
      consumerContext->Flush(); key->ReleaseSync(0);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (FAILED(consumerContext->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) { ++failures; return; }
      pixels.push_back(static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + 32 * 4]);
      consumerContext->Unmap(staging.get(), 0);
    };
    D3DProgramBuffer buffer(producer.get(), 64, 64, 3, 1, {});
    ASSERT_TRUE(buffer.valid());
    const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
    const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
    for (int i = 0; i < 3; ++i) {
      const float value = (40.0f + i * 60.0f) / 255.0f;
      const float color[] = {value, value, value, 1};
      producerContext->ClearRenderTargetView(target.get(), color);
      ProgramFrame frame; frame.frameNumber = i + 1; frame.productionSlot = i;
      frame.productionAnchorNs = anchorNs; frame.width = frame.height = 64;
      buffer.submit(producerContext.get(), source.get(), source.get(), std::move(frame), false);
      producerContext->Flush();
    }
    const float overwrite[] = {1, 1, 1, 1};
    producerContext->ClearRenderTargetView(target.get(), overwrite); producerContext->Flush();
    for (int i = 0; i < 3; ++i) {
      ProgramFrame frame;
      ASSERT_TRUE(buffer.take(frame, 1500));
      EXPECT_EQ(frame.frameNumber, i + 1);
      EXPECT_TRUE(frame.programNv12Shared == nullptr);
      ProgramFrame exported;
      const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
      while ((!buffer.latest(exported) || exported.frameNumber != frame.frameNumber) && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::microseconds(100));
      ASSERT_EQ(exported.frameNumber, frame.frameNumber);
      readExport(exported);
    }
  }
  EXPECT_EQ(failures, 0);
  ASSERT_EQ(pixels.size(), 3u);
  for (int i = 0; i < 3; ++i) EXPECT_TRUE(std::abs(pixels[i] - (40 + i * 60)) <= 1);
}

TEST(D3DProgramBuffer, BlockedOptionalExportPreservesNativeCadenceAndOtherReaderPixels) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  ComPtrLite<ID3D11Device> device;
  ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64; desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtrLite<ID3D11Texture2D> source;
  ComPtrLite<ID3D11RenderTargetView> target;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, source.put())));
  ASSERT_TRUE(SUCCEEDED(device->CreateRenderTargetView(source.get(), nullptr, target.put())));
  for (const bool blockShell : {true, false}) {
    std::mutex gateMutex;
    std::condition_variable gateChanged;
    bool release = false;
    std::atomic<bool> entered{false};
    D3DProgramBuffer buffer(device.get(), 64, 64, 2, 1, {});
    ASSERT_TRUE(buffer.valid());
    // Release before buffer destruction, including a fatal assertion path.
    struct ReleaseGate {
      std::mutex& mutex; std::condition_variable& changed; bool& release;
      ~ReleaseGate() { { std::lock_guard<std::mutex> lock(mutex); release = true; } changed.notify_all(); }
    } releaseGate{gateMutex, gateChanged, release};
    D3DProgramBufferTestAccess::beforeExport(buffer, [&](bool shell) {
      if (shell != blockShell || entered.exchange(true)) return;
      std::unique_lock<std::mutex> lock(gateMutex);
      gateChanged.wait(lock, [&] { return release; });
    });
    const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
    const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
    int received = 0;
    auto receive = [&](ProgramFrame& packet) {
      ++received;
      EXPECT_EQ(packet.frameNumber, received);
      EXPECT_EQ(packet.deliverySequence, received);
      ASSERT_TRUE(packet.programNv12Shared != nullptr);
      const int gray = 40 + static_cast<int>(packet.frameNumber);
      const int expected = static_cast<int>(std::lround(16.0 + 220.0 * gray / 256.0));
      EXPECT_TRUE(std::abs((*packet.programNv12Shared)[540 * 1920 + 960] - expected) <= 2);
    };
    for (int n = 1; n <= 60; ++n) {
      std::this_thread::sleep_until(anchor + std::chrono::nanoseconds((n - 1) * 1000000000LL / 60));
      const float value = (40.0f + n) / 255.0f;
      const float color[] = {value, value, value, 1}; context->ClearRenderTargetView(target.get(), color);
      ProgramFrame frame; frame.frameNumber = n; frame.productionSlot = n - 1;
      frame.productionAnchorNs = anchorNs; frame.width = frame.height = 64;
      buffer.submit(context.get(), source.get(), source.get(), std::move(frame), true); context->Flush();
      ProgramFrame packet; while (buffer.take(packet, 0)) receive(packet);
      EXPECT_LE(D3DProgramBufferTestAccess::readLeases(buffer), 2u);
    }
    while (received < 60) { ProgramFrame packet; ASSERT_TRUE(buffer.take(packet, 50)); receive(packet); }
    ASSERT_TRUE(entered.load());
    const auto diagnostics = buffer.diagnostics();
    EXPECT_EQ(diagnostics.produced, 60u); EXPECT_EQ(diagnostics.delivered, 60u);
    EXPECT_EQ(diagnostics.underruns, 0u); EXPECT_EQ(diagnostics.overflows, 0u);
    EXPECT_TRUE(diagnostics.displayBusy >= 50u);
    ProgramFrame exported;
    ProgramFrameSharedTexture texture;
    std::shared_ptr<const void> owner;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
    do {
      if (blockShell) { if (buffer.multiview(texture, owner) && texture.frameNumber >= 58) break; }
      else { if (buffer.latest(exported) && exported.frameNumber >= 58) { texture = exported.sharedTexture; break; } }
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    } while (std::chrono::steady_clock::now() < limit);
    ASSERT_TRUE(texture.frameNumber >= 58);
    ComPtrLite<ID3D11Texture2D> shared, staging;
    ComPtrLite<IDXGIKeyedMutex> key;
    const auto handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(texture.sharedHandleHex, nullptr, 0)));
    ASSERT_TRUE(SUCCEEDED(device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(shared.put()))));
    if (!blockShell) {
      ASSERT_TRUE(SUCCEEDED(shared->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(key.put()))));
      ASSERT_TRUE(key->AcquireSync(1, 20) == S_OK);
    }
    auto stagingDesc = desc; stagingDesc.BindFlags = 0; stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&stagingDesc, nullptr, staging.put())));
    context->CopyResource(staging.get(), shared.get()); context->Flush(); if (key) key->ReleaseSync(0);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const int pixel = static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + 32 * 4];
    context->Unmap(staging.get(), 0);
    EXPECT_TRUE(std::abs(pixel - (40 + texture.frameNumber)) <= 1);
    // The delayed reader must still export frame 1, even though many source
    // slots have been recycled while it was stopped. Its read lease survives.
    { std::lock_guard<std::mutex> lock(gateMutex); release = true; } gateChanged.notify_all();
    ProgramFrame delayed;
    ProgramFrameSharedTexture delayedTexture;
    const auto delayedLimit = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    do {
      if (blockShell) { if (buffer.latest(delayed)) { delayedTexture = delayed.sharedTexture; break; } }
      else { if (buffer.multiview(delayedTexture, owner)) break; }
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    } while (std::chrono::steady_clock::now() < delayedLimit);
    ASSERT_EQ(delayedTexture.frameNumber, 1);
    const auto delayedHandle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(delayedTexture.sharedHandleHex, nullptr, 0)));
    shared = {}; key = {};
    ASSERT_TRUE(SUCCEEDED(device->OpenSharedResource(delayedHandle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(shared.put()))));
    if (blockShell) {
      ASSERT_TRUE(SUCCEEDED(shared->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(key.put()))));
      ASSERT_TRUE(key->AcquireSync(1, 20) == S_OK);
    }
    context->CopyResource(staging.get(), shared.get()); context->Flush(); if (key) key->ReleaseSync(0);
    ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const int retainedPixel = static_cast<const uint8_t*>(mapped.pData)[32 * mapped.RowPitch + 32 * 4];
    context->Unmap(staging.get(), 0);
    EXPECT_TRUE(std::abs(retainedPixel - 41) <= 1);
  }
}

// Review round 2 of #1666: a tap armed while a slot is still PREPARING is served
// once it is Ready, and only after the next frame, already queued Preparing, has
// completed: that frame still owes its completion and readback, and late staging,
// flush and maps run ahead of it would delay Program.
TEST(D3DProgramBuffer, ATapArmedWhileASlotIsPreparingWaitsForTheQueuedNextFrame) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  // Before the buffer: its threads call these hooks until it is destroyed.
  std::atomic<bool> followerQueued{false};
  std::atomic<int> lateStarts{0};
  std::atomic<uint64_t> preparedAtLateStart{0};
  std::atomic<bool> followerPreparingAtLateStart{false};
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::beforePrepare(buffer, [&](int64_t slot) { if (slot == 1) followerQueued = true; });
  // Slot 0 stays Preparing (its GPU completion is real; only the observation waits)
  // until slot 1 has been queued Preparing behind it.
  D3DProgramBufferTestAccess::deferPrepareCompletion(buffer, [&](int64_t slot) { return slot == 0 && !followerQueued.load(); });
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 0 || stage != Late::BeforeAcquire) return;
    ++lateStarts;
    preparedAtLateStart = buffer.diagnostics().prepared;
    followerPreparingAtLateStart = D3DProgramBufferTestAccess::preparing(buffer, 1);
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  rig.submit(buffer, 0, anchorNs, 40, false, false);
  const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  while (!D3DProgramBufferTestAccess::preparing(buffer, 0) && std::chrono::steady_clock::now() < limit)
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  ASSERT_TRUE(D3DProgramBufferTestAccess::preparing(buffer, 0)) << "slot 0 never reached Preparing";
  rig.submit(buffer, 1, anchorNs, 80, true, true);  // the Record batch arms both taps
  for (int slot = 0; slot < 2; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, true);
  }
  EXPECT_EQ(lateStarts.load(), 1) << "slot 0 took the late path";
  EXPECT_FALSE(followerPreparingAtLateStart.load()) << "never ahead of the queued next frame";
  EXPECT_EQ(preparedAtLateStart.load(), 2u) << "the next frame completed first";
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12, 2u);
  EXPECT_EQ(diagnostics.lateNv12Skipped, 0u);
  EXPECT_EQ(diagnostics.underruns, 0u);
}

// Review round 2 of #1666: outcomes are per tap. The 1080p tap attaches while the
// Program-size read fails (device fine): one attached, one skipped, frame kept.
TEST(D3DProgramBuffer, APartiallyFailedLateTapCountsEachTap) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Fault(buffer, [](int64_t identity, D3DProgramBufferTestAccess::Tap tap, int64_t) {
    return identity == 1 && tap == D3DProgramBufferTestAccess::Tap::Size ? E_FAIL : S_OK;
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  for (int slot = 0; slot < 4; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    if (slot != 1) { expectTaps(frame, slot, true); continue; }
    ASSERT_TRUE(frame.programNv12Shared != nullptr) << "the 1080p tap attached";
    EXPECT_TRUE(std::abs(static_cast<int>((*frame.programNv12Shared)[540u * 1920u + 960u]) - expectedLuma(80)) <= 2);
    EXPECT_TRUE(frame.programSizeNv12Shared == nullptr) << "the failed sized tap is absent";
  }
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12, 5u);
  EXPECT_EQ(diagnostics.lateNv12Skipped, 1u) << "the failed tap alone is skipped";
  EXPECT_NE(diagnostics.status, "failed");
  EXPECT_EQ(diagnostics.underruns, 0u);
}

// Review round 2 of #1666: a device removed during a late pass takes the normal
// failure path: the buffer fails loudly (and stops) instead of serving on.
TEST(D3DProgramBuffer, ADeviceRemovedDuringALateTapFailsTheBuffer) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Fault(buffer, [](int64_t identity, D3DProgramBufferTestAccess::Tap, int64_t) {
    return identity == 1 ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (buffer.diagnostics().status != "failed" && std::chrono::steady_clock::now() < limit)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.status, "failed");
  EXPECT_GE(diagnostics.lateNv12Skipped, 2u) << "slot 1's two taps are counted as skipped";
  EXPECT_EQ(diagnostics.activeFrames, 0);
  buffer.stop();  // returns: no worker is stranded
  EXPECT_EQ(buffer.diagnostics().status, "failed");
}

namespace {
bool waitForStatus(corevideo::modules::D3DProgramBuffer& buffer, const char* status) {
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (buffer.diagnostics().status != status && std::chrono::steady_clock::now() < limit)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return buffer.diagnostics().status == status;
}
}

// Review round 3 of #1666: a failed key release AFTER the late staging fails the
// buffer loudly, like preparation. The key was really released (the fault only
// reports failure after it), so the slot's key 0 is free again: keys stay balanced.
TEST(D3DProgramBuffer, AFailedKeyReleaseAfterLateStagingFailsTheBuffer) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateReleaseFault(buffer, [](int64_t identity, D3DProgramBufferTestAccess::Key key) {
    return identity == 1 && key == D3DProgramBufferTestAccess::Key::Slot ? E_FAIL : S_OK;
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  EXPECT_TRUE(waitForStatus(buffer, "failed"));
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), -1) << "the slot was unpinned";
  EXPECT_GE(buffer.diagnostics().lateNv12Skipped, 2u) << "slot 1's two taps are counted as skipped";
  buffer.stop();
  ASSERT_TRUE(D3DProgramBufferTestAccess::holdPrepareKey(buffer, 1)) << "slot 1's key 0 is free: keys balanced";
  D3DProgramBufferTestAccess::releasePrepareKey(buffer, 1);
}

// Review round 3 of #1666: with a trial output copy, a busy output key makes the
// pass hand its slot key back; if THAT release fails the buffer fails loudly. Both
// keys end free (the output key is the rig's real hold, released at Finished).
TEST(D3DProgramBuffer, AFailedSlotKeyReleaseAfterABusyOutputKeyFailsTheBuffer) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  std::atomic<bool> outputHeld{false};  // before the buffer: its threads call the hook
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateReleaseFault(buffer, [](int64_t identity, D3DProgramBufferTestAccess::Key key) {
    return identity == 1 && key == D3DProgramBufferTestAccess::Key::Slot ? E_FAIL : S_OK;
  });
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 1) return;
    if (stage == Late::BeforeAcquire) outputHeld = D3DProgramBufferTestAccess::holdOutputKey(buffer, 1);
    if (stage == Late::Finished && outputHeld) D3DProgramBufferTestAccess::releaseOutputKey(buffer, 1);
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  // Trial frames carry their output copy and already have the 1080p tap; the Record
  // batch then arms the Program-size tap, served late on slots 0-2 (output carried).
  for (int slot = 0; slot < 3; ++slot) rig.submit(buffer, slot, anchorNs, 40 + slot * 40, false, true, true);
  ASSERT_TRUE(D3DProgramBufferTestAccess::waitPrepared(buffer, 3, std::chrono::milliseconds(100)));
  ASSERT_TRUE(D3DProgramBufferTestAccess::outputCarried(buffer, 1)) << "the rig's trial output copy was carried";
  rig.submit(buffer, 3, anchorNs, 160, true, true, true);
  EXPECT_TRUE(waitForStatus(buffer, "failed"));
  EXPECT_TRUE(outputHeld.load()) << "the rig really held slot 1's output key";
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), -1);
  buffer.stop();
  ASSERT_TRUE(D3DProgramBufferTestAccess::holdPrepareKey(buffer, 1)) << "slot key balanced";
  D3DProgramBufferTestAccess::releasePrepareKey(buffer, 1);
  ASSERT_TRUE(D3DProgramBufferTestAccess::holdOutputKey(buffer, 1)) << "output key balanced";
  D3DProgramBufferTestAccess::releaseOutputKey(buffer, 1);
}

// Review round 3 of #1666: an exception inside a late pass never strands the slot
// pinned (the RAII pin), and the preparation worker fails the buffer loudly.
TEST(D3DProgramBuffer, AnExceptionInALatePassUnpinsTheSlotAndFailsTheBuffer) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [](int64_t identity, Late stage) {
    if (identity == 0 && stage == Late::BeforeAttach) throw std::runtime_error("injected late-pass failure");
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  EXPECT_TRUE(waitForStatus(buffer, "failed")) << "the preparation worker failed the buffer";
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), -1) << "the pin was released by unwinding";
  buffer.stop();
  ASSERT_TRUE(D3DProgramBufferTestAccess::holdPrepareKey(buffer, 0)) << "slot 0's key 0 is free";
  D3DProgramBufferTestAccess::releasePrepareKey(buffer, 0);
}

// Review round 3 of #1666: the whole late pass ends by the EARLIER of its slot's end
// (publication - 4 ms) and the earliest frame still to prepare minus its preparation
// need, and both taps' maps share that one end time. Here the need is 30 ms (test
// setting), so for slot 2 the queued slot 3 binds; for slots 0 and 1 their own end does.
TEST(D3DProgramBuffer, ALatePassEndsByTheEarliestFrameStillToPrepare) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  std::mutex recordMutex;  // before the buffer: its threads call the seam
  std::map<std::pair<int64_t, int>, int64_t> endBy;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  constexpr int64_t kNeed = 30'000'000;
  D3DProgramBufferTestAccess::preparationNeed(buffer, kNeed);
  D3DProgramBufferTestAccess::lateNv12Fault(buffer, [&](int64_t identity, D3DProgramBufferTestAccess::Tap tap, int64_t endNs) {
    std::lock_guard<std::mutex> lock(recordMutex);
    endBy[std::make_pair(identity, static_cast<int>(tap))] = endNs;
    return S_OK;  // observe only
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  for (int slot = 0; slot < 4; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, true);
  }
  const auto own = [&](int64_t slot) {
    return D3DProgramBufferTestAccess::deadlineNs(buffer, slot) - D3DProgramBufferTestAccess::lateEndBeforeDeadlineNs();
  };
  const auto capped = D3DProgramBufferTestAccess::deadlineNs(buffer, 3) - kNeed;
  std::lock_guard<std::mutex> lock(recordMutex);
  ASSERT_EQ(endBy.size(), 6u) << "both taps of slots 0-2 were read late";
  const auto at = [&](int64_t slot, int tap) { return endBy[std::make_pair(slot, tap)]; };
  for (int64_t slot = 0; slot < 3; ++slot) {
    const auto nv12 = at(slot, 0), size = at(slot, 1);
    EXPECT_EQ(nv12, size) << "slot " << slot << ": both maps share one end time";
    EXPECT_EQ(nv12, (std::min)(own(slot), capped)) << "slot " << slot;
  }
  EXPECT_LT(capped, own(2)) << "the rig: slot 3's need binds slot 2's pass";
  EXPECT_EQ(at(2, 0), capped) << "slot 2's pass ends by slot 3's preparation need";
  EXPECT_EQ(at(0, 0), own(0));
  EXPECT_EQ(buffer.diagnostics().lateNv12, 6u);
}

// Review round 3 of #1666: when the earliest frame still to prepare leaves the late
// pass no time at all (its need reaches past now), late work waits for that frame's
// preparation first, then runs uncapped. Nothing is lost.
TEST(D3DProgramBuffer, LateWorkWaitsWhileAFrameStillToPrepareLeavesItNoTime) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  std::atomic<uint64_t> preparedAtFirstLateStart{0};  // before the buffer: its threads call the hook
  std::atomic<bool> recorded{false};
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::preparationNeed(buffer, 2'000'000'000);  // any queued frame leaves no time
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t, Late stage) {
    if (stage != Late::BeforeAcquire || recorded.exchange(true)) return;
    preparedAtFirstLateStart = buffer.diagnostics().prepared;
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  for (int slot = 0; slot < 4; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, true);
  }
  EXPECT_EQ(preparedAtFirstLateStart.load(), 4u) << "slot 3 was prepared before any late pass";
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12, 6u);
  EXPECT_EQ(diagnostics.lateNv12Skipped, 0u);
  EXPECT_EQ(diagnostics.underruns, 0u);
}

// Review round 3 of #1666: arm -> disarm -> arm while a slot's late pass is in
// flight. The second arm must not flag that slot again: one pass, counted once.
TEST(D3DProgramBuffer, ReArmingWhileALatePassIsInFlightNeverRepeatsIt) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  // Before the buffer: its threads call the hook until it is destroyed.
  std::atomic<int> slot0Passes{0};
  std::promise<void> inFlight, rearmed;
  auto inFlightFuture = inFlight.get_future();
  auto rearmedFuture = rearmed.get_future().share();
  struct ReleaseOnExit { std::promise<void>& p; bool done = false; ~ReleaseOnExit() { if (!done) p.set_value(); } };
  ReleaseOnExit releaseOnExit{rearmed};
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 0) return;
    if (stage == Late::BeforeAcquire) ++slot0Passes;
    if (stage == Late::BeforeAttach && slot0Passes.load() == 1) {
      inFlight.set_value();
      rearmedFuture.wait_for(std::chrono::seconds(2));
    }
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  ASSERT_EQ(inFlightFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
  rig.submit(buffer, 4, anchorNs, 200, false, false);  // disarm
  rig.submit(buffer, 5, anchorNs, 240, true, true);    // arm again, slot 0's pass still in flight
  rearmed.set_value(); releaseOnExit.done = true;
  for (int slot = 0; slot < 6; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, true);
  }
  EXPECT_EQ(slot0Passes.load(), 1) << "the re-arm did not repeat slot 0's late pass";
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12, 6u) << "slots 0-2, two taps each, counted once";
  EXPECT_EQ(diagnostics.lateNv12Skipped, 0u);
}

// Re-check of #1666: the in-flight guard matters when the in-flight pass does NOT
// attach (an attach clears the flags anyway). Slot 0's late reads fail (device
// fine); while that pass is parked before attach, the output is disarmed and armed
// again. Without the guard the re-arm flags slot 0 again and its failing pass
// runs twice (counted twice). One pass, its two taps skipped exactly once.
TEST(D3DProgramBuffer, ReArmingWhileAFailingLatePassIsInFlightNeverRepeatsIt) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  // Before the buffer: its threads call the hooks until it is destroyed.
  std::atomic<int> slot0Passes{0};
  std::promise<void> inFlight, rearmed;
  auto inFlightFuture = inFlight.get_future();
  auto rearmedFuture = rearmed.get_future().share();
  struct ReleaseOnExit { std::promise<void>& p; bool done = false; ~ReleaseOnExit() { if (!done) p.set_value(); } };
  ReleaseOnExit releaseOnExit{rearmed};
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateNv12Fault(buffer, [](int64_t identity, D3DProgramBufferTestAccess::Tap, int64_t) {
    return identity == 0 ? E_FAIL : S_OK;  // slot 0's late reads fail; the device is fine
  });
  D3DProgramBufferTestAccess::lateNv12Stage(buffer, [&](int64_t identity, Late stage) {
    if (identity != 0) return;
    if (stage == Late::BeforeAcquire) ++slot0Passes;
    if (stage == Late::BeforeAttach && slot0Passes.load() == 1) {
      inFlight.set_value();
      rearmedFuture.wait_for(std::chrono::seconds(2));
    }
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  ASSERT_TRUE(composeThreeThenArm(rig, buffer, anchorNs)) << "slots 0-2 never reached Ready";
  ASSERT_EQ(inFlightFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
  rig.submit(buffer, 4, anchorNs, 200, false, false);  // disarm
  rig.submit(buffer, 5, anchorNs, 240, true, true);    // arm again, slot 0's failing pass still in flight
  rearmed.set_value(); releaseOnExit.done = true;
  for (int slot = 0; slot < 6; ++slot) {
    ProgramFrame frame; ASSERT_TRUE(buffer.take(frame, 500));
    ASSERT_EQ(frame.frameNumber, slot + 1);
    expectTaps(frame, slot, slot != 0);
  }
  EXPECT_EQ(slot0Passes.load(), 1) << "the re-arm did not repeat slot 0's failing pass";
  const auto diagnostics = buffer.diagnostics();
  EXPECT_EQ(diagnostics.lateNv12Skipped, 2u) << "slot 0's two taps skipped exactly once";
  EXPECT_EQ(diagnostics.lateNv12, 4u) << "slots 1-2, two taps each";
  EXPECT_NE(diagnostics.status, "failed");
}

// Re-check of #1666: a failed OUTPUT key release after the late staging (trial
// output copy) fails the buffer loudly too; both keys end free.
TEST(D3DProgramBuffer, AFailedOutputKeyReleaseAfterLateStagingFailsTheBuffer) {
  ProgramBufferTimerResolution timer;
  using namespace corevideo::modules;
  FourKBuffer rig;
  D3DProgramBuffer buffer(rig.device.get(), 3840, 2160, 3, 1, {});
  ASSERT_TRUE(buffer.valid());
  D3DProgramBufferTestAccess::lateReleaseFault(buffer, [](int64_t identity, D3DProgramBufferTestAccess::Key key) {
    return identity == 1 && key == D3DProgramBufferTestAccess::Key::Output ? E_FAIL : S_OK;
  });
  const auto anchor = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  const auto anchorNs = std::chrono::duration_cast<std::chrono::nanoseconds>(anchor.time_since_epoch()).count();
  for (int slot = 0; slot < 3; ++slot) rig.submit(buffer, slot, anchorNs, 40 + slot * 40, false, true, true);
  ASSERT_TRUE(D3DProgramBufferTestAccess::waitPrepared(buffer, 3, std::chrono::milliseconds(100)));
  ASSERT_TRUE(D3DProgramBufferTestAccess::outputCarried(buffer, 1)) << "the rig's trial output copy was carried";
  rig.submit(buffer, 3, anchorNs, 160, true, true, true);  // arms the Program-size tap, served late
  EXPECT_TRUE(waitForStatus(buffer, "failed"));
  EXPECT_EQ(D3DProgramBufferTestAccess::pinnedProductionSlot(buffer), -1);
  buffer.stop();
  ASSERT_TRUE(D3DProgramBufferTestAccess::holdPrepareKey(buffer, 1)) << "slot key balanced";
  D3DProgramBufferTestAccess::releasePrepareKey(buffer, 1);
  ASSERT_TRUE(D3DProgramBufferTestAccess::holdOutputKey(buffer, 1)) << "output key balanced";
  D3DProgramBufferTestAccess::releaseOutputKey(buffer, 1);
}
#endif
