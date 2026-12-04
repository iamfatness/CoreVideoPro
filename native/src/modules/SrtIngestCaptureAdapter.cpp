#include "core/FrameAllocation.h"
#include "modules/Interfaces.h"
#include "modules/CpuVideoArrival.h"
#include "modules/SrtFfmpegArgs.h"
#include "modules/SrtIngestHealthPolicy.h"
#include "modules/RtmpIngestPolicy.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// windows.h defines min/max macros that break std::min/std::max below.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "modules/HelperSignature.h"
#include "modules/PosixExecutableLocator.h"
#endif

namespace corevideo::modules {
namespace {

// NETWORK INGEST — contribution feeds arriving over SRT or RTMP.
//
// WHAT THIS REPLACED: the previous implementation opened a libsrt socket and
// then THREW THE PACKETS AWAY — `pumpSource` read into a 1316-byte buffer and
// only incremented counters, with a comment claiming "decode is handled by the
// decoder stage". No decoder stage existed, and pollVideoFrames emitted frames
// carrying width/height and NO PIXELS. Even with libsrt linked and the build
// flags on, an SRT source would have shown nothing.
//
// WHY FFMPEG: receiving SRT is the easy half — the hard half is demuxing MPEG-TS
// and decoding H.264/HEVC, which is a whole media stack. FFmpeg does all of it,
// the staged binary is built with libsrt, and SRT DELIVERY already goes out the
// same way, so ingest and egress share one dependency and one mental model. One
// FFmpeg per source decodes into raw BGRA on stdout; this adapter reads fixed
// size frames and publishes them as ordinary capture pixels. RTMP uses the same
// worker in listener mode, with a separate device instance and source map.
//
// DECODE ACCEPTS H.264 AND HEVC deliberately, even though this product does not
// ENCODE HEVC (see EncoderPolicy.h). Field encoders commonly send HEVC, and
// refusing to decode it would reject real contribution feeds; decode exposure is
// a far lighter question than distribution.

constexpr int kBytesPerPixel = 4;  // BGRA

int64_t monotonicMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

#ifdef _WIN32
// NO ORPHANS. A decoder spawned by the core must not outlive it: if the core is
// killed rather than shut down cleanly, its destructors never run and every
// FFmpeg child is left holding a bound ingest port forever (observed exactly that
// while building this). A job object with KILL_ON_JOB_CLOSE makes the OS do the
// cleanup unconditionally — the same "no orphan hosts" rule the browser-source
// host already follows.
HANDLE ingestJobObject() {
  static HANDLE job = [] {
    HANDLE created = ::CreateJobObjectW(nullptr, nullptr);
    if (created != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      ::SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    return created;
  }();
  return job;
}
#endif

std::string resolveFfmpegExecutable() {
#if !defined(_WIN32)
  // The SAME order as the senders (PosixExecutableLocator.h, resolveFfmpeg):
  // COREVIDEO_FFMPEG_BIN_DIR, this adapter's old COREVIDEO_FFMPEG_DIR as an
  // alias, then the bundled copy beside the core, then PATH and Homebrew.
  auto found = posix_exec::resolveFfmpeg(posix_exec::FfmpegSearch{});
  // Not found: a developer build relies on PATH, as before; a shipped core runs nothing
  // (ShippedBuildPolicy.h) and the reader reports ffmpeg-missing.
  if (found.empty() && !shipped::kShippedBuild) return std::string("ffmpeg");
  return found;
#else
  constexpr const char* kExeName = "ffmpeg.exe";
  // Explicit override first, then the location the app stages beside itself.
  if (const char* dir = std::getenv("COREVIDEO_FFMPEG_DIR"); dir && dir[0] != '\0') {
    std::filesystem::path candidate = std::filesystem::path(dir) / kExeName;
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return candidate.string();
    }
  }
  for (const char* root : {"C:\\ffmpeg\\bin"}) {
    std::filesystem::path candidate = std::filesystem::path(root) / kExeName;
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return candidate.string();
    }
  }
  return kExeName;  // rely on PATH
#endif
}

struct NetworkIngestSourceConfig {
  std::string id;
  std::string deviceId;
  std::string name;
  std::string mode = "listener";
  std::string host = "0.0.0.0";
  int port = 10000;
  int latencyMs = 120;
  std::string streamId;
  std::string passphrase;
  std::string url;  // RTMP listener only
};

// One decoder process per source. Held by shared_ptr so the reader thread keeps
// it alive even if the source is reconfigured out of the map mid-read.
struct ReaderChannel {
  NetworkIngestSourceConfig config;
  bool rtmpListen = false;
  int width = 1920;
  int height = 1080;
  int frameRate = 60;

  std::atomic_bool running{true};
  std::mutex mutex;                                       // guards the fields below
  std::shared_ptr<const std::vector<uint8_t>> latest;     // tightly packed BGRA
  std::shared_ptr<CpuSourcePreparation> preparation;
  VideoFrame preparedFrame; // reader publishes; capture tick copies metadata
  std::string connectionState = "connecting";
  std::string warning;
  int64_t framesReceived = 0;
  int64_t lastFrameAtMs = 0;
  int64_t decoderFailures = 0;
  int64_t codecDecodeErrors = 0;
  int64_t packetDecodeErrors = 0;
  int64_t droppedFrames = 0;
  // Embedded contribution audio, drained by pollAudioFrames each tick. Interleaved
  // 48k stereo float, guarded by `mutex` above.
  std::vector<float> audioPending;
  int64_t audioSamplesReceived = 0;

#ifdef _WIN32
  std::atomic<HANDLE> process{nullptr};
  std::atomic<HANDLE> readPipe{nullptr};
  std::atomic<HANDLE> audioPipe{nullptr};
  std::atomic<HANDLE> errorPipe{nullptr};
#else
  std::atomic<int> pid{-1};
  std::atomic<int> readFd{-1};
  std::atomic<int> audioFd{-1};
  std::atomic<int> errorFd{-1};
  std::string audioFifoPath;
#endif
  // DESCRIPTOR OWNERSHIP (production-realtime rule 2: one owner per mutable
  // execution resource, with an explicit retirement generation).
  //
  // A descriptor NUMBER is a reusable resource. `close(4)` hands fd 4 back to the
  // process, and the very next `open`/`pipe`/`socket`/`accept` on ANY thread can
  // be handed fd 4 — at which point a reader still calling `::read(4, ...)` starts
  // eating an unrelated descriptor's bytes and feeding them into `appendAudio` as
  // if they were 48 kHz stereo float PCM, while stealing them from that
  // descriptor's rightful owner. EBADF and a clean loop exit is the LUCKY outcome,
  // not the guaranteed one. Windows HANDLEs are recycled the same way.
  //
  // So: the thread that READS a pipe is the ONLY thread that CLOSES it, and it
  // closes it after its read loop has exited.
  //   * video pipe (readFd / readPipe)   -> owned by `thread`      (readerLoop)
  //   * audio pipe (audioFd / audioPipe) -> owned by `audioThread` (audioLoop)
  //   * stderr pipe (errorFd / errorPipe) -> owned by `errorThread` (errorLoop)
  //   * decoder process handle           -> owned by whichever thread wins the
  //                                         atomic exchange in killProcess
  // Anything else that needs a reader to stop either kills the decoder (whose
  // death is EOF on both pipes) or cancels the pending I/O (Windows). Neither
  // invalidates the descriptor under the reader.
  std::mutex ioMutex;  // serialises retirement against cancellation
  std::atomic_bool audioLoopExited{true};
  std::atomic_bool errorLoopExited{true};
  std::atomic_bool readerLoopExited{true};

