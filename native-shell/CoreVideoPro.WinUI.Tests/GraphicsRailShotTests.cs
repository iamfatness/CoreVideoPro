using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>W4 Task 4.7: the rail's FOR THIS SHOT section. Its XAML cannot be built headless, so the gestures, the words, the keyed row
/// bookkeeping and the switch rules live in <see cref="GraphicsRailShotBehavior"/> / <see cref="KeyedRows{T}"/> and are tested here.</summary>
public sealed class GraphicsRailShotTests
{
    private static GraphicsShotPerson Person(string sourceId, string name = "Ada Lovelace", string? guestRow = "lt1", bool lowerThirdOnAir = false, string tileState = "shown", string aside = "") =>
        new(sourceId, name, "Engineer", "sources", tileState, tileState is "shown" or "one-up", guestRow, lowerThirdOnAir, [], aside);

    private sealed class Recorder
    {
        public List<string> Calls { get; } = [];
        public List<(string Scene, bool On)> Names { get; } = [];
        public string? NamesError { get; set; }
        public Func<Task<ControlInvokeResult>>? Result { get; set; }
        public GraphicsRailShotBehavior Behavior => new()
        {
            Invoke = (id, args) => { Calls.Add($"{id} [{string.Join(",", args)}]"); return Result is { } r ? r() : Task.FromResult(ControlInvokeResult.Success); },
            SetSceneNames = (scene, on) => { Names.Add((scene, on)); return NamesError is { } e ? throw new InvalidOperationException(e) : Task.CompletedTask; },
        };
    }

    [Fact]
    public async Task ShowNameShowsThatPersonsLowerThirdThroughTheOperatorPath()
    {
        var rec = new Recorder(); var behavior = rec.Behavior;
        await behavior.ShowNameAsync(Person("zoom:7"));
        Assert.Equal(["graphics.playIn [lt1,zoom:7]"], rec.Calls);
        // When their lower third is on air the same button is Hide and plays that person's lower third out.
        rec.Calls.Clear();
        var onAir = Person("zoom:7", lowerThirdOnAir: true);
        Assert.Equal(GraphicsRailShotButton.Hide, GraphicsRailShotBehavior.ButtonFor(onAir));
        await behavior.ShowNameAsync(onAir);
        Assert.Equal(["graphics.playOut [lt1,zoom:7]"], rec.Calls);
        Assert.Equal(GraphicsRailShotButton.Show, GraphicsRailShotBehavior.ButtonFor(Person("zoom:7")));
        Assert.Equal("Show name", GraphicsRailShotBehavior.ButtonLabel(GraphicsRailShotButton.Show));
        Assert.Equal("Hide", GraphicsRailShotBehavior.ButtonLabel(GraphicsRailShotButton.Hide));
        // A person with no name gets Fix name…, never Show; a person with a name but no Guest row gets nothing to press.
        Assert.Equal(GraphicsRailShotButton.FixName, GraphicsRailShotBehavior.ButtonFor(Person("zoom:8", name: "")));
        Assert.Equal(GraphicsRailShotButton.None, GraphicsRailShotBehavior.ButtonFor(Person("zoom:9", guestRow: null)));
        Assert.Equal("Fix name…", GraphicsRailShotBehavior.ButtonLabel(GraphicsRailShotButton.FixName));
        // Fix name… opens the host's dialog for that person and sends nothing to Program.
        rec.Calls.Clear(); var asked = new List<string>();
        behavior.FixName = id => { asked.Add(id); return Task.CompletedTask; };
        await behavior.PressAsync(Person("zoom:8", name: ""));
        Assert.Equal(["zoom:8"], asked); Assert.Empty(rec.Calls);
    }

    [Fact]
    public async Task ARefusalIsKeptUntilTheNextActionAndAHeldKeyActsOnce()
    {
        var gate = new TaskCompletionSource<ControlInvokeResult>();
        var rec = new Recorder { Result = () => gate.Task };
        var behavior = rec.Behavior; var person = Person("zoom:7");
        var first = behavior.ShowNameAsync(person);
        await behavior.ShowNameAsync(person); // still in flight: ignored
        Assert.Single(rec.Calls); Assert.True(behavior.IsBusy("zoom:7"));
        gate.SetResult(ControlInvokeResult.Fail("That graphic is not installed."));
        await first;
        Assert.Equal("That graphic is not installed.", behavior.NoticeFor("zoom:7"));
        Assert.Equal("That graphic is not installed.", GraphicsRailShotBehavior.StateLine(person, behavior.NoticeFor("zoom:7")));
        rec.Result = null;
        await behavior.ShowNameAsync(person);
        Assert.Equal("", behavior.NoticeFor("zoom:7"));
        Assert.False(behavior.IsBusy("zoom:7"));
    }

    [Fact]
    public void StatesAreSpokenHonestly()
    {
        Assert.Equal("steps aside for Headline", GraphicsRailShotBehavior.StateLine(Person("a", tileState: "lower-third", aside: "Headline")));
        Assert.Equal(GraphicsOperateWords.TileTooSmall, GraphicsRailShotBehavior.StateLine(Person("a", tileState: "too-small")));
        Assert.Equal(GraphicsShotPeople.NameOnTile, GraphicsRailShotBehavior.StateLine(Person("a")));
        Assert.Equal("Changes apply to Interview on Program at once.", GraphicsRailShotBehavior.NamesNote("Interview")); // owner defect 2026-12-02: live
    }

