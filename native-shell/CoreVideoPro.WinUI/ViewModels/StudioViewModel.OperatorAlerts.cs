using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Microsoft.UI.Xaml.Media;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Operator alerts (#1562, owner ruling 2026-12-24): the Studio footer's MEMORY cell beside DROPPED, the PROGRAM cell's
/// health line while Program sources are not drawing, and the <c>alerts</c> node of control state. Strangler partial; the projection lives in
/// <see cref="OperatorAlertsPresenter"/>. UI thread only; bound properties change only when their value does
/// (0xc000027b rules).
/// </summary>
public sealed partial class StudioViewModel
{
    private readonly OperatorAlertsPresenter _operatorAlerts = new();

    /// <summary>Raised on the UI thread when an alert appears, changes or clears (a control state push).</summary>
    public event Action? OperatorAlertsChanged;

    internal OperatorAlertsPresenter OperatorAlerts => _operatorAlerts;
    // The MEMORY cell's label, value and bar are the performance strip's (StudioViewModel.Performance.cs); its colour is this level.
    public Brush MemoryStatBrush => AlertBrush(_operatorAlerts.MemoryLevel);
    public string SourcesStatValue => _operatorAlerts.SourcesValue;
    public string SourcesStatDetail => _operatorAlerts.SourcesDetail;
    public Brush SourcesStatBrush => AlertBrush(_operatorAlerts.SourcesLevel);
    /// <summary>The PROGRAM cell's health line shows the sources not drawing (red) instead of its usual health label.</summary>
    public bool SourcesAlertVisible => _operatorAlerts.SourcesNotDrawing > 0;
    public bool SourcesAlertHidden => _operatorAlerts.SourcesNotDrawing == 0;

    internal ControlAlertsState OperatorAlertsForControl() => _operatorAlerts.ToControlState();

    // Read on the UI thread by x:Bind (brushes are created there, as TransportFormatting.HealthBrush does).
    private static Brush AlertBrush(OperatorAlertLevel level) => new SolidColorBrush(level switch
    {
        OperatorAlertLevel.Warning => Windows.UI.Color.FromArgb(255, 240, 168, 92),   // the footer's amber
        OperatorAlertLevel.Error => Windows.UI.Color.FromArgb(255, 240, 98, 92),
        _ => Windows.UI.Color.FromArgb(255, 0xE9, 0xED, 0xEF),                       // StudioTextBrush
    });

    private void ApplyOperatorAlertsSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var wasMemory = _operatorAlerts.MemoryLevel;
        var wasSources = _operatorAlerts.SourcesValue;
        var wasOutputs = _operatorAlerts.OutputsWithoutPicture;
        if (!_operatorAlerts.Apply(snapshot.OperatorAlerts, OperatorAlertSourceName)) return;
        OnPropertyChanged(nameof(MemoryStatBrush));
        OnPropertyChanged(nameof(MemoryStatLabelBrush));
        OnPropertyChanged(nameof(SourcesStatValue));
        OnPropertyChanged(nameof(SourcesStatDetail));
        OnPropertyChanged(nameof(SourcesStatBrush));
        OnPropertyChanged(nameof(SourcesAlertVisible));
        OnPropertyChanged(nameof(SourcesAlertHidden));
        if (wasMemory != _operatorAlerts.MemoryLevel)
            LaunchLog.Write($"alerts: memory {_operatorAlerts.MemoryLevel} {_operatorAlerts.MemoryValue}");
        if (wasSources != _operatorAlerts.SourcesValue)
            LaunchLog.Write($"alerts: program sources {_operatorAlerts.SourcesValue} {_operatorAlerts.SourcesDetail}");
        if (wasOutputs != _operatorAlerts.OutputsWithoutPicture)
            LaunchLog.Write(_operatorAlerts.OutputsWithoutPicture.Length == 0
                ? "alerts: outputs carry Program"
                : $"alerts: no Program picture in {_operatorAlerts.OutputsWithoutPicture}");
        OperatorAlertsChanged?.Invoke();
    }

    private string? OperatorAlertSourceName(string sourceId)
    {
        if (EffectiveSourceDisplayNames.TryGetValue(sourceId, out var typed) && !string.IsNullOrWhiteSpace(typed)) return typed;
        var name = DefaultSourceDisplayName(sourceId, RawSourceNameFor(sourceId));
        return string.IsNullOrWhiteSpace(name) ? null : name;
    }
}
