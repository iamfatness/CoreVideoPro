using System.Collections.ObjectModel;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using CoreVideoPro.WinUI.Models;
using Microsoft.UI.Xaml.Media;
using Windows.UI;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// One crosspoint in the audio routing matrix: a single source → bus send with an
/// on/off state and a gain in dB (the "full gain matrix" interaction model).
/// </summary>
public sealed partial class AudioRoutingCrosspointViewModel : ObservableObject
{
    public AudioRoutingCrosspointViewModel(string sourceId, string sourceLabel, RoutingBus bus)
    {
        SourceId = sourceId;
        SourceLabel = sourceLabel;
        Bus = bus;
    }

    public string SourceId { get; }
    public string SourceLabel { get; }
    public RoutingBus Bus { get; }
    public string BusLabel => Bus.Label;

    [ObservableProperty]
    private bool _isRouted;

    [ObservableProperty]
    private double _gainDb;

    public string GainLabel => IsRouted ? GainDb.ToString("0.0") : "·";

    public Brush CellBackground => new SolidColorBrush(IsRouted
        ? Color.FromArgb(64, 68, 193, 161)
        : Color.FromArgb(255, 12, 17, 24));

    public Brush CellBorderBrush => new SolidColorBrush(IsRouted
        ? Color.FromArgb(180, 68, 193, 161)
        : Color.FromArgb(60, 255, 255, 255));

    public Brush CellForeground => new SolidColorBrush(IsRouted
        ? Color.FromArgb(255, 224, 244, 236)
        : Color.FromArgb(120, 140, 154, 148));

    partial void OnIsRoutedChanged(bool value)
    {
        OnPropertyChanged(nameof(GainLabel));
        OnPropertyChanged(nameof(CellBackground));
        OnPropertyChanged(nameof(CellBorderBrush));
        OnPropertyChanged(nameof(CellForeground));
    }

    partial void OnGainDbChanged(double value) => OnPropertyChanged(nameof(GainLabel));
}

/// <summary>One matrix row: a source and its crosspoint cell for every bus.</summary>
public sealed class AudioRoutingSourceRowViewModel
{
    public AudioRoutingSourceRowViewModel(
        string sourceId,
        string sourceLabel,
        IEnumerable<AudioRoutingCrosspointViewModel> cells)
    {
        SourceId = sourceId;
        SourceLabel = sourceLabel;
        Cells = new ObservableCollection<AudioRoutingCrosspointViewModel>(cells);
    }

    public string SourceId { get; }
    public string SourceLabel { get; }
    public ObservableCollection<AudioRoutingCrosspointViewModel> Cells { get; }
}

/// <summary>
/// Audio routing matrix: sources (rows) × buses (columns), each
/// crosspoint carrying an on/off route plus a gain. Editing happens through the
/// selected crosspoint so the UI stays a single shared gain editor.
/// </summary>
public sealed partial class AudioRoutingMatrixViewModel : ObservableObject
{
    public static IReadOnlyList<RoutingBus> DefaultBuses { get; } =
    [
        new("master", "MASTER"),
        new("pgm-l", "PGM L"),
        new("pgm-r", "PGM R"),
        new("iso-1", "ISO 1"),
        new("iso-2", "ISO 2"),
        new("iso-3", "ISO 3"),
        new("iso-4", "ISO 4"),
        new("iso-5", "ISO 5"),
        new("iso-6", "ISO 6"),
        new("iso-7", "ISO 7"),
        new("iso-8", "ISO 8"),
        new("mon", "MON"),
        new("stream", "STREAM"),
        new("aux-1", "AUX 1"),
        new("aux-2", "AUX 2")
    ];

    // Fresh instances per view-model: RoutingBus now carries mutable state
    // (Label, routed counts, output sends, listen) — sharing the static
    // template objects across VM instances would leak state between them
    // (and between tests). DefaultBuses stays a read-only template.
    public ObservableCollection<RoutingBus> BusHeaders { get; } =
        new(DefaultBuses.Select(bus => new RoutingBus(bus.Id, bus.Label)));

