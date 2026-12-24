using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>SRC-1 (sources-redesign-spec §A2): one unified source picker — kind inferred
/// from the pick, explicit empty-state hints, and NO silent source substitution.</summary>
public sealed class ShowInputUnifiedSourceTests
{
    [Fact]
    public void BuildUnifiedSourceOptions_GroupsAllSourceKindsUnderCanonicalIds()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions(
            [Participant("p-1", "Jane")],
            [Camera("cam-1", "Elgato HD60"), Screen("screen:0", "DISPLAY1")],
            [Asset("a-1", "intro.mp4")]);

        Assert.Contains(options, o => o.Value == "zoom:p-1" && o.Group == "Zoom");
        Assert.Contains(options, o => o.Value == "capture:cam-1" && o.Group == "Camera" && o.Label == "Elgato HD60");
        Assert.Contains(options, o => o.Value == "capture:screen:0" && o.Group == "Screen" && o.Label == "DISPLAY1");
        Assert.Contains(options, o => o.Value == "media:a-1" && o.Group == "Media");
        Assert.DoesNotContain(options, o => ShowInputRosterService.IsHintSourceId(o.Value));
    }

    [Fact]
    public void UnifiedSourceDisplayLabel_CarriesTheGroupSoNoTypeChipIsNeeded()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions(
            [], [Camera("cam-1", "Elgato HD60")], []);

        Assert.Equal("Camera · Elgato HD60",
            ShowInputRosterService.UnifiedSourceDisplayLabel(options, "capture:cam-1"));
        Assert.Null(ShowInputRosterService.UnifiedSourceDisplayLabel(options, null));

        var missing = ShowInputRosterService.BuildUnifiedSourceOptions(
            [], [], [], currentSourceId: "capture:gone", currentSourceLabel: "Steven Smith");
        Assert.Equal("Saved source unavailable — Steven Smith",
            ShowInputRosterService.UnifiedSourceDisplayLabel(missing, "capture:gone"));
    }

    [Fact]
    public void BuildUnifiedSourceOptions_EmptyGroupsRenderHintsNotSilence()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions([], [], []);

        Assert.Contains(options, o => o.Value == "hint:zoom" && o.Group == "Zoom" && o.Label.Contains("join a meeting"));
        Assert.Contains(options, o => o.Value == "hint:media" && o.Group == "Media" && o.Label.Contains("Media tab"));
        // #1460: the Zoom screen share input follows whoever shares, so it can be set up
        // before a meeting; every OTHER empty group is a hint.
        // The Zoom feed input (#1538) likewise needs no meeting.
        Assert.All(options.Where(o => o.Value != ShowInputRosterService.ZoomScreenShareSourceId &&
                                      o.Value != ShowInputRosterService.ZoomFeedSourceId),
            o => Assert.True(ShowInputRosterService.IsHintSourceId(o.Value)));
    }

    [Fact]
    public void BuildUnifiedSourceOptions_MissingCurrentSourceIsPrependedNeverDropped()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions(
            [], [Camera("cam-2", "Other Cam")], [],
            currentSourceId: "capture:cam-1", currentSourceLabel: "Steven Smith");

        Assert.Equal("capture:cam-1", options[0].Value);
        Assert.Equal("Saved source unavailable — Steven Smith", options[0].Label);
    }

    [Theory]
    [InlineData("screen:0", "uvc", ShowInputKind.Screen)]
    [InlineData("dev-1", "blackmagic", ShowInputKind.Blackmagic)]
    [InlineData("dev-2", "aja", ShowInputKind.Aja)]
    [InlineData("dev-3", "srt", ShowInputKind.SrtIngest)]
    [InlineData("ndi-123", "ndi", ShowInputKind.Ndi)]
    [InlineData("dev-4", "uvc", ShowInputKind.UvcWebcam)]
    [InlineData("dev-5", "windows", ShowInputKind.UvcWebcam)]
    [InlineData("browser:1", "browser", ShowInputKind.Browser)]
    public void InferCaptureDeviceKind_MapsDeviceToSlotKind(string id, string vendor, ShowInputKind expected)
    {
        Assert.Equal(expected, ShowInputRosterService.InferCaptureDeviceKind(Device(id, "x", vendor)));
    }

    // ---- Browser sources (BR-1) -----------------------------------------------------

    [Fact]
    public void BrowserSource_GroupsUnderBrowserAndAssignsAsCaptureClass()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions(
            [], [Browser("browser:1", "Browser: https://overlays.example")], []);
        Assert.Contains(options, o =>
            o.Value == "capture:browser:1" && o.Group == "Browser" &&
            o.Label == "Browser: https://overlays.example");

        var editor = Editor(out var slot);
        editor.RefreshSourceOptions([], [Browser("browser:1", "Browser: https://overlays.example")], mediaAssets: []);
        editor.SelectedUnifiedSourceId = "capture:browser:1";
        Assert.Equal(ShowInputKind.Browser, slot.Kind);
        Assert.Equal("browser:1", slot.CaptureDeviceId);
        Assert.True(slot.IsAssigned);
    }

    [Fact]
    public void BrowserSource_RoutesAndMultiviewWiresLikeAnyCaptureDevice()
    {
        var slot = new ShowInputSlot { SlotNumber = 1 };
        slot.Kind = ShowInputKind.Browser;
        slot.CaptureDeviceId = "browser:1";
        slot.InShow = true;

        var route = new SourceRoute { Id = "route-1" };
        ShowInputRosterService.ApplySlotRoute(route, slot);
        Assert.Equal(SourceRouteMode.CaptureDevice, route.Mode);
        Assert.Equal("browser:1", route.CaptureDeviceId);

        var wires = ShowInputRosterService.BuildMultiviewLayoutSources(
            [slot], [], [Browser("browser:1", "Browser: https://overlays.example")]);
        var wire = Assert.Single(wires);
        Assert.Equal("capture:browser:1", wire.SourceId);
        Assert.Equal("capture", wire.Kind);
        Assert.Equal("browser:1", wire.CaptureDeviceId);
    }

    private static CaptureDevice Browser(string id, string name) => Device(id, name, "browser");

    [Fact]
    public void NdiSource_GroupsRoutesAndWiresAsCaptureWithEmbeddedAudio()
    {
        var ndi = Device("ndi-123", "Test Patterns", "ndi");
        var options = ShowInputRosterService.BuildUnifiedSourceOptions([], [ndi], []);
        Assert.Contains(options, o => o.Value == "capture:ndi-123" && o.Group == "NDI");
        Assert.Contains("NDI", ShowInputRosterService.UnifiedSourceGroups);

        var editor = Editor(out var slot);
        editor.RefreshSourceOptions([], [ndi], mediaAssets: []);
        editor.SelectedUnifiedSourceId = "capture:ndi-123";
        Assert.Equal(ShowInputKind.Ndi, slot.Kind);
        Assert.Equal("ndi-123", slot.CaptureDeviceId);
        Assert.Null(slot.AudioDeviceId);
        Assert.True(slot.IsAssigned);
        Assert.True(ShowInputRosterService.UsesNativeCaptureSession(ndi));
        Assert.True(ShowInputRosterService.NativeCaptureSessionStarted(ndi, "connecting"));
        Assert.False(ShowInputRosterService.NativeCaptureSessionStarted(ndi, "failed"));
        Assert.False(ShowInputRosterService.UsesNativeCaptureSession(Camera("cam-1", "UVC")));

        slot.InShow = true;
        var route = new SourceRoute { Id = "route-ndi" };
        ShowInputRosterService.ApplySlotRoute(route, slot);
        Assert.Equal(SourceRouteMode.CaptureDevice, route.Mode);
        Assert.Equal("ndi-123", route.CaptureDeviceId);

        var wire = Assert.Single(ShowInputRosterService.BuildMultiviewLayoutSources([slot], [], [ndi]));
        Assert.Equal("capture:ndi-123", wire.SourceId);
        Assert.Equal("ndi-123", wire.CaptureDeviceId);
    }

    [Fact]
    public void NdiDiscovery_MapsNativeStatusAndKeepsConnectingReceiverSelectable()
    {
        var device = ShowInputRosterService.MapCoreOwnedCaptureDevice(new NativeCaptureDeviceStatus
        {
            Id = "ndi-123", Name = "Test Patterns", Vendor = "ndi",
            ConnectionState = "connecting", Width = 1920, Height = 1080, FrameRate = 30
        });
        Assert.NotNull(device);
        Assert.Equal(ShowInputKind.Ndi, ShowInputRosterService.InferCaptureDeviceKind(device));
        Assert.Equal(CaptureConnectionState.Connected, device.ConnectionState);
        Assert.False(device.SignalPresent);
        Assert.Equal("ndi", device.SelectedInputId);
        var stalled = ShowInputRosterService.MapCoreOwnedCaptureDevice(new NativeCaptureDeviceStatus
        {
            Id = "ndi-123", Name = "Test Patterns", Vendor = "ndi", ConnectionState = "stalled"
        });
        Assert.Equal(CaptureConnectionState.Connected, stalled?.ConnectionState);
        Assert.False(stalled!.SignalPresent);
        var failed = ShowInputRosterService.MapCoreOwnedCaptureDevice(new NativeCaptureDeviceStatus
        {
            Id = "ndi-123", Name = "Test Patterns", Vendor = "ndi", ConnectionState = "failed"
        });
        Assert.Equal(CaptureConnectionState.Error, failed?.ConnectionState);
        Assert.Null(ShowInputRosterService.MapCoreOwnedCaptureDevice(new NativeCaptureDeviceStatus
        {
            Id = "uvc-1", Vendor = "uvc"
        }));
    }

    [Theory]
    [InlineData("screen:0")]
    [InlineData("window:00000000000F176E")]
    public void NativeCapturePendingStartSurvivesRepeatedDiscoveryRefresh(string id)
    {
        var original = Device(id, "Capture", "Screen capture");
        Assert.True(ShowInputRosterService.NativeCaptureSessionStarted(original, "connecting"));
        Assert.False(ShowInputRosterService.NativeCaptureSessionStarted(original, "failed"));
        Assert.False(ShowInputRosterService.NativeCaptureSessionStarted(original, "detected"));
        for (var refresh = 0; refresh < 100; refresh++)
        {
            var pending = ShowInputRosterService.MapCoreOwnedCaptureDevice(new NativeCaptureDeviceStatus
            {
                Id = id, Vendor = "Windows Graphics Capture", ConnectionState = "connecting",
                SignalPresent = false
            });
            Assert.NotNull(pending);
            // Connected means the session request was accepted, not that pixels
            // exist. The independent signal flag must remain false during startup.
            Assert.Equal(CaptureConnectionState.Connected, pending.ConnectionState);
            Assert.False(pending.SignalPresent);
        }
        var failed = ShowInputRosterService.MapCoreOwnedCaptureDevice(new NativeCaptureDeviceStatus
        {
            Id = id, Vendor = "Windows Graphics Capture", ConnectionState = "failed"
        });
        Assert.Equal(CaptureConnectionState.Error, failed?.ConnectionState);
        Assert.False(ShowInputRosterService.NativeCaptureSessionStarted(Camera("cam-1", "UVC"), "connecting"));
    }

    [Fact]
    public void SelectedUnifiedSourceId_SetInfersKindAndAssignsIdsTogether()
    {
        var editor = Editor(out var slot);
        editor.RefreshSourceOptions(
            [Participant("p-1", "Jane")],
            [Camera("cam-1", "Elgato"), Screen("screen:0", "DISPLAY1")],
            mediaAssets: [Asset("a-1", "intro.mp4")]);

        editor.SelectedUnifiedSourceId = "capture:cam-1";
        Assert.Equal(ShowInputKind.UvcWebcam, slot.Kind);
        Assert.Equal("cam-1", slot.CaptureDeviceId);

        editor.SelectedUnifiedSourceId = "capture:screen:0";
        Assert.Equal(ShowInputKind.Screen, slot.Kind);
        Assert.Equal("screen:0", slot.CaptureDeviceId);

        editor.SelectedUnifiedSourceId = "media:a-1";
        Assert.Equal(ShowInputKind.Media, slot.Kind);
        Assert.Equal("media:a-1", slot.ParticipantId);
        Assert.Null(slot.CaptureDeviceId);

        editor.SelectedUnifiedSourceId = "zoom:p-1";
        Assert.Equal(ShowInputKind.ZoomParticipant, slot.Kind);
        Assert.Equal("p-1", slot.ParticipantId);
    }

    [Fact]
    public void SelectedUnifiedSourceId_IgnoresHintRows()
    {
        var editor = Editor(out var slot);
        editor.RefreshSourceOptions([], [Camera("cam-1", "Elgato")], mediaAssets: []);
        editor.SelectedUnifiedSourceId = "capture:cam-1";

        editor.SelectedUnifiedSourceId = "hint:media";

        Assert.Equal(ShowInputKind.UvcWebcam, slot.Kind);
        Assert.Equal("cam-1", slot.CaptureDeviceId);
    }

    [Fact]
    public void GoneSourceIsRetainedAndNeverSubstituted()
    {
        var editor = Editor(out var slot);
        editor.RefreshSourceOptions([], [Camera("cam-1", "Elgato"), Camera("cam-2", "Logi")], mediaAssets: []);
        editor.SelectedUnifiedSourceId = "capture:cam-1";

        // cam-1 unplugs; cam-2 is still there. The old behavior silently re-pointed the
        // slot at cam-2 — the exact live-show hazard SRC-1 removes.
        editor.RefreshSourceOptions([], [Camera("cam-2", "Logi")], mediaAssets: []);

        Assert.Equal("cam-1", slot.CaptureDeviceId);
        Assert.True(editor.IsSourceMissing);
        Assert.False(editor.ShowSourceUnavailableWarning);
        Assert.Equal("Camera · Elgato · Not in show", editor.SelectedUnifiedSourceLabel);
        Assert.Contains(editor.UnifiedSourceOptions, o =>
            o.Value == "capture:cam-1" && o.Label.StartsWith("Saved source unavailable —"));

        // Availability becomes an operator warning only while this slot is enabled.
        editor.InShow = true;
        Assert.True(editor.ShowSourceUnavailableWarning);
        Assert.Equal("Camera · Elgato · Offline", editor.SelectedUnifiedSourceLabel);

        editor.InShow = false;
        Assert.False(editor.ShowSourceUnavailableWarning);

        // The device returns: binding re-attaches and the unavailable state clears.
        editor.RefreshSourceOptions([], [Camera("cam-1", "Elgato"), Camera("cam-2", "Logi")], mediaAssets: []);
        Assert.False(editor.IsSourceMissing);
        Assert.False(editor.ShowSourceUnavailableWarning);
        Assert.Equal("cam-1", slot.CaptureDeviceId);
    }

    [Fact]
    public void UnavailableWindowCaptureUsesFriendlySavedSourceDescription()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions(
            [], [], [], currentSourceId: "capture:window:00000000000307AE");

        Assert.Equal("Saved source unavailable — previous window capture", options[0].Label);
        Assert.DoesNotContain("00000000000307AE", options[0].Label);
    }

    [Fact]
    public void OfflineLabelIsRememberedOnlyForItsOwnAssignment()
    {
        var editor=Editor(out var slot);
        editor.RefreshSourceOptions([Participant("a","Alice"),Participant("b","Bob")],[]);
        editor.SelectedUnifiedSourceId="zoom:a";editor.InShow=true;
        var aliceLabel=editor.SelectedUnifiedSourceLabel;
        editor.RefreshSourceOptions([Participant("b","Bob")],[]);
        Assert.Equal(aliceLabel+" · Offline",editor.SelectedUnifiedSourceLabel);
        Assert.Contains("Saved assignment retained",editor.AssignmentHint);
        editor.SelectedUnifiedSourceId="zoom:b";
        var bobLabel=editor.SelectedUnifiedSourceLabel;
        editor.RefreshSourceOptions([],[]);
        Assert.Equal(bobLabel+" · Offline",editor.SelectedUnifiedSourceLabel);
        slot.ParticipantId="never-seen";
        editor.RefreshSourceOptions([],[]);
        Assert.DoesNotContain("Alice",editor.SelectedUnifiedSourceLabel);
        Assert.DoesNotContain("Bob",editor.SelectedUnifiedSourceLabel);
        editor.RefreshSourceOptions([Participant("never-seen","Carol")],[]);
        Assert.StartsWith("Zoom · Carol",editor.SelectedUnifiedSourceLabel);
        Assert.False(editor.IsSourceMissing);
    }

    private static ShowInputSlotViewModel Editor(out ShowInputSlot slot)
    {
        slot = new ShowInputSlot { SlotNumber = 1 };
        return new ShowInputSlotViewModel(slot, () => { });
    }

    private static Participant Participant(string id, string name) =>
        new() { Id = id, Name = name, Health = FeedHealth.Live };

    private static CaptureDevice Camera(string id, string name) => Device(id, name, "uvc");

    private static CaptureDevice Screen(string id, string name) => Device(id, name, "uvc");

    private static CaptureDevice Device(string id, string name, string vendor) =>
        new()
        {
            Id = id,
            NativeDeviceId = $"native-{id}",
            Name = name,
            Vendor = vendor,
            Inputs = [new CaptureDeviceInput { Id = "input-1", Label = "Input 1" }],
            SelectedInputId = "input-1"
        };

    private static MediaAsset Asset(string id, string name) =>
        new() { Id = id, Name = name, Kind = "video" };
}
