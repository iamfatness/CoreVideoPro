#pragma once
#include "core/MediaCore.h"
#include "modules/AsyncEncoderSink.h"

namespace corevideo::core {
template<typename T> struct SnapshotCounter { T value{}; T load(std::memory_order = std::memory_order_relaxed) const { return value; } };

// Scoped to one RPC response. Plain core metadata is copied under coreMutex;
// cached owner observations and JSON projection are read/constructed afterward.
// Non-owning owner endpoints are valid until the server has joined its assembler.
class CoreStateCapture {
 public:
  explicit CoreStateCapture(const MediaCore& core);
  rpc::Json assemble(SnapshotProjection kind) const;
 private:
  ResourceEventStaging::Facts resourceEventStaging_;
  rpc::Json sessionState(const rpc::Json& engineCapture) const;
  rpc::Json health(const AudioOutputObservation& observation, const rpc::Json& engineCapture) const;
  rpc::Json profile(const AudioOutputObservation& observation) const;
  std::vector<std::string> publishedOutputs(const modules::OutputSession& session) const;
  rpc::Json audioMixSessionState(const AudioOutputObservation& observation) const;
  rpc::Json audioRoutingMatrixState() const;
  rpc::Json captureAudioSourcesState(const AudioOutputObservation& observation) const;
  rpc::Json encoderSessionState(const modules::OutputSession& session) const;
  rpc::Json recordingState(const modules::OutputSession& session) const;
  rpc::Json captionTrackState() const;
  rpc::Json brandKitState() const;
  rpc::Json overlayState() const;
  rpc::Json autoProductionState(const rpc::Json& engineCapture) const;
  rpc::Json mediaPlaybackState() const;
  rpc::Json takeRecordsState() const;
  rpc::Json zoomSubscriptionChurnState() const;
  rpc::Json sourceSheetJson() const;
  std::string resolveMeetingStateForSession(const rpc::Json& engineCapture) const;
  rpc::Json zoomReadinessState(const rpc::Json& engineCapture) const;
  rpc::Json zoomEvidenceState(const rpc::Json& engineCapture) const;
  rpc::Json browserSourcesState() const;
  rpc::Json captureDevicesState() const;
  rpc::Json virtualCameraState() const;
  std::vector<std::string> canonicalIsoSourceIds() const;
  rpc::Json masterMeterState(const AudioOutputObservation& observation) const;
  rpc::Json audioMonitorControlState() const;
  DirectorRecommendation recommendAutoProduction(const rpc::Json& capture) const;
  DirectorSignals deriveDirectorSignals(const rpc::Json& capture) const;
  rpc::Json stubZoomSnapshot() const;
  bool zoomJoinRequiresMissingEngine() const;
  contracts::OutputLifecycle evaluateSenderLifecycle(
    const modules::OutputSender& sender, bool desiredActive, int64_t nowMs) const;
  rpc::Json outputSenderSessionState(const AudioOutputObservation& observation) const;
  AudioObservationStore::View audioObservation() const { return view_; }
  bool zoomEngineConfigured() const { return zoomEngineRuntime_ && zoomEngineRuntime_->configured(); }
  static std::string normalizeIsoSourceId(const std::string& raw);
  rpc::Json pluginHostState() const { return origin_->pluginHostState(); }
  const AudioOutputObservation::BusTap& audioBusTapPcm(const std::string& id) const;
  const AudioOutputObservation::BusTap& programAudioTapPcm() const { return audioBusTapPcm("master"); }
  const MediaCore* origin_;
  const modules::ModuleSet& modules_;
  const modules::PluginHostClient& pluginHostClient_;
  MediaTransports* mediaTransports_;
  modules::BrowserSourceHostAdapter* browserSources_;
  ograf::OgrafController* ograf_ = nullptr;
  modules::IVirtualCameraPublisher* virtualCamera_;
  modules::ZoomEngineRuntime* zoomEngineRuntime_;
  // The Zoom feed's published state (#1538 phase 2), copied at capture.
  rpc::Json zoomFeedState_;
  const RenderWorkDistribution* renderWorkDistribution_;
  const RenderTimingWindow* renderTimingWindow_;
  decltype(MediaCore::senderLifecycles_)* senderLifecycles_;
  std::mutex* projectionMutex_;
  AudioObservationStore::View view_;
  mutable std::optional<modules::AsyncEncoderSink::Evidence> encoderEvidence_;
  // #1638: the sink's own thread-safe session, read at assembly beside its
  // evidence. The audio worker's copy predates any command applied since its
  // last tick, so it could show the PREVIOUS take's terminal state.
  mutable std::optional<modules::OutputSession> liveEncoderSession_;
  const modules::OutputSession& encoderSession(const AudioOutputObservation& observation) const {
    return liveEncoderSession_ ? *liveEncoderSession_ : observation.encoder;
  }
  decltype(std::declval<MediaCore>().isoVideoIngress_.counters()) isoDiagnostics_;
  std::vector<SourceBus::SourceStatus> sourceStatuses_;
  std::size_t gradeEditorCount_ = 0;
  std::size_t gradeEventBytes_ = 0;
  std::uint64_t gradeEventsRefused_ = 0;
  GradePreviewController::Stats gradeStats_;
  double gradeCompileMs_ = 0;
  std::vector<SourceGradeState::Status> sourceGradeStatuses_;
  int previewPlanLayerCount_ = 0;
  bool previewComposite_ = false;
  rpc::Json encodedPreview_;
  rpc::Json colourSample_;
  rpc::Json graphicsState_;
  uint64_t previewSceneRevision_ = 0;
  modules::ProgramFrame lastProgramFrame_;
  std::vector<ProgramSourceAdmissionLog::NotDrawing> programSourcesNotDrawing_;
  int64_t compositedProgramTick_ = 0;
  bool compositorProvidesProgramTick_ = false;
  modules::CompositorRenderPlan lastRenderPlan_;
  std::map<std::string, AudioOutputObservation::BusTap> routedBusPcm_;
  decltype(MediaCore::appliedControlRevision_) appliedControlRevision_;
  decltype(MediaCore::audioChannels_) audioChannels_;
  decltype(MediaCore::audioCompGainReductionDbBySource_) audioCompGainReductionDbBySource_;
  decltype(MediaCore::audioLimiterEnabled_) audioLimiterEnabled_;
  decltype(MediaCore::audioMasteringRideDb_) audioMasteringRideDb_;
  decltype(MediaCore::audioMonitorControlEpoch_) audioMonitorControlEpoch_;
  decltype(MediaCore::audioMonitorControlResult_) audioMonitorControlResult_;
  decltype(MediaCore::audioMonitorControlRevision_) audioMonitorControlRevision_;
  decltype(MediaCore::audioMonitorDeviceId_) audioMonitorDeviceId_;
  decltype(MediaCore::audioMonitorDeviceName_) audioMonitorDeviceName_;
  decltype(MediaCore::audioMonitorEnabled_) audioMonitorEnabled_;
  decltype(MediaCore::audioMonitorFeedbackRisk_) audioMonitorFeedbackRisk_;
  decltype(MediaCore::audioMonitorFramesPlayed_) audioMonitorFramesPlayed_;
  decltype(MediaCore::audioMonitorIntentRevision_) audioMonitorIntentRevision_;
  decltype(MediaCore::audioMonitorOperationOrder_) audioMonitorOperationOrder_;
  decltype(MediaCore::audioMonitorOperationResults_) audioMonitorOperationResults_;
  decltype(MediaCore::audioMonitorQueueDroppedFrames_) audioMonitorQueueDroppedFrames_;
  decltype(MediaCore::audioMonitorStatus_) audioMonitorStatus_;
  decltype(MediaCore::audioMonitorUnderruns_) audioMonitorUnderruns_;
  decltype(MediaCore::audioMonitorDeliveryEvidence_) audioMonitorDeliveryEvidence_;
  decltype(MediaCore::audioMonitorVolume_) audioMonitorVolume_;
  decltype(MediaCore::audioMonitorWarning_) audioMonitorWarning_;
  decltype(MediaCore::audioRouteControl_) audioRouteControl_{""};
  decltype(MediaCore::audioRoutingSends_) audioRoutingSends_;
  decltype(MediaCore::audioRoutingSynced_) audioRoutingSynced_;
  decltype(MediaCore::audioRoutingWarnings_) audioRoutingWarnings_;
  decltype(MediaCore::audioReturns_) audioReturns_;
  std::vector<std::pair<bool, modules::AudioReturnOutputStatus>> audioReturnOutputs_;
  decltype(MediaCore::brandAccentColor_) brandAccentColor_;
  decltype(MediaCore::brandBackgroundColor_) brandBackgroundColor_;
  decltype(MediaCore::brandColor_) brandColor_;
  decltype(MediaCore::brandFontFamily_) brandFontFamily_;
  decltype(MediaCore::brandName_) brandName_;
  decltype(MediaCore::brandWarnings_) brandWarnings_;
  decltype(MediaCore::breakoutRoomId_) breakoutRoomId_;
  decltype(MediaCore::breakoutRoomName_) breakoutRoomName_;
  decltype(MediaCore::captionAtMs_) captionAtMs_;
  decltype(MediaCore::captionEnabled_) captionEnabled_;
  decltype(MediaCore::captionSpeaker_) captionSpeaker_;
  decltype(MediaCore::captionText_) captionText_;
  decltype(MediaCore::captionWarnings_) captionWarnings_;
  decltype(MediaCore::captureAudioSourcesSynced_) captureAudioSourcesSynced_;
  decltype(MediaCore::captureAudioSources_) captureAudioSources_;
  decltype(MediaCore::commandProtocolFailures_) commandProtocolFailures_;
  decltype(MediaCore::encoderLastTransition_) encoderLastTransition_;
  decltype(MediaCore::encoderLifecycleStatus_) encoderLifecycleStatus_;
  decltype(MediaCore::encoderPreparedAtMs_) encoderPreparedAtMs_;
  decltype(MediaCore::encoderStartedAtMs_) encoderStartedAtMs_;
  decltype(MediaCore::encoderStoppedAtMs_) encoderStoppedAtMs_;
  decltype(MediaCore::masteringParams_) masteringParams_;
  decltype(MediaCore::mediaPlaybackAssetId_) mediaPlaybackAssetId_;
  decltype(MediaCore::mediaPlaybackAssetKind_) mediaPlaybackAssetKind_;
  decltype(MediaCore::mediaPlaybackAssetName_) mediaPlaybackAssetName_;
  decltype(MediaCore::mediaPlaybackAssetPath_) mediaPlaybackAssetPath_;
  decltype(MediaCore::mediaPlaybackWarnings_) mediaPlaybackWarnings_;
  decltype(MediaCore::mediaPreSumMetered_) mediaPreSumMetered_;
  decltype(MediaCore::mediaPreSumPeakLevel_) mediaPreSumPeakLevel_;
  decltype(MediaCore::mediaPreSumRmsLevel_) mediaPreSumRmsLevel_;
  decltype(MediaCore::mixedAudioFrameCount_) mixedAudioFrameCount_;
  decltype(MediaCore::monitorShed_) monitorShed_;
  decltype(MediaCore::multiviewLayoutMode_) multiviewLayoutMode_;
  decltype(MediaCore::multiviewShowClock_) multiviewShowClock_;
  decltype(MediaCore::multiviewShowLabels_) multiviewShowLabels_;
  decltype(MediaCore::multiviewShowMeters_) multiviewShowMeters_;
  decltype(MediaCore::multiviewShowTally_) multiviewShowTally_;
  decltype(MediaCore::multiviewSources_) multiviewSources_;
  decltype(MediaCore::multiviewTileCount_) multiviewTileCount_;
  decltype(MediaCore::outputDestinations_) outputDestinations_;
  decltype(MediaCore::outputFps_) outputFps_;
  decltype(MediaCore::outputHeight_) outputHeight_;
  decltype(MediaCore::outputProfileId_) outputProfileId_;
  decltype(MediaCore::outputResolution_) outputResolution_;
  decltype(MediaCore::outputTargetBitrateMbps_) outputTargetBitrateMbps_;
  decltype(MediaCore::outputWidth_) outputWidth_;
  decltype(MediaCore::overlayAssets_) overlayAssets_;
  decltype(MediaCore::overlayCount_) overlayCount_;
  decltype(MediaCore::pendingTakeRecord_) pendingTakeRecord_;
  decltype(MediaCore::previewOverlayCount_) previewOverlayCount_;
  decltype(MediaCore::previewRouteCount_) previewRouteCount_;
  decltype(MediaCore::previewSceneActive_) previewSceneActive_;
  decltype(MediaCore::previewSceneId_) previewSceneId_;
  decltype(MediaCore::recordingAudioBitrateKbps_) recordingAudioBitrateKbps_;
  decltype(MediaCore::recordingError_) recordingError_;
  decltype(MediaCore::recordingFailureCount_) recordingFailureCount_;
  decltype(MediaCore::recordingFilenamePrefix_) recordingFilenamePrefix_;
  decltype(MediaCore::recordingFormat_) recordingFormat_;
  decltype(MediaCore::recordingIsoParticipantIds_) recordingIsoParticipantIds_;
  decltype(MediaCore::recordingLastFailure_) recordingLastFailure_;
  decltype(MediaCore::recordingLastRecovery_) recordingLastRecovery_;
  decltype(MediaCore::recordingQuality_) recordingQuality_;
  decltype(MediaCore::recordingQueueSettingWarning_) recordingQueueSettingWarning_;
  decltype(MediaCore::recordingRecoveryCount_) recordingRecoveryCount_;
  decltype(MediaCore::recordingSessionId_) recordingSessionId_;
  decltype(MediaCore::recordingStartedAtMs_) recordingStartedAtMs_;
  decltype(MediaCore::recordingStatus_) recordingStatus_;
  decltype(MediaCore::recordingTargetFolder_) recordingTargetFolder_;
  decltype(MediaCore::recordingWarning_) recordingWarning_;
  decltype(MediaCore::recordingWriteQueueDepth_) recordingWriteQueueDepth_;
  decltype(MediaCore::recordingWriterStatus_) recordingWriterStatus_;
  decltype(MediaCore::renderedProgramSources_) renderedProgramSources_;
  decltype(MediaCore::renderedPreviewSources_) renderedPreviewSources_;
  decltype(MediaCore::programPlacement_) programPlacement_;
  decltype(MediaCore::previewPlacement_) previewPlacement_;
  decltype(MediaCore::tallyPreview_) tallyPreview_;
  rpc::Json::Object tallyPreviewNode() const {
    rpc::Json::Array ids;
    for (const auto& id : tallyPreview_.sources()) ids.emplace_back(id);
    return rpc::Json::Object{{"sceneId", tallyPreview_.sceneId()},
                             {"revision", static_cast<double>(tallyPreview_.revision())},
                             {"sources", std::move(ids)}};
  }
  decltype(MediaCore::sourceSheet_) sourceSheet_;
  const char* graphicsKeyPreviewState_ = "unsupported";
  rpc::Json multiviewOutputState_;
  rpc::Json remoteVideoOutputState_;
  rpc::Json outputWatermarkFact_;
  decltype(MediaCore::renderedSceneAttributionState_) renderedSceneAttributionState_;
  decltype(MediaCore::renderedSceneAttributionTicks_) renderedSceneAttributionTicks_;
  decltype(MediaCore::routeCount_) routeCount_;
  decltype(MediaCore::sceneId_) sceneId_;
  std::string onAirSceneId_;  // MediaCore::onAirSceneId() (Task 6)
  ProgramBlackout programBlackout_;
  decltype(MediaCore::shellActiveSpeakerId_) shellActiveSpeakerId_;
  decltype(MediaCore::shellScreenShareParticipantId_) shellScreenShareParticipantId_;
  ScreenShareHold screenShareHold_;
  decltype(MediaCore::shellZoomRoster_) shellZoomRoster_;
  decltype(MediaCore::sourcePolicies_) sourcePolicies_;
  decltype(MediaCore::speakerFloor_) speakerFloor_;
  DirectorPolicy directorPolicy_;
  decltype(MediaCore::takeRecords_) takeRecords_;
  decltype(MediaCore::takeTransition_) takeTransition_;
  decltype(MediaCore::tilesLayer_) tilesLayer_;
  decltype(MediaCore::zoomDisplayName_) zoomDisplayName_;
  decltype(MediaCore::zoomGuestAvOffsets_) zoomGuestAvOffsets_;
  decltype(MediaCore::zoomGuestAvRevision_) zoomGuestAvRevision_;
  decltype(MediaCore::zoomJoined_) zoomJoined_;
  mutable decltype(MediaCore::zoomSnapshotTick_) zoomSnapshotTick_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerCompletedTicks_)::value_type> audioWorkerCompletedTicks_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerDiscardedTimelineNs_)::value_type> audioWorkerDiscardedTimelineNs_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerGeneration_)::value_type> audioWorkerGeneration_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerLastProgressNs_)::value_type> audioWorkerLastProgressNs_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerLostSamples_)::value_type> audioWorkerLostSamples_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerReanchors_)::value_type> audioWorkerReanchors_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerWorkMaximumNs_)::value_type> audioWorkerWorkMaximumNs_;
  SnapshotCounter<typename decltype(MediaCore::audioWorkerWorkTotalNs_)::value_type> audioWorkerWorkTotalNs_;
  SnapshotCounter<typename decltype(MediaCore::bufferedOutputSequenceGaps_)::value_type> bufferedOutputSequenceGaps_;
  SnapshotCounter<typename decltype(MediaCore::renderDeadlineMisses_)::value_type> renderDeadlineMisses_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerCompletedSlots_)::value_type> renderWorkerCompletedSlots_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerDeadlineMisses_)::value_type> renderWorkerDeadlineMisses_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerDrainMaximumNs_)::value_type> renderWorkerDrainMaximumNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerDrainTotalNs_)::value_type> renderWorkerDrainTotalNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerGeneration_)::value_type> renderWorkerGeneration_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerLastProgressNs_)::value_type> renderWorkerLastProgressNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerLockWaitMaximumNs_)::value_type> renderWorkerLockWaitMaximumNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerLockWaitTotalNs_)::value_type> renderWorkerLockWaitTotalNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerMaximumLatenessNs_)::value_type> renderWorkerMaximumLatenessNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerSkippedSlots_)::value_type> renderWorkerSkippedSlots_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerWorkMaximumNs_)::value_type> renderWorkerWorkMaximumNs_;
  SnapshotCounter<typename decltype(MediaCore::renderWorkerWorkTotalNs_)::value_type> renderWorkerWorkTotalNs_;
  SnapshotCounter<typename decltype(MediaCore::videoOutputCoalescedFrames_)::value_type> videoOutputCoalescedFrames_;
  SnapshotCounter<typename decltype(MediaCore::videoOutputWorkerCompletedTicks_)::value_type> videoOutputWorkerCompletedTicks_;
  SnapshotCounter<typename decltype(MediaCore::videoOutputWorkerGeneration_)::value_type> videoOutputWorkerGeneration_;
  SnapshotCounter<typename decltype(MediaCore::videoOutputWorkerLastProgressNs_)::value_type> videoOutputWorkerLastProgressNs_;
  SnapshotCounter<typename decltype(MediaCore::videoOutputWorkerWorkMaximumNs_)::value_type> videoOutputWorkerWorkMaximumNs_;
  SnapshotCounter<typename decltype(MediaCore::videoOutputWorkerWorkTotalNs_)::value_type> videoOutputWorkerWorkTotalNs_;
};
} // namespace corevideo::core
