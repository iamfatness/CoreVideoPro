using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Source menu needs to know about one source, as plain data (P6 Task 9). <paramref name="Slot"/> is the 1-based
/// Show Input slot number, null when the source is not on a Show Input. <paramref name="SceneId"/> / <paramref name="RouteId"/> are
/// set only when the menu opens on a scene layer (Tasks 10 and 12), which adds Remove from scene…. <paramref name="SourceId"/> is the
/// canonical source id (<c>zoom:</c>, <c>capture:</c>, <c>media:</c>, …) or null when no real source resolves (an unassigned input, an
/// empty tile, a layer that follows a role or live rule); then Edit source… and Send to Preview are disabled with
/// <paramref name="NoSourceReason"/> (default <see cref="SourceMenuBuilder.NoSourceReason"/>) and never act on a made-up id.</summary>
public sealed record SourceMenuContext(string? SourceId, string Name, int? Slot, bool Assigned, bool NameEditable, bool IsoAvailable,
    bool IsoOn, string? AudioChannel, string? SceneId = null, string? RouteId = null, bool SceneOnProgram = false,
    string? NoSourceReason = null);

/// <summary>Builds the Source menu: Edit source…, Send to Preview, Rename, Grade…, Audio…, ISO record and (in a scene) Remove from
/// scene…. Pure data; <see cref="ContextMenuRenderer"/> shows it and <see cref="ContextMenuDispatcher"/> runs the choice. Nothing
/// here changes Program: Send to Preview cues a one-up, and Remove from scene… is disabled while the scene is on Program.
/// Fix name and Show/Hide tile name are omitted until the P4 tile-name lane lands (owner ruling).</summary>
internal static class SourceMenuBuilder
{
    public const string Preview = "local.source.preview", Rename = "local.source.rename", Grade = "local.source.grade",
        Iso = "local.source.iso", RemoveFromScene = "local.source.removeFromScene";
    public const string NotOnInputReason = "Not on a Show Input", AssignFirstReason = "Assign a source first",
        NoAudioReason = "Audio for this source isn't on the mixer yet",
        NoSourceReason = "No source assigned", FollowsRuleReason = "Follows a role or live rule", NoIsoReason = "This source has no ISO",
        OnAirReason = "On air: the scene is on Program";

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
