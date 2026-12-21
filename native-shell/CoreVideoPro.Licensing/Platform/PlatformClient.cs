using System.Buffers;
using System.Diagnostics;
using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace CoreVideoPro.Licensing;

/// <summary>
/// The platform's machine API (docs/reference/platform-api.md R1, R37-R43; C1-C3). One <see cref="HttpClient"/> per client, every
/// call bounded by its own timeout linked to the caller's token, so a black-holed platform gives up on time (Review Focus 2).
///
/// DPoP: every call but R1 carries a fresh proof; machine calls (R41-R43) send <c>Authorization: DPoP &lt;access token&gt;</c> and
/// never <c>Bearer</c>. A <c>401 invalid_dpop_proof</c> answer to a request that carried a proof is the only answer whose
/// <c>Date</c> reaches <see cref="PlatformClock.ObserveServerDate"/>; when that corrects the clock the call is sent once more with
/// a new proof. The platform spends nothing on a refused proof (R38, R40), so that retry is not the R40 lost-answer retry, which is
/// <see cref="RefreshRotation"/>'s alone: <see cref="RefreshOnceAsync"/> is raw.
///
/// Answers are parsed strictly (<see cref="PlatformException.Unexpected"/>). Nothing here logs, and no exception carries a URL,
/// body, token, credential, code or proof.
/// </summary>
public sealed class PlatformClient : IDisposable
{
    public static readonly TimeSpan DefaultTimeout = TimeSpan.FromSeconds(15);

    /// <summary>A real answer is a few KiB; a larger body is not the platform's.</summary>
    public const int MaxAnswerBytes = 64 * 1024;

    /// <summary>The platform answers 429 with <c>retry-after: 60</c> (platform-api.md, rate limits).</summary>
    private const int RateLimitedWaitS = 60;

    private const string DeviceGrantType = "urn:ietf:params:oauth:grant-type:device_code";

    private readonly HttpClient _http;
    private readonly PlatformClock _clock;
    private readonly DpopProofs _dpop;
    private readonly TimeSpan _timeout;
    private readonly string _origin;

    /// <summary>
    /// <paramref name="origin"/> is the platform origin (https, or http on loopback for a local dev server), with no path, query or
    /// userinfo. The handler is not disposed with the client. <paramref name="timeout"/> bounds each call (default 15 s).
    /// </summary>
    public PlatformClient(HttpMessageHandler handler, Uri origin, PlatformClock clock, DpopProofs dpop, TimeSpan timeout)
    {
        ArgumentNullException.ThrowIfNull(handler);
        ArgumentNullException.ThrowIfNull(origin);
        if (!origin.IsAbsoluteUri || origin.UserInfo.Length > 0 || origin.AbsolutePath != "/" || origin.Query.Length > 0 || origin.Fragment.Length > 0 ||
            !(origin.Scheme == Uri.UriSchemeHttps || (origin.Scheme == Uri.UriSchemeHttp && origin.IsLoopback)))
        {
            throw new ArgumentException("the platform origin must be https://host[:port] (http only on loopback)", nameof(origin));
        }
        if (timeout <= TimeSpan.Zero) throw new ArgumentOutOfRangeException(nameof(timeout));
        _http = new HttpClient(handler, disposeHandler: false) { Timeout = Timeout.InfiniteTimeSpan };
        _clock = clock ?? throw new ArgumentNullException(nameof(clock));
        _dpop = dpop ?? throw new ArgumentNullException(nameof(dpop));
        _timeout = timeout;
        _origin = origin.GetLeftPart(UriPartial.Authority);
        Origin = new Uri(_origin);
    }

    public Uri Origin { get; }

