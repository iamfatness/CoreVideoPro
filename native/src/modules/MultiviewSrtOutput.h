#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "modules/GpuVideoEncoder.h"
#include "modules/MultiviewEncodeHub.h"
#include "modules/MultiviewEncodeTap.h"
#include "modules/MultiviewOutputPolicy.h"

// REMOTE MULTIVIEW SPIKE: set-multiview-output {enabled, url, bitrateKbps, fps}.
// See docs/reference/remote-multiview-spike.md for the measurements.
//
// The multiview the WinUI shell presents is exported a SECOND time, through a
// dedicated D3DDecoupledExport (the compositor side, D3D11CompositorAdapter),
// only while this output is enabled and only at the output's fps. This class
// then owns, on its own threads and never under coreMutex or on the render
// thread:
//   - a consumer of the ONE multiview hardware encode (MultiviewEncodeHub:
//     Media Foundation H.264, low-latency, no B-frames, 1 s GOP), which the
//     WHIP publisher (set-remote-video-output) shares instead of taking a
//     second NVENC session;
//   - one FFmpeg child that only muxes the Annex-B bitstream into MPEG-TS and
//     sends it over SRT (the shipping SRT egress transport);
//   - a bounded writer queue between them that drops to the next keyframe
//     when FFmpeg or the network falls behind, and counts it.
// Nothing restarts silently: a failure parks the output in state "failed" with
// a reason and a sentence, logged as [multiview-output], until the next
// set-multiview-output.

namespace corevideo::modules {

struct MultiviewOutputStatus {
  bool enabled = false;
  std::string state = "off";  // off | starting | live | failed
  // While starting: what it is waiting for ("waiting-for-multiview-picture").
  std::string waitingFor;
  std::string reason;         // stable id of the last failure ("" when none)
  std::string error;          // the sentence for that failure
  std::string url;            // redacted
  std::string codec = "h264";
  int width = 0;
  int height = 0;
  int sourceWidth = 0;
  int sourceHeight = 0;
  int fps = 0;
  int bitrateKbps = 0;
  // Measured over the last ~1 s window.
  double fpsOut = 0;
  double kbpsOut = 0;
  // Render-side submit of a multiview picture -> its H.264 access unit out of
  // the hardware encoder (export hop + BGRA->NV12 + encode). Last window.
  double encodeMsAvg = 0;
  double encodeMsP95 = 0;
  double encodeMsMax = 0;
  bool stalled = false;  // live, but no access unit for over 2 s
  uint64_t framesEncoded = 0;
  uint64_t bytesSent = 0;
  // Drops, each counted where it happens; never waited for.
  uint64_t passes = 0;          // multiview passes rendered while enabled
  std::string exporter;         // unknown | none | not-drawing | drawing (MultiviewEncodeHubStatus)
  std::string exporterReason;   // why nothing exports the multiview, when none
  uint64_t submitted = 0;       // passes handed to the encoder export
  uint64_t submitRefused = 0;   // encoder export had no free slot
  uint64_t unreadReplaced = 0;  // a picture replaced before the encoder read it
  uint64_t muxDropped = 0;      // access units dropped by the writer queue
  // Hardware encode sessions.
  unsigned liveGpuEncoders = 0;  // GPU output encoders running in this process
  bool recordingActive = false;  // a recording (Program + ISOs) is live
  int probeSessionCeiling = -1;  // EncoderCapacityProbe ceiling for this size/rate, -1 unknown
  std::string probeStatus;
  int sharedConsumers = 0;  // consumers of the one multiview encode (SRT + WHIP)
  std::string muxerLog;
  unsigned long muxerProcessId = 0;
  int64_t startedAtSteadyMs = 0;
};

struct MultiviewSrtOutputOptions {
  // Test seam: the muxer's argv, argv[0] being the executable. Default: FFmpeg
  // (resolveOutputFfmpegExecutable) with buildMultiviewSrtMuxArgv.
  std::function<std::vector<std::string>(const std::string& url, int fps)> muxerCommand;
  // Where muxer logs are written and old ones cleaned; default: the temp folder.
  std::string logDirectory;
};

class MultiviewSrtOutput {
 public:
  using EncoderFactory = std::function<std::unique_ptr<GpuVideoEncoder>()>;

  // A private hub: `factory` defaults to the Media Foundation hardware encoder
  // (null on platforms without one, which fails the start loudly).
  explicit MultiviewSrtOutput(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory = {},
                              MultiviewSrtOutputOptions options = {});
  // The core's shared hub: one encode for this output and the WHIP publisher.
  explicit MultiviewSrtOutput(std::shared_ptr<MultiviewEncodeHub> hub, MultiviewSrtOutputOptions options = {});
  ~MultiviewSrtOutput();
  MultiviewSrtOutput(const MultiviewSrtOutput&) = delete;
  MultiviewSrtOutput& operator=(const MultiviewSrtOutput&) = delete;

  // Any thread. Validates and hands the request to the worker; never waits for
  // the encoder or FFmpeg. An invalid request changes nothing.
  MultiviewOutputValidation configure(const MultiviewOutputRequest& request);

  // Any thread; a copy under a leaf mutex.
  [[nodiscard]] MultiviewOutputStatus status() const;

  [[nodiscard]] const std::shared_ptr<MultiviewEncodeTap>& tap() const { return tap_; }

 private:
  struct Impl;
  std::shared_ptr<MultiviewEncodeHub> hub_;
  std::shared_ptr<MultiviewEncodeTap> tap_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace corevideo::modules
