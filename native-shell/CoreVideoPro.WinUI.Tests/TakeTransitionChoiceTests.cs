using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>The Take transition picker and its control action (#1421): Smart move and its own time.</summary>
public sealed class TakeTransitionChoiceTests
{
    private sealed class Host : ITakeTransitionHost
    {
        public string TakeTransitionMode { get; set; } = "fade";
        public int SmartMoveDurationMs { get; set; } = TakeTransitionChoice.DefaultSmartMoveMs;
        public int TransitionDurationMs { get; set; } = TakeTransitionChoice.FixedDurationMs;
        public string TakeTransitionLabel => TakeTransitionChoice.Label(TakeTransitionMode);
        public string CommandStatus { get; set; } = "";
    }

    [Theory]
    [InlineData("smart-move")]
    [InlineData("SMART-MOVE ")]
    public void SmartMoveIsKeptAndLabelled(string input)
    {
        var host = new Host();
        TakeTransitionChoice.SetMode(host, input);
        Assert.Equal("smart-move", host.TakeTransitionMode);
        Assert.Equal("Smart move", host.TakeTransitionLabel);
        Assert.Equal("Take transition set to Smart move", host.CommandStatus);
    }

    [Fact]
    public void TheTakeSendsTheChosenTime()
    {
        var host = new Host();
        TakeTransitionChoice.SetMode(host, "smart-move");
        Assert.True(TakeTransitionChoice.SetTime(host, 750));
        var wire = new MediaCoreTakeTransitionWire("t", 1, TakeTransitionChoice.Normalize(host.TakeTransitionMode),
            DurationMs: TakeTransitionChoice.WireDurationMs(host.TakeTransitionMode, host.SmartMoveDurationMs));
        var command = MediaCoreCommandBuilder.BuildTakeTransitionCommand(wire);
        Assert.Equal("smart-move", command.ExtensionData!["mode"].GetString());
        Assert.Equal(750, command.ExtensionData!["durationMs"].GetInt32());
        Assert.Equal(500, new Host().SmartMoveDurationMs);
        Assert.Equal(300, TakeTransitionChoice.WireDurationMs("wipe", 1000));
        Assert.Equal("Instant", TakeTransitionChoice.TransitionDuration("cut", 1000));
        Assert.Equal("· 1000 ms", TakeTransitionChoice.TransitionDuration("smart-move", 1000));
    }

    [Fact]
    public void AnUnknownTimeIsRefusedAndTheTimeIsUnchanged()
    {
        var host = new Host();
        Assert.False(TakeTransitionChoice.SetTime(host, 123));
        Assert.False(TakeTransitionChoice.SetTime(host, null));
        Assert.Equal(500, host.SmartMoveDurationMs);
        Assert.Equal("Transition time must be 300, 500, 750 or 1000 ms.", host.CommandStatus);
    }

    [Fact]
    public void TheControlActionSetsModeAndTime()
    {
        var host = new Host();
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["smart-move", 750]).Ok);
        Assert.Equal("smart-move", host.TakeTransitionMode);
        Assert.Equal(750, host.SmartMoveDurationMs);
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["fade"]).Ok);
        Assert.Equal("fade", host.TakeTransitionMode);
        Assert.Equal(750, host.SmartMoveDurationMs);
    }

    [Fact]
    public void AnUnknownSmartMoveTimeOrAnOutOfRangeTimeIsRefused()
    {
        var host = new Host();
        Assert.False(TakeTransitionChoice.ApplyControl(host, ["smart-move", 42]).Ok);
        Assert.Equal(500, host.SmartMoveDurationMs);
        Assert.Equal("fade", host.TakeTransitionMode);
        var tooLong = TakeTransitionChoice.ApplyControl(host, ["wipe", 5001]);
        Assert.Equal("Transition time must be 0-5000 ms.", tooLong.Error);
        Assert.False(TakeTransitionChoice.ApplyControl(host, ["dip", -1]).Ok);
        Assert.Equal("fade", host.TakeTransitionMode);
        Assert.Equal(300, host.TransitionDurationMs);
        Assert.Equal("Transition must be cut, fade, dip, wipe or smart-move.", TakeTransitionChoice.ApplyControl(host, ["swirl"]).Error);
    }

    [Fact]
    public void FadeDipAndWipeTakeAnyTimeFrom0To5000AndTheTakeSendsIt()
    {
        var host = new Host();
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["wipe", 500]).Ok);
        Assert.Equal("wipe", host.TakeTransitionMode);
        Assert.Equal(500, host.TransitionDurationMs);
        Assert.Equal(500, TakeTransitionChoice.WireDurationMs(host.TakeTransitionMode, host.SmartMoveDurationMs, host.TransitionDurationMs));
        Assert.Equal("· 500 ms", TakeTransitionChoice.TransitionDuration("wipe", 1000, 500));
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["fade", 0]).Ok);
        Assert.Equal(0, host.TransitionDurationMs);
        Assert.Equal(500, host.SmartMoveDurationMs);
    }

    [Fact]
    public void TheRemoteObjectFormSetsTypeAndTime()
    {
        var host = new Host();
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["{\"type\":\"dip\",\"durationMs\":1500}"]).Ok);
        Assert.Equal("dip", host.TakeTransitionMode);
        Assert.Equal(1500, host.TransitionDurationMs);
        Assert.Equal(new CoreVideoPro.Control.ControlTransitionState("dip", 1500), TakeTransitionChoice.State(host));
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["{\"type\":\"cut\",\"durationMs\":250}"]).Ok);
        Assert.Equal(1500, host.TransitionDurationMs); // Cut is instant: its time is ignored
        Assert.Equal(new CoreVideoPro.Control.ControlTransitionState("cut", 0), TakeTransitionChoice.State(host));
        Assert.False(TakeTransitionChoice.ApplyControl(host, ["{\"durationMs\":250}"]).Ok);
        Assert.False(TakeTransitionChoice.ApplyControl(host, ["{\"type\":\"fade\",\"durationMs\":2.5}"]).Ok);
        Assert.Equal("cut", host.TakeTransitionMode);
    }

    [Fact]
    public void TheTimeIsAcceptedAsALongOrAJsonNumber()
    {
        var host = new Host();
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["smart-move", 1000L]).Ok);
        Assert.Equal(1000, host.SmartMoveDurationMs);
        var json = System.Text.Json.JsonDocument.Parse("300").RootElement;
        Assert.True(TakeTransitionChoice.ApplyControl(host, ["smart-move", json]).Ok);
        Assert.Equal(300, host.SmartMoveDurationMs);
    }

    [Fact]
    public void ANonNumericTimeIsRefusedWithTheTimesText()
    {
        var host = new Host();
        var result = TakeTransitionChoice.ApplyControl(host, ["smart-move", "750"]);
        Assert.False(result.Ok);
        Assert.StartsWith("Transition time must be 300", result.Error);
        Assert.Equal(500, host.SmartMoveDurationMs);
        Assert.Equal("fade", host.TakeTransitionMode);
    }
}
