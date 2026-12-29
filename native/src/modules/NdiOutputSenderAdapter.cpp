#include "modules/Interfaces.h"
#include "modules/GraphicsKeyPixels.h"
#include "modules/NdiPixelConvert.h"
#include "modules/NdiRuntimeCandidates.h"
#include "modules/NdiSendApi.h"
#include "modules/NdiSourceName.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#endif

namespace corevideo::modules {
namespace {

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT

struct RuntimeCandidate {
  std::string name;
  std::string status;
  std::string detail;
};

struct RuntimeProbe {
  bool available = false;
  std::string detail;
  std::vector<RuntimeCandidate> candidates;
};

// Which NDI source a sender instance publishes. Program is the composed show
// as UYVY with Program audio; GraphicsKey is the on-air graphics layer alone
// as BGRA with straight alpha (fill+key in one stream) and NO audio, so a
// downstream switcher keys CoreVideo's graphics over its own picture.
enum class NdiSenderRole { Program, GraphicsKey };

// NDIlib_initialize/NDIlib_destroy are process-wide. Two live sender instances
// (Program + graphics key) each load the runtime, so destroy only when the
// LAST one goes away; otherwise the first destructor tears the library state
// out from under the sender still on air.
std::atomic<int> g_ndiInitRefs{0};

// The libNDI send ABI and its entrypoint table: modules/NdiSendApi.h.
using NdiApi = NdiSendApi;

#if defined(_WIN32)
using LibraryHandle = HMODULE;
LibraryHandle loadLibrary(const std::string& name) { return LoadLibraryA(name.c_str()); }
void* resolveSymbol(LibraryHandle handle, const char* symbol) {
  return reinterpret_cast<void*>(GetProcAddress(handle, symbol));
}
void unloadLibrary(LibraryHandle handle) {
  if (handle) {
    FreeLibrary(handle);
  }
}
std::string lastLoadError() { return "Win32 error " + std::to_string(GetLastError()); }
#else
using LibraryHandle = void*;
LibraryHandle loadLibrary(const std::string& name) { return dlopen(name.c_str(), RTLD_LAZY | RTLD_LOCAL); }
void* resolveSymbol(LibraryHandle handle, const char* symbol) { return dlsym(handle, symbol); }
void unloadLibrary(LibraryHandle handle) {
  if (handle) {
    dlclose(handle);
  }
}
std::string lastLoadError() {
  const char* error = dlerror();
  return error ? error : "dlopen failed";
}
#endif

std::vector<std::string> ndiLibraryCandidates() {
#if defined(_WIN32)
  std::vector<std::string> candidates = {"Processing.NDI.Lib.x64.dll"};
  const auto addCandidate = [&](const std::filesystem::path& path) {
    if (!path.empty()) {
      candidates.push_back(path.string());
    }
  };
  const auto addRuntimeRoot = [&](const char* root) {
    if (!root || root[0] == '\0') {
      return;
    }
    const std::filesystem::path base(root);
    addCandidate(base / "NDI" / "NDI 6 Runtime" / "v6" / "Bin" / "x64" / "Processing.NDI.Lib.x64.dll");
    addCandidate(base / "NDI" / "NDI 6 Tools" / "Runtime" / "Processing.NDI.Lib.x64.dll");
    addCandidate(base / "NDI" / "NDI 5 Runtime" / "v5" / "Bin" / "x64" / "Processing.NDI.Lib.x64.dll");
    addCandidate(base / "NewTek" / "NDI 4 Runtime" / "Bin" / "x64" / "Processing.NDI.Lib.x64.dll");
  };
  addRuntimeRoot(std::getenv("PROGRAMFILES"));
  addRuntimeRoot(std::getenv("PROGRAMFILES(X86)"));
  if (const char* ndiRuntimeDir = std::getenv("NDI_RUNTIME_DIR"); ndiRuntimeDir && ndiRuntimeDir[0] != '\0') {
    addCandidate(std::filesystem::path(ndiRuntimeDir) / "Processing.NDI.Lib.x64.dll");
  }
  candidates.push_back("Processing.NDI.Lib.x86.dll");
  return candidates;
#else
  return corevideo::modules::ndiLibraryCandidates([](const char* name) -> const char* { return std::getenv(name); });
#endif
}

LibraryHandle openNdiLibrary(RuntimeProbe& probe, const std::vector<std::string>& candidates) {
  for (const auto& candidate : candidates) {
    if (LibraryHandle handle = loadLibrary(candidate)) {
      probe.candidates.push_back({candidate, "available", "library loaded"});
      probe.available = true;
      probe.detail = std::string("available:") + candidate;
      return handle;
    }
    probe.candidates.push_back({candidate, "unavailable", lastLoadError()});
  }
  probe.available = false;
  probe.detail = "missing:libNDI runtime";
  return nullptr;
}

bool resolveNdiApi(LibraryHandle handle, NdiApi& api) {
  api.initialize = reinterpret_cast<decltype(api.initialize)>(resolveSymbol(handle, "NDIlib_initialize"));
  api.destroy = reinterpret_cast<decltype(api.destroy)>(resolveSymbol(handle, "NDIlib_destroy"));
  api.send_create = reinterpret_cast<decltype(api.send_create)>(resolveSymbol(handle, "NDIlib_send_create"));
  api.send_destroy = reinterpret_cast<decltype(api.send_destroy)>(resolveSymbol(handle, "NDIlib_send_destroy"));
  api.send_video = reinterpret_cast<decltype(api.send_video)>(resolveSymbol(handle, "NDIlib_send_send_video_v2"));
  api.send_audio = reinterpret_cast<decltype(api.send_audio)>(resolveSymbol(handle, "NDIlib_send_send_audio_v2"));
  api.get_no_connections = reinterpret_cast<decltype(api.get_no_connections)>(
      resolveSymbol(handle, "NDIlib_send_get_no_connections"));
  return api.complete();
}

// #1683: NDI timecodes are 100 ns UTC. The media clock is steady_clock in 100 ns
// (ProgramFrame::timelineTimestamp100ns, submitAudioAt's timeline time), so a
// stamp is placed at the UTC instant it names: a block sent late (behind a
// stall) keeps its own time instead of the moment it happened to be sent.
// The steady -> UTC offset is read ONCE per process and kept: every sender (the
// Program fill, the graphics key, audio) must turn the same frame stamp into the
// SAME timecode, bit for bit, or a downstream keyer cannot pair key and fill.
// Reading both clocks at each send gave each sender its own offset (a few 100 ns
// apart). The price: the timecodes follow the steady clock, so over a long show
// they drift from wall-clock UTC by the two clocks' rate difference (a few ppm).
constexpr int64_t kNdiTimecodeSynthesize = INT64_MAX;  // NDIlib_send_timecode_synthesize
int64_t ndiSteadyToUtcOffset100ns() {
  static const int64_t offset = [] {
    const auto steadyNow = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
    const auto utcNow = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count() / 100;
    return utcNow - steadyNow;
  }();
  return offset;
}
int64_t ndiTimecodeFromSteady100ns(int64_t steady100ns) {
  if (steady100ns <= 0) return kNdiTimecodeSynthesize;
  return steady100ns + ndiSteadyToUtcOffset100ns();
}

std::string trimAscii(const std::string& value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const auto last = value.find_last_not_of(" \t\r\n");
  return value.substr(first, last - first + 1);
}

const OutputDestinationSettings* findNdiSettings(const std::vector<OutputDestinationSettings>& destinationSettings,
                                                 const std::string& destination) {
  for (const auto& settings : destinationSettings) {
    if (settings.id == destination || settings.protocol == destination) {
      return &settings;
    }
  }
  return nullptr;
}

// convertBgraToUyvy (BT.709 limited, #1452) lives in NdiPixelConvert.h.

class NdiOutputSender final : public IOutputSender {
 public:
  explicit NdiOutputSender(RuntimeProbe runtimeProbe, LibraryHandle library, NdiApi api,
                           NdiSenderRole role = NdiSenderRole::Program,
                           NdiSendClocking clocking = NdiSendClocking::production())
      : clocking_(clocking),
        runtimeProbe_(std::move(runtimeProbe)),
        runtimeDetail_(runtimeProbe_.detail),
        runtimeAvailable_(runtimeProbe_.available),
        library_(library),
        api_(api),
        role_(role),
        destination_(role == NdiSenderRole::GraphicsKey ? kNdiGraphicsKeyDestination : "ndi") {}

