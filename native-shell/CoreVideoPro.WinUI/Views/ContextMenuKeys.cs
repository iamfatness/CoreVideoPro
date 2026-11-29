using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Input;
using Windows.System;
using Windows.UI.Core;

namespace CoreVideoPro.WinUI.Views;

/// <summary>Keyboard rules shared by every context menu (P6 Task 7). Every item has an access key, unique on its level, and no
/// item ever gets a <c>KeyboardAccelerator</c>, so a menu never steals an F-key. Menus open from right-click and the Menu key
/// only. <b>Shift+F10 is never a menu key</b> (coordinator ruling 2026-11-28): it is shot layout 10 whatever has focus
/// (<see cref="Services.GraphicsHotkeyRouter.IsHandled"/> consumes every Shift+F1..F12), and <see cref="ContextMenuRenderer.Attach"/>
/// swallows a keyboard context request that arrives with Shift held.</summary>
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

    /// <summary>The keys that open a context menu from the keyboard: the Menu (Application) key alone. Never Shift+F10.</summary>
    public static bool OpensContextMenu(VirtualKey key, VirtualKeyModifiers mods) => key == VirtualKey.Application && mods == VirtualKeyModifiers.None;

    /// <summary>True for a keyboard-invoked context request with Shift down: that is Shift+F10, which belongs to shot layout 10.</summary>
    internal static bool IsShiftKeyboardRequest(FrameworkElement element, ContextRequestedEventArgs e) =>
        !e.TryGetPosition(element, out _) &&
        InputKeyboardSource.GetKeyStateForCurrentThread(VirtualKey.Shift).HasFlag(CoreVirtualKeyStates.Down);
}
