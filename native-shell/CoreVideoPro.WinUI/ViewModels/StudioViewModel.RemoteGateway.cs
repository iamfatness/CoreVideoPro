using System.Collections.ObjectModel;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>One crew member connected through CVP Remote (Settings > Remote, "Connected now").</summary>
public sealed class RemoteCrewRow
{
    public RemoteCrewRow(string name, string role)
    {
        Name = name;
        Role = RoleLabel(role);
    }

    public string Name { get; }
    public string Role { get; }
    public string AccessibleName => $"{Name}, {Role}";

    internal static string RoleLabel(string role) => (role ?? "").Trim().ToLowerInvariant() switch
    {
        "td" => "TD",
        "a1" => "A1",
        "a2" => "A2",
        "gfx" => "GFX",
        "producer" => "Producer",
        "eic" => "EIC",
        "talent" => "Talent",
        "" => "Crew",
        var other => other.Length > 1 ? char.ToUpperInvariant(other[0]) + other[1..] : other.ToUpperInvariant()
    };
}

/// <summary>
/// Settings > Remote: connect CVP to the hosted CVP Remote gateway (remote.corevideo.io) without
/// environment variables. "Allow remote crew", the gateway URL and the show id persist in the app
/// settings file; the show secret goes to its own DPAPI file only (<see cref="DpapiGatewaySecretStore"/>)
/// and is never bound back to the UI. <see cref="RemoteGatewayController"/> starts, stops and restarts
/// the link live. Every change is handed to the controller from the UI thread, in order: the
/// controller records it synchronously and applies the newest state last on the thread pool (no
/// secret-store I/O on the UI thread). Its <c>Changed</c> event (any thread) is coalesced onto one
/// low-priority UI turn. COREVIDEO_GATEWAY_URL/SHOW/KEY, when set, still win (the panel says which).
/// </summary>
public sealed partial class StudioViewModel
{
    private RemoteGatewayController? _remoteGateway;
    private bool _remoteEnabled;
    private string _remoteGatewayUrl = GatewaySettingsResolver.DefaultUrl;
    private string _remoteShowId = "";
    private bool _remoteViewQueued;
    private readonly object _remoteViewGate = new();
    private string _remoteCrewSignature = "";
    private readonly RemoteActionErrors _remoteErrors = new();

    internal RemoteGatewayController RemoteGateway => _remoteGateway ??= CreateRemoteGateway();

    private BridgeRemoteVideoOutput? _remoteVideo;

    /// <summary>The core's CVP Remote video (WHIP) for the gateway connector: requests go to the
    /// core as <c>set-remote-video-output</c>; status comes from every snapshot's
    /// <c>compositor.remoteVideoOutput</c>.</summary>
    internal BridgeRemoteVideoOutput RemoteVideoOutput
    {
        get
        {
            if (_remoteVideo is not null) return _remoteVideo;
            var output = new BridgeRemoteVideoOutput(_bridge.SetRemoteVideoOutputAsync, () => _bridge.Running);
            _bridge.SnapshotChanged += snapshot => output.Observe(snapshot.Compositor?.RemoteVideoOutput);
            // The engine stopping (or the core exiting) sends no snapshot: reset to off so "live"
            // never sticks.
            // Only a real stop or start counts (once per transition), never each status event.
            _bridge.StatusChanged += _ => output.ObserveRunning(_bridge.Running);
            output.Observe(_bridge.LastSnapshot?.Compositor?.RemoteVideoOutput);
            _remoteVideo = output;
            return output;
        }
    }

    /// <summary>"Video: off / starting / sending to remote viewers / failed — reason".</summary>
    public string RemoteVideoStatusLine { get; private set; } = "Video: off";

    private RemoteGatewayController CreateRemoteGateway()
    {
        var controller = new RemoteGatewayController(new DpapiGatewaySecretStore(), line => LaunchLog.Write("control: " + line));
        controller.Changed += QueueRemoteGatewayView;
        return controller;
    }

