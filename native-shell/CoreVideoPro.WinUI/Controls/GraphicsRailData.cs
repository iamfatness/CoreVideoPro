using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Controls;

/// <summary>What the shared data builders need from their host (the rail's DATA cards or the old rail's <see cref="GraphicsPlayoutControl"/>):
/// the live Studio (null once detached), where a result line goes, the row-text flush that must precede a publish (returns null when the text is
/// saved, else the reason it is not; unset means Publish refuses, never publishes stale text), and a refresh.</summary>
internal sealed record GraphicsRailDataHost(Func<StudioViewModel?> Studio, Action<string> Status, Func<Task<string?>>? FlushRowText, Action Refresh);

/// <summary>The DATA cards' behaviour without any XAML (so it runs headless in tests): the words, the enabled rules and the operator-path
/// calls. The old rail and the new cards share every one of these, so they cannot disagree.</summary>
internal sealed class GraphicsRailDataBehavior
{
    internal const string QuestionQueueHeader = "Question approval";
    public static readonly (string Label, string Action)[] CountdownActions = [("Start", "start"), ("Stop", "pause"), ("Reset", "reset")];

    /// <summary>Runs an action id with its args on the operator path (the host binds <c>InvokeFromOperatorAsync(studio, root, ...)</c>).</summary>
    public Func<string, object?[], Task<ControlInvokeResult>>? Invoke { get; set; }

    public Task<ControlInvokeResult> ToggleAsync(string rowId) => Run(GraphicsPlayoutActions.RowToggle, rowId);
    public Task<ControlInvokeResult> UpdateAsync(string rowId) => Run(GraphicsPlayoutActions.RowUpdate, rowId);
    public Task<ControlInvokeResult> ClockAsync(string rowId, string action) => Run(GraphicsPlayoutActions.PlaylistClock, rowId, action);
    /// <summary>The row's operator cue ids (fix round 1, C1); the host binds <see cref="GraphicsRailCues.CuedIds"/>.</summary>
    public Func<string, IReadOnlyList<string>>? CuedInstanceIds { get; set; }
    public async Task<ControlInvokeResult> RemoveCueAsync(string rowId) =>
        await GraphicsRailCues.RemoveAsync(Invoke, CuedInstanceIds?.Invoke(rowId) ?? []) is { Length: > 0 } failure ? ControlInvokeResult.Fail(failure) : ControlInvokeResult.Success;
    private async Task<ControlInvokeResult> Run(string actionId, params object?[] args) =>
        Invoke is { } invoke ? await invoke(actionId, args) : ControlInvokeResult.Fail("The rail is not attached.");

    /// <summary>The DATA card's crawl line. The core's warning reads in words (<see cref="GraphicsCoreReasons.Describe"/>), never a raw code
    /// such as an on-air crawl's refused resize (final fix round 2).</summary>
    internal static string CrawlNote(string playback, string? playing, string? pending, string preparation, string warning) =>
        $"Crawl {playback} · Program data {playing ?? "unknown"}" + (pending is not null ? $" · pending {pending} ({preparation})" : "") +
        (warning.Length > 0 ? $" · {GraphicsCoreReasons.Describe(warning)}" : "");

    internal const string NoFlushReason = "Publish refused: this rail cannot save the row's pending text first, so it would publish stale text.";

    /// <summary>Runs the host's row-text flush before a publish or a stage. Null = go ahead; else the reason to show. No flush wired is a refusal,
    /// a failed flush is a refusal with its message; neither lets stale text through.</summary>
    public static async Task<string?> FlushRefusalAsync(Func<Task<string?>>? flush)
    {
        if (flush is null) return NoFlushReason;
        try { return await flush(); }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return "Publish refused: the row text could not be saved. " + ex.Message; }
    }

    /// <summary>Runs one operator-path call and returns the line to show: "" on success, else the core's error, else "Refused."; any failure but
    /// out-of-memory becomes its message.</summary>
    public static async Task<string> RunAsync(Func<Task<ControlInvokeResult>> action)
    {
        try
        {
            var result = await action();
            return result.Ok ? "" : result.Error ?? "Refused.";
        }
        catch (Exception ex) when (ex is not OutOfMemoryException) { return ex.Message.Length > 0 ? ex.Message : "Refused."; }
    }

    /// <summary>The status-line suffix naming how many inputs show a registered Mukana name (#1425); empty when none.</summary>
    public static string NamesSuffix(int count) => count > 0 ? $" · names for {count} inputs" : "";

    /// <summary>The Q&amp;A queue header. The count is the shell's: Mukana reports one question up, never a queue length.</summary>
    public static string QueueHeader(GraphicsFeedQuestion? next) => QuestionQueueHeader + (next is null ? " · none waiting" : " · 1 waiting");

    /// <summary>Pause needs a playing crawl, Resume a paused one, Restart always.</summary>
    public static bool CrawlEnabled(string action, string playback) => action == "restart" || (action == "pause" ? playback == "playing" : playback == "paused");

    /// <summary>The countdown readout: the core's text and state, else the configured length before the first start.</summary>
    public static string CountdownReadout(NativeGraphicsInstance? instance, NativeGraphicsClockConfiguration settings) =>
        instance?.Clock is { } clock ? $"{clock.Text} · {clock.State}" : $"{settings.DurationSeconds / 60}:{settings.DurationSeconds % 60:D2} · ready";

    /// <summary>The countdown buttons act on a cued instance with nothing in flight.</summary>
    public static bool CountdownEnabled(NativeGraphicsInstance? instance, bool pending) => !pending;

    /// <summary>Which rows get a DATA card, in playlist order.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> CardRows(IEnumerable<GraphicsPlaylistRow> rows) =>
        [.. rows.Where(row => GraphicsRailSections.SectionOf(row) == GraphicsRailSection.Data)];
}

