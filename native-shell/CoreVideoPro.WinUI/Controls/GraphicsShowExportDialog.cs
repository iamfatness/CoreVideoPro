using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>"Export show graphics" (P5 Task 7): the show name, Whole show or Choose graphics, every included feed's address with a
/// per-feed "Leave out address" box, the notes, and, only when a font cannot travel, "Fonts not included" with "Export without these
/// fonts" (the Export button stays off, with its reason in plain sight, until it is ticked). The dialog only chooses; it writes nothing.
/// The caller picks the file and calls <see cref="GraphicsPlayoutControl.ExportToAsync"/>. One ContentDialog at a time.</summary>
internal sealed class GraphicsShowExportDialog
{
    internal const string Title = "Export show graphics";
    internal const string NameReason = "Enter a show name.";
    internal const string NoRowsReason = "Tick at least one graphic to export.";
    internal const string FontsReason = "Tick Export without these fonts to continue.";
    internal const string WholeShow = "Whole show", ChooseGraphics = "Choose graphics", DefaultName = "Show graphics";

    private readonly StudioViewModel _studio;
    private readonly ContentDialog _dialog;
    private readonly TextBox _name = new() { Header = "Show name", Text = DefaultName, MaxLength = GraphicsShowPackageFormat.MaxShowNameLength, Tag = "export-name" };
    private readonly RadioButtons _mode = new() { Tag = "export-mode", Header = "What to export" };
    private readonly StackPanel _rows = new() { Spacing = 2, Tag = "export-rows", Visibility = Visibility.Collapsed };
    private readonly List<CheckBox> _rowBoxes = [];
    private readonly StackPanel _feeds = new() { Spacing = 6, Tag = "export-feeds", Visibility = Visibility.Collapsed };
    private readonly Dictionary<string, (CheckBox Box, TextBlock Address)> _feedControls = new(StringComparer.Ordinal);
    private readonly Dictionary<string, bool> _feedOverrides = new(StringComparer.Ordinal);
    private readonly StackPanel _fonts = new() { Spacing = 4, Tag = "export-fonts", Visibility = Visibility.Collapsed };
    private readonly TextBlock _fontList = new() { TextWrapping = TextWrapping.Wrap, FontSize = 12, Foreground = StudioBrushes.Muted };
    private readonly CheckBox _withoutFonts = new() { Content = "Export without these fonts", Tag = "export-without-fonts" };
    private readonly StackPanel _notes = new() { Spacing = 2, Tag = "export-notes" };
    private readonly TextBlock _reason = new() { Tag = "export-reason", FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Pending, Visibility = Visibility.Collapsed };
    private GraphicsShowExportPlan? _plan;
    private bool _planning, _again, _building = true;

    internal GraphicsShowExportDialog(StudioViewModel studio, XamlRoot root, string? preselectRowId)
    {
        _studio = studio;
        _mode.Items.Add(WholeShow); _mode.Items.Add(ChooseGraphics);
        _mode.SelectedIndex = preselectRowId is null ? 0 : 1;
        AutomationProperties.SetName(_mode, "What to export");
        AutomationProperties.SetName(_name, "Show name");
        foreach (var row in studio.GraphicsLibrary.Document.Playlist)
        {
            var box = new CheckBox { Content = row.Name, Tag = row.Id, IsChecked = row.Id == preselectRowId, MinHeight = 28 };
            AutomationProperties.SetName(box, "Export " + row.Name);
            box.Checked += (_, _) => Changed(); box.Unchecked += (_, _) => Changed();
            _rowBoxes.Add(box); _rows.Children.Add(box);
        }
        _rows.Visibility = _mode.SelectedIndex == 1 ? Visibility.Visible : Visibility.Collapsed;
        _mode.SelectionChanged += (_, _) => { _rows.Visibility = _mode.SelectedIndex == 1 ? Visibility.Visible : Visibility.Collapsed; Changed(); };
        _name.TextChanged += (_, _) => Validate();
        _withoutFonts.Checked += (_, _) => Validate(); _withoutFonts.Unchecked += (_, _) => Validate();
        AutomationProperties.SetName(_withoutFonts, "Export without these fonts");

        _fonts.Children.Add(new TextBlock { Text = "Fonts not included", FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, FontSize = 12 });
        _fonts.Children.Add(_fontList); _fonts.Children.Add(_withoutFonts);
        var feedHeader = new TextBlock { Text = "Feed addresses", FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, FontSize = 12 };
        var feedNote = new TextBlock { Text = "These addresses go into the file unless you leave them out. Sign-ins never do.", FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap };
        _feeds.Children.Add(feedHeader); _feeds.Children.Add(feedNote);

        var panel = new StackPanel { Spacing = 10 };
        panel.Children.Add(_name); panel.Children.Add(_mode); panel.Children.Add(_rows); panel.Children.Add(_feeds); panel.Children.Add(_fonts);
        panel.Children.Add(_notes); panel.Children.Add(_reason);
        _dialog = new ContentDialog
        {
            XamlRoot = root, Title = Title, PrimaryButtonText = "Export", CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Primary,
            Content = new ScrollViewer { Content = panel, MaxHeight = Math.Clamp(root.Size.Height - 240, 240, 720), MinWidth = 280, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled },
        };
        _dialog.Resources["ContentDialogMaxWidth"] = 640d;
        _dialog.Opened += (_, _) => Validate();
        _building = false;
    }

