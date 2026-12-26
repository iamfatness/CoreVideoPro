#pragma once

// The host side of the browser frame ring (OGraf lane 1, Task 4, #1571; spec
// docs/superpowers/specs/2026-12-24-ograf-cef-design.md §8.2; contract
// src/modules/BrowserFrameRing.h, docs/reference/browser-sources.md).
//
// Owns:
//   - the host's D3D11 device, created on the adapter the core named
//     (--adapter-luid) or, without one, on the default adapter;
//   - 3 BGRA ring textures (SHARED_NTHANDLE | SHARED_KEYEDMUTEX) exported by
//     name (browserring::textureName) for the core's OpenSharedResourceByName;
//   - the 64-byte control block (browserring::controlName) and the begin-frame
//     doorbell event (browserring::doorbellName), clocked mode only;
//   - the frame clock: a doorbell thread (clocked), or an anchored timer thread
//     (self-test --free-run-fps).
//
// Threads:
//   - CEF UI thread: beginFrame(), onAcceleratedPaint(), onSoftwarePaint() and
//     the paint deadline. Only this thread publishes outcomes (the seqlock has
//     one writer).
//   - clock thread: waits on the doorbell (or the timer) and posts beginFrame
//     to the UI thread through the `post` callback. Never touches D3D.
//   - main thread: health(), checkDevice(), dump().
// The device is multithread-protected (ID3D11Multithread) so the main thread's
// dump never races the UI thread's copies.
//
// Keyed mutex convention (Task 3, D3DSharedTextureImport.h): key 0 on both
// sides. The host writes slot (k+1)%3 or (k+2)%3, never the one it last
// published, with AcquireSync(0, 0) first and one AcquireSync(0, 4 ms) as the
// last try. It never waits longer: a paint it cannot place is published as
// Outcome::None for that slot (the core counts it Late).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cef/HostOptions.h"
#include "cef/PaintLiveness.h"
#include "modules/BrowserFrameRing.h"
#include "modules/BrowserMissedFrames.h"

namespace corevideo::browserhost {

class HostExit;

class FrameRingWriter {
 public:
  // Paint deadline after a begin frame. No paint by then = Outcome::NoChange
  // (a static page, or a frame an animating page missed: the core tells them
  // apart when the gap closes, modules/BrowserMissedFrames.h, #1609). The core samples slot N at tick N+1, ~16.7 ms after the
  // doorbell; the spike's begin -> paint p99.9 was <= 5.8 ms at 1080p60 x 4.
  static constexpr int kPaintDeadlineMs = 12;
  // The settle after browser creation before the host reports steady. 7 s, not
  // the spike's 3 s: every host start has one paint that misses its deadline
  // about 4.5-5 s in (#1608), and a hold counted then would pass the release
  // gate (#1038). Steady also needs kSteadyQuietMs with no late paint and no
  // unanswered begin frame, unless kSteadyCapMs has passed (a page that is
  // always late must still go live, and its late frames must count).
  static constexpr int kSettleMs = 7000;
  static constexpr int kSteadyQuietMs = 3000;
  static constexpr int kSteadyCapMs = 15000;
  // The last-resort keyed mutex wait for a ring slot (never INFINITE).
  static constexpr DWORD kAcquireTimeoutMs = 4;
  // Lost paints in a row before the host gives up (exit 4) instead of
  // invalidating the view every begin frame forever (2 s at 60 fps).
  static constexpr uint32_t kMaxConsecutiveDrops = 120;

  using PostToUi = std::function<void(std::function<void()>)>;
  using PostDelayedToUi = std::function<void(std::function<void()>, int delayMs)>;

  FrameRingWriter(const HostOptions& options, HostExit& exit);
  ~FrameRingWriter();
  FrameRingWriter(const FrameRingWriter&) = delete;
  FrameRingWriter& operator=(const FrameRingWriter&) = delete;

  // Main thread, before CEF starts. Creates the device, ring, control block
  // and doorbell. On failure returns the exit code (HostExit.h) and sets
  // `error`; 0 on success.
  int create(std::string& error);

