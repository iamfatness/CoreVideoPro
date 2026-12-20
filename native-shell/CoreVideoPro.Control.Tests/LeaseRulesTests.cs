using System.Text.Json;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Second review of #1500: lease coverage that depends on the arguments, one copy of the reads, the
/// invariants for audio and the lease actions, and CVP advertising its lease rules so an older CVP behind a newer
/// gateway keeps the old behaviour.</summary>
public sealed class LeaseRulesTests
{
    private static object?[] Request(string json) => [json];

    // Third review: allow-lists fail closed. graphics.instance.update is exempt only when every field it carries is a content field
    // (the instance, its revision, target program, and the template's data values); anything else, known or not, covers the call.
    [Theory]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","fields":{"name":"Ana"}}""", false)]
    [InlineData("graphics.instance.update", """{"schemaVersion":1,"requestId":"r","clientId":"c","coreEpoch":"e","instanceId":"i1","expectedRevision":1,"target":"program","fields":{"name":"Ana"}}""", false)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"cue","fields":{"name":"Ana"}}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","sceneIds":["a"]}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","slot":"lower"}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","slotGroup":"g"}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","tile":{"sourceId":"s"}}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","stack":true}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","somethingNew":1}""", true)]
    [InlineData("graphics.instance.update", "not json", true)]
    // Every row save is covered: a row carries scene ties, slot and auto-out, and a save replaces the whole row.
    [InlineData("graphics.playlist.row.set", """{"id":"r","kind":"title","name":"Title","fields":{"title":"Hi"}}""", true)]
    [InlineData("graphics.playlist.row.set", """{"id":"r","kind":"guest","sceneTies":{"mode":"only"},"playOutAfterMs":0}""", true)]
    [InlineData("graphics.instance.create", """{"templateId":"t","templateVersion":"1","fields":{}}""", true)]
    [InlineData("graphics.instance.trigger", """{"instanceId":"i1","expectedRevision":1,"action":"show"}""", true)]
    public void JsonActionsAreExemptOnlyForContentFields(string action, string request, bool covered) =>
        Assert.Equal(covered, ControlLease.IsSwitcherAction(action, Request(request)));

    // Owner ruling 2026-12-20: scoreboard and clocks are GFX's too, values only. Each allowed call, and the same call with anything
    // more (an extra argument or field, configure, an unknown action value), which is covered.
    [Theory]
    [InlineData("graphics.scoreboard.set", new object?[] { "score", 2L, 1L, "Q3" }, 4, false)]
    [InlineData("graphics.scoreboard.set", new object?[] { "score", 2L, 1L, "Q3" }, 5, true)]
    [InlineData("graphics.playlist.clock", new object?[] { "clock", "start" }, 2, false)]
    [InlineData("graphics.playlist.clock", new object?[] { "clock", "pause" }, 2, false)]
    [InlineData("graphics.playlist.clock", new object?[] { "clock", "reset" }, 2, false)]
    [InlineData("graphics.playlist.clock", new object?[] { "clock", "show" }, 2, true)]
    [InlineData("graphics.playlist.clock", new object?[] { "clock", "start" }, 3, true)]
    [InlineData("graphics.playlist.clock.sync", new object?[] { "clock", 60000L, true }, 3, false)]
    [InlineData("graphics.playlist.clock.sync", new object?[] { "clock", 60000L, true }, 4, true)]
    public void ScoreboardAndClockValuesAreExemptAndNothingMore(string action, object?[] bound, int rawArgCount, bool covered) =>
        Assert.Equal(covered, ControlLease.IsSwitcherAction(action, bound, rawArgCount: rawArgCount));

    [Theory]
    [InlineData("""{"schemaVersion":1,"requestId":"r","clientId":"c","coreEpoch":"e","action":"start","expectedClockRevision":3}""", false)]
    [InlineData("""{"schemaVersion":1,"requestId":"r","action":"pause","expectedClockRevision":3}""", false)]
    [InlineData("""{"schemaVersion":1,"requestId":"r","action":"resume"}""", false)]
    [InlineData("""{"schemaVersion":1,"requestId":"r","action":"reset"}""", false)]
    [InlineData("""{"schemaVersion":1,"requestId":"r","action":"configure","expectedClockRevision":3,"configuration":{"mode":"countdown"}}""", false)]  // clock values (round 4: what SyncGameClockAsync sends)
    [InlineData("""{"schemaVersion":1,"requestId":"r","action":"start","somethingNew":1}""", true)]
    public void TheNativeClockTransportAndValuesAreOutsideTheLease(string request, bool covered) =>
        Assert.Equal(covered, ControlLease.IsSwitcherAction("graphics.clock.control", Request(request)));

    [Fact]
    public async Task OverHttpAnExtraArgumentCoversAnExemptPositionalCall()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        string Body(string action, string clientId, string args) =>
            "{\"action\":\"" + action + "\",\"args\":" + args + ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"gfx\"}}";
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "[]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.scoreboard.set", "inv-gfx", "[\"score\",2,1,\"Q3\"]"))).Status);
        Assert.Equal(409, (await router.HandleAsync("POST", "/invoke", Body("graphics.scoreboard.set", "inv-gfx", "[\"score\",2,1,\"Q3\",\"extra\"]"))).Status);
    }

    // The exact calls the TD/GFX page sends for lower thirds and Q&A are exempt; positional authoring is covered.
    [Theory]
    [InlineData("graphics.playIn", new object?[] { "guest", "zoom:7" }, false)]
    [InlineData("graphics.playOut", new object?[] { "guest", "zoom:7", null }, false)]
    [InlineData("qa.in", new object?[] { "{\"id\":7}" }, false)]
    [InlineData("qa.next", new object?[] { }, false)]
    [InlineData("qa.out", new object?[] { }, false)]
    [InlineData("qa.approve", new object?[] { "{\"id\":7}" }, false)]
    [InlineData("graphics.cue.create", new object?[] { "lower-third", "1" }, true)]
    [InlineData("graphics.playlist.slot.set", new object?[] { "guest", "lower", false }, true)]
    public void ThePagesCallsAreExemptAndAuthoringIsNot(string action, object?[] args, bool covered) =>
        Assert.Equal(covered, ControlLease.IsSwitcherAction(action, args));

    [Fact]
    public async Task TheSessionAppliesTheArgumentRuleToARemoteClientWhileAnotherHoldsTheLease()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        string Body(string action, string clientId, string args) =>
            "{\"action\":\"" + action + "\",\"args\":" + args + ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"gfx\"}}";
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "[]"))).Status);
        var plain = await router.HandleAsync("POST", "/invoke",
            Body("graphics.instance.update", "inv-gfx", "[" + JsonSerializer.Serialize("""{"instanceId":"i1","expectedRevision":1,"target":"program","fields":{"name":"Ana"}}""") + "]"));
        Assert.Equal(200, plain.Status);
        var cue = await router.HandleAsync("POST", "/invoke",
            Body("graphics.instance.update", "inv-gfx", "[" + JsonSerializer.Serialize("""{"instanceId":"i1","expectedRevision":1,"target":"cue"}""") + "]"));
        Assert.Equal(409, cue.Status);
    }

    [Fact]
    public void AudioAndTheLeaseActionsAreNeverSwitcherActions_AndEveryReadIsARegistryRead()
    {
        foreach (var action in ControlActionRegistry.Actions)
        {
            if (action.Id.StartsWith("audio.", StringComparison.Ordinal) || action.Id.StartsWith("control.lease.", StringComparison.Ordinal))
                Assert.False(action.Switcher, action.Id + ": the A1 desk and the lease itself are outside the lease");
            if (action.ReadOnly) Assert.False(ControlLease.IsSwitcherAction(action.Id), action.Id);
        }

        // One copy of the reads: the registry's ReadOnly flag.
        Assert.Equal(ControlActionRegistry.Actions.Where(a => a.ReadOnly).Select(a => a.Id).OrderBy(i => i, StringComparer.Ordinal),
            ControlLease.ReadOnlyActionIds.OrderBy(i => i, StringComparer.Ordinal));
        Assert.All(ControlLease.ReadOnlyActionIds, id => Assert.True(ControlActionRegistry.Contains(id), id));
        Assert.Contains("graphics.strip", ControlLease.ReadOnlyActionIds);
    }

    [Fact]
    public void TheManifestCarriesTheContentAllowList()
    {
        using var doc = JsonDocument.Parse(File.ReadAllText(RepoPaths.Contract("control.manifest.json")));
        var actions = doc.RootElement.GetProperty("Actions").EnumerateArray().ToList();
        Assert.DoesNotContain(actions, a => a.TryGetProperty("SwitcherWhen", out _));
        var update = actions.Single(a => a.GetProperty("Id").GetString() == "graphics.instance.update");
        var fields = update.GetProperty("ExemptFields").EnumerateArray().ToList();
        Assert.Equal("request", update.GetProperty("ExemptParam").GetString());
        Assert.Contains(fields, f => f.GetProperty("Name").GetString() == "fields" && !f.TryGetProperty("Values", out _));
        Assert.Contains(fields, f => f.GetProperty("Name").GetString() == "target" &&
                                     f.GetProperty("Values").EnumerateArray().Select(v => v.GetString()).SequenceEqual(new[] { "program" }));
        Assert.DoesNotContain(fields, f => f.GetProperty("Name").GetString() is "slot" or "sceneIds" or "style");
    }

    /// <summary>Provider actions are classified by the same lookup the manifest uses (the catalog), so the manifest and enforcement
    /// can never disagree.</summary>
    [Fact]
    public async Task ProviderActionsAreClassifiedLikeTheManifest()
    {
        var provider = new FakeActionProvider("plugin", OscExposure.Lan,
            new ControlAction("plugin.overlay.show", "Show", "Overlay") { Switcher = false },
            new ControlAction("plugin.take", "Take", "Cut"));
        var catalog = new ControlCatalog([provider]);
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, catalog, new ControlSession(surface, coalesce: TimeSpan.Zero));
        string Body(string action, string clientId) =>
            "{\"action\":\"" + action + "\",\"args\":[],\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"gfx\"}}";
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td"))).Status);
        var manifest = ControlManifest.Build(catalog: catalog).Actions.ToDictionary(a => a.Id);
        Assert.False(manifest["plugin.overlay.show"].Switcher);
        Assert.True(manifest["plugin.take"].Switcher);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("plugin.overlay.show", "inv-gfx"))).Status);
        Assert.Equal(409, (await router.HandleAsync("POST", "/invoke", Body("plugin.take", "inv-gfx"))).Status);
    }

    [Fact]
    public async Task CvpAdvertisesItsLeaseRulesInEveryState()
    {
        var session = new ControlSession(new FakeControlSurface());
        Assert.Equal(ControlLease.RulesVersion, (await session.GetStateAsync()).LeaseRules);
        Assert.Equal(2, ControlLease.RulesVersion);
    }
}
