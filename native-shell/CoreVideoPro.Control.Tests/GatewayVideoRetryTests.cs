using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.Control.Http;
using Xunit;
using FakeVideoOutput = CoreVideoPro.Control.Tests.GatewayRemoteVideoTests.FakeVideoOutput;

namespace CoreVideoPro.Control.Tests;

/// <summary>A failed remote-video start is retried while the gateway still wants video (2026-12-20; review of #1504). Before, a core
/// refusal or a parked failure (e.g. <c>no-multiview-picture</c> shortly after start) waited for the gateway's next enable, which only
/// came on a reconnect, so the operator had to press Connect. Who decides "can clear": the core for a parked failure (its status says
/// <c>retryable</c>), the output for a refusal (<c>core-unavailable</c>: the engine is not running), and a core that restarted under an
/// accepted request. A failure counts only once the core's status describes this request (revision, core instance). Backoff 2 s, 5 s,
/// 10 s, then every 30 s; any gateway frame, link end or close cancels it.</summary>
public sealed class GatewayVideoRetryTests
{
    private const string Key = "show-key-123";
    private static readonly Uri Gateway = new("wss://remote.corevideo.io/");

    private static string Enable(string token) =>
        $$"""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip","bearerToken":"{{token}}","fps":60,"videoKbps":6000}""";

    private const string Disable = """{"type":"video","enabled":false}""";

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement.Clone();

    /// <summary>The video link's own retry delay seam: every wait is recorded and held until the test releases it. The client's
    /// reconnect backoff is a different seam, so it can never be mistaken for a retry.</summary>
    private sealed class RetryClock
    {
        private readonly SemaphoreSlim _gate = new(0);
        public ConcurrentQueue<TimeSpan> Waits { get; } = new();

        public async Task Delay(TimeSpan wait, CancellationToken token)
        {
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
            (wait, token) => Task.Delay(TimeSpan.FromMilliseconds(20), token),  // reconnect backoff: never the retry clock
            () => 0.5,
            video,
            videoRetryDelay: clock.Delay);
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

    private static RemoteVideoStatus Parked(string reason, bool retryable) => RemoteVideoStatus.Failed(reason) with { Retryable = retryable };

    /// <summary>Every video-status state the gateway was sent, in order.</summary>
    private static List<string> SentStates(FakeGatewayConnection link)
    {
        var states = new List<string>();
        while (link.Sent.TryTake(out var frame))
        {
            var json = Json(frame);
            if (json.GetProperty("type").GetString() == "video-status") states.Add(json.GetProperty("state").GetString()!);
        }

        return states;
    }

    [Fact]
    public async Task AnEngineThatIsNotRunning_IsRetried_2_5_10_ThenEvery30s_StayingFailedWithNoFlicker()
    {
        var refusals = 0;
        var video = new FakeVideoOutput
        {
            Answer = r => r.Enabled && Interlocked.Increment(ref refusals) <= 5
                ? RemoteVideoApplyResult.Refused("core-unavailable", "The media engine is not running.")
                : RemoteVideoApplyResult.Ok()
        };
        var clock = new RetryClock();
        var (client, _, link, log) = Start(video, clock);
        await using (client)
        {
            while (link.Sent.TryTake(out _)) { }
            link.Deliver(Enable("tok-1"));
            for (var attempt = 1; attempt <= 5; attempt++)
            {
                WaitUntil(() => clock.Waits.Count == attempt);
                Assert.Equal("failed", client.VideoStatus.State);
                Assert.Equal("core-unavailable", client.VideoStatus.Reason);
                Assert.NotNull(client.VideoStatus.RetryInSeconds);
                clock.Release();
                WaitUntil(() => Enables(video) == attempt + 1);
            }

            WaitUntil(() => client.VideoStatus.State == "starting");
            Assert.Equal(new[] { 2, 5, 10, 30, 30 }, clock.Waits.Select(w => (int)w.TotalSeconds));
            Assert.All(video.Applied.Where(r => r.Enabled), r => Assert.Equal("tok-1", r.BearerToken));
            Thread.Sleep(200);
            Assert.Equal(5, clock.Waits.Count);

            // The gateway never saw failed -> off -> failed: failed (with the next retry) until it started.
            var states = SentStates(link).Distinct().ToList();
            Assert.DoesNotContain("off", states.SkipWhile(s => s != "failed").TakeWhile(s => s != "starting"));
        }

        // Logged once per state change, not per attempt.
        Assert.Single(log, line => line.Contains("retrying while the gateway wants video", StringComparison.Ordinal));
        Assert.DoesNotContain(log, line => line.Contains("tok-1", StringComparison.Ordinal));
    }