/// <summary>The DATA section's cards (Direction A): Q&amp;A queue with its waiting count, Load / Publish data and the crawl transport, the
/// countdown transport, each with Show / Hide and the amber Update. The data UI is the old rail's, moved here: <see cref="QuestionQueue"/> and
/// <see cref="DataActions"/> are the one implementation both rails call. Header text is written in place; a card body is replaced only
/// when its content signature changes (winui-crash-class-0xc000027b.md: UI thread only, no per-tick rebuild), and everything detaches on
/// <c>Studio = null</c>.</summary>
internal sealed partial class GraphicsRailData : UserControl
{
    public static readonly DependencyProperty StudioProperty = DependencyProperty.Register(nameof(Studio), typeof(StudioViewModel),
        typeof(GraphicsRailData), new PropertyMetadata(null, (d, e) => ((GraphicsRailData)d).OnStudioChanged(e.NewValue)));
    public StudioViewModel? Studio { get => (StudioViewModel?)GetValue(StudioProperty); set => SetValue(StudioProperty, value); }

    private static bool _questionQueueExpanded;   // collapsed by default: the header carries the "N waiting" count
    private readonly StackPanel _cards = new() { Spacing = GraphicsRailLook.CardGap };
    private readonly TextBlock _status = new() { FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Pending, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
    private readonly GraphicsRailDataBehavior _behavior = new();
    private readonly Dictionary<string, Card> _byRow = [];
    private StudioViewModel? _attached;
    private GraphicsWorkspaceLibrary? _library;
    private GraphicsRefusalWatcher? _refusals;
    private string _structure = "";

    private sealed class Card
    {
        public Border Frame = null!; public StackPanel Body = null!;
        public TextBlock Name = null!, State = null!;
        public Button Toggle = null!, Update = null!, Remove = null!;
        public List<Button> ClockChips = []; public TextBlock? ClockReadout; public TextBlock? ScoreReadout;
        /// <summary>The Q&amp;A row's local queue (Task 8.3, no Mukana source); built on first need and kept, so typed text survives refreshes.</summary>
        public LocalQuestionsView? Local;
        public string BodySignature = "";
    }

    public GraphicsRailData()
    {
        var root = new StackPanel { Spacing = GraphicsRailLook.CardGap };
        root.Children.Add(_cards); root.Children.Add(_status);
        Content = root;
        Loaded += (_, _) => Attach(); Unloaded += (_, _) => Detach();
    }

    internal bool IsAttachedForProbe => _attached is not null;

    /// <summary>The host's row-text flush (null = text saved, else the reason it was not). 4.9 must set it to the rail EDIT's flush; unset, Publish and Load refuse.</summary>
    public Func<Task<string?>>? FlushRowText { get; set; }
    /// <summary>The host's row menu (the rail binds <c>GraphicsPlayoutControl.AttachRowMenu</c>).</summary>
    internal Action<FrameworkElement, Func<string>>? AttachRowMenu { get; set; }

    private GraphicsRailDataHost Host => new(() => _attached, text => SetStatus(text), FlushRowText, Refresh);
    private void SetStatus(string text) { if (_status.Text != text) _status.Text = text; _status.Visibility = text.Length == 0 ? Visibility.Collapsed : Visibility.Visible; }

    private void OnStudioChanged(object? studio) { if (studio is null) Detach(); else Attach(); }

    private void Attach()
    {
        if (Studio is null || ReferenceEquals(_attached, Studio)) return;
        Detach(); _attached = Studio;
        _behavior.Invoke = (id, args) => _attached is { } s ? GraphicsPlayoutActions.InvokeFromOperatorAsync(s, XamlRoot, id, args) : Task.FromResult(ControlInvokeResult.Fail("The rail is not attached."));
        _behavior.CuedInstanceIds = rowId => _attached is { } st ? GraphicsRailCues.CuedIds(st.GraphicsStrip, rowId) : [];
        _attached.PropertyChanged += OnStudioProperty;
        _library = _attached.GraphicsLibrary; _library.Changed += OnLibraryChanged;
        _refusals ??= new GraphicsRefusalWatcher(DispatcherQueue, Refresh); _refusals.Attach(_attached.GraphicsPlayout);
        Refresh();
    }

    private void Detach()
    {
        if (_attached is not null) _attached.PropertyChanged -= OnStudioProperty;
        if (_library is not null) _library.Changed -= OnLibraryChanged;
        _attached = null; _library = null; _refusals?.Detach(); _behavior.Invoke = null; _behavior.CuedInstanceIds = null;
        _cards.Children.Clear(); _byRow.Clear(); _structure = "";
    }

    private void OnLibraryChanged(object? sender, EventArgs e) => Refresh();
    private void OnStudioProperty(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(StudioViewModel.GraphicsStrip) or nameof(StudioViewModel.GraphicsPlayoutStatus) or nameof(StudioViewModel.GraphicsPlayoutBusy)) Refresh();
    }

