using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class ProductionSettingsSectionsTests
{
    [Theory]
    [InlineData(null, "output")] [InlineData("", "output")] [InlineData("  Health ", "health")]
    [InlineData("stream", "streaming")] [InlineData("record", "recording")] [InlineData("multiview", "multiviewer")]
    [InlineData(" Tally ", "tally")] [InlineData("panelist-tally", "tally")] [InlineData(" Remote ", "remote")] [InlineData("gateway", "remote")]
    [InlineData("ohg", "output")] [InlineData("nonsense", "output")]
    public void Normalize_MapsAliasesAndFallsBackToOutput(string? key, string expected) =>
        Assert.Equal(expected, ProductionSettingsSections.Normalize(key));

    [Fact] public void Keys_AreTheMenuInOrder() =>
        Assert.Equal(new[] { "output", "streaming", "audio", "recording", "multiviewer", "ffmpeg", "tally", "remote", "account", "health" }, ProductionSettingsSections.Keys);
}
