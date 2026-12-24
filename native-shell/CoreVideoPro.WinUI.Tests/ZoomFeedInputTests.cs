using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1538 phase 2 (docs/reference/zoom-feed.md "Shell (lane L4)"): the "Zoom feed" Show Input is meeting B's
/// sound back, the core's <c>zoom-feed</c> source. Audio only, one per show, its own always-present A1 strip.</summary>
public sealed class ZoomFeedInputTests
{
    [Fact]
    public void TheKindIsAppendedLastAndRoundTripsThroughTheRosterByName()
    {
        Assert.Equal(ShowInputKind.ZoomFeed, Enum.GetValues<ShowInputKind>().Last());

        var json = ShowInputRosterSerializer.Serialize(ShowInputRosterSerializer.CaptureFrom([FeedSlot(4)]));
        Assert.Contains("\"ZoomFeed\"", json);
        var restored = new ShowInputSlot { SlotNumber = 4 };
        ShowInputRosterSerializer.ApplyTo([restored], ShowInputRosterSerializer.Deserialize(json));
        Assert.Equal(ShowInputKind.ZoomFeed, restored.Kind);
        Assert.True(restored.InShow);
        Assert.True(restored.IsAssigned);
    }

    [Fact]
    public void IsAssignedWithNoBinding()
    {
        var slot = FeedSlot(3);
        Assert.Null(slot.ParticipantId);
        Assert.Null(slot.CaptureDeviceId);
        Assert.Null(slot.AudioDeviceId);
        Assert.True(slot.IsAssigned);
        Assert.False(slot.IsAudioPickerEnabled);
        Assert.Equal("Zoom feed", slot.KindLabel);
        Assert.Equal("zoom-feed", ShowInputRosterService.SlotSourceId(slot));
        Assert.Contains(ShowInputRosterService.KindOptions, option => option.Value == ShowInputKind.ZoomFeed && option.Label == "Zoom feed");
        Assert.Equal("zoom-feed", StudioViewModel.ResolveShowInputAudioRoutingId(slot, "input:3"));
        Assert.True(StudioViewModel.IsShowInputAudioSource(slot));

        var editor = new ShowInputSlotViewModel(slot, () => { });
        editor.RefreshSourceOptions([], [], zoomFeedSlotNumber: 3);
        Assert.False(editor.IsSourceMissing);
        Assert.False(editor.ShowIsoToggle);
        Assert.Equal("Zoom · Zoom feed", editor.SelectedUnifiedSourceLabel);
    }

    [Fact]
    public void NeverAPictureSource()
    {
        // Not a layer option.
        var route = new SourceRoute { Id = "layer", Mode = SourceRouteMode.Fixed, ParticipantId = "jamal" };
        var layer = new SceneCanvasLayerViewModel(0, route, [new Participant { Id = "jamal", Name = "Jamal" }],
            [], [FeedSlot(3)], [], _ => { });
        Assert.DoesNotContain(layer.ParticipantOptions, option => option.Value == "input-03");

        // A stored layer that names it carries nothing (the empty box), never another source.
        var stored = new SourceRoute { Id = "r", Mode = SourceRouteMode.CaptureDevice, CaptureDeviceId = "stale", ParticipantId = "stale" };
        ShowInputRosterService.ApplySlotRoute(stored, FeedSlot(3));
        Assert.Equal(SourceRouteMode.Fixed, stored.Mode);
        Assert.Null(stored.ParticipantId);
        Assert.Null(stored.CaptureDeviceId);

        // Not a wall tile and never an "unresolved assignment".
        Assert.Empty(ShowInputRosterService.BuildMultiviewLayoutSources([FeedSlot(3)], [], []));
        Assert.Empty(ShowInputRosterService.DescribeUnresolvedAssignments([FeedSlot(3)], [], []));
    }

    [Fact]
    public void ThePickerOffersItOncePerShow()
    {
        var offered = Assert.Single(ShowInputRosterService.BuildUnifiedSourceOptions([], [], []),
            item => item.Value == ShowInputRosterService.ZoomFeedSourceId);
        Assert.Equal("Zoom", offered.Group);
        Assert.Equal("Zoom feed", offered.Label);

        var holderSlot = FeedSlot(1);
        var otherSlot = new ShowInputSlot { SlotNumber = 2 };
        var holder = new ShowInputSlotViewModel(holderSlot, () => { });
        var other = new ShowInputSlotViewModel(otherSlot, () => { });
        holder.RefreshSourceOptions([], [], zoomFeedSlotNumber: 1);
        other.RefreshSourceOptions([], [], zoomFeedSlotNumber: 1);
        Assert.DoesNotContain(other.UnifiedSourceOptions, item => item.Value == ShowInputRosterService.ZoomFeedSourceId);
        other.SelectedUnifiedSourceId = ShowInputRosterService.ZoomFeedSourceId; // a stale list
        Assert.Equal(ShowInputKind.Unassigned, otherSlot.Kind);

        holder.Unassign();
        other.RefreshSourceOptions([], [], zoomFeedSlotNumber: null);
        other.SelectedUnifiedSourceId = ShowInputRosterService.ZoomFeedSourceId;
        Assert.Equal(ShowInputKind.ZoomFeed, otherSlot.Kind);

        // Roster garbage collection keeps one: the in-show slot over a lower parked one.
        var parked = FeedSlot(1);
        parked.InShow = false;
        var collected = ShowInputRosterSerializer.CaptureFrom([parked, FeedSlot(4)]);
        Assert.Equal(ShowInputKind.Unassigned, collected.Slots.Single(s => s.SlotNumber == 1).Kind);
        Assert.Equal(ShowInputKind.ZoomFeed, collected.Slots.Single(s => s.SlotNumber == 4).Kind);
    }

