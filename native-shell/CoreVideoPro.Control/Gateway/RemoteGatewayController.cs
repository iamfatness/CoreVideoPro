namespace CoreVideoPro.Control.Gateway;

/// <summary>Owns the one live <see cref="GatewayClient"/> for Settings > Remote. Every settings,
/// secret, Connect or Disconnect change re-resolves the configuration
/// (<see cref="GatewaySettingsResolver"/>: environment first, then settings) and starts, stops or
/// restarts the client without an app restart.
///
/// Ordering: every public call records what the operator asked for (settings, held down)
/// synchronously, on the caller's thread, BEFORE any work is queued. The work itself runs on the
/// thread pool, one change at a time, and always applies the newest recorded state, so a quick
/// off/on (or any burst) can never end in an older state than the UI shows. An old client is fully
/// disposed before the next one dials, so two links for one show never overlap. No secret-store
/// I/O ever runs on the caller's (UI) thread or under the view lock.
///
/// The secret is read from <see cref="IGatewaySecretStore"/> only to build the options and is never
/// logged, kept on this object or raised in an event.</summary>
public sealed class RemoteGatewayController : IAsyncDisposable
{
    private readonly IGatewaySecretStore _secrets;
    private readonly Action<string> _log;
    private readonly Func<string, string?> _getEnvironment;
    private readonly SemaphoreSlim _gate = new(1, 1);
    private readonly object _viewLock = new();

    private Func<GatewayClientOptions, GatewayClient>? _clientFactory;
    private GatewayClient? _client;
    private (Uri BaseUri, string ShowId, string SecretHash)? _running;
    private GatewaySettings _settings = GatewaySettings.Default;
    private GatewayResolution _resolution = new(GatewayConfigSource.Off, null, "", false);
    private GatewayStatus? _status;
    private IReadOnlyList<GatewayPresenceClient> _presence = Array.Empty<GatewayPresenceClient>();
    private RemoteVideoStatus? _video;
    private bool _heldDown;
    private bool _hasSecret;
    private bool _disposed;
    private string? _unavailableReason;
    private readonly Dictionary<string, string> _pendingSecrets = new(StringComparer.Ordinal);

    public RemoteGatewayController(IGatewaySecretStore secrets, Action<string>? log = null, Func<string, string?>? getEnvironment = null,
        HttpMessageHandler? httpHandler = null)
    {
        _secrets = secrets ?? throw new ArgumentNullException(nameof(secrets));
        _log = log ?? (_ => { });
        _getEnvironment = getEnvironment ?? Environment.GetEnvironmentVariable;
        _http = new Lazy<HttpClient>(() => httpHandler is null
            ? new HttpClient { Timeout = TimeSpan.FromSeconds(10) }
            : new HttpClient(httpHandler, disposeHandler: false) { Timeout = TimeSpan.FromSeconds(10) });
    }

    private readonly Lazy<HttpClient> _http;

    /// <summary>Revokes one invite (the Studio Remote flyout's Revoke) with the show secret of the link as it is configured now
    /// (<see cref="GatewayInviteRevoke"/>). Runs off the caller's thread; never throws for a gateway answer. The id is logged,
    /// the secret never is.</summary>
    public async Task<GatewayRevokeOutcome> RevokeInviteAsync(string inviteId, CancellationToken cancellationToken = default)
    {
        GatewayClientOptions? options;
        lock (_viewLock) options = _resolution.Options;
        if (options is null || string.IsNullOrWhiteSpace(inviteId)) return GatewayRevokeOutcome.NotConfigured;
        var outcome = await Task.Run(() => GatewayInviteRevoke.RevokeAsync(_http.Value, options, inviteId, cancellationToken), cancellationToken)
            .ConfigureAwait(false);
        _log($"gateway: revoke invite {inviteId.Trim()} for show {options.ShowId}: {outcome}");
        return outcome;
    }

    /// <summary>Raised (any thread) when anything shown in Settings > Remote may have changed.</summary>
    public event Action? Changed;

    /// <summary>The newest settings asked for (applied, or about to be).</summary>
    public GatewaySettings Settings { get { lock (_viewLock) return _settings; } }

