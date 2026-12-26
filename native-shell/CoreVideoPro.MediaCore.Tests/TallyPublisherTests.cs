using System.Net;
using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class TallyPublisherTests
{
    private sealed class ManualClock : TimeProvider
    {
        private sealed class Timer(ManualClock owner, TimerCallback cb, object? state, long due, long seq) : ITimer
        {
            public long Due = due;
            public readonly long Seq = seq;
            public void Fire() => cb(state);
            public bool Change(TimeSpan dueTime, TimeSpan period) => true;
            public void Dispose() { lock (owner._lock) owner._timers.Remove(this); }
            public ValueTask DisposeAsync() { Dispose(); return ValueTask.CompletedTask; }
        }

        private readonly object _lock = new();
        private readonly List<Timer> _timers = [];
        private long _nowMs;
        private long _created;

        /// <summary>How many timers have been created; a request stamps this when it arrives (#1620).</summary>
        public long Created => Interlocked.Read(ref _created);

        /// <summary>The stamp of the latest request the fake Worker received. <see cref="NextDelayMsAsync"/> only counts
        /// timers created after it.</summary>
        public Func<long>? Since { get; set; }

        public override ITimer CreateTimer(TimerCallback callback, object? state, TimeSpan dueTime, TimeSpan period)
        {
            lock (_lock)
            {
                var t = new Timer(this, callback, state, _nowMs + (long)dueTime.TotalMilliseconds, Interlocked.Increment(ref _created));
                _timers.Add(t);
                return t;
            }
        }

        /// <summary>Waits until the publisher arms a timer after the latest request the fake Worker received, and returns how
        /// many ms from now it is due. #1620: a timer from before that request (the idle loop's heartbeat, which the loop
        /// cancels only once its continuation runs after a Publish) is never the answer, however late that continuation
        /// runs on a loaded pool. The wait is only a cap on a broken publisher, not a timing assertion.</summary>
        public async Task<int> NextDelayMsAsync()
        {
            var deadline = DateTime.UtcNow + TimeSpan.FromSeconds(30);
            while (DateTime.UtcNow < deadline)
            {
                var since = Since?.Invoke() ?? 0;
                lock (_lock)
                {
                    var armed = _timers.Where(t => t.Seq > since).ToList();
                    if (armed.Count > 0) return (int)(armed.Min(t => t.Due) - _nowMs);
                }
                await Task.Delay(10);
            }
            throw new TimeoutException("no timer was created after the latest request");
        }

        public void Advance(int ms)
        {
            List<Timer> due;
            lock (_lock)
            {
                _nowMs += ms;
                due = _timers.Where(t => t.Due <= _nowMs).ToList();
                foreach (var t in due) _timers.Remove(t);
            }
            foreach (var t in due) t.Fire();
        }
    }

    private sealed record Seen(Uri Uri, string? Auth, JsonElement Body);

    private sealed class FakeHandler : HttpMessageHandler
    {
        private readonly object _lock = new();
        public List<Seen> Requests { get; } = [];
        public Queue<Func<Task<HttpResponseMessage>>> Replies { get; } = new();
        /// <summary>When set and no queued reply is waiting, picks the status code from the request.</summary>
        public Func<Seen, int>? Dispatch { get; set; }
        /// <summary>Stamps each request with the clock's timer count when it arrives (#1620).</summary>
        public Func<long>? Stamp { get; set; }
        private long _lastStamp;
        public long LastStamp => Interlocked.Read(ref _lastStamp);

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken ct)
        {
            var text = await request.Content!.ReadAsStringAsync(ct);
            // Before the request is recorded: a test that has seen request n then only counts timers armed after it.
            if (Stamp is { } stamp) Interlocked.Exchange(ref _lastStamp, stamp());
            Func<Task<HttpResponseMessage>>? reply = null;
            lock (_lock)
            {
                Requests.Add(new Seen(request.RequestUri!, request.Headers.Authorization?.ToString(), JsonDocument.Parse(text).RootElement.Clone()));
                if (Replies.Count > 0) reply = Replies.Dequeue();
            }
            if (reply != null) return await reply();
            var code = Dispatch?.Invoke(Requests[^1]) ?? 200;
            return Json(code, code == 200 ? """{"viewers":0}""" : """{"error":"superseded"}""");
        }

        public static Task<HttpResponseMessage> Reply(int code, string body = "{}") => Task.FromResult(Json(code, body));
        private static HttpResponseMessage Json(int code, string body) =>
            new((HttpStatusCode)code) { Content = new StringContent(body, Encoding.UTF8, "application/json") };

        public void Enqueue(int code, string body = "{}") => Replies.Enqueue(() => Reply(code, body));

        public async Task<Seen> WaitForAsync(int count)
        {
            var deadline = DateTime.UtcNow + TimeSpan.FromSeconds(30);
            while (DateTime.UtcNow < deadline)
            {
                lock (_lock)
                    if (Requests.Count >= count) return Requests[count - 1];
                await Task.Delay(10);
            }
            throw new TimeoutException($"only {Requests.Count} requests, wanted {count}");
        }

        public async Task AssertNoMoreAsync(int count)
        {
            await Task.Delay(100);
            lock (_lock) Assert.Equal(count, Requests.Count);
        }
    }

    private static readonly int[] None = [];

    /// <summary>A manual clock wired to the fake Worker, so NextDelayMsAsync counts only timers armed after the latest request (#1620).</summary>
    private static ManualClock ClockFor(FakeHandler h)
    {
        var c = new ManualClock();
        h.Stamp = () => c.Created;
        c.Since = () => h.LastStamp;
        return c;
    }

    private static (TallyPublisher P, FakeHandler H, ManualClock C) Make()
    {
        var h = new FakeHandler();
        var c = ClockFor(h);
        var p = new TallyPublisher(h, c);
        p.Configure(new Uri("https://tally.test/"), "officehours", "secret-key");
        return (p, h, c);
    }

    [Fact]
    public async Task PostsFullStateWithBearerAndIncrementingSeq()
    {
        var (p, h, _) = Make();
        using var _p = p;
        p.Publish("live", [1685], [2201], [1685, 2201, 3310]);
        var a = await h.WaitForAsync(1);
        p.Publish("live", [2201], [], [1685, 2201]);
        var b = await h.WaitForAsync(2);

        Assert.Equal("https://tally.test/officehours/api/publish", a.Uri.ToString());
        Assert.Equal("Bearer secret-key", a.Auth);
        Assert.Equal(1, a.Body.GetProperty("v").GetInt32());
        Assert.Equal("live", a.Body.GetProperty("status").GetString());
        Assert.Equal([1685], a.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        Assert.Equal([2201], a.Body.GetProperty("preview").EnumerateArray().Select(x => x.GetInt32()));
        Assert.Equal([1685, 2201, 3310], a.Body.GetProperty("known").EnumerateArray().Select(x => x.GetInt32()));
        Assert.Equal(1, a.Body.GetProperty("seq").GetInt64());
        Assert.Equal(2, b.Body.GetProperty("seq").GetInt64());
        Assert.False(string.IsNullOrEmpty(a.Body.GetProperty("session").GetString()));
        Assert.Equal(a.Body.GetProperty("session").GetString(), b.Body.GetProperty("session").GetString());
    }

    [Fact]
    public async Task HeartbeatEveryTwoSeconds()
    {
        var (p, h, c) = Make();
        using var _p = p;
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        Assert.Equal(2000, await c.NextDelayMsAsync());
        c.Advance(2000);
        var hb = await h.WaitForAsync(2);
        Assert.Equal(2, hb.Body.GetProperty("seq").GetInt64());
        Assert.Equal([1], hb.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        Assert.Equal(2000, await c.NextDelayMsAsync());
        c.Advance(2000);
        var hb2 = await h.WaitForAsync(3);
        Assert.Equal(3, hb2.Body.GetProperty("seq").GetInt64());
    }

    [Fact]
    public async Task OnlyLatestStateIsSentAfterSlowRequest()
    {
        var h = new FakeHandler();
        var gate = new TaskCompletionSource<HttpResponseMessage>();
        h.Replies.Enqueue(() => gate.Task);
        var p = new TallyPublisher(h, new ManualClock());
        using var _p = p;
        p.Configure(new Uri("https://tally.test/"), "s", "k");
        p.Publish("live", [1], [], [1, 2, 3]);
        await h.WaitForAsync(1);
        p.Publish("live", [2], [], [1, 2, 3]);
        p.Publish("live", [3], [], [1, 2, 3]);
        gate.SetResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent("""{"viewers":1}""") });
        var next = await h.WaitForAsync(2);
        Assert.Equal([3], next.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        await h.AssertNoMoreAsync(2);
    }

    [Fact]
    public async Task Status401StopsUntilReconfigured()
    {
        var (p, h, c) = Make();
        using var _p = p;
        h.Enqueue(401);
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.KeyRejected);
        p.Publish("live", [2], [], [1]);
        c.Advance(10_000);
        await h.AssertNoMoreAsync(1);

        p.Configure(new Uri("https://tally.test/"), "officehours", "new-key");
        var again = await h.WaitForAsync(2);
        Assert.Equal("Bearer new-key", again.Auth);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    [Fact]
    public async Task Status409SetsTakenOverAndStops()
    {
        var (p, h, c) = Make();
        using var _p = p;
        h.Enqueue(409, """{"error":"superseded"}""");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.TakenOver);
        Assert.NotNull(p.Status.TakenOverAtUtc);
        p.Publish("live", [2], [], [1]);
        c.Advance(10_000);
        await h.AssertNoMoreAsync(1);
    }

    [Fact]
    public async Task Status5xxRetriesWithBackoff250_500_1000_2000_2000()
    {
        var (p, h, c) = Make();
        using var _p = p;
        for (var i = 0; i < 6; i++) h.Enqueue(503);
        p.Publish("live", [1], [], [1]);
        var delays = new List<int>();
        for (var attempt = 2; attempt <= 6; attempt++)
        {
            await h.WaitForAsync(attempt - 1); // the backoff is armed after this request's 503, never before it
            delays.Add(await c.NextDelayMsAsync());
            c.Advance(delays[^1]);
            await h.WaitForAsync(attempt);
        }
        Assert.Equal([250, 500, 1000, 2000, 2000], delays);
        await WaitKindAsync(p, TallyPublisherKind.Unreachable);
        // after the last failure it falls back to the 2 s heartbeat and recovers when the Worker does
        Assert.Equal(2000, await c.NextDelayMsAsync());
        c.Advance(2000);
        await h.WaitForAsync(7);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    [Fact]
    public async Task Status400DoesNotRetrySameBody()
    {
        var (p, h, c) = Make();
        using var _p = p;
        var logged = new List<string>();
        p.Log = logged.Add;
        h.Enqueue(400, """{"error":"bad"}""");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Misconfigured);
        c.Advance(10_000);
        await h.AssertNoMoreAsync(1);
        Assert.Single(logged);
        Assert.DoesNotContain("secret-key", logged[0]);

        p.Publish("live", [2], [], [1]); // a different body is tried
        await h.WaitForAsync(2);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    [Fact]
    public async Task RestartAfterTakeoverUsesNewSessionAndIsAccepted()
    {
        var (p, h, _) = Make();
        using var _p = p;
        h.Enqueue(409, """{"error":"superseded"}""");
        p.Publish("live", [1], [], [1]);
        var first = await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.TakenOver);
        var oldSession = first.Body.GetProperty("session").GetString();
        h.Dispatch = seen => seen.Body.GetProperty("session").GetString() == oldSession ? 409 : 200;

        p.Configure(new Uri("https://tally.test/"), "officehours", "secret-key");
        var again = await h.WaitForAsync(2);
        Assert.NotEqual(oldSession, again.Body.GetProperty("session").GetString());
        Assert.Equal(1, again.Body.GetProperty("seq").GetInt64());
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    [Fact]
    public async Task ReconfigureWithSameSettingsKeepsSessionAndSeq()
    {
        var (p, h, _) = Make();
        using var _p = p;
        p.Publish("live", [1], [], [1]);
        var a = await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
        p.Configure(new Uri("https://tally.test/"), "officehours", "secret-key");
        var b = await h.WaitForAsync(2);
        Assert.Equal(a.Body.GetProperty("session").GetString(), b.Body.GetProperty("session").GetString());
        Assert.Equal(2, b.Body.GetProperty("seq").GetInt64());

        p.Configure(new Uri("https://tally.test/"), "officehours", "other-key");
        var c = await h.WaitForAsync(3);
        Assert.NotEqual(a.Body.GetProperty("session").GetString(), c.Body.GetProperty("session").GetString());
    }

    [Fact]
    public async Task ReplyBodyThatNeverCompletesTimesOutAndRetries()
    {
        var h = new FakeHandler();
        h.Replies.Enqueue(() => Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new StreamContent(new StallStream()) }));
        var c = ClockFor(h);
        using var p = new TallyPublisher(h, c) { RequestTimeout = TimeSpan.FromMilliseconds(200) };
        p.Configure(new Uri("https://tally.test/"), "s", "k");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Unreachable);
        Assert.Equal(250, await c.NextDelayMsAsync());
        c.Advance(250);
        await h.WaitForAsync(2);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    private sealed class StallStream : Stream
    {
        public override bool CanRead => true;
        public override bool CanSeek => false;
        public override bool CanWrite => false;
        public override long Length => throw new NotSupportedException();
        public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }
        public override void Flush() { }
        public override int Read(byte[] buffer, int offset, int count) => throw new NotSupportedException();
        public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override void Write(byte[] buffer, int offset, int count) => throw new NotSupportedException();
        public override async ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken ct = default)
        {
            await Task.Delay(Timeout.Infinite, ct);
            return 0;
        }
    }

    [Fact]
    public async Task ResetWhileReadingReplyBodyIsRetriedNotFatal()
    {
        var h = new FakeHandler();
        h.Replies.Enqueue(() => Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new StreamContent(new ThrowingStream()) }));
        var c = ClockFor(h);
        using var p = new TallyPublisher(h, c);
        p.Configure(new Uri("https://tally.test/"), "s", "k");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        Assert.Equal(250, await c.NextDelayMsAsync());
        c.Advance(250);
        await h.WaitForAsync(2);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    private sealed class ThrowingStream : Stream
    {
        public override bool CanRead => true;
        public override bool CanSeek => false;
        public override bool CanWrite => false;
        public override long Length => throw new NotSupportedException();
        public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }
        public override void Flush() { }
        public override int Read(byte[] buffer, int offset, int count) => throw new IOException("reset");
        public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override void Write(byte[] buffer, int offset, int count) => throw new NotSupportedException();
        public override ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken ct = default) => throw new IOException("reset");
    }

    [Fact]
    public async Task HeartbeatSendThatFailsRetriesWithNewStatePublishedMeanwhile()
    {
        var (p, h, c) = Make();
        using var _p = p;
        p.Publish("live", [1], [], [1, 2]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
        Assert.Equal(2000, await c.NextDelayMsAsync());
        h.Enqueue(503);
        c.Advance(2000);
        await h.WaitForAsync(2); // the heartbeat, answered 503; the loop is now in backoff with its read pending
        Assert.Equal(250, await c.NextDelayMsAsync());
        p.Publish("live", [2], [], [1, 2]);
        c.Advance(250);
        var retry = await h.WaitForAsync(3);
        Assert.Equal([2], retry.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        await WaitKindAsync(p, TallyPublisherKind.Sending);
        // and the next heartbeat repeats the newer state, not the old one
        Assert.Equal(2000, await c.NextDelayMsAsync());
        c.Advance(2000);
        var hb = await h.WaitForAsync(4);
        Assert.Equal([2], hb.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
    }

    [Fact]
    public async Task TwoPublishesDuringOneBackoffNeverSendAnOlderStateAfterANewerOne()
    {
        var (p, h, c) = Make();
        using var _p = p;
        h.Enqueue(503);
        p.Publish("live", [1], [], [1, 2, 3]);
        await h.WaitForAsync(1);
        Assert.Equal(250, await c.NextDelayMsAsync());
        p.Publish("live", [2], [], [1, 2, 3]);
        p.Publish("live", [3], [], [1, 2, 3]);
        c.Advance(250);
        var retry = await h.WaitForAsync(2);
        Assert.Equal([3], retry.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        await WaitKindAsync(p, TallyPublisherKind.Sending);
        await h.AssertNoMoreAsync(2); // no stale [2] afterwards
        Assert.Equal(2000, await c.NextDelayMsAsync());
        c.Advance(2000);
        var hb = await h.WaitForAsync(3);
        Assert.Equal([3], hb.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        foreach (var r in h.Requests.Skip(1))
            Assert.True(r.Body.GetProperty("program")[0].GetInt32() >= 3);
    }

    [Fact]
    public async Task ThrowingLoggerDoesNotKillTheLoop()
    {
        var (p, h, c) = Make();
        using var _p = p;
        p.Log = _ => throw new InvalidOperationException("logger");
        h.Enqueue(400);
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Misconfigured);
        p.Publish("live", [2], [], [1]);
        await h.WaitForAsync(2);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    [Fact]
    public async Task StopAfterConfigureLeavesNoLoopAndConfigureAfterDisposeThrows()
    {
        var (p, h, c) = Make();
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await p.StopAsync(sendOff: false);
        c.Advance(10_000);
        await h.AssertNoMoreAsync(1);
        p.Dispose();
        Assert.Throws<ObjectDisposedException>(() => p.Configure(new Uri("https://tally.test/"), "s", "k"));
    }

    [Fact]
    public async Task ThrowingStatusSubscriberDoesNotKillTheLoop()
    {
        var (p, h, c) = Make();
        using var _p = p;
        p.StatusChanged += () => throw new InvalidOperationException("boom");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
        Assert.Equal(2000, await c.NextDelayMsAsync());
        c.Advance(2000);
        await h.WaitForAsync(2);
    }

    [Fact]
    public async Task WorkerNotConfiguredIsMisconfiguredNotUnreachable()
    {
        var (p, h, c) = Make();
        using var _p = p;
        h.Enqueue(500, "{\"error\":\"not configured\"}");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Misconfigured);
        Assert.Equal(TallyPublisher.NotConfiguredDetail, p.Status.Detail);
        await h.AssertNoMoreAsync(1); // not retried in a backoff burst
    }

    [Theory]
    [InlineData("ftp://tally.test/")]
    [InlineData("http://tally.test/")]
    [InlineData("file:///c:/x/")]
    public void NonHttpsRemoteBaseIsMisconfiguredAndSendsNothing(string url)
    {
        var h = new FakeHandler();
        using var p = new TallyPublisher(h, new ManualClock());
        p.Configure(new Uri(url), "s", "k");
        p.Publish("live", [1], [], [1]);
        Assert.Equal(TallyPublisherKind.Misconfigured, p.Status.Kind);
        Assert.Empty(h.Requests);
    }

    [Fact]
    public async Task HttpToLoopbackIsAllowed()
    {
        var h = new FakeHandler();
        using var p = new TallyPublisher(h, new ManualClock());
        p.Configure(new Uri("http://localhost:8787/"), "s", "k");
        p.Publish("live", [1], [], [1]);
        var seen = await h.WaitForAsync(1);
        Assert.Equal("http://localhost:8787/s/api/publish", seen.Uri.ToString());
    }

    [Fact]
    public async Task RetryPrefersNewerStateOverTheOldBody()
    {
        var (p, h, c) = Make();
        using var _p = p;
        h.Enqueue(503);
        p.Publish("live", [1], [], [1, 2]);
        await h.WaitForAsync(1);
        Assert.Equal(250, await c.NextDelayMsAsync());
        p.Publish("live", [2], [], [1, 2]);
        c.Advance(250);
        var retry = await h.WaitForAsync(2);
        Assert.Equal([2], retry.Body.GetProperty("program").EnumerateArray().Select(x => x.GetInt32()));
        Assert.Equal(2, retry.Body.GetProperty("seq").GetInt64());
        await WaitKindAsync(p, TallyPublisherKind.Sending);
    }

    [Fact]
    public async Task StopWithSendOffPostsStatusOff()
    {
        var (p, h, _) = Make();
        using var _p = p;
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await p.StopAsync(sendOff: true);
        var off = await h.WaitForAsync(2);
        Assert.Equal("off", off.Body.GetProperty("status").GetString());
        Assert.Equal(TallyPublisherKind.Off, p.Status.Kind);
    }

    [Fact]
    public async Task StopWithoutSendOffSendsNothing()
    {
        var (p, h, _) = Make();
        using var _p = p;
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await p.StopAsync(sendOff: false);
        await h.AssertNoMoreAsync(1);
    }

    [Fact]
    public async Task ViewersFromReplySurfaceInStatus()
    {
        var (p, h, _) = Make();
        using var _p = p;
        h.Enqueue(200, """{"viewers":6}""");
        p.Publish("live", [1], [], [1]);
        await h.WaitForAsync(1);
        await WaitKindAsync(p, TallyPublisherKind.Sending);
        Assert.Equal(6, p.Status.Viewers);
        Assert.NotNull(p.Status.LastSentUtc);
    }

    [Fact]
    public void BadShowOrBlankKeyIsMisconfiguredAndSendsNothing()
    {
        var h = new FakeHandler();
        using var p = new TallyPublisher(h, new ManualClock());
        p.Configure(new Uri("https://tally.test/"), "bad show/..", "k");
        Assert.Equal(TallyPublisherKind.Misconfigured, p.Status.Kind);
        p.Configure(new Uri("https://tally.test/"), "ok", " ");
        Assert.Equal(TallyPublisherKind.Misconfigured, p.Status.Kind);
        Assert.Empty(h.Requests);
    }

    [Theory]
    [InlineData(null, "https://tally.iamfatness.us/")]
    [InlineData("", "https://tally.iamfatness.us/")]
    [InlineData("not a url", "https://tally.iamfatness.us/")]
    [InlineData("ftp://x.test/", "https://tally.iamfatness.us/")]
    [InlineData("http://localhost:8787/", "http://localhost:8787/")]
    public void BaseUrlEnvironmentOverrideMustBeAbsoluteHttp(string? env, string expected) =>
        Assert.Equal(expected, TallyPublisher.ResolveBaseUri(env).AbsoluteUri);

    private static async Task WaitKindAsync(TallyPublisher p, TallyPublisherKind kind)
    {
        for (var i = 0; i < 500; i++)
        {
            if (p.Status.Kind == kind) return;
            await Task.Delay(10);
        }
        Assert.Equal(kind, p.Status.Kind);
    }
}
