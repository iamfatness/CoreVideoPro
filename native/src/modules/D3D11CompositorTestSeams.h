#pragma once

// Tests only, D3D11 builds (review of #1494). Reaches the monitor backend
// compositor the isolated monitor worker builds, without the worker, so a test
// can construct, fail and rebuild one deterministically.

#include "modules/Interfaces.h"

#include <functional>
#include <memory>

namespace corevideo::modules {

class MultiviewEncodeTapSet;

struct MonitorBackendForTest {
  std::unique_ptr<ICompositor> compositor;
  // The backend's one encode-tap adoption point (the monitor worker's maintenance).
  std::function<bool()> adoptEncodeTaps;
};

// A monitor backend exporting `encodeTaps`, on its own device. Throws what the
// backend constructor throws.
MonitorBackendForTest createD3D11MonitorBackendForTest(std::shared_ptr<MultiviewEncodeTapSet> encodeTaps);

// The next `count` monitor backends throw right after claiming their encode taps.
void failMonitorBackendsAfterClaimForTest(int count);

// The production Program compositor (inline monitors, no CPU source preparation)
// on a WARP device instead of the hardware GPU, so pixel goldens do not depend on
// the GPU or driver (D3D11OutputWatermarkTest). nullptr when WARP is unavailable.
std::unique_ptr<ICompositor> createD3D11WarpCompositorForTest();

}  // namespace corevideo::modules
