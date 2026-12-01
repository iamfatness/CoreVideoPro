using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>The show the file is imported into. <see cref="Scenes"/> maps target scene id to live name. <see cref="CachedAssets"/> (required: the service must supply it)
/// lists the package paths (<c>assets/&lt;sha&gt;.&lt;ext&gt;</c>) already in the graphics image folder, so the 256-file cache limit can be judged in planning.</summary>
public sealed record GraphicsShowImportTarget(GraphicsShowDocument Document, IReadOnlyList<NativeGraphicsTemplate> Catalog,
    IReadOnlyDictionary<string, string> Scenes, Func<string> Hex6, IReadOnlyCollection<string> CachedAssets);

/// <summary>What the operator chose. Item values add|replace|skip; <see cref="Palette"/> and <see cref="SlotSettings"/> replace|keep;
/// scene values a target scene id or "drop". Null or missing means the default.</summary>
public sealed record GraphicsShowImportChoices
{
    public IReadOnlyDictionary<string, string> Items { get; init; } = new Dictionary<string, string>();
    public string? Palette { get; init; }
    public string? SlotSettings { get; init; }
    public IReadOnlyDictionary<string, string> Scenes { get; init; } = new Dictionary<string, string>();
}

/// <summary><see cref="Status"/> new|same-name|same-content|same-graphic (an incoming row for a graphic a row here already drives: Replace or Skip only, see <see cref="GraphicsPlaylistRules"/>); <see cref="Kind"/> row|layout|design; <see cref="ResultName"/> is the name after any rename.</summary>
public sealed record GraphicsShowImportItem(string Key, string Kind, string Name, string Status, string Choice, IReadOnlyList<string> Allowed,
    string? Refusal, string ResultName);

/// <summary><see cref="Status"/> same-content|different.</summary>
public sealed record GraphicsShowImportSetting(string Status, string Choice);

public sealed record GraphicsShowSceneMatch(string PackageSceneId, string SceneName, string? MatchedSceneId, string Choice, IReadOnlyList<string> UsedBy);

/// <summary><see cref="Result"/> is null exactly when <see cref="Blocking"/> is non-empty. <see cref="Changes"/> counts the items and settings that alter the target.</summary>
public sealed record GraphicsShowImportPlan(string PackageSha256, string ShowName, IReadOnlyList<GraphicsShowImportItem> Items,
    GraphicsShowImportSetting Palette, GraphicsShowImportSetting SlotSettings, IReadOnlyList<GraphicsShowSceneMatch> Scenes,
    IReadOnlyList<string> Notes, IReadOnlyList<string> Blocking, GraphicsShowDocument? Result, IReadOnlyList<string> AssetsToStage, int Changes);

/// <summary>Diffs a verified package against the target show and applies the operator's choices (P5). Pure: no I/O, no clock, never touches Program.
/// Returns either a complete new document or the reasons it cannot be built.</summary>
public static class GraphicsShowImportPlanner
{
    public const int MaxRows = 64, MaxLayouts = 32, MaxTemplates = 16, MaxDatasets = 32, MaxFeeds = 32, AssetCacheLimit = 256;

    public static GraphicsShowImportPlan Plan(GraphicsShowPackage package, GraphicsShowImportTarget target, GraphicsShowImportChoices? choices) =>
        new Run(package, target, choices ?? new GraphicsShowImportChoices()).Execute();

    private const string Add = "add", Replace = "replace", Skip = "skip", Drop = "drop", Keep = "keep";
    private static readonly string[] FeedVolatile = ["generation", "enabled", "credentialReference", "addressNeeded"];

    private static string Norm(string? name) => (name ?? "").Trim().ToLowerInvariant();

    private sealed class Run
    {
        private readonly GraphicsShowPackage _package;
        private readonly GraphicsShowImportTarget _target;
        private readonly GraphicsShowImportChoices _choices;
        private readonly GraphicsShowDocument _doc;
        private readonly List<string> _blocking = [], _notes = [];
        private readonly List<GraphicsShowImportItem> _items = [];
        private int _changes;

        public Run(GraphicsShowPackage package, GraphicsShowImportTarget target, GraphicsShowImportChoices choices)
        { _package = package; _target = target; _choices = choices; _doc = target.Document; }

        private void Block(string reason) { if (!_blocking.Contains(reason)) _blocking.Add(reason); }
        private static string Unknown(string key) => $"Unknown import choice: {key}.";