    public ObservableCollection<AudioRoutingSourceRowViewModel> Rows { get; } = [];

    [ObservableProperty]
    private AudioRoutingCrosspointViewModel? _selectedCrosspoint;

    public bool HasRows => Rows.Count > 0;

    public bool HasSelection => SelectedCrosspoint is not null;

    public event Action<AudioRoutingCrosspointViewModel>? RouteChanged;

    private int _customBusCounter = 1;

    public string SelectionSummary => SelectedCrosspoint is null
        ? "Select a route to set its level."
        : $"{SelectedCrosspoint.SourceLabel}  →  {SelectedCrosspoint.BusLabel}";

    public double SelectedGainDb
    {
        get => SelectedCrosspoint?.GainDb ?? 0;
        set
        {
            if (SelectedCrosspoint is not null)
            {
                SelectedCrosspoint.GainDb = value;
                RouteChanged?.Invoke(SelectedCrosspoint);
            }

            OnPropertyChanged();
        }
    }

    partial void OnSelectedCrosspointChanged(AudioRoutingCrosspointViewModel? value)
    {
        OnPropertyChanged(nameof(HasSelection));
        OnPropertyChanged(nameof(SelectionSummary));
        OnPropertyChanged(nameof(SelectedGainDb));
    }

    [RelayCommand]
    private void SelectCrosspoint(AudioRoutingCrosspointViewModel? cell)
    {
        if (cell is null)
        {
            return;
        }

        // Select never destroys (audio tab redesign B1): clicking a ROUTED
        // cell selects it for gain editing. The old behavior unrouted it, so
        // trying to tweak a level deleted the route instead. Removing a route
        // is the explicit RemoveSelectedRoute command.
        if (cell.IsRouted)
        {
            SelectedCrosspoint = cell;
            return;
        }

        if (IsIsolatedAudioBus(cell.Bus.Id))
        {
            ClearBusColumn(cell.Bus.Id);
        }

        cell.IsRouted = true;
        SelectedCrosspoint = cell;
        RouteChanged?.Invoke(cell);
        RefreshBusRoutedCounts();
    }

    /// <summary>Routes or unroutes ONE cell the way the matrix does (P6 audio strip menu): on goes through
    /// <see cref="SelectCrosspointCommand"/> so the isolated-bus rule holds; off is the explicit remove. False when the cell is missing.</summary>
    public bool SetRouted(string sourceId, string busId, bool routed)
    {
        var cell = Rows.FirstOrDefault(r => string.Equals(r.SourceId, sourceId, StringComparison.Ordinal))?.Cells
            .FirstOrDefault(c => string.Equals(c.Bus.Id, busId, StringComparison.Ordinal));
        if (cell is null) return false;
        if (routed && !cell.IsRouted) SelectCrosspointCommand.Execute(cell);
        else if (!routed && cell.IsRouted)
        {
            SelectedCrosspoint = cell;
            RemoveSelectedRouteCommand.Execute(null);
        }
        return true;
    }

    /// <summary>The routed sends (bus, gain) of one source row, or null when the row is missing.</summary>
    public IReadOnlyList<(string BusId, double GainDb)>? RowSends(string sourceId) =>
        Rows.FirstOrDefault(r => string.Equals(r.SourceId, sourceId, StringComparison.Ordinal))?.Cells
            .Where(cell => cell.IsRouted)
            .Select(cell => (cell.Bus.Id, cell.GainDb))
            .ToList();

    /// <summary>
    /// Sets one source row to exactly <paramref name="sends"/> (every other cell of the row is
    /// unrouted). Restored state, not an operator edit: does NOT raise <see cref="RouteChanged"/>.
    /// False when the row is missing. Sends to buses the matrix no longer has are ignored.
    /// </summary>
    public bool RestoreRowSends(string sourceId, IReadOnlyList<(string BusId, double GainDb)> sends)
    {
        var row = Rows.FirstOrDefault(r => string.Equals(r.SourceId, sourceId, StringComparison.Ordinal));
        if (row is null) return false;
        foreach (var cell in row.Cells)
        {
            var match = sends.Where(send => string.Equals(send.BusId, cell.Bus.Id, StringComparison.OrdinalIgnoreCase))
                .Select(send => (double?)send.GainDb).LastOrDefault();
            cell.IsRouted = match is not null;
            if (match is { } gainDb) cell.GainDb = gainDb;
        }
        NormalizeIsolatedAudioBuses();
        RefreshBusRoutedCounts();
        return true;
    }

