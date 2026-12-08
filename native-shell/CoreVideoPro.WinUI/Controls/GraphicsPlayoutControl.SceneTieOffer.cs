using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>Graphics operate P3 Task 8 (ruling 12): Manage offers to move shot-layout graphics to scene ties. A dismissible notice appears when a
/// layout has a row that could travel with its scene; Review opens a dialog with one UNCHECKED box per layout, and nothing converts until
/// "Convert selected". Loading a show, opening the dialog and "Not now" never write. It is independent of the one-time Tile names migration
/// (its own flag, <see cref="GraphicsShowDocument.SceneTieOfferDismissed"/>) and waits until that migration has run, so the two never act on the
/// same layouts at once. Program is never touched.</summary>
public sealed partial class GraphicsPlayoutControl
{
    internal const string OfferNoticeText = "Shot layouts can travel as scene ties.";
    internal const string OfferFlagNote = "Layouts you don't tick won't be offered again. You can tie their graphics to scenes later in Manage.";
    internal const string OfferDialogTitle = "Scene ties from shot layouts";

    private readonly Border _offerNotice = new() { Tag = "scene-tie-offer-notice", Visibility = Visibility.Collapsed, Background = StudioBrushes.Field,
        BorderBrush = StudioBrushes.Border, BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(6), Padding = new Thickness(10, 6, 6, 6) };
    private readonly TextBlock _offerText = new() { FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center, Text = OfferNoticeText };
    private Button? _offerReview, _offerDismiss;
    private bool _offerHiddenThisSession, _offerDialogOpen;
    private ContentDialog? _offerDialog;
    internal ContentDialog? OfferDialogForProbe => _offerDialog;
    internal Button? OfferReviewForProbe => _offerReview;
    internal Visibility OfferNoticeVisibilityForProbe => _offerNotice.Visibility;

