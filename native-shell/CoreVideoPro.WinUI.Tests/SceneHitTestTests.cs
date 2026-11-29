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

    [Fact]
    public void LetterboxedTileBarsAreNotContentAndContentIsRemapped()
    {
        // A 16:9 canvas in a 16:6 tile is pillarboxed: the picture is the middle 2/3 of the width.
        double tileAspect = 16d / 6d;
        Assert.Null(SceneHitTest.ContentPoint(.1, .5, tileAspect));
        Assert.Null(SceneHitTest.ContentPoint(.95, .5, tileAspect));
        var centre = SceneHitTest.ContentPoint(.5, .5, tileAspect)!.Value;
        Assert.Equal(.5, centre.X, 6); Assert.Equal(.5, centre.Y, 6);
        var edge = SceneHitTest.ContentPoint(.5 + (2d / 3) / 4, .5, tileAspect)!.Value; // 3/4 across the picture
        Assert.Equal(.75, edge.X, 6);
        // A 16:12 tile is letterboxed: bars above and below.
        Assert.Null(SceneHitTest.ContentPoint(.5, .05, 16d / 12d));
        Assert.Null(SceneHitTest.ContentPoint(.5, .95, 16d / 12d));
        Assert.Equal(.5, SceneHitTest.ContentPoint(.5, .5, 16d / 12d)!.Value.Y, 6);
        // An exactly 16:9 tile maps 1:1; an unknown aspect names nothing.
        Assert.Equal(.3, SceneHitTest.ContentPoint(.3, .7, 16d / 9d)!.Value.X, 6);
        Assert.Null(SceneHitTest.ContentPoint(.5, .5, 0));
    }

    [Fact]
    public void PointInThePillarboxBarOrInsideTheRightSourceOnly()
    {
        var left = Route("left", 0, 0, .5, 1, 0); var right = Route("right", .5, 0, .5, 1, 1);
        double aspect = 16d / 6d;
        SourceRoute? At(double x, double y) =>
            SceneHitTest.ContentPoint(x, y, aspect) is { } c ? SceneHitTest.UniqueRouteAt([left, right], c.X, c.Y) : null;
        Assert.Null(At(.05, .5));
        Assert.Equal("left", At(.5 - .1, .5)?.Id);
        Assert.Equal("right", At(.5 + .1, .5)?.Id);
        double tall = 16d / 12d;
        Assert.Null(SceneHitTest.ContentPoint(.3, .02, tall));
        Assert.Equal("left", SceneHitTest.UniqueRouteAt([left, right], SceneHitTest.ContentPoint(.3, .5, tall)!.Value.X, .5)?.Id);
    }

    [Fact]
    public void OverlappingSourcesAreNotGuessed()
    {
        var back = Route("back", 0, 0, 1, 1, 0); var pip = Route("pip", .6, .6, .3, .3, 1);
        Assert.Null(SceneHitTest.UniqueRouteAt([back, pip], .7, .7));
        Assert.Equal("back", SceneHitTest.UniqueRouteAt([back, pip], .1, .1)?.Id);
        Assert.Equal("pip", SceneHitTest.RouteAt([back, pip], .7, .7)?.Id);
    }
}
