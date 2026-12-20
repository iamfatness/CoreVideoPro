using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using CoreVideoPro.Control.Http;

namespace CoreVideoPro.Control.Gateway;

/// <summary>Outbound connector for CVP Remote (contract v0 §5). CVP dials the hosted gateway
/// (<c>wss://host/show/&lt;showId&gt;/cvp?key=…</c>) so the venue opens no inbound ports.
///
/// <list type="bullet">
/// <item>Inbound <c>{type:"invoke", requestId, action, args, client}</c> runs through
/// <see cref="IGatewayInvoker"/> — in the shell, the same <see cref="HttpControlRouter"/> code
/// <c>POST /invoke</c> uses — and is answered <c>{type:"result", requestId, ok, error, data, seq}</c>.</item>
/// <item>Every state push goes out as <c>{type:"state", seq, state}</c>, with a full snapshot on
/// every (re)connect; meter frames (§3) are forwarded when a meter source exists.</item>
/// <item>Back-pressure: one sender per link. Results queue (never silently dropped); state and
/// meters are single newest-wins slots, so on a slow uplink stale frames are replaced, counted
/// and never queued. Producers (the UI thread) only swap a slot and signal — they never wait on
/// the network or serialize.</item>
/// <item>Reconnect with jittered exponential backoff (1 s → 30 s), WebSocket ping every 15 s,
/// and a status (<see cref="Status"/>, <see cref="StatusChanged"/>, one log line per change).</item>
/// </list>
/// The show key never reaches a log line or status: everything goes through
/// <see cref="GatewayClientOptions.Redact"/>.</summary>
public sealed class GatewayClient : IAsyncDisposable
{
    private readonly GatewayClientOptions _options;
    private readonly IGatewayInvoker _invoker;
    private readonly IGatewayStateSource _stateSource;
    private readonly IGatewayMeterSource? _meterSource;
    private readonly IGatewayConnectionFactory _connectionFactory;
    private readonly Action<string> _log;
    private readonly Func<TimeSpan, CancellationToken, Task> _delay;
    private readonly Func<double> _jitter;
    private readonly object _slotLock = new();
    private readonly object _statusLock = new();
    private readonly CancellationTokenSource _stop = new();

    private ControlStateFrame? _pendingState;
    private string? _pendingMeters;
    private Session? _session;
    private GatewayStatus _status;
    private long _droppedState;
    private long _droppedMeters;
    private long _oversizeFrames;
    private long _meterMisses;
    private DateTimeOffset _lastMeterMissLog = DateTimeOffset.MinValue;
    private DateTimeOffset _lastOversizeLog = DateTimeOffset.MinValue;
    private Task? _runLoop;
    private int _disposed;
    private IReadOnlyList<GatewayPresenceClient> _presence = Array.Empty<GatewayPresenceClient>();

    // ---- remote video (gateway {type:"video"} -> core set-remote-video-output) ----
    private readonly IRemoteVideoOutput? _video;
    private readonly object _videoLock = new();
    private RemoteVideoRequest? _videoDesired;     // newest request not yet handed to the core
    private Task _videoWorker = Task.CompletedTask;
    private bool? _videoInFlightEnabled;           // what the worker is handing to the core now (no token kept)
    private bool _videoWorkerRunning;
    private bool _videoActive;                     // an enable reached (or was offered to) the core
    private string? _videoAppliedFingerprint;      // hash of the enable the core accepted (never the token itself)
    private RemoteVideoStatus? _videoLocal;        // a shell-side refusal/failure, shown until the next request
    private RemoteVideoStatus _videoShown = RemoteVideoStatus.Off;
    private byte[]? _pendingVideoStatus;

    /// <summary>Most crew entries kept from one presence frame (the rest are dropped, not shown).</summary>
    public const int MaxPresenceClients = 64;

    public GatewayClient(
        GatewayClientOptions options,
        IGatewayInvoker invoker,
        IGatewayStateSource stateSource,
        IGatewayMeterSource? meterSource = null,
        Action<string>? log = null,
        IGatewayConnectionFactory? connectionFactory = null,
        Func<TimeSpan, CancellationToken, Task>? delay = null,
        Func<double>? jitter = null,
        IRemoteVideoOutput? remoteVideo = null)
    {
        _options = options ?? throw new ArgumentNullException(nameof(options));
        _invoker = invoker ?? throw new ArgumentNullException(nameof(invoker));
        _stateSource = stateSource ?? throw new ArgumentNullException(nameof(stateSource));
        _meterSource = meterSource;
        var sink = log ?? (_ => { });
        _log = line => sink(_options.Redact(line));
        _connectionFactory = connectionFactory ?? new ClientWebSocketConnectionFactory();
        _delay = delay ?? Task.Delay;
        _jitter = jitter ?? Random.Shared.NextDouble;
        _status = new GatewayStatus(GatewayLinkState.Connecting, null, DateTimeOffset.UtcNow, _options.DisplayUri, 0, null, 0, 0);
        _video = remoteVideo;
        if (_video is not null) _videoShown = SafeVideoStatus();
    }

    public GatewayStatus Status
    {
        get { lock (_statusLock) return _status; }
    }

    /// <summary>Raised on every link-state change, on a background thread.</summary>
    public event EventHandler<GatewayStatus>? StatusChanged;

