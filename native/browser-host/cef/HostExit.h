#pragma once

// One exit decision per host process (OGraf lane 1, Task 4, #1571). Any thread
// (CEF UI thread, doorbell thread, stdin reader, main loop) may ask the host to
// stop; the first request wins and its code is the process exit code. The main
// thread waits on the event, tears CEF down and returns that code.
// The codes are the core's wire vocabulary: src/modules/BrowserHostExitMessage.h.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdio>

namespace corevideo::browserhost {

inline constexpr int kExitOk = 0;
inline constexpr int kExitStartFailed = 1;
inline constexpr int kExitRendererEnded = 2;
inline constexpr int kExitRuntimeMissing = 3;
inline constexpr int kExitFrameOutputFailed = 4;
inline constexpr int kExitProfileFolderRefused = 5;
inline constexpr int kExitAdapterMismatch = 7;
inline constexpr int kExitDeviceRemoved = 8;
// CEF stopped painting and did not answer a repaint request (Invalidate) for
// 2 s: in practice Chromium's GPU process ended and the relaunched one never
// reattached CEF's frame capturer (#1607, cef/PaintLiveness.h).
inline constexpr int kExitGpuLost = 9;
// OGraf harness mode: the control pipe to the core closed or broke (lane 2 Task 4).
inline constexpr int kExitControlPipeLost = 10;

class HostExit {
 public:
  HostExit() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
  ~HostExit() {
    if (event_ != nullptr) CloseHandle(event_);
  }
  HostExit(const HostExit&) = delete;
  HostExit& operator=(const HostExit&) = delete;

  // First caller wins. `reason` goes to stderr (the core's media-core.log).
  void request(int code, const char* reason) {
    bool expected = false;
    if (!requested_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
    code_.store(code, std::memory_order_release);
    std::fprintf(stderr, "[browser-host] exiting (code=%d): %s\n", code, reason != nullptr ? reason : "");
    std::fflush(stderr);
    SetEvent(event_);
  }

  [[nodiscard]] bool requested() const { return requested_.load(std::memory_order_acquire); }
  [[nodiscard]] int code() const { return code_.load(std::memory_order_acquire); }
  [[nodiscard]] HANDLE event() const { return event_; }

 private:
  HANDLE event_;
  std::atomic<bool> requested_{false};
  std::atomic<int> code_{kExitOk};
};

}  // namespace corevideo::browserhost
