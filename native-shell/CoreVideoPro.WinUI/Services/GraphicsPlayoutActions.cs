using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;

namespace CoreVideoPro.WinUI.Services;

/// <summary>How playout buttons and hotkeys reach the control surface (issue #1076). Every UI
/// gesture is an action id + args, the same contract Companion/OSC/HTTP use, so the operator's
/// click and a remote invoke follow one path. MainWindow registers the in-process
/// <see cref="StudioControlSurface"/> in <see cref="Surface"/>; while an id is not yet
/// implemented there (Stage D in flight) or no surface is registered (layout probes), the
/// same action is applied directly to <see cref="StudioViewModel.GraphicsPlayout"/>.</summary>
public static class GraphicsPlayoutActions
{
    public const string PlaylistClock = "graphics.playlist.clock";
    public const string PlayIn = "graphics.playIn", ToPreview = "graphics.toPreview", PlayOut = "graphics.playOut",
        PreviewRemove = "graphics.preview.remove", PlayOutAll = "graphics.playOutAll", PreviewClear = "graphics.preview.clear",
        PlaylistDefault = "graphics.playlist.default", HotkeySet = "graphics.playlist.hotkey.set", SlotSet = "graphics.playlist.slot.set", TiesSet = "graphics.playlist.ties.set", SlotSettingsSet = "graphics.slots.settings.set",
        LayoutCue = "graphics.layout.cue", LayoutTake = "graphics.layout.take", LayoutSet = "graphics.layout.set", LayoutRemove = "graphics.layout.remove",
        RowToggle = "graphics.row.toggle", RowUpdate = "graphics.row.update", PaletteUpdateOnAir = "graphics.palette.updateOnAir",
        LayoutCancel = "graphics.layout.cancel", DataPublish = "graphics.data.publish", ShowNext = GraphicsHotkeyRouter.ShowNextAction;
    /// <summary>Design tile names… (W3): an operator-UI action like <c>ui.edit.open</c> (coordinator ruling, fix round 1). The row menu, Companion,
    /// OSC and HTTP all reach it through the control surface (or this direct path for hosts without one): the Tile names row's full or compact
    /// plate opens in the Designer. Never changes Program; the row is unchanged until Save to Tile names.</summary>
    public const string TileNamesDesign = "ui.graphics.tileNames.design";

    /// <summary>The in-process control surface, registered by MainWindow once it exists.</summary>
    public static Func<string, IReadOnlyList<object?>, CancellationToken, Task<ControlInvokeResult>>? Surface { get; set; }

    /// <summary>An operator gesture (button or hotkey): the same actions as <see cref="InvokeAsync"/>, except that Clear all
    /// asks first through <see cref="GraphicsConfirm"/> when something is on Program. Declining does nothing and is not an error.
    /// The control API calls <see cref="InvokeAsync"/> directly and never confirms.</summary>
    public static async Task<ControlInvokeResult> InvokeFromOperatorAsync(StudioViewModel studio, Microsoft.UI.Xaml.XamlRoot? root, string actionId, params object?[] args)
    {
        if (actionId == PlayOutAll && studio.GraphicsStrip.OnProgram.Count + studio.GraphicsStrip.Held.Count is var onAir and > 0)
        {
            if (root is null) return ControlInvokeResult.Fail("Hide all needs the window open to ask first.");
            var answer = await GraphicsConfirm.AskAsync(root, GraphicsOperateWords.ClearAllTitle, GraphicsOperateWords.ClearAllBody(onAir), GraphicsOperateWords.ClearAllConfirm);
            if (answer == GraphicsConfirmAnswer.Blocked) return Blocked(studio, GraphicsConfirm.BlockedReason("hide all"));
            if (answer == GraphicsConfirmAnswer.Declined) return ControlInvokeResult.Success;
        }
        if (actionId == RowToggle && args.Length > 0 && args[0] is string rowId && studio.GraphicsPlayout.Row(rowId) is { } row)
        {
            var rowOnAir = studio.GraphicsPlayout.ToggleUp(rowId).Select(i => i.SourceId).ToArray(); // armed Tile names count as up
            // A menu's Show or Hide carries its labelled direction as a third argument; a row that changed state while the menu
            // was open does nothing (no confirmation either).
            if (args.Length > 2 && GraphicsRowToggle.Contradicts(GraphicsRowToggle.Plan(row, rowOnAir, args[1] as string ?? "", null), args[2] as string)) return ControlInvokeResult.Success;
            var hiding = GraphicsRowToggle.HideCount(row, rowOnAir, args.Length > 1 ? args[1] as string ?? "" : "");
            if (hiding > 1)
            {
                if (root is null) return ControlInvokeResult.Fail("Hiding several graphics needs the window open to ask first.");
                var answer = await GraphicsConfirm.AskAsync(root, $"Hide {hiding} graphics?", $"{row.Name} has {hiding} graphics on Program. Hide all of them?", "Hide");
                if (answer == GraphicsConfirmAnswer.Blocked) return Blocked(studio, GraphicsConfirm.BlockedReason($"hide {row.Name}"));
                if (answer == GraphicsConfirmAnswer.Declined) return ControlInvokeResult.Success;
            }
        }
        return await InvokeAsync(studio, actionId, args);
    }