    public GatewayResolution Resolution { get { lock (_viewLock) return _resolution; } }

    public GatewayStatus? Status { get { lock (_viewLock) return _status; } }

    public IReadOnlyList<GatewayPresenceClient> Presence { get { lock (_viewLock) return _presence; } }

    /// <summary>Disconnect was pressed: the link stays down until Connect (or the next app start).</summary>
    public bool HeldDown { get { lock (_viewLock) return _heldDown; } }

    /// <summary>A secret is saved for the current show id (the secret itself is never exposed).</summary>
    public bool HasSecret { get { lock (_viewLock) return _hasSecret; } }

    public bool EnvironmentInControl => GatewaySettingsResolver.EnvironmentIsSet(_getEnvironment);

    /// <summary>The panel's note when environment variables are in control (exactly which are set
    /// and which are missing); empty otherwise.</summary>
    public string EnvironmentNote => GatewayStatusText.EnvironmentNote(_getEnvironment);

    /// <summary>True when a client is running (dialling, connected, backing off or held down).</summary>
    public bool IsRunning { get { lock (_viewLock) return _client is not null; } }

    /// <summary>Connect is offered whenever the configuration is complete and the control surface is
    /// up: it redials, retries a failed start, and takes a show back after 4000/4001.</summary>
    public bool CanConnect { get { lock (_viewLock) return _resolution.Options is not null && Volatile.Read(ref _clientFactory) is not null; } }

    public bool CanDisconnect => IsRunning;

    /// <summary>The remote video (WHIP) while a link is running, else null.</summary>
    public RemoteVideoStatus? VideoStatus { get { lock (_viewLock) return _video; } }

    /// <summary>"Video: off / starting / sending to remote viewers / failed — reason".</summary>
    public string VideoStatusLine
    {
        get
        {
            lock (_viewLock) return RemoteVideoStatusText.Line(_client is null ? null : _video);
        }
    }

    public string StatusLine
    {
        get
        {
            lock (_viewLock)
            {
                // Complete settings, toggle on, not held down, but no control surface to run the link
                // on: never a bare "Off" — say why it is not connected.
                if (_resolution.Options is not null && !_heldDown && _status is null && Volatile.Read(ref _clientFactory) is null)
                {
                    return "Not connected — " + (_unavailableReason ?? "waiting for CoreVideo Pro's control service to start");
                }

                var line = GatewayStatusText.Line(_resolution, _status, _heldDown);
                // The link line carries the video state too, so "Connected" never hides a video failure.
                // Only while the link is up: a video word on a dropped link would be stale.
                return _client is not null && _status?.State == GatewayLinkState.Connected && RemoteVideoStatusText.Short(_video) is { } video
                    ? line + " · video " + video
                    : line;
            }
        }
    }

    /// <summary>The shell could not start the control surface the link runs on. The status line
    /// then says so (with this reason) instead of "Off" while the settings are complete.</summary>
    public void ReportUnavailable(string reason)
    {
        lock (_viewLock) _unavailableReason = string.IsNullOrWhiteSpace(reason) ? null : reason.Trim();
        RaiseChanged();
    }

    /// <summary>Loads the saved settings. Before <see cref="StartAsync"/> it never dials; the secret
    /// store is read on the thread pool, never on the caller's thread.</summary>
    public Task Restore(GatewaySettings settings) => ApplySettingsAsync(settings ?? GatewaySettings.Default);

    /// <summary>The control surface is up: from now on a resolved configuration dials.</summary>
    public Task StartAsync(Func<GatewayClientOptions, GatewayClient> clientFactory)
    {
        ArgumentNullException.ThrowIfNull(clientFactory);
        Volatile.Write(ref _clientFactory, clientFactory);
        return RunSerializedAsync(() => ReconcileAsync(force: false));
    }

    /// <summary>The control surface is going away: stop the client (settings are kept).</summary>
    public Task StopAsync()
    {
        Volatile.Write(ref _clientFactory, null);
        return RunSerializedAsync(() => ReconcileAsync(force: false));
    }

