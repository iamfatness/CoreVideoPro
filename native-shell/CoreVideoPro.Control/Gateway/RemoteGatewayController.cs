namespace CoreVideoPro.Control.Gateway;

/// <summary>Owns the one live <see cref="GatewayClient"/> for Settings > Remote. Every settings,
/// secret, Connect or Disconnect change re-resolves the configuration
/// (<see cref="GatewaySettingsResolver"/>: environment first, then settings) and starts, stops or
/// restarts the client without an app restart. Changes are serialized: an old client is fully
/// disposed before the next one dials, so two links for one show never overlap.
///
/// The secret is read from <see cref="IGatewaySecretStore"/> only to build the options and is never
/// logged, stored on this object or raised in an event.</summary>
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
    private GatewayResolution _resolution = new(GatewayConfigSource.Off, null, "starting", false);
    private GatewayStatus? _status;
    private IReadOnlyList<GatewayPresenceClient> _presence = Array.Empty<GatewayPresenceClient>();
    private bool _heldDown;
    private bool _hasSecret;
    private bool _disposed;

    public RemoteGatewayController(IGatewaySecretStore secrets, Action<string>? log = null, Func<string, string?>? getEnvironment = null)
    {
        _secrets = secrets ?? throw new ArgumentNullException(nameof(secrets));
        _log = log ?? (_ => { });
        _getEnvironment = getEnvironment ?? Environment.GetEnvironmentVariable;
    }

    /// <summary>Raised (any thread) when anything shown in Settings > Remote may have changed.</summary>
    public event Action? Changed;

    public GatewaySettings Settings { get { lock (_viewLock) return _settings; } }

    public GatewayResolution Resolution { get { lock (_viewLock) return _resolution; } }

    public GatewayStatus? Status { get { lock (_viewLock) return _status; } }

    public IReadOnlyList<GatewayPresenceClient> Presence { get { lock (_viewLock) return _presence; } }

    /// <summary>Disconnect was pressed: the link stays down until Connect (or the next app start).</summary>
    public bool HeldDown { get { lock (_viewLock) return _heldDown; } }

    /// <summary>A secret is saved for the current show id (the secret itself is never exposed).</summary>
    public bool HasSecret { get { lock (_viewLock) return _hasSecret; } }

    public bool EnvironmentInControl => GatewaySettingsResolver.EnvironmentIsSet(_getEnvironment);

    /// <summary>True when a client is running (dialling, connected or backing off).</summary>
    public bool IsRunning { get { lock (_viewLock) return _client is not null; } }

    public string StatusLine
    {
        get
        {
            lock (_viewLock) return GatewayStatusText.Line(_resolution, _status, _heldDown);
        }
    }

    /// <summary>Loads the saved settings. Before <see cref="StartAsync"/> it does not dial; after it
    /// (settings reloaded while running) it applies them like <see cref="ApplySettingsAsync"/>.</summary>
    public void Restore(GatewaySettings settings)
    {
        if (Volatile.Read(ref _clientFactory) is not null)
        {
            _ = ApplySettingsAsync(settings ?? GatewaySettings.Default);
            return;
        }

        lock (_viewLock)
        {
            _settings = settings ?? GatewaySettings.Default;
            _hasSecret = ReadSecretSafely(_settings.ShowId) is not null;
            _resolution = GatewaySettingsResolver.Resolve(_settings, ReadSecretSafely, _getEnvironment);
        }

        RaiseChanged();
    }

    /// <summary>The control surface is up: from now on a resolved configuration dials.</summary>
    public Task StartAsync(Func<GatewayClientOptions, GatewayClient> clientFactory)
    {
        ArgumentNullException.ThrowIfNull(clientFactory);
        return RunSerializedAsync(() =>
        {
            Volatile.Write(ref _clientFactory, clientFactory);
            return ReconcileAsync(force: false);
        });
    }

    /// <summary>The control surface is going away: stop the client (settings are kept).</summary>
    public Task StopAsync() => RunSerializedAsync(async () =>
    {
        Volatile.Write(ref _clientFactory, null);
        await StopClientAsync("control surface stopping").ConfigureAwait(false);
        Recompute();
    });

    /// <summary>Applies edited settings. Restarts the link only when the effective configuration
    /// changed (URL, show id or secret), so re-saving the same values never drops a live link.</summary>
    public Task ApplySettingsAsync(GatewaySettings settings)
    {
        ArgumentNullException.ThrowIfNull(settings);
        return RunSerializedAsync(() =>
        {
            lock (_viewLock) _settings = settings;
            return ReconcileAsync(force: false);
        });
    }

    /// <summary>Saves a pasted secret for the current show id and reconnects with it.</summary>
    public Task ReplaceSecretAsync(string secret)
    {
        var trimmed = (secret ?? "").Trim();
        if (trimmed.Length == 0) return Task.CompletedTask;
        return RunSerializedAsync(() =>
        {
            var show = Settings.ShowId?.Trim() ?? "";
            if (!GatewaySettingsResolver.IsValidShowId(show, out var error))
            {
                throw new InvalidOperationException(error);
            }

            _secrets.Write(show, trimmed);
            _log("gateway: show secret replaced for show " + show + " (saved in the credential store)");
            return ReconcileAsync(force: true);
        });
    }

    /// <summary>Redials now (clears a Disconnect).</summary>
    public Task ConnectAsync() => RunSerializedAsync(() =>
    {
        lock (_viewLock) _heldDown = false;
        return ReconcileAsync(force: true);
    });

    /// <summary>Drops the link and holds it down until Connect or the next app start.</summary>
    public Task DisconnectAsync() => RunSerializedAsync(async () =>
    {
        lock (_viewLock) _heldDown = true;
        await StopClientAsync("disconnected from Settings").ConfigureAwait(false);
        Recompute();
    });

    private async Task RunSerializedAsync(Func<Task> work)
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
    }

    private void Recompute()
    {
        lock (_viewLock)
        {
            _hasSecret = ReadSecretSafely(_settings.ShowId) is not null;
            _resolution = GatewaySettingsResolver.Resolve(_settings, ReadSecretSafely, _getEnvironment);
        }
    }

    // Called under _gate only.
    private async Task ReconcileAsync(bool force)
    {
        Recompute();
        GatewayResolution resolution;
        bool heldDown;
        lock (_viewLock)
        {
            resolution = _resolution;
            heldDown = _heldDown;
        }

        var options = resolution.Options;
        if (options is null || heldDown || _clientFactory is null)
        {
            var why = options is null ? resolution.Reason : heldDown ? "disconnected from Settings" : "control surface not started";
            await StopClientAsync(why).ConfigureAwait(false);
            if (options is null) _log("gateway: off — " + why);
            return;
        }

        var identity = (options.BaseUri, options.ShowId, Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(options.AuthorizationHeader))));
        if (!force && _client is not null && _running is { } running && running.Equals(identity)) return;

        await StopClientAsync(_client is null ? "" : "configuration changed").ConfigureAwait(false);

        GatewayClient client;
        try
        {
            client = _clientFactory(options);
        }
        catch (Exception ex)
        {
            _log("gateway: failed to start — " + options.Redact(ex.Message));
            lock (_viewLock) _status = GatewayStatus.Disabled("failed to start") with { Problem = GatewayProblem.Unreachable };
            return;
        }

        client.StatusChanged += OnClientStatusChanged;
        client.PresenceChanged += OnClientPresenceChanged;
        lock (_viewLock)
        {
            _client = client;
            _running = identity;
            _status = client.Status;
            _presence = Array.Empty<GatewayPresenceClient>();
        }

        _log($"gateway: starting from {(resolution.Source == GatewayConfigSource.Environment ? "environment variables" : "Settings > Remote")} — {options}");
        client.Start();
    }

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
        }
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

    private string? ReadSecretSafely(string? showId)
    {
        var show = (showId ?? "").Trim();
        if (show.Length == 0) return null;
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
            _clientFactory = null;
            await StopClientAsync("shutting down").ConfigureAwait(false);
        }
        finally
        {
            _gate.Release();
        }
    }
}
