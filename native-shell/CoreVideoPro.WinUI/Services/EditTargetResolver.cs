using System.Globalization;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P6: pure id resolution behind <c>edit://</c> links. No state, no UI; unit-tested in
/// <c>EditTargetResolverTests</c>.</summary>
public static class EditTargetResolver
{
    private const string InputPrefix = "input-";
    private const string ZoomPrefix = "zoom:";
    private const string MediaPrefix = "media:";
    public const int MaxSlot = 16;

    /// <summary>The Show Input slot an <c>edit://source/&lt;id&gt;</c> means: <c>input-&lt;n&gt;</c> is slot n when
    /// 1–16; otherwise the slot whose canonical source id equals <paramref name="id"/> (ordinal).</summary>
    public static int? SourceSlot(string id, IReadOnlyList<(int Slot, string? SourceId)> inputs)
    {
        if (id.StartsWith(InputPrefix, StringComparison.Ordinal)
            && int.TryParse(id.AsSpan(InputPrefix.Length), NumberStyles.None, CultureInfo.InvariantCulture, out var n)
            && n is >= 1 and <= MaxSlot)
            return n;
        foreach (var (slot, sourceId) in inputs)
            if (string.Equals(sourceId, id, StringComparison.Ordinal)) return slot;
        return null;
    }

    /// <summary>The audio channel an <c>edit://audio/&lt;id&gt;</c> means: an exact channel id first, then
    /// <c>zoom:&lt;pid&gt;</c> → <c>&lt;pid&gt;</c> when that channel exists.</summary>
    public static string? AudioChannel(string id, IReadOnlyList<string> channelIds)
    {
        foreach (var channel in channelIds)
            if (string.Equals(channel, id, StringComparison.Ordinal)) return channel;
        if (id.StartsWith(ZoomPrefix, StringComparison.Ordinal))
        {
            var pid = id[ZoomPrefix.Length..];
            foreach (var channel in channelIds)
                if (string.Equals(channel, pid, StringComparison.Ordinal)) return channel;
        }
        return null;
    }

    /// <summary>The source id a scene layer's Edit source… opens, or null when the layer follows a role,
    /// a spotlight or another live rule (there is no one source to edit).</summary>
    public static string? SourceIdForRoute(SourceRoute route, Func<int, string?> slotSourceId)
    {
        if (!string.IsNullOrEmpty(route.ProductionRoleId)) return null;
        if (route.Mode == SourceRouteMode.CaptureDevice)
            return string.IsNullOrEmpty(route.CaptureDeviceId) ? null : ShowInputRosterService.CaptureSourceId(route.CaptureDeviceId);
        if (route.Mode != SourceRouteMode.Fixed) return null;
        if (route.ShowInputSlotNumber is { } n) return slotSourceId(n) ?? $"{InputPrefix}{n}";
        if (route.ParticipantId is { Length: > 0 } pid)
            return pid.StartsWith(MediaPrefix, StringComparison.Ordinal) ? pid : ShowInputRosterService.ZoomSourceId(pid);
        return null;
    }
}