  std::thread thread;
  std::thread audioThread;
  std::thread errorThread;

  void setStatus(const std::string& state, const std::string& note) {
    std::lock_guard lock(mutex);
    connectionState = state;
    warning = note;
  }
};

// RETIREMENT. Called ONLY by the descriptor's owning thread, and only after its
// read loop has exited. The lock is held for the close alone — never across a
// read — so it costs nothing on the streaming path; its entire job is to make
// "close" and "cancel" mutually exclusive, so a canceller on another thread can
// never touch a handle that has already been freed.
void retireVideoPipe(ReaderChannel& channel) {
  std::lock_guard lock(channel.ioMutex);
#ifdef _WIN32
  if (HANDLE pipe = channel.readPipe.exchange(nullptr); pipe != nullptr) {
    ::CloseHandle(pipe);
  }
#else
  if (const int fd = channel.readFd.exchange(-1); fd >= 0) {
    ::close(fd);
  }
#endif
}

void retireAudioPipe(ReaderChannel& channel) {
  std::lock_guard lock(channel.ioMutex);
#ifdef _WIN32
  if (HANDLE pipe = channel.audioPipe.exchange(nullptr); pipe != nullptr) {
    ::CloseHandle(pipe);
  }
#else
  if (const int fd = channel.audioFd.exchange(-1); fd >= 0) {
    ::close(fd);
  }
#endif
}

void retireErrorPipe(ReaderChannel& channel) {
  std::lock_guard lock(channel.ioMutex);
#ifdef _WIN32
  if (HANDLE pipe = channel.errorPipe.exchange(nullptr); pipe != nullptr) ::CloseHandle(pipe);
#else
  if (const int fd = channel.errorFd.exchange(-1); fd >= 0) ::close(fd);
#endif
}

#ifdef _WIN32
// Unblock a reader WITHOUT invalidating its handle — the Windows half of the
// ownership rule. CancelIoEx aborts another thread's pending ReadFile;
// DisconnectNamedPipe additionally frees an audio thread parked in
// ConnectNamedPipe waiting for an ffmpeg that died before it ever connected
// (killing the process does NOT unblock that, which is why these calls exist).
// Both are no-ops once the owner has retired the handle: retirement takes this
// same lock and nulls the slot before closing, so we never hand a dangling
// handle to the kernel.
void cancelVideoPipeIo(ReaderChannel& channel) {
  std::lock_guard lock(channel.ioMutex);
  if (HANDLE pipe = channel.readPipe.load(); pipe != nullptr) {
    ::CancelIoEx(pipe, nullptr);
  }
}

void cancelAudioPipeIo(ReaderChannel& channel) {
  std::lock_guard lock(channel.ioMutex);
  if (HANDLE pipe = channel.audioPipe.load(); pipe != nullptr) {
    ::CancelIoEx(pipe, nullptr);
    ::DisconnectNamedPipe(pipe);
  }
}

void cancelErrorPipeIo(ReaderChannel& channel) {
  std::lock_guard lock(channel.ioMutex);
  if (HANDLE pipe = channel.errorPipe.load(); pipe != nullptr) ::CancelIoEx(pipe, nullptr);
}
#endif

// Join a reader thread that owns a descriptor we are forbidden to close.
//
// POSIX needs no help: killProcess has already reaped the decoder, and the parent
// closed BOTH write ends immediately after fork, so the decoder was their only
// remaining holder and its death is EOF on both reads.
//
// Windows does need help, and needs it MORE THAN ONCE. A cancel that lands
// between the thread's `running` check and its blocking call cancels nothing —
// there is no pending I/O yet — so a single CancelIoEx can be lost and the thread
// parks anyway. Re-issuing on a short interval bounds the wait at one interval
// past the moment the thread actually enters the call, which is why this is a
// loop rather than a one-shot.
#ifdef _WIN32
constexpr int kIoCancelRetryMs = 25;
#endif

void joinAudioReader(ReaderChannel& channel) {
  if (!channel.audioThread.joinable()) {
    return;
  }
#ifdef _WIN32
  while (!channel.audioLoopExited.load()) {
    cancelAudioPipeIo(channel);
    std::this_thread::sleep_for(std::chrono::milliseconds(kIoCancelRetryMs));
  }
#endif
  channel.audioThread.join();
}

void joinErrorReader(ReaderChannel& channel) {
  if (!channel.errorThread.joinable()) return;
#ifdef _WIN32
  while (!channel.errorLoopExited.load()) {
    cancelErrorPipeIo(channel);
    std::this_thread::sleep_for(std::chrono::milliseconds(kIoCancelRetryMs));
  }
#endif
  channel.errorThread.join();
}

void joinVideoReader(ReaderChannel& channel) {
  if (!channel.thread.joinable()) {
    return;
  }
#ifdef _WIN32
  while (!channel.readerLoopExited.load()) {
    cancelVideoPipeIo(channel);
    std::this_thread::sleep_for(std::chrono::milliseconds(kIoCancelRetryMs));
  }
#endif
  channel.thread.join();
}

// Backoff that a stop can interrupt. Shutdown must be BOUNDED, and the reconnect
// ladder climbs to 10s — a stop landing on a sleeping reader used to wait out the
// whole rung before the thread could notice `running` had gone false.
void sleepUnlessStopped(const ReaderChannel& channel, int totalMs) {
  constexpr int kSliceMs = 50;
  for (int slept = 0; slept < totalMs && channel.running.load(); slept += kSliceMs) {
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min(kSliceMs, totalMs - slept)));
  }
}

