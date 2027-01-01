#include "core/BoundedAsyncLog.h"
#include "modules/BrowserSourceHostAdapter.h"

#include "modules/BrowserHostExitMessage.h"

#include "modules/BrowserSourceShm.h"
#include "modules/CpuSourcePreparation.h"
#include "ograf/OgrafCorePipe.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <utility>

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>

#include "modules/HelperSignature.h"
#include "modules/PosixExecutableLocator.h"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

// The Windows frame ring needs the D3D11 compositor (BrowserFrameRingReader.h).
// A Windows core built without it has no browser sources (a loud spawn failure).
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#define CVP_BROWSER_RING 1
#include "modules/BrowserFrameRingReader.h"
#else
#define CVP_BROWSER_RING 0
#endif

namespace corevideo::modules {

#if !CVP_BROWSER_RING
// Incomplete elsewhere; the shared_ptr members are never set.
class BrowserFrameRingReader {};
#endif

namespace {

constexpr int64_t kFrozenFrameGraceMs = 2000;   // serve the last frame this long after host death
// Windows ring: a Held tick proves a static picture only this long after the last
// Fresh one. Longer than the host's paint-liveness path to Outcome::None (idle
// 1.5 s, then a probe unanswered 0.5 s: cef/PaintLiveness.h), so a host that lost
// its GPU process while the page moved never proves its frozen picture.
constexpr int64_t kHeldProvesStaticAfterMs = 2500;
constexpr int64_t kMapRetryIntervalMs = 500;    // SHM open attempts while the host boots
constexpr int64_t kFpsWindowMs = 2000;
#ifdef _WIN32
constexpr int64_t kRingOpenWindowMs = 2000;     // open retries per spawn (plan Task 5)
constexpr int64_t kWedgeMs = 2000;              // alive but unanswered doorbells -> dead
constexpr const char* kWedgedError = "browser host stopped producing frames";
// An alive host that never answers a doorbell (nothing is published before its
// first paint). Generous: CEF start-up plus a slow first page load. Judged only
// on ticks that sampled, after enough of them (a paused render loop never trips it).
constexpr int64_t kFirstPaintDeadlineMs = 30000;
constexpr int64_t kFirstPaintMinSamples = 120;
constexpr const char* kNeverPaintedError = "browser host never painted";
constexpr const char* kAbandonedAgainError = "browser ring texture abandoned again";
constexpr const char* kNoRenderTargetError =
    "Browser sources need the D3D11 compositor's GPU device; this core has none.";
#endif

bool hasScheme(const std::string& url, const char* scheme) {
  const std::size_t length = std::strlen(scheme);
  if (url.size() < length) {
    return false;
  }
  for (std::size_t i = 0; i < length; ++i) {
    const char a = url[i] >= 'A' && url[i] <= 'Z' ? static_cast<char>(url[i] - 'A' + 'a') : url[i];
    if (a != scheme[i]) {
      return false;
    }
  }
  return true;
}

std::string resolveDefaultHostPath() {
  if (const char* fromEnv = std::getenv("COREVIDEO_BROWSER_HOST_PATH");
      fromEnv != nullptr && fromEnv[0] != '\0') {
#ifndef _WIN32
    // A shipped core: only a host inside its own bundle (ShippedBuildPolicy.h), as its real path.
    return posix_exec::acceptHelperEnvironmentPath(fromEnv);
#else
    return fromEnv;
#endif
  }
#ifdef _WIN32
  char moduleName[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameA(nullptr, moduleName, MAX_PATH);
  if (length > 0 && length < MAX_PATH) {
    std::filesystem::path path(moduleName);
    return (path.parent_path() / "corevideo-browser-host.exe").string();
  }
#endif
  return {};
}

unsigned long currentPid() {
#ifdef _WIN32
  return static_cast<unsigned long>(GetCurrentProcessId());
#else
  return static_cast<unsigned long>(getpid());
#endif
}

}  // namespace

#ifndef _WIN32
// One reader generation per actual host. The reader thread owns mapping,
// seqlock copying and arrival preparation; snapshot polling owns no pixels.
// Mac/POSIX only: the Windows host writes the frame ring, not the SHM.
struct BrowserSourceHostAdapter::CpuReader {
  std::string shmName;
  int width, height;
  int64_t frameId, lastMapAttemptMs = 0;
  void* handle = nullptr;
  const uint8_t* view = nullptr;
  size_t bytes = 0;
  uint32_t sequence = 0;
  uint64_t epoch;
  VideoFrame frame;
  explicit CpuReader(const Source& source)
      : shmName(source.shmName), width(source.width), height(source.height),
        frameId(source.frameId), epoch(source.sourceEpoch) {}
  ~CpuReader() {
    if (view) ::munmap(const_cast<uint8_t*>(view), bytes);
    if (handle) ::close(static_cast<int>(reinterpret_cast<intptr_t>(handle)));
  }
  void map(int64_t now) {
    if (view || now - lastMapAttemptMs < kMapRetryIntervalMs) return;
    lastMapAttemptMs = now;
    bytes = browsershm::mappingBytes(width, height);
    const int fd = ::shm_open(shmName.c_str(), O_RDONLY, 0);
    if (fd < 0) return;
    void* mapped = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) { ::close(fd); return; }
    handle = reinterpret_cast<void*>(static_cast<intptr_t>(fd));
    view = static_cast<const uint8_t*>(mapped);
  }
};
#else
struct BrowserSourceHostAdapter::CpuReader {};
#endif

BrowserSourceHostAdapter::BrowserSourceHostAdapter(std::string hostExecutablePath,
    std::shared_ptr<CpuSourcePreparation> preparation, std::function<void()> beforeRead)
    : hostExecutablePath_(hostExecutablePath.empty() ? resolveDefaultHostPath()
                                                     : std::move(hostExecutablePath)), preparation_(std::move(preparation)),
      beforeRead_(std::move(beforeRead)) {}

BrowserSourceHostAdapter::~BrowserSourceHostAdapter() {
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retired;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    for (auto& [id, source] : sources_) {
      closeProcessLocked(source);
      closeMappingLocked(source);
    }
    sources_.clear();
    retired = takeRetiredRingsLocked();
  }
  supervisorCv_.notify_all();
  if (supervisor_.joinable()) {
    supervisor_.join();
  }
  if (reader_.joinable()) reader_.join();
  retired.clear();  // off the mutex: a ring reader's CPU branch joins its workers
  std::vector<std::shared_ptr<ograf::OgrafCorePipe>> pipes;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    retiredRings_.clear();
    pipes.swap(retiredPipes_);
    deferred_.clear();
  }
  for (auto& pipe : pipes) pipe->close();
}

std::string BrowserSourceHostAdapter::frameKey(const Source& source) {
  return source.ografTarget.empty() ? "capture:" + source.id : source.id;
}

std::vector<std::string> browserHostArguments(const BrowserHostLaunch& launch) {
  std::vector<std::string> args;
  if (launch.ografHarness) {
    args = {"--ograf-harness", "--control-pipe", launch.controlPipe, "--ograf-cache", launch.ografCache,
            "--profile-key", launch.profileKey};
  } else {
    args = {"--url", launch.url};
  }
  const std::vector<std::string> rest = {
      "--width", std::to_string(launch.width), "--height", std::to_string(launch.height),
      "--core-pid", std::to_string(launch.corePid), "--ordinal", std::to_string(launch.ordinal),
      "--generation", std::to_string(launch.generation), "--adapter-luid",
      std::to_string(launch.adapterLuidHigh) + ":" + std::to_string(launch.adapterLuidLow)};
  args.insert(args.end(), rest.begin(), rest.end());
  return args;
}

void BrowserSourceHostAdapter::setOgrafTargetEvents(OgrafTargetEvents events) {
  std::lock_guard<std::mutex> lock(mutex_);
  ografEvents_ = std::move(events);
}

