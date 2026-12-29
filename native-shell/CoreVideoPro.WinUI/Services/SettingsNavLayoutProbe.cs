using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Windows.Foundation;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// The Settings window's section list must be fully visible and reachable (owner-found L1 bug: at the default 1180×780 the
/// fixed-height list clipped Account to an 8 px sliver and hid Health and support). Run inside <c>--verify-account-page</c>: it
/// opens the real <see cref="ProductionSettingsWindow"/> over an isolated Studio view model (no core, no interactive services),
/// offscreen and never activated, at the default and the minimum window size, and requires every section button's bounds to lie
/// inside the visible part of the list and its UIA peer not to be offscreen. Writes a review PNG per size.
/// </summary>
internal static class SettingsNavLayoutProbe
{
    internal static async Task CheckAsync(List<string> checks, string reviewDirectory)
    {
        await using var studio = new StudioViewModel(StudioStartupBootstrap.Create(new InMemoryProductionOutputPreferencesStore(), CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false));
        var window = new ProductionSettingsWindow(studio);
        try
        {
            foreach (var (label, width, height) in new[]
                     {
                         ("default", ProductionSettingsWindow.DefaultWidth, ProductionSettingsWindow.DefaultHeight),
                         ("minimum", ProductionSettingsWindow.MinimumWidth, ProductionSettingsWindow.MinimumHeight),
                     })
            {
                window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, width, height));
                window.AppWindow.Show(false);
                window.ShowSection("account");
                var root = (FrameworkElement)window.Content;
                await Eventually(() => root.IsLoaded && root.ActualHeight > 0);
                await Task.Delay(400);
                root.UpdateLayout();

                var list = (FrameworkElement)root.FindName("SectionList");
                var viewport = Viewport(list, root);
                var buttons = Descendants(list).OfType<Button>().Where(b => b.Visibility == Visibility.Visible).ToList();
                Require(buttons.Count == ProductionSettingsSections.Keys.Count,
                    $"{label}: {buttons.Count} section buttons for {ProductionSettingsSections.Keys.Count} sections");
                foreach (var button in buttons)
                {
                    var name = FrameworkElementAutomationPeer.CreatePeerForElement(button)?.GetName() ?? "";
                    var bounds = button.TransformToVisual(root).TransformBounds(new Rect(0, 0, button.ActualWidth, button.ActualHeight));
                    Require(button.ActualHeight >= 36, $"{label} {width}x{height}: '{name}' is {button.ActualHeight:0} px tall");
                    Require(bounds.Top >= viewport.Top - 0.5 && bounds.Bottom <= viewport.Bottom + 0.5 && bounds.Left >= viewport.Left - 0.5 && bounds.Right <= viewport.Right + 0.5,
                        $"{label} {width}x{height}: '{name}' at {bounds} is outside the visible list area {viewport}");
                    Require(FrameworkElementAutomationPeer.CreatePeerForElement(button)?.IsOffscreen() == false,
                        $"{label} {width}x{height}: '{name}' is offscreen to UI Automation");
                }
                checks.Add($"settings nav {label} {width}x{height}: all {buttons.Count} section buttons fully inside the visible list ({viewport.Height:0} px) and not offscreen");
                await ReviewImageWriter.SaveAsync(root, Path.Combine(reviewDirectory, $"task-5-settings-{label}.png"));
            }
        }
        finally
        {
            window.Close();
        }
    }

    /// <summary>
    /// The visible part of the list: the window, clipped by each ancestor's layout slot (a fixed-height grid row clips what does not
    /// fit, which is how Account became an 8 px sliver) and by every ScrollViewer's viewport.
    /// </summary>
    private static Rect Viewport(FrameworkElement list, FrameworkElement root)
    {
        var visible = new Rect(0, 0, root.ActualWidth, root.ActualHeight);
        for (DependencyObject? node = list; node is not null && !ReferenceEquals(node, root); node = VisualTreeHelper.GetParent(node))
        {
            if (node is not FrameworkElement element) continue;
            if (VisualTreeHelper.GetParent(element) is UIElement parent)
            {
                var slot = LayoutInformation.GetLayoutSlot(element);
                if (slot.Width > 0 && slot.Height > 0 && !double.IsInfinity(slot.Height)) visible.Intersect(parent.TransformToVisual(root).TransformBounds(slot));
            }
            if (element is ScrollViewer scroll)
                visible.Intersect(scroll.TransformToVisual(root).TransformBounds(new Rect(0, 0, scroll.ViewportWidth, scroll.ViewportHeight)));
        }
        return visible;
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        var count = VisualTreeHelper.GetChildrenCount(root);
        for (var i = 0; i < count; i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }

    // #1661: bounded, and a stall names the probe line and the condition (ProbeWaits).
    private static Task Eventually(Func<bool> ready, [System.Runtime.CompilerServices.CallerArgumentExpression(nameof(ready))] string condition = "", [System.Runtime.CompilerServices.CallerFilePath] string file = "", [System.Runtime.CompilerServices.CallerLineNumber] int line = 0) =>
        ProbeWaits.UntilAsync(ready, condition: "settings window: " + condition, file: file, line: line);

    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }
}
