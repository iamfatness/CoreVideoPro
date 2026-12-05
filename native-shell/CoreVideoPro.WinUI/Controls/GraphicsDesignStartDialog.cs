using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>"Start a graphic" (spec §2, mockup D2): start blank from one of the four seeds, or from a
/// look (a design or an installed template — always copied, never edited in place), give it a name,
/// then "Open in the designer". A refusal keeps the dialog open with the reason in its status line.</summary>
public sealed class GraphicsDesignStartDialog : ContentDialog
{
    private static readonly IReadOnlyDictionary<string, (string Label, string Blurb)> KindText = new Dictionary<string, (string, string)>(StringComparer.Ordinal) {
        ["countdown"] = ("Countdown", "A timer with start and stop controls."),
        ["scoreboard"] = ("Scoreboard", "Team scores, period and game clock."),
        ["lower-third"] = ("Lower third", "A name and a title over the picture."),
        ["title"] = ("Title", "A heading and a subheading."),
        ["bug"] = ("Bug or corner", "A logo or tag in a corner."),
        ["full-screen"] = ("Full screen", "A full-frame card."),
    };

    private readonly StudioViewModel _studio;
    private readonly List<ToggleButton> _kinds = [];
    private readonly RadioButton _blankMode = new() { Content = "Graphic type", GroupName = "DesignStart" };
    private readonly RadioButton _lookMode = new() { Content = "From a look", GroupName = "DesignStart" };
    private readonly Grid _blankGrid = new() { ColumnSpacing = 8, RowSpacing = 8 };
    private readonly StackPanel _lookPanel = new() { Spacing = 6, Visibility = Visibility.Collapsed };
    private readonly ComboBox _sport = new() { Header = "Sport", ItemsSource = GraphicsDesignSeeds.Sports, SelectedIndex = 0, Visibility = Visibility.Collapsed };
    private readonly TextBox _length = new() { Header = "Duration (m:ss)", Visibility = Visibility.Collapsed, MaxLength = 7 };
    private readonly TextBox _search = new() { PlaceholderText = "Search by look or pack" };
    private readonly ListView _look = new() { SelectionMode = ListViewSelectionMode.Single, MaxHeight = 180 };
    private readonly TextBlock _empty = new() { Text = "No matching looks", Foreground = StudioBrushes.Muted };
    private readonly TextBox _name = new() { Header = "Name", MaxLength = GraphicsDesignIds.MaxNameLength, PlaceholderText = "e.g. Guest strap", FontSize = 14 };
    private readonly TextBlock _status = new() { FontSize = 14, TextWrapping = TextWrapping.Wrap };
    private readonly List<(string TemplateId, int Version, string Name)> _looks = [];
    private List<(string TemplateId, int Version, string Name)> _matches = [];
    private string _autoName = "";
    private bool _choosing;

