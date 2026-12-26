// Browser frame ring (OGraf lane 1, Task 2, #1571): the shared control block the
// core and the CEF host map, its seqlock, the kernel object names, and the
// Program-slot sampling rule (spec §8.2: at tick N+1 show the outcome for slot N).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "modules/BrowserFrameRing.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

namespace browserring = corevideo::modules::browserring;
using browserring::ControlBlock;
using browserring::Entry;
using browserring::Outcome;
using browserring::SampleKind;

// ---------------------------------------------------------------------------
// selectForTick
// ---------------------------------------------------------------------------

TEST(BrowserRing, PaintedForPreviousSlotIsFresh) {
  auto s = browserring::selectForTick({41, Outcome::Painted, 2}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Fresh);
  EXPECT_EQ(s.ringIndex, 2);
}

TEST(BrowserRing, NoChangeIsHeldNotLate) {
  // A static page: the host answered the begin frame with "no change". The core
  // re-serves the texture it already shows and counts the frame held, not late.
  auto s = browserring::selectForTick({41, Outcome::NoChange, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Held);
  EXPECT_EQ(s.ringIndex, 1);
}

TEST(BrowserRing, OutcomeOlderThanPreviousSlotIsLate) {
  auto s = browserring::selectForTick({39, Outcome::Painted, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late);
  EXPECT_EQ(s.ringIndex, 1);  // keep showing last
}

TEST(BrowserRing, OutcomeNewerThanPreviousSlotIsNeverShownEarly) {
  auto s = browserring::selectForTick({42, Outcome::Painted, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late);  // slot 42's frame belongs to tick 43
  EXPECT_EQ(s.ringIndex, 1);
}

TEST(BrowserRing, NoneOutcomeForWantedSlotIsLate) {
  auto s = browserring::selectForTick({41, Outcome::None, 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late);
  EXPECT_EQ(s.ringIndex, 1);
}

TEST(BrowserRing, NothingShownYetKeepsRingIndexNegative) {
  auto late = browserring::selectForTick({0, Outcome::None, 0}, 5, -1);
  EXPECT_EQ(late.kind, SampleKind::Late);
  EXPECT_EQ(late.ringIndex, -1);
  auto held = browserring::selectForTick({4, Outcome::NoChange, 0}, 5, -1);
  EXPECT_EQ(held.kind, SampleKind::Held);
  EXPECT_EQ(held.ringIndex, -1);
}

TEST(BrowserRing, PaintedWithRingIndexOutOfRangeIsLate) {
  // A corrupt or hostile entry must never index past the 3 ring textures.
  auto s = browserring::selectForTick({41, Outcome::Painted, browserring::kRingDepth}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late);
  EXPECT_EQ(s.ringIndex, 1);
}

TEST(BrowserRing, UnknownOutcomeValueIsLate) {
  auto s = browserring::selectForTick({41, static_cast<Outcome>(7), 0}, 42, 1);
  EXPECT_EQ(s.kind, SampleKind::Late);
  EXPECT_EQ(s.ringIndex, 1);
}

TEST(BrowserRing, TickSlotZeroHasNoWantedSlotAndIsLate) {
  // No slot precedes 0; an all-zero (freshly mapped) block must not read as fresh.
  auto s = browserring::selectForTick({0, Outcome::Painted, 0}, 0, -1);
  EXPECT_EQ(s.kind, SampleKind::Late);
  EXPECT_EQ(s.ringIndex, -1);
}

// ---------------------------------------------------------------------------
// Control block seqlock
// ---------------------------------------------------------------------------

TEST(BrowserRing, PublishThenReadRoundTrips) {
  auto cb = std::make_unique<ControlBlock>();
  browserring::initialize(*cb, 1920, 1080, 7);
  browserring::publish(*cb, {41, Outcome::Painted, 2});
  Entry out{};
  ASSERT_TRUE(browserring::readLatest(*cb, out));
  EXPECT_EQ(out.beginSlot, 41u);
  EXPECT_EQ(out.outcome, Outcome::Painted);
  EXPECT_EQ(out.ringIndex, 2u);
  EXPECT_EQ(cb->seq.load() % 2u, 0u);
}

TEST(BrowserRing, TornReadIsRejected) {
  auto cb = std::make_unique<ControlBlock>();
  browserring::initialize(*cb, 1920, 1080, 7);
  browserring::publish(*cb, {41, Outcome::Painted, 2});
  cb->seq.store(cb->seq.load() | 1u);  // writer mid-update
  Entry out{};
  EXPECT_FALSE(browserring::readLatest(*cb, out));
}

TEST(BrowserRing, PublishAfterAWriterDiedMidUpdateLeavesSeqEven) {
  auto cb = std::make_unique<ControlBlock>();
  browserring::initialize(*cb, 1920, 1080, 7);
  cb->seq.store(5u);  // a previous writer stopped while odd
  browserring::publish(*cb, {10, Outcome::NoChange, 1});
  EXPECT_EQ(cb->seq.load() % 2u, 0u);
  Entry out{};
  ASSERT_TRUE(browserring::readLatest(*cb, out));
  EXPECT_EQ(out.beginSlot, 10u);
}

TEST(BrowserRing, ConcurrentReaderNeverSeesAMixedEntry) {
  // Every published entry has ringIndex == beginSlot % 3 and outcome Painted. A
  // read that succeeds must see a consistent pair, never half of two publishes.
  auto cb = std::make_unique<ControlBlock>();
  browserring::initialize(*cb, 64, 64, 1);
  constexpr uint64_t kPublishes = 200000;
  std::atomic<bool> done{false};
  std::thread writer([&] {
    for (uint64_t slot = 1; slot <= kPublishes; ++slot) {
      browserring::publish(*cb, {slot, Outcome::Painted, static_cast<uint32_t>(slot % 3)});
    }
    done.store(true);
  });
  uint64_t good = 0;
  uint64_t mixed = 0;
  uint64_t lastSlot = 0;
  bool wentBackwards = false;
  // Keep reading until the writer is done AND some stable reads overlapped it, so a
  // loaded or single-vCPU runner cannot pass this without exercising the seqlock.
  while (!done.load() || good < 100) {
    if (done.load() && good >= 100) break;
    std::this_thread::yield();
    Entry out{};
    if (browserring::readLatest(*cb, out) && out.beginSlot != 0) {
      ++good;
      if (out.ringIndex != out.beginSlot % 3 || out.outcome != Outcome::Painted) ++mixed;
      if (out.beginSlot < lastSlot) wentBackwards = true;
      lastSlot = out.beginSlot;
    }
  }
  writer.join();
  EXPECT_EQ(mixed, 0u);
  EXPECT_FALSE(wentBackwards);
  Entry last{};
  ASSERT_TRUE(browserring::readLatest(*cb, last));
  EXPECT_EQ(last.beginSlot, kPublishes);
  EXPECT_GE(good, 100u) << "the reader never saw stable entries";
}

TEST(BrowserRing, InitializeStampsHeaderAndCompatibilityChecksIt) {
  auto cb = std::make_unique<ControlBlock>();
  browserring::initialize(*cb, 1280, 720, 9);
  EXPECT_EQ(cb->magic, browserring::kMagic);
  EXPECT_EQ(cb->version, browserring::kVersion);
  EXPECT_EQ(cb->width, 1280u);
  EXPECT_EQ(cb->height, 720u);
  EXPECT_EQ(cb->generation, 9u);
  EXPECT_EQ(cb->requestedSlot.load(), 0u);
  EXPECT_EQ(cb->seq.load(), 0u);
  EXPECT_TRUE(browserring::isCompatible(*cb, 9, 1280, 720));
  EXPECT_FALSE(browserring::isCompatible(*cb, 8, 1280, 720));   // stale generation
  EXPECT_FALSE(browserring::isCompatible(*cb, 9, 1920, 1080));  // old-size ring
  cb->version = browserring::kVersion + 1;
  EXPECT_FALSE(browserring::isCompatible(*cb, 9, 1280, 720));
  cb->version = browserring::kVersion;
  cb->magic = 0;
  EXPECT_FALSE(browserring::isCompatible(*cb, 9, 1280, 720));
}

TEST(BrowserRing, HostSteadyFlagStartsClearAndSticks) {
  auto cb = std::make_unique<ControlBlock>();
  cb->hostFlags.store(0xffffffffu);  // whatever the mapping held
  browserring::initialize(*cb, 1280, 720, 9);
  EXPECT_EQ(browserring::hostFlags(*cb) & browserring::kHostSteady, 0u);
  browserring::setHostFlags(*cb, browserring::kHostSteady);
  EXPECT_NE(browserring::hostFlags(*cb) & browserring::kHostSteady, 0u);
  browserring::publish(*cb, Entry{5, Outcome::Painted, 1});  // publishing leaves it set
  EXPECT_NE(browserring::hostFlags(*cb) & browserring::kHostSteady, 0u);
}

TEST(BrowserRing, ControlBlockLayoutIsStable) {
  // Two processes map this struct; the byte layout is the protocol.
  EXPECT_EQ(sizeof(ControlBlock), browserring::kControlBlockBytes);
  EXPECT_EQ(sizeof(ControlBlock), 64u);
  EXPECT_EQ(sizeof(Entry), 16u);
}

// ---------------------------------------------------------------------------
// Kernel object names
// ---------------------------------------------------------------------------

TEST(BrowserRing, NamesCarryGeneration) {
  EXPECT_EQ(browserring::textureName(100, 2, 7, 1), "Local\\CoreVideoPro.browser.100.2.7.tex1");
  EXPECT_EQ(browserring::controlName(100, 2, 7), "Local\\CoreVideoPro.browser.100.2.7.ctl");
  EXPECT_EQ(browserring::doorbellName(100, 2, 7), "Local\\CoreVideoPro.browser.100.2.7.bell");
  EXPECT_NE(browserring::textureName(100, 2, 7, 0), browserring::textureName(100, 2, 8, 0));
  EXPECT_NE(browserring::controlName(100, 2, 7), browserring::controlName(100, 2, 8));
  EXPECT_NE(browserring::doorbellName(100, 2, 7), browserring::doorbellName(100, 2, 8));
}

TEST(BrowserRing, NamesDoNotCollideWithTheBgraShmName) {
  // The BR-1 SHM is "Local\CoreVideoPro.browser.<pid>.<n>"; ring names extend it
  // with more dot-separated parts, so no ring object can equal a BR-1 name.
  const std::string legacy = "Local\\CoreVideoPro.browser.100.2";
  EXPECT_NE(browserring::controlName(100, 2, 0), legacy);
  EXPECT_EQ(browserring::controlName(100, 2, 0).rfind(legacy + ".", 0), 0u);
}
