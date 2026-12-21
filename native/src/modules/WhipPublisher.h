#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "modules/MultiviewEncodeHub.h"
#include "modules/RemoteAudioTap.h"
#include "modules/WhipHttpClient.h"
#include "modules/WhipPolicy.h"

// CVP Remote, Phase C step 10: the production video path to remote TD/A1
// browsers (docs/reference/remote-video-whip.md).
//
// set-remote-video-output {enabled, whipUrl, bearerToken?, fps, videoKbps,
// tracks} publishes ONE WebRTC PeerConnection over WHIP (RFC 9725) with up to
// three tracks:
//   - "multiview": H.264 from the shared multiview encode (MultiviewEncodeHub,
//     the #1473 low-latency NVENC session), RFC 6184 packetized, SPS/PPS on
//     every IDR, IDR on PLI/FIR, NACK retransmission;
//   - "pgm-audio": Opus 48 kHz stereo of the Program mix, lip-synced with the
//     multiview through one steady-clock media clock and RTCP sender reports
//     (RemoteMediaClock.h);
//   - "monitor-audio": Opus of what the A1 monitor bus carries (read-only tap).
//
// Never blocks the render or audio threads: the compositor side is the hub's
// decoupled export, the audio side is a wait-free ring (RemoteAudioTap.h), and
// both drop and count when this publisher falls behind. Signalling and media
// run on this class's own threads. Failures are loud and named; network loss
// reconnects with backoff; a refused request (4xx) parks in "failed".

namespace corevideo::modules {

struct RemoteVideoOutputStatus {
  // The set-remote-video-output revision this status describes (the accepted
  // reply's requestRevision): the shell trusts a failure only once the status
  // has caught up with its request, never an older one.
  uint64_t revision = 0;
  // Parked failed and isRetryableParkedReason(reason): the shell retries it.
  bool retryable = false;
  bool enabled = false;
  bool webrtcAvailable = false;
  std::string state = "off";  // off | starting | connecting | live | reconnecting | failed
  std::string reason;         // stable id of the current/last failure
  std::string error;          // its sentence
  std::string whipUrl;        // redacted
  std::string sessionUrl;     // redacted WHIP session (Location)
  bool bearerTokenSet = false;
  int fps = 0;
  int videoKbps = 0;   // configured ceiling
  int targetKbps = 0;  // congestion controller's current target
  std::vector<std::string> tracks;
  std::string pcState;   // libdatachannel PeerConnection state
  std::string iceState;
  // Measured over the last ~1 s.
  double videoKbpsOut = 0;
  double audioKbpsOut = 0;  // both Opus tracks
  double videoFpsOut = 0;
  double rttMs = -1;           // from receiver reports; -1 = none yet
  double packetLossPct = -1;   // receiver-reported fraction lost, last report; -1 = none
  int64_t cumulativeLost = -1;
  uint64_t nackCount = 0;        // NACK FCI entries received
  uint64_t nackLostPackets = 0;  // packets those NACKs asked for
  uint64_t pliCount = 0;
  uint64_t firCount = 0;
  int64_t rembKbps = -1;
  uint64_t keyframeRequests = 0;  // PLI/FIR + joins + recoveries, before the hub's rate limit
  // Shared encode (hub).
  double encodeMsAvg = 0, encodeMsP95 = 0, encodeMsMax = 0;
  unsigned liveGpuEncoders = 0;
  int sharedEncodeConsumers = 0;
  // True when the multiview encode is shared with another output (identical
  // profile): congestion control is then inactive and WHIP stays at the shared rate.
  bool sharedEncode = false;
  bool recordingActive = false;
  int probeSessionCeiling = -1;
  uint64_t bitrateChangesRefused = 0;
  // Sent.
  uint64_t videoFramesSent = 0;
  uint64_t programAudioFramesSent = 0;
  uint64_t monitorAudioFramesSent = 0;
  // Dropped, each where it happens; nothing upstream ever waits.
  uint64_t droppedVideoQueueOverflow = 0;  // media thread behind: dropped to the next IDR
  uint64_t droppedVideoWaitingForIdr = 0;  // after a join/overflow, until the IDR
  uint64_t droppedVideoNotConnected = 0;
  uint64_t droppedVideoSendFailed = 0;
  uint64_t droppedAudioRingFull = 0;       // audio worker found the tap ring full
  uint64_t droppedAudioNotConnected = 0;
  uint64_t droppedAudioBadFormat = 0;      // a tap block not at 48 kHz
  uint64_t droppedAudioTrackClosed = 0;    // a paced frame came due while its track was not open
  uint64_t droppedAudioPacerOverflow = 0;  // the pacer's pool was full: its oldest frame dropped
  uint64_t droppedAudioPacerRefused = 0;   // an encoded frame larger than any Opus packet
  uint64_t droppedAudioSendFailed = 0;     // sendFrame threw
  uint64_t droppedTestLoss = 0;            // in-process loss injection (harness only)
  double encoderCallbackMaxUs = 0;         // worst time the hub's encoder thread spent in this consumer
  // Reconnects.
  uint64_t connects = 0;
  uint64_t reconnects = 0;
  int64_t nextRetryInMs = 0;
  int64_t connectMs = 0;  // last POST -> connected
};

struct WhipPublisherOptions {
  std::shared_ptr<MultiviewEncodeHub> hub;         // required for the multiview track
  std::shared_ptr<RemoteAudioTaps> audioTaps;      // required for the audio tracks
  std::function<std::unique_ptr<IWhipHttpClient>()> httpFactory;  // default: platform client
  std::function<void(const std::string&)> log;     // default: nativeLogf
  // In-process loss injection (the harness and tests only; never set by the
  // RPC): drop this fraction of outgoing RTP media packets after NACK storage,
  // so retransmissions answer the receiver's NACKs.
  double testOutgoingLossFraction = 0;
  int connectTimeoutMs = 10000;
  int gatherTimeoutMs = 3000;
};

class WhipPublisher {
 public:
  explicit WhipPublisher(WhipPublisherOptions options);
  ~WhipPublisher();
  WhipPublisher(const WhipPublisher&) = delete;
  WhipPublisher& operator=(const WhipPublisher&) = delete;

  // Any thread; never waits for the network. Invalid requests change nothing.
  RemoteVideoValidation configure(const RemoteVideoOutputRequest& request);
  [[nodiscard]] RemoteVideoOutputStatus status() const;

  // True when this build carries libdatachannel + libopus.
  [[nodiscard]] static bool available();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace corevideo::modules
