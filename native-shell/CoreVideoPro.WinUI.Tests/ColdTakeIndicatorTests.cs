using System.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels.Transport;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

// Lossless cold cut Task 7: while the core holds the outgoing shot for a cold clip
// (takeTransition.status == "warming"), the Take button reads "Taking…", the status
// names the clip, and the rail's red Program tally stays on the scene still on air.
public sealed class ColdTakeIndicatorTests
{
    private static NativeMediaCoreStateSnapshot Snapshot(string? status, string? sceneId = "clip-scene", string? onAir = "host-scene") =>
        new()
        {
            SceneId = sceneId,
            OnAirSceneId = onAir,
            TakeTransition = status is null ? null : new NativeTakeTransitionState { OperationId = "take-7", Mode = "cut", Status = status }
        };

    private static Func<string, string?, IReadOnlyList<string>> Names(params string[] names) => (_, _) => names;

    [Fact]
    public void AWarmingTakeShowsTakingAndNamesTheClip()
    {
        var indicator = new ColdTakeIndicator();
        string? incoming = null, outgoing = null;

        var step = indicator.Observe(Snapshot("warming"), (scene, onAir) =>
        {
            incoming = scene;
            outgoing = onAir;
            return ["Intro.mp4"];
        }, "Program ready");

        Assert.True(indicator.IsTakeWarming);
        Assert.Equal("Taking…", indicator.TakeButtonLabel);
        Assert.Equal("Waiting for Intro.mp4 to be ready", step.CommandStatus);
        Assert.Equal("clip-scene", incoming);
        Assert.Equal("host-scene", outgoing);
    }

    [Fact]
    public void TheTakeLabelAndOnlyItsOwnStatusAreRestoredWhenTheClipIsReady()
    {
        var indicator = new ColdTakeIndicator();
        var waiting = indicator.Observe(Snapshot("warming"), Names("Intro.mp4"), "Program ready").CommandStatus!;

        var released = indicator.Observe(Snapshot("active", onAir: "clip-scene"), Names("Intro.mp4"), waiting);

        Assert.False(indicator.IsTakeWarming);
        Assert.Equal("Take", indicator.TakeButtonLabel);
        Assert.Equal(string.Empty, released.CommandStatus);
    }

    [Fact]
    public void AStatusSomethingElseSetDuringTheHoldIsLeftAlone()
    {
        var indicator = new ColdTakeIndicator();
        indicator.Observe(Snapshot("warming"), Names("Intro.mp4"), "Program ready");

        var released = indicator.Observe(Snapshot("completed", onAir: "clip-scene"), Names(), "Lower third shown");

        Assert.False(indicator.IsTakeWarming);
        Assert.Null(released.CommandStatus);
    }

    [Fact]
    public void AHoldThatStaysUpDoesNotRewriteTheStatusOrResolveNamesAgain()
    {
        var indicator = new ColdTakeIndicator();
        var calls = 0;
        IReadOnlyList<string> Count(string _, string? __) { calls++; return ["Intro.mp4"]; }

        var first = indicator.Observe(Snapshot("warming"), Count, "Program ready");
        var second = indicator.Observe(Snapshot("warming"), Count, first.CommandStatus!);

        Assert.Equal(1, calls);
        Assert.Null(second.CommandStatus);
        Assert.True(indicator.IsTakeWarming);
    }

    [Fact]
    public void ATakeThatIsNotWarmingChangesNothing()
    {
        var indicator = new ColdTakeIndicator();
        foreach (var status in new string?[] { null, "idle", "active", "completed" })
        {
            var step = indicator.Observe(Snapshot(status), Names("Intro.mp4"), "Program updated");
            Assert.False(indicator.IsTakeWarming);
            Assert.Equal("Take", indicator.TakeButtonLabel);
            Assert.Null(step.CommandStatus);
        }
    }

    [Theory]
    [InlineData(new string[0], "Waiting for media to be ready")]
    [InlineData(new[] { "Intro.mp4" }, "Waiting for Intro.mp4 to be ready")]
    [InlineData(new[] { "Intro.mp4", "Bumper.mov" }, "Waiting for Intro.mp4 and 1 more to be ready")]
    [InlineData(new[] { "Intro.mp4", "Bumper.mov", "Bed.wav" }, "Waiting for Intro.mp4 and 2 more to be ready")]
    public void TheStatusNamesTheFirstClipAndCountsTheRest(string[] names, string expected) =>
        Assert.Equal(expected, ColdTakeIndicator.WaitingStatus(names));

