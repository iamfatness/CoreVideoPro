// Task 9b (F1a): the source upload ring's ownership rule, with fake readers.
// A slot a pending reader sampled is never chosen for a CPU write.

#include <gtest/gtest.h>

#include <array>
#include <set>

#include "compositor/SourceUploadRing.h"

namespace {

using corevideo::compositor::chooseUploadSlot;
using corevideo::compositor::SourceSlotFence;
using corevideo::compositor::UploadSlotAction;

// A fake command buffer: an id the "GPU" marks done.
struct FakeGpu {
  std::set<int> done;
  bool isDone(int reader) const { return reader == 0 || done.count(reader) != 0; }
};

using Fence = SourceSlotFence<int, 4>;
constexpr int kMaxSlots = 3;

TEST(SourceUploadRing, AnIdleCurrentSlotIsRewrittenInPlace) {
  FakeGpu gpu;
  std::array<Fence, kMaxSlots> fences{};
  auto done = [&](int r) { return gpu.isDone(r); };
  ASSERT_TRUE(fences[0].addReader(1, done));
  gpu.done.insert(1);
  const auto choice = chooseUploadSlot(fences, 1, 0, kMaxSlots, done);
  EXPECT_EQ(choice.action, UploadSlotAction::Write);
  EXPECT_EQ(choice.slot, 0);
  EXPECT_EQ(fences[0].count, 0u) << "the completed reader is released";
}

TEST(SourceUploadRing, APendingSlotIsNeverWrittenTheRingGrowsInstead) {
  FakeGpu gpu;
  std::array<Fence, kMaxSlots> fences{};
  auto done = [&](int r) { return gpu.isDone(r); };
  ASSERT_TRUE(fences[0].addReader(7, done));  // still encoding / in flight
  auto choice = chooseUploadSlot(fences, 1, 0, kMaxSlots, done);
  EXPECT_EQ(choice.action, UploadSlotAction::Grow);
  EXPECT_EQ(choice.slot, 1);

  ASSERT_TRUE(fences[1].addReader(8, done));
  choice = chooseUploadSlot(fences, 2, 1, kMaxSlots, done);
  EXPECT_EQ(choice.action, UploadSlotAction::Grow);
  EXPECT_EQ(choice.slot, 2);
}

TEST(SourceUploadRing, AnIdleNonCurrentSlotIsReusedBeforeGrowing) {
  FakeGpu gpu;
  std::array<Fence, kMaxSlots> fences{};
  auto done = [&](int r) { return gpu.isDone(r); };
  fences[0].addReader(1, done);
  fences[1].addReader(2, done);
  gpu.done.insert(1);
  const auto choice = chooseUploadSlot(fences, 2, 1, kMaxSlots, done);
  EXPECT_EQ(choice.action, UploadSlotAction::Write);
  EXPECT_EQ(choice.slot, 0);
}

TEST(SourceUploadRing, AFullPendingRingWaitsOnTheOldestWriteNeverOverwrites) {
  FakeGpu gpu;
  std::array<Fence, kMaxSlots> fences{};
  auto done = [&](int r) { return gpu.isDone(r); };
  for (int i = 0; i < kMaxSlots; ++i) {
    fences[static_cast<size_t>(i)].addReader(10 + i, done);
  }
  fences[0].writeSeq = 5;
  fences[1].writeSeq = 3;  // oldest
  fences[2].writeSeq = 9;  // current
  const auto choice = chooseUploadSlot(fences, kMaxSlots, 2, kMaxSlots, done);
  EXPECT_EQ(choice.action, UploadSlotAction::Wait);
  EXPECT_EQ(choice.slot, 1);
  EXPECT_EQ(fences[1].oldest(), 11);
}

// The rule over a long random-ish schedule: every Write lands on a slot whose
// every recorded reader is done, and the ring never exceeds its cap.
TEST(SourceUploadRing, NoWriteEverLandsOnASlotAPendingReaderSampled) {
  FakeGpu gpu;
  std::array<Fence, kMaxSlots> fences{};
  auto done = [&](int r) { return gpu.isDone(r); };
  int slotCount = 0;
  int current = -1;
  uint64_t seq = 0;
  int nextReader = 1;
  std::array<std::set<int>, kMaxSlots> sampledBy{};  // ground truth, independent of the fence
  for (int tick = 0; tick < 2000; ++tick) {
    // New frame most ticks.
    if (tick % 5 != 4) {
      auto choice = chooseUploadSlot(fences, slotCount, current, kMaxSlots, done);
      if (choice.action == UploadSlotAction::Grow) {
        ASSERT_LT(slotCount, kMaxSlots);
        slotCount = choice.slot + 1;
      } else if (choice.action == UploadSlotAction::Wait) {
        for (int r : sampledBy[static_cast<size_t>(choice.slot)]) gpu.done.insert(r);  // the wait
      }
      for (int r : sampledBy[static_cast<size_t>(choice.slot)]) {
        ASSERT_TRUE(gpu.isDone(r)) << "tick " << tick << " wrote slot " << choice.slot << " under reader " << r;
      }
      sampledBy[static_cast<size_t>(choice.slot)].clear();
      fences[static_cast<size_t>(choice.slot)].writeSeq = ++seq;
      current = choice.slot;
    }
    // One to three passes sample the current slot.
    for (int pass = 0; pass < 1 + tick % 3; ++pass) {
      const int reader = nextReader++;
      if (!fences[static_cast<size_t>(current)].addReader(reader, done)) {
        gpu.done.insert(fences[static_cast<size_t>(current)].oldest());
        ASSERT_TRUE(fences[static_cast<size_t>(current)].addReader(reader, done));
      }
      sampledBy[static_cast<size_t>(current)].insert(reader);
    }
    // The GPU completes readers out of order, sometimes lagging several ticks.
    for (int r = nextReader - 12; r < nextReader; ++r)
      if (r > 0 && (r * 7 + tick) % 4 == 0) gpu.done.insert(r);
  }
  EXPECT_LE(slotCount, kMaxSlots);
}

TEST(SourceUploadRing, AFenceRecordsAPassOnceAndRefusesOnlyWhenFullOfPendingReaders) {
  FakeGpu gpu;
  Fence fence;
  auto done = [&](int r) { return gpu.isDone(r); };
  EXPECT_TRUE(fence.addReader(1, done));
  EXPECT_TRUE(fence.addReader(1, done));
  EXPECT_EQ(fence.count, 1u);
  EXPECT_TRUE(fence.addReader(2, done));
  EXPECT_TRUE(fence.addReader(3, done));
  EXPECT_TRUE(fence.addReader(4, done));
  EXPECT_FALSE(fence.addReader(5, done)) << "four pending readers fill a 4-deep fence";
  gpu.done.insert(2);
  EXPECT_TRUE(fence.addReader(5, done)) << "a completed reader makes room";
  EXPECT_EQ(fence.oldest(), 1);
}

}  // namespace
