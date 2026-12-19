#include "modules/MultiviewSrtOutput.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#include "core/BoundedAsyncLog.h"
#include "modules/AnnexBAudPlacement.h"
#include "modules/EncoderCapacityProbe.h"
#include "modules/MediaFoundationGpuVideoEncoder.h"
#include "modules/OutputFfmpegProcess.h"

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

std::filesystem::path logDirectoryOr(const std::string& configured) {
  if (!configured.empty()) return configured;
  std::error_code ec;
  auto temp = std::filesystem::temp_directory_path(ec);
  return ec ? std::filesystem::path(".") : temp;
}

// Deletes muxer logs past their age or count (selectStaleMuxerLogs). Best effort.
void cleanupMuxerLogs(const std::filesystem::path& directory) {
  std::error_code ec;
  std::vector<MuxerLogFile> logs;
  const auto now = std::filesystem::file_time_type::clock::now();
  for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
    const auto name = it->path().filename().string();
    if (name.rfind(kMuxerLogPrefix, 0) != 0 || it->path().extension() != ".log") continue;
    std::error_code timeError;
    const auto written = it->last_write_time(timeError);
    if (timeError) continue;
    logs.push_back({name, std::chrono::duration_cast<std::chrono::seconds>(now - written).count()});
  }
  for (const auto& stale : selectStaleMuxerLogs(std::move(logs))) {
    std::error_code removeError;
    std::filesystem::remove(directory / stale, removeError);
  }
}

#if defined(_WIN32)
// One end of a named pipe for the muxer's stdin or stderr. Our end is
// OVERLAPPED and never inheritable, so every read or write on it can be
// abandoned when the pipeline stops: a child (or a grandchild that inherited
// the child's end) that never reads or never exits can no longer wedge the
// writer and, with it, stopPipeline and ~MediaCore (review of #1473). The
// child's end is inheritable only until the spawn, and the spawn names it in
// PROC_THREAD_ATTRIBUTE_HANDLE_LIST, so no other handle leaks into FFmpeg.
struct ChildPipe {
  HANDLE ours = nullptr;
  HANDLE child = nullptr;
  HANDLE ioEvent = nullptr;

  bool create(bool childReads, std::string& error) {
    static std::atomic<unsigned> counter{0};
    wchar_t name[128];
    swprintf(name, 128, L"\\\\.\\pipe\\corevideo-multiview-%lu-%u", GetCurrentProcessId(), counter.fetch_add(1));
    ours = CreateNamedPipeW(name,
        (childReads ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1u << 20, 1u << 20, 0, nullptr);
    if (ours == INVALID_HANDLE_VALUE) {
      ours = nullptr;
      error = "Could not create the muxer pipe (win32 " + std::to_string(GetLastError()) + ").";
      return false;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    child = CreateFileW(name, childReads ? GENERIC_READ : GENERIC_WRITE, 0, &inherit, OPEN_EXISTING, 0, nullptr);
    if (child == INVALID_HANDLE_VALUE) {
      child = nullptr;
      error = "Could not open the muxer pipe (win32 " + std::to_string(GetLastError()) + ").";
      close();
      return false;
    }
    ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
      error = "Could not create the muxer pipe event.";
      close();
      return false;
    }
    return true;
  }
  void closeChild() {
    if (child) CloseHandle(child);
    child = nullptr;
  }
  void close() {
    closeChild();
    if (ours) CloseHandle(ours);
    if (ioEvent) CloseHandle(ioEvent);
    ours = ioEvent = nullptr;
  }
};

// One overlapped read or write that gives up the moment `stop` is signalled.
// False on stop, on a broken pipe, or on any other failure.
bool pipeIo(ChildPipe& pipe, bool write, void* buffer, DWORD size, DWORD& done, HANDLE stop) {
  done = 0;
  OVERLAPPED overlapped{};
  overlapped.hEvent = pipe.ioEvent;
  ResetEvent(pipe.ioEvent);
  const BOOL issued = write ? WriteFile(pipe.ours, buffer, size, nullptr, &overlapped)
                            : ReadFile(pipe.ours, buffer, size, nullptr, &overlapped);
  if (!issued && GetLastError() != ERROR_IO_PENDING) return false;
  HANDLE waits[2] = {pipe.ioEvent, stop};
  if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
    CancelIoEx(pipe.ours, &overlapped);
    GetOverlappedResult(pipe.ours, &overlapped, &done, TRUE);
    return false;
  }
  return GetOverlappedResult(pipe.ours, &overlapped, &done, FALSE) && done > 0;
}
#endif

}  // namespace

