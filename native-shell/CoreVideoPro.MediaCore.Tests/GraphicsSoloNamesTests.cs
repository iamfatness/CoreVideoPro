using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Solo names (owner ruling 2026-11-30, "Tile names covers solo shots"): the words the shell shows for solo plates.</summary>
public sealed class GraphicsSoloNamesTests
{
    [Fact]
    public void APersonNamedByALowerThirdSaysSoInThePeopleList()
    {
        Assert.Equal("named by a lower third", GraphicsTileNames.TileStateText("lower-third"));
        Assert.Equal(GraphicsOperateWords.NamedByLowerThird, GraphicsTileNames.TileStateText("lower-third"));
        // Unchanged words.
        Assert.Equal("tile too small", GraphicsTileNames.TileStateText("too-small"));
        Assert.Equal("not in this scene", GraphicsTileNames.TileStateText("not-in-scene"));
        Assert.Equal("", GraphicsTileNames.TileStateText("shown"));
        Assert.Equal("", GraphicsTileNames.TileStateText("one-up"));
    }

    [Fact]
    public void ArmedMeansNobodyOnScreenNotNoMultiUpScene()
    {
        Assert.Equal("Tile names · armed (nobody on screen)", GraphicsOperateWords.TileNamesArmed);
        Assert.DoesNotContain("multi-up", GraphicsOperateWords.TileNamesArmed);
    }
}