  ~NdiOutputSender() override {
    destroySender();
    if (ndiInitialized_ && api_.destroy && g_ndiInitRefs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      api_.destroy();
    }
    unloadLibrary(library_);
  }

  // Program PCM normally arrives on the audio worker through submitAudio.
  // AsyncOutputSender serializes that call with sync on this sender's writer.
  // The graphics key is a video-only source: a receiver keys it over its own
  // picture and takes Program audio (if it wants it) from the Program source.
  void submitAudio(const std::vector<float>& pcm, int channels, int sampleRate) override {
    submitAudioAt(pcm, channels, sampleRate, 0);
  }
  // #1683: timelineTimestamp100ns is the block's first sample on the media clock
  // (0 = unknown: libNDI synthesizes the timecode at send).
  void submitAudioAt(const std::vector<float>& pcm, int channels, int sampleRate,
                     int64_t timelineTimestamp100ns) override {
    if (role_ == NdiSenderRole::GraphicsKey) return;
    if (sendInstance_ && !pcm.empty() && channels > 0 && sampleRate > 0) {
      submitProgramAudio(pcm, channels, sampleRate, timelineTimestamp100ns);
      sender_.audioFramesSent += static_cast<std::int64_t>(pcm.size() / static_cast<size_t>(channels));
      sender_.audioBytesSent += static_cast<std::int64_t>(pcm.size() * sizeof(float));
    }
  }

