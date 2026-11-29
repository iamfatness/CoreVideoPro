using System.Diagnostics;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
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

        // Audio strip menu (P6 task 13): every item has an access key; Edit processing… reveals the channel in place.
        studio.AudioParticipantRows.Add(new AudioParticipantRow { Id = "synthetic-b", Name = "Bob test source" });
        await Eventually(() => repeater.TryGetElement(studio.AudioParticipantRows.Count - 1) is Button);
        var stripButton = Descendants(audio).OfType<Button>().First(b => b.Tag as string == "synthetic-a" && b.ContextFlyout is MenuFlyout);
        var stripFlyout = (MenuFlyout)stripButton.ContextFlyout;
        stripFlyout.ShowAt(stripButton);
        await Eventually(() => stripFlyout.IsOpen && stripFlyout.Items.Count == 4);
        Require(stripFlyout.Items.All(i => i.AccessKey.Length == 1 && i.KeyboardAccelerators.Count == 0)
            && stripFlyout.Items[0] is MenuFlyoutItem { Text: "Edit processing…" } && stripFlyout.Items[3] is MenuFlyoutSubItem sub && sub.Items.All(i => i.AccessKey.Length == 1),
            "audio-strip-menu-has-access-keys-on-every-item: " + string.Join(" | ", stripFlyout.Items.Select(i => i.AccessKey)));
        checks.Add("audio-strip-menu-has-access-keys-on-every-item");

        studio.SelectParticipantCommand.Execute("synthetic-b");
        await Eventually(() => studio.SelectedParticipantId == "synthetic-b");
        var stripProgram = studio.ActiveSceneId;
        var stripReturn = studio.EditNavigation.ReturnPoint;
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer((MenuFlyoutItem)stripFlyout.Items[0]).Invoke();
        await Eventually(() => studio.SelectedParticipantId == "synthetic-a");
        Require(studio.ActiveTab == StudioTab.Audio && studio.ActiveSceneId == stripProgram, "audio-strip-edit-processing-reveals-the-channel: tab " + studio.ActiveTab);
        Require(ReferenceEquals(studio.EditNavigation.ReturnPoint, stripReturn), "audio-strip-edit-processing-reveals-the-channel: captured a new return point on the Audio tab");
        checks.Add("audio-strip-edit-processing-reveals-the-channel");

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

        // ---- Program and Preview monitor menu (P6 task 12) ----
        var monitorHost = Descendants(stage).OfType<ShowMultiviewHost>().First();
        MultiviewTile[] MonitorTiles() =>
        [
            new() { SourceId = "", Slot = 0, Role = "pgm", Label = "Program", X = 0, Y = 0, W = .5, H = 1 },
            new() { SourceId = "", Slot = 1, Role = "pvw", Label = "Preview", X = .5, Y = 0, W = .5, H = 1 },
        ];
        monitorHost.TileRects = MonitorTiles();
        await Task.Delay(300);
        Require(studio.GraphicsPlayout.Row("edit-row-a") is not null, "program-monitor-menu: seeded row edit-row-a is not in the playout");
        void SetOnAir(bool on) => studio.GraphicsPlayout.Observe(new NativeGraphicsState
        {
            CoreEpoch = "probe-monitor",
            Instances = on ? [new NativeGraphicsInstance { InstanceId = GraphicsPlayoutService.InstanceIdFor("edit-row-a", ""), Label = "Edit row A", Revision = 1, ProgramRevision = 1, Visibility = "on-air" }] : [],
        });
        SetOnAir(true);
        var pgmFlyout = monitorHost.OpenTileMenuForProbe(0);
        string[] TextsOf(MenuFlyout f) => f.Items.Select(i => i switch { MenuFlyoutSubItem s => s.Text, MenuFlyoutItem m => m.Text, _ => "" }).ToArray();
        var pgmTexts = TextsOf(pgmFlyout);
        Require(pgmTexts.Length >= 6 && pgmTexts[0] == "Take" && pgmTexts[1] == "Fade to black" && pgmTexts[2] == "Edit current scene…"
            && pgmTexts[3] == "Graphics on Program ▸" && pgmTexts[^1] == "Sources in this scene ▸" && !pgmTexts.Any(t => t.Contains("Snapshot")),
            "program-monitor-menu-lists-take-ftb-edit-scene-and-on-air: " + string.Join(" | ", pgmTexts));
        var onAirSub = (MenuFlyoutSubItem)pgmFlyout.Items[3];
        Require(onAirSub.IsEnabled && onAirSub.Items.OfType<MenuFlyoutSubItem>().Any(s => s.Text == "Edit row A ▸"), "program-monitor-menu-lists-take-ftb-edit-scene-and-on-air: on-air row missing");
        Require(pgmFlyout.Items.All(i => i.KeyboardAccelerators.Count == 0), "program-monitor-menu: an item has a KeyboardAccelerator");
        checks.Add("program-monitor-menu-lists-take-ftb-edit-scene-and-on-air");

        var monitorProgram = studio.ActiveSceneId;
        var stripBefore = string.Join(",", studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId));
        var monitorButton = Descendants(monitorHost).OfType<Button>().First(b => b.Tag is MultiviewTile t && t.Role == "pgm");
        pgmFlyout.ShowAt(monitorButton);
        await Eventually(() => pgmFlyout.IsOpen);
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-monitor-menu.png"));
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer((MenuFlyoutItem)pgmFlyout.Items[2]).Invoke();
        await Eventually(() => studio.ActiveTab == StudioTab.Sources);
        Require(studio.ActiveSceneId == monitorProgram, "program-monitor-menu-actions-other-than-take-and-ftb-leave-program: Edit current scene… changed Program");
        Require(studio.EditNavigation.CanGoBack, "program-monitor-menu-actions-other-than-take-and-ftb-leave-program: no Back after Edit current scene…");
        studio.EditNavigation.Back();
        await Eventually(() => studio.ActiveTab == StudioTab.Studio);
        Require(studio.ActiveSceneId == monitorProgram && string.Join(",", studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId)) == stripBefore,
            "program-monitor-menu-actions-other-than-take-and-ftb-leave-program: Program scene or graphics strip changed");
        checks.Add("program-monitor-menu-actions-other-than-take-and-ftb-leave-program");

        // Preview: a one-up of a routed source; the pointer hit names it.
        monitorHost = Descendants(stage).OfType<ShowMultiviewHost>().First();
        monitorHost.TileRects = MonitorTiles();
        studio.PreviewMultiviewTileCommand.Execute(MultiviewSurfaceTiles.ForSource("capture:synthetic-camera", "Camera", 1));
        await Eventually(() => studio.PreviewSceneId.StartsWith("multiview-solo", StringComparison.Ordinal) && studio.PreviewSceneRoutes.Any(r => r.Visible));
        await Task.Delay(300);
        var pvwFlyout = monitorHost.OpenTileMenuForProbe(1, new Windows.Foundation.Point(.5, .5));
        var pvwTexts = TextsOf(pvwFlyout);
        var hitIndex = Array.IndexOf(pvwTexts, "") + 1;
        Require(hitIndex > 0 && hitIndex < pvwTexts.Length - 1 && pvwFlyout.Items[hitIndex] is MenuFlyoutSubItem hitSub && hitSub.Text.EndsWith(" ▸", StringComparison.Ordinal)
            && hitSub.Items.OfType<MenuFlyoutItem>().Any(i => i.Text.StartsWith("Edit source", StringComparison.Ordinal))
            && ((MenuFlyoutSubItem)pvwFlyout.Items[^1]).Items.OfType<MenuFlyoutSubItem>().Any(s => s.Text == hitSub.Text),
            "preview-monitor-hit-source-submenu-names-the-routed-source: " + string.Join(" | ", pvwTexts));
        checks.Add("preview-monitor-hit-source-submenu-names-the-routed-source");

        // Spec acceptance (graphic row): Graphics on air > row > Edit text… opens Manage on that row; Back returns to Studio.
        var rowProgram = studio.ActiveSceneId;
        var rowFlyout2 = monitorHost.OpenTileMenuForProbe(0);
        var rowOnAir = (MenuFlyoutSubItem)rowFlyout2.Items[3];
        var rowSub = rowOnAir.Items.OfType<MenuFlyoutSubItem>().Single(s => s.Text == "Edit row A ▸");
        var editTextItem = rowSub.Items.OfType<MenuFlyoutItem>().First(i => i.Text.StartsWith("Edit text", StringComparison.Ordinal));
        Require(editTextItem.IsEnabled, "program-monitor-on-air-edit-text-opens-manage-on-that-row-and-back-returns: Edit text… is disabled");
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(editTextItem).Invoke();
        await Eventually(() => Descendants(stage).OfType<GraphicsPlayoutControl>().Any(c => c.Mode == GraphicsPlayoutMode.Manage && c.IsLoaded
            && c.SelectedKeyForProbe == "edit-row-a"));
        Require(studio.ActiveTab == StudioTab.Overlays && studio.ActiveSceneId == rowProgram, "program-monitor-on-air-edit-text-opens-manage-on-that-row-and-back-returns: tab " + studio.ActiveTab);
        studio.EditNavigation.Back();
        await Eventually(() => studio.ActiveTab == StudioTab.Studio);
        Require(studio.ActiveSceneId == rowProgram, "program-monitor-on-air-edit-text-opens-manage-on-that-row-and-back-returns: Program changed on Back");
        checks.Add("program-monitor-on-air-edit-text-opens-manage-on-that-row-and-back-returns");
        SetOnAir(false);
        Descendants(stage).OfType<ShowMultiviewHost>().First().TileRects = originalRects;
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
