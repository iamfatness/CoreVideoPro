#include "core/BoundedAsyncLog.h"
#include "modules/VirtualCameraPublisher.h"
#include "modules/AsyncVirtualCameraPublisher.h"

#include "modules/ImageResize.h"
#include "modules/VirtualCameraFrame.h"
#include "modules/VirtualCameraShm.h"
#include "modules/VirtualCameraCorrelationMapping.h"
#include "modules/VirtualCameraHistory.h"
#include "modules/VirtualCameraRegistration.h"
#include "modules/VirtualCameraQaShmOnly.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#if defined(COREVIDEO_WITH_MAC_VIRTUALCAM) && COREVIDEO_WITH_MAC_VIRTUALCAM
#include "core/MainRunLoopHost.h"
#include "modules/CmioVirtualCameraSink.h"
#include "modules/HelperVirtualCameraPublisher.h"
#include "modules/SinkVirtualCameraPublisher.h"
#include "modules/VcamSinkHelper.h"
#include <chrono>
#include <cstdio>
#include <unistd.h>
#endif

#if defined(COREVIDEO_WITH_VIRTUALCAM) && COREVIDEO_WITH_VIRTUALCAM
#include <windows.h>
#include <mfapi.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>
#endif

namespace corevideo::modules {
namespace {

#if defined(COREVIDEO_WITH_VIRTUALCAM) && COREVIDEO_WITH_VIRTUALCAM

// The registered CLSID of corevideo-virtualcam.dll's media source (V2b). The
// DLL self-registers this; MFCreateVirtualCamera references it by string.
// {8B4B2C9E-2C4A-4E1D-9C7A-CDEF01234567}
constexpr wchar_t kMediaSourceClsid[] = L"{8B4B2C9E-2C4A-4E1D-9C7A-CDEF01234567}";

class WindowsVirtualCameraPublisher final : public IVirtualCameraPublisher {
 public:
  ~WindowsVirtualCameraPublisher() override { stop(); }

  bool start(int width, int height, int fps) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) {
      return true;
    }
    status_.width = width;
    status_.height = height;
    status_.fps = fps;
    status_.state = "starting";

    // #1572 QA: the slot only, no registration and no OS camera (VirtualCameraQaShmOnly.h).
    const auto qaShmOnly = virtualCameraQaShmOnly(std::getenv("COREVIDEO_QA_VCAM_SHM_ONLY"),
                                                  std::getenv("COREVIDEO_VCAM_SHM_DIR"));
    if (!qaShmOnly.refusal.empty()) {
      fail(qaShmOnly.refusal);
      return false;
    }
    if (qaShmOnly.enabled) {
      ::corevideo::core::nativeLogf("[virtualcam] QA SHM-only: slot in %s, no OS camera registered\n",
                                    virtualCameraShmDir().c_str());
    } else {
      const auto registration = ensureVirtualCameraRegistration();
      if (registration.predefinedUserMismatch) {
        ::corevideo::core::nativeLogf("[virtualcam] predefined HKCU differs from freshly opened user hive; using fresh ownership check\n");
      }
      if (!registration.ready) {
        fail(registration.warning);
        return false;
      }
      if (registration.repaired) {
        ::corevideo::core::nativeLogf("[virtualcam] repaired missing or stale per-user camera registration\n");
      }
    }

