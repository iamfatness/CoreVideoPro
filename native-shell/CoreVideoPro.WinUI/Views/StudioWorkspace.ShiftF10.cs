using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml.Input;
using Windows.System;

namespace CoreVideoPro.WinUI.Views;

/// <summary>Shift+F10 is shot layout 10 and never a context-menu key, anywhere in the main window (coordinator ruling 2026-11-28,
/// P6 final review I2). StudioWorkspace is the main window's root content, so its tunnelling PreviewKeyDown sees the key before any
/// focused element and before any keyboard ContextRequested: it marks the press handled, arms
/// <see cref="ContextMenuKeys.SuppressIfShiftF10"/> (the Opening-time second line of defence) and, when no text input has focus,
/// cues shot layout 10 through the same router and operator path as the other graphics hotkeys. Menus open from right-click and the
/// Menu key only. There is no Shift+F10 KeyboardAccelerator, so the layout never fires twice.</summary>
public sealed partial class StudioWorkspace
{
    private void AttachShiftF10Guard() => PreviewKeyDown += OnShiftF10PreviewKeyDown;

    private void OnShiftF10PreviewKeyDown(object sender, KeyRoutedEventArgs args)
    {
        if (!ContextMenuKeys.IsShiftF10(args.Key, IsDown(VirtualKey.Shift), IsDown(VirtualKey.Control), IsDown(VirtualKey.Menu),
                IsDown(VirtualKey.LeftWindows) || IsDown(VirtualKey.RightWindows))) return;
        args.Handled = true;
        ProcessShiftF10(invoke: !args.KeyStatus.WasKeyDown);
    }

    /// <summary>The body of the Shift+F10 handler: arms the menu suppression and returns the layout route (null outside Studio /
    /// Graphics, while typing, or with no layout on F10). <paramref name="invoke"/> false is the probe seam: same decision, no cue.</summary>
    internal GraphicsHotkeyRouter.Route? ProcessShiftF10(bool invoke)
    {
        ContextMenuKeys.ArmShiftF10Suppression();
        var vm = _boundViewModel ?? ViewModel;
        if (vm is null) return null;
        var route = ResolveGraphicsHotkey(vm, VirtualKey.F10, VirtualKeyModifiers.Shift, out _);
        if (route is not null && invoke) _ = GraphicsPlayoutActions.InvokeFromOperatorAsync(vm, XamlRoot, route.ActionId, route.Args.ToArray());
        return route;
    }

    /// <summary>Opening handler for the static XAML context menus in this view (Shift+F10 never opens them).</summary>
    private void OnStaticContextMenuOpening(object sender, object e) => ContextMenuKeys.OnStaticContextMenuOpening(sender, e);
}
