using System.Collections.Concurrent;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Hardening related to #1381. A thread-pool timer callback or a render-thread command that
/// throws terminates the whole process (no dispatcher, no XAML UnhandledException to stop it).
/// These callbacks must log the failure loudly with its stack and keep running later work.
/// </summary>
public sealed class BackgroundCallbackFaultTests
{
    private static ZoomVideoFrame Frame(int id) => new()
    {
        ParticipantId = "guest-1",
        Width = 2,
        Height = 2,
        FrameId = id,
        Bgra = new byte[16],
    };

    [Fact]
    public void AThrowingSurfacesSubscriberDoesNotStopLaterTimerFlushesAndIsReported()
    {
        var reports = new List<(string Context, Exception Error)>();
        // Manual clock (#1403): the 16 ms throttle window is decided here, not by how fast the machine runs.
        // On a slow CI runner a wall-clock gap between frames 1 and 2 let frame 2 apply directly, so the
        // subscriber threw out of OnZoomVideoFrame instead of the guarded timer flush this test is about.
        long nowMs = 10_000;
        using var coordinator = new VideoSurfaceCoordinator(startUiFlushTimer: false,
            reportCallbackFailure: (context, error) => reports.Add((context, error)),
            nowMs: () => nowMs);
        coordinator.SetZoomCaptureSubscribed(true);
        coordinator.SetPreviewParticipant("guest-1");
        coordinator.OnZoomVideoFrame(Frame(1)); // applied at once; starts the UI throttle window

        var notifications = 0;
        var throwNext = true;
        coordinator.SurfacesChanged += () =>
        {
            notifications++;
            if (throwNext) { throwNext = false; throw new InvalidOperationException("subscriber defect"); }
        };

        // Frame 2 arrives inside the throttle window, so only the timer flush delivers it.
        coordinator.OnZoomVideoFrame(Frame(2));
        Assert.Equal(0, notifications);
        coordinator.OnUiFlushTimer(); // still inside the window: nothing to deliver yet
        Assert.Equal(0, notifications);
        nowMs += 16;
        coordinator.OnUiFlushTimer();
        Assert.Equal(1, notifications);

        var report = Assert.Single(reports);
        Assert.IsType<InvalidOperationException>(report.Error);
        Assert.Contains("UI flush timer", report.Context, StringComparison.Ordinal);

        // A later flush still runs and still notifies.
        coordinator.OnZoomVideoFrame(Frame(3)); // same instant as the last flush: buffered for the timer
        Assert.Equal(1, notifications);
        nowMs += 16;
        coordinator.OnUiFlushTimer();
        Assert.Equal(2, notifications);
        Assert.Single(reports);
        Assert.Equal(3, coordinator.PreviewSurface.LastFrame?.FrameId);
    }

    [Fact]
    public void TheUiFlushTimerIsGuarded()
    {
        // The production constructor must route the timer through the guarded tick, never the raw flush.
        var source = ReadServiceSource("VideoSurfaceCoordinator.cs");
        Assert.Contains("new Timer(_ => OnUiFlushTimer()", source, StringComparison.Ordinal);
        Assert.DoesNotContain("new Timer(_ => FlushPendingUiUpdates()", source, StringComparison.Ordinal);
    }

    [Fact]
    public void AThrowingRenderCommandDoesNotStopLaterCommandsAndIsReported()
    {
        var reports = new List<(string Context, Exception Error)>();
        var ran = new List<int>();
        var commands = new ConcurrentQueue<Action>();
        commands.Enqueue(() => ran.Add(1));
        commands.Enqueue(() => throw new NullReferenceException("command defect"));
        commands.Enqueue(() => ran.Add(3));

        CallbackFaultBarrier.DrainCommands(commands, "source-monitor: render command",
            (context, error) => reports.Add((context, error)));

        Assert.Equal([1, 3], ran);
        Assert.True(commands.IsEmpty);
        var report = Assert.Single(reports);
        Assert.IsType<NullReferenceException>(report.Error);
        Assert.Contains("source-monitor: render command", report.Context, StringComparison.Ordinal);
    }

    [Fact]
    public void TheRenderThreadDrainsCommandsThroughTheBarrier()
    {
        var source = ReadServiceSource("VideoSurfaceRenderPresenter.cs");
        Assert.Contains("CallbackFaultBarrier.DrainCommands(_commands", source, StringComparison.Ordinal);
        Assert.DoesNotContain("TryDequeue(out var command)) command();", source, StringComparison.Ordinal);
    }

    [Fact]
    public void TheDefaultReporterWritesTheFullExceptionToTheLaunchLog()
    {
        var marker = "barrier-" + Guid.NewGuid().ToString("N");
        Assert.False(CallbackFaultBarrier.Run(marker, () => throw new InvalidOperationException(marker + "-message")));
        Assert.True(CallbackFaultBarrier.Run(marker, () => { }));
        // The reporter appends synchronously (open, write, close) before Run returns, so the entry is on disk now.
        // Other test classes append to this process's launch.log in parallel: read it shared (#1606), never with
        // File.ReadAllText, whose FileShare.Read refuses to open while any append holds write access.
        var log = CoreVideoPro.MediaCore.Services.BoundedLogFile.ReadAllShared(
            CoreVideoPro.MediaCore.Services.DiagnosticLog.ResolveLogPath("launch.log"));
        Assert.Contains(marker, log, StringComparison.Ordinal);
        Assert.Contains(marker + "-message", log, StringComparison.Ordinal);
        Assert.Contains("InvalidOperationException", log, StringComparison.Ordinal);
        Assert.Contains("crash averted", log, StringComparison.Ordinal);
    }

    internal static string ReadServiceSource(string fileName)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", "Services", fileName);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException($"Could not locate Services/{fileName} from the test output directory.");
    }
}
