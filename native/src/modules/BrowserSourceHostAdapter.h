#pragma once

// Browser sources (docs/capture-sources-spec.md Phase BR, BR-1 render-only).
//
// Each browser source is a dedicated corevideo-browser-host.exe subprocess (the
// zoom-engine isolation pattern: untrusted page content NEVER runs in the core).
// Frames are keyed "capture:browser:<n>", so browser sources ride the existing
// capture ingest seam: compositor, routing, multiview and scenes need no changes.
//
// Windows (OGraf lane 1 Task 5, #1571; docs/reference/browser-sources.md): the
// CEF host renders on the Program clock into a frame ring (BrowserFrameRing.h).
// Each render tick the core samples the outcome for the previous slot
// (pollVideoFrames) and THEN rings the doorbell for this slot (beginFrame);
// the frame is a GPU texture on the compositor's own device
// (BrowserFrameRingReader.h), never CPU pixels. The ring is opened on the
// supervisor thread, for at most 2 s per spawn; an alive host that stops
// answering doorbells for 2 s is treated as dead.
//
// Mac/POSIX: the WKWebView host publishes BGRA frames into a named shared-memory
// seqlock buffer (BrowserSourceShm.h). With CPU preparation enabled its bounded
// reader owns SHM copying/preparation and render polling collects descriptors;
// legacy mode polls on each render tick.
//
// Supervision (loud failures, never silent): a lazily-started supervisor thread
// watches every host process. Host death -> the source goes "failed" with a LOUD
// stderr warning, the last frame is re-served for 2 s (then the compositor's slate
// takes over), and the host is respawned with capped exponential backoff
// (BrowserHostRestartPolicy: 5->10->20->40->60 s, give up after 5 consecutive
// failures until an operator reload). Spawns run OFF the adapter mutex so the
// render thread's pollVideoFrames can never block behind CreateProcess.
//
// House rule: processes are spawned with direct CreateProcessA (argument vector
// built + validated here) — never std::system / shell strings.

#include "modules/BrowserHostRestartPolicy.h"
#include "modules/BrowserMissedFrames.h"
#include "modules/Interfaces.h"

#include <condition_variable>
#include <functional>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace corevideo::ograf {
class OgrafCorePipe;
}

namespace corevideo::modules {

struct D3DVideoConsumer;          // D3DVideoFrame.h (Windows D3D11)
class BrowserFrameRingReader;     // BrowserFrameRingReader.h (Windows D3D11)

// Plain-data health/telemetry snapshot for one browser source (MediaCore turns
// this into the `browserSources` snapshot node).
struct BrowserSourceTelemetry {
  std::string id;      // "browser:<n>", or "ograf:<target>" for an OGraf target
  std::string kind = "browser";  // "browser" | "ograf-target" (OGraf lane 2 Task 5)
  std::string url;
  int width = 0;
  int height = 0;
  int fps = 0;              // commanded
  double measuredFps = 0;   // frames observed by the poll over the last window
  bool running = false;     // host process alive
  bool gaveUp = false;      // restart policy exhausted (operator reload required)
  int restartCount = 0;
  int consecutiveFailures = 0;
  std::string health;       // "starting" | "live" | "failed"
  std::string lastError;
  int64_t framesReceived = 0;
  // Windows frame ring (OGraf lane 1 Task 5). Per tick: Painted = a fresh frame
  // copied, Held = no change on a page that stopped changing, Late = no outcome
  // for the previous slot, or a frame an animating page missed (#1609), once the
  // host is steady (never counted while it starts).
  int64_t framesPainted = 0;
  int64_t framesHeld = 0;
  int64_t framesLate = 0;
  // The part of framesLate that the host answered NoChange for, on a page that
  // was animating and painted again within a few ticks: frames Chromium skipped
  // (modules/BrowserMissedFrames.h, #1609). Diagnostic; framesLate already
  // counts them.
  int64_t framesMissed = 0;
  // A fresh frame the CORE could not place (no free copy target, the host was
  // writing that slot, an abandoned key). Never counted as Held: a counted hold
  // passes the release gate, a drop does not.
  int64_t framesDropped = 0;
  // ISO (#1600): the CPU conversion is made on the first ISO demand. isoError
  // says why an ISO of this source has no video (the source itself keeps running).
  bool isoReady = false;
  std::string isoError;
  uint64_t generation = 0;   // the host generation (ring names); 0 before the first spawn
  std::string adapterLuid;   // "<high>:<low>" the host was told to render on; empty before
  // The host reported steady (Windows ring: the host's start-up settle, #1608;
  // Late and Held count only after it). Elsewhere: running with a fresh frame.
  bool steady = false;
  std::string engine;        // BrowserSourceHostAdapter::engineName()
};

// One host launch (Windows): what spawnHost passes on the command line. Tests
// replace the launcher (setLaunchHookForTest) with an in-process fake host.
struct BrowserHostLaunch {
  std::string url;
  int width = 0;
  int height = 0;
  uint32_t corePid = 0;
  uint32_t ordinal = 0;
  uint64_t generation = 0;
  int32_t adapterLuidHigh = 0;
  uint32_t adapterLuidLow = 0;
  // OGraf target (OGraf lane 2 Task 5): the harness mode arguments; `url` is unused.
  bool ografHarness = false;
  std::string controlPipe;
  std::string ografCache;
  std::string profileKey;
};

// The host's command line after the executable (browser-host/cef/HostOptions.h).
[[nodiscard]] std::vector<std::string> browserHostArguments(const BrowserHostLaunch& launch);

class BrowserSourceHostAdapter {
 public:
  // `hostExecutablePath` empty => resolve next to the running executable
  // (corevideo-browser-host.exe), overridable via COREVIDEO_BROWSER_HOST_PATH.
  explicit BrowserSourceHostAdapter(std::string hostExecutablePath = std::string(),
      std::shared_ptr<CpuSourcePreparation> preparation = {},
      std::function<void()> beforeRead = {}); // test-only interleaving; no operator setting
  ~BrowserSourceHostAdapter();

