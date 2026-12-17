using System.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.ViewModels.Transport;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

// Lossless cold cut Task 7: while the core holds the outgoing shot for a cold clip
// (takeTransition.status == "warming"), the Take button reads "Taking…", the status
// names exactly what the core lists in takeTransition.coldSourceIds, and the rail's
// red Program tally stays on the scene still on air.
public sealed class ColdTakeIndicatorTests
{
    private static readonly Dictionary<string, string> Bin = new()
    {
        ["intro"] = "Intro.mp4",
        ["bumper"] = "Bumper.mov",
        ["bg"] = "Studio loop",
        ["bed"] = "Bed.wav"
    };

    private static string? Name(string assetId) => Bin.GetValueOrDefault(assetId);

    private static NativeMediaCoreStateSnapshot Snapshot(
        string? status, string[]? cold = null, string? sceneId = "clip-scene", string? onAir = "host-scene") =>
        new()
        {
            SceneId = sceneId,
            OnAirSceneId = onAir,
            TakeTransition = status is null ? null : new NativeTakeTransitionState
            {
                OperationId = "take-7", Mode = "cut", Status = status,
                ColdSourceIds = cold ?? (status == "warming" ? ["media:intro"] : [])
            }
        };

    [Fact]
    public void AWarmingTakeShowsTakingAndNamesTheClipTheCoreWaitsFor()
    {
        var indicator = new ColdTakeIndicator();

        var step = indicator.Observe(Snapshot("warming", ["media:intro"]), Name, "Program ready");

        Assert.True(indicator.IsTakeWarming);
        Assert.Equal("Taking…", indicator.TakeButtonLabel);
        Assert.Equal("Waiting for Intro.mp4 to be ready", step.CommandStatus);
    }

    [Fact]
    public void AWarmClipOnTheIncomingSceneIsNeverNamedWhenOnlyTheBackgroundIsCold()
    {
        // The incoming scene carries a cued (warm) Intro.mp4 and a cold background. The core lists
        // only the background, so the status must not mention the warm clip.
        var indicator = new ColdTakeIndicator();

        var step = indicator.Observe(Snapshot("warming", ["background:bg"]), Name, "Program ready");

        Assert.Equal("Waiting for Studio loop to be ready", step.CommandStatus);
        Assert.DoesNotContain("Intro.mp4", step.CommandStatus);
    }

    [Fact]
    public void TheTakeLabelAndOnlyItsOwnStatusAreRestoredWhenTheClipIsReady()
    {
        var indicator = new ColdTakeIndicator();
        var waiting = indicator.Observe(Snapshot("warming"), Name, "Program ready").CommandStatus!;

        var released = indicator.Observe(Snapshot("active", onAir: "clip-scene"), Name, waiting);

        Assert.False(indicator.IsTakeWarming);
        Assert.Equal("Take", indicator.TakeButtonLabel);
        Assert.Equal(string.Empty, released.CommandStatus);
    }

    [Fact]
    public void AStatusSomethingElseSetDuringTheHoldIsLeftAlone()
    {
        var indicator = new ColdTakeIndicator();
        indicator.Observe(Snapshot("warming", ["media:intro", "media:bumper"]), Name, "Program ready");

        // The core narrowed its list, but the operator's status replaced ours: keep theirs.
        var narrowed = indicator.Observe(Snapshot("warming", ["media:bumper"]), Name, "Lower third shown");
        var released = indicator.Observe(Snapshot("completed", onAir: "clip-scene"), Name, "Lower third shown");

        Assert.Null(narrowed.CommandStatus);
        Assert.False(indicator.IsTakeWarming);
        Assert.Null(released.CommandStatus);
    }

    [Fact]
    public void TheStatusFollowsTheCoreAsItsListNarrowsAndIsNotRewrittenWhenUnchanged()
    {
        var indicator = new ColdTakeIndicator();
        var first = indicator.Observe(Snapshot("warming", ["media:intro", "background:bg"]), Name, "Program ready");
        Assert.Equal("Waiting for Intro.mp4 and 1 more to be ready", first.CommandStatus);

        var same = indicator.Observe(Snapshot("warming", ["media:intro", "background:bg"]), Name, first.CommandStatus!);
        Assert.Null(same.CommandStatus);

        var narrowed = indicator.Observe(Snapshot("warming", ["background:bg"]), Name, first.CommandStatus!);
        Assert.Equal("Waiting for Studio loop to be ready", narrowed.CommandStatus);
        Assert.True(indicator.IsTakeWarming);
    }

    [Fact]
    public void ATakeThatIsNotWarmingChangesNothing()
    {
        var indicator = new ColdTakeIndicator();
        foreach (var status in new string?[] { null, "idle", "active", "completed" })
        {
            var step = indicator.Observe(Snapshot(status), Name, "Program updated");
            Assert.False(indicator.IsTakeWarming);
            Assert.Equal("Take", indicator.TakeButtonLabel);
            Assert.Null(step.CommandStatus);
        }
    }