    // 1) Create the cross-session shared-memory slot (writer owns it). File-backed
    //    on %ProgramData% so the Frame Server, which serves the camera from
    //    session 0, can read what we publish from the user's session.
    shmFile_ = openVirtualCameraShmFile(/*writer=*/true);
    if (shmFile_ == INVALID_HANDLE_VALUE) {
      fail("Could not create the virtual-camera shared-memory file.");
      return false;
    }
    view_ = mapVirtualCameraShmView(shmFile_, /*writer=*/true, &mapping_);
    if (view_ == nullptr) {
      fail("Could not map the virtual-camera shared memory.");
      return false;
    }
    header_ = static_cast<VirtualCameraShmHeader*>(view_);
    const char* trace = std::getenv("COREVIDEO_DELIVERY_TRACE");
    correlation_.start(trace && std::string(trace) == "1", shmFile_);
    // The slot file is REUSED across app runs (never deleted - deleting would
    // orphan any Frame Server reader holding the old file object). It may hold
    // a previous session's frame, or an ODD seq if that session died mid-write.
    // Re-initialize under the seqlock so live readers never see a torn header,
    // and land on an EVEN seq so the odd/even write discipline stays intact.
    header_->seq = header_->seq | 1u;  // odd: writing (from any prior state)
    ::MemoryBarrier();
    header_->width = width;
    header_->height = height;
    header_->fps = fps;
    header_->byteLen = 0;      // no frame yet - readers hold/slate until we publish
    header_->frameNumber = 0;
    header_->magic = kVirtualCameraMagic;
    ::MemoryBarrier();
    header_->seq = (header_->seq | 1u) + 1u;  // even = complete
    if (!history_.start(shmFile_)) {
      fail("CAMERA_HISTORY_UNAVAILABLE: could not prepare bounded camera publication history.");
      return false;
    }
    ensureVirtualCameraServeLogFile();  // serving processes can append diagnostics

    // 2) Register the OS virtual camera (Win11 MFCreateVirtualCamera). The DLL
    //    named by kMediaSourceClsid serves NV12 samples read from the slot.
    if (qaShmOnly.enabled) return startPublishing(width, height, fps);
    std::wstring name16(status_.deviceName.begin(), status_.deviceName.end());
    const HRESULT hr = MFCreateVirtualCamera(
        MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
        MFVirtualCameraAccess_CurrentUser, name16.c_str(), kMediaSourceClsid, nullptr, 0,
        camera_.GetAddressOf());
    if (FAILED(hr) || camera_ == nullptr) {
      ::corevideo::core::nativeLogf("[virtualcam] MFCreateVirtualCamera failed hr=0x%08lx "
                           "(needs Win11 22000+ and the registered DLL)\n",
                   static_cast<unsigned long>(hr));
      fail("Windows rejected the virtual camera (needs Win11 22000+ and the registered DLL).");
      // Keep the SHM slot; the control plane can retry once the DLL is present.
      return false;
    }
    const HRESULT startHr = camera_->Start(nullptr);
    if (FAILED(startHr)) {
      ::corevideo::core::nativeLogf("[virtualcam] IMFVirtualCamera::Start failed hr=0x%08lx\n",
                   static_cast<unsigned long>(startHr));
      if (startHr == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND)) {
        fail("Windows could not load the registered camera DLL or a dependency. "
             "Run Register-VirtualCamera.cmd from this installation, then retry.");
      } else {
        fail("The virtual camera was created but could not be started.");
      }
      camera_->Remove();
      camera_.Reset();
      return false;
    }

