using System.Buffers;
using System.Net;
using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>What <see cref="CloudKindDetector"/> found. <see cref="Provider"/> is <c>azure</c>, <c>aws</c> or <c>gcp</c> when <see cref="Cloud"/>.</summary>
public sealed record CloudDetection(bool Cloud, string? Provider)
{
    public static readonly CloudDetection NotCloud = new(false, null);
}

/// <summary>
/// Is this PC a cloud VM? Runs at sign-in only (Task 4): device sign-in sends <c>kind_hint = Cloud ? "cloud" : "venue"</c>, and
/// enrolment sends <c>"cloud"</c> when detected and <c>null</c> otherwise (the server's default is cloud).
///
/// <para>Three link-local metadata probes run in parallel, through no proxy, and the first positive wins:</para>
/// <list type="bullet">
/// <item>Azure: <c>GET http://169.254.169.254/metadata/instance/compute?api-version=2021-02-01</c> with <c>Metadata: true</c>, a 200
/// JSON object with a non-empty <c>vmId</c>.</item>
/// <item>AWS: <c>PUT http://169.254.169.254/latest/api/token</c> with <c>X-aws-ec2-metadata-token-ttl-seconds: 60</c>, a 200 with a
/// non-empty body.</item>
/// <item>GCP: <c>GET http://metadata.google.internal/computeMetadata/v1/instance/id</c> with <c>Metadata-Flavor: Google</c>, a 200
/// whose response also carries <c>Metadata-Flavor: Google</c> (a captive portal answering 200 to anything is not GCP).</item>
/// </list>
/// The whole detection is bounded by one timeout (800 ms by default); a timeout, a refusal or any other answer counts as not cloud.
/// A probe whose handler ignores cancellation is abandoned, never awaited. Nothing here logs, and the IMDS token is never kept.
///
/// <para><b>Advisory, not a security control (fix round 1 ruling on review I3).</b> A cloud VM that blocks the metadata addresses
/// is detected as not cloud and signs in with <c>venue</c>; a LAN that answers for them can make a venue PC look like cloud. This is
/// accepted: the kind only decides how long a lease runs and how a seat is held, an admin can set the kind (R28) or release the seat
/// (R29), and a client cannot prove it is not on a cloud.</para>
/// </summary>
public sealed class CloudKindDetector(HttpMessageHandler handler, TimeSpan timeout)
{
    public static readonly TimeSpan DefaultTimeout = TimeSpan.FromMilliseconds(800);

    /// <summary>A real metadata answer is well under this.</summary>
    private const int MaxAnswerBytes = 16 * 1024;

    private static readonly Probe[] Probes =
    [
        new("azure", HttpMethod.Get, "http://169.254.169.254/metadata/instance/compute?api-version=2021-02-01", "Metadata", "true"),
        new("aws", HttpMethod.Put, "http://169.254.169.254/latest/api/token", "X-aws-ec2-metadata-token-ttl-seconds", "60"),
        new("gcp", HttpMethod.Get, "http://metadata.google.internal/computeMetadata/v1/instance/id", "Metadata-Flavor", "Google"),
    ];

    private readonly HttpMessageHandler _handler = handler ?? throw new ArgumentNullException(nameof(handler));
    private readonly TimeSpan _timeout = timeout > TimeSpan.Zero ? timeout : throw new ArgumentOutOfRangeException(nameof(timeout));

    /// <summary>The production handler: no proxy (a metadata request must never leave the host), no redirects, a short connect.</summary>
    public static SocketsHttpHandler CreateHandler() => new()
    {
        UseProxy = false,
        AllowAutoRedirect = false,
        ConnectTimeout = DefaultTimeout,
        UseCookies = false,
    };

    /// <summary>The first positive probe, or <see cref="CloudDetection.NotCloud"/>. Throws only when <paramref name="ct"/> is cancelled.</summary>
    public async Task<CloudDetection> DetectAsync(CancellationToken ct)
    {
        using var http = new HttpClient(_handler, disposeHandler: false) { Timeout = Timeout.InfiniteTimeSpan };
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        cts.CancelAfter(_timeout);
        var pending = Probes.Select(p => RunAsync(http, p, cts.Token)).ToList();
        while (pending.Count > 0)
        {
            var done = await Task.WhenAny(pending).ConfigureAwait(false);
            pending.Remove(done);
            if (await done.ConfigureAwait(false) is { } provider)
            {
                cts.Cancel(); // the others are abandoned
                return new CloudDetection(true, provider);
            }
        }
        ct.ThrowIfCancellationRequested();
        return CloudDetection.NotCloud;
    }

    /// <summary>The provider when the probe is positive, else null. Never throws; never outlives <paramref name="ct"/>.</summary>
    private static async Task<string?> RunAsync(HttpClient http, Probe probe, CancellationToken ct)
    {
        var core = ProbeAsync(http, probe, ct);
        try
        {
            return await core.WaitAsync(ct).ConfigureAwait(false) ? probe.Provider : null;
        }
        catch (Exception)
        {
            // A late fault of the abandoned probe is observed here, so it never surfaces as unobserved.
            _ = core.ContinueWith(static t => _ = t.Exception, CancellationToken.None, TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
            return null;
        }
    }

    private static async Task<bool> ProbeAsync(HttpClient http, Probe probe, CancellationToken ct)
    {
        using var request = new HttpRequestMessage(probe.Method, probe.Url);
        request.Headers.TryAddWithoutValidation(probe.Header, probe.Value);
        using var response = await http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
        if (response.StatusCode != HttpStatusCode.OK) return false;
        if (probe.Provider == "gcp" &&
            !(response.Headers.TryGetValues("Metadata-Flavor", out var flavor) && flavor.Count() == 1 && flavor.Single() == "Google"))
        {
            return false;
        }
        var body = await ReadCappedAsync(response.Content, ct).ConfigureAwait(false);
        if (body is null || body.Length == 0) return false;
        return probe.Provider switch
        {
            "azure" => HasVmId(body),
            _ => true,
        };
    }

    private static bool HasVmId(byte[] body)
    {
        try
        {
            using var doc = JsonDocument.Parse(body);
            return doc.RootElement.ValueKind == JsonValueKind.Object && doc.RootElement.TryGetProperty("vmId", out var id) &&
                id.ValueKind == JsonValueKind.String && !string.IsNullOrWhiteSpace(id.GetString());
        }
        catch (JsonException)
        {
            return false;
        }
    }

    private static async Task<byte[]?> ReadCappedAsync(HttpContent content, CancellationToken ct)
    {
        if (content.Headers.ContentLength > MaxAnswerBytes) return null;
        await using var stream = await content.ReadAsStreamAsync(ct).ConfigureAwait(false);
        var buffer = new ArrayBufferWriter<byte>();
        while (true)
        {
            var n = await stream.ReadAsync(buffer.GetMemory(4096), ct).ConfigureAwait(false);
            if (n == 0) break;
            buffer.Advance(n);
            if (buffer.WrittenCount > MaxAnswerBytes) return null;
        }
        return buffer.WrittenSpan.ToArray();
    }

    private sealed record Probe(string Provider, HttpMethod Method, string Url, string Header, string Value);
}
