using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Scene menu needs to know about one scene, as plain data (P6 Task 11). <paramref name="RemovalRefusal"/> is
/// <c>SceneCatalogPolicy.RemovalRefusal(...)</c>: the reason the scene cannot be removed now, or null. <paramref name="TiedRows"/>
/// is null until P3's scene-tied graphics slice supplies it; when not null the menu gains Graphics tied to this scene.</summary>
public sealed record SceneMenuContext(string SceneId, string Name, bool OnProgram, bool OnPreview, string? RemovalRefusal,
    IReadOnlyList<(string RowId, string Name)>? TiedRows = null);

/// <summary>Builds the Scene menu shared by the Studio rail and the Scenes list: Cue to Preview, Take, Edit scene…, Rename,
/// Duplicate, Graphics tied to this scene, Remove…. Pure data. Take is the one item that changes Program and says so; Edit scene…
/// cues the scene to Preview first (the edit navigation does that), never Program.</summary>
internal static class SceneMenuBuilder
{
    public const string Select = "scene.select", Take = "local.scene.take", Rename = "local.scene.rename",
        Duplicate = "local.scene.duplicate", Remove = "local.scene.remove";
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
        items.Add(new GraphicsMenuItem("", null, true, null, true));
        items.Add((c.RemovalRefusal is { Length: > 0 } why ? Off("Remove…", Remove, why) : On("Remove…", Remove)) with { Args = [c.SceneId], Confirm = true });
        return items;
    }

    private static GraphicsMenuItem Off(string text, string id, string reason) => new(text, id, false, reason, false);
}
