using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>What the Studio rail (W4, <see cref="GraphicsRailControl"/>) borrows from this control in <see cref="GraphicsPlayoutMode.Rail"/>:
/// the row menu, the EDIT save and flush paths, the inline fields of a tile, Add graphic and the empty state, and EDIT's visibility. The
/// rail draws the rows itself (picture tiles); one implementation of each of these stays here so Manage and the rail cannot disagree.</summary>
public sealed partial class GraphicsPlayoutControl
{
    /// <summary>EDIT shows only while a row is selected (rail): nothing selected, or the row gone, collapses it.</summary>
    private void SyncRailEdit(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        if (_railInspectorHost is not { } host) return;
        var rowId = _selectedKey.Split('|')[0];
        var show = rowId.Length > 0 && rows.Any(r => r.Id == rowId);
        var wanted = show ? Visibility.Visible : Visibility.Collapsed;
        if (host.Visibility == wanted) return;
        host.Visibility = wanted;
        if (show) host.StartBringIntoView();
    }

    /// <summary>The selected row id ("" when EDIT is closed).</summary>
    internal string SelectedRowId => _selectedKey.Split('|')[0];

    internal async Task<bool> OpenSelectedRowInDesignAsync()
    {
        var rowId = SelectedRowId;
        if (_attached is not { } studio || studio.GraphicsPlayout.Row(rowId) is not { IsNonInstance: false }) return false;
        await FlushRowTextAsync();
        if (_attached == studio && SelectedRowId == rowId && studio.GraphicsPlayout.Row(rowId) is not null)
            studio.OpenGraphicInDesign(rowId, editLayers: true);
        return true;
    }

    /// <summary>Attaches this control's row menu (right-click and the Menu key; Shift+F10 is never a menu, ContextMenuKeys) to a rail tile.</summary>
    internal void AttachRowMenu(FrameworkElement target, Func<string> rowId) =>
        ContextMenuRenderer.Attach(target, () => RowMenuItems(rowId()), item => RunRowMenuAsync(rowId(), item, target), text => _status.Text = text);

    /// <summary>Commits text typed in EDIT and waits for every row save, so a Show / Cue / Update / Publish reads what the operator typed.</summary>
    internal string PendingRowFieldForProbe => _rowText.Owner;

    internal Task FlushRowTextAsync() => _rowText.BeforeAirAsync();

    /// <summary>The EDIT save path for one text field (the tile's inline edit): saves the row, then refreshes its cued copy (Preview follows at
    /// once; Program waits for Update). Null when saved, else the reason. Runs after any EDIT save still in flight.</summary>
    internal async Task<string?> SaveFieldAsync(string rowId, string key, string text)
    {
        if (_attached is not { } studio) return "The rail is not attached.";
        await _rowText.BeforeAirAsync();
        if (studio.GraphicsPlayout.Row(rowId) is not { } row) return $"No graphics row '{rowId}'.";
        var rows = studio.GraphicsPlayout.Playlist.Select(r => r.Id == rowId ? WithField(r, key, text) : r).ToArray();
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows)) { Refresh(); return studio.GraphicsLibrary.Status is { Length: > 0 } s ? s : "The playlist could not be saved."; }
        var refreshed = await studio.GraphicsPlayout.RefreshRowCueAsync(rowId);
        Refresh();
        return refreshed.Accepted ? null : refreshed.Reason;
    }

    /// <summary>The fields a tile edits in place, first one first: the row's Title line (not for a Guest row that follows Sources: its titles come
    /// from Sources), then its template's extra text variables.</summary>
    internal IReadOnlyList<GraphicsRowTypeableField> TileFields(GraphicsPlaylistRow row)
    {
        var schema = OperatorSchema(row);
        if (UsePublishedForm(row, schema)) {
            bool question = row.Feed == GraphicsPlaylistRow.QuestionFeed || GraphicsOperatorFields.IsQuestionLook(row.TemplateId);
            return schema.Where(f => GraphicsOperatorFields.Visible(f) && f.Type == "string" && f.Choices.Count == 0 && FieldSource(row, f.Id) is null)
                .Select(f => new GraphicsRowTypeableField(f.Id, GraphicsOperatorFields.Label(f, question), f.MaxLength)).ToArray();
        }
        var fields = new List<GraphicsRowTypeableField>();
        if (!row.IsNonInstance && !(row.Kind == GraphicsPlaylistRow.Guest && row.FollowSources) && TitleFieldKey(row) is { } key
            && (row.Kind != GraphicsPlaylistRow.Guest || row.Fields.ContainsKey(key)))
            fields.Add(new GraphicsRowTypeableField(key, "Title line", 512));
        fields.AddRange(TypeableFields(row));
        return fields;
    }

    /// <summary>The rail's ＋ Add: an empty playlist installs the starter rows; otherwise Design opens.</summary>
    internal Task AddGraphicFromRailAsync() => AddGraphicAsync();

    /// <summary>The empty-playlist card (Your graphics will live here), built fresh for the rail's SHOW section.</summary>
    internal FrameworkElement RailEmptyState(bool libraryBusy) => EmptyState(libraryBusy);
}