    /// <summary>Applies edited settings (recorded now; applied in order, newest last). Restarts the
    /// link only when the effective configuration changed (URL, show id or secret), so re-saving the
    /// same values never drops a live link.</summary>
    public Task ApplySettingsAsync(GatewaySettings settings)
    {
        ArgumentNullException.ThrowIfNull(settings);
        lock (_viewLock) _settings = settings;
        return RunSerializedAsync(() => ReconcileAsync(force: false));
    }

    /// <summary>Saves a pasted secret for <paramref name="showId"/> (the show id the operator sees)
    /// and reconnects with it when that is the current show. Other shows' secrets are untouched.</summary>
    public Task ReplaceSecretAsync(string showId, string secret)
    {
        var show = (showId ?? "").Trim();
        var trimmed = (secret ?? "").Trim();
        if (!GatewaySettingsResolver.IsValidShowId(show, out var error)) return Task.FromException(new InvalidOperationException(error));
        if (trimmed.Length == 0) return Task.CompletedTask;
        // Latest wins per show: the newest paste is recorded now; whichever queued save runs first
        // writes it, and the later ones find nothing left to write. Two saves can never land out
        // of order.
        lock (_viewLock) _pendingSecrets[show] = trimmed;
        return RunSerializedAsync(() =>
        {
            string? newest;
            lock (_viewLock)
            {
                if (!_pendingSecrets.Remove(show, out newest)) newest = null;
            }

            if (newest is null) return Task.CompletedTask;  // a later save already wrote the newest
            _secrets.Write(show, newest);
            _log("gateway: show secret replaced for show " + show + " (saved encrypted on this PC)");
            var current = (Settings.ShowId ?? "").Trim();
            return ReconcileAsync(force: string.Equals(current, show, StringComparison.Ordinal));
        });
    }

    /// <summary>Redials now: clears a Disconnect, retries a failed start, takes the show back after a
    /// 4000 and retries after a 4001.</summary>
    public Task ConnectAsync()
    {
        lock (_viewLock) _heldDown = false;
        return RunSerializedAsync(() => ReconcileAsync(force: true));
    }

    /// <summary>Drops the link and holds it down until Connect or the next app start.</summary>
    public Task DisconnectAsync()
    {
        lock (_viewLock) _heldDown = true;
        return RunSerializedAsync(() => ReconcileAsync(force: false));
    }

    private Task RunSerializedAsync(Func<Task> work) => Task.Run(async () =>
    {
        await _gate.WaitAsync().ConfigureAwait(false);
        try
        {
            if (_disposed) return;
            await work().ConfigureAwait(false);
        }
        finally
        {
            _gate.Release();
            RaiseChanged();
        }
    });

    /// <summary>Thread pool, under the gate. Reads the secret store at most once, outside the view lock.</summary>
    private GatewayResolution Recompute()
    {
        GatewaySettings settings;
        lock (_viewLock) settings = _settings;

        var show = (settings.ShowId ?? "").Trim();
        var secret = show.Length > 0 ? ReadSecretSafely(show) : null;
        var resolution = GatewaySettingsResolver.Resolve(settings, secret, _getEnvironment);

        lock (_viewLock)
        {
            _hasSecret = secret is not null;
            _resolution = resolution;
        }

        return resolution;
    }