    public GraphicsDesignStartDialog(StudioViewModel studio)
    {
        _studio = studio;
        Title = "New design";
        PrimaryButtonText = "Create design"; CloseButtonText = "Cancel"; DefaultButton = ContentDialogButton.Primary;

        var body = new StackPanel { Spacing = 12, Width = 416 };
        var modes = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 20 };
        modes.Children.Add(_blankMode); modes.Children.Add(_lookMode); body.Children.Add(modes);
        var grid = _blankGrid;
        grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto }); grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        foreach (var (kind, index) in GraphicsDesignSeeds.Kinds.Concat(["countdown", "scoreboard"]).Select((k, i) => (k, i))) {
            var (label, blurb) = KindText.TryGetValue(kind, out var text) ? text : (kind, "");
            var content = new StackPanel { Spacing = 2 };
            content.Children.Add(new TextBlock { Text = label, FontSize = 15, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
            content.Children.Add(new TextBlock { Text = blurb, FontSize = 14, TextWrapping = TextWrapping.Wrap, Opacity = .8 });
            var tile = new ToggleButton { Content = content, Tag = kind, HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Left, Padding = new Thickness(12, 8, 12, 8), MinHeight = 64 };
            foreach (var state in new[] { "Checked", "CheckedPointerOver", "CheckedPressed" }) {
                tile.Resources["ToggleButtonBackground" + state] = StudioBrushes.SurfaceRaised;
                tile.Resources["ToggleButtonForeground" + state] = StudioBrushes.Text;
                tile.Resources["ToggleButtonBorderBrush" + state] = StudioBrushes.Accent;
            }
            AutomationProperties.SetName(tile, "Start blank: " + label);
            tile.Checked += (_, _) => ChooseKind(tile, label);
            tile.Click += (_, _) => { if (tile.IsChecked != true) tile.IsChecked = true; };
            Grid.SetRow(tile, index / 2); Grid.SetColumn(tile, index % 2); grid.Children.Add(tile); _kinds.Add(tile);
        }
        body.Children.Add(grid);
        body.Children.Add(_sport);
        body.Children.Add(_length);
        _length.TextChanged += (_, _) => RefreshPrimary();
        _sport.SelectionChanged += (_, _) => { if (SelectedKind == "scoreboard") { SetLength(); SuggestName(_sport.SelectedItem + " scoreboard"); } };

        foreach (var design in studio.GraphicsLibrary.Document.Designs) _looks.Add((design.TemplateId, design.TemplateVersion, "Your design · " + design.Name));
        foreach (var template in (studio.GraphicsWorkspace.State?.Templates ?? []).Where(t => t.Runtime == "declarative" && !GraphicsDesignIds.IsDesignTemplateId(t.TemplateId))
                     .GroupBy(t => t.TemplateId).Select(g => g.OrderByDescending(t => t.TemplateVersion).First()).OrderBy(t => t.Name, StringComparer.CurrentCultureIgnoreCase))
            _looks.Add((template.TemplateId, template.TemplateVersion, template.Name.Length > 0 ? template.Name : template.TemplateId));
        _lookMode.IsEnabled = _looks.Count > 0;
        AutomationProperties.SetName(_look, "Looks to copy");
        AutomationProperties.SetName(_search, "Search looks");
        _search.TextChanged += (_, _) => FilterLooks();
        _look.SelectionChanged += (_, _) => ChooseLook();
        _lookPanel.Children.Add(_search); _lookPanel.Children.Add(_look); _lookPanel.Children.Add(_empty);
        body.Children.Add(_lookPanel);
        _blankMode.Checked += (_, _) => ShowMode(false);
        _lookMode.Checked += (_, _) => ShowMode(true);
        _kinds[0].IsChecked = true;
        _blankMode.IsChecked = true;
        FilterLooks();
        AutomationProperties.SetName(_name, "Design name");
        _name.TextChanged += (_, _) => RefreshPrimary();
        body.Children.Add(_name);
        body.Children.Add(_status);
        Content = new ScrollViewer { Content = body, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };

        PrimaryButtonClick += OnPrimaryButtonClick;
        RefreshPrimary();
    }

    /// <summary>The successful create, or null when cancelled.</summary>
    public GraphicsDesignResult? Result { get; private set; }

    private string? SelectedKind => _blankMode.IsChecked == true ? _kinds.FirstOrDefault(k => k.IsChecked == true)?.Tag as string : null;

    private void ShowMode(bool fromLook)
    {
        _blankGrid.Visibility = fromLook ? Visibility.Collapsed : Visibility.Visible;
        _lookPanel.Visibility = fromLook ? Visibility.Visible : Visibility.Collapsed;
        _sport.Visibility = !fromLook && SelectedKind == "scoreboard" ? Visibility.Visible : Visibility.Collapsed;
        _length.Visibility = !fromLook && SelectedKind is ("scoreboard" or "countdown") ? Visibility.Visible : Visibility.Collapsed;
        if (fromLook) {
            ChooseLook();
            _search.Focus(FocusState.Programmatic);
        } else if (SelectedKind is { } kind) SuggestName(kind == "scoreboard" ? _sport.SelectedItem + " scoreboard" : KindText[kind].Label);
        RefreshPrimary();
    }

    private void FilterLooks()
    {
        var selected = _look.SelectedIndex;
        var currentId = selected >= 0 && selected < _matches.Count ? _matches[selected].TemplateId : null;
        var words = _search.Text.Split(' ', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        _matches = _looks.Where(look => words.All(word => look.Name.Contains(word, StringComparison.CurrentCultureIgnoreCase)
            || look.TemplateId.Contains(word, StringComparison.OrdinalIgnoreCase))).ToList();
        _look.ItemsSource = _matches.Select(look => look.Name).ToArray();
        _look.SelectedIndex = _matches.FindIndex(look => look.TemplateId == currentId);
        _empty.Visibility = _matches.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        _look.Visibility = _matches.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        RefreshPrimary();
    }

    private void ChooseKind(ToggleButton chosen, string label)
    {
        if (_choosing) return;
        _choosing = true;
        try { foreach (var tile in _kinds) if (!ReferenceEquals(tile, chosen)) tile.IsChecked = false; }
        finally { _choosing = false; }
        var scoreboard = chosen.Tag as string == "scoreboard";
        _sport.Visibility = scoreboard ? Visibility.Visible : Visibility.Collapsed;
        _length.Visibility = scoreboard || chosen.Tag as string == "countdown" ? Visibility.Visible : Visibility.Collapsed;
        if (_length.Visibility == Visibility.Visible) SetLength();
        SuggestName(scoreboard ? _sport.SelectedItem + " scoreboard" : label);
    }

    private void ChooseLook()
    {
        if (_lookMode.IsChecked != true || _look.SelectedIndex < 0 || _look.SelectedIndex >= _matches.Count) { RefreshPrimary(); return; }
        var look = _matches[_look.SelectedIndex].Name;
        SuggestName((look.StartsWith("Your design · ", StringComparison.Ordinal) ? look["Your design · ".Length..] : look) + " copy");
    }

    private void SuggestName(string suggestion)
    {
        if (suggestion.Length > GraphicsDesignIds.MaxNameLength) suggestion = suggestion[..GraphicsDesignIds.MaxNameLength].TrimEnd();
        if (_name.Text.Trim().Length == 0 || _name.Text == _autoName) { _autoName = suggestion; _name.Text = suggestion; }
        RefreshPrimary();
    }

    private void SetLength()
    {
        _length.Header = SelectedKind == "scoreboard" ? "Period length (m:ss)" : "Duration (m:ss)";
        var seconds = GraphicsDesignSeeds.DefaultSeconds(SelectedKind == "scoreboard" ? (string)_sport.SelectedItem : "countdown");
        _length.Text = $"{seconds / 60}:{seconds % 60:D2}";
    }

    private int? Duration()
    {
        var parts = _length.Text.Trim().Split(':');
        if (parts.Length != 2 || parts[0].Length is < 1 or > 4 || parts[1].Length != 2 ||
            !parts.All(p => p.All(char.IsAsciiDigit)) || !int.TryParse(parts[0], out var minutes) ||
            !int.TryParse(parts[1], out var seconds) || seconds > 59) return null;
        var total = minutes * 60 + seconds;
        return total is >= 1 and <= 86400 ? total : null;
    }

    private void RefreshPrimary() =>
        IsPrimaryButtonEnabled = (SelectedKind is not null || (_lookMode.IsChecked == true && _look.SelectedIndex >= 0)) && _name.Text.Trim().Length > 0 && (_length.Visibility != Visibility.Visible || Duration() is not null);

    private async void OnPrimaryButtonClick(ContentDialog sender, ContentDialogButtonClickEventArgs args)
    {
        var deferral = args.GetDeferral();
        try {
            var kind = SelectedKind == "scoreboard" ? _sport.SelectedItem as string : SelectedKind;
            var look = kind is null && _look.SelectedIndex >= 0 && _look.SelectedIndex < _matches.Count ? _matches[_look.SelectedIndex] : default;
            if (kind is null && look.TemplateId is null) { _status.Text = "Choose a blank kind or a look to start from."; args.Cancel = true; return; }
            if (_length.Visibility == Visibility.Visible && Duration() is null) {
                _status.Text = "Enter minutes and two digits for seconds, for example 8:00.";
                args.Cancel = true;
                return;
            }
            IsPrimaryButtonEnabled = false; _status.Text = "Creating the design…";
            var result = await _studio.CreateGraphicsDesignAsync(kind, look.TemplateId, look.Version, _name.Text, _length.Visibility == Visibility.Visible ? Duration() : null);
            if (!result.Ok) { _status.Text = result.Message; args.Cancel = true; return; }
            Result = result;
        } catch (Exception ex) when (ex is not OutOfMemoryException) {
            _status.Text = "The design could not be created: " + ex.Message; args.Cancel = true;
        } finally { RefreshPrimary(); deferral.Complete(); }
    }
}