  OutputSenderSession sync(
      const std::vector<std::string>& destinations,
      const ProgramFrame* frame,
      double elapsedMs,
      const std::vector<OutputDestinationSettings>& destinationSettings = {},
      const std::vector<float>* programAudioPcm = nullptr,
      int audioChannels = 0,
      int audioSampleRate = 0) override {
    const bool wantsNdi = std::find(destinations.begin(), destinations.end(), destination_) != destinations.end();
    if (!wantsNdi) {
      destroySender();
      if (sender_.status != "idle" && sender_.status != "stopped") {
        sender_.status = "stopped";
        sender_.stoppedAtMs = elapsedMs;
        sender_.warning.clear();
        sender_.destinationHealth = "stopped";
        sender_.lastResultCode = "stopped";
      }
      return snapshot();
    }

    ensureSender(elapsedMs);
    const char* defaultName = role_ == NdiSenderRole::GraphicsKey ? "Program Graphics" : "Program";
    const auto* settings = findNdiSettings(destinationSettings, destination_);
    if (settings) {
      const std::string requested = !settings->ndiName.empty()
                                        ? settings->ndiName
                                        : !settings->streamKey.empty() ? settings->streamKey : settings->label;
      // Every sync is a complete answer: a valid name clears an earlier
      // rejection (it used to latch for the life of the sender).
      const auto resolved = resolveNdiSenderName(requested, defaultName);
      configuredSourceNameError_ = resolved.error;
      if (resolved.error.empty()) {
        configuredSourceName_ = resolved.canonical;
        configuredProgramName_ = resolved.programName;
      }
      configuredFps_ = (std::max)(1, settings->fps);
      // #763: the operator's NDI group(s). libNDI takes a comma-separated
      // list; empty means the default "public" group.
      configuredGroup_ = trimAscii(settings->ndiGroup);
      sender_.bitrateMbps = (std::max)(0.5, settings->targetBitrateMbps);
    }
    if (configuredSourceName_.empty()) {
      const auto fallback = parseNdiSourceName(defaultName);
      configuredSourceName_ = fallback.canonical;
      configuredProgramName_ = fallback.programName;
    }

    sender_.runtimeDetail = runtimeDetail_;

    if (!runtimeAvailable_ || !api_.complete()) {
      sender_.status = "warning";
#if defined(_WIN32)
      // Names what to install and where (ndi.video); the probe detail stays in runtimeDetail.
      sender_.warning = ndiRuntimeMissingWarning(runtimeDetail_);
#else
      sender_.warning = ndiRuntimeMissingWarning(runtimeDetail_, ndiUntrustedInstall());
#endif
      sender_.destinationHealth = "warning";
      sender_.lastResultCode = "runtime-missing";
      sender_.lastError = sender_.warning;
      return snapshot();
    }

    if (!configuredSourceNameError_.empty()) {
      sender_.status = "warning";
      sender_.warning = "NDI source name rejected: " + configuredSourceNameError_;
      sender_.destinationHealth = "warning";
      sender_.lastResultCode = "source-name-invalid";
      sender_.lastError = sender_.warning;
      return snapshot();
    }

    if (!ensureSenderInstance()) {
      sender_.status = "failed";
      sender_.warning = "NDIlib_send_create failed for source \"" + configuredSourceName_ + "\".";
      sender_.destinationHealth = "failed";
      sender_.lastResultCode = "send-create-failed";
      sender_.lastError = sender_.warning;
      return snapshot();
    }

    if (!frame || frame->frameNumber == 0) {
      sender_.status = "starting";
      sender_.warning = "NDI sender is waiting for a program frame.";
      sender_.destinationHealth = "starting";
      sender_.lastResultCode = "waiting-for-frame";
      return snapshot();
    }
    if (role_ == NdiSenderRole::GraphicsKey) {
      // The key frame is the compositor's graphics-only readback, matched to
      // this Program frame. Never fall back to Program pixels. A STALE key is
      // the output worker's transparent stand-in: send it (so the downstream
      // keyer clears) and say so, never "live/ok" (GraphicsKeyPixels.h).
      const auto verdict = graphicsKeySendVerdict(*frame);
      if (!verdict.send) {
        sender_.status = verdict.status;
        sender_.warning = verdict.warning;
        sender_.destinationHealth = verdict.status;
        sender_.lastResultCode = verdict.resultCode;
        return snapshot();
      }
      submitGraphicsKeyVideo(*frame);
      refreshConnectionCount();
      sender_.status = verdict.status;
      sender_.warning = verdict.warning;
      sender_.lastFrameNumber = frame->frameNumber;
      ++sender_.framesSent;
      if (frame->programBufferHeld) ++sender_.programHeldFrames;  // #1674: a counted repeat
      sender_.bytesSent += lastSubmittedVideoBytes_;  // BGRA bytes handed to libNDI
      sender_.destinationHealth = verdict.status == "warning" ? "warning" : connectionCount_ > 0 ? "ok" : "starting";
      sender_.lastResultCode = verdict.resultCode;
      if (verdict.status == "warning") sender_.lastError = verdict.warning;
      return snapshot();
    }
    const bool hasProgramPixels =
        (!frame->programNv12Bytes().empty() && frame->programNv12Width > 0 && frame->programNv12Height > 0) ||
        (!frame->programFullBgra.bgra.empty() && frame->programFullBgra.width > 0) ||
        (!programOutputThumbnail(*frame).bgra.empty() && programOutputThumbnail(*frame).width > 0 &&
         programOutputThumbnail(*frame).height > 0);
    if (!hasProgramPixels) {
      sender_.status = "warning";
      sender_.warning = "NDI sender is waiting for composed program pixels.";
      sender_.destinationHealth = "warning";
      sender_.lastResultCode = "frame-pixels-missing";
      sender_.lastError = sender_.warning;
      return snapshot();
    }

    submitProgramVideo(*frame);
    if (programAudioPcm && !programAudioPcm->empty()) {
      submitAudio(*programAudioPcm, audioChannels, audioSampleRate);
    }
    refreshConnectionCount();

    sender_.status = "live";
    sender_.warning.clear();
    sender_.lastFrameNumber = frame->frameNumber;
    ++sender_.framesSent;
    if (frame->programBufferHeld) ++sender_.programHeldFrames;  // #1674: a counted repeat
    sender_.bytesSent += lastSubmittedVideoBytes_;  // UYVY bytes handed to libNDI (#519)
    sender_.destinationHealth = connectionCount_ > 0 ? "ok" : "starting";
    sender_.lastResultCode = "ok";
    return snapshot();
  }

