#include "cef/ControlPipe.h"

#include "cef/HostExit.h"

#include <cstdio>
#include <iostream>
#include <string>
#include <utility>

namespace corevideo::browserhost {

ControlPipe::ControlPipe(HostExit& exit, std::function<void()> onReload)
    : exit_(exit), onReload_(std::move(onReload)) {}

ControlPipe::~ControlPipe() {
  // A blocking getline cannot be interrupted portably. The reader only posts
  // work and requests exit, so it is detached at shutdown and dies with the
  // process.
  if (thread_.joinable()) thread_.detach();
}

void ControlPipe::start() { thread_ = std::thread([this] { run(); }); }

void ControlPipe::run() {
  std::string line;
  while (std::getline(std::cin, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    // A writer that prefixes its stream with a UTF-8 BOM (.NET's redirected stdin does) must
    // still be heard.
    if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
    if (line == "reload") {
      std::fprintf(stderr, "[browser-host] reload requested\n");
      if (onReload_) onReload_();
    } else if (line == "quit") {
      exit_.request(kExitOk, "quit requested");
      return;
    }
  }
  exit_.request(kExitOk, "stdin closed");
}

}  // namespace corevideo::browserhost
