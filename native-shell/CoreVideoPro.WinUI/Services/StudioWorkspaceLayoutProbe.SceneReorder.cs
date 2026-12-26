using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Services;

/// <summary>#1610: the Studio Scenes rail's reorder affordances at each qualified size. Every scene button can start a drag and
/// its row accepts a drop; the first and last rows' grips are inside the rail's viewport and the window (visible, not just
/// present); the Scene menu on a row carries Move up / Move down, and at the smallest size Move down then Move up (UIA invoke)
/// moves that row and puts it back without touching Program or Preview.</summary>
internal static partial class StudioWorkspaceLayoutProbe
{
    private static async Task CheckSceneRailReorderAsync(StudioWorkspace page, StudioViewModel studio, List<string> failures, List<string> checks,
        string directory, int width, int height, bool exercise)
    {
        var check = $"scene-rail-reorder-{width}x{height}";
        async Task Settle(int ms = 120) { await Task.Delay(ms); page.UpdateLayout(); }
        var repeater = (ItemsRepeater)page.FindName("SceneRailRepeater");
        var viewport = FindAncestor<ScrollViewer>(repeater);
        if (viewport is null) { failures.Add($"{check}: the scene rail has no scroll viewport"); return; }
        foreach (var index in new[] { 0, studio.SceneItems.Count - 1 })
        {
            var item = studio.SceneItems[index];
            var row = repeater.GetOrCreateElement(index) as FrameworkElement;
            row?.StartBringIntoView(new BringIntoViewOptions { AnimationDesired = false });
            await Settle();
            var button = row is null ? null : StudioWorkspace.SceneRailButton(row, item.Id);
            var grip = row is null ? null : Descendants(row).OfType<TextBlock>().FirstOrDefault(t => AutomationProperties.GetAutomationId(t) == "SceneRailGrip");
            if (button is null || !button.CanDrag) failures.Add($"{check}: {item.Name} cannot be dragged");
            if (row is null || !row.AllowDrop) failures.Add($"{check}: {item.Name}'s row does not accept a drop");
            if (grip is null || !Visible(grip) || !Inside(grip, viewport) || !Inside(grip, page))
                failures.Add($"{check}: the grip on {item.Name} is missing or clipped ({(grip is null ? "not found" : Box(grip, page))}; rail viewport {Box(viewport, page)})");
        }
        await ReviewImageWriter.SaveAsync(page, Path.Combine(directory, $"scene-rail-reorder-{width}x{height}.png"));
        checks.Add($"{check}: every scene button drags and its row takes a drop; the first and last grips are inside the rail and the window");

        if (!exercise || studio.SceneItems.Count < 3) return;
        var target = studio.SceneItems[1].Id;
        var before = studio.SceneItems.Select(i => i.Id).ToList();
        var program = studio.ActiveSceneId; var preview = studio.PreviewSceneId;
        foreach (var (text, expected) in new[] { (SceneMenuBuilder.MoveDownText, 2), (SceneMenuBuilder.MoveUpText, 1) })
        {
            var row = repeater.GetOrCreateElement(studio.SceneItems.ToList().FindIndex(i => i.Id == target)) as FrameworkElement;
            row?.StartBringIntoView(new BringIntoViewOptions { AnimationDesired = false });
            await Settle();
            var button = row is null ? null : StudioWorkspace.SceneRailButton(row, target);
            if (button?.ContextFlyout is not MenuFlyout menu) { failures.Add($"{check}: no Scene menu on {target}"); return; }
            menu.ShowAt(button);
            MenuFlyoutItem? entry = null;
            for (var wait = 0; wait < 100 && !(menu.IsOpen && (entry = menu.Items.OfType<MenuFlyoutItem>().FirstOrDefault(i => i.Text == text)) is { IsLoaded: true }); wait++) await Task.Delay(20);
            if (entry is not { IsEnabled: true }) { failures.Add($"{check}: '{text}' is missing or disabled on {target} ({string.Join(" | ", menu.Items.OfType<MenuFlyoutItem>().Select(i => i.Text))})"); menu.Hide(); return; }
            ((IInvokeProvider)new MenuFlyoutItemAutomationPeer(entry).GetPattern(PatternInterface.Invoke)).Invoke();
            menu.Hide();
            await Settle(200);
            var at = studio.SceneItems.ToList().FindIndex(i => i.Id == target);
            if (at != expected) failures.Add($"{check}: {text} left {target} at {at}, expected {expected}");
        }
        if (!studio.SceneItems.Select(i => i.Id).SequenceEqual(before)) failures.Add($"{check}: Move down then Move up did not restore the rail order");
        if (studio.ActiveSceneId != program || studio.PreviewSceneId != preview) failures.Add($"{check}: a rail move changed Program or Preview");
        checks.Add($"{check}-menu: the rail Scene menu's Move down / Move up move the row and put it back; Program and Preview unchanged");
    }

    private static T? FindAncestor<T>(DependencyObject? element) where T : DependencyObject
    {
        for (var current = element is null ? null : VisualTreeHelper.GetParent(element); current is not null; current = VisualTreeHelper.GetParent(current))
            if (current is T match) return match;
        return null;
    }

    private static bool Inside(FrameworkElement element, FrameworkElement container)
    {
        if (element.ActualWidth <= 0 || element.ActualHeight <= 0) return false;
        var box = element.TransformToVisual(container).TransformBounds(new Windows.Foundation.Rect(0, 0, element.ActualWidth, element.ActualHeight));
        return box.X >= -1 && box.Y >= -1 && box.X + box.Width <= container.ActualWidth + 1 && box.Y + box.Height <= container.ActualHeight + 1;
    }

    private static string Box(FrameworkElement element, FrameworkElement page)
    {
        var box = element.TransformToVisual(page).TransformBounds(new Windows.Foundation.Rect(0, 0, element.ActualWidth, element.ActualHeight));
        return $"{box.X:F0},{box.Y:F0} {box.Width:F0}x{box.Height:F0}";
    }
}