    /// <summary>Who the gateway says is connected right now (its <c>presence</c> frames, contract
    /// v0.1 §6). Empty while the link is down.</summary>
    public IReadOnlyList<GatewayPresenceClient> Presence => Volatile.Read(ref _presence);

    /// <summary>Raised when <see cref="Presence"/> changes, on a background thread.</summary>
    public event EventHandler<IReadOnlyList<GatewayPresenceClient>>? PresenceChanged;

    /// <summary>Builds and starts the connector from <c>COREVIDEO_GATEWAY_URL/SHOW/KEY</c>, running
    /// relayed invokes through the same router <c>POST /invoke</c> uses. Returns null (after one
    /// log line saying why) when the gateway is off. Never throws.</summary>
    public static GatewayClient? StartFromEnvironment(
        IControlSurface surface,
        ControlCatalog? catalog,
        Action<string> log,
        Func<string, string?>? getEnvironment = null)
    {
        try
        {
            var options = GatewayClientOptions.FromEnvironment(getEnvironment ?? Environment.GetEnvironmentVariable, out var reason);
            if (options is null)
            {
                log("gateway: " + reason);
                return null;
            }

            var client = Create(surface, catalog, options, log);
            client.Start();
            return client;
        }
        catch (Exception ex)
        {
            log("gateway: failed to start — " + ex.Message);
            return null;
        }
    }

    /// <summary>Builds (does not start) a connector for <paramref name="options"/> that runs relayed
    /// invokes through the same router <c>POST /invoke</c> uses, on the shared control session.</summary>
    public static GatewayClient Create(
        IControlSurface surface,
        ControlCatalog? catalog,
        GatewayClientOptions options,
        Action<string> log,
        IGatewayConnectionFactory? connectionFactory = null,
        IRemoteVideoOutput? remoteVideo = null)
    {
        ArgumentNullException.ThrowIfNull(surface);
        // The same session HttpControlServer uses: one lease, one seq, one meter numbering.
        var session = ControlSession.For(surface);
        return new GatewayClient(
            options,
            new RouterGatewayInvoker(new HttpControlRouter(surface, catalog, session)),
            new SessionStateSource(session),
            new SessionMeterSource(session),
            log,
            connectionFactory,
            remoteVideo: remoteVideo);
    }

    public void Start()
    {
        if (_runLoop is not null) return;
        _stateSource.Changed += OnStateChanged;
        if (_video is not null) _video.StatusChanged += OnVideoStatusChanged;
        _runLoop = Task.Run(() => RunAsync(_stop.Token));
    }

    /// <summary>Delay before redial number <paramref name="attempt"/> (0-based): 1, 2, 4, 8, 16,
    /// 30, 30… seconds, each scaled by a jitter factor in [0.8, 1.2) and clamped to [min, max].</summary>
    public static TimeSpan ComputeBackoff(int attempt, double jitter01, TimeSpan min, TimeSpan max)
    {
        var exponent = Math.Clamp(attempt, 0, 30);
        var baseSeconds = Math.Min(max.TotalSeconds, min.TotalSeconds * Math.Pow(2, exponent));
        var jittered = baseSeconds * (0.8 + 0.4 * Math.Clamp(jitter01, 0, 1));
        return TimeSpan.FromSeconds(Math.Clamp(jittered, min.TotalSeconds, max.TotalSeconds));
    }

    // ---- producers: called on the UI thread; swap a slot and signal, nothing else ----

    private void OnStateChanged(ControlStateFrame frame)
    {
        lock (_slotLock)
        {
            if (_pendingState is { } older)
            {
                if (older.Seq > frame.Seq) return;  // an out-of-order older push never replaces a newer one
                Interlocked.Increment(ref _droppedState);
            }

            _pendingState = frame;
        }

        Volatile.Read(ref _session)?.Wake();
    }

    private void OfferMeters(string json)
    {
        lock (_slotLock)
        {
            if (_pendingMeters is not null) Interlocked.Increment(ref _droppedMeters);
            _pendingMeters = json;
        }

        Volatile.Read(ref _session)?.Wake();
    }

    // ---- connection loop ----

