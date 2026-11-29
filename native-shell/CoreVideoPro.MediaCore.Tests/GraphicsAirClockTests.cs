using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsAirClockTests
{
    private DateTime _now = new(2026, 11, 28, 12, 0, 0, DateTimeKind.Utc);

    private GraphicsAirClock Clock() => new(() => _now);

    [Fact]
    public void OnAirTimeStartsAtFirstObservationAndStopsWhenHidden()
    {
        var clock = Clock();
        Assert.Null(clock.OnAirFor("a"));
        clock.Observe(["a"]);
        _now += TimeSpan.FromSeconds(5);
        clock.Observe(["a"]); // a later observation must not restart the count
        Assert.Equal(TimeSpan.FromSeconds(5), clock.OnAirFor("a"));
        clock.Observe([]);
        Assert.Null(clock.OnAirFor("a"));
    }

    [Fact]
    public void HidesInCountsDownToTheArmedDeadlineAndNeverGoesNegative()
    {
        var clock = Clock();
        clock.Observe(["a"]);
        clock.Armed("a", _now + TimeSpan.FromSeconds(10));
        Assert.Equal(TimeSpan.FromSeconds(10), clock.HidesIn("a"));
        _now += TimeSpan.FromSeconds(4);
        Assert.Equal(TimeSpan.FromSeconds(6), clock.HidesIn("a"));
        _now += TimeSpan.FromSeconds(6);
        Assert.Equal(TimeSpan.Zero, clock.HidesIn("a"));
        _now += TimeSpan.FromSeconds(3);
        Assert.Equal(TimeSpan.Zero, clock.HidesIn("a"));
        Assert.Null(clock.HidesIn("never-armed"));
    }

    [Fact]
    public void ResetClearsEverythingOnCoreEpochChange()
    {
        var clock = Clock();
        clock.Observe(["a"]);
        clock.Armed("a", _now + TimeSpan.FromSeconds(10));
        clock.Reset();
        Assert.Null(clock.OnAirFor("a"));
        Assert.Null(clock.HidesIn("a"));
    }

    [Fact]
    public void AnInstanceShownAgainRestartsItsAirTime()
    {
        var clock = Clock();
        clock.Observe(["a"]);
        _now += TimeSpan.FromSeconds(30);
        clock.Observe([]);
        _now += TimeSpan.FromSeconds(2);
        clock.Observe(["a"]);
        _now += TimeSpan.FromSeconds(1);
        Assert.Equal(TimeSpan.FromSeconds(1), clock.OnAirFor("a"));
    }
}
