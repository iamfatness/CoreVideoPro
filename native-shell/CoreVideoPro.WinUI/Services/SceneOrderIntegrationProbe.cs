using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

// #1610: scene reorder on the compiled Sources page scene list, end to end through the real view model, production persistence
// (an isolated in-memory show) and the control surface. No native process, device, meeting or owner preference file; no input
// injection (menu items are invoked through UI Automation, a drop through the view model call the Drop handler makes).
internal static class SceneOrderIntegrationProbe
{
    private sealed class MemoryStore : IProductionOutputPreferencesStore
    {
        public ProductionOutputPreferences Value { get; set; } = new();
        public ProductionOutputPreferences? Load() => Value;
        public void Save(ProductionOutputPreferences value) => Value =
            ProductionOutputPreferencesSerializer.Deserialize(ProductionOutputPreferencesSerializer.Serialize(value))!;
    }

    // The owner's default window and the smallest qualified Studio size (StudioWorkspaceLayoutProbe).
    private static readonly (int Width, int Height)[] Sizes = [(1920, 1080), (1360, 768)];

    internal static async Task CheckAsync(Window window, List<string> checks, string? reviewDirectory = null)
    {
        var store = new MemoryStore();
        await using var studio = new StudioViewModel(StudioStartupBootstrap.Create(store, CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false));
        Require(studio.TryCreateNamedScene("solo", "Probe desk", out _), "Could not create the probe's custom scene");
        var customId = studio.PreviewSceneId;
        var page = new SourcesPage { ViewModel = studio };
        window.Content = page;
        var programId = studio.ActiveSceneId;
        var previewId = studio.PreviewSceneId;
        var keysBefore = studio.SceneHotkeys.ToDictionary(pair => pair.Key, pair => pair.Value);

        foreach (var (width, height) in Sizes)
        {
            window.AppWindow.Resize(new SizeInt32(width, height));
            await Eventually(() => page.IsLoaded && page.Workspace is not null, $"{width}x{height}: the Sources page to load",
                () => $"loaded {page.IsLoaded}, workspace {(page.Workspace is null ? "none" : "ready")}");
            await Task.Delay(150); page.UpdateLayout();
            var picker = (ListView)page.FindName("ScenePicker");
            Require(picker.CanDragItems, "The Sources scene list cannot drag its rows (#1610)");
            // Visible, not just present: the first and last rows' grips sit inside the list and the window.
            foreach (var item in new[] { studio.SceneItems[0], studio.SceneItems[^1] })
            {
                picker.ScrollIntoView(item); page.UpdateLayout(); await Task.Delay(30);
                var row = picker.ContainerFromItem(item) as ListViewItem;
                Require(row is not null, $"{width}x{height}: no row for {item.Name}");
                var grip = Descendants(row!).OfType<TextBlock>().FirstOrDefault(t => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(t) == "ScenePickerGrip");
                Require(grip is not null && VisibleWithin(grip, picker) && VisibleWithin(grip, page),
                    $"{width}x{height}: the reorder grip on {item.Name} is missing or clipped ({Bounds(grip, page)})");
                Require(Descendants(row!).OfType<FrameworkElement>().Any(e => e.AllowDrop), $"{width}x{height}: {item.Name} does not accept a drop");
            }
            if (reviewDirectory is not null) await ReviewImageWriter.SaveAsync(page, Path.Combine(reviewDirectory, $"scene-reorder-sources-{width}x{height}.png"));
            checks.Add($"scene-reorder-sources-visible-{width}x{height}: every scene row can be dragged and dropped on, and its grip is inside the list and the window");
        }

        // Move down / Move up from the compiled Scene menu (UIA invoke), on the row's own scene, never the selected one.
        var target = studio.SceneItems[1].Id;
        var menuOrder = Order(studio);
        await InvokeMenuAsync(page, target, SceneMenuBuilder.MoveDownText);
        await Eventually(() => Order(studio).IndexOf(target) == 2, $"Move down to move {target} to place 3",
            () => $"order {string.Join(",", Order(studio))}, status '{studio.CommandStatus}'");
        Require(Order(studio).Count == menuOrder.Count, "Move down changed the number of scenes");
        await InvokeMenuAsync(page, target, SceneMenuBuilder.MoveUpText);
        await Eventually(() => Order(studio).IndexOf(target) == 1, $"Move up to move {target} back to place 2",
            () => $"order {string.Join(",", Order(studio))}, status '{studio.CommandStatus}'");
        Require(Order(studio).SequenceEqual(menuOrder), "Move down then Move up did not restore the order");
        Require(studio.ActiveSceneId == programId && studio.PreviewSceneId == previewId, "A scene menu move changed Program or Preview");
        checks.Add("scene-reorder-menu: the compiled Scene menu's Move down / Move up move that row one place and leave Program and Preview");

        // The ends are disabled with the reason.
        var (firstUp, firstMenu) = await MenuItemAsync(page, studio.SceneItems[0].Id, SceneMenuBuilder.MoveUpText);
        Require(!firstUp.IsEnabled && firstUp.Text.Contains(SceneOrderPolicy.AlreadyFirst, StringComparison.Ordinal), "Move up on the first scene is enabled or has no reason: " + firstUp.Text);
        await CloseAsync(firstMenu);
        var (lastDown, lastMenu) = await MenuItemAsync(page, studio.SceneItems[^1].Id, SceneMenuBuilder.MoveDownText);
        Require(!lastDown.IsEnabled && lastDown.Text.Contains(SceneOrderPolicy.AlreadyLast, StringComparison.Ordinal), "Move down on the last scene is enabled or has no reason: " + lastDown.Text);
        await CloseAsync(lastMenu);
        checks.Add("scene-reorder-menu-ends: Move up on the first scene and Move down on the last are disabled with the reason");

        // A drop (what OnSceneDrop calls): the custom scene takes the first starter scene's place, then a starter scene moves to the end.
        var firstStarter = studio.SceneItems.First(item => SceneCatalogPolicy.IsCatalogScene(item.Id)).Id;
        Require(studio.MoveSceneTo(customId, firstStarter), "Dropping the custom scene on the first starter scene moved nothing");
        Require(Order(studio)[0] == customId, "The dropped scene did not take the target's place");
        Require(studio.MoveSceneTo(firstStarter, Order(studio)[^1]) && Order(studio)[^1] == firstStarter, "A starter scene did not reorder like any other");
        Require(!studio.MoveSceneTo(customId, customId), "Dropping a scene on itself reported a move");
        await Eventually(() => studio.SceneItems.Select(i => i.Id).SequenceEqual(Order(studio)), "the scene list rows to follow the moved order",
            () => $"rows {string.Join(",", studio.SceneItems.Select(i => i.Id))}, order {string.Join(",", Order(studio))}");
        Require(studio.SceneItems.Select(i => i.SlotNumber).SequenceEqual(Enumerable.Range(1, studio.SceneItems.Count)), "Rail numbers do not follow the new order");
        Require(studio.ActiveSceneId == programId && studio.PreviewSceneId == previewId, "A drop changed Program or Preview");
        checks.Add("scene-reorder-drop: a drop puts the scene in the target's place, starter scenes move like custom ones, Program and Preview stay");

        // Hotkeys stay with the scene.
        Require(keysBefore.All(pair => studio.SceneHotkeys.TryGetValue(pair.Key, out var key) && key == pair.Value),
            "A reorder changed a scene's hotkey: before " + Keys(keysBefore) + ", after " + Keys(studio.SceneHotkeys));
        checks.Add("scene-reorder-hotkeys: every scene keeps its Remote TD key through the moves");

        // The control API and state.scenes[] report the same order and keys.
        using (var surface = new StudioControlSurface(studio, window.DispatcherQueue))
        {
            var list = await surface.InvokeAsync("scene.list", []);
            Require(list.Ok && list.Data is not null, "scene.list failed: " + list.Error);
            using var doc = JsonDocument.Parse(list.Data!);
            var rows = doc.RootElement.GetProperty("scenes").EnumerateArray().ToList();
            Require(rows.Select(r => r.GetProperty("id").GetString()!).SequenceEqual(Order(studio)),
                "scene.list is not in the rail order: " + string.Join(",", rows.Select(r => r.GetProperty("id").GetString())));
            Require(rows.All(r => r.GetProperty("key").GetString() == keysBefore.GetValueOrDefault(r.GetProperty("id").GetString()!, "")),
                "scene.list keys are not the scenes' own keys");
            var state = surface.GetState().Scenes;
            Require(state.Select(s => s.Id).SequenceEqual(Order(studio)) && state.All(s => s.Key == keysBefore.GetValueOrDefault(s.Id, "")),
                "state.scenes[] (Remote TD) is not in the rail order with each scene's key");
        }
        checks.Add("scene-reorder-control-api: scene.list and state.scenes[] list the rail order with each scene's own key");

        // Persistence: a fresh application model on the same show file restores the order and keys.
        var saved = Order(studio);
        Require(store.Value.SceneOrder is { } persisted && persisted.SequenceEqual(saved), "The show file does not hold the rail order");
        await using (var reloaded = new StudioViewModel(StudioStartupBootstrap.Create(store, CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false)))
        {
            Require(Order(reloaded).SequenceEqual(saved), "Restart lost the order: " + string.Join(",", Order(reloaded)));
            Require(keysBefore.All(pair => reloaded.SceneHotkeys.GetValueOrDefault(pair.Key) == pair.Value), "Restart changed a scene's hotkey");
        }
        checks.Add("scene-reorder-restart: the order and the scene-bound keys survive a fresh application model on the same show file");

        // A show saved before #1610 (v20: no SceneOrder / SceneHotkeys) loads in its implicit order with keys handed out in it.
        var legacy = new MemoryStore
        {
            Value = ProductionOutputPreferencesSerializer.Deserialize(
                $$"""{"Version":20,"RemovedCatalogSceneIds":["interview"],"CustomScenes":[{"Id":"{{customId}}","Name":"Probe desk","Layout":"host-focus","Routes":[]}]}""")!,
        };
        await using (var old = new StudioViewModel(StudioStartupBootstrap.Create(legacy, CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false)))
        {
            string[] implicitOrder = [.. ProductionCatalog.Scenes.Select(s => s.Id).Where(id => id != "interview"), customId];
            Require(Order(old).SequenceEqual(implicitOrder), "A pre-#1610 show changed order on load: " + string.Join(",", Order(old)));
            Require(implicitOrder.Select((id, i) => old.SceneHotkeys.GetValueOrDefault(id) == SceneOrderPolicy.HotkeyLetters[i].ToString()).All(ok => ok),
                "A pre-#1610 show's keys are not the positional keys Remote TD showed before: " + Keys(old.SceneHotkeys));
            Require(old.MoveScene(customId, -1), "A scene in a pre-#1610 show could not move");
            Require(legacy.Value.SceneOrder is { Count: > 0 } && legacy.Value.Version == ProductionOutputPreferences.CurrentVersion, "The upgraded show did not save its order");
        }
        checks.Add("scene-reorder-legacy-show: a v20 show loads in its old order with its old keys, reorders and saves as v21");
    }

