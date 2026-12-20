using System.Text.Json;

namespace CoreVideoPro.Control;

/// <summary>One source strip on the meters channel (remote protocol v0, section 3). Every field carries what its
/// name says, or null when the shell has no such measurement (never a floor or a substitute: issue #1469).</summary>
/// <remarks>All of these are POST-fader (owner ruling 2026-12-19: what the channel contributes), from the fast meter
/// frames and from the snapshot fallback alike. <paramref name="InputPeakDbfs"/> / <paramref name="InputRmsDbfs"/> are the
/// PRE-fader input (the signal pre-fader listen plays), null when not measured (always, on the snapshot fallback).</remarks>
public sealed record ControlStripMeter(
    string SourceId,
    double? PeakDbfs,
    double? RmsDbfs,
    double? LufsM,
    double? LufsS,
    double? TruePeakDbfs,
    double? InputPeakDbfs = null,
    double? InputRmsDbfs = null);

/// <summary>One bus on the meters channel. Same rule: null when not measured.</summary>
public sealed record ControlBusMeter(
    string BusId,
    double? PeakDbfs,
    double? RmsDbfs,
    double? LufsM,
    double? LufsS,
    double? LufsI,
    double? TruePeakDbfs);

/// <summary>What a meter source reads at one instant. <paramref name="Revision"/> moves (upwards) only when the source
/// received new measurements; it becomes the frame's seq. Frames add the type and time.</summary>
public sealed record ControlMeterReading(IReadOnlyList<ControlStripMeter> Strips, IReadOnlyList<ControlBusMeter> Buses, long Revision = 0)
{
    public static ControlMeterReading Empty { get; } = new([], []);
}

/// <summary><c>{type: "meters", seq, t, strips, buses}</c>; <see cref="Seq"/> is the source revision, <see cref="T"/> Unix time in ms.</summary>
public sealed record ControlMeterFrame(long Seq, long T, IReadOnlyList<ControlStripMeter> Strips, IReadOnlyList<ControlBusMeter> Buses)
{
    public string ToJson() => JsonSerializer.Serialize(new { type = "meters", seq = Seq, t = T, strips = Strips, buses = Buses }, ControlJson.Options);
}

/// <summary>Implemented by a surface that can read live audio meters. Called from a transport thread at the meter
/// rate (25 Hz): it must be a cheap read of already published data, never a UI-thread hop or a core round-trip.</summary>
public interface IControlMeterSource
{
    ControlMeterReading ReadMeters();
}
