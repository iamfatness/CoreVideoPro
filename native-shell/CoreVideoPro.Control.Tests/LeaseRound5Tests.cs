using System.Text.Json;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Fifth review of #1500: the target rule holds whether or not the lease is held (a role that cannot hold the switcher never
/// runs a target-covered call), it is decided on one lease snapshot, cancellation stays cancellation, and the native clock is values only.</summary>
public sealed class LeaseRound5Tests
{
    private static string Body(string action, string clientId, string role, string args) =>
        "{\"action\":\"" + action + "\",\"args\":" + args + ",\"client\":{\"id\":\"" + clientId + "\",\"name\":\"N\",\"role\":\"" + role + "\"}}";

    private sealed class TargetSurface : IControlSurface, IControlLeaseTargets
    {
        public int Asked;
        public List<string> Invoked { get; } = new();
        public Func<string, IReadOnlyList<object?>, CancellationToken, Task<bool>> Drives { get; set; } =
            (action, args, _) => Task.FromResult(args.Count > 0 && (string?)args[0] == "tile-names");

        public Task<ControlInvokeResult> InvokeAsync(string actionId, IReadOnlyList<object?> args, CancellationToken cancellationToken = default)
        {
            Invoked.Add(actionId);
            return Task.FromResult(ControlInvokeResult.Success);
        }

        public Task<bool> TargetDrivesSwitcherAsync(string actionId, IReadOnlyList<object?> boundArgs, CancellationToken cancellationToken)
        {
            Interlocked.Increment(ref Asked);
            return Drives(actionId, boundArgs, cancellationToken);
        }

        public ControlState GetState() => ControlState.Empty;
        public event EventHandler<ControlState>? StateChanged { add { } remove { } }
    }

    private static string ErrorOf(string body)
    {
        using var doc = JsonDocument.Parse(body);
        return doc.RootElement.GetProperty("error").GetString()!;
    }

    [Fact]
    public async Task ARoleThatCannotHoldTheSwitcherNeverRunsATargetCoveredCall_EvenWithTheLeaseFree()
    {
        var surface = new TargetSurface();
        var router = new HttpControlRouter(surface, session: new ControlSession(surface, coalesce: TimeSpan.Zero));
        var gfx = await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "gfx", "[\"tile-names\"]"));
        Assert.Equal(409, gfx.Status);
        Assert.Equal(ControlLease.NeedsSwitcherError, ErrorOf(gfx.Body));
        Assert.Equal(1, surface.Asked);  // asked although nobody holds the lease
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-gfx", "gfx", "[\"guest\"]"))).Status);
        // A TD follows the lease as usual: free, it runs; held by another, lease-held.
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-td", "td", "[\"tile-names\"]"))).Status);
        Assert.Equal(200, (await router.HandleAsync("POST", "/invoke", Body("control.lease.acquire", "inv-td2", "td", "[]"))).Status);
        var td = await router.HandleAsync("POST", "/invoke", Body("graphics.playIn", "inv-td", "td", "[\"tile-names\"]"));
        Assert.Equal(ControlLease.LeaseHeldError, ErrorOf(td.Body));
        Assert.Equal(new[] { "graphics.playIn", "graphics.playIn" }, surface.Invoked);
    }

    [Fact]
    public async Task TheDecisionUsesTheLeaseSnapshotTakenBeforeTheTargetCheck()
    {
        var surface = new TargetSurface();
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        var holder = new ControlClient("inv-td", "Lena", "td");
        var other = new ControlClient("inv-td2", "Sam", "td");
        Assert.Null(session.Lease.Acquire(holder));
        // The lease is released while the target is being resolved: the call is judged on the snapshot (held by another).
        surface.Drives = (_, _, _) => { session.Lease.Release(holder); return Task.FromResult(true); };
        var reply = await session.InvokeAsync("graphics.playIn", ["tile-names"], other);
        Assert.Equal(ControlLease.LeaseHeldError, reply.Result.Error);
    }

    [Fact]
    public async Task CancellationDuringTheTargetCheckIsCancellation_NotLeaseHeld()
    {
        var surface = new TargetSurface { Drives = (_, _, token) => Task.FromCanceled<bool>(new CancellationToken(true)) };
        var session = new ControlSession(surface, coalesce: TimeSpan.Zero);
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
            session.InvokeAsync("graphics.playIn", ["tile-names"], new ControlClient("inv-gfx", "Gil", "gfx")));
    }

    [Fact]
    public void TheNativeClockIsValuesOnly_ConfigureIsCovered()
    {
        Assert.False(ControlLease.IsSwitcherAction("graphics.clock.control",
            ["""{"instanceId":"pl-clock","expectedRevision":4,"action":"start","schemaVersion":1,"clientId":"cvp-shell","requestId":"playout-1","coreEpoch":"e1"}"""]));
        Assert.True(ControlLease.IsSwitcherAction("graphics.clock.control",
            ["""{"instanceId":"pl-clock","expectedRevision":4,"expectedClockRevision":2,"action":"configure","configuration":{"mode":"countdown","zone":"local","format":"mm:ss","finish":"hold","offsetMinutes":0,"durationSeconds":720,"restoreRemainingSeconds":431.5,"restoreRunning":true},"schemaVersion":1,"clientId":"cvp-shell","requestId":"playout-3","coreEpoch":"e1"}"""]));
    }
}
