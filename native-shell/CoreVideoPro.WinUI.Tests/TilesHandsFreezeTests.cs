using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public class TilesHandsFreezeTests
{
    private static readonly string[] AB = ["a", "b"];

    [Fact]
    public void FreezeHoldsWhileOnProgram()
    {
        var f = new TilesHandsFreeze();
        Assert.Equal(AB, f.Members("s", false, AB, AB));
        Assert.Equal(AB, f.Members("s", true, AB, AB));
        Assert.Equal(AB, f.Members("s", true, ["c"], ["a", "b", "c"]));
    }
    [Fact]
    public void FreezeDropsMembersWhoLeave()
    {
        var f = new TilesHandsFreeze();
        f.Members("s", true, AB, AB);
        Assert.Equal(new[] { "a" }, f.Members("s", true, ["c"], ["a"]));
    }
    [Fact]
    public void FreezeReleasesOnCutAway()
    {
        var f = new TilesHandsFreeze();
        f.Members("s", true, AB, AB);
        Assert.Equal(new[] { "c" }, f.Members("s", false, ["c"], ["c"]));
        Assert.Equal(new[] { "c" }, f.Members("s", true, ["c"], ["c"]));
        Assert.Equal(new[] { "c" }, f.Members("s", true, ["d"], ["c", "d"]));
    }
    [Fact]
    public void FreezeReturnsAMemberWhoComesBackWhileStillOnProgram()
    {
        var f = new TilesHandsFreeze();
        f.Members("s", true, AB, AB);
        Assert.Equal(new[] { "a" }, f.Members("s", true, ["c"], ["a"]));
        Assert.Equal(AB, f.Members("s", true, ["c"], ["a", "b"]));
    }
    [Fact]
    public void FreezeIsPerScene()
    {
        var f = new TilesHandsFreeze();
        f.Members("x", true, AB, AB);
        Assert.Equal(new[] { "c" }, f.Members("y", true, ["c"], ["a", "b", "c"]));
        Assert.Equal(AB, f.Members("x", true, ["c"], ["a", "b", "c"]));
    }
    [Fact]
    public void FreezeSeedsFromWhatPreviewWasSentAndNeverAdds()
    {
        var f = new TilesHandsFreeze();
        Assert.Equal(AB, f.Members("s", true, ["a", "b", "c"], ["a", "b", "c"], seed: AB));
        Assert.Equal(new[] { "a" }, f.Members("s", true, ["a", "c"], ["a", "c"], seed: AB));
    }
}