  BrowserSourceHostAdapter(const BrowserSourceHostAdapter&) = delete;
  BrowserSourceHostAdapter& operator=(const BrowserSourceHostAdapter&) = delete;

  // Adds a browser source and schedules its host spawn on the supervisor thread
  // (sub-ms: never blocks on process creation). Returns the new source id
  // ("browser:<n>"), or an empty string with `error` set when the request is
  // invalid (unsupported scheme, embedded quotes/whitespace, bad dimensions).
  std::string addSource(const std::string& url, int width, int height, int fps, std::string& error);

  // Stops + removes a source. Returns false when the id is unknown.
  bool removeSource(const std::string& id);

  // Reloads the page: asks a live host to reload via its stdin command pipe; a
  // dead/gave-up host gets a fresh restart cycle (policy reset). Returns false
  // with `error` set when the id is unknown.
  bool reloadSource(const std::string& id, std::string& error);

  // OGraf lane 2 Task 5: an OGraf target ("program-1".."preview-4") is one more
  // host on the same frame ring, supervision and wedge rules, launched in harness
  // mode with its own control pipe per generation. Its frames are keyed
  // "ograf:<targetId>"; enumerate() never lists it (it is not a capture device);
  // telemetry() rows carry kind "ograf-target". Adding a target that exists at
  // another size restarts it at the new size. Returns "ograf:<targetId>".
  std::string addOgrafTarget(const std::string& targetId, int width, int height, const std::string& cacheDir,
                             std::string& error);
  bool removeOgrafTarget(const std::string& targetId);
  // Queues one control frame for the target's current host; false without one.
  bool sendOgraf(const std::string& targetId, const std::string& json);
  struct OgrafTargetEvents {
    std::function<void(const std::string& targetId, const std::string& json)> onMessage;      // pipe thread
    std::function<void(const std::string& targetId, uint64_t generation)> onGeneration;       // supervisor, unlocked
    std::function<void(const std::string& targetId, const std::string& reason)> onGaveUp;     // supervisor, unlocked
  };
  // Set before the first target is added.
  void setOgrafTargetEvents(OgrafTargetEvents events);

  // Browser sources presented as capture devices (kind "browser") so they appear
  // in the Sources pickers exactly like screens do.
  [[nodiscard]] std::vector<CaptureDeviceInfo> enumerate() const;

  // The compositor's device (ICompositor::programVideoConsumer). Windows: the ring
  // textures are opened and copied on it, and the host renders on its adapter.
  // Without one, browser sources fail loudly. Call before the first add.
  void setRenderTarget(std::shared_ptr<D3DVideoConsumer> target);

  // One frame per source, keyed "capture:browser:<n>". Windows: samples the ring
  // outcome for programSlot - 1 (call BEFORE beginFrame(programSlot)) and emits
  // VideoFrame::gpuPixels (no CPU pixels). Mac: the latest SHM frame. Re-serves the
  // last frame between new ones; stops ~2 s after a host dies (then the slate).
  [[nodiscard]] std::vector<VideoFrame> pollVideoFrames(int64_t timestampMs, uint64_t programSlot = 0);

  // Windows: asks every live host for the frame of `programSlot` (writes the
  // control block and signals the doorbell). Never blocks. Render thread, after
  // pollVideoFrames for the same slot. No-op on the Mac.
  void beginFrame(uint64_t programSlot, int64_t presentationTime100ns);

