using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Manage's flag for shot layouts that name graphics the playlist no longer has (owner bug 2026-11-30), with Recreate Tile names
/// when the missing graphic is the Tile names row. Recreate is the operator's explicit action: it adds a Tile names row under the id the
/// layout names and shows nothing; Program is unchanged.</summary>
public sealed partial class GraphicsPlayoutControl
{
    private readonly Border _layoutReferences = new() { Tag = "layout-references-notice", Visibility = Visibility.Collapsed, Background = StudioBrushes.Field,
        BorderBrush = StudioBrushes.Pending, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(6), Padding = new Thickness(10, 6, 6, 6) };
    private readonly TextBlock _layoutReferencesText = new() { FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center };
    private Button? _recreateTileNames;

    private FrameworkElement LayoutReferencesBar()
    {
        if (_layoutReferences.Child is null)
        {
            var grid = new Grid { ColumnSpacing = 8 };
            grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            _recreateTileNames = StudioBrushes.GhostButton("Recreate Tile names");
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_recreateTileNames, "Recreate Tile names");
            ToolTipService.SetToolTip(_recreateTileNames, "Add a Tile names row for the shot layout that names it. Nothing is shown; Program is unchanged.");
            _recreateTileNames.Click += async (_, _) => await RecreateTileNamesAsync();
            grid.Children.Add(_layoutReferencesText); Grid.SetColumn(_recreateTileNames, 1); grid.Children.Add(_recreateTileNames);
            _layoutReferences.Child = grid;
        }
        return _layoutReferences;
    }

    /// <summary>Writes the flag in place (Manage only).</summary>
    private void SyncLayoutReferences(StudioViewModel studio)
    {
        var document = studio.GraphicsLibrary.Document;
        var text = IsManage ? GraphicsLayoutReferences.ManageNotice(document.Playlist, document.ShotLayouts) : "";
        if (_layoutReferencesText.Text != text) _layoutReferencesText.Text = text;
        var wanted = text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (_layoutReferences.Visibility != wanted) _layoutReferences.Visibility = wanted;
        if (_recreateTileNames is { } recreate)
        {
            var offered = text.Length > 0 && GraphicsLayoutReferences.RecreateCandidate(document.Playlist, document.ShotLayouts) is not null ? Visibility.Visible : Visibility.Collapsed;
            if (recreate.Visibility != offered) recreate.Visibility = offered;
            recreate.IsEnabled = !studio.GraphicsLibrary.Busy && !studio.GraphicsLibrary.ReadOnly;
        }
    }

    private async Task RecreateTileNamesAsync()
    {
        if (_attached is not { } studio) return;
        var templateId = studio.GraphicsDefaultTileNameTemplate();
        var version = templateId.Length == 0 ? 0 : studio.GraphicsWorkspace.State?.TemplateSummary.Where(t => t.TemplateId == templateId).Select(t => t.TemplateVersion).DefaultIfEmpty(1).Max() ?? 1;
        await studio.GraphicsLibrary.RecreateTileNamesRowAsync(templateId, version);
        _status.Text = studio.GraphicsLibrary.Status;
        _listSignature = ""; Refresh();
    }
}
