using System.Text.Json;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Fourth review of #1500: the exemption depends on the target CVP resolves at dispatch, a call without real arguments never
/// earns it, reads and switcher flags come from one catalog lookup, and the native clock requests CVP itself sends are exempt.</summary>
public sealed class LeaseRound4Tests
{
    private static readonly ControlClient Td = new("inv-td", "Lena", "td");
    private static readonly ControlClient Gfx = new("inv-gfx", "Gil", "gfx");

    private static string Body(string action, string clientId, string args) =>
        "{\"action\":\"" + action + "\",\"args\":" + args + ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"gfx\"}}";

    [Fact]
    public void WithoutARealArgumentListNothingEarnsTheExemption()
    {
        var lease = new ControlLease();
        Assert.Null(lease.Acquire(Td));
        Assert.Equal(ControlLease.LeaseHeldError, lease.Refusal("graphics.playIn", Gfx, null));
        Assert.Null(lease.Refusal("graphics.playIn", Gfx, ["guest", "zoom:7"]));
        Assert.Null(lease.Refusal("qa.list", Gfx, null));  // a read is never covered
    }

    /// <summary>The exact bodies GraphicsPlayoutService sends (ClockAsync; SyncGameClockAsync's configure with restore values).</summary>
    [Theory]
    [InlineData("""{"instanceId":"pl-clock","expectedRevision":4,"action":"start","schemaVersion":1,"clientId":"cvp-shell","requestId":"playout-1","coreEpoch":"e1"}""")]
    [InlineData("""{"instanceId":"pl-clock","expectedRevision":4,"action":"reset","schemaVersion":1,"clientId":"cvp-shell","requestId":"playout-2","coreEpoch":"e1"}""")]
    [InlineData("""{"instanceId":"pl-clock","expectedRevision":4,"expectedClockRevision":2,"action":"configure","configuration":{"mode":"countdown","zone":"local","format":"mm:ss","finish":"hold","offsetMinutes":0,"durationSeconds":720,"restoreRemainingSeconds":431.5,"restoreRunning":true},"schemaVersion":1,"clientId":"cvp-shell","requestId":"playout-3","coreEpoch":"e1"}""")]
    public void TheNativeClockRequestsCvpSendsAreExempt(string request) =>
        Assert.False(ControlLease.IsSwitcherAction("graphics.clock.control", [request]));

    [Fact]
    public void ANativeClockRequestWithAnythingMoreIsCovered() =>
        Assert.True(ControlLease.IsSwitcherAction("graphics.clock.control",
            ["""{"instanceId":"pl-clock","expectedRevision":4,"action":"start","slotGroup":"x"}"""]));

    private sealed class TargetSurface : IControlSurface, IControlLeaseTargets
    {
        public List<string> Invoked { get; } = new();
        public Func<string, IReadOnlyList<object?>, bool> Drives { get; set; } = (_, _) => false;
        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default)
        {
            Invoked.Add(actionId);
            return Task.FromResult(ControlInvokeResult.Success);
        }

        public Task<bool> TargetDrivesSwitcherAsync(string actionId, IReadOnlyList<object?> boundArgs, CancellationToken cancellationToken) =>
            Task.FromResult(Drives(actionId, boundArgs));

        public ControlState GetState() => ControlState.Empty;
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
    }

    [Fact]
    public async Task AnExemptCallOnATargetThatDrivesTheSwitcherIsLeaseHeld()
    {
        var surface = new TargetSurface { Drives = (action, args) => action == "graphics.playIn" && args.Count > 0 && (string?)args[0] == "tile-names" };
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "[]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "[\"guest\"]"))).Status);
        var blocked = await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "[\"tile-names\"]"));
        Assert.Equal(409, blocked.Status);
        using (var doc = JsonDocument.Parse(blocked.Body)) Assert.Equal("lease-held", doc.RootElement.GetProperty("error").GetString());
        Assert.Equal(new[] { "graphics.playIn" }, surface.Invoked);

        // The TD (the holder) is never asked about targets: its own lease.
        var td = await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-td", "[\"tile-names\"]"));
        Assert.Equal(200, td.Status);
    }

    [Fact]
    public async Task AProviderReadIsAReadThroughTheSameCatalogLookup()
    {
        var provider = new FakeActionProvider("plugin", OscExposure.Lan, new ControlAction("plugin.status.read", "Read", "Status") { ReadOnly = true });
        var catalog = new ControlCatalog([provider]);
        Assert.True(ControlLease.IsReadOnlyAction("plugin.status.read", catalog));
        Assert.False(ControlLease.IsReadOnlyAction("plugin.status.read"));  // the static registry does not know it
        Assert.False(ControlLease.IsSwitcherAction("plugin.status.read", null, catalog));
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface, catalog, new ControlSession(surface, coalesce: TimeSpan.Zero));
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td", "[]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("plugin.status.read", "inv-gfx", "[]"))).Status);
    }
}