    [Fact]
    public async Task ASecondSwitchPressWhileTheFirstSaveRunsIsIgnored()
    {
        var gate = new TaskCompletionSource();
        var names = new List<(string, bool)>();
        var behavior = new GraphicsRailShotBehavior { SetSceneNames = (scene, on) => { names.Add((scene, on)); return gate.Task; } };
        var first = behavior.SetNamesAsync("scene-program", true);
        Assert.True(behavior.SwitchBusy);
        await behavior.SetNamesAsync("scene-program", false);  // the switch flicked back while the first save runs
        Assert.Equal([("scene-program", true)], names);
        gate.SetResult(); await first;
        Assert.False(behavior.SwitchBusy);
        await behavior.SetNamesAsync("scene-program", false);
        Assert.Equal(2, names.Count);
    }

    [Fact]
    public void EnterAndSpaceOnAPersonRowPressItsButton()
    {
        Assert.True(GraphicsRailShotBehavior.PressesRow(Windows.System.VirtualKey.Enter, wasKeyDown: false));
        Assert.True(GraphicsRailShotBehavior.PressesRow(Windows.System.VirtualKey.Space, wasKeyDown: false));
        Assert.False(GraphicsRailShotBehavior.PressesRow(Windows.System.VirtualKey.Enter, wasKeyDown: true));   // a held key does not repeat
        Assert.False(GraphicsRailShotBehavior.PressesRow(Windows.System.VirtualKey.F2, wasKeyDown: false));
    }

    [Fact]
    public async Task TheSwitchEditsTheProgramScenesTieAndNeverProgram()
    {
        var rec = new Recorder(); var behavior = rec.Behavior;
        await behavior.SetNamesAsync("scene-program", true);
        Assert.Equal([("scene-program", true)], rec.Names);
        Assert.Empty(rec.Calls); // no operator-path (Program-targeted) command at all
        Assert.Equal("", behavior.SwitchNotice);
        // Refused: the reason is kept for the switch (it snaps back to the document state) and nothing else was sent.
        rec.NamesError = "The graphics show is read-only; Tile names cannot change.";
        await behavior.SetNamesAsync("scene-program", false);
        Assert.Equal("The graphics show is read-only; Tile names cannot change.", behavior.SwitchNotice);
        Assert.Empty(rec.Calls);
        rec.NamesError = null;
        await behavior.SetNamesAsync("scene-program", false);
        Assert.Equal("", behavior.SwitchNotice);
        // The switch is the document's state: an Only-in row that lists the scene reads on, an untied row reads off.
        var tied = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, SceneTies = new GraphicsSceneTies { Mode = GraphicsSceneTies.Only, Scenes = [new GraphicsSceneTie("scene-program", "Interview")] } };
        Assert.True(GraphicsRailShotBehavior.NamesOn([tied], "scene-program"));
        Assert.False(GraphicsRailShotBehavior.NamesOn([tied with { SceneTies = null }], "scene-program"));
        Assert.False(GraphicsRailShotBehavior.NamesOn([], "scene-program"));
    }

    [Fact]
    public async Task TheNamesRowButtonTogglesTheTileNamesRowAndReadsShowOrHide()
    {
        var rec = new Recorder();
        await rec.Behavior.ToggleNamesRowAsync("tile-names");
        Assert.Equal(["graphics.row.toggle [tile-names]"], rec.Calls);
        Assert.Equal("Hide names", GraphicsRailShotBehavior.NamesRowLabel(rowUp: true));
        Assert.Equal("Show names", GraphicsRailShotBehavior.NamesRowLabel(rowUp: false));
    }

    [Fact]
    public void RowsAreKeyedAndFocusSurvivesARefresh()
    {
        var made = 0;
        var rows = new KeyedRows<object>(_ => { made++; return new object(); });
        var first = rows.Sync(["a", "b"]);
        var a = first.Rows[0]; var b = first.Rows[1];
        Assert.Equal(["a", "b"], first.Added); Assert.Equal(2, made);
        // The same people again: the very same row objects, nothing built, nothing removed (a focused button is never replaced).
        var again = rows.Sync(["a", "b"]);
        Assert.Empty(again.Added); Assert.Empty(again.Removed); Assert.Equal(2, made);
        Assert.Same(a, again.Rows[0]); Assert.Same(b, again.Rows[1]);
        // A reorder keeps both objects; a departure removes only that one; a newcomer is built once.
        var moved = rows.Sync(["b", "a"]);
        Assert.Same(b, moved.Rows[0]); Assert.Same(a, moved.Rows[1]); Assert.Empty(moved.Added); Assert.Equal(2, made);
        var changed = rows.Sync(["b", "c"]);
        Assert.Equal(["a"], changed.Removed); Assert.Equal(["c"], changed.Added); Assert.Same(b, changed.Rows[0]); Assert.Equal(3, made);
        // A duplicate key (one person listed twice) is one row.
        Assert.Single(rows.Sync(["b", "b"]).Rows);
    }

    [Fact]
    public void NobodyOnScreenShowsTheSummaryOnly()
    {
        var shot = GraphicsRailShotBehavior.Describe([], namesOn: true, rowUp: true);
        Assert.Equal("No participant names available for this shot.", shot.Summary);
        Assert.Empty(shot.Keys);
        var two = GraphicsRailShotBehavior.Describe([Person("zoom:7"), Person("zoom:8")], namesOn: true, rowUp: true);
        Assert.Equal(["zoom:7", "zoom:8"], two.Keys);
        Assert.Equal("2 named on screen.", two.Summary);
        Assert.Equal("Participant names are off for this scene.", GraphicsRailShotBehavior.Describe([Person("zoom:7")], namesOn: false, rowUp: true).Summary);
    }
}