    public void Refresh()
    {
        if (_attached is not { } studio || _library is not { } library) return;
        var playout = studio.GraphicsPlayout;
        var rows = GraphicsRailDataBehavior.CardRows(playout.Playlist);
        var structure = string.Join("|", rows.Select(r => $"{r.Id}:{r.Kind}:{r.Feed}:{r.Clock?.Mode}:{r.DataBinding is not null}:{GraphicsPlayoutService.IsScoreboard(r)}"));
        if (structure != _structure)
        {
            _cards.Children.Clear(); _byRow.Clear();
            foreach (var row in rows) { var card = Build(row); _byRow[row.Id] = card; _cards.Children.Add(card.Frame); }
            _structure = structure;
        }
        var state = studio.GraphicsWorkspace.State;
        foreach (var row in rows)
        {
            var card = _byRow[row.Id];
            var tally = GraphicsRailSections.TallyOf(playout, state, row, DateTimeOffset.UtcNow);
            WriteHeader(card, row, tally);
            // Remove cue beside Show while the row is cued (green), with the tile's automation name (fix round 1, C1).
            var removable = tally.Kind == GraphicsTileTallyKind.Cued && GraphicsRailCues.CuedIds(studio.GraphicsStrip, row.Id).Count > 0;
            var wantRemove = removable ? Visibility.Visible : Visibility.Collapsed;
            if (card.Remove.Visibility != wantRemove) card.Remove.Visibility = wantRemove;
            card.Remove.IsEnabled = removable && !tally.Pending;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(card.Remove, GraphicsRailCues.RemoveName(row));
            WriteBody(card, row, studio, library, state);
        }
    }

    private Card Build(GraphicsPlaylistRow row)
    {
        var card = new Card();
        card.Name = new TextBlock { FontSize = GraphicsRailLook.TileNameSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        card.State = new TextBlock { FontSize = GraphicsRailLook.TileStateSize, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis };
        card.Toggle = GraphicsRailLook.Button("Show"); card.Toggle.Tag = "rail-data-toggle";
        card.Toggle.Click += async (_, _) => await Run(() => _behavior.ToggleAsync(row.Id));
        card.Update = GraphicsRailLook.Fill(GraphicsRailLook.Button(GraphicsOperateWords.Update), StudioBrushes.Pending); card.Update.Tag = "rail-data-update";
        card.Update.Click += async (_, _) => await Run(() => _behavior.UpdateAsync(row.Id));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(card.Update, "Update on air: " + row.Name);
        card.Remove = GraphicsRailLook.IconButton("✕"); card.Remove.Tag = "rail-data-remove-cue"; card.Remove.Visibility = Visibility.Collapsed;
        ToolTipService.SetToolTip(card.Remove, GraphicsOperateWords.RemoveCue);
        card.Remove.Click += async (_, _) => { card.Remove.IsEnabled = false; await Run(() => _behavior.RemoveCueAsync(row.Id)); };   // one remove per click
        var head = new Grid { ColumnSpacing = 6 };
        head.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        head.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); head.ColumnDefinitions.Add(new() { Width = GridLength.Auto }); head.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        var text = new StackPanel(); text.Children.Add(card.Name); text.Children.Add(card.State);
        head.Children.Add(text);
        Grid.SetColumn(card.Update, 1); head.Children.Add(card.Update);
        Grid.SetColumn(card.Remove, 2); head.Children.Add(card.Remove);
        Grid.SetColumn(card.Toggle, 3); head.Children.Add(card.Toggle);
        card.Body = new StackPanel { Spacing = 6, Margin = new Thickness(0, 6, 0, 0), Tag = "rail-data-body" };
        var inner = new StackPanel(); inner.Children.Add(head); inner.Children.Add(card.Body);
        card.Frame = new Border { CornerRadius = new CornerRadius(GraphicsRailLook.TileRadius), BorderThickness = new Thickness(GraphicsRailLook.TileTallyThickness), Background = StudioBrushes.Surface, Padding = new Thickness(GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY, GraphicsRailLook.CardPadX, GraphicsRailLook.CardPadY), Child = inner, Tag = "rail-data-card" };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(card.Frame, "rail-data-" + row.Id);
        AttachRowMenu?.Invoke(card.Frame, () => row.Id);
        if (GraphicsPlayoutService.IsScoreboard(row)) AddScoreControls(card, row);
        if (row.Clock is { Mode: "countdown" })
        {
            var transport = new StackPanel { Spacing = 6, Tag = "rail-data-countdown" };
            card.ClockReadout = new TextBlock { FontSize = 12, FontFamily = StudioBrushes.Mono, Foreground = StudioBrushes.Muted };
            transport.Children.Add(card.ClockReadout);
            var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
            foreach (var (label, action) in GraphicsRailDataBehavior.CountdownActions)
            {
                var chip = GraphicsRailLook.Button(label); chip.IsEnabled = false;
                chip.Click += async (_, _) => await Run(() => _behavior.ClockAsync(row.Id, action));
                buttons.Children.Add(chip); card.ClockChips.Add(chip);
            }
            transport.Children.Add(buttons);
            card.Body.Children.Add(transport);
        }
        return card;
    }

