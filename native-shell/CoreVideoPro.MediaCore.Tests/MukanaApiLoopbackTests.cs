using System.Collections.Concurrent;
using System.Net;
using System.Net.Sockets;
using System.Net.WebSockets;
using System.Text;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The MukanaAPI client against a tiny in-process loopback server that speaks the shapes in ohglobal/MukanaAPI src/server.ts.</summary>
public sealed class MukanaApiLoopbackTests
{
    private static readonly MukanaApiTimings Fast = MukanaApiTimings.Default with {
        Connect = TimeSpan.FromSeconds(2), PollWait = TimeSpan.FromMilliseconds(400), BackoffBase = TimeSpan.FromMilliseconds(50),
        BackoffCap = TimeSpan.FromMilliseconds(200), ProbeInterval = TimeSpan.FromSeconds(30) };

    [Fact]
    public async Task LiveSocketOptsInThenOffersQuestionsClearsAndHands()
    {
        using var server = new Fixture(acceptSockets: true);
        var offers = new ConcurrentQueue<GraphicsFeedQuestion?>();
        using var source = new MukanaQuestionSource(offers.Enqueue, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        Assert.True(MukanaApi.IsApiServer(source.Endpoint!));

        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        // #1625: every opening message, not the first three. The client sends five (subscribes, panelist, registry, then
        // the active-question request); counting three checked the last one before it had arrived on a loaded runner.
        await Until(() => MukanaApi.OpeningMessages.All(server.Received.Contains));
        Assert.Contains(server.Received, m => m.Contains("\"question-cleared\"") && m.Contains("\"subscribe\""));
        Assert.Contains(server.Received, m => m.Contains("\"hands-state-all\"") && m.Contains("\"subscribe\""));
        Assert.Contains(server.Received, m => m.Contains("\"active-question\""));
        await Until(() => source.Status == "Connected to MukanaAPI (live)");

        await Send(socket, """{"type":"response","id":"cvp-active-question","endpoint":"active-question","data":{"active":{"id":"q1","name":"Ann","question":"First?"}}}""");
        await Until(() => offers.LastOrDefault() == new GraphicsFeedQuestion("First?", "from Ann") { Asker = "Ann" });

        await Send(socket, """{"type":"broadcast","event":"hands-state-all","data":{"questionId":"q1","timestamp":"t","panelists":[{"PanelName":"Bob","PanelPIN":5678,"PanelLoc":"Leeds","Status":"r"}]}}""");
        await Until(() => source.Hands?.Panelists.Count == 1);
        Assert.Equal(new MukanaHand("Bob", 5678, "Leeds", MukanaHandStatus.Raised), source.Hands!.Panelists[0]);

        await Send(socket, """{"type":"broadcast","event":"question-changed","data":null}""");
        await Until(() => offers.Count >= 2 && offers.Last() is null);
        source.Close();
        Assert.Null(source.Hands);
    }

    [Fact]
    public async Task RefusedSocketFallsBackToLongPollAndSeesTheClearAtTimeout()
    {
        using var server = new Fixture(acceptSockets: false);
        var replies = new ConcurrentQueue<string>([
            """{"status":"success","changed":true,"data":{"id":"q7","name":"Cy","question":"Polled?"}}""",
            """{"status":"success","changed":false,"data":null}"""]);
        server.Poll = request => replies.TryDequeue(out var body) ? body : """{"status":"success","changed":false,"data":null}""";
        var offers = new ConcurrentQueue<GraphicsFeedQuestion?>();
        using var source = new MukanaQuestionSource(offers.Enqueue, () => { }, Fast);
        source.Open("ws://127.0.0.1:" + server.Root.Port);

        await Until(() => offers.Contains(new GraphicsFeedQuestion("Polled?", "from Cy") { Asker = "Cy" }));
        await Until(() => offers.Last() is null);
        await Until(() => source.Status == "Connected to MukanaAPI (polling)");
        Assert.True(server.SocketAttempts >= 3);
        // The first poll carries no lastId; after q7 the next carries it.
        Assert.DoesNotContain("lastId", server.PollQueries[0]);
        Assert.Contains("lastId=q7", server.PollQueries[1]);
        Assert.Contains("sendUnchanged=true", server.PollQueries[0]);
    }

    [Fact]
    public async Task UnreachableServerSaysSoAndStopIsQuiet()
    {
        var port = FreePort();
        var statuses = new ConcurrentQueue<string>();
        MukanaQuestionSource? source = null;
        source = new MukanaQuestionSource(_ => { }, () => statuses.Enqueue(source!.Status), Fast);
        using (source)
        {
            source.Open($"http://127.0.0.1:{port}");
            await Until(() => statuses.Any(s => s.StartsWith("MukanaAPI unreachable, retrying in ", StringComparison.Ordinal)));
            source.Close();
            Assert.Equal("", source.Status);
            Assert.Null(source.Endpoint);
        }
    }

    [Fact]
    public void ApiServerAddressPersistsAndReloads()
    {
        var folder = Directory.CreateTempSubdirectory();
        try
        {
            var port = FreePort();
            using (var source = new MukanaQuestionSource(_ => { }, () => { }, Fast))
            {
                source.Load(folder.FullName);
                source.Connect($"ws://127.0.0.1:{port}");
                Assert.Equal($"http://127.0.0.1:{port}/", source.Endpoint!.AbsoluteUri);
                Assert.Equal($"MukanaAPI 127.0.0.1:{port}", source.Label);
            }
            using var reopened = new MukanaQuestionSource(_ => { }, () => { }, Fast);
            reopened.Load(folder.FullName);
            Assert.Equal($"http://127.0.0.1:{port}/", reopened.Endpoint!.AbsoluteUri);
            Assert.True(MukanaApi.IsApiServer(reopened.Endpoint));
        }
        finally { folder.Delete(true); }
    }

    [Fact]
    public async Task LiveSocketRequestsPanelistsOnConnect()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Until(() => server.Received.Any(m => m.Contains("\"endpoint\":\"panelist\"")));
        await Send(socket, """{"type":"response","endpoint":"panelist","data":{"panelists":[{"displayName":"Ann","pin":7,"loc":"Leeds","online":true}]}}""");
        await Until(() => source.Panelists.Count == 1);
        Assert.Equal(new MukanaPanelist(7, "Ann", "Leeds", true), source.Panelists[0]);
    }

