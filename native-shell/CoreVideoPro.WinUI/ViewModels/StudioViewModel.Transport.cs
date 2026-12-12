using CoreVideoPro.WinUI.Services;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels.Transport;
using CommunityToolkit.Mvvm.ComponentModel;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// StudioViewModel's Transport orchestration façade (PR2 strangler). The record / stream / take /
/// engine-on-off async command BODIES live in <see cref="TransportCoordinator"/>; StudioViewModel
/// keeps the generated <c>[RelayCommand]</c> objects (ToggleEngineCommand, TakeCommand,
/// ToggleRecordingCommand, ToggleStreamingCommand) and forwards their bodies here, so XAML x:Bind
/// paths and the ~15 external <c>NotifyCanExecuteChanged</c> pokes are unchanged. StudioViewModel
/// implements <see cref="ITransportHost"/> + <see cref="ITransportDispatcher"/> over <c>this</c>
/// (the PR1 Overlays/MagicScene sub-VM pattern) — the bound transport state (Recording, Streaming,
/// OutputStatus, …) stays [ObservableProperty] on the god file; the coordinator writes it through
/// the interface. The in-flight guards moved to the coordinator; the CanExecute predicates read
/// them via <see cref="TransportCoordinator.RecordingToggleInFlight"/> /
/// <see cref="TransportCoordinator.StreamToggleInFlight"/>.
/// </summary>
public sealed partial class StudioViewModel : ITransportHost, ITransportDispatcher
{
    private readonly TransportCoordinator _transportCoordinator;

    // Intent is kept separately from Recording/Streaming, which reflect observed media.
    [ObservableProperty]
    private bool _recordingRequested;
    [ObservableProperty]
    private bool _streamingRequested;

    partial void OnRecordingRequestedChanged(bool value)
    {
        if (!value) _showInputsCoordinator.ResetRecordingIsoSelection();
        OnPropertyChanged(nameof(RecordingLabel));
    }
    partial void OnStreamingRequestedChanged(bool value) => OnPropertyChanged(nameof(StreamingLabel));

    internal NativeMediaCoreStateSnapshot? NativeControlSnapshot => _bridge.Running ? _bridge.LastSnapshot : null;

    // --- Lossless cold cut Task 7: a Take the core is holding for a cold clip ---
    // The state lives in ColdTakeIndicator (strangler: smallest owner); XAML binds
    // ColdTake.TakeButtonLabel. Fed only from the UI-thread snapshot apply (LatestUiDelivery)
    // and the idle transport refresh, never from a background callback (0xc000027b rule).
    public ColdTakeIndicator ColdTake { get; } = new();

    /// <summary>True while the core holds the outgoing shot until the incoming clip is ready.</summary>
    public bool IsTakeWarming => ColdTake.IsTakeWarming;

    /// <summary>The scene the rail tallies red: the core's onAirSceneId, else ActiveSceneId.</summary>
    internal string ProgramTallySceneId => ColdTake.ProgramTallySceneId(ActiveSceneId);

    private void ObserveColdTake(NativeMediaCoreStateSnapshot snapshot) =>
        ApplyColdTakeStep(() => ColdTake.Observe(snapshot, ResolveColdClipNames, CommandStatus));

    private void ResetColdTake() => ApplyColdTakeStep(() => ColdTake.Reset(CommandStatus));

    private void ApplyColdTakeStep(Func<ColdTakeStep> observe)
    {
        var wasWarming = ColdTake.IsTakeWarming;
        var step = observe();
        if (step.CommandStatus is { } status) CommandStatus = status;
        if (wasWarming != ColdTake.IsTakeWarming) OnPropertyChanged(nameof(IsTakeWarming));
        // Edge-gated: the rail list is rebuilt only when the on-air scene changes, never per snapshot.
        if (step.ProgramTallyChanged) RefreshSceneItems();
    }

    private IReadOnlyList<string> ResolveColdClipNames(string incomingSceneId, string? onAirSceneId) =>
        ColdTakeIndicator.ColdClipNames(
            GetMutableRoutes(string.IsNullOrEmpty(incomingSceneId) ? ActiveSceneId : incomingSceneId).Select(ResolveRouteFromShowInput),
            GetMutableRoutes(onAirSceneId).Select(ResolveRouteFromShowInput),
            assetId => FindMediaAsset(assetId)?.Name);

    internal Task<TakeResult> TakeForControlAsync() => _transportCoordinator.TakeAsync();

