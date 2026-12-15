using System.Globalization;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed record GraphicsLayerMotion(string Type, double StartMs, double DurationMs,
    string Easing = "ease-out", string? Direction = null, double? Distance = null, bool FromEdge = false,
    double? Feather = null, double? From = null, double? Radius = null, double? Overshoot = null);

/// <summary>P6: a text layer's move repeats per line or per word, each piece <c>Ms</c> after the last.</summary>
public sealed record GraphicsLayerStagger(string By, double Ms);

/// <summary>P7: a looping accent on a layer (sweep, pulse or drift), clocked from the graphic's entrance.</summary>
public sealed record GraphicsLayerLoop(string Type, double PeriodMs, double? DurationMs = null,
    string? Direction = null, double? Distance = null);

public sealed record GraphicsMotionBar(string LayerId, string Label, int Depth, bool Follows, string Type,
    double StartMs, double DurationMs, string Caption, string Tooltip);

public static class GraphicsMotionModel
{
    public static IReadOnlyList<(string Id, string Label)> Moves { get; } =
        [("cut", "Cut"), ("fade", "Fade"), ("rise", "Fade + rise"), ("slide", "Slide"),
         ("wipe", "Wipe"), ("grow", "Grow"), ("pop", "Pop"), ("reveal", "Reveal"),
         ("push", "Push"), ("focus", "Focus pull")];
    public static IReadOnlyList<(string Id, string Label)> Feels { get; } =
        [("ease-out", "Ease out"), ("ease-in", "Ease in"), ("ease-in-out", "Smooth"), ("linear", "Linear"),
         ("expo-out", "Snap, then settle"), ("quint-out", "Quick, then settle"), ("back-out", "Overshoot")];

    /// <summary>The Feel list for a move: Overshoot only where the move travels or scales (native template-motion-overshoot).</summary>
    public static IReadOnlyList<(string Id, string Label)> FeelsFor(string type) =>
        Overshoots(type) ? Feels : FeelsWithoutOvershoot;
    private static readonly IReadOnlyList<(string Id, string Label)> FeelsWithoutOvershoot =
        [.. Feels.Where(choice => choice.Id != "back-out")];
    public static bool Overshoots(string type) => type is "slide" or "rise" or "wipe" or "grow" or "push" or "pop";

    /// <summary>The closed layer-role vocabulary (native kGraphicsLayerRoles), named for the Designer's Role list.</summary>
    public static IReadOnlyList<(string Id, string Label)> Roles { get; } =
        [("plate", "Plate"), ("accent", "Accent"), ("primary", "Main text"), ("secondary", "Supporting text"),
         ("label", "Label"), ("media", "Media"), ("decoration", "Decoration"), ("crawl", "Crawl")];
    public static IReadOnlyList<(string Id, string Label)> Staggers { get; } =
        [("none", "All at once"), ("line", "Line by line"), ("word", "Word by word")];
    public static IReadOnlyList<(string Id, string Label)> StaggerDelays { get; } =
        [("40", "0.04 s apart"), ("60", "0.06 s apart"), ("80", "0.08 s apart"), ("100", "0.10 s apart"), ("150", "0.15 s apart")];
    public static IReadOnlyList<(string Id, string Label)> Loops { get; } =
        [("none", "No loop"), ("sweep", "Shine sweep"), ("pulse", "Pulse"), ("drift", "Drift")];
    public static IReadOnlyList<(string Id, string Label)> LoopPeriods { get; } =
        [("1200", "Every 1.2 s"), ("2000", "Every 2 s"), ("4000", "Every 4 s"), ("8000", "Every 8 s")];
    /// <summary>Most pieces a word stagger can split into (native kGraphicsStaggerMaxWords).</summary>
    public const int StaggerMaxWords = 12;
    public static IReadOnlyList<(string Id, string Label)> Presets { get; } =
        [("build-left-to-right", "Build left to right"), ("everything-fades", "Everything fades"),
         ("bar-first", "Bar first, words after")];

    public static IReadOnlyList<(string Id, string Label)> Directions(string type) => type switch
    {
        "grow" => [("down", "Up"), ("up", "Down"), ("left", "Right"), ("right", "Left")],
        "slide" or "wipe" or "reveal" => [("left", "From left"), ("right", "From right"), ("up", "From top"), ("down", "From bottom")],
        _ => []
    };

    public static IReadOnlyList<(string Id, string Label)> Feathers(string type) => type == "reveal"
        ? [("0", "Hard edge"), ("16", "Soft 16 px"), ("32", "Soft 32 px"), ("64", "Soft 64 px"), ("128", "Soft 128 px")]
        : [];

    public static IReadOnlyList<(string Id, string Label)> Scales(string type) => type == "push"
        ? [("1.04", "Subtle push 1.04×"), ("1.06", "Push 1.06×"), ("1.12", "Strong push 1.12×"), ("0.92", "Pull in 0.92×")]
        : [];

