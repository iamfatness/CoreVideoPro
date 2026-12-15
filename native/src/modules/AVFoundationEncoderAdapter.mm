#include "core/BoundedAsyncLog.h"
// AVFoundation/VideoToolbox recording encoder — the macOS twin of
// MediaFoundationEncoderAdapter (increment 1: program A+V only; ISO writers,
// the session subfolder scheme and manifest.json ride increment 2 — see
// docs/mac-port-phase3-avf-encoder.md).
//
// Structure mirrors the MF adapter deliberately: an Mp4Writer-shaped class
// (AvfMp4Writer) plus the sink. AVAssetWriter cannot add inputs after
// startWriting and cannot restart after finishWriting, so open() REBUILDS the
// writer object outright — the structural analogue of the MF writer's
// "open() resets ALL per-session state" (#286): a reused writer across the
// live flow's double start() keeps its audio track because the second open()
// starts from nothing.
//
// Program pixels: a BUFFERED frame (macOS Program buffer, Stage 2 Task 8) brings
// its own picture, ProgramFrame::recordingPixelBuffer, appended without a copy at
// its scheduled deadline; one without it is a counted noPicture loss. An
// unbuffered frame reads ProgramFrame::programFullBgra only (the Metal compositor
// fills it during recording via wantsFullProgramReadbackForRecording); a tick
// without it is skipped and counted (the first after start() excepted) — never
// the 320x180 preview, which the O2 scaler would upscale into the file (the MF
// path's old thumbnail-into-1080p defect). A writer not ready for more video is
// waited for up to kWriterReadyWaitMs, then the frame is dropped and counted.

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_AVF_ENCODER

#import <Accelerate/Accelerate.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <sys/sysctl.h>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

#include "modules/AvfEncoderTestProbe.h"
#include "modules/Interfaces.h"
#include "modules/IsoFrameConform.h"
#include "modules/RecordingArtifactNaming.h"
#include "modules/RecordingPtsClock.h"
#include "modules/RecordingTrackWorker.h"

namespace corevideo::modules {
namespace {

using recording::i420ToNv12;
using recording::jsonEscape;
using recording::sanitizeForFilename;
using recording::sessionTimestampFolder;
using recording::toStereo;

constexpr int64_t kHundredNsPerSecond = 10'000'000;

CMTime ptsToTime(int64_t pts100ns) {
  return CMTimeMake(pts100ns, static_cast<int32_t>(kHundredNsPerSecond));
}

enum class VideoInput { Bgra, Nv12 };

// Stage 2 Task 8 (decision D8): a video input that is not ready for more data is
// waited for on the writer thread, up to this long in 1 ms steps; then the frame
// is dropped and COUNTED (it used to be dropped silently, reported as success).
constexpr int kWriterReadyWaitMs = 8;

// What one video append did. NotReady and Failed both lose the frame; they are
// counted separately (consumerNotReady vs appendFailed).
enum class AppendResult { Appended, NotReady, Failed };

class AvfMp4Writer {
 public:
  ~AvfMp4Writer() { finalize(); }

  bool open(const std::string& path, int width, int height, int fps, double bitrateMbps,
            const std::string& codec, std::string& errorOut,
            VideoInput videoInput = VideoInput::Bgra, bool softwareEncoder = false) {
    // Every AVFoundation call here runs on the recorder's process-lifetime writer
    // thread (AsyncEncoderSink). Without a pool, autoreleased writer inputs and
    // buffers were never drained: measured, 35 finished recordings exhausted the
    // hardware encoder (VideoToolbox -12903 for every new session).
    @autoreleasepool {
    // O2: honour the requested codec; never write a different one silently.
    // AVAssetWriter writes HEVC as an 'hvc1' sample entry (QuickTime and
    // editors open it). AVFoundation has no AV1 encoder, so AV1 is refused at
    // open with a sentence (EncoderPolicy: no substitute, ever).
    NSString* avCodec = nil;
    std::string codecName;
    if (codec.empty() || codec == "h264") {
      avCodec = AVVideoCodecTypeH264;
      codecName = "h264";
    } else if (codec == "h265" || codec == "hevc") {
      avCodec = AVVideoCodecTypeHEVC;
      codecName = "h265";
    } else {
      errorOut = codec == "av1"
                     ? "AV1 recording is not available on this Mac (no AV1 encoder in AVFoundation)."
                     : "Recording codec '" + codec + "' is not available on this Mac.";
      return false;
    }
    finalize();
    codec_ = codecName;
    lastVideoPts100ns_ = 0;
    lastAudioEnd100ns_ = 0;
    inputKind_ = videoInput;
    if (inputKind_ == VideoInput::Nv12) {
      width &= ~1;  // NV12 needs even luma dims (mirrors the MF writer)
      height &= ~1;
    }
    width_ = std::max(16, width);
    height_ = std::max(16, height);
    fps_ = std::max(1, fps);
    path_ = path;
    // AVAssetWriter refuses existing output URLs. Keep that check intact:
    // another writer can acquire the chosen name before startWriting.
    NSError* error = nil;
    // The container follows the artifact's extension: the operator's
    // recording format ("mov" -> QuickTime, anything else -> MPEG-4). The
    // H.264/AAC payload is identical; only the box layout differs.
    const bool quickTime = std::filesystem::path(path).extension() == ".mov";
    writer_ = [[AVAssetWriter alloc]
        initWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]]
           fileType:(quickTime ? AVFileTypeQuickTimeMovie : AVFileTypeMPEG4)
              error:&error];
    if (!writer_) {
      errorOut = std::string("AVAssetWriter init failed: ") +
                 (error ? error.localizedDescription.UTF8String : "no diagnostics");
      return false;
    }
    NSMutableDictionary* videoSettings = [@{
      AVVideoCodecKey : avCodec,
      AVVideoWidthKey : @(width_),
      AVVideoHeightKey : @(height_),
      AVVideoCompressionPropertiesKey :
          @{AVVideoAverageBitRateKey : @(static_cast<int64_t>(std::max(1.0, bitrateMbps) * 1e6))},
    } mutableCopy];
    if (softwareEncoder) {
      // Keep this file off the hardware encoder (see hardwareIsoSlots()).
      videoSettings[AVVideoEncoderSpecificationKey] = @{@"EnableHardwareAcceleratedVideoEncoder" : @NO};
    }
    videoInput_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
                                                     outputSettings:videoSettings];
    videoInput_.expectsMediaDataInRealTime = YES;
    if (![writer_ canAddInput:videoInput_]) {
      errorOut = "AVAssetWriter rejected the video input";
      return false;
    }
    [writer_ addInput:videoInput_];
    const OSType pixelFormat = inputKind_ == VideoInput::Nv12
                                   ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                                   : kCVPixelFormatType_32BGRA;
    NSDictionary* adaptorAttrs = @{
      (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @(pixelFormat),
      (__bridge NSString*)kCVPixelBufferWidthKey : @(width_),
      (__bridge NSString*)kCVPixelBufferHeightKey : @(height_),
    };
    adaptor_ = [AVAssetWriterInputPixelBufferAdaptor
        assetWriterInputPixelBufferAdaptorWithAssetWriterInput:videoInput_
                                   sourcePixelBufferAttributes:adaptorAttrs];
    return true;
    }  // @autoreleasepool
  }

  // The size this writer opened at (even-aligned for NV12). An MP4 video track
  // has one size for its lifetime, so later frames are conformed to it.
  int openedWidth() const { return width_; }
  // The codec this writer opened with ("h264" | "h265").
  const std::string& codec() const { return codec_; }
  int openedHeight() const { return height_; }