    /// <summary>R37: a device code bound to <paramref name="key"/>.</summary>
    public async Task<DeviceCodeAnswer> RequestDeviceCodeAsync(IMachineKey key, string product, MachineInfo info, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(product);
        var body = Json(w =>
        {
            w.WriteString("product", product);
            WriteMachine(w, info);
        });
        var a = await SendAsync(key, HttpMethod.Post, "/api/device/code", body, null, ct).ConfigureAwait(false);
        var o = a.Ok(200);
        var uri = Strict.Text(o, "verification_uri", a.Status, 512);
        var complete = Strict.Text(o, "verification_uri_complete", a.Status, 512);
        return new DeviceCodeAnswer(
            Strict.Text(o, "device_code", a.Status, 256),
            Strict.Text(o, "user_code", a.Status, 32),
            OnOrigin(uri, a.Status),
            OnOrigin(complete, a.Status),
            Strict.PositiveInt(o, "expires_in", a.Status, 3600),
            Strict.PositiveInt(o, "interval", a.Status, 600));
    }

    /// <summary>R38, one poll. Never throws for a platform answer or a lost one (<see cref="DevicePoll.Failed"/>); throws only when
    /// <paramref name="ct"/> is cancelled. A <c>Failed</c> with <c>invalid_grant</c> here means the code was already used (its grant
    /// was lost): start sign-in again. It is not a sign-out, so device-flow callers must not read
    /// <see cref="PlatformException.MeansSignedOut"/> or show sign-out wording for it.</summary>
    public async Task<DevicePoll> PollDeviceTokenAsync(IMachineKey key, string deviceCode, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(deviceCode);
        var body = Json(w =>
        {
            w.WriteString("grant_type", DeviceGrantType);
            w.WriteString("device_code", deviceCode);
        });
        try
        {
            var a = await SendAsync(key, HttpMethod.Post, "/api/device/token", body, null, ct).ConfigureAwait(false);
            if (a.Status == 200) return new DevicePoll.Granted(ParseGrant(a.Ok(200), a.Status));
            return a.Error switch
            {
                "authorization_pending" when a.Status == 400 => new DevicePoll.Pending(),
                "slow_down" when a.Status == 400 => new DevicePoll.SlowDown(),
                "access_denied" when a.Status == 400 => new DevicePoll.Denied(),
                "expired_token" when a.Status == 400 => new DevicePoll.Expired(),
                _ => new DevicePoll.Failed(a.Failure()),
            };
        }
        catch (PlatformException e)
        {
            return new DevicePoll.Failed(e);
        }
    }

    /// <summary>
    /// R38 until a terminal outcome: waits the interval before each poll (RFC 8628 3.4) through <paramref name="delay"/>, adds 5 s on
    /// <c>slow_down</c>, rides out lost answers, 429 and 5xx, and returns <see cref="DevicePoll.Expired"/> without polling once the
    /// next poll would fall past <c>expires_in</c>. Returns Granted, Denied, Expired or Failed.
    /// </summary>
    public async Task<DevicePoll> PollUntilDoneAsync(IMachineKey key, DeviceCodeAnswer code, Func<TimeSpan, CancellationToken, Task> delay, CancellationToken ct)
    {
        ArgumentNullException.ThrowIfNull(code);
        ArgumentNullException.ThrowIfNull(delay);
        var interval = code.Interval;
        var wait = interval;
        var waited = 0L;
        while (true)
        {
            if (waited + wait > code.ExpiresIn) return new DevicePoll.Expired();
            await delay(TimeSpan.FromSeconds(wait), ct).ConfigureAwait(false);
            waited += wait;
            wait = interval;
            var poll = await PollDeviceTokenAsync(key, code.DeviceCode, ct).ConfigureAwait(false);
            switch (poll)
            {
                case DevicePoll.Pending:
                    continue;
                case DevicePoll.SlowDown:
                    interval += 5;
                    wait = interval;
                    continue;
                case DevicePoll.Failed { Error.Status: 429 }:
                    wait = Math.Max(interval, RateLimitedWaitS); // the platform's retry-after (review Minor 4)
                    continue;
                case DevicePoll.Failed { Error: { } e } when e.Transport || e.Status >= 500:
                    continue;
                default:
                    return poll;
            }
        }
    }