std::string BrowserSourceHostAdapter::addOgrafTarget(const std::string& targetId, int width, int height,
                                                     const std::string& cacheDir, std::string& error) {
  if (targetId.empty() || targetId.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos) {
    error = "invalid OGraf target id '" + targetId + "'";
    return {};
  }
  if (width < 16 || height < 16 || width > 4096 || height > 4096) {
    error = "OGraf target size must be within 16..4096";
    return {};
  }
  const std::string id = "ograf:" + targetId;
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retired;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sources_.find(id);
    if (it != sources_.end()) {
      Source& source = it->second;
      if (source.width == width && source.height == height) return id;
      // A new canvas size: the next host renders at it (the controller recovers the instances).
      source.width = width;
      source.height = height;
      closeProcessLocked(source);
      closeMappingLocked(source);
      retireOgrafPipeLocked(source);
      source.policy.reset();
      source.lastError.clear();
      source.ografGaveUpReported = false;
      retired = takeRetiredRingsLocked();
    } else {
      const int ordinal = nextOrdinal_++;
      Source source;
      source.id = id;
      source.url = "ograf";
      source.width = width;
      source.height = height;
      source.fps = 60;
      source.ordinal = static_cast<uint32_t>(ordinal);
      source.shmName = browsershm::shmName(currentPid(), ordinal);
      source.ografTarget = targetId;
      source.ografCache = cacheDir;
      sources_.emplace(id, std::move(source));
    }
  }
  ::corevideo::core::nativeLogf("[ograf] target %s %dx%d\n", targetId.c_str(), width, height);
  retired.clear();
  ensureSupervisorStarted();
  supervisorCv_.notify_all();
  return id;
}

bool BrowserSourceHostAdapter::removeOgrafTarget(const std::string& targetId) {
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retired;
  std::vector<std::shared_ptr<ograf::OgrafCorePipe>> pipes;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sources_.find("ograf:" + targetId);
    if (it == sources_.end() || it->second.ografTarget.empty()) return false;
    closeProcessLocked(it->second);
    closeMappingLocked(it->second);
    retireOgrafPipeLocked(it->second);
    sources_.erase(it);
    retired = takeRetiredRingsLocked();
    pipes.swap(retiredPipes_);
  }
  for (auto& pipe : pipes) pipe->close();  // off the mutex: its thread calls into the controller
  return true;
}

bool BrowserSourceHostAdapter::sendOgraf(const std::string& targetId, const std::string& json) {
  std::shared_ptr<ograf::OgrafCorePipe> pipe;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sources_.find("ograf:" + targetId);
    if (it == sources_.end() || it->second.processHandle == nullptr) return false;
    pipe = it->second.ografPipe;
  }
  return pipe && pipe->send(json);
}

void BrowserSourceHostAdapter::retireOgrafPipeLocked(Source& source) {
  if (source.ografPipe) retiredPipes_.push_back(std::move(source.ografPipe));
  source.ografPipe.reset();
}

void BrowserSourceHostAdapter::flushDeferredLocked(std::unique_lock<std::mutex>& lock) {
  if (deferred_.empty() && retiredPipes_.empty()) return;
  std::vector<std::function<void()>> work;
  work.swap(deferred_);
  std::vector<std::shared_ptr<ograf::OgrafCorePipe>> pipes;
  pipes.swap(retiredPipes_);
  lock.unlock();
  for (auto& pipe : pipes) pipe->close();
  for (auto& fn : work) fn();
  lock.lock();
}

std::vector<std::shared_ptr<BrowserFrameRingReader>> BrowserSourceHostAdapter::takeRetiredRingsLocked() {
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retired;
  retired.swap(retiredRings_);
  return retired;
}

void BrowserSourceHostAdapter::setRenderTarget(std::shared_ptr<D3DVideoConsumer> target) {
  std::lock_guard<std::mutex> lock(mutex_);
  renderTarget_ = std::move(target);
}

void BrowserSourceHostAdapter::setVideoConsumerDemand(const std::vector<SourceVideoDemand>& demands) {
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    changed = demands.size() != demands_.size();
    for (size_t i = 0; !changed && i < demands.size(); ++i)
      changed = demands[i].sourceId != demands_[i].sourceId || demands[i].consumer != demands_[i].consumer ||
                demands[i].representation != demands_[i].representation;
    if (changed) demands_ = demands;
  }
  if (changed) supervisorCv_.notify_all();  // an ISO starting needs its CPU branch made now
}

std::vector<VideoFrame> BrowserSourceHostAdapter::takeCpuVideoFrames() {
  std::vector<VideoFrame> frames;
#if CVP_BROWSER_RING
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& [id, source] : sources_) {
    if (!source.ring) continue;
    auto converted = source.ring->takeCpuFrames();
    frames.insert(frames.end(), std::make_move_iterator(converted.begin()), std::make_move_iterator(converted.end()));
  }
#endif
  return frames;
}

void BrowserSourceHostAdapter::setClockForTest(std::function<int64_t()> now) {
  std::lock_guard<std::mutex> lock(mutex_);
  clockForTest_ = std::move(now);
}

void BrowserSourceHostAdapter::setLaunchHookForTest(LaunchHook hook) {
  std::lock_guard<std::mutex> lock(mutex_);
  launchHookForTest_ = std::move(hook);
}

void BrowserSourceHostAdapter::enableCallTraceForTest() {
  std::lock_guard<std::mutex> lock(mutex_);
  traceCalls_ = true;
  callTrace_.clear();
}

std::vector<std::string> BrowserSourceHostAdapter::callTraceForTest() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return callTrace_;
}

bool BrowserSourceHostAdapter::validateAddRequest(const std::string& url, int width, int height,
                                                  int fps, std::string& error) {
  if (url.empty()) {
    error = "browser.add requires a url.";
    return false;
  }
  if (!hasScheme(url, "http://") && !hasScheme(url, "https://") && !hasScheme(url, "file://") &&
      !hasScheme(url, "data:")) {
    error = "browser.add url must be http(s)://, file:// or data: (got '" + url.substr(0, 64) + "').";
    return false;
  }
  if (url.size() > 8000) {
    error = "browser.add url is too long (max 8000 characters).";
    return false;
  }
  for (const char c : url) {
    // The url rides a CreateProcess command line: forbid anything that could
    // escape the quoted argument or smuggle control bytes. Spaces must be
    // %20-encoded (they are in any valid URL).
    if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x21) {
      error = "browser.add url must not contain whitespace, quotes, backslashes or control characters (percent-encode them).";
      return false;
    }
  }
  if (width < 16 || width > 4096 || height < 16 || height > 4096) {
    error = "browser.add width/height must be within 16..4096.";
    return false;
  }
  if (fps < 1 || fps > 60) {
    error = "browser.add fps must be within 1..60.";
    return false;
  }
  return true;
}

std::string BrowserSourceHostAdapter::addSource(const std::string& url, int width, int height,
                                                int fps, std::string& error) {
  if (!validateAddRequest(url, width, height, fps, error)) {
    ::corevideo::core::nativeLogf("[browser] REJECTED add: %s\n", error.c_str());
    return {};
  }

  std::string id;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (preparation_ && sources_.size() >= CpuSourcePreparation::kMaxSources) {
      error = "Browser preparation source capacity reached (64).";
      return {};
    }
    const int ordinal = nextOrdinal_++;
    id = "browser:" + std::to_string(ordinal);
    Source source;
    source.id = id;
    source.url = url;
    source.width = width;
    source.height = height;
    source.fps = fps;
    source.ordinal = static_cast<uint32_t>(ordinal);
    source.shmName = browsershm::shmName(currentPid(), ordinal);
    sources_.emplace(id, std::move(source));
  }
  ::corevideo::core::nativeLogf("[browser] added %s %dx%d@%d url='%s'\n", id.c_str(), width, height, fps,
               url.c_str());
  ensureSupervisorStarted();
  supervisorCv_.notify_all();
  return id;
}

bool BrowserSourceHostAdapter::removeSource(const std::string& id) {
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retired;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sources_.find(id);
    if (it == sources_.end()) {
      return false;
    }
    closeProcessLocked(it->second);
    closeMappingLocked(it->second);
    sources_.erase(it);
    retired = takeRetiredRingsLocked();
  }
  ::corevideo::core::nativeLogf("[browser] removed %s\n", id.c_str());
  return true;  // `retired` is destroyed here, off the mutex
}

bool BrowserSourceHostAdapter::reloadSource(const std::string& id, std::string& error) {
  bool needsRespawn = false;
  std::vector<std::shared_ptr<BrowserFrameRingReader>> retired;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sources_.find(id);
    if (it == sources_.end()) {
      error = "Unknown browser source '" + id + "'.";
      return false;
    }
    Source& source = it->second;
    bool reloadedInPlace = false;
#ifdef _WIN32
    if (source.processHandle != nullptr && source.stdinWrite != nullptr) {
      // Live host: reload the page in place via the stdin command pipe (7 bytes
      // into an empty 4K pipe buffer — never blocks in practice).
      const char command[] = "reload\n";
      DWORD written = 0;
      if (WriteFile(static_cast<HANDLE>(source.stdinWrite), command, sizeof(command) - 1, &written,
                    nullptr) &&
          written == sizeof(command) - 1) {
        reloadedInPlace = true;
      }
    }
#endif
    if (!reloadedInPlace) {
      // Dead / gave-up / unpipeable host: give it a fresh restart cycle.
      closeProcessLocked(source);
      closeMappingLocked(source);
      source.policy.reset();
      source.lastError.clear();
      needsRespawn = true;
    }
    ::corevideo::core::nativeLogf("[browser] reload %s (%s)\n", id.c_str(),
                 reloadedInPlace ? "in-place" : "respawn");
    retired = takeRetiredRingsLocked();
  }
  retired.clear();
  if (needsRespawn) {
    ensureSupervisorStarted();
    supervisorCv_.notify_all();
  }
  return true;
}

