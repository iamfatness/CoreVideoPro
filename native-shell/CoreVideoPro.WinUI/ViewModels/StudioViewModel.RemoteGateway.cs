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
        "talent" => "Talent",
        "" => "Crew",
        var other => other.Length > 1 ? char.ToUpperInvariant(other[0]) + other[1..] : other.ToUpperInvariant()
    };
}

/// <summary>
/// Settings > Remote: connect CVP to the hosted CVP Remote gateway (remote.corevideo.io) without
/// environment variables. "Allow remote crew", the gateway URL and the show id persist in the app
/// settings file; the show secret goes to Windows Credential Manager only and is never bound back
/// to the UI. <see cref="RemoteGatewayController"/> starts, stops and restarts the link live; its
/// <c>Changed</c> event (any thread) is coalesced onto one low-priority UI turn.
/// COREVIDEO_GATEWAY_URL/SHOW/KEY, when set, still win (the panel says so and locks its fields).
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

    internal RemoteGatewayController RemoteGateway => _remoteGateway ??= CreateRemoteGateway();

    private RemoteGatewayController CreateRemoteGateway()
    {
        var controller = new RemoteGatewayController(WindowsCredentialSecretStore.ForApp(), line => LaunchLog.Write("control: " + line));
        controller.Changed += QueueRemoteGatewayView;
        return controller;
    }

    /// <summary>Who is connected right now (from the gateway's presence frames). UI thread only.</summary>
    public ObservableCollection<RemoteCrewRow> RemoteCrewRows { get; } = new();

    public bool RemoteHasCrew => RemoteCrewRows.Count > 0;

    /// <summary>"Allow remote crew" (off by default). Persisted; applying runs off the UI thread.</summary>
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
            SaveProductionOutputPreferences();
            ApplyRemoteGatewaySettings();
        }
    }

    public string RemoteUrlError => GatewaySettingsResolver.TryParseUrl(_remoteGatewayUrl, out _, out var error) ? "" : error;

    public string RemoteShowIdError => _remoteShowId.Length == 0 || GatewaySettingsResolver.IsValidShowId(_remoteShowId, out _)
        ? ""
        : "Show ID is 3 to 64 letters, numbers, - or _";

    public string RemoteSiteLink => GatewaySettingsResolver.TryParseUrl(_remoteGatewayUrl, out var uri, out _)
        ? GatewaySettingsResolver.WebOrigin(uri)
        : GatewaySettingsResolver.DefaultUrl;

    public string RemoteAdminLink => RemoteSiteLink + "/admin";

    public bool RemoteHasSecret { get; private set; }

    public string RemoteSecretSummary { get; private set; } = "No show secret saved.";

    /// <summary>The last Remote action that failed (Credential Manager refused the secret, no show id, ...);
    /// cleared by the next action that succeeds.</summary>
    public string RemoteError { get; private set; } = "";

    public bool RemoteHasError => RemoteError.Length > 0;

    public string RemoteStatusLine { get; private set; } = "Off";

    public bool RemoteEnvironmentInControl { get; private set; }

    public bool RemoteSettingsEditable => !RemoteEnvironmentInControl;

    public string RemoteEnvironmentNote => RemoteEnvironmentInControl
        ? "COREVIDEO_GATEWAY_URL, COREVIDEO_GATEWAY_SHOW and COREVIDEO_GATEWAY_KEY are set on this PC, so they are in control. The settings below are ignored until those variables are removed."
        : "";

    public bool RemoteCanConnect { get; private set; }

    public bool RemoteCanDisconnect { get; private set; }

    /// <summary>Saves the pasted secret (committed on focus loss or Enter, never per keystroke).</summary>
    public void SetRemoteSecret(string? secret)
    {
        var trimmed = (secret ?? "").Trim();
        if (trimmed.Length == 0) return;
        RunRemoteGateway(() => RemoteGateway.ReplaceSecretAsync(trimmed), "save the show secret");
    }

    public void ConnectRemote() => RunRemoteGateway(() => RemoteGateway.ConnectAsync(), "connect");

    public void DisconnectRemote() => RunRemoteGateway(() => RemoteGateway.DisconnectAsync(), "disconnect");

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
        RemoteGateway.Restore(CurrentRemoteGatewaySettings());
    }

    private GatewaySettings CurrentRemoteGatewaySettings() => new(_remoteEnabled, _remoteGatewayUrl, _remoteShowId);

    private void ApplyRemoteGatewaySettings()
    {
        var settings = CurrentRemoteGatewaySettings();
        RunRemoteGateway(() => RemoteGateway.ApplySettingsAsync(settings), "apply Remote settings");
    }

    private void RunRemoteGateway(Func<Task> work, string what)
    {
        _ = Task.Run(async () =>
        {
            string error = "";
            try
            {
                await work().ConfigureAwait(false);
            }
            catch (Exception ex)
            {
                // Loud: the panel shows it and the launch log names it (never the secret: messages
                // come from the controller and Credential Manager, which never echo it).
                error = $"Could not {what}: {ex.Message}";
                LaunchLog.Write($"control: gateway: could not {what} ({ex.GetType().Name}: {ex.Message})");
            }

            SetRemoteError(error);
            QueueRemoteGatewayView();
        });
    }

    private void SetRemoteError(string error)
    {
        if (_dispatcher is null || _shutdownPrepared) return;
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            if (RemoteError == error) return;
            RemoteError = error;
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

    /// <summary>UI thread. Each readout raises only when it changed.</summary>
    private void RefreshRemoteGatewayView()
    {
        var controller = RemoteGateway;
        var resolution = controller.Resolution;
        var heldDown = controller.HeldDown;
        var running = controller.IsRunning;

        var statusLine = controller.StatusLine;
        if (RemoteStatusLine != statusLine) { RemoteStatusLine = statusLine; OnPropertyChanged(nameof(RemoteStatusLine)); }

        var env = controller.EnvironmentInControl;
        if (RemoteEnvironmentInControl != env)
        {
            RemoteEnvironmentInControl = env;
            OnPropertyChanged(nameof(RemoteEnvironmentInControl));
            OnPropertyChanged(nameof(RemoteSettingsEditable));
            OnPropertyChanged(nameof(RemoteEnvironmentNote));
        }

        var hasSecret = controller.HasSecret;
        var summary = hasSecret
            ? $"A secret is saved for show {_remoteShowId} (in Windows Credential Manager)."
            : _remoteShowId.Length == 0 ? "No show secret saved. Enter the Show ID first." : $"No secret saved for show {_remoteShowId}.";
        if (RemoteHasSecret != hasSecret) { RemoteHasSecret = hasSecret; OnPropertyChanged(nameof(RemoteHasSecret)); }
        if (RemoteSecretSummary != summary) { RemoteSecretSummary = summary; OnPropertyChanged(nameof(RemoteSecretSummary)); }

        var canConnect = resolution.Options is not null && (heldDown || running);
        var canDisconnect = running;
        if (RemoteCanConnect != canConnect) { RemoteCanConnect = canConnect; OnPropertyChanged(nameof(RemoteCanConnect)); }
        if (RemoteCanDisconnect != canDisconnect) { RemoteCanDisconnect = canDisconnect; OnPropertyChanged(nameof(RemoteCanDisconnect)); }

        var crew = controller.Presence;
        var signature = string.Join("\n", crew.Select(c => c.Name + "|" + c.Role));
        if (signature == _remoteCrewSignature) return;
        _remoteCrewSignature = signature;
        RemoteCrewRows.Clear();
        foreach (var member in crew) RemoteCrewRows.Add(new RemoteCrewRow(member.Name, member.Role));
        OnPropertyChanged(nameof(RemoteHasCrew));
    }
}
