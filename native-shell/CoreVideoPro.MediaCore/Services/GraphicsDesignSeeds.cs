using System.Text.Json.Nodes;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The four blank starting points for a new design. The manifests live in
/// <c>contracts/graphics-seeds</c> so the native tests load the exact same files.</summary>
public static class GraphicsDesignSeeds
{
    public static IReadOnlyList<string> Kinds { get; } = ["lower-third", "title", "bug", "full-screen"];

    public static IReadOnlyList<string> Sports { get; } = ["Basketball", "Hockey", "Football"];
    public static int DefaultSeconds(string kind) => kind switch { "Basketball" => 720, "Hockey" => 1200, "Football" => 900, _ => 300 };
    public static bool Supports(string kind) => Kinds.Contains(kind) || kind == "countdown" || Sports.Contains(kind);

    /// <summary>A fresh copy of the seed for <paramref name="kind"/>, stamped with the design's identity.</summary>
    public static JsonObject Manifest(string kind, string templateId, int templateVersion, string name, int? durationSeconds = null)
    {
        if (!Supports(kind)) throw new ArgumentException($"Unknown graphics design seed '{kind}'.", nameof(kind));
        var sport = Sports.Contains(kind);
        var seed = sport ? "scoreboard" : kind;
        using var stream = typeof(GraphicsDesignSeeds).Assembly.GetManifestResourceStream($"CoreVideoPro.Graphics.Seed.{seed}.json")
            ?? throw new InvalidOperationException($"Graphics design seed '{kind}' is not embedded.");
        var manifest = JsonNode.Parse(stream)!.AsObject();
        manifest["templateId"] = templateId;
        manifest["templateVersion"] = templateVersion;
        manifest["name"] = name;
        if (sport || kind == "countdown") {
            var seconds = durationSeconds ?? DefaultSeconds(kind);
            if (seconds is < 1 or > 86400) throw new ArgumentOutOfRangeException(nameof(durationSeconds));
            manifest["metadata"] = new JsonObject { ["countdownSeconds"] = seconds };
            if (sport) manifest["metadata"]!["sport"] = kind;
            var fields = manifest["fields"]!.AsArray().OfType<JsonObject>().ToDictionary(f => (string)f["id"]!);
            fields["time"]["default"] = $"{seconds / 60:D2}:{seconds % 60:D2}";
            if (sport) fields["period"]["default"] = kind == "Hockey" ? "P1" : "Q1";
        }
        return manifest;
    }
}
