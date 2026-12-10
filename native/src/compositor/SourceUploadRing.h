#pragma once

// Source upload ring ownership rule (Task 9b, F1a). Pure, GPU-free, so the
// rule is unit-tested with fake readers (SourceUploadRingTest) and the Metal
// adapter instantiates it with id<MTLCommandBuffer>.
//
// THE RULE: a ring slot's memory may be written by the CPU only when every
// command buffer that sampled it has finished on the GPU. A reader is recorded
// at BIND time (while its command buffer is still being encoded, so an
// uncommitted buffer counts as pending), and is dropped only once `isDone`
// says the GPU completed it. A caller can also reserve slots for external
// readers. The oldest eligible slot is the wait target at the cap. Reserved
// slots are never offered as write or wait targets.
//
// Allocation-free: readers live in a fixed array per slot, and slots in a fixed
// array per ring. Growth (a new slot) is the caller's one-time allocation,
// bounded by kMaxSlots.

#include <array>
#include <cstddef>
#include <cstdint>

namespace corevideo::compositor {

template <typename Reader, std::size_t MaxReaders = 8>
struct SourceSlotFence {
  std::array<Reader, MaxReaders> readers{};
  std::size_t count = 0;
  uint64_t writeSeq = 0;  // ring-wide sequence of the last CPU write into this slot

  // Drops every reader the GPU has finished. Order of the survivors is kept
  // (oldest first), so waitTarget() names the oldest pending reader.
  template <typename IsDone>
  void prune(IsDone&& isDone) {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count; ++i) {
      if (!isDone(readers[i])) {
        if (kept != i) readers[kept] = readers[i];
        ++kept;
      }
    }
    for (std::size_t i = kept; i < count; ++i) readers[i] = Reader{};
    count = kept;
  }

  template <typename IsDone>
  bool idle(IsDone&& isDone) {
    prune(isDone);
    return count == 0;
  }

  // Records `reader` as sampling this slot. A pass that binds the same slot for
  // several layers records it once. Returns false only when the fence is full of
  // PENDING readers; the caller must then wait for oldest() before binding.
  template <typename IsDone>
  bool addReader(const Reader& reader, IsDone&& isDone) {
    for (std::size_t i = 0; i < count; ++i)
      if (readers[i] == reader) return true;
    if (count == MaxReaders) prune(isDone);
    if (count == MaxReaders) return false;
    readers[count++] = reader;
    return true;
  }

  const Reader& oldest() const { return readers[0]; }
};

enum class UploadSlotAction {
  Write,  // `slot` is idle: write into it now
  Grow,   // every slot is pending and the ring is under its cap: create slot `slot`, then write
  Wait,   // every slot is pending at the cap: wait for `slot`'s readers, then write into it
  Unavailable,  // all slots are reserved by their owners
};

struct UploadSlotChoice {
  UploadSlotAction action = UploadSlotAction::Write;
  int slot = 0;
};

// Chooses where a new frame's upload goes. Prefers the CURRENT slot when it is
// idle (in place, so a ring the GPU drains every tick never grows past one
// slot), then any idle slot, then growth, then a wait on the slot written
// longest ago. Never returns Write for a slot with a pending reader.
template <typename Fence, std::size_t N, typename IsDone, typename CanReuse = decltype([](int) { return true; })>
UploadSlotChoice chooseUploadSlot(std::array<Fence, N>& fences, int slotCount, int current, int maxSlots,
                                  IsDone&& isDone, CanReuse canReuse = {}) {
  if (slotCount <= 0) return {UploadSlotAction::Grow, 0};
  if (current >= 0 && current < slotCount && canReuse(current) && fences[static_cast<std::size_t>(current)].idle(isDone))
    return {UploadSlotAction::Write, current};
  for (int i = 0; i < slotCount; ++i)
    if (i != current && canReuse(i) && fences[static_cast<std::size_t>(i)].idle(isDone)) return {UploadSlotAction::Write, i};
  const int cap = maxSlots < static_cast<int>(N) ? maxSlots : static_cast<int>(N);
  if (slotCount < cap) return {UploadSlotAction::Grow, slotCount};
  int oldest = -1;
  for (int i = 0; i < slotCount; ++i)
    if (canReuse(i) && (oldest < 0 ||
        fences[static_cast<std::size_t>(i)].writeSeq < fences[static_cast<std::size_t>(oldest)].writeSeq)) oldest = i;
  return oldest >= 0 ? UploadSlotChoice{UploadSlotAction::Wait, oldest}
                     : UploadSlotChoice{UploadSlotAction::Unavailable, -1};
}

}  // namespace corevideo::compositor