std::vector<CaptureDeviceInfo> BrowserSourceHostAdapter::enumerate() const {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = nowMs();
  std::vector<CaptureDeviceInfo> infos;
  infos.reserve(sources_.size());
  for (const auto& [id, source] : sources_) {
    if (!source.ografTarget.empty()) continue;  // an OGraf target is not a capture device
    CaptureDeviceInfo info;
    info.id = id;
    info.name = "Browser: " + (source.url.size() > 60 ? source.url.substr(0, 57) + "..." : source.url);
    info.kind = "browser";
    info.vendor = "browser";
    info.inputIds = {"browser"};
    info.inputLabels = {"Web page"};
    info.inputHasEmbeddedAudio = {false};
    info.selectedInputId = "browser";
    info.width = source.width;
    info.height = source.height;
    info.frameRate = source.fps;
    const bool running = source.processHandle != nullptr;
    const bool freshFrame = source.lastFrameAtMs != 0 && now - source.lastFrameAtMs < kFrozenFrameGraceMs;
    info.connectionState = running                      ? "connected"
                           : source.policy.gaveUp()     ? "failed"
                           : !source.lastError.empty()  ? "failed"
                                                        : "connecting";
    info.signalPresent = freshFrame;
    info.warning = source.lastError;
    infos.push_back(std::move(info));
  }
  return infos;
}

std::vector<VideoFrame> BrowserSourceHostAdapter::pollVideoFrames(int64_t timestampMs, uint64_t programSlot) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (traceCalls_) callTrace_.push_back("P" + std::to_string(programSlot));
  if (sources_.empty()) {
    return {};
  }
  const int64_t now = nowMs();
  std::vector<VideoFrame> frames;
#ifdef _WIN32
  // The frame ring: sample the outcome for programSlot - 1 (before this slot's
  // doorbell rings, so a fast host cannot overwrite it), emit the GPU copy.
  for (auto& [id, source] : sources_) {
    if (source.ring && source.processHandle != nullptr && !source.ringAbandoned) {
      sampleRingLocked(source, programSlot, now);
    }
    if (!source.lastImage) {
      continue;  // nothing painted yet (the compositor shows its slate)
    }
    if (source.processHandle == nullptr && now - source.pictureProvenAtMs > kFrozenFrameGraceMs) {
      // Host died (or was killed as wedged): the slate 2 s after the picture was
      // last proven right, not 2 s after the death was noticed.
      continue;
    }
    VideoFrame frame;
    frame.participantId = frameKey(source);
    frame.width = frame.naturalWidth = source.lastImage->width;
    frame.height = frame.naturalHeight = source.lastImage->height;
    frame.gpuPixels = source.lastImage;
    if (source.lastMonitorImage && source.lastMonitorImage->width == source.lastImage->width &&
        source.lastMonitorImage->height == source.lastImage->height) {
      frame.monitorGpuPixels = source.lastMonitorImage;
    }
    frame.frameId = source.frameId;
    frame.sourceEpoch = source.lastImage->generation;  // the host generation: nonzero, changes on respawn
    frame.captureTimestamp100ns = source.lastCapture100ns;
    frame.timestampMs = timestampMs;
    frames.push_back(std::move(frame));
  }
  (void)programSlot;
#else
  (void)programSlot;
  for (auto& [id, source] : sources_) {
    if (preparation_) {
      if (!source.preparedFrame.hasPixels() ||
          (!source.processHandle && now - source.lastFrameAtMs > kFrozenFrameGraceMs)) continue;
      auto frame = source.preparedFrame;
      frame.timestampMs = timestampMs;
      frames.push_back(std::move(frame));
      continue;
    }
    if (source.view == nullptr && source.processHandle != nullptr) {
      tryMapLocked(source, now);
    }
    if (source.view != nullptr) {
      // Same discipline (and same per-frame copy cost) as the shipped WinUI
      // capture-shm ingest: one tightly-packed BGRA copy on the render tick.
      auto read = browsershm::readNewFrame(source.view, source.mappedBytes, source.lastSequence);
      if (read.gotNewFrame) {
        if (source.frameId == 0) {
          ::corevideo::core::nativeLogf("[browser] first frame %s %dx%d (compositing real page pixels)\n",
                       id.c_str(), read.width, read.height);
        }
        ++source.frameId;
        source.lastPixels = std::move(read.pixels);
        source.lastWidth = read.width;
        source.lastHeight = read.height;
        source.lastFrameAtMs = now;
        source.policy.onHealthy(now);
        if (source.fpsWindowStartMs == 0) {
          source.fpsWindowStartMs = now;
        }
        ++source.fpsWindowFrames;
        if (now - source.fpsWindowStartMs >= kFpsWindowMs) {
          source.measuredFps = source.fpsWindowFrames * 1000.0 /
                               static_cast<double>(now - source.fpsWindowStartMs);
          source.fpsWindowStartMs = now;
          source.fpsWindowFrames = 0;
        }
      }
    }

    if (!source.lastPixels || source.lastWidth <= 0 || source.lastHeight <= 0) {
      continue;  // no frame ever received (compositor shows its slate)
    }
    const bool running = source.processHandle != nullptr;
    if (!running && now - source.lastFrameAtMs > kFrozenFrameGraceMs) {
      continue;  // host died and the freeze grace elapsed -> slate
    }

    VideoFrame frame;
    frame.participantId = "capture:" + id;
    frame.width = source.lastWidth;
    frame.height = source.lastHeight;
    frame.naturalWidth = source.lastWidth;
    frame.naturalHeight = source.lastHeight;
    frame.pixels = source.lastPixels;
    frame.pixelWidth = source.lastWidth;
    frame.pixelHeight = source.lastHeight;
    frame.pixelStride = source.lastWidth * 4;
    frame.frameId = source.frameId;
    frame.timestampMs = timestampMs;
    frames.push_back(std::move(frame));
  }
#endif
  return frames;
}

void BrowserSourceHostAdapter::beginFrame(uint64_t programSlot, int64_t presentationTime100ns) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (traceCalls_) callTrace_.push_back("B" + std::to_string(programSlot));
#if CVP_BROWSER_RING
  if (programSlot == 0) return;  // the host ignores slot 0
  int64_t now = -1;
  for (auto& [id, source] : sources_) {
    if (!source.ring || source.processHandle == nullptr || source.ringAbandoned) continue;
    if (programSlot <= source.lastRungSlot) continue;  // slots only move forward per host
    if (source.lastSeenBeginSlot >= source.lastRungSlot) {
      if (now < 0) now = nowMs();
      source.unansweredSinceMs = now;  // the oldest doorbell not answered yet
    }
    if (source.firstRingMs == 0) {
      if (now < 0) now = nowMs();
      source.firstRingMs = now;
    }
    source.lastRungSlot = programSlot;
    source.ring->ring(programSlot, presentationTime100ns);
  }
#else
  (void)programSlot;
  (void)presentationTime100ns;
#endif
}

