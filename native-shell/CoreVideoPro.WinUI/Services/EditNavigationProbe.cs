using System.Diagnostics;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Graphics;
using Windows.Graphics.Imaging;
using Windows.Storage;
using Windows.Storage.Streams;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P6 task 3: an Edit link lands on the Sources row / the Scenes list entry, visibly and focused.</summary>
internal static class EditNavigationProbe
{
    internal static async Task CheckAsync(Window window, List<string> checks, string directory)
    {
        var previousPath = Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH");
        Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH", Path.Combine(directory, "isolated-graphics-edit-" + Guid.NewGuid().ToString("N") + ".json"));
        try { await RunAsync(window, checks, directory); }
        finally { Environment.SetEnvironmentVariable("COREVIDEO_GRAPHICS_DOCUMENT_PATH", previousPath); }
    }

    private static async Task RunAsync(Window window, List<string> checks, string directory)
    {
        var store = new InMemoryProductionOutputPreferencesStore();
        await using var studio = new StudioViewModel(StudioStartupBootstrap.Create(store, startInteractiveServices: false));
        var slots = studio.ShowInputEditors.ToArray();
        var alice = new Participant { Id = "synthetic-a", Name = "Alice test source", Health = FeedHealth.Live };
        var camera = new CaptureDevice { Id = "synthetic-camera", Name = "Studio camera", NativeDeviceId = "synthetic", Vendor = "uvc", Inputs = [], SelectedInputId = "" };
        var clip = new MediaAsset { Id = "synthetic-clip", Name = "Opening clip", Kind = "video" };
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomParticipantsForInputs))!.SetValue(studio, new Participant[] { alice });
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomVideoParticipants))!.SetValue(studio, new Participant[] { alice });
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.MediaBinGroups))!.SetValue(studio,
            new MediaBinGroup[] { new() { Kind = "video", Label = "Video", Assets = [clip] } });
        studio.CaptureDevices.Add(camera);
        foreach (var input in slots) input.RefreshSourceOptions([alice], [camera], mediaAssets: [clip]);
        slots[0].SelectedUnifiedSourceId = "zoom:synthetic-a";
        slots[1].SelectedUnifiedSourceId = "capture:synthetic-camera";
        slots[2].SelectedUnifiedSourceId = "media:synthetic-clip";
        foreach (var input in slots) input.RefreshSourceOptions([alice], [camera], mediaAssets: [clip]);

        var stage = new StudioWorkspace { ViewModel = studio };
        window.Content = stage; window.AppWindow.Resize(new SizeInt32(1600, 950));
        await Eventually(() => stage.IsLoaded);
        await Task.Delay(500);

        // Source: opens Sources (StudioTab.Inputs) on that row with the inspector open.
        var program = studio.ActiveSceneId;
        var result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Source, "capture:synthetic-camera"));
        Require(result.Ok, "Source edit link refused: " + result.Error);
        await Eventually(() => Descendants(stage).OfType<SourcesWorkspaceControl>().Any(w => w.IsLoaded));
        var workspace = Descendants(stage).OfType<SourcesWorkspaceControl>().Single();
        await Eventually(() => workspace.State.InspectorOpen);
        var row = Descendants(workspace).OfType<SourcesTableRowControl>().Single(r => r.Input.SourceId == "capture:synthetic-camera");
        await Eventually(() => Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) is DependencyObject f && (f == row || Ancestors(f).Contains(row)));
        Require(studio.ActiveTab == StudioTab.Inputs, "edit-source-opens-sources-with-row-selected-and-inspector-open: wrong tab " + studio.ActiveTab);
        Require(ReferenceEquals(workspace.State.SelectedInput, row.Input), "edit-source: row not selected; selected=" + (workspace.State.SelectedInput?.SourceId ?? "null") + " slot " + workspace.State.SelectedInput?.SlotNumber + " row slot " + row.Input.SlotNumber + " inspector " + workspace.State.InspectorOpen);
        Require(InViewport(row), "edit-source: row is outside the table viewport");
        Require(studio.ActiveSceneId == program, "edit-source changed Program");
        await Screenshot(window, Path.Combine(directory, "p6-edit-source.png"));
        checks.Add("edit-source-opens-sources-with-row-selected-and-inspector-open");

        // A filter that hides the row is cleared.
        studio.ActiveTab = StudioTab.Studio;
        await Task.Delay(100);
        workspace.State.Query = "zzz";
        Require(await Settles(() => row.Visibility == Visibility.Collapsed), "edit-source-clears-a-filter-that-hid-it: setup did not hide the row");
        // The live studio drops the synthetic camera once Sources loads, so address the slot as input-N.
        result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Source, "input-" + row.Input.SlotNumber));
        Require(result.Ok, "Source edit link refused after filter: " + result.Error);
        await Eventually(() => row.Visibility == Visibility.Visible && workspace.State.Query == "");
        Require(studio.ActiveTab == StudioTab.Inputs, "edit-source-clears-a-filter-that-hid-it: wrong tab");
        checks.Add("edit-source-clears-a-filter-that-hid-it");

        // Scene: opens Scenes on that scene; Program unchanged.
        studio.EditNavigation.Back();
        var sceneId = studio.Scenes.First(s => s.Id != program).Id;
        result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Scene, sceneId));
        Require(result.Ok, "Scene edit link refused: " + result.Error);
        await Eventually(() => Descendants(stage).OfType<SourcesPage>().Any(p => p.IsLoaded));
        var page = Descendants(stage).OfType<SourcesPage>().Single();
        var picker = (ListView)page.FindName("ScenePicker");
        await Eventually(() => Equals(picker.SelectedValue, sceneId));
        Require(studio.ActiveTab == StudioTab.Sources, "edit-scene-opens-scenes-on-that-scene-and-leaves-program: wrong tab " + studio.ActiveTab);
        Require(studio.ActiveSceneId == program, "edit-scene changed Program");
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-edit-scene.png"));
        checks.Add("edit-scene-opens-scenes-on-that-scene-and-leaves-program");

        // Graphics row: opens Graphics -> Manage with the row selected and its inspector visible.
        studio.EditNavigation.Back();
        studio.ActiveTab = StudioTab.Studio; studio.GraphicsMode = StudioViewModel.GraphicsModeDesign;
        Require(await studio.GraphicsLibrary.SavePlaylistAsync([
            new GraphicsPlaylistRow { Id = "edit-row-a", Kind = GraphicsPlaylistRow.Guest, Name = "Edit row A" },
            new GraphicsPlaylistRow { Id = "edit-row-b", Kind = GraphicsPlaylistRow.Guest, Name = "Edit row B" }]), "Could not seed graphics rows");
        result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.GraphicRow, "edit-row-b"));
        Require(result.Ok, "Graphics row edit link refused: " + result.Error);
        await Eventually(() => Descendants(stage).OfType<GraphicsPlayoutControl>().Any(c => c.Mode == GraphicsPlayoutMode.Manage && c.IsLoaded));
        var manage = Descendants(stage).OfType<GraphicsPlayoutControl>().Single(c => c.Mode == GraphicsPlayoutMode.Manage);
        await Eventually(() => manage.SelectedKeyForProbe == "edit-row-b" && manage.RowCardForProbe("edit-row-b") is { } c && c.ActualHeight > 0
            && Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) is DependencyObject f && (f == c || Ancestors(f).Contains(c)));
        Require(studio.ActiveTab == StudioTab.Overlays, "edit-graphic-row-opens-manage-with-row-selected: wrong tab " + studio.ActiveTab);
        Require(studio.GraphicsMode == "manage", "edit-graphic-row: mode " + studio.GraphicsMode);
        Require(manage.InspectorVisibleForProbe, "edit-graphic-row: inspector is not visible");
        Require(studio.ActiveSceneId == program, "edit-graphic-row changed Program");
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-edit-graphic-row.png"));
        checks.Add("edit-graphic-row-opens-manage-with-row-selected");

        // Audio channel: opens Audio with the channel selected and its button focused.
        studio.EditNavigation.Back();
        studio.AudioParticipantRows.Add(new AudioParticipantRow { Id = "synthetic-a", Name = "Alice test source" });
        result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Audio, "zoom:synthetic-a"));
        Require(result.Ok, "Audio edit link refused: " + result.Error);
        await Eventually(() => Descendants(stage).OfType<AudioPage>().Any(a => a.IsLoaded));
        var audio = Descendants(stage).OfType<AudioPage>().Single();
        var repeater = (ItemsRepeater)audio.FindName("ChannelSelectRepeater");
        await Eventually(() => studio.SelectedParticipantId == "synthetic-a" && repeater.TryGetElement(studio.AudioParticipantRows.Count - 1) is Button b
            && Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) is DependencyObject f && (f == b || Ancestors(f).Contains(b)));
        Require(studio.ActiveTab == StudioTab.Audio, "edit-audio-opens-audio-with-channel-selected: wrong tab " + studio.ActiveTab);
        Require(studio.ActiveSceneId == program, "edit-audio changed Program");
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-edit-audio.png"));
        checks.Add("edit-audio-opens-audio-with-channel-selected");

        // Unknown design: refused, nothing changes. (A real design needs a core: unit-tested through the host adapter, owner-checked, unverified here.)
        studio.EditNavigation.Back();
        studio.ActiveTab = StudioTab.Studio;
        result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Design, "nope"));
        Require(!result.Ok && result.Error == "No design 'nope'.", "edit-design-unknown-is-refused-and-tab-unchanged: " + result.Ok + " " + result.Error);
        Require(studio.ActiveTab == StudioTab.Studio, "edit-design-unknown: tab changed to " + studio.ActiveTab);
        checks.Add("edit-design-unknown-is-refused-and-tab-unchanged");

        // ---- Back affordance (task 5) ----
        studio.ActiveTab = StudioTab.Studio;
        await Task.Delay(400);
        var backButton = (Button)stage.FindName("EditBackButton");
        Require(backButton is not null, "back-button-hidden-without-a-return-point: EditBackButton not found");
        Require(!studio.EditNavigation.CanGoBack && backButton!.Visibility == Visibility.Collapsed, "back-button-hidden-without-a-return-point: visible with no return point");
        checks.Add("back-button-hidden-without-a-return-point");

        var railControl = Descendants(stage).OfType<GraphicsRailControl>().FirstOrDefault();
        var railScroll = railControl is null ? null : Descendants(railControl).OfType<ScrollViewer>().FirstOrDefault(v => v.Tag as string == "rail-scroll");
        var host = Descendants(stage).OfType<ShowMultiviewHost>().FirstOrDefault();
        var sceneButton = FindSceneButton(stage, studio.ActiveSceneId);
        Require(sceneButton is not null, "back-returns-focus-to-the-origin: no active scene button in the Studio rail");
        var beforeActive = studio.ActiveSceneId; var beforePreview = studio.PreviewSceneId;
        var beforePanel = studio.ShowGraphicsPanel; var beforeWidth = studio.GraphicsRailWidth;
        var beforeOffset = railScroll?.VerticalOffset ?? 0; var beforeRects = host?.TileRects;
        sceneButton!.Focus(FocusState.Programmatic);
        result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Source, "input-" + slots[1].SlotNumber), sceneButton);
        Require(result.Ok, "Back probe: source link refused: " + result.Error);
        await Eventually(() => studio.ActiveTab == StudioTab.Inputs && backButton.Visibility == Visibility.Visible && backButton.ActualWidth > 0);
        Require(studio.EditNavigation.BackLabel == "Back to Studio", "back label: " + studio.EditNavigation.BackLabel);
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-back-visible.png"));
        new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(backButton).Invoke();
        await Eventually(() => studio.ActiveTab == StudioTab.Studio);
        var focusOk = await Settles(() => Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) == sceneButton);
        await Task.Delay(150);
        Require(studio.ActiveSceneId == beforeActive && studio.PreviewSceneId == beforePreview, "back-restores-studio-unchanged: scenes changed");
        Require(studio.ShowGraphicsPanel == beforePanel && studio.GraphicsRailWidth == beforeWidth, "back-restores-studio-unchanged: rail changed");
        Require(Math.Abs((railScroll?.VerticalOffset ?? 0) - beforeOffset) < 0.5, "back-restores-studio-unchanged: rail scroll moved");
        Require(ReferenceEquals(host?.TileRects, beforeRects), "back-restores-studio-unchanged: multiview TileRects replaced");
        Require(backButton.Visibility == Visibility.Collapsed, "back-restores-studio-unchanged: Back still visible");
        checks.Add("back-restores-studio-unchanged");
        var focused = Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot);
        Require(focusOk, "back-returns-focus-to-the-origin: focus is " + focused?.GetType().Name);
        checks.Add("back-returns-focus-to-the-origin");

        // ---- Source menu on the Sources list (P6 task 9) ----
        studio.ActiveTab = StudioTab.Inputs;
        await Eventually(() => Descendants(stage).OfType<SourcesWorkspaceControl>().Any(w => w.IsLoaded));
        var menuWorkspace = Descendants(stage).OfType<SourcesWorkspaceControl>().Single();
        await Eventually(() => Descendants(menuWorkspace).OfType<SourcesTableRowControl>().Count() >= 3);
        menuWorkspace.State.Query = ""; menuWorkspace.State.InspectorOpen = false;
        var menuRows = Descendants(menuWorkspace).OfType<SourcesTableRowControl>().ToDictionary(r => r.Input.SlotNumber);
        var row2 = menuRows[2];
        menuWorkspace.State.SelectedInput = menuRows[1].Input;
        studio.EditNavigation.Back();
        var backBefore = studio.EditNavigation.CanGoBack;
        studio.ActiveTab = StudioTab.Inputs;
        await Task.Delay(200);
        var rowFlyout = (MenuFlyout)row2.ContextFlyout;
        async Task<MenuFlyoutItem> OpenAndFind(string text)
        {
            rowFlyout.ShowAt(row2);
            await Eventually(() => rowFlyout.IsOpen && rowFlyout.Items.OfType<MenuFlyoutItem>().Any(i => i.Text.StartsWith(text, StringComparison.Ordinal)));
            return rowFlyout.Items.OfType<MenuFlyoutItem>().First(i => i.Text.StartsWith(text, StringComparison.Ordinal));
        }

        var editItem = await OpenAndFind("Edit source");
        Require(rowFlyout.Items.All(i => i.KeyboardAccelerators.Count == 0), "menus-register-no-keyboard-accelerators: an item has a KeyboardAccelerator");
        checks.Add("menus-register-no-keyboard-accelerators");
        var canGoBackBefore = studio.EditNavigation.CanGoBack;
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(editItem).Invoke();
        await Eventually(() => ReferenceEquals(menuWorkspace.State.SelectedInput, row2.Input) && menuWorkspace.State.InspectorOpen);
        Require(studio.ActiveTab == StudioTab.Inputs && studio.EditNavigation.CanGoBack == canGoBackBefore && !studio.EditNavigation.CanGoBack,
            "sources-row-menu-edit-source-reveals-in-place: tab " + studio.ActiveTab + " canGoBack " + studio.EditNavigation.CanGoBack + " (before " + backBefore + ")");
        checks.Add("sources-row-menu-edit-source-reveals-in-place");

        var programBefore = studio.ActiveSceneId; var previewBefore = studio.PreviewSceneId;
        var previewItem = await OpenAndFind("Send to Preview");
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(previewItem).Invoke();
        await Eventually(() => studio.PreviewSceneId != previewBefore || studio.PreviewSceneId.StartsWith("multiview-solo", StringComparison.Ordinal));
        Require(studio.ActiveSceneId == programBefore, "sources-row-menu-send-to-preview-leaves-program: Program changed");
        Require(studio.PreviewSceneId.StartsWith("multiview-solo", StringComparison.Ordinal), "sources-row-menu-send-to-preview-leaves-program: Preview is " + studio.PreviewSceneId);
        checks.Add("sources-row-menu-send-to-preview-leaves-program");

        studio.ActiveTab = StudioTab.Inputs;
        row2.Focus(FocusState.Programmatic);
        await Task.Delay(100);
        rowFlyout.ShowAt(row2);
        await Eventually(() => rowFlyout.IsOpen);
        rowFlyout.Hide();
        var rowFocused = await Settles(() => Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) is DependencyObject f && (f == row2 || Ancestors(f).Contains(row2)));
        Require(rowFocused, "escape-returns-focus-to-the-row: focus is " + Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot)?.GetType().Name);
        checks.Add("escape-returns-focus-to-the-row");

        // ---- Multiview tile menu (P6 task 10) ----
        studio.EditNavigation.Back();
        studio.ActiveTab = StudioTab.Studio;
        await Task.Delay(400);
        var tileHost = Descendants(stage).OfType<ShowMultiviewHost>().First();
        var originalRects = tileHost.TileRects;
        tileHost.TileRects = new MultiviewTile[]
        {
            new() { SourceId = "zoom:synthetic-a", Slot = 0, Role = "source", Label = "Alice", X = 0, Y = 0, W = .33, H = 1 },
            new() { SourceId = "capture:synthetic-camera", Slot = 1, Role = "source", Label = "Camera", X = .33, Y = 0, W = .33, H = 1 },
            new() { SourceId = "", Slot = 2, Role = "source", Label = "Clip", X = .66, Y = 0, W = .34, H = 1 },
        };
        await Task.Delay(300);
        var tileFlyout = tileHost.OpenTileMenuForProbe(2);
        Require(tileFlyout.Items.OfType<MenuFlyoutItem>().Any(i => i.Text.StartsWith("Send to Preview", StringComparison.Ordinal)),
            "multiview-tile-edit-source: tile menu was not built");
        Require(tileFlyout.Items.All(i => i.KeyboardAccelerators.Count == 0), "multiview-tile-menu: an item has a KeyboardAccelerator");
        var tileProgram = studio.ActiveSceneId;
        var tileButton = Descendants(tileHost).OfType<Button>().First(b => b.Tag is MultiviewTile t && t.Slot == 2);
        tileFlyout.ShowAt(tileButton);
        await Eventually(() => tileFlyout.IsOpen);
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-tile-menu.png"));
        var tileEdit = tileFlyout.Items.OfType<MenuFlyoutItem>().First(i => i.Text.StartsWith("Edit source", StringComparison.Ordinal));
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(tileEdit).Invoke();
        var tileWorkspace = Descendants(stage).OfType<SourcesWorkspaceControl>().FirstOrDefault();
        await Eventually(() => studio.ActiveTab == StudioTab.Inputs
            && Descendants(stage).OfType<SourcesWorkspaceControl>().FirstOrDefault() is { } w && w.IsLoaded && w.State.InspectorOpen
            && w.State.SelectedInput?.SlotNumber == 3);
        Require(studio.ActiveSceneId == tileProgram, "multiview-tile-edit-source: Program changed");
        checks.Add("multiview-tile-edit-source-opens-sources-with-row-selected");

        Require(studio.EditNavigation.CanGoBack, "multiview-tile-menu-then-back-restores-studio: no Back after the jump");
        studio.EditNavigation.Back();
        await Eventually(() => studio.ActiveTab == StudioTab.Studio);
        await Task.Delay(300);
        Require(studio.ActiveSceneId == tileProgram, "multiview-tile-menu-then-back-restores-studio: Program changed");
        Require(Descendants(stage).OfType<ShowMultiviewHost>().Any(h => h.IsLoaded && h.ActualWidth > 0), "multiview-tile-menu-then-back-restores-studio: wall not visible");
        checks.Add("multiview-tile-menu-then-back-restores-studio");
        tileHost.TileRects = originalRects;
        window.Content = new Grid();
    }

    private static Button? FindSceneButton(DependencyObject root, string sceneId) =>
        Descendants(root).OfType<Button>().FirstOrDefault(b => b.Command is not null && b.IsLoaded && b.CommandParameter is string id && id == sceneId && b.Content is Grid);

    private static bool InViewport(FrameworkElement row)
    {
        var scroller = Ancestors(row).OfType<ScrollViewer>().FirstOrDefault();
        var top = row.TransformToVisual(scroller ?? (UIElement)row.XamlRoot.Content).TransformPoint(new(0, 0)).Y;
        var height = scroller?.ViewportHeight ?? row.XamlRoot.Size.Height;
        return top >= -1 && top + row.ActualHeight <= height + 1;
    }

    private static async Task Screenshot(Window window, string path)
    {
        var bitmap = new RenderTargetBitmap();
        await bitmap.RenderAsync((FrameworkElement)window.Content);
        var buffer = await bitmap.GetPixelsAsync();
        using var reader = DataReader.FromBuffer(buffer);
        var bytes = new byte[buffer.Length]; reader.ReadBytes(bytes);
        var dir = Path.GetDirectoryName(Path.GetFullPath(path))!;
        Directory.CreateDirectory(dir);
        var folder = await StorageFolder.GetFolderFromPathAsync(dir);
        var file = await folder.CreateFileAsync(Path.GetFileName(path), CreationCollisionOption.ReplaceExisting);
        using var stream = await file.OpenAsync(FileAccessMode.ReadWrite);
        var encoder = await BitmapEncoder.CreateAsync(BitmapEncoder.PngEncoderId, stream);
        encoder.SetPixelData(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Premultiplied, (uint)bitmap.PixelWidth, (uint)bitmap.PixelHeight, 96, 96, bytes);
        await encoder.FlushAsync();
    }

    private static IEnumerable<DependencyObject> Ancestors(DependencyObject node)
    { for (var p = VisualTreeHelper.GetParent(node); p is not null; p = VisualTreeHelper.GetParent(p)) yield return p; }
    private static async Task Eventually(Func<bool> condition)
    { var timer = Stopwatch.StartNew(); while (!condition()) { if (timer.ElapsedMilliseconds > 5000) throw new InvalidOperationException("Edit navigation condition timed out"); await Task.Delay(20); } }
    private static async Task<bool> Settles(Func<bool> condition)
    { var timer = Stopwatch.StartNew(); while (!condition()) { if (timer.ElapsedMilliseconds > 3000) return false; await Task.Delay(20); } return true; }
    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    { for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++) { var child = VisualTreeHelper.GetChild(root, i); yield return child; foreach (var item in Descendants(child)) yield return item; } }
}