    private async Task RunAsync(CancellationToken stop)
    {
        var failures = 0;
        string? lastError = null;
        var problem = GatewayProblem.None;
        while (!stop.IsCancellationRequested)
        {
            SetStatus(GatewayLinkState.Connecting, lastError, failures, null, problem);
            IGatewayConnection connection;
            try
            {
                using var connectTimeout = CancellationTokenSource.CreateLinkedTokenSource(stop);
                connectTimeout.CancelAfter(_options.ConnectTimeout);
                connection = await _connectionFactory.ConnectAsync(_options.BuildConnectUri(), _options.AuthorizationHeader, _options.HeartbeatInterval, connectTimeout.Token).ConfigureAwait(false);
            }
            catch (Exception) when (stop.IsCancellationRequested)
            {
                break;
            }
            catch (OperationCanceledException)
            {
                lastError = $"connect timed out after {_options.ConnectTimeout.TotalSeconds:0} s";
                problem = GatewayProblem.Unreachable;
                if (!await BackoffAsync(failures++, lastError, problem, stop).ConfigureAwait(false)) break;
                continue;
            }
            catch (Exception ex)
            {
                lastError = "connect failed: " + Describe(ex);
                problem = ClassifyConnectFailure(ex);
                if (IsHoldDown(problem))
                {
                    await HoldDownAsync(lastError, failures + 1, problem, stop).ConfigureAwait(false);
                    break;
                }

                if (!await BackoffAsync(failures++, lastError, problem, stop).ConfigureAwait(false)) break;
                continue;
            }

            var started = Stopwatch.StartNew();
            problem = GatewayProblem.None;
            SetStatus(GatewayLinkState.Connected, null, 0, null, problem);
            var (reason, closeCode) = await RunSessionAsync(connection, stop).ConfigureAwait(false);
            SetPresence(Array.Empty<GatewayPresenceClient>());
            // Never leave CVP publishing without a gateway session: the gateway re-sends
            // {type:"video"} after the reconnect while viewers remain.
            StopVideo("gateway-disconnected");
            if (stop.IsCancellationRequested) break;

            if (started.Elapsed >= _options.StableSessionAfter) failures = 0;
            lastError = "link lost: " + reason;
            problem = ClassifyClose(closeCode);
            if (IsHoldDown(problem))
            {
                await HoldDownAsync(lastError, failures + 1, problem, stop).ConfigureAwait(false);
                break;
            }

            if (!await BackoffAsync(failures++, lastError, problem, stop).ConfigureAwait(false)) break;
        }

        SetPresence(Array.Empty<GatewayPresenceClient>());
        SetStatus(GatewayLinkState.Disabled, "stopped", 0, null, GatewayProblem.None);
    }

    /// <summary>Handshake refusals by HTTP status (401/403 = secret, 404 = show id); anything
    /// else (DNS, TLS, refused, 5xx, timeout) means the gateway could not be reached.</summary>
    public static GatewayProblem ClassifyConnectFailure(Exception error) => error switch
    {
        GatewayHandshakeRejectedException { StatusCode: 401 or 403 } => GatewayProblem.SecretRejected,
        GatewayHandshakeRejectedException { StatusCode: 404 } => GatewayProblem.ShowNotFound,
        _ => GatewayProblem.Unreachable
    };

    /// <summary>The gateway's close code after a session: 4001 secret rotated, 4000 replaced by
    /// another CVP; anything else (or none) is a lost link.</summary>
    /// <summary>Close outcomes after which the client stops redialling (see <see cref="GatewayProblem"/>).</summary>
    public static bool IsHoldDown(GatewayProblem problem) =>
        problem is GatewayProblem.Replaced or GatewayProblem.SecretRotated or GatewayProblem.SecretRejected;

    /// <summary>4000 (another CVP took the show), 4001 (secret rotated) and a 401/403 handshake
    /// (secret refused) are decisions, not faults: redialling would flap two CVPs forever or hammer
    /// the gateway with a dead secret. The link stays down, with its status, until the client is
    /// restarted (Connect, or a newly pasted secret).</summary>
    private async Task HoldDownAsync(string lastError, int failures, GatewayProblem problem, CancellationToken stop)
    {
        SetStatus(GatewayLinkState.Error, lastError, failures, null, problem);
        _log("gateway: holding the link down until Connect or a new secret — " + lastError);
        try
        {
            await Task.Delay(Timeout.InfiniteTimeSpan, stop).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
        }
    }

    public static GatewayProblem ClassifyClose(int? closeCode) => closeCode switch
    {
        GatewayCloseCodes.SecretRotated => GatewayProblem.SecretRotated,
        GatewayCloseCodes.Replaced => GatewayProblem.Replaced,
        _ => GatewayProblem.Unreachable
    };

    private async Task<bool> BackoffAsync(int attempt, string error, GatewayProblem problem, CancellationToken stop)
    {
        var wait = ComputeBackoff(attempt, _jitter(), _options.MinBackoff, _options.MaxBackoff);
        SetStatus(GatewayLinkState.Error, error, attempt + 1, wait, problem);
        try
        {
            await _delay(wait, stop).ConfigureAwait(false);
            return !stop.IsCancellationRequested;
        }
        catch (OperationCanceledException)
        {
            return false;
        }
    }

    private async Task<(string Reason, int? CloseCode)> RunSessionAsync(IGatewayConnection connection, CancellationToken stop)
    {
        using var sessionCts = CancellationTokenSource.CreateLinkedTokenSource(stop);
        var session = new Session(connection, sessionCts);

        // Snapshot on (re)connect; meters from before the link came up are stale.
        var snapshot = _stateSource.Snapshot();
        lock (_slotLock)
        {
            if (_pendingState is null || _pendingState.Seq <= snapshot.Seq) _pendingState = snapshot;
            _pendingMeters = null;
            // The gateway learns the video state on every (re)connect.
            _pendingVideoStatus = _video is null ? null : SerializeVideoStatus(EffectiveVideoStatus());
        }

        Volatile.Write(ref _session, session);
        session.Wake();

        var sender = Task.Run(() => SendLoopAsync(session), CancellationToken.None);
        var receiver = Task.Run(() => ReceiveLoopAsync(session), CancellationToken.None);
        var meterPump = _meterSource is null ? Task.CompletedTask : Task.Run(() => MeterPumpAsync(session), CancellationToken.None);
        var first = await Task.WhenAny(sender, receiver).ConfigureAwait(false);
        var reason = first.Result;

        Volatile.Write(ref _session, null);
        sessionCts.Cancel();
        if (stop.IsCancellationRequested)
        {
            try
            {
                using var closeTimeout = new CancellationTokenSource(TimeSpan.FromSeconds(1));
                await connection.CloseAsync(closeTimeout.Token).ConfigureAwait(false);
            }
            catch
            {
                // closing anyway
            }
        }

        int? closeCode = null;
        try
        {
            closeCode = connection.CloseCode;
        }
        catch
        {
            // a close code is a hint only
        }

        connection.Abort();
        await Task.WhenAll(sender, receiver, meterPump).ConfigureAwait(false);
        await connection.DisposeAsync().ConfigureAwait(false);
        session.Abandon();
        return (reason, closeCode);
    }

