using System.Text.Json;

namespace CoreVideoPro.WinUI.Services;

/// <summary>An original's size and last-write time: what a GPU copy was made from (#1670).</summary>
public readonly record struct MediaGpuSourceStamp(long Length, long WriteUtcTicks)
{
    /// <summary>The file's stamp now, or null when it is gone or unreadable.</summary>
    public static MediaGpuSourceStamp? Of(string path)
    {
        try
        {
            var info = new FileInfo(path);
            return info.Exists ? new MediaGpuSourceStamp(info.Length, info.LastWriteTimeUtc.Ticks) : null;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return null;
        }
    }
}

/// <summary>
/// #1670: where a clip's GPU copy lives and whether it is still the copy of that file. Copies sit in the media library's
/// <c>.gpu</c> folder (a dot-folder, so the bin never lists them as assets), mirroring the original's relative path and keeping
/// its whole file name, so <c>earth.mov</c> and <c>earth.mp4</c> never share a copy: <c>clip\earth.mov</c> →
/// <c>.gpu\clip\earth.mov.gpu.mp4</c>. Beside each copy a manifest (<c>.gpu.mp4.json</c>) records the original's size and
/// last-write time AS THEY WERE WHEN THE CONVERSION STARTED, and the encoder; a copy whose original has changed since is not
/// used. The original is never written.
/// </summary>
public sealed class MediaGpuCopyStore
{
    public const string FolderName = ".gpu";
    public const string PartialSuffix = ".partial";
    private const string CopySuffix = ".gpu.mp4";
    private const string ManifestSuffix = ".json";
    private const string TemporarySuffix = ".tmp";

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
        return Path.Combine(Folder, directory, Path.GetFileName(relative) + CopySuffix);
    }

    /// <summary>The copy to play for this original, or null: no copy, no manifest, or the original changed since it was made.</summary>
    public string? TryResolve(string sourcePath, string relativePath)
    {
        var copy = CopyPathFor(relativePath);
        try
        {
            if (!File.Exists(copy) || !File.Exists(copy + ManifestSuffix)) return null;
            var manifest = JsonSerializer.Deserialize<MediaGpuCopyManifest>(File.ReadAllText(copy + ManifestSuffix));
            return manifest is not null && MediaGpuSourceStamp.Of(sourcePath) is { } now &&
                   now == new MediaGpuSourceStamp(manifest.SourceLength, manifest.SourceWriteUtcTicks)
                ? copy
                : null;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or NotSupportedException)
        {
            return null;
        }
    }

    /// <summary>Records <paramref name="copyPath"/> as the copy of <paramref name="sourcePath"/> made from <paramref name="madeFrom"/>
    /// (the original's stamp captured before the conversion started, never re-read after it).</summary>
    public void Commit(string sourcePath, string copyPath, string encoder, MediaGpuSourceStamp madeFrom)
    {
        var manifest = new MediaGpuCopyManifest(sourcePath, madeFrom.Length, madeFrom.WriteUtcTicks, encoder, DateTime.UtcNow);
        var temporary = copyPath + ManifestSuffix + TemporarySuffix;
        File.WriteAllText(temporary, JsonSerializer.Serialize(manifest));
        File.Move(temporary, copyPath + ManifestSuffix, overwrite: true);
    }

    /// <summary>Every file of an original's copy on disk (the copy, its manifest, a partial or temporary file), for a remove.</summary>
    public IReadOnlyList<string> FilesFor(string relativePath)
    {
        var copy = CopyPathFor(relativePath);
        return new[] { copy, copy + ManifestSuffix, copy + PartialSuffix, copy + ManifestSuffix + TemporarySuffix }
            .Where(File.Exists).ToList();
    }

    /// <summary>
    /// Deletes partial copies and temporary manifests a previous session left (an app that closed or crashed mid-conversion).
    /// Called at startup, before any conversion of this session runs. Returns the files deleted.
    /// </summary>
    public IReadOnlyList<string> DeleteStalePartials()
    {
        var deleted = new List<string>();
        try
        {
            if (!Directory.Exists(Folder)) return deleted;
            foreach (var file in Directory.EnumerateFiles(Folder, "*", SearchOption.AllDirectories))
            {
                if (!file.EndsWith(PartialSuffix, StringComparison.OrdinalIgnoreCase) &&
                    !file.EndsWith(ManifestSuffix + TemporarySuffix, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                try
                {
                    File.Delete(file);
                    deleted.Add(file);
                }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                {
                }
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
        }
        return deleted;
    }
}

/// <summary>The manifest beside a GPU copy (<see cref="MediaGpuCopyStore"/>).</summary>
internal sealed record MediaGpuCopyManifest(string Source, long SourceLength, long SourceWriteUtcTicks, string Encoder, DateTime CreatedUtc);
