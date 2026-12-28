#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace corevideo::modules {
// One ISO the recording retains frames for. width/height 0 = unknown: priced at
// the Program size (the conservative bound).
struct RecordingQueueSource {
  std::string id;
  int width = 0;
  int height = 0;
};

// A separate recording retention bound, using the same 512 MiB ceiling as
// frame-preparation ownership. It is not a reservation from that GPU pool.
// Account raw references conservatively: file FIFO + dispatch handoff + in-flight,
// the Program at its dispatch depth and each ISO at its own size and dispatch depth.
struct RecordingQueuePolicy {
  static constexpr uint64_t budgetBytes = 512ull * 1024 * 1024;
  // #1656 (owner ruling 2026-12-27: ~1 GB ceiling): the startup burst. A take with
  // eight 1080p ISOs holds about one second of every track while the ISO encoders
  // open; past this the oldest held frame is shed and counted, never silent.
  static constexpr uint64_t startupBudgetBytes = 1024ull * 1024 * 1024;
  // #1656: the audio every file may queue: 96 x 960 samples (1.92 s at 48 kHz),
  // reserved per file in the budget below. A file's steady audio limit is never
  // less: its picture limit (depth/fps) left no headroom, so audio, which arrives
  // ahead of the matching picture, was refused during a short writer stall while
  // no picture was. The packet limit only backs the sample limit (10 ms packets).
  static constexpr uint64_t audioReserveSamples = 96ull * 960;
  // #1656: a file keeps its startup budget until its queue has stayed within the
  // steady budget this long (live: every encoder of an 8-ISO take stalls 0.3-0.7 s
  // about a second in, after its first output).
  static constexpr int steadyHoldMs = 2000;
  static constexpr size_t audioPacketCapacity = 1024;
  static uint64_t steadyAudioSamples(int depth, int fps) {
    const uint64_t pictures = 48000ull * static_cast<uint64_t>(depth > 0 ? depth : 1) /
                              static_cast<uint64_t>(fps > 0 ? fps : 1);
    return pictures > audioReserveSamples ? pictures : audioReserveSamples;
  }
  static constexpr int dispatchDepth = 6;     // Program
  static constexpr int isoDispatchDepth = 4;  // each ISO
  static constexpr int minDepth = 4;
  static constexpr int maxDepth = 30;

  static bool accepts(int depth, int width, int height, bool programNv12, const std::vector<RecordingQueueSource>& sources) {
    if (depth < minDepth || depth > maxDepth || width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        sources.size() > 8) return false;
    const uint64_t programPixels = static_cast<uint64_t>(width) * height;
    const uint64_t program = programPixels * (programNv12 ? 3 : 8) / 2 + 320 * 180 * 4;
    uint64_t isoFrame = 0;
    for (const auto& source : sources) {
      const uint64_t pixels = source.width > 0 && source.height > 0
          ? static_cast<uint64_t>(source.width) * source.height : programPixels;
      isoFrame += pixels * (source.id.rfind("zoom:", 0) == 0 ? 3 : 8) / 2;
    }
    // Audio is canonical stereo float at 48k, bounded separately per file.
    const uint64_t audio = static_cast<uint64_t>(sources.size() + 1) * audioReserveSamples * 2 * sizeof(float) * 2;
    return program * (depth + dispatchDepth + 1) + isoFrame * (depth + isoDispatchDepth + 1) + audio <= budgetBytes;
  }
  // Legacy form: ISO sizes unknown, each priced at the Program size.
  static bool accepts(int depth, int width, int height, bool programNv12, const std::vector<std::string>& sources) {
    std::vector<RecordingQueueSource> sized;
    sized.reserve(sources.size());
    for (const auto& id : sources) sized.push_back({id, 0, 0});
    return accepts(depth, width, height, programNv12, sized);
  }
  // #1521: the largest depth in [minDepth, requested] that fits the budget, or 0 when
  // none does. A recording that fits at a shallower queue runs there, named in a
  // warning, instead of being refused.
  static int fittingDepth(int requested, int width, int height, bool programNv12,
                          const std::vector<RecordingQueueSource>& sources) {
    for (int depth = requested < maxDepth ? requested : maxDepth; depth >= minDepth; --depth)
      if (accepts(depth, width, height, programNv12, sources)) return depth;
    return 0;
  }
};
}
