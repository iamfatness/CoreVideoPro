using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Owner rule: a <c>--verify-*</c> run never touches the owner's real data. <see cref="VerificationIsolation"/> points the graphics
/// document, the graphics asset cache, the production output preferences, the Studio layout and the sources workspace at the probe's folder.</summary>
[Collection("PreferenceEnvironment")]
public sealed class VerificationIsolationTests
{
    private static readonly string[] Variables =
    [
        SourcesWorkspacePreferenceStore.PathEnvironmentVariable, StudioLayoutPreferenceService.PathEnvironmentVariable,
        VerificationIsolation.GraphicsDocumentVariable, VerificationIsolation.GraphicsAssetRootVariable, VerificationIsolation.OutputPreferencesFolderVariable,
    ];

    [Fact]
    public void EveryVerificationRunRedirectsEveryStoreIntoTheProbeFolder()
    {
        var folder = Path.Combine(Path.GetTempPath(), $"corevideo-verify-{Guid.NewGuid():N}");
        var previous = Variables.ToDictionary(name => name, name => Environment.GetEnvironmentVariable(name));
        try
        {
            VerificationIsolation.Apply(folder);
            var real = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CoreVideoPro");
            foreach (var name in Variables)
            {
                var value = Environment.GetEnvironmentVariable(name);
                Assert.False(string.IsNullOrEmpty(value), name);
                Assert.StartsWith(Path.GetFullPath(folder), Path.GetFullPath(value!), StringComparison.OrdinalIgnoreCase);
                Assert.DoesNotContain(real, Path.GetFullPath(value!), StringComparison.OrdinalIgnoreCase);
            }
        }
        finally
        {
            foreach (var (name, value) in previous) Environment.SetEnvironmentVariable(name, value);
            try { Directory.Delete(folder, true); } catch (IOException) { }
        }
    }

    [Theory]
    [InlineData("--verify-studio-layout", "report.json", true)]
    [InlineData("--verify-graphics-workspace", "report.json", true)]
    [InlineData("--verify-source-grade", "report.json", true)]
    [InlineData("--other", "report.json", false)]
    public void OnlyVerifyArgumentsAreVerificationRuns(string first, string second, bool expected) =>
        Assert.Equal(expected, VerificationIsolation.IsVerificationRun([first, second]));

    [Fact]
    public void ARunWithoutArgumentsIsNotAVerificationRun() => Assert.False(VerificationIsolation.IsVerificationRun([]));
}
