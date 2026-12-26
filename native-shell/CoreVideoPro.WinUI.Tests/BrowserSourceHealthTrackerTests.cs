using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// OGraf lane 1 Task 6 (#1571): the snapshot's browserSources[] counters mapped to a health label and FeedHealth,
/// and the perf.log line. Labels and values only (no explanatory copy). Held frames are a counted, passing repeat
/// (#1038), so they never warn; dropped frames do.
/// </summary>
public sealed class BrowserSourceHealthTrackerTests
{
    private static readonly DateTimeOffset T0 = new(2026, 12, 26, 12, 0, 0, TimeSpan.Zero);

    private static NativeMediaCoreBrowserSource Source(
        string health = "live", long painted = 600, long held = 0, long late = 0, long dropped = 0,
        bool steady = true, int restarts = 0, string lastError = "", string isoError = "", bool gaveUp = false) => new()
    {
        Id = "browser:1",
        Health = health,
        Running = health != "failed",
        Steady = steady,
        FramesPainted = painted,
        FramesHeld = held,
        FramesLate = late,
        FramesDropped = dropped,
        RestartCount = restarts,
        LastError = lastError,
        IsoError = isoError,
        GaveUp = gaveUp,
        Generation = (ulong)(restarts + 1),
        Engine = "cef 150.0.26"
    };

    [Fact]
    public void BrowserSourceLiveWithNoNewLateOrDroppedFramesIsLive()
    {
        var tracker = new BrowserSourceHealthTracker();
        var status = tracker.Observe(Source(), T0);
        Assert.Equal("Live", status.Label);
        Assert.Equal(FeedHealth.Live, status.Health);
    }