    /// <summary>A confirmation that could not open (another dialog owns the window): the operator is told on the rail footer and
    /// the command status, since a hotkey caller discards the result. Never a silent no-op.</summary>
    private static ControlInvokeResult Blocked(StudioViewModel studio, string reason)
    {
        studio.GraphicsPlayout.ReportStatus(reason);
        studio.CommandStatus = reason;
        return ControlInvokeResult.Fail(reason);
    }

    public static async Task<ControlInvokeResult> InvokeAsync(StudioViewModel studio, string actionId, params object?[] args)
    {
        if (Surface is { } surface) {
            ControlInvokeResult result;
            try { result = await surface(actionId, args, CancellationToken.None); }
            catch (Exception ex) when (ex is not OutOfMemoryException) { result = ControlInvokeResult.Fail(ex.Message); }
            if (result.Ok || !IsUnimplemented(result)) return result;
        }
        // StudioControlSurface implements every id below (Stage D, slice 2); this direct path
        // serves hosts without a registered surface (layout probes).
        try { return await DirectAsync(studio, actionId, args); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return ControlInvokeResult.Fail(ex.Message); }
    }

    private static bool IsUnimplemented(ControlInvokeResult result) =>
        result.Error?.Contains("not implemented by the WinUI surface", StringComparison.Ordinal) == true;

    /// <summary>The playable entry for a row: a plain row is itself; a Guest row is the entry of
    /// <paramref name="sourceId"/>, or of the current Program subject when none is given, or the
    /// first guest in the roster.</summary>
    public static GraphicsPlaylistEntry? ResolveEntry(StudioViewModel studio, string rowId, string? sourceId)
    {
        if (studio.GraphicsPlayout.Row(rowId) is not { } row) return null;
        if (row.Kind != GraphicsPlaylistRow.Guest) return GraphicsPlayoutService.EntryFor(row);
        var entries = studio.GuestEntries.Where(e => e.RowId == rowId).ToArray();
        if (sourceId is { Length: > 0 }) return entries.FirstOrDefault(e => e.SourceId == sourceId);
        var subject = studio.GraphicsProgramSubjectSourceId;
        return entries.FirstOrDefault(e => subject is not null && e.SourceId == subject) ?? entries.FirstOrDefault();
    }