void BrowserSourceHostAdapter::sampleRingLocked(Source& source, uint64_t programSlot, int64_t now) {
#if CVP_BROWSER_RING
  BrowserFrameRingReader::SampleContext context;
  context.tickSlot = programSlot;
  context.cpuDemanded = sourceNeedsCpuVideo(demands_, "capture:" + source.id);
  context.nextFrameId = source.frameId + 1;
  context.capture100ns = now * 10'000;
  const auto tick = source.ring->sample(context);
  ++source.samplesSinceOpen;
  if (tick.readOk && tick.latest.beginSlot > source.lastSeenBeginSlot) {
    // The host answered (any outcome, including a lost paint): it is alive.
    source.lastSeenBeginSlot = tick.latest.beginSlot;
    source.anyOutcome = true;
    source.unansweredSinceMs = source.lastSeenBeginSlot >= source.lastRungSlot ? 0 : now;
  }
  // Liveness is judged HERE, on a tick that actually sampled, never by the
  // supervisor's clock: a render loop that pauses (no ticks) leaves a doorbell
  // unanswered without the host being at fault. The supervisor acts on the flags.
  if (source.anyOutcome && source.unansweredSinceMs != 0 && now - source.unansweredSinceMs >= kWedgeMs) {
    source.wedged = true;
  }
  if (!source.anyOutcome && source.firstRingMs != 0 && now - source.firstRingMs >= kFirstPaintDeadlineMs &&
      source.samplesSinceOpen >= kFirstPaintMinSamples) {
    source.neverPainted = true;
  }
  if (tick.steady && !source.steady) {
    ::corevideo::core::nativeLogf("[browser] %s host steady (generation %llu)\n", source.id.c_str(),
                                  static_cast<unsigned long long>(source.ringGeneration));
  }
  if (!tick.steady && source.steady) flushMissedFramesLocked(source);
  source.steady = tick.steady;
  if (tick.abandoned) {
    source.ringAbandoned = true;  // the supervisor reopens the ring at once (once per generation)
    supervisorCv_.notify_all();
    ::corevideo::core::nativeLogf("[browser] WARNING %s ring texture abandoned (generation %llu)\n",
                                  source.id.c_str(), static_cast<unsigned long long>(source.ringGeneration));
  }
  if (tick.copied) {
    if (source.frameId == 0) {
      ::corevideo::core::nativeLogf("[browser] first frame %s %dx%d (GPU frame ring, generation %llu)\n",
                                    source.id.c_str(), source.width, source.height,
                                    static_cast<unsigned long long>(source.ringGeneration));
    }
    ++source.framesPainted;
    ++source.frameId;
    source.shownThisGeneration = true;
    source.lastImage = source.ring->image();
    source.lastCapture100ns = source.ring->shownCapture100ns();
    source.lastFrameAtMs = now;
    source.lastFreshAtMs = now;
    source.pictureProvenAtMs = now;
    // The streak resets only after 60 s of steady frames (BrowserHostRestartPolicy).
    if (source.steady) source.policy.onHealthy(now);
    if (source.fpsWindowStartMs == 0) source.fpsWindowStartMs = now;
    ++source.fpsWindowFrames;
    if (now - source.fpsWindowStartMs >= kFpsWindowMs) {
      source.measuredFps = source.fpsWindowFrames * 1000.0 / static_cast<double>(now - source.fpsWindowStartMs);
      source.fpsWindowStartMs = now;
      source.fpsWindowFrames = 0;
    }
  } else if (tick.dropped) {
    ++source.framesDropped;  // the host painted; the core lost it (never a counted hold)
  } else if (tick.kind == browserring::SampleKind::Held) {
    if (source.lastImage) {
      source.lastFrameAtMs = now;  // a static page is live, not stalled
      if (now - source.lastFreshAtMs >= kHeldProvesStaticAfterMs) source.pictureProvenAtMs = now;
      if (source.steady) source.policy.onHealthy(now);
    }
  }
  // Held and Late count once the host is steady (#1608: a counted hold passes the
  // release gate, #1038, so a start-up stall must not hide in it). Before steady
  // they count too once this generation has shown a picture and Program shows
  // the source (#1609 ruling 2026-12-26): a restart is a failure event, and its
  // start-up repeat reaches Program, so it is counted; a first start that is not
  // on air keeps #1608 (nothing counted). A NoChange is Held only when the page
  // really stopped: on a page that was animating, its holds wait until the gap
  // closes; a paint within a few ticks makes them missed frames (Late), a longer
  // gap makes them Held.
  const bool countPreSteady = !source.steady && source.shownThisGeneration &&
                              sourceOnProgram(demands_, "capture:" + source.id);
  if (!source.steady && !countPreSteady && source.missedFrames.inGap()) flushMissedFramesLocked(source);
  if (source.steady || countPreSteady) {
    const browserring::PageTick pageTick = tick.copied || tick.dropped ? browserring::PageTick::Painted
                                           : tick.kind == browserring::SampleKind::Held
                                               ? browserring::PageTick::NoChange
                                               : browserring::PageTick::NoAnswer;
    const browserring::MissedFramesVerdict verdict = source.missedFrames.onTick(pageTick);
    source.framesHeld += verdict.held;
    source.framesLate += verdict.late;
    source.framesMissed += verdict.missed;
    if (verdict.missed > 0) {
      ::corevideo::core::nativeLogf("[browser] %s missed %lld frame(s) on an animating page (counted late; slot %llu)\n",
                                    source.id.c_str(), static_cast<long long>(verdict.missed),
                                    static_cast<unsigned long long>(programSlot));
    }
  }
  // Unconditionally: when the reader swapped pools it dropped its old monitor
  // image, and holding it here would keep the retired pool from ever idling.
  source.lastMonitorImage = source.ring->monitorImage();
#else
  (void)source;
  (void)programSlot;
  (void)now;
#endif
}

void BrowserSourceHostAdapter::flushMissedFramesLocked(Source& source) {
  const browserring::MissedFramesVerdict verdict = source.missedFrames.flush();
  source.framesHeld += verdict.held;
}

std::string BrowserSourceHostAdapter::engineName() {
#if CVP_BROWSER_RING
#ifndef COREVIDEO_CEF_VERSION_STRING
#error "COREVIDEO_CEF_VERSION_STRING must name the pinned CEF (the CoreVideoCef.cmake pin line, read in native/CMakeLists.txt)"
#endif
  return std::string("cef ") + COREVIDEO_CEF_VERSION_STRING;
#elif defined(__APPLE__)
  return "wkwebview";
#else
  return "none";
#endif
}

std::vector<BrowserSourceTelemetry> BrowserSourceHostAdapter::telemetry() const {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = nowMs();
  std::vector<BrowserSourceTelemetry> result;
  result.reserve(sources_.size());
  for (const auto& [id, source] : sources_) {
    BrowserSourceTelemetry item;
    item.id = id;
    item.kind = source.ografTarget.empty() ? "browser" : "ograf-target";
    item.url = source.url;
    item.width = source.width;
    item.height = source.height;
    item.fps = source.fps;
    item.measuredFps = source.measuredFps;
    item.running = source.processHandle != nullptr;
    item.gaveUp = source.policy.gaveUp();
    item.restartCount = source.restartCount;
    item.consecutiveFailures = source.policy.consecutiveFailures();
    item.lastError = source.lastError;
    item.framesReceived = source.frameId;
    item.framesPainted = source.framesPainted;
    item.framesHeld = source.framesHeld;
    item.framesLate = source.framesLate;
    item.framesDropped = source.framesDropped;
    item.framesMissed = source.framesMissed;
#if CVP_BROWSER_RING
    item.isoReady = source.ring && source.ring->hasCpuBranch();
#endif
    item.isoError = source.isoError;
    item.generation = source.ringGeneration;
    if (source.launched) {
      item.adapterLuid = std::to_string(source.adapterLuidHigh) + ":" + std::to_string(source.adapterLuidLow);
    }
    const bool freshFrame = source.lastFrameAtMs != 0 && now - source.lastFrameAtMs < kFrozenFrameGraceMs;
#if CVP_BROWSER_RING
    // "starting" until the host reports steady (its start-up settle, #1608).
    const bool live = item.running && freshFrame && source.steady;
    item.steady = source.steady;
#else
    const bool live = item.running && freshFrame;
    item.steady = live;
#endif
    item.engine = engineName();
    item.health = live                     ? "live"
                  : item.gaveUp            ? "failed"
                  : item.running           ? "starting"
                  : item.lastError.empty() ? "starting"
                                           : "failed";
    result.push_back(std::move(item));
  }
  return result;
}

bool BrowserSourceHostAdapter::empty() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return sources_.empty();
}

void BrowserSourceHostAdapter::ensureSupervisorStarted() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (supervisorStarted_ || stopping_) {
    return;
  }
  supervisorStarted_ = true;
  supervisor_ = std::thread([this] { supervisorLoop(); });
#ifndef _WIN32
  if (preparation_) reader_ = std::thread([this] { readerLoop(); });
#endif
}