  bool ensureAudioStream(int channels, int sampleRate, int audioBitrateKbps,
                         std::string& errorOut) {
    @autoreleasepool {  // drained per call: see open()
    if (audioConfigured_) {
      return true;
    }
    if (!writer_ || writing_) {
      errorOut = "audio stream must be added before beginWriting";
      return false;
    }
    audioChannels_ = std::clamp(channels, 1, 2);
    audioSampleRate_ = sampleRate > 0 ? sampleRate : 48000;
    NSDictionary* audioSettings = @{
      AVFormatIDKey : @(kAudioFormatMPEG4AAC),
      AVNumberOfChannelsKey : @(audioChannels_),
      AVSampleRateKey : @(audioSampleRate_),
      AVEncoderBitRateKey : @(std::max(32, audioBitrateKbps) * 1000),
    };
    audioInput_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio
                                                     outputSettings:audioSettings];
    audioInput_.expectsMediaDataInRealTime = YES;
    if (![writer_ canAddInput:audioInput_]) {
      errorOut = "AVAssetWriter rejected the audio input";
      audioInput_ = nil;
      return false;
    }
    [writer_ addInput:audioInput_];
    audioConfigured_ = true;
    return true;
    }  // @autoreleasepool
  }

  bool beginWriting(std::string& errorOut) {
    @autoreleasepool {  // drained per call: see open()
    if (!writer_) {
      errorOut = "writer not open";
      return false;
    }
    if (![writer_ startWriting]) {
      errorOut = std::string("startWriting failed: ") +
                 (writer_.error ? writer_.error.localizedDescription.UTF8String : "unknown");
      return false;
    }
    [writer_ startSessionAtSourceTime:kCMTimeZero];
    writing_ = true;
    return true;
    }  // @autoreleasepool
  }

  AppendResult writeVideo(const uint8_t* bgra, int srcWidth, int srcHeight, int srcStride,
                          int64_t pts100ns, std::string& errorOut) {
    @autoreleasepool {  // drained per call: see open()
    if (!writing_ || !adaptor_) {
      errorOut = "writer not writing";
      return AppendResult::Failed;
    }
    if (writer_.status != AVAssetWriterStatusWriting) {
      errorOut = notWritingError();
      return AppendResult::Failed;  // a failed writer is never "not ready": no wait, counted appendFailed
    }
    if (!videoInput_.readyForMoreMediaData && !(waitsForBusyInput_ && waitReadyBounded())) {
      return AppendResult::NotReady;  // realtime input backpressure: drop this frame (counted), not the session
    }
    CVPixelBufferRef buffer = nullptr;
    CVPixelBufferPoolRef pool = adaptor_.pixelBufferPool;
    if (!pool ||
        CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &buffer) != kCVReturnSuccess || !buffer) {
      errorOut = "pixel buffer pool exhausted";
      return AppendResult::Failed;
    }
    CVPixelBufferLockBaseAddress(buffer, 0);
    auto* dst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
    const size_t dstStride = CVPixelBufferGetBytesPerRow(buffer);
    if (srcWidth == width_ && srcHeight == height_) {
      for (int y = 0; y < height_; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * dstStride, bgra + static_cast<size_t>(y) * srcStride,
                    static_cast<size_t>(width_) * 4u);
      }
    } else if (!scaleInto(bgra, srcWidth, srcHeight, srcStride, dst, dstStride, errorOut)) {
      CVPixelBufferUnlockBaseAddress(buffer, 0);
      CVPixelBufferRelease(buffer);
      return AppendResult::Failed;
    }
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    const AppendResult result = appendReady(buffer, pts100ns, "appendPixelBuffer failed: ", errorOut);
    CVPixelBufferRelease(buffer);
    return result;
    }  // @autoreleasepool
  }

  // Stage 2 Task 8 (S5a): append a CVPixelBuffer the caller owns (the Program
  // buffer's recording derivative) WITHOUT a copy when it is the writer's size;
  // another size is scaled into a writer buffer exactly as writeVideo does. The
  // writer retains what it appends (AVAssetWriter while encoding, and the last
  // picture for the tail hold), so the caller may release its reference at once.
  AppendResult appendPixelBuffer(CVPixelBufferRef source, int64_t pts100ns, std::string& errorOut) {
    @autoreleasepool {  // drained per call: see open()
    if (!writing_ || !adaptor_ || inputKind_ != VideoInput::Bgra || !source) {
      errorOut = "writer not accepting BGRA pixel buffers";
      return AppendResult::Failed;
    }
    if (writer_.status != AVAssetWriterStatusWriting) {
      errorOut = notWritingError();
      return AppendResult::Failed;  // review round 1: no 8 ms wait on a writer that can never be ready
    }
    if (!waitReadyBounded()) return AppendResult::NotReady;
    const int srcWidth = static_cast<int>(CVPixelBufferGetWidth(source));
    const int srcHeight = static_cast<int>(CVPixelBufferGetHeight(source));
    if (srcWidth == width_ && srcHeight == height_)
      return appendReady(source, pts100ns, "appendPixelBuffer failed: ", errorOut);
    CVPixelBufferRef buffer = nullptr;
    CVPixelBufferPoolRef pool = adaptor_.pixelBufferPool;
    if (!pool ||
        CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &buffer) != kCVReturnSuccess || !buffer) {
      errorOut = "pixel buffer pool exhausted";
      return AppendResult::Failed;
    }
    CVPixelBufferLockBaseAddress(source, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferLockBaseAddress(buffer, 0);
    const bool scaled =
        scaleInto(static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(source)), srcWidth, srcHeight,
                  static_cast<int>(CVPixelBufferGetBytesPerRow(source)),
                  static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(buffer)), CVPixelBufferGetBytesPerRow(buffer),
                  errorOut);
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    CVPixelBufferUnlockBaseAddress(source, kCVPixelBufferLock_ReadOnly);
    const AppendResult result =
        scaled ? appendReady(buffer, pts100ns, "appendPixelBuffer failed: ", errorOut) : AppendResult::Failed;
    CVPixelBufferRelease(buffer);
    return result;
    }  // @autoreleasepool
  }

  // A writer fed from its own RecordingTrackWorker may wait out a busy input:
  // the wait holds only that file's thread, and its queue absorbs the arrivals.
  void setWaitsForBusyInput(bool waits) { waitsForBusyInput_ = waits; }

  // D8: wait (writer thread) for a busy video input up to kWriterReadyWaitMs in
  // 1 ms steps. False: still not ready, the caller drops and counts the frame.
  // Buffered Program frames only (appendPixelBuffer); the caller has already
  // refused a writer that is not writing.
  bool waitReadyBounded() {
    for (int waited = 0; !videoInput_.readyForMoreMediaData; ++waited) {
      if (waited >= kWriterReadyWaitMs) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

  // The input is ready: append, and on success hold it for the tail and count it.
  AppendResult appendReady(CVPixelBufferRef buffer, int64_t pts100ns, const char* what, std::string& errorOut) {
    const BOOL appended = [adaptor_ appendPixelBuffer:buffer withPresentationTime:ptsToTime(pts100ns)];
    if (!appended) {
      errorOut = std::string(what) + (writer_.error ? writer_.error.localizedDescription.UTF8String : "unknown");
      return AppendResult::Failed;
    }
    holdLastVideo(buffer);
    ++videoFrameCount_;
    lastVideoPts100ns_ = pts100ns;
    return AppendResult::Appended;
  }

  // O2: a source of another size is SCALED to fit, aspect preserved, centred on
  // black — never cropped. The old top-left copy put a quarter of a 4K canvas
  // into a 1080p recording (the defect class CLAUDE.md records for the Windows
  // thumbnail recording). vImage on the writer thread; the scratch buffer is
  // reused, so a steady-state frame allocates nothing.
  bool scaleInto(const uint8_t* bgra, int srcWidth, int srcHeight, int srcStride, uint8_t* dst,
                 size_t dstStride, std::string& errorOut) {
    const double scale = std::min(static_cast<double>(width_) / srcWidth,
                                  static_cast<double>(height_) / srcHeight);
    const int fitWidth = std::clamp(static_cast<int>(srcWidth * scale + 0.5), 1, width_);
    const int fitHeight = std::clamp(static_cast<int>(srcHeight * scale + 0.5), 1, height_);
    const int x0 = (width_ - fitWidth) / 2;
    const int y0 = (height_ - fitHeight) / 2;
    if (fitWidth < width_ || fitHeight < height_) {
      for (int y = 0; y < height_; ++y) {
        std::memset(dst + static_cast<size_t>(y) * dstStride, 0, static_cast<size_t>(width_) * 4u);
      }
    }
    vImage_Buffer source{const_cast<uint8_t*>(bgra), static_cast<vImagePixelCount>(srcHeight),
                         static_cast<vImagePixelCount>(srcWidth), static_cast<size_t>(srcStride)};
    vImage_Buffer target{dst + static_cast<size_t>(y0) * dstStride + static_cast<size_t>(x0) * 4u,
                         static_cast<vImagePixelCount>(fitHeight), static_cast<vImagePixelCount>(fitWidth),
                         dstStride};
    const vImage_Error need = vImageScale_ARGB8888(&source, &target, nullptr, kvImageGetTempBufferSize);
    if (need > 0 && static_cast<size_t>(need) > scaleScratch_.size()) {
      scaleScratch_.resize(static_cast<size_t>(need));
    }
    const vImage_Error result = vImageScale_ARGB8888(
        &source, &target, scaleScratch_.empty() ? nullptr : scaleScratch_.data(), kvImageNoFlags);
    if (result != kvImageNoError) {
      errorOut = "vImage scale " + std::to_string(srcWidth) + "x" + std::to_string(srcHeight) + " -> " +
                 std::to_string(width_) + "x" + std::to_string(height_) + " failed (" +
                 std::to_string(result) + ")";
      return false;
    }
    return true;
  }

  // NV12 frame into the biplanar pixel buffer (ISO Zoom sources). Crops /
  // fills to the configured dims like the MF writer: luma fill 0, chroma 128.
  AppendResult writeVideoNv12(const uint8_t* nv12, int srcWidth, int srcHeight, int64_t pts100ns,
                              std::string& errorOut) {
    @autoreleasepool {  // drained per call: see open()
    if (!writing_ || !adaptor_ || inputKind_ != VideoInput::Nv12) {
      errorOut = "writer not accepting NV12";
      return AppendResult::Failed;
    }
    if (writer_.status != AVAssetWriterStatusWriting) {
      errorOut = notWritingError();
      return AppendResult::Failed;
    }
    // ISO: never the bounded wait (review round 1: eight not-ready ISO files would
    // hold the shared writer thread ~64 ms a tick). Dropped and counted at once.
    // A file with its own worker thread waits there instead (setWaitsForBusyInput).
    if (!videoInput_.readyForMoreMediaData && !(waitsForBusyInput_ && waitReadyBounded())) {
      return AppendResult::NotReady;
    }
    CVPixelBufferRef buffer = nullptr;
    CVPixelBufferPoolRef pool = adaptor_.pixelBufferPool;
    if (!pool ||
        CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &buffer) != kCVReturnSuccess || !buffer) {
      errorOut = "pixel buffer pool exhausted";
      return AppendResult::Failed;
    }
    CVPixelBufferLockBaseAddress(buffer, 0);
    // Legacy crop/pad of a mismatched source (top-left copy). The ISO caller now
    // guarantees matching sizes (it conforms I420 and refuses BGRA size changes
    // before calling); only Program still relies on this branch.
    const int copyWidth = std::min(srcWidth & ~1, width_);
    const int copyHeight = std::min(srcHeight & ~1, height_);
    auto* yDst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0));
    const size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0);
    for (int y = 0; y < height_; ++y) {
      uint8_t* row = yDst + static_cast<size_t>(y) * yStride;
      if (y < copyHeight) {
        std::memcpy(row, nv12 + static_cast<size_t>(y) * srcWidth, static_cast<size_t>(copyWidth));
        if (copyWidth < width_) {
          std::memset(row + copyWidth, 0, static_cast<size_t>(width_ - copyWidth));
        }
      } else {
        std::memset(row, 0, static_cast<size_t>(width_));
      }
    }
    auto* uvDst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 1));
    const size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 1);
    const uint8_t* uvSrc = nv12 + static_cast<size_t>(srcWidth) * srcHeight;
    for (int y = 0; y < height_ / 2; ++y) {
      uint8_t* row = uvDst + static_cast<size_t>(y) * uvStride;
      if (y < copyHeight / 2) {
        std::memcpy(row, uvSrc + static_cast<size_t>(y) * srcWidth, static_cast<size_t>(copyWidth));
        if (copyWidth < width_) {
          std::memset(row + copyWidth, 128, static_cast<size_t>(width_ - copyWidth));
        }
      } else {
        std::memset(row, 128, static_cast<size_t>(width_));
      }
    }
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    const AppendResult result = appendReady(buffer, pts100ns, "appendPixelBuffer (NV12) failed: ", errorOut);
    CVPixelBufferRelease(buffer);
    return result;
    }  // @autoreleasepool
  }

  // Silence-fill for gapped ISO stems (0.1s chunks like the MF writer).
  bool writeAudioSilence(int64_t frames, int64_t ptsStart100ns, std::string& errorOut,
                         bool mustAccept = false) {
    @autoreleasepool {  // drained per call: see open()
    constexpr int kChunkFrames = 4800;
    std::vector<float> zeros;
    int64_t written = 0;
    while (written < frames) {
      const int chunk = static_cast<int>(std::min<int64_t>(kChunkFrames, frames - written));
      zeros.assign(static_cast<size_t>(chunk) * audioChannels_, 0.f);
      const int64_t pts = ptsStart100ns + written * kHundredNsPerSecond / audioSampleRate_;
      if (!writeAudio(zeros.data(), chunk, pts, errorOut, mustAccept)) {
        return false;
      }
      written += chunk;
    }
    return true;
    }  // @autoreleasepool
  }

  // `mustAccept`: a refused buffer is an error, not a silent drop (tail alignment).
  bool writeAudio(const float* interleaved, int frameCount, int64_t pts100ns,
                  std::string& errorOut, bool mustAccept = false) {
    @autoreleasepool {  // drained per call: see open()
    if (!writing_ || !audioConfigured_ || !audioInput_) {
      errorOut = "audio stream not configured";
      return false;
    }
    if (mustAccept && !waitUntilReady(audioInput_, errorOut)) return false;
    if (!audioInput_.readyForMoreMediaData) {
      if (mustAccept) {
        errorOut = "audio input was not ready to accept the tail silence";
        return false;
      }
      return true;  // drop under backpressure; the async sink already budgets
    }
    const size_t sampleCount = static_cast<size_t>(frameCount) * audioChannels_;
    std::vector<int16_t> pcm(sampleCount);
    for (size_t i = 0; i < sampleCount; ++i) {
      const float clamped = std::clamp(interleaved[i], -1.f, 1.f);
      pcm[i] = static_cast<int16_t>(std::lround(clamped * 32767.f));
    }
    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = audioSampleRate_;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    asbd.mBytesPerPacket = static_cast<UInt32>(2 * audioChannels_);
    asbd.mFramesPerPacket = 1;
    asbd.mBytesPerFrame = static_cast<UInt32>(2 * audioChannels_);
    asbd.mChannelsPerFrame = static_cast<UInt32>(audioChannels_);
    asbd.mBitsPerChannel = 16;
    CMAudioFormatDescriptionRef format = nullptr;
    if (CMAudioFormatDescriptionCreate(nullptr, &asbd, 0, nullptr, 0, nullptr, nullptr, &format) !=
        noErr) {
      errorOut = "CMAudioFormatDescriptionCreate failed";
      return false;
    }
    CMBlockBufferRef block = nullptr;
    const size_t byteLen = pcm.size() * sizeof(int16_t);
    if (CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, byteLen, nullptr, nullptr, 0, byteLen,
                                           kCMBlockBufferAssureMemoryNowFlag, &block) != noErr) {
      CFRelease(format);
      errorOut = "CMBlockBufferCreate failed";
      return false;
    }
    CMBlockBufferReplaceDataBytes(pcm.data(), block, 0, byteLen);
    CMSampleBufferRef sample = nullptr;
    const CMSampleTimingInfo timing{CMTimeMake(1, audioSampleRate_), ptsToTime(pts100ns),
                                    kCMTimeInvalid};
    const OSStatus status = CMSampleBufferCreate(nullptr, block, true, nullptr, nullptr, format,
                                                 frameCount, 1, &timing, 0, nullptr, &sample);
    CFRelease(block);
    CFRelease(format);
    if (status != noErr || !sample) {
      errorOut = "CMSampleBufferCreate failed";
      return false;
    }
    const BOOL appended = [audioInput_ appendSampleBuffer:sample];
    CFRelease(sample);
    if (!appended) {
      errorOut = std::string("appendSampleBuffer failed: ") +
                 (writer_.error ? writer_.error.localizedDescription.UTF8String : "unknown");
      return false;
    }
    ++audioPacketCount_;
    audioSampleCount_ += frameCount;
    lastAudioEnd100ns_ = pts100ns + static_cast<int64_t>(frameCount) * kHundredNsPerSecond / audioSampleRate_;
    return true;
    }  // @autoreleasepool
  }

  // ISO writers hold the final picture with one real sample (Windows ISO rule);
  // Program extends its last picture without encoding a second copy.
  void setTailHoldsRealSample(bool value) { tailHoldsRealSample_ = value; }

  // Brief bounded wait for a busy input at close; ordinary realtime backpressure
  // must not turn a normal stop into a warning. Only a WRITING writer can become
  // ready again: a failed or cancelled one fails fast with its own error instead
  // of spending the whole 200 ms (per call) on a wait that cannot succeed.
  bool waitUntilReady(AVAssetWriterInput* input, std::string& errorOut) {
    if (!writer_ || writer_.status != AVAssetWriterStatusWriting) {
      errorOut = notWritingError();
      return false;
    }
    for (int i = 0; i < 40 && !input.readyForMoreMediaData; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
  }

  std::string notWritingError() const {
    if (writer_ && writer_.error) return writer_.error.localizedDescription.UTF8String;
    return "AVAssetWriter is not writing (status " +
           std::to_string(writer_ ? static_cast<long>(writer_.status) : -1L) + ")";
  }

  // #1186 (Windows 03ebd1c3 Mp4Writer::reconcileTail): bring both tracks to one
  // endpoint before finalize, with no tolerance. target = max(video end, audio
  // end), where the video end includes the last frame's own period. A short audio
  // tail is padded with silence; a short video tail is held. Nothing recorded is
  // cut. The session end only trims: it cannot extend the last real sample on its
  // own, so a short video tail needs a sample at the target (Program: trimmed away
  // by the session end, no second picture; ISO: one real held sample, MF ISO rule).
  // When video is already the longer track nothing is appended, so a busy video
  // input cannot raise a false warning.
  bool reconcileTail(std::string& errorOut) {
    if (!writing_ || !audioConfigured_ || videoFrameCount_ <= 0 || audioPacketCount_ <= 0 ||
        !lastVideoBuffer_) {
      return true;
    }
    const int64_t frameDuration = kHundredNsPerSecond / fps_;
    const int64_t videoEnd = lastVideoPts100ns_ + frameDuration;
    const int64_t target = std::max(videoEnd, lastAudioEnd100ns_);
    if (lastAudioEnd100ns_ < target) {
      const int64_t rate = std::max(1, audioSampleRate_);
      const int64_t frames = ((target - lastAudioEnd100ns_) * rate + kHundredNsPerSecond - 1) / kHundredNsPerSecond;
      if (!writeAudioSilence(frames, lastAudioEnd100ns_, errorOut, true)) return false;
    }
    const bool videoShort = videoEnd < target;
    int64_t holdPts = target;
    if (tailHoldsRealSample_) {
      if (!videoShort) return true;
      holdPts = std::max(lastVideoPts100ns_ + 1, target - frameDuration);
    }
    if (videoShort) {
      if (!waitUntilReady(videoInput_, errorOut)) return false;
      if (!videoInput_.readyForMoreMediaData) {
        errorOut = "video input was not ready to accept the held tail picture";
        return false;
      }
      if (![adaptor_ appendPixelBuffer:lastVideoBuffer_ withPresentationTime:ptsToTime(holdPts)]) {
        errorOut = std::string("append held tail picture: ") +
                   (writer_.error ? writer_.error.localizedDescription.UTF8String : "unknown");
        return false;
      }
      lastVideoPts100ns_ = holdPts;
    }
    [writer_ endSessionAtSourceTime:ptsToTime(target)];
    return true;
  }

  void holdLastVideo(CVPixelBufferRef buffer) {
    CVPixelBufferRetain(buffer);
    if (lastVideoBuffer_) CVPixelBufferRelease(lastVideoBuffer_);
    lastVideoBuffer_ = buffer;
  }
  void dropHeldVideo() {
    if (lastVideoBuffer_) CVPixelBufferRelease(lastVideoBuffer_);
    lastVideoBuffer_ = nullptr;
  }

  bool finalize(std::string* errorOut = nullptr, std::string* tailError = nullptr) {
    @autoreleasepool {  // drained per call: see open()
    bool finalized = true;
    if (writer_ && writing_) {
      std::string tail;
      if (!reconcileTail(tail) && tailError) *tailError = tail;
    }
    if (writer_ && writing_ && writer_.status != AVAssetWriterStatusWriting) {
      // Failed or cancelled mid-session: finishWriting raises on such a writer
      // ("Cannot call method when status is 4"), so report it, never call it.
      finalized = false;
      if (errorOut) *errorOut = notWritingError();
      std::error_code ec;
      const auto size = std::filesystem::file_size(path_, ec);
      bytesWritten_ = ec ? 0 : static_cast<int64_t>(size);
    } else if (writer_ && writing_) {
      [videoInput_ markAsFinished];
      if (audioInput_) {
        [audioInput_ markAsFinished];
      }
      dispatch_semaphore_t done = dispatch_semaphore_create(0);
      [writer_ finishWritingWithCompletionHandler:^{
        dispatch_semaphore_signal(done);
      }];
      const auto waitResult = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
      if (waitResult != 0) {
        finalized = false;
        if (errorOut) *errorOut = "AVAssetWriter finalization timed out";
        [writer_ cancelWriting];
      } else if (writer_.status != AVAssetWriterStatusCompleted) {
        finalized = false;
        if (errorOut) *errorOut = writer_.error ? writer_.error.localizedDescription.UTF8String
                                               : "AVAssetWriter did not complete finalization";
      }
      std::error_code ec;
      const auto size = std::filesystem::file_size(path_, ec);
      bytesWritten_ = ec ? 0 : static_cast<int64_t>(size);
    }
    dropHeldVideo();
    writer_ = nil;
    videoInput_ = nil;
    audioInput_ = nil;
    adaptor_ = nil;
    writing_ = false;
    audioConfigured_ = false;
    return finalized;
    }  // @autoreleasepool
  }

  // Test-only (probeStoppedWriterForTest): a writer that stops writing mid-session.
  void cancelForTest() { [writer_ cancelWriting]; }
  bool reconcileTailForTest(std::string& errorOut) { return reconcileTail(errorOut); }
  int64_t lastAudioEnd100nsForTest() const { return lastAudioEnd100ns_; }

  bool audioConfigured() const { return audioConfigured_; }
  int64_t videoFrameCount() const { return videoFrameCount_; }
  int64_t audioPacketCount() const { return audioPacketCount_; }
  int64_t audioSampleCount() const { return audioSampleCount_; }
  int64_t bytesWritten() const { return bytesWritten_; }
  int width() const { return width_; }
  int height() const { return height_; }

 private:
  AVAssetWriter* writer_ = nil;
  AVAssetWriterInput* videoInput_ = nil;
  AVAssetWriterInput* audioInput_ = nil;
  AVAssetWriterInputPixelBufferAdaptor* adaptor_ = nil;
  std::string path_;
  std::string codec_ = "h264";
  std::vector<uint8_t> scaleScratch_;
  int width_ = 0;
  int height_ = 0;
  int fps_ = 30;
  int audioChannels_ = 2;
  int audioSampleRate_ = 48000;
  VideoInput inputKind_ = VideoInput::Bgra;
  bool writing_ = false;
  bool audioConfigured_ = false;
  int64_t videoFrameCount_ = 0;
  int64_t audioPacketCount_ = 0;
  int64_t audioSampleCount_ = 0;
  int64_t lastVideoPts100ns_ = 0;
  int64_t lastAudioEnd100ns_ = 0;
  bool tailHoldsRealSample_ = false;
  CVPixelBufferRef lastVideoBuffer_ = nullptr;
  int64_t bytesWritten_ = 0;
  bool waitsForBusyInput_ = false;
};

