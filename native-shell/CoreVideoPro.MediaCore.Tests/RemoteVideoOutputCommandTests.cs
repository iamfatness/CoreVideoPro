using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary><c>set-remote-video-output</c> (CVP Remote video, docs/reference/remote-video-whip.md):
/// the typed request, the core's answer, and <c>compositor.remoteVideoOutput</c> in snapshots.</summary>
public sealed class RemoteVideoOutputCommandTests
{
    private static readonly string[] AllTracks = ["multiview", "pgm-audio", "monitor-audio"];

    [Fact]
    public void Enable_IsARootLevelRequest_WithEveryField()
    {
        var request = MediaCoreCommandBuilder.BuildRemoteVideoOutputRequest("r-1", true,
            "https://remote.corevideo.io/show/demo/whip", "tok", 60, 6000, AllTracks);
        var json = JsonDocument.Parse(JsonSerializer.Serialize(request)).RootElement;
        Assert.Equal("set-remote-video-output", json.GetProperty("type").GetString());
        Assert.Equal("r-1", json.GetProperty("id").GetString());
        Assert.True(json.GetProperty("enabled").GetBoolean());
        Assert.Equal("https://remote.corevideo.io/show/demo/whip", json.GetProperty("whipUrl").GetString());
        Assert.Equal("tok", json.GetProperty("bearerToken").GetString());
        Assert.Equal(60, json.GetProperty("fps").GetInt32());
        Assert.Equal(6000, json.GetProperty("videoKbps").GetInt32());
        Assert.Equal(AllTracks, json.GetProperty("tracks").EnumerateArray().Select(t => t.GetString()));
        Assert.False(json.TryGetProperty("payload", out _));
    }

    [Fact]
    public void Disable_CarriesNoUrlOrToken_AndNoTokenWhenNoneGiven()
    {
        var off = MediaCoreCommandBuilder.BuildRemoteVideoOutputRequest("r-2", false, "https://x/whip", "tok", 60, 6000, AllTracks);
        Assert.Equal(new[] { "id", "type", "enabled" }, off.Keys);
        Assert.False((bool)off["enabled"]!);

        var noToken = MediaCoreCommandBuilder.BuildRemoteVideoOutputRequest("r-3", true, "https://x/whip", null, 30, 300, ["multiview"]);
        Assert.False(noToken.ContainsKey("bearerToken"));
    }

    [Fact]
    public void Ack_ParsesAcceptedStatus_AndRefusalReason()
    {
        using var ok = JsonDocument.Parse("""
            {"id":"r-1","ok":true,"type":"remote-video-output","accepted":true,
             "remoteVideoOutput":{"enabled":true,"available":true,"state":"starting","reason":"","error":"","bearerToken":"set","fps":60,"videoKbps":6000}}
            """);
        var accepted = MediaCoreSupervisor.ParseRemoteVideoOutputAck(ok.RootElement);
        Assert.True(accepted.Accepted);
        Assert.Null(accepted.RequestRevision);  // an older core names no revision

        using var revised = JsonDocument.Parse("""
            {"id":"r-3","ok":true,"type":"remote-video-output","accepted":true,"requestRevision":7,
             "remoteVideoOutput":{"revision":6,"retryable":true,"enabled":true,"state":"failed","reason":"no-multiview-picture"}}
            """);
        var withRevision = MediaCoreSupervisor.ParseRemoteVideoOutputAck(revised.RootElement);
        Assert.Equal(7, withRevision.RequestRevision);
        Assert.Equal(6, withRevision.Status!.Revision);
        Assert.True(withRevision.Status.Retryable);
        Assert.Equal("starting", accepted.Status!.State);
        Assert.Equal(60, accepted.Status.Fps);

        using var refused = JsonDocument.Parse("""{"id":"r-2","ok":false,"error":{"code":"invalid-bitrate","message":"videoKbps must be 300-20000."}}""");
        var no = MediaCoreSupervisor.ParseRemoteVideoOutputAck(refused.RootElement);
        Assert.False(no.Accepted);
        Assert.Equal("invalid-bitrate", no.Reason);
        Assert.Equal("videoKbps must be 300-20000.", no.Message);
    }

    [Fact]
    public void Snapshot_CarriesCompositorRemoteVideoOutput_AndOlderCoresHaveNone()
    {
        using var response = JsonDocument.Parse("""
            {"ok":true,"snapshot":{"health":null,"profile":null,
              "compositor":{"status":"live","programFrameCount":5,
                "remoteVideoOutput":{"enabled":true,"available":true,"state":"failed","reason":"no-free-encoder-session","error":"NVENC refused the session","bearerToken":"set","fps":60,"videoKbps":6000,"videoKbpsOut":0}}}}
            """);
        var wire = CoreProtocolParser.TryParseWireState(response);
        Assert.NotNull(wire);
        var snapshot = NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(0, 0, wire);
        var video = snapshot.Compositor.RemoteVideoOutput!;
        Assert.Equal("failed", video.State);
        Assert.Equal("no-free-encoder-session", video.Reason);
        Assert.Equal("NVENC refused the session", video.Error);

        using var older = JsonDocument.Parse("""{"ok":true,"snapshot":{"health":null,"profile":null,"compositor":{"status":"live"}}}""");
        Assert.Null(NativeMediaCoreStateMapper.MapNativeWireStateToSnapshot(0, 0, CoreProtocolParser.TryParseWireState(older)!).Compositor.RemoteVideoOutput);
    }
}