    private static async Task<ControlInvokeResult> DirectAsync(StudioViewModel studio, string actionId, IReadOnlyList<object?> args)
    {
        var playout = studio.GraphicsPlayout;
        switch (actionId) {
            case PlayIn:
            case ToPreview: {
                if (ResolveEntry(studio, Str(args, 0), Str(args, 1)) is not { } entry) return ControlInvokeResult.Fail(NoEntry(Str(args, 0)));
                return Map(await (actionId == PlayIn ? playout.PlayInAsync(entry) : playout.ToPreviewAsync(entry)));
            }
            case PlayOut: {
                var first = Str(args, 0);
                if (first.StartsWith(GraphicsPlayoutService.InstancePrefix, StringComparison.Ordinal) || args.Count < 2)
                    return Map(await playout.PlayOutAsync(first));
                if (ResolveEntry(studio, first, Str(args, 1)) is not { } entry) return ControlInvokeResult.Fail(NoEntry(first));
                return Map(await playout.PlayOutAsync(entry));
            }
            case PreviewRemove: return Map(await playout.RemoveFromPreviewAsync(Str(args, 0)));
            case PlayOutAll: return Map(await playout.PlayOutAllAsync());
            case PreviewClear: return Map(await playout.ClearPreviewAsync());
            case PlaylistDefault: {
                var starterId = Str(args, 0);
                var starter = GraphicsShowStarters.All.FirstOrDefault(s => s.Id == starterId) ?? GraphicsShowStarters.All[0];
                if (studio.GraphicsWorkspace.State is not { CoreEpoch.Length: > 0 } state)
                    return ControlInvokeResult.Fail("Native Graphics is unavailable. Start the engine, then add your first graphic.");
                IReadOnlyList<GraphicsPlaylistRow> rows;
                try { rows = GraphicsWorkspaceLibrary.DefaultPlaylistFor(starter, state, ohgEnabled: studio.OhgShow is not null); }
                catch (InvalidOperationException ex) { return ControlInvokeResult.Fail(ex.Message); }
                var layouts = playout.Layouts.Count == 0 ? GraphicsWorkspaceLibrary.DefaultShotLayouts() : null;
                return await studio.GraphicsLibrary.SavePlaylistAsync(rows, layouts) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
            }
            case ShowNext: return await studio.StepGraphicsShowAsync((id, a) => InvokeAsync(studio, id, a));
            case LayoutCue: return Map(await studio.CueLayoutAsync(Str(args, 0)));
            case LayoutTake: return Map(await studio.CueAndTakeLayoutAsync(Str(args, 0)));
            case LayoutSet: {
                ShotLayout? layout;
                try { layout = System.Text.Json.JsonSerializer.Deserialize<ShotLayout>(Str(args, 0), new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web)); }
                catch (System.Text.Json.JsonException ex) { return ControlInvokeResult.Fail(ex.Message); }
                if (layout is null || !layout.IsValid) return ControlInvokeResult.Fail("That shot layout is not valid.");
                if (layout.SceneId.Length > 0 && studio.Scenes.All(scene => scene.Id != layout.SceneId)) return ControlInvokeResult.Fail($"Scene '{layout.SceneId}' is not in this show.");
                var layouts = playout.Layouts.Select(l => l.Id != layout.Id && layout.Hotkey.Length > 0 && l.Hotkey == layout.Hotkey ? l with { Hotkey = "" } : l).ToList();
                var index = layouts.FindIndex(l => l.Id == layout.Id);
                if (index < 0) layouts.Add(layout); else layouts[index] = layout;
                return await studio.GraphicsLibrary.SaveShotLayoutsAsync(layouts) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
            }
            case LayoutRemove: {
                var layouts = playout.Layouts.Where(l => l.Id != Str(args, 0)).ToArray();
                if (layouts.Length == playout.Layouts.Count) return ControlInvokeResult.Fail("That shot layout does not exist.");
                return await studio.GraphicsLibrary.SaveShotLayoutsAsync(layouts) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
            }
            case HotkeySet: {
                var rowId = Str(args, 0); var key = Str(args, 1);
                if (!GraphicsPlaylistRow.ValidHotkey(key)) return ControlInvokeResult.Fail("Hotkeys are F1 to F12.");
                if (playout.Row(rowId) is null) return ControlInvokeResult.Fail(NoEntry(rowId));
                var rows = playout.Playlist.Select(r => r.Id == rowId ? r with { Hotkey = key } : key.Length > 0 && r.Hotkey == key ? r with { Hotkey = "" } : r).ToArray();
                return await studio.GraphicsLibrary.SavePlaylistAsync(rows) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
            }
            case SlotSet: // P2: saves the row's slot choice and Stack instead; Program is unchanged (hosts without a registered surface)
            {
                var rowId = Str(args, 0); var slot = Str(args, 1).Trim(); var stack = args.Count > 2 && args[2] is bool stacked && stacked;
                if (slot.Length > 0 && (!GraphicsSlots.All.Contains(slot, StringComparer.Ordinal) || slot == GraphicsSlots.TileNames)) return ControlInvokeResult.Fail($"'{slot}' is not a slot a row can choose.");
                if (playout.Row(rowId) is null) return ControlInvokeResult.Fail(NoEntry(rowId));
                return await studio.GraphicsLibrary.SaveRowSlotAsync(rowId, slot.Length == 0 ? null : slot, stack) ? ControlInvokeResult.Success : ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
            }
            case TiesSet: // P3: saves the row's scene ties and arms the core; Program is unchanged (hosts without a registered surface)
            {
                await studio.GraphicsLibrary.LoadAsync();
                var rowId = Str(args, 0); var mode = Str(args, 1).Trim().ToLowerInvariant();
                if (StudioControlSurface.TiesSetRefusal(playout.Row(rowId), mode, Str(args, 2), studio.GraphicsTieSceneNames, out var ties) is { } bad) return bad;
                var tileBefore = playout.Playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
                if (!await studio.GraphicsLibrary.SaveRowTiesAsync(rowId, ties)) return ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
                // Owner defect 2026-12-02: a Tile names tie change for the scene on Program takes effect at once (and is logged).
                if (playout.Row(rowId)?.Kind == GraphicsPlaylistRow.TileNames && await studio.AfterTileNamesTiesEditAsync(tileBefore, "graphics.playlist.ties.set") is { Accepted: false } live)
                    return ControlInvokeResult.Fail(live.Reason);
                var armed = await playout.ArmTiedRowsAsync();
                return StudioControlSurface.TiesArmReply(armed, rowId, playout.NotArmedRowIds().Select(id => (id, playout.Row(id)?.Name ?? id)).ToArray(),
                    playout.SavedRowArmFailure(rowId));
            }
            case SlotSettingsSet: // P2: saves the show's slot settings, then sends them to the core
            {
                var settings = new GraphicsSlotSettings { ReplaceTiming = Str(args, 0).Trim(), LowerThirdSuspendsTileNames = args.Count > 1 && args[1] is bool suspends && suspends };
                if (!settings.IsValid) return ControlInvokeResult.Fail("replaceTiming must be overlap or wait.");
                if (!await studio.GraphicsLibrary.SaveSlotSettingsAsync(settings)) return ControlInvokeResult.Fail(studio.GraphicsLibrary.Status);
                return Map(await playout.ConfigureSlotsAsync(settings));
            }
            case "scene.select": // P6 Task 11: the Scene menu's Cue to Preview on a host without a registered surface (layout probes)
            {
                var sceneId = args.Count > 0 ? args[0] as string ?? "" : "";
                if (SceneSelectArgs.Refuse(sceneId, studio.Scenes.Select(scene => scene.Id).ToList()) is { } selectError) return ControlInvokeResult.Fail(selectError);
                studio.SelectSceneCommand.Execute(sceneId);
                return string.Equals(studio.PreviewSceneId, sceneId, StringComparison.Ordinal)
                    ? ControlInvokeResult.AppliedPreview(studio.PreviewSceneId) : ControlInvokeResult.Fail($"Scene '{sceneId}' was not queued on Preview.");
            }
            case TileNamesDesign: return await OpenTileNamesDesignAsync(studio, Str(args, 0));
            default: return ControlInvokeResult.Fail($"Action '{actionId}' is not a graphics playout action.");
        }
    }

    /// <summary><c>ui.graphics.tileNames.design [variant]</c>: the Tile names row's plate (variant "full", the default, or "compact") opens in the
    /// Designer, and only then does the shell move to the Graphics tab. A refusal (no Tile names row, an install the core refused, a busy
    /// editor) moves nothing and is reported where the operator is: the graphics status line every rail and Manage view mirrors
    /// (<see cref="GraphicsPlayoutService.ReportStatus"/>) and the command status (review I1, fix round 1). Any other variant is refused.</summary>
    public static Task<ControlInvokeResult> OpenTileNamesDesignAsync(StudioViewModel studio, string variant) =>
        OpenTileNamesDesignAsync(variant, studio.OpenTileNamesDesignAsync,
            () => studio.ActiveTab = CoreVideoPro.WinUI.Models.StudioTab.Overlays,
            message => { studio.GraphicsPlayout.ReportStatus(message); studio.CommandStatus = message; });

    /// <summary>The order behind <see cref="OpenTileNamesDesignAsync(StudioViewModel, string)"/>: open first; <paramref name="showGraphics"/> only
    /// after the plates opened; <paramref name="report"/> every refusal.</summary>
    internal static async Task<ControlInvokeResult> OpenTileNamesDesignAsync(string variant, Func<string, Task<GraphicsDesignResult>> open, Action showGraphics, Action<string> report)
    {
        variant = variant.Trim().ToLowerInvariant();
        if (variant.Length == 0) variant = GraphicsTileNamesDesigns.FullVariant;
        if (variant is not (GraphicsTileNamesDesigns.FullVariant or GraphicsTileNamesDesigns.CompactVariant)) return Refused("variant must be full or compact.");
        var result = await open(variant);
        if (!result.Ok) return Refused(result.Message);
        showGraphics();
        return ControlInvokeResult.Success;

        ControlInvokeResult Refused(string message) { report(message); return ControlInvokeResult.Fail(message); }
    }

    private static string NoEntry(string rowId) => rowId.Length == 0 ? "Choose a playlist row first." : $"Playlist row '{rowId}' has nothing to play. Add a source in Sources or choose another row.";
    private static ControlInvokeResult Map(NativeGraphicsOperationResult result) => result.Accepted ? ControlInvokeResult.Success : ControlInvokeResult.Fail(result.Reason);
    private static string Str(IReadOnlyList<object?> args, int index) => index < args.Count && args[index] is { } value ? value.ToString() ?? "" : "";
}
