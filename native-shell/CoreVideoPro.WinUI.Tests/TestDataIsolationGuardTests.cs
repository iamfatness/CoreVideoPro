using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Owner rule: tests never touch real CoreVideoPro data. Fails if a shell store default resolves under the owner's
/// %LOCALAPPDATA%\CoreVideoPro during a test run (the module initializer applies <see cref="VerificationIsolation"/>).</summary>
public sealed class TestDataIsolationGuardTests
{
    [Fact]
    public void NoShellStoreDefaultResolvesUnderTheOwnersFolder()
    {
        var root = Environment.GetEnvironmentVariable(CoreVideoAppData.RootVariable);
        Assert.False(string.IsNullOrEmpty(root), $"{CoreVideoAppData.RootVariable} is not set: the module initializer did not isolate this run.");
        var paths = new Dictionary<string, string>
        {
            ["app folder"] = CoreVideoAppData.Root,
            ["launch.log"] = DiagnosticLog.ResolveLogPath("launch.log"),
            ["sources workspace"] = SourcesWorkspacePreferenceStore.DefaultPath(),
            ["studio layout"] = StudioLayoutPreferenceService.DefaultPath(),
            ["media bin"] = MediaBinClassifier.DefaultMediaRoot,
            ["gateway secrets"] = CoreVideoAppData.PathOf("remote"),
        };
        foreach (var variable in new[] { VerificationIsolation.GraphicsDocumentVariable, VerificationIsolation.GraphicsAssetRootVariable,
                     VerificationIsolation.OutputPreferencesFolderVariable, VerificationIsolation.ShowInputRosterFolderVariable })
            paths[variable] = VerificationIsolation.IsolatedFolder(variable) ?? throw new Xunit.Sdk.XunitException($"{variable} is not set");
        Assert.All(paths, pair => Assert.False(CoreVideoAppData.IsUnderOwnerRoot(pair.Value), $"{pair.Key} resolves to the owner's folder: {pair.Value}"));
    }
}
