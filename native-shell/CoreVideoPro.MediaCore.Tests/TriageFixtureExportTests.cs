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
/// <see cref="SupportBundleBuilder"/>, so the macOS port (mac-shell TriageSummary.swift and
/// TriageAudioChain.swift) is held to Windows' actual lines.
/// THE VECTORS ARE HAND-BUILT from the emitter's key names and state vocabulary; none is captured from a
/// running core (only the sender fields come from a captured row, see below).
/// The raw JSON uses ONLY keys the Mac core publishes (native/src/core/CoreStateCapture.cpp); the Mac
/// test `c19-triage/vectors-use-only-mac-core-keys` checks every top-level key against that file.
/// <c>sourceSnapshot</c> and a top-level <c>warnings</c> are merged by the Windows shell and are NOT
/// in these vectors. Sender rows are fields of the captured Release-core rows in
/// mac-shell/Sources/CoreVideoProShell/ShellTestsC15StatusFixtures.swift (capturedRefusedGaveUp).
/// No vector carries a guest display name: Windows prints DisplayName in the recording queue and ISO
/// lines, the Mac deliberately never does (a Mac test pins that), so they can only agree without one.
/// Windows prints the ISO file path per stream; the Mac prints neither file name nor path (ISO files are named
/// after the guest), so per-stream ISO lines are not exported, only the "ISO recordings:" summary.
/// Only the lines the Mac ports are exported; <c>COREVIDEO_REWRITE_TRIAGE_FIXTURES=1</c> rewrites the file.
/// </summary>
public sealed class TriageFixtureExportTests
{
    /// <summary>Lines the Mac shell produces. Windows-only lines, and Video source / Output warnings
    /// (no Mac input), are not exported.</summary>
    private static readonly string[] PortedPrefixes =
    [
        "Runtime: ", "Media core restarts: ", "Media core snapshot: ", "Program scene: ",
        "Audio diagnostics: ", "Audio validat", "Audio validated", "Audio validation", "First audio block: ",
        "No blocking audio stage", "Full audio chain",
        "Audio capture: ", "Audio capture fault", "Audio stream fault", "Audio monitor fault",
        "Output destination ", "Output senders: ", "Output audio fault", "Recording ", "ISO recordings: ", "Latest crash: ",
    ];

    private const string ProgramLive = """
        {"sceneId":"scene-main","renderPlanId":"plan-7",
         "programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","frameNumber":4210,"health":"good","warnings":["layer 2 held"]},
         "audioMixSession":{"status":"ready","summary":"Mix ready.","mixedFrameCount":0,"masterLevel":0,"warnings":[],"participants":[]}}
        """;

    private const string AudioWarningLimiter = """
        {"sceneId":"scene-main","programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","health":"good","warnings":[]},
         "audioMixSession":{"status":"warning","summary":"Limiter active","limiterActive":true,"mixedFrameCount":900,"masterLevel":80,
           "monitorEnabled":true,"monitorStatus":"playing","monitorFramesPlayed":400,
           "warnings":["Limiter engaged on master","Audio underrun on zoom:p1"],
           "participants":[{"participantId":"zoom:p1","inputLevel":60,"outputLevel":70,"peakDbfs":-6,"muted":false,
             "noiseSuppression":true,"limiterActive":true,"status":"limiting"}]},
         "captureAudioSources":{"status":"ready","summary":"1 of 1 capture source paired with audio input; 1 streaming, 5000 PCM frames received.",
           "sourceCount":1,"pairedCount":1,"streamingCount":1,"captureFramesReceived":5000,"routedMasterFrames":4800,
           "routedStreamFrames":4800,"routedMonitorFrames":4800,"fallbackMonitorFrames":0,"monitorFramesPlayed":400,
           "sources":[{"captureDeviceId":"cap-1","sourceId":"capture:cap-1","captureStreaming":true,"captureFramesReceived":5000,
             "captureLastFrameAgeMs":20,"signalPresent":true}],"warnings":[]}}
        """;

    private const string AudioCaptureFault = """
        {"sceneId":"scene-main","programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","health":"good","warnings":[]},
         "audioMixSession":{"status":"ready","summary":"Mix ready.","monitorEnabled":true,"monitorFramesPlayed":0,"limiterActive":false,"warnings":[],"participants":[]},
         "captureAudioSources":{"status":"ready","sourceCount":2,"pairedCount":2,"streamingCount":2,
           "captureFramesReceived":5000,"routedMasterFrames":0,"routedStreamFrames":0,
           "routedMonitorFrames":0,"fallbackMonitorFrames":0,"monitorFramesPlayed":0,"sources":[],"warnings":[],
           "summary":"2 of 2 capture sources paired with audio input; 2 streaming, 5000 PCM frames received."}}
        """;

    private const string SenderFailed = """
        {"sceneId":"scene-main","programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","health":"good","warnings":[]},
         "audioMixSession":{"status":"ready","summary":"Mix ready.","warnings":[],"participants":[]},
         "outputSenderSession":{"status":"failed","activeSenderCount":0,"senders":[
           {"senderId":"rtmp:program","destination":"rtmp","status":"failed","framesSent":0,"audioFramesSent":0,"bitrateMbps":6,
            "warning":"Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
            "lifecycle":{"desiredActive":true,"error":"Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
              "finalized":false,"health":"failed","sessionId":"rtmp:program","state":"failed"}}]}}
        """;

