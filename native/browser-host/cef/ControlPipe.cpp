#include "cef/ControlPipe.h"

#include "cef/HostExit.h"

#include <cstdio>
#include <iostream>
#include <string>
#include <thread>
#include <utility>

namespace corevideo::browserhost {

ControlPipe::ControlPipe(std::shared_ptr<HostExit> exit, std::function<void()> onReload)
    : shared_(std::make_shared<Shared>()) {
  shared_->exit = std::move(exit);
  shared_->onReload = std::move(onReload);
}

ControlPipe::~ControlPipe() {
  std::lock_guard<std::mutex> lock(shared_->mutex);
  shared_->onReload = nullptr;
}

void ControlPipe::start() { std::thread([shared = shared_] { run(shared); }).detach(); }

void ControlPipe::run(std::shared_ptr<Shared> shared) {
  std::string line;
  while (std::getline(std::cin, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    // A writer that prefixes its stream with a UTF-8 BOM (.NET's redirected stdin does) must
    // still be heard.
    if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
    if (line == "reload") {
      std::fprintf(stderr, "[browser-host] reload requested\n");
      std::lock_guard<std::mutex> lock(shared->mutex);
      if (shared->onReload) shared->onReload();
    } else if (line == "quit") {
      shared->exit->request(kExitOk, "quit requested");
      return;
    }
  }
  shared->exit->request(kExitOk, "stdin closed");
}

}  // namespace corevideo::browserhost