        public GraphicsShowImportPlan Execute()
        {
            var content = _package.Content;
            var manifest = _package.Manifest;

            // 1. Unknown choice keys. Values are checked where the allowed set is known.
            var itemKeys = manifest.Items.Where(i => i.Kind is "row" or "layout" or "design").Select(i => i.Key).ToHashSet(StringComparer.Ordinal);
            foreach (var key in _choices.Items.Keys) if (!itemKeys.Contains(key)) Block(Unknown(key));
            if (_choices.Palette is { } p && p is not (Replace or Keep)) Block(Unknown("palette"));
            if (_choices.SlotSettings is { } s && s is not (Replace or Keep)) Block(Unknown("slotSettings"));
            var packageScenes = manifest.Scenes.Select(x => x.SceneId).ToHashSet(StringComparer.Ordinal);
            foreach (var key in _choices.Scenes.Keys) if (!packageScenes.Contains(key)) Block(Unknown(key));

            // 2. Built-in references the target catalog lacks.
            var missing = new Dictionary<(string, int), string>();
            foreach (var reference in manifest.BuiltInTemplates)
                if (GraphicsBuiltInTemplates.Find(_target.Catalog, reference.TemplateId, reference.TemplateVersion) is null)
                    missing[(reference.TemplateId, reference.TemplateVersion)] = reference.PackId is null
                        ? GraphicsShowFileWords.NeedsBuiltIn(reference.TemplateId, reference.TemplateVersion)
                        : GraphicsShowFileWords.NeedsPack(reference.PackId, reference.PackVersion ?? "");

            // 3. Pinned templates: reuse, conflict or add.
            var pins = new Dictionary<(string, int), (string State, string? Reason)>();
            foreach (var pin in content.Templates)
            {
                var key = (pin.TemplateId, pin.TemplateVersion);
                var targetPin = _doc.Templates.FirstOrDefault(t => t.TemplateId == pin.TemplateId && t.TemplateVersion == pin.TemplateVersion);
                var catalogPin = _target.Catalog.FirstOrDefault(t => t.TemplateId == pin.TemplateId && t.TemplateVersion == pin.TemplateVersion);
                var designClash = _doc.Designs.Any(d => d.TemplateId == pin.TemplateId && d.TemplateVersion == pin.TemplateVersion);
                var conflict = GraphicsShowFileWords.Different(pin.TemplateId, pin.TemplateVersion);
                if (designClash) pins[key] = ("conflict", conflict);
                else if (targetPin is not null) pins[key] = string.Equals(targetPin.ManifestHash, pin.ManifestHash, StringComparison.OrdinalIgnoreCase) ? ("reuse", null) : ("conflict", conflict);
                else if (catalogPin is not null) pins[key] = string.Equals(catalogPin.ManifestHash, pin.ManifestHash, StringComparison.OrdinalIgnoreCase) ? ("reuse", null) : ("conflict", conflict);
                else pins[key] = ("add", null);
            }

            var designs = PlanDesigns(content, out var designMap, out var repin, out var designStates, out var assetPaths);
            PlanData(content, out var dataMap, out var colMap, out var dataUnits, out var columnAdds);
            var sceneChoice = PlanScenes(content);

            // Rows.
            var rowsPlan = PlanRows(content, missing, pins, designs, designMap, repin, dataMap, colMap, sceneChoice, out var rowMap, out var neededDesigns,
                out var neededPins, out var neededData, out var neededColumns, out var rowsResult);
            var layoutsResult = PlanLayouts(content, rowMap, sceneChoice, dataMap, neededData);

            // Skipping a design a chosen row needs.
            foreach (var state in designStates)
                if (state.Choice == Skip && state.Status != "same-content" && neededDesigns.TryGetValue(state.Design.TemplateId, out var rowNames))
                    foreach (var rowName in rowNames) Block(GraphicsShowFileWords.NeedsTemplate(rowName, state.Design.Name));

            // Added dependencies, only when a row or layout that is imported needs them.
            var templates = _doc.Templates.ToList();
            foreach (var pin in content.Templates)
                if (pins[(pin.TemplateId, pin.TemplateVersion)].State == "add" && neededPins.Contains((pin.TemplateId, pin.TemplateVersion)))
                {
                    var definition = _package.Definitions[pin.DefinitionPath];
                    templates.Add(new GraphicsSavedTemplate(pin.TemplateId, pin.TemplateVersion, pin.ManifestHash, definition, ""));
                    CollectAssets(definition, assetPaths);
                }
            var dataSources = _doc.DataSources.ToList();
            var feeds = _doc.Feeds.ToList();
            foreach (var unit in dataUnits)
            {
                if (!neededData.Contains(unit.NewId)) continue;
                if (unit.Source is { } source) dataSources.Add(source with { Id = unit.NewId });
                if (unit.Feed is { } feed)
                {
                    feeds.Add(feed.ToDefinition(1) with { Id = unit.NewId });
                    if (feed.HadSignIn) _notes.Add(GraphicsShowFileWords.AuthorizeFeed(feed.Name));
                    if (feed.AddressLeftOut || feed.Endpoint is null) _notes.Add($"{feed.Name}: {GraphicsShowFileWords.AddressNeeded}.");
                }
            }
            var columns = _doc.SourceColumns.ToList();
            foreach (var (original, newId) in columnAdds)
                if (neededColumns.Contains(newId)) columns.Add(content.SourceColumns.First(c => c.Id == original) with { Id = newId });

            // Settings.
            var palette = PlanSetting("palette", _choices.Palette, content.Palette, _doc.Palette);
            var slots = PlanSetting("slotSettings", _choices.SlotSettings, content.SlotSettings, _doc.SlotSettings);

            // Limits.
            Limit(rowsResult.Count, MaxRows, "rows");
            Limit(layoutsResult.Count, MaxLayouts, "layouts");
            Limit(designs.Count, GraphicsDesignIds.MaxDesigns, "designs");
            Limit(templates.Count, MaxTemplates, "templates");
            Limit(dataSources.Count, MaxDatasets, "datasets");
            Limit(feeds.Count, MaxFeeds, "feeds");
            Limit(columns.Count, GraphicsSourceColumn.MaxColumns, "Sources columns");

            var staged = assetPaths.Where(_package.AssetHashes.ContainsKey).Distinct(StringComparer.Ordinal).Order(StringComparer.Ordinal).ToList();
            var cached = _target.CachedAssets ?? throw new ArgumentException("CachedAssets is required: the 256-file cache limit cannot be judged without it.");
            var fresh = staged.Count(path => !cached.Contains(path, StringComparer.Ordinal));
            var existing = cached.Distinct(StringComparer.Ordinal).Count();
            if (fresh > 0 && existing + fresh > AssetCacheLimit) Block(GraphicsShowFileWords.CacheFull(existing + fresh));

            GraphicsShowDocument? result = null;
            if (_blocking.Count == 0)
            {
                var candidate = _doc with
                {
                    Playlist = rowsResult, ShotLayouts = layoutsResult, Designs = designs, Templates = templates, DataSources = dataSources,
                    Feeds = feeds, SourceColumns = columns, Palette = palette.Value, SlotSettings = slots.Value,
                };
                try
                {
                    // The same one-row-per-graphic rules every playlist save applies, so the next ordinary save is never refused.
                    if (GraphicsPlaylistRules.Refusal(rowsResult) is { } rule) throw new InvalidDataException(rule);
                    GraphicsDocumentStore.ValidateForImport(candidate);
                    if (JsonSerializer.SerializeToUtf8Bytes(candidate, GraphicsDocumentStore.JsonOptions).Length > GraphicsDocumentStore.ByteLimit)
                        throw new InvalidDataException("Graphics document exceeds the 2 MiB limit.");
                    result = candidate;
                }
                catch (InvalidDataException ex) { Block(ex.Message); }
            }
            if (result is null) staged = [];
            return new GraphicsShowImportPlan(_package.PackageSha256, manifest.ShowName, _items, palette.Setting, slots.Setting, rowsPlan,
                _notes.Distinct(StringComparer.Ordinal).ToList(), _blocking, result, staged, _changes + palette.Changed + slots.Changed);
        }

