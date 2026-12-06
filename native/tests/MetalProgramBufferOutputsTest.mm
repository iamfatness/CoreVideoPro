// Stage 2 adapter tests for the macOS Program buffer (outputs, verifiers).
// Task 1: the QA Program counter (COREVIDEO_QA_PROGRAM_COUNTER=1), a QA-only
// picture painted into the Program pass that identifies the Program TICK.
// Task 3: the display export (the shell's Program monitor surface follows
// DELIVERED slots under a Display lease) and the anti-goal test (no enabled
// output reads the live render target while buffered).
// Task 4: no GPU wait on the render thread while buffered; the monitor passes
// encode on their own queue, bounded and skipped (never waited) when full.
// Task 5: the multiview PGM cell samples the DELIVERED slot under a Monitor
// lease taken at Deliver (MediaCore's marker layer).
//
// Expected cell sets are derived here from the documented bit rule (cells 0 and
// 35 light, cells 1 and 34 dark, cell c in 2..33 is bit c-2 of the tick), never
// by calling the pattern code the compositor uses.

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <IOSurface/IOSurface.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <atomic>
#include <set>
#include <thread>
#include <vector>

#include "MetalMonitorTestSupport.h"
#include "modules/PixelBufferVideoFrame.h"

#include <array>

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

// ── Task 4 helpers ───────────────────────────────────────────────────────────

namespace cc = corevideo::compositor;

using cc::MonitorPass;
constexpr auto kMultiview = MonitorPass::Multiview;
constexpr auto kPreview = MonitorPass::Preview;
constexpr auto kSheet = MonitorPass::Sheet;

bool waitForMonitorSubmission(ICompositor& c, MonitorPass pass, std::uint64_t count) {
  return eventually([&] { return cc::metalMonitorSubmissionsForTest(c, pass) >= count; });
}
ProgramFrameSharedTexture completedMonitor(ICompositor& c, MonitorPass pass, std::uint64_t count) {
  return corevideo::testing::waitForMetalMonitorPublication(c, pass, count);
}

CompositorRenderPlan monitorPlan(const std::string& id, std::uint32_t argb) {
  return solidPlan(id, argb, 1280, 720);
}

// A CPU BGRA source (64x36, one colour), so every pass samples the upload ring.
VideoFrame bgraSource(const std::string& id, std::array<std::uint8_t, 3> bgr, std::int64_t frameId) {
  VideoFrame frame;
  frame.participantId = id;
  frame.width = 64;
  frame.height = 36;
  frame.frameId = frameId;
  auto pixels = std::make_shared<std::vector<std::uint8_t>>(64u * 36u * 4u);
  for (std::size_t i = 0; i < pixels->size(); i += 4) {
    (*pixels)[i] = bgr[0];
    (*pixels)[i + 1] = bgr[1];
    (*pixels)[i + 2] = bgr[2];
    (*pixels)[i + 3] = 0xff;
  }
  frame.pixels = std::move(pixels);
  frame.pixelWidth = 64;
  frame.pixelHeight = 36;
  frame.pixelStride = 64 * 4;
  return frame;
}

CompositorRenderPlan sourcePlan(const std::string& id, const std::string& participant, int width, int height) {
  CompositorRenderPlan plan;
  plan.renderPlanId = id;
  plan.width = width;
  plan.height = height;
  plan.skipCpuReadback = true;
  plan.layers.push_back(solidLayer(participant));
  return plan;
}

// ── Task 5 helpers ───────────────────────────────────────────────────────────

constexpr std::uint32_t kClear = 0xFF0C1118u;  // the compositor's clear colour (0.047, 0.067, 0.094)

// The plan shape MediaCore::buildMultiviewRenderPlan emits for the buffered PGM
// cell (MediaCore.cpp, `programBufferFrames() > 0` branch): one marker layer,
// id "multiview-pgm:buffer-cell", rect = the PGM cell, clip = the same rect,
// borderStyle "none", order 0. Here the cell is the top-right quarter of a
// 1280x720 multiview, so its centre is pixel (960, 180).
CompositorRenderPlan pgmMarkerPlan() {
  CompositorRenderPlan plan;
  plan.renderPlanId = "multiview:pgmPvwTop:0";
  plan.width = 1280;
  plan.height = 720;
  plan.skipCpuReadback = true;
  CompositorRenderPlanLayer marker;
  marker.layerId = "multiview-pgm:buffer-cell";
  marker.rect = {0.5f, 0.f, 0.5f, 0.5f};
  marker.hasClipRect = true;
  marker.clipRect = marker.rect;
  marker.order = 0;
  marker.borderStyle = "none";
  plan.layers.push_back(marker);
  return plan;
}

std::uint64_t monitorSequenceOf(ICompositor& c) {
  auto buffer = MetalProgramBufferTestAccess::of(c);
  return buffer ? MetalProgramBufferTestAccess::monitorSequence(*buffer) : 0;
}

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
  c->renderPreview(fullTickPlan("qa-preview"), {});
  const auto preview = completedMonitor(*c, kPreview, 1);
  ASSERT_NE(preview.iosurfaceId, 0u);
  ASSERT_GE(preview.width, 144);
  ASSERT_GE(preview.height, 64);
  EXPECT_TRUE(lightCells(surfaceRow(preview, 16), preview.width).empty()) << "preview pass";
  c->renderMultiview(fullTickPlan("qa-multiview"), {});
  const auto multiview = completedMonitor(*c, kMultiview, 1);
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
  // Task 5: the Monitor lease keeps the newest delivered slot (30); a leaked
  // Display lease would pin slot 0 as well.
  EXPECT_EQ(c->programBufferDiagnostics().occupancy, 1) << "the export released its Display lease";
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
  EXPECT_EQ(d.leaseOverReleases, 0u) << "stop: every lease released exactly once";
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
  // Only the Monitor lease (Task 5) on the newest delivered slot remains; a
  // leaked Display lease would pin slot 1 as well.
  EXPECT_EQ(d.occupancy, 1) << "the failed export released its Display lease";
  EXPECT_EQ(d.underruns, 0u) << "an output failure never touches Program delivery";
  EXPECT_EQ(d.leaseOverReleases, 0u) << "a failed export: its lease released exactly once";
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
  EXPECT_EQ(d.leaseOverReleases, 0u) << "resize: every lease of both generations released exactly once";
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

// ── Task 4: no GPU wait on the render thread when buffered ──────────────────

