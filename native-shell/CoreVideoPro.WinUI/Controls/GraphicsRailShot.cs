using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>What a person's button does: Show name (plays their lower third in), Hide (plays it out), Fix name… (they have no name yet), or
/// nothing (they have a name but no Guest row to show it with).</summary>
internal enum GraphicsRailShotButton { None, Show, Hide, FixName }

/// <summary>One row set kept by key: the same row object for the same key on every <see cref="Sync"/>, so a refresh that changed nothing
/// builds and removes nothing and a focused button is never replaced (winui-crash-class-0xc000027b.md: keyed in-place updates).</summary>
internal sealed class KeyedRows<T>(Func<string, T> create) where T : class
{
    private readonly Dictionary<string, T> _rows = new(StringComparer.Ordinal);

    internal sealed record Result(IReadOnlyList<T> Rows, IReadOnlyList<string> Added, IReadOnlyList<string> Removed);

    public IReadOnlyCollection<T> All => _rows.Values;
    public bool TryGet(string key, out T row) => _rows.TryGetValue(key, out row!);

    /// <summary>Makes the row set match <paramref name="keys"/>, in that order (a repeated key is one row).</summary>
    public Result Sync(IReadOnlyList<string> keys)
    {
        var wanted = keys.Distinct(StringComparer.Ordinal).ToArray();
        var keep = wanted.ToHashSet(StringComparer.Ordinal);
        var removed = _rows.Keys.Where(k => !keep.Contains(k)).ToArray();
        foreach (var key in removed) _rows.Remove(key);
        var added = new List<string>();
        foreach (var key in wanted)
            if (!_rows.ContainsKey(key)) { _rows[key] = create(key); added.Add(key); }
        return new([.. wanted.Select(k => _rows[k])], added, removed);
    }

    public void Clear() => _rows.Clear();
}

/// <summary>The FOR THIS SHOT section's behaviour without any XAML (so it runs headless in tests): the buttons, the words, the switch rules
/// and the operator-path calls. Every Show / Hide goes through the operator path the rail's buttons and hotkeys use; the names switch edits
/// the Program scene's Tile names tie through the host's <see cref="SetSceneNames"/> (W2 <c>SetSceneNames</c>: a tie edit never changes
/// Program before the next cut), so nothing here sends a Program-targeted command except an explicit Show name / Hide / Show names /
/// Hide names press. The switch keeps no state of its own: it reads the document, and a refusal leaves a notice with its reason.</summary>
internal sealed class GraphicsRailShotBehavior
{
    /// <summary>Runs an action id with its args on the operator path (the host binds <c>InvokeFromOperatorAsync(studio, root, ...)</c>).</summary>
    public Func<string, object?[], Task<ControlInvokeResult>>? Invoke { get; set; }
    /// <summary>The host's names-switch save: (sceneId, on). Throws with the reason when refused.</summary>
    public Func<string, bool, Task>? SetSceneNames { get; set; }
    /// <summary>The host's Fix name… dialog for a source id (the existing <c>TileNameFixField</c> dialog).</summary>
    public Func<string, Task>? FixName { get; set; }

    private readonly Dictionary<string, string> _notices = new(StringComparer.Ordinal);
    private readonly HashSet<string> _inFlight = new(StringComparer.Ordinal);
    private const string NamesRowKey = "\u0001names-row";

    /// <summary>The last failure for a person (their source id), "" when none. Kept until that person's next action.</summary>
    public string NoticeFor(string key) => _notices.TryGetValue(key, out var text) ? text : "";
    public bool IsBusy(string key) => _inFlight.Contains(key);
    /// <summary>The switch's last refusal, "" when none; it stays until the next switch press.</summary>
    public string SwitchNotice { get; private set; } = "";
    /// <summary>The names-row button's last refusal, "" when none.</summary>
    public string NamesRowNotice => NoticeFor(NamesRowKey);
    public bool NamesRowBusy => IsBusy(NamesRowKey);

    public static GraphicsRailShotButton ButtonFor(GraphicsShotPerson person) =>
        person.Name.Length == 0 ? GraphicsRailShotButton.FixName
        : person.GuestRowId is null ? GraphicsRailShotButton.None
        : person.LowerThirdOnAir ? GraphicsRailShotButton.Hide : GraphicsRailShotButton.Show;

    public static string ButtonLabel(GraphicsRailShotButton button) => button switch
    {
        GraphicsRailShotButton.Show => "Show name",
        GraphicsRailShotButton.Hide => GraphicsOperateWords.Hide,
        GraphicsRailShotButton.FixName => GraphicsOperateWords.FixName,
        _ => "",
    };