#ifndef _WIN32
// Create a pipe whose descriptors are CLOSE-ON-EXEC.
//
// This is not hygiene, it is what makes the EOF contract above TRUE. Plain
// `pipe()` descriptors are inherited by every fork+exec in the process, so a
// second SRT channel (or any other spawn) racing between our `pipe()` and our
// child's `exec()` would end up holding a COPY of our write end. Killing OUR
// decoder would then never produce EOF and shutdown would block forever — a
// worse failure than the race being fixed here. `dup2` clears FD_CLOEXEC on the
// descriptors the child is meant to keep (see the explicit re-clear in the child,
// which covers the dup2(x, x) no-op case).
bool makeCloexecPipe(int fds[2]) {
#if (defined(__linux__) && defined(_GNU_SOURCE)) || defined(__FreeBSD__)
  // Atomic: no window at all between creating the descriptors and marking them
  // close-on-exec.
  if (::pipe2(fds, O_CLOEXEC) == 0) {
    return true;
  }
  if (errno != ENOSYS) {
    return false;
  }
#endif
  if (::pipe(fds) != 0) {
    return false;
  }
  // macOS has no pipe2: a narrower window, not a closed one.
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
}
#endif

#ifdef _WIN32
// CreateProcess does NOT use a shell, so Windows was never exposed to command
// injection here — but it parses lpCommandLine itself, so an unquoted url
// containing a quote could still inject extra FFMPEG arguments (an attacker-
// chosen output file, say). Quote every argument by the documented argv rules
// and pass lpApplicationName explicitly so the image cannot be re-targeted.
inline std::string quoteWindowsArgument(const std::string& argument) {
  if (!argument.empty() &&
      argument.find_first_of(" \t\n\v\"") == std::string::npos) {
    return argument;
  }
  std::string quoted = "\"";
  for (auto it = argument.begin();; ++it) {
    std::size_t backslashes = 0;
    while (it != argument.end() && *it == '\\') {
      ++it;
      ++backslashes;
    }
    if (it == argument.end()) {
      quoted.append(backslashes * 2, '\\');
      break;
    }
    if (*it == '"') {
      quoted.append(backslashes * 2 + 1, '\\');
      quoted.push_back('"');
    } else {
      quoted.append(backslashes, '\\');
      quoted.push_back(*it);
    }
  }
  quoted.push_back('"');
  return quoted;
}
#endif

class NetworkIngestCaptureDevice final : public ICaptureDevice {
 public:
  explicit NetworkIngestCaptureDevice(bool rtmpListen = false,
      std::shared_ptr<CpuSourcePreparation> preparation = {})
      : rtmpListen_(rtmpListen), preparation_(std::move(preparation)) {
    if (preparation_) heldRefresh_ = std::thread([this] { refreshHeldFrames(); });
  }
  ~NetworkIngestCaptureDevice() override {
    refreshRunning_.store(false); refreshWake_.notify_all();
    if (heldRefresh_.joinable()) heldRefresh_.join();
    stopAll();
  }

  std::vector<std::string> audioSourceIds() const override {
    std::lock_guard lock(mutex_);
    std::vector<std::string> ids;
    ids.reserve(channels_.size());
    for (const auto& [_, channel] : channels_) ids.push_back("capture:" + channel->config.deviceId);
    return ids;
  }

  std::vector<CaptureDeviceInfo> enumerate() const override {
    std::lock_guard lock(mutex_);
    return enumerateUnlocked();
  }

  std::vector<CaptureDeviceInfo> selectInput(const std::string& deviceId, const std::string& inputId) override {
    std::lock_guard lock(mutex_);
    if (auto found = channels_.find(deviceId); found != channels_.end() && found->second->config.id == inputId) {
      selectedInputs_[deviceId] = inputId;
    }
    return enumerateUnlocked();
  }

  std::vector<CaptureDeviceInfo> setAudioSyncOffset(const std::string& deviceId, int offsetMs) override {
    std::lock_guard lock(mutex_);
    audioSyncOffsets_[deviceId] = std::max(-500, std::min(500, offsetMs));
    return enumerateUnlocked();
  }

  std::vector<CaptureDeviceInfo> connect(const std::string& deviceId) override {
    std::shared_ptr<ReaderChannel> channel;
    {
      std::lock_guard lock(mutex_);
      if (auto found = channels_.find(deviceId); found != channels_.end()) {
        channel = found->second;
      }
    }
    if (channel) {
      startChannel(channel);
    }
    return enumerate();
  }

  std::vector<CaptureDeviceInfo> configureSrtIngestSources(
      const std::vector<SrtIngestSourceConfig>& configs) override {
    if (rtmpListen_) return enumerate();
    std::vector<NetworkIngestSourceConfig> converted;
    converted.reserve(configs.size());
    for (const auto& config : configs) {
      NetworkIngestSourceConfig source;
      source.id = config.id;
      source.deviceId = config.deviceId;
      source.name = config.name;
      source.mode = config.mode;
      source.host = config.host;
      source.port = config.port;
      source.latencyMs = config.latencyMs;
      source.streamId = config.streamId;
      source.passphrase = config.passphrase;
      converted.push_back(std::move(source));
    }
    return configureSources(converted);
  }

  std::vector<CaptureDeviceInfo> configureRtmpIngestSources(
      const std::vector<RtmpIngestSourceConfig>& configs) override {
    if (!rtmpListen_) return enumerate();
    std::vector<NetworkIngestSourceConfig> converted;
    converted.reserve(configs.size());
    for (const auto& config : configs) {
      NetworkIngestSourceConfig source;
      source.id = config.id;
      source.deviceId = config.deviceId;
      source.name = config.name;
      source.url = config.url;
      converted.push_back(std::move(source));
    }
    return configureSources(converted);
  }

