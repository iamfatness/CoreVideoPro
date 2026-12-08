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

    /// <summary>#1383: the layer's content fitting, Preview monitor only. A Preview edit; the Take carries it to Program (the draft
    /// path, like every Preview canvas edit), so the Program monitor never offers it. Args are [sceneId, routeId, mode].</summary>
    public const string FitMenuText = "Fit ▸", LayerFitAction = "local.layer.fit";
    public static readonly IReadOnlyList<(string Label, string Mode)> FitModes =
        [("Fill", "fill"), ("Fit", "fit"), ("Fit + blur", "fit-blur"), ("Stretch", "stretch")];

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
        if (c.HitSource is { } hit) items.Add(SourceSubmenu(hit, c.IsProgram));
        items.Add(Submenu("Sources in this scene ▸", [.. c.SceneSources.Select(s => SourceSubmenu(s, c.IsProgram))], NoSourcesReason));
        return items;
    }

    private static GraphicsMenuItem LabelHide(GraphicsMenuItem item, string label) =>
        item.ActionId == "graphics.playOut" ? item with { Text = $"Hide {label} from Program" } : item;

    private static GraphicsMenuItem SourceSubmenu(SourceMenuContext source, bool isProgram)
    {
        var children = SourceMenuBuilder.BuildItems(source);
        if (!isProgram && source is { SceneId: { Length: > 0 } sceneId, RouteId: { Length: > 0 } routeId })
        {
            var current = source.FitMode is { Length: > 0 } mode ? mode : "fill";
            children = [.. children, new GraphicsMenuItem("", null, true, null, true),
                new(FitMenuText, null, true, null, false)
                {
                    Children = [.. FitModes.Select(f => new GraphicsMenuItem(f.Label, LayerFitAction, true, null, false)
                        { Args = [sceneId, routeId, f.Mode], IsChecked = string.Equals(current, f.Mode, StringComparison.Ordinal) })]
                }];
        }
        return new($"{source.Name} ▸", null, true, null, false) { Children = children };
    }

    private static GraphicsMenuItem Submenu(string text, IReadOnlyList<GraphicsMenuItem> children, string emptyReason) =>
        children.Count == 0 ? new(text, null, false, emptyReason, false) { Children = [] } : new(text, null, true, null, false) { Children = children };
}
