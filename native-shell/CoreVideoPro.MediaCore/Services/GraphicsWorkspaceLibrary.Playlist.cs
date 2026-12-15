using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed partial class GraphicsWorkspaceLibrary
{
    /// <summary>The five default rows for a show starter, built from the same curated
    /// templates and sample copy that <see cref="GraphicsShowStarters.Prepare"/> uses.
    /// Hotkeys F1..F5 in row order. No Q&amp;A question or Headline row: those are added on
    /// request (<see cref="OhgFeedRows"/>). Pure; nothing is created, cued or shown.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> DefaultPlaylistFor(GraphicsShowStarter starter, NativeGraphicsState state)
        => DefaultStarterRows(starter, state);

    /// <summary>W6 D1: whether the show has rows the operator made. The Tile names row that "Name people on screen" adds to every new show does
    /// not count, so a show holding only it still offers the starter card and the starter rows.</summary>
    public static bool HasOperatorRows(IReadOnlyList<GraphicsPlaylistRow> rows) => rows.Any(r => r.Kind != GraphicsPlaylistRow.TileNames);

    /// <summary>W6 D1: the starter rows added to a show that has no operator-made rows, with its existing rows (the Tile names row) kept as
    /// they are after them. A starter row whose id or F-key an existing row already holds gives way: the id is skipped, the F-key is left blank.</summary>
    public static IReadOnlyList<GraphicsPlaylistRow> WithStarterRows(IReadOnlyList<GraphicsPlaylistRow> starter, IReadOnlyList<GraphicsPlaylistRow> existing)
    {
        if (HasOperatorRows(existing)) throw new InvalidOperationException("A graphics playlist already exists; edit its rows instead.");
        var keys = existing.Select(r => r.Hotkey).Where(k => k.Length > 0).ToHashSet(StringComparer.Ordinal);
        return [.. starter.Where(r => existing.All(e => e.Id != r.Id)).Select(r => keys.Contains(r.Hotkey) ? r with { Hotkey = "" } : r), .. existing];
    }

    /// <summary>P1 Task 12: the feed rows missing from <paramref name="existing"/> — a Q&amp;A question row (name =
    /// the question, title = "from {asker}") and a Headline row (name = the headline), both Title rows on the given
    /// lower-third template, with empty text until a question is approved or the headline is typed. The method name is kept (#1424). No hotkey (the F-keys belong to the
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
            // The Q&A row starts with every question key empty, never the template's sample asker, location or flag (final fix wave C1).
            if (feed == GraphicsPlaylistRow.QuestionFeed)
                foreach (var key in GraphicsQuestionFlags.QuestionKeys) fields[key] = JsonSerializer.SerializeToElement("");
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
        CancellationToken cancellation = default, bool? tileNamesMigrated = null, bool? sceneTieOfferDismissed = null, bool? nameEachTileMigrated = null,
        bool? tileNamesRepaired = null, bool? tileNamesPlacementNormalized = null, bool? soloNamesMigrated = null, bool? soloNamesMigrated2 = null,
        bool? soloNamesUntiedRepaired = null, bool? packMotionMigrated = null)
    {
        await LoadAsync();
        // A row whose only fault is its scene ties (an "Only in" row that gained a names list or became a Guest row) is refused with the
        // reason and the way out, not the generic words (final review I3).
        if (rows?.FirstOrDefault(r => r is not null && !r.IsValid && GraphicsSceneTieRules.SaveRefusal(r) is not null && (r with { SceneTies = null }).IsValid) is { } tied)
            return Fail($"{tied.Name}: {GraphicsSceneTieRules.SaveRefusal(tied)} Previous playlist retained.");
        if (rows is null || rows.Count > 64 || rows.Any(r => r is null || !r.IsValid) || rows.Select(r => r.Id).Distinct(StringComparer.Ordinal).Count() != rows.Count)
            return Fail("The playlist has an invalid or duplicate row. Previous playlist retained.");
        // One row drives one graphic (P1 final review I1): one row per feed, a Web page row per browser source, one Caption and one Tile names
        // row per show. The import planner applies the same rules (GraphicsPlaylistRules).
        if (GraphicsPlaylistRules.Refusal(rows) is { } rule) return Fail(rule + " Previous playlist retained.");
        // A Tile names row stays one whatever path rebuilt it (owner bug 2026-11-30: the builder saved it as a Title).
        if (GraphicsTileNamesEdits.SaveRefusal(Document.Playlist, rows, _session.State?.Templates, Document.Designs) is { } tile) return Fail(tile + " Previous playlist retained.");
        if (layouts is not null && !ValidLayouts(layouts)) return Fail("A shot layout is invalid or duplicated. Previous playlist retained.");
        // A row this save drops leaves the shot layouts in the same write (never a layout naming a graphic that is gone); Save logs both.
        layouts ??= GraphicsLayoutReferences.WithoutRows(Document.ShotLayouts, Document.Playlist.Select(r => r.Id).Where(id => rows.All(r => r.Id != id)).ToArray());
        var templates = Document.Templates.ToList();
        // A row re-pinned to a new version (the pack motion upgrade, #1420 O1) gains that version's pin here; Save prunes the pins no longer
        // referenced, so rolling back uses the upgrade's backup.
        foreach (var key in rows.SelectMany(r => r.TemplateRefs()).Select(p => (Id: p.TemplateId, Version: p.TemplateVersion)).Distinct()) {
            var installed = _session.State?.Templates.FirstOrDefault(t => t.TemplateId == key.Id && t.TemplateVersion == key.Version);
            if (installed?.Definition is not { } definition) continue;
            var index = templates.FindIndex(t => t.TemplateId == key.Id && t.TemplateVersion == key.Version);
            if (index >= 0 && templates[index].ManifestHash != installed.ManifestHash) return Fail("A playlist template pin conflicts with the installed version. Previous playlist retained.");
            var pin = new GraphicsSavedTemplate(key.Id, key.Version, installed.ManifestHash, definition.Clone(), installed.PackageRoot);
            if (index < 0) templates.Add(pin); else templates[index] = pin;
        }
        return await Save(Document with { Playlist = rows.ToArray(), Templates = templates, ShotLayouts = layouts?.ToArray() ?? Document.ShotLayouts,
            TileNamesMigrated = tileNamesMigrated ?? Document.TileNamesMigrated, SceneTieOfferDismissed = sceneTieOfferDismissed ?? Document.SceneTieOfferDismissed,
            NameEachTileMigrated = nameEachTileMigrated ?? Document.NameEachTileMigrated, TileNamesRepaired = tileNamesRepaired ?? Document.TileNamesRepaired,
            TileNamesPlacementNormalized = tileNamesPlacementNormalized ?? Document.TileNamesPlacementNormalized,
            SoloNamesMigrated = soloNamesMigrated ?? Document.SoloNamesMigrated, SoloNamesMigrated2 = soloNamesMigrated2 ?? Document.SoloNamesMigrated2,
            SoloNamesUntiedRepaired = soloNamesUntiedRepaired ?? Document.SoloNamesUntiedRepaired,
            PackMotionMigrated = packMotionMigrated ?? Document.PackMotionMigrated },
            "Playlist saved. Program and Preview are unchanged.", cancellation);
    }

    /// <summary>Remove graphic (Manage and the row menu): the row leaves the playlist and every shot layout that names it, in one write, and the
    /// removal is logged. Program and Preview are unchanged (the caller refuses a row that is on air).</summary>
    public async Task<bool> RemovePlaylistRowAsync(string rowId, CancellationToken cancellation = default)
    {
        await LoadAsync();
        if (Document.Playlist.FirstOrDefault(r => r.Id == rowId) is not { } row) return Fail("That playlist row no longer exists.");
        var users = Document.ShotLayouts.Where(l => l.RowIds.Contains(rowId, StringComparer.Ordinal)).Select(l => l.Name).ToArray();
        if (!await SavePlaylistAsync(Document.Playlist.Where(r => r.Id != rowId).ToArray(), cancellation: cancellation)) return false;
        Status = $"Removed {row.Name}" + (users.Length > 0 ? $" and took it out of shot layout{(users.Length == 1 ? "" : "s")} {string.Join(", ", users)}" : "") + ". Program and Preview are unchanged.";
        Changed?.Invoke(this, EventArgs.Empty);
        return true;
    }

    /// <summary>Recreate Tile names (Manage; an explicit operator action only, never automatic at runtime): when the show has no Tile names row
    /// but a shot layout still names one (<see cref="GraphicsLayoutReferences.RecreateCandidate"/>), a proper Tile names row is added under that
    /// id, on the given tile name style. Saved only; nothing is shown and Program is unchanged.</summary>
    public async Task<bool> RecreateTileNamesRowAsync(string templateId, int templateVersion, CancellationToken cancellation = default)
    {
        await LoadAsync();
        if (Document.Playlist.Any(r => r.Kind == GraphicsPlaylistRow.TileNames)) return Fail("There is already a Tile names row.");
        if (GraphicsLayoutReferences.RecreateCandidate(Document.Playlist, Document.ShotLayouts) is not { } id) return Fail("No shot layout is waiting for a Tile names row.");
        var users = Document.ShotLayouts.Where(l => l.RowIds.Contains(id, StringComparer.Ordinal)).Select(l => l.Name).ToArray();
        if (!await SavePlaylistAsync([.. Document.Playlist, GraphicsLayoutReferences.TileNamesRow(id, templateId, templateVersion)], cancellation: cancellation)) return false;
        Status = $"Recreated Tile names for shot layout{(users.Length == 1 ? "" : "s")} {string.Join(", ", users)}. Nothing was shown; Program is unchanged.";
        Log?.Invoke($"graphics: playlist: recreated Tile names ({id}, {(templateId.Length == 0 ? "following the show's look" : templateId)}) for shot layout(s) {string.Join(", ", users)} (operator action).");
        Changed?.Invoke(this, EventArgs.Empty);
        return true;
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
        // Shared with the Mac shell (contracts/graphics-shell/layouts.vectors.json, "missing-row-in-another-layout-blocks-save"): every
        // layout must name only rows that exist. Manage flags the broken layout, and editing it in the layout editor drops the missing ids.
        if (GraphicsLayoutReferences.SaveRefusal(layouts, Document.Playlist) is { } missing) return Fail(missing);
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
