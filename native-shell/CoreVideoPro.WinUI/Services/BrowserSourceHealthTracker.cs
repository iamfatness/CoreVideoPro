using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>A browser source's health as the Sources row and its multiview tile show it: a label (status and
/// values only, lowercase like the row's other states) and the tile's <see cref="FeedHealth"/>.</summary>
public sealed record BrowserSourceHealthStatus(string Label, FeedHealth Health);

/// <summary>
/// Maps the snapshot's <c>browserSources[]</c> (OGraf lane 1 Task 6, #1571; docs/reference/browser-sources.md
/// "Health") to operator health. The core's counters are cumulative, so the tracker keeps each source's samples
/// over the last 10 s and warns on what rose in that window: dropped frames (a fresh frame the core could not place)
/// and late frames (no answer once steady). Held frames are a counted repeat that passes the release gate (#1038)
/// and never warn. Times are monotonic (the caller's clock, never wall time). UI thread only.
/// </summary>
public sealed class BrowserSourceHealthTracker
{
    public static readonly TimeSpan Window = TimeSpan.FromSeconds(10);

    /// <summary>The longest core error the Sources row shows; perf.log keeps the full text.</summary>
    public const int MaxRowErrorLength = 60;

    private readonly record struct Sample(TimeSpan At, long Late, long Dropped, ulong Generation);

    private readonly Dictionary<string, List<Sample>> _samples = new(StringComparer.Ordinal);

    /// <param name="source">One row of the snapshot.</param>
    /// <param name="now">A monotonic time (e.g. <c>Stopwatch.GetElapsedTime</c> from a fixed start).</param>
    public BrowserSourceHealthStatus Observe(NativeMediaCoreBrowserSource source, TimeSpan now)
    {
        var samples = AppendSample(source, now);
        var baseline = samples[0];
        var late = source.FramesLate - baseline.Late;
        var dropped = source.FramesDropped - baseline.Dropped;

        if (string.Equals(source.Health, "failed", StringComparison.Ordinal))
            return new BrowserSourceHealthStatus(source.LastError.Length > 0 ? Cap(source.LastError) : "failed", FeedHealth.VideoOff);
        if (!string.Equals(source.Health, "live", StringComparison.Ordinal))
            return new BrowserSourceHealthStatus(
                source.RestartCount > 0 ? $"restarting · {source.RestartCount}" : "starting", FeedHealth.Recovering);

        var parts = new List<string>(3);
        if (dropped > 0) parts.Add($"dropped frames {dropped}");
        if (late > 0) parts.Add($"late frames {late}");
        if (parts.Count == 0) parts.Add("live");
        if (source.IsoError.Length > 0) parts.Add(Cap(source.IsoError));
        var warn = dropped > 0 || late > 0 || source.IsoError.Length > 0;
        return new BrowserSourceHealthStatus(string.Join(" · ", parts), warn ? FeedHealth.Recovering : FeedHealth.Live);
    }

    /// <summary>Drops the windows of sources the core no longer reports.</summary>
    public void Retain(IEnumerable<string> ids)
    {
        var keep = new HashSet<string>(ids, StringComparer.Ordinal);
        foreach (var id in _samples.Keys.Where(id => !keep.Contains(id)).ToList()) _samples.Remove(id);
    }

    /// <summary>Copies a status onto the source's Sources row (null clears it: the core no longer reports it).</summary>
    public static void Apply(CaptureDevice device, BrowserSourceHealthStatus? status)
    {
        device.HealthLabel = status?.Label;
        device.SourceHealth = status?.Health;
    }

    /// <summary>The perf.log line, one per browser source every 10 s. Errors keep their full text on one line.</summary>
    public static string PerfLine(NativeMediaCoreBrowserSource source) =>
        FormattableString.Invariant(
            $"[browser] {source.Id} health={source.Health} steady={(source.Steady ? 1 : 0)} painted={source.FramesPainted} held={source.FramesHeld} late={source.FramesLate} missed={source.FramesMissed} dropped={source.FramesDropped} gen={source.Generation} restarts={source.RestartCount} iso={(source.IsoReady ? 1 : 0)}{(source.LastError.Length > 0 ? " error='" + OneLine(source.LastError) + "'" : "")}{(source.IsoError.Length > 0 ? " isoError='" + OneLine(source.IsoError) + "'" : "")}");

    private static string OneLine(string text) => text.Replace("\r\n", " ").Replace('\r', ' ').Replace('\n', ' ');

    private static string Cap(string text)
    {
        var line = OneLine(text);
        return line.Length <= MaxRowErrorLength ? line : line[..(MaxRowErrorLength - 1)] + "…";
    }

    // The samples of the last 10 s plus the newest one at or before the window start (the baseline), with this
    // observation appended. A counter that went backwards or a new host generation restarts the window.
    private List<Sample> AppendSample(NativeMediaCoreBrowserSource source, TimeSpan now)
    {
        var sample = new Sample(now, source.FramesLate, source.FramesDropped, source.Generation);
        if (!_samples.TryGetValue(source.Id, out var samples))
        {
            samples = [];
            _samples[source.Id] = samples;
        }
        if (samples.Count > 0)
        {
            var last = samples[^1];
            if (sample.Late < last.Late || sample.Dropped < last.Dropped)
            {
                samples.Clear();
                samples.Add(sample with { Late = 0, Dropped = 0 });
            }
            else if (sample.Generation != last.Generation)
            {
                // Counters are per source and carry across a respawn; the new host starts its own window
                // from where the counters stand now.
                samples.Clear();
            }
        }
        samples.Add(sample);
        var start = now - Window;
        while (samples.Count > 1 && samples[1].At <= start) samples.RemoveAt(0);
        return samples;
    }
}
