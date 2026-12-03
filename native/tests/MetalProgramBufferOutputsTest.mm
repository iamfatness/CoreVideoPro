// Stage 2 adapter tests for the macOS Program buffer (outputs, verifiers).
// Task 1: the QA Program counter (COREVIDEO_QA_PROGRAM_COUNTER=1), a QA-only
// picture painted into the Program pass that identifies the Program TICK.
// Task 3: the display export (the shell's Program monitor surface follows
// DELIVERED slots under a Display lease) and the anti-goal test (no enabled
// output reads the live render target while buffered).
//
// Expected cell sets are derived here from the documented bit rule (cells 0 and
// 35 light, cells 1 and 34 dark, cell c in 2..33 is bit c-2 of the tick), never
// by calling the pattern code the compositor uses.

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <IOSurface/IOSurface.h>

#include <cstdio>
#include <cstdlib>
#include <future>
#include <set>
#include <vector>

#include "compositor/MetalCompositorTestHooks.h"

#include "MetalProgramBufferTestSupport.h"

namespace {

constexpr const char* kQa = "COREVIDEO_QA_PROGRAM_COUNTER";

// Unsets the QA switch (and the gate) on entry and exit; assertions throw.
struct QaEnvGuard {
  QaEnvGuard() { unsetenv(kQa); unsetenv(kGate); }
  ~QaEnvGuard() { unsetenv(kQa); unsetenv(kGate); }
};

// Cells whose centre pixel's green byte is above 192 (cellWidth 52 at 1920).
std::set<int> lightCells(const std::vector<std::uint8_t>& row, int width) {
  std::set<int> lit;
  const int cellWidth = (width / 36) & ~1;
  if (row.size() < static_cast<std::size_t>(width) * 4) return lit;
  for (int c = 0; c < 36; ++c)
    if (row[static_cast<std::size_t>(c * cellWidth + cellWidth / 2) * 4 + 1] > 192) lit.insert(c);
  return lit;
}

std::set<int> allExcept(const std::set<int>& lit) {
  std::set<int> out;
  for (int c = 0; c < 36; ++c)
    if (!lit.count(c)) out.insert(c);
  return out;
}

// Row `y` of the Program surface an untimed render returned. The plan is a full
// tick (skipCpuReadback false) so render() waits for the GPU before returning.
std::vector<std::uint8_t> surfaceRow(const ProgramFrameSharedTexture& texture, int y) {
  IOSurfaceRef surface = IOSurfaceLookup(texture.iosurfaceId);
  if (!surface) return {};
  std::vector<std::uint8_t> row(static_cast<std::size_t>(texture.width) * 4);
  IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
  const auto* base = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(surface));
  const auto stride = IOSurfaceGetBytesPerRow(surface);
  std::copy(base + static_cast<std::size_t>(y) * stride, base + static_cast<std::size_t>(y) * stride + row.size(),
            row.begin());
  IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
  CFRelease(surface);
  return row;
}
std::vector<std::uint8_t> surfaceRow(const ProgramFrame& frame, int y) {
  return surfaceRow(frame.sharedTexture, y);
}

CompositorRenderPlan fullTickPlan(const std::string& id) {
  auto plan = plainPlan(id);
  plan.skipCpuReadback = false;
  return plan;
}

// No layers and no frames: nothing is drawn, so the clear colour shows. (The plan
// asserted the clear colour under plainPlan, but plainPlan's participant-video
// layer paints a participant-colour slab, 0xFF1B1F27, over the whole canvas.)
CompositorRenderPlan clearPlan(const std::string& id) {
  auto plan = fullTickPlan(id);
  plan.layers.clear();
  return plan;
}

std::uint32_t pixelAt(const std::vector<std::uint8_t>& row, int x) {
  const auto* p = &row[static_cast<std::size_t>(x) * 4];
  return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
}

// ── Task 3 helpers ───────────────────────────────────────────────────────────

