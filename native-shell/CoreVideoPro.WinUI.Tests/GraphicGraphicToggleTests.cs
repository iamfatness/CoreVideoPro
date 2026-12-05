using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P1 Task 10 review: graphics.graphic.toggle keeps its id and parameter, but its id argument is a playlist row
/// id and it is graphics.row.toggle (one implementation). The retired overlay list is not reachable from the control API.</summary>
public sealed class GraphicGraphicToggleTests
{
    [Fact]
    public void GraphicGraphicToggleRoutesToTheRowToggle()
    {
        Assert.Equal("graphics.row.toggle", StudioControlSurface.RouteActionId("graphics.graphic.toggle"));
        Assert.Equal("graphics.row.toggle", StudioControlSurface.RouteActionId("graphics.row.toggle"));
        Assert.Equal("graphics.playIn", StudioControlSurface.RouteActionId("graphics.playIn"));
        Assert.Contains("graphics.graphic.toggle", StudioControlSurface.SupportedActionIds);
        // The id and its single required parameter are unchanged; the description says what it now does.
        var action = ControlActionRegistry.Actions.Single(a => a.Id == "graphics.graphic.toggle");
        var param = Assert.Single(action.Params);
        Assert.Equal(("graphicId", true), (param.Name, param.Required));
        Assert.Contains("graphics.row.toggle", action.Description, StringComparison.Ordinal);
        Assert.Contains("playlist row id", action.Description, StringComparison.Ordinal);
    }

    [Fact]
    public void GraphicGraphicToggleRefusesUnknownIds()
    {
        var row = new GraphicsPlaylistRow { Id = "headline", Kind = GraphicsPlaylistRow.Title, Name = "Headline" };
        GraphicsPlaylistRow? Lookup(string id) => id == row.Id ? row : null;

        var refused = StudioControlSurface.RowToggleRefusal(Lookup, "nope");
        Assert.NotNull(refused);
        Assert.False(refused!.Ok);
        // The same text graphics.playIn gives for a row that is not in the playlist.
        Assert.Equal("Playlist row 'nope' does not exist.", refused.Error);
        Assert.Equal("rowId is required.", StudioControlSurface.RowToggleRefusal(Lookup, "")!.Error);
        Assert.Null(StudioControlSurface.RowToggleRefusal(Lookup, "headline"));
    }

    [Fact]
    public void StudioAssignIsRetiredAndSaysWhatToDoInstead()
    {
        Assert.Equal("Studio look assignment was retired in 1.3. Add the design to Show graphics instead.", StudioControlSurface.StudioLookAssignmentRetired);
        Assert.Contains("graphics.studio.assign", StudioControlSurface.SupportedActionIds);
        var action = ControlActionRegistry.Actions.Single(a => a.Id == "graphics.studio.assign");
        Assert.Contains("Retired in 1.3", action.Description, StringComparison.Ordinal);
        Assert.Contains(StudioControlSurface.StudioLookAssignmentRetired, action.Description, StringComparison.Ordinal);
    }
}
