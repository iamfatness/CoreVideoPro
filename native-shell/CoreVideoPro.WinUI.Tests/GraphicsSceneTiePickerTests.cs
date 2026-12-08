using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Controls;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P3 Task 7: what the Manage tie picker builds from its choices (pure; the control itself is probed).</summary>
public sealed class GraphicsSceneTiePickerTests
{
    private static readonly (string SceneId, string Name)[] Scenes = [("interview", "Interview"), ("slides", "Slides")];
    private static GraphicsPlaylistRow Title() => new() { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "Title" };
    private static GraphicsPlaylistRow Guest() => new() { Id = "g", Kind = GraphicsPlaylistRow.Guest, Name = "Guest" };

    [Fact]
    public void AllScenesClearsTheTies()
    {
        var (ties, error) = GraphicsSceneTiePicker.Resolve(Title(), "", ["interview"], Scenes);
        Assert.Null(ties); Assert.Null(error);
    }

    [Fact]
    public void OnlyInStoresSceneIdAndNameInShowOrder()
    {
        var (ties, error) = GraphicsSceneTiePicker.Resolve(Title(), GraphicsSceneTies.Only, ["slides", "interview"], Scenes);
        Assert.Null(error);
        Assert.Equal(GraphicsSceneTies.Only, ties!.Mode);
        Assert.Equal([new GraphicsSceneTie("interview", "Interview"), new GraphicsSceneTie("slides", "Slides")], ties.Scenes);
    }

    [Fact]
    public void NoSceneTickedIsAnErrorAndAGuestRefusesOnlyIn()
    {
        Assert.Equal("Only in needs at least one scene.", GraphicsSceneTiePicker.Resolve(Title(), GraphicsSceneTies.Only, [], Scenes).Error);
        Assert.Equal("All except needs at least one scene.", GraphicsSceneTiePicker.Resolve(Title(), GraphicsSceneTies.Except, [], Scenes).Error);
        var (ties, error) = GraphicsSceneTiePicker.Resolve(Guest(), GraphicsSceneTies.Only, ["interview"], Scenes);
        Assert.Null(ties); Assert.Contains("use All except", error);
        Assert.NotNull(GraphicsSceneTiePicker.Resolve(Guest(), GraphicsSceneTies.Except, ["interview"], Scenes).Ties);
    }

    [Fact]
    public void TileNamesAllExceptAcceptsAnEmptyList()
    {
        // W2 solo names: "Name people on screen" on in every scene is the Tile names row "All except" nothing. The editor must save it as is.
        var tileNames = new GraphicsPlaylistRow { Id = "tn", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" };
        var (ties, error) = GraphicsSceneTiePicker.Resolve(tileNames, GraphicsSceneTies.Except, [], Scenes);
        Assert.Null(error);
        Assert.Equal(GraphicsSceneTies.Except, ties!.Mode);
        Assert.Empty(ties.Scenes);
        // Every other row still needs a scene, and Only in still needs one on Tile names too.
        Assert.Equal("All except needs at least one scene.", GraphicsSceneTiePicker.Resolve(Title(), GraphicsSceneTies.Except, [], Scenes).Error);
        Assert.Equal("Only in needs at least one scene.", GraphicsSceneTiePicker.Resolve(tileNames, GraphicsSceneTies.Only, [], Scenes).Error);
    }

    [Fact]
    public void ARemovedSceneStaysTiedUntilItIsUnticked()
    {
        var row = Title() with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("gone", "Old scene"), new("interview", "Interview")] } };
        var kept = GraphicsSceneTiePicker.Resolve(row, GraphicsSceneTies.Only, ["gone", "interview"], Scenes).Ties!;
        Assert.Equal(["interview", "gone"], kept.Scenes.Select(s => s.SceneId));
        Assert.Equal("Old scene", kept.Scenes[1].SceneName);
        Assert.Equal(["interview"], GraphicsSceneTiePicker.Resolve(row, GraphicsSceneTies.Only, ["interview"], Scenes).Ties!.Scenes.Select(s => s.SceneId));
    }
}
