using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.ViewModels.Transport;

/// <summary>
/// A minimal UI-thread marshalling seam so <see cref="TransportCoordinator"/> can preserve the
/// exact <c>RunOnUiThread</c> semantics of the original StudioViewModel command bodies (the
/// transport commands <c>ConfigureAwait(false)</c> then marshal every bound-property write back
/// to the UI thread — the 0xc000027b rule). The production implementation forwards to
/// StudioViewModel's private <c>RunOnUiThread</c> (DispatcherQueue); tests supply an inline one.
/// </summary>
public interface ITransportDispatcher
{
    void RunOnUiThread(Action action);
}

/// <summary>
/// The cross-cluster surface <see cref="TransportCoordinator"/> needs from the owning
/// <c>StudioViewModel</c> — the bound transport state it writes, the scene-draft/Take machinery,
/// the media-core lifecycle + sync entry points, the readout refreshes, and the command
/// <c>NotifyCanExecuteChanged</c> pokes. StudioViewModel implements this over <c>this</c> (the
/// PR1 Overlays/MagicScene sub-VM pattern). Keeping it an interface is what makes the coordinator
/// independently constructible for the characterization tests the god object never allowed.
///
/// Move-only: every member mirrors an existing StudioViewModel property/method; the coordinator
/// just routes the original bodies through it instead of <c>this</c>.
/// </summary>
public interface ITransportHost
{
    // --- transport bound state (the command bodies read/write these; they stay
    //     [ObservableProperty] on StudioViewModel so XAML x:Bind is unchanged) ---
    // These legacy host names carry DESIRED activity. The shell implements them
    // using RecordingRequested/StreamingRequested, never its live indicators.
    bool Recording { get; set; }

    bool Streaming { get; set; }

    bool ZoomCaptureSubscribed { get; set; }

    string EngineStatus { set; }

    string CommandStatus { set; }

    string OutputStatus { get; set; }

    string OutputSessionStatus { set; }

    string? RecordingDiskWarning { set; }

    string? SelectedParticipantId { get; }

    // --- scene / take machinery ---
    string ActiveSceneId { get; set; }

    string PreviewSceneId { get; set; }

    string ProgramSceneSummary { get; }

    string TakeTransitionLabel { get; }

    bool IsSceneAvailable(string? sceneId);

    bool HasPendingPreviewChanges(string sceneId);

    Func<Func<bool>> CaptureTakeRollback();

    void BeginTakeMutation();
    void EndTakeMutation();
    void RequestTakeReconciliation();

    // Re-arms a production sync that was skipped for backpressure through the retry worker.
    // A skipped sync was NOT delivered, and with Engine off nothing else repeats it.
    void QueueProductionSyncRetry(string reason);

    void CopyPreviewRoutesToScene(string sceneId);

    // Hands a clip that WENT LIVE to the playback selection (and plays it). An empty list is a
    // no-op: a clip that stayed on Program is never un-paused by a Take. Returns true iff it
    // actually promoted something (and therefore already rebuilt MediaBinGroups) — callers use
    // this to avoid a redundant RefreshMediaBinPlaybackIndicators call in the same Take.
    bool PromoteProgramMediaRouteToPlayback(IReadOnlyList<string> wentLiveMediaAssetIds);

    void RefreshPreviewRoutingState();

    // The Program scene's resolved routes right now. TakeAsync reads this BEFORE the swap so
    // the go-live policy can tell which clips ENTER Program (and roll) from those that stay.
    IReadOnlyList<SourceRoute> GetResolvedProgramRoutes();

    // The media asset ids this Take brought ONTO Program (#535 slice 3b). A pure set diff over
    // the resolved routes — the shell keeps no go-live generation and no playback key, because
    // the core decides what an arriving media source does. Used only to move the bin selection.
    IReadOnlyList<string> AssetsEnteringProgram(IReadOnlyList<SourceRoute> previousProgramRoutes);