    /// <summary>Reads one meter frame per <see cref="GatewayClientOptions.MeterInterval"/> while the
    /// link is up and offers it to the newest-wins slot only when its seq differs from the last one
    /// offered on this link (the seq moves only on new measurements, so an unchanged reading is not
    /// resent over the WAN). A null read or a throwing read is a transient miss: counted, logged at
    /// most every 30 s, and the loop keeps going. Meters stop only when the surface has none.</summary>
    private async Task MeterPumpAsync(Session session)
    {
        var source = _meterSource!;
        bool hasMeters;
        try
        {
            hasMeters = source.HasMeters;
        }
        catch
        {
            hasMeters = false;
        }

        if (!hasMeters) return;  // the surface genuinely has no meters

        long? lastSeq = null;
        try
        {
            using var timer = new PeriodicTimer(_options.MeterInterval);
            while (await timer.WaitForNextTickAsync(session.Token).ConfigureAwait(false))
            {
                ControlMeterFrame? frame;
                string? failure = null;
                try
                {
                    frame = source.ReadFrame();
                }
                catch (Exception ex)
                {
                    frame = null;
                    failure = ex.Message;
                }

                if (frame is null)
                {
                    ReportMeterMiss(failure);
                    continue;
                }

                if (frame.Seq == lastSeq) continue;  // nothing new since the last frame offered
                lastSeq = frame.Seq;
                OfferMeters(frame.ToJson());
            }
        }
        catch (OperationCanceledException)
        {
        }
    }

    private void ReportMeterMiss(string? reason)
    {
        var count = Interlocked.Increment(ref _meterMisses);
        var now = DateTimeOffset.UtcNow;
        if (count == 1 || now - _lastMeterMissLog >= TimeSpan.FromSeconds(30))
        {
            _lastMeterMissLog = now;
            _log($"gateway: meter read missed{(string.IsNullOrEmpty(reason) ? string.Empty : ": " + reason)}; still polling ({count} misses so far)");
        }
    }

    /// <summary>Meter reads that returned nothing (transient misses).</summary>
    public long MeterMisses => Interlocked.Read(ref _meterMisses);

    private async Task<string> SendLoopAsync(Session session)
    {
        var token = session.Token;
        try
        {
            while (await session.Signal.Reader.WaitToReadAsync(token).ConfigureAwait(false))
            {
                session.Signal.Reader.TryRead(out _);
                while (true)
                {
                    if (session.Failure is { } failure) return failure;

                    byte[]? payload = null;
                    if (session.Results.TryDequeue(out var result))
                    {
                        Interlocked.Decrement(ref session.ResultCount);
                        payload = result;
                    }
                    else if (TakePendingVideoStatus() is { } videoStatus)
                    {
                        payload = videoStatus;
                    }
                    else
                    {
                        ControlStateFrame? state;
                        string? meters = null;
                        lock (_slotLock)
                        {
                            state = _pendingState;
                            _pendingState = null;
                            if (state is null)
                            {
                                meters = _pendingMeters;
                                _pendingMeters = null;
                            }
                        }

                        if (state is not null)
                        {
                            payload = SerializeState(state);
                            if (payload.Length > _options.MaxOutboundFrameBytes)
                            {
                                ReportOversize("state", state.Seq, payload.Length);
                                continue;  // skipped; the next state frame is a full snapshot and resyncs
                            }
                        }
                        else if (meters is not null)
                        {
                            payload = Encoding.UTF8.GetBytes(meters);
                            if (payload.Length > _options.MaxOutboundFrameBytes)
                            {
                                ReportOversize("meters", null, payload.Length);
                                continue;
                            }
                        }
                    }

                    if (payload is null) break;

                    using var sendTimeout = CancellationTokenSource.CreateLinkedTokenSource(token);
                    sendTimeout.CancelAfter(_options.SendTimeout);
                    try
                    {
                        await session.Connection.SendTextAsync(payload, sendTimeout.Token).ConfigureAwait(false);
                    }
                    catch (OperationCanceledException) when (!token.IsCancellationRequested)
                    {
                        return $"send stalled for more than {_options.SendTimeout.TotalSeconds:0} s (uplink too slow)";
                    }
                }
            }

            return session.Failure ?? "sender stopped";
        }
        catch (OperationCanceledException)
        {
            return session.Failure ?? "cancelled";
        }
        catch (Exception ex)
        {
            return "send failed: " + Describe(ex);
        }
    }

