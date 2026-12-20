using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.Control.Http;
using Xunit;
using FakeVideoOutput = CoreVideoPro.Control.Tests.GatewayRemoteVideoTests.FakeVideoOutput;

namespace CoreVideoPro.Control.Tests;

/// <summary>A failed remote-video start is retried while the gateway still wants video (2026-12-20). Before, a core refusal or a
/// parked failure (e.g. <c>no-multiview-picture</c> shortly after start) waited for the gateway's next enable, which only came on a
/// reconnect, so the operator had to press Connect. Retries back off 2 s, 5 s, 10 s, then every 30 s, only for failures that can
/// clear, and any gateway frame, link end or close cancels them.</summary>
public sealed class GatewayVideoRetryTests
{
    private const string Key = "show-key-123";
    private static readonly Uri Gateway = new("wss://remote.corevideo.io/");
    private static readonly TimeSpan[] RetryWaits = [TimeSpan.FromSeconds(2), TimeSpan.FromSeconds(5), TimeSpan.FromSeconds(10), TimeSpan.FromSeconds(30)];

    private static string Enable(string token) =>
        $$"""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip","bearerToken":"{{token}}","fps":60,"videoKbps":6000}""";

    private const string Disable = """{"type":"video","enabled":false}""";

    /// <summary>The client's delay with the video retry waits held on a gate the test releases, and recorded.</summary>
    private sealed class RetryClock
    {
        private readonly SemaphoreSlim _gate = new(0);
        public ConcurrentQueue<TimeSpan> Waits { get; } = new();

        public async Task Delay(TimeSpan wait, CancellationToken token)
        {
            if (Array.IndexOf(RetryWaits, wait) < 0)
            {
                await Task.Delay(TimeSpan.FromMilliseconds(20), token).ConfigureAwait(false);
                return;
            }

            Waits.Enqueue(wait);
            await _gate.WaitAsync(token).ConfigureAwait(false);
        }

        public void Release() => _gate.Release();
    }