class AVFoundationEncoderSink final : public IEncoderSink {
 public:
  AVFoundationEncoderSink() {
    session_.encoderName = "videotoolbox";
    session_.codec = "h264";
    session_.hardwareAccelerated = true;
  }

  ~AVFoundationEncoderSink() override {
    retireIsoWriters();
    writer_.finalize();
    releaseProgramName();
  }

  void configureRecording(const RecordingSessionRequest& request) override { request_ = request; }

  // The Windows design (#814): every ISO file gets its own RecordingTrackWorker
  // thread and bounded queue, so one busy file never holds up another or the
  // Program writer on the shared dispatcher. AsyncEncoderSink turns this on; a
  // caller that uses the sink directly keeps the synchronous path, where a
  // submit followed by a read sees exact counts.
  void enableIndependentIsoWriters() override { independentIsoWriters_ = true; }
  bool supportsIndependentRecordingQueues() const override { return independentIsoWriters_; }

  OutputSession start(const std::vector<std::string>& destinations,
                      const std::vector<std::string>& isoParticipantIds) override {
    writer_.finalize();
    releaseProgramName();
    session_ = OutputSession{};
    session_.encoderName = "videotoolbox";
    session_.codec = "h264";
    session_.hardwareAccelerated = true;
    session_.active = true;
    session_.destinations = destinations;
    session_.isoParticipantIds = isoParticipantIds;
    recordingArmed_ = std::find(destinations.begin(), destinations.end(), "recording") !=
                      destinations.end();
    clock_.reset();
    firstSubmitSinceStart_ = true;
    retireIsoWriters();
    if (recordingArmed_) {
      openRecordingWriter();
    }
    return session_;
  }

