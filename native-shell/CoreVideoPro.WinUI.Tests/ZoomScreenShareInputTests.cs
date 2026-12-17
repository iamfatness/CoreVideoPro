using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1460 owner ruling 1: the "Zoom screen share" Show Input follows whoever is sharing
/// (no participant or device binding), binds a layer exactly like the screen-share route mode,
/// and is offered once per show. Its audio is the fixed <c>zoom-share-audio</c> strip.</summary>
public sealed class ZoomScreenShareInputTests
{
    [Fact]
    public void TheKindIsAppendedLastAndRoundTripsThroughTheRosterStoreByName()
    {
        Assert.Equal(ShowInputKind.ZoomScreenShare, Enum.GetValues<ShowInputKind>().Last());

        var json = ShowInputRosterSerializer.Serialize(ShowInputRosterSerializer.CaptureFrom([ShareSlot(1)]));
        Assert.Contains("\"ZoomScreenShare\"", json);
        var restored = new ShowInputSlot { SlotNumber = 1 };
        ShowInputRosterSerializer.ApplyTo([restored], ShowInputRosterSerializer.Deserialize(json));
        Assert.Equal(ShowInputKind.ZoomScreenShare, restored.Kind);
        Assert.True(restored.InShow);
        Assert.True(restored.IsAssigned);
    }

    [Fact]
    public void AParkedDuplicateShareSlotIsCollectedLikeAnyDuplicateSource()
    {
        var parked = ShareSlot(2);
        parked.InShow = false;
        var collected = ShowInputRosterSerializer.CaptureFrom([ShareSlot(1), parked]);
        Assert.Equal(ShowInputKind.ZoomScreenShare, collected.Slots[0].Kind);
        Assert.Equal(ShowInputKind.Unassigned, collected.Slots[1].Kind);
    }

    [Fact]
    public void IsAssignedWithNoParticipantOrDevice()
    {
        var slot = ShareSlot(3);
        Assert.Null(slot.ParticipantId);
        Assert.Null(slot.CaptureDeviceId);
        Assert.True(slot.IsAssigned);
        Assert.True(slot.IsSourcePickerEnabled);
        Assert.False(slot.IsAudioPickerEnabled);
        Assert.Equal("Zoom screen share", slot.KindLabel);
        Assert.Equal(ShowInputRosterService.ZoomScreenShareSourceId, ShowInputRosterService.SlotSourceId(slot));
        Assert.Contains(ShowInputRosterService.KindOptions, option =>
            option.Value == ShowInputKind.ZoomScreenShare && option.Label == "Zoom screen share");
        var only = Assert.Single(ShowInputRosterService.BuildSourceOptions(ShowInputKind.ZoomScreenShare, [], []));
        Assert.Equal("Current sharer", only.Label);
    }

    [Fact]
    public void ALayerUsingTheShareInputBindsLikeTheScreenShareRouteMode()
    {
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ParticipantId = "stale", CaptureDeviceId = "stale" };
        ShowInputRosterService.ApplySlotRoute(route, ShareSlot(3));
        Assert.Equal(SourceRouteMode.ScreenShare, route.Mode);
        Assert.Null(route.ParticipantId);
        Assert.Null(route.CaptureDeviceId);

        // The control API's slot writer goes through the same one kind->route mapping.
        var cued = new SourceRoute { Id = "c" };
        SceneRouteSlotWriter.ApplySlotToRoute(cued, 3, ShareSlot(3));
        Assert.Equal(SourceRouteMode.ScreenShare, cued.Mode);

