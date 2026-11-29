using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Which scene layer a point on a monitor lands on (P6 Task 12). The monitor is one composited surface, so the shell
/// hit-tests the scene's own layout. A Tiles wall (<c>tiles:</c> route) and its generated tile routes are composed natively and have
/// no shell geometry, so their members are never individually hit (owner ruling); a point over a wall hits nothing.</summary>
public static class SceneHitTest
{
    /// <summary>The highest-<c>ZIndex</c> visible route whose <c>CanvasRect</c> contains (<paramref name="nx"/>, <paramref name="ny"/>)
    /// (both 0..1 across the canvas), or null. Later routes win a ZIndex tie, as they draw later.</summary>
    public static SourceRoute? RouteAt(IReadOnlyList<SourceRoute> routes, double nx, double ny)
    {
        SourceRoute? best = null;
        foreach (var route in routes)
        {
            if (!route.Visible || route.CanvasRect is not { } r || !IsHittable(route.Id)) continue;
            if (nx < r.X || nx > r.X + r.Width || ny < r.Y || ny > r.Y + r.Height) continue;
            if (best is null || route.ZIndex >= best.ZIndex) best = route;
        }
        return best;
    }

    /// <summary>The canvas aspect every scene is composed at (all sources and outputs are 1080p, 16:9).</summary>
    public const double CanvasAspect = 16d / 9d;

    /// <summary>Maps a point normalised within a tile box of aspect <paramref name="tileAspect"/> (width / height) to a point on the
    /// canvas shown aspect-fit inside it, or null when the point is in a letterbox or pillarbox bar or the aspect is unknown. The
    /// box is not the picture: a Program tile that is not 16:9 shows bars, and a click there is not on any source.</summary>
    public static (double X, double Y)? ContentPoint(double nx, double ny, double tileAspect, double canvasAspect = CanvasAspect)
    {
        if (!(tileAspect > 0) || !(canvasAspect > 0) || !double.IsFinite(tileAspect) || !double.IsFinite(nx) || !double.IsFinite(ny)) return null;
        double w = 1, h = 1;
        if (tileAspect > canvasAspect) w = canvasAspect / tileAspect; else h = tileAspect / canvasAspect;
        double x0 = (1 - w) / 2, y0 = (1 - h) / 2;
        if (nx < x0 || nx > x0 + w || ny < y0 || ny > y0 + h) return null;
        return ((nx - x0) / w, (ny - y0) / h);
    }

    /// <summary>The one source route the point is unambiguously inside: null on a miss, or when several visible source rects contain
    /// it (a menu must not guess which layer was meant; Sources in this scene lists them all).</summary>
    public static SourceRoute? UniqueRouteAt(IReadOnlyList<SourceRoute> routes, double nx, double ny)
    {
        SourceRoute? found = null;
        foreach (var route in routes)
        {
            if (!route.Visible || route.CanvasRect is not { } r || !IsHittable(route.Id)) continue;
            if (nx < r.X || nx > r.X + r.Width || ny < r.Y || ny > r.Y + r.Height) continue;
            if (found is not null) return null;
            found = route;
        }
        return found;
    }

    /// <summary>False for the Tiles wall, a generated tile route and the empty-scene placeholder.</summary>
    public static bool IsHittable(string routeId) =>
        !routeId.StartsWith("tiles:", StringComparison.Ordinal) && !routeId.StartsWith("empty:", StringComparison.Ordinal)
        && !routeId.Contains("-tile-", StringComparison.Ordinal);
}