    private async Task<string> ReceiveLoopAsync(Session session)
    {
        var token = session.Token;
        try
        {
            while (!token.IsCancellationRequested)
            {
                var message = await session.Connection.ReceiveTextAsync(_options.MaxInboundMessageBytes, token).ConfigureAwait(false);
                if (message is null)
                {
                    return "gateway closed the link" + (session.Connection.CloseReason is { } why ? $" ({why})" : string.Empty);
                }

                HandleMessage(session, message);
            }

            return "cancelled";
        }
        catch (OperationCanceledException)
        {
            return session.Failure ?? "cancelled";
        }
        catch (Exception ex)
        {
            return "receive failed: " + Describe(ex);
        }
    }

    private void HandleMessage(Session session, string message)
    {
        string? requestId = null;
        try
        {
            using var doc = JsonDocument.Parse(message);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return;
            var type = root.TryGetProperty("type", out var typeEl) && typeEl.ValueKind == JsonValueKind.String ? typeEl.GetString() : null;
            if (string.Equals(type, "ping", StringComparison.Ordinal))
            {
                // v0.1 §6: both sides answer {type:"ping"} with {type:"pong"}. Queued with results
                // so it is never dropped as stale and never waits behind state.
                EnqueueFrame(session, PongFrame);
                return;
            }

            if (string.Equals(type, "video", StringComparison.Ordinal))
            {
                HandleVideoFrame(root);  // answered with video-status frames, never a result
                return;
            }

            if (string.Equals(type, "presence", StringComparison.Ordinal))
            {
                SetPresence(ParsePresence(root));  // shown in Settings > Remote; never answered
                return;
            }

            if (!string.Equals(type, "invoke", StringComparison.Ordinal))
            {
                return;  // link, error and any unknown type: ignored (v0.1 §6)
            }

            requestId = root.TryGetProperty("requestId", out var idEl) && idEl.ValueKind == JsonValueKind.String ? idEl.GetString() : null;
            var action = root.TryGetProperty("action", out var actionEl) && actionEl.ValueKind == JsonValueKind.String ? actionEl.GetString() : null;
            if (string.IsNullOrWhiteSpace(action))
            {
                EnqueueResult(session, requestId, new GatewayInvokeReply(false, "Missing 'action'.", null, null, null));
                return;
            }

            string argsJson;
            if (!root.TryGetProperty("args", out var argsEl) || argsEl.ValueKind == JsonValueKind.Null) argsJson = "[]";
            else if (argsEl.ValueKind == JsonValueKind.Array) argsJson = argsEl.GetRawText();
            else
            {
                EnqueueResult(session, requestId, new GatewayInvokeReply(false, "'args' must be an array.", null, null, null));
                return;
            }

            string? clientJson = root.TryGetProperty("client", out var clientEl) && clientEl.ValueKind == JsonValueKind.Object ? clientEl.GetRawText() : null;
            var request = new GatewayInvokeRequest(requestId, action!, argsJson, clientJson);
            _ = RunInvokeAsync(session, request);
        }
        catch (JsonException)
        {
            _log("gateway: ignored a malformed frame from the gateway");
        }
    }

    private async Task RunInvokeAsync(Session session, GatewayInvokeRequest request)
    {
        GatewayInvokeReply reply;
        try
        {
            reply = await _invoker.InvokeAsync(request, session.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (session.Token.IsCancellationRequested)
        {
            return;  // link gone; contract: nothing is replayed
        }
        catch (Exception ex)
        {
            reply = new GatewayInvokeReply(false, "Invocation failed: " + ex.Message, null, null, null);
        }

        EnqueueResult(session, request.RequestId, reply);
    }

    private void EnqueueResult(Session session, string? requestId, GatewayInvokeReply reply)
    {
        var frame = SerializeResult(requestId, reply);
        if (frame.Length > _options.MaxOutboundFrameBytes)
        {
            // Never send something the gateway will drop: the caller would wait forever.
            ReportOversize("result", reply.Seq, frame.Length);
            frame = SerializeResult(requestId, new GatewayInvokeReply(false, $"reply-too-large: {frame.Length} bytes", null, null, reply.Seq));
        }

        EnqueueFrame(session, frame);
    }

    /// <summary><c>{type:"presence", clients:[{id?, name, role}]}</c>. Entries without a string name
    /// and role are skipped; names and roles are trimmed and capped; at most
    /// <see cref="MaxPresenceClients"/> are kept.</summary>
    public static IReadOnlyList<GatewayPresenceClient> ParsePresence(JsonElement frame)
    {
        if (frame.ValueKind != JsonValueKind.Object ||
            !frame.TryGetProperty("clients", out var clients) || clients.ValueKind != JsonValueKind.Array)
        {
            return Array.Empty<GatewayPresenceClient>();
        }

        var list = new List<GatewayPresenceClient>();
        foreach (var item in clients.EnumerateArray())
        {
            if (list.Count >= MaxPresenceClients) break;
            if (item.ValueKind != JsonValueKind.Object) continue;
            var name = Text(item, "name", 80);
            var role = Text(item, "role", 24);
            if (name is null || role is null) continue;
            list.Add(new GatewayPresenceClient(Text(item, "id", 128), name, role));
        }

        return list;

        static string? Text(JsonElement item, string property, int max)
        {
            if (!item.TryGetProperty(property, out var el) || el.ValueKind != JsonValueKind.String) return null;
            var value = el.GetString()?.Trim();
            if (string.IsNullOrEmpty(value)) return null;
            return value.Length > max ? value[..max] : value;
        }
    }

    private void SetPresence(IReadOnlyList<GatewayPresenceClient> next)
    {
        var previous = Interlocked.Exchange(ref _presence, next);
        if (previous.SequenceEqual(next)) return;
        try
        {
            PresenceChanged?.Invoke(this, next);
        }
        catch (Exception ex)
        {
            _log("gateway: presence listener failed — " + ex.Message);
        }
    }

    private static readonly byte[] PongFrame = Encoding.UTF8.GetBytes("{\"type\":\"pong\"}");

    private void EnqueueFrame(Session session, byte[] frame)
    {
        if (session.Token.IsCancellationRequested) return;
        if (Interlocked.Increment(ref session.ResultCount) > _options.MaxPendingResults)
        {
            session.Fail($"more than {_options.MaxPendingResults} replies waiting on the uplink");
            return;
        }

        session.Results.Enqueue(frame);
        session.Wake();
    }

    public static byte[] SerializeResult(string? requestId, GatewayInvokeReply reply)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteString("type", "result");
            if (requestId is null) writer.WriteNull("requestId"); else writer.WriteString("requestId", requestId);
            writer.WriteBoolean("ok", reply.Ok);
            if (reply.Error is null) writer.WriteNull("error"); else writer.WriteString("error", reply.Error);
            writer.WritePropertyName("data");
            if (reply.DataJson is null) writer.WriteNullValue(); else writer.WriteRawValue(reply.DataJson);
            if (reply.PreviewSceneId is not null) writer.WriteString("previewSceneId", reply.PreviewSceneId);
            if (reply.Seq is { } seq) writer.WriteNumber("seq", seq); else writer.WriteNull("seq");
            writer.WriteEndObject();
        }

        return stream.ToArray();
    }

