using System.Text.Json;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Http;
using Xunit;

namespace CoreVideoPro.Control.Tests;

public sealed class HttpControlRouterTests
{
    [Fact]
    public async Task AutoDiagnosticIsAdditiveAndPreservesThePublishedDecision()
    {
        var surface = new FakeControlSurface { State = ControlState.Empty with
        {
            AutomationOn = true,
            AutomationDiagnostic = new ControlAutomationDiagnostic
            {
                Sequence = 42, LastAction = "Holding Program: Take is not ready",
                RecommendationSceneId = "panel", CanTake = false,
                Bindings = [new(0, "guest-a", "zoom:guest-a")]
            }
        }};
        var response = await new HttpControlRouter(surface).HandleAsync("GET", "/state", null);
        using var document = JsonDocument.Parse(response.Body);
        Assert.True(document.RootElement.GetProperty("automationOn").GetBoolean());
        var diagnostic = document.RootElement.GetProperty("automationDiagnostic");
        Assert.Equal(42, diagnostic.GetProperty("sequence").GetInt64());
        Assert.Equal("panel", diagnostic.GetProperty("recommendationSceneId").GetString());
        Assert.False(diagnostic.GetProperty("canTake").GetBoolean());
        Assert.Equal("zoom:guest-a", diagnostic.GetProperty("bindings")[0].GetProperty("sourceId").GetString());
    }

    [Fact]
    public async Task NativeObservationFieldsAreAdditiveInHttpState()
    {
        var surface = new FakeControlSurface { State = new ControlState
        {
            ActiveSceneId = "desired", NativeActiveSceneId = "native",
            NativePreviewSceneId = "queued", NativeLowerThirdPhase = "building-in",
            NativeLowerThirdVisible = true, NativeProgramFrameCount = 80
        }};
        var response = await new HttpControlRouter(surface).HandleAsync("GET", "/state", null);
        using var doc = JsonDocument.Parse(response.Body);
        Assert.Equal("desired", doc.RootElement.GetProperty("activeSceneId").GetString());
        Assert.Equal("native", doc.RootElement.GetProperty("nativeActiveSceneId").GetString());
        Assert.Equal("queued", doc.RootElement.GetProperty("nativePreviewSceneId").GetString());
        Assert.Equal("building-in", doc.RootElement.GetProperty("nativeLowerThirdPhase").GetString());
        Assert.True(doc.RootElement.GetProperty("nativeLowerThirdVisible").GetBoolean());
        Assert.Equal(80, doc.RootElement.GetProperty("nativeProgramFrameCount").GetInt32());
    }

    [Fact]
    public async Task TallyNodeCarriesLinkStatusAndTheStatusLastSentToThePage()
    {
        var surface = new FakeControlSurface { State = ControlState.Empty with
        {
            Tally = new ControlTallyState(true, "sending", "no-meeting", 3, 120, [1685], [2201], [1685, 2201])
        }};
        var response = await new HttpControlRouter(surface).HandleAsync("GET", "/state", null);
        using var doc = JsonDocument.Parse(response.Body);
        var tally = doc.RootElement.GetProperty("tally");
        Assert.Equal("sending", tally.GetProperty("status").GetString());
        Assert.Equal("no-meeting", tally.GetProperty("sentStatus").GetString());
        Assert.Equal(1685, tally.GetProperty("program")[0].GetInt32());
        Assert.Equal("off", ControlTallyState.Off.SentStatus);
    }

    [Fact]
    public async Task AlertsNodeCarriesMemoryLevelFreeCommitAndProgramSourcesNotDrawing()
    {
        var surface = new FakeControlSurface { State = ControlState.Empty with
        {
            Alerts = new ControlAlertsState("critical", 978, [new("zoom:7", "Ana Silva", "preparation-failed")])
        }};
        var response = await new HttpControlRouter(surface).HandleAsync("GET", "/state", null);
        using var doc = JsonDocument.Parse(response.Body);
        var alerts = doc.RootElement.GetProperty("alerts");
        Assert.Equal("critical", alerts.GetProperty("memoryLevel").GetString());
        Assert.Equal(978, alerts.GetProperty("commitAvailableMb").GetInt32());
        var source = alerts.GetProperty("programSourcesNotDrawing")[0];
        Assert.Equal("zoom:7", source.GetProperty("sourceId").GetString());
        Assert.Equal("Ana Silva", source.GetProperty("name").GetString());
        Assert.Equal("preparation-failed", source.GetProperty("reason").GetString());
        Assert.Empty(ControlAlertsState.None.ProgramSourcesNotDrawing);
    }