    /// <summary>R39: enrols this machine with an enrolment token (the token is the credential). Throws <see cref="PlatformException"/>.</summary>
    public async Task<MachineGrant> EnrolAsync(IMachineKey key, string enrolmentToken, MachineInfo info, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(enrolmentToken);
        var body = Json(w =>
        {
            w.WriteString("enrolment_token", enrolmentToken);
            WriteMachine(w, info);
        });
        var a = await SendAsync(key, HttpMethod.Post, "/api/machine/enrol", body, null, ct).ConfigureAwait(false);
        return ParseGrant(a.Ok(200), a.Status);
    }

    /// <summary>
    /// R40, raw: presents <paramref name="refresh"/> once (plus one corrected-proof resend after a clock fix, which spends nothing).
    /// Call it only through <see cref="RefreshRotation"/>, which applies the reuse rules.
    /// </summary>
    public async Task<RefreshAnswer> RefreshOnceAsync(IMachineKey key, string refresh, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(refresh);
        var body = Json(w =>
        {
            w.WriteString("grant_type", "refresh_token");
            w.WriteString("refresh_token", refresh);
        });
        var a = await SendAsync(key, HttpMethod.Post, "/api/machine/token", body, null, ct).ConfigureAwait(false);
        var o = a.Ok(200);
        Strict.OneOf(o, "token_type", a.Status, "DPoP");
        return new RefreshAnswer(Strict.Text(o, "access_token", a.Status), Strict.PositiveInt(o, "expires_in", a.Status, 86_400), Strict.Text(o, "refresh_token", a.Status, 256));
    }

    /// <summary>R41: a fresh lease. Throws <see cref="PlatformException"/> (401 <c>invalid_token</c> when the access token expired).</summary>
    public async Task<LeaseAnswer> RenewLeaseAsync(IMachineKey key, string access, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(access);
        var a = await SendAsync(key, HttpMethod.Post, "/api/machine/lease", Json(_ => { }), access, ct).ConfigureAwait(false);
        var o = a.Ok(200);
        var tier = Strict.OneOf(o, "tier", a.Status, "licensed", "trial");
        string? reason = null;
        if (tier == "trial" && Strict.OptionalText(o, "reason", a.Status) is { } r)
        {
            reason = r is "no-free-seats" or "seats-over-limit" ? r : throw PlatformException.Unexpected(a.Status);
        }
        return new LeaseAnswer(Strict.Text(o, "lease", a.Status), Strict.Time(o, "renew_after", a.Status), Strict.Time(o, "expires", a.Status), tier, reason);
    }

    /// <summary>R42: signs this machine out (204). Throws <see cref="PlatformException"/>.</summary>
    public async Task SignOutAsync(IMachineKey key, string access, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(access);
        var a = await SendAsync(key, HttpMethod.Post, "/api/machine/sign-out", null, access, ct).ConfigureAwait(false);
        if (a.Status != 204) throw a.Failure();
    }

    /// <summary>R43. Throws <see cref="PlatformException"/>.</summary>
    public async Task<MachineMe> GetMeAsync(IMachineKey key, string access, CancellationToken ct)
    {
        ArgumentException.ThrowIfNullOrEmpty(access);
        var a = await SendAsync(key, HttpMethod.Get, "/api/machine/me", null, access, ct).ConfigureAwait(false);
        var o = a.Ok(200);
        var m = Strict.Object(o, "machine", a.Status);
        var machine = new MachineMe.MachineRef(
            Strict.Text(m, "id", a.Status, 64),
            Strict.Text(m, "name", a.Status, 200),
            Strict.OneOf(m, "product", a.Status, "pro", "edge", "volt-server"),
            Strict.OneOf(m, "kind", a.Status, "venue", "cloud"),
            Strict.Show(m, a.Status));
        var lease = Strict.OptionalObject(o, "lease", a.Status) is { } l
            ? new MachineMe.LiveLease(Strict.Time(l, "expires", a.Status), Strict.Time(l, "renew_after", a.Status))
            : null;
        return new MachineMe(machine, Strict.Org(o, a.Status), lease);
    }

