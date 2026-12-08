using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Web page and Caption rows (P1 Task 11): their add controls (Manage) and inspector fields. The rows are
/// ordinary playlist rows; Show / Hide / Update run through <see cref="GraphicsPlayoutService"/> like every other row.</summary>
public sealed partial class GraphicsPlayoutControl
{
    private const int CaptionTextLimit = 1000, CaptionSpeakerLimit = 128;

    private async Task AddCaptionRowAsync()
    {
        if (_attached is not { } studio) return;
        var rows = studio.GraphicsPlayout.Playlist.ToList();
        if (rows.Any(r => r.Kind == GraphicsPlaylistRow.Caption)) { _status.Text = "There is already a Caption row. Select it to edit the text."; return; }
        var id = Enumerable.Range(1, 99).Select(n => n == 1 ? "caption" : "caption-" + n).First(candidate => rows.All(r => r.Id != candidate));
        rows.Add(new GraphicsPlaylistRow { Id = id, Kind = GraphicsPlaylistRow.Caption, Name = "Caption" });
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows)) { _status.Text = studio.GraphicsLibrary.Status; Refresh(); return; }
        _selectedKey = id; _listSignature = ""; Refresh();
    }

    /// <summary>The Web page add flyout: an existing browser source that has no row yet, or a new URL (the same
    /// Add-overlay-from-URL path the retired expander had; it also creates the row).</summary>
    private FrameworkElement BuildWebPageFlyout()
    {
        var panel = new StackPanel { Spacing = 8, Width = 340 };
        panel.Children.Add(new TextBlock { Text = "Add a web page", FontSize = 13, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text });
        if (_attached is not { } studio) return panel;
        var used = studio.GraphicsPlayout.Playlist.Where(r => r.Kind == GraphicsPlaylistRow.WebPage).Select(r => r.BrowserSourceId).ToHashSet(StringComparer.Ordinal);
        var free = studio.BrowserCaptureDevices.Where(d => !used.Contains(d.Id)).ToArray();
        if (free.Length > 0)
        {
            var pick = new ComboBox { Header = "Existing browser source", HorizontalAlignment = HorizontalAlignment.Stretch, ItemsSource = free.Select(d => d.Name).ToArray(), SelectedIndex = 0 };
            var add = StudioBrushes.ChipButton("Add row");
            add.Click += async (_, _) => {
                if (pick.SelectedIndex < 0) return;
                var device = free[pick.SelectedIndex];
                if (await studio.GraphicsPlayout.EnsureWebRowAsync(device.Id, device.Name) is { } row) { _selectedKey = row.Id; _listSignature = ""; Refresh(); }
                else _status.Text = studio.GraphicsLibrary.Status;
                _addWeb.Flyout?.Hide();
            };
            panel.Children.Add(pick); panel.Children.Add(add);
        }
        var url = new TextBox { Header = "Or a graphics URL", PlaceholderText = "https://…", Text = studio.NewBrowserSourceUrl ?? "", FontSize = 11 };
        var preset = new ComboBox { Header = "Size", HorizontalAlignment = HorizontalAlignment.Stretch, ItemsSource = studio.BrowserSourcePresetOptions, SelectedIndex = studio.NewBrowserSourcePresetIndex };
        var addUrl = StudioBrushes.ChipButton("Add from URL");
        addUrl.Click += async (_, _) => {
            studio.NewBrowserSourceUrl = url.Text; studio.NewBrowserSourcePresetIndex = Math.Max(0, preset.SelectedIndex);
            try { await studio.AddBrowserOverlayFromUrlCommand.ExecuteAsync(null); }
            catch (Exception ex) when (ex is not OutOfMemoryException) { _status.Text = ex.Message; }
            _listSignature = ""; Refresh();
            _addWeb.Flyout?.Hide();
        };
        panel.Children.Add(url); panel.Children.Add(preset); panel.Children.Add(addUrl);
        panel.Children.Add(new TextBlock { Text = "The page keys over Program as the downstream key. Show it from the rail or its F-key; one web page at a time.", FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
        return panel;
    }

    /// <summary>The inspector fields of a Web page or Caption row (after the shared Name field).</summary>
    private void AddNonInstanceFields(GraphicsPlaylistRow row, string id)
    {
        if (row.Kind == GraphicsPlaylistRow.WebPage)
        {
            var device = _attached?.BrowserCaptureDevices.FirstOrDefault(d => d.Id == row.BrowserSourceId);
            _inspector.Children.Add(new TextBlock { Text = device is null ? "Browser source: no longer available. Remove this row or add the page again." : "Browser source: " + device.Name,
                FontSize = 11, Foreground = device is null ? StudioBrushes.Pending : StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
            var reload = StudioBrushes.GhostButton("Reload page"); reload.HorizontalAlignment = HorizontalAlignment.Stretch; reload.IsEnabled = device is not null;
            reload.Click += (_, _) => { if (row.BrowserSourceId is { } source) _attached?.ReloadBrowserOverlayCommand.Execute(source); };
            _inspector.Children.Add(reload);
            _inspector.Children.Add(new TextBlock { Text = "A web page keys over Program as the downstream key and has no Preview stage.", FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
            return;
        }
        foreach (var (key, header, limit) in new[] { (GraphicsPlaylistRow.CaptionTextField, "Caption text", CaptionTextLimit), (GraphicsPlaylistRow.CaptionSpeakerField, "Speaker", CaptionSpeakerLimit) })
        {
            var box = new TextBox { Header = header, Text = FieldText(row, key), MaxLength = limit, AcceptsReturn = false };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, "Caption " + key);
            ToolTipService.SetToolTip(box, "While the caption is on air, an edit waits for Update.");
            // Same commit rule as every row variable: Enter or LostFocus, and Show / Update wait for a pending commit.
            Task Save() => _attached?.GraphicsPlayout.Row(id) is { } current && box.Text != FieldText(current, key) ? SaveRowAsync(id, r => WithField(r, key, box.Text)) : Task.CompletedTask;
            void Commit() { if (!_loading) _ = _rowText.Commit(Save); }
            box.TextChanged += (_, _) => { if (!_loading && box.FocusState != FocusState.Unfocused) _rowText.Track(id + "|" + key, Save); };
            box.LostFocus += (_, _) => Commit(); box.KeyDown += (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter) Commit(); };
            _fieldBoxes.Add((id, key, box)); _dirtyTargets.Add((id, key, box));
            _inspector.Children.Add(box);
        }
        _inspector.Children.Add(new TextBlock { Text = "Caption sends the text to the caption track. While it is on air an edit waits for Update; graphics.caption.set updates it at once.",
            FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
        var cues = _attached?.Overlays.CaptionTranscript ?? [];
        _inspector.Children.Add(new TextBlock { Text = cues.Count == 0 ? _attached?.CaptionTranscriptEmptyGuidance ?? "" : "Recent cues: " + string.Join("  |  ", cues.TakeLast(3).Select(c => c.SpeakerName + ": " + c.Text)),
            FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
    }
}
