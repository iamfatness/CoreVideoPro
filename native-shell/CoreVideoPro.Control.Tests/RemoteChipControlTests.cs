using System.Collections.Concurrent;
using System.Net;
using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Gateway;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>The control-layer half of the Studio REMOTE chip (owner-approved mockup 2026-12-24): presence with pages and how a
/// person joined, Release on one person's row, the ring of the last remote actions, and Revoke over the gateway's show-secret
/// invite API.</summary>
public sealed class RemoteChipControlTests
{
    private const string Secret = "Sh0w-s3cret/with+chars=";

    // ---- presence: pages and via ----

    [Fact]
    public void Presence_CarriesPagesAndHowThePersonJoined()
    {
        using var doc = JsonDocument.Parse("""
            {"type":"presence","clients":[
              {"id":"inv-1","name":"Sam","role":"td","pages":3,"via":"invite"},
              {"id":"acc-1","name":"Ana","role":"gfx","pages":1,"via":"account"},
              {"id":"x","name":"Old","role":"a1"},
              {"id":"y","name":"Odd","role":"a2","pages":-4,"via":"sso"},
              {"id":"z","name":"Big","role":"a2","pages":1e9,"via":7}
            ]}
            """);
        var list = GatewayClient.ParsePresence(doc.RootElement);
        Assert.Equal(new[]
        {
            new GatewayPresenceClient("inv-1", "Sam", "td", 3, "invite"),
            new GatewayPresenceClient("acc-1", "Ana", "gfx", 1, "account"),
            new GatewayPresenceClient("x", "Old", "a1"),
            new GatewayPresenceClient("y", "Odd", "a2", 1, null),
            new GatewayPresenceClient("z", "Big", "a2", 999, null),
        }, list);
        Assert.True(list[0].IsInvite);
        Assert.False(list[1].IsInvite);
        Assert.False(list[2].IsInvite); // an older gateway does not say: never offered as revocable
        Assert.False(new GatewayPresenceClient(null, "NoId", "td", 1, "invite").IsInvite);
    }

    // ---- Release on one row ----

    [Fact]
    public void ReleaseHolder_ClearsOnlyTheNamedHolder()
    {
        var lease = new ControlLease();
        var changes = 0;
        lease.Changed += (_, _) => changes++;
        var sam = new ControlClient("inv-1", "Sam", "td");
        var eve = new ControlClient("acc-2", "Eve", "eic");

        Assert.False(lease.ReleaseHolder("inv-1")); // free: nothing to do, no change event
        Assert.Null(lease.Acquire(sam));
        Assert.Equal(1, changes);

        Assert.False(lease.ReleaseHolder("acc-2")); // a press aimed at someone who does not hold it
        Assert.Equal("inv-1", lease.Current?.HolderId);

        Assert.Null(lease.Takeover(eve));
        Assert.False(lease.ReleaseHolder("inv-1")); // the lease moved on: the old row's Release leaves Eve's lease alone
        Assert.Equal("acc-2", lease.Current?.HolderId);

        Assert.True(lease.ReleaseHolder("acc-2"));
        Assert.Null(lease.Current);
        Assert.Equal(3, changes);
        Assert.False(lease.ReleaseHolder(""));
    }

    // ---- LAST REMOTE ACTIONS ----

    [Fact]
    public void RemoteActionLog_KeepsTheNewestFirstAndSkipsTheLocalOperator()
    {
        var log = new ControlRemoteActionLog(capacity: 3);
        var raised = 0;
        log.Changed += (_, _) => raised++;
        var td = new ControlClient("inv-1", "Sam", "td");
        var t0 = new DateTimeOffset(2026, 12, 24, 17, 0, 0, TimeSpan.Zero);

        Assert.False(log.Record(null, "transport.take", "Take", t0));
        Assert.False(log.Record(ControlClient.Local, "transport.take", "Take", t0));
        Assert.False(log.Record(ControlClient.Anonymous("http", "192.168.1.20"), "transport.take", "Take", t0));
        Assert.Empty(log.Recent());
        Assert.Equal(0, raised);

        for (var i = 1; i <= 5; i++) Assert.True(log.Record(td, "scene.select", $"Select scene · {i}", t0.AddSeconds(i)));
        Assert.Equal(5, raised);
        var recent = log.Recent();
        Assert.Equal(new[] { "Select scene · 5", "Select scene · 4", "Select scene · 3" }, recent.Select(a => a.Label));
        Assert.Equal(t0.AddSeconds(5), recent[0].At);
        Assert.Equal("td", recent[0].Role);
        Assert.Equal("inv-1", recent[0].ClientId);
        Assert.Equal(new[] { "Select scene · 5", "Select scene · 4" }, log.Recent(2).Select(a => a.Label));

        Assert.True(log.Record(td, "transport.take", "  ", t0));
        Assert.Equal("transport.take", log.Recent(1)[0].Label); // a blank label falls back to the action id
    }

