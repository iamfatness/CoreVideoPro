using System.Globalization;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Result of <see cref="OhgFileRetirement.Run"/>: the backup folder (null when nothing was present), the files moved, and the
/// files left in place with the reason.</summary>
public sealed record OhgRetirementResult(string? BackupFolder, IReadOnlyList<string> Moved, IReadOnlyList<(string File, string Reason)> Failed)
{
    public bool NothingToDo => BackupFolder is null && Failed.Count == 0;

    /// <summary>launch.log lines: empty when there was nothing to do.</summary>
    public IEnumerable<string> LogLines()
    {
        if (NothingToDo) yield break;
        if (BackupFolder is not null && Moved.Count > 0)
            yield return $"ohg: retired {Moved.Count} old OHG files to {BackupFolder}";
        foreach (var (file, reason) in Failed)
            yield return $"ohg: could not retire {file} ({reason}); left in place and ignored";
    }
}

/// <summary>One-time retirement of the old OHG show-engine files (#1424). Moves them, never deletes or overwrites, into
/// <c>&lt;appFolder&gt;\retired-ohg\yyyy-MM-dd-HHmmss</c> (suffix -2, -3 when taken). Never throws.</summary>
public static class OhgFileRetirement
{
    public static readonly IReadOnlyList<string> FileNames =
    [
        "ohg-show-config.json",
        "ohg-show-config.json.tmp",
        "ohg-show-config.effective.json",
        "ohg-show-state.json",
        "show-engine.log"
    ];

    public static OhgRetirementResult Run(string appFolder, DateTimeOffset now)
    {
        var moved = new List<string>();
        var failed = new List<(string File, string Reason)>();
        try
        {
            var present = new List<string>();
            foreach (var name in FileNames)
            {
                try { if (File.Exists(Path.Combine(appFolder, name))) present.Add(name); }
                catch (Exception ex) { failed.Add((name, ex.Message)); }
            }
            if (present.Count == 0) return new OhgRetirementResult(null, moved, failed);

            var parentExisted = Directory.Exists(Path.Combine(appFolder, "retired-ohg"));
            string backup;
            try { backup = CreateBackupFolder(Path.Combine(appFolder, "retired-ohg"), now); }
            catch (Exception ex)
            {
                foreach (var name in present) failed.Add((name, "could not create backup folder: " + ex.Message));
                return new OhgRetirementResult(null, moved, failed);
            }

            foreach (var name in present)
            {
                try
                {
                    File.Move(Path.Combine(appFolder, name), Path.Combine(backup, name), overwrite: false);
                    moved.Add(name);
                }
                catch (Exception ex)
                {
                    failed.Add((name, ex.Message));
                }
            }
            if (moved.Count == 0)
            {
                // Nothing moved: do not leave an empty dated folder (or an empty retired-ohg we created) behind.
                try { Directory.Delete(backup); } catch { /* ignore */ }
                if (!parentExisted)
                {
                    try { Directory.Delete(Path.GetDirectoryName(backup)!); } catch { /* ignore */ }
                }
                return new OhgRetirementResult(null, moved, failed);
            }
            return new OhgRetirementResult(backup, moved, failed);
        }
        catch (Exception ex)
        {
            failed.Add(("(retirement)", ex.Message));
            return new OhgRetirementResult(null, moved, failed);
        }
    }

    private static string CreateBackupFolder(string parent, DateTimeOffset now)
    {
        var stem = Path.Combine(parent, now.ToString("yyyy-MM-dd-HHmmss", CultureInfo.InvariantCulture));
        for (var n = 1; n < 1000; n++)
        {
            var candidate = n == 1 ? stem : $"{stem}-{n}";
            if (Directory.Exists(candidate) || File.Exists(candidate)) continue;
            Directory.CreateDirectory(candidate);
            return candidate;
        }
        throw new IOException("no free backup folder name");
    }
}
