using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Audio return buses ret-1..ret-4 (#1538, docs/reference/audio-returns.md): edits sync to the core and are saved; the
/// A1 Returns group meters each return from the core's <c>audio-meters</c> bus readings, at most ~12 times a second.
/// </summary>
public sealed partial class StudioViewModel
{
    private const long ReturnMeterIntervalMs = 80;
    private long _lastReturnMeterAt;

    private void OnAudioReturnsChanged()
    {
        LaunchLog.Write("audio: returns " + string.Join("; ", AudioRoutingMatrix.BuildReturns().Select(ret =>
            $"{ret.BusId} {ret.Mode} {ret.LevelDb:0.0}dB{(ret.Muted ? " muted" : "")} exclude=[{string.Join(",", ret.Exclude)}]")));
        SaveProductionOutputPreferences();
        _ = TrySyncMediaCoreAsync();
    }

    /// <summary>The returns with their excluded strips as the core names them: the matrix keeps Show Input row ids
    /// (input:N, so an exclusion follows the slot), the core mixes by the source each row resolves to.</summary>
    internal IReadOnlyList<AudioReturnSetting> AudioReturnsForCore() =>
        AudioRoutingMatrix.BuildReturns()
            .Select(ret => ret with
            {
                Exclude = ret.Exclude.Select(ResolveAudioRoutingMatrixSourceId)
                    .Where(id => !string.IsNullOrWhiteSpace(id)).Distinct(StringComparer.Ordinal).ToList()
            })
            .ToList();

    /// <summary>The returns as control state (<c>state.audioReturns</c>), strip ids as the core names them.</summary>
    internal IReadOnlyList<ControlAudioReturnState> AudioReturnsForControl()
    {
        try
        {
            return AudioReturnsForCore()
                .Select(ret => new ControlAudioReturnState(ret.BusId, ret.Mode, ret.LevelDb, ret.Muted, ret.Exclude))
                .ToList();
        }
        catch (InvalidOperationException)
        {
            return []; // the matrix rebuilt on the UI thread mid-read: the next state push carries it
        }
    }

    private void PublishAudioReturnMeters(CoreAudioMetersEvent frame)
    {
        var now = Environment.TickCount64;
        if (now - Interlocked.Read(ref _lastReturnMeterAt) < ReturnMeterIntervalMs) return;
        Interlocked.Exchange(ref _lastReturnMeterAt, now);
        var readings = AudioReturnMeterReadings.From(frame);
        RunOnUiThread(() => AudioRoutingMatrix.ApplyReturnMeters(readings));
    }

    private void ClearAudioReturnMeters() =>
        RunOnUiThread(() => AudioRoutingMatrix.ApplyReturnMeters(
            new Dictionary<string, (double?, double?, double?, double?)>(StringComparer.Ordinal)));
}

/// <summary>The return bus readings of one meter frame, keyed by bus id.</summary>
public static class AudioReturnMeterReadings
{
    public static IReadOnlyDictionary<string, (double? Peak, double? LufsS, double? LufsI, double? TruePeak)> From(CoreAudioMetersEvent frame)
    {
        var readings = new Dictionary<string, (double?, double?, double?, double?)>(StringComparer.Ordinal);
        foreach (var bus in frame.Buses)
        {
            if (!bus.Id.StartsWith("ret-", StringComparison.Ordinal)) continue;
            readings[bus.Id] = (bus.PeakDbfs, bus.LufsS, bus.LufsI, bus.TruePeakDbfs);
        }
        return readings;
    }
}

/// <summary>Maps the saved returns to and from the matrix's settings.</summary>
public static class AudioReturnPreferences
{
    public static List<AudioReturnPreference> ToPreferences(IEnumerable<AudioReturnSetting> returns) =>
        returns.Select(ret => new AudioReturnPreference
        {
            BusId = ret.BusId,
            Mode = ret.Mode,
            Exclude = ret.Exclude.ToList(),
            LevelDb = ret.LevelDb,
            Muted = ret.Muted
        }).ToList();

    public static IReadOnlyList<AudioReturnSetting>? FromPreferences(IEnumerable<AudioReturnPreference>? saved) =>
        saved?.Where(ret => ret is not null && !string.IsNullOrWhiteSpace(ret.BusId))
            .Select(ret => new AudioReturnSetting(ret.BusId, ret.Mode ?? AudioReturnViewModel.ProgramMinusMode,
                (IReadOnlyList<string>?)ret.Exclude ?? [], ret.LevelDb, ret.Muted))
            .ToList();
}
