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

    [Fact]
    public void ReplacingALayoutWhoseTakeIsPendingIsBlocked()
    {
        // Re-review round 1, Important 1: cancel-first must not run while A's guarded Take awaits the core.
        var pending = GraphicsLayoutSelection.Resolve([A, B], "b", A, takePending: true);
        Assert.True(pending.ReplacesPrepared);
        Assert.True(pending.Blocked);
        Assert.False(GraphicsLayoutSelection.Resolve([A, B], "b", A, takePending: false).Blocked);
        // Taking the prepared layout itself is never blocked by its own pending Take.
        Assert.False(GraphicsLayoutSelection.Resolve([A, B], "a", A, takePending: true).Blocked);
    }

    [Fact]
    public void ALayoutPreparedElsewhereBecomesTheSelection()
    {
        // Re-review round 1, Important 2: a Shift+F hotkey (or API) prepares A while B is selected.
        Assert.Equal("a", GraphicsLayoutSelection.FollowPrepared("b", lastPreparedId: "", preparedId: "a"));
        // Once followed, the operator may select another card; the same prepared layout does not pull it back.
        Assert.Equal("b", GraphicsLayoutSelection.FollowPrepared("b", lastPreparedId: "a", preparedId: "a"));
        // Nothing prepared, or the prepare released: the selection stands.
        Assert.Equal("b", GraphicsLayoutSelection.FollowPrepared("b", lastPreparedId: "a", preparedId: null));
        // A different layout prepared later is followed again.
        Assert.Equal("c", GraphicsLayoutSelection.FollowPrepared("b", lastPreparedId: "a", preparedId: "c"));
    }
}