  // Windows (#1600): who needs CPU pixels (an ISO of "capture:browser:<n>").
  // While a source is demanded, each fresh frame (and, when the demand starts,
  // the shown one) is converted off the render thread; takeCpuVideoFrames hands
  // the converted frames to the ISO ingress. Render thread, each tick.
  void setVideoConsumerDemand(const std::vector<SourceVideoDemand>& demands);
  [[nodiscard]] std::vector<VideoFrame> takeCpuVideoFrames();

  [[nodiscard]] std::vector<BrowserSourceTelemetry> telemetry() const;

  // The browser this build renders with: "cef <pinned version>" (Windows frame
  // ring), "wkwebview" (Mac), "none" (no browser sources in this build).
  [[nodiscard]] static std::string engineName();

  [[nodiscard]] bool empty() const;

  // URL/dimension validation shared with tests. Accepts http(s)/file/data URLs
  // with no whitespace, control characters, double quotes, or backslashes.
  static bool validateAddRequest(const std::string& url, int width, int height, int fps,
                                 std::string& error);

  // Test seams (no operator setting). The clock drives supervision and the 2 s
  // wedge and hold rules; the launch hook replaces CreateProcess on Windows.
  void setClockForTest(std::function<int64_t()> nowMs);
  using LaunchHook = std::function<bool(const BrowserHostLaunch&, void*& processHandle, void*& stdinWrite,
                                        std::string& error)>;
  void setLaunchHookForTest(LaunchHook hook);
  // Every pollVideoFrames ("P<slot>") and beginFrame ("B<slot>") in call order.
  void enableCallTraceForTest();
  [[nodiscard]] std::vector<std::string> callTraceForTest() const;

 private:
  struct CpuReader;
  struct Source {
    std::string id;
    std::string url;
    int width = 1920;
    int height = 1080;
    int fps = 30;
    uint32_t ordinal = 0;
    std::string shmName;
    uint64_t generation = 0;  // bumps on every (re)spawn commit; guards spawn races

    // Process (Win32 HANDLEs as void* so this header stays windows.h-free).
    void* processHandle = nullptr;
    void* stdinWrite = nullptr;

    // Shared-memory mapping (reader side).
    void* mappingHandle = nullptr;
    const uint8_t* view = nullptr;
    std::size_t mappedBytes = 0;
    uint32_t lastSequence = 0;
    int64_t lastMapAttemptMs = 0;

    // Latest held frame (re-served between SHM publishes).
    std::shared_ptr<std::vector<uint8_t>> lastPixels;
    int lastWidth = 0;
    int lastHeight = 0;
    int64_t frameId = 0;
    int64_t lastFrameAtMs = 0;
    // Windows ring: when the shown picture was last proven right, the start of the
    // 2 s hold after host death. A Fresh tick proves it; a Held tick proves it only
    // once the page has gone kHeldProvesStaticAfterMs without a Fresh one, so the
    // NoChange ticks a dying host answers before its paint-liveness probe fails
    // (a lost GPU process, #1607) never extend the hold of a moving picture.
    int64_t lastFreshAtMs = 0;
    int64_t pictureProvenAtMs = 0;
    std::shared_ptr<CpuReader> reader;
    uint64_t sourceEpoch = 0;
    VideoFrame preparedFrame;

    // Supervision.
    BrowserHostRestartPolicy policy;
    int restartCount = 0;
    std::string lastError;
    bool spawnInFlight = false;

    // Measured-fps window.
    int64_t fpsWindowStartMs = 0;
    int64_t fpsWindowFrames = 0;
    double measuredFps = 0;