    return startPublishing(width, height, fps);
  }

  // The slot is ready (and, outside QA SHM-only, the OS camera started): run the writer.
  bool startPublishing(int width, int height, int fps) {
    started_ = true;
    status_.enabled = true;
    status_.state = "live";
    status_.warning.clear();
    {
      std::lock_guard<std::mutex> queueLock(publishQueueMutex_);
      publishWorkerStop_ = false;
      pendingNv12_.reset();
    }
    acceptNv12_.store(true, std::memory_order_release);
    publishThread_ = std::thread([this] { publishLoop(); });
    ::corevideo::core::nativeLogf("[virtualcam] started %dx%d@%d '%s' (%s)\n", width, height,
                  fps, status_.deviceName.c_str(), camera_ ? "create+start ok" : "QA SHM-only");
    return true;
  }

  void publish(const ProgramFrame& frame) override {
    // publish() runs on the audio/output worker while start()/stop() run on the
    // command thread - serialize so a concurrent stop() can't free view_/header_
    // out from under us (use-after-free -> access violation).
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_ || header_ == nullptr || view_ == nullptr) {
      return;
    }
    // Prefer the native full-resolution program frame (the vcam serves a real
    // webcam, so no upscale from the 320x180 UI thumbnail). Fall back to the
    // small preview only if the full readback is not present this tick.
    const auto& px = !frame.programFullBgra.bgra.empty() ? frame.programFullBgra : programOutputThumbnail(frame);
    if (px.width <= 0 || px.height <= 0 || px.bgra.empty()) {
      return;
    }
    // Guard the raw reads below: the preview buffer must hold width*height*4
    // bytes, or resize/convert would read out of bounds (crash).
    if (px.bgra.size() < static_cast<std::size_t>(px.width) * px.height * 4) {
      return;
    }
    // Publish at the DECLARED size (the DLL's media type is fixed), so the camera
    // shows the real program instead of falling back to the slate on a size
    // mismatch. Scale the program preview to status_.width x status_.height.
    const int w = status_.width & ~1;
    const int h = status_.height & ~1;
    const std::uint8_t* srcBgra = px.bgra.data();
    if (px.width != w || px.height != h) {
      if (!resizeBgraBilinear(px.bgra.data(), px.width, px.height, w, h, resized_)) {
        return;
      }
      srcBgra = resized_.data();
    }
    if (!convertBgraToNv12(srcBgra, w, h, nv12_)) {
      return;
    }
    if (mirror_) {
      mirrorNv12InPlace(nv12_.data(), w, h);  // mirror-me self-view
    }
    auto* payload = static_cast<std::uint8_t*>(view_) + sizeof(VirtualCameraShmHeader);
    const std::size_t bytes = nv12_.size() <= kVirtualCameraMaxPayload ? nv12_.size()
                                                                        : kVirtualCameraMaxPayload;

    // Seqlock write: bump to odd, write, bump to even.
    correlation_.begin();
    header_->seq = header_->seq | 1u;  // odd, including recovery from an interrupted write
    ::MemoryBarrier();
    std::memcpy(payload, nv12_.data(), bytes);
    header_->width = w;
    header_->height = h;
    header_->byteLen = static_cast<std::uint32_t>(bytes);
    header_->frameNumber = frame.frameNumber;
    history_.publish(payload, w, h, header_->frameNumber, (header_->seq | 1u) + 1u,
        frame.frameNumber, frame.deliveredAt100ns);
    ::MemoryBarrier();
    header_->seq = (header_->seq | 1u) + 1u;  // even = complete
    correlation_.finish(header_->seq, header_->frameNumber, frame.frameNumber, frame.deliveredAt100ns);

    ++status_.framesPublished;
  }

  // Fast path: the frame is ALREADY NV12 (converted on the compositor tap thread).
  // Just mirror (optional) + seqlock-write the SHM. No per-pixel conversion here,
  // so this stays cheap on the audio/output worker.
  void publishNv12(const std::uint8_t* nv12, int width, int height) override {
    std::lock_guard<std::mutex> lock(mutex_);
    publishNv12Locked(nv12, width, height);
  }
  void publishNv12OnWorker(std::shared_ptr<const std::vector<std::uint8_t>> nv12,
                           int width, int height) override {
    if (!nv12 || nv12FrameSize(width, height) == 0 || nv12->size() < nv12FrameSize(width, height)) return;
    publishNv12(nv12->data(), width, height);
  }
  void publishNv12IdentifiedOnWorker(std::shared_ptr<const std::vector<std::uint8_t>> nv12,
      int width, int height, int64_t programSequence, int64_t deliveredAt100ns) override {
    if (!nv12 || nv12FrameSize(width, height) == 0 || nv12->size() < nv12FrameSize(width, height)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    publishNv12Locked(nv12->data(), width, height, programSequence, deliveredAt100ns);
  }

  void publishNv12Shared(std::shared_ptr<const std::vector<std::uint8_t>> nv12,
                         int width, int height) override {
    // Latest-frame handoff: never make the compositor tap wait for a file-backed
    // SHM write or for Frame Server activity. If the camera writer falls behind,
    // replace its pending frame instead of building latency or starving stream.
    if (!nv12 || !acceptNv12_.load(std::memory_order_acquire)) return;
    {
      std::lock_guard<std::mutex> lock(publishQueueMutex_);
      if (publishWorkerStop_ || !acceptNv12_.load(std::memory_order_relaxed)) return;
      pendingNv12_ = std::move(nv12);
      pendingWidth_ = width;
      pendingHeight_ = height;
    }
    publishQueueCv_.notify_one();
  }

  void stop() override {
    // Stop and join the SHM writer before releasing its mapped view. Do not hold
    // mutex_ while joining: the writer takes it around the actual seqlock write.
    acceptNv12_.store(false, std::memory_order_release);
    {
      std::lock_guard<std::mutex> queueLock(publishQueueMutex_);
      publishWorkerStop_ = true;
      pendingNv12_.reset();
    }
    publishQueueCv_.notify_all();
    if (publishThread_.joinable()) publishThread_.join();

    std::lock_guard<std::mutex> lock(mutex_);
    history_.stop();
    if (camera_ != nullptr) {
      camera_->Stop();
      camera_->Remove();
      camera_.Reset();
    }
    if (view_ != nullptr) {
      UnmapViewOfFile(view_);
      view_ = nullptr;
      header_ = nullptr;
    }
    if (mapping_ != nullptr) {
      CloseHandle(mapping_);
      mapping_ = nullptr;
    }
    if (shmFile_ != INVALID_HANDLE_VALUE) {
      CloseHandle(shmFile_);
      shmFile_ = INVALID_HANDLE_VALUE;
      // NEVER delete the slot file here. Frame Server readers hold the file
      // object via FILE_SHARE_DELETE; deleting unlinks it under them, and a
      // later start() creates a NEW file object the orphaned readers never
      // see - frozen frames / slate / program-slate strobing forever (the
      // "flashing camera" class). The writer re-opens IN PLACE on start()
      // and the reader self-heals by path (SharedFrameReader).
    }
    started_ = false;
    status_.enabled = false;
    if (status_.state == "live" || status_.state == "starting") {
      status_.state = "off";
    }
  }

  VirtualCameraStatus status() const override {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
  }

  void setMirror(bool mirror) override {
    std::lock_guard<std::mutex> lock(mutex_);
    mirror_ = mirror;
  }

  void setDeviceName(const std::string& name) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_ && !name.empty()) {
      status_.deviceName = name;  // takes effect at the next start()
    }
  }

 private:
  void publishLoop() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
      std::shared_ptr<const std::vector<std::uint8_t>> frame;
      int width = 0;
      int height = 0;
      {
        std::unique_lock<std::mutex> lock(publishQueueMutex_);
        publishQueueCv_.wait(lock, [this] { return publishWorkerStop_ || pendingNv12_; });
        if (publishWorkerStop_) return;
        frame = std::move(pendingNv12_);
        width = pendingWidth_;
        height = pendingHeight_;
      }
      if (!frame) continue;
      std::lock_guard<std::mutex> lock(mutex_);
      publishNv12Locked(frame->data(), width, height);
    }
  }

  void publishNv12Locked(const std::uint8_t* nv12, int width, int height,
                         int64_t programSequence = 0, int64_t deliveredAt100ns = 0) {
    if (!started_ || header_ == nullptr || view_ == nullptr || nv12 == nullptr) return;
    const int w = status_.width & ~1;
    const int h = status_.height & ~1;
    if (width != w || height != h) return;
    const std::size_t bytes = nv12FrameSize(w, h);
    if (bytes == 0 || bytes > kVirtualCameraMaxPayload) return;
    auto* payload = static_cast<std::uint8_t*>(view_) + sizeof(VirtualCameraShmHeader);
    correlation_.begin();
    header_->seq = header_->seq | 1u;
    ::MemoryBarrier();
    if (mirror_) {
      nv12_.assign(nv12, nv12 + bytes);
      mirrorNv12InPlace(nv12_.data(), w, h);
      std::memcpy(payload, nv12_.data(), bytes);
    } else {
      std::memcpy(payload, nv12, bytes);
    }
    header_->width = w;
    header_->height = h;
    header_->byteLen = static_cast<std::uint32_t>(bytes);
    header_->frameNumber = header_->frameNumber + 1;
    history_.publish(payload, w, h, header_->frameNumber, (header_->seq | 1u) + 1u,
        programSequence, deliveredAt100ns);
    ::MemoryBarrier();
    header_->seq = (header_->seq | 1u) + 1u;
    correlation_.finish(header_->seq, header_->frameNumber, programSequence, deliveredAt100ns);
    ++status_.framesPublished;
  }

  void fail(const std::string& message) {
    status_.state = "failed";
    status_.warning = message;
    ::corevideo::core::nativeLogf("[virtualcam] %s\n", message.c_str());
  }

  mutable std::mutex mutex_;
  VirtualCameraCorrelationMapping correlation_;
  VirtualCameraHistoryWriter history_;
  std::atomic<bool> acceptNv12_{false};
  std::mutex publishQueueMutex_;
  std::condition_variable publishQueueCv_;
  bool publishWorkerStop_ = true;
  std::shared_ptr<const std::vector<std::uint8_t>> pendingNv12_;
  int pendingWidth_ = 0;
  int pendingHeight_ = 0;
  std::thread publishThread_;
  bool started_ = false;
  bool mirror_ = false;
  HANDLE shmFile_ = INVALID_HANDLE_VALUE;
  HANDLE mapping_ = nullptr;
  void* view_ = nullptr;
  VirtualCameraShmHeader* header_ = nullptr;
  std::vector<std::uint8_t> nv12_;
  std::vector<std::uint8_t> resized_;
  Microsoft::WRL::ComPtr<IMFVirtualCamera> camera_;
  VirtualCameraStatus status_;
};

