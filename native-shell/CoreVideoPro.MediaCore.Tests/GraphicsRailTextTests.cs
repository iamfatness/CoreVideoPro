using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsRailTextTests
{
    private static readonly DateTime Now = new(2026, 11, 28, 12, 0, 0, DateTimeKind.Utc);

    [Theory]
    [InlineData(0, "0:00")]
    [InlineData(9.9, "0:09")]
    [InlineData(65, "1:05")]
    [InlineData(3599, "59:59")]
    [InlineData(3600, "60:00")]
    public void OnAirReadsMinutesAndSeconds(double seconds, string expected) =>
        Assert.Equal(expected, GraphicsRailText.OnAir(Now.AddSeconds(-seconds), Now));

    [Fact]
    public void OnAirIsEmptyWhenTheShellNeverSawItOnProgram() =>
        Assert.Equal("", GraphicsRailText.OnAir(null, Now));

    [Fact]
    public void OnAirNeverGoesNegativeWhenTheClockStepsBack() =>
        Assert.Equal("0:00", GraphicsRailText.OnAir(Now.AddSeconds(3), Now));

    [Theory]
    [InlineData(8, "hides in 8s")]
    [InlineData(7.2, "hides in 8s")] // rounds up: never claims less time than is left
    [InlineData(0.1, "hides in 1s")]
    [InlineData(0, "hides in 0s")]
    [InlineData(-4, "hides in 0s")]
    public void HidesInCountsWholeSecondsUp(double seconds, string expected) =>
        Assert.Equal(expected, GraphicsRailText.HidesIn(Now.AddSeconds(seconds), Now));

    [Fact]
    public void HidesInIsEmptyWithoutAnArmedDeadline() =>
        Assert.Equal("", GraphicsRailText.HidesIn(null, Now));

    [Fact]
    public void BlockedReasonNamesARecoveringCore() =>
        Assert.Equal("Media core reconnecting (restart 2). Graphics controls return when it is back.",
            GraphicsRailText.BlockedReason(recovering: true, stopped: false, restartCount: 2));

    [Fact]
    public void BlockedReasonNamesAStoppedCore() =>
        Assert.Equal("Media core stopped. Start the engine to use graphics.",
            GraphicsRailText.BlockedReason(recovering: false, stopped: true, restartCount: 0));

    [Fact]
    public void AHealthyCoreBlocksNothing() =>
        Assert.Equal("", GraphicsRailText.BlockedReason(recovering: false, stopped: false, restartCount: 3));
}
