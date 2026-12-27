using System.Text.Json;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1670: where a clip's GPU copy lives and whether it is still the copy of that file. Copies sit in the media library's
/// <c>.gpu</c> folder (a dot-folder, so the bin never lists them as assets), mirroring the original's relative path:
/// <c>clip\earth.mov</c> → <c>.gpu\clip\earth.gpu.mp4</c>. Beside each copy a manifest (<c>.gpu.mp4.json</c>) records the
/// original's size and last-write time and the encoder; a copy whose original has changed is not used. The original is never
/// written.
/// </summary>
public sealed class MediaGpuCopyStore
{
    public const string FolderName = ".gpu";
    private const string CopySuffix = ".gpu.mp4";
    private const string ManifestSuffix = ".json";

    private readonly string _mediaRoot;

    public MediaGpuCopyStore(string mediaRoot)
    {
        _mediaRoot = Path.GetFullPath(mediaRoot);
    }

    public string Folder => Path.Combine(_mediaRoot, FolderName);

    /// <summary>The copy's path for an original at <paramref name="relativePath"/> (relative to its media root).</summary>
    public string CopyPathFor(string relativePath)
    {
        var relative = relativePath.TrimStart('\\', '/');
        var directory = Path.GetDirectoryName(relative) ?? string.Empty;
        return Path.Combine(Folder, directory, Path.GetFileNameWithoutExtension(relative) + CopySuffix);
    }

    /// <summary>The copy to play for this original, or null: no copy, no manifest, or the original changed since it was made.</summary>
    public string? TryResolve(string sourcePath, string relativePath)
    {
        var copy = CopyPathFor(relativePath);
        try
        {
            if (!File.Exists(copy) || !File.Exists(copy + ManifestSuffix) || !File.Exists(sourcePath)) return null;
            var manifest = JsonSerializer.Deserialize<MediaGpuCopyManifest>(File.ReadAllText(copy + ManifestSuffix));
            var source = new FileInfo(sourcePath);
            return manifest is not null && manifest.SourceLength == source.Length &&
                   manifest.SourceWriteUtcTicks == source.LastWriteTimeUtc.Ticks
                ? copy
                : null;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or NotSupportedException)
        {
            return null;
        }
    }

    /// <summary>Records <paramref name="copyPath"/> as the finished copy of <paramref name="sourcePath"/>.</summary>
    public void Commit(string sourcePath, string copyPath, string encoder)
    {
        var source = new FileInfo(sourcePath);
        var manifest = new MediaGpuCopyManifest(sourcePath, source.Length, source.LastWriteTimeUtc.Ticks, encoder, DateTime.UtcNow);
        var temporary = copyPath + ManifestSuffix + ".tmp";
        File.WriteAllText(temporary, JsonSerializer.Serialize(manifest));
        File.Move(temporary, copyPath + ManifestSuffix, overwrite: true);
    }

    /// <summary>The copy and manifest of an original at <paramref name="relativePath"/> that exist on disk (for a remove).</summary>
    public IReadOnlyList<string> FilesFor(string relativePath)
    {
        var copy = CopyPathFor(relativePath);
        return new[] { copy, copy + ManifestSuffix }.Where(File.Exists).ToList();
    }
}

/// <summary>The manifest beside a GPU copy (<see cref="MediaGpuCopyStore"/>).</summary>
internal sealed record MediaGpuCopyManifest(string Source, long SourceLength, long SourceWriteUtcTicks, string Encoder, DateTime CreatedUtc);
