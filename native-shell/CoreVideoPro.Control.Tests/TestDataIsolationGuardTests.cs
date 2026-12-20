using Xunit;

namespace CoreVideoPro.Control.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Fails if the app folder override is missing or points into the owner's
/// %LOCALAPPDATA%\CoreVideoPro.</summary>
public sealed class TestDataIsolationGuardTests
{
    [Fact]
    public void TheAppFolderIsAPerRunTempFolder()
    {
        var root = Environment.GetEnvironmentVariable(TestDataIsolation.AppDataVariable);
        Assert.False(string.IsNullOrEmpty(root), $"{TestDataIsolation.AppDataVariable} is not set: the module initializer did not isolate this run.");
        Assert.StartsWith(Path.GetFullPath(Path.GetTempPath()), Path.GetFullPath(root!), StringComparison.OrdinalIgnoreCase);
        var owner = Path.GetFullPath(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CoreVideoPro"));
        Assert.False(Path.GetFullPath(root!).StartsWith(owner, StringComparison.OrdinalIgnoreCase), root);
    }
}
