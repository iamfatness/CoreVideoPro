using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// OGraf lane 1 Task 6 (#1571): the snapshot's browserSources[] counters mapped to a health label and FeedHealth,
/// and the perf.log line. Labels and values only (no explanatory copy), lowercase like the Sources row's other
/// states. Held frames are a counted, passing repeat (#1038), so they never warn; dropped frames do.
/// </summary>
public sealed class BrowserSourceHealthTrackerTests
{
    private static TimeSpan At(double seconds) => TimeSpan.FromSeconds(1000 + seconds);

    private static NativeMediaCoreBrowserSource Source(
        string health = "live", long painted = 600, long held = 0, long late = 0, long dropped = 0, long missed = 0,
        bool steady = true, int restarts = 0, string lastError = "", string isoError = "", bool gaveUp = false,
        ulong? generation = null) => new()
    {
        Id = "browser:1",
        Health = health,
        Running = health != "failed",
        Steady = steady,
        FramesPainted = painted,
        FramesHeld = held,
        FramesLate = late,
        FramesDropped = dropped,
        FramesMissed = missed,
        RestartCount = restarts,
        LastError = lastError,
        IsoError = isoError,
        GaveUp = gaveUp,
        Generation = generation ?? (ulong)(restarts + 1),
        Engine = "cef 150.0.26"
    };

    [Fact]
    public void BrowserSourceLiveWithNoNewLateOrDroppedFramesIsLive()
    {
        var tracker = new BrowserSourceHealthTracker();
        var status = tracker.Observe(Source(), At(0));
        Assert.Equal("live", status.Label);
        Assert.Equal(FeedHealth.Live, status.Health);
    }