    // Lifecycle L3 (source-lifecycle-spec 3.2): clear EVERY send of one source
    // in one act - the per-cell remove made unrouting a source a 5-click chore.
    [RelayCommand]
    private void ClearSourceSends(AudioRoutingSourceRowViewModel row)
    {
        if (row is null)
        {
            return;
        }
        var cleared = 0;
        foreach (var cell in row.Cells)
        {
            if (cell.IsRouted)
            {
                cell.IsRouted = false;
                cleared++;
                RouteChanged?.Invoke(cell);
            }
        }
        if (cleared > 0 && SelectedCrosspoint is not null && row.Cells.Contains(SelectedCrosspoint))
        {
            SelectedCrosspoint = null;
        }
        if (cleared > 0)
        {
            RefreshBusRoutedCounts();
        }
    }

    [RelayCommand]
    private void RemoveSelectedRoute()
    {
        if (SelectedCrosspoint is not { IsRouted: true } cell)
        {
            return;
        }

        cell.IsRouted = false;
        SelectedCrosspoint = null;
        RouteChanged?.Invoke(cell);
        RefreshBusRoutedCounts();
    }

    /// <summary>
    /// Reconciles the grid to the CORE's actual routing state (phase B1): every
    /// listed send becomes a routed cell at its engine gain; cells routed in the
    /// UI but absent from the core are cleared. Sends are keyed by UI source id
    /// (the caller translates engine ids); sends for unknown sources/buses are
    /// ignored. Does NOT raise RouteChanged — this is inbound state, and echoing
    /// it back to the core would ping-pong. No-op for an empty send list (an
    /// idle core hasn't synced yet; clearing the grid then would erase the
    /// operator's staged defaults before the first push).
    /// </summary>
    public bool ApplyCoreSends(IReadOnlyList<(string SourceId, string BusId, double GainDb)> sends,
        IReadOnlySet<(string SourceId, string BusId)>? preserveDrafts = null, bool acceptEmpty = false,
        bool preserveSelectedGain = true)
    {
        if (sends.Count == 0 && !acceptEmpty)
        {
            return false;
        }

        var target = sends
            .GroupBy(send => (send.SourceId, send.BusId))
            .ToDictionary(group => group.Key, group => group.Last().GainDb);

        var changed = false;
        foreach (var cell in Rows.SelectMany(row => row.Cells))
        {
            if (preserveDrafts?.Contains((cell.SourceId, cell.Bus.Id)) == true) continue;
            if (target.TryGetValue((cell.SourceId, cell.Bus.Id), out var gainDb))
            {
                if (!cell.IsRouted)
                {
                    cell.IsRouted = true;
                    changed = true;
                }

                if (Math.Abs(cell.GainDb - gainDb) > 0.05)
                {
                    // Skip the selected cell's gain: the operator may be typing
                    // into the gain editor right now.
                    if (!preserveSelectedGain || !ReferenceEquals(cell, SelectedCrosspoint))
                    {
                        cell.GainDb = gainDb;
                        changed = true;
                    }
                }
            }
            else if (cell.IsRouted)
            {
                cell.IsRouted = false;
                if (ReferenceEquals(cell, SelectedCrosspoint))
                {
                    SelectedCrosspoint = null;
                }

                changed = true;
            }
        }

        if (changed)
        {
            RefreshBusRoutedCounts();
        }

        return changed;
    }

