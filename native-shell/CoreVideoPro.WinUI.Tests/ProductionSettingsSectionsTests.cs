using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class ProductionSettingsSectionsTests
{
    [Theory]
    [InlineData(null, "output")] [InlineData("", "output")] [InlineData("  Health ", "health")]
    [InlineData("stream", "streaming")] [InlineData("record", "recording")] [InlineData("multiview", "multiviewer")]
    [InlineData("ohg", "output")] [InlineData("nonsense", "output")]
    public void Normalize_MapsAliasesAndFallsBackToOutput(string? key, string expected) =>
        Assert.Equal(expected, ProductionSettingsSections.Normalize(key));

    [Fact] public void Keys_AreTheMenuInOrder() =>
        Assert.Equal(new[] { "output", "streaming", "audio", "recording", "multiviewer", "ffmpeg", "health" }, ProductionSettingsSections.Keys);
}
