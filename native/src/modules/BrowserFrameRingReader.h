#pragma once
// Windows-only (built under COREVIDEO_WITH_D3D11). The core's side of one CEF
// browser host's frame ring (OGraf lane 1, Task 5, #1571; spec
// docs/superpowers/specs/2026-12-24-ograf-cef-design.md §8.2; contract
// modules/BrowserFrameRing.h; host native/browser-host/cef/FrameRingWriter.cpp).
//
// One reader per host generation. open() and buildMonitorPool() run on the
// adapter's supervisor thread (never the render thread); ring(), sample() and
// installMonitorPool() run under the adapter's leaf mutex, sample() on the
// render thread. The reader holds no keyed mutex outside sample(), and its
// destructor never touches the compositor's immediate context, so it may be
// destroyed on any thread (the adapter destroys it off its mutex).
//
// Sampling copies, it never uploads. On a Fresh outcome the render thread takes
// the ring texture's keyed mutex with a 0 ms acquire, copies it GPU to GPU
// (CopyResource on the compositor's own immediate context) into one of the
// reader's own BGRA textures, and releases the key at once. The copy is what
// Program samples: an immutable D3DVideoImage with a view for the compositor's
// consumer, so the compositor's existing admission and source-texture paths take
// it unchanged (no CPU pixels, no upload). Why a copy rather than sampling the
// ring texture in place:
//   - the ring texture is host-owned and mutable. Program admission keeps the
//     last image per source across ticks ("held"), and read leases keep it until
//     the GPU finishes reading; holding the host's key that long would starve its
//     writes, and releasing it early would let the host overwrite a frame still
//     being read;
//   - Held needs the previous picture even while the host writes the next slot.
// A Fresh frame the core cannot place (no free copy target, or the host is
// writing that slot) is reported Dropped, never Held: a counted hold passes the
// release gate, a drop must not.
//
// Monitors: the isolated monitor renderer (Preview, multiview) runs on its own
// device. A D3DVideoFramePool(monitor) copy of the shown picture is published as
// monitorGpuPixels once its GPU copy completes (a tick later; monitors are a
// tolerance metric, CLAUDE.md "What the release gate is"). The supervisor builds
// the pool when the consumer set changes (texture creation and OpenSharedResource
// off the render tick); the render thread swaps it in and re-copies the shown
// picture, so a static page reaches a monitor that registered late.
//
// ISO (#1600): ISO writers need CPU pixels. A D3DCaptureCpuBranch (its own
// device and workers, made by the supervisor on the first ISO demand, so a
// source no ISO records never pays for it) takes a GPU copy of each fresh
// picture while an ISO demands the source, and converts it off the render
// thread; when the demand starts, the shown picture is copied once (a static
// page). The render thread never waits on a readback. A branch that cannot be
// made fails only the ISO, never the source.
#include "modules/BrowserFrameRing.h"
#include "modules/D3DCaptureCpuBranch.h"
#include "modules/D3DSharedTextureImport.h"
#include "modules/D3DVideoFrame.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace corevideo::modules {

class BrowserFrameRingReader {
 public:
  struct Names {
    uint32_t corePid = 0;
    uint32_t ordinal = 0;
    uint64_t generation = 0;
    int width = 0;
    int height = 0;
    std::string sourceId;  // "capture:browser:<n>" (CPU/ISO frames carry it)
  };

  // Why open() failed. `textureInvalidArg` = a ring texture open returned
  // E_INVALIDARG (a name not created yet OR a texture on another adapter; the
  // caller diagnoses once when its retry window ends, never per retry).
  struct OpenFailure {
    std::string error;
    bool textureInvalidArg = false;
    std::wstring firstTextureName;
  };

  // Supervisor thread. Opens the control block (checks magic, version,
  // generation and size), the doorbell and the 3 ring textures on `target`'s
  // device, and makes the copy targets. Null + `failure` until the host has
  // created all of them.
  static std::unique_ptr<BrowserFrameRingReader> open(const Names& names,
                                                      const std::shared_ptr<D3DVideoConsumer>& target,
                                                      OpenFailure& failure);
  ~BrowserFrameRingReader();
  BrowserFrameRingReader(const BrowserFrameRingReader&) = delete;
  BrowserFrameRingReader& operator=(const BrowserFrameRingReader&) = delete;

  // Supervisor thread, unlocked: the monitor pool for the current consumer set.
  // `consumers` = a monitor consumer exists on this adapter; the pool is null
  // when there is none or the build failed (`failure` then names the step).
  struct MonitorPool {
    std::unique_ptr<D3DVideoFramePool> pool;
    bool consumers = false;
    std::string failure;
  };
  static MonitorPool buildMonitorPool(const std::shared_ptr<D3DVideoConsumer>& target, int width, int height);
  // Under the adapter mutex: hands a built pool to the render thread.
  void installMonitorPool(MonitorPool pool);

