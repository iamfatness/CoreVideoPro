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
    [NotifyPropertyChangedFor(nameof(PeakLabel), nameof(MeterFraction))]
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

    public IReadOnlyCollection<string> ExcludedStripIds => _excluded;

    public bool Excludes(string stripId) => _excluded.Contains(stripId);

    public string ExcludeLabel => _excluded.Count == 0 ? "Exclude" : $"Exclude ({_excluded.Count})";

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

    /// <summary>The core's meter reading for this bus, or null when the bus was not in the newest frame.</summary>
    internal void ApplyMeter(double? peakDbfs, double? lufsS, double? lufsI, double? truePeakDbfs)
    {
        PeakDbfs = peakDbfs;
        LufsS = lufsS;
        LufsI = lufsI;
        TruePeakDbfs = truePeakDbfs;
    }

    private static string Dash(double? value, string unit) =>
        value is { } v && double.IsFinite(v) ? FormatDb(v, unit) : "—";

    private static string FormatDb(double value, string unit) =>
        value.ToString("0.0", CultureInfo.InvariantCulture).Replace("-", "−", StringComparison.Ordinal) + unit;
}

/// <summary>One return as the core sync and the saved preferences carry it.</summary>
public sealed record AudioReturnSetting(string BusId, string Mode, IReadOnlyList<string> Exclude, double LevelDb, bool Muted);
