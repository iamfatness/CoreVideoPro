using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.MediaCore.Tests;

public sealed class OhgFileRetirementTests : IDisposable
{
    private readonly string _dir = Path.Combine(Path.GetTempPath(), "cvp-ohg-retire-" + Guid.NewGuid().ToString("N"));
    private static readonly DateTimeOffset Now = new(2026, 12, 14, 9, 15, 2, TimeSpan.Zero);

    public OhgFileRetirementTests() => Directory.CreateDirectory(_dir);

    public void Dispose()
    {
        try { Directory.Delete(_dir, true); } catch { /* best effort */ }
    }

    private string P(string name) => Path.Combine(_dir, name);

    private void CreateAll()
    {
        foreach (var n in OhgFileRetirement.FileNames) File.WriteAllText(P(n), "content of " + n);
    }

    [Fact]
    public void Run_NoFiles_CreatesNothing()
    {
        var r = OhgFileRetirement.Run(_dir, Now);
        Assert.True(r.NothingToDo);
        Assert.False(Directory.Exists(P("retired-ohg")));
        Assert.Empty(r.LogLines());
    }

    [Fact]
    public void Run_MovesEveryKnownFile_IntoDatedFolder()
    {
        CreateAll();
        var r = OhgFileRetirement.Run(_dir, Now);
        var expected = Path.Combine(_dir, "retired-ohg", "2026-12-14-091502");
        Assert.Equal(expected, r.BackupFolder);
        foreach (var n in OhgFileRetirement.FileNames)
        {
            Assert.False(File.Exists(P(n)));
            Assert.Equal("content of " + n, File.ReadAllText(Path.Combine(expected, n)));
        }
        Assert.Equal(5, r.Moved.Count);
        Assert.Empty(r.Failed);
        Assert.Single(r.LogLines());
    }

    [Fact]
    public void Run_LeavesUnrelatedFiles()
    {
        CreateAll();
        foreach (var n in new[] { "mukana-question-source.json", "production-output-preferences.json", "launch.log" })
            File.WriteAllText(P(n), "keep " + n);
        OhgFileRetirement.Run(_dir, Now);
        foreach (var n in new[] { "mukana-question-source.json", "production-output-preferences.json", "launch.log" })
            Assert.Equal("keep " + n, File.ReadAllText(P(n)));
    }

    [Fact]
    public void Run_ExistingBackupName_GetsSuffix()
    {
        var existing = Path.Combine(_dir, "retired-ohg", "2026-12-14-091502");
        Directory.CreateDirectory(existing);
        File.WriteAllText(Path.Combine(existing, "old.txt"), "old");
        CreateAll();
        var r = OhgFileRetirement.Run(_dir, Now);
        Assert.EndsWith("-2", r.BackupFolder);
        Assert.Equal("old", File.ReadAllText(Path.Combine(existing, "old.txt")));
        Assert.Equal(5, r.Moved.Count);
    }

    [Fact]
    public void Run_LockedFileIsLeftAndNamed_OthersMove()
    {
        CreateAll();
        OhgRetirementResult first;
        using (new FileStream(P("show-engine.log"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            var r = OhgFileRetirement.Run(_dir, Now);
            first = r;
            var f = Assert.Single(r.Failed);
            Assert.Equal("show-engine.log", f.File);
            Assert.False(string.IsNullOrWhiteSpace(f.Reason));
            Assert.Equal(4, r.Moved.Count);
            Assert.True(File.Exists(P("show-engine.log")));
            Assert.Equal(2, r.LogLines().Count());
        }
        var second = OhgFileRetirement.Run(_dir, Now);
        Assert.Equal(1, second.Moved.Count);
        Assert.NotEqual(first.BackupFolder, second.BackupFolder);
        Assert.False(File.Exists(P("show-engine.log")));
    }

    [Fact]
    public void Run_AllMovesFail_LeavesNoEmptyBackupFolder()
    {
        CreateAll();
        var locks = OhgFileRetirement.FileNames
            .Select(n => new FileStream(P(n), FileMode.Open, FileAccess.ReadWrite, FileShare.None)).ToList();
        try
        {
            var r = OhgFileRetirement.Run(_dir, Now);
            Assert.Null(r.BackupFolder);
            Assert.False(r.NothingToDo);
            Assert.Empty(r.Moved);
            Assert.Equal(5, r.Failed.Count);
            Assert.False(Directory.Exists(P("retired-ohg")));
            Assert.All(r.LogLines(), l => Assert.Contains("could not retire", l));
            Assert.Equal(5, r.LogLines().Count());
        }
        finally { foreach (var l in locks) l.Dispose(); }
    }

    [Fact]
    public void Run_UncreatableBackupFolder_MovesNothingAndDoesNotThrow()
    {
        CreateAll();
        File.WriteAllText(P("retired-ohg"), "a file, not a folder");
        var r = OhgFileRetirement.Run(_dir, Now);
        Assert.Empty(r.Moved);
        Assert.Equal(5, r.Failed.Count);
        foreach (var n in OhgFileRetirement.FileNames) Assert.True(File.Exists(P(n)));
    }

    [Fact]
    public void Run_IsIdempotent()
    {
        CreateAll();
        OhgFileRetirement.Run(_dir, Now);
        Assert.True(OhgFileRetirement.Run(_dir, Now).NothingToDo);
    }

}
