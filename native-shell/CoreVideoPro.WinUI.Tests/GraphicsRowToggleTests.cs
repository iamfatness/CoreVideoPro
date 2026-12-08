using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>graphics.row.toggle: Hide when any instance of the row is on Program, else Show. A names
/// list hides the visible name and the next toggle shows the NEXT name (Review Focus 5).</summary>
public sealed class GraphicsRowToggleTests
{
    private static GraphicsPlaylistRow Names() => new()
    {
        Id = "names", Kind = GraphicsPlaylistRow.Title, Name = "Names",
        Variants = [new GraphicsPlaylistVariant { Id = "a", Name = "Ada" }, new GraphicsPlaylistVariant { Id = "b", Name = "Bo" }, new GraphicsPlaylistVariant { Id = "c", Name = "Cy" }]
    };

    [Fact]
    public void APlainRowIgnoresAStraySourceIdSoAToggleStillHides()
    {
        // T8 deferred minor, fixed with I2: a stray sourceId on a one-instance row used to plan a replayed Show.
        var plain = new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "Title" };
        Assert.True(GraphicsRowToggle.Plan(plain, [""], "zoom:7", null).Hide);
        Assert.Equal(1, GraphicsRowToggle.HideCount(plain, [""], "zoom:7"));
        Assert.False(GraphicsRowToggle.UsesSource(plain));
        Assert.True(GraphicsRowToggle.UsesSource(Names()));
    }

    [Fact]
    public void RowNotOnProgramShows()
    {
        var plan = GraphicsRowToggle.Plan(Names(), [], "", null);
        Assert.False(plan.Hide);
        Assert.Equal("variant:a", plan.ShowSourceId);
    }

    [Fact]
    public void RowOnProgramHidesEveryOnAirInstance()
    {
        var plan = GraphicsRowToggle.Plan(Names(), ["variant:b"], "", null);
        Assert.True(plan.Hide);
    }

    [Fact]
    public void NextToggleAfterHidingShowsTheNextName()
    {
        var row = Names();
        // "a" was shown, then hidden: nothing on Program, memory says a.
        var plan = GraphicsRowToggle.Plan(row, [], "", "variant:a");
        Assert.False(plan.Hide);
        Assert.Equal("variant:b", plan.ShowSourceId);
        // Past the last name it wraps.
        Assert.Equal("variant:a", GraphicsRowToggle.Plan(row, [], "", "variant:c").ShowSourceId);
    }

    [Fact]
    public void GivenSourceIsUsedVerbatimWhenShowing()
        => Assert.Equal("variant:c", GraphicsRowToggle.Plan(Names(), [], "variant:c", "variant:a").ShowSourceId);

    [Fact]
    public void GuestWithSourceOnProgramHidesJustThatOne()
    {
        var guest = new GraphicsPlaylistRow { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest" };
        var plan = GraphicsRowToggle.Plan(guest, ["zoom:1", "zoom:2"], "zoom:2", null);
        Assert.True(plan.Hide);
        Assert.Equal("zoom:2", plan.HideSourceId);
        Assert.Equal("", GraphicsRowToggle.Plan(guest, ["zoom:1", "zoom:2"], "", null).HideSourceId);
    }

    [Fact]
    public void PlainRowShowsWithNoSource()
    {
        var plan = GraphicsRowToggle.Plan(new GraphicsPlaylistRow { Id = "t", Kind = GraphicsPlaylistRow.Title, Name = "T" }, [], "", null);
        Assert.False(plan.Hide); Assert.Equal("", plan.ShowSourceId);
    }

    private static GraphicsPlaylistRow GuestRow() => new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest" };

    [Fact]
    public void TogglingANamedGuestNotOnProgramShowsItAndLeavesOthers()
    {
        var plan = GraphicsRowToggle.Plan(GuestRow(), ["zoom:1"], "zoom:2", null);
        Assert.False(plan.Hide);
        Assert.Equal("zoom:2", plan.ShowSourceId);
    }

    [Fact]
    public void TogglingANamedGuestOnProgramHidesOnlyIt()
    {
        var plan = GraphicsRowToggle.Plan(GuestRow(), ["zoom:1", "zoom:2"], "zoom:1", null);
        Assert.True(plan.Hide);
        Assert.Equal("zoom:1", plan.HideSourceId);
    }

    [Fact] public void TileNamesRowTogglesAsAPlainShowNeverAHide()
    {
        var row = new GraphicsPlaylistRow { Id = "tile-names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names", Hotkey = "F6" };
        var plan = GraphicsRowToggle.Plan(row, [], "", null);
        Assert.False(plan.Hide); Assert.Equal("", plan.ShowSourceId);
    }
}
