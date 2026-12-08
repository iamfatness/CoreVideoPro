#pragma once

#include "modules/ZoomEngineClient.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace corevideo::modules {

// Stabilizes Zoom's raw active-speaker events before they are allowed to drive
// Preview/Program routing. New candidates must remain eligible for sensitivityMs
// and the incumbent is guaranteed holdMs on air. The incumbent deliberately
// survives mute/video-off and short roster gaps: those are common during a real
// meeting and should not cut Program to black.
//
// SOURCES ONLY (#478, controller ruling R1, 2026-09-11). The shell subscribes
// video and audio only for SOURCES (routes, Tiles members of a scene on a bus,
// in-show wall slots, ISO guests — ZoomSourceSetPolicy.cs) and names them in the
// spine payload's `sourceParticipantIds`. The director then follows the talker
// only AMONG those sources. That is not a preference, it is what keeps the
// freshness gate below from deadlocking: a non-source never has a subscription,
// so it never has a fresh frame, so it could never be promoted — while the first
// talker of the meeting (vacancy fill, no freshness check) would sit on the
// directed slot for the whole show. A non-source who talks is simply ignored for
// direction; an incumbent that stops being a source is released. With no filter
// set (older shells, the stub) every roster participant stays eligible.
class ZoomActiveSpeakerDirector {
 public:
  void configure(std::uint32_t sensitivityMs, std::uint32_t holdMs,
                 bool requireVideo = true,
                 std::vector<std::uint32_t> excludedParticipantIds = {}) {
    sensitivityMs_ = sensitivityMs;
    holdMs_ = holdMs;
    requireVideo_ = requireVideo;
    setExcluded(std::move(excludedParticipantIds));
  }

  void setTiming(std::uint32_t sensitivityMs, std::uint32_t holdMs) {
    sensitivityMs_ = sensitivityMs;
    holdMs_ = holdMs;
  }

  bool holdGuest(std::uint32_t id, std::uint64_t nowMs) {
    if (!participantAllowed(id) || !participantFrameFresh(id)) return false;
    heldGuest_ = id;
    candidateSpeakerId_ = 0;
    candidateSinceMs_ = 0;
    promote(id, nowMs);
    return true;
  }

  void resumeFollowing() {
    heldGuest_ = 0;
    candidateSpeakerId_ = 0;
    candidateSinceMs_ = 0;
  }

  void releaseHold(std::uint64_t nowMs) {
    resumeFollowing();
    candidateSpeakerId_ = chooseCandidate(rawSpeakerId_);
    candidateSinceMs_ = nowMs;
    tick(nowMs);
  }

  std::uint32_t heldGuest() const { return heldGuest_; }
  std::uint32_t sensitivityMs() const { return sensitivityMs_; }
  std::uint32_t holdMs() const { return holdMs_; }
  std::uint32_t lastSpeakerId() const { return lastSpeakerId_; }
  std::uint32_t rawSpeakerId() const { return rawSpeakerId_; }

  void setExcluded(std::vector<std::uint32_t> excludedParticipantIds) {
    excludedParticipantIds.erase(
        std::remove(excludedParticipantIds.begin(), excludedParticipantIds.end(), 0),
        excludedParticipantIds.end());
    std::sort(excludedParticipantIds.begin(), excludedParticipantIds.end());
    excludedParticipantIds.erase(
        std::unique(excludedParticipantIds.begin(), excludedParticipantIds.end()),
        excludedParticipantIds.end());
    excludedParticipantIds_ = std::move(excludedParticipantIds);
  }

  // `active == false` lifts the filter (every roster participant eligible).
  void setSourceFilter(bool active, std::vector<std::uint32_t> sourceParticipantIds) {
    sourceFilterActive_ = active;
    std::sort(sourceParticipantIds.begin(), sourceParticipantIds.end());
    sourceParticipantIds.erase(
        std::unique(sourceParticipantIds.begin(), sourceParticipantIds.end()),
        sourceParticipantIds.end());
    sourceParticipantIds_ = std::move(sourceParticipantIds);
  }

