#include "modules/MultiviewSrtOutput.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

#include "core/BoundedAsyncLog.h"
#include "modules/EncoderCapacityProbe.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace corevideo::modules {
namespace {

using Clock = std::chrono::steady_clock;

int64_t steadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// Bounded writer queue: about 2 s at the spike's rates. Overflow means FFmpeg
// or the network is behind; dropping to the next keyframe keeps the remote
// picture decodable and current instead of growing latency without bound.
constexpr size_t kMaxQueuedChunks = 60;
constexpr size_t kMaxQueuedBytes = 4u * 1024u * 1024u;

#if defined(_WIN32)
std::string resolveFfmpeg() {
  constexpr const char* kName = "ffmpeg.exe";
  std::vector<std::filesystem::path> candidates;
  for (const char* env : {"COREVIDEO_FFMPEG_BIN_DIR", "FFMPEG_BIN_DIR"}) {
    char buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableA(env, buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH) candidates.emplace_back(std::filesystem::path(buffer) / kName);
  }
  char module[MAX_PATH] = {};
  const DWORD moduleLength = GetModuleFileNameA(nullptr, module, MAX_PATH);
  if (moduleLength > 0 && moduleLength < MAX_PATH)
    candidates.emplace_back(std::filesystem::path(module).parent_path() / kName);
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) return candidate.string();
  }
  char resolved[MAX_PATH] = {};
  if (SearchPathA(nullptr, kName, nullptr, MAX_PATH, resolved, nullptr) > 0) return resolved;
  return {};
}

// Kill-on-close job so the muxer never outlives an abnormal core exit and
// keeps a remote viewer looking at a frozen picture.
HANDLE muxerJob() {
  static HANDLE job = [] {
    HANDLE created = CreateJobObjectW(nullptr, nullptr);
    if (created) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    return created;
  }();
  return job;
}
#endif

}  // namespace

struct MultiviewSrtOutput::Impl {
  explicit Impl(std::shared_ptr<MultiviewEncodeHub> hubIn) : hub(std::move(hubIn)), tap(hub->tap()) {
    worker = std::thread([this] { run(); });
  }

  ~Impl() {
    {
      std::lock_guard<std::mutex> lock(controlMutex);
      exiting = true;
    }
    controlCv.notify_all();
    if (worker.joinable()) worker.join();
  }

  // ---- shared state --------------------------------------------------------
  std::shared_ptr<MultiviewEncodeHub> hub;
  std::shared_ptr<MultiviewEncodeTap> tap;

  std::mutex controlMutex;
  std::condition_variable controlCv;
  MultiviewOutputRequest desired;
  uint64_t desiredRevision = 0;
  bool exiting = false;

  mutable std::mutex statusMutex;
  MultiviewOutputStatus published;

  std::thread worker;

  // ---- pipeline (worker thread owns; the hub's encoder thread and the writer
  // touch only the queue and the counters) ------------------------------------
  uint64_t consumerId = 0;
  MultiviewOutputRequest active;
  bool running = false;

  // A failure reported by the hub (its worker thread), acted on by ours.
  std::mutex hubFailureMutex;
  std::string hubFailureReason;
  std::string hubFailureSentence;
  std::atomic<bool> hubFailed{false};

  struct Chunk {
    std::vector<uint8_t> bytes;
    bool keyframe = false;
  };
  std::mutex queueMutex;
  std::condition_variable queueCv;
  std::deque<Chunk> queue;
  size_t queuedBytes = 0;
  bool waitingForKeyframe = true;
  bool writerStop = false;
  std::atomic<bool> writerFailed{false};
  std::atomic<bool> writerExited{true};
  std::thread writer;

  std::atomic<uint64_t> framesEncoded{0};
  std::atomic<uint64_t> bytesEncoded{0};
  std::atomic<uint64_t> bytesWritten{0};
  std::atomic<uint64_t> muxDropped{0};
  std::atomic<int64_t> lastChunkSteadyMs{0};

#if defined(_WIN32)
  HANDLE muxerProcess = nullptr;
  HANDLE muxerStdin = nullptr;
  DWORD muxerPid = 0;
#endif
  std::string muxerLog;

  // ---- status helpers --------------------------------------------------------
  void setStatus(const std::function<void(MultiviewOutputStatus&)>& edit) {
    std::lock_guard<std::mutex> lock(statusMutex);
    edit(published);
  }

