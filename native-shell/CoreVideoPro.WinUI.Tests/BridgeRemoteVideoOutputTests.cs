using CoreVideoPro.Control.Gateway;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The shell's adapter from the gateway connector to the core's
/// <c>set-remote-video-output</c> and <c>compositor.remoteVideoOutput</c>.</summary>
public sealed class BridgeRemoteVideoOutputTests
{
    private static RemoteVideoRequest Enable() => RemoteVideoRequest.Parse(
        System.Text.Json.JsonDocument.Parse("""{"type":"video","enabled":true,"whipUrl":"https://remote.corevideo.io/show/demo/whip","bearerToken":"tok-1","fps":30,"videoKbps":4000,"tracks":["multiview"]}""").RootElement,
        new Uri("wss://remote.corevideo.io/"), out _, out _)!;

    private static readonly object Owner = new();

    private sealed record Sent(bool Enabled, string? Url, string? Token, int Fps, int Kbps, string[] Tracks);

    [Fact]
    public async Task Enable_PassesEveryFieldToTheCore_AndTakesTheAnsweredStatus()
    {
        var sent = new List<Sent>();
        var output = new BridgeRemoteVideoOutput((enabled, url, token, fps, kbps, tracks, _) =>
        {
            sent.Add(new Sent(enabled, url, token, fps, kbps, tracks.ToArray()));
            return Task.FromResult(new RemoteVideoOutputAck(true, null, null, new NativeRemoteVideoOutputState { State = "starting", Enabled = true }));
        }, () => true);
        var changes = new List<RemoteVideoStatus>();
        output.StatusChanged += changes.Add;

        var result = await output.ApplyAsync(Enable(), Owner, CancellationToken.None);
        Assert.True(result.Accepted);
        var s = Assert.Single(sent);
        Assert.Equal((true, "https://remote.corevideo.io/show/demo/whip", "tok-1", 30, 4000), (s.Enabled, s.Url, s.Token, s.Fps, s.Kbps));
        Assert.Equal(new[] { "multiview" }, s.Tracks);
        Assert.Equal("starting", output.Status.State);
        Assert.Equal("starting", Assert.Single(changes).State);

        await output.ApplyAsync(RemoteVideoRequest.Disable, Owner, CancellationToken.None);
        Assert.False(sent[1].Enabled);
        Assert.Null(sent[1].Token);
    }

