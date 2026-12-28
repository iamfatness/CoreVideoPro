#pragma once

#include "core/AnchoredFrameDeadlineTracker.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// GPU-DIRECT HARDWARE ENCODE SEAM (#521 slice 1).
//
// The compositor already produces the program as a GPU keyed-mutex texture
// (ProgramFrame::sharedTexture on Windows, an IOSurface on macOS). The streaming
// path historically ignored it: it read the frame back to the CPU and piped
// ~186 MB/s of raw NV12 to an external ffmpeg, which capped 1080p60 at ~0.76x of
// realtime with the hardware encoder sitting IDLE. This seam feeds the hardware
// encoder from the GPU texture directly (vMix/Vectar parity), emitting an H.264,
// HEVC or AV1 elementary-stream bitstream (codec on the config); ffmpeg is
// demoted to a pure muxer/transport.
//
// The interface deliberately carries NO D3D11 / Media Foundation / Metal types,
// so the Windows implementation (MediaFoundationGpuVideoEncoder) and the macOS
// one (VideoToolbox, slice 4) both sit behind it without their consumers — the
// output senders — ever seeing a platform type.

namespace corevideo::modules {

// Encoder settings, resolved by the caller from the output settings.
struct GpuVideoEncoderConfig {
  int width = 0;
  int height = 0;
  int fps = 60;
  int bitrateKbps = 6000;
  double keyframeIntervalSeconds = 2.0;
  std::string rateControl = "cbr";   // "cbr" | "vbr"
  std::string h264Profile = "high";  // "high" | "main" | "baseline" | "auto"
  // 2026-09-20: the codec the hardware MFT is bound for. Normalized: "h264",
  // "hevc" or "av1" ("h265" is the operator-settings spelling; the sender maps
  // it). The Windows implementation enumerates the MFT for this subtype and, for
  // HEVC, disables B-frames — the FLV muxer refuses reordered raw HEVC.
  std::string codec = "h264";
  // Remote multiview spike (set-multiview-output): also ask an H.264 MFT for
  // no B-frames and its low-latency mode. False for every shipping output,
  // whose gates were measured at the H.264 MFT defaults.
  bool lowLatency = false;
  // Size of the shared texture handed to submit() when it differs from the
  // encoded width/height; the video processor scales. 0 = same size.
  int sourceWidth = 0;
  int sourceHeight = 0;
};

// #1612: where a Program picture of sourceWidth x sourceHeight lands in an
// encoded frame of targetWidth x targetHeight. The whole picture is scaled, up
// or down, keeping its shape; a different aspect ratio is centred with bars
// (even offsets for 4:2:0). Same shape = the whole frame.
struct GpuEncodeRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};
[[nodiscard]] inline GpuEncodeRect gpuEncodeFitRect(int sourceWidth, int sourceHeight, int targetWidth, int targetHeight) {
  if (sourceWidth <= 0 || sourceHeight <= 0 || targetWidth <= 0 || targetHeight <= 0) {
    return {0, 0, (std::max)(0, targetWidth), (std::max)(0, targetHeight)};
  }
  const long long crossSource = static_cast<long long>(sourceWidth) * targetHeight;
  const long long crossTarget = static_cast<long long>(targetWidth) * sourceHeight;
  if (crossSource == crossTarget) return {0, 0, targetWidth, targetHeight};
  if (crossSource > crossTarget) {  // wider than the frame: full width, bars top and bottom
    const int height = static_cast<int>((static_cast<long long>(targetWidth) * sourceHeight / sourceWidth) & ~1LL);
    return {0, ((targetHeight - height) / 2) & ~1, targetWidth, height};
  }
  const int width = static_cast<int>((static_cast<long long>(targetHeight) * sourceWidth / sourceHeight) & ~1LL);
  return {((targetWidth - width) / 2) & ~1, 0, width, targetHeight};
}

// Media Foundation's GOP property is measured in input pictures, while the
// operator setting is seconds. Keep the conversion independent of the MFT.
[[nodiscard]] inline unsigned int configuredGopFrames(int fps, double seconds) {
  const double bounded = std::clamp(std::isfinite(seconds) ? seconds : 2.0, 0.5, 10.0);
  return static_cast<unsigned int>(std::min<long long>(
      (std::numeric_limits<unsigned int>::max)(),
      std::max(1LL, static_cast<long long>(std::llround(std::max(1, fps) * bounded)))));
}

// The Program render loop's fixed slot rate. Program frames arrive at this rate
// WHATEVER a destination's fps is (GpuVideoEncoderConfig::fps), so a slower
// destination encodes a subset of them and must not time them with its own fps.
inline constexpr int kProgramTickRate = static_cast<int>(core::AnchoredFrameDeadlineTracker::kFramesPerSecond);

