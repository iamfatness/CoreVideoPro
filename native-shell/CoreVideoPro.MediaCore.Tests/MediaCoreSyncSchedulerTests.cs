using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class MediaCoreSyncSchedulerTests
{
    [Fact]
    public async Task HostedStopLaneBypassesOrdinaryReplyButRemainsBounded()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var release = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        var ordinary = scheduler.RunCommandAsync(() => release.Task, default);
        try
        {
            Assert.Equal(7, await scheduler.RunCommandAsync(() => Task.FromResult(7), default,
                stopCommand: true, independentStopLane: true).WaitAsync(TimeSpan.FromSeconds(1)));
            Assert.False(ordinary.IsCompleted);
            var heldStop = scheduler.RunCommandAsync(() => release.Task, default, true, true);
            var queued = Enumerable.Range(0, MediaCoreSyncScheduler.ReservedStopCommands)
                .Select(_ => scheduler.RunCommandAsync(() => Task.FromResult(1), default, true, true)).ToArray();
            await Assert.ThrowsAsync<MediaCoreCommandOverloadedException>(() =>
                scheduler.RunCommandAsync(() => Task.FromResult(9), default, true, true));
            release.SetResult(0);
            await heldStop;
            await Task.WhenAll(queued);
        }
        finally { release.TrySetResult(0); await ordinary; }
    }

    [Fact]
    public async Task CommandPressureRejectsBeforeSendAndPreservesAdmittedOrder()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var first = scheduler.RunCommandAsync(async () =>
        {
            entered.SetResult();
            await release.Task;
            return -1;
        }, CancellationToken.None);
        await entered.Task;

        var sent = new List<int>();
        var admitted = Enumerable.Range(0, MediaCoreSyncScheduler.MaxWaitingCommands)
            .Select(index => scheduler.RunCommandAsync(() =>
            {
                sent.Add(index);
                return Task.FromResult(index);
            }, CancellationToken.None)).ToArray();
        Assert.Equal(MediaCoreSyncScheduler.MaxWaitingCommands, scheduler.WaitingCommands);
        await Assert.ThrowsAsync<MediaCoreCommandOverloadedException>(() =>
            scheduler.RunCommandAsync(() => Task.FromResult(999), CancellationToken.None));
        Assert.Equal(1, scheduler.OverloadCount);
        Assert.Empty(sent);

        release.SetResult();
        await first;
        await Task.WhenAll(admitted);
        Assert.Equal(Enumerable.Range(0, MediaCoreSyncScheduler.MaxWaitingCommands), sent);
        Assert.Equal(0, scheduler.WaitingCommands);
    }
    [Fact]
    public async Task OverlappingCommandsBothReachTheCoreWhileEmptyPollIsCoalesced()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var firstEntered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var releaseFirst = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var sent = new List<string>();

        var first = scheduler.RunCommandAsync(async () =>
        {
            sent.Add("preview=one");
            firstEntered.SetResult();
            await releaseFirst.Task;
            return 1;
        }, CancellationToken.None);
        await firstEntered.Task;

        var second = scheduler.RunCommandAsync(() =>
        {
            sent.Add("preview=two");
            return Task.FromResult(2);
        }, CancellationToken.None);

        await Assert.ThrowsAsync<MediaCoreSyncInFlightException>(() =>
            scheduler.TryPollAsync(() => Task.FromResult(0), CancellationToken.None));
        Assert.False(second.IsCompleted);
        Assert.Equal(["preview=one"], sent);

        releaseFirst.SetResult();
        Assert.Equal(1, await first);
        Assert.Equal(2, await second);
        Assert.Equal(["preview=one", "preview=two"], sent);
    }

    [Fact]
    public async Task CancelledCommandWaiterDoesNotSend()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var first = scheduler.RunCommandAsync(async () =>
        {
            entered.SetResult();
            await release.Task;
            return 1;
        }, CancellationToken.None);
        await entered.Task;

        using var cancellation = new CancellationTokenSource();
        var sent = false;
        var second = scheduler.RunCommandAsync(() =>
        {
            sent = true;
            return Task.FromResult(2);
        }, cancellation.Token);
        cancellation.Cancel();

        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => second);
        release.SetResult();
        Assert.Equal(1, await first);
        Assert.False(sent);
    }

    [Fact]
    public async Task StopRetainsReservedAdmissionUnderNormalCommandPressure()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var first = scheduler.RunCommandAsync(async () =>
        {
            entered.SetResult();
            await release.Task;
            return 0;
        }, CancellationToken.None);
        await entered.Task;
        var order = new List<string>();
        var normal = Enumerable.Range(0, MediaCoreSyncScheduler.MaxWaitingCommands)
            .Select(index => scheduler.RunCommandAsync(() =>
            {
                order.Add($"normal-{index}");
                return Task.FromResult(index);
            }, CancellationToken.None)).ToArray();
        await Assert.ThrowsAsync<MediaCoreCommandOverloadedException>(() =>
            scheduler.RunCommandAsync(() => Task.FromResult(-1), CancellationToken.None));
        var stop = scheduler.RunCommandAsync(() =>
        {
            order.Add("stop");
            return Task.FromResult(1);
        }, CancellationToken.None, stopCommand: true);
        Assert.Equal(MediaCoreSyncScheduler.MaxWaitingCommands + 1, scheduler.WaitingCommands);
        release.SetResult();
        await first;
        await Task.WhenAll(normal);
        await stop;
        Assert.Equal("stop", order[^1]);
        Assert.Equal(0, scheduler.WaitingCommands);
    }

    // Task 6.6 P2: Fade to black rides the stop lane. While a sync holds the slot a poll is refused, but the stop-lane
    // command waits its turn and is sent after the release; it is never refused for backpressure.
    [Fact]
    public async Task StopLaneCommandWaitsForAHeldSlotWherePollIsRefused()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var inFlight = scheduler.RunCommandAsync(async () =>
        {
            entered.SetResult();
            await release.Task;
            return 0;
        }, CancellationToken.None);
        await entered.Task;
        await Assert.ThrowsAsync<MediaCoreSyncInFlightException>(() =>
            scheduler.TryPollAsync(() => Task.FromResult(-1), CancellationToken.None));

        var sent = false;
        var ftb = scheduler.RunCommandAsync(() => { sent = true; return Task.FromResult(1); },
            CancellationToken.None, stopCommand: true);
        await Task.Delay(50);
        Assert.False(ftb.IsCompleted);
        Assert.False(sent);

        release.SetResult();
        Assert.Equal(0, await inFlight);
        Assert.Equal(1, await ftb.WaitAsync(TimeSpan.FromSeconds(5)));
        Assert.True(sent);
    }

    [Fact]
    public async Task ARequestedPollWaitsForTheSyncInFlightInsteadOfCoalescing()
    {
        // #1616: the sync in flight may have been answered before the event that asked for this poll.
        var scheduler = new MediaCoreSyncScheduler();
        var inFlight = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        var busy = scheduler.RunCommandAsync(() => inFlight.Task, CancellationToken.None);
        await Assert.ThrowsAsync<MediaCoreSyncInFlightException>(() => scheduler.TryPollAsync(() => Task.FromResult(2), CancellationToken.None));
        var requested = scheduler.RequestedPollAsync(() => Task.FromResult(3), TimeSpan.FromSeconds(30), CancellationToken.None);
        Assert.False(requested.IsCompleted);
        inFlight.SetResult(1);
        Assert.Equal(1, await busy);
        Assert.Equal(3, await requested);
    }

    [Fact]
    public async Task ARequestedPollGivesUpAfterItsWaitBound()
    {
        var scheduler = new MediaCoreSyncScheduler();
        var inFlight = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        var busy = scheduler.RunCommandAsync(() => inFlight.Task, CancellationToken.None);
        await Assert.ThrowsAsync<MediaCoreSyncInFlightException>(() =>
            scheduler.RequestedPollAsync(() => Task.FromResult(3), TimeSpan.FromMilliseconds(1), CancellationToken.None));
        inFlight.SetResult(1);
        await busy;
    }
}
