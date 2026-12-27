#pragma once
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include "core/BoundedAsyncLog.h"

namespace corevideo::modules {
// Explicit headless fault injection. Disabled unless the source, the frame
// count and at least one valid duration are set. Sleeps only on the owning file
// worker, before a steady-state video WriteSample.
//   COREVIDEO_QA_RECORDING_STALL_MS: ONE stall (a wedged writer, #1030).
//   COREVIDEO_QA_RECORDING_SLOW_WRITE_MS: EVERY later write is that much slower
//     (a starved writer that still makes progress, #1636).
class RecordingWriteStallQa {
 public:
  RecordingWriteStallQa() {
    const char* source = std::getenv("COREVIDEO_QA_RECORDING_STALL_SOURCE");
    const char* after = std::getenv("COREVIDEO_QA_RECORDING_STALL_AFTER_FRAMES");
    if (!source || !after) return;
    const auto parse = [](const char* raw, int low, int high) {
      if (!raw) return 0;
      try {
        size_t used = 0;
        const int value = std::stoi(raw, &used);
        return raw[used] || value < low || value > high ? 0 : value;
      } catch (...) { return 0; }
    };
    const int frames = parse(after, 30, 36000);
    // Up to 10 s so a drill can hold a writer past the 4 s bounded join (#1030).
    const int stall = parse(std::getenv("COREVIDEO_QA_RECORDING_STALL_MS"), 1, 10000);
    const int slow = parse(std::getenv("COREVIDEO_QA_RECORDING_SLOW_WRITE_MS"), 1, 2000);
    if (!frames || (!stall && !slow)) return;
    source_ = source; milliseconds_ = stall; slowMilliseconds_ = slow; afterFrames_ = frames;
  }
  void beforeWrite(const std::string& source, int64_t written) {
    if ((milliseconds_ == 0 && slowMilliseconds_ == 0) || source != source_ || written < afterFrames_) return;
    if (slowMilliseconds_ > 0) {
      if (!slowLogged_) {
        slowLogged_ = true;
        core::nativeLogf("[recording-write-stall-qa] source=%s slow_write_ms=%d after_frames=%lld begin\n",
                         source.c_str(), slowMilliseconds_, static_cast<long long>(written));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(slowMilliseconds_));
    }
    if (used_ || milliseconds_ == 0) return;
    used_ = true;
    core::nativeLogf("[recording-write-stall-qa] source=%s duration_ms=%d after_frames=%lld begin\n",
                    source.c_str(), milliseconds_, static_cast<long long>(written));
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds_));
    core::nativeLogf("[recording-write-stall-qa] source=%s end\n", source.c_str());
  }
 private:
  std::string source_;
  int milliseconds_ = 0, slowMilliseconds_ = 0, afterFrames_ = 0;
  bool used_ = false, slowLogged_ = false;
};
}