// Production path: ICompositor::render / renderMultiview / renderPreview, in the
// order MediaCore::renderSyntheticTick calls them, from one (helper) thread.
// The monitor queue is held: a pass that waited would never return.
TEST(MetalProgramBufferOutputs, MonitorPassesNeverWaitOnTheGpuWhenBuffered) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto& clock = *clockScope.clock;
  GateGuard monitors{cc::stallMetalMonitorQueueForTest(*c)};
  ASSERT_TRUE(static_cast<bool>(monitors.release));
  std::atomic<bool> done{false}, paced{true};
  std::thread tick([&] {
    for (int i = 0; i < 10; ++i) {
      // Paced like the render loop (capacity 10 at depth 3): slot i renders at its
      // production time, which is slot i-3's deadline. Program is on its own queue.
      if (i >= 3) {
        paced = paced && gpuDone(*c, static_cast<std::uint64_t>(i));
        paced = paced && advanceAndDeliver(*c, clock, kAnchor + periodsNs(i), static_cast<std::uint64_t>(i) - 2);
      }
      renderTimed(*c, solidPlan("program", kRed), i, kAnchor);
      c->renderMultiview(monitorPlan("multiview", kGreen), {});
      c->renderPreview(monitorPlan("preview", kBlue), {});
      c->renderSourceSheet(monitorPlan("sources", kRed), {});
      if (i == 0) {
        for (const auto pass : {kMultiview, kPreview, kSheet})
          paced = paced && waitForMonitorSubmission(*c, pass, 1);
      }
    }
    done = true;
  });
  const bool returned = eventually([&] { return done.load(); }, std::chrono::milliseconds(5000));
  if (!returned) monitors.release();  // unblock a waiting tick before the join
  tick.join();
  ASSERT_TRUE(returned) << "a monitor pass waited on the held monitor queue";
  ASSERT_TRUE(paced.load());
  EXPECT_EQ(cc::metalRenderThreadGpuWaitsForTest(*c), 0u);
  // Each monitor has one GPU submission and one replaceable pending job.
  const auto perKind = cc::kMetalMonitorInflightPerKind + cc::kMetalMonitorPendingLimit;
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.monitorPassesSkippedMultiview, 10u - perKind);
  EXPECT_EQ(d.monitorPassesSkippedPreview, 10u - perKind);
  EXPECT_EQ(d.monitorPassesSkippedSheet, 10u - perKind);
  EXPECT_EQ(cc::metalMonitorPassesSkippedForTest(*c), 30u - 3 * perKind);
  EXPECT_EQ(d.renderThreadGpuWaits, 0u) << "published, and 0 while buffered";
  EXPECT_EQ(d.produced, 10u) << "every Program render was admitted";
  monitors.release();
  monitors.release = nullptr;
  EXPECT_TRUE(gpuDone(*c, 10)) << "every Program slot completed (Program is on the other queue)";
  EXPECT_TRUE(cc::waitForMonitorPassesForTest(*c, 3 * perKind, kGpuTimeoutMs));
}

// G3: with every ring slot still being read (Program GPU held, monitor queue
// held), an upload takes the scratch fallback instead of waiting, and the
// delivered slot of the last tick still shows that tick's source pixels.
// Production path: render + renderMultiview with a CPU source, then delivery.
TEST(MetalProgramBufferOutputs, AFullSourceRingFallsBackToAScratchUploadNotAWait) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  GateGuard monitors{cc::stallMetalMonitorQueueForTest(*c)};
  GateGuard program{MetalProgramBufferTestAccess::holdGpu(*buffer)};
  const auto colour = [](int k) { return std::array<std::uint8_t, 3>{std::uint8_t(30 + 20 * k), std::uint8_t(200 - 10 * k), 90}; };
  const auto scratchBefore = c->sourceTexStats().scratchUploads;
  for (int k = 0; k < 6; ++k) {
    const std::vector<VideoFrame> frames{bgraSource("ring", colour(k), k + 1)};
    c->setProgramProductionTiming(k, kAnchor);
    c->render(sourcePlan("program", "ring", 1920, 1080), frames);
    c->renderMultiview(sourcePlan("multiview", "ring", 1280, 720), frames);
  }
  EXPECT_EQ(cc::metalSourceRingForTest(*c, "ring").ringWaits, 0u) << "an upload waited for the GPU";
  EXPECT_GE(c->sourceTexStats().scratchUploads, scratchBefore + 1) << "the full ring took the scratch fallback";
  EXPECT_EQ(cc::metalRenderThreadGpuWaitsForTest(*c), 0u);
  program.release();
  program.release = nullptr;
  monitors.release();
  monitors.release = nullptr;
  ASSERT_TRUE(gpuDone(*c, 6));
  for (int s = 0; s < 6; ++s)
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s), static_cast<std::uint64_t>(s) + 1)) << s;
  const auto last = colour(5);
  const std::uint32_t expected = 0xFF000000u | (std::uint32_t{last[2]} << 16) | (std::uint32_t{last[1]} << 8) | last[0];
  EXPECT_EQ(MetalProgramBufferTestAccess::centerPixel(*buffer, 5), expected) << "the last tick's own source pixels";
}

// G3, the other source-ring wait: a slot whose reader fence is full (eight
// command buffers still sampling the same held frame) is not waited on either;
// the pass takes the scratch fallback. Every Program pass is held on the GPU.
// Production path: render with a CPU source whose frame does not advance.
TEST(MetalProgramBufferOutputs, AFullReaderFenceFallsBackToAScratchUploadNotAWait) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  std::vector<std::function<void()>> holds;
  struct ReleaseAll {
    std::vector<std::function<void()>>& holds;
    ~ReleaseAll() {
      for (auto& h : holds) h();
    }
  } releaseOnExit{holds};
  const std::vector<VideoFrame> frames{bgraSource("held", {10, 120, 230}, 1)};  // one frame, never advancing
  const auto scratchBefore = c->sourceTexStats().scratchUploads;
  for (int k = 0; k < 9; ++k) {  // capacity 10 at depth 3: every render is admitted
    holds.push_back(MetalProgramBufferTestAccess::holdGpu(*buffer));
    c->setProgramProductionTiming(k, kAnchor);
    c->render(sourcePlan("program", "held", 1920, 1080), frames);
  }
  EXPECT_EQ(c->programBufferDiagnostics().produced, 9u);
  EXPECT_EQ(cc::metalSourceRingForTest(*c, "held").ringWaits, 0u) << "a full reader fence waited for the GPU";
  EXPECT_GE(c->sourceTexStats().scratchUploads, scratchBefore + 1) << "the ninth reader took the scratch fallback";
  EXPECT_EQ(cc::metalRenderThreadGpuWaitsForTest(*c), 0u);
  for (auto& h : holds) h();
  holds.clear();
  ASSERT_TRUE(gpuDone(*c, 9));
  EXPECT_EQ(MetalProgramBufferTestAccess::centerPixel(*buffer, 8), 0xFFE6780Au) << "the scratch-drawn slot shows the source";
}

// With the default Program-buffer gate, a hold on the Program queue cannot
// stall the monitor caller or prevent the monitors from completing on their own.
TEST(MetalProgramBufferOutputs, GateOffKeepsMonitorGpuWorkOffTheProgramQueue) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  c->configureProgramBuffer(3);
  c->prepareProgramBuffer(1920, 1080);
  ASSERT_TRUE(renderTimed(*c, plainPlan("program"), 0, steadyNowNs()).gpuComposed);
  const auto waitsBeforeMonitors = cc::metalRenderThreadGpuWaitsForTest(*c);
  GateGuard queue{cc::stallMetalCompositorQueueForTest(*c)};
  ASSERT_TRUE(static_cast<bool>(queue.release));
  std::atomic<bool> done{false};
  std::thread pass([&] {
    c->renderMultiview(monitorPlan("multiview", kGreen), {});
    c->renderPreview(monitorPlan("preview", kBlue), {});
    c->renderSourceSheet(monitorPlan("sources", kRed), {});
    done = true;
  });
  const bool returnedWhileHeld = eventually([&] { return done.load(); }, std::chrono::milliseconds(750));
  const bool completedWhileHeld = returnedWhileHeld && cc::waitForMonitorPassesForTest(*c, 3, 750);
  queue.release();
  queue.release = nullptr;
  pass.join();
  EXPECT_TRUE(returnedWhileHeld) << "a gate-off monitor caller waited on the held Program GPU queue";
  EXPECT_TRUE(completedWhileHeld) << "Preview, Multiview and the source sheet complete independently";
  EXPECT_EQ(cc::metalRenderThreadGpuWaitsForTest(*c), waitsBeforeMonitors);
}

// ── Task 5: the multiview PGM cell samples the delivered frame ─────────────