constexpr std::uint32_t kRed = 0xFFFF0000u, kGreen = 0xFF00FF00u, kBlue = 0xFF0000FFu;
constexpr std::int64_t kAnchor = ManualDeliveryClock::kStartNs + 20'000'000;  // 1'020'000'000
// Depth-3 deadline of slot s: anchor + ceil((s + 3) * 1e9 / 60).
std::int64_t deadline3(std::int64_t slot) { return kAnchor + periodsNs(slot + 3); }

// One full-canvas sourceless solid layer (resolveLayers' hasFillColor branch
// paints exactly fillColor, so the slot holds that colour and nothing else).
CompositorRenderPlan solidPlan(const std::string& id, std::uint32_t argb, int width = 1920, int height = 1080) {
  CompositorRenderPlan plan;
  plan.renderPlanId = id;
  plan.width = width;
  plan.height = height;
  plan.skipCpuReadback = true;
  CompositorRenderPlanLayer layer;
  layer.layerId = "solid:" + id;
  layer.kind = "solid";
  layer.rect = {0.f, 0.f, 1.f, 1.f};
  layer.order = 0;
  layer.hasFillColor = true;
  char hex[16];
  std::snprintf(hex, sizeof(hex), "#%06X", argb & 0xFFFFFFu);
  layer.fillColor = hex;
  plan.layers.push_back(layer);
  return plan;
}

// The pixel at (x, y) of a global IOSurface, as a little-endian BGRA load. 0 if
// the id resolves to nothing.
std::uint32_t surfacePixel(std::uint32_t iosurfaceId, int x, int y) {
  IOSurfaceRef surface = IOSurfaceLookup(iosurfaceId);
  if (!surface) return 0;
  IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
  const auto* base = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(surface));
  const auto* p = base + static_cast<std::size_t>(y) * IOSurfaceGetBytesPerRow(surface) + static_cast<std::size_t>(x) * 4;
  const std::uint32_t px = std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) |
                           (std::uint32_t{p[3]} << 24);
  IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
  CFRelease(surface);
  return px;
}
std::uint32_t surfaceCenter(std::uint32_t iosurfaceId) {
  IOSurfaceRef surface = IOSurfaceLookup(iosurfaceId);
  if (!surface) return 0;
  const int w = static_cast<int>(IOSurfaceGetWidth(surface)), h = static_cast<int>(IOSurfaceGetHeight(surface));
  CFRelease(surface);
  return surfacePixel(iosurfaceId, w / 2, h / 2);
}

std::uint64_t exportedOf(ICompositor& c) {
  auto buffer = MetalProgramBufferTestAccess::of(c);
  return buffer ? MetalProgramBufferTestAccess::displayExported(*buffer) : 0;
}

// Gate on, depth 3, 1920x1080, every buffer on a ManualDeliveryClock.
#define BUFFERED_OR_SKIP(c, clockScope)       \
  GateEnvGuard env;                           \
  ManualClockScope clockScope;                \
  COMPOSITOR_OR_SKIP(c);                      \
  setenv(kGate, "1", 1);                      \
  c->configureProgramBuffer(3);               \
  c->prepareProgramBuffer(1920, 1080);        \
  ASSERT_NE(clockScope.clock, nullptr);       \
  ASSERT_NE(MetalProgramBufferTestAccess::of(*c), nullptr)

}  // namespace

TEST(MetalProgramBufferOutputs, QaCounterIsOffUnlessTheEnvIsExactlyOne) {
  QaEnvGuard env;
  for (const char* value : {static_cast<const char*>(nullptr), "true", "0", "1 "}) {
    if (value) setenv(kQa, value, 1); else unsetenv(kQa);
    COMPOSITOR_OR_SKIP(c);
    const auto frame = c->render(clearPlan("qa-off"), {});
    ASSERT_NE(frame.sharedTexture.iosurfaceId, 0u);
    const auto row = surfaceRow(frame, 16);
    ASSERT_FALSE(row.empty());
    EXPECT_EQ(pixelAt(row, 26), 0xFF0C1118u) << "env " << (value ? value : "(unset)");
    EXPECT_TRUE(lightCells(row, 1920).empty());
  }
  // Latched at creation: setting the switch after the compositor exists does nothing.
  unsetenv(kQa);
  COMPOSITOR_OR_SKIP(c);
  setenv(kQa, "1", 1);
  const auto frame = c->render(clearPlan("qa-late"), {});
  const auto row = surfaceRow(frame, 16);
  ASSERT_FALSE(row.empty());
  EXPECT_EQ(pixelAt(row, 26), 0xFF0C1118u);
}

