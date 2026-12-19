using System.Text;
using System.Text.Json;
using CoreVideoPro.Control.Http;

namespace CoreVideoPro.Control.Gateway;

/// <summary>Where the gateway gets numbered state from. In the shell this is
/// <see cref="SessionStateSource"/>: the shared <see cref="ControlSession"/>'s feed, so state
/// frames and invoke replies use the same <c>seq</c> as <c>/ws</c>.</summary>
public interface IGatewayStateSource
{
    /// <summary>A fresh full snapshot (sent on every connect and reconnect).</summary>
    ControlStateFrame Snapshot();

    /// <summary>Raised once per published frame, in seq order. Handlers must not block.</summary>
    event Action<ControlStateFrame>? Changed;
}

/// <summary>Polled by the gateway at the meter cadence (25 Hz) while the link is up. Must be a cheap read.</summary>
public interface IGatewayMeterSource
{
    /// <summary>False when the surface genuinely has no meters; the gateway then never polls.</summary>
    bool HasMeters { get; }

    /// <summary>The current contract §3 frame. Its <c>Seq</c> moves only when new measurements
    /// arrived, so the gateway sends a frame only when the seq changed. Null is a transient miss
    /// (the read failed this tick); the gateway keeps polling.</summary>
    ControlMeterFrame? ReadFrame();
}

/// <summary><see cref="ControlSession.Feed"/>: <see cref="ControlStateFeed.Published"/> for pushes and
/// <see cref="ControlStateFeed.Snapshot"/> on connect.</summary>
public sealed class SessionStateSource : IGatewayStateSource, IDisposable
{
    private readonly ControlSession _session;

    public SessionStateSource(ControlSession session)
    {
        _session = session ?? throw new ArgumentNullException(nameof(session));
        _session.Feed.Published += OnPublished;
    }

    public event Action<ControlStateFrame>? Changed;

    public ControlStateFrame Snapshot() => _session.Feed.Snapshot();

    private void OnPublished(ControlStateFrame frame) => Changed?.Invoke(frame);

    public void Dispose() => _session.Feed.Published -= OnPublished;
}

/// <summary><see cref="ControlSession.ReadMeterFrame"/>, the same numbered read <c>/ws/meters</c> uses.</summary>
public sealed class SessionMeterSource : IGatewayMeterSource
{
    private readonly ControlSession _session;

    public SessionMeterSource(ControlSession session) =>
        _session = session ?? throw new ArgumentNullException(nameof(session));

    public bool HasMeters => _session.Surface is IControlMeterSource;

    public ControlMeterFrame? ReadFrame() => _session.ReadMeterFrame();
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
/// <paramref name="Seq"/> is the <c>/ws</c> seq the router reported for the effect (null only if
/// the router reply had none, e.g. a refusal before parsing).</summary>
public sealed record GatewayInvokeReply(bool Ok, string? Error, string? DataJson, string? PreviewSceneId, long? Seq);

/// <summary>Runs a relayed invoke through <see cref="HttpControlRouter.HandleAsync"/> — the exact
/// code <c>POST /invoke</c> runs (parse, catalog bind, surface invoke) — in process, with no
/// loopback HTTP. <c>requestId</c> and <c>client</c> ride in the body, so the router applies the
/// session's lease and answers with the <c>seq</c> of the frame that shows the effect.</summary>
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
