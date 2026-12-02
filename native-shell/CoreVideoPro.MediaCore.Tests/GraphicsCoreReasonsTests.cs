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
    [InlineData("crawl-exceeds-preparation-space:64:256", "This crawl is too long for a 4K canvas: 64 items need 256 MiB of the 256 MiB preparation space. Shorten it or use a 1080p canvas.")]
    [InlineData("crawl-exceeds-preparation-space:bad", GraphicsCoreReasons.Fallback)]
    // Final fix round 2 (re-review minor 3): the on-air retain (final review I3) appends the raster's retaining suffix; it still reads in words.
    [InlineData("crawl-exceeds-preparation-space:64:256 Retaining the accepted raster.", "This crawl is too long for a 4K canvas: 64 items need 256 MiB of the 256 MiB preparation space. Shorten it or use a 1080p canvas. " + GraphicsCoreReasons.CrawlRetainedSuffix)]
    [InlineData("crawl-exceeds-preparation-space:64:256 something else", GraphicsCoreReasons.Fallback)]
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
