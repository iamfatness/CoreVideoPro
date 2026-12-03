#pragma once

// Test-only seams into the Metal compositor's source upload ring (Task 9b).
// macOS only; nothing in the product calls these. Same posture as
// CompositorFaultInjection.h: no env var, command or config reaches them.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace corevideo::modules {
class ICompositor;
}

namespace corevideo::compositor {

struct MetalSourceRingDiagnostics {
  bool found = false;
  bool linear = false;  // slots are linear buffer-backed textures (memcpy uploads)
  int slotCount = 0;
  int currentSlot = -1;
  std::vector<int64_t> slotFrameIds;     // the frame each slot holds
  std::vector<int> slotPendingReaders;   // command buffers still sampling each slot
  uint64_t ringWaits = 0;                // compositor-wide: uploads that waited for the GPU
  uint64_t ringGrows = 0;                // compositor-wide: slots created
};

// Forces NEW ring slots to use tiled textures + replaceRegion (the pre-9b
// upload) so a test can compare both paths pixel for pixel. Global.
void setMetalTiledSourceUploadsForTest(bool tiled);

MetalSourceRingDiagnostics metalSourceRingForTest(modules::ICompositor& compositor, const std::string& participantId);

// Commits a command buffer that blocks the compositor's queue until the
// returned function is called. Empty function if unavailable.
std::function<void()> stallMetalCompositorQueueForTest(modules::ICompositor& compositor);

}  // namespace corevideo::compositor