void BrowserSourceHostAdapter::readerLoop() {
#ifndef _WIN32
  for (;;) {
    std::vector<std::pair<std::string, std::shared_ptr<CpuReader>>> jobs;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) return;
      for (const auto& [id, source] : sources_)
        if (source.processHandle && source.reader) jobs.emplace_back(id, source.reader);
    }
    for (const auto& [id, reader] : jobs) {
      const auto observedAtMs = nowMs();
      bool fresh = false;
      try {
        reader->map(observedAtMs); // OS mapping and full pixel copy outside leaf lock
        if (reader->view) {
          if (beforeRead_) beforeRead_();
          auto read = browsershm::readNewFrame(reader->view, reader->bytes, reader->sequence);
          if (read.gotNewFrame) {
            {
              std::lock_guard<std::mutex> lock(mutex_);
              const auto found = sources_.find(id);
              if (stopping_ || found == sources_.end() || found->second.reader != reader) continue;
              if (reader->frame.hasPixels() && (reader->frame.pixelWidth != read.width || reader->frame.pixelHeight != read.height))
                reader->epoch = ++found->second.sourceEpoch;
            }
            VideoFrame frame;
            frame.participantId = "capture:" + id; frame.frameId = ++reader->frameId;
            frame.width = frame.naturalWidth = frame.pixelWidth = read.width;
            frame.height = frame.naturalHeight = frame.pixelHeight = read.height;
            frame.pixelStride = read.width * 4; frame.pixels = std::move(read.pixels);
            frame.timestampMs = observedAtMs;
            frame.sourceEpoch = reader->epoch;
            // This is the reader's observation time. The SHM header does not
            // carry host acquisition time; do not claim capture latency from it.
            frame.captureTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
            frame.preparedGpu = preparation_->offerBgra(frame.participantId, frame.sourceEpoch,
                frame.frameId, frame.captureTimestamp100ns, frame.pixelWidth, frame.pixelHeight, frame.pixelStride, frame.pixels);
            reader->frame = std::move(frame); fresh = true;
          } else if (reader->frame.hasPixels() && (!reader->frame.preparedGpu ||
              (reader->frame.preparedGpu->demand && reader->frame.preparedGpu->demand->stopped.load()))) {
            auto& frame = reader->frame;
            auto token = preparation_->offerBgra(frame.participantId, frame.sourceEpoch, frame.frameId,
                frame.captureTimestamp100ns, frame.pixelWidth, frame.pixelHeight, frame.pixelStride, frame.pixels);
            if (token) frame.preparedGpu = std::move(token);
          }
        }
      } catch (...) {
        core::nativeLogf("[browser] reader failure for %s\n", id.c_str());
        continue;
      }
      std::lock_guard<std::mutex> lock(mutex_);
      const auto found = sources_.find(id);
      if (stopping_ || found == sources_.end() || found->second.reader != reader) {
        if (reader->frame.preparedGpu && reader->frame.preparedGpu->demand)
          reader->frame.preparedGpu->demand->stopped.store(true);
        continue;
      }
      auto& source = found->second;
      source.preparedFrame = reader->frame;
      if (!fresh) continue;
      source.frameId = reader->frame.frameId;
      source.lastFrameAtMs = observedAtMs;
      source.policy.onHealthy(observedAtMs);
      if (!source.fpsWindowStartMs) source.fpsWindowStartMs = observedAtMs;
      ++source.fpsWindowFrames;
      if (observedAtMs - source.fpsWindowStartMs >= kFpsWindowMs) {
        source.measuredFps = source.fpsWindowFrames * 1000.0 / (observedAtMs - source.fpsWindowStartMs);
        source.fpsWindowStartMs = observedAtMs; source.fpsWindowFrames = 0;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
#endif
}

void BrowserSourceHostAdapter::markHostDeadLocked(Source& source, const std::string& error, bool permanent,
                                                  int64_t now) {
  closeProcessLocked(source);
  closeMappingLocked(source);
  if (permanent) {
    source.policy.onPermanentFailure();
  } else {
    source.policy.onFailure(now);
  }
  source.lastError = error;
  ::corevideo::core::nativeLogf("[browser] WARNING %s host treated as DEAD (failure %d/%d): %s — %s\n",
                                source.id.c_str(), source.policy.consecutiveFailures(),
                                BrowserHostRestartPolicy::kMaxConsecutiveFailures, error.c_str(),
                                source.policy.gaveUp() ? "GIVING UP; reload the source to retry"
                                                       : "restarting with backoff");
}

void BrowserSourceHostAdapter::superviseRingsLocked(std::unique_lock<std::mutex>& lock, int64_t now) {
#if CVP_BROWSER_RING
  // 1) Liveness the render thread judged on sampling ticks: a doorbell left
  //    unanswered for 2 s after the host answered once (wedged), or no answer
  //    at all within the first-paint deadline. Both restart with backoff.
  for (auto& [id, source] : sources_) {
    if (source.processHandle == nullptr || !source.ring) continue;
    if (source.wedged) {
      markHostDeadLocked(source, kWedgedError, false, now);
    } else if (source.neverPainted) {
      markHostDeadLocked(source, kNeverPaintedError, false, now);
    }
  }

  // 2) Open (or, after WAIT_ABANDONED, reopen at once) rings UNLOCKED.
  struct OpenJob {
    std::string id;
    uint64_t spawnGeneration = 0;
    BrowserFrameRingReader::Names names;
    bool lastChance = false;
    std::unique_ptr<BrowserFrameRingReader> reader;
    BrowserFrameRingReader::OpenFailure failure;
    bool otherAdapter = false;
  };
  std::vector<OpenJob> jobs;
  for (auto& [id, source] : sources_) {
    if (source.processHandle == nullptr) continue;
    if (source.ringAbandoned) {
      if (source.ringReopens >= 1) {
        // A second abandon in one generation: reopening the same textures cannot
        // heal it. Restart the host under a new generation.
        markHostDeadLocked(source, kAbandonedAgainError, false, now);
        continue;
      }
      ++source.ringReopens;
      if (source.ring) retiredRings_.push_back(std::move(source.ring));
      source.ring.reset();
      source.ringAbandoned = false;
      source.ringOpenPending = true;
      source.ringOpenDeadlineMs = now + kRingOpenWindowMs;
    }
    if (!source.ringOpenPending) continue;
    OpenJob job;
    job.id = id;
    job.spawnGeneration = source.generation;
    job.names = {static_cast<uint32_t>(currentPid()), source.ordinal, source.ringGeneration, source.width,
                 source.height, frameKey(source)};
    job.lastChance = now >= source.ringOpenDeadlineMs;
    jobs.push_back(std::move(job));
  }
  // Monitor copy pools: built here when the consumer set changed (texture
  // creation and OpenSharedResource stay off the render tick), installed into
  // the reader, swapped on its next sample.
  struct PoolJob {
    std::string id;
    std::shared_ptr<BrowserFrameRingReader> reader;
    uint64_t revision = 0;
    int width = 0, height = 0;
    BrowserFrameRingReader::MonitorPool pool;
  };
  std::vector<PoolJob> poolJobs;
  const uint64_t revision = D3DVideoConsumers::revision();
  for (auto& [id, source] : sources_) {
    if (!source.ring || source.monitorRevisionAttempted == revision) continue;
    poolJobs.push_back({id, source.ring, revision, source.width, source.height, {}});
  }
  // ISO (#1600): the CPU branch (a second device and its workers) is made
  // lazily, the first time an ISO wants this source, never on the render tick.
  // A failure fails only the ISO, loudly; the browser source keeps running.
  struct CpuJob {
    std::string id;
    std::shared_ptr<BrowserFrameRingReader> reader;
    std::string sourceId;
    std::shared_ptr<D3DCaptureCpuBranch> branch;
  };
  std::vector<CpuJob> cpuJobs;
  for (auto& [id, source] : sources_) {
    if (!source.ring || source.ring->hasCpuBranch() || source.cpuBranchAttempted) continue;
    if (!sourceNeedsCpuVideo(demands_, "capture:" + id)) continue;
    source.cpuBranchAttempted = true;
    cpuJobs.push_back({id, source.ring, "capture:" + id, {}});
  }
  if (jobs.empty() && poolJobs.empty() && cpuJobs.empty()) return;
  const auto target = renderTarget_;
  lock.unlock();
  for (auto& job : poolJobs) job.pool = BrowserFrameRingReader::buildMonitorPool(target, job.width, job.height);
  for (auto& job : cpuJobs) job.branch = BrowserFrameRingReader::buildCpuBranch(target, job.sourceId);
  for (auto& job : jobs) {
    job.reader = BrowserFrameRingReader::open(job.names, target, job.failure);
    if (!job.reader && job.lastChance && job.failure.textureInvalidArg && target) {
      // Once, when the window ends (D3DSharedTextureImport.h): it creates a
      // D3D11 device on every other adapter.
      job.otherAdapter = ImportedBgraTexture::existsOnAnotherAdapter(job.failure.firstTextureName, target->adapter);
    }
  }
  lock.lock();
  for (auto& job : poolJobs) {
    auto it = sources_.find(job.id);
    if (stopping_ || it == sources_.end() || it->second.ring != job.reader) continue;
    it->second.monitorRevisionAttempted = job.revision;  // attempted once per consumer change, never per frame
    if (!job.pool.failure.empty()) {
      ::corevideo::core::nativeLogf("[browser] WARNING %s monitor copy pool not built: %s (Preview/multiview "
                                    "show no picture for this source)\n", job.id.c_str(), job.pool.failure.c_str());
    }
    job.reader->installMonitorPool(std::move(job.pool));
  }
  for (auto& job : cpuJobs) {
    auto it = sources_.find(job.id);
    if (stopping_ || it == sources_.end() || it->second.ring != job.reader) {
      // A ring retired meanwhile: the branch rides with its reader to
      // retiredRings_ (below) and is destroyed off the mutex with it.
      if (job.branch && job.reader) job.reader->installCpuBranch(std::move(job.branch));
      continue;
    }
    if (job.branch) {
      job.reader->installCpuBranch(std::move(job.branch));
      it->second.isoError.clear();
      ::corevideo::core::nativeLogf("[browser] %s ISO conversion ready\n", job.id.c_str());
    } else {
      it->second.isoError = "ISO conversion for this browser source could not start (CPU branch device)";
      ::corevideo::core::nativeLogf("[browser] WARNING %s %s; the ISO of this source has no video\n",
                                    job.id.c_str(), it->second.isoError.c_str());
    }
  }
  const int64_t commitNow = nowMs();
  for (auto& job : jobs) {
    auto it = sources_.find(job.id);
    if (stopping_ || it == sources_.end()) continue;
    Source& source = it->second;
    if (source.generation != job.spawnGeneration || source.ringGeneration != job.names.generation ||
        source.processHandle == nullptr || !source.ringOpenPending) {
      continue;  // respawned, removed or killed meanwhile
    }
    if (job.reader) {
      // After a WAIT_ABANDONED reopen the host's last picture is still the
      // core's own copy: the new reader starts from it, so a static page keeps
      // its monitor copy and an ISO still gets the shown picture.
      if (source.lastImage) job.reader->seedShown(source.lastImage, source.frameId, source.lastCapture100ns);
      source.ring = std::move(job.reader);
      source.ringOpenPending = false;
      source.cpuBranchAttempted = false;
      source.lastSeenBeginSlot = 0;
      source.anyOutcome = false;
      source.lastRungSlot = 0;
      source.unansweredSinceMs = 0;
      source.wedged = false;
      source.neverPainted = false;
      source.monitorRevisionAttempted = 0;
      if (source.ringReopens == 0) {
        flushMissedFramesLocked(source);
        source.shownThisGeneration = false;
        source.steady = false;
        source.firstRingMs = 0;
        source.samplesSinceOpen = 0;
      }
      ::corevideo::core::nativeLogf("[browser] %s frame ring open (generation %llu, %dx%d)\n", job.id.c_str(),
                                    static_cast<unsigned long long>(job.names.generation), job.names.width,
                                    job.names.height);
      continue;
    }
    if (!job.lastChance) continue;  // the host is still starting: retry
    if (job.otherAdapter) {
      markHostDeadLocked(source, kBrowserAdapterMismatchMessage, true, commitNow);
    } else {
      markHostDeadLocked(source, job.failure.error, false, commitNow);
    }
  }
  // Every reader a job still holds (a stale open, a copy of a ring retired in
  // the unlocked window) goes to retiredRings_: the caller destroys it off the
  // mutex, never here (its CPU branch joins workers).
  for (auto& job : jobs)
    if (job.reader) retiredRings_.push_back(std::move(job.reader));
  for (auto& job : poolJobs)
    if (job.reader) retiredRings_.push_back(std::move(job.reader));
  for (auto& job : cpuJobs)
    if (job.reader) retiredRings_.push_back(std::move(job.reader));
#else
  (void)lock;
  (void)now;
#endif
}

void BrowserSourceHostAdapter::supervisorLoop() {
  std::unique_lock<std::mutex> lock(mutex_);
  while (!stopping_) {
    bool ringPending = false;
    for (const auto& [id, source] : sources_) ringPending = ringPending || source.ringOpenPending || source.ringAbandoned;
    supervisorCv_.wait_for(lock, std::chrono::milliseconds(ringPending ? 20 : 250));
    if (stopping_) {
      break;
    }
    flushDeferredLocked(lock);
    if (stopping_) {
      break;
    }
    const int64_t now = nowMs();

#ifdef _WIN32
    // 1) Liveness: reap dead hosts LOUDLY and schedule their backoff restart.
    for (auto& [id, source] : sources_) {
      if (source.processHandle == nullptr) {
        continue;
      }
      const DWORD wait = WaitForSingleObject(static_cast<HANDLE>(source.processHandle), 0);
      if (wait != WAIT_OBJECT_0) {
        continue;
      }
      DWORD exitCode = 0;
      GetExitCodeProcess(static_cast<HANDLE>(source.processHandle), &exitCode);
      closeProcessLocked(source);
      closeMappingLocked(source);
      retireOgrafPipeLocked(source);
      if (isPermanentBrowserHostExit(static_cast<int>(exitCode))) {
        source.policy.onPermanentFailure();  // the environment is wrong: respawning cannot help
      } else if (static_cast<int>(exitCode) == kBrowserHostExitDeviceRemoved) {
        source.policy.onFailureRetryNow();   // driver reset: a new host on the recovered device, now
      } else {
        source.policy.onFailure(now);
      }
      // #440 / T3.2: an exit code is wire vocabulary (BrowserHostExitMessage.h
      // lists the host's codes). Exit 3 means the browser runtime beside the
      // host is missing, which a tester on a machine we cannot see can fix.
      source.lastError = browserHostExitMessage(static_cast<int>(exitCode));
      ::corevideo::core::nativeLogf("[browser] WARNING %s host DIED (exit=%lu, failure %d/%d) — %s\n",
                   id.c_str(), static_cast<unsigned long>(exitCode),
                   source.policy.consecutiveFailures(),
                   BrowserHostRestartPolicy::kMaxConsecutiveFailures,
                   source.policy.gaveUp()
                       ? "GIVING UP; reload the source to retry"
                       : "restarting with backoff");
      if (!source.ografTarget.empty() && source.policy.gaveUp() && !source.ografGaveUpReported) {
        source.ografGaveUpReported = true;
        if (auto onGaveUp = ografEvents_.onGaveUp) {
          const std::string target = source.ografTarget;
          const std::string reason = "renderer host gave up after " +
                                     std::to_string(BrowserHostRestartPolicy::kMaxConsecutiveFailures) + " restarts";
          deferred_.push_back([onGaveUp, target, reason] { onGaveUp(target, reason); });
        }
      }
      }
#endif

    // 2) The frame ring: wedged hosts, and rings to open (UNLOCKED inside).
    superviseRingsLocked(lock, now);
    if (auto retired = takeRetiredRingsLocked(); !retired.empty()) {
      lock.unlock();
      retired.clear();  // off the mutex: a reader's CPU branch joins its workers
      lock.lock();
    }
    if (stopping_) {
      break;
    }

    // 3) Spawn candidates: sources with no live host whose backoff window opened.
    struct SpawnJob {
      Source snapshot;
    };
    std::vector<SpawnJob> jobs;
    const int64_t spawnNow = nowMs();
    for (auto& [id, source] : sources_) {
      if (source.processHandle != nullptr || source.spawnInFlight) {
        continue;
      }
      if (!source.policy.shouldAttemptRestart(spawnNow)) {
        continue;
      }
      source.spawnInFlight = true;
      // A retained old reader mapping must never share a name with its next
      // host. Keep each spawn's OS mapping distinct, including failed attempts.
      source.shmName = browsershm::shmName(currentPid(), nextMappingOrdinal_++);
      // Every launch gets a new ring generation (names), so the core never opens
      // a ring an earlier host left behind.
      ++source.ringGeneration;
      jobs.push_back(SpawnJob{source});
    }
    if (jobs.empty()) {
      continue;
    }

    // 4) Spawn UNLOCKED (CreateProcess can take tens of ms cold; the render
    //    thread polls frames under this mutex and must never wait on it).
    struct SpawnOutcome {
      std::string id;
      uint64_t generation = 0;
      uint64_t ringGeneration = 0;
      bool ok = false;
      bool permanent = false;
      int32_t luidHigh = 0;
      uint32_t luidLow = 0;
      void* processHandle = nullptr;
      void* stdinWrite = nullptr;
      std::string error;
      std::shared_ptr<ograf::OgrafCorePipe> pipe;
    };
#ifdef _WIN32
    int32_t luidHigh = 0;
    uint32_t luidLow = 0;
    const bool haveTarget = renderTarget_ != nullptr;
#if CVP_BROWSER_RING
    if (haveTarget) {
      luidHigh = renderTarget_->adapter.HighPart;
      luidLow = renderTarget_->adapter.LowPart;
    }
#endif
    const LaunchHook hook = launchHookForTest_;
#endif
    const auto onOgrafMessage = ografEvents_.onMessage;
    lock.unlock();
    std::vector<SpawnOutcome> outcomes;
    outcomes.reserve(jobs.size());
    for (auto& job : jobs) {
      SpawnOutcome outcome;
      outcome.id = job.snapshot.id;
      outcome.generation = job.snapshot.generation;
      outcome.ringGeneration = job.snapshot.ringGeneration;
#ifdef _WIN32
      outcome.luidHigh = luidHigh;
      outcome.luidLow = luidLow;
      BrowserHostLaunch launch{job.snapshot.url, job.snapshot.width, job.snapshot.height,
                               static_cast<uint32_t>(currentPid()), job.snapshot.ordinal,
                               job.snapshot.ringGeneration, luidHigh, luidLow};
      if (!job.snapshot.ografTarget.empty()) {
        // OGraf lane 2 Task 5: the control pipe exists before the host starts.
        launch.ografHarness = true;
        launch.controlPipe = ograf::ografPipeName(launch.corePid, launch.ordinal, launch.generation);
        launch.ografCache = job.snapshot.ografCache;
        launch.profileKey = "ograf-" + job.snapshot.ografTarget;
        const std::string target = job.snapshot.ografTarget;
        outcome.pipe = ograf::OgrafCorePipe::create(
            launch.controlPipe,
            [onOgrafMessage, target](const std::string& json) {
              if (onOgrafMessage) onOgrafMessage(target, json);
            },
            outcome.error);
      }
      if (!job.snapshot.ografTarget.empty() && !outcome.pipe) {
        // outcome.error names the pipe failure; retried with backoff.
      } else if (!CVP_BROWSER_RING || !haveTarget) {
        outcome.error = kNoRenderTargetError;
        outcome.permanent = true;
      } else if (hook) {
        outcome.ok = hook(launch, outcome.processHandle, outcome.stdinWrite, outcome.error);
      } else {
        job.snapshot.adapterLuidHigh = luidHigh;
        job.snapshot.adapterLuidLow = luidLow;
        outcome.ok = spawnHost(job.snapshot, launch, outcome.processHandle, outcome.stdinWrite, outcome.error);
      }
      if (!outcome.ok && outcome.pipe) {
        outcome.pipe->close();
        outcome.pipe.reset();
      }
#else
      BrowserHostLaunch launch{job.snapshot.url, job.snapshot.width, job.snapshot.height, 0, job.snapshot.ordinal,
                               job.snapshot.ringGeneration, 0, 0};
      outcome.ok = spawnHost(job.snapshot, launch, outcome.processHandle, outcome.stdinWrite, outcome.error);
#endif
      outcomes.push_back(std::move(outcome));
    }
    lock.lock();

    // 5) Commit under the lock, guarding against remove()/reload() races.
    const int64_t commitNow = nowMs();
    for (auto& outcome : outcomes) {
      auto it = sources_.find(outcome.id);
      if (it == sources_.end() || it->second.generation != outcome.generation || stopping_) {
        // Source vanished (or was recycled) while we were spawning: kill the orphan.
#ifdef _WIN32
        if (outcome.processHandle != nullptr) {
          TerminateProcess(static_cast<HANDLE>(outcome.processHandle), 0);
          CloseHandle(static_cast<HANDLE>(outcome.processHandle));
        }
        if (outcome.stdinWrite != nullptr) {
          CloseHandle(static_cast<HANDLE>(outcome.stdinWrite));
        }
#endif
        if (outcome.pipe) retiredPipes_.push_back(std::move(outcome.pipe));
        continue;
      }
      Source& source = it->second;
      source.spawnInFlight = false;
      if (outcome.ok) {
        source.processHandle = outcome.processHandle;
        source.stdinWrite = outcome.stdinWrite;
        ++source.generation;
        ++source.sourceEpoch;
#ifdef _WIN32
        // The ring opens on the supervisor thread within 2 s (superviseRingsLocked).
        // A fresh host starts from nothing: the slate shows until it paints,
        // and health is not "live" until it is steady again.
        if (source.ring) retiredRings_.push_back(std::move(source.ring));
        source.ring.reset();
        source.lastImage.reset();
        source.lastMonitorImage.reset();
        flushMissedFramesLocked(source);
        source.shownThisGeneration = false;
        source.steady = false;
        source.wedged = false;
        source.neverPainted = false;
        source.ringReopens = 0;
        source.firstRingMs = 0;
        source.samplesSinceOpen = 0;
        source.monitorRevisionAttempted = 0;
        source.ringAbandoned = false;
        source.ringOpenPending = true;
        source.ringOpenDeadlineMs = commitNow + kRingOpenWindowMs;
        source.adapterLuidHigh = outcome.luidHigh;
        source.adapterLuidLow = outcome.luidLow;
        source.launched = true;
#else
        if (preparation_) source.reader = std::make_shared<CpuReader>(source);
#endif
        ++source.restartCount;
        if (!source.ografTarget.empty()) {
          retireOgrafPipeLocked(source);
          source.ografPipe = std::move(outcome.pipe);
          if (auto onGeneration = ografEvents_.onGeneration) {
            const std::string target = source.ografTarget;
            const uint64_t generation = static_cast<uint64_t>(source.restartCount);
            deferred_.push_back([onGeneration, target, generation] { onGeneration(target, generation); });
          }
        }
        source.lastSequence = 0;
        source.lastMapAttemptMs = 0;
        ::corevideo::core::nativeLogf("[browser] %s host spawned (attempt %d, generation %llu)\n",
                     outcome.id.c_str(), source.restartCount,
                     static_cast<unsigned long long>(outcome.ringGeneration));
      } else {
        if (outcome.permanent) {
          source.policy.onPermanentFailure();
        } else {
          source.policy.onFailure(commitNow);
        }
        source.lastError = outcome.error;
        if (!source.ografTarget.empty() && source.policy.gaveUp() && !source.ografGaveUpReported) {
          source.ografGaveUpReported = true;
          if (auto onGaveUp = ografEvents_.onGaveUp) {
            const std::string target = source.ografTarget;
            const std::string reason = "renderer host gave up after " +
                                       std::to_string(BrowserHostRestartPolicy::kMaxConsecutiveFailures) +
                                       " restarts: " + outcome.error;
            deferred_.push_back([onGaveUp, target, reason] { onGaveUp(target, reason); });
          }
        }
        ::corevideo::core::nativeLogf("[browser] WARNING %s host SPAWN FAILED (failure %d/%d): %s — %s\n",
                     outcome.id.c_str(), source.policy.consecutiveFailures(),
                     BrowserHostRestartPolicy::kMaxConsecutiveFailures, outcome.error.c_str(),
                     source.policy.gaveUp() ? "GIVING UP; reload the source to retry"
                                            : "retrying with backoff");
      }
    }
  }
}

bool BrowserSourceHostAdapter::spawnHost(const Source& snapshot, const BrowserHostLaunch& launch,
                                         void*& processHandle, void*& stdinWrite, std::string& error) const {
  (void)launch;
  processHandle = nullptr;
  stdinWrite = nullptr;
#ifndef _WIN32
  // POSIX host spawn. The host is a separate process by design (page content
  // must never run in the core), and it is handed its arguments as an ARGV
  // VECTOR — never a shell string. The url is operator- and remote-supplied,
  // and this repo already shipped a shell-injection hole in the SRT ingest path
  // by interpolating a url into `/bin/sh -c`.
  if (hostExecutablePath_.empty() || !std::filesystem::exists(hostExecutablePath_)) {
    error = "corevideo-browser-host not found at '" + hostExecutablePath_ +
            "' (set COREVIDEO_BROWSER_HOST_PATH).";
    return false;
  }
  int controlPipe[2] = {-1, -1};
  if (::pipe(controlPipe) != 0) {
    error = "could not create the browser host control pipe.";
    return false;
  }
  const std::string width = std::to_string(snapshot.width);
  const std::string height = std::to_string(snapshot.height);
  const std::string fps = std::to_string(snapshot.fps);
  std::vector<std::string> args{
      hostExecutablePath_, "--url", snapshot.url, "--width", width,
      "--height", height, "--fps", fps, "--shm", snapshot.shmName,
  };
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (auto& argument : args) {
    argv.push_back(const_cast<char*>(argument.c_str()));
  }
  argv.push_back(nullptr);

  if (auto refusal = helper_signature::refusalFor(hostExecutablePath_, "the browser host"); !refusal.empty()) {
    ::close(controlPipe[0]);
    ::close(controlPipe[1]);
    error = refusal;
    return false;
  }
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(controlPipe[0]);
    ::close(controlPipe[1]);
    error = "fork failed for the browser host.";
    return false;
  }
  if (pid == 0) {
    // Child: the read end becomes stdin so closing our write end (or dying)
    // gives the host EOF and it exits — no orphaned hosts.
    ::dup2(controlPipe[0], STDIN_FILENO);
    ::close(controlPipe[0]);
    ::close(controlPipe[1]);
    ::execv(hostExecutablePath_.c_str(), argv.data());
    ::_exit(127);
  }
  ::close(controlPipe[0]);
  processHandle = reinterpret_cast<void*>(static_cast<intptr_t>(pid));
  stdinWrite = reinterpret_cast<void*>(static_cast<intptr_t>(controlPipe[1]));
  return true;
#else
  if (hostExecutablePath_.empty() || !std::filesystem::exists(hostExecutablePath_)) {
    error = "corevideo-browser-host.exe not found at '" + hostExecutablePath_ +
            "' (set COREVIDEO_BROWSER_HOST_PATH).";
    return false;
  }

  // stdin command pipe: the host reloads on "reload\n" and exits on EOF, so a
  // dead core can never leave orphan hosts behind.
  SECURITY_ATTRIBUTES pipeAttributes{};
  pipeAttributes.nLength = sizeof(pipeAttributes);
  pipeAttributes.bInheritHandle = TRUE;
  HANDLE stdinRead = nullptr;
  HANDLE stdinWriteLocal = nullptr;
  if (!CreatePipe(&stdinRead, &stdinWriteLocal, &pipeAttributes, 0)) {
    error = "CreatePipe failed (err=" + std::to_string(GetLastError()) + ").";
    return false;
  }
  // Only the child's read end may be inherited.
  SetHandleInformation(stdinWriteLocal, HANDLE_FLAG_INHERIT, 0);

  // Route the host's stdout AND stderr to OUR stderr (media-core.log): the
  // core's own stdout is the RPC channel and must never carry host output.
  HANDLE inheritableErr = nullptr;
  const HANDLE ourErr = GetStdHandle(STD_ERROR_HANDLE);
  if (ourErr != nullptr && ourErr != INVALID_HANDLE_VALUE) {
    DuplicateHandle(GetCurrentProcess(), ourErr, GetCurrentProcess(), &inheritableErr, 0, TRUE,
                    DUPLICATE_SAME_ACCESS);
  }

  // The Program-clocked frame ring (OGraf lane 1, browser-host/cef/HostOptions.h):
  // the core's pid, the source ordinal and this launch's generation name the
  // ring; the adapter LUID (decimal) is the compositor's.
  // (validateAddRequest refuses quotes, whitespace and backslashes in a URL; the
  // OGraf arguments are built here, so quoting each one is enough.)
  std::string commandLine = "\"" + hostExecutablePath_ + "\"";
  for (const auto& argument : browserHostArguments(launch)) commandLine += " \"" + argument + "\"";

  STARTUPINFOA startupInfo{};
  startupInfo.cb = sizeof(startupInfo);
  startupInfo.dwFlags = STARTF_USESTDHANDLES;
  startupInfo.hStdInput = stdinRead;
  startupInfo.hStdOutput = inheritableErr;
  startupInfo.hStdError = inheritableErr;
  PROCESS_INFORMATION processInfo{};
  const std::string workingDirectory =
      std::filesystem::path(hostExecutablePath_).parent_path().string();
  const BOOL created = CreateProcessA(
      hostExecutablePath_.c_str(), commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
      nullptr, workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startupInfo,
      &processInfo);
  const DWORD createError = GetLastError();
  CloseHandle(stdinRead);
  if (inheritableErr != nullptr) {
    CloseHandle(inheritableErr);
  }
  if (!created) {
    CloseHandle(stdinWriteLocal);
    error = "CreateProcessA('" + hostExecutablePath_ + "') failed (err=" +
            std::to_string(createError) + ").";
    return false;
  }
  CloseHandle(processInfo.hThread);
  processHandle = processInfo.hProcess;
  stdinWrite = stdinWriteLocal;
  return true;
#endif
}

