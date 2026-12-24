#pragma once
#include "modules/CpuSourceGpuView.h"
#include <functional>

namespace corevideo::modules {
// Actual decoded-arrival tap. Offers occur before source playout/guest trim;
// Program selects the same token later and resolves only its exact ready view.
class CpuSourcePreparation {
 public:
  // kMaxActive 24 (was 16): two CoreVideo Edge nodes can feed all 16 Show Inputs over
  // NDI/SRT at once (owner ruling 2026-11-13), plus headroom for webcams/browser sources.
  static constexpr size_t kMaxSources = 64, kMaxActive = 24, kPendingPerSource = 28;
  // The latest pool build that did not produce a pool (failed or residency-refused).
  // Each one is also one "[cpu-source-preparation] pool build ..." log line.
  struct BuildFailure { std::string sourceId, step; int32_t hr = 0;
    uint64_t epoch = 0; int width = 0, height = 0; bool bgra = false, refused = false;
  };
  struct Stats { bool requested = false, supported = false;
    uint64_t prepared = 0, refused = 0, superseded = 0, failed = 0;
    size_t sources = 0, active = 0;
    BuildFailure lastFailure;
  };
  // Test-only resource/upload/device-status hooks; no command/settings/environment accepts them.
  explicit CpuSourcePreparation(bool enabled, std::function<void(const std::string&)> beforeResources = {},
      std::function<void(const std::string&)> afterUpload = {}, std::function<int32_t()> deviceFailure = {});
  ~CpuSourcePreparation();
  std::shared_ptr<CpuSourceGpuView> offer(const std::string& sourceId, uint64_t epoch, int64_t frameId,
      int64_t captureTimestamp100ns, int width, int height,
      const std::shared_ptr<const std::vector<uint8_t>>& cpu, uint64_t continuityLifetime = 0);
  Stats stats() const;
  std::shared_ptr<CpuSourceGpuView> offerBgra(const std::string& sourceId, uint64_t epoch, int64_t frameId,
      int64_t captureTimestamp100ns, int width, int height, int stride,
      const std::shared_ptr<const std::vector<uint8_t>>& cpu);
 private:
  std::shared_ptr<CpuSourceGpuView> offerCpu(const std::string& sourceId, uint64_t epoch, int64_t frameId,
      int64_t captureTimestamp100ns, int width, int height, int stride, bool bgra,
      const std::shared_ptr<const std::vector<uint8_t>>& cpu, uint64_t continuityLifetime = 0);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