  bool updateRoster(const std::vector<ZoomEngineParticipant>& roster,
                    std::uint32_t rawSpeakerId, std::uint64_t nowMs) {
    roster_ = roster;
    rawSpeakerId_ = rawSpeakerId;
    enforceIncumbent(nowMs);
    if (heldGuest_) return false;

    const auto candidate = chooseCandidate(rawSpeakerId);
    if (directedSpeakerId_ == 0) {
      return fillVacancy(candidate, nowMs);
    }
    if (candidate == 0 || candidate == directedSpeakerId_) {
      candidateSpeakerId_ = 0;
      candidateSinceMs_ = 0;
      return false;
    }
    if (candidate != candidateSpeakerId_) {
      candidateSpeakerId_ = candidate;
      candidateSinceMs_ = nowMs;
    }
    return tick(nowMs);
  }

  bool tick(std::uint64_t nowMs) {
    enforceIncumbent(nowMs);
    if (heldGuest_) return false;
    if (directedSpeakerId_ == 0) {
      return fillVacancy(chooseCandidate(rawSpeakerId_), nowMs);
    }
    if (!participantAllowed(candidateSpeakerId_) ||
        !participantFrameFresh(candidateSpeakerId_)) {
      return false;
    }
    const auto candidateAge = nowMs >= candidateSinceMs_ ? nowMs - candidateSinceMs_ : 0;
    const auto heldFor = nowMs >= lastSwitchMs_ ? nowMs - lastSwitchMs_ : 0;
    if (candidateAge < sensitivityMs_ || heldFor < holdMs_) {
      return false;
    }
    return promote(candidateSpeakerId_, nowMs);
  }

  void reset() {
    heldGuest_ = 0;
    lastSpeakerId_ = 0;
    roster_.clear();
    freshFrameParticipantIds_.clear();
    rawSpeakerId_ = 0;
    directedSpeakerId_ = 0;
    directedMissingSinceMs_ = 0;
    candidateSpeakerId_ = 0;
    candidateSinceMs_ = 0;
    lastSwitchMs_ = 0;
    sourceParticipantIds_.clear();
    sourceFilterActive_ = false;
    excludedParticipantIds_.clear();
  }

  [[nodiscard]] std::uint32_t directedSpeakerId() const { return directedSpeakerId_; }
  [[nodiscard]] std::uint32_t candidateSpeakerId() const { return candidateSpeakerId_; }
  [[nodiscard]] bool isExcluded(std::uint32_t id) const { return excluded(id); }

  void setFrameFresh(std::uint32_t id, bool fresh) {
    if (id == 0) {
      return;
    }
    const auto found = std::lower_bound(freshFrameParticipantIds_.begin(),
                                        freshFrameParticipantIds_.end(), id);
    if (fresh) {
      if (found == freshFrameParticipantIds_.end() || *found != id) {
        freshFrameParticipantIds_.insert(found, id);
      }
    } else if (found != freshFrameParticipantIds_.end() && *found == id) {
      freshFrameParticipantIds_.erase(found);
    }
  }

 private:
  static constexpr std::uint64_t kAbsenceGraceMs = 60'000;

  [[nodiscard]] bool excluded(std::uint32_t id) const {
    return std::binary_search(excludedParticipantIds_.begin(),
                              excludedParticipantIds_.end(), id);
  }

  [[nodiscard]] bool isSource(std::uint32_t id) const {
    return !sourceFilterActive_ ||
           std::binary_search(sourceParticipantIds_.begin(), sourceParticipantIds_.end(), id);
  }

  [[nodiscard]] bool inRoster(std::uint32_t id) const {
    return std::any_of(roster_.begin(), roster_.end(),
                       [id](const auto& participant) { return participant.id == id; });
  }

  [[nodiscard]] bool hostOrMe(std::uint32_t id) const {
    const auto found = std::find_if(roster_.begin(), roster_.end(),
                                    [id](const auto& participant) { return participant.id == id; });
    return found != roster_.end() && (found->isHost || found->isMe);
  }

  [[nodiscard]] bool participantAllowed(std::uint32_t id) const {
    if (id == 0 || excluded(id) || hostOrMe(id) || !isSource(id)) {
      return false;
    }
    const auto found = std::find_if(roster_.begin(), roster_.end(),
                                    [id](const auto& participant) { return participant.id == id; });
    return found != roster_.end() && !found->isMuted && (!requireVideo_ || found->hasVideo);
  }

  [[nodiscard]] bool participantFrameFresh(std::uint32_t id) const {
    return std::binary_search(freshFrameParticipantIds_.begin(),
                              freshFrameParticipantIds_.end(), id);
  }

