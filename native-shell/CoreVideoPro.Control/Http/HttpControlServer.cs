using System.Collections.Concurrent;
using System.Net;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;

namespace CoreVideoPro.Control.Http;

public sealed record HttpControlServerOptions
{
    /// <summary>TCP port for the HTTP/WebSocket control API.</summary>
    public int ListenPort { get; init; } = 8011;

    /// <summary>Host for the HttpListener prefix. Loopback (default) needs no privileges; use "+"
    /// for LAN access (may require a urlacl / admin on Windows — the operator opts in).</summary>
    public string Host { get; init; } = "127.0.0.1";

    /// <summary>Meter push interval for <c>/ws/meters</c> (remote protocol v0: 25 Hz).</summary>
    public TimeSpan MeterInterval { get; init; } = TimeSpan.FromMilliseconds(40);

    /// <summary>Bearer token, required for non-loopback hosts. When set, requests must send
    /// <c>Authorization: Bearer &lt;token&gt;</c> (or <c>?token=</c> for the WS upgrade).</summary>
    public string? AuthToken { get; init; }

    /// <summary>Validate policy before allocating or starting a listener. Hostnames other than
    /// localhost are treated as network bindings; DNS is not a security boundary.</summary>
    public void Validate()
    {
        if (string.IsNullOrWhiteSpace(Host))
            throw new ArgumentException("A control HTTP bind host is required.", nameof(Host));
        if (ListenPort is < 1 or > 65535)
            throw new ArgumentOutOfRangeException(nameof(ListenPort));

        var loopback = string.Equals(Host, "localhost", StringComparison.OrdinalIgnoreCase) ||
            (IPAddress.TryParse(Host.Trim('[', ']'), out var address) && IPAddress.IsLoopback(address));
        if (!loopback && string.IsNullOrWhiteSpace(AuthToken))
            throw new InvalidOperationException("LAN HTTP/WS control requires a non-empty COREVIDEO_CONTROL_TOKEN. Set a token or disable COREVIDEO_HTTP_LAN to use loopback.");
    }
}

/// <summary>HTTP + WebSocket control transport over <see cref="HttpListener"/>. REST actions and the manifest/state go
/// through <see cref="HttpControlRouter"/>. <c>/ws</c> is the released feedback socket, byte-compatible: the raw
/// camelCase <see cref="ControlState"/> on connect and on every change (Companion and third-party clients read it).
/// <c>/ws/v2</c> (remote protocol v0) receives numbered frames <c>{type: "state", seq, state}</c> from the surface's
/// <see cref="ControlSession"/>: a full snapshot on connect, then one frame per (coalesced) change, in seq order. Both
/// sockets are fed by the same frames. <c>/ws/meters</c> is a separate WebSocket that receives
/// <c>{type: "meters", seq, t, strips, buses}</c>, checked every <see cref="HttpControlServerOptions.MeterInterval"/>
/// (25 Hz) while anyone listens and sent only when the meter source's revision moved (new measurements), when the
/// surface implements <see cref="IControlMeterSource"/>. Every socket has its own bounded
/// send queue, so a slow client never stalls the others. Localhost-only by default. A malformed request is answered,
/// never fatal.</summary>
public sealed class HttpControlServer : IAsyncDisposable
{
    private const int SocketQueueCapacity = 64;

    private readonly IControlSurface _surface;
    private readonly HttpControlServerOptions _options;
    private readonly HttpControlRouter _router;
    private readonly ControlSession _session;
    private readonly object _socketsGate = new();
    private readonly Dictionary<Guid, Outbound> _stateSockets = new();
    private readonly Dictionary<Guid, Outbound> _rawStateSockets = new();
    private readonly Dictionary<Guid, Outbound> _meterSockets = new();
    private HttpListener? _listener;
    private CancellationTokenSource? _cts;
    private Task? _acceptLoop;
    private Task? _meterLoop;

    public HttpControlServer(IControlSurface surface, HttpControlServerOptions? options = null, ControlCatalog? catalog = null, ControlSession? session = null)
    {
        _surface = surface;
        _options = options ?? new HttpControlServerOptions();
        _session = session ?? ControlSession.For(surface);
        _router = new HttpControlRouter(surface, catalog, _session);
    }

    public int ListenPort => _options.ListenPort;

    /// <summary>The router (invoke envelope, lease, seq). A gateway client relays through <see cref="HttpControlRouter.InvokeAsync"/>.</summary>
    public HttpControlRouter Router => _router;

