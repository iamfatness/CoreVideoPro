using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1429: Bars &amp; tone is a built-in, always-available source that routes like any
/// capture-family source (capture:builtin.bars, a capture-input route).</summary>
public sealed class BarsToneSourceTests
{
    [Fact]
    public void BuiltInDeviceAppearsInItsOwnPickerGroupEvenWithNothingElseConnected()
    {
        var options = ShowInputRosterService.BuildUnifiedSourceOptions(
            [], [BuiltInSources.CreateBarsToneDevice()], []);

        var bars = Assert.Single(options, option => option.Value == "capture:builtin.bars");
        Assert.Equal("Bars & tone", bars.Label);
        Assert.Equal("Built in", bars.Group);
        Assert.Contains("Built in", ShowInputRosterService.UnifiedSourceGroups);
        Assert.Equal("Built in · Bars & tone", ShowInputRosterService.UnifiedSourceDisplayLabel(options, "capture:builtin.bars"));
    }

    [Fact]
    public void TheBarsToneKindOffersOnlyTheBuiltInDevice()
    {
        var options = ShowInputRosterService.BuildSourceOptions(
            ShowInputKind.BarsTone, [],
            [BuiltInSources.CreateBarsToneDevice(), new CaptureDevice
            {
                Id = "cam-1", NativeDeviceId = "cam-1", Vendor = "uvc", Name = "Cam",
                Inputs = [new CaptureDeviceInput { Id = "i", Label = "i" }], SelectedInputId = "i"
            }]);
        var only = Assert.Single(options);
        Assert.Equal("builtin.bars", only.Value);
    }

    [Fact]
    public void BuiltInDeviceInfersTheBarsToneKind()
    {
        Assert.Equal(ShowInputKind.BarsTone,
            ShowInputRosterService.InferCaptureDeviceKind(BuiltInSources.CreateBarsToneDevice()));
        Assert.False(ShowInputRosterService.UsesNativeCaptureSession(BuiltInSources.CreateBarsToneDevice()));
    }

    [Fact]
    public void ASlotHoldingBarsRoutesAsCaptureInputAndWiresToTheWall()
    {
        var slot = BarsSlot();
        Assert.True(slot.IsAssigned);
        Assert.Equal("Bars & tone", slot.KindLabel);
        Assert.Equal("capture:builtin.bars", ShowInputRosterService.SlotSourceId(slot));

        var route = new SourceRoute { Id = "route-1" };
        ShowInputRosterService.ApplySlotRoute(route, slot);
        Assert.Equal(SourceRouteMode.CaptureDevice, route.Mode);
        Assert.Equal("builtin.bars", route.CaptureDeviceId);
        Assert.Null(route.ParticipantId);

        var wire = Assert.Single(ShowInputRosterService.BuildMultiviewLayoutSources(
            [slot], [], [BuiltInSources.CreateBarsToneDevice()]));
        Assert.Equal("capture:builtin.bars", wire.SourceId);
        Assert.Equal("capture", wire.Kind);
        Assert.Equal("builtin.bars", wire.CaptureDeviceId);
    }

    [Fact]
    public void AudioStripExistsOnlyWhileTheSourceIsInUse()
    {
        Assert.Empty(BuiltInSources.BarsToneAudioSourceIds([new ShowInputSlot { SlotNumber = 1 }]));
        Assert.Equal(["capture:builtin.bars"], BuiltInSources.BarsToneAudioSourceIds([BarsSlot()]));
        Assert.Equal(["capture:builtin.bars"], BuiltInSources.BarsToneAudioSourceIds(
            [], [new SourceRoute { Id = "r", Mode = SourceRouteMode.CaptureDevice, CaptureDeviceId = "builtin.bars" }]));
    }

    [Fact]
    public void DefaultSendsFeedTheProgramBusesAndKeepAnOperatorSend()
    {
        IReadOnlyList<MediaCoreAudioRoutingSendWire> operatorSends =
            [new MediaCoreAudioRoutingSendWire("capture:builtin.bars", "mon", -12)];
        var sends = BuiltInSources.EnsureDefaultAudioRoutingSends(operatorSends, ["capture:builtin.bars"]);

        Assert.Equal(5, sends.Count);
        Assert.Equal(-12, Assert.Single(sends, send => send.BusId == "mon").GainDb);
        foreach (var bus in new[] { "master", "pgm-l", "pgm-r", "stream" })
        {
            Assert.Contains(sends, send => send.SourceId == "capture:builtin.bars" && send.BusId == bus && send.GainDb == 0);
        }

        Assert.Same(operatorSends, BuiltInSources.EnsureDefaultAudioRoutingSends(operatorSends, []));
    }

    [Theory]
    [InlineData(-20.0, -20.0)]
    [InlineData(-18.0, -18.0)]
    [InlineData(-6.0, -20.0)]
    [InlineData(0.0, -20.0)]
    public void ToneLevelIsMinus20OrEbuMinus18Only(double stored, double expected)
    {
        Assert.Equal(expected, BuiltInSources.NormalizeToneLevel(stored));
    }

    [Fact]
    public void ToneLevelLabelsNameTheLevel()
    {
        Assert.Equal("Tone −20 dBFS", StudioViewModel.FormatBarsToneLevel(-20));
        Assert.Equal("Tone −18 dBFS (EBU)", StudioViewModel.FormatBarsToneLevel(-18));
    }

    [Fact]
    public void BarsSlotRoundTripsThroughTheRosterStore()
    {
        var json = ShowInputRosterSerializer.Serialize(ShowInputRosterSerializer.CaptureFrom([BarsSlot()]));
        Assert.Contains("\"BarsTone\"", json);
        var restored = new ShowInputSlot { SlotNumber = 1 };
        ShowInputRosterSerializer.ApplyTo([restored], ShowInputRosterSerializer.Deserialize(json));
        Assert.Equal(ShowInputKind.BarsTone, restored.Kind);
        Assert.Equal("builtin.bars", restored.CaptureDeviceId);
        Assert.True(restored.InShow);
    }

    private static ShowInputSlot BarsSlot() => new()
    {
        SlotNumber = 1,
        Kind = ShowInputKind.BarsTone,
        CaptureDeviceId = BuiltInSources.BarsToneDeviceId,
        InShow = true
    };
}