    private void AddScoreControls(Card card, GraphicsPlaylistRow row)
    {
        var panel = new StackPanel { Spacing = 4, Tag = "rail-data-score" };
        card.ScoreReadout = new TextBlock { FontSize = 16, FontFamily = StudioBrushes.Mono, TextWrapping = TextWrapping.Wrap };
        panel.Children.Add(card.ScoreReadout);
        var template = _library?.Document.Designs.FirstOrDefault(d => d.TemplateId == row.TemplateId);
        var sport = template is not null && template.Definition.TryGetProperty("metadata", out var metadata) && metadata.ValueKind == System.Text.Json.JsonValueKind.Object && metadata.TryGetProperty("sport", out var value) && value.ValueKind == System.Text.Json.JsonValueKind.String ? value.GetString() : null;
        int[] steps = sport switch { "Basketball" => [-1, 1, 2, 3], "Football" => [-1, 1, 2, 3, 6], _ => [-1, 1] };
        foreach (var (home, label) in new[] { (true, "Home"), (false, "Away") }) {
            var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
            line.Children.Add(new TextBlock { Text = label, Width = 40, VerticalAlignment = VerticalAlignment.Center });
            foreach (var delta in steps) {
                var button = GraphicsRailLook.Button(delta < 0 ? "−1" : $"+{delta}");
                button.MinWidth = 30; button.Padding = new Thickness(4, 2, 4, 2);
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, $"{row.Name} {label} {(delta < 0 ? "subtract" : "add")} {Math.Abs(delta)}");
                button.Click += async (_, _) => {
                    if (_attached is not { } studio) return;
                    await Run(async () => {
                        var result = await studio.GraphicsPlayout.StepScoreAsync(row.Id, home, delta);
                        return result.Accepted ? ControlInvokeResult.Success : ControlInvokeResult.Fail(result.Reason);
                    });
                };
                line.Children.Add(button);
            }
            panel.Children.Add(line);
        }
        var correct = GraphicsRailLook.Button("Edit score and period…");
        correct.HorizontalAlignment = HorizontalAlignment.Left;
        correct.Click += async (_, _) => {
            if (_attached is not { } studio || studio.GraphicsPlayout.Playlist.FirstOrDefault(r => r.Id == row.Id) is not { } current) return;
            NumberBox Score(string key, string label) => new() { Header = label, Minimum = 0, Maximum = 999,
                Value = int.TryParse(GraphicsRowFields.Text(current, key), out var n) ? n : 0 };
            var home = Score("score-a", "Home score"); var away = Score("score-b", "Away score");
            var period = new TextBox { Header = "Period", Text = GraphicsRowFields.Text(current, "period"), MaxLength = 8 };
            var form = new StackPanel { Spacing = 8 };
            form.Children.Add(home); form.Children.Add(away); form.Children.Add(period);
            var dialog = new ContentDialog { XamlRoot = XamlRoot, Title = "Edit score and period", Content = form, PrimaryButtonText = "Apply", CloseButtonText = "Cancel" };
            void Validate() => dialog.IsPrimaryButtonEnabled = double.IsFinite(home.Value) && home.Value == Math.Truncate(home.Value) &&
                double.IsFinite(away.Value) && away.Value == Math.Truncate(away.Value) && period.Text.Trim().Length > 0;
            home.ValueChanged += (_, _) => Validate(); away.ValueChanged += (_, _) => Validate(); period.TextChanged += (_, _) => Validate();
            if (await dialog.ShowAsync() == ContentDialogResult.Primary && _behavior.Invoke is { } invoke)
                await Run(() => invoke("graphics.scoreboard.set", [row.Id, (int)home.Value, (int)away.Value, period.Text.Trim()]));
        };
        panel.Children.Add(correct);
        card.Body.Children.Add(panel);
    }

    /// <summary>A refusal names its reason; a result with no error clears the line.</summary>
    private async Task Run(Func<Task<ControlInvokeResult>> action)
    {
        SetStatus(await GraphicsRailDataBehavior.RunAsync(action));
        Refresh();
    }

    private static void WriteHeader(Card card, GraphicsPlaylistRow row, GraphicsTileTally tally)
    {
        var name = row.Hotkey.Length > 0 ? $"{row.Name}  ·  {row.Hotkey}" : row.Name;
        if (card.Name.Text != name) card.Name.Text = name;
        var line = GraphicsRailTileBehavior.StateLine(tally, "");
        if (card.State.Text != line) card.State.Text = line;
        card.State.Foreground = tally.Refusal.Length > 0 ? StudioBrushes.Pending : tally.Kind == GraphicsTileTallyKind.OnAir ? StudioBrushes.AirText : StudioBrushes.Muted;
        var up = tally.Kind is GraphicsTileTallyKind.OnAir or GraphicsTileTallyKind.Held;
        var verb = up ? "Hide" : "Show";
        if (!Equals(card.Toggle.Content, verb)) { card.Toggle.Content = verb; Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(card.Toggle, verb + " " + row.Name); }
        var update = tally.Changed ? Visibility.Visible : Visibility.Collapsed;
        if (card.Update.Visibility != update) card.Update.Visibility = update;
        card.Toggle.IsEnabled = card.Update.IsEnabled = !tally.Pending;
        var border = GraphicsRailLook.TallyBorder(tally.Kind);
        if (!ReferenceEquals(card.Frame.BorderBrush, border)) card.Frame.BorderBrush = border;
        var auto = GraphicsRailTileBehavior.AutomationName(row, tally, row.Hotkey);
        if (Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(card.Frame) != auto) Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(card.Frame, auto);
    }

    private void WriteBody(Card card, GraphicsPlaylistRow row, StudioViewModel studio, GraphicsWorkspaceLibrary library, NativeGraphicsState? state)
    {
        var playout = studio.GraphicsPlayout;
        if (card.ScoreReadout is { } scores) {
            var line = $"{GraphicsRowFields.Text(row, "team-a")}  {GraphicsRowFields.Text(row, "score-a")}   –   {GraphicsRowFields.Text(row, "score-b")}  {GraphicsRowFields.Text(row, "team-b")}   ·   {GraphicsRowFields.Text(row, "period")}";
            if (scores.Text != line) scores.Text = line;
        }
        if (card.ClockReadout is { } readout && row.Clock is { } settings)
        {
            var id = GraphicsPlayoutService.InstanceIdFor(row.Id, "");
            var instance = state?.Instances.FirstOrDefault(i => i.InstanceId == id);
            var text = GraphicsRailDataBehavior.CountdownReadout(instance, settings);
            if (readout.Text != text) readout.Text = text;
            var enabled = GraphicsRailDataBehavior.CountdownEnabled(instance, playout.IsPending(id));
            foreach (var chip in card.ClockChips) if (chip.IsEnabled != enabled) chip.IsEnabled = enabled;
        }
        string signature;
        // Task 8.3: a connected Mukana source keeps the approval queue and its signature; without one the row shows its local queue.
        var feed = studio.UsesQuestionFeed;
        if (row.Feed == GraphicsPlaylistRow.QuestionFeed)
            signature = GraphicsRailQuestions.BodySignature(row, feed, playout.NextQuestion, playout.ApprovedQuestions) + "|" + studio.MukanaQuestions.Status;
        else if (row.DataBinding is { } b)
        {
            var source = library.Document.DataSources.FirstOrDefault(s => s.Id == b.SourceId);
            var crawl = playout.CrawlOnProgram(row.Id); var data = playout.DataOnProgram(row.Id);
            signature = $"d|{b.Revision}|{b.LiveFollow}|{source?.Revision}|{crawl?.CrawlPlayback}|{crawl?.CrawlPendingRevision}|{crawl?.Preparation}|{crawl?.Warning}|{data?.ProgramRevision}|{data?.Revision}|{data?.Preparation}";
        }
        else return;
        if (signature == card.BodySignature) return;
        card.BodySignature = signature;
        foreach (var child in card.Body.Children.Where(c => c is not FrameworkElement { Tag: "rail-data-countdown" or "rail-data-score" }).ToArray()) card.Body.Children.Remove(child);
        if (row.Feed == GraphicsPlaylistRow.QuestionFeed) card.Body.Children.Add(MukanaConnection(studio));
        if (GraphicsRailQuestions.UsesLocalQueue(row, feed))
        {
            card.Local ??= new LocalQuestionsView(Host, row);
            card.Local.Update(row);
            card.Body.Children.Add(card.Local.Root);
        }
        else if (row.Feed == GraphicsPlaylistRow.QuestionFeed) card.Body.Children.Add(QuestionQueue(Host, row, () => _questionQueueExpanded, open => _questionQueueExpanded = open));
        else if (row.DataBinding is { } binding) card.Body.Children.Add(DataActions(Host, row, binding, library));
    }

    private Button MukanaConnection(StudioViewModel studio)
    {
        var source = studio.MukanaQuestions;
        var button = GraphicsRailLook.Button(source.Endpoint is null ? "Connect Mukana…" : $"Mukana · {source.Label}…");
        button.HorizontalAlignment = HorizontalAlignment.Left;
        button.Click += async (_, _) =>
        {
            // Owner ruling 2026-12-08: a Mukana page link (legacy feed, daytime UTC window) or a MukanaAPI server address.
            var input = new TextBox { Header = "Mukana event link or MukanaAPI server", PlaceholderText = "https://mukana.pxclabs.com/full.html?event=… or http://192.168.1.20:3001", Text = source.Endpoint?.AbsoluteUri ?? "" };
            var hint = new TextBlock { TextWrapping = TextWrapping.Wrap, FontSize = 12, Foreground = StudioBrushes.Muted,
                Text = "Paste your Mukana event link, or the address of your MukanaAPI server (http, https, ws or wss). MukanaAPI has no sign-in: use it only on a trusted network." };
            var feedback = new TextBlock { TextWrapping = TextWrapping.Wrap };
            // #1425: one global switch. Applied at once (persisted by SetMukanaNamesEnabled, which defers the recompute a turn).
            var namesSwitch = new ToggleSwitch { Header = "Use Mukana names on screen", IsOn = studio.MukanaNamesEnabled, OnContent = "On", OffContent = "Off" };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(namesSwitch, "Use Mukana names on screen");
            namesSwitch.Toggled += (_, _) => studio.SetMukanaNamesEnabled(namesSwitch.IsOn);
            var panel = new StackPanel { Spacing = 8 }; panel.Children.Add(input); panel.Children.Add(hint); panel.Children.Add(namesSwitch); panel.Children.Add(feedback);
            var dialog = new ContentDialog { XamlRoot = XamlRoot, Title = "Mukana questions", Content = panel,
                PrimaryButtonText = "Connect", CloseButtonText = "Cancel", SecondaryButtonText = source.Endpoint is null ? "" : "Disconnect" };
            dialog.PrimaryButtonClick += (_, args) => {
                try { source.Connect(input.Text); }
                catch (Exception ex) when (ex is ArgumentException or IOException or UnauthorizedAccessException or InvalidOperationException)
                { args.Cancel = true; feedback.Text = ex.Message; }
            };
            dialog.SecondaryButtonClick += (_, args) => {
                try { source.Disconnect(); }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException)
                { args.Cancel = true; feedback.Text = ex.Message; }
            };
            await dialog.ShowAsync();
        };
        return button;
    }

    /// <summary>The Q&amp;A approval queue (moved from the old rail): Mukana offers the question that is up; the operator approves it onto the row or skips it. Approve never shows anything.</summary>
    internal static FrameworkElement QuestionQueue(GraphicsRailDataHost host, GraphicsPlaylistRow row, Func<bool> expanded, Action<bool> setExpanded)
    {
        var studio = host.Studio()!;
        var playout = studio.GraphicsPlayout;
        var next = playout.NextQuestion;
        var expander = new Expander {
            Header = new TextBlock { Text = GraphicsRailDataBehavior.QueueHeader(next), FontSize = GraphicsRailLook.ControlSize, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text },
            IsExpanded = expanded(), MinHeight = 0, Padding = new Thickness(12, 8, 12, 10),
            HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch, Margin = new Thickness(GraphicsRailLook.GroupInset, 0, 0, 0), Tag = "question-queue"
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(expander, GraphicsRailDataBehavior.QuestionQueueHeader + " for " + row.Name);
        expander.Expanding += (_, _) => setExpanded(true);
        expander.Collapsed += (_, _) => setExpanded(false);
        var body = new StackPanel { Spacing = 6 };
        body.Children.Add(new TextBlock { Text = $"Approved this session: {playout.ApprovedQuestions}", FontSize = 11, Foreground = StudioBrushes.Muted });
        if (studio.MukanaQuestions.Endpoint is not null)
            body.Children.Add(new TextBlock { Text = studio.MukanaQuestions.Status + GraphicsRailDataBehavior.NamesSuffix(studio.MukanaNamedInputCount), TextWrapping = TextWrapping.Wrap, Foreground = StudioBrushes.Muted });
        if (next is null)
            body.Children.Add(new TextBlock { Text = "Waiting for the next Mukana question.", FontSize = 11, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap });
        else
        {
            body.Children.Add(new TextBlock { Text = next.Text, Tag = "next-question", FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, Foreground = StudioBrushes.Text, TextWrapping = TextWrapping.Wrap });
            if (next.Title.Length > 0) body.Children.Add(new TextBlock { Text = next.Title, FontSize = 11, Foreground = StudioBrushes.Muted, TextTrimming = TextTrimming.CharacterEllipsis });
        }
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        Button Make(string label, string name, bool enabled, Func<Task> click)
        {
            var button = GraphicsRailLook.Button(label); button.IsEnabled = enabled;
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, name);
            button.Click += async (_, _) => {
                try { await click(); }
                catch (Exception ex) when (ex is not OutOfMemoryException) { host.Status(ex.Message); }
                host.Refresh();
            };
            buttons.Children.Add(button); return button;
        }
        var approve = Make("Approve", "Approve question", next is not null, async () => {
            var result = await playout.ApproveQuestionAsync();
            host.Status(result.Reason);
        });
        ToolTipService.SetToolTip(approve, "Puts the question on this row. It does not show it: press Show when ready. On air, Update puts it on Program.");
        Make("Skip", "Skip question", next is not null, () => { playout.SkipQuestion(); return Task.CompletedTask; });
        // Sync asks the connected Mukana source to poll now.
        if (studio.MukanaQuestions.Endpoint is not null)
            Make("Sync", "Sync Mukana now", true, () => { studio.MukanaQuestions.Refresh(); return Task.CompletedTask; });
        body.Children.Add(buttons);
        var rehearse = RehearseButton(host, row);
        rehearse.HorizontalAlignment = HorizontalAlignment.Left;
        body.Children.Add(rehearse);
        expander.Content = body;
        return expander;
    }

    /// <summary>Load / Publish data, feed status, live follow and the crawl transport (moved from the old rail inspector).</summary>
    internal static FrameworkElement DataActions(GraphicsRailDataHost host, GraphicsPlaylistRow row, GraphicsDataBinding binding, GraphicsWorkspaceLibrary library)
    {
        var panel = new StackPanel { Spacing = 6 };
        var source = library.Document.DataSources.FirstOrDefault(item => item.Id == binding.SourceId);
        // The rail's type scale (11 px muted, like a tile's state line); plain words, not status jargon.
        static TextBlock Note(string text) => new() { Text = text, FontSize = GraphicsRailLook.SecondarySize, Foreground = StudioBrushes.Muted, TextWrapping = TextWrapping.Wrap };
        panel.Children.Add(Note(source is null ? $"Nothing loaded yet · published revision {binding.Revision}" : $"Loaded revision {source.Revision} · published revision {binding.Revision}"));
        var push = binding.Remote && library.Document.Feeds.Any(feed => feed.Id == binding.SourceId && feed.Format == "wss");
        var reload = GraphicsRailLook.Button(binding.Remote ? push ? "Reconnect now" : "Refresh now" : "Load CSV / JSON…");
        if (binding.Remote && host.Studio() is { } attached)
        {
            var feeds = attached.GraphicsFeeds;
            var feedStatus = Note("");
            void UpdateStatus()
            {
                feedStatus.Text = GraphicsFeedStatusText.Describe(feeds.Status(binding.SourceId), source, push);
                reload.IsEnabled = library.Document.Feeds.Any(feed => feed.Id == binding.SourceId && feed.Enabled);
            }
            EventHandler changed = (_, _) => UpdateStatus();
            feedStatus.Loaded += (_, _) => feeds.Changed += changed;
            feedStatus.Unloaded += (_, _) => feeds.Changed -= changed;
            UpdateStatus();
            panel.Children.Add(feedStatus);
            if (binding.Crawl is null && attached.GraphicsPlayout.DataOnProgram(row.Id) is { } live)
            {
                var revision = live.ProgramFields?.AdditionalFields?.GetValueOrDefault(GraphicsDataTable.RevisionField).ToString() ?? "unknown";
                var pending = live.ProgramRevision != live.Revision
                    ? live.Fields.AdditionalFields?.GetValueOrDefault(GraphicsDataTable.RevisionField).ToString() : null;
                panel.Children.Add(Note($"Program data {revision}" + (pending is null ? "" : $" · requested {pending} ({live.Preparation})")));
            }
        }
        // Publish data is a quiet secondary button beside Load / Refresh (never a full-width accent fill).
        var publish = GraphicsRailLook.Button("Publish data");
        reload.Click += async (_, _) =>
        {
            if (host.Studio() is not { } studio) return;
            if (binding.Remote)
            {
                studio.GraphicsFeeds.Refresh(binding.SourceId);
                return;
            }
            reload.IsEnabled = publish.IsEnabled = false;
            try
            {
                var file = await GraphicsBuilderControl.PickDataFileAsync();
                if (file is null || !ReferenceEquals(host.Studio(), studio)) return;
                var data = await GraphicsLocalData.ReadAsync(file.Path, binding.KeyColumn);
                if (await GraphicsRailDataBehavior.FlushRefusalAsync(host.FlushRowText) is { } stale) { host.Status(stale); return; }
                host.Status((await studio.GraphicsPlayout.StageDataAsync(row.Id, binding, data)).Reason);
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { host.Status(ex.Message); }
            finally
            {
                publish.IsEnabled = true;
                reload.IsEnabled = !binding.Remote || library.Document.Feeds.Any(feed => feed.Id == binding.SourceId && feed.Enabled);
            }
        };
        publish.Click += async (_, _) =>
        {
            if (host.Studio() is not { } studio) return;
            reload.IsEnabled = publish.IsEnabled = false;
            try
            {
                if (await GraphicsRailDataBehavior.FlushRefusalAsync(host.FlushRowText) is { } stale) { host.Status(stale); return; }
                var result = await studio.GraphicsPlayout.PublishDataAsync(row.Id);
                host.Status(result.Reason);
            }
            catch (Exception ex) when (ex is not OutOfMemoryException) { host.Status(ex.Message); }
            finally
            {
                publish.IsEnabled = true;
                reload.IsEnabled = !binding.Remote || library.Document.Feeds.Any(feed => feed.Id == binding.SourceId && feed.Enabled);
            }
        };
        if (binding.Crawl is not null || binding.Remote)
        {
            if (source is not null && source.Revision > binding.Revision)
            {
                try
                {
                    var items = GraphicsCrawlData.Items(source.Data, binding.Columns[0], binding.Limit);
                    var loaded = Note($"Loaded {items.Length} {(items.Length == 1 ? "item" : "items")} · " + string.Join("  •  ", items.Take(3)));
                    loaded.MaxLines = 3; loaded.TextTrimming = TextTrimming.CharacterEllipsis;
                    panel.Children.Add(loaded);
                }
                catch (InvalidDataException ex)
                {
                    panel.Children.Add(Note(ex.Message));
                }
            }
            var follow = GraphicsRailLook.TallySwitch(new ToggleSwitch { Header = binding.Remote ? "Live follow feed updates" : "Live follow local reloads", IsOn = binding.LiveFollow, FontSize = GraphicsRailLook.ControlSize });
            if (Application.Current?.Resources.TryGetValue("StudioFieldHeaderTemplate", out var header) == true && header is DataTemplate template) follow.HeaderTemplate = template;
            follow.Toggled += async (_, _) =>
            {
                if (host.Studio() is not { } studio) return;
                follow.IsEnabled = false;
                try { host.Status((await studio.GraphicsPlayout.SetDataLiveFollowAsync(row.Id, follow.IsOn)).Reason); }
                catch (Exception ex) when (ex is not OutOfMemoryException) { host.Status(ex.Message); }
                finally { follow.IsEnabled = true; }
            };
            panel.Children.Add(follow);
            if (host.Studio()?.GraphicsPlayout.CrawlOnProgram(row.Id) is { } live)
            {
                var playing = live.ProgramFields?.AdditionalFields?.GetValueOrDefault(GraphicsCrawlData.RevisionField).ToString();
                var pending = live.CrawlPendingRevision > 0
                    ? live.Fields.AdditionalFields?.GetValueOrDefault(GraphicsCrawlData.RevisionField).ToString()
                    : null;
                panel.Children.Add(Note(GraphicsRailDataBehavior.CrawlNote(live.CrawlPlayback, playing, pending, live.Preparation, live.Warning)));
                var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
                foreach (var (label, action) in new[] { ("Pause", "pause"), ("Resume", "resume"), ("Restart", "restart") })
                {
                    var button = GraphicsRailLook.Button(label);
                    button.IsEnabled = GraphicsRailDataBehavior.CrawlEnabled(action, live.CrawlPlayback);
                    button.Click += async (_, _) =>
                    {
                        if (host.Studio() is not { } studio) return;
                        try { host.Status((await studio.GraphicsPlayout.ControlCrawlAsync(row.Id, action)).Reason); }
                        catch (Exception ex) when (ex is not OutOfMemoryException) { host.Status(ex.Message); }
                    };
                    buttons.Children.Add(button);
                }
                panel.Children.Add(buttons);
            }
        }
        var actions = new RailWrapPanel { HorizontalSpacing = 6, VerticalSpacing = 6 };
        actions.Children.Add(reload); actions.Children.Add(publish);
        panel.Children.Add(actions);
        return panel;
    }
}
