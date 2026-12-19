using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class MediaCoreCommandBuilderTests
{
    [Fact]
    public void BarsToneLevelIsSentOnlyWhileTheSourceIsInUse()
    {
        var unused = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext { ActiveSceneId = "intro" });
        Assert.DoesNotContain(unused, command => command.Type == "set-bars-tone");

        var used = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "intro",
            BarsToneLevelDbfs = -18
        });
        var command = Assert.Single(used, command => command.Type == "set-bars-tone");
        using var json = JsonDocument.Parse(JsonSerializer.Serialize(command));
        Assert.Equal(-18, json.RootElement.GetProperty("levelDbfs").GetDouble());
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void FramerIntentIsSentOnlyToWebcam(bool enabled)
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "camera-test",
            VirtualCameraEnabled = true,
            VirtualCameraFramerEnabled = enabled
        });
        var camera = commands.Single(command => command.Type == "sync-virtual-camera");
        Assert.Equal(enabled, camera.ExtensionData!["framerEnabled"].GetBoolean());
        Assert.All(commands.Where(command => command.Type != "sync-virtual-camera"),
            command => Assert.False(command.ExtensionData?.ContainsKey("framerEnabled") ?? false));
    }
    [Fact]
    public void OperatorDirectorPolicyIsSerializedInTheProductionBatch()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "intro",
            DirectorPolicy = new() { PreferScreenShare = false, PanelGuestThreshold = 7 }
        });
        var command = Assert.Single(commands, command => command.Type == "set-director-policy");
        using var json = System.Text.Json.JsonDocument.Parse(System.Text.Json.JsonSerializer.Serialize(command));
        Assert.False(json.RootElement.GetProperty("preferScreenShare").GetBoolean());
        Assert.Equal(7, json.RootElement.GetProperty("panelGuestThreshold").GetInt32());
    }

    [Fact]
    public void RecordingWriteDepthIsSentOnConfigureAndStart()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "recording-queue-test",
            Recording = true,
            RecordingTargets = MediaCoreProductionSyncContext.DefaultRecordingTargets with { WriteQueueDepth = 14 }
        });
        foreach (var type in new[] { "set-recording-targets", "start-recording-session" })
            Assert.Equal(14, commands.Single(command => command.Type == type).ExtensionData!["writeQueueDepth"].GetInt32());
    }
    private static readonly IReadOnlyList<MediaCoreParticipantWire> Participants =
    [
        new(
            Id: "p1",
            Name: "Sophia Martinez",
            Role: "Host",
            BreakoutRoomId: "main",
            BreakoutRoomName: "Main room",
            IsActiveSpeaker: false,
            IsMuted: false,
            IsScreenSharing: false,
            Health: "live"),
        new(
            Id: "p2",
            Name: "David Chen",
            Role: "Presenter",
            BreakoutRoomId: "main",
            BreakoutRoomName: "Main room",
            IsActiveSpeaker: true,
            IsMuted: false,
            IsScreenSharing: true,
            Health: "live")
    ];

    [Fact]
    public void TakeTransitionIsAnEdgeTriggeredFirstCommand()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            TakeTransition = new MediaCoreTakeTransitionWire(
                "take-42", 42, "wipe", 450, "right-to-left", "#112233")
        });

        var transition = commands[0];
        Assert.Equal("begin-take-transition", transition.Type);
        Assert.Equal("take-42", GetString(transition, "operationId"));
        Assert.Equal("wipe", GetString(transition, "mode"));
        Assert.Equal("right-to-left", GetString(transition, "direction"));
        Assert.Equal(42, transition.ExtensionData!["revision"].GetInt64());
        Assert.Equal(450, transition.ExtensionData!["durationMs"].GetInt32());
        Assert.Equal("load-scene-graph", commands[4].Type);
    }

    [Fact]
    public void SmartMoveRidesTheTakeCommand()
    {
        var command = MediaCoreCommandBuilder.BuildTakeTransitionCommand(new("take-7", 7, "smart-move", 750));
        Assert.Equal("begin-take-transition", command.Type);
        Assert.Equal("smart-move", GetString(command, "mode"));
        Assert.Equal(750, command.ExtensionData!["durationMs"].GetInt32());
    }

    [Fact]
    public void GuardedTakeWireCarriesExactSceneAndCueIdentities()
    {
        var guard = new GraphicsLayoutTakeGuard("core-a", "interview", 23, false, true, [new("first", 7), new("second", 9)]);
        var command = MediaCoreCommandBuilder.BuildTakeTransitionCommand(new("layout-attempt", 5, "cut", GraphicsLayout: guard));
        var sent = command.ExtensionData!["graphicsLayout"];
        Assert.Equal("layout-attempt", GetString(command, "operationId"));
        Assert.Equal("core-a", sent.GetProperty("coreEpoch").GetString());
        Assert.Equal("interview", sent.GetProperty("sceneId").GetString());
        Assert.Equal(23, sent.GetProperty("previewRevision").GetInt64());
        Assert.True(sent.GetProperty("playOutOthers").GetBoolean());
        Assert.False(sent.GetProperty("keepProgramScene").GetBoolean());
        Assert.Equal("second", sent.GetProperty("cues")[1].GetProperty("instanceId").GetString());
        Assert.Equal(9, sent.GetProperty("cues")[1].GetProperty("cueRevision").GetInt64());
    }

    [Fact]
    public void OrdinarySyncDoesNotRestartTakeTransition()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview"
        });

        Assert.DoesNotContain(commands, command => command.Type == "begin-take-transition");
    }

    [Fact]
    public void SerializesActiveSceneRoutesForSceneGraph()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes =
            [
                new("interview-1", "active-speaker", "mix", null),
                new("interview-2", "fixed", "isolated", "p1")
            ],
            Participants = Participants
        });

        var sceneGraph = commands.Single(command => command.Type == "load-scene-graph");
        var sceneId = GetString(sceneGraph, "sceneId");
        var routes = GetRoutes(sceneGraph);

        Assert.Equal("interview", sceneId);
        Assert.Collection(
            routes,
            route =>
            {
                Assert.Equal("interview-1", route.RouteId);
                Assert.Equal("active-speaker", route.Mode);
                Assert.Null(route.ParticipantId);
            },
            route =>
            {
                Assert.Equal("interview-2", route.RouteId);
                Assert.Equal("fixed", route.Mode);
                Assert.Equal("p1", route.ParticipantId);
            });
    }

    [Fact]
    public void SerializesCanvasRectsForSceneGraphRoutes()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "custom-canvas",
            SceneRoutes =
            [
                new("canvas-1", "fixed", "mix", "p1", 0.05, 0.1, 0.4, 0.45, 0),
                new("canvas-2", "active-speaker", "mix", null, 0.55, 0.2, 0.35, 0.6, 1)
            ],
            Participants = Participants
        });

        var sceneGraph = commands.Single(command => command.Type == "load-scene-graph");
        Assert.NotNull(sceneGraph.ExtensionData);
        var routes = sceneGraph.ExtensionData!["routes"].EnumerateArray().ToList();

        Assert.Equal(0.05, routes[0].GetProperty("rect").GetProperty("x").GetDouble());
        Assert.Equal(0.1, routes[0].GetProperty("rect").GetProperty("y").GetDouble());
        Assert.Equal(0.4, routes[0].GetProperty("rect").GetProperty("width").GetDouble());
        Assert.Equal(0.45, routes[0].GetProperty("rect").GetProperty("height").GetDouble());
        Assert.Equal(1, routes[1].GetProperty("zIndex").GetInt32());
    }

    [Fact]
    public void SerializesPerSourcePtzForSceneGraphRoutes()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "custom-canvas",
            SceneRoutes =
            [
                new(
                    "canvas-1",
                    "fixed",
                    "mix",
                    "p1",
                    0,
                    0,
                    0.25,
                    0.5,
                    0,
                    FitMode: "fill",
                    SourceScale: 1.5,
                    SourceOffsetX: -0.25,
                    SourceOffsetY: 0.35)
            ],
            Participants = Participants
        });

        var route = commands.Single(command => command.Type == "load-scene-graph")
            .ExtensionData!["routes"]
            .EnumerateArray()
            .Single();

        Assert.Equal("fill", route.GetProperty("fitMode").GetString());
        // #764: sourceScale/sourceOffsetX/Y are what the core reads. The duplicate
        // ptz{zoom,pan,tilt} block had no reader and is no longer sent.
        Assert.Equal(1.5, route.GetProperty("sourceScale").GetDouble());
        Assert.Equal(-0.25, route.GetProperty("sourceOffsetX").GetDouble());
        Assert.Equal(0.35, route.GetProperty("sourceOffsetY").GetDouble());
        Assert.False(route.TryGetProperty("ptz", out _));
        Assert.False(route.TryGetProperty("audioRole", out _));
    }

    [Fact]
    public void FramingGlideIsSentOnlyWhenSetAndClampedToTheContractRange()
    {
        // Remote protocol v0 section 4: framingGlideMs (0..3000) rides the route; absent when not set, so a core that
        // does not read it sees exactly the old route.
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "custom-canvas",
            SceneRoutes =
            [
                new("glide", "fixed", "mix", "p1", SourceScale: 1.4, FramingGlideMs: 800),
                new("clamped", "fixed", "mix", "p1", FramingGlideMs: 9000),
                new("plain", "fixed", "mix", "p1", SourceScale: 1.4)
            ],
            Participants = Participants
        });
        var routes = commands.Single(command => command.Type == "load-scene-graph").ExtensionData!["routes"].EnumerateArray().ToList();
        Assert.Equal(800, routes[0].GetProperty("framingGlideMs").GetInt32());
        Assert.Equal(3000, routes[1].GetProperty("framingGlideMs").GetInt32());
        Assert.False(routes[2].TryGetProperty("framingGlideMs", out _));
    }

    [Fact]
    public void FitBlurReachesTheCoreUnchanged()
    {
        // #1383: "fit-blur" is a route mode of its own; the builder forwards it, the core parses it.
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "custom-canvas",
            SceneRoutes = [new("clip-1", "fixed", "mix", "media:clip", 0, 0, 1, 1, 0, FitMode: "fit-blur")],
            Participants = Participants
        });
        var route = commands.Single(command => command.Type == "load-scene-graph")
            .ExtensionData!["routes"].EnumerateArray().Single();
        Assert.Equal("fit-blur", route.GetProperty("fitMode").GetString());
    }

    [Fact]
    public void SerializesMediaAssetPayloadForSceneGraphRoutes()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "media-program",
            SceneRoutes =
            [
                new(
                    "media-1",
                    "fixed",
                    "mix",
                    "media:clip-intro",
                    MediaAssetId: "clip-intro",
                    MediaAssetName: "Intro Sting",
                    MediaAssetKind: "stinger",
                    MediaAssetPath: @"C:\media\intro.mp4")
            ],
            Participants = Participants
        });

        var route = commands.Single(command => command.Type == "load-scene-graph")
            .ExtensionData!["routes"]
            .EnumerateArray()
            .Single();

        Assert.Equal("media:clip-intro", route.GetProperty("participantId").GetString());
        Assert.Equal("clip-intro", route.GetProperty("mediaAssetId").GetString());
        Assert.Equal("Intro Sting", route.GetProperty("mediaAssetName").GetString());
        Assert.Equal("stinger", route.GetProperty("mediaAssetKind").GetString());
        Assert.Equal(@"C:\media\intro.mp4", route.GetProperty("mediaAssetPath").GetString());
        // #535 slice 3b: the core owns play state. A route carries the ASSET and its loop
        // flag; the playback key and the playing flag are retired from the wire entirely.
        Assert.False(route.TryGetProperty("mediaPlaybackKey", out _));
        Assert.False(route.TryGetProperty("mediaAssetPlaying", out _));
        Assert.False(route.GetProperty("mediaAssetLoop").GetBoolean());
    }

    [Fact]
    public void SerializesTheRouteLoopFlagNextToPlaying()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "loop-program",
            SceneRoutes =
            [
                new(
                    "bg-1",
                    "fixed",
                    "mix",
                    "media:bg-loop",
                    MediaAssetId: "bg-loop",
                    MediaAssetName: "Backdrop",
                    MediaAssetKind: "background",
                    MediaAssetPath: @"C:\media\bg.mp4",
                    MediaAssetLoop: true)
            ],
            Participants = Participants
        });

        var route = commands.Single(command => command.Type == "load-scene-graph")
            .ExtensionData!["routes"]
            .EnumerateArray()
            .Single();

        Assert.False(route.TryGetProperty("mediaAssetPlaying", out _));
        Assert.True(route.GetProperty("mediaAssetLoop").GetBoolean());
    }

    [Fact]
    public void SerializesPerRouteColorGradeForSceneGraphRoutes()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "graded-scene",
            SceneRoutes =
            [
                new(
                    "graded-1",
                    "fixed",
                    "mix",
                    "p1",
                    ColorGrade: new MediaCoreColorGradeWire("warm-film", 8, 12, -6, 15))
            ],
            Participants = Participants
        });

        var sceneGraph = commands.Single(command => command.Type == "load-scene-graph");
        var route = sceneGraph.ExtensionData!["routes"].EnumerateArray().Single();
        var grade = route.GetProperty("colorGrade");

        // The named look is real: native/src/compositor/ColorGradeParams.h maps it to shader constants.
        Assert.Equal("warm-film", grade.GetProperty("lut").GetString());
        Assert.Equal(8, grade.GetProperty("exposure").GetInt32());
        Assert.Equal(12, grade.GetProperty("contrast").GetInt32());
        Assert.Equal(-6, grade.GetProperty("saturation").GetInt32());
        Assert.Equal(15, grade.GetProperty("temperature").GetInt32());
    }

    [Fact]
    public void EmitsSetSourcePolicyPerEntryInIdOrder()
    {
        // Round 2 (final review, #535 slice 4a): a policy is Zoom-only this
        // slice, so a capture entry's DropoutPolicy is null (a NAME-ONLY
        // entry) and the "dropoutPolicy" key must be OMITTED entirely, never
        // sent as "hold" — the core refuses a policy for any non-"zoom:" id,
        // and sending one on every sync would permanently degrade
        // programFrame.health.
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "policy-scene",
            Participants = Participants,
            SourcePolicies = new Dictionary<string, MediaCoreSourcePolicyWire>(StringComparer.Ordinal)
            {
                ["zoom:16778240"] = new("zoom:16778240", "black", "Jamal"),
                ["capture:cam"] = new("capture:cam", null, "Camera")
            }
        });

        var policyCommands = commands.Where(command => command.Type == "set-source-policy").ToList();
        Assert.Equal(2, policyCommands.Count);

        var first = policyCommands[0];
        Assert.Equal("capture:cam", first.ExtensionData!["sourceId"].GetString());
        Assert.False(first.ExtensionData!.ContainsKey("dropoutPolicy"));
        Assert.Equal("Camera", first.ExtensionData!["displayName"].GetString());

        var second = policyCommands[1];
        Assert.Equal("zoom:16778240", second.ExtensionData!["sourceId"].GetString());
        Assert.Equal("black", second.ExtensionData!["dropoutPolicy"].GetString());
        Assert.Equal("Jamal", second.ExtensionData!["displayName"].GetString());
    }

    [Fact]
    public void BuildsSpeakerSlidesRoutesFromPreviewSlotEditors()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes =
            [
                new("speaker-slides-1", "fixed", "isolated", "p2"),
                new("speaker-slides-2", "screen-share", "audience", null)
            ],
            Participants = Participants
        });

        var routes = GetRoutes(commands.Single(command => command.Type == "load-scene-graph"));

        Assert.Collection(
            routes,
            route =>
            {
                Assert.Equal("fixed", route.Mode);
                Assert.Equal("p2", route.ParticipantId);
            },
            route =>
            {
                Assert.Equal("screen-share", route.Mode);
                Assert.Null(route.ParticipantId);
            });
    }

    [Fact]
    public void ArmsRecordingAndStreamingOutputsWhenEnabled()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes = [new("speaker-slides-1", "fixed", "isolated", "p2")],
            Participants = Participants,
            Recording = true,
            Streaming = true,
            CanvasOutputProfile = new MediaCoreOutputProfileWire("canvas-4k60", "3840x2160", 3840, 2160, 60, 28),
            StreamOutputProfile = new MediaCoreOutputProfileWire("stream-1080p30", "1920x1080", 1920, 1080, 30, 4.1, "h265"),
            RecordingOutputProfile = new MediaCoreOutputProfileWire("recording-4k60", "3840x2160", 3840, 2160, 60, 28, "av1"),
            RecordingTargets = MediaCoreProductionSyncContext.DefaultRecordingTargets with
            {
                Format = "mkv",
                Quality = "archive"
            },
            StreamDestinations = ["rtmp", "srt"],
            NdiOutput = true,
            NdiDestinations = ["ndi"],
            StreamDestinationSettings =
            [
                new(
                    "rtmp",
                    "RTMP",
                    Protocol: "rtmps",
                    Url: "rtmps://live.example.com/app",
                    StreamKey: "abc123",
                    FfmpegBinDirectory: "C:\\ffmpeg\\bin",
                    Fps: 30,
                    TargetBitrateMbps: 4.1,
                    AudioBitrateKbps: 128,
                    VideoCodec: "h265",
                    EncoderMode: "nvenc",
                    KeyframeIntervalSeconds: 2,
                    RateControl: "cbr",
                    H264Profile: "high",
                    BFrames: 2,
                    AllowEnhancedRtmp: true),
                new(
                    "srt",
                    "SRT",
                    Mode: "caller",
                    Host: "receiver.example.com",
                    Port: 9000,
                    LatencyMs: 120,
                    LatencyUs: 120000,
                    Passphrase: "secret-passphrase",
                    KeyLength: 32,
                    StreamId: "publish/live/main",
                    Fps: 30,
                    TargetBitrateMbps: 4.1,
                    VideoCodec: "h265",
                    EncoderMode: "nvenc"),
                new(
                    "ndi",
                    "NDI",
                    NdiName: "CoreVideo Pro Program",
                    NdiGroup: "public",
                    Fps: 30,
                    TargetBitrateMbps: 4.1,
                    VideoCodec: "h265",
                    EncoderMode: "nvenc")
            ]
        });

        Assert.Contains(commands, command => command.Type == "prepare-encoder-session");
        Assert.Contains(commands, command => command.Type == "start-encoder-session");
        Assert.True(
            commands.ToList().FindIndex(command => command.Type == "start-recording-session") <
            commands.ToList().FindIndex(command => command.Type == "start-program-output"),
            "The recording writer must own the first encoder generation in a production sync batch.");

        var outputProfile = commands.Single(command => command.Type == "set-output-profile");
        Assert.Equal("canvas-4k60", GetString(outputProfile, "profileId"));
        Assert.Equal("3840x2160", GetString(outputProfile, "resolution"));
        Assert.Equal(3840, outputProfile.ExtensionData!["width"].GetInt32());
        Assert.Equal(2160, outputProfile.ExtensionData!["height"].GetInt32());
        Assert.Equal(60, outputProfile.ExtensionData!["fps"].GetInt32());

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["recording", "rtmp", "srt", "ndi"], GetStringArray(output, "destinations"));
        Assert.Empty(GetStringArray(output, "isoParticipantIds"));
        Assert.Equal("stream-1080p30", GetObject(output, "streamOutputProfile").GetProperty("profileId").GetString());
        Assert.Equal(30, GetObject(output, "streamOutputProfile").GetProperty("fps").GetInt32());
        Assert.Equal("h265", GetObject(output, "streamOutputProfile").GetProperty("codec").GetString());
        Assert.Equal("recording-4k60", GetObject(output, "recordingOutputProfile").GetProperty("profileId").GetString());
        Assert.Equal("av1", GetObject(output, "recordingOutputProfile").GetProperty("codec").GetString());
        Assert.Equal(28, GetObject(output, "recordingOutputProfile").GetProperty("targetBitrateMbps").GetDouble());
        var destinationSettings = GetObjectArray(output, "destinationSettings");
        Assert.Equal(["rtmp", "srt", "ndi"], destinationSettings.Select(destination => destination.GetProperty("id").GetString()));
        Assert.Equal("rtmps", destinationSettings[0].GetProperty("protocol").GetString());
        Assert.Equal("rtmps://live.example.com/app", destinationSettings[0].GetProperty("url").GetString());
        Assert.Equal("abc123", destinationSettings[0].GetProperty("streamKey").GetString());
        Assert.Equal("C:\\ffmpeg\\bin", destinationSettings[0].GetProperty("ffmpegBinDirectory").GetString());
        Assert.Equal(30, destinationSettings[0].GetProperty("fps").GetInt32());
        Assert.Equal(4.1, destinationSettings[0].GetProperty("targetBitrateMbps").GetDouble());
        Assert.Equal(128, destinationSettings[0].GetProperty("audioBitrateKbps").GetInt32());
        Assert.Equal("h265", destinationSettings[0].GetProperty("videoCodec").GetString());
        Assert.Equal("nvenc", destinationSettings[0].GetProperty("encoderMode").GetString());
        Assert.Equal(2, destinationSettings[0].GetProperty("keyframeIntervalSeconds").GetDouble());
        Assert.Equal("cbr", destinationSettings[0].GetProperty("rateControl").GetString());
        Assert.Equal("high", destinationSettings[0].GetProperty("h264Profile").GetString());
        Assert.Equal(2, destinationSettings[0].GetProperty("bFrames").GetInt32());
        Assert.True(destinationSettings[0].GetProperty("allowEnhancedRtmp").GetBoolean());
        Assert.Equal("CoreVideo Pro Program", destinationSettings[2].GetProperty("ndiName").GetString());
        Assert.Equal("public", destinationSettings[2].GetProperty("ndiGroup").GetString());
        Assert.Equal(4.1, destinationSettings[2].GetProperty("targetBitrateMbps").GetDouble());
        Assert.Equal(30, destinationSettings[2].GetProperty("fps").GetInt32());
        Assert.Equal("h265", destinationSettings[2].GetProperty("videoCodec").GetString());
        Assert.Equal("nvenc", destinationSettings[2].GetProperty("encoderMode").GetString());
        Assert.Equal("caller", destinationSettings[1].GetProperty("mode").GetString());
        Assert.Equal("receiver.example.com", destinationSettings[1].GetProperty("host").GetString());
        Assert.Equal(9000, destinationSettings[1].GetProperty("port").GetInt32());
        Assert.Equal(120, destinationSettings[1].GetProperty("latencyMs").GetInt32());
        Assert.Equal(120000, destinationSettings[1].GetProperty("latencyUs").GetInt32());
        Assert.Equal("secret-passphrase", destinationSettings[1].GetProperty("passphrase").GetString());
        Assert.Equal(32, destinationSettings[1].GetProperty("keyLength").GetInt32());
        Assert.Equal("publish/live/main", destinationSettings[1].GetProperty("streamId").GetString());
        Assert.Equal(4.1, destinationSettings[1].GetProperty("targetBitrateMbps").GetDouble());
        Assert.Equal(30, destinationSettings[1].GetProperty("fps").GetInt32());
        Assert.Equal("h265", destinationSettings[1].GetProperty("videoCodec").GetString());
        Assert.Equal("nvenc", destinationSettings[1].GetProperty("encoderMode").GetString());

        var targets = commands.Single(command => command.Type == "set-recording-targets");
        Assert.Equal("Recordings/CoreVideo Pro", GetString(targets, "targetFolder"));
        Assert.Equal("corevideo-recording", GetString(targets, "filenamePrefix"));
        Assert.Equal("mkv", GetString(targets, "format"));
        Assert.Equal("archive", GetString(targets, "quality"));
        Assert.Equal(28, targets.ExtensionData!["targetBitrateMbps"].GetDouble());
        Assert.Equal("recording-4k60", GetObject(targets, "renderProfile").GetProperty("profileId").GetString());
        Assert.Equal("av1", GetObject(targets, "renderProfile").GetProperty("codec").GetString());
        Assert.Equal(28, GetObject(targets, "renderProfile").GetProperty("targetBitrateMbps").GetDouble());

        var recording = commands.Single(command => command.Type == "start-recording-session");
        Assert.Equal("corevideo-recording-program", GetString(recording, "sessionId"));
        Assert.Equal("mkv", GetString(recording, "format"));
        Assert.Equal("archive", GetString(recording, "quality"));
        Assert.Equal(28, recording.ExtensionData!["targetBitrateMbps"].GetDouble());
        Assert.Equal("3840x2160", GetObject(recording, "renderProfile").GetProperty("resolution").GetString());
        Assert.Equal("av1", GetObject(recording, "renderProfile").GetProperty("codec").GetString());
        Assert.Equal(28, GetObject(recording, "renderProfile").GetProperty("targetBitrateMbps").GetDouble());

        var lowerThirdKey = commands.Single(command =>
            command.Type == "set-overlay-asset" &&
            GetString(command, "overlayId") == "key:lower-third");
        Assert.False(lowerThirdKey.ExtensionData!["enabled"].GetBoolean());
    }

    [Fact]
    public void StopsEncoderAndRecordingWhenOutputsAreIdle()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes = [new("speaker-slides-1", "active-speaker", "mix", null)],
            Participants = Participants,
            Recording = false,
            Streaming = false
        });

        Assert.Contains(commands, command => command.Type == "stop-encoder-session");
        Assert.DoesNotContain(commands, command => command.Type == "start-program-output");
        Assert.DoesNotContain(commands, command => command.Type == "start-recording-session");

        var stopRecording = commands.Single(command => command.Type == "stop-recording-session");
        Assert.Equal(
            "Recording disabled in production state.",
            GetString(stopRecording, "reason"));
    }

    private static MediaCoreProductionSyncContext NdiContext() => new()
    {
        ActiveSceneId = "interview",
        SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
        Participants = Participants
    };

    [Fact]
    public void NdiOnAloneStartsProgramOutputWithOnlyNdi()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(NdiContext() with
        {
            Recording = false,
            Streaming = false,
            NdiOutput = true,
            NdiDestinations = ["ndi", "ndi-graphics"]
        });

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["ndi", "ndi-graphics"], GetStringArray(output, "destinations"));
        Assert.Contains(commands, command => command.Type == "start-encoder-session");
        Assert.DoesNotContain(commands, command => command.Type == "stop-encoder-session");
    }

    [Fact]
    public void StoppingTheStreamKeepsNdiInTheDestinationList()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(NdiContext() with
        {
            Streaming = false,
            StreamDestinations = ["rtmp"],
            NdiOutput = true,
            NdiDestinations = ["ndi"]
        });

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["ndi"], GetStringArray(output, "destinations"));
    }

    [Fact]
    public void StreamOnNdiOffSendsNoNdi()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(NdiContext() with
        {
            Streaming = true,
            StreamDestinations = ["rtmp"],
            NdiOutput = false,
            NdiDestinations = ["ndi"]
        });

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["rtmp"], GetStringArray(output, "destinations"));
    }

    [Fact]
    public void RecordingPlusNdiThenNdiOffNeverStopsTheEncoderSession()
    {
        var withNdi = MediaCoreCommandBuilder.BuildSyncCommands(NdiContext() with
        {
            Recording = true,
            NdiOutput = true,
            NdiDestinations = ["ndi"]
        });
        var withoutNdi = MediaCoreCommandBuilder.BuildSyncCommands(NdiContext() with
        {
            Recording = true,
            NdiOutput = false,
            NdiDestinations = ["ndi"]
        });

        Assert.Equal(["recording", "ndi"], GetStringArray(withNdi.Single(c => c.Type == "start-program-output"), "destinations"));
        Assert.Equal(["recording"], GetStringArray(withoutNdi.Single(c => c.Type == "start-program-output"), "destinations"));
        Assert.DoesNotContain(withNdi, command => command.Type == "stop-encoder-session");
        Assert.DoesNotContain(withoutNdi, command => command.Type == "stop-encoder-session");
    }

    [Fact]
    public void NothingOnStopsTheEncoderSession()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(NdiContext() with
        {
            NdiOutput = false,
            NdiDestinations = ["ndi"]
        });

        Assert.Contains(commands, command => command.Type == "stop-encoder-session");
        Assert.DoesNotContain(commands, command => command.Type == "start-program-output");
    }

    [Fact]
    public void StopsEncoderSessionWhenStreamingHasNoDestinations()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            Streaming = true,
            StreamDestinations = []
        });

        Assert.Contains(commands, command => command.Type == "stop-encoder-session");
        Assert.DoesNotContain(commands, command => command.Type == "prepare-encoder-session");
        Assert.DoesNotContain(commands, command => command.Type == "start-program-output");
        Assert.DoesNotContain(commands, command => command.Type == "start-encoder-session");
    }

    [Fact]
    public void BuildsFullTakeSyncBatchWithSceneRoutesRosterAndOutputs()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes =
            [
                new("speaker-slides-1", "fixed", "isolated", "p2"),
                new("speaker-slides-2", "screen-share", "audience", null)
            ],
            Participants = Participants,
            Recording = true,
            Streaming = true,
            StreamDestinations = ["rtmp"],
            NdiOutput = true,
            NdiDestinations = ["ndi", "ndi-graphics"],
            CaptionText = "Welcome to the show.",
            CaptionSpeaker = "Sophia Martinez"
        });

        var sceneGraph = commands.Single(command => command.Type == "load-scene-graph");
        Assert.Equal("speaker-slides", GetString(sceneGraph, "sceneId"));
        Assert.Equal(2, GetRoutes(sceneGraph).Count);

        var commandTypes = commands.Select(command => command.Type).ToList();
        Assert.Contains("set-zoom-source-roster", commandTypes);
        Assert.Contains("set-active-speaker", commandTypes);
        Assert.Contains("set-screen-share-source", commandTypes);
        Assert.Contains("load-scene-graph", commandTypes);
        Assert.Contains("prepare-encoder-session", commandTypes);
        Assert.Contains("start-program-output", commandTypes);
        Assert.Contains("start-encoder-session", commandTypes);
        Assert.Contains("set-recording-targets", commandTypes);
        Assert.Contains("start-recording-session", commandTypes);
        Assert.Contains("push-caption-cue", commandTypes);
        // #767: the core's caption track is enabled by default and nothing in the shell can
        // disable it; restating "enabled: true" on every sync was a dead command.
        Assert.DoesNotContain("set-caption-enabled", commandTypes);
    }

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("   ")]
    public void NoCaptionTextSendsAnExplicitCaptionClear(string? text)
    {
        // P1 final review C1: a Caption row Hide sets CaptionText to "". The core ignores an empty push, so the sync must
        // send clear=true or the band stays on Program.
        var caption = Assert.Single(MediaCoreCommandBuilder.BuildCaptionCommands(text, "Ada"));
        Assert.Equal("push-caption-cue", caption.Type);
        Assert.True(caption.ExtensionData!["clear"].GetBoolean());
        Assert.False(caption.ExtensionData.ContainsKey("text"));
    }

    [Fact]
    public void CaptionTextIsPushedTrimmedWithoutAClear()
    {
        var caption = Assert.Single(MediaCoreCommandBuilder.BuildCaptionCommands("  Q3 results ", "Ada"));
        Assert.Equal("Q3 results", GetString(caption, "text"));
        Assert.False(caption.ExtensionData!.ContainsKey("clear"));
    }

    [Fact]
    public void ArmsRecordingOnlyWithoutStreamingDestinations()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants,
            Recording = true,
            Streaming = false
        });

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["recording"], GetStringArray(output, "destinations"));
        Assert.Contains(commands, command => command.Type == "start-recording-session");
        Assert.DoesNotContain(commands, command => command.Type == "stop-recording-session");
    }

    [Fact]
    public void ArmsStreamingOnlyWithoutRecordingSession()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants,
            Recording = false,
            Streaming = true,
            StreamDestinations = ["rtmp"]
        });

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["rtmp"], GetStringArray(output, "destinations"));
        Assert.DoesNotContain(commands, command => command.Type == "start-recording-session");

        var stopRecording = commands.Single(command => command.Type == "stop-recording-session");
        Assert.Equal("Recording disabled in production state.", GetString(stopRecording, "reason"));
    }

    [Fact]
    public void IncludesZoomRosterActiveSpeakerAndScreenShareCommands()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes = [new("speaker-slides-1", "fixed", "isolated", "p2")],
            Participants = Participants
        });

        var roster = commands.Single(command => command.Type == "set-zoom-source-roster");
        Assert.Contains(
            GetSourceParticipantIds(roster),
            id => id == "p2");

        var activeSpeaker = commands.Single(command => command.Type == "set-active-speaker");
        Assert.Equal("p2", GetString(activeSpeaker, "participantId"));

        var screenShare = commands.Single(command => command.Type == "set-screen-share-source");
        Assert.Equal("p2", GetString(screenShare, "participantId"));
    }

    [Fact]
    public void SerializesLowerThirdKeyAsStableOverlay()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "fixed", "isolated", "p2")],
            Participants = Participants,
            LowerThirdKey = new MediaCoreLowerThirdKeyWire(
                "p2",
                "David Chen",
                "Chief Product Officer",
                "Main room",
                "lower-left",
                "building-in",
                Enabled: true,
                BuildInMs: 350,
                BuildOutMs: 275)
        });

        var lowerThird = commands.Single(command =>
            command.Type == "set-overlay-asset" &&
            GetString(command, "overlayId") == "key:lower-third");

        Assert.Equal("David Chen", GetString(lowerThird, "text"));
        Assert.Equal("lower-third", GetString(lowerThird, "position"));
        Assert.True(lowerThird.ExtensionData!["enabled"].GetBoolean());
        Assert.Equal("p2", GetString(lowerThird, "sourceId"));
        Assert.Equal("David Chen", GetString(lowerThird, "sourceName"));
        Assert.Equal("Chief Product Officer", GetString(lowerThird, "title"));
        Assert.Equal("Main room", GetString(lowerThird, "org"));
        Assert.Equal("lower-left", GetString(lowerThird, "keyPosition"));
        Assert.Equal("building-in", GetString(lowerThird, "keyPhase"));
        Assert.Equal(350, lowerThird.ExtensionData!["buildInMs"].GetInt32());
        Assert.Equal(275, lowerThird.ExtensionData!["buildOutMs"].GetInt32());
        Assert.Equal("downstream", GetString(lowerThird, "keyer"));
    }

    [Fact]
    public void EnabledGenericLowerThirdIntent_DoesNotCreateASecondLiveKeyLayer()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "fixed", "isolated", "p2")],
            Participants = Participants,
            Graphics = [new("graphic-lower-third", "Lower third", "lower-left", true, "lower-third")],
            LowerThirdKey = new MediaCoreLowerThirdKeyWire(
                "p2", "David Chen", "Chief Product Officer", "Main room",
                "lower-left", "building-in", Enabled: true)
        });

        var overlayCommands = commands.Where(command => command.Type == "set-overlay-asset").ToList();
        var liveLowerThirdCommands = overlayCommands.Where(command =>
            command.ExtensionData!["enabled"].GetBoolean() &&
            (GetString(command, "overlayId") == "key:lower-third" ||
             GetString(command, "position").Contains("lower", StringComparison.OrdinalIgnoreCase))).ToList();

        Assert.Single(liveLowerThirdCommands);
        Assert.Equal("key:lower-third", GetString(liveLowerThirdCommands[0], "overlayId"));
        var generic = overlayCommands.Single(command => GetString(command, "overlayId") == "graphic-lower-third");
        Assert.False(generic.ExtensionData!["enabled"].GetBoolean());
    }

    [Fact]
    public void ClampsLowerThirdTimingForOverlayPayload()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "fixed", "isolated", "p2")],
            Participants = Participants,
            LowerThirdKey = new MediaCoreLowerThirdKeyWire(
                "p2",
                "David Chen",
                "Chief Product Officer",
                "Main room",
                "lower-left",
                "building-in",
                Enabled: true,
                BuildInMs: 10,
                BuildOutMs: 9999)
        });

        var lowerThird = commands.Single(command =>
            command.Type == "set-overlay-asset" &&
            GetString(command, "overlayId") == "key:lower-third");

        Assert.Equal(50, lowerThird.ExtensionData!["buildInMs"].GetInt32());
        Assert.Equal(2000, lowerThird.ExtensionData!["buildOutMs"].GetInt32());
    }

    [Fact]
    public void SerializesAudioRoutingGainMatrixSends()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes = [new("speaker-slides-1", "fixed", "isolated", "p2")],
            Participants = Participants,
            AudioRoutingSends =
            [
                new("input-01", "pgm-l", -3.0, ["Built-in EQ", "Compressor"]),
                new("input-01", "pgm-r", -3.0),
                new("input-01", "mon", -6.0),
                new("input-02", "pgm-l", 0.0)
            ]
        });

        var routing = commands.Single(command => command.Type == "sync-audio-routing-matrix");
        Assert.NotNull(routing.ExtensionData);
        var sends = routing.ExtensionData!["sends"].EnumerateArray().ToList();

        Assert.Equal(4, sends.Count);
        Assert.Equal("input-01", sends[0].GetProperty("sourceId").GetString());
        Assert.Equal("pgm-l", sends[0].GetProperty("busId").GetString());
        Assert.Equal(-3.0, sends[0].GetProperty("gainDb").GetDouble());
        Assert.Equal(["Built-in EQ", "Compressor"], sends[0].GetProperty("busPluginInserts").EnumerateArray().Select(item => item.GetString() ?? string.Empty).ToArray());
        Assert.Equal("mon", sends[2].GetProperty("busId").GetString());
        Assert.Equal(-6.0, sends[2].GetProperty("gainDb").GetDouble());
    }

    [Fact]
    public void SerializesLimiterEnabledOnAudioMixCommand()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes = [new("speaker-slides-1", "fixed", "isolated", "p2")],
            Participants = Participants,
            AudioLimiterEnabled = false,
            AudioMonitor = new MediaCoreAudioMonitorWire(
                Enabled: true,
                DeviceId: "render-01",
                DeviceName: "Studio Headphones",
                Volume: 0.75)
        });

        var mix = commands.Single(command => command.Type == "sync-participant-audio-mix");
        Assert.NotNull(mix.ExtensionData);
        Assert.False(mix.ExtensionData!["limiterEnabled"].GetBoolean());

        var monitor = commands.Single(command => command.Type == "sync-audio-monitor");
        Assert.True(monitor.ExtensionData!["enabled"].GetBoolean());
        Assert.Equal("render-01", GetString(monitor, "deviceId"));
        Assert.Equal("Studio Headphones", GetString(monitor, "deviceName"));
        Assert.Equal(0.75, monitor.ExtensionData!["volume"].GetDouble());
    }

    // Remote A1 pre-fader listen rides the routing command as one source id, beside the listened bus; it never
    // reaches the mix command, so no strip's solo (which would cut Program) changes.
    [Fact]
    public void SerializesPreFaderListenBesideTheListenedBusAndNeverAsSolo()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants,
            AudioMixChannels = [new MediaCoreAudioMixChannelWire("p1", Muted: true, NoiseSuppression: false, ManualGainDb: -10)],
            AudioMonitorListenBusId = "aux-1",
            AudioMonitorPflSourceId = "p1",
            RemoteMonitorBusId = "aux-2",
            RemoteMonitorPflSourceId = "p2"
        });

        var routing = commands.Single(command => command.Type == "sync-audio-routing-matrix");
        Assert.Equal("aux-1", GetString(routing, "monitorBusId"));
        Assert.Equal("p1", GetString(routing, "monitorPflSourceId"));
        // The remote monitor bus rmon has its own selection beside the local one (owner ruling 2026-12-19).
        Assert.Equal("aux-2", GetString(routing, "remoteMonitorBusId"));
        Assert.Equal("p2", GetString(routing, "remoteMonitorPflSourceId"));
        var channel = commands.Single(command => command.Type == "sync-participant-audio-mix")
            .ExtensionData!["channels"].EnumerateArray().Single();
        Assert.False(channel.GetProperty("solo").GetBoolean());
        Assert.True(channel.GetProperty("muted").GetBoolean());

        var cleared = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants
        }).Single(command => command.Type == "sync-audio-routing-matrix");
        Assert.Equal("", GetString(cleared, "monitorPflSourceId"));
        Assert.Equal("", GetString(cleared, "remoteMonitorBusId"));
        Assert.Equal("", GetString(cleared, "remoteMonitorPflSourceId"));
    }

    [Fact]
    public void EmitsEmptyAudioRoutingMatrixWhenNoSendsAreRouted()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants
        });

        var routing = commands.Single(command => command.Type == "sync-audio-routing-matrix");
        Assert.NotNull(routing.ExtensionData);
        Assert.Empty(routing.ExtensionData!["sends"].EnumerateArray());
    }

    [Fact]
    public void SerializesCaptureAudioSourcePairings()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "capture-input", "mix", null, CaptureDeviceId: "uvc-01")],
            Participants = Participants,
            CaptureAudioSources =
            [
                new("uvc-01", "mic-01", "USB Microphone", 40, "wasapi-input", @"\\\\?\\SWD#MMDEVAPI#mic-01", "WASAPI"),
                new("uvc-02", null, null, -20)
            ]
        });

        var captureAudio = commands.Single(command => command.Type == "sync-capture-audio-sources");
        Assert.NotNull(captureAudio.ExtensionData);
        var sources = captureAudio.ExtensionData!["sources"].EnumerateArray().ToList();

        Assert.Equal(2, sources.Count);
        Assert.Equal("uvc-01", sources[0].GetProperty("captureDeviceId").GetString());
        Assert.Equal("mic-01", sources[0].GetProperty("audioDeviceId").GetString());
        Assert.Equal("USB Microphone", sources[0].GetProperty("audioDeviceName").GetString());
        Assert.Equal("wasapi-input", sources[0].GetProperty("audioSourceKind").GetString());
        Assert.Equal(@"\\\\?\\SWD#MMDEVAPI#mic-01", sources[0].GetProperty("nativeAudioDeviceId").GetString());
        Assert.Equal("WASAPI", sources[0].GetProperty("audioDriverName").GetString());
        Assert.False(sources[0].GetProperty("embedded").GetBoolean());
        Assert.Equal(40, sources[0].GetProperty("audioSyncOffsetMs").GetInt32());
        Assert.Equal("uvc-02", sources[1].GetProperty("captureDeviceId").GetString());
        Assert.Equal("none", sources[1].GetProperty("audioSourceKind").GetString());
        Assert.Equal(-20, sources[1].GetProperty("audioSyncOffsetMs").GetInt32());
    }

    [Fact]
    public void PushesMediaPlaybackCommandOnlyWhenAnAssetIsSelected()
    {
        var withoutSelection = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants
        });

        Assert.DoesNotContain(withoutSelection, command => command.Type == "set-media-playback");

        var withSelection = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants,
            SelectedMediaAssetId = "clip-intro",
            SelectedMediaAssetName = "Intro Sting",
            SelectedMediaAssetKind = "stinger",
            SelectedMediaAssetPath = @"C:\media\intro.mp4"
        });

        var playback = withSelection.Single(command => command.Type == "set-media-playback");
        Assert.Equal("clip-intro", GetString(playback, "mediaAssetId"));
        Assert.Equal("Intro Sting", GetString(playback, "mediaAssetName"));
        Assert.Equal("stinger", GetString(playback, "mediaAssetKind"));
        Assert.Equal(@"C:\media\intro.mp4", GetString(playback, "mediaAssetPath"));
        // set-media-playback is SELECTION ONLY (#535 slice 3b): no key, no playing flag.
        Assert.NotNull(playback.ExtensionData);
        Assert.False(playback.ExtensionData!.ContainsKey("mediaPlaybackKey"));
        Assert.False(playback.ExtensionData!.ContainsKey("playing"));
    }

    [Fact]
    public void BuildMediaTransportCommand_EmitsPauseAndPlayForOneAsset()
    {
        var pause = MediaCoreCommandBuilder.BuildMediaTransportCommand("clip-intro", "pause");
        Assert.Equal("set-media-transport", pause.Type);
        Assert.Equal("clip-intro", GetString(pause, "mediaAssetId"));
        Assert.Equal("pause", GetString(pause, "action"));

        var play = MediaCoreCommandBuilder.BuildMediaTransportCommand("  clip-intro  ", "play");
        Assert.Equal("set-media-transport", play.Type);
        Assert.Equal("clip-intro", GetString(play, "mediaAssetId"));
        Assert.Equal("play", GetString(play, "action"));
    }

    [Fact]
    public void PushesConcreteBrandKitFieldsToNativeCore()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "active-speaker", "mix", null)],
            Participants = Participants,
            BrandKit = new MediaCoreBrandKitWire(
                "Launch Briefing",
                @"C:\media\brand\logo.png",
                "#1cc7b8",
                "#f2b84b",
                "#081014",
                "Inter")
        });

        var brand = commands.Single(command => command.Type == "set-brand-kit");
        Assert.Equal("Launch Briefing", GetString(brand, "name"));
        Assert.Equal("#1cc7b8", GetString(brand, "brandColor"));
        Assert.Equal("#f2b84b", GetString(brand, "accentColor"));
        Assert.Equal("#081014", GetString(brand, "backgroundColor"));
        Assert.Equal("Inter", GetString(brand, "fontFamily"));
        // #764: fields the core never applied are no longer offered or sent.
        foreach (var dead in new[] { "logoText", "logoAssetId", "logoAssetName", "logoAssetPath", "lowerThirdStyle", "captionStyle", "defaultOverlayBehavior" })
        {
            Assert.False(brand.ExtensionData!.ContainsKey(dead), dead);
        }
    }

    [Fact]
    public void VirtualCameraCommandCarriesNoSizeTheCoreWouldIgnore()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "camera-test",
            VirtualCameraEnabled = true
        });

        var camera = commands.Single(command => command.Type == "sync-virtual-camera");
        Assert.True(camera.ExtensionData!["on"].GetBoolean());
        foreach (var dead in new[] { "width", "height", "fps" })
        {
            Assert.False(camera.ExtensionData.ContainsKey(dead), dead);
        }
    }

    [Fact]
    public void AudioMixChannelsCarryNoEchoedInputLevel()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "mix-test",
            AudioMixChannels = [new MediaCoreAudioMixChannelWire("p1", Muted: false, NoiseSuppression: true, ManualGainDb: null)]
        });

        var mix = commands.Single(command => command.Type == "sync-participant-audio-mix");
        var channel = mix.ExtensionData!["channels"].EnumerateArray().Single();
        Assert.Equal("p1", channel.GetProperty("participantId").GetString());
        Assert.False(channel.TryGetProperty("inputLevel", out _));
    }

    [Fact]
    public void SerializesSrtIngestSourcesForNativeCaptureAdapter()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "capture-input", "mix", null,
                CaptureDeviceId: "srt-ingest-01", PersonId: "guest-7")],
            Participants = Participants,
            SrtIngestSources =
            [
                new(
                    Id: "srt-source-01",
                    DeviceId: "srt-ingest-01",
                    Name: "SRT 1",
                    Mode: "listener",
                    Host: "0.0.0.0",
                    Port: 10000,
                    LatencyMs: 120,
                    StreamId: "ingest/main",
                    Passphrase: "secret-passphrase")
            ]
        });

        var ingest = commands.Single(command => command.Type == "configure-srt-ingest-sources");
        var sources = GetObjectArray(ingest, "sources");
        Assert.Single(sources);
        Assert.Equal("srt-source-01", sources[0].GetProperty("id").GetString());
        Assert.Equal("srt-ingest-01", sources[0].GetProperty("deviceId").GetString());
        Assert.Equal("listener", sources[0].GetProperty("mode").GetString());
        Assert.Equal("0.0.0.0", sources[0].GetProperty("host").GetString());
        Assert.Equal(10000, sources[0].GetProperty("port").GetInt32());
        Assert.Equal(120, sources[0].GetProperty("latencyMs").GetInt32());

        var route = commands.Single(command => command.Type == "load-scene-graph")
            .ExtensionData!["routes"]
            .EnumerateArray()
            .Single();
        Assert.Equal("capture-input", route.GetProperty("mode").GetString());
        Assert.Equal("srt-ingest-01", route.GetProperty("captureDeviceId").GetString());
        Assert.Equal("guest-7", route.GetProperty("personId").GetString());
    }

    [Fact]
    public void SerializesRtmpListenerAndRoutableCaptureSource()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "interview",
            SceneRoutes = [new("interview-1", "capture-input", "mix", null,
                CaptureDeviceId: "rtmp-ingest-01")],
            RtmpIngestSources = [new("rtmp-source-01", "rtmp-ingest-01", "RTMP 1",
                "rtmp://0.0.0.0:1935/live/test")]
        });
        var ingest = commands.Single(command => command.Type == "configure-rtmp-ingest-sources");
        var source = Assert.Single(GetObjectArray(ingest, "sources"));
        Assert.Equal("rtmp-ingest-01", source.GetProperty("deviceId").GetString());
        Assert.Equal("rtmp://0.0.0.0:1935/live/test", source.GetProperty("url").GetString());
        var route = commands.Single(command => command.Type == "load-scene-graph")
            .ExtensionData!["routes"].EnumerateArray().Single();
        Assert.Equal("rtmp-ingest-01", route.GetProperty("captureDeviceId").GetString());
    }

    [Fact]
    public void BuildConfigureMultiviewerCommand_SerializesLayoutAndToggles()
    {
        var command = MediaCoreCommandBuilder.BuildConfigureMultiviewerCommand(
            layoutMode: "pgmPvwSide",
            tileCount: 6,
            showLabels: true,
            showTally: false,
            showMeters: true,
            showClock: false);

        Assert.Equal("configure-multiviewer", command.Type);
        Assert.NotNull(command.ExtensionData);
        Assert.Equal("pgmPvwSide", command.ExtensionData!["layoutMode"].GetString());
        Assert.Equal(6, command.ExtensionData!["tileCount"].GetInt32());
        Assert.True(command.ExtensionData!["showLabels"].GetBoolean());
        Assert.False(command.ExtensionData!["showTally"].GetBoolean());
        Assert.True(command.ExtensionData!["showMeters"].GetBoolean());
        Assert.False(command.ExtensionData!["showClock"].GetBoolean());
    }

    [Fact]
    public void EmitsCanonicalIsoSourceIdsOnRecordingCommands()
    {
        // ISO-4: the shell now sends scheme-qualified isoSourceIds (zoom:/capture:) — the
        // core prefers it over the legacy bare isoParticipantIds.
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            SceneRoutes = [new("speaker-slides-1", "active-speaker", "mix", null)],
            Participants = Participants,
            Recording = true,
            CanvasOutputProfile = new MediaCoreOutputProfileWire("canvas-1080p60", "1920x1080", 1920, 1080, 60, 18),
            RecordingOutputProfile = new MediaCoreOutputProfileWire("recording-1080p60", "1920x1080", 1920, 1080, 60, 18, "h264"),
            RecordingTargets = MediaCoreProductionSyncContext.DefaultRecordingTargets with
            {
                IsoSourceIds = ["zoom:p2", "capture:cam0"],
                IsoParticipantIds = ["p2"]
            }
        });

        var output = commands.Single(command => command.Type == "start-program-output");
        Assert.Equal(["zoom:p2", "capture:cam0"], GetStringArray(output, "isoSourceIds"));

        var targets = commands.Single(command => command.Type == "set-recording-targets");
        Assert.Equal(["zoom:p2", "capture:cam0"], GetStringArray(targets, "isoSourceIds"));

        var recording = commands.Single(command => command.Type == "start-recording-session");
        Assert.Equal(["zoom:p2", "capture:cam0"], GetStringArray(recording, "isoSourceIds"));
        // Session id sanitizes the ':' in capture ids so it stays a valid id fragment.
        // Suffix ids are SORTED: session identity must be order-insensitive so a
        // roster flap that reorders the same ISO selection cannot mint a "new"
        // session and restart the writer mid-recording (2026-08-09 shard burst).
        Assert.Equal("corevideo-recording-capture-cam0-zoom-p2", GetString(recording, "sessionId"));
    }

    [Fact]
    public void ConfiguresRecordingWorkloadBeforeStreamingWithoutStartingFiles()
    {
        var commands = MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "speaker-slides",
            Recording = false,
            Streaming = true,
            StreamDestinations = ["rtmp"],
            RecordingOutputProfile = new MediaCoreOutputProfileWire("recording-1080p60", "1920x1080", 1920, 1080, 60, 8, "h264")
        });
        var targets = commands.Single(command => command.Type == "set-recording-targets");
        Assert.Equal(60, targets.ExtensionData!["renderProfile"].GetProperty("fps").GetInt32());
        var types = commands.Select(command => command.Type).ToList();
        Assert.True(types.IndexOf("set-recording-targets") < types.IndexOf("start-program-output"));
        Assert.Contains("stop-recording-session", types);
        Assert.DoesNotContain("start-recording-session", types);
    }

    // ── T1 core wall: the "tiles" wire node ───────────────────────────────────
    //
    // MediaCoreCommandBuilder.SerializeTilesLayer INVENTS every key name and the
    // nested `style` block, and the C++ side reads them with getString/getNumber
    // defaults — so a mismatch is COMPLETELY SILENT: a mistyped `gutterPercent`
    // key leaves the wall pinned at the C++ default (0.741) forever, with no
    // warning on either side. These tests are the only thing standing between a
    // rename here and a wall that quietly ignores the operator's style.
    //
    // The expected key names below were read directly out of
    // `parseTilesLayer` (native/src/core/MediaCore.cpp):
    //     node.getString("layerId")
    //     node.getNumber("order", 0.0)
    //     node.get("rect")            -> {x, y, w, h}   (NOT sent — see below)
    //     node.get("members")         -> array of strings
    //     node.get("style")           -> object, read with:
    //         style->getString("tileAspect")
    //         style->getNumber("customAspectRatio", 16.0/9.0)
    //         style->getNumber("gutterPercent", 0.741)
    //         style->getNumber("marginPercent", 0.741)
    //         style->getString("backgroundColor")
    // Do not "fix" a failure here by editing the expectation — check the C++
    // parser first; whichever side moved is the side that is wrong.
    private static readonly MediaCoreTilesLayerWire GalleryWall = new(
        LayerId: "tiles:gallery",
        Order: 7,
        Members: ["zoom:p1", "zoom:p2", "capture:cam0"],
        TileAspect: "4:3",
        CustomAspectRatio: 1.25,
        GutterPercent: 6.0,
        MarginPercent: 4.5,
        BackgroundColor: "#101418", BorderShape: "rounded", BorderColor: "#123456", BorderThickness: 4,
        CornerRadius: 22, GlowColor: "#abcdef", GlowSize: 12, GlowIntensity: 75, GlowSoftness: 40,
        AnimateLayout: true, AnimationDurationMs: 800, FillMode: "manual", BackgroundSourceId: "zoom:bg",
        Overrides: new Dictionary<string, MediaCoreTilesOverrideWire> { ["zoom:p1"] = new(new(0, 0, .4, 1), 10, 20, 3) },
        NameEachTile: true);

    private static IReadOnlyList<NativeMediaCoreCommand> BuildWithWall(MediaCoreTilesLayerWire? wall) =>
        MediaCoreCommandBuilder.BuildSyncCommands(new MediaCoreProductionSyncContext
        {
            ActiveSceneId = "gallery",
            SceneRoutes = [],
            PreviewSceneId = "gallery-preview",
            PreviewSceneRoutes = [],
            Participants = Participants,
            TilesLayer = wall,
            PreviewTilesLayer = wall
        });

    [Fact]
    public void TilesNodeRidesLoadSceneGraphWithEveryConfiguredValue()
    {
        var sceneGraph = BuildWithWall(GalleryWall).Single(command => command.Type == "load-scene-graph");
        var tiles = GetObject(sceneGraph, "tiles");

        Assert.Equal("tiles:gallery", tiles.GetProperty("layerId").GetString());
        Assert.Equal(7, tiles.GetProperty("order").GetInt32());
        Assert.Equal(
            ["zoom:p1", "zoom:p2", "capture:cam0"],
            tiles.GetProperty("members").EnumerateArray().Select(m => m.GetString()!).ToArray());

        var style = tiles.GetProperty("style");
        Assert.Equal("4:3", style.GetProperty("tileAspect").GetString());
        Assert.Equal(1.25, style.GetProperty("customAspectRatio").GetDouble());
        Assert.Equal(6.0, style.GetProperty("gutterPercent").GetDouble());
        Assert.Equal(4.5, style.GetProperty("marginPercent").GetDouble());
        Assert.Equal("#101418", style.GetProperty("backgroundColor").GetString());
        Assert.Equal("rounded", style.GetProperty("borderShape").GetString());
        Assert.Equal("#123456", style.GetProperty("borderColor").GetString());
        Assert.Equal(4, style.GetProperty("borderThickness").GetDouble());
        Assert.Equal(22, style.GetProperty("cornerRadius").GetDouble());
        Assert.Equal("#abcdef", style.GetProperty("glowColor").GetString());
        Assert.Equal(12, style.GetProperty("glowSize").GetDouble());
        Assert.Equal(75, style.GetProperty("glowIntensity").GetDouble());
        Assert.Equal(40, style.GetProperty("glowSoftness").GetDouble());
        Assert.True(style.GetProperty("animateLayout").GetBoolean());
        Assert.Equal(800, style.GetProperty("animationDurationMs").GetInt32());
        Assert.Equal("manual", style.GetProperty("fillMode").GetString());
        Assert.Equal("zoom:bg", style.GetProperty("backgroundSourceId").GetString());
        Assert.True(style.GetProperty("nameEachTile").GetBoolean());  // #1073
        var pinned = tiles.GetProperty("overrides").GetProperty("zoom:p1");
        Assert.Equal(.4, pinned.GetProperty("rect").GetProperty("w").GetDouble());
        Assert.Equal(10, pinned.GetProperty("cropLeftPercent").GetDouble());
        Assert.Equal(20, pinned.GetProperty("cropRightPercent").GetDouble());
        Assert.Equal(3, pinned.GetProperty("z").GetInt32());
    }

    [Fact]
    public void TilesNodeRidesSetPreviewSceneToo()
    {
        // The PREVIEW bus composites its own scene graph in the core, so a wall
        // that only rode load-scene-graph would show on PROGRAM and be missing
        // from the operator's preview monitor.
        var preview = BuildWithWall(GalleryWall).Single(command => command.Type == "set-preview-scene");
        var tiles = GetObject(preview, "tiles");

        Assert.Equal("tiles:gallery", tiles.GetProperty("layerId").GetString());
        Assert.Equal(7, tiles.GetProperty("order").GetInt32());
        Assert.Equal(
            ["zoom:p1", "zoom:p2", "capture:cam0"],
            tiles.GetProperty("members").EnumerateArray().Select(m => m.GetString()!).ToArray());
        Assert.Equal("#101418", tiles.GetProperty("style").GetProperty("backgroundColor").GetString());
    }

    [Fact]
    public void ANonGallerySceneSendsANullTilesNodeOnBothSceneCommands()
    {
        // A null `tiles` is what makes the core RESET tilesLayer_ (loadSceneGraph
        // clears it every load): an omitted-or-null node is how a scene says
        // "no wall", and the core's own wallActive gate then leaves the ordinary
        // route plan alone.
        var commands = BuildWithWall(null);

        foreach (var type in new[] { "load-scene-graph", "set-preview-scene" })
        {
            var command = commands.Single(c => c.Type == type);
            Assert.NotNull(command.ExtensionData);
            Assert.True(command.ExtensionData!.TryGetValue("tiles", out var tiles), $"{type} has no tiles key");
            Assert.Equal(JsonValueKind.Null, tiles.ValueKind);
        }
    }

    [Fact]
    public void TilesStyleIsNestedNotFlattened()
    {
        // parseTilesLayer only reads the style fields through
        // `node.get("style")` — flattening them onto the tiles node would leave
        // EVERY style value at its C++ default, silently, with the wall still
        // rendering (at the wrong spacing/aspect/colour).
        var sceneGraph = BuildWithWall(GalleryWall).Single(command => command.Type == "load-scene-graph");
        var tiles = GetObject(sceneGraph, "tiles");

        Assert.Equal(JsonValueKind.Object, tiles.GetProperty("style").ValueKind);
        foreach (var styleKey in new[]
                 {
                     "tileAspect", "customAspectRatio", "gutterPercent", "marginPercent", "backgroundColor"
                 })
        {
            Assert.False(
                tiles.TryGetProperty(styleKey, out _),
                $"'{styleKey}' is flattened onto the tiles node; parseTilesLayer only reads it under \"style\"");
        }
    }

    [Fact]
    public void TilesWireKeyNamesMatchTheCppParser()
    {
        var sceneGraph = BuildWithWall(GalleryWall).Single(command => command.Type == "load-scene-graph");
        var tiles = GetObject(sceneGraph, "tiles");

        var tilesKeys = tiles.EnumerateObject().Select(p => p.Name).OrderBy(n => n, StringComparer.Ordinal).ToArray();
        // Wall instance bounds use w/h rather than scene routes' width/height.
        Assert.Equal(["layerId", "members", "opacity", "order", "overrides", "rect", "style", "transparentBackground"], tilesKeys);

        var styleKeys = tiles.GetProperty("style").EnumerateObject()
            .Select(p => p.Name).OrderBy(n => n, StringComparer.Ordinal).ToArray();
        Assert.Equal(
            ["animateLayout", "animationDurationMs", "backgroundColor", "backgroundSourceId", "borderColor", "borderShape",
                "borderThickness", "cornerRadius", "customAspectRatio", "fillMode", "glowColor", "glowIntensity",
                "glowSize", "glowSoftness", "gutterPercent", "marginPercent", "nameEachTile", "tileAspect"],
            styleKeys);
    }

    private static string? GetString(NativeMediaCoreCommand command, string propertyName)
    {
        if (command.ExtensionData is null ||
            !command.ExtensionData.TryGetValue(propertyName, out var value) ||
            value.ValueKind != JsonValueKind.String)
        {
            return null;
        }

        return value.GetString();
    }

    private static IReadOnlyList<string> GetStringArray(NativeMediaCoreCommand command, string propertyName)
    {
        if (command.ExtensionData is null ||
            !command.ExtensionData.TryGetValue(propertyName, out var value) ||
            value.ValueKind != JsonValueKind.Array)
        {
            return [];
        }

        return value.EnumerateArray()
            .Where(element => element.ValueKind == JsonValueKind.String)
            .Select(element => element.GetString()!)
            .ToList();
    }

    private static IReadOnlyList<JsonElement> GetObjectArray(NativeMediaCoreCommand command, string propertyName)
    {
        if (command.ExtensionData is null ||
            !command.ExtensionData.TryGetValue(propertyName, out var value) ||
            value.ValueKind != JsonValueKind.Array)
        {
            return [];
        }

        return value.EnumerateArray()
            .Where(element => element.ValueKind == JsonValueKind.Object)
            .ToList();
    }

    private static JsonElement GetObject(NativeMediaCoreCommand command, string propertyName)
    {
        Assert.NotNull(command.ExtensionData);
        Assert.True(command.ExtensionData!.TryGetValue(propertyName, out var value));
        Assert.Equal(JsonValueKind.Object, value.ValueKind);
        return value;
    }

    private static IReadOnlyList<(string RouteId, string Mode, string? ParticipantId)> GetRoutes(
        NativeMediaCoreCommand command)
    {
        if (command.ExtensionData is null ||
            !command.ExtensionData.TryGetValue("routes", out var routesElement) ||
            routesElement.ValueKind != JsonValueKind.Array)
        {
            return [];
        }

        return routesElement.EnumerateArray()
            .Select(route =>
            {
                var routeId = route.TryGetProperty("routeId", out var routeIdElement)
                    ? routeIdElement.GetString() ?? string.Empty
                    : string.Empty;
                var mode = route.TryGetProperty("mode", out var modeElement)
                    ? modeElement.GetString() ?? string.Empty
                    : string.Empty;
                string? participantId = route.TryGetProperty("participantId", out var participantElement) &&
                                          participantElement.ValueKind == JsonValueKind.String
                    ? participantElement.GetString()
                    : null;
                return (routeId, mode, participantId);
            })
            .ToList();
    }

    private static IReadOnlyList<string> GetSourceParticipantIds(NativeMediaCoreCommand command)
    {
        if (command.ExtensionData is null ||
            !command.ExtensionData.TryGetValue("sources", out var sourcesElement) ||
            sourcesElement.ValueKind != JsonValueKind.Array)
        {
            return [];
        }

        return sourcesElement.EnumerateArray()
            .Select(source => source.TryGetProperty("participantId", out var participantElement) &&
                              participantElement.ValueKind == JsonValueKind.String
                ? participantElement.GetString()!
                : string.Empty)
            .Where(id => id.Length > 0)
            .ToList();
    }
}
