using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Fourth review of #1500: GFX's exempt graphics calls are switcher calls on a target that drives the switcher.</summary>
public sealed class GraphicsLeaseTargetsTests
{
    private static readonly GraphicsPlaylistRow Guest = new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest };
    private static readonly GraphicsPlaylistRow Title = new() { Id = "title", Kind = GraphicsPlaylistRow.Title };
    private static readonly GraphicsPlaylistRow Names = new() { Id = "names", Kind = GraphicsPlaylistRow.TileNames };
    private static readonly GraphicsPlaylistRow Tied = new() { Id = "tied", Kind = GraphicsPlaylistRow.Title, SceneTies = new GraphicsSceneTies() };
    private static readonly GraphicsPlaylistRow Score = new() { Id = "score", Kind = GraphicsPlaylistRow.Title };

    private static bool Drives(string action, object?[] args, GraphicsPlaylistRow[] playlist, NativeGraphicsInstance[]? instances = null,
        string[]? onProgram = null) =>
        GraphicsLeaseTargets.CallDrivesSwitcher(action, args, playlist, instances ?? [], onProgram ?? [],
            id => playlist.FirstOrDefault(r => id.StartsWith(GraphicsPlayoutService.InstancePrefix + r.Id, StringComparison.Ordinal)));

    [Theory]
    [InlineData("graphics.playIn")]
    [InlineData("graphics.row.toggle")]
    [InlineData("graphics.row.update")]
    [InlineData("graphics.playOut")]
    [InlineData("graphics.scoreboard.set")]
    [InlineData("graphics.playlist.clock")]
    public void ARowCallDrivesTheSwitcherOnlyForTileNamesOrTiedRows(string action)
    {
        GraphicsPlaylistRow[] playlist = [Guest, Title, Names, Tied, Score];
        Assert.False(Drives(action, ["title"], playlist));
        Assert.False(Drives(action, ["score"], playlist));
        Assert.True(Drives(action, ["names"], playlist));
        Assert.True(Drives(action, ["tied"], playlist));
        Assert.False(Drives(action, ["nobody"], playlist));  // unknown: the action itself refuses
    }

    [Theory]
    [InlineData("qa.in")]
    [InlineData("qa.next")]
    [InlineData("qa.out")]
    [InlineData("qa.approve")]
    [InlineData("ohg.gfx.question.in")]
    [InlineData("ohg.gfx.question.out")]
    public void QaFollowsItsFeedRow(string action)
    {
        var question = new GraphicsPlaylistRow { Id = "qa", Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.QuestionFeed };
        Assert.False(Drives(action, ["{}"], [question, Names]));
        Assert.True(Drives(action, ["{}"], [question with { SceneTies = new GraphicsSceneTies() }]));
    }

    [Fact]
    public void TheHeadlineFollowsItsFeedRow()
    {
        var headline = new GraphicsPlaylistRow { Id = "hl", Kind = GraphicsPlaylistRow.Title, Feed = GraphicsPlaylistRow.HeadlineFeed };
        Assert.False(Drives("ohg.gfx.headline.in", [], [headline]));
        Assert.True(Drives("ohg.gfx.headline.out", [], [headline with { Slot = GraphicsSlots.TileNames }]));
    }

    [Fact]
    public void TheRowsAStepTouchesDecideShowNext()
    {
        GraphicsPlaylistRow[] playlist = [Guest, Title, Names];
        Assert.False(GraphicsLeaseTargets.AnyDrivesSwitcher(["guest", "title"], playlist));
        Assert.True(GraphicsLeaseTargets.AnyDrivesSwitcher(["title", "names"], playlist));
    }

    [Fact]
    public void TheGuestLowerThirdFollowsItsRow()
    {
        Assert.False(Drives("graphics.lowerThird.toggle", [], [Guest, Names]));
        Assert.True(Drives("graphics.lowerThird.set", [true], [Guest with { SceneTies = new GraphicsSceneTies() }]));
    }

    [Fact]
    public void PlayOutAllIsCoveredWhileATileNamesPlateIsUp()
    {
        GraphicsPlaylistRow[] playlist = [Title, Names];
        NativeGraphicsInstance[] instances =
        [
            new() { InstanceId = "playlist-title-1" },
            new() { InstanceId = "plate-1", SlotGroup = "tile-names" },
        ];
        Assert.False(Drives("graphics.playOutAll", [], playlist, instances, ["playlist-title-1"]));
        Assert.True(Drives("graphics.playOutAll", [], playlist, instances, ["playlist-title-1", "plate-1"]));
    }

    [Fact]
    public void AnInstanceUpdateOrClockOnATiedOrGroupedInstanceDrivesTheSwitcher()
    {
        NativeGraphicsInstance[] instances =
        [
            new() { InstanceId = "plain" },
            new() { InstanceId = "scene", Scope = "scene" },
            new() { InstanceId = "group", SlotGroup = "g" },
        ];
        string Req(string id) => JsonSerializer.Serialize(new { instanceId = id, expectedRevision = 1, target = "program" });
        Assert.False(Drives("graphics.instance.update", [Req("plain")], [], instances));
        Assert.True(Drives("graphics.instance.update", [Req("scene")], [], instances));
        Assert.True(Drives("graphics.clock.control", [Req("group")], [], instances));
        Assert.False(Drives("qa.in", ["{}"], [Names], instances));
    }
}
