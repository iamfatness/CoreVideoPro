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
        await using var studio = new StudioViewModel(StudioStartupBootstrap.Create(store, CoreVideoPro.Licensing.LaunchLicence.NotEnforced, startInteractiveServices: false));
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
        // The live studio can drop the synthetic camera once Sources loads (seen on the hosted CI runner), so remember the
        // slot the edit link resolved to and find the row by slot, not by the source id.
        var cameraSlot = studio.ShowInputEditors.First(i => i.SourceId == "capture:synthetic-camera").SlotNumber;
        var result = await studio.EditNavigation.OpenAsync(new EditLink(EditTargetKind.Source, "capture:synthetic-camera"));
        Require(result.Ok, "Source edit link refused: " + result.Error);
        await Eventually(() => Descendants(stage).OfType<SourcesWorkspaceControl>().Any(w => w.IsLoaded));
        var workspace = Descendants(stage).OfType<SourcesWorkspaceControl>().Single();
        await Eventually(() => workspace.State.InspectorOpen, () => "edit-source: inspector never opened; status='" + studio.CommandStatus + "' tab=" + studio.ActiveTab
            + " window=" + window.AppWindow.Size.Width + "x" + window.AppWindow.Size.Height + " stage=" + stage.ActualWidth + "x" + stage.ActualHeight
            + " workspaceWidth=" + workspace.ActualWidth + " sources=[" + string.Join(",", studio.ShowInputEditors.Select(i => i.SlotNumber + "=" + i.SourceId)) + "]");
        // Layout-independent: whatever width the display gave the workspace, Edit leaves the inspector open and visible.
        await Eventually(() => workspace.InspectorVisibleForProbe, () => "edit-source: inspector open but not visible at width " + workspace.ActualWidth);
        var naturalWidth = workspace.Width;
        foreach (var narrow in new[] { 900d, 1200d, 1600d })
        {
            workspace.Width = narrow; workspace.UpdateLayout();
            await Eventually(() => workspace.InspectorVisibleForProbe, () => "edit-source-inspector-visible-in-narrow-and-wide-layouts: hidden at forced width " + narrow);
        }
        workspace.Width = naturalWidth; workspace.UpdateLayout();
        checks.Add("edit-source-inspector-visible-in-narrow-and-wide-layouts (900/1200/1600 forced widths)");
        var row = Descendants(workspace).OfType<SourcesTableRowControl>().Single(r => r.Input.SlotNumber == cameraSlot);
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
        // The jump focuses the card itself, never its ▲/▼ or ✕ Remove buttons (a stray Enter/Space must not reorder or remove).
        var manageCard = manage.RowCardForProbe("edit-row-b")!;
        Require(Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) == manageCard,
            "edit-graphic-row-focuses-the-card-not-a-reorder-or-remove-button: focus is " + Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot)?.GetType().Name);
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-edit-graphic-row.png"));
        checks.Add("edit-graphic-row-opens-manage-with-row-selected");
        checks.Add("edit-graphic-row-focuses-the-card-not-a-reorder-or-remove-button");

        // Graphics -> Manage rows have the rail's row menu (spec 6.6 "Graphic row (rail, Manage)"; final review I4).
        Require(manageCard.ContextFlyout is MenuFlyout, "manage-row-has-the-row-menu: the Manage card has no context menu");
        var manageFlyout = await ProbeMenus.OpenContextMenuAsync("manage-row-has-the-row-menu", () => manage.RowCardForProbe("edit-row-b"));
        var manageTexts = manageFlyout.Items.OfType<MenuFlyoutItemBase>().Select(i => (i as MenuFlyoutItem)?.Text ?? (i as MenuFlyoutSubItem)?.Text ?? "").Where(t => t.Length > 0).ToList();
        var expectedTexts = ContextMenuKeys.AssignAccessKeys(GraphicsRowMenuBuilder.BuildItems(studio.GraphicsPlayout.Row("edit-row-b")!,
            false, false, false, studio.GraphicsDesignForRow(studio.GraphicsPlayout.Row("edit-row-b")!)?.DesignId, scenes: studio.GraphicsTieScenes, canRehearse: studio.CanRehearseRow(studio.GraphicsPlayout.Row("edit-row-b")!))).Where(i => !i.Separator).Select(i => i.DisplayText).ToList();
        Require(manageTexts.SequenceEqual(expectedTexts) && manageTexts.Any(t => t.StartsWith("Edit text", StringComparison.Ordinal)) && manageTexts.Any(t => t.StartsWith("Remove", StringComparison.Ordinal)),
            "manage-row-has-the-row-menu: items " + string.Join(" | ", manageTexts) + " expected " + string.Join(" | ", expectedTexts));
        Require(manageFlyout.Items.All(i => i.KeyboardAccelerators.Count == 0 && (i is MenuFlyoutSeparator || i.AccessKey.Length == 1)), "manage-row-has-the-row-menu: access key or accelerator rule broken");
        manageFlyout.Hide();
        Require(await Settles(() => !manageFlyout.IsOpen), "manage-row-has-the-row-menu: the menu did not close");
        checks.Add("manage-row-has-the-row-menu");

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
        var stripFlyout = await ProbeMenus.OpenContextMenuAsync("audio-strip-menu-has-access-keys-on-every-item",
            () => Descendants(audio).OfType<Button>().FirstOrDefault(b => b.Tag as string == "synthetic-a" && b.ContextFlyout is MenuFlyout), f => f.Items.Count == 4);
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
        var sceneButton = FindSceneButton(stage, studio, studio.ActiveSceneId);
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
        // The menu row must hold a real source: an unassigned row's Edit source… / Send to Preview are disabled (final review I1).
        // Slot 1 (the synthetic Zoom guest) keeps its source in this headless run; the synthetic camera and clip are dropped by the
        // roster reconcile because no device delivers them. The menu acts on its row, not on the selected row (slot 2).
        var row2 = menuRows[1];
        Require(row2.Input.IsAssigned, "source menu: slot 1 lost its synthetic source");
        menuWorkspace.State.SelectedInput = menuRows[2].Input;
        studio.EditNavigation.Back();
        var backBefore = studio.EditNavigation.CanGoBack;
        studio.ActiveTab = StudioTab.Inputs;
        await Task.Delay(200);
        var rowFlyout = (MenuFlyout)row2.ContextFlyout;
        async Task<MenuFlyoutItem> OpenAndFind(string text) => (await ProbeMenus.ItemAsync("sources row menu", () => row2, text)).Item;

        var editItem = await OpenAndFind("Edit source");
        Require(rowFlyout.Items.All(i => i.KeyboardAccelerators.Count == 0), "menus-register-no-keyboard-accelerators: an item has a KeyboardAccelerator");
        checks.Add("menus-register-no-keyboard-accelerators");
        var canGoBackBefore = studio.EditNavigation.CanGoBack;
        Require(editItem.IsEnabled, "sources-row-menu-edit-source: disabled on an assigned row: '" + editItem.Text + "' assigned " + row2.Input.IsAssigned + " source " + row2.Input.SourceId);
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

        if (menuRows.Values.FirstOrDefault(r => !r.Input.IsAssigned && r.ActualHeight > 0) is { } emptyRow)
        {
            var emptyFlyout = await ProbeMenus.OpenContextMenuAsync("unassigned-source-row-disables-edit-and-preview", () => emptyRow);
            var sourceItems = emptyFlyout.Items.OfType<MenuFlyoutItem>().Where(i => i.Text.StartsWith("Edit source", StringComparison.Ordinal) || i.Text.StartsWith("Send to Preview", StringComparison.Ordinal)).ToList();
            Require(sourceItems.Count == 2 && sourceItems.All(i => !i.IsEnabled && i.Text.EndsWith(SourceMenuBuilder.NoSourceReason, StringComparison.Ordinal)),
                "unassigned-source-row-disables-edit-and-preview: " + string.Join(" | ", sourceItems.Select(i => i.Text + " enabled=" + i.IsEnabled)));
            emptyFlyout.Hide();
            await Eventually(() => !emptyFlyout.IsOpen);
            checks.Add("unassigned-source-row-disables-edit-and-preview");
        }

        studio.ActiveTab = StudioTab.Inputs;
        await ProbeWaits.FocusAsync(row2, FocusState.Programmatic, "escape-returns-focus-to-the-row: the source row");
        await ProbeMenus.OpenContextMenuAsync("escape-returns-focus-to-the-row", () => row2);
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
        // An empty tile has no source: its Edit source… and Send to Preview are disabled with a reason (final review I1).
        var emptyTileFlyout = tileHost.OpenTileMenuForProbe(2);
        var emptyTileItems = emptyTileFlyout.Items.OfType<MenuFlyoutItem>().Where(i => i.Text.StartsWith("Send to Preview", StringComparison.Ordinal) || i.Text.StartsWith("Edit source", StringComparison.Ordinal)).ToList();
        Require(emptyTileItems.Count == 2 && emptyTileItems.All(i => !i.IsEnabled && i.Text.EndsWith(SourceMenuBuilder.NoSourceReason, StringComparison.Ordinal)),
            "empty-multiview-tile-disables-edit-and-preview: " + string.Join(" | ", emptyTileItems.Select(i => i.Text + " enabled=" + i.IsEnabled)));
        checks.Add("empty-multiview-tile-disables-edit-and-preview");
        var tileFlyout = tileHost.OpenTileMenuForProbe(0);
        Require(tileFlyout.Items.OfType<MenuFlyoutItem>().Any(i => i.Text.StartsWith("Send to Preview", StringComparison.Ordinal) && i.IsEnabled),
            "multiview-tile-edit-source: tile menu was not built");
        Require(tileFlyout.Items.All(i => i.KeyboardAccelerators.Count == 0), "multiview-tile-menu: an item has a KeyboardAccelerator");
        var tileProgram = studio.ActiveSceneId;
        var tileButton = Descendants(tileHost).OfType<Button>().First(b => b.Tag is MultiviewTile t && t.Slot == 0);
        await ProbeMenus.OpenContextMenuAsync("multiview-tile-menu", () => tileButton, flyoutOf: _ => tileFlyout);
        await Task.Delay(300);
        await Screenshot(window, Path.Combine(directory, "p6-tile-menu.png"));
        var tileEdit = tileFlyout.Items.OfType<MenuFlyoutItem>().First(i => i.Text.StartsWith("Edit source", StringComparison.Ordinal));
        new Microsoft.UI.Xaml.Automation.Peers.MenuFlyoutItemAutomationPeer(tileEdit).Invoke();
        var tileWorkspace = Descendants(stage).OfType<SourcesWorkspaceControl>().FirstOrDefault();
        await Eventually(() => studio.ActiveTab == StudioTab.Inputs
            && Descendants(stage).OfType<SourcesWorkspaceControl>().FirstOrDefault() is { } w && w.IsLoaded && w.State.InspectorOpen
            && w.State.SelectedInput?.SlotNumber == 1);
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
        await ProbeMenus.OpenContextMenuAsync("program-monitor-menu", () => monitorButton, flyoutOf: _ => pgmFlyout);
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
        // ---- Keyboard and Program sweep over every menu (P6 task 15) ----
        Require(await studio.GraphicsLibrary.SaveShotLayoutsAsync([new ShotLayout
            { Id = "sweep-ten", Name = "Sweep ten", RowIds = ["edit-row-a"], Hotkey = ShotLayout.HotkeyPrefix + "10" }]), "Could not seed the sweep layout");
        studio.ActiveTab = StudioTab.Studio;
        await Task.Delay(500);
        var sweepHost = Descendants(stage).OfType<ShowMultiviewHost>().First();
        sweepHost.TileRects =
        [
            new() { SourceId = "capture:synthetic-camera", Slot = 1, Role = "source", Label = "Camera", X = 0, Y = 0, W = .4, H = 1 },
            new() { SourceId = "", Slot = 0, Role = "pgm", Label = "Program", X = .4, Y = 0, W = .3, H = 1 },
            new() { SourceId = "", Slot = 1, Role = "pvw", Label = "Preview", X = .7, Y = 0, W = .3, H = 1 },
        ];
        await Task.Delay(400);
        FrameworkElement? SceneOwner() => FindSceneButton(stage, studio, studio.ActiveSceneId);
        FrameworkElement? TileOwner() => Descendants(Descendants(stage).OfType<ShowMultiviewHost>().First()).OfType<Button>().FirstOrDefault(b => b.Tag is MultiviewTile t && t.Role == "source" && b.ActualWidth > 0);
        FrameworkElement? MonitorOwner() => Descendants(Descendants(stage).OfType<ShowMultiviewHost>().First()).OfType<Button>().FirstOrDefault(b => b.Tag is MultiviewTile t && t.Role == "pgm" && b.ActualWidth > 0);
        // W4: the rail's row is its SHOW picture tile (the row menu rides on it).
        FrameworkElement? RowOwner() => Descendants(stage).OfType<GraphicsRailControl>().Select(r => r.TileForProbe("edit-row-a")).FirstOrDefault(t => t is not null && t.ActualHeight > 0);
        FrameworkElement? LayoutOwner() => Descendants(stage).OfType<Button>().FirstOrDefault(b => Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(b) == "Shot layout Sweep ten" && b.ActualWidth > 0);
        FrameworkElement? ChipOwner() => Descendants(stage).OfType<GraphicsOnAirStripControl>().SelectMany(c => Descendants(c)).OfType<FrameworkElement>().FirstOrDefault(e => e.ContextFlyout is MenuFlyout && e.ActualWidth > 0);
        FrameworkElement? SourceRowOwner() => Descendants(stage).OfType<SourcesTableRowControl>().FirstOrDefault(r => r.Input.SlotNumber == 2 && r.ActualHeight > 0);
        FrameworkElement? AudioOwner() { if (studio.AudioParticipantRows.All(r => r.Id != "synthetic-a")) studio.AudioParticipantRows.Add(new AudioParticipantRow { Id = "synthetic-a", Name = "Alice test source" }); return AudioStripButton(); }
        FrameworkElement? AudioStripButton() => Descendants(stage).OfType<AudioPage>().SelectMany(a => Descendants(a)).OfType<Button>().FirstOrDefault(b => b.Tag as string == "synthetic-a" && b.ContextFlyout is MenuFlyout && b.ActualWidth > 0);
        await Eventually(() => SceneOwner() is not null && TileOwner() is not null && MonitorOwner() is not null && RowOwner() is not null && LayoutOwner() is not null && ChipOwner() is not null);

        static IEnumerable<MenuFlyoutItemBase> AllItems(IEnumerable<MenuFlyoutItemBase> items) =>
            items.SelectMany(i => new[] { i }.Concat(i is MenuFlyoutSubItem s ? AllItems(s.Items) : []));
        static bool Inside(DependencyObject? focused, DependencyObject owner) => focused is not null && (focused == owner || Ancestors(focused).Contains(owner));

        var sweepLast = "(start)";
        // #1646: the owner is looked up again on every attempt (lists recycle it) and the menu re-shown until it opens (ProbeMenus).
        async Task<MenuFlyout> OpenOwnerMenu(string name, Func<FrameworkElement?> find)
        {
            var first = find();
            Require(first?.ContextFlyout is MenuFlyout, name + ": owner has no MenuFlyout ContextFlyout");
            first!.Focus(FocusState.Keyboard); await Task.Delay(120);
            // #1704: the menu counts only if its owner, looked up again once it is open, still owns it (a recycled owner built another row's menu).
            for (var attempt = 1; ; attempt++)
            {
                var menu = await ProbeMenus.OpenContextMenuAsync(name + " (after '" + sweepLast + "', tab " + studio.ActiveTab + ")", find,
                    beforeShow: owner => owner.Focus(FocusState.Keyboard));
                if (ReferenceEquals(find()?.ContextFlyout, menu)) return menu;
                menu.Hide();
                Require(attempt < 3, $"{name}: its owner was recycled while the menu opened, {attempt} times; rail [{ProbeRail.Describe(stage)}]");
                await Task.Delay(150);
            }
        }
        async Task CloseMenu(MenuFlyout flyout)
        {
            flyout.Hide();
            Require(await Settles(() => !flyout.IsOpen), "menu did not close");
        }

        // 1. Every menu opens from its focused owner, every item has an access key and no accelerator, and closing returns focus to the owner.
        async Task OwnerChecks(params (string Name, Func<FrameworkElement?> Find)[] owners)
        {
            foreach (var (name, find) in owners)
            {
                var owner = find();
                Require(owner is not null, name + ": owner not found");
                // A Focus request on an owner mid-layout can be refused once; FocusAsync asks again (bounded) and names the owner.
                await ProbeWaits.FocusAsync(owner!, FocusState.Keyboard, name + " (the Menu key needs it to take keyboard focus)");
                var flyout = await OpenOwnerMenu(name, find);
                owner = find() ?? owner;
                var items = AllItems(flyout.Items).Where(i => i is not MenuFlyoutSeparator).ToList();
                Require(items.Count > 0, name + ": opened empty");
                Require(items.All(i => i.AccessKey.Length == 1 && i.KeyboardAccelerators.Count == 0),
                    name + ": item without an access key or with an accelerator: " + string.Join(" | ", items.Where(i => i.AccessKey.Length != 1 || i.KeyboardAccelerators.Count != 0).Select(i => (i as MenuFlyoutItem)?.Text ?? (i as MenuFlyoutSubItem)?.Text)));
                foreach (var level in new[] { flyout.Items }.Concat(items.OfType<MenuFlyoutSubItem>().Select(sub => sub.Items)))
                {
                    var keys = level.Where(i => i is not MenuFlyoutSeparator).Select(i => i.AccessKey.ToUpperInvariant()).ToList();
                    Require(keys.Distinct().Count() == keys.Count, name + ": repeated access key on one level " + string.Join(",", keys));
                }
                await CloseMenu(flyout);
                var back = await Settles(() => Inside(Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) as DependencyObject, owner));
                Require(back, name + ": focus did not return to the owner; focus is " + Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot)?.GetType().Name);
            }
        }

        // 3. Invoking every enabled item that does not say it changes Program and does not open a dialog or jump leaves Program unchanged.
        string ProgramState() => studio.ActiveSceneId + "|" + System.Text.Json.JsonSerializer.Serialize(studio.ProgramSceneRoutes) + "|"
            + string.Join(",", studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId + ":" + i.Revision)) + "|" + studio.ActiveTab;
        bool SkippedByLabel(string text) => text.EndsWith("…", StringComparison.Ordinal) || text.StartsWith("Rename", StringComparison.Ordinal)
            || text.Contains(ContextMenuSafety.ProgramAudioSuffix, StringComparison.Ordinal) || ContextMenuSafety.ProgramLabels.Any(l => text.StartsWith(l, StringComparison.Ordinal));
        var invoked = 0; var skipped = 0;
        async Task ProgramSweep(string name, Func<FrameworkElement?> find, StudioTab tab = StudioTab.Studio)
        {
            Require(await Settles(() => find() is not null), name + ": owner not found (sweep, tab " + studio.ActiveTab + ")");
            var menu = await OpenOwnerMenu(name, find);
            List<int[]> Paths(IList<MenuFlyoutItemBase> level, int[] prefix)
            {
                var result = new List<int[]>();
                for (var i = 0; i < level.Count; i++)
                {
                    if (level[i] is MenuFlyoutSubItem sub) result.AddRange(Paths(sub.Items, [.. prefix, i]));
                    else if (level[i] is MenuFlyoutItem) result.Add([.. prefix, i]);
                }
                return result;
            }
            var paths = Paths(menu.Items, []);
            await CloseMenu(menu);
            foreach (var path in paths)
            {
                Require(find() is not null, name + ": owner vanished mid-sweep");
                menu = await OpenOwnerMenu(name, find);
                IList<MenuFlyoutItemBase> level = menu.Items; MenuFlyoutItemBase? target = null;
                foreach (var step in path) { target = level[step]; if (target is MenuFlyoutSubItem sub) level = sub.Items; }
                var leaf = (MenuFlyoutItem)target!;
                if (!leaf.IsEnabled || SkippedByLabel(leaf.Text)) { skipped++; await CloseMenu(menu); continue; }
                var before = ProgramState(); sweepLast = leaf.Text;
                var peer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(leaf);
                if (peer.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Toggle) is Microsoft.UI.Xaml.Automation.Provider.IToggleProvider toggle) toggle.Toggle();
                else ((Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider)peer.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke)).Invoke();
                invoked++;
                await Task.Delay(250);
                if (menu.IsOpen) await CloseMenu(menu);
                Require(ProgramState() == before, "no-unlabelled-menu-action-changes-program: '" + leaf.Text + "' on " + name + " changed Program or the tab\nbefore " + before + "\nafter  " + ProgramState());
                studio.ActiveTab = tab;
                await Eventually(() => find() is not null);
                await Task.Delay(150);
            }
        }

        // Shift+F10 is shot layout 10, never a menu (final review I2): the window-level handler's own decision with a scene button focused,
        // then the XAML-declared ContextFlyouts themselves. Real key presses are not injected (owner PC rule); the probe runs the root
        // PreviewKeyDown body (ProcessShiftF10) and then asks each owner's ContextFlyout to open exactly as a keyboard ContextRequested
        // would (ShowAt on the focused owner). During the press nothing may open; after the press the same menu must open (non-vacuous).
        var sweepScene = SceneOwner();
        await ProbeWaits.FocusAsync(sweepScene!, FocusState.Keyboard, "shift-f10: the scene button");
        var routed = stage.ProcessShiftF10(invoke: false);
        Require(routed is { ActionId: "graphics.layout.cue" } && routed.Args.Count == 1 && routed.Args[0] as string == "sweep-ten" && ContextMenuKeys.ShiftF10Pressed,
            "shift-f10-always-cues-layout-10: route " + routed?.ActionId + " armed " + ContextMenuKeys.ShiftF10Pressed);
        Require(Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(stage.XamlRoot) is DependencyObject sceneFocus && Inside(sceneFocus, sweepScene), "shift-f10: focus left the scene button");
        var (plain, _) = stage.RouteGraphicsHotkeyForProbe(Windows.System.VirtualKey.F10, Windows.System.VirtualKeyModifiers.None);
        Require(plain is null || plain.ActionId != "graphics.layout.cue", "shift-f10: plain F10 cued a layout");
        Require(!ContextMenuKeys.IsShiftF10(Windows.System.VirtualKey.F10, true, true, false, false) && ContextMenuKeys.IsShiftF10(Windows.System.VirtualKey.F10, true, false, false, false),
            "shift-f10: the key rule is wrong");
        ContextMenuKeys.DisarmShiftF10Suppression();
        checks.Add("shift-f10-always-cues-layout-10");

        async Task ShiftF10OpensNoMenu(string name, FrameworkElement? owner)
        {
            Require(owner?.ContextFlyout is MenuFlyout, "shift-f10-opens-no-menu: " + name + " has no MenuFlyout ContextFlyout");
            var flyout = (MenuFlyout)owner!.ContextFlyout;
            // Keyboard focus sits on the owner, or on the ListViewItem container that holds a list template's owner.
            var focusTarget = owner is Microsoft.UI.Xaml.Controls.Control ? owner : Ancestors(owner).OfType<ListViewItem>().FirstOrDefault() as UIElement ?? owner;
            await ProbeWaits.FocusAsync(focusTarget, FocusState.Keyboard, "shift-f10-opens-no-menu: " + name);
            // Control first: outside a Shift+F10 press the same request opens the menu with items, so the check below is not vacuous.
            ContextMenuKeys.DisarmShiftF10Suppression();
            await ProbeMenus.OpenContextMenuAsync("shift-f10-opens-no-menu: " + name + " outside Shift+F10 (context " + owner.DataContext?.GetType().Name + ")",
                () => owner, flyoutOf: _ => flyout);
            await CloseMenu(flyout);
            await ProbeWaits.FocusAsync(focusTarget, FocusState.Keyboard, "shift-f10-opens-no-menu: " + name + " (again)");
            await Task.Delay(150);
            // During the press: the window handler has run, then the request arrives anyway. Nothing may open.
            // A single ShowAt can be dropped (the control menu is still closing): Opening never runs, and the control open's items
            // stay behind, which read as "opened" ("open False, items 4" on CI). Only that dropped trigger is re-sent, each time
            // inside a fresh press, until Opening has run once; then the suppression must have emptied and closed the menu.
            var openings = 0;
            void CountOpening(object? sender, object e) => openings++;
            flyout.Opening += CountOpening;
            var shows = 0;
            try
            {
                var watch = Stopwatch.StartNew();
                while (openings == 0 && watch.Elapsed < TimeSpan.FromSeconds(5))
                {
                    stage.ProcessShiftF10(invoke: false);
                    flyout.ShowAt(owner); shows++;
                    for (var waited = 0; openings == 0 && waited < 300; waited += 20) await Task.Delay(20);
                }
            }
            finally { flyout.Opening -= CountOpening; }
            Require(openings > 0, "shift-f10-opens-no-menu: " + name + " menu never raised Opening during Shift+F10 after " + shows + " ShowAt calls (open " + flyout.IsOpen + ", items " + flyout.Items.Count + ")");
            await Task.Delay(300);
            Require(!flyout.IsOpen && flyout.Items.Count == 0, "shift-f10-opens-no-menu: " + name + " menu opened during Shift+F10 (open " + flyout.IsOpen + ", items " + flyout.Items.Count + ", ShowAt calls " + shows + ")");
            // After the press the menu still opens normally (the suppression leaves nothing behind).
            await Task.Delay(ContextMenuKeys.ShiftF10SuppressMs + 100);
            await ProbeMenus.OpenContextMenuAsync("shift-f10-opens-no-menu: " + name + " reopening after the Shift+F10 press", () => owner, flyoutOf: _ => flyout);
            await CloseMenu(flyout);
        }

        await OwnerChecks(("scene button", SceneOwner), ("multiview tile", TileOwner), ("monitor cell", MonitorOwner), ("graphics row", RowOwner), ("shot layout card", LayoutOwner), ("on-air chip", ChipOwner));
        await ProgramSweep("scene button", SceneOwner);
        await ProgramSweep("multiview tile", TileOwner);
        await ProgramSweep("monitor cell", MonitorOwner);
        await ProgramSweep("graphics row", RowOwner);
        await ProgramSweep("shot layout card", LayoutOwner);
        await ProgramSweep("on-air chip", ChipOwner);

        studio.ActiveTab = StudioTab.Inputs;
        await Eventually(() => SourceRowOwner() is not null);
        await OwnerChecks(("source row", SourceRowOwner));
        await ProgramSweep("source row", SourceRowOwner, StudioTab.Inputs);

        studio.ActiveTab = StudioTab.Audio;
        await Eventually(() => AudioOwner() is not null);
        await OwnerChecks(("audio strip", AudioOwner));
        await ProgramSweep("audio strip", AudioOwner, StudioTab.Audio);
        await ShiftF10OpensNoMenu("audio channel button", AudioOwner());

        studio.ActiveTab = StudioTab.Sources;
        FrameworkElement? ScenesListOwner() => Descendants(stage).OfType<SourcesPage>().SelectMany(p => Descendants(p)).OfType<Grid>()
            .FirstOrDefault(g => g.ContextFlyout is MenuFlyout && g.ActualWidth > 0 && Ancestors(g).OfType<ListViewItem>().Any());
        await Eventually(() => ScenesListOwner() is not null);
        await ShiftF10OpensNoMenu("scenes list row", ScenesListOwner());

        studio.ActiveTab = StudioTab.Studio;
        await Eventually(() => SceneOwner() is not null);
        await Task.Delay(200);
        await ShiftF10OpensNoMenu("scene rail button", SceneOwner());
        checks.Add("shift-f10-opens-no-xaml-declared-menu (scene rail button, scenes list row, audio channel button)");
        checks.Add("every-menu-opens-from-its-focused-owner");
        Require(invoked > 10, "no-unlabelled-menu-action-changes-program: swept too few items (" + invoked + ", skipped " + skipped + ")");
        checks.Add("no-unlabelled-menu-action-changes-program (" + invoked + " items invoked, " + skipped + " skipped as Program-labelled, dialog or jump)");
        studio.ActiveTab = StudioTab.Studio;
        Require(await studio.GraphicsLibrary.SaveShotLayoutsAsync([]), "Could not clear the sweep layout");

        SetOnAir(false);
        Descendants(stage).OfType<ShowMultiviewHost>().First().TileRects = originalRects;
        window.Content = new Grid();
    }

    // #1704: the rail virtualizes; a plain tree search can return a recycled button still holding the scene's id (ProbeRail).
    private static Button? FindSceneButton(FrameworkElement root, StudioViewModel studio, string sceneId) =>
        ProbeRail.SceneButton(root, [.. studio.SceneItems.Select(item => item.Id)], sceneId) is { Command: not null, IsLoaded: true, Content: Grid } button ? button : null;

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
    // #1661: bounded, and a stall names the probe line, the condition and what it saw (ProbeWaits).
    private static Task Eventually(Func<bool> condition, Func<string>? describe = null, [System.Runtime.CompilerServices.CallerArgumentExpression(nameof(condition))] string conditionText = "", [System.Runtime.CompilerServices.CallerFilePath] string file = "", [System.Runtime.CompilerServices.CallerLineNumber] int line = 0) =>
        ProbeWaits.UntilAsync(condition, seen: describe, condition: "edit navigation: " + conditionText, file: file, line: line);
    /// <summary>A bool wait for a caller that reports its own failure (8 s: a focus return or a close under CI load).</summary>
    private static Task<bool> Settles(Func<bool> condition) => ProbeWaits.SettlesAsync(condition);
    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    { for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++) { var child = VisualTreeHelper.GetChild(root, i); yield return child; foreach (var item in Descendants(child)) yield return item; } }
}
