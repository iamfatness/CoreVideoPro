#include "modules/RecordingCutTimeline.h"
#include "core/BoundedAsyncLog.h"
#include <deque>
#include <limits>
#include "modules/IsoFrameConform.h"
#include "modules/IsoEncoderInputSeam.h"
#include "modules/IsoOutputWatermark.h"
#include "modules/Interfaces.h"
#include "modules/MfVideoColourTags.h"
#include "modules/VideoColourTags.h"
#include "modules/EncoderCapacityProbe.h"
#include "modules/IsoEncoderAdmission.h"
#include "modules/IsoEncoderPlacement.h"
#include "modules/RecordingPtsClock.h"
#include "modules/RecordingProgramContinuity.h"
#include "modules/RecordingTrackWorker.h"
#include "modules/RecordingTimedByteStream.h"
#include "modules/RecordingCloseBounds.h"
#include "modules/RecordingQueuePolicy.h"
#include "modules/RecordingAudioContinuity.h"
#include "modules/RecordingWriteStallQa.h"

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_MF_ENCODER

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "modules/D3DIsoFrameConformer.h"
#include "modules/AsyncMftLifecycle.h"
#include "RecordingMulticamTimeline.h"
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <objbase.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace corevideo::modules {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kDefaultWidth = 1920;
constexpr int kDefaultHeight = 1080;
constexpr int kDefaultFps = 30;

std::string hresultString(HRESULT result) {
  std::ostringstream stream;
  stream << "0x" << std::hex << std::uppercase << static_cast<unsigned long>(result);
  return stream.str();
}

// Map a recording-command video codec name to an MF output subtype. Anything we
// do not explicitly recognize falls back to H.264, which is the guaranteed-
// compatible MP4 baseline.
GUID videoSubtypeForCodec(const std::string& codec) {
  if (codec == "hevc" || codec == "h265" || codec == "hvc1") {
    return MFVideoFormat_HEVC;
  }
  return MFVideoFormat_H264;
}

std::string canonicalVideoCodecName(const std::string& codec) {
  if (codec == "hevc" || codec == "h265" || codec == "hvc1") {
    return "hevc";
  }
  return "h264";
}

EncoderProbeKey recordingProbeKey(const RecordingSessionRequest& request) {
  EncoderProbeKey key{
      canonicalVideoCodecName(request.videoCodec.empty() ? "h264" : request.videoCodec),
      request.width > 0 ? request.width : kDefaultWidth,
      request.height > 0 ? request.height : kDefaultHeight,
      request.fps > 0 ? request.fps : kDefaultFps};
  // Use the largest known canvas for the shared Program and ISO encoder budget.
  for (const auto& source : request.isoSources) {
    if (source.targetWidth > 0 && source.targetHeight > 0 &&
        int64_t{source.targetWidth} * source.targetHeight > int64_t{key.width} * key.height) {
      key.width = source.targetWidth;
      key.height = source.targetHeight;
    }
  }
  return key;
}

// The input pixel format a writer accepts. Program keeps BGRA (RGB32); ISO Zoom
// sources feed NV12 so raw I420 needs no CPU color-convert (spec §2b) — a cheap
// plane interleave (below) runs on the async encoder thread, never a lock.
enum class VideoInput { Bgra, Nv12 };

// Colour labels (#1452). Every writer states on its MF media types what its
// samples are, so the H.264/HEVC VUI and the MP4 colr box are never left
// unspecified or wrong:
//   - Program NV12 comes from the compositor's GPU tap: BT.709 LIMITED range
//     (Bt709Limited.h). Before #1452 the tap was BT.601 and this said BT.709
//     FULL range, so players lifted blacks and decoded colours with the wrong
//     matrix.
//   - ISO NV12 is Zoom/capture I420 passed through without a colour convert,
//     so it carries that source's own matrix and range (isoI420ColourTags):
//     Zoom is full-range BT.709 at the core.
//   - BGRA input (Program away from the 1080p tap, capture ISOs): the output
//     type carries the Program tags so Media Foundation's own R'G'B' -> Y'CbCr
//     step converts to, and labels, BT.709 limited.

// Cheap I420 (planar Y/U/V) -> NV12 (Y plane + interleaved UV) conversion. No
// color-space math, just a chroma-plane interleave; runs on the async encoder
// writer thread (off coreMutex / the audio worker). `w`/`h` must be even (Zoom
// I420 always is — hasI420() guarantees it). `out` is resized to w*h*3/2.
void i420ToNv12(const uint8_t* i420, int w, int h, std::vector<uint8_t>& out) {
  const size_t ySize = static_cast<size_t>(w) * static_cast<size_t>(h);
  const size_t chromaW = static_cast<size_t>(w) / 2;
  const size_t chromaH = static_cast<size_t>(h) / 2;
  const size_t uSize = chromaW * chromaH;
  out.resize(ySize + uSize * 2);
  std::memcpy(out.data(), i420, ySize);
  const uint8_t* u = i420 + ySize;
  const uint8_t* v = i420 + ySize + uSize;
  uint8_t* uv = out.data() + ySize;
  for (size_t i = 0; i < uSize; ++i) {
    uv[2 * i] = u[i];
    uv[2 * i + 1] = v[i];
  }
}

// ISO-2: normalize a raw-stem PCM buffer to interleaved STEREO (the ISO writers'
// uniform AAC layout). Mono → duplicated L/R; stereo → passed through; >2ch →
// first two channels. `out` is resized to frameCount*2. Runs on the async
// encoder writer thread (off every lock).
void toStereo(const std::vector<float>& in, int channels, int frameCount, std::vector<float>& out, int skipFrames = 0) {
  out.resize(static_cast<size_t>(frameCount) * 2);
  const int ch = channels > 0 ? channels : 1;
  const size_t have = in.size();
  for (int i = 0; i < frameCount; ++i) {
    const size_t base = (static_cast<size_t>(i) + skipFrames) * ch;
    float l = 0.0f;
    float r = 0.0f;
    if (base < have) {
      l = in[base];
      r = ch >= 2 && base + 1 < have ? in[base + 1] : l;  // mono → both channels
    }
    out[static_cast<size_t>(i) * 2] = l;
    out[static_cast<size_t>(i) * 2 + 1] = r;
  }
}

// Sanitize a roster/display name into a safe MP4 file-name fragment (spec §5):
// keep alphanumerics, space→'-', dash/underscore; drop everything else; collapse
// runs; trim; cap length; fall back to a stable token so a file is always named.
std::string sanitizeForFilename(const std::string& name, const std::string& fallback) {
  std::string out;
  out.reserve(name.size());
  bool lastDash = false;
  for (char c : name) {
    const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    if (alnum || c == '_') {
      out.push_back(c);
      lastDash = false;
    } else if (c == ' ' || c == '-' || c == '.') {
      if (!out.empty() && !lastDash) {
        out.push_back('-');
        lastDash = true;
      }
    }
    // all other characters (incl. path separators, control chars) are dropped
    if (out.size() >= 48) break;
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  if (out.empty()) {
    // Derive a token from the fallback id (strip scheme + unsafe chars).
    for (char c : fallback) {
      const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
      if (alnum) out.push_back(c);
      if (out.size() >= 32) break;
    }
  }
  if (out.empty()) out = "source";
  return out;
}

// Per-session subfolder timestamp `yyyymmdd-hhmmss` (local time).
std::string sessionTimestampFolder() {
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tmBuf{};
#if defined(_WIN32)
  localtime_s(&tmBuf, &now);
#else
  localtime_r(&now, &tmBuf);
#endif
  char out[32] = {0};
  std::strftime(out, sizeof(out), "%Y%m%d-%H%M%S", &tmBuf);
  return std::string(out);
}

std::string jsonEscape(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 8);
  for (char c : in) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(c);
        }
    }
  }
  return out;
}