#endif  // COREVIDEO_WITH_VIRTUALCAM

class NoopVirtualCameraPublisher final : public IVirtualCameraPublisher {
 public:
  bool start(int width, int height, int fps) override {
    status_.width = width;
    status_.height = height;
    status_.fps = fps;
    status_.enabled = true;
    status_.state = "live";  // simulated for the stub / non-Windows build
    return true;
  }
  void publish(const ProgramFrame&) override { ++status_.framesPublished; }
  void publishNv12Shared(std::shared_ptr<const std::vector<std::uint8_t>> nv12,
                         int, int) override {
    if (nv12) ++status_.framesPublished;
  }
  void stop() override {
    status_.enabled = false;
    status_.state = "off";
  }
  VirtualCameraStatus status() const override { return status_; }
  void setFramerEnabled(bool enabled) override {
    status_.framerEnabled = enabled;
    status_.framerState = enabled ? "unavailable" : "off";
    status_.framerWarning = enabled ? "OH Framer requires a real Windows D3D11 webcam output. Clean video continues." : "";
  }
  void setDeviceName(const std::string& name) override {
    if (!name.empty()) status_.deviceName = name;
  }

 private:
  VirtualCameraStatus status_;
};

}  // namespace

#if defined(COREVIDEO_WITH_MAC_VIRTUALCAM) && COREVIDEO_WITH_MAC_VIRTUALCAM
namespace {
// Empty until the real core opts in (enableVirtualCameraSinkHelper).
std::string& sinkHelperExecutable() {
  static std::string path;
  return path;
}
}  // namespace
#endif