    /// <summary>The shared session: lease + numbered state feed.</summary>
    public ControlSession Session => _session;

    public void Start()
    {
        if (_listener is not null)
        {
            return;
        }

        _options.Validate();
        var listener = new HttpListener();
        try
        {
            listener.Prefixes.Add($"http://{_options.Host}:{_options.ListenPort}/");
            listener.Start();
        }
        catch
        {
            listener.Close();
            throw;
        }
        _listener = listener;
        _cts = new CancellationTokenSource();
        _session.Feed.Published += OnFramePublished;
        _acceptLoop = Task.Run(() => AcceptLoopAsync(_cts.Token));
    }

    private async Task AcceptLoopAsync(CancellationToken cancellationToken)
    {
        var listener = _listener!;
        while (!cancellationToken.IsCancellationRequested)
        {
            HttpListenerContext context;
            try
            {
                context = await listener.GetContextAsync().ConfigureAwait(false);
            }
            catch (Exception) when (cancellationToken.IsCancellationRequested)
            {
                break;
            }
            catch (HttpListenerException)
            {
                break;  // listener stopped
            }
            catch (ObjectDisposedException)
            {
                break;
            }

            _ = HandleContextAsync(context, cancellationToken);
        }
    }

    private async Task HandleContextAsync(HttpListenerContext context, CancellationToken cancellationToken)
    {
        try
        {
            if (!IsAuthorized(context.Request))
            {
                await WriteResponseAsync(context, HttpControlResponse.Json(401, "{\"ok\":false,\"error\":\"Unauthorized\"}")).ConfigureAwait(false);
                return;
            }

            var path = context.Request.Url?.AbsolutePath ?? "/";
            if (context.Request.IsWebSocketRequest && IsSocketPath(path, out var kind))
            {
                await HandleWebSocketAsync(context, kind, cancellationToken).ConfigureAwait(false);
                return;
            }

            string? body = null;
            if (context.Request.HasEntityBody)
            {
                using var reader = new StreamReader(context.Request.InputStream, context.Request.ContentEncoding ?? Encoding.UTF8);
                body = await reader.ReadToEndAsync(cancellationToken).ConfigureAwait(false);
            }

            var response = await _router.HandleAsync(context.Request.HttpMethod, path, body, OriginOf(context.Request, IsTokenAuthenticated(context.Request)),
                context.Request.RemoteEndPoint?.Address.ToString(), cancellationToken).ConfigureAwait(false);
            await WriteResponseAsync(context, response).ConfigureAwait(false);
        }
        catch
        {
            try
            {
                context.Response.StatusCode = 500;
                context.Response.Close();
            }
            catch
            {
                // response already gone
            }
        }
    }

    private enum SocketKind { RawState, State, Meters }

    private static bool IsSocketPath(string? path, out SocketKind kind)
    {
        var trimmed = (path ?? "/").TrimEnd('/');
        kind = trimmed switch { "/ws/meters" => SocketKind.Meters, "/ws/v2" => SocketKind.State, _ => SocketKind.RawState };
        return trimmed is "/ws" or "/ws/v2" or "/ws/meters";
    }

    /// <summary>Owner ruling 2026-12-19: a caller the TRANSPORT authenticates is the local operator, wherever it sits.
    /// That is a request carrying the valid control token (COREVIDEO_CONTROL_TOKEN, required for a LAN bind: Companion
    /// or a Stream Deck on another PC), or a loopback connection with no forwarding header. Anything else (a loopback
    /// relay of an unauthenticated caller) is remote. A body <c>client</c> is always remote, whatever the transport.</summary>
    public static ControlOrigin OriginOf(HttpListenerRequest request, bool tokenAuthenticated) =>
        OriginOf(request.RemoteEndPoint?.Address, tokenAuthenticated, request.Headers["X-Forwarded-For"], request.Headers["Forwarded"], request.Headers["X-Real-IP"]);

    public static ControlOrigin OriginOf(IPAddress? remote, bool tokenAuthenticated, params string?[] forwardingHeaders) =>
        tokenAuthenticated || (remote is not null && IPAddress.IsLoopback(remote) && forwardingHeaders.All(string.IsNullOrEmpty))
            ? ControlOrigin.Local
            : ControlOrigin.Remote;

    /// <summary>True when a token is configured and this request presented it (bearer header, or <c>?token=</c> on a WS upgrade).</summary>
    private bool IsTokenAuthenticated(HttpListenerRequest request) =>
        !string.IsNullOrWhiteSpace(_options.AuthToken) && IsAuthorized(request);

