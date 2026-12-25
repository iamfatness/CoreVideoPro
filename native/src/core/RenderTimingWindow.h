#pragma once

// The Studio footer's RENDER cell (docs/reference/studio-status-strip.md): how long each Program render tick took over
// about the last second, against the frame budget. Owner-approved mockup 2026-12-24 ("RENDER 9.4 / 16.7 ms").
//
// What a sample is: one display tick of the render worker (rpc/JsonRpcServer.cpp), measured from the tick's start to the
// end of renderDisplayTick: the engine pre-read, the coreMutex wait and the render under the lock. It is the CPU time it took
// to produce the frame before the pacer sleeps, which is what makes a frame miss its deadline. It is NOT GPU completion and
// NOT output delivery (each output reports its own delivery). Deadline misses are the render cadence's own count for that
// tick (completion past its deadline plus any slots the catch-up skipped).
//
// Threads: one writer (the render worker, after the tick and with coreMutex released) and any number of readers (snapshot
// assembly, off coreMutex). Lock-free: every slot is a seqlock of plain atomics; a reader that races a write skips that slot.
// The reader does the sort, never the render thread.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace corevideo::core {

class RenderTimingWindow {
 public:
  // 1 s at 240 fps, with headroom; the window is by time, the ring only bounds memory.
  static constexpr std::size_t kCapacity = 512;
  static constexpr std::int64_t kDefaultWindowNs = 1'000'000'000;

  struct Summary {
    std::int64_t samples = 0;
    std::int64_t p95TickNs = 0;
    std::int64_t maxTickNs = 0;
    std::int64_t deadlineMisses = 0;
    std::int64_t windowNs = 0;
  };

  // Render worker only. endNs is a steady-clock timestamp (any epoch, the same one the reader passes as nowNs).
  void record(std::int64_t endNs, std::int64_t tickNs, std::int64_t deadlineMisses) noexcept {
    const auto index = next_.load(std::memory_order_relaxed);
    auto& slot = slots_[index % kCapacity];
    const auto seq = slot.seq.load(std::memory_order_relaxed);
    slot.seq.store(seq + 1, std::memory_order_relaxed);  // odd: writing
    std::atomic_thread_fence(std::memory_order_release);
    slot.endNs.store(endNs, std::memory_order_relaxed);
    slot.tickNs.store(tickNs < 0 ? 0 : tickNs, std::memory_order_relaxed);
    slot.misses.store(deadlineMisses < 0 ? 0 : deadlineMisses, std::memory_order_relaxed);
    slot.seq.store(seq + 2, std::memory_order_release);  // even: complete
    next_.store(index + 1, std::memory_order_release);
  }

  // Any thread. The 95th percentile (nearest rank) of the ticks that ended in (nowNs - windowNs, nowNs].
  Summary summarize(std::int64_t nowNs, std::int64_t windowNs = kDefaultWindowNs) const {
    Summary summary;
    summary.windowNs = windowNs;
    std::vector<std::int64_t> ticks;
    ticks.reserve(kCapacity);
    const auto written = next_.load(std::memory_order_acquire);
    const auto count = std::min<std::uint64_t>(written, kCapacity);
    for (std::uint64_t i = 0; i < count; ++i) {
      const auto& slot = slots_[(written - 1 - i) % kCapacity];
      const auto before = slot.seq.load(std::memory_order_acquire);
      if (before & 1u) continue;
      const auto endNs = slot.endNs.load(std::memory_order_relaxed);
      const auto tickNs = slot.tickNs.load(std::memory_order_relaxed);
      const auto misses = slot.misses.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (slot.seq.load(std::memory_order_relaxed) != before) continue;
      if (endNs > nowNs || nowNs - endNs >= windowNs) continue;
      ticks.push_back(tickNs);
      summary.deadlineMisses += misses;
      summary.maxTickNs = std::max(summary.maxTickNs, tickNs);
    }
    summary.samples = static_cast<std::int64_t>(ticks.size());
    if (!ticks.empty()) {
      // Nearest rank: the smallest value with at least 95 % of the samples at or below it.
      const auto rank = (ticks.size() * 95 + 99) / 100;
      const auto index = rank == 0 ? 0 : rank - 1;
      std::nth_element(ticks.begin(), ticks.begin() + static_cast<std::ptrdiff_t>(index), ticks.end());
      summary.p95TickNs = ticks[index];
    }
    return summary;
  }

 private:
  struct Slot {
    std::atomic<std::uint32_t> seq{0};
    std::atomic<std::int64_t> endNs{0};
    std::atomic<std::int64_t> tickNs{0};
    std::atomic<std::int64_t> misses{0};
  };
  std::array<Slot, kCapacity> slots_{};
  std::atomic<std::uint64_t> next_{0};
};

}  // namespace corevideo::core