std::unique_ptr<IVirtualCameraPublisher> createVirtualCameraPublisher() {
#if defined(COREVIDEO_WITH_VIRTUALCAM) && COREVIDEO_WITH_VIRTUALCAM
  return std::make_unique<AsyncVirtualCameraPublisher>(std::make_unique<WindowsVirtualCameraPublisher>());
#elif defined(COREVIDEO_WITH_MAC_VIRTUALCAM) && COREVIDEO_WITH_MAC_VIRTUALCAM
  // macOS (roadmap M9.2): the CoreVideo Pro Camera extension's sink stream, fed
  // through a helper process so a camera extension that registers after this
  // process first touched CoreMediaIO is still found (VcamHelperRespawnPolicy.h).
  return std::make_unique<AsyncVirtualCameraPublisher>(std::make_unique<HelperVirtualCameraPublisher>(
      createPosixVcamHelperLauncher(sinkHelperExecutable(), {kVcamSinkHelperArgument}),
      defaultHelperVirtualCameraClocks(machHostClockNs),
      [] { return readOwnCameraDeviceView().registered ? 1 : 0; }));
#else
  return std::make_unique<NoopVirtualCameraPublisher>();
#endif
}

#if defined(COREVIDEO_WITH_MAC_VIRTUALCAM) && COREVIDEO_WITH_MAC_VIRTUALCAM
void enableVirtualCameraSinkHelper() { sinkHelperExecutable() = currentExecutablePath(); }

