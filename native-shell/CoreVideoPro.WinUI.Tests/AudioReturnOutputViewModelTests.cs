using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Audio return device outputs on the Output page (#1538 spec §6.2, docs/reference/audio-returns.md).</summary>
public sealed class AudioReturnOutputViewModelTests
{
    private static readonly AudioRenderDevice SystemDefault = new() { Id = "default", NativeDeviceId = "", Name = "System default output", IsDefault = true };
    private static readonly AudioRenderDevice Interface = new() { Id = "a", NativeDeviceId = "{0.0.0.00000000}.{aaa}", Name = "Interface 1-2" };
    private static readonly AudioRenderDevice Codec = new() { Id = "b", NativeDeviceId = "{0.0.0.00000000}.{bbb}", Name = "Codec line" };

    private static NativeMediaCoreAudioReturnOutput Core(string state, double latencyMs = 0, string error = "", bool exclusive = true) =>
        new() { BusId = "ret-1", Enabled = true, State = state, LatencyMs = latencyMs, Error = error, Exclusive = exclusive, DeviceName = "Interface 1-2" };

    [Fact]
    public void TheDevicePickerOffersRealDevicesOnly()
    {
        var row = new AudioReturnOutputViewModel(1);
        row.SetDevices([SystemDefault, Interface, Codec]);
        Assert.Equal(["Interface 1-2", "Codec line"], row.Devices.Select(d => d.Name));
        Assert.False(row.CanTurnOn);
        row.SelectedDevice = row.Devices[1];
        Assert.True(row.CanTurnOn);
        Assert.Equal(Codec.NativeDeviceId, row.DeviceId);
    }

    [Fact]
    public void StatusAndLatencyAreTheCoresMeasurements()
    {
        var row = new AudioReturnOutputViewModel(1);
        Assert.Equal("Off", row.StatusLabel);
        Assert.Equal("—", row.LatencyLabel);
        row.SetDevices([Interface]);
        row.SelectedDevice = row.Devices[0];
        row.IsOn = true;
        Assert.Equal("Starting", row.StatusLabel);
        row.Core = Core("running", 41.26);
        Assert.Equal("Live", row.StatusLabel);
        Assert.Equal("41.3 ms", row.LatencyLabel);
        Assert.Equal("Exclusive", row.ModeLabel);
        Assert.False(row.IsError);
        row.Core = Core("error", error: "Device removed.");
        Assert.Equal("Error · Device removed.", row.StatusLabel);
        Assert.True(row.IsError);
        Assert.Equal("—", row.LatencyLabel);
        row.IsOn = false;
        Assert.Equal("Off", row.StatusLabel);
        Assert.False(row.IsError);
    }

    [Fact]
    public void ADeviceThatDisappearsStaysTheTarget()
    {
        var row = new AudioReturnOutputViewModel(2);
        row.SetDevices([Interface, Codec]);
        row.SelectedDevice = row.Devices[0];
        row.IsOn = true;
        row.SetDevices([Codec]); // the interface was unplugged
        Assert.Null(row.SelectedDevice);
        Assert.Equal(Interface.NativeDeviceId, row.DeviceId);
        var wire = row.ToWire();
        Assert.Equal(new MediaCoreAudioReturnOutputWire("ret-2", Interface.NativeDeviceId, "Interface 1-2", true), wire);
        row.SetDevices([Interface, Codec]); // back
        Assert.Same(row.Devices[0], row.SelectedDevice);
    }

    [Fact]
    public void EachRowIsOneSetAudioReturnOutputCommand()
    {
        var context = new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "scene",
            AudioReturnOutputs =
            [
                new MediaCoreAudioReturnOutputWire("ret-1", Interface.NativeDeviceId, "Interface 1-2", true),
                new MediaCoreAudioReturnOutputWire("ret-2", "", "", false),
            ]
        };
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(context).Where(c => c.Type == "set-audio-return-output").ToList();
        Assert.Equal(2, commands.Count);
        Assert.Equal("ret-1", commands[0].ExtensionData!["busId"].GetString());
        Assert.Equal(Interface.NativeDeviceId, commands[0].ExtensionData["deviceId"].GetString());
        Assert.True(commands[0].ExtensionData["enabled"].GetBoolean());
        Assert.False(commands[1].ExtensionData!["enabled"].GetBoolean());
    }

    [Fact]
    public void ThePerfLineCarriesEveryCounter()
    {
        var line = StudioViewModel.AudioReturnOutputPerfLine(new NativeMediaCoreAudioReturnOutput
        {
            BusId = "ret-1", State = "running", DeviceName = "Interface 1-2", Exclusive = true, DeviceSampleRate = 48000,
            LatencyMs = 41.26, Underruns = 2, UnderrunFrames = 480, OverrunFrames = 960, DriftPpm = -12.34, CorrectionPpm = -13.5, Retries = 1
        });
        Assert.Equal("audio return output ret-1 state=running device='Interface 1-2' mode=exclusive rate=48000 latencyMs=41.3 underruns=2 underrunFrames=480 overrunFrames=960 driftPpm=-12.3 correctionPpm=-13.5 retries=1", line);
    }

    [Fact]
    public void TheCoreStateParsesReturnOutputs()
    {
        const string json = "{\"status\":\"live\",\"summary\":\"\",\"returnOutputs\":[{\"busId\":\"ret-1\",\"enabled\":true,\"state\":\"running\",\"deviceId\":\"x\",\"deviceName\":\"Interface\",\"exclusive\":true,\"deviceSampleRate\":48000,\"latencyMs\":41.2,\"underruns\":0,\"underrunFrames\":0,\"overrunFrames\":3,\"driftPpm\":12.5,\"correctionPpm\":11.0,\"retries\":0,\"error\":\"\"}]}";
        var matrix = System.Text.Json.JsonSerializer.Deserialize<NativeMediaCoreAudioRoutingMatrix>(json,
            new System.Text.Json.JsonSerializerOptions { PropertyNameCaseInsensitive = true })!;
        var output = Assert.Single(matrix.ReturnOutputs);
        Assert.Equal("running", output.State);
        Assert.Equal(41.2, output.LatencyMs);
        Assert.Equal(3, output.OverrunFrames);
        Assert.Equal(12.5, output.DriftPpm);
    }

    [Fact]
    public void TheDeviceChoiceIsSavedAndOnIsNot()
    {
        var saved = new ProductionOutputPreferences
        {
            AudioReturnOutputs = [new AudioReturnOutputPreference { BusId = "ret-3", DeviceId = Codec.NativeDeviceId, DeviceName = "Codec line" }]
        };
        var loaded = System.Text.Json.JsonSerializer.Deserialize<ProductionOutputPreferences>(System.Text.Json.JsonSerializer.Serialize(saved))!;
        var row = new AudioReturnOutputViewModel(3);
        var pref = Assert.Single(loaded.AudioReturnOutputs!);
        row.RestoreDevice(pref.DeviceId, pref.DeviceName);
        row.SetDevices([Interface, Codec]);
        Assert.Same(row.Devices[1], row.SelectedDevice);
        Assert.False(row.IsOn);
        Assert.Null(System.Text.Json.JsonSerializer.Deserialize<ProductionOutputPreferences>("{\"Version\":20}")!.AudioReturnOutputs);
    }
}