  void failLoud(const std::string& reason, const std::string& sentence) {
    ::corevideo::core::nativeLogf("[multiview-output] FAILED reason=%s: %s\n", reason.c_str(), sentence.c_str());
    stopPipeline();
    setStatus([&](MultiviewOutputStatus& s) {
      s.state = "failed";
      s.reason = reason;
      s.error = sentence;
      s.fpsOut = s.kbpsOut = 0;
      s.stalled = false;
    });
  }

  // ---- worker --------------------------------------------------------------
  void run() {
    uint64_t appliedRevision = 0;
    auto lastStats = Clock::now();
    uint64_t lastFrames = 0, lastBytes = 0;
    for (;;) {
      MultiviewOutputRequest request;
      bool changed = false;
      {
        std::unique_lock<std::mutex> lock(controlMutex);
        controlCv.wait_for(lock, std::chrono::milliseconds(250),
                           [&] { return exiting || desiredRevision != appliedRevision || hubFailed.load(); });
        if (exiting) break;
        if (desiredRevision != appliedRevision) {
          appliedRevision = desiredRevision;
          request = desired;
          changed = true;
        }
      }
      if (changed) {
        stopPipeline();
        if (request.enabled) {
          startPipeline(request, appliedRevision);
        } else {
          setStatus([&](MultiviewOutputStatus& s) {
            s = MultiviewOutputStatus{};
          });
          ::corevideo::core::nativeLogf("[multiview-output] disabled\n");
        }
        lastStats = Clock::now();
        lastFrames = framesEncoded.load();
        lastBytes = bytesEncoded.load();
        continue;
      }
      if (!running) continue;
      supervise();
      const auto now = Clock::now();
      const double seconds = std::chrono::duration<double>(now - lastStats).count();
      if (seconds >= 1.0) {
        publishStats(seconds, framesEncoded.load() - lastFrames, bytesEncoded.load() - lastBytes);
        lastStats = now;
        lastFrames = framesEncoded.load();
        lastBytes = bytesEncoded.load();
      }
    }
    stopPipeline();
  }

  bool revisionChanged(uint64_t revision) {
    std::lock_guard<std::mutex> lock(controlMutex);
    return exiting || desiredRevision != revision;
  }

  bool takeHubFailure(std::string& reason, std::string& sentence) {
    if (!hubFailed.exchange(false)) return false;
    std::lock_guard<std::mutex> lock(hubFailureMutex);
    reason = hubFailureReason;
    sentence = hubFailureSentence;
    return true;
  }

  void copyHubStatus(MultiviewOutputStatus& s, const MultiviewEncodeHubStatus& h) {
    s.sourceWidth = h.sourceWidth;
    s.sourceHeight = h.sourceHeight;
    s.encodeMsAvg = h.encodeMsAvg;
    s.encodeMsP95 = h.encodeMsP95;
    s.encodeMsMax = h.encodeMsMax;
    s.passes = h.passes;
    s.submitted = h.submitted;
    s.submitRefused = h.submitRefused;
    s.unreadReplaced = h.unreadReplaced;
    s.liveGpuEncoders = h.liveGpuEncoders;
    s.recordingActive = h.recordingActive;
    s.probeSessionCeiling = h.probeSessionCeiling;
    s.probeStatus = h.probeStatus;
    s.sharedConsumers = h.consumers;
  }

