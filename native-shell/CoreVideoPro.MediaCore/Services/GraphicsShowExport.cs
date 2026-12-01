using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>What to export. <paramref name="RowIds"/> null = the whole show. <paramref name="LeaveOutAddress"/> overrides, per feed id,
/// the detected default (see <see cref="GraphicsShowFeedAddresses.ShouldLeaveOut"/>).</summary>
public sealed record GraphicsShowExportOptions(string ShowName, IReadOnlyCollection<string>? RowIds,
    IReadOnlyDictionary<string, bool>? LeaveOutAddress = null);

public sealed record GraphicsShowExportContext(IReadOnlyList<NativeGraphicsTemplate> Catalog, IReadOnlyList<NativeGraphicsPackStatus> Packs,
    IReadOnlyDictionary<string, string> LiveSceneNames, GraphicsPalette EffectivePalette, string AppVersion, DateTimeOffset Now,
    // F.0 fix I1: the shell is still fetching template rows the core lists (NativeGraphicsState.TemplatesComplete false).
    bool CatalogLoading = false);

public sealed record GraphicsShowExportDefinition(string Path, JsonElement Definition, string PackageRoot);

/// <summary><see cref="Path"/> is the package entry (assets/&lt;sha&gt;.&lt;real extension&gt;). <see cref="SourcePath"/> is the file as the
/// definition or design names it, relative to <see cref="PackageRoot"/>; an empty root resolves only the built-in logo (see GraphicsPackageWriter.OpenAsset); real files need a real root.</summary>
public sealed record GraphicsShowExportAsset(string Path, string Sha256, string PackageRoot, string SourcePath);

/// <summary>One feed's address as the export summary lists it, with whether it will be left out of the file.</summary>
public sealed record GraphicsShowFeedAddress(string FeedId, string Name, string Address, bool LeaveOutAddress);

public sealed record GraphicsShowExportPlan(GraphicsShowManifest Manifest, GraphicsShowPackageContent Content,
    IReadOnlyList<GraphicsShowExportDefinition> Definitions, IReadOnlyList<GraphicsShowExportAsset> Assets, IReadOnlyList<string> Notes, string? Refusal)
{
    /// <summary>Every included feed's address and its LeaveOutAddress state, for the export summary.</summary>
    public IReadOnlyList<GraphicsShowFeedAddress> FeedAddresses { get; init; } = [];
}

/// <summary>Whether a feed address probably carries a secret. Default for "leave the address out".</summary>
public static class GraphicsShowFeedAddresses
{
    private static readonly string[] SecretWords = ["key", "token", "secret", "sig", "auth", "password", "apikey", "access_token"];

    public static bool ShouldLeaveOut(string? endpoint)
    {
        if (string.IsNullOrWhiteSpace(endpoint)) return false;
        if (!Uri.TryCreate(endpoint, UriKind.Absolute, out var uri)) return true; // cannot inspect it, so do not ship it by default
        if (uri.UserInfo.Length > 0) return true;
        var query = uri.Query.TrimStart('?');
        if (query.Length == 0) return false;
        foreach (var pair in query.Split('&', StringSplitOptions.RemoveEmptyEntries))
        {
            var eq = pair.IndexOf('=');
            var name = Uri.UnescapeDataString(eq < 0 ? pair : pair[..eq]).ToLowerInvariant();
            if (SecretWords.Any(word => name.Contains(word, StringComparison.Ordinal))) return true;
        }
        return false;
    }

    public static string Host(string? endpoint) => Uri.TryCreate(endpoint, UriKind.Absolute, out var uri) && uri.Host.Length > 0 ? uri.Host : "unknown";
}