    [Fact]
    public void BrowserSourceHeldFramesNeverWarn()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(held: 0), At(0));
        var status = tracker.Observe(Source(held: 400), At(5));
        Assert.Equal("live", status.Label);
        Assert.Equal(FeedHealth.Live, status.Health);
    }

    [Fact]
    public void BrowserSourceDroppedFramesWarnApartFromLate()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(), At(0));
        var status = tracker.Observe(Source(dropped: 3, late: 2), At(4));
        Assert.Equal("dropped frames 3 · late frames 2", status.Label);
        Assert.Equal(FeedHealth.Recovering, status.Health);
    }

    [Fact]
    public void BrowserSourceLateWarningClearsOnceTheWindowHasNoNewLateFrames()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 0), At(0));
        Assert.Equal("late frames 4", tracker.Observe(Source(late: 4), At(2)).Label);
        Assert.Equal("late frames 4", tracker.Observe(Source(late: 4), At(9)).Label);
        // More than 10 s after the rise, the window holds no new late frame.
        tracker.Observe(Source(late: 4), At(12.5));
        var status = tracker.Observe(Source(late: 4), At(15));
        Assert.Equal("live", status.Label);
        Assert.Equal(FeedHealth.Live, status.Health);
    }

    [Fact]
    public void BrowserSourceCountsOnlyTheLast10Seconds()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 0), At(0));
        tracker.Observe(Source(late: 100), At(5));
        tracker.Observe(Source(late: 100), At(10));
        var status = tracker.Observe(Source(late: 102), At(16));
        Assert.Equal("late frames 2", status.Label);
    }

    [Fact]
    public void BrowserSourceCounterResetRebaselinesInsteadOfGoingNegative()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 50), At(0));
        var status = tracker.Observe(Source(late: 1), At(1));
        Assert.Equal("late frames 1", status.Label);
    }

    [Fact]
    public void BrowserSourceNewGenerationRebaselines()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 10, generation: 1), At(0));
        // The respawned host starts its own window from where the per-source counters stand.
        Assert.Equal("live", tracker.Observe(Source(late: 40, generation: 2), At(1)).Label);
        Assert.Equal("late frames 2", tracker.Observe(Source(late: 42, generation: 2), At(2)).Label);
    }

    [Fact]
    public void BrowserSourceFailedShowsTheCoreErrorAndVideoOff()
    {
        var tracker = new BrowserSourceHealthTracker();
        var status = tracker.Observe(
            Source(health: "failed", lastError: "browser texture adapter mismatch", gaveUp: true), At(0));
        Assert.Equal("browser texture adapter mismatch", status.Label);
        Assert.Equal(FeedHealth.VideoOff, status.Health);

        Assert.Equal("failed", tracker.Observe(Source(health: "failed"), At(1)).Label);
    }

    [Fact]
    public void BrowserSourceLongErrorIsCappedOnTheRow()
    {
        var tracker = new BrowserSourceHealthTracker();
        var error = "browser host stopped producing frames\r\n" + new string('x', 200);
        var label = tracker.Observe(Source(health: "failed", lastError: error), At(0)).Label;
        Assert.Equal(BrowserSourceHealthTracker.MaxRowErrorLength, label.Length);
        Assert.EndsWith("…", label, StringComparison.Ordinal);
        Assert.StartsWith("browser host stopped producing frames x", label, StringComparison.Ordinal);
    }

    [Fact]
    public void BrowserSourceStartingAndRestartingAreRecovering()
    {
        var tracker = new BrowserSourceHealthTracker();
        var starting = tracker.Observe(Source(health: "starting", steady: false), At(0));
        Assert.Equal("starting", starting.Label);
        Assert.Equal(FeedHealth.Recovering, starting.Health);

        var restarting = tracker.Observe(Source(health: "starting", steady: false, restarts: 2), At(1));
        Assert.Equal("restarting · 2", restarting.Label);
        Assert.Equal(FeedHealth.Recovering, restarting.Health);
    }

    [Fact]
    public void BrowserSourceIsoErrorJoinsALiveLabel()
    {
        var tracker = new BrowserSourceHealthTracker();
        var status = tracker.Observe(Source(isoError: "ISO conversion could not start"), At(0));
        Assert.Equal("live · ISO conversion could not start", status.Label);
        Assert.Equal(FeedHealth.Recovering, status.Health);
    }

    [Fact]
    public void BrowserSourceForgetsRemovedSources()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 0), At(0));
        tracker.Retain([]);
        // A source re-added under the same id starts a fresh window.
        Assert.Equal("live", tracker.Observe(Source(late: 9), At(1)).Label);
    }

    [Fact]
    public void BrowserSourceApplyClearsTheLabelWhenTheSourceIsGone()
    {
        var device = new CaptureDevice
        {
            Id = "browser:1", NativeDeviceId = "browser:1", Vendor = "browser", Name = "Browser: x",
            Inputs = [new CaptureDeviceInput { Id = "browser", Label = "Web page" }], SelectedInputId = "browser",
            ConnectionState = CaptureConnectionState.Connected
        };
        BrowserSourceHealthTracker.Apply(device, new BrowserSourceHealthStatus("late frames 3", FeedHealth.Recovering));
        Assert.Equal("late frames 3", device.ConnectionLabel);
        BrowserSourceHealthTracker.Apply(device, null);
        Assert.Equal("connected", device.ConnectionLabel);
        Assert.Null(device.SourceHealth);
    }

    [Fact]
    public void BrowserSourcePerfLineCarriesEveryCounter()
    {
        var line = BrowserSourceHealthTracker.PerfLine(Source(painted: 599, held: 1, late: 2, dropped: 3, missed: 1, restarts: 1,
            lastError: "browser host stopped producing frames"));
        Assert.Equal(
            "[browser] browser:1 health=live steady=1 painted=599 held=1 late=2 missed=1 dropped=3 gen=2 restarts=1 iso=0 error='browser host stopped producing frames'",
            line);
        Assert.Equal(
            "[browser] browser:1 health=live steady=1 painted=600 held=0 late=0 missed=0 dropped=0 gen=1 restarts=0 iso=0",
            BrowserSourceHealthTracker.PerfLine(Source()));
    }

    [Fact]
    public void BrowserSourcePerfLineNeverSplits()
    {
        var line = BrowserSourceHealthTracker.PerfLine(Source(lastError: "first\r\nsecond\nthird", isoError: "a\rb"));
        Assert.DoesNotContain('\r', line);
        Assert.DoesNotContain('\n', line);
        Assert.EndsWith("error='first second third' isoError='a b'", line, StringComparison.Ordinal);
    }
}
