using System.Text.Json;

namespace CoreVideoPro.Control.Http;

public sealed record HttpControlResponse(int Status, string ContentType, string Body)
{
    public static HttpControlResponse Json(int status, string body) => new(status, "application/json; charset=utf-8", body);
}

/// <summary>Transport-independent HTTP request handler: turns a (method, path, body) into a
/// response, invoking the <see cref="IControlSurface"/> for POST /invoke. Unit-testable without a
/// real <see cref="System.Net.HttpListener"/>. The socket + WebSocket wrapper is
/// <see cref="HttpControlServer"/>.
///
/// Routes:
///   GET  /manifest        → the full action/feedback contract (ControlManifest JSON)
///   GET  /state           → the current ControlState (camelCase JSON)
///   GET  /snapshot        → the last media-core session snapshot, verbatim (see below)
///   POST /invoke          → { "action": "&lt;id&gt;", "args": [ ... ], "requestId"?: string, "client"?: {id, name, role} }
///                           → { "requestId", "ok": bool, "error"?: string, "data"?: any, "previewSceneId"?: string, "seq": number }
///                           (remote protocol v0: seq is the /ws frame at which the effect is visible; no client = the local operator)
///
/// <c>GET /snapshot</c> is read-only observability: it serves the snapshot the shell ALREADY
/// received on its existing cadence, so an external judge can watch the core the operator is
/// actually running instead of spawning its own. It never triggers a core round-trip. It is
/// answered only when the surface implements <see cref="INativeSnapshotObserver"/>, and it sits
/// behind exactly the same authorization as every other route (loopback by default; a LAN bind
/// refuses to start without a token — see <c>HttpControlServerOptions.Validate</c>).
/// </summary>
/// <summary>Where a request came from, as the TRANSPORT established it (never the request body).</summary>
public enum ControlOrigin
{
    /// <summary>Unknown, LAN, or relayed (the gateway): never the local operator.</summary>
    Remote,

    /// <summary>A loopback connection with no forwarding headers, or an in-process local caller: the CVP machine.</summary>
    Local
}

