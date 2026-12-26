using System.Net;
using System.Net.Http.Headers;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Threading.Channels;

namespace CoreVideoPro.MediaCore.Services;

public enum TallyPublisherKind { Off, Sending, Unreachable, KeyRejected, TakenOver, Misconfigured }

/// <summary>What the publisher has measured about its own link to the tally Worker. Nothing here is a guess: Sending means the last POST
/// got a 200, Viewers is the count in that reply, LastSentUtc is when that reply arrived.</summary>
public sealed record TallyPublisherStatus(
    TallyPublisherKind Kind,
    int? Viewers = null,
    DateTimeOffset? LastSentUtc = null,
    DateTimeOffset? TakenOverAtUtc = null,
    string? Detail = null);

/// <summary>The publisher seen by its owner (the shell's PanelistTallyService), so the owner can be tested without HTTP.
/// <see cref="StatusChanged"/> may be raised while the publisher holds its configuration gate: handlers marshal and never call
/// <see cref="Configure"/>, <see cref="StopAsync"/> or Dispose synchronously.</summary>
public interface ITallyPublisher : IDisposable
{
    TallyPublisherStatus Status { get; }
    event Action? StatusChanged;
    Action<string>? Log { get; set; }
    void Configure(Uri? baseUri, string show, string key);
    void Publish(string status, IReadOnlyList<int> program, IReadOnlyList<int> preview, IReadOnlyList<int> known);
    Task StopAsync(bool sendOff);
}

/// <summary>Posts the full tally state (integer PINs only, never names) to the tally Worker on every change plus a 2 s heartbeat. Latest
/// wins: one state is in flight, newer ones replace older ones that have not been sent. Never blocks the caller (#1426, spec 5.6).</summary>
public sealed class TallyPublisher : ITallyPublisher
{
    public const string DefaultBaseUrl = "https://tally.iamfatness.us/";
    public const string BaseUrlEnvironmentVariable = "COREVIDEO_TALLY_BASE_URL";
    public const int MaxBodyBytes = 16 * 1024;
    public static readonly TimeSpan HeartbeatInterval = TimeSpan.FromSeconds(2);
    public static readonly TimeSpan[] RetryBackoff =
    [
        TimeSpan.FromMilliseconds(250), TimeSpan.FromMilliseconds(500), TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(2), TimeSpan.FromSeconds(2),
    ];

    private static readonly Regex ShowRule = new("^[A-Za-z0-9_-]{1,64}$", RegexOptions.Compiled);

    private sealed record State(string Status, int[] Program, int[] Preview, int[] Known)
    {
        public string Signature => $"{Status}|{string.Join(',', Program)}|{string.Join(',', Preview)}|{string.Join(',', Known)}";
    }

    private enum Outcome { Ok, Retry, Halt, Drop }

    private readonly HttpClient _http;
    private readonly TimeProvider _time;
    private string _session = Guid.NewGuid().ToString("N");
    private readonly SemaphoreSlim _configGate = new(1, 1); // Configure, StopAsync and Dispose never interleave
    private const int MaxReplyBytes = 4096;
    private readonly object _gate = new();
    private readonly Channel<State> _channel = Channel.CreateBounded<State>(
        new BoundedChannelOptions(1) { FullMode = BoundedChannelFullMode.DropOldest, SingleReader = true });

    private State? _latest;
    private State? _last; // the state the loop sends on a heartbeat; loop thread only
    // The loop's pending wait for a Publish (WaitToReadAsync: it consumes nothing); loop thread only. #1627: the channel itself,
    // drained synchronously at the top of each turn, says whether a wake-up is waiting. This task's completion reaches the loop
    // asynchronously, so it is never trusted for that, and a wait made stale by such a drain is dropped, never awaited.
    private Task<bool>? _wake;
    private Uri? _endpoint;
    private string? _key;
    private CancellationTokenSource? _loopCts;
    private Task _loop = Task.CompletedTask;
    private long _seq;
    private string? _poisoned;
    private TallyPublisherStatus _status = new(TallyPublisherKind.Off);
    private bool _disposed;

