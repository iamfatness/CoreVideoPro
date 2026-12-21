using System.Collections.Concurrent;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

public sealed class GatewayClientTests
{
    private const string Key = "s3cret-Key/with+chars";

    private static GatewayClientOptions Options(string baseUrl = "wss://gw.example.test") =>
        new(new Uri(baseUrl), "demo show", Key)
        {
            MinBackoff = TimeSpan.FromSeconds(1),
            MaxBackoff = TimeSpan.FromSeconds(30)
        };

    private static (GatewayClient Client, FakeControlSurface Surface, ConcurrentQueue<string> Log, ConcurrentQueue<TimeSpan> Delays) Build(
        FakeGatewayConnectionFactory factory,
        GatewayClientOptions? options = null,
        IGatewayMeterSource? meters = null,
        IGatewayStateSource? state = null)
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface);
        var log = new ConcurrentQueue<string>();
        var delays = new ConcurrentQueue<TimeSpan>();
        var client = new GatewayClient(
            options ?? Options(),
            new RouterGatewayInvoker(new HttpControlRouter(surface, null, session)),
            state ?? new SessionStateSource(session),
            meters,
            log.Enqueue,
            factory,
            (wait, _) => { delays.Enqueue(wait); return Task.CompletedTask; },
            () => 0.5);
        return (client, surface, log, delays);
    }

    private static JsonElement Parse(string frame) => JsonDocument.Parse(frame).RootElement.Clone();

    /// <summary>Next frame of <paramref name="type"/>; state frames published in between are skipped.</summary>
    private static JsonElement NextOfType(FakeGatewayConnection link, string type)
    {
        while (true)
        {
            var frame = Parse(link.Next());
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

    // ---- options ----

    [Fact]
    public void Environment_OffUnlessAllThreeAreSet_AndPartialConfigIsNamed()
    {
        var none = GatewayClientOptions.FromEnvironment(_ => null, out var reason);
        Assert.Null(none);
        Assert.StartsWith("off (", reason);

        var env = new Dictionary<string, string?> { [GatewayClientOptions.UrlVariable] = "wss://gw.example.test", [GatewayClientOptions.KeyVariable] = Key };
        var partial = GatewayClientOptions.FromEnvironment(name => env.GetValueOrDefault(name), out reason);
        Assert.Null(partial);
        Assert.Contains(GatewayClientOptions.ShowVariable, reason);
        Assert.DoesNotContain(Key, reason);

        env[GatewayClientOptions.ShowVariable] = "demo";
        var full = GatewayClientOptions.FromEnvironment(name => env.GetValueOrDefault(name), out _);
        Assert.NotNull(full);
    }

    [Theory]
    [InlineData("ws://gw.example.test", false)]
    [InlineData("ftp://gw.example.test", false)]
    [InlineData("wss://gw.example.test/?key=x", false)]
    [InlineData("ws://127.0.0.1:8787", true)]
    [InlineData("https://gw.example.test", true)]
    public void Url_RequiresWssExceptOnLoopback(string url, bool accepted)
    {
        Assert.Equal(accepted, GatewayClientOptions.TryParseBase(url, out var uri, out _));
        if (accepted) Assert.StartsWith("ws", uri!.Scheme);
    }

    [Fact]
    public void ConnectUri_IsContractShape_HasNoQuery_AndKeyIsOnlyInTheBearerHeader()
    {
        var options = new GatewayClientOptions(new Uri("wss://gw.example.test/prefix"), "demo show", Key);
        var dial = options.BuildConnectUri();
        Assert.Equal("wss", dial.Scheme);
        Assert.Equal("/prefix/show/demo%20show/cvp", dial.AbsolutePath);
        Assert.Equal(string.Empty, dial.Query);
        Assert.DoesNotContain(Key, dial.ToString());
        Assert.DoesNotContain(Uri.EscapeDataString(Key), dial.ToString());
        Assert.Equal("Bearer " + Key, options.AuthorizationHeader);

        Assert.DoesNotContain(Key, options.DisplayUri);
        Assert.DoesNotContain(Key, options.ToString());
        Assert.DoesNotContain("key", options.DisplayUri);
        Assert.Equal("x *** y *** z", options.Redact($"x {Key} y {Uri.EscapeDataString(Key)} z"));
    }

    // ---- backoff ----

    [Fact]
    public void Backoff_DoublesFromOneSecond_CapsAtThirty_AndJitters()
    {
        var min = TimeSpan.FromSeconds(1);
        var max = TimeSpan.FromSeconds(30);
        var mid = Enumerable.Range(0, 8).Select(a => GatewayClient.ComputeBackoff(a, 0.5, min, max).TotalSeconds).ToArray();
        Assert.Equal(new double[] { 1, 2, 4, 8, 16, 30, 30, 30 }, mid);

        for (var attempt = 0; attempt < 12; attempt++)
        {
            var low = GatewayClient.ComputeBackoff(attempt, 0, min, max);
            var high = GatewayClient.ComputeBackoff(attempt, 1, min, max);
            Assert.InRange(low, min, max);
            Assert.InRange(high, min, max);
            Assert.True(high >= low);
        }

        Assert.NotEqual(GatewayClient.ComputeBackoff(2, 0, min, max), GatewayClient.ComputeBackoff(2, 1, min, max));
    }

    // ---- invoke / result ----

    [Fact]
    public async Task Invoke_RunsThroughTheRouter_AndRepliesWithItsRequestId()
    {
        var factory = new FakeGatewayConnectionFactory();
        var (client, surface, _, _) = Build(factory);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            var snapshot = Parse(link.Next());
            Assert.Equal("state", snapshot.GetProperty("type").GetString());

            link.Deliver("""{"type":"invoke","requestId":"r-1","action":"transport.record.set","args":[true],"client":{"id":"c1","name":"Ana","role":"td"}}""");
            var result = NextOfType(link, "result");
            Assert.Equal("r-1", result.GetProperty("requestId").GetString());
            Assert.True(result.GetProperty("ok").GetBoolean());
            Assert.Equal(JsonValueKind.Null, result.GetProperty("error").ValueKind);

            // seq comes from the router (the shared session's feed) and names a state frame that follows.
            var resultSeq = result.GetProperty("seq").GetInt64();
            Assert.True(resultSeq >= 1);
            var shown = NextOfType(link, "state");
            Assert.True(shown.GetProperty("seq").GetInt64() >= resultSeq);

            var (action, args) = Assert.Single(surface.Invocations);
            Assert.Equal("transport.record.set", action);
            Assert.True((bool)args[0]!);

            // Failures come back on the same requestId, with the router's own error text.
            link.Deliver("""{"type":"invoke","requestId":"r-2","action":"no.such.action","args":[]}""");
            var refused = NextOfType(link, "result");
            Assert.Equal("r-2", refused.GetProperty("requestId").GetString());
            Assert.False(refused.GetProperty("ok").GetBoolean());
            Assert.False(string.IsNullOrEmpty(refused.GetProperty("error").GetString()));

            link.Deliver("""{"type":"invoke","requestId":"r-3","action":"transport.take","args":{"x":1}}""");
            var badArgs = NextOfType(link, "result");
            Assert.Equal("r-3", badArgs.GetProperty("requestId").GetString());
            Assert.False(badArgs.GetProperty("ok").GetBoolean());
            Assert.Single(surface.Invocations);
        }
    }

    [Fact]
    public void RouterBody_CarriesRequestIdAndClient_AndReplyPassesDataAndSeqThrough()
    {
        var body = RouterGatewayInvoker.BuildBody(new GatewayInvokeRequest("r-9", "qa.approve", """[{"id":"q1"}]""", """{"id":"c1","name":"Ana","role":"gfx"}"""));
        var parsed = Parse(body);
        Assert.Equal("qa.approve", parsed.GetProperty("action").GetString());
        Assert.Equal("q1", parsed.GetProperty("args")[0].GetProperty("id").GetString());
        Assert.Equal("r-9", parsed.GetProperty("requestId").GetString());
        Assert.Equal("gfx", parsed.GetProperty("client").GetProperty("role").GetString());

        // Lane 1's reply shape: seq reported by /invoke is forwarded as-is.
        var reply = RouterGatewayInvoker.ParseReply("""{"requestId":"r-9","ok":true,"data":{"items":[]},"seq":42}""", 200);
        Assert.Equal(42, reply.Seq);
        var frame = Parse(Encoding.UTF8.GetString(GatewayClient.SerializeResult("r-9", reply)));
        Assert.Equal(42, frame.GetProperty("seq").GetInt64());
        Assert.Equal(JsonValueKind.Array, frame.GetProperty("data").GetProperty("items").ValueKind);
    }

    [Fact]
    public async Task Ping_IsAnsweredWithPong_AndOtherGatewayFramesAreIgnored()
    {
        var factory = new FakeGatewayConnectionFactory();
        var (client, surface, _, _) = Build(factory);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Next();  // snapshot

            link.Deliver("""{"type":"presence","clients":[{"id":"inv-1","name":"Ana","role":"td"}]}""");
            link.Deliver("""{"type":"link","cvp":"up"}""");
            link.Deliver("""{"type":"error","error":"unknown-type"}""");
            link.Deliver("""{"type":"something-new"}""");
            link.Deliver("""{"type":"ping"}""");
            var pong = Parse(link.Next());
            Assert.Equal("pong", pong.GetProperty("type").GetString());
            Assert.False(link.Sent.TryTake(out var extra, 200), "unexpected frame: " + extra);
            Assert.Equal("Ana", Assert.Single(client.Presence).Name);  // presence is recorded for Settings > Remote, never answered
            Assert.Empty(surface.Invocations);

            // requestId is opaque (v0.1 §6): echoed byte-for-byte, never parsed.
            link.Deliver("""{"type":"invoke","requestId":"c0nn.42.x","action":"transport.take","args":[]}""");
            Assert.Equal("c0nn.42.x", NextOfType(link, "result").GetProperty("requestId").GetString());
        }
    }

    [Fact]
    public void CloseCode4001_SaysTheSecretWasRotated()
    {
        Assert.Contains("COREVIDEO_GATEWAY_KEY", GatewayCloseCodes.Describe(GatewayCloseCodes.SecretRotated, null));
        Assert.Equal("1000: bye", GatewayCloseCodes.Describe(1000, "bye"));
    }

    // ---- state forwarding ----

    [Fact]
    public async Task State_SnapshotOnConnect_ThenEveryPushWithRisingSeq()
    {
        var factory = new FakeGatewayConnectionFactory();
        var (client, surface, _, _) = Build(factory);
        surface.State = ControlState.Empty with { ActiveSceneId = "opening" };
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            var snapshot = Parse(link.Next());
            Assert.Equal("state", snapshot.GetProperty("type").GetString());
            Assert.Equal("opening", snapshot.GetProperty("state").GetProperty("activeSceneId").GetString());
            var firstSeq = snapshot.GetProperty("seq").GetInt64();

            surface.RaiseStateChanged(ControlState.Empty with { ActiveSceneId = "panel", Recording = true });
            var push = Parse(link.Next());
            Assert.Equal("panel", push.GetProperty("state").GetProperty("activeSceneId").GetString());
            Assert.True(push.GetProperty("state").GetProperty("recording").GetBoolean());
            Assert.True(push.GetProperty("seq").GetInt64() > firstSeq);
        }
    }

    [Fact]
    public async Task Meters_AreSentOnlyWhenTheirSeqChanges_AndInTheContractShape()
    {
        var factory = new FakeGatewayConnectionFactory();
        var meters = new FakeMeterSource();
        var (client, _, _, _) = Build(factory, new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { MeterInterval = TimeSpan.FromMilliseconds(5) }, meters);
        meters.Add(FakeMeterSource.Frame(7));
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            var first = NextOfType(link, "meters");
            Assert.Equal(FakeMeterSource.Frame(7).ToJson(), first.GetRawText());
            Assert.Equal(-6.5, first.GetProperty("strips")[0].GetProperty("peakDbfs").GetDouble());

            // Seq 7 keeps being read (unchanged measurements): nothing more goes over the WAN.
            var reads = meters.Reads;
            WaitUntil(() => meters.Reads >= reads + 10);
            Assert.False(link.Sent.TryTake(out var resent, 100), "unchanged meters were resent: " + resent);

            meters.Add(FakeMeterSource.Frame(8));
            Assert.Equal(8, NextOfType(link, "meters").GetProperty("seq").GetInt64());
        }
    }

    [Fact]
    public async Task MeterReadMisses_AreTransient_LoggedOnce_AndPollingContinues()
    {
        var factory = new FakeGatewayConnectionFactory();
        var meters = new FakeMeterSource();
        var (client, _, log, _) = Build(factory, new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { MeterInterval = TimeSpan.FromMilliseconds(5) }, meters);
        for (var i = 0; i < 5; i++) meters.Add(null);  // the read throws inside the session: null
        meters.Add(FakeMeterSource.Frame(3));
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            Assert.Equal(3, NextOfType(link, "meters").GetProperty("seq").GetInt64());
            Assert.Equal(5, client.MeterMisses);
            Assert.Single(log, line => line.Contains("meter read missed"));
        }
    }

    [Fact]
    public async Task NoMeterSourceOnTheSurface_MeansNoPolling()
    {
        var factory = new FakeGatewayConnectionFactory();
        var meters = new FakeMeterSource { HasMeters = false };
        meters.Add(FakeMeterSource.Frame(1));
        var (client, _, _, _) = Build(factory, new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { MeterInterval = TimeSpan.FromMilliseconds(5) }, meters);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Next();  // snapshot
            await Task.Delay(100);
            Assert.Equal(0, meters.Reads);
            Assert.DoesNotContain(link.Sent, f => f.Contains("\"type\":\"meters\""));
        }
    }

    // ---- back-pressure ----

    [Fact]
    public async Task SlowUplink_DropsStaleStateAndMeters_KeepsNewest_NeverDropsResults_NeverBlocksProducer()
    {
        var factory = new FakeGatewayConnectionFactory();
        var meters = new FakeMeterSource();
        var state = new FakeStateSource();
        var options = new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { MeterInterval = TimeSpan.FromMilliseconds(5) };
        var (client, surface, _, _) = Build(factory, options, meters, state);
        var gate = new SemaphoreSlim(0);
        var link = new FakeGatewayConnection { SendGate = gate };
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            await link.SendBlocked.Task.WaitAsync(TimeSpan.FromSeconds(5));  // snapshot is stuck on the uplink

            var producer = Stopwatch.StartNew();
            for (var i = 1; i <= 50; i++)
            {
                state.Raise(ControlState.Empty with { ActiveSceneId = "scene-" + i });
            }

            producer.Stop();
            Assert.True(producer.ElapsedMilliseconds < 1000, $"producer blocked for {producer.ElapsedMilliseconds} ms");

            // The meter pump keeps reading at its cadence while the uplink is stuck.
            for (var i = 1; i <= 10; i++)
            {
                meters.Add(FakeMeterSource.Frame(i));
            }

            WaitUntil(() => meters.Exhausted);
            await Task.Delay(50);  // later reads repeat seq 10 and are not offered again

            link.Deliver("""{"type":"invoke","requestId":"r-bp","action":"transport.take","args":[]}""");
            WaitUntil(() => surface.Invocations.Count == 1);
            await Task.Delay(100);

            gate.Release(1000);
            var frames = new List<JsonElement> { Parse(link.Next()) };
            for (var i = 0; i < 3; i++) frames.Add(Parse(link.Next()));
            Assert.False(link.Sent.TryTake(out var extra, 300), "unexpected extra frame: " + extra);

            Assert.Equal("state", frames[0].GetProperty("type").GetString());  // the snapshot that was stuck
            var rest = frames.Skip(1).ToList();
            var result = Assert.Single(rest, f => f.GetProperty("type").GetString() == "result");
            Assert.Equal("r-bp", result.GetProperty("requestId").GetString());
            var newest = Assert.Single(rest, f => f.GetProperty("type").GetString() == "state");
            Assert.Equal("scene-50", newest.GetProperty("state").GetProperty("activeSceneId").GetString());
            Assert.Equal(50, newest.GetProperty("seq").GetInt64());
            var meter = Assert.Single(rest, f => f.GetProperty("type").GetString() == "meters");
            Assert.Equal(10, meter.GetProperty("seq").GetInt32());

            Assert.Equal((49L, 9L), client.DroppedFrames);
        }
    }

    // ---- frame size guard ----

    [Fact]
    public async Task OversizedStateFrame_IsSkippedLoudly_AndTheNextFrameResyncs_OversizedResultBecomesAnError()
    {
        var factory = new FakeGatewayConnectionFactory();
        var state = new FakeStateSource();
        var options = new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { MaxOutboundFrameBytes = 8 * 1024 };
        var (client, surface, log, _) = Build(factory, options, state: state);
        surface.Handler = (_, _) => ControlInvokeResult.WithData("\"" + new string('d', 20_000) + "\"");
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Next();  // snapshot

            // An essential field over the limit cannot be trimmed away: the frame is skipped.
            state.Raise(ControlState.Empty with { ActiveSceneId = new string('x', 20_000) });
            WaitUntil(() => client.OversizeFrames == 1);
            Assert.Equal(1, client.TrimmedStateFrames);
            state.Raise(ControlState.Empty with { ActiveSceneId = "small" });
            var next = Parse(link.Next());
            Assert.Equal("small", next.GetProperty("state").GetProperty("activeSceneId").GetString());
            Assert.All(link.Sent, f => Assert.True(f.Length <= options.MaxOutboundFrameBytes));
            Assert.Contains(log, line => line.Contains("SKIPPED an oversized state frame"));
            Assert.Contains(log, line => line.Contains("TRIMMED an oversized state frame") && line.Contains("still too large, skipped"));

            link.Deliver("""{"type":"invoke","requestId":"big","action":"transport.take","args":[]}""");
            var result = NextOfType(link, "result");
            Assert.Equal("big", result.GetProperty("requestId").GetString());
            Assert.False(result.GetProperty("ok").GetBoolean());
            Assert.StartsWith("reply-too-large", result.GetProperty("error").GetString());
        }
    }

    [Fact]
    public async Task OversizedNonEssentialField_IsTrimmed_TheFrameIsSent_AndTheLogNamesTheField()
    {
        var factory = new FakeGatewayConnectionFactory();
        var state = new FakeStateSource();
        var options = new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { MaxOutboundFrameBytes = 8 * 1024 };
        var (client, _, log, _) = Build(factory, options, state: state);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        await using (client)
        {
            client.Start();
            link.Next();  // snapshot

            state.Raise(ControlState.Empty with { ActiveSceneId = "kept", CommandStatus = new string('x', 20_000) });
            var frame = NextOfType(link, "state");
            Assert.Equal("kept", frame.GetProperty("state").GetProperty("activeSceneId").GetString());
            Assert.False(frame.GetProperty("state").TryGetProperty("commandStatus", out _));
            Assert.Equal("commandStatus", Assert.Single(frame.GetProperty("trimmed").EnumerateArray()).GetString());
            Assert.Equal(0, client.OversizeFrames);
            Assert.Equal(1, client.TrimmedStateFrames);
            Assert.Contains(log, line => line.Contains("TRIMMED an oversized state frame") && line.Contains("commandStatus 20002 bytes"));
            Assert.All(link.Sent, f => Assert.True(f.Length <= options.MaxOutboundFrameBytes));
        }
    }

    [Fact]
    public async Task StateFrames_LeaveOutTheCoreObservation_WithoutEvaluatingIt()
    {
        // P0 2026-12-20: nativeObservation (the whole core snapshot, ~355 KB, >1 MB once library thumbnails render) rode every
        // gateway frame and froze the remote crew. The gateway frame never carries it, and never pays for its projection.
        var factory = new FakeGatewayConnectionFactory();
        var state = new FakeStateSource();
        var (client, _, _, _) = Build(factory, state: state);
        var link = new FakeGatewayConnection();
        factory.Succeed(link);
        var reads = 0;
        var huge = JsonSerializer.SerializeToElement(new { graphics = new { templates = new string('t', 2 * 1024 * 1024) } });
        await using (client)
        {
            client.Start();
            link.Next();  // snapshot

            state.Raise((ControlState.Empty with { ActiveSceneId = "live" }).WithNativeObservation(() =>
            {
                Interlocked.Increment(ref reads);
                return huge;
            }));
            var frame = NextOfType(link, "state");
            Assert.Equal("live", frame.GetProperty("state").GetProperty("activeSceneId").GetString());
            Assert.Equal(JsonValueKind.Null, frame.GetProperty("state").GetProperty("nativeObservation").ValueKind);
            Assert.False(frame.TryGetProperty("trimmed", out _));
            Assert.Equal(0, client.OversizeFrames);
            Assert.Equal(0, client.TrimmedStateFrames);
            Assert.Equal(0, reads);
        }
    }

    // ---- reconnect / status / key hygiene ----

    [Fact]
    public async Task Reconnect_BacksOffExponentially_ResendsSnapshot_AndNeverLogsTheKey()
    {
        var factory = new FakeGatewayConnectionFactory();
        var options = new GatewayClientOptions(new Uri("wss://gw.example.test"), "demo", Key) { StableSessionAfter = TimeSpan.Zero };
        var (client, surface, log, delays) = Build(factory, options);
        var statuses = new ConcurrentQueue<GatewayStatus>();
        client.StatusChanged += (_, s) => statuses.Enqueue(s);

        var dialUri = options.BuildConnectUri().ToString();
        factory.Fail(new WebSocketException("Unable to connect to " + dialUri + " with " + options.AuthorizationHeader));
        factory.Fail(new HttpRequestException("401 for " + dialUri + "?key=" + Uri.EscapeDataString(Key)));
        var first = new FakeGatewayConnection();
        factory.Succeed(first);

        await using (client)
        {
            client.Start();
            var snap1 = Parse(first.Next());
            Assert.Equal("state", snap1.GetProperty("type").GetString());
            WaitUntil(() => client.Status.State == GatewayLinkState.Connected);
            Assert.Equal(new[] { 1.0, 2.0 }, delays.Select(d => d.TotalSeconds).ToArray());

            // The gateway drops us: back to the minimum (the session counted as stable) and a fresh snapshot.
            var second = new FakeGatewayConnection();
            factory.Succeed(second);
            first.CloseFromServer("EndpointUnavailable: deploy");
            var snap2 = Parse(second.Next());
            Assert.Equal("state", snap2.GetProperty("type").GetString());
            Assert.True(snap2.GetProperty("seq").GetInt64() >= snap1.GetProperty("seq").GetInt64());
            Assert.Equal(1.0, delays.Last().TotalSeconds);
            Assert.True(first.Aborted);

            // A state push reaches the new link, never the old one.
            surface.RaiseStateChanged(ControlState.Empty with { ActiveSceneId = "after" });
            Assert.Equal("after", Parse(second.Next()).GetProperty("state").GetProperty("activeSceneId").GetString());
            Assert.Empty(first.Sent);
        }

        Assert.Contains(statuses, s => s.State == GatewayLinkState.Error && s.LastError!.Contains("connect failed"));
        Assert.Contains(statuses, s => s.State == GatewayLinkState.Error && s.LastError!.Contains("deploy"));
        Assert.Contains(statuses, s => s.State == GatewayLinkState.Connected);
        Assert.Equal(GatewayLinkState.Disabled, client.Status.State);
        Assert.All(factory.Dialled, uri => Assert.Contains("/show/demo/cvp", uri.AbsolutePath));
        Assert.All(factory.Dialled, uri => Assert.Equal(string.Empty, uri.Query));
        Assert.All(factory.Authorizations, header => Assert.Equal("Bearer " + Key, header));

        Assert.NotEmpty(log);
        foreach (var line in log.Concat(statuses.Select(s => s.Describe() + " " + s.LastError)))
        {
            Assert.DoesNotContain(Key, line);
            Assert.DoesNotContain(Uri.EscapeDataString(Key), line);
        }

        Assert.Contains(log, line => line.Contains("connect failed") && line.Contains("***"));
    }

    [Fact]
    public async Task StartFromEnvironment_IsOffWithoutConfig_AndSaysSo()
    {
        var log = new List<string>();
        var client = GatewayClient.StartFromEnvironment(new FakeControlSurface(), null, log.Add, getEnvironment: _ => null);
        Assert.Null(client);
        Assert.Single(log);
        Assert.StartsWith("gateway: off", log[0]);
        await Task.CompletedTask;
    }

    // ---- real ClientWebSocket against a loopback WebSocket server ----

    [Fact]
    public async Task RealSocket_DialsContractPath_RoundTripsInvoke_AndStreamsState()
    {
        var port = GetFreePort();
        using var listener = new HttpListener();
        listener.Prefixes.Add($"http://127.0.0.1:{port}/");
        listener.Start();

        var env = new Dictionary<string, string?>
        {
            [GatewayClientOptions.UrlVariable] = $"ws://127.0.0.1:{port}",
            [GatewayClientOptions.ShowVariable] = "demo",
            [GatewayClientOptions.KeyVariable] = Key
        };
        var surface = new FakeControlSurface { State = ControlState.Empty with { ActiveSceneId = "opening" } };
        var log = new ConcurrentQueue<string>();

        var accept = listener.GetContextAsync();
        await using var client = GatewayClient.StartFromEnvironment(surface, null, log.Enqueue, getEnvironment: name => env.GetValueOrDefault(name));
        Assert.NotNull(client);

        var context = await accept.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.Equal("/show/demo/cvp", context.Request.Url!.AbsolutePath);
        Assert.Equal(string.Empty, context.Request.Url!.Query);
        Assert.Equal("Bearer " + Key, context.Request.Headers["Authorization"]);
        var ws = (await context.AcceptWebSocketAsync(null)).WebSocket;

        var snapshot = Parse(await ReceiveAsync(ws));
        Assert.Equal("state", snapshot.GetProperty("type").GetString());
        Assert.Equal("opening", snapshot.GetProperty("state").GetProperty("activeSceneId").GetString());

        await SendAsync(ws, """{"type":"invoke","requestId":"live-1","action":"transport.ftb.toggle","args":[],"client":{"id":"c","name":"TD","role":"td"}}""");
        var result = await ReceiveUntilAsync(ws, f => f.GetProperty("type").GetString() == "result");
        Assert.Equal("live-1", result.GetProperty("requestId").GetString());
        Assert.True(result.GetProperty("ok").GetBoolean());
        Assert.Equal("transport.ftb.toggle", Assert.Single(surface.Invocations).ActionId);

        await SendAsync(ws, """{"type":"ping"}""");
        await ReceiveUntilAsync(ws, f => f.GetProperty("type").GetString() == "pong");

        surface.RaiseStateChanged(ControlState.Empty with { ProgramBlackout = true });
        var push = await ReceiveUntilAsync(ws, f => f.GetProperty("type").GetString() == "state" &&
            f.GetProperty("state").GetProperty("programBlackout").GetBoolean());
        Assert.True(push.GetProperty("state").GetProperty("programBlackout").GetBoolean());
        Assert.True(push.GetProperty("seq").GetInt64() > snapshot.GetProperty("seq").GetInt64());

        WaitUntil(() => client!.Status.State == GatewayLinkState.Connected);
        await ws.CloseAsync(WebSocketCloseStatus.NormalClosure, "bye", CancellationToken.None);
        await client!.DisposeAsync();
        Assert.All(log, line => Assert.DoesNotContain(Key, line));
        Assert.Contains(log, line => line.Contains("connected to ws://127.0.0.1"));
    }

    private static async Task<string> ReceiveAsync(WebSocket ws)
    {
        var buffer = new byte[64 * 1024];
        using var message = new MemoryStream();
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
        while (true)
        {
            var r = await ws.ReceiveAsync(buffer, timeout.Token);
            message.Write(buffer, 0, r.Count);
            if (r.EndOfMessage) return Encoding.UTF8.GetString(message.ToArray());
        }
    }

    private static async Task<JsonElement> ReceiveUntilAsync(WebSocket ws, Func<JsonElement, bool> match)
    {
        while (true)
        {
            var frame = Parse(await ReceiveAsync(ws));
            if (match(frame)) return frame;
        }
    }

    private static Task SendAsync(WebSocket ws, string text) =>
        ws.SendAsync(Encoding.UTF8.GetBytes(text), WebSocketMessageType.Text, true, CancellationToken.None);

    private static int GetFreePort()
    {
        var listener = new TcpListener(IPAddress.Loopback, 0);
        listener.Start();
        var port = ((IPEndPoint)listener.LocalEndpoint).Port;
        listener.Stop();
        return port;
    }
}
