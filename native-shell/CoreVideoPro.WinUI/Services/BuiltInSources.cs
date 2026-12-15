using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Sources the core generates itself and that are always available (#1429). Today that is
/// <b>Bars &amp; tone</b>: SMPTE RP 219 bars plus a 1 kHz tone. In the shell it is a capture-family
/// device with the fixed id <see cref="BarsToneDeviceId"/>, so it routes, Takes, sits on the
/// wall and records through the same paths as a browser source (canonical id
/// <c>capture:builtin.bars</c>, a <c>capture-input</c> route). Nothing connects it: the core
/// puts it on its source bus only while a route or the wall names it.
/// </summary>
public static class BuiltInSources
{
    public const string BarsToneDeviceId = "builtin.bars";
    public const string BarsToneSourceId = "capture:" + BarsToneDeviceId;
    public const string BarsToneName = "Bars & tone";
    public const string Group = "Built in";

    /// <summary>The two tone levels the source offers: −20 dBFS (default) and −18 dBFS (EBU).</summary>
    public const double DefaultToneLevelDbfs = -20.0;
    public const double EbuToneLevelDbfs = -18.0;

    public static bool IsBuiltIn(string? deviceId) =>
        string.Equals(deviceId, BarsToneDeviceId, StringComparison.Ordinal);

    public static double NormalizeToneLevel(double dbfs) =>
        dbfs == EbuToneLevelDbfs ? EbuToneLevelDbfs : DefaultToneLevelDbfs;

    /// <summary>The mixer channel ids Bars &amp; tone needs: its <c>capture:builtin.bars</c> strip
    /// whenever a Show Input slot holds it or a route names it. The core decides when the tone
    /// actually plays (only while the source is on Program); the strip carries the operator's
    /// fader, mute and sends like any other source.</summary>
    public static IReadOnlyList<string> BarsToneAudioSourceIds(
        IEnumerable<ShowInputSlot> showInputs,
        params IEnumerable<SourceRoute>[] routeSets)
    {
        var used = showInputs.Any(slot => slot.Kind == ShowInputKind.BarsTone && IsBuiltIn(slot.CaptureDeviceId)) ||
            routeSets.Any(routes => routes.Any(route => IsBuiltIn(route.CaptureDeviceId)));
        return used ? [BarsToneSourceId] : [];
    }

    /// <summary>Unity sends to the Program buses for a built-in source's strip, the same defaults a
    /// capture or media source gets; an operator's explicit send for a bus is kept.</summary>
    public static IReadOnlyList<MediaCoreAudioRoutingSendWire> EnsureDefaultAudioRoutingSends(
        IReadOnlyList<MediaCoreAudioRoutingSendWire> sends,
        IReadOnlyList<string> builtInSourceIds)
    {
        if (builtInSourceIds.Count == 0)
        {
            return sends;
        }

        string[] requiredBusIds = ["master", "pgm-l", "pgm-r", "stream", "mon"];
        var completed = sends.ToList();
        foreach (var sourceId in builtInSourceIds)
        {
            foreach (var busId in requiredBusIds)
            {
                if (!completed.Any(send =>
                        string.Equals(send.SourceId, sourceId, StringComparison.Ordinal) &&
                        string.Equals(send.BusId, busId, StringComparison.OrdinalIgnoreCase)))
                {
                    completed.Add(new MediaCoreAudioRoutingSendWire(sourceId, busId, 0));
                }
            }
        }

        return completed;
    }

    public static CaptureDevice CreateBarsToneDevice() => new()
    {
        Id = BarsToneDeviceId,
        NativeDeviceId = BarsToneDeviceId,
        Vendor = "builtin",
        Name = BarsToneName,
        Inputs = [new CaptureDeviceInput { Id = "bars", Label = "SMPTE RP 219 bars, 1 kHz tone" }],
        SelectedInputId = "bars",
        Width = 1920,
        Height = 1080,
        FrameRate = 60,
        ConnectionState = CaptureConnectionState.Connected,
        SignalPresent = true
    };
}
