#include "core/FrameAllocation.h"
#include "core/BoundedAsyncLog.h"
#include "modules/Interfaces.h"
#include "modules/MediaAudioProxyCache.h"
#include "modules/StillMediaFrameCache.h"
#include "modules/MediaFrameReadStep.h"
#include "modules/MediaGpuVideoFrames.h"
#include "modules/MediaPlaybackTimeline.h"
#include "modules/MediaSoftwareDecodeSize.h"
#include "modules/MediaVideoPresentation.h"
#include "modules/Mp4EditList.h"

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace corevideo::modules {
namespace {

// A clip's video and audio each have their own source reader, and each reader
// reads ONE stream. A source reader selects every stream of the file by
// default and queues the samples of a selected stream that is never read,
// without bound (#1602). Float PCM in MP4 is one sample per audio frame, so
// the video reader of such a clip queued 48000 samples a second (+34 MB/s of
// private memory); the audio reader of an AAC clip queued the clip's video
// (+4 MB/s). The growing queues slowed every Media Foundation reader in the
// process: other clips' decoders took up to 1.8 s to deliver their first frame
// after a loop seek, longer each loop. Deselect every stream but the one this
// reader serves; a missing stream is then reported by the SetCurrentMediaType
// that follows (MF_E_INVALIDSTREAMNUMBER), so that case is not logged here.
// Any other failure means the unbounded queue may be back: one line per clip
// and stream, never per open (a CPU loop reopens its reader every pass).
void selectOnlyStream(IMFSourceReader* reader, DWORD stream, const std::string& file) {
  const HRESULT deselected = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
  const HRESULT selected = reader->SetStreamSelection(stream, TRUE);
  const bool selectFailed = FAILED(selected) && selected != MF_E_INVALIDSTREAMNUMBER;
  if (SUCCEEDED(deselected) && !selectFailed) return;
  const bool video = stream == static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
  static std::mutex loggedMutex;
  static std::set<std::string> logged;
  {
    std::lock_guard<std::mutex> lock(loggedMutex);
    if (!logged.insert(file + (video ? "|video" : "|audio")).second) return;
  }
  ::corevideo::core::nativeLogf(
      "[media-decoder] %s: the %s reader could not select only its own stream (deselect hr=0x%08lx, select "
      "hr=0x%08lx); unread streams may queue without bound (#1602)\n",
      file.c_str(), video ? "video" : "audio", static_cast<unsigned long>(deselected),
      static_cast<unsigned long>(selected));
}


template <typename T>
class ComPtrLite {
 public:
  ComPtrLite() = default;
  ~ComPtrLite() { reset(); }
  ComPtrLite(const ComPtrLite&) = delete;
  ComPtrLite& operator=(const ComPtrLite&) = delete;
  ComPtrLite(ComPtrLite&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
  ComPtrLite& operator=(ComPtrLite&& other) noexcept {
    if (this != &other) {
      reset();
      value_ = std::exchange(other.value_, nullptr);
    }
    return *this;
  }
  T* get() const { return value_; }
  T** put() {
    reset();
    return &value_;
  }
  T* operator->() const { return value_; }
  explicit operator bool() const { return value_ != nullptr; }

 private:
  void reset() {
    if (value_) {
      value_->Release();
      value_ = nullptr;
    }
  }
  T* value_ = nullptr;
};

// One outstanding request and one retained result per reader. The callback
// owns no adapter pointer, so a retired generation cannot touch its successor.
class MediaReadCallback final : public IMFSourceReaderCallback {
 public:
  explicit MediaReadCallback(std::function<void()> wake) : wake_(std::move(wake)) {}
  STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFSourceReaderCallback)) {
      *out = static_cast<IMFSourceReaderCallback*>(this); AddRef(); return S_OK;
    }
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
  STDMETHODIMP_(ULONG) Release() override { const auto count = --references_; if (!count) delete this; return count; }
  STDMETHODIMP OnReadSample(HRESULT status, DWORD, DWORD flags, LONGLONG pts, IMFSample* sample) override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (retired_) return S_OK;
      pending_ = false; ready_ = true; status_ = status; flags_ = flags; pts_ = pts;
      if (sample) sample->AddRef();
      *sample_.put() = sample;
    }
    if (wake_) wake_(); // No callback mutex held across the worker notification.
    return S_OK;
  }
  STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
  STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
  void cancel() { std::lock_guard<std::mutex> lock(mutex_); retired_ = true; sample_ = {}; }
  HRESULT take(IMFSourceReader* reader, DWORD stream, DWORD* flags, LONGLONG* pts, IMFSample** sample) {
    HRESULT deliveredStatus = S_FALSE;
    bool delivered = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (retired_) return MF_E_SHUTDOWN;
      if (ready_) {
        ready_ = false; *flags = flags_; *pts = pts_;
        if (sample_) { sample_->AddRef(); *sample = sample_.get(); sample_ = {}; }
        delivered = true; deliveredStatus = status_;
        if (FAILED(status_) || (flags_ & MF_SOURCE_READERF_ENDOFSTREAM)) return status_;
      } else if (pending_) return S_FALSE;
      pending_ = true;
    }
    // Prime the next async request before the caller converts/copies this
    // sample. Waiting for another worker iteration serializes decode with
    // polling sleep and can reduce a60fps source to~54fps under load.
    const auto status = reader->ReadSample(stream, 0, nullptr, nullptr, nullptr, nullptr);
    if (FAILED(status)) {
      std::lock_guard<std::mutex> lock(mutex_);
      pending_ = false;
      if (delivered && !ready_) { ready_ = true; status_ = status; flags_ = 0; sample_ = {}; }
    }
    return delivered ? deliveredStatus : (FAILED(status) ? status : S_FALSE);
  }

 private:
  std::function<void()> wake_;
  std::atomic<ULONG> references_{1};
  std::mutex mutex_;
  bool ready_ = false, pending_ = false, retired_ = false;
  HRESULT status_ = S_OK;
  DWORD flags_ = 0;
  LONGLONG pts_ = 0;
  ComPtrLite<IMFSample> sample_;
};

std::wstring widenUtf8(const std::string& value) {
  if (value.empty()) {
    return {};
  }
  const int count = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr, 0);
  if (count <= 0) {
    return {};
  }
  // `count` includes the trailing NUL. Allocate it before asking Win32 to
  // write `count` wchar_t values, then remove it from the C++ string. The old
  // count-1 allocation was a one-wchar heap overwrite on every media path.
  std::wstring result(static_cast<size_t>(count), L'\0');
  if (MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, result.data(), count) <= 0) {
    return {};
  }
  result.pop_back();
  return result;
}

std::string lowercaseAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return value;
}

// Path normalization + still classification are shared with the still-media
// cache (StillMediaFrameCache.h: normalizeMediaAssetPath / isStillImagePath /
// isStillImageMediaAsset) so both sides key and classify files identically.
std::string normalizeMediaPath(std::string path) {
  return normalizeMediaAssetPath(std::move(path));
}

std::string mediaFrameSourceId(const MediaDecodeRequest& request) {
  return request.sourceId.empty() ? "media:" + request.assetId : request.sourceId;
}

std::wstring quoteWindowsArgument(const std::wstring& value) {
  return L"\"" + value + L"\"";
}

// #473. Resolution used to be silent, so "no ffmpeg process was ever spawned"
// could not be separated from "ffmpeg was never found". `source` names which of
// the three rules answered, so a support bundle settles that in one line.
std::wstring ffmpegExecutablePath(const char** source = nullptr) {
  const auto fromDirectory = [](const char* variable) -> std::wstring {
    const char* value = std::getenv(variable);
    if (!value || !*value) {
      return {};
    }
    const auto candidate = std::filesystem::path(value) / L"ffmpeg.exe";
    std::error_code error;
    return std::filesystem::exists(candidate, error) ? candidate.wstring() : std::wstring{};
  };
  if (auto configured = fromDirectory("COREVIDEO_FFMPEG_BIN_DIR"); !configured.empty()) {
    if (source) *source = "COREVIDEO_FFMPEG_BIN_DIR";
    return configured;
  }
  if (auto configured = fromDirectory("FFMPEG_BIN_DIR"); !configured.empty()) {
    if (source) *source = "FFMPEG_BIN_DIR";
    return configured;
  }

  wchar_t found[MAX_PATH]{};
  const DWORD length = SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, found, nullptr);
  if (length > 0 && length < MAX_PATH) {
    if (source) *source = "SearchPath";
    return std::wstring(found, length);
  }
  if (source) *source = "none";
  return {};
}

// A wide path in a narrow log line. Lossy on purpose (a media path is evidence,
// not content) and never throws: this only ever runs on a failure path.
inline std::string narrowForLog(const std::wstring& value) {
  std::string out;
  out.reserve(value.size());
  for (const wchar_t c : value) out.push_back(c < 128 ? static_cast<char>(c) : '?');
  return out;
}