    [RelayCommand]
    private void AddBus()
    {
        var bus = new RoutingBus($"bus-{_customBusCounter:00}", $"BUS {_customBusCounter}");
        _customBusCounter++;
        BusHeaders.Add(bus);

        foreach (var row in Rows)
        {
            row.Cells.Add(new AudioRoutingCrosspointViewModel(row.SourceId, row.SourceLabel, bus));
        }

        OnPropertyChanged(nameof(BusHeaders));
    }

    // Lifecycle L6 (audio-tab-redesign 4, completed): custom/aux buses are
    // deletable; the five fixed program buses and ISO columns are not. Cells
    // for the bus are removed from every row (their sends die with the bus).
    public static bool IsBusRemovable(string busId) =>
        busId.StartsWith("aux-", StringComparison.Ordinal) ||
        busId.StartsWith("bus-", StringComparison.Ordinal);

    // audio-tab-redesign 4: rename an aux/custom bus. The header and every
    // crosspoint cell share the RoutingBus instance, so setting its notifying
    // Label updates the whole column at once. Fixed buses are not renamable.
    public void RenameBus(RoutingBus bus, string newLabel)
    {
        if (bus is null || !IsBusRemovable(bus.Id) || string.IsNullOrWhiteSpace(newLabel))
        {
            return;
        }
        bus.Label = newLabel.Trim();
    }

    [RelayCommand]
    private void RemoveBus(RoutingBus bus)
    {
        if (bus is null || !IsBusRemovable(bus.Id))
        {
            return;
        }
        var removedRoutes = 0;
        foreach (var row in Rows)
        {
            var cell = row.Cells.FirstOrDefault(c => c.Bus.Id == bus.Id);
            if (cell is not null)
            {
                if (cell.IsRouted)
                {
                    cell.IsRouted = false;
                    removedRoutes++;
                    RouteChanged?.Invoke(cell);
                }
                if (ReferenceEquals(SelectedCrosspoint, cell))
                {
                    SelectedCrosspoint = null;
                }
                row.Cells.Remove(cell);
            }
        }
        BusHeaders.Remove(bus);
        OnPropertyChanged(nameof(BusHeaders));
        RefreshBusRoutedCounts();
    }

    /// <summary>
    /// Rebuild the matrix for the given sources, preserving any existing crosspoint
    /// state and defaulting new sources into the program and monitor buses at unity.
    /// </summary>
    public void Build(IReadOnlyList<RoutingSource> sources)
    {
        var previous = Rows
            .SelectMany(row => row.Cells)
            .GroupBy(cell => (cell.SourceId, cell.Bus.Id))
            .ToDictionary(group => group.Key, group =>
            {
                var last = group.Last();
                return (last.IsRouted, last.GainDb);
            });

        Rows.Clear();
        foreach (var source in sources
            .Where(source => !string.IsNullOrWhiteSpace(source.Id))
            .GroupBy(source => source.Id, StringComparer.Ordinal)
            .Select(group => group.Last()))
        {
            var cells = BusHeaders
                .Select(bus =>
                {
                    var cell = new AudioRoutingCrosspointViewModel(source.Id, source.Label, bus);
                    if (previous.TryGetValue((source.Id, bus.Id), out var state))
                    {
                        cell.IsRouted = state.IsRouted;
                        cell.GainDb = state.GainDb;
                    }
                    // Staged defaults for brand-new sources, matching the ENGINE
                    // defaults (EnsureDefault*AudioRoutingSends: master, program,
                    // stream, monitor). "stream" was previously omitted here, so
                    // the grid under-reported what was actually routed until the
                    // core snapshot hydrate (ApplyCoreSends) corrected it.
                    // Z1: sources marked DefaultUnrouted (Zoom ISO) stage no sends -
                    // the operator routes them deliberately.
                    else if (!source.DefaultUnrouted &&
                             bus.Id is "master" or "pgm-l" or "pgm-r" or "stream" or "mon")
                    {
                        cell.IsRouted = true;
                        cell.GainDb = 0;
                    }

                    return cell;
                })
                .ToList();

            Rows.Add(new AudioRoutingSourceRowViewModel(source.Id, source.Label, cells));
        }

        NormalizeIsolatedAudioBuses();
        SelectedCrosspoint = null;
        OnPropertyChanged(nameof(HasRows));
        RefreshBusRoutedCounts();
    }