TEST(MetalProgramBufferOutputs, QaCounterPaintsTheProgramTickWithItsComplementRow) {
  QaEnvGuard env;
  setenv(kQa, "1", 1);
  COMPOSITOR_OR_SKIP(c);
  ProgramFrame frame;
  for (int i = 0; i < 3; ++i) frame = c->render(fullTickPlan("qa-tick"), {});
  ASSERT_EQ(frame.programTick, 3);
  const std::set<int> three{0, 2, 3, 35};
  EXPECT_EQ(lightCells(surfaceRow(frame, 16), 1920), three);
  EXPECT_EQ(lightCells(surfaceRow(frame, 1064), 1920), allExcept(three));
  // The tick, not the render count: slot 9 skips ticks 4..9, so this render is tick 10 (0b1010)
  // while it is only the fourth render.
  c->setProgramProductionTiming(9, steadyNowNs());
  frame = c->render(fullTickPlan("qa-tick"), {});
  ASSERT_EQ(frame.programTick, 10);
  ASSERT_EQ(frame.frameNumber, 4);
  EXPECT_EQ(lightCells(surfaceRow(frame, 16), 1920), (std::set<int>{0, 3, 5, 35}));
  EXPECT_TRUE(lightCells(surfaceRow(frame, 40), 1920).empty()) << "nothing below the band";
  // Program pass only: the monitor passes carry no counter.
  const auto preview = c->renderPreview(fullTickPlan("qa-preview"), {});
  ASSERT_NE(preview.iosurfaceId, 0u);
  ASSERT_GE(preview.width, 144);
  ASSERT_GE(preview.height, 64);
  EXPECT_TRUE(lightCells(surfaceRow(preview, 16), preview.width).empty()) << "preview pass";
  const auto multiview = c->renderMultiview(fullTickPlan("qa-multiview"), {});
  ASSERT_NE(multiview.iosurfaceId, 0u);
  ASSERT_GE(multiview.width, 144);
  ASSERT_GE(multiview.height, 64);
  EXPECT_TRUE(lightCells(surfaceRow(multiview, 16), multiview.width).empty()) << "multiview pass";
}

TEST(MetalProgramBufferOutputs, QaCounterTravelsWithTheDeliveredSlot) {
  QaEnvGuard env;
  setenv(kQa, "1", 1);
  ManualClockScope clockScope;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_NE(clockScope.clock, nullptr);
  const std::int64_t anchor = ManualDeliveryClock::kStartNs + 20'000'000;
  for (int s = 0; s < 3; ++s) renderTimed(*c, plainPlan("qa-slot"), s, anchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  // One deadline at a time (depth 3, anchor 1'020'000'000): one jump past all three
  // would expire slots 1 and 2 before the delivery thread reaches them (a late
  // frame is never delivered late), which the plan's single advance did.
  const std::int64_t deadlines[3] = {1'070'000'000, 1'086'666'667, 1'103'333'334};
  for (int i = 0; i < 3; ++i)
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadlines[i], static_cast<std::uint64_t>(i) + 1));
  ASSERT_EQ(c->programBufferDiagnostics().underruns, 0u);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  ASSERT_NE(buffer, nullptr);
  const std::set<int> expected[3] = {{0, 2, 35}, {0, 3, 35}, {0, 2, 3, 35}};
  ProgramFrame f;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(c->takeDeliveredProgramFrame(f, 0)) << "take " << i;
    EXPECT_EQ(f.programTick, i + 1);
    EXPECT_EQ(lightCells(MetalProgramBufferTestAccess::bgraRow(*buffer, f.productionSlot, 16), 1920), expected[i])
        << "slot " << f.productionSlot;
  }
}