    internal Task SetRecordingAsync(bool requested)
    {
        // #732: an explicit record request (operator, control API, close guard) is a decision;
        // a resume owed from a core restart must not start anything behind it.
        _recordingResume.OperatorChose();
        return _transportCoordinator.SetRecordingAsync(requested);
    }
    internal Task SetStreamingAsync(bool requested)
    {
        _streamResume.OperatorChose();
        return _transportCoordinator.SetStreamingAsync(requested);
    }
    // T1.8: while "Stop and close" finishes the outputs, a START is refused (a stop is still allowed).
    // #1009: no Zoom meeting term; local Program recording starts with Zoom offline.
    internal bool CanSetRecording(bool requested) =>
        RecordingControlPolicy.CanSet(requested, _transportCoordinator.RecordingToggleInFlight, _outputsClosing);
    internal bool CanSetStreaming(bool requested) => !_transportCoordinator.StreamToggleInFlight && (!requested || !_outputsClosing);

    // Called only on the UI thread, including the capture-independent polling path.
    private void ApplyOutputLifecyclePatch(LiveProductionSync.StudioLiveProductionPatch patch)
    {
        // Observed snapshots never overwrite operator intent. Terminal failure
        // disarms future syncs once the active command has settled.
        if (patch.RecordingRequested == false && !_transportCoordinator.RecordingToggleInFlight &&
            !_transportCoordinator.IsSupersededRecordingSession(patch.RecordingSessionId))
        {
            RecordingRequested = false;
        }
        if (patch.Recording is { } recording)
        {
            Recording = recording;
        }

        if (patch.Streaming is { } streaming)
        {
            Streaming = streaming;
        }

        if (patch.OutputStatus is { Length: > 0 } outputStatus)
        {
            OutputStatus = outputStatus;
        }

        if (patch.OutputSessionStatus is { Length: > 0 } outputSessionStatus)
        {
            OutputSessionStatus = outputSessionStatus;
        }
    }

    private void InterruptOutputSessions()
    {
        var interrupted = RecordingRequested || StreamingRequested || Recording || Streaming;
        RecordingRequested = false;
        StreamingRequested = false;
        Recording = false;
        Streaming = false;
        if (interrupted)
        {
            OutputStatus = "Outputs interrupted by a media core restart. They start again when it is back.";
            OutputSessionStatus = OutputStatus;
        }
    }

    // --- ITransportDispatcher: preserve the exact RunOnUiThread marshalling semantics ---
    void ITransportDispatcher.RunOnUiThread(Action action) => RunOnUiThread(action);

    // --- ITransportHost: bound transport state (stays [ObservableProperty] on StudioViewModel) ---
    bool ITransportHost.Recording
    {
        get => RecordingRequested;
        set => RecordingRequested = value;
    }

    bool ITransportHost.Streaming
    {
        get => StreamingRequested;
        set => StreamingRequested = value;
    }

    bool ITransportHost.ZoomCaptureSubscribed
    {
        get => ZoomCaptureSubscribed;
        set => ZoomCaptureSubscribed = value;
    }

    string ITransportHost.EngineStatus
    {
        set => EngineStatus = value;
    }

    string ITransportHost.CommandStatus
    {
        set => CommandStatus = value;
    }

    string ITransportHost.OutputStatus
    {
        get => OutputStatus;
        set => OutputStatus = value;
    }

    string ITransportHost.OutputSessionStatus
    {
        set => OutputSessionStatus = value;
    }

    string? ITransportHost.RecordingDiskWarning
    {
        set => RecordingDiskWarning = value;
    }

    string? ITransportHost.SelectedParticipantId => SelectedParticipantId;

    // --- scene / take machinery ---
    string ITransportHost.ActiveSceneId
    {
        get => ActiveSceneId;
        set => ActiveSceneId = value;
    }

    string ITransportHost.PreviewSceneId
    {
        get => PreviewSceneId;
        set => PreviewSceneId = value;
    }

    string ITransportHost.ProgramSceneSummary => ProgramSceneSummary;

    string ITransportHost.TakeTransitionLabel => TakeTransitionLabel;

    bool ITransportHost.IsSceneAvailable(string? sceneId) =>
        !string.IsNullOrWhiteSpace(sceneId) && Scenes.Any(scene => scene.Id == sceneId);

    public bool HasPendingPreviewTake => HasWorkspaceWallChanges ||
        _livePreviewDraft is not null &&
        string.Equals(_livePreviewDraftSceneId, ActiveSceneId, StringComparison.Ordinal) &&
        SceneTakeRules.HasPendingChanges(GetMutableRoutes(ActiveSceneId), _livePreviewDraft);