    /// <summary>Who is connected right now (from the gateway's presence frames). UI thread only.</summary>
    public ObservableCollection<RemoteCrewRow> RemoteCrewRows { get; } = new();

    public bool RemoteHasCrew => RemoteCrewRows.Count > 0;

    /// <summary>"Allow remote crew" (off by default). Persisted; applied in order by the controller.</summary>
    public bool RemoteEnabled
    {
        get => _remoteEnabled;
        set
        {
            if (_remoteEnabled == value) return;
            _remoteEnabled = value;
            OnPropertyChanged();
            SaveProductionOutputPreferences();
            ApplyRemoteGatewaySettings();
        }
    }

    public string RemoteGatewayUrl
    {
        get => _remoteGatewayUrl;
        set
        {
            var next = string.IsNullOrWhiteSpace(value) ? GatewaySettingsResolver.DefaultUrl : value.Trim();
            if (next == _remoteGatewayUrl) return;
            _remoteGatewayUrl = next;
            OnPropertyChanged();
            OnPropertyChanged(nameof(RemoteUrlError));
            OnPropertyChanged(nameof(RemoteSiteLink));
            OnPropertyChanged(nameof(RemoteAdminLink));
            OnPropertyChanged(nameof(RemoteSiteLinkLabel));
            SaveProductionOutputPreferences();
            ApplyRemoteGatewaySettings();
        }
    }

    public string RemoteShowId
    {
        get => _remoteShowId;
        set
        {
            var next = (value ?? "").Trim();
            if (next == _remoteShowId) return;
            _remoteShowId = next;
            OnPropertyChanged();
            OnPropertyChanged(nameof(RemoteShowIdError));
            OnPropertyChanged(nameof(RemoteSecretEntryEnabled));
            OnPropertyChanged(nameof(RemoteSecretEntryHint));
            SaveProductionOutputPreferences();
            ApplyRemoteGatewaySettings();
        }
    }

    public string RemoteUrlError => GatewaySettingsResolver.TryParseUrl(_remoteGatewayUrl, out _, out var problem)
        ? ""
        : GatewaySettingsResolver.UrlMessage(problem);

    public string RemoteShowIdError => _remoteShowId.Length == 0 || GatewaySettingsResolver.IsValidShowId(_remoteShowId, out var error)
        ? ""
        : error;

    public string RemoteSiteLink => GatewaySettingsResolver.TryParseUrl(_remoteGatewayUrl, out var uri, out _)
        ? GatewaySettingsResolver.WebOrigin(uri)
        : GatewaySettingsResolver.DefaultUrl;

    public string RemoteAdminLink => RemoteSiteLink + "/admin";

    /// <summary>"Open remote.corevideo.io", from the host the link actually opens.</summary>
    public string RemoteSiteLinkLabel => RemoteActionErrors.SiteLinkLabel(RemoteSiteLink);

    /// <summary>The secret box takes a paste only once a valid Show ID is entered (the admin page
    /// shows the secret once; it must never be lost to a missing show id).</summary>
    public bool RemoteSecretEntryEnabled => RemoteSettingsEditable && GatewaySettingsResolver.CanPasteSecret(_remoteShowId);

    public string RemoteSecretEntryHint => GatewaySettingsResolver.CanPasteSecret(_remoteShowId)
        ? "Paste the show secret"
        : "Enter the Show ID first";

    public bool RemoteHasSecret { get; private set; }

    public string RemoteSecretSummary { get; private set; } = "No show secret saved.";

    /// <summary>The last Remote action that failed (the secret could not be saved, no show id, ...);
    /// cleared by the next action that succeeds.</summary>
    public string RemoteError => _remoteErrors.Text;

    public bool RemoteHasError => RemoteError.Length > 0;

    public string RemoteStatusLine { get; private set; } = "Off";

    public bool RemoteEnvironmentInControl { get; private set; }

    public bool RemoteSettingsEditable => !RemoteEnvironmentInControl;

