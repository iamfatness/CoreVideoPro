using CoreVideoPro.MediaCore.Models;
using Windows.System;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Pure F-key routing for graphics playout (issue #1076, P1 Studio rail). F1..F12 toggle the
/// playlist row carrying that hotkey (Show, or Hide when on air; a Guest row resolves to the current
/// Program subject downstream, so sourceId is passed as null). Ctrl+F cues the row. Shift+F1..F11 cue
/// the shot layout carrying that hotkey. Ctrl+Shift+F12 clears all and asks first (Shift+F12 is no
/// longer bound). Nothing routes while a text input has focus, so typing a name never fires a graphic.</summary>
public static class GraphicsHotkeyRouter
{
    public sealed record Route(string ActionId, IReadOnlyList<object?> Args, bool RequiresConfirm = false);

    public const string RowToggleAction = "graphics.row.toggle", ToPreviewAction = "graphics.toPreview", PlayOutAllAction = "graphics.playOutAll", LayoutCueAction = "graphics.layout.cue";

    public static Route? TryRoute(VirtualKey key, VirtualKeyModifiers modifiers, bool focusedIsTextInput, IReadOnlyList<GraphicsPlaylistRow> rows) =>
        TryRoute(key, modifiers, focusedIsTextInput, rows, []);

    public static Route? TryRoute(VirtualKey key, VirtualKeyModifiers modifiers, bool focusedIsTextInput, IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout> layouts)
    {
        if (focusedIsTextInput || key < VirtualKey.F1 || key > VirtualKey.F12) return null;
        var number = (int)key - (int)VirtualKey.F1 + 1;
        if (modifiers == VirtualKeyModifiers.Shift) {
            if (number == 12) return null;
            var layout = layouts?.FirstOrDefault(l => l.Hotkey == ShotLayout.HotkeyPrefix + number);
            return layout is null ? null : new(LayoutCueAction, [layout.Id]);
        }
        if (modifiers == (VirtualKeyModifiers.Control | VirtualKeyModifiers.Shift))
            return number == 12 ? new(PlayOutAllAction, [], RequiresConfirm: true) : null;
        if (modifiers is not (VirtualKeyModifiers.None or VirtualKeyModifiers.Control)) return null;
        var hotkey = "F" + number;
        var row = rows?.FirstOrDefault(r => r.Hotkey == hotkey);
        if (row is null) return null;
        var action = modifiers == VirtualKeyModifiers.Control ? ToPreviewAction : RowToggleAction;
        return modifiers == VirtualKeyModifiers.None && row.Kind == GraphicsPlaylistRow.Guest ? new(action, [row.Id, null]) : new(action, [row.Id]);
    }
}
