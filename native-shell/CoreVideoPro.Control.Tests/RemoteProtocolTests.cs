using System.Net;
using System.Net.Sockets;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Remote protocol v0 (sections 1-3): the invoke envelope, seq, the switcher lease, numbered /ws frames and
/// the /ws/meters channel.</summary>
public sealed class RemoteProtocolTests
{
    private static readonly ControlClient Td = new("inv-td", "Lena", "td");

    /// <summary>Upper bound for waits on explicit signals. It only limits how long a broken test hangs; no assertion
    /// depends on how fast a busy CI runner gets there.</summary>
    private static readonly TimeSpan Bound = TimeSpan.FromSeconds(30);
    private static readonly ControlClient Td2 = new("inv-td2", "Sam", "td");

    private static string Invoke(string action, string? requestId = null, string? clientId = null, string args = "[]", string role = "td") =>
        "{\"action\":\"" + action + "\",\"args\":" + args +
        (requestId is null ? "" : ",\"requestId\":\"" + requestId + "\"") +
        (clientId is null ? "" : ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N " + clientId + "\",\"role\":\"" + role + "\"}") + "}";

    // ---- envelope -----------------------------------------------------------------------------------

    [Fact]
    public async Task EnvelopeEchoesTheOpaqueRequestIdAndCarriesSeq()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var response = await router.HandleAsync("POST", "/invoke", Invoke("transport.take", requestId: "c7.42", clientId: "inv-td"));
        Assert.Equal(200, response.Status);
        using var doc = JsonDocument.Parse(response.Body);
        Assert.Equal("c7.42", doc.RootElement.GetProperty("requestId").GetString());
        Assert.True(doc.RootElement.GetProperty("ok").GetBoolean());
        Assert.True(doc.RootElement.GetProperty("seq").GetInt64() >= 1);
    }

    [Fact]
    public async Task LegacyCallersKeepTheOriginalReplyShape()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var response = await router.HandleAsync("POST", "/invoke", Invoke("transport.take"));
        Assert.Equal("{\"ok\":true}", response.Body);
    }

    [Fact]
    public async Task ReadDataIsEmbeddedAndRefusalsCarryTheError()
    {
        var surface = new FakeControlSurface
        {
            Handler = (id, _) => id == "qa.list" ? ControlInvokeResult.WithData("{\"items\":[]}") : ControlInvokeResult.Fail("nope")
        };
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        using (var ok = JsonDocument.Parse((await router.HandleAsync("POST", "/invoke", Invoke("qa.list", "r1"))).Body))
            Assert.Equal(0, ok.RootElement.GetProperty("data").GetProperty("items").GetArrayLength());
        var refused = await router.HandleAsync("POST", "/invoke", Invoke("qa.out", "r2"));
        Assert.Equal(422, refused.Status);
        using var doc = JsonDocument.Parse(refused.Body);
        Assert.Equal("nope", doc.RootElement.GetProperty("error").GetString());
        Assert.Equal("r2", doc.RootElement.GetProperty("requestId").GetString());
    }

    [Fact]
    public async Task AClientWithoutAnIdIsABadRequest()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface));
        var response = await router.HandleAsync("POST", "/invoke", "{\"action\":\"transport.take\",\"args\":[],\"requestId\":\"x\",\"client\":{\"name\":\"n\"}}");
        Assert.Equal(400, response.Status);
        Assert.Empty(surface.Invocations);
    }

    [Fact]
    public async Task ObjectArgumentReachesTheSurfaceAsItsJsonText()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        await router.HandleAsync("POST", "/invoke", Invoke("input.preview", "r", "inv-td", "[{\"slot\":3}]"));
        var (_, args) = Assert.Single(surface.Invocations);
        Assert.True(ControlRequestObject.TryParse(args, out var request, out _));
        Assert.True(request.TryInt("slot", out var slot, out _));
        Assert.Equal(3, slot);
    }

    // ---- lease ----------------------------------------------------------------------------------------

    [Fact]
    public async Task ALeaseBlocksOtherRemoteSwitchersButNotAudioOrTheLocalOperator()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("control.lease.acquire", "a", "inv-td"))).Status);

        var blocked = await router.HandleAsync("POST", "/invoke", Invoke("transport.cut", "b", "inv-td2"));
        Assert.Equal(409, blocked.Status);
        using (var doc = JsonDocument.Parse(blocked.Body))
            Assert.Equal("lease-held", doc.RootElement.GetProperty("error").GetString());
        Assert.Empty(surface.Invocations);

        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("audio.strip.set", "c", "inv-td2", "[{\"sourceId\":\"p1\",\"mute\":true}]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("transport.cut", "d", "inv-td"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("transport.cut"), ControlOrigin.Local)).Status); // local
        Assert.Equal(3, surface.Invocations.Count);
    }

    /// <summary>Owner ruling 2026-12-20: graphics and Q&amp;A are not switcher actions. A remote GFX operator fires them
    /// while a TD holds the switcher; a cut, and a shot layout (it selects a scene and Takes), are still refused.</summary>
    [Fact]
    public async Task AGfxClientFiresGraphicsAndQaWhileAnotherHoldsTheLeaseButCannotSwitch()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("control.lease.acquire", "a", "inv-td"))).Status);

        foreach (var (action, args) in new[]
        {
            ("graphics.playIn", "[\"guest\"]"), ("graphics.playOut", "[\"guest\"]"), ("graphics.row.toggle", "[\"title\"]"),
            ("graphics.playOutAll", "[]"), ("qa.in", "[]"), ("qa.next", "[]"), ("qa.out", "[]"),
        })
        {
            var reply = await router.HandleAsync("POST", "/invoke", Invoke(action, action, "inv-gfx", args, role: "gfx"));
            Assert.True(reply.Status == 200, $"{action}: {reply.Status} {reply.Body}");
        }
        Assert.Equal(7, surface.Invocations.Count);

        foreach (var action in new[] { "transport.cut", "scene.select", "graphics.layout.take", "graphics.layout.cue", "graphics.toPreview",
                     "graphics.group.trigger" })
        {
            var blocked = await router.HandleAsync("POST", "/invoke", Invoke(action, action, "inv-gfx", "[\"x\"]", role: "gfx"));
            Assert.True(blocked.Status == 409, $"{action}: {blocked.Status} {blocked.Body}");
            using var doc = JsonDocument.Parse(blocked.Body);
            Assert.Equal("lease-held", doc.RootElement.GetProperty("error").GetString());
        }
        Assert.Equal(7, surface.Invocations.Count);
    }

    // ---- review fixes (PR #1471) -------------------------------------------------------------------

    [Theory]
    [InlineData("local")]
    [InlineData("LOCAL")]
    [InlineData("anonymous")]
    [InlineData("anonymous:http:10.0.0.9")]
    public async Task ABodyCannotClaimTheLocalOperator(string claimed)
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var router = new HttpControlRouter(surface, session: session);
        await router.HandleAsync("POST", "/invoke", Invoke("control.lease.acquire", "a", "inv-td"));
        var release = await router.HandleAsync("POST", "/invoke", Invoke("control.lease.release", "b", claimed), ControlOrigin.Local);
        Assert.Equal(400, release.Status);
        Assert.Equal("inv-td", session.Lease.Current!.HolderId);
    }

    [Fact]
    public async Task OnlyTheTransportMakesACallerWithoutAClientLocal()
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var router = new HttpControlRouter(surface, session: session);
        await router.HandleAsync("POST", "/invoke", Invoke("control.lease.acquire", "a", "inv-td"));
        // In-process / unknown origin (the gateway path) and a LAN caller: never local, so the lease covers them.
        Assert.Equal(409, (await router.HandleAsync("POST", "/invoke", Invoke("transport.take", "x"))).Status);
        Assert.Equal(422, (await router.HandleAsync("POST", "/invoke", Invoke("control.lease.release", "y"), ControlOrigin.Remote)).Status);
        Assert.Equal("inv-td", session.Lease.Current!.HolderId);
        Assert.Empty(surface.Invocations);
        // A loopback transport with no client is the operator at the CVP machine.
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("control.lease.takeover", "z"), ControlOrigin.Local)).Status);
        Assert.True(session.Lease.Current!.Local);
    }

    [Fact]
    public void OriginIsLocalOnlyForLoopbackWithoutForwarding()
    {
        Assert.Equal(ControlOrigin.Local, HttpControlServer.OriginOf(IPAddress.Loopback, false));
        Assert.Equal(ControlOrigin.Local, HttpControlServer.OriginOf(IPAddress.IPv6Loopback, false, null, ""));
        Assert.Equal(ControlOrigin.Remote, HttpControlServer.OriginOf(IPAddress.Loopback, false, "192.168.1.20"));
        Assert.Equal(ControlOrigin.Remote, HttpControlServer.OriginOf(IPAddress.Loopback, false, null, "for=192.168.1.20"));
        Assert.Equal(ControlOrigin.Remote, HttpControlServer.OriginOf(IPAddress.Parse("192.168.1.20"), false));
        Assert.Equal(ControlOrigin.Remote, HttpControlServer.OriginOf((IPAddress?)null, false));
        // Owner ruling 2026-12-19: a LAN caller with the valid control token (Companion / Stream Deck on another PC) is local.
        Assert.Equal(ControlOrigin.Local, HttpControlServer.OriginOf(IPAddress.Parse("192.168.1.20"), true));
        Assert.Equal(ControlOrigin.Local, HttpControlServer.OriginOf(IPAddress.Loopback, true, "192.168.1.20"));
    }

    [Fact]
    public async Task AnonymousNetworkCallersAreNamedPerAddressAndCannotHoldTheLease()
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var router = new HttpControlRouter(surface, session: session);
        var acquire = await router.HandleAsync("POST", "/invoke", Invoke("control.lease.acquire", "a"), ControlOrigin.Remote, "192.168.1.20");
        Assert.Equal(409, acquire.Status);
        using (var doc = JsonDocument.Parse(acquire.Body))
            Assert.Equal(ControlLease.LeaseNeedsIdentityError, doc.RootElement.GetProperty("error").GetString());
        Assert.Equal(409, (await router.HandleAsync("POST", "/invoke", Invoke("control.lease.takeover", "b"), ControlOrigin.Remote, "192.168.1.20")).Status);
        Assert.Null(session.Lease.Current);
        // While the lease is free an anonymous caller still works; two addresses are two callers.
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("transport.take", "c"), ControlOrigin.Remote, "192.168.1.20")).Status);
        Assert.NotEqual(ControlClient.Anonymous("http", "192.168.1.20").Id, ControlClient.Anonymous("http", "192.168.1.21").Id);
        Assert.Equal("anonymous:osc:10.0.0.5", ControlClient.Anonymous("osc", "10.0.0.5").Id);
    }

    [Theory]
    [InlineData("audio.monitor.set", "[false]")]
    [InlineData("audio.monitor.volume", "[0.0]")]
    [InlineData("audio.route.set", "[\"p1\",\"mon\",true,0,\"epoch\",1,\"op\"]")]
    [InlineData("audio.route.set", "[\"p1\",\"MON\",true,0,\"epoch\",1,\"op\"]")]
    // A surface that cannot route a remote monitor choice to rmon would apply it to the LOCAL monitor: refused.
    [InlineData("audio.monitor.source.set", "[\"aux-1\"]")]
    public async Task NoRemoteCallerChangesTheLocalMonitor(string action, string args)
    {
        // Owner ruling 2026-12-19: the operator's headphones and the mon bus belong to the CVP machine.
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var crew = await router.HandleAsync("POST", "/invoke", Invoke(action, "r", "inv-a1", args));
        Assert.Equal(403, crew.Status);
        using (var doc = JsonDocument.Parse(crew.Body))
            Assert.Equal(ControlSession.LocalMonitorOnlyError, doc.RootElement.GetProperty("error").GetString());
        var anonymous = await router.HandleAsync("POST", "/invoke", Invoke(action, "r", null, args), ControlOrigin.Remote, "192.168.1.20");
        Assert.Equal(403, anonymous.Status);
        Assert.Empty(surface.Invocations);
        // The local operator (loopback, token LAN, trusted OSC: LAN Companion) is unaffected.
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke(action, "r", null, args), ControlOrigin.Local)).Status);
        Assert.Single(surface.Invocations);
    }

    // #1475: on a surface that routes remote monitor choices to the remote monitor bus rmon, a remote
    // audio.monitor.source.set is allowed and reaches the surface WITH its client (StudioControlSurface sends a remote
    // client's choice to rmon only: RemoteControlRulesTests, AudioRemoteMonitor.*). The other local-monitor actions stay
    // refused for remote callers on that surface too.
    [Fact]
    public async Task RemoteMonitorSourceReachesTheRemoteMonitorBusOnly()
    {
        var surface = new ClientAwareSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var remote = await router.HandleAsync("POST", "/invoke", Invoke("audio.monitor.source.set", "r", "inv-a1", "[\"pfl:p1\"]"));
        Assert.Equal(200, remote.Status);
        var anonymous = await router.HandleAsync("POST", "/invoke", Invoke("audio.monitor.source.set", "r", null, "[\"aux-1\"]"), ControlOrigin.Remote, "192.168.1.20");
        Assert.Equal(200, anonymous.Status);
        Assert.Equal(2, surface.Calls.Count);
        Assert.All(surface.Calls, call => Assert.False(call.Client is null || call.Client.IsLocal));
        foreach (var (action, args) in new[] { ("audio.monitor.set", "[false]"), ("audio.monitor.volume", "[0.0]"),
                     ("audio.route.set", "[\"p1\",\"mon\",true,0,\"epoch\",1,\"op\"]") })
            Assert.Equal(403, (await router.HandleAsync("POST", "/invoke", Invoke(action, "r", "inv-a1", args))).Status);
        Assert.Equal(2, surface.Calls.Count);
        // The local operator's choice reaches the surface as local (it drives the local monitor).
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("audio.monitor.source.set", "r", null, "[\"aux-1\"]"), ControlOrigin.Local)).Status);
        Assert.True(surface.Calls[^1].Client is null || surface.Calls[^1].Client!.IsLocal);
    }

    [Theory]
    [InlineData("pgm")]
    [InlineData("aux-1")]
    [InlineData("stream")]
    public async Task ARemoteA1StillRoutesToOtherBuses(string bus)
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var reply = await router.HandleAsync("POST", "/invoke", Invoke("audio.route.set", "r", "inv-a1", $"[\"p1\",\"{bus}\",true,0,\"epoch\",1,\"op\"]"));
        Assert.Equal(200, reply.Status);
        Assert.Single(surface.Invocations);
    }

    [Fact]
    public async Task AWedgedStateReadTimesOutIsReportedAndRecovers()
    {
        var wedged = 1;
        var feed = new ControlStateFeed(async ct =>
        {
            if (Volatile.Read(ref wedged) == 1) await Task.Delay(Timeout.Infinite, ct);
            return ControlState.Empty with { MultiviewTileCount = 3 };
        }, TimeSpan.Zero, readTimeout: TimeSpan.FromMilliseconds(50));
        var failed = new TaskCompletionSource<(Exception Error, ControlFeedHealth Health)>();
        var recovered = new TaskCompletionSource<ControlFeedHealth>();
        var published = new TaskCompletionSource<ControlStateFrame>();
        feed.ReadFailed += (error, health) => failed.TrySetResult((error, health));
        feed.Recovered += health => recovered.TrySetResult(health);
        feed.Published += frame => published.TrySetResult(frame);
        var seq = feed.RequestPublish();
        var (error, health) = await failed.Task.WaitAsync(Bound);
        Assert.IsType<TimeoutException>(error);
        Assert.True(health.Stalled);
        Assert.Equal(seq, health.PendingSeq);
        Assert.True(feed.Health.Stalled);
        Assert.False(published.Task.IsCompleted); // nothing is published while the read fails
        Volatile.Write(ref wedged, 0);
        Assert.Equal(3, (await published.Task.WaitAsync(Bound)).State.MultiviewTileCount);
        Assert.True((await recovered.Task.WaitAsync(Bound)).ConsecutiveFailures >= 1);
        Assert.False(feed.Health.Stalled);
    }

    /// <summary>A surface whose state read fails on demand and that signals every feed callback. Deterministic: a read
    /// fails at once while blocked (no read timeout, no polling), and the test waits on the callbacks themselves.</summary>
    private sealed class WedgedSurface : IControlSurface, IControlStateReader, IControlFeedObserver
    {
        public volatile bool Blocked = true;
        public int Failures, Recoveries;
        public readonly TaskCompletionSource<ControlFeedHealth> FirstFailure = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public readonly TaskCompletionSource<ControlFeedHealth> Recovered = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
            Task.FromResult(ControlInvokeResult.Success);
        public ControlState GetState() => ControlState.Empty;
        public Task<ControlState> ReadStateAsync(CancellationToken cancellationToken = default) =>
            Blocked ? Task.FromException<ControlState>(new TimeoutException("The state read took too long (is the UI thread blocked?)."))
                : Task.FromResult(ControlState.Empty);
        public void OnStateFeedReadFailed(Exception error, ControlFeedHealth health)
        {
            Interlocked.Increment(ref Failures);
            FirstFailure.TrySetResult(health);
        }
        public void OnStateFeedRecovered(ControlFeedHealth stalled)
        {
            Interlocked.Increment(ref Recoveries);
            Recovered.TrySetResult(stalled);
        }
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
    }

    [Fact]
    public async Task AStalledFeedIsInHealthInTheReplyAndReachesTheSurfaceLog()
    {
        // The old version polled Feed.Health and then read the observer's counters. The feed sets its health BEFORE it
        // calls the observer (so the observer sees the new health), so on a busy runner the counter could still be 0
        // when the test read it. Now the test waits for the observer callbacks themselves.
        var surface = new WedgedSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var router = new HttpControlRouter(surface, session: session);
        await router.HandleAsync("POST", "/invoke", Invoke("transport.take", "a", "inv-td"));

        var failed = await surface.FirstFailure.Task.WaitAsync(Bound);
        Assert.True(failed.Stalled);
        Assert.True(session.Feed.Health.Stalled); // health only clears on a successful read, which cannot happen while blocked
        var reply = await router.HandleAsync("POST", "/invoke", Invoke("transport.take", "b", "inv-td"));
        using (var doc = JsonDocument.Parse(reply.Body))
            Assert.True(doc.RootElement.GetProperty("feedStalled").GetBoolean());
        using (var health = JsonDocument.Parse((await router.HandleAsync("GET", "/health", null)).Body))
        {
            Assert.False(health.RootElement.GetProperty("ok").GetBoolean());
            Assert.True(health.RootElement.GetProperty("feed").GetProperty("stalled").GetBoolean());
            Assert.Contains("UI thread", health.RootElement.GetProperty("feed").GetProperty("lastError").GetString());
        }

        surface.Blocked = false;
        var stalled = await surface.Recovered.Task.WaitAsync(Bound);
        Assert.True(stalled.ConsecutiveFailures >= 1);
        Assert.False(session.Feed.Health.Stalled); // cleared before Recovered is raised
        Assert.Equal(1, Volatile.Read(ref surface.Recoveries));
        using var ok = JsonDocument.Parse((await router.HandleAsync("POST", "/invoke", Invoke("transport.take", "c", "inv-td"))).Body);
        Assert.False(ok.RootElement.TryGetProperty("feedStalled", out _));
    }

    [Fact]
    public async Task AnAllowedLanOscSenderIsTheLocalOperator()
    {
        // Owner ruling 2026-12-19: Companion / Stream Deck on another PC is local. A LAN OSC sender only reaches the
        // router when the operator opted OSC onto a trusted network, so it is never blocked and can take the lease.
        var surface = new FakeControlSurface();
        var session = ControlSession.For(surface);
        session.Lease.Takeover(Td);
        var osc = new Osc.OscControlRouter(surface);
        var lan = new IPEndPoint(IPAddress.Parse("192.168.1.20"), 9000);
        Assert.True((await osc.RouteAsync(new Osc.OscMessage("/cvp/transport/cut", []), lan))!.Ok);
        Assert.True((await osc.RouteAsync(new Osc.OscMessage("/cvp/control/lease/takeover", []), lan))!.Ok);
        Assert.True(session.Lease.Current!.Local);
    }

    [Fact]
    public async Task ATokenAuthenticatedLanHttpCallerIsLocalOverTheWire()
    {
        // Over a real listener: the bearer-authenticated caller without a client outranks a remote lease holder; the
        // same caller sending a body client is remote and is blocked.
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        session.Lease.Takeover(Td);
        var port = GetFreePort();
        await using var server = new HttpControlServer(surface, new HttpControlServerOptions { ListenPort = port, AuthToken = "s3cret" }, session: session);
        server.Start();
        using var http = new HttpClient { BaseAddress = new Uri($"http://127.0.0.1:{port}/") };
        http.DefaultRequestHeaders.Authorization = new System.Net.Http.Headers.AuthenticationHeaderValue("Bearer", "s3cret");
        // A forwarding header makes a loopback connection non-local unless the token authenticates it.
        http.DefaultRequestHeaders.Add("X-Forwarded-For", "192.168.1.20");
        var asCompanion = await http.PostAsync("invoke", new StringContent(Invoke("transport.cut"), Encoding.UTF8, "application/json"));
        Assert.Equal(HttpStatusCode.OK, asCompanion.StatusCode);
        var asCrew = await http.PostAsync("invoke", new StringContent(Invoke("transport.cut", "r", "inv-td2"), Encoding.UTF8, "application/json"));
        Assert.Equal(HttpStatusCode.Conflict, asCrew.StatusCode);
        var claimsLocal = await http.PostAsync("invoke", new StringContent(Invoke("transport.cut", "r", "local"), Encoding.UTF8, "application/json"));
        Assert.Equal(HttpStatusCode.BadRequest, claimsLocal.StatusCode);
        Assert.Single(surface.Invocations);
    }

    private static readonly HashSet<string> GraphicsExemptAllowList = new(StringComparer.Ordinal)
    {
        "graphics.playIn", "graphics.playOut", "graphics.playOutAll", "graphics.row.toggle", "graphics.row.update", "graphics.show.next",
        "graphics.graphic.toggle", "graphics.lowerThird.toggle", "graphics.lowerThird.set",
    };

    [Fact]
    public void EveryGraphicsExemptionIsOnTheAllowList()
    {
        foreach (var action in ControlActionRegistry.Actions.Where(a => a.Id.StartsWith("graphics.", StringComparison.Ordinal) && !a.ReadOnly && !a.Switcher))
            Assert.True(GraphicsExemptAllowList.Contains(action.Id) || action.ExemptFields is not null, action.Id);
    }

    [Fact]
    public void EveryManifestActionCarriesItsLeaseFlagAndTheLeaseFollowsIt()
    {
        // The manifest is the one source the shell, the gateway (src/access-rules.ts) and the pages (public/access-rules.js) read.
        using var doc = JsonDocument.Parse(File.ReadAllText(RepoPaths.Contract("control.manifest.json")));
        var actions = doc.RootElement.GetProperty("Actions").EnumerateArray().ToList();
        Assert.Equal(ControlActionRegistry.Actions.Count, actions.Count);
        foreach (var action in actions)
        {
            var id = action.GetProperty("Id").GetString()!;
            var switcher = action.GetProperty("Switcher").GetBoolean();
            var readOnly = action.GetProperty("ReadOnly").GetBoolean();
            // An action exempt only for content fields is covered when judged without its arguments (fails closed).
            Assert.Equal(switcher || action.TryGetProperty("ExemptFields", out _), ControlLease.IsSwitcherAction(id));
            Assert.Equal(readOnly, ControlLease.IsReadOnlyAction(id));
            Assert.False(readOnly && switcher, $"{id}: a read is never a switcher action");
        }

        // Semantics, not the implementation: every Take, Preview, scene, transition and output action is covered, nothing that
        // can change the next Take is ever exempt, and a graphics action is exempt only on the short allow-list (third review).
        var readOnlyIds = ControlLease.ReadOnlyActionIds;
        foreach (var action in actions)
        {
            var id = action.GetProperty("Id").GetString()!;
            if (id.StartsWith("graphics.", StringComparison.Ordinal) && !readOnlyIds.Contains(id) && !GraphicsExemptAllowList.Contains(id))
                Assert.True(action.GetProperty("Switcher").GetBoolean() || action.TryGetProperty("ExemptFields", out _), id + ": graphics are covered unless on the exempt allow-list");
            if (id.StartsWith("transport.", StringComparison.Ordinal) || id.StartsWith("scene.", StringComparison.Ordinal) && id != "scene.list" ||
                id.StartsWith("input.", StringComparison.Ordinal) || id.StartsWith("source.", StringComparison.Ordinal) ||
                id.StartsWith("media.", StringComparison.Ordinal) || id.StartsWith("graphics.layout.", StringComparison.Ordinal) && id != "graphics.layout.list" ||
                id.StartsWith("graphics.preview.", StringComparison.Ordinal) || id.StartsWith("graphics.tileNames.", StringComparison.Ordinal) ||
                id.Contains("ties", StringComparison.Ordinal))
                Assert.True(action.GetProperty("Switcher").GetBoolean(), id + " changes the switcher but is exempt");
        }

        // A new action is covered unless marked.
        Assert.True(ControlLease.IsSwitcherAction("graphics.someFutureThing"));
        Assert.True(new ControlAction("x.y", "X", "Y").Switcher);
    }

    [Fact]
    public async Task ReadsAndRefusalsDoNotPublishAFrame()
    {
        var surface = new FakeControlSurface { Handler = (id, _) => id == "transport.take" ? ControlInvokeResult.Fail("no") : ControlInvokeResult.WithData("{}") };
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var frames = 0;
        session.Feed.Published += _ => Interlocked.Increment(ref frames);
        Assert.Equal(0, (await session.InvokeAsync("qa.list", [], Td, "r")).Seq);
        Assert.Equal(0, (await session.InvokeAsync("transport.take", [], Td, "r")).Seq);
        // Deterministic: had either call requested a frame, the next request would get seq 2 (or join pending seq 1
        // only if one was allocated). The first frame ever allocated is 1 and it is published once.
        var first = new TaskCompletionSource<ControlStateFrame>(TaskCreationOptions.RunContinuationsAsynchronously);
        session.Feed.Published += frame => first.TrySetResult(frame);
        Assert.Equal(1, session.Feed.RequestPublish());
        Assert.Equal(1, (await first.Task.WaitAsync(Bound)).Seq);
        Assert.Equal(1, Volatile.Read(ref frames));
    }

    [Fact]
    public async Task AFailedStateReadIsRetriedAndNeverPublishedAsAnOlderState()
    {
        var calls = 0;
        var feed = new ControlStateFeed(_ =>
        {
            if (Interlocked.Increment(ref calls) <= 2) throw new InvalidOperationException("collection modified");
            return Task.FromResult(ControlState.Empty with { MultiviewTileCount = 7 });
        }, TimeSpan.Zero);
        var published = new TaskCompletionSource<ControlStateFrame>();
        var failures = 0;
        feed.ReadFailed += (_, _) => Interlocked.Increment(ref failures);
        feed.Published += frame => published.TrySetResult(frame);
        var seq = feed.RequestPublish();
        var frame = await published.Task.WaitAsync(Bound);
        Assert.Equal(seq, frame.Seq);
        Assert.Equal(7, frame.State.MultiviewTileCount);
        Assert.Equal(2, failures);
    }

    [Fact]
    public async Task TheSessionReadsStateThroughTheSurfacesOwnReader()
    {
        var surface = new ReaderSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        Assert.Equal(42, (await session.GetStateAsync()).MultiviewTileCount);
        Assert.Equal(1, surface.Reads);
        Assert.Equal(0, surface.SyncReads);
    }

    private sealed class ReaderSurface : IControlSurface, IControlStateReader
    {
        public int Reads, SyncReads;
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
            Task.FromResult(ControlInvokeResult.Success);
        public ControlState GetState() { SyncReads++; return ControlState.Empty; }
        public Task<ControlState> ReadStateAsync(CancellationToken cancellationToken = default)
        {
            Reads++;
            return Task.FromResult(ControlState.Empty with { MultiviewTileCount = 42 });
        }
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
    }

    /// <summary>The 2026-12-20 classification (docs/reference/remote-control-api.md "Switcher lease"): anything that changes what
    /// the next Take or Program composition does is covered; overlay play in/out/update, Q&amp;A, authoring and reads are not.</summary>
    [Theory]
    [InlineData("transport.auto", true)]
    [InlineData("transport.cut", true)]
    [InlineData("transport.transition.set", true)]
    [InlineData("transport.ftb.set", true)]
    [InlineData("scene.select", true)]
    [InlineData("scene.route.framing.set", true)]
    [InlineData("scene.tiles.names.set", true)]
    [InlineData("input.preview", true)]
    [InlineData("input.program", true)]
    [InlineData("input.assign", true)]
    [InlineData("media.rundown.take", true)]
    [InlineData("media.rundown.preview", true)]
    [InlineData("zoom.share.cue", true)]
    [InlineData("zoom.speaker.hold", true)]
    [InlineData("tiles.hands.pin", true)]
    [InlineData("multiview.layout.set", true)]
    [InlineData("view.setMode", true)]
    [InlineData("graphics.layout.cue", true)]
    [InlineData("graphics.layout.take", true)]
    [InlineData("graphics.layout.cancel", true)]
    [InlineData("graphics.layout.set", true)]
    [InlineData("graphics.layout.remove", true)]
    [InlineData("graphics.cut.ties", true)]
    [InlineData("graphics.playlist.ties.set", true)]
    [InlineData("graphics.toPreview", true)]
    [InlineData("graphics.preview.clear", true)]
    [InlineData("graphics.preview.remove", true)]
    [InlineData("graphics.show.import", true)]
    [InlineData("graphics.group.trigger", true)]
    [InlineData("graphics.tileNames.person.set", true)]
    [InlineData("graphics.tileNames.fixName", true)]
    [InlineData("graphics.instance.cue", true)]
    [InlineData("graphics.cue.action", true)]
    [InlineData("graphics.automation.configure", true)]
    [InlineData("graphics.automation.control", true)]
    [InlineData("graphics.authority.set", true)]
    [InlineData("graphics.slots.configure", true)]
    [InlineData("graphics.slots.settings.set", true)]
    [InlineData("graphics.playIn", false)]
    [InlineData("graphics.playOut", false)]
    [InlineData("graphics.playOutAll", false)]
    [InlineData("graphics.row.toggle", false)]
    [InlineData("graphics.row.update", false)]
    [InlineData("graphics.show.next", false)]
    [InlineData("graphics.graphic.toggle", false)]
    [InlineData("graphics.lowerThird.toggle", false)]
    [InlineData("graphics.lowerThird.set", false)]
    [InlineData("graphics.caption.set", true)]
    [InlineData("graphics.instance.trigger", true)]
    [InlineData("graphics.program.clear", true)]
    [InlineData("graphics.playlist.row.set", true)]
    [InlineData("graphics.template.install", true)]
    [InlineData("graphics.scoreboard.set", true)]  // judged without its arguments: covered (LeaseRulesTests checks its values)
    [InlineData("graphics.palette.updateOnAir", true)]
    [InlineData("qa.approve", false)]
    [InlineData("qa.in", false)]
    [InlineData("qa.next", false)]
    [InlineData("qa.out", false)]
    [InlineData("ohg.gfx.question.in", false)]
    [InlineData("audio.strip.set", false)]
    [InlineData("audio.monitor.source.set", false)]
    [InlineData("control.lease.takeover", false)]
    [InlineData("scene.list", false)]
    [InlineData("qa.list", false)]
    [InlineData("zoom.speaker.status", false)]
    [InlineData("tiles.hands.state", false)]
    [InlineData("graphics.playlist.list", false)]
    [InlineData("graphics.layout.list", false)]
    [InlineData("graphics.template.list", false)]
    [InlineData("graphics.strip", false)]
    public void SwitcherActionsAreTheContractList(string actionId, bool covered) =>
        Assert.Equal(covered, ControlLease.IsSwitcherAction(actionId));

    [Fact]
    public void AcquireReleaseAndTakeoverFollowTheRules()
    {
        var lease = new ControlLease();
        var changes = 0;
        lease.Changed += (_, _) => changes++;
        Assert.Null(lease.Acquire(Td));
        Assert.Null(lease.Acquire(Td)); // already the caller's
        Assert.Equal(ControlLease.LeaseHeldError, lease.Acquire(Td2));
        Assert.Equal(ControlLease.NotHolderError, lease.Release(Td2));
        lease.Takeover(Td2);
        Assert.Equal("inv-td2", lease.Current!.HolderId);
        Assert.False(lease.Current.Local);
        Assert.Null(lease.Acquire(null)); // the local operator outranks
        Assert.True(lease.Current!.Local);
        Assert.Equal(ControlLease.LeaseHeldError, lease.Refusal("transport.take", Td));
        Assert.Null(lease.Refusal("transport.take", null));
        Assert.Null(lease.Release(null));
        Assert.Null(lease.Current);
        Assert.Null(lease.Release(Td)); // free: no-op success
        Assert.Equal(4, changes);
    }

    [Fact]
    public async Task OscIsTheLocalOperatorAndSharesTheSessionLease()
    {
        var surface = new FakeControlSurface();
        var session = ControlSession.For(surface);
        session.Lease.Takeover(Td);
        var osc = new Osc.OscControlRouter(surface);
        var result = await osc.RouteAsync(new Osc.OscMessage("/cvp/transport/cut", []));
        Assert.True(result!.Ok);
        await osc.RouteAsync(new Osc.OscMessage("/cvp/control/lease/takeover", []));
        Assert.True(session.Lease.Current!.Local);
        Assert.Same(session, ControlSession.For(surface));
    }

    [Fact]
    public async Task StateCarriesTheLease()
    {
        var surface = new FakeControlSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var router = new HttpControlRouter(surface, session: session);
        await router.HandleAsync("POST", "/invoke", Invoke("control.lease.acquire", "a", "inv-td"));
        using var doc = JsonDocument.Parse((await router.HandleAsync("GET", "/state", null)).Body);
        var lease = doc.RootElement.GetProperty("lease");
        Assert.Equal("inv-td", lease.GetProperty("holderId").GetString());
        Assert.Equal("N inv-td", lease.GetProperty("holderName").GetString());
        Assert.Equal("td", lease.GetProperty("role").GetString());
        Assert.False(lease.GetProperty("local").GetBoolean());
    }

    // ---- feed -----------------------------------------------------------------------------------------

    [Fact]
    public async Task FeedPublishesInSeqOrderAndAReplySeqNamesAFrameReadAfterTheEffect()
    {
        var value = 0;
        var feed = new ControlStateFeed(() => ControlState.Empty with { MultiviewTileCount = Volatile.Read(ref value) }, TimeSpan.FromMilliseconds(5));
        var frames = new List<ControlStateFrame>();
        var published = new SemaphoreSlim(0);
        feed.Published += frame => { lock (frames) frames.Add(frame); published.Release(); };
        var replySeqs = new List<(int Value, long Seq)>();
        for (var i = 1; i <= 50; i++)
        {
            Volatile.Write(ref value, i);
            replySeqs.Add((i, feed.RequestPublish()));
            if (i % 7 == 0) await Task.Delay(8);
        }

        // Wait for the frame the LAST reply names, not for the first frame that happens to read the last value: the loop
        // can read value 50 for frame N after the request for 50 was already given frame N+1 (it cleared N's pending slot
        // first, which is the point), so "a frame showed 50" does not mean every reply's frame was published yet. Waiting
        // on the value was this test's race (seen on CI, PR #1470).
        var last = replySeqs[^1].Seq;
        var deadline = DateTime.UtcNow + Bound;
        while (true)
        {
            lock (frames) if (frames.Count > 0 && frames[^1].Seq >= last) break;
            Assert.True(DateTime.UtcNow < deadline, $"frame {last} was never published");
            await published.WaitAsync(TimeSpan.FromMilliseconds(100));
        }

        lock (frames)
        {
            Assert.Equal(frames.Select(f => f.Seq).OrderBy(s => s), frames.Select(f => f.Seq));
            Assert.Equal(frames.Count, frames.Select(f => f.Seq).Distinct().Count());
            foreach (var (v, seq) in replySeqs)
            {
                var frame = frames.Single(f => f.Seq == seq);
                Assert.True(frame.State.MultiviewTileCount >= v, $"frame {seq} read {frame.State.MultiviewTileCount} before effect {v}");
            }
        }
        Assert.True(feed.LastSeq >= last);
    }

    [Fact]
    public async Task AFrameThatReadTheValueBeforeItsSuccessorIsPublishedStillLeavesTheSuccessorToCome()
    {
        // Deterministic form of the race above: the read for frame 1 is held after the loop cleared its pending slot; a
        // request made meanwhile must get frame 2 (never join frame 1), and frame 2 must still be published.
        using var reading = new ManualResetEventSlim(false);
        using var release = new ManualResetEventSlim(false);
        var reads = 0;
        var feed = new ControlStateFeed(() =>
        {
            if (Interlocked.Increment(ref reads) == 1) { reading.Set(); release.Wait(Bound); }
            return ControlState.Empty;
        }, TimeSpan.Zero);
        var seqs = new List<long>();
        var two = new TaskCompletionSource();
        feed.Published += frame => { lock (seqs) seqs.Add(frame.Seq); if (frame.Seq == 2) two.TrySetResult(); };
        Assert.Equal(1, feed.RequestPublish());
        Assert.True(reading.Wait(Bound));
        Assert.Equal(2, feed.RequestPublish());
        release.Set();
        await two.Task.WaitAsync(Bound);
        lock (seqs) Assert.Equal([1L, 2L], seqs);
    }

    [Fact]
    public void FrameJsonIsTypeSeqState()
    {
        using var doc = JsonDocument.Parse(new ControlStateFrame(7, ControlState.Empty with { Recording = true }).ToJson());
        Assert.Equal("state", doc.RootElement.GetProperty("type").GetString());
        Assert.Equal(7, doc.RootElement.GetProperty("seq").GetInt64());
        Assert.True(doc.RootElement.GetProperty("state").GetProperty("recording").GetBoolean());
        Assert.Equal("fade", doc.RootElement.GetProperty("state").GetProperty("transition").GetProperty("type").GetString());
    }

    // ---- request object -----------------------------------------------------------------------------

    [Fact]
    public void RequestObjectTypesAreChecked()
    {
        Assert.True(ControlRequestObject.TryParse(["{\"a\":1.5,\"b\":\"x\",\"c\":true,\"d\":2}"], out var r, out _));
        Assert.True(r.TryDouble("a", out var a, out _)); Assert.Equal(1.5, a);
        Assert.False(r.TryInt("a", out _, out var fraction)); Assert.Equal("a must be a whole number.", fraction);
        Assert.False(r.TryDouble("b", out _, out _));
        Assert.True(r.TryBool("c", out var c, out _)); Assert.True(c);
        Assert.True(r.TryInt("missing", out var missing, out _)); Assert.Null(missing);
        Assert.False(ControlRequestObject.TryParse(["[1]"], out _, out _));
        Assert.True(ControlRequestObject.TryParseOrScalar(["4"], "slot", out var scalar, out _));
        Assert.True(scalar.TryInt("slot", out var slot, out _)); Assert.Equal(4, slot);
        Assert.True(ControlRequestObject.TryParseOrScalar(["aux-1"], "source", out var text, out _));
        Assert.True(text.TryString("source", out var source, out _)); Assert.Equal("aux-1", source);
    }

    // ---- over the wire --------------------------------------------------------------------------------

    private static int GetFreePort()
    {
        var listener = new TcpListener(IPAddress.Loopback, 0);
        listener.Start();
        var port = ((IPEndPoint)listener.LocalEndpoint).Port;
        listener.Stop();
        return port;
    }

    private static async Task<JsonElement> ReceiveAsync(ClientWebSocket ws)
    {
        var buffer = new byte[16384];
        using var cts = new CancellationTokenSource(Bound);
        var sb = new StringBuilder();
        WebSocketReceiveResult result;
        do
        {
            result = await ws.ReceiveAsync(new ArraySegment<byte>(buffer), cts.Token);
            sb.Append(Encoding.UTF8.GetString(buffer, 0, result.Count));
        }
        while (!result.EndOfMessage);
        return JsonDocument.Parse(sb.ToString()).RootElement.Clone();
    }

    [Fact]
    public async Task WsSnapshotOnConnectThenAFrameAtOrAfterTheReplySeq()
    {
        var surface = new FakeControlSurface();
        var port = GetFreePort();
        await using var server = new HttpControlServer(surface, new HttpControlServerOptions { ListenPort = port }, session: new ControlSession(surface));
        server.Start();
        using var ws = new ClientWebSocket();
        await ws.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws/v2"), CancellationToken.None);
        var first = await ReceiveAsync(ws);
        Assert.Equal("state", first.GetProperty("type").GetString());
        var firstSeq = first.GetProperty("seq").GetInt64();

        using var http = new HttpClient { BaseAddress = new Uri($"http://127.0.0.1:{port}/") };
        var reply = await http.PostAsync("invoke", new StringContent(Invoke("control.lease.acquire", "q1", "inv-td"), Encoding.UTF8, "application/json"));
        using var replyDoc = JsonDocument.Parse(await reply.Content.ReadAsStringAsync());
        var seq = replyDoc.RootElement.GetProperty("seq").GetInt64();
        Assert.True(seq > firstSeq);

        JsonElement frame;
        do frame = await ReceiveAsync(ws);
        while (frame.GetProperty("seq").GetInt64() < seq);
        Assert.Equal("inv-td", frame.GetProperty("state").GetProperty("lease").GetProperty("holderId").GetString());
        await ws.CloseAsync(WebSocketCloseStatus.NormalClosure, null, CancellationToken.None);
    }

    private sealed class MeteredSurface : IControlSurface, IControlMeterSource
    {
        public long Revision = 1;
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
            Task.FromResult(ControlInvokeResult.Success);
        public ControlState GetState() => ControlState.Empty;
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
        public ControlMeterReading ReadMeters() => new(
            [new ControlStripMeter("p1", -6.5, -18.25, null, null, null)],
            [new ControlBusMeter("master", null, null, -20.1, -21.3, -23.0, -1.2)],
            Interlocked.Read(ref Revision));
    }

    [Fact]
    public async Task MetersAreSentOnlyWhenTheSourceRevisionMoves()
    {
        var surface = new MeteredSurface();
        var port = GetFreePort();
        await using var server = new HttpControlServer(surface, new HttpControlServerOptions { ListenPort = port, MeterInterval = TimeSpan.FromMilliseconds(10) },
            session: new ControlSession(surface));
        server.Start();
        using var ws = new ClientWebSocket();
        await ws.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws/meters"), CancellationToken.None);
        Assert.Equal(1, (await ReceiveAsync(ws)).GetProperty("seq").GetInt64());
        // Unchanged revision for many ticks: nothing is sent.
        using (var quiet = new CancellationTokenSource(TimeSpan.FromMilliseconds(200)))
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() => ws.ReceiveAsync(new ArraySegment<byte>(new byte[4096]), quiet.Token));
        // The quiet receive was cancelled, which aborts a ClientWebSocket: open a new one for the change.
        using var ws2 = new ClientWebSocket();
        await ws2.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws/meters"), CancellationToken.None);
        Assert.Equal(1, (await ReceiveAsync(ws2)).GetProperty("seq").GetInt64()); // a late joiner gets the current frame
        Interlocked.Exchange(ref surface.Revision, 2);
        Assert.Equal(2, (await ReceiveAsync(ws2)).GetProperty("seq").GetInt64());
    }

    [Fact]
    public async Task WsStaysTheRawStateAndWsV2CarriesTheEnvelope()
    {
        var surface = new FakeControlSurface { State = ControlState.Empty with { ActiveSceneId = "intro" } };
        var port = GetFreePort();
        await using var server = new HttpControlServer(surface, new HttpControlServerOptions { ListenPort = port }, session: new ControlSession(surface));
        server.Start();
        using var raw = new ClientWebSocket();
        await raw.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws"), CancellationToken.None);
        var state = await ReceiveAsync(raw);
        Assert.False(state.TryGetProperty("type", out _));
        Assert.Equal("intro", state.GetProperty("activeSceneId").GetString());
        using var v2 = new ClientWebSocket();
        await v2.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws/v2"), CancellationToken.None);
        var frame = await ReceiveAsync(v2);
        Assert.Equal("state", frame.GetProperty("type").GetString());
        Assert.Equal("intro", frame.GetProperty("state").GetProperty("activeSceneId").GetString());
    }

    [Fact]
    public async Task MetersSocketStreamsNumberedFramesWithNullsForMissingValues()
    {
        var surface = new MeteredSurface();
        var port = GetFreePort();
        await using var server = new HttpControlServer(surface, new HttpControlServerOptions { ListenPort = port }, session: new ControlSession(surface));
        server.Start();
        using var ws = new ClientWebSocket();
        await ws.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws/meters"), CancellationToken.None);
        var a = await ReceiveAsync(ws);
        Interlocked.Exchange(ref surface.Revision, 5);
        var b = await ReceiveAsync(ws);
        Assert.Equal("meters", a.GetProperty("type").GetString());
        Assert.Equal(5, b.GetProperty("seq").GetInt64());
        Assert.True(a.GetProperty("t").GetInt64() > 0);
        var strip = a.GetProperty("strips")[0];
        Assert.Equal("p1", strip.GetProperty("sourceId").GetString());
        Assert.Equal(-18.25, strip.GetProperty("rmsDbfs").GetDouble());
        Assert.Equal(JsonValueKind.Null, strip.GetProperty("lufsM").ValueKind);
        var bus = a.GetProperty("buses")[0];
        Assert.Equal(JsonValueKind.Null, bus.GetProperty("peakDbfs").ValueKind);
        Assert.Equal(-23.0, bus.GetProperty("lufsI").GetDouble());
        await ws.CloseAsync(WebSocketCloseStatus.NormalClosure, null, CancellationToken.None);
    }

    private sealed class ClientAwareSurface : IControlClientAwareSurface
    {
        public List<(string Action, ControlClient? Client)> Calls { get; } = [];
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
            InvokeAsync(actionId, args, null, cancellationToken);
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, ControlClient? client, CancellationToken cancellationToken = default)
        {
            Calls.Add((actionId, client));
            return Task.FromResult(ControlInvokeResult.Success);
        }
        public ControlState GetState() => ControlState.Empty;
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
    }

    // Owner ruling 2026-12-19: audio.monitor.source.set drives the remote monitor bus for a remote client and the local
    // monitor for the local operator, so the surface must learn WHO asked. The session hands it the client (null = local).
    [Fact]
    public async Task ClientAwareSurfaceReceivesTheRequestingClient()
    {
        var surface = new ClientAwareSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        await router.HandleAsync("POST", "/invoke", Invoke("audio.monitor.source.set", requestId: "r1", clientId: "inv-a1", args: "[\"{\\\"source\\\":\\\"pgm\\\"}\"]"));
        await router.HandleAsync("POST", "/invoke", Invoke("audio.monitor.source.set", args: "[\"{\\\"source\\\":\\\"pgm\\\"}\"]"), ControlOrigin.Local);
        Assert.Equal(2, surface.Calls.Count);
        Assert.Equal("inv-a1", surface.Calls[0].Client?.Id);
        Assert.True(surface.Calls[1].Client is null || surface.Calls[1].Client!.IsLocal); // the local operator
        Assert.Equal(ControlRemoteMonitorState.RemoteMonitorBusId, ControlState.Empty.RemoteMonitor.BusId);
        Assert.Equal("pgm", ControlState.Empty.RemoteMonitor.Source);
    }

    // #1538: the audio return buses ride state as audioReturns (read-only remotely); a CVP without them sends [].
    [Fact]
    public void StateCarriesAudioReturns()
    {
        var state = ControlState.Empty with
        {
            AudioReturns = [new ControlAudioReturnState("ret-1", "program-minus", -3, false, ["zoom:7"])]
        };
        using var doc = JsonDocument.Parse(new ControlStateFrame(1, state).ToJson());
        var ret = doc.RootElement.GetProperty("state").GetProperty("audioReturns")[0];
        Assert.Equal("ret-1", ret.GetProperty("busId").GetString());
        Assert.Equal("program-minus", ret.GetProperty("mode").GetString());
        Assert.Equal(-3, ret.GetProperty("levelDb").GetDouble());
        Assert.False(ret.GetProperty("muted").GetBoolean());
        Assert.Equal("zoom:7", ret.GetProperty("exclude")[0].GetString());
        using var empty = JsonDocument.Parse(new ControlStateFrame(2, ControlState.Empty).ToJson());
        Assert.Equal(0, empty.RootElement.GetProperty("state").GetProperty("audioReturns").GetArrayLength());
    }

    // #1538 phase 2: the Zoom feed rides state as zoomFeed (read-only remotely); a CVP without it sends status "off".
    [Fact]
    public void ControlStateCarriesZoomFeed()
    {
        var state = ControlState.Empty with
        {
            ZoomFeed = new ControlZoomFeedState("live", null, "ret-2", 1920, 1080, 30, "receiving", 3, 900)
        };
        using var doc = JsonDocument.Parse(new ControlStateFrame(1, state).ToJson());
        var feed = doc.RootElement.GetProperty("state").GetProperty("zoomFeed");
        Assert.Equal("live", feed.GetProperty("status").GetString());
        Assert.Equal("ret-2", feed.GetProperty("returnBusId").GetString());
        Assert.Equal(1920, feed.GetProperty("sendWidth").GetInt32());
        Assert.Equal(1080, feed.GetProperty("sendHeight").GetInt32());
        Assert.Equal(30, feed.GetProperty("sendFps").GetDouble());
        Assert.Equal("receiving", feed.GetProperty("audioBack").GetString());
        Assert.Equal(3, feed.GetProperty("audioUnderruns").GetInt64());
        Assert.Equal(900, feed.GetProperty("videoSent").GetInt64());

        var error = ControlState.Empty with { ZoomFeed = ControlZoomFeedState.Off with { Status = "error", Error = "Left the meeting." } };
        using var errorDoc = JsonDocument.Parse(new ControlStateFrame(2, error).ToJson());
        Assert.Equal("Left the meeting.", errorDoc.RootElement.GetProperty("state").GetProperty("zoomFeed").GetProperty("error").GetString());

        using var empty = JsonDocument.Parse(new ControlStateFrame(3, ControlState.Empty).ToJson());
        Assert.Equal("off", empty.RootElement.GetProperty("state").GetProperty("zoomFeed").GetProperty("status").GetString());
    }

    // Review item 9: no declaration in IControlSurface.cs carries two stacked summaries.
    [Fact]
    public void ControlSurfaceDocCommentsAreNotStacked()
    {
        string? path = null;
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null && path is null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.Control", "IControlSurface.cs");
            if (File.Exists(candidate)) path = candidate;
        }
        Assert.NotNull(path);
        var text = File.ReadAllText(path!).Replace("\r\n", "\n");
        Assert.DoesNotContain("</summary>\n/// <summary>", text, StringComparison.Ordinal);
    }

    [Fact]
    public void SessionMeterFrameIsNullWithoutAMeterSource() =>
        Assert.Null(new ControlSession(new FakeControlSurface()).ReadMeterFrame());
}
