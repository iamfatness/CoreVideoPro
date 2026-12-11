using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>tiles.hands.*: argument checks, scene checks and result shapes, over a fake host (StudioViewModel cannot be built in a test).</summary>
public sealed class StudioControlSurfaceHandsTests
{
    private sealed class FakeHost : IMukanaHandsControlHost
    {
        public HashSet<string> Scenes { get; } = ["wall", "plain"];
        public HashSet<string> HandsScenes { get; } = ["wall"];
        public List<string> Calls { get; } = [];
        public bool Result { get; set; } = true;
        public string HandsMessage { get; set; } = "done.";
        public bool SceneExists(string sceneId) => Scenes.Contains(sceneId);
        public bool IsHandsScene(string sceneId) => HandsScenes.Contains(sceneId);
        public bool PinHandsPerson(string s, string l, string n) { Calls.Add($"pin {s}|{l}|{n}"); return Result; }
        public bool UnpinHandsPerson(string s, string n) { Calls.Add($"unpin {s}|{n}"); return Result; }
        public bool AddHandsPerson(string n) { Calls.Add($"add {n}"); return Result; }
        public bool RemoveHandsPerson(string k) { Calls.Add($"remove {k}"); return Result; }
        public bool MoveHandsPin(string s, string n, int i) { Calls.Add($"move {s}|{n}|{i}"); return Result; }
        public IReadOnlyList<MukanaWallPerson> HandsWallPeople(string sceneId) =>
            [new("name:ann", "Ann", "Host", MukanaWallReason.Pinned, "zoom:1", true), new("pin:2", "Bob", null, MukanaWallReason.NoVideo, null, false)];
        public List<(string SourceId, string Name, string Key)> Held { get; } = [];
        public IReadOnlyList<(string SourceId, string Name, string Key)> HandsWallHeld(string sceneId) => Held;
    }

    private static ControlInvokeResult Run(FakeHost h, string id, params object?[] args) => MukanaHandsControl.Invoke(h, id, args);

    [Fact]
    public void PinSucceedsAndCarriesTheMessage()
    {
        var h = new FakeHost();
        var r = Run(h, "tiles.hands.pin", "wall", "Host", "Ann");
        Assert.True(r.Ok);
        Assert.Equal("done.", JsonDocument.Parse(r.Data!).RootElement.GetProperty("message").GetString());
        Assert.Equal(["pin wall|Host|Ann"], h.Calls);
    }

    [Fact]
    public void PinAllowsABlankLabelButNeedsSceneAndName()
    {
        var h = new FakeHost();
        Assert.True(Run(h, "tiles.hands.pin", "wall", "", "Ann").Ok);
        Assert.False(Run(h, "tiles.hands.pin", "", "Host", "Ann").Ok);
        Assert.False(Run(h, "tiles.hands.pin", "wall", "Host", " ").Ok);
        Assert.Single(h.Calls);
    }

    [Theory]
    [InlineData("tiles.hands.pin")]
    [InlineData("tiles.hands.unpin")]
    [InlineData("tiles.hands.state")]
    [InlineData("tiles.hands.move")]
    public void SceneCommandsRefuseUnknownAndNonHandsScenes(string id)
    {
        var h = new FakeHost();
        object?[] Args(string scene) => id switch
        {
            "tiles.hands.pin" => [scene, "Host", "Ann"],
            "tiles.hands.unpin" => [scene, "Ann"],
            "tiles.hands.move" => [scene, "Ann", 0.0],
            _ => [scene],
        };
        var unknown = Run(h, id, Args("ghost"));
        Assert.False(unknown.Ok);
        Assert.Contains("Unknown scene", unknown.Error);
        var plain = Run(h, id, Args("plain"));
        Assert.False(plain.Ok);
        Assert.Contains("not a raised-hands wall", plain.Error);
        Assert.Empty(h.Calls);
    }