    public static byte[] SerializeState(ControlStateFrame frame) => Encoding.UTF8.GetBytes(frame.ToJson());

    /// <summary>The gateway drops CVP frames over 1 MB (contract v0.1 §6). A frame over
    /// <see cref="GatewayClientOptions.MaxOutboundFrameBytes"/> is skipped and logged loudly
    /// (first time, then at most every 30 s with the running count).</summary>
    private void ReportOversize(string kind, long? seq, int bytes)
    {
        var count = Interlocked.Increment(ref _oversizeFrames);
        var now = DateTimeOffset.UtcNow;
        if (count == 1 || now - _lastOversizeLog >= TimeSpan.FromSeconds(30))
        {
            _lastOversizeLog = now;
            _log($"gateway: SKIPPED an oversized {kind} frame{(seq is { } n ? $" (seq {n})" : string.Empty)}: {bytes} bytes > {_options.MaxOutboundFrameBytes} limit; the gateway would drop it. {count} skipped so far.");
        }
    }

    /// <summary>Frames skipped because they exceeded the gateway's frame limit.</summary>
    public long OversizeFrames => Interlocked.Read(ref _oversizeFrames);

    private void SetStatus(GatewayLinkState state, string? error, int failures, TimeSpan? nextRetry, GatewayProblem problem)
    {
        GatewayStatus next;
        lock (_statusLock)
        {
            var redacted = error is null ? null : _options.Redact(error);
            var unchanged = _status.State == state && _status.LastError == redacted && _status.ConsecutiveFailures == failures && _status.Problem == problem;
            next = new GatewayStatus(state, redacted, unchanged ? _status.Since : DateTimeOffset.UtcNow, _options.DisplayUri, failures, nextRetry,
                Interlocked.Read(ref _droppedState), Interlocked.Read(ref _droppedMeters)) { Problem = problem };
            _status = next;
            if (unchanged) return;
        }

        _log(next.Describe());
        try
        {
            StatusChanged?.Invoke(this, next);
        }
        catch (Exception ex)
        {
            _log("gateway: status listener failed — " + ex.Message);
        }
    }

    /// <summary>Snapshot of the drop counters (state, meters) — also carried on each status change.</summary>
    public (long State, long Meters) DroppedFrames => (Interlocked.Read(ref _droppedState), Interlocked.Read(ref _droppedMeters));

    private string Describe(Exception ex)
    {
        var message = ex.InnerException is { } inner && inner.Message != ex.Message ? $"{ex.Message} ({inner.Message})" : ex.Message;
        return _options.Redact(message);
    }

    // ---- remote video ----

    /// <summary>The video state shown in Settings > Remote and sent to the gateway: a shell-side
    /// refusal or failure while it stands, otherwise what the core reports.</summary>
    public RemoteVideoStatus VideoStatus => EffectiveVideoStatus();

    /// <summary>Raised (any thread) when <see cref="VideoStatus"/> changes state or reason.</summary>
    public event EventHandler<RemoteVideoStatus>? VideoStatusChanged;

    /// <summary>True while an enable has been handed to the core and not yet turned off.</summary>
    public bool VideoActive { get { lock (_videoLock) return _videoActive; } }

    private RemoteVideoStatus EffectiveVideoStatus()
    {
        if (_video is null) return RemoteVideoStatus.Off;
        RemoteVideoStatus? local;
        lock (_videoLock) local = _videoLocal;
        return local ?? SafeVideoStatus();
    }

