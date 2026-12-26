#pragma once

// The host's control channel (OGraf lane 1, Task 4, #1571): stdin lines from the
// core. "reload" reloads the page, "quit" exits, and EOF (the core died or
// dropped the source) exits, so there are never orphan hosts. Enough for browser
// sources; the framed duplex channel arrives with the OGraf renderer plan
// (spec §8.1).
//
// A blocking stdin read cannot be interrupted, so the reader thread is detached
// at teardown. It owns everything it touches (shared state: the HostExit and
// the reload callback), and the destructor disarms the callback, so a line or
// EOF that arrives during or after teardown reaches nothing that was freed and
// keeps no browser client alive.

#include <functional>
#include <memory>
#include <mutex>

namespace corevideo::browserhost {

class HostExit;

class ControlPipe {
 public:
  // `onReload` runs on the reader thread; it must only post work.
  ControlPipe(std::shared_ptr<HostExit> exit, std::function<void()> onReload);
  ~ControlPipe();
  ControlPipe(const ControlPipe&) = delete;
  ControlPipe& operator=(const ControlPipe&) = delete;

  void start();

 private:
  struct Shared {
    std::shared_ptr<HostExit> exit;
    std::mutex mutex;
    std::function<void()> onReload;  // cleared at teardown
  };
  static void run(std::shared_ptr<Shared> shared);

  std::shared_ptr<Shared> shared_;
};

}  // namespace corevideo::browserhost