  void submitIsoVideo(const std::vector<IsoSourceVideoFrame>& sources) override {
    if (!recordingArmed_ || session_.recordingStatus == "failed") {
      return;
    }
    for (const auto& source : sources) {
      auto it = isoWriters_.find(source.sourceId);
      if (it == isoWriters_.end() || it->second->failed) {
        continue;
      }
      auto& entry = *it->second;
      const auto& frame = source.frame;
      if (!frame.hasI420() && !frame.hasPixels()) {
        continue;
      }
      const int64_t timelineNow =
          source.timelineTimestamp100ns > 0 ? source.timelineTimestamp100ns : now100ns();
      // The clock stays on the submitting thread; only the write moves.
      const auto pts = clock_.videoPtsForSource(timelineNow, source.sourceId, frame.frameId);
      if (!pts) {
        continue;  // same frame resubmitted this tick
      }
      if (entry.worker) {
        // The frame's pixels are shared, immutable buffers: the copy is a handoff.
        // A full queue replaces this file's own oldest picture and counts it.
        (void)entry.worker->post(RecordingTrackWorker::Kind::Video,
                                 [&entry, frame, when = *pts] { writeIsoVideo(entry, frame, when); });
      } else {
        writeIsoVideo(entry, frame, *pts);
      }
    }
    refreshIsoStreams();
  }