 private:
  std::vector<CaptureDeviceInfo> configureSources(const std::vector<NetworkIngestSourceConfig>& configs) {
    std::map<std::string, std::shared_ptr<ReaderChannel>> next;
    std::vector<std::shared_ptr<ReaderChannel>> retired;
    {
      std::lock_guard lock(mutex_);
      for (const auto& config : configs) {
        if (config.deviceId.empty()) {
          continue;
        }
        auto prior = channels_.find(config.deviceId);
        // Reuse a running channel only when its endpoint is unchanged; anything
        // else has to be torn down and respawned against the new endpoint.
        if (prior != channels_.end() && sameEndpoint(prior->second->config, config)) {
          prior->second->config = config;
          next.emplace(config.deviceId, prior->second);
          channels_.erase(prior);
          continue;
        }
        auto channel = std::make_shared<ReaderChannel>();
        channel->config = config;
        channel->rtmpListen = rtmpListen_;
        channel->preparation = preparation_;
        next.emplace(config.deviceId, std::move(channel));
      }
      // Whatever is left in channels_ is no longer configured.
      for (auto& [_, channel] : channels_) {
        retired.push_back(channel);
      }
      channels_ = std::move(next);
    }
    for (auto& channel : retired) {
      stopChannel(channel);
    }
    return enumerate();
  }

 public:

  // The feed's embedded audio, keyed "capture:<deviceId>" — the SAME id as its
  // video — so it lands in the existing routing, metering and ISO paths with no
  // special-casing, exactly like a paired capture input.
  void captureAudioTick(int64_t timestampMs) override {
    std::vector<std::shared_ptr<ReaderChannel>> channels;
    {
      std::lock_guard lock(mutex_);
      channels.reserve(channels_.size());
      for (auto& [_, channel] : channels_) {
        channels.push_back(channel);
      }
    }

    for (auto& channel : channels) {
      std::vector<float> pcm;
      {
        std::lock_guard lock(channel->mutex);
        if (channel->audioPending.empty()) {
          continue;
        }
        pcm.swap(channel->audioPending);
      }
      // Whole stereo pairs only: a trailing half-pair would swap left and right
      // for the rest of the stream.
      const std::size_t frameCount = pcm.size() / 2;
      if (frameCount == 0) {
        continue;
      }
      pcm.resize(frameCount * 2);
      AudioFrame frame;
      frame.participantId = "capture:" + channel->config.deviceId;
      frame.sampleRate = 48000;
      frame.channels = 2;
      frame.timestampMs = timestampMs;
      frame.sampleCount = static_cast<int>(frameCount);
      frame.pcm = std::move(pcm);
      postAudio(std::move(frame));
    }
  }

  void captureVideoTick(int64_t timestampMs) override {
    std::vector<std::shared_ptr<ReaderChannel>> channels;
    {
      std::lock_guard lock(mutex_);
      channels.reserve(channels_.size());
      for (auto& [_, channel] : channels_) {
        channels.push_back(channel);
      }
    }

    std::vector<VideoFrame> frames;
    frames.reserve(channels.size());
    for (auto& channel : channels) {
      std::shared_ptr<const std::vector<uint8_t>> pixels;
      int64_t frameId = 0;
      {
        std::lock_guard lock(channel->mutex);
        if (channel->preparation) {
          if (channel->preparedFrame.hasPixels()) {
            auto frame = channel->preparedFrame; frame.timestampMs = timestampMs;
            frames.push_back(std::move(frame));
          }
          continue;
        }
        pixels = channel->latest;
        frameId = channel->framesReceived;
      }
      if (!pixels || pixels->empty()) {
        continue;  // nothing decoded yet: no frame rather than an empty one
      }
      VideoFrame frame;
      frame.participantId = "capture:" + channel->config.deviceId;
      frame.width = channel->width;
      frame.height = channel->height;
      frame.naturalWidth = channel->width;
      frame.naturalHeight = channel->height;
      frame.timestampMs = timestampMs;
      frame.pixels = std::move(pixels);
      frame.pixelWidth = channel->width;
      frame.pixelHeight = channel->height;
      frame.pixelStride = channel->width * kBytesPerPixel;
      frame.frameId = frameId;
      frames.push_back(std::move(frame));
    }
    replaceVideo(std::move(frames));
  }

 private:
  // A decoder read may block indefinitely while its valid last CPU frame is
  // held. Refresh stopped preparation on this separate metadata worker, never
  // on Program or by inventing a decoded arrival. At most 64 channel descriptors
  // per pass; larger configured sets rotate through the bounded batch.
  void refreshHeldFrames() {
    size_t cursor = 0;
    while (refreshRunning_.load()) {
      std::vector<std::shared_ptr<ReaderChannel>> channels;
      {
        std::lock_guard lock(mutex_);
        if (!channels_.empty()) {
          cursor %= channels_.size();
          auto it = channels_.begin(); std::advance(it, cursor);
          const size_t count = std::min(size_t(64), channels_.size());
          channels.reserve(count);
          for (size_t i = 0; i < count; ++i) {
            channels.push_back(it->second);
            if (++it == channels_.end()) it = channels_.begin();
          }
          cursor = (cursor + count) % channels_.size();
        }
      }
      for (const auto& channel : channels) {
        if (!refreshRunning_.load()) break;
        VideoFrame held;
        {
          std::lock_guard lock(channel->mutex);
          if (!channel->running.load()) continue;
          const auto& current = channel->preparedFrame;
          if (!current.hasPixels() || (current.preparedGpu && current.preparedGpu->demand &&
              !current.preparedGpu->demand->stopped.load())) continue;
          held = current;
        }
        // CpuVideoArrival remains decoder-thread-owned. Offer only this exact
        // immutable CPU descriptor outside both adapter/channel leaf locks.
        auto token = preparation_->offerBgra(held.participantId, held.sourceEpoch, held.frameId,
            held.captureTimestamp100ns, held.pixelWidth, held.pixelHeight, held.pixelStride, held.pixels);
        if (!token) continue;
        std::lock_guard lock(channel->mutex);
        auto& current = channel->preparedFrame;
        if (channel->running.load() && current.pixels == held.pixels &&
            current.sourceEpoch == held.sourceEpoch && current.frameId == held.frameId &&
            current.captureTimestamp100ns == held.captureTimestamp100ns && current.preparedGpu == held.preparedGpu)
          current.preparedGpu = std::move(token);
        // A fresh decode/replacement wins. Dropping a stale offer must not stop
        // its shared demand, which may also serve the newer decoder descriptor.
      }
      std::unique_lock lock(refreshMutex_);
      refreshWake_.wait_for(lock, std::chrono::milliseconds(50), [this] { return !refreshRunning_.load(); });
    }
  }

