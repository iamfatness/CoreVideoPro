#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "modules/GpuVideoEncoder.h"
#include "modules/MultiviewEncodeTap.h"

// ONE hardware encode of the multiview, shared by every remote consumer
// (docs/reference/remote-video-whip.md, "Shared encode").
//
// Encoder sessions are the scarce resource on a show machine (the NVIDIA driver
// gives 12; Program recording + 8 ISOs + a stream + the multiview = 11), so the
// SRT output (set-multiview-output) and the WHIP publisher
// (set-remote-video-output) never take two. The hub owns the compositor tap,
// the one GpuVideoEncoder and the submit -> bitstream latency measurement, and
// fans every access unit out to its consumers.
//
// Profile when several consumers are attached: the largest size, the highest
// fps, the shortest GOP and the LOWEST bitrate any of them currently wants (the
// WHIP congestion controller can only pull the shared encode down, never push
// an SRT viewer above what it asked for). A size, fps or GOP change restarts the
// encoder (one IDR gap for every consumer); a bitrate change is applied live
// when the encoder supports it.
//
// Threads: attach/detach/setBitrate/requestKeyframe/status are callable from
// any thread and never wait for the encoder. onUnit runs on the encoder's
// thread and must copy what it keeps and return at once. onFailure runs on the
// hub's worker. Failures are loud and park the hub in "failed" until the set of
// consumers changes: no-multiview-picture, multiview-export-failed (the
// compositor gave up creating its encoder export), no-hardware-encoder,
// no-free-encoder-session, encoder-unhealthy (device loss, or a shared texture
// of the wrong size). Each encoder start is a new tap session
// (MultiviewEncodeTap::beginSession), so drop counters are per session.

namespace corevideo::modules {

struct MultiviewEncodeProfile {
  int width = 1920;
  int height = 1080;
  int fps = 30;
  int bitrateKbps = 4000;
  double gopSeconds = 1.0;
  // How long the hub waits for the compositor's first multiview picture before
  // failing no-multiview-picture; negative = forever (the startup path, which
  // logs every 10 s). Merged: forever if any consumer waits forever, else the
  // longest. Not part of the encode itself, so it never restarts the encoder.
  int pictureWaitMs = 3000;
};

struct MultiviewEncodedUnit {
  const GpuEncodedChunk* chunk = nullptr;
  int64_t sequence = -1;          // the compositor's multiview encode sequence
  int64_t contentSteadyNs = 0;    // steady time the compositor submitted that pass
  bool contentTimeMeasured = false;  // false: estimated (ring miss)
  int fps = 0;                    // the encode's fps
};

struct MultiviewEncodeHubStatus {
  std::string state = "off";  // off | starting | running | failed
  std::string waitingFor;     // "multiview-picture" while waiting for the compositor
  std::string reason;
  std::string error;
  MultiviewEncodeProfile active;
  int sourceWidth = 0;
  int sourceHeight = 0;
  int consumers = 0;
  std::vector<std::string> consumerNames;
  double encodeMsAvg = 0, encodeMsP95 = 0, encodeMsMax = 0;  // last ~1 s window
  double fpsOut = 0;
  uint64_t framesEncoded = 0;
  uint64_t bytesEncoded = 0;
  uint64_t keyframeRequests = 0;
  uint64_t keyframesForced = 0;
  uint64_t bitrateChanges = 0;
  uint64_t bitrateChangesRefused = 0;
  uint64_t restarts = 0;
  int64_t lastUnitSteadyMs = 0;
  // Compositor side (MultiviewEncodeTap).
  uint64_t passes = 0, submitted = 0, submitRefused = 0, unreadReplaced = 0;
  // Hardware sessions.
  unsigned liveGpuEncoders = 0;
  bool recordingActive = false;
  int probeSessionCeiling = -1;
  std::string probeStatus;
};

class MultiviewEncodeHub {
 public:
  using EncoderFactory = std::function<std::unique_ptr<GpuVideoEncoder>()>;
  struct Consumer {
    std::string name;
    MultiviewEncodeProfile profile;
    std::function<void(const MultiviewEncodedUnit&)> onUnit;
    std::function<void(const std::string& reason, const std::string& sentence)> onFailure;
  };

  explicit MultiviewEncodeHub(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory = {});
  ~MultiviewEncodeHub();
  MultiviewEncodeHub(const MultiviewEncodeHub&) = delete;
  MultiviewEncodeHub& operator=(const MultiviewEncodeHub&) = delete;

  [[nodiscard]] uint64_t attach(Consumer consumer);
  // After detach returns, the consumer's onUnit is not running and never runs
  // again. Never call it from inside that consumer's onUnit.
  void detach(uint64_t id);
  void setBitrate(uint64_t id, int kbps);
  // Ask for an IDR on the next picture. Rate-limited to one per 250 ms so a
  // burst of PLIs from several receivers costs one keyframe.
  void requestKeyframe();

  [[nodiscard]] MultiviewEncodeHubStatus status() const;
  [[nodiscard]] const std::shared_ptr<MultiviewEncodeTap>& tap() const { return tap_; }

  // Pure: the shared profile for a set of consumer profiles.
  [[nodiscard]] static MultiviewEncodeProfile mergeProfiles(const std::vector<MultiviewEncodeProfile>& profiles);

 private:
  struct Impl;
  std::shared_ptr<MultiviewEncodeTap> tap_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace corevideo::modules
