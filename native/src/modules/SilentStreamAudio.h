#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace corevideo::modules {

// #1708: the silent stream's audio (no Program audio). The sender writes zeros
// into FFmpeg's PCM input as the video goes in, so FFmpeg's audio and video
// timelines stay the same length: silence is paced by the VIDEO WRITTEN, not by a
// wall clock, and can never drift from it however long the show runs.
struct SilentStreamAudio {
  static constexpr int kChannels = 2;
  static constexpr int kSampleRate = 48000;
  // At most this many sample frames per call (200 ms), so a late call catches up
  // in steps instead of one burst.
  static constexpr int64_t kMaxCatchUpFrames = 9600;

  // Sample frames of silence still owed for `videoDuration100ns` of video
  // written, given `framesWritten` already; never negative, at most the cap.
  [[nodiscard]] static int64_t framesDue(int64_t videoDuration100ns, int64_t framesWritten) {
    if (videoDuration100ns <= 0) return 0;
    // Integer arithmetic on the whole duration: no per-call rounding to accumulate.
    const int64_t owed = videoDuration100ns * kSampleRate / 10'000'000 - framesWritten;
    return (std::max)(int64_t{0}, (std::min)(owed, kMaxCatchUpFrames));
  }

  // Video written on the raw path by THIS process: whole frames at the stream
  // fps since `framesAtProcessStart`. The sender's frame counter spans the run
  // and is not reset by an in-run FFmpeg restart (a size, bitrate or fps
  // change), so each process counts from its own baseline; otherwise a new
  // process would be owed the whole earlier run as silence.
  [[nodiscard]] static int64_t rawVideoDuration100ns(int64_t framesNow, int64_t framesAtProcessStart, int fps) {
    const int64_t frames = framesNow - framesAtProcessStart;
    return fps > 0 && frames > 0 ? frames * 10'000'000 / fps : 0;
  }
};

// #1708: the Windows PCM writer's queue holds at most 5 s of the PROCESS's audio
// layout. A silent stream has no Program layout (0 x 0); a bound built from that
// was 20 bytes and dropped every buffer of silence.
[[nodiscard]] inline size_t pcmQueueBoundBytes(int channels, int sampleRate) {
  return static_cast<size_t>((std::max)(1, sampleRate)) * static_cast<size_t>((std::max)(1, channels)) *
         sizeof(float) * 5;
}

}  // namespace corevideo::modules