  static bool sameEndpoint(const NetworkIngestSourceConfig& a, const NetworkIngestSourceConfig& b) {
    return a.host == b.host && a.port == b.port && a.mode == b.mode &&
           a.passphrase == b.passphrase && a.streamId == b.streamId && a.latencyMs == b.latencyMs &&
           a.url == b.url;
  }

  std::vector<CaptureDeviceInfo> enumerateUnlocked() const {
    std::vector<CaptureDeviceInfo> result;
    result.reserve(channels_.size());
    for (const auto& [deviceId, channel] : channels_) {
      CaptureDeviceInfo device;
      device.id = channel->config.deviceId;
      device.name = channel->rtmpListen
          ? channel->config.name + " - " + redactedRtmpIngestUrl(channel->config.url)
          : channel->config.name + " - " + channel->config.mode + " " +
                channel->config.host + ":" + std::to_string(channel->config.port);
      device.kind = "video";
      device.vendor = channel->rtmpListen ? "rtmp" : "srt";
      device.inputIds = {channel->config.id};
      device.inputLabels = {channel->config.name};
      // The transport carries the guest's audio inline; it is decoded and emitted
      // keyed "capture:<deviceId>" by pollAudioFrames.
      device.inputHasEmbeddedAudio = {true};
      const auto selected = selectedInputs_.find(deviceId);
      device.selectedInputId = selected == selectedInputs_.end() ? channel->config.id : selected->second;
      device.width = channel->width;
      device.height = channel->height;
      device.frameRate = channel->frameRate;
      {
        std::lock_guard lock(channel->mutex);
        const auto health = projectSrtIngestHealth(channel->connectionState, channel->warning,
                                                   channel->framesReceived, channel->lastFrameAtMs,
                                                   monotonicMs(), channel->rtmpListen ? "RTMP" : "SRT");
        device.connectionState = health.connectionState;
        device.signalPresent = health.signalPresent;
        device.droppedFrames = channel->droppedFrames;
        device.warning = health.warning;
        device.decodedFrames = channel->framesReceived;
        device.decodedAudioSamples = channel->audioSamplesReceived;
        device.lastFrameAgeMs = health.lastFrameAgeMs;
        device.decoderFailures = channel->decoderFailures;
        device.codecDecodeErrors = channel->codecDecodeErrors;
        device.packetDecodeErrors = channel->packetDecodeErrors;
      }
      const auto offset = audioSyncOffsets_.find(deviceId);
      device.audioSyncOffsetMs = offset == audioSyncOffsets_.end() ? 0 : offset->second;
      result.push_back(std::move(device));
    }
    return result;
  }

  void startChannel(const std::shared_ptr<ReaderChannel>& channel) {
    if (channel->thread.joinable()) {
      return;  // already running
    }
    channel->running.store(true);
    channel->readerLoopExited.store(false);
    channel->thread = std::thread([channel] { readerLoop(channel); });
  }

  static void stopChannel(const std::shared_ptr<ReaderChannel>& channel) {
    channel->running.store(false);
    // Killing the decoder is what unblocks the reader's pending read: the parent
    // closed BOTH write ends the moment the child was spawned, so the decoder is
    // their only holder and its death is EOF.
    //
    // What this must NOT do is close the pipes. This thread does not own them --
    // closing fd 4 here while the audio thread is inside `::read(4, ...)` is the
    // use-after-close TSan caught, and once fd 4 is closed it can be handed to any
    // other thread's open(). The reading threads retire their own descriptors on
    // the way out; joinVideoReader waits for that (and, on Windows, keeps
    // re-issuing the cancel that unblocks them).
    killProcess(*channel);
    joinVideoReader(*channel);
    joinErrorReader(*channel);
  }

  void stopAll() {
    std::vector<std::shared_ptr<ReaderChannel>> channels;
    {
      std::lock_guard lock(mutex_);
      for (auto& [_, channel] : channels_) {
        channels.push_back(channel);
      }
      channels_.clear();
    }
    for (auto& channel : channels) {
      stopChannel(channel);
    }
  }

