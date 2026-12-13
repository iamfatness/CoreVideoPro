using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>mukana.names.set / mukana.names.state (#1425): argument checks and result shapes over a fake host.</summary>
public sealed class MukanaNamesControlTests
{
    private sealed class FakeHost : IMukanaNamesControlHost
    {
        public bool Enabled { get; private set; } = true;
        public List<bool> Sets { get; } = [];
        public void SetEnabled(bool on) { Sets.Add(on); Enabled = on; }
        public MukanaNamesStateView State() => new(Enabled, true, 12,
        [
            new("zoom:7", 3, "Bill Davis | 1685 | Austin", "Bill Davis", "Austin", "mukana", 1685, "pin-in-name"),
            new("capture:cam", null, "Cam 1", "Front Cam", "", "typed", null, null),
        ]);
    }

    [Fact]
    public void Set_requires_bool()
    {
        var h = new FakeHost();
        var r = MukanaNamesControl.Invoke(h, "mukana.names.set", ["yes"]);
        Assert.False(r.Ok);
        Assert.Equal("enabled must be true or false.", r.Error);
        Assert.Empty(h.Sets);
    }

    [Theory]
    [InlineData(true, "Mukana names on")]
    [InlineData(false, "Mukana names off")]
    public void Set_calls_host_and_replies_message(bool on, string message)
    {
        var h = new FakeHost();
        var r = MukanaNamesControl.Invoke(h, "mukana.names.set", [on]);
        Assert.True(r.Ok);
        Assert.Equal(message, JsonDocument.Parse(r.Data!).RootElement.GetProperty("message").GetString());
        Assert.Equal([on], h.Sets);
    }

    [Fact]
    public void State_lists_inputs_with_origin_and_pin()
    {
        var r = MukanaNamesControl.Invoke(new FakeHost(), "mukana.names.state", []);
        Assert.True(r.Ok);
        var root = JsonDocument.Parse(r.Data!).RootElement;
        Assert.True(root.GetProperty("enabled").GetBoolean());
        Assert.True(root.GetProperty("connected").GetBoolean());
        Assert.Equal(12, root.GetProperty("registryCount").GetInt32());
        var inputs = root.GetProperty("inputs");
        Assert.Equal(2, inputs.GetArrayLength());
        var a = inputs[0];
        Assert.Equal("zoom:7", a.GetProperty("sourceId").GetString());
        Assert.Equal(3, a.GetProperty("slot").GetInt32());
        Assert.Equal("Bill Davis | 1685 | Austin", a.GetProperty("zoomName").GetString());
        Assert.Equal("Bill Davis", a.GetProperty("name").GetString());
        Assert.Equal("Austin", a.GetProperty("title").GetString());
        Assert.Equal("mukana", a.GetProperty("origin").GetString());
        Assert.Equal(1685, a.GetProperty("pin").GetInt32());
        Assert.Equal("pin-in-name", a.GetProperty("how").GetString());
        var b = inputs[1];
        Assert.Equal("typed", b.GetProperty("origin").GetString());
        Assert.Equal(JsonValueKind.Null, b.GetProperty("pin").ValueKind);
        Assert.Equal(JsonValueKind.Null, b.GetProperty("how").ValueKind);
        Assert.Equal(JsonValueKind.Null, b.GetProperty("slot").ValueKind);
    }

    [Fact]
    public void StudioControlSurface_routes_mukana_names_ids()
    {
        Assert.Equal(2, MukanaNamesControl.ActionIds.Count);
        foreach (var id in MukanaNamesControl.ActionIds)
        {
            Assert.Contains(id, ControlActionRegistry.Actions.Select(a => a.Id));
            Assert.Contains(id, StudioControlSurface.SupportedActionIds);
            Assert.DoesNotContain(id, ContextMenuSafety.ProgramChangingIds);
        }
    }
}