// Production path: render -> delivery thread (Monitor lease at Deliver) ->
// renderMultiview with the marker plan MediaCore emits -> the multiview surface.
TEST(MetalProgramBufferOutputs, PgmCellShowsTheDeliveredFrameNotTheProducedOne) {
  BUFFERED_OR_SKIP(c, clockScope);
  renderTimed(*c, solidPlan("s0", kRed), 0, kAnchor);
  renderTimed(*c, solidPlan("s1", kGreen), 1, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 2));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, 1'070'000'000, 1));  // slot 1 (green) is rendered, not due
  c->renderMultiview(pgmMarkerPlan(), {});
  auto mv = completedMonitor(*c, kMultiview, 1);
  ASSERT_NE(mv.iosurfaceId, 0u);
  EXPECT_EQ(surfacePixel(mv.iosurfaceId, 960, 180), kRed) << "the DELIVERED slot, although green is already rendered";
  EXPECT_EQ(surfacePixel(mv.iosurfaceId, 320, 540), kClear) << "outside the cell";
  EXPECT_EQ(monitorSequenceOf(*c), 1u);
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, 1'086'666'667, 2));
  c->renderMultiview(pgmMarkerPlan(), {});
  mv = completedMonitor(*c, kMultiview, 2);
  EXPECT_EQ(surfacePixel(mv.iosurfaceId, 960, 180), kGreen);
  EXPECT_EQ(monitorSequenceOf(*c), 2u);
  // Lease invariant at stop: finishStop releases the held Monitor lease.
  c->stopProgramDelivery();
  EXPECT_EQ(c->programBufferDiagnostics().occupancy, 0) << "the Monitor lease outlived the stop";
  EXPECT_EQ(c->programBufferDiagnostics().leaseOverReleases, 0u) << "stop: released exactly once";
}

// Review Focus 1, review round 1 (R-B1): a monitor pass in flight (its queue
// held) keeps the slot it samples although 29 deliveries move the Monitor
// lease past it: that slot stays pinned by its reader (30 paced deliveries
// later the pass still draws its pixels), at most kMonitorSlotPins slots are
// ever pinned (every render admitted, no underrun), and when the read ends its
// lease is released exactly once. Production path: render +
// renderMultiview(marker) as MediaCore calls them, then delivery.
TEST(MetalProgramBufferOutputs, AMonitorReadThatOutlivesManyDeliveriesKeepsItsSlotAndReleasesOnce) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  for (int s = 0; s < 3; ++s) renderTimed(*c, solidPlan("first", s == 0 ? kRed : kBlue), s, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; }));
  // The Monitor reader must be the only pin on delivery 1 after delivery
  // moves on. Hold delivery 2's Display export to make the extra lease at
  // the final delivery deterministic without protecting the reader's slot.
  GateGuard display{MetalProgramBufferTestAccess::holdDisplayExport(*buffer)};
  GateGuard monitors{cc::stallMetalMonitorQueueForTest(*c)};
  EXPECT_EQ(c->renderMultiview(pgmMarkerPlan(), {}).iosurfaceId, 0u);
  ASSERT_TRUE(waitForMonitorSubmission(*c, kMultiview, 1));  // sequence 1 is now pinned
  for (int s = 3; s <= 32; ++s) {  // 30 more slots, paced; deliveries 2..30
    if (s > 3) {
      ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s - 3), static_cast<std::uint64_t>(s) - 2));
      EXPECT_EQ(monitorSequenceOf(*c), static_cast<std::uint64_t>(s) - 2) << "the lease follows every delivery";
      EXPECT_EQ(MetalProgramBufferTestAccess::monitorPinnedSlots(*buffer), corevideo::core::kMonitorSlotPins)
          << "the newest slot plus the one the read samples";
    }
    renderTimed(*c, solidPlan("paced", s % 2 ? kGreen : kBlue), s, kAnchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
  }
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.produced, 33u) << "every render was admitted";
  EXPECT_EQ(d.underruns, 0u);
  EXPECT_EQ(d.monitorReadBusy, 1u) << "only delivery 2 found the read in flight on the newest slot";
  monitors.release();
  monitors.release = nullptr;
  const auto mv = completedMonitor(*c, kMultiview, 1);
  EXPECT_EQ(surfacePixel(mv.iosurfaceId, 960, 180), kRed) << "the slot under the read was never rewritten";
  EXPECT_EQ(MetalProgramBufferTestAccess::monitorPinnedSlots(*buffer), 1) << "the read's last end released its slot";
  for (int s = 30; s <= 32; ++s)  // the three frames still waiting
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s), static_cast<std::uint64_t>(s) + 1));
  EXPECT_EQ(monitorSequenceOf(*c), 33u);
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.displayBusy, 31u) << "deliveries 3 through 33 skipped the held export";
  EXPECT_EQ(d.occupancy, 2) << "delivery 2's Display lease and the newest Monitor lease";
  display.release();
  display.release = nullptr;
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 2; })) << "the Display lease ended";
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.occupancy, 1) << "only the newest slot's Monitor lease is left";
  EXPECT_EQ(d.leaseOverReleases, 0u) << "released exactly once";
}

// Constraint 3 with both optional pins at once: a held display export AND a
// monitor read in flight for 30 paced slots never make render refuse.
TEST(MetalProgramBufferOutputs, AHeldDisplayExportAndAMonitorReadNeverStarveRender) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  for (int s = 0; s < 3; ++s) renderTimed(*c, solidPlan("first", kRed), s, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  GateGuard hold{MetalProgramBufferTestAccess::holdDisplayExport(*buffer)};
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));  // pinned by Display and Monitor
  GateGuard monitors{cc::stallMetalMonitorQueueForTest(*c)};
  c->renderMultiview(pgmMarkerPlan(), {});
  ASSERT_TRUE(waitForMonitorSubmission(*c, kMultiview, 1));
  for (int s = 3; s <= 32; ++s) {
    if (s > 3) ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s - 3), static_cast<std::uint64_t>(s) - 2));
    renderTimed(*c, solidPlan("paced", kGreen), s, kAnchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
  }
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.produced, 33u) << "Display + 2 Monitor pins held throughout: render never refused (budget)";
  EXPECT_EQ(d.underruns, 0u);
  EXPECT_EQ(d.missNoCapacity, 0u);
  // Review round 1 (finding 5): the two busy counts are separate. displayBusy
  // keeps its Windows meaning (the export only).
  EXPECT_EQ(d.displayBusy, 29u) << "deliveries 2..30 found the export busy";
  EXPECT_EQ(d.displayExportBusy, 29u);
  EXPECT_EQ(d.monitorReadBusy, 1u) << "delivery 2 found the read in flight; the lease moved anyway";
}

// Before the first delivery the cell draws nothing (the clear colour); after a
// failure no image is read either (G15/Q4: what the operator should see then is
// the owner's open question; the plan's answer is "nothing new"), and the
// multiview still renders. Production path: renderMultiview(marker).
TEST(MetalProgramBufferOutputs, PgmCellIsEmptyBeforeTheFirstDeliveryAndAfterFailure) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  renderTimed(*c, solidPlan("s0", kRed), 0, kAnchor);
  c->renderMultiview(pgmMarkerPlan(), {});
  auto mv = completedMonitor(*c, kMultiview, 1);
  EXPECT_EQ(surfacePixel(mv.iosurfaceId, 960, 180), kClear) << "nothing delivered yet: the cell draws nothing";
  corevideo::compositor::MetalProgramBuffer::MonitorImage image;
  EXPECT_FALSE(buffer->beginMonitorRead(image));
  MetalProgramBufferTestAccess::failNextCompletion(*buffer);
  renderTimed(*c, solidPlan("s1", kGreen), 1, kAnchor);
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().status == "failed"; }));
  renderTimed(*c, solidPlan("s2", kGreen), 2, kAnchor);  // into the degraded live Program fallback
  EXPECT_FALSE(buffer->beginMonitorRead(image)) << "no monitor image after a failure";
  c->renderMultiview(pgmMarkerPlan(), {});
  mv = completedMonitor(*c, kMultiview, 2);
  EXPECT_NE(mv.iosurfaceId, 0u) << "the multiview still renders";
  EXPECT_EQ(surfacePixel(mv.iosurfaceId, 960, 180), kClear);
  EXPECT_FALSE(c->programBufferDiagnostics().pgmCellAgeMeasured) << "no cell picture: the age is absent, not 0";
  c->stopProgramDelivery();
  EXPECT_EQ(c->programBufferDiagnostics().leaseOverReleases, 0u) << "GPU failure then stop";
}

