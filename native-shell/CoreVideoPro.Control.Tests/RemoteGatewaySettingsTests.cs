using System.Collections.Concurrent;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Settings > Remote: precedence (environment over settings), URL and show id rules, the
/// status line (incl. 4001), presence frames, and the controller's start/stop/restart lifecycle
/// against the in-memory fake gateway. The secret must never reach a log line or status text.</summary>
public sealed class RemoteGatewaySettingsTests
{
    private const string Secret = "Sh0w-s3cret/with+chars=";
    private const string OtherSecret = "an0ther-secret-value";

    private static readonly Func<string, string?> NoEnvironment = _ => null;

    private sealed class MemorySecretStore : IGatewaySecretStore
    {
        public string? Show { get; private set; }
        public string? Value { get; private set; }
        public int Writes { get; private set; }

        public string? Read(string showId) => Show == showId ? Value : null;

        public void Write(string showId, string secret)
        {
            Show = showId;
            Value = secret;
            Writes++;
        }

        public void Delete()
        {
            Show = null;
            Value = null;
        }
    }

    private static Func<string, string?> Env(string? url, string? show, string? key) => name => name switch
    {
        GatewayClientOptions.UrlVariable => url,
        GatewayClientOptions.ShowVariable => show,
        GatewayClientOptions.KeyVariable => key,
        _ => null
    };

    private static GatewaySettings On(string show = "office-hours", string? url = "https://remote.corevideo.io") => new(true, url, show);

    // ---- precedence ----

    [Fact]
    public void Settings_DriveTheLink_WhenNoEnvironmentVariableIsSet()
    {
        var r = GatewaySettingsResolver.Resolve(On(), show => show == "office-hours" ? Secret : null, NoEnvironment);
        Assert.Equal(GatewayConfigSource.Settings, r.Source);
        Assert.False(r.EnvironmentInControl);
        Assert.Equal("wss://remote.corevideo.io/show/office-hours/cvp", r.Options!.DisplayUri);
        Assert.Equal("Bearer " + Secret, r.Options.AuthorizationHeader);
    }

    [Fact]
    public void Environment_OverridesSettings_EvenWhenTheToggleIsOff()
    {
        var env = Env("wss://gw.example.test", "env-show", "env-key");
        var r = GatewaySettingsResolver.Resolve(new GatewaySettings(false, "https://remote.corevideo.io", "office-hours"), _ => Secret, env);
        Assert.Equal(GatewayConfigSource.Environment, r.Source);
        Assert.True(r.EnvironmentInControl);
        Assert.Equal("wss://gw.example.test/show/env-show/cvp", r.Options!.DisplayUri);
        Assert.Equal("Bearer env-key", r.Options.AuthorizationHeader);
    }

    [Fact]
    public void PartlySetEnvironment_KeepsControl_AndTurnsTheLinkOffLoudly()
    {
        // One stray variable must not silently fall back to the settings: it is an operator mistake.
        var r = GatewaySettingsResolver.Resolve(On(), _ => Secret, Env("wss://gw.example.test", null, null));
        Assert.Equal(GatewayConfigSource.Off, r.Source);
        Assert.True(r.EnvironmentInControl);
        Assert.Null(r.Options);
        Assert.Contains("COREVIDEO_GATEWAY_SHOW", r.Reason);
        Assert.StartsWith("Off — ", GatewayStatusText.Line(r, null, false));
    }

    [Theory]
    [InlineData(false, "office-hours", true, "Allow remote crew is off")]
    [InlineData(true, "", true, "Enter the Show ID")]
    [InlineData(true, "a!", true, "Show ID is 3 to 64")]
    [InlineData(true, "office-hours", false, "Paste the show secret")]
    public void Settings_StayOff_UntilComplete(bool enabled, string show, bool secretSaved, string reason)
    {
        var r = GatewaySettingsResolver.Resolve(new GatewaySettings(enabled, null, show), _ => secretSaved ? Secret : null, NoEnvironment);
        Assert.Equal(GatewayConfigSource.Off, r.Source);
        Assert.Null(r.Options);
        Assert.StartsWith(reason, r.Reason);
    }

    [Fact]
    public void SecretSavedForAnotherShow_IsNeverSent()
    {
        var store = new MemorySecretStore();
        store.Write("show-a", Secret);
        var r = GatewaySettingsResolver.Resolve(On("show-b"), store.Read, NoEnvironment);
        Assert.Null(r.Options);
        Assert.StartsWith("Paste the show secret", r.Reason);
    }

    // ---- URL rule ----

