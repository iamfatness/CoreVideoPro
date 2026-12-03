// Stage 2 adapter tests for the macOS Program buffer (outputs, verifiers).
// Task 1: the QA Program counter (COREVIDEO_QA_PROGRAM_COUNTER=1), a QA-only
// picture painted into the Program pass that identifies the Program TICK.
//
// Expected cell sets are derived here from the documented bit rule (cells 0 and
// 35 light, cells 1 and 34 dark, cell c in 2..33 is bit c-2 of the tick), never
// by calling the pattern code the compositor uses.

#if COREVIDEO_WITH_METAL && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS

#include <gtest/gtest.h>

#import <IOSurface/IOSurface.h>

#include <cstdlib>
#include <set>
#include <vector>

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

#endif
