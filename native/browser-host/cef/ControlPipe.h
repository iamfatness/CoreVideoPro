#pragma once

// The host's control channel (OGraf lane 1, Task 4, #1571): stdin lines from the
// core. "reload" reloads the page, "quit" exits, and EOF (the core died or
// dropped the source) exits, so there are never orphan hosts. Enough for browser
// sources; the framed duplex channel arrives with the OGraf renderer plan
// (spec §8.1).

#include <functional>
#include <thread>

namespace corevideo::browserhost {

class HostExit;

class ControlPipe {
 public:
  // `onReload` runs on the reader thread; it must only post work.
  ControlPipe(HostExit& exit, std::function<void()> onReload);
  ~ControlPipe();
  ControlPipe(const ControlPipe&) = delete;
  ControlPipe& operator=(const ControlPipe&) = delete;

  void start();

 private:
  void run();

  HostExit& exit_;
  std::function<void()> onReload_;
  std::thread thread_;
};

}  // namespace corevideo::browserhost