    private static (GatewayClient Client, FakeGatewayConnectionFactory Factory, FakeGatewayConnection Link, ConcurrentQueue<string> Log) Start(
        FakeVideoOutput video, RetryClock clock)
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface);
        var log = new ConcurrentQueue<string>();
        var factory = new FakeGatewayConnectionFactory();
        var client = new GatewayClient(
            new GatewayClientOptions(Gateway, "demo", Key),
            new RouterGatewayInvoker(new HttpControlRouter(surface, null, session)),
            new SessionStateSource(session),
            null,
            log.Enqueue,
            factory,
            clock.Delay,
            () => 0.5,
            video);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        client.Start();
        WaitUntil(() => client.Status.State == GatewayLinkState.Connected);
        return (client, factory, link, log);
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

    private static int Enables(FakeVideoOutput video) => video.Applied.Count(r => r.Enabled);

    [Fact]
    public async Task ATransientRefusal_IsRetried_2_5_10_ThenEvery30s_UntilItStarts()
    {
        var refusals = 0;
        var video = new FakeVideoOutput
        {
            Answer = r => r.Enabled && Interlocked.Increment(ref refusals) <= 5
                ? RemoteVideoApplyResult.Refused("no-multiview-picture", "The multiview is not rendering")
                : RemoteVideoApplyResult.Ok()
        };
        var clock = new RetryClock();
        var (client, _, link, log) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            for (var attempt = 1; attempt <= 5; attempt++)
            {
                WaitUntil(() => clock.Waits.Count == attempt);
                Assert.Equal("failed", client.VideoStatus.State);
                Assert.Equal("no-multiview-picture", client.VideoStatus.Reason);
                clock.Release();
                WaitUntil(() => Enables(video) == attempt + 1);
            }

            WaitUntil(() => client.VideoStatus.State == "starting");
            Assert.Equal(new[] { 2, 5, 10, 30, 30 }, clock.Waits.Select(w => (int)w.TotalSeconds));
            // Every retry is the gateway's own request (same token), and each refusal was followed by an explicit off.
            Assert.All(video.Applied.Where(r => r.Enabled), r => Assert.Equal("tok-1", r.BearerToken));
            Assert.Equal(5, video.Applied.Count(r => !r.Enabled));
            Thread.Sleep(200);
            Assert.Equal(5, clock.Waits.Count);  // started: nothing more is scheduled
        }

        Assert.DoesNotContain(log, line => line.Contains("tok-1", StringComparison.Ordinal));
        Assert.Contains(log, line => line.Contains("retrying in 2 s", StringComparison.Ordinal));
    }

    [Fact]
    public async Task AParkedTransientFailure_IsRetried_AndLiveResetsTheBackoff()
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 1);
            video.Report(RemoteVideoStatus.Failed("no-multiview-picture"));  // parked shortly after start
            WaitUntil(() => clock.Waits.Count == 1);
            clock.Release();
            WaitUntil(() => Enables(video) == 2);
            Assert.All(video.Applied, r => Assert.True(r.Enabled));  // a parked failure is not publishing: no disable needed
            Assert.Equal("tok-1", video.Applied.Last().BearerToken);

            video.Report(new RemoteVideoStatus("live", null, null));
            video.Report(RemoteVideoStatus.Failed("encoder-start-timeout"));
            WaitUntil(() => clock.Waits.Count == 2);
            Assert.Equal(new[] { 2, 2 }, clock.Waits.Select(w => (int)w.TotalSeconds));  // live reset the backoff
        }
    }

    [Theory]
    [InlineData("no-multiview-picture")]
    [InlineData("no-free-encoder-session")]
    [InlineData("encoder-unhealthy")]
    [InlineData("encoder-start-timeout")]
    [InlineData("core-unavailable")]
    [InlineData("whip-unreachable")]
    [InlineData("whip-http-503")]
    [InlineData("whip-http-429")]
    [InlineData("whip-http-408")]
    [InlineData("ice-failed")]
    public async Task AFailureThatCanClear_IsRetried(string reason)
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 1);
            video.Report(RemoteVideoStatus.Failed(reason));
            WaitUntil(() => clock.Waits.Count == 1);
            clock.Release();
            WaitUntil(() => Enables(video) == 2);
        }
    }

    [Theory]
    [InlineData("whip-http-401")]
    [InlineData("whip-http-403")]
    [InlineData("invalid-bearer-token")]
    [InlineData("no-hardware-encoder")]
    [InlineData("webrtc-unavailable")]
    [InlineData("whip-no-location")]
    [InlineData("superseded")]
    public async Task AFailureThatCannotChange_IsNeverRetried(string reason)
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled ? RemoteVideoApplyResult.Refused(reason, null) : RemoteVideoApplyResult.Ok() };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => video.Applied.Count == 2);  // the refused enable, then the explicit off
            Thread.Sleep(300);
            Assert.Empty(clock.Waits);
            Assert.Equal(2, video.Applied.Count);
            Assert.Equal(reason, client.VideoStatus.Reason);

            // A parked one is not retried either.
            video.Answer = null;
            link.Deliver(Enable("tok-2"));
            WaitUntil(() => Enables(video) == 2);
            video.Report(RemoteVideoStatus.Failed(reason));
            Thread.Sleep(300);
            Assert.Empty(clock.Waits);
            Assert.Equal(2, Enables(video));
        }
    }

    [Fact]
    public async Task ADisable_CancelsAPendingRetry()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled ? RemoteVideoApplyResult.Refused("no-multiview-picture", null) : RemoteVideoApplyResult.Ok() };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
            link.Deliver(Disable);
            WaitUntil(() => client.VideoStatus.State == "off");
            clock.Release();
            Thread.Sleep(300);
            Assert.Equal(1, Enables(video));
            Assert.Single(clock.Waits);
        }
    }

    [Fact]
    public async Task ALinkDrop_CancelsAPendingRetry_AndTheReconnectEnableStartsAfresh()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled && r.BearerToken == "tok-1" ? RemoteVideoApplyResult.Refused("no-multiview-picture", null) : RemoteVideoApplyResult.Ok() };
        var clock = new RetryClock();
        var (client, factory, link, _) = Start(video, clock);
        var second = new FakeGatewayConnection();
        factory.Succeed(second);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
            link.CloseFromServer("going away", 1001);
            WaitUntil(() => client.Status.State == GatewayLinkState.Connected && factory.Dialled.Count == 2);
            clock.Release();
            Thread.Sleep(300);
            Assert.Equal(1, Enables(video));  // the dropped link's retry never fired

            second.Deliver(Enable("tok-2"));
            WaitUntil(() => Enables(video) == 2);
            Assert.Equal("tok-2", video.Applied.Last(r => r.Enabled).BearerToken);
        }
    }

    [Fact]
    public async Task ANewerEnable_ReplacesAPendingRetry()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled && r.BearerToken == "tok-1" ? RemoteVideoApplyResult.Refused("core-unavailable", null) : RemoteVideoApplyResult.Ok() };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
            link.Deliver(Enable("tok-2"));
            WaitUntil(() => Enables(video) == 2);
            clock.Release();  // the old generation's retry wakes up and finds itself replaced
            Thread.Sleep(300);
            Assert.Equal(new[] { "tok-1", "tok-2" }, video.Applied.Where(r => r.Enabled).Select(r => r.BearerToken));
            Assert.NotEqual("failed", client.VideoStatus.State);
        }
    }

    [Fact]
    public async Task Dispose_CancelsAPendingRetry()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled ? RemoteVideoApplyResult.Refused("no-multiview-picture", null) : RemoteVideoApplyResult.Ok() };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        link.Deliver(Enable("tok-1"));
        WaitUntil(() => clock.Waits.Count == 1);
        await client.DisposeAsync();
        clock.Release();
        Thread.Sleep(300);
        Assert.Equal(1, Enables(video));
    }
}