    private static SourceRoute Route(string id, string participantId, SourceRouteMode mode = SourceRouteMode.Fixed) =>
        new() { Id = id, Mode = mode, ParticipantId = participantId };

    [Fact]
    public void TheClipsNamedAreTheIncomingScenesMediaNotAlreadyOnAir()
    {
        var names = new Dictionary<string, string> { ["intro"] = "Intro.mp4", ["bumper"] = "Bumper.mov", ["logo"] = "Logo loop" };
        var incoming = new[]
        {
            Route("guest", "zoom:42"),
            Route("logo", "media:logo"),     // already rolling on the scene still on air
            Route("intro", "media:intro"),
            Route("intro-again", "media:intro"),
            Route("ghost", "media:deleted"), // the bin cannot name it: left out, never guessed
            Route("bumper", "media:bumper"),
            Route("speaker", "media:not-fixed", SourceRouteMode.ActiveSpeaker)
        };
        var onAir = new[] { Route("logo", "media:logo"), Route("host", "zoom:1") };

        var cold = ColdTakeIndicator.ColdClipNames(incoming, onAir, id => names.GetValueOrDefault(id));

        Assert.Equal(["Intro.mp4", "Bumper.mov"], cold);
        Assert.Equal("Waiting for Intro.mp4 and 1 more to be ready", ColdTakeIndicator.WaitingStatus(cold));
        Assert.Empty(ColdTakeIndicator.ColdClipNames([Route("ghost", "media:deleted")], [], id => names.GetValueOrDefault(id)));
    }

    [Fact]
    public void TheTakeButtonLabelIsNotifiedWhenWarmingChanges()
    {
        var indicator = new ColdTakeIndicator();
        var changed = new List<string?>();
        ((INotifyPropertyChanged)indicator).PropertyChanged += (_, e) => changed.Add(e.PropertyName);

        indicator.Observe(Snapshot("warming"), Names("Intro.mp4"), "Program ready");

        Assert.Contains(nameof(ColdTakeIndicator.IsTakeWarming), changed);
        Assert.Contains(nameof(ColdTakeIndicator.TakeButtonLabel), changed);
    }

    [Fact]
    public void TheProgramTallyFollowsTheSceneTheCoreReportsOnAir()
    {
        var indicator = new ColdTakeIndicator();

        // The shell swapped ActiveSceneId to the clip scene at the press; the core still airs the host.
        var held = indicator.Observe(Snapshot("warming"), Names("Intro.mp4"), "Program ready");
        Assert.True(held.ProgramTallyChanged);
        Assert.Equal("host-scene", indicator.ProgramTallySceneId("clip-scene"));

        var again = indicator.Observe(Snapshot("warming"), Names("Intro.mp4"), "x");
        Assert.False(again.ProgramTallyChanged);

        var released = indicator.Observe(Snapshot("active", onAir: "clip-scene"), Names(), "x");
        Assert.True(released.ProgramTallyChanged);
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));
    }

    [Fact]
    public void AnOlderCoreThatReportsNoOnAirSceneKeepsTheTallyOnActiveScene()
    {
        var indicator = new ColdTakeIndicator();

        indicator.Observe(Snapshot(null, onAir: null), Names(), "x");
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));

        indicator.Observe(Snapshot(null, onAir: ""), Names(), "x");
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));
    }

    [Fact]
    public void ACoreThatStopsDropsTheHoldAndTheReportedOnAirScene()
    {
        var indicator = new ColdTakeIndicator();
        var waiting = indicator.Observe(Snapshot("warming"), Names("Intro.mp4"), "Program ready").CommandStatus!;

        var reset = indicator.Reset(waiting);

        Assert.False(indicator.IsTakeWarming);
        Assert.Equal(string.Empty, reset.CommandStatus);
        Assert.True(reset.ProgramTallyChanged);
        Assert.Equal("clip-scene", indicator.ProgramTallySceneId("clip-scene"));
        Assert.False(indicator.Reset("Program ready").ProgramTallyChanged);
    }
}