    // Windows frame ring (all under mutex_; the reader's render-thread state is
    // touched only by pollVideoFrames / beginFrame, which hold mutex_).
    uint64_t ringGeneration = 0;     // the generation the current host was launched with
    bool ringOpenPending = false;    // spawned, ring not open yet (supervisor retries)
    int64_t ringOpenDeadlineMs = 0;  // the 2 s retry window per spawn
    std::shared_ptr<BrowserFrameRingReader> ring;
    std::shared_ptr<const GpuVideoFrame> lastImage;  // survives a respawn for the 2 s hold
    std::shared_ptr<const GpuVideoFrame> lastMonitorImage;
    int64_t lastCapture100ns = 0;    // the shown copy's observation time (frame.captureTimestamp100ns)
    uint64_t lastSeenBeginSlot = 0;  // newest outcome slot read from the host
    bool anyOutcome = false;
    uint64_t lastRungSlot = 0;
    int64_t unansweredSinceMs = 0;   // oldest doorbell the host has not answered (0 = none)
    bool ringAbandoned = false;      // WAIT_ABANDONED seen: reopen now (once per generation)
    int ringReopens = 0;             // reopens after WAIT_ABANDONED in this generation
    bool steady = false;
    bool wedged = false;             // render thread: a doorbell unanswered for 2 s on a sampling tick
    bool neverPainted = false;       // render thread: no outcome within the first-paint deadline
    int64_t firstRingMs = 0;         // first doorbell of this generation
    int64_t samplesSinceOpen = 0;
    uint64_t monitorRevisionAttempted = 0;
    bool cpuBranchAttempted = false;  // the lazy ISO branch was tried for this reader
    std::string isoError;  // D3DVideoConsumers revision the monitor pool was built for
    int64_t framesPainted = 0, framesHeld = 0, framesLate = 0, framesDropped = 0, framesMissed = 0;
    // #1609: Held or Late? Decided when a gap in an animating page closes (render
    // thread, once steady); flushed as Held when the host restarts or leaves steady.
    browserring::MissedFrames missedFrames;
    // This host generation has shown a picture (its first Fresh copy). Before the
    // host is steady, Held / Late / Missed are counted only once it has AND the
    // source is on Program: a repeat that reaches Program is counted even during
    // the start-up settle (#1609, ruling 2026-12-26; #1608 kept for a source that
    // is not on air). Cleared only when a new host generation starts (a respawn);
    // a WAIT_ABANDONED reopen keeps the same generation and its picture, so it
    // stays set.
    bool shownThisGeneration = false;
    int32_t adapterLuidHigh = 0;
    uint32_t adapterLuidLow = 0;
    bool launched = false;           // a host was launched at least once (adapter LUID known)

    // OGraf target (empty ografTarget = a browser source).
    std::string ografTarget;
    std::string ografCache;
    std::shared_ptr<ograf::OgrafCorePipe> ografPipe;
    bool ografGaveUpReported = false;
  };
  // The frame key: "capture:browser:<n>" for a browser source, "ograf:<target>" for a target.
  static std::string frameKey(const Source& source);

  void ensureSupervisorStarted();
  void supervisorLoop();
  void readerLoop();
  // Runs UNLOCKED. Returns true and fills the handles on success.
  bool spawnHost(const Source& snapshot, const BrowserHostLaunch& launch, void*& processHandle, void*& stdinWrite,
                 std::string& error) const;
  // Queued under mutex_, run by the supervisor with mutex_ released (OGraf events,
  // and closing retired control pipes, whose threads call into the controller).
  void flushDeferredLocked(std::unique_lock<std::mutex>& lock);
  void retireOgrafPipeLocked(Source& source);
  static void closeProcessLocked(Source& source);
  // Counts a source's pending #1609 holds as Held and forgets its page.
  static void flushMissedFramesLocked(Source& source);
  // Windows: moves the ring reader to retiredRings_; callers destroy those with
  // destroyRetiredRings() AFTER releasing mutex_ (its CPU branch joins workers).
  void closeMappingLocked(Source& source);
  [[nodiscard]] std::vector<std::shared_ptr<BrowserFrameRingReader>> takeRetiredRingsLocked();
  void tryMapLocked(Source& source, int64_t nowMs);
  // Windows ring (no-ops elsewhere). Supervisor: opens pending rings unlocked and
  // kills wedged hosts. Render thread: one source's sample.
  void superviseRingsLocked(std::unique_lock<std::mutex>& lock, int64_t now);
  void sampleRingLocked(Source& source, uint64_t programSlot, int64_t now);
  void markHostDeadLocked(Source& source, const std::string& error, bool permanent, int64_t now);
  [[nodiscard]] int64_t nowMs() const;

  std::string hostExecutablePath_;
  mutable std::mutex mutex_;  // leaf lock; never held across spawn/blocking work
  std::map<std::string, Source> sources_;
  int nextOrdinal_ = 1;
  int nextMappingOrdinal_ = 1;
  std::shared_ptr<CpuSourcePreparation> preparation_;
  std::function<void()> beforeRead_;
  std::shared_ptr<D3DVideoConsumer> renderTarget_;
  std::vector<SourceVideoDemand> demands_;
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retiredRings_;
  OgrafTargetEvents ografEvents_;
  std::vector<std::function<void()>> deferred_;
  std::vector<std::shared_ptr<ograf::OgrafCorePipe>> retiredPipes_;
  std::function<int64_t()> clockForTest_;
  LaunchHook launchHookForTest_;
  bool traceCalls_ = false;
  std::vector<std::string> callTrace_;

  std::thread supervisor_;
  std::thread reader_;
  std::condition_variable supervisorCv_;
  bool supervisorStarted_ = false;
  bool stopping_ = false;
};

std::unique_ptr<BrowserSourceHostAdapter> createBrowserSourceHostAdapter(
    std::shared_ptr<CpuSourcePreparation> preparation = {});

}  // namespace corevideo::modules
