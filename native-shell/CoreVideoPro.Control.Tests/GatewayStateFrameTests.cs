using System.Text.Json;
using CoreVideoPro.Control.Gateway;
using Xunit;

namespace CoreVideoPro.Control.Tests;

public sealed class GatewayStateFrameTests
{
    private static JsonElement Parse(byte[] payload) => JsonDocument.Parse(payload).RootElement.Clone();

    [Fact]
    public void AFrameThatFits_IsTheRemoteProjection_WithNoTrimmedList()
    {
        var state = (ControlState.Empty with { ActiveSceneId = "a", PreviewSceneId = "b" })
            .WithNativeObservation(() => JsonSerializer.SerializeToElement(new { graphics = new { templates = new[] { 1, 2, 3 } } }));
        var result = GatewayStateFrame.Serialize(new ControlStateFrame(7, state), 900 * 1024);

        var frame = Parse(result.Payload!);
        Assert.Equal("state", frame.GetProperty("type").GetString());
        Assert.Equal(7, frame.GetProperty("seq").GetInt64());
        Assert.Equal("a", frame.GetProperty("state").GetProperty("activeSceneId").GetString());
        Assert.Equal(JsonValueKind.Null, frame.GetProperty("state").GetProperty("nativeObservation").ValueKind);
        Assert.False(frame.TryGetProperty("trimmed", out _));
        Assert.Empty(result.Trimmed);
        // The local /state keeps the observation: only the gateway frame leaves it out.
        Assert.NotNull(state.NativeObservation);
    }

    [Fact]
    public void ScenesKeepTheirOrderAndEachScenesKey()
    {
        // #1610: the rail order and the scene-bound Remote TD key reach the page; "" (no key) is sent, not dropped.
        var state = ControlState.Empty with
        {
            Scenes = [new ControlSceneSummary("panel", "Panel", "smart-grid", Key: "e"), new ControlSceneSummary("intro", "Intro", "host-focus", Key: "q"),
                new ControlSceneSummary("custom-11", "Eleventh", "two-up", Key: "")],
        };
        var scenes = Parse(GatewayStateFrame.Serialize(new ControlStateFrame(1, state), int.MaxValue).Payload!).GetProperty("state").GetProperty("scenes");
        Assert.Equal(["panel", "intro", "custom-11"], scenes.EnumerateArray().Select(s => s.GetProperty("id").GetString()));
        Assert.Equal(["e", "q", ""], scenes.EnumerateArray().Select(s => s.GetProperty("key").GetString()));
    }

    [Fact]
    public void FieldsNoPageReads_AreTrimmedBeforePageFields_EvenWhenSmaller()
    {
        var qa = new ControlQaState(Enumerable.Range(0, 20).Select(i => new ControlQaItem($"q{i}", new string('q', 200), "who", true)).ToList(), null, null);
        var state = ControlState.Empty with
        {
            ActiveSceneId = "pgm",
            Qa = qa,                                     // a page field, ~5 KB
            CommandStatus = new string('c', 3000),       // read by no page, smaller than qa
        };
        var full = GatewayStateFrame.Serialize(new ControlStateFrame(1, state), int.MaxValue).StateBytes;
        var result = GatewayStateFrame.Serialize(new ControlStateFrame(1, state), full - 2000);

        var frame = Parse(result.Payload!);
        Assert.True(result.Payload!.Length <= full - 2000);
        Assert.Equal("commandStatus", Assert.Single(result.Trimmed).Name);
        Assert.Equal(20, frame.GetProperty("state").GetProperty("qa").GetProperty("items").GetArrayLength());
        Assert.Equal("pgm", frame.GetProperty("state").GetProperty("activeSceneId").GetString());
    }

    [Fact]
    public void APageFieldIsTrimmedWhenTheRestIsNotEnough_ButEssentialFieldsAlwaysStay()
    {
        var qa = new ControlQaState(Enumerable.Range(0, 200).Select(i => new ControlQaItem($"q{i}", new string('q', 280), "who", true)).ToList(), null, null);
        var state = ControlState.Empty with
        {
            ActiveSceneId = "pgm",
            PreviewSceneId = "pvw",
            Lease = null,
            Inputs = [new ControlInputState(1, true, "ZoomParticipant", "zoom:101", "Guest", true, ControlTally.Program)],
            Qa = qa,  // ~60 KB
        };
        var result = GatewayStateFrame.Serialize(new ControlStateFrame(3, state), 16 * 1024);

        var frame = Parse(result.Payload!);
        var sent = frame.GetProperty("state");
        Assert.True(result.Payload!.Length <= 16 * 1024);
        Assert.Contains(result.Trimmed, field => field.Name == "qa" && field.Bytes > 50_000);
        Assert.False(sent.TryGetProperty("qa", out _));
        Assert.Contains("qa", frame.GetProperty("trimmed").EnumerateArray().Select(name => name.GetString()));
        foreach (var essential in GatewayStateFrame.Essential.Where(name => name != "lease"))
            Assert.True(sent.TryGetProperty(essential, out _), essential);
        Assert.Equal(JsonValueKind.Null, sent.GetProperty("lease").ValueKind);
        Assert.Equal("zoom:101", sent.GetProperty("inputs")[0].GetProperty("sourceId").GetString());
    }

    [Fact]
    public void EssentialFieldsOverTheLimit_SkipTheFrame()
    {
        var state = ControlState.Empty with { ActiveSceneId = new string('x', 20_000) };
        var result = GatewayStateFrame.Serialize(new ControlStateFrame(4, state), 8 * 1024);

        Assert.Null(result.Payload);
        Assert.True(result.StateBytes > 20_000);
        Assert.DoesNotContain(result.Trimmed, field => GatewayStateFrame.Essential.Contains(field.Name));
    }

    [Fact]
    public void EssentialFields_AreAllPageFields_AndRealStateProperties()
    {
        var names = JsonSerializer.SerializeToElement(ControlState.Empty, ControlJson.Options).EnumerateObject().Select(p => p.Name).ToHashSet();
        foreach (var name in GatewayStateFrame.PageFields) Assert.True(names.Contains(name), $"page field {name} is not a ControlState property");
        Assert.Subset(new HashSet<string>(GatewayStateFrame.PageFields), new HashSet<string>(GatewayStateFrame.Essential));
    }
}