struct MultiviewSrtOutput::Impl {
  Impl(std::shared_ptr<MultiviewEncodeTap> tapIn, EncoderFactory factoryIn, MultiviewSrtOutputOptions optionsIn)
      : tap(std::move(tapIn)), factory(std::move(factoryIn)), options(std::move(optionsIn)) {
    if (!factory) factory = [] { return createMediaFoundationGpuVideoEncoder(); };
#if defined(_WIN32)
    stopIo = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    stopRead = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#endif
    worker = std::thread([this] { run(); });
  }

  ~Impl() {
    {
      std::lock_guard<std::mutex> lock(controlMutex);
      exiting = true;
    }
    controlCv.notify_all();
    if (worker.joinable()) worker.join();
#if defined(_WIN32)
    if (stopIo) CloseHandle(stopIo);
    if (stopRead) CloseHandle(stopRead);
#endif
  }

  // ---- shared state --------------------------------------------------------
  std::shared_ptr<MultiviewEncodeTap> tap;
  EncoderFactory factory;
  MultiviewSrtOutputOptions options;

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
  std::thread writer;
  std::thread stderrReader;

  std::atomic<uint64_t> framesEncoded{0};
  std::atomic<uint64_t> bytesEncoded{0};
  std::atomic<uint64_t> bytesWritten{0};
  std::atomic<uint64_t> muxDropped{0};
  std::atomic<int64_t> lastChunkSteadyMs{0};
  std::mutex latencyMutex;
  std::vector<double> latencySamplesMs;

#if defined(_WIN32)
  HANDLE stopIo = nullptr;    // manual reset; abandons the writer's pipe I/O
  HANDLE stopRead = nullptr;  // manual reset; abandons the stderr reader, set last
  std::atomic<bool> stderrDone{true};
  HANDLE muxerProcess = nullptr;
  DWORD muxerPid = 0;
  ChildPipe stdinPipe;
  ChildPipe stderrPipe;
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
      s.waitingFor.clear();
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
          setStatus([&](MultiviewOutputStatus& s) { s = MultiviewOutputStatus{}; });
          ::corevideo::core::nativeLogf("[multiview-output] disabled\n");
        }
        lastStats = Clock::now();
        lastFrames = framesEncoded.load();
        lastBytes = bytesEncoded.load();
        continue;
      }
      if (!running) continue;
      supervise(appliedRevision);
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

  // Waits for the compositor's encoder export, bounded by the request or, for
  // the startup path, indefinitely with a log line every 10 s. False when the
  // wait ended without a picture (and the reason has been reported).
  bool awaitPicture(const MultiviewOutputRequest& request, uint64_t revision,
                    MultiviewEncodeTap::Publication& publication) {
    const bool forever = request.pictureWaitMs == kMultiviewWaitForever;
    const auto started = Clock::now();
    const auto deadline = started + std::chrono::milliseconds(forever ? 0 : request.pictureWaitMs);
    auto nextLog = started + std::chrono::seconds(10);
    setStatus([](MultiviewOutputStatus& s) { s.waitingFor = "multiview-picture"; });
    for (;;) {
      publication = tap->publication();
      if (!publication.sharedHandleHex.empty() && publication.width > 0) break;
      if (tap->exportFailed.load(std::memory_order_acquire)) {
        failLoud("multiview-export-failed",
                 "The compositor could not create the multiview encoder export (5 attempts with back-off). Nothing was sent.");
        return false;
      }
      if (revisionChanged(revision)) {
        tap->enabled.store(false);
        return false;
      }
      const auto now = Clock::now();
      if (!forever && now >= deadline) {
        failLoud("no-multiview-picture",
                 "The multiview is not being rendered (no Show Inputs or multiview layout), or its encoder export "
                 "could not be created within " + std::to_string(request.pictureWaitMs) + " ms. Nothing was sent.");
        return false;
      }
      if (forever && now >= nextLog) {
        ::corevideo::core::nativeLogf(
            "[multiview-output] still waiting for the first multiview picture after %lld s (no Show Inputs yet?)\n",
            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - started).count()));
        nextLog = now + std::chrono::seconds(10);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    setStatus([](MultiviewOutputStatus& s) { s.waitingFor.clear(); });
    return true;
  }

  void startPipeline(const MultiviewOutputRequest& request, uint64_t revision) {
    // A newer request is already waiting: the run loop applies it instead.
    if (revisionChanged(revision)) return;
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

    // 1. Ask the compositor for the encoder export and wait for it.
    tap->beginSession();
    tap->fps.store(request.fps, std::memory_order_relaxed);
    tap->enabled.store(true, std::memory_order_release);
    MultiviewEncodeTap::Publication publication;
    if (!awaitPicture(request, revision, publication)) return;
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
    // FFmpeg's parser would otherwise hold each picture a frame (AnnexBAudPlacement.h).
    copy.bytes = moveLeadingAudToEnd(chunk.data, chunk.size, AnnexBCodec::H264);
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
    writer = std::thread([this] { writeLoop(); });
  }

  void writeLoop() {
    for (;;) {
      Chunk chunk;
      {
        std::unique_lock<std::mutex> lock(queueMutex);
        queueCv.wait(lock, [&] { return writerStop || !queue.empty(); });
        if (writerStop) return;
        chunk = std::move(queue.front());
        queue.pop_front();
        queuedBytes -= chunk.bytes.size();
      }
#if defined(_WIN32)
      size_t offset = 0;
      while (offset < chunk.bytes.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(chunk.bytes.size() - offset, 1u << 20));
        if (!pipeIo(stdinPipe, true, chunk.bytes.data() + offset, want, wrote, stopIo)) {
          if (WaitForSingleObject(stopIo, 0) != WAIT_OBJECT_0) writerFailed.store(true);
          return;
        }
        offset += wrote;
      }
      bytesWritten.fetch_add(chunk.bytes.size(), std::memory_order_relaxed);
#endif
    }
  }

