using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Studio-level context menus shared by the Studio wall and its pop-out window (P6 Task 10).</summary>
internal static class StudioMenus
{
    /// <summary>Fills the tile's flyout. A <c>source</c> tile gets <see cref="MultiviewTileMenuBuilder"/>'s menu; <c>pgm</c> / <c>pvw</c>
    /// tiles get <see cref="MonitorMenuBuilder"/>'s (Task 12). <paramref name="beforeEdit"/> runs before an Edit… jump (the pop-out brings the main
    /// window forward, because the jump lands there).</summary>
    public static void OnMultiviewTileMenu(StudioViewModel studio, XamlRoot? root, TileContextMenuEventArgs e, Action? beforeEdit = null)
    {
        var tile = e.Tile;
        var origin = e.Flyout.Target; // the tile button: Back after an Edit... jump refocuses it
        if (tile.Role is "pgm" or "pvw")
        {
            var program = tile.Role == "pgm";
            ContextMenuRenderer.Render(e.Flyout, MonitorMenuBuilder.BuildItems(MonitorMenuActions.ContextFor(studio, program, e.PointInTile, e.TileAspect)), async item =>
            {
                if (ContextMenuDispatcher.RouteOf(item.ActionId) == ContextMenuRoute.Edit) beforeEdit?.Invoke();
                await ContextMenuDispatcher.InvokeAsync(studio, root, item, MonitorMenuActions.Handlers(studio, root), focusOrigin: origin);
            }, message => studio.CommandStatus = message);
            return;
        }
        if (tile.Role != "source") { e.Flyout.Items.Clear(); return; }
        var slot = tile.Slot + 1;
        var input = studio.ShowInputEditors.FirstOrDefault(i => i.SlotNumber == slot);
        var context = SourceMenuActions.WithTileNames(studio, input is not null
            ? SourceMenuActions.ContextFor(studio, input) with { SourceId = MultiviewTileMenuBuilder.SourceIdFor(tile) }
            : new SourceMenuContext(MultiviewTileMenuBuilder.SourceIdFor(tile), tile.Label, slot, false, false, false, false, null));
        // An empty tile (no source) keeps its slot for Rename etc., but Edit source... and Send to Preview are disabled (no made-up id).
        ContextMenuRenderer.Render(e.Flyout, MultiviewTileMenuBuilder.BuildItems(context), async item =>
        {
            if (ContextMenuDispatcher.RouteOf(item.ActionId) == ContextMenuRoute.Edit) beforeEdit?.Invoke();
            var handlers = SourceMenuActions.Handlers(studio, root, n => n == slot ? input : null);
            await ContextMenuDispatcher.InvokeAsync(studio, root, item, handlers, focusOrigin: origin);
        }, message => studio.CommandStatus = message);
    }
}