    private void ClearBusColumn(string busId)
    {
        foreach (var existing in Rows
            .SelectMany(row => row.Cells)
            .Where(existing => existing.Bus.Id == busId))
        {
            existing.IsRouted = false;
        }
    }

    private void NormalizeIsolatedAudioBuses()
    {
        foreach (var bus in BusHeaders.Where(bus => IsIsolatedAudioBus(bus.Id)))
        {
            var routedCells = Rows
                .SelectMany(row => row.Cells)
                .Where(cell => cell.Bus.Id == bus.Id && cell.IsRouted)
                .ToList();

            foreach (var duplicate in routedCells.Skip(1))
            {
                duplicate.IsRouted = false;
            }
        }
    }

    private static bool IsIsolatedAudioBus(string busId) =>
        busId.StartsWith("iso-", StringComparison.OrdinalIgnoreCase);

    // ---- Bus OUTPUT routing (mixer topology) + PFL listen ----------------

    /// <summary>Raised when bus outputs or the listen selection change (sync trigger).</summary>
    public event Action? BusOutputsChanged;

    /// <summary>The local Listen selection changed (any bus's IsListening through <see cref="SetListening"/>).</summary>
    public event Action? ListeningChanged;

    /// <summary>Flip one of a removable bus's output sends (master/mon/stream).</summary>
    public void SetBusSend(RoutingBus bus, string target, bool enabled)
    {
        if (bus is null || !IsBusRemovable(bus.Id))
        {
            return;
        }

        switch (target)
        {
            case "master": bus.SendsToMaster = enabled; break;
            case "mon": bus.SendsToMonitor = enabled; break;
            case "stream": bus.SendsToStream = enabled; break;
            default: return;
        }

        BusOutputsChanged?.Invoke();
    }

    public void SetBusOutputGainDb(RoutingBus bus, double gainDb)
    {
        if (bus is null || !IsBusRemovable(bus.Id))
        {
            return;
        }

        var clamped = Math.Max(-60, Math.Min(10, gainDb));
        if (Math.Abs(bus.OutputGainDb - clamped) < 0.01)
        {
            return;
        }

        bus.OutputGainDb = clamped;
        BusOutputsChanged?.Invoke();
    }

    /// <summary>PFL: audition one bus on the monitor (exclusive; off = normal MON).</summary>
    public void SetListening(RoutingBus bus, bool listening)
    {
        if (bus is null)
        {
            return;
        }

        foreach (var other in BusHeaders)
        {
            if (!ReferenceEquals(other, bus) && other.IsListening)
            {
                other.IsListening = false;
            }
        }
        foreach (var ret in Returns) ret.IsListening = false;

        bus.IsListening = listening;
        if (FindReturn(bus.Id) is { } manualReturn) manualReturn.IsListening = listening;
        BusOutputsChanged?.Invoke();
        ListeningChanged?.Invoke();
    }

    public string? MonitorListenBusId =>
        BusHeaders.FirstOrDefault(bus => bus.IsListening)?.Id ?? Returns.FirstOrDefault(ret => ret.IsListening)?.BusId;

    /// <summary>Listen to a return that has no matrix column (Program-minus): exclusive with every bus listen.</summary>
    public void SetReturnListening(AudioReturnViewModel ret, bool listening)
    {
        if (ret is null) return;
        if (BusHeaders.FirstOrDefault(bus => string.Equals(bus.Id, ret.BusId, StringComparison.Ordinal)) is { } column)
        {
            SetListening(column, listening);
            return;
        }
        foreach (var bus in BusHeaders.Where(bus => bus.IsListening)) bus.IsListening = false;
        foreach (var other in Returns) other.IsListening = ReferenceEquals(other, ret) && listening;
        BusOutputsChanged?.Invoke();
        ListeningChanged?.Invoke();
    }