  void submitIsoAudio(const std::vector<IsoSourceAudio>& sources) override {
    if (!recordingArmed_ || session_.recordingStatus == "failed") {
      return;
    }
    for (const auto& source : sources) {
      auto it = isoWriters_.find(source.sourceId);
      if (it == isoWriters_.end() || it->second->failed || !it->second->opened) {
        continue;
      }
      auto& entry = *it->second;
      // Set once before `opened` is published and never changed while writing.
      if (!entry.writer->audioConfigured()) {
        continue;  // video-only ISO (hasAudio=false): no fabricated stem
      }
      if (source.departed && (source.frameCount <= 0 || source.pcm.empty())) {
        // #1030/#1183, same rule as the Windows sink: never queue silence for a
        // participant who has left. Skipping the tick (before the clock sees
        // it) leaves the stem at its last real media, so the file finalizes at
        // Stop with the real duration; a guest who returns resumes this same
        // file and isoAudioAdvance bridges the gap with silence at that point.
        if (!entry.departureLogged) {
          entry.departureLogged = true;
          ::corevideo::core::nativeLogf(
                       "[recording] iso %s participant left the meeting; stem "
                       "silence-fill stopped, file ends at its last real media\n",
                       source.sourceId.c_str());
        }
        continue;
      }
      if (entry.departureLogged && !source.departed) {
        entry.departureLogged = false;
        ::corevideo::core::nativeLogf("[recording] iso %s participant is back in the meeting\n",
                     source.sourceId.c_str());
      }
      const int64_t timelineNow =
          source.timelineTimestamp100ns > 0 ? source.timelineTimestamp100ns : now100ns();
      const auto advance =
          clock_.isoAudioAdvance(timelineNow, source.sourceId, source.frameCount, source.sampleRate);
      IsoAudioWrite write;
      write.silenceFrames = advance.silenceFrames;
      write.silencePts100ns = advance.silencePts100ns;
      write.realPts100ns = advance.realPts100ns;
      write.frameCount = source.frameCount;
      write.channels = source.channels;
      if (source.frameCount > 0 && !source.pcm.empty()) write.pcm = source.pcm;
      if (entry.worker) {
        const auto samples = static_cast<uint64_t>(std::max(0, write.frameCount)) +
                             static_cast<uint64_t>(std::max<int64_t>(0, write.silenceFrames));
        (void)entry.worker->post(RecordingTrackWorker::Kind::Audio,
                                 [&entry, write = std::move(write)] { writeIsoAudio(entry, write); }, 0, samples);
      } else {
        writeIsoAudio(entry, write);
      }
    }
    refreshIsoStreams();
  }

  void submit(const ProgramFrame& frame) override {
    if (!recordingArmed_) {
      return;
    }
    if (session_.recordingStatus == "failed") {
      // Review round 1: a frame handed to a take whose writer failed (open or
      // mid-session) is lost to that take: counted, never silent.
      countLoss(session_.recordingAppendFailures, session_.recordingFirstAppendFailureSequence,
                frame.deliverySequence);
      return;
    }
    const bool firstSubmit = firstSubmitSinceStart_;
    firstSubmitSinceStart_ = false;
    const int64_t sequence = frame.deliverySequence;
    // Stage 2 Task 8 (S5a). A BUFFERED frame (Metal Program buffer) carries its
    // own picture: the recording derivative its slot's command buffer wrote. It
    // is appended as is, stamped with its scheduled deadline.
    if (frame.recordingPixelBuffer) {
      CVPixelBufferRef picture = static_cast<CVPixelBufferRef>(const_cast<void*>(frame.recordingPixelBuffer.get()));
      const auto pts = clock_.videoPts(frame.timelineTimestamp100ns, frame.frameNumber);
      if (!pts) {
        // Review round 1: no presentation time (its deadline precedes the take's
        // epoch, or a repeated frame number): never written, counted.
        countLoss(session_.recordingDroppedNoPts, session_.recordingFirstNoPtsSequence, sequence);
        return;
      }
      std::string error;
      recordAppend(writer_.appendPixelBuffer(picture, *pts, error), sequence, error);
      publishVideoProgress(frame);
      return;
    }
    // A buffered frame WITHOUT a picture. Review round 1 (spec 6.6): a slot
    // belongs to a recording only if it was stamped for a take when composed.
    // Unstamped (composed before Start, or after Stop): not this take's, nothing
    // counted. Stamped but refused by the pool: counted once, as poolExhausted,
    // by the output thread. Stamped with no picture otherwise: a counted loss
    // (the file shows a PTS gap). Never the preview, never another frame's tap.
    if (frame.deliverySequence > 0 && frame.programTick > 0) {
      if (frame.recordingTakeId != 0 && !frame.recordingDerivativeRefused)
        countLoss(session_.recordingDroppedNoPicture, session_.recordingFirstNoPictureSequence, sequence);
      return;
    }
    // Unbuffered: full-resolution Program only (the Metal tap, published one
    // frame late). A tick without it is SKIPPED, never filled with the 320x180
    // preview: since O2 scales, the thumbnail would be upscaled into the file
    // (review #6). The first tick after start() is by design empty (the tap is
    // one frame late) and is not a loss; any later empty tick is counted.
    const ProgramFramePreviewPixels& src = frame.programFullBgra;
    if (src.bgra.empty() || src.width <= 0 || src.height <= 0) {
      if (!firstSubmit) countLoss(session_.recordingDroppedNoPicture, session_.recordingFirstNoPictureSequence, sequence);
      return;
    }
    const int64_t timelineNow =
        frame.timelineTimestamp100ns > 0 ? frame.timelineTimestamp100ns : now100ns();
    const auto pts = clock_.videoPts(timelineNow, frame.frameNumber);
    if (!pts) {
      return;  // duplicate frame
    }
    std::string error;
    recordAppend(writer_.writeVideo(src.bgra.data(), src.width, src.height, src.width * 4, *pts, error), sequence,
                 error);
    publishVideoProgress(frame);
  }

  void submitAudio(const float* interleaved, int frameCount, int channels,
                   int sampleRate) override {
    if (!recordingArmed_ || session_.recordingStatus == "failed" || frameCount <= 0 ||
        channels <= 0) {
      return;
    }
    if (!writer_.audioConfigured()) {
      return;
    }
    clock_.setAudioContentLatency(audioContentLatencySamples_.load(std::memory_order_relaxed));
    const auto pts = clock_.audioPts(now100ns(), frameCount, sampleRate);
    std::string error;
    if (!writer_.writeAudio(interleaved, frameCount, pts, error)) {
      raiseWarning("program audio write failed: " + error);
      return;
    }
    session_.recordingAudioPacketCount = writer_.audioPacketCount();
    session_.recordingAudioSampleCount = writer_.audioSampleCount();
    session_.recordingAudioChannels = channels;
    session_.recordingAudioSampleRate = sampleRate;
  }

  void setAudioContentLatencySamples(int latencySamples) override {
    audioContentLatencySamples_.store(latencySamples, std::memory_order_relaxed);
  }

  void stopRecording() override {
    if (!recordingArmed_) {
      return;
    }
    std::string finalizeError, tailError;
    if (!writer_.finalize(&finalizeError, &tailError)) failRecording(finalizeError);
    if (!tailError.empty() && session_.recordingWarning.empty()) {
      session_.recordingWarning = "Program recording could not align its A/V tail: " + tailError + ".";
      raiseWarning(session_.recordingWarning);
    }
    // Every file's queued media is written before its file closes. A worker
    // that does not drain in time is abandoned; its file is not finalized here.
    drainIsoWorkers();
    // Each ISO finalizes independently — its own moov, no 0-byte tails.
    for (auto& [sourceId, owned] : isoWriters_) {
      auto& entry = *owned;
      if (entry.opened && !entry.abandoned) {
        std::string isoFinalizeError, isoTailError;
        const bool isoFinalized = entry.writer->finalize(&isoFinalizeError, &isoTailError);
        std::lock_guard<std::mutex> lock(entry.statusMutex);
        if (!isoTailError.empty()) {
          // Windows parity: on the ISO track only; never the session-wide Program warning.
          entry.status.warning = "ISO writer could not align its A/V tail: " + isoTailError;
          ::corevideo::core::nativeLogf("[avf-encoder] %s (%s)\n", entry.status.warning.c_str(),
                                        sourceId.c_str());
        }
        if (!isoFinalized) {
          entry.status.warning = "ISO finalization failed for " + sourceId + ": " + isoFinalizeError;
          failRecording(entry.status.warning);
        }
        entry.status.videoFrameCount = entry.writer->videoFrameCount();
        entry.status.audioSampleCount = entry.writer->audioSampleCount();
        entry.status.bytesWritten = entry.writer->bytesWritten();
      }
    }
    refreshIsoStreams();
    session_.recordingBytesWritten = writer_.bytesWritten();
    if (session_.recordingStatus != "failed") {
      session_.recordingStatus = "stopped";
    }
    recordingArmed_ = false;
    releaseProgramName();
  }

