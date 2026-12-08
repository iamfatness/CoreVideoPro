using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public class TilesLayerPayloadBuilderTests
{
    [Fact]
    public void BuildCarriesStylingAndRejectsNonFiniteOrOutOfRangeValues()
    {
        var settings = new DynamicGallerySettings { BorderShape = "rounded", BorderColor = "#123456",
            BorderThickness = 4, CornerRadius = 22, GlowColor = "#abcdef", GlowSize = 12,
            GlowIntensity = 75, GlowSoftness = 40 };
        var style = TilesLayerPayloadBuilder.Build(GalleryScene(settings), [Guest("1")])!.Style;
        Assert.Equal("rounded", style.BorderShape);
        Assert.Equal("#123456", style.BorderColor);
        Assert.Equal(4, style.BorderThickness);
        Assert.Equal(22, style.CornerRadius);
        Assert.Equal(12, style.GlowSize);
        Assert.Equal(75, style.GlowIntensity);
        Assert.Equal(40, style.GlowSoftness);
        settings.BorderThickness = double.NaN;
        settings.CornerRadius = -10;
        settings.GlowSize = 1000;
        settings.GlowIntensity = double.PositiveInfinity;
        settings.GlowSoftness = -1;
        style = TilesLayerPayloadBuilder.Build(GalleryScene(settings), [])!.Style;
        Assert.Equal(0, style.BorderThickness);
        Assert.Equal(0, style.CornerRadius);
        Assert.Equal(64, style.GlowSize);
        Assert.Equal(100, style.GlowIntensity);
        Assert.Equal(0, style.GlowSoftness);
    }
    private static Scene GalleryScene(DynamicGallerySettings? settings = null) => new()
    {
        Id = "scene-1",
        Name = "CoreVideo Tiles",
        Layout = "dynamic-gallery",
        DynamicGallery = settings ?? new DynamicGallerySettings()
    };

    // Production participant ids are BARE Zoom SDK ids — LiveProductionSync.MapRawParticipants
    // sets Id = participant.UserId.Trim() with no scheme prefix (LiveProductionSync.cs:129),
    // and ParticipantMapper.ToParticipant carries that straight through to Participant.Id
    // (ParticipantMapper.cs:11). Every roster fixture here must use that shape, not a
    // pre-qualified "zoom:<id>" one — a pre-qualified fixture only proves an already-correct
    // input stays correct, never that the builder does the qualifying.
    private static Participant Guest(string id, FeedHealth health = FeedHealth.Live) =>
        new() { Id = id, Name = $"Guest {id}", Health = health };

    [Fact]
    public void Build_ReturnsNullForANonGalleryScene()
    {
        // Scene.DynamicGallery is init-only, so build the non-gallery scene
        // directly rather than mutating one after construction.
        var scene = new Scene
        {
            Id = "scene-1",
            Name = "CoreVideo Tiles",
            Layout = "dynamic-gallery",
            DynamicGallery = null
        };
        Assert.Null(TilesLayerPayloadBuilder.Build(scene, [Guest("1")]));
    }

    [Fact]
    public void Build_CarriesEligibleMembersInRosterOrder()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(), [Guest("1"), Guest("p-2"), Guest("3")]);

        Assert.NotNull(payload);
        Assert.Equal(["zoom:1", "zoom:p-2", "zoom:3"], payload!.Members);
    }

    [Fact]
    public void Build_SkipsParticipantsWithVideoOff()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(), [Guest("1"), Guest("p-2", FeedHealth.VideoOff)]);

        Assert.Equal(["zoom:1"], payload!.Members);
    }

    [Fact]
    public void Build_TruncatesToMaxTiles()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(new DynamicGallerySettings { MaxTiles = 2 }),
            [Guest("1"), Guest("p-2"), Guest("3")]);

        Assert.Equal(["zoom:1", "zoom:p-2"], payload!.Members);
    }

    [Fact]
    public void Build_CarriesTheOperatorsStyleVerbatim()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(new DynamicGallerySettings
            {
                TileAspect = "1:1",
                GutterPercent = 2.5,
                MarginPercent = 3.0,
                NameEachTile = true
            }),
            [Guest("1")]);

        Assert.Equal("1:1", payload!.Style.TileAspect);
        Assert.Equal(2.5, payload.Style.GutterPercent);
        Assert.Equal(3.0, payload.Style.MarginPercent);
        Assert.True(payload.Style.NameEachTile);  // #1073
        Assert.False(TilesLayerPayloadBuilder.Build(GalleryScene(new DynamicGallerySettings()), [Guest("1")])!.Style.NameEachTile);
    }

    // The shell must NOT pre-filter on its own idea of liveness beyond video-off.
    // Deciding who actually has frames is the core's job; duplicating it here is
    // how the two ends drift.
    [Fact]
    public void Build_DoesNotDropAParticipantMerelyBecauseItLooksUnhealthy()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(), [Guest("1", FeedHealth.LowResolution)]);

        Assert.Equal(["zoom:1"], payload!.Members);
    }

    // Coordinator review finding (2026-08-15): a bare member id never matches a Zoom frame.
    // MediaCore.cpp's frame-age matcher (~line 4864) only pairs a Zoom frame's bare
    // participantId against a member spelled EXACTLY "zoom:"+pid; an unqualified member is
    // never admitted (admitTilesMembers stays empty), so the wall's background paints and no
    // guest ever appears on it -- silently, since warnUnmatchedCaptureLayer doesn't cover this
    // path. The builder must qualify bare ids with the "zoom:" scheme, mirroring the core's
    // own MediaCore::normalizeIsoSourceId rule (MediaCore.cpp:1936-1941).
    [Fact]
    public void Build_QualifiesBareIdsWithTheZoomScheme()
    {
        var payload = TilesLayerPayloadBuilder.Build(GalleryScene(), [Guest("42")]);

        Assert.Equal(["zoom:42"], payload!.Members);
    }

    // The qualify step must NOT blindly prepend, or a member that already carries a scheme
    // (capture:/media:) becomes "zoom:capture:..." and matches NOTHING. Mirrors
    // MediaCore::normalizeIsoSourceId's "already has a ':' -> keep as-is" guard.
    [Fact]
    public void Build_PassesThroughAnAlreadyQualifiedMemberUnchanged()
    {
        var payload = TilesLayerPayloadBuilder.Build(GalleryScene(), [Guest("capture:cam-1")]);

        Assert.Equal(["capture:cam-1"], payload!.Members);
    }

    // #1071: an IN-SHOW slot bound to a local source (webcam, screen) is eligible beside the
    // video-on Zoom participants. The local ids come from
    // TilesLocalSourcePolicy.LocalVideoSources, already canonical; the builder appends them
    // after the roster so an operator's slot order decides local seating. A bound slot that
    // is not in the show is not seated (review finding 3: a Zoom-only wall must not change
    // on upgrade because a Camera scene's slot exists).
    [Fact]
    public void Build_SeatsInShowCaptureSlotsAfterTheZoomParticipants()
    {
        var slots = new[]
        {
            new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "1", InShow = true },
            new ShowInputSlot { SlotNumber = 2, Kind = ShowInputKind.UvcWebcam, CaptureDeviceId = "cam-1", InShow = true },
            new ShowInputSlot { SlotNumber = 3, Kind = ShowInputKind.Screen, CaptureDeviceId = "screen:1", InShow = true },
            new ShowInputSlot { SlotNumber = 4, Kind = ShowInputKind.UvcWebcam, CaptureDeviceId = "cam-offshow", InShow = false },
        };
        var local = TilesLocalSourcePolicy.LocalVideoSources(slots, []).Select(s => s.Id).ToList();

        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(), [Guest("1"), Guest("p-2", FeedHealth.VideoOff)],
            routedSourceIds: TilesLocalSourcePolicy.RoutedSourceIds(slots), localVideoSourceIds: local);

        Assert.Equal(["zoom:1", "capture:cam-1", "capture:screen:1"], payload!.Members);
    }

    [Fact]
    public void Build_MukanaHandsModePassesHandMembersThrough()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(new DynamicGallerySettings { MembershipMode = "mukana-hands" }),
            [Guest("1"), Guest("2")], mukanaHandMembers: ["zoom:2"]);

        Assert.Equal(["zoom:2"], payload!.Members);
        Assert.Equal("mukana-hands", payload.Style.FillMode);
    }

    [Fact]
    public void MukanaHandMemberWithoutShowInputIsAWireMember()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(new DynamicGallerySettings { MembershipMode = "mukana-hands" }),
            [Guest("1"), Guest("2")], routedSourceIds: new HashSet<string>(), mukanaHandMembers: ["zoom:1"]);

        Assert.Contains("zoom:1", payload!.Members);
    }

    [Fact]
    public void Build_RoutedModeFiltersLocalMembersLikeZoomOnes()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(new DynamicGallerySettings { MembershipMode = "routed" }),
            [Guest("1"), Guest("2")],
            routedSourceIds: ["zoom:2", "capture:cam-1"],
            localVideoSourceIds: ["capture:cam-1", "media:clip-7"]);

        Assert.Equal(["zoom:2", "capture:cam-1"], payload!.Members);
    }

    // A local id must arrive canonical. A bare device id would be qualified "zoom:<id>" and
    // match no frame, so the builder refuses it rather than seating a tile that never draws.
    [Fact]
    public void Build_IgnoresANonCanonicalLocalIdAndDeduplicatesACanonicalOne()
    {
        var payload = TilesLayerPayloadBuilder.Build(
            GalleryScene(), [Guest("1")], localVideoSourceIds: ["cam-1", "zoom:1", "capture:cam-1", "capture:cam-1"]);

        Assert.Equal(["zoom:1", "capture:cam-1"], payload!.Members);
    }
}
