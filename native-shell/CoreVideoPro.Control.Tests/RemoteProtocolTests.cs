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
    private static readonly ControlClient Td2 = new("inv-td2", "Sam", "td");

    private static string Invoke(string action, string? requestId = null, string? clientId = null, string args = "[]") =>
        "{\"action\":\"" + action + "\",\"args\":" + args +
        (requestId is null ? "" : ",\"requestId\":\"" + requestId + "\"") +
        (clientId is null ? "" : ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N " + clientId + "\",\"role\":\"td\"}") + "}";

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
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Invoke("transport.cut"))).Status); // local
        Assert.Equal(3, surface.Invocations.Count);
    }

    [Theory]
    [InlineData("transport.auto", true)]
    [InlineData("scene.route.framing.set", true)]
    [InlineData("input.preview", true)]
    [InlineData("input.program", true)]
    [InlineData("graphics.playIn", true)]
    [InlineData("qa.in", true)]
    [InlineData("ohg.gfx.question.in", true)]
    [InlineData("audio.strip.set", false)]
    [InlineData("audio.monitor.source.set", false)]
    [InlineData("input.assign", false)]
    [InlineData("scene.list", false)]
    [InlineData("qa.list", false)]
    [InlineData("graphics.playlist.list", false)]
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
        var done = new TaskCompletionSource();
        feed.Published += frame => { lock (frames) { frames.Add(frame); if (frame.State.MultiviewTileCount == 50) done.TrySetResult(); } };
        var replySeqs = new List<(int Value, long Seq)>();
        for (var i = 1; i <= 50; i++)
        {
            Volatile.Write(ref value, i);
            replySeqs.Add((i, feed.RequestPublish()));
            if (i % 7 == 0) await Task.Delay(8);
        }

        await done.Task.WaitAsync(TimeSpan.FromSeconds(5));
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
        Assert.True(feed.LastSeq >= replySeqs[^1].Seq);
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
        using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(3));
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
        await ws.ConnectAsync(new Uri($"ws://127.0.0.1:{port}/ws"), CancellationToken.None);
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
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
            Task.FromResult(ControlInvokeResult.Success);
        public ControlState GetState() => ControlState.Empty;
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
        public ControlMeterReading ReadMeters() => new(
            [new ControlStripMeter("p1", -6.5, -18.25, null, null, null)],
            [new ControlBusMeter("master", null, null, -20.1, -21.3, -23.0, -1.2)]);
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
        var b = await ReceiveAsync(ws);
        Assert.Equal("meters", a.GetProperty("type").GetString());
        Assert.True(b.GetProperty("seq").GetInt64() > a.GetProperty("seq").GetInt64());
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
        await router.HandleAsync("POST", "/invoke", Invoke("audio.monitor.source.set", args: "[\"{\\\"source\\\":\\\"pgm\\\"}\"]"));
        Assert.Equal(2, surface.Calls.Count);
        Assert.Equal("inv-a1", surface.Calls[0].Client?.Id);
        Assert.Null(surface.Calls[1].Client);
        Assert.Equal(ControlRemoteMonitorState.RemoteMonitorBusId, ControlState.Empty.RemoteMonitor.BusId);
        Assert.Equal("pgm", ControlState.Empty.RemoteMonitor.Source);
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
