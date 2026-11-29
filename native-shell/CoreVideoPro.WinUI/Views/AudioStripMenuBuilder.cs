using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Views;

/// <summary>What the audio strip menu needs to know about one channel, as plain data (P6 Task 13). <paramref name="Buses"/> is the
/// channel's matrix row, one entry per bus; empty when the channel has no matrix row.</summary>
public sealed record AudioStripMenuContext(string ChannelId, bool Muted, bool Solo, IReadOnlyList<(string BusId, string Label, bool Routed)> Buses);

/// <summary>Builds the menu of an audio strip: Edit processing…, Mute, Solo, Route ▸. Pure data. Mute and Solo change the mix that
/// feeds Program (a mute silences the channel on every bus it is routed to; solo restricts the whole mix to soloed channels,
/// AudioDsp.h), so their labels say "(Program audio)", as do the Route items for the Program buses (master, pgm-l, pgm-r); ContextMenuSafety machine-checks all three. Edit processing… reveals the channel on the Audio tab in place.</summary>
internal static class AudioStripMenuBuilder
{
    public const string Mute = "local.audio.mute", Solo = "local.audio.solo", Route = "local.audio.route";
    public const string NoBuses = "No buses";

    public static IReadOnlyList<GraphicsMenuItem> BuildItems(AudioStripMenuContext c)
    {
        var id = new object?[] { c.ChannelId };
        var route = c.Buses.Count == 0
            ? new GraphicsMenuItem("Route ▸", null, false, NoBuses, false)
            : new GraphicsMenuItem("Route ▸", null, true, null, false)
            {
                Children = [.. c.Buses.Select(b => new GraphicsMenuItem(ContextMenuSafety.ProgramAudioBusIds.Contains(b.BusId) ? $"{b.Label} {ContextMenuSafety.ProgramAudioSuffix}" : b.Label, Route, true, null, false)
                    { Args = [c.ChannelId, b.BusId, !b.Routed], IsChecked = b.Routed })],
            };
        return
        [
            new("Edit processing…", ContextMenuDispatcher.EditOpen, true, null, false) { Args = [ContextMenuDispatcher.Link(EditTargetKind.Audio, c.ChannelId)] },
            new("Mute (Program audio)", Mute, true, null, false) { Args = id, IsChecked = c.Muted },
            new("Solo (Program audio)", Solo, true, null, false) { Args = id, IsChecked = c.Solo },
            route,
        ];
    }
}