        private void Limit(int count, int max, string things)
        { if (count > max) Block(GraphicsShowFileWords.TooMany(count, things, max)); }

        // ---------------------------------------------------------------- choices

        private string Choose(string key, string fallback, IReadOnlyList<string> allowed)
        {
            if (!_choices.Items.TryGetValue(key, out var value) || value is null) return fallback;
            if (allowed.Contains(value, StringComparer.Ordinal)) return value;
            if (allowed.Count == 0 && value == Skip) return Skip;
            Block(Unknown(key));
            return fallback;
        }

        private static string[] AllowedFor(string status) => status switch
        {
            "new" => [Add, Skip],
            "same-name" => [Add, Replace, Skip],
            _ => [Skip, Add],
        };

        private static string UniqueName(string name, Func<string, bool> taken, int max)
        {
            if (!taken(name)) return name;
            for (var n = 2; ; n++)
            {
                var suffix = $" ({n})";
                var candidate = (name.Length + suffix.Length > max ? name[..(max - suffix.Length)] : name) + suffix;
                if (!taken(candidate)) return candidate;
            }
        }

        private static string UniqueId(string id, Func<string, bool> taken)
        {
            if (!taken(id)) return id;
            for (var n = 2; ; n++)
            {
                var suffix = $"-{n}";
                var candidate = (id.Length + suffix.Length > 48 ? id[..(48 - suffix.Length)] : id) + suffix;
                if (!taken(candidate)) return candidate;
            }
        }

        // ---------------------------------------------------------------- designs

        private sealed record DesignState(GraphicsShowPackageDesign Design, string Status, string Choice);