// The last few lines FFmpeg wrote. This is the evidence the placeholder class
// was missing: with -loglevel error FFmpeg says exactly why in one line, and
// that line used to go to NUL.
std::string readFfmpegStderrTail(const std::wstring& stderrPath) {
  if (stderrPath.empty()) return {};
  HANDLE file = CreateFileW(stderrPath.c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  LARGE_INTEGER size{};
  std::string text;
  if (GetFileSizeEx(file, &size) && size.QuadPart > 0) {
    // Bounded: a decoder that fails every frame must not put a megabyte of
    // repeats into a log the support bundle has to carry.
    constexpr LONGLONG kMaxTail = 2048;
    const LONGLONG offset = size.QuadPart > kMaxTail ? size.QuadPart - kMaxTail : 0;
    LARGE_INTEGER move{};
    move.QuadPart = offset;
    if (SetFilePointerEx(file, move, nullptr, FILE_BEGIN)) {
      text.resize(static_cast<std::size_t>(size.QuadPart - offset));
      DWORD read = 0;
      if (!ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) read = 0;
      text.resize(read);
    }
  }
  CloseHandle(file);
  // One log line: collapse newlines, drop control bytes.
  for (auto& c : text) {
    if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    else if (static_cast<unsigned char>(c) < 0x20) c = '?';
  }
  const auto first = text.find_first_not_of(' ');
  const auto last = text.find_last_not_of(' ');
  return first == std::string::npos ? std::string{} : text.substr(first, last - first + 1);
}

// Media Foundation does not decode common production MOV profiles such as
// Apple ProRes HQ/4444. This worker is a compatibility decoder behind the same
// IMediaDecoder boundary: FFmpeg performs the codec + BT.709 range conversion
// off the render thread and publishes only the latest BGRA frame, at the
// clip's own size capped at the canvas (#1670; it was a fixed 1920x1080, so a
// 4K clip on a 4K canvas was upscaled 2x). `size` comes from
// mediaSoftwareDecodeSize(); the frame size is fixed for the decoder's life.
class FfmpegVideoDecoder {
 public:
  ~FfmpegVideoDecoder() { stop(); }
  FfmpegVideoDecoder(const FfmpegVideoDecoder&) = delete;
  FfmpegVideoDecoder& operator=(const FfmpegVideoDecoder&) = delete;

  // `start100ns` > 0 seeks the input before decoding (resume after a pause:
  // FFmpeg paces itself with -re and cannot be paused, so a paused clip's
  // decoder is stopped and a new one starts at the frozen clock position).
  static std::unique_ptr<FfmpegVideoDecoder> start(const std::string& path,
                                                   bool posterFrame,
                                                   bool loop,
                                                   const MediaSoftwareDecodeSize& size,
                                                   const std::string& filter,
                                                   std::string& error,
                                                   int64_t start100ns = 0) {
    auto decoder = std::unique_ptr<FfmpegVideoDecoder>(new FfmpegVideoDecoder(size));
    if (!decoder->launch(path, posterFrame, loop, start100ns, filter, error)) {
      return nullptr;
    }
    return decoder;
  }

  int width() const { return width_; }
  int height() const { return height_; }

  bool latest(std::shared_ptr<std::vector<std::uint8_t>>& pixels,
              std::int64_t& frameId, bool& ended) const {
    std::lock_guard<std::mutex> lock(mutex_);
    pixels = latestPixels_;
    frameId = latestFrameId_;
    ended = ended_;
    return static_cast<bool>(pixels);
  }

 private:
  explicit FfmpegVideoDecoder(const MediaSoftwareDecodeSize& size)
      : width_((std::max)(1, size.width)), height_((std::max)(1, size.height)) {}

  // #473. A per-decoder temp file for FFmpeg's stderr. Named by pid + a counter
  // so two decoders never share one, and deleted when the decoder stops.
  static std::wstring makeFfmpegStderrPath() {
    wchar_t directory[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, directory);
    if (length == 0 || length >= MAX_PATH) return {};
    static std::atomic<unsigned> counter{0};
    return std::wstring(directory, length) + L"corevideo-ffmpeg-" +
           std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(counter.fetch_add(1)) + L".log";
  }

  std::string stderrTail() const { return readFfmpegStderrTail(stderrPath_); }

  bool launch(const std::string& path, bool posterFrame, bool loop, int64_t start100ns, const std::string& filter,
              std::string& error) {
    const char* source = "none";
    const auto executable = ffmpegExecutablePath(&source);
    if (executable.empty()) {
      error = "FFmpeg was not found in the configured runtime or PATH.";
      ::corevideo::core::nativeLogf(
          "[media-decoder] ffmpeg NOT FOUND (COREVIDEO_FFMPEG_BIN_DIR, FFMPEG_BIN_DIR, then SearchPath all missed)"
          " for %s\n", path.c_str());
      return false;
    }

    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childOutputRead = nullptr;
    HANDLE childOutputWrite = nullptr;
    if (!CreatePipe(&childOutputRead, &childOutputWrite, &security, 0) ||
        !SetHandleInformation(childOutputRead, HANDLE_FLAG_INHERIT, 0)) {
      if (childOutputRead) CloseHandle(childOutputRead);
      if (childOutputWrite) CloseHandle(childOutputWrite);
      error = "Could not create the FFmpeg video pipe.";
      return false;
    }

    // #473. This used to be NUL. FFmpeg's own stderr is the one thing that says
    // WHY a decode died, and discarding it is what made a ProRes source render a
    // placeholder for a whole session with nothing in the log. Same lesson the
    // SRT sender already carries: read FFmpeg's stderr before theorising.
    // A temp file, not the stdout pipe: the stdout pipe carries raw BGRA frames
    // and a stderr line spliced into it would corrupt a frame.
    stderrPath_ = makeFfmpegStderrPath();
    HANDLE nullOutput = stderrPath_.empty() ? INVALID_HANDLE_VALUE :
        CreateFileW(stderrPath_.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &security, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = childOutputWrite;
    startup.hStdError = nullOutput != INVALID_HANDLE_VALUE ? nullOutput : childOutputWrite;

    // #1670: empty when the clip decodes at its own size (bgra conversion only).
    const std::wstring filterArgument =
        filter.empty() ? std::wstring{} : L" -vf " + quoteWindowsArgument(widenUtf8(filter));
    std::wstring seek;
    if (start100ns > 0) {
      // Integer formatting: a float printf is locale-dependent and a decimal
      // comma would hand FFmpeg an unparseable position.
      const long long ms = static_cast<long long>(start100ns / 10000);
      wchar_t seconds[48]{};
      swprintf(seconds, 48, L" -ss %lld.%03lld", ms / 1000, ms % 1000);
      seek = seconds;
    }
    std::wstring command = quoteWindowsArgument(executable) +
        L" -nostdin -hide_banner -loglevel error" +
        (loop && !posterFrame ? L" -stream_loop -1" : L"") + seek +
        L" -re -i " + quoteWindowsArgument(widenUtf8(path)) +
        L" -map 0:v:0 -an -sn -dn" + filterArgument +
        (posterFrame ? L" -frames:v 1" : L"") +
        L" -pix_fmt bgra -f rawvideo pipe:1";
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(
        executable.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(childOutputWrite);
    if (nullOutput != INVALID_HANDLE_VALUE) {
      CloseHandle(nullOutput);
    }
    if (!created) {
      const DWORD lastError = GetLastError();
      CloseHandle(childOutputRead);
      error = "FFmpeg could not be started (Win32 " + std::to_string(lastError) + ").";
      ::corevideo::core::nativeLogf(
          "[media-decoder] ffmpeg SPAWN FAILED win32=%lu exe=%s (via %s) for %s\n",
          lastError, narrowForLog(executable).c_str(), source, path.c_str());
      return false;
    }
    ::corevideo::core::nativeLogf(
        "[media-decoder] ffmpeg started pid=%lu exe=%s (via %s) poster=%d loop=%d size=%dx%d for %s\n",
        process.dwProcessId, narrowForLog(executable).c_str(), source,
        posterFrame ? 1 : 0, loop ? 1 : 0, width_, height_, path.c_str());
    mediaPath_ = path;

    CloseHandle(process.hThread);
    process_ = process.hProcess;
    outputRead_ = childOutputRead;
    reader_ = std::thread([this] { readLoop(); });
    return true;
  }

  void readLoop() {
    const std::size_t frameBytes =
        static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4u;
    const auto readPipe = [this](std::uint8_t* destination, std::size_t wanted) -> std::size_t {
      if (stopRequested_.load(std::memory_order_acquire)) return 0;
      DWORD read = 0;
      return ReadFile(outputRead_, destination, static_cast<DWORD>(wanted), &read, nullptr) ? read : 0;
    };
    std::uint64_t droppedFrames = 0;
    auto lastDropLog = std::chrono::steady_clock::time_point{};
    MediaFrameRecycler recycler;
    while (!stopRequested_.load(std::memory_order_acquire)) {
      MediaFrameBuffer frame;
      const auto result = readMediaFrame(
          frameBytes, readPipe, [&recycler](std::size_t bytes) { return recycler.take(bytes); }, frame);
      if (result == MediaFrameReadResult::Dropped) {
        // #728. The machine could not give us one frame buffer. The clip holds its
        // last picture and the core stays up; this used to terminate the process.
        ++droppedFrames;
        const auto now = std::chrono::steady_clock::now();
        if (droppedFrames == 1 || now - lastDropLog >= std::chrono::seconds(5)) {
          lastDropLog = now;
          ::corevideo::core::nativeLogf(
              "[media-decoder] OUT OF MEMORY: could not allocate a %zu-byte frame for %s; "
              "holding the last frame (dropped=%llu)\n",
              frameBytes, mediaPath_.c_str(), static_cast<unsigned long long>(droppedFrames));
        }
        continue;
      }
      if (result == MediaFrameReadResult::Ended) {
        // #473. The silent-placeholder path. FFmpeg was spawned successfully and
        // then stopped producing â€” a bad argument, an unreadable file, a missing
        // DLL. Before, launch() had already returned true and NOTHING was ever
        // reported: the source simply showed a placeholder for the rest of the
        // session. Report it once, with the child's exit code and its own last
        // words. Once, not per attempt: the loop is about to end anyway, and a
        // decoder that dies at startup must not be able to flood the log.
        reportEarlyExit();
        break;
      }
      MediaFrameBuffer retired;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        retired = std::move(latestPixels_);
        latestPixels_ = std::move(frame);
        ++latestFrameId_;
      }
      // Nobody can newly take `retired` now (readers copy latestPixels_ under mutex_), so
      // once the holders it already has let go, the recycler is its only owner.
      recycler.offer(std::move(retired));
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ended_ = !stopRequested_.load(std::memory_order_acquire);
  }

  // #473. Called from the reader thread the moment FFmpeg stops delivering whole
  // frames. Only reports a death the operator did NOT ask for: a decoder we are
  // tearing down (stop(), a pause, a resume) is expected to stop.
  void reportEarlyExit() {
    if (stopRequested_.load(std::memory_order_acquire)) return;
    if (earlyExitReported_.exchange(true)) return;
    DWORD exitCode = 0;
    const bool haveExit = process_ && GetExitCodeProcess(process_, &exitCode);
    const std::string exitText = !haveExit ? "unknown"
        : exitCode == STILL_ACTIVE ? "still-running"
                                   : std::to_string(exitCode);
    const auto tail = stderrTail();
    ::corevideo::core::nativeLogf(
        "[media-decoder] ffmpeg STOPPED DELIVERING exit=%s for %s%s%s\n",
        exitText.c_str(), mediaPath_.c_str(),
        tail.empty() ? " (ffmpeg said nothing)" : " ffmpeg: ", tail.c_str());
  }

  void stop() {
    stopRequested_.store(true, std::memory_order_release);
    if (process_) {
      DWORD exitCode = 0;
      if (GetExitCodeProcess(process_, &exitCode) && exitCode == STILL_ACTIVE) {
        TerminateProcess(process_, 0);
      }
    }
    if (reader_.joinable()) {
      reader_.join();
    }
    if (outputRead_) {
      CloseHandle(outputRead_);
      outputRead_ = nullptr;
    }
    if (process_) {
      CloseHandle(process_);
      process_ = nullptr;
    }
    if (!stderrPath_.empty()) {
      DeleteFileW(stderrPath_.c_str());
      stderrPath_.clear();
    }
  }

  const int width_;
  const int height_;
  mutable std::mutex mutex_;
  std::shared_ptr<std::vector<std::uint8_t>> latestPixels_;
  std::int64_t latestFrameId_ = 0;
  bool ended_ = false;
  std::atomic<bool> stopRequested_{false};
  HANDLE process_ = nullptr;
  HANDLE outputRead_ = nullptr;
  std::thread reader_;
  // #473 evidence: where FFmpeg's own words go, and which asset it was decoding.
  std::wstring stderrPath_;
  std::string mediaPath_;
  std::atomic<bool> earlyExitReported_{false};
};

// #1577. The audio proxy's converter: the clip's first audio track, decoded by
// FFmpeg (which applies the container's edit list, and aresample first_pts=0
// pads a delayed track's lead with silence so sample 0 is presentation 0) into
// a 48 kHz float WAV that the Media Foundation audio reader plays. The channel
// layout is kept: the reader maps it to stereo exactly as it does for a clip it
// decodes itself (FFmpeg's own mono upmix is 3 dB lower: measured 0.088 vs the
// AAC path's unity copy).
// Runs on MediaAudioProxyCache's worker, never on a media worker.
MediaAudioProxyConversion convertAudioWithFfmpeg(const std::string& source,
                                                 const std::filesystem::path& destination,
                                                 const std::atomic<bool>& cancelled) {
  MediaAudioProxyConversion result;
  const char* resolvedVia = "none";
  const auto executable = ffmpegExecutablePath(&resolvedVia);
  if (executable.empty()) {
    result.error = "FFmpeg was not found (COREVIDEO_FFMPEG_BIN_DIR, FFMPEG_BIN_DIR, then PATH)";
    return result;
  }
  // Every converter child lives in one kill-on-close job: a core that exits or
  // crashes mid-conversion takes its FFmpeg with it.
  static HANDLE job = [] {
    HANDLE created = CreateJobObjectW(nullptr, nullptr);
    if (created) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    return created;
  }();

  wchar_t directory[MAX_PATH]{};
  const DWORD directoryLength = GetTempPathW(MAX_PATH, directory);
  static std::atomic<unsigned> counter{0};
  const std::wstring stderrPath = directoryLength == 0 || directoryLength >= MAX_PATH ? std::wstring{} :
      std::wstring(directory, directoryLength) + L"corevideo-ffmpeg-audio-" + std::to_wstring(GetCurrentProcessId()) +
      L"-" + std::to_wstring(counter.fetch_add(1)) + L".log";
  SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE log = stderrPath.empty() ? INVALID_HANDLE_VALUE :
      CreateFileW(stderrPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                  CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = nullptr;
  startup.hStdOutput = log != INVALID_HANDLE_VALUE ? log : nullptr;
  startup.hStdError = startup.hStdOutput;
  std::wstring command = quoteWindowsArgument(executable) +
      L" -nostdin -hide_banner -loglevel error -y -i " + quoteWindowsArgument(widenUtf8(source)) +
      L" -map 0:a:0 -vn -sn -dn -af aresample=first_pts=0 -ar 48000 -c:a pcm_f32le -f wav " +
      quoteWindowsArgument(destination.wstring());
  std::vector<wchar_t> mutableCommand(command.begin(), command.end());
  mutableCommand.push_back(L'\0');
  PROCESS_INFORMATION process{};
  const BOOL created = CreateProcessW(executable.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &process);
  if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
  const auto cleanupLog = [&] { if (!stderrPath.empty()) DeleteFileW(stderrPath.c_str()); };
  if (!created) {
    result.error = "FFmpeg could not be started (Win32 " + std::to_string(GetLastError()) + ")";
    cleanupLog();
    return result;
  }
  if (job) AssignProcessToJobObject(job, process.hProcess);
  ResumeThread(process.hThread);
  CloseHandle(process.hThread);
  ::corevideo::core::nativeLogf("[media-audio] ffmpeg started pid=%lu exe=%s (via %s)\n", process.dwProcessId,
                                narrowForLog(executable).c_str(), resolvedVia);
  bool stopped = false;
  while (WaitForSingleObject(process.hProcess, 100) == WAIT_TIMEOUT) {
    if (cancelled.load()) {
      TerminateProcess(process.hProcess, 1);
      WaitForSingleObject(process.hProcess, INFINITE);
      stopped = true;
      break;
    }
  }
  DWORD exitCode = 1;
  GetExitCodeProcess(process.hProcess, &exitCode);
  CloseHandle(process.hProcess);
  const auto tail = readFfmpegStderrTail(stderrPath);
  cleanupLog();
  if (stopped) {
    result.error = "stopped";
  } else if (exitCode == 0) {
    result.outcome = MediaAudioProxyConversion::Outcome::Converted;
  } else if (tail.find("matches no streams") != std::string::npos) {
    result.outcome = MediaAudioProxyConversion::Outcome::NoAudio;  // -map 0:a:0 found no audio track
  } else {
    result.error = "FFmpeg exit " + std::to_string(exitCode) + (tail.empty() ? " (FFmpeg said nothing)" : ": " + tail);
  }
  return result;
}

// One cache and one conversion worker for the process; every decoder shares
// it. Never destroyed: a conversion still running at exit dies with the job.
MediaAudioProxyCache& audioProxyCache() {
  static auto* cache = new MediaAudioProxyCache(convertAudioWithFfmpeg);
  return *cache;
}

bool copyWicImageToFrame(IWICImagingFactory* factory, const std::string& path, VideoFrame& frame) {
  if (!factory) {
    return false;
  }
  ComPtrLite<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromFilename(
          widenUtf8(path).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put()))) {
    return false;
  }
  ComPtrLite<IWICBitmapFrameDecode> sourceFrame;
  if (FAILED(decoder->GetFrame(0, sourceFrame.put()))) {
    return false;
  }
  UINT width = 0;
  UINT height = 0;
  if (FAILED(sourceFrame->GetSize(&width, &height)) || width == 0 || height == 0) {
    return false;
  }
  ComPtrLite<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(converter.put()))) {
    return false;
  }
  if (FAILED(converter->Initialize(
          sourceFrame.get(),
          GUID_WICPixelFormat32bppBGRA,
          WICBitmapDitherTypeNone,
          nullptr,
          0.f,
          WICBitmapPaletteTypeCustom))) {
    return false;
  }
  const int stride = static_cast<int>(width) * 4;
  static core::FrameAllocationFailures allocationFailures("media-still-wic");
  const size_t imageBytes = static_cast<size_t>(stride) * static_cast<size_t>(height);
  auto pixels = core::tryMakeFrameBuffer(imageBytes);
  if (!pixels) {
    allocationFailures.note(imageBytes);  // #728: a failed decode, not a dead core
    return false;
  }
  if (FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(pixels->size()), pixels->data()))) {
    return false;
  }
  frame.pixelWidth = static_cast<int>(width);
  frame.pixelHeight = static_cast<int>(height);
  frame.width = frame.pixelWidth;
  frame.height = frame.pixelHeight;
  frame.naturalWidth = frame.pixelWidth;
  frame.naturalHeight = frame.pixelHeight;
  frame.pixelStride = stride;
  frame.pixels = std::move(pixels);
  return true;
}

