using System.Globalization;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>#1420 O1 (spec 8, owner ruling "Upgrade, keep deliberate choices"): a show saved before pack motion styles has its rows on built-in
/// pack looks pinned to the old template versions, which never play the pack's motion. This one-time upgrade re-pins each such row (its
/// template, or its image's) to the highest built-in version of that id, the Tile names row included. A row whose Motion is the Builder's old
/// default (<see cref="GraphicsBuilder.PackFade"/>, Fade 300/200) at Normal speed becomes Pack motion (Motion null); every other motion and every
/// speed is a deliberate choice and is kept. Curated looks, imports and designs are untouched. A row on air or cued waits for the next launch.
/// Pure <see cref="Migrate"/>; <see cref="ApplyAsync"/> backs the show up first and saves rows and the flag in one write.</summary>
public static class GraphicsPackMotionMigration
{
    /// <summary>The backup tag: <c>&lt;document&gt;.pre-pack-motion-&lt;yyyyMMddHHmmss&gt;.bak</c>.</summary>
    public const string BackupTag = "pre-pack-motion";
    /// <summary>The first built-in template version that carries a pack motion style (Task 12 moved every pack template to v2 or later).</summary>
    public const int FirstPackMotionVersion = 2;

    /// <summary>True once the catalog lists a built-in pack template at a pack motion version. Before that (a core still loading its packs,
    /// or an older core) the upgrade must wait: run against a catalog without the packs it would find nothing and set the flag for good.</summary>
    public static bool CatalogReady(IReadOnlyList<NativeGraphicsTemplate> catalog) =>
        catalog.Any(t => IsBuiltInPack(t) && t.TemplateVersion >= FirstPackMotionVersion);

    /// <summary>The packs the show's rows were saved on (their pins' <c>metadata.pack</c>) that the catalog does not list yet. The core loads
    /// its built-in packs one at a time and publishes after each (found in the real-app check: a run after the first pack loaded upgraded
    /// only that pack's rows and set the flag), so the caller waits while this is non-empty, up to a bound; a row whose pack is still
    /// missing when it runs waits for the next launch instead of being skipped for good.</summary>
    public static IReadOnlyList<string> PacksNotLoaded(GraphicsShowDocument document, IReadOnlyList<NativeGraphicsTemplate> catalog)
    {
        var loaded = catalog.Where(IsBuiltInPack).Select(t => t.Pack!.Id).ToHashSet(StringComparer.Ordinal);
        return document.Playlist.SelectMany(PackRefs).Select(r => PinPack(document.Templates, r.TemplateId, r.TemplateVersion))
            .OfType<string>().Where(pack => !loaded.Contains(pack)).Distinct(StringComparer.Ordinal).Order(StringComparer.Ordinal).ToArray();
    }

    /// <summary>Runs the upgrade on the loaded show. When it changes a row, the document as it was is first copied once to
    /// <see cref="BackupTag"/> beside it; a backup that cannot be written stops the upgrade (nothing saved, flag false). Rows on air or cued
    /// (<paramref name="onAirOrCuedRowIds"/>) wait: the other rows are saved and the flag stays false, so the next launch upgrades them.
    /// Logs the backup line, then exactly one summary line. Returns the operator notice ("" when nothing changed or nothing was saved).
    /// A show whose flag is already set is left alone.</summary>
    public static async Task<string> ApplyAsync(GraphicsWorkspaceLibrary library, IReadOnlyList<NativeGraphicsTemplate> catalog,
        IReadOnlySet<string> onAirOrCuedRowIds, Action<string> log, DateTime localNow)
    {
        await library.LoadAsync();
        var document = library.Document;
        if (document.PackMotionMigrated) return "";
        var plan = Plan(document.Playlist, catalog, onAirOrCuedRowIds, document.Templates);
        string? backup = null;
        if (plan.Changed.Count > 0)
        {
            try { (backup, var created) = await library.BackupOnceAsync(BackupTag, localNow); if (backup is not null) log((created ? "backup written: " : "backup kept: ") + backup); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                log("not run: the pre-upgrade backup could not be written (" + ex.Message + "). The show is unchanged.");
                return "";
            }
        }
        if (!await library.SavePlaylistAsync(plan.Rows, packMotionMigrated: plan.Waiting.Count == 0))
        {
            log("not saved: " + library.Status);
            return "";
        }
        log(plan.Summary);
        if (plan.Changed.Count == 0) return "";
        var toPack = plan.Changed.Count(c => c.ToPackMotion);
        var notice = $"Pack motion: {plan.Changed.Count} graphic{(plan.Changed.Count == 1 ? "" : "s")} moved to the new pack looks" +
            (toPack > 0 ? $"; {toPack} now play{(toPack == 1 ? "s its" : " their")} pack's motion instead of the old default Fade" : "") +
            (plan.Kept.Count > 0 ? $"; kept your motion on {string.Join(", ", plan.Kept.Select(k => k.Name))}" : "") + ".";
        if (plan.Waiting.Count > 0) notice += $" {string.Join(", ", plan.Waiting.Select(w => w.Name))} will be upgraded on the next launch.";
        return backup is null ? notice : $"{notice} The previous show is saved as {Path.GetFileName(backup)}.";
    }