    /// <summary>Called with a plain line when a body is rejected as a bug (400/413). Never receives the key.</summary>
    public Action<string>? Log { get; set; }

    /// <summary>Limit for one POST including reading the reply body (8 s). Real time, not the injected clock.</summary>
    public TimeSpan RequestTimeout { get; set; } = TimeSpan.FromSeconds(8);

    public event Action? StatusChanged;

    public TallyPublisher() : this(CreateProductionHandler(), TimeProvider.System) { }

    public TallyPublisher(HttpMessageHandler handler, TimeProvider time)
    {
        _time = time;
        _http = new HttpClient(handler) { Timeout = Timeout.InfiniteTimeSpan }; // RequestTimeout covers the body read too
    }

    private static HttpMessageHandler CreateProductionHandler() => new SocketsHttpHandler
    {
        PooledConnectionLifetime = TimeSpan.FromMinutes(5),
        KeepAlivePingPolicy = HttpKeepAlivePingPolicy.WithActiveRequests,
    };

    public TallyPublisherStatus Status { get { lock (_gate) return _status; } }

    /// <summary>The base address used when Configure gets none: COREVIDEO_TALLY_BASE_URL when it is an absolute http(s) URL, else the default.</summary>
    public static Uri ResolveBaseUri(string? environmentValue)
    {
        if (!string.IsNullOrWhiteSpace(environmentValue)
            && Uri.TryCreate(environmentValue.Trim(), UriKind.Absolute, out var u)
            && (u.Scheme == Uri.UriSchemeHttp || u.Scheme == Uri.UriSchemeHttps))
            return u;
        return new Uri(DefaultBaseUrl);
    }

    public void Configure(string show, string key) => Configure(null, show, key);

    /// <summary>Starts (or restarts) sending. A new key or show clears a rejected or taken-over state. A blank key or a bad show name is a
    /// Misconfigured status, not a send.</summary>
    public void Configure(Uri? baseUri, string show, string key)
    {
        // One Configure at a time, so two loops can never run.
        _configGate.Wait();
        try { ConfigureLocked(baseUri, show, key); }
        finally { _configGate.Release(); }
    }

    private void ConfigureLocked(Uri? baseUri, string show, string key)
    {
        CancellationTokenSource? old;
        Task oldLoop;
        lock (_gate)
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            old = _loopCts;
            oldLoop = _loop;
            _loopCts = null;
        }
        old?.Cancel();
        try { oldLoop.Wait(TimeSpan.FromSeconds(2)); } catch { /* loop faults are reported through status */ }
        old?.Dispose();

