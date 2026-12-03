#pragma once

#include "modules/Interfaces.h"

#include <cstddef>
#include <cstdio>

namespace corevideo::core {

// Task 9 instrumentation (mac monitor-lock study §3, 2026-12-02): the suffix the
// `[render] stages` line gains when the compositor reports per-pass timings
// (Metal): the window's average measured GPU time per Program and multiview
// command buffer, and the window's source uploads split by the pass that paid
// for them. `now`/`last` are cumulative snapshots; the suffix is their delta.
//
// Writes "" when the compositor reports nothing (D3D11), so that line is
// byte-identical there. Formats into the caller's buffer: no allocation on the
// render thread.
inline void formatCompositorPassStatsSuffix(char* out, std::size_t capacity,
                                            const modules::CompositorSourceTexStats& now,
                                            const modules::CompositorSourceTexStats& last) {
  if (capacity == 0) return;
  out[0] = '\0';
  if (!now.passTimingsReported) return;
  const auto averageMs = [](std::uint64_t ns, std::uint64_t buffers) {
    return buffers == 0 ? 0.0 : static_cast<double>(ns) / static_cast<double>(buffers) / 1'000'000.0;
  };
  const auto delta = [](std::uint64_t a, std::uint64_t b) {
    return static_cast<long long>(a >= b ? a - b : 0);
  };
  std::snprintf(out, capacity, " gpu-program=%.2f gpu-mv=%.2f uploads[program=%lld mv=%lld pv=%lld sheet=%lld]",
                averageMs(now.gpuProgramNs - last.gpuProgramNs, now.gpuProgramBuffers - last.gpuProgramBuffers),
                averageMs(now.gpuMultiviewNs - last.gpuMultiviewNs,
                          now.gpuMultiviewBuffers - last.gpuMultiviewBuffers),
                delta(now.uploadsByPass[0], last.uploadsByPass[0]), delta(now.uploadsByPass[1], last.uploadsByPass[1]),
                delta(now.uploadsByPass[2], last.uploadsByPass[2]), delta(now.uploadsByPass[3], last.uploadsByPass[3]));
}

}  // namespace corevideo::core
