#pragma once

// Effective Program buffer depth (#1640; outputs zero-tolerance ruling 2026-12-27).
//
// The operator chooses 2 or 3 frames (Settings > Output > Program buffer; the
// COREVIDEO_PROGRAM_BUFFER_FRAMES the shell passes at launch). Above 1080p that
// choice has no margin: CEF rig run 4b (#1571, #1640) lost one Program frame in
// 30 min at 3840x2160 with 2 frames, a GPU completion + readback longer than one
// frame period (4K readbacks are normally 7-11 ms of the 16.7 ms frame), and none
// with 3. So a canvas above 1080p (wider than 1920 or taller than 1080) runs at
// least 3 frames; at or below 1080p, and at 3, the operator's choice stands.
// The cost is one frame of output latency, only above 1080p.
// Pure: tests/ProgramBufferDepthTest.cpp.

#include <algorithm>

namespace corevideo::modules {

inline constexpr int kProgramBufferFramesAboveHd = 3;

[[nodiscard]] constexpr int normalizedProgramBufferFrames(int configured) { return configured == 2 ? 2 : 3; }

[[nodiscard]] constexpr bool canvasAboveHd(int width, int height) { return width > 1920 || height > 1080; }

// The depth a Program buffer for a width x height canvas runs at.
[[nodiscard]] constexpr int effectiveProgramBufferFrames(int configured, int width, int height) {
  const int frames = normalizedProgramBufferFrames(configured);
  return canvasAboveHd(width, height) ? std::max(frames, kProgramBufferFramesAboveHd) : frames;
}

}  // namespace corevideo::modules
