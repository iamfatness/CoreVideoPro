using System.Diagnostics;
using System.Net;
using System.Text;
using CoreVideoPro.Licensing;
using Xunit;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>
/// Cloud detection (Task 4): three metadata probes in parallel, the first positive wins, a timeout is not cloud. Every probe goes to
/// a fake handler; no test reaches a real metadata endpoint.
/// </summary>
public sealed class CloudKindDetectorTests
{
    private const string AzureUrl = "http://169.254.169.254/metadata/instance/compute?api-version=2021-02-01";
    private const string AwsUrl = "http://169.254.169.254/latest/api/token";
    private const string GcpUrl = "http://metadata.google.internal/computeMetadata/v1/instance/id";

    [Fact]
    public async Task Detector_azure_aws_gcp_positive_and_all_timeouts_negative()
    {
        // Azure: GET with Metadata: true, a JSON body with vmId.
        var azure = new MetadataHandler((req, _) => req.RequestUri!.ToString() == AzureUrl && req.Method == HttpMethod.Get &&
                req.Headers.TryGetValues("Metadata", out var v) && v.Single() == "true"
            ? MetadataHandler.Answer(200, """{"vmId":"6c2a1f2e-0000-4000-8000-000000000001","location":"westeurope"}""")
            : null);
        Assert.Equal(new CloudDetection(true, "azure"), await Detect(azure));

        // AWS: PUT with the token TTL header, a non-empty body.
        var aws = new MetadataHandler((req, _) => req.RequestUri!.ToString() == AwsUrl && req.Method == HttpMethod.Put &&
                req.Headers.TryGetValues("X-aws-ec2-metadata-token-ttl-seconds", out var v) && v.Single() == "60"
            ? MetadataHandler.Answer(200, "AQAEAFakeImdsV2Token==")
            : null);
        Assert.Equal(new CloudDetection(true, "aws"), await Detect(aws));

        // GCP: GET with Metadata-Flavor: Google, answered with the same header.
        var gcp = new MetadataHandler((req, _) => req.RequestUri!.ToString() == GcpUrl && req.Method == HttpMethod.Get &&
                req.Headers.TryGetValues("Metadata-Flavor", out var v) && v.Single() == "Google"
            ? MetadataHandler.Answer(200, "4520031799277581759", flavor: "Google")
            : null);
        Assert.Equal(new CloudDetection(true, "gcp"), await Detect(gcp));

        // A venue PC: every probe black-holed (the handler ignores cancellation). Not cloud, within the timeout.
        var hang = new MetadataHandler((_, _) => null, hang: true);
        var sw = Stopwatch.StartNew();
        Assert.Equal(new CloudDetection(false, null), await Detect(hang, TimeSpan.FromMilliseconds(300)));
        Assert.InRange(sw.Elapsed, TimeSpan.Zero, TimeSpan.FromSeconds(3));
        Assert.Equal(3, hang.Requests);

        // Answers that are not the provider's: Azure 200 without vmId, AWS 200 empty, 404s; refused connections.
        var wrong = new MetadataHandler((req, _) => req.RequestUri!.ToString() switch
        {
            AzureUrl => MetadataHandler.Answer(200, """{"name":"router"}"""),
            AwsUrl => MetadataHandler.Answer(200, ""),
            _ => MetadataHandler.Answer(404, "not found"),
        });
        Assert.Equal(new CloudDetection(false, null), await Detect(wrong));
        var refused = new MetadataHandler((_, _) => throw new HttpRequestException("connection refused"));
        Assert.Equal(new CloudDetection(false, null), await Detect(refused));
    }

    [Fact]
    public async Task Detector_gcp_without_response_flavor_header_is_negative()
    {
        // A captive portal or proxy that answers 200 to anything, but without the Metadata-Flavor response header.
        var portal = new MetadataHandler((req, _) => req.RequestUri!.ToString() == GcpUrl ? MetadataHandler.Answer(200, "4520031799277581759") : null);
        Assert.Equal(new CloudDetection(false, null), await Detect(portal));

        var wrongFlavor = new MetadataHandler((req, _) => req.RequestUri!.ToString() == GcpUrl ? MetadataHandler.Answer(200, "1", flavor: "Other") : null);
        Assert.Equal(new CloudDetection(false, null), await Detect(wrongFlavor));
    }

    [Fact]
    public async Task Detector_first_positive_wins_without_waiting_for_hung_probes()
    {
        // AWS answers at once; Azure and GCP hang. The answer comes well before the timeout.
        var mixed = new MetadataHandler(
            (req, _) => req.RequestUri!.ToString() == AwsUrl ? MetadataHandler.Answer(200, "token") : null,
            hang: true);
        var sw = Stopwatch.StartNew();
        Assert.Equal(new CloudDetection(true, "aws"), await Detect(mixed, TimeSpan.FromSeconds(10)));
        Assert.InRange(sw.Elapsed, TimeSpan.Zero, TimeSpan.FromSeconds(5));
    }

    [Fact]
    public void Default_handler_uses_no_proxy()
    {
        using var handler = CloudKindDetector.CreateHandler();
        Assert.False(handler.UseProxy);
        Assert.Null(handler.Proxy);
        Assert.False(handler.AllowAutoRedirect);
        Assert.Equal(CloudKindDetector.DefaultTimeout, TimeSpan.FromMilliseconds(800));
    }

    private static async Task<CloudDetection> Detect(MetadataHandler handler, TimeSpan? timeout = null)
    {
        using (handler)
        {
            var detector = new CloudKindDetector(handler, timeout ?? TimeSpan.FromSeconds(5));
            return await detector.DetectAsync(CancellationToken.None);
        }
    }
}

/// <summary>A fake link-local metadata service. A null answer means "not this probe": 404, or a hang when <c>hang</c> is set.</summary>
internal sealed class MetadataHandler(Func<HttpRequestMessage, int, HttpResponseMessage?> answer, bool hang = false) : HttpMessageHandler
{
    private readonly TaskCompletionSource _never = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private int _requests;

    public int Requests => Volatile.Read(ref _requests);

    public static HttpResponseMessage Answer(int status, string body, string? flavor = null)
    {
        var r = new HttpResponseMessage((HttpStatusCode)status) { Content = new StringContent(body, Encoding.UTF8) };
        if (flavor is not null) r.Headers.TryAddWithoutValidation("Metadata-Flavor", flavor);
        return r;
    }

    protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
    {
        var n = Interlocked.Increment(ref _requests);
        var r = answer(request, n);
        if (r is not null) return r;
        if (hang) await _never.Task; // a black hole: ignores cancellation
        return Answer(404, "not found");
    }

    protected override void Dispose(bool disposing)
    {
        _never.TrySetResult();
        base.Dispose(disposing);
    }
}