        private List<GraphicsDesign> PlanDesigns(GraphicsShowPackageContent content, out Dictionary<string, (string Id, int Version)> map,
            out Dictionary<string, int> repin, out List<DesignState> states, out HashSet<string> assetPaths)
        {
            map = new(StringComparer.Ordinal); repin = new(StringComparer.Ordinal); states = []; assetPaths = new(StringComparer.Ordinal);
            var result = _doc.Designs.ToList();
            var minted = new HashSet<string>(StringComparer.Ordinal);
            var written = new Dictionary<string, string>(StringComparer.Ordinal); // package design id -> design id, for designs this import adds or replaces
            bool IdTaken(string id) => minted.Contains(id) || result.Any(d => d.TemplateId == id || d.DesignId == id) ||
                _doc.Templates.Any(t => t.TemplateId == id) || _target.Catalog.Any(t => t.TemplateId == id);
            int MaxVersion(string id) => Math.Max(result.Where(d => d.TemplateId == id).Select(d => d.TemplateVersion).DefaultIfEmpty(0).Max(),
                Math.Max(_doc.Templates.Where(t => t.TemplateId == id).Select(t => t.TemplateVersion).DefaultIfEmpty(0).Max(),
                    _target.Catalog.Where(t => t.TemplateId == id).Select(t => t.TemplateVersion).DefaultIfEmpty(0).Max()));

            foreach (var design in content.Designs)
            {
                var definition = _package.Definitions[design.DefinitionPath];
                var incomingHash = GraphicsShowPackageHash.ItemHash(definition, "templateId", "templateVersion");
                var match = _doc.Designs.FirstOrDefault(d => Norm(d.Name) == Norm(design.Name));
                var status = match is null ? "new"
                    : GraphicsShowPackageHash.ItemHash(match.Definition, "templateId", "templateVersion") == incomingHash ? "same-content" : "same-name";
                var allowed = AllowedFor(status);
                var key = $"design:{design.DesignId}";
                var choice = Choose(key, status == "same-name" || status == "new" ? Add : Skip, allowed);
                var resultName = design.Name;
                switch (choice)
                {
                    case Add:
                    {
                        var keep = !IdTaken(design.TemplateId) && !IdTaken(design.DesignId) && !result.Any(d => Norm(d.Name) == Norm(design.Name));
                        string templateId = design.TemplateId, designId = design.DesignId; var version = design.TemplateVersion;
                        if (!keep)
                        {
                            var existing = result.SelectMany(d => new[] { d.TemplateId, d.DesignId }).Concat(minted)
                                .Concat(_doc.Templates.Select(t => t.TemplateId)).Concat(_target.Catalog.Select(t => t.TemplateId));
                            templateId = designId = GraphicsDesignIds.NewTemplateId(design.Name, existing, _target.Hex6);
                            version = 1;
                        }
                        minted.Add(templateId); minted.Add(designId);
                        resultName = UniqueName(design.Name, n => result.Any(d => Norm(d.Name) == Norm(n)), GraphicsDesignIds.MaxNameLength);
                        result.Add(new GraphicsDesign(designId, resultName, design.Family, templateId, version,
                            keep ? definition : Rewrite(definition, templateId, version), design.Assets, design.UpdatedAt));
                        map[design.TemplateId] = (templateId, version);
                        written[design.DesignId] = designId;
                        CollectAssets(definition, assetPaths); foreach (var a in design.Assets) assetPaths.Add(a.RelativePath);
                        _changes++;
                        break;
                    }
                    case Replace:
                    {
                        var version = MaxVersion(match!.TemplateId) + 1;
                        var index = result.FindIndex(d => d.DesignId == match.DesignId);
                        result[index] = new GraphicsDesign(match.DesignId, match.Name, design.Family, match.TemplateId, version,
                            Rewrite(definition, match.TemplateId, version), design.Assets, design.UpdatedAt) { TileName = match.TileName };
                        written[design.DesignId] = match.DesignId;
                        map[design.TemplateId] = (match.TemplateId, version);
                        repin[match.TemplateId] = version;
                        resultName = match.Name;
                        CollectAssets(definition, assetPaths); foreach (var a in design.Assets) assetPaths.Add(a.RelativePath);
                        _changes++;
                        break;
                    }
                    default:
                        map[design.TemplateId] = status == "same-content" ? (match!.TemplateId, match.TemplateVersion) : (design.TemplateId, design.TemplateVersion);
                        break;
                }
                states.Add(new DesignState(design, status, choice));
                _items.Add(new GraphicsShowImportItem(key, "design", design.Name, status, choice, allowed, null, resultName));
            }
            // W3: a Tile names link is written only when both plates of the pair are written by this import, mapped to their ids here.
            foreach (var design in content.Designs)
            {
                if (design.TileName is not { } link || !written.TryGetValue(design.DesignId, out var id)) continue;
                var at = result.FindIndex(d => d.DesignId == id);
                if (written.TryGetValue(link.PartnerDesignId, out var partner))
                    result[at] = result[at] with { TileName = new GraphicsDesignTileName(link.Variant, partner) };
                else if (result[at].TileName is null)
                    _notes.Add(GraphicsShowFileWords.TileLinkNotImported(result[at].Name)); // the link is dropped, and the operator is told
            }
            return result;
        }

        private static JsonElement Rewrite(JsonElement definition, string templateId, int version)
        {
            var node = JsonNode.Parse(definition.GetRawText())!.AsObject();
            node["templateId"] = templateId; node["templateVersion"] = version;
            using var document = JsonDocument.Parse(node.ToJsonString());
            return document.RootElement.Clone();
        }

        private static void CollectAssets(JsonElement definition, HashSet<string> paths)
        {
            if (definition.ValueKind != JsonValueKind.Object || !definition.TryGetProperty("assets", out var list) || list.ValueKind != JsonValueKind.Array) return;
            foreach (var asset in list.EnumerateArray())
                if (asset.ValueKind == JsonValueKind.Object && asset.TryGetProperty("file", out var file) && file.ValueKind == JsonValueKind.String) paths.Add(file.GetString()!);
        }

        // ---------------------------------------------------------------- datasets, feeds, columns

        private sealed record DataUnit(string OldId, string NewId, GraphicsDataSource? Source, GraphicsShowPackageFeed? Feed);