        if (string.IsNullOrWhiteSpace(key) || !ShowRule.IsMatch(show ?? ""))
        {
            SetStatus(new TallyPublisherStatus(TallyPublisherKind.Misconfigured, Detail: "show name or key is missing or invalid"));
            return;
        }
        var b = baseUri ?? ResolveBaseUri(Environment.GetEnvironmentVariable(BaseUrlEnvironmentVariable));
        if (!IsAllowedBase(b))
        {
            SetStatus(new TallyPublisherStatus(TallyPublisherKind.Misconfigured, Detail: "base address must be https (http only for localhost)"));
            return;
        }
        var root = b.AbsoluteUri.EndsWith('/') ? b.AbsoluteUri : b.AbsoluteUri + "/";
        var cts = new CancellationTokenSource();
        lock (_gate)
        {
            var endpoint = new Uri($"{root}{show}/api/publish");
            var newKey = key.Trim();
            // Same base, show and key and not taken over: this is a settings edit on the same PC, so keep the session and seq. A new session
            // would take the show from ourselves' older run and invite takeover ping-pong between two PCs. A changed address or key, or a
            // restart after a takeover (the Worker answers a superseded session 409 forever), starts a new session.
            var same = _endpoint == endpoint && _key == newKey && _status.Kind != TallyPublisherKind.TakenOver; // read here, after the old loop has stopped
            _endpoint = endpoint;
            _key = newKey;
            _poisoned = null;
            if (!same)
            {
                _session = Guid.NewGuid().ToString("N");
                Interlocked.Exchange(ref _seq, 0);
            }
            _loopCts = cts;
            _status = new TallyPublisherStatus(TallyPublisherKind.Off);
            _loop = Task.Run(() => RunAsync(cts.Token));
        }
        RaiseChanged();
    }

    // The key travels in a header, so plain http is only allowed to this machine.
    private static bool IsAllowedBase(Uri u) =>
        u.IsAbsoluteUri && (u.Scheme == Uri.UriSchemeHttps
            || (u.Scheme == Uri.UriSchemeHttp && (u.IsLoopback || string.Equals(u.Host, "localhost", StringComparison.OrdinalIgnoreCase))));

    private void Say(string line)
    {
        try { Log?.Invoke(line); }
        catch { /* a failing logger must not stop tally */ }
    }

    private void RaiseChanged()
    {
        try { StatusChanged?.Invoke(); }
        catch (Exception ex) { Say($"tally status subscriber threw {ex.GetType().Name}; ignored"); }
    }

    /// <summary>Offers the newest state. Returns at once; an unsent older state is replaced.</summary>
    public void Publish(string status, IReadOnlyList<int> program, IReadOnlyList<int> preview, IReadOnlyList<int> known)
    {
        var s = new State(status, [.. program], [.. preview], [.. known]);
        lock (_gate)
        {
            if (_disposed) return;
            _latest = s;
            if (_poisoned != null && _poisoned != s.Signature) _poisoned = null;
            _channel.Writer.TryWrite(s);
        }
    }

    public async Task StopAsync(bool sendOff)
    {
        await _configGate.WaitAsync().ConfigureAwait(false);
        try { await StopLockedAsync(sendOff).ConfigureAwait(false); }
        finally { _configGate.Release(); }
    }

    private async Task StopLockedAsync(bool sendOff)
    {
        CancellationTokenSource? cts;
        Task loop;
        Uri? endpoint;
        string? key;
        TallyPublisherKind kind;
        lock (_gate)
        {
            cts = _loopCts;
            loop = _loop;
            _loopCts = null;
            endpoint = _endpoint;
            key = _key;
            kind = _status.Kind;
        }
        cts?.Cancel();
        try { await loop.ConfigureAwait(false); } catch (OperationCanceledException) { }
        cts?.Dispose();

        if (sendOff && cts != null && endpoint != null && key != null
            && kind is not (TallyPublisherKind.KeyRejected or TallyPublisherKind.TakenOver or TallyPublisherKind.Misconfigured))
        {
            try
            {
                await PostOnceAsync(Build(new State("off", [], [], []), Interlocked.Increment(ref _seq)), endpoint, key, CancellationToken.None)
                    .ConfigureAwait(false);
            }
            catch { /* best effort: the Worker marks the show stale on its own */ }
        }
        SetStatus(new TallyPublisherStatus(TallyPublisherKind.Off));
    }

    public void Dispose()
    {
        var held = _configGate.Wait(TimeSpan.FromSeconds(3));
        try { DisposeLocked(); }
        finally { if (held) _configGate.Release(); }
    }

    private void DisposeLocked()
    {
        CancellationTokenSource? cts;
        lock (_gate)
        {
            if (_disposed) return;
            _disposed = true;
            cts = _loopCts;
            _loopCts = null;
        }
        cts?.Cancel();
        _channel.Writer.TryComplete();
        try { _loop.Wait(TimeSpan.FromSeconds(2)); } catch { /* the loop reports its own faults */ }
        _http.Dispose();
    }

    private async Task RunAsync(CancellationToken ct)
    {
        try
        {
            _wake = null;
            lock (_gate)
            {
                // Publish writes the channel under this same lock, so a state is either drained here and seen as _latest, or sent after.
                while (_channel.Reader.TryRead(out _)) { }
                _last = _latest;
            }
            var first = _last != null;
            while (!ct.IsCancellationRequested)
            {
                try
                {
                    if (first)
                    {
                        first = false;
                        if (await SendAsync(_last!, ct).ConfigureAwait(false)) return;
                        continue;
                    }
                    if (_channel.Reader.TryRead(out _))
                    {
                        // A wake-up is waiting (a Publish, possibly made during a retry's backoff). Only a wake-up: the value is
                        // ignored, _latest is the single source of truth. Any wait it completed carries nothing more.
                        _wake = null;
                        State? cur;
                        lock (_gate) cur = _latest;
                        if (cur == null || ReferenceEquals(cur, _last)) continue; // already sent (a retry may have taken it)
                        _last = cur;
                        if (await SendAsync(_last!, ct).ConfigureAwait(false)) return;
                        continue;
                    }
                    // Nothing waiting: arm the heartbeat. It is cancelled only by a Publish made after this point.
                    var wake = _wake ??= _channel.Reader.WaitToReadAsync(ct).AsTask();
                    using var dcts = CancellationTokenSource.CreateLinkedTokenSource(ct);
                    var delay = Task.Delay(HeartbeatInterval, _time, dcts.Token);
                    var done = await Task.WhenAny(wake, delay).ConfigureAwait(false);
                    ct.ThrowIfCancellationRequested(); // a cancelled heartbeat delay must not burn a seq on a send that cannot happen
                    if (done == wake)
                    {
                        dcts.Cancel();
                        _wake = null;
                        if (!await wake.ConfigureAwait(false)) return; // the channel was completed (Dispose)
                        continue; // the top of the loop drains it
                    }
                    if (_last == null) continue;
                    if (await SendAsync(_last!, ct).ConfigureAwait(false)) return;
                }
                catch (Exception ex) when (ex is not OperationCanceledException && ex is not ChannelClosedException && !ct.IsCancellationRequested)
                {
                    // Never die silently: say so, show it as unreachable, and try again on the next heartbeat.
                    Say($"tally publisher loop error {ex.GetType().Name}: {Truncate(ex.Message)}");
                    MarkUnreachable();
                    await Task.Delay(HeartbeatInterval, _time, ct).ConfigureAwait(false);
                }
            }
        }
        catch (OperationCanceledException) { }
        catch (ChannelClosedException) { }
    }

    /// <summary>Sends one state with retries. Returns true when the loop must stop (key rejected or taken over).</summary>
    private async Task<bool> SendAsync(State state, CancellationToken ct)
    {
        _last = state;
        lock (_gate) if (_poisoned == state.Signature) return false;
        var body = Build(state, Interlocked.Increment(ref _seq));
        if (body.Length > MaxBodyBytes)
        {
            Poison(state, "state is larger than 16 KB");
            return false;
        }
        Uri endpoint;
        string key;
        lock (_gate) { endpoint = _endpoint!; key = _key!; }

        for (var attempt = 0; ; attempt++)
        {
            Outcome outcome;
            try
            {
                outcome = Classify(await PostOnceAsync(body, endpoint, key, ct).ConfigureAwait(false), state);
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested) { throw; }
            catch (HttpRequestException) { outcome = Outcome.Retry; }
            catch (IOException) { outcome = Outcome.Retry; } // a reset in the middle of the reply body
            catch (OperationCanceledException) { outcome = Outcome.Retry; } // the 8 s HttpClient timeout
            if (outcome == Outcome.Ok || outcome == Outcome.Drop) return false;
            if (outcome == Outcome.Halt) return true;

            MarkUnreachable();
            if (attempt >= RetryBackoff.Length) return false;
            await Task.Delay(RetryBackoff[attempt], _time, ct).ConfigureAwait(false);
            // _latest is always the newest offered state. (A Publish made while the loop's read is pending is handed straight to that read,
            // and that hand-off completes asynchronously, so the channel and the read task cannot be trusted to show it yet.)
            State? newer;
            lock (_gate) newer = ReferenceEquals(_latest, state) ? null : _latest;
            if (newer != null)
            {
                state = newer;
                _last = state;
                body = Build(state, Interlocked.Increment(ref _seq));
                if (body.Length > MaxBodyBytes)
                {
                    Poison(state, "state is larger than 16 KB");
                    return false;
                }
            }
        }
    }

    private byte[] Build(State s, long seq) => JsonSerializer.SerializeToUtf8Bytes(new
    {
        v = 1,
        session = _session,
        seq,
        status = s.Status,
        program = s.Program,
        preview = s.Preview,
        known = s.Known,
    });

    private async Task<(HttpStatusCode Status, string Text)> PostOnceAsync(byte[] body, Uri endpoint, string key, CancellationToken ct)
    {
        using var req = new HttpRequestMessage(HttpMethod.Post, endpoint) { Content = new ByteArrayContent(body) };
        req.Content.Headers.ContentType = new MediaTypeHeaderValue("application/json");
        req.Headers.Authorization = new AuthenticationHeaderValue("Bearer", key);
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(ct);
        limit.CancelAfter(RequestTimeout);
        ct = limit.Token;
        using var resp = await _http.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
        await using var stream = await resp.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
        var buf = new byte[MaxReplyBytes];
        var n = 0;
        while (n < buf.Length)
        {
            var r = await stream.ReadAsync(buf.AsMemory(n), ct).ConfigureAwait(false);
            if (r == 0) break;
            n += r;
        }
        return (resp.StatusCode, System.Text.Encoding.UTF8.GetString(buf, 0, n));
    }

    private void SetStatus(TallyPublisherStatus s)
    {
        lock (_gate) _status = s;
        RaiseChanged();
    }

    private void MarkUnreachable()
    {
        TallyPublisherStatus prev;
        lock (_gate) prev = _status;
        if (prev.Kind == TallyPublisherKind.Unreachable) return;
        SetStatus(prev with { Kind = TallyPublisherKind.Unreachable, Detail = null });
    }

    private void Poison(State s, string why)
    {
        lock (_gate) _poisoned = s.Signature;
        Say($"tally publish rejected as a bug and will not be retried: {why}");
        SetStatus(new TallyPublisherStatus(TallyPublisherKind.Misconfigured, Detail: why));
    }

    private Outcome Classify((HttpStatusCode Status, string Text) r, State s)
    {
        var code = (int)r.Status;
        if (code == 200)
        {
            int? viewers = null;
            try
            {
                using var doc = JsonDocument.Parse(r.Text);
                if (doc.RootElement.TryGetProperty("viewers", out var v) && v.TryGetInt32(out var n)) viewers = n;
            }
            catch (JsonException) { }
            SetStatus(new TallyPublisherStatus(TallyPublisherKind.Sending, viewers, _time.GetUtcNow()));
            return Outcome.Ok;
        }
        if (code == 401)
        {
            SetStatus(new TallyPublisherStatus(TallyPublisherKind.KeyRejected));
            return Outcome.Halt;
        }
        if (code == 409)
        {
            SetStatus(new TallyPublisherStatus(TallyPublisherKind.TakenOver, TakenOverAtUtc: _time.GetUtcNow()));
            return Outcome.Halt;
        }
        if (code is 400 or 413)
        {
            Poison(s, $"HTTP {code}: {Truncate(r.Text)}");
            return Outcome.Drop;
        }
        if (code == 500 && IsNotConfigured(r.Text))
        {
            // The Worker has no PUBLISH_KEYS secret: retrying in 1-8 s bursts would only say "can't reach". Say what is wrong and
            // try again on the next heartbeat (the owner may be setting the secret now); not poisoned, so recovery is automatic.
            SetStatus(new TallyPublisherStatus(TallyPublisherKind.Misconfigured, Detail: NotConfiguredDetail));
            return Outcome.Drop;
        }
        return Outcome.Retry; // 429, 5xx and anything unexpected
    }

    /// <summary>Detail carried by the Misconfigured status when the tally server has no publish keys.</summary>
    public const string NotConfiguredDetail = "tally server not set up";

    private static bool IsNotConfigured(string text)
    {
        try
        {
            using var doc = JsonDocument.Parse(text);
            return doc.RootElement.ValueKind == JsonValueKind.Object
                && doc.RootElement.TryGetProperty("error", out var e) && e.ValueKind == JsonValueKind.String
                && e.GetString() == "not configured";
        }
        catch (JsonException) { return false; }
    }

    private static string Truncate(string t) => t.Length <= 200 ? t : t[..200];
}