    /// <summary>
    /// R2 <c>GET /healthz</c>: true only for a 200. Public, no proof, nothing secret sent. A lost answer, a timeout or any other status
    /// is false; only cancellation by <paramref name="ct"/> throws. Used before a quarantined credential is presented.
    /// </summary>
    public async Task<bool> ProbeAsync(CancellationToken ct)
    {
        try
        {
            var a = await SendAsync(null, HttpMethod.Get, "/healthz", null, null, ct).ConfigureAwait(false);
            return a.Status == 200;
        }
        catch (PlatformException)
        {
            return false;
        }
    }

    /// <summary>R1: the platform's signing keys. Public, no proof. Throws <see cref="PlatformException"/>.</summary>
    public async Task<Jwks> FetchJwksAsync(CancellationToken ct)
    {
        var a = await SendAsync(null, HttpMethod.Get, "/.well-known/jwks.json", null, null, ct).ConfigureAwait(false);
        a.Ok(200);
        try
        {
            return Jwks.Parse(Encoding.UTF8.GetString(a.Raw));
        }
        catch (FormatException)
        {
            throw PlatformException.Unexpected(a.Status);
        }
    }

    public void Dispose() => _http.Dispose();

    // ---- transport ---------------------------------------------------------------------------------------------------------

    /// <summary>
    /// One call. A DPoP request (<paramref name="key"/> set) refused with <c>401 invalid_dpop_proof</c> and a <c>Date</c> that
    /// corrects the clock is sent once more with a new proof. One timeout covers both sends, so no method takes longer than the
    /// client's timeout (review Minor 3). Lost answers are <see cref="PlatformException"/> with
    /// <see cref="PlatformException.Transport"/>; cancellation by <paramref name="ct"/> is <see cref="OperationCanceledException"/>.
    /// </summary>
    private async Task<Answer> SendAsync(IMachineKey? key, HttpMethod method, string path, byte[]? body, string? access, CancellationToken ct)
    {
        var started = Stopwatch.GetTimestamp();
        for (var attempt = 0; ; attempt++)
        {
            var left = _timeout - Stopwatch.GetElapsedTime(started);
            if (left <= TimeSpan.Zero) throw new PlatformException(0, "timeout", transport: true);
            var answer = await ExchangeAsync(key, method, path, body, access, left, ct).ConfigureAwait(false);
            // Carry 2: only a proof refusal to a request that carried a proof may move the DPoP clock; every other Date is ignored.
            if (key is not null && answer.Status == 401 && answer.Error == "invalid_dpop_proof" && answer.Date is { } date &&
                _clock.ObserveServerDate(date) && attempt == 0)
            {
                continue;
            }
            return answer;
        }
    }

