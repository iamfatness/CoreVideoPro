using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class EngineHostSpineRefreshTests
{
    private static readonly ZoomMediaSpinePayloadBuilder.BuildInput Input = new()
    {
        EngineRunning = true, StartCapture = true,
        ProgramSceneRoutes = [new("route", "fixed", "mix", "7")],
        StickyAudioParticipantIds = ["7"]
    };

    private static RawCaptureSnapshot Roster(string epoch, long generation, string capture = "4") => new()
    {
        MeetingState = "in_meeting", RosterEpoch = epoch, RosterRevision = 3, CaptureGeneration = capture,
        Participants = [new() { UserId = "7", DisplayName = "Guest", SourceGeneration = generation, VideoOn = true }]
    };

    [Fact]
    public void RefreshUsesOnlyTheAcceptedCaptureAndCurrentSourceIncarnation()
    {
        var intent = new EngineHostSpineIntent(Input, "a", 3, new Dictionary<string, long> { ["7"] = 1 });
        Assert.Null(EngineHostSpineRefresh.Accept(intent, null));
        Assert.Null(EngineHostSpineRefresh.Accept(intent, new() { MeetingState = "in-meeting", RosterEpoch = "a", RosterRevision = 2, CaptureGeneration = "4" }));
        var refresh = Assert.IsType<EngineHostSpineRefresh>(EngineHostSpineRefresh.Accept(intent,
            new() { MeetingState = "in-meeting", RosterEpoch = "a", RosterRevision = 3, CaptureGeneration = "4" }));
        var payload = Assert.IsType<Dictionary<string, object?>>(refresh.Build(Roster("a", 1)));
        Assert.Contains("captureRefresh", payload.Keys);
        Assert.DoesNotContain("startCapture", payload.Keys);
        Assert.DoesNotContain("multiview", payload.Keys);
        Assert.NotEmpty(Assert.IsType<List<Dictionary<string, object?>>>(payload["participants"]));
        var reused = Assert.IsType<Dictionary<string, object?>>(refresh.Build(Roster("a", 2)));
        Assert.Empty(Assert.IsType<List<Dictionary<string, object?>>>(reused["participants"]));
        Assert.Null(refresh.Build(Roster("b", 1)));
        Assert.Null(refresh.Build(Roster("a", 1, "5")));
    }

    [Fact]
    public void RefreshKeepsTheCurrentlyDirectedGuestAsASource()
    {
        // #1387: the refresh rebuilds against the CURRENT roster, so the follow spot's guest
        // is the one the core directs now, never the one captured with the intent.
        var input = Input with
        {
            ProgramSceneRoutes = [new("route", "fixed", "mix", "7"), new("follow", "active-speaker", "mix", null)],
            DirectedSpeakerId = "7"
        };
        var intent = new EngineHostSpineIntent(input, "a", 3, new Dictionary<string, long> { ["7"] = 1, ["8"] = 1 });
        var refresh = Assert.IsType<EngineHostSpineRefresh>(EngineHostSpineRefresh.Accept(intent,
            new() { MeetingState = "in-meeting", RosterEpoch = "a", RosterRevision = 3, CaptureGeneration = "4" }));
        var current = new RawCaptureSnapshot
        {
            MeetingState = "in_meeting", RosterEpoch = "a", RosterRevision = 3, CaptureGeneration = "4",
            ActiveSpeakerId = "8",
            Participants =
            [
                new() { UserId = "7", DisplayName = "Guest", SourceGeneration = 1, VideoOn = true },
                new() { UserId = "8", DisplayName = "Speaker", SourceGeneration = 1, VideoOn = true }
            ]
        };
        var payload = Assert.IsType<Dictionary<string, object?>>(refresh.Build(current));
        Assert.Equal(["7", "8"], Assert.IsAssignableFrom<IReadOnlyList<string>>(payload["sourceParticipantIds"]).ToArray());
    }
}