    private bool IsAuthorized(HttpListenerRequest request)
    {
        if (string.IsNullOrWhiteSpace(_options.AuthToken))
        {
            return true;
        }

        var header = request.Headers["Authorization"];
        if (header is not null && header.StartsWith("Bearer ", StringComparison.OrdinalIgnoreCase) &&
            string.Equals(header["Bearer ".Length..], _options.AuthToken, StringComparison.Ordinal))
        {
            return true;
        }

        // Allow the token on the query string for the WS upgrades (browsers can't set WS headers).
        return request.IsWebSocketRequest && IsSocketPath(request.Url?.AbsolutePath, out _) &&
            string.Equals(request.QueryString["token"], _options.AuthToken, StringComparison.Ordinal);
    }

    private static async Task WriteResponseAsync(HttpListenerContext context, HttpControlResponse response)
    {
        var bytes = Encoding.UTF8.GetBytes(response.Body);
        context.Response.StatusCode = response.Status;
        context.Response.ContentType = response.ContentType;
        context.Response.ContentLength64 = bytes.Length;
        context.Response.Headers["Access-Control-Allow-Origin"] = "*";
        await context.Response.OutputStream.WriteAsync(bytes).ConfigureAwait(false);
        context.Response.Close();
    }

    private async Task HandleWebSocketAsync(HttpListenerContext context, SocketKind kind, CancellationToken cancellationToken)
    {
        HttpListenerWebSocketContext wsContext;
        try
        {
            wsContext = await context.AcceptWebSocketAsync(subProtocol: null).ConfigureAwait(false);
        }
        catch
        {
            context.Response.StatusCode = 400;
            context.Response.Close();
            return;
        }

        var socket = wsContext.WebSocket;
        var id = Guid.NewGuid();
        var outbound = new Outbound(socket);
        var sender = outbound.RunAsync(cancellationToken);
        if (kind == SocketKind.Meters)
        {
            lock (_socketsGate)
            {
                _meterSockets[id] = outbound;
                if (_meterLoop is null || _meterLoop.IsCompleted)
                {
                    _lastMeterSeq = null;
                    _meterLoop = Task.Run(() => MeterLoopAsync(_cts!.Token));
                }
                else if (_session.ReadMeterFrame() is { } current)
                {
                    // A late joiner gets the current frame at once instead of waiting for the next change.
                    outbound.Enqueue(Encoding.UTF8.GetBytes(current.ToJson()));
                }
            }
        }
        else
        {
            // Read the snapshot first (on the surface's own thread), then register and queue it under the gate the
            // broadcast takes; a frame published in between is newer and is also queued, so the order holds.
            ControlStateFrame snapshot;
            try { snapshot = await _session.Feed.SnapshotAsync(cancellationToken).ConfigureAwait(false); }
            catch { snapshot = _session.Feed.LastFrame ?? new ControlStateFrame(0, ControlState.Empty); }
            lock (_socketsGate)
            {
                var latest = _session.Feed.LastFrame;
                var first = latest is not null && latest.Seq > snapshot.Seq ? latest : snapshot;
                (kind == SocketKind.State ? _stateSockets : _rawStateSockets)[id] = outbound;
                outbound.Enqueue(Encoding.UTF8.GetBytes(kind == SocketKind.State ? first.ToJson() : RawJson(first)));
            }
        }

        try
        {
            // Drain incoming frames until close (commands go to POST /invoke or the gateway, not over this socket).
            var buffer = new byte[1024];
            while (socket.State == WebSocketState.Open && !cancellationToken.IsCancellationRequested)
            {
                var result = await socket.ReceiveAsync(new ArraySegment<byte>(buffer), cancellationToken).ConfigureAwait(false);
                if (result.MessageType == WebSocketMessageType.Close)
                {
                    outbound.Complete();
                    await sender.ConfigureAwait(false);
                    // Complete the close handshake so the client's CloseAsync resolves cleanly instead of seeing a reset.
                    await socket.CloseAsync(WebSocketCloseStatus.NormalClosure, null, CancellationToken.None).ConfigureAwait(false);
                    break;
                }
            }
        }
        catch
        {
            // client vanished / cancelled
        }
        finally
        {
            lock (_socketsGate)
            {
                _stateSockets.Remove(id);
                _rawStateSockets.Remove(id);
                _meterSockets.Remove(id);
            }

            outbound.Complete();
            try
            {
                if (socket.State == WebSocketState.Open)
                {
                    await socket.CloseAsync(WebSocketCloseStatus.NormalClosure, null, CancellationToken.None).ConfigureAwait(false);
                }
            }
            catch
            {
            }

            socket.Dispose();
        }
    }

