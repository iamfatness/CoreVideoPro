#pragma once
// Windows media clips decoded on the GPU (#1590). Built only with the Media
// Foundation adapters (COREVIDEO_WITH_MF_ENCODER); see MediaGpuVideoFrames.cpp.
//
// A clip's Media Foundation source reader is handed this object's DXGI device
// manager, so its decoder runs on DXVA and returns NV12 (or P010) D3D11
// textures. Each decoded texture is converted to BGRA by the GPU video
// processor and copied into a shared frame pool the compositor already reads
// (D3DVideoImage, the same leases WGC capture publishes), plus a monitor-pool
// copy while a monitor consumer exists. No pixel crosses to the CPU.
#include "modules/GpuVideoFrame.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

struct IMFDXGIDeviceManager;
struct IMFSample;
struct IMFMediaType;

namespace corevideo::modules {

struct MediaGpuVideoFrame {
  std::shared_ptr<const GpuVideoFrame> gpu;         // production pool (Program, Preview compositor)
  std::shared_ptr<const GpuVideoFrame> monitorGpu;  // monitor pool; null when no monitor consumer exists
  int width = 0;
  int height = 0;
};

class MediaGpuVideoFrames {
 public:
  // Frames a clip can hold at once: its playout queue (3), the on-air frame,
  // Program's in-flight reads and composition, the decoder's newest frame,
  // and one free slot to write into.
  static constexpr size_t kProductionSlots = 10;
  static constexpr size_t kMonitorSlots = 4;

  // A decode device on the adapter of the Program compositor (the first
  // registered non-monitor D3DVideoConsumer). Null, with `reason`, when there
  // is no GPU compositor or the device cannot decode.
  static std::unique_ptr<MediaGpuVideoFrames> create(std::string& reason);
  ~MediaGpuVideoFrames();
  MediaGpuVideoFrames(const MediaGpuVideoFrames&) = delete;
  MediaGpuVideoFrames& operator=(const MediaGpuVideoFrames&) = delete;

  IMFDXGIDeviceManager* deviceManager() const;
  const std::string& adapterName() const;

  // True when a submitted frame can be placed: no frame is still converting
  // and the production pool has a free slot (or will be rebuilt for new
  // consumers). False is back-pressure: leave the next sample in the reader.
  bool canAccept();

  enum class Submit { Started, NotGpu, Failed };
  // Converts one decoded sample to BGRA and starts its pool copies. NotGpu:
  // the decoder returned a system-memory frame (software decode). Failed: the
  // GPU path broke (`reason` says where). Both mean "use the CPU path".
  Submit submit(IMFSample* sample, IMFMediaType* currentType, std::string& reason);

  // The started frame once its GPU work has completed, waiting at most
  // `waitMs`; nullopt while it is still running (call again later).
  std::optional<MediaGpuVideoFrame> completed(int waitMs);
  bool pending() const;
  // Forgets a started frame that belongs to a reader that is gone. Its pool
  // slot frees itself once the GPU work completes; the image is never lent.
  void discardPending();

 private:
  struct State;
  explicit MediaGpuVideoFrames(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace corevideo::modules
