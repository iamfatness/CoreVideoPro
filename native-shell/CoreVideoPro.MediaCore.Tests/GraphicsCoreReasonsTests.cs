using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>W4 fix round 0: rail notices never show a raw core code.</summary>
public sealed class GraphicsCoreReasonsTests
{
    [Theory]
    [InlineData("graphics-native-state-unavailable", "The graphics engine is not running yet.")]
    [InlineData("graphics-command-overloaded", "The graphics engine is busy. Try again in a moment.")]
    [InlineData("invalid-slot-settings", "The graphics engine refused these slot settings.")]
    [InlineData("some-new-core-code", GraphicsCoreReasons.Fallback)]
    [InlineData("", GraphicsCoreReasons.Fallback)]
    [InlineData("The core pipe closed.", "The core pipe closed.")]
    public void CodesBecomePlainSentences(string reason, string expected) => Assert.Equal(expected, GraphicsCoreReasons.Describe(reason));

    [Fact]
    public void NoKnownOrUnknownCodeReachesTheWords()
    {
        foreach (var code in new[] { "graphics-native-state-unavailable", "template-library-busy", "x_y", "unknown-thing" })
            Assert.False(GraphicsCoreReasons.IsCode(GraphicsCoreReasons.Describe(code)), code);
    }
}
