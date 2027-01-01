using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

// #1310: Program renders on a 60 Hz clock, so a 50 fps canvas, stream or
// recording delivered five of every six pictures. 50 is not offered on Windows
// until a real 50 Hz Program clock exists, and a saved 50 loads as 60.
public sealed class OutputFrameRateOptionsTests
{
    [Fact]
    public void FiftyIsNotOfferedForAnyOutput()
    {
        var values = StudioViewModel.OutputFpsChoices.Select(option => option.Value).ToArray();
        Assert.DoesNotContain("50", values);
        Assert.Equal(new[] { "24", "30", "60" }, values);
    }

    [Theory]
    [InlineData("50", "60")]
    [InlineData("60", "60")]
    [InlineData("30", "30")]
    [InlineData("24", "24")]
    [InlineData(null, null)]
    public void ASavedFiftyLoadsAsTheSixtyItActuallyRanAt(string? saved, string? expected)
    {
        Assert.Equal(expected, StudioViewModel.NormalizeOutputFps(saved));
    }

    [Fact]
    public void ARequestedFiftyIsSixtyOnTheWire()
    {
        Assert.Equal(60, StudioViewModel.NormalizeOutputFps(50));
        Assert.Equal(30, StudioViewModel.NormalizeOutputFps(30));
    }
}