  OutputSenderSession fail(const std::string& destination, const std::string& message, double elapsedMs) override {
    if (destination != destination_) {
      return snapshot();
    }
    ensureSender(elapsedMs);
    sender_.status = "failed";
    sender_.stoppedAtMs = elapsedMs;
    ++sender_.retryCount;
    sender_.warning = message;
    sender_.destinationHealth = "failed";
    sender_.lastResultCode = "failed";
    sender_.lastError = message;
    return snapshot();
  }

  OutputSenderSession recover(const std::string& destination, double elapsedMs, const std::string& reason) override {
    if (destination != destination_) {
      return snapshot();
    }
    destroySender();
    ensureSender(elapsedMs);
    sender_.status = runtimeAvailable_ ? "starting" : "warning";
    sender_.startedAtMs = elapsedMs;
    sender_.stoppedAtMs = 0;
    sender_.warning = reason.empty() ? "NDI sender recovered." : reason;
    sender_.runtimeDetail = runtimeDetail_;
    sender_.destinationHealth = runtimeAvailable_ ? "starting" : "warning";
    sender_.lastResultCode = "recovered";
    return snapshot();
  }

  OutputSenderSession session() const override { return snapshot(); }
  bool runtimeAvailableAtConstruction() const override { return runtimeAvailable_ && api_.complete(); }