    bool ITransportHost.HasPendingPreviewChanges(string sceneId) =>
        string.Equals(sceneId, _livePreviewDraftSceneId, StringComparison.Ordinal) && HasPendingPreviewTake;

    private int _takeMutationDepth;
    void ITransportHost.BeginTakeMutation() { _takeMutationDepth++; CommitWorkspaceScene(); }
    void ITransportHost.EndTakeMutation() => _takeMutationDepth--;
    void ITransportHost.RequestTakeReconciliation() => QueueProductionSyncRetry("take-rollback");
    void ITransportHost.QueueProductionSyncRetry(string reason) => QueueProductionSyncRetry(reason);

    // Capture originals now, then seal ownership after the local Take mutations.
    // A rollback must not erase edits made while the media-core reply was pending.
    Func<Func<bool>> ITransportHost.CaptureTakeRollback()
    {
        var workspaceDraft = _workspacePreviewScene;
        var workspaceBackgroundId=_workspaceBackgroundId;
        var backgrounds=_sceneBackgroundAssetIds.ToDictionary(p=>p.Key,p=>p.Value);
        var originalProgramScene = ProgramScene;
        var originalPreviewScene = StoredPreviewScene;
        var program = ActiveSceneId;
        var preview = PreviewSceneId;
        var programRoutes = GetMutableRoutes(program).Select(route => route.Clone()).ToList();
        var previewRoutes = GetMutableRoutes(preview).Select(route => route.Clone()).ToList();
        var draft = _livePreviewDraft?.Select(route => route.Clone()).ToList();
        var draftScene = _livePreviewDraftSceneId;
        return () =>
        {
            var attemptedProgramScene = _scenes.FirstOrDefault(s=>s.Id==program);
            var attemptedPreviewScene = _scenes.FirstOrDefault(s=>s.Id==preview);
            var attemptedProgram = ActiveSceneId;
            var attemptedPreview = PreviewSceneId;
            var expectedProgram = GetMutableRoutes(program).Select(route => route.Clone()).ToList();
            var expectedPreview = GetMutableRoutes(preview).Select(route => route.Clone()).ToList();
            var expectedDraft = _livePreviewDraft?.Select(route => route.Clone()).ToList();
            var expectedWorkspaceDraft=_workspacePreviewScene;
            return () =>
            {
                if (!((ITransportHost)this).IsSceneAvailable(program) ||
                    !((ITransportHost)this).IsSceneAvailable(preview) ||
                    ActiveSceneId != attemptedProgram ||
                    !ReferenceEquals(expectedWorkspaceDraft,_workspacePreviewScene) ||
                    !ReferenceEquals(attemptedProgramScene,_scenes.FirstOrDefault(s=>s.Id==program)) ||
                    !ReferenceEquals(attemptedPreviewScene,_scenes.FirstOrDefault(s=>s.Id==preview)) ||
                    SceneTakeRules.HasPendingChanges(expectedProgram, GetMutableRoutes(program)) ||
                    SceneTakeRules.HasPendingChanges(expectedPreview, GetMutableRoutes(preview)) ||
                    SceneTakeRules.HasPendingChanges(expectedDraft ?? [], _livePreviewDraft ?? []))
                    return false;
                _takeMutationDepth++;
                try
                {
                    var stillOwnsPreview = PreviewSceneId == attemptedPreview;
                    var programIndex=_scenes.IndexOf(attemptedProgramScene!);if(programIndex>=0)_scenes[programIndex]=originalProgramScene;
                    var previewIndex=_scenes.IndexOf(attemptedPreviewScene!);if(previewIndex>=0)_scenes[previewIndex]=originalPreviewScene;
                    ActiveSceneId = program;
                    if (stillOwnsPreview) PreviewSceneId = preview;
                    GetMutableRoutes(program).Clear();
                    GetMutableRoutes(program).AddRange(programRoutes);
                    if (program != preview)
                    {
                        GetMutableRoutes(preview).Clear();
                        GetMutableRoutes(preview).AddRange(previewRoutes);
                    }
                    foreach(var id in new[]{program,preview}){if(backgrounds.TryGetValue(id,out var asset))_sceneBackgroundAssetIds[id]=asset;else _sceneBackgroundAssetIds.Remove(id);}
                    if (stillOwnsPreview)
                    {
                        _workspaceBackgroundId=workspaceBackgroundId;
                        _workspacePreviewScene=workspaceDraft;
                        _livePreviewDraft = draft;
                        _livePreviewDraftSceneId = draftScene;
                    }
                    RefreshPreviewRoutingState();
                    OnPropertyChanged(nameof(CanTake));
                    TakeCommand.NotifyCanExecuteChanged();
                    return true;
                }
                finally { _takeMutationDepth--; }
            };
        };
    }

