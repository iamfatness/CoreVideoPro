#pragma once

// OGraf lane 2 Task 4: the host's end of the framed control pipe to the core
// (spec §8.1). The core creates the pipe (\\.\pipe\CoreVideoPro.ograf.<pid>.<n>.<g>)
// before it spawns the host; the host connects as its only client.
//   - Core -> host frames reach `onMessage` on the reader thread (it must only
//     post work, cef/UiTask.h).
//   - send() frames JSON from any thread.
//   - EOF, a broken pipe or a protocol error is exit 10 (kExitControlPipeLost);
//     the core restarts the host with backoff. Stdin EOF still means quit.
// Overlapped I/O, so a pending read never blocks a write on the same handle.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace corevideo::browserhost {

class HostExit;

class OgrafChannel {
 public:
  using OnMessage = std::function<void(std::string json)>;
  OgrafChannel(std::shared_ptr<HostExit> exit, std::wstring pipeName, OnMessage onMessage);
  ~OgrafChannel();
  OgrafChannel(const OgrafChannel&) = delete;
  OgrafChannel& operator=(const OgrafChannel&) = delete;

  // Opens the pipe (waits up to 5 s for it). False sets `error`.
  bool connect(std::string& error);
  void start();
  // Drops the frame (and logs) when it is over 1 MiB or the pipe is gone.
  void send(std::string_view json);
  // Stops the reader; later sends are dropped.
  void stop();

 private:
  void run();

  std::shared_ptr<HostExit> exit_;
  std::wstring pipeName_;
  OnMessage onMessage_;
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  HANDLE stop_ = nullptr;
  HANDLE writeEvent_ = nullptr;
  std::mutex writeMutex_;
  std::thread reader_;
  bool stopped_ = false;  // under writeMutex_
};

}  // namespace corevideo::browserhost