    public static string NamesRowLabel(bool rowUp) => rowUp ? "Hide names" : "Show names";
    /// <summary>Owner defect 2026-12-02: the switch acts on the scene on Program, and a change there takes effect at once.</summary>
    public static string NamesNote(string sceneName) => $"Changes apply to {sceneName} on Program at once.";

    /// <summary>The person's line: the last refusal, else their name state in words (never claims a plate that is not drawn).</summary>
    public static string StateLine(GraphicsShotPerson person, string notice = "") => notice.Length > 0 ? notice : GraphicsShotPeople.StateText(person);

    public static string AutomationName(GraphicsShotPerson person, GraphicsRailShotButton button) =>
        button == GraphicsRailShotButton.None ? person.Name : $"{ButtonLabel(button)}: {(person.Name.Length > 0 ? person.Name : person.SourceId)}";

    /// <summary>True exactly when a cut into the scene enters the Tile names row (the document's answer, never a local flag).</summary>
    public static bool NamesOn(IReadOnlyList<GraphicsPlaylistRow> rows, string sceneId) => sceneId.Length > 0 && TileNamesSceneMigration.Tied(rows, sceneId);

    /// <summary>What the section shows: the people's keys in order and the summary line. Nobody on screen is the summary alone.</summary>
    internal sealed record Shot(IReadOnlyList<string> Keys, string Summary);
    public static Shot Describe(IReadOnlyList<GraphicsShotPerson> people, bool namesOn, bool rowUp) =>
        new([.. people.Select(p => p.SourceId).Distinct(StringComparer.Ordinal)], GraphicsShotPeople.Summary(people, namesOn, rowUp));

    /// <summary>The person's button press: Fix name… asks, Show name / Hide act.</summary>
    public Task PressAsync(GraphicsShotPerson person) => ButtonFor(person) switch
    {
        GraphicsRailShotButton.FixName => FixNameAsync(person),
        GraphicsRailShotButton.None => Task.CompletedTask,
        _ => ShowNameAsync(person),
    };