  // The adapter the device runs on: what Chromium is told to use.
  [[nodiscard]] AdapterLuid adapter() const { return adapter_; }

  // Starts the frame clock. `post` / `postDelayed` run work on the CEF UI
  // thread; `sendBeginFrame` runs there and returns false while there is no
  // browser yet (that begin frame is skipped: the host is still starting);
  // `invalidate` (UI thread) asks CEF to repaint the whole view after a paint
  // was lost.
  void startClock(PostToUi post, PostDelayedToUi postDelayed, std::function<bool()> sendBeginFrame,
                  std::function<void()> invalidate);
  // Stops the clock, then drops every callback (they hold the
  // browser client) so teardown leaves nothing pointing at it.
  void stop();

  // CEF UI thread.
  void onAcceleratedPaint(HANDLE sharedTexture);
  void onSoftwarePaint();
  void onBrowserCreated();

  // Any thread (CEF's process launcher): Chromium is about to start a child
  // process of `type` ("gpu-process", "renderer", "utility", ...). Logged with
  // its time since host start (#1608); a second gpu-process is a relaunch after
  // the first one died, and the paint liveness probes at once (#1607).
  void onChildProcessLaunch(const std::string& type);

  // Main thread: the counters once more, after the host loop ends.
  void logFinalCounters();

  // Main thread, every ~250 ms: steady flag, device-removed check (and the
  // COREVIDEO_BROWSER_TEST_REMOVE_DEVICE_AFTER_MS hook), stats every 5 s.
  void tick();

  // Main thread: copies the newest painted frame to the CPU and writes the
  // self-test BMP plus machine-checkable stats on stderr.
  void dump(const std::string& bmpPath);

 private:
  int createDevice(std::string& error);
  int createRing(std::string& error);
  int createControl(std::string& error);
  void doorbellLoop();
  void freeRunLoop(int fps);
  void postBeginFrame(uint64_t slot);
  void beginFrame(uint64_t slot);
  void deadline(uint64_t slot);
  void publish(const modules::browserring::Entry& entry);
  void lostPaint(uint64_t slot);
  bool deviceRemoved();
  void onDeviceRemoved();
  bool opensOnAnotherAdapter(HANDLE sharedTexture);
  bool readBack(int ringIndex, std::vector<uint8_t>& bgra);
  void syncLivenessCounters();
  void markLate(int64_t now);
  // #1609: one call per begin frame, with what was published for it.
  void classify(modules::browserring::PageTick tick, uint64_t slot);

  const HostOptions options_;
  HostExit& exit_;

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11Device1> device1_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  AdapterLuid adapter_{};
  std::wstring adapterName_;

  Microsoft::WRL::ComPtr<ID3D11Texture2D> ring_[modules::browserring::kRingDepth];
  Microsoft::WRL::ComPtr<IDXGIKeyedMutex> mutex_[modules::browserring::kRingDepth];
  HANDLE ringHandle_[modules::browserring::kRingDepth] = {};

  HANDLE controlMapping_ = nullptr;
  modules::browserring::ControlBlock* control_ = nullptr;
  HANDLE doorbell_ = nullptr;
  HANDLE stopEvent_ = nullptr;

  PostToUi post_;
  PostDelayedToUi postDelayed_;
  std::function<bool()> sendBeginFrame_;
  std::function<void()> invalidate_;
  std::thread clock_;
  bool stopped_ = false;  // main thread

