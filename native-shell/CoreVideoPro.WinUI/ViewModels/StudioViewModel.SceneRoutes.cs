using CoreVideoPro.WinUI.Services;

namespace CoreVideoPro.WinUI.ViewModels;

/// <summary>
/// Scene route editing for the control API's <c>scene.cue</c> with <c>routes</c>. It edits the SAME
/// preview working routes the canvas editor edits (<c>GetPreviewEditableRoutes</c>, the S2b draft, so
/// a scene live on PROGRAM is untouched until Take/Update) and republishes through the SAME path
/// (<c>SyncPreviewCanvasLayers</c> + <c>PublishPreviewCompositionState</c> +
/// <c>SchedulePreviewRoutingRefresh</c> + <c>SyncLiveSceneEditIfNeeded</c>). The per-route rewrite
/// itself lives in <see cref="SceneRouteSlotWriter"/>, pure and unit-tested. Moved here from the
/// retired OHG partial (#1424).
/// </summary>
public sealed partial class StudioViewModel
{
    /// <summary>Route ids stored on a scene, without cueing it. False when the scene is unknown.</summary>
    internal bool TryGetSceneRouteIds(string sceneId, out IReadOnlyList<string> routeIds)
    {
        if (string.IsNullOrEmpty(sceneId) ||
            !Scenes.Any(scene => string.Equals(scene.Id, sceneId, StringComparison.Ordinal)))
        {
            routeIds = Array.Empty<string>();
            return false;
        }

        routeIds = GetMutableRoutes(sceneId).Select(route => route.Id).ToList();
        return true;
    }

    /// <summary>
    /// Point the named PREVIEW routes at Show Input slots. Semantics :
    /// <list type="bullet">
    /// <item>a route id present with a slot ⇒ that route carries Show Input <c>slot</c>;</item>
    /// <item>a route id present with <c>null</c> ⇒ that route carries NOTHING
    /// (<c>SourceRouteMode.None</c>) — an explicitly empty box;</item>
    /// <item>a route id ABSENT from the dictionary is left exactly as it was — "not this look's
    /// business" (which is why an EMPTY dictionary rewrites nothing at all).</item>
    /// </list>
    /// Returns the requested route ids that the preview scene does not contain, so the caller can
    /// report a partly-wired look rather than applying it silently.
    /// <para>MUST be called on the UI thread — it mutates bound collections and raises
    /// PropertyChanged.</para>
    /// </summary>
    internal IReadOnlyList<string> SetPreviewRouteSlots(IReadOnlyDictionary<string, int?> routeSlots)
    {
        if (routeSlots is null || routeSlots.Count == 0)
        {
            return System.Array.Empty<string>();
        }

        var routes = GetPreviewEditableRoutes();
        var missing = new List<string>();
        var changed = false;

        foreach (var (routeId, slot) in routeSlots)
        {
            var route = routes.FirstOrDefault(candidate => string.Equals(candidate.Id, routeId, StringComparison.Ordinal));
            if (route is null)
            {
                missing.Add(routeId);
                continue;
            }

            // The roster slot is resolved HERE (not at publish time) so an unassigned slot still
            // clears the route's previous source — publish-time resolution returns early on an
            // unassigned slot and would leave the last guest on air.
            var resolvedSlot = slot is { } slotNumber
                ? ShowInputs.FirstOrDefault(candidate => candidate.SlotNumber == slotNumber)
                : null;
            SceneRouteSlotWriter.ApplySlotToRoute(route, slot, resolvedSlot);
            changed = true;
        }

        if (!changed)
        {
            return missing;
        }

        // Exactly the republish the canvas editor does after a layer edit (AddSourceLayer /
        // AddOverlayLayer): resolve slot -> concrete source for the preview bus, refresh the
        // canvas layer view models IN PLACE, and let the coalesced routing refresh carry it to
        // the core. Never a frame-rate rebuild of a bound collection.
        SyncPreviewCanvasLayers(routes);
        PublishPreviewCompositionState(PreviewScene, routes.Select(ResolveRouteFromShowInput).ToList());
        SchedulePreviewRoutingRefresh();
        SyncLiveSceneEditIfNeeded(PreviewSceneId);
        return missing;
    }
}
