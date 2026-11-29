using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Source menu needs to know about one source, as plain data (P6 Task 9). <paramref name="Slot"/> is the 1-based
/// Show Input slot number, null when the source is not on a Show Input. <paramref name="SceneId"/> / <paramref name="RouteId"/> are
/// set only when the menu opens on a scene layer (Tasks 10 and 12), which adds Remove from scene….</summary>
public sealed record SourceMenuContext(string SourceId, string Name, int? Slot, bool Assigned, bool NameEditable, bool IsoAvailable,
    bool IsoOn, string? AudioChannel, string? SceneId = null, string? RouteId = null, bool SceneOnProgram = false);

/// <summary>Builds the Source menu: Edit source…, Send to Preview, Rename, Grade…, Audio…, ISO record and (in a scene) Remove from
/// scene…. Pure data; <see cref="ContextMenuRenderer"/> shows it and <see cref="ContextMenuDispatcher"/> runs the choice. Nothing
/// here changes Program: Send to Preview cues a one-up, and Remove from scene… is disabled while the scene is on Program.
/// Fix name and Show/Hide tile name are omitted until the P4 tile-name lane lands (owner ruling).</summary>
internal static class SourceMenuBuilder
{
    public const string Preview = "local.source.preview", Rename = "local.source.rename", Grade = "local.source.grade",
        Iso = "local.source.iso", RemoveFromScene = "local.source.removeFromScene";
    public const string NotOnInputReason = "Not on a Show Input", AssignFirstReason = "Assign a source first",
        NoAudioReason = "No audio channel for this source", NoIsoReason = "This source has no ISO",
        OnAirReason = "On air: the scene is on Program";

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(SourceMenuContext c)
    {
        var items = new List<GraphicsMenuItem>
        {
            On("Edit source…", ContextMenuDispatcher.EditOpen) with { Args = [ContextMenuDispatcher.Link(EditTargetKind.Source, c.SourceId)] },
            On("Send to Preview", Preview) with { Args = [c.SourceId, c.Name, c.Slot] },
            (c.Slot is null ? Off("Rename", Rename, NotOnInputReason) : !c.NameEditable ? Off("Rename", Rename, AssignFirstReason) : On("Rename", Rename))
                with { Args = [c.Slot] },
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

    private static GraphicsMenuItem On(string text, string actionId) => new(text, actionId, true, null, false);
    private static GraphicsMenuItem Off(string text, string actionId, string reason) => new(text, actionId, false, reason, false);
}