void BrowserSourceHostAdapter::closeProcessLocked(Source& source) {
#ifdef _WIN32
  if (source.stdinWrite != nullptr) {
    // Closing stdin is the graceful quit signal (host exits on EOF)...
    CloseHandle(static_cast<HANDLE>(source.stdinWrite));
    source.stdinWrite = nullptr;
  }
  if (source.processHandle != nullptr) {
    // ...and the terminate right behind it keeps teardown deterministic without
    // ever waiting under the adapter mutex (the host has no state to flush).
    TerminateProcess(static_cast<HANDLE>(source.processHandle), 0);
    CloseHandle(static_cast<HANDLE>(source.processHandle));
    source.processHandle = nullptr;
  }
#else
  source.stdinWrite = nullptr;
  source.processHandle = nullptr;
#endif
}

void BrowserSourceHostAdapter::closeMappingLocked(Source& source) {
#ifdef _WIN32
  // The ring reader holds no keyed mutex outside a sample. It is destroyed by
  // the caller after mutex_ is released (takeRetiredRingsLocked). lastImage (the
  // core's own copy) stays for the 2 s hold.
  if (source.ring) retiredRings_.push_back(std::move(source.ring));
  source.ring.reset();
  source.ringOpenPending = false;
  source.ringAbandoned = false;
  source.unansweredSinceMs = 0;
#else
  source.reader.reset(); // in-flight reader job retains its own mapping safely
  if (source.view != nullptr && source.mappedBytes > 0) {
    ::munmap(const_cast<uint8_t*>(source.view), source.mappedBytes);
  }
  // mappingHandle carries the fd as an integer on POSIX. -1/0 means unset.
  if (source.mappingHandle != nullptr) {
    ::close(static_cast<int>(reinterpret_cast<intptr_t>(source.mappingHandle)));
  }
  source.view = nullptr;
  source.mappingHandle = nullptr;
  source.mappedBytes = 0;
  source.lastSequence = 0;
#endif
}

