using System.Threading.Tasks;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// GFX/data panel commands and lamps (Plan 7b Task 6) — the headline overlay editor, the question
/// overlay, the Mukana registry override editor, and the three capability lamps. Every command is
/// a thin translation to an <c>ohg.gfx.*</c>/<c>ohg.mukana.*</c> action id via
/// <see cref="OhgActionArgs"/>, invoked through <see cref="_invoker"/>, and reported through
/// <see cref="ReportResult"/> (defined on the core partial, shared with Tasks 4/5). The lamps and
/// labels are computed PURELY from <see cref="OhgShowViewModel.Current"/> and re-raised at the end
/// of every <see cref="OhgShowViewModel.Apply"/> via the <see cref="OnAppliedGfx"/> hook.
/// </summary>
public sealed partial class OhgShowViewModel
{
    // ── headline editor fields ──────────────────────────────────────────────────────────

    [ObservableProperty] private string headlineName = "";
    [ObservableProperty] private string headlineLocation = "";

    // ── override editor fields ──────────────────────────────────────────────────────────

    [ObservableProperty] private string overridePin = "";
    [ObservableProperty] private string overrideName = "";
    [ObservableProperty] private string overrideLocation = "";
    [ObservableProperty] private string overrideRole = "panelist";

    // ── lamps + health label (raised in OnAppliedGfx) ──────────────────────────────────

    [ObservableProperty] private string registryLamp = "unavailable";
    [ObservableProperty] private string? registryLampDetail;
    [ObservableProperty] private string handsLamp = "unavailable";
    [ObservableProperty] private string? handsLampDetail;
    [ObservableProperty] private string questionLamp = "unavailable";
    [ObservableProperty] private string? questionLampDetail;
    [ObservableProperty] private string mukanaHealthLabel = "failing";

    // ── overlay-derived read-only state ────────────────────────────────────────────────

    public string? QuestionText => Current?.Overlays.QuestionText;
    public string? QuestionAsker => Current?.Overlays.QuestionAsker;
    /// <summary>The headline's ON AIR tag: the Headline row's REAL state when the rail rows are attached (fix round 1: the
    /// engine's request flag is not what is on Program); the engine's flag only without rows (tests, no Studio).</summary>
    public bool HeadlineVisible => FeedRows is { } rows ? rows.IsOnAir(HeadlineFeedId) : Current?.Overlays.HeadlineVisible ?? false;

    /// <summary>Re-read the rows' on-air state (raised by the composition root when the graphics strip changes).</summary>
    public void NotifyFeedRowsChanged() => _marshal(() => OnPropertyChanged(nameof(HeadlineVisible)));

    // ── apply hook (Task 3's Apply calls this after every applied snapshot) ────────────

    private readonly Action<string, string>? _offerShadowQuestion;
    private (string Text, string Asker)? _lastShadowQuestion;

    partial void OnAppliedGfx(OhgSnapshotView view)
    {
        // Shadow mode observes the feed without applying host commands. Approval
        // remains local and only an operator Show or Update can put it on Program.
        var sample = (Text: view.Overlays.QuestionText ?? "", Asker: view.Overlays.QuestionAsker ?? "");
        if (_offerShadowQuestion is not null && _lastShadowQuestion != sample)
        {
            _lastShadowQuestion = sample;
            _offerShadowQuestion(sample.Text, sample.Asker);
        }
        RegistryLamp = view.Registry.State;
        RegistryLampDetail = view.Registry.Detail;
        HandsLamp = view.HandsQueue.State;
        HandsLampDetail = view.HandsQueue.Detail;
        QuestionLamp = view.QuestionFeed.State;
        QuestionLampDetail = view.QuestionFeed.Detail;
        MukanaHealthLabel = view.Health.Worst;

        OnPropertyChanged(nameof(QuestionText));
        OnPropertyChanged(nameof(QuestionAsker));
        OnPropertyChanged(nameof(HeadlineVisible));

        // Gallery.cs's computed SmartGallery — raised here because this is Apply's last hook and
        // the gallery partial has none of its own.
        OnPropertyChanged(nameof(SmartGallery));

        // Seed the headline editor from the snapshot's own headline ONLY when the operator has not
        // started typing anything — never clobber a mid-edit. Once seeded (or once the operator
        // types anything), later snapshots leave the fields alone.
        if (string.IsNullOrEmpty(HeadlineName) && string.IsNullOrEmpty(HeadlineLocation))
        {
            HeadlineName = view.Overlays.HeadlineName ?? "";
            HeadlineLocation = view.Overlays.HeadlineLocation ?? "";
        }
    }

