using System.ComponentModel;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// The Zoom feed (#1538 phase 2, docs/reference/zoom-feed.md "Shell (lane L4)"): the Output page row, its credentials,
/// <c>state.zoomFeed</c>, the "Zoom feed" A1 strip's routing and the return card's forced exclusion.
/// </summary>
public sealed partial class StudioViewModel
{
    /// <summary>The feed account's token file, beside the operator's <c>zoom-oauth.json</c> (same DPAPI protection).</summary>
    public const string ZoomFeedAccountTokenFileName = "zoom-feed-account.json";

    /// <summary>A1 strip and routing-row label for <see cref="MixerChannelSetPolicy.ZoomFeedSourceId"/>.</summary>
    public const string ZoomFeedLabel = "Zoom feed";

    private ZoomOAuthService? _zoomFeedOAuth;
    private bool _zoomFeedWired;
    private bool _restoringZoomFeed;
    private string? _lastZoomFeedReturnBusId;
    private string _lastZoomFeedSignature = string.Empty;
    // The operator's routing of the zoom-feed row once they have touched it (persisted as
    // ProductionOutputPreferences.ZoomFeedRouting); null = never touched, so the default Program sends are seeded.
    private List<PersistedAudioRoutingSend>? _zoomFeedRouting;
    private bool _zoomFeedRoutingRestorePending;

    public ZoomFeedViewModel ZoomFeed { get; } = new();

    /// <summary>Raised when the feed's status, return, error or audio back changes (a control state push).</summary>
    public event Action? ZoomFeedChanged;

    private void InitializeZoomFeed(ZoomOAuthAppCoordinator coordinator, bool interactive)
    {
        if (_zoomFeedWired) return;
        _zoomFeedWired = true;
        _zoomFeedOAuth = new ZoomOAuthService(
            new FileZoomTokenStore(
                CoreVideoAppData.PathOf(ZoomFeedAccountTokenFileName),
                encrypt: DpapiSecretProtector.Protect,
                decrypt: DpapiSecretProtector.Unprotect),
            openUrl: ExternalUriLauncher.OpenAsync);
        coordinator.AttachFeedAccount(_zoomFeedOAuth, error => RunOnUiThread(() =>
        {
            if (error is not null) ZoomFeed.CommandError = error;
            _ = RefreshZoomFeedAccountAsync();
        }));
        ZoomFeed.Attach(JoinZoomFeedAsync, LeaveZoomFeedAsync, SignInZoomFeedAccountAsync, SignOutZoomFeedAccountAsync);
        ZoomFeed.PropertyChanged += OnZoomFeedPropertyChanged;
        if (interactive) _ = RefreshZoomFeedAccountAsync();
    }