    [Fact]
    public void BrowserSourceHeldFramesNeverWarn()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(held: 0), T0);
        var status = tracker.Observe(Source(held: 400), T0.AddSeconds(5));
        Assert.Equal("Live", status.Label);
        Assert.Equal(FeedHealth.Live, status.Health);
    }

    [Fact]
    public void BrowserSourceDroppedFramesWarnApartFromLate()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(), T0);
        var status = tracker.Observe(Source(dropped: 3, late: 2), T0.AddSeconds(4));
        Assert.Equal("Dropped frames 3 · Late frames 2", status.Label);
        Assert.Equal(FeedHealth.Recovering, status.Health);
    }

    [Fact]
    public void BrowserSourceLateWarningClearsOnceTheWindowHasNoNewLateFrames()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 0), T0);
        Assert.Equal("Late frames 4", tracker.Observe(Source(late: 4), T0.AddSeconds(2)).Label);
        Assert.Equal("Late frames 4", tracker.Observe(Source(late: 4), T0.AddSeconds(9)).Label);
        // More than 10 s after the rise, the window holds no new late frame.
        tracker.Observe(Source(late: 4), T0.AddSeconds(12.5));
        var status = tracker.Observe(Source(late: 4), T0.AddSeconds(15));
        Assert.Equal("Live", status.Label);
        Assert.Equal(FeedHealth.Live, status.Health);
    }

    [Fact]
    public void BrowserSourceCountsOnlyTheLast10Seconds()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 0), T0);
        tracker.Observe(Source(late: 100), T0.AddSeconds(5));
        tracker.Observe(Source(late: 100), T0.AddSeconds(10));
        var status = tracker.Observe(Source(late: 102), T0.AddSeconds(16));
        Assert.Equal("Late frames 2", status.Label);
    }

    [Fact]
    public void BrowserSourceCounterResetRebaselinesInsteadOfGoingNegative()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 50), T0);
        var status = tracker.Observe(Source(late: 1), T0.AddSeconds(1));
        Assert.Equal("Late frames 1", status.Label);
    }

    [Fact]
    public void BrowserSourceFailedShowsTheCoreErrorAndVideoOff()
    {
        var tracker = new BrowserSourceHealthTracker();
        var status = tracker.Observe(
            Source(health: "failed", lastError: "browser texture adapter mismatch", gaveUp: true), T0);
        Assert.Equal("browser texture adapter mismatch", status.Label);
        Assert.Equal(FeedHealth.VideoOff, status.Health);

        Assert.Equal("Failed", tracker.Observe(Source(health: "failed"), T0.AddSeconds(1)).Label);
    }

    [Fact]
    public void BrowserSourceStartingAndRestartingAreRecovering()
    {
        var tracker = new BrowserSourceHealthTracker();
        var starting = tracker.Observe(Source(health: "starting", steady: false), T0);
        Assert.Equal("Starting", starting.Label);
        Assert.Equal(FeedHealth.Recovering, starting.Health);

        var restarting = tracker.Observe(Source(health: "starting", steady: false, restarts: 2), T0.AddSeconds(1));
        Assert.Equal("Restarting · 2", restarting.Label);
        Assert.Equal(FeedHealth.Recovering, restarting.Health);
    }

    [Fact]
    public void BrowserSourceIsoErrorJoinsALiveLabel()
    {
        var tracker = new BrowserSourceHealthTracker();
        var status = tracker.Observe(
            Source(isoError: "ISO conversion for this browser source could not start (CPU branch device)"), T0);
        Assert.Equal("Live · ISO conversion for this browser source could not start (CPU branch device)", status.Label);
        Assert.Equal(FeedHealth.Recovering, status.Health);
    }

    [Fact]
    public void BrowserSourceForgetsRemovedSources()
    {
        var tracker = new BrowserSourceHealthTracker();
        tracker.Observe(Source(late: 0), T0);
        tracker.Retain([]);
        // A source re-added under the same id starts a fresh window.
        Assert.Equal("Live", tracker.Observe(Source(late: 9), T0.AddSeconds(1)).Label);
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
        BrowserSourceHealthTracker.Apply(device, new BrowserSourceHealthStatus("Late frames 3", FeedHealth.Recovering));
        Assert.Equal("Late frames 3", device.ConnectionLabel);
        BrowserSourceHealthTracker.Apply(device, null);
        Assert.Equal("connected", device.ConnectionLabel);
        Assert.Null(device.SourceHealth);
    }

    [Fact]
    public void BrowserSourcePerfLineCarriesEveryCounter()
    {
        var line = BrowserSourceHealthTracker.PerfLine(Source(painted: 599, held: 1, late: 2, dropped: 3, restarts: 1,
            lastError: "browser host stopped producing frames"));
        Assert.Equal(
            "[browser] browser:1 health=live steady=1 painted=599 held=1 late=2 dropped=3 gen=2 restarts=1 iso=0 error='browser host stopped producing frames'",
            line);
        Assert.Equal(
            "[browser] browser:1 health=live steady=1 painted=600 held=0 late=0 dropped=0 gen=1 restarts=0 iso=0",
            BrowserSourceHealthTracker.PerfLine(Source()));
    }

    [Fact]
    public void BrowserSourcesDeserializeFromTheSnapshot()
    {
        const string json = """
            {"browserSources":[{"id":"browser:2","url":"https://x.example","health":"live","running":true,
              "restartCount":1,"lastError":"","framesPainted":599,"framesHeld":1,"framesLate":2,"framesDropped":3,
              "steady":true,"generation":2,"adapterLuid":"0:78530","isoReady":true,"isoError":"","engine":"cef 150.0.26"}]}
            """;
        var snapshot = System.Text.Json.JsonSerializer.Deserialize<NativeMediaCoreStateSnapshot>(
            json, new System.Text.Json.JsonSerializerOptions(System.Text.Json.JsonSerializerDefaults.Web))!;
        var source = Assert.Single(snapshot.BrowserSources);
        Assert.Equal("browser:2", source.Id);
        Assert.Equal(599, source.FramesPainted);
        Assert.Equal(3, source.FramesDropped);
        Assert.True(source.Steady);
        Assert.Equal(2UL, source.Generation);
        Assert.Equal("0:78530", source.AdapterLuid);
        Assert.True(source.IsoReady);
        Assert.Equal("cef 150.0.26", source.Engine);
    }
}
