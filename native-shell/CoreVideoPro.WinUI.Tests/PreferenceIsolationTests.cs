using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>A probe never modifies the owner's real settings (P6 Task 15 fix round 1): the two preference stores that default into
/// %LOCALAPPDATA%\CoreVideoPro honour an environment override, which Program.cs sets for every <c>--verify-*</c> probe run.</summary>
[Collection("PreferenceEnvironment")]
public sealed class PreferenceIsolationTests
{
    [Fact]
    public void SourcesWorkspaceStoreHonoursThePathOverride()
    {
        var path = Path.Combine(Path.GetTempPath(), $"corevideo-sources-{Guid.NewGuid():N}.json");
        var previous = Environment.GetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable);
        try
        {
            Environment.SetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable, path);
            var value = new SourcesWorkspacePreferences { ShowType = false, ShowSignal = true, ShowAudio = false };
            new SourcesWorkspacePreferenceStore().Save(value);
            Assert.True(File.Exists(path), "the default store ignored the override");
            Assert.Equal(value, new SourcesWorkspacePreferenceStore().Load());
        }
        finally { Environment.SetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable, previous); File.Delete(path); }
    }

    [Fact]
    public void StudioLayoutServiceHonoursThePathOverride()
    {
        var path = Path.Combine(Path.GetTempPath(), $"corevideo-layout-{Guid.NewGuid():N}.json");
        var previous = Environment.GetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable);
        try
        {
            Environment.SetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable, path);
            new StudioLayoutPreferenceService().Save(new StudioLayoutPreferences { PreviewProgramSplitRatio = 0.6, ProgramPreviewHeightRatio = 0.7 });
            Assert.True(File.Exists(path), "the default service ignored the override");
            Assert.Equal(0.6, new StudioLayoutPreferenceService().Load().PreviewProgramSplitRatio);
        }
        finally { Environment.SetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable, previous); File.Delete(path); }
    }

    [Fact]
    public void WithoutTheOverrideTheDefaultsStayInTheAppFolder()
    {
        var previousSources = Environment.GetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable);
        var previousLayout = Environment.GetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable);
        try
        {
            Environment.SetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable, null);
            Environment.SetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable, null);
            // The app folder: %LOCALAPPDATA%\CoreVideoPro in the app, a per-run temp folder in every test run (TestLogIsolation).
            var root = CoreVideoPro.MediaCore.Services.CoreVideoAppData.Root;
            Assert.False(CoreVideoPro.MediaCore.Services.CoreVideoAppData.IsUnderOwnerRoot(root), root);
            Assert.Equal(Path.Combine(root, "sources-workspace.json"), SourcesWorkspacePreferenceStore.DefaultPath());
            Assert.Equal(Path.Combine(root, "studio-layout.json"), StudioLayoutPreferenceService.DefaultPath());
        }
        finally
        {
            Environment.SetEnvironmentVariable(SourcesWorkspacePreferenceStore.PathEnvironmentVariable, previousSources);
            Environment.SetEnvironmentVariable(StudioLayoutPreferenceService.PathEnvironmentVariable, previousLayout);
        }
    }
}