// ── Task 3: display export ──────────────────────────────────────────────────

// Production path: render -> delivery thread (Display lease at Deliver) ->
// export thread (blit to the display surface) -> latestDeliveredProgramFrame,
// which MediaCore's buffered branch publishes as the Program monitor surface.
TEST(MetalProgramBufferOutputs, LatestIsTheNewestDisplayCompleteFrameOnItsOwnSurface) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  const std::uint32_t display = MetalProgramBufferTestAccess::displaySurfaceId(*buffer);
  ASSERT_NE(display, 0u);
  // An untimed render goes to program_ (G1): a different surface.
  const auto untimed = renderTimed(*c, solidPlan("untimed", kBlue), -1, 0);
  ASSERT_NE(untimed.sharedTexture.iosurfaceId, 0u);
  EXPECT_NE(untimed.sharedTexture.iosurfaceId, display) << "program_ is not the display surface";
  renderTimed(*c, solidPlan("s0", kRed), 0, kAnchor);
  renderTimed(*c, solidPlan("s1", kGreen), 1, kAnchor);
  renderTimed(*c, solidPlan("s2", kBlue), 2, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  ProgramFrame latest;
  EXPECT_FALSE(c->latestDeliveredProgramFrame(latest)) << "nothing delivered yet";
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, 1'070'000'000, 1));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; }));
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 1);
  EXPECT_EQ(latest.productionSlot, 0);
  EXPECT_EQ(latest.sharedTexture.iosurfaceId, display);
  EXPECT_EQ(latest.sharedTexture.width, 1920);
  EXPECT_EQ(latest.sharedTexture.height, 1080);
  EXPECT_EQ(latest.sharedTexture.format, "B8G8R8A8_UNORM");
  EXPECT_EQ(latest.sharedTexture.frameNumber, latest.frameNumber);
  EXPECT_EQ(latest.timelineTimestamp100ns, 10'700'000);
  EXPECT_EQ(surfaceCenter(display), kRed);
  // The export is held: sequence 2 waits in it, and sequence 3 finds it busy.
  GateGuard hold{MetalProgramBufferTestAccess::holdDisplayExport(*buffer)};
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, 1'086'666'667, 2));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, 1'103'333'334, 3));
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 1) << "latest follows the DISPLAYED frame, not the newest delivered";
  EXPECT_EQ(c->programBufferDiagnostics().displayBusy, 1u) << "sequence 3 was refused while 2 was held";
  hold.release();
  hold.release = nullptr;
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 2; }));
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 2);
  EXPECT_EQ(surfaceCenter(display), kGreen);
  // take() is unchanged: every delivered frame, once, with no display surface.
  for (int i = 1; i <= 3; ++i) {
    ProgramFrame f;
    ASSERT_TRUE(c->takeDeliveredProgramFrame(f, 0)) << "take " << i;
    EXPECT_EQ(f.deliverySequence, i);
    EXPECT_EQ(f.sharedTexture.iosurfaceId, 0u);
  }
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.displayExported, 2u);
  EXPECT_EQ(d.displayExportFailures, 0u);
}

