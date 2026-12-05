using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

/// <summary>One entry of a context menu, as plain data: the one item model behind every right-click menu (P1 Task 13, extended
/// in P6 Task 7). It is UI-free so it can be tested; <see cref="ContextMenuRenderer"/> turns a list of items into a
/// <see cref="MenuFlyout"/> and <see cref="ContextMenuDispatcher"/> runs the chosen one. A disabled item carries its reason:
/// WinUI shows no tooltip on a disabled <see cref="MenuFlyoutItem"/>, so the renderer writes the reason into the text.</summary>
/// <param name="Text">The label, without any disabled reason.</param>
/// <param name="ActionId">A control-surface action id, <c>ui.edit.open</c> / <c>ui.edit.back</c>, or a <c>local.*</c> id the
/// owning control handles; null for a separator.</param>
/// <param name="Enabled">False renders the item disabled.</param>
/// <param name="DisabledReason">Why it is disabled; appended to the text as " — reason".</param>
/// <param name="Separator">True for a separator line (all other fields ignored).</param>
/// <param name="AccessKey">Access key. A builder may fix one; <see cref="ContextMenuKeys.AssignAccessKeys"/> fills in the rest.</param>
/// <param name="Argument">P1's labelled extra argument (a row toggle's direction, a hotkey); kept for P1 callers and tests.</param>
/// <param name="Children">Submenu items (Hotkey); null for a plain item.</param>
/// <param name="Args">The full argument list the dispatcher passes with <paramref name="ActionId"/>.</param>
/// <param name="IsChecked">Non-null renders a check item in that state.</param>
/// <param name="Confirm">True asks "This can't be undone." before running (destructive items).</param>
public sealed record GraphicsMenuItem(string Text, string? ActionId, bool Enabled, string? DisabledReason, bool Separator,
    string? AccessKey = null, string? Argument = null, IReadOnlyList<GraphicsMenuItem>? Children = null,
    IReadOnlyList<object?>? Args = null, bool? IsChecked = null, bool Confirm = false, string? DesignRowId = null)
{
    /// <summary>What the menu shows: the label, plus the reason when the item is disabled.</summary>
    public string DisplayText => !Enabled && DisabledReason is { Length: > 0 } ? $"{Text} — {DisabledReason}" : Text;
}

/// <summary>Builds the right-click / Menu-key menus of a graphics row and of an on-air chip. <see cref="BuildItems"/> and
/// <see cref="BuildChipItems"/> are the pure seams; <see cref="ContextMenuRenderer"/> builds the flyout on every Opening and the
/// click runs through <see cref="ContextMenuDispatcher"/>, so wording, keys and safety match every other menu.</summary>
internal static class GraphicsRowMenuBuilder
{
    public const string EditText = "local.editText", EditDesign = "local.editDesign", Rehearse = "local.rehearse", Duplicate = "local.duplicate", Export = "local.export", Remove = "local.remove",
        StopAutoHide = "local.stopAutoHide", RemoveCue = "local.removeCue", HotkeyParent = "local.hotkey", SlotParent = "local.slot", TieParent = "local.tie";
    /// <summary>Design tile names… on the Tile names row (W3): the full and compact plates in the Designer. A control action
    /// (<c>ui.graphics.tileNames.design</c>), so the dispatcher's operator path runs it and reports a refusal on the owner's status line. UI only;
    /// never changes Program.</summary>
    public const string DesignTileNames = GraphicsPlayoutActions.TileNamesDesign;
    /// <summary>Why the scene items of Tie to scene are disabled on an All except row.</summary>
    public const string ExceptReason = "This graphic shows in all scenes except some. Use Choose scenes… to change it.";
    public const string OnAirReason = "On air: hide it first";
    /// <summary>Why Duplicate is disabled on a Web page or Caption row: one row drives one key or the caption track (P1 final review I1).</summary>
    public const string OneRowReason = GraphicsPlaylistRow.OneRowDrivesThisGraphic;
    public static readonly IReadOnlyList<string> HotkeyChoices = ["F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"];