    private async Task FixNameAsync(GraphicsShotPerson person)
    {
        if (FixName is not { } fix || !_inFlight.Add(person.SourceId)) return;
        try { SetNotice(person.SourceId, ""); await fix(person.SourceId); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { SetNotice(person.SourceId, ex.Message); }
        finally { _inFlight.Remove(person.SourceId); }
    }

    /// <summary>Show name plays that person's lower third in; Hide plays it out. The direction is read from the person as the section last
    /// saw them, and the core decides (a refusal is kept as the person's notice). A second press while one is in flight is ignored.</summary>
    public async Task ShowNameAsync(GraphicsShotPerson person)
    {
        if (person.GuestRowId is not { } rowId) return;
        var action = person.LowerThirdOnAir ? GraphicsPlayoutActions.PlayOut : GraphicsPlayoutActions.PlayIn;
        await RunAsync(person.SourceId, action, [rowId, person.SourceId]);
    }

    /// <summary>Remove cue for the Tile names row (fix round 1, C1): every plate's cue; the first failure is the names row's notice.</summary>
    public async Task RemoveNamesCueAsync(IReadOnlyList<string> ids)
    {
        if (!_inFlight.Add(NamesRowKey)) return;
        try { SetNotice(NamesRowKey, await GraphicsRailCues.RemoveAsync(Invoke, ids)); }
        finally { _inFlight.Remove(NamesRowKey); }
    }

    /// <summary>The Tile names row's Show names / Hide names.</summary>
    public Task ToggleNamesRowAsync(string tileRowId) => RunAsync(NamesRowKey, GraphicsPlayoutActions.RowToggle, [tileRowId]);

    private async Task RunAsync(string key, string action, object?[] args)
    {
        if (Invoke is not { } invoke || !_inFlight.Add(key)) return;
        try
        {
            SetNotice(key, "");
            var result = await invoke(action, args);
            if (!result.Ok) SetNotice(key, result.Error ?? "The action was refused.");
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { SetNotice(key, ex.Message); }
        finally { _inFlight.Remove(key); }
    }

    /// <summary>The names switch: edits the scene's Tile names tie and nothing else. Returns when the save finished; the caller rewrites the
    /// switch from the document afterwards (the snap-back when this was refused).</summary>
    /// <summary>A second press while the first save runs is ignored (the switch is disabled meanwhile and snaps to the document afterwards).</summary>
    public async Task SetNamesAsync(string sceneId, bool on)
    {
        if (SwitchBusy) return;
        SwitchNotice = "";
        if (SetSceneNames is not { } set) { SwitchNotice = "The rail is not attached."; return; }
        SwitchBusy = true;
        try { await set(sceneId, on); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { SwitchNotice = ex.Message.Length > 0 ? ex.Message : "Refused."; }
        finally { SwitchBusy = false; }
    }

    /// <summary>The names switch's save is running.</summary>
    public bool SwitchBusy { get; private set; }

    /// <summary>Enter or Space on a focused person row presses its button (a held key does not repeat).</summary>
    public static bool PressesRow(Windows.System.VirtualKey key, bool wasKeyDown) =>
        !wasKeyDown && key is Windows.System.VirtualKey.Enter or Windows.System.VirtualKey.Space;

    private void SetNotice(string key, string text) { if (text.Length == 0) _notices.Remove(key); else _notices[key] = text; }
}

/// <summary>The rail's FOR THIS SHOT section (Direction A): the people on Program, each with their picture, name, title, an honest state
/// ("steps aside for Headline", "too small", ...) and a one-click Show name / Hide (or Fix name… when they have none); the summary line; this
/// scene's "Participant names" switch with its note; and Show names / Hide names for the Tile names row. Follows Program, never Preview.
/// Rows are keyed by source id and written in place (<see cref="KeyedRows{T}"/>; winui-crash-class-0xc000027b.md: UI thread only, no bound
/// collections, focus survives a refresh, detach on <c>Studio = null</c>). The switch shows the document's tie and nothing local; a refusal
/// snaps it back and says why.</summary>
internal sealed class GraphicsRailShot : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsRailShot), new PropertyMetadata(null, (d, e) => ((GraphicsRailShot)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    internal const string SwitchAutomationId = "RailShotNamesSwitch";

    private readonly GraphicsRailShotBehavior _behavior = new();
    private readonly KeyedRows<PersonRow> _rows;
    private readonly StackPanel _list = new() { Spacing = 4 };
    private readonly TextBlock _summary = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, Tag = "rail-shot-summary" };
    private readonly ToggleSwitch _switch = new() { OnContent = "", OffContent = "", MinWidth = 0, HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock _switchLabel = new() { Text = "Participant names", FontSize = GraphicsRailLook.ControlSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock _note = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap, Tag = "rail-shot-note" };
    private readonly TextBlock _switchReason = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Tag = "rail-shot-switch-reason" };
    private readonly Button _namesRow = GraphicsRailLook.Button("Show names");
    /// <summary>"+N more" / "Show fewer": at most <see cref="VisiblePeople"/> person rows show until it is pressed (fold ruling).</summary>
    private readonly Button _more = GraphicsRailLook.Button("");
    /// <summary>Remove cue on the names line while the Tile names row is cued (fix round 1, C1).</summary>
    private readonly Button _namesRemove = GraphicsRailLook.IconButton("✕");
    private IReadOnlyList<string> _namesCued = [];
    private bool _expanded;
    /// <summary>The host's row menu for the Tile names row on the names line (the rail binds <c>GraphicsPlayoutControl.AttachRowMenu</c>).</summary>
    internal Action<FrameworkElement, Func<string>>? AttachRowMenu { get => _attachRowMenu; set { _attachRowMenu = value; if (value is not null && _switchBox is { } box) AttachNamesMenu?.Invoke(box); } }
    private Action<FrameworkElement, Func<string>>? _attachRowMenu;
    private Action<FrameworkElement>? AttachNamesMenu;
    private Border? _switchBox;
    internal const int VisiblePeople = 3;
    internal const string NoSceneWords = "No scene is on Program, so there is nobody to name. The Participant names switch is off until a scene is on Program.";
    private readonly TextBlock _namesRowReason = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed, Tag = "rail-shot-names-row-reason" };
    private StudioViewModel? _attached;
    private GraphicsWorkspaceLibrary? _library;
    private GraphicsRefusalWatcher? _refusals;
    private IReadOnlyList<GraphicsShotPerson> _people = [];
    private string? _tileRowId;
    private string _sceneId = "";
    private bool _syncing;

    private sealed class PersonRow
    {
        public required string SourceId { get; init; }
        public required Border Frame { get; init; }
        public required GraphicsRailShotPersonHost Host { get; init; }
        public required Image Picture { get; init; }
        public required TextBlock Initial { get; init; }
        public required TextBlock Name { get; init; }
        public required TextBlock Title { get; init; }
        public required TextBlock State { get; init; }
        public required Button Button { get; init; }
        public GraphicsShotPerson Person { get; set; } = null!;
        public string Signature { get; set; } = "";
        public string PictureKey { get; set; } = "";
    }

    public GraphicsRailShot()
    {
        _rows = new KeyedRows<PersonRow>(BuildRow);
        _behavior.FixName = FixNameAsync;
        GraphicsRailLook.TallySwitch(_switch);
        _switch.Tag = SwitchAutomationId;
        AutomationProperties.SetAutomationId(_switch, SwitchAutomationId);
        AutomationProperties.SetName(_switch, "Participant names");
        _switch.Toggled += async (_, _) =>
        {
            if (_syncing || _attached is null || _sceneId.Length == 0) return;
            var on = _switch.IsOn;
            var task = _behavior.SetNamesAsync(_sceneId, on);
            Refresh(); // greys the switch while the save runs (a second flick is ignored)
            try { await task; } finally { Refresh(); } // the document's state, not the click: a refused edit snaps back here
        };
        _namesRow.Tag = "rail-shot-names-row";
        _namesRow.Click += async (_, _) =>
        {
            if (_tileRowId is not { } id) return;
            var task = _behavior.ToggleNamesRowAsync(id);
            Refresh();
            try { await task; } finally { Refresh(); }
        };
        // Fold ruling (fix round 0b): the switch, its label and Show / Hide names share one line; the "changes apply from the next cut" note is
        // the tooltip of the label and the switch (it stays in the tree, collapsed, for automation). Refusals still show under the line.
        _namesRow.MinHeight = 22; _namesRow.Height = 22; _namesRow.Padding = new Thickness(8, 0, 8, 1); _namesRow.FontSize = GraphicsRailLook.SecondarySize; _namesRow.VerticalAlignment = VerticalAlignment.Center;
        _switchLabel.TextWrapping = TextWrapping.NoWrap; _switchLabel.TextTrimming = TextTrimming.CharacterEllipsis;
        _note.Visibility = Visibility.Collapsed;
        var line = new Grid { ColumnSpacing = 8 };
        line.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) }); line.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); line.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        _namesRemove.Tag = "rail-shot-names-remove-cue"; _namesRemove.Width = 24; _namesRemove.MinHeight = 22; _namesRemove.Height = 22; _namesRemove.Visibility = Visibility.Collapsed; _namesRemove.VerticalAlignment = VerticalAlignment.Center;
        ToolTipService.SetToolTip(_namesRemove, GraphicsOperateWords.RemoveCue);
        _namesRemove.Click += async (_, _) => { var task = _behavior.RemoveNamesCueAsync(_namesCued); Refresh(); try { await task; } finally { Refresh(); } };
        line.Children.Add(_switchLabel); Grid.SetColumn(_namesRow, 1); line.Children.Add(_namesRow); Grid.SetColumn(_namesRemove, 2); line.Children.Add(_namesRemove);
        Grid.SetColumn(_switch, 3); line.Children.Add(_switch);
        var switchBox = new Border
        {
            CornerRadius = new CornerRadius(GraphicsRailLook.ControlRadius), BorderThickness = new Thickness(1), BorderBrush = StudioBrushes.Border, Background = StudioBrushes.Surface,
            Padding = new Thickness(GraphicsRailLook.CardPadX, 0, 4, 0), Tag = "rail-shot-switch-box",
            Child = new StackPanel { Children = { line, _note, _switchReason, _namesRowReason } },
        };
        _more.Tag = "rail-shot-more";
        _more.MinHeight = 22; _more.Height = 24; _more.Padding = new Thickness(8, 0, 8, 1); _more.FontSize = GraphicsRailLook.SecondarySize; _more.HorizontalAlignment = HorizontalAlignment.Left;
        _more.Click += (_, _) => { _expanded = !_expanded; Refresh(); };
        var root = new StackPanel { Spacing = 4 };
        // Fold ruling (round 0c): the summary ("Participant names are off for this scene.", "No participant names available for this shot.") is the switch row's
        // tooltip and help text. An undersized tile also gets visible guidance below.
        _summary.Visibility = Visibility.Collapsed;
        root.Children.Add(_summary); root.Children.Add(_list); root.Children.Add(_more); root.Children.Add(switchBox);
        _switchBox = switchBox;
        AttachNamesMenu = target => AttachRowMenu?.Invoke(target, () => _tileRowId ?? "");
        Content = root;
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    internal bool IsAttachedForProbe => _attached is not null;
    internal string SummaryForProbe => _summary.Text;
    internal Border? SwitchBoxForProbe => _switchBox;
    /// <summary>The probe's way to show the section with no Program scene (the view model never lets ActiveSceneId go empty, so the real value cannot be cleared).</summary>
    internal string? SceneIdForProbe { get; set; }
    internal TextBlock SwitchLabelForProbe => _switchLabel;
    internal IReadOnlyList<string> PeopleForProbe => [.. _list.Children.OfType<GraphicsRailShotPersonHost>().Select(b => (string)b.Tag)];

    // ---- lifecycle ----------------------------------------------------------------------------
    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }

    private void Attach()
    {
        if (Studio is null || !IsLoaded || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio;
        _attached.PropertyChanged += OnStudioProperty;
        _attached.GraphicsPersonThumbnailChanged += OnPersonThumbnail;
        _library = _attached.GraphicsLibrary; _library.Changed += OnLibraryChanged;
        _behavior.Invoke = (id, args) => _attached is { } s ? GraphicsPlayoutActions.InvokeFromOperatorAsync(s, XamlRoot, id, args) : Task.FromResult(ControlInvokeResult.Fail("The rail is not attached."));
        _behavior.SetSceneNames = (scene, on) => _attached is { } s ? s.SetSceneNames(scene, on) : Task.CompletedTask;
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, Refresh); _refusals.Attach(_attached.GraphicsPlayout);
        Refresh();
    }

    private void Detach()
    {
        if (_attached is not null)
        {
            _attached.PropertyChanged -= OnStudioProperty;
            _attached.GraphicsPersonThumbnailChanged -= OnPersonThumbnail;
        }
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        _attached = null; _library = null; _refusals?.Detach();
        _behavior.Invoke = null; _behavior.SetSceneNames = null;
        _list.Children.Clear(); _rows.Clear(); _people = []; _tileRowId = null; _sceneId = "";
    }

    private void OnLibraryChanged(object? sender, EventArgs e) => Refresh();
    private void OnPersonThumbnail(string rowId, string sourceId)
    {
        if (_attached is not null && _rows.TryGet(sourceId, out var row)) WritePicture(row);
    }

    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.ActiveSceneId) or nameof(StudioViewModel.GraphicsPlayoutStatus)
            or nameof(StudioViewModel.GraphicsPlayoutBusy)) Refresh();
    }

    // ---- refresh: follows Program, writes in place ----------------------------------------------------
    public void Refresh()
    {
        if (_attached is not { } studio) return;
        var playout = studio.GraphicsPlayout;
        var playlist = playout.Playlist;
        var tileRow = playlist.FirstOrDefault(r => r.Kind == GraphicsPlaylistRow.TileNames);
        _tileRowId = tileRow?.Id;
        var onProgram = studio.GraphicsStrip.OnProgram.Select(i => i.InstanceId).ToHashSet(StringComparer.Ordinal);
        var guestRows = playlist.Where(r => r.Kind == GraphicsPlaylistRow.Guest).Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
        var guests = studio.GraphicsPeopleOnProgram.Where(p => guestRows.Contains(p.RowId)).Select(p => p.Entry).ToArray();
        var tilePeople = tileRow is null ? [] : playout.TilePeople(tileRow.Id);
        _people = GraphicsShotPeople.OnProgram(tilePeople, guests, sourceId => guests.Any(g => g.SourceId == sourceId && onProgram.Contains(GraphicsPlayoutService.InstanceIdFor(g.RowId, sourceId))));

        _sceneId = SceneIdForProbe ?? studio.ActiveSceneId ?? "";
        var sceneName = studio.Scenes.FirstOrDefault(s => s.Id == _sceneId)?.Name ?? _sceneId;
        var namesOn = GraphicsRailShotBehavior.NamesOn(playlist, _sceneId);
        var rowUp = tileRow is not null && playout.ToggleUp(tileRow.Id).Count > 0;
        var shot = GraphicsRailShotBehavior.Describe(_people, namesOn, rowUp);
        // No Program scene: nothing to name and the switch is disabled; the tooltip and help text say why (never a silent grey switch).
        var summaryWords = _sceneId.Length == 0 ? NoSceneWords : shot.Summary;
        Set(_summary, summaryWords);
        _summary.Visibility = rowUp && _people.Any(p => p.TileState == "too-small" && !p.LowerThirdOnAir)
            ? Visibility.Visible : Visibility.Collapsed;
        if (_switchBox is { } box && !Equals(ToolTipService.GetToolTip(box), summaryWords)) { ToolTipService.SetToolTip(box, summaryWords); AutomationProperties.SetHelpText(box, summaryWords); }

        // Rows: keyed by source id, inserted / removed / moved in place; a person who stayed is the same element.
        var sync = _rows.Sync(shot.Keys);
        foreach (var gone in sync.Removed) { var el = _list.Children.OfType<GraphicsRailShotPersonHost>().FirstOrDefault(b => (string)b.Tag == gone); if (el is not null) _list.Children.Remove(el); }
        var focused = XamlRoot is null ? null : Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(XamlRoot) as UIElement;
        for (var index = 0; index < sync.Rows.Count; index++)
        {
            var row = sync.Rows[index];
            var at = _list.Children.IndexOf(row.Host);
            if (at < 0) _list.Children.Insert(Math.Min(index, _list.Children.Count), row.Host);
            else if (at != index) _list.Children.Move((uint)at, (uint)Math.Min(index, _list.Children.Count - 1));
            WriteRow(row, _people.First(p => p.SourceId == row.SourceId));
        }
        if (focused is not null && focused.FocusState == FocusState.Unfocused && _rows.All.Any(r => ReferenceEquals(r.Button, focused) || ReferenceEquals(r.Host, focused))) focused.Focus(FocusState.Programmatic);
        _list.Visibility = sync.Rows.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        if (sync.Rows.Count <= VisiblePeople) _expanded = false;
        for (var index = 0; index < sync.Rows.Count; index++)
        {
            var wantRow = _expanded || index < VisiblePeople ? Visibility.Visible : Visibility.Collapsed;
            if (sync.Rows[index].Host.Visibility != wantRow) sync.Rows[index].Host.Visibility = wantRow;
        }
        var hidden = sync.Rows.Count - VisiblePeople;
        _more.Visibility = hidden > 0 ? Visibility.Visible : Visibility.Collapsed;
        var moreLabel = _expanded ? "Show fewer" : $"+{hidden} more";
        if (_more.Content as string != moreLabel) { _more.Content = moreLabel; AutomationProperties.SetName(_more, _expanded ? "Show fewer people" : $"Show {hidden} more people on the shot"); }

        // The switch reads the document; a refusal's reason sits under it.
        _syncing = true;
        try { if (_switch.IsOn != namesOn) _switch.IsOn = namesOn; }
        finally { _syncing = false; }
        _switch.IsEnabled = _sceneId.Length > 0 && !_behavior.SwitchBusy;
        Set(_note, GraphicsRailShotBehavior.NamesNote(sceneName));
        var tip = _sceneId.Length == 0 ? NoSceneWords : "Participant names. " + _note.Text;
        if (!Equals(ToolTipService.GetToolTip(_switch), tip)) { ToolTipService.SetToolTip(_switch, tip); ToolTipService.SetToolTip(_switchLabel, tip); AutomationProperties.SetHelpText(_switch, _note.Text); }
        SetReason(_switchReason, _behavior.SwitchNotice);

        // Show names / Hide names: only when the row exists to toggle; the label says what the press does.
        _namesRow.Visibility = tileRow is null ? Visibility.Collapsed : Visibility.Visible;
        var label = GraphicsRailShotBehavior.NamesRowLabel(rowUp);
        if (_namesRow.Content as string != label) _namesRow.Content = label;
        _namesRow.IsEnabled = !_behavior.NamesRowBusy;
        // A cued Tile names row: green names line and its Remove cue, with the tile's automation name (fix round 1, C1).
        _namesCued = tileRow is null ? [] : GraphicsRailCues.CuedIds(studio.GraphicsStrip, tileRow.Id);
        var namesCued = _namesCued.Count > 0;
        if (_namesRemove.Visibility != (namesCued ? Visibility.Visible : Visibility.Collapsed)) _namesRemove.Visibility = namesCued ? Visibility.Visible : Visibility.Collapsed;
        _namesRemove.IsEnabled = namesCued && !_behavior.NamesRowBusy;
        if (tileRow is not null) AutomationProperties.SetName(_namesRemove, GraphicsRailCues.RemoveName(tileRow));
        if (_switchBox is { } cuedBox) { var edge = namesCued ? StudioBrushes.Preview : StudioBrushes.Border; if (!ReferenceEquals(cuedBox.BorderBrush, edge)) cuedBox.BorderBrush = edge; }
        AutomationProperties.SetName(_namesRow, label + " (Tile names)");
        // The press's own failure, else the core's refusal of the row verbatim (a Show from a hotkey or Companion refused for the same reason).
        SetReason(_namesRowReason, _behavior.NamesRowNotice is { Length: > 0 } notice ? notice : tileRow is null ? "" : playout.Refusal(tileRow.Id) ?? "");
    }

    /// <summary>One person as one line of about 32 px (fold ruling, fix round 0b): an initial badge (or their picture), the name, then a state word
    /// or the action button on the right. Title and the full state are the row's tooltip and automation name.</summary>
    private PersonRow BuildRow(string sourceId)
    {
        var picture = new Image { Stretch = Stretch.UniformToFill, Tag = "rail-shot-picture" };
        var initial = new TextBlock { FontSize = GraphicsRailLook.SecondarySize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center, IsHitTestVisible = false };
        var well = new Grid { Width = 22, Height = 22, Background = StudioBrushes.SurfaceRaised, VerticalAlignment = VerticalAlignment.Center, CornerRadius = new CornerRadius(11) };
        well.Children.Add(initial); well.Children.Add(picture);
        var name = new TextBlock { FontSize = GraphicsRailLook.ControlSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        var title = GraphicsRailLook.Secondary(""); title.Visibility = Visibility.Collapsed;   // kept for the tooltip, not drawn on the one-line row
        var state = new TextBlock { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis, MaxWidth = 130, VerticalAlignment = VerticalAlignment.Center };
        var button = GraphicsRailLook.Button("");
        button.Tag = "rail-shot-button"; button.VerticalAlignment = VerticalAlignment.Center;
        button.MinHeight = 22; button.Height = 22; button.Padding = new Thickness(8, 0, 8, 1); button.FontSize = GraphicsRailLook.SecondarySize;
        button.IsTabStop = false;   // the row is the one keyboard stop (Enter / Space press this button); the mouse still clicks it
        var grid = new Grid { ColumnSpacing = 8 };
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.Children.Add(well); Grid.SetColumn(name, 1); grid.Children.Add(name);
        Grid.SetColumn(state, 2); grid.Children.Add(state); Grid.SetColumn(button, 3); grid.Children.Add(button);
        var frame = new Border
        {
            Tag = sourceId, Child = grid, CornerRadius = new CornerRadius(GraphicsRailLook.ControlRadius), BorderThickness = new Thickness(1), BorderBrush = StudioBrushes.Border,
            Background = StudioBrushes.Surface, Padding = new Thickness(6, 4, 6, 4), MinHeight = 32,
        };
        var host = new GraphicsRailShotPersonHost { Content = frame, Tag = sourceId };
        AutomationProperties.SetAutomationId(host, "rail-shot-" + sourceId);
        var row = new PersonRow { SourceId = sourceId, Frame = frame, Host = host, Picture = picture, Initial = initial, Name = name, Title = title, State = state, Button = button };
        async Task Press()
        {
            if (!row.Button.IsEnabled || row.Button.Visibility != Visibility.Visible) return;
            var task = _behavior.PressAsync(row.Person);
            Refresh(); // greys the button while the action is in flight
            try { await task; } finally { Refresh(); }
        }
        button.Click += async (_, _) => await Press();
        host.Press = Press;
        return row;
    }

    private void WriteRow(PersonRow row, GraphicsShotPerson person)
    {
        row.Person = person;
        var button = GraphicsRailShotBehavior.ButtonFor(person);
        var notice = _behavior.NoticeFor(person.SourceId);
        var state = GraphicsRailShotBehavior.StateLine(person, notice);
        var signature = string.Join('\u001f', person.Name, person.Title, state, button, notice.Length > 0, _behavior.IsBusy(person.SourceId));
        if (signature != row.Signature)
        {
            row.Signature = signature;
            var display = person.Name.Length > 0 ? person.Name : person.SourceId;
            Set(row.Name, display);
            row.Name.Foreground = person.Name.Length > 0 ? StudioBrushes.Text : StudioBrushes.Muted;
            Set(row.Title, person.Title); row.Title.Visibility = person.Title.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            Set(row.Initial, display.Length > 0 ? display[..1].ToUpperInvariant() : "");
            Set(row.State, state);
            row.State.Foreground = notice.Length > 0 ? StudioBrushes.Pending : StudioBrushes.Muted;
            // One line: the action button when there is one, else the state word; a refusal always shows (amber) beside the button.
            row.State.Visibility = button == GraphicsRailShotButton.None || notice.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            ToolTipService.SetToolTip(row.Frame, string.Join(" · ", new[] { display, person.Title, state }.Where(t => t.Length > 0)));
            row.Button.Visibility = button == GraphicsRailShotButton.None ? Visibility.Collapsed : Visibility.Visible;
            var label = GraphicsRailShotBehavior.ButtonLabel(button);
            if (row.Button.Content as string != label) row.Button.Content = label;
            row.Button.IsEnabled = !_behavior.IsBusy(person.SourceId);
            AutomationProperties.SetName(row.Button, GraphicsRailShotBehavior.AutomationName(person, button));
            AutomationProperties.SetName(row.Host, display + ", " + state);
        }
        WritePicture(row);
    }

    /// <summary>The person's own picture when the thumbnail service has one; otherwise the initial stands (an honest placeholder, never a
    /// borrowed picture).</summary>
    private void WritePicture(PersonRow row)
    {
        if (_attached?.GraphicsThumbnails is not { } thumbnails || row.Person.GuestRowId is not { } rowId) return;
        var key = thumbnails.PersonKeyOf(rowId, row.SourceId);
        if (key is null || key == row.PictureKey) return;
        var png = thumbnails.PersonBytes(rowId, row.SourceId);
        if (png is null) return;
        _ = LoadAsync();

        async Task LoadAsync()
        {
            try
            {
                var bitmap = await GraphicsThumbnailImageCache.Shared.GetAsync("person:" + key, png);
                if (bitmap is null || _attached is null || !_rows.TryGet(row.SourceId, out var live) || !ReferenceEquals(live, row)) return;
                row.Picture.Source = bitmap; row.PictureKey = key; row.Initial.Text = "";
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { /* undecodable: the initial stays */ }
        }
    }

    private async Task FixNameAsync(string sourceId)
    {
        if (_attached is not { } studio) return;
        await TileNameFix.AskAsync(studio, XamlRoot, sourceId, studio.TileNameCurrent(sourceId));
        Refresh();
    }

    private static void Set(TextBlock block, string text) { if (block.Text != text) block.Text = text; }
    private static void SetReason(TextBlock block, string text)
    {
        Set(block, text);
        var wanted = text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (block.Visibility != wanted) block.Visibility = wanted;
    }
}

/// <summary>A FOR THIS SHOT person row as one keyboard stop (carry-over from 4.7): Enter or Space presses the row's button (Show name / Hide /
/// Fix name…), a held key does not repeat, and UI Automation's Invoke does the same, so screen readers and automation can drive it (the
/// owner rules out synthetic input). Its name is the person's name and state (set by the section).</summary>
internal sealed class GraphicsRailShotPersonHost : UserControl
{
    public Func<Task>? Press { get; set; }
    public GraphicsRailShotPersonHost() { IsTabStop = true; UseSystemFocusVisuals = true; KeyDown += OnKeyDown; }

    private void OnKeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs e)
    {
        if (e.OriginalSource is not GraphicsRailShotPersonHost) return; // Enter / Space on the inner button belong to that button
        if (!GraphicsRailShotBehavior.PressesRow(e.Key, e.KeyStatus.WasKeyDown)) { if (e.Key is Windows.System.VirtualKey.Enter or Windows.System.VirtualKey.Space) e.Handled = true; return; }
        e.Handled = true;
        _ = Press?.Invoke();
    }

    internal Task InvokeForAutomation() => Press?.Invoke() ?? Task.CompletedTask;
    protected override Microsoft.UI.Xaml.Automation.Peers.AutomationPeer OnCreateAutomationPeer() => new GraphicsRailShotPersonPeer(this);
}

internal sealed class GraphicsRailShotPersonPeer(GraphicsRailShotPersonHost host) : Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer(host),
    Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider
{
    protected override Microsoft.UI.Xaml.Automation.Peers.AutomationControlType GetAutomationControlTypeCore() => Microsoft.UI.Xaml.Automation.Peers.AutomationControlType.Button;
    protected override string GetClassNameCore() => nameof(GraphicsRailShotPersonHost);
    protected override object GetPatternCore(Microsoft.UI.Xaml.Automation.Peers.PatternInterface pattern) =>
        pattern == Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke ? this : base.GetPatternCore(pattern);
    public void Invoke() => _ = host.InvokeForAutomation();
}