#if defined(_WIN32)
  // FFmpeg's stderr, one redacted line at a time, into the log file.
  void readStderr(std::string logPath, std::vector<std::string> secrets) {
    std::ofstream log(logPath, std::ios::binary | std::ios::trunc);
    std::string pending;
    char buffer[4096];
    for (;;) {
      DWORD got = 0;
      if (!pipeIo(stderrPipe, false, buffer, sizeof(buffer), got, stopRead)) break;
      pending.append(buffer, got);
      for (size_t newline = pending.find('\n'); newline != std::string::npos; newline = pending.find('\n')) {
        if (log) log << redactMuxerLogLine(pending.substr(0, newline + 1), secrets);
        pending.erase(0, newline + 1);
      }
      if (pending.size() > 8192) {  // a line that never ends is still redacted and written
        if (log) log << redactMuxerLogLine(pending, secrets) << '\n';
        pending.clear();
      }
      if (log) log.flush();
    }
    if (!pending.empty() && log) log << redactMuxerLogLine(pending, secrets) << '\n';
  }
#endif

  bool spawnMuxer(const MultiviewOutputRequest& request, std::string& error) {
#if defined(_WIN32)
    std::vector<std::string> argv;
    if (options.muxerCommand) {
      argv = options.muxerCommand(request.url, request.fps);
    } else {
      const auto ffmpeg = resolveOutputFfmpegExecutable({});
      if (ffmpeg.empty()) {
        error = "ffmpeg.exe was not found (COREVIDEO_FFMPEG_BIN_DIR, beside the core, or PATH); it muxes the SRT stream.";
        return false;
      }
      argv = buildMultiviewSrtMuxArgv(ffmpeg, request.url, request.fps);
    }
    if (argv.empty()) {
      error = "No muxer command.";
      return false;
    }
    const auto logDirectory = logDirectoryOr(options.logDirectory);
    cleanupMuxerLogs(logDirectory);
    muxerLog = (logDirectory / (std::string(kMuxerLogPrefix) + std::to_string(GetCurrentProcessId()) + "-" +
                                std::to_string(steadyMs()) + ".log")).string();
    ResetEvent(stopIo);
    ResetEvent(stopRead);
    if (!stdinPipe.create(true, error)) return false;
    if (!stderrPipe.create(false, error)) {
      stdinPipe.close();
      return false;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE nul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul == INVALID_HANDLE_VALUE) {
      error = "Could not open NUL for the muxer.";
      stdinPipe.close();
      stderrPipe.close();
      return false;
    }
    // Only these three handles are inherited, whatever else this process holds.
    HANDLE inherited[] = {stdinPipe.child, nul, stderrPipe.child};
    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    std::vector<char> attributeBuffer(attributeBytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeBuffer.data());
    const bool listReady = InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes) &&
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                                  nullptr, nullptr);
    STARTUPINFOEXA startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = stdinPipe.child;
    startup.StartupInfo.hStdOutput = nul;
    startup.StartupInfo.hStdError = stderrPipe.child;
    startup.lpAttributeList = listReady ? attributes : nullptr;
    auto commandLine = quoteMultiviewArgv(argv);
    std::vector<char> mutableLine(commandLine.begin(), commandLine.end());
    mutableLine.push_back('\0');
    PROCESS_INFORMATION info{};
    const BOOL started = listReady && CreateProcessA(argv[0].c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info);
    const DWORD spawnError = started ? 0 : GetLastError();
    if (listReady) DeleteProcThreadAttributeList(attributes);
    CloseHandle(nul);
    stdinPipe.closeChild();
    stderrPipe.closeChild();
    if (!started) {
      stdinPipe.close();
      stderrPipe.close();
      error = "FFmpeg did not start (win32 " + std::to_string(spawnError) + ").";
      return false;
    }
    adoptOutputFfmpegChild(info.hProcess, "multiview-srt");
    CloseHandle(info.hThread);
    muxerProcess = info.hProcess;
    muxerPid = info.dwProcessId;
    stderrDone.store(false);
    stderrReader = std::thread([this, log = muxerLog, secrets = multiviewOutputSecrets(request.url)] {
      readStderr(log, secrets);
      stderrDone.store(true);
    });
    ::corevideo::core::nativeLogf("[multiview-output] muxer pid=%lu exe=%s log=%s\n",
                                  static_cast<unsigned long>(muxerPid), argv[0].c_str(), muxerLog.c_str());
    return true;
