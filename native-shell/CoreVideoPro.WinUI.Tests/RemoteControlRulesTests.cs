using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Remote protocol v0 rules behind audio.strip.set, audio.monitor.source.set, input tally, framing and Q&amp;A,
/// and the #1469 meter fields.</summary>
public sealed class RemoteControlRulesTests
{
    private static IReadOnlyList<object?> Obj(string json) => [json];

    // ---- audio.strip.set ---------------------------------------------------------------------------

    [Fact]
    public void StripRequestIsAPartialUpdateWithCheckedRanges()
    {
        var change = RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"faderDb\":-3.5,\"mute\":true}"), out var error);
        Assert.Null(error);
        Assert.Equal(new AudioStripChange("p1", -3.5, true, null, null), change);

        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"faderDb\":30}"), out error));
        Assert.Equal("faderDb must be -24 to +24.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"pan\":-1.5}"), out error));
        Assert.Equal("pan must be -1 to 1.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"mute\":\"yes\"}"), out error));
        Assert.Equal("mute must be true or false.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"faderDb\":0}"), out error));
        Assert.Equal("sourceId is required.", error);
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\"}"), out error));
        Assert.StartsWith("Nothing to change", error);
    }

    [Theory]
    [InlineData("{\"sourceId\":\"p1\",\"solo\":true}")]
    [InlineData("{\"sourceId\":\"p1\",\"solo\":false,\"faderDb\":0}")]
    public void RemoteSoloIsRefusedWhole(string json)
    {
        // PR #1471 review: solo-in-place cuts Program and would drop the locked share audio; a remote A1 uses PFL.
        Assert.Null(RemoteControlRules.ParseStrip(Obj(json), out var error));
        Assert.StartsWith("solo is not available remotely", error);
    }

    [Theory]
    [InlineData(true, QaShowStep.UpdateOnAir)]
    [InlineData(false, QaShowStep.Show)]
    public void QaInUpdatesARowAlreadyOnProgram(bool onAir, QaShowStep step) => Assert.Equal(step, RemoteControlRules.QaShowStep(onAir));

    [Fact]
    public void StripMetersAtTheFloorAreNotMeasurements()
    {
        var mix = new ParticipantAudioMix { ParticipantId = "p1", OutputLevel = 0, GainDb = 0, NoiseSuppression = false, Status = "native-pcm",
            MeasuredPeakDbfs = -120, MeasuredRmsDbfs = -120 };
        var meter = RemoteControlRules.StripMeter(mix);
        Assert.Null(meter.PeakDbfs);
        Assert.Null(meter.RmsDbfs);
    }

    [Fact]
    public void AStalledFeedIsLoggedFirstThenAtMostEvery10Seconds()
    {
        var gate = new RemoteControlRules.FeedFailureLogGate();
        var t0 = DateTimeOffset.UnixEpoch;
        Assert.True(gate.ShouldLog(t0));
        Assert.False(gate.ShouldLog(t0.AddSeconds(3)));
        Assert.True(gate.ShouldLog(t0.AddSeconds(10)));
        gate.Reset();
        Assert.True(gate.ShouldLog(t0.AddSeconds(11)));
    }

    [Theory]
    [InlineData(-6.5, -6.5)]
    [InlineData(-120.0, null)]
    [InlineData(double.NaN, null)]
    public void MeterValuesAreMeasurementsOnlyWhenPrimed(double raw, double? expected) => Assert.Equal(expected, RemoteControlRules.PrimedDbfs(raw));

    [Fact]
    public void SourceScopeFramingOnlyReachesStoredRoutesInVisibleScenes()
    {
        var host = new SourceRoute { Id = "h", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 };
        var other = new SourceRoute { Id = "o", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2 };
        var stored = new Dictionary<string, IReadOnlyList<SourceRoute>>
        {
            ["interview"] = [host, other],
            ["panel"] = [new SourceRoute { Id = "p", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 }],
            ["multiview-solo-a"] = [new SourceRoute { Id = "s", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 1 }],
        };
        var hits = RemoteControlRules.SameSourceRoutes(stored, "slot:1").Select(h => h.SceneId + "/" + h.Route.Id).ToArray();
        Assert.Equal(["interview/h", "panel/p"], hits);
    }

    [Fact]
    public void TrimIsRefusedWholeBecauseThereIsOneGainStage()
    {
        Assert.Null(RemoteControlRules.ParseStrip(Obj("{\"sourceId\":\"p1\",\"faderDb\":0,\"trimDb\":3}"), out var error));
        Assert.Equal("trimDb is not available: the mixer has one gain stage (faderDb).", error);
    }

    [Fact]
    public void StripStateReportsFaderAndNullTrimAndLocksShareAudio()
    {
        var mix = new ParticipantAudioMix { ParticipantId = "p1", OutputLevel = 40, GainDb = 0, NoiseSuppression = false, Status = "native-pcm", ManualGainDb = -6, Pan = 0.25, Solo = true, Muted = true };
        Assert.Equal(new ControlAudioStripState("p1", "Lena", -6, true, true, 0.25, null, false), RemoteControlRules.Strip(mix, "Lena"));
        Assert.True(RemoteControlRules.IsLockedAudio("share:16778240"));
        Assert.False(RemoteControlRules.IsLockedAudio("16778240"));
    }

    // ---- #1469 -------------------------------------------------------------------------------------

    [Fact]
    public void MetersCarryTheCoresRmsAndPeakAndNullWhenNotMeasured()
    {
        var native = new NativeMediaCoreParticipantAudioChannel { ParticipantId = "p1", Status = "native-pcm", RmsDbfs = -21.5, PeakDbfs = -9.25 };
        var merged = CoreVideoPro.WinUI.ViewModels.StudioViewModel.MergeNativeAudioChannel(native, null, sourceMuted: false);
        var meter = RemoteControlRules.StripMeter(merged);
        Assert.Equal(-21.5, meter.RmsDbfs);
        Assert.Equal(-9.25, meter.PeakDbfs);
        Assert.Null(meter.LufsM);
        Assert.Null(meter.LufsS);
        Assert.Null(meter.TruePeakDbfs);

        var waiting = CoreVideoPro.WinUI.ViewModels.StudioViewModel.BuildWaitingForPcmAudioMixChannel("p2", null);
        var none = RemoteControlRules.StripMeter(waiting);
        Assert.Null(none.RmsDbfs);
        Assert.Null(none.PeakDbfs);
    }

    // ---- audio.monitor.source.set ------------------------------------------------------------------

    [Fact]
    public void MonitorSourceIsProgramAKnownBusOrRefused()
    {
        string[] buses = ["master", "mon", "aux-1", "aux-2"];
        Assert.Null(RemoteControlRules.ParseMonitorSource(Obj("{\"source\":\"pgm\"}"), buses, out var error));
        Assert.Null(error);
        Assert.Equal("aux-2", RemoteControlRules.ParseMonitorSource(["aux-2"], buses, out error));
        Assert.Null(RemoteControlRules.ParseMonitorSource(Obj("{\"source\":\"pfl:p1\"}"), buses, out error));
        Assert.StartsWith("pfl:<sourceId> is not available yet", error);
        Assert.Null(RemoteControlRules.ParseMonitorSource(["aux-9"], buses, out error));
        Assert.Equal("Unknown monitor source 'aux-9'.", error);
        Assert.Equal("pgm", RemoteControlRules.MonitorSource(null));
        Assert.Equal("aux-1", RemoteControlRules.MonitorSource("aux-1"));
    }

    [Theory]
    [InlineData(1.0, 0.0)]
    [InlineData(0.5, -6.0)]
    [InlineData(0.0, null)]
    public void MonitorVolumeIsDbOrNull(double volume, double? db) => Assert.Equal(db, RemoteControlRules.VolumeDb(volume));

    // ---- inputs ------------------------------------------------------------------------------------

    [Fact]
    public void TallyIsProgramBeforePreviewAndMatchesBareZoomIds()
    {
        var program = new HashSet<string> { "16778240", "capture:cam-1" };
        var preview = new HashSet<string> { "16778240", "16779264" };
        Assert.Equal(ControlTally.Program, RemoteControlRules.InputTally("zoom:16778240", program, preview));
        Assert.Equal(ControlTally.Preview, RemoteControlRules.InputTally("zoom:16779264", program, preview));
        Assert.Equal(ControlTally.Program, RemoteControlRules.InputTally("capture:cam-1", program, preview));
        Assert.Equal(ControlTally.None, RemoteControlRules.InputTally("media:clip", program, preview));
        Assert.Equal(ControlTally.None, RemoteControlRules.InputTally(null, program, preview));
    }

    [Fact]
    public void SlotIsAnObjectOrAScalarFrom1To16()
    {
        Assert.Equal(3, RemoteControlRules.ParseSlot(Obj("{\"slot\":3}"), out _));
        Assert.Equal(16, RemoteControlRules.ParseSlot([16L], out _));
        Assert.Null(RemoteControlRules.ParseSlot(Obj("{\"slot\":17}"), out var error));
        Assert.Equal("slot must be 1-16.", error);
        Assert.Null(RemoteControlRules.ParseSlot(Obj("{}"), out error));
    }

    // ---- framing -----------------------------------------------------------------------------------

    [Fact]
    public void FramingRequestChecksTheContractRanges()
    {
        var ok = RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"interview\",\"routeIndex\":1,\"scale\":1.4,\"offsetX\":0.1,\"offsetY\":-0.2,\"glideMs\":800,\"scope\":\"source\"}"), out var error);
        Assert.Null(error);
        Assert.Equal(new RouteFramingRequest("interview", 1, null, 1.4, 0.1, -0.2, 800, true), ok);
        Assert.False(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":1,\"offsetX\":0,\"offsetY\":0}"), out _)!.SourceScope);

        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":0.5,\"offsetX\":0,\"offsetY\":0}"), out error));
        Assert.Equal("scale must be 1 to 4.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":2,\"offsetX\":1.5,\"offsetY\":0}"), out error));
        Assert.Equal("offsetX and offsetY must be -1 to 1.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":2,\"offsetX\":0,\"offsetY\":0,\"glideMs\":4000}"), out error));
        Assert.Equal("glideMs must be 0-3000.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"scale\":2,\"offsetX\":0,\"offsetY\":0}"), out error));
        Assert.Equal("routeIndex (or routeId) is required.", error);
        Assert.Null(RemoteControlRules.ParseFraming(Obj("{\"sceneId\":\"s\",\"routeIndex\":0,\"scale\":2,\"offsetX\":0,\"offsetY\":0,\"scope\":\"show\"}"), out error));
        Assert.Equal("scope must be scene or source.", error);
    }

    [Fact]
    public void ApplyingFramingWritesTheRouteFieldsAndKeepsThemThroughNormalization()
    {
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2 };
        Assert.True(RemoteControlRules.ApplyFraming(route, 1.5, 0.25, -0.333));
        Assert.Equal((1.5, 0.25, -0.33), (route.SourceScale, route.SourceOffsetX, route.SourceOffsetY));
        Assert.True(route.SourceFramingModified);
        Assert.False(RemoteControlRules.ApplyFraming(route, 1.5, 0.25, -0.33)); // unchanged
        Assert.True(RemoteControlRules.ApplyFraming(route, 1, 0, 0));
        Assert.False(route.SourceFramingModified); // back to the default framing
    }

    [Fact]
    public void RoutesAreFoundByIndexOrIdAndMatchedBySource()
    {
        var a = new SourceRoute { Id = "a", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 3 };
        var b = new SourceRoute { Id = "b", Mode = SourceRouteMode.ActiveSpeaker };
        var routes = new[] { a, b };
        Assert.Same(b, RemoteControlRules.FindRoute(routes, new RouteFramingRequest("s", 1, null, 1, 0, 0, null, false)));
        Assert.Same(a, RemoteControlRules.FindRoute(routes, new RouteFramingRequest("s", null, "a", 1, 0, 0, null, false)));
        Assert.Null(RemoteControlRules.FindRoute(routes, new RouteFramingRequest("s", 5, null, 1, 0, 0, null, false)));
        Assert.Equal("slot:3", RemoteControlRules.RouteSourceKey(a));
        Assert.Null(RemoteControlRules.RouteSourceKey(b)); // follows a speaker: no fixed source
    }

    [Fact]
    public void RouteStateCarriesTheBoxFramingAndSource()
    {
        var route = new SourceRoute { Id = "r", Mode = SourceRouteMode.Fixed, ShowInputSlotNumber = 2, SourceScale = 1.5, SourceOffsetX = 0.1,
            CanvasRect = new NormalizedCanvasRect { X = 0.5, Y = 0, Width = 0.5, Height = 1 } };
        var state = RemoteControlRules.RouteState(1, route, RemoteControlRules.RouteSourceId(route, slot => slot == 2 ? "zoom:77" : null), 800);
        Assert.Equal(new ControlSceneRouteState(1, "r", "zoom:77", 0.5, 0, 0.5, 1, 1.5, 0.1, 0, 800), state);
        Assert.Equal("zoom:42", RemoteControlRules.RouteSourceId(new SourceRoute { Id = "f", Mode = SourceRouteMode.Fixed, ParticipantId = "42" }, _ => null));
        Assert.Equal("media:clip", RemoteControlRules.RouteSourceId(new SourceRoute { Id = "m", Mode = SourceRouteMode.Fixed, ParticipantId = "media:clip" }, _ => null));
        Assert.Null(RemoteControlRules.RouteSourceId(new SourceRoute { Id = "s", Mode = SourceRouteMode.ActiveSpeaker }, _ => null));
        Assert.Null(RemoteControlRules.RouteState(0, new SourceRoute { Id = "n" }, null, null).X);
    }

    // ---- Q&A ---------------------------------------------------------------------------------------

    private static GraphicsPlaylistRow QaRow(GraphicsQuestionQueue? queue = null, string onRow = "", string asker = "") => new()
    {
        Id = "qa", Kind = "title", Name = "Q&A question", Feed = GraphicsPlaylistRow.QuestionFeed, Questions = queue,
        Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal)
        {
            [GraphicsPlaylistEntry.NameVariable] = JsonSerializer.SerializeToElement(onRow),
            [GraphicsPlayoutService.AskerField] = JsonSerializer.SerializeToElement(asker),
        },
    };

    [Fact]
    public void LocalQueueQuestionsAreApprovedWithCurrentAndNext()
    {
        var (queue, _) = GraphicsQuestionQueue.Empty.Add([new("Ada", "First?"), new(null, "Second?"), new("Bo", "Third?")]);
        queue = queue.Advance().Queue; // pointer on q-1
        var state = RemoteControlRules.Qa(QaRow(queue), usesFeed: false, waiting: null);
        Assert.Equal(["q-1", "q-2", "q-3"], state.Items.Select(i => i.Id));
        Assert.All(state.Items, item => Assert.True(item.Approved));
        Assert.Equal("Ada", state.Items[0].Who);
        Assert.Equal("q-1", state.CurrentId);
        Assert.Equal("q-2", state.NextId);
        Assert.Equal(new ControlQaItem("q-1", "First?", "Ada", true), state.Current);
    }

    [Fact]
    public void AMukanaQuestionWaitsUnapprovedBesideTheRowsQuestion()
    {
        var waiting = GraphicsFeedQuestion.From("Is it live?", "Kim", "Oslo", "");
        var state = RemoteControlRules.Qa(QaRow(onRow: "Earlier question?", asker: "Lee"), usesFeed: true, waiting);
        Assert.Equal(2, state.Items.Count);
        Assert.Equal(new ControlQaItem(RemoteControlRules.RowQuestionId, "Earlier question?", "Lee", true), state.Items[0]);
        Assert.Equal(new ControlQaItem(RemoteControlRules.MukanaQuestionId, "Is it live?", "Kim", false), state.Items[1]);
        Assert.Equal(RemoteControlRules.RowQuestionId, state.CurrentId);
        Assert.Equal(state.Items[0], state.Current);
        Assert.Null(state.NextId);
        Assert.Equal(ControlQaState.Empty, RemoteControlRules.Qa(null, true, waiting));
    }

    [Fact]
    public void QuestionIdIsAnObjectOrAScalar()
    {
        Assert.Equal("q-3", RemoteControlRules.ParseQuestionId(Obj("{\"id\":\"q-3\"}"), true, out _));
        Assert.Equal("q-3", RemoteControlRules.ParseQuestionId(["q-3"], true, out _));
        Assert.Equal("", RemoteControlRules.ParseQuestionId([], false, out var error));
        Assert.Null(error);
        RemoteControlRules.ParseQuestionId([], true, out error);
        Assert.Equal("id is required.", error);
    }
}