    [Fact]
    public void UnpinSucceedsRefusesMissingNameAndSurfacesEditorFailure()
    {
        var h = new FakeHost();
        Assert.True(Run(h, "tiles.hands.unpin", "wall", "Ann").Ok);
        Assert.False(Run(h, "tiles.hands.unpin", "wall", "").Ok);
        h.Result = false; h.HandsMessage = "Ann is not pinned.";
        var r = Run(h, "tiles.hands.unpin", "wall", "Ann");
        Assert.False(r.Ok);
        Assert.Equal("Ann is not pinned.", r.Error);
    }

    [Fact]
    public void AddAndRemoveNeedAnArgument()
    {
        var h = new FakeHost();
        Assert.True(Run(h, "tiles.hands.add", "Al").Ok);
        Assert.False(Run(h, "tiles.hands.add", "").Ok);
        Assert.False(Run(h, "tiles.hands.add").Ok);
        Assert.True(Run(h, "tiles.hands.remove", "name:al").Ok);
        Assert.False(Run(h, "tiles.hands.remove", " ").Ok);
        Assert.Equal(["add Al", "remove name:al"], h.Calls);
        h.Result = false; h.HandsMessage = "Al is already added.";
        Assert.Equal("Al is already added.", Run(h, "tiles.hands.add", "Al").Error);
    }

    [Fact]
    public void MoveParsesTheIndexAndNeedsIt()
    {
        var h = new FakeHost();
        Assert.True(Run(h, "tiles.hands.move", "wall", "Ann", 2.0).Ok);
        Assert.Equal(["move wall|Ann|2"], h.Calls);
        Assert.False(Run(h, "tiles.hands.move", "wall", "Ann").Ok);
        Assert.False(Run(h, "tiles.hands.move", "wall", "Ann", 1.5).Ok);
        Assert.False(Run(h, "tiles.hands.move", "wall", "", 0.0).Ok);
        Assert.Single(h.Calls);
    }

    [Fact]
    public void StateListsEveryPersonWithItsFields()
    {
        var h = new FakeHost();
        var r = Run(h, "tiles.hands.state", "wall");
        Assert.True(r.Ok);
        var list = JsonDocument.Parse(r.Data!).RootElement;
        Assert.Equal(2, list.GetArrayLength());
        var first = list[0];
        Assert.Equal("name:ann", first.GetProperty("key").GetString());
        Assert.Equal("Ann", first.GetProperty("name").GetString());
        Assert.Equal("Host", first.GetProperty("label").GetString());
        Assert.Equal("Pinned (Host)", first.GetProperty("reason").GetString());   // same words as the panel (D2)
        Assert.Equal("zoom:1", first.GetProperty("sourceId").GetString());
        Assert.True(first.GetProperty("seated").GetBoolean());
        Assert.Equal(JsonValueKind.Null, list[1].GetProperty("label").ValueKind);
        Assert.Equal("No video", list[1].GetProperty("reason").GetString());
        Assert.False(list[1].GetProperty("seated").GetBoolean());
    }

    [Fact]
    public void TheSixCommandsAreRegisteredAndSupported()
    {
        foreach (var id in MukanaHandsControl.ActionIds)
        {
            Assert.True(ControlActionRegistry.TryGet(id, out _), id);
            Assert.Contains(id, StudioControlSurface.SupportedActionIds);
        }
        Assert.Equal(6, MukanaHandsControl.ActionIds.Count);
    }

    [Fact]
    public void StateListsProgramHeldPeopleAsHeldUntilTheCut()
    {
        var h = new FakeHost();
        h.Held.Add(("zoom:9", "Old Answerer", "pin:9"));
        var list = JsonDocument.Parse(Run(h, "tiles.hands.state", "wall").Data!).RootElement;
        Assert.Equal(3, list.GetArrayLength());
        var held = list[2];
        Assert.Equal("pin:9", held.GetProperty("key").GetString());
        Assert.Equal("Old Answerer", held.GetProperty("name").GetString());
        Assert.Equal("Held until the cut", held.GetProperty("reason").GetString());
        Assert.Equal("zoom:9", held.GetProperty("sourceId").GetString());
        Assert.True(held.GetProperty("seated").GetBoolean());
    }
}