#else
    (void)request;
    error = "The multiview output spike is Windows-only (Media Foundation encoder + FFmpeg muxer).";
    return false;
#endif
  }

  // Worker thread, about four times a second while running.
  void supervise(uint64_t appliedRevision) {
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
      failLoud("encoder-unhealthy", "The hardware encoder stopped (device loss, encode failure, or a shared "
                                    "texture of the wrong size).");
      return;
    }
    if (tap->exportFailed.load(std::memory_order_acquire)) {
      failLoud("multiview-export-failed", "The compositor could not recreate the multiview encoder export.");
      return;
    }
    const auto publication = tap->publication();
    if (publication.generation != activeGeneration) {
      // The compositor replaced its encoder export (the multiview canvas size
      // changed). Restart on the new texture rather than encode a stale one,
      // under the revision this pipeline was started for: a newer request
      // (including enabled=false) makes startPipeline step aside for it.
      ::corevideo::core::nativeLogf("[multiview-output] multiview export replaced (generation %llu -> %llu); restarting\n",
                                    static_cast<unsigned long long>(activeGeneration),
                                    static_cast<unsigned long long>(publication.generation));
      const auto request = active;
      stopPipeline();
      startPipeline(request, appliedRevision);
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

  // Bounded: every wait below ends by itself. The writer and the stderr reader
  // use overlapped I/O that the stop event abandons, so neither a muxer that
  // never reads nor a grandchild holding its pipe can wedge the joins.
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
    if (stopIo) SetEvent(stopIo);
#endif
    if (writer.joinable()) writer.join();
#if defined(_WIN32)
    if (muxerProcess) {
      // Closing stdin lets FFmpeg flush and exit; it gets a second, then is ended.
      stdinPipe.close();
      if (WaitForSingleObject(muxerProcess, 1000) != WAIT_OBJECT_0) TerminateProcess(muxerProcess, 1);
      WaitForSingleObject(muxerProcess, 1000);
    }
    // FFmpeg has exited: let the reader drain its last lines (the reason it
    // stopped) until the pipe breaks. Bounded: a grandchild could still hold
    // the pipe, so after a second the read is abandoned.
    if (stderrReader.joinable()) {
      const auto drainDeadline = Clock::now() + std::chrono::milliseconds(1000);
      while (!stderrDone.load() && Clock::now() < drainDeadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if (stopRead) SetEvent(stopRead);
      stderrReader.join();
    }
    stdinPipe.close();
    stderrPipe.close();
    if (muxerProcess) {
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

MultiviewSrtOutput::MultiviewSrtOutput(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory,
                                       MultiviewSrtOutputOptions options)
    : tap_(tap ? std::move(tap) : std::make_shared<MultiviewEncodeTap>()),
      impl_(std::make_unique<Impl>(tap_, std::move(factory), std::move(options))) {}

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
