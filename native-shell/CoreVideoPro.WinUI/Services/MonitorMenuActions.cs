using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The Program / Preview monitor menu's context and handlers (P6 Task 12). Take, Fade to black and the on-air Hide / Update
/// are the labelled Program changes and run through the operator path; everything else (Edit current scene…, the source items) leaves
/// Program alone. The routes the pointer is hit-tested against are the monitor scene's, with canvas rects filled the way the scene
/// thumbnails fill them (<see cref="SceneCanvasLayoutService.EnsureCanvasRects"/>).</summary>
internal static class MonitorMenuActions
{
    public static MonitorMenuContext ContextFor(StudioViewModel studio, bool isProgram, Windows.Foundation.Point? pointInTile, double tileAspect = 0)
    {
        var scene = isProgram ? studio.ProgramScene : studio.PreviewScene;
        var routes = (isProgram ? studio.ProgramSceneRoutes : studio.PreviewSceneRoutes).Select(r => r.Clone()).ToList();
        SceneCanvasLayoutService.EnsureCanvasRects(routes, scene.Layout);
        var playout = studio.GraphicsPlayout;
        var onAir = studio.GraphicsStrip.OnProgram.Select(item =>
        {
            var row = item.RowId.Length > 0 ? playout.Row(item.RowId) : null;
            return (item.InstanceId, item.Label, ChipItems: GraphicsRowMenuBuilder.BuildChipItems(row, GraphicsOnAirStripControl.IsDirty(playout, item), item.AutoOutArmed,
                item.InstanceId, inRail: false, designId: row is null ? null : studio.GraphicsDesignForRow(row)?.DesignId));
        }).ToList();
        var sources = routes.Where(IsSourceRoute).OrderBy(r => r.ZIndex).Select(r => SourceContext(studio, r, scene.Id)).ToList();
        SourceMenuContext? hit = null;
        if (pointInTile is { } p && SceneHitTest.ContentPoint(p.X, p.Y, tileAspect) is { } content
            && SceneHitTest.UniqueRouteAt(routes.Where(IsSourceRoute).ToList(), content.X, content.Y) is { } route) hit = SourceContext(studio, route, scene.Id);
        return new MonitorMenuContext(isProgram, scene.Id, studio.ProgramBlackout, studio.CanTake, onAir, hit, sources);
    }

    /// <summary>A layer that is a source: not a drawn graphic, not the Tiles wall, a generated tile or the empty-scene placeholder.</summary>
    private static bool IsSourceRoute(SourceRoute route) => route.Graphic is null && route.Visible && SceneHitTest.IsHittable(route.Id);

    private static SourceMenuContext SourceContext(StudioViewModel studio, SourceRoute route, string sceneId)
    {
        var input = route.ShowInputSlotNumber is { } slot ? studio.ShowInputEditors.FirstOrDefault(i => i.SlotNumber == slot) : null;
        if (input is not null) return SourceMenuActions.ContextFor(studio, input, sceneId, route.Id);
        var id = route.ParticipantId is { Length: > 0 } p ? p : route.CaptureDeviceId is { Length: > 0 } d ? d : route.Id;
        var name = route.DisplayName.Length > 0 ? route.DisplayName : id;
        return new SourceMenuContext(id, name, route.ShowInputSlotNumber, false, false, false, false, null, sceneId, route.Id,
            string.Equals(sceneId, studio.ActiveSceneId, StringComparison.Ordinal));
    }

    public static IReadOnlyDictionary<string, Func<IReadOnlyList<object?>, Task>> Handlers(StudioViewModel studio, XamlRoot? root)
    {
        var table = new Dictionary<string, Func<IReadOnlyList<object?>, Task>>(StringComparer.Ordinal);
        foreach (var pair in SourceMenuActions.Handlers(studio, root, n => studio.ShowInputEditors.FirstOrDefault(i => i.SlotNumber == n))) table[pair.Key] = pair.Value;
        table[GraphicsRowMenuBuilder.EditDesign] = args => { if (args is [string rowId, ..]) studio.OpenGraphicInDesign(rowId); return Task.CompletedTask; };
        table[GraphicsRowMenuBuilder.StopAutoHide] = args => { if (args is [string instanceId, ..]) studio.GraphicsPlayout.StopAutoHide(instanceId); return Task.CompletedTask; };
        return table;
    }
}
