using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. The control project never touches app data at all (no app folder, no
/// profile folders), so its tests need no isolation; this fails the day it starts to, so the isolation is added with it.</summary>
public sealed class TestDataIsolationGuardTests
{
    [Fact]
    public void TheControlProjectNeverReachesAProfileFolder()
    {
        var root = Path.Combine(RepoPaths.Root, "native-shell", "CoreVideoPro.Control");
        string[] forbidden = ["SpecialFolder.LocalApplicationData", "SpecialFolder.ApplicationData", "SpecialFolder.CommonApplicationData",
            "\"LOCALAPPDATA\"", "\"APPDATA\"", "CoreVideoAppData", "ApplicationData.Current"];
        var hits = Directory.EnumerateFiles(root, "*.cs", SearchOption.AllDirectories)
            .Where(f => !f.Contains(Path.DirectorySeparatorChar + "obj" + Path.DirectorySeparatorChar, StringComparison.Ordinal) &&
                        !f.Contains(Path.DirectorySeparatorChar + "bin" + Path.DirectorySeparatorChar, StringComparison.Ordinal))
            .SelectMany(f => forbidden.Where(token => File.ReadAllText(f).Contains(token, StringComparison.Ordinal))
                .Select(token => $"{Path.GetRelativePath(root, f)}: {token}"))
            .ToList();
        Assert.True(hits.Count == 0, "CoreVideoPro.Control reaches a profile folder; isolate Control.Tests (CoreVideoAppData.IsolateForTests): " + string.Join("; ", hits));
    }
}