public static class GraphicsShowExport
{
    public static GraphicsShowExportPlan Select(GraphicsShowDocument document, GraphicsShowExportOptions options, GraphicsShowExportContext context)
    {
        var rows = new List<GraphicsPlaylistRow>();
        if (options.RowIds is null) rows.AddRange(document.Playlist);
        else
        {
            foreach (var id in options.RowIds)
                if (!document.Playlist.Any(r => r.Id == id)) return Refused(options, context, GraphicsShowFileWords.RowMissing(id));
            rows.AddRange(document.Playlist.Where(r => options.RowIds.Contains(r.Id)));
        }
        // With no live catalog (the media core is stopped or restarting) a pin cannot be told apart from a style pack template, and a built-in
        // row would read as a template that is gone. Say what is really needed instead.
        if (context.Catalog.Count == 0 && GraphicsBuiltInTemplates.NeedsCatalog(document, options.RowIds))
            return Refused(options, context, GraphicsShowFileWords.CoreNeededForExport);

        var designs = new List<GraphicsDesign>();
        var pins = new List<GraphicsSavedTemplate>();
        var catalogTemplates = new List<NativeGraphicsTemplate>();
        var builtIns = new List<GraphicsShowTemplateRef>();
        foreach (var row in rows)
        {
            foreach (var (id, version) in row.TemplateRefs()) // template, image and the Tile names compact pin (W3)
            {
                if (document.Designs.FirstOrDefault(d => d.TemplateId == id && d.TemplateVersion == version) is { } design)
                { if (!designs.Contains(design)) designs.Add(design); continue; }
                // F.0 fix I1: with rows still arriving, "not in the catalog" proves nothing (a pack template would be copied as a pin, or
                // called gone). Say so instead; the file service has already waited briefly.
                if (context.CatalogLoading) return Refused(options, context, GraphicsShowFileWords.CatalogLoading);
                // Built-ins before pins: an ordinary playlist save pins every installed template it sees, curated looks and pack templates included,
                // and those are referenced (with their pack), never copied.
                var entry = context.Catalog.FirstOrDefault(t => t.TemplateId == id && t.TemplateVersion == version);
                if ((entry is not null && GraphicsBuiltInTemplates.Is(entry)) || GraphicsBuiltInTemplates.IsCoreBuiltIn(id, version))
                {
                    var packId = entry?.Pack?.Id;
                    var packVersion = packId is null ? null : context.Packs.FirstOrDefault(p => p.Id == packId)?.Version;
                    var reference = new GraphicsShowTemplateRef(id, version, packId, packVersion);
                    if (!builtIns.Contains(reference)) builtIns.Add(reference);
                    continue;
                }
                if (document.Templates.FirstOrDefault(t => t.TemplateId == id && t.TemplateVersion == version) is { } pin)
                { if (!pins.Contains(pin)) pins.Add(pin); continue; }
                if (entry is { Definition: not null })
                { if (!catalogTemplates.Contains(entry)) catalogTemplates.Add(entry); continue; }
                return Refused(options, context, GraphicsShowFileWords.TemplateGone(row.Name, id, version));
            }
        }

        // Definitions, with their package roots, and the assets they carry.
        var definitions = new List<GraphicsShowExportDefinition>();
        var packageDesigns = new List<GraphicsShowPackageDesign>();
        var packageTemplates = new List<GraphicsShowPackageTemplate>();
        var assets = new Dictionary<string, GraphicsShowExportAsset>(StringComparer.Ordinal);
        foreach (var design in designs)
        {
            var path = GraphicsShowPackageFormat.TemplatePath(design.TemplateId, design.TemplateVersion);
            var root = design.PackageRoot ?? "";
            definitions.Add(new(path, design.Definition, root));
            // W3: a Tile names link travels only with its partner, so an imported plate is never linked to a design the file lacks.
            var link = design.TileName is { } tileName && designs.Any(d => d.DesignId == tileName.PartnerDesignId) ? tileName : null;
            packageDesigns.Add(new(design.DesignId, design.Name, design.Family, design.TemplateId, design.TemplateVersion, path, design.Assets, design.UpdatedAt) { TileName = link });
            foreach (var asset in design.Assets)
                if (!AddAsset(assets, asset.Sha256, Path.GetExtension(asset.RelativePath), root, asset.RelativePath)) return Refused(options, context, $"The design {design.Name} has an image entry that is not valid.");
            if (!CollectDefinitionAssets(design.Definition, root, assets)) return Refused(options, context, $"The design {design.Name} has an image entry that is not valid.");
        }
        foreach (var pin in pins)
        {
            var path = GraphicsShowPackageFormat.TemplatePath(pin.TemplateId, pin.TemplateVersion);
            definitions.Add(new(path, pin.Definition, pin.PackageRoot));
            packageTemplates.Add(new(pin.TemplateId, pin.TemplateVersion, pin.ManifestHash, path));
            if (!CollectDefinitionAssets(pin.Definition, pin.PackageRoot, assets)) return Refused(options, context, $"The template {pin.TemplateId} has an image entry that is not valid.");
        }
        foreach (var entry in catalogTemplates)
        {
            var path = GraphicsShowPackageFormat.TemplatePath(entry.TemplateId, entry.TemplateVersion);
            definitions.Add(new(path, entry.Definition!.Value, entry.PackageRoot));
            packageTemplates.Add(new(entry.TemplateId, entry.TemplateVersion, entry.ManifestHash, path));
            if (!CollectDefinitionAssets(entry.Definition.Value, entry.PackageRoot, assets)) return Refused(options, context, $"The template {entry.TemplateId} has an image entry that is not valid.");
        }

        // Layouts, scenes.
        var layouts = options.RowIds is null ? document.ShotLayouts.ToList() : [];
        var scenes = new List<GraphicsShowSceneRef>();
        void AddScene(string sceneId, string? storedName)
        {
            if (string.IsNullOrEmpty(sceneId)) return;
            var name = context.LiveSceneNames.TryGetValue(sceneId, out var live) ? live : storedName ?? "";
            var index = scenes.FindIndex(s => s.SceneId == sceneId);
            if (index < 0) scenes.Add(new(sceneId, name));
            else if (scenes[index].SceneName.Length == 0 && name.Length > 0) scenes[index] = new(sceneId, name);
        }
        foreach (var row in rows) if (row.SceneTies is { } ties) foreach (var tie in ties.Scenes) AddScene(tie.SceneId, tie.SceneName);
        foreach (var layout in layouts) AddScene(layout.SceneId, null);

        // Data dependencies.
        var dataSources = new List<GraphicsDataSource>();
        var feedsIn = new List<GraphicsFeedDefinition>();
        var columns = new List<GraphicsSourceColumn>();
        void AddDataset(string sourceId)
        {
            if (document.DataSources.FirstOrDefault(d => d.Id == sourceId) is { } source && !dataSources.Contains(source)) dataSources.Add(source);
            if (document.Feeds.FirstOrDefault(f => f.Id == sourceId) is { } feed && !feedsIn.Contains(feed)) feedsIn.Add(feed);
        }
        foreach (var row in rows)
        {
            if (row.DataBinding is { } binding) AddDataset(binding.SourceId);
            foreach (var columnId in row.SourceMappings.Values)
                if (document.SourceColumns.FirstOrDefault(c => c.Id == columnId) is { } column && !columns.Contains(column)) columns.Add(column);
        }
        foreach (var layout in layouts)
            foreach (var settings in layout.RowSettings.Values)
                if (settings.DataPin is { } pin) AddDataset(pin.SourceId);

        // Feeds: never a credential, never enabled; the address is left out when it probably carries a secret.
        var notes = new List<string>();
        var feedAddresses = new List<GraphicsShowFeedAddress>();
        var feeds = new List<GraphicsShowPackageFeed>();
        foreach (var feed in feedsIn)
        {
            var leaveOut = options.LeaveOutAddress is not null && options.LeaveOutAddress.TryGetValue(feed.Id, out var chosen)
                ? chosen : GraphicsShowFeedAddresses.ShouldLeaveOut(feed.Endpoint);
            feedAddresses.Add(new(feed.Id, feed.Name, feed.Endpoint, leaveOut));
            feeds.Add(new(feed.Id, feed.Name, feed.Format, leaveOut ? null : feed.Endpoint, feed.KeyColumn, leaveOut, feed.PollSeconds, feed.CredentialReference is not null) { Mapping = feed.Mapping });
            notes.Add(leaveOut ? GraphicsShowFileWords.FeedAddressLeftOut(feed.Name)
                : GraphicsShowFileWords.FeedAddressIncluded(feed.Name, GraphicsShowFeedAddresses.Host(feed.Endpoint)));
            if (feed.CredentialReference is not null) notes.Add(GraphicsShowFileWords.AuthorizeFeedOnOtherPc(feed.Name));
        }

        var exportedRows = rows.Select(GraphicsShowPackageRows.ForExport).ToList();
        var palette = document.Palette ?? context.EffectivePalette;
        var slotSettings = document.SlotSettings ?? new GraphicsSlotSettings();
        var content = new GraphicsShowPackageContent
        {
            Rows = exportedRows, ShotLayouts = layouts, Palette = palette, SlotSettings = slotSettings,
            Designs = packageDesigns, Templates = packageTemplates, DataSources = dataSources, Feeds = feeds, SourceColumns = columns,
        };

        var items = new List<GraphicsShowManifestItem>();
        foreach (var row in exportedRows) items.Add(new($"row:{row.Id}", "row", row.Name, GraphicsShowPackageHash.ItemHash(row, "id")));
        foreach (var layout in layouts) items.Add(new($"layout:{layout.Id}", "layout", layout.Name, GraphicsShowPackageHash.ItemHash(layout, "id")));
        foreach (var design in designs) items.Add(new($"design:{design.DesignId}", "design", design.Name, GraphicsShowPackageHash.ItemHash(design.Definition, "templateId", "templateVersion")));
        foreach (var template in packageTemplates)
        {
            var definition = definitions.First(d => d.Path == template.DefinitionPath).Definition;
            items.Add(new($"template:{template.TemplateId}@{template.TemplateVersion}", "template", template.TemplateId, GraphicsShowPackageHash.ItemHash(definition)));
        }
        foreach (var source in dataSources) items.Add(new($"dataset:{source.Id}", "dataset", source.Name, GraphicsShowPackageHash.ItemHash(source)));
        foreach (var feed in feeds) items.Add(new($"feed:{feed.Id}", "feed", feed.Name, GraphicsShowPackageHash.ItemHash(feed)));
        foreach (var column in columns) items.Add(new($"sourceColumn:{column.Id}", "sourceColumn", column.Label, GraphicsShowPackageHash.ItemHash(column)));
        items.Add(new("palette", "palette", "Palette", GraphicsShowPackageHash.ItemHash(palette)));
        items.Add(new("slotSettings", "slotSettings", "Slot settings", GraphicsShowPackageHash.ItemHash(slotSettings)));

        var manifest = new GraphicsShowManifest
        {
            // Format 1 unless the file uses a 1.3.0-only field, so a 1.2.0 app reads every file that does not need 1.3.0.
            FormatVersion = packageDesigns.Any(d => d.TileName is not null) || exportedRows.Any(r => r.TileCompact is not null) ? 2 : GraphicsShowPackageFormat.OldestReadable,
            AppVersion = context.AppVersion, ShowName = options.ShowName, ExportedAt = context.Now,
            Items = items, Scenes = scenes, BuiltInTemplates = builtIns,
            Fonts = GraphicsShowFonts.Classify(definitions.Select(d => d.Definition), context.Catalog, context.Packs),
        };
        return new(manifest, content, definitions, assets.Values.ToList(), notes, null) { FeedAddresses = feedAddresses };
    }

