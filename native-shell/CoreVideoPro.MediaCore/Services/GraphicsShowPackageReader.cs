using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A show graphics file was refused. <see cref="Exception.Message"/> is the exact operator sentence.</summary>
// InvalidDataException is sealed, so this derives from Exception; callers catch GraphicsShowPackageException by name.
public sealed class GraphicsShowPackageException : Exception
{
    public GraphicsShowPackageException(string reason) : base(reason) { }
    /// <summary><paramref name="inner"/> is the real fault behind an "unreadable" refusal, kept so a reader bug is never hidden as "damaged".</summary>
    public GraphicsShowPackageException(string reason, Exception inner) : base(reason, inner) { }
}

/// <summary>A verified <c>.cvpgraphics</c> file. <see cref="Definitions"/> is keyed by entry path; <see cref="AssetHashes"/> maps
/// asset entry path to its verified SHA-256. Asset bytes stay in the file until <see cref="GraphicsShowPackageReader.StageAssetsAsync"/>.</summary>
public sealed record GraphicsShowPackage(GraphicsShowManifest Manifest, GraphicsShowPackageContent Content,
    IReadOnlyDictionary<string, JsonElement> Definitions, IReadOnlyDictionary<string, string> AssetHashes, string PackageSha256);

/// <summary>The one parser of untrusted <c>.cvpgraphics</c> bytes (P5). Every size is counted while reading (a zip header is never
/// trusted), every entry must be declared in the manifest with its SHA-256 and byte count, and one mismatch refuses the whole file.
/// No archive path is ever used as a filesystem path: <see cref="StageAssetsAsync"/>, the only writing member, writes
/// <c>&lt;assetRoot&gt;/assets/&lt;sha&gt;.&lt;ext&gt;</c> from the verified hash, through <see cref="GraphicsPackageReader.NoReparse"/>.
/// Hashes detect damage and partial edits; they never prove who made the file.</summary>
public static partial class GraphicsShowPackageReader
{
    private const string TemplatesPrefix = "templates/";
    private const int MaxPinnedTemplates = 16, MaxTemplateEntries = GraphicsDesignIds.MaxDesigns + MaxPinnedTemplates;

    private static Regex TemplateName() => GraphicsShowPackageFormat.TemplateEntry;
    private static Regex AssetName() => GraphicsShowPackageFormat.AssetEntry;

    private static readonly JsonSerializerOptions Lenient = new(GraphicsDocumentStore.JsonOptions) { MaxDepth = 32 };
    private static readonly JsonSerializerOptions Strict = new(GraphicsDocumentStore.JsonOptions)
    { MaxDepth = 32, UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow };
    private static readonly JsonDocumentOptions DocumentOptions = new() { MaxDepth = 32 };

    /// <summary>Test hook: counts decompressed bytes actually read from entries.</summary>
    internal sealed class ReadCounter
    {
        public long Expanded;
        /// <summary>Test seam: runs inside the steps 6-8 guard, so a test can prove an unexpected fault is logged and kept as InnerException.</summary>
        public Action? Fault;
    }

    public static Task<GraphicsShowPackage> ReadAsync(string path, CancellationToken ct = default) => ReadAsync(path, null, ct);

    internal static Task<GraphicsShowPackage> ReadAsync(string path, ReadCounter? counter, CancellationToken ct = default) =>
        Task.Run(() => Guarded(() => Read(path, counter, ct)), ct);

    /// <summary>Copies the named assets to <c>&lt;assetRoot&gt;/assets/&lt;sha&gt;.&lt;ext&gt;</c> after re-hashing the whole file against
    /// <paramref name="expectedPackageSha256"/>. Returns how many files were newly written; a same-hash file already there is kept.</summary>
    public static Task<int> StageAssetsAsync(string path, string expectedPackageSha256, IReadOnlyCollection<string> assetPaths, string assetRoot,
        CancellationToken ct = default) => Task.Run(() => Guarded(() => Stage(path, expectedPackageSha256, assetPaths, assetRoot, ct)), ct);

    /// <summary>Only <see cref="GraphicsShowPackageException"/> (or cancellation) ever leaves a public member: anything unexpected from
    /// a hostile file or the filesystem becomes the honest "damaged or can't be read" sentence. Temp files are cleaned in their own finally.</summary>
    private static T Guarded<T>(Func<T> work)
    {
        try { return work(); }
        catch (Exception ex) when (ex is not (GraphicsShowPackageException or OperationCanceledException))
        {
            DiagnosticLog.WriteException("media-core.log", "show graphics file: unexpected fault", ex);
            throw new GraphicsShowPackageException(GraphicsShowFileWords.Unreadable, ex);
        }
    }

