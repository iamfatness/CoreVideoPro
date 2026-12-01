using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.MediaCore.Models;

/// <summary>The show graphics file format (P5): <c>.cvpgraphics</c>, one zip. Limits and paths are the contract
/// between the writer, the reader and the planner. Hashes detect damage and partial edits; they do not prove authorship.</summary>
public static class GraphicsShowPackageFormat
{
    public const string Extension = ".cvpgraphics", Format = "cvpgraphics";
    /// <summary>The newest format this app writes and reads. 2 (CoreVideo Pro 1.3.0) added design <c>tileName</c> links and the row <c>tileCompact</c> pin. 1.2.0 knows only
    /// format 1: given a 2 it says "made by a newer CoreVideo Pro", never "damaged". A file that uses neither new field is still written as 1, so 1.2.0 reads it.</summary>
    public const int Version = 2;
    /// <summary>The oldest format this app still reads (1.2.0 files).</summary>
    public const int OldestReadable = 1;
    public const long MaxArchiveBytes = 64L << 20, MaxExpandedBytes = 256L << 20;
    public const int MaxEntries = 512, MaxAssets = 256;
    public const int MaxManifestBytes = 1 << 20, MaxShowBytes = GraphicsDocumentStore.ByteLimit, MaxTemplateBytes = 256 * 1024, MaxAssetBytes = 16 << 20;
    public const int MaxRatio = 200, RatioFloorBytes = 64 * 1024, MaxShowNameLength = 80;
    public const string ManifestPath = "manifest.json", ShowPath = "show.json";
    /// <summary>The one ratio rule, shared by the writer (checks its own output) and the reader: over 64 KiB declared and over 200x compressed is refused.</summary>
    public static bool ExceedsRatio(long declaredBytes, long compressedBytes) => declaredBytes > RatioFloorBytes && declaredBytes > MaxRatio * Math.Max(1L, compressedBytes);
    /// <summary>Image extensions an asset entry may have. The real extension is kept (a template installed from an older
    /// .cvgraphics file keeps assets/&lt;sha&gt;.jpeg in its definition), so a definition's text always matches the package path.</summary>
    public static readonly IReadOnlyList<string> AssetExtensions = [".png", ".jpg", ".jpeg"];
    public static string TemplatePath(string id, int version) => $"templates/{id}-v{version}.json";
    /// <summary>The one template entry shape (writer and reader): native template id, version 1..999999. Anchored with \z.</summary>
    public static readonly Regex TemplateEntry = new(@"^templates/[a-z][a-z0-9-]{0,63}-v[1-9][0-9]{0,5}\.json\z", RegexOptions.CultureInvariant | RegexOptions.Compiled);
    /// <summary>The one asset entry shape (writer and reader): assets/&lt;64 lowercase hex&gt; plus one of <see cref="AssetExtensions"/>.</summary>
    public static readonly Regex AssetEntry = new(@"^assets/(?<sha>[0-9a-f]{64})(?<ext>\.(png|jpg|jpeg))\z", RegexOptions.CultureInvariant | RegexOptions.Compiled);
}

public sealed record GraphicsShowManifestEntry(string Path, string Sha256, long Bytes);

/// <summary><see cref="Kind"/> is row, layout, design, template, dataset, feed, sourceColumn, palette or slotSettings.
/// <see cref="Key"/> is "{kind}:{id}"; palette and slotSettings use their own names; a template is "template:{id}@{version}".</summary>
public sealed record GraphicsShowManifestItem(string Key, string Kind, string Name, string ContentHash);

public sealed record GraphicsShowSceneRef(string SceneId, string SceneName);

/// <summary><see cref="PackId"/> null = a curated built-in.</summary>
public sealed record GraphicsShowTemplateRef(string TemplateId, int TemplateVersion, string? PackId, string? PackVersion);

/// <summary><see cref="Source"/> is pack, windows or left-out.</summary>
public sealed record GraphicsShowFontRef(string Family, string Source, string? PackId, string? PackVersion);

public sealed record GraphicsShowManifest
{
    public string Format { get; init; } = GraphicsShowPackageFormat.Format;
    public int FormatVersion { get; init; } = GraphicsShowPackageFormat.Version;
    public string AppVersion { get; init; } = "";
    public string ShowName { get; init; } = "";
    public DateTimeOffset ExportedAt { get; init; }
    public IReadOnlyList<GraphicsShowManifestEntry> Entries { get; init; } = [];
    public IReadOnlyList<GraphicsShowManifestItem> Items { get; init; } = [];
    public IReadOnlyList<GraphicsShowSceneRef> Scenes { get; init; } = [];
    public IReadOnlyList<GraphicsShowTemplateRef> BuiltInTemplates { get; init; } = [];
    public IReadOnlyList<GraphicsShowFontRef> Fonts { get; init; } = [];
}

/// <summary>A feed as it travels. Never carries a credential, and is never enabled. <see cref="HadSignIn"/> only records that the source feed had a stored sign-in (never the sign-in itself), so import can say "Authorize {Feed} on this PC." When <see cref="AddressLeftOut"/> is
/// true the address is not in the package (<see cref="Endpoint"/> is null): the feed arrives disabled with "address needed".</summary>
public sealed record GraphicsShowPackageFeed(string Id, string Name, string Format, string? Endpoint, string KeyColumn, bool AddressLeftOut,
    int PollSeconds = 15, bool HadSignIn = false)
{
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsFeedMapping? Mapping { get; init; }

    /// <summary>The definition this feed becomes on import, one the document store accepts: disabled, no credential, and
    /// <paramref name="generation"/> at least 1. A left-out address becomes an empty endpoint flagged
    /// <see cref="GraphicsFeedDefinition.AddressNeeded"/> ("address needed").</summary>
    public GraphicsFeedDefinition ToDefinition(long generation = 1) =>
        new(Id, Name, Format, Endpoint ?? "", KeyColumn, false, PollSeconds, generation < 1 ? 1 : generation) { Mapping = Mapping, AddressNeeded = AddressLeftOut || Endpoint is null };
}

public sealed record GraphicsShowPackageDesign(string DesignId, string Name, string Family, string TemplateId, int TemplateVersion,
    string DefinitionPath, IReadOnlyList<GraphicsDesignAsset> Assets, DateTimeOffset UpdatedAt)
{
    /// <summary>W3: the design's Tile names link (full or compact, and its partner's design id in this file). Omitted when null.</summary>
    [System.Text.Json.Serialization.JsonIgnore(Condition = System.Text.Json.Serialization.JsonIgnoreCondition.WhenWritingNull)]
    public GraphicsDesignTileName? TileName { get; init; }
}

public sealed record GraphicsShowPackageTemplate(string TemplateId, int TemplateVersion, string ManifestHash, string DefinitionPath);

public sealed record GraphicsShowPackageContent
{
    public IReadOnlyList<GraphicsPlaylistRow> Rows { get; init; } = [];
    public IReadOnlyList<ShotLayout> ShotLayouts { get; init; } = [];
    public GraphicsPalette? Palette { get; init; }
    public GraphicsSlotSettings? SlotSettings { get; init; }
    public IReadOnlyList<GraphicsShowPackageDesign> Designs { get; init; } = [];
    public IReadOnlyList<GraphicsShowPackageTemplate> Templates { get; init; } = [];
    public IReadOnlyList<GraphicsDataSource> DataSources { get; init; } = [];
    public IReadOnlyList<GraphicsShowPackageFeed> Feeds { get; init; } = [];
    public IReadOnlyList<GraphicsSourceColumn> SourceColumns { get; init; } = [];
}
