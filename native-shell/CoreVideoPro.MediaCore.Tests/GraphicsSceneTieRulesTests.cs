using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsSceneTieRulesTests
{
    private static GraphicsSceneTies Ties(string mode, params (string Id, string Name)[] scenes) => new() { Mode = mode, Scenes = scenes.Select(s => new GraphicsSceneTie(s.Id, s.Name)).ToArray() };
    private static GraphicsPlaylistRow Row(string id, GraphicsSceneTies? ties) => new() { Id = id, Name = id.ToUpperInvariant(), SceneTies = ties };

    [Fact]
    public void WireForOnlyExceptAndNone()
    {
        var only = GraphicsSceneTieRules.Wire(Row("a", Ties("only", ("x", "X"), ("y", "Y"))));
        Assert.Equal(("scene", true), (only.Scope, only.FollowScene)); Assert.Equal(["x", "y"], only.SceneIds); Assert.Empty(only.ExceptSceneIds);
        var except = GraphicsSceneTieRules.Wire(Row("a", Ties("except", ("x", "X"))));
        Assert.Equal(("global", false), (except.Scope, except.FollowScene)); Assert.Empty(except.SceneIds); Assert.Equal(["x"], except.ExceptSceneIds);
        var none = GraphicsSceneTieRules.Wire(Row("a", null));
        Assert.Equal(("global", false), (none.Scope, none.FollowScene)); Assert.Empty(none.SceneIds); Assert.Empty(none.ExceptSceneIds);

        var instance = new NativeGraphicsInstance { Scope = "scene", FollowScene = true, SceneIds = ["y", "x"] };
        Assert.True(GraphicsSceneTieRules.SameWire(Row("a", Ties("only", ("x", "X"), ("y", "Y"))), instance));
        Assert.False(GraphicsSceneTieRules.SameWire(Row("a", Ties("only", ("x", "X"))), instance));
        Assert.False(GraphicsSceneTieRules.SameWire(Row("a", Ties("only", ("x", "X"), ("y", "Y"))), instance with { FollowScene = false }));
        Assert.False(GraphicsSceneTieRules.SameWire(Row("a", null), instance));
        Assert.True(GraphicsSceneTieRules.SameWire(Row("a", null), new NativeGraphicsInstance { Scope = "global" }));
        Assert.True(GraphicsSceneTieRules.SameWire(Row("a", Ties("except", ("x", "X"))), new NativeGraphicsInstance { Scope = "global", ExceptSceneIds = ["x"] }));
    }

    [Fact]
    public void BadgeTextUsesLiveNamesAndMarksRemovedScenes()
    {
        string? Live(string id) => id switch { "interview" => "Interview 2", "slides" => "Slides", _ => null };
        Assert.Equal("Interview 2", GraphicsSceneTieRules.BadgeText(Ties("only", ("interview", "Interview")), Live));
        Assert.Equal("Interview 2 +2", GraphicsSceneTieRules.BadgeText(Ties("only", ("interview", "Interview"), ("a", "A"), ("b", "B")), Live));
        Assert.Equal("not in Slides", GraphicsSceneTieRules.BadgeText(Ties("except", ("slides", "Old")), Live));
        Assert.Equal("not in Slides +1", GraphicsSceneTieRules.BadgeText(Ties("except", ("slides", "Slides"), ("a", "A")), Live));
        Assert.Equal("Panel (scene removed)", GraphicsSceneTieRules.BadgeText(Ties("only", ("gone", "Panel")), Live));
        Assert.Equal("gone (scene removed)", GraphicsSceneTieRules.BadgeText(Ties("only", ("gone", "")), Live));
        var renamed = GraphicsSceneTieRules.WithNames(Ties("only", ("interview", "Interview"), ("gone", "Panel")), new Dictionary<string, string> { ["interview"] = "Interview 2" });
        Assert.Equal(["Interview 2", "Panel"], renamed.Scenes.Select(s => s.SceneName)); Assert.Equal(["interview", "gone"], renamed.Scenes.Select(s => s.SceneId));
    }

    [Fact]
    public void RowsTiedToListsOnlyRowsInPlaylistOrder()
    {
        GraphicsPlaylistRow[] rows = [Row("a", Ties("only", ("x", "X"))), Row("b", null), Row("c", Ties("except", ("x", "X"))), Row("d", Ties("only", ("y", "Y"), ("x", "X")))];
        Assert.Equal([("a", "A"), ("d", "D")], GraphicsSceneTieRules.RowsTiedTo("x", rows));
        Assert.Equal([("d", "D")], GraphicsSceneTieRules.RowsTiedTo("y", rows));
        Assert.Empty(GraphicsSceneTieRules.RowsTiedTo("z", rows));
    }

    [Fact]
    public void ConflictsNameTwoLowerThirdsTiedToOneScene()
    {
        GraphicsPlaylistRow[] rows = [Row("a", Ties("only", ("x", "Interview"))), Row("b", Ties("only", ("x", "Interview"), ("y", "Y"))), Row("c", Ties("only", ("y", "Y"))), Row("d", Ties("except", ("x", "Interview")))];
        var lines = GraphicsSceneTieRules.Conflicts(rows, _ => GraphicsSlots.LowerThird, true);
        Assert.Equal(["Interview: A and B share the Lower third slot; only A enters.", "Y: B and C share the Lower third slot; only B enters."], lines);
        Assert.Empty(GraphicsSceneTieRules.Conflicts(rows, r => r.Id == "a" ? GraphicsSlots.LowerThird : GraphicsSlots.CornerTopRight, true).Where(l => l.StartsWith("Interview", StringComparison.Ordinal)));
        Assert.Empty(GraphicsSceneTieRules.Conflicts(rows, _ => GraphicsSlots.Free, true));
    }


    [Fact]
    public void LayoutHintSaysAlsoBringsOrKeepsOff()
    {
        var rows = new[] { Row("title", Ties("only", ("intro", "Intro"))), Row("logo", Ties("only", ("intro", "Intro"))), Row("bug", Ties("only", ("panel", "Panel"))), Row("plain", null) };
        string Name(string id) => id == "intro" ? "Intro" : id;
        var ride = new ShotLayout { Id = "l", Name = "L", SceneId = "intro", RowIds = ["logo"] };
        Assert.Equal("Also brings TITLE, tied to Intro.", GraphicsSceneTieRules.LayoutHint(ride, rows, Name));
        Assert.Equal("Taking this layout keeps TITLE (tied to Intro) off for that Take.", GraphicsSceneTieRules.LayoutHint(ride with { PlayOutOthers = true }, rows, Name));
        Assert.Equal("Also brings TITLE, LOGO, tied to Intro.", GraphicsSceneTieRules.LayoutHint(ride with { RowIds = [] }, rows, Name));
        Assert.Equal("", GraphicsSceneTieRules.LayoutHint(ride with { RowIds = ["title", "logo"] }, rows, Name));
        Assert.Equal("", GraphicsSceneTieRules.LayoutHint(ride with { SceneId = "" }, rows, Name));
        Assert.Equal("", GraphicsSceneTieRules.LayoutHint(ride with { SceneId = "interview" }, rows, Name));
        Assert.Equal("", GraphicsSceneTieRules.LayoutHint(ride with { PlayOutOthers = true, RowIds = ["title", "logo"] }, rows, Name));
    }
}