    private async Task<Answer> ExchangeAsync(IMachineKey? key, HttpMethod method, string path, byte[]? body, string? access, TimeSpan budget, CancellationToken ct)
    {
        var url = _origin + path;
        // The request and the timeout source belong to the exchange task, which disposes them when it ends: after a timeout an
        // abandoned exchange may still be using both.
        var request = new HttpRequestMessage(method, url);
        request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        if (key is not null) request.Headers.TryAddWithoutValidation("DPoP", _dpop.Create(key, method.Method, url, access));
        if (access is not null) request.Headers.Authorization = new AuthenticationHeaderValue("DPoP", access);
        if (body is not null)
        {
            request.Content = new ByteArrayContent(body);
            request.Content.Headers.ContentType = new MediaTypeHeaderValue("application/json");
        }

        var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        cts.CancelAfter(budget);
        var token = cts.Token; // read before the exchange starts: it may finish (and dispose cts) synchronously
        var exchange = ExchangeCoreAsync(request, cts);
        try
        {
            // WaitAsync: a handler that ignores cancellation (a black hole) still cannot hold the caller past the timeout. Its late
            // answer is dropped with the abandoned task and never reaches a caller (answers are matched to their request).
            return await exchange.WaitAsync(token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested)
        {
            Abandon(exchange);
            throw new OperationCanceledException(ct);
        }
        catch (OperationCanceledException)
        {
            Abandon(exchange);
            throw new PlatformException(0, "timeout", transport: true);
        }
        catch (Exception e) when (e is HttpRequestException or IOException)
        {
            throw new PlatformException(0, "transport", transport: true);
        }
    }

    private async Task<Answer> ExchangeCoreAsync(HttpRequestMessage request, CancellationTokenSource cts)
    {
        try
        {
            var ct = cts.Token;
            using var response = await _http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
            var status = (int)response.StatusCode;
            var raw = await ReadCappedAsync(response.Content, status, ct).ConfigureAwait(false);
            return Answer.From(status, response.Headers.Date, raw);
        }
        finally
        {
            request.Dispose();
            cts.Dispose();
        }
    }

    private static async Task<byte[]> ReadCappedAsync(HttpContent content, int status, CancellationToken ct)
    {
        if (content.Headers.ContentLength > MaxAnswerBytes) throw PlatformException.Unexpected(status);
        await using var stream = await content.ReadAsStreamAsync(ct).ConfigureAwait(false);
        var buffer = new ArrayBufferWriter<byte>();
        while (true)
        {
            var span = buffer.GetMemory(8192);
            var n = await stream.ReadAsync(span, ct).ConfigureAwait(false);
            if (n == 0) break;
            buffer.Advance(n);
            if (buffer.WrittenCount > MaxAnswerBytes) throw PlatformException.Unexpected(status);
        }
        return buffer.WrittenSpan.ToArray();
    }

    private static void Abandon(Task<Answer> exchange) =>
        _ = exchange.ContinueWith(static t => _ = t.Exception, CancellationToken.None, TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);

    private Uri OnOrigin(string text, int status)
    {
        // The app opens this address in the browser: it must be the platform's own.
        if (!Uri.TryCreate(text, UriKind.Absolute, out var uri) || uri.GetLeftPart(UriPartial.Authority) != _origin || uri.UserInfo.Length > 0)
        {
            throw PlatformException.Unexpected(status);
        }
        return uri;
    }

    private static MachineGrant ParseGrant(JsonElement o, int status)
    {
        Strict.OneOf(o, "token_type", status, "DPoP");
        return new MachineGrant(
            Strict.Text(o, "machine_id", status, 64),
            Strict.Org(o, status),
            Strict.Show(o, status),
            Strict.OneOf(o, "kind", status, "venue", "cloud"),
            Strict.Text(o, "access_token", status),
            Strict.PositiveInt(o, "expires_in", status, 86_400),
            Strict.Text(o, "refresh_token", status, 256),
            Strict.Text(o, "lease", status));
    }

    private static void WriteMachine(Utf8JsonWriter w, MachineInfo info)
    {
        ArgumentNullException.ThrowIfNull(info);
        var clean = info.Clamped();
        w.WriteStartObject("machine");
        w.WriteString("name", clean.Name);
        w.WriteString("os", clean.Os);
        if (clean.KindHint is null) w.WriteNull("kind_hint");
        else w.WriteString("kind_hint", clean.KindHint);
        w.WriteEndObject();
    }

    private static byte[] Json(Action<Utf8JsonWriter> body)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using (var w = new Utf8JsonWriter(buffer))
        {
            w.WriteStartObject();
            body(w);
            w.WriteEndObject();
        }
        return buffer.WrittenSpan.ToArray();
    }

