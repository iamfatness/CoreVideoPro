using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The state a Take transition choice reads and writes; the view-model implements it.</summary>
public interface ITakeTransitionHost
{
    string TakeTransitionMode { get; set; }
    int SmartMoveDurationMs { get; set; }
    string TakeTransitionLabel { get; }
    string CommandStatus { set; }
}

/// <summary>
/// The Take transition picker rules (#1421): five modes, and Smart move's own time (300, 500, 750 or 1000 ms,
/// default 500, kept for the session). Cut, Fade, Dip and Wipe keep the fixed 300 ms.
/// </summary>
public static class TakeTransitionChoice
{
    public const int FixedDurationMs = 300;
    public const int DefaultSmartMoveMs = 500;
    public static IReadOnlyList<int> SmartMoveTimes { get; } = [300, 500, 750, 1000];

    public static string Normalize(string? mode) =>
        mode?.Trim().ToLowerInvariant() switch
        {
            "cut" => "cut",
            "dip" => "dip",
            "wipe" => "wipe",
            "smart-move" => "smart-move",
            _ => "fade"
        };

    public static string Label(string? mode) => Normalize(mode) switch
    {
        "cut" => "Cut",
        "dip" => "Dip",
        "wipe" => "Wipe",
        "smart-move" => "Smart move",
        _ => "Fade"
    };

    /// <summary>The time the Take sends: the chosen time for Smart move, 300 ms for every other mode.</summary>
    public static int WireDurationMs(string? mode, int smartMoveMs) =>
        Normalize(mode) == "smart-move" ? smartMoveMs : FixedDurationMs;

    /// <summary>The picker button's time text.</summary>
    public static string TransitionDuration(string? mode, int smartMoveMs) =>
        Normalize(mode) == "cut" ? "Instant" : $"· {WireDurationMs(mode, smartMoveMs)} ms";

    public static void SetMode(ITakeTransitionHost host, string? mode)
    {
        host.TakeTransitionMode = Normalize(mode);
        host.CommandStatus = $"Take transition set to {host.TakeTransitionLabel}";
    }

    /// <summary>Sets Smart move's time; an unknown value is ignored with a status line. Returns whether it was set.</summary>
    public static bool SetTime(ITakeTransitionHost host, int? ms)
    {
        if (ms is not { } value || !SmartMoveTimes.Contains(value))
        {
            host.CommandStatus = "Transition time must be 300, 500, 750 or 1000 ms.";
            return false;
        }
        host.SmartMoveDurationMs = value;
        return true;
    }

    /// <summary>transport.transition.set [mode, durationMs?]. A time is accepted only with smart-move.</summary>
    public static ControlInvokeResult ApplyControl(ITakeTransitionHost host, IReadOnlyList<object?> args)
    {
        var mode = args.Count > 0 && args[0] is string s ? s : string.Empty;
        int? ms = null;
        if (args.Count > 1 && args[1] is not null)
        {
            ms = args[1] switch
            {
                int i => i,
                long l when l is >= int.MinValue and <= int.MaxValue => (int)l,
                double d when d == Math.Floor(d) && Math.Abs(d) < int.MaxValue => (int)d,
                System.Text.Json.JsonElement { ValueKind: System.Text.Json.JsonValueKind.Number } e when e.TryGetInt32(out var j) => j,
                _ => -1
            };
            if (Normalize(mode) != "smart-move")
                return ControlInvokeResult.Fail("Transition time applies to Smart move only.");
            if (!SmartMoveTimes.Contains(ms.Value))
                return ControlInvokeResult.Fail("Transition time must be 300, 500, 750 or 1000 ms.");
        }
        SetMode(host, mode);
        if (ms is { } time) host.SmartMoveDurationMs = time;
        return ControlInvokeResult.Success;
    }
}
