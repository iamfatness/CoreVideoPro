using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Scene menu needs to know about one scene, as plain data (P6 Task 11). <paramref name="RemovalRefusal"/> is
/// <c>SceneCatalogPolicy.RemovalRefusal(...)</c>: the reason the scene cannot be removed now, or null. <paramref name="TiedRows"/>
/// is null until P3's scene-tied graphics slice supplies it; when not null the menu gains Graphics tied to this scene. <paramref name="NamesOn"/>
/// (solo names, 2026-11-30): whether a cut into this scene enters the Tile names row; when not null the menu gains the
/// "Participant names" check item, the per-scene switch for every scene (solo shots included). <paramref name="Index"/> /
/// <paramref name="Count"/> (#1610): the scene's place on the rail and the rail length; when Index is 0 or more the menu gains
/// Move up / Move down, disabled at the ends.</summary>
public sealed record SceneMenuContext(string SceneId, string Name, bool OnProgram, bool OnPreview, string? RemovalRefusal,
    IReadOnlyList<(string RowId, string Name)>? TiedRows = null, bool? NamesOn = null, int Index = -1, int Count = 0);

/// <summary>Builds the Scene menu shared by the Studio rail and the Scenes list: Cue to Preview, Take, Edit scene…, Rename,
/// Duplicate, Move up, Move down, Graphics tied to this scene, Remove…. Pure data. Take is the one item that changes Program and says so; Edit scene…
/// cues the scene to Preview first (the edit navigation does that), never Program.</summary>
internal static class SceneMenuBuilder
{
    public const string Select = "scene.select", Take = "local.scene.take", Rename = "local.scene.rename",
        Duplicate = "local.scene.duplicate", Remove = "local.scene.remove", Names = "local.scene.names",
        MoveUp = "local.scene.moveUp", MoveDown = "local.scene.moveDown";
    public const string MoveUpText = "Move up", MoveDownText = "Move down";
    /// <summary>The per-scene names switch (solo names ruling S5): the same tie as <c>scene.tiles.names.set</c> and the Sources switch.</summary>
    public const string NamesText = "Participant names";
    public const string OnPreviewReason = "Already on Preview", OnProgramReason = "Already on Program";

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(SceneMenuContext c)
    {
        GraphicsMenuItem On(string text, string id) => new(text, id, true, null, false) { Args = [c.SceneId] };
        var items = new List<GraphicsMenuItem>
        {
            c.OnPreview ? Off("Cue to Preview", Select, OnPreviewReason) with { Args = [c.SceneId] } : On("Cue to Preview", Select),
            c.OnProgram ? Off("Take", Take, OnProgramReason) with { Args = [c.SceneId] } : On("Take", Take),
            On("Edit scene…", ContextMenuDispatcher.EditOpen) with { Args = [ContextMenuDispatcher.Link(EditTargetKind.Scene, c.SceneId)] },
            On("Rename", Rename),
            On("Duplicate", Duplicate),
        };
        if (c.Index >= 0)
        {
            // A reorder (#1610): the rail, scene.list and Remote TD change; Program, Preview and hotkeys do not.
            items.Add(c.Index == 0 ? Off(MoveUpText, MoveUp, Services.SceneOrderPolicy.AlreadyFirst) with { Args = [c.SceneId] } : On(MoveUpText, MoveUp));
            items.Add(c.Index >= c.Count - 1 ? Off(MoveDownText, MoveDown, Services.SceneOrderPolicy.AlreadyLast) with { Args = [c.SceneId] } : On(MoveDownText, MoveDown));
        }
        if (c.TiedRows is { } rows)
        {
            items.Add(new GraphicsMenuItem(CoreVideoPro.MediaCore.Services.GraphicsOperateWords.TiedToThisScene, null, true, null, false)
            {
                // An empty list is one disabled line that says where to tie rows (P3).
                Children = rows.Count == 0
                    ? [new GraphicsMenuItem(CoreVideoPro.MediaCore.Services.GraphicsOperateWords.NoneTied, null, false, "tie rows in Graphics, Manage", false)]
                    : [.. rows.Select(r => new GraphicsMenuItem($"{r.Name}…", ContextMenuDispatcher.EditOpen, true, null, false)
                        { Args = [ContextMenuDispatcher.Link(EditTargetKind.GraphicRow, r.RowId)] })],
            });
        }
        // A tie edit: Program is unchanged until the next cut, so it is not a Program-changing item.
        if (c.NamesOn is { } on) items.Add(new GraphicsMenuItem(NamesText, Names, true, null, false) { Args = [c.SceneId, !on], IsChecked = on });
        items.Add(new GraphicsMenuItem("", null, true, null, true));
        items.Add((c.RemovalRefusal is { Length: > 0 } why ? Off("Remove…", Remove, why) : On("Remove…", Remove)) with { Args = [c.SceneId], Confirm = true });
        return items;
    }

    private static GraphicsMenuItem Off(string text, string id, string reason) => new(text, id, false, reason, false);
}
