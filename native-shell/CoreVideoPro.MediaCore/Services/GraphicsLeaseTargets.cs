using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Fourth review of #1500: the graphics actions outside the switcher lease (overlay play in/out/update, scoreboard, clocks) are
/// switcher calls after all when their TARGET drives the switcher: a Tile names row or plate (names on people in the shot), a scene-tied
/// row or instance (it enters and exits with cuts), a slot group (the Tile names plates move as one), a Tile. Only CVP can resolve a rowId
/// or instanceId, so CVP decides at dispatch (<c>IControlLeaseTargets</c>). Unknown targets are left to the action's own refusal.</summary>
public static class GraphicsLeaseTargets
{
    /// <summary>A row whose graphic drives the switcher: Tile names, the Tile names slot, or any scene ties.</summary>
    public static bool DrivesSwitcher(GraphicsPlaylistRow? row) =>
        row is not null && (row.Kind == GraphicsPlaylistRow.TileNames || row.Slot == GraphicsSlots.TileNames || row.SceneTies is not null);

    /// <summary>An instance whose graphic drives the switcher: scene-scoped or tied, in a slot group, a Tile, or from such a row.</summary>
    public static bool DrivesSwitcher(NativeGraphicsInstance? instance, GraphicsPlaylistRow? row) =>
        DrivesSwitcher(row) || instance is not null &&
        (instance.Scope == "scene" || instance.SceneIds.Count > 0 || instance.ExceptSceneIds.Count > 0 || instance.FollowScene ||
         instance.SlotGroup.Length > 0 || instance.Tile is not null);

    /// <summary>True when this call (an action the lease does not cover in itself) hits a target that drives the switcher.</summary>
    /// <param name="programInstanceIds">The instances on Program (and held), for graphics.playOutAll.</param>
    public static bool CallDrivesSwitcher(string actionId, IReadOnlyList<object?> args, IReadOnlyList<GraphicsPlaylistRow> playlist,
        IReadOnlyList<NativeGraphicsInstance> instances, IEnumerable<string> programInstanceIds, Func<string, GraphicsPlaylistRow?> rowOf)
    {
        GraphicsPlaylistRow? Row(string id) => playlist.FirstOrDefault(r => r.Id == id);
        bool Instance(string id) => id.Length > 0 && DrivesSwitcher(instances.FirstOrDefault(i => i.InstanceId == id), rowOf(id));
        switch (actionId)
        {
            case "graphics.playIn":
            case "graphics.row.toggle":
            case "graphics.graphic.toggle":
            case "graphics.row.update":
            case "graphics.scoreboard.set":
            case "graphics.playlist.clock":
            case "graphics.playlist.clock.sync":
                return DrivesSwitcher(Row(Text(args, 0)));
            case "graphics.playOut":
            {
                var instanceId = Text(args, 2).Length > 0 ? Text(args, 2) : Text(args, 0).StartsWith(GraphicsPlayoutService.InstancePrefix, StringComparison.Ordinal) ? Text(args, 0) : "";
                return instanceId.Length > 0 ? Instance(instanceId) : DrivesSwitcher(Row(Text(args, 0)));
            }
            case "graphics.lowerThird.toggle":
            case "graphics.lowerThird.set":
                return playlist.Any(r => r.Kind == GraphicsPlaylistRow.Guest && DrivesSwitcher(r));
            case "qa.in":
            case "qa.next":
            case "qa.out":
            case "qa.approve":
            case "ohg.gfx.question.in":
            case "ohg.gfx.question.out":
                return playlist.Any(r => r.Feed == GraphicsPlaylistRow.QuestionFeed && DrivesSwitcher(r));
            case "ohg.gfx.headline.in":
            case "ohg.gfx.headline.out":
                return playlist.Any(r => r.Feed == GraphicsPlaylistRow.HeadlineFeed && DrivesSwitcher(r));
            case "graphics.playOutAll":
                // Covered while a Tile names plate (or any switcher-driving graphic) is up: hiding it changes the shot.
                return programInstanceIds.Any(Instance);
            case "graphics.instance.update":
            case "graphics.clock.control":
                return Instance(RequestInstanceId(args));
            default:
                return false;
        }
    }

    /// <summary>graphics.show.next: the surface knows which rows the next step hides and shows; covered when any of them drives the
    /// switcher.</summary>
    public static bool AnyDrivesSwitcher(IEnumerable<string> rowIds, IReadOnlyList<GraphicsPlaylistRow> playlist) =>
        rowIds.Any(id => DrivesSwitcher(playlist.FirstOrDefault(r => r.Id == id)));

    private static string Text(IReadOnlyList<object?> args, int index) => index < args.Count && args[index] is string s ? s.Trim() : "";

    private static string RequestInstanceId(IReadOnlyList<object?> args)
    {
        try
        {
            using var doc = JsonDocument.Parse(Text(args, 0));
            return doc.RootElement.ValueKind == JsonValueKind.Object && doc.RootElement.TryGetProperty("instanceId", out var id) &&
                   id.ValueKind == JsonValueKind.String ? id.GetString() ?? "" : "";
        }
        catch (JsonException)
        {
            return "";
        }
    }
}