  OutputSession session() const override { return session_; }

 private:
  // AVAssetWriter checks its URL but simultaneous starts can both accept the
  // same previously absent path. An exclusive directory claim works across
  // recorder processes and keeps the visible movie at its final flat path.
  std::filesystem::path reserveProgramName(const std::filesystem::path& dir, const std::string& prefix,
                                           const std::string& ext, std::error_code& ec) {
    namespace fs = std::filesystem;
    for (uint64_t take = 0; ; ++take) {
      const auto movie = dir / (prefix + "-program-" + std::to_string(take) + ext);
      const auto claim = movie.parent_path() / ("." + movie.filename().string() + ".recording");
      if (!fs::create_directory(claim, ec)) {
        if (ec && ec != std::errc::file_exists) return {};
        continue;  // another recorder owns this name (possibly an interrupted take)
      }
      programNameClaim_ = claim;
      // Inspect after gaining the claim: a previous recorder could have closed
      // between filename selection and acquisition. Dangling links count too.
      const auto status = fs::symlink_status(movie, ec);
      if (ec && ec != std::errc::no_such_file_or_directory) {
        releaseProgramName();
        return {};
      }
      if (status.type() == fs::file_type::not_found) return movie;
      releaseProgramName();
    }
  }

  void releaseProgramName() {
    if (programNameClaim_.empty()) return;
    // Remove only our empty reservation directory, never a movie or a file.
    ::rmdir(programNameClaim_.c_str());
    programNameClaim_.clear();
  }