    /// <summary>Pure. <paramref name="pins"/> (the show's template pins) lets a row whose pinned pack the catalog does not list yet wait for the
    /// next launch; without them such a row is left as it is.</summary>
    public static (IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<string> Log) Migrate(
        IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlySet<string> onAirOrCuedRowIds,
        IReadOnlyList<GraphicsSavedTemplate>? pins = null)
    {
        var plan = Plan(rows, catalog, onAirOrCuedRowIds, pins ?? []);
        return (plan.Rows, [plan.Summary]);
    }

    private sealed record Change(string Name, int From, int To, bool ToPackMotion);
    private sealed record Keep(string Name, string What);
    private sealed record Wait(string Name, string Why);
    private sealed record Result(IReadOnlyList<GraphicsPlaylistRow> Rows, IReadOnlyList<Change> Changed, IReadOnlyList<Keep> Kept, IReadOnlyList<Wait> Waiting)
    {
        /// <summary>The one launch.log line: <c>changed: ...; kept: ...</c>, then <c>; waits for next launch: ...</c> when a row waits.</summary>
        public string Summary =>
            "changed: " + List(Changed.Select(c => $"{c.Name} (v{c.From}→v{c.To}{(c.ToPackMotion ? ", Fade→Pack motion" : "")})")) +
            "; kept: " + List(Kept.Select(k => $"{k.Name} ({k.What})")) +
            (Waiting.Count > 0 ? "; waits for next launch: " + string.Join(", ", Waiting.Select(w => $"{w.Name} ({w.Why})")) : "");
        private static string List(IEnumerable<string> items) => items.Any() ? string.Join(", ", items) : "none";
    }

    private static Result Plan(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlySet<string> onAirOrCuedRowIds,
        IReadOnlyList<GraphicsSavedTemplate> pins)
    {
        // The newest built-in version of each pack template id. Old versions the shell reinstalled from a show pin are imports (no pack,
        // not built in), so they never count.
        var newest = catalog.Where(IsBuiltInPack).GroupBy(t => t.TemplateId, StringComparer.Ordinal)
            .ToDictionary(g => g.Key, g => g.Max(t => t.TemplateVersion), StringComparer.Ordinal);
        int? Target(string templateId, int version) => templateId.Length > 0 && newest.TryGetValue(templateId, out var to) && to > version ? to : null;

        var outRows = new List<GraphicsPlaylistRow>(rows.Count);
        var loadedPacks = catalog.Where(IsBuiltInPack).Select(t => t.Pack!.Id).ToHashSet(StringComparer.Ordinal);
        var changed = new List<Change>(); var kept = new List<Keep>(); var waiting = new List<Wait>();
        foreach (var row in rows)
        {
            var image = row.Image is { } i ? Target(i.TemplateId, i.TemplateVersion) : null;
            var own = Target(row.TemplateId, row.TemplateVersion);
            if (own is null && image is null)
            {
                // Saved on a built-in pack the core has not listed yet (still loading, or missing from this build): wait, never skip for good.
                if (PackRefs(row).Select(r => PinPack(pins, r.TemplateId, r.TemplateVersion)).FirstOrDefault(p => p is not null && !loadedPacks.Contains(p)) is { } missing)
                    waiting.Add(new(row.Name, $"pack {missing} not loaded"));
                outRows.Add(row); continue;
            }
            if (onAirOrCuedRowIds.Contains(row.Id)) { waiting.Add(new(row.Name, "on air or cued")); outRows.Add(row); continue; }
            var toPack = IsOldDefault(row.Motion, row.MotionSpeed);
            var upgraded = row with {
                TemplateVersion = own ?? row.TemplateVersion,
                Image = image is { } imageVersion ? row.Image! with { TemplateVersion = imageVersion } : row.Image,
                Motion = toPack ? null : row.Motion,
            };
            outRows.Add(upgraded);
            changed.Add(new(row.Name, own is not null ? row.TemplateVersion : row.Image!.TemplateVersion, own ?? image!.Value, toPack));
            if (!toPack && Deliberate(row.Motion, row.MotionSpeed) is { } what) kept.Add(new(row.Name, what));
        }
        return new(outRows, changed, kept, waiting);
    }

