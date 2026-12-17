using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

public sealed record GraphicsSavedCue
{
    public string Id { get; init; } = "";
    public string Name { get; init; } = "";
    public string Scope { get; init; } = "global";
    public string SceneId { get; init; } = "";
    /// <summary>P3: several scenes (a multi-scene row saved as a cue). Null = <see cref="SceneId"/> alone. Additive; omitted while null.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public IReadOnlyList<string>? SceneIds { get; init; }
    public string SourceId { get; init; } = "";
    public NativeGraphicsDraft? Draft { get; init; }
    public NativeGraphicsClockConfiguration? ClockConfiguration { get; init; }
    [JsonExtensionData] public Dictionary<string, JsonElement>? Metadata { get; init; }
}

public sealed record GraphicsSavedTemplate(string TemplateId, int TemplateVersion, string ManifestHash, JsonElement Definition, string PackageRoot = "");

public sealed record GraphicsSourceColumn(string Id, string Label, IReadOnlyDictionary<int, string> SlotValues)
{
    public const int MaxColumns = 30;

    public bool IsValid() => Id is not null && GraphicsPlaylistRow.ValidVariableId(Id) && !GraphicsRowFields.Handled.Contains(Id) &&
        Label is { Length: > 0 and <= 128 } && SlotValues is { Count: <= 128 } &&
        SlotValues.All(cell => cell.Key is >= 1 and <= 128 && cell.Value is { Length: <= 4096 });
}

public sealed record GraphicsStudioLowerThird(GraphicsSavedCue Cue, bool FollowProgramSource);