        private void PlanData(GraphicsShowPackageContent content, out Dictionary<string, string> dataMap, out Dictionary<string, string> colMap,
            out List<DataUnit> units, out List<(string Original, string NewId)> columnAdds)
        {
            dataMap = new(StringComparer.Ordinal); colMap = new(StringComparer.Ordinal); units = []; columnAdds = [];
            var usedData = _doc.DataSources.Select(d => d.Id).Concat(_doc.Feeds.Select(f => f.Id)).ToHashSet(StringComparer.Ordinal);
            var ids = content.DataSources.Select(d => d.Id).Concat(content.Feeds.Select(f => f.Id)).Distinct(StringComparer.Ordinal).ToList();
            foreach (var id in ids)
            {
                var source = content.DataSources.FirstOrDefault(d => d.Id == id);
                var feed = content.Feeds.FirstOrDefault(f => f.Id == id);
                var targetSource = _doc.DataSources.FirstOrDefault(d => d.Id == id);
                var targetFeed = _doc.Feeds.FirstOrDefault(f => f.Id == id);
                if (targetSource is null && targetFeed is null) { dataMap[id] = id; units.Add(new(id, id, source, feed)); usedData.Add(id); continue; }
                var sameSource = source is null || targetSource is not null && GraphicsShowPackageHash.ItemHash(source) == GraphicsShowPackageHash.ItemHash(targetSource);
                var sameFeed = feed is null || targetFeed is not null && FeedHash(feed.ToDefinition(1), feed.AddressLeftOut) == FeedHash(targetFeed, feed.AddressLeftOut);
                if (sameSource && sameFeed) { dataMap[id] = id; continue; }
                var copy = UniqueId(id, usedData.Contains);
                usedData.Add(copy); dataMap[id] = copy; units.Add(new(id, copy, source, feed));
            }
            var usedColumns = _doc.SourceColumns.Select(c => c.Id).ToHashSet(StringComparer.Ordinal);
            foreach (var column in content.SourceColumns)
            {
                var existing = _doc.SourceColumns.FirstOrDefault(c => c.Id == column.Id);
                if (existing is null) { colMap[column.Id] = column.Id; columnAdds.Add((column.Id, column.Id)); usedColumns.Add(column.Id); }
                else if (GraphicsShowPackageHash.ItemHash(existing) == GraphicsShowPackageHash.ItemHash(column)) colMap[column.Id] = column.Id;
                else
                {
                    var copy = UniqueId(column.Id, usedColumns.Contains);
                    usedColumns.Add(copy); colMap[column.Id] = copy; columnAdds.Add((column.Id, copy));
                }
            }
        }

        private static string FeedHash(GraphicsFeedDefinition feed, bool ignoreEndpoint) =>
            GraphicsShowPackageHash.ItemHash(feed, ignoreEndpoint ? [.. FeedVolatile, "endpoint"] : FeedVolatile);

        // ---------------------------------------------------------------- scenes

        private Dictionary<string, string> PlanScenes(GraphicsShowPackageContent content)
        {
            var chosen = new Dictionary<string, string>(StringComparer.Ordinal);
            _sceneMatches.Clear();
            foreach (var scene in _package.Manifest.Scenes)
            {
                var matches = _target.Scenes.Where(t => Norm(t.Value) == Norm(scene.SceneName)).Select(t => t.Key).ToList();
                var matched = Norm(scene.SceneName).Length > 0 && matches.Count == 1 ? matches[0] : null;
                var choice = matched ?? Drop;
                if (_choices.Scenes.TryGetValue(scene.SceneId, out var picked) && picked is not null) choice = picked;
                if (choice != Drop && !_target.Scenes.ContainsKey(choice)) { Block($"Scene {choice} is not in this show."); choice = matched ?? Drop; }
                chosen[scene.SceneId] = choice;
                var usedBy = content.Rows.Where(r => r.SceneTies?.Scenes.Any(t => t.SceneId == scene.SceneId) == true).Select(r => r.Name)
                    .Concat(content.ShotLayouts.Where(l => l.SceneId == scene.SceneId).Select(l => l.Name)).ToList();
                _sceneMatches.Add(new GraphicsShowSceneMatch(scene.SceneId, scene.SceneName, matched, choice, usedBy));
            }
            return chosen;
        }

        private readonly List<GraphicsShowSceneMatch> _sceneMatches = [];

        // ---------------------------------------------------------------- rows

