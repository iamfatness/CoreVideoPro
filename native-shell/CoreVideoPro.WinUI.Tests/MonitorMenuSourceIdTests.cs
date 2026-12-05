using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 final review I1: a scene layer's Source menu (Program / Preview monitor) addresses the layer's CANONICAL source id, the
/// one <c>edit://source/</c> and Send to Preview understand, and disables its source items when no real source resolves.</summary>
public sealed class MonitorMenuSourceIdTests
{
    private static string? Slot(int n) => n == 2 ? "zoom:two" : null;

    private static string? Id(SourceRoute route) => MonitorMenuActions.CanonicalSourceId(route, Slot);

    [Fact]
    public void CaptureDeviceLayerUsesTheCaptureSourceId()
    {
        var route = new SourceRoute { Id = "scene-x-1", Mode = SourceRouteMode.CaptureDevice, CaptureDeviceId = "cam-1" };
        Assert.Equal("capture:cam-1", Id(route));
        Assert.False(MonitorMenuActions.FollowsRule(route));
        var items = SourceMenuBuilder.BuildItems(new SourceMenuContext(Id(route), "Camera", null, false, false, false, false, null, "s", route.Id));
        Assert.Equal(["edit://source/capture%3Acam-1"], items.Single(i => i.Text == "Edit source…").Args);
        Assert.Equal("capture:cam-1", items.Single(i => i.Text == "Send to Preview").Args![0]);
    }

    [Fact]
    public void FixedParticipantLayerUsesTheZoomSourceIdAndMediaStaysAsIs()
    {
        Assert.Equal("zoom:p1", Id(new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ParticipantId = "p1" }));
        Assert.Equal("media:clip", Id(new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ParticipantId = "media:clip" }));
    }

    [Fact]
    public void ShowInputLayerUsesTheSlotSourceAndAnEmptySlotHasNone()
    {
        Assert.Equal("zoom:two", Id(new SourceRoute { Id = "r", ShowInputSlotNumber = 2 }));
        Assert.Null(Id(new SourceRoute { Id = "r", ShowInputSlotNumber = 5 }));
    }

    [Theory]
    [InlineData(SourceRouteMode.ActiveSpeaker, null)]
    [InlineData(SourceRouteMode.Spotlight, null)]
    [InlineData(SourceRouteMode.ScreenShare, null)]
    [InlineData(SourceRouteMode.Fixed, "host")]
    public void RoleAndLiveRuleLayersResolveNoSourceAndSayWhy(SourceRouteMode mode, string? role)
    {
        var route = new SourceRoute { Id = "scene-x-2", Mode = mode, ProductionRoleId = role, ParticipantId = role is null ? null : "p1" };
        Assert.Null(Id(route));
        Assert.True(MonitorMenuActions.FollowsRule(route));
        var items = SourceMenuBuilder.BuildItems(new SourceMenuContext(null, "Active speaker", null, false, false, false, false, null, "s", route.Id,
            NoSourceReason: SourceMenuBuilder.FollowsRuleReason));
        foreach (var item in items.Where(i => i.Text is "Edit source…" or "Send to Preview"))
        {
            Assert.False(item.Enabled);
            Assert.Equal(SourceMenuBuilder.FollowsRuleReason, item.DisabledReason);
            Assert.Null(item.Args);
        }
    }

    [Fact]
    public void FixedLayerWithNothingInItIsNotARuleButHasNoSource()
    {
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed };
        Assert.Null(Id(route));
        Assert.False(MonitorMenuActions.FollowsRule(route));
    }
}
