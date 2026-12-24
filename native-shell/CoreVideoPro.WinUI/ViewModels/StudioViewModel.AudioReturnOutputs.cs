using System.ComponentModel;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Audio return device outputs on the Output page (#1538 spec §6.2, docs/reference/audio-returns.md): one row per return
/// bus. The device choice is saved; On is not restored at launch (an operator turns an output on in the show). Status
/// and latency come from the core's snapshot; the counters of every output the core runs go to perf.log every 10 s.
/// </summary>
public sealed partial class StudioViewModel
{
    private static readonly TimeSpan ReturnOutputPerfInterval = TimeSpan.FromSeconds(10);
    private DateTimeOffset _lastReturnOutputPerfAt = DateTimeOffset.MinValue;
    private bool _returnOutputsWired;
    private bool _restoringReturnOutputs;

    public IReadOnlyList<AudioReturnOutputViewModel> AudioReturnOutputs { get; } =
        Enumerable.Range(1, 4).Select(number => new AudioReturnOutputViewModel(number)).ToList();

    private void WireAudioReturnOutputs()
    {
        if (_returnOutputsWired) return;
        _returnOutputsWired = true;
        AudioRenderDevices.CollectionChanged += (_, _) => RefreshReturnOutputDevices();
        foreach (var row in AudioReturnOutputs) row.PropertyChanged += OnReturnOutputRowChanged;
        RefreshReturnOutputDevices();
    }

    private void RefreshReturnOutputDevices()
    {
        foreach (var row in AudioReturnOutputs) row.SetDevices(AudioRenderDevices);
    }

    private void OnReturnOutputRowChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_restoringReturnOutputs || sender is not AudioReturnOutputViewModel row) return;
        if (e.PropertyName is not (nameof(AudioReturnOutputViewModel.DeviceId) or nameof(AudioReturnOutputViewModel.IsOn))) return;
        LaunchLog.Write($"audio: return output {row.BusId} {(row.IsOn ? "on" : "off")} device='{row.DeviceName}'");
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    /// <summary>The rows as the core sync carries them.</summary>
    internal IReadOnlyList<MediaCoreAudioReturnOutputWire> AudioReturnOutputWires() =>
        AudioReturnOutputs.Select(row => row.ToWire()).ToList();

    /// <summary>Copies the core's measured state into the rows and logs every output's counters to perf.log.</summary>
    private void ApplyAudioReturnOutputSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var outputs = snapshot.AudioRoutingMatrix?.ReturnOutputs ?? [];
        foreach (var row in AudioReturnOutputs)
            row.Core = outputs.FirstOrDefault(output => string.Equals(output.BusId, row.BusId, StringComparison.Ordinal));
        var now = DateTimeOffset.UtcNow;
        if (outputs.Count == 0 || now - _lastReturnOutputPerfAt < ReturnOutputPerfInterval) return;
        _lastReturnOutputPerfAt = now;
        foreach (var output in outputs)
            DiagnosticLog.Write("perf.log", AudioReturnOutputPerfLine(output));
    }

    internal static string AudioReturnOutputPerfLine(NativeMediaCoreAudioReturnOutput output) =>
        FormattableString.Invariant(
            $"audio return output {output.BusId} state={output.State} device='{output.DeviceName}' mode={(output.Exclusive ? "exclusive" : "shared")} rate={output.DeviceSampleRate} latencyMs={output.LatencyMs:F1} underruns={output.Underruns} underrunFrames={output.UnderrunFrames} overrunFrames={output.OverrunFrames} driftPpm={output.DriftPpm:F1} correctionPpm={output.CorrectionPpm:F1} retries={output.Retries}{(output.Error.Length > 0 ? " error='" + output.Error + "'" : "")}");

    private List<AudioReturnOutputPreference> AudioReturnOutputPreferences() =>
        AudioReturnOutputs
            .Where(row => row.DeviceId.Length > 0)
            .Select(row => new AudioReturnOutputPreference { BusId = row.BusId, DeviceId = row.DeviceId, DeviceName = row.DeviceName })
            .ToList();

    private void RestoreAudioReturnOutputs(IEnumerable<AudioReturnOutputPreference>? saved)
    {
        _restoringReturnOutputs = true;
        try
        {
            foreach (var pref in saved ?? [])
            {
                if (pref is null || AudioReturnOutputs.FirstOrDefault(row => row.BusId == pref.BusId) is not { } row) continue;
                row.RestoreDevice(pref.DeviceId, pref.DeviceName);
            }
            WireAudioReturnOutputs();
        }
        finally
        {
            _restoringReturnOutputs = false;
        }
    }
}