// A single MP4 sink writer (program or one ISO participant). Owns its own video
// + audio stream indices and per-stream timing, so program and ISO writers stay
// independent and individually finalizable.
class Mp4Writer {
 public:
  bool open(const std::filesystem::path& path, int width, int height, int fps, int bitrateMbps,
            const std::string& codec, std::string& errorOut, VideoInput videoInput = VideoInput::Bgra,
            bool enableHardwareTransforms = true, bool variableVideoDurations = false,
            VideoColourTags colourTags = programOutputColourTags()) {
    // RESET ALL per-session state before configuring the new sink writer. This
    // writer object is REUSED across recording sessions (every encoder start()
    // reopens it), and stream indices / audioConfigured_ describe the PREVIOUS
    // IMFSinkWriter. A stale audioConfigured_==true made ensureAudioStream skip
    // AddStream on the new writer, so every audio WriteSample hit the missing
    // stream index and failed with MF_E_INVALIDSTREAMNUMBER (0xC00D36B3) — a
    // video-only MP4 while the master bus carried live program audio (the
    // 2026-07-13 alpha-blocking zero-audio-recording bug: start-program-output
    // opened generation 1, start-recording-session reopened generation 2).
    // The previous writer is handed to the MFT lifecycle reaper (its final
    // Release waits out a grace period), so its sink and file are shut down and
    // closed HERE, as the Finalize path does: the old file is never held open
    // for the grace, and reopening the same path cannot hit a sharing violation.
    retireSinkWriter();
    if (mediaSink_) (void)mediaSink_->Shutdown();
    mediaSink_.Reset();
    if (byteStream_) (void)byteStream_->Close();
    byteStream_.Reset();
    timedStream_ = nullptr;
    encoderPath_.clear();
    videoOutputType_.Reset();
    videoInputType_.Reset();
    audioOutputType_.Reset();
    audioInputType_.Reset();
    enableHardwareTransforms_ = enableHardwareTransforms;
    variableVideoDurations_ = variableVideoDurations;
    pendingVideoSample_.Reset();
    open_ = false;
    writing_ = false;
    audioConfigured_ = false;
    videoStreamIndex_ = 0;
    audioStreamIndex_ = 0;
    videoFrameCount_ = 0;
    videoPrerollFrameCount_ = 0; videoTailFrameCount_ = 0;
    audioPrerollSampleCount_ = 0; audioTailSampleCount_ = 0;
    audioPacketCount_ = 0;
    audioSampleCount_ = 0;
    muxAudioSampleCount_ = 0;
    audioWriteFailureCount_ = 0;
    audioTypeRetries_ = 0;
    audioEncoderRestarts_ = 0;
    drainStalled_ = false;
    audioTypeRefusals_ = 0;
    audioUnrecoveredRun_ = 0;
    slowVideoWritesLogged_ = 0;
    bytesWritten_ = 0;
    lastVideoBuffer_.Reset();
    lastVideoPts100ns_ = -1;
    lastVideoEnd100ns_ = 0;
    lastAudioEnd100ns_ = 0;
    maxAudioPtsEnd100ns_ = 0;
    lastVideoHold100ns_ = 0;
    videoHoldFrameCount_ = 0;
    videoFramesBehindHold_ = 0;
    pendingIsHold_ = false;
    stallMaxQueuedBytes_ = 0;
    videoHoldFailureLogged_ = false;
    path_ = path;
    videoInput_ = videoInput;
    // NV12 requires even luma dimensions; floor to even (Zoom I420 is already even).
    width_ = videoInput == VideoInput::Nv12 ? std::max(2, width & ~1) : std::max(2, width);
    height_ = videoInput == VideoInput::Nv12 ? std::max(2, height & ~1) : std::max(2, height);
    fps_ = std::max(1, fps);
    frameDuration100ns_ = 10'000'000LL / fps_;
    videoCodec_ = canonicalVideoCodecName(codec);

    // ---- Video stream ----
    ComPtr<IMFMediaType> outputType;
    HRESULT result = MFCreateMediaType(&outputType);
    if (FAILED(result)) {
      errorOut = "create video output type: " + hresultString(result);
      return false;
    }
    outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outputType->SetGUID(MF_MT_SUBTYPE, videoSubtypeForCodec(codec));
    outputType->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(std::max(1, bitrateMbps) * 1'000'000));
    outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outputType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(width_), static_cast<UINT32>(height_));
    MFSetAttributeRatio(outputType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
    MFSetAttributeRatio(outputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    // NV12 is written as delivered, so the output says what the samples are.
    // BGRA is converted by Media Foundation, which takes its target from here.
    applyMfColourTags(outputType.Get(), videoInput == VideoInput::Nv12 ? colourTags : programOutputColourTags());

    videoOutputType_ = outputType;

    ComPtr<IMFMediaType> inputType;
    result = MFCreateMediaType(&inputType);
    if (FAILED(result)) {
      errorOut = "create video input type: " + hresultString(result);
      return false;
    }
    inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (videoInput_ == VideoInput::Nv12) {
      // NV12: top-down (positive stride = luma width), Y plane then interleaved
      // UV. Zoom ISO frames arrive I420 and are plane-interleaved to NV12 on the
      // async encoder thread — no CPU color-convert (spec §2b).
      inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
      inputType->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(width_));
      applyMfColourTags(inputType.Get(), colourTags);
    } else {
      inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
      // Top-down BGRA: negative stride so row 0 is the top scanline, matching the
      // ProgramFrame preview/shared-texture layout.
      inputType->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(-(width_ * 4)));
    }
    MFSetAttributeSize(inputType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(width_), static_cast<UINT32>(height_));
    MFSetAttributeRatio(inputType.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
    MFSetAttributeRatio(inputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    videoInputType_ = inputType;

    open_ = true;
    return true;
  }

  // Lazily configures the AAC audio stream the first time real audio arrives.
  // BeginWriting is deferred until both streams are configured, so the audio
  // stream can still be added after the first video frames.
  bool ensureAudioStream(int channels, int sampleRate, int audioBitrateKbps, std::string& errorOut) {
    if (!open_ || audioConfigured_) {
      return audioConfigured_;
    }
    audioChannels_ = std::clamp(channels, 1, 2);
    audioSampleRate_ = sampleRate > 0 ? sampleRate : 48000;
    audioBitrateKbps_ = std::clamp(audioBitrateKbps, 32, 512);

    ComPtr<IMFMediaType> outputType;
    HRESULT result = MFCreateMediaType(&outputType);
    if (FAILED(result)) {
      errorOut = "create AAC output type: " + hresultString(result);
      return false;
    }
    outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    outputType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    outputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    outputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(audioSampleRate_));
    outputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(audioChannels_));
    outputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, static_cast<UINT32>((audioBitrateKbps_ * 1000) / 8));
    outputType->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

    audioOutputType_ = outputType;

    ComPtr<IMFMediaType> inputType;
    result = MFCreateMediaType(&inputType);
    if (FAILED(result)) {
      errorOut = "create PCM input type: " + hresultString(result);
      return false;
    }
    inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    inputType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    inputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    inputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(audioSampleRate_));
    inputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(audioChannels_));
    inputType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, static_cast<UINT32>(audioChannels_ * 2));
    inputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                         static_cast<UINT32>(audioSampleRate_ * audioChannels_ * 2));

    audioInputType_ = inputType;

    audioConfigured_ = true;
    return true;
  }

  bool beginWriting(std::string& errorOut) {
    if (!open_ || writing_) {
      return open_;
    }
    // The writer instantiates its (hardware) encoder MFT here: under the MFT
    // lifecycle gate, so it never overlaps another MFT's Shutdown or final
    // Release (#1506). The gate is never held across a wait; its worst hold is
    // measured (asyncMftLifecycleCounters().gateHoldMaxUs).
    auto mftGate = lockAsyncMftLifecycle("recording BeginWriting");
    HRESULT result = createFragmentedSink(errorOut);
    if (FAILED(result)) {
      return false;
    }
    result = sinkWriter_->BeginWriting();
    if (FAILED(result)) {
      errorOut = "begin MP4 writing: " + hresultString(result);
      return false;
    }
    writing_ = true;
    sampleWriteUs_ = sampleWriteMaxUs_ = lengthReadUs_ = 0;
    nextWriterDiagnostic_ = std::chrono::steady_clock::now();
    ComPtr<IMFSinkWriterEx> extended;
    if (SUCCEEDED(sinkWriter_.As(&extended))) {
      for (DWORD index = 0; index < 8; ++index) {
        GUID category{};
        ComPtr<IMFTransform> transform;
        if (FAILED(extended->GetTransformForStream(videoStreamIndex_, index, &category, &transform))) break;
        ComPtr<IMFAttributes> attributes;
        GUID clsid{}; WCHAR name[256]{}; UINT32 length = 0;
        bool hardwareMft = false;
        if (SUCCEEDED(transform->GetAttributes(&attributes))) {
          attributes->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &clsid);
          attributes->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, &length);
          // #935: a hardware MFT carries its device symbolic link / vendor id in
          // its own attribute store; the OS software H.264 MFT carries neither.
          UINT32 attributeLength = 0;
          hardwareMft = SUCCEEDED(attributes->GetStringLength(MFT_ENUM_HARDWARE_URL_Attribute, &attributeLength)) ||
                        SUCCEEDED(attributes->GetStringLength(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &attributeLength));
        }
        if (category == MFT_CATEGORY_VIDEO_ENCODER) {
          encoderPath_ = hardwareMft ? "hardware" : "software";
          if (hardwareMft && !encoderMft_) {
            // Our own reference: the encoder MFT's final Release happens on the
            // lifecycle reaper after the grace, whoever drops theirs first.
            encoderMft_ = transform;
            noteAsyncMftCreated();
          }
        }
        WCHAR id[40]{}; StringFromGUID2(clsid, id, 40);
        char idUtf8[80]{}, nameUtf8[768]{};
        WideCharToMultiByte(CP_UTF8, 0, id, -1, idUtf8, sizeof(idUtf8), nullptr, nullptr);
        WideCharToMultiByte(CP_UTF8, 0, name, -1, nameUtf8, sizeof(nameUtf8), nullptr, nullptr);
        ::corevideo::core::nativeLogf("[recording-transform] file=%s index=%lu clsid=%s name=%s encoder=%s\n",
            path_.filename().string().c_str(), static_cast<unsigned long>(index), idUtf8, nameUtf8,
            category == MFT_CATEGORY_VIDEO_ENCODER ? (hardwareMft ? "hardware" : "software") : "-");
      }
    }
    return true;
  }

  // #935: "hardware" | "software" from the instantiated encoder MFT; empty
  // before BeginWriting or when the sink writer exposed no encoder transform.
  const std::string& encoderPath() const { return encoderPath_; }

  // Writes one BGRA frame. `bgra` is tightly packed top-down at `srcStride`
  // bytes per row; pixels outside the configured size are letterbox/cropped to
  // fit so a resolution mismatch never corrupts the stream.
  bool writeVideo(const uint8_t* bgra, int srcWidth, int srcHeight, int srcStride, LONGLONG pts100ns,
                  std::string& errorOut) {
    if (!writing_ || bgra == nullptr) {
      return false;
    }
    const int dstStride = width_ * 4;
    const DWORD byteCount = static_cast<DWORD>(dstStride) * static_cast<DWORD>(height_);

    ComPtr<IMFMediaBuffer> buffer;
    HRESULT result = MFCreateMemoryBuffer(byteCount, &buffer);
    if (FAILED(result)) {
      errorOut = "allocate video buffer: " + hresultString(result);
      return false;
    }
    BYTE* locked = nullptr;
    DWORD maxLength = 0;
    DWORD currentLength = 0;
    result = buffer->Lock(&locked, &maxLength, &currentLength);
    if (FAILED(result)) {
      errorOut = "lock video buffer: " + hresultString(result);
      return false;
    }
    const int copyWidth = std::min(srcWidth, width_) * 4;
    const int copyRows = std::min(srcHeight, height_);
    for (int y = 0; y < height_; ++y) {
      BYTE* dstRow = locked + static_cast<size_t>(y) * dstStride;
      if (y < copyRows) {
        const uint8_t* srcRow = bgra + static_cast<size_t>(y) * srcStride;
        std::memcpy(dstRow, srcRow, static_cast<size_t>(copyWidth));
        if (copyWidth < dstStride) {
          std::memset(dstRow + copyWidth, 0, static_cast<size_t>(dstStride - copyWidth));
        }
      } else {
        std::memset(dstRow, 0, static_cast<size_t>(dstStride));
      }
    }
    buffer->Unlock();
    buffer->SetCurrentLength(byteCount);

    // The fragmented MF sink rebases each track to its own first sample even
    // when callers provide a shared epoch. Pin video to that epoch explicitly:
    // if the first camera frame arrives late, hold that real frame from t=0
    // until its actual capture PTS instead of letting MF erase the offset.
    if (videoFrameCount_ == 0 && pts100ns > frameDuration100ns_) {
      ComPtr<IMFMediaBuffer> black;
      result = MFCreateMemoryBuffer(byteCount, &black);
      BYTE* blackPixels = nullptr;
      DWORD blackMax = 0;
      DWORD blackLength = 0;
      if (FAILED(result) || FAILED(black->Lock(&blackPixels, &blackMax, &blackLength))) {
        errorOut = "allocate video pre-roll buffer: " + hresultString(result);
        return false;
      }
      std::memset(blackPixels, 0, byteCount);
      black->Unlock();
      black->SetCurrentLength(byteCount);
      ComPtr<IMFSample> preroll;
      result = MFCreateSample(&preroll);
      if (FAILED(result)) {
        errorOut = "create video pre-roll sample: " + hresultString(result);
        return false;
      }
      preroll->AddBuffer(black.Get());
      preroll->SetSampleTime(0);
      preroll->SetSampleDuration(frameDuration100ns_);
      result = writeVideoSample(preroll.Get());
      if (FAILED(result)) {
        errorOut = "write video pre-roll sample: " + hresultString(result);
        return false;
      }
      ++videoFrameCount_;
      ++videoPrerollFrameCount_;
    }

    ComPtr<IMFSample> sample;
    result = MFCreateSample(&sample);
    if (FAILED(result)) {
      errorOut = "create video sample: " + hresultString(result);
      return false;
    }
    sample->AddBuffer(buffer.Get());
    // Shared-epoch wall-clock PTS from RecordingPtsClock (spec 4.3): frames
    // carry the time they were actually composed, so the video timeline stays
    // aligned with the sample-counted audio track instead of drifting at
    // (muxed fps / nominal fps) of real time. The ISO sample writer replaces
    // nominal durations with capture PTS deltas before fragmented muxing.
    sample->SetSampleTime(pts100ns);
    sample->SetSampleDuration(frameDuration100ns_);

    result = writeVideoSample(sample.Get());
    if (FAILED(result)) {
      errorOut = "write video sample: " + hresultString(result);
      return false;
    }
    lastVideoBuffer_ = buffer;
    // The sample's PLACED time: a frame re-stamped onto a held slot (#1030)
    // must not leave the bookkeeping behind the file's true last PTS.
    LONGLONG placed100ns = pts100ns;
    if (FAILED(sample->GetSampleTime(&placed100ns))) placed100ns = pts100ns;
    lastVideoPts100ns_ = placed100ns;
    lastVideoEnd100ns_ = placed100ns + frameDuration100ns_;
    ++videoFrameCount_;
    refreshBytesWritten();
    return true;
  }

  // Writes one NV12 frame (Y plane then interleaved UV). `nv12` is tightly packed
  // top-down at the SOURCE size; pixels outside the writer's configured size are
  // cropped and any shortfall is filled black (Y=0) / neutral chroma (UV=128) so
  // a resolution change never corrupts the stream. Used by the Zoom ISO writers.
  bool writeVideoNv12(const uint8_t* nv12, int srcWidth, int srcHeight, LONGLONG pts100ns,
                      std::string& errorOut) {
    if (!writing_ || nv12 == nullptr) {
      return false;
    }
    const int dstY = width_ * height_;
    const int dstUv = width_ * (height_ / 2);
    const DWORD byteCount = static_cast<DWORD>(dstY + dstUv);

    ComPtr<IMFMediaBuffer> buffer;
    HRESULT result = MFCreateMemoryBuffer(byteCount, &buffer);
    if (FAILED(result)) {
      errorOut = "allocate NV12 buffer: " + hresultString(result);
      return false;
    }
    BYTE* locked = nullptr;
    DWORD maxLength = 0;
    DWORD currentLength = 0;
    result = buffer->Lock(&locked, &maxLength, &currentLength);
    if (FAILED(result)) {
      errorOut = "lock NV12 buffer: " + hresultString(result);
      return false;
    }
    const int srcStrideY = srcWidth;
    const int srcStrideUv = srcWidth;  // one interleaved UV row = srcWidth bytes
    const int copyWidth = std::min(srcWidth, width_);
    const int copyRows = std::min(srcHeight, height_);
    // Luma plane.
    for (int y = 0; y < height_; ++y) {
      BYTE* dstRow = locked + static_cast<size_t>(y) * width_;
      if (y < copyRows) {
        std::memcpy(dstRow, nv12 + static_cast<size_t>(y) * srcStrideY, static_cast<size_t>(copyWidth));
        if (copyWidth < width_) std::memset(dstRow + copyWidth, 0, static_cast<size_t>(width_ - copyWidth));
      } else {
        std::memset(dstRow, 0, static_cast<size_t>(width_));
      }
    }
    // Interleaved UV plane (half-height). Round copyWidth up to an even byte count
    // so a UV pair is never split.
    const uint8_t* srcUv = nv12 + static_cast<size_t>(srcStrideY) * srcHeight;
    const int copyUvWidth = std::min(srcWidth, width_) & ~1;
    const int copyUvRows = std::min(srcHeight, height_) / 2;
    for (int y = 0; y < height_ / 2; ++y) {
      BYTE* dstRow = locked + dstY + static_cast<size_t>(y) * width_;
      if (y < copyUvRows) {
        std::memcpy(dstRow, srcUv + static_cast<size_t>(y) * srcStrideUv, static_cast<size_t>(copyUvWidth));
        if (copyUvWidth < width_) std::memset(dstRow + copyUvWidth, 128, static_cast<size_t>(width_ - copyUvWidth));
      } else {
        std::memset(dstRow, 128, static_cast<size_t>(width_));
      }
    }
    buffer->Unlock();
    buffer->SetCurrentLength(byteCount);

    // See the BGRA path above: pin a late-opening Zoom ISO video stream to the
    // recording epoch so MF cannot independently rebase it and destroy sync
    // with the ISO audio stem's leading silence.
    if (videoFrameCount_ == 0 && pts100ns > frameDuration100ns_) {
      ComPtr<IMFMediaBuffer> black;
      result = MFCreateMemoryBuffer(byteCount, &black);
      BYTE* blackPixels = nullptr;
      DWORD blackMax = 0;
      DWORD blackLength = 0;
      if (FAILED(result) || FAILED(black->Lock(&blackPixels, &blackMax, &blackLength))) {
        errorOut = "allocate NV12 pre-roll buffer: " + hresultString(result);
        return false;
      }
      std::memset(blackPixels, 0, static_cast<size_t>(dstY));
      std::memset(blackPixels + dstY, 128, static_cast<size_t>(dstUv));
      black->Unlock();
      black->SetCurrentLength(byteCount);
      ComPtr<IMFSample> preroll;
      result = MFCreateSample(&preroll);
      if (FAILED(result)) {
        errorOut = "create NV12 pre-roll sample: " + hresultString(result);
        return false;
      }
      preroll->AddBuffer(black.Get());
      preroll->SetSampleTime(0);
      preroll->SetSampleDuration(frameDuration100ns_);
      result = writeVideoSample(preroll.Get());
      if (FAILED(result)) {
        errorOut = "write NV12 pre-roll sample: " + hresultString(result);
        return false;
      }
      ++videoFrameCount_;
      ++videoPrerollFrameCount_;
    }

    ComPtr<IMFSample> sample;
    result = MFCreateSample(&sample);
    if (FAILED(result)) {
      errorOut = "create NV12 sample: " + hresultString(result);
      return false;
    }
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(pts100ns);
    sample->SetSampleDuration(frameDuration100ns_);

    result = writeVideoSample(sample.Get());
    if (FAILED(result)) {
      errorOut = "write NV12 sample: " + hresultString(result);
      return false;
    }
    lastVideoBuffer_ = buffer;
    // The sample's PLACED time: a frame re-stamped onto a held slot (#1030)
    // must not leave the bookkeeping behind the file's true last PTS.
    LONGLONG placed100ns = pts100ns;
    if (FAILED(sample->GetSampleTime(&placed100ns))) placed100ns = pts100ns;
    lastVideoPts100ns_ = placed100ns;
    lastVideoEnd100ns_ = placed100ns + frameDuration100ns_;
    ++videoFrameCount_;
    refreshBytesWritten();
    return true;
  }

  // Converts interleaved float PCM [-1,1] to 16-bit and writes one audio sample.
  bool writeAudio(const float* interleaved, int frameCount, LONGLONG pts100ns, std::string& errorOut) {
    if (!writing_ || !audioConfigured_ || interleaved == nullptr || frameCount <= 0) {
      return false;
    }
    // Pin audio to the same epoch too. Program audio may intentionally start
    // after video because of measured DSP/plugin content latency; without this
    // silence MF rebases the first real packet to zero and shortens the track.
    if (audioPacketCount_ == 0 && pts100ns > 0) {
      const int64_t rate = std::max(1, audioSampleRate_);
      const int64_t leadingFrames =
          (pts100ns * rate + 10'000'000LL - 1) / 10'000'000LL;
      if (leadingFrames > 0) {
        const int64_t submittedSamplesBeforePreroll = audioSampleCount_;
        if (!writeAudioSilence(leadingFrames, 0, errorOut)) {
          return false;
        }
        // Operator telemetry counts submitted Program samples, not synthetic
        // epoch padding. Keep the mux endpoint but preserve that public meaning.
        audioSampleCount_ = submittedSamplesBeforePreroll;
        audioPrerollSampleCount_ += leadingFrames;
      }
    }
    pcm16_.resize(static_cast<size_t>(frameCount) * audioChannels_);
    for (size_t i = 0; i < pcm16_.size(); ++i) {
      const float clamped = std::clamp(interleaved[i], -1.0f, 1.0f);
      pcm16_[i] = static_cast<int16_t>(std::lround(clamped * 32767.0f));
    }
    const DWORD byteCount = static_cast<DWORD>(pcm16_.size() * sizeof(int16_t));

    ComPtr<IMFMediaBuffer> buffer;
    HRESULT result = MFCreateMemoryBuffer(byteCount, &buffer);
    if (FAILED(result)) {
      errorOut = "allocate audio buffer: " + hresultString(result);
      return false;
    }
    BYTE* locked = nullptr;
    DWORD maxLength = 0;
    DWORD currentLength = 0;
    result = buffer->Lock(&locked, &maxLength, &currentLength);
    if (FAILED(result)) {
      errorOut = "lock audio buffer: " + hresultString(result);
      return false;
    }
    std::memcpy(locked, pcm16_.data(), byteCount);
    buffer->Unlock();
    buffer->SetCurrentLength(byteCount);

    const auto audioRate = std::max(1, audioSampleRate_);
    // Every muxed PCM block (including preroll/tail silence) occupies adjacent
    // integer sample indices. Round endpoints, never each block independently.
    const LONGLONG muxPts100ns = muxAudioSampleCount_ * 10'000'000LL / audioRate;
    const LONGLONG duration100ns =
        (muxAudioSampleCount_ + frameCount) * 10'000'000LL / audioRate - muxPts100ns;
    ComPtr<IMFSample> sample;
    result = MFCreateSample(&sample);
    if (FAILED(result)) {
      errorOut = "create audio sample: " + hresultString(result);
      return false;
    }
    sample->AddBuffer(buffer.Get());
    // Sample-counted PTS with a shared-epoch base offset (RecordingPtsClock):
    // gapless within the track, aligned to the video timeline at its start.
    sample->SetSampleTime(muxPts100ns);
    sample->SetSampleDuration(duration100ns);

    const auto audioWriteBegin = std::chrono::steady_clock::now();
    result = writeAudioSample(sample.Get());
    if (const auto audioWriteMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - audioWriteBegin).count();
        audioWriteMs >= 250 && slowVideoWritesLogged_ < 5) {
      ++slowVideoWritesLogged_;
      ::corevideo::core::nativeLogf("[recording-writer] audio WriteSample blocked %lld ms file=%s packet=%lld "
          "file_slow_calls=%llu file_longest_ms=%llu\n", static_cast<long long>(audioWriteMs),
          path_.filename().string().c_str(), static_cast<long long>(audioPacketCount_),
          static_cast<unsigned long long>(timedStream_ ? timedStream_->slowCalls() : 0),
          static_cast<unsigned long long>(timedStream_ ? timedStream_->longestMs() : 0));
    }
    if (FAILED(result)) {
      // LOUD failure (rate-limited): a recording quietly muxing zero audio is
      // an alpha-blocking failure mode — log the first drop and every 250th
      // (~every 5s at the 50Hz worker cadence) so it can never hide again.
      ++audioWriteFailureCount_;
      if (audioWriteFailureCount_ == 1 || audioWriteFailureCount_ % 250 == 0) {
        ::corevideo::core::nativeLogf("[recording] audio WriteSample FAILED hr=%s stream=%lu (failure %lld) packet=%lld "
                     "muxSamples=%lld file=%s | %s\n",
                     hresultString(result).c_str(), static_cast<unsigned long>(audioStreamIndex_),
                     static_cast<long long>(audioWriteFailureCount_), static_cast<long long>(audioPacketCount_),
                     static_cast<long long>(muxAudioSampleCount_), path_.string().c_str(),
                     describeStreamsForDiagnostic().c_str());
      }
      errorOut = "write audio sample: " + hresultString(result);
      return false;
    }
    progress_.fetch_add(1, std::memory_order_relaxed);
    logWriterDiagnosticIfDue(std::chrono::steady_clock::now(), "audio");
    ++audioPacketCount_;
    audioSampleCount_ += frameCount;
    muxAudioSampleCount_ += frameCount;
    holdStalledVideo(muxPts100ns + duration100ns);
    // Media Foundation's AAC transform emits one continuous sample-counted
    // stream (including synthetic silence) even when input PTS are sparse.
    // This cumulative endpoint therefore matches the finalized container;
    // pts+duration did not, especially for ISO silence-fill.
    lastAudioEnd100ns_ =
        muxAudioSampleCount_ * 10'000'000LL / std::max(1, audioSampleRate_);
    maxAudioPtsEnd100ns_ = std::max(maxAudioPtsEnd100ns_, pts100ns + duration100ns);
    refreshBytesWritten();
    return true;
  }

  // ISO-2: write `frames` sample-frames of digital silence starting at
  // `ptsStart100ns`, advancing the AAC sample clock so a gated ISO stem stays
  // time-aligned to program (spec §2c). Chunked so a long leading gap (a guest
  // who talks minutes in) never allocates or emits one giant sample. Returns
  // false on the first WriteSample failure (surfaced as an ISO warning by the
  // caller — a stem that silently loses its track is the #286 class).
  bool writeAudioSilence(int64_t frames, LONGLONG ptsStart100ns, std::string& errorOut) {
    if (!writing_ || !audioConfigured_ || frames <= 0) {
      return true;  // nothing to do (not a failure)
    }
    constexpr int64_t kChunkFrames = 4800;  // 0.1s at 48kHz — bounded sample size
    const int64_t rate = std::max(1, audioSampleRate_);
    std::vector<float> zeros(static_cast<size_t>(std::min<int64_t>(frames, kChunkFrames)) *
                                 static_cast<size_t>(audioChannels_),
                             0.0f);
    int64_t remaining = frames;
    int64_t emitted = 0;
    while (remaining > 0) {
      const int chunk = static_cast<int>(std::min<int64_t>(remaining, kChunkFrames));
      const LONGLONG pts = ptsStart100ns + emitted * 10'000'000LL / rate;
      if (!writeAudio(zeros.data(), chunk, pts, errorOut)) {
        return false;
      }
      remaining -= chunk;
      emitted += chunk;
    }
    return true;
  }

  // Bring both tracks to one common endpoint before Finalize. Zoom camera
  // delivery is intentionally bursty (a quiet/static participant may not hand
  // us a fresh frame for hundreds of milliseconds), while Program audio/video
  // traverse independently bounded queues. Without an explicit close-time
  // reconcile, valid live takes ended with 0.4-1.7s A/V duration deltas.
  // Preserve content: pad a short audio tail with silence, or hold the last
  // real video buffer to the audio endpoint. No speech or real frame is cut.
  bool reconcileTail(std::string& errorOut, bool extendPendingProgramPicture = false) {
    if (!writing_ || !audioConfigured_ || videoFrameCount_ <= 0 || audioPacketCount_ <= 0 ||
        !lastVideoBuffer_) {
      return true;
    }

    const LONGLONG targetEnd100ns = std::max(lastVideoEnd100ns_, lastAudioEnd100ns_);
    ::corevideo::core::nativeLogf("[recording] reconcile file=%s videoEnd=%.3fs audioEnd=%.3fs "
                 "audioPtsEnd=%.3fs muxAudioSamples=%lld rate=%d target=%.3fs\n",
                 path_.filename().string().c_str(), lastVideoEnd100ns_ / 10'000'000.0,
                 lastAudioEnd100ns_ / 10'000'000.0, maxAudioPtsEnd100ns_ / 10'000'000.0,
                 static_cast<long long>(muxAudioSampleCount_), audioSampleRate_,
                 targetEnd100ns / 10'000'000.0);
    if (lastAudioEnd100ns_ < targetEnd100ns) {
      const LONGLONG delta = targetEnd100ns - lastAudioEnd100ns_;
      const int64_t rate = std::max(1, audioSampleRate_);
      const int64_t frames =
          (delta * rate + 10'000'000LL - 1) / 10'000'000LL;  // ceil to one PCM frame
      if (!writeAudioSilence(frames, lastAudioEnd100ns_, errorOut)) {
        return false;
      }
      audioTailSampleCount_ += frames;
    }

    if (lastVideoEnd100ns_ < targetEnd100ns) {
      if (extendPendingProgramPicture) {
        // Program already retains its final real sample for variable durations.
        // Extend that sample through the accepted audio tail instead of encoding
        // a second copy of its picture. ISO source-hold semantics stay unchanged.
        LONGLONG pts = 0;
        HRESULT result = pendingVideoSample_ ? pendingVideoSample_->GetSampleTime(&pts) : E_UNEXPECTED;
        if (SUCCEEDED(result) && targetEnd100ns <= pts) result = E_INVALIDARG;
        if (SUCCEEDED(result)) result = pendingVideoSample_->SetSampleDuration(targetEnd100ns - pts);
        if (FAILED(result)) {
          errorOut = "extend pending Program picture through audio tail: " + hresultString(result);
          return false;
        }
        lastVideoEnd100ns_ = targetEnd100ns;
        return true;
      }
      // One held sample is sufficient for VFR MP4: its PTS makes the previous
      // real frame persist through the delivery gap, and its nominal duration
      // lands the video endpoint on the shared audio endpoint.
      const LONGLONG pts =
          std::max(lastVideoPts100ns_ + 1, targetEnd100ns - frameDuration100ns_);
      ComPtr<IMFSample> sample;
      HRESULT result = MFCreateSample(&sample);
      if (FAILED(result)) {
        errorOut = "create held-tail video sample: " + hresultString(result);
        return false;
      }
      sample->AddBuffer(lastVideoBuffer_.Get());
      sample->SetSampleTime(pts);
      sample->SetSampleDuration(frameDuration100ns_);
      result = writeVideoSample(sample.Get());
      if (FAILED(result)) {
        errorOut = "write held-tail video sample: " + hresultString(result);
        return false;
      }
      lastVideoPts100ns_ = pts;
      lastVideoEnd100ns_ = pts + frameDuration100ns_;
      ++videoFrameCount_;
      ++videoTailFrameCount_;
      refreshBytesWritten();
    }
    return true;
  }

  bool finalize(std::string* errorOut = nullptr, bool discardEmptyPreparation = false) {
    // A source may change format before the common recording epoch exists.
    // Such a writer contains no take samples; MF cannot finalize an empty MP4.
    // Only that explicit preparation reset may discard it. A real take keeps
    // the normal finalize/error path, including a failed empty recording.
    if (discardEmptyPreparation && (videoFrameCount_ != 0 || audioPacketCount_ != 0 || pendingVideoSample_)) {
      if (errorOut) *errorOut = "cannot discard preparation after media was accepted";
      return false;
    }
    HRESULT finalizeResult = S_OK;
    if (writing_ && sinkWriter_ && !discardEmptyPreparation) {
      finalizeResult = flushPendingVideoSample();
      // Finalize is documented to place end-of-segment markers itself, but
      // several concurrent hardware H.264 transforms returned files whose
      // processed video timestamp lagged the last accepted input by up to one
      // second. Signal EOS explicitly and give the transform a bounded chance
      // to drain before asking the fragmented MP4 sink to close its moov.
      // #1636: the bound is on a STALLED drain, not on a slow one. A starved
      // CPU (or a software encoder behind a hardware session shortage) may
      // still be encoding seconds of queued frames at Stop; waiting while the
      // processed count moves lets every queued frame reach the file, and each
      // move is visible to the file-control lane as progress. Finalize then
      // has only the container to close.
      const HRESULT eosResult = sinkWriter_->NotifyEndOfSegment(MF_SINK_WRITER_ALL_STREAMS);
      if (SUCCEEDED(eosResult)) {
        MF_SINK_WRITER_STATISTICS stats{};
        stats.cb = sizeof(stats);
        // Short: a hardware encoder may hold its last picture until Finalize
        // (processed 1 of 2 after end of segment), and Finalize drains it
        // anyway, under the close's file-length heartbeat. A stall here only
        // means "go to Finalize now"; it was 2 s, added to every such close.
        constexpr auto kDrainStallBound = std::chrono::milliseconds(500);
        auto lastMove = std::chrono::steady_clock::now();
        // Drained when the last processed timestamp has reached the last
        // received one. Neither count is the test: a Program writer with a
        // colour converter counted processed >= received (13 / 17) while its
        // last processed picture was 0.533 s against 1.838 s received, and
        // processed < received (19 / 31) once fully drained; nor queued bytes,
        // a few hundred of which stay queued after every healthy drain.
        uint64_t lastProcessed = (std::numeric_limits<uint64_t>::max)();
        LONGLONG lastProcessedAt = -1;
        DWORD lastQueued = (std::numeric_limits<DWORD>::max)();
        for (;;) {
          stats = {};
          stats.cb = sizeof(stats);
          if (FAILED(sinkWriter_->GetStatistics(videoStreamIndex_, &stats)) ||
              stats.qwNumSamplesReceived == 0 ||
              stats.llLastTimestampProcessed >= stats.llLastTimestampReceived) {
            break;
          }
          const auto now = std::chrono::steady_clock::now();
          if (stats.qwNumSamplesProcessed != lastProcessed || stats.llLastTimestampProcessed != lastProcessedAt ||
              stats.dwByteCountQueued != lastQueued) {
            lastProcessed = stats.qwNumSamplesProcessed;
            lastProcessedAt = stats.llLastTimestampProcessed;
            lastQueued = stats.dwByteCountQueued;
            lastMove = now;
            progress_.fetch_add(1, std::memory_order_relaxed);
          } else if (now - lastMove >= kDrainStallBound) {
            drainStalled_ = true;
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ::corevideo::core::nativeLogf("[recording] drain file=%s received=%llu encoded=%llu processed=%llu "
                     "lastReceived=%.3fs lastProcessed=%.3fs queued_bytes=%llu held_frames=%lld behind_hold=%lld stall_max_queued_bytes=%llu\n",
                     path_.filename().string().c_str(),
                     static_cast<unsigned long long>(stats.qwNumSamplesReceived),
                     static_cast<unsigned long long>(stats.qwNumSamplesEncoded),
                     static_cast<unsigned long long>(stats.qwNumSamplesProcessed),
                     stats.llLastTimestampReceived / 10'000'000.0,
                     stats.llLastTimestampProcessed / 10'000'000.0,
                     static_cast<unsigned long long>(sinkQueuedBytes()),
                     static_cast<long long>(videoHoldFrameCount_),
                     static_cast<long long>(videoFramesBehindHold_),
                     static_cast<unsigned long long>(stallMaxQueuedBytes_));
      }
      const auto closeResult = sinkWriter_->Finalize();
      progress_.fetch_add(1, std::memory_order_relaxed);
      if (encoderMft_) {
        // Measured, not assumed: did Finalize shut the hardware encoder MFT
        // down on this writer thread (outside the lifecycle gate)?
        ComPtr<IMFShutdown> shutdown;
        MFSHUTDOWN_STATUS status = MFSHUTDOWN_INITIATED;
        const HRESULT statusHr = SUCCEEDED(encoderMft_.As(&shutdown)) && shutdown
                                     ? shutdown->GetShutdownStatus(&status) : E_NOINTERFACE;
        ::corevideo::core::nativeLogf("[recording-transform] after Finalize file=%s encoder MFT %s\n",
            path_.filename().string().c_str(),
            statusHr == MF_E_INVALIDREQUEST ? "not shut down (released later on the lifecycle reaper)"
            : FAILED(statusHr) ? "has no IMFShutdown"
            : status == MFSHUTDOWN_COMPLETED ? "already shut down by Finalize" : "shutdown initiated by Finalize");
      }
      if (SUCCEEDED(finalizeResult)) finalizeResult = closeResult;
    }
    writing_ = false;
    open_ = false;
    retireSinkWriter();
    pendingVideoSample_.Reset();
    lastVideoBuffer_.Reset();
    if (mediaSink_) {
      (void)mediaSink_->Shutdown();
      progress_.fetch_add(1, std::memory_order_relaxed);  // #1636: each close step is progress
    }
    mediaSink_.Reset();
    if (byteStream_) {
      (void)byteStream_->Close();
      progress_.fetch_add(1, std::memory_order_relaxed);
    }
    byteStream_.Reset();
    timedStream_ = nullptr;
    videoOutputType_.Reset();
    videoInputType_.Reset();
    audioOutputType_.Reset();
    audioInputType_.Reset();
    // Prefer the on-disk size once the container is finalized.
    if (!path_.empty() && std::filesystem::exists(path_)) {
      std::error_code error;
      const auto size = std::filesystem::file_size(path_, error);
      if (!error) {
        bytesWritten_ = static_cast<int64_t>(size);
      }
    }
    if (FAILED(finalizeResult)) {
      if (errorOut) {
        // #1638: MF_E_SINK_NO_SAMPLES_PROCESSED. Name it: the file has no media.
        constexpr HRESULT kNoSamplesProcessed = static_cast<HRESULT>(0xC00D4A44L);
        *errorOut = finalizeResult == kNoSamplesProcessed
            ? "no media was written before Stop (" + hresultString(finalizeResult) + ")"
            : "finalize MP4 container: " + hresultString(finalizeResult);
      }
      return false;
    }
    if ((videoFrameCount_ > 0 || audioPacketCount_ > 0) && bytesWritten_ <= 0) {
      if (errorOut) {
        *errorOut = "finalized MP4 is empty despite accepted media samples";
      }
      return false;
    }
    return true;
  }

  bool writing() const { return writing_; }
  // Any thread (#1636): see progress_.
  uint64_t progress() const { return progress_.load(std::memory_order_relaxed); }
  int64_t audioTypeRetries() const { return audioTypeRetries_; }
  int64_t audioEncoderRestarts() const { return audioEncoderRestarts_; }
  bool drainStalled() const { return drainStalled_; }
  // Video samples the media sink has taken from the encoder (writer thread).
  uint64_t videoSamplesProcessed() const {
    if (!sinkWriter_) return 0;
    MF_SINK_WRITER_STATISTICS stats{}; stats.cb = sizeof(stats);
    return SUCCEEDED(sinkWriter_->GetStatistics(videoStreamIndex_, &stats)) ? stats.qwNumSamplesProcessed : 0;
  }
  int64_t audioWriteFailures() const { return audioWriteFailureCount_; }
  // QA seam (#1636): the next `count` audio WriteSample attempts are refused
  // with MF_E_INVALIDTYPE before reaching Media Foundation.
  void injectAudioRefusalsForQa(int count, int afterWrites = 0) {
    qaAudioRefusals_ = (std::max)(0, count);
    qaAudioRefusalsAfter_ = (std::max)(0, afterWrites);
  }
  bool audioConfigured() const { return audioConfigured_; }
  int width() const { return width_; }
  int height() const { return height_; }
  int fps() const { return fps_; }
  const std::string& videoCodec() const { return videoCodec_; }
  int64_t videoPts() const { return lastVideoPts100ns_; }
  int64_t videoEnd() const { return lastVideoEnd100ns_; }
  int64_t videoFrameCount() const { return videoFrameCount_; }
  int64_t videoPrerollFrameCount() const { return videoPrerollFrameCount_; }
  int64_t videoTailFrameCount() const { return videoTailFrameCount_; }
  // #1030: pictures re-submitted while video was stalled (in videoFrameCount,
  // never in the source framesWritten), and real frames placed onto a hold.
  int64_t videoHoldFrameCount() const { return videoHoldFrameCount_; }
  int64_t videoFramesBehindHold() const { return videoFramesBehindHold_; }
  int64_t audioPrerollSampleCount() const { return audioPrerollSampleCount_; }
  int64_t audioTailSampleCount() const { return audioTailSampleCount_; }
  int64_t audioPacketCount() const { return audioPacketCount_; }
  int64_t audioSampleCount() const { return audioSampleCount_; }
  int audioChannels() const { return audioChannels_; }
  int audioSampleRate() const { return audioSampleRate_; }
  int audioBitrateKbps() const { return audioBitrateKbps_; }
  int64_t bytesWritten() const { return bytesWritten_; }
  const std::filesystem::path& path() const { return path_; }

 private:
  void refreshBytesWritten() {
    // `bytesWritten` is operator-facing on-disk telemetry, not the number of
    // uncompressed bytes handed to Media Foundation. The old raw-input counter
    // reported ~1 GB while the live Program file was only 9 MB and every ISO
    // file was 0 bytes, masking the actual writer failure.
    QWORD length = 0;
    const auto begin = std::chrono::steady_clock::now();
    if (byteStream_ && SUCCEEDED(byteStream_->GetLength(&length))) {
      bytesWritten_ = static_cast<int64_t>(length);
      lengthReadUs_ += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count();
      return;
    }
    if (!path_.empty()) {
      std::error_code error;
      const auto size = std::filesystem::file_size(path_, error);
      if (!error) {
        bytesWritten_ = static_cast<int64_t>(size);
      }
    }
  }

  HRESULT writeVideoSample(IMFSample* sample) {
    if (!variableVideoDurations_) return submitVideoSample(sample);
    // #1030: a real frame stamped at or behind the last held frame (a camera
    // that resumes inside the hold's 0.5 s trail) TAKES that hold's slot: the
    // still-pending held picture is discarded (the file already runs to its
    // time) and the real frame is placed there; its following frame then gets
    // the duration that lands it on its own capture time, so A/V sync is kept.
    // Placing it 100 ns after the hold collided in the file's timescale.
    if (lastVideoHold100ns_ > 0) {
      LONGLONG at = 0;
      if (SUCCEEDED(sample->GetSampleTime(&at)) && at <= lastVideoHold100ns_) {
        LONGLONG placed = lastVideoHold100ns_;
        LONGLONG held = 0;
        if (pendingIsHold_ && pendingVideoSample_) {
          pendingVideoSample_.Reset();
          pendingIsHold_ = false;
          --videoFrameCount_;
          --videoHoldFrameCount_;
        } else if (pendingVideoSample_ && SUCCEEDED(pendingVideoSample_->GetSampleTime(&held)) && placed <= held) {
          // A second late frame behind the same hold: half a frame later.
          placed = held + (std::max<LONGLONG>)(frameDuration100ns_ / 2, 10'000);
        }
        (void)sample->SetSampleTime(placed);
        ++videoFramesBehindHold_;
      }
    }
    // The fragmented MP4 sink does not preserve gaps after a fragment's last
    // nominal-duration sample. Keep one real frame until the next capture PTS
    // gives its actual duration; otherwise VFR ISOs gradually outrun their audio.
    if (pendingVideoSample_) {
      LONGLONG previous = 0, next = 0;
      HRESULT hr = pendingVideoSample_->GetSampleTime(&previous);
      if (FAILED(hr)) return hr;
      hr = sample->GetSampleTime(&next);
      if (FAILED(hr)) return hr;
      if (next <= previous) return E_INVALIDARG;
      hr = pendingVideoSample_->SetSampleDuration(next - previous);
      if (FAILED(hr)) return hr;
      hr = flushPendingVideoSample();
      if (FAILED(hr)) return hr;
    }
    pendingVideoSample_ = sample;
    pendingIsHold_ = false;
    return S_OK;
  }

  // #1030: with throttling disabled, audio that runs ahead of a stopped video
  // stream is accepted but the fragmented-MP4 sink holds it for interleave, so
  // it accumulated in memory (measured: 30 s of audio, 4.7 MB queued, zero
  // bytes on disk). While video is more than 1.5 s behind the audio,
  // re-submit the last real picture (a held frame, like the close-time tail
  // hold), trailing the audio by 0.5 s: about one per second of media, each at
  // least 1 s after the frame before it. The VFR pending logic
  // gives every sample its exact duration, so the picture freezes through the
  // gap and a resumed camera lands on its own capture time.
  // NOT IMFSinkWriter::SendStreamTick: it did flush the audio, but the sink
  // lays video out by accumulated sample durations and the tick collapsed the
  // gap (measured: a camera resumed at 31.0 s muxed at 2.8 s against its audio).
  void holdStalledVideo(LONGLONG audioEnd100ns) {
    if (!sinkWriter_ || videoFrameCount_ <= 0 || !lastVideoBuffer_) return;
    // Trigger 1.5 s behind, place 0.5 s behind the audio: every hold is then
    // at least 1 s after the frame before it (real or held), which is the
    // pattern the ISO pixel judge excuses (scripts/qa/iso-pixel-verdict.py).
    constexpr LONGLONG kTrail100ns = 5'000'000LL;
    constexpr LONGLONG kTrigger100ns = 15'000'000LL;
    const LONGLONG videoEnd = lastVideoEnd100ns_;
    if (audioEnd100ns - videoEnd < kTrigger100ns) return;
    const LONGLONG holdAt = audioEnd100ns - kTrail100ns;
    if (holdAt <= lastVideoPts100ns_) return;
    // Evidence for the bound: what the sink holds just before each hold
    // releases it (reported on the Finalize drain line).
    stallMaxQueuedBytes_ = (std::max)(stallMaxQueuedBytes_, sinkQueuedBytes());
    ComPtr<IMFSample> sample;
    HRESULT hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(lastVideoBuffer_.Get());
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(holdAt);
    if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(frameDuration100ns_);
    if (SUCCEEDED(hr)) hr = writeVideoSample(sample.Get());
    if (SUCCEEDED(hr) && variableVideoDurations_) pendingIsHold_ = true;
    if (FAILED(hr)) {
      if (!videoHoldFailureLogged_) {
        videoHoldFailureLogged_ = true;
        ::corevideo::core::nativeLogf("[recording] held video frame FAILED hr=%s file=%s\n",
                                      hresultString(hr).c_str(), path_.filename().string().c_str());
      }
      return;
    }
    if (videoHoldFrameCount_ == 0)
      ::corevideo::core::nativeLogf("[recording] video stalled file=%s at %.3fs; holding the last picture "
                                    "once per second so audio keeps reaching disk\n",
                                    path_.filename().string().c_str(), lastVideoEnd100ns_ / 10'000'000.0);
    lastVideoHold100ns_ = holdAt;
    lastVideoPts100ns_ = holdAt;
    lastVideoEnd100ns_ = holdAt + frameDuration100ns_;
    ++videoFrameCount_;
    ++videoHoldFrameCount_;
  }

  // #1636: a sink writer once refused an ISO's audio with MF_E_INVALIDTYPE
  // under heavy load, and every later write on that stream failed the same way:
  // the ISO kept 0.04 s of 3.2 s of audio. A type refusal is answered by
  // writing the SAME sample again, first as is, then after re-applying the
  // stream's PCM input type (IMFSinkWriter allows it after BeginWriting).
  // The plain retry loses nothing. Re-applying restarts the AAC encoder, which
  // discards the part of a frame it had buffered: measured mid-stream, the
  // file's audio ended 13 ms earlier against its video than an unrefused
  // take's (bounded by one 21.3 ms AAC frame per restart). That is the last
  // resort for a stream that otherwise loses everything after the refusal,
  // and it is counted (audioEncoderRestarts; a plain retry that worked counts
  // in audioTypeRetries) and logged.
  // A stream that stays refused is retried only on every 50th sample after 25
  // consecutive failures, never ~100 re-applies a second on a starved box.
  static bool isTypeRefusal(HRESULT result) {
    return result == MF_E_INVALIDTYPE || result == MF_E_INVALIDMEDIATYPE || result == MF_E_TRANSFORM_TYPE_NOT_SET;
  }
  HRESULT writeAudioSampleOnce(IMFSample* sample) {
    if (qaAudioRefusals_ > 0 && audioPacketCount_ >= qaAudioRefusalsAfter_) {
      --qaAudioRefusals_;
      return MF_E_INVALIDTYPE;  // QA seam: the refusal Media Foundation gave in #1636
    }
    return sinkWriter_->WriteSample(audioStreamIndex_, sample);
  }
  HRESULT writeAudioSample(IMFSample* sample) {
    HRESULT result = writeAudioSampleOnce(sample);
    if (SUCCEEDED(result)) { audioUnrecoveredRun_ = 0; return result; }
    if (!isTypeRefusal(result)) return result;
    constexpr int64_t kRetryRun = 25, kRetryEvery = 50;
    if (audioUnrecoveredRun_ >= kRetryRun && (audioUnrecoveredRun_ - kRetryRun) % kRetryEvery != 0) {
      ++audioUnrecoveredRun_;
      return result;
    }
    const HRESULT refused = result;
    // Logged on every recovery, and for a stream that stays refused on its
    // first refusal and every 50th retry.
    const bool logThis = audioTypeRefusals_++ % 50 == 0;
    const std::string state = logThis ? describeStreamsForDiagnostic() : std::string();
    result = writeAudioSampleOnce(sample);  // a transient refusal needs no restart
    HRESULT reapplied = S_FALSE;
    if (FAILED(result) && isTypeRefusal(result)) {
      reapplied = sinkWriter_->SetInputMediaType(audioStreamIndex_, audioInputType_.Get(), nullptr);
      result = SUCCEEDED(reapplied) ? writeAudioSampleOnce(sample) : reapplied;
    }
    if (SUCCEEDED(result)) {
      ++(reapplied == S_FALSE ? audioTypeRetries_ : audioEncoderRestarts_);
      audioUnrecoveredRun_ = 0;
    } else {
      ++audioUnrecoveredRun_;
    }
    if (logThis || SUCCEEDED(result))
      ::corevideo::core::nativeLogf("[recording] audio sample REFUSED hr=%s file=%s packet=%lld; %s: %s | %s\n",
          hresultString(refused).c_str(), path_.filename().string().c_str(), static_cast<long long>(audioPacketCount_),
          reapplied == S_FALSE ? "wrote it again"
                               : ("re-applied the PCM input type (hr=" + hresultString(reapplied) + ") and wrote it again").c_str(),
          SUCCEEDED(result) ? "accepted" : hresultString(result).c_str(), state.c_str());
    return result;
  }

  HRESULT flushPendingVideoSample() {
    if (!pendingVideoSample_) return S_OK;
    const auto hr = submitVideoSample(pendingVideoSample_.Get());
    pendingVideoSample_.Reset();
    pendingIsHold_ = false;
    return hr;
  }

  HRESULT submitVideoSample(IMFSample* sample) {
    const auto begin = std::chrono::steady_clock::now();
    const HRESULT result = sinkWriter_->WriteSample(videoStreamIndex_, sample);
    if (SUCCEEDED(result)) progress_.fetch_add(1, std::memory_order_relaxed);
    const auto end = std::chrono::steady_clock::now();
    const auto us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(end - begin).count());
    sampleWriteUs_ += us;
    sampleWriteMaxUs_ = std::max(sampleWriteMaxUs_, us);
    if (us >= 250'000 && slowVideoWritesLogged_ < 5) {
      // #1636: a blocked encoder input is what overflows a file's queue.
      ++slowVideoWritesLogged_;
      MF_SINK_WRITER_STATISTICS stats{}; stats.cb = sizeof(stats);
      (void)sinkWriter_->GetStatistics(videoStreamIndex_, &stats);
      // #1658: with the file's slow write-side calls at that moment, so a
      // stall can be told apart: file I/O, or the encoder/sink path.
      ::corevideo::core::nativeLogf("[recording-writer] video WriteSample blocked %.0f ms file=%s frame=%lld "
          "received=%llu encoded=%llu processed=%llu file_slow_calls=%llu file_longest_ms=%llu\n", us / 1000.0,
          path_.filename().string().c_str(),
          static_cast<long long>(videoFrameCount_), static_cast<unsigned long long>(stats.qwNumSamplesReceived),
          static_cast<unsigned long long>(stats.qwNumSamplesEncoded),
          static_cast<unsigned long long>(stats.qwNumSamplesProcessed),
          static_cast<unsigned long long>(timedStream_ ? timedStream_->slowCalls() : 0),
          static_cast<unsigned long long>(timedStream_ ? timedStream_->longestMs() : 0));
    }
    logWriterDiagnosticIfDue(end, "video");
    return result;
  }

  // #1030: with MF throttling disabled nothing blocks a stream that runs ahead
  // of its sibling, so this is the evidence that samples reach disk instead of
  // accumulating inside the sink writer. Called from BOTH the video and the
  // audio write path: an ISO whose video stopped must still report.
  // queued_bytes is the sink writer's total across streams.
  void logWriterDiagnosticIfDue(std::chrono::steady_clock::time_point now, const char* path) {
    if (now < nextWriterDiagnostic_ || !sinkWriter_) return;
    nextWriterDiagnostic_ = now + std::chrono::seconds(10);
    MF_SINK_WRITER_STATISTICS stats{}; stats.cb = sizeof(stats);
    sinkWriter_->GetStatistics(videoStreamIndex_, &stats);
    const auto queued = sinkQueuedBytes();
    ::corevideo::core::nativeLogf("[recording-writer] file=%s via=%s samples=%llu encoded=%llu processed=%llu queued_bytes=%llu write_us=%llu max_write_us=%llu length_us=%llu received_pts=%.3f encoded_pts=%.3f audio_end=%.3f\n",
        path_.filename().string().c_str(), path, static_cast<unsigned long long>(stats.qwNumSamplesReceived),
        static_cast<unsigned long long>(stats.qwNumSamplesEncoded), static_cast<unsigned long long>(stats.qwNumSamplesProcessed),
        static_cast<unsigned long long>(queued), static_cast<unsigned long long>(sampleWriteUs_),
        static_cast<unsigned long long>(sampleWriteMaxUs_), static_cast<unsigned long long>(lengthReadUs_),
        stats.llLastTimestampReceived / 10000000.0, stats.llLastTimestampEncoded / 10000000.0,
        lastAudioEnd100ns_ / 10000000.0);
  }

 public:
  // Bytes the sink writer holds that have not reached the media sink, summed
  // over every stream (MF_SINK_WRITER_STATISTICS::dwByteCountQueued). 0 when
  // not writing.
  [[nodiscard]] uint64_t sinkQueuedBytes() const {
    if (!sinkWriter_) return 0;
    uint64_t total = 0;
    for (DWORD stream : {videoStreamIndex_, audioStreamIndex_}) {
      if (stream == audioStreamIndex_ && !audioConfigured_) continue;
      MF_SINK_WRITER_STATISTICS stats{}; stats.cb = sizeof(stats);
      if (SUCCEEDED(sinkWriter_->GetStatistics(stream, &stats))) total += stats.dwByteCountQueued;
    }
    return total;
  }

  // Evidence for a refused sample: each stream's sink-writer statistics and
  // every transform the writer inserted on it, with that transform's current
  // input and output subtypes (#1636).
  [[nodiscard]] std::string describeStreamsForDiagnostic() const {
    if (!sinkWriter_) return "no sink writer";
    const auto subtypeName = [](IMFMediaType* type) -> std::string {
      if (!type) return "unset";
      GUID subtype{};
      if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) return "?";
      if (subtype == MFAudioFormat_PCM) return "PCM";
      if (subtype == MFAudioFormat_Float) return "Float";
      if (subtype == MFAudioFormat_AAC) return "AAC";
      if (subtype == MFVideoFormat_NV12) return "NV12";
      if (subtype == MFVideoFormat_RGB32) return "RGB32";
      if (subtype == MFVideoFormat_H264) return "H264";
      if (subtype == MFVideoFormat_HEVC) return "HEVC";
      WCHAR id[40]{}; StringFromGUID2(subtype, id, 40);
      char utf8[80]{}; WideCharToMultiByte(CP_UTF8, 0, id, -1, utf8, sizeof(utf8), nullptr, nullptr);
      return utf8;
    };
    std::string out;
    ComPtr<IMFSinkWriterEx> extended;
    (void)sinkWriter_.As(&extended);
    for (DWORD stream : {videoStreamIndex_, audioStreamIndex_}) {
      if (stream == audioStreamIndex_ && !audioConfigured_) continue;
      MF_SINK_WRITER_STATISTICS stats{}; stats.cb = sizeof(stats);
      const HRESULT statsHr = sinkWriter_->GetStatistics(stream, &stats);
      char line[256];
      std::snprintf(line, sizeof(line), "%sstream %lu stats=%s received=%llu encoded=%llu processed=%llu queued_bytes=%lu",
                    out.empty() ? "" : "; ", static_cast<unsigned long>(stream), SUCCEEDED(statsHr) ? "ok" : hresultString(statsHr).c_str(),
                    static_cast<unsigned long long>(stats.qwNumSamplesReceived),
                    static_cast<unsigned long long>(stats.qwNumSamplesEncoded),
                    static_cast<unsigned long long>(stats.qwNumSamplesProcessed),
                    static_cast<unsigned long>(stats.dwByteCountQueued));
      out += line;
      if (!extended) continue;
      for (DWORD index = 0; index < 8; ++index) {
        GUID category{};
        ComPtr<IMFTransform> transform;
        if (FAILED(extended->GetTransformForStream(stream, index, &category, &transform)) || !transform) break;
        ComPtr<IMFMediaType> in, outType;
        const HRESULT inHr = transform->GetInputCurrentType(0, &in);
        const HRESULT outHr = transform->GetOutputCurrentType(0, &outType);
        out += " [" + std::to_string(index) + ": in=" + (SUCCEEDED(inHr) ? subtypeName(in.Get()) : hresultString(inHr)) +
               " out=" + (SUCCEEDED(outHr) ? subtypeName(outType.Get()) : hresultString(outHr)) + "]";
      }
    }
    return out;
  }

 private:

  HRESULT createFragmentedSink(std::string& errorOut) {
    ComPtr<IMFByteStream> fileStream;
    HRESULT result = MFCreateFile(MF_ACCESSMODE_WRITE, MF_OPENMODE_DELETE_IF_EXIST,
                                  MF_FILEFLAGS_NONE, path_.wstring().c_str(), &fileStream);
    if (FAILED(result)) {
      errorOut = "create fragmented MP4 byte stream: " + hresultString(result);
      return result;
    }
    // #1658: every write the sink makes on this file is timed (slow ones logged).
    timedStream_ = new RecordingTimedByteStream(fileStream, path_.filename().string());
    byteStream_.Attach(timedStream_);

    result = MFCreateFMPEG4MediaSink(byteStream_.Get(), videoOutputType_.Get(),
                                     audioConfigured_ ? audioOutputType_.Get() : nullptr,
                                     &mediaSink_);
    if (FAILED(result)) {
      errorOut = "create fragmented MP4 media sink: " + hresultString(result);
      return result;
    }

    // Keep fragments short enough that a process/power loss sacrifices at most
    // the in-flight tail. The sink still chooses clean sample boundaries.
    ComPtr<IMFAttributes> sinkAttributes;
    if (SUCCEEDED(mediaSink_.As(&sinkAttributes))) {
      (void)sinkAttributes->SetUINT64(MF_MPEG4SINK_MIN_FRAGMENT_DURATION, 10'000'000ULL);
    }

    ComPtr<IMFAttributes> writerAttributes;
    result = MFCreateAttributes(&writerAttributes, 2);
    if (FAILED(result)) {
      errorOut = "create fragmented Sink Writer attributes: " + hresultString(result);
      return result;
    }
    (void)writerAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,
                                      enableHardwareTransforms_ ? TRUE : FALSE);
    // #1030: this is the ONE creation path for Program.mp4 and every ISO file.
    // With throttling on, WriteSample blocks inside CMFSinkWriter::ThrottleStream
    // whenever one stream runs ahead of its sibling. A Zoom ISO whose participant
    // left kept receiving audio while its video stopped, so the next audio write
    // blocked forever and wedged the whole recording file-control lane. The
    // writers pace themselves (bounded per-file RecordingTrackWorker queues on
    // the shared capture epoch), so throttling only turns a stalled sibling
    // stream into an indefinite block. A failed Set is loud, never silent.
    result = writerAttributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    if (FAILED(result)) {
      errorOut = "disable Sink Writer throttling: " + hresultString(result);
      return result;
    }
    result = MFCreateSinkWriterFromMediaSink(mediaSink_.Get(), writerAttributes.Get(), &sinkWriter_);
    if (FAILED(result)) {
      errorOut = "create Sink Writer from fragmented MP4 sink: " + hresultString(result);
      return result;
    }

    videoStreamIndex_ = 0;
    result = sinkWriter_->SetInputMediaType(videoStreamIndex_, videoInputType_.Get(), nullptr);
    if (FAILED(result)) {
      errorOut = "set fragmented video input type: " + hresultString(result);
      return result;
    }
    if (audioConfigured_) {
      audioStreamIndex_ = 1;
      result = sinkWriter_->SetInputMediaType(audioStreamIndex_, audioInputType_.Get(), nullptr);
      if (FAILED(result)) {
        errorOut = "set fragmented PCM input type: " + hresultString(result);
        return result;
      }
    }
    return S_OK;
  }

  // The sink writer owns its hardware encoder MFT internally (hardware
  // transforms enabled). Its final Release - where that MFT is destroyed - goes
  // to the AsyncMftLifecycle reaper, in order with every other hardware MFT
  // destruction in the process (#1506). A hand-off: this thread never waits.
  void retireSinkWriter() {
    if (!sinkWriter_ && !encoderMft_) return;
    // Writer first, then our encoder MFT reference: the MFT is destroyed on
    // the reaper, after the grace, under the gate.
    std::vector<ComPtr<IUnknown>> owned;
    if (sinkWriter_) {
      ComPtr<IUnknown> writer;
      writer.Attach(sinkWriter_.Detach());
      owned.push_back(std::move(writer));
    }
    const bool countsAsMft = encoderMft_ != nullptr;
    if (encoderMft_) {
      ComPtr<IUnknown> mft;
      mft.Attach(encoderMft_.Detach());
      owned.push_back(std::move(mft));
    }
    retireMftOwnerOnReaper(std::move(owned), "recording-sink-writer", countsAsMft);
  }

  ComPtr<IMFTransform> encoderMft_;  // the writer's hardware encoder MFT, counted

  std::filesystem::path path_;
  ComPtr<IMFSinkWriter> sinkWriter_;
  ComPtr<IMFMediaSink> mediaSink_;
  ComPtr<IMFByteStream> byteStream_;
  RecordingTimedByteStream* timedStream_ = nullptr;  // #1658: owned by byteStream_
  ComPtr<IMFMediaType> videoOutputType_;
  ComPtr<IMFMediaType> videoInputType_;
  ComPtr<IMFMediaType> audioOutputType_;
  ComPtr<IMFMediaType> audioInputType_;
  // Retain only the newest immutable input buffer. It can be referenced by a
  // new IMFSample at Finalize to freeze the actual last frame without another
  // full-resolution CPU copy on every live frame.
  ComPtr<IMFMediaBuffer> lastVideoBuffer_;
  bool enableHardwareTransforms_ = true;
  uint64_t sampleWriteUs_ = 0, sampleWriteMaxUs_ = 0, lengthReadUs_ = 0;
  // #1636: advances whenever Media Foundation accepts a sample or, at Stop,
  // whenever the encoder drain moves. Read by the file-control lane (any
  // thread) to tell a slow writer, which is still finishing, from a wedged one.
  std::atomic<uint64_t> progress_{0};
  std::chrono::steady_clock::time_point nextWriterDiagnostic_{};
  DWORD videoStreamIndex_ = 0;
  DWORD audioStreamIndex_ = 0;
  int width_ = kDefaultWidth;
  int height_ = kDefaultHeight;
  int fps_ = kDefaultFps;
  LONGLONG frameDuration100ns_ = 10'000'000LL / kDefaultFps;
  int audioChannels_ = 2;
  int audioSampleRate_ = 48000;
  int audioBitrateKbps_ = 192;
  std::string videoCodec_ = "h264";
  int64_t videoFrameCount_ = 0;
  int64_t videoPrerollFrameCount_ = 0, videoTailFrameCount_ = 0;
  int64_t audioPrerollSampleCount_ = 0, audioTailSampleCount_ = 0;
  int64_t audioPacketCount_ = 0;
  int64_t audioSampleCount_ = 0;
  int64_t muxAudioSampleCount_ = 0;
  int64_t audioWriteFailureCount_ = 0;
  int64_t audioTypeRetries_ = 0;      // #1636: refusals a plain retry wrote (nothing lost)
  int64_t audioEncoderRestarts_ = 0;  // #1636: refusals written after re-applying the type (encoder restart)
  bool drainStalled_ = false;         // #1636: the Finalize drain ended on its stall bound
  int64_t audioTypeRefusals_ = 0;    // #1636: re-apply attempts (log rate limit)
  int64_t audioUnrecoveredRun_ = 0;  // #1636: consecutive samples no retry could write
  int slowVideoWritesLogged_ = 0;    // #1636: blocked video writes logged (first 5)
  int qaAudioRefusals_ = 0;          // QA seam only (injectAudioRefusalsForQa)
  int qaAudioRefusalsAfter_ = 0;     // QA seam: accepted writes before the refusals begin
  int64_t bytesWritten_ = 0;
  LONGLONG lastVideoPts100ns_ = -1;
  LONGLONG lastVideoEnd100ns_ = 0;
  LONGLONG lastAudioEnd100ns_ = 0;
  LONGLONG maxAudioPtsEnd100ns_ = 0;
  LONGLONG lastVideoHold100ns_ = 0;  // #1030 last held-frame time on a stalled video
  int64_t videoHoldFrameCount_ = 0;
  int64_t videoFramesBehindHold_ = 0;
  bool pendingIsHold_ = false;  // the pending VFR sample is a held picture
  uint64_t stallMaxQueuedBytes_ = 0;
  bool videoHoldFailureLogged_ = false;
  bool open_ = false;
  bool variableVideoDurations_ = false;
  ComPtr<IMFSample> pendingVideoSample_;
  bool writing_ = false;
  std::string encoderPath_;  // #935: measured at BeginWriting; empty = not read back
  bool audioConfigured_ = false;
  VideoInput videoInput_ = VideoInput::Bgra;
  std::vector<int16_t> pcm16_;
};