    private FrameworkElement SceneTieOfferBar()
    {
        if (_offerNotice.Child is null)
        {
            var grid = new Grid { ColumnSpacing = 8 };
            grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
            grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            _offerReview = StudioBrushes.AccentButton("Review…");
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_offerReview, "Review scene ties from shot layouts");
            _offerReview.Click += async (_, _) => await ReviewSceneTieOfferAsync();
            _offerDismiss = StudioBrushes.GhostButton("Dismiss");
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(_offerDismiss, "Dismiss scene ties notice");
            ToolTipService.SetToolTip(_offerDismiss, "Hide this notice until the next launch. Nothing changes.");
            _offerDismiss.Click += (_, _) => { _offerHiddenThisSession = true; if (_attached is { } studio) SyncSceneTieOffer(studio); };
            grid.Children.Add(_offerText);
            Grid.SetColumn(_offerReview, 1); grid.Children.Add(_offerReview); Grid.SetColumn(_offerDismiss, 2); grid.Children.Add(_offerDismiss);
            _offerNotice.Child = grid;
        }
        return _offerNotice;
    }

    /// <summary>The offers for the saved show. Empty until the Tile names migration has run, once the operator asked not to be asked, or when the
    /// document is read-only (a convert could not be saved).</summary>
    private static IReadOnlyList<LayoutTieOffer> CurrentOffers(StudioViewModel studio)
    {
        var document = studio.GraphicsLibrary.Document;
        if (!studio.GraphicsLibrary.Loaded || studio.GraphicsLibrary.ReadOnly || !document.TileNamesMigrated || document.SceneTieOfferDismissed) return [];
        return GraphicsSceneTieMigration.Offers(document.Playlist, document.ShotLayouts, studio.GraphicsTieSceneNames);
    }

    /// <summary>Writes the notice's visibility in place (Manage only). Reads only; never writes the show.</summary>
    private void SyncSceneTieOffer(StudioViewModel studio)
    {
        var wanted = IsManage && !_offerHiddenThisSession && CurrentOffers(studio).Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (_offerNotice.Visibility != wanted) _offerNotice.Visibility = wanted;
    }

    private async Task ReviewSceneTieOfferAsync()
    {
        if (_attached is not { } studio || _offerDialogOpen || _offerNotice.XamlRoot is null) return;
        var offers = CurrentOffers(studio);
        if (offers.Count == 0) { SyncSceneTieOffer(studio); return; }
        var names = studio.GraphicsTieSceneNames;
        var boxes = new List<CheckBox>();
        var panel = new StackPanel { Spacing = 8 };
        panel.Children.Add(new TextBlock { TextWrapping = TextWrapping.Wrap, FontSize = 12, Foreground = StudioBrushes.Muted,
            Text = "A scene tie shows a graphic every time you cut into the scene and hides it when you cut away. Tick a layout to move its graphics from the layout to the scene. Nothing changes until you choose Convert selected, and Program is never touched." });
        panel.Children.Add(new TextBlock { Tag = "offer-flag-note", TextWrapping = TextWrapping.Wrap, FontSize = 12, Foreground = StudioBrushes.Muted, Text = OfferFlagNote });
        foreach (var offer in offers)
        {
            var scene = names.TryGetValue(offer.SceneId, out var name) ? name : offer.SceneId;
            var box = new CheckBox { Content = $"{offer.LayoutName} ({scene})", Tag = offer.LayoutId, IsChecked = false };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, "Convert " + offer.LayoutName);
            boxes.Add(box); panel.Children.Add(box);
            foreach (var note in offer.Notes)
                panel.Children.Add(new TextBlock { Text = note, FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(28, 0, 0, 0) });
        }
        // Final review I4: a PlayOutOthers layout's own Take keeps every tie off, so it is listed, never offered.
        foreach (var skipped in GraphicsSceneTieMigration.NotOffered(studio.GraphicsLibrary.Document.Playlist, studio.GraphicsLibrary.Document.ShotLayouts))
        {
            var scene = names.TryGetValue(skipped.SceneId, out var name) ? name : skipped.SceneId;
            panel.Children.Add(new TextBlock { Tag = "offer-not-offered", Text = $"{skipped.LayoutName} ({scene}): {skipped.Note}.", FontSize = 12,
                Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
        }
        // Escape and the close button both mean "Not now": the only persisted choice is the explicit "Don't ask again".
        var dialog = new ContentDialog
        {
            XamlRoot = _offerNotice.XamlRoot, Title = OfferDialogTitle,
            PrimaryButtonText = "Convert selected", SecondaryButtonText = "Don't ask again", CloseButtonText = "Not now",
            DefaultButton = ContentDialogButton.Close,
            Content = new ScrollViewer { Content = panel, MaxHeight = 420, MinWidth = 380, VerticalScrollBarVisibility = ScrollBarVisibility.Auto }
        };
        _offerDialogOpen = true; _offerDialog = dialog;
        try
        {
            var result = await dialog.ShowAsync();
            var accepted = boxes.Where(b => b.IsChecked == true).Select(b => (string)b.Tag).ToArray();
            if (result == ContentDialogResult.Primary) await ConvertSceneTieOffersAsync(studio, accepted);
            else if (result == ContentDialogResult.Secondary)
            {
                await studio.GraphicsLibrary.DismissSceneTieOfferAsync();
                _status.Text = studio.GraphicsLibrary.Status;
            }
        }
        catch (Exception ex) when (ex is InvalidOperationException or OperationCanceledException) { _status.Text = ex.Message; }
        finally { _offerDialogOpen = false; _offerDialog = null; Refresh(); }
    }

    /// <summary>Convert the ticked layouts: one <c>SavePlaylistAsync</c> writes rows, layouts and the flag, each change goes to launch.log, then the
    /// core is armed with hidden instances. Computed from the document as saved now, so a Tile names migration that ran meanwhile is respected.</summary>
    internal async Task ConvertSceneTieOffersAsync(StudioViewModel studio, IReadOnlyCollection<string> acceptedLayoutIds)
    {
        if (acceptedLayoutIds.Count == 0) { _status.Text = "No layout was ticked, so nothing changed."; return; }
        var document = studio.GraphicsLibrary.Document;
        var converted = GraphicsSceneTieMigration.Apply(document.Playlist, document.ShotLayouts, acceptedLayoutIds, studio.GraphicsTieSceneNames);
        if (converted.Log.Count == 0) { _status.Text = "Nothing needed converting."; return; }
        if (!await studio.GraphicsLibrary.SavePlaylistAsync(converted.Rows, converted.Layouts, sceneTieOfferDismissed: true))
        { _status.Text = studio.GraphicsLibrary.Status; return; }
        foreach (var line in converted.Log) LaunchLog.Write("graphics: scene tie migration: " + line);
        var armed = await studio.GraphicsPlayout.ArmTiedRowsAsync();
        var notArmed = studio.GraphicsPlayout.NotArmedRowIds().Select(id => studio.GraphicsPlayout.Row(id)?.Name ?? id).ToArray();
        _status.Text = armed.Accepted && notArmed.Length == 0 ? "Converted. Program is unchanged; the ties apply from the next cut."
            : $"Converted and saved, but not armed ({string.Join(", ", notArmed)}): {armed.Reason}";
    }
}
