using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>The WebSocket-first, long-poll-fallback plan for a MukanaAPI server, driven without a network.</summary>
public class MukanaApiFallbackTests
{
    private static readonly DateTimeOffset T0 = new(2026, 12, 8, 1, 0, 0, TimeSpan.Zero);
    private static MukanaApiFallback Plan() => new(MukanaApiTimings.Default);

    [Fact]
    public void StartsLiveAndBacksOffBeforeFallingBackToPolling()
    {
        var plan = Plan();
        Assert.Equal(MukanaApiMode.Live, plan.Mode);
        Assert.Equal(TimeSpan.FromSeconds(1), plan.SocketEnded(opened: false, TimeSpan.Zero, T0));
        Assert.Equal(MukanaApiMode.Live, plan.Mode);
        Assert.Equal(TimeSpan.FromSeconds(2), plan.SocketEnded(opened: false, TimeSpan.Zero, T0));
        Assert.Equal(MukanaApiMode.Live, plan.Mode);
        Assert.Equal(TimeSpan.Zero, plan.SocketEnded(opened: false, TimeSpan.Zero, T0));
        Assert.Equal(MukanaApiMode.Polling, plan.Mode);
    }

    [Fact]
    public void ASocketThatKeepsDroppingCountsAsFailing()
    {
        var plan = Plan();
        plan.SocketEnded(opened: true, TimeSpan.FromSeconds(3), T0);
        plan.SocketEnded(opened: true, TimeSpan.FromSeconds(3), T0);
        plan.SocketEnded(opened: true, TimeSpan.FromSeconds(3), T0);
        Assert.Equal(MukanaApiMode.Polling, plan.Mode);
    }

    [Fact]
    public void AStableSessionThatEndsReconnectsQuicklyAndForgetsEarlierFailures()
    {
        var plan = Plan();
        plan.SocketEnded(opened: false, TimeSpan.Zero, T0);
        plan.SocketEnded(opened: false, TimeSpan.Zero, T0);
        Assert.Equal(TimeSpan.FromSeconds(1), plan.SocketEnded(opened: true, TimeSpan.FromMinutes(10), T0));
        Assert.Equal(MukanaApiMode.Live, plan.Mode);
        Assert.Equal(TimeSpan.FromSeconds(1), plan.SocketEnded(opened: false, TimeSpan.Zero, T0));
        Assert.Equal(MukanaApiMode.Live, plan.Mode);
    }

    [Fact]
    public void PollingRetriesTheSocketPeriodically()
    {
        var plan = Fallen();
        Assert.False(plan.ProbeDue(T0));
        Assert.False(plan.ProbeDue(T0 + TimeSpan.FromSeconds(59)));
        Assert.True(plan.ProbeDue(T0 + TimeSpan.FromSeconds(60)));
        plan.ProbeFailed(T0 + TimeSpan.FromSeconds(61));
        Assert.Equal(MukanaApiMode.Polling, plan.Mode);
        Assert.False(plan.ProbeDue(T0 + TimeSpan.FromSeconds(100)));
        Assert.True(plan.ProbeDue(T0 + TimeSpan.FromSeconds(121)));
    }

    [Fact]
    public void AProbeThatOpensButDropsQuicklyGoesBackToPolling()
    {
        var plan = Fallen();
        var at = T0 + TimeSpan.FromSeconds(60);
        Assert.Equal(TimeSpan.Zero, plan.SocketEnded(opened: true, TimeSpan.FromSeconds(2), at));
        Assert.Equal(MukanaApiMode.Polling, plan.Mode);
        Assert.False(plan.ProbeDue(at + TimeSpan.FromSeconds(30)));
        Assert.True(plan.ProbeDue(at + TimeSpan.FromSeconds(60)));
    }

    [Fact]
    public void AProbeThatStaysUpReturnsToLive()
    {
        var plan = Fallen();
        plan.SocketEnded(opened: true, TimeSpan.FromMinutes(5), T0 + TimeSpan.FromMinutes(6));
        Assert.Equal(MukanaApiMode.Live, plan.Mode);
    }

    [Fact]
    public void PollFailuresBackOffToTheCapAndResetOnSuccess()
    {
        var plan = Fallen();
        Assert.Equal(TimeSpan.FromSeconds(1), plan.PollFailed());
        Assert.Equal(TimeSpan.FromSeconds(2), plan.PollFailed());
        Assert.Equal(TimeSpan.FromSeconds(4), plan.PollFailed());
        for (var i = 0; i < 10; i++) plan.PollFailed();
        Assert.Equal(TimeSpan.FromSeconds(30), plan.PollFailed());
        plan.PollSucceeded();
        Assert.Equal(TimeSpan.FromSeconds(1), plan.PollFailed());
    }

    [Theory]
    [InlineData(0.2, "MukanaAPI unreachable, retrying in 1s")]
    [InlineData(1, "MukanaAPI unreachable, retrying in 1s")]
    [InlineData(4, "MukanaAPI unreachable, retrying in 4s")]
    [InlineData(29.5, "MukanaAPI unreachable, retrying in 30s")]
    public void UnreachableStatusNamesTheWholeSecondDelay(double seconds, string expected)
    {
        Assert.Equal(expected, MukanaApi.UnreachableStatus(TimeSpan.FromSeconds(seconds)));
    }

    private static MukanaApiFallback Fallen()
    {
        var plan = Plan();
        for (var i = 0; i < 3; i++) plan.SocketEnded(opened: false, TimeSpan.Zero, T0);
        Assert.Equal(MukanaApiMode.Polling, plan.Mode);
        return plan;
    }
}
