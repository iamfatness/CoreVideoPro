using System.Net;
using System.Text.Json.Nodes;
using CoreVideoPro.Control;
using CoreVideoPro.Control.Http;
using CoreVideoPro.Control.Osc;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>#1424 Task 5: the four <c>ohg.gfx.*</c> feed actions are static, parameterless registry actions, so HTTP, OSC and
/// Companion reach the shell surface without any show engine.</summary>
public sealed class OhgGfxStaticActionTests
{
    private static readonly string[] Ids =
    {
        "ohg.gfx.question.in", "ohg.gfx.question.out", "ohg.gfx.headline.in", "ohg.gfx.headline.out",
    };

    [Fact]
    public void StaticCatalog_ContainsTheFourFeedActions()
    {
        foreach (var id in Ids)
        {
            Assert.True(ControlCatalog.StaticOnly.Contains(id), id);
            Assert.True(ControlCatalog.StaticOnly.TryBind(id, Array.Empty<object?>(), out _, out var error), $"{id}: {error}");
        }
    }

    [Fact]
    public async Task Http_InvokeQuestionIn_ReachesSurface()
    {
        var surface = new FakeControlSurface();
        var response = await new HttpControlRouter(surface).HandleAsync(
            "POST", "/invoke", "{\"action\":\"ohg.gfx.question.in\",\"args\":[]}");
        Assert.Equal(200, response.Status);
        Assert.Single(surface.Invocations);
        Assert.Equal("ohg.gfx.question.in", surface.Invocations[0].ActionId);
    }

    [Fact]
    public async Task Osc_QuestionIn_FromLan_IsNotRefused()
    {
        var surface = new FakeControlSurface();
        var router = new OscControlRouter(surface, catalog: ControlCatalog.StaticOnly);
        var result = await router.RouteAsync(
            new OscMessage("/cvp/ohg/gfx/question/in"), new IPEndPoint(IPAddress.Parse("192.168.1.20"), 5000));
        Assert.NotNull(result);
        Assert.True(result!.Ok, result.Error);
        Assert.Single(surface.Invocations);
        Assert.Equal("ohg.gfx.question.in", surface.Invocations[0].ActionId);
    }

    [Fact]
    public void PlatformRows_FeedActionsBlockedOnGfx()
    {
        var root = JsonNode.Parse(File.ReadAllText(RepoPaths.Contract("control.platforms.json")))!.AsObject();
        var rows = root["actions"]!.AsArray().Select(n => n!.AsObject()).ToList();
        foreach (var id in Ids)
        {
            var row = Assert.Single(rows, r => r["id"]!.GetValue<string>() == id);
            Assert.Equal("blocked", row["mac"]!.GetValue<string>());
            Assert.Equal("GFX", row["blockedOn"]!.GetValue<string>());
        }
    }
}