public sealed class HttpControlRouter
{
    internal static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        PropertyNameCaseInsensitive = true
    };

    private readonly IControlSurface _surface;
    private readonly ControlCatalog _catalog;
    private readonly ControlSession _session;

    public HttpControlRouter(IControlSurface surface, ControlCatalog? catalog = null, ControlSession? session = null)
    {
        _surface = surface;
        _catalog = catalog ?? ControlCatalog.StaticOnly;
        _session = session ?? ControlSession.For(surface);
    }

    /// <summary>The lease + numbered state feed this router invokes through.</summary>
    public ControlSession Session => _session;

    /// <summary>Handles a request from an unknown or remote origin (<see cref="ControlOrigin.Remote"/>). The gateway
    /// connector calls this in-process with the gateway's <c>client</c> in the body: a remote identity, never the local
    /// operator.</summary>
    public Task<HttpControlResponse> HandleAsync(string method, string path, string? body, CancellationToken cancellationToken = default) =>
        HandleAsync(method, path, body, ControlOrigin.Remote, cancellationToken);

    /// <summary>Handles a request whose origin the TRANSPORT established. Only <see cref="ControlOrigin.Local"/> (a
    /// loopback connection with no forwarding headers) lets a request without a client act as the local operator.</summary>
    public Task<HttpControlResponse> HandleAsync(string method, string path, string? body, ControlOrigin origin, CancellationToken cancellationToken = default) =>
        HandleAsync(method, path, body, origin, null, cancellationToken);

    /// <summary>As above, with the caller's network address (names an anonymous remote caller in state and logs).</summary>
    public async Task<HttpControlResponse> HandleAsync(string method, string path, string? body, ControlOrigin origin, string? remoteAddress, CancellationToken cancellationToken = default)
    {
        var route = NormalizePath(path);

        if (method == "GET" && route == "/manifest")
        {
            return HttpControlResponse.Json(200, ControlManifest.Build(catalog: _catalog).ToJson());
        }

        if (method == "GET" && route == "/state")
        {
            return HttpControlResponse.Json(200, JsonSerializer.Serialize(await _session.GetStateAsync(cancellationToken).ConfigureAwait(false), JsonOptions));
        }

        if (method == "GET" && route == "/health")
        {
            // Never reads the surface state, so it answers even while the state feed is stalled.
            var health = _session.Feed.Health;
            return HttpControlResponse.Json(200, JsonSerializer.Serialize(new { ok = !health.Stalled, lastSeq = _session.Feed.LastSeq, feed = health }, JsonOptions));
        }

        if (method == "GET" && route == "/snapshot")
        {
            return HttpControlResponse.Json(200, BuildSnapshotEnvelope(DateTimeOffset.UtcNow));
        }

        if (method == "POST" && route == "/invoke")
        {
            return await HandleInvokeAsync(body, origin, remoteAddress, cancellationToken).ConfigureAwait(false);
        }

        return HttpControlResponse.Json(404, "{\"ok\":false,\"error\":\"Not found\"}");
    }

    /// <summary>How old the shell's last snapshot may be before the response marks it stale. The
    /// shell syncs the core several times a second, so anything beyond this means the pipeline
    /// stopped feeding the shell — the consumer must not read it as current.</summary>
    public static readonly TimeSpan SnapshotStaleAfter = TimeSpan.FromMilliseconds(2000);

    /// <summary>Serves the shell's most recent core snapshot inside an envelope that always
    /// states availability and age. The snapshot itself is written through verbatim — no
    /// re-shaping, no field picking — so a consumer sees what the core said.</summary>
    private string BuildSnapshotEnvelope(DateTimeOffset servedUtc)
    {
        if (_surface is not INativeSnapshotObserver observer)
        {
            return SnapshotUnavailable(servedUtc, "not-observed",
                "This control surface does not observe a media core.");
        }

        NativeSnapshotObservation observation;
        try
        {
            observation = observer.GetNativeSnapshot();
        }
        catch (Exception error)
        {
            return SnapshotUnavailable(servedUtc, "observer-failed", error.Message);
        }

        if (string.IsNullOrWhiteSpace(observation.Json))
        {
            return SnapshotUnavailable(servedUtc, "no-snapshot",
                observation.UnavailableReason ?? "The shell has not received a core snapshot yet.");
        }

        JsonDocument document;
        try
        {
            document = JsonDocument.Parse(observation.Json!);
        }
        catch (JsonException error)
        {
            return SnapshotUnavailable(servedUtc, "unparseable", error.Message);
        }

        using (document)
        {
            var root = document.RootElement;
            var received = observation.ReceivedUtc;
            var ageMs = received is null ? (double?)null : (servedUtc - received.Value).TotalMilliseconds;

            using var stream = new MemoryStream();
            using (var writer = new Utf8JsonWriter(stream))
            {
                writer.WriteStartObject();
                writer.WriteBoolean("ok", true);
                writer.WriteBoolean("available", true);
                writer.WriteString("servedUtc", servedUtc);
                if (received is null)
                {
                    // A snapshot with no receipt time cannot be aged; say so rather than
                    // implying freshness by omission.
                    writer.WriteNull("receivedUtc");
                    writer.WriteNull("ageMs");
                    writer.WriteBoolean("stale", true);
                    writer.WriteString("staleReason", "The shell did not record when this snapshot arrived.");
                }
                else
                {
                    writer.WriteString("receivedUtc", received.Value);
                    writer.WriteNumber("ageMs", Math.Round(ageMs!.Value, 3));
                    writer.WriteBoolean("stale", ageMs.Value > SnapshotStaleAfter.TotalMilliseconds);
                }

                writer.WriteNumber("staleAfterMs", SnapshotStaleAfter.TotalMilliseconds);
                writer.WriteBoolean("redacted", true);
                writer.WriteStartArray("nodes");
                if (root.ValueKind == JsonValueKind.Object)
                {
                    foreach (var property in root.EnumerateObject())
                    {
                        writer.WriteStringValue(property.Name);
                    }
                }

                writer.WriteEndArray();
                writer.WritePropertyName("snapshot");
                root.WriteTo(writer);
                writer.WriteEndObject();
            }

            return System.Text.Encoding.UTF8.GetString(stream.ToArray());
        }
    }

    private static string SnapshotUnavailable(DateTimeOffset servedUtc, string reasonCode, string reason) =>
        JsonSerializer.Serialize(new
        {
            ok = true,
            available = false,
            servedUtc,
            receivedUtc = (DateTimeOffset?)null,
            ageMs = (double?)null,
            stale = true,
            staleAfterMs = SnapshotStaleAfter.TotalMilliseconds,
            reasonCode,
            reason,
            nodes = Array.Empty<string>(),
            snapshot = (object?)null
        }, JsonOptions);

    private async Task<HttpControlResponse> HandleInvokeAsync(string? body, ControlOrigin origin, string? remoteAddress, CancellationToken cancellationToken)
    {
        if (string.IsNullOrWhiteSpace(body))
        {
            return Fail(400, "Request body is required.");
        }

        if (!TryParseInvoke(body, out var request, out var parseError))
        {
            return request?.IsEnvelopeV0 == true ? Fail(400, parseError!, request.RequestId) : Fail(400, parseError!);
        }

        var (status, reply) = await InvokeAsync(request!, origin, remoteAddress, cancellationToken).ConfigureAwait(false);
        return HttpControlResponse.Json(status, reply);
    }

    /// <summary>One parsed <c>/invoke</c> envelope (remote protocol v0): <c>{action, args[], requestId?, client?: {id, name, role}}</c>.
    /// A missing client is the local operator.</summary>
    public sealed record InvokeRequest(string Action, IReadOnlyList<object?> Args, string? RequestId, ControlClient? Client)
    {
        /// <summary>The caller used the v0 envelope (a requestId or a client). Its reply carries requestId and seq; a
        /// legacy caller (Companion, scripts, the cross-platform fixtures) keeps the original {ok, error?, data?,
        /// previewSceneId?} reply byte for byte.</summary>
        public bool IsEnvelopeV0 => RequestId is not null || Client is not null;
    }

    /// <summary>Parses an invoke envelope. Shared with the gateway client, which receives the same JSON shape.</summary>
    public static bool TryParseInvoke(string body, out InvokeRequest? request, out string? error)
    {
        request = null;
        error = null;
        try
        {
            using var doc = JsonDocument.Parse(body);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object)
            {
                error = "The request must be a JSON object.";
                return false;
            }

            string? requestId = null;
            if (root.TryGetProperty("requestId", out var idEl) && idEl.ValueKind != JsonValueKind.Null)
            {
                if (idEl.ValueKind != JsonValueKind.String)
                {
                    error = "'requestId' must be a string.";
                    return false;
                }

                requestId = idEl.GetString();
            }

            var actionId = root.TryGetProperty("action", out var actionEl) && actionEl.ValueKind == JsonValueKind.String
                ? actionEl.GetString()
                : null;
            var args = new List<object?>();
            if (root.TryGetProperty("args", out var argsEl) && argsEl.ValueKind == JsonValueKind.Array)
            {
                foreach (var element in argsEl.EnumerateArray())
                {
                    args.Add(JsonElementToValue(element));
                }
            }

            ControlClient? client = null;
            if (root.TryGetProperty("client", out var clientEl) && clientEl.ValueKind != JsonValueKind.Null)
            {
                var id = clientEl.ValueKind == JsonValueKind.Object && clientEl.TryGetProperty("id", out var cid) && cid.ValueKind == JsonValueKind.String
                    ? cid.GetString() : null;
                if (string.IsNullOrWhiteSpace(id))
                {
                    request = new InvokeRequest(actionId ?? "", args, requestId, null);
                    error = "'client' must be an object with a non-empty string 'id'.";
                    return false;
                }

                if (ControlClient.IsReservedId(id))
                {
                    request = new InvokeRequest(actionId ?? "", args, requestId, null);
                    error = "client ids 'local' and 'anonymous' are reserved: the local operator is the CVP machine itself, never a request body.";
                    return false;
                }

                client = new ControlClient(id!, StringOr(clientEl, "name", id!), StringOr(clientEl, "role", ""));
            }

            if (string.IsNullOrWhiteSpace(actionId))
            {
                request = new InvokeRequest("", args, requestId, client);
                error = "Missing 'action'.";
                return false;
            }

            request = new InvokeRequest(actionId!, args, requestId, client);
            return true;
        }
        catch (JsonException ex)
        {
            error = $"Invalid JSON: {ex.Message}";
            return false;
        }
    }

    private static string StringOr(JsonElement element, string name, string fallback) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? fallback : fallback;

    /// <summary>Binds and runs one parsed request through the session. The reply body is
    /// <c>{requestId, ok, error?, data?, previewSceneId?, seq}</c>; the status is what a plain <c>/invoke</c> uses
    /// (400 bad args, 409 lease-held, 422 refused, 200 ok). The gateway client calls this directly.</summary>
    public Task<(int Status, string Body)> InvokeAsync(InvokeRequest request, CancellationToken cancellationToken = default) =>
        InvokeAsync(request, ControlOrigin.Remote, cancellationToken);

    /// <summary>The caller identity: the body's client (always remote); else the local operator for a
    /// <see cref="ControlOrigin.Local"/> transport; else an anonymous remote caller, which the lease covers.</summary>
    public static ControlClient? CallerOf(InvokeRequest request, ControlOrigin origin, string? remoteAddress = null) =>
        request.Client ?? (origin == ControlOrigin.Local ? null : ControlClient.Anonymous("http", remoteAddress));

    public Task<(int Status, string Body)> InvokeAsync(InvokeRequest request, ControlOrigin origin, CancellationToken cancellationToken = default) =>
        InvokeAsync(request, origin, null, cancellationToken);

    public async Task<(int Status, string Body)> InvokeAsync(InvokeRequest request, ControlOrigin origin, string? remoteAddress, CancellationToken cancellationToken = default)
    {
        if (!_catalog.TryBind(request.Action, request.Args, out var bound, out var bindError))
        {
            var refused = request.IsEnvelopeV0 ? Fail(400, bindError!, request.RequestId, _session.Feed.LastSeq) : Fail(400, bindError!);
            return (refused.Status, refused.Body);
        }

        var reply = await _session.InvokeAsync(request.Action, bound, CallerOf(request, origin, remoteAddress), request.RequestId, cancellationToken, _catalog, request.Args.Count).ConfigureAwait(false);
        var status = reply.Result.Ok ? 200 : reply.Result.Error is ControlLease.LeaseHeldError or ControlLease.LeaseNeedsIdentityError or ControlLease.NeedsSwitcherError ? 409
            : reply.Result.Error == ControlSession.LocalMonitorOnlyError ? 403
            : reply.Result.Error == ControlLease.TargetUnknownError ? 503 : 422;
        return (status, ReplyJson(reply, request.IsEnvelopeV0, _session.Feed.Health.Stalled));
    }

    /// <summary>The reply body for <paramref name="reply"/>. Read-action data is embedded as-is, not re-encoded.</summary>
    public static string ReplyJson(ControlInvokeReply reply, bool envelopeV0 = true, bool feedStalled = false)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            if (envelopeV0)
            {
                // Opaque (contract v0.1): echoed exactly as received, never parsed.
                if (reply.RequestId is null) writer.WriteNull("requestId");
                else writer.WriteString("requestId", reply.RequestId);
            }
            writer.WriteBoolean("ok", reply.Result.Ok);
            if (!reply.Result.Ok) writer.WriteString("error", reply.Result.Error ?? "Invocation failed.");
            if (reply.Result.Ok && reply.Result.PreviewSceneId is { Length: > 0 } preview) writer.WriteString("previewSceneId", preview);
            if (reply.Result.Ok && reply.Result.Data is { Length: > 0 } data)
            {
                writer.WritePropertyName("data");
                writer.WriteRawValue(data, skipInputValidation: false);
            }

            if (envelopeV0) writer.WriteNumber("seq", reply.Seq);
            // The state feed cannot read state right now: the frame this seq names will come late. Said, never hidden.
            if (envelopeV0 && feedStalled) writer.WriteBoolean("feedStalled", true);
            writer.WriteEndObject();
        }

        return System.Text.Encoding.UTF8.GetString(stream.ToArray());
    }

    private static object? JsonElementToValue(JsonElement element) => element.ValueKind switch
    {
        JsonValueKind.String => element.GetString(),
        JsonValueKind.True => true,
        JsonValueKind.False => false,
        JsonValueKind.Number => element.TryGetInt64(out var l) ? l : element.GetDouble(),
        JsonValueKind.Null => null,
        _ => element.GetRawText()
    };

    private static HttpControlResponse Fail(int status, string error) =>
        HttpControlResponse.Json(status, JsonSerializer.Serialize(new { ok = false, error }, JsonOptions));

    private static HttpControlResponse Fail(int status, string error, string? requestId, long? seq = null) =>
        HttpControlResponse.Json(status, seq is null
            ? JsonSerializer.Serialize(new { requestId, ok = false, error }, JsonOptions)
            : JsonSerializer.Serialize(new { requestId, ok = false, error, seq }, JsonOptions));

    private static string NormalizePath(string path)
    {
        var trimmed = (path ?? "/").Split('?')[0].TrimEnd('/');
        return trimmed.Length == 0 ? "/" : trimmed;
    }
}