        // The canvas picker keeps the layer bound to the INPUT (so it follows a later
        // reassignment of that input) and carries no stale person or device.
        var layerRoute = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "jamal" };
        var layer = new SceneCanvasLayerViewModel(0, layerRoute, [new Participant { Id = "jamal", Name = "Jamal" }],
            [], [ShareSlot(3)], [], _ => { });
        Assert.Contains(layer.ParticipantOptions, option => option.Value == "input-03" && option.Label.Contains("Zoom screen share"));
        Assert.True(layer.TrySelectSource("input-03"));
        Assert.Equal(3, layerRoute.ShowInputSlotNumber);
        Assert.Null(layerRoute.ParticipantId);
        Assert.Null(layerRoute.CaptureDeviceId);
        var resolved = layerRoute.Clone();
        ShowInputRosterService.ApplySlotRoute(resolved, ShareSlot(3));
        Assert.Equal(SourceRouteMode.ScreenShare, resolved.Mode);
    }

    [Fact]
    public void ItsAudioIsTheFixedZoomShareAudioStrip()
    {
        var slot = ShareSlot(4);
        Assert.True(StudioViewModel.IsShowInputAudioSource(slot));
        Assert.Equal("zoom-share-audio", StudioViewModel.ResolveShowInputAudioRoutingId(slot, "input-04"));
        Assert.Equal("input-05", StudioViewModel.ResolveShowInputAudioRoutingId(
            new ShowInputSlot { SlotNumber = 5, Kind = ShowInputKind.Media, ParticipantId = "media:clip" }, "input-05"));
    }

    [Fact]
    public void ThePickerOffersItOncePerShow()
    {
        var offered = ShowInputRosterService.BuildUnifiedSourceOptions([], [], []);
        var option = Assert.Single(offered, item => item.Value == ShowInputRosterService.ZoomScreenShareSourceId);
        Assert.Equal("Zoom", option.Group);
        Assert.Equal("Zoom screen share", option.Label);
        Assert.DoesNotContain(ShowInputRosterService.BuildUnifiedSourceOptions([], [], [], offerZoomScreenShare: false),
            item => item.Value == ShowInputRosterService.ZoomScreenShareSourceId);

        Assert.Null(ShowInputRosterService.ZoomScreenShareSlotNumber([new ShowInputSlot { SlotNumber = 1 }]));
        Assert.Equal(2, ShowInputRosterService.ZoomScreenShareSlotNumber([new ShowInputSlot { SlotNumber = 1 }, ShareSlot(2)]));

        var holderSlot = ShareSlot(1);
        var otherSlot = new ShowInputSlot { SlotNumber = 2 };
        var holder = new ShowInputSlotViewModel(holderSlot, () => { });
        var other = new ShowInputSlotViewModel(otherSlot, () => { });
        holder.RefreshSourceOptions([], [], zoomScreenShareSlotNumber: 1);
        other.RefreshSourceOptions([], [], zoomScreenShareSlotNumber: 1);

        Assert.False(holder.IsSourceMissing);
        Assert.Equal("Zoom · Zoom screen share", holder.SelectedUnifiedSourceLabel);
        Assert.DoesNotContain(other.UnifiedSourceOptions, item => item.Value == ShowInputRosterService.ZoomScreenShareSourceId);
        other.SelectedUnifiedSourceId = ShowInputRosterService.ZoomScreenShareSourceId; // e.g. a stale list
        Assert.Equal(ShowInputKind.Unassigned, otherSlot.Kind);

        holder.Unassign();
        other.RefreshSourceOptions([], [], zoomScreenShareSlotNumber: null);
        other.SelectedUnifiedSourceId = ShowInputRosterService.ZoomScreenShareSourceId;
        Assert.Equal(ShowInputKind.ZoomScreenShare, otherSlot.Kind);
        Assert.True(other.IsAssigned);
        Assert.False(other.ShowIsoToggle);
    }

    [Fact]
    public void ItIsNotAWallTileOrAnUnresolvedAssignment()
    {
        // The wall has no share tile kind yet; an in-show share input is never "missing".
        Assert.Empty(ShowInputRosterService.BuildMultiviewLayoutSources([ShareSlot(1)], [], []));
        Assert.Empty(ShowInputRosterService.DescribeUnresolvedAssignments([ShareSlot(1)], [], []));
        Assert.True(ShowInputRosterService.HasZoomScreenShareInShow([ShareSlot(1)]));
        var parked = ShareSlot(1);
        parked.InShow = false;
        Assert.False(ShowInputRosterService.HasZoomScreenShareInShow([parked]));
    }

    private static ShowInputSlot ShareSlot(int number) => new()
    {
        SlotNumber = number,
        Kind = ShowInputKind.ZoomScreenShare,
        InShow = true
    };
}
