#pragma once

#include <cstdint>

namespace corevideo::core {

// Program frames the unbuffered video-out tick never took.
//
// The render thread bumps a publish sequence each time it replaces the latest
// Program frame; the video-out tick copies whatever frame is latest when it
// gets there. If the sequence moved by more than one since the tick's last
// copy, every publish in between was replaced before anyone took it, and
// that frame never reached the encoder or a stream sender.
//
// lastSeenSeq == 0 is the first observation (nothing taken yet, so nothing can
// have been skipped). A sequence that went backwards is a restart, not loss.
// Pure and allocation-free: called under coreMutex on the video-out thread.
[[nodiscard]] constexpr std::uint64_t coalescedProgramFrames(std::uint64_t lastSeenSeq,
                                                             std::uint64_t currentSeq) noexcept {
  if (lastSeenSeq == 0 || currentSeq <= lastSeenSeq) return 0;
  return currentSeq - lastSeenSeq - 1;
}

}  // namespace corevideo::core