    // ---- Return buses ret-1..ret-4 (#1538, docs/reference/audio-returns.md) ----------------------------------------

    /// <summary>The four returns, Program-minus with nothing excluded until the operator changes them.</summary>
    public IReadOnlyList<AudioReturnViewModel> Returns { get; } =
        Enumerable.Range(1, 4).Select(number => new AudioReturnViewModel(number)).ToList();

    /// <summary>A return's mode, level, mute or exclude list changed (sync and save trigger).</summary>
    public event Action? ReturnsChanged;

    public AudioReturnViewModel? FindReturn(string busId) =>
        Returns.FirstOrDefault(ret => string.Equals(ret.BusId, busId, StringComparison.Ordinal));

    /// <summary>Manual mode gives the return a matrix column (its crosspoints, as an aux); Program-minus removes the
    /// column and its routes (the core mirrors the master sends instead).</summary>
    public void SetReturnManual(AudioReturnViewModel ret, bool manual)
    {
        if (ret is null || ret.IsManual == manual) return;
        ret.IsManual = manual;
        SyncReturnColumn(ret, raiseRouteChanges: true);
        ReturnsChanged?.Invoke();
    }

    public void SetReturnLevelDb(AudioReturnViewModel ret, double levelDb)
    {
        if (ret is null || !double.IsFinite(levelDb)) return;
        var clamped = Math.Clamp(levelDb, AudioReturnViewModel.MinLevelDb, AudioReturnViewModel.MaxLevelDb);
        if (Math.Abs(ret.LevelDb - clamped) < 0.01) return;
        ret.LevelDb = clamped;
        ReturnsChanged?.Invoke();
    }

    public void SetReturnMuted(AudioReturnViewModel ret, bool muted)
    {
        if (ret is null || ret.Muted == muted) return;
        ret.Muted = muted;
        ReturnsChanged?.Invoke();
    }

    public void SetReturnExcluded(AudioReturnViewModel ret, string stripId, bool excluded)
    {
        if (ret is null || string.IsNullOrWhiteSpace(stripId)) return;
        if (ret.SetExcluded(stripId, excluded)) ReturnsChanged?.Invoke();
    }

    /// <summary>#1538 phase 2: the return the Zoom feed sends to meeting B (null = no feed). The core keeps the
    /// "Zoom feed" strip out of it; its card shows that exclusion checked and locked. Display only: raises nothing.</summary>
    public void SetZoomFeedReturn(string? busId)
    {
        foreach (var ret in Returns)
            ret.SetLockedExclusion(string.Equals(ret.BusId, busId, StringComparison.Ordinal) ? ZoomFeedStripId : null);
    }

    /// <summary>The Zoom feed strip's id (<c>MixerChannelSetPolicy.ZoomFeedSourceId</c>).</summary>
    public const string ZoomFeedStripId = CoreVideoPro.MediaCore.Services.MixerChannelSetPolicy.ZoomFeedSourceId;

    /// <summary>The returns for the core sync and the saved preferences.</summary>
    public IReadOnlyList<AudioReturnSetting> BuildReturns() =>
        Returns.Select(ret => new AudioReturnSetting(ret.BusId, ret.Mode,
            ret.ExcludedStripIds.OrderBy(id => id, StringComparer.Ordinal).ToList(), ret.LevelDb, ret.Muted)).ToList();

    /// <summary>Restores saved returns (not an operator edit: raises nothing). Unknown bus ids are ignored; a return
    /// missing from <paramref name="saved"/> keeps its defaults.</summary>
    public void RestoreReturns(IEnumerable<AudioReturnSetting>? saved)
    {
        if (saved is null) return;
        foreach (var setting in saved)
        {
            if (FindReturn(setting.BusId) is not { } ret) continue;
            ret.IsManual = string.Equals(setting.Mode, AudioReturnViewModel.ManualMode, StringComparison.Ordinal);
            ret.LevelDb = double.IsFinite(setting.LevelDb)
                ? Math.Clamp(setting.LevelDb, AudioReturnViewModel.MinLevelDb, AudioReturnViewModel.MaxLevelDb)
                : 0;
            ret.Muted = setting.Muted;
            ret.ReplaceExcluded(setting.Exclude ?? []);
            SyncReturnColumn(ret, raiseRouteChanges: false);
        }
    }

