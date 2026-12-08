using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Programme final review I2: the first launch of 1.3.0 copies the graphics document and the preference files the 1.3 migrations
/// touch, once, before any migration or 1.3-only write, so rolling back to v1.2.0 is "restore the pre-1.3.0 copies".</summary>
public sealed class PreUpgradeBackupTests : IDisposable
{
    private readonly string _root = Path.Combine(Path.GetTempPath(), "cvp-pre-upgrade-" + Guid.NewGuid().ToString("N"));
    private string Graphics => Path.Combine(_root, "graphics", "default.json");
    private string Preferences => Path.Combine(_root, "LocalState", "production-output-preferences.json");
    private string Flag => Path.Combine(_root, "graphics", PreUpgradeBackup.FlagFileName);
    private static readonly DateTime Now = new(2026, 11, 30, 9, 15, 2);

    public PreUpgradeBackupTests()
    {
        Directory.CreateDirectory(Path.GetDirectoryName(Graphics)!); Directory.CreateDirectory(Path.GetDirectoryName(Preferences)!);
        File.WriteAllBytes(Graphics, [0xEF, 0xBB, 0xBF, .. "{\"schemaVersion\":3,\"playlist\":[]}\r\n"u8.ToArray()]);
        File.WriteAllBytes(Preferences, "{\"graphics\":[{\"id\":\"lt\"}],\"scenes\":[{\"nameEachTile\":true}]}"u8.ToArray());
    }
    public void Dispose() { try { Directory.Delete(_root, true); } catch (DirectoryNotFoundException) { } }

    [Fact] public void TheFirstRunCopiesEveryFileByteForByteBesideItsOriginalAndSetsTheFlag()
    {
        var result = PreUpgradeBackup.Run(Flag, [Graphics, Preferences], Now);
        Assert.True(result.Ready);
        Assert.Null(result.Failure);
        Assert.Equal([Graphics + ".pre-1.3.0-20261130091502.bak", Preferences + ".pre-1.3.0-20261130091502.bak"], result.Written);
        Assert.Equal(File.ReadAllBytes(Graphics), File.ReadAllBytes(result.Written[0]));
        Assert.Equal(File.ReadAllBytes(Preferences), File.ReadAllBytes(result.Written[1]));
        Assert.True(File.Exists(Flag));
    }

    [Fact] public void ALaterRunWritesNothingEvenAfterTheOriginalsChanged()
    {
        var first = PreUpgradeBackup.Run(Flag, [Graphics, Preferences], Now);
        var original = File.ReadAllBytes(first.Written[0]);
        File.WriteAllText(Graphics, "{\"schemaVersion\":3,\"playlist\":[{\"kind\":\"caption\"}]}");
        var again = PreUpgradeBackup.Run(Flag, [Graphics, Preferences], Now.AddMinutes(5));
        Assert.True(again.Ready);
        Assert.Empty(again.Written);
        Assert.Equal(original, File.ReadAllBytes(first.Written[0]));
        Assert.Equal(2, Directory.EnumerateFiles(_root, "*.pre-1.3.0-*.bak", SearchOption.AllDirectories).Count());
    }

    [Fact] public void AMissingFileIsSkippedAndAnEarlierCopyIsNeverReplaced()
    {
        File.Delete(Preferences);
        var kept = Graphics + ".pre-1.3.0-20200101000000.bak"; File.WriteAllText(kept, "older");
        var result = PreUpgradeBackup.Run(Flag, [Graphics, Preferences], Now);
        Assert.True(result.Ready);
        Assert.Equal([kept], result.Written);
        Assert.Equal("older", File.ReadAllText(kept));
    }

    [Fact] public void AFailedCopyIsNotReadyAndSetsNoFlagSoTheNextLaunchTriesAgain()
    {
        var blocker = Graphics + ".pre-1.3.0-20261130091502.bak";
        Directory.CreateDirectory(blocker); // a directory where the copy must go: the copy fails
        var result = PreUpgradeBackup.Run(Flag, [Graphics, Preferences], Now);
        Assert.False(result.Ready);
        Assert.NotNull(result.Failure);
        Assert.False(File.Exists(Flag));
    }

    [Fact] public void TheNoticeNamesEveryCopyByFileName()
    {
        var result = PreUpgradeBackup.Run(Flag, [Graphics, Preferences], Now);
        var note = PreUpgradeBackup.Note(result.Written);
        Assert.Contains("default.json.pre-1.3.0-20261130091502.bak", note);
        Assert.Contains("production-output-preferences.json.pre-1.3.0-20261130091502.bak", note);
        Assert.Equal("", PreUpgradeBackup.Note([]));
    }
}
