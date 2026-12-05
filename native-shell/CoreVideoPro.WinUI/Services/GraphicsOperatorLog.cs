using CoreVideoPro.Control;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>Owner defect 2026-12-02 (coordinator ruling 3): one short launch.log line per graphics show / hide / step press and per Tile names
/// tie change, so a later diagnosis never has to rebuild them from file timestamps. Pure formatting; the callers write the line. Never per frame.</summary>
public static class GraphicsOperatorLog
{
    /// <summary>The press verbs logged: Show, Hide, the row toggle (F-key, rail, Companion), Clear all, and the Ctrl+Space step.</summary>
    private static string? Verb(string actionId, IReadOnlyList<object?> args) => actionId switch
    {
        "graphics.playIn" => "show",
        "graphics.playOut" => "hide",
        "graphics.playOutAll" => "hide-all",
        "graphics.row.toggle" or "graphics.graphic.toggle" => args.Count > 2 && args[2] is string { Length: > 0 } direction ? "toggle-" + direction : "toggle",
        GraphicsHotkeyRouter.ShowNextAction => "step",
        _ => null,
    };

    /// <summary>True for the show / hide / step presses <see cref="Press"/> logs (a cheap check before the caller resolves the row).</summary>
    public static bool IsPress(string actionId) => Verb(actionId, []) is not null;

    /// <summary>The press line, or null when <paramref name="actionId"/> is not a show / hide / step press. <paramref name="rowId"/> is the row
    /// the press names ("" for Clear all and the step, which name none), <paramref name="kind"/> its kind, <paramref name="programSceneId"/>
    /// the scene on Program when it ran.</summary>
    public static string? Press(string actionId, IReadOnlyList<object?> args, string rowId, string? kind, string? programSceneId, ControlInvokeResult result)
    {
        if (Verb(actionId, args) is not { } verb) return null;
        var source = args.Count > 1 && args[1] is string { Length: > 0 } s && !s.StartsWith("graphics-", StringComparison.Ordinal) ? " source=" + s : "";
        var outcome = result.Ok ? "ok" : "refused: " + Clip(result.Error ?? "no reason");
        return $"graphics: press {verb} row={(rowId.Length > 0 ? rowId : "-")} kind={(kind is { Length: > 0 } ? kind : "-")}{source} scene={(programSceneId is { Length: > 0 } ? programSceneId : "-")} -> {outcome}";
    }

    /// <summary>The Tile names tie change line: the old and new ties (<see cref="SoloNames.DescribeTies"/>), where the change came from, and
    /// what Program did: followed at once (<paramref name="applied"/> accepted), refused (and why), or nothing (the Program scene's names did
    /// not change, so the other scenes keep "enter at cut").</summary>
    public static string TieChange(string via, GraphicsSceneTies? before, bool beforeRow, GraphicsSceneTies? after, bool afterRow, string? programSceneId, NativeGraphicsOperationResult? applied)
    {
        static string Describe(GraphicsSceneTies? ties, bool row) => row ? SoloNames.DescribeTies(ties) : "no-row";
        var program = programSceneId is { Length: > 0 } ? programSceneId : "-";
        var outcome = applied is null ? "Program scene unchanged (other scenes change at their next cut)"
            : applied.Accepted ? "applied to Program now: " + applied.Reason : "Program did not follow: " + Clip(applied.Reason);
        return $"graphics: Tile names ties ({via}): {Describe(before, beforeRow)} -> {Describe(after, afterRow)}; Program {program}: {outcome}";
    }

    private static string Clip(string text) => text.Length <= 200 ? text : text[..200] + "…";
}
