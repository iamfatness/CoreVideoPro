using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the Program / Preview monitor menu needs, as plain data (P6 Task 12). <paramref name="OnAir"/> carries one entry per
/// graphic on Program with its chip items (<c>GraphicsRowMenuBuilder.BuildChipItems</c>). <paramref name="HitSource"/> is the source
/// under the pointer, null on a miss or from the keyboard; <paramref name="SceneSources"/> is every source of the scene, so the
/// keyboard reaches what the pointer could.</summary>
public sealed record MonitorMenuContext(bool IsProgram, string SceneId, bool Blackout, bool CanTake,
    IReadOnlyList<(string InstanceId, string Label, IReadOnlyList<GraphicsMenuItem> ChipItems)> OnAir,
    SourceMenuContext? HitSource, IReadOnlyList<SourceMenuContext> SceneSources);

/// <summary>Builds the Program and Preview monitor menu: Take, Fade to black, Edit current scene…, Graphics on Program ▸, the source under
/// the pointer and Sources in this scene ▸. Pure data. Take, Fade to black and Hide / Update inside Graphics on air are the Program
/// changes and say so; Edit current scene… cues the scene to Preview for the Scene Builder, never Program. Snapshot is omitted by
/// ruling: no still-capture path exists in the shell or the core (backlog: "Program snapshot").</summary>
internal static class MonitorMenuBuilder
{
    /// <summary>The submenu lists Program's graphics on BOTH monitors, so it says Program and each Hide names what it hides.</summary>
    public const string GraphicsOnProgramText = "Graphics on Program ▸";
    public const string TakeUnavailableReason = "Take unavailable", NothingOnAirReason = "Nothing on air", NoSourcesReason = "No sources";

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(MonitorMenuContext c)
    {
        var items = new List<GraphicsMenuItem>
        {
            c.CanTake ? new("Take", "transport.take", true, null, false) : new("Take", "transport.take", false, TakeUnavailableReason, false),
            new("Fade to black", "transport.ftb.toggle", true, null, false) { IsChecked = c.Blackout },
            new("Edit current scene…", ContextMenuDispatcher.EditOpen, true, null, false)
                { Args = [ContextMenuDispatcher.Link(EditTargetKind.Scene, c.SceneId)] },
            Submenu(GraphicsOnProgramText, [.. c.OnAir.Select(a => new GraphicsMenuItem($"{a.Label} ▸", null, true, null, false) { Children = [.. a.ChipItems.Select(i => LabelHide(i, a.Label))] })], NothingOnAirReason),
            new("", null, true, null, true),
        };
        if (c.HitSource is { } hit) items.Add(SourceSubmenu(hit));
        items.Add(Submenu("Sources in this scene ▸", [.. c.SceneSources.Select(SourceSubmenu)], NoSourcesReason));
        return items;
    }

    private static GraphicsMenuItem LabelHide(GraphicsMenuItem item, string label) =>
        item.ActionId == "graphics.playOut" ? item with { Text = $"Hide {label} from Program" } : item;

    private static GraphicsMenuItem SourceSubmenu(SourceMenuContext source) =>
        new($"{source.Name} ▸", null, true, null, false) { Children = SourceMenuBuilder.BuildItems(source) };

    private static GraphicsMenuItem Submenu(string text, IReadOnlyList<GraphicsMenuItem> children, string emptyReason) =>
        children.Count == 0 ? new(text, null, false, emptyReason, false) { Children = [] } : new(text, null, true, null, false) { Children = children };
}
