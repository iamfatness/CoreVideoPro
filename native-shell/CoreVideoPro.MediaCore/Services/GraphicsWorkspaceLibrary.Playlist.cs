using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed partial class GraphicsWorkspaceLibrary
{
    /// <summary>The five default rows for a show starter, built from the same curated
    /// templates and sample copy that <see cref="GraphicsShowStarters.Prepare"/> uses.
    /// Hotkeys F1..F5 in row order. With <paramref name="ohgEnabled"/> (P1 Task 12) the OHG
    /// Q&amp;A question and Headline rows follow, on the starter's lower third. Pure; nothing is
    /// created, cued or shown.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> DefaultPlaylistFor(GraphicsShowStarter starter, NativeGraphicsState state, bool ohgEnabled = false)
    {
        var rows = DefaultStarterRows(starter, state);
        if (!ohgEnabled) return rows;
        var lowerThird = GraphicsShowStarters.Prepare(starter, state)[0];
        return [.. rows, .. OhgFeedRows(lowerThird.Template, lowerThird.Draft.Style, rows)];
    }

    /// <summary>P1 Task 12: the OHG feed rows missing from <paramref name="existing"/> — a Q&amp;A question row (name =
    /// the question, title = "from {asker}") and a Headline row (name = the headline), both Title rows on the given
    /// lower-third template, with empty text until the show engine supplies it. No hotkey (the F-keys belong to the
    /// operator's own rows).</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> OhgFeedRows(NativeGraphicsTemplate lowerThird, LowerThirdAppearance? style, IReadOnlyList<GraphicsPlaylistRow> existing)
    {
        var added = new List<GraphicsPlaylistRow>();
        foreach (var (feed, id, name) in new[] { (GraphicsPlaylistRow.QuestionFeed, "qa-question", "Q&A question"), (GraphicsPlaylistRow.HeadlineFeed, "headline", "Headline") })
        {
            if (existing.Concat(added).Any(r => r.Feed == feed)) continue;
            var taken = existing.Concat(added).Select(r => r.Id).ToHashSet(StringComparer.Ordinal);
            var rowId = id; for (var n = 2; taken.Contains(rowId); n++) rowId = id + "-" + n;
            var fields = lowerThird.Runtime == "declarative"
                ? lowerThird.Fields.ToDictionary(f => f.Id, f => f.Default?.Clone() ?? JsonSerializer.SerializeToElement(""), StringComparer.Ordinal)
                : new Dictionary<string, JsonElement>(StringComparer.Ordinal);
            fields[GraphicsPlaylistEntry.NameVariable] = JsonSerializer.SerializeToElement("");
            fields[GraphicsPlaylistEntry.TitleVariable] = JsonSerializer.SerializeToElement("");
            added.Add(new GraphicsPlaylistRow {
                Id = rowId, Kind = GraphicsPlaylistRow.Title, Name = name, Feed = feed,
                TemplateId = lowerThird.TemplateId, TemplateVersion = lowerThird.TemplateVersion, Fields = fields,
                Style = style ?? LowerThirdAppearance.FromPreset(lowerThird.TemplateId)
            });
        }
        return added;
    }

    private static IReadOnlyList<GraphicsPlaylistRow> DefaultStarterRows(GraphicsShowStarter starter, NativeGraphicsState state)
    {
        var graphics = GraphicsShowStarters.Prepare(starter, state);
        GraphicsPlaylistRow Row(string id, string kind, string name, string hotkey, int playOutAfterMs, GraphicsStarterGraphic? graphic, bool followSources = false, bool showClock = false) => new() {
            Id = id, Kind = kind, Name = name, Hotkey = hotkey, PlayOutAfterMs = playOutAfterMs,
            TemplateId = graphic?.Draft.TemplateId ?? "", TemplateVersion = graphic?.Draft.TemplateVersion ?? 0,
            Fields = graphic is null ? new Dictionary<string, JsonElement>(StringComparer.Ordinal)
                : graphic.Draft.Fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal),
            Style = graphic?.Draft.Style ?? LowerThirdAppearance.FromPreset(starter.LowerThird) with { AccentColor = starter.Accent },
            FollowSources = followSources, ShowClock = showClock
        };
        var liveBug = graphics[3];
        var liveFields = liveBug.Draft.Fields.EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal);
        if (liveFields.ContainsKey("label")) liveFields["label"] = JsonSerializer.SerializeToElement("LIVE");
        return [
            Row("guest", GraphicsPlaylistRow.Guest, "Guest name", "F1", 8000, graphics[0], followSources: true),
            Row("title", GraphicsPlaylistRow.Title, "Show title", "F2", 0, graphics[1]),
            Row("logo", GraphicsPlaylistRow.Logo, "Logo", "F3", 0, graphics[2]),
            Row("live-bug", GraphicsPlaylistRow.LiveBug, "LIVE bug", "F4", 0, liveBug, showClock: true) with { Fields = liveFields },
            // Full-canvas image placeholder: AssignPlaylistImageAsync pins the verified package.
            Row("sponsor", GraphicsPlaylistRow.Sponsor, "Sponsor card", "F5", 15000, null)
        ];
    }

    /// <summary>The four preset shot layouts that ship with the default playlist (#1076 slice 2).
    /// Scene ids are the production catalog's (intro, interview, panel); a layout whose scene is
    /// missing from the show is refused at cue time, never skipped. Clean changes no scene and
    /// plays everything out; Shift+F12 is already Play Out all, so Clean sits on Shift+F11.</summary>
    public static IReadOnlyList<ShotLayout> DefaultShotLayouts() => [
        new() { Id = "open", Name = "Open", SceneId = "intro", RowIds = ["title", "logo"], Hotkey = "Shift+F1" },
        new() { Id = "two-up", Name = "Two-up", SceneId = "interview", RowIds = ["guest"], Hotkey = "Shift+F2" },
        new() { Id = "panel", Name = "Panel", SceneId = "panel", RowIds = ["guest", "logo"], Hotkey = "Shift+F3" },
        new() { Id = "clean", Name = "Clean", SceneId = "", RowIds = [], Hotkey = "Shift+F11", PlayOutOthers = true },
    ];

    /// <summary>Persist the playlist rows. Pins the exact installed definition of each
    /// referenced template when the native catalog advertises it; curated templates
    /// ship with the core, so a missing catalog entry does not block the save. When
    /// <paramref name="layouts"/> is given it is saved in the same write (the default
    /// playlist installs its preset layouts this way).</summary>
    public async Task<bool> SavePlaylistAsync(IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<ShotLayout>? layouts = null,
        CancellationToken cancellation = default, bool? tileNamesMigrated = null, bool? sceneTieOfferDismissed = null)
    {
        await LoadAsync();
        // A row whose only fault is its scene ties (an "Only in" row that gained a names list or became a Guest row) is refused with the
        // reason and the way out, not the generic words (final review I3).
        if (rows?.FirstOrDefault(r => r is not null && !r.IsValid && GraphicsSceneTieRules.SaveRefusal(r) is not null && (r with { SceneTies = null }).IsValid) is { } tied)
            return Fail($"{tied.Name}: {GraphicsSceneTieRules.SaveRefusal(tied)} Previous playlist retained.");
        if (rows is null || rows.Count > 64 || rows.Any(r => r is null || !r.IsValid) || rows.Select(r => r.Id).Distinct(StringComparer.Ordinal).Count() != rows.Count)
            return Fail("The playlist has an invalid or duplicate row. Previous playlist retained.");
        if (rows.Where(r => r.Feed is not null).GroupBy(r => r.Feed).Any(g => g.Count() > 1))
            return Fail("Two playlist rows carry the same show-engine feed. Previous playlist retained.");
        // One row drives one graphic (P1 final review I1): a Web page row per browser source, one Caption row per show.
        if (rows.Where(r => r.Kind == GraphicsPlaylistRow.WebPage).GroupBy(r => r.BrowserSourceId, StringComparer.Ordinal).Any(g => g.Count() > 1))
            return Fail($"Two Web page rows use the same browser source. {GraphicsPlaylistRow.OneRowDrivesThisGraphic}. Previous playlist retained.");
        if (rows.Count(r => r.Kind == GraphicsPlaylistRow.Caption) > 1)
            return Fail($"The playlist has two Caption rows. {GraphicsPlaylistRow.OneRowDrivesThisGraphic}. Previous playlist retained.");
        if (rows.Count(r => r.Kind == GraphicsPlaylistRow.TileNames) > 1)
            return Fail($"The playlist has two Tile names rows. {GraphicsPlaylistRow.OneRowDrivesThisGraphic}. Previous playlist retained.");
        if (layouts is not null && !ValidLayouts(layouts)) return Fail("A shot layout is invalid or duplicated. Previous playlist retained.");
        var templates = Document.Templates.ToList();
        foreach (var key in rows.Where(r => r.TemplateId.Length > 0).Select(r => (Id: r.TemplateId, Version: r.TemplateVersion))
                     .Concat(rows.Where(r => r.Image is not null).Select(r => (Id: r.Image!.TemplateId, Version: r.Image.TemplateVersion))).Distinct()) {
            var installed = _session.State?.Templates.FirstOrDefault(t => t.TemplateId == key.Id && t.TemplateVersion == key.Version);
            if (installed?.Definition is not { } definition) continue;
            var index = templates.FindIndex(t => t.TemplateId == key.Id && t.TemplateVersion == key.Version);
            if (index >= 0 && templates[index].ManifestHash != installed.ManifestHash) return Fail("A playlist template pin conflicts with the installed version. Previous playlist retained.");
            var pin = new GraphicsSavedTemplate(key.Id, key.Version, installed.ManifestHash, definition.Clone(), installed.PackageRoot);
            if (index < 0) templates.Add(pin); else templates[index] = pin;
        }
        return await Save(Document with { Playlist = rows.ToArray(), Templates = templates, ShotLayouts = layouts?.ToArray() ?? Document.ShotLayouts,
            TileNamesMigrated = tileNamesMigrated ?? Document.TileNamesMigrated, SceneTieOfferDismissed = sceneTieOfferDismissed ?? Document.SceneTieOfferDismissed },
            "Playlist saved. Program and Preview are unchanged.", cancellation);
    }

    /// <summary>P3 Task 8: "Don't ask again" on the layouts-to-scene-ties offer. Rows, layouts and Program are untouched.</summary>
    public async Task<bool> DismissSceneTieOfferAsync()
    {
        await LoadAsync();
        return await Save(Document with { SceneTieOfferDismissed = true }, "Okay, CoreVideo Pro won't offer scene ties for shot layouts again. Program and Preview are unchanged.");
    }

    /// <summary>Persist the shot layouts. Row ids must exist in the saved playlist; one hotkey
    /// belongs to one layout (the caller moves a key before saving).</summary>
    public async Task<bool> SaveShotLayoutsAsync(IReadOnlyList<ShotLayout> layouts)
    {
        await LoadAsync();
        if (!ValidLayouts(layouts)) return Fail("A shot layout is invalid or duplicated. Previous layouts retained.");
        var missing = layouts.SelectMany(l => l.RowIds).Distinct(StringComparer.Ordinal).Where(id => Document.Playlist.All(r => r.Id != id)).ToArray();
        if (missing.Length > 0) return Fail($"Shot layouts reference playlist rows that do not exist: {string.Join(", ", missing)}. Previous layouts retained.");
        var keys = layouts.Where(l => l.Hotkey.Length > 0).Select(l => l.Hotkey).ToArray();
        if (keys.Distinct(StringComparer.Ordinal).Count() != keys.Length) return Fail("Two shot layouts share a hotkey. Previous layouts retained.");
        return await Save(Document with { ShotLayouts = layouts.ToArray() }, "Shot layouts saved. Program and Preview are unchanged.");
    }

    /// <summary>P2: set one row's slot (null = automatic) and Stack instead. Program and Preview are unchanged; an on-air
    /// graphic occupies its new slot from its next Show.</summary>
    public async Task<bool> SaveRowSlotAsync(string rowId, string? slot, bool stack, CancellationToken cancellation = default)
    {
        await LoadAsync();
        var rows = Document.Playlist.ToList(); var index = rows.FindIndex(r => r.Id == rowId);
        if (index < 0) return Fail("That playlist row no longer exists.");
        var changed = rows[index] with { Slot = slot, Stack = stack };
        if (!changed.IsValid) return Fail("That slot is not valid for this row. Previous slot retained.");
        rows[index] = changed;
        return await Save(Document with { Playlist = rows.ToArray() }, "Slot saved. Program and Preview are unchanged.", cancellation);
    }

    /// <summary>P3: set one row's scene ties (null = All scenes). Saved only; Program and Preview are unchanged and the ties apply from the
    /// next cut. The caller arms the core (<see cref="GraphicsPlayoutService.ArmTiedRowsAsync"/>).</summary>
    public async Task<bool> SaveRowTiesAsync(string rowId, GraphicsSceneTies? ties, CancellationToken cancellation = default)
    {
        await LoadAsync();
        var rows = Document.Playlist.ToList(); var index = rows.FindIndex(r => r.Id == rowId);
        if (index < 0) return Fail("That playlist row no longer exists.");
        if (ties is not null && GraphicsSceneTieRules.Refusal(rows[index], ties.Mode) is { } refusal) return Fail(refusal + " Previous scenes retained.");
        var changed = rows[index] with { SceneTies = ties };
        if (!changed.IsValid) return Fail("Those scenes are not valid for this row. Previous scenes retained.");
        rows[index] = changed;
        return await Save(Document with { Playlist = rows.ToArray() }, "Saved. Program is unchanged; the ties apply from the next cut.", cancellation);
    }

    /// <summary>P3: a scene was renamed: refresh that scene's stored name on every row tied to it. Writes only when a stored name differs;
    /// never touches Program.</summary>
    public Task<bool> RefreshSceneTieNamesAsync(string sceneId, string name, CancellationToken cancellation = default) =>
        RefreshSceneTieNamesAsync(new Dictionary<string, string>(StringComparer.Ordinal) { [sceneId] = name }, cancellation);

    /// <summary>P3: refresh every tied row's stored scene names from the live scenes (a rename, or a save). Scenes that are gone keep their
    /// stored name. Writes nothing when no name changed; never touches Program.</summary>
    public async Task<bool> RefreshSceneTieNamesAsync(IReadOnlyDictionary<string, string> liveNames, CancellationToken cancellation = default)
    {
        await LoadAsync();
        var changed = false;
        var rows = Document.Playlist.Select(row => {
            if (row.SceneTies is not { } ties) return row;
            var refreshed = GraphicsSceneTieRules.WithNames(ties, liveNames);
            if (refreshed.Scenes.SequenceEqual(ties.Scenes)) return row;
            changed = true; return row with { SceneTies = refreshed };
        }).ToArray();
        if (!changed) return true;
        return await Save(Document with { Playlist = rows }, "Scene names refreshed. Program is unchanged.", cancellation);
    }

    /// <summary>P2: save the show's slot settings (replace timing, Lower third over Tile names). The caller sends them to the core.</summary>
    public async Task<bool> SaveSlotSettingsAsync(GraphicsSlotSettings settings, CancellationToken cancellation = default)
    {
        await LoadAsync();
        if (settings is null || !settings.IsValid) return Fail("Replace timing must be overlap or wait. Previous settings retained.");
        return await Save(Document with { SlotSettings = settings }, "Slot settings saved. They apply from the next Show.", cancellation);
    }

    private static bool ValidLayouts(IReadOnlyList<ShotLayout> layouts) =>
        layouts is not null && layouts.Count <= 32 && layouts.All(l => l is { IsValid: true }) && layouts.Select(l => l.Id).Distinct(StringComparer.Ordinal).Count() == layouts.Count;

    /// <summary>Import a local image as a verified full-canvas package and pin it to the row.</summary>
    public async Task<bool> AssignPlaylistImageAsync(string rowId, string path, CancellationToken cancellation = default)
    {
        await LoadAsync();
        var rows = Document.Playlist.ToList(); var index = rows.FindIndex(r => r.Id == rowId);
        if (index < 0) return Fail("That playlist row no longer exists.");
        var reference = await _session.ImportImageAsync(path, cancellation, fullCanvas: true);
        if (reference is null) return Fail(_session.ImportStatus);
        rows[index] = rows[index] with { ImagePath = path, Image = reference, TemplateId = reference.TemplateId, TemplateVersion = reference.TemplateVersion,
            Fields = new Dictionary<string, JsonElement>(StringComparer.Ordinal) };
        return await SavePlaylistAsync(rows);
    }
}
