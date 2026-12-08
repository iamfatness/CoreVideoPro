#pragma once

// Test-only seams into the Metal compositor's source upload ring (Task 9b).
// macOS only; nothing in the product calls these. Same posture as
// CompositorFaultInjection.h: no env var, command or config reaches them.

#include <atomic>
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

// Stage 2 Task 3: reads of the LIVE Program target (programTarget()) encoded by
// each tap during a render() whose slot the Program buffer admitted. Under the
// buffer every output must consume the delivered frame instead, so each must
// stay 0 (the anti-goal test, NoEnabledOutputReadsTheLiveTargetWhenBuffered).
struct BufferedLiveReads {
  std::uint64_t preview = 0;  // readPreviewViaGpuDownscale (thumbnail + pixel signature)
  std::uint64_t fullRes = 0;  // harvestAndKickFullResTap (programFullBgra)
  std::uint64_t encoder = 0;  // exportEncoderTexture (GPU stream ring)
  std::uint64_t camera = 0;   // dispatchVcamTap (virtual camera NV12)
};
BufferedLiveReads bufferedLiveReadsForTest(modules::ICompositor& compositor);

// Stage 2 Task 4: monitor passes (multiview, preview, source sheet) while the
// Program buffer is enabled and not failed. They encode on their own queue and
// never wait on the render thread. Review round 1 (R-B4): each pass KIND has
// its own in-flight slots, this many, and a pass that finds its kind's slot
// busy is SKIPPED (counted per kind) and republishes its surface.
constexpr long kMetalMonitorInflightPerKind = 1;
// Buffered Preview also keeps one replaceable CPU-side request.
constexpr long kMetalPreviewPendingLimit = 1;
std::uint64_t metalPreviewSubmissionsForTest(modules::ICompositor& compositor);
std::uint64_t metalPreviewPublicationsForTest(modules::ICompositor& compositor);
bool metalPreviewWorkerExitedForTest(modules::ICompositor& compositor);
// Commits a command buffer that blocks the MONITOR queue until the returned
// function is called (as stallMetalCompositorQueueForTest does for the render queue).
std::function<void()> stallMetalMonitorQueueForTest(modules::ICompositor& compositor);
// Every waitUntilCompleted and every blocking semaphore wait executed inside
// render, renderMultiview, renderPreview and renderSourceSheet.
std::uint64_t metalRenderThreadGpuWaitsForTest(modules::ICompositor& compositor);
// Monitor passes skipped (every kind) because their kind's slot was busy.
std::uint64_t metalMonitorPassesSkippedForTest(modules::ICompositor& compositor);
// Review round 1 (finding 5): the monitor queue and its glass scratch exist
// only once the Program buffer is prepared (gate on).
struct MetalMonitorResources {
  bool queue = false;
  bool glassScratch = false;
};
MetalMonitorResources metalMonitorResourcesForTest(modules::ICompositor& compositor);
// Review round 1 (R-B4): while armed, every monitor pass encoded on the monitor
// queue waits on the GPU for its own event; release completes the OLDEST held
// pass (false if none is held). Disarming releases every held pass.
void armMetalMonitorPassHoldsForTest(modules::ICompositor& compositor, bool armed);
bool releaseOldestMetalMonitorPassHoldForTest(modules::ICompositor& compositor);
// Waits (real time as a ceiling only) until `completed` monitor passes have
// completed on the GPU. False on timeout.
bool waitForMonitorPassesForTest(modules::ICompositor& compositor, std::uint64_t completed, int timeoutMs);

// Process-wide count of Metal compositor pipeline builds (the one-time device +
// shader library + pipeline-state work in ensurePipeline). The compositor bumps
// it once per build; a test reads it to prove warmUp() did the build and the
// first render did not. A relaxed counter: no product code reads it.
inline std::atomic<uint64_t>& metalPipelineBuildCounter() noexcept {
  static std::atomic<uint64_t> builds{0};
  return builds;
}
inline void noteMetalPipelineBuildForTest() noexcept {
  metalPipelineBuildCounter().fetch_add(1, std::memory_order_relaxed);
}
inline uint64_t metalPipelineBuildsForTest() noexcept {
  return metalPipelineBuildCounter().load(std::memory_order_relaxed);
}

}  // namespace corevideo::compositor
