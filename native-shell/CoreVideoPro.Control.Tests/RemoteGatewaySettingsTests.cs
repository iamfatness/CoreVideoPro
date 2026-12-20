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
/// status line (incl. 4000/4001 hold-down), presence frames, and the controller's start/stop/restart
/// lifecycle against the in-memory fake gateway. The secret must never reach a log line, status text
/// or a frame CVP sends.</summary>
public sealed class RemoteGatewaySettingsTests
{
    private const string Secret = "Sh0w-s3cret/with+chars=";
    private const string OtherSecret = "an0ther-secret-value";

    private static readonly Func<string, string?> NoEnvironment = _ => null;

    /// <summary>One secret per show, like the shell's DPAPI file store.</summary>
    private sealed class MemorySecretStore : IGatewaySecretStore
    {
        private readonly ConcurrentDictionary<string, string> _secrets = new(StringComparer.Ordinal);
        public int Reads;
        public int ReadThreadUi;
        public int? UiThreadId { get; set; }

        public IReadOnlyDictionary<string, string> All => _secrets;

        public string? Read(string showId)
        {
            Interlocked.Increment(ref Reads);
            if (UiThreadId == Environment.CurrentManagedThreadId) Interlocked.Increment(ref ReadThreadUi);
            return _secrets.TryGetValue(showId, out var s) ? s : null;
        }

        public void Write(string showId, string secret) => _secrets[showId] = secret;

        public void Delete(string showId) => _secrets.TryRemove(showId, out _);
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
    public void PartlySetEnvironment_KeepsControl_SaysExactlyWhatIsMissing_WithOneOffPrefix()
    {
        var env = Env("wss://gw.example.test", null, null);
        var r = GatewaySettingsResolver.Resolve(On(), _ => Secret, env);
        Assert.Equal(GatewayConfigSource.Off, r.Source);
        Assert.True(r.EnvironmentInControl);
        Assert.Null(r.Options);
        Assert.Equal("Off — environment variables partly set, missing COREVIDEO_GATEWAY_SHOW, COREVIDEO_GATEWAY_KEY", GatewayStatusText.Line(r, null, false));

        Assert.Equal(
            "COREVIDEO_GATEWAY_URL is set on this PC, so environment variables are in control, but COREVIDEO_GATEWAY_SHOW, COREVIDEO_GATEWAY_KEY are missing and the link stays off. Set the missing ones, or remove it to use the settings below.",
            GatewayStatusText.EnvironmentNote(env));
        Assert.StartsWith("COREVIDEO_GATEWAY_URL, COREVIDEO_GATEWAY_SHOW, COREVIDEO_GATEWAY_KEY are set on this PC, so environment variables are in control.",
            GatewayStatusText.EnvironmentNote(Env("wss://gw.example.test", "s", "k")));
        Assert.Equal("", GatewayStatusText.EnvironmentNote(NoEnvironment));
    }