/// <summary>Separate graphics document. No stream, recording, camera or media
/// preferences belong here. Runtime visibility/arming is deliberately absent.</summary>
public sealed record GraphicsShowDocument
{
    public int SchemaVersion { get; init; } = 3;
    public string ShowId { get; init; } = "default";
    public string Authority { get; init; } = "legacy";
    public IReadOnlyList<GraphicsSavedCue> Cues { get; init; } = [];
    public IReadOnlyList<GraphicsSavedTemplate> Templates { get; init; } = [];
    public GraphicsStudioLowerThird? StudioLowerThird { get; init; }
    public IReadOnlyDictionary<string, LowerThirdAppearance> StylePresets { get; init; } = new Dictionary<string, LowerThirdAppearance>();
    public IReadOnlyDictionary<string, GraphicsSavedStyle> TemplateStyles { get; init; } = new Dictionary<string, GraphicsSavedStyle>();
    public JsonElement? Brand { get; init; }
    public JsonElement? SourceOverrides { get; init; }
    // Configuration only. Native source generations, mode, holds, and arming
    // never survive a restart or an imported document.
    public IReadOnlyList<GraphicsAutomationRule> AutomationRules {get;init;}=[];
    /// <summary>Playout rows (#1076). Additive in schema 2; older documents load it empty.</summary>
    public IReadOnlyList<GraphicsPlaylistRow> Playlist { get; init; } = [];
    /// <summary>Shot layouts (#1076 slice 2). Additive in schema 2; older documents load it empty.</summary>
    public IReadOnlyList<ShotLayout> ShotLayouts { get; init; } = [];
    /// <summary>Graphics-designer designs (schema 3). Additive; older documents load it empty.</summary>
    public IReadOnlyList<GraphicsDesign> Designs { get; init; } = [];
    public IReadOnlyList<GraphicsDataSource> DataSources { get; init; } = [];
    public IReadOnlyList<GraphicsFeedDefinition> Feeds { get; init; } = [];
    public IReadOnlyList<GraphicsSourceColumn> SourceColumns { get; init; } = [];
    /// <summary>The show palette (graphics styles slice 1). Additive in schema 3; null = a show
    /// written before the palette, which loads with the app default (see GraphicsWorkspaceLibrary).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsPalette? Palette { get; init; }
    /// <summary>Per-show slot settings (P2). Additive in schema 3; null = defaults.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsSlotSettings? SlotSettings { get; init; }
    /// <summary>P2 Task 8: the one-time move of multi-guest shot layouts to a Tile names row has run for this show.
    /// Additive in schema 3; absent (false) in every older document, and omitted again while false.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool TileNamesMigrated { get; init; }
    /// <summary>P4 Task 10: the one-time move of the per-scene "Name each tile" option to Tile names scene ties has run for this show.
    /// Additive in schema 3; omitted while false. Show files do not carry it: an import keeps this show's flag (a package's scenes are
    /// matched by name and its rows arrive with their own ties, so the option is never re-read from a file).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool NameEachTileMigrated { get; init; }
    /// <summary>The one-time Tile names repair has run for this show (owner bug 2026-11-30: a Tile names row the builder saved as a Title, or
    /// removed while a shot layout still names it). Additive in schema 3; omitted while false.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool TileNamesRepaired { get; init; }
    /// <summary>The one-time Tile names placement step has run for this show (review fix round 1 of the Tile names look editor): a Tile names
    /// row saved by an earlier 1.3.0 test build with a frame placement was rewritten as the plate placement the editor shows. Additive in
    /// schema 3; omitted while false.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool TileNamesPlacementNormalized { get; init; }
    /// <summary>Solo names (owner ruling 2026-11-30): the one-time step that ties each solo scene to an "Only in" Tile names row has run for
    /// this show. Additive in schema 3; omitted while false. Show files do not carry it (like <see cref="NameEachTileMigrated"/>).</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool SoloNamesMigrated { get; init; }
    /// <summary>Solo names round 2: the round-1 upgrade (names on for every scene: All except, "Lower third hides tile names" off) has run.
    /// A new flag so a show that ran the first build's step (<see cref="SoloNamesMigrated"/> only) runs the round-1 upgrade once more.
    /// Additive in schema 3; omitted while false.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool SoloNamesMigrated2 { get; init; }
    /// <summary>Owner defect 2026-12-02: the one-time repair of a show the round-1 upgrade made "All except" every Tiles wall FROM AN UNTIED
    /// ROW (it should have been names on in every scene) has run, or was not needed (a show the fixed upgrade ran on sets it with
    /// <see cref="SoloNamesMigrated2"/>). Additive in schema 3; omitted while false.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool SoloNamesUntiedRepaired { get; init; }
    /// <summary>#1420 O1: the one-time pack motion upgrade has run for this show (rows on built-in pack looks re-pinned to the newest shipped
    /// version; the old default Fade became Pack motion; <see cref="GraphicsPackMotionMigration"/>). Additive in schema 3; omitted while false.
    /// Show files do not carry it (like <see cref="NameEachTileMigrated"/>): an import keeps this show's flag.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool PackMotionMigrated { get; init; }
    /// <summary>P3 Task 8: the operator chose "Don't ask again" on the layouts-to-scene-ties offer. Additive in schema 3; omitted while false.</summary>
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)]
    public bool SceneTieOfferDismissed { get; init; }
    [JsonExtensionData] public Dictionary<string, JsonElement>? Metadata { get; init; }
}

public sealed record GraphicsDocumentLoad(GraphicsShowDocument Document, bool ReadOnly, bool RecoveredBackup, string Status);

/// <summary>Atomic, version-guarded graphics persistence. Explicit caller path
/// enables isolated profiles/tests. Never reads or rewrites production preferences.</summary>
public sealed class GraphicsDocumentStore
{
    public const int CurrentSchemaVersion=3;
    public const int ByteLimit = 2 * 1024 * 1024;
    private static readonly JsonSerializerOptions Options = new(JsonSerializerDefaults.Web) { WriteIndented = true, MaxDepth = 32 };
    private readonly string _path;
    private readonly SemaphoreSlim _owner = new(1, 1);
    private bool _loaded, _readOnly, _recovered, _olderOnDisk;
    private string _fingerprint = "";
    public GraphicsDocumentStore(string path) => _path = Path.GetFullPath(path);
    /// <summary>The full path of the document this store owns (the graphics folder is its directory).</summary>
    public string DocumentPath => _path;
    /// <summary>The document's JSON options (camelCase, depth 32); show packages serialize through the same options.</summary>
    public static JsonSerializerOptions JsonOptions => Options;

