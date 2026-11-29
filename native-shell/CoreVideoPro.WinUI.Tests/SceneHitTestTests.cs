using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>P6 Task 12: which scene layer a monitor right-click landed on.</summary>
public sealed class SceneHitTestTests
{
    private static SourceRoute Route(string id, double x, double y, double w, double h, int z, bool visible = true) =>
        new() { Id = id, ZIndex = z, Visible = visible, CanvasRect = new() { X = x, Y = y, Width = w, Height = h } };

    [Fact]
    public void SceneHitTestTakesTheTopmostVisibleRouteAndSkipsTheWall()
    {
        var routes = new[]
        {
            Route("back", 0, 0, 1, 1, 0), Route("front", .5, .5, .4, .4, 2), Route("mid", .4, .4, .5, .5, 1),
            Route("hidden", .5, .5, .4, .4, 9, visible: false), Route("tiles:scene-a", 0, 0, 1, 1, 10), Route("scene-a-tile-3", 0, 0, 1, 1, 11),
            new SourceRoute { Id = "norect", ZIndex = 12 },
        };
        Assert.Equal("front", SceneHitTest.RouteAt(routes, .6, .6)?.Id);
        Assert.Equal("mid", SceneHitTest.RouteAt(routes, .45, .45)?.Id);
        Assert.Equal("back", SceneHitTest.RouteAt(routes, .1, .1)?.Id);
    }

    [Fact]
    public void SceneHitTestMissReturnsNull()
    {
        Assert.Null(SceneHitTest.RouteAt([Route("a", .1, .1, .2, .2, 0)], .9, .9));
        Assert.Null(SceneHitTest.RouteAt([Route("tiles:x", 0, 0, 1, 1, 0)], .5, .5));
        Assert.Null(SceneHitTest.RouteAt([], .5, .5));
    }
}
