using CoreVideoPro.MediaCore.Models;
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

    // ---- fix round 1 (review I1): the People list says what a plate steps aside for ----
    [Fact]
    public void APlateThatStepsAsideNamesTheGraphicItStepsAsideFor()
    {
        var person = new GraphicsTilePerson("zoom:ada", 1, "Input 1", "Ada", "sources", [], "lower-third", false, "", AsideName: "Headline");
        Assert.Equal("steps aside for Headline", person.TileStateText);
        Assert.Equal("named by a lower third", (person with { AsideName = "" }).TileStateText);
        var people = GraphicsTileNames.People([new GraphicsTileNameCandidate("zoom:ada", 1, true, false, "Ada", "", null)], [],
            new Dictionary<string, string>(), _ => "lower-third", _ => "Headline");
        Assert.Equal("steps aside for Headline", people.Single().TileStateText);
    }

    // ---- fix round 1 (review I4): the person on Program always has a plate ----
    private static GraphicsTileNameCandidate Person(int slot, bool priority = false) =>
        new("zoom:" + slot, slot, true, false, null, "", "Guest " + slot) { Priority = priority };

    [Fact]
    public void PastSixteenPeopleTheOnProgramPersonGetsAPlateAndTheLeastRecentlyVisibleIsLeftOut()
    {
        var people = Enumerable.Range(1, 20).Select(i => Person(i, priority: i == 20)).ToArray();
        // Everyone was on screen recently except slot 3, never seen.
        long Recency(string sourceId) => sourceId == "zoom:3" ? 0 : 100;
        var (plates, skipped) = GraphicsTileNames.Resolve(people, [], Recency);
        Assert.Equal(GraphicsTileNames.MaxPlates, plates.Count);
        Assert.Contains(plates, p => p.SourceId == "zoom:20");
        Assert.DoesNotContain(plates, p => p.SourceId == "zoom:3");
        Assert.Equal(plates.OrderBy(p => p.SlotNumber).Select(p => p.SourceId), plates.Select(p => p.SourceId)); // still slot order
        Assert.Contains(skipped, s => s.SourceId == "zoom:3" && s.Reason == "over-limit");
        // The people list agrees on who is over the limit.
        var list = GraphicsTileNames.People(people, [], new Dictionary<string, string>(), _ => "", recency: Recency);
        Assert.Equal("over-limit", list.Single(p => p.SourceId == "zoom:3").Reason);
        Assert.Equal("", list.Single(p => p.SourceId == "zoom:20").Reason);
    }

    [Fact]
    public void ASpeakerHandOverPastTheCapKeepsTheOldSpeakerAndDropsTheLeastRecentlyVisible()
    {
        // 18 people; 17 is speaking (on Program) and has been on screen; 18 has never been seen.
        var recency = new Dictionary<string, long> { ["zoom:17"] = 500 };
        for (var i = 1; i <= 16; i++) recency["zoom:" + i] = i == 5 ? 10 : 100;
        long Recency(string id) => recency.GetValueOrDefault(id);
        var first = GraphicsTileNames.Resolve(Enumerable.Range(1, 18).Select(i => Person(i, priority: i == 17)), [], Recency).Plates;
        Assert.Contains(first, p => p.SourceId == "zoom:17");
        Assert.DoesNotContain(first, p => p.SourceId == "zoom:18");
        // 18 takes over: 18 gets a plate, 17 (just on screen) keeps one, and 5 (least recently visible) gives up its plate.
        recency["zoom:17"] = 600;
        var next = GraphicsTileNames.Resolve(Enumerable.Range(1, 18).Select(i => Person(i, priority: i == 18)), [], Recency).Plates;
        Assert.Contains(next, p => p.SourceId == "zoom:18");
        Assert.Contains(next, p => p.SourceId == "zoom:17");
        Assert.DoesNotContain(next, p => p.SourceId == "zoom:5");
        Assert.Equal(GraphicsTileNames.MaxPlates, next.Count);
    }

    // ---- fix round 1 (review I3): Tile names follows every scene but the excepted ones ----
    [Fact]
    public void ATileNamesAllExceptRowFollowsEveryCutAndMayExceptNothing()
    {
        var all = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [] };
        Assert.True(all.IsValid);
        Assert.False(new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [] }.IsValid);
        var tile = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", SceneTies = all };
        Assert.Equal(("global", 0, true), (GraphicsSceneTieRules.Wire(tile).Scope, GraphicsSceneTieRules.Wire(tile).ExceptSceneIds.Count, GraphicsSceneTieRules.Wire(tile).FollowScene));
        Assert.True(GraphicsSceneTieRules.Follows(tile));
        var except = tile with { SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Except, Scenes = [new("slides", "Slides")] } };
        Assert.Equal(["slides"], GraphicsSceneTieRules.Wire(except).ExceptSceneIds);
        Assert.True(GraphicsSceneTieRules.Wire(except).FollowScene);
        // Any other row keeps P3's meaning: All except is a global row held in its scenes, never entered by a cut.
        var title = new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "T", SceneTies = except.SceneTies };
        Assert.False(GraphicsSceneTieRules.Wire(title).FollowScene);
        Assert.False(GraphicsSceneTieRules.Follows(title));
    }

    // ---- Round 2 (owner defect 2026-12-02): a plate shrunk to fit a narrow tile is a drawn name, never "too small" ----
    [Fact]
    public void AScaledPlateReadsAsANameOnTheTileNotTooSmall()
    {
        const string json = """
            {"coreEpoch":"c","schemaVersion":1,"templates":[],"instances":[{"instanceId":"playlist-tile-names-1","revision":1,"programRevision":1,
            "visibility":"on-air","tile":{"compactTemplateId":"minimal-line-tile-name-compact","compactTemplateVersion":1,"state":"shown","variant":"compact-scaled",
            "drawn":true,"asideFor":"","scale":0.6015625}}]}
            """;
        var state = System.Text.Json.JsonSerializer.Deserialize<NativeGraphicsState>(json, new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))!;
        var tile = state.Instances.Single().Tile!;
        Assert.Equal(("shown", "compact-scaled", true), (tile.State, tile.Variant, tile.Drawn));
        Assert.Equal(0.6015625, tile.Scale);
        Assert.Equal("", GraphicsTileNames.TileStateText(tile.State));
        var person = new GraphicsShotPerson("zoom:ada", "Ada", "", "sources", tile.State, true, null, false, []);
        Assert.Equal(GraphicsShotPeople.NameOnTile, GraphicsShotPeople.StateText(person));
        Assert.NotEqual(GraphicsOperateWords.TileTooSmall, GraphicsShotPeople.StateText(person));
        // A plate with no scale field (an older core, or full/compact) reads scale 1.
        Assert.Equal(1, (tile with { Scale = 1 }).Scale);
    }
}