// A failed Program buffer retains its live Program fallback and the monitors
// continue to render on their own queues.
TEST(MetalProgramBufferOutputs, AFailedBufferKeepsMonitorGpuWorkOffTheProgramQueue) {
  BUFFERED_OR_SKIP(c, clockScope);
  MetalProgramBufferTestAccess::failNextCompletion(*MetalProgramBufferTestAccess::of(*c));
  renderTimed(*c, plainPlan("fails"), 0, kAnchor);
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().status == "failed"; }));
  const auto fallback = renderTimed(*c, plainPlan("program"), 1, kAnchor);
  ASSERT_TRUE(fallback.gpuComposed);
  EXPECT_EQ(fallback.health, "degraded");
  EXPECT_NE(fallback.sharedTexture.iosurfaceId, 0u);
  const auto waitsBeforeMonitors = cc::metalRenderThreadGpuWaitsForTest(*c);
  GateGuard queue{cc::stallMetalCompositorQueueForTest(*c)};
  ASSERT_TRUE(static_cast<bool>(queue.release));
  std::atomic<bool> done{false};
  std::thread pass([&] {
    c->renderMultiview(monitorPlan("multiview", kGreen), {});
    c->renderPreview(monitorPlan("preview", kBlue), {});
    c->renderSourceSheet(monitorPlan("sources", kRed), {});
    done = true;
  });
  const bool returnedWhileHeld = eventually([&] { return done.load(); }, std::chrono::milliseconds(750));
  const bool completedWhileHeld = returnedWhileHeld && cc::waitForMonitorPassesForTest(*c, 3, 750);
  queue.release();
  queue.release = nullptr;
  pass.join();
  EXPECT_TRUE(returnedWhileHeld) << "a failed Program buffer restored monitor waits on the Program queue";
  EXPECT_TRUE(completedWhileHeld) << "Preview, Multiview and the source sheet still complete independently";
  EXPECT_EQ(cc::metalRenderThreadGpuWaitsForTest(*c), waitsBeforeMonitors);
}

// ── Review round 1 ───────────────────────────────────────────────────────────

namespace {
constexpr std::uint32_t kYellow = 0xFFFFFF00u, kCyan = 0xFF00FFFFu, kMagenta = 0xFFFF00FFu;
std::uint32_t paletteColour(int slot) {
  const std::uint32_t palette[] = {kRed, kGreen, kBlue, kYellow, kCyan, kMagenta};
  return palette[slot % 6];
}
}  // namespace

// R-B1: deliveries and multiview passes locked to the same tick, with every
// pass still on the GPU when the next delivery lands (the monitor queue is held
// across it). Before the fix the Monitor lease moved only when no read was in
// flight, so it never moved and the PGM cell froze on sequence 1 while looking
// live. Now every delivery moves it, each read samples the slot it began with,
// and the cell shows the newest delivered frame. Production path: render ->
// delivery -> renderMultiview(marker) -> the multiview surface and diagnostics.
TEST(MetalProgramBufferOutputs, PgmCellFollowsEveryDeliveryWhileAMonitorReadIsAlwaysInFlight) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  for (int s = 0; s < 3; ++s) renderTimed(*c, solidPlan("paced", paletteColour(s)), s, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  for (std::uint64_t k = 1; k <= 6; ++k) {
    GateGuard monitors{cc::stallMetalMonitorQueueForTest(*c, kMultiview)};
    c->renderMultiview(pgmMarkerPlan(), {});  // reads sequence k (slot k-1)
    ASSERT_TRUE(waitForMonitorSubmission(*c, kMultiview, k));
    renderTimed(*c, solidPlan("paced", paletteColour(k + 2)), k + 2, kAnchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(k) + 3));
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(k), static_cast<std::uint64_t>(k) + 1));
    EXPECT_EQ(monitorSequenceOf(*c), static_cast<std::uint64_t>(k) + 1) << "the lease moved with a read in flight";
    EXPECT_LE(MetalProgramBufferTestAccess::monitorPinnedSlots(*buffer), corevideo::core::kMonitorSlotPins);
    monitors.release();
    monitors.release = nullptr;
    const auto completed = completedMonitor(*c, kMultiview, k);
    ASSERT_NE(completed.iosurfaceId, 0u);
    EXPECT_EQ(surfacePixel(completed.iosurfaceId, 960, 180), paletteColour(k - 1)) << "tick " << k << ": the newest delivered slot";
  }
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.monitorReadBusy, 6u) << "every delivery found a read in flight";
  EXPECT_EQ(d.underruns, 0u);
  EXPECT_EQ(d.leaseOverReleases, 0u);
  EXPECT_EQ(MetalProgramBufferTestAccess::monitorPinnedSlots(*buffer), 1) << "each read released its slot when it ended";
  // R-B5: the cell's picture age (buffer clock): each read began at the instant
  // its slot was delivered, so the newest frame is 0 ms old. A frozen cell
  // would read ever older (50 ms after three more deliveries).
  EXPECT_TRUE(d.pgmCellAgeMeasured);
  EXPECT_EQ(d.pgmCellAgeMs, 0.0);
}

// R-B2: a display copy that outlives the export's wait. Before the fix the
// Display lease was released at the timeout while the copy still ran on the
// export queue, which nothing orders against the render queue: the slot was
// readmitted and rewritten under the copy (a torn or later frame on the monitor).
// Now the copy keeps its lease (and the export stays busy) until its completion
// handler runs; latest() names nothing until a copy completed. The copy is held
// on the GPU by the fault seam. Production path: render -> delivery -> export ->
// latestDeliveredProgramFrame and diagnostics.
TEST(MetalProgramBufferOutputs, ATimedOutDisplayCopyKeepsItsLeaseUntilItCompletes) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  const std::uint32_t display = MetalProgramBufferTestAccess::displaySurfaceId(*buffer);
  MetalProgramBufferTestAccess::setDisplayExportTimeoutMsForTest(*buffer, 50);
  GateGuard blit{MetalProgramBufferTestAccess::holdDisplayBlit(*buffer)};
  for (int s = 0; s < 3; ++s) renderTimed(*c, solidPlan("first", s == 0 ? kRed : kBlue), s, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().displayExportTimeouts == 1; }));
  ProgramFrame latest;
  EXPECT_FALSE(c->latestDeliveredProgramFrame(latest)) << "latest() names no frame whose copy has not completed";
  for (int s = 3; s <= 32; ++s) {  // 30 more paced slots while the copy still runs; deliveries 2..30
    if (s > 3) ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s - 3), static_cast<std::uint64_t>(s) - 2));
    renderTimed(*c, solidPlan("paced", s % 2 ? kGreen : kBlue), s, kAnchor);
    ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(s) + 1)) << "slot " << s;
  }
  EXPECT_EQ(MetalProgramBufferTestAccess::centerPixel(*buffer, 0), kRed)
      << "the slot under the running copy was never readmitted";
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.produced, 33u) << "the held copy never starved render";
  EXPECT_EQ(d.underruns, 0u);
  EXPECT_EQ(d.displayExportBusy, 29u) << "the export stayed busy: no second copy raced the first";
  EXPECT_EQ(d.displayExported, 0u);
  EXPECT_EQ(d.displayExportFailures, 0u) << "a late copy is not a failure";
  EXPECT_EQ(d.displayExportTimeouts, 1u);
  blit.release();
  blit.release = nullptr;
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; })) << "the copy completed late and was published";
  ASSERT_TRUE(c->latestDeliveredProgramFrame(latest));
  EXPECT_EQ(latest.deliverySequence, 1);
  EXPECT_EQ(surfaceCenter(display), kRed) << "the copy read the slot's own pixels";
  for (int s = 30; s <= 32; ++s)  // the three frames still waiting
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s), static_cast<std::uint64_t>(s) + 1));
  // The export is idle again and copies newer frames; once they complete only
  // the newest slot's Monitor lease is left.
  EXPECT_TRUE(eventually([&] { return c->programBufferDiagnostics().occupancy == 1; }))
      << "the completion released the Display lease";
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.leaseOverReleases, 0u) << "released exactly once, by the completion handler";
}

