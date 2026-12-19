using System.Text;
using System.Text.Json;
using CoreVideoPro.Control.Http;

namespace CoreVideoPro.Control.Gateway;

/// <summary>One state push: the <c>/ws</c> sequence number and the state it carries. Serialized
/// on the gateway's sender thread, never on the thread that raised it.</summary>
public sealed record GatewayStateFrame(long Seq, ControlState State);

/// <summary>Where the gateway gets state from. <see cref="ControlSurfaceStateSource"/> is the
/// adapter used until the shell's <c>/ws</c> carries its own <c>seq</c> (contract v0 §2, Lane 1);
/// switching to that sequence is a change to the adapter only.</summary>
public interface IGatewayStateSource
{
    /// <summary>A fresh full snapshot (sent on every connect and reconnect).</summary>
    GatewayStateFrame Snapshot();

    /// <summary>Raised for every state push, possibly on the UI thread. Handlers must not block.</summary>
    event EventHandler<GatewayStateFrame>? Changed;
}

/// <summary>Meter frames, already in the contract §3 shape
/// <c>{type:"meters", seq, t, strips:[...], buses:[...]}</c>, forwarded verbatim.</summary>
public interface IGatewayMeterSource
{
    event EventHandler<string>? Meters;
}

/// <summary>Executes one relayed <c>invoke</c> through the shell's in-process control path.</summary>
public interface IGatewayInvoker
{
    Task<GatewayInvokeReply> InvokeAsync(GatewayInvokeRequest request, CancellationToken cancellationToken);
}

/// <summary>A relayed invoke. <paramref name="ArgsJson"/> and <paramref name="ClientJson"/> are raw
/// JSON copied from the gateway frame (<c>args</c> must be an array; <c>client</c> may be null).</summary>
public sealed record GatewayInvokeRequest(string? RequestId, string Action, string ArgsJson, string? ClientJson);

/// <summary>The shell's answer. <paramref name="DataJson"/> is raw JSON passed through verbatim.
/// <paramref name="Seq"/> is the <c>/ws</c> sequence at which the effect is visible, or null when
/// the control path does not report one yet (before Lane 1's request/seq change).</summary>
public sealed record GatewayInvokeReply(bool Ok, string? Error, string? DataJson, string? PreviewSceneId, long? Seq);

/// <summary>Adapts <see cref="IControlSurface.StateChanged"/>: every push gets the next number of a
/// gateway-local monotonic sequence. INTEGRATION (Lane 1): once <c>/ws</c> frames carry
/// <c>{type:"state", seq, state}</c>, take <c>seq</c> from that source instead of
/// <see cref="_seq"/> so invoke replies and state frames share one sequence.</summary>
public sealed class ControlSurfaceStateSource : IGatewayStateSource, IDisposable
{
    private readonly IControlSurface _surface;
    private long _seq;

    public ControlSurfaceStateSource(IControlSurface surface)
    {
        _surface = surface ?? throw new ArgumentNullException(nameof(surface));
        _surface.StateChanged += OnStateChanged;
    }

    public event EventHandler<GatewayStateFrame>? Changed;

    public GatewayStateFrame Snapshot() => new(Interlocked.Increment(ref _seq), _surface.GetState());

    private void OnStateChanged(object? sender, ControlState state) =>
        Changed?.Invoke(this, new GatewayStateFrame(Interlocked.Increment(ref _seq), state));

    public void Dispose() => _surface.StateChanged -= OnStateChanged;
}

/// <summary>Runs a relayed invoke through <see cref="HttpControlRouter.HandleAsync"/> — the exact
/// code <c>POST /invoke</c> runs (parse, catalog bind, surface invoke) — in process, with no
/// loopback HTTP. <c>requestId</c> and <c>client</c> ride in the body so the router sees them as
/// soon as it understands them (Lane 1); until then it ignores them.</summary>
public sealed class RouterGatewayInvoker : IGatewayInvoker
{
    private readonly HttpControlRouter _router;

    public RouterGatewayInvoker(HttpControlRouter router) =>
        _router = router ?? throw new ArgumentNullException(nameof(router));

    public async Task<GatewayInvokeReply> InvokeAsync(GatewayInvokeRequest request, CancellationToken cancellationToken)
    {
        var body = BuildBody(request);
        var response = await _router.HandleAsync("POST", "/invoke", body, cancellationToken).ConfigureAwait(false);
        return ParseReply(response.Body, response.Status);
    }

    public static string BuildBody(GatewayInvokeRequest request)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteString("action", request.Action);
            writer.WritePropertyName("args");
            writer.WriteRawValue(request.ArgsJson, skipInputValidation: false);
            if (request.RequestId is not null) writer.WriteString("requestId", request.RequestId);
            if (request.ClientJson is not null)
            {
                writer.WritePropertyName("client");
                writer.WriteRawValue(request.ClientJson, skipInputValidation: false);
            }

            writer.WriteEndObject();
        }

        return Encoding.UTF8.GetString(stream.ToArray());
    }

    public static GatewayInvokeReply ParseReply(string body, int status)
    {
        try
        {
            using var doc = JsonDocument.Parse(body);
            var root = doc.RootElement;
            var ok = root.TryGetProperty("ok", out var okEl) && okEl.ValueKind == JsonValueKind.True;
            string? error = root.TryGetProperty("error", out var errEl) && errEl.ValueKind == JsonValueKind.String ? errEl.GetString() : null;
            string? data = root.TryGetProperty("data", out var dataEl) && dataEl.ValueKind != JsonValueKind.Null ? dataEl.GetRawText() : null;
            string? preview = root.TryGetProperty("previewSceneId", out var pEl) && pEl.ValueKind == JsonValueKind.String ? pEl.GetString() : null;
            long? seq = root.TryGetProperty("seq", out var seqEl) && seqEl.ValueKind == JsonValueKind.Number && seqEl.TryGetInt64(out var s) ? s : null;
            if (!ok && string.IsNullOrEmpty(error)) error = $"Invocation failed (HTTP {status}).";
            return new GatewayInvokeReply(ok, error, data, preview, seq);
        }
        catch (JsonException)
        {
            return new GatewayInvokeReply(false, $"Unreadable control reply (HTTP {status}).", null, null, null);
        }
    }
}
