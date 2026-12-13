#pragma once

#include "modules/Interfaces.h"
#include "modules/ZoomActiveSpeakerDirector.h"
#include "modules/ZoomEngineClient.h"
#include "modules/ZoomSubscriptionSdkEvidence.h"
#include "rpc/Json.h"

#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace corevideo::modules {

struct ZoomEngineSubscriptionStats {
  std::string sourceUuid;
  std::string participantId;
  std::uint64_t sourceGeneration = 0;
  std::string kind;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t framesReceived = 0;
  // Decoded frames observed by the core, per NEW frameId — unlike
  // framesReceived, which mirrors the engine's IPC "frame" event and in
  // production fires only on the first frame, a dimension change, and every
  // 30th frame thereafter (~1/s at 30fps), not per decoded frame.
  std::uint32_t framesIngested = 0;
  std::uint32_t audioPacketsReceived = 0;
  std::uint32_t lastFrameId = 0;
  std::uint32_t staleFrameCount = 0;
  std::uint32_t malformedFrameCount = 0;
  double firstFrameAtMs = -1.0;
  double lastFrameAtMs = -1.0;
  double firstFrameDelayMs = -1.0;
  double lastFrameAgeMs = -1.0;
  bool frameFresh = false;
};

// The measured average delivery fps for a subscription, since its first
// frame: (framesIngested - 1) intervals over the elapsed wall time between
// the first and most recent frame. Deliberately reads framesIngested, NOT
// framesReceived — framesReceived mirrors the engine's IPC "frame" event,
// which in production fires only on the first frame, a dimension change,
// and every 30th frame thereafter (~1/s), not per decoded frame; that would
// under-report a 60fps feed as ~1-2fps. Requires at least two frames and
// forward progress in time; otherwise there is no interval to measure, so
// this reports 0 rather than a constant placeholder (spine snapshot Task 4).
inline int measuredDeliveredFps(const ZoomEngineSubscriptionStats& stats) {
  if (stats.framesIngested >= 2 && stats.lastFrameAtMs > stats.firstFrameAtMs) {
    return static_cast<int>(std::lround((stats.framesIngested - 1) * 1000.0 /
                                         (stats.lastFrameAtMs - stats.firstFrameAtMs)));
  }
  return 0;
}

struct ZoomEngineRuntimeSnapshot {
  std::string meetingState = "idle";
  std::string activeSpeakerId;
  std::string screenShareParticipantId;
  std::uint64_t meetingGeneration = 0;
  std::uint64_t rosterRevision = 0;
  std::vector<ZoomEngineParticipant> participants;
  std::vector<ZoomEngineSubscriptionStats> subscriptions;
  std::vector<std::string> events;
  std::vector<std::string> warnings;
  // Engine-reported raw-media state (raw_media_status events). True only after
  // the engine confirmed StartRawRecording; false after stop_raw_media
  // completed (StopRawRecording + unsubscribe_all) or on leave/reset. The
  // Capture UI reflects THIS, not the last command we sent.
  bool rawMediaActive = false;
};

using ZoomParticipantDisplayNames = std::map<std::string, std::string>;

class ZoomEngineRuntimeState {
 public:
  void apply(const ZoomEngineEvent& event);
  void apply(const ZoomEngineEvent& event, std::uint64_t nowMs);
  void applySpeakerControl(const rpc::Json& request, std::uint64_t nowMs);
  rpc::Json speakerControlStatus() const;
  void advanceActiveSpeaker(std::uint64_t nowMs);
  // #478 R1: restrict speaker direction to the shell's source set (see
  // ZoomActiveSpeakerDirector). `active == false` lifts the restriction.
  void setSpeakerSources(bool active, std::vector<std::uint32_t> sourceParticipantIds,
                         std::uint64_t nowMs);
  void setSpeakerExclusions(std::vector<std::uint32_t> excludedParticipantIds,
                            std::uint64_t nowMs);
  void reset();
  [[nodiscard]] static bool isJoinFailure(const ZoomEngineEvent& event);
  // A join the core already retired as timed out can still get the SDK's real
  // verdict a moment later (Mac 1.0.0, 2026-11-15: meeting_failed 504 landed
  // just after "Timed out waiting for Zoom meeting join result."). The later
  // truth REPLACES the timeout text. Returns false (and changes nothing) for
  // any event that is not a join/auth failure.
  bool applyLateJoinFailure(const ZoomEngineEvent& event);
  [[nodiscard]] static bool isJoinTimeoutWarning(const std::string& warning);

