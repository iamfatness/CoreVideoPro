#pragma once
#include <chrono>
#include <cstdlib>
#include <string>

namespace corevideo::modules {
// #1030 / #1636: the bounds one recording close uses, shared by the Media
// Foundation sink (which waits for its file writers) and AsyncEncoderSink
// (which reports the close in its evidence), so both judge a close the same way.
//
// A writer that makes NO progress for recordingTrackJoinBound() is wedged and
// is abandoned. A writer that keeps making progress is waited for, up to
// recordingFinalizeCeiling() for the whole close.
namespace recording_close_detail {
inline std::chrono::milliseconds fromEnvironment(const char* name, int fallback, int low, int high) {
  const char* raw = std::getenv(name);
  if (!raw || !*raw) return std::chrono::milliseconds(fallback);
  try {
    size_t used = 0;
    const int ms = std::stoi(raw, &used);
    if (raw[used] || ms < low || ms > high) return std::chrono::milliseconds(fallback);
    return std::chrono::milliseconds(ms);
  } catch (...) {
    return std::chrono::milliseconds(fallback);
  }
}
}  // namespace recording_close_detail

// COREVIDEO_RECORDING_TRACK_JOIN_BOUND_MS (50..60000) overrides it for drills and tests.
inline std::chrono::milliseconds recordingTrackJoinBound() {
  return recording_close_detail::fromEnvironment("COREVIDEO_RECORDING_TRACK_JOIN_BOUND_MS", 4000, 50, 60000);
}

// COREVIDEO_RECORDING_TRACK_FINALIZE_CEILING_MS (1000..600000) overrides it.
inline std::chrono::milliseconds recordingFinalizeCeiling() {
  return recording_close_detail::fromEnvironment("COREVIDEO_RECORDING_TRACK_FINALIZE_CEILING_MS", 60000, 1000, 600000);
}
}  // namespace corevideo::modules
