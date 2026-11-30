using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Writes a <c>.cvpgraphics</c> zip: show.json, definitions, assets, then manifest.json last. Atomic replace.</summary>
public static partial class GraphicsShowPackageWriter
{
    private static readonly DateTimeOffset EntryTime = new(2000, 1, 1, 0, 0, 0, TimeSpan.Zero);

    [GeneratedRegex("^assets/[0-9a-f]{64}\\.(png|jpg|jpeg)$")] private static partial Regex AssetPathPattern();
    [GeneratedRegex("^templates/[A-Za-z0-9._-]+-v[0-9]+\\.json$")] private static partial Regex TemplatePathPattern();

    public static Task<GraphicsShowManifest> WriteAsync(GraphicsShowExportPlan plan, string destination, bool overwrite, CancellationToken ct = default) =>
        Task.Run(() => Write(plan, destination, overwrite, ct), ct);

    private static GraphicsShowManifest Write(GraphicsShowExportPlan plan, string destination, bool overwrite, CancellationToken ct)
    {
        if (plan.Refusal is { } refusal) throw new InvalidDataException(refusal);
        if (string.IsNullOrWhiteSpace(destination) || !Path.IsPathFullyQualified(destination)
            || !destination.EndsWith(GraphicsShowPackageFormat.Extension, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Choose a full path ending in .cvpgraphics.");
        destination = Path.GetFullPath(destination);
        GraphicsPackageReader.NoReparse(destination);
        var parent = Path.GetDirectoryName(destination)!;
        if (!Directory.Exists(parent)) throw new DirectoryNotFoundException("Choose an existing destination folder.");
        GraphicsPackageReader.NoReparse(parent);
        if (!overwrite && File.Exists(destination)) throw new InvalidDataException("A file already exists there; choose another name.");
        if (plan.Assets.Count > GraphicsShowPackageFormat.MaxAssets) throw new InvalidDataException("The show has too many images to export.");
        if (plan.Definitions.Count + plan.Assets.Count + 2 > GraphicsShowPackageFormat.MaxEntries) throw new InvalidDataException("The show has too many items to export.");

        var showBytes = JsonSerializer.SerializeToUtf8Bytes(plan.Content, GraphicsDocumentStore.JsonOptions);
        if (showBytes.Length > GraphicsShowPackageFormat.MaxShowBytes) throw new InvalidDataException("The show graphics are too large to export (over 2 MiB).");

        var temporary = Path.Combine(parent, ".cvpgraphics-" + Guid.NewGuid().ToString("N") + ".tmp");
        try
        {
            GraphicsShowManifest manifest;
            using (var output = new FileStream(temporary, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None))
            {
                var entries = new List<GraphicsShowManifestEntry>();
                var names = new HashSet<string>(StringComparer.Ordinal) { GraphicsShowPackageFormat.ManifestPath };
                long expanded = 0;
                using (var zip = new ZipArchive(output, ZipArchiveMode.Create, true, Encoding.UTF8))
                {
                    void WriteBytes(string name, byte[] bytes)
                    {
                        if (!names.Add(name)) throw new InvalidDataException($"{name} appears twice in the export.");
                        expanded += bytes.Length;
                        if (expanded > GraphicsShowPackageFormat.MaxExpandedBytes) throw new InvalidDataException("The show is too large to export (over 256 MiB expanded).");
                        var entry = zip.CreateEntry(name, CompressionLevel.Optimal); entry.LastWriteTime = EntryTime;
                        using (var stream = entry.Open()) stream.Write(bytes);
                        entries.Add(new(name, GraphicsShowPackageHash.Sha256Hex(bytes), bytes.Length));
                    }

                    WriteBytes(GraphicsShowPackageFormat.ShowPath, showBytes);
                    foreach (var definition in plan.Definitions)
                    {
                        ct.ThrowIfCancellationRequested();
                        if (!TemplatePathPattern().IsMatch(definition.Path)) throw new InvalidDataException($"{definition.Path} is not a valid template path.");
                        var bytes = Encoding.UTF8.GetBytes(definition.Definition.GetRawText());
                        if (bytes.Length > GraphicsShowPackageFormat.MaxTemplateBytes) throw new InvalidDataException($"The template {definition.Path} is too large to export (over 256 KiB).");
                        WriteBytes(definition.Path, bytes);
                    }
                    foreach (var asset in plan.Assets)
                    {
                        ct.ThrowIfCancellationRequested();
                        if (!AssetPathPattern().IsMatch(asset.Path)) throw new InvalidDataException($"{asset.Path} is not a valid image path.");
                        if (!names.Add(asset.Path)) throw new InvalidDataException($"{asset.Path} appears twice in the export.");
                        using var input = GraphicsPackageWriter.OpenAsset(asset.PackageRoot, asset.SourcePath, asset.Sha256)
                            ?? throw new InvalidDataException($"The image {asset.SourcePath} is missing. Nothing was written.");
                        var entry = zip.CreateEntry(asset.Path, CompressionLevel.Fastest); entry.LastWriteTime = EntryTime;
                        using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
                        long count = 0; var buffer = new byte[65536]; int read;
                        using (var target = entry.Open())
                            while ((read = input.Read(buffer)) > 0)
                            {
                                ct.ThrowIfCancellationRequested();
                                count += read;
                                if (count > GraphicsShowPackageFormat.MaxAssetBytes) throw new InvalidDataException($"The image {asset.SourcePath} is too large to export (over 16 MiB).");
                                hash.AppendData(buffer, 0, read); target.Write(buffer, 0, read);
                            }
                        var actual = Convert.ToHexString(hash.GetHashAndReset()).ToLowerInvariant();
                        if (!actual.Equals(asset.Sha256, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException($"{asset.SourcePath} changed while exporting. Nothing was written.");
                        expanded += count;
                        if (expanded > GraphicsShowPackageFormat.MaxExpandedBytes) throw new InvalidDataException("The show is too large to export (over 256 MiB expanded).");
                        entries.Add(new(asset.Path, actual, count));
                    }

                    manifest = plan.Manifest with { Entries = entries };
                    var manifestBytes = JsonSerializer.SerializeToUtf8Bytes(manifest, GraphicsDocumentStore.JsonOptions);
                    if (manifestBytes.Length > GraphicsShowPackageFormat.MaxManifestBytes) throw new InvalidDataException("The export manifest is too large.");
                    var last = zip.CreateEntry(GraphicsShowPackageFormat.ManifestPath, CompressionLevel.Optimal); last.LastWriteTime = EntryTime;
                    using (var stream = last.Open()) stream.Write(manifestBytes);
                }
                if (output.Length > GraphicsShowPackageFormat.MaxArchiveBytes) throw new InvalidDataException("The export is too large (over 64 MiB compressed).");
                output.Flush(true);
            }
            // Re-open what was written and hold it to the limits the reader will apply, so a file the reader would refuse is never moved into place.
            using (var check = ZipFile.OpenRead(temporary))
            {
                if (check.Entries.Count > GraphicsShowPackageFormat.MaxEntries) throw new InvalidDataException("The export has too many items to import safely. Nothing was written.");
                foreach (var entry in check.Entries)
                    if (GraphicsShowPackageFormat.ExceedsRatio(entry.Length, entry.CompressedLength))
                        throw new InvalidDataException($"{entry.FullName} compresses too far to import safely. Nothing was written.");
            }
            ct.ThrowIfCancellationRequested();
            GraphicsPackageReader.NoReparse(destination);
            if (!overwrite && File.Exists(destination)) throw new InvalidDataException("A file already exists there; choose another name.");
            File.Move(temporary, destination, overwrite);
            return manifest;
        }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }
}
