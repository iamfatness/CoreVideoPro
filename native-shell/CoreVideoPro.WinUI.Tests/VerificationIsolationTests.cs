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
        VerificationIsolation.ShowInputRosterFolderVariable, CoreVideoPro.MediaCore.Services.MediaBinClassifier.MediaRootVariable,
        CoreVideoPro.MediaCore.Services.CoreVideoAppData.RootVariable,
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

    // Final review I6: the outputs drill launches the installed app with these variables; the roster honours its override.
    [Fact]
    public void TheShowInputRosterFolderComesFromItsOverride()
    {
        var previous = Environment.GetEnvironmentVariable(VerificationIsolation.ShowInputRosterFolderVariable);
        var folder = Path.Combine(Path.GetTempPath(), $"corevideo-roster-{Guid.NewGuid():N}");
        try
        {
            Environment.SetEnvironmentVariable(VerificationIsolation.ShowInputRosterFolderVariable, folder);
            Assert.Equal(folder, VerificationIsolation.IsolatedFolder(VerificationIsolation.ShowInputRosterFolderVariable));
            Environment.SetEnvironmentVariable(VerificationIsolation.ShowInputRosterFolderVariable, "");
            Assert.Null(VerificationIsolation.IsolatedFolder(VerificationIsolation.ShowInputRosterFolderVariable));
        }
        finally { Environment.SetEnvironmentVariable(VerificationIsolation.ShowInputRosterFolderVariable, previous); }
    }

    [Fact]
    public void ARunWithoutArgumentsIsNotAVerificationRun() => Assert.False(VerificationIsolation.IsVerificationRun([]));

    // Fix round 3: the browser-launched secondary never persists an OAuth callback file when an isolated primary (the drill's sign-in
    // run) is up; it cannot see that primary's folder, so it would write into the owner's. The redirected activation carries the callback.
    [Theory]
    [InlineData(true, false, true)]
    [InlineData(true, true, false)]
    [InlineData(false, false, false)]
    public void TheSecondaryPersistsTheCallbackOnlyForANonIsolatedPrimary(bool hasCallback, bool isolatedPrimary, bool persists) =>
        Assert.Equal(persists, AppActivationCoordinator.ShouldPersistCallback(hasCallback, isolatedPrimary));
}
