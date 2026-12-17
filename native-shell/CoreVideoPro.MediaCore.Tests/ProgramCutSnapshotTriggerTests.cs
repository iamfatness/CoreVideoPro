using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

// #1415: the core stages a program-tally-fact on the tick Program first shows a new scene (for a
// cold Take, the hold's release). The bridge polls a snapshot at once on such a fact, so "Taking…"
// and the rail's Program tally follow the real cut instead of the next 250 ms poll.
public sealed class ProgramCutSnapshotTriggerTests
{
    private static ProgramTallyFact Fact(string epoch, string? programScene, long revision = 1) =>
        new(epoch, new TallyBus(revision, programScene, []), new TallyBus(revision, "pvw", []));

    [Fact]
    public void TheFirstFactOfACoreOnlyRecordsTheSceneOnAir()
    {
        var trigger = new ProgramCutSnapshotTrigger();
        Assert.False(trigger.Observe(Fact("e1", "a")));
    }

    [Fact]
    public void AFactShowingProgramOnAnotherSceneAsksForASnapshot()
    {
        var trigger = new ProgramCutSnapshotTrigger();
        trigger.Observe(Fact("e1", "a"));
        Assert.True(trigger.Observe(Fact("e1", "b", 2)));
    }

    [Fact]
    public void FactsForTheSameSceneDoNotAskAgain()
    {
        var trigger = new ProgramCutSnapshotTrigger();
        trigger.Observe(Fact("e1", "a"));
        Assert.True(trigger.Observe(Fact("e1", "b", 2)));
        Assert.False(trigger.Observe(Fact("e1", "b", 3))); // sources changed, scene did not
        Assert.False(trigger.Observe(Fact("e1", null, 4))); // a flash of an empty attribution
        Assert.True(trigger.Observe(Fact("e1", "a", 5)));
    }

    [Fact]
    public void ARespawnedCoreStartsOver()
    {
        var trigger = new ProgramCutSnapshotTrigger();
        trigger.Observe(Fact("e1", "a"));
        Assert.False(trigger.Observe(Fact("e2", "b")));
        Assert.True(trigger.Observe(Fact("e2", "c", 2)));
    }
}