    internal ContentDialog Dialog => _dialog;
    internal string Reason => _reason.Text;
    internal TextBox NameBox => _name;
    internal RadioButtons Mode => _mode;
    internal IReadOnlyList<CheckBox> RowBoxes => _rowBoxes;
    internal CheckBox WithoutFontsBox => _withoutFonts;
    internal bool FontsBlockVisible => _fonts.Visibility == Visibility.Visible;
    internal IReadOnlyList<string> FeedLines => _feedControls.Values.Select(v => v.Address.Text).ToArray();
    internal IReadOnlyList<CheckBox> FeedBoxes => _feedControls.Values.Select(v => v.Box).ToArray();
    internal IReadOnlyList<string> NoteLines => _notes.Children.OfType<TextBlock>().Select(t => t.Text).ToArray();
    internal bool PrimaryEnabled => _dialog.IsPrimaryButtonEnabled;
    internal GraphicsShowExportPlan? Plan => _plan;

    internal GraphicsShowExportOptions Options() => new(string.IsNullOrWhiteSpace(_name.Text) ? DefaultName : _name.Text.Trim(),
        _mode.SelectedIndex == 1 ? _rowBoxes.Where(b => b.IsChecked == true).Select(b => (string)b.Tag).ToArray() : null,
        _feedControls.ToDictionary(f => f.Key, f => f.Value.Box.IsChecked == true, StringComparer.Ordinal));

    /// <summary>Opens the dialog; the result is null when cancelled.</summary>
    internal async Task<(GraphicsShowExportOptions Options, bool WithoutFonts)?> ShowAsync()
    {
        await ReplanAsync();
        var result = await _dialog.ShowAsync();
        return result == ContentDialogResult.Primary ? (Options(), _withoutFonts.IsChecked == true) : null;
    }

    internal Task ReplanAsync() => PlanAsync();

    private void Changed() { if (!_building) _ = PlanAsync(); }

    /// <summary>One plan at a time; a change that lands while one runs asks for one more. Nothing is rebuilt but the texts that changed.</summary>
    private async Task PlanAsync()
    {
        if (_planning) { _again = true; return; }
        _planning = true;
        try
        {
            do
            {
                _again = false;
                var options = Options();
                try { _plan = await _studio.GraphicsShowFile.PlanExportAsync(options); }
                catch (Exception ex) when (ex is IOException or InvalidOperationException or UnauthorizedAccessException) { _plan = null; _reason.Text = ex.Message; _reason.Visibility = Visibility.Visible; _dialog.IsPrimaryButtonEnabled = false; continue; }
                Apply(_plan);
            } while (_again);
        }
        finally { _planning = false; }
        Validate();
    }

