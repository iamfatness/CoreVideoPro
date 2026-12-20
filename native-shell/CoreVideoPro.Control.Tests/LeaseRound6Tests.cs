using System.Text.Json;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Sixth review of #1500: targets are resolved only for actions with a graphics target (never audio, reads or control), a
/// resolver failure is an honest retryable refusal, the switcher roles come from the role table, and CVP and the gateway judge every
/// call identically (shared vectors, contracts/lease-vectors.json).</summary>
public sealed class LeaseRound6Tests
{
    private static string Body(string action, string clientId, string role, string args) =>
        "{\"action\":\"" + action + "\",\"args\":" + args + ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"" + role + "\"}}";

    private sealed class TargetSurface : IControlSurface, IControlLeaseTargets
    {
        public List<string> Asked { get; } = new();
        public Func<string, Task<bool>> Drives { get; set; } = _ => Task.FromResult(false);
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default) =>
            Task.FromResult(ControlInvokeResult.Success);
        public Task<bool> TargetDrivesSwitcherAsync(string actionId, IReadOnlyList<object?> boundArgs, CancellationToken cancellationToken)
        {
            lock (Asked) Asked.Add(actionId);
            return Drives(actionId);
        }
        public ControlState GetState() => ControlState.Empty;
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
    }

    [Fact]
    public async Task OnlyActionsWithAGraphicsTargetAreResolved_NeverAudioReadsOrControl()
    {
        var surface = new TargetSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("audio.strip.set", "inv-a1", "a1", "[\"{\\\"sourceId\\\":\\\"s\\\",\\\"faderDb\\\":-6}\"]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.strip", "inv-gfx", "gfx", "[]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "td", "[]"))).Status);
        Assert.Empty(surface.Asked);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "gfx", "[\"guest\"]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("qa.next", "inv-gfx", "gfx", "[]"))).Status);
        Assert.Equal(new[] { "graphics.playIn", "qa.next" }, surface.Asked);
        foreach (var action in ControlActionRegistry.Actions)
        {
            if (action.Id.StartsWith("audio.", StringComparison.Ordinal) || action.Id.StartsWith("control.", StringComparison.Ordinal) || action.ReadOnly)
                Assert.False(action.TargetChecked, action.Id);
            if (action.TargetChecked) Assert.False(action.Switcher, action.Id + ": only an exempt action needs its target checked");
        }
    }

    [Fact]
    public async Task AResolverFailureIsAnHonestRetryableRefusal_NotNeedsSwitcher()
    {
        var surface = new TargetSurface { Drives = _ => throw new InvalidOperationException("UI thread busy") };
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var reply = await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "gfx", "[\"guest\"]"));
        Assert.Equal(503, reply.Status);
        using var doc = JsonDocument.Parse(reply.Body);
        Assert.Equal(ControlLease.TargetUnknownError, doc.RootElement.GetProperty("error").GetString());
    }

    /// <summary>Final review: a resolver failure matters only when the target could change the decision. A TD with the lease free, or
    /// holding it, proceeds; a GFX caller, or anyone while another client holds the lease, gets target-unknown.</summary>
    [Fact]
    public async Task AResolverFailureRefusesOnlyWhenTheTargetCouldChangeTheDecision()
    {
        var surface = new TargetSurface { Drives = _ => throw new InvalidOperationException("UI thread busy") };
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-td", "td", "[\"names\"]"))).Status);  // free
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "td", "[]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-td", "td", "[\"names\"]"))).Status);  // holder
        Assert.Equal(503, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-td2", "td", "[\"names\"]"))).Status);  // held by another
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.release", "inv-td", "td", "[]"))).Status);
        Assert.Equal(503, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "gfx", "[\"names\"]"))).Status); // gfx, free
    }

    [Fact]
    public void TheSwitcherRolesAreTheRoleTablesLeaseRoles()
    {
        using var table = JsonDocument.Parse(File.ReadAllText(Path.Combine(RepoPaths.Root, "services", "remote-gateway", "role-table.json")));
        var expected = table.RootElement.GetProperty("allow").EnumerateObject()
            .Where(role => role.Value.EnumerateArray().Any(rule => rule.GetString() == "control.lease.*"))
            .Select(role => role.Name).OrderBy(n => n, StringComparer.Ordinal);
        Assert.Equal(expected, ControlLease.SwitcherRoles.OrderBy(n => n, StringComparer.Ordinal));
    }

    private static object? Value(JsonElement element) => element.ValueKind switch
    {
        JsonValueKind.String => element.GetString(),
        JsonValueKind.True => true,
        JsonValueKind.False => false,
        JsonValueKind.Number => element.TryGetInt64(out var l) ? l : element.GetDouble(),
        JsonValueKind.Null => null,
        _ => element.GetRawText(),
    };

    [Fact]
    public void CvpJudgesTheSharedVectorsLikeTheGateway()
    {
        using var doc = JsonDocument.Parse(File.ReadAllText(RepoPaths.Contract("lease-vectors.json")));
        foreach (var vector in doc.RootElement.GetProperty("vectors").EnumerateArray())
        {
            var action = vector.GetProperty("action").GetString()!;
            var raw = vector.GetProperty("args").EnumerateArray().Select(Value).ToList();
            // A call CVP cannot bind never runs: covered (the gateway's code says the same).
            var covered = !ControlActionRegistry.TryBind(action, raw, out var bound, out _) ||
                          ControlLease.IsSwitcherAction(action, bound, rawArgCount: raw.Count);
            Assert.True(vector.GetProperty("covered").GetBoolean() == covered, $"{action} {vector.GetProperty("args").GetRawText()}: CVP says covered={covered}");
        }
    }
}