 private:
  void ensureSender(double elapsedMs) {
    if (!sender_.senderId.empty()) {
      return;
    }
    sender_.senderId = role_ == NdiSenderRole::GraphicsKey ? kNdiGraphicsKeySenderId : "ndi:program";
    sender_.destination = destination_;
    sender_.status = "starting";
    sender_.startedAtMs = elapsedMs;
    // No latencyMs: libNDI exposes no transport latency to measure (#519).
    sender_.bitrateMbps = 125.0;  // 1080p60 SpeedHQ estimate (matches ndiOutput.ts).
    sender_.runtimeDetail = runtimeDetail_;
    sender_.destinationHealth = "starting";
    sender_.lastResultCode = "waiting-for-frame";
  }

  bool ensureSenderInstance() {
    if (sendInstance_ && activeSourceName_ == configuredSourceName_ && activeGroup_ == configuredGroup_) {
      return true;
    }
    destroySender();
    if (!ndiInitialized_) {
      if (!api_.initialize()) {
        return false;
      }
      ndiInitialized_ = true;
      g_ndiInitRefs.fetch_add(1, std::memory_order_acq_rel);
    }
    NDIlib_send_create_t create{};
    // libNDI adds this machine's name to discovery automatically. Passing the
    // canonical MACHINE (Program) string here advertises HOST (MACHINE (Program)).
    create.p_ndi_name = configuredProgramName_.c_str();
    // #763: advertise in the configured group(s); nullptr = libNDI default ("public").
    create.p_groups = configuredGroup_.empty() ? nullptr : configuredGroup_.c_str();
    // #1683: video only (NdiSendApi.h, NdiSendClocking): both streams are sent from
    // one serial worker, where clocked audio could never drain a stall's backlog.
    create.clock_video = clocking_.video;
    create.clock_audio = clocking_.audio;
    sendInstance_ = api_.send_create(&create);
    if (!sendInstance_) {
      return false;
    }
    activeSourceName_ = configuredSourceName_;
    activeGroup_ = configuredGroup_;
    ++sendCreateCount_;
    return true;
  }

