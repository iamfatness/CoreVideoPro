using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Graphics operate P2 Task 8: the Tile names row stub's Manage controls (Add, template picker) and the dismissible notice that
/// lists the shot layouts the one-time migration changed. Show on the row is the group Show (P4); with nobody named it is refused
/// with <see cref="GraphicsPlayoutService.NobodyNamedReason"/>, inline on the row.</summary>
public sealed partial class GraphicsPlayoutControl
{
    private readonly Border _migrationNotice = new() { Tag = "tile-names-migration-notice", Visibility = Visibility.Collapsed, Background = StudioBrushes.Field,
        BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(6), Padding = new Thickness(10, 6, 6, 6) };
    private readonly TextBlock _migrationText = new() { FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center };
    private Button? _migrationDismiss;

    private FrameworkElement MigrationNoticeBar()
    {
        if (_migrationNotice.Child is null)
        {
            var grid = new Grid { ColumnSpacing = 8 };
            grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            _migrationDismiss = StudioBrushes.GhostButton("Dismiss");
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_migrationDismiss, "Dismiss Tile names notice");
            ToolTipService.SetToolTip(_migrationDismiss, "Hide this notice. The change stays in launch.log.");
            _migrationDismiss.Click += (_, _) => { if (_attached is { } studio) studio.TileNamesMigrationNotice = ""; };
            grid.Children.Add(_migrationText); Grid.SetColumn(_migrationDismiss, 1); grid.Children.Add(_migrationDismiss);
            _migrationNotice.Child = grid;
        }
        return _migrationNotice;
    }

    /// <summary>Writes the session notice in place (Manage only).</summary>
    private void SyncMigrationNotice(StudioViewModel studio)
    {
        var text = studio.TileNamesMigrationNotice;
        if (_migrationText.Text != text) _migrationText.Text = text;
        var wanted = IsManage && text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (_migrationNotice.Visibility != wanted) _migrationNotice.Visibility = wanted;
    }

    private async Task AddTileNamesRowAsync()
    {
        if (_attached is not { } studio) return;
        var rows = studio.GraphicsPlayout.Playlist.ToList();
        if (rows.Any(r => r.Kind == GraphicsPlaylistRow.TileNames)) { _status.Text = "There is already a Tile names row."; return; }
        var id = Enumerable.Range(1, 99).Select(n => n == 1 ? "tile-names" : "tile-names-" + n).First(candidate => rows.All(r => r.Id != candidate));
        rows.Add(new GraphicsPlaylistRow { Id = id, Kind = GraphicsPlaylistRow.TileNames, Name = "Tile names" });
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(rows)) { _status.Text = studio.GraphicsLibrary.Status; Refresh(); return; }
        _selectedKey = id; _listSignature = ""; Refresh();
    }

    /// <summary>The Tile names inspector: a template picker limited to lower-third templates (P4 draws the plates with it), and what the row does today.</summary>
    private void AddTileNamesFields(GraphicsPlaylistRow row, string id)
    {
        var templates = (_attached?.GraphicsWorkspace.State?.Templates ?? []).Where(t => t.Family == "lower-third")
            .OrderBy(t => t.Name, StringComparer.OrdinalIgnoreCase).ToArray();
        var picker = new ComboBox { Header = "Plate template", HorizontalAlignment = HorizontalAlignment.Stretch, Tag = "tile-names-template",
            ItemsSource = new[] { "No template yet" }.Concat(templates.Select(t => t.Name)).ToArray() };
        var index = row.TemplateId.Length == 0 ? 0 : Array.FindIndex(templates, t => t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion) + 1;
        picker.SelectedIndex = index > 0 || row.TemplateId.Length == 0 ? index : -1; // a pin the catalog no longer lists stays unselected
        ToolTipService.SetToolTip(picker, "The lower-third look the name plates will use. Saved now; nothing is shown yet.");
        picker.SelectionChanged += (_, _) =>
        {
            if (_loading || picker.SelectedIndex < 0) return;
            var chosen = picker.SelectedIndex == 0 ? null : templates[picker.SelectedIndex - 1];
            if ((chosen?.TemplateId ?? "") == row.TemplateId && (chosen?.TemplateVersion ?? 0) == row.TemplateVersion) return;
            _ = SaveRowAsync(id, r => r with { TemplateId = chosen?.TemplateId ?? "", TemplateVersion = chosen?.TemplateVersion ?? 0 });
        };
        _inspector.Children.Add(picker);
        _inspector.Children.Add(new TextBlock { Text = "Tile names put one name plate on each tile. They arrive with smart tile names; until then Show on this row does nothing.",
            FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
    }
}
