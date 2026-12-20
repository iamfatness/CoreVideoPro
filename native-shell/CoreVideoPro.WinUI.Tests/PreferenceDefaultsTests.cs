using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

[CollectionDefinition("AppDataEnvironment", DisableParallelization = true)]
public sealed class AppDataEnvironmentCollection;

/// <summary>The production defaults, with this run's isolation cleared: in the non-parallel AppDataEnvironment collection (xunit runs it
/// alone, after the parallel ones), and only resolving paths, never writing them.</summary>
[Collection("AppDataEnvironment")]
public sealed class PreferenceDefaultsTests
{
    [Fact]
    public void WithoutAnyOverrideTheDefaultsStayUnderLocalAppData()
    {
        using var restore = EnvironmentScope.Capture(VerificationIsolation.Variables);
        foreach (var name in VerificationIsolation.Variables) Environment.SetEnvironmentVariable(name, null);
        var root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CoreVideoPro");
        Assert.Equal(Path.Combine(root, "sources-workspace.json"), SourcesWorkspacePreferenceStore.DefaultPath());
        Assert.Equal(Path.Combine(root, "studio-layout.json"), StudioLayoutPreferenceService.DefaultPath());
        Assert.Equal(root, CoreVideoAppData.Root);
    }
}
