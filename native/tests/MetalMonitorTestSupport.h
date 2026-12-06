#pragma once

#include "compositor/CompositorFaultInjection.h"
#include "compositor/MetalCompositorTestHooks.h"
#include "modules/Interfaces.h"

#include <chrono>
#include <thread>

namespace corevideo::testing {

inline modules::ProgramFrameSharedTexture waitForMetalMonitorPublication(
    modules::ICompositor& compositor, compositor::MonitorPass pass, std::uint64_t count) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (compositor::metalMonitorPublicationsForTest(compositor, pass) < count) {
    if (std::chrono::steady_clock::now() >= deadline) return {};
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  return compositor::takeMetalMonitorPublicationForTest(compositor, pass);
}

}  // namespace corevideo::testing