    [Theory]
    [InlineData(null, "wss://remote.corevideo.io/")]
    [InlineData("", "wss://remote.corevideo.io/")]
    [InlineData("https://remote.corevideo.io", "wss://remote.corevideo.io/")]
    [InlineData("wss://gw.example.test:8443", "wss://gw.example.test:8443/")]
    [InlineData("http://127.0.0.1:8787", "ws://127.0.0.1:8787/")]
    [InlineData("http://localhost:8787", "ws://localhost:8787/")]
    public void Url_AcceptsHttps_AndPlainHttpOnlyForLoopback(string? url, string expected)
    {
        Assert.True(GatewaySettingsResolver.TryParseUrl(url, out var uri, out var error), error);
        Assert.Equal(expected, uri!.ToString().TrimEnd('/') + "/");
    }

    [Theory]
    [InlineData("http://remote.corevideo.io")]
    [InlineData("ws://gw.example.test")]
    [InlineData("ftp://remote.corevideo.io")]
    [InlineData("remote.corevideo.io")]
    [InlineData("https://remote.corevideo.io/?key=abc")]
    public void Url_RejectsPlainTextOrQuery(string url)
    {
        Assert.False(GatewaySettingsResolver.TryParseUrl(url, out _, out var error));
        Assert.StartsWith("Gateway URL must", error);
    }

    [Fact]
    public void WebOrigin_IsTheHttpsSite()
    {
        GatewaySettingsResolver.TryParseUrl("https://remote.corevideo.io", out var uri, out _);
        Assert.Equal("https://remote.corevideo.io", GatewaySettingsResolver.WebOrigin(uri));
        Assert.Equal("https://remote.corevideo.io", GatewaySettingsResolver.WebOrigin(null));
    }

    // ---- status line ----

    private static GatewayResolution Resolved() =>
        GatewaySettingsResolver.Resolve(On(), _ => Secret, NoEnvironment);

    private static GatewayStatus StatusOf(GatewayLinkState state, GatewayProblem problem, TimeSpan? retry = null) =>
        new(state, "detail", DateTimeOffset.UtcNow, "wss://remote.corevideo.io/show/office-hours/cvp", 1, retry, 0, 0) { Problem = problem };