    public async Task<GraphicsDocumentLoad> LoadAsync(CancellationToken cancellation = default)
    {
        await _owner.WaitAsync(cancellation).ConfigureAwait(false);
        try { return await Task.Run(Load, cancellation).ConfigureAwait(false); }
        finally { _owner.Release(); }
    }
    private GraphicsDocumentLoad Load()
    {
        _loaded = true; _readOnly = false; _recovered = false; _olderOnDisk = false;
        try {
            if (!File.Exists(_path) && !File.Exists(_path + ".bak")) { _fingerprint = ""; return new(new(), false, false, "New graphics workspace; automation is unarmed."); }
            var primary = Read(_path); _fingerprint = Fingerprint(primary);
            if (primary is not null) {
                try { return Decode(primary, false); }
                catch (Exception ex) when (InvalidDocument(ex)) { /* Keep primary intact; try the last complete backup. */ }
            }
            var backup = Read(_path + ".bak");
            if (backup is not null) { var result = Decode(backup, true); _recovered = true; return result; }
            _readOnly = true; return new(new(), true, false, "Graphics document is invalid. Original retained; repair or restore a backup before saving.");
        }
        catch (Exception ex) when (InvalidDocument(ex) || ex is IOException or UnauthorizedAccessException) {
            _readOnly = true; return new(new(), true, false, "Graphics document unavailable: " + ex.Message);
        }
    }
    private GraphicsDocumentLoad Decode(byte[] bytes, bool backup)
    {
        using var json = JsonDocument.Parse(bytes, new JsonDocumentOptions { MaxDepth = 32 });
        UniqueKeys(json.RootElement);
        if (!json.RootElement.TryGetProperty("schemaVersion", out var schema) || !schema.TryGetInt32(out var version)) throw new InvalidDataException("Missing graphics schema.");
        if (version > CurrentSchemaVersion) {
            _readOnly = true;
            return new(new(), true, backup, $"Graphics schema {version} is newer than this build. Read-only; the original document is preserved.");
        }
        if (version is not (1 or 2 or CurrentSchemaVersion)) throw new InvalidDataException("Unsupported graphics schema.");
        var document = JsonSerializer.Deserialize<GraphicsShowDocument>(bytes, Options) ?? throw new InvalidDataException("Empty graphics document.");
        if(version<CurrentSchemaVersion) { document=document with {SchemaVersion=CurrentSchemaVersion}; _olderOnDisk=!backup; }
        Validate(document);
        return new(document, false, backup, backup ? "Recovered the last complete graphics backup. Graphics remain hidden and automation unarmed." : "Graphics workspace loaded. Restore cues explicitly; automation is unarmed.");
    }
    public async Task SaveAsync(GraphicsShowDocument document, CancellationToken cancellation = default)
    {
        await _owner.WaitAsync(cancellation).ConfigureAwait(false);
        try {
            await Task.Run(() => {
                if (!_loaded) Load();
                if (_readOnly) throw new InvalidOperationException("Graphics document is read-only; original retained.");
                Validate(document);
                var bytes = JsonSerializer.SerializeToUtf8Bytes(document, Options);
                if (bytes.Length > ByteLimit) throw new InvalidDataException("Graphics document exceeds the 2 MiB limit.");
                if (Fingerprint(Read(_path)) != _fingerprint) throw new IOException("Graphics file changed outside this workspace. Reload before saving.");
                var directory = Path.GetDirectoryName(_path)!; Directory.CreateDirectory(directory);
                // First schema 3 write over a v1/v2 file: keep that file once, never replacing an earlier copy.
                if (_olderOnDisk && File.Exists(_path) && !File.Exists(_path + ".v2.bak")) File.Copy(_path, _path + ".v2.bak", false);
                var temporary = Path.Combine(directory, ".graphics-" + Guid.NewGuid().ToString("N") + ".tmp");
                try {
                    using (var file = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None)) { file.Write(bytes); file.Flush(true); }
                    cancellation.ThrowIfCancellationRequested();
                    if (File.Exists(_path)) {
                        if (_recovered) { File.Copy(_path, _path + ".corrupt", true); File.Move(temporary, _path, true); }
                        else File.Replace(temporary, _path, _path + ".bak");
                    } else File.Move(temporary, _path);
                    _fingerprint = Fingerprint(bytes); _recovered = false; _olderOnDisk = false;
                } finally { if (File.Exists(temporary)) File.Delete(temporary); }
            }, cancellation).ConfigureAwait(false);
        } finally { _owner.Release(); }
    }
    /// <summary>Copies the document as it is on disk now to <c>&lt;name&gt;.&lt;tag&gt;-&lt;yyyyMMddHHmmss&gt;.bak</c> beside it, once: when a copy with
    /// this tag already exists, that copy is kept and returned (Created false), never replaced. Null when there is no document on
    /// disk yet (nothing to roll back to). Throws when the copy cannot be written, so the caller does not go on without it.
    /// Used before a write an older build cannot read (the Tile names migration, final review I3).</summary>
    public async Task<(string? Path, bool Created)> BackupOnceAsync(string tag, DateTime localNow, CancellationToken cancellation = default)
    {
        if (string.IsNullOrEmpty(tag) || tag.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0) throw new ArgumentException("Invalid backup tag.", nameof(tag));
        await _owner.WaitAsync(cancellation).ConfigureAwait(false);
        try {
            return await Task.Run<(string?, bool)>(() => {
                if (!File.Exists(_path)) return (null, false);
                var directory = Path.GetDirectoryName(_path)!; var name = Path.GetFileName(_path);
                var existing = Directory.EnumerateFiles(directory, name + "." + tag + "-*.bak").Order(StringComparer.Ordinal).FirstOrDefault();
                if (existing is not null) return (existing, false);
                var backup = Path.Combine(directory, $"{name}.{tag}-{localNow:yyyyMMddHHmmss}.bak");
                File.Copy(_path, backup, false);   // never overwrites
                return (backup, true);
            }, cancellation).ConfigureAwait(false);
        } finally { _owner.Release(); }
    }
    /// <summary>Always writes a copy of the document to <c>&lt;name&gt;.&lt;tag&gt;-&lt;yyyyMMddHHmmss&gt;.bak</c> beside it (<c>-2</c>, <c>-3</c> when that
    /// name exists), never overwriting, and returns its path. When no document is on disk yet (a clean profile) the copy is an empty show, so there is
    /// always something to roll back to. Throws when the copy cannot be written, so the caller does not go on without it.</summary>
    public async Task<string> BackupCopyAsync(string tag, DateTime localNow, CancellationToken ct = default)
    {
        if (string.IsNullOrEmpty(tag) || tag.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0) throw new ArgumentException("Invalid backup tag.", nameof(tag));
        await _owner.WaitAsync(ct).ConfigureAwait(false);
        try {
            return await Task.Run(() => {
                var directory = Path.GetDirectoryName(_path)!; var name = Path.GetFileName(_path);
                Directory.CreateDirectory(directory);
                var stem = Path.Combine(directory, $"{name}.{tag}-{localNow:yyyyMMddHHmmss}");
                var backup = stem + ".bak";
                for (var n = 2; File.Exists(backup); n++) backup = $"{stem}-{n}.bak";
                if (File.Exists(_path)) File.Copy(_path, backup, false);   // never overwrites
                else using (var file = new FileStream(backup, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                    file.Write(JsonSerializer.SerializeToUtf8Bytes(new GraphicsShowDocument(), Options)); file.Flush(true);
                }
                return backup;
            }, ct).ConfigureAwait(false);
        } finally { _owner.Release(); }
    }
    private static byte[]? Read(string path)
    {
        if (!File.Exists(path)) return null;
        using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);
        if (file.Length > ByteLimit) throw new InvalidDataException("Graphics document exceeds the 2 MiB limit.");
        var bytes = new byte[checked((int)file.Length)]; file.ReadExactly(bytes); return bytes;
    }
    private static string Fingerprint(byte[]? bytes) => bytes is null ? "" : Convert.ToHexString(SHA256.HashData(bytes));
    private static bool InvalidDocument(Exception ex) => ex is JsonException or InvalidDataException or InvalidOperationException or ArgumentException;
    private static void UniqueKeys(JsonElement node)
    {
        if (node.ValueKind == JsonValueKind.Object) {
            var keys = new HashSet<string>(StringComparer.Ordinal);
            foreach (var property in node.EnumerateObject()) { if (!keys.Add(property.Name)) throw new InvalidDataException("Duplicate graphics key."); UniqueKeys(property.Value); }
        } else if (node.ValueKind == JsonValueKind.Array) foreach (var item in node.EnumerateArray()) UniqueKeys(item);
    }
    /// <summary>The same rules <see cref="SaveAsync"/> applies, for the import planner (P5): throws <see cref="InvalidDataException"/>.</summary>
    internal static void ValidateForImport(GraphicsShowDocument document) => Validate(document);
    private static void Validate(GraphicsShowDocument document)
    {
        if (document.StudioLowerThird is { } assigned) {
            if (assigned.Cue is null || assigned.Cue.Draft?.Binding is not null)
                throw new InvalidDataException("Studio look must not persist a live source generation.");
            Validate(document with { StudioLowerThird = null, Cues = [assigned.Cue], AutomationRules = [], Playlist = [], ShotLayouts = [], Designs = [] });
        }
        if (document.SchemaVersion != CurrentSchemaVersion || string.IsNullOrWhiteSpace(document.ShowId) || document.ShowId.Length > 64 ||
            document.Authority is not ("legacy" or "volt") || document.Cues is null || document.Cues.Count > 64 ||
            document.Templates is null || document.Templates.Count > 16 || document.StylePresets is null || document.StylePresets.Count > 64)
            throw new InvalidDataException("Invalid or oversized graphics workspace.");
        var ids = new HashSet<string>(StringComparer.Ordinal);
        foreach (var cue in document.Cues) {
            if (cue is null || string.IsNullOrEmpty(cue.Id) || cue.Id.Length > 64 || !ids.Add(cue.Id) || cue.Name is null || cue.Name.Length > 128 ||
                cue.Scope is not ("global" or "scene") || (cue.Scope == "scene" && string.IsNullOrEmpty(cue.SceneId) == (cue.SceneIds is not { Count: > 0 })) ||
                (cue.Scope == "global" && cue.SceneIds is { Count: > 0 }) ||
                (cue.SceneIds is { } sceneIds && (sceneIds.Count > GraphicsSceneTies.MaxScenes || sceneIds.Any(id => string.IsNullOrEmpty(id) || id.Length > 256) || sceneIds.Distinct(StringComparer.Ordinal).Count() != sceneIds.Count)) ||
                cue.SceneId is null || cue.SceneId.Length > 256 || cue.SourceId is null || cue.SourceId.Length > 256 || cue.Draft is not { } draft ||
                string.IsNullOrEmpty(draft.TemplateId) || draft.TemplateId.Length > 64 || draft.TemplateVersion < 1 || draft.Style?.IsValid != true ||
                (cue.ClockConfiguration is not null && !cue.ClockConfiguration.IsValid) || draft.Animations?.In is null || draft.Animations.Out is null || (draft.Placement is not null && !draft.Placement.IsValid) ||
                draft.Fields.ValueKind != JsonValueKind.Object || draft.Fields.EnumerateObject().Count() > 32)
                throw new InvalidDataException("Invalid saved graphics cue.");
            if(draft.Image is { } image && (string.IsNullOrEmpty(image.TemplateId) || image.TemplateId.Length>64 || image.TemplateVersion<1 || string.IsNullOrEmpty(image.AssetId) || image.AssetId.Length>64)) throw new InvalidDataException("Invalid saved image package reference.");
            if(draft.Scratch is { } scratch) {
                if(scratch.Manifest is null || scratch.Hash is not {Length:64} || Encoding.UTF8.GetByteCount(scratch.Manifest)>256*1024 ||
                    !string.Equals(Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(scratch.Manifest))),scratch.Hash,StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("Invalid private template checksum.");
                using var edited=JsonDocument.Parse(scratch.Manifest,new JsonDocumentOptions {MaxDepth=32});UniqueKeys(edited.RootElement);
                var root=edited.RootElement;
                if(root.ValueKind!=JsonValueKind.Object || !root.TryGetProperty("templateId",out var id) || id.ValueKind!=JsonValueKind.String || id.GetString()!=draft.TemplateId ||
                    !root.TryGetProperty("templateVersion",out var version) || version.ValueKind!=JsonValueKind.Number || !version.TryGetInt32(out var number) || number!=draft.TemplateVersion || GraphicsTemplateEditor.Layers(scratch).Count>64)
                    throw new InvalidDataException("Private template does not match its pinned parent.");
            }
        }
        foreach (var preset in document.StylePresets)
            if (string.IsNullOrWhiteSpace(preset.Key) || preset.Key.Length > 80 || preset.Value?.IsValid != true) throw new InvalidDataException("Invalid saved graphics style.");
        if(document.TemplateStyles is null || document.TemplateStyles.Count>64) throw new InvalidDataException("Too many saved template styles.");
        if(document.Playlist is null || document.Playlist.Count>64 || document.Playlist.Any(r=>r is null || !r.IsValid) || document.Playlist.Select(r=>r.Id).Distinct(StringComparer.Ordinal).Count()!=document.Playlist.Count) throw new InvalidDataException("Invalid saved graphics playlist.");
        if(document.ShotLayouts is null || document.ShotLayouts.Count>32 || document.ShotLayouts.Any(l=>l is null || !l.IsValid) || document.ShotLayouts.Select(l=>l.Id).Distinct(StringComparer.Ordinal).Count()!=document.ShotLayouts.Count) throw new InvalidDataException("Invalid saved shot layouts.");
        if(document.AutomationRules is null || document.AutomationRules.Count>8 || document.AutomationRules.Any(r=>r is null||!r.IsValid) || document.AutomationRules.Select(r=>r.Id).Distinct(StringComparer.Ordinal).Count()!=document.AutomationRules.Count || document.AutomationRules.Select(r=>r.InstanceId).Distinct(StringComparer.Ordinal).Count()!=document.AutomationRules.Count) throw new InvalidDataException("Invalid saved automation rule configuration.");
        foreach(var preset in document.TemplateStyles)
            if(string.IsNullOrWhiteSpace(preset.Key) || preset.Key.Length>80 || preset.Value is not {Appearance.IsValid:true} style ||
                string.IsNullOrEmpty(style.TemplateId) || style.TemplateId.Length>64 || style.Fields.ValueKind!=JsonValueKind.Object ||
                Encoding.UTF8.GetByteCount(style.Fields.GetRawText())>65536 || style.Fields.EnumerateObject().Count()>32)
                throw new InvalidDataException("Invalid saved template style.");
        if (document.Feeds is not { Count: <= 32 } ||
            document.Feeds.Any(feed => feed is null || !feed.Valid() || feed.Generation == 0) ||
            document.Feeds.Select(feed => feed.Id).Distinct(StringComparer.Ordinal).Count() != document.Feeds.Count ||
            document.Feeds.Count(feed => feed is { Format: "wss", Enabled: true }) > GraphicsFeedDefinition.MaxActivePushFeeds)
            throw new InvalidDataException("Invalid saved graphics feed definitions.");
        if (document.DataSources is not { Count: <= 32 } ||
            document.DataSources.Any(source => source is null || !source.Valid() ||
                (source.FeedSequence is not null) != document.Feeds.Any(feed => feed.Id == source.Id && feed.Format == "wss")) ||
            document.DataSources.Select(source => source.Id).Distinct(StringComparer.Ordinal).Count() != document.DataSources.Count)
            throw new InvalidDataException("Invalid graphics datasets.");
        if (document.SlotSettings is { IsValid: false }) throw new InvalidDataException("Invalid graphics slot settings.");
        if (document.Palette is { IsValid: false }) throw new InvalidDataException("Invalid graphics palette.");
        if (document.SourceColumns is not { Count: <= GraphicsSourceColumn.MaxColumns } ||
            document.SourceColumns.Any(column => column is null || !column.IsValid()) ||
            document.SourceColumns.Select(column => column.Id).Distinct(StringComparer.Ordinal).Count() != document.SourceColumns.Count)
            throw new InvalidDataException("Invalid graphics Sources columns.");
        if(document.Designs is null || document.Designs.Count>GraphicsDesignIds.MaxDesigns || document.Designs.Any(d=>!ValidDesign(d)) ||
            document.Designs.Select(d=>d.DesignId).Distinct(StringComparer.Ordinal).Count()!=document.Designs.Count ||
            document.Designs.Select(d=>d.TemplateId).Distinct(StringComparer.Ordinal).Count()!=document.Designs.Count) throw new InvalidDataException("Invalid saved graphics designs.");
        foreach (var template in document.Templates)
            if (template is null || string.IsNullOrEmpty(template.TemplateId) || template.TemplateId.Length > 64 || template.TemplateVersion < 1 ||
                template.ManifestHash is not { Length: 64 } || !template.ManifestHash.All(Uri.IsHexDigit) ||
                template.PackageRoot is null || template.PackageRoot.Length > 2048 || template.PackageRoot.Contains('\0') ||
                template.Definition.ValueKind != JsonValueKind.Object || Encoding.UTF8.GetByteCount(template.Definition.GetRawText()) > 256 * 1024)
                throw new InvalidDataException("Invalid saved template document.");
    }
    internal static bool ValidDesign(GraphicsDesign? d) => d is not null &&
        d.DesignId is { Length: > 0 and <= 64 } && d.Name is { Length: > 0 and <= GraphicsDesignIds.MaxNameLength } && d.Family is { Length: > 0 and <= 32 } &&
        d.TemplateId is not null && GraphicsDesignIds.IsDesignTemplateId(d.TemplateId) && d.TemplateVersion >= 1 &&
        d.Definition.ValueKind == JsonValueKind.Object && Encoding.UTF8.GetByteCount(d.Definition.GetRawText()) <= 256 * 1024 &&
        d.Assets is { Count: <= 32 } && d.Assets.All(ValidDesignAsset) && d.Assets.Select(a=>a.AssetId).Distinct(StringComparer.Ordinal).Count()==d.Assets.Count;
    private static bool ValidDesignAsset(GraphicsDesignAsset? a) => a is not null && GraphicsDesignIds.IsNativeId(a.AssetId) &&
        a.Sha256 is { Length: 64 } && a.Sha256.All(Uri.IsHexDigit) && a.RelativePath is { Length: > 0 and <= 260 } &&
        !Path.IsPathRooted(a.RelativePath) && a.RelativePath.Split('/', (char)92).All(ValidPathSegment);
    private static bool ValidPathSegment(string segment) => segment.Length > 0 && segment != ".." &&
        segment.IndexOfAny(Path.GetInvalidFileNameChars()) < 0 && segment.IndexOfAny(Path.GetInvalidPathChars()) < 0;
}