    [Fact]
    public async Task SocketEndKeepsTheLastHands()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Send(socket, """{"type":"broadcast","event":"hands-state-all","data":{"questionId":"q1","panelists":[{"PanelName":"Bob","PanelPIN":5,"PanelLoc":"","Status":"q"}]}}""");
        await Until(() => source.Hands?.Panelists.Count == 1);
        Assert.True(source.HandsLive);
        Assert.True(source.HandsIncludeRaised);

        await socket.CloseOutputAsync(WebSocketCloseStatus.NormalClosure, "bye", CancellationToken.None);
        await Until(() => !source.HandsLive);
        Assert.Single(source.Hands!.Panelists);
        Assert.Equal("Bob", source.Hands.Panelists[0].Name);
    }

    [Fact]
    public async Task PollingReadsQueuedHandsFromRest()
    {
        using var server = new Fixture(acceptSockets: false);
        server.ActiveHands = """{"status":"success","data":{"questionId":"q1","timestamp":"t","panelists":[{"PanelName":"Cy","PanelPIN":9,"PanelLoc":"","Status":"q"}]}}""";
        server.PanelistBody = """{"status":"success","data":{"panelists":[{"displayName":"Cy","pin":9,"loc":"Hull","online":true}]}}""";
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open("ws://127.0.0.1:" + server.Root.Port);
        await Until(() => source.Hands?.Panelists.Count == 1 && source.Panelists.Count == 1);
        Assert.True(source.HandsLive);
        Assert.False(source.HandsIncludeRaised);
        Assert.Equal(9, source.Hands!.Panelists[0].Pin);
    }

    [Fact]
    public async Task RefreshKeepsKnownHandsAndPanelists()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Send(socket, """{"type":"response","endpoint":"panelist","data":{"panelists":[{"displayName":"Ann","pin":7,"loc":"Leeds","online":true}]}}""");
        await Send(socket, """{"type":"broadcast","event":"hands-state-all","data":{"questionId":"q1","panelists":[{"PanelName":"Bob","PanelPIN":5,"PanelLoc":"","Status":"q"}]}}""");
        await Until(() => source.Hands?.Panelists.Count == 1 && source.Panelists.Count == 1 && source.HandsLive);

        source.Refresh();

        Assert.Single(source.Hands!.Panelists);
        Assert.Single(source.Panelists);
        Assert.False(source.HandsLive);
        Assert.False(source.HandsIncludeRaised);
    }

    [Fact]
    public async Task ChangingTheEndpointClearsHandsAndPanelists()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Send(socket, """{"type":"response","endpoint":"panelist","data":{"panelists":[{"displayName":"Ann","pin":7,"loc":"","online":true}]}}""");
        await Until(() => source.Panelists.Count == 1);
        source.Open($"http://127.0.0.1:{FreePort()}");
        Assert.Null(source.Hands);
        Assert.Empty(source.Panelists);
    }

    private const string RegistryJson = """{"status":"success","data":{"panelists":[{"PanelName":"Bill Davis","PanelPIN":1685,"PanelLoc":"Austin"}]}}""";
    private const string BillReply = """{"type":"response","endpoint":"all-hands","data":{"status":"success","data":{"panelists":[{"PanelName":"Bill Davis","PanelPIN":1685,"PanelLoc":""}]}}}""";

    [Fact]
    public async Task Socket_registry_response_sets_Registry()
    {
        using var server = new Fixture(acceptSockets: true);
        var changes = 0;
        using var source = new MukanaQuestionSource(_ => { }, () => Interlocked.Increment(ref changes), Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Until(() => server.Received.Any(m => m.Contains("\"endpoint\":\"all-hands\"")));
        var before = changes;
        await Send(socket, BillReply);
        await Until(() => source.Registry.Count == 1);
        Assert.True(changes > before);
        Assert.Equal(new MukanaPanelist(1685, "Bill Davis", "", false), source.Registry[0]);
    }

    [Fact]
    public async Task Registry_error_reply_keeps_registry_and_status()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Until(() => source.Status == MukanaApi.LiveStatus);
        await Send(socket, BillReply);
        await Until(() => source.Registry.Count == 1);
        await Send(socket, """{"type":"response","endpoint":"all-hands","error":"boom"}""");
        await Send(socket, """{"type":"response","endpoint":"all-hands","data":{"status":"error"}}""");
        await Send(socket, """{"type":"broadcast","event":"question-changed","data":null}""");
        await Task.Delay(200);
        Assert.Single(source.Registry);
        Assert.Equal(MukanaApi.LiveStatus, source.Status);
    }

    [Fact]
    public async Task Polling_reads_api_all_hands()
    {
        using var server = new Fixture(acceptSockets: false);
        server.RegistryBody = RegistryJson;
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open("ws://127.0.0.1:" + server.Root.Port);
        await Until(() => source.Registry.Count == 1);
        Assert.Equal("Bill Davis", source.Registry[0].Name);
    }

    [Fact]
    public void SetRegistry_identical_rows_raises_no_change()
    {
        var changes = 0;
        using var source = new MukanaQuestionSource(_ => { }, () => changes++, Fast);
        source.SetRegistry(MukanaApi.ParseRegistry(RegistryJson)!);
        source.SetRegistry(MukanaApi.ParseRegistry(RegistryJson)!);
        Assert.Equal(1, changes);
    }

    [Fact]
    public async Task Registry_kept_when_socket_drops()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Send(socket, BillReply);
        await Send(socket, """{"type":"broadcast","event":"hands-state-all","data":{"questionId":"q1","panelists":[{"PanelName":"Bob","PanelPIN":5,"PanelLoc":"","Status":"q"}]}}""");
        await Until(() => source.Registry.Count == 1 && source.HandsLive);
        await socket.CloseOutputAsync(WebSocketCloseStatus.NormalClosure, "bye", CancellationToken.None);
        await Until(() => !source.HandsLive);
        Assert.Single(source.Registry);
    }

    [Fact]
    public async Task Disconnect_clears_registry()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Send(socket, BillReply);
        await Until(() => source.Registry.Count == 1);
        source.Close();
        Assert.Empty(source.Registry);
    }

    [Fact]
    public async Task TryRegistration_prefers_registry_then_online()
    {
        using var server = new Fixture(acceptSockets: true);
        using var source = new MukanaQuestionSource(_ => { }, () => { }, Fast);
        source.Open(server.Root.AbsoluteUri);
        var socket = await server.Socket.Task.WaitAsync(TimeSpan.FromSeconds(10));
        await Send(socket, """{"type":"response","endpoint":"panelist","data":{"panelists":[{"displayName":"B. Davis","pin":1685,"loc":"","online":true},{"displayName":"Ann","pin":77,"loc":"","online":true}]}}""");
        await Send(socket, BillReply);
        await Until(() => source.Registry.Count == 1 && source.Panelists.Count == 2);
        Assert.True(source.TryRegistration(1685, out var bill));
        Assert.Equal("Bill Davis", bill.Name);
        Assert.True(source.TryRegistration(77, out var ann));
        Assert.Equal("Ann", ann.Name);
        Assert.False(source.TryRegistration(9, out _));
    }

    [Fact]
    public void Opening_messages_request_registry() => Assert.Contains(MukanaApi.RegistryRequest, MukanaApi.OpeningMessages);

    private static async Task Send(WebSocket socket, string json) =>
        await socket.SendAsync(Encoding.UTF8.GetBytes(json), WebSocketMessageType.Text, true, CancellationToken.None);

    private static async Task Until(Func<bool> condition)
    {
        var deadline = DateTime.UtcNow + TimeSpan.FromSeconds(15);
        while (!condition())
        {
            if (DateTime.UtcNow > deadline) throw new TimeoutException("Condition not met in 15 s.");
            await Task.Delay(20);
        }
    }

    private static int FreePort()
    {
        var probe = new TcpListener(IPAddress.Loopback, 0);
        probe.Start();
        var port = ((IPEndPoint)probe.LocalEndpoint).Port;
        probe.Stop();
        return port;
    }

    private sealed class Fixture : IDisposable
    {
        private readonly HttpListener _listener = new();
        private readonly CancellationTokenSource _stop = new();
        private readonly bool _acceptSockets;
        public Uri Root { get; }
        public TaskCompletionSource<WebSocket> Socket { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public ConcurrentQueue<string> Received { get; } = new();
        public List<string> PollQueries { get; } = [];
        public int SocketAttempts;
        public string ActiveHands { get; set; } = """{"status":"success","data":{"panelists":[]}}""";
        public string PanelistBody { get; set; } = """{"status":"success","data":{"panelists":[]}}""";
        public string RegistryBody { get; set; } = """{"status":"success","data":{"panelists":[]}}""";
        public Func<HttpListenerRequest, string> Poll { get; set; } = _ => """{"status":"success","changed":false}""";

        public Fixture(bool acceptSockets)
        {
            _acceptSockets = acceptSockets;
            var port = FreePort();
            Root = new Uri($"http://127.0.0.1:{port}/");
            _listener.Prefixes.Add(Root.AbsoluteUri);
            _listener.Start();
            _ = ServeAsync();
        }

        private async Task ServeAsync()
        {
            while (!_stop.IsCancellationRequested)
            {
                HttpListenerContext context;
                try { context = await _listener.GetContextAsync(); }
                catch (Exception ex) when (ex is HttpListenerException or ObjectDisposedException or InvalidOperationException) { return; }
                _ = HandleAsync(context);
            }
        }

        private async Task HandleAsync(HttpListenerContext context)
        {
            try
            {
                if (context.Request.IsWebSocketRequest)
                {
                    Interlocked.Increment(ref SocketAttempts);
                    if (!_acceptSockets) { context.Response.StatusCode = 400; context.Response.Close(); return; }
                    var ws = (await context.AcceptWebSocketAsync(null)).WebSocket;
                    await Send(ws, """{"type":"welcome","message":"Connected to MukanaAPI WebSocket"}""");
                    Socket.TrySetResult(ws);
                    var buffer = new byte[8192];
                    while (ws.State == WebSocketState.Open && !_stop.IsCancellationRequested)
                    {
                        var result = await ws.ReceiveAsync(buffer, _stop.Token);
                        if (result.MessageType == WebSocketMessageType.Close) return;
                        Received.Enqueue(Encoding.UTF8.GetString(buffer, 0, result.Count));
                    }
                    return;
                }
                if (context.Request.Url!.AbsolutePath == "/api/poll/question")
                {
                    lock (PollQueries) PollQueries.Add(context.Request.Url.Query);
                    var body = Encoding.UTF8.GetBytes(Poll(context.Request));
                    await Task.Delay(50);
                    context.Response.ContentType = "application/json";
                    await context.Response.OutputStream.WriteAsync(body);
                    context.Response.Close();
                    return;
                }
                if (context.Request.Url.AbsolutePath is "/api/active-hands" or "/api/panelist" or "/api/all-hands")
                {
                    var body = Encoding.UTF8.GetBytes(context.Request.Url.AbsolutePath switch { "/api/panelist" => PanelistBody, "/api/all-hands" => RegistryBody, _ => ActiveHands });
                    context.Response.ContentType = "application/json";
                    await context.Response.OutputStream.WriteAsync(body);
                    context.Response.Close();
                    return;
                }
                context.Response.StatusCode = 404;
                context.Response.Close();
            }
            catch (Exception ex) when (ex is HttpListenerException or WebSocketException or OperationCanceledException or ObjectDisposedException) { }
        }

        public void Dispose()
        {
            _stop.Cancel();
            try { _listener.Stop(); _listener.Close(); } catch (ObjectDisposedException) { }
        }
    }
}