    private void OnZoomFeedPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        switch (e.PropertyName)
        {
            case nameof(ZoomFeedViewModel.DisplayName) or nameof(ZoomFeedViewModel.ReturnBusId) or nameof(ZoomFeedViewModel.UseFeedAccount):
                if (!_restoringZoomFeed) SaveProductionOutputPreferences();
                break;
            case nameof(ZoomFeedViewModel.State) or nameof(ZoomFeedViewModel.CommandError):
                OnZoomFeedStateChanged();
                break;
        }
    }

    /// <summary>The A1 return card shows the core's forced exclusion; the control state pushes on a real change only
    /// (the counters ride along with other pushes, never at snapshot rate).</summary>
    private void OnZoomFeedStateChanged()
    {
        var feedReturn = ZoomFeed.ActiveReturnBusId;
        if (!string.Equals(feedReturn, _lastZoomFeedReturnBusId, StringComparison.Ordinal))
        {
            _lastZoomFeedReturnBusId = feedReturn;
            AudioRoutingMatrix.SetZoomFeedReturn(feedReturn);
        }
        var state = ZoomFeed.State;
        var signature = $"{ZoomFeed.Status}|{state?.Error}|{state?.ReturnBusId}|{state?.AudioBack}|{state?.Video}|" +
            $"{state?.SendWidth}x{state?.SendHeight}@{state?.SendFps}|{ZoomFeed.CommandError}";
        if (signature == _lastZoomFeedSignature) return;
        var previousStatus = _lastZoomFeedSignature.Split('|')[0];
        _lastZoomFeedSignature = signature;
        if (previousStatus != ZoomFeed.Status)
            LaunchLog.Write($"zoom-feed: status {ZoomFeed.Status}{(string.IsNullOrWhiteSpace(state?.Error) ? "" : $" error='{state!.Error}'")} return={state?.ReturnBusId ?? "-"}");
        ZoomFeedChanged?.Invoke();
    }

    /// <summary>Copies the core's <c>zoomFeed</c> node into the row (UI thread, snapshot apply).</summary>
    private void ApplyZoomFeedSnapshot(NativeMediaCoreStateSnapshot snapshot) => ZoomFeed.ApplyCoreState(snapshot.ZoomFeed);

    internal ControlZoomFeedState ZoomFeedForControl() => ZoomFeed.ToControlState();

    private async Task JoinZoomFeedAsync()
    {
        var feed = ZoomFeed;
        feed.CommandError = null;
        var link = feed.MeetingLink;
        var name = feed.DisplayName;
        var busId = feed.ReturnBusId;
        var useAccount = feed.UseFeedAccount;
        var synthetic = SyntheticZoomJoin.AllowedNow();
        try
        {
            ZoomJoinCredentials? operatorCredentials = null;
            ZoomJoinCredentials? accountCredentials = null;
            if (!synthetic && useAccount)
            {
                if (_zoomFeedOAuth is null) throw new InvalidOperationException("Sign in the feed account.");
                accountCredentials = await _zoomFeedOAuth.EnsureJoinCredentialsAsync();
                if (string.IsNullOrWhiteSpace(accountCredentials.UserZak))
                {
                    await RefreshZoomFeedAccountAsync();
                    feed.CommandError = "Sign in the feed account.";
                    LaunchLog.Write("zoom-feed: join blocked (feed account not signed in)");
                    return;
                }
            }
            else if (!synthetic)
            {
                // Guest: the app's SDK JWT only (it authorises the app, not a user). The operator's ZAK is never read.
                operatorCredentials = await _zoomOAuth.EnsureJoinCredentialsAsync();
            }

            var payload = ZoomFeedJoinPayload.Build(link, name, busId, useAccount, operatorCredentials, accountCredentials, synthetic);
            LaunchLog.Write(
                $"zoom-feed: join requested return={busId} account={(useAccount ? "feed" : "guest")} synthetic={synthetic} " +
                $"jwt={(payload.ContainsKey("sdkJwt") ? "set" : "none")} zak={(payload.ContainsKey("userZak") ? "set" : "none")}");
            var result = await _bridge.ZoomFeedJoinAsync(payload);
            ApplyZoomFeedCommandResult("join", result);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"zoom-feed: join failed: {ex.Message}");
            RunOnUiThread(() => feed.CommandError = ex.Message);
        }
    }

    private async Task LeaveZoomFeedAsync()
    {
        try
        {
            LaunchLog.Write("zoom-feed: leave requested");
            var result = await _bridge.ZoomFeedLeaveAsync();
            ApplyZoomFeedCommandResult("leave", result);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"zoom-feed: leave failed: {ex.Message}");
            RunOnUiThread(() => ZoomFeed.CommandError = ex.Message);
        }
    }

    private void ApplyZoomFeedCommandResult(string verb, ZoomFeedCommandResult result)
    {
        if (!result.Ok) LaunchLog.Write($"zoom-feed: {verb} refused: {result.Error}");
        RunOnUiThread(() =>
        {
            if (result.State is { } state) ZoomFeed.ApplyCoreState(state);
            ZoomFeed.CommandError = result.Ok ? null : result.Error;
        });
    }

    private async Task SignInZoomFeedAccountAsync()
    {
        if (_zoomFeedOAuth is null) return;
        try
        {
            LaunchLog.Write("zoom-feed: feed account sign-in started");
            await _zoomFeedOAuth.BeginAuthorizationAsync();
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"zoom-feed: feed account sign-in failed: {ex.Message}");
            RunOnUiThread(() => ZoomFeed.CommandError = ex.Message);
        }
    }

    private async Task SignOutZoomFeedAccountAsync()
    {
        if (_zoomFeedOAuth is null) return;
        try
        {
            await _zoomFeedOAuth.SignOutAsync();
            LaunchLog.Write("zoom-feed: feed account signed out");
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"zoom-feed: feed account sign-out failed: {ex.Message}");
        }
        await RefreshZoomFeedAccountAsync();
    }

    private async Task RefreshZoomFeedAccountAsync()
    {
        if (_zoomFeedOAuth is null) return;
        try
        {
            var status = await _zoomFeedOAuth.GetStatusAsync().ConfigureAwait(false);
            RunOnUiThread(() => ZoomFeed.FeedAccountSignedIn = status.SignedIn);
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"zoom-feed: feed account status failed: {ex.Message}");
        }
    }

    private void RestoreZoomFeed(ZoomFeedPreference? saved)
    {
        _restoringZoomFeed = true;
        try { ZoomFeedPreferences.Apply(ZoomFeed, saved); }
        finally { _restoringZoomFeed = false; }
    }

    // ---- The "Zoom feed" A1 strip (zoom-feed) --------------------------------------------------------------------------

    /// <summary>
    /// The zoom-feed routing row. Meeting B's sound is in no other strip, so its Program sends are seeded in every Zoom
    /// audio mode, but only while the operator has never touched the row; once they have, the row stages nothing and
    /// their routing (restored by <see cref="RestoreZoomFeedRouting"/>) stands.
    /// </summary>
    internal static RoutingSource ZoomFeedRowSource(bool owned, string label) =>
        new(MixerChannelSetPolicy.ZoomFeedSourceId, label, DefaultUnrouted: owned);

    /// <summary>Seeds the Zoom feed strip's Program sends (master, pgm-l, pgm-r, stream, mon) at unity while the operator
    /// has never touched its row. An operator's own gain on a bus survives.</summary>
    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultZoomFeedRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends, bool operatorOwnsRouting)
    {
        if (operatorOwnsRouting) return sends;
        const string sourceId = MixerChannelSetPolicy.ZoomFeedSourceId;
        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var completed = sends.ToList();
        foreach (var busId in requiredBusIds)
        {
            if (!completed.Any(send =>
                    string.Equals(send.SourceId, sourceId, StringComparison.Ordinal) &&
                    string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
            {
                completed.Add(new MediaCoreAudioRoutingSendWire(sourceId, busId, 0));
            }
        }
        return completed;
    }

    internal static List<PersistedAudioRoutingSend>? CaptureZoomFeedRouting(AudioRoutingMatrixViewModel matrix) =>
        matrix.RowSends(MixerChannelSetPolicy.ZoomFeedSourceId)?
            .Select(send => new PersistedAudioRoutingSend { BusId = send.BusId, GainDb = send.GainDb })
            .ToList();

    internal static bool RestoreZoomFeedRouting(AudioRoutingMatrixViewModel matrix, IReadOnlyList<PersistedAudioRoutingSend> routing) =>
        matrix.RestoreRowSends(MixerChannelSetPolicy.ZoomFeedSourceId,
            routing.Where(send => !string.IsNullOrWhiteSpace(send.BusId))
                .Select(send => (send.BusId, send.GainDb)).ToList());

    /// <summary>An operator edit on the "Zoom feed" row makes its routing the operator's (saved, never re-seeded).</summary>
    private void RememberZoomFeedRoutingEdit(AudioRoutingCrosspointViewModel cell)
    {
        if (!string.Equals(cell.SourceId, MixerChannelSetPolicy.ZoomFeedSourceId, StringComparison.Ordinal)) return;
        _zoomFeedRouting = CaptureZoomFeedRouting(AudioRoutingMatrix) ?? [];
        _zoomFeedRoutingRestorePending = false;
        SaveProductionOutputPreferences();
    }

    private void RestoreZoomFeedRoutingIfPending()
    {
        if (!_zoomFeedRoutingRestorePending || _zoomFeedRouting is not { } routing) return;
        if (RestoreZoomFeedRouting(AudioRoutingMatrix, routing))
        {
            _zoomFeedRoutingRestorePending = false;
            RefreshAudioProcessingTargets();
        }
    }

    private void LoadZoomFeedRoutingPreferences(ProductionOutputPreferences preferences)
    {
        _zoomFeedRouting = preferences.ZoomFeedRouting?.ToList();
        _zoomFeedRoutingRestorePending = _zoomFeedRouting is not null;
        RestoreZoomFeedRoutingIfPending();
    }
}

/// <summary>Maps the Zoom feed row to and from its saved settings (the meeting link is never saved).</summary>
public static class ZoomFeedPreferences
{
    public static ZoomFeedPreference From(ZoomFeedViewModel feed) => new()
    {
        DisplayName = feed.DisplayName.Trim(),
        ReturnBusId = feed.ReturnBusId,
        UseFeedAccount = feed.UseFeedAccount
    };

    public static void Apply(ZoomFeedViewModel feed, ZoomFeedPreference? saved) =>
        feed.Restore(saved?.DisplayName, saved?.ReturnBusId, saved?.UseFeedAccount ?? false);
}
