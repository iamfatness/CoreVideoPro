using CoreVideoPro.MediaCore.Contracts;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace CoreVideoPro.MediaCore.Models;

/// <summary>Native accepted graphics revisions; no shell-derived on-air state.</summary>
public sealed record NativeGraphicsState
{
    public IReadOnlyDictionary<string,string> FamilyAuthorities {get;init;}=new Dictionary<string,string>();
    public NativeGraphicsAuthoring? Authoring { get; init; }
    public NativeGraphicsAutomation? Automation {get;init;}
    public int SchemaVersion { get; init; }
    public IReadOnlyList<GraphicsLayoutTakeReceipt> LayoutTakeReceipts { get; init; } = [];
    public string CoreEpoch { get; init; } = "";
    public IReadOnlyList<NativeGraphicsInstance> Instances { get; init; } = [];
    /// <summary>Slot settings and occupancy (graphics operate P2). Null = a core without slots.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public NativeGraphicsSlots? Slots { get; init; }
    /// <summary>Scene ties (graphics operate P3): the scenes the core sees and what its last cut did. Null = a core without ties.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public NativeGraphicsSceneTies? SceneTies { get; init; }
    public IReadOnlyList<NativeGraphicsOperationResult> Operations {get;init;}=[];
    public NativeGraphicsOperationResult? LastResult { get; init; }
    public IReadOnlyList<NativeGraphicsSource> Sources { get; init; } = [];
    public string SourceBindingStatus { get; init; } = "unavailable";
    public NativeGraphicsResourceBudget? ResourceBudgetAtStatePublication { get; init; }
    /// <summary>The catalog. Each declarative row is the template document plus the core's own keys, sent once (P4 final review I3); the
    /// converter keeps the row so <see cref="NativeGraphicsTemplate.Definition"/> can give the exact document back.</summary>
    [JsonConverter(typeof(NativeGraphicsTemplateCatalogConverter))]
    public IReadOnlyList<NativeGraphicsTemplate> Templates { get; init; } = [];
    private IReadOnlyList<NativeGraphicsTemplate>? _templateSummary;
    /// <summary>F.0 fix I1: every template the core lists in THIS snapshot, always current. Decide "is it installed / built in / which
    /// version / a tile-name template / which pack" from this, never from <see cref="Templates"/>. For a core that sends the full catalog
    /// this is <see cref="Templates"/>. For an opted-in core (<see cref="Services.GraphicsTemplateCatalogCache"/>) each entry is the
    /// fetched full row when the shell has one, otherwise a summary-only row (<see cref="NativeGraphicsTemplate.SummaryOnly"/>: id,
    /// version, revision, runtime, builtIn, tileName and pack, no fields, layers or definition).</summary>
    [JsonIgnore] public IReadOnlyList<NativeGraphicsTemplate> TemplateSummary { get => _templateSummary ?? Templates; init => _templateSummary = value; }
    /// <summary>F.0 fix I1: false while the shell is still fetching full rows the summary lists (cold start, core respawn, an install, a
    /// pack load) or rows whose revision moved. While false, <see cref="Templates"/> is the last complete catalog the shell had (rows
    /// added since are not in it yet; removed rows are gone). A consumer that needs template documents (export, import) waits briefly
    /// and then says "Graphics are still loading"; existence decisions use <see cref="TemplateSummary"/> and never wait.</summary>
    [JsonIgnore] public bool TemplatesComplete { get; init; } = true;
    /// <summary>The core lists this template version (from <see cref="TemplateSummary"/>).</summary>
    public bool HasTemplate(string templateId, int templateVersion) => SummaryOf(templateId, templateVersion) is not null;
    /// <summary>This template version as the core lists it now (<see cref="TemplateSummary"/>), full or summary-only.</summary>
    public NativeGraphicsTemplate? SummaryOf(string templateId, int templateVersion) =>
        TemplateSummary.FirstOrDefault(t => t.TemplateId == templateId && t.TemplateVersion == templateVersion);
    public IReadOnlyList<NativeGraphicsTemplateInstall> TemplateInstalls { get; init; } = [];
    public long EncodedTemplateAssetBytes { get; init; }
    public long EncodedTemplateAssetLimit { get; init; }
    /// <summary>Built-in style packs the core loaded (graphics styles slice 11), ready or invalid.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyList<NativeGraphicsPackStatus>? TemplatePacks { get; init; }
    /// <summary>The palette the declarative library thumbnails are rendering under (slice 11).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public NativeGraphicsThumbnailPalette? TemplateThumbnailPalette { get; init; }
    /// <summary>Row thumbnails the core rendered for graphics.template.thumbnail (P2 Task 10), newest request first, at most 16. Metadata
    /// only since Task 12: the pixels come from <c>graphics-template-thumbnail-fetch</c>.</summary>
    [JsonIgnore] public IReadOnlyList<NativeGraphicsInstanceThumbnail> Thumbnails { get => ThumbnailsWire ?? []; init => ThumbnailsWire = value is { Count: > 0 } ? value : null; }
    // Written only when there is one, so a state with no row thumbnails serializes exactly as it did before (the graphics-shell vectors).
    [JsonPropertyName("thumbnails"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public IReadOnlyList<NativeGraphicsInstanceThumbnail>? ThumbnailsWire { get; init; }
    /// <summary>Moves whenever any row thumbnail entry changes (Task 12). The shell fetches pixels only after it moves. Written only when
    /// non-zero, so a state with no row thumbnails serializes exactly as it did before.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public long ThumbnailsRevision { get; init; }
    /// <summary>Finish task F.0: moves whenever a catalog row is added, changed or removed. Written only when non-zero, so the
    /// graphics-shell vectors are unchanged.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public long TemplatesRevision { get; init; }
    /// <summary>Finish task F.0: true when the core sent a summary per row (<c>{templateId, templateVersion, revision, builtIn?,
    /// tileName?}</c>) instead of the full catalog, because this shell opted in at the handshake. The bridge's
    /// <see cref="Services.GraphicsTemplateCatalogCache"/> replaces <see cref="Templates"/> with the full rows it fetched before any
    /// consumer sees the state. False for an older core, a core this shell did not opt in to, and the contract fixtures.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool TemplatesByFetch { get; init; }
}

/// <summary>One row thumbnail as the core published it: the subject that asked (<c>row-&lt;rowId&gt;</c>), the content-hash
/// <see cref="Key"/> of the template, fields and palette it shows, and its state (pending, ready, unavailable, unsupported or
/// budget-refused). Metadata only (Task 12): a <c>ready</c> entry names its picture's <see cref="Revision"/> and size; the pixels
/// come from <c>graphics-template-thumbnail-fetch</c> (<see cref="NativeGraphicsThumbnailPixels"/>).</summary>
public sealed record NativeGraphicsInstanceThumbnail
{
    public string SubjectId { get; init; } = "";
    public string Key { get; init; } = "";
    public string State { get; init; } = "not-requested";
    public string Reason { get; init; } = "";
    public int Width { get; init; }
    public int Height { get; init; }
    /// <summary>The PNG's byte length (ready, too-large and budget-refused entries).</summary>
    public int PngBytes { get; init; }
    /// <summary>A ready entry's picture revision, shared by every subject showing that picture; a new render is a new revision.</summary>
    public long Revision { get; init; }
}

/// <summary>One ready row thumbnail's pixels, as <c>graphics-template-thumbnail-fetch</c> returns them (Task 12).</summary>
public sealed record NativeGraphicsThumbnailPixels
{
    public string Key { get; init; } = "";
    public long Revision { get; init; }
    public int Width { get; init; }
    public int Height { get; init; }
    public string Backend { get; init; } = "";
    public string PngBase64 { get; init; } = "";
    public NativeGraphicsThumbnail ToThumbnail() => new() { State = "ready", Backend = Backend, Width = Width, Height = Height, PngBase64 = PngBase64 };
}

/// <summary>The reply to <c>graphics-template-thumbnail-fetch</c>: the ready pictures among the asked keys, and the keys the core had no
/// ready picture for. A refusal (no core, a busy cosmetic lane, a malformed request) carries its <see cref="Reason"/> and nothing else.</summary>
public sealed record NativeGraphicsThumbnailFetchResult
{
    [JsonPropertyName("ok")] public bool Accepted { get; init; }
    public string Reason { get; init; } = "";
    public IReadOnlyList<NativeGraphicsThumbnailPixels> Thumbnails { get; init; } = [];
    public IReadOnlyList<string> Missing { get; init; } = [];
    public static NativeGraphicsThumbnailFetchResult Refuse(string reason) => new() { Accepted = false, Reason = reason };
    private static readonly JsonSerializerOptions Web = new(JsonSerializerDefaults.Web);
    /// <summary>Reads the core's reply line: <c>{ok:true, thumbnails, missing}</c>, or <c>{ok:false, error:{code}}</c> as a refusal.</summary>
    public static NativeGraphicsThumbnailFetchResult Parse(JsonElement root)
    {
        if (root.ValueKind != JsonValueKind.Object || !root.TryGetProperty("ok", out var ok) || ok.ValueKind != JsonValueKind.True)
            return Refuse(root.ValueKind == JsonValueKind.Object && root.TryGetProperty("error", out var error) && error.ValueKind == JsonValueKind.Object &&
                error.TryGetProperty("code", out var code) && code.ValueKind == JsonValueKind.String ? code.GetString()! : "thumbnail-fetch-failed");
        return root.Deserialize<NativeGraphicsThumbnailFetchResult>(Web) ?? Refuse("thumbnail-fetch-failed");
    }
}

/// <summary>One built-in style pack as the core loaded it. <see cref="State"/> is "ready" or "invalid"
/// (then <see cref="Detail"/> names the first lint problem and no template of it is in the catalog).</summary>
public sealed record NativeGraphicsPackStatus
{
    public string Id { get; init; } = "";
    public string Name { get; init; } = "";
    public string Genre { get; init; } = "";
    public string Version { get; init; } = "";
    public string State { get; init; } = "";
    public string Detail { get; init; } = "";
    public IReadOnlyList<string> Templates { get; init; } = [];
}

/// <summary>Which pack a built-in catalog template belongs to.</summary>
public sealed record NativeGraphicsTemplatePack
{
    public string Id { get; init; } = "";
    public string Name { get; init; } = "";
    public string Genre { get; init; } = "";
}

/// <summary>The palette (token -> #RRGGBBAA) the core renders library thumbnails in, and its revision.
/// A declarative thumbnail is current only when its <see cref="NativeGraphicsThumbnail.PaletteRevision"/> equals it.</summary>
public sealed record NativeGraphicsThumbnailPalette
{
    public long Revision { get; init; }
    public IReadOnlyDictionary<string, string>? Palette { get; init; }
}

public sealed record NativeGraphicsTemplateInstall
{
    public string ClientId { get; init; } = "";
    public string RequestId { get; init; } = "";
    public string State { get; init; } = "";
    public string Reason { get; init; } = "";
}

public sealed record NativeGraphicsTemplate
{
    /// <summary>F.0: on a summary row, the catalog revision at which this row last changed; 0 on a full row.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public long Revision { get; init; }
    public NativeGraphicsThumbnail? Thumbnail { get; init; }
    public int SchemaVersion { get; init; }
    public string TemplateId { get; init; } = "";
    public int TemplateVersion { get; init; }
    public string Name { get; init; } = "";
    public string Family { get; init; } = "";
    /// <summary>P4: "full" or "compact" on a tile-name template, else "".</summary>
    [JsonIgnore] public string TileName { get => TileNameWire ?? ""; init => TileNameWire = string.IsNullOrEmpty(value) ? null : value; }
    [JsonPropertyName("tileName"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? TileNameWire { get; init; }
    /// <summary>W3 3.2: on a tile-name template, the bytes the core's preparation cache admits this plate with at its own bounds
    /// (<c>overlayAdmissionBytes</c>); 0 means unknown (not a tile-name template, or an older core).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public long PlateAdmissionBytes { get; init; }
    public string Runtime { get; init; } = "";
    public string ManifestHash { get; init; } = "";
    /// <summary>The built document, published once (review: the lazy cache was a torn struct write when two threads read it at once).</summary>
    private sealed class DefinitionCell(JsonElement? value) { public readonly JsonElement? Value = value; }
    private DefinitionCell? _definition;
    private JsonElement? _catalogRow;
    /// <summary>The exact package document (save, export, reinstall, equality checks). A core that sends <c>definition</c> (older cores, the
    /// contract fixtures) has it used as given; the current core sends the document once, as the row itself, and this is that row without
    /// the core's own keys (<see cref="NativeGraphicsTemplateCatalogConverter.CoreKeys"/>), built on first read and published atomically, so
    /// concurrent readers (the operator scheduler, the catalog lane, export) all see one complete document. Compatibility presets: null.</summary>
    public JsonElement? Definition
    {
        get
        {
            if (Volatile.Read(ref _definition) is { } cell) return cell.Value;
            var built = new DefinitionCell(NativeGraphicsTemplateCatalogConverter.DocumentOf(_catalogRow, Runtime));
            return (Interlocked.CompareExchange(ref _definition, built, null) ?? built).Value;
        }
        init => _definition = new DefinitionCell(value);
    }
    /// <summary>The raw catalog row this template was read from (set by <see cref="NativeGraphicsTemplateCatalogConverter"/>).</summary>
    [JsonIgnore] internal JsonElement? CatalogRow { get => _catalogRow; init => _catalogRow = value; }
    public string PackageRoot { get; init; } = "";
    public JsonElement? Canvas { get; init; }
    public JsonElement? Bounds { get; init; }
    public NativeGraphicsPlacement? DefaultPlacement { get; init; }
    public IReadOnlyList<NativeGraphicsTemplateField> Fields { get; init; } = [];
    public JsonElement? Layers { get; init; }
    public IReadOnlyList<string> BrandTokens { get; init; } = [];
    public NativeGraphicsAnimations Animations { get; init; } = new();
    /// <summary>Set on a built-in style pack template (slice 11).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public NativeGraphicsTemplatePack? Pack { get; init; }
    [JsonIgnore] public bool BuiltIn { get => BuiltInWire ?? false; init => BuiltInWire = value ? true : null; }
    /// <summary>The wire value. A full catalog row says <c>true</c> on a pack template; a summary row (Task 8.2) never says true (its pack is
    /// named by <c>templatePacks</c>) and says <c>false</c> only on another version of a pack template's id, so null and false differ here.</summary>
    [JsonPropertyName("builtIn"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public bool? BuiltInWire { get; init; }
    /// <summary>F.0 fix I1: a <see cref="NativeGraphicsState.TemplateSummary"/> row built from the core's summary (no fields, layers or
    /// definition), or a body the shell supplied from its own pin while the core's full row is still being fetched
    /// (<see cref="BodyFromPin"/>).</summary>
    [JsonIgnore] public bool SummaryOnly { get; init; }
    /// <summary>F.0 fix I1: the document is the shell's saved pin (or the manifest it just installed), not the core's fetched row; the
    /// manifest hash is the pin's and was not checked against the core.</summary>
    [JsonIgnore] public bool BodyFromPin { get; init; }
    [JsonExtensionData] public Dictionary<string, JsonElement>? ExtensionData { get; init; }
}
/// <summary>Reads the catalog keeping each row (so <see cref="NativeGraphicsTemplate.Definition"/> can be rebuilt from it); writes it as a
/// plain list.</summary>
public sealed class NativeGraphicsTemplateCatalogConverter : JsonConverter<IReadOnlyList<NativeGraphicsTemplate>>
{
    /// <summary>The templateVersion a catalog summary row means when it leaves the key out. The shell advertises it in the
    /// handshake (<c>graphicsCatalogDefaultVersion</c>) and the core omits exactly that version. 2 since the built-in packs
    /// moved to version 2 (#1420 Task 12), so the summary riding every reply stays small.</summary>
    public const int CatalogDefaultVersion = 2;

    /// <summary>The keys the core adds to a template document in a catalog row (GraphicsTemplateRegistry::publishLocked). A template
    /// document may not carry any of them (the core refuses unknown top-level keys), so dropping them gives the document back exactly.
    /// Pinned on the core side by GraphicsTemplateRegistry.CatalogRowIsTheDocumentPlusOnlyTheCoresKeys.</summary>
    public static readonly IReadOnlySet<string> CoreKeys = new HashSet<string>(StringComparer.Ordinal) { "runtime", "thumbnail", "packageRoot", "pack", "builtIn", "tileName", "plateAdmissionBytes", "manifestHash" };

    public override IReadOnlyList<NativeGraphicsTemplate> Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options)
    {
        if (reader.TokenType == JsonTokenType.Null) return [];
        if (reader.TokenType != JsonTokenType.StartArray) throw new JsonException("templates must be an array");
        var list = new List<NativeGraphicsTemplate>();
        while (reader.Read() && reader.TokenType != JsonTokenType.EndArray) {
            var row = JsonElement.ParseValue(ref reader);
            list.Add(ReadRow(row, options));
        }
        return list;
    }

    /// <summary>One catalog row as the snapshot or <c>graphics-template-catalog-fetch</c> sends it, keeping the row for
    /// <see cref="NativeGraphicsTemplate.Definition"/>.</summary>
    public static NativeGraphicsTemplate ReadRow(JsonElement row, JsonSerializerOptions options)
    {
        if (row.ValueKind != JsonValueKind.Object) throw new JsonException("a template row must be an object");
        var template = row.Deserialize<NativeGraphicsTemplate>(options) ?? throw new JsonException("a template row is null");
        if (template.Revision > 0 && !row.TryGetProperty("templateVersion", out _))
            template = template with { TemplateVersion = CatalogDefaultVersion };
        return row.TryGetProperty("definition", out _) ? template : template with { CatalogRow = row };
    }

    public override void Write(Utf8JsonWriter writer, IReadOnlyList<NativeGraphicsTemplate> value, JsonSerializerOptions options)
    {
        writer.WriteStartArray();
        foreach (var template in value) JsonSerializer.Serialize(writer, template, options);
        writer.WriteEndArray();
    }

    /// <summary>F.0 fix I1: a declarative template built from a document the shell holds (a saved pin, or the manifest it just installed), for
    /// an operator press that must not wait for the catalog fetch. <see cref="NativeGraphicsTemplate.Definition"/> is that document.
    /// The document never carries the core's keys (<see cref="CoreKeys"/>), so <c>pack</c>, <c>builtIn</c> and <c>tileName</c> come from
    /// <paramref name="summary"/>, the always-current summary row (programme final review I1): without the pack a pack template would
    /// air with the playout default entrance instead of its own motion (<see cref="Services.GraphicsBuilder.EffectiveMotion"/>).</summary>
    public static NativeGraphicsTemplate FromDocument(JsonElement document, string manifestHash, string packageRoot, JsonSerializerOptions options, NativeGraphicsTemplate? summary)
    {
        var template = ReadRow(document, options);
        return template with {
            Runtime = "declarative", ManifestHash = manifestHash, PackageRoot = packageRoot, BodyFromPin = true,
            Family = template.Family.Length > 0 ? template.Family : summary?.Family ?? "",
            Pack = summary?.Pack, BuiltIn = summary?.BuiltIn ?? false, TileName = summary?.TileName ?? "", PlateAdmissionBytes = summary?.PlateAdmissionBytes ?? 0 };
    }

    /// <summary>The template document inside a declarative catalog row: every key but the core's own, in the row's order. Null for no row
    /// or a compatibility preset.</summary>
    public static JsonElement? DocumentOf(JsonElement? row, string runtime)
    {
        if (row is not { ValueKind: JsonValueKind.Object } value || runtime != "declarative") return null;
        var buffer = new System.Buffers.ArrayBufferWriter<byte>();
        using (var writer = new Utf8JsonWriter(buffer)) {
            writer.WriteStartObject();
            foreach (var property in value.EnumerateObject()) if (!CoreKeys.Contains(property.Name)) property.WriteTo(writer);
            writer.WriteEndObject();
        }
        using var document = JsonDocument.Parse(buffer.WrittenMemory);
        return document.RootElement.Clone();
    }
}

/// <summary>A catalog key: one template version.</summary>
public readonly record struct NativeGraphicsTemplateKey(string TemplateId, int TemplateVersion);

/// <summary>One full catalog row as <c>graphics-template-catalog-fetch</c> returns it (finish task F.0), with the revision at which it
/// last changed.</summary>
public sealed record NativeGraphicsTemplateCatalogEntry(NativeGraphicsTemplateKey Key, long Revision, NativeGraphicsTemplate Template);

/// <summary>The reply to <c>graphics-template-catalog-fetch</c> (finish task F.0): the full rows among the asked keys and the keys the
/// core no longer lists. A refusal (no core, a malformed request, a timeout) carries its <see cref="Reason"/> and nothing else.</summary>
public sealed record NativeGraphicsTemplateCatalogFetchResult
{
    public bool Accepted { get; init; }
    public string Reason { get; init; } = "";
    public long TemplatesRevision { get; init; }
    public IReadOnlyList<NativeGraphicsTemplateCatalogEntry> Templates { get; init; } = [];
    public IReadOnlyList<NativeGraphicsTemplateKey> Missing { get; init; } = [];
    public static NativeGraphicsTemplateCatalogFetchResult Refuse(string reason) => new() { Accepted = false, Reason = reason };

    /// <summary>Reads the core's reply line: <c>{ok:true, templatesRevision, templates:[{templateId, templateVersion, revision, row}],
    /// missing:[{templateId, templateVersion}]}</c>, or <c>{ok:false, error:{code}}</c> as a refusal.</summary>
    public static NativeGraphicsTemplateCatalogFetchResult Parse(JsonElement root, JsonSerializerOptions options)
    {
        if (root.ValueKind != JsonValueKind.Object || !root.TryGetProperty("ok", out var ok) || ok.ValueKind != JsonValueKind.True)
            return Refuse(root.ValueKind == JsonValueKind.Object && root.TryGetProperty("error", out var error) && error.ValueKind == JsonValueKind.Object &&
                error.TryGetProperty("code", out var code) && code.ValueKind == JsonValueKind.String ? code.GetString()! : "template-catalog-fetch-failed");
        try
        {
            var templates = new List<NativeGraphicsTemplateCatalogEntry>();
            if (root.TryGetProperty("templates", out var rows) && rows.ValueKind == JsonValueKind.Array)
                foreach (var entry in rows.EnumerateArray())
                    templates.Add(new(KeyOf(entry), entry.GetProperty("revision").GetInt64(),
                        NativeGraphicsTemplateCatalogConverter.ReadRow(entry.GetProperty("row").Clone(), options)));
            var missing = new List<NativeGraphicsTemplateKey>();
            if (root.TryGetProperty("missing", out var gone) && gone.ValueKind == JsonValueKind.Array)
                foreach (var entry in gone.EnumerateArray()) missing.Add(KeyOf(entry));
            return new()
            {
                Accepted = true,
                TemplatesRevision = root.TryGetProperty("templatesRevision", out var revision) && revision.ValueKind == JsonValueKind.Number ? revision.GetInt64() : 0,
                Templates = templates, Missing = missing
            };
        }
        catch (Exception ex) when (ex is JsonException or InvalidOperationException or KeyNotFoundException or FormatException)
        { return Refuse("template-catalog-fetch-failed: " + ex.Message); }
    }

    private static NativeGraphicsTemplateKey KeyOf(JsonElement entry) =>
        new(entry.GetProperty("templateId").GetString() ?? "", entry.GetProperty("templateVersion").GetInt32());
}

public sealed record NativeGraphicsThumbnail
{
    public string State { get; init; }="not-requested";
    public string Reason { get; init; }="";
    public string Backend { get; init; }="";
    public string Appearance { get; init; }="";
    public int Width { get; init; }
    public int Height { get; init; }
    public string PngBase64 { get; init; }="";
    /// <summary>The thumbnail palette revision this declarative render used; null for compatibility presets.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public long? PaletteRevision { get; init; }
}

public sealed record NativeGraphicsTemplateField
{
    public string Id { get; init; } = "";
    public string Type { get; init; } = "";
    public JsonElement? Default { get; init; }
    public bool Required { get; init; }
    public bool Bindable { get; init; }
    public int? MaxLength { get; init; }
    public double? Minimum { get; init; }
    public double? Maximum { get; init; }
    public IReadOnlyList<JsonElement> Choices { get; init; } = [];
    [JsonExtensionData] public Dictionary<string, JsonElement>? ExtensionData { get; init; }
}

/// <summary>Allocation-model counters sampled when native graphics state publishes.
/// They do not measure driver overhead or output delivery.</summary>
public sealed record NativeGraphicsResourceBudget
{
    public long ResidentResources {get;init;}
    public long ResidentHighWater {get;init;}
    public long ResidentLimit {get;init;}
    public string Kind { get; init; } = "";
    public long CpuBytes { get; init; }
    public long GpuBytes { get; init; }
    public long ActivePreparations { get; init; }
    public long CpuHighWater { get; init; }
    public long GpuHighWater { get; init; }
    public long PreparationHighWater { get; init; }
    public long Refused { get; init; }
    public long CpuLimit { get; init; }
    public long GpuLimit { get; init; }
    public long PreparationLimit { get; init; }
}

public sealed record NativeGraphicsSource
{
    public SourceInstanceIdentity? Identity { get; init; }
    public string DisplayName { get; init; } = "";
    public bool VideoOn { get; init; }
}

/// <summary>State is shown, not-in-scene, one-up, too-small or not-bound; Variant is full, compact or "".</summary>
public sealed record NativeGraphicsTile(string CompactTemplateId, int CompactTemplateVersion, string State, string Variant, bool Drawn)
{
    /// <summary>Solo names ruling S10: the instance id a "lower-third" plate steps aside for ("" otherwise).</summary>
    [System.Text.Json.Serialization.JsonPropertyName("asideFor")] public string AsideFor { get; init; } = "";
    /// <summary>Round 2 (owner defect 2026-12-02): how much a "compact-scaled" plate was shrunk to fit a narrow tile (1 otherwise; the
    /// core sends it only for a scaled plate).</summary>
    [System.Text.Json.Serialization.JsonPropertyName("scale")] public double Scale { get; init; } = 1;
}

public sealed record NativeGraphicsInstance
{
    public string Label {get;init;}="";
    public int RackOrder {get;init;}
    public GraphicsRevisionIdentity? Identity { get; init; }
    public GraphicsPreparationFact? PreparationObservation { get; init; }
    public GraphicsCompositionFact? FirstCompositionObservation { get; init; }
    public string InstanceId { get; init; } = "";
    public string TemplateId { get; init; } = "";
    public int TemplateVersion { get; init; }
    public NativeGraphicsImageReference? Image {get;init;}
    public NativeGraphicsImageReference? CueImage {get;init;}
    public NativeGraphicsImageReference? ProgramImage {get;init;}
    public NativeGraphicsClock? Clock { get; init; }
    public long ClockConfigurationRevision { get; init; }
    public NativeGraphicsClockConfiguration? ClockRequestedConfiguration { get; init; }
    public string Scope { get; init; } = "";
    public string SceneId { get; init; } = "";
    /// <summary>P3: every scene a scene-scoped row is tied to (sorted by the core). <see cref="SceneId"/> is the single id only when exactly one, so read this one.</summary>
    [JsonIgnore] public IReadOnlyList<string> SceneIds { get => SceneIdsWire ?? []; init => SceneIdsWire = value is { Count: > 0 } ? value : null; }
    // The tie fields are written only when set, so a state with no ties serializes exactly as it did before (the graphics-shell vectors).
    [JsonPropertyName("sceneIds"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public IReadOnlyList<string>? SceneIdsWire { get; init; }
    /// <summary>P3: the scenes a global row is held down in (sorted by the core).</summary>
    [JsonIgnore] public IReadOnlyList<string> ExceptSceneIds { get => ExceptSceneIdsWire ?? []; init => ExceptSceneIdsWire = value is { Count: > 0 } ? value : null; }
    [JsonPropertyName("exceptSceneIds"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public IReadOnlyList<string>? ExceptSceneIdsWire { get; init; }
    /// <summary>P3: true for a tied row that enters and exits on cuts (as opposed to a legacy scene-scoped Design cue).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool FollowScene { get; init; }
    /// <summary>P3 final review I1: the rail position the shell sent with the ties; the core enters tied rows in this order (instance rack order
    /// only breaks a tie). Written only when set, like the other tie fields.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public int TieOrder { get; init; }
    /// <summary>The scenes this row is scene-scoped to: <see cref="SceneIds"/>, else the single <see cref="SceneId"/> (a core or fixture that predates ties). Empty for a global row.</summary>
    [JsonIgnore] public IReadOnlyList<string> TiedSceneIds => SceneIds.Count > 0 ? SceneIds : SceneId.Length > 0 ? [SceneId] : [];
    /// <summary>P3: "" or "hidden-until-entry" (an operator Hide holds a tied row down until Program next enters its scenes).</summary>
    [JsonIgnore] public string TieHold { get => TieHoldWire ?? ""; init => TieHoldWire = string.IsNullOrEmpty(value) ? null : value; }
    [JsonPropertyName("tieHold"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? TieHoldWire { get; init; }
    /// <summary>P3: why the last cut could not bring this tied row (a take rider won the slot, a layout suppressed entries, ...). Empty when none.</summary>
    [JsonIgnore] public string TieRefusal { get => TieRefusalWire ?? ""; init => TieRefusalWire = string.IsNullOrEmpty(value) ? null : value; }
    [JsonPropertyName("tieRefusal"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? TieRefusalWire { get; init; }
    /// <summary>P3: true while Preview is drawing this row because the Take would bring it.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool TiePreview { get; init; }
    /// <summary>The core says this tied row is on Program and stays on air through the next cut (not played out by a PlayOutOthers layout, not displaced by a rider). The core's own planCut; the shell only displays it.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool TieStays { get; init; }
    public string SourceId { get; init; } = "";
    /// <summary>P4: the core's tile-plate state for a plate instance; null on every other instance.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public NativeGraphicsTile? Tile { get; init; }
    public SourceInstanceIdentity? Binding { get; init; }
    public SourceInstanceIdentity? ProgramBinding { get; init; }
    public string BindingState { get; init; } = "unbound";
    public long Revision { get; init; }
    public long ProgramRevision { get; init; }
    public string CrawlPlayback { get; init; } = "";
    public long CrawlPendingRevision { get; init; }
    public long CueRevision { get; init; }
    public string CueOwner { get; init; } = "";
    public int CueTemplateVersion { get; init; }
    public int ProgramTemplateVersion { get; init; }
    public long CueRequestedRevision { get; init; }
    public bool CuePending { get; init; }
    public string CuePreparation { get; init; } = "unprepared";
    public string CueWarning { get; init; } = "";
    public NativeGraphicsFields? CueFields { get; init; }
    public LowerThirdAppearance? CueStyle { get; init; }
    public NativeGraphicsAnimations? CueAnimations { get; init; }
    public SourceInstanceIdentity? CueBinding { get; init; }
    public NativeGraphicsResource? CueResource { get; init; }
    public string Preparation { get; init; } = "unprepared";
    public NativeGraphicsResource? PreparedResource { get; init; }
    public NativeGraphicsResource? ProgramResource { get; init; }
    public string Visibility { get; init; } = "hidden";
    public bool Cued { get; init; }
    public bool ShowPending { get; init; }
    /// <summary>First native draw submission. Does not establish receiver delivery.</summary>
    public long FirstDrawSubmittedFrame { get; init; }
    /// <summary>W6: entrances started on Program, a monotonic count (a Show, Hide then Show, a restore). An Update without a trigger never
    /// moves it, so a replayed entrance is visible in any later snapshot. 0 from a core that predates it; omitted when 0.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public long Entrances { get; init; }
    public bool CurrentlyComposed { get; init; }
    public string Warning { get; init; } = "";
    public NativeGraphicsFields Fields { get; init; } = new();
    public LowerThirdAppearance Style { get; init; } = new();
    public NativeGraphicsAnimations Animations { get; init; } = new();
    public NativeGraphicsPlacement? Placement { get; init; }
    public NativeGraphicsPlacement? ProgramPlacement { get; init; }
    public NativeGraphicsPlacement? CuePlacement { get; init; }
    public string ProgramSourceId { get; init; } = "";
    public NativeGraphicsFields? ProgramFields { get; init; }
    public LowerThirdAppearance? ProgramStyle { get; init; }
    public NativeGraphicsAnimations? ProgramAnimations { get; init; }
    /// <summary>Resolved show palette (token -> #RRGGBBAA) of the draft, cue and Program revisions; null = none.</summary>
    public System.Text.Json.JsonElement? Palette { get; init; }
    public System.Text.Json.JsonElement? CuePalette { get; init; }
    public System.Text.Json.JsonElement? ProgramPalette { get; init; }
    // Pack motion style (#1420 Task 9/10): the pack id the draft, cue and Program revisions were sent with; null = none. A styled revision
    // reports its in/out as none (GraphicsMotionStyleChoice.SameMotion). Written only when set, so the state vectors stay byte-identical.
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? MotionStyle { get; init; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? CueMotionStyle { get; init; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? ProgramMotionStyle { get; init; }
    /// <summary>The draft's (or its pending Cue's) styled definition is still resolving on the core's worker; it is not offered for preparation yet.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool MotionStylePending { get; init; }
    /// <summary>"motion-style-slow" while a style has waited longer than 2 s (<see cref="Services.GraphicsMotionStyleChoice.SlowWarning"/>), else "".</summary>
    [JsonIgnore] public string MotionStyleWarning { get => MotionStyleWarningWire ?? ""; init => MotionStyleWarningWire = Wire(value); }
    [JsonPropertyName("motionStyleWarning"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? MotionStyleWarningWire { get; init; }
    public bool RideTake { get; init; } = true;
    // P2 slot fields. Each is omitted from serialization at its default so graphics-shell vectors stay byte-identical;
    // the *Wire properties carry the JSON, the plain properties are what code reads and sets.
    /// <summary>The slot the instance claims on Show; "free" when none was set.</summary>
    [JsonIgnore] public string Slot { get => SlotWire ?? GraphicsSlots.Free; init => SlotWire = value == GraphicsSlots.Free ? null : value; }
    [JsonPropertyName("slot"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? SlotWire { get; init; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool Stack { get; init; }
    [JsonIgnore] public string SlotGroup { get => SlotGroupWire ?? ""; init => SlotGroupWire = Wire(value); }
    [JsonPropertyName("slotGroup"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? SlotGroupWire { get; init; }
    /// <summary>The slot the instance occupies on Program now; "" when none.</summary>
    [JsonIgnore] public string OccupiedSlot { get => OccupiedSlotWire ?? ""; init => OccupiedSlotWire = Wire(value); }
    [JsonPropertyName("occupiedSlot"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? OccupiedSlotWire { get; init; }
    /// <summary>Non-empty = held by these instances: not on air even though programRevision is set.</summary>
    [JsonIgnore] public IReadOnlyList<string> SuspendedBy { get => SuspendedByWire ?? []; init => SuspendedByWire = value is { Count: > 0 } ? value : null; }
    [JsonPropertyName("suspendedBy"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public IReadOnlyList<string>? SuspendedByWire { get; init; }
    [JsonIgnore] public string ReplacedBy { get => ReplacedByWire ?? ""; init => ReplacedByWire = Wire(value); }
    [JsonPropertyName("replacedBy"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? ReplacedByWire { get; init; }
    /// <summary>"operator", "automation" or "pending-show".</summary>
    [JsonIgnore] public string ReplacedVia { get => ReplacedViaWire ?? ""; init => ReplacedViaWire = Wire(value); }
    [JsonPropertyName("replacedVia"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? ReplacedViaWire { get; init; }
    [JsonIgnore] public string SlotRefusal { get => SlotRefusalWire ?? ""; init => SlotRefusalWire = Wire(value); }
    [JsonPropertyName("slotRefusal"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? SlotRefusalWire { get; init; }
    [JsonIgnore] public string SlotWaitFor { get => SlotWaitForWire ?? ""; init => SlotWaitForWire = Wire(value); }
    [JsonPropertyName("slotWaitFor"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? SlotWaitForWire { get; init; }
    private static string? Wire(string? value) => string.IsNullOrEmpty(value) ? null : value;
}

/// <summary>The core's scene-tie facts (P3). Program and Preview scene ids as the core last saw them, the cut spec the next cut will use,
/// and the outcome of the last cut (null until the first).</summary>
public sealed record NativeGraphicsSceneTies(string ProgramSceneId, string PreviewSceneId, NativeGraphicsNextCut? NextCut, NativeGraphicsLastCut? LastCut)
{
    /// <summary>W6 Task 6.2 fix round 2: the slot groups (Tile names rows) an operator Hide or Clear all holds down until the group's Show or a
    /// cut out of its scenes. Null from a core that predates it; omitted when writing so older vectors stay byte-identical.</summary>
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyList<string>? GroupHolds { get; init; }
}

/// <summary>What <c>graphics-cut-ties</c> armed for the next cut: a PlayOutOthers layout suppresses tie entries into that scene.</summary>
public sealed record NativeGraphicsNextCut(string SceneId, bool SuppressEntries);

/// <summary>The last Program scene change as the core decided it. <see cref="Entered"/> includes rows still preparing; <see cref="Yielded"/> is
/// every tied row that did not enter (a rider won the slot, entries were suppressed, a slot was taken, ...).</summary>
public sealed record NativeGraphicsLastCut
{
    public long Sequence { get; init; }
    public string FromSceneId { get; init; } = "";
    public string ToSceneId { get; init; } = "";
    public IReadOnlyList<string> Entered { get; init; } = [];
    public IReadOnlyList<string> Exited { get; init; } = [];
    public IReadOnlyList<string> Held { get; init; } = [];
    public IReadOnlyList<string> Restored { get; init; } = [];
    public IReadOnlyList<string> Cleared { get; init; } = [];
    public IReadOnlyList<string> Yielded { get; init; } = [];
    /// <summary>Follow-scene graphics an operator Hide kept down through this cut (their own hold or their group's). Null from an older core.</summary>
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyList<string>? HeldDown { get; init; }
}

/// <summary>The core's per-show slot settings and occupancy.</summary>
public sealed record NativeGraphicsSlots
{
    public string ReplaceTiming { get; init; } = GraphicsSlots.Overlap;
    public bool LowerThirdSuspendsTileNames { get; init; } = true;
    public bool Configured { get; init; }
    public long Revision { get; init; }
    public IReadOnlyDictionary<string, IReadOnlyList<string>> Occupancy { get; init; } = new Dictionary<string, IReadOnlyList<string>>();
}

public sealed record NativeGraphicsResource
{
    public string Backend { get; init; } = "";
    public int Width { get; init; }
    public int Height { get; init; }
    public string ContentKey { get; init; } = "";
}

public sealed record NativeGraphicsAnimations
{
    public string Layers { get; init; } = "own";
    public NativeGraphicsTransition In { get; init; } = new();
    public NativeGraphicsTransition Out { get; init; } = new();
    /// <summary>Plays in, out and layer motion this many times as fast (core `animations.speed`, 0.25-4,
    /// graphics styles slice 11). Null = as authored; the core reports it only when it is not 1.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public double? Speed { get; init; }
}

public sealed record NativeGraphicsTransition
{
    public string Type { get; init; } = "none";
    public string Direction { get; init; } = "left";
    public string Easing { get; init; } = "linear";
    public double DurationMs { get; init; }
}

public sealed record NativeGraphicsFields
{
    public string Name { get; init; } = "";
    public string Title { get; init; } = "";
    [JsonExtensionData] public Dictionary<string, JsonElement>? AdditionalFields { get; init; }
}

public sealed record NativeGraphicsOperationResult
{
    public string ClientId {get;init;}="";
    public string InstanceId { get; init; } = "";
    public long CurrentRevision { get; init; }
    public string RequestId { get; init; } = "";
    public bool Accepted { get; init; }
    public string Reason { get; init; } = "";
    /// <summary>graphics.template.thumbnail only: the content-hash key the core will publish the thumbnail under.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public string ThumbnailKey { get; init; } = "";
    [JsonIgnore] public IReadOnlyList<string> ReplacedInstanceIds { get => ReplacedWire ?? []; init => ReplacedWire = value is { Count: > 0 } ? value : null; }
    [JsonPropertyName("replacedInstanceIds"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public IReadOnlyList<string>? ReplacedWire { get; init; }
    [JsonIgnore] public IReadOnlyList<string> SuspendedInstanceIds { get => SuspendedWire ?? []; init => SuspendedWire = value is { Count: > 0 } ? value : null; }
    [JsonPropertyName("suspendedInstanceIds"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public IReadOnlyList<string>? SuspendedWire { get; init; }
}

public sealed record NativeGraphicsClock
{
    public string Text { get; init; } = "";
    public string State { get; init; } = "";
    public string FinishAction { get; init; } = "";
    public double RemainingSeconds { get; init; }
    public NativeGraphicsClockConfiguration Configuration { get; init; } = new();
}
public sealed record NativeGraphicsClockConfiguration
{
    public string Mode { get; init; } = "wall";
    public string Zone { get; init; } = "local";
    public string Format { get; init; } = "hms";
    public string Finish { get; init; } = "hold-zero";
    public int OffsetMinutes { get; init; }
    public int DurationSeconds { get; init; } = 300;
    public double? RestoreRemainingSeconds { get; init; }
    [JsonIgnore] public bool IsValid => Mode is "wall" or "countdown" && Zone is "local" or "utc" or "fixed" && (Format is "hms" or "hm" || Mode == "countdown" && Format == "ms") &&
        Finish is "hold-zero" or "hide" or "suggest-next" && OffsetMinutes is >=-840 and <=840 && DurationSeconds is >=1 and <=86400 && (RestoreRemainingSeconds is null || double.IsFinite(RestoreRemainingSeconds.Value) && RestoreRemainingSeconds >= 0 && RestoreRemainingSeconds <= DurationSeconds);
}

public sealed record NativeGraphicsAuthoring
{
    public string Key { get; init; } = "";
    public string State { get; init; } = "";
    public string Reason { get; init; } = "";
    public NativeGraphicsAuthoringInput? Input { get; init; }
    public NativeGraphicsLayout? Layout { get; init; }
}
public sealed record NativeGraphicsAuthoringInput
{
    public string TemplateId { get; init; } = "";
    public int TemplateVersion { get; init; }
    public string ManifestHash { get; init; } = "";
    public JsonElement Fields { get; init; }
    public JsonElement Style { get; init; }
}
public sealed record NativeGraphicsLayout
{
    public GraphicsFitReceipt? FitCheck { get; init; }
    public double Width { get; init; }
    public double Height { get; init; }
    public IReadOnlyList<NativeGraphicsNodeGeometry> Nodes { get; init; } = [];
}
public sealed record NativeGraphicsNodeGeometry
{
    public string Id { get; init; } = "";
    public string Parent { get; init; } = "";
    public string Type { get; init; } = "";
    public double X { get; init; }
    public double Y { get; init; }
    public double Width { get; init; }
    public double Height { get; init; }
    public double ClipX { get; init; }
    public double ClipY { get; init; }
    public double ClipWidth { get; init; }
    public double ClipHeight { get; init; }
    public bool Visible { get; init; }
    /// <summary>The layer's motion role (#1420 Task 1): authored, or inferred by the core when <see cref="RoleInferred"/> (the Designer's "(auto)").
    /// "" from a core that predates roles.</summary>
    [JsonIgnore] public string Role { get => RoleWire ?? ""; init => RoleWire = string.IsNullOrEmpty(value) ? null : value; }
    [JsonPropertyName("role"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public string? RoleWire { get; init; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] public bool RoleInferred { get; init; }
}