  // CEF UI thread state.
  uint64_t currentSlot_ = 0;
  bool currentAnswered_ = true;     // an outcome was published for currentSlot_
  bool currentByDeadline_ = false;  // ...and it was the deadline's NoChange
  int lastPublished_ = -1;
  // A paint the core may not have seen: it landed after the deadline (the core
  // may already have read NoChange for its slot). The next unpainted slot
  // republishes Painted lastPublished_ (never overwritten) instead of NoChange,
  // so a page that then stops still shows its final frame.
  bool repeatLatest_ = false;
  // A paint was lost (drop): the shown frame is stale. Until CEF paints again
  // (the host invalidates the view each begin frame), unpainted slots are
  // published None (Late), never NoChange.
  bool needRepaint_ = false;
  uint32_t consecutiveDrops_ = 0;
  uint32_t consecutiveOpenFailures_ = 0;
  // Test hook COREVIDEO_BROWSER_TEST_LATE_PAINT=<n>: the n-th paint behaves as
  // if it landed after the deadline AND after the core read that slot.
  uint64_t latePaintHook_ = 0;
  // Test hook COREVIDEO_BROWSER_TEST_SKIP_PAINT_AFTER_MS=<ms> (#1609): the first
  // paint at or after that time is ignored, as if Chromium never painted that
  // frame: its slot answers NoChange. 0 = off; fires once.
  int64_t skipPaintAtMs_ = 0;
  bool skipPaintDone_ = false;
  // #1609: did the page miss a frame or stop changing? Fed once per begin frame
  // with the outcome the core reads for it (FrameRingWriter::classify).
  modules::browserring::MissedFrames missedFrames_;
  uint64_t missedLogged_ = 0;
  uint64_t animationEndsLogged_ = 0;
  // Is CEF still painting? (#1607) Probes with Invalidate, exit 9 when dead.
  PaintLiveness liveness_;
  int64_t currentBeginUs_ = 0;  // when currentSlot_'s begin frame was sent
  uint64_t lateLogged_ = 0;
  // Test hook COREVIDEO_BROWSER_TEST_DROP_PAINTS_AFTER_MS: from then on every
  // paint is ignored, as when the GPU process is lost. 0 = off.
  int64_t dropPaintsAtMs_ = 0;
  bool dropPaintsLogged_ = false;

  // Counters (UI thread writes, main thread reads).
  std::atomic<uint64_t> beginFrames_{0};
  std::atomic<uint64_t> paints_{0};
  std::atomic<uint64_t> noChange_{0};
  std::atomic<uint64_t> dropped_{0};   // paints not placed: published Outcome::None
  std::atomic<uint64_t> latePaints_{0};  // paints after the deadline (published Painted anyway)
  std::atomic<uint64_t> repeats_{0};     // Painted lastPublished_ republished after a late paint
  std::atomic<uint64_t> unanswered_{0};  // begin frames superseded before any outcome (no deadline ran)
  // NoChange published for an animating page that then painted again within
  // MissedFrames::kMaxGapTicks: frames Chromium skipped (#1609). The core counts
  // the same ticks Late (framesMissed).
  std::atomic<uint64_t> missed_{0};
  std::atomic<uint64_t> probes_{0};         // PaintLiveness rounds
  std::atomic<uint64_t> probeTimeouts_{0};  // probes unanswered for 300 ms (repeated)
  std::atomic<uint64_t> probesAnswered_{0};
  std::atomic<int64_t> slowestProbeMs_{0};
  std::atomic<uint64_t> livenessStalls_{0};  // begin-frame gaps > 500 ms that reset the liveness timers
  std::atomic<uint64_t> staleSlots_{0};     // None published while a probe was outstanding
  std::atomic<int64_t> lastLateMs_{0};      // last late paint or unanswered begin frame
  std::atomic<uint64_t> latePaintsAtSteady_{0};
  std::atomic<uint64_t> unansweredAtSteady_{0};
  std::atomic<uint64_t> missedAtSteady_{0};
  std::atomic<int> gpuLaunches_{0};
  std::atomic<bool> gpuRelaunched_{false};  // launcher thread -> UI thread
  std::atomic<uint64_t> lastSlot_{0};
  std::atomic<int> newestRing_{-1};
  std::atomic<int64_t> browserCreatedMs_{0};
  std::atomic<bool> steady_{false};
  std::atomic<bool> simulateRemoved_{false};
  std::atomic<bool> removedHandled_{false};

  int64_t startMs_ = 0;
  int64_t removeDeviceAtMs_ = 0;  // test hook, 0 = off
  int64_t lastStatsMs_ = 0;
  uint64_t lastStatsPaints_ = 0;
  uint64_t lastStatsBegins_ = 0;
};

}  // namespace corevideo::browserhost
