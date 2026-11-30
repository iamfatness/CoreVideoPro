using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 14: the Shot layout card menu, as data.</summary>
public sealed class ShotLayoutMenuBuilderTests
{
    [Fact]
    public void ShotLayoutMenuOrderMatchesTheSpec()
    {
        var items = ShotLayoutMenuBuilder.BuildItems(new("two-up", false, false));
        Assert.Equal(["Cue", "Cue and Take", "Edit layout…", "", "Remove…"], items.Select(i => i.Text));
        Assert.Equal(["graphics.layout.cue", "graphics.layout.take", "local.layout.edit", null, "graphics.layout.remove"], items.Select(i => i.ActionId));
        Assert.True(items[3].Separator);
        Assert.All(items.Where(i => !i.Separator), i => { Assert.True(i.Enabled); Assert.Equal(["two-up"], i.Args); });
        Assert.True(items[4].Confirm);
        Assert.Equal(1, items.Count(i => i.Confirm));
    }

    [Theory]
    [InlineData(true, false, "Cued: cancel it first")]
    [InlineData(false, true, "Take in progress")]
    [InlineData(true, true, "Take in progress")]
    public void RemoveDisabledWithReasonWhileCuedOrTaking(bool cued, bool taking, string reason)
    {
        var remove = ShotLayoutMenuBuilder.BuildItems(new("a", cued, taking))[^1];
        Assert.False(remove.Enabled);
        Assert.Equal(reason, remove.DisabledReason);
        Assert.Contains(reason, remove.DisplayText);
    }

    [Fact]
    public void CueAndCueAndTakeDisabledWithTheRailReasonWhileAnotherLayoutsTakeIsPending()
    {
        var items = ShotLayoutMenuBuilder.BuildItems(new("b", false, true, BlockedByPending: true));
        Assert.All(items.Take(2), i => { Assert.False(i.Enabled); Assert.Equal(CoreVideoPro.MediaCore.Services.GraphicsLayoutSelection.BlockedReason, i.DisabledReason); Assert.Contains(i.DisabledReason!, i.DisplayText); });
        Assert.True(items[2].Enabled);
        // The pending layout's own card is not blocked.
        Assert.All(ShotLayoutMenuBuilder.BuildItems(new("a", true, true)).Take(2), i => Assert.True(i.Enabled));
    }

    [Fact]
    public void NoSafetyViolations()
    {
        bool[] flags = [false, true];
        foreach (var cued in flags) foreach (var taking in flags) foreach (var blocked in flags)
        {
            var items = ShotLayoutMenuBuilder.BuildItems(new("a", cued, taking, blocked));
            Assert.Empty(ContextMenuSafety.Violations(items));
            Assert.All(items.Where(i => !i.Enabled && !i.Separator), i => Assert.False(string.IsNullOrEmpty(i.DisabledReason)));
        }
        Assert.Equal("Cue and Take", ShotLayoutMenuBuilder.BuildItems(new("a", false, false))[1].Text);
    }

    [Fact] public void ATileNamesOnlyLayoutDisablesCueAndCueAndTakeWithItsReason()
    {
        var items = ShotLayoutMenuBuilder.BuildItems(new("names", false, false, BlockedReason: GraphicsPlayoutService.TileNamesLayoutNotYet));
        foreach (var text in new[] { "Cue", "Cue and Take" })
        {
            var item = items.Single(i => i.Text == text);
            Assert.False(item.Enabled); Assert.Equal(GraphicsPlayoutService.TileNamesLayoutNotYet, item.DisabledReason);
        }
        Assert.True(items.Single(i => i.Text == "Edit layout…").Enabled);
    }
}