public sealed class GraphicsAutomationTieScopeTests
{
    [Fact]
    public void MultiSceneTargetRefusesApplyWithTheReasonAndSingleSceneAndGlobalAreUnchanged()
    {
        const string reason = "Automation isn't available for a graphic tied to more than one scene yet. Tie it to one scene, or to All scenes.";
        var multi = new NativeGraphicsInstance { Scope = "scene", FollowScene = true, SceneIds = ["a", "b"] };
        Assert.Equal(reason, GraphicsAutomationEditGuard.ApplyRefusal(multi));
        var single = new NativeGraphicsInstance { Scope = "scene", SceneIds = ["a"] };
        Assert.Null(GraphicsAutomationEditGuard.ApplyRefusal(single)); Assert.Equal("a", GraphicsAutomationEditGuard.RuleSceneId(single));
        var legacy = new NativeGraphicsInstance { Scope = "scene", SceneId = "solo" };
        Assert.Null(GraphicsAutomationEditGuard.ApplyRefusal(legacy)); Assert.Equal("solo", GraphicsAutomationEditGuard.RuleSceneId(legacy));
        var global = new NativeGraphicsInstance { Scope = "global", ExceptSceneIds = ["x", "y"] };
        Assert.Null(GraphicsAutomationEditGuard.ApplyRefusal(global)); Assert.Equal("", GraphicsAutomationEditGuard.RuleSceneId(global));
        Assert.Null(GraphicsAutomationEditGuard.ApplyRefusal(null));
    }
}