struct IsoWriterEntry {
  std::atomic<size_t>* committedTrackCount = nullptr;
  // #1030: set by the file-control lane when this file's worker missed its
  // bounded join. From then on the worker may outlive the sink, so it must
  // not touch sink-owned state (committedTrackCount) again.
  std::atomic<bool> abandoned{false};
  bool departureLogged = false; // dispatcher thread only
  bool committedTrackReported = false; // owning file worker only
  std::atomic<bool> prepared{false};
  bool preparationQueued = false; // guarded by the sink's epochMutex_
  int preparationWidth = 0, preparationHeight = 0;
  VideoInput preparationInput = VideoInput::Bgra;
  bool captureEpochAssigned = false; // owning file worker only
  RecordingWriteStallQa writeStallQa;
  std::string sourceId;
  std::string displayName;
  std::filesystem::path path;
  Mp4Writer writer;
  D3DIsoFrameConformer frameConformer;
  RecordingPtsClock clock;
  std::mutex snapshotMutex;
  IsoStreamStatus snapshot;
  bool comInitialized = false;
  bool finalized = false;
  bool opened = false;
  int targetWidth = 0;
  int targetHeight = 0;
  // #482: the size this writer opened at. An MP4 video track has one size for
  // its lifetime, so later frames are conformed to this, never written at
  // whatever size they happen to arrive as.
  int openedWidth = 0;
  int openedHeight = 0;
  bool loggedSizeChange = false;
  bool failed = false;
  IsoEncoderPath encoderPath = IsoEncoderPath::Software;
  std::string encoderReason = "hardware-unavailable";
  bool hasAudio = true;  // ISO-3: false → VIDEO-ONLY (no AAC stream added at open)
  bool audioLost = false;  // #1636: an audio write failed; owning file worker only
  bool startupFinished = false;  // #1636: owning file worker only
  // #1636: the file is finalized and published (owning worker writes; the
  // file-control lane reads). After this only the thread's teardown remains.
  std::atomic<bool> fileFinalized{false};
  std::atomic<uint64_t> teardownProgress{0};  // advances between teardown steps
  bool teardownParked = false;  // file-control lane only: parked with a complete file
  int slowWritesLogged = 0;      // #1636: owning file worker only
  int isoIndex = 0;      // #935: 1-based, the NN in ISO-NN-<name>.mp4
  int64_t firstPicturePts = 0;
  int64_t videoFrameCount = 0;
  std::string warning;
  std::vector<uint8_t> nv12Scratch;   // reused I420->NV12 buffer (writer thread)
  // Trial output watermark (platform phase 2, Task 8): the rect's chroma while
  // it is marked, and a BGRA capture frame's marked copy. Writer thread only;
  // never touched on a licensed take (both stay empty).
  std::vector<uint8_t> watermarkChromaScratch;
  std::vector<uint8_t> watermarkBgraScratch;
  std::vector<float> audioScratch;    // reused mono->stereo up-mix (ISO-2)
  // Destroy/join the worker before any captured track state.
  std::unique_ptr<RecordingTrackWorker> worker;
};