// #1684 (continuous frame grid, owner rulings #1038 / #1674): the Program slots
// due at an encoder's rate between the last picture it encoded (`lastEncoded`)
// and the next (`next`), Program frame numbers `stride` apart. Each missed slot is
// encoded as an explicit repeat of the last picture, at its own time on the grid,
// up to `maxRepeats` (a bound so a long outage cannot burst minutes of repeats
// into the encoder); slots past the bound stay a counted gap. Pure and unit-tested.
struct ProgramRepeatPlan {
  int64_t missed = 0;            // slots between the two pictures
  int64_t repeats = 0;           // of them, encoded as repeats (<= maxRepeats)
  int64_t firstRepeatFrame = 0;  // the first repeat's frame number; the k-th is + k * stride
};

[[nodiscard]] inline ProgramRepeatPlan programRepeatPlan(int64_t lastEncoded, int64_t next, int64_t stride,
                                                         int64_t maxRepeats) {
  ProgramRepeatPlan plan;
  if (lastEncoded <= 0 || stride <= 0 || next <= lastEncoded + stride) return plan;
  plan.missed = (next - lastEncoded + stride / 2) / stride - 1;
  if (plan.missed <= 0) {
    plan.missed = 0;
    return plan;
  }
  plan.repeats = std::min(plan.missed, std::max<int64_t>(0, maxRepeats));
  plan.firstRepeatFrame = lastEncoded + stride;
  return plan;
}

// #1684 / #538 (coordinator decision 2026-12-28): the encoder's grid IS the
// stream's delivery grid. The sender adds the slots the delivery grid has moved
// since the audio anchor (ProgramSlotClock) to each picture's frame number, so:
//  - a grid move FORWARD (a render stall: slots with no new frame) is a gap in
//    those numbers, filled with counted repeats (programRepeatPlan) - never an
//    empty slot in the video PTS;
//  - a grid move BACK (the stall's lateness recovered) makes a picture land on a
//    slot already encoded: that picture is ABSORBED (not encoded, counted), so
//    the A/V offset returns to zero instead of staying one frame for the rest of
//    the session. Moves never accumulate: the offset follows the grid both ways.
// Pure and unit-tested.
struct ProgramGridDecision {
  bool absorb = false;     // this picture's slot is already encoded: skip it (counted)
  ProgramRepeatPlan plan;  // else: the repeats due before it (missed slots)
};
[[nodiscard]] inline ProgramGridDecision programGridDecision(int64_t lastEncoded, int64_t next, int64_t stride,
                                                             int64_t maxRepeats) {
  ProgramGridDecision decision;
  if (lastEncoded > 0 && next <= lastEncoded) {
    decision.absorb = true;
    return decision;
  }
  decision.plan = programRepeatPlan(lastEncoded, next, stride, maxRepeats);
  return decision;
}

// One encoded picture's time on the Program clock, in 100 ns units: when it is
// on the tick grid, and how long it lasts at the destination's rate.
struct ProgramSampleTiming {
  int64_t pts100ns = 0;
  int64_t duration100ns = 0;
};
[[nodiscard]] inline ProgramSampleTiming programSampleTiming(int64_t tick, int tickRate, int destinationFps) {
  return {tick * 10'000'000LL / std::max(1, tickRate), 10'000'000LL / std::max(1, destinationFps)};
}

// The GPU frame to encode — an OPAQUE platform handle, never a D3D11/Metal type.
// Mirrors ProgramFrameSharedTexture: exactly one of the two identifiers is set.
struct GpuVideoEncoderFrame {
  std::string sharedHandleHex;  // Windows: keyed-mutex DXGI shared HANDLE (hex).
  uint32_t iosurfaceId = 0;     // macOS: IOSurface global id. 0 on Windows.
  int width = 0;
  int height = 0;
  int64_t frameNumber = 0;
  // ProgramFrame::programTick (0 = not provided). Timestamps only: the texture
  // is still identified by frameNumber.
  int64_t programTick = 0;
  // In-process metadata published under the texture's keyed mutex. Read only
  // after acquiring that texture, so asynchronous export cannot mislabel pixels.
  std::shared_ptr<std::atomic<int64_t>> publishedFrameNumber;
  // #1684 / #538: the buffered Program frame's delivery deadline (its slot on the
  // delivery grid; 0 for an unbuffered frame). An encoder that
  // appliesGridSlotOffset() derives its SESSION grid offset from it
  // (ProgramGridClock); every destination sharing the encoder hands the same value.
  int64_t deliveryTimeline100ns = 0;
};

[[nodiscard]] inline int64_t programClockTick(const GpuVideoEncoderFrame& frame) {
  return frame.programTick > 0 ? frame.programTick : frame.frameNumber;
}

