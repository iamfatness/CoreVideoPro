using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Programme final review M1 (P4 final M3): a raw <c>graphics.group.trigger</c> for a Tile names row's slot group goes through the
/// row (its hidden people and the legacy name-line retirement), never straight to the core. Any other group stays a raw core action.</summary>
public sealed class GraphicsGroupTriggerRoutingTests
{
    private static readonly GraphicsPlaylistRow[] Rows = [
        new() { Id = "names", Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" },
        new() { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline" }];

    private static string Request(string group, string action) =>
        "{\"schemaVersion\":1,\"requestId\":\"r\",\"clientId\":\"companion\",\"coreEpoch\":\"e\",\"slotGroup\":\"" + group + "\",\"action\":\"" + action + "\"}";

    [Fact]
    public void ATileNamesGroupIsTheRowsShowOrHide()
    {
        Assert.Equal(("names", true), StudioControlSurface.TileNamesGroupIntent(Request("names", "show"), Rows));
        Assert.Equal(("names", false), StudioControlSurface.TileNamesGroupIntent(Request("names", "hide"), Rows));
    }

    [Fact]
    public void AnyOtherGroupOrAMalformedRequestStaysRaw()
    {
        Assert.Null(StudioControlSurface.TileNamesGroupIntent(Request("headline", "show"), Rows));
        Assert.Null(StudioControlSurface.TileNamesGroupIntent(Request("unknown", "show"), Rows));
        Assert.Null(StudioControlSurface.TileNamesGroupIntent(Request("names", "toggle"), Rows));
        Assert.Null(StudioControlSurface.TileNamesGroupIntent("not json", Rows));
        Assert.Null(StudioControlSurface.TileNamesGroupIntent("", Rows));
    }
}
