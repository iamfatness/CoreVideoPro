using System.Text.Json;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.Services;

/// <summary>P1 Task 10 (#1166): the legacy overlay drawer and its keyer were retired in 1.3, so every enabled
/// legacy graphic (lower third, bug or image) becomes a playlist row of the matching kind (Title, LiveBug or
/// Logo) on the shipped curated templates. Pure: the caller saves the rows, writes each log line to launch.log
/// and records <c>LegacyOverlaysMigrated</c>. Idempotent: a row id is derived from the legacy id, so a second
/// run finds the row and converts nothing. Automation-owned graphics (<c>automation-*</c>) and caption strips
/// are not operator graphics and are never converted. A converted row has no hotkey (it never takes an
/// operator's F-key) and is not on air; the operator shows it from the rail.</summary>
public static class LegacyOverlayMigration
{
    public const string RowIdPrefix = "legacy-";
    private const int PlaylistLimit = 64;

    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> Log) Migrate(
        IReadOnlyList<GraphicOverlay> legacy, IReadOnlyList<GraphicsPlaylistRow> rows)
    {
        var result = rows.ToList();
        var log = new List<string>();
        foreach (var graphic in legacy)
        {
            if (!graphic.Enabled || graphic.Id.StartsWith("automation-", StringComparison.Ordinal)) continue;
            var kind = graphic.Kind.Trim().ToLowerInvariant();
            if (kind is not ("lower-third" or "bug" or "image")) continue;
            var id = RowIdFor(graphic.Id);
            if (result.Any(row => row.Id == id)) continue;
            var name = graphic.Name.Trim();
            if (name.Length == 0) name = kind == "lower-third" ? "Lower third" : kind == "bug" ? "Corner bug" : "Image overlay";
            if (name.Length > 128) name = name[..128];
            if (result.Count >= PlaylistLimit)
            {
                log.Add($"legacy-overlays: '{name}' ({kind}, {graphic.Id}) not converted: the playlist already holds {PlaylistLimit} rows.");
                continue;
            }
            var row = kind switch
            {
                "lower-third" => Row(id, GraphicsPlaylistRow.Title, name, "compact-solid", new() { ["name"] = name, ["title"] = "" }),
                "bug" => Row(id, GraphicsPlaylistRow.LiveBug, name, "clock-panel", new() { ["label"] = name, ["time"] = "00:00:00" }) with { ShowClock = true },
                _ => Row(id, GraphicsPlaylistRow.Logo, name, "corner-logo", []),
            };
            result.Add(row);
            log.Add($"legacy-overlays: converted '{name}' ({kind}, {graphic.Id}) to {row.Kind} row {row.Id} on {row.TemplateId} v{row.TemplateVersion}.");
        }
        return log.Count == 0 ? (rows, log) : (result, log);
    }

    /// <summary>"legacy-" + the legacy id reduced to a-z, 0-9 and dashes, within the playlist's 48-character id limit.</summary>
    public static string RowIdFor(string legacyId)
    {
        var chars = legacyId.ToLowerInvariant().Select(c => c is (>= 'a' and <= 'z') or (>= '0' and <= '9') ? c : '-').ToArray();
        var slug = string.Join('-', new string(chars).Split('-', StringSplitOptions.RemoveEmptyEntries));
        if (slug.Length == 0) slug = "graphic";
        var id = RowIdPrefix + slug;
        return id.Length <= 48 ? id : id[..48].TrimEnd('-');
    }

    private static GraphicsPlaylistRow Row(string id, string kind, string name, string templateId, Dictionary<string, string> fields) => new()
    {
        Id = id, Kind = kind, Name = name, TemplateId = templateId, TemplateVersion = 1,
        Fields = fields.ToDictionary(pair => pair.Key, pair => JsonSerializer.SerializeToElement(pair.Value), StringComparer.Ordinal),
        Style = kind == GraphicsPlaylistRow.Title ? LowerThirdAppearance.FromPreset(templateId) : new LowerThirdAppearance(),
    };
}