    [Fact]
    public void ZoomFeedStripAlwaysPresentWithProgramSends()
    {
        Assert.Contains("zoom-feed", StudioViewModel.AlwaysPresentAudioSourceIds());
        Assert.False(MixerChannelSetPolicy.IsZoomParticipantChannel("zoom-feed"));
        Assert.True(MixerChannelSetPolicy.DisplayOnMixer("zoom-feed", new HashSet<string>()));

        foreach (var mode in new[] { ZoomAudioMode.PerGuestIso, ZoomAudioMode.ProgramMix })
        {
            var sources = new List<RoutingSource>();
            StudioViewModel.AddFixedAudioRoutingSources(sources, mode);
            var row = Assert.Single(sources, source => source.Id == "zoom-feed");
            Assert.Equal("Zoom feed", row.Label);
            Assert.False(row.DefaultUnrouted);
            // Beside the Zoom screen share row.
            Assert.Equal(sources.FindIndex(source => source.Id == "zoom-share-audio") + 1, sources.IndexOf(row));
        }

        var sends = StudioViewModel.EnsureDefaultZoomFeedRoutingSends([], operatorOwnsRouting: false);
        Assert.Equal(["master", "pgm-l", "pgm-r", "stream", "mon"], sends.Select(send => send.BusId));
        Assert.All(sends, send => { Assert.Equal("zoom-feed", send.SourceId); Assert.Equal(0, send.GainDb); });
        var kept = StudioViewModel.EnsureDefaultZoomFeedRoutingSends([new MediaCoreAudioRoutingSendWire("zoom-feed", "master", -6)], false);
        Assert.Contains(kept, send => send.BusId == "master" && send.GainDb == -6);
        Assert.Equal(5, kept.Count);
    }

    [Fact]
    public void OperatorRoutingPersists()
    {
        var sources = new List<RoutingSource>();
        StudioViewModel.AddFixedAudioRoutingSources(sources, ZoomAudioMode.PerGuestIso);
        var matrix = new AudioRoutingMatrixViewModel();
        matrix.Build(sources);
        Assert.Equal(5, matrix.RowSends("zoom-feed")!.Count);

        Assert.True(matrix.SetRouted("zoom-feed", "stream", false));
        var owned = StudioViewModel.CaptureZoomFeedRouting(matrix)!;
        Assert.DoesNotContain(owned, send => send.BusId == "stream");
        Assert.Empty(StudioViewModel.EnsureDefaultZoomFeedRoutingSends([], operatorOwnsRouting: true));

        var json = ProductionOutputPreferencesSerializer.Serialize(new ProductionOutputPreferences { ZoomFeedRouting = owned });
        var reloaded = ProductionOutputPreferencesSerializer.Deserialize(json)!.ZoomFeedRouting!;

        var restartedSources = new List<RoutingSource>();
        StudioViewModel.AddFixedAudioRoutingSources(restartedSources, ZoomAudioMode.PerGuestIso, zoomFeedRoutingOwned: true);
        var restarted = new AudioRoutingMatrixViewModel();
        restarted.Build(restartedSources);
        Assert.Empty(restarted.RowSends("zoom-feed")!);
        Assert.True(StudioViewModel.RestoreZoomFeedRouting(restarted, reloaded));
        var restored = restarted.RowSends("zoom-feed")!;
        Assert.Equal(4, restored.Count);
        Assert.DoesNotContain(restored, send => send.BusId == "stream");
        Assert.Null(ProductionOutputPreferencesSerializer.Deserialize(
            ProductionOutputPreferencesSerializer.Serialize(new ProductionOutputPreferences()))!.ZoomFeedRouting);
    }

    private static ShowInputSlot FeedSlot(int number) => new()
    {
        SlotNumber = number,
        Kind = ShowInputKind.ZoomFeed,
        InShow = true
    };
}
