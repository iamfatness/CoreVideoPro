using System.Collections.ObjectModel;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Dispatching;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Panelist tally page (#1426), strangler partial. The view model only feeds <see cref="PanelistTallyService"/>: the core's
/// program-tally-fact and the snapshot backstop go straight into <see cref="ProgramTallyInput"/> off the UI thread (same epoch
/// string as the fact: graphics.coreEpoch), and the PIN directory is rebuilt here on the UI thread from LIVE sources only, on
/// the same deferred turn as the Mukana names resolve (roster, Mukana and link changes). Settings: Settings > Tally.
/// The bound readouts and the matched-panelists table are updated on the UI thread only, signature-gated (0xc000027b).
/// </summary>
public sealed partial class StudioViewModel
{
    private readonly ProgramTallyInput _tallyInput = new();
    private PanelistTallyService? _panelistTally;
    private bool _tallyEnabled;
    private string _tallyShowName = "";
    private string _tallyKey = "";
    private bool _tallyViewQueued;
    private readonly object _tallyViewGate = new();
    private string _tallyRowsSignature = "";
    private string _tallyDirectorySignature = "";

    /// <summary>The Settings "Matched panelists" table (local only). Mutated on the UI thread only.</summary>
    public ObservableCollection<TallyPanelistRow> PanelistTallyRows { get; } = new();

    /// <summary>The Settings toggle (off by default). Persisted; applying runs off the UI thread.</summary>
    public bool PanelistTallyEnabled
    {
        get => _tallyEnabled;
        set
        {
            if (_tallyEnabled == value) return;
            _tallyEnabled = value;
            OnPropertyChanged();
            SaveProductionOutputPreferences();
            ApplyPanelistTallySettings();
        }
    }

    /// <summary>The show name in the panelist link. Empty falls back to the Mukana questions.iamfatness.us path.</summary>
    public string PanelistTallyShowName
    {
        get => EffectivePanelistTallyShowName();
        set
        {
            // The box shows the Mukana default when nothing is stored; writing that back is not an edit and never saves it.
            if (PanelistTallySettings.ShowNameEdit(_tallyShowName, PanelistTallySettings.DefaultShowName(_mukanaQuestions?.Endpoint), value)
                is not { } stored) return;
            _tallyShowName = stored;
            OnPropertyChanged();
            OnPropertyChanged(nameof(PanelistTallyLink));
            OnPropertyChanged(nameof(PanelistTallyShowNameHint));
            SaveProductionOutputPreferences();
            ApplyPanelistTallySettings();
        }
    }

    /// <summary>True when a tally key is saved (the key itself is never bound back to the UI).</summary>
    public bool PanelistTallyHasKey => _tallyKey.Length > 0;

    public string PanelistTallyKeySummary => _tallyKey.Length > 0 ? "A tally key is saved (encrypted on this PC)." : "No tally key saved.";

    /// <summary>Saves the key from the password box (committed on focus loss or Enter, never per keystroke).</summary>
    public void SetPanelistTallyKey(string? key)
    {
        var trimmed = (key ?? "").Trim();
        if (trimmed.Length == 0 || trimmed == _tallyKey) return;
        _tallyKey = trimmed;
        OnPropertyChanged(nameof(PanelistTallyHasKey));
        OnPropertyChanged(nameof(PanelistTallyKeySummary));
        SaveProductionOutputPreferences();
        ApplyPanelistTallySettings();
    }

    public string PanelistTallyLink => PanelistTallySettings.PanelistLink(PanelistTally.BaseUri, EffectivePanelistTallyShowName());

    public string PanelistTallyShowNameHint => PanelistTallySettings.IsValidShowName(EffectivePanelistTallyShowName())
        ? "Panelists open this link and type their number once."
        : "Enter a show name: letters, numbers, - and _ (for example officehours).";

    public string PanelistTallyStatusLine { get; private set; } = "Off";
    /// <summary>off | connecting | sending | unreachable | key-rejected | taken-over | misconfigured (changes only with the state).</summary>
    public string PanelistTallyStatusKey { get; private set; } = "off";
    public bool PanelistTallyWarningVisible { get; private set; }
    public string PanelistTallyWarningText { get; private set; } = "";
    public bool PanelistTallyHasRows => PanelistTallyRows.Count > 0;

    internal PanelistTallyService PanelistTally => _panelistTally ??= CreatePanelistTally();

    private PanelistTallyService CreatePanelistTally()
    {
        var publisher = new TallyPublisher { Log = line => LaunchLog.Write("tally: " + line) };
        var service = new PanelistTallyService(_tallyInput, publisher, log: LaunchLog.Write);
        service.Changed += QueuePanelistTallyView; // any thread
        return service;
    }

    /// <summary>Constructor wiring, after the bridge events: fact and snapshot into the input, health and meeting into the context.</summary>
    private void InitializePanelistTally()
    {
        _ = PanelistTally;
        _bridge.ProgramTallyFactReceived += fact => _tallyInput.OfferFact(fact); // stdout reader thread: no UI hop
        _bridge.SnapshotChanged += OnPanelistTallySnapshot;
        _bridge.HealthChanged += health => PanelistTally.SetCoreRunning(!health.Stopped && !health.Recovering);
        RebuildPanelistTallyDirectory();
        ApplyPanelistTallySettings();
    }

    // Any thread. OfferSnapshot must get the fact's epoch (graphics.coreEpoch), or every offer would reset the buses.
    private void OnPanelistTallySnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        try
        {
            var service = _panelistTally;
            if (service is null) return;
            var health = _bridge.Health;
            service.SetCoreRunning(!health.Stopped && !health.Recovering);
            // An empty or missing meetingState is unknown: keep the previous value (same rule as the Tiles audio latch).
            if (PanelistTallySettings.InMeetingFrom(snapshot.MeetingState) is { } inMeeting) service.SetInMeeting(inMeeting);
            if (snapshot.Graphics?.CoreEpoch is { Length: > 0 } epoch) _tallyInput.OfferSnapshot(epoch, snapshot);
        }
        catch (Exception ex) { LaunchLog.WriteException("tally: snapshot intake failed", ex); }
    }

    private void RestorePanelistTally(bool enabled, string? show, string? key)
    {
        _tallyEnabled = enabled;
        _tallyShowName = (show ?? "").Trim();
        _tallyKey = (key ?? "").Trim();
    }

    private string EffectivePanelistTallyShowName() =>
        _tallyShowName.Length > 0 ? _tallyShowName : PanelistTallySettings.DefaultShowName(_mukanaQuestions?.Endpoint);

    private void ApplyPanelistTallySettings()
    {
        if (_panelistTally is null) return; // before construction finished; InitializePanelistTally applies
        _ = PanelistTally.ApplySettingsAsync(_tallyEnabled, EffectivePanelistTallyShowName(), _tallyKey);
    }

    /// <summary>UI thread. Live sources only: Zoom people in the roster and the local video inputs; a link to an input that left is
    /// dropped so its PIN reads not-found, never clear. Called on the deferred Mukana-names turn and at startup.</summary>
    private void RebuildPanelistTallyDirectory()
    {
        if (_panelistTally is null) return;
        try
        {
            var candidates = MukanaNameCandidatesNow();
            var live = candidates.Select(c => c.SourceId).ToHashSet(StringComparer.Ordinal);
            var zoom = candidates.Where(c => c.IsZoom).Select(c => new PinPerson(c.SourceId, c.RawName)).ToList();
            var local = candidates.Where(c => !c.IsZoom).Select(c => new PinPerson(c.SourceId, c.RawName)).ToList();
            var links = PanelistLinks.Resolve(TilesIdentityRoster(), CurrentTilesMeetingId())
                .Where(l => live.Contains(l.Value)).ToDictionary(l => l.Key, l => l.Value);
            var source = _mukanaQuestions;
            IReadOnlyList<int> mukanaPins = source?.Endpoint is null ? [] :
                source.Registry.Select(r => r.Pin).Concat(source.Panelists.Select(p => p.Pin)).Where(p => p > 0).Distinct().Order().ToList();
            var signature = string.Join("\n", candidates.Select(c => c.SourceId + "|" + c.RawName)) + "\n#" +
                string.Join(",", links.OrderBy(l => l.Key).Select(l => l.Key + "=" + l.Value)) + "\n#" + string.Join(",", mukanaPins) +
                "\n#" + EffectivePanelistTallyShowName();
            if (signature == _tallyDirectorySignature) return;
            _tallyDirectorySignature = signature;
            PanelistTally.SetDirectory(PanelistPinDirectory.Build(zoom, local, mukanaPins, links), mukanaPins);
            // The Mukana source can arrive after startup: a defaulted show name follows it.
            OnPropertyChanged(nameof(PanelistTallyShowName));
            OnPropertyChanged(nameof(PanelistTallyLink));
            OnPropertyChanged(nameof(PanelistTallyShowNameHint));
            if (_tallyShowName.Length == 0) ApplyPanelistTallySettings();
        }
        catch (Exception ex) { LaunchLog.WriteException("tally: directory rebuild failed", ex); }
    }

    // Any thread. Coalesced onto one low-priority UI turn.
    private void QueuePanelistTallyView()
    {
        if (_shutdownPrepared || _dispatcher is null) return;
        lock (_tallyViewGate)
        {
            if (_tallyViewQueued) return;
            _tallyViewQueued = true;
        }
        UiDispatch.Enqueue(_dispatcher, DispatcherQueuePriority.Low, () =>
        {
            lock (_tallyViewGate) _tallyViewQueued = false;
            if (!_shutdownPrepared) RefreshPanelistTallyView();
        }, "panelist-tally");
    }

    private void RefreshPanelistTallyView()
    {
        var view = PanelistTally.View;
        if (PanelistTallyStatusLine != view.StatusLine) { PanelistTallyStatusLine = view.StatusLine; OnPropertyChanged(nameof(PanelistTallyStatusLine)); }
        if (PanelistTallyStatusKey != view.StatusKey) { PanelistTallyStatusKey = view.StatusKey; OnPropertyChanged(nameof(PanelistTallyStatusKey)); }
        if (PanelistTallyWarningVisible != view.Warning) { PanelistTallyWarningVisible = view.Warning; OnPropertyChanged(nameof(PanelistTallyWarningVisible)); }
        if (PanelistTallyWarningText != view.WarningText) { PanelistTallyWarningText = view.WarningText; OnPropertyChanged(nameof(PanelistTallyWarningText)); }
        var signature = string.Join("\n", view.Rows.Select(r => r.Pin + "|" + r.Names + "|" + r.State));
        if (signature == _tallyRowsSignature) return;
        _tallyRowsSignature = signature;
        PanelistTallyRows.Clear();
        foreach (var row in view.Rows) PanelistTallyRows.Add(row);
        OnPropertyChanged(nameof(PanelistTallyHasRows));
    }

    /// <summary>The <c>tally</c> node of control state. Any thread: the service's view is lock-protected.</summary>
    internal ControlTallyState PanelistTallyControlState()
    {
        if (_panelistTally is not { } service) return ControlTallyState.Off;
        var v = service.View;
        return new ControlTallyState(v.Enabled, v.StatusKey, v.SentStatus, v.Viewers, v.LastSentAgeMs, v.Program, v.Preview, v.Known);
    }

    /// <summary>Clean exit: one "off" publish, bounded to 1 s; never blocks the close beyond that.</summary>
    internal async Task StopPanelistTallyForShutdownAsync()
    {
        if (_panelistTally is not { } service) return;
        try { await service.StopForShutdownAsync().WaitAsync(TimeSpan.FromSeconds(1)).ConfigureAwait(false); }
        catch (TimeoutException) { LaunchLog.Write("tally: off publish did not finish within 1 s at exit"); }
        catch (Exception ex) { LaunchLog.WriteException("tally: off publish at exit failed", ex); }
    }
}