// R-B2 at stop: a copy still running when the generation stops is treated like a
// hung command buffer. The stop is bounded, the copy is quarantined (counted in
// the stop line), its slot keeps the Display lease (not freed under the copy),
// and the late completion releases it exactly once, counting nothing. ASan run.
// Production path: stopProgramDelivery, then the late completion.
TEST(MetalProgramBufferOutputs, StopWithADisplayCopyStillRunningQuarantinesItsSlot) {
  BUFFERED_OR_SKIP(c, clockScope);
  auto buffer = MetalProgramBufferTestAccess::of(*c);
  MetalProgramBufferTestAccess::setDisplayExportTimeoutMsForTest(*buffer, 50);
  auto releaseBlit = MetalProgramBufferTestAccess::holdDisplayBlit(*buffer);
  GateGuard releaseOnExit{releaseBlit};
  renderTimed(*c, solidPlan("stop", kRed), 0, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 1));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().displayExportTimeouts == 1; }));
  auto stopped = std::async(std::launch::async, [&] { c->stopProgramDelivery(); });
  const bool bounded = eventually([&] {
    return stopped.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  }, std::chrono::seconds(8));
  if (!bounded) releaseBlit();
  ASSERT_TRUE(bounded) << "stop waited on a running display copy";
  EXPECT_EQ(buffer->quarantinedAtStop(), 1) << "the running copy is quarantined like a hung command buffer";
  const auto lines = MetalProgramBufferTestAccess::logLines(*buffer);
  EXPECT_NE(std::find(lines.begin(), lines.end(), std::string("[program-buffer] stop quarantined=1")), lines.end());
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.status, "stopped");
  EXPECT_EQ(d.occupancy, 1) << "the slot under the copy is not freed (the Monitor lease ended at the stop)";
  releaseBlit();
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().occupancy == 0; }))
      << "the late completion released the Display lease";
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.leaseOverReleases, 0u) << "exactly once";
  EXPECT_EQ(d.displayExported, 0u) << "a copy abandoned at stop publishes nothing";
  EXPECT_EQ(d.displayExportFailures, 0u);
}

// R-B3: an untimed render while buffered goes to program_. Before the fix its
// pass took the in-flight slot with a blocking wait of up to 1 s on the render
// thread; with the render queue held, the 4th and 5th renders blocked. Now it
// takes the slot without waiting, and with none free the pass is skipped and
// counted by reason. Production path: ICompositor::render, diagnostics.
TEST(MetalProgramBufferOutputs, ABufferedFallbackRenderNeverWaitsForAnInflightSlot) {
  BUFFERED_OR_SKIP(c, clockScope);
  GateGuard queue{cc::stallMetalCompositorQueueForTest(*c)};
  ASSERT_TRUE(static_cast<bool>(queue.release));
  std::atomic<bool> done{false};
  std::vector<ProgramFrame> frames(5);
  std::thread tick([&] {
    for (int i = 0; i < 5; ++i) frames[static_cast<std::size_t>(i)] = renderTimed(*c, plainPlan("untimed"), -1, 0);
    done = true;
  });
  const bool returned = eventually([&] { return done.load(); }, std::chrono::milliseconds(5000));
  if (!returned) queue.release();
  tick.join();
  ASSERT_TRUE(returned);
  // A skipped pass composed nothing and says so: no surface, not GPU-composed,
  // a named warning (never program_'s previous picture under a new frame number).
  EXPECT_TRUE(frames[2].gpuComposed);
  EXPECT_NE(frames[2].sharedTexture.iosurfaceId, 0u);
  EXPECT_FALSE(frames[4].gpuComposed);
  EXPECT_EQ(frames[4].sharedTexture.iosurfaceId, 0u);
  EXPECT_EQ(frames[4].health, "degraded");
  EXPECT_NE(std::find(frames[4].warnings.begin(), frames[4].warnings.end(), "program-pass-skipped-no-inflight"),
            frames[4].warnings.end());
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.renderThreadGpuWaits, 0u) << "a fallback render waited on the GPU";
  EXPECT_EQ(d.renderPassesSkippedNoInflightUntimed, 2u) << "3 in-flight slots, 5 renders, none completes";
  EXPECT_EQ(d.renderPassesSkippedNoInflightRefused, 0u);
  EXPECT_EQ(d.renderPassesSkippedNoInflightGenerationChange, 0u);
  queue.release();
  queue.release = nullptr;
}

// R-B3 accounting: renders the schedule refuses (NoCapacity: every slot is held
// behind a stalled render queue) go to program_; two of them find no in-flight
// slot and are skipped. Either way each refused slot is counted exactly once,
// as a NoCapacity miss, when its deadline passes. Production path: render ->
// delivery thread -> diagnostics.
TEST(MetalProgramBufferOutputs, ARefusedRenderSkippedForNoInflightIsStillCountedOnceAsItsMiss) {
  BUFFERED_OR_SKIP(c, clockScope);
  const int capacity = corevideo::core::programSlotCapacity(3);
  GateGuard queue{cc::stallMetalCompositorQueueForTest(*c)};
  for (int s = 0; s < capacity; ++s) renderTimed(*c, solidPlan("held", kRed), s, kAnchor);
  for (int s = capacity; s < capacity + 5; ++s) renderTimed(*c, solidPlan("refused", kGreen), s, kAnchor);
  auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.produced, static_cast<std::uint64_t>(capacity));
  EXPECT_EQ(d.renderThreadGpuWaits, 0u);
  EXPECT_EQ(d.renderPassesSkippedNoInflightRefused, 2u);
  queue.release();
  queue.release = nullptr;
  ASSERT_TRUE(gpuDone(*c, static_cast<std::uint64_t>(capacity)));
  for (int s = 0; s < capacity; ++s)
    ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(s), static_cast<std::uint64_t>(s) + 1)) << s;
  clockScope.clock->advanceTo(deadline3(capacity + 4));
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().underruns >= 5; }));
  d = c->programBufferDiagnostics();
  EXPECT_EQ(d.underruns, 5u) << "five refused slots, each counted once";
  EXPECT_EQ(d.missNoCapacity, 5u) << "under their real reason, skipped or not";
  EXPECT_EQ(d.delivered, static_cast<std::uint64_t>(capacity));
  EXPECT_EQ(d.leaseOverReleases, 0u);
}