  // Kill the decoder -- and ONLY the decoder. This is callable from a thread that
  // owns neither pipe, so it must not close either of them; the process handle is
  // the one resource it does own (via the atomic exchange, so exactly one caller
  // terminates and closes it). Killing the child closes the child's copies of both
  // write ends, which is what turns a blocked read into EOF.
  static void killProcess(ReaderChannel& channel) {
#ifdef _WIN32
    if (HANDLE process = channel.process.exchange(nullptr); process != nullptr) {
      ::TerminateProcess(process, 0);
      // TerminateProcess is asynchronous; wait (bounded) so the child's handles
      // are actually gone before anything relies on EOF.
      ::WaitForSingleObject(process, 2000);
      ::CloseHandle(process);
    }
#else
    if (const int pid = channel.pid.exchange(-1); pid > 0) {
      ::kill(pid, SIGKILL);
      int status = 0;
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
      }
    }
#endif
  }

  // Spawn the decoder and stream whole BGRA frames until it dies or we stop.
  static void readerLoop(const std::shared_ptr<ReaderChannel> channel) {
    // This thread owns the VIDEO descriptor of every decoder generation it spawns,
    // and it is the thread that retires each generation (its own descriptor, and
    // the audio thread it started) before the next spawn allocates new ones.
    struct ExitSignal {
      ReaderChannel& channel;
      ~ExitSignal() { channel.readerLoopExited.store(true); }
    } exitSignal{*channel};

    const std::string executable = resolveFfmpegExecutable();
    int backoffMs = 500;
    while (channel->running.load()) {
#if !defined(_WIN32)
      if (const auto refusal = helper_signature::refusalFor(executable, "ffmpeg"); !executable.empty() && !refusal.empty()) {
        channel->setStatus("failed", refusal);
        sleepUnlessStopped(*channel, 2000);
        continue;
      }
#endif
      if (executable.empty()) {  // a shipped core with no bundled ffmpeg: never a bare execvp
        channel->setStatus("failed", "ffmpeg-missing: CoreVideo Pro cannot find its own ffmpeg; reinstall CoreVideo Pro.");
        sleepUnlessStopped(*channel, 2000);
        continue;
      }
      if (channel->rtmpListen) {
        const auto error = validateRtmpIngestUrl(channel->config.url);
        if (!error.empty()) {
          channel->setStatus("failed", error);
          sleepUnlessStopped(*channel, 2000);
          continue;
        }
        channel->setStatus("connecting", "Waiting for an RTMP publisher.");
      }
      SrtEndpointConfig endpoint;
      endpoint.host = channel->config.host.empty() ? std::string("0.0.0.0") : channel->config.host;
      endpoint.port = channel->config.port;
      endpoint.mode = channel->config.mode.empty() ? std::string("listener") : channel->config.mode;
      endpoint.latencyMs = channel->config.latencyMs;
      endpoint.passphrase = channel->config.passphrase;
      endpoint.streamId = channel->config.streamId;
      const auto url = buildSrtUrl(endpoint);
      if (!channel->rtmpListen && !url.valid) {
        // A configuration error will not fix itself by retrying in a tight loop.
        channel->setStatus("failed", url.error);
        sleepUnlessStopped(*channel, 2000);
        continue;
      }

      if (!channel->rtmpListen) {
        channel->setStatus("connecting",
                           "Waiting for an SRT publisher on " + endpoint.host + ":" +
                               std::to_string(endpoint.port) + ".");
      }
      if (!spawnDecoder(*channel, executable,
                        channel->rtmpListen ? channel->config.url : url.url)) {
        {
          std::lock_guard lock(channel->mutex);
          ++channel->decoderFailures;
        }
        channel->setStatus("failed", channel->rtmpListen
            ? "Could not start the FFmpeg decoder for this RTMP source."
            : "Could not start the FFmpeg decoder for this SRT source.");
        sleepUnlessStopped(*channel, backoffMs);
        backoffMs = std::min(backoffMs * 2, 10000);
        continue;
      }

      // Embedded audio rides its own blocking reader: the video loop below must
      // never stall waiting on audio (or vice versa), and the two arrive at
      // completely different rates.
      joinAudioReader(*channel);  // previous generation, already retired
      channel->audioLoopExited.store(false);
      channel->audioThread = std::thread([channel] { audioLoop(channel); });
      joinErrorReader(*channel);  // previous generation, already retired
      channel->errorLoopExited.store(false);
      channel->errorThread = std::thread([channel] { errorLoop(channel); });

      const std::size_t frameBytes = static_cast<std::size_t>(channel->width) *
                                     static_cast<std::size_t>(channel->height) * kBytesPerPixel;
      // #728: frame-sized allocations here drop a frame instead of throwing on
      // this thread, which would terminate the core. With no read buffer at all
      // the generation is retired below and retried after the usual backoff.
      static core::FrameAllocationFailures allocationFailures("srt-ingest");
      std::vector<uint8_t> buffer;
      const bool haveBuffer = core::tryResizeFrameBuffer(buffer, frameBytes);
      if (!haveBuffer) allocationFailures.note(frameBytes);
      bool sawFrame = false;
      // A decoder/publisher restart is a fresh logical source epoch even when
      // geometry and the cumulative CPU frame counter remain unchanged.
      CpuVideoArrival arrival("capture:" + channel->config.deviceId, channel->preparation);
      while (haveBuffer && channel->running.load()) {
        if (!readExactly(*channel, buffer.data(), frameBytes)) {
          break;  // decoder exited or the publisher went away
        }
        auto published = core::tryMakeFrameBuffer(buffer);
        if (!published) {
          allocationFailures.note(frameBytes);
          continue;  // the bytes are consumed; the last published frame is held
        }
        VideoFrame prepared;
        if (channel->preparation) {
          prepared.participantId = "capture:" + channel->config.deviceId;
          { std::lock_guard lock(channel->mutex); prepared.frameId = channel->framesReceived + 1; }
          prepared.width = prepared.naturalWidth = prepared.pixelWidth = channel->width;
          prepared.height = prepared.naturalHeight = prepared.pixelHeight = channel->height;
          prepared.pixelStride = channel->width * kBytesPerPixel; prepared.pixels = published;
          arrival.prepare(prepared); // reader owner, before publication, no pixels on Program
        }
        {
          std::lock_guard lock(channel->mutex);
          channel->latest = std::move(published);
          channel->preparedFrame = std::move(prepared);
          ++channel->framesReceived;
          channel->lastFrameAtMs = monotonicMs();
          channel->connectionState = "receiving";
          channel->warning.clear();
        }
        sawFrame = true;
        backoffMs = 500;  // a healthy connection resets the backoff
      }

      // RETIREMENT OF THIS DECODER GENERATION, in this order:
      //  1. kill the decoder -- the write ends it holds are the last ones, so both
      //     blocking reads see EOF;
      //  2. join the audio thread, which closes the audio descriptor it owns (on
      //     Windows joinAudioReader also keeps re-issuing the CancelIoEx /
      //     DisconnectNamedPipe that frees a thread parked in ConnectNamedPipe
      //     for an ffmpeg that died before ever connecting);
      //  3. close the video descriptor, which is ours.
      // All of it happens before the loop can spawn the next generation, so no
      // descriptor leaks across a reconnect and no live slot is overwritten.
      killProcess(*channel);
      joinAudioReader(*channel);
      joinErrorReader(*channel);
      retireVideoPipe(*channel);
      if (!channel->running.load()) {
        break;
      }
      channel->setStatus("connecting", channel->rtmpListen
          ? (sawFrame ? "RTMP publisher disconnected; waiting for it to return."
                      : "No RTMP publisher yet.")
          : (sawFrame ? "SRT publisher disconnected; waiting for it to return."
                      : "No SRT publisher yet."));
      sleepUnlessStopped(*channel, backoffMs);
      backoffMs = std::min(backoffMs * 2, 10000);
    }
    joinAudioReader(*channel);
    joinErrorReader(*channel);
    retireVideoPipe(*channel);
    channel->setStatus("detected", "");
  }

  // Drain the decoder's second output: the feed's embedded audio as interleaved
  // 48k stereo float. Blocking by design and on its own thread, so a silent or
  // audio-less contributor never holds up video.
  static void observeDecoderLine(ReaderChannel& channel, const std::string& line) {
    const auto fault = classifySrtDecoderError(line);
    if (fault == SrtDecoderFault::None) return;
    std::lock_guard lock(channel.mutex);
    if (fault == SrtDecoderFault::Codec) {
      ++channel.codecDecodeErrors;
      channel.warning = "SRT codec decode errors observed; see error counters.";
    } else {
      ++channel.packetDecodeErrors;
      channel.warning = "SRT packet decode errors observed; see error counters.";
    }
  }

  static void errorLoop(const std::shared_ptr<ReaderChannel> channel) {
    struct Retire {
      ReaderChannel& channel;
      ~Retire() {
        retireErrorPipe(channel);
        channel.errorLoopExited.store(true);
      }
    } retire{*channel};
    std::string line;
    line.reserve(256);
    char buffer[2048];
    while (channel->running.load()) {
#ifdef _WIN32
      HANDLE pipe = channel->errorPipe.load();
      DWORD read = 0;
      if (pipe == nullptr || !::ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) || read == 0) break;
      const std::size_t count = read;
#else
      const int fd = channel->errorFd.load();
      if (fd < 0) break;
      const auto read = ::read(fd, buffer, sizeof(buffer));
      if (read <= 0) break;
      const std::size_t count = static_cast<std::size_t>(read);
#endif
      for (std::size_t i = 0; i < count; ++i) {
        if (buffer[i] == '\n') {
          observeDecoderLine(*channel, line);
          line.clear();
        } else if (buffer[i] != '\r' && line.size() < 4096) {
          line.push_back(buffer[i]);
        }
      }
    }
    if (!line.empty()) observeDecoderLine(*channel, line);
  }

  static void audioLoop(const std::shared_ptr<ReaderChannel> channel) {
    // This thread OWNS the audio descriptor for this decoder generation: it is the
    // only thread that closes it, and it closes it on EVERY exit path below (hence
    // the guard rather than a close at the bottom). Whoever wants this loop to end
    // kills the decoder or cancels the I/O; nobody else touches the descriptor.
    struct Retire {
      ReaderChannel& channel;
      ~Retire() {
        retireAudioPipe(channel);
        channel.audioLoopExited.store(true);  // after the close; the joiner waits on this
      }
    } retire{*channel};

#ifdef _WIN32
    HANDLE pipe = channel->audioPipe.load();
    if (pipe == nullptr) {
      return;
    }
    // ERROR_PIPE_CONNECTED means ffmpeg opened it before we got here — success.
    if (::ConnectNamedPipe(pipe, nullptr) == 0 && ::GetLastError() != ERROR_PIPE_CONNECTED) {
      return;
    }
    std::vector<float> buffer(4096);
    while (channel->running.load()) {
      DWORD read = 0;
      if (::ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size() * sizeof(float)), &read,
                     nullptr) == 0 ||
          read == 0) {
        break;  // decoder exited or the pipe was torn down
      }
      appendAudio(*channel, buffer.data(), read / sizeof(float));
    }
