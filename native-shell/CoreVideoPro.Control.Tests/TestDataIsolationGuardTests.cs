using CoreVideoPro.MediaCore.Services;
using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Fails if the app folder override is missing or points into the owner's
/// %LOCALAPPDATA%\CoreVideoPro.</summary>
public sealed class TestDataIsolationGuardTests
{
    private static string Dir(string path) => Path.GetFullPath(path).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;

    [Fact]
    public void TheAppFolderIsAPerRunTempFolder()
    {
        var root = Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable);
        Assert.False(string.IsNullOrEmpty(root), $"{CoreVideoAppData.RootVariable} is not set: the module initializer did not isolate this run.");
        Assert.StartsWith(Dir(Path.GetTempPath()), Dir(root!), StringComparison.OrdinalIgnoreCase);
        Assert.False(CoreVideoAppData.IsUnderOwnerRoot(root!), root);
        Assert.False(CoreVideoAppData.IsUnderOwnerRoot(CoreVideoAppData.Root), CoreVideoAppData.Root);
    }
}
