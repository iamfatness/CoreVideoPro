using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// One audio return bus (<c>ret-1..ret-4</c>, #1538, docs/reference/audio-returns.md): Program minus the excluded strips
/// (the default) or a manual bus whose crosspoints are matrix cells. Level, mute and the exclude list sync to the core on
/// <c>sync-audio-routing-matrix</c>; the meter values come from the core's <c>audio-meters</c> bus readings (null = "—").
/// Edits go through <see cref="AudioRoutingMatrixViewModel"/> so they raise its <c>ReturnsChanged</c>.
/// </summary>
public sealed partial class AudioReturnViewModel : ObservableObject
{
    public const string ProgramMinusMode = "program-minus";
    public const string ManualMode = "manual";
    public const double MinLevelDb = -60;
    public const double MaxLevelDb = 10;

    private readonly HashSet<string> _excluded = new(StringComparer.Ordinal);

    public AudioReturnViewModel(int number)
    {
        Number = number;
        BusId = $"ret-{number}";
        Label = $"RET {number}";
    }

    public int Number { get; }
    public string BusId { get; }
    public string Label { get; }

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(Mode), nameof(ModeLabel), nameof(IsProgramMinus))]
    private bool _isManual;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(LevelLabel))]
    private double _levelDb;

    [ObservableProperty]
    private bool _muted;

    /// <summary>The local monitor auditions this return (exclusive with every bus listen).</summary>
    [ObservableProperty]
    private bool _isListening;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(PeakLabel), nameof(MeterFraction), nameof(MeterLevel))]
    private double? _peakDbfs;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(LufsSLabel))]
    private double? _lufsS;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(LufsILabel))]
    private double? _lufsI;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(TruePeakLabel))]
    private double? _truePeakDbfs;

    public bool IsProgramMinus => !IsManual;
    public string Mode => IsManual ? ManualMode : ProgramMinusMode;
    public string ModeLabel => IsManual ? "Manual" : "Program −";
    public string LevelLabel => FormatDb(LevelDb, " dB");
    public string PeakLabel => Dash(PeakDbfs, " dBFS");
    public string LufsSLabel => Dash(LufsS, " LUFS-S");
    public string LufsILabel => Dash(LufsI, " LUFS-I");
    public string TruePeakLabel => Dash(TruePeakDbfs, " dBTP");

    /// <summary>The peak as a 0..1 bar over -60..0 dBFS (0 when not measured).</summary>
    public double MeterFraction => PeakDbfs is { } peak ? Math.Clamp((peak + 60) / 60, 0, 1) : 0;

    /// <summary>The meter bar's level on the 0-100 scale <c>AudioLevelMeter</c> takes.</summary>
    public double MeterLevel => MeterFraction * 100;

    /// <summary>A reading survives this long when a meter frame leaves the return out, so the values never blink to "—".</summary>
    internal const long MeterHoldMs = 1000;
    private long? _lastMeterAt;

    /// <summary>The operator's exclude list (synced and saved). The core's own exclusion is not in it.</summary>
    public IReadOnlyCollection<string> ExcludedStripIds => _excluded;

    /// <summary>The strip the core keeps out of this return whatever the operator chose (#1538 phase 2: the Zoom feed's
    /// sound back while the feed sends this return to meeting B, in Program-minus and manual mode). Shown checked and
    /// locked; never synced or saved (the core enforces it).</summary>
    public string? LockedExcludedStripId { get; private set; }

    public bool Excludes(string stripId) => _excluded.Contains(stripId) || IsLockedExclusion(stripId);

    public bool IsLockedExclusion(string stripId) =>
        LockedExcludedStripId is { } locked && string.Equals(locked, stripId, StringComparison.Ordinal);

    public string ExcludeLabel
    {
        get
        {
            var count = _excluded.Count + (LockedExcludedStripId is { } locked && !_excluded.Contains(locked) ? 1 : 0);
            return count == 0 ? "Exclude" : $"Exclude ({count})";
        }
    }

    internal void SetLockedExclusion(string? stripId)
    {
        var value = string.IsNullOrWhiteSpace(stripId) ? null : stripId;
        if (string.Equals(LockedExcludedStripId, value, StringComparison.Ordinal)) return;
        LockedExcludedStripId = value;
        OnPropertyChanged(nameof(LockedExcludedStripId));
        OnPropertyChanged(nameof(ExcludeLabel));
    }

    internal bool SetExcluded(string stripId, bool excluded)
    {
        var changed = excluded ? _excluded.Add(stripId) : _excluded.Remove(stripId);
        if (changed) OnPropertyChanged(nameof(ExcludeLabel));
        return changed;
    }

    internal void ReplaceExcluded(IEnumerable<string> stripIds)
    {
        _excluded.Clear();
        foreach (var id in stripIds.Where(id => !string.IsNullOrWhiteSpace(id))) _excluded.Add(id);
        OnPropertyChanged(nameof(ExcludeLabel));
    }

    /// <summary>The core's meter reading for this bus.</summary>
    internal void ApplyMeter(double? peakDbfs, double? lufsS, double? lufsI, double? truePeakDbfs, long now)
    {
        _lastMeterAt = now;
        ApplyMeter(peakDbfs, lufsS, lufsI, truePeakDbfs);
    }

    /// <summary>A meter frame without this return: keep the last reading for <see cref="MeterHoldMs"/>, then show "—".</summary>
    internal void MeterMissing(long now)
    {
        if (_lastMeterAt is { } at && now - at < MeterHoldMs) return;
        ClearMeter();
    }

    internal void ClearMeter()
    {
        _lastMeterAt = null;
        ApplyMeter(null, null, null, null);
    }

    private void ApplyMeter(double? peakDbfs, double? lufsS, double? lufsI, double? truePeakDbfs)
    {
        PeakDbfs = peakDbfs;
        LufsS = lufsS;
        LufsI = lufsI;
        TruePeakDbfs = truePeakDbfs;
    }

    private static string Dash(double? value, string unit) =>
        value is { } v && double.IsFinite(v) && v > SilenceFloorDb ? FormatDb(v, unit) : "—";

    /// <summary>At or below this the core is reporting silence (its floor is -120); show "—" like the master meters.</summary>
    internal const double SilenceFloorDb = -119.0;

    private static string FormatDb(double value, string unit) =>
        value.ToString("0.0", CultureInfo.InvariantCulture).Replace("-", "−", StringComparison.Ordinal) + unit;
}

/// <summary>One return as the core sync and the saved preferences carry it.</summary>
public sealed record AudioReturnSetting(string BusId, string Mode, IReadOnlyList<string> Exclude, double LevelDb, bool Muted);