    void ITransportHost.CopyPreviewRoutesToScene(string sceneId) => CopyPreviewRoutesToScene(sceneId);

    bool ITransportHost.PromoteProgramMediaRouteToPlayback(IReadOnlyList<string> wentLiveMediaAssetIds) =>
        PromoteProgramMediaRouteToPlayback(wentLiveMediaAssetIds);

    void ITransportHost.RefreshPreviewRoutingState() => RefreshPreviewRoutingState();

    // Explicit forwarder: satisfies the host seam without widening the god file's public surface.
    IReadOnlyList<SourceRoute> ITransportHost.GetResolvedProgramRoutes() => GetResolvedProgramRoutes();

    // A pure set diff (#535 slice 3b) — the shell no longer keeps a go-live generation, and a
    // rollback deliberately does not rewind the CORE's transport state: a clip that rolled on an
    // unconfirmed Take may really have gone to air.
    IReadOnlyList<string> ITransportHost.AssetsEnteringProgram(IReadOnlyList<SourceRoute> previousProgramRoutes) =>
        MediaRoutePlaybackService.AssetsEnteringProgram(previousProgramRoutes, GetResolvedProgramRoutes());

    void ITransportHost.RefreshMediaBinPlaybackIndicators(IReadOnlyList<SourceRoute> previousProgramRoutes) =>
        RefreshMediaBinPlaybackIndicators(previousProgramRoutes);

    // T1.3 (#430): the scene rollback above does not own the media selection; the coordinator
    // captures it around the Take and TakeMediaSelectionRollback decides what stands.
    MediaSelectionState ITransportHost.CaptureMediaSelection() =>
        new(
            SelectedMediaAssetId,
            SelectedMediaAssetName,
            SelectedMediaAssetPath,
            SelectedMediaAssetKind,
            SelectedMediaAssetId is { Length: > 0 } assetId && FindMediaAsset(assetId)?.SupportsPlayback == true,
            SelectedMediaAssetPlaying,
            MediaPlaybackStatus);

    IReadOnlyList<NativeMediaCoreMediaSource> ITransportHost.MediaSources => LatestMediaSources;

    void ITransportHost.RestoreMediaSelectionAfterRollback(MediaSelectionState selection)
    {
        SelectedMediaAssetId = selection.AssetId;
        SelectedMediaAssetName = selection.Name;
        SelectedMediaAssetPath = selection.Path;
        SelectedMediaAssetKind = selection.Kind;
        SelectedMediaAssetPlaying = selection.Playing;
        MediaPlaybackStatus = selection.Status;
        // One rebuild: the restored Program changes every row's on-air state, not just the selection's.
        MediaBinGroups = ApplyMediaSelection(MediaBinGroups);

        OnPropertyChanged(nameof(MediaBinGroups));
        OnPropertyChanged(nameof(HasSelectedMediaAsset));
        OnPropertyChanged(nameof(SelectedMediaAssetSummary));
        OnPropertyChanged(nameof(MediaPlaybackButtonLabel));
        OnPropertyChanged(nameof(MediaCueButtonLabel));
        OnPropertyChanged(nameof(CanAddSelectedMediaAssetToPreview));
        OnPropertyChanged(nameof(CanToggleSelectedMediaPlayback));
        OnPropertyChanged(nameof(IsMediaAssetPlaying));
        OnPropertyChanged(nameof(MediaPlaybackStatus));
        RefreshMultiviewGridTiles();
    }

    // --- media-core lifecycle + sync (stay on the god file; the coordinator calls through) ---
    Task ITransportHost.EnsureMediaCoreRunningAsync(string startingStatus) =>
        EnsureMediaCoreRunningAsync(startingStatus);

    bool ITransportHost.PreparingShotLayout => _graphicsPlayout?.LayoutPreparing == true;
    GraphicsPreparedLayout? ITransportHost.PreparedShotLayout => _graphicsPlayout?.PreparedLayout;