    private RemoteVideoStatus SafeVideoStatus()
    {
        try
        {
            return _video?.Status ?? RemoteVideoStatus.Off;
        }
        catch
        {
            return RemoteVideoStatus.Off;
        }
    }

    /// <summary><c>{type:"video", enabled, whipUrl, bearerToken?, fps, videoKbps, tracks}</c>.
    /// Validated against the dialled gateway (<see cref="RemoteVideoRequest.Parse"/>). A refused
    /// enable turns any running video off (an instruction CVP cannot trust never leaves the old
    /// one publishing) and is reported back as a <c>video-status</c> frame. Nothing is retried:
    /// the next enable from the gateway is the retry.</summary>
    private void HandleVideoFrame(JsonElement root)
    {
        var request = RemoteVideoRequest.Parse(root, _options.BaseUri, out var reason, out var message);
        if (request is null)
        {
            _log($"gateway: video: refused a request from the gateway — {reason}: {message}");
            if (_video is null)
            {
                QueueVideoStatusFrame(RemoteVideoStatus.Failed(reason, message));
                return;
            }

            SetLocalVideoStatus(RemoteVideoStatus.Failed(reason, message));
            QueueVideo(RemoteVideoRequest.Disable, onlyIfActive: true);
            return;
        }

        if (_video is null)
        {
            // No media engine behind this connector: say so instead of silently ignoring it.
            if (request.Enabled) _log("gateway: video: requested, but this connector has no media engine");
            QueueVideoStatusFrame(request.Enabled ? RemoteVideoStatus.Failed("unavailable") : RemoteVideoStatus.Off);
            return;
        }

        if (request.Enabled && IsAlreadyRunning(request))
        {
            // Contract §8: the gateway re-sends enable (reconnect, token heal). An identical one
            // while the core is healthy is a no-op; anything different restarts with the new
            // URL/token (the core DELETEs the old session with the token that created it).
            _log("gateway: video: unchanged request while already running; nothing to do");
            QueueVideoStatusFrame(EffectiveVideoStatus());
            return;
        }

        _log("gateway: video: " + request);  // ToString never carries the token
        SetLocalVideoStatus(null);
        QueueVideo(request, onlyIfActive: !request.Enabled);
    }

    private static readonly HashSet<string> HealthyVideoStates = new(StringComparer.Ordinal) { "starting", "connecting", "live", "reconnecting" };

    private bool IsAlreadyRunning(RemoteVideoRequest request)
    {
        var fingerprint = request.Fingerprint();
        lock (_videoLock)
        {
            if (!_videoActive || _videoLocal is not null || _videoDesired is not null || _videoInFlightEnabled is not null) return false;
            if (!string.Equals(fingerprint, _videoAppliedFingerprint, StringComparison.Ordinal)) return false;
        }

        return HealthyVideoStates.Contains(SafeVideoStatus().State);
    }

    /// <summary>Turns the video off (if this client ever turned it on).</summary>
    private void StopVideo(string why)
    {
        if (_video is null) return;
        bool active;
        lock (_videoLock) active = _videoActive || (_videoDesired?.Enabled ?? false);
        if (!active) return;
        _log("gateway: video: turning off — " + why);
        QueueVideo(RemoteVideoRequest.Disable, onlyIfActive: true);
    }

    /// <summary>Newest wins: records the request and starts the single worker if idle, so requests
    /// reach the core one at a time and in order, and a disable always lands after an enable.</summary>
    private void QueueVideo(RemoteVideoRequest request, bool onlyIfActive)
    {
        lock (_videoLock)
        {
            if (onlyIfActive && !_videoActive && !(_videoDesired?.Enabled ?? false)) return;
            // An off already on its way (queued, or in flight with nothing newer) is not repeated.
            if (!request.Enabled && (_videoDesired is { Enabled: false } || (_videoDesired is null && _videoInFlightEnabled == false))) return;
            _videoDesired = request;
            if (_videoWorkerRunning) return;
            _videoWorkerRunning = true;
            _videoWorker = Task.Run(VideoWorkerAsync);
        }
    }

    private async Task VideoWorkerAsync()
    {
        while (true)
        {
            RemoteVideoRequest request;
            lock (_videoLock)
            {
                if (_videoDesired is null)
                {
                    _videoInFlightEnabled = null;
                    _videoWorkerRunning = false;
                    return;
                }

                request = _videoDesired;
                _videoInFlightEnabled = request.Enabled;
                _videoDesired = null;  // the token is not kept on this client once handed over
                if (request.Enabled) _videoActive = true;  // from now on a disconnect must turn it off
            }

            var fingerprint = request.Enabled ? request.Fingerprint() : null;
            lock (_videoLock) _videoAppliedFingerprint = null;  // unknown until the core answers
            RemoteVideoApplyResult result;
            try
            {
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
                result = await _video!.ApplyAsync(request, timeout.Token).ConfigureAwait(false);
            }
            catch (Exception ex)
            {
                result = RemoteVideoApplyResult.Refused("core-unavailable", _options.Redact(ex.Message));
            }

            if (request.Enabled && result.Accepted)
            {
                lock (_videoLock) _videoAppliedFingerprint = fingerprint;
            }

            if (!request.Enabled && result.Accepted)
            {
                // Off is off only once the core took it; a failed disable stays "active" so the
                // next disconnect or dispose tries again.
                lock (_videoLock)
                {
                    if (!(_videoDesired?.Enabled ?? false)) _videoActive = false;
                }
            }

            if (!result.Accepted)
            {
                var reason = string.IsNullOrWhiteSpace(result.Reason) ? "core-refused" : result.Reason!;
                _log($"gateway: video: the media engine refused {(request.Enabled ? "video on" : "video off")} — {reason}{(string.IsNullOrWhiteSpace(result.Message) ? "" : ": " + result.Message)}");
                if (request.Enabled) SetLocalVideoStatus(RemoteVideoStatus.Failed(reason, result.Message));
            }
            else
            {
                PublishVideoStatus();
            }
        }
    }

