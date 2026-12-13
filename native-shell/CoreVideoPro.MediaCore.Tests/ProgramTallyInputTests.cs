using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class ProgramTallyInputTests
{
    private sealed class ManualClock : TimeProvider
    {
        private sealed class Timer(ManualClock owner, TimerCallback cb, object? state, long due) : ITimer
        {
            public long Due = due;
            public bool Disposed;
            public void Fire() => cb(state);
            public bool Change(TimeSpan dueTime, TimeSpan period) => true;
            public void Dispose() { Disposed = true; owner._timers.Remove(this); }
            public ValueTask DisposeAsync() { Dispose(); return ValueTask.CompletedTask; }
        }

        private readonly List<Timer> _timers = [];
        private long _nowMs;

        public override ITimer CreateTimer(TimerCallback callback, object? state, TimeSpan dueTime, TimeSpan period)
        {
            var t = new Timer(this, callback, state, _nowMs + (long)dueTime.TotalMilliseconds);
            _timers.Add(t);
            return t;
        }

        public void Advance(int ms)
        {
            _nowMs += ms;
            foreach (var t in _timers.Where(t => t.Due <= _nowMs).ToList())
            {
                t.Disposed = true;
                _timers.Remove(t);
                t.Fire();
            }
        }
    }

    private static TallyBus Bus(long rev, string? scene, params string[] sources) => new(rev, scene, sources);
    private static ProgramTallyFact Fact(string epoch, TallyBus program, TallyBus? preview = null) =>
        new(epoch, program, preview ?? Bus(0, null));

    private static NativeMediaCoreStateSnapshot Snapshot(long programRev, params string[] programSources) =>
        new()
        {
            ProgramFrame = new NativeMediaCoreProgramFrame
            {
                RenderPlanId = "p", Health = "live", SceneId = "s", Revision = programRev,
                VideoSources = programSources.Select(id => new NativeMediaCoreRenderedVideoSource { SourceId = id }).ToList(),
            },
        };

    [Fact]
    public void SnapshotBackstopUsesTheTallyPreviewBusWhenTheCoreSendsIt()
    {
        // #1426 fix round 1: the fact's preview list is the core's tally Preview bus (its own revision). The snapshot
        // backstop must read the same bus, or a previewFrame revision would replace it with the rendered Preview alone.
        var input = new ProgramTallyInput();
        input.OfferFact(Fact("e1", Bus(4, "a", "zoom:101"), Bus(12, "a", "zoom:101", "zoom:102")));
        var snapshot = Snapshot(4, "zoom:101") with
        {
            PreviewFrame = new NativeMediaCorePreviewFrame
            {
                SceneId = "a", Revision = 30,
                VideoSources = [new NativeMediaCoreRenderedVideoSource { SourceId = "zoom:101" }],
            },
            TallyPreview = new NativeMediaCoreTallyPreview { SceneId = "a", Revision = 12, Sources = ["zoom:101", "zoom:102"] },
        };
        input.OfferSnapshot("e1", snapshot);
        Assert.True(input.Current.Preview.SetEquals(["zoom:101", "zoom:102"]), "the backstop dropped the pending Take's source");

        // A newer tally revision from the snapshot (a dropped fact) still repairs.
        input.OfferSnapshot("e1", snapshot with { TallyPreview = new NativeMediaCoreTallyPreview { SceneId = "a", Revision = 13, Sources = ["zoom:101"] } });
        Assert.True(input.Current.Preview.SetEquals(["zoom:101"]));
    }

    [Fact]
    public void ParsesTheCoreTimingStampsAndCarriesThemIntoLastChange()
    {
        // Fix round 2: the core's QPC stamps (stage time; Program delivery time when Program moved) reach the log line.
        const string line = """{"type":"program-tally-fact","coreEpoch":"e1","stagedQpcMs":1234.5,"program":{"revision":5,"sceneId":"a","sources":["zoom:1"],"deliveredQpcMs":1220.25},"preview":{"revision":2,"sceneId":"b","sources":[]}}""";
        var fact = CoreProtocolParser.TryParseProgramTallyFact(line)!;
        Assert.Equal(1234.5, fact.CoreStagedQpcMs);
        Assert.Equal(1220.25, fact.ProgramDeliveredQpcMs);
        var input = new ProgramTallyInput();
        input.OfferFact(fact);
        Assert.Equal(1234.5, input.LastChange.CoreStagedQpcMs);
        Assert.Equal(1220.25, input.LastChange.ProgramDeliveredQpcMs);

        // An older core sends neither stamp.
        var old = CoreProtocolParser.TryParseProgramTallyFact("""{"type":"program-tally-fact","coreEpoch":"e1","program":{"revision":6,"sceneId":"a","sources":[]},"preview":{"revision":3,"sceneId":"b","sources":[]}}""")!;
        Assert.Null(old.CoreStagedQpcMs);
        Assert.Null(old.ProgramDeliveredQpcMs);
    }

    [Fact]
    public void LastChangeSaysHowAndWhenTheListsLastChanged()
    {
        var input = new ProgramTallyInput();
        Assert.Equal("none", input.LastChange.Via);

        var before = System.Diagnostics.Stopwatch.GetTimestamp();
        input.OfferFact(Fact("e1", Bus(3, "a", "zoom:1"), Bus(2, "b", "zoom:2")));
        var change = input.LastChange;
        Assert.Equal(("fact", 3L, 2L), (change.Via, change.ProgramRevision, change.PreviewRevision));
        Assert.InRange(change.ReceivedTimestamp, before, System.Diagnostics.Stopwatch.GetTimestamp());

        // A newer revision with the same lists is no change: LastChange stays the fact.
        input.OfferSnapshot("e1", Snapshot(4, "zoom:1"));
        Assert.Same(change, input.LastChange);

        input.OfferSnapshot("e1", Snapshot(5, "zoom:9"));
        Assert.Equal(("snapshot", 5L), (input.LastChange.Via, input.LastChange.ProgramRevision));
    }

    [Fact]
    public void ParsesProgramTallyFact()
    {
        const string line = """{"type":"program-tally-fact","coreEpoch":"e1","program":{"revision":5,"sceneId":"a","sources":["zoom:1","cam"]},"preview":{"revision":2,"sceneId":"b","sources":[]}}""";
        var fact = CoreProtocolParser.TryParseProgramTallyFact(line);
        Assert.NotNull(fact);
        Assert.Equal("e1", fact!.CoreEpoch);
        Assert.Equal(5, fact.Program.Revision);
        Assert.Equal("a", fact.Program.SceneId);
        Assert.Equal(["zoom:1", "cam"], fact.Program.Sources);
        Assert.Equal(2, fact.Preview.Revision);
        Assert.Empty(fact.Preview.Sources);
    }

    [Fact]
    public void IgnoresLinesWithIdOrWrongType()
    {
        const string good = """{"type":"program-tally-fact","coreEpoch":"e1","program":{"revision":1,"sources":[]},"preview":{"revision":1,"sources":[]}}""";
        Assert.NotNull(CoreProtocolParser.TryParseProgramTallyFact(good));
        Assert.Null(CoreProtocolParser.TryParseProgramTallyFact(good.Replace("{\"type\"", "{\"id\":\"7\",\"type\"")));
        Assert.Null(CoreProtocolParser.TryParseProgramTallyFact(good.Replace("\"type\":\"program-tally-fact\"", "\"type\":\"other\"")));
        Assert.Null(CoreProtocolParser.TryParseProgramTallyFact("""{"type":"program-tally-fact","coreEpoch":"e1"}"""));
        Assert.Null(CoreProtocolParser.TryParseProgramTallyFact("{not json program-tally-fact"));
    }

    [Fact]
    public void OlderSnapshotRevisionNeverOverridesNewerFact()
    {
        using var input = new ProgramTallyInput();
        Assert.True(input.OfferFact(Fact("e", Bus(5, "s", "new"))));
        Assert.False(input.OfferSnapshot("e", Snapshot(4, "old")));
        Assert.Equal(["new"], input.Current.Program);
    }

    [Fact]
    public void SnapshotRepairsDroppedFact()
    {
        using var input = new ProgramTallyInput();
        input.OfferFact(Fact("e", Bus(5, "s", "a")));
        Assert.True(input.OfferSnapshot("e", Snapshot(6, "b")));
        Assert.Equal(["b"], input.Current.Program);
    }

    [Fact]
    public void NewCoreEpochResetsRevisionGate()
    {
        using var input = new ProgramTallyInput();
        input.OfferFact(Fact("A", Bus(9, "s", "old")));
        Assert.True(input.OfferFact(Fact("B", Bus(1, "s", "fresh"))));
        Assert.Equal(["fresh"], input.Current.Program);
    }

    [Fact]
    public void ChangedFiresOnlyWhenSetsDiffer()
    {
        using var input = new ProgramTallyInput();
        var count = 0;
        input.Changed += () => count++;
        input.OfferFact(Fact("e", Bus(1, "s", "a")));
        Assert.Equal(1, count);
        input.OfferFact(Fact("e", Bus(2, "s", "a"))); // new revision, same set
        Assert.Equal(1, count);
        input.OfferFact(Fact("e", Bus(2, "s", "b"))); // stale revision
        Assert.Equal(1, count);
        input.OfferFact(Fact("e", Bus(3, "s", "b")));
        Assert.Equal(2, count);
        input.Reset();
        Assert.Equal(3, count);
        Assert.Empty(input.Current.Program);
    }

    [Fact]
    public void EmptyListSameSceneHoldsUpTo500ms()
    {
        var clock = new ManualClock();
        using var input = new ProgramTallyInput(clock);
        var count = 0;
        input.Changed += () => count++;
        input.OfferFact(Fact("e", Bus(1, "s", "a")));
        input.OfferFact(Fact("e", Bus(2, "s")));
        clock.Advance(499);
        Assert.Equal(["a"], input.Current.Program);
        Assert.Equal(1, count);
        input.OfferFact(Fact("e", Bus(3, "s", "a"))); // refill ends the hold
        clock.Advance(1000);
        Assert.Equal(["a"], input.Current.Program);
        Assert.Equal(1, count);
    }

    [Fact]
    public void EmptyListAfter500msApplies()
    {
        var clock = new ManualClock();
        using var input = new ProgramTallyInput(clock);
        var count = 0;
        input.Changed += () => count++;
        input.OfferFact(Fact("e", Bus(1, "s", "a")));
        input.OfferFact(Fact("e", Bus(2, "s")));
        input.OfferFact(Fact("e", Bus(3, "s"))); // a second empty does not extend the hold
        clock.Advance(500);
        Assert.Empty(input.Current.Program);
        Assert.Equal(2, count);
    }

    [Fact]
    public void EmptyListForNewSceneAppliesAtOnce()
    {
        var clock = new ManualClock();
        using var input = new ProgramTallyInput(clock);
        input.OfferFact(Fact("e", Bus(1, "s", "a")));
        input.OfferFact(Fact("e", Bus(2, "other")));
        Assert.Empty(input.Current.Program);
    }

    [Fact]
    public void ProgramAndPreviewHoldIndependently()
    {
        var clock = new ManualClock();
        using var input = new ProgramTallyInput(clock);
        input.OfferFact(Fact("e", Bus(1, "s", "a"), Bus(1, "p", "b")));
        input.OfferFact(Fact("e", Bus(2, "s", "a"), Bus(2, "q"))); // preview scene changed to empty
        Assert.Equal(["a"], input.Current.Program);
        Assert.Empty(input.Current.Preview);
    }
}