  // Publish the FULL-RESOLUTION program. This used to send `frame.preview` — the
  // 320x180 UI thumbnail — so every NDI receiver (Studio Monitor, OBS NDI) saw a
  // postage stamp instead of the show. Same defect the program recorder had: the
  // preview is a UI artifact, not the program. Source order:
  //   1. programNv12      — the Windows GPU tap (also feeds vcam + RTMP)
  //   2. programFullBgra  — the macOS Metal full readback
  //   3. preview          — last resort, and now LOUD in the snapshot
  void submitProgramVideo(const ProgramFrame& frame) {
    int width = 0;
    int height = 0;
    const auto& programNv12 = frame.programNv12Bytes();
    if (!programNv12.empty() && frame.programNv12Width > 0 && frame.programNv12Height > 0 &&
        nv12ToUyvy(programNv12.data(), frame.programNv12Width, frame.programNv12Height,
                   programNv12.size(), uyvyBuffer_)) {
      width = frame.programNv12Width;
      height = frame.programNv12Height;
      videoSourceDetail_ = "program-nv12";
    } else if (!frame.programFullBgra.bgra.empty() && frame.programFullBgra.width > 0 &&
               frame.programFullBgra.height > 0) {
      convertBgraToUyvy(frame.programFullBgra.bgra.data(), frame.programFullBgra.width,
                        frame.programFullBgra.height, uyvyBuffer_);
      width = frame.programFullBgra.width;
      height = frame.programFullBgra.height;
      videoSourceDetail_ = "program-bgra";
    } else {
      const auto& thumbnail = programOutputThumbnail(frame);  // marked on a trial
      convertBgraToUyvy(thumbnail.bgra.data(), thumbnail.width, thumbnail.height, uyvyBuffer_);
      width = thumbnail.width;
      height = thumbnail.height;
      videoSourceDetail_ = "PREVIEW-THUMBNAIL";  // never silent: receivers see a postage stamp
    }

    NDIlib_video_frame_v2_t video{};
    video.xres = width;
    video.yres = height;
    video.FourCC = NDIlib_FourCC_type_UYVY;
    video.frame_rate_N = configuredFps_ * 1000;
    video.frame_rate_D = 1000;
    video.picture_aspect_ratio = static_cast<float>(width) / static_cast<float>((std::max)(1, height));
    video.frame_format_type = NDIlib_frame_format_type_progressive;
    video.timecode = ndiTimecodeFromSteady100ns(frame.timelineTimestamp100ns);  // #1683
    video.p_data = uyvyBuffer_.data();
    video.line_stride_in_bytes = width * 2;
    video.p_metadata = nullptr;
    video.timestamp = 0;
    api_.send_video(sendInstance_, &video);
    lastSubmittedVideoBytes_ = static_cast<std::int64_t>(video.line_stride_in_bytes) * height;
  }

  // Graphics key: packed BGRA with STRAIGHT alpha, exactly as the compositor's
  // key tap published it (GraphicsKeyPixels.h unpremultiplied it). NDI's BGRA
  // FourCC is the one-stream fill+key form; a receiver keys with this alpha and
  // takes the colour as fill, so nothing here may premultiply or flatten it.
  void submitGraphicsKeyVideo(const ProgramFrame& frame) {
    const int width = frame.graphicsKeyWidth;
    const int height = frame.graphicsKeyHeight;
    keyFrameHold_ = frame.graphicsKeyBgraShared;  // keep the buffer alive across the (synchronous) send
    NDIlib_video_frame_v2_t video{};
    video.xres = width;
    video.yres = height;
    video.FourCC = NDIlib_FourCC_type_BGRA;
    video.frame_rate_N = configuredFps_ * 1000;
    video.frame_rate_D = 1000;
    video.picture_aspect_ratio = static_cast<float>(width) / static_cast<float>((std::max)(1, height));
    video.frame_format_type = NDIlib_frame_format_type_progressive;
    // #1688 follow-up: the key carries its Program frame's media-clock time, exactly as
    // the fill does. A synthesized (send-time) timecode drifted the key against the
    // fill by up to the pending frames sent in a catch-up burst after a stall.
    video.timecode = ndiTimecodeFromSteady100ns(frame.timelineTimestamp100ns);
    video.p_data = keyFrameHold_->data();
    video.line_stride_in_bytes = width * 4;
    video.p_metadata = nullptr;
    video.timestamp = 0;
    api_.send_video(sendInstance_, &video);
    lastSubmittedVideoBytes_ = static_cast<std::int64_t>(video.line_stride_in_bytes) * height;
    videoSourceDetail_ = frame.graphicsKeyStale ? "graphics-key-transparent-stale" : "graphics-key-bgra-straight-alpha";
  }