    private static List<string> Order(StudioViewModel studio) =>
        studio.Scenes.Where(scene => !SceneCatalogPolicy.IsInternalScene(scene.Id)).Select(scene => scene.Id).ToList();

    private static string Keys(IReadOnlyDictionary<string, string> keys) => string.Join(",", keys.OrderBy(p => p.Key).Select(p => $"{p.Key}={p.Value}"));

    /// <summary>Opens the Scene menu on <paramref name="sceneId"/>'s row in the Sources scene list and returns the item that starts with
    /// <paramref name="text"/>. A ShowAt can be dropped (a previous popup still closing, a row recycled between lookups), so the row is
    /// looked up again and the menu re-shown once a second, for at most 8 s; then it fails saying what it saw (#1624 CI).</summary>
    private static async Task<(MenuFlyoutItem Item, MenuFlyout Menu)> MenuItemAsync(SourcesPage page, string sceneId, string text)
    {
        var picker = (ListView)page.FindName("ScenePicker");
        var watch = Stopwatch.StartNew();
        var attempts = 0;
        string last = "no attempt";
        while (watch.Elapsed < TimeSpan.FromSeconds(8))
        {
            attempts++;
            var item = page.ViewModel!.SceneItems.FirstOrDefault(i => i.Id == sceneId);
            if (item is null) { last = "the scene is not in the list"; await Task.Delay(100); continue; }
            picker.ScrollIntoView(item); page.UpdateLayout();
            var row = picker.ContainerFromItem(item) as ListViewItem;
            var owner = row is null ? null : Descendants(row).OfType<Grid>().FirstOrDefault(g => g.ContextFlyout is MenuFlyout);
            if (owner is null || !owner.IsLoaded || owner.XamlRoot is null)
            {
                last = $"row container {(row is null ? "not realized" : "realized")}, menu owner {(owner is null ? "not found" : $"loaded {owner.IsLoaded}")}";
                await Task.Delay(100); continue;
            }
            var flyout = (MenuFlyout)owner.ContextFlyout;
            if (flyout.IsOpen) { flyout.Hide(); await Task.Delay(100); }
            flyout.ShowAt(owner);
            var attempt = Stopwatch.StartNew();
            while (attempt.ElapsedMilliseconds < 1000)
            {
                var found = flyout.IsOpen ? flyout.Items.OfType<MenuFlyoutItem>().FirstOrDefault(i => i.Text.StartsWith(text, StringComparison.Ordinal)) : null;
                if (found is { IsLoaded: true }) return (found, flyout);
                await Task.Delay(20);
            }
            last = $"menu open {flyout.IsOpen}, target {((flyout.Target as FrameworkElement)?.DataContext as SceneDisplayItem)?.Id ?? "none"}, items [{string.Join(" | ", flyout.Items.OfType<MenuFlyoutItem>().Select(i => i.Text + (i.IsLoaded ? "" : " (not loaded)")))}]";
            if (flyout.IsOpen) flyout.Hide();
            await Task.Delay(100);
        }
        throw new InvalidOperationException($"Scene reorder probe: the Scene menu item '{text}' on {sceneId} never became available in the Sources scene list after {attempts} attempts in {watch.Elapsed.TotalSeconds:F1} s; last: {last}");
    }

