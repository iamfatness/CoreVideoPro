using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class SceneCanvasSourceSelectionTests
{
    private static readonly Participant[] Participants =
    [new() { Id = "jamal", Name = "Jamal" }, new() { Id = "other", Name = "Other guest" }];

    private static SceneCanvasLayerViewModel Model(SourceRoute route, Action<SceneCanvasLayerViewModel>? changed = null) =>
        new(0, route, Participants, [], [], [], changed ?? (_ => { }));

    [Fact]
    public void FeedPickerSwitchesBetweenPinnedSpeakerAndSlidesWithoutReplacingTheLayer()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2 };
        var layer = Model(route);
        Assert.True(layer.TrySelectSource("active-speaker"));
        Assert.Equal(SourceRouteMode.ActiveSpeaker, route.Mode);
        Assert.Null(route.ShowInputSlotNumber);
        Assert.Null(route.ParticipantId);
        Assert.True(layer.TrySelectSource("screen-share"));
        Assert.Equal(SourceRouteMode.ScreenShare, route.Mode);
        Assert.Equal("fit", route.FitMode);
        Assert.True(layer.TrySelectSource("other"));
        Assert.Equal(SourceRouteMode.Fixed, route.Mode);
        Assert.Equal("other", route.ParticipantId);
        Assert.True(layer.TrySelectSource("active-speaker"));
        Assert.Null(route.ParticipantId);
        Assert.Equal("layer", route.Id);
    }

    [Fact]
    public void ClickingAnAutomaticLayerDoesNotPinTheFirstRosterParticipant()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.ActiveSpeaker };
        var layer = Model(route);
        layer.ApplyRoute(); // Pointer release commits even when the click did not drag.
        Assert.Equal(SourceRouteMode.ActiveSpeaker, route.Mode);
        Assert.Null(route.ParticipantId);
        Assert.Equal(string.Empty, layer.ParticipantId);
    }

    [Fact]
    public void GeometryEditDoesNotFillAnUnassignedFixedSource()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed };
        var layer = Model(route);
        layer.SetCanvasRect(0.1, 0.1, 0.5, 0.5);
        Assert.True(string.IsNullOrEmpty(route.ParticipantId));
        Assert.NotEqual("jamal", layer.ParticipantId);
    }

    [Fact]
    public void FixedRouteNormalizationNeverSubstitutesFirstRosterParticipant()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed };

        var normalized = CoreVideoPro.WinUI.Services.SceneRoutingService.NormalizeRouteUpdate(route, Participants);

        Assert.Null(normalized.ParticipantId);
        Assert.NotEqual("jamal", normalized.ParticipantId);
    }
    [Fact]
    public void ExplicitAutomaticModeClearsOldPinButExplicitPersonStillPins()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "other" };
        var layer = Model(route);
        layer.Mode = "active-speaker";
        Assert.Equal(SourceRouteMode.ActiveSpeaker, route.Mode);
        Assert.Null(route.ParticipantId);
        layer.ParticipantId = "other";
        Assert.Equal(SourceRouteMode.Fixed, route.Mode);
        Assert.Equal("other", route.ParticipantId);
    }

    [Fact]
    public void SnapshotRefreshPreservesAutomaticRouteAndStableOptions()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.ActiveSpeaker };
        var changes = 0;
        var layer = Model(route, _ => changes++);
        var options = layer.ParticipantOptions;
        layer.SyncFromRoute(route, Participants, [], [], []);
        Assert.Same(options, layer.ParticipantOptions);
        Assert.Equal(string.Empty, layer.ParticipantId);
        Assert.Equal(0, changes);
        layer.SetSourceOffset(0.2, 0.1);
        Assert.Equal(SourceRouteMode.ActiveSpeaker, route.Mode);
        Assert.Null(route.ParticipantId);
    }

    [Fact]
    public void MissingSourceIdentityIsRetainedInsteadOfPickingRosterFallback()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "temporarily-offline" };
        var layer = Model(route);
        layer.SyncFromRoute(route, Participants, [], [], []);
        layer.ApplyRoute();
        Assert.Equal("temporarily-offline", route.ParticipantId);
        Assert.Equal("temporarily-offline", layer.ParticipantId);
    }

    [Fact]
    public void MissingShowInputKeepsItsSlotIdentity()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 4 };
        var layer = Model(route);
        layer.SyncFromRoute(route, Participants, [], [], []);
        Assert.Equal("input-04", layer.ParticipantId);
        Assert.Equal(4, route.ShowInputSlotNumber);
    }
    [Fact]
    public void SourceSelectionIgnoresTransientNullAndSyncCallbacks()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "other" };
        var layer = Model(route);
        Assert.False(layer.TrySelectSource(null));
        Assert.False(layer.TrySelectSource("unknown"));
        Assert.Equal("other", route.ParticipantId);
        var automatic = new SourceRoute { Id = "layer", Mode = SourceRouteMode.ActiveSpeaker };
        System.ComponentModel.PropertyChangedEventHandler handler = (_, e) =>
        {
            if (e.PropertyName == nameof(layer.ParticipantOptions))
                Assert.False(layer.TrySelectSource("jamal"));
        };
        layer.PropertyChanged += handler;
        layer.SyncFromRoute(automatic, Participants, [], [], []);
        Assert.Equal(SourceRouteMode.ActiveSpeaker, automatic.Mode);
        Assert.Equal(string.Empty, layer.ParticipantId);
        Assert.Contains(layer.ParticipantOptions, option => option.Value == "" && option.Label == "Automatic - Active Speaker");
        layer.PropertyChanged -= handler;
        Assert.True(layer.TrySelectSource("other"));
        Assert.Equal(SourceRouteMode.Fixed, automatic.Mode);
        Assert.Equal("other", automatic.ParticipantId);
    }
    [Fact]
    public void SelectedShowInputOptionPinsItsParticipantAndNotifiesPreviewOnce()
    {
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.ActiveSpeaker };
        var john = new Participant { Id = "john", Name = "John" };
        var slot = new ShowInputSlot
        {
            SlotNumber = 7, Kind = ShowInputKind.ZoomParticipant,
            ParticipantId = john.Id, InShow = true
        };
        var changes = 0;
        var layer = new SceneCanvasLayerViewModel(0, route, [.. Participants, john], [], [slot], [], _ => changes++);
        // The old SelectedValue is still the automatic entry when the selection
        // event arrives. Commit the newly added item, as the view handler does.
        Assert.Equal(string.Empty, layer.ParticipantId);
        var addedItem = layer.ParticipantOptions.Single(option => option.Value == "input-07");
        Assert.True(layer.TrySelectSourceOption(addedItem));
        Assert.Equal("input-07", layer.ParticipantId);
        Assert.Equal(7, route.ShowInputSlotNumber);
        Assert.Equal("john", route.ParticipantId);
        Assert.Equal(SourceRouteMode.Fixed, route.Mode);
        Assert.Equal(1, changes);
        Assert.False(layer.TrySelectSourceOption(null));
        Assert.Equal(1, changes);
    }

    [Fact]
    public void NdiShowInputOptionPinsCaptureRoute()
    {
        var slot = new ShowInputSlot
        {
            SlotNumber = 2, Kind = ShowInputKind.Ndi,
            CaptureDeviceId = "ndi-123", InShow = true
        };
        var route = new SourceRoute { Id = "ndi-layer", Mode = SourceRouteMode.ActiveSpeaker };
        var layer = new SceneCanvasLayerViewModel(0, route, Participants, [], [slot], [], _ => { });
        var option = layer.ParticipantOptions.Single(item => item.Value == "input-02");

        Assert.True(layer.TrySelectSourceOption(option));
        Assert.Equal(SourceRouteMode.CaptureDevice, route.Mode);
        Assert.Equal("ndi-123", route.CaptureDeviceId);
        Assert.Equal(2, route.ShowInputSlotNumber);
    }

    // #480 live case: the source dropdown's list refresh writes a blank as an
    // operator pick (SourcesPage.OnLayerSourceSelectionChanged). Only an
    // operator gesture may change a layer's source.
    [Fact]
    public void RebuildingSourceOptionsDoesNotWriteABlankAsAnOperatorPick()
    {
        var slot = new ShowInputSlot
        {
            SlotNumber = 1,
            Kind = ShowInputKind.ZoomParticipant,
            ParticipantId = "jamal",
            InShow = true
        };
        var route = new SourceRoute
        {
            Id = "layer",
            Mode = SourceRouteMode.Fixed,
            ShowInputSlotNumber = 1,
            ParticipantId = "jamal"
        };
        var layer = new SceneCanvasLayerViewModel(0, route, Participants, [], [slot], [], _ => { });
        Assert.Equal("input-01", layer.ParticipantId);

        // Roster refresh rebuilds the option list. WinUI then fires
        // SelectionChanged with the blank placeholder as the added item.
        layer.SyncFromRoute(
            route,
            [.. Participants, new Participant { Id = "new", Name = "New guest" }],
            [],
            [slot],
            []);
        var blank = layer.ParticipantOptions.Single(option => option.Value == "");
        Assert.False(layer.TryCommitSourceOption(blank, operatorGesture: false));
        Assert.Equal("input-01", layer.ParticipantId);
        Assert.Equal(1, route.ShowInputSlotNumber);
        Assert.Equal("jamal", route.ParticipantId);
    }

    [Fact]
    public void AListRebuildDuringAnOperatorPickDoesNotWriteABlank()
    {
        var slot = new ShowInputSlot
        {
            SlotNumber = 1,
            Kind = ShowInputKind.ZoomParticipant,
            ParticipantId = "jamal",
            InShow = true
        };
        var route = new SourceRoute
        {
            Id = "layer",
            Mode = SourceRouteMode.Fixed,
            ShowInputSlotNumber = 1,
            ParticipantId = "jamal"
        };
        var layer = new SceneCanvasLayerViewModel(0, route, Participants, [], [slot], [], _ => { });
        var optionsBefore = layer.ParticipantOptions;
        layer.BeginOperatorSourcePick();
        layer.SyncFromRoute(
            route,
            [.. Participants, new Participant { Id = "new", Name = "New guest" }],
            [],
            [slot],
            []);
        // The open picker keeps its list; replacing it would select the blank row.
        Assert.Same(optionsBefore, layer.ParticipantOptions);
        Assert.Equal("input-01", layer.ParticipantId);
        Assert.Equal(1, route.ShowInputSlotNumber);
        layer.EndOperatorSourcePick();
        Assert.Contains(layer.ParticipantOptions, option => option.Value == "new");
        Assert.Equal("input-01", layer.ParticipantId);
        Assert.Equal(1, route.ShowInputSlotNumber);
    }

    [Fact]
    public void AnOperatorCanClearALayerSourceToBlank()
    {
        var slot = new ShowInputSlot
        {
            SlotNumber = 1,
            Kind = ShowInputKind.ZoomParticipant,
            ParticipantId = "jamal",
            InShow = true
        };
        var route = new SourceRoute
        {
            Id = "layer",
            Mode = SourceRouteMode.Fixed,
            ShowInputSlotNumber = 1,
            ParticipantId = "jamal"
        };
        var layer = new SceneCanvasLayerViewModel(0, route, Participants, [], [slot], [], _ => { });
        var blank = layer.ParticipantOptions.Single(option => option.Value == "");
        Assert.True(layer.TryCommitSourceOption(blank, operatorGesture: true));
        Assert.Equal(string.Empty, layer.ParticipantId);
        Assert.Null(route.ShowInputSlotNumber);
    }

    [Fact]
    public void RefreshLogLineNamesTheCauseTheWaySlotWritesDo()
    {
        Assert.Equal(
            "scene source selected: layer=0 source= by=refresh-ignored",
            LayerSourceSelectionPolicy.FormatLog(0, "", LayerSourceSelectionPolicy.RefreshIgnoredCause));
        Assert.Equal(
            "scene source selected: layer=1 source=input-01 by=operator",
            LayerSourceSelectionPolicy.FormatLog(1, "input-01", LayerSourceSelectionPolicy.OperatorCause));
    }

}