    // ------------------------------------------------------------------ read

    private static GraphicsShowPackage Read(string path, ReadCounter? counter, CancellationToken ct)
    {
        // 1. Path, size, package hash over exactly the bytes that are parsed.
        var bytes = LoadFile(path);
        var packageSha = GraphicsShowPackageHash.Sha256Hex(bytes);
        var fileName = Clean(Path.GetFileName(path));
        using var archive = OpenZip(bytes, fileName);

        // 2. Entries: count, names, kinds, duplicates, shapes, asset count.
        var ordered = Entries(archive, fileName);

        // 3. Declared sizes and the ratio rule, before anything is decompressed.
        CheckSizes(ordered);

        // 4. manifest.json.
        var entries = ordered.ToDictionary(e => e.FullName, StringComparer.Ordinal);
        if (!entries.TryGetValue(GraphicsShowPackageFormat.ManifestPath, out var manifestEntry)) throw Damaged(GraphicsShowPackageFormat.ManifestPath);
        var manifestBytes = ReadEntry(manifestEntry, manifestEntry.Length, null, counter, ct, out _);
        var manifest = ParseManifest(manifestBytes);

        // 5. The entry set equals the manifest's; each entry's real bytes and hash equal the declared ones.
        var declared = new Dictionary<string, GraphicsShowManifestEntry>(StringComparer.Ordinal);
        foreach (var entry in manifest.Entries)
        {
            if (entry is null || entry.Path is null || entry.Sha256 is null || !IsSha(entry.Sha256) || entry.Bytes < 0 ||
                entry.Path == GraphicsShowPackageFormat.ManifestPath || !declared.TryAdd(entry.Path, entry))
                throw Damaged(GraphicsShowPackageFormat.ManifestPath);
        }
        foreach (var entry in ordered)
            if (entry.FullName != GraphicsShowPackageFormat.ManifestPath && !declared.ContainsKey(entry.FullName)) throw Damaged(entry.FullName);
        foreach (var path2 in declared.Keys)
            if (!entries.ContainsKey(path2)) throw Damaged(path2);

        byte[]? showBytes = null;
        var templateBytes = new Dictionary<string, byte[]>(StringComparer.Ordinal);
        var assetHashes = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var entry in ordered)
        {
            ct.ThrowIfCancellationRequested();
            var name = entry.FullName;
            if (name == GraphicsShowPackageFormat.ManifestPath) continue;
            var expected = declared[name];
            if (entry.Length != expected.Bytes) throw Damaged(name);
            var asset = AssetName().Match(name);
            if (asset.Success && asset.Groups["sha"].Value != expected.Sha256) throw Damaged(name);
            var data = ReadEntry(entry, expected.Bytes, null, counter, ct, out var sha, keep: !asset.Success);
            if (sha != expected.Sha256) throw Damaged(name);
            if (asset.Success) assetHashes.Add(name, sha);
            else if (name == GraphicsShowPackageFormat.ShowPath) showBytes = data;
            else templateBytes.Add(name, data!);
        }
        if (showBytes is null) throw Damaged(GraphicsShowPackageFormat.ShowPath);

        // 6. show.json: strict members, then each object checked.
        GraphicsShowPackageContent raw, content;
        Dictionary<string, JsonElement> definitions;
        try
        {
            counter?.Fault?.Invoke();
            (raw, content) = ParseShow(showBytes);

            // 7. Definitions and the images they name.
            definitions = CheckDefinitions(content, templateBytes, assetHashes);

            // 8. Item hashes recomputed from the content.
            CheckItems(manifest, raw, definitions);
        }
        catch (Exception ex) when (ex is not (GraphicsShowPackageException or OperationCanceledException))
        {
            // e.g. a null where a model validator expects a string. Logged and kept: a real reader bug must not hide as "damaged".
            DiagnosticLog.WriteException("media-core.log", "show graphics file: unexpected fault reading show.json", ex);
            throw new GraphicsShowPackageException(GraphicsShowFileWords.Damaged(GraphicsShowPackageFormat.ShowPath), ex);
        }