    private void Apply(GraphicsShowExportPlan plan)
    {
        _building = true;
        try
        {
            // Feeds: keep a box and its address text per feed; add or drop only when the set changed.
            var wanted = plan.FeedAddresses.Select(f => f.FeedId).ToHashSet(StringComparer.Ordinal);
            foreach (var gone in _feedControls.Keys.Where(k => !wanted.Contains(k)).ToArray())
            {
                var (box, address) = _feedControls[gone];
                _feeds.Children.Remove((UIElement)box.Tag); _feedControls.Remove(gone);
            }
            foreach (var feed in plan.FeedAddresses)
            {
                if (!_feedControls.TryGetValue(feed.FeedId, out var existing))
                {
                    var address = new TextBlock { TextWrapping = TextWrapping.Wrap, FontSize = 12, Tag = "export-feed-address" };
                    var box = new CheckBox { Content = "Leave out address", IsChecked = feed.LeaveOutAddress, MinHeight = 28 };
                    AutomationProperties.SetName(box, "Leave out address of " + feed.Name);
                    var id = feed.FeedId;
                    box.Checked += (_, _) => { if (!_building) { _feedOverrides[id] = true; Changed(); } };
                    box.Unchecked += (_, _) => { if (!_building) { _feedOverrides[id] = false; Changed(); } };
                    var host = new StackPanel { Spacing = 2 }; host.Children.Add(address); host.Children.Add(box);
                    box.Tag = host;
                    _feeds.Children.Add(host);
                    existing = (box, address); _feedControls[feed.FeedId] = existing;
                }
                existing.Address.Text = $"{feed.Name}: {feed.Address}";
                // The default follows the secret-detection rule until the operator decides.
                if (!_feedOverrides.ContainsKey(feed.FeedId) && existing.Box.IsChecked != feed.LeaveOutAddress) existing.Box.IsChecked = feed.LeaveOutAddress;
            }
            _feeds.Visibility = _feedControls.Count > 0 ? Visibility.Visible : Visibility.Collapsed;

            var leftOut = plan.Manifest.Fonts.Where(f => f.Source == "left-out").Select(f => f.Family).ToArray();
            var fontsText = string.Join(", ", leftOut);
            if (_fontList.Text != fontsText) _fontList.Text = fontsText;
            var fontsVisible = leftOut.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            if (_fonts.Visibility != fontsVisible) _fonts.Visibility = fontsVisible;
            if (leftOut.Length == 0 && _withoutFonts.IsChecked == true) _withoutFonts.IsChecked = false;

            SyncLines(_notes, plan.Notes);
        }
        finally { _building = false; }
    }

    private static void SyncLines(StackPanel host, IReadOnlyList<string> lines)
    {
        for (var i = 0; i < lines.Count; i++)
        {
            if (i < host.Children.Count) { var t = (TextBlock)host.Children[i]; if (t.Text != lines[i]) t.Text = lines[i]; }
            else host.Children.Add(new TextBlock { Text = lines[i], FontSize = 11, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Muted });
        }
        while (host.Children.Count > lines.Count) host.Children.RemoveAt(host.Children.Count - 1);
    }

    /// <summary>Export is off, with the reason written next to it and on its tooltip, until everything it needs is in place.</summary>
    private void Validate()
    {
        string? reason = null;
        if (string.IsNullOrWhiteSpace(_name.Text)) reason = NameReason;
        else if (_mode.SelectedIndex == 1 && _rowBoxes.All(b => b.IsChecked != true)) reason = NoRowsReason;
        else if (_plan?.Refusal is { } refusal) reason = refusal;
        else if (_fonts.Visibility == Visibility.Visible && _withoutFonts.IsChecked != true) reason = FontsReason;
        _dialog.IsPrimaryButtonEnabled = reason is null;
        _reason.Text = reason ?? "";
        _reason.Visibility = reason is null ? Visibility.Collapsed : Visibility.Visible;
        if (FindPrimary() is { } button) ToolTipService.SetToolTip(button, reason);
    }

    private Button? FindPrimary()
    {
        static Button? Walk(DependencyObject node)
        {
            for (var i = 0; i < Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChildrenCount(node); i++)
            {
                var child = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChild(node, i);
                if (child is Button { Name: "PrimaryButton" } b) return b;
                if (Walk(child) is { } found) return found;
            }
            return null;
        }
        return _dialog.IsLoaded ? Walk(_dialog) : null;
    }
}
