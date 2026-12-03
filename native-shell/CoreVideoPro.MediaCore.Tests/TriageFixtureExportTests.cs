using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>
/// Writes (or checks) <c>contracts/triage.fixtures.json</c> from the REAL Windows
/// <see cref="SupportBundleBuilder"/>, so the macOS port (mac-shell TriageSummary.swift) is held to
/// Windows' actual lines. The raw JSON uses the key names the core emits
/// (native/src/core/CoreStateCapture.cpp: sceneId, programFrame.renderPlanId,
/// captureAudioSources.*, audioMixSession.monitor*); <c>sourceSnapshot</c> and the top-level
/// <c>warnings</c> are shell-merged on Windows and are not on the core's wire today.
/// Only the lines the Mac ports are exported; <c>COREVIDEO_REWRITE_TRIAGE_FIXTURES=1</c> rewrites the file.
/// </summary>
public sealed class TriageFixtureExportTests
{
    /// <summary>Lines the Mac shell produces. Anything else Windows writes is not exported.</summary>
    private static readonly string[] PortedPrefixes =
    [
        "Runtime: ", "Media core restarts: ", "Program scene: ", "Video source: ", "Output warnings: ",
        "Audio capture: ", "Audio capture fault", "Audio stream fault", "Audio monitor fault",
    ];

    private const string ProgramLiveTwoSources = """
        {"sceneId":"scene-main","programFrameCount":4210,"renderPlanId":"plan-7",
         "programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","frameNumber":4210,"health":"good","warnings":[]},
         "sourceSnapshot":{"adapterId":"zoom-adapter-1","kind":"zoom-sdk","status":"subscribed",
           "subscribedSourceCount":2,"liveFrameCount":118,"staleFrameCount":1},
         "warnings":["feed p3 stale"]}
        """;

    private const string AudioCaptureFault = """
        {"sceneId":"scene-main","programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","health":"good","warnings":[]},
         "sourceSnapshot":{"adapterId":"renderer-capture","kind":"capture","status":"subscribed",
           "subscribedSourceCount":1,"liveFrameCount":40,"staleFrameCount":0},
         "warnings":[],
         "audioMixSession":{"status":"ready","summary":"Mix ready.","monitorEnabled":true,"monitorFramesPlayed":0,"limiterActive":false,"warnings":[]},
         "captureAudioSources":{"status":"ready","sourceCount":2,"pairedCount":2,"streamingCount":2,
           "captureFramesReceived":5000,"routedMasterFrames":0,"routedStreamFrames":0,
           "routedMonitorFrames":0,"fallbackMonitorFrames":0,"monitorFramesPlayed":0,"sources":[],"warnings":[],"summary":"2 of 2 capture sources paired with audio input; 2 streaming, 5000 PCM frames received."}}
        """;

    private static JsonObject Vector(string name, string? snapshotJson, string label, string status, int restarts)
    {
        NativeMediaCoreStateSnapshot? snapshot = null;
        if (snapshotJson is not null)
        {
            snapshot = JsonSerializer.Deserialize<NativeMediaCoreStateSnapshot>(snapshotJson, MediaCoreJson.Options)! with
            {
                RawJson = snapshotJson,
            };
        }

        var health = new MediaCoreHealth
        {
            RestartCount = restarts,
            Stopped = status == "stopped",
            Recovering = status == "recovering",
        };
        var bundle = SupportBundleBuilder.Build(snapshot, health, new SupportBundleAppInfo { RuntimeLabel = label });
        var lines = new JsonArray();
        foreach (var line in bundle.TriageLines)
        {
            if (PortedPrefixes.Any(prefix => line.StartsWith(prefix, StringComparison.Ordinal))) lines.Add(line);
        }

        return new JsonObject
        {
            ["name"] = name,
            ["snapshotJson"] = snapshotJson is null ? null : snapshotJson.Replace("\r\n", "\n"),
            ["runtime"] = new JsonObject { ["label"] = label, ["status"] = status, ["restartCount"] = restarts },
            ["commonLines"] = lines,
        };
    }

    [Fact]
    public void TriageFixtures_MatchTheWindowsBuilder()
    {
        var expected = new JsonObject
        {
            ["note"] = "Generated from SupportBundleBuilder.BuildTriageLines by TriageFixtureExportTests; do not edit.",
            ["portedPrefixes"] = new JsonArray(PortedPrefixes.Select(p => (JsonNode?)p).ToArray()),
            ["vectors"] = new JsonArray(
                Vector("idle-no-snapshot", null, "Native media core", "running", 0),
                Vector("program-live-two-sources", ProgramLiveTwoSources, "Native media core", "running", 0),
                Vector("audio-capture-fault", AudioCaptureFault, "Native media core", "recovering", 2)),
        };

        var options = new JsonSerializerOptions { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
        var path = ControlRepoPaths.Contract("triage.fixtures.json");
        if (Environment.GetEnvironmentVariable("COREVIDEO_REWRITE_TRIAGE_FIXTURES") == "1")
        {
            File.WriteAllText(path, expected.ToJsonString(options).Replace("\r\n", "\n") + "\n", new UTF8Encoding(false));
        }

        Assert.True(File.Exists(path), $"{path} is missing. Regenerate with COREVIDEO_REWRITE_TRIAGE_FIXTURES=1.");
        var actual = JsonNode.Parse(File.ReadAllText(path));
        Assert.True(JsonNode.DeepEquals(actual, expected),
            "contracts/triage.fixtures.json is stale. Regenerate with COREVIDEO_REWRITE_TRIAGE_FIXTURES=1.");
    }
}