  void startPipeline(const MultiviewOutputRequest& request, uint64_t revision) {
    active = request;
    const auto redacted = redactMultiviewOutputUrl(request.url);
    setStatus([&](MultiviewOutputStatus& s) {
      s = MultiviewOutputStatus{};
      s.enabled = true;
      s.state = "starting";
      s.url = redacted;
      s.width = request.width;
      s.height = request.height;
      s.fps = request.fps;
      s.bitrateKbps = request.bitrateKbps;
      s.startedAtSteadyMs = steadyMs();
    });
    ::corevideo::core::nativeLogf("[multiview-output] starting url=%s %dx%d@%d %dkbps\n", redacted.c_str(),
                                  request.width, request.height, request.fps, request.bitrateKbps);

    // 1. Join the shared multiview encode. The hub asks the compositor for the
    // encoder export, waits (bounded) for a picture and takes the hardware
    // session, or reports a named failure; nothing is spawned before that.
    {
      std::lock_guard<std::mutex> lock(queueMutex);
      queue.clear();
      queuedBytes = 0;
      waitingForKeyframe = true;  // the muxer must start on an IDR
      writerStop = false;
    }
    hubFailed.store(false);
    MultiviewEncodeHub::Consumer consumer;
    consumer.name = "srt";
    consumer.profile.width = request.width;
    consumer.profile.height = request.height;
    consumer.profile.fps = request.fps;
    consumer.profile.bitrateKbps = request.bitrateKbps;
    consumer.profile.gopSeconds = 1.0;
    consumer.onUnit = [this](const MultiviewEncodedUnit& unit) { onChunk(*unit.chunk); };
    consumer.onFailure = [this](const std::string& reason, const std::string& sentence) {
      {
        std::lock_guard<std::mutex> lock(hubFailureMutex);
        hubFailureReason = reason;
        hubFailureSentence = sentence;
      }
      hubFailed.store(true);
      controlCv.notify_all();
    };
    consumerId = hub->attach(std::move(consumer));
    const auto deadline = Clock::now() + std::chrono::seconds(6);
    for (;;) {
      std::string reason, sentence;
      if (takeHubFailure(reason, sentence)) {
        failLoud(reason, sentence);
        return;
      }
      if (revisionChanged(revision)) return;  // the worker loop stops and re-plans
      if (hub->status().state == "running") break;
      if (Clock::now() > deadline) {
        failLoud("encoder-start-timeout", "The shared multiview encoder did not start within 6 s.");
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    running = true;  // from here stopPipeline() detaches and stops the muxer

    // 2. The muxer, then the writer that drains what the encoder queued.
    std::string spawnError;
    if (!spawnMuxer(request, spawnError)) {
      failLoud("muxer-start-failed", spawnError);
      return;
    }
    startWriter();
    hub->requestKeyframe();  // a fresh IDR for the muxer's first packet
    const auto hubStatus = hub->status();
    setStatus([&](MultiviewOutputStatus& s) {
      copyHubStatus(s, hubStatus);
      s.muxerLog = muxerLog;
#if defined(_WIN32)
      s.muxerProcessId = muxerPid;
#endif
    });
    ::corevideo::core::nativeLogf(
        "[multiview-output] joined the shared encode source=%dx%d -> %dx%d@%d consumers=%d gpuEncodersLive=%u\n",
        hubStatus.sourceWidth, hubStatus.sourceHeight, hubStatus.active.width, hubStatus.active.height,
        hubStatus.active.fps, hubStatus.consumers, hubStatus.liveGpuEncoders);
  }

  // Hub encoder thread. Copies the access unit into the bounded queue; never
  // blocks on FFmpeg.
  void onChunk(const GpuEncodedChunk& chunk) {
    const auto nowNs = MultiviewEncodeTap::steadyNowNs();
    framesEncoded.fetch_add(1, std::memory_order_relaxed);
    bytesEncoded.fetch_add(chunk.size, std::memory_order_relaxed);
    lastChunkSteadyMs.store(nowNs / 1'000'000, std::memory_order_relaxed);
    std::unique_lock<std::mutex> lock(queueMutex);
    if (writerStop) return;
    if (waitingForKeyframe && !chunk.keyframe) {
      muxDropped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    waitingForKeyframe = false;
    if (queue.size() >= kMaxQueuedChunks || queuedBytes + chunk.size > kMaxQueuedBytes) {
      const auto dropped = queue.size() + 1;
      muxDropped.fetch_add(dropped, std::memory_order_relaxed);
      queue.clear();
      queuedBytes = 0;
      if (!chunk.keyframe) {
        waitingForKeyframe = true;
        lock.unlock();
        hub->requestKeyframe();
        ::corevideo::core::nativeLogf("[multiview-output] writer behind: dropped %zu access units, waiting for a keyframe\n",
                                      dropped);
        return;
      }
      muxDropped.fetch_sub(1, std::memory_order_relaxed);  // this keyframe is kept
    }
    Chunk copy;
    copy.bytes = closeAccessUnitNow(chunk.data, chunk.size);
    copy.keyframe = chunk.keyframe;
    queuedBytes += copy.bytes.size();
    queue.push_back(std::move(copy));
    lock.unlock();
    queueCv.notify_one();
  }

  void startWriter() {
    {
      std::lock_guard<std::mutex> lock(queueMutex);
      writerStop = false;
    }
    writerFailed.store(false);
    writerExited.store(false);
    writer = std::thread([this] { writeLoop(); });
  }

  void writeLoop() {
    for (;;) {
      Chunk chunk;
      {
        std::unique_lock<std::mutex> lock(queueMutex);
        queueCv.wait(lock, [&] { return writerStop || !queue.empty(); });
        if (writerStop) break;
        chunk = std::move(queue.front());
        queue.pop_front();
        queuedBytes -= chunk.bytes.size();
      }
#if defined(_WIN32)
      size_t offset = 0;
      while (offset < chunk.bytes.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(chunk.bytes.size() - offset, 1u << 20));
        if (!WriteFile(muxerStdin, chunk.bytes.data() + offset, want, &wrote, nullptr) || wrote == 0) {
          writerFailed.store(true);
          writerExited.store(true);
          return;
        }
        offset += wrote;
      }
      bytesWritten.fetch_add(chunk.bytes.size(), std::memory_order_relaxed);
#endif
    }
    writerExited.store(true);
  }

  bool spawnMuxer(const MultiviewOutputRequest& request, std::string& error) {
#if defined(_WIN32)
    const auto ffmpeg = resolveFfmpeg();
    if (ffmpeg.empty()) {
      error = "ffmpeg.exe was not found (COREVIDEO_FFMPEG_BIN_DIR, beside the core, or PATH); it muxes the SRT stream.";
      return false;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &inherit, 1u << 20)) {
      error = "Could not create the muxer pipe (win32 " + std::to_string(GetLastError()) + ").";
      return false;
    }
    SetHandleInformation(writeEnd, HANDLE_FLAG_INHERIT, 0);
    const auto logPath = std::filesystem::temp_directory_path() /
        ("corevideo-multiview-srt-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(steadyMs()) + ".log");
    muxerLog = logPath.string();
    HANDLE logHandle = CreateFileA(muxerLog.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logHandle == INVALID_HANDLE_VALUE) { logHandle = nullptr; muxerLog.clear(); }
    HANDLE nul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = readEnd;
    startup.hStdOutput = nul != INVALID_HANDLE_VALUE ? nul : nullptr;
    startup.hStdError = logHandle ? logHandle : startup.hStdOutput;
    auto commandLine = quoteMultiviewArgv(buildMultiviewSrtMuxArgv(ffmpeg, request.url, request.fps));
    std::vector<char> mutableLine(commandLine.begin(), commandLine.end());
    mutableLine.push_back('\0');
    PROCESS_INFORMATION info{};
    const BOOL started = CreateProcessA(ffmpeg.c_str(), mutableLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &startup, &info);
    const DWORD spawnError = started ? 0 : GetLastError();
    CloseHandle(readEnd);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (logHandle) CloseHandle(logHandle);
    if (!started) {
      CloseHandle(writeEnd);
      error = "FFmpeg did not start (win32 " + std::to_string(spawnError) + ").";
      return false;
    }
    if (HANDLE job = muxerJob()) AssignProcessToJobObject(job, info.hProcess);
    CloseHandle(info.hThread);
    muxerProcess = info.hProcess;
    muxerPid = info.dwProcessId;
    muxerStdin = writeEnd;
    ::corevideo::core::nativeLogf("[multiview-output] muxer pid=%lu ffmpeg=%s log=%s\n",
                                  static_cast<unsigned long>(muxerPid), ffmpeg.c_str(), muxerLog.c_str());
    return true;
#else
    (void)request;
    error = "The multiview output spike is Windows-only (Media Foundation encoder + FFmpeg muxer).";
    return false;
#endif
  }

  // Worker thread, about four times a second while running.
  void supervise() {
    std::string reason, sentence;
    if (takeHubFailure(reason, sentence)) {
      failLoud(reason, sentence);
      return;
    }
#if defined(_WIN32)
    if (muxerProcess && WaitForSingleObject(muxerProcess, 0) == WAIT_OBJECT_0) {
      DWORD code = 0;
      GetExitCodeProcess(muxerProcess, &code);
      failLoud("muxer-exited", "FFmpeg (the SRT muxer) exited with code " + std::to_string(code) +
               ". The SRT peer may have refused or closed the connection; see " + muxerLog + ".");
      return;
    }
#endif
    if (writerFailed.load()) {
      failLoud("muxer-pipe-broken", "Writing the H.264 stream to FFmpeg failed; see " + muxerLog + ".");
      return;
    }
  }

  void publishStats(double seconds, uint64_t framesDelta, uint64_t bytesDelta) {
    const auto rate = multiviewRate(framesDelta, bytesDelta, seconds);
    const auto lastChunk = lastChunkSteadyMs.load();
    const auto hubStatus = hub->status();
    bool becameLive = false, becameStalled = false;
    setStatus([&](MultiviewOutputStatus& s) {
      const bool stalled = lastChunk == 0 ? (steadyMs() - s.startedAtSteadyMs > 2000)
                                          : (steadyMs() - lastChunk > 2000);
      if (s.state == "starting" && framesEncoded.load() > 0) {
        s.state = "live";
        becameLive = true;
      }
      becameStalled = stalled && !s.stalled;
      s.stalled = stalled;
      s.fpsOut = rate.fps;
      s.kbpsOut = rate.kbps;
      s.framesEncoded = framesEncoded.load();
      s.bytesSent = bytesWritten.load();
      s.muxDropped = muxDropped.load();
      copyHubStatus(s, hubStatus);
    });
    if (becameLive) ::corevideo::core::nativeLogf("[multiview-output] live: first access unit sent\n");
    if (becameStalled)
      ::corevideo::core::nativeLogf("[multiview-output] STALLED: no access unit for 2 s (multiview not rendering?)\n");
  }

  void stopPipeline() {
    // Leave the shared encode first: after detach() no onChunk runs, so the
    // queue below cannot refill. The hub stops the encoder when nobody is left.
    if (consumerId != 0) {
      hub->detach(consumerId);
      consumerId = 0;
    }
    hubFailed.store(false);
    {
      std::lock_guard<std::mutex> lock(queueMutex);
      writerStop = true;
      queue.clear();
      queuedBytes = 0;
    }
    queueCv.notify_all();
#if defined(_WIN32)
    // A writer blocked in WriteFile on a stuck FFmpeg is released by ending
    // FFmpeg (the pipe breaks), never by waiting on it without bound.
    const auto writerDeadline = Clock::now() + std::chrono::milliseconds(500);
    while (writer.joinable() && !writerExited.load() && Clock::now() < writerDeadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (writer.joinable() && !writerExited.load() && muxerProcess) TerminateProcess(muxerProcess, 1);
#endif
    if (writer.joinable()) writer.join();
#if defined(_WIN32)
    if (muxerStdin) {
      CloseHandle(muxerStdin);
      muxerStdin = nullptr;
    }
    if (muxerProcess) {
      if (WaitForSingleObject(muxerProcess, 1000) != WAIT_OBJECT_0) TerminateProcess(muxerProcess, 1);
      WaitForSingleObject(muxerProcess, 1000);
      CloseHandle(muxerProcess);
      muxerProcess = nullptr;
      muxerPid = 0;
    }
#endif
    if (running) ::corevideo::core::nativeLogf("[multiview-output] stopped frames=%llu muxDropped=%llu\n",
        static_cast<unsigned long long>(framesEncoded.load()), static_cast<unsigned long long>(muxDropped.load()));
    running = false;
    framesEncoded.store(0);
    bytesEncoded.store(0);
    bytesWritten.store(0);
    muxDropped.store(0);
    lastChunkSteadyMs.store(0);
  }
};

MultiviewSrtOutput::MultiviewSrtOutput(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory)
    : hub_(std::make_shared<MultiviewEncodeHub>(std::move(tap), std::move(factory))),
      tap_(hub_->tap()),
      impl_(std::make_unique<Impl>(hub_)) {}

MultiviewSrtOutput::MultiviewSrtOutput(std::shared_ptr<MultiviewEncodeHub> hub)
    : hub_(hub ? std::move(hub) : std::make_shared<MultiviewEncodeHub>(nullptr)),
      tap_(hub_->tap()),
      impl_(std::make_unique<Impl>(hub_)) {}

MultiviewSrtOutput::~MultiviewSrtOutput() = default;

MultiviewOutputValidation MultiviewSrtOutput::configure(const MultiviewOutputRequest& request) {
  auto validation = validateMultiviewOutputRequest(request);
  if (!validation.ok) {
    ::corevideo::core::nativeLogf("[multiview-output] refused reason=%s: %s\n", validation.reason.c_str(),
                                  validation.message.c_str());
    return validation;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->controlMutex);
    impl_->desired = request;
    ++impl_->desiredRevision;
  }
  impl_->controlCv.notify_all();
  return validation;
}

MultiviewOutputStatus MultiviewSrtOutput::status() const {
  std::lock_guard<std::mutex> lock(impl_->statusMutex);
  return impl_->published;
}

}  // namespace corevideo::modules