    [Fact]
    public async Task PerformanceNodeCarriesTheFooterStripForRemotePages()
    {
        var surface = new FakeControlSurface { State = ControlState.Empty with
        {
            Performance = new ControlPerformanceState(
                new ControlRenderPerformance(15.1, 16.7, 2, "error"),
                new ControlCpuPerformance(14, 71, "ok"),
                new ControlGpuPerformance(31, 3277, 24_576, "ok"),
                new ControlMemoryPerformance(1024, 65_536, "error"),
                "warning")
        }};
        var response = await new HttpControlRouter(surface).HandleAsync("GET", "/state", null);
        using var doc = JsonDocument.Parse(response.Body);
        var performance = doc.RootElement.GetProperty("performance");
        Assert.Equal(15.1, performance.GetProperty("render").GetProperty("p95Ms").GetDouble());
        Assert.Equal(16.7, performance.GetProperty("render").GetProperty("budgetMs").GetDouble());
        Assert.Equal(2, performance.GetProperty("render").GetProperty("deadlineMisses").GetInt32());
        Assert.Equal("error", performance.GetProperty("render").GetProperty("level").GetString());
        Assert.Equal(71, performance.GetProperty("cpu").GetProperty("systemPercent").GetDouble());
        Assert.Equal(24_576, performance.GetProperty("gpu").GetProperty("totalMb").GetDouble());
        Assert.Equal(1024, performance.GetProperty("memory").GetProperty("freeMb").GetDouble());
        Assert.Equal("warning", performance.GetProperty("droppedLevel").GetString());

        using var empty = JsonDocument.Parse((await new HttpControlRouter(new FakeControlSurface()).HandleAsync("GET", "/state", null)).Body);
        Assert.Equal("unknown", empty.RootElement.GetProperty("performance").GetProperty("render").GetProperty("level").GetString());
        Assert.Equal(JsonValueKind.Null, empty.RootElement.GetProperty("performance").GetProperty("gpu").GetProperty("percent").ValueKind);
    }

    [Fact]
    public async Task Get_Manifest_ReturnsTheActionContract()
    {
        var router = new HttpControlRouter(new FakeControlSurface());
        var response = await router.HandleAsync("GET", "/manifest", null);

        Assert.Equal(200, response.Status);
        Assert.Contains("transport.take", response.Body);
        Assert.Contains("transport.ftb.toggle", response.Body);
        Assert.Contains("transport.ftb.set", response.Body);
        Assert.Contains("scene.cueWithRoutes", response.Body);
        Assert.Contains("scene.route.set", response.Body);
        Assert.DoesNotContain("automation.magic", response.Body);
        Assert.DoesNotContain("automation.toggle", response.Body);
        Assert.DoesNotContain("automation.autoTake.set", response.Body);
        Assert.Contains("/cvp/transport/take", response.Body);
    }

    [Fact]
    public async Task Get_State_ReturnsCamelCaseState()
    {
        var surface = new FakeControlSurface
        {
            State = ControlState.Empty with
            {
                Recording = true,
                ProgramBlackout = true,
                ActiveSceneId = "interview",
                ZoomAudioMode = "perGuestIso",
                ProgramTruePeakDbfs = -8.5,
                AudioSources = [new ControlAudioSourceState("zoom:p-1", "Host", 82, -6.2, -18.4, false, "native-pcm")]
            }
        };
        var router = new HttpControlRouter(surface);

        var response = await router.HandleAsync("GET", "/state", null);

        Assert.Equal(200, response.Status);
        using var doc = JsonDocument.Parse(response.Body);
        Assert.True(doc.RootElement.GetProperty("recording").GetBoolean());
        Assert.True(doc.RootElement.GetProperty("programBlackout").GetBoolean());
        Assert.Equal("interview", doc.RootElement.GetProperty("activeSceneId").GetString());
        Assert.Equal("perGuestIso", doc.RootElement.GetProperty("zoomAudioMode").GetString());
        Assert.Equal(-8.5, doc.RootElement.GetProperty("programTruePeakDbfs").GetDouble());
        var source = Assert.Single(doc.RootElement.GetProperty("audioSources").EnumerateArray());
        Assert.Equal("zoom:p-1", source.GetProperty("sourceId").GetString());
        Assert.Equal(-6.2, source.GetProperty("peakDbfs").GetDouble());
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public async Task FadeToBlackSetRoutesBooleanIntentAndReportsNativeFailure(bool enabled)
    {
        var surface = new FakeControlSurface { Handler = (_, _) => ControlInvokeResult.Fail("core offline") };
        var response = await new HttpControlRouter(surface).HandleAsync("POST", "/invoke",
            JsonSerializer.Serialize(new { action = "transport.ftb.set", args = new[] { enabled } }));
        var invocation = Assert.Single(surface.Invocations);
        Assert.Equal("transport.ftb.set", invocation.ActionId);
        Assert.Equal(enabled, invocation.Args[0]);
        Assert.Contains("core offline", response.Body);
        using var json = JsonDocument.Parse(response.Body);
        Assert.False(json.RootElement.GetProperty("ok").GetBoolean());
    }

    [Fact]
    public async Task Post_Invoke_BindsArgsAndInvokesTheSurface()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface);

