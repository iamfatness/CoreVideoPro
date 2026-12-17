#include "modules/ZoomEngineState.h"

#include "modules/ZoomJoinFailureMessage.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <utility>

namespace corevideo::modules {
namespace {

std::string participantIdString(std::uint32_t id) {
  return id == 0 ? std::string{} : std::to_string(id);
}

std::string frameWarningPrefix(const ZoomEngineSubscriptionStats& stats) {
  return "Zoom video frame ingest for participant " + stats.participantId + " (" + stats.sourceUuid + ")";
}

std::uint64_t monotonicMs() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace

void ZoomEngineRuntimeState::apply(const ZoomEngineEvent& event) {
  apply(event, monotonicMs());
}

void ZoomEngineRuntimeState::apply(const ZoomEngineEvent& event, std::uint64_t nowMs) {
  switch (event.kind) {
    case ZoomEngineEventKind::Ready:
      events_.emplace_back("Zoom engine ready.");
      break;
    case ZoomEngineEventKind::AuthOk:
      if (requireSyntheticEngine_ && !event.syntheticEngine) {
        sdkAuthenticated_ = false;
        meetingState_ = "error";
        addWarning("Synthetic join refused: the Zoom engine did not identify as the synthetic engine.");
        break;
      }
      sdkAuthenticated_ = true;
      events_.emplace_back("Zoom SDK authenticated.");
      if (meetingState_ == "idle") {
        meetingState_ = "joining";
      }
      break;
    case ZoomEngineEventKind::WaitingRoom:
      if (meetingState_ != "waiting_room") {
        // A host may also return a connected guest to the lobby. Publish an
        // empty roster barrier so previous meeting tiles are cleared.
        const bool authenticated = sdkAuthenticated_;
        clearMeetingRoster();
        sdkAuthenticated_ = authenticated;
        meetingState_ = "waiting_room";
        events_.emplace_back("Waiting for the host to admit you.");
      }
      break;
    case ZoomEngineEventKind::Joined:
      // The SDK's first roster after admission starts a new meeting generation.
      if (meetingState_ == "waiting_room") {
        ++rosterRevision_;
        awaitingReadmissionRoster_ = meetingGeneration_ != 0;
      }
      sdkEvidence_.reset();
      meetingState_ = "in-meeting";
      events_.emplace_back("Zoom meeting joined.");
      break;
    case ZoomEngineEventKind::Left:
      clearMeetingRoster();
      events_.emplace_back("Zoom meeting left.");
      break;
    case ZoomEngineEventKind::AuthFail:
      sdkAuthenticated_ = false;
      meetingState_ = "error";
      addWarning(!event.message.empty() ? event.message
                 : !event.stage.empty() ? "Zoom SDK authentication failed during " + event.stage + "."
                                        : "Zoom SDK authentication failed.");
      break;
    case ZoomEngineEventKind::Error:
      // A mid-meeting error (e.g. raw_media_start_failed while the record
      // privilege is pending) is a WARNING — demoting meetingState_ made the
      // shell read "not in a meeting" while live. Media warnings can also
      // arrive in the lobby and must leave the admission attempt active.
      if (event.stage == "engine_disconnected") {
        authoritativeRoster_ = false;
        meetingState_ = "error";
        sdkAuthenticated_ = false;
        rawMediaActive_ = false;
        activeSpeakerId_ = 0;
        screenShareParticipantId_ = 0;
        shareGeneration_ = 0;
      } else if (meetingState_ != "in-meeting" &&
                 (meetingState_ != "waiting_room" || isJoinFailure(event))) {
        meetingState_ = "error";
      }
      // #475: a join_failed reason is wire vocabulary. Operators read this.
      addWarning(!event.message.empty() ? zoomJoinFailureMessage(event.message)
                 : !event.stage.empty() ? "Zoom engine failed during " + event.stage + "."
                                        : "Zoom engine reported an error.");
      break;
    case ZoomEngineEventKind::Participants: {
      if (event.meetingGeneration != 0 && event.rosterRevision != 0) {
        if (event.meetingGeneration < meetingGeneration_ ||
            (event.meetingGeneration == meetingGeneration_ &&
             (awaitingReadmissionRoster_ || event.rosterRevision <= rosterRevision_))) {
          break;
        }
        if (event.meetingGeneration != meetingGeneration_) {
          awaitingReadmissionRoster_ = false;
          if (meetingGeneration_ != 0) sdkEvidence_.reset();
          subscriptionStats_.clear();
          speakerDirector_.reset();
          policySpeakerExclusions_.clear();
          operatorSpeakerExclusions_.clear();
          participants_.clear();
        }
        meetingGeneration_ = event.meetingGeneration;
        rosterRevision_ = event.rosterRevision;
      } else if (meetingGeneration_ != 0) {
        // Once a versioned producer is seen, an unversioned delayed roster
        // cannot replace its state. Legacy engines remain accepted initially.
        break;
      }
      authoritativeRoster_ = true;
      auto previous = std::move(participants_);
      participants_.clear();
      screenShareParticipantId_ = 0;
      shareGeneration_ = event.shareGeneration;
      auto names = std::make_shared<ZoomParticipantDisplayNames>();
      for (auto participant : event.participants) {
        const auto prior = previous.find(participant.id);
        if (prior != previous.end() &&
            (prior->second.persistentId.empty() || participant.persistentId.empty() ||
             prior->second.persistentId == participant.persistentId)) {
          participant.sourceGeneration = prior->second.sourceGeneration;
        } else {
          participant.sourceGeneration = ++nextSourceGeneration_;
        }
        participants_.emplace(participant.id, participant);
        if (participant.id != 0) {
          names->try_emplace(participantIdString(participant.id), participant.displayName);
        }
        if (participant.isSharingScreen) {
          screenShareParticipantId_ = participant.id;
        }
      }
      std::erase_if(operatorSpeakerExclusions_, [this](const auto& item) {
        return sourceGenerationForParticipant(item.first) != item.second;
      });
      refreshSpeakerExclusions();
      auto rawSpeakerId = event.activeSpeakerId;
      if (rawSpeakerId == 0) {
        const auto talking = std::find_if(event.participants.begin(), event.participants.end(), [](const auto& participant) {
          return participant.isTalking;
        });
        if (talking != event.participants.end()) {
          rawSpeakerId = talking->id;
        }
      }
      if (speakerDirector_.heldGuest() &&
          sourceGenerationForParticipant(speakerDirector_.heldGuest()) != heldSourceGeneration_)
        speakerDirector_.resumeFollowing();
      speakerDirector_.updateRoster(event.participants, rawSpeakerId, nowMs);
      activeSpeakerId_ = speakerDirector_.directedSpeakerId();
      std::atomic_store_explicit(&participantDisplayNames_,
          std::shared_ptr<const ZoomParticipantDisplayNames>(std::move(names)), std::memory_order_release);
      events_.emplace_back("Zoom roster updated.");
      break;
    }
    case ZoomEngineEventKind::ActiveSpeaker: {
      std::vector<ZoomEngineParticipant> roster;
      roster.reserve(participants_.size());
      for (const auto& [_, participant] : participants_) {
        roster.push_back(participant);
      }
      speakerDirector_.updateRoster(roster, event.participantId, nowMs);
      activeSpeakerId_ = speakerDirector_.directedSpeakerId();
      break;
    }
    case ZoomEngineEventKind::RawMediaStatus:
      rawMediaActive_ = event.rawMediaActive;
      events_.emplace_back(event.rawMediaActive
                               ? "Zoom raw media started" + (event.message.empty() ? "." : " (" + event.message + ").")
                               : "Zoom raw media stopped" + (event.message.empty() ? "." : " (" + event.message + ")."));
      break;
    case ZoomEngineEventKind::Frame: {
      auto& stats = subscriptionStats_[event.sourceUuid];
      stats.sourceUuid = event.sourceUuid;
      stats.participantId = participantIdString(event.participantId);
      stats.kind = "participant-video";
      stats.width = event.width;
      stats.height = event.height;
      ++stats.framesReceived;
      break;
    }
    case ZoomEngineEventKind::Audio: {
      auto key = event.sourceUuid.empty() ? "audio:" + participantIdString(event.participantId) : event.sourceUuid + ":audio";
      auto& stats = subscriptionStats_[key];
      stats.sourceUuid = event.sourceUuid;
      stats.participantId = participantIdString(event.participantId);
      // #1460: share audio is its own kind, so it never mints a
      // participant-audio placeholder (for id 0 or a diagnostic sharer id);
      // its PCM reaches the mixer only as "zoom-share-audio".
      if (event.sourceUuid.rfind("screen-share-audio-", 0) == 0) {
        stats.participantId = "0";
        stats.kind = "screen-share-audio";
      } else {
        stats.kind = "participant-audio";
      }
      ++stats.audioPacketsReceived;
      break;
    }
    case ZoomEngineEventKind::Debug:
      sdkEvidence_.observe(event, nowMs);
      break;
    default:
      break;
  }
}

void ZoomEngineRuntimeState::setSpeakerSources(bool active,
                                               std::vector<std::uint32_t> sourceParticipantIds,
                                               std::uint64_t nowMs) {
  speakerDirector_.setSourceFilter(active, std::move(sourceParticipantIds));
  speakerDirector_.tick(nowMs);
  activeSpeakerId_ = speakerDirector_.directedSpeakerId();
}

void ZoomEngineRuntimeState::setSpeakerExclusions(
    std::vector<std::uint32_t> excludedParticipantIds, std::uint64_t nowMs) {
  policySpeakerExclusions_ = std::move(excludedParticipantIds);
  refreshSpeakerExclusions();
  speakerDirector_.tick(nowMs);
  activeSpeakerId_ = speakerDirector_.directedSpeakerId();
}

void ZoomEngineRuntimeState::refreshSpeakerExclusions() {
  auto excluded = policySpeakerExclusions_;
  for (const auto& [id, generation] : operatorSpeakerExclusions_) excluded.push_back(id);
  speakerDirector_.setExcluded(std::move(excluded));
}

// Caller validates the meeting epoch. A repeated spine sync must never re-pin
// a guest who left the source set after the operator's request was accepted.
void ZoomEngineRuntimeState::applySpeakerControl(const rpc::Json& request, std::uint64_t nowMs) {
  const auto serial = request.getNumber("serial", 0);
  if (!(serial > static_cast<double>(speakerRequest_) && serial <= 9007199254740991.0)) return;
  speakerRequest_ = static_cast<std::uint64_t>(serial);
  speakerControlError_.clear();
  const auto action = request.getString("action");
  if (action == "timing") {
    const auto sensitivity = request.getNumber("sensitivityMs", -1);
    const auto hold = request.getNumber("holdMs", -1);
    if (sensitivity >= 0 && sensitivity <= 10000 && hold >= 0 && hold <= 30000)
      speakerDirector_.setTiming(static_cast<uint32_t>(sensitivity), static_cast<uint32_t>(hold));
    else speakerControlError_ = "Speaker timing is outside the supported range.";
  } else if (action == "follow") {
    speakerDirector_.releaseHold(nowMs);
  } else if (action == "hold" || action == "exclude" || action == "include") {
    const auto id = request.getNumber("participant", 0);
    const auto generation = request.getNumber("sourceGeneration", 0);
    if (!(id > 0 && id <= UINT32_MAX && generation > 0) ||
        sourceGenerationForParticipant(static_cast<uint32_t>(id)) != generation) {
      speakerControlError_ = "This guest changed or left the meeting.";
    } else if (action == "hold") {
      if (speakerDirector_.holdGuest(static_cast<uint32_t>(id), nowMs))
        heldSourceGeneration_ = static_cast<std::uint64_t>(generation);
      else speakerControlError_ = "Choose an eligible show guest with a current camera frame.";
    } else {
      const auto guest = static_cast<uint32_t>(id);
      if (action == "exclude") operatorSpeakerExclusions_[guest] = static_cast<uint64_t>(generation);
      else operatorSpeakerExclusions_.erase(guest);
      refreshSpeakerExclusions();
    }
  } else {
    speakerControlError_ = "Unknown speaker action.";
  }
  advanceActiveSpeaker(nowMs);
}

rpc::Json ZoomEngineRuntimeState::speakerControlStatus() const {
  auto id = [](uint32_t value) { return value ? std::to_string(value) : std::string{}; };
  return rpc::Json::Object{
      {"serial", static_cast<double>(speakerRequest_)}, {"error", speakerControlError_},
      {"heldGuest", id(speakerDirector_.heldGuest())}, {"rawSpeaker", id(speakerDirector_.rawSpeakerId())},
      {"directedSpeaker", id(speakerDirector_.directedSpeakerId())},
      {"candidate", id(speakerDirector_.candidateSpeakerId())}, {"lastSpeaker", id(speakerDirector_.lastSpeakerId())},
      {"sensitivityMs", static_cast<double>(speakerDirector_.sensitivityMs())},
      {"holdMs", static_cast<double>(speakerDirector_.holdMs())}};
}

void ZoomEngineRuntimeState::advanceActiveSpeaker(std::uint64_t nowMs) {
  speakerDirector_.tick(nowMs);
  activeSpeakerId_ = speakerDirector_.directedSpeakerId();
}

void ZoomEngineRuntimeState::recordFrameIngestSuccess(const std::string& sourceUuid,
                                                      std::uint32_t participantId,
                                                      std::uint32_t width,
                                                      std::uint32_t height,
                                                      std::uint32_t frameId,
                                                      double observedAtMs,
                                                      std::uint64_t sourceGeneration) {
  auto& stats = subscriptionStats_[sourceUuid];
  if (sourceGeneration > 0 && stats.sourceGeneration > 0 &&
      stats.sourceGeneration != sourceGeneration) stats = {};
  stats.sourceUuid = sourceUuid;
  stats.participantId = participantIdString(participantId);
  stats.kind = "participant-video";
  if (sourceGeneration > 0) stats.sourceGeneration = sourceGeneration;
  else if (const auto participant = participants_.find(participantId); participant != participants_.end())
    stats.sourceGeneration = participant->second.sourceGeneration;
  stats.width = width;
  stats.height = height;
  if (stats.firstFrameAtMs < 0.0) {
    stats.firstFrameAtMs = observedAtMs;
    stats.firstFrameDelayMs = observedAtMs;
  }
  if (stats.lastFrameId == frameId && stats.lastFrameAtMs >= 0.0) {
    ++stats.staleFrameCount;
    addWarning(frameWarningPrefix(stats) + " repeated stale frame " + std::to_string(frameId) + ".");
  } else {
    ++stats.framesIngested;
  }
  stats.lastFrameId = frameId;
  stats.lastFrameAtMs = observedAtMs;
  stats.lastFrameAgeMs = 0.0;
  stats.frameFresh = true;
  refreshSpeakerFrameReadiness();
}

void ZoomEngineRuntimeState::recordFrameIngestFailure(const std::string& sourceUuid,
                                                      std::uint32_t participantId,
                                                      const std::string& reason) {
  auto& stats = subscriptionStats_[sourceUuid];
  stats.sourceUuid = sourceUuid;
  stats.participantId = participantIdString(participantId);
  stats.kind = "participant-video";
  if (const auto participant = participants_.find(participantId); participant != participants_.end())
    stats.sourceGeneration = participant->second.sourceGeneration;
  ++stats.malformedFrameCount;
  stats.frameFresh = false;
  refreshSpeakerFrameReadiness();
  addWarning(frameWarningPrefix(stats) + " was malformed or unavailable" + (reason.empty() ? "." : ": " + reason + "."));
}

void ZoomEngineRuntimeState::refreshFrameFreshness(double nowMs, double staleAfterMs) {
  for (auto& [_, stats] : subscriptionStats_) {
    if (stats.kind != "participant-video" || stats.lastFrameAtMs < 0.0) {
      continue;
    }
    stats.lastFrameAgeMs = (std::max)(0.0, nowMs - stats.lastFrameAtMs);
    stats.frameFresh = stats.lastFrameAgeMs <= staleAfterMs;
    if (!stats.frameFresh) {
      addWarning(frameWarningPrefix(stats) + " is stale.");
    }
  }
  refreshSpeakerFrameReadiness();
}

void ZoomEngineRuntimeState::refreshSpeakerFrameReadiness() {
  for (const auto& [participantId, _] : participants_) {
    const auto participantIdText = participantIdString(participantId);
    const bool hasFreshFrame = std::any_of(
        subscriptionStats_.begin(), subscriptionStats_.end(),
        [&](const auto& entry) {
          const auto& stats = entry.second;
          return stats.kind == "participant-video" &&
                 stats.participantId == participantIdText && stats.frameFresh;
        });
    speakerDirector_.setFrameFresh(participantId, hasFreshFrame);
  }
}

void ZoomEngineRuntimeState::addWarning(const std::string& warning) {
  if (warning.empty()) {
    return;
  }
  if (std::find(warnings_.begin(), warnings_.end(), warning) == warnings_.end()) {
    warnings_.push_back(warning);
  }
}

bool ZoomEngineRuntimeState::isJoinTimeoutWarning(const std::string& warning) {
  return warning.rfind("Timed out waiting for Zoom ", 0) == 0;
}

bool ZoomEngineRuntimeState::isJoinFailure(const ZoomEngineEvent& event) {
  return event.kind == ZoomEngineEventKind::AuthFail ||
      (event.kind == ZoomEngineEventKind::Error &&
       (event.stage == "join" || event.stage == "init" || event.message == "identity_expired" ||
        event.message == "invalid_meeting_id" || event.message.starts_with("meeting_failed") ||
        event.message.starts_with("join_failed")));
}

bool ZoomEngineRuntimeState::applyLateJoinFailure(const ZoomEngineEvent& event) {
  if (!isJoinFailure(event)) {
    return false;
  }
  warnings_.erase(std::remove_if(warnings_.begin(), warnings_.end(), isJoinTimeoutWarning),
                  warnings_.end());
  // The normal paths phrase it (zoomJoinFailureMessage for Error, the auth
  // text for AuthFail); state is already "error" from the timeout.
  apply(event);
  return true;
}

void ZoomEngineRuntimeState::clearMeetingRoster() {
  // A lifecycle callback explicitly establishes an empty roster, even if this
  // helper had no participants yet. A stale poll must not revive a prior room.
  const auto generation = meetingGeneration_;
  const auto revision = rosterRevision_;
  reset();
  meetingGeneration_ = generation;
  rosterRevision_ = revision + 1;
  authoritativeRoster_ = true;
}

void ZoomEngineRuntimeState::reset() {
  awaitingReadmissionRoster_ = false;
  authoritativeRoster_ = false;
  sdkEvidence_.reset();
  meetingState_ = "idle";
  sdkAuthenticated_ = false;
  rawMediaActive_ = false;
  activeSpeakerId_ = 0;
  speakerDirector_.reset();
  policySpeakerExclusions_.clear();
  operatorSpeakerExclusions_.clear();
  screenShareParticipantId_ = 0;
  shareGeneration_ = 0;
  participants_.clear();
  std::atomic_store_explicit(&participantDisplayNames_, {}, std::memory_order_release);
  meetingGeneration_ = 0;
  rosterRevision_ = 0;
  subscriptionStats_.clear();
  events_.clear();
  warnings_.clear();
}

std::shared_ptr<const ZoomParticipantDisplayNames> ZoomEngineRuntimeState::participantDisplayNames() const {
  return std::atomic_load_explicit(&participantDisplayNames_, std::memory_order_acquire);
}

ZoomEngineRuntimeSnapshot ZoomEngineRuntimeState::snapshot() const {
  ZoomEngineRuntimeSnapshot snapshot;
  snapshot.meetingState = meetingState_;
  snapshot.activeSpeakerId = participantIdString(activeSpeakerId_);
  snapshot.screenShareParticipantId = participantIdString(screenShareParticipantId_);
  snapshot.meetingGeneration = meetingGeneration_;
  snapshot.rosterRevision = rosterRevision_;
  for (const auto& [_, participant] : participants_) {
    auto copy = participant;
    copy.directorExcluded = speakerDirector_.isExcluded(participant.id);
    snapshot.participants.push_back(std::move(copy));
  }
  for (const auto& [_, stats] : subscriptionStats_) {
    snapshot.subscriptions.push_back(stats);
  }
  snapshot.events = events_;
  snapshot.warnings = warnings_;
  snapshot.rawMediaActive = rawMediaActive_;
  return snapshot;
}

std::vector<ZoomEngineParticipant> ZoomEngineRuntimeState::floorParticipants() const {
  std::vector<ZoomEngineParticipant> result;
  result.reserve(participants_.size());
  for (const auto& [id, participant] : participants_) {
    auto copy = participant;
    copy.directorExcluded = speakerDirector_.isExcluded(id);
    copy.directorSource = speakerDirector_.isSourceParticipant(id);
    result.push_back(std::move(copy));
  }
  return result;
}

std::vector<AudioFrame> ZoomEngineRuntimeState::pollCompositorAudioFrames(int64_t timestampMs) const {
  std::vector<AudioFrame> frames;
  for (const auto& [_, stats] : subscriptionStats_) {
    if (stats.kind != "participant-audio" || stats.audioPacketsReceived <= 0 || stats.participantId.empty()) {
      continue;
    }
    frames.push_back({stats.participantId, 48000, 1, timestampMs});
  }
  return frames;
}

std::vector<VideoFrame> ZoomEngineRuntimeState::pollCompositorVideoFrames(int64_t timestampMs) const {
  std::vector<VideoFrame> frames;
  for (const auto& [_, stats] : subscriptionStats_) {
    if (stats.kind != "participant-video" || stats.framesReceived <= 0 || stats.participantId.empty()) {
      continue;
    }
    VideoFrame frame;
    frame.participantId = stats.participantId;
    frame.width = stats.width > 0 ? static_cast<int>(stats.width) : 1280;
    frame.height = stats.height > 0 ? static_cast<int>(stats.height) : 720;
    frame.naturalWidth = frame.width;
    frame.naturalHeight = frame.height;
    frame.timestampMs = timestampMs;
    frames.push_back(std::move(frame));
  }
  return frames;
}

rpc::Json::Array ZoomEngineRuntimeState::participantsJson() const {
  rpc::Json::Array result;
  for (const auto& [id, participant] : participants_) {
    rpc::Json::Object entry{
        {"sdkUserId", participantIdString(id)},
        {"displayName", participant.displayName},
        {"persistentId", participant.persistentId},
        {"sourceGeneration", static_cast<double>(participant.sourceGeneration)},
        {"role", participant.isHost ? "host" : "guest"},
        {"videoOn", participant.hasVideo},
        {"muted", participant.isMuted},
        {"talking", participant.isTalking || id == activeSpeakerId_},
        {"sharingScreen", participant.isSharingScreen},
        {"isHost", participant.isHost},
        {"isMe", participant.isMe},
        {"directorExcluded", speakerDirector_.isExcluded(id)},
        {"rawTalking", participant.isTalking},
    };
    // Measured only (#765): the SDK network callback, when it has reported.
    if (!participant.networkQuality.empty()) {
      entry.emplace("networkQuality", participant.networkQuality);
    }
    result.emplace_back(std::move(entry));
  }
  return result;
}

}  // namespace corevideo::modules