void BrowserSourceHostAdapter::tryMapLocked(Source& source, int64_t nowMsValue) {
#ifndef _WIN32
  if (nowMsValue - source.lastMapAttemptMs < kMapRetryIntervalMs) {
    return;
  }
  source.lastMapAttemptMs = nowMsValue;
  // Read-only shared mapping published by the host process. Retried on an
  // interval: the host is still booting for the first frames, and a missing
  // segment is normal until it publishes.
  const int fd = ::shm_open(source.shmName.c_str(), O_RDONLY, 0);
  if (fd < 0) {
    return;  // host still booting; retried on the next interval
  }
  const std::size_t bytes = browsershm::mappingBytes(source.width, source.height);
  void* view = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
  if (view == MAP_FAILED) {
    ::close(fd);
    ::corevideo::core::nativeLogf("[browser] WARNING %s mmap('%s', %zu) failed: %s\n",
                 source.id.c_str(), source.shmName.c_str(), bytes,
                 std::strerror(errno));
    return;
  }
  source.mappingHandle = reinterpret_cast<void*>(static_cast<intptr_t>(fd));
  source.view = static_cast<const uint8_t*>(view);
  source.mappedBytes = bytes;
  ::corevideo::core::nativeLogf("[browser] mapped %s shm='%s' (%dx%d)\n", source.id.c_str(),
               source.shmName.c_str(), source.width, source.height);
#else
  (void)source;
  (void)nowMsValue;  // Windows reads the frame ring, not the SHM
#endif
}

int64_t BrowserSourceHostAdapter::nowMs() const {
  if (clockForTest_) return clockForTest_();
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::unique_ptr<BrowserSourceHostAdapter> createBrowserSourceHostAdapter(
    std::shared_ptr<CpuSourcePreparation> preparation) {
  return std::make_unique<BrowserSourceHostAdapter>(std::string(), std::move(preparation));
}

}  // namespace corevideo::modules