    GraphicsLayoutTakeRequest? ITransportHost.CreateGuardedTake(GraphicsPreparedLayout prepared)
    {
        if (!GraphicsPlayout.IsPreparedLayoutCurrent(prepared, CaptureLayoutPreviewStamp()))
            return null;
        var preview = _bridge.LastSnapshot?.PreviewScene;
        var keepProgram = prepared.Layout.SceneId.Length == 0;
        if (!keepProgram && (preview?.SceneId != prepared.Layout.SceneId || preview.Revision <= 0))
            return null;
        return new(prepared.AttemptId, new(prepared.CoreEpoch, keepProgram ? ActiveSceneId : prepared.Layout.SceneId,
            preview?.Revision ?? 0, keepProgram, prepared.Layout.PlayOutOthers, prepared.Cues));
    }

    Task<NativeMediaCoreStateSnapshot> ITransportHost.SyncGuardedTakeAsync(GraphicsLayoutTakeRequest request) =>
        SyncActiveSceneAsync("take", request);

    Task<NativeMediaCoreStateSnapshot> ITransportHost.ObserveGuardedTakeAsync() => _bridge.PollSnapshotAsync();

    void ITransportHost.NotifyGuardedTakeChanged()
    {
        OnPropertyChanged(nameof(GraphicsLayoutTakePending));
        OnPropertyChanged(nameof(CanTake));
        TakeCommand.NotifyCanExecuteChanged();
    }

    async Task ITransportHost.FinishGuardedTakeAsync(string operationId, bool committed)
    {
        if (committed) GraphicsPlayout.ConfirmLayoutTake(operationId);
        else if (GraphicsPlayout.PreparedLayout?.AttemptId == operationId) await GraphicsPlayout.CancelLayoutAsync();
    }

    Task<NativeMediaCoreStateSnapshot> ITransportHost.SyncActiveSceneAsync(string? reason) =>
        SyncActiveSceneAsync(reason);

    Task<Dictionary<string, object?>> ITransportHost.BuildSpinePayloadAsync(CancellationToken cancellationToken) => CaptureUiOwnedAsync(BuildSpinePayload, cancellationToken);

    void ITransportHost.UnsubscribeZoomCapture(string status) => UnsubscribeZoomCapture(status);

    void ITransportHost.NotifySurfacesCaptureSubscribed(bool subscribed, string? compositorRenderer) =>
        _surfaces.SetZoomCaptureSubscribed(subscribed, compositorRenderer);

    void ITransportHost.NotifySurfacesPreviewParticipant(string? participantId) =>
        _surfaces.SetPreviewParticipant(participantId);

    void ITransportHost.RefreshSdkReadiness() => Settings.RefreshSdkReadiness();

    void ITransportHost.RefreshSurfaceBindings() => RefreshSurfaceBindings();

    void ITransportHost.RefreshTransportState() => RefreshTransportState();

    void ITransportHost.RefreshOutputStatus() => RefreshOutputStatus();

    // --- recording pre-flight + stream destinations ---
    bool ITransportHost.TryEvaluateRecordingDiskPreflight(out IsoDiskPreflightResult result) =>
        TryEvaluateRecordingDiskPreflight(out result);

    IReadOnlyList<string> ITransportHost.BuildSelectedStreamDestinations(bool validatedOnly) =>
        BuildSelectedStreamDestinations(validatedOnly);

    string? ITransportHost.ValidateStreamDestinations() => ValidateStreamDestinations();

    // --- command CanExecute pokes (commands stay generated on StudioViewModel) ---
    void ITransportHost.NotifyRecordingCommandCanExecuteChanged() =>
        ToggleRecordingCommand.NotifyCanExecuteChanged();

    void ITransportHost.NotifyStreamingCommandCanExecuteChanged() =>
        ToggleStreamingCommand.NotifyCanExecuteChanged();

    // --- log-line data (kept byte-identical to the original bodies) ---
    string ITransportHost.RecordingLogFormat => NormalizeRecordingFormat(RecordingFormat);

    double ITransportHost.RecordingLogBitrateMbps => NormalizeOutputTargetBitrateMbps(RecordingTargetBitrateMbps);

    string ITransportHost.RecordingVideoCodec => RecordingVideoCodec;

    bool ITransportHost.StreamRtmpEnabled => StreamRtmpEnabled;

    bool ITransportHost.StreamSrtEnabled => StreamSrtEnabled;

    double ITransportHost.StreamLogBitrateMbps => NormalizeStreamTargetBitrateMbps(StreamTargetBitrateMbps);

    string ITransportHost.StreamVideoCodec => StreamVideoCodec;

    string ITransportHost.StreamEncoderMode => StreamEncoderMode;

    string ITransportHost.FormatStreamDestinationTelemetry(IReadOnlyList<string> destinations) =>
        FormatStreamDestinationTelemetry(destinations);
}
