using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

// Lossless cold cut Task 7: the shell reads the scene actually on Program
// (onAirSceneId) and the Take's status ("warming" while the core holds the
// outgoing shot for a cold clip) from the snapshot every real core sends.
public sealed class ColdTakeObservationTests
{
    private const string WarmingState = """
        {"health":{"frameCount":12},"profile":null,"sceneId":"clip-scene","onAirSceneId":"host-scene",
         "takeTransition":{"operationId":"take-7","revision":3,"mode":"cut","durationMs":0,"progress":0,"status":"warming","coldSourceIds":["background:bg","media:intro"]}}
        """;

    [Fact]
    public void TheWirePathCarriesTheSceneOnAirAndAWarmingTake()
    {
        using var response = JsonDocument.Parse("{\"ok\":true,\"snapshot\":" + WarmingState + "}");
        var snapshot = NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(
            3000, 12, CoreProtocolParser.TryParseWireState(response)!);

        Assert.Equal("clip-scene", snapshot.SceneId);
        Assert.Equal("host-scene", snapshot.OnAirSceneId);
        Assert.Equal("warming", snapshot.TakeTransition!.Status);
        Assert.Equal("take-7", snapshot.TakeTransition.OperationId);
        Assert.Equal(["background:bg", "media:intro"], snapshot.TakeTransition.ColdSourceIds);
    }

    [Fact]
    public void TheTypedPathCarriesTheSceneOnAirAndAWarmingTake()
    {
        // A typed (stub) snapshot has no health/profile pair, so it takes DeserializeSnapshot.
        using var response = JsonDocument.Parse("""
            {"ok":true,"snapshot":{"sceneId":"clip-scene","onAirSceneId":"host-scene",
             "takeTransition":{"operationId":"take-7","mode":"fade","durationMs":500,"progress":0,"status":"warming"}}}
            """);
        var snapshot = CoreProtocolParser.TryParseSyncSnapshot(response)!;

        Assert.Equal("host-scene", snapshot.OnAirSceneId);
        Assert.Equal("warming", snapshot.TakeTransition!.Status);
        Assert.Empty(snapshot.TakeTransition.ColdSourceIds); // a core before Task 7 sends no list
    }

    [Fact]
    public void AnOlderCoreReportsNeitherFact()
    {
        using var response = JsonDocument.Parse("""{"ok":true,"snapshot":{"health":{"frameCount":1},"profile":null,"sceneId":"a"}}""");
        var snapshot = NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(
            3000, 12, CoreProtocolParser.TryParseWireState(response)!);

        Assert.Null(snapshot.OnAirSceneId);
        Assert.Null(snapshot.TakeTransition);
    }

    [Fact]
    public void TheTypedObservationViewKeepsBothFields()
    {
        var model = CoreObservationModel.Parse(WarmingState);
        using var typed = JsonDocument.Parse(model.TypedJson());

        Assert.Equal("host-scene", typed.RootElement.GetProperty("onAirSceneId").GetString());
        Assert.Equal("warming", typed.RootElement.GetProperty("takeTransition").GetProperty("status").GetString());
        Assert.Equal(2, typed.RootElement.GetProperty("takeTransition").GetProperty("coldSourceIds").GetArrayLength());
    }
}