  // Supervisor thread, unlocked: the ISO branch (null on failure).
  static std::shared_ptr<D3DCaptureCpuBranch> buildCpuBranch(const std::shared_ptr<D3DVideoConsumer>& target,
                                                             const std::string& sourceId);
  // Under the adapter mutex.
  void installCpuBranch(std::shared_ptr<D3DCaptureCpuBranch> branch);
  [[nodiscard]] bool hasCpuBranch() const { return cpu_ != nullptr; }
  // Under the adapter mutex, before the first sample: the picture an earlier
  // reader of this generation showed (a WAIT_ABANDONED reopen), so monitor and
  // ISO copies of a static page still have a source.
  void seedShown(const std::shared_ptr<const GpuVideoFrame>& image, int64_t frameId, int64_t capture100ns);

  // Render thread. Writes requestedSlot / requestedTime100ns, then signals the
  // doorbell. Never waits.
  void ring(uint64_t slot, int64_t time100ns);

  struct Tick {
    browserring::SampleKind kind = browserring::SampleKind::Late;
    bool readOk = false;          // a consistent (untorn) outcome was read
    browserring::Entry latest{};  // valid when readOk
    bool steady = false;          // host kHostSteady
    bool copied = false;          // Fresh and copied into a new image
    bool dropped = false;         // Fresh, but not placed (no free image / slot busy / abandoned)
    bool abandoned = false;       // acquire returned WAIT_ABANDONED: reopen the ring
  };
  struct SampleContext {
    uint64_t tickSlot = 0;
    bool cpuDemanded = false;       // an ISO wants CPU pixels of this source
    int64_t nextFrameId = 0;        // the frame id a Fresh copy becomes
    int64_t capture100ns = 0;       // observation time stamped on a Fresh copy
  };
  // Render thread. Samples the outcome for tickSlot - 1 (selectForTick). Fresh:
  // acquire (0 ms) -> CopyResource -> release. Never waits.
  Tick sample(const SampleContext& context);

  // The picture to show (null until the first copy) and its monitor copy (null
  // until a monitor copy completed; may lag the program image by a tick).
  [[nodiscard]] std::shared_ptr<const GpuVideoFrame> image() const { return shown_; }
  [[nodiscard]] std::shared_ptr<const GpuVideoFrame> monitorImage() const { return monitorShown_; }
  [[nodiscard]] int64_t shownCapture100ns() const { return shownCapture100ns_; }
  [[nodiscard]] const Names& names() const { return names_; }
  [[nodiscard]] LUID adapter() const { return adapter_; }
  // Converted CPU frames (ISO). Any thread under the adapter mutex.
  [[nodiscard]] std::vector<VideoFrame> takeCpuFrames();

  static constexpr int kImages = 6;

 private:
  BrowserFrameRingReader() = default;
  std::shared_ptr<D3DVideoImage> freeImage();
  bool ensureImages();
  void serviceMonitor();
  void serviceCpu(const SampleContext& context);

  Names names_{};
  std::shared_ptr<D3DVideoConsumer> target_;
  LUID adapter_{};
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  void* mapping_ = nullptr;  // HANDLE
  browserring::ControlBlock* control_ = nullptr;
  void* doorbell_ = nullptr;  // HANDLE
  std::array<std::shared_ptr<ImportedBgraTexture>, browserring::kRingDepth> textures_{};

  std::array<std::shared_ptr<D3DVideoImage>, kImages> images_{};
  std::shared_ptr<const D3DVideoImage> shown_;
  int lastShownRing_ = -1;
  int64_t shownFrameId_ = 0;
  int64_t shownCapture100ns_ = 0;

  // Monitor copies (render thread; the next pool arrives from the supervisor).
  std::unique_ptr<D3DVideoFramePool> monitorPool_;
  std::unique_ptr<D3DVideoFramePool> retiredMonitorPool_;
  MonitorPool nextMonitorPool_;
  bool hasNextMonitorPool_ = false;
  bool monitorRecopy_ = false;  // the shown picture is not in the current pool yet
  int monitorPending_ = -1;
  std::shared_ptr<const GpuVideoFrame> monitorShown_;

  // CPU/ISO branch.
  std::shared_ptr<D3DCaptureCpuBranch> cpu_;
  bool cpuDemanded_ = false;
  bool cpuShownCopyPending_ = false;  // demand just started: copy the shown picture once
};

}  // namespace corevideo::modules
