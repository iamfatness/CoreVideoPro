using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Input;
using Windows.System;
using Windows.UI.Core;

namespace CoreVideoPro.WinUI.Views;

/// <summary>Keyboard rules shared by every context menu (P6 Task 7). Every item has an access key, unique on its level, and no
/// item ever gets a <c>KeyboardAccelerator</c>, so a menu never steals an F-key. Menus open from right-click and the Menu key
/// only. <b>Shift+F10 is never a menu key</b> (coordinator rulings 2026-11-28): the main window's root <c>PreviewKeyDown</c>
/// (<c>StudioWorkspace.OnShiftF10PreviewKeyDown</c>) marks every Shift+F10 handled before any <c>ContextRequested</c>, runs shot layout 10
/// when no text input has focus, and arms <see cref="SuppressIfShiftF10"/>, which every context menu's Opening consults
/// (<see cref="ContextMenuRenderer.Render"/> for rebuilt menus, <see cref="OnStaticContextMenuOpening"/> for static XAML ones).
/// <see cref="ContextMenuRenderer.Attach"/> also swallows a keyboard context request that arrives with Shift held.</summary>
internal static class ContextMenuKeys
{
    private const string Digits = "1234567890";

    /// <summary>Per menu level, recursively: an item that already has an access key keeps it (a builder's fixed key, such as the
    /// Hotkey submenu's 1..9, A, B, C) and reserves it first; every other non-separator item gets the first letter of its text not
    /// yet used on that level (case-insensitive), or the first unused digit when every letter is taken.</summary>
    public static IReadOnlyList<GraphicsMenuItem> AssignAccessKeys(IReadOnlyList<GraphicsMenuItem> items)
    {
        var used = new HashSet<char>(items.Where(i => !i.Separator && i.AccessKey is { Length: > 0 }).Select(i => char.ToUpperInvariant(i.AccessKey![0])));
        var result = new List<GraphicsMenuItem>(items.Count);
        foreach (var item in items)
        {
            if (item.Separator) { result.Add(item); continue; }
            var keyed = item;
            if (item.AccessKey is not { Length: > 0 })
            {
                var key = item.Text.Select(char.ToUpperInvariant).FirstOrDefault(c => char.IsLetter(c) && !used.Contains(c));
                if (key == default) key = Digits.FirstOrDefault(c => !used.Contains(c));
                if (key != default) { used.Add(key); keyed = item with { AccessKey = key.ToString() }; }
            }
            if (keyed.Children is { } children) keyed = keyed with { Children = AssignAccessKeys(children) };
            result.Add(keyed);
        }
        return result;
    }

    /// <summary>How long after a Shift+F10 press a context menu Opening is suppressed (the keyboard context request, if the platform
    /// raises one at all, arrives within the same key press).</summary>
    internal const int ShiftF10SuppressMs = 600;
    private static long _shiftF10Until;

    /// <summary>True for exactly Shift+F10 (Shift down; Ctrl, Alt and Windows up): shot layout 10, never a menu key.</summary>
    internal static bool IsShiftF10(VirtualKey key, bool shift, bool ctrl, bool alt, bool win) => key == VirtualKey.F10 && shift && !ctrl && !alt && !win;

    /// <summary>Called by the main window's root PreviewKeyDown on every Shift+F10 press, before any ContextRequested.</summary>
    internal static void ArmShiftF10Suppression() => _shiftF10Until = Environment.TickCount64 + ShiftF10SuppressMs;

    internal static void DisarmShiftF10Suppression() => _shiftF10Until = 0;

    internal static bool ShiftF10Pressed => Environment.TickCount64 < _shiftF10Until;

    /// <summary>Second line of defence behind the window-level PreviewKeyDown: a context menu that starts opening during a Shift+F10 press
    /// shows nothing. A menu rebuilt on every Opening (<paramref name="clearItems"/>) is emptied, so it has nothing to show; a static
    /// XAML menu keeps its items and is hidden on the next dispatcher turn (never re-entrantly inside Opening). True when suppressed.</summary>
    internal static bool SuppressIfShiftF10(Microsoft.UI.Xaml.Controls.Primitives.FlyoutBase flyout, bool clearItems)
    {
        if (!ShiftF10Pressed) return false;
        if (clearItems && flyout is Microsoft.UI.Xaml.Controls.MenuFlyout menu) menu.Items.Clear();
        var queue = Microsoft.UI.Dispatching.DispatcherQueue.GetForCurrentThread();
        queue?.TryEnqueue(Microsoft.UI.Dispatching.DispatcherQueuePriority.High, () =>
        {
            try { if (flyout.IsOpen) flyout.Hide(); }
            catch (Exception ex) { System.Diagnostics.Debug.WriteLine("Shift+F10 menu hide failed: " + ex.Message); }
        });
        return true;
    }

    /// <summary>XAML <c>Opening</c> handler for a static (not rebuilt) <c>ContextFlyout</c>: Shift+F10 never opens it.</summary>
    internal static void OnStaticContextMenuOpening(object? sender, object e)
    {
        if (sender is Microsoft.UI.Xaml.Controls.Primitives.FlyoutBase flyout) SuppressIfShiftF10(flyout, clearItems: false);
    }

    /// <summary>True for a keyboard-invoked context request with Shift down: that is Shift+F10, which belongs to shot layout 10.</summary>
    internal static bool IsShiftKeyboardRequest(FrameworkElement element, ContextRequestedEventArgs e) =>
        !e.TryGetPosition(element, out _) &&
        InputKeyboardSource.GetKeyStateForCurrentThread(VirtualKey.Shift).HasFlag(CoreVirtualKeyStates.Down);
}
