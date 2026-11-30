namespace CoreVideoPro.WinUI.Views;

/// <summary>The program safety rule for every context menu (P6 Task 7): no item changes Program unless its label says so.
/// An item whose action can change Program video or graphics must start with one of <see cref="ProgramLabels"/>. Tests run
/// <see cref="Violations"/> over every menu builder.</summary>
internal static class ContextMenuSafety
{
    /// <summary>Action ids that can change Program.</summary>
    public static readonly IReadOnlySet<string> ProgramChangingIds = new HashSet<string>(StringComparer.Ordinal)
    {
        "transport.take", "transport.ftb.toggle", "graphics.playIn", "graphics.playOut", "graphics.row.toggle", "graphics.row.update",
        "graphics.palette.updateOnAir", "graphics.layout.take", "local.scene.take",
        // A plate on air leaves (or returns) with its own exit: Hide tile name / Show tile name, labelled as such.
        "graphics.tileNames.person.set",
    };

    /// <summary>The only labels a Program-changing item may start with.</summary>
    public static readonly IReadOnlyList<string> ProgramLabels = ["Take", "Cue and Take", "Fade to black", "Show", "Hide", "Update", "Update on air"];

    /// <summary>Audio Program honesty: Mute and Solo change the mix that feeds Program, and routing a channel to a Program bus does too.</summary>
    public const string ProgramAudioSuffix = "(Program audio)";
    public static readonly IReadOnlySet<string> ProgramAudioBusIds = new HashSet<string>(StringComparer.Ordinal) { "master", "pgm-l", "pgm-r" };

    private static bool ChangesProgramAudio(GraphicsMenuItem item) => item.ActionId switch
    {
        "local.audio.mute" or "local.audio.solo" => true,
        "local.audio.route" => item.Args is [_, string bus, ..] && ProgramAudioBusIds.Contains(bus),
        _ => false,
    };

    /// <summary>The text of every item (recursively, submenus included) whose action can change Program but whose label does not say so.</summary>
    public static IEnumerable<string> Violations(IEnumerable<GraphicsMenuItem> items)
    {
        foreach (var item in items)
        {
            if (item.ActionId is { } id && ProgramChangingIds.Contains(id) && !ProgramLabels.Any(l => item.Text.StartsWith(l, StringComparison.Ordinal)))
                yield return item.Text;
            if (ChangesProgramAudio(item) && !item.Text.Contains(ProgramAudioSuffix, StringComparison.Ordinal))
                yield return item.Text;
            if (item.Children is { } children)
                foreach (var child in Violations(children)) yield return child;
        }
    }
}