    [Fact]
    public void BadEnvironmentUrl_HasNoDoubledOffPrefix()
    {
        var r = GatewaySettingsResolver.Resolve(On(), _ => Secret, Env("ws://gw.example.test", "s", "k"));
        var line = GatewayStatusText.Line(r, null, false);
        Assert.StartsWith("Off — COREVIDEO_GATEWAY_URL must use wss://", line);
        Assert.DoesNotContain("off:", line, StringComparison.OrdinalIgnoreCase);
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
    public void ShowIdError_IsTheOneIsValidShowIdReturns()
    {
        Assert.False(GatewaySettingsResolver.IsValidShowId("a!", out var error));
        var r = GatewaySettingsResolver.Resolve(new GatewaySettings(true, null, "a!"), _ => Secret, NoEnvironment);
        Assert.Equal(error, r.Reason);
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
    [InlineData("https://remote.corevideo.io/", "wss://remote.corevideo.io/")]
    [InlineData("wss://gw.example.test:8443", "wss://gw.example.test:8443/")]
    [InlineData("http://127.0.0.1:8787", "ws://127.0.0.1:8787/")]
    [InlineData("http://localhost:8787", "ws://localhost:8787/")]
    public void Url_AcceptsTheSiteAddress_AndPlainHttpOnlyForLoopback(string? url, string expected)
    {
        Assert.True(GatewaySettingsResolver.TryParseUrl(url, out var uri, out var problem), problem.ToString());
        Assert.Equal(GatewayUrlProblem.None, problem);
        Assert.Equal(expected, uri!.ToString());
    }

    [Theory]
    [InlineData("http://remote.corevideo.io", GatewayUrlProblem.PlainTextNotLoopback, "Gateway URL must start with https:// (http:// only for this PC)")]
    [InlineData("ws://gw.example.test", GatewayUrlProblem.PlainTextNotLoopback, "Gateway URL must start with https:// (http:// only for this PC)")]
    [InlineData("ftp://remote.corevideo.io", GatewayUrlProblem.NotAUrl, "Gateway URL must start with https://, e.g. https://remote.corevideo.io")]
    [InlineData("remote.corevideo.io", GatewayUrlProblem.NotAUrl, "Gateway URL must start with https://, e.g. https://remote.corevideo.io")]
    [InlineData("https://remote.corevideo.io/?key=abc", GatewayUrlProblem.HasQueryOrFragment, "Use the site address only, e.g. https://remote.corevideo.io")]
    [InlineData("https://remote.corevideo.io/admin/", GatewayUrlProblem.HasPath, "Use the site address only, e.g. https://remote.corevideo.io")]
    [InlineData("https://remote.corevideo.io/show/office-hours", GatewayUrlProblem.HasPath, "Use the site address only, e.g. https://remote.corevideo.io")]
    public void Url_RefusesWithATypedReason(string url, GatewayUrlProblem expected, string message)
    {
        Assert.False(GatewaySettingsResolver.TryParseUrl(url, out _, out var problem));
        Assert.Equal(expected, problem);
        Assert.Equal(message, GatewaySettingsResolver.UrlMessage(problem));
        var r = GatewaySettingsResolver.Resolve(On(url: url), _ => Secret, NoEnvironment);
        Assert.Null(r.Options);
        Assert.Equal(message, r.Reason);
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

    private static GatewayStatus StatusOf(GatewayLinkState state, GatewayProblem problem, TimeSpan? retry = null, string? error = "detail") =>
        new(state, error, DateTimeOffset.UtcNow, "wss://remote.corevideo.io/show/office-hours/cvp", 1, retry, 0, 0) { Problem = problem };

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
        Assert.Equal("Another CoreVideo Pro took over this show (press Connect to take it back)", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.Replaced), false));
        // Plain language; the raw exception text stays in launch.log.
        Assert.Equal("Couldn't start the gateway link (details in launch.log) — press Connect to retry", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.StartFailed, error: "boom"), false));
    }

    [Fact]
    public void StatusLine_4001_ReadsSecretRejected()
    {
        var r = Resolved();
        Assert.Equal(GatewayProblem.SecretRotated, GatewayClient.ClassifyClose(GatewayCloseCodes.SecretRotated));
        Assert.Equal(GatewayProblem.Replaced, GatewayClient.ClassifyClose(GatewayCloseCodes.Replaced));
        Assert.Equal(GatewayProblem.Unreachable, GatewayClient.ClassifyClose(1006));
        Assert.Equal(GatewayProblem.Unreachable, GatewayClient.ClassifyClose(null));
        Assert.True(GatewayClient.IsHoldDown(GatewayProblem.SecretRotated));
        Assert.True(GatewayClient.IsHoldDown(GatewayProblem.Replaced));
        Assert.True(GatewayClient.IsHoldDown(GatewayProblem.SecretRejected));
        Assert.False(GatewayClient.IsHoldDown(GatewayProblem.ShowNotFound));
        Assert.False(GatewayClient.IsHoldDown(GatewayProblem.Unreachable));
        Assert.Equal("Secret rejected — paste a new one from remote.corevideo.io/admin", GatewayStatusText.Line(r, StatusOf(GatewayLinkState.Error, GatewayProblem.SecretRotated), false));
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
        await controller.Restore(On());
        Assert.False(controller.IsRunning);  // nothing dials before the control surface exists
        Assert.False(controller.CanConnect);

        var first = new FakeGatewayConnection();
        h.Factory.Succeed(first);
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal("Connected", controller.StatusLine);
        Assert.True(controller.HasSecret);
        Assert.True(controller.CanConnect);
        Assert.Equal("Bearer " + Secret, h.Factory.Authorizations.Last());

        // Re-applying identical settings never drops a live link.
        await controller.ApplySettingsAsync(On());
        Assert.Single(h.Created);

        first.Deliver("""{"type":"presence","clients":[{"id":"a","name":"Ana","role":"td"}]}""");
        WaitUntil(() => controller.Presence.Count == 1);
        Assert.Equal("Ana", controller.Presence[0].Name);

        // A new show id: the old link closes, and with no secret for that show the link stays off.
        await controller.ApplySettingsAsync(On("second-show"));
        Assert.True(first.Aborted);
        Assert.False(controller.IsRunning);
        Assert.False(controller.HasSecret);
        Assert.Empty(controller.Presence);
        Assert.Equal("Off — Paste the show secret from the gateway's admin page", controller.StatusLine);

        // Pasting its secret saves it under THAT show, keeps the first show's secret, and dials.
        var second = new FakeGatewayConnection();
        h.Factory.Succeed(second);
        await controller.ReplaceSecretAsync("second-show", "  " + OtherSecret + " ");
        Assert.Equal(OtherSecret, h.Secrets.All["second-show"]);
        Assert.Equal(Secret, h.Secrets.All["office-hours"]);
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
    public async Task Controller_BurstOfToggles_EndsInTheNewestState()
    {
        // Review #1: each change must apply in order, newest last, even when fired back to back
        // without awaiting (the UI does not await).
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        for (var i = 0; i < 20; i++) h.Factory.Succeed(new FakeGatewayConnection());
        await controller.StartAsync(h.Create);

        var pending = new List<Task>();
        for (var i = 0; i < 20; i++) pending.Add(controller.ApplySettingsAsync(On() with { Enabled = i % 2 == 0 }));
        pending.Add(controller.ApplySettingsAsync(On() with { Enabled = false }));
        pending.Add(controller.ApplySettingsAsync(On()));  // newest: on
        await Task.WhenAll(pending);
        Assert.True(controller.Settings.Enabled);
        Assert.True(controller.IsRunning);

        pending.Clear();
        pending.Add(controller.ApplySettingsAsync(On() with { Enabled = false }));
        pending.Add(controller.ApplySettingsAsync(On()));
        pending.Add(controller.ApplySettingsAsync(On() with { Enabled = false }));  // newest: off
        await Task.WhenAll(pending);
        Assert.False(controller.IsRunning);
        Assert.Equal("Off", controller.StatusLine);
    }

    [Fact]
    public async Task Controller_ReplaceSecret_UsesTheShowIdTheOperatorSees_EvenBeforeItIsApplied()
    {
        // Review #2: the secret is saved under the show id passed in, never under the last-applied one.
        var h = new Harness();
        await using var controller = h.Controller();
        await controller.Restore(On("old-show"));
        h.Secrets.Write("old-show", Secret);
        await controller.ReplaceSecretAsync("new-show", OtherSecret);
        Assert.Equal(Secret, h.Secrets.All["old-show"]);
        Assert.Equal(OtherSecret, h.Secrets.All["new-show"]);

        await Assert.ThrowsAsync<InvalidOperationException>(() => controller.ReplaceSecretAsync("", OtherSecret));
        Assert.Equal(2, h.Secrets.All.Count);
    }

    [Fact]
    public async Task Controller_NoSecretStoreReadOnTheCallersThread()
    {
        // Review #7: Restore/Apply record on the caller's thread; the store is read on the pool.
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        h.Secrets.UiThreadId = Environment.CurrentManagedThreadId;
        await using var controller = h.Controller();
        var restore = controller.Restore(On());
        var apply = controller.ApplySettingsAsync(On("second-show"));
        Assert.Equal(0, Volatile.Read(ref h.Secrets.ReadThreadUi));
        await Task.WhenAll(restore, apply);
        Assert.True(Volatile.Read(ref h.Secrets.Reads) >= 1);
        _ = controller.StatusLine;  // a getter never reads the store
        _ = controller.HasSecret;
        var reads = Volatile.Read(ref h.Secrets.Reads);
        _ = controller.StatusLine;
        Assert.Equal(reads, Volatile.Read(ref h.Secrets.Reads));
    }

    [Fact]
    public async Task Controller_FactoryThrows_ShowsLoudError_AndConnectRetries()
    {
        // Review #4.
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        await controller.Restore(On());
        var fail = true;
        await controller.StartAsync(options => fail ? throw new InvalidOperationException("surface gone") : h.Create(options));
        Assert.False(controller.IsRunning);
        Assert.Equal(GatewayProblem.StartFailed, controller.Status?.Problem);
        Assert.Equal("Couldn't start the gateway link (details in launch.log) — press Connect to retry", controller.StatusLine);
        Assert.DoesNotContain("surface gone", controller.StatusLine);
        Assert.Contains(h.Log, l => l.Contains("surface gone"));  // the raw detail is logged
        Assert.True(controller.CanConnect);

        fail = false;
        h.Factory.Succeed(new FakeGatewayConnection());
        await controller.ConnectAsync();
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
    }

    [Theory]
    [InlineData(GatewayCloseCodes.SecretRotated, GatewayProblem.SecretRotated, "Secret rejected — paste a new one from remote.corevideo.io/admin")]
    [InlineData(GatewayCloseCodes.Replaced, GatewayProblem.Replaced, "Another CoreVideo Pro took over this show (press Connect to take it back)")]
    public async Task Controller_4000And4001_HoldTheLinkDown_UntilConnect(int code, GatewayProblem problem, string line)
    {
        // Review #5: no redial (two CVPs would flap forever); Connect takes it back.
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        await controller.Restore(On());
        var link = new FakeGatewayConnection();
        h.Factory.Succeed(link);
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);

        link.CloseFromServer(GatewayCloseCodes.Describe(code, null), code);
        WaitUntil(() => controller.Status?.Problem == problem);
        Assert.Equal(line, controller.StatusLine);
        Thread.Sleep(300);  // several backoff periods of the harness (20 ms): no redial
        Assert.Single(h.Factory.Dialled);
        Assert.Equal(line, controller.StatusLine);
        Assert.True(controller.CanConnect);

        h.Factory.Succeed(new FakeGatewayConnection());
        if (problem == GatewayProblem.SecretRotated) await controller.ReplaceSecretAsync("office-hours", OtherSecret);
        else await controller.ConnectAsync();
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal(2, h.Factory.Dialled.Count);
        Assert.All(h.Log, l => Assert.DoesNotContain(OtherSecret, l));
    }

    [Theory]
    [InlineData(401)]
    [InlineData(403)]
    public async Task Controller_HandshakeSecretRefusal_HoldsTheLinkDown_UntilANewSecret(int status)
    {
        // Verification #4: a refused secret is not redialled forever.
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        await controller.Restore(On());
        h.Factory.Fail(new GatewayHandshakeRejectedException(status));
        await controller.StartAsync(h.Create);
        WaitUntil(() => controller.Status?.Problem == GatewayProblem.SecretRejected);
        Thread.Sleep(300);  // many harness backoff periods (20 ms)
        Assert.Single(h.Factory.Dialled);
        Assert.Equal("Secret rejected — paste a new one from remote.corevideo.io/admin", controller.StatusLine);
        Assert.Null(controller.Status!.NextRetryIn);

        h.Factory.Succeed(new FakeGatewayConnection());
        await controller.ReplaceSecretAsync("office-hours", OtherSecret);
        WaitUntil(() => controller.Status?.State == GatewayLinkState.Connected);
        Assert.Equal(2, h.Factory.Dialled.Count);
    }

    [Fact]
    public async Task Controller_QueuedSecretSaves_LatestWins()
    {
        // Verification #5: two saves queued back to back can never leave the older one stored.
        var h = new Harness();
        await using var controller = h.Controller();
        await controller.Restore(On());
        var saves = new List<Task>();
        for (var i = 0; i < 25; i++) saves.Add(controller.ReplaceSecretAsync("office-hours", "secret-" + i.ToString("D2")));
        await Task.WhenAll(saves);
        Assert.Equal("secret-24", h.Secrets.All["office-hours"]);
    }

    [Fact]
    public async Task Controller_CompleteSettingsWithoutAControlSurface_IsNeverABareOff()
    {
        // Verification #1: toggle on + complete settings but not started says why.
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller();
        await controller.Restore(On());
        Assert.Equal("Not connected — waiting for CoreVideo Pro's control service to start", controller.StatusLine);

        controller.ReportUnavailable("CoreVideo Pro's control service did not start (details in launch.log)");
        Assert.Equal("Not connected — CoreVideo Pro's control service did not start (details in launch.log)", controller.StatusLine);

        // Toggle off is a plain Off; Disconnect is its own line.
        await controller.ApplySettingsAsync(On() with { Enabled = false });
        Assert.Equal("Off", controller.StatusLine);
        await controller.ApplySettingsAsync(On());
        await controller.DisconnectAsync();
        Assert.Equal("Off — disconnected (press Connect)", controller.StatusLine);
    }

    [Theory]
    [InlineData("", false)]
    [InlineData("ab", false)]
    [InlineData("bad id!", false)]
    [InlineData("office-hours", true)]
    public void SecretBox_AcceptsAPasteOnlyWithAValidShowId(string show, bool expected) =>
        Assert.Equal(expected, GatewaySettingsResolver.CanPasteSecret(show));

    [Fact]
    public async Task Controller_EnvironmentInControl_IgnoresSettingsAndSecretStore()
    {
        var h = new Harness();
        h.Secrets.Write("office-hours", Secret);
        await using var controller = h.Controller(Env("wss://gw.example.test", "env-show", "env-key"));
        await controller.Restore(new GatewaySettings(false, null, "office-hours"));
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
        await controller.Restore(On());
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
        await controller.Restore(On(url: $"http://127.0.0.1:{port}"));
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