    [Fact]
    public void StatusLine_MapsEveryState()
    {
        var r = Resolved();
        Assert.Equal("Off", GatewayStatusText.Line(GatewaySettingsResolver.Resolve(GatewaySettings.Default, _ => null, NoEnvironment), null, false));
        Assert.Equal("Off", GatewayStatusText.Line(r, null, false));
        Assert.Equal("Off — disconnected (press Connect)", GatewayStatusText.Line(r, null, true));
        Assert.Equal("Connecting", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Connecting, GatewayProblem.None), false));
        Assert.Equal("Connected", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Connected, GatewayProblem.None), false));
        Assert.Equal("Can't reach gateway (retrying in 4 s)", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.Unreachable, TimeSpan.FromSeconds(4)), false));
        Assert.Equal("Secret rejected — paste a new one from remote.corevideo.io/admin", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.SecretRejected), false));
        Assert.Equal("Show not found — check the Show ID", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.ShowNotFound), false));
        Assert.StartsWith("Another CoreVideo Pro connected", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.Replaced), false));
    }

    [Fact]
    public void StatusLine_4001_ReadsSecretRejected_AndStaysThatWayWhileRedialling()
    {
        var r = Resolved();
        Assert.Equal(GatewayProblem.SecretRotated, GatewayClient.ClassifyClose(GatewayCloseCodes.SecretRotated));
        Assert.Equal(GatewayProblem.Replaced, GatewayClient.ClassifyClose(GatewayCloseCodes.Replaced));
        Assert.Equal(GatewayProblem.Unreachable, GatewayClient.ClassifyClose(1006));
        Assert.Equal(GatewayProblem.Unreachable, GatewayClient.ClassifyClose(null));
        var expected = "Secret rejected — paste a new one from remote.corevideo.io/admin";
        Assert.Equal(expected, GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.SecretRotated), false));
        // The redial in between (Connecting) keeps the problem, so the line does not flicker.
        Assert.Equal(expected, GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Connecting, GatewayProblem.SecretRotated), false));
    }

    [Fact]
    public void ConnectFailures_AreClassifiedByHttpStatus()
    {
        Assert.Equal(GatewayProblem.SecretRejected, GatewayClient.ClassifyConnectFailure(new GatewayHandshakeRejectedException(401)));
        Assert.Equal(GatewayProblem.SecretRejected, GatewayClient.ClassifyConnectFailure(new GatewayHandshakeRejectedException(403)));
        Assert.Equal(GatewayProblem.ShowNotFound, GatewayClient.ClassifyConnectFailure(new GatewayHandshakeRejectedException(404)));
        Assert.Equal(GatewayProblem.Unreachable, GatewayClient.ClassifyConnectFailure(new GatewayHandshakeRejectedException(502)));
        Assert.Equal(GatewayProblem.Unreachable, GatewayClient.ClassifyConnectFailure(new HttpRequestException("dns")));
    }

    // ---- presence ----

    [Fact]
    public void Presence_ParsesNameAndRole_SkipsBadEntries()
    {
        using var doc = JsonDocument.Parse("""
            {"type":"presence","clients":[
              {"id":"acc-1","name":" Ana ","role":"td"},
              {"name":"Ben","role":"a1"},
              {"name":"","role":"gfx"},
              {"name":"NoRole"},
              42
            ]}
            """);
        var list = GatewayClient.ParsePresence(doc.RootElement);
        Assert.Equal(new[] { new GatewayPresenceClient("acc-1", "Ana", "td"), new GatewayPresenceClient(null, "Ben", "a1") }, list);
    }

    // ---- controller lifecycle against the fake gateway ----

    private sealed class Harness
    {
        public FakeGatewayConnectionFactory Factory { get; } = new();
        public MemorySecretStore Secrets { get; } = new();
        public ConcurrentQueue<string> Log { get; } = new();
        public List<GatewayClient> Created { get; } = new();
        public FakeControlSurface Surface { get; } = new();

        public RemoteGatewayController Controller(Func<string, string?>? env = null) =>
            new(Secrets, Log.Enqueue, env ?? NoEnvironment);

        public GatewayClient Create(GatewayClientOptions options)
        {
            var session = new ControlSession(Surface);
            var client = new GatewayClient(
                options,
                new RouterGatewayInvoker(new HttpControlRouter(Surface, null, session)),
                new SessionStateSource(session),
                null,
                Log.Enqueue,
                Factory,
                (wait, token) => Task.Delay(TimeSpan.FromMilliseconds(20), token),
                () => 0.5);
            lock (Created) Created.Add(client);
            return client;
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
    public async Task Controller_ConnectsFromSettings_RestartsOnShowAndSecretChange_AndDisconnects()
    {
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        controller.Restore(On());
        Assert.False(controller.IsRunning);  // nothing dials before the control surface exists

        var first = new FakeGatewayConnection();
        h.Factory.Succeed(first);
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal("Connected", controller.StatusLine);
        Assert.True(controller.HasSecret);
        Assert.Equal("Bearer " + Secret, h.Factory.Authorizations.Last());

        // Re-applying identical settings never drops a live link.
        await controller.ApplySettingsAsync(On());
        Assert.Single(h.Created);

        // Presence frames show up on the controller.
        first.Deliver("""{"type":"presence","clients":[{"id":"a","name":"Ana","role":"td"}]}""");
        WaitUntil(() => controller.Presence.Count == 1);
        Assert.Equal("Ana", controller.Presence[0].Name);

        // A new show id: the old link closes, and with no secret for that show the link stays off.
        await controller.ApplySettingsAsync(On("second-show"));
        Assert.True(first.Aborted);
        Assert.False(controller.IsRunning);
        Assert.False(controller.HasSecret);
        Assert.Empty(controller.Presence);
        Assert.StartsWith("Off — Paste the show secret", controller.StatusLine);

        // Pasting its secret saves it to the store (not the settings) and dials.
        var second = new FakeGatewayConnection();
        h.Factory.Succeed(second);
        await controller.ReplaceSecretAsync("  " + OtherSecret + " ");
        Assert.Equal(("second-show", OtherSecret), (h.Secrets.Show, h.Secrets.Value));
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal("wss://remote.corevideo.io/show/second-show/cvp", h.Factory.Dialled.Last().ToString());
        Assert.Equal("Bearer " + OtherSecret, h.Factory.Authorizations.Last());
        Assert.Equal(2, h.Created.Count);

        // Disconnect holds the link down; Connect redials.
        await controller.DisconnectAsync();
        Assert.True(second.Aborted);
        Assert.False(controller.IsRunning);
        Assert.Equal("Off — disconnected (press Connect)", controller.StatusLine);

        var third = new FakeGatewayConnection();
        h.Factory.Succeed(third);
        await controller.ConnectAsync();
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);

        // Toggle off: stops.
        await controller.ApplySettingsAsync(On("second-show") with { Enabled = false });
        Assert.True(third.Aborted);
        Assert.Equal("Off", controller.StatusLine);

        await controller.StopAsync();
        // Nothing CVP sent up the link (state snapshots = what /state serves) carries a secret.
        foreach (var link in new[] { first, second, third })
        {
            Assert.All(link.Sent, frame => Assert.DoesNotContain(Secret, frame));
            Assert.All(link.Sent, frame => Assert.DoesNotContain(OtherSecret, frame));
        }

        Assert.DoesNotContain(Secret, controller.StatusLine);
        Assert.All(h.Log, line => Assert.DoesNotContain(Secret, line));
        Assert.All(h.Log, line => Assert.DoesNotContain(OtherSecret, line));
    }

    [Fact]
    public async Task Controller_SecretRotated4001_ReadsSecretRejected_ThenRecoversOnReplace()
    {
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        controller.Restore(On());
        var link = new FakeGatewayConnection();
        h.Factory.Succeed(link);
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);

        link.CloseFromServer(GatewayCloseCodes.Describe(GatewayCloseCodes.SecretRotated, "secret-rotated"), GatewayCloseCodes.SecretRotated);
        WaitUntil(() => controller.Status?.Problem == GatewayProblem.SecretRotated);
        Assert.Equal("Secret rejected — paste a new one from remote.corevideo.io/admin", controller.StatusLine);

        var fresh = new FakeGatewayConnection();
        h.Factory.Succeed(fresh);
        await controller.ReplaceSecretAsync(OtherSecret);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal("Bearer " + OtherSecret, h.Factory.Authorizations.Last());
        Assert.All(h.Log, line => Assert.DoesNotContain(OtherSecret, line));
    }

    [Fact]
    public async Task Controller_EnvironmentInControl_IgnoresSettingsAndSecretStore()
    {
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller(Env("wss://gw.example.test", "env-show", "env-key"));
        controller.Restore(new GatewaySettings(false, null, "office-hours"));
        Assert.True(controller.EnvironmentInControl);
        h.Factory.Succeed(new FakeGatewayConnection());
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal("wss://gw.example.test/show/env-show/cvp", h.Factory.Dialled.Single().ToString());
        Assert.Equal("Bearer env-key", h.Factory.Authorizations.Single());
        Assert.Contains(h.Log, line => line.Contains("starting from environment variables"));
    }

    [Fact]
    public async Task Controller_DisposeStopsTheClient()
    {
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        var controller = h.Controller();
        controller.Restore(On());
        var link = new FakeGatewayConnection();
        h.Factory.Succeed(link);
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        await controller.DisposeAsync();
        Assert.True(link.Aborted);
        Assert.False(controller.IsRunning);
    }

    // ---- a real ClientWebSocket against a loopback server that refuses the handshake ----

    [Theory]
    [InlineData(401, GatewayProblem.SecretRejected, "Secret rejected — paste a new one from 127.0.0.1:{port}/admin")]
    [InlineData(404, GatewayProblem.ShowNotFound, "Show not found — check the Show ID")]
    public async Task RealSocket_HandshakeRefusal_IsClassified(int httpStatus, GatewayProblem problem, string line)
    {
        var port = GetFreePort();
        using var listener = new HttpListener();
        listener.Prefixes.Add($"http://127.0.0.1:{port}/");
        listener.Start();
        using var stop = new CancellationTokenSource();
        var server = Task.Run(async () =>
        {
            while (!stop.IsCancellationRequested)
            {
                HttpListenerContext context;
                try { context = await listener.GetContextAsync().WaitAsync(stop.Token); }
                catch { return; }
                context.Response.StatusCode = httpStatus;
                context.Response.Close();
            }
        });

        var secrets = new MemorySecretStore();
        secrets.Write("office-hours", Secret);
        var log = new ConcurrentQueue<string>();
        var controller = new RemoteGatewayController(secrets, log.Enqueue, NoEnvironment);
        controller.Restore(On(url: $"http://127.0.0.1:{port}"));
        await controller.StartAsync(options => GatewayClient.Create(new FakeControlSurface(), null, options, log.Enqueue));
        WaitUntil(() => controller.Status?.Problem == problem, 10000);
        Assert.Equal(line.Replace("{port}", port.ToString()), controller.StatusLine);
        await controller.DisposeAsync();
        stop.Cancel();
        await server;
        Assert.All(log, l => Assert.DoesNotContain(Secret, l));
    }

    private static int GetFreePort()
    {
        var listener = new TcpListener(IPAddress.Loopback, 0);
        listener.Start();
        var port = ((IPEndPoint)listener.LocalEndpoint).Port;
        listener.Stop();
        return port;
    }
}