    public static IReadOnlyList<(string Id, string Label)> Blurs(string type) => type == "focus"
        ? [("4", "4 px"), ("8", "8 px"), ("12", "12 px"), ("16", "16 px"), ("24", "24 px")]
        : [];

    public static IReadOnlyList<(string Id, string Label)> Amounts(string easing) => easing == "back-out"
        ? [("0.25", "Light"), ("0.5", "Medium"), ("1", "Strong")]
        : [];

    public static IReadOnlyList<(string Id, string Label)> LoopDirections(string type) => type switch
    {
        "sweep" => Directions("wipe"),
        "drift" => [("up", "Up"), ("down", "Down"), ("left", "Left"), ("right", "Right")],
        _ => []
    };

    public static GraphicsLayerLoop DefaultLoop(string type) => type switch
    {
        "sweep" => new(type, 8000, 1000, "left"),
        "pulse" => new(type, 1200),
        "drift" => new(type, 4000, Direction: "up", Distance: 6),
        _ => throw new InvalidDataException("Choose a loop from the list.")
    };

    public static IReadOnlyList<(string Id, string Label)> Distances(string type) => type switch
    {
        "rise" => [("12", "12 px"), ("24", "24 px"), ("48", "48 px"), ("edge", "From below the plate")],
        "slide" => [("edge", "From outside its area"), ("24", "24 px"), ("48", "48 px"), ("96", "96 px")],
        _ => []
    };

    public static GraphicsLayerMotion DefaultFor(string type) => type switch
    {
        "cut" => new(type, 0, 0),
        "fade" => new(type, 0, 250),
        "rise" => new(type, 0, 300, Distance: 24),
        "slide" => new(type, 0, 400, Direction: "left", FromEdge: true),
        "wipe" => new(type, 0, 350, Direction: "left"),
        "grow" => new(type, 0, 300, Direction: "down"),
        "pop" => new(type, 0, 350, "linear"),
        "reveal" => new(type, 0, 400, "expo-out", Direction: "left", Feather: 32),
        "push" => new(type, 0, 380, "expo-out", From: 1.06),
        "focus" => new(type, 0, 340, "expo-out", Radius: 12),
        _ => throw new InvalidDataException("Choose a move from the list.")
    };

    public static string Caption(GraphicsLayerMotion motion)
    {
        if (motion.Type is "slide" or "wipe" or "grow" or "reveal")
        {
            var move = Moves.First(choice => choice.Id == motion.Type).Label;
            var direction = Directions(motion.Type).First(choice => choice.Id == (motion.Direction ?? DefaultFor(motion.Type).Direction)).Label;
            return move + " " + direction.ToLowerInvariant();
        }
        if (motion.Type == "push") return (motion.From ?? DefaultFor("push").From) < 1 ? "Pull in" : "Push in";
        return Moves.First(choice => choice.Id == motion.Type).Label;
    }

    public static IReadOnlyList<GraphicsMotionBar> Bars(NativeGraphicsScratch scratch, string phase) =>
        GraphicsTemplateEditor.MotionBars(scratch, phase);

    public static double Total(NativeGraphicsScratch scratch, string phase) =>
        GraphicsTemplateEditor.MotionTotal(scratch, phase);

    public static (double StartMs, double DurationMs) Drag(double startMs, double durationMs, string handle, double deltaMs, bool fine)
    {
        var grid = fine ? 10d : 50d;
        var end = startMs + durationMs;
        double Snap(double value) => Math.Round(value / grid, MidpointRounding.AwayFromZero) * grid;
        if (durationMs == 0) return (Math.Clamp(Snap(startMs + deltaMs), 0, 3000), 0);
        var minimum = Math.Min(durationMs, 50);
        return handle switch
        {
            "body" => (Math.Clamp(Snap(startMs + deltaMs), 0, 3000 - durationMs), durationMs),
            "start" => MoveStart(Math.Clamp(Snap(startMs + deltaMs), 0, end - minimum), end),
            "end" => (startMs, Math.Clamp(Snap(end + deltaMs), startMs + minimum, 3000) - startMs),
            _ => throw new ArgumentException("Choose a motion bar handle.", nameof(handle))
        };
    }

    private static (double StartMs, double DurationMs) MoveStart(double start, double end) => (start, end - start);

    public static double ParseSeconds(string text)
    {
        var trimmed = text.Trim();
        if (trimmed.EndsWith('s')) trimmed = trimmed[..^1].TrimEnd();
        if (double.TryParse(trimmed, NumberStyles.AllowDecimalPoint, CultureInfo.InvariantCulture, out var value) && double.IsFinite(value))
            return value;
        throw new InvalidDataException("Type a time like 0.2 or 0.20 s.");
    }
}