// Review Focus 1 and 2, constraint 3: a display export held for 30 paced slots
// keeps its slot's pixels (the Display lease pins it) and never makes render
// refuse. Production path: render -> delivery -> export, observed through
// ICompositor diagnostics and the display surface.
TEST(MetalProgramBufferOutputs, AHeldDisplayExportKeepsItsPixelsAndNeverStarvesRender) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  const std::uint32_t display = MetalProgramBufferTestAccess::displaySurfaceId(*buffer);
  GateGuard hold{MetalProgramBufferTestAccess::holdDisplayExport(*buffer)};
  // Paced like the render loop: slot s renders at its production time, which at
  // depth 3 is slot s-3's deadline. Nothing is taken.
  for (int s = 0; s <= 30; ++s) {
    if (s >= 3) ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, kAnchor + periodsNs(s), static_cast<std::uint64_t>(s) - 2));
    renderTimed(*c, solidPlan("paced", s == 0 ? kRed : (s % 2 ? kGreen : kBlue)), s, kAnchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
  }
  for (int s = 28; s <= 30; ++s)
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s), static_cast<std::uint64_t>(s) + 1));
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.produced, 31u) << "every render was admitted: the held slot never starved render";
  EXPECT_EQ(d.delivered, 31u);
  EXPECT_EQ(d.underruns, 0u);
  EXPECT_EQ(d.overflows, 26u) << "the FIFO (capacity 5) dropped 26 untaken frames, nothing else overflowed";
  EXPECT_EQ(d.displayBusy, 30u) << "every later delivery found the export busy";
  EXPECT_EQ(d.displayExported, 0u);
  hold.release();
  hold.release = nullptr;
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; }));
  EXPECT_EQ(surfaceCenter(display), kRed) << "the leased slot was never rewritten";
  EXPECT_EQ(c->programBufferDiagnostics().occupancy, 0) << "the export released its Display lease";
}

// Lease invariant at stop: a held export is abandoned by finishStop (bounded),
// its Display lease released (occupancy 0), and a hold released afterwards
// touches nothing freed (ASan run). Production path: stopProgramDelivery.
TEST(MetalProgramBufferOutputs, StopWithTheDisplayExportHeldIsBounded) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  auto release = MetalProgramBufferTestAccess::holdDisplayExport(*buffer);
  buffer.reset();
  renderTimed(*c, solidPlan("stop", kRed), 0, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 1));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  auto stopped = std::async(std::launch::async, [&] { c->stopProgramDelivery(); });
  const bool bounded = eventually([&] {
    return stopped.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  }, std::chrono::seconds(5));
  if (!bounded) release();  // let the stop finish before the test unwinds
  ASSERT_TRUE(bounded) << "stop waited on a held display export";
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "stopped");
  EXPECT_EQ(d.occupancy, 0) << "the abandoned export released its Display lease";
  EXPECT_EQ(d.displayExported, 0u);
  EXPECT_EQ(d.displayExportFailures, 0u) << "an export abandoned at stop is not a failure";
  release();  // after the stop: touches only what the closure keeps alive
}

// A failed export keeps the previous displayed frame, releases its lease and
// stays enabled. Production path: render -> delivery -> export.
TEST(MetalProgramBufferOutputs, AFailedDisplayExportKeepsThePreviousFrameAndStaysEnabled) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  const std::uint32_t display = MetalProgramBufferTestAccess::displaySurfaceId(*buffer);
  renderTimed(*c, solidPlan("s0", kRed), 0, kAnchor);
  renderTimed(*c, solidPlan("s1", kGreen), 1, kAnchor);
  renderTimed(*c, solidPlan("s2", kBlue), 2, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; }));
  MetalProgramBufferTestAccess::failNextDisplayExport(*buffer);
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(1), 2));
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().displayExportFailures == 1; }));
  ProgramFrame latest;
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 1) << "a failed export never becomes the displayed frame";
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(2), 3));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 2; })) << "the export stays enabled";
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 3);
  EXPECT_EQ(surfaceCenter(display), kBlue);
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.displayBusy, 0u) << "the failed export went idle";
  EXPECT_EQ(d.occupancy, 0) << "every slot is Free again: the failed export released its Display lease";
  EXPECT_EQ(d.underruns, 0u) << "an output failure never touches Program delivery";
}