    private static bool IsBuiltInPack(NativeGraphicsTemplate template) => template.BuiltIn && template.Pack is { Id.Length: > 0 };

    private static IEnumerable<(string TemplateId, int TemplateVersion)> PackRefs(GraphicsPlaylistRow row) =>
        row.Image is { } image ? [(row.TemplateId, row.TemplateVersion), (image.TemplateId, image.TemplateVersion)] : [(row.TemplateId, row.TemplateVersion)];

    /// <summary>The built-in pack a pinned template came from: its document's <c>metadata.pack</c> (every shipped pack template carries it).
    /// Null for a curated look, an import, a design, or a row with no pin.</summary>
    private static string? PinPack(IReadOnlyList<GraphicsSavedTemplate> pins, string templateId, int templateVersion)
    {
        if (templateId.Length == 0 || GraphicsDesignIds.IsDesignTemplateId(templateId)) return null;
        var pin = pins.FirstOrDefault(p => p.TemplateId == templateId && p.TemplateVersion == templateVersion);
        return pin is not null && pin.Definition.ValueKind == JsonValueKind.Object && pin.Definition.TryGetProperty("metadata", out var metadata) &&
            metadata.ValueKind == JsonValueKind.Object && metadata.TryGetProperty("pack", out var pack) && pack.ValueKind == JsonValueKind.String &&
            pack.GetString() is { Length: > 0 } id ? id : null;
    }

    private static bool NormalSpeed(double? speed) => speed is null || speed == 1;

    /// <summary>The Builder's old default: Fade in 300 ms ease-out, out 200 ms ease-in (<see cref="GraphicsBuilder.PackFade"/>), at Normal speed.
    /// A fade's direction and the layers mode do not change what it plays, so they are not compared (v1.4.0 wrote "left" on every fade).</summary>
    private static bool IsOldDefault(NativeGraphicsAnimations? motion, double? speed)
    {
        if (motion is null || !NormalSpeed(speed) || !NormalSpeed(motion.Speed)) return false;
        static bool Same(NativeGraphicsTransition a, NativeGraphicsTransition b) => a.Type == b.Type && a.Easing == b.Easing && a.DurationMs == b.DurationMs;
        return Same(motion.In, GraphicsBuilder.PackFade.In) && Same(motion.Out, GraphicsBuilder.PackFade.Out);
    }

    /// <summary>What a kept row keeps, for the log: its motion ("Slide", "Cut", "Fade 600 ms") and its speed ("speed 1.5×"); the old default
    /// Fade is not named when only its speed is the choice. Null when the row has nothing of its own (Motion null at Normal speed).</summary>
    private static string? Deliberate(NativeGraphicsAnimations? motion, double? speed)
    {
        var parts = new List<string>();
        if (motion is not null && !IsOldDefault(motion, null)) parts.Add(MotionName(motion));
        var effective = !NormalSpeed(speed) ? speed : motion?.Speed is { } own && own != 1 ? own : null;
        if (effective is { } s) parts.Add("speed " + s.ToString("0.##", CultureInfo.InvariantCulture) + "×");
        return parts.Count == 0 ? null : string.Join(", ", parts);
    }

    private static string MotionName(NativeGraphicsAnimations motion)
    {
        var type = motion.In.Type;
        if (type == "none") return "Cut";
        var name = type.Length == 0 ? "Motion" : char.ToUpperInvariant(type[0]) + type[1..];
        var ms = (int)Math.Round(motion.In.DurationMs);
        return ms == 300 ? name : $"{name} {ms} ms";
    }
}