    private static async Task InvokeMenuAsync(SourcesPage page, string sceneId, string text)
    {
        var (item, menu) = await MenuItemAsync(page, sceneId, text);
        Require(item.IsEnabled, $"{text} on {sceneId} is disabled: {item.Text}");
        ((IInvokeProvider)new MenuFlyoutItemAutomationPeer(item).GetPattern(PatternInterface.Invoke)).Invoke();
        await CloseAsync(menu);
    }

    private static async Task CloseAsync(MenuFlyout menu)
    {
        if (menu.IsOpen) menu.Hide();
        await Eventually(() => !menu.IsOpen, "the Scene menu to close", () => "still open");
    }

    private static bool VisibleWithin(FrameworkElement element, FrameworkElement container)
    {
        if (element.Visibility != Visibility.Visible || element.ActualWidth <= 0 || element.ActualHeight <= 0) return false;
        for (var current = element as DependencyObject; current is not null; current = VisualTreeHelper.GetParent(current))
            if (current is UIElement { Visibility: Visibility.Collapsed } or UIElement { Opacity: 0 }) return false;
        var box = element.TransformToVisual(container).TransformBounds(new Windows.Foundation.Rect(0, 0, element.ActualWidth, element.ActualHeight));
        return box.X >= -1 && box.Y >= -1 && box.X + box.Width <= container.ActualWidth + 1 && box.Y + box.Height <= container.ActualHeight + 1;
    }

    private static string Bounds(FrameworkElement? element, FrameworkElement page)
    {
        if (element is null) return "not found";
        var box = element.TransformToVisual(page).TransformBounds(new Windows.Foundation.Rect(0, 0, element.ActualWidth, element.ActualHeight));
        return $"{box.X:F0},{box.Y:F0} {box.Width:F0}x{box.Height:F0} in {page.ActualWidth:F0}x{page.ActualHeight:F0}";
    }

    /// <summary>Waits at most 10 s for <paramref name="ready"/>; a stall fails naming the step and what was seen.</summary>
    private static async Task Eventually(Func<bool> ready, string step, Func<string>? seen = null)
    {
        var watch = Stopwatch.StartNew();
        while (!ready())
        {
            if (watch.Elapsed > TimeSpan.FromSeconds(10))
                throw new InvalidOperationException($"Scene reorder probe timed out after 10 s waiting for {step}" + (seen is null ? "" : $"; saw {seen()}"));
            await Task.Delay(20);
        }
    }

    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = VisualTreeHelper.GetChild(root, i); yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }
}