  [[nodiscard]] std::uint32_t chooseCandidate(std::uint32_t rawSpeakerId) const {
    if (participantAllowed(rawSpeakerId)) {
      return rawSpeakerId;
    }
    const auto talking = std::find_if(roster_.begin(), roster_.end(), [this](const auto& participant) {
      return participant.isTalking && participantAllowed(participant.id);
    });
    if (talking != roster_.end()) return talking->id;
    // A host-only talk beat must not leave a vacancy while a guest already has
    // a content frame. Keep the last guest; otherwise cue a fresh guest source
    // rather than directing the host.
    // #1387 (owner rule 2026-12-07: "Hold the last active speaker who isn't the
    // host"): the incumbent is kept whatever their mute/camera/frame state. It
    // used to require them unmuted, on camera and fresh, so a guest who muted
    // or turned their camera off lost the spot to a DIFFERENT guest who never
    // spoke the moment the host talked. enforceIncumbent() already released an
    // excluded, host/me, non-source or long-absent incumbent before this runs.
    if (rawSpeakerId != 0 && (excluded(rawSpeakerId) || hostOrMe(rawSpeakerId))) {
      if (directedSpeakerId_ != 0) return directedSpeakerId_;
      const auto guest = std::find_if(roster_.begin(), roster_.end(), [this](const auto& participant) {
        return participantAllowed(participant.id) && participantFrameFresh(participant.id);
      });
      if (guest != roster_.end()) return guest->id;
    }
    return 0;
  }

  void enforceIncumbent(std::uint64_t nowMs) {
    if (heldGuest_ && !participantAllowed(heldGuest_)) resumeFollowing();
    if (directedSpeakerId_ == 0) {
      directedMissingSinceMs_ = 0;
      return;
    }
    if (excluded(directedSpeakerId_) || hostOrMe(directedSpeakerId_) || !isSource(directedSpeakerId_)) {
      directedSpeakerId_ = 0;
      directedMissingSinceMs_ = 0;
      return;
    }
    if (inRoster(directedSpeakerId_)) {
      directedMissingSinceMs_ = 0;
      return;
    }
    if (directedMissingSinceMs_ == 0) {
      directedMissingSinceMs_ = nowMs;
    } else if (nowMs >= directedMissingSinceMs_ &&
               nowMs - directedMissingSinceMs_ > kAbsenceGraceMs) {
      directedSpeakerId_ = 0;
      directedMissingSinceMs_ = 0;
    }
  }

  bool promote(std::uint32_t id, std::uint64_t nowMs) {
    if (id == 0 || id == directedSpeakerId_) {
      return false;
    }
    if (directedSpeakerId_) lastSpeakerId_ = directedSpeakerId_;
    directedSpeakerId_ = id;
    directedMissingSinceMs_ = 0;
    candidateSpeakerId_ = 0;
    candidateSinceMs_ = 0;
    lastSwitchMs_ = nowMs;
    return true;
  }

  bool fillVacancy(std::uint32_t candidate, std::uint64_t nowMs) {
    if (candidate != candidateSpeakerId_) {
      candidateSpeakerId_ = candidate;
      candidateSinceMs_ = candidate == 0 ? 0 : nowMs;
    }
    // Cold-start/finally-expired vacancy has no on-air speaker to protect.
    return promote(candidate, nowMs);
  }

  std::vector<ZoomEngineParticipant> roster_;
  std::vector<std::uint32_t> excludedParticipantIds_;
  std::vector<std::uint32_t> freshFrameParticipantIds_;
  std::vector<std::uint32_t> sourceParticipantIds_;
  bool sourceFilterActive_ = false;
  std::uint32_t heldGuest_ = 0;
  std::uint32_t lastSpeakerId_ = 0;
  std::uint32_t rawSpeakerId_ = 0;
  std::uint32_t directedSpeakerId_ = 0;
  std::uint32_t candidateSpeakerId_ = 0;
  std::uint64_t directedMissingSinceMs_ = 0;
  std::uint64_t candidateSinceMs_ = 0;
  std::uint64_t lastSwitchMs_ = 0;
  std::uint32_t sensitivityMs_ = 500;
  std::uint32_t holdMs_ = 2000;
  bool requireVideo_ = true;
};

}  // namespace corevideo::modules
