using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class GraphicsLayoutSelectionTests
{
    private static readonly ShotLayout A = new() { Id = "a", Name = "A", RowIds = ["r"], RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["r"] = new() } };
    private static readonly ShotLayout B = new() { Id = "b", Name = "B" };
    private static readonly ShotLayout GuardedB = B with { RowIds = ["r"], RowSettings = new Dictionary<string, ShotLayoutRowSettings> { ["r"] = new() } };

    [Fact]
    public void NothingSelectedOrPreparedTargetsNothing()
    {
        var s = GraphicsLayoutSelection.Resolve([A, B], "", null);
        Assert.Null(s.Target);
        Assert.False(s.TakeOffered);
    }

    [Fact]
    public void ThePreparedLayoutIsTheTargetWhenNothingIsSelected()
    {
        var s = GraphicsLayoutSelection.Resolve([A, B], "", A);
        Assert.Same(A, s.Target);
        Assert.True(s.TakeOffered);
        Assert.False(s.ReplacesPrepared);
    }

    [Fact]
    public void TheSelectedCardWinsOverAPreparedLayout()
    {
        // Review Task 4, Important 1: guarded A prepared, operator selects B -> Cue and Take act on B.
        var s = GraphicsLayoutSelection.Resolve([A, B], "b", A);
        Assert.Same(B, s.Target);
        Assert.True(s.TakeOffered); // B is unguarded: Cue and Take cues B then takes
        Assert.True(s.ReplacesPrepared);
    }

    [Fact]
    public void AGuardedSelectionOffersOnlyCueUntilItIsPrepared()
    {
        var s = GraphicsLayoutSelection.Resolve([A, GuardedB], "b", A);
        Assert.Same(GuardedB, s.Target);
        Assert.False(s.TakeOffered);
        Assert.True(s.ReplacesPrepared);
        var prepared = GraphicsLayoutSelection.Resolve([A, GuardedB], "b", GuardedB);
        Assert.True(prepared.TakeOffered);
        Assert.False(prepared.ReplacesPrepared);
    }

    [Fact]
    public void ASelectionThatNoLongerExistsFallsBackToThePreparedLayout()
    {
        var s = GraphicsLayoutSelection.Resolve([A], "gone", A);
        Assert.Same(A, s.Target);
    }
}