  [[nodiscard]] ZoomEngineRuntimeSnapshot snapshot() const;
  [[nodiscard]] rpc::Json subscriptionSdkEvidence() const { return sdkEvidence_.json(); }
  [[nodiscard]] std::vector<ZoomEngineParticipant> floorParticipants() const;
  // Immutable names from the last accepted roster, safe to read during ISO setup.
  [[nodiscard]] std::shared_ptr<const ZoomParticipantDisplayNames> participantDisplayNames() const;
  // #1037: O(1) roster-change detection (snapshot() copies these verbatim).
  [[nodiscard]] std::uint64_t meetingGeneration() const { return meetingGeneration_; }
  // O(1) phase read for Comms gating (snapshot() copies the roster).
  [[nodiscard]] const std::string& meetingState() const { return meetingState_; }
  [[nodiscard]] std::uint64_t rosterRevision() const { return rosterRevision_; }
  [[nodiscard]] bool hasAuthoritativeRoster() const { return authoritativeRoster_; }
  // #1030: the roster's SDK ids only (no participant copies).
  [[nodiscard]] std::vector<std::uint32_t> participantIds() const {
    std::vector<std::uint32_t> ids;
    ids.reserve(participants_.size());
    for (const auto& entry : participants_) ids.push_back(entry.first);
    return ids;
  }
  [[nodiscard]] bool sdkAuthenticated() const { return sdkAuthenticated_; }
  // A synthetic join (sdkJwt "synthetic", no Zoom sign-in) is accepted only from an engine whose auth_ok says it is
  // the synthetic engine; any other auth_ok is an authentication failure (#1426 Task 8 fix round 2).
  void requireSyntheticEngine(bool required) { requireSyntheticEngine_ = required; }
  // The DIRECTED speaker (the director's choice, not Zoom's raw event), "" when none.
  [[nodiscard]] std::string directedSpeakerIdString() const {
    return activeSpeakerId_ == 0 ? std::string{} : std::to_string(activeSpeakerId_);
  }
  // Roster membership without projecting the whole snapshot. Tells a dropped
  // subscription apart from a departed participant.
  [[nodiscard]] bool hasParticipant(std::uint32_t participantId) const {
    return participants_.find(participantId) != participants_.end();
  }
  [[nodiscard]] std::uint64_t sourceGenerationForParticipant(std::uint32_t participantId) const {
    const auto it = participants_.find(participantId);
    return it == participants_.end() ? 0 : it->second.sourceGeneration;
  }
  // Camera state from the engine roster. Tells a video subscription dropped
  // because the camera went off apart from one the operator un-routed.
  [[nodiscard]] bool participantHasVideo(std::uint32_t participantId) const {
    const auto found = participants_.find(participantId);
    return found != participants_.end() && found->second.hasVideo;
  }
  // C03: the participant the engine reports as sharing (roster
  // is_sharing_screen; both engines keep one active sharer), or 0.
  [[nodiscard]] std::uint32_t sharingParticipantId() const {
    for (const auto& [id, participant] : participants_)
      if (participant.isSharingScreen) return id;
    return 0;
  }
  // C03: the engine share generation the accepted roster's is_sharing_screen
  // describes (0 = the engine sends none).
  [[nodiscard]] std::uint64_t sharingGeneration() const { return shareGeneration_; }
  [[nodiscard]] rpc::Json::Array participantsJson() const;
  [[nodiscard]] std::vector<VideoFrame> pollCompositorVideoFrames(int64_t timestampMs) const;
  [[nodiscard]] std::vector<AudioFrame> pollCompositorAudioFrames(int64_t timestampMs) const;
  void recordFrameIngestSuccess(const std::string& sourceUuid,
                                std::uint32_t participantId,
                                std::uint32_t width,
                                std::uint32_t height,
                                std::uint32_t frameId,
                                double observedAtMs,
                                std::uint64_t sourceGeneration = 0);
  void recordFrameIngestFailure(const std::string& sourceUuid,
                                std::uint32_t participantId,
                                const std::string& reason);
  void refreshFrameFreshness(double nowMs, double staleAfterMs);

 private:
  ZoomSubscriptionSdkEvidence sdkEvidence_;
  void clearMeetingRoster();
  void addWarning(const std::string& warning);
  void refreshSpeakerFrameReadiness();

  std::string meetingState_ = "idle";
  bool authoritativeRoster_ = false;
  // Both helpers advance meeting_generation when they attach a roster after
  // admission. Higher revisions from the previous attachment are still stale.
  bool awaitingReadmissionRoster_ = false;
  bool sdkAuthenticated_ = false;
  bool requireSyntheticEngine_ = false;
  bool rawMediaActive_ = false;
  std::uint32_t activeSpeakerId_ = 0;
  std::uint32_t screenShareParticipantId_ = 0;
  std::uint64_t shareGeneration_ = 0;
  std::map<std::uint32_t, ZoomEngineParticipant> participants_;
  std::shared_ptr<const ZoomParticipantDisplayNames> participantDisplayNames_;
  std::uint64_t nextSourceGeneration_ = 0;
  std::uint64_t meetingGeneration_ = 0;
  std::uint64_t rosterRevision_ = 0;
  std::map<std::string, ZoomEngineSubscriptionStats> subscriptionStats_;
  std::vector<std::string> events_;
  std::vector<std::string> warnings_;
  void refreshSpeakerExclusions();
  std::vector<uint32_t> policySpeakerExclusions_;
  std::map<uint32_t, uint64_t> operatorSpeakerExclusions_;
  ZoomActiveSpeakerDirector speakerDirector_;
  std::uint64_t speakerRequest_ = 0;
  std::uint64_t heldSourceGeneration_ = 0;
  std::string speakerControlError_;
};

}  // namespace corevideo::modules
