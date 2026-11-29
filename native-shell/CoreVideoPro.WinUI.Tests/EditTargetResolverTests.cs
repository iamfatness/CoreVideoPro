using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 2: the pure id resolution behind edit:// links.</summary>
public sealed class EditTargetResolverTests
{
    private static readonly IReadOnlyList<(int Slot, string? SourceId)> Inputs = [(1, "zoom:a"), (2, null), (3, "capture:cam"), (4, "media:clip")];

    [Theory]
    [InlineData("input-1", 1)]
    [InlineData("input-16", 16)]
    [InlineData("input-0", null)]
    [InlineData("input-17", null)]
    [InlineData("input-", null)]
    [InlineData("input-x", null)]
    [InlineData("input--1", null)]
    public void InputNMapsToSlot(string id, int? slot) => Assert.Equal(slot, EditTargetResolver.SourceSlot(id, Inputs));

    [Fact]
    public void CanonicalIdFindsItsSlot()
    {
        Assert.Equal(1, EditTargetResolver.SourceSlot("zoom:a", Inputs));
        Assert.Equal(3, EditTargetResolver.SourceSlot("capture:cam", Inputs));
        Assert.Equal(4, EditTargetResolver.SourceSlot("media:clip", Inputs));
        Assert.Null(EditTargetResolver.SourceSlot("ZOOM:A", Inputs)); // ordinal
        Assert.Null(EditTargetResolver.SourceSlot("zoom:b", Inputs));
    }

    [Fact]
    public void ZoomIdResolvesToTheRawChannel()
    {
        IReadOnlyList<string> channels = ["a", "zoom:b", "mic-1"];
        Assert.Equal("a", EditTargetResolver.AudioChannel("zoom:a", channels));
        Assert.Equal("zoom:b", EditTargetResolver.AudioChannel("zoom:b", channels)); // exact match first
        Assert.Equal("mic-1", EditTargetResolver.AudioChannel("mic-1", channels));
        Assert.Null(EditTargetResolver.AudioChannel("zoom:c", channels));
        Assert.Null(EditTargetResolver.AudioChannel("A", channels));
    }

    [Fact]
    public void RouteSourceIds()
    {
        string? Slot(int n) => n == 2 ? "zoom:two" : null;
        Assert.Equal("capture:cam", EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", Mode = SourceRouteMode.CaptureDevice, CaptureDeviceId = "cam" }, Slot));
        Assert.Equal("zoom:two", EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", ShowInputSlotNumber = 2 }, Slot));
        Assert.Equal("input-5", EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", ShowInputSlotNumber = 5 }, Slot));
        Assert.Equal("media:clip", EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", ParticipantId = "media:clip" }, Slot));
        Assert.Equal("zoom:p1", EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", ParticipantId = "p1" }, Slot));
        Assert.Null(EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", ProductionRoleId = "host", ParticipantId = "p1" }, Slot));
        Assert.Null(EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", Mode = SourceRouteMode.Spotlight, SpotlightIndex = 0 }, Slot));
        Assert.Null(EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r", Mode = SourceRouteMode.ActiveSpeaker }, Slot));
        Assert.Null(EditTargetResolver.SourceIdForRoute(new SourceRoute { Id = "r" }, Slot));
    }
}
