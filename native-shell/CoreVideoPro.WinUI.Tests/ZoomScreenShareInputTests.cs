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
        // Appended after every older kind; only the Zoom feed (#1538) comes after it.
        Assert.Equal(ShowInputKind.ZoomScreenShare, Enum.GetValues<ShowInputKind>()[^2]);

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

    // ---- #1460 review fix 1: a STORED share-input layer (Fixed + slot) is a share layer ----

    [Fact]
    public void ResolvingAStoredShareInputLayerGivesTheScreenShareMode()
    {
        // Pins StudioViewModel.ResolveRouteFromShowInput's slot step (it delegates to
        // ClearAutomaticModeBinding + TryApplyShowInputSlot, the same pieces as this seam).
        var stored = new SourceRoute { Id = "l", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 };
        var resolved = ShowInputRosterService.ResolveShowInputBinding(stored, [ShareSlot(3)]);
        Assert.Equal(SourceRouteMode.ScreenShare, resolved.Mode);
        Assert.Null(resolved.ParticipantId);
        Assert.Null(resolved.CaptureDeviceId);
        Assert.Equal(SourceRouteMode.Fixed, stored.Mode); // a clone; the stored layer stays input-bound

        var clone = stored.Clone();
        Assert.True(ShowInputRosterService.TryApplyShowInputSlot(clone, [ShareSlot(3)]));
        Assert.Equal(SourceRouteMode.ScreenShare, clone.Mode);

        // No such slot / an unassigned slot / a role route: left alone.
        Assert.Equal(SourceRouteMode.Fixed, ShowInputRosterService.ResolveShowInputBinding(stored, [ShareSlot(4)]).Mode);
        Assert.Equal(SourceRouteMode.Fixed, ShowInputRosterService.ResolveShowInputBinding(stored, [new ShowInputSlot { SlotNumber = 3 }]).Mode);
        var role = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3, ProductionRoleId = "host" };
        Assert.Equal(SourceRouteMode.Fixed, ShowInputRosterService.ResolveShowInputBinding(role, [ShareSlot(3)]).Mode);
    }

    [Fact]
    public void IsZoomScreenShareLayerSeesTheModeAndTheShareInput()
    {
        IReadOnlyList<ShowInputSlot> slots = [ShareSlot(3), new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "9", InShow = true }];
        Assert.True(ShowInputRosterService.IsZoomScreenShareLayer(new SourceRoute { Id = "x", Mode = SourceRouteMode.ScreenShare }, slots));
        Assert.True(ShowInputRosterService.IsZoomScreenShareLayer(new SourceRoute { Id = "x", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 }, slots));
        Assert.False(ShowInputRosterService.IsZoomScreenShareLayer(new SourceRoute { Id = "x", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 }, slots));
        // An automatic active-speaker layer with a stale slot number is not a share layer.
        Assert.False(ShowInputRosterService.IsZoomScreenShareLayer(new SourceRoute { Id = "x", Mode = SourceRouteMode.ActiveSpeaker, ShowInputSlotNumber = 3 }, slots));
        Assert.False(ShowInputRosterService.IsZoomScreenShareLayer(new SourceRoute { Id = "x", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 }, null));
    }

    [Fact]
    public void TheShareCueFindsASceneWhoseLayerIsBoundToTheShareInput()
    {
        var talk = new Scene { Id = "talk", Name = "Talk" };
        var slides = new Scene { Id = "slides", Name = "Slides" };
        var routes = new Dictionary<string, IReadOnlyList<SourceRoute>>
        {
            ["talk"] = [new SourceRoute { Id = "a", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 }],
            ["slides"] = [new SourceRoute { Id = "b", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 }]
        };
        IReadOnlyList<ShowInputSlot> slots = [new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "9", InShow = true }, ShareSlot(3)];

        Assert.Same(slides, StudioViewModel.FindZoomShareCueScene([talk, slides], id => routes[id], slots));

        routes["slides"][0].Visible = false;
        Assert.Null(StudioViewModel.FindZoomShareCueScene([talk, slides], id => routes[id], slots));
    }

    [Fact]
    public void AStoredShareInputLayerGetsTheShareWarningsNotTheParticipantOne()
    {
        var scene = new Scene { Id = "s", Name = "Slides", Layout = "single" };
        var stored = new SourceRoute { Id = "b", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 };

        var idle = SceneRoutingService.GetRouteWarnings(scene, [stored], [], anyoneSharing: false, showInputs: [ShareSlot(3)]);
        Assert.Contains(idle, warning => warning.Contains("screen share is unavailable", StringComparison.Ordinal));
        Assert.DoesNotContain(idle, warning => warning.Contains("participant is unavailable", StringComparison.Ordinal));

        var held = SceneRoutingService.GetRouteWarnings(scene, [stored], [], holdingShareOnProgram: true, showInputs: [ShareSlot(3)]);
        Assert.Contains(held, warning => warning.Contains("Program is holding the last picture", StringComparison.Ordinal));

        Assert.DoesNotContain(SceneRoutingService.GetRouteWarnings(scene, [stored], [], anyoneSharing: true, showInputs: [ShareSlot(3)]),
            warning => warning.Contains("screen share", StringComparison.Ordinal));
    }

    [Fact]
    public void ALayoutPresetFitsAStoredShareInputLayer()
    {
        var routes = new List<SourceRoute>
        {
            new() { Id = "cam", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 },
            new() { Id = "share", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 }
        };
        SceneCanvasLayoutService.ApplyPreset("speaker-slides", routes,
            [new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "9", InShow = true }, ShareSlot(3)]);
        Assert.Equal(SourceRouteVisualDefaults.FitMode, routes[0].FitMode);
        Assert.Equal("fit", routes[1].FitMode);
        Assert.True(routes[1].SourceFramingModified);
    }

    // ---- #1460 review fix 3: one share input per show on load and capture ----

    [Fact]
    public void TwoInShowShareSlotsKeepTheLowestNumberedOnLoad()
    {
        var json = ShowInputRosterSerializer.Serialize(new ShowInputRosterSnapshot
        {
            Version = ShowInputRosterSerializer.CurrentVersion,
            Slots =
            [
                new ShowInputSlotRecord { SlotNumber = 5, Kind = ShowInputKind.ZoomScreenShare, InShow = true },
                new ShowInputSlotRecord { SlotNumber = 2, Kind = ShowInputKind.ZoomScreenShare, InShow = true },
                new ShowInputSlotRecord { SlotNumber = 7, Kind = ShowInputKind.ZoomScreenShare, InShow = true }
            ]
        });
        var slots = Enumerable.Range(1, 8).Select(n => new ShowInputSlot { SlotNumber = n }).ToList();
        ShowInputRosterSerializer.ApplyTo(slots, ShowInputRosterSerializer.Deserialize(json));

        Assert.Equal([2], slots.Where(s => s.Kind == ShowInputKind.ZoomScreenShare).Select(s => s.SlotNumber));
        Assert.Equal(ShowInputKind.Unassigned, slots[4].Kind);
        Assert.Equal(ShowInputKind.Unassigned, slots[6].Kind);
        Assert.Equal(2, ShowInputRosterService.ZoomScreenShareSlotNumber(slots));
    }

    [Fact]
    public void AnInShowShareSlotWinsOverALowerParkedOneAndCaptureDedupesToo()
    {
        var parked = ShareSlot(1);
        parked.InShow = false;
        var collected = ShowInputRosterSerializer.CaptureFrom([parked, ShareSlot(4)]);
        Assert.Equal(ShowInputKind.Unassigned, collected.Slots.Single(s => s.SlotNumber == 1).Kind);
        Assert.Equal(ShowInputKind.ZoomScreenShare, collected.Slots.Single(s => s.SlotNumber == 4).Kind);

        var twoInShow = ShowInputRosterSerializer.CaptureFrom([ShareSlot(6), ShareSlot(3)]);
        Assert.Equal(ShowInputKind.ZoomScreenShare, twoInShow.Slots.Single(s => s.SlotNumber == 3).Kind);
        Assert.Equal(ShowInputKind.Unassigned, twoInShow.Slots.Single(s => s.SlotNumber == 6).Kind);
    }

    // ---- #1460 review fix 4: picking the share input defaults the layer to Fit ----

    [Fact]
    public void PickingTheShareInputOntoALayerFitsItOnceAndTheOperatorsLaterChoiceStands()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "jamal", FitMode = "fill" };
        var layer = new SceneCanvasLayerViewModel(0, route, [new Participant { Id = "jamal", Name = "Jamal" }],
            [], [ShareSlot(3)], [], _ => { });
        Assert.Equal("fill", layer.FitMode);

        Assert.True(layer.TrySelectSource("input-03"));
        Assert.Equal("fit", layer.FitMode);
        Assert.Equal("fit", route.FitMode);
        Assert.True(route.SourceFramingModified);

        layer.FitMode = "fill"; // the operator's later choice
        layer.AudioRole = "isolated"; // any later route apply
        Assert.Equal("fill", route.FitMode);
        layer.SyncFromRoute(route, [], [], [ShareSlot(3)], []); // a refresh is not a pick
        Assert.Equal("fill", layer.FitMode);
        Assert.Equal("fill", route.FitMode);
    }

    [Fact]
    public void PickingAParticipantInputDoesNotChangeTheFit()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "jamal", FitMode = "fill" };
        var guest = new ShowInputSlot { SlotNumber = 2, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "jamal", InShow = true };
        var layer = new SceneCanvasLayerViewModel(0, route, [new Participant { Id = "jamal", Name = "Jamal" }],
            [], [guest], [], _ => { });
        Assert.True(layer.TrySelectSource("input-02"));
        Assert.Equal("fill", route.FitMode);
    }

    [Fact]
    public void AddingALayerOnTheShareInputStartsAsFit()
    {
        var route = SceneRoutingService.BuildAddedSourceRoute("scene-1", 0, "input-03", null, [ShareSlot(3)]);
        SceneRoutingService.ApplyNormalizeRouteUpdate(route, []);
        Assert.Equal("fit", route.FitMode);
        Assert.True(route.SourceFramingModified);

        var camera = SceneRoutingService.BuildAddedSourceRoute("scene-1", 0, "input-01", null, [ShareSlot(3)]);
        Assert.Equal(SourceRouteVisualDefaults.FitMode, camera.FitMode);
    }

    private static ShowInputSlot ShareSlot(int number) => new()
    {
        SlotNumber = number,
        Kind = ShowInputKind.ZoomScreenShare,
        InShow = true
    };
}