    // Re-projects the media bin's real on-air playing indicator, and clears the SELECTED
    // asset's local playing flag/status if IT is the one that left Program (T1.2 task 3,
    // controller ruling). Called after AssetsEnteringProgram only when the caller has
    // decided a refresh is actually needed (the Program media SET changed AND
    // PromoteProgramMediaRouteToPlayback did not already refresh) — never unconditionally, so
    // an automated Magic Scene Take between two non-media scenes does not rebuild the bin on
    // every cut. `previousProgramRoutes` is the pre-swap snapshot TakeAsync/UpdateScene already
    // captured, needed to tell whether the SELECTED asset specifically was on Program before
    // and is not after. An operator event, never a frame-rate path.
    void RefreshMediaBinPlaybackIndicators(IReadOnlyList<SourceRoute> previousProgramRoutes);

    // --- media selection across a rolled-back Take (T1.3, #430) ---
    // The selected media asset as it stands right now. TakeAsync captures it before and after
    // the local Take mutations so a rollback can put back what the Take changed.
    MediaSelectionState CaptureMediaSelection();

    // The core's per-source media transport rows from the latest snapshot (#535 slice 3b).
    // This is the ONLY on-air truth for a Program clip; the shell keeps no paused set.
    IReadOnlyList<NativeMediaCoreMediaSource> MediaSources { get; }

    // Applies the selection TakeMediaSelectionRollback resolved after a successful rollback,
    // and rebuilds the media bin ONCE so every row shows its restored on-air state. An operator
    // event (a failed Take), never a frame-rate path.
    void RestoreMediaSelectionAfterRollback(MediaSelectionState selection);

    // --- media-core lifecycle + sync (stay on the god file; the coordinator calls through) ---
    Task EnsureMediaCoreRunningAsync(string startingStatus);

    Task<NativeMediaCoreStateSnapshot> SyncActiveSceneAsync(string? reason = null);

    /// <summary>The Take's sync. <paramref name="transitionOverride"/> (remote transport.cut: "cut") replaces the selected
    /// transition for this one Take only; null = the selected transition (the same sync as before).</summary>
    Task<NativeMediaCoreStateSnapshot> SyncTakeAsync(string? transitionOverride) =>
        transitionOverride is null
            ? SyncActiveSceneAsync("take")
            : throw new NotSupportedException("This transport host cannot override the Take transition.");
    bool PreparingShotLayout => false;
    GraphicsPreparedLayout? PreparedShotLayout => null;
    GraphicsLayoutTakeRequest? CreateGuardedTake(GraphicsPreparedLayout prepared) => null;
    Task<NativeMediaCoreStateSnapshot> SyncGuardedTakeAsync(GraphicsLayoutTakeRequest request) =>
        throw new InvalidOperationException("Guarded Take is unavailable.");
    Task<NativeMediaCoreStateSnapshot> ObserveGuardedTakeAsync() =>
        throw new InvalidOperationException("Guarded Take observation is unavailable.");
    Task FinishGuardedTakeAsync(string operationId, bool committed) => Task.CompletedTask;
    void NotifyGuardedTakeChanged() { }

    Task<Dictionary<string, object?>> BuildSpinePayloadAsync(CancellationToken cancellationToken);

    void UnsubscribeZoomCapture(string status);

    void NotifySurfacesCaptureSubscribed(bool subscribed, string? compositorRenderer);

    void NotifySurfacesPreviewParticipant(string? participantId);

    void RefreshSdkReadiness();

    void RefreshSurfaceBindings();

    void RefreshTransportState();

    void RefreshOutputStatus();

    // --- recording pre-flight + stream destinations ---
    bool TryEvaluateRecordingDiskPreflight(out IsoDiskPreflightResult result);

    IReadOnlyList<string> BuildSelectedStreamDestinations(bool validatedOnly);

    string? ValidateStreamDestinations();

    // --- command CanExecute pokes (commands stay generated on StudioViewModel) ---
    void NotifyRecordingCommandCanExecuteChanged();

    void NotifyStreamingCommandCanExecuteChanged();

    // --- log-line data (kept identical to the original bodies) ---
    string RecordingLogFormat { get; }

    double RecordingLogBitrateMbps { get; }

    string RecordingVideoCodec { get; }

    bool StreamRtmpEnabled { get; }

    bool StreamSrtEnabled { get; }

    double StreamLogBitrateMbps { get; }

    string StreamVideoCodec { get; }

    string StreamEncoderMode { get; }

    string FormatStreamDestinationTelemetry(IReadOnlyList<string> destinations);
}