        private List<GraphicsShowSceneMatch> PlanRows(GraphicsShowPackageContent content, Dictionary<(string, int), string> missing,
            Dictionary<(string, int), (string State, string? Reason)> pins, IReadOnlyList<GraphicsDesign> designs, Dictionary<string, (string Id, int Version)> designMap, Dictionary<string, int> repin,
            Dictionary<string, string> dataMap, Dictionary<string, string> colMap, Dictionary<string, string> sceneChoice,
            out Dictionary<string, string?> rowMap, out Dictionary<string, List<string>> neededDesigns, out HashSet<(string, int)> neededPins,
            out HashSet<string> neededData, out HashSet<string> neededColumns, out List<GraphicsPlaylistRow> rows)
        {
            rowMap = new(StringComparer.Ordinal); neededDesigns = new(StringComparer.Ordinal); neededPins = []; neededData = new(StringComparer.Ordinal);
            neededColumns = new(StringComparer.Ordinal);
            // Target rows pinned to a replaced design move to its new version first; matching then sees them as they will be.
            var rowList = _doc.Playlist.Select(r => Repin(r, repin)).ToList();
            var baseline = rowList.ToList();
            var replacedRows = new HashSet<string>(StringComparer.Ordinal);

            foreach (var original in content.Rows)
            {
                var key = $"row:{original.Id}";
                var refs = Refs(original).ToList();
                // W3: the Tile names compact pin never refuses the row; it is vouched for (or dropped with a note) after the remap.
                (string, int)? compactRef = original.TileCompact is { } packageCompact ? (packageCompact.TemplateId, packageCompact.TemplateVersion) : null;
                string? refusal = null;
                foreach (var reference in refs)
                {
                    if (reference == compactRef) continue;
                    if (missing.TryGetValue(reference, out var reason)) { refusal = reason; break; }
                    if (pins.TryGetValue(reference, out var pin) && pin.State == "conflict") { refusal = pin.Reason; break; }
                }
                if (refusal is not null)
                {
                    rowMap[original.Id] = null;
                    _items.Add(new GraphicsShowImportItem(key, "row", original.Name, "new", Skip, [], refusal, original.Name));
                    Choose(key, Skip, []);
                    continue;
                }

                var notes = new List<string>();
                var row = Remap(original, designMap, dataMap, colMap, sceneChoice, notes);
                if (row.TileCompact is not null && !CompactVouched(row, designs, content))
                {
                    row = row with { TileCompact = null };
                    notes.Add(compactRef is { } gone && content.Designs.All(d => d.TemplateId != gone.Item1) ? GraphicsShowFileWords.TileCompactMissing : GraphicsShowFileWords.TileCompactNotImported);
                    if (compactRef is { } dropped) refs.Remove(dropped);
                }
                var match = baseline.FirstOrDefault(r => Norm(r.Name) == Norm(row.Name));
                // A row that is not Tile names never replaces the Tile names row by name (that converted it, owner bug 2026-11-30): it arrives as new.
                if (match is { Kind: GraphicsPlaylistRow.TileNames } && row.Kind != GraphicsPlaylistRow.TileNames) match = null;

                // One row drives one graphic: an incoming Caption, Tile names, Web page (same browser source) or show-engine feed row whose graphic a
                // row here already drives can only replace that row or be skipped. When that row was itself brought by this import, it is refused.
                var driver = rowList.FirstOrDefault(r => GraphicsPlaylistRules.SameGraphic(row, r));
                if (driver is not null && (!baseline.Any(b => b.Id == driver.Id) || replacedRows.Contains(driver.Id)))
                {
                    rowMap[original.Id] = null;
                    _items.Add(new GraphicsShowImportItem(key, "row", original.Name, "new", Skip, [], GraphicsShowFileWords.OneRowInImport(GraphicsPlaylistRules.Describe(row)), original.Name));
                    Choose(key, Skip, []);
                    continue;
                }
                if (driver is not null) match = baseline.First(b => b.Id == driver.Id);
                var sameContent = match is not null &&
                    GraphicsShowPackageHash.ItemHash(row, "id") == GraphicsShowPackageHash.ItemHash(match with { ImagePath = null }, "id");
                var status = match is null ? "new" : sameContent ? "same-content" : driver is null || Norm(match.Name) == Norm(row.Name) ? "same-name" : "same-graphic";
                var allowed = driver is null ? AllowedFor(status) : sameContent ? [Skip] : [Replace, Skip];
                var askedAdd = driver is not null && _choices.Items.TryGetValue(key, out var asked) && asked == Add;
                if (askedAdd) Block(GraphicsShowFileWords.OneRowDrivesGraphic(row.Name, GraphicsPlaylistRules.Describe(row), driver!.Name));
                var choice = askedAdd ? Skip : Choose(key, status == "same-content" || driver is not null ? Skip : Add, allowed);
                if (driver is not null && !sameContent) _notes.Add(GraphicsShowFileWords.OneRowDrivesGraphic(row.Name, GraphicsPlaylistRules.Describe(row), driver.Name));
                if (choice == Replace && !replacedRows.Add(match!.Id)) { choice = Add; notes.Add(GraphicsShowFileWords.ReplacedAlready(row.Name)); }
                var resultName = row.Name;
                if (choice == Skip) rowMap[original.Id] = match?.Id;
                else
                {
                    var replacing = choice == Replace ? match : null;
                    var others = rowList.Where(r => replacing is null || r.Id != replacing.Id).ToList();
                    string id;
                    if (replacing is not null) { id = replacing.Id; resultName = row.Name; }
                    else
                    {
                        resultName = UniqueName(row.Name, n => rowList.Any(r => Norm(r.Name) == Norm(n)), 128);
                        id = UniqueId(row.Id, candidate => rowList.Any(r => r.Id == candidate));
                    }
                    row = row with { Id = id, Name = resultName };
                    if (row.Hotkey.Length > 0 && others.FirstOrDefault(r => string.Equals(r.Hotkey, row.Hotkey, StringComparison.OrdinalIgnoreCase)) is { } holder)
                    {
                        notes.Add(GraphicsShowFileWords.NoHotkey(resultName, row.Hotkey, holder.Name));
                        row = row with { Hotkey = "" };
                    }
                    if (row.Kind == GraphicsPlaylistRow.WebPage && row.BrowserSourceId is { } source) notes.Add(GraphicsShowFileWords.WebPageSource(resultName, source));
                    if (replacing is not null) rowList[rowList.FindIndex(r => r.Id == replacing.Id)] = row; else rowList.Add(row);
                    rowMap[original.Id] = id;
                    _notes.AddRange(notes);
                    _changes++;
                    foreach (var reference in refs)
                    {
                        // The package's own reference decides which design a row needs; the remapped one decides which pin.
                        if (!neededDesigns.TryGetValue(reference.Item1, out var names)) neededDesigns[reference.Item1] = names = [];
                        names.Add(resultName);
                    }
                    foreach (var reference in Refs(row)) neededPins.Add(reference);
                    if (row.DataBinding is { } binding) neededData.Add(binding.SourceId);
                    foreach (var column in row.SourceMappings.Values) neededColumns.Add(column);
                }
                _items.Add(new GraphicsShowImportItem(key, "row", original.Name, status, choice, allowed, null, resultName));
            }
            rows = rowList;
            return _sceneMatches;
        }

