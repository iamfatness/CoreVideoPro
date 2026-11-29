using System.Diagnostics;
using CoreVideoPro.Control;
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
        window.Content = new Grid();
    }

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