    private const string RecordingIso = """
        {"sceneId":"scene-main","programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","health":"good","warnings":[]},
         "audioMixSession":{"status":"ready","summary":"Mix ready.","mixedFrameCount":900,"masterLevel":70,"warnings":[],"participants":[]},
         "captureAudioSources":{"status":"ready","summary":"s","sourceCount":1,"pairedCount":1,"streamingCount":1,"captureFramesReceived":5000,
           "routedMasterFrames":4800,"routedStreamFrames":4800,"routedMonitorFrames":0,"fallbackMonitorFrames":0,"monitorFramesPlayed":0,
           "sources":[{"captureDeviceId":"cap-1","captureStreaming":true,"captureFramesReceived":5000,"captureLastFrameAgeMs":20,"signalPresent":true}],"warnings":[]},
         "outputSenderSession":{"status":"live","activeSenderCount":1,"senders":[
           {"senderId":"rtmp:program","destination":"rtmp","status":"live","framesSent":600,"audioFramesSent":0,
            "lifecycle":{"desiredActive":true,"finalized":false,"health":"healthy","sessionId":"rtmp:program","state":"producing"}}]},
         "recording":{"sessionId":"rec-1","active":true,"status":"recording","writerStatus":"writing",
           "targetFolder":"/Users/producer/Movies/Show","filenamePrefix":"show","format":"mp4","quality":"high",
           "programPath":"/Users/producer/Movies/Show/Program.mp4",
           "lifecycle":{"desiredActive":true,"finalized":false,"health":"healthy","sessionId":"rec-1","state":"producing"},
           "proof":{"audioPacketsObserved":120,"audioPresent":true,"audioSampleCount":96000,"audioChannels":2,"audioSampleRate":48000},
           "streams":[
             {"kind":"program","path":"/Users/producer/Movies/Show/Program.mp4","status":"recording","framesWritten":600,
              "writeQueue":{"depth":8,"highWater":6,"queued":8,"dropped":2,"startupDropped":1,"droppedAudio":0,"oldestQueuedAgeMs":120,"highWaterBytes":4096}},
             {"kind":"iso","isoIndex":1,"sourceId":"zoom:pid-1","participantId":"pid-1","path":"/Users/producer/Movies/Show/ISO-01-Guest.mp4","status":"recording",
              "framesWritten":300,"hasAudio":true,"audioSamples":48000,"warning":"video track lost"}]}}
        """;

    private const string RecordingFinalizing = """
        {"sceneId":"scene-main","programFrame":{"sceneId":"scene-main","renderPlanId":"plan-7","health":"good","warnings":[]},
         "audioMixSession":{"status":"ready","summary":"Mix ready.","warnings":[],"participants":[]},
         "recording":{"sessionId":"rec-2","active":true,"status":"stopping","writerStatus":"finalizing",
           "targetFolder":"/Users/producer/Movies/Show","filenamePrefix":"show","format":"mp4","quality":"high",
           "programPath":"/Users/producer/Movies/Show/Program.mp4",
           "lifecycle":{"desiredActive":false,"finalized":false,"health":"unknown","sessionId":"rec-2","state":"finalizing"},
           "streams":[]}}
        """;

    private static JsonObject Vector(string name, string? snapshotJson, string label, string status, int restarts, int? crashExit = null, string? crashAt = null)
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
            CrashEvents = crashAt is null ? [] : [new MediaCoreCrashEvent { At = crashAt, ExitCode = crashExit, RestartCount = restarts }],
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
            ["runtime"] = new JsonObject
            {
                ["label"] = label, ["status"] = status, ["restartCount"] = restarts,
                ["latestCrashExit"] = crashExit, ["latestCrashAt"] = crashAt,
            },
            ["commonLines"] = lines,
        };
    }

    [Fact]
    public void TriageFixtures_MatchTheWindowsBuilder()
    {
        var expected = new JsonObject
        {
            ["note"] = "Generated from SupportBundleBuilder.BuildTriageLines by TriageFixtureExportTests; do not edit. The snapshot JSON is HAND-BUILT from the Mac core emitter's key names (native/src/core/CoreStateCapture.cpp), not captured from a running core.",
            ["portedPrefixes"] = new JsonArray(PortedPrefixes.Select(p => (JsonNode?)p).ToArray()),
            ["vectors"] = new JsonArray(
                Vector("idle-no-snapshot", null, "Native media core", "running", 0),
                Vector("program-live", ProgramLive, "Native media core", "running", 0),
                Vector("audio-warning-limiter", AudioWarningLimiter, "Native media core", "running", 0),
                Vector("audio-capture-fault", AudioCaptureFault, "Native media core", "recovering", 2),
                Vector("sender-failed", SenderFailed, "Native media core", "running", 0),
                Vector("recording-iso-faults", RecordingIso, "Native media core", "running", 1, 139, "2026-12-03T19:00:00.0000000Z"),
                Vector("recording-finalizing", RecordingFinalizing, "Native media core", "running", 0)),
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