    [Theory]
    [InlineData(new string[0], "Waiting for media to be ready")]
    [InlineData(new[] { "media:intro" }, "Waiting for Intro.mp4 to be ready")]
    [InlineData(new[] { "background:bg" }, "Waiting for Studio loop to be ready")]
    [InlineData(new[] { "media:intro", "media:bumper" }, "Waiting for Intro.mp4 and 1 more to be ready")]
    [InlineData(new[] { "media:intro", "media:bumper", "media:bed" }, "Waiting for Intro.mp4 and 2 more to be ready")]
    // Anything the shell cannot name still counts toward "and N more"; the first it can name leads.
    [InlineData(new[] { "media:deleted", "media:bumper" }, "Waiting for Bumper.mov and 1 more to be ready")]
    [InlineData(new[] { "media:deleted" }, "Waiting for media to be ready")]
    [InlineData(new[] { "media:deleted", "background:gone" }, "Waiting for media to be ready")]
    [InlineData(new[] { "capture:cam1" }, "Waiting for media to be ready")]
    public void TheStatusNamesTheFirstNamedSourceAndCountsTheRest(string[] coldSourceIds, string expected) =>
        Assert.Equal(expected, ColdTakeIndicator.WaitingStatus(coldSourceIds, Name));

    [Theory]
    [InlineData("media:intro", "intro")]
    [InlineData("background:bg", "bg")]
    [InlineData("background:", null)]
    [InlineData("media:", null)]
    [InlineData("capture:cam1", null)]
    public void ASourceIdResolvesToItsMediaAsset(string sourceId, string? assetId) =>
        Assert.Equal(assetId, ColdTakeIndicator.AssetIdOf(sourceId));

    [Fact]
    public void TheTakeButtonLabelIsNotifiedWhenWarmingChanges()
    {
        var indicator = new ColdTakeIndicator();
        var changed = new List<string?>();
        ((INotifyPropertyChanged)indicator).PropertyChanged += (_, e) => changed.Add(e.PropertyName);

        indicator.Observe(Snapshot("warming"), Name, "Program ready");

        Assert.Contains(nameof(ColdTakeIndicator.IsTakeWarming), changed);
        Assert.Contains(nameof(ColdTakeIndicator.TakeButtonLabel), changed);
    }

    [Fact]
    public void TheProgramTallyFollowsTheSceneTheCoreReportsOnAir()
    {
        var indicator = new ColdTakeIndicator();

        // The shell swapped ActiveSceneId to the clip scene at the press; the core still airs the host.
        var held = indicator.Observe(Snapshot("warming"), Name, "Program ready");
        Assert.True(held.ProgramTallyChanged);
        Assert.Equal("host-scene", indicator.ProgramTallySceneId("clip-scene"));

        var again = indicator.Observe(Snapshot("warming"), Name, "x");
        Assert.False(again.ProgramTallyChanged);

        var released = indicator.Observe(Snapshot("active", onAir: "clip-scene"), Name, "x");
        Assert.True(released.ProgramTallyChanged);
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));
    }

    [Fact]
    public void AnOlderCoreThatReportsNoOnAirSceneKeepsTheTallyOnActiveScene()
    {
        var indicator = new ColdTakeIndicator();

        indicator.Observe(Snapshot(null, onAir: null), Name, "x");
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));

        indicator.Observe(Snapshot(null, onAir: ""), Name, "x");
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));
    }

    [Fact]
    public void ACoreThatStopsDropsTheHoldAndTheReportedOnAirScene()
    {
        var indicator = new ColdTakeIndicator();
        var waiting = indicator.Observe(Snapshot("warming"), Name, "Program ready").CommandStatus!;

        var reset = indicator.Reset(waiting);

        Assert.False(indicator.IsTakeWarming);
        Assert.Equal(string.Empty, reset.CommandStatus);
        Assert.True(reset.ProgramTallyChanged);
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));
        Assert.False(indicator.Reset("Program ready").ProgramTallyChanged);
    }

    // #1416: the scene rail (StudioViewModel.RefreshSceneItems) lights red on the scene the core
    // reports on air and green on Preview. During a cold hold the shell already swapped
    // ActiveSceneId to the incoming scene, but red stays on the outgoing scene until the release.
    [Fact]
    public void TheSceneRailKeepsRedOnTheSceneStillOnAirThroughAColdHold()
    {
        var indicator = new ColdTakeIndicator();
        var held = indicator.Observe(Snapshot("warming"), Name, "x");
        Assert.True(held.ProgramTallyChanged); // the rail is rebuilt now
        Assert.Equal(new SceneRailTally(true, false), SceneRailTally.Of("host-scene", indicator, "clip-scene", "next-scene"));
        Assert.Equal(new SceneRailTally(false, false), SceneRailTally.Of("clip-scene", indicator, "clip-scene", "next-scene"));
        Assert.Equal(new SceneRailTally(false, true), SceneRailTally.Of("next-scene", indicator, "clip-scene", "next-scene"));

        var released = indicator.Observe(Snapshot("active", onAir: "clip-scene"), Name, "x");
        Assert.True(released.ProgramTallyChanged); // and rebuilt again at the real cut
        Assert.Equal(new SceneRailTally(false, false), SceneRailTally.Of("host-scene", indicator, "clip-scene", "next-scene"));
        Assert.Equal(new SceneRailTally(true, false), SceneRailTally.Of("clip-scene", indicator, "clip-scene", "next-scene"));
    }

    [Fact]
    public void TheSceneRailFallsBackToActiveSceneOnACoreThatReportsNoOnAirScene()
    {
        var indicator = new ColdTakeIndicator();
        indicator.Observe(Snapshot(null, onAir: null), Name, "x");
        Assert.Equal(new SceneRailTally(true, false), SceneRailTally.Of("clip-scene", indicator, "clip-scene", "next-scene"));
        Assert.Equal(new SceneRailTally(false, false), SceneRailTally.Of("host-scene", indicator, "clip-scene", "next-scene"));
    }
}