    [Fact]
    public async Task CoreRefusalAndCoreNotRunning_AreReturned_NotThrown()
    {
        var output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) =>
            Task.FromResult(new RemoteVideoOutputAck(false, "invalid-bitrate", "out of range", null)), () => true);
        var refused = await output.ApplyAsync(Enable(), Owner, CancellationToken.None);
        Assert.False(refused.Accepted);
        Assert.Equal("invalid-bitrate", refused.Reason);

        var throwing = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) =>
            throw new InvalidOperationException("Media core is not running."), () => true);
        Assert.Equal("core-unavailable", (await throwing.ApplyAsync(Enable(), Owner, CancellationToken.None)).Reason);

        var calls = 0;
        var stopped = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => { calls++; return Task.FromResult(new RemoteVideoOutputAck(true, null, null, null)); }, () => false);
        Assert.Equal("core-unavailable", (await stopped.ApplyAsync(Enable(), Owner, CancellationToken.None)).Reason);
        Assert.True((await stopped.ApplyAsync(RemoteVideoRequest.Disable, Owner, CancellationToken.None)).Accepted);  // nothing to turn off
        Assert.Equal(0, calls);
    }

    [Fact]
    public void Observe_RaisesOnlyOnStateOrReasonChange_AndMapsMissingToOff()
    {
        var output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => Task.FromResult(new RemoteVideoOutputAck(true, null, null, null)), () => true);
        var changes = new List<RemoteVideoStatus>();
        output.StatusChanged += changes.Add;

        output.Observe(null);  // older core: off, which it already is
        output.Observe(new NativeRemoteVideoOutputState { State = "live", VideoKbpsOut = 5000 });
        output.Observe(new NativeRemoteVideoOutputState { State = "live", VideoKbpsOut = 5900 });
        output.Observe(new NativeRemoteVideoOutputState { State = "failed", Reason = "no-free-encoder-session", Error = "first sentence" });
        output.Observe(new NativeRemoteVideoOutputState { State = "failed", Reason = "no-free-encoder-session", Error = "second sentence" });
        output.Observe(new NativeRemoteVideoOutputState { State = "off", Reason = "" });

        Assert.Equal(new[] { "live", "failed", "off" }, changes.Select(c => c.State));
        Assert.Equal("no-free-encoder-session", changes[1].Reason);
        Assert.Null(changes[2].Reason);
        Assert.Equal(RemoteVideoStatus.Off.State, BridgeRemoteVideoOutput.Map(null).State);
    }

    [Fact]
    public async Task AReleasedOwner_IsRefused_EvenWhenItsCallWasAlreadyQueued()
    {
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var sent = new List<bool>();
        var output = new BridgeRemoteVideoOutput(async (enabled, _, _, _, _, _, _) =>
        {
            sent.Add(enabled);
            if (enabled) await release.Task;
            return new RemoteVideoOutputAck(true, null, null, null);
        }, () => true);
        var oldClient = new object();
        var newClient = new object();

        var first = output.ApplyAsync(Enable(), newClient, CancellationToken.None);        // holds the line
        var stale = output.ApplyAsync(RemoteVideoRequest.Disable, oldClient, CancellationToken.None);  // queued behind it
        output.Release(oldClient);
        release.SetResult();
        await first;
        var refused = await stale;

        Assert.False(refused.Accepted);
        Assert.Equal("superseded", refused.Reason);
        Assert.Equal(new[] { true }, sent);  // the old client's disable never reached the core
    }

    [Fact]
    public void Status_IsOffWhileTheCoreIsNotRunning_AndCoreStoppedResetsIt()
    {
        var running = true;
        var output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => Task.FromResult(new RemoteVideoOutputAck(true, null, null, null)), () => running);
        var changes = new List<string>();
        output.StatusChanged += s => changes.Add(s.State);
        output.Observe(new NativeRemoteVideoOutputState { State = "live" });
        Assert.Equal("live", output.Status.State);
        Assert.NotNull(output.StatusObservedAt);

        running = false;  // engine stopped: no snapshot says so
        Assert.Equal("off", output.Status.State);
        Assert.Null(output.StatusObservedAt);

        output.CoreStopped();
        running = true;
        Assert.Equal("off", output.Status.State);
        Assert.Null(output.StatusObservedAt);
        Assert.Equal(new[] { "live", "off" }, changes);
    }

    /// <summary>Review of #1504: the link trusts a core status only once it describes its request (the revision the core gave it, on
    /// the same core instance), and the core says whether a parked failure can clear.</summary>
    [Fact]
    public async Task TheRevisionTheCoreGaveTheRequest_TheStatusRevision_AndRetryable_ReachTheLink()
    {
        var output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => Task.FromResult(new RemoteVideoOutputAck(true, null, null,
            new NativeRemoteVideoOutputState { State = "failed", Reason = "no-multiview-picture", Revision = 6, Retryable = true }, RequestRevision: 7)), () => true);
        var result = await output.ApplyAsync(Enable(), Owner, CancellationToken.None);
        Assert.Equal(7, result.Revision);
        Assert.Equal(output.Status.CoreEpoch, result.CoreEpoch);
        Assert.Equal(6, output.Status.Revision);  // the reply's status still describes the previous request
        Assert.True(output.Status.Retryable);

        output.Observe(new NativeRemoteVideoOutputState { State = "starting", Revision = 7 });
        Assert.Equal(7, output.Status.Revision);
        Assert.False(output.Status.Retryable);
    }

    [Fact]
    public void CoreStopped_StartsANewCoreInstance_AndAlwaysSaysSo()
    {
        var output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => Task.FromResult(new RemoteVideoOutputAck(true, null, null, null)), () => true);
        var changes = new List<RemoteVideoStatus>();
        output.StatusChanged += changes.Add;
        var before = output.Status.CoreEpoch;
        output.CoreStopped();  // already off: still news, because the core instance changed
        Assert.Equal(before + 1, output.Status.CoreEpoch);
        Assert.Equal(before + 1, Assert.Single(changes).CoreEpoch);
    }

    // ---- review round 2 of #1504 ----

    [Fact]
    public async Task AStuckOrTimedOutEngineIsCoreTimeout_NotCoreUnavailable()
    {
        var timedOut = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => throw new TimeoutException("no answer"), () => true);
        Assert.Equal("core-timeout", (await timedOut.ApplyAsync(Enable(), Owner, CancellationToken.None)).Reason);
        var cancelledInside = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => throw new OperationCanceledException("request timed out"), () => true);
        Assert.Equal("core-timeout", (await cancelledInside.ApplyAsync(Enable(), Owner, CancellationToken.None)).Reason);
        var notRunning = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => throw new InvalidOperationException("Media core is not running."), () => true);
        Assert.Equal("core-unavailable", (await notRunning.ApplyAsync(Enable(), Owner, CancellationToken.None)).Reason);
        // The caller's own cancellation (a closing link) is cancellation, not a refusal.
        using var cts = new CancellationTokenSource();
        var callerCancelled = new BridgeRemoteVideoOutput((_, _, _, _, _, _, token) => { cts.Cancel(); token.ThrowIfCancellationRequested(); return Task.FromResult(new RemoteVideoOutputAck(true, null, null, null)); }, () => true);
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => callerCancelled.ApplyAsync(Enable(), Owner, cts.Token));
    }

    [Fact]
    public async Task TheRequestCarriesTheCoreInstanceItWasSentTo_SoARestartDuringTheCallIsSeen()
    {
        BridgeRemoteVideoOutput? output = null;
        output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) =>
        {
            output!.ObserveRunning(false);  // the core dies while the call is out
            return Task.FromResult(new RemoteVideoOutputAck(true, null, null, new NativeRemoteVideoOutputState { State = "starting", Revision = 3 }, 3));
        }, () => true);
        var before = output.Status.CoreEpoch;
        var result = await output.ApplyAsync(Enable(), Owner, CancellationToken.None);
        Assert.Equal(before, result.CoreEpoch);
        Assert.Equal(before + 1, output.Status.CoreEpoch);
    }

    [Fact]
    public void TheCoreInstanceChangesOncePerStop_AndAStartIsAnnounced()
    {
        var running = true;
        var output = new BridgeRemoteVideoOutput((_, _, _, _, _, _, _) => Task.FromResult(new RemoteVideoOutputAck(true, null, null, null)), () => running);
        var started = 0;
        output.CoreStarted += () => started++;
        var epoch = output.Status.CoreEpoch;
        output.ObserveRunning(true);
        output.ObserveRunning(true);
        Assert.Equal(epoch, output.Status.CoreEpoch);  // status churn while running is not a restart
        running = false;
        output.ObserveRunning(false);
        output.ObserveRunning(false);
        Assert.Equal(epoch + 1, output.Status.CoreEpoch);
        running = true;
        output.ObserveRunning(true);
        Assert.Equal(1, started);
    }
}