#else
    // Loaded ONCE, deliberately: re-loading the atomic every iteration would not
    // help anyway (there is always a window between the load and the read). What
    // makes the cached number safe is that this thread is its only closer, so the
    // number cannot be recycled underneath the read.
    const int fd = channel->audioFd.load();
    if (fd < 0) {
      return;
    }
    std::vector<float> buffer(4096);
    while (channel->running.load()) {
      const auto read = ::read(fd, buffer.data(), buffer.size() * sizeof(float));
      if (read <= 0) {
        break;
      }
      appendAudio(*channel, buffer.data(), static_cast<std::size_t>(read) / sizeof(float));
    }
#endif
  }

  static void appendAudio(ReaderChannel& channel, const float* samples, std::size_t count) {
    if (samples == nullptr || count == 0) {
      return;
    }
    // ~1s of 48k stereo. A consumer that stops draining (recording stopped, core
    // stalled) must not grow this without bound; dropping the OLDEST keeps the
    // feed live rather than replaying stale audio when it resumes.
    constexpr std::size_t kMaxBufferedFloats = 48000 * 2;
    std::lock_guard lock(channel.mutex);
    channel.audioPending.insert(channel.audioPending.end(), samples, samples + count);
    channel.audioSamplesReceived += static_cast<int64_t>(count);
    if (channel.audioPending.size() > kMaxBufferedFloats) {
      const std::size_t excess = channel.audioPending.size() - kMaxBufferedFloats;
      channel.audioPending.erase(channel.audioPending.begin(),
                                 channel.audioPending.begin() + static_cast<long>(excess));
    }
  }

  // Read exactly `bytes` or fail. A partial read would desynchronise every
  // subsequent frame, turning a healthy stream into permanent garbage.
  static bool readExactly(ReaderChannel& channel, uint8_t* out, std::size_t bytes) {
    std::size_t filled = 0;
    while (filled < bytes) {
#ifdef _WIN32
      HANDLE pipe = channel.readPipe.load();
      if (pipe == nullptr) {
        return false;
      }
      DWORD read = 0;
      if (!::ReadFile(pipe, out + filled, static_cast<DWORD>(bytes - filled), &read, nullptr) || read == 0) {
        return false;
      }
      filled += read;
#else
      const int fd = channel.readFd.load();
      if (fd < 0) {
        return false;
      }
      const auto read = ::read(fd, out + filled, bytes - filled);
      if (read <= 0) {
        return false;
      }
      filled += static_cast<std::size_t>(read);
#endif
    }
    return true;
  }

  static bool spawnDecoder(ReaderChannel& channel, const std::string& executable,
                           const std::string& url) {
#ifdef _WIN32
    // The audio sink must EXIST before ffmpeg opens it, so the named pipe is
    // created here and the server end is what the reader thread accepts on.
    // Windows ffmpeg cannot write to an inherited numeric fd the way POSIX can,
    // so a named pipe is the portable-enough second output on this platform.
    static std::atomic<uint64_t> audioPipeSerial{0};
    const std::string audioSink =
        std::string("\\\\.\\pipe\\corevideo-srt-ingest-audio-") +
        std::to_string(::GetCurrentProcessId()) + "-" +
        std::to_string(audioPipeSerial.fetch_add(1));
    HANDLE audioServer = ::CreateNamedPipeA(
        audioSink.c_str(), PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_WAIT, 1,
        1 << 20, 1 << 20, 0, nullptr);
    if (audioServer == INVALID_HANDLE_VALUE) {
      audioServer = nullptr;
    }
    const std::vector<std::string> args = channel.rtmpListen
        ? buildRtmpIngestArgv(executable, url, channel.width, channel.height, channel.frameRate,
                              audioServer != nullptr ? audioSink : std::string())
        : buildSrtIngestArgv(executable, url, channel.width, channel.height, channel.frameRate,
                             audioServer != nullptr ? audioSink : std::string());
#else
    // POSIX: hand the child an inherited fd and let ffmpeg write to "pipe:3".
    // No FIFO file to create, name, or clean up. NOT verified on hardware from
    // here — the Windows path is the rig-proven one.
    constexpr int kAudioChildFd = 3;
    int audioFds[2] = {-1, -1};
    const bool audioReady = makeCloexecPipe(audioFds);
    const std::string audioSink = audioReady ? std::string("pipe:") + std::to_string(kAudioChildFd)
                                             : std::string();
    const std::vector<std::string> args = channel.rtmpListen
        ? buildRtmpIngestArgv(executable, url, channel.width, channel.height, channel.frameRate, audioSink)
        : buildSrtIngestArgv(executable, url, channel.width, channel.height, channel.frameRate, audioSink);
#endif
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!::CreatePipe(&readPipe, &writePipe, &security, 1 << 20)) {
      if (audioServer != nullptr) {
        ::CloseHandle(audioServer);
      }
      return false;
    }
    // The child must not inherit our read end, or the pipe never reports EOF.
    ::SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    HANDLE errorRead = nullptr;
    HANDLE errorWrite = nullptr;
    if (!::CreatePipe(&errorRead, &errorWrite, &security, 65536)) {
      ::CloseHandle(readPipe);
      ::CloseHandle(writePipe);
      if (audioServer != nullptr) ::CloseHandle(audioServer);
      return false;
    }
    ::SetHandleInformation(errorRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writePipe;
    startup.hStdError = errorWrite;
    startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    std::string commandLine;
    for (const auto& argument : args) {
      if (!commandLine.empty()) {
        commandLine.push_back(' ');
      }
      commandLine += quoteWindowsArgument(argument);
    }
    std::string mutableCommand = commandLine;
    // lpApplicationName pinned: the image cannot be re-targeted by the url.
    const BOOL created = ::CreateProcessA(executable.c_str(), mutableCommand.data(), nullptr,
                                          nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                          &startup, &process);
    ::CloseHandle(writePipe);  // our copy; the child holds its own
    ::CloseHandle(errorWrite);
    if (!created) {
      ::CloseHandle(readPipe);
      ::CloseHandle(errorRead);
      if (audioServer != nullptr) {
        ::CloseHandle(audioServer);
      }
      return false;
    }
    ::CloseHandle(process.hThread);
    if (HANDLE job = ingestJobObject(); job != nullptr) {
      ::AssignProcessToJobObject(job, process.hProcess);
    }
    channel.process.store(process.hProcess);
    channel.readPipe.store(readPipe);
    channel.errorPipe.store(errorRead);
    channel.audioPipe.store(audioServer);
    return true;
#else
    int fds[2] = {-1, -1};
    if (!makeCloexecPipe(fds)) {
      if (audioReady) {
        ::close(audioFds[0]);
        ::close(audioFds[1]);
      }
      return false;
    }
    int errorFds[2] = {-1, -1};
    if (!makeCloexecPipe(errorFds)) {
      ::close(fds[0]);
      ::close(fds[1]);
      if (audioReady) {
        ::close(audioFds[0]);
        ::close(audioFds[1]);
      }
      return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(fds[0]);
      ::close(fds[1]);
      ::close(errorFds[0]);
      ::close(errorFds[1]);
      if (audioReady) {
        ::close(audioFds[0]);
        ::close(audioFds[1]);
      }
      return false;
    }
    if (pid == 0) {
      ::dup2(fds[1], STDOUT_FILENO);
      ::dup2(errorFds[1], STDERR_FILENO);
      ::close(errorFds[0]);
      ::close(errorFds[1]);
      if (audioReady) {
        // The child writes audio to fd 3; dup2 clears FD_CLOEXEC on the target.
        ::dup2(audioFds[1], kAudioChildFd);
        ::close(audioFds[0]);
        if (audioFds[1] != kAudioChildFd) {
          ::close(audioFds[1]);
        }
      }
      ::close(fds[0]);
      ::close(fds[1]);
      // dup2 clears FD_CLOEXEC on its TARGET -- except when oldfd == newfd, where
      // POSIX makes it a no-op and the flag survives. Clear it explicitly so the
      // pipes we deliberately made close-on-exec still reach ffmpeg.
      ::fcntl(STDOUT_FILENO, F_SETFD, 0);
      ::fcntl(STDERR_FILENO, F_SETFD, 0);
      if (audioReady) {
        ::fcntl(kAudioChildFd, F_SETFD, 0);
      }
      // NO SHELL. argv elements are passed verbatim, so a url containing
      // quotes, semicolons or $(...) is just a (useless) filename to ffmpeg.
      std::vector<char*> argv;
      argv.reserve(args.size() + 1);
      for (const auto& argument : args) {
        argv.push_back(const_cast<char*>(argument.c_str()));
      }
      argv.push_back(nullptr);
      ::execvp(executable.c_str(), argv.data());
      ::_exit(127);
    }
    ::close(fds[1]);
    ::close(errorFds[1]);
    if (audioReady) {
      ::close(audioFds[1]);  // our copy of the write end; the child holds its own
      channel.audioFd.store(audioFds[0]);
    }
    channel.pid.store(pid);
    channel.readFd.store(fds[0]);
    channel.errorFd.store(errorFds[0]);
    return true;
#endif
  }

  mutable std::mutex mutex_;
  std::map<std::string, std::shared_ptr<ReaderChannel>> channels_;
  std::map<std::string, std::string> selectedInputs_;
  std::map<std::string, int> audioSyncOffsets_;
  bool rtmpListen_ = false;
  std::shared_ptr<CpuSourcePreparation> preparation_;
  std::atomic_bool refreshRunning_{true};
  std::mutex refreshMutex_;
  std::condition_variable refreshWake_;
  std::thread heldRefresh_;
};

}  // namespace

std::unique_ptr<ICaptureDevice> createSrtIngestCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation) {
#if !COREVIDEO_STUB && !COREVIDEO_WITH_SRT_INGEST
  return nullptr;
#else
  return std::make_unique<NetworkIngestCaptureDevice>(false, std::move(preparation));
#endif
}

std::unique_ptr<ICaptureDevice> createRtmpIngestCaptureDevice(std::shared_ptr<CpuSourcePreparation> preparation) {
#if !COREVIDEO_STUB && !COREVIDEO_WITH_RTMP_INGEST
  return nullptr;
#else
  return std::make_unique<NetworkIngestCaptureDevice>(true, std::move(preparation));
#endif
}

}  // namespace corevideo::modules
