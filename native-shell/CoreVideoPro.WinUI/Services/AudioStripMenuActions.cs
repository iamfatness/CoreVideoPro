using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The audio strip menu's context and local handlers (P6 Task 13). Mute and Solo are the strip buttons' own commands;
/// Route toggles one matrix cell through <see cref="AudioRoutingMatrixViewModel.SetRouted"/>, which keeps the isolated-bus rule.</summary>
internal static class AudioStripMenuActions
{
    private static AudioRoutingSourceRowViewModel? MatrixRow(StudioViewModel studio, string channelId) =>
        studio.AudioRoutingMatrix.Rows.FirstOrDefault(r => EditTargetResolver.AudioChannel(r.SourceId, [channelId]) is not null);

    public static AudioStripMenuContext ContextFor(StudioViewModel studio, string channelId)
    {
        var row = studio.AudioParticipantRows.FirstOrDefault(r => string.Equals(r.Id, channelId, StringComparison.Ordinal));
        var matrixRow = MatrixRow(studio, channelId);
        return new(channelId, row?.Muted ?? false, row?.IsSolo ?? false,
            matrixRow is null ? [] : [.. matrixRow.Cells.Select(c => (c.Bus.Id, c.Bus.Label, c.IsRouted))]);
    }

    public static IReadOnlyDictionary<string, Func<IReadOnlyList<object?>, Task>> Handlers(StudioViewModel studio) =>
        new Dictionary<string, Func<IReadOnlyList<object?>, Task>>
        {
            [AudioStripMenuBuilder.Mute] = args => { if (args is [string id]) studio.ToggleMixerMute(id); return Task.CompletedTask; },
            [AudioStripMenuBuilder.Solo] = args => { if (args is [string id]) studio.ToggleMixerSolo(id); return Task.CompletedTask; },
            [AudioStripMenuBuilder.Route] = args =>
            {
                if (args is [string id, string bus, bool routed]
                    && (MatrixRow(studio, id) is not { } row || !studio.AudioRoutingMatrix.SetRouted(row.SourceId, bus, routed)))
                    studio.CommandStatus = "That route is not available for this channel.";
                return Task.CompletedTask;
            },
        };

    /// <summary>Fills <paramref name="flyout"/> for <paramref name="channelId"/> on its Opening.</summary>
    public static void Render(StudioViewModel? studio, XamlRoot? root, MenuFlyout flyout, string? channelId, object? focusOrigin)
    {
        if (studio is null || channelId is not { Length: > 0 }) { flyout.Items.Clear(); return; }
        ContextMenuRenderer.Render(flyout, AudioStripMenuBuilder.BuildItems(ContextFor(studio, channelId)),
            item => ContextMenuDispatcher.InvokeAsync(studio, root, item, Handlers(studio), focusOrigin: focusOrigin),
            message => studio.CommandStatus = message);
    }
}
