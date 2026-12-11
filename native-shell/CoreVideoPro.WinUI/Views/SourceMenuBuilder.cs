using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Source menu needs to know about one source, as plain data (P6 Task 9). <paramref name="Slot"/> is the 1-based
/// Show Input slot number, null when the source is not on a Show Input. <paramref name="SceneId"/> / <paramref name="RouteId"/> are
/// set only when the menu opens on a scene layer (Tasks 10 and 12), which adds Remove from scene…. <paramref name="SourceId"/> is the
/// canonical source id (<c>zoom:</c>, <c>capture:</c>, <c>media:</c>, …) or null when no real source resolves (an unassigned input, an
/// empty tile, a layer that follows a role or live rule); then Edit source… and Send to Preview are disabled with
/// <paramref name="NoSourceReason"/> (default <see cref="SourceMenuBuilder.NoSourceReason"/>) and never act on a made-up id.
/// <paramref name="TileNamesRow"/> is true when the show has a Tile names row and this source is a person it can name (then
/// <paramref name="TileNamesRowId"/> is that row); <paramref name="TileNameHidden"/> is whether the row hides this person's plate;
/// <paramref name="TileNamesReason"/> overrides why the tile name items are disabled (a source that is not a person).
/// <paramref name="FitMode"/> is the scene layer's fit mode (#1383), set only by the monitor menu, which adds Fit ▸ on Preview.</summary>
public sealed record SourceMenuContext(string? SourceId, string Name, int? Slot, bool Assigned, bool NameEditable, bool IsoAvailable,
    bool IsoOn, string? AudioChannel, string? SceneId = null, string? RouteId = null, bool SceneOnProgram = false,
    string? NoSourceReason = null, bool TileNamesRow = false, bool TileNameHidden = false, string? TileNamesRowId = null,
    string? TileNamesReason = null, string? FitMode = null);

/// <summary>Builds the Source menu: Edit source…, Send to Preview, Rename, Fix name (for tile names)…, Hide / Show tile name, Grade…,
/// Audio…, ISO record and (in a scene) Remove from scene…. Pure data; <see cref="ContextMenuRenderer"/> shows it and
/// <see cref="ContextMenuDispatcher"/> runs the choice. Fix name only changes the Sources name; Hide / Show tile name edits the Tile
/// names row's hidden people (a plate on air leaves with its own exit, so the label starts with Hide or Show like every Program-changing
/// item). Both are disabled with a reason when the show has no Tile names row or there is no source. Remove from scene… is disabled while
/// the scene is on Program, and Send to Preview cues a one-up.</summary>
internal static class SourceMenuBuilder
{
    public const string Preview = "local.source.preview", Rename = "local.source.rename", Grade = "local.source.grade",
        Iso = "local.source.iso", RemoveFromScene = "local.source.removeFromScene", FixTileName = "local.source.fixTileName",
        TileNamePerson = "graphics.tileNames.person.set";
    public const string NotOnInputReason = "Not on a Show Input", AssignFirstReason = "Assign a source first",
        NoAudioReason = "Audio for this source isn't on the mixer yet",
        NoSourceReason = "No source assigned", FollowsRuleReason = "Follows a role or live rule", NoIsoReason = "This source has no ISO",
        OnAirReason = "On air: the scene is on Program", NoTileNamesRowReason = GraphicsOperateWords.NoTileNamesRow;

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(SourceMenuContext c)
    {
        var noSource = c.NoSourceReason ?? NoSourceReason;
        var items = new List<GraphicsMenuItem>
        {
            c.SourceId is { Length: > 0 } sourceId
                ? On("Edit source…", ContextMenuDispatcher.EditOpen) with { Args = [ContextMenuDispatcher.Link(EditTargetKind.Source, sourceId)] }
                : Off("Edit source…", ContextMenuDispatcher.EditOpen, noSource),
            c.SourceId is { Length: > 0 } previewId
                ? On("Send to Preview", Preview) with { Args = [previewId, c.Name, c.Slot] }
                : Off("Send to Preview", Preview, noSource),
            (c.Slot is null ? Off("Rename", Rename, NotOnInputReason) : !c.NameEditable ? Off("Rename", Rename, AssignFirstReason) : On("Rename", Rename))
                with { Args = [c.Slot] },
            FixNameItem(c, noSource),
            HideShowItem(c, noSource),
            (c.Slot is null ? Off("Grade…", Grade, NotOnInputReason) : !c.Assigned ? Off("Grade…", Grade, AssignFirstReason) : On("Grade…", Grade))
                with { Args = [c.Slot] },
            c.AudioChannel is { Length: > 0 } channel
                ? On("Audio…", ContextMenuDispatcher.EditOpen) with { Args = [ContextMenuDispatcher.Link(EditTargetKind.Audio, channel)] }
                : Off("Audio…", ContextMenuDispatcher.EditOpen, NoAudioReason),
            (!c.IsoAvailable ? Off("ISO record", Iso, NoIsoReason) : c.Slot is null ? Off("ISO record", Iso, NotOnInputReason) : On("ISO record", Iso))
                with { Args = [c.Slot], IsChecked = c.IsoOn },
        };
        if (c.SceneId is { Length: > 0 } sceneId)
        {
            items.Add(new GraphicsMenuItem("", null, true, null, true));
            items.Add((c.SceneOnProgram ? Off("Remove from scene…", RemoveFromScene, OnAirReason) : On("Remove from scene…", RemoveFromScene))
                with { Args = [sceneId, c.RouteId], Confirm = true });
        }
        return items;
    }

    /// <summary>The reason the tile name items are off, or null when they may act: no source first (never act on a made-up id), then a
    /// source that is not a person, then the show having no Tile names row.</summary>
    private static string? TileNameReason(SourceMenuContext c, string noSource) =>
        c.SourceId is not { Length: > 0 } ? noSource : c.TileNamesReason is { Length: > 0 } why ? why : !c.TileNamesRow || c.TileNamesRowId is not { Length: > 0 } ? NoTileNamesRowReason : null;

    private static GraphicsMenuItem FixNameItem(SourceMenuContext c, string noSource) =>
        TileNameReason(c, noSource) is { } reason ? Off(GraphicsOperateWords.FixNameForTileNames, FixTileName, reason)
            : On(GraphicsOperateWords.FixNameForTileNames, FixTileName) with { Args = [c.SourceId] };

    private static GraphicsMenuItem HideShowItem(SourceMenuContext c, string noSource)
    {
        var text = c.TileNameHidden ? GraphicsOperateWords.ShowTileName : GraphicsOperateWords.HideTileName;
        return TileNameReason(c, noSource) is { } reason ? Off(text, TileNamePerson, reason)
            : On(text, TileNamePerson) with { Args = [c.TileNamesRowId, c.SourceId, c.TileNameHidden] };
    }

    private static GraphicsMenuItem On(string text, string actionId) => new(text, actionId, true, null, false);
    private static GraphicsMenuItem Off(string text, string actionId, string reason) => new(text, actionId, false, reason, false);
}