        return new(manifest, content, definitions, assetHashes, packageSha);
    }

    private static byte[] LoadFile(string path)
    {
        if (string.IsNullOrWhiteSpace(path) || !Path.IsPathFullyQualified(path) || path.Contains('\0') ||
            path.StartsWith(@"\\?\", StringComparison.Ordinal) || path.StartsWith(@"\\.\", StringComparison.Ordinal) ||
            !path.EndsWith(GraphicsShowPackageFormat.Extension, StringComparison.OrdinalIgnoreCase))
            throw new GraphicsShowPackageException(GraphicsShowFileWords.ChooseFile);
        var full = Path.GetFullPath(path);
        NoReparse(full);
        try
        {
            using var file = new FileStream(full, FileMode.Open, FileAccess.Read, FileShare.Read, 1, FileOptions.SequentialScan);
            if (file.Length > GraphicsShowPackageFormat.MaxArchiveBytes) throw new GraphicsShowPackageException(GraphicsShowFileWords.TooLarge);
            var bytes = new byte[file.Length];
            file.ReadExactly(bytes);
            if (file.ReadByte() != -1) throw new GraphicsShowPackageException(GraphicsShowFileWords.TooLarge); // grew while reading
            return bytes;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            throw new GraphicsShowPackageException(GraphicsShowFileWords.CouldNotRead(ex.Message));
        }
    }

    private static ZipArchive OpenZip(byte[] bytes, string fileName)
    {
        try { return new ZipArchive(new MemoryStream(bytes, false), ZipArchiveMode.Read, false, new UTF8Encoding(false, true)); }
        catch (Exception ex) when (IsArchiveFault(ex)) { throw Damaged(fileName); }
    }

    private static List<ZipArchiveEntry> Entries(ZipArchive archive, string fileName)
    {
        IReadOnlyCollection<ZipArchiveEntry> all;
        try { all = archive.Entries; }
        catch (Exception ex) when (IsArchiveFault(ex)) { throw Damaged(fileName); }
        if (all.Count > GraphicsShowPackageFormat.MaxEntries) throw Damaged(fileName);
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var list = new List<ZipArchiveEntry>(all.Count);
        int assets = 0, templates = 0;
        foreach (var entry in all)
        {
            var name = entry.FullName;
            if (!SafeName(name) || !PlainFile(entry) || !seen.Add(name) || !KnownShape(name)) throw Damaged(name);
            if (AssetName().IsMatch(name) && ++assets > GraphicsShowPackageFormat.MaxAssets) throw Damaged(name);
            // At most one definition per design and per pinned template: refuse before any is decompressed.
            if (TemplateName().IsMatch(name) && ++templates > MaxTemplateEntries) throw Damaged(name);
            list.Add(entry);
        }
        return list;
    }

    /// <summary>The <see cref="GraphicsPackageReader"/> name rules.</summary>
    private static bool SafeName(string name) =>
        name.Length is > 0 and <= 200 && !name.Contains('\\') && !name.Contains(':') && !name.StartsWith('/') && !name.Any(char.IsControl) &&
        !name.Split('/').Any(p => p is "." or ".." || p.EndsWith(' ') || p.EndsWith('.'));

    /// <summary>A regular file: no directory (by name, unix mode or DOS bit), link, reparse point or special file.</summary>
    private static bool PlainFile(ZipArchiveEntry entry)
    {
        var attributes = entry.ExternalAttributes;
        var unixType = (attributes >> 16) & 0xF000;
        return unixType is 0 or 0x8000 && (attributes & 0x10) == 0 && (attributes & 0x400) == 0 && !entry.FullName.EndsWith('/');
    }

    private static bool KnownShape(string name) =>
        name is GraphicsShowPackageFormat.ManifestPath or GraphicsShowPackageFormat.ShowPath || TemplateName().IsMatch(name) || AssetName().IsMatch(name);

    private static long Cap(string name) =>
        name == GraphicsShowPackageFormat.ManifestPath ? GraphicsShowPackageFormat.MaxManifestBytes
        : name == GraphicsShowPackageFormat.ShowPath ? GraphicsShowPackageFormat.MaxShowBytes
        : name.StartsWith(TemplatesPrefix, StringComparison.Ordinal) ? GraphicsShowPackageFormat.MaxTemplateBytes
        : GraphicsShowPackageFormat.MaxAssetBytes;

    private static void CheckSizes(IEnumerable<ZipArchiveEntry> entries)
    {
        long total = 0;
        foreach (var entry in entries)
        {
            if (entry.Length < 0 || entry.CompressedLength < 0 || entry.Length > Cap(entry.FullName) ||
                GraphicsShowPackageFormat.ExceedsRatio(entry.Length, entry.CompressedLength))
                throw new GraphicsShowPackageException(GraphicsShowFileWords.Expands);
            total += entry.Length;
            if (total > GraphicsShowPackageFormat.MaxExpandedBytes) throw new GraphicsShowPackageException(GraphicsShowFileWords.Expands);
        }
    }

    /// <summary>Reads exactly <paramref name="expected"/> bytes: one byte more, or fewer, refuses the entry. Never decompresses more
    /// than <paramref name="expected"/> + 1 bytes. Writes to <paramref name="sink"/> when given, keeps the bytes when asked.</summary>
    private static byte[]? ReadEntry(ZipArchiveEntry entry, long expected, Stream? sink, ReadCounter? counter, CancellationToken ct,
        out string sha, bool keep = true)
    {
        var name = entry.FullName;
        using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        using var memory = keep ? new MemoryStream((int)Math.Min(expected, int.MaxValue)) : null;
        var buffer = new byte[64 * 1024];
        long total = 0;
        try
        {
            using var input = entry.Open();
            while (true)
            {
                ct.ThrowIfCancellationRequested();
                var want = (int)Math.Min(buffer.Length, expected - total + 1);
                var read = input.Read(buffer, 0, want);
                if (read == 0) break;
                total += read;
                if (counter is not null) counter.Expanded += read;
                if (total > expected) throw Damaged(name);
                hash.AppendData(buffer, 0, read);
                memory?.Write(buffer, 0, read);
                sink?.Write(buffer, 0, read);
            }
        }
        catch (Exception ex) when (IsArchiveFault(ex)) { throw Damaged(name); }
        if (total != expected) throw Damaged(name);
        sha = Convert.ToHexString(hash.GetHashAndReset()).ToLowerInvariant();
        return memory?.ToArray();
    }

    private static GraphicsShowManifest ParseManifest(byte[] bytes)
    {
        const string name = GraphicsShowPackageFormat.ManifestPath;
        using var document = ParseJson(bytes, name);
        var root = document.RootElement;
        if (root.ValueKind != JsonValueKind.Object) throw Damaged(name);
        if (!root.TryGetProperty("format", out var format) || format.ValueKind != JsonValueKind.String || format.GetString() != GraphicsShowPackageFormat.Format)
            throw Damaged(name);
        if (!root.TryGetProperty("formatVersion", out var version) || version.ValueKind != JsonValueKind.Number || !version.TryGetInt32(out var number))
            throw Damaged(name);
        if (number > GraphicsShowPackageFormat.Version) throw new GraphicsShowPackageException(GraphicsShowFileWords.NewerFormat(number));
        if (number < GraphicsShowPackageFormat.Version) throw Damaged(name);
        var manifest = Deserialize<GraphicsShowManifest>(root, name);
        if (manifest.Format != GraphicsShowPackageFormat.Format || manifest.FormatVersion != GraphicsShowPackageFormat.Version ||
            manifest.AppVersion is not { Length: <= 128 } || manifest.ShowName is not { Length: <= 1024 } ||
            manifest.Entries is null || manifest.Items is not { Count: <= 4096 } || manifest.Items.Any(i => i is null || i.Key is null || i.Kind is null || i.Name is null || i.ContentHash is null) ||
            manifest.Scenes is not { Count: <= 4096 } || manifest.Scenes.Any(s => s is null || s.SceneId is not { Length: > 0 and <= 256 } || s.SceneName is not { Length: <= 256 }) ||
            manifest.BuiltInTemplates is not { Count: <= 4096 } ||
            manifest.BuiltInTemplates.Any(t => t is null || !GraphicsDesignIds.IsNativeId(t.TemplateId) || t.TemplateVersion < 1 ||
                t.PackId is { Length: > 128 } || t.PackVersion is { Length: > 64 }) ||
            manifest.Fonts is not { Count: <= 4096 } ||
            manifest.Fonts.Any(f => f is null || f.Family is not { Length: > 0 and <= 128 } || f.Source is not ("pack" or "windows" or "left-out") ||
                f.PackId is { Length: > 128 } || f.PackVersion is { Length: > 64 }))
            throw Damaged(name);
        return manifest;
    }

    private static (GraphicsShowPackageContent Raw, GraphicsShowPackageContent Content) ParseShow(byte[] bytes)
    {
        const string name = GraphicsShowPackageFormat.ShowPath;
        using var document = ParseJson(bytes, name);
        if (document.RootElement.ValueKind != JsonValueKind.Object) throw Damaged(name);
        // A feed's sign-in and on/off state never travel. A hand-built file that carries them still imports, without them.
        var node = JsonNode.Parse(document.RootElement.GetRawText(), null, DocumentOptions)!;
        foreach (var feeds in ((JsonObject)node).Where(p => p.Key.Equals("feeds", StringComparison.OrdinalIgnoreCase)).Select(p => p.Value).OfType<JsonArray>().ToList())
            foreach (var feed in feeds.OfType<JsonObject>())
                foreach (var key in feed.Select(p => p.Key).Where(k => k.Equals("credentialReference", StringComparison.OrdinalIgnoreCase) ||
                             k.Equals("enabled", StringComparison.OrdinalIgnoreCase)).ToList())
                    feed.Remove(key);
        using var stripped = JsonDocument.Parse(node.ToJsonString(), DocumentOptions);
        var raw = Deserialize<GraphicsShowPackageContent>(stripped.RootElement, name);
        if (raw.Palette?.Metadata is { Count: > 0 }) throw new GraphicsShowPackageException(GraphicsShowFileWords.UnknownSettings);
        if (!ValidContent(raw)) throw Damaged(name);
        var content = raw with { Rows = raw.Rows.Select(GraphicsShowPackageRows.ForImport).ToList() };
        return (raw, content);
    }

    private static bool ValidContent(GraphicsShowPackageContent c)
    {
        if (!RequiredStrings(c)) return false;
        if (c.Rows is not { Count: <= 64 } || c.Rows.Any(r => r is null || !r.IsValid) || !Unique(c.Rows.Select(r => r.Id))) return false;
        if (c.ShotLayouts is not { Count: <= 32 } || c.ShotLayouts.Any(l => l is null || !l.IsValid) || !Unique(c.ShotLayouts.Select(l => l.Id))) return false;
        if (c.Palette is { IsValid: false } || c.SlotSettings is { IsValid: false }) return false;
        if (c.Feeds is not { Count: <= 32 } || c.Feeds.Any(f => f is null || f.Id is null || f.Name is null || f.Format is null || f.KeyColumn is null || !f.ToDefinition().Valid()) ||
            !Unique(c.Feeds.Select(f => f.Id))) return false;
        if (c.DataSources is not { Count: <= 32 } || c.DataSources.Any(d => d is null || !d.Valid() ||
                (d.FeedSequence is not null) != c.Feeds.Any(f => f.Id == d.Id && f.Format == "wss")) ||
            !Unique(c.DataSources.Select(d => d.Id))) return false;
        if (c.SourceColumns is not { Count: <= GraphicsSourceColumn.MaxColumns } || c.SourceColumns.Any(s => s is null || !s.IsValid()) ||
            !Unique(c.SourceColumns.Select(s => s.Id))) return false;
        if (c.Designs is not { Count: <= GraphicsDesignIds.MaxDesigns } || c.Designs.Any(d => d is null ||
                !GraphicsDocumentStore.ValidDesign(new GraphicsDesign(d.DesignId, d.Name, d.Family, d.TemplateId, d.TemplateVersion,
                    EmptyObject, d.Assets, d.UpdatedAt)) ||
                d.DefinitionPath != GraphicsShowPackageFormat.TemplatePath(d.TemplateId, d.TemplateVersion)) ||
            !Unique(c.Designs.Select(d => d.DesignId)) || !Unique(c.Designs.Select(d => d.TemplateId))) return false;
        if (c.Templates is not { Count: <= MaxPinnedTemplates } || c.Templates.Any(t => t is null || !GraphicsDesignIds.IsNativeId(t.TemplateId) || t.TemplateVersion < 1 ||
                t.ManifestHash is not { Length: 64 } || !t.ManifestHash.All(Uri.IsHexDigit) ||
                t.DefinitionPath != GraphicsShowPackageFormat.TemplatePath(t.TemplateId, t.TemplateVersion)) ||
            !Unique(c.Templates.Select(t => t.DefinitionPath)) ||
            c.Templates.Any(t => c.Designs.Any(d => d.TemplateId == t.TemplateId))) return false;
        return true;
    }

    /// <summary>Nulls where the model validators expect strings are refused here, before any validator dereferences them.</summary>
    private static bool RequiredStrings(GraphicsShowPackageContent c) =>
        (c.Rows is null || c.Rows.All(r => r is null || (r.Id is not null && r.Kind is not null && r.Name is not null &&
            (r.Variants is null || r.Variants.All(v => v is null || v.Id is not null && v.Name is not null))))) &&
        (c.ShotLayouts is null || c.ShotLayouts.All(l => l is null || (l.Id is not null && l.Name is not null &&
            (l.RowIds is null || l.RowIds.All(id => id is not null)) && (l.RowSettings is null || l.RowSettings.Values.All(v => v is not null))))) &&
        (c.Feeds is null || c.Feeds.All(f => f is null || f.Id is not null && f.Name is not null && f.Format is not null && f.KeyColumn is not null)) &&
        (c.DataSources is null || c.DataSources.All(d => d is null || d.Id is not null && d.Name is not null)) &&
        (c.SourceColumns is null || c.SourceColumns.All(s => s is null || s.Id is not null && s.Label is not null)) &&
        (c.Designs is null || c.Designs.All(d => d is null || d.DesignId is not null && d.Name is not null && d.Family is not null &&
            d.TemplateId is not null && d.DefinitionPath is not null && (d.Assets is null || d.Assets.All(a => a is null || a.AssetId is not null && a.Sha256 is not null && a.RelativePath is not null)) &&
            (d.TileName is null || d.TileName.Variant is "full" or "compact" && d.TileName.PartnerDesignId is not null))) &&
        (c.Templates is null || c.Templates.All(t => t is null || t.TemplateId is not null && t.ManifestHash is not null && t.DefinitionPath is not null));

    private static readonly JsonElement EmptyObject = JsonDocument.Parse("{}").RootElement.Clone();

    private static Dictionary<string, JsonElement> CheckDefinitions(GraphicsShowPackageContent content, Dictionary<string, byte[]> templates,
        IReadOnlyDictionary<string, string> assets)
    {
        var definitions = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
        var records = content.Designs.Select(d => (d.DefinitionPath, d.TemplateId, d.TemplateVersion, (IReadOnlyList<GraphicsDesignAsset>?)d.Assets))
            .Concat(content.Templates.Select(t => (t.DefinitionPath, t.TemplateId, t.TemplateVersion, (IReadOnlyList<GraphicsDesignAsset>?)null)));
        foreach (var (path, templateId, templateVersion, designAssets) in records)
        {
            if (!templates.TryGetValue(path, out var bytes) || bytes.Length > GraphicsShowPackageFormat.MaxTemplateBytes) throw Damaged(path);
            using var document = ParseJson(bytes, path);
            var root = document.RootElement;
            if (root.ValueKind != JsonValueKind.Object ||
                !root.TryGetProperty("templateId", out var id) || id.ValueKind != JsonValueKind.String || id.GetString() != templateId ||
                !root.TryGetProperty("templateVersion", out var version) || version.ValueKind != JsonValueKind.Number ||
                !version.TryGetInt32(out var number) || number != templateVersion)
                throw Damaged(path);
            if (root.TryGetProperty("assets", out var list))
            {
                if (list.ValueKind != JsonValueKind.Array) throw Damaged(path);
                foreach (var asset in list.EnumerateArray())
                {
                    if (asset.ValueKind != JsonValueKind.Object || !asset.TryGetProperty("file", out var file) || file.ValueKind != JsonValueKind.String ||
                        !asset.TryGetProperty("sha256", out var sha) || sha.ValueKind != JsonValueKind.String ||
                        !assets.TryGetValue(file.GetString()!, out var actual) || !actual.Equals(sha.GetString(), StringComparison.OrdinalIgnoreCase))
                        throw Damaged(path);
                }
            }
            foreach (var asset in designAssets ?? [])
            {
                var packagePath = "assets/" + asset.Sha256.ToLowerInvariant() + Path.GetExtension(asset.RelativePath).ToLowerInvariant();
                if (!assets.TryGetValue(packagePath, out var actual) || !actual.Equals(asset.Sha256, StringComparison.OrdinalIgnoreCase)) throw Damaged(path);
            }
            definitions.Add(path, root.Clone());
        }
        foreach (var path in templates.Keys)
            if (!definitions.ContainsKey(path)) throw Damaged(path); // a definition nothing uses
        return definitions;
    }

    private static void CheckItems(GraphicsShowManifest manifest, GraphicsShowPackageContent raw, IReadOnlyDictionary<string, JsonElement> definitions)
    {
        var expected = new Dictionary<string, (string Kind, string Hash)>(StringComparer.Ordinal);
        void Add(string key, string kind, string hash)
        {
            if (!expected.TryAdd(key, (kind, hash))) throw Damaged(GraphicsShowPackageFormat.ShowPath);
        }
        foreach (var row in raw.Rows) Add($"row:{row.Id}", "row", GraphicsShowPackageHash.ItemHash(row, "id"));
        foreach (var layout in raw.ShotLayouts) Add($"layout:{layout.Id}", "layout", GraphicsShowPackageHash.ItemHash(layout, "id"));
        foreach (var design in raw.Designs)
            Add($"design:{design.DesignId}", "design", GraphicsShowPackageHash.ItemHash(definitions[design.DefinitionPath], "templateId", "templateVersion"));
        foreach (var template in raw.Templates)
            Add($"template:{template.TemplateId}@{template.TemplateVersion}", "template", GraphicsShowPackageHash.ItemHash(definitions[template.DefinitionPath]));
        foreach (var source in raw.DataSources) Add($"dataset:{source.Id}", "dataset", GraphicsShowPackageHash.ItemHash(source));
        foreach (var feed in raw.Feeds) Add($"feed:{feed.Id}", "feed", GraphicsShowPackageHash.ItemHash(feed));
        foreach (var column in raw.SourceColumns) Add($"sourceColumn:{column.Id}", "sourceColumn", GraphicsShowPackageHash.ItemHash(column));
        if (raw.Palette is not null) Add("palette", "palette", GraphicsShowPackageHash.ItemHash(raw.Palette));
        if (raw.SlotSettings is not null) Add("slotSettings", "slotSettings", GraphicsShowPackageHash.ItemHash(raw.SlotSettings));

        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var item in manifest.Items)
        {
            if (!seen.Add(item.Key) || !expected.TryGetValue(item.Key, out var want) || want.Kind != item.Kind || want.Hash != item.ContentHash)
                throw Damaged(item.Key);
        }
        foreach (var key in expected.Keys)
            if (!seen.Contains(key)) throw Damaged(key);
    }

    // ------------------------------------------------------------------ stage

    private static int Stage(string path, string expectedPackageSha256, IReadOnlyCollection<string> assetPaths, string assetRoot, CancellationToken ct)
    {
        if (string.IsNullOrWhiteSpace(assetRoot) || !Path.IsPathFullyQualified(assetRoot) || assetRoot.Contains('\0') ||
            assetRoot.StartsWith(@"\\?\", StringComparison.Ordinal) || assetRoot.StartsWith(@"\\.\", StringComparison.Ordinal))
            throw new GraphicsShowPackageException(GraphicsShowFileWords.ChooseAssetFolder);
        ArgumentNullException.ThrowIfNull(assetPaths);
        var bytes = LoadFile(path);
        if (expectedPackageSha256 is null || GraphicsShowPackageHash.Sha256Hex(bytes) != expectedPackageSha256.ToLowerInvariant())
            throw new GraphicsShowPackageException(GraphicsShowFileWords.FileChanged);
        var fileName = Clean(Path.GetFileName(path));
        using var archive = OpenZip(bytes, fileName);
        var entries = Entries(archive, fileName);
        CheckSizes(entries);
        var byName = entries.ToDictionary(e => e.FullName, StringComparer.Ordinal);

        // Every requested path is checked before anything is written.
        var work = new List<(ZipArchiveEntry Entry, string Sha, string Extension)>();
        var requested = new HashSet<string>(StringComparer.Ordinal);
        foreach (var assetPath in assetPaths)
        {
            var match = assetPath is null ? Match.Empty : AssetName().Match(assetPath);
            if (!match.Success || !byName.TryGetValue(assetPath!, out var entry)) throw Damaged(assetPath ?? "");
            if (requested.Add(assetPath!)) work.Add((entry, match.Groups["sha"].Value, match.Groups["ext"].Value));
        }

        var root = Path.GetFullPath(assetRoot);
        var folder = Path.Combine(root, "assets");
        NoReparse(root);
        NoReparse(folder);
        try
        {
            Directory.CreateDirectory(folder);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        { throw new GraphicsShowPackageException(GraphicsShowFileWords.CouldNotWriteImages(ex.Message)); }
        NoReparse(folder);

        var written = 0;
        foreach (var (entry, sha, extension) in work)
        {
            ct.ThrowIfCancellationRequested();
            var fileNameOnDisk = sha + extension; // derived from the verified pattern, never the archive's own string
            var destination = Path.Combine(folder, fileNameOnDisk);
            if (!string.Equals(Path.GetDirectoryName(destination), folder, StringComparison.OrdinalIgnoreCase)) throw Damaged(entry.FullName);
            NoReparse(destination);
            if (File.Exists(destination))
            {
                if (!SameHash(destination, sha)) throw new GraphicsShowPackageException(GraphicsShowFileWords.AssetNeedsRepair(fileNameOnDisk));
                continue;
            }
            var temporary = Path.Combine(folder, ".cvpgraphics-" + Guid.NewGuid().ToString("N") + ".tmp");
            try
            {
                string actual;
                using (var output = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                {
                    ReadEntry(entry, entry.Length, output, null, ct, out actual, keep: false);
                    output.Flush(true);
                }
                if (actual != sha) throw Damaged(entry.FullName);
                NoReparse(folder);
                NoReparse(destination);
                try { File.Move(temporary, destination, false); }
                catch (IOException) when (File.Exists(destination))
                {
                    // Written by someone else meanwhile: keep it only if it is the same image.
                    if (!SameHash(destination, sha)) throw new GraphicsShowPackageException(GraphicsShowFileWords.AssetNeedsRepair(fileNameOnDisk));
                    continue;
                }
                written++;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            { throw new GraphicsShowPackageException(GraphicsShowFileWords.CouldNotWriteImages(ex.Message)); }
            finally { try { if (File.Exists(temporary)) File.Delete(temporary); } catch (IOException) { } catch (UnauthorizedAccessException) { } }
        }
        return written;
    }

    private static bool SameHash(string file, string sha)
    {
        try
        {
            using var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.Read, 65536, FileOptions.SequentialScan);
            return Convert.ToHexString(SHA256.HashData(stream)).Equals(sha, StringComparison.OrdinalIgnoreCase);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        { throw new GraphicsShowPackageException(GraphicsShowFileWords.CouldNotRead(ex.Message)); }
    }

    // ------------------------------------------------------------------ helpers

    private static void NoReparse(string path)
    {
        try { GraphicsPackageReader.NoReparse(path); }
        catch (InvalidDataException ex) { throw new GraphicsShowPackageException(ex.Message); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        { throw new GraphicsShowPackageException(GraphicsShowFileWords.CouldNotRead(ex.Message)); }
    }

    private static JsonDocument ParseJson(byte[] bytes, string name)
    {
        try
        {
            var document = JsonDocument.Parse(bytes, DocumentOptions);
            try { UniqueKeys(document.RootElement, name); }
            catch { document.Dispose(); throw; }
            return document;
        }
        catch (JsonException) { throw Damaged(name); }
        catch (ArgumentException) { throw Damaged(name); }
    }

    private static void UniqueKeys(JsonElement node, string name)
    {
        if (node.ValueKind == JsonValueKind.Object)
        {
            var keys = new HashSet<string>(StringComparer.Ordinal);
            foreach (var property in node.EnumerateObject())
            {
                if (!keys.Add(property.Name)) throw Damaged(name);
                UniqueKeys(property.Value, name);
            }
        }
        else if (node.ValueKind == JsonValueKind.Array)
            foreach (var item in node.EnumerateArray()) UniqueKeys(item, name);
    }

    /// <summary>Damaged when the JSON does not fit the types at all; unknown settings when it fits but carries members this build lacks.</summary>
    private static T Deserialize<T>(JsonElement element, string name) where T : class
    {
        T? lenient;
        try { lenient = element.Deserialize<T>(Lenient); }
        catch (Exception ex) when (ex is JsonException or NotSupportedException or InvalidOperationException or ArgumentException or FormatException)
        { throw Damaged(name); }
        if (lenient is null) throw Damaged(name);
        try { return element.Deserialize<T>(Strict) ?? throw Damaged(name); }
        catch (Exception ex) when (ex is JsonException or NotSupportedException or InvalidOperationException or ArgumentException or FormatException)
        { throw new GraphicsShowPackageException(GraphicsShowFileWords.UnknownSettings); }
    }

    private static bool Unique(IEnumerable<string> ids)
    {
        var set = new HashSet<string>(StringComparer.Ordinal);
        return ids.All(id => id is not null && set.Add(id));
    }

    private static bool IsSha(string value) => value.Length == 64 && value.All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f');

    private static bool IsArchiveFault(Exception ex) =>
        ex is (InvalidDataException or IOException or NotSupportedException or ArgumentException) and not GraphicsShowPackageException;

    private static GraphicsShowPackageException Damaged(string entry) => new(GraphicsShowFileWords.Damaged(Clean(entry)));

    /// <summary>An archive name goes into an operator sentence: no control characters, bounded length.</summary>
    private static string Clean(string? text)
    {
        if (string.IsNullOrEmpty(text)) return "";
        var builder = new StringBuilder(Math.Min(text.Length, 120));
        foreach (var c in text.Length > 120 ? text[..120] : text) builder.Append(char.IsControl(c) || char.IsSurrogate(c) ? '?' : c);
        if (text.Length > 120) builder.Append('…');
        return builder.ToString();
    }
}
