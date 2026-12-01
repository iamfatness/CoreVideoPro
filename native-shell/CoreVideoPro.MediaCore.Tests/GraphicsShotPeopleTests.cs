using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsShotPeopleTests
{
    private static GraphicsTilePerson P(string id, int slot, string name, string state, string origin = "sources") =>
        new(id, slot, $"Slot {slot}", name, origin, [], state, false, "");
    private static GraphicsPlaylistEntry Guest(string id, string name, string title = "") => new("row", id, name, title) { SlotNumber = 9 };
    private static bool None(string _) => false;

    [Fact]
    public void SoloPersonShownIsListed()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "Ada", "shown")], [], None);
        var p = Assert.Single(r);
        Assert.Equal(("a", "Ada", "sources", "shown", true, false), (p.SourceId, p.Name, p.Origin, p.TileState, p.PlateDrawn, p.LowerThirdOnAir));
    }

    [Fact]
    public void TwoUpListsShownAndOneUpAndDropsNotInScene()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "Ada", "shown"), P("b", 2, "Bo", "one-up"), P("c", 3, "Cy", "not-in-scene")], [], None);
        Assert.Equal(["a", "b"], r.Select(p => p.SourceId));
        Assert.All(r, p => Assert.True(p.PlateDrawn));
    }

    [Fact]
    public void GuestEntryWithoutAPlateIsListedWithNoPlate()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "Ada", "")], [Guest("a", "Ada", "CTO")], None);
        var p = Assert.Single(r);
        Assert.False(p.PlateDrawn);
        Assert.Equal(("Ada", "CTO", "a"), (p.Name, p.Title, p.SourceId));
    }

    [Fact]
    public void GuestEntryForAnUnknownSourceIsListedAfterTheTilePeople()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "Ada", "shown")], [Guest("z", "Zed")], None);
        Assert.Equal(["a", "z"], r.Select(p => p.SourceId));
    }

    [Fact]
    public void LowerThirdPersonIsOnShotWithoutAPlate()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "Ada", "lower-third")], [], id => id == "a");
        var p = Assert.Single(r);
        Assert.True(p.LowerThirdOnAir);
        Assert.False(p.PlateDrawn);
    }

    [Fact]
    public void PersonWithNoNameIsListedWithEmptyName()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "", "shown")], [], None);
        Assert.Equal("", Assert.Single(r).Name);
    }

    [Fact]
    public void SlotOrderNotInputOrder()
    {
        var r = GraphicsShotPeople.OnProgram([P("c", 3, "C", "shown"), P("a", 1, "A", "shown"), P("b", 2, "B", "shown")], [], None);
        Assert.Equal(["a", "b", "c"], r.Select(p => p.SourceId));
    }

    [Fact]
    public void TooSmallAndNotInSceneAreNotOnTheShotPlate()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "Ada", "too-small")], [], None);
        Assert.Equal("tile too small", GraphicsShotPeople.StateText(Assert.Single(r)));
    }

    [Theory]
    [InlineData("shown", "name on the tile")]
    [InlineData("one-up", "name on the tile")]
    [InlineData("lower-third", "named by a lower third")]
    [InlineData("too-small", "tile too small")]
    [InlineData("not-in-scene", "not in this scene")]
    [InlineData("", "no name plate")]
    public void StateWords(string state, string words) =>
        Assert.Equal(words, GraphicsShotPeople.StateText(new("a", "A", "", "sources", state, state is "shown" or "one-up", null, false, [])));

    [Fact]
    public void SummaryNobody() => Assert.Equal("Nobody on screen to name.", GraphicsShotPeople.Summary([], true, true));

    [Fact]
    public void SummaryNamedAndDrawn()
    {
        var r = GraphicsShotPeople.OnProgram([P("a", 1, "A", "shown"), P("b", 2, "B", "shown")], [], None);
        Assert.Equal("2 named on screen.", GraphicsShotPeople.Summary(r, true, true));
    }

    [Fact]
    public void SummaryRowNotUp() =>
        Assert.Equal("Name people on screen is on for this scene. Tile names are hidden: press Show names.",
            GraphicsShotPeople.Summary(GraphicsShotPeople.OnProgram([P("a", 1, "A", "shown")], [], None), true, false));

    [Fact]
    public void SummaryNamesOff() =>
        Assert.Equal("Name people on screen is off for this scene.",
            GraphicsShotPeople.Summary(GraphicsShotPeople.OnProgram([P("a", 1, "A", "shown")], [], None), false, false));

    [Fact]
    public void LowerThirdPersonSaysWhatThePlateStepsAsideFor()
    {
        var tp = new GraphicsTilePerson("a", 1, "Slot 1", "Ada", "sources", [], "lower-third", false, "", AsideName: "Headline");
        var p = Assert.Single(GraphicsShotPeople.OnProgram([tp], [], id => id == "a"));
        Assert.Equal("Headline", p.AsideName);
        Assert.Equal("steps aside for Headline", GraphicsShotPeople.StateText(p));
    }

    [Fact]
    public void LowerThirdWithoutAReasonKeepsTheGeneralWords() =>
        Assert.Equal("named by a lower third", GraphicsShotPeople.StateText(new("a", "A", "", "sources", "lower-third", false, null, true, [])));
}