class MediaFoundationMediaFrameSource final : public IMediaDecoder, public IMediaVideoPrefetch {
 public:
  MediaFoundationMediaFrameSource() {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    comInitialized_ = SUCCEEDED(co);
    mfStarted_ = SUCCEEDED(MFStartup(MF_VERSION));
    if (comInitialized_) {
      CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wicFactory_.put()));
    }
  }

  ~MediaFoundationMediaFrameSource() override {
    for (auto& [id, state] : states_) cancelReaders(state);
    states_.clear();
    gpuFrames_.reset();  // its device manager before Media Foundation shuts down
    wicFactory_ = {};
    if (mfStarted_) {
      MFShutdown();
    }
    if (comInitialized_) {
      CoUninitialize();
    }
  }

  void setMediaWakeCallback(std::function<void()> callback) override { mediaWake_ = std::move(callback); }

  // #535 slice 3b transport telemetry. One MediaTransports entry owns ONE of
  // these and hands it exactly one clip, so `states_` holds exactly one asset
  // in the owned configuration and "the active state" is unambiguous. Any
  // other size (a direct caller driving several clips through one decoder)
  // has no single answer, and -1 says so rather than naming an arbitrary one.
  int64_t playbackPositionMs() const override {
    if (states_.size() != 1) return -1;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto& state = states_.begin()->second;
    auto elapsed = state.clock.elapsed100ns(nowMs * 10000);
    if (elapsed < 0) elapsed = 0;
    // THE CLOCK IS WALL TIME, THE POSITION IS A PLACE IN THE MEDIA. The raw
    // elapsed time runs past the end of a finished clip (measured 3398 ms on a
    // 3000 ms asset) and grows without bound for a loop, and this number is
    // published in `mediaSources[]` and bound on the shell. Wrap it for a loop
    // and clamp it for a clip so it always means what its name says. With no
    // known duration there is nothing to clamp against and the raw elapsed
    // time is the honest answer.
    const auto duration = state.mediaDuration100ns;
    if (duration > 0) elapsed = state.loop ? elapsed % duration : (std::min)(elapsed, duration);
    return elapsed / 10000;
  }
  int64_t mediaDurationMs() const override {
    if (states_.size() != 1) return -1;
    const auto duration = states_.begin()->second.mediaDuration100ns;
    return duration > 0 ? duration / 10000 : -1;
  }
  // Real EOS (see IMediaVideoPrefetch::mediaEnded). A loop never ends: the
  // adapter reopens it at EOS behind the last good frame, so `state.ended` is
  // a transient there and reporting it would freeze a background on air.
  bool mediaEnded() const override {
    if (states_.size() != 1) return false;
    const auto& state = states_.begin()->second;
    return state.ended && !state.loop;
  }
  // #1321. The audio reader is asynchronous: a poll with no sample ready
  // returns empty while the reader is still decoding, which is NOT the end of
  // the clip's audio. False while a reader is open and has not reported end
  // of stream. No reader (not opened yet, a failed open, or no audio track,
  // which sets audioEnded) has nothing to wait for: true, the old rule.
  bool mediaAudioEnded() const override {
    if (states_.size() != 1) return true;
    const auto& state = states_.begin()->second;
    // #1577: audio being converted is coming; it has not ended.
    if (state.audioStatus == MediaAudioStatus::Converting) return false;
    return state.audioEnded || !state.audioReader;
  }
  MediaAudioStatus mediaAudioStatus() const override {
    if (states_.size() != 1) return MediaAudioStatus::Unknown;
    return states_.begin()->second.audioStatus;
  }
  MediaVideoDecode mediaVideoDecode() const override {
    if (states_.size() != 1) return MediaVideoDecode::Unknown;
    return states_.begin()->second.videoDecode;
  }
  std::string mediaVideoDecodeReason() const override {
    if (states_.size() != 1) return {};
    return states_.begin()->second.videoDecodeReason;
  }
  // #1322. While cued, open the audio reader at the clip's start (the clock is
  // paused at 0, so openAudioReader does not seek) and buffer up to eight
  // windows, emitting nothing. A Media Foundation open is 95-250 ms; done
  // here, the Take is heard from its first sample. Failures stay silent here:
  // the playing poll retries the open and warns as before.
  void primeMediaAudio(const MediaDecodeRequest& request) override {
    constexpr int64_t kPrimeFrames = 8 * 960;
    if (request.playing || request.kind != "media-video" ||
        request.assetId.empty() || request.assetPath.empty()) return;
    const auto path = normalizeMediaPath(request.assetPath);
    if (isStillImagePath(path)) return;
    const auto found = states_.find(mediaFrameSourceId(request));
    if (found == states_.end()) return;
    auto& state = found->second;
    if (state.generationIdentity != path + (request.loop ? "|loop" : "|once")) return;
    if (state.wasPlaying || state.audioWasPlaying || state.audioEnded) return;
    if (!state.audioReader) {
      if (!openAudioReader(path, state)) { state.audioOpenFailed = true; warnings_.clear(); return; }
      state.audioOpenFailed = false;
      if (!state.audioReader) { warnings_.clear(); return; }  // no audio track: audioEnded is set
      state.audioPrimed = true;
    }
    for (int chunks = 0; chunks < 8 && !state.audioEnded &&
         state.audioWindows.bufferedThrough() < kPrimeFrames; ++chunks) {
      AudioFrame decoded;
      if (!readNextAudioFrame(request.assetId, state, 0, decoded)) break;
      state.audioWindows.append(state.decodedAudioPts, std::move(decoded.pcm));
    }
    warnings_.clear();
  }

  // Lossless cold cut: the first window is buffered from the clip start, or
  // there is no audio to wait for (no track and ended both set audioEnded; an
  // open that failed while cued sets audioOpenFailed). Nothing open yet is not
  // ready; more than one clip on this adapter cannot say, so it reads ready.
  bool mediaAudioReady() const override {
    if (states_.empty()) return false;
    if (states_.size() != 1) return true;
    const auto& state = states_.begin()->second;
    // A conversion in progress does not hold a Take: the clip goes on air
    // silent, shown as converting, and its audio joins when ready (#1577).
    return state.audioEnded || state.audioOpenFailed || state.audioStatus == MediaAudioStatus::Converting ||
           state.audioWindows.bufferedThrough() >= 960;
  }

  void syncMediaClock(const MediaDecodeRequest& request, int64_t nowMs) override {
    if (request.assetId.empty() || request.assetPath.empty()) return;
    if (request.kind == "media-video" && isStillImageMediaAsset(request.assetKind, request.assetPath)) return;
    (void)stateFor(request, nowMs); // Configures the clock with the clip's play state at nowMs.
  }

  std::vector<ScheduledMediaVideo> prefetchMediaVideo(
      const MediaDecodeRequest& request, int64_t nowMs) override {
    prefetchingVideo_ = true;
    const auto frames = pollMediaFrames(request, nowMs);
    prefetchingVideo_ = false;
    std::vector<ScheduledMediaVideo> result;
    for (const auto& frame : frames) {
      const auto found = states_.find(frame.participantId);
      if (found == states_.end()) continue;
      const auto& state = found->second;
      const auto due = state.wasPlaying && !state.ffmpegVideo && !state.imageLoaded
          ? state.clock.epoch100ns() + state.videoLoopOffset + state.decodedVideoPts : nowMs * 10000;
      result.push_back({frame, due});
    }
    return result;
  }

  std::vector<VideoFrame> pollMediaFrames(const MediaDecodeRequest& request, int64_t timestampMs) override {
    warnings_.clear();
    if (request.assetId.empty() || request.assetPath.empty()) return {};
    // Still-image ROUTE clips are served by MediaCore's StillMediaFrameCache
    // (decoded once on its background thread, injected into the frame set
    // before this poll) â€” decoding them here would repeat the work on the
    // render thread. Background stills keep the in-place WIC path.
    if (request.kind == "media-video" &&
        isStillImageMediaAsset(request.assetKind, request.assetPath)) {
      return {};
    }
    VideoFrame frame;
    frame.participantId = mediaFrameSourceId(request);
    frame.timestampMs = timestampMs;
    if (decodeLayer(request, timestampMs, frame) && frame.hasContent()) return {std::move(frame)};
    return {};
  }

  std::vector<AudioFrame> pollMediaAudioFrames(const MediaDecodeRequest& request, int64_t timestampMs) override {
    warnings_.clear();
    if (request.kind != "media-video" || request.assetId.empty() || request.assetPath.empty()) return {};
    if (!request.playing || isStillImagePath(normalizeMediaPath(request.assetPath))) return {};
    if (auto frame = decodeLayerAudio(request, timestampMs); frame.sampleCount > 0 && !frame.pcm.empty()) {
      return {std::move(frame)};
    }
    return {};
  }

  std::vector<std::string> warnings() const override { return warnings_; }

 private:
  struct AssetState {
    std::string path;
    bool imageLoaded = false;
    bool ended = false;
    bool wasPlaying = false;
    bool audioWasPlaying = false;
    bool loop = false;
    int64_t frameId = 0;
    // #1612 drill finding: GPU-decoded frames (#1590) carry an epoch and a capture
    // time like every other source, so Program source admission can prove (and hold)
    // them. Nonzero, assigned on the asset's first GPU frame.
    uint64_t gpuEpoch = 0;
    VideoFrame lastFrame;
    ComPtrLite<MediaReadCallback> videoCallback;
    ComPtrLite<IMFSourceReader> reader;
    std::unique_ptr<FfmpegVideoDecoder> ffmpegVideo;
    std::int64_t ffmpegPublishedFrameId = 0;
    // Published FFmpeg frame ids are base + the decoder's own count, so a
    // decoder restarted after a pause (or after a poster) keeps ids rising.
    std::int64_t ffmpegFrameIdBase = 0;
    bool ffmpegPoster = false;          // The running FFmpeg decoder emits exactly one frame.
    // #1670: the clip's coded size from the container (0 = unknown) and the
    // Program canvas from the request; the FFmpeg decode size follows from
    // both (mediaSoftwareDecodeSize), fixed per decoder start.
    int nativeWidth = 0, nativeHeight = 0;
    int canvasWidth = 0, canvasHeight = 0;
    int ffmpegCanvasWidth = 0, ffmpegCanvasHeight = 0;  // the canvas the running FFmpeg decoder was sized for
    bool ffmpegPosterStale = false;  // a Preview poster to decode again at a new canvas size
    bool ffmpegResumePending = false;   // Stopped for a pause; restart at the clock position on Play.
    // A failed resume RETRIES at the clock position (bounded, loud) and never
    // falls back to a fresh open, which would restart the clip from the top.
    int ffmpegResumeAttempts = 0;
    int64_t ffmpegResumeNextMs = 0;
    bool ffmpegResumeGaveUp = false;
    std::string ffmpegResumeError;
    int64_t mediaDuration100ns = 0;     // From Media Foundation's container parse, when it had one.
    std::string videoDecoderError;
    ComPtrLite<MediaReadCallback> audioCallback;
    ComPtrLite<IMFSourceReader> audioReader;
    bool audioEnded = false;
    bool audioOpenFailed = false;  // the cued prime could not open the audio reader (retried each pass)
    bool audioPrimed = false;  // opened while cued (#1322): kept by the first playing poll
    MediaPlaybackTimeline clock;
    MediaAudioWindows audioWindows;
    std::string generationIdentity;
    VideoFrame presentedFrame;
    bool videoPending = false;
    int64_t decodedVideoPts = 0, decodedVideoDuration = 0, videoLoopOffset = 0;
    int64_t decodedAudioPts = 0, audioLoopOffset = 0, audioEndPts = 0;
    // #1409: the container's edit list, which Media Foundation ignores. Read
    // once per identity (`state = {}` clears it) on the first reader open.
    Mp4EditTimings edits;
    bool editsRead = false;
    // #1577: Media Foundation refused the clip's audio, so it plays from a
    // converted WAV (MediaAudioProxyCache). FFmpeg applied the edit list when
    // it converted, so that audio is already in presentation time.
    MediaAudioStatus audioStatus = MediaAudioStatus::Unknown;
    bool audioFromProxy = false;
    bool audioProxyRequested = false;
    bool audioUnavailable = false;  // nothing can play it; not retried until a new identity
    std::filesystem::path audioProxyPath;
    std::string audioUnavailableReason;
    // #1590: GPU decode. `gpuVideo`: the open reader decodes on the GPU and
    // its frames are GPU images (gpuFrames_). `gpuRefusal`: why this identity
    // decodes on the CPU instead; once set it holds until a new identity, so a
    // loop's reopen does not retry (and re-log) a path that already failed.
    bool gpuVideo = false;
    std::string gpuRefusal;
    bool gpuRefusalRetryable = false;     // the cause can go away (retryGpuVideo); else it holds
    uint64_t gpuRefusalRevision = 0;      // GPU consumer revision when refused
    int64_t gpuRetryAtMs = 0;
    // Back-off: a GPU attempt that passed the cheap check and still failed
    // before publishing a frame doubles the wait (to 60 s), so a clip at the
    // edge of the budget does not flap between the paths every 2 s.
    int64_t gpuBackoffMs = 2000;
    bool gpuRetryUnproven = false;
    uint64_t gpuReaderToken = 0;          // identifies the reader a pending GPU frame came from
    int64_t gpuPendingPts = 0, gpuPendingDuration = 0;
    // After a mid-clip switch to the CPU path the new reader seeks back to the
    // last published frame; frames up to it were already shown and are skipped.
    int64_t skipVideoThrough100ns = -1;
    MediaVideoDecode videoDecode = MediaVideoDecode::Unknown;
    MediaVideoDecode loggedVideoDecode = MediaVideoDecode::Unknown;
    std::string videoDecodeReason, loggedVideoDecodeReason;
  };

  // The audio track's edit. Identity for a proxy: FFmpeg already applied it.
  static const Mp4TrackEdit& audioEdit(AssetState& state) {
    static const Mp4TrackEdit kIdentity{};
    return state.audioFromProxy ? kIdentity : editTimings(state).audio;
  }

  // Media Foundation's MPEG-4 source reports MEDIA time: it skips neither an
  // AAC track's priming nor a B-frame track's composition shift, and ignores
  // empty edits (measured, see Mp4EditList.h). Every sample time below goes
  // through the track's edit so both tracks share the presentation timeline
  // FFmpeg and AVFoundation already use. Not an MP4/MOV: no edits, times as-is.
  static const Mp4EditTimings& editTimings(AssetState& state) {
    if (!state.editsRead) {
      state.editsRead = true;
      state.edits = readMp4EditTimings(state.path).value_or(Mp4EditTimings{});
      for (const auto* track : {&state.edits.video, &state.edits.audio}) {
        if (!track->present && !track->unsupportedEdits) continue;
        ::corevideo::core::nativeLogf(
            "[media-edit-list] %s: %s mediaStart=%.4fs emptyLead=%.4fs segment=%.4fs%s\n", state.path.c_str(),
            track == &state.edits.video ? "video" : "audio", track->mediaStart100ns / 1e7,
            track->emptyLead100ns / 1e7, track->segmentDuration100ns / 1e7,
            track->unsupportedEdits ? " - MORE EDITS THAN SUPPORTED, only the first media edit is applied" : "");
      }
    }
    return state.edits;
  }

  static void cancelReaders(AssetState& state) {
    if (state.videoCallback) state.videoCallback->cancel();
    if (state.audioCallback) state.audioCallback->cancel();
    // Readers were created with ASYNC_CALLBACK: Flush cancels outstanding
    // requests asynchronously. No synchronous ReadSample wait exists to join.
    if (state.reader) state.reader->Flush(MF_SOURCE_READER_ALL_STREAMS);
    if (state.audioReader) state.audioReader->Flush(MF_SOURCE_READER_ALL_STREAMS);
  }

  // The identity is path + loop mode, never play state and (since #535 slice 3b)
  // never a playback key: a new identity is a new reader from 0; a pause or
  // resume is carried by the SAME clock (MediaPlaybackTimeline) on every call.
  AssetState& stateFor(const MediaDecodeRequest& request, int64_t timestampMs) {
    const auto key = mediaFrameSourceId(request);
    const auto identity = normalizeMediaPath(request.assetPath) + (request.loop ? "|loop" : "|once");
    auto& state = states_[key];
    if (state.generationIdentity != identity) {
      cancelReaders(state);
      state = {};
      state.generationIdentity = identity;
      state.path = normalizeMediaPath(request.assetPath);
      state.loop = request.loop;
    }
    state.clock.configure(identity, request.playing, timestampMs * 10000);
    state.canvasWidth = request.canvasWidth;
    state.canvasHeight = request.canvasHeight;
    // FFmpeg paces itself (-re) and would keep decoding through a pause, so a
    // paused clip that is holding a frame stops it; Play restarts it at the
    // frozen clock position (decodeLayer). Media Foundation readers are pulled
    // one sample at a time and simply stop being read.
    if (!request.playing && state.wasPlaying && state.ffmpegVideo && !state.ffmpegPoster &&
        state.lastFrame.hasContent()) {
      state.ffmpegVideo = {};
      state.ffmpegResumePending = true;
    }
    // A fresh operator Pause (then Play) re-arms a resume that had given up.
    if (!request.playing && state.ffmpegResumePending) {
      state.ffmpegResumeAttempts = 0;
      state.ffmpegResumeNextMs = 0;
      state.ffmpegResumeGaveUp = false;
      state.ffmpegResumeError.clear();
    }
    return state;
  }

  bool decodeLayer(const MediaDecodeRequest& request, int64_t timestampMs, VideoFrame& frame) {
    const std::string frameSourceId = mediaFrameSourceId(request);
    auto& state = stateFor(request, timestampMs);
    const auto path = normalizeMediaPath(request.assetPath);
    if (state.path != path || state.loop != request.loop) {
      state = {};
      state.path = path;
      state.loop = request.loop;
      state.canvasWidth = request.canvasWidth;
      state.canvasHeight = request.canvasHeight;
    }
    applyCanvasChangeAtSafePoint(state, request.playing);  // #1670 review
    if (isStillImagePath(path)) {
      if (!state.imageLoaded) {
        state.lastFrame.participantId = frameSourceId;
        if (!copyWicImageToFrame(wicFactory_.get(), path, state.lastFrame)) {
          warnings_.push_back("Media asset " + request.assetId + " could not be decoded as an image.");
          return false;
        }
        state.imageLoaded = true;
      }
      frame = state.lastFrame;
      frame.participantId = frameSourceId;
      frame.timestampMs = timestampMs;
      return true;
    }
    if (!request.playing) {
      // PAUSED AFTER IT ROLLED: hold the frame on air and read nothing. The
      // reader stays where it is, so Play continues with the next frame.
      const VideoFrame& held = state.presentedFrame.hasContent() ? state.presentedFrame : state.lastFrame;
      if (state.wasPlaying && held.hasContent()) {
        frame = held;
        frame.participantId = frameSourceId;
        frame.timestampMs = timestampMs;
        return true;
      }
      // NEVER PLAYED (a Preview cue poster): it is intentionally paused, but
      // it must still display a real poster frame. Decode exactly one frame
      // and retain it until Take. A poster re-decoded at a new canvas size
      // (#1670 review) keeps the old one on screen until the new one arrives.
      if (!state.lastFrame.hasContent() || state.ffmpegPosterStale ||
          (state.ffmpegVideo && state.ffmpegPoster && state.ffmpegPublishedFrameId == 0)) {
        state.ffmpegPosterStale = false;
        if (!state.reader && !state.ffmpegVideo &&
            !openVideoReader(path, state, true, request.loop)) {
          warnings_.push_back("Media asset " + request.assetId +
                              " could not be opened for Preview cueing" +
                              (state.videoDecoderError.empty() ? "." : ": " + state.videoDecoderError));
          return false;
        }
        if (!readNextVideoFrame(request.assetId, frameSourceId, state, timestampMs)) {
          return false;
        }
      }
      frame = state.lastFrame;
      frame.participantId = frameSourceId;
      frame.timestampMs = timestampMs;
      return frame.hasContent();
    }
    // PLAYING. A Media Foundation reader simply continues â€” from the poster
    // frame of a cue that is now rolling, or from the frame held by a pause â€”
    // and the clock's frozen elapsed time keeps the due-times aligned. A
    // one-frame FFmpeg poster decoder cannot continue, and a paused FFmpeg
    // decoder was stopped; both restart (the latter at the clock position).
    if (state.ffmpegVideo && state.ffmpegPoster) {
      state.ffmpegVideo = {};
      state.ended = false;
    }
    if (state.ffmpegResumePending && !state.ffmpegVideo && !state.reader) {
      // Bounded retry ladder (250 ms -> 500 ms -> 1 s -> 2 s, give up after 5
      // attempts). Each attempt seeks to the clock's CURRENT position: the
      // clock resumed from the paused position, so a late restart lands where
      // the audio is, and never at 0. Until one succeeds the paused frame is
      // held and a fresh open (which would start from the top) is never tried.
      static constexpr int64_t kResumeRetryMs[] = {250, 500, 1000, 2000};
      static constexpr int kMaxResumeAttempts = 5;
      if (!state.ffmpegResumeGaveUp && timestampMs >= state.ffmpegResumeNextMs) {
        int64_t position = state.clock.elapsed100ns(timestampMs * 10000);
        if (request.loop && state.mediaDuration100ns > 0) position %= state.mediaDuration100ns;
        std::string fallbackError;
        state.ffmpegFrameIdBase = state.lastFrame.hasContent() ? state.lastFrame.frameId : 0;
        state.ffmpegPublishedFrameId = 0;
        state.ended = false;
        state.ffmpegPoster = false;
        state.ffmpegVideo = startFfmpegVideo(path, state, false, request.loop, fallbackError, position);
        ++state.ffmpegResumeAttempts;
        if (state.ffmpegVideo) {
          state.ffmpegResumePending = false;
          state.ffmpegResumeAttempts = 0;
          state.ffmpegResumeError.clear();
        } else {
          state.ffmpegResumeError = fallbackError;
          state.ffmpegResumeGaveUp = state.ffmpegResumeAttempts >= kMaxResumeAttempts;
          if (!state.ffmpegResumeGaveUp)
            state.ffmpegResumeNextMs = timestampMs + kResumeRetryMs[(std::min)(state.ffmpegResumeAttempts, 4) - 1];
          ::corevideo::core::nativeLogf(
              "[media-playback] source=%s FFmpeg resume attempt %d/%d at %.3fs failed: %s%s\n",
              frameSourceId.c_str(), state.ffmpegResumeAttempts, kMaxResumeAttempts,
              static_cast<double>(position) / 10000000.0, fallbackError.c_str(),
              state.ffmpegResumeGaveUp ? " - GAVE UP, holding the paused frame" : " - retrying at the clock position");
        }
      }
      if (!state.ffmpegVideo) {
        // Loud every poll while it lasts (the decoder warnings are rebuilt per poll).
        warnings_.push_back("Media asset " + request.assetId + " could not resume after a pause" +
                            (state.ffmpegResumeGaveUp ? " (gave up after " + std::to_string(state.ffmpegResumeAttempts) +
                                                            " attempts; holding the paused frame, pause and play to retry)"
                                                      : " (retrying at the clock position)") +
                            (state.ffmpegResumeError.empty() ? "." : ": " + state.ffmpegResumeError));
        if (!state.lastFrame.hasContent()) return false;
        frame = state.lastFrame; // Keep holding the paused frame; never restart from the top.
        frame.participantId = frameSourceId;
        frame.timestampMs = timestampMs;
        return true;
      }
    }
    state.wasPlaying = true;
    if (!state.reader && !state.ffmpegVideo &&
        !openVideoReader(path, state, false, request.loop)) {
      warnings_.push_back("Media asset " + request.assetId +
                          " could not be opened for Program playback" +
                          (state.videoDecoderError.empty() ? "." : ": " + state.videoDecoderError));
      return false;
    }
    if (state.ended && request.loop) {
      state.videoLoopOffset += state.decodedVideoPts + state.decodedVideoDuration;
      state.videoPending = false;
      // #1590: a GPU reader loops by seeking back to the start, keeping its
      // DXVA decoder. Reopening one costs a 4K decoder 250+ ms (measured, and
      // up to 1.4 s with three clips decoding), longer than the playout
      // queue, so every loop point held the picture.
      bool looped = false;
      if (state.gpuVideo && state.reader) {
        PROPVARIANT position{}; position.vt = VT_I8;
        position.hVal.QuadPart =
            (std::max)(LONGLONG{0}, static_cast<LONGLONG>(editTimings(state).video.mediaTime100ns(0)));
        looped = SUCCEEDED(state.reader->SetCurrentPosition(GUID_NULL, position));
        if (looped) {
          state.ended = false;
          if (gpuFrames_) gpuFrames_->newReader();  // the decoder may reallocate its surfaces
        }
      }
      if (!looped) {
        // Media Foundation is the fast path for compatible clips but does not
        // have FFmpeg's -stream_loop input option. Reopen at EOS while retaining
        // the last good frame; the replacement decoder can warm without a flash.
        state.reader = {};
        state.ffmpegVideo = {};
        state.ffmpegPublishedFrameId = 0;
        state.ended = false;
        if (!openVideoReader(path, state, false, true)) {
          warnings_.push_back("Media background " + request.assetId +
                              " could not restart its loop" +
                              (state.videoDecoderError.empty() ? "." : ": " + state.videoDecoderError));
          return state.lastFrame.hasContent();
        }
      }
    }
    if (state.ended) {
      if (state.lastFrame.hasContent()) {
        frame = state.lastFrame;
        frame.participantId = frameSourceId;
        frame.timestampMs = timestampMs;
        return true;
      }
      return false;
    }
    if (state.ffmpegVideo) {
      if (!readNextVideoFrame(request.assetId, frameSourceId, state, timestampMs)) return false;
      frame = state.lastFrame;
      return frame.hasContent();
    }
    if (prefetchingVideo_) {
      const auto previousId = state.frameId;
      if (!readNextVideoFrame(request.assetId, frameSourceId, state, timestampMs) || state.frameId == previousId) return false;
      frame = state.lastFrame;
      return frame.hasContent();
    }
    // One future sample is enough lookahead. Repeated render polls hold the
    // current image; irregular polls select by media PTS, not decoder count.
    for (int decoded = 0; decoded < 4; ++decoded) {
      if (!state.videoPending) {
        const auto previousId = state.frameId;
        if (!readNextVideoFrame(request.assetId, frameSourceId, state, timestampMs) || state.frameId == previousId) break;
        state.videoPending = true;
      }
      if (!state.clock.videoDue(state.videoLoopOffset + state.decodedVideoPts, timestampMs * 10000)) break;
      state.presentedFrame = state.lastFrame;
      state.videoPending = false;
    }
    frame = state.presentedFrame;
    return frame.hasContent();
  }

  AudioFrame decodeLayerAudio(const MediaDecodeRequest& request, int64_t timestampMs) {
    AudioFrame frame;
    // A paused clip emits no PCM. Returning before stateFor also keeps an
    // audio-slot timestamp (which runs ahead of now) from ever becoming the
    // instant the clock froze; the video path/syncMediaClock owns that.
    // On resume the clock's frozen elapsed time is where audio continues:
    // audioWindows seeks back to it (replaying from its short history the
    // windows that were decoded ahead but dropped unheard at the pause).
    if (!request.playing) return frame;
    const std::string frameSourceId = mediaFrameSourceId(request);
    auto& state = stateFor(request, timestampMs);
    const auto path = normalizeMediaPath(request.assetPath);
    if (state.path != path) {
      state = {};
      state.path = path;
    }
    if (!state.audioWasPlaying && !state.audioPrimed) {
      state.audioReader = {};
      state.audioEnded = false;
    }
    state.audioWasPlaying = true;
    if (state.audioEnded && state.audioReader && request.loop) {
      state.audioLoopOffset = state.audioEndPts;
      if (state.audioCallback) state.audioCallback->cancel();
      state.audioReader->Flush(MF_SOURCE_READER_ALL_STREAMS);
      state.audioReader = {}; state.audioEnded = false;
    }
    if (state.audioEnded && !state.audioReader) return {};
    currentAudioRequestMs_ = timestampMs;
    if (!state.audioReader && !openAudioReader(path, state)) {
      warnings_.push_back("Media asset " + request.assetId + " could not be opened for Program audio" +
                          (state.audioUnavailableReason.empty() ? "." : ": " + state.audioUnavailableReason + "."));
      return frame;
    }
    if (!state.audioReader || (state.audioEnded && state.audioWindows.bufferedThrough() <= state.audioWindows.cursor())) return {};
    constexpr int windowFrames = 960;
    const auto targetSample = state.clock.elapsed100ns(timestampMs * 10000) * 48000 / 10000000;
    state.audioWindows.seek(targetSample);
    for (int chunks = 0; chunks < 8 && !state.audioEnded &&
         state.audioWindows.bufferedThrough() < state.audioWindows.cursor() + windowFrames; ++chunks) {
      AudioFrame decoded;
      if (!readNextAudioFrame(request.assetId, state, timestampMs, decoded)) break;
      state.audioWindows.append(state.decodedAudioPts, std::move(decoded.pcm));
    }
    if (state.audioWindows.bufferedThrough() <= state.audioWindows.cursor() ||
        (!state.audioEnded && state.audioWindows.bufferedThrough() < state.audioWindows.cursor() + windowFrames)) return {};
    frame.participantId = frameSourceId;
    frame.sampleRate = 48000; frame.channels = 2; frame.sampleCount = windowFrames;
    frame.timestampMs = timestampMs; frame.voiceActive = true;
    frame.pcm = state.audioWindows.take(windowFrames);
    return frame;
  }

  bool openVideoReader(const std::string& path, AssetState& state,
                       bool posterFrame, bool loop) {
    state.videoDecoderError.clear();
    state.gpuVideo = false;
    if (!mfStarted_) {
      state.videoDecoderError = "Media Foundation is unavailable.";
    } else {
      // #1590: the GPU path first. Hardware decode into GPU frames, no pixel on
      // the CPU. Only when that is unavailable does the clip take the CPU path
      // below, and it says so (noteVideoDecode). A refusal that can go away (no
      // compositor yet, the GPU frame budget, a removed device) is retried
      // while the clip plays (retryGpuVideo); a codec refusal holds.
      if (state.gpuRefusal.empty()) {
        MediaGpuRefusal refusal;
        if (openGpuVideoReader(path, state, refusal)) return true;
        refuseGpu(state, refusal);
      }
      // The source reader normally exposes the decoder's native YUV output.
      // Enable Media Foundation video processing so our requested RGB32 output
      // is negotiated through the built-in color converter/scaler.
      ComPtrLite<IMFAttributes> attributes;
      *state.videoCallback.put() = new MediaReadCallback(mediaWake_);
      if (SUCCEEDED(MFCreateAttributes(attributes.put(), 2)) &&
          SUCCEEDED(attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, state.videoCallback.get())) &&
          SUCCEEDED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) &&
          SUCCEEDED(MFCreateSourceReaderFromURL(widenUtf8(path).c_str(), attributes.get(), state.reader.put()))) {
        selectOnlyStream(state.reader.get(), static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), path);
        // The container usually parses even when no MF decoder exists for the
        // codec (ProRes); keep its duration so an FFmpeg-decoded loop can
        // resume a pause at the right point inside the clip.
        PROPVARIANT duration;
        PropVariantInit(&duration);
        if (SUCCEEDED(state.reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration)) &&
            duration.vt == VT_UI8) {
          state.mediaDuration100ns = static_cast<int64_t>(duration.uhVal.QuadPart);
        }
        PropVariantClear(&duration);
        // #1670: the coded size, also from the container parse (ProRes too),
        // so an FFmpeg fallback decodes at the clip's own size.
        {
          ComPtrLite<IMFMediaType> nativeType;
          UINT32 nativeWidth = 0, nativeHeight = 0;
          if (SUCCEEDED(state.reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nativeType.put())) &&
              SUCCEEDED(MFGetAttributeSize(nativeType.get(), MF_MT_FRAME_SIZE, &nativeWidth, &nativeHeight))) {
            state.nativeWidth = static_cast<int>(nativeWidth);
            state.nativeHeight = static_cast<int>(nativeHeight);
          }
        }
        ComPtrLite<IMFMediaType> mediaType;
        if (SUCCEEDED(MFCreateMediaType(mediaType.put())) &&
            SUCCEEDED(mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
            SUCCEEDED(mediaType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) &&
            SUCCEEDED(state.reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mediaType.get()))) {
          (void)editTimings(state);  // read with the open, never on a later decode (#1409)
          noteVideoDecode(state, MediaVideoDecode::Software, state.gpuRefusal);
          return true;
        }
      }
      state.reader = {};
      state.videoDecoderError = "Media Foundation did not provide a compatible video decoder.";
    }

    // #473. Which decoder this asset gets, and why, used to be invisible. For a
    // ProRes source MF parses the container and then refuses RGB32 with
    // MF_E_TOPO_CODEC_NOT_FOUND (0xC00D5212), so FFmpeg is the only path â€” and
    // when that path failed, nothing anywhere said so. Logged once per open, not
    // per poll: an open is an operator-scale event.
    ::corevideo::core::nativeLogf(
        "[media-decoder] %s: Media Foundation declined (%s), trying FFmpeg\n",
        path.c_str(), state.videoDecoderError.c_str());

    std::string fallbackError;
    state.ffmpegFrameIdBase = state.lastFrame.hasContent() ? state.lastFrame.frameId : 0;
    state.ffmpegPublishedFrameId = 0;
    state.ffmpegPoster = posterFrame;
    state.ffmpegVideo = startFfmpegVideo(path, state, posterFrame, loop, fallbackError);
    if (!state.ffmpegVideo) {
      state.videoDecoderError += " FFmpeg fallback failed: " + fallbackError;
      // The end of the line for this asset: no decoder at all. It used to reach
      // only warnings_, which never lands in media-core.log, so the operator saw
      // a placeholder tile and the log said nothing but the compositor's
      // 5-second "NO matching frame".
      ::corevideo::core::nativeLogf(
          "[media-decoder] %s: NO DECODER - %s\n", path.c_str(), state.videoDecoderError.c_str());
      return false;
    }
    // Media Foundation has no decoder for this codec: no GPU path will appear.
    state.gpuRefusalRetryable = false;
    noteVideoDecode(state, MediaVideoDecode::Software,
                    "FFmpeg fallback at " + std::to_string(state.ffmpegVideo->width()) + "x" +
                        std::to_string(state.ffmpegVideo->height()) + "; " + state.gpuRefusal);
    return true;
  }

  // #1670. Starts the FFmpeg decoder at the clip's own size capped at the
  // canvas (it was a fixed 1920x1080). The size is logged with the clip's and
  // the canvas's, so a support bundle says what the software path decoded at.
  // A rotated clip (#1670 review): FFmpeg rotates a 90/270 degree clip on
  // decode, so the size is computed from its display size (coded size with
  // width and height swapped), and the filter always ends in an explicit scale
  // to exactly that size, so the pipe's frame size holds even if the rotation
  // were misread. The canvas used is recorded: a canvas change reopens the
  // decoder only at a safe point (applyCanvasChangeAtSafePoint).
  static std::unique_ptr<FfmpegVideoDecoder> startFfmpegVideo(const std::string& path, AssetState& state,
                                                              bool posterFrame, bool loop, std::string& error,
                                                              int64_t start100ns = 0) {
    const int rotation = editTimings(state).videoRotationDegrees;
    int displayWidth = 0, displayHeight = 0;
    mediaDisplaySize(state.nativeWidth, state.nativeHeight, rotation, displayWidth, displayHeight);
    const auto size = mediaSoftwareDecodeSize(displayWidth, displayHeight, state.canvasWidth, state.canvasHeight);
    const auto filter = mediaSoftwareDecodeFilter(size);
    state.ffmpegCanvasWidth = state.canvasWidth;
    state.ffmpegCanvasHeight = state.canvasHeight;
    ::corevideo::core::nativeLogf(
        "[media-decoder] %s: software decode size %dx%d%s (clip %dx%d rotation %d, canvas %dx%d)\n", path.c_str(),
        size.width, size.height, size.letterboxed ? " letterboxed" : "", state.nativeWidth, state.nativeHeight,
        rotation, state.canvasWidth, state.canvasHeight);
    return FfmpegVideoDecoder::start(path, posterFrame, loop, size, filter, error, start100ns);
  }

  // #1670 review (owner rule: a canvas change applies live, never a restart on
  // air). A running FFmpeg decoder keeps the size it started at; a new canvas
  // that changes that size is applied at a safe point: the decoder's next
  // open (a pause/resume, a poster that starts playing, a loop reopen), or at
  // once while the clip is not playing (a Preview cue's poster), which nobody
  // sees roll. A playing clip is never reopened for it: on Program it keeps
  // its frame size until its next open.
  void applyCanvasChangeAtSafePoint(AssetState& state, bool playing) {
    if (!state.ffmpegVideo) return;
    if (state.ffmpegCanvasWidth == state.canvasWidth && state.ffmpegCanvasHeight == state.canvasHeight) return;
    int displayWidth = 0, displayHeight = 0;
    mediaDisplaySize(state.nativeWidth, state.nativeHeight, editTimings(state).videoRotationDegrees, displayWidth,
                     displayHeight);
    const auto wanted = mediaSoftwareDecodeSize(displayWidth, displayHeight, state.canvasWidth, state.canvasHeight);
    if (wanted.width == state.ffmpegVideo->width() && wanted.height == state.ffmpegVideo->height()) {
      state.ffmpegCanvasWidth = state.canvasWidth;  // the size does not change: nothing to reopen
      state.ffmpegCanvasHeight = state.canvasHeight;
      return;
    }
    if (playing) return;  // waits for the next open; never a restart on air
    ::corevideo::core::nativeLogf(
        "[media-decoder] %s: canvas now %dx%d; the paused clip's software decode reopens at %dx%d\n",
        state.path.c_str(), state.canvasWidth, state.canvasHeight, wanted.width, wanted.height);
    const bool poster = state.ffmpegPoster;
    state.ffmpegVideo = {};
    if (poster) {
      state.ffmpegPosterStale = true;  // decoded again at the new size; the old poster shows until then
      state.ended = false;
    } else if (state.lastFrame.hasContent()) {
      state.ffmpegResumePending = true;  // Play restarts it at the clock position, at the new size
    }
  }

  // #1590. The clip's reader on the GPU decode device: Media Foundation
  // hands the device manager to a D3D11-aware decoder, which then decodes on
  // DXVA into NV12 (or P010 for 10-bit) textures. Converters are disabled so
  // no CPU colour conversion can be slipped in: a decoder that cannot output
  // NV12/P010 refuses the type and the clip takes the CPU path.
  bool openGpuVideoReader(const std::string& path, AssetState& state, MediaGpuRefusal& refusal) {
    const auto openStarted = std::chrono::steady_clock::now();
    // A removed device, or a Program compositor now on another adapter: a new
    // frame source on the right device (the shared device is per adapter).
    if (gpuFrames_ && !gpuFrames_->usable()) gpuFrames_.reset();
    if (!gpuFrames_) {
      gpuFrames_ = MediaGpuVideoFrames::create(mediaWake_, refusal);
      if (!gpuFrames_) return false;
    }
    ComPtrLite<IMFAttributes> attributes;
    *state.videoCallback.put() = new MediaReadCallback(mediaWake_);
    HRESULT hr = MFCreateAttributes(attributes.put(), 3);
    if (SUCCEEDED(hr)) hr = attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, state.videoCallback.get());
    if (SUCCEEDED(hr)) hr = attributes->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, gpuFrames_->deviceManager());
    if (SUCCEEDED(hr)) hr = attributes->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(widenUtf8(path).c_str(), attributes.get(), state.reader.put());
    if (FAILED(hr)) {
      state.reader = {};
      char text[96]{};
      std::snprintf(text, sizeof(text), "the GPU reader did not open (hr=0x%08lx)", static_cast<unsigned long>(hr));
      refusal = {text, false};
      return false;
    }
    selectOnlyStream(state.reader.get(), static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), path);
    PROPVARIANT duration;
    PropVariantInit(&duration);
    if (SUCCEEDED(state.reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration)) &&
        duration.vt == VT_UI8) {
      state.mediaDuration100ns = static_cast<int64_t>(duration.uhVal.QuadPart);
    }
    PropVariantClear(&duration);
    HRESULT selected = E_FAIL;
    for (const GUID& subtype : {MFVideoFormat_NV12, MFVideoFormat_P010}) {
      ComPtrLite<IMFMediaType> mediaType;
      if (SUCCEEDED(MFCreateMediaType(mediaType.put())) &&
          SUCCEEDED(mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
          SUCCEEDED(mediaType->SetGUID(MF_MT_SUBTYPE, subtype)) &&
          SUCCEEDED(selected = state.reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr,
                                                                 mediaType.get()))) {
        break;
      }
    }
    if (FAILED(selected)) {
      if (state.videoCallback) state.videoCallback->cancel();
      state.reader = {};
      char text[112]{};
      std::snprintf(text, sizeof(text), "no NV12/P010 decoder output for this codec (hr=0x%08lx)",
                    static_cast<unsigned long>(selected));
      refusal = {text, false};
      return false;
    }
    (void)editTimings(state);  // read with the open, never on a later decode (#1409)
    state.gpuVideo = true;
    state.gpuReaderToken = ++gpuReaderTokens_;
    gpuFrames_->discardPending();
    gpuFrames_->newReader();
    const auto openMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - openStarted).count();
    if (openMs >= 250)  // a slow open is a held picture on a loop or a cold cut: say so
      ::corevideo::core::nativeLogf("[media-decoder] %s: GPU reader open took %lld ms\n", path.c_str(),
                                    static_cast<long long>(openMs));
    return true;
  }

  static int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  void refuseGpu(AssetState& state, const MediaGpuRefusal& refusal) {
    state.gpuRefusal = refusal.reason.empty() ? std::string("GPU decode unavailable") : refusal.reason;
    state.gpuRefusalRetryable = refusal.retryable;
    state.gpuRefusalRevision = MediaGpuVideoFrames::consumerRevision();
    if (state.gpuRetryUnproven) state.gpuBackoffMs = (std::min)(state.gpuBackoffMs * 2, kGpuRetryMaxMs);
    state.gpuRetryUnproven = false;
    state.gpuRetryAtMs = steadyNowMs() + state.gpuBackoffMs;
  }

  // One line per change of decode path (or of the reason for software) for
  // this identity. A loop's reopen on the same path is silent (it would
  // otherwise log every few seconds for ever).
  void noteVideoDecode(AssetState& state, MediaVideoDecode decode, const std::string& detail) {
    state.videoDecode = decode;
    state.videoDecodeReason = decode == MediaVideoDecode::Software ? detail : std::string{};
    if (state.loggedVideoDecode == decode && state.loggedVideoDecodeReason == state.videoDecodeReason) return;
    state.loggedVideoDecode = decode;
    state.loggedVideoDecodeReason = state.videoDecodeReason;
    ::corevideo::core::nativeLogf("[media-decoder] %s: %s decode (%s)\n", state.path.c_str(),
                                  decode == MediaVideoDecode::Hardware ? "hardware" : "software", detail.c_str());
  }

  // Reopens the clip's video reader (on whichever path openVideoReader now
  // chooses) at the last frame shown: seek there, then skip frames already
  // shown. Never from the top, never a repeated frame.
  bool reopenVideoAtLastFrame(const std::string& assetId, AssetState& state, const char* why) {
    if (state.videoCallback) state.videoCallback->cancel();
    if (state.reader) state.reader->Flush(MF_SOURCE_READER_ALL_STREAMS);
    state.reader = {};
    state.gpuVideo = false;
    const bool resume = state.lastFrame.hasContent();
    state.skipVideoThrough100ns = resume ? state.decodedVideoPts : -1;
    if (!openVideoReader(state.path, state, !state.wasPlaying, state.loop)) {
      warnings_.push_back("Media asset " + assetId + " could not " + why +
                          (state.videoDecoderError.empty() ? "." : ": " + state.videoDecoderError));
      return state.lastFrame.hasContent();
    }
    if (resume && state.reader && state.skipVideoThrough100ns > 0) {
      PROPVARIANT position{}; position.vt = VT_I8;
      position.hVal.QuadPart = (std::max)(LONGLONG{0},
          static_cast<LONGLONG>(editTimings(state).video.mediaTime100ns(state.skipVideoThrough100ns)));
      (void)state.reader->SetCurrentPosition(GUID_NULL, position);
    }
    return state.lastFrame.hasContent();
  }

  // The GPU path broke after the reader opened (the decoder returned
  // system-memory frames, or a device/pool step failed): the CPU path.
  bool fallBackToCpuVideo(const std::string& assetId, AssetState& state, const MediaGpuRefusal& refusal) {
    refuseGpu(state, refusal);
    return reopenVideoAtLastFrame(assetId, state, "switch to CPU decoding");
  }

  // #1590. A clip on the CPU path for a reason that can go away goes back to
  // the GPU when it has: on a change of GPU consumers (the Program compositor
  // registering after the clip opened, or a new device) or every
  // kGpuRetryMs (the frame budget freed). A cheap check first, so a cause
  // that persists never costs a reopen.
  void retryGpuVideo(const std::string& assetId, AssetState& state) {
    if (state.gpuVideo || state.gpuRefusal.empty() || !state.gpuRefusalRetryable || !state.reader) return;
    const auto revision = MediaGpuVideoFrames::consumerRevision();
    const auto nowMs = steadyNowMs();
    if (revision == state.gpuRefusalRevision && nowMs < state.gpuRetryAtMs) return;
    const int width = state.lastFrame.pixelWidth > 0 ? state.lastFrame.pixelWidth : 1920;
    const int height = state.lastFrame.pixelHeight > 0 ? state.lastFrame.pixelHeight : 1080;
    MediaGpuRefusal refusal;
    if (!MediaGpuVideoFrames::feasible(width, height, refusal)) {
      refuseGpu(state, refusal);
      noteVideoDecode(state, MediaVideoDecode::Software, state.gpuRefusal);
      return;
    }
    state.gpuRefusal.clear();
    state.gpuRetryUnproven = true;  // until a GPU frame is published
    (void)reopenVideoAtLastFrame(assetId, state, "switch to GPU decoding");
  }

  bool readNextGpuVideoFrame(const std::string& assetId, const std::string& frameSourceId, AssetState& state,
                             int64_t timestampMs) {
    // The most this clip's worker blocks for a frame's GPU work (the fence
    // covers the decode itself: DXVA AV1 1080p about 9 ms on an RTX 4090).
    // A frame not done by then is published by a later pass, which the
    // device's completion wake (fence event -> mediaWake_) starts, so the
    // worker never sits on the GPU while its audio and control wait. The next
    // frame is started as soon as one is published, so decode, conversion and
    // presentation overlap.
    constexpr int kGpuWaitMs = 3;
    if (!gpuFrames_->usable())
      return fallBackToCpuVideo(assetId, state, {"the decode device was removed or the compositor moved adapter", true});
    bool published = false;
    if (gpuFrames_->pending()) {
      if (gpuPendingToken_ == state.gpuReaderToken) {
        auto done = gpuFrames_->completed(kGpuWaitMs);
        if (!done) return state.lastFrame.hasContent();
        publishGpuFrame(frameSourceId, state, *done, timestampMs);
        published = true;
      } else {
        gpuFrames_->discardPending();  // an earlier reader's frame (a new identity or a reopen)
      }
    }
    const bool shown = published || state.lastFrame.hasContent();
    // Back-pressure: every frame slot is still lent out (queued, on air or in
    // a GPU read). Leave the next sample in the reader until one comes back.
    if (!gpuFrames_->canAccept()) return shown;
    DWORD flags = 0;
    LONGLONG sampleTime = 0;
    ComPtrLite<IMFSample> sample;
    const HRESULT read = state.videoCallback->take(
        state.reader.get(), MF_SOURCE_READER_FIRST_VIDEO_STREAM, &flags, &sampleTime, sample.put());
    if (FAILED(read)) {
      warnings_.push_back("Media asset " + assetId + " failed while decoding a video frame.");
      return published;
    }
    if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
      state.ended = true;
      if (!state.lastFrame.hasContent()) {
        warnings_.push_back("Media asset " + assetId + " ended before a video frame could be decoded.");
      }
      return shown;
    }
    if (!sample) return shown;
    const auto pts = editTimings(state).video.presentationTime100ns(sampleTime);
    if (state.skipVideoThrough100ns >= 0) {
      // Resuming after a switch of path mid-clip: these were shown.
      if (pts <= state.skipVideoThrough100ns) return shown;
      state.skipVideoThrough100ns = -1;
    }
    ComPtrLite<IMFMediaType> currentType;
    (void)state.reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, currentType.put());
    MediaGpuRefusal refusal;
    switch (gpuFrames_->submit(sample.get(), currentType.get(), refusal)) {
      case MediaGpuVideoFrames::Submit::Started: break;
      case MediaGpuVideoFrames::Submit::NotGpu:
      case MediaGpuVideoFrames::Submit::Failed:
        // A frame published in this pass is kept: the CPU reader resumes after it.
        return fallBackToCpuVideo(assetId, state, refusal) || published;
    }
    gpuPendingToken_ = state.gpuReaderToken;
    state.gpuPendingPts = pts;
    LONGLONG duration = 0; sample->GetSampleDuration(&duration);
    state.gpuPendingDuration = duration;
    if (published) return true;
    auto done = gpuFrames_->completed(kGpuWaitMs);
    if (!done) return state.lastFrame.hasContent();
    publishGpuFrame(frameSourceId, state, *done, timestampMs);
    return true;
  }

  void publishGpuFrame(const std::string& frameSourceId, AssetState& state, const MediaGpuVideoFrame& done,
                       int64_t timestampMs) {
    VideoFrame frame;
    frame.participantId = frameSourceId;
    frame.width = done.width;
    frame.height = done.height;
    frame.naturalWidth = frame.width;
    frame.naturalHeight = frame.height;
    frame.timestampMs = timestampMs;
    frame.gpuPixels = done.gpu;
    frame.monitorGpuPixels = done.monitorGpu;
    frame.frameId = ++state.frameId;
    static std::atomic<uint64_t> nextGpuEpoch{0};
    if (state.gpuEpoch == 0) state.gpuEpoch = ++nextGpuEpoch;
    frame.sourceEpoch = state.gpuEpoch;
    frame.captureTimestamp100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
    state.decodedVideoPts = state.gpuPendingPts;
    state.decodedVideoDuration = state.gpuPendingDuration;
    state.lastFrame = std::move(frame);
    state.gpuRetryUnproven = false;
    state.gpuBackoffMs = kGpuRetryMs;
    noteVideoDecode(state, MediaVideoDecode::Hardware, "GPU frames on " + gpuFrames_->adapterName());
  }

  // True: the clip's audio is open (a reader), absent (no track: audioEnded),
  // or on its way (a conversion running: no reader yet, status Converting).
  // False: nothing can play it; the caller warns.
  bool openAudioReader(const std::string& path, AssetState& state) {
    if (state.audioUnavailable) return false;
    if (!state.audioProxyRequested) {
      HRESULT refusal = S_OK;
      switch (openMediaFoundationAudio(path, state, &refusal)) {
        case AudioOpen::Opened: state.audioStatus = MediaAudioStatus::Ok; return true;
        case AudioOpen::NoTrack:
          // Video-only backdrops are normal. Absence of an audio stream is not a
          // decoder failure and must not alarm the operator every render tick.
          state.audioStatus = MediaAudioStatus::None;
          state.audioEnded = true;
          return true;
        case AudioOpen::SeekFailed: return false;
        case AudioOpen::Refused: break;
      }
      // #1577 / #1407: Media Foundation refused this clip's audio (float PCM in
      // MP4, or a codec it has no decoder for). Play a converted copy instead.
      state.audioProxyRequested = true;
      const auto proxy = audioProxyCache().request(path, mediaAudioProxyDirectory());
      state.audioProxyPath = proxy.proxyPath;
      ::corevideo::core::nativeLogf(
          "[media-audio] %s: Media Foundation refused the audio (hr=0x%08lx); FFmpeg audio copy %s\n", path.c_str(),
          static_cast<unsigned long>(refusal),
          proxy.state == MediaAudioProxyState::Ready ? "cached" :
          proxy.state == MediaAudioProxyState::Converting ? "converting" : "unavailable");
      if (proxy.proxyPath.empty()) return markAudioUnavailable(path, state, proxy.error);
    }
    const auto proxy = audioProxyCache().status(state.audioProxyPath);
    switch (proxy.state) {
      case MediaAudioProxyState::Converting: state.audioStatus = MediaAudioStatus::Converting; return true;
      case MediaAudioProxyState::NoAudio:
        state.audioStatus = MediaAudioStatus::None;
        state.audioEnded = true;
        return true;
      case MediaAudioProxyState::Failed: return markAudioUnavailable(path, state, proxy.error);
      case MediaAudioProxyState::Ready: break;
    }
    state.audioFromProxy = true;
    const auto proxyPath = proxy.proxyPath.u8string();
    HRESULT refusal = S_OK;
    switch (openMediaFoundationAudio(std::string(reinterpret_cast<const char*>(proxyPath.data()), proxyPath.size()),
                                     state, &refusal)) {
      case AudioOpen::Opened: state.audioStatus = MediaAudioStatus::Ok; return true;
      case AudioOpen::SeekFailed: return false;
      case AudioOpen::NoTrack:
      case AudioOpen::Refused: break;
    }
    char reason[96]{};
    std::snprintf(reason, sizeof(reason), "the converted audio did not open (hr=0x%08lx)",
                  static_cast<unsigned long>(refusal));
    return markAudioUnavailable(path, state, reason);
  }

  bool markAudioUnavailable(const std::string& path, AssetState& state, const std::string& reason) {
    state.audioStatus = MediaAudioStatus::Unavailable;
    state.audioUnavailableReason = reason;
    if (!state.audioUnavailable) {
      ::corevideo::core::nativeLogf("[media-audio] %s: AUDIO UNAVAILABLE - %s\n", path.c_str(), reason.c_str());
    }
    state.audioUnavailable = true;
    return false;
  }

  enum class AudioOpen { Opened, NoTrack, Refused, SeekFailed };
  AudioOpen openMediaFoundationAudio(const std::string& file, AssetState& state, HRESULT* refusal) {
    if (!mfStarted_) {
      *refusal = E_FAIL;
      return AudioOpen::Refused;
    }
    ComPtrLite<IMFAttributes> attributes;
    *state.audioCallback.put() = new MediaReadCallback(mediaWake_);
    HRESULT hr = MFCreateAttributes(attributes.put(), 1);
    if (SUCCEEDED(hr)) hr = attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, state.audioCallback.get());
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(widenUtf8(file).c_str(), attributes.get(), state.audioReader.put());
    if (FAILED(hr)) {
      state.audioReader = {};
      *refusal = hr;
      return AudioOpen::Refused;
    }
    selectOnlyStream(state.audioReader.get(), static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), file);
    ComPtrLite<IMFMediaType> mediaType;
    if (FAILED(hr = MFCreateMediaType(mediaType.put())) ||
        FAILED(hr = mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(hr = mediaType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float)) ||
        FAILED(hr = mediaType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000)) ||
        FAILED(hr = mediaType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2)) ||
        FAILED(hr = mediaType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32)) ||
        FAILED(hr = mediaType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 8)) ||
        FAILED(hr = mediaType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 8))) {
      state.audioReader = {};
      *refusal = hr;
      return AudioOpen::Refused;
    }
    const HRESULT selected = state.audioReader->SetCurrentMediaType(
        MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, mediaType.get());
    if (selected == MF_E_INVALIDSTREAMNUMBER) {
      state.audioReader = {};
      return AudioOpen::NoTrack;
    }
    if (FAILED(selected)) {
      state.audioReader = {};
      *refusal = selected;
      return AudioOpen::Refused;
    }
    (void)editTimings(state);  // read with the open, never on a later decode (#1409)
    const auto audioPts = state.clock.elapsed100ns(currentAudioRequestMs_ * 10000);
    const auto seekPts = mediaLoopSeek100ns(audioPts, state.audioLoopOffset);
    if (seekPts > 0) {
      PROPVARIANT position{}; position.vt = VT_I8;
      // The reader seeks in media time; the clock is presentation time.
      position.hVal.QuadPart = (std::max)(LONGLONG{0}, static_cast<LONGLONG>(audioEdit(state).mediaTime100ns(seekPts)));
      if (FAILED(state.audioReader->SetCurrentPosition(GUID_NULL, position))) {
        warnings_.push_back("Media audio could not seek to its shared playback clock.");
        return AudioOpen::SeekFailed;
      }
    }
    return AudioOpen::Opened;
  }

  bool readNextVideoFrame(const std::string& assetId, const std::string& frameSourceId, AssetState& state, int64_t timestampMs) {
    if (state.ffmpegVideo) {
      std::shared_ptr<std::vector<std::uint8_t>> pixels;
      std::int64_t decodedFrameId = 0;
      bool ended = false;
      if (!state.ffmpegVideo->latest(pixels, decodedFrameId, ended)) {
        state.ended = ended;
        return state.lastFrame.hasContent();
      }
      if (decodedFrameId == state.ffmpegPublishedFrameId && state.lastFrame.hasContent()) {
        state.ended = ended;
        return true;
      }
      VideoFrame decoded;
      decoded.participantId = frameSourceId;
      decoded.width = state.ffmpegVideo->width();
      decoded.height = state.ffmpegVideo->height();
      decoded.naturalWidth = decoded.width;
      decoded.naturalHeight = decoded.height;
      decoded.timestampMs = timestampMs;
      decoded.pixelWidth = decoded.width;
      decoded.pixelHeight = decoded.height;
      decoded.pixelStride = decoded.width * 4;
      decoded.frameId = state.ffmpegFrameIdBase + decodedFrameId;
      decoded.pixels = std::move(pixels);
      state.lastFrame = std::move(decoded);
      state.ffmpegPublishedFrameId = decodedFrameId;
      state.ended = ended;
      return true;
    }
    if (!state.reader) {
      return false;
    }
    retryGpuVideo(assetId, state);
    if (!state.reader) return state.lastFrame.hasContent();
    if (state.gpuVideo) return readNextGpuVideoFrame(assetId, frameSourceId, state, timestampMs);
    DWORD streamIndex = 0;
    DWORD flags = 0;
    LONGLONG sampleTime = 0;
    ComPtrLite<IMFSample> sample;
    const HRESULT read = state.videoCallback->take(
        state.reader.get(), MF_SOURCE_READER_FIRST_VIDEO_STREAM, &flags, &sampleTime, sample.put());
    if (FAILED(read)) {
      warnings_.push_back("Media asset " + assetId + " failed while decoding a video frame.");
      return false;
    }
    if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
      state.ended = true;
      if (!state.lastFrame.hasContent()) {
        warnings_.push_back("Media asset " + assetId + " ended before a video frame could be decoded.");
      }
      return state.lastFrame.hasContent();
    }
    if (!sample) {
      return state.lastFrame.hasContent();
    }
    if (state.skipVideoThrough100ns >= 0) {
      // Resuming on the CPU after a mid-clip GPU failure: these were shown.
      if (editTimings(state).video.presentationTime100ns(sampleTime) <= state.skipVideoThrough100ns)
        return state.lastFrame.hasContent();
      state.skipVideoThrough100ns = -1;
    }
    ComPtrLite<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.put()))) {
      warnings_.push_back("Media asset " + assetId + " produced a video sample that could not be copied.");
      return false;
    }
    BYTE* data = nullptr;
    DWORD maxLength = 0;
    DWORD currentLength = 0;
    if (FAILED(buffer->Lock(&data, &maxLength, &currentLength)) || !data || currentLength == 0) {
      warnings_.push_back("Media asset " + assetId + " produced an empty video sample.");
      return false;
    }
    ComPtrLite<IMFMediaType> currentType;
    UINT32 width = 0;
    UINT32 height = 0;
    if (SUCCEEDED(state.reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, currentType.put()))) {
      MFGetAttributeSize(currentType.get(), MF_MT_FRAME_SIZE, &width, &height);
    }
    if (width == 0 || height == 0 || currentLength < width * height * 4u) {
      buffer->Unlock();
      warnings_.push_back("Media asset " + assetId + " produced an invalid RGB32 video frame.");
      return false;
    }
    const int stride = static_cast<int>(width) * 4;
    static core::FrameAllocationFailures allocationFailures("media-decoder-mf");
    const size_t frameBytes = static_cast<size_t>(stride) * static_cast<size_t>(height);
    auto pixels = core::tryMakeFrameBuffer(frameBytes);
    if (!pixels) {
      // #728: the sample is consumed and dropped; the clip holds its last frame.
      buffer->Unlock();
      allocationFailures.note(frameBytes);
      return state.lastFrame.hasContent();
    }
    std::memcpy(pixels->data(), data, pixels->size());
    buffer->Unlock();

    // MFVideoFormat_RGB32 is BGRX, not BGRA: the high byte is padding and many
    // H.264 decoders leave it at zero. The compositor samples this buffer as
    // BGRA and uses source alpha, so an untouched BGRX frame decodes correctly
    // but becomes completely transparent over the scene underneath. Video is
    // always opaque at this stage; graphics transparency is handled by the
    // still-image/overlay paths.
    for (size_t offset = 3; offset < pixels->size(); offset += 4) {
      (*pixels)[offset] = 0xff;
    }

    VideoFrame frame;
    frame.participantId = frameSourceId;
    frame.width = static_cast<int>(width);
    frame.height = static_cast<int>(height);
    frame.naturalWidth = frame.width;
    frame.naturalHeight = frame.height;
    frame.timestampMs = timestampMs;
    frame.pixelWidth = frame.width;
    frame.pixelHeight = frame.height;
    frame.pixelStride = stride;
    state.decodedVideoPts = editTimings(state).video.presentationTime100ns(sampleTime);
    LONGLONG duration = 0; sample->GetSampleDuration(&duration);
    state.decodedVideoDuration = duration;
    frame.frameId = ++state.frameId;
    frame.pixels = std::move(pixels);
    state.lastFrame = std::move(frame);
    return true;
  }

  bool readNextAudioFrame(const std::string& assetId, AssetState& state, int64_t timestampMs, AudioFrame& frame) {
    if (!state.audioReader) {
      return false;
    }
    DWORD streamIndex = 0;
    DWORD flags = 0;
    LONGLONG sampleTime = 0;
    ComPtrLite<IMFSample> sample;
    const HRESULT read = state.audioCallback->take(
        state.audioReader.get(), MF_SOURCE_READER_FIRST_AUDIO_STREAM, &flags, &sampleTime, sample.put());
    if (FAILED(read)) {
      warnings_.push_back("Media asset " + assetId + " failed while decoding Program audio.");
      return false;
    }
    if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
      state.audioEnded = true;
      return false;
    }
    if (!sample) {
      return false;
    }

    ComPtrLite<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.put()))) {
      warnings_.push_back("Media asset " + assetId + " audio sample could not be copied.");
      return false;
    }
    BYTE* data = nullptr;
    DWORD maxLength = 0;
    DWORD currentLength = 0;
    if (FAILED(buffer->Lock(&data, &maxLength, &currentLength)) || !data || currentLength < sizeof(float)) {
      return false;
    }

    ComPtrLite<IMFMediaType> currentType;
    UINT32 sampleRate = 48000;
    UINT32 channels = 2;
    if (SUCCEEDED(state.audioReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, currentType.put()))) {
      UINT32 typeSampleRate = 0;
      UINT32 typeChannels = 0;
      if (SUCCEEDED(currentType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &typeSampleRate)) && typeSampleRate > 0) {
        sampleRate = typeSampleRate;
      }
      if (SUCCEEDED(currentType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &typeChannels)) && typeChannels > 0) {
        channels = typeChannels;
      }
    }
    const size_t floatCount = static_cast<size_t>(currentLength / sizeof(float));
    if (channels == 0 || floatCount < channels) {
      buffer->Unlock();
      return false;
    }
    // #1409: map the chunk onto the track's edit. Priming (and any media
    // before the edit) is dropped, so the clip's first presented sample plays
    // at 0 with its first picture; media past the edit's end is dropped too,
    // so a loop repeats at the edit's length, the same period as its video.
    const auto& edit = audioEdit(state);
    const auto trimmed = trimAudioChunkToEdit(edit, sampleTime, floatCount / channels, static_cast<int>(sampleRate));
    if (trimmed.pastEnd) {
      buffer->Unlock();
      state.audioEnded = true;
      state.audioEndPts = state.audioLoopOffset + edit.presentationEnd100ns();
      return false;
    }
    const auto* samples = reinterpret_cast<const float*>(data);
    std::vector<float> pcm(samples + trimmed.dropFrames * channels,
                           samples + (trimmed.dropFrames + trimmed.keepFrames) * channels);
    buffer->Unlock();

    frame.sampleRate = static_cast<int>(sampleRate);
    frame.channels = static_cast<int>(channels);
    frame.timestampMs = timestampMs;
    frame.voiceActive = true;
    // A chunk wholly before the edit (the priming) is consumed with nothing to
    // append: true with no samples, so the caller reads on instead of stopping.
    if (trimmed.keepFrames == 0) return true;
    state.decodedAudioPts = trimmed.firstSample * 10000000 / static_cast<int64_t>(sampleRate) + state.audioLoopOffset;
    state.audioEndPts = (trimmed.firstSample + static_cast<int64_t>(trimmed.keepFrames)) * 10000000 /
                        static_cast<int64_t>(sampleRate) + state.audioLoopOffset;
    frame.sampleCount = static_cast<int>(trimmed.keepFrames);
    frame.pcm = std::move(pcm);
    return true;
  }

  std::function<void()> mediaWake_;
  bool prefetchingVideo_ = false;
  int64_t currentAudioRequestMs_ = 0;
  bool comInitialized_ = false;
  bool mfStarted_ = false;
  // #1590: this decoder's GPU decode device and frame pools, created on the
  // first video open and kept across reopens (a loop reopens every pass).
  std::unique_ptr<MediaGpuVideoFrames> gpuFrames_;
  uint64_t gpuReaderTokens_ = 0, gpuPendingToken_ = 0;
  static constexpr int64_t kGpuRetryMs = 2000, kGpuRetryMaxMs = 60000;
  ComPtrLite<IWICImagingFactory> wicFactory_;
  std::map<std::string, AssetState> states_;
  std::vector<std::string> warnings_;
};

}  // namespace

std::function<std::unique_ptr<IMediaDecoder>()> createMediaFoundationMediaDecoderFactory() {
  return [] { return std::unique_ptr<IMediaDecoder>(new MediaFoundationMediaFrameSource()); };
}

}  // namespace corevideo::modules

#else

namespace corevideo::modules {

std::function<std::unique_ptr<IMediaDecoder>()> createMediaFoundationMediaDecoderFactory() {
  return {};
}

}  // namespace corevideo::modules

#endif
