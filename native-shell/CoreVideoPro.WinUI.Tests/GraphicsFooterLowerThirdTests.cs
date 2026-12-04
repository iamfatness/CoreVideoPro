using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P2 Task 6 round 3: the footer Lower third button says what a press does. A held lower third (suspended
/// under a Full screen) toggles off, so it reads "LT out", the same rule as the toggle (GuestLowerThirdUp).</summary>
public sealed class GraphicsFooterLowerThirdTests
{
    private static readonly GraphicsPlaylistRow[] Rows = [new() { Id = "guest", Kind = GraphicsPlaylistRow.Guest, Name = "Guest name" },
        new() { Id = "sponsor", Kind = GraphicsPlaylistRow.Sponsor, Name = "Sponsor card" }];
    // A real source instance id (playlist-<row>-<12 hex>): playout credits only exact ids to a row (edit round trip, review round 2).
    private static readonly string GuestInstance = GraphicsPlayoutService.InstanceIdFor("guest", "zoom:ada");
    private static GraphicsStripItem Item(string id, string rowId, string held = "") =>
        new(id, rowId, "playlist", rowId, "", 1, held.Length > 0 ? "suspended" : "visible", false, false, Held: held, HeldBy: held.Length > 0 ? "Sponsor card" : "");

    [Fact]
    public void AHeldLowerThirdReadsLtOutAndHeld()
    {
        var strip = new GraphicsStripState { OnProgram = [Item("playlist-sponsor", "sponsor")], Held = [Item(GuestInstance, "guest", "suspended")] };
        Assert.Equal("LT out", StudioViewModel.FooterLowerThirdLabelFor(strip, Rows));
        Assert.Equal("Held", StudioViewModel.FooterLowerThirdStatusFor(strip, Rows, true, "Ready"));
        Assert.True(GraphicsPlayoutService.GuestLowerThirdUp(strip, Rows)); // the toggle's rule: the press hides it
    }

    [Fact]
    public void OnAirAndIdleLabelsAreUnchanged()
    {
        var onAir = new GraphicsStripState { OnProgram = [Item(GuestInstance, "guest")] };
        Assert.Equal("LT out", StudioViewModel.FooterLowerThirdLabelFor(onAir, Rows));
        Assert.Equal("On air", StudioViewModel.FooterLowerThirdStatusFor(onAir, Rows, true, "Ready"));
        var idle = new GraphicsStripState { OnProgram = [Item("playlist-sponsor", "sponsor")] };
        Assert.Equal("LT in", StudioViewModel.FooterLowerThirdLabelFor(idle, Rows));
        Assert.Equal("Ready", StudioViewModel.FooterLowerThirdStatusFor(idle, Rows, true, "Ready"));
        Assert.Equal("No Guest row", StudioViewModel.FooterLowerThirdStatusFor(GraphicsStripState.Empty, [], false, "Ready"));
    }
}