    private static GraphicsShowExportPlan Refused(GraphicsShowExportOptions options, GraphicsShowExportContext context, string reason) =>
        new(new GraphicsShowManifest { AppVersion = context.AppVersion, ShowName = options.ShowName, ExportedAt = context.Now },
            new GraphicsShowPackageContent(), [], [], [], reason);

    private static bool CollectDefinitionAssets(JsonElement definition, string root, Dictionary<string, GraphicsShowExportAsset> assets)
    {
        if (definition.ValueKind != JsonValueKind.Object || !definition.TryGetProperty("assets", out var list)) return true;
        if (list.ValueKind != JsonValueKind.Array) return false;
        foreach (var asset in list.EnumerateArray())
        {
            if (asset.ValueKind != JsonValueKind.Object || !asset.TryGetProperty("file", out var file) || file.ValueKind != JsonValueKind.String ||
                !asset.TryGetProperty("sha256", out var hash) || hash.ValueKind != JsonValueKind.String) return false;
            if (!AddAsset(assets, hash.GetString()!, Path.GetExtension(file.GetString()!), root, file.GetString()!)) return false;
        }
        return true;
    }

    private static bool AddAsset(Dictionary<string, GraphicsShowExportAsset> assets, string sha, string extension, string root, string sourcePath)
    {
        sha = sha.ToLowerInvariant();
        extension = extension.ToLowerInvariant();
        if (sha.Length != 64 || !sha.All(Uri.IsHexDigit) || !GraphicsShowPackageFormat.AssetExtensions.Contains(extension)) return false;
        // Keyed by the package path: the same bytes under two extensions are two entries, so no definition loses its reference.
        var path = $"assets/{sha}{extension}";
        assets.TryAdd(path, new(path, sha, root, sourcePath));
        return true;
    }
}