  // The program-audio tap is interleaved float; NDI audio_frame_v2 is planar.
  void submitProgramAudio(const std::vector<float>& pcm, int channels, int sampleRate, int64_t timeline100ns) {
    const int outChannels = 2;
    const int samplesPerChannel = static_cast<int>(pcm.size() / static_cast<size_t>(channels));
    if (samplesPerChannel <= 0) return;
    audioBuffer_.assign(static_cast<size_t>(samplesPerChannel) * static_cast<size_t>(outChannels), 0.0f);
    for (int i = 0; i < samplesPerChannel; ++i) {
      const float left = pcm[static_cast<size_t>(i) * static_cast<size_t>(channels)];
      const float right = channels == 1 ? left : pcm[static_cast<size_t>(i) * static_cast<size_t>(channels) + 1];
      audioBuffer_[static_cast<size_t>(i)] = left;
      audioBuffer_[static_cast<size_t>(samplesPerChannel) + static_cast<size_t>(i)] = right;
    }
    NDIlib_audio_frame_v2_t audio{};
    audio.sample_rate = sampleRate > 0 ? sampleRate : 48000;
    audio.no_channels = outChannels;
    audio.no_samples = samplesPerChannel;
    audio.timecode = ndiTimecodeFromSteady100ns(timeline100ns);  // #1683
    audio.p_data = audioBuffer_.data();
    audio.channel_stride_in_bytes = samplesPerChannel * static_cast<int>(sizeof(float));
    audio.p_metadata = nullptr;
    audio.timestamp = 0;
    api_.send_audio(sendInstance_, &audio);
  }

  void refreshConnectionCount() {
    if (api_.get_no_connections && sendInstance_) {
      connectionCount_ = api_.get_no_connections(sendInstance_, 0);
    }
  }

  void destroySender() {
    if (sendInstance_ && api_.send_destroy) {
      api_.send_destroy(sendInstance_);
    }
    sendInstance_ = nullptr;
    activeSourceName_.clear();
    activeGroup_.clear();
    connectionCount_ = 0;
  }

  OutputSenderSession snapshot() const {
    OutputSenderSession session;
    if (!sender_.senderId.empty()) {
      OutputSender sender = sender_;
      // Surface the live receiver count via retryCount-adjacent fields would be
      // wrong; instead encode it into runtimeDetail so the snapshot carries the
      // real connection counter without a protocol change.
      sender.runtimeDetail = runtimeDetail_ + " connections=" + std::to_string(connectionCount_) +
                             " program=\"" + configuredProgramName_ + "\"" +
                             " groups=\"" + (sendInstance_ ? activeGroup_ : configuredGroup_) + "\"" +
                             " instance=" + std::to_string(sendCreateCount_) +
                             " video=" + videoSourceDetail_;
      session.senders.push_back(sender);
      if (sender.status == "live" || sender.status == "warning" || sender.status == "starting") {
        session.activeSenderCount = 1;
      }
      if (!sender.warning.empty()) {
        session.warnings.push_back(sender.warning);
      }
      session.status = sender.status == "failed" ? "failed"
                       : !sender.warning.empty() || sender.status == "warning" ? "warning"
                       : session.activeSenderCount > 0 ? "live"
                                                       : "idle";
    }
    return session;
  }