void publishIsoTrack(IsoWriterEntry& entry) {
  if (entry.committedTrackCount && !entry.committedTrackReported &&
      !entry.abandoned.load(std::memory_order_acquire) &&
      !entry.failed && entry.writer.videoFrameCount() > 0 &&
      (!entry.hasAudio || entry.writer.audioSampleCount() > 0)) {
    entry.committedTrackReported = true;
    entry.committedTrackCount->fetch_add(1, std::memory_order_release);
  }
  IsoStreamStatus status;
  status.sourceId = entry.sourceId; status.displayName = entry.displayName;
  status.path = entry.path.string(); status.videoFrameCount = entry.videoFrameCount;
  status.muxVideoFrameCount = entry.writer.videoFrameCount();
  status.heldVideoFrameCount = entry.writer.videoHoldFrameCount();
  status.audioTypeRetries = entry.writer.audioTypeRetries();
  status.audioEncoderRestarts = entry.writer.audioEncoderRestarts();
  status.finalizeDrainStalled = entry.writer.drainStalled();
  status.videoFramesPlacedAtHold = entry.writer.videoFramesBehindHold();
  status.tailVideoFrameCount = entry.writer.videoTailFrameCount();
  status.audioSampleCount = entry.writer.audioSampleCount(); status.bytesWritten = entry.writer.bytesWritten();
  status.trackOpen = entry.opened && !entry.failed;
  status.plannedEncoderPath = isoEncoderPathId(entry.encoderPath); status.fallbackReason = entry.encoderReason;
  // #935: publish the MEASURED path only; a hardware request that Media
  // Foundation served with the software MFT says so instead of claiming GPU.
  status.encoderPath = entry.opened ? entry.writer.encoderPath() : std::string();
  if (status.encoderPath == "software" && status.plannedEncoderPath == "hardware")
    status.fallbackReason = "hardware-requested-software-used";
  status.warning = entry.warning;
  status.isoIndex = entry.isoIndex;
  std::lock_guard<std::mutex> lock(entry.snapshotMutex);
  entry.snapshot = std::move(status);
}

std::pair<int, int> isoWriterDimensions(const IsoWriterEntry& entry, const VideoFrame& frame) {
  if (frame.hasI420()) {
    // Zoom camera frames arrive as I420. Changes in delivered size do not
    // invalidate a writer already prepared at the selected camera size.
    if (entry.targetWidth > 0 && entry.targetHeight > 0) {
      return {entry.targetWidth, entry.targetHeight};
    }
    return {frame.i420Width, frame.i420Height};
  }
  return {frame.pixelWidth, frame.pixelHeight};
}

// Prepare a real source's recording geometry without retaining its pixel payload.
// Opening happens only on that file's worker, before the shared take begins.
bool prepareIsoWriter(IsoWriterEntry& entry, int w, int h, VideoInput input,
                      const RecordingSessionRequest& request, bool resetPreparationFormat = false,
                      VideoColourTags colourTags = isoI420ColourTags(true, false)) {
  if (entry.failed || w <= 0 || h <= 0) return false;
  const int fps = request.fps > 0 ? request.fps : kDefaultFps;
  const int bitrate = request.targetBitrateMbps > 0 ? request.targetBitrateMbps : 18;
  const std::string codec = request.videoCodec.empty() ? "h264" : request.videoCodec;
  std::string error;
  if (entry.opened && resetPreparationFormat) {
    // Still Preparing: no take samples have entered this file. Refresh a source
    // whose writer format changed while another selected source was unready.
    if (!entry.writer.finalize(&error, true)) {
      entry.failed = true;
      entry.warning = "ISO preparation reset failed for " + entry.displayName + ": " + error;
      return false;
    }
    entry.opened = false;
  }
  if (!entry.opened) {
    // Open at the recording canvas. Zoom I420 uses NV12 input and is
    // conformed as needed. BGRA capture uses RGB32 at its native size.
    // #286: the AAC audio stream MUST be added UP FRONT — before
    // BeginWriting — or AddStream fails 0xC00D36B2 and the ISO silently
    // becomes a track-less/audio-less file. ISO stems are uniformly 48kHz
    // stereo (matches program); mono source stems are up-mixed to stereo in
    // submitIsoAudio. Mp4Writer::open() reset audioConfigured_ (the #286
    // reset), so a REUSED ISO writer re-adds its stream cleanly.
    //
    // ISO-3 pairing: only add the audio stream when this source HAS audio —
    // a Zoom participant, or a capture device with a paired audio input. A
    // pure-video capture source (a camera with no paired audio) opens
    // VIDEO-ONLY, so its ISO is honestly video-only, NOT an all-silence AAC
    // track. submitIsoAudio then skips it (audioConfigured() stays false).
    // #1452: an I420 ISO is the source's samples, labelled with the matrix and
    // range of the frame that opened it (an MP4 track has one colour label).
    if (!entry.writer.open(entry.path, w, h, fps, bitrate, codec, error, input,
                           entry.encoderPath == IsoEncoderPath::Hardware, true, colourTags) ||
        (entry.hasAudio &&
         !entry.writer.ensureAudioStream(2, 48000, request.audioBitrateKbps, error)) ||
        !entry.writer.beginWriting(error)) {
      entry.failed = true;
      entry.warning = "ISO writer open failed for " + entry.displayName + " (" + entry.sourceId +
                      "): " + error + ".";

      return false;
    }
    entry.opened = true;
    // #482: an MP4 video track has ONE size. Remember what we opened at so
    // a later frame at another size is CONFORMED rather than handed to the
    // writer with mismatched dimensions, which cropped or padded it.
    entry.openedWidth = w;
    entry.openedHeight = h;
  }
  return entry.opened && !entry.failed;
}

// `watermark`: the trial output watermark for this frame (read once per frame
// by the caller), or nullptr (licensed, or cleared): then the encoder gets
// exactly the bytes it did before the watermark existed.
void writeIsoVideo(IsoWriterEntry& entry, const IsoSourceVideoFrame& src,
               const RecordingSessionRequest& request,
               const compositor::WatermarkImage* watermark) {
  const int fps = request.fps > 0 ? request.fps : kDefaultFps;
  const int bitrate = request.targetBitrateMbps > 0 ? request.targetBitrateMbps : 18;
  const std::string codec = request.videoCodec.empty() ? "h264" : request.videoCodec;
  if (entry.failed) {
    return;
  }
  const auto& frame = src.frame;
  const bool haveI420 = frame.hasI420();
  const bool haveBgra = frame.hasPixels();
  if (!haveI420 && !haveBgra) {
    return;  // metadata-only frame this tick (source has not decoded yet)
  }
  // Per-(sourceId,frameId) dedup on the SHARED program epoch (spec 2c): the
  // audio worker re-submits each source's latest frame every tick; each real
  // decoded frame muxes exactly once, on the program timeline.
  const LONGLONG timelineNow =
      src.timelineTimestamp100ns > 0 ? src.timelineTimestamp100ns : std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  const auto pts = entry.clock.videoPtsForSource(timelineNow, src.sourceId, frame.frameId);
  if (!pts) {
    return;
  }
  std::string error;
  const auto [width, height] = isoWriterDimensions(entry, frame);
  if (!prepareIsoWriter(entry, width, height, haveI420 ? VideoInput::Nv12 : VideoInput::Bgra, request, false,
                        isoI420ColourTags(frame.i420FullRange, frame.i420Bt601))) return;
  bool ok = false;
  entry.writeStallQa.beforeWrite(entry.sourceId, entry.videoFrameCount);
  if (haveI420) {
    // #482 / T3.8. A guest's frame size changes mid-recording — a Zoom
    // resolution change, the SDK's downgrade ladder, or (since #478, the
    // common case) moving onto or off a bus between the 720P and 1080P
    // tiers. The writer keeps the size it opened at, so the frame is
    // conformed to it: aspect-preserving, centred, letterboxed with legal
    // black. conformI420ToNv12 takes a straight copy/interleave when the
    // size is unchanged, so the ordinary path pays nothing.
    const bool sizeChanged = frame.i420Width != entry.openedWidth ||
                             frame.i420Height != entry.openedHeight;
    if (sizeChanged && !entry.loggedSizeChange) {
      entry.loggedSizeChange = true;
      ::corevideo::core::nativeLogf(
          "[recording] iso %s (%s) source changed size %dx%d -> writer opened %dx%d; "
          "conforming (aspect preserved, letterboxed)\n",
          entry.displayName.c_str(), src.sourceId.c_str(), frame.i420Width, frame.i420Height,
          entry.openedWidth, entry.openedHeight);
    }
    if (sizeChanged) {
      if (entry.worker) {
        if (!entry.frameConformer.convert(*frame.i420, frame.i420Width, frame.i420Height,
              entry.openedWidth, entry.openedHeight, entry.nv12Scratch, error)) {
          entry.failed = true;
          entry.warning = "ISO GPU resize failed for " + entry.displayName + ": " + error;
          return;
        }
      } else {
        conformI420ToNv12(frame.i420->data(), frame.i420Width, frame.i420Height,
                          entry.openedWidth, entry.openedHeight, entry.nv12Scratch);
      }
    } else {
      i420ToNv12(frame.i420->data(), frame.i420Width, frame.i420Height, entry.nv12Scratch);
    }
    // Trial: mark at the writer's own size, after the conform, before the
    // encoder. nv12Scratch is already this file's private copy, and it is
    // packed (luma stride = openedWidth, as markIsoNv12 assumes): every
    // producer above writes it packed because writeVideoNv12 takes no stride.
    if (watermark) {
      markIsoNv12(*watermark, entry.nv12Scratch.data(), entry.openedWidth, entry.openedHeight,
                  entry.watermarkChromaScratch);
    }
    observeIsoEncoderInputForTest(src.sourceId, frame.frameId, IsoEncoderInputFormat::Nv12, entry.openedWidth,
                                  entry.openedHeight, entry.openedWidth, entry.nv12Scratch.data(),
                                  static_cast<size_t>(entry.openedWidth) * entry.openedHeight * 3 / 2);
    ok = entry.writer.writeVideoNv12(entry.nv12Scratch.data(), entry.openedWidth,
                                     entry.openedHeight, *pts, error);
  } else {
    // BGRA (capture, ISO-3). Capture sources do not retier the way Zoom
    // guests do, so a size change here is rare — but it is the same defect,
    // and silently writing a mismatched buffer is the thing being removed.
    // Refused loudly rather than conformed: no BGRA scaler exists yet, and
    // inventing one unexercised would be worse than a named refusal.
    if (frame.pixelWidth != entry.openedWidth || frame.pixelHeight != entry.openedHeight) {
      if (!entry.loggedSizeChange) {
        entry.loggedSizeChange = true;
        entry.warning = "ISO " + entry.displayName + " (" + src.sourceId + ") changed size " +
                        std::to_string(frame.pixelWidth) + "x" +
                        std::to_string(frame.pixelHeight) + " after its writer opened at " +
                        std::to_string(entry.openedWidth) + "x" +
                        std::to_string(entry.openedHeight) +
                        "; frames at the new size are not recorded.";

      }
      return;
    }
    // The capture frame is shared (Program, monitors): a trial marks a private
    // copy. Licensed: the frame's own pixels, as before.
    const uint8_t* pixels = frame.pixels->data();
    if (watermark) {
      const size_t bytes = static_cast<size_t>(frame.pixelStride) * frame.pixelHeight;
      if (entry.watermarkBgraScratch.capacity() < bytes)
        isoWatermarkCountersForTest().scratchAllocations.fetch_add(1, std::memory_order_relaxed);
      entry.watermarkBgraScratch.assign(pixels, pixels + bytes);
      isoWatermarkCountersForTest().bgraCopies.fetch_add(1, std::memory_order_relaxed);
      markIsoBgra(*watermark, entry.watermarkBgraScratch.data(), frame.pixelStride, frame.pixelWidth,
                  frame.pixelHeight);
      pixels = entry.watermarkBgraScratch.data();
    }
    observeIsoEncoderInputForTest(src.sourceId, frame.frameId, IsoEncoderInputFormat::Bgra, frame.pixelWidth,
                                  frame.pixelHeight, frame.pixelStride, pixels,
                                  static_cast<size_t>(frame.pixelStride) * frame.pixelHeight);
    ok = entry.writer.writeVideo(pixels, frame.pixelWidth, frame.pixelHeight,
                                 frame.pixelStride, *pts, error);
  }
  if (ok) {
    if (!entry.videoFrameCount) entry.firstPicturePts = entry.writer.videoPts();
    ++entry.videoFrameCount;
    // ISO muxing holds one frame to learn its duration. The second accepted
    // picture proves that the first real picture reached Media Foundation.
    // #1636: but a hardware encoder opens its session behind the first
    // samples: under load the NVENC MFT accepted two pictures, then blocked a
    // later write for 0.7-1.7 s, after the queue had already shrunk to its
    // steady size, and the ISO dropped up to 33 frames. Startup now lasts
    // until the encoder has delivered a picture to the file (or the startup
    // queue's own span has passed).
    // Drops after the second picture are steady-state loss either way: only
    // the queue SIZE stays at its startup value, never the drop classification.
    if (entry.worker && entry.videoFrameCount == 2) entry.worker->finishStartupClassification();
    if (entry.worker && !entry.startupFinished && entry.videoFrameCount >= 2 &&
        (entry.writer.videoSamplesProcessed() > 0 || entry.videoFrameCount >= 90)) {
      entry.startupFinished = true;
      entry.worker->releaseStartupCapacity();
    }
  } else if (entry.warning.empty()) {
    entry.warning = "ISO writer dropped video for " + entry.displayName + " (" + src.sourceId +
                    "): " + error + ".";

  }
}
// #1030: a tick that would only silence-fill a source that has left the
// meeting. Such a stem stops at its last real content, so the file finalizes
// with the real duration; real PCM from a returning source is still written
// and the clock bridges the gap with silence at that moment.
bool departedSilenceOnly(const IsoSourceAudio& src) {
  return src.departed && (src.frameCount <= 0 || src.pcm.empty());
}

void writeIsoAudio(IsoWriterEntry& entry, const IsoSourceAudio& src) {
  if (entry.failed || !entry.opened || !entry.writer.audioConfigured()) {
    return;  // writer not open yet (no video frame) or already failed
  }
  if (departedSilenceOnly(src)) return;
  const int rate = entry.writer.audioSampleRate();
  int frameCount = src.frameCount > 0 && !src.pcm.empty() ? src.frameCount : 0;
  const LONGLONG timelineNow =
      src.timelineTimestamp100ns > 0 ? src.timelineTimestamp100ns : std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
  const auto boundary = entry.clock.trimAudioToEpoch(timelineNow, frameCount, rate);
  if (entry.clock.beforeEpoch(boundary.timestamp100ns)) return;
  frameCount = boundary.retainedFrames;
  const auto advance = entry.clock.isoAudioAdvance(boundary.timestamp100ns, src.sourceId, frameCount, rate);
  std::string error;
  bool ok = true;
  if (advance.silenceFrames > 0) {
    ok = entry.writer.writeAudioSilence(advance.silenceFrames, advance.silencePts100ns, error);
  }
  if (ok && frameCount > 0) {
    // Up-mix the raw stem to the writer's stereo AAC layout (Zoom
    // isolate_audio is typically mono). Reused scratch — no per-tick alloc
    // churn beyond a grow.
    toStereo(src.pcm, src.channels > 0 ? src.channels : 1, frameCount, entry.audioScratch, boundary.skippedFrames);
    ok = entry.writer.writeAudio(entry.audioScratch.data(), frameCount, advance.realPts100ns, error);
  }
  if (!ok) {
    // Loud, per #286: a video-only ISO where audio was expected must be as
    // loud as a video-only program was. #1636: an ISO that lost audio is a
    // failed take for that file, named in the take's error, not only a warning.
    entry.audioLost = true;
    if (entry.warning.empty())
      entry.warning = "ISO writer dropped audio for " + entry.displayName + " (" + src.sourceId +
                      "): " + error + ".";
  }
}
void finalizeIsoTrack(IsoWriterEntry& iso) {
  if (iso.finalized) return;
  std::string error;
  if (!iso.writer.reconcileTail(error))
    iso.warning = "ISO writer could not align its A/V tail: " + error;
  if (!iso.writer.finalize(&error)) {
    iso.failed = true;
    iso.warning = "ISO writer did not finalize: " + error;
  }
  iso.finalized = true;
  publishIsoTrack(iso);
}