public static class GraphicsShowFonts
{
    public static readonly IReadOnlySet<string> WindowsStock = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
    {
        "Segoe UI", "Segoe UI Semibold", "Segoe UI Light", "Segoe UI Black", "Arial", "Arial Black", "Calibri", "Cambria", "Consolas",
        "Courier New", "Georgia", "Tahoma", "Times New Roman", "Trebuchet MS", "Verdana", "Selawik",
    };

    public static IReadOnlyList<GraphicsShowFontRef> Classify(IEnumerable<JsonElement> definitions, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<NativeGraphicsPackStatus> packs)
    {
        var packFonts = new Dictionary<string, (string PackId, string? Version)>(StringComparer.OrdinalIgnoreCase);
        foreach (var template in catalog)
        {
            if (template.Pack is not { } pack || template.Definition is not { } definition) continue;
            var version = packs.FirstOrDefault(p => p.Id == pack.Id)?.Version;
            foreach (var family in Fonts(definition)) packFonts.TryAdd(family, (pack.Id, version));
        }
        var families = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var definition in definitions) foreach (var family in Fonts(definition)) families.Add(family);
        return families.OrderBy(f => f, StringComparer.OrdinalIgnoreCase).Select(family =>
            packFonts.TryGetValue(family, out var found) ? new GraphicsShowFontRef(family, "pack", found.PackId, found.Version)
            : WindowsStock.Contains(family) ? new GraphicsShowFontRef(family, "windows", null, null)
            : new GraphicsShowFontRef(family, "left-out", null, null)).ToList();
    }

    private static IEnumerable<string> Fonts(JsonElement element)
    {
        switch (element.ValueKind)
        {
            case JsonValueKind.Object:
                foreach (var property in element.EnumerateObject())
                {
                    if (property.Name == "font" && property.Value.ValueKind == JsonValueKind.String && property.Value.GetString() is { Length: > 0 } family) yield return family;
                    else foreach (var nested in Fonts(property.Value)) yield return nested;
                }
                break;
            case JsonValueKind.Array:
                foreach (var item in element.EnumerateArray()) foreach (var nested in Fonts(item)) yield return nested;
                break;
        }
    }
}