    /// <summary>One answer: status, the <c>Date</c> header, the raw body, and the parsed body when it is a JSON object.</summary>
    private sealed record Answer(int Status, DateTimeOffset? Date, byte[] Raw, JsonElement? Body, string? Error)
    {
        public static Answer From(int status, DateTimeOffset? date, byte[] raw)
        {
            JsonElement? body = null;
            if (raw.Length > 0)
            {
                try
                {
                    using var doc = JsonDocument.Parse(raw);
                    if (doc.RootElement.ValueKind == JsonValueKind.Object) body = doc.RootElement.Clone();
                }
                catch (JsonException)
                {
                    body = null;
                }
            }
            string? error = null;
            if (body is { } b && b.TryGetProperty("error", out var e) && e.ValueKind == JsonValueKind.String && PlatformException.IsCode(e.GetString()))
            {
                error = e.GetString();
            }
            return new Answer(status, date, raw, body, error);
        }

        /// <summary>The body when the status is <paramref name="expected"/>; otherwise the failure.</summary>
        public JsonElement Ok(int expected)
        {
            if (Status != expected) throw Failure();
            if (Body is not { } b) throw PlatformException.Unexpected(Status);
            return b;
        }

        public PlatformException Failure() =>
            Status is >= 200 and < 300 ? PlatformException.Unexpected(Status) : new PlatformException(Status, Error ?? $"http-{Status}", transport: false);
    }
}

/// <summary>The production HTTP handler for <see cref="PlatformClient"/>, and the QA proxy override (Task 12).</summary>
public static partial class PlatformHttp
{
    /// <summary>QA only: an explicit proxy, <c>http://127.0.0.1:&lt;port&gt;</c> or <c>http://localhost:&lt;port&gt;</c>.</summary>
    public const string ProxyVariable = "COREVIDEO_PLATFORM_HTTP_PROXY";

    /// <summary>
    /// A handler with redirects and cookies off (a redirect would change the DPoP <c>htu</c>) and a 10 s connect timeout. When
    /// <paramref name="proxySetting"/> (the value of <see cref="ProxyVariable"/>) is a valid QA proxy it is used as an explicit
    /// <see cref="WebProxy"/>; any other non-empty value is refused: <paramref name="refusal"/> says why (show it loudly) and is
    /// written to the trace, and the handler uses the system proxy as if the variable were not set.
    /// </summary>
    public static SocketsHttpHandler CreateHandler(string? proxySetting, out string? refusal)
    {
        var handler = new SocketsHttpHandler
        {
            AllowAutoRedirect = false,
            UseCookies = false,
            ConnectTimeout = TimeSpan.FromSeconds(10),
            AutomaticDecompression = DecompressionMethods.None,
        };
        var proxy = QaProxy(proxySetting, out refusal);
        if (proxy is not null)
        {
            handler.Proxy = new WebProxy(proxy) { BypassProxyOnLocal = false };
            handler.UseProxy = true;
        }
        if (refusal is not null) Trace.TraceWarning(refusal);
        return handler;
    }

    /// <summary>The proxy address for a valid setting; null when unset (no refusal) or invalid (with <paramref name="refusal"/>).</summary>
    public static Uri? QaProxy(string? setting, out string? refusal)
    {
        refusal = null;
        if (setting is null || setting.Length == 0) return null;
        var m = ProxyPattern().Match(setting);
        if (m.Success && int.TryParse(m.Groups["port"].Value, out var port) && port is >= 1 and <= 65535)
        {
            return new Uri($"http://{m.Groups["host"].Value.ToLowerInvariant()}:{port}/");
        }
        refusal = $"{ProxyVariable} is set but is not http://127.0.0.1:<port> or http://localhost:<port>; it is ignored.";
        return null;
    }

    [GeneratedRegex("^http://(?<host>127\\.0\\.0\\.1|localhost):(?<port>[0-9]{1,5})/?$", RegexOptions.CultureInvariant | RegexOptions.IgnoreCase)]
    private static partial Regex ProxyPattern();
}