    // ── headline commands ───────────────────────────────────────────────────────────────

    /// <summary>P1 Task 12: the rail rows behind Question / Headline In and Out. Null (tests, no Studio) = the old engine
    /// actions. Set by the composition root when it attaches this view model.</summary>
    public IOhgFeedRows? FeedRows { get; set; }

    private const string QuestionFeedId = "ohg.question", HeadlineFeedId = "ohg.headline";

    private async Task<bool> TryRowsAsync(string feed, bool show)
    {
        if (FeedRows is not { } rows) return false;
        var refusal = show ? await rows.ShowAsync(feed).ConfigureAwait(false) : await rows.HideAsync(feed).ConfigureAwait(false);
        ReportResult(refusal is null ? ControlInvokeResult.Success : ControlInvokeResult.Fail(refusal));
        return true;
    }

    [RelayCommand]
    private async Task HeadlineInAsync()
    {
        if (await TryRowsAsync(HeadlineFeedId, show: true).ConfigureAwait(false)) return;
        var (id, args) = OhgActionArgs.HeadlineIn();
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    [RelayCommand]
    private async Task HeadlineOutAsync()
    {
        if (await TryRowsAsync(HeadlineFeedId, show: false).ConfigureAwait(false)) return;
        var (id, args) = OhgActionArgs.HeadlineOut();
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    /// <summary>Uses the two editor fields. Refused LOCALLY (no invoke) unless both are non-blank —
    /// the engine would refuse an incomplete headline anyway.</summary>
    [RelayCommand]
    private async Task HeadlineChangeAsync()
    {
        if (string.IsNullOrWhiteSpace(HeadlineName) || string.IsNullOrWhiteSpace(HeadlineLocation))
        {
            LastActionStatus = "Headline needs a name and a location";
            return;
        }

        var (id, args) = OhgActionArgs.HeadlineChange(HeadlineName, HeadlineLocation);
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    // ── question commands ───────────────────────────────────────────────────────────────

    [RelayCommand]
    private async Task QuestionInAsync()
    {
        if (await TryRowsAsync(QuestionFeedId, show: true).ConfigureAwait(false)) return;
        var (id, args) = OhgActionArgs.QuestionIn();
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    [RelayCommand]
    private async Task QuestionOutAsync()
    {
        if (await TryRowsAsync(QuestionFeedId, show: false).ConfigureAwait(false)) return;
        var (id, args) = OhgActionArgs.QuestionOut();
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    // ── mukana commands ─────────────────────────────────────────────────────────────────

    [RelayCommand]
    private async Task MukanaSyncAsync()
    {
        var (id, args) = OhgActionArgs.MukanaSync();
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    /// <summary>Refused LOCALLY (no invoke) unless all four override fields are non-blank.</summary>
    [RelayCommand]
    private async Task OverrideSetAsync()
    {
        if (string.IsNullOrWhiteSpace(OverridePin) ||
            string.IsNullOrWhiteSpace(OverrideName) ||
            string.IsNullOrWhiteSpace(OverrideLocation) ||
            string.IsNullOrWhiteSpace(OverrideRole))
        {
            LastActionStatus = "Override needs PIN, name, location, and role";
            return;
        }

        var (id, args) = OhgActionArgs.OverrideSet(OverridePin, OverrideName, OverrideLocation, OverrideRole);
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }

    /// <summary>Refused LOCALLY (no invoke) unless the PIN field is non-blank.</summary>
    [RelayCommand]
    private async Task OverrideDeleteAsync()
    {
        if (string.IsNullOrWhiteSpace(OverridePin))
        {
            LastActionStatus = "Override delete needs a PIN";
            return;
        }

        var (id, args) = OhgActionArgs.OverrideDelete(OverridePin);
        var result = await _invoker.InvokeAsync(id, args).ConfigureAwait(false);
        ReportResult(result);
    }
}
