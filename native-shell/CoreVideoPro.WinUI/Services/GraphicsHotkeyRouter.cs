using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Windows.System;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Pure F-key routing for graphics playout (issue #1076, P1 Studio rail). F1..F12 toggle the
/// playlist row carrying that hotkey (Show, or Hide when on air; a Guest row resolves to the current
/// Program subject downstream, so sourceId is passed as null). Ctrl+F cues the row. Shift+F1..F11 cue
/// the shot layout carrying that hotkey. Ctrl+Shift+F12 clears all (asking first via the operator path) (Shift+F12 is no
/// longer bound). Ctrl+Space steps through the Show list (<see cref="ShowNextAction"/>, W4) only when the operator turned the step key on
/// (<c>GraphicsRailStepKeyEnabled</c>, off by default); off, Ctrl+Space is not handled and passes through. Nothing routes while a text
/// input has focus, so typing a name never fires a graphic.</summary>
public static class GraphicsHotkeyRouter
{
    public sealed record Route(string ActionId, IReadOnlyList<object?> Args);

    public const string RowToggleAction = "graphics.row.toggle", ToPreviewAction = "graphics.toPreview", PlayOutAllAction = "graphics.playOutAll", LayoutCueAction = "graphics.layout.cue",
        ShowNextAction = "graphics.show.next";

    /// <summary>Whether the key press is consumed. Every routed key is; so is every Shift+F1..F12 even when it
    /// does nothing (typing, or unbound), so the OS never turns Shift+F10 into a context menu. Confirmation for
    /// Clear all and multi-instance hides lives in the operator path (GraphicsPlayoutActions.InvokeFromOperatorAsync).</summary>
    public static bool IsHandled(VirtualKey key, VirtualKeyModifiers modifiers, Route? route) =>
        route is not null || (modifiers == VirtualKeyModifiers.Shift && key >= VirtualKey.F1 && key <= VirtualKey.F12);

    public static Route? TryRoute(VirtualKey key, VirtualKeyModifiers modifiers, bool focusedIsTextInput, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        TryRoute(key, modifiers, focusedIsTextInput, rows, []);

    public static Route? TryRoute(VirtualKey key, VirtualKeyModifiers modifiers, bool focusedIsTextInput, IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts) =>
        TryRoute(key, modifiers, focusedIsTextInput, rows, layouts, stepKeyEnabled: false);

    /// <summary>The routes above plus the step key: Ctrl+Space is <see cref="ShowNextAction"/> when <paramref name="stepKeyEnabled"/>, else unrouted.</summary>
    public static Route? TryRoute(VirtualKey key, VirtualKeyModifiers modifiers, bool focusedIsTextInput, IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts, bool stepKeyEnabled)
    {
        if (key == VirtualKey.Space)
            return stepKeyEnabled && !focusedIsTextInput && modifiers == VirtualKeyModifiers.Control ? new(ShowNextAction, []) : null;
        if (focusedIsTextInput || key < VirtualKey.F1 || key > VirtualKey.F12) return null;
        var number = (int)key - (int)VirtualKey.F1 + 1;
        if (modifiers == VirtualKeyModifiers.Shift) {
            if (number == 12) return null;
            var layout = layouts?.FirstOrDefault(l => l.Hotkey == ShotLayout.HotkeyPrefix + number);
            return layout is null ? null : new(LayoutCueAction, [layout.Id]);
        }
        if (modifiers == (VirtualKeyModifiers.Control | VirtualKeyModifiers.Shift))
            return number == 12 ? new(PlayOutAllAction, []) : null;
        if (modifiers is not (VirtualKeyModifiers.None or VirtualKeyModifiers.Control)) return null;
        var hotkey = "F" + number;
        var row = rows?.FirstOrDefault(r => r.Hotkey == hotkey);
        if (row is null) return null;
        var action = modifiers == VirtualKeyModifiers.Control ? ToPreviewAction : RowToggleAction;
        return modifiers == VirtualKeyModifiers.None && row.Kind == GraphicsPlaylistRow.Guest ? new(action, [row.Id, null]) : new(action, [row.Id]);
    }
}

/// <summary>What one step needs: the playlist (SHOW rows are stepped in playlist order), whether a row is up on Program, why the rail is blocked
/// ("" when the core is healthy), the action runner and where the result line goes (the rail footer).</summary>
/// <paramref name="IsShowing"/> is a Show sent or accepted but not on Program yet (fix round 1, I2): the step counts it as up and hides it.
public sealed record GraphicsShowStepContext(IReadOnlyList<GraphicsPlaylistRow> Rows, Func<string, bool> IsUp, string BlockedReason,
    Func<string, object?[], Task<ControlInvokeResult>> Invoke, Action<string> Report, Func<string, bool>? IsShowing = null)
{
    public bool UpOrShowing(string rowId) => IsUp(rowId) || IsShowing?.Invoke(rowId) == true;
}

/// <summary>The step ("next") key, <c>graphics.show.next</c> (W4). Each press is one explicit operator action: it hides the tile this stepper
/// showed last if that tile is still up, then shows the next SHOW tile in order. After the last tile it hides that tile and reports
/// <see cref="EndOfList"/>; the press after that starts at the first tile again. A refusal stops the step at that tile (the next press
/// retries it). Every Show / Hide is <c>graphics.row.toggle</c> with its direction, so a row that changed state meanwhile is never inverted.
/// Nothing runs while the core is reconnecting, and a press while one is still running is ignored.</summary>
public sealed class GraphicsShowStepper
{
    public const string EndOfList = "End of the Show list.";
    public const string EmptyList = "The Show list is empty: add a graphic to step through.";
    public const string StillStepping = "The previous step is still running.";

    private string _last = "";
    private bool _busy;

    /// <summary>The SHOW row this stepper showed last ("" before the first press and after the end of the list).</summary>
    public string LastSteppedRowId => _last;

    /// <summary>The rows the next <see cref="StepAsync"/> would touch: the tile it showed last (hidden if still up) and the next SHOW tile.
    /// The switcher lease judges graphics.show.next on these (fifth review of #1500).</summary>
    public IReadOnlyList<string> RowsTouchedByNextStep(IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var show = ShowRows(rows);
        var index = IndexOf(show, _last);
        var touched = new List<string>();
        if (index >= 0) touched.Add(show[index].Id);
        if (index + 1 < show.Count) touched.Add(show[index + 1].Id);
        return touched;
    }

    public static IReadOnlyList<GraphicsPlaylistRow> ShowRows(IEnumerable<GraphicsPlaylistRow> rows) =>
        [.. rows.Where(row => GraphicsRailSections.SectionOf(row) == GraphicsRailSection.Show)];

    public async Task<ControlInvokeResult> StepAsync(GraphicsShowStepContext context)
    {
        if (context.BlockedReason.Length > 0) return Refuse(context, context.BlockedReason);
        if (_busy) return Refuse(context, StillStepping);
        var show = ShowRows(context.Rows);
        if (show.Count == 0) return Refuse(context, EmptyList);
        _busy = true;
        try
        {
            var index = IndexOf(show, _last);
            if (index >= 0 && context.UpOrShowing(show[index].Id))
            {
                var hidden = await context.Invoke(GraphicsPlayoutActions.RowToggle, [show[index].Id, "", GraphicsRowToggle.DirectionHide]);
                if (!hidden.Ok) return Refused(context, show[index], hidden);
            }
            var next = index + 1;
            if (next >= show.Count) { _last = ""; context.Report(EndOfList); return ControlInvokeResult.Success; }
            var target = show[next];
            if (!context.UpOrShowing(target.Id))
            {
                var shown = await context.Invoke(GraphicsPlayoutActions.RowToggle, [target.Id, "", GraphicsRowToggle.DirectionShow]);
                if (!shown.Ok) return Refused(context, target, shown);
            }
            _last = target.Id;
            context.Report($"Stepped to {target.Name} ({next + 1} of {show.Count}).");
            return ControlInvokeResult.Success;
        }
        finally { _busy = false; }
    }

    /// <summary>A row the stepper showed that is no longer in the Show list starts the list again.</summary>
    private static int IndexOf(IReadOnlyList<GraphicsPlaylistRow> show, string rowId)
    {
        if (rowId.Length == 0) return -1;
        for (var i = 0; i < show.Count; i++) if (show[i].Id == rowId) return i;
        return -1;
    }

    private static ControlInvokeResult Refuse(GraphicsShowStepContext context, string reason) { context.Report(reason); return ControlInvokeResult.Fail(reason); }

    private static ControlInvokeResult Refused(GraphicsShowStepContext context, GraphicsPlaylistRow row, ControlInvokeResult result)
    {
        var reason = $"Step stopped at {row.Name}: {GraphicsCoreReasons.Describe(result.Error)}";
        context.Report(reason);
        return ControlInvokeResult.Fail(reason);
    }
}