    /// <summary>The row menu, in spec order: Show or Hide, Cue, Update on air, Edit text, Edit design, Slot, Hotkey, separator, Duplicate, Export, Remove.
    /// <paramref name="effectiveSlot"/> is the slot the row's next Show claims (<c>GraphicsPlayoutService.EffectiveSlot</c>): it names the family
    /// default in "Automatic (...)" while the row is on Automatic. Slot only saves the choice, so it can never change Program.
    /// <paramref name="designId"/> is the row's saved design (<c>StudioViewModel.GraphicsDesignForRow</c>): Edit design… then jumps to it
    /// through <c>ui.edit.open</c>, so Back works; without one it keeps P1's builder fallback.</summary>
    /// <summary>Why Remove cue is disabled on a tie preview (fix round 2, N2): the core cues it with the next scene; no operator cue to remove.</summary>
    public const string TiedCueReason = "Cued by the scene tie; change the tie in Manage.";

    /// <param name="onPreview">The row has an operator cue (Remove cue removes it).</param>
    /// <param name="tiedPreview">The row is cued only by its scene tie: Remove cue shows disabled with <see cref="TiedCueReason"/>.</param>
    public static IReadOnlyList<GraphicsMenuItem> BuildItems(GraphicsPlaylistRow row, bool onProgram, bool onPreview, bool dirty, string? designId = null,
        string effectiveSlot = GraphicsSlots.Free, IReadOnlyList<(string SceneId, string Name)>? scenes = null, bool tiedPreview = false, bool canRehearse = false)
    {
        object?[] target = [row.Id];
        var cue = (row.Kind == GraphicsPlaylistRow.Caption ? Off(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C", "a caption has no Preview")
            : onProgram ? Off(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C", "already on Program")
            // Cued (fix round 1, C1): Remove cue takes Cue's place, the same words and keys as the ✕ beside the row.
            : onPreview ? On(GraphicsOperateWords.RemoveCue, RemoveCue, "C")
            : tiedPreview ? Off(GraphicsOperateWords.RemoveCue, RemoveCue, "C", TiedCueReason)
            : On(GraphicsOperateWords.Cue, GraphicsPlayoutActions.ToPreview, "C")) with { Args = target };
        var update = (dirty ? On(GraphicsOperateWords.UpdateOnAir, GraphicsPlayoutActions.RowUpdate, "U")
            : Off(GraphicsOperateWords.UpdateOnAir, GraphicsPlayoutActions.RowUpdate, "U", onProgram ? "no edits to send" : "not on air")) with { Args = target };
        var hotkeys = HotkeyChoices.Select((k, i) => new GraphicsMenuItem(k + (row.Hotkey == k ? "  ✓" : ""), GraphicsPlayoutActions.HotkeySet, true, null, false,
            i < 9 ? (i + 1).ToString() : new[] { "A", "B", "C" }[i - 9], k, Args: [row.Id, k])).ToList();
        hotkeys.Add(new GraphicsMenuItem("None" + (row.Hotkey.Length == 0 ? "  ✓" : ""), GraphicsPlayoutActions.HotkeySet, true, null, false, "N", "", Args: [row.Id, ""]));
        var direction = onProgram ? GraphicsRowToggle.DirectionHide : GraphicsRowToggle.DirectionShow;
        var items = new List<GraphicsMenuItem>
        {
            On(onProgram ? GraphicsOperateWords.Hide : GraphicsOperateWords.Show, GraphicsPlayoutActions.RowToggle, onProgram ? "H" : "S") with
                { Argument = direction, Args = [row.Id, "", direction] },
            cue,
            update,
            On("Edit text…", EditText, "T") with { Args = target },
            DesignItem(row, designId),
        };
        if (canRehearse) items.Add(On("Rehearse…", Rehearse, "B") with { Args = target });
        // W3: the Tile names row's plates are designed in the Designer (Edit design… stays the look editor: looks, colours, place, size, motion).
        if (row.Kind == GraphicsPlaylistRow.TileNames) items.Add(On(GraphicsTileNamesLook.DesignTileNames, DesignTileNames, "N") with { Args = [GraphicsTileNamesDesigns.FullVariant] });
        items.Add(SlotItem(row, effectiveSlot));
        if (scenes is not null) items.Add(TieItem(row, scenes));
        items.AddRange([
            new GraphicsMenuItem("Hotkey", HotkeyParent, true, null, false, "K", null, hotkeys),
            new GraphicsMenuItem("", null, true, null, true),
            (row.IsNonInstance || row.Kind == GraphicsPlaylistRow.TileNames ? Off("Duplicate", Duplicate, "P", OneRowReason) : On("Duplicate", Duplicate, "P")) with { Args = target },
            // Export… (P5) writes a file and changes nothing in the show or on Program, so it is always enabled.
            On("Export…", Export, "E") with { Args = target },
            // Remove keeps P1's own, more specific confirmation (row name, what is deleted, a blocked-dialog notice), so Confirm stays false.
            (onProgram ? Off("Remove…", Remove, "R", OnAirReason)
                : onPreview ? Off("Remove…", Remove, "R", "Cued: remove the cue first")
                : On("Remove…", Remove, "R")) with { Args = target }
        ]);
        return items;
    }

    /// <summary>The on-air chip menu: Hide, Update, Edit text, Edit design, Stop auto-hide. <paramref name="row"/> is null for a
    /// chip with no playlist row (a Design workspace cue): it can still be hidden. In the rail (<paramref name="inRail"/>) Edit text…
    /// selects the row in the rail's EDIT section; anywhere else it jumps to the row's editor through <c>ui.edit.open</c>.</summary>
    public static IReadOnlyList<GraphicsMenuItem> BuildChipItems(GraphicsPlaylistRow? row, bool dirty, bool autoHideArmed,
        string instanceId = "", bool inRail = true, string? designId = null, bool tileNamesGroup = false)
    {
        object?[] rowTarget = [row?.Id ?? ""];
        var editText = row is null ? Off("Edit text…", EditText, "T", "not a playlist row")
            : inRail ? On("Edit text…", EditText, "T") with { Args = rowTarget }
            : On("Edit text…", ContextMenuDispatcher.EditOpen, "T") with { Args = [ContextMenuDispatcher.Link(CoreVideoPro.Control.EditTargetKind.GraphicRow, row.Id)] };
        return
        [
            // The grouped Tile names chip (P4 Task 9) hides the whole group, never one plate.
            tileNamesGroup && row is not null ? On(GraphicsOperateWords.Hide, GraphicsPlayoutActions.RowToggle, "H") with { Argument = GraphicsRowToggle.DirectionHide, Args = [row.Id, "", GraphicsRowToggle.DirectionHide] }
                : On(GraphicsOperateWords.Hide, GraphicsPlayoutActions.PlayOut, "H") with { Args = [instanceId] },
            (row is not null && dirty ? On(GraphicsOperateWords.Update, GraphicsPlayoutActions.RowUpdate, "U")
                : Off(GraphicsOperateWords.Update, GraphicsPlayoutActions.RowUpdate, "U", row is null ? "not a playlist row" : "no edits to send")) with { Args = rowTarget },
            editText,
            row is null ? Off("Edit design…", EditDesign, "D", "not a playlist row") : DesignItem(row, designId),
            (autoHideArmed ? On("Stop auto-hide", StopAutoHide, "A") : Off("Stop auto-hide", StopAutoHide, "A", "no auto-hide is set")) with { Args = [instanceId] }
        ];
    }

    /// <summary>"Slot ▸": Automatic (naming the family default), every slot a row can choose (Tile names rows are fixed, so it is not
    /// offered), a separator, then Stack instead. Checks show the saved choice; each item carries (rowId, slot, stack), so choosing a
    /// slot keeps Stack instead and toggling Stack keeps the slot.</summary>
    private static GraphicsMenuItem SlotItem(GraphicsPlaylistRow row, string effectiveSlot)
    {
        if (row.Kind == GraphicsPlaylistRow.TileNames) return Off("Slot", SlotParent, "L", "Tile names rows always use the Tile names slot");
        if (row.IsNonInstance)
            return Off("Slot", SlotParent, "L", row.Kind == GraphicsPlaylistRow.Caption ? "a caption claims no slot" : "a web page claims no slot");
        var automatic = row.Slot is null && !row.Stack ? GraphicsOperateWords.Automatic(GraphicsSlots.Label(effectiveSlot)) : "Automatic";
        var keys = "1234567890";
        var items = new List<GraphicsMenuItem> { Choice(automatic, "A", row.Slot is null, [row.Id, "", row.Stack]) };
        var number = 0;
        foreach (var slot in GraphicsSlots.All.Where(s => s != GraphicsSlots.TileNames))
            items.Add(Choice(GraphicsSlots.Label(slot), keys[number++ % keys.Length].ToString(), row.Slot == slot, [row.Id, slot, row.Stack]));
        items.Add(new GraphicsMenuItem("", null, true, null, true));
        items.Add(Choice(GraphicsOperateWords.StackInstead, "S", row.Stack, [row.Id, row.Slot ?? "", !row.Stack]));
        return new GraphicsMenuItem("Slot", SlotParent, true, null, false, "L", null, items);

        static GraphicsMenuItem Choice(string text, string key, bool isChecked, object?[] args) =>
            new(text, GraphicsPlayoutActions.SlotSet, true, null, false, key, null, Args: args, IsChecked: isChecked);
    }

    /// <summary>"Tie to scene ▸" (P3): All scenes (checked when untied), one item per scene (checked when the row's Only ties contain it;
    /// choosing it adds or removes that scene), a separator, then Choose scenes… (the Manage picker, through the row's edit link). Every
    /// item only saves ties through <c>graphics.playlist.ties.set</c>, so none can change Program. A row that cannot be tied "only in"
    /// shows the submenu disabled with the reason; All except is chosen in the picker.</summary>
    private static GraphicsMenuItem TieItem(GraphicsPlaylistRow row, IReadOnlyList<(string SceneId, string Name)> scenes)
    {
        var text = GraphicsOperateWords.TieToScene;
        if (GraphicsSceneTieRules.Refusal(row, GraphicsSceneTies.Only) is { } reason) return Off(text, TieParent, "I", reason);
        var only = row.SceneTies is { Mode: GraphicsSceneTies.Only } ties ? ties.Scenes.Select(s => s.SceneId).ToList() : [];
        var items = new List<GraphicsMenuItem>
        {
            new(GraphicsOperateWords.AllScenes, GraphicsPlayoutActions.TiesSet, true, null, false, "A", Args: [row.Id, "", ""], IsChecked: row.SceneTies is null),
        };
        var keys = "123456789";
        var except = row.SceneTies is { Mode: GraphicsSceneTies.Except };
        for (var i = 0; i < scenes.Count; i++)
        {
            var (id, name) = scenes[i];
            if (except)
            {
                // An All except row shows in every scene but a few: one click must not turn that into Only in. Choose scenes... edits it.
                items.Add(new GraphicsMenuItem(name, GraphicsPlayoutActions.TiesSet, false, ExceptReason, false, i < keys.Length ? keys[i].ToString() : null, IsChecked: false));
                continue;
            }
            var tied = only.Contains(id);
            var next = tied ? only.Where(o => o != id).ToList() : [.. only, id];
            items.Add(new GraphicsMenuItem(name, GraphicsPlayoutActions.TiesSet, true, null, false, i < keys.Length ? keys[i].ToString() : null,
                Args: next.Count == 0 ? [row.Id, "", ""] : [row.Id, GraphicsSceneTies.Only, string.Join(',', next)], IsChecked: tied));
        }
        items.Add(new GraphicsMenuItem("", null, true, null, true));
        items.Add(new GraphicsMenuItem("Choose scenes…", ContextMenuDispatcher.EditOpen, true, null, false, "C",
            Args: [ContextMenuDispatcher.Link(CoreVideoPro.Control.EditTargetKind.GraphicRow, row.Id)]));
        return new GraphicsMenuItem(text, TieParent, true, null, false, "I", null, items);
    }

    /// <summary>Edit design…: a design's row jumps to the design (<c>edit://design</c>); the Tile names row always opens its look editor, even
    /// with designed plates (the plates themselves are Design tile names…).</summary>
    private static GraphicsMenuItem DesignItem(GraphicsPlaylistRow row, string? designId) => row.IsNonInstance
        ? Off("Edit design…", EditDesign, "D", row.Kind == GraphicsPlaylistRow.Caption ? "a caption has no design" : "a web page has no design")
        : designId is { Length: > 0 } && row.Kind != GraphicsPlaylistRow.TileNames
            ? On("Edit design…", ContextMenuDispatcher.EditOpen, "D") with { Args = [ContextMenuDispatcher.Link(CoreVideoPro.Control.EditTargetKind.Design, designId)], DesignRowId = row.Id }
            : On("Edit design…", EditDesign, "D") with { Args = [row.Id] };

    private static GraphicsMenuItem On(string text, string actionId, string key) => new(text, actionId, true, null, false, key);
    private static GraphicsMenuItem Off(string text, string actionId, string key, string reason) => new(text, actionId, false, reason, false, key);
}
