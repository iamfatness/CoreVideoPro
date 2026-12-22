#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "modules/GpuVideoEncoder.h"
#include "modules/MultiviewEncodeTap.h"

// The multiview's hardware encode sessions, shared WITHOUT side effects by the
// remote consumers (docs/reference/remote-video-whip.md, "Shared encode").
//
// DESIGN RULE (2026-12-19): one output never degrades another.
//  - Consumers share an encoder only when their profiles are IDENTICAL (size,
//    fps, bitrate, GOP; every multiview encode is low-latency). Joining a
//    running session only asks it for an IDR.
//  - A different profile gets its OWN session on its own lane: the compositor
//    keeps one encoder export per lane (a keyed mutex has one consumer), so the
//    sessions never share a texture either.
//  - With no free lane, the NEWCOMER fails loudly (no-free-encoder-session);
//    running consumers are untouched. Nothing restarts a running session
//    because another consumer attached or detached.
//  - A bitrate change (WHIP congestion control) applies only to a session the
//    caller owns alone; on a shared session it is refused and the caller stays
//    at the shared rate. A session whose rate was changed is no longer joinable
//    at its original profile, so a later consumer gets its own lane.
//  - Failures are scoped to the session that failed: only its consumers hear
//    them (no-multiview-exporter, no-multiview-picture, multiview-export-failed, no-hardware-encoder,
//    no-free-encoder-session, encoder-unhealthy). A failed session holds its
//    lane until its consumers detach.
//
// Threads: every public call is any-thread and never waits for an encoder.
// onUnit runs on the session's encoder thread and must copy and return at once;
// onFailure runs on the hub's worker. After detach() returns, neither callback
// is running or will run again for that consumer. Never call detach() from
// inside the consumer's own callback.

namespace corevideo::modules {

struct MultiviewEncodeProfile {
  int width = 1920;
  int height = 1080;
  int fps = 30;
  int bitrateKbps = 4000;
  double gopSeconds = 1.0;
  // How long a NEW session waits for the compositor's first multiview picture
  // before failing no-multiview-picture; negative = forever (the startup paths,
  // logged every 10 s). Not part of the encode identity.
  int pictureWaitMs = 3000;
};

// The encode identity: equal profiles share a session.
[[nodiscard]] inline bool sameMultiviewEncode(const MultiviewEncodeProfile& a, const MultiviewEncodeProfile& b) {
  return a.width == b.width && a.height == b.height && a.fps == b.fps && a.bitrateKbps == b.bitrateKbps &&
         a.gopSeconds == b.gopSeconds;
}

struct MultiviewEncodedUnit {
  const GpuEncodedChunk* chunk = nullptr;
  int64_t sequence = -1;             // the compositor's multiview encode sequence (this lane)
  int64_t contentSteadyNs = 0;       // steady time the compositor submitted that pass
  bool contentTimeMeasured = false;  // false: estimated (ring miss)
  int fps = 0;                       // the session's encode fps
  uint64_t encoderGeneration = 0;    // changes whenever this consumer's encoder (re)starts
};

struct MultiviewEncodeHubStatus {
  std::string state = "off";  // off | starting | running | failed
  std::string waitingFor;     // "multiview-picture" while waiting for the compositor
  std::string reason;
  std::string error;
  MultiviewEncodeProfile active;  // the session's profile, bitrate as currently applied
  int lane = -1;
  int sourceWidth = 0;
  int sourceHeight = 0;
  int consumers = 0;              // consumers of THIS session (status(): all)
  std::vector<std::string> consumerNames;
  double encodeMsAvg = 0, encodeMsP95 = 0, encodeMsMax = 0;  // last ~1 s window
  double fpsOut = 0;
  uint64_t framesEncoded = 0;
  uint64_t bytesEncoded = 0;
  uint64_t keyframeRequests = 0;
  uint64_t keyframesForced = 0;
  uint64_t bitrateChanges = 0;
  uint64_t bitrateChangesRefused = 0;
  uint64_t restarts = 0;          // export-generation restarts of this session
  int64_t lastUnitSteadyMs = 0;
  uint64_t passes = 0, submitted = 0, submitRefused = 0, unreadReplaced = 0;
  // Who draws the multiview for this session's encoder export: unknown | none |
  // not-drawing | drawing, with the reason when none (review of #1494).
  std::string exporter;
  std::string exporterReason;
  unsigned liveGpuEncoders = 0;   // GPU output encoders in this process (all outputs)
  bool recordingActive = false;
  int probeSessionCeiling = -1;
  std::string probeStatus;
  int lanesInUse = 0;
  int lanes = 0;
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

  // One lane.
  explicit MultiviewEncodeHub(std::shared_ptr<MultiviewEncodeTap> tap, EncoderFactory factory = {});
  // One lane per tap: the compositor's independent encoder exports.
  explicit MultiviewEncodeHub(std::vector<std::shared_ptr<MultiviewEncodeTap>> taps, EncoderFactory factory = {});
  ~MultiviewEncodeHub();
  MultiviewEncodeHub(const MultiviewEncodeHub&) = delete;
  MultiviewEncodeHub& operator=(const MultiviewEncodeHub&) = delete;

  [[nodiscard]] uint64_t attach(Consumer consumer);
  void detach(uint64_t id);
  // Live rate change for a session this consumer owns alone; false (and nothing
  // changes) when the session is shared or the consumer has none.
  [[nodiscard]] bool setBitrate(uint64_t id, int kbps);
  // An IDR on this consumer's session. Coalesced (a burst costs one IDR) and
  // spaced at least 250 ms apart, but never dropped: a request inside the
  // spacing, or before the encoder exists, is applied as soon as it may be.
  void requestKeyframe(uint64_t id);
  void requestKeyframe();  // every session

  [[nodiscard]] MultiviewEncodeHubStatus consumerStatus(uint64_t id) const;
  [[nodiscard]] MultiviewEncodeHubStatus status() const;  // summary over the lanes
  [[nodiscard]] const std::shared_ptr<MultiviewEncodeTap>& tap() const { return taps_.front(); }
  [[nodiscard]] int lanes() const { return static_cast<int>(taps_.size()); }

 private:
  struct Impl;
  std::vector<std::shared_ptr<MultiviewEncodeTap>> taps_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace corevideo::modules
