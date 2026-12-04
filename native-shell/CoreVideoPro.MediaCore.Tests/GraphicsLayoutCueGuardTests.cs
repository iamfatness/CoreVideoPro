using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsLayoutCueGuardTests
{
    private static readonly ShotLayout A = new() { Id = "a", Name = "A" };

    private static Func<Task<NativeGraphicsOperationResult>> Cancel(Action onCall, bool accepted = true, string reason = "cancelled") =>
        () => { onCall(); return Task.FromResult(new NativeGraphicsOperationResult { Accepted = accepted, Reason = reason }); };

    [Fact]
    public async Task CancelsADifferentPreparedLayoutFirst()
    {
        var calls = 0;
        Assert.Null(await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("b", A, false, Cancel(() => calls++)));
        Assert.Equal(1, calls);
    }

    [Fact]
    public async Task ActsOnTheSelectedCardWithoutCancellingItself()
    {
        var calls = 0;
        Assert.Null(await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("a", A, false, Cancel(() => calls++)));
        Assert.Null(await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("a", null, false, Cancel(() => calls++)));
        Assert.Equal(0, calls);
    }

    [Fact]
    public async Task RefusedWhileAGuardedTakeIsPendingAndNothingIsCancelled()
    {
        var calls = 0;
        Assert.Equal(GraphicsLayoutSelection.BlockedReason, await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("b", A, true, Cancel(() => calls++)));
        Assert.Equal(0, calls);
        // The pending layout itself is not blocked.
        Assert.Null(await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("a", A, true, Cancel(() => calls++)));
    }

    [Fact]
    public async Task ACancelRefusalOrFailureStopsTheAction()
    {
        Assert.Equal("nope", await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("b", A, false, Cancel(() => { }, false, "nope")));
        Assert.Equal("boom", await GraphicsLayoutCueGuard.CancelOtherPreparedAsync("b", A, false, () => throw new InvalidOperationException("boom")));
    }
}