TEST(MetalProgramBufferOutputs, HeldSourceSheetGpuDoesNotStarvePreviewMultiviewOrProgram) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  c->configureProgramBuffer(3);
  auto program = monitorPlan("program", kRed);
  program.skipCpuReadback = false;
  const auto first = c->render(program, {});
  GateGuard sheet{cc::stallMetalMonitorQueueForTest(*c, kSheet)};
  ASSERT_TRUE(static_cast<bool>(sheet.release));
  EXPECT_EQ(c->renderSourceSheet(monitorPlan("sources", kRed), {}).iosurfaceId, 0u);
  ASSERT_TRUE(waitForMonitorSubmission(*c, kSheet, 1));
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(c->renderSourceSheet(monitorPlan("sources", kGreen), {}).iosurfaceId, 0u);
  }
  c->renderPreview(monitorPlan("preview", kBlue), {});
  c->renderMultiview(monitorPlan("multiview", kGreen), {});
  const auto next = c->render(program, {});
  EXPECT_TRUE(next.gpuComposed);
  EXPECT_EQ(next.frameNumber, first.frameNumber + 1);
  EXPECT_EQ(surfaceCenter(next.sharedTexture.iosurfaceId), kRed);
  EXPECT_EQ(surfaceCenter(completedMonitor(*c, kPreview, 1).iosurfaceId), kBlue);
  EXPECT_EQ(surfaceCenter(completedMonitor(*c, kMultiview, 1).iosurfaceId), kGreen);
  EXPECT_EQ(cc::metalMonitorSubmissionsForTest(*c, kSheet), 1u);
  EXPECT_EQ(cc::metalMonitorPublicationsForTest(*c, kSheet), 0u);
  EXPECT_EQ(cc::metalMonitorPassesSkippedForTest(*c), 3u);
  sheet.release();
  sheet.release = nullptr;
  const auto newest = completedMonitor(*c, kSheet, 2);
  EXPECT_EQ(surfaceCenter(newest.iosurfaceId), kGreen);
  EXPECT_EQ(cc::metalMonitorSubmissionsForTest(*c, kSheet), 2u);
}

TEST(MetalProgramBufferOutputs, MonitorQueuesWarmUpWithEitherProgramBufferSetting) {
  for (bool enabled : {false, true}) {
    GateEnvGuard env;
    COMPOSITOR_OR_SKIP(c);
    if (enabled) setenv(kGate, "1", 1);
    c->configureProgramBuffer(3);
    c->prepareProgramBuffer(1920, 1080);
    c->warmUp();
    const auto resources = cc::metalMonitorResourcesForTest(*c);
    EXPECT_TRUE(resources.queue);
    EXPECT_TRUE(resources.glassScratch);
  }
}

TEST(MetalProgramBufferOutputs, AResizedMonitorTargetIsOnlyPublishedAfterOwnCompletion) {
  BUFFERED_OR_SKIP(c, clockScope);
  renderTimed(*c, solidPlan("program", kRed), 0, kAnchor);
  c->renderMultiview(monitorPlan("mv", kGreen), {});
  const auto before = completedMonitor(*c, kMultiview, 1);
  ASSERT_NE(before.iosurfaceId, 0u);
  ASSERT_GT(before.frameNumber, 0) << "a pass on this surface completed";

  GateGuard monitor{cc::stallMetalMonitorQueueForTest(*c, kMultiview)};
  auto small = solidPlan("mv-small", kBlue, 960, 540);
  EXPECT_EQ(c->renderMultiview(small, {}).iosurfaceId, 0u);
  ASSERT_TRUE(waitForMonitorSubmission(*c, kMultiview, 2));
  EXPECT_EQ(cc::takeMetalMonitorPublicationForTest(*c, kMultiview).iosurfaceId, 0u);
  EXPECT_EQ(surfaceCenter(before.iosurfaceId), kGreen);
  monitor.release();
  monitor.release = nullptr;

  const auto after = completedMonitor(*c, kMultiview, 2);
  EXPECT_NE(after.iosurfaceId, 0u);
  EXPECT_NE(after.iosurfaceId, before.iosurfaceId);
  EXPECT_EQ(after.width, 960);
  EXPECT_GT(after.frameNumber, 0);
  EXPECT_EQ(surfaceCenter(after.iosurfaceId), kBlue);
}

TEST(MetalProgramBufferOutputs, SourceSheetDropsObsoleteGpuCompletionAcrossDemandAndRouteChanges) {
  GateEnvGuard env;
  COMPOSITOR_OR_SKIP(c);
  const auto first = sourcePlan("sources", "first", 640, 360);
  const auto second = sourcePlan("sources", "second", 640, 360);
  const std::vector<VideoFrame> green{bgraSource("first", {0, 255, 0}, 1)};
  const std::vector<VideoFrame> blue{bgraSource("first", {255, 0, 0}, 2)};
  const std::vector<VideoFrame> red{bgraSource("second", {0, 0, 255}, 1)};
  c->beginMonitorTick(false, true);
  c->renderSourceSheet(first, green);
  const auto previous = completedMonitor(*c, kSheet, 1);
  ASSERT_EQ(surfaceCenter(previous.iosurfaceId), kGreen);

  GateGuard sheet{cc::stallMetalMonitorQueueForTest(*c, kSheet)};
  EXPECT_EQ(c->renderSourceSheet(first, blue).iosurfaceId, previous.iosurfaceId);
  ASSERT_TRUE(waitForMonitorSubmission(*c, kSheet, 2));
  c->beginMonitorTick(false, false);
  c->beginMonitorTick(false, true);
  EXPECT_EQ(c->renderSourceSheet(second, red).iosurfaceId, 0u);
  EXPECT_EQ(surfaceCenter(previous.iosurfaceId), kGreen);
  sheet.release();
  sheet.release = nullptr;

  ASSERT_TRUE(waitForMonitorSubmission(*c, kSheet, 3));
  const auto current = completedMonitor(*c, kSheet, 2);
  EXPECT_NE(current.iosurfaceId, previous.iosurfaceId);
  EXPECT_EQ(surfaceCenter(current.iosurfaceId), kRed);
  EXPECT_EQ(cc::metalMonitorPublicationsForTest(*c, kSheet), 2u) << "the late blue frame must not publish";
}

// Finding 5 (leases across a host sleep): a delivered slot holding the Display
// and Monitor leases, a 1 s host sleep (60 HostSleep underruns), delivery
// resumes on the anchor, then stop: every lease released exactly once.
// Production path: render -> delivery (manual clock with host clocks) -> export
// -> stopProgramDelivery; diagnostics.
TEST(MetalProgramBufferOutputs, AHostSleepWithTheDisplayAndMonitorLeasesHeldReleasesEachOnce) {
  BUFFERED_OR_SKIP(c, clockScope);
  clockScope.clock->enableHostClocks();
  for (int s = 0; s < 3; ++s) renderTimed(*c, solidPlan("before", kRed), s, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 3));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(0), 1));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 1; }));
  clockScope.clock->hostSleep(1'000'000'000);
  ASSERT_TRUE(eventually([&] { return c->programBufferDiagnostics().missHostSleep >= 60; }));
  renderTimed(*c, solidPlan("after", kGreen), 61, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 4));
  ASSERT_TRUE(advanceAndDeliver(*c, *clockScope.clock, deadline3(61), 2));
  ASSERT_TRUE(eventually([&] { return exportedOf(*c) == 2; }));
  c->stopProgramDelivery();
  const auto d = c->programBufferDiagnostics();
  EXPECT_EQ(d.missHostSleep, 60u);
  EXPECT_EQ(d.occupancy, 0) << "every lease ended";
  EXPECT_EQ(d.leaseOverReleases, 0u) << "host sleep then stop: each lease released exactly once";
}

namespace {
struct PreviewCpuHold {
  std::atomic<bool> entered{false};
  std::atomic<bool> released{false};
};
std::atomic<PreviewCpuHold*> previewCpuHold{nullptr};

void holdPreviewCpu(cc::MonitorPass pass) {
  if (pass != cc::MonitorPass::Preview) return;
  auto* hold = previewCpuHold.load();
  if (!hold) return;
  hold->entered = true;
  eventually([&] { return hold->released.load(); }, std::chrono::seconds(8));
}
}  // namespace

