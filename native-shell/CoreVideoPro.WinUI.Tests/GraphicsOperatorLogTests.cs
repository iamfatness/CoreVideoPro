using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Owner defect 2026-12-02 (coordinator ruling 3): one short launch.log line per graphics show / hide / step press and per Tile names
/// tie change. The owner's diagnosis had to be rebuilt from file timestamps because none was logged.</summary>
public sealed class GraphicsOperatorLogTests
{
    [Fact]
    public void APressLineNamesTheRowItsKindTheProgramSceneAndTheResult()
    {
        Assert.Equal("graphics: press toggle-show row=tile-names kind=tileNames scene=custom-3356fc09 -> ok",
            GraphicsOperatorLog.Press("graphics.row.toggle", ["tile-names", "", "show"], "tile-names", "tileNames", "custom-3356fc09", ControlInvokeResult.Success));
        Assert.Equal("graphics: press show row=guest kind=guest source=zoom:101 scene=intro -> refused: Native Graphics is unavailable.",
            GraphicsOperatorLog.Press("graphics.playIn", ["guest", "zoom:101"], "guest", "guest", "intro", ControlInvokeResult.Fail("Native Graphics is unavailable.")));
        Assert.Equal("graphics: press hide row=title kind=title scene=intro -> ok",
            GraphicsOperatorLog.Press("graphics.playOut", ["graphics-title"], "title", "title", "intro", ControlInvokeResult.Success));
        Assert.Equal("graphics: press step row=- kind=- scene=- -> ok",
            GraphicsOperatorLog.Press(GraphicsHotkeyRouter.ShowNextAction, [], "", null, null, ControlInvokeResult.Success));
        Assert.Equal("graphics: press hide-all row=- kind=- scene=interview -> ok",
            GraphicsOperatorLog.Press("graphics.playOutAll", [], "", null, "interview", ControlInvokeResult.Success));
    }

    [Fact]
    public void OnlyPressesAreLogged()
    {
        foreach (var action in new[] { "graphics.strip", "graphics.playlist.list", "scene.select", "graphics.row.update", "graphics.layout.cue" })
            Assert.Null(GraphicsOperatorLog.Press(action, [], "x", "title", "intro", ControlInvokeResult.Success));
    }

    private static GraphicsSceneTies Except(params string[] ids) => new() { Mode = GraphicsSceneTies.Except, Scenes = ids.Select(i => new GraphicsSceneTie(i, i)).ToArray() };

    [Fact]
    public void ATieChangeLineHasTheOldAndNewTiesAndWhatProgramDid()
    {
        Assert.Equal("graphics: Tile names ties (Participant names, scene custom-3356fc09): except[custom-3356fc09] -> except[]; Program custom-3356fc09: applied to Program now: Participant names are enabled on Program.",
            GraphicsOperatorLog.TieChange("Participant names, scene custom-3356fc09", Except("custom-3356fc09"), true, Except(), true, "custom-3356fc09",
                new NativeGraphicsOperationResult { Accepted = true, Reason = "Participant names are enabled on Program." }));
        Assert.Equal("graphics: Tile names ties (graphics.playlist.ties.set): untied -> only[intro]; Program interview: Program scene unchanged (other scenes change at their next cut)",
            GraphicsOperatorLog.TieChange("graphics.playlist.ties.set", null, true, new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new("intro", "Intro")] }, true, "interview", null));
        Assert.Equal("graphics: Tile names ties (x): no-row -> except[]; Program intro: Program did not follow: Program did not follow the change at once (busy); it applies at the next cut.",
            GraphicsOperatorLog.TieChange("x", null, false, Except(), true, "intro",
                new NativeGraphicsOperationResult { Reason = "Program did not follow the change at once (busy); it applies at the next cut." }));
    }
}
