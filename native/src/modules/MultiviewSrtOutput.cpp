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
#include "modules/MediaFoundationGpuVideoEncoder.h"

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
  explicit Impl(std::shared_ptr<MultiviewEncodeTap> tapIn, EncoderFactory factoryIn)
      : tap(std::move(tapIn)), factory(std::move(factoryIn)) {
    if (!factory) factory = [] { return createMediaFoundationGpuVideoEncoder(); };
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
  std::shared_ptr<MultiviewEncodeTap> tap;
  EncoderFactory factory;

  std::mutex controlMutex;
  std::condition_variable controlCv;
  MultiviewOutputRequest desired;
  uint64_t desiredRevision = 0;
  bool exiting = false;

  mutable std::mutex statusMutex;
  MultiviewOutputStatus published;

  std::thread worker;

  // ---- pipeline (worker thread owns; the encoder sink and writer touch only
  // the queue and the counters) --------------------------------------------
  std::unique_ptr<GpuVideoEncoder> encoder;
  MultiviewOutputRequest active;
  uint64_t activeGeneration = 0;
  bool running = false;

  struct Chunk {
    std::vector<uint8_t> bytes;
    bool keyframe = false;
  };
  std::mutex queueMutex;
  std::condition_variable queueCv;
  std::deque<Chunk> queue;
  size_t queuedBytes = 0;
  bool waitingForKeyframe = false;
  bool writerStop = false;
  std::atomic<bool> writerFailed{false};
  std::atomic<bool> writerExited{true};
  std::thread writer;

  std::atomic<uint64_t> framesEncoded{0};
  std::atomic<uint64_t> bytesEncoded{0};
  std::atomic<uint64_t> bytesWritten{0};
  std::atomic<uint64_t> muxDropped{0};
  std::atomic<int64_t> lastChunkSteadyMs{0};
  std::mutex latencyMutex;
  std::vector<double> latencySamplesMs;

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
                           [&] { return exiting || desiredRevision != appliedRevision; });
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

    // 1. Ask the compositor for the encoder export and wait, bounded, for it.
    tap->passes.store(0);
    tap->submitted.store(0);
    tap->submitRefused.store(0);
    tap->unreadReplaced.store(0);
    tap->fps.store(request.fps, std::memory_order_relaxed);
    tap->enabled.store(true, std::memory_order_release);
    MultiviewEncodeTap::Publication publication;
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < deadline) {
      publication = tap->publication();
      if (!publication.sharedHandleHex.empty() && publication.width > 0) break;
      if (revisionChanged(revision)) { tap->enabled.store(false); return; }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (publication.sharedHandleHex.empty()) {
      tap->enabled.store(false);
      failLoud("no-multiview-picture",
               "The multiview is not being rendered (no Show Inputs or multiview layout), or its encoder "
               "export could not be created within 3 s. Nothing was sent.");
      return;
    }
    activeGeneration = publication.generation;

    // 2. Hardware session accounting, before taking one. The probe ceiling is
    // read only after the encoder start: a lookup miss kicks a background probe,
    // and a probe running now would contend for the very session being taken.
    const auto readProbe = [&] {
      return EncoderCapacityCache::instance().lookup(EncoderProbeKey{"h264", request.width, request.height, request.fps});
    };
    const unsigned liveBefore = EncoderCapacityCache::instance().liveEncoderCount();
    const bool recording = EncoderCapacityCache::instance().recordingActive();
    setStatus([&](MultiviewOutputStatus& s) {
      s.sourceWidth = publication.width;
      s.sourceHeight = publication.height;
      s.liveGpuEncoders = liveBefore;
      s.recordingActive = recording;
    });

    // 3. The muxer first, so an encoder start never feeds a queue nobody drains.
    std::string spawnError;
    if (!spawnMuxer(request, spawnError)) {
      failLoud("muxer-start-failed", spawnError);
      return;
    }
    startWriter();

    // 4. The hardware encoder. A refused start is reported with the session
    // picture, because on a show machine the usual cause is that Program
    // recording, the ISOs and any streams already hold every NVENC session.
    encoder = factory();
    if (!encoder) {
      failLoud("no-hardware-encoder", "This build has no GPU video encoder; the multiview output needs one.");
      return;
    }
    GpuVideoEncoderConfig config;
    config.width = request.width;
    config.height = request.height;
    config.fps = request.fps;
    config.bitrateKbps = request.bitrateKbps;
    config.keyframeIntervalSeconds = 1.0;
    config.rateControl = "cbr";
    config.h264Profile = "high";
    config.codec = "h264";
    config.lowLatency = true;
    config.sourceWidth = publication.width;
    config.sourceHeight = publication.height;
    if (!encoder->start(config, [this](const GpuEncodedChunk& chunk) { onChunk(chunk); })) {
      const auto detail = encoder->lastFailure();
      encoder.reset();
      const auto probe = readProbe();
      setStatus([&](MultiviewOutputStatus& s) {
        s.probeSessionCeiling = probe.probed ? probe.hardwareSessionCeiling : -1;
        s.probeStatus = encoderProbeStatusId(probe.status);
      });
      const unsigned liveNow = EncoderCapacityCache::instance().liveEncoderCount();
      std::string sentence = "The hardware H.264 encoder refused the multiview output (" +
          (detail.empty() ? std::string("no detail") : detail) + "). GPU output encoders already running in this core: " +
          std::to_string(liveNow) + (recording ? ", plus a live recording (Program + ISO encoders)" : "") +
          (probe.probed ? ", probed session ceiling " + std::to_string(probe.hardwareSessionCeiling) : ", session ceiling not probed") +
          ". Free a session (stop an ISO or a stream) and try again.";
      failLoud("no-free-encoder-session", sentence);
      return;
    }
    GpuVideoEncoderFrame frame;
    frame.sharedHandleHex = publication.sharedHandleHex;
    frame.width = publication.width;
    frame.height = publication.height;
    frame.publishedFrameNumber = publication.publishedFrameNumber;
    if (!encoder->submit(frame)) {
      failLoud("encoder-unhealthy", "The hardware encoder stopped before its first picture.");
      return;
    }
    running = true;
    const auto probe = readProbe();
    setStatus([&](MultiviewOutputStatus& s) {
      s.probeSessionCeiling = probe.probed ? probe.hardwareSessionCeiling : -1;
      s.probeStatus = encoderProbeStatusId(probe.status);
      s.liveGpuEncoders = EncoderCapacityCache::instance().liveEncoderCount();
      s.muxerLog = muxerLog;
#if defined(_WIN32)
      s.muxerProcessId = muxerPid;
#endif
    });
    ::corevideo::core::nativeLogf(
        "[multiview-output] encoder started source=%dx%d -> %dx%d@%d gpuEncodersLive=%u recording=%d probeCeiling=%d\n",
        publication.width, publication.height, request.width, request.height, request.fps,
        EncoderCapacityCache::instance().liveEncoderCount(), recording ? 1 : 0,
        probe.probed ? probe.hardwareSessionCeiling : -1);
  }

  // Encoder thread. Copies the access unit into the bounded queue; never blocks
  // on FFmpeg.
  void onChunk(const GpuEncodedChunk& chunk) {
    const auto nowNs = MultiviewEncodeTap::steadyNowNs();
    framesEncoded.fetch_add(1, std::memory_order_relaxed);
    bytesEncoded.fetch_add(chunk.size, std::memory_order_relaxed);
    lastChunkSteadyMs.store(nowNs / 1'000'000, std::memory_order_relaxed);
    if (chunk.timingValid) {
      // The encoder stamps sequence / fps; round back to the sequence the
      // compositor submitted.
      const int64_t sequence = static_cast<int64_t>(
          std::llround(static_cast<double>(chunk.pts100ns) * active.fps / 10'000'000.0));
      int64_t submittedNs = 0;
      if (tap->submitTime(sequence, submittedNs) && nowNs >= submittedNs) {
        std::lock_guard<std::mutex> lock(latencyMutex);
        if (latencySamplesMs.size() < 4096) latencySamplesMs.push_back(static_cast<double>(nowNs - submittedNs) / 1e6);
      }
    }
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
        if (encoder) (void)encoder->requestKeyframe();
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
      queue.clear();
      queuedBytes = 0;
      waitingForKeyframe = false;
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
    if (encoder && !encoder->healthy()) {
      failLoud("encoder-unhealthy", "The hardware encoder stopped (device loss or encode failure).");
      return;
    }
    const auto publication = tap->publication();
    if (publication.generation != activeGeneration) {
      // The compositor replaced its encoder export (the multiview canvas size
      // changed). Restart on the new texture rather than encode a stale one.
      ::corevideo::core::nativeLogf("[multiview-output] multiview export replaced (generation %llu -> %llu); restarting\n",
                                    static_cast<unsigned long long>(activeGeneration),
                                    static_cast<unsigned long long>(publication.generation));
      const auto request = active;
      uint64_t revision = 0;
      {
        std::lock_guard<std::mutex> lock(controlMutex);
        revision = desiredRevision;
      }
      stopPipeline();
      startPipeline(request, revision);
    }
  }

  void publishStats(double seconds, uint64_t framesDelta, uint64_t bytesDelta) {
    std::vector<double> samples;
    {
      std::lock_guard<std::mutex> lock(latencyMutex);
      samples.swap(latencySamplesMs);
    }
    double avg = 0, p95 = 0, max = 0;
    if (!samples.empty()) {
      std::sort(samples.begin(), samples.end());
      for (double v : samples) avg += v;
      avg /= static_cast<double>(samples.size());
      p95 = samples[std::min(samples.size() - 1, static_cast<size_t>(samples.size() * 0.95))];
      max = samples.back();
    }
    const auto rate = multiviewRate(framesDelta, bytesDelta, seconds);
    const auto lastChunk = lastChunkSteadyMs.load();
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
      s.encodeMsAvg = avg;
      s.encodeMsP95 = p95;
      s.encodeMsMax = max;
      s.framesEncoded = framesEncoded.load();
      s.bytesSent = bytesWritten.load();
      s.passes = tap->passes.load();
      s.submitted = tap->submitted.load();
      s.submitRefused = tap->submitRefused.load();
      s.unreadReplaced = tap->unreadReplaced.load();
      s.muxDropped = muxDropped.load();
      s.liveGpuEncoders = EncoderCapacityCache::instance().liveEncoderCount();
      s.recordingActive = EncoderCapacityCache::instance().recordingActive();
    });
    if (becameLive) ::corevideo::core::nativeLogf("[multiview-output] live: first access unit sent\n");
    if (becameStalled)
      ::corevideo::core::nativeLogf("[multiview-output] STALLED: no access unit for 2 s (multiview not rendering?)\n");
  }

  void stopPipeline() {
    tap->enabled.store(false, std::memory_order_release);
    if (encoder) {
      encoder->stop();
      encoder.reset();
    }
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
    {
      std::lock_guard<std::mutex> lock(latencyMutex);
      latencySamplesMs.clear();
    }
  }
};

MultiviewSrtOutput::MultiviewSrtOutput(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory)
    : tap_(tap ? std::move(tap) : std::make_shared<MultiviewEncodeTap>()),
      impl_(std::make_unique<Impl>(tap_, std::move(factory))) {}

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
