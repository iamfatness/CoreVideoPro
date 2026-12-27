#pragma once

// #1669: the Program buffer's preparation timing as sampled percentiles.
//
// `[program-buffer-prepare]` used to log one slot only when it took 10 ms or
// more, at most once a second. A median of those lines is a median of outliers:
// the 4K investigation read "gpu_completion_us median 10.3 ms" from 18 such lines
// while most preparations were far faster. This keeps every sample of a 10 s
// window (bounded, no allocation after construction) and returns one line per
// window with p50 / p95 / max of the GPU completion and the readback copy.
//
// Preparation thread only (D3DProgramBuffer::prepareLoop). Pure: tests in
// tests/ProgramCaptureReadinessTest.cpp.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

namespace corevideo::modules {

class ProgramPreparationTiming {
 public:
  static constexpr std::chrono::seconds kWindow{10};
  // 10 s at 60 fps with headroom; samples past it in one window are counted, not kept.
  static constexpr std::size_t kCapacity = 1024;

  // Records one preparation. Returns the window's line when this sample closes
  // a window of kWindow or more (the sample belongs to the closing window).
  std::optional<std::string> add(std::int64_t gpuCompletionUs, std::int64_t readbackCopyUs,
                                 std::chrono::steady_clock::time_point now) {
    if (count_ == 0) windowStart_ = now;
    if (kept_ < kCapacity) {
      gpu_[kept_] = gpuCompletionUs;
      readback_[kept_] = readbackCopyUs;
      ++kept_;
    }
    gpuMax_ = (std::max)(gpuMax_, gpuCompletionUs);
    readbackMax_ = (std::max)(readbackMax_, readbackCopyUs);
    ++count_;
    if (now - windowStart_ < kWindow) return std::nullopt;
    const double seconds = std::chrono::duration<double>(now - windowStart_).count();
    char line[320];
    std::snprintf(line, sizeof line,
        "[program-buffer-prepare] window_s=%.0f samples=%zu gpu_completion_us=[p50=%lld p95=%lld max=%lld] "
        "readback_copy_us=[p50=%lld p95=%lld max=%lld]\n",
        seconds, count_,
        static_cast<long long>(percentile(gpu_, 50)), static_cast<long long>(percentile(gpu_, 95)),
        static_cast<long long>(gpuMax_),
        static_cast<long long>(percentile(readback_, 50)), static_cast<long long>(percentile(readback_, 95)),
        static_cast<long long>(readbackMax_));
    count_ = kept_ = 0;
    gpuMax_ = readbackMax_ = 0;
    return std::string(line);
  }

 private:
  // Nearest rank over the kept samples: the smallest value with at least p % at or below it.
  std::int64_t percentile(const std::array<std::int64_t, kCapacity>& values, int p) const {
    if (kept_ == 0) return 0;
    const std::size_t rank = (kept_ * static_cast<std::size_t>(p) + 99) / 100;
    const std::size_t index = rank == 0 ? 0 : rank - 1;
    std::array<std::int64_t, kCapacity> sorted = values;  // keep the other percentile's input intact
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(index),
                     sorted.begin() + static_cast<std::ptrdiff_t>(kept_));
    return sorted[index];
  }

  std::array<std::int64_t, kCapacity> gpu_{};
  std::array<std::int64_t, kCapacity> readback_{};
  std::size_t kept_ = 0;
  std::size_t count_ = 0;
  std::int64_t gpuMax_ = 0;
  std::int64_t readbackMax_ = 0;
  std::chrono::steady_clock::time_point windowStart_{};
};

}  // namespace corevideo::modules
