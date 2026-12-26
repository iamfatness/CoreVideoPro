#pragma once
// Windows media clips decoded on the GPU (#1590). Built only with the Media
// Foundation adapters (COREVIDEO_WITH_MF_ENCODER); see MediaGpuVideoFrames.cpp.
//
// A clip's Media Foundation source reader is handed a DXGI device manager, so
// its decoder runs on DXVA and returns NV12 (or P010) D3D11 textures. Each
// decoded texture is converted to BGRA by the GPU video processor and copied
// into a shared frame pool the compositor already reads (D3DVideoImage, the
// same leases WGC capture publishes), plus a monitor-pool copy while a monitor
// consumer exists. No pixel crosses to the CPU.
//
// One decode device (and its video processors) per adapter is shared by every
// clip on it; each clip owns only its frame pools, sized to what it can hold.
#include "modules/GpuVideoFrame.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

struct IMFDXGIDeviceManager;
struct IMFSample;
struct IMFMediaType;

namespace corevideo::modules {

struct MediaGpuVideoFrame {
  std::shared_ptr<const GpuVideoFrame> gpu;         // production pool (Program, Preview compositor)
  std::shared_ptr<const GpuVideoFrame> monitorGpu;  // monitor pool; null when none exists or no slot was free
  int width = 0;
  int height = 0;
};

// Why a clip is not (or no longer) on the GPU path. `retryable`: the cause can
// go away while the clip plays (no GPU compositor yet, the residency budget,
// a removed device); otherwise it is the codec or its decoder and holds for
// the clip's identity.
struct MediaGpuRefusal {
  std::string reason;
  bool retryable = false;
};

class MediaGpuVideoFrames {
 public:
  // The images one clip can hold at once, and so its pool size. The playout
  // queue takes a new frame only while it holds fewer than 3, so the queue and
  // the frame being written are 3 together; plus the frame on air; plus one
  // older frame still in a Program GPU read or the compositor's per-source
  // texture cache. A sixth is never needed for correctness: with every slot
  // lent the decoder waits (the queue still holds up to 100 ms at 30 fps).
  static constexpr size_t kProductionSlots = 5;
  // Same accounting for monitors: queued frames carry their monitor copy too,
  // and the monitor cache keeps one last-good image. A frame that finds no
  // free monitor slot has no monitor copy; monitors hold their last good
  // picture for it (MonitorInputCache), never blank.
  static constexpr size_t kMonitorSlots = 5;

  // A frame pool on the shared decode device of the Program compositor's
  // adapter. Null with a refusal when there is no GPU compositor or the
  // device cannot decode. `wake` is called (from a thread-pool thread) when a
  // started frame's GPU work completes.
  static std::unique_ptr<MediaGpuVideoFrames> create(std::function<void()> wake, MediaGpuRefusal& refusal);
  // Cheap check before switching a playing clip back to the GPU path: a GPU
  // compositor exists and the production budget has room for a pool of this
  // size. False with the reason otherwise.
  static bool feasible(int width, int height, MediaGpuRefusal& refusal);
  // Moves whenever a GPU consumer (compositor or monitor device) registers.
  static uint64_t consumerRevision();
  ~MediaGpuVideoFrames();
  MediaGpuVideoFrames(const MediaGpuVideoFrames&) = delete;
  MediaGpuVideoFrames& operator=(const MediaGpuVideoFrames&) = delete;

  IMFDXGIDeviceManager* deviceManager() const;
  const std::string& adapterName() const;
  // False once the device is removed or the Program compositor moved to
  // another adapter: the clip must leave this object and make a new one.
  bool usable() const;

  // True when a submitted frame can be placed: no frame is still converting
  // and the production pool has a free slot (or will be rebuilt for new
  // consumers). False is back-pressure: leave the next sample in the reader.
  bool canAccept();

  enum class Submit { Started, NotGpu, Failed };
  // Converts one decoded sample to BGRA and starts its pool copies. NotGpu:
  // the decoder returned a system-memory frame (software decode). Failed: the
  // GPU path broke (`refusal` says where and whether it can be retried).
  Submit submit(IMFSample* sample, IMFMediaType* currentType, MediaGpuRefusal& refusal);

  // The started frame once its GPU work has completed, blocking at most
  // `waitMs`; nullopt while it is still running (the wake callback fires
  // when it completes).
  std::optional<MediaGpuVideoFrame> completed(int waitMs);
  bool pending() const;
  // Forgets a started frame that belongs to a reader that is gone. Its pool
  // slot frees itself once the GPU work completes; the image is never lent.
  void discardPending();
  // A new reader: its decoder has new surfaces, drop the cached input views.
  void newReader();
  // Frames that got no monitor copy (no free monitor slot, or the monitor
  // pool refused by its budget) since creation.
  uint64_t monitorMisses() const;

 private:
  struct State;
  explicit MediaGpuVideoFrames(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace corevideo::modules
