using System.Globalization;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Text the Studio graphics rail shows that is computed rather than fixed: time on air
/// (m:ss), the auto-hide countdown ("hides in Ns") and why the rail is greyed out. Pure, so the
/// rail's 1 Hz chip tick only re-renders strings (no relayout of the playlist).</summary>
public static class GraphicsRailText
{
    /// <summary>Time on air as m:ss from the shell-observed start, or "" when the shell never saw it on Program.</summary>
    public static string OnAir(DateTime? sinceUtc, DateTime nowUtc)
    {
        if (sinceUtc is not { } since) return "";
        var seconds = Math.Max(0L, (long)Math.Floor((nowUtc - since).TotalSeconds));
        return (seconds / 60).ToString(CultureInfo.InvariantCulture) + ":" + (seconds % 60).ToString("00", CultureInfo.InvariantCulture);
    }

    /// <summary>A chip's air clock: "held" for a held graphic (suspended or waiting; owner ruling, P2), else time on air.</summary>
    public static string AirTime(GraphicsStripItem item, DateTime nowUtc) => item.Held.Length > 0 ? GraphicsOperateWords.Held : OnAir(item.OnAirSinceUtc, nowUtc);

    /// <summary>"hides in Ns" for an armed auto-hide, rounded up so it never claims less time than is left; "" when none is armed.</summary>
    public static string HidesIn(DateTime? deadlineUtc, DateTime nowUtc)
    {
        if (deadlineUtc is not { } deadline) return "";
        var seconds = Math.Max(0L, (long)Math.Ceiling((deadline - nowUtc).TotalSeconds));
        return "hides in " + seconds.ToString(CultureInfo.InvariantCulture) + "s";
    }

    /// <summary>Why every rail control is disabled, or "" when the core is healthy (spec 6.1: the rail greys out while the core is reconnecting).</summary>
    public static string BlockedReason(bool recovering, bool stopped, int restartCount) =>
        stopped ? "Media core stopped. Start the engine to use graphics."
        : recovering ? $"Media core reconnecting (restart {restartCount.ToString(CultureInfo.InvariantCulture)}). Graphics controls return when it is back."
        : "";
}