    /// <summary>Names exactly which COREVIDEO_GATEWAY_* variables are set (and which are missing).</summary>
    public string RemoteEnvironmentNote { get; private set; } = "";

    public bool RemoteCanConnect { get; private set; }

    public bool RemoteCanDisconnect { get; private set; }

    /// <summary>Saves the pasted secret for the Show ID shown in the panel (committed on focus loss or
    /// Enter, never per keystroke). UI thread. Returns true only once it is saved; on false the
    /// caller keeps the pasted text so it is not lost (the admin page shows it once).</summary>
    public async Task<bool> SaveRemoteSecretAsync(string? secret)
    {
        var trimmed = (secret ?? "").Trim();
        if (trimmed.Length == 0) return false;
        var show = _remoteShowId;
        if (!GatewaySettingsResolver.CanPasteSecret(show))
        {
            ReportRemoteResult(RemoteAction.SaveSecret, new InvalidOperationException("no valid Show ID"));
            return false;
        }

        Task task;
        try
        {
            task = RemoteGateway.ReplaceSecretAsync(show, trimmed);
        }
        catch (Exception ex)
        {
            task = Task.FromException(ex);
        }

        return await ObserveRemoteGatewayAsync(task, RemoteAction.SaveSecret);
    }

    public void ConnectRemote() => RunRemoteGateway(() => RemoteGateway.ConnectAsync(), RemoteAction.Connect);

    public void DisconnectRemote() => RunRemoteGateway(() => RemoteGateway.DisconnectAsync(), RemoteAction.Disconnect);

    /// <summary>MainWindow, when the control surface itself failed: the panel says why the link is
    /// not connected instead of a bare "Off".</summary>
    internal void ReportRemoteGatewayUnavailable(string reason) => RemoteGateway.ReportUnavailable(reason);

    /// <summary>MainWindow, once the control surface is up: from now on a complete configuration dials.</summary>
    internal Task StartRemoteGatewayAsync(Func<GatewayClientOptions, GatewayClient> clientFactory) =>
        RemoteGateway.StartAsync(clientFactory);

    /// <summary>MainWindow, while the control surface is torn down.</summary>
    internal Task StopRemoteGatewayAsync() => _remoteGateway?.StopAsync() ?? Task.CompletedTask;

    private void RestoreRemoteGateway(bool enabled, string? url, string? showId)
    {
        _remoteEnabled = enabled;
        _remoteGatewayUrl = string.IsNullOrWhiteSpace(url) ? GatewaySettingsResolver.DefaultUrl : url.Trim();
        _remoteShowId = (showId ?? "").Trim();
        RunRemoteGateway(() => RemoteGateway.Restore(CurrentRemoteGatewaySettings()), RemoteAction.LoadSettings);
    }

    private GatewaySettings CurrentRemoteGatewaySettings() => new(_remoteEnabled, _remoteGatewayUrl, _remoteShowId);

    private void ApplyRemoteGatewaySettings()
    {
        var settings = CurrentRemoteGatewaySettings();
        RunRemoteGateway(() => RemoteGateway.ApplySettingsAsync(settings), RemoteAction.ApplySettings);
    }

    /// <summary>Starts the controller call ON THE CALLER'S (UI) THREAD so it records the change in
    /// order (the controller does no I/O on this thread), then observes the result off it.</summary>
    private void RunRemoteGateway(Func<Task> start, RemoteAction action)
    {
        Task task;
        try
        {
            task = start();
        }
        catch (Exception ex)
        {
            task = Task.FromException(ex);
        }

        _ = ObserveRemoteGatewayAsync(task, action);
    }

    private async Task<bool> ObserveRemoteGatewayAsync(Task task, RemoteAction action)
    {
        Exception? failure = null;
        try
        {
            await task.ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            failure = ex;
        }

        ReportRemoteResult(action, failure);
        QueueRemoteGatewayView();
        return failure is null;
    }

