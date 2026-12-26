using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels.Transport;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1612 (e): Settings shows the canvas Program is RUNNING at - the composed frame - never the saved setting, and the
/// footer's PROGRAM value is that same size. Before the core composes a frame it says so instead of echoing the setting.</summary>
public sealed class RunningCanvasSummaryTests
{
    private static NativeMediaCoreStateSnapshot Snapshot(int frameWidth, int frameHeight, int profileWidth, int profileHeight) => new()
    {
        OutputProfile = new() { ProfileId = "canvas", Resolution = $"{profileWidth}x{profileHeight}", Width = profileWidth, Height = profileHeight, Fps = 60 },
        ProgramFrame = frameWidth > 0
            ? new() { RenderPlanId = "scene:1:0", Health = "live", FrameNumber = 10, Width = frameWidth, Height = frameHeight, Fps = 60 }
            : null,
    };

    [Fact]
    public void TheSummaryIsTheComposedFrameNotTheProfile()
    {
        // The incident: Settings said 4K while Program composed 1080p. The line follows what runs.
        Assert.Equal("Running · 1920x1080 · 60 fps", TransportStatusFormatter.RunningCanvasSummary(Snapshot(1920, 1080, 3840, 2160)));
        Assert.Equal("Running · 3840x2160 · 60 fps", TransportStatusFormatter.RunningCanvasSummary(Snapshot(3840, 2160, 3840, 2160)));
    }

    [Fact]
    public void BeforeAFrameIsComposedItSaysNotRunning()
    {
        Assert.Equal("Not running", TransportStatusFormatter.RunningCanvasSummary(null));
        Assert.Equal("Not running", TransportStatusFormatter.RunningCanvasSummary(Snapshot(0, 0, 3840, 2160)));
    }

    [Fact]
    public void TheFooterProgramValueIsTheComposedSize()
    {
        Assert.Equal(TransportFormatting.ShortResolutionLabel("1920x1080", 60),
            TransportStatusFormatter.ResolveProgramResolutionLabel(Snapshot(1920, 1080, 3840, 2160)));
    }
}
