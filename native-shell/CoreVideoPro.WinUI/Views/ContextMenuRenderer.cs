using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Views;

/// <summary>The one renderer for every context menu (P6 Task 7; P1 Task 13's flyout wiring moved here), so wording, access
/// keys and disabled reasons are identical everywhere. Menus are rebuilt on every flyout Opening (state changes between opens):
/// an on-demand rebuild of a transient menu like <c>OverlayLayerMenuBuilder</c>, not a bound-collection churn, so it is outside
/// the 0xc000027b snapshot-rate rules.</summary>
internal static class ContextMenuRenderer
{
    /// <summary>Clears <paramref name="flyout"/> and fills it from <paramref name="items"/> after <see cref="ContextMenuKeys.AssignAccessKeys"/>.
    /// A separator becomes a <see cref="MenuFlyoutSeparator"/>, <c>Children</c> a <see cref="MenuFlyoutSubItem"/>, <c>IsChecked</c> a
    /// <see cref="ToggleMenuFlyoutItem"/>, anything else a <see cref="MenuFlyoutItem"/>. A disabled item reads "Text — reason" with
    /// the reason as its automation help text. Items get an <c>AccessKey</c> and never a <c>KeyboardAccelerator</c>. Escape
    /// closing the flyout and returning focus to its owner is the framework's own behaviour.</summary>
    public static void Render(MenuFlyout flyout, IReadOnlyList<GraphicsMenuItem> items, Func<GraphicsMenuItem, Task> invoke, Action<string>? onError = null)
    {
        flyout.Items.Clear();
        // A context menu (the flyout is its target's ContextFlyout) never opens during a Shift+F10 press: shot layout 10 owns the key.
        if (flyout.Target is { } target && ReferenceEquals(target.ContextFlyout, flyout) && ContextMenuKeys.SuppressIfShiftF10(flyout, clearItems: true)) return;
        AddAll(flyout.Items, ContextMenuKeys.AssignAccessKeys(items), invoke, onError);
    }

    /// <summary>Gives <paramref name="element"/> a context menu that opens on right-click and the Menu key only, rebuilt from
    /// <paramref name="items"/> on every Opening. Shift+F10 is shot layout 10, never a menu key: a keyboard-invoked request with
    /// Shift held is swallowed here. The element is made focusable so the Menu key can reach it.</summary>
    public static MenuFlyout Attach(FrameworkElement element, Func<IReadOnlyList<GraphicsMenuItem>> items, Func<GraphicsMenuItem, Task> invoke, Action<string>? onError = null)
    {
        var flyout = new MenuFlyout();
        flyout.Opening += (_, _) => Render(flyout, items(), invoke, onError);
        element.ContextFlyout = flyout;
        element.IsTabStop = true;
        element.ContextRequested += (_, e) => { if (ContextMenuKeys.IsShiftKeyboardRequest(element, e)) e.Handled = true; };
        return flyout;
    }

    private static void AddAll(IList<MenuFlyoutItemBase> target, IReadOnlyList<GraphicsMenuItem> items, Func<GraphicsMenuItem, Task> invoke, Action<string>? onError)
    {
        foreach (var item in items)
        {
            if (item.Separator) { target.Add(new MenuFlyoutSeparator()); continue; }
            MenuFlyoutItemBase built;
            if (item.Children is { } children)
            {
                var sub = new MenuFlyoutSubItem { Text = item.DisplayText };
                AddAll(sub.Items, children, invoke, onError);
                built = sub;
            }
            else
            {
                var entry = item.IsChecked is { } isChecked ? new ToggleMenuFlyoutItem { Text = item.DisplayText, IsChecked = isChecked } : new MenuFlyoutItem { Text = item.DisplayText };
                var captured = item;
                // async void: an unhandled exception here crashes the app (docs/reference/winui-crash-class-0xc000027b.md), so catch everything.
                entry.Click += async (_, _) => { if (captured.Enabled) await ContextMenuDispatcher.RunGuardedAsync(() => invoke(captured), onError); };
                built = entry;
            }
            built.IsEnabled = item.Enabled;
            if (item.AccessKey is { Length: > 0 } key) built.AccessKey = key;
            if (!item.Enabled && item.DisabledReason is { Length: > 0 } reason) AutomationProperties.SetHelpText(built, reason);
            target.Add(built);
        }
    }
}
