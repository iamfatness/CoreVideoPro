using CoreVideoPro.Control;

namespace CoreVideoPro.WinUI.Services;

/// <summary>The state a Take transition choice reads and writes; the view-model implements it.</summary>
public interface ITakeTransitionHost
{
    string TakeTransitionMode { get; set; }
    int SmartMoveDurationMs { get; set; }
    /// <summary>The time of a Fade, Dip or Wipe (0-5000 ms, default 300). Remote protocol v0: a remote TD picks it
    /// (8/15/30/45 frames); the Studio picker shows it.</summary>
    int TransitionDurationMs { get; set; }
    string TakeTransitionLabel { get; }
    string CommandStatus { set; }
}

/// <summary>
/// The Take transition picker rules (#1421): five modes, and Smart move's own time (300, 500, 750 or 1000 ms,
/// default 500, kept for the session). Fade, Dip and Wipe use <see cref="ITakeTransitionHost.TransitionDurationMs"/>
/// (default 300 ms, 0-5000 ms: the core's accepted range); Cut is instant.
/// </summary>
public static class TakeTransitionChoice
{
    public const int FixedDurationMs = 300;
    public const int DefaultSmartMoveMs = 500;
    public const int MinDurationMs = 0;
    public const int MaxDurationMs = 5000;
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

    /// <summary>True for the names the picker knows; <see cref="Normalize"/> turns anything else into fade.</summary>
    public static bool IsKnown(string? mode) =>
        mode?.Trim().ToLowerInvariant() is "cut" or "fade" or "dip" or "wipe" or "smart-move";

    public static string Label(string? mode) => Normalize(mode) switch
    {
        "cut" => "Cut",
        "dip" => "Dip",
        "wipe" => "Wipe",
        "smart-move" => "Smart move",
        _ => "Fade"
    };

    /// <summary>The time the Take sends: the chosen time for Smart move, 300 ms for every other mode.</summary>
    public static int WireDurationMs(string? mode, int smartMoveMs) => WireDurationMs(mode, smartMoveMs, FixedDurationMs);

    /// <summary>The time the Take sends: Smart move's own time, else the Fade/Dip/Wipe time (Cut ignores it).</summary>
    public static int WireDurationMs(string? mode, int smartMoveMs, int transitionMs) =>
        Normalize(mode) == "smart-move" ? smartMoveMs : Math.Clamp(transitionMs, MinDurationMs, MaxDurationMs);

    /// <summary>The picker button's time text.</summary>
    public static string TransitionDuration(string? mode, int smartMoveMs) => TransitionDuration(mode, smartMoveMs, FixedDurationMs);

    public static string TransitionDuration(string? mode, int smartMoveMs, int transitionMs) =>
        Normalize(mode) == "cut" ? "Instant" : $"· {WireDurationMs(mode, smartMoveMs, transitionMs)} ms";

    /// <summary><c>state.transition</c>: the mode and the time a Take would use (0 for Cut).</summary>
    public static ControlTransitionState State(ITakeTransitionHost host)
    {
        var mode = Normalize(host.TakeTransitionMode);
        return new ControlTransitionState(mode, mode == "cut" ? 0 : WireDurationMs(mode, host.SmartMoveDurationMs, host.TransitionDurationMs));
    }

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

    /// <summary>transport.transition.set: positional [mode, durationMs?] or one JSON object {type, durationMs?}
    /// (remote protocol v0). Smart move takes 300/500/750/1000 ms; Fade, Dip and Wipe take 0-5000 ms; a time with
    /// Cut is accepted and ignored (Cut is instant). Refused whole: nothing changes.</summary>
    public static ControlInvokeResult ApplyControl(ITakeTransitionHost host, IReadOnlyList<object?> args)
    {
        string mode;
        int? ms = null;
        if (args.Count > 0 && args[0] is string first && first.TrimStart().StartsWith('{'))
        {
            if (!ControlRequestObject.TryParse(args, out var request, out var parseError))
                return ControlInvokeResult.Fail(parseError!);
            if (!request.TryString("type", out var type, out var typeError)) return ControlInvokeResult.Fail(typeError!);
            if (type is null) return ControlInvokeResult.Fail("type is required: cut, fade, dip, wipe or smart-move.");
            if (!request.TryInt("durationMs", out ms, out var msError))
                return ControlInvokeResult.Fail("Transition time must be a whole number of milliseconds (0-5000).");
            _ = msError;
            mode = type;
        }
        else
        {
            mode = args.Count > 0 && args[0] is string s ? s : string.Empty;
            if (args.Count > 1 && args[1] is not null)
            {
                ms = args[1] switch
                {
                    int i => i,
                    long l when l is >= int.MinValue and <= int.MaxValue => (int)l,
                    double d when d == Math.Floor(d) && Math.Abs(d) < int.MaxValue => (int)d,
                    System.Text.Json.JsonElement { ValueKind: System.Text.Json.JsonValueKind.Number } e when e.TryGetInt32(out var j) => j,
                    _ => int.MinValue
                };
                if (ms == int.MinValue)
                    return ControlInvokeResult.Fail(Normalize(mode) == "smart-move"
                        ? "Transition time must be 300, 500, 750 or 1000 ms."
                        : "Transition time must be a whole number of milliseconds (0-5000).");
            }
        }

        if (!IsKnown(mode)) return ControlInvokeResult.Fail("Transition must be cut, fade, dip, wipe or smart-move.");
        var normalized = Normalize(mode);
        if (ms is { } time)
        {
            if (normalized == "smart-move" && !SmartMoveTimes.Contains(time))
                return ControlInvokeResult.Fail("Transition time must be 300, 500, 750 or 1000 ms.");
            if (normalized != "smart-move" && time is < MinDurationMs or > MaxDurationMs)
                return ControlInvokeResult.Fail("Transition time must be 0-5000 ms.");
        }

        SetMode(host, normalized);
        if (ms is { } chosen)
        {
            if (normalized == "smart-move") host.SmartMoveDurationMs = chosen;
            else if (normalized != "cut") host.TransitionDurationMs = chosen;
        }
        return ControlInvokeResult.Success;
    }
}