        var response = await router.HandleAsync("POST", "/invoke", "{\"action\":\"input.assign\",\"args\":[3,\"zoom:p-1\"]}");

        Assert.Equal(200, response.Status);
        Assert.Contains("\"ok\":true", response.Body);
        var (actionId, args) = Assert.Single(surface.Invocations);
        Assert.Equal("input.assign", actionId);
        Assert.Equal(3, args[0]);
        Assert.Equal("zoom:p-1", args[1]);
    }

    [Fact]
    public async Task Post_Invoke_ReportsPreviewSceneWhenTheSurfaceAppliedOne()
    {
        var surface = new FakeControlSurface
        {
            Handler = (_, _) => ControlInvokeResult.AppliedPreview("interview")
        };
        var router = new HttpControlRouter(surface);

        var response = await router.HandleAsync("POST", "/invoke",
            """{"action":"scene.cueWithRoutes","args":["interview","{\"ohg-host\":1}"]}""");

        Assert.Equal(200, response.Status);
        using var doc = JsonDocument.Parse(response.Body);
        Assert.True(doc.RootElement.GetProperty("ok").GetBoolean());
        Assert.Equal("interview", doc.RootElement.GetProperty("previewSceneId").GetString());
    }

    [Fact]
    public async Task Post_Invoke_ReturnsDataForReadActions()
    {
        var surface = new FakeControlSurface
        {
            Handler = (_, _) => ControlInvokeResult.WithData("""{"onProgram":[{"instanceId":"playlist-title"}]}""")
        };
        var router = new HttpControlRouter(surface);

        var response = await router.HandleAsync("POST", "/invoke", """{"action":"graphics.strip"}""");

        Assert.Equal(200, response.Status);
        using var doc = JsonDocument.Parse(response.Body);
        Assert.True(doc.RootElement.GetProperty("ok").GetBoolean());
        Assert.Equal("playlist-title", doc.RootElement.GetProperty("data").GetProperty("onProgram")[0].GetProperty("instanceId").GetString());
        Assert.Equal(("graphics.strip", 0), (surface.Invocations.Single().ActionId, surface.Invocations.Single().Args.Count));
    }

    [Fact]
    public async Task Post_Invoke_RejectsUnknownAndMalformed()
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface);

        Assert.Equal(400, (await router.HandleAsync("POST", "/invoke", "{\"action\":\"bogus\"}")).Status);
        Assert.Equal(400, (await router.HandleAsync("POST", "/invoke", "not json")).Status);
        Assert.Equal(400, (await router.HandleAsync("POST", "/invoke", "{\"args\":[1]}")).Status);   // missing action
        Assert.Equal(400, (await router.HandleAsync("POST", "/invoke", "{\"action\":\"scene.select\"}")).Status);  // missing required arg
        Assert.Empty(surface.Invocations);
    }

    [Fact]
    public async Task Post_Invoke_Returns422WhenSurfaceFails()
    {
        var surface = new FakeControlSurface { Handler = (_, _) => ControlInvokeResult.Fail("slot out of range") };
        var router = new HttpControlRouter(surface);

        var response = await router.HandleAsync("POST", "/invoke", "{\"action\":\"input.name\",\"args\":[99,\"x\"]}");
        Assert.Equal(422, response.Status);
        Assert.Contains("slot out of range", response.Body);
    }

    [Theory]
    [InlineData("automation.magic")]
    [InlineData("automation.toggle")]
    [InlineData("automation.autoTake.set")]
    public async Task LegacySceneAutomationCannotBeInvokedBySavedRemoteButtons(string action)
    {
        var surface = new FakeControlSurface();
        var router = new HttpControlRouter(surface);
        var body = JsonSerializer.Serialize(new { action, args = new object[] { true } });
        Assert.Equal(400, (await router.HandleAsync("POST", "/invoke", body)).Status);
        Assert.Empty(surface.Invocations);
    }

    [Fact]
    public async Task UnknownRoute_Returns404()
    {
        var router = new HttpControlRouter(new FakeControlSurface());
        Assert.Equal(404, (await router.HandleAsync("GET", "/nope", null)).Status);
    }
}
