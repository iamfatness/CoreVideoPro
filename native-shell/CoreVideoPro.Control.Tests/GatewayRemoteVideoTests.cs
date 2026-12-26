using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>CVP Remote video: the gateway's <c>{type:"video"}</c> frame is validated against the
/// dialled gateway and becomes <c>set-remote-video-output</c> on the core; the link ending (drop,
/// Disconnect, toggle off) turns it off; the publish token never reaches a log, status or frame.</summary>
public sealed class GatewayRemoteVideoTests
{
    private const string Key = "show-key-123";
    private const string Token = "pub-T0ken.abc/def+ghi=";
    private static readonly Uri Gateway = new("wss://remote.corevideo.io/");

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();

    private static string Enable(string url = "https://remote.corevideo.io/show/demo/whip", string extra = "") =>
        $$"""{"type":"video","enabled":true,"whipUrl":"{{url}}","bearerToken":"{{Token}}","fps":60,"videoKbps":6000,"tracks":["multiview","pgm-audio","monitor-audio"]{{extra}}}""";

    private static RemoteVideoRequest? Parse(string frame, out string reason) =>
        RemoteVideoRequest.Parse(Json(frame), Gateway, out reason, out _);

    // ---- frame validation ----

    [Fact]
    public void ValidEnable_ParsesEveryField_AndDisableNeedsNothingElse()
    {
        var request = Parse(Enable(), out _)!;
        Assert.True(request.Enabled);
        Assert.Equal("https://remote.corevideo.io/show/demo/whip", request.WhipUrl!.AbsoluteUri);
        Assert.Equal(Token, request.BearerToken);
        Assert.Equal(60, request.Fps);
        Assert.Equal(6000, request.VideoKbps);
        Assert.Equal(RemoteVideoRequest.AllTracks, request.Tracks);

        var off = Parse("""{"type":"video","enabled":false}""", out _)!;
        Assert.False(off.Enabled);
        Assert.Null(off.WhipUrl);
        Assert.Null(off.BearerToken);

        // Defaults: fps 60, 6000 kbps, all three tracks; 30 fps and a subset are fine.
        var minimal = Parse("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip"}""", out _)!;
        Assert.Equal((60, 6000, 3), (minimal.Fps, minimal.VideoKbps, minimal.Tracks.Count));
        Assert.Null(minimal.BearerToken);
        var subset = Parse("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip","fps":30,"tracks":["multiview","monitor-audio"]}""", out _)!;
        Assert.Equal(30, subset.Fps);
        Assert.Equal(new[] { "multiview", "monitor-audio" }, subset.Tracks);
    }

    [Theory]
    [InlineData("https://evil.example.com/show/demo/whip", "refused-host-mismatch")]
    [InlineData("https://remote.corevideo.io.evil.com/show/demo/whip", "refused-host-mismatch")]
    [InlineData("https://sub.remote.corevideo.io/show/demo/whip", "refused-host-mismatch")]
    [InlineData("https://remote.corevideo.io:8443/show/demo/whip", "refused-host-mismatch")]
    [InlineData("http://remote.corevideo.io/show/demo/whip", "refused-not-https")]
    [InlineData("wss://remote.corevideo.io/show/demo/whip", "refused-not-https")]
    [InlineData("https://user:pw@remote.corevideo.io/show/demo/whip", "refused-whip-url")]
    [InlineData("/show/demo/whip", "refused-whip-url")]
    public void WhipUrl_MustBeHttps_OnTheDialledGatewayHost(string url, string expected)
    {
        Assert.Null(Parse(Enable(url), out var reason));
        Assert.Equal(expected, reason);
    }

    [Fact]
    public void WhipUrl_MustStayUnderTheGatewayPathPrefix()
    {
        var prefixed = new Uri("wss://gw.example.test/cvp-remote/");
        Assert.NotNull(RemoteVideoRequest.Parse(Json(Enable("https://gw.example.test/cvp-remote/show/x/whip")), prefixed, out _, out _));
        Assert.Null(RemoteVideoRequest.Parse(Json(Enable("https://gw.example.test/other/show/x/whip")), prefixed, out var reason, out _));
        Assert.Equal("refused-host-mismatch", reason);
    }

    [Theory]
    [InlineData(""","fps":25""", "refused-fps")]
    [InlineData(""","fps":"60" """, "refused-fps")]
    [InlineData(""","fps":59.94""", "refused-fps")]
    [InlineData(""","videoKbps":299""", "refused-bitrate")]
    [InlineData(""","videoKbps":20001""", "refused-bitrate")]
    [InlineData(""","videoKbps":-5""", "refused-bitrate")]
    [InlineData(""","tracks":["multiview","program"]""", "refused-tracks")]
    [InlineData(""","tracks":[]""", "refused-tracks")]
    [InlineData(""","tracks":["multiview","multiview"]""", "refused-tracks")]
    [InlineData(""","tracks":"multiview" """, "refused-tracks")]
    public void BadFpsBitrateOrTracks_AreRefused(string fields, string expected)
    {
        var frame = $$"""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip"{{fields}}}""";
        Assert.Null(Parse(frame, out var reason));
        Assert.Equal(expected, reason);
    }

    [Theory]
    [InlineData("""{"type":"video"}""", "refused-enabled")]
    [InlineData("""{"type":"video","enabled":"yes"}""", "refused-enabled")]
    [InlineData("""{"type":"video","enabled":true}""", "refused-whip-url")]
    [InlineData("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/w","bearerToken":""}""", "refused-token")]
    [InlineData("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/w","bearerToken":"a b"}""", "refused-token")]
    [InlineData("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/w","bearerToken":42}""", "refused-token")]
    public void MissingOrMalformedFields_AreRefused(string frame, string expected)
    {
        Assert.Null(Parse(frame, out var reason));
        Assert.Equal(expected, reason);
    }

    [Fact]
    public void Request_ToString_NeverCarriesTheTokenOrTheQuery()
    {
        var request = Parse(Enable("https://remote.corevideo.io/show/demo/whip?sig=QUERYSECRET"), out _)!;
        var text = request.ToString();
        Assert.DoesNotContain(Token, text);
        Assert.DoesNotContain("QUERYSECRET", text);
        Assert.Contains("token set", text);
        Assert.Contains("https://remote.corevideo.io/show/demo/whip", text);
    }

    // ---- status mapping ----

    [Theory]
    [InlineData("off", null, "Video: off")]
    [InlineData("starting", null, "Video: starting")]
    [InlineData("connecting", null, "Video: starting")]
    [InlineData("live", null, "Video: sending to remote viewers")]
    [InlineData("failed", "no-free-encoder-session", "Video: failed — No free video encoder — close an ISO or stream output")]
    [InlineData("failed", "whip-http-401", "Video: failed — The remote video server refused the publish token")]
    [InlineData("failed", "whip-http-404", "Video: failed — The remote video server refused the video (HTTP 404)")]
    [InlineData("reconnecting", "whip-http-503", "Video: reconnecting — The remote video server had an error (HTTP 503)")]
    [InlineData("reconnecting", "ice-failed", "Video: reconnecting — No network path to the remote video server (UDP may be blocked)")]
    [InlineData("failed", "webrtc-unavailable", "Video: failed — This build of CoreVideo Pro cannot send remote video")]
    [InlineData("failed", "refused-host-mismatch", "Video: failed — The gateway asked to send video to another server; refused")]
    [InlineData("failed", "invalid-bitrate", "Video: failed — The media engine refused the video settings (invalid-bitrate)")]
    [InlineData("failed", "core-unavailable", "Video: failed — The media engine is not running")]
    [InlineData("failed", "something-new", "Video: failed — something-new")]
    [InlineData("off", "whip-superseded", "Video: off")]
    public void StatusLine_IsPlain(string state, string? reason, string expected)
    {
        Assert.Equal(expected, RemoteVideoStatusText.Line(new RemoteVideoStatus(state, reason, null)));
    }

    [Fact]
    public void VideoStatusFrame_HasTypeStateReasonAndMessage()
    {
        var frame = Json(System.Text.Encoding.UTF8.GetString(GatewayClient.SerializeVideoStatus(RemoteVideoStatus.Failed("no-free-encoder-session", "detail"))));
        Assert.Equal("video-status", frame.GetProperty("type").GetString());
        Assert.Equal("failed", frame.GetProperty("state").GetString());
        Assert.Equal("no-free-encoder-session", frame.GetProperty("reason").GetString());
        Assert.StartsWith("Video: failed", frame.GetProperty("message").GetString());

        var off = Json(System.Text.Encoding.UTF8.GetString(GatewayClient.SerializeVideoStatus(RemoteVideoStatus.Off)));
        Assert.Equal(JsonValueKind.Null, off.GetProperty("reason").ValueKind);
    }

    // ---- the client against a fake core ----

    internal sealed class FakeVideoOutput : IRemoteVideoOutput
    {
        private RemoteVideoStatus _status = RemoteVideoStatus.Off;
        private readonly ConcurrentDictionary<object, bool> _released = new(ReferenceEqualityComparer.Instance);
        private long _revision;
        private long _epoch;
        public ConcurrentQueue<RemoteVideoRequest> Applied { get; } = new();
        public ConcurrentQueue<object> Owners { get; } = new();
        public Func<RemoteVideoRequest, RemoteVideoApplyResult>? Answer { get; set; }
        /// <summary>When set, each call waits for it (a slow core).</summary>
        public Func<RemoteVideoRequest, Task>? Delay { get; set; }
        /// <summary>Runs after an accepted call, before it returns to the link (a status the core reports while the call is out).</summary>
        public Action<RemoteVideoRequest>? AfterAccept { get; set; }
        /// <summary>When set, every call throws it (an unexpected error).</summary>
        public Exception? Throw { get; set; }
        /// <summary>False: the media engine is not running (an enable is refused core-unavailable, like the real output).</summary>
        public volatile bool Running = true;

        /// <summary>The revision the core gave the last accepted request.</summary>
        public long Revision => Interlocked.Read(ref _revision);

        public RemoteVideoStatus Status => Volatile.Read(ref _status);

        public DateTimeOffset? StatusObservedAt { get; set; }

        public event Action<RemoteVideoStatus>? StatusChanged;

        public event Action? CoreStarted;

        /// <summary>The media engine is running again (the bridge's not-running to running transition).</summary>
        public void RaiseCoreStarted()
        {
            Running = true;
            CoreStarted?.Invoke();
        }

        /// <summary>When set, each call waits for it with the call's own token (a stuck core the caller may cancel).</summary>
        public Func<CancellationToken, Task>? Stuck { get; set; }

        public void Release(object owner) => _released[owner] = true;

        public bool IsReleased(object owner) => _released.ContainsKey(owner);

        public async Task<RemoteVideoApplyResult> ApplyAsync(RemoteVideoRequest request, object owner, CancellationToken cancellationToken)
        {
            if (Delay is { } delay) await delay(request).ConfigureAwait(false);
            if (Stuck is { } stuck) await stuck(cancellationToken).ConfigureAwait(false);
            if (Throw is { } error) throw error;
            if (_released.ContainsKey(owner)) return RemoteVideoApplyResult.Refused("superseded", null);
            var result = Reach(request);
            // #1631: recorded only once this call's own writes (its "starting" report, StatusObservedAt, AfterAccept) are done.
            // A test that waits for Applied and then reports a status, or changes StatusObservedAt, used to race them: the fake's
            // later "starting" report overwrote what the test had just set (a fresh healthy status where it set "engine stopped").
            Applied.Enqueue(request);
            Owners.Enqueue(owner);
            return result;
        }

        private RemoteVideoApplyResult Reach(RemoteVideoRequest request)
        {
            if (!Running)
                return request.Enabled ? RemoteVideoApplyResult.Refused("core-unavailable", "The media engine is not running.") : RemoteVideoApplyResult.Ok(RemoteVideoStatus.Off);
            var answer = Answer?.Invoke(request) ?? RemoteVideoApplyResult.Ok();
            if (!answer.Accepted) return answer;
            var revision = Interlocked.Increment(ref _revision);
            Report(request.Enabled ? new RemoteVideoStatus("starting", null, null) : RemoteVideoStatus.Off);
            AfterAccept?.Invoke(request);
            return answer with { Revision = revision, CoreEpoch = Interlocked.Read(ref _epoch) };
        }

        /// <summary>The core reports a status. Unless the test names them, it describes the newest request on this core instance.</summary>
        public void Report(RemoteVideoStatus status)
        {
            var stamped = status with
            {
                Revision = status.Revision != 0 ? status.Revision : Interlocked.Read(ref _revision),
                CoreEpoch = Interlocked.Read(ref _epoch),
            };
            Volatile.Write(ref _status, stamped);
            StatusObservedAt = DateTimeOffset.UtcNow;
            StatusChanged?.Invoke(stamped);
        }

        /// <summary>The media core stopped and a new instance started (or will, when <paramref name="running"/> is false).</summary>
        public void Restart(bool running)
        {
            Interlocked.Increment(ref _epoch);
            Interlocked.Exchange(ref _revision, 0);
            Running = running;
            Report(RemoteVideoStatus.Off);
        }
    }

    private static (GatewayClient Client, ConcurrentQueue<string> Log) Build(FakeGatewayConnectionFactory factory, IRemoteVideoOutput? video)
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface);
        var log = new ConcurrentQueue<string>();
        var client = new GatewayClient(
            new GatewayClientOptions(Gateway, "demo", Key),
            new RouterGatewayInvoker(new HttpControlRouter(surface, null, session)),
            new SessionStateSource(session),
            null,
            log.Enqueue,
            factory,
            (wait, token) => Task.Delay(TimeSpan.FromMilliseconds(20), token),
            () => 0.5,
            video);
        return (client, log);
    }

    /// <summary>Next video-status frame in <paramref name="state"/>; earlier ones (acks) are skipped.</summary>
    private static JsonElement NextVideoState(FakeGatewayConnection link, string state)
    {
        while (true)
        {
            var frame = NextOfType(link, "video-status");
            if (frame.GetProperty("state").GetString() == state) return frame;
        }
    }

    private static JsonElement NextOfType(FakeGatewayConnection link, string type)
    {
        while (true)
        {
            var frame = Json(link.Next());
            if (frame.GetProperty("type").GetString() == type) return frame;
        }
    }

    private static void WaitUntil(Func<bool> condition, int timeoutMs = 5000)
    {
        var sw = Stopwatch.StartNew();
        while (!condition())
        {
            if (sw.ElapsedMilliseconds > timeoutMs) throw new TimeoutException("Condition not met in time.");
            Thread.Sleep(10);
        }
    }

    [Fact]
    public async Task EnableThenDisable_SendsTheCoreRequest_AndReportsVideoStatus()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var (client, log) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            // Every (re)connect tells the gateway the current video state.
            Assert.Equal("off", NextOfType(link, "video-status").GetProperty("state").GetString());

            link.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 1);
            var on = video.Applied.Single();
            Assert.True(on.Enabled);
            Assert.Equal(Token, on.BearerToken);
            Assert.Equal((60, 6000), (on.Fps, on.VideoKbps));
            NextVideoState(link, "starting");
            Assert.True(client.VideoActive);

            video.Report(new RemoteVideoStatus("live", null, null));
            var live = NextVideoState(link, "live");
            Assert.Equal("live", live.GetProperty("state").GetString());
            Assert.Equal("Video: sending to remote viewers", live.GetProperty("message").GetString());

            link.Deliver("""{"type":"video","enabled":false}""");
            WaitUntil(() => video.Applied.Count == 2);
            Assert.False(video.Applied.Last().Enabled);
            NextVideoState(link, "off");
            WaitUntil(() => !client.VideoActive);

            // A repeated off with nothing running is not sent to the core again, but is still
            // answered with video-status off (review #9).
            while (link.Sent.TryTake(out _)) { }
            link.Deliver("""{"type":"video","enabled":false}""");
            Assert.Equal("off", NextOfType(link, "video-status").GetProperty("state").GetString());
            Assert.Equal(2, video.Applied.Count);
        }

        AssertTokenNowhere(log, link);
    }

    [Fact]
    public async Task HostMismatch_IsRefused_NeverReachesTheCore_AndTurnsRunningVideoOff()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var (client, log) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            NextOfType(link, "video-status");

            // Nothing running: refused, reported, and the core is not touched.
            link.Deliver(Enable("https://evil.example.com/whip"));
            var refused = NextOfType(link, "video-status");
            Assert.Equal("failed", refused.GetProperty("state").GetString());
            Assert.Equal("refused-host-mismatch", refused.GetProperty("reason").GetString());
            Assert.Empty(video.Applied);
            Assert.Equal("refused-host-mismatch", client.VideoStatus.Reason);

            // Running: a bad instruction turns it off rather than leaving the old one publishing.
            link.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 1);
            link.Deliver("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip","fps":24}""");
            WaitUntil(() => video.Applied.Count == 2);
            Assert.False(video.Applied.Last().Enabled);
            WaitUntil(() => client.VideoStatus.Reason == "refused-fps");
        }

        AssertTokenNowhere(log, link);
        Assert.Contains(log, line => line.Contains("refused-host-mismatch"));
    }

    [Fact]
    public async Task GatewayDisconnect_TurnsVideoOff_AndTheReEnableAfterReconnectTurnsItBackOn()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var (client, log) = Build(factory, video);
        var first = new FakeGatewayConnection();
        var second = new FakeGatewayConnection();
        factory.Succeed(first);
        factory.Succeed(second);
        await using (client)
        {
            client.Start();
            first.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 1);

            first.CloseFromServer("going away", 1001);
            WaitUntil(() => video.Applied.Count == 2);
            Assert.False(video.Applied.Last().Enabled);

            // After the reconnect the gateway re-sends video with a rotated token.
            WaitUntil(() => client.Status.State == GatewayLinkState.Connected);
            second.Deliver(Enable().Replace(Token, "rotated-token-2", StringComparison.Ordinal));
            WaitUntil(() => video.Applied.Count == 3);
            Assert.True(video.Applied.Last().Enabled);
            Assert.Equal("rotated-token-2", video.Applied.Last().BearerToken);
        }

        // Dispose (Remote toggle off / Disconnect / app exit) turned it off again.
        Assert.Equal(4, video.Applied.Count);
        Assert.False(video.Applied.Last().Enabled);
        Assert.DoesNotContain(log, line => line.Contains("rotated-token-2"));
        AssertTokenNowhere(log, first, second);
    }

    [Fact]
    public async Task EnableWhileAlreadyPublishing_RestartsWithTheNewToken_OrIsANoOpWhenIdentical()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var (client, log) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 1);
            video.Report(new RemoteVideoStatus("live", null, null));
            WaitUntil(() => client.VideoStatus.State == "live");

            // Identical re-send while healthy (gateway re-sends on reconnect): no restart, the
            // gateway just gets the current status back.
            while (link.Sent.TryTake(out _)) { }
            link.Deliver(Enable());
            Assert.Equal("live", NextOfType(link, "video-status").GetProperty("state").GetString());
            Assert.Single(video.Applied);

            // Token healed (WHIP 401 token-expired, or rotation): a fresh enable with a new token
            // goes straight to the core as an enable — no disable in between, never an error.
            var healed = Enable().Replace(Token, "fresh-token-2", StringComparison.Ordinal);
            link.Deliver(healed);
            WaitUntil(() => video.Applied.Count == 2);
            Assert.True(video.Applied.Last().Enabled);
            Assert.Equal("fresh-token-2", video.Applied.Last().BearerToken);
            Assert.NotEqual("failed", client.VideoStatus.State);

            // The same request after the core parked a failure is a real retry, not a no-op.
            video.Report(RemoteVideoStatus.Failed("whip-http-401"));
            WaitUntil(() => client.VideoStatus.State == "failed");
            link.Deliver(healed);
            WaitUntil(() => video.Applied.Count == 3);
            Assert.True(video.Applied.Last().Enabled);
        }

        Assert.DoesNotContain(log, line => line.Contains("fresh-token-2"));
        AssertTokenNowhere(log, link);
    }

    [Fact]
    public void GatewayShapedWhipUrl_WithoutQuery_IsAccepted_AndFingerprintNeverContainsTheToken()
    {
        var request = Parse(Enable("https://remote.corevideo.io/show/office-hours/whip"), out _)!;
        Assert.Equal("https://remote.corevideo.io/show/office-hours/whip", request.WhipUrl!.AbsoluteUri);
        Assert.Equal(string.Empty, request.WhipUrl.Query);
        Assert.DoesNotContain(Token, request.Fingerprint());
        Assert.Equal(request.Fingerprint(), Parse(Enable("https://remote.corevideo.io/show/office-hours/whip"), out _)!.Fingerprint());
        Assert.NotEqual(request.Fingerprint(), Parse(Enable("https://remote.corevideo.io/show/office-hours/whip").Replace(Token, "x", StringComparison.Ordinal), out _)!.Fingerprint());
    }

    [Fact]
    public async Task CoreSupersededAttempt_IsQuiet_NotFailed_AndNothingIsRetried()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var (client, log) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 1);
            // Gateway #1490: a stale overlapping POST got 409; the core ends that attempt quietly.
            video.Report(new RemoteVideoStatus("off", "whip-superseded", null));
            var status = NextVideoState(link, "off");
            while (status.GetProperty("reason").ValueKind == JsonValueKind.Null) status = NextVideoState(link, "off");
            Assert.Equal("whip-superseded", status.GetProperty("reason").GetString());
            Assert.Equal("Video: off", status.GetProperty("message").GetString());
            Thread.Sleep(300);
            Assert.Single(video.Applied);  // no retry, no disable storm
            Assert.NotEqual("failed", client.VideoStatus.State);

            // The gateway's next enable is not mistaken for "already running".
            link.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 2);
        }

        AssertTokenNowhere(log, link);
    }

    [Fact]
    public async Task Dispose_WithoutVideoEverOn_NeverTalksToTheCore()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var (client, _) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            WaitUntil(() => client.Status.State == GatewayLinkState.Connected);
        }

        Assert.Empty(video.Applied);
    }

    [Fact]
    public async Task APermanentCoreRefusal_IsReportedOnce_AndNotRetried()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput
        {
            Answer = r => r.Enabled ? RemoteVideoApplyResult.Refused("webrtc-unavailable", "This build cannot send remote video.") : RemoteVideoApplyResult.Ok()
        };
        var (client, log) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            NextOfType(link, "video-status");
            link.Deliver(Enable());
            var failed = NextVideoState(link, "failed");
            Assert.Equal("webrtc-unavailable", failed.GetProperty("reason").GetString());

            // The refused enable is followed by an explicit off (review #1), then nothing more: a failure that cannot
            // change is never retried (GatewayVideoRetryTests covers the transient ones); the gateway's next enable is the retry.
            WaitUntil(() => video.Applied.Count == 2);
            Assert.False(video.Applied.Last().Enabled);
            Thread.Sleep(300);
            Assert.Equal(2, video.Applied.Count);
            Assert.Equal("webrtc-unavailable", client.VideoStatus.Reason);

            // A core-side parked failure that cannot change is shown as-is, also without a retry.
            video.Answer = null;
            link.Deliver(Enable());
            WaitUntil(() => video.Applied.Count == 3);
            video.Report(RemoteVideoStatus.Failed("no-hardware-encoder"));
            WaitUntil(() => client.VideoStatus.Reason == "no-hardware-encoder");
            Thread.Sleep(200);
            Assert.Equal(3, video.Applied.Count);
        }

        AssertTokenNowhere(log, link);
    }

    [Fact]
    public async Task WithoutAMediaEngine_VideoIsReportedUnavailable()
    {
        var factory = new FakeGatewayConnectionFactory();
        var (client, log) = Build(factory, null);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Deliver(Enable());
            var status = NextOfType(link, "video-status");
            Assert.Equal("failed", status.GetProperty("state").GetString());
            Assert.Equal("unavailable", status.GetProperty("reason").GetString());
        }

        AssertTokenNowhere(log, link);
    }

    [Fact]
    public async Task Controller_ShowsVideoLine_AndTogglingRemoteOffTurnsVideoOff()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var log = new ConcurrentQueue<string>();
        var secrets = new DictionarySecretStore();
        secrets.Write("demo", Key);
        await using var controller = new RemoteGatewayController(secrets, log.Enqueue, _ => null);
        await controller.Restore(new GatewaySettings(true, "https://remote.corevideo.io", "demo"));
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await controller.StartAsync(options =>
        {
            var surface = new FakeControlSurface();
            var session = new ControlSession(surface);
            return new GatewayClient(options, new RouterGatewayInvoker(new HttpControlRouter(surface, null, session)),
                new SessionStateSource(session), null, log.Enqueue, factory,
                (wait, token) => Task.Delay(TimeSpan.FromMilliseconds(20), token), () => 0.5, video);
        });
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal("Video: off", controller.VideoStatusLine);
        Assert.Equal("Connected", controller.StatusLine);

        link.Deliver(Enable());
        WaitUntil(() => video.Applied.Count == 1);
        video.Report(new RemoteVideoStatus("live", null, null));
        WaitUntil(() => controller.VideoStatusLine == "Video: sending to remote viewers");
        Assert.Equal("Connected · video sending", controller.StatusLine);

        video.Report(RemoteVideoStatus.Failed("no-free-encoder-session"));
        WaitUntil(() => controller.VideoStatusLine == "Video: failed — No free video encoder — close an ISO or stream output");
        Assert.Equal("Connected · video failed", controller.StatusLine);

        // "Allow remote crew" off: the link closes and the core is told to stop.
        await controller.ApplySettingsAsync(new GatewaySettings(false, "https://remote.corevideo.io", "demo"));
        Assert.Equal(2, video.Applied.Count);
        Assert.False(video.Applied.Last().Enabled);
        Assert.Equal("Video: off", controller.VideoStatusLine);
        Assert.DoesNotContain(Token, controller.StatusLine + controller.VideoStatusLine);
        AssertTokenNowhere(log, link);
    }

    private sealed class DictionarySecretStore : IGatewaySecretStore
    {
        private readonly ConcurrentDictionary<string, string> _secrets = new(StringComparer.Ordinal);
        public string? Read(string showId) => _secrets.TryGetValue(showId, out var s) ? s : null;
        public void Write(string showId, string secret) => _secrets[showId] = secret;
        public void Delete(string showId) => _secrets.TryRemove(showId, out _);
    }

    private static void AssertTokenNowhere(IEnumerable<string> log, params FakeGatewayConnection[] links)
    {
        Assert.All(log, line => Assert.DoesNotContain(Token, line));
        foreach (var link in links) Assert.All(link.Sent, frame => Assert.DoesNotContain(Token, frame));
    }
}