        /// <summary>W3: a Tile names row keeps its compact pin only when the pinned design is in the result as the compact plate linked both ways
        /// to the row's full design, at a version the result can install (the design's own version or a template pin). Anything else would
        /// leave a row that refuses every playlist save (<see cref="GraphicsTileNamesEdits.SaveRefusal"/>) or a compact that a core restart
        /// silently fails to reinstall.</summary>
        private bool CompactVouched(GraphicsPlaylistRow row, IReadOnlyList<GraphicsDesign> designs, GraphicsShowPackageContent content)
        {
            if (row.TileCompact is not { } pin) return true;
            var compact = designs.FirstOrDefault(d => d.TemplateId == pin.TemplateId);
            var full = designs.FirstOrDefault(d => d.TemplateId == row.TemplateId);
            return compact?.TileName is { Variant: "compact" } compactLink && full?.TileName is { Variant: "full" } fullLink &&
                compactLink.PartnerDesignId == full.DesignId && fullLink.PartnerDesignId == compact.DesignId &&
                (compact.TemplateVersion == pin.TemplateVersion || _doc.Templates.Any(t => t.TemplateId == pin.TemplateId && t.TemplateVersion == pin.TemplateVersion) ||
                    content.Templates.Any(t => t.TemplateId == pin.TemplateId && t.TemplateVersion == pin.TemplateVersion));
        }

        private static IEnumerable<(string, int)> Refs(GraphicsPlaylistRow row)
        {
            if (row.TemplateId.Length > 0) yield return (row.TemplateId, row.TemplateVersion);
            if (row.Image is { } image && !(image.TemplateId == row.TemplateId && image.TemplateVersion == row.TemplateVersion)) yield return (image.TemplateId, image.TemplateVersion);
            if (row.TileCompact is { } compact) yield return (compact.TemplateId, compact.TemplateVersion); // W3: the Tile names compact pin
        }

        private static GraphicsPlaylistRow Repin(GraphicsPlaylistRow row, Dictionary<string, int> repin)
        {
            if (repin.Count == 0) return row;
            if (row.TemplateId.Length > 0 && repin.TryGetValue(row.TemplateId, out var version)) row = row with { TemplateVersion = version };
            if (row.Image is { } image && repin.TryGetValue(image.TemplateId, out var imageVersion)) row = row with { Image = image with { TemplateVersion = imageVersion } };
            if (row.TileCompact is { } compact && repin.TryGetValue(compact.TemplateId, out var compactVersion)) row = row with { TileCompact = compact with { TemplateVersion = compactVersion } };
            return row;
        }

        private GraphicsPlaylistRow Remap(GraphicsPlaylistRow row, Dictionary<string, (string Id, int Version)> designMap, Dictionary<string, string> dataMap,
            Dictionary<string, string> colMap, Dictionary<string, string> sceneChoice, List<string> notes)
        {
            if (row.TemplateId.Length > 0 && designMap.TryGetValue(row.TemplateId, out var mapped)) row = row with { TemplateId = mapped.Id, TemplateVersion = mapped.Version };
            if (row.Image is { } image && designMap.TryGetValue(image.TemplateId, out var imageMapped))
                row = row with { Image = image with { TemplateId = imageMapped.Id, TemplateVersion = imageMapped.Version } };
            if (row.TileCompact is { } compact && designMap.TryGetValue(compact.TemplateId, out var compactMapped))
                row = row with { TileCompact = new GraphicsTemplateRef(compactMapped.Id, compactMapped.Version) };
            if (row.DataBinding is { } binding && dataMap.TryGetValue(binding.SourceId, out var data)) row = row with { DataBinding = binding with { SourceId = data } };
            if (row.SourceMappings.Count > 0)
                row = row with { SourceMappings = row.SourceMappings.ToDictionary(p => p.Key, p => colMap.TryGetValue(p.Value, out var c) ? c : p.Value, StringComparer.Ordinal) };
            if (row.SceneTies is { } ties)
            {
                var kept = new List<GraphicsSceneTie>();
                foreach (var tie in ties.Scenes)
                    if (sceneChoice.TryGetValue(tie.SceneId, out var choice) && choice != Drop && _target.Scenes.TryGetValue(choice, out var liveName) &&
                        !kept.Any(k => k.SceneId == choice))
                        kept.Add(new GraphicsSceneTie(choice, liveName));
                if (kept.Count == 0) { row = row with { SceneTies = null }; notes.Add(GraphicsShowFileWords.TieDropped(row.Name)); }
                else row = row with { SceneTies = ties with { Scenes = kept } };
            }
            return row;
        }