    private void SetLocalVideoStatus(RemoteVideoStatus? local)
    {
        lock (_videoLock) _videoLocal = local;
        PublishVideoStatus();
    }

    private void OnVideoStatusChanged(RemoteVideoStatus _) => PublishVideoStatus();

    /// <summary>One log line, one <see cref="VideoStatusChanged"/> and one <c>video-status</c> frame
    /// per change of state or reason.</summary>
    private void PublishVideoStatus()
    {
        var next = EffectiveVideoStatus();
        lock (_videoLock)
        {
            if (next.SameAs(_videoShown)) return;
            _videoShown = next;
        }

        _log("gateway: video: " + next.State + (next.Reason is { Length: > 0 } r ? " (" + r + ")" : ""));
        QueueVideoStatusFrame(next);
        try
        {
            VideoStatusChanged?.Invoke(this, next);
        }
        catch (Exception ex)
        {
            _log("gateway: video status listener failed — " + ex.Message);
        }
    }

    private void QueueVideoStatusFrame(RemoteVideoStatus status)
    {
        var frame = SerializeVideoStatus(status);
        lock (_slotLock) _pendingVideoStatus = frame;
        Volatile.Read(ref _session)?.Wake();
    }

    private byte[]? TakePendingVideoStatus()
    {
        lock (_slotLock)
        {
            var frame = _pendingVideoStatus;
            _pendingVideoStatus = null;
            return frame;
        }
    }

    /// <summary><c>{type:"video-status", state, reason, message}</c> (remote-protocol.md). Never
    /// carries the token or the WHIP URL.</summary>
    public static byte[] SerializeVideoStatus(RemoteVideoStatus status)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteString("type", "video-status");
            writer.WriteString("state", status.State);
            if (status.Reason is null) writer.WriteNull("reason"); else writer.WriteString("reason", status.Reason);
            writer.WriteString("message", RemoteVideoStatusText.Line(status));
            writer.WriteEndObject();
        }

        return stream.ToArray();
    }

    public async ValueTask DisposeAsync()
    {
        if (Interlocked.Exchange(ref _disposed, 1) == 1) return;
        _stateSource.Changed -= OnStateChanged;
        _stop.Cancel();
        if (_runLoop is not null)
        {
            try
            {
                await _runLoop.WaitAsync(TimeSpan.FromSeconds(3)).ConfigureAwait(false);
            }
            catch (TimeoutException)
            {
                _log("gateway: shutdown did not finish within 3 s; abandoning the link");
                Volatile.Read(ref _session)?.Connection.Abort();
            }
            catch
            {
                // already logged by the loop
            }
        }

        // Remote toggle off, Disconnect, a new configuration and app exit all end here: the core
        // must not keep publishing for a gateway session that no longer exists.
        StopVideo("gateway-stopped");
        Task worker;
        lock (_videoLock) worker = _videoWorker;
        try
        {
            await worker.WaitAsync(TimeSpan.FromSeconds(3)).ConfigureAwait(false);
        }
        catch (TimeoutException)
        {
            _log("gateway: video: the media engine did not confirm video off within 3 s");
        }
        catch
        {
            // logged by the worker
        }

        if (_video is not null) _video.StatusChanged -= OnVideoStatusChanged;
        if (_stateSource is IDisposable disposable) disposable.Dispose();
    }

    private sealed class Session
    {
        private string? _failure;

        public Session(IGatewayConnection connection, CancellationTokenSource cts)
        {
            Connection = connection;
            Token = cts.Token;
        }

        public IGatewayConnection Connection { get; }
        public CancellationToken Token { get; }
        public ConcurrentQueue<byte[]> Results { get; } = new();
        public int ResultCount;
        public Channel<bool> Signal { get; } = Channel.CreateBounded<bool>(new BoundedChannelOptions(1)
        {
            FullMode = BoundedChannelFullMode.DropWrite,
            SingleReader = true
        });

        public string? Failure => Volatile.Read(ref _failure);

        public void Wake() => Signal.Writer.TryWrite(true);

        public void Fail(string reason)
        {
            Interlocked.CompareExchange(ref _failure, reason, null);
            Wake();
        }

        public void Abandon() => Signal.Writer.TryComplete();
    }
}

/// <summary>One crew member the gateway reports as connected. <see cref="Id"/> is the account or
/// invite id when the gateway sends it.</summary>
public sealed record GatewayPresenceClient(string? Id, string Name, string Role);