TEST(MetalProgramBufferOutputs, HeldPreviewCpuPassDoesNotStarveProgramOrMultiview) {
  for (const int depth : {2, 3}) {
    GateEnvGuard env;
    ManualClockScope clockScope;
    COMPOSITOR_OR_SKIP(c);
    setenv(kGate, "1", 1);
    c->configureProgramBuffer(depth);
    c->prepareProgramBuffer(1920, 1080);
    ASSERT_NE(clockScope.clock, nullptr);
    ASSERT_NE(MetalProgramBufferTestAccess::of(*c), nullptr);

    PreviewCpuHold fault;
    previewCpuHold = &fault;
    cc::setMonitorRenderStallForTest(&holdPreviewCpu);
    constexpr int kTicks = 8;
    std::atomic<bool> mayContinue{false}, done{false}, paced{true};
    std::thread tick([&] {
      for (int i = 0; i < kTicks; ++i) {
        if (i >= depth) {
          paced = paced && gpuDone(*c, static_cast<std::uint64_t>(i));
          paced = paced && advanceAndDeliver(*c, *clockScope.clock, kAnchor + periodsNs(i),
                                             static_cast<std::uint64_t>(i - depth + 1));
        }
        renderTimed(*c, solidPlan("program", kRed), i, kAnchor);
        c->renderMultiview(monitorPlan("multiview", kGreen), {});
        c->renderPreview(monitorPlan("preview", kBlue), {});
        if (i == 0) eventually([&] { return mayContinue.load(); }, std::chrono::seconds(5));
      }
      done = true;
    });
    const bool entered = eventually([&] { return fault.entered.load(); }, std::chrono::seconds(2));
    mayContinue = true;
    const bool continued = eventually([&] { return done.load(); }, std::chrono::seconds(2));
    const auto during = c->programBufferDiagnostics();
    const bool multiviewCompleted = cc::waitForMonitorPassesForTest(*c, 2, 500);
    fault.released = true;
    tick.join();
    cc::setMonitorRenderStallForTest(nullptr);
    c->stopProgramDelivery();
    previewCpuHold = nullptr;

    EXPECT_TRUE(entered) << "the real Preview encode reached its fault seam";
    EXPECT_TRUE(continued) << "the render caller must finish while the Preview fault is still held";
    EXPECT_TRUE(multiviewCompleted) << "Multiview completes while Preview's CPU encode is held";
    EXPECT_TRUE(paced.load());
    EXPECT_EQ(during.produced, kTicks);
    EXPECT_EQ(during.delivered, kTicks - depth);
    EXPECT_EQ(during.underruns, 0u);
    EXPECT_EQ(during.renderThreadGpuWaits, 0u);
    EXPECT_GT(during.monitorPassesSkippedPreview, 0u);
  }
}

TEST(MetalProgramBufferOutputs, HeldMultiviewCpuPassDoesNotStarveProgramOrPreview) {
  BUFFERED_OR_SKIP(c, clockScope);
  PreviewCpuHold fault;
  previewCpuHold = &fault;
  cc::setMonitorRenderStallForTest(+[](cc::MonitorPass pass) {
    if (pass == cc::MonitorPass::Multiview) holdPreviewCpu(cc::MonitorPass::Preview);
  });

  std::atomic<bool> done{false};
  std::thread tick([&] {
    renderTimed(*c, solidPlan("program", kRed), 0, kAnchor);
    c->renderMultiview(monitorPlan("multiview", kGreen), {});
    c->renderPreview(monitorPlan("preview", kBlue), {});
    renderTimed(*c, solidPlan("program", kRed), 1, kAnchor);
    done = true;
  });
  const bool entered = eventually([&] { return fault.entered.load(); }, std::chrono::seconds(2));
  const bool continued = eventually([&] { return done.load(); }, std::chrono::milliseconds(750));
  const bool previewCompleted = continued &&
      eventually([&] { return cc::metalPreviewPublicationsForTest(*c) == 1; }, std::chrono::milliseconds(750));
  const auto during = c->programBufferDiagnostics();
  fault.released = true;
  tick.join();
  cc::setMonitorRenderStallForTest(nullptr);
  c->stopProgramDelivery();
  previewCpuHold = nullptr;

  EXPECT_TRUE(entered);
  EXPECT_TRUE(continued) << "a held Multiview CPU encode stalled the next Program render";
  EXPECT_TRUE(previewCompleted) << "Preview completes while Multiview's CPU encode is held";
  EXPECT_EQ(during.produced, 2u);
  EXPECT_EQ(during.renderThreadGpuWaits, 0u);
}

TEST(MetalProgramBufferOutputs, TerminalStopDoesNotJoinAHeldPreviewCpuPass) {
  BUFFERED_OR_SKIP(c, clockScope);
  renderTimed(*c, solidPlan("program", kRed), 0, kAnchor);
  ASSERT_TRUE(gpuDone(*c, 1));
  PreviewCpuHold fault;
  previewCpuHold = &fault;
  cc::setMonitorRenderStallForTest(&holdPreviewCpu);
  c->renderPreview(monitorPlan("preview", kBlue), {});
  const bool entered = eventually([&] { return fault.entered.load(); }, std::chrono::seconds(2));

  std::atomic<bool> stopped{false};
  std::thread stopper([&] { c->stopProgramDelivery(); stopped = true; });
  const bool stoppedWhileHeld = eventually([&] { return stopped.load(); }, std::chrono::seconds(2));
  fault.released = true;
  stopper.join();
  const bool exited = eventually([&] { return cc::metalPreviewWorkerExitedForTest(*c); }, std::chrono::seconds(3));
  cc::setMonitorRenderStallForTest(nullptr);
  previewCpuHold = nullptr;
  EXPECT_TRUE(exited) << "private renderer exits once its CPU operation is released";
  EXPECT_EQ(cc::metalPreviewSubmissionsForTest(*c), 0u);
  EXPECT_EQ(cc::metalPreviewPublicationsForTest(*c), 0u);
  EXPECT_TRUE(entered) << "Preview was actually held on the worker";
  EXPECT_TRUE(stoppedWhileHeld) << "terminal stop must not join a held optional Preview CPU pass";
}

