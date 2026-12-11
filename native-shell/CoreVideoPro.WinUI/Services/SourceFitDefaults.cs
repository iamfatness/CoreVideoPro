using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1383 (owner ruling 2026-12-07): a media clip or image layer whose natural aspect differs from its box defaults to
/// <c>fit-blur</c> ("Fit + blur": the whole source sharp and centred over a blurred, zoomed copy of itself) instead of the
/// route default <c>fill</c>, which cropped a 9:16 phone clip to forehead-to-nose. Matching aspect is left alone (all four
/// modes draw the same pixels then). A layer whose fit the operator chose (<see cref="SourceRoute.FitModeExplicit"/>) or
/// whose framing was touched (<see cref="SourceRoute.SourceFramingModified"/>: a persisted non-default fit, zoom or pan) is
/// never changed. When the aspect is unknown the rule waits and applies the first time it is known. Pure; the Studio runs it
/// on the Preview-editable routes only, so a scene on Program changes only through Take.
/// </summary>
public static class SourceFitDefaults
{
    /// <summary>Relative aspect difference below which a source "matches" its box (a 1920x1088 decode in a 16:9 box).</summary>
    public const double AspectTolerance = 0.02;

    /// <summary>Every scene is composed at 16:9 (all outputs are 1080p).</summary>
    public const double CanvasWidth = 1920, CanvasHeight = 1080;

    /// <summary>A layer that shows a media asset (clip or still) directly: <c>media:&lt;asset&gt;</c>, not a drawn graphic.</summary>
    public static bool IsMediaRoute(SourceRoute route) =>
        route.Graphic is null && route.Mode == SourceRouteMode.Fixed &&
        route.ParticipantId is { } id && id.StartsWith("media:", StringComparison.Ordinal);

    /// <summary>True when the source aspect differs from the box aspect by more than <see cref="AspectTolerance"/>.</summary>
    public static bool AspectDiffers(double sourceAspect, double boxAspect) =>
        double.IsFinite(sourceAspect) && double.IsFinite(boxAspect) && sourceAspect > 0 && boxAspect > 0 &&
        Math.Abs(sourceAspect / boxAspect - 1) > AspectTolerance;

    /// <summary>Applies the rule to one route given its source's natural size (null when unknown). Returns true when it
    /// switched the route to <c>fit-blur</c>. The caller decides which routes are media layers (a Show Input slot may hold
    /// media), so this checks only the explicit-choice guards, the size and the aspect.</summary>
    public static bool Apply(SourceRoute route, int? naturalWidth, int? naturalHeight)
    {
        if (route.FitModeExplicit || route.SourceFramingModified || route.Graphic is not null) return false;
        if (naturalWidth is not > 0 || naturalHeight is not > 0) return false;
        var rect = route.CanvasRect;
        var boxWidth = (rect?.Width ?? 1) * CanvasWidth;
        var boxHeight = (rect?.Height ?? 1) * CanvasHeight;
        if (!(boxWidth > 0) || !(boxHeight > 0)) return false;
        if (!AspectDiffers((double)naturalWidth.Value / naturalHeight.Value, boxWidth / boxHeight)) return false;
        route.FitMode = SourceRouteVisualDefaults.FitBlurMode;
        // Without this, route normalization resets an unmodified route's fit to the "fill" default.
        route.SourceFramingModified = true;
        return true;
    }

    /// <summary>Applies the rule to every route <paramref name="naturalSize"/> resolves to a media source (null for anything
    /// that is not media, or whose size is unknown yet). Returns how many routes changed.</summary>
    public static int ApplyAll(IEnumerable<SourceRoute> routes, Func<SourceRoute, (int? Width, int? Height)?> naturalSize)
    {
        var changed = 0;
        foreach (var route in routes)
        {
            if (route.Graphic is not null || naturalSize(route) is not { } size) continue;
            if (Apply(route, size.Width, size.Height)) changed++;
        }
        return changed;
    }
}