    private static string RawJson(ControlStateFrame frame) => JsonSerializer.Serialize(frame.State, HttpControlRouter.JsonOptions);

    private void OnFramePublished(ControlStateFrame frame)
    {
        lock (_socketsGate)
        {
            if (_stateSockets.Count > 0)
            {
                var bytes = Encoding.UTF8.GetBytes(frame.ToJson());
                foreach (var outbound in _stateSockets.Values) outbound.Enqueue(bytes);
            }

            if (_rawStateSockets.Count > 0)
            {
                var raw = Encoding.UTF8.GetBytes(RawJson(frame));
                foreach (var outbound in _rawStateSockets.Values) outbound.Enqueue(raw);
            }
        }
    }

    private long? _lastMeterSeq;

    /// <summary>One meter frame now (see <see cref="ControlSession.ReadMeterFrame"/>).</summary>
    public ControlMeterFrame? ReadMeterFrame() => _session.ReadMeterFrame();

    private async Task MeterLoopAsync(CancellationToken cancellationToken)
    {
        using var timer = new PeriodicTimer(_options.MeterInterval);
        while (!cancellationToken.IsCancellationRequested)
        {
            Outbound[] targets;
            lock (_socketsGate)
            {
                if (_meterSockets.Count == 0)
                {
                    _meterLoop = null;
                    return;
                }

                targets = _meterSockets.Values.ToArray();
            }

            // Change-driven: a frame goes out only when the source's revision moved since the last one sent.
            if (ReadMeterFrame() is { } frame && frame.Seq != _lastMeterSeq)
            {
                _lastMeterSeq = frame.Seq;
                var bytes = Encoding.UTF8.GetBytes(frame.ToJson());
                foreach (var outbound in targets) outbound.Enqueue(bytes);
            }

            try
            {
                if (!await timer.WaitForNextTickAsync(cancellationToken).ConfigureAwait(false)) return;
            }
            catch (OperationCanceledException)
            {
                return;
            }
        }
    }

    public async ValueTask DisposeAsync()
    {
        _session.Feed.Published -= OnFramePublished;
        _cts?.Cancel();
        try
        {
            _listener?.Stop();
        }
        catch
        {
        }

        Outbound[] all;
        lock (_socketsGate)
        {
            all = _stateSockets.Values.Concat(_rawStateSockets.Values).Concat(_meterSockets.Values).ToArray();
            _stateSockets.Clear();
            _rawStateSockets.Clear();
            _meterSockets.Clear();
        }

        foreach (var outbound in all)
        {
            outbound.Abort();
        }

        if (_acceptLoop is not null)
        {
            try
            {
                await _acceptLoop.ConfigureAwait(false);
            }
            catch
            {
            }
        }

        _listener?.Close();
        _cts?.Dispose();
        _listener = null;
    }

    /// <summary>One socket's outbound queue and its single sender (a WebSocket forbids concurrent sends). Bounded:
    /// a client that cannot keep up loses its OLDEST queued frames. Each state frame is a full snapshot and each meter
    /// frame stands alone, so the newest frame is always the one worth sending.</summary>
    private sealed class Outbound
    {
        private readonly WebSocket _socket;
        private readonly Channel<byte[]> _queue = Channel.CreateBounded<byte[]>(new BoundedChannelOptions(SocketQueueCapacity)
        {
            SingleReader = true,
            FullMode = BoundedChannelFullMode.DropOldest
        });

        public Outbound(WebSocket socket) => _socket = socket;

        public void Enqueue(byte[] frame) => _queue.Writer.TryWrite(frame);

        public void Complete() => _queue.Writer.TryComplete();

        public void Abort()
        {
            Complete();
            try { _socket.Abort(); } catch { }
        }

        public async Task RunAsync(CancellationToken cancellationToken)
        {
            try
            {
                await foreach (var frame in _queue.Reader.ReadAllAsync(cancellationToken).ConfigureAwait(false))
                {
                    if (_socket.State != WebSocketState.Open) return;
                    await _socket.SendAsync(new ArraySegment<byte>(frame), WebSocketMessageType.Text, endOfMessage: true, cancellationToken).ConfigureAwait(false);
                }
            }
            catch
            {
                // socket gone; the receive loop cleans up
            }
        }
    }
}
