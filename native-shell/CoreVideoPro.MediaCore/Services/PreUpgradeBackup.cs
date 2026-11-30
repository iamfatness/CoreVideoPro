using System.Text.Json;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Programme final review I2: the 1.3.0 upgrade can leave files v1.2.0 cannot use. The graphics document gains rows v1.2.0
/// cannot read (Web page, Caption, Tile names: created by hand, by <c>graphics.caption.set</c>, by a browser overlay or by the P2/P4
/// migrations), and the production preferences lose the converted legacy overlays and the per-scene "Name each tile" option. So the
/// FIRST launch of 1.3.0, before any migration or any write of a 1.3-only row, copies each of those files once to
/// <c>&lt;name&gt;.pre-1.3.0-&lt;yyyyMMddHHmmss&gt;.bak</c> beside it (byte for byte, never replacing an earlier copy), then writes a
/// one-time flag. Rolling back to v1.2.0 is "restore the pre-1.3.0 copies" (CHANGELOG 1.3.0, Upgrade notes).</summary>
public static class PreUpgradeBackup
{
    public const string Tag = "pre-1.3.0";
    /// <summary>The one-time flag, kept beside the graphics document: present = this profile's pre-1.3.0 copies exist (or there was nothing to copy).</summary>
    public const string FlagFileName = "pre-1.3.0-backup.json";

    /// <summary><see cref="Ready"/>: the copies exist (now or from an earlier launch), so migrations may run. <see cref="Written"/>: the
    /// copies this run made or kept, empty when the flag was already set. <see cref="Failure"/>: why a copy could not be made (no flag is
    /// written, migrations wait, and the next launch tries again).</summary>
    public sealed record Result(bool Ready, IReadOnlyList<string> Written, string? Failure);

    public static Result Run(string flagPath, IReadOnlyList<string> files, DateTime localNow)
    {
        if (File.Exists(flagPath)) return new(true, [], null);
        var written = new List<string>();
        try
        {
            foreach (var file in files.Distinct(StringComparer.OrdinalIgnoreCase))
            {
                if (!File.Exists(file)) continue;   // a clean profile: nothing to roll back to
                var directory = Path.GetDirectoryName(Path.GetFullPath(file))!; var name = Path.GetFileName(file);
                var existing = Directory.EnumerateFiles(directory, name + "." + Tag + "-*.bak").Order(StringComparer.Ordinal).FirstOrDefault();
                if (existing is not null) { written.Add(existing); continue; }   // an earlier copy is kept, never replaced
                var backup = Path.Combine(directory, $"{name}.{Tag}-{localNow:yyyyMMddHHmmss}.bak");
                File.Copy(file, backup, false);   // byte for byte; never overwrites
                written.Add(backup);
            }
            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(flagPath))!);
            File.WriteAllText(flagPath, JsonSerializer.Serialize(new { version = "1.3.0", at = localNow.ToString("O"), backups = written }));
            return new(true, written, null);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException or ArgumentException)
        {
            return new(false, written, ex.Message);
        }
    }

    /// <summary>The sentence a migration notice carries naming the copies (by file name; the paths are in launch.log). "" when none.</summary>
    public static string Note(IReadOnlyList<string> written) => written.Count == 0 ? ""
        : "Your 1.2 graphics and settings were copied first, for a rollback: " + string.Join(", ", written.Select(Path.GetFileName)) + ".";
}
