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

    [Theory]
    // A plain overlay update or show is outside the lease...
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","fields":{"name":"Ana"}}""", false)]
    [InlineData("graphics.instance.trigger", """{"instanceId":"i1","expectedRevision":1,"action":"show"}""", false)]
    [InlineData("graphics.instance.create", """{"templateId":"t","templateVersion":"1","fields":{}}""", false)]
    [InlineData("graphics.playlist.row.set", """{"id":"r","kind":"title","name":"Title","fields":{}}""", false)]
    // ...the same action with Preview, cue or scene-tie arguments changes the next Take: covered.
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"cue"}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","sceneIds":["a"]}""", true)]
    [InlineData("graphics.instance.update", """{"instanceId":"i1","expectedRevision":1,"target":"program","followScene":true}""", true)]
    [InlineData("graphics.instance.trigger", """{"instanceId":"i1","expectedRevision":1,"action":"show","target":"cue"}""", true)]
    [InlineData("graphics.instance.trigger", """{"instanceId":"i1","expectedRevision":1,"action":"uncue"}""", true)]
    [InlineData("graphics.instance.trigger", """{"instanceId":"i1","expectedRevision":1,"action":"hide","cueOwner":"x"}""", true)]
    [InlineData("graphics.instance.create", """{"templateId":"t","templateVersion":"1","scope":"scene","sceneId":"s"}""", true)]
    [InlineData("graphics.instance.create", """{"templateId":"t","templateVersion":"1","tieOrder":2}""", true)]
    [InlineData("graphics.instance.create", """{"templateId":"t","templateVersion":"1","exceptSceneIds":["b"]}""", true)]
    [InlineData("graphics.playlist.row.set", """{"id":"r","kind":"guest","followSources":true}""", true)]
    [InlineData("graphics.playlist.row.set", """{"id":"r","kind":"guest","slot":"lower"}""", true)]
    [InlineData("graphics.playlist.row.set", """{"id":"r","kind":"guest","playOutAfterMs":8000}""", true)]
    // Arguments CVP cannot read are covered, never waved through.
    [InlineData("graphics.instance.update", "not json", true)]
    public void CoverageThatDependsOnTheArgumentsIsCheckedBothWays(string action, string request, bool covered) =>
        Assert.Equal(covered, ControlLease.IsSwitcherAction(action, Request(request)));

    [Fact]
    public async Task TheSessionAppliesTheArgumentRuleToARemoteClientWhileAnotherHoldsTheLease()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        string Body(string action, string clientId, string args) =>
            "{\"action\":\"" + action + "\",\"args\":" + args + ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"gfx\"}}";
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "[]"))).Status);
        var plain = await router.HandleAsync("POST", "/invoke",
            Body("graphics.instance.update", "inv-gfx", "[" + JsonSerializer.Serialize("""{"instanceId":"i1","expectedRevision":1,"target":"program"}""") + "]"));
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
    public void TheManifestCarriesTheArgumentRules()
    {
        using var doc = JsonDocument.Parse(File.ReadAllText(RepoPaths.Contract("control.manifest.json")));
        var update = doc.RootElement.GetProperty("Actions").EnumerateArray().Single(a => a.GetProperty("Id").GetString() == "graphics.instance.update");
        Assert.False(update.GetProperty("Switcher").GetBoolean());
        var rules = update.GetProperty("SwitcherWhen").EnumerateArray().ToList();
        Assert.Contains(rules, r => r.GetProperty("Param").GetString() == "request" && r.GetProperty("Field").GetString() == "target" &&
                                    r.GetProperty("Values").EnumerateArray().Select(v => v.GetString()).SequenceEqual(new[] { "cue" }));
        Assert.Contains(rules, r => r.GetProperty("Field").GetString() == "tieOrder" && !r.TryGetProperty("Values", out _));
    }

    [Fact]
    public async Task CvpAdvertisesItsLeaseRulesInEveryState()
    {
        var session = new ControlSession(new FakeControlSurface());
        Assert.Equal(ControlLease.RulesVersion, (await session.GetStateAsync()).LeaseRules);
        Assert.Equal(2, ControlLease.RulesVersion);
    }
}
