using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Graphics operate P2 Task 8 and P4 Task 9: the Tile names row's Manage controls (Add, the tile name style picker) and the
/// dismissible notice that lists the shot layouts the one-time migration changed. Show on the row is the group Show; with nobody named it is
/// refused with <see cref="GraphicsPlayoutService.NobodyNamedReason"/>, inline on the row. The people list is in
/// <c>GraphicsPlayoutControl.TilePeople.cs</c>.</summary>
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

    /// <summary>Design tile names… from Manage or the row menu: the Designer on the full plate; a refusal stays on this status line.</summary>
    private async Task OpenTileNamesDesignAsync()
    {
        if (_attached is not { } studio) return;
        var result = await studio.OpenTileNamesDesignAsync();
        if (!result.Ok) _status.Text = result.Message;
    }

    /// <summary>The Tile names inspector: a "Tile name style" picker that lists only the full tile name templates (<c>tileName: "full"</c>), grouped
    /// by pack with the pack's name as a heading, and "Choose a tile name style" until the row has one. The compact plate is the same pack's,
    /// so it is never listed. What the row does is said in one line.</summary>
    private void AddTileNamesFields(GraphicsPlaylistRow row, string id)
    {
        var catalog = _attached?.GraphicsWorkspace.State?.TemplateSummary ?? [];
        var templates = catalog.Where(t => t.TileName == "full")
            .OrderBy(t => t.Pack?.Name ?? "", StringComparer.OrdinalIgnoreCase).ThenBy(t => t.Name, StringComparer.OrdinalIgnoreCase).ToArray();
        var look = GraphicsTileNames.Templates(row, catalog, _attached?.GraphicsLibrary.Document.Playlist ?? []);
        var chosen = look.Chosen;
        // Pack headings are disabled items between the groups, so the list reads by pack and a heading can never be picked.
        var entries = new List<NativeGraphicsTemplate?>(); var items = new List<ComboBoxItem>();
        string? pack = null;
        foreach (var template in templates)
        {
            var packName = template.Pack?.Name is { Length: > 0 } name ? name : "Other";
            if (packName != pack)
            {
                pack = packName; entries.Add(null);
                items.Add(new ComboBoxItem { Content = packName, IsEnabled = false, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Tag = "tile-names-pack" });
            }
            entries.Add(template); items.Add(new ComboBoxItem { Content = template.Name, Tag = template.TemplateId });
        }
        var picker = new ComboBox { Header = "Tile name style", HorizontalAlignment = HorizontalAlignment.Stretch, Tag = "tile-names-template", PlaceholderText = GraphicsOperateWords.ChooseTileNameStyle,
            ItemsSource = items };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(picker, "Tile name style");
        var index = chosen ? entries.FindIndex(t => t is not null && t.TemplateId == row.TemplateId && t.TemplateVersion == row.TemplateVersion) : -1;
        if (chosen && index < 0) index = entries.FindIndex(t => t is not null && t.TemplateId == row.TemplateId); // a version the catalog replaced
        picker.SelectedIndex = index; // -1 shows the "Choose a tile name style" prompt
        ToolTipService.SetToolTip(picker, "The look of the name plates. Each pack has a full plate and a compact one for small tiles; the compact one follows this choice.");
        // Designed plates (W3): the row's look is the linked design pair, not a pack look, so the picker says so; picking a pack look is
        // Start from a look (GraphicsTileNamesLook.FromLook), which replaces the designed pair and clears the compact pin.
        var designed = GraphicsTileNamesLook.HasDesignedPlates(row);
        if (designed) picker.PlaceholderText = "Your designed plates";
        // Task 8.1: a row with no look of its own says which look its plates follow (the show's, its saved colours, or the fallback).
        else if (!chosen && look.Look != GraphicsTileNames.LookRow)
            picker.PlaceholderText = GraphicsTileNames.LookText(look.Look, catalog.FirstOrDefault(t => t.Pack?.Id == look.Pack)?.Pack?.Name is { Length: > 0 } packName ? packName : look.Pack);
        picker.SelectionChanged += (_, _) =>
        {
            if (_loading || picker.SelectedIndex < 0 || picker.SelectedIndex >= entries.Count || entries[picker.SelectedIndex] is not { } picked) return;
            if (picked.TemplateId == row.TemplateId && picked.TemplateVersion == row.TemplateVersion) return;
            _ = SaveRowAsync(id, r => GraphicsTileNamesLook.FromLook(r, picked));
        };
        _inspector.Children.Add(picker);
        if (designed) _inspector.Children.Add(new TextBlock { Text = GraphicsTileNamesLook.StartFromLookNote, Tag = "tile-names-start-from-look-note", FontSize = 11, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap });
        // Design tile names… (W3): the full and compact plates in the Designer, created from this look the first time.
        var design = StudioBrushes.GhostButton(GraphicsTileNamesLook.DesignTileNames);
        design.HorizontalAlignment = HorizontalAlignment.Stretch;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(design, "TileNamesDesignButton");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(design, "Design tile names");
        ToolTipService.SetToolTip(design, "Design the name plate yourself in the Designer: a full plate for big tiles and a compact one for small tiles. Program is unchanged until you Show.");
        design.Click += async (_, _) => await OpenTileNamesDesignAsync();
        _inspector.Children.Add(design);
        _inspector.Children.Add(new TextBlock { Text = chosen
                ? "One name plate per person on Program, solo or multi-up. Names come from Sources first, then Zoom. A plate on air takes a renamed person with Update."
                : "Pick a style. Until you do, plates use the Minimal line style (or this pack's). One name plate per person on Program, solo or multi-up.",
            FontSize = 10, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
    }
}