// Lease invariant across a resize: the retiring generation's held export is
// abandoned by its finishStop (on the retirer), so the generation retires; the
// new generation exports to its OWN display surface; the counters are
// cumulative. Production path: render (resize swap) -> retirer -> ICompositor.
TEST(MetalProgramBufferOutputs, AResizeRetiresAHeldDisplayExportAndTheNewGenerationExportsToItsOwnSurface) {
  GateEnvGuard env;
  GenerationClockScope clocks;
  COMPOSITOR_OR_SKIP(c);
  setenv(kGate, "1", 1);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  std::weak_ptr<corevideo::compositor::MetalProgramBuffer> gen1 = MetalProgramBufferTestAccess::of(*c);
  ASSERT_FALSE(gen1.expired());
  const std::uint32_t display1 = MetalProgramBufferTestAccess::displaySurfaceId(*gen1.lock());
  for (int s = 0; s < 3; ++s) {
    clocks.advanceAll(kAnchor + periodsNs(s));
    renderTimed(*c, solidPlan("gen-1", kRed), s, kAnchor);
  }
  ASSERT_TRUE(gpuDone(*c, 3));
  ASSERT_TRUE(advanceAndDecide(*c, clocks, deadline3(0), 1));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; }));
  auto release = MetalProgramBufferTestAccess::holdDisplayExport(*gen1.lock());
  GateGuard releaseOnExit{release};
  renderTimed(*c, solidPlan("gen-1", kRed), 3, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 4));
  ASSERT_TRUE(advanceAndDecide(*c, clocks, deadline3(1), 2));  // sequence 2 waits in the held export
  renderTimed(*c, solidPlan("gen-2", kGreen, 1280, 720), 4, kAnchor);  // starts the resize (refused)
  ASSERT_TRUE(eventually([&] { return MetalProgramBufferTestAccess::resizePrepared(*c); }));
  for (int s = 5; s <= 8; ++s) renderTimed(*c, solidPlan("gen-2", kGreen, 1280, 720), s, kAnchor);  // 5 swaps
  ASSERT_EQ(c->programBufferDiagnostics().generation, 2u);
  ASSERT_TRUE(eventually([&] { return gen1.expired(); })) << "the held export kept generation 1 from retiring";
  auto gen2 = MetalProgramBufferTestAccess::of(*c);
  const std::uint32_t display2 = MetalProgramBufferTestAccess::displaySurfaceId(*gen2);
  ASSERT_NE(display2, 0u);
  EXPECT_NE(display2, display1) << "each generation has its own display surface";
  ASSERT_TRUE(gpuDone(*c, 4));
  for (int s = 2; s <= 8; ++s) {  // 2, 3 (lost at the stop) and 4 (refused) are GenerationChange misses
    ASSERT_TRUE(advanceAndDecide(*c, clocks, deadline3(s), static_cast<std::uint64_t>(s) + 1)) << s;
    if (s >= 5) ASSERT_TRUE(eventually([&] { return exportedOf(*c) == static_cast<std::uint64_t>(s) - 4; })) << s;
  }
  ProgramFrame latest;
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 6);
  EXPECT_EQ(latest.sharedTexture.iosurfaceId, display2);
  EXPECT_EQ(latest.sharedTexture.width, 1280);
  EXPECT_EQ(surfaceCenter(display2), kGreen);
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.displayExported, 5u) << "generation 1's one export + generation 2's four: cumulative";
  EXPECT_EQ(d.displayExportFailures, 0u);
  EXPECT_EQ(d.displayBusy, 0u);
  EXPECT_EQ(d.missGenerationChange, 3u);
}

// The anti-goal (spec 1, constraint 2): with the buffer on, no tap reads the
// LIVE render target during an admitted render, even for a caller that forgot
// the buffered rule (a full tick asking for the full-res readback). Production
// path: ICompositor::render as MediaCore calls it for a non-videoOnly tick (G4).
// Tasks 9 and 11 extend it to the encoder and the camera.
TEST(MetalProgramBufferOutputs, NoEnabledOutputReadsTheLiveTargetWhenBuffered) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto plan = plainPlan("forgot-the-rule");
  plan.skipCpuReadback = false;
  plan.fullProgramReadback = true;
  for (int s = 0; s < 3; ++s) renderTimed(*c, plan, s, kAnchor);
  ASSERT_EQ(c->programBufferDiagnostics().produced, 3u) << "all three renders were admitted";
  const auto reads = corevideo::compositor::bufferedLiveReadsForTest(*c);
  EXPECT_EQ(reads.preview, 0u);
  EXPECT_EQ(reads.fullRes, 0u);
}

#endif