    [Fact]
    public async Task AParkedFailureTheCoreMarksRetryable_IsRetried_AndLiveResetsTheBackoff()
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 1);
            video.Report(Parked("no-multiview-picture", retryable: true));
            WaitUntil(() => clock.Waits.Count == 1);
            Assert.Equal("failed", client.VideoStatus.State);
            clock.Release();
            WaitUntil(() => Enables(video) == 2);
            Assert.All(video.Applied, r => Assert.True(r.Enabled));  // parked is not publishing: no disable needed
            Assert.Equal("tok-1", video.Applied.Last().BearerToken);

            video.Report(new RemoteVideoStatus("live", null, null));
            video.Report(Parked("no-free-encoder-session", retryable: true));
            WaitUntil(() => clock.Waits.Count == 2);
            Assert.Equal(new[] { 2, 2 }, clock.Waits.Select(w => (int)w.TotalSeconds));  // live reset the backoff
        }
    }

    [Fact]
    public async Task AFailureFromBeforeTheCoreProcessedThisRequest_IsNotTrusted()
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-0"));
            WaitUntil(() => Enables(video) == 1);
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 2);
            var applied = video.Revision;
            // The core's status from the previous request (older revision) arrives late: never a retry.
            video.Report(Parked("no-multiview-picture", retryable: true) with { Revision = applied - 1 });
            Thread.Sleep(300);
            Assert.Empty(clock.Waits);
            video.Report(Parked("no-multiview-picture", retryable: true) with { Revision = applied });
            WaitUntil(() => clock.Waits.Count == 1);
        }
    }

    [Theory]
    [InlineData("whip-http-401")]
    [InlineData("whip-no-location")]
    [InlineData("no-hardware-encoder")]
    [InlineData("webrtc-unavailable")]
    public async Task AParkedFailureTheCoreSaysCannotClear_IsNeverRetried(string reason)
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 1);
            video.Report(Parked(reason, retryable: false));
            Thread.Sleep(300);
            Assert.Empty(clock.Waits);
            Assert.Equal(1, Enables(video));
            Assert.Equal(reason, client.VideoStatus.Reason);
        }
    }

    [Theory]
    [InlineData("invalid-bearer-token")]
    [InlineData("superseded")]
    [InlineData("whip-http-503")]  // the core reconnects WHIP itself; a refusal with it is not the shell's to retry
    public async Task ARefusalThatCannotClear_IsNeverRetried(string reason)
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
        }
    }

    [Fact]
    public async Task AnArmedRetryRechecks_AndNeverRePostsAfterThePermanentFailureThatReplacedIt()
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 1);
            video.Report(Parked("no-multiview-picture", retryable: true));
            WaitUntil(() => clock.Waits.Count == 1);
            video.Report(Parked("whip-http-401", retryable: false));  // the token is refused while the retry waits
            WaitUntil(() => client.VideoStatus.Reason == "whip-http-401");
            clock.Release();
            Thread.Sleep(300);
            Assert.Equal(1, Enables(video));
        }
    }

    [Fact]
    public async Task AFailureReportedWhileTheWorkerIsBusy_IsJudgedWhenItFinishes()
    {
        FakeVideoOutput? self = null;
        var video = new FakeVideoOutput();
        self = video;
        // The core parks the request in failed before the apply call returns to the link (the worker is still running).
        video.AfterAccept = _ => self.Report(Parked("no-multiview-picture", retryable: true));
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
        }
    }

    [Fact]
    public async Task ACoreThatRestartsUnderTheRequest_IsRetriedOnceItIsBack()
    {
        var video = new FakeVideoOutput();
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => Enables(video) == 1);
            video.Report(new RemoteVideoStatus("live", null, null));
            WaitUntil(() => client.VideoStatus.State == "live");

            video.Restart(running: false);  // the media core crashed: a new instance, which knows nothing of the request
            WaitUntil(() => clock.Waits.Count == 1);
            Assert.Equal("failed", client.VideoStatus.State);
            Assert.Equal("core-restarted", client.VideoStatus.Reason);
            clock.Release();
            WaitUntil(() => video.Applied.Count >= 2);  // the engine is still down: refused core-unavailable, retried again
            WaitUntil(() => clock.Waits.Count == 2);
            video.Running = true;  // it is back
            clock.Release();
            WaitUntil(() => Enables(video) == 3 && video.Applied.Last().Enabled);  // first, refused while down, then started
            Assert.Equal("tok-1", video.Applied.Last().BearerToken);
        }
    }

    [Fact]
    public async Task AnUnexpectedErrorIsReportedOnceAndParked_NotLooped()
    {
        var video = new FakeVideoOutput { Throw = new FormatException("boom") };
        var clock = new RetryClock();
        var (client, _, link, log) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => client.VideoStatus.Reason == "core-error");
            Thread.Sleep(300);
            Assert.Empty(clock.Waits);
        }

        Assert.Single(log, line => line.Contains("UNEXPECTED", StringComparison.Ordinal));
    }

    [Fact]
    public async Task ADisable_CancelsAPendingRetry()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled ? RemoteVideoApplyResult.Refused("core-unavailable", null) : RemoteVideoApplyResult.Ok() };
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
        }
    }

    [Fact]
    public async Task ALinkDrop_CancelsAPendingRetry_AndTheReconnectEnableStartsAfresh()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled && r.BearerToken == "tok-1" ? RemoteVideoApplyResult.Refused("core-unavailable", null) : RemoteVideoApplyResult.Ok() };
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
            Assert.Equal(1, Enables(video));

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
            clock.Release();
            Thread.Sleep(300);
            Assert.Equal(new[] { "tok-1", "tok-2" }, video.Applied.Where(r => r.Enabled).Select(r => r.BearerToken));
            Assert.NotEqual("failed", client.VideoStatus.State);
        }
    }

    [Fact]
    public async Task Dispose_CancelsAPendingRetry()
    {
        var video = new FakeVideoOutput { Answer = r => r.Enabled ? RemoteVideoApplyResult.Refused("core-unavailable", null) : RemoteVideoApplyResult.Ok() };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        link.Deliver(Enable("tok-1"));
        WaitUntil(() => clock.Waits.Count == 1);
        await client.DisposeAsync();
        clock.Release();
        Thread.Sleep(300);
        Assert.Equal(1, Enables(video));
    }

    // ---- review round 2 of #1504 ----

    [Fact]
    public async Task EveryRetryStepRaisesTheStatusSoSettingsAndTheGatewayAgree()
    {
        var video = new FakeVideoOutput { Running = false };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        var seen = new ConcurrentQueue<int?>();
        client.VideoStatusChanged += (_, status) => seen.Enqueue(status.RetryInSeconds);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
            WaitUntil(() => seen.Contains(2));
            clock.Release();
            WaitUntil(() => clock.Waits.Count == 2);
            WaitUntil(() => seen.Contains(5));  // same state and reason, new retry time: still news
            Assert.Equal(5, client.VideoStatus.RetryInSeconds);
        }
    }

    [Fact]
    public async Task ARefusalIsLoggedOncePerReason_AndNoDisableFollowsWhenTheEngineIsNotRunning()
    {
        var video = new FakeVideoOutput { Running = false };
        var clock = new RetryClock();
        var (client, _, link, log) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            for (var attempt = 1; attempt <= 3; attempt++)
            {
                WaitUntil(() => clock.Waits.Count == attempt);
                if (attempt < 3) clock.Release();
            }

            Assert.All(video.Applied, r => Assert.True(r.Enabled));  // no follow-up disable: the core is known to be off
        }

        Assert.Single(log, line => line.Contains("refused video on", StringComparison.Ordinal));
    }

    [Fact]
    public async Task TheEngineComingBackFiresAnArmedRetryAtOnce()
    {
        var video = new FakeVideoOutput { Running = false };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
            video.RaiseCoreStarted();  // no release: the retry must not wait out its 2 s
            WaitUntil(() => client.VideoStatus.State == "starting");
            Assert.Equal(2, Enables(video));
        }
    }

    [Fact]
    public async Task OurOwnCloseCancellingACallIsQuiet()
    {
        var video = new FakeVideoOutput { Stuck = token => Task.Delay(Timeout.Infinite, token) };
        var clock = new RetryClock();
        var (client, _, link, log) = Start(video, clock);
        link.Deliver(Enable("tok-1"));
        Thread.Sleep(200);
        await client.DisposeAsync();
        Thread.Sleep(300);  // the cancelled call finishes after the close
        Assert.DoesNotContain(log, line => line.Contains("UNEXPECTED", StringComparison.Ordinal));
    }

    [Fact]
    public async Task AnIdenticalReSentEnableKeepsTheBackoff()
    {
        var video = new FakeVideoOutput { Running = false };
        var clock = new RetryClock();
        var (client, _, link, _) = Start(video, clock);
        await using (client)
        {
            link.Deliver(Enable("tok-1"));
            WaitUntil(() => clock.Waits.Count == 1);
            clock.Release();
            WaitUntil(() => clock.Waits.Count == 2);
            link.Deliver(Enable("tok-1"));  // the gateway re-sends the same request (a reconnect)
            WaitUntil(() => clock.Waits.Count == 3);
            Assert.Equal(new[] { 2, 5, 10 }, clock.Waits.Select(w => (int)w.TotalSeconds));
            link.Deliver(Enable("tok-2"));  // a changed request starts over
            WaitUntil(() => clock.Waits.Count == 4);
            Assert.Equal(2, (int)clock.Waits.Last().TotalSeconds);
        }
    }
}
