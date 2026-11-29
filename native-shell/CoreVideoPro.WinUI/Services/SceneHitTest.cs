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

    /// <summary>False for the Tiles wall, a generated tile route and the empty-scene placeholder.</summary>
    public static bool IsHittable(string routeId) =>
        !routeId.StartsWith("tiles:", StringComparison.Ordinal) && !routeId.StartsWith("empty:", StringComparison.Ordinal)
        && !routeId.Contains("-tile-", StringComparison.Ordinal);
}
