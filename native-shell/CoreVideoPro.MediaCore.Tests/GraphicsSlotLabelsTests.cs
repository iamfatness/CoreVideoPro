using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Graphics operate P2 Task 7: the rail's short slot badge text and the show-settings words.</summary>
public sealed class GraphicsSlotLabelsTests
{
    [Fact]
    public void ShortLabelNamesEverySlotAndFreeHasNone()
    {
        Assert.Equal(["LT", "TN", "TL", "TR", "BL", "BR", "SB", "TK", "CLK", "FS", ""], GraphicsSlots.All.Select(GraphicsSlots.ShortLabel));
        Assert.Equal("", GraphicsSlots.ShortLabel("not-a-slot"));
    }

    [Fact]
    public void ShortLabelsAreDistinct() =>
        Assert.Equal(10, GraphicsSlots.All.Select(GraphicsSlots.ShortLabel).Where(s => s.Length > 0).Distinct().Count());

    [Fact]
    public void ShowSettingsWordsAreTheOperatorVocabulary()
    {
        Assert.Equal("When replacing", GraphicsOperateWords.WhenReplacing);
        Assert.Equal("Overlap (wipe through)", GraphicsOperateWords.ReplaceTimingLabel(GraphicsSlots.Overlap));
        Assert.Equal("Wait for exit", GraphicsOperateWords.ReplaceTimingLabel(GraphicsSlots.Wait));
        Assert.Equal("Lower third hides tile names", GraphicsOperateWords.LowerThirdHidesTileNames);
    }
}
