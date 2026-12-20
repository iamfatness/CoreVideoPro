using System.Diagnostics;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>
/// The latest fast meter frames from the core (<c>audio-meters</c>, ~26 Hz), for readers that poll at their own rate
/// (the remote <c>/ws/meters</c> loop and the gateway client, 25 Hz each). The core and a reader are not phase-locked, so
/// a reader that only took the newest frame would sometimes skip one and lose its peak. <see cref="Read"/> therefore
/// merges every frame that ARRIVED within the reader's window: peak and true peak are the maximum, RMS the
/// energy mean (weighted by each frame's window), LUFS and the monitor state the newest. Nothing is held or decayed:
/// ballistics stay a UI concern. Thread-safe; publish and read are short locks over a small ring.
/// </summary>
public sealed class AudioMeterFeed
{
    /// <summary>A reader asking for a window gets nothing when the newest frame is older than this: a stopped or
    /// restarting core must read as "no meters", never as its last frame frozen.</summary>
    public static readonly TimeSpan StaleAfter = TimeSpan.FromMilliseconds(500);

    private const int Capacity = 16;
    private readonly object _gate = new();
    private readonly (CoreAudioMetersEvent Frame, long At)[] _ring = new (CoreAudioMetersEvent, long)[Capacity];
    private int _count;
    private int _next;

    /// <summary>Raised after every publish, on the publisher's thread (the core's stdout reader): handlers must be cheap
    /// and marshal anything else.</summary>
    public event Action<CoreAudioMetersEvent>? Published;

    /// <summary>Raised after <see cref="Clear"/> (a new core): derived state (pflLive) must forget the old core too.</summary>
    public event Action? Cleared;

    /// <summary>Raised once when frames STOP without a core restart (a hung core, a dead pipe): the newest frame became
    /// older than <see cref="StaleAfter"/>. <see cref="Revision"/> moves with it, so /ws/meters and the gateway send the
    /// frame that shows it (the snapshot fallback); derived state (pflLive) goes unknown. A new frame re-arms it.</summary>
    public event Action? WentStale;

    private bool _staleReported;

    private long _revision;

    /// <summary>Moves on every publish and on <see cref="Clear"/>: a /ws/meters reader sends a frame only when the meter
    /// source's revision moved, so this is what keeps the remote meters at the core's rate.</summary>
    public long Revision => Interlocked.Read(ref _revision);

    public void Publish(CoreAudioMetersEvent frame) => Publish(frame, Stopwatch.GetTimestamp());

    public void Publish(CoreAudioMetersEvent frame, long timestamp)
    {
        lock (_gate)
        {
            _ring[_next] = (frame, timestamp);
            _next = (_next + 1) % Capacity;
            _count = Math.Min(_count + 1, Capacity);
            _staleReported = false;
        }
        Interlocked.Increment(ref _revision);
        try { Published?.Invoke(frame); } catch { }
    }

    /// <summary>Forget every frame. Called when a new core generation starts (the bridge's ProfileChanged): an old core's
    /// last frames must never be merged into, or stand in for, the new core's.</summary>
    public void Clear()
    {
        lock (_gate) { _count = 0; _next = 0; Array.Clear(_ring); }
        Interlocked.Increment(ref _revision);
        try { Cleared?.Invoke(); } catch { }
    }

    /// <summary>Checks for frames having stopped (call it on a timer; the clock is injectable). Returns true, moves
    /// <see cref="Revision"/> and raises <see cref="WentStale"/> exactly once per stall.</summary>
    public bool CheckStale() => CheckStale(Stopwatch.GetTimestamp());

    public bool CheckStale(long now)
    {
        lock (_gate)
        {
            if (_count == 0 || _staleReported) return false;
            var newest = _ring[(_next - 1 + Capacity) % Capacity].At;
            if (Elapsed(newest, now) <= StaleAfter) return false;
            _staleReported = true;
        }
        Interlocked.Increment(ref _revision);
        try { WentStale?.Invoke(); } catch { }
        return true;
    }

    public CoreAudioMetersEvent? Read(TimeSpan window) => Read(window, Stopwatch.GetTimestamp());

    /// <summary>The frames that arrived within <paramref name="window"/> before <paramref name="now"/> merged into one
    /// (at least the newest frame), or null when there is none or the newest is older than <see cref="StaleAfter"/>.</summary>
    public CoreAudioMetersEvent? Read(TimeSpan window, long now)
    {
        var frames = new List<CoreAudioMetersEvent>(4);
        lock (_gate)
        {
            if (_count == 0) return null;
            var newestIndex = (_next - 1 + Capacity) % Capacity;
            if (Elapsed(_ring[newestIndex].At, now) > StaleAfter) return null;
            for (var i = 0; i < _count; i++)
            {
                var (frame, at) = _ring[(newestIndex - i + Capacity) % Capacity];
                if (i > 0 && Elapsed(at, now) > window) break;
                frames.Add(frame); // newest first
            }
        }
        return frames.Count == 1 ? frames[0] : Merge(frames);
    }

    private static TimeSpan Elapsed(long from, long to) => Stopwatch.GetElapsedTime(from, to);

    /// <summary>Merges frames given newest first.</summary>
    public static CoreAudioMetersEvent Merge(IReadOnlyList<CoreAudioMetersEvent> newestFirst)
    {
        var newest = newestFirst[0];
        return newest with
        {
            WindowMs = newestFirst.Sum(frame => frame.WindowMs),
            Strips = MergeReadings(newestFirst, frame => frame.Strips),
            Buses = MergeReadings(newestFirst, frame => frame.Buses),
        };
    }

    private static IReadOnlyList<CoreAudioMeterReading> MergeReadings(
        IReadOnlyList<CoreAudioMetersEvent> newestFirst, Func<CoreAudioMetersEvent, IReadOnlyList<CoreAudioMeterReading>> select)
    {
        var order = new List<string>();
        var byId = new Dictionary<string, List<(CoreAudioMeterReading Reading, double WindowMs)>>(StringComparer.Ordinal);
        foreach (var frame in newestFirst)
        {
            foreach (var reading in select(frame))
            {
                if (!byId.TryGetValue(reading.Id, out var list))
                {
                    byId[reading.Id] = list = [];
                    order.Add(reading.Id);
                }
                list.Add((reading, frame.WindowMs));
            }
        }
        return order.Select(id =>
        {
            var list = byId[id];
            var newest = list[0].Reading;
            return newest with
            {
                PeakDbfs = Max(list.Select(item => item.Reading.PeakDbfs)),
                TruePeakDbfs = Max(list.Select(item => item.Reading.TruePeakDbfs)),
                RmsDbfs = EnergyMean(list.Select(item => (item.Reading.RmsDbfs, item.WindowMs))),
                InputPeakDbfs = Max(list.Select(item => item.Reading.InputPeakDbfs)),
                InputRmsDbfs = EnergyMean(list.Select(item => (item.Reading.InputRmsDbfs, item.WindowMs))),
            };
        }).ToArray();
    }

    private static double? Max(IEnumerable<double?> values)
    {
        double? max = null;
        foreach (var value in values)
            if (value is { } v && (max is null || v > max)) max = v;
        return max;
    }

    private static double? EnergyMean(IEnumerable<(double? Db, double WindowMs)> values)
    {
        double energy = 0, weight = 0;
        foreach (var (db, windowMs) in values)
        {
            if (db is not { } level) continue;
            var w = windowMs > 0 ? windowMs : 1;
            energy += w * Math.Pow(10, level / 10);
            weight += w;
        }
        if (weight == 0) return null;
        return Math.Round(10 * Math.Log10(energy / weight), 3);
    }
}