namespace {

std::string jsonText(const std::string& in) {
  std::string out;
  for (char c : in) {
    if (c == '"' || c == '\\') out.push_back('\\');
    if (static_cast<unsigned char>(c) < 0x20) continue;
    out.push_back(c);
  }
  return out;
}

// One line of JSON on stdout: what a NEWBORN process sees of our camera. The
// shell asks this instead of its own long-lived CoreMediaIO view.
int runDeviceProbe() {
  const auto started = std::chrono::steady_clock::now();
  const auto view = readOwnCameraDeviceView();
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  std::printf("{\"registered\":%s,\"runningSomewhere\":%s,\"deviceUid\":\"%s\",\"modelUid\":\"%s\",\"readMs\":%.1f}\n",
              view.registered ? "true" : "false", view.runningSomewhere ? "true" : "false",
              jsonText(view.deviceUid).c_str(), jsonText(view.modelUid).c_str(), ms);
  std::fflush(stdout);
  return 0;
}

int runSinkHelper() {
  // Only as a child of the same executable: the core (VcamSinkHelper.h).
  if (!vcamHelperParentAllowed(currentExecutablePath(), executablePathOfProcess(::getppid()))) {
    std::fprintf(stderr, "[virtualcam] sink helper refused: it runs only as a child of the CoreVideo Pro core\n");
    return kVcamHelperExitBadInvocation;
  }
  // The main thread services the main run loop (CoreMediaIO applies device
  // changes there); the helper loop runs on the worker.
  return core::runWithMainRunLoop([] {
    return runVcamSinkHelperFromDescriptors(kVcamHelperRegionFd, kVcamHelperWakeFd, createCmioVirtualCameraSink(),
                                            machHostClockNs);
  });
}

}  // namespace

bool runVirtualCameraProcessMode(int argc, char** argv, int* exitCode) {
  if (argc < 2 || argv == nullptr || argv[1] == nullptr) return false;
  const std::string mode = argv[1];
  int result = 0;
  if (mode == kVcamSinkHelperArgument) result = runSinkHelper();
  else if (mode == kVcamDeviceProbeArgument) result = runDeviceProbe();
  else return false;
  if (exitCode != nullptr) *exitCode = result;
  return true;
}
#else
void enableVirtualCameraSinkHelper() {}
bool runVirtualCameraProcessMode(int, char**, int*) { return false; }
#endif

}  // namespace corevideo::modules