class MediaFoundationEncoderSink final : public IEncoderSink {
 public:
  MediaFoundationEncoderSink() {
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(comResult)) {
      comInitialized_ = true;
    } else if (comResult != RPC_E_CHANGED_MODE) {
      session_.recordingWarning = "Media Foundation COM initialization failed with " + hresultString(comResult) + ".";
    }
    session_.encoderName = "media-foundation";
    session_.codec = "h264";
    session_.targetBitrateMbps = 18;
    session_.hardwareAccelerated = true;
    // Warm the encoder-capacity probe for the default profile as early as the
    // sink exists (engine start, long before any arm), on its own detached
    // thread. By the time an operator hits Record the cache is populated, so
    // the arm path only ever reads it.
    EncoderCapacityCache::instance().prewarm(EncoderProbeKey{"h264", kDefaultWidth, kDefaultHeight, kDefaultFps});
  }

  ~MediaFoundationEncoderSink() override {
    closeWriters();
    reapAbandonedWriters();
    // A sink destroyed during a take (never stopped) must not leave the
    // capacity cache believing a show is live: every later probe would be
    // refused and every later take armed on the assumed capacity.
    EncoderCapacityCache::instance().releaseRecordingToken(recordingToken_);
    // #1030: an abandoned writer thread may still be blocked inside Media
    // Foundation and still own its entry. Leak those entries (process exit
    // reclaims them) and leave MF running rather than shutting it down under
    // a live call. AsyncEncoderSink leaks this whole sink instead when the
    // Program writer itself is still running (mustOutliveTeardown).
    if (programAbandoned_ && programWorker_ && programWorker_->exited()) {
      programWorker_.reset();
      programAbandoned_ = false;
    }
    const bool writerStillRunning = !abandonedIsoWriters_.empty() || programAbandoned_;
    for (auto& entry : abandonedIsoWriters_) (void)entry.release();
    if (programAbandoned_) (void)programWorker_.release();
    if (!writerStillRunning) MFShutdown();
    if (comInitialized_) {
      CoUninitialize();
    }
  }

  [[nodiscard]] uint64_t closeProgress() const override { return closeProgress_.load(std::memory_order_relaxed); }

  [[nodiscard]] bool mustOutliveTeardown() const override {
    return programAbandoned_ && programWorker_ && !programWorker_->exited();
  }

  void configureRecording(const RecordingSessionRequest& request) override {
    request_ = request;
    if (programWorker_) return;  // applies to the next take
    session_.recordingSessionId = request.sessionId;
    session_.recordingTargetFolder = request.targetFolder;
    session_.recordingFilenamePrefix = request.filenamePrefix;
    session_.recordingFormat = request.format;
    session_.recordingQuality = request.quality;
    session_.recordingContainerFormat = request.format;
    session_.recordingVideoCodec = request.videoCodec;
    session_.recordingAudioCodec = request.audioCodec;
    session_.recordingAudioBitrateKbps = request.audioBitrateKbps;
    session_.recordingFps = request.fps;
    session_.targetBitrateMbps = request.targetBitrateMbps;
    if (!request.isoParticipantIds.empty()) {
      session_.isoParticipantIds = request.isoParticipantIds;
    }
    // Re-warm for the workload this session will ACTUALLY use. Capacity is not a
    // property of the machine alone — the same GPU that takes eight 1080p30
    // sessions may take none at 4K60 — so the cache is keyed by the whole tuple
    // and the probe is refreshed (rate-limited, and skipped outright while a
    // recording is live) whenever the tuple changes.
    EncoderCapacityCache::instance().prewarm(recordingProbeKey(request));
  }

  OutputSession start(const std::vector<std::string>& destinations, const std::vector<std::string>& isoParticipantIds) override {
    if (programAbandoned_) {
      // #1030: Program.mp4's writer state belongs to a thread that missed its
      // bounded join. Recover once it has exited (its late finalize ran);
      // until then refuse loudly instead of reopening state it still owns.
      if (!programWorker_ || !programWorker_->exited()) {
        throw std::runtime_error(
            "The previous Program recording writer is still blocked inside Media Foundation; "
            "restart the media core to record again.");
      }
      ::corevideo::core::nativeLogf("[recording] abandoned Program writer exited late; recording available again\n");
      // Its late finalize published the final snapshot; adopt it so the take's
      // terminal state reads "stopped", never the abandoned thread's "recording".
      {
        std::lock_guard<std::mutex> lock(programSnapshotMutex_);
        if (programSnapshot_.recordingStatus == "recording" || programSnapshot_.recordingStatus == "warning")
          programSnapshot_.recordingStatus = "stopped";
      }
      session_ = session();
      writeEditTimeline_ = false; // This abandoned take has already been reported.
      session_.recordingStatus = "stopped";
      programWorker_.reset();
      programAbandoned_ = false;
    }
    closeWriters();
    muxEpoch_.store(0);
    epochClosing_ = false;
    dispatchActive_ = true;
    activeRequest_ = request_;
    committedIsoTracks_.store(0, std::memory_order_release);
    requiredIsoTracks_ = 0;
    preparedIsoTracks_.store(0, std::memory_order_release);
    latestIsoReadyAt_.store(0, std::memory_order_release);
    startupBacklogPending_.store(false, std::memory_order_relaxed);  // review of #1657
    closingWriters_.store(false, std::memory_order_release);
    pendingIsoPreparations_.store(0, std::memory_order_release);
    startupPool_ = std::make_shared<std::atomic<uint64_t>>(0);  // #1656: one per take
    programAudioContinuity_ = {};
    recordingStart_.begin(request_.captureEpoch100ns, (std::numeric_limits<int64_t>::max)());
    session_.recordingMuxEpoch100ns = 0;
    session_.recordingWriterReadyAt100ns = 0;
    session_.recordingRequestedAt100ns = request_.captureEpoch100ns;
    session_.recordingStartupDroppedAudioPackets = 0;
    session_.active = true;
    // Fresh session: re-decide full-res vs preview from this session's frames.
    fullResLocked_ = false;
    nv12MismatchWarned_ = false;
    session_.destinations = destinations;
    session_.isoParticipantIds = isoParticipantIds.empty() ? request_.isoParticipantIds : isoParticipantIds;
    session_.encodedFrameCount = 0;
    session_.programWriteQueue = {};
    session_.recordingArtifactPath.clear();
    session_.recordingSessionDir.clear();
    session_.recordingManifestPath.clear();
    session_.isoStreams.clear();
    session_.recordingBytesWritten = 0;
    session_.recordingDurationMs = 0;
    session_.recordingVideoFrameCount = 0;
    programContinuity_ = {};
    session_.recordingVideoPrerollFrameCount = 0;
    session_.recordingVideoTailFrameCount = 0;
    session_.recordingVideoHeldFrameCount = 0;
    programBufferHeldFrames_ = 0;
    session_.recordingMuxVideoFrameCount = 0;
    session_.recordingAudioPrerollSampleCount = 0;
    session_.recordingAudioTailSampleCount = 0;
    session_.recordingLastFrameNumber = 0;
    session_.recordingWidth = 0;
    session_.recordingHeight = 0;
    session_.recordingFps = 0;
    session_.recordingContainerFormat.clear();
    session_.recordingVideoCodec.clear();
    session_.recordingAudioCodec.clear();
    session_.recordingAudioBitrateKbps = request_.audioBitrateKbps;
    session_.recordingAudioPacketCount = 0;
    session_.recordingAudioSampleCount = 0;
    session_.recordingAudioChannels = 0;
    session_.recordingAudioSampleRate = 0;
    session_.recordingMetadataValid = false;
    session_.recordingWarning.clear();
    session_.isoAdmission.reset();  // #935: never carry a previous take's spill
    session_.programEncoderPath.clear();
    session_.programVideoWorkUs.reset();
    session_.recordingError.clear();
    session_.recordingSessionId = request_.sessionId;
    session_.recordingTargetFolder = request_.targetFolder;
    session_.recordingFilenamePrefix = request_.filenamePrefix;
    session_.recordingFormat = request_.format;
    session_.recordingQuality = request_.quality;
    session_.recordingStatus = "encoding";
    if (std::find(destinations.begin(), destinations.end(), "recording") != destinations.end()) {
      session_.recordingStatus = "recording";
      // #1656 (owner ruling 2026-12-27): Record PREEMPTS an in-flight capacity
      // probe instead of waiting up to 5 s for it (#1042). Waiting held the writer
      // open while every frame had to be held or lost. preemptProbe takes this
      // take's recording hold first, so the probe stops at its next session and
      // its result is discarded; it re-runs once idle. ISO placement then uses
      // the cached answer, else the assumed capacity, loudly (#935).
      // The hold is a token, not a global flag (#1636): releasing it (Stop, or
      // this sink's destruction) clears only this take's hold. A capacity probe
      // transiently occupies hardware encoder sessions; it must never compete
      // with a live show for them.
      const auto previousToken = recordingToken_;
      isoArmWait_ = EncoderCapacityCache::instance().preemptProbe(recordingProbeKey(request_));
      recordingToken_ = isoArmWait_.recordingToken;
      EncoderCapacityCache::instance().releaseRecordingToken(previousToken);
      openRecordingWriters();
      if (independentIsoWriters_ && program_.writing()) {
        publishProgramSnapshot();
        programWorker_ = std::make_unique<RecordingTrackWorker>([this] {
          programWorkerComInitialized_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        }, [this] {
          finalizeProgram();
          programFileFinalized_.store(true, std::memory_order_release);
          if (programWorker_ && programWorker_->abandoned()) {
            // #1030: a LATE finalize after the lane abandoned this worker. Stop
            // already returned (and skipped session_), so settle the terminal
            // state here, on the thread that owns session_, and keep saying
            // what happened instead of reverting to "recording".
            if (session_.recordingStatus == "recording" || session_.recordingStatus == "warning")
              session_.recordingStatus = "stopped";
            session_.recordingWarning =
                "The Program recording writer stopped responding at Stop and finalized late; "
                "Program.mp4 is complete.";
            std::lock_guard<std::mutex> lock(programSnapshotMutex_);
            // Keep the ISO outcomes the lane published beside the abandoned
            // Program; Program's own abandonment no longer applies.
            session_.isoStreams = programSnapshot_.isoStreams;
            session_.recordingError = abandonedIsoNote_;
            if (!abandonedIsoNote_.empty()) session_.recordingWarning += " " + abandonedIsoNote_;
          }
          publishProgramSnapshot();
          if (programWorkerComInitialized_) CoUninitialize();
        }, activeRequest_.writeQueueDepth, RecordingQueuePolicy::audioPacketCapacity, 96,
           true, RecordingQueuePolicy::steadyAudioSamples(activeRequest_.writeQueueDepth, activeRequest_.fps),
               recordingQueueByteCapacity("program"), RecordingQueuePolicy::audioReserveSamples,
               RecordingQueuePolicy::startupBudgetBytes);
        programWorker_->useStartupPool(startupPool_, RecordingQueuePolicy::startupBudgetBytes);
        programWorker_->setLabel("program");
        programWorker_->setSteadyHold(std::chrono::milliseconds(RecordingQueuePolicy::steadyHoldMs));
        programWorker_->setUpstreamBacklog(startupBacklogPending_.load(std::memory_order_relaxed));
      }
    }
    return session();
  }

  void setStartupBacklogPending(bool pending) override {
    // Dispatch thread, which owns programWorker_ and the ISO workers. Each worker
    // decides under its own mutex whether startup is over (it alone knows whether
    // its first frame was written), so neither order of the two inputs is lost.
    startupBacklogPending_.store(pending, std::memory_order_relaxed);
    if (programWorker_) programWorker_->setUpstreamBacklog(pending);
    for (auto& iso : isoWriters_)
      if (iso->worker) iso->worker->setUpstreamBacklog(pending);
  }

  // #1656: the take is closing and no ISO preparation is still queued or running,
  // so readiness can no longer complete. Until then a closing take still drains:
  // preparations already queued finish and the items behind them are written.
  bool readinessCannotComplete() const {
    return closingWriters_.load(std::memory_order_acquire) &&
        pendingIsoPreparations_.load(std::memory_order_acquire) == 0 &&
        preparedIsoTracks_.load(std::memory_order_acquire) != requiredIsoTracks_;
  }
  // #1656: an ISO item (video or audio) waiting for the shared epoch on its file's
  // worker. It must also give way when its own writer's preparation was
  // invalidated (a format change queued a re-preparation BEHIND it in this FIFO;
  // waiting would deadlock), and when readiness can no longer complete.
  bool isoItemMayProceed(const IsoWriterEntry& entry) const {
    return muxEpoch_.load(std::memory_order_acquire) || epochClosing_ ||
        !entry.prepared.load(std::memory_order_acquire) || readinessCannotComplete();
  }

  // #1656: a Program work item produced while the selected ISO encoders open waits
  // here, on the Program worker, until every ISO is ready (or the take closes).
  // FIFO: everything behind it waits too, bounded by the worker's startup budget.
  bool waitForIsoPreparation() {
    if (requiredIsoTracks_ == 0 || muxEpoch_.load(std::memory_order_acquire)) return true;
    std::unique_lock<std::mutex> lock(epochMutex_);
    epochCv_.wait(lock, [this] {
      return muxEpoch_.load(std::memory_order_acquire) || epochClosing_ ||
          preparedIsoTracks_.load(std::memory_order_acquire) == requiredIsoTracks_ ||
          readinessCannotComplete();
    });
    return muxEpoch_.load(std::memory_order_acquire) ||
        preparedIsoTracks_.load(std::memory_order_acquire) == requiredIsoTracks_;
  }

  void submit(const ProgramFrame& frame) override {
    // #1656: Program frames produced while the selected ISO encoders open are part
    // of the take. They are held in the Program worker (its startup budget) and
    // written once every ISO is ready, instead of being refused here.
    if (programWorker_) {
      auto captured = frame;
      if (captured.timelineTimestamp100ns <= 0) captured.timelineTimestamp100ns = now100ns();
      const size_t bytes = captured.programNv12Bytes().size() + captured.programFullBgra.bgra.size() + programOutputThumbnail(captured).bgra.size();
      programWorker_->post(RecordingTrackWorker::Kind::Video, [this, frame = std::move(captured)] {
        if (!waitForIsoPreparation()) return;  // the take closed before its ISOs were ready
        writeProgram(frame);
        // #1649: the worker ends startup once this is set AND the upstream backlog drained.
        if (session_.recordingMuxVideoFrameCount > 0) programWorker_->finishStartup();
        publishProgramSnapshot();
      }, bytes);
    } else writeProgram(frame);
  }

  void observeProgramEdit(const ProgramFrame& frame) {
    if (!writeEditTimeline_) return;
    const auto& scene = frame.renderPlanEvidence ? frame.renderPlanEvidence->sceneId : frame.renderPlanId;
    // A speaker change inside a two-box or keyed scene is an edit even when
    // both sides must use Program. Graphics animation alone is not a new cut.
    compositionSources_.clear();
    if (frame.recordingIsoSourceId.empty() && frame.renderPlanEvidence) {
      for (const auto& layer : frame.renderPlanEvidence->layers) {
        if (layer.opacity <= 0.f || (layer.participantId.empty() && layer.mediaAssetId.empty())) continue;
        compositionSources_.append(layer.sourceId);
        compositionSources_.push_back('\0');
      }
    }
    editTimeline_.observe(program_.videoPts(), scene, frame.recordingIsoSourceId, compositionSources_);
  }

  void writeProgram(const ProgramFrame& frame) {
    if (!session_.active) {
      return;
    }
    ++session_.encodedFrameCount;
    session_.recordingLastFrameNumber = frame.frameNumber;
    if (!program_.writing()) {
      return;
    }
    programWriteStallQa_.beforeWrite("program", session_.recordingVideoFrameCount);

    // Feed the REAL composed program pixels — the FULL-RESOLUTION readback, not
    // `preview`, which is a 320x180 UI thumbnail. Writing the thumbnail into a
    // writer opened at program dimensions is what put the whole show into a
    // small corner of an otherwise black frame (rig-verified against a July 13
    // recording: 8995 frames at a flat luma of 4). The virtual camera and RTMP
    // already prefer the full-res buffer; recording was the last consumer still
    // reading the thumbnail.
    //
    // The full-res tap is ASYNCHRONOUS — it publishes on the ticks where its
    // readback completed and is EMPTY on the rest — so once full-res has been
    // seen, NEVER downgrade: a mid-file geometry flip is the same defect again.
    // Skip the tick instead; the PTS clock timestamps each frame at the wall
    // time it was submitted, so a skipped tick costs one frame, not sync.
    //
    // WINDOWS takes the NV12 branch: `programFullBgra` is populated only by the
    // macOS Metal compositor, so on Windows the full-resolution program exists
    // solely as NV12 (produced by MediaCore via compositor->takeVcamNv12, the
    // same tap the virtual camera and RTMP consume). The writer was opened with
    // a matching NV12 media type when the request asked for it.
    if (programWritesNv12_) {
      // #1521 / #1612: a recording that is not 1080p muxes the Program buffer's sized
      // NV12, made at the recording's size whatever the canvas; 1080p keeps the 1080p
      // tap. A frame whose chosen tap is missing or has another size (the tap's size
      // changed under a running file) is skipped, never scaled or written into the
      // wrong geometry; the continuity count names it.
      static const std::vector<uint8_t> kNoNv12;
      const bool sized = activeRequest_.programSizeNv12;
      const auto& programNv12 = sized ? (frame.programSizeNv12Shared ? *frame.programSizeNv12Shared : kNoNv12)
                                      : frame.programNv12Bytes();
      const int nv12Width = sized ? frame.programSizeNv12Width : frame.programNv12Width;
      const int nv12Height = sized ? frame.programSizeNv12Height : frame.programNv12Height;
      if (programNv12.empty() || nv12Width <= 0 || nv12Height <= 0) {
        return;  // async tap had nothing this tick — skip, never downgrade
      }
      if (sized && (nv12Width != activeRequest_.width || nv12Height != activeRequest_.height)) {
        if (!sizedNv12MismatchWarned_) {
          sizedNv12MismatchWarned_ = true;
          session_.recordingWarning = "Program recording skipped frames: the Program is " + std::to_string(nv12Width) +
              "x" + std::to_string(nv12Height) + " but this recording is " + std::to_string(activeRequest_.width) + "x" +
              std::to_string(activeRequest_.height) + ".";
        }
        return;
      }
      const LONGLONG timelineNow =
          frame.timelineTimestamp100ns > 0 ? frame.timelineTimestamp100ns : now100ns();
      if (!selectProgramEpoch(timelineNow)) return;
      const auto pts = recordingClock_.videoPts(timelineNow, programFrameKey(frame));
      if (!pts) {
        return;  // already muxed
      }
      std::string nv12Error;
      observeIsoEncoderInputForTest(kProgramEncoderInputId, frame.frameNumber, IsoEncoderInputFormat::Nv12,
                                    nv12Width, nv12Height, nv12Width,
                                    programNv12.data(), programNv12.size());
      if (!program_.writeVideoNv12(programNv12.data(), nv12Width, nv12Height, *pts, nv12Error)) {
        setRecordingFailure("Media Foundation could not write program video", nv12Error);
        return;
      }
      if (frame.programBufferHeld) ++programBufferHeldFrames_;  // #1674: a counted repeated picture
      observeProgramEdit(frame);
      programContinuity_.observe(frame.productionAnchorNs, frame.productionSlot);
      ++session_.recordingVideoFrameCount;
      session_.recordingStatus = "recording";
      flushStartupAudio();
      session_.recordingVideoPrerollFrameCount = program_.videoPrerollFrameCount();
      session_.recordingVideoTailFrameCount = program_.videoTailFrameCount(); session_.recordingVideoHeldFrameCount = program_.videoHoldFrameCount() + programBufferHeldFrames_;
      session_.recordingMuxVideoFrameCount = program_.videoFrameCount();
      session_.recordingAudioTypeRetries = program_.audioTypeRetries();
      session_.recordingAudioEncoderRestarts = program_.audioEncoderRestarts();
      session_.recordingAudioPrerollSampleCount = program_.audioPrerollSampleCount();
      session_.recordingAudioTailSampleCount = program_.audioTailSampleCount();
      session_.recordingDurationMs = recordingClock_.lastVideoPts100ns() / 10'000;
      updateBytesWritten();
      return;
    }

    // LOUD, not silently wrong: the full-resolution NV12 tap exists on this frame,
    // yet we are about to mux BGRA. Since #1612 MediaCore routes every recording
    // size to an NV12 tap (1080p tap, or the Program buffer's sized tap at the
    // recording's size), so this is reached only on a compositor without the sized
    // tap (no Program buffer) at a non-1080p size. The result is the 320x180
    // preview in the corner of the frame - the defect #372/#373 fixed for 1080p -
    // so say so instead of shipping a silently broken file. Once per session.
    if (!programWritesNv12_ && !frame.programNv12Bytes().empty() && !nv12MismatchWarned_) {
      nv12MismatchWarned_ = true;
      session_.recordingWarning =
          "Program recording is muxing the low-resolution preview: the full-resolution program "
          "tap is " + std::to_string(frame.programNv12Width) + "x" +
          std::to_string(frame.programNv12Height) + " but this recording is " +
          std::to_string(activeRequest_.width) + "x" + std::to_string(activeRequest_.height) +
          ". Record at the tap resolution for a full-quality program.";
    }

    const bool hasFull = !frame.programFullBgra.bgra.empty() &&
                         frame.programFullBgra.width > 0 && frame.programFullBgra.height > 0;
    if (hasFull) {
      fullResLocked_ = true;
    } else if (fullResLocked_) {
      return;
    }
    const auto& preview = hasFull ? frame.programFullBgra : programOutputThumbnail(frame);  // marked on a trial
    if (preview.bgra.empty() || preview.width <= 0 || preview.height <= 0) {
      return;
    }
    // Shared-epoch clock (spec 4.3): the audio worker re-submits the LATEST
    // program frame every ~20ms tick; the clock dedups by frameNumber so each
    // composed frame is muxed exactly once, timestamped at the wall time it
    // was submitted — keeping the video timeline aligned with the
    // sample-counted audio track instead of drifting monotonically apart.
    const LONGLONG timelineNow =
        frame.timelineTimestamp100ns > 0 ? frame.timelineTimestamp100ns : now100ns();
    if (!selectProgramEpoch(timelineNow)) return;
    const auto pts = recordingClock_.videoPts(timelineNow, programFrameKey(frame));
    if (!pts) {
      return;  // this program frame is already in the file
    }
    const int srcStride = preview.width * 4;
    std::string error;
    observeIsoEncoderInputForTest(kProgramEncoderInputId, frame.frameNumber, IsoEncoderInputFormat::Bgra, preview.width,
                                  preview.height, srcStride, preview.bgra.data(),
                                  static_cast<size_t>(srcStride) * preview.height);
    if (!program_.writeVideo(preview.bgra.data(), preview.width, preview.height, srcStride, *pts, error)) {
      setRecordingFailure("Media Foundation could not write program video", error);
      return;
    }
    if (frame.programBufferHeld) ++programBufferHeldFrames_;  // #1674: a counted repeated picture
    // ISO-1: each selected source's OWN video is muxed by submitIsoVideo (mapped
    // sourceId → per-source writer), not the composed program frame. Program is
    // priority-1 and never regressed by ISO — the two paths are independent.

    observeProgramEdit(frame);
    programContinuity_.observe(frame.productionAnchorNs, frame.productionSlot);
    ++session_.recordingVideoFrameCount;
    session_.recordingStatus = "recording";
    flushStartupAudio();
    session_.recordingVideoPrerollFrameCount = program_.videoPrerollFrameCount();
    session_.recordingVideoTailFrameCount = program_.videoTailFrameCount(); session_.recordingVideoHeldFrameCount = program_.videoHoldFrameCount() + programBufferHeldFrames_;
    session_.recordingMuxVideoFrameCount = program_.videoFrameCount();
    session_.recordingAudioTypeRetries = program_.audioTypeRetries();
    session_.recordingAudioEncoderRestarts = program_.audioEncoderRestarts();
    session_.recordingAudioPrerollSampleCount = program_.audioPrerollSampleCount();
    session_.recordingAudioTailSampleCount = program_.audioTailSampleCount();
    session_.recordingDurationMs = recordingClock_.lastVideoPts100ns() / 10'000;
    updateBytesWritten();
  }

  // Platform phase 2, Task 8: each ISO feed carries the trial watermark at its
  // writer's size. MediaCore's command thread sets it at launch and clears it
  // for good; every writer reads it once per frame (IsoWatermarkSlot).
  void setIsoWatermark(std::shared_ptr<const compositor::WatermarkImage> image) override {
    isoWatermark_.set(std::move(image));
  }

  void setAudioContentLatencySamples(int latencySamples) override {
    audioContentLatencySamples_.store(latencySamples > 0 ? latencySamples : 0,
                                      std::memory_order_relaxed);
  }

  void submitAudio(const float* interleaved, int frameCount, int channels, int sampleRate) override {
    submitAudioAt(interleaved, frameCount, channels, sampleRate, now100ns());
  }

  void submitAudioAt(const float* interleaved, int frameCount, int channels, int sampleRate,
                     int64_t timelineTimestamp100ns) override {
    submitRecordingAudioAt(interleaved, frameCount, channels, sampleRate, timelineTimestamp100ns, std::nullopt);
  }

  void submitRecordingAudioAt(const float* interleaved, int frameCount, int channels, int sampleRate,
                              int64_t timelineTimestamp100ns, std::optional<uint64_t> samplePosition) override {
    // #1656: held like Program video while the ISO encoders open.
    if (programWorker_) {
      if (!interleaved || frameCount <= 0 || channels <= 0) return;
      std::vector<float> pcm(interleaved, interleaved + static_cast<size_t>(frameCount) * channels);
      const auto timestamp = timelineTimestamp100ns > 0 ? timelineTimestamp100ns : now100ns();
      const auto bytes = pcm.size() * sizeof(float);
      programWorker_->post(RecordingTrackWorker::Kind::Audio,
          [this, pcm = std::move(pcm), frameCount, channels, sampleRate, timestamp, samplePosition] {
            if (!waitForIsoPreparation()) return;
            writeProgramAudio(pcm.data(), frameCount, channels, sampleRate, timestamp, samplePosition);
            publishProgramSnapshot();
          }, bytes, frameCount);
    } else writeProgramAudio(interleaved, frameCount, channels, sampleRate, timelineTimestamp100ns, samplePosition);
  }

  void writeProgramAudio(const float* interleaved, int frameCount, int channels, int sampleRate,
                         int64_t timelineTimestamp100ns, std::optional<uint64_t> samplePosition = std::nullopt) {
    if (!session_.active || interleaved == nullptr || frameCount <= 0 || channels <= 0) {
      return;
    }
    if (!program_.writing()) {
      return;
    }
    std::string error;
    if (!program_.audioConfigured()) {
      // The audio stream is configured up front in openRecordingWriters (it
      // cannot be added after BeginWriting); if it is missing here the open
      // already failed and surfaced a recording failure.
      return;
    }
    if (channels != program_.audioChannels() || sampleRate != program_.audioSampleRate()) {
      // Defensive: the program tap is canonically 48kHz stereo. Drop mismatched
      // buffers (with a visible warning) rather than mux garbage or kill the
      // whole recording session.
      if (session_.recordingWarning.empty()) {
        session_.recordingWarning =
            "Program audio format " + std::to_string(sampleRate) + "Hz/" + std::to_string(channels) +
            "ch does not match the recording AAC stream (" + std::to_string(program_.audioSampleRate()) +
            "Hz/" + std::to_string(program_.audioChannels()) + "ch); dropping audio buffers.";
      }
      return;
    }

    // Down/area-mix to the program writer's channel count is handled by MF's PCM
    // input type matching what we declared; we pass channels through unchanged
    // since the program tap is already stereo. Convert/write float -> 16-bit PCM.
    // A3: the clock LATCHES the plugin content latency at the first buffer
    // (see RecordingPtsClock) so a delayed program mix keeps A/V truth.
    recordingClock_.setAudioContentLatency(audioContentLatencySamples_.load(std::memory_order_relaxed));
    const auto capturedAt = timelineTimestamp100ns > 0 ? timelineTimestamp100ns : now100ns();
    if (!recordingStart_.epoch()) {
      // At most32 canonical20ms packets (256KiB), never an unbounded wait for
      // a Program frame. Larger malformed inputs do not expand this bound.
      // Review of #1657: bounded by TIME, matching the video hold (96 frames at the
      // take's rate, plus 0.5 s): a 1-2 s open used to overflow the fixed 32 packets
      // (640 ms) and start the audio late. One packet is at most 100 ms.
      const auto holdSeconds = 96.0 / (std::max)(1, activeRequest_.fps) + 0.5;
      const auto capSamples = static_cast<int64_t>(holdSeconds * (std::max)(1, sampleRate));
      // Review of #1657 (round 2): evict the OLDEST, so the buffer always holds the
      // most recent window: the epoch lands at the newest held video, and audio at
      // and after it must be kept. Also bounded in bytes (8 MB).
      constexpr size_t kStartupAudioBytes = 8u * 1024u * 1024u;
      const auto packetBytes = static_cast<size_t>(frameCount) * static_cast<size_t>(channels) * sizeof(float);
      // Final review of #1657: validate the packet BEFORE evicting for it. A
      // malformed (oversized) packet is refused alone; it never costs held audio.
      if (frameCount > (std::max)(960, sampleRate / 10) || packetBytes > kStartupAudioBytes) {
        ++session_.recordingStartupDroppedAudioPackets;
        session_.recordingWarning = "Recording startup audio exceeded its bounded buffer.";
        return;
      }
      while (!startupAudio_.empty() &&
             (startupAudioSamples_ + frameCount > capSamples || startupAudioBytes_ + packetBytes > kStartupAudioBytes)) {
        startupAudioSamples_ -= startupAudio_.front().frames;
        startupAudioBytes_ -= startupAudio_.front().pcm.size() * sizeof(float);
        startupAudio_.pop_front();
        ++session_.recordingStartupDroppedAudioPackets;
      }
      startupAudio_.push_back({std::vector<float>(interleaved, interleaved + frameCount * channels), frameCount, channels, sampleRate, capturedAt, samplePosition});
      startupAudioSamples_ += frameCount;
      startupAudioBytes_ += packetBytes;
      return;
    }
    const auto boundary = recordingClock_.trimAudioToEpoch(capturedAt, frameCount, sampleRate);
    if (boundary.retainedFrames == 0) return;
    interleaved += static_cast<size_t>(boundary.skippedFrames) * static_cast<size_t>(channels);
    frameCount = boundary.retainedFrames;
    if (samplePosition) {
      auto missing = programAudioContinuity_.gapBefore(*samplePosition + boundary.skippedFrames, frameCount);
      while (missing > 0) {
        const auto samples = static_cast<int>((std::min)(missing, static_cast<uint64_t>(4800)));
        const auto silencePts = recordingClock_.audioPts(boundary.timestamp100ns, samples, sampleRate);
        if (!program_.writeAudioSilence(samples, silencePts, error)) {
          setRecordingFailure("Media Foundation could not fill a recording audio gap", error);
          return;
        }
        missing -= samples;
      }
    }
    const LONGLONG audioPts = recordingClock_.audioPts(boundary.timestamp100ns, frameCount, sampleRate);
    if (program_.writeAudio(interleaved, frameCount, audioPts, error)) {
      session_.recordingAudioPrerollSampleCount = program_.audioPrerollSampleCount();
      session_.recordingAudioTailSampleCount = program_.audioTailSampleCount();
      session_.recordingAudioPacketCount = program_.audioPacketCount();
      session_.recordingAudioSampleCount = program_.audioSampleCount();
      session_.recordingAudioChannels = program_.audioChannels();
      session_.recordingAudioSampleRate = program_.audioSampleRate();
      session_.recordingAudioBitrateKbps = program_.audioBitrateKbps();
    } else if (!error.empty() &&
               session_.recordingWarning.rfind("Media Foundation dropped program audio", 0) != 0) {
      // A failed audio WriteSample used to vanish silently (video kept muxing,
      // the finalized MP4 just had no AAC track and nothing was surfaced).
      // Keep the recording alive but make the drop visible — and let it
      // OVERWRITE a benign earlier note (e.g. the format-fallback warning),
      // which previously masked the drop entirely.
      session_.recordingWarning = "Media Foundation dropped program audio: " + error + ".";
    }
    // ISO-1 is VIDEO-ONLY: the ISO writers have no audio stream (per-source audio
    // stems are ISO-2). The old placeholder wrote the PROGRAM mix into every ISO
    // — removed; an ISO must carry its own source, not the program proxy.
    updateBytesWritten();
  }

  // ISO-1: mux each selected source's own video into its own MP4. Runs on the
  // async encoder writer thread (never coreMutex / the audio worker), so the
  // I420->NV12 interleave and disk WriteSample are off every hot path.
  void enableIndependentIsoWriters() override { independentIsoWriters_ = true; }
  bool supportsIndependentRecordingQueues() const override { return independentIsoWriters_; }

  void submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) override {
    if (!dispatchActive_ || (!independentIsoWriters_ && !muxEpoch_.load(std::memory_order_acquire))) return;
    for (const auto& source : sources) {
      const auto found = isoIndexBySource_.find(source.sourceId);
      if (found == isoIndexBySource_.end()) continue;
      auto& entry = *isoWriters_[found->second];
      ensureIsoWorker(entry);
      if (entry.worker && !muxEpoch_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> preparationLock(epochMutex_);
        // Formats become fixed together when the last selected writer is ready.
        // Until then, a changed writer format invalidates its preparation.
        if (preparedIsoTracks_.load(std::memory_order_acquire) != requiredIsoTracks_) {
          if (source.frame.hasI420() || source.frame.hasPixels()) {
            const bool i420 = source.frame.hasI420();
            const auto [width, height] = isoWriterDimensions(entry, source.frame);
            const auto input = i420 ? VideoInput::Nv12 : VideoInput::Bgra;
            const auto colourTags = isoI420ColourTags(source.frame.i420FullRange, source.frame.i420Bt601);
            if (entry.prepared.load(std::memory_order_acquire) &&
                (width != entry.preparationWidth || height != entry.preparationHeight || input != entry.preparationInput)) {
              entry.prepared.store(false, std::memory_order_release);
              preparedIsoTracks_.fetch_sub(1, std::memory_order_acq_rel);
              entry.preparationQueued = false;
              // #1656: items of this file waiting for the epoch sit AHEAD of the
              // re-preparation in its FIFO; wake them so they cannot block it.
              epochCv_.notify_all();
            }
            // Keep the latest observed format even while opening the writer.
            // A completed open for an obsolete format cannot satisfy readiness.
            entry.preparationWidth = width; entry.preparationHeight = height; entry.preparationInput = input;
            if (!entry.preparationQueued) {
              const auto request = isoRequest_;
              pendingIsoPreparations_.fetch_add(1, std::memory_order_acq_rel);
              entry.preparationQueued = entry.worker->post(RecordingTrackWorker::Kind::Video,
                  [this, &entry, request, width, height, input, colourTags] {
                    // #1656: a preparation that ends (any outcome) may release waiters.
                    struct PreparationEnded {
                      MediaFoundationEncoderSink* sink;
                      ~PreparationEnded() {
                        { std::lock_guard<std::mutex> lock(sink->epochMutex_);
                          sink->pendingIsoPreparations_.fetch_sub(1, std::memory_order_acq_rel); }
                        sink->epochCv_.notify_all();
                      }
                    } ended{this};
                    if (prepareIsoWriter(entry, width, height, input, *request, true, colourTags)) {
                      std::lock_guard<std::mutex> readyLock(epochMutex_);
                      if (width != entry.preparationWidth || height != entry.preparationHeight || input != entry.preparationInput) {
                        entry.preparationQueued = false;
                        return;
                      }
                      latestIsoReadyAt_.store((std::max)(latestIsoReadyAt_.load(std::memory_order_relaxed), now100ns()),
                                             std::memory_order_release);
                      entry.prepared.store(true, std::memory_order_release);
                      preparedIsoTracks_.fetch_add(1, std::memory_order_release);
                      epochCv_.notify_all();  // #1656: Program items wait for this
                    }
                    publishIsoTrack(entry);
                  });
            }
          }
          // #1656: no `continue`. The frame follows its writer's preparation in this
          // file's FIFO and waits for the shared epoch there, so a stem keeps every
          // picture from the Record request instead of starting at readiness.
        }
        // All pipelines are ready. Retain the short transition into the shared
        // epoch, rather than discarding footage captured before it is published.
      }
      if (entry.worker) {
        const auto request = isoRequest_;
        auto captured = source;
        if (captured.timelineTimestamp100ns <= 0) captured.timelineTimestamp100ns = now100ns();
        const size_t bytes = (captured.frame.i420 ? captured.frame.i420->size() : 0) +
                             (captured.frame.pixels ? captured.frame.pixels->size() : 0);
        entry.worker->post(RecordingTrackWorker::Kind::Video, [this, &entry, source = std::move(captured), request] {
          if (!entry.captureEpochAssigned) {
            std::unique_lock<std::mutex> epochLock(epochMutex_);
            epochCv_.wait(epochLock, [this, &entry] { return isoItemMayProceed(entry); });
            if (!muxEpoch_.load(std::memory_order_acquire)) return;
            entry.clock.reset(muxEpoch_.load(std::memory_order_acquire));
            entry.captureEpochAssigned = true;
          }
          const auto watermark = isoWatermark_.load();  // once per ISO frame
          const auto writeBegin = std::chrono::steady_clock::now();
          writeIsoVideo(entry, source, *request, watermark.get()); publishIsoTrack(entry);
          const auto writeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - writeBegin).count();
          if (writeMs >= 250 && entry.slowWritesLogged < 5) {
            // #1636: what made this file's queue overflow, if it did.
            ++entry.slowWritesLogged;
            const auto e = entry.worker->evidence();
            ::corevideo::core::nativeLogf("[iso-writer] source=%s video write took %lld ms at frame %lld "
                "(queued video=%zu audio=%zu, startup %s)\n", entry.sourceId.c_str(), static_cast<long long>(writeMs),
                static_cast<long long>(entry.videoFrameCount), e.queuedVideo, e.queuedAudio,
                entry.startupFinished ? "finished" : "open");
          }
        }, bytes);
      } else {
        const auto watermark = isoWatermark_.load();
        writeIsoVideo(entry, source, *isoRequest_, watermark.get()); publishIsoTrack(entry);
      }
    }
    // #529: the per-ISO status rebuild does NOT run here. submitIsoVideo carries
    // one source, so at eight ISOs and 60fps this ran ~480x/s, rebuilding all
    // eight status records (16 mutex acquisitions, >100 string copies) on the
    // single dispatch thread that has to keep every writer fed — and once a
    // writer had dropped anything its warning was recomposed on every pass, so
    // the cost grew with the damage. It is a READ-side concern: session() does
    // it, so the numbers are still exact for whoever asks, and nobody pays for
    // a status nobody read. See session().
  }

  void submitIsoAudio(const std::vector<IsoSourceAudio>& sources) override {
    // #1656: independent writers take ISO audio during preparation too; it waits
    // for the shared epoch in the file's worker like the stem's video.
    if (!dispatchActive_ || (!muxEpoch_.load(std::memory_order_acquire) && !independentIsoWriters_)) return;
    for (const auto& source : sources) {
      const auto found = isoIndexBySource_.find(source.sourceId);
      if (found == isoIndexBySource_.end()) continue;
      auto& entry = *isoWriters_[found->second];
      if (departedSilenceOnly(source)) {
        // Never queue silence for a departed participant (#1030): it grew the
        // file past the departure and, with no sibling video, wedged the writer.
        if (!entry.departureLogged) {
          entry.departureLogged = true;
          ::corevideo::core::nativeLogf("[recording] iso %s (%s) participant left the meeting; "
              "stem silence-fill stopped, file ends at its last real media\n",
              entry.displayName.c_str(), entry.sourceId.c_str());
        }
        continue;
      }
      if (entry.departureLogged && !source.departed) {
        entry.departureLogged = false;
        ::corevideo::core::nativeLogf("[recording] iso %s (%s) participant is back in the meeting\n",
            entry.displayName.c_str(), entry.sourceId.c_str());
      }
      ensureIsoWorker(entry);
      if (entry.worker) {
        auto captured = source;
        if (captured.timelineTimestamp100ns <= 0) captured.timelineTimestamp100ns = now100ns();
        const size_t bytes = captured.pcm.size() * sizeof(float);
        const uint64_t samples = captured.frameCount > 0 ? captured.frameCount : 960; // one silent audio tick
        entry.worker->post(RecordingTrackWorker::Kind::Audio, [this, &entry, source = std::move(captured)] {
          if (!entry.captureEpochAssigned) {
            std::unique_lock<std::mutex> epochLock(epochMutex_);
            epochCv_.wait(epochLock, [this, &entry] { return isoItemMayProceed(entry); });
            if (!muxEpoch_.load(std::memory_order_acquire)) return;
            entry.clock.reset(muxEpoch_.load(std::memory_order_acquire));
            entry.captureEpochAssigned = true;
          }
          const auto writeBegin = std::chrono::steady_clock::now();
          writeIsoAudio(entry, source); publishIsoTrack(entry);
          const auto writeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - writeBegin).count();
          if (writeMs >= 250 && entry.slowWritesLogged < 5) {
            ++entry.slowWritesLogged;
            ::corevideo::core::nativeLogf("[iso-writer] source=%s audio write took %lld ms at frame %lld (startup %s)\n",
                entry.sourceId.c_str(), static_cast<long long>(writeMs), static_cast<long long>(entry.videoFrameCount),
                entry.startupFinished ? "finished" : "open");
          }
        }, bytes, samples);
      } else { writeIsoAudio(entry, source); publishIsoTrack(entry); }
    }
  }

  void stopRecording() override {
    // Finalize the program + ISO writers so the MP4s gain their moov box and
    // are playable immediately. closeWriters() also refreshes
    // recordingBytesWritten from the finalized on-disk size. Subsequent
    // submit/submitAudio calls fall through safely (program_.writing() is
    // false), and the next start() reopens fresh writers.
    dispatchActive_ = false;
    closeWriters();
    if (!programAbandoned_ &&
        (session_.recordingStatus == "recording" || session_.recordingStatus == "warning")) {
      session_.recordingStatus = "stopped";
    }
    // The encoder sessions are free again, so the capacity probe may run.
    EncoderCapacityCache::instance().releaseRecordingToken(recordingToken_);
    recordingToken_ = 0;
  }

  // #529: the per-item question, answered without the per-ISO rebuild that
  // session() now owns. These four counters are maintained by submit /
  // submitAudio as the writes happen, so they are already current here.
  [[nodiscard]] EncoderProgress progress() const override {
    std::lock_guard<std::mutex> lock(programSnapshotMutex_);
    const auto& observed = programWorker_ ? programSnapshot_ : session_;
    auto result = EncoderProgress{programWorker_ ? observed.recordingMuxVideoFrameCount : observed.recordingVideoFrameCount,
                           observed.recordingAudioPacketCount, observed.encoderQueueDroppedVideoFrames,
                           observed.encoderQueueDroppedAudioPackets, observed.recordingError, observed.recordingWarning};
    if (independentIsoWriters_) {
      result.allRecordingWritersCommitted = observed.recordingMuxVideoFrameCount > 0 &&
          observed.recordingAudioSampleCount > 0 &&
          committedIsoTracks_.load(std::memory_order_acquire) == requiredIsoTracks_;
    }
    return result;
  }

  OutputSession session() const override {
    // Direct callers retain synchronous counts. Independent file writers
    // publish immutable Program snapshots; ISO snapshots are merged on read.
    // After Stop, return the retained finalized statuses instead of rebuilding
    // from an empty writer set. No read touches an active MF writer.
    OutputSession result;
    if (programWorker_) {
      std::lock_guard<std::mutex> lock(programSnapshotMutex_);
      result = programSnapshot_;
    } else {
      result = session_;
      result.recordingProgramMissingFrames = programContinuity_.missingFrames();
      result.recordingProgramContinuityObserved = programContinuity_.observed();
    }
    if (!isoWriters_.empty()) refreshIsoStreams(result);
    if (programWorker_) {
      const auto e = programWorker_->evidence();
      result.programWriteQueue = queueEvidence(e);
      result.programVideoWorkUs = e.videoWorkUs;
      result.encoderQueueDroppedVideoFrames += e.droppedVideo - e.startupDroppedVideo;
      result.encoderQueueDroppedAudioPackets += e.droppedAudio - e.startupDroppedAudio;
      result.recordingStartupDroppedVideoFrames += e.startupDroppedVideo;
      result.recordingStartupDroppedAudioPackets += e.startupDroppedAudio;
      if (e.droppedVideo > e.startupDroppedVideo || e.droppedAudio > e.startupDroppedAudio)
        result.recordingWarning = "Program recording queue overflowed; Program.mp4 lost media.";
      if (!e.error.empty()) result.recordingError = e.error;
    }
    result.recordingBytesWritten = result.recordingProgramBytesWritten;
    for (const auto& iso : result.isoStreams) result.recordingBytesWritten += iso.bytesWritten;
    if (result.recordingProgramMissingFrames > 0) {
      const auto warning = "Program recording missed " +
          std::to_string(result.recordingProgramMissingFrames) +
          " scheduled frames. Timing gaps are preserved.";
      result.recordingWarning = warning +
          (result.recordingWarning.empty() ? "" : " " + result.recordingWarning);
      if (result.recordingStatus == "recording") result.recordingStatus = "warning";
    }
    return result;
  }

 private:
  void openRecordingWriters() {
    // #1521: each ISO is priced at its own size when known (a Zoom camera's maximum), so a
    // 4K Program no longer prices eight 1080p ISOs as eight 4K ones.
    std::vector<RecordingQueueSource> queueSources;
    if (!request_.isoSources.empty()) {
      for (const auto& source : request_.isoSources)
        queueSources.push_back({source.sourceId, source.targetWidth, source.targetHeight});
    } else {
      auto ids = request_.isoParticipantIds.empty() ? session_.isoParticipantIds : request_.isoParticipantIds;
      for (auto& id : ids) queueSources.push_back({id.find(':') == std::string::npos ? "zoom:" + id : id, 0, 0});
    }
    const bool programNv12Tap = request_.programNv12 || request_.programSizeNv12;
    if (!RecordingQueuePolicy::accepts(request_.writeQueueDepth, request_.width, request_.height, programNv12Tap, queueSources)) {
      // A shallower queue that fits records the show, named in a warning; refuse only when none does.
      const int fitted = request_.writeQueueDepth >= RecordingQueuePolicy::minDepth &&
                                 request_.writeQueueDepth <= RecordingQueuePolicy::maxDepth
          ? RecordingQueuePolicy::fittingDepth(request_.writeQueueDepth, request_.width, request_.height, programNv12Tap, queueSources)
          : 0;
      if (fitted == 0) {
        setRecordingFailure("Recording write queue refused", "projected raw frame retention at the set depth exceeds the " +
            std::to_string(RecordingQueuePolicy::budgetBytes / (1024 * 1024)) +
            " MiB set-depth budget or depth is outside 4–30");
        return;
      }
      session_.recordingWarning = "Recording queue depth " + std::to_string(fitted) + " (set " +
          std::to_string(request_.writeQueueDepth) + ") to stay within the " +
          std::to_string(RecordingQueuePolicy::budgetBytes / (1024 * 1024)) + " MiB set-depth recording memory budget.";
      request_.writeQueueDepth = fitted;
    }
    // #1658: every ISO's steady queue rides through a Media Foundation write
    // stall (RecordingQueuePolicy::kIsoStallRideThroughMs), within a budget
    // that grows with physical memory when ISOs are armed; said when short.
    {
      const int fps = request_.fps > 0 ? request_.fps : kDefaultFps;
      isoQueueDepth_ = RecordingQueuePolicy::isoQueueDepth(request_.writeQueueDepth, request_.width, request_.height,
                                                           programNv12Tap, queueSources, fps);
      isoQueueBudgetBytes_ = RecordingQueuePolicy::isoBudgetBytes(queueSources.size());
      if (!queueSources.empty()) {
        const int heldMs = isoQueueDepth_ * 1000 / fps;
        const auto budgetMiB = std::to_string(isoQueueBudgetBytes_ / (1024 * 1024));
        ::corevideo::core::nativeLogf("[recording] iso steady queue %d frames (%d ms at %d fps; budget %s MiB)\n",
                                      isoQueueDepth_, heldMs, fps, budgetMiB.c_str());
        if (isoQueueDepth_ < RecordingQueuePolicy::isoRideThroughDepth(fps) && session_.recordingWarning.empty())
          session_.recordingWarning = "ISO write queues hold " + std::to_string(heldMs) + " ms (target " +
              std::to_string(RecordingQueuePolicy::kIsoStallRideThroughMs) + " ms) within the " + budgetMiB +
              " MiB recording memory budget.";
      }
    }
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const int width = request_.width > 0 ? request_.width : kDefaultWidth;
    const int height = request_.height > 0 ? request_.height : kDefaultHeight;
    const int fps = request_.fps > 0 ? request_.fps : kDefaultFps;
    const int bitrate = request_.targetBitrateMbps > 0 ? request_.targetBitrateMbps : 18;
    const std::string codec = request_.videoCodec.empty() ? "h264" : request_.videoCodec;
    const std::string requestedFormat = request_.format.empty() ? "mp4" : request_.format;
    if (requestedFormat != "mp4" && session_.recordingWarning.empty()) {
      session_.recordingWarning = "Media Foundation recorder currently writes MP4 artifacts; requested " +
                                  requestedFormat + " will be recorded as MP4.";
    }

    // Resolve the base folder; a bad target folder is LOUD (spec §4 — the silent
    // %TEMP% redirect is killed for ISO). `targetOk` is false when we fell back.
    bool targetOk = false;
    const auto baseDir = resolveTargetDir(targetOk);

    // Per-session subfolder so a show's artifacts stay together (spec §5):
    // <prefix>-<yyyymmdd-hhmmss>/Program.mp4 + ISO-NN-<SafeName>.mp4 + manifest.json.
    isoWriters_.clear();
    isoIndexBySource_.clear();
    sessionDir_.clear();
    sessionDirActive_ = false;
    std::filesystem::path programPath;
    {
      std::error_code ec;
      const auto baseName = request_.filenamePrefix + "-" + sessionTimestampFolder();
      for (int take = 1; ; ++take) {
        const auto candidate = baseDir / (take == 1 ? baseName : baseName + "-" + std::to_string(take));
        if (!std::filesystem::create_directory(candidate, ec)) {
          if (!ec || ec == std::errc::file_exists) continue;
          break;
        }
        sessionDir_ = candidate;
        sessionDirActive_ = true;
        programPath = candidate / "Program.mp4";
        break;
      }
    }
    if (!sessionDirActive_) {
      // Fall back to a flat program file in the base dir (program is priority-1 —
      // it still records). Old-scheme name with a ms suffix to avoid collisions.
      programPath = baseDir / (request_.filenamePrefix + "-program-" + std::to_string(now) + ".mp4");
    }

    // Select the ISO sources (prefer the display-name-bearing list; fall back to
    // the legacy flat id list where the id doubles as the display name).
    std::vector<IsoSourceSelection> isoSel = request_.isoSources;
    if (isoSel.empty()) {
      const auto& ids =
          !request_.isoParticipantIds.empty() ? request_.isoParticipantIds : session_.isoParticipantIds;
      for (const auto& id : ids) isoSel.push_back({id, id});
    }

    requiredIsoTracks_ = isoSel.size();

    // LOUD refusal (spec §7): never write ISO files into the temp fallback or a
    // non-creatable session folder. Program still records; ISO is disabled.
    if (!isoSel.empty() && (!targetOk || !sessionDirActive_)) {
      raiseIsoWarning(std::string("ISO recording disabled: ") +
                      (!targetOk ? "the recording folder '" + request_.targetFolder +
                                       "' is not writable (program is recording to a temporary folder)."
                                 : "could not create the per-session subfolder under '" +
                                       request_.targetFolder + "'."));
      isoSel.clear();
    }

    std::vector<std::string> isoSourceIds;
    isoSourceIds.reserve(isoSel.size());
    for (const auto& selection : isoSel) {
      isoSourceIds.push_back(selection.sourceId);
    }
    // Program owns the first hardware session. Place ISOs once at arm time:
    // overflow is forced onto the software MFT before any samples are written,
    // instead of discovering GPU exhaustion as zero-byte stems mid-show.
    //
    // The capacity is PROBED, not assumed. This used to be the literal
    // `8 / 1 / hardware:true / software:true`, which told a two-session laptop
    // that it had eight and then spilled the difference onto the CPU without
    // telling anybody. `lookup()` is non-blocking by contract — this call site
    // runs on the command path — so a cold cache reports "pending" and we fall
    // back to exactly the old assumed numbers, loudly.
    const auto probeKey = recordingProbeKey(request_);
    const auto probe = EncoderCapacityCache::instance().lookup(probeKey);
    const auto capacity = toIsoEncoderCapacity(probe, /*reservedForProgram=*/1);
    isoCapacitySummary_ = probe.describe();
    // #1656: consume the outcome ONCE (a re-run placement must not re-report it)
    // and word the snapshot from it, not from whether the probe is ready.
    const auto armWait = isoArmWait_;
    isoArmWait_ = {};
    std::string armWaitOutcome = "not-started";
    switch (armWait.outcome) {
      case EncoderCapacityCache::ArmWaitOutcome::Cached: armWaitOutcome = "cached"; break;
      case EncoderCapacityCache::ArmWaitOutcome::Preempted: armWaitOutcome = "preempted"; break;
      case EncoderCapacityCache::ArmWaitOutcome::NotStarted: break;
    }
    if (armWait.outcome == EncoderCapacityCache::ArmWaitOutcome::Preempted)
      isoCapacitySummary_ += " probe preempted by Record; placement used the assumed capacity";

    const auto isoPlacement = planIsoEncoders(isoSourceIds, IsoEncoderMode::Auto, capacity);

    // ADMISSION. A spill that this machine cannot carry is refused BEFORE the
    // show (program still records — same priority-1 treatment as the unwritable
    // folder above); a spill it can carry arms but says so on
    // `recording.warning` instead of hiding in the manifest. A capacity we only
    // ASSUMED may warn but never refuse: nobody's show gets blocked because we
    // could not read their driver.
    IsoCapacitySource capacitySource;
    capacitySource.probed = probe.probed;
    capacitySource.status = encoderProbeStatusId(probe.status);
    capacitySource.adapterDescription = probe.adapterDescription;
    capacitySource.ceilingIsCreationProofOnly = probe.ceilingIsCreationProofOnly;
    capacitySource.workload = probeKey.describe();
    const auto admission =
        evaluateIsoAdmission(isoPlacement, IsoEncoderMode::Auto, capacity, capacitySource);
    isoAdmissionCode_ = admission.code;
    // #935: publish the verdict structured, before a refusal clears the
    // selection, so a refusal is visible too. Absent when no ISO was selected.
    if (!isoSourceIds.empty()) {
      IsoAdmissionStatus published;
      published.decision = isoAdmissionDecisionId(admission.decision);
      published.code = admission.code;
      published.message = admission.message;
      published.hardwareCount = admission.hardwareCount;
      published.softwareCount = admission.softwareCount;
      published.unplacedCount = admission.unplacedCount;
      published.admissibleIsoCount = admission.admissibleIsoCount;
      published.probed = capacitySource.probed;
      published.probeStatus = capacitySource.status;
      published.capacity = isoCapacitySummary_;
      published.workload = capacitySource.workload;
      published.armWaitOutcome = armWaitOutcome;
      session_.isoAdmission = std::move(published);
    }
    if (!admission.message.empty()) {
      ::corevideo::core::nativeLogf("[recording] iso-admission %s: %s | %s\n",
                                    admission.code.c_str(), admission.message.c_str(),
                                    isoCapacitySummary_.c_str());
      raiseIsoWarning(admission.message);
    }
    if (!admission.armIso()) {
      isoSel.clear();
      isoSourceIds.clear();
    }

    std::string error;
    // NV12 when the compositor supplies the full-resolution program tap (see
    // RecordingSessionRequest::programNv12). It is both correct — the alternative
    // is muxing the 320x180 preview — and cheaper, since MF's H.264 encoder takes
    // NV12 natively and would otherwise convert from BGRA internally.
    programWritesNv12_ = request_.programNv12 || request_.programSizeNv12;  // #1521: either NV12 tap
    sizedNv12MismatchWarned_ = false;
    // Program can miss delivery slots under load. Preserve the elapsed gap
    // across MP4 fragments just as the ISO writers do; nominal durations make
    // later video drift ahead of continuous audio. This does not add frames.
    // COREVIDEO_QA_PROGRAM_SOFTWARE_ENCODER=1 (QA only, #935) withholds the
    // hardware-transform request so a test can prove the measured-path gates.
    const char* forceSoftware = std::getenv("COREVIDEO_QA_PROGRAM_SOFTWARE_ENCODER");
    const bool requestHardware = !(forceSoftware && std::string(forceSoftware) == "1");
    if (!requestHardware) {
      // Loud on purpose: a stale QA override in an operator's environment would otherwise
      // put Program on the CPU with nothing but the measured path to explain it.
      ::corevideo::core::nativeLogf("[recording] WARNING COREVIDEO_QA_PROGRAM_SOFTWARE_ENCODER=1: Program hardware encoder request WITHHELD (QA override, not a capacity decision)\n");
    }
    programPath_ = programPath;
    programFileFinalized_.store(false, std::memory_order_release);
    if (!program_.open(programPath, width, height, fps, bitrate, codec, error,
                       programWritesNv12_ ? VideoInput::Nv12 : VideoInput::Bgra,
                       requestHardware, true)) {
      setRecordingFailure("Media Foundation could not open program MP4 writer", error);
      return;
    }

    // Assign ISO-NN-<SafeName>.mp4 in selection order. Each writer opens after
    // real pixels arrive, at the selected canvas for Zoom cameras or native size
    // for other inputs.
    isoRequest_ = std::make_shared<const RecordingSessionRequest>(request_);
    isoWriters_.reserve(isoSel.size());
    std::map<std::string, int> nameCollisions;
    for (size_t i = 0; i < isoSel.size(); ++i) {
      auto owned = std::make_unique<IsoWriterEntry>();
      auto& entry = *owned;
      entry.committedTrackCount = &committedIsoTracks_;
      entry.sourceId = isoSel[i].sourceId;
      entry.displayName = isoSel[i].displayName.empty() ? isoSel[i].sourceId : isoSel[i].displayName;
      entry.hasAudio = isoSel[i].hasAudio;  // ISO-3: video-only for an unpaired capture source
      entry.targetWidth = isoSel[i].targetWidth;
      entry.targetHeight = isoSel[i].targetHeight;
      entry.encoderPath = isoPlacement[i].path;
      entry.encoderReason = isoPlacement[i].reason;
      std::string safe = sanitizeForFilename(entry.displayName, entry.sourceId);
      // Disambiguate duplicate sanitized names within a session.
      if (int& seen = nameCollisions[safe]; ++seen > 1) {
        safe += "-" + std::to_string(seen);
      }
      char idxBuf[8];
      std::snprintf(idxBuf, sizeof(idxBuf), "%02zu", i + 1);
      entry.path = sessionDir_ / ("ISO-" + std::string(idxBuf) + "-" + safe + ".mp4");
      entry.isoIndex = static_cast<int>(i + 1);
      if (const int refusals = qaAudioRefusalsFor(entry.sourceId); refusals > 0) {
        const int after = qaAudioRefusalsAfter();
        ::corevideo::core::nativeLogf("[recording] WARNING QA seam: %d audio writes of %s are refused after %d "
                                      "accepted (#1636)\n", refusals, entry.sourceId.c_str(), after);
        entry.writer.injectAudioRefusalsForQa(refusals, after);
      }
      isoIndexBySource_[entry.sourceId] = isoWriters_.size();
      publishIsoTrack(entry);
      isoWriters_.push_back(std::move(owned));
    }
    session_.recordingSessionDir = sessionDirActive_ ? sessionDir_.string() : baseDir.string();

    // Configure the program AAC audio stream UP FRONT. The MF sink writer rejects
    // AddStream after BeginWriting with MF_E_INVALIDREQUEST (0xC00D36B2), so the
    // previous "add the audio stream lazily on first audio" flow killed every
    // recording ~1 second in as soon as real program audio arrived (found by the
    // 2026-07-02 alpha soak: 10-min recording produced a 1-frame MP4 with
    // "could not add program AAC stream: 0xC00D36B2"). The program audio tap is
    // canonically 48kHz stereo; submitAudio drops mismatched formats with a
    // warning instead of failing the session. (ISO-1 ISO writers are video-only;
    // per-source audio stems are ISO-2, and slot into the same up-front-stream
    // discipline via Mp4Writer::open() then.)
    if (!program_.ensureAudioStream(2, 48000, request_.audioBitrateKbps, error)) {
      setRecordingFailure("Media Foundation could not add program AAC stream", error);
      return;
    }

    // Begin writing only after the stream is configured.
    if (!program_.beginWriting(error)) {
      setRecordingFailure("Media Foundation could not begin program writing", error);
      return;
    }
    session_.programEncoderPath = program_.encoderPath();

    // Preserve request/readiness timing, then select the first real scheduled
    // Program frame as the shared mux epoch. Neither independent track rebasing
    // nor black video padding may disguise writer startup latency.
    // #1649/#1656: a take starts at the first Program frame scheduled at or after
    // the Record REQUEST. Every frame produced while the writers open is held
    // (AsyncEncoderSink through this synchronous open; each file's worker through
    // ISO preparation), so those are real pictures, not padding. Audio and every
    // ISO stem are anchored to the same epoch.
    session_.recordingRequestedAt100ns = request_.captureEpoch100ns;
    session_.recordingWriterReadyAt100ns = now100ns();
    session_.recordingMuxEpoch100ns = 0;
    session_.recordingStartupDroppedAudioPackets = 0;
    recordingStart_.begin(request_.captureEpoch100ns, request_.captureEpoch100ns);
    recordingClock_.reset();
    startupAudio_.clear();
    startupAudioSamples_ = 0;
    startupAudioBytes_ = 0;
    session_.recordingStatus = "starting";

    editTimeline_ = {};
    writeEditTimeline_ = sessionDirActive_ && !isoSel.empty();
    writeManifest(programPath);
    refreshIsoStreams(session_);

    session_.recordingArtifactPath = programPath.string();
    session_.recordingWidth = program_.width();
    session_.recordingHeight = program_.height();
    session_.recordingFps = program_.fps();
    session_.recordingContainerFormat = "mp4";
    session_.recordingVideoCodec = program_.videoCodec();
    session_.codec = program_.videoCodec();
    session_.recordingAudioCodec = "aac";
    session_.recordingMetadataValid = true;
  }

  // `targetOk` reports whether the REQUESTED folder was usable (true) or we fell
  // back to temp (false). Program still records on a fallback (priority-1), but
  // the caller makes the fallback LOUD and refuses ISO (spec §4/§7).
  std::filesystem::path resolveTargetDir(bool& targetOk) {
    targetOk = false;
    if (!request_.targetFolder.empty()) {
      std::error_code ec;
      std::filesystem::path target(request_.targetFolder);
      std::filesystem::create_directories(target, ec);
      if (!ec && std::filesystem::is_directory(target)) {
        targetOk = true;
        return target;
      }
    }
    return std::filesystem::temp_directory_path();
  }

  // Fold an ISO failure into the loud recording.warning channel (#286) without
  // clobbering an existing program-audio drop note.
  void raiseIsoWarning(const std::string& message) {
    if (session_.recordingWarning.empty() ||
        session_.recordingWarning.rfind("Media Foundation dropped program audio", 0) != 0) {
      session_.recordingWarning = message;
    }
  }

  // Rebuild the per-ISO-writer status vector the snapshot reads (spec §3/§6).
  void ensureIsoWorker(IsoWriterEntry& entry) {
    if (entry.worker) return;
    // Every track uses the exact Program capture epoch; queue time never moves it.
    if (!independentIsoWriters_) {
      if (!entry.opened) entry.clock.reset(muxEpoch_.load(std::memory_order_acquire));
      return;
    }
    entry.worker = std::make_unique<RecordingTrackWorker>([this, &entry] {
      const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      entry.comInitialized = SUCCEEDED(hr);
      if (FAILED(hr)) { entry.failed = true; entry.warning = "ISO COM initialization failed: " + hresultString(hr); }
      std::string error;
      if (!entry.failed && !entry.frameConformer.prepare(error)) {
        entry.failed = true; entry.warning = "ISO GPU initialization failed: " + error;
      }
      publishIsoTrack(entry);
    }, [&entry] {
      finalizeIsoTrack(entry);
      entry.fileFinalized.store(true, std::memory_order_release);
      entry.teardownProgress.fetch_add(1, std::memory_order_relaxed);
      // Release this track's GPU context with its staggered writer shutdown,
      // rather than releasing all eight devices in one burst after joining.
      const auto teardownBegin = std::chrono::steady_clock::now();
      entry.frameConformer = D3DIsoFrameConformer();
      entry.teardownProgress.fetch_add(1, std::memory_order_relaxed);
      const auto teardownMs = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - teardownBegin).count();
      if (teardownMs >= 250)
        ::corevideo::core::nativeLogf("[iso-writer] source=%s GPU context release took %lld ms\n",
                                      entry.sourceId.c_str(), static_cast<long long>(teardownMs));
      if (entry.comInitialized) CoUninitialize();
    // File buffering is independent of the four-frame dispatch handoff.
    // #1658: the steady queue rides through a write stall (isoQueueDepth_,
    // set at arm time), not just the set depth, with byte room to match.
    }, isoQueueDepth_, RecordingQueuePolicy::audioPacketCapacity, 96, true,
       RecordingQueuePolicy::steadyAudioSamples(isoQueueDepth_, isoRequest_->fps),
       isoSteadyByteCapacity(entry.sourceId), RecordingQueuePolicy::audioReserveSamples,
       RecordingQueuePolicy::startupBudgetBytes);
    entry.worker->useStartupPool(startupPool_, RecordingQueuePolicy::startupBudgetBytes);
    entry.worker->setLabel(entry.sourceId);
    entry.worker->setSteadyHold(std::chrono::milliseconds(RecordingQueuePolicy::steadyHoldMs));
    entry.worker->setUpstreamBacklog(startupBacklogPending_.load(std::memory_order_relaxed));
  }

  void refreshIsoStreams(OutputSession& target) const {
    target.isoStreams.clear();
    target.encoderQueueDroppedVideoFrames = target.programWriteQueue.dropped;
    target.encoderQueueDroppedAudioPackets = target.programWriteQueue.droppedAudio;
    for (const auto& owned : isoWriters_) {
      auto& iso = *owned;
      IsoStreamStatus status;
      { std::lock_guard<std::mutex> lock(iso.snapshotMutex); status = iso.snapshot; }
      if (iso.worker) {
        const auto evidence = iso.worker->evidence();
        status.writeQueue = queueEvidence(evidence);
        status.droppedVideoFrames = evidence.droppedVideo - evidence.startupDroppedVideo;
        status.droppedAudioPackets = evidence.droppedAudio - evidence.startupDroppedAudio;
        status.queuedVideoFrames = evidence.queuedVideo;
        status.queuedAudioPackets = evidence.queuedAudio;
        status.videoWorkUs = evidence.videoWorkUs;
        status.audioWorkUs = evidence.audioWorkUs;
        status.maximumWorkUs = evidence.maximumWorkUs;
        target.encoderQueueDroppedVideoFrames += status.droppedVideoFrames;
        target.encoderQueueDroppedAudioPackets += status.droppedAudioPackets;
        if (!evidence.error.empty()) status.warning = "ISO writer failure: " + evidence.error;
        // #1030: say why. A full per-file queue means THIS file's writer fell
        // behind or was blocked; it is not a claim about encoder load.
        if (evidence.droppedVideo || evidence.droppedAudio)
          status.warning = "ISO recording lost " + std::to_string(evidence.droppedVideo) +
              " video frames and " + std::to_string(evidence.droppedAudio) + " audio packets: " + iso.displayName +
              " (its file writer's queue was full; the writer was blocked or slower than real time)";
        if (evidence.abandoned)
          status.warning = "ISO writer for " + iso.displayName +
              " stopped responding and was abandoned at Stop; the file keeps the fragments written before that.";
      }
      if (!status.warning.empty()) target.recordingWarning = status.warning;
      target.isoStreams.push_back(std::move(status));
    }
  }

  // Session manifest.json (spec §5): what the support bundle + any future
  // auto-import reads. Written up-front from the planned entries.
  void writeManifest(const std::filesystem::path& programPath) {
    if (!sessionDirActive_) {
      session_.recordingManifestPath.clear();
      return;
    }
    const auto manifestPath = sessionDir_ / "manifest.json";
    std::ofstream out(manifestPath, std::ios::binary | std::ios::trunc);
    if (!out) {
      raiseIsoWarning("Could not write recording manifest to " + manifestPath.string() + ".");
      return;
    }
    const auto epochMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
    out << "{\n";
    out << "  \"sessionId\": \"" << jsonEscape(session_.recordingSessionId) << "\",\n";
    out << "  \"epochMs\": " << epochMs << ",\n";
    out << "  \"containerMode\": \"fragmented-mp4\",\n";
    out << "  \"crashSafe\": true,\n";
    out << "  \"targetFragmentDurationMs\": 1000,\n";
    // Encoder-capacity provenance: which GPU, what the probe could establish,
    // and whether the ISO set was admitted, warned or refused. Post-hoc by
    // nature — the operator-facing copy of this rides recording.warning at arm —
    // but it is what makes an unwitnessed run diagnosable.
    out << "  \"encoderCapacity\": \"" << jsonEscape(isoCapacitySummary_) << "\",\n";
    out << "  \"isoAdmission\": \""
        << jsonEscape(isoAdmissionCode_.empty() ? std::string("admitted") : isoAdmissionCode_)
        << "\",\n";
    out << "  \"entries\": [\n";
    out << "    { \"sourceId\": \"program\", \"name\": \"Program\", \"path\": \""
        << jsonEscape(programPath.filename().string())
        << "\", \"kind\": \"program\", \"hasAudio\": true }";
    // ISO-2: a Zoom ISO is a self-contained A+V MP4 (its own video + raw-stem
    // audio). ISO-3: a pure-video capture source (a camera with no paired audio)
    // is VIDEO-ONLY, so hasAudio reflects the per-source pairing decision, not a
    // blanket true (spec §5).
    for (const auto& owned : isoWriters_) {
      const auto& iso = *owned;
      out << ",\n    { \"sourceId\": \"" << jsonEscape(iso.sourceId) << "\", \"name\": \""
          << jsonEscape(iso.displayName) << "\", \"path\": \""
          << jsonEscape(iso.path.filename().string()) << "\", \"kind\": \"iso\", \"hasAudio\": "
          << (iso.hasAudio ? "true" : "false") << ", \"plannedEncoderPath\": \""
          << isoEncoderPathId(iso.encoderPath) << "\", \"fallbackReason\": \""
          << jsonEscape(iso.encoderReason) << "\" }";
      // #935: the manifest is written at arm, before any ISO writer has begun, so
      // it can only carry the PLANNED placement. The measured path lives in the
      // snapshot (recording.streams[].encoderPath); never copy a request here.
    }
    out << "\n  ]\n}\n";
    out.close();
    session_.recordingManifestPath = manifestPath.string();
  }

  void updateBytesWritten() {
    session_.recordingProgramBytesWritten = program_.bytesWritten();
    session_.recordingBytesWritten = session_.recordingProgramBytesWritten;
  }

  // Absolute 100ns ticks on the process steady clock. IsoSourceAudio carries
  // this same clock domain from the realtime submit boundary, so asynchronous
  // writer latency never leaks into the recorded ISO timeline.
  [[nodiscard]] LONGLONG now100ns() const {
    return std::chrono::duration_cast<std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }


  // #1658: an ISO's steady byte room: its share of the ISO budget, and never
  // less than its admitted steady depth needs.
  size_t isoSteadyByteCapacity(const std::string& source) const {
    const uint64_t pixels = static_cast<uint64_t>(activeRequest_.width) * activeRequest_.height;
    const uint64_t frameBytes = pixels * (source.rfind("zoom:", 0) == 0 ? 3 : 8) / 2;
    const uint64_t audioBytes = RecordingQueuePolicy::audioReserveSamples * 2 * sizeof(float);
    const uint64_t needed = frameBytes * static_cast<uint64_t>(isoQueueDepth_) + audioBytes;
    const uint64_t shared = recordingQueueByteCapacity(source, isoQueueBudgetBytes_);
    return static_cast<size_t>((std::max)(shared, needed));
  }

  size_t recordingQueueByteCapacity(const std::string& source,
                                    uint64_t budgetBytes = RecordingQueuePolicy::budgetBytes) const {
    const uint64_t pixels = static_cast<uint64_t>(activeRequest_.width) * activeRequest_.height;
    const auto bytesFor = [&](const std::string& id) {
      const bool nv12 = id == "program" ? activeRequest_.programNv12 : id.rfind("zoom:", 0) == 0;
      return pixels * (nv12 ? 3 : 8) / 2 + (id == "program" ? 320 * 180 * 4 : 0);
    };
    uint64_t totalFrameBytes = bytesFor("program");
    for (const auto& iso : isoWriters_) totalFrameBytes += bytesFor(iso->sourceId);
    constexpr uint64_t audioBytes = RecordingQueuePolicy::audioReserveSamples * 2 * sizeof(float);
    const auto frameBytes = bytesFor(source);
    const auto videoBudget = budgetBytes - (isoWriters_.size() + 1) * audioBytes * 2;
    const auto share = videoBudget * frameBytes / totalFrameBytes;
    const auto handoffAndInFlight = frameBytes * (source == "program" ? 7 : 5);
    return static_cast<size_t>((share > handoffAndInFlight ? share - handoffAndInFlight : 0) + audioBytes);
  }

  void finalizeProgram() {
    startupAudio_.clear();
    startupAudioSamples_ = 0;
    startupAudioBytes_ = 0;
    std::string programReconcileError;
    if (!program_.reconcileTail(programReconcileError, true) && session_.recordingWarning.empty()) {
      session_.recordingWarning =
          "Program recording could not align its A/V tail: " + programReconcileError + ".";
      session_.recordingStatus = "warning";
    }
    std::string programFinalizeError;
    const bool programFinalized = program_.finalize(&programFinalizeError);
    session_.recordingVideoPrerollFrameCount = program_.videoPrerollFrameCount();
    session_.recordingVideoTailFrameCount = program_.videoTailFrameCount(); session_.recordingVideoHeldFrameCount = program_.videoHoldFrameCount() + programBufferHeldFrames_;
    session_.recordingMuxVideoFrameCount = program_.videoFrameCount();
    session_.recordingAudioTypeRetries = program_.audioTypeRetries();
    session_.recordingAudioEncoderRestarts = program_.audioEncoderRestarts();
    session_.recordingAudioPrerollSampleCount = program_.audioPrerollSampleCount();
    session_.recordingAudioTailSampleCount = program_.audioTailSampleCount();
    if (!programFinalized) {
      writeEditTimeline_ = false;
      session_.recordingError = "Program recording did not finalize: " + programFinalizeError + ".";
      if (session_.recordingWarning.empty()) session_.recordingWarning = session_.recordingError;
      session_.recordingStatus = "warning";
    }
    updateBytesWritten();
    {
      std::lock_guard<std::mutex> lock(epochMutex_);
      epochClosing_ = true;
    }
    epochCv_.notify_all();
  }

  void publishProgramSnapshot() {
    auto snapshot = session_;
    snapshot.recordingProgramMissingFrames = programContinuity_.missingFrames();
    snapshot.recordingProgramContinuityObserved = programContinuity_.observed();
    std::lock_guard<std::mutex> lock(programSnapshotMutex_);
    programSnapshot_ = std::move(snapshot);
  }

  static RecordingWriteQueueEvidence queueEvidence(const RecordingTrackWorker::Evidence& e) {
    RecordingWriteQueueEvidence q{true, e.videoCapacity, e.queueHighWater, e.queuedVideo, e.acceptedVideo, e.completedVideo,
            e.droppedVideo - e.startupDroppedVideo, e.startupDroppedVideo,
            e.droppedAudio - e.startupDroppedAudio, e.startupDroppedAudio,
            e.queuedAudioSamples, e.highWaterBytes, e.oldestQueuedAgeMs, e.lastOverflowReason};
    q.audioSampleCapacity = e.audioSampleCapacity;
    q.steadyHoldMs = e.steadyHoldMs;
    return q;
  }

  // Destroy abandoned ISO entries whose thread has since exited (late finalize
  // ran). Entries still running stay parked here, never destroyed under it.
  void reapAbandonedWriters() {
    for (auto it = abandonedIsoWriters_.begin(); it != abandonedIsoWriters_.end();) {
      if ((*it)->worker && !(*it)->worker->exited()) { ++it; continue; }
      ::corevideo::core::nativeLogf("[iso-writer] abandoned writer source=%s exited late; released\n",
          (*it)->sourceId.c_str());
      it = abandonedIsoWriters_.erase(it);
    }
  }

  // QA seam (#1636): COREVIDEO_QA_RECORDING_AUDIO_REFUSE_SOURCE names one ISO
  // source; COREVIDEO_QA_RECORDING_AUDIO_REFUSE_COUNT (1..1000000) of its audio
  // writes are refused with MF_E_INVALIDTYPE. Off unless both are valid.
  // COREVIDEO_QA_RECORDING_AUDIO_REFUSE_AFTER (0..100000, default 0): the
  // number of audio packets accepted before the refusals begin.
  static int qaAudioRefusalsAfter() {
    const char* raw = std::getenv("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_AFTER");
    if (!raw || !*raw) return 0;
    try {
      size_t used = 0;
      const int value = std::stoi(raw, &used);
      return raw[used] || value < 0 || value > 100000 ? 0 : value;
    } catch (...) { return 0; }
  }
  static int qaAudioRefusalsFor(const std::string& sourceId) {
    const char* source = std::getenv("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_SOURCE");
    const char* count = std::getenv("COREVIDEO_QA_RECORDING_AUDIO_REFUSE_COUNT");
    if (!source || !count || sourceId != source) return 0;
    try {
      size_t used = 0;
      const int value = std::stoi(count, &used);
      return count[used] || value < 1 || value > 1000000 ? 0 : value;
    } catch (...) { return 0; }
  }

  // #1636: why the close gave up on a writer.
  enum class CloseVerdict {
    NoProgress,    // nothing moved for trackJoinBound_: wedged (#1030)
    Ceiling,       // still working when the whole close passed trackFinalizeCeiling_
    TeardownOnly,  // its file is finalized; only the thread's own teardown is still running
  };

  // #1636: wait until every closed track worker has exited. Progress is the
  // worker's completed queue items, its writer's accepted samples, encoder-drain
  // moves and finalize phases, and the file's length on disk (which grows while
  // a blocking Finalize writes its last fragments; sampled off this thread). Returns the workers the
  // caller must give up on, with the reason. Every other worker has exited.
  std::map<const RecordingTrackWorker*, CloseVerdict> waitForTrackWorkers(std::chrono::steady_clock::time_point begin) {
    struct Track {
      const RecordingTrackWorker* worker;
      std::string name;
      std::function<uint64_t()> progress;
      std::filesystem::path file;
      const std::atomic<bool>* fileFinalized;
      uint64_t last;
      size_t fileSlot;
      uint64_t lastFileSize;
      std::chrono::steady_clock::time_point lastMove;
    };
    const auto itemsDone = [](const RecordingTrackWorker& worker) {
      const auto e = worker.evidence();
      return e.completedVideo + e.completedAudio;
    };
    std::vector<Track> tracks;
    if (programWorker_) {
      const auto* worker = programWorker_.get();
      auto progress = [this, worker, itemsDone] { return itemsDone(*worker) + program_.progress(); };
      tracks.push_back({worker, "Program", progress, programPath_, &programFileFinalized_, progress(), 0, 0, begin});
    }
    for (const auto& iso : isoWriters_) {
      if (!iso->worker) continue;
      const auto* worker = iso->worker.get();
      const auto* entry = iso.get();
      auto progress = [worker, entry, itemsDone] {
        return itemsDone(*worker) + entry->writer.progress() + entry->teardownProgress.load(std::memory_order_relaxed);
      };
      tracks.push_back({worker, iso->displayName, progress, iso->path, &iso->fileFinalized, progress(), 0, 0, begin});
    }
    std::map<const RecordingTrackWorker*, CloseVerdict> verdicts;
    const auto ceiling = begin + trackFinalizeCeiling_;
    auto nextReport = begin + trackJoinBound_;
    // The file lengths are read on a detached sampler thread that publishes
    // atomics: opening a file on a dead USB or network target can block, and
    // the file-control lane must never block on it (#1030). A blocked sample
    // only goes stale; the sampler is abandoned with the close.
    struct FileSizes {
      std::vector<std::filesystem::path> files;
      std::unique_ptr<std::atomic<uint64_t>[]> sizes;
      std::atomic<bool> stop{false};
    };
    auto fileSizes = std::make_shared<FileSizes>();
    for (auto& track : tracks) {
      track.fileSlot = fileSizes->files.size();
      fileSizes->files.push_back(track.file);
    }
    fileSizes->sizes = std::make_unique<std::atomic<uint64_t>[]>(fileSizes->files.size());
    for (size_t i = 0; i < fileSizes->files.size(); ++i) fileSizes->sizes[i].store(0, std::memory_order_relaxed);
    try {
      std::thread([fileSizes] {
        while (!fileSizes->stop.load(std::memory_order_acquire)) {
          for (size_t i = 0; i < fileSizes->files.size() && !fileSizes->stop.load(std::memory_order_acquire); ++i)
            fileSizes->sizes[i].store(currentFileSize(fileSizes->files[i]), std::memory_order_release);
          std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
      }).detach();
    } catch (...) {
      // No thread: the close judges progress without file lengths.
    }
    struct StopSampler {
      FileSizes& sizes;
      ~StopSampler() { sizes.stop.store(true, std::memory_order_release); }
    } stopSampler{*fileSizes};
    while (!tracks.empty()) {
      const auto now = std::chrono::steady_clock::now();
      for (auto it = tracks.begin(); it != tracks.end();) {
        if (it->worker->exited()) { it = tracks.erase(it); continue; }
        const auto value = it->progress();
        bool moved = value != it->last;
        it->last = value;
        const auto size = fileSizes->sizes[it->fileSlot].load(std::memory_order_acquire);
        moved = moved || size != it->lastFileSize;
        it->lastFileSize = size;
        if (moved) {
          it->lastMove = now;
          closeProgress_.fetch_add(1, std::memory_order_relaxed);
        }
        if (now - it->lastMove >= trackJoinBound_ || now >= ceiling) {
          const bool fileDone = it->fileFinalized->load(std::memory_order_acquire);
          const auto verdict = fileDone ? CloseVerdict::TeardownOnly
                             : now >= ceiling ? CloseVerdict::Ceiling : CloseVerdict::NoProgress;
          ::corevideo::core::nativeLogf("[recording] close: %s writer %s at %lldms after Stop\n", it->name.c_str(),
              verdict == CloseVerdict::TeardownOnly ? "finalized its file; its thread had not exited"
              : verdict == CloseVerdict::Ceiling ? "still working at the finalize ceiling"
                                                 : "made no progress within the bound",
              static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - begin).count()));
          verdicts[it->worker] = verdict;
          it = tracks.erase(it);
          continue;
        }
        ++it;
      }
      if (tracks.empty()) break;
      if (now >= nextReport) {
        // Loud while it lasts: a close this long means the box is starved.
        std::string names;
        for (const auto& track : tracks) names += (names.empty() ? "" : ", ") + track.name;
        ::corevideo::core::nativeLogf("[recording] close still finalizing %zu writer(s) at %lldms after Stop, all "
            "progressing: %s\n", tracks.size(),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - begin).count()),
            names.c_str());
        nextReport = now + std::chrono::seconds(2);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return verdicts;
  }

  // The file's current length, read from the file object (any thread). An
  // attribute-only handle needs no sharing from the writer. 0 when unknown.
  static uint64_t currentFileSize(const std::filesystem::path& path) {
    if (path.empty()) return 0;
    HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER size{};
    const bool ok = GetFileSizeEx(handle, &size) != FALSE;
    CloseHandle(handle);
    return ok ? static_cast<uint64_t>(size.QuadPart) : 0;
  }

  void closeWriters() {
    {
      // #1656: a Program item waiting for ISO readiness must not hold Stop.
      std::lock_guard<std::mutex> lock(epochMutex_);
      closingWriters_.store(true, std::memory_order_release);
    }
    epochCv_.notify_all();
    reapAbandonedWriters();
    if (programAbandoned_) {
      // Program's state still belongs to its abandoned thread, and the ISO
      // writers of that take were closed when it was abandoned. Nothing here
      // may touch session_ or program_.
      return;
    }
    if (!programWorker_) {
      std::lock_guard<std::mutex> lock(epochMutex_);
      epochClosing_ = true;
    }
    if (!programWorker_) epochCv_.notify_all();
    // The outer Stop barrier has already stopped input dispatch. Tracks keep
    // draining independently while we spread hardware encoder/device teardown
    // across time: concurrent Finalize calls coincided with live Program misses.
    // Only the file-control worker waits; Program delivery never waits here.
    // Close every ISO before finalizing Program or joining: a hung writer must
    // not prevent the other files from finalizing.
    for (auto& iso : isoWriters_) if (iso->worker) {
      iso->worker->close();
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    // #1030: the file-control lane serves every later Start/Stop. It must never
    // wait on one writer without a bound: RecordingTrackWorker::join() was an
    // unconditional thread join, so an ISO writer blocked in Media Foundation
    // (ThrottleStream after its participant left) froze recording for the rest
    // of the show and kept the core from exiting. One shared deadline covers
    // every join; a worker still running at the deadline is abandoned, logged
    // loudly, and parked (never destroyed under its thread).
    //
    // #1636: the bound is on a writer that makes NO progress (the #1030
    // wedge), not on a slow one. Under CPU starvation, or with ISOs on the
    // software encoder after a hardware session shortage, a healthy writer can
    // need far more than 4 s to encode its queued frames and close its file.
    // Abandoning it then left Program and ISO files to finish late, or never
    // in a process that exits. So every writer is waited for while it moves;
    // it is abandoned only after trackJoinBound_ with no progress, or when the
    // whole close passes trackFinalizeCeiling_.
    const auto joinBegin = std::chrono::steady_clock::now();
    const auto sinceJoinBegin = [&] {
      return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - joinBegin).count());
    };
    if (programWorker_) programWorker_->close();
    const auto verdicts = waitForTrackWorkers(joinBegin);
    const auto joinBoundFor = [&](const RecordingTrackWorker* worker) {
      // A worker given up on gets one last look; every other one has exited.
      return verdicts.count(worker) ? std::chrono::milliseconds(0) : trackJoinBound_;
    };
    const auto verdictFor = [&](const RecordingTrackWorker* worker) {
      const auto found = verdicts.find(worker);
      return found == verdicts.end() ? CloseVerdict::NoProgress : found->second;
    };
    if (programWorker_) {
      if (programWorker_->joinFor(joinBoundFor(programWorker_.get()))) {
        ::corevideo::core::nativeLogf("[recording] close program joined at %lldms (bound %lldms)\n",
            sinceJoinBegin(), static_cast<long long>(trackJoinBound_.count()));
        session_ = session();
        programWorker_.reset();
      } else {
        abandonProgramWorker(verdictFor(programWorker_.get()));
      }
    } else finalizeProgram();
    // Each ISO writer finalizes INDEPENDENTLY (its own moov) so a source that
    // dropped mid-show still leaves a playable file, no 0-byte tails (spec §4).
    OutputSession abandonedReport;
    if (programAbandoned_) abandonedReport = session();
    OutputSession& report = programAbandoned_ ? abandonedReport : session_;
    for (auto& iso : isoWriters_) {
      if (iso->worker) {
        if (!iso->worker->joinFor(joinBoundFor(iso->worker.get()))) {
          const auto verdict = verdictFor(iso->worker.get());
          iso->abandoned.store(true, std::memory_order_release);
          if (verdict == CloseVerdict::TeardownOnly) {
            // #1636: the file is complete and published; only the thread's own
            // teardown (GPU context, COM) has not returned. Park the entry so
            // it is never destroyed under that thread, and report nothing lost.
            iso->teardownParked = true;
            ::corevideo::core::nativeLogf("[iso-writer] source=%s name=%s: file finalized; its writer thread was still "
                "tearing down at %lldms after Stop; parked until it exits\n",
                iso->sourceId.c_str(), iso->displayName.c_str(), sinceJoinBegin());
            continue;
          }
          iso->worker->abandon();
          const auto e = iso->worker->evidence();
          const bool ceiling = verdict == CloseVerdict::Ceiling;
          ::corevideo::core::nativeLogf("[iso-writer] ABANDONED source=%s name=%s: %s at %lldms after Stop "
              "(discarded %llu queued items; video items completed=%llu; dropped_video=%llu dropped_audio=%llu). "
              "The recording lane continues; the file keeps "
              "its completed fragments and finalizes late if the write ever returns (#1030)\n",
              iso->sourceId.c_str(), iso->displayName.c_str(),
              ceiling ? "still working when the close passed its finalize ceiling" : "no progress within the bound",
              sinceJoinBegin(), static_cast<unsigned long long>(e.abandonedItems),
              static_cast<unsigned long long>(e.completedVideo),
              static_cast<unsigned long long>(e.droppedVideo), static_cast<unsigned long long>(e.droppedAudio));
          const std::string warning = ceiling
              ? "ISO writer for " + iso->displayName + " was still working when the " +
                    std::to_string(trackFinalizeCeiling_.count() / 1000) + " s close limit passed; its " +
                    std::to_string(e.abandonedItems) +
                    " queued items were discarded and the file keeps the fragments written before that."
              : "ISO writer for " + iso->displayName +
                    " stopped responding and was abandoned at Stop; the file keeps the fragments written before that.";
          // Name EVERY abandoned file, including beside an abandoned Program.
          if (report.recordingError.empty()) report.recordingError = warning;
          else if (report.recordingError.find(warning) == std::string::npos)
            report.recordingError += " " + warning;
          continue;
        }
        ::corevideo::core::nativeLogf("[recording] close iso %s joined at %lldms (bound %lldms)\n",
            iso->sourceId.c_str(), sinceJoinBegin(), static_cast<long long>(trackJoinBound_.count()));
        const auto e = iso->worker->evidence();
        ::corevideo::core::nativeLogf("[iso-writer] source=%s planned_path=%s measured_path=%s accepted=%llu written=%lld dropped_video=%llu startup_dropped_video=%llu dropped_audio=%llu video_work_us=%llu audio_work_us=%llu max_work_us=%llu video_depth=%zu queue_high_water=%zu high_water_bytes=%zu byte_capacity=%zu last_overflow=%s\n",
            iso->sourceId.c_str(), isoEncoderPathId(iso->encoderPath),
            iso->opened && !iso->writer.encoderPath().empty() ? iso->writer.encoderPath().c_str() : "-",
            static_cast<unsigned long long>(e.acceptedVideo), static_cast<long long>(iso->videoFrameCount),
            static_cast<unsigned long long>(e.droppedVideo), static_cast<unsigned long long>(e.startupDroppedVideo),
            static_cast<unsigned long long>(e.droppedAudio),
            static_cast<unsigned long long>(e.videoWorkUs), static_cast<unsigned long long>(e.audioWorkUs),
            static_cast<unsigned long long>(e.maximumWorkUs), e.videoCapacity, e.queueHighWater, e.highWaterBytes,
            isoSteadyByteCapacity(iso->sourceId), e.lastOverflowReason);
      } else finalizeIsoTrack(*iso);
      if (iso->failed && report.recordingError.empty()) report.recordingError = iso->warning;
      if (iso->audioLost && !iso->failed) {
        const std::string lost = "ISO " + iso->displayName + " lost audio: " + iso->warning;
        if (report.recordingError.find(lost) == std::string::npos)
          report.recordingError += (report.recordingError.empty() ? "" : " ") + lost;
      }
    }
    if (!programAbandoned_ && writeEditTimeline_) {
      writeEditTimeline_ = false;
      const char* editFile = "Program cuts.fcpxml";
      try {
        std::map<std::string, RecordingEditAsset> assets;
        for (const auto& iso : isoWriters_) {
          if ((iso->abandoned.load() && !iso->teardownParked) || iso->failed || !iso->videoFrameCount) continue;
          assets.emplace(iso->sourceId, RecordingEditAsset{iso->path, iso->displayName,
              iso->openedWidth, iso->openedHeight, iso->hasAudio ? iso->writer.audioChannels() : 0,
              iso->firstPicturePts, iso->writer.videoEnd()});
        }
        const bool saved = editTimeline_.write({program_.path(), "Program", program_.width(), program_.height(),
            program_.audioSampleCount() ? program_.audioChannels() : 0, 0, program_.videoEnd()}, assets, program_.fps());
        if (saved && !assets.empty()) {
          editFile = "Program multicam.fcpxml";
          writeRecordingMulticam(program_.path().parent_path());
        }
      } catch (const std::exception& e) {
        if (!report.recordingWarning.empty()) report.recordingWarning += " ";
        report.recordingWarning += std::string("Could not save ") + editFile + ": " + e.what();
        ::corevideo::core::nativeLogf("[recording] %s\n", report.recordingWarning.c_str());
      }
    }
    // Refresh the on-disk sizes into the ISO status before clearing.
    refreshIsoStreams(report);
    if (programAbandoned_) {
      // Publish the final ISO statuses beside the abandoned Program's last
      // snapshot; session_ still belongs to the abandoned Program thread.
      std::lock_guard<std::mutex> lock(programSnapshotMutex_);
      programSnapshot_.isoStreams = report.isoStreams;
      programSnapshot_.recordingError = report.recordingError;
      programSnapshot_.recordingWarning = report.recordingError;
      abandonedIsoNote_.clear();
      for (const auto& iso : isoWriters_)
        if (iso->abandoned.load(std::memory_order_acquire) && !iso->teardownParked)
          abandonedIsoNote_ += (abandonedIsoNote_.empty() ? "" : " ") + std::string("ISO writer for ") +
              iso->displayName + " stopped responding and was abandoned at Stop; the file keeps the fragments written before that.";
    } else if (session_.recordingWarning.empty()) {
      // Surface the finalized on-disk size of the program file.
      updateBytesWritten();
    }
    // Abandoned entries are parked, never destroyed under their thread.
    for (auto& iso : isoWriters_)
      if (iso->abandoned.load(std::memory_order_acquire)) abandonedIsoWriters_.push_back(std::move(iso));
    isoWriters_.clear();
    isoIndexBySource_.clear();
  }

  // #1030: Program's worker missed the bounded join. Its thread still owns
  // program_ and session_, so from here the sink only reads the published
  // snapshot, refuses new takes until that thread exits, and is leaked rather
  // than destroyed while it runs (mustOutliveTeardown).
  void abandonProgramWorker(CloseVerdict verdict) {
    programAbandoned_ = true;
    {
      // ISO work waiting for the shared epoch must not wait on Program forever.
      std::lock_guard<std::mutex> lock(epochMutex_);
      epochClosing_ = true;
    }
    epochCv_.notify_all();
    programWorker_->abandon();
    const auto e = programWorker_->evidence();
    ::corevideo::core::nativeLogf("[recording] ABANDONED Program writer: %s "
        "(discarded %llu queued items). The recording lane continues; new takes are refused until it exits (#1030)\n",
        verdict == CloseVerdict::TeardownOnly ? "Program.mp4 is finalized but its writer thread had not exited"
        : verdict == CloseVerdict::Ceiling ? "still working when the close passed its finalize ceiling"
                                           : "no progress within the bound",
        static_cast<unsigned long long>(e.abandonedItems));
    std::lock_guard<std::mutex> lock(programSnapshotMutex_);
    programSnapshot_.recordingError =
        verdict == CloseVerdict::TeardownOnly
            ? "Program.mp4 is finalized, but its writer thread had not exited at Stop. New takes wait for it."
        : verdict == CloseVerdict::Ceiling
            ? "The Program recording writer was still working when the " +
                  std::to_string(trackFinalizeCeiling_.count() / 1000) + " s close limit passed; its " +
                  std::to_string(e.abandonedItems) +
                  " queued items were discarded and Program.mp4 keeps the fragments written before that. "
                  "Restart the media core to record again."
            : "The Program recording writer stopped responding and was abandoned at Stop; "
              "Program.mp4 keeps the fragments written before that. Restart the media core to record again.";
    programSnapshot_.recordingWarning = programSnapshot_.recordingError;
    programSnapshot_.recordingStatus = "warning";
  }

  void setRecordingFailure(const std::string& message, const std::string& detail) {
    session_.recordingWarning = message + ": " + detail + ".";
    session_.recordingError = session_.recordingWarning;
    session_.recordingStatus = "warning";
    (void)program_.finalize();
    // ISO ownership stays with the dispatcher; Stop closes all file gates.

  }

  // One ISO source's writer + its pre-assigned on-disk path (assigned at
  // recording start; the writer opens LAZILY at the source's first frame, sized
  // to that frame — no scaling, no 0-byte files for sources that never deliver).

  // session_, writer and mux clock belong to Program's worker while active.
  // Dispatcher reads only the immutable snapshot, never the MF writer state.
  std::string compositionSources_;
  RecordingCutTimeline editTimeline_;
  bool writeEditTimeline_ = false;
  OutputSession session_;
  mutable std::mutex programSnapshotMutex_;
  OutputSession programSnapshot_;
  std::atomic<size_t> committedIsoTracks_{0};
  std::atomic<size_t> preparedIsoTracks_{0};
  // #1649: see setStartupBacklogPending. Reset by start(); new workers inherit it.
  std::atomic<bool> startupBacklogPending_{false};
  // #1656: set when the take's writers start closing; wakes waitForIsoPreparation.
  std::atomic<bool> closingWriters_{false};
  // #1656: ISO preparations queued or running (a closing take waits for them).
  std::atomic<int> pendingIsoPreparations_{0};
  // #1656: the take's shared startup byte pool (RecordingQueuePolicy::startupBudgetBytes).
  std::shared_ptr<std::atomic<uint64_t>> startupPool_ = std::make_shared<std::atomic<uint64_t>>(0);
  std::atomic<int64_t> latestIsoReadyAt_{0};
  size_t requiredIsoTracks_ = 0; // dispatcher-owned, constant through one take
  int isoQueueDepth_ = 10;                // #1658: steady ISO video FIFO depth, set at arm time
  uint64_t isoQueueBudgetBytes_ = RecordingQueuePolicy::budgetBytes;  // #1658
  std::unique_ptr<RecordingTrackWorker> programWorker_;
  bool programWorkerComInitialized_ = false;
  // #1030 bounded teardown. File-control lane only.
  std::chrono::milliseconds trackJoinBound_ = recordingTrackJoinBound();  // with no progress (#1636)
  std::chrono::milliseconds trackFinalizeCeiling_ = recordingFinalizeCeiling();
  // #1636: advances whenever the close sees any writer make progress; read by
  // AsyncEncoderSink (any thread) so a slow close is not reported as a timeout.
  std::atomic<uint64_t> closeProgress_{0};
  std::filesystem::path programPath_;           // this take's Program file (file-control lane)
  std::atomic<bool> programFileFinalized_{false};
  bool programAbandoned_ = false;
  uint64_t recordingToken_ = 0;  // #1636: this take's EncoderCapacityCache recording hold (0 = none)
  std::vector<std::unique_ptr<IsoWriterEntry>> abandonedIsoWriters_;
  // ISO abandonments that happened beside an abandoned Program; read by its
  // late finalize. Guarded by programSnapshotMutex_.
  std::string abandonedIsoNote_;
  bool dispatchActive_ = false;
  std::atomic<int64_t> muxEpoch_{0};
  std::mutex epochMutex_;
  std::condition_variable epochCv_;
  bool epochClosing_ = false;
  RecordingSessionRequest activeRequest_;
  RecordingSessionRequest request_;
  Mp4Writer program_;
  RecordingWriteStallQa programWriteStallQa_;
  RecordingProgramContinuity programContinuity_;
  // #1674: Program-buffer held repeats written as a repeated picture (counted in
  // recordingVideoHeldFrameCount with the writer's own #1030 holds).
  int64_t programBufferHeldFrames_ = 0;
  // A held repeat carries the frame number it repeats; the PTS clock's
  // already-muxed check must still take it, so it is keyed by its delivery.
  static int64_t programFrameKey(const ProgramFrame& frame) {
    return frame.programBufferHeld && frame.deliverySequence > 0 ? -frame.deliverySequence : frame.frameNumber;
  }
  RecordingAudioContinuity programAudioContinuity_;
  std::vector<std::unique_ptr<IsoWriterEntry>> isoWriters_;
  bool independentIsoWriters_ = false;
  std::shared_ptr<const RecordingSessionRequest> isoRequest_;
  std::map<std::string, size_t> isoIndexBySource_;
  std::filesystem::path sessionDir_;
  bool sessionDirActive_ = false;
  // Program chooses the capture epoch. Each ISO owns a clock anchored to that
  // same epoch, so encoding latency cannot move its A/V timeline.
  bool selectProgramEpoch(int64_t scheduled) {
    {
      std::lock_guard<std::mutex> epochLock(epochMutex_);
      if (independentIsoWriters_ && !recordingStart_.epoch()) {
        if (preparedIsoTracks_.load(std::memory_order_acquire) != requiredIsoTracks_) return false;
        session_.recordingWriterReadyAt100ns = (std::max)(session_.recordingWriterReadyAt100ns,
            latestIsoReadyAt_.load(std::memory_order_acquire));
        // #1649/#1656: same boundary as the open: the Record request.
        recordingStart_.begin(session_.recordingRequestedAt100ns, session_.recordingRequestedAt100ns);
      }
      if (!recordingStart_.select(scheduled)) return false;
      if (session_.recordingMuxEpoch100ns == 0) {
        session_.recordingMuxEpoch100ns = *recordingStart_.epoch();
        recordingClock_.reset(session_.recordingMuxEpoch100ns);
        muxEpoch_.store(session_.recordingMuxEpoch100ns, std::memory_order_release);
      }
    }
    epochCv_.notify_all();
    return true;
  }
  void flushStartupAudio() {
    if (startupAudio_.empty()) return;
    auto pending = std::move(startupAudio_);
    startupAudio_.clear();
    startupAudioSamples_ = 0;
    startupAudioBytes_ = 0;
    for (const auto& packet : pending)
      writeProgramAudio(packet.pcm.data(), packet.frames, packet.channels, packet.rate, packet.timestamp, packet.samplePosition);
  }
  struct StartupAudioPacket {
    std::vector<float> pcm;
    int frames, channels, rate;
    int64_t timestamp;
    std::optional<uint64_t> samplePosition;
  };
  std::deque<StartupAudioPacket> startupAudio_;
  int64_t startupAudioSamples_ = 0;  // samples in startupAudio_
  size_t startupAudioBytes_ = 0;      // bytes in startupAudio_
  RecordingStartBoundary recordingStart_;
  RecordingPtsClock recordingClock_;
  bool comInitialized_ = false;
  // Has this session ever muxed a FULL-RESOLUTION program frame? Once it has,
  // never fall back to the 320x180 preview (see submit): a mid-file geometry
  // change is the corner-tile defect all over again. Mirrors the RTMP sender's
  // fullResLocked_, which exists for the same asynchronous-tap reason.
  bool fullResLocked_ = false;
  // Was the program writer opened with an NV12 media type this session? Decided
  // at open from RecordingSessionRequest::programNv12 and fixed for the session —
  // the writer's media type cannot change once BeginWriting has been called.
  bool programWritesNv12_ = false;
  // One-shot: the full-res tap was present but the recording size did not match it,
  // so this file is the low-resolution preview. Warned once per session.
  bool nv12MismatchWarned_ = false;
  bool sizedNv12MismatchWarned_ = false;  // #1521: the Program-size tap had another size, once per session
  // A3: plugin content latency (atomic — the audio worker sets it, the writer
  // thread reads it; the PTS clock latches per session).
  std::atomic<int> audioContentLatencySamples_{0};
  // Trial output watermark for the ISO feeds (nullptr: licensed or cleared).
  IsoWatermarkSlot isoWatermark_;
  // What the encoder-capacity probe said when this session armed, and the
  // admission verdict it produced. Both go into the session manifest so a
  // support bundle from a machine nobody watched explains its own ISO
  // placement — including "the probe never ran".
  std::string isoCapacitySummary_;
  std::string isoAdmissionCode_;
  EncoderCapacityCache::ArmWait isoArmWait_{};  // #1042: set by start(), consumed by the placement
};

}  // namespace

std::unique_ptr<IEncoderSink> createMediaFoundationEncoderSink() {
  // REQUIRES DEV MACHINE: Media Foundation is the Windows hardware encoder
  // gateway. Concrete NVENC/QuickSync/AMF selection belongs behind this facade.
  if (FAILED(MFStartup(MF_VERSION))) {
    return nullptr;
  }
  return std::make_unique<MediaFoundationEncoderSink>();
}

}  // namespace corevideo::modules

#else

namespace corevideo::modules {

std::unique_ptr<IEncoderSink> createMediaFoundationEncoderSink() {
  return nullptr;
}

}  // namespace corevideo::modules

#endif