    /// <summary>Plain line in the panel; the raw exception to launch.log only. An error stays until
    /// the same action succeeds.</summary>
    private void ReportRemoteResult(RemoteAction action, Exception? failure)
    {
        bool changed;
        if (failure is not null)
        {
            LaunchLog.Write($"control: gateway: {action} failed ({failure.GetType().Name}: {failure.Message})");
            changed = _remoteErrors.Fail(action);
        }
        else
        {
            changed = _remoteErrors.Succeed(action);
        }

        if (!changed || _dispatcher is null || _shutdownPrepared) return;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            OnPropertyChanged(nameof(RemoteError));
            OnPropertyChanged(nameof(RemoteHasError));
        }, "remote-gateway-error");
    }

    // Any thread. Coalesced onto one low-priority UI turn.
    private void QueueRemoteGatewayView()
    {
        if (_shutdownPrepared || _dispatcher is null) return;
        lock (_remoteViewGate)
        {
            if (_remoteViewQueued) return;
            _remoteViewQueued = true;
        }

        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            lock (_remoteViewGate) _remoteViewQueued = false;
            if (!_shutdownPrepared) RefreshRemoteGatewayView();
        }, "remote-gateway");
    }

    /// <summary>UI thread. Each readout raises only when it changed. Reads controller state only
    /// (no secret-store I/O).</summary>
    private void RefreshRemoteGatewayView()
    {
        var controller = RemoteGateway;

        var statusLine = controller.StatusLine;
        if (RemoteStatusLine != statusLine) { RemoteStatusLine = statusLine; OnPropertyChanged(nameof(RemoteStatusLine)); }

        var videoLine = controller.VideoStatusLine;
        if (RemoteVideoStatusLine != videoLine) { RemoteVideoStatusLine = videoLine; OnPropertyChanged(nameof(RemoteVideoStatusLine)); }

        var env = controller.EnvironmentInControl;
        var note = controller.EnvironmentNote;
        if (RemoteEnvironmentInControl != env)
        {
            RemoteEnvironmentInControl = env;
            OnPropertyChanged(nameof(RemoteEnvironmentInControl));
            OnPropertyChanged(nameof(RemoteSettingsEditable));
            OnPropertyChanged(nameof(RemoteSecretEntryEnabled));
        }

        if (RemoteEnvironmentNote != note) { RemoteEnvironmentNote = note; OnPropertyChanged(nameof(RemoteEnvironmentNote)); }

        var hasSecret = controller.HasSecret;
        var show = (controller.Settings.ShowId ?? "").Trim();
        var summary = hasSecret
            ? $"A secret is saved for show {show} (encrypted on this PC)."
            : show.Length == 0 ? "No show secret saved. Enter the Show ID first." : $"No secret saved for show {show}.";
        if (RemoteHasSecret != hasSecret) { RemoteHasSecret = hasSecret; OnPropertyChanged(nameof(RemoteHasSecret)); }
        if (RemoteSecretSummary != summary) { RemoteSecretSummary = summary; OnPropertyChanged(nameof(RemoteSecretSummary)); }

        var canConnect = controller.CanConnect;
        var canDisconnect = controller.CanDisconnect;
        if (RemoteCanConnect != canConnect) { RemoteCanConnect = canConnect; OnPropertyChanged(nameof(RemoteCanConnect)); }
        if (RemoteCanDisconnect != canDisconnect) { RemoteCanDisconnect = canDisconnect; OnPropertyChanged(nameof(RemoteCanDisconnect)); }

        RefreshRemoteChip();

        var crew = controller.Presence;
        var signature = string.Join("\n", crew.Select(c => c.Name + "|" + c.Role));
        if (signature == _remoteCrewSignature) return;
        _remoteCrewSignature = signature;
        RemoteCrewRows.Clear();
        foreach (var member in crew) RemoteCrewRows.Add(new RemoteCrewRow(member.Name, member.Role));
        OnPropertyChanged(nameof(RemoteHasCrew));
    }
}