// One encoded output unit handed to the sink. `data` is owned by the encoder and
// valid only for the duration of the callback — the sink must copy what it keeps.
struct GpuEncodedChunk {
  const uint8_t* data = nullptr;
  size_t size = 0;
  bool keyframe = false;
  int64_t frameNumber = 0;
  // Encoder sample clock, in 100 ns units. Never substitute callback arrival
  // time: asynchronous encoders may emit several samples in one burst.
  int64_t pts100ns = 0;
  int64_t dts100ns = 0;
  int64_t duration100ns = 0;
  bool timingValid = false;
};

using GpuEncodedChunkSink = std::function<void(const GpuEncodedChunk&)>;

// A hardware video encoder fed a GPU texture. Implementations run their own
// device/thread and must never touch coreMutex or the render thread.
class GpuVideoEncoder {
 public:
  virtual ~GpuVideoEncoder() = default;

  // Initialise the hardware encoder for `config` and route encoded output to
  // `sink`. Returns false if no hardware encoder is available or init fails —
  // the caller then uses the CPU-pipe fallback. Never throws.
  [[nodiscard]] virtual bool start(const GpuVideoEncoderConfig& config, GpuEncodedChunkSink sink) = 0;

  // Submit one GPU frame for encoding. Returns false when the encoder is
  // unhealthy (e.g. device loss) so the caller can let its supervisor restart.
  [[nodiscard]] virtual bool submit(const GpuVideoEncoderFrame& frame) = 0;

  // The rate this encoder divides Program ticks by to make a picture's PTS.
  // The sender converts the shared audio clock with the SAME rate, and when it
  // is faster than the destination it hands the encoder only the ticks due at
  // the destination's rate.
  //
  // The default is the destination fps: MediaFoundationGpuVideoEncoder stamps
  // frameNumber / config.fps. That is only right when the destination runs at
  // the Program rate; it is kept here so this change does not alter Windows.
  [[nodiscard]] virtual int programTickRate(const GpuVideoEncoderConfig& config) const { return config.fps; }

  // Ask for an IDR on the next input picture after a destination loses its
  // decodable GOP. The implementation must only signal its encode thread here.
  [[nodiscard]] virtual bool requestKeyframe() { return false; }

  // CVP Remote (MultiviewEncodeHub): change the CBR target while running, for
  // the WHIP congestion controller. Asynchronous like requestKeyframe: false
  // when this encoder cannot change rate live (the caller keeps the old rate).
  [[nodiscard]] virtual bool setTargetBitrateKbps(int /*kbps*/) { return false; }

  // Stop encoding, join the encoder thread, release all GPU/encoder resources.
  virtual void stop() = 0;

  // False once the encoder has hit an unrecoverable fault (device loss, sustained
  // encode failure). The sender's OutputDestinationSupervisor watches this.
  [[nodiscard]] virtual bool healthy() const = 0;

  // The implementation's own last failure detail (e.g. "set-bframes-off",
  // "no-codec-api"), for the operator sentence when start() refuses a stream.
  // Default-implemented so no other implementation has to change; empty means
  // "no detail recorded".
  [[nodiscard]] virtual std::string lastFailure() const { return {}; }

  // #1612 (review of #1615): Program frames due at this encoder's rate that it
  // did not take a new picture for - e.g. the frames published while it switched
  // its input stage to a new Program size after a live canvas change. Since #1684
  // the Media Foundation encoder encodes each of them as an explicit repeat of
  // the previous picture at its own time (repeatedProgramFrames), so the stream's
  // frame grid stays continuous; this makes the hold COUNTED, never silent.
  // Cumulative for the encoder's life.
  [[nodiscard]] virtual uint64_t skippedProgramFrames() const { return 0; }

  // #1684: of skippedProgramFrames, the slots encoded as explicit repeats (the
  // rest, past the repeat bound, are a counted gap). Cumulative for its life.
  [[nodiscard]] virtual uint64_t repeatedProgramFrames() const { return 0; }

  // #1684 diagnostic: the longest time the encode thread spent opening a Program
  // texture or switching its input stage, in ms (never the wait for the producer);
  // -1 when the implementation cannot say.
  // An input stage for a new size is built off the encode thread, so a canvas
  // change does not hold the encode thread for a frame.
  [[nodiscard]] virtual double longestInputStepMs() const { return -1; }

  // #1684 / #538: true when this encoder keeps ONE delivery grid for its session
  // (ProgramGridClock from GpuVideoEncoderFrame::deliveryTimeline100ns) and folds
  // its offset into the pictures' frame numbers: repeats for a forward grid move,
  // absorbed pictures for a move back. Every destination sharing it gets the same
  // continuous encoded grid; a destination then adds only the CONSTANT
  // slotsSinceAnchor(gridAnchorK100ns(), its audio anchor K) at its mux, never a
  // per-frame correction. False: the sender keeps the #538 per-frame PTS shift.
  [[nodiscard]] virtual bool appliesGridSlotOffset() const { return false; }