    /// <summary>Copies the newest core meter reading of each return. A return missing from one frame keeps its last
    /// reading for <see cref="AudioReturnViewModel.MeterHoldMs"/> before every value turns "—".</summary>
    public void ApplyReturnMeters(IReadOnlyDictionary<string, (double? Peak, double? LufsS, double? LufsI, double? TruePeak)> readings,
        long now)
    {
        foreach (var ret in Returns)
        {
            if (readings.TryGetValue(ret.BusId, out var reading))
                ret.ApplyMeter(reading.Peak, reading.LufsS, reading.LufsI, reading.TruePeak, now);
            else
                ret.MeterMissing(now);
        }
    }

    /// <summary>The core stopped metering: every return reads "—" at once.</summary>
    public void ClearReturnMeters()
    {
        foreach (var ret in Returns) ret.ClearMeter();
    }

    private void SyncReturnColumn(AudioReturnViewModel ret, bool raiseRouteChanges)
    {
        var column = BusHeaders.FirstOrDefault(bus => string.Equals(bus.Id, ret.BusId, StringComparison.Ordinal));
        if (ret.IsManual && column is null)
        {
            var bus = new RoutingBus(ret.BusId, ret.Label);
            BusHeaders.Add(bus);
            foreach (var row in Rows)
            {
                row.Cells.Add(new AudioRoutingCrosspointViewModel(row.SourceId, row.SourceLabel, bus));
            }
            OnPropertyChanged(nameof(BusHeaders));
        }
        else if (!ret.IsManual && column is not null)
        {
            foreach (var row in Rows)
            {
                var cell = row.Cells.FirstOrDefault(c => ReferenceEquals(c.Bus, column));
                if (cell is null) continue;
                if (cell.IsRouted)
                {
                    cell.IsRouted = false;
                    if (raiseRouteChanges) RouteChanged?.Invoke(cell);
                }
                if (ReferenceEquals(SelectedCrosspoint, cell)) SelectedCrosspoint = null;
                row.Cells.Remove(cell);
            }
            BusHeaders.Remove(column);
            OnPropertyChanged(nameof(BusHeaders));
            RefreshBusRoutedCounts();
        }
    }

    /// <summary>The bus→bus sends for the core sync, derived from the card toggles.</summary>
    public IReadOnlyList<(string FromBusId, string ToBusId, double GainDb)> BuildBusSends()
    {
        var sends = new List<(string, string, double)>();
        foreach (var bus in BusHeaders)
        {
            if (!IsBusRemovable(bus.Id))
            {
                continue;
            }
            if (bus.SendsToMaster)
            {
                sends.Add((bus.Id, "master", bus.OutputGainDb));
            }
            if (bus.SendsToMonitor)
            {
                sends.Add((bus.Id, "mon", bus.OutputGainDb));
            }
            if (bus.SendsToStream)
            {
                sends.Add((bus.Id, "stream", bus.OutputGainDb));
            }
        }

        return sends;
    }

    /// <summary>
    /// U2: keep each bus's RoutedSourceCount fresh so the bus cards can say
    /// "N sources routed" without their own matrix scan. Called after every
    /// route mutation (toggle/clear/remove/apply/build). Cheap: rows × buses.
    /// RoutingBus.RoutedSourceCount only notifies on an actual value change.
    /// </summary>
    public void RefreshBusRoutedCounts()
    {
        foreach (var bus in BusHeaders)
        {
            var count = 0;
            foreach (var row in Rows)
            {
                foreach (var cell in row.Cells)
                {
                    if (cell.IsRouted && ReferenceEquals(cell.Bus, bus))
                    {
                        count++;
                    }
                }
            }

            bus.RoutedSourceCount = count;
        }
    }
}