public static class GraphicsShowFileNames
{
    private static readonly HashSet<string> Devices = new(StringComparer.OrdinalIgnoreCase)
    {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
    };

    public static string Safe(string showName)
    {
        var invalid = Path.GetInvalidFileNameChars();
        var builder = new StringBuilder();
        foreach (var c in showName ?? "")
        {
            var bad = char.IsControl(c) || Array.IndexOf(invalid, c) >= 0 || c == '-';
            if (bad) { if (builder.Length == 0 || builder[^1] != '-') builder.Append('-'); }
            else builder.Append(c);
        }
        var name = Trim(builder.ToString());
        if (name.Length == 0) return "Show graphics";
        var dot = name.IndexOf('.');
        if (Devices.Contains(dot < 0 ? name : name[..dot])) name = "_" + name;
        if (name.Length > GraphicsShowPackageFormat.MaxShowNameLength) name = Trim(name[..GraphicsShowPackageFormat.MaxShowNameLength]);
        return name.Length == 0 ? "Show graphics" : name;
    }

    private static string Trim(string value) => value.Trim(' ', '.', '-');
}

public static class GraphicsShowPackageHash
{
    public static string Sha256Hex(ReadOnlySpan<byte> bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    public static byte[] Canonical(JsonElement element)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream)) Write(writer, element);
        return stream.ToArray();
    }

    public static string ItemHash(object record, params string[] ignoredTopLevelKeys)
    {
        var element = JsonSerializer.SerializeToElement(record, GraphicsDocumentStore.JsonOptions);
        if (element.ValueKind == JsonValueKind.Object && ignoredTopLevelKeys.Length > 0)
        {
            using var stream = new MemoryStream();
            using (var writer = new Utf8JsonWriter(stream))
            {
                writer.WriteStartObject();
                foreach (var property in element.EnumerateObject())
                    if (!ignoredTopLevelKeys.Contains(property.Name, StringComparer.Ordinal)) property.WriteTo(writer);
                writer.WriteEndObject();
            }
            using var filtered = JsonDocument.Parse(stream.ToArray());
            return Sha256Hex(Canonical(filtered.RootElement));
        }
        return Sha256Hex(Canonical(element));
    }

    private static void Write(Utf8JsonWriter writer, JsonElement element)
    {
        switch (element.ValueKind)
        {
            case JsonValueKind.Object:
                writer.WriteStartObject();
                foreach (var property in element.EnumerateObject().OrderBy(p => p.Name, StringComparer.Ordinal))
                { writer.WritePropertyName(property.Name); Write(writer, property.Value); }
                writer.WriteEndObject();
                break;
            case JsonValueKind.Array:
                writer.WriteStartArray();
                foreach (var item in element.EnumerateArray()) Write(writer, item);
                writer.WriteEndArray();
                break;
            default:
                element.WriteTo(writer);
                break;
        }
    }
}
