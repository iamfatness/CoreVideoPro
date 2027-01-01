#pragma once

// OGraf lane 2 Task 5: the core's end of one OGraf target host's control pipe
// (spec §8.1; framing modules/OgrafFraming.h). One pipe per host generation,
// created before the host is spawned:
//   \\.\pipe\CoreVideoPro.ograf.<corePid>.<ordinal>.<generation>
// PIPE_REJECT_REMOTE_CLIENTS, one instance, and a DACL for the current user only.
// Its own I/O thread (overlapped): frames from the host reach `onMessage`;
// send() queues a frame and never blocks the caller (the RPC or supervisor
// thread). The host's end is browser-host/cef/OgrafChannel.

#include <functional>
#include <memory>
#include <string>

namespace corevideo::ograf {

std::string ografPipeName(uint32_t corePid, uint32_t ordinal, uint64_t generation);

class OgrafCorePipe {
 public:
  using OnMessage = std::function<void(const std::string& json)>;
  // nullptr with `error` set when the pipe cannot be created (or off Windows).
  static std::shared_ptr<OgrafCorePipe> create(const std::string& name, OnMessage onMessage, std::string& error);
  virtual ~OgrafCorePipe() = default;
  virtual bool send(const std::string& json) = 0;
  virtual void close() = 0;
};

}  // namespace corevideo::ograf