  void openRecordingWriter() {
    namespace fs = std::filesystem;
    fs::path dir = request_.targetFolder.empty() ? fs::temp_directory_path()
                                                 : fs::path(request_.targetFolder);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!fs::exists(dir)) {
      failRecording("recording folder could not be created: " + dir.string());
      return;
    }
    const std::string prefix = request_.filenamePrefix.empty() ? "show" : request_.filenamePrefix;
    // The operator's recording format (set-recording-targets "format"). It was
    // ignored here, so a MOV choice still wrote .mp4 files.
    const std::string ext = request_.format == "mov" ? ".mov" : ".mp4";
    // ISO sessions get the per-session subfolder + manifest (spec §5, shared
    // scheme with the MF sink); program-only sessions keep the flat artifact.
    fs::path artifact;
    if (!request_.isoSources.empty()) {
      const auto base = dir / (prefix + "-" + sessionTimestampFolder());
      dir = base;
      // Claim the entire ISO session before writing the manifest or any stems.
      for (uint64_t suffix = 1; !fs::create_directory(dir, ec); ++suffix) {
        if (ec && ec != std::errc::file_exists) {
          failRecording("recording session folder could not be created: " + dir.string() + " (" + ec.message() + ")");
          return;
        }
        dir = base.string() + "-" + std::to_string(suffix);
      }
      artifact = dir / ("Program" + ext);
      int index = 0;
      for (const auto& selection : request_.isoSources) {
        auto owned = std::make_unique<IsoWriterEntry>();
        auto& entry = *owned;
        entry.writer = std::make_unique<AvfMp4Writer>();
        entry.hasAudio = selection.hasAudio;
        entry.targetWidth = selection.targetWidth;
        entry.targetHeight = selection.targetHeight;
        entry.fps = request_.fps;
        entry.targetBitrateMbps = request_.targetBitrateMbps;
        entry.audioBitrateKbps = request_.audioBitrateKbps;
        entry.videoCodec = request_.videoCodec;
        entry.status.sourceId = selection.sourceId;
        entry.status.displayName = selection.displayName;
        char number[8];
        std::snprintf(number, sizeof(number), "%02d", ++index);
        std::string name = sanitizeForFilename(selection.displayName, selection.sourceId);
        fs::path isoPath = dir / ("ISO-" + std::string(number) + "-" + name + ext);
        entry.status.path = isoPath.string();
        entry.status.isoIndex = index;
        // Placement by selection order: the first files take the hardware
        // slots, the rest encode in software. Only H.264 has a software
        // encoder fast enough for live 1080p60, so other codecs stay on
        // hardware.
        const bool h264 = request_.videoCodec.empty() || request_.videoCodec == "h264";
        entry.softwareEncoder = h264 && index > hardwareIsoSlots();
        entry.status.plannedEncoderPath = entry.softwareEncoder ? "software" : "hardware";
        if (entry.softwareEncoder) entry.status.fallbackReason = "hardware-encoder-budget";
        if (independentIsoWriters_) {
          // The operator's write-queue depth, in frames, as on Windows (4..30,
          // default 10). The startup allowance covers the encoder's open.
          const auto depth = static_cast<size_t>(std::clamp(request_.writeQueueDepth, 4, 30));
          entry.worker = std::make_unique<RecordingTrackWorker>(
              [] {}, [] {}, depth, 96, 96, true,
              static_cast<uint64_t>(48000) * depth / static_cast<uint64_t>(std::max(1, request_.fps)),
              (std::numeric_limits<size_t>::max)(), 96 * 960);
        }
        isoWriters_.emplace(selection.sourceId, std::move(owned));
      }
      writeManifest(dir);
      session_.recordingSessionDir = dir.string();
    } else {
      artifact = reserveProgramName(dir, prefix, ext, ec);
      if (artifact.empty()) {
        failRecording("recording path could not be reserved in " + dir.string() + ": " + ec.message());
        return;
      }
    }
    std::string error;
    const int width = request_.width > 0 ? request_.width : 1920;
    const int height = request_.height > 0 ? request_.height : 1080;
    if (!writer_.open(artifact.string(), width, height, request_.fps,
                      request_.targetBitrateMbps, request_.videoCodec, error) ||
        !writer_.ensureAudioStream(2, 48000, request_.audioBitrateKbps, error) ||
        !writer_.beginWriting(error)) {
      writer_.finalize();
      releaseProgramName();
      failRecording("recording writer open failed: " + error);
      return;
    }
    session_.recordingStatus = "recording";
    session_.recordingSessionId = request_.sessionId;
    session_.recordingTargetFolder = dir.string();
    session_.recordingFilenamePrefix = prefix;
    // The real container and codec (O2: these were literals, so a MOV or an
    // HEVC take reported "mp4"/"h264").
    const std::string container = ext == ".mov" ? "mov" : "mp4";
    session_.recordingFormat = container;
    session_.recordingArtifactPath = artifact.string();
    session_.recordingWidth = writer_.width();
    session_.recordingHeight = writer_.height();
    session_.recordingFps = request_.fps;
    session_.recordingContainerFormat = container;
    session_.recordingVideoCodec = writer_.codec();
    // recording.encoder.codec names what the writer actually encodes (review #3;
    // Windows: program_.videoCodec(), MediaFoundationEncoderAdapter.cpp:2497).
    session_.codec = writer_.codec();
    session_.recordingAudioCodec = "aac";
    session_.recordingAudioBitrateKbps = request_.audioBitrateKbps;
    session_.recordingMetadataValid = true;
  }

  // One lost Program frame under one reason: the count, and the first lost
  // frame's delivery sequence this session (0 stays "unknown" for an
  // unbuffered frame, which carries none).
  static void countLoss(int64_t& count, int64_t& firstSequence, int64_t sequence) {
    ++count;
    if (firstSequence == 0 && sequence > 0) firstSequence = sequence;
  }

  void recordAppend(AppendResult result, int64_t sequence, const std::string& error) {
    if (result == AppendResult::NotReady) {
      countLoss(session_.recordingDroppedNotReady, session_.recordingFirstNotReadySequence, sequence);
    } else if (result == AppendResult::Failed) {
      countLoss(session_.recordingAppendFailures, session_.recordingFirstAppendFailureSequence, sequence);
      raiseWarning("program video write failed: " + error);
    }
  }

  void publishVideoProgress(const ProgramFrame& frame) {
    session_.recordingVideoFrameCount = writer_.videoFrameCount();
    session_.recordingLastFrameNumber = frame.frameNumber;
    session_.recordingBytesWritten = writer_.bytesWritten();
    session_.encodedFrameCount = writer_.videoFrameCount();
    const auto last = clock_.lastVideoPts100ns();
    session_.recordingDurationMs = last > 0 ? last / 10'000 : 0;
  }

  void refreshIsoStreams() {
    session_.isoStreams.clear();
    session_.isoStreams.reserve(isoWriters_.size());
    for (const auto& [sourceId, owned] : isoWriters_) {
      auto& entry = *owned;
      IsoStreamStatus status;
      std::string raised;
      {
        std::lock_guard<std::mutex> lock(entry.statusMutex);
        status = entry.status;
        raised.swap(entry.pendingWarning);
      }
      // A worker cannot touch the session; its warning is raised here instead.
      if (!raised.empty()) raiseWarning("ISO " + sourceId + ": " + raised);
      if (entry.worker) {
        const auto e = entry.worker->evidence();
        status.writeQueue = {true, e.videoCapacity, e.queueHighWater, e.queuedVideo, e.acceptedVideo,
                             e.completedVideo, e.droppedVideo - e.startupDroppedVideo, e.startupDroppedVideo,
                             e.droppedAudio - e.startupDroppedAudio, e.startupDroppedAudio,
                             e.queuedAudioSamples, e.highWaterBytes, e.oldestQueuedAgeMs, e.lastOverflowReason};
        // Queue losses join the writer's own not-ready drops: one count per file.
        status.droppedVideoFrames += e.droppedVideo;
        status.droppedAudioPackets += e.droppedAudio;
        status.queuedVideoFrames = e.queuedVideo;
        status.queuedAudioPackets = e.queuedAudio;
        status.videoWorkUs = e.videoWorkUs;
        status.audioWorkUs = e.audioWorkUs;
        status.maximumWorkUs = e.maximumWorkUs;
        if (!e.error.empty()) status.warning = "ISO writer failure: " + e.error;
        if (e.droppedVideo || e.droppedAudio)
          status.warning = "ISO recording lost " + std::to_string(e.droppedVideo) + " video frames and " +
                           std::to_string(e.droppedAudio) + " audio packets: " + sourceId +
                           " (its file writer's queue was full; the writer was blocked or slower than real time)";
        if (e.abandoned)
          status.warning = "ISO writer for " + sourceId +
                           " stopped responding and was abandoned at Stop; its file was not finalized.";
      }
      session_.isoStreams.push_back(std::move(status));
    }
  }

  // Close every ISO worker, then wait for all of them inside one shared bound
  // (#1030: never wait on one writer without a bound). Writes are done when
  // this returns, except for a worker that had to be abandoned.
  void drainIsoWorkers() {
    for (auto& [sourceId, owned] : isoWriters_) {
      if (owned->worker) owned->worker->close();
    }
    const auto deadline = std::chrono::steady_clock::now() + kIsoWorkerJoinBound;
    for (auto& [sourceId, owned] : isoWriters_) {
      auto& entry = *owned;
      if (!entry.worker || entry.abandoned) continue;
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - std::chrono::steady_clock::now());
      if (entry.worker->joinFor(std::max(left, std::chrono::milliseconds(1)))) continue;
      entry.worker->abandon();
      entry.abandoned = true;
      ::corevideo::core::nativeLogf("[avf-encoder] ISO writer for %s did not finish within %lld ms and was abandoned\n",
                                    sourceId.c_str(), static_cast<long long>(kIsoWorkerJoinBound.count()));
    }
  }

  // End every ISO file's worker before its entry goes away. An abandoned
  // worker may still be inside a write that references its entry, so that
  // entry is deliberately leaked instead of destroyed (RecordingTrackWorker's
  // lifetime contract). Its work touches nothing but the entry.
  void retireIsoWriters() {
    drainIsoWorkers();
    for (auto& [sourceId, owned] : isoWriters_) {
      if (owned->abandoned && !owned->worker->exited()) (void)owned.release();
    }
    isoWriters_.clear();
  }

  void writeManifest(const std::filesystem::path& dir) {
    const auto path = dir / "manifest.json";
    std::string body = "{\"sessionId\":\"" + jsonEscape(request_.sessionId) +
                       "\",\"epochMs\":" +
                       std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::system_clock::now().time_since_epoch())
                                          .count()) +
                       ",\"entries\":[";
    bool first = true;
    for (const auto& [sourceId, owned] : isoWriters_) {
      const auto& entry = *owned;
      if (!first) {
        body += ",";
      }
      first = false;
      const auto filename = std::filesystem::path(entry.status.path).filename().string();
      body += "{\"sourceId\":\"" + jsonEscape(sourceId) + "\",\"name\":\"" +
              jsonEscape(entry.status.displayName) + "\",\"path\":\"" + jsonEscape(filename) +
              "\",\"kind\":\"iso\",\"hasAudio\":" + (entry.hasAudio ? "true" : "false") + "}";
    }
    body += "]}";
    if (FILE* f = std::fopen(path.string().c_str(), "wb")) {
      std::fwrite(body.data(), 1, body.size(), f);
      std::fclose(f);
      session_.recordingManifestPath = path.string();
    } else {
      raiseWarning("manifest write failed: " + path.string());
    }
  }

  void failRecording(const std::string& why) {
    session_.recordingStatus = "failed";
    session_.recordingError = why;
    raiseWarning(why);
  }

  void raiseWarning(const std::string& warning) {
    session_.recordingWarning = warning;
    static std::atomic<int> warnBudget{8};
    if (warnBudget.fetch_sub(1, std::memory_order_relaxed) > 0) {
      ::corevideo::core::nativeLogf("[avf-encoder] %s\n", warning.c_str());
    }
  }

  int64_t now100ns() const {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
               .count() /
           100;
  }

  // What one ISO audio tick writes, decided on the submitting thread.
  struct IsoAudioWrite {
    int64_t silenceFrames = 0;
    int64_t silencePts100ns = 0;
    int64_t realPts100ns = 0;
    int frameCount = 0;
    int channels = 0;
    std::vector<float> pcm;
  };

  // One ISO file. With a worker, the writer, scratch buffers and open state
  // belong to the worker thread; `status` crosses threads under statusMutex,
  // and `opened`/`failed` are the only other fields the submitting thread reads.
  struct IsoWriterEntry {
    std::unique_ptr<AvfMp4Writer> writer;
    std::mutex statusMutex;
    IsoStreamStatus status;
    std::string pendingWarning;  // raised on the session by the submitting thread
    bool hasAudio = false;
    std::atomic<bool> opened{false};
    std::atomic<bool> failed{false};
    bool abandoned = false;
    bool loggedSizeChange = false;
    bool startupFinished = false;  // worker thread only
    bool softwareEncoder = false;  // placement decided when the take opens
    bool departureLogged = false;  // #1030: one log per departure
    int targetWidth = 0;   // selected canvas for a Zoom camera; 0 = source-native
    int targetHeight = 0;
    // Copied from the take's request when the entry is made, so a worker never
    // reads a request the operator is editing.
    int fps = 60;
    double targetBitrateMbps = 0;
    int audioBitrateKbps = 128;
    std::string videoCodec;
    std::vector<uint8_t> nv12Scratch;
    std::vector<float> stereoScratch;
    // Last, so it stops before anything it writes to is destroyed.
    std::unique_ptr<RecordingTrackWorker> worker;
  };

  // How many ISO files the hardware encoder carries beside Program and one
  // stream. Measured 2026-12-12 on an M3 Max (two encode engines): about 400
  // encoded 1080p60 frames a second in total, so six sessions; a seventh
  // starves the stream and the Program file. Files beyond this encode in
  // software at about one CPU core each.
  //
  // Chips with one encode engine (the base and Pro M-series) are given one
  // slot by the same arithmetic. That figure is NOT measured. Apple exposes no
  // engine count, so the performance-core count stands in for the chip class.
  static int hardwareIsoSlots() {
    if (const char* forced = std::getenv("COREVIDEO_MAC_HARDWARE_ISO_SLOTS")) {
      return std::clamp(std::atoi(forced), 0, 8);
    }
    int performanceCores = 0;
    size_t size = sizeof(performanceCores);
    if (sysctlbyname("hw.perflevel0.physicalcpu", &performanceCores, &size, nullptr, 0) != 0) {
      performanceCores = 0;
    }
    return performanceCores >= 10 ? 4 : 1;
  }

  static void warnIso(IsoWriterEntry& entry, const std::string& warning) {
    std::lock_guard<std::mutex> lock(entry.statusMutex);
    entry.status.warning = warning;
    entry.pendingWarning = warning;
  }

  // Lazily open one ISO writer when its first real frame arrives. A Zoom camera
  // (target size selected at join, #1203) opens at that size regardless of the
  // first frame's size; any other source opens at its native frame size.
  static bool openIsoWriter(IsoWriterEntry& entry, const VideoFrame& frame) {
    const bool isI420 = frame.hasI420();
    int width = isI420 ? frame.i420Width : frame.pixelWidth;
    int height = isI420 ? frame.i420Height : frame.pixelHeight;
    if (isI420 && entry.targetWidth > 0 && entry.targetHeight > 0) {
      width = entry.targetWidth;
      height = entry.targetHeight;
    }
    std::string error;
    entry.writer->setTailHoldsRealSample(true);
    entry.writer->setWaitsForBusyInput(entry.worker != nullptr);
    if (!entry.writer->open(entry.status.path, width, height, entry.fps,
                            entry.targetBitrateMbps, entry.videoCodec, error,
                            isI420 ? VideoInput::Nv12 : VideoInput::Bgra, entry.softwareEncoder) ||
        (entry.hasAudio &&
         !entry.writer->ensureAudioStream(2, 48000, entry.audioBitrateKbps, error)) ||
        !entry.writer->beginWriting(error)) {
      entry.failed = true;
      warnIso(entry, "ISO writer open failed: " + error);
      return false;
    }
    {
      std::lock_guard<std::mutex> lock(entry.statusMutex);
      entry.status.trackOpen = true;
      // The path REQUESTED of AVFoundation, which does not report the encoder
      // it instantiated. Software is certain (hardware was disabled for the
      // file); hardware is what the system gives when it has a free session.
      entry.status.encoderPath = entry.softwareEncoder ? "software" : "hardware";
    }
    entry.opened = true;  // published last: audio may follow from here
    return true;
  }

  // One ISO picture into its file. Runs on the file's worker when it has one,
  // otherwise on the submitting thread. Touches only the entry.
  static void writeIsoVideo(IsoWriterEntry& entry, const VideoFrame& frame, int64_t pts) {
    if (entry.failed) return;
    if (!entry.opened && !openIsoWriter(entry, frame)) return;
    std::string error;
    AppendResult ok = AppendResult::Failed;
    if (frame.hasI420()) {
      const int openedW = entry.writer->openedWidth();
      const int openedH = entry.writer->openedHeight();
      if (frame.i420Width != openedW || frame.i420Height != openedH) {
        // #482 / #1203: aspect-preserving, centred, legal-black letterbox —
        // never a crop of the top-left corner.
        conformI420ToNv12(frame.i420->data(), frame.i420Width, frame.i420Height, openedW,
                          openedH, entry.nv12Scratch);
      } else {
        i420ToNv12(frame.i420->data(), frame.i420Width, frame.i420Height, entry.nv12Scratch);
      }
      ok = entry.writer->writeVideoNv12(entry.nv12Scratch.data(), openedW, openedH, pts, error);
    } else if (frame.pixelWidth != entry.writer->openedWidth() ||
               frame.pixelHeight != entry.writer->openedHeight()) {
      // Same ruling as Windows: no BGRA scaler exists, so a size change after
      // open is refused loudly rather than silently cropped/padded.
      if (!entry.loggedSizeChange) {
        entry.loggedSizeChange = true;
        // The source id, never the guest's name: this warning reaches the triage summary and
        // the support bundle, where a bare name cannot be scrubbed (finalization below already
        // names the source id).
        warnIso(entry, "ISO " + entry.status.sourceId + " changed size " + std::to_string(frame.pixelWidth) + "x" +
                           std::to_string(frame.pixelHeight) + " after its writer opened at " +
                           std::to_string(entry.writer->openedWidth()) + "x" +
                           std::to_string(entry.writer->openedHeight()) +
                           "; frames at the new size are not recorded.");
      }
      return;
    } else {
      ok = entry.writer->writeVideo(frame.pixels->data(), frame.pixelWidth, frame.pixelHeight,
                                    frame.pixelStride, pts, error);
    }
    if (ok == AppendResult::Failed) warnIso(entry, "ISO video write failed: " + error);
    // The first written picture ends the open allowance: from here this file's
    // queue holds the operator's depth, not the startup burst.
    if (ok == AppendResult::Appended && entry.worker && !entry.startupFinished) {
      entry.startupFinished = true;
      entry.worker->finishStartup();
    }
    std::lock_guard<std::mutex> lock(entry.statusMutex);
    if (ok == AppendResult::NotReady) {
      ++entry.status.droppedVideoFrames;  // Task 8 (D8): counted after the bounded wait, never silent
    }
    entry.status.videoFrameCount = entry.writer->videoFrameCount();
    entry.status.bytesWritten = entry.writer->bytesWritten();
  }

  static void writeIsoAudio(IsoWriterEntry& entry, const IsoAudioWrite& write) {
    if (entry.failed || !entry.opened) return;
    std::string error;
    if (write.silenceFrames > 0 &&
        !entry.writer->writeAudioSilence(write.silenceFrames, write.silencePts100ns, error)) {
      warnIso(entry, "ISO silence-fill failed: " + error);
      return;
    }
    if (write.frameCount > 0 && !write.pcm.empty()) {
      toStereo(write.pcm, write.channels, write.frameCount, entry.stereoScratch);
      if (!entry.writer->writeAudio(entry.stereoScratch.data(), write.frameCount,
                                    write.realPts100ns, error)) {
        warnIso(entry, "ISO audio write failed: " + error);
      }
    }
    std::lock_guard<std::mutex> lock(entry.statusMutex);
    entry.status.audioSampleCount = entry.writer->audioSampleCount();
  }

  // Matches AsyncEncoderSink's finalize grace and the Windows track join bound.
  static constexpr std::chrono::milliseconds kIsoWorkerJoinBound{4000};

  RecordingSessionRequest request_;
  OutputSession session_;
  std::filesystem::path programNameClaim_;
  AvfMp4Writer writer_;
  std::map<std::string, std::unique_ptr<IsoWriterEntry>> isoWriters_;
  bool independentIsoWriters_ = false;
  RecordingPtsClock clock_;
  std::atomic<int> audioContentLatencySamples_{0};
  bool recordingArmed_ = false;
  // The first Program submit after start() (the unbuffered tap is one frame
  // late by design, so that empty tick is not a loss).
  bool firstSubmitSinceStart_ = true;
};

}  // namespace