    // Called under _gate only.
    private async Task ReconcileAsync(bool force)
    {
        var resolution = Recompute();
        bool heldDown;
        lock (_viewLock) heldDown = _heldDown;
        var factory = Volatile.Read(ref _clientFactory);

        var options = resolution.Options;
        if (options is null || heldDown || factory is null)
        {
            var why = options is null ? resolution.Reason : heldDown ? "disconnected from Settings" : "control surface not started";
            await StopClientAsync(why).ConfigureAwait(false);
            if (options is null && factory is not null) _log("gateway: off — " + (why.Length > 0 ? why : "not configured"));
            return;
        }

        var identity = (options.BaseUri, options.ShowId, SecretHash(options));
        if (!force && _client is not null && _running is { } running && running.Equals(identity)) return;

        await StopClientAsync(_client is null ? "" : force ? "reconnecting" : "configuration changed").ConfigureAwait(false);

        GatewayClient client;
        try
        {
            client = factory(options);
        }
        catch (Exception ex)
        {
            // Loud: the status line says it could not start and why, and Connect stays offered.
            var reason = options.Redact(ex.Message);
            _log("gateway: failed to start — " + reason);
            lock (_viewLock)
            {
                _status = new GatewayStatus(GatewayLinkState.Error, reason, DateTimeOffset.UtcNow, options.DisplayUri, 1, null, 0, 0)
                {
                    Problem = GatewayProblem.StartFailed
                };
            }

            return;
        }

        client.StatusChanged += OnClientStatusChanged;
        client.PresenceChanged += OnClientPresenceChanged;
        client.VideoStatusChanged += OnClientVideoStatusChanged;
        lock (_viewLock)
        {
            _client = client;
            _running = identity;
            _status = client.Status;
            _presence = Array.Empty<GatewayPresenceClient>();
            _video = client.VideoStatus;
        }

        _log($"gateway: starting from {(resolution.Source == GatewayConfigSource.Environment ? "environment variables" : "Settings > Remote")} — {options}");
        client.Start();
    }

    private static string SecretHash(GatewayClientOptions options) =>
        Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(options.AuthorizationHeader)));

    private async Task StopClientAsync(string why)
    {
        GatewayClient? client;
        lock (_viewLock)
        {
            client = _client;
            _client = null;
            _running = null;
        }

        if (client is not null)
        {
            client.StatusChanged -= OnClientStatusChanged;
            client.PresenceChanged -= OnClientPresenceChanged;
            client.VideoStatusChanged -= OnClientVideoStatusChanged;
            if (why.Length > 0) _log("gateway: stopping — " + why);
            try
            {
                await client.DisposeAsync().ConfigureAwait(false);
            }
            catch (Exception ex)
            {
                _log("gateway: stop failed — " + ex.Message);
            }
        }

        lock (_viewLock)
        {
            _status = null;
            _presence = Array.Empty<GatewayPresenceClient>();
            _video = null;
        }
    }

    private void OnClientVideoStatusChanged(object? sender, RemoteVideoStatus _)
    {
        // Re-read the newest status: events from different threads may arrive out of order.
        if (sender is not GatewayClient client) return;
        var video = client.VideoStatus;
        lock (_viewLock)
        {
            if (!ReferenceEquals(sender, _client)) return;
            _video = video;
        }

        RaiseChanged();
    }

    private void OnClientStatusChanged(object? sender, GatewayStatus status)
    {
        lock (_viewLock)
        {
            if (!ReferenceEquals(sender, _client)) return;  // a late event from a client being replaced
            _status = status;
        }

        RaiseChanged();
    }

    private void OnClientPresenceChanged(object? sender, IReadOnlyList<GatewayPresenceClient> presence)
    {
        lock (_viewLock)
        {
            if (!ReferenceEquals(sender, _client)) return;
            _presence = presence;
        }

        RaiseChanged();
    }

    private string? ReadSecretSafely(string show)
    {
        try
        {
            var secret = _secrets.Read(show);
            return string.IsNullOrWhiteSpace(secret) ? null : secret;
        }
        catch (Exception ex)
        {
            _log("gateway: could not read the saved show secret — " + ex.GetType().Name);
            return null;
        }
    }

    private void RaiseChanged()
    {
        try
        {
            Changed?.Invoke();
        }
        catch (Exception ex)
        {
            _log("gateway: settings listener failed — " + ex.Message);
        }
    }

    public async ValueTask DisposeAsync()
    {
        await _gate.WaitAsync().ConfigureAwait(false);
        try
        {
            if (_disposed) return;
            _disposed = true;
            Volatile.Write(ref _clientFactory, null);
            await StopClientAsync("shutting down").ConfigureAwait(false);
            if (_http.IsValueCreated) _http.Value.Dispose();
        }
        finally
        {
            _gate.Release();
        }
    }
}
