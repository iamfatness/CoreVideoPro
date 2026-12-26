using System.Diagnostics;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Browser-source health (OGraf lane 1 Task 6, #1571; docs/reference/browser-sources.md "Health"): the snapshot's
/// <c>browserSources[]</c> counters become each browser row's status on Sources and its multiview tile's health, and
/// every source's counters go to perf.log every 10 s.
/// </summary>
public sealed partial class StudioViewModel
{
    private static readonly TimeSpan BrowserSourcePerfInterval = TimeSpan.FromSeconds(10);
    private readonly BrowserSourceHealthTracker _browserSourceHealth = new();
    // Monotonic: the 10 s window and the perf.log cadence never follow a wall-clock change.
    private static readonly long BrowserSourceClockStart = Stopwatch.GetTimestamp();
    private TimeSpan? _lastBrowserSourcePerfAt;

    private void ApplyBrowserSourceSnapshot(NativeMediaCoreStateSnapshot snapshot)
    {
        var sources = snapshot.BrowserSources ?? [];
        var now = Stopwatch.GetElapsedTime(BrowserSourceClockStart);
        var statusById = new Dictionary<string, BrowserSourceHealthStatus>(StringComparer.Ordinal);
        foreach (var source in sources)
        {
            if (source is null) continue;
            statusById[source.Id] = _browserSourceHealth.Observe(source, now);
        }
        _browserSourceHealth.Retain(statusById.Keys);

        var changed = false;
        foreach (var device in CaptureDevices)
        {
            if (!device.Id.StartsWith("browser:", StringComparison.Ordinal)) continue;
            var status = statusById.GetValueOrDefault(device.Id);
            if (device.HealthLabel == status?.Label && device.SourceHealth == status?.Health) continue;
            BrowserSourceHealthTracker.Apply(device, status);
            changed = true;
        }
        if (changed) RefreshMultiviewGridTiles();

        if (statusById.Count == 0 ||
            _lastBrowserSourcePerfAt is { } last && now - last < BrowserSourcePerfInterval) return;
        _lastBrowserSourcePerfAt = now;
        foreach (var source in sources.Where(source => source is not null))
            DiagnosticLog.Write("perf.log", BrowserSourceHealthTracker.PerfLine(source));
    }
}