  // #1684 / #538: the session grid's anchor K (100 ns), once it has one.
  [[nodiscard]] virtual std::optional<int64_t> gridAnchorK100ns() const { return std::nullopt; }

  // #1684 / #538: pictures not encoded because their slot was already encoded
  // after the delivery grid moved back (counted, never silent). Cumulative.
  [[nodiscard]] virtual uint64_t absorbedProgramFrames() const { return 0; }

  // #1679: Program pictures this encoder has taken in (copied from the
  // compositor's encoder texture into its own input), cumulative for its life;
  // -1 when the implementation cannot say (the sender then counts the textures
  // it submitted). The stream's "no Program picture" alert is about this flow,
  // never the encoded size: a black Program encodes tiny and is a real picture.
  [[nodiscard]] virtual int64_t programPicturesTaken() const { return -1; }
};

// ---------------------------------------------------------------------------
// Pure path-selection policy: GPU-direct vs the CPU-pipe fallback. Kept pure
// and header-only (the CaptureReaderStallPolicy / DeviceLossPolicy shape) so it
// is unit-tested without a GPU. The decision is made ONCE at stream start.
// ---------------------------------------------------------------------------

struct GpuEncodePathInputs {
  bool hardwareEncoderAvailable = false;  // a hardware encoder MFT exists for the profile
  bool sessionAvailable = false;          // EncoderCapacityProbe has a free session
  bool forcedOffByEnv = false;            // COREVIDEO_GPU_ENCODE=0
  bool platformSupported = false;         // a GpuVideoEncoder impl exists on this platform
};

enum class GpuEncodePath {
  GpuDirect,
  CpuFallback,
};

struct GpuEncodePathPolicy {
  [[nodiscard]] static GpuEncodePath choose(const GpuEncodePathInputs& in) {
    if (in.platformSupported && !in.forcedOffByEnv && in.hardwareEncoderAvailable &&
        in.sessionAvailable) {
      return GpuEncodePath::GpuDirect;
    }
    return GpuEncodePath::CpuFallback;
  }

  // Names the FIRST blocker (platform -> env -> hardware -> session), so a log
  // line / support bundle says exactly why a machine is on the CPU fallback.
  [[nodiscard]] static const char* reason(const GpuEncodePathInputs& in) {
    if (!in.platformSupported) return "platform-unsupported";
    if (in.forcedOffByEnv) return "forced-off-by-env";
    if (!in.hardwareEncoderAvailable) return "no-hardware-encoder";
    if (!in.sessionAvailable) return "no-free-encoder-session";
    return "gpu-direct";
  }
};

// The stream sender's start-time decision. It folds two sender-specific gates
// into the base policy, applied ONLY when the base policy already allows
// GPU-direct so the most specific base blocker (no hardware, no session, env
// off) keeps precedence in the reason. `codec` is the codec ACTUALLY SENT
// (resolved through RtmpCompatibility) and `codecHasGpuEncoder` is what the
// capacity probe says about that codec on this machine — since 2026-09-20 every
// shipped codec (h264/hevc/av1) can take this path, so a codec with no hardware
// encoder reports the same "no-hardware-encoder" as no hardware at all (the old
// "codec-not-h264" is retired). The compositor must also be exporting the
// dedicated encoder texture on the frame that starts the process (otherwise the
// encoder has nothing to open and the bitstream-mode muxer would stall).
[[nodiscard]] inline GpuEncodePath chooseStreamEncodePath(const GpuEncodePathInputs& base,
                                                          std::string_view codec,
                                                          bool codecHasGpuEncoder,
                                                          bool frameHasEncoderTexture,
                                                          const char** reason) {
  (void)codec;  // carried for logging/diagnostics by callers; the decision is the two bools
  if (GpuEncodePathPolicy::choose(base) == GpuEncodePath::CpuFallback) {
    if (reason) *reason = GpuEncodePathPolicy::reason(base);
    return GpuEncodePath::CpuFallback;
  }
  if (!codecHasGpuEncoder) {
    if (reason) *reason = "no-hardware-encoder";
    return GpuEncodePath::CpuFallback;
  }
  if (!frameHasEncoderTexture) {
    if (reason) *reason = "no-encoder-texture";
    return GpuEncodePath::CpuFallback;
  }
  if (reason) *reason = "gpu-direct";
  return GpuEncodePath::GpuDirect;
}

}  // namespace corevideo::modules