  NdiSendClocking clocking_;
  RuntimeProbe runtimeProbe_;
  std::string runtimeDetail_;
  bool runtimeAvailable_ = false;
  LibraryHandle library_ = nullptr;
  NdiApi api_;
  bool ndiInitialized_ = false;
  NDIlib_send_instance_t sendInstance_ = nullptr;
  std::string configuredSourceName_;
  std::string configuredProgramName_;
  std::string configuredSourceNameError_;
  std::string activeSourceName_;
  std::string configuredGroup_;  // #763: operator NDI group(s), "" = libNDI default
  std::string activeGroup_;      // group(s) the live NDIlib_send instance was created with
  int sendCreateCount_ = 0;      // NDIlib_send_create calls this adapter made (recreate evidence)
  int configuredFps_ = 30;
  std::int64_t lastSubmittedVideoBytes_ = 0;
  int connectionCount_ = 0;
  std::vector<uint8_t> uyvyBuffer_;
  // Which program source the last frame came from. Surfaced in the snapshot so
  // a fallback to the 320x180 preview is visible instead of silently shipping a
  // postage stamp to every receiver.
  std::string videoSourceDetail_ = "none";
  std::vector<float> audioBuffer_;
  OutputSender sender_;
  NdiSenderRole role_ = NdiSenderRole::Program;
  std::string destination_ = "ndi";  // the destination id this instance answers to
  std::shared_ptr<const std::vector<uint8_t>> keyFrameHold_;
};

std::unique_ptr<IOutputSender> createNdiSender(NdiSenderRole role,
                                               const std::vector<std::string>& candidates = ndiLibraryCandidates()) {
  // REQUIRES DEV MACHINE: a real NDI sender needs the libNDI runtime. We
  // runtime-probe the shared library (mirrors the RTMP FFmpeg-probe approach);
  // when it is absent we return a sender that reports a clear runtime-missing
  // warning rather than nullptr, so the operator sees why NDI is unavailable.
  RuntimeProbe probe;
  LibraryHandle library = openNdiLibrary(probe, candidates);
  NdiApi api;
  if (library && !resolveNdiApi(library, api)) {
    probe.available = false;
    probe.detail = "incomplete:libNDI symbol set";
    probe.candidates.push_back({"NDIlib_send_*", "unavailable", "required v5 send entrypoints not resolved"});
  }
  return std::make_unique<NdiOutputSender>(std::move(probe), library, api, role);
}

std::unique_ptr<IOutputSender> createNdiSenderWithApi(const NdiApi& api, bool graphicsKey, NdiSendClocking clocking) {
  RuntimeProbe probe;
  probe.available = api.complete();
  probe.detail = "available:test-entrypoints";
  return std::make_unique<NdiOutputSender>(std::move(probe), nullptr, api,
      graphicsKey ? NdiSenderRole::GraphicsKey : NdiSenderRole::Program, clocking);
}

#endif  // dev gate

}  // namespace

std::unique_ptr<IOutputSender> createNdiOutputSender() {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT
  return createNdiSender(NdiSenderRole::Program);
#else
  return nullptr;
#endif
}

std::unique_ptr<IOutputSender> createNdiOutputSenderWithCandidatesForTest(std::vector<std::string> candidates) {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT
  return createNdiSender(NdiSenderRole::Program, candidates);
#else
  (void)candidates;
  return nullptr;
#endif
}

std::unique_ptr<IOutputSender> createNdiOutputSenderWithApiForTest(const NdiSendApi& api, bool graphicsKey,
                                                                   NdiSendClocking clocking) {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT
  return createNdiSenderWithApi(api, graphicsKey, clocking);
#else
  (void)api; (void)graphicsKey; (void)clocking;
  return nullptr;
#endif
}

std::unique_ptr<IOutputSender> createNdiGraphicsKeyOutputSender() {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_NDI_OUTPUT
  return createNdiSender(NdiSenderRole::GraphicsKey);
#else
  return nullptr;
#endif
}

}  // namespace corevideo::modules