    [Fact]
    public void RemoteActionLog_ARepeatedActionWithinTwoSecondsUpdatesTheNewestEntry()
    {
        var log = new ControlRemoteActionLog();
        var a1 = new ControlClient("inv-2", "Pat", "a1");
        var td = new ControlClient("inv-1", "Sam", "td");
        var t0 = new DateTimeOffset(2026, 12, 24, 17, 0, 0, TimeSpan.Zero);

        for (var i = 0; i < 20; i++) log.Record(a1, "audio.strip.volume", "Set strip volume", t0.AddMilliseconds(100 * i)); // a fader drag
        var drag = Assert.Single(log.Recent());
        Assert.Equal(t0.AddMilliseconds(1900), drag.At);

        log.Record(td, "audio.strip.volume", "Set strip volume", t0.AddSeconds(2)); // someone else: its own line
        log.Record(a1, "audio.strip.volume", "Set strip volume", t0.AddSeconds(6)); // later: a new line
        Assert.Equal(new[] { "inv-2", "inv-1", "inv-2" }, log.Recent().Select(a => a.ClientId));
    }

    // ---- Revoke ----

    private sealed class RecordingHandler(HttpStatusCode status) : HttpMessageHandler
    {
        public ConcurrentQueue<HttpRequestMessage> Requests { get; } = new();
        public bool Throw { get; init; }

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
        {
            Requests.Enqueue(request);
            if (Throw) throw new HttpRequestException("unreachable");
            return Task.FromResult(new HttpResponseMessage(status) { Content = new StringContent("{}") });
        }
    }

    private sealed class NoSecrets : IGatewaySecretStore
    {
        public string? Read(string showId) => null;
        public void Write(string showId, string secret) { }
        public void Delete(string showId) { }
    }

    private static Func<string, string?> Env(string url) => name => name switch
    {
        GatewayClientOptions.UrlVariable => url,
        GatewayClientOptions.ShowVariable => "office-hours",
        GatewayClientOptions.KeyVariable => Secret,
        _ => null
    };

    [Fact]
    public void RevokeUri_IsTheShowSecretInviteRouteUnderTheGatewayBase()
    {
        var plain = new GatewayClientOptions(new Uri("wss://remote.corevideo.io"), "office-hours", Secret);
        Assert.Equal("https://remote.corevideo.io/show/office-hours/invites/inv%2F1", GatewayInviteRevoke.BuildUri(plain, "inv/1").AbsoluteUri);
        var prefixed = new GatewayClientOptions(new Uri("wss://example.test:8443/gw"), "office-hours", Secret);
        Assert.Equal("https://example.test:8443/gw/show/office-hours/invites/abc", GatewayInviteRevoke.BuildUri(prefixed, " abc ").AbsoluteUri);
        var loopback = new GatewayClientOptions(new Uri("ws://127.0.0.1:8787"), "office-hours", Secret);
        Assert.Equal("http://127.0.0.1:8787/show/office-hours/invites/abc", GatewayInviteRevoke.BuildUri(loopback, "abc").AbsoluteUri);
    }

    [Theory]
    [InlineData(HttpStatusCode.OK, GatewayRevokeOutcome.Revoked)]
    [InlineData(HttpStatusCode.NotFound, GatewayRevokeOutcome.NotFound)]
    [InlineData(HttpStatusCode.Unauthorized, GatewayRevokeOutcome.Unauthorized)]
    [InlineData(HttpStatusCode.InternalServerError, GatewayRevokeOutcome.Failed)]
    public async Task RevokeInvite_SendsOneDeleteWithTheShowSecretAndMapsTheAnswer(HttpStatusCode status, GatewayRevokeOutcome expected)
    {
        var handler = new RecordingHandler(status);
        var log = new ConcurrentQueue<string>();
        await using var controller = new RemoteGatewayController(new NoSecrets(), log.Enqueue, Env("https://remote.corevideo.io"), handler);
        await controller.Restore(GatewaySettings.Default);

        Assert.Equal(expected, await controller.RevokeInviteAsync("inv-1"));
        var request = Assert.Single(handler.Requests);
        Assert.Equal(HttpMethod.Delete, request.Method);
        Assert.Equal("https://remote.corevideo.io/show/office-hours/invites/inv-1", request.RequestUri!.AbsoluteUri);
        Assert.Equal("Bearer", request.Headers.Authorization?.Scheme);
        Assert.Equal(Secret, request.Headers.Authorization?.Parameter);
        Assert.DoesNotContain(log, line => line.Contains(Secret, StringComparison.Ordinal));
        Assert.Contains(log, line => line.Contains("revoke invite inv-1", StringComparison.Ordinal));
    }

    [Fact]
    public async Task RevokeInvite_WithRemoteOffSendsNothing_AndAnUnreachableGatewayIsAFailureNotAThrow()
    {
        var handler = new RecordingHandler(HttpStatusCode.OK);
        await using (var off = new RemoteGatewayController(new NoSecrets(), null, _ => null, handler))
        {
            await off.Restore(GatewaySettings.Default);
            Assert.Equal(GatewayRevokeOutcome.NotConfigured, await off.RevokeInviteAsync("inv-1"));
            Assert.Empty(handler.Requests);
        }

        var down = new RecordingHandler(HttpStatusCode.OK) { Throw = true };
        await using var controller = new RemoteGatewayController(new NoSecrets(), null, Env("https://remote.corevideo.io"), down);
        await controller.Restore(GatewaySettings.Default);
        Assert.Equal(GatewayRevokeOutcome.NotConfigured, await controller.RevokeInviteAsync("  "));
        Assert.Equal(GatewayRevokeOutcome.Failed, await controller.RevokeInviteAsync("inv-1"));
    }
}
