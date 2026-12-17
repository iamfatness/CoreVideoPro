using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

// Bars & tone (#1429): the tone level is a setting on the source. −20 dBFS by default,
// −18 dBFS (EBU) as the alternative; persisted with the production output preferences and
// sent to the core as `set-bars-tone` on every sync while the source is in use.
public sealed partial class StudioViewModel
{
    private double _barsToneLevelDbfs = BuiltInSources.DefaultToneLevelDbfs;

    public static IReadOnlyList<double> BarsToneLevelChoices { get; } =
        [BuiltInSources.DefaultToneLevelDbfs, BuiltInSources.EbuToneLevelDbfs];

    public static string FormatBarsToneLevel(double dbfs) =>
        BuiltInSources.NormalizeToneLevel(dbfs) == BuiltInSources.EbuToneLevelDbfs
            ? "Tone −18 dBFS (EBU)"
            : "Tone −20 dBFS";

    public double BarsToneLevelDbfs
    {
        get => _barsToneLevelDbfs;
        set
        {
            var next = BuiltInSources.NormalizeToneLevel(value);
            if (_barsToneLevelDbfs == next) return;
            _barsToneLevelDbfs = next;
            OnPropertyChanged();
            OnPropertyChanged(nameof(BarsToneLevelLabel));
            LaunchLog.Write($"bars-tone: level set to {next} dBFS");
            SaveProductionOutputPreferences();
            QueueProductionSyncRetry("bars-tone-level");
        }
    }

    public string BarsToneLevelLabel => FormatBarsToneLevel(_barsToneLevelDbfs);

    /// <summary>The level to send this sync, or null while nothing uses Bars &amp; tone, so an
    /// unused source adds no command to the sync.</summary>
    private double? BarsToneLevelForSync(IReadOnlyList<string> barsToneAudioSourceIds) =>
        barsToneAudioSourceIds.Count > 0 ? _barsToneLevelDbfs : null;

    private void LoadBarsTonePreferences(ProductionOutputPreferences preferences)
    {
        _barsToneLevelDbfs = BuiltInSources.NormalizeToneLevel(preferences.BarsToneLevelDbfs);
        OnPropertyChanged(nameof(BarsToneLevelDbfs));
        OnPropertyChanged(nameof(BarsToneLevelLabel));
    }
}
