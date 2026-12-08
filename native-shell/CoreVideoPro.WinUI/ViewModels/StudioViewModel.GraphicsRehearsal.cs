using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    private string? _rehearsalRowToOpen;

    private (string Row, StudioTab Tab, string Mode)? _rehearsalOrigin;
    internal string? RehearsalBackLabel => _rehearsalOrigin is { } origin && origin.Row == DesignerPlaylistRowId
        ? origin.Tab == StudioTab.Studio ? "Back to Studio" : "Back to Manage" : null;

    internal bool CanRehearseRow(GraphicsPlaylistRow row) => !row.IsNonInstance && row.Kind != GraphicsPlaylistRow.TileNames &&
        GraphicsWorkspace.State?.Templates.Any(t => t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion &&
            t.Runtime == "declarative" && t.Definition is not null) == true;

    internal async Task<string?> OpenRowRehearsalAsync(string rowId)
    {
        await GraphicsLibrary.LoadAsync();
        var workspace = GraphicsWorkspace;
        if (workspace.Busy) return "Graphics is busy. Try Rehearse again in a moment.";
        GraphicsPlaylistRow? FindRow() => GraphicsLibrary.Document.Playlist.FirstOrDefault(r => r.Id == rowId);
        NativeGraphicsTemplate? Look(GraphicsPlaylistRow r) => workspace.State?.Templates.FirstOrDefault(
            t => t.TemplateId == r.TemplateId && t.TemplateVersion == r.TemplateVersion);
        if (FindRow() is not { } row) return "This row was removed from the playlist.";
        if (Look(row)?.Definition is null)
        {
            if (!await workspace.RefreshCatalogAsync()) return workspace.Status;
            if (FindRow() is not { } current) return "This row was removed from the playlist.";
            row = current;
        }
        if (Look(row) is not { Runtime: "declarative", Definition: not null } template)
            return $"The saved look for “{row.Name}” is unavailable for rehearsal.";

        workspace.BrowseRow(template, row);
        if (workspace.BrowseRowId != rowId) return "Graphics is busy. Try Rehearse again in a moment.";
        _rehearsalOrigin = (rowId, ActiveTab == StudioTab.Studio ? StudioTab.Studio : StudioTab.Overlays,
            ActiveTab == StudioTab.Studio ? GraphicsMode : GraphicsModeManage);
        DesignerPlaylistRowId = rowId;
        _rehearsalRowToOpen = rowId;
        ActiveTab = StudioTab.Overlays;
        OpenCurrentDraftInDesigner();
        return null;
    }

    internal bool ConsumeRowRehearsal()
    {
        if (_rehearsalRowToOpen is null || !IsGraphicsDesignerVisible) return false;
        var matches = _rehearsalRowToOpen == DesignerPlaylistRowId && _rehearsalRowToOpen == GraphicsWorkspace.BrowseRowId;
        _rehearsalRowToOpen = null;
        return matches;
    }
}