TEST(MetalProgramBufferOutputs, PreviewPublishesCompletedCurrentPixelsAndOwnsDecoderInput) {
  for (const bool useSameSceneAndSize : {false, true}) {
    BUFFERED_OR_SKIP(c, clockScope);
    renderTimed(*c, solidPlan("program", kRed), 0, kAnchor);
    auto oldPlan = monitorPlan("old", kRed);
    oldPlan.sceneId = "old";
    c->beginPreviewTick(true, 1);
    c->renderPreview(oldPlan, {});
    ASSERT_TRUE(eventually([&] { return cc::metalPreviewPublicationsForTest(*c) == 1; }));
    ProgramFrameSharedTexture old;
    ASSERT_TRUE(eventually([&] {
      old = c->renderPreview(oldPlan, {});
      return old.iosurfaceId != 0;
    }));
    ASSERT_EQ(old.frameNumber, 1);
    ASSERT_TRUE(eventually([&] { return cc::metalPreviewPublicationsForTest(*c) == 2; }));

    auto newest = solidPlan("newest", kGreen, useSameSceneAndSize ? oldPlan.width : 960,
                           useSameSceneAndSize ? oldPlan.height : 540);
    newest.sceneId = useSameSceneAndSize ? oldPlan.sceneId : "newest";
    newest.layers = {solidLayer("clip")};
    {
      GateGuard queue{cc::stallMetalMonitorQueueForTest(*c)};
      ASSERT_TRUE(static_cast<bool>(queue.release));
      renderTimed(*c, solidPlan("program", kRed), 1, kAnchor);
      auto obsolete = solidPlan("obsolete", kBlue, useSameSceneAndSize ? oldPlan.width : 640,
                                useSameSceneAndSize ? oldPlan.height : 360);
      obsolete.sceneId = useSameSceneAndSize ? oldPlan.sceneId : "obsolete";
      c->beginPreviewTick(true, 2);
      c->renderPreview(obsolete, {});
      ASSERT_TRUE(eventually([&] { return cc::metalPreviewSubmissionsForTest(*c) == 3; }));
      renderTimed(*c, solidPlan("program", kRed), 2, kAnchor);

      NSDictionary* props = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{},
                               (id)kCVPixelBufferMetalCompatibilityKey: @YES};
      CVPixelBufferRef pixelBuffer = nullptr;
      ASSERT_EQ(CVPixelBufferCreate(kCFAllocatorDefault, 64, 36, kCVPixelFormatType_32BGRA,
                                   (__bridge CFDictionaryRef)props, &pixelBuffer), kCVReturnSuccess);
      GateGuard releasePixels{[pixelBuffer] { CVPixelBufferRelease(pixelBuffer); }};
      CVPixelBufferLockBaseAddress(pixelBuffer, 0);
      auto* base = static_cast<std::uint8_t*>(CVPixelBufferGetBaseAddress(pixelBuffer));
      const auto stride = CVPixelBufferGetBytesPerRow(pixelBuffer);
      for (int y = 0; y < 36; ++y) {
        for (int x = 0; x < 64; ++x) {
          auto* pixel = base + y * stride + x * 4;
          pixel[0] = 0; pixel[1] = 255; pixel[2] = 0; pixel[3] = 255;
        }
      }
      CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);
      VideoFrame frame;
      frame.participantId = "clip";
      frame.width = 64;
      frame.height = 36;
      frame.frameId = 5;
      frame.gpuPixels = makePixelBufferVideoFrame(pixelBuffer);
      ASSERT_TRUE(frame.hasGpuPixels());
      if (useSameSceneAndSize) c->beginPreviewTick(false, 2);
      c->beginPreviewTick(true, 3);
      const auto whileGpuBlocked = c->renderPreview(newest, {frame});
      EXPECT_EQ(whileGpuBlocked.iosurfaceId, old.iosurfaceId);
      EXPECT_EQ(whileGpuBlocked.frameNumber, old.frameNumber);
      EXPECT_EQ(surfaceCenter(old.iosurfaceId), kRed) << "old completed pixels survive the target replacement";
      // Both the caller's frame and its CV retain end before the GPU is released.
    }
    ASSERT_TRUE(eventually([&] { return cc::metalPreviewPublicationsForTest(*c) == 3; }));
    // Prevent the harvest call's intentionally empty input from changing the pixels being checked.
    GateGuard nextFrame{cc::stallMetalMonitorQueueForTest(*c)};
    ASSERT_TRUE(static_cast<bool>(nextFrame.release));
    ProgramFrameSharedTexture current;
    ASSERT_TRUE(eventually([&] {
      current = c->renderPreview(newest, {});
      return current.frameNumber == 3;
    }));
    EXPECT_EQ(current.width, newest.width);
    EXPECT_EQ(current.height, newest.height);
    EXPECT_EQ(current.frameNumber, 3);
    EXPECT_NE(current.iosurfaceId, old.iosurfaceId);
    EXPECT_EQ(surfaceCenter(current.iosurfaceId), kGreen) << "pixels came from the last owned decoder input";
    EXPECT_EQ(cc::metalPreviewPublicationsForTest(*c), 3u) << "the stale intermediate surface was never published";
    ASSERT_TRUE(eventually([&] { return cc::metalPreviewSubmissionsForTest(*c) == 5; }));
    std::atomic<bool> stopped{false};
    std::thread stopper([&] { c->stopProgramDelivery(); stopped = true; });
    const bool stoppedWhileHeld = eventually([&] { return stopped.load(); }, std::chrono::seconds(2));
    if (!stoppedWhileHeld) nextFrame.release();
    stopper.join();
    EXPECT_TRUE(stoppedWhileHeld) << "terminal stop does not wait for the held monitor command";
  }
}

// MEASUREMENT ONLY (Stage 2 Task 6 runs it on a quiet Mac; never in ctest):
// 2 s on the REAL clock and the production Mach waiter at 60 Hz, depth 2 then
// 3, with the monitor fault seam stalling every Preview pass by 25 ms. The
// render loop renders the CURRENT slot each tick (skipped slots stay
// NeverProduced), then Multiview and Preview, as MediaCore does. Prints
// produced, delivered, underruns by reason and monitor passes skipped.
namespace {
void stallPreview25ms(cc::MonitorPass pass) {
  if (pass == cc::MonitorPass::Preview) std::this_thread::sleep_for(std::chrono::milliseconds(25));
}
}  // namespace
TEST(MetalProgramBufferOutputs, DISABLED_MonitorStallReport) {
  for (const int depth : {2, 3}) {
    GateEnvGuard env;
    COMPOSITOR_OR_SKIP(c);
    setenv(kGate, "1", 1);
    c->configureProgramBuffer(depth);
    c->prepareProgramBuffer(1920, 1080);
    ASSERT_NE(MetalProgramBufferTestAccess::of(*c), nullptr);
    struct Disarm {
      ~Disarm() { cc::setMonitorRenderStallForTest(nullptr); }
    } disarm;
    cc::setMonitorRenderStallForTest(&stallPreview25ms);
    const std::int64_t anchor = steadyNowNs() + 20'000'000;
    const std::int64_t end = anchor + 2'000'000'000;
    std::int64_t slot = -1;
    for (;;) {
      std::int64_t now = steadyNowNs();
      if (now >= end) break;
      const std::int64_t due = now < anchor ? 0 : ((now - anchor) * 60) / 1'000'000'000;
      slot = std::max(slot + 1, due);
      while ((now = steadyNowNs()) < anchor + periodsNs(slot))
        std::this_thread::sleep_for(std::chrono::nanoseconds(std::max<std::int64_t>((anchor + periodsNs(slot) - now) / 2, 1000)));
      renderTimed(*c, plainPlan("program"), slot, anchor);
      c->renderMultiview(monitorPlan("multiview", kGreen), {});
      c->renderPreview(monitorPlan("preview", kBlue), {});
    }
    cc::setMonitorRenderStallForTest(nullptr);
    c->stopProgramDelivery();
    const auto d = c->programBufferDiagnostics();
    std::fprintf(stderr,
                 "[monitor-stall-report] depth=%d window=2s preview_stall=25ms produced=%llu delivered=%llu "
                 "underruns=%llu neverProduced=%llu gpuLate=%llu completionPending=%llu preparationLate=%llu "
                 "publicationLate=%llu noCapacity=%llu generationChange=%llu hostSleep=%llu failed=%llu "
                 "deadlineMisses=%llu displayBusy=%llu monitorPassesSkipped=%llu renderThreadGpuWaits=%llu\n",
                 depth, static_cast<unsigned long long>(d.produced), static_cast<unsigned long long>(d.delivered),
                 static_cast<unsigned long long>(d.underruns), static_cast<unsigned long long>(d.missNeverProduced),
                 static_cast<unsigned long long>(d.missGpuLate), static_cast<unsigned long long>(d.missCompletionPending),
                 static_cast<unsigned long long>(d.missPreparationLate),
                 static_cast<unsigned long long>(d.missPublicationLate), static_cast<unsigned long long>(d.missNoCapacity),
                 static_cast<unsigned long long>(d.missGenerationChange), static_cast<unsigned long long>(d.missHostSleep),
                 static_cast<unsigned long long>(d.missFailed), static_cast<unsigned long long>(d.deadlineMisses),
                 static_cast<unsigned long long>(d.displayBusy),
                 static_cast<unsigned long long>(cc::metalMonitorPassesSkippedForTest(*c)),
                 static_cast<unsigned long long>(cc::metalRenderThreadGpuWaitsForTest(*c)));
  }
}

#endif
