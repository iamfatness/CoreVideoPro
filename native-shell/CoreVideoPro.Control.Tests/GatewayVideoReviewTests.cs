using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.Control.Http;
using Xunit;
using FakeVideoOutput = CoreVideoPro.Control.Tests.GatewayRemoteVideoTests.FakeVideoOutput;

namespace CoreVideoPro.Control.Tests;

/// <summary>Review of #1487: one test per finding (numbers match the review).</summary>
public sealed class GatewayVideoReviewTests
{
    private const string Key = "show-key-123";
    private static readonly Uri Gateway = new("wss://remote.corevideo.io/");

    private static string Enable(string token, string url = "https://remote.corevideo.io/show/demo/whip") =>
        $$"""{"type":"video","enabled":true,"whipUrl":"{{url}}","bearerToken":"{{token}}","fps":60,"videoKbps":6000}""";

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();

    private static (GatewayClient Client, ConcurrentQueue<string> Log) Build(FakeGatewayConnectionFactory factory, IRemoteVideoOutput video, Uri? gateway = null)
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface);
        var log = new ConcurrentQueue<string>();
        var client = new GatewayClient(
            new GatewayClientOptions(gateway ?? Gateway, "demo", Key),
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

    private static void WaitUntil(Func<bool> condition, int timeoutMs = 5000)
    {
        var sw = Stopwatch.StartNew();
        while (!condition())
        {
            if (sw.ElapsedMilliseconds > timeoutMs) throw new TimeoutException("Condition not met in time.");
            Thread.Sleep(10);
        }
    }

    private static async Task<(GatewayClient Client, FakeGatewayConnection Link, ConcurrentQueue<string> Log)> Connected(FakeVideoOutput video)
    {
        var factory = new FakeGatewayConnectionFactory();
        var (client, log) = Build(factory, video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        client.Start();
        WaitUntil(() => client.Status.State == GatewayLinkState.Connected);
        await Task.Yield();
        return (client, link, log);
    }

    [Fact]
    public async Task R1_ACoreRefusedEnable_IsFollowedByAnExplicitDisable_SoTheOldSessionStops()
    {
        var video = new FakeVideoOutput { Answer = r => r.BearerToken == "bad" ? RemoteVideoApplyResult.Refused("invalid-bearer-token", null) : RemoteVideoApplyResult.Ok() };
        var (client, link, _) = await Connected(video);
        await using (client)
        {
            link.Deliver(Enable("good"));
            WaitUntil(() => video.Applied.Count == 1);
            link.Deliver(Enable("bad"));
            WaitUntil(() => video.Applied.Count == 3);
            var applied = video.Applied.ToArray();
            Assert.Equal(new bool[] { true, true, false }, applied.Select(r => r.Enabled));
            Assert.Equal("failed", client.VideoStatus.State);
            Assert.Equal("invalid-bearer-token", client.VideoStatus.Reason);
        }
    }

    [Fact]
    public async Task R2_AStaleFailure_NeverOverwritesANewerSuccess()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var video = new FakeVideoOutput
        {
            Delay = r =>
            {
                if (r.BearerToken != "first") return Task.CompletedTask;
                entered.TrySetResult();
                return gate.Task;
            },
            Answer = r => r.BearerToken == "first" ? RemoteVideoApplyResult.Refused("whip-http-500", null) : RemoteVideoApplyResult.Ok()
        };
        var (client, link, _) = await Connected(video);
        await using (client)
        {
            link.Deliver(Enable("first"));
            await entered.Task.WaitAsync(TimeSpan.FromSeconds(5));
            while (link.Sent.TryTake(out _)) { }
            link.Deliver(Enable("second"));   // newer request while the first is still with the core
            // Every video frame is answered: once the reply is out, "second" is the desired state.
            // (Releasing the gate earlier would race the frame and test something else.)
            while (Json(link.Next()).GetProperty("type").GetString() != "video-status") { }
            gate.SetResult();                  // the first now fails — stale
            WaitUntil(() => video.Applied.Count >= 2);
            Thread.Sleep(200);
            var applied = video.Applied.ToArray();
            Assert.Equal(new[] { "first", "second" }, applied.Select(r => r.BearerToken));
            Assert.True(applied.All(r => r.Enabled));  // no disable from the stale failure
            Assert.NotEqual("failed", client.VideoStatus.State);
        }
    }

    [Fact]
    public async Task R3_AWorkerThatOutlivesItsClient_CanNeverReachTheCoreAfterRelease()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var video = new FakeVideoOutput { Delay = r => r.Enabled ? Task.CompletedTask : gate.Task };
        var (client, link, _) = await Connected(video);
        link.Deliver(Enable("t1"));
        WaitUntil(() => video.Applied.Count == 1);
        var owner = video.Owners.Single();

        await client.DisposeAsync();  // the disable is stuck in the core for > 3 s
        Assert.True(video.IsReleased(owner));

        gate.SetResult();             // the stuck call finally gets its turn: refused, never applied
        Thread.Sleep(200);
        Assert.Single(video.Applied);
    }

    [Fact]
    public async Task R4_AFailedDisable_IsRetriedOnce_TowardTheLatestDesiredState()
    {
        var disables = 0;
        var video = new FakeVideoOutput
        {
            Answer = r => !r.Enabled && Interlocked.Increment(ref disables) == 1
                ? RemoteVideoApplyResult.Refused("core-unavailable", "pipe busy")
                : RemoteVideoApplyResult.Ok()
        };
        var (client, link, _) = await Connected(video);
        await using (client)
        {
            link.Deliver(Enable("t1"));
            WaitUntil(() => video.Applied.Count == 1);
            link.Deliver("""{"type":"video","enabled":false}""");
            WaitUntil(() => video.Applied.Count == 3);  // enable, failed disable, retried disable
            Assert.Equal(new bool[] { true, false, false }, video.Applied.Select(r => r.Enabled));
            WaitUntil(() => !client.VideoActive);
        }

        // A disable that keeps failing is tried twice, then left for the next link end (no loop).
        var stubborn = new FakeVideoOutput { Answer = r => r.Enabled ? RemoteVideoApplyResult.Ok() : RemoteVideoApplyResult.Refused("core-unavailable", null) };
        var (c2, l2, _) = await Connected(stubborn);
        l2.Deliver(Enable("t1"));
        WaitUntil(() => stubborn.Applied.Count == 1);
        l2.Deliver("""{"type":"video","enabled":false}""");
        WaitUntil(() => stubborn.Applied.Count == 3);
        Thread.Sleep(300);
        Assert.Equal(3, stubborn.Applied.Count);
        Assert.True(c2.VideoActive);  // still possibly on: dispose tries again
        await c2.DisposeAsync();
        var afterDispose = stubborn.Applied.Count;
        Assert.InRange(afterDispose, 4, 7);  // the link end and the dispose each try again, bounded
        Thread.Sleep(300);
        Assert.Equal(afterDispose, stubborn.Applied.Count);
    }

    [Fact]
    public async Task R5_StatusFramesNeverGoOutOfOrder_TheLastSentIsTheCurrentStatus()
    {
        var video = new FakeVideoOutput();
        var (client, link, _) = await Connected(video);
        await using (client)
        {
            link.Deliver(Enable("t1"));
            WaitUntil(() => video.Applied.Count == 1);
            var states = new[] { "live", "reconnecting", "connecting", "live", "failed" };
            Parallel.For(0, 400, i => video.Report(new RemoteVideoStatus(states[i % states.Length], i % 7 == 0 ? "ice-failed" : null, null)));
            video.Report(new RemoteVideoStatus("live", null, null));
            Thread.Sleep(300);
            string? last = null;
            while (link.Sent.TryTake(out var frame))
            {
                var json = Json(frame);
                if (json.GetProperty("type").GetString() == "video-status") last = json.GetProperty("state").GetString();
            }

            Assert.Equal("live", client.VideoStatus.State);
            Assert.Equal("live", last);
        }
    }

    [Fact]
    public async Task R6_AnIdenticalEnable_IsNotSkippedOnAStaleHealthyStatus()
    {
        var video = new FakeVideoOutput();
        var (client, link, _) = await Connected(video);
        await using (client)
        {
            link.Deliver(Enable("t1"));
            WaitUntil(() => video.Applied.Count == 1);
            video.Report(new RemoteVideoStatus("live", null, null));
            WaitUntil(() => client.VideoStatus.State == "live");

            video.StatusObservedAt = DateTimeOffset.UtcNow - TimeSpan.FromSeconds(30);  // no snapshot for 30 s
            link.Deliver(Enable("t1"));
            WaitUntil(() => video.Applied.Count == 2);  // not trusted: re-sent to the core

            video.StatusObservedAt = null;               // engine stopped
            link.Deliver(Enable("t1"));
            WaitUntil(() => video.Applied.Count == 3);
        }
    }

    [Theory]
    [InlineData(4096, true)]
    [InlineData(4097, false)]
    public void R7_TokenLength_MatchesTheCore(int length, bool ok)
    {
        var request = RemoteVideoRequest.Parse(Json(Enable(new string('a', length))), Gateway, out var reason, out _);
        Assert.Equal(ok, request is not null);
        if (!ok) Assert.Equal("refused-token", reason);
    }

    [Theory]
    [InlineData("tökén")]
    [InlineData("tab\tbed")]
    public void R7_TokenMustBePrintableAscii(string token)
    {
        var frame = JsonSerializer.Serialize(new { type = "video", enabled = true, whipUrl = "https://remote.corevideo.io/show/demo/whip", bearerToken = token });
        Assert.Null(RemoteVideoRequest.Parse(Json(frame), Gateway, out var reason, out _));
        Assert.Equal("refused-token", reason);
    }

    [Theory]
    [InlineData("https://remote.corevideo.io/show/demo/wh\"ip")]
    [InlineData("https://remote.corevideo.io/show/demo/<whip>")]
    [InlineData("https://remote.corevideo.io/show/demo/wh`ip")]
    [InlineData("https://remote.corevideo.io/show/démo/whip")]
    public void R7_WhipUrlCharacters_MatchTheCore(string url)
    {
        var frame = JsonSerializer.Serialize(new { type = "video", enabled = true, whipUrl = url });
        Assert.Null(RemoteVideoRequest.Parse(Json(frame), Gateway, out var reason, out _));
        Assert.Equal("refused-whip-url", reason);
    }

    [Fact]
    public void R7_WhipUrlLength_MatchesTheCore()
    {
        var prefix = "https://remote.corevideo.io/show/demo/";
        var ok = prefix + new string('a', RemoteVideoRequest.MaxWhipUrlLength - prefix.Length);
        var tooLong = ok + "a";
        Assert.NotNull(RemoteVideoRequest.Parse(Json(Enable("t", ok)), Gateway, out _, out _));
        Assert.Null(RemoteVideoRequest.Parse(Json(Enable("t", tooLong)), Gateway, out var reason, out _));
        Assert.Equal("refused-whip-url", reason);
    }

    [Fact]
    public void R7_LimitsAreTheCoresOwn_ReadFromWhipPolicyHeader()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir is not null && !File.Exists(Path.Combine(dir.FullName, "native", "src", "modules", "WhipPolicy.h"))) dir = dir.Parent;
        Assert.NotNull(dir);
        var header = File.ReadAllText(Path.Combine(dir!.FullName, "native", "src", "modules", "WhipPolicy.h"));
        Assert.Contains($"r.bearerToken.size() > {RemoteVideoRequest.MaxBearerTokenLength}", header);
        Assert.Contains($"r.whipUrl.size() > {RemoteVideoRequest.MaxWhipUrlLength}", header);
        Assert.Contains($"kRemoteVideoMinKbps = {RemoteVideoRequest.MinVideoKbps};", header);
        Assert.Contains($"kRemoteVideoMaxKbps = {RemoteVideoRequest.MaxVideoKbps};", header);
        Assert.Contains("c <= 0x20 || c >= 0x7F", header);
    }

    [Fact]
    public async Task R8_NoVideoWordOnADroppedLink_AndNoStaleFailureAfterReconnect()
    {
        var factory = new FakeGatewayConnectionFactory();
        var video = new FakeVideoOutput();
        var log = new ConcurrentQueue<string>();
        var secrets = new MemorySecrets();
        secrets.Write("demo", Key);
        await using var controller = new RemoteGatewayController(secrets, log.Enqueue, _ => null);
        await controller.Restore(new GatewaySettings(true, "https://remote.corevideo.io", "demo"));
        var first = new FakeGatewayConnection();
        factory.Succeed(first);
        await controller.StartAsync(options =>
        {
            var surface = new FakeControlSurface();
            var session = new ControlSession(surface);
            return new GatewayClient(options, new RouterGatewayInvoker(new HttpControlRouter(surface, null, session)),
                new SessionStateSource(session), null, log.Enqueue, factory,
                (wait, token) => Task.Delay(TimeSpan.FromMilliseconds(200), token), () => 0.5, video);
        });
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        first.Deliver(Enable("t", "https://evil.example.com/whip"));  // a local refusal
        WaitUntil(() => controller.StatusLine == "Connected · video failed");

        first.CloseFromServer("going away", 1001);
        WaitUntil(() => controller.Status?.State != GatewayLinkState.Connected);
        Assert.DoesNotContain("video", controller.StatusLine);

        var second = new FakeGatewayConnection();
        factory.Succeed(second);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        var announced = Json(second.Next());
        while (announced.GetProperty("type").GetString() != "video-status") announced = Json(second.Next());
        Assert.Equal("off", announced.GetProperty("state").GetString());
        Assert.Equal("Connected", controller.StatusLine);
    }

    [Theory]
    [InlineData("ws://localhost:8787/", "http://localhost:8787/show/demo/whip", null)]
    [InlineData("ws://127.0.0.1:8787/", "http://127.0.0.1:8787/show/demo/whip", null)]
    [InlineData("ws://[::1]:8787/", "http://[::1]:8787/show/demo/whip", null)]
    [InlineData("ws://localhost:8787/", "http://localhost:9999/show/demo/whip", "refused-host-mismatch")]
    [InlineData("ws://localhost:8787/", "http://127.0.0.1:8787/show/demo/whip", "refused-host-mismatch")]
    [InlineData("wss://localhost:8787/", "http://localhost:8787/show/demo/whip", "refused-not-https")]
    [InlineData("wss://remote.corevideo.io/", "http://remote.corevideo.io/show/demo/whip", "refused-not-https")]
    public void R10_HttpOnlyForALoopbackWsGateway_ToItsOwnHostAndPort(string gateway, string whip, string? expected)
    {
        var request = RemoteVideoRequest.Parse(Json(Enable("t", whip)), new Uri(gateway), out var reason, out _);
        if (expected is null) Assert.NotNull(request);
        else
        {
            Assert.Null(request);
            Assert.Equal(expected, reason);
        }
    }

    private sealed class MemorySecrets : IGatewaySecretStore
    {
        private readonly ConcurrentDictionary<string, string> _secrets = new(StringComparer.Ordinal);
        public string? Read(string showId) => _secrets.TryGetValue(showId, out var s) ? s : null;
        public void Write(string showId, string secret) => _secrets[showId] = secret;
        public void Delete(string showId) => _secrets.TryRemove(showId, out _);
    }
}