        // ---------------------------------------------------------------- layouts

        private List<ShotLayout> PlanLayouts(GraphicsShowPackageContent content, Dictionary<string, string?> rowMap, Dictionary<string, string> sceneChoice,
            Dictionary<string, string> dataMap, HashSet<string> neededData)
        {
            var layouts = _doc.ShotLayouts.ToList();
            var baseline = layouts.ToList();
            var replacedLayouts = new HashSet<string>(StringComparer.Ordinal);
            foreach (var original in content.ShotLayouts)
            {
                var key = $"layout:{original.Id}";
                var notes = new List<string>();
                var sceneId = original.SceneId;
                if (sceneId.Length > 0)
                {
                    if (sceneChoice.TryGetValue(sceneId, out var choice) && choice != Drop) sceneId = choice;
                    else { sceneId = ""; notes.Add(GraphicsShowFileWords.LayoutSceneDropped(original.Name)); }
                }
                var rowIds = new List<string>(); var idMap = new Dictionary<string, string>(StringComparer.Ordinal);
                foreach (var id in original.RowIds)
                {
                    if (rowMap.TryGetValue(id, out var mapped) && mapped is not null)
                    {
                        if (!rowIds.Contains(mapped)) rowIds.Add(mapped);
                        idMap.TryAdd(id, mapped);
                    }
                    else notes.Add(GraphicsShowFileWords.LayoutLostRow(original.Name, content.Rows.FirstOrDefault(r => r.Id == id)?.Name ?? id));
                }
                var settings = new Dictionary<string, ShotLayoutRowSettings>(StringComparer.Ordinal);
                foreach (var (rowId, rowSettings) in original.RowSettings)
                    if (idMap.TryGetValue(rowId, out var mapped) && !settings.ContainsKey(mapped))
                        settings[mapped] = rowSettings.DataPin is { } pin && dataMap.TryGetValue(pin.SourceId, out var data) ? rowSettings with { DataPin = pin with { SourceId = data } } : rowSettings;
                var layout = original with { SceneId = sceneId, RowIds = rowIds, RowSettings = settings };

                var match = baseline.FirstOrDefault(l => Norm(l.Name) == Norm(layout.Name));
                var status = match is null ? "new" : GraphicsShowPackageHash.ItemHash(layout, "id") == GraphicsShowPackageHash.ItemHash(match, "id") ? "same-content" : "same-name";
                var allowed = AllowedFor(status);
                var choice2 = Choose(key, status == "same-content" ? Skip : Add, allowed);
                if (choice2 == Replace && !replacedLayouts.Add(match!.Id)) { choice2 = Add; notes.Add(GraphicsShowFileWords.ReplacedAlready(layout.Name)); }
                var resultName = layout.Name;
                if (choice2 != Skip)
                {
                    var replacing = choice2 == Replace ? match : null;
                    string id;
                    if (replacing is not null) id = replacing.Id;
                    else
                    {
                        resultName = UniqueName(layout.Name, n => layouts.Any(l => Norm(l.Name) == Norm(n)), 128);
                        id = UniqueId(layout.Id, candidate => layouts.Any(l => l.Id == candidate));
                    }
                    layout = layout with { Id = id, Name = resultName };
                    if (layout.Hotkey.Length > 0 && layouts.FirstOrDefault(l => string.Equals(l.Hotkey, layout.Hotkey, StringComparison.OrdinalIgnoreCase) && (replacing is null || l.Id != replacing.Id)) is { } holder)
                    {
                        notes.Add(GraphicsShowFileWords.NoHotkey(resultName, layout.Hotkey, holder.Name));
                        layout = layout with { Hotkey = "" };
                    }
                    if (replacing is not null) layouts[layouts.FindIndex(l => l.Id == replacing.Id)] = layout; else layouts.Add(layout);
                    _notes.AddRange(notes);
                    _changes++;
                    foreach (var rowSettings in layout.RowSettings.Values) if (rowSettings.DataPin is { } pin) neededData.Add(pin.SourceId);
                }
                _items.Add(new GraphicsShowImportItem(key, "layout", original.Name, status, choice2, allowed, null, resultName));
            }
            return layouts;
        }

        // ---------------------------------------------------------------- palette, slot settings

        private (GraphicsShowImportSetting Setting, T? Value, int Changed) PlanSetting<T>(string name, string? chosen, T? incoming, T? current) where T : class
        {
            var same = current is not null && incoming is not null && GraphicsShowPackageHash.ItemHash(current) == GraphicsShowPackageHash.ItemHash(incoming);
            var status = same ? "same-content" : "different";
            var choice = chosen ?? (current is null ? Replace : Keep);
            if (chosen is not null and not (Replace or Keep)) choice = current is null ? Replace : Keep;
            var replace = choice == Replace && incoming is not null;
            var changed = replace && !same ? 1 : 0;
            return (new GraphicsShowImportSetting(status, choice), replace ? incoming : current, changed);
        }
    }
}
