using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>"Import show graphics" (P5 Task 7): Preview, then choose per item. One line per item with its name, a status (New, Same name,
/// Same content) and a ComboBox of the allowed choices; Palette and Slot settings as Replace / Keep current; one line per package scene
/// with a ComboBox of this show's scenes plus Drop tie; Notes; Can't import. Every choice change re-runs <see cref="GraphicsShowFileService.PreviewAsync"/>
/// with the current choices and updates ONLY the texts that changed, so the control the operator is on keeps focus. Import is off, with
/// the first Blocking reason as its tooltip and as visible text, until the plan can be applied; while apply runs the dialog says "Importing…".
/// Apply carries the preview's <c>ShowRevision</c>, so an edit made during the review is refused, never silently re-planned.</summary>
internal sealed class GraphicsShowImportDialog
{
    internal const string Title = "Import show graphics";
    internal const string DropTie = "Drop tie";
    internal const string ImportingText = "Importing…";

    private readonly StudioViewModel _studio;
    private readonly string _path;
    private readonly GraphicsShowManifest _manifest;
    private readonly ContentDialog _dialog;
    private readonly StackPanel _panel = new() { Spacing = 10 };
    private readonly TextBlock _header = new() { FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Muted, Tag = "import-header" };
    private readonly TextBlock _blocking = new() { Tag = "import-blocking", FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Pending, Visibility = Visibility.Collapsed };
    private readonly TextBlock _result = new() { Tag = "import-result", FontSize = 12, TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Pending, Visibility = Visibility.Collapsed };
    private readonly StackPanel _templates = Section("Templates"), _graphics = Section("Graphics"), _layouts = Section("Shot layouts");
    private readonly StackPanel _scenes = Section("Scenes"), _notes = Section("Notes"), _refused = Section("Can't import");
    private readonly Dictionary<string, ItemLine> _lines = new(StringComparer.Ordinal);
    private readonly Dictionary<string, SceneLine> _sceneLines = new(StringComparer.Ordinal);
    private SettingLine? _palette, _slots;
    private GraphicsShowImportPlan _plan;
    private string? _showRevision;
    private bool _syncing, _planning, _again, _applying;
    private readonly (string SceneId, string Name)[] _targetScenes;

    private sealed record ItemLine(TextBlock Name, TextBlock Status, TextBlock Renamed, ComboBox Choice, Grid Host, string Kind);
    private sealed record SceneLine(TextBlock Used, ComboBox Choice, Grid Host);
    private sealed record SettingLine(TextBlock Status, RadioButtons Choice, StackPanel Host);

    internal GraphicsShowImportDialog(StudioViewModel studio, XamlRoot root, string path, GraphicsShowManifest manifest, GraphicsShowImportResult first)
    {
        (_studio, _path, _manifest) = (studio, path, manifest);
        _plan = first.Plan ?? throw new ArgumentException("A plan is required to open the review.", nameof(first));
        _showRevision = first.ShowRevision;
        _targetScenes = [.. studio.GraphicsTieScenes];
        _header.Text = $"{manifest.ShowName} · exported {manifest.ExportedAt.ToLocalTime():yyyy-MM-dd HH:mm} · CoreVideo Pro {manifest.AppVersion}";
        _header.FontSize = 13; _header.Foreground = StudioBrushes.Text;
        _panel.Children.Add(_header); _panel.Children.Add(_blocking); _panel.Children.Add(_result);
        foreach (var section in new[] { _templates, _graphics, _layouts }) _panel.Children.Add(section);
        _palette = BuildSetting("Palette", "palette"); _slots = BuildSetting("Slot settings", "slots");
        _panel.Children.Add(_palette.Host); _panel.Children.Add(_slots.Host);
        _panel.Children.Add(_scenes); _panel.Children.Add(_notes); _panel.Children.Add(_refused);
        _dialog = new ContentDialog
        {
            XamlRoot = root, Title = Title, PrimaryButtonText = "Import", CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Close,
            Content = new ScrollViewer { Content = _panel, MaxHeight = Math.Clamp(root.Size.Height - 240, 240, 720), MinWidth = 280, VerticalScrollBarVisibility = ScrollBarVisibility.Auto, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled },
        };
        _dialog.Resources["ContentDialogMaxWidth"] = 760d;
        _dialog.PrimaryButtonClick += OnImport;
        // While apply runs neither Cancel, Escape nor a Hide may close the review: the import finishes and the dialog must still show its outcome (the backup file).
        _dialog.Closing += (_, args) => { if (_applying) args.Cancel = true; };
        _dialog.Opened += (_, _) => Reflect();
        Sync(_plan);
    }

    /// <summary>The service's message for a successful apply (names the backup file), set when the dialog closes after an import.</summary>
    internal string? AppliedMessage { get; private set; }
    internal ContentDialog Dialog => _dialog;
    internal GraphicsShowImportPlan Plan => _plan;
    internal string BlockingText => _blocking.Text;
    internal bool BlockingVisible => _blocking.Visibility == Visibility.Visible;
    internal bool ImportEnabled => _dialog.IsPrimaryButtonEnabled;
    internal string ResultText => _result.Text;
    internal IReadOnlyDictionary<string, ComboBox> ItemChoices => _lines.ToDictionary(l => l.Key, l => l.Value.Choice, StringComparer.Ordinal);
    internal IReadOnlyDictionary<string, string> ItemStatuses => _lines.ToDictionary(l => l.Key, l => l.Value.Status.Text, StringComparer.Ordinal);
    internal IReadOnlyDictionary<string, ComboBox> SceneChoices => _sceneLines.ToDictionary(l => l.Key, l => l.Value.Choice, StringComparer.Ordinal);
    internal RadioButtons? PaletteChoice => _palette?.Choice;
    internal RadioButtons? SlotChoice => _slots?.Choice;
    internal IReadOnlyList<string> NoteLines => _notes.Children.OfType<TextBlock>().Skip(1).Select(t => t.Text).ToArray();
    internal IReadOnlyList<string> RefusedLines => _refused.Children.OfType<TextBlock>().Skip(1).Select(t => t.Text).ToArray();
    internal IEnumerable<Microsoft.UI.Xaml.Controls.Control> Choosers => _lines.Values.Select(l => (Microsoft.UI.Xaml.Controls.Control)l.Choice).Concat(_palette is null ? [] : [_palette.Choice]).Concat(_slots is null ? [] : [_slots.Choice])
        .Concat(_sceneLines.Values.Select(s => (Microsoft.UI.Xaml.Controls.Control)s.Choice));
    internal Task WhenIdleAsync() => Task.Run(async () => { while (_planning || _applying) await Task.Delay(20); });

    internal async Task ShowAsync() => await _dialog.ShowAsync();

    // ------------------------------------------------------------------ building

    private static StackPanel Section(string title)
    {
        var host = new StackPanel { Spacing = 4, Visibility = Visibility.Collapsed, Tag = "section:" + title };
        host.Children.Add(new TextBlock { Text = title, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, FontSize = 12 });
        return host;
    }

    private SettingLine BuildSetting(string title, string tag)
    {
        var status = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Muted };
        var choice = new RadioButtons { Tag = "choice:" + tag, MaxColumns = 2 };
        choice.Items.Add("Replace"); choice.Items.Add("Keep current");
        AutomationProperties.SetName(choice, title);
        choice.SelectionChanged += (_, _) => Changed();
        var host = new StackPanel { Spacing = 2, Tag = "section:" + title };
        var head = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        head.Children.Add(new TextBlock { Text = title, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, FontSize = 12 }); head.Children.Add(status);
        host.Children.Add(head); host.Children.Add(choice);
        return new SettingLine(status, choice, host);
    }

    private static Grid Line()
    {
        var grid = new Grid { ColumnSpacing = 8, MinHeight = 34 };
        grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new() { Width = new GridLength(120) });
        return grid;
    }

    private static string StatusText(string status) => status switch { "new" => "New", "same-name" => "Same name", "same-content" => "Same content", "same-graphic" => "Same graphic", _ => status };
    private static string ChoiceText(string choice) => choice switch { "add" => "Add", "replace" => "Replace", "skip" => "Skip", _ => choice };
    private static string ChoiceValue(string text) => text switch { "Add" => "add", "Replace" => "replace", "Skip" => "skip", _ => text.ToLowerInvariant() };

    private ItemLine BuildItem(GraphicsShowImportItem item)
    {
        var grid = Line();
        var name = new TextBlock { Text = item.Name, FontSize = 12, TextWrapping = TextWrapping.Wrap, VerticalAlignment = VerticalAlignment.Center };
        var renamed = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
        var left = new StackPanel { VerticalAlignment = VerticalAlignment.Center }; left.Children.Add(name); left.Children.Add(renamed);
        var status = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Muted, VerticalAlignment = VerticalAlignment.Center };
        var choice = new ComboBox { Tag = "choice:" + item.Key, Width = 120, MinHeight = 32 };
        AutomationProperties.SetName(choice, "Choice for " + item.Name);
        choice.SelectionChanged += (_, _) => Changed();
        Grid.SetColumn(left, 0); Grid.SetColumn(status, 1); Grid.SetColumn(choice, 2);
        grid.Children.Add(left); grid.Children.Add(status); grid.Children.Add(choice);
        return new ItemLine(name, status, renamed, choice, grid, item.Kind);
    }

    private SceneLine BuildScene(GraphicsShowSceneMatch scene)
    {
        var grid = Line();
        var name = new TextBlock { Text = scene.SceneName, FontSize = 12, TextWrapping = TextWrapping.Wrap };
        var used = new TextBlock { FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap };
        var left = new StackPanel { VerticalAlignment = VerticalAlignment.Center }; left.Children.Add(name); left.Children.Add(used);
        var choice = new ComboBox { Tag = "choice:scene:" + scene.PackageSceneId, Width = 160, MinHeight = 32 };
        grid.ColumnDefinitions[2].Width = new GridLength(160);
        foreach (var (id, text) in _targetScenes) choice.Items.Add(new ComboBoxItem { Content = text, Tag = id });
        choice.Items.Add(new ComboBoxItem { Content = DropTie, Tag = "drop" });
        AutomationProperties.SetName(choice, "Scene for " + scene.SceneName);
        choice.SelectionChanged += (_, _) => Changed();
        Grid.SetColumn(left, 0); Grid.SetColumn(choice, 2);
        grid.Children.Add(left); grid.Children.Add(choice);
        return new SceneLine(used, choice, grid);
    }

    // ------------------------------------------------------------------ in-place sync

    private void Sync(GraphicsShowImportPlan plan)
    {
        _syncing = true;
        try
        {
            var refused = plan.Items.Where(i => i.Refusal is not null).ToList();
            foreach (var item in plan.Items.Where(i => i.Refusal is null))
            {
                if (!_lines.TryGetValue(item.Key, out var line))
                {
                    line = BuildItem(item); _lines[item.Key] = line;
                    SectionFor(item.Kind).Children.Add(line.Host);
                }
                SetText(line.Name, item.Name); SetText(line.Status, StatusText(item.Status));
                var rename = !string.Equals(item.ResultName, item.Name, StringComparison.Ordinal) ? $"added as {item.ResultName}" : "";
                SetText(line.Renamed, rename); line.Renamed.Visibility = rename.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
                var allowed = item.Allowed.Select(ChoiceText).ToArray();
                if (!line.Choice.Items.Cast<object>().Select(o => o.ToString()).SequenceEqual(allowed))
                { line.Choice.Items.Clear(); foreach (var a in allowed) line.Choice.Items.Add(a); }
                var wanted = ChoiceText(item.Choice);
                if (!Equals(line.Choice.SelectedItem, wanted)) line.Choice.SelectedItem = wanted;
            }
            foreach (var gone in _lines.Keys.Where(k => plan.Items.All(i => i.Key != k || i.Refusal is not null)).ToArray())
            { SectionFor(_lines[gone].Kind).Children.Remove(_lines[gone].Host); _lines.Remove(gone); }
            foreach (var section in new[] { _templates, _graphics, _layouts }) Show(section, section.Children.Count > 1);

            SyncSetting(_palette!, plan.Palette); SyncSetting(_slots!, plan.SlotSettings);

            foreach (var scene in plan.Scenes)
            {
                if (!_sceneLines.TryGetValue(scene.PackageSceneId, out var line))
                {
                    line = BuildScene(scene); _sceneLines[scene.PackageSceneId] = line; _scenes.Children.Add(line.Host);
                }
                SetText(line.Used, scene.UsedBy.Count == 0 ? "" : "Used by " + string.Join(", ", scene.UsedBy));
                line.Used.Visibility = scene.UsedBy.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
                var target = line.Choice.Items.Cast<ComboBoxItem>().FirstOrDefault(i => (string)i.Tag == scene.Choice);
                if (target is not null && !ReferenceEquals(line.Choice.SelectedItem, target)) line.Choice.SelectedItem = target;
            }
            Show(_scenes, plan.Scenes.Count > 0);

            SyncLines(_notes, plan.Notes, StudioBrushes.Muted);
            Show(_notes, plan.Notes.Count > 0);
            SyncLines(_refused, refused.Select(r => $"{r.Name}: {r.Refusal}").ToArray(), StudioBrushes.Pending);
            Show(_refused, refused.Count > 0);
        }
        finally { _syncing = false; }
        Reflect();
    }

    private StackPanel SectionFor(string kind) => kind switch { "design" => _templates, "layout" => _layouts, _ => _graphics };
    private static void Show(UIElement element, bool visible) { var v = visible ? Visibility.Visible : Visibility.Collapsed; if (element.Visibility != v) element.Visibility = v; }
    private static void SetText(TextBlock block, string text) { if (block.Text != text) block.Text = text; }

    private static void SyncLines(StackPanel host, IReadOnlyList<string> lines, Microsoft.UI.Xaml.Media.Brush brush)
    {
        // Child 0 is the section title.
        for (var i = 0; i < lines.Count; i++)
        {
            if (i + 1 < host.Children.Count) SetText((TextBlock)host.Children[i + 1], lines[i]);
            else host.Children.Add(new TextBlock { Text = lines[i], FontSize = 11, TextWrapping = TextWrapping.Wrap, Foreground = brush });
        }
        while (host.Children.Count > lines.Count + 1) host.Children.RemoveAt(host.Children.Count - 1);
    }

    private static void SyncSetting(SettingLine line, GraphicsShowImportSetting setting)
    {
        SetText(line.Status, setting.Status == "same-content" ? "Same content" : "Different");
        var wanted = setting.Choice == "replace" ? 0 : 1;
        if (line.Choice.SelectedIndex != wanted) line.Choice.SelectedIndex = wanted;
    }

    /// <summary>Import is off with the first blocking reason in plain sight and on its tooltip; "Nothing to import" when nothing would change.</summary>
    private void Reflect()
    {
        if (_applying) return;
        string? reason = _plan.Blocking.Count > 0 ? _plan.Blocking[0] : _plan.Changes == 0 ? GraphicsShowFileWords.NothingToImport : null;
        _blocking.Text = reason ?? "";
        _blocking.Visibility = reason is null ? Visibility.Collapsed : Visibility.Visible;
        _dialog.IsPrimaryButtonEnabled = reason is null;
        if (FindPrimary() is { } button) ToolTipService.SetToolTip(button, reason);
    }

    // ------------------------------------------------------------------ choices, re-plan, apply

    /// <summary>The operator's current choices, for every control on screen.</summary>
    internal GraphicsShowImportChoices CurrentChoices() => new()
    {
        Items = _lines.ToDictionary(l => l.Key, l => ChoiceValue(l.Value.Choice.SelectedItem as string ?? "Skip"), StringComparer.Ordinal),
        Palette = _palette!.Choice.SelectedIndex == 0 ? "replace" : "keep",
        SlotSettings = _slots!.Choice.SelectedIndex == 0 ? "replace" : "keep",
        Scenes = _sceneLines.Where(l => l.Value.Choice.SelectedItem is ComboBoxItem).ToDictionary(l => l.Key, l => (string)((ComboBoxItem)l.Value.Choice.SelectedItem).Tag, StringComparer.Ordinal),
    };

    private void Changed() { if (!_syncing && !_applying) _ = ReplanAsync(); }

    /// <summary>Preview again with the current choices. One at a time; a change that lands meanwhile asks for one more.</summary>
    internal async Task ReplanAsync()
    {
        if (_planning) { _again = true; return; }
        _planning = true;
        try
        {
            do
            {
                _again = false;
                var result = await _studio.GraphicsShowFile.PreviewAsync(_path, CurrentChoices());
                if (result.Plan is { } plan) { _plan = plan; _showRevision = result.ShowRevision; Sync(plan); }
                else
                {
                    // The file or the core went away: say why, and keep Import off.
                    _blocking.Text = result.Message; _blocking.Visibility = Visibility.Visible; _dialog.IsPrimaryButtonEnabled = false;
                }
            } while (_again);
        }
        finally { _planning = false; }
    }

    private async void OnImport(ContentDialog sender, ContentDialogButtonClickEventArgs args)
    {
        // Hold the dialog open while apply runs; close it only on success.
        args.Cancel = true;
        if (_applying) return;
        var deferral = args.GetDeferral();
        _applying = true;
        var restore = _dialog.PrimaryButtonText;
        try
        {
            _dialog.PrimaryButtonText = ImportingText; _dialog.IsPrimaryButtonEnabled = false; _dialog.IsSecondaryButtonEnabled = false;
            _result.Text = ImportingText; _result.Foreground = StudioBrushes.Muted; _result.Visibility = Visibility.Visible;
            foreach (var control in Choosers) control.IsEnabled = false;
            SetCloseEnabled(false);
            while (_planning) await Task.Delay(20);
            if (ApplyGateForProbe is { } gate) await gate.Task;
            var applied = await _studio.GraphicsShowFile.ApplyAsync(_path, _plan.PackageSha256, CurrentChoices(), _showRevision);
            foreach (var control in Choosers) control.IsEnabled = true;
            if (applied.Ok) { AppliedMessage = applied.Message; args.Cancel = false; return; }
            _result.Text = applied.Message; _result.Foreground = StudioBrushes.Pending;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            // async void: nothing may escape to the dispatcher. The service never throws after its save, so this is a refusal before it.
            foreach (var control in Choosers) control.IsEnabled = true;
            _result.Text = GraphicsShowFileWords.ImportStopped(ex.Message); _result.Foreground = StudioBrushes.Pending;
        }
        finally
        {
            _applying = false; _dialog.PrimaryButtonText = restore; SetCloseEnabled(true);
            deferral.Complete();
        }
        // A refused apply leaves the dialog open: preview again so the screen shows the show as it is now.
        try { await ReplanAsync(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { _blocking.Text = GraphicsShowFileWords.ImportStopped(ex.Message); _blocking.Visibility = Visibility.Visible; _dialog.IsPrimaryButtonEnabled = false; }
    }

    /// <summary>The probe holds apply here to prove Cancel/Hide cannot close the review mid-apply. Null in production.</summary>
    internal TaskCompletionSource? ApplyGateForProbe { get; set; }
    internal bool IsApplyingForProbe => _applying;
    internal bool CloseEnabledForProbe => FindButton("CloseButton") is not { IsEnabled: false };

    private void SetCloseEnabled(bool enabled) { if (FindButton("CloseButton") is { } close) close.IsEnabled = enabled; }

    private Button? FindButton(string name)
    {
        static Button? Walk(DependencyObject node, string name)
        {
            for (var i = 0; i < VisualTreeHelper.GetChildrenCount(node); i++)
            {
                var child = VisualTreeHelper.GetChild(node, i);
                if (child is Button b && b.Name == name) return b;
                if (Walk(child, name) is { } found) return found;
            }
            return null;
        }
        return _dialog.IsLoaded ? Walk(_dialog, name) : null;
    }

    private Button? FindPrimary()
    {
        static Button? Walk(DependencyObject node)
        {
            for (var i = 0; i < VisualTreeHelper.GetChildrenCount(node); i++)
            {
                var child = VisualTreeHelper.GetChild(node, i);
                if (child is Button { Name: "PrimaryButton" } b) return b;
                if (Walk(child) is { } found) return found;
            }
            return null;
        }
        return _dialog.IsLoaded ? Walk(_dialog) : null;
    }
}