std::unique_ptr<IEncoderSink> createAVFoundationEncoderSink() {
  return std::make_unique<AVFoundationEncoderSink>();
}

AvfStoppedWriterProbe probeStoppedWriterForTest(const std::string& path) {
  AvfStoppedWriterProbe probe;
  AvfMp4Writer writer;
  std::string error;
  if (!writer.open(path, 64, 64, 30, 2.0, "h264", error) ||
      !writer.ensureAudioStream(2, 48000, 128, error) || !writer.beginWriting(error)) {
    probe.setUpError = error;
    return probe;
  }
  std::vector<uint8_t> picture(64 * 64 * 4, 0x40);
  std::vector<float> audio(4800 * 2, 0.f);
  if (writer.writeVideo(picture.data(), 64, 64, 64 * 4, 0, error) != AppendResult::Appended ||
      !writer.writeAudio(audio.data(), 4800, 0, error, true)) {
    probe.setUpError = error;
    return probe;
  }
  writer.cancelForTest();
  using Clock = std::chrono::steady_clock;
  const auto ms = [](Clock::time_point from) {
    return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
  };
  auto t0 = Clock::now();
  probe.silenceRefused =
      !writer.writeAudioSilence(48000, writer.lastAudioEnd100nsForTest(), probe.silenceError, true);
  probe.silenceMs = ms(t0);
  t0 = Clock::now();
  probe.tailRefused = !writer.reconcileTailForTest(probe.tailError);
  probe.tailMs = ms(t0);
  {
    std::string appendError;
    const auto bgra = writer.writeVideo(picture.data(), 64, 64, 64 * 4, 400'000, appendError);
    probe.bgraAppendFailed = bgra == AppendResult::Failed;
    probe.bgraAppendNotReady = bgra == AppendResult::NotReady;
    CVPixelBufferRef pb = nullptr;
    CVPixelBufferCreate(nullptr, 64, 64, kCVPixelFormatType_32BGRA, nullptr, &pb);
    if (pb) {
      const auto direct = writer.appendPixelBuffer(pb, 500'000, appendError);
      probe.pixelBufferAppendFailed = direct == AppendResult::Failed;
      probe.pixelBufferAppendNotReady = direct == AppendResult::NotReady;
      CVPixelBufferRelease(pb);
    }
  }
  probe.finalizeRefused = !writer.finalize(&probe.finalizeError);
  probe.setUp = true;
  return probe;
}

}  // namespace corevideo::modules

#else  // gate

#include <memory>

#include "modules/Interfaces.h"

namespace corevideo::modules {

std::unique_ptr<IEncoderSink> createAVFoundationEncoderSink() {
  return nullptr;
}

}  // namespace corevideo::modules

#endif  // !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_AVF_ENCODER
