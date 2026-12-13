using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1424 Task 4: the OHG show engine is disconnected from the app. Source-text checks, because MainWindow and the
/// control surface need a XAML runtime to construct.</summary>
public sealed class OhgDisconnectedSourceTests
{
    [Fact]
    public void MainWindow_RetiresOhgFilesBeforeTheControlSurface()
    {
        var code = Read("MainWindow.xaml.cs");
        var retire = code.IndexOf("OhgFileRetirement.Run(CoreVideoAppData.Root", StringComparison.Ordinal);
        if (retire < 0) retire = code.IndexOf("OhgFileRetirement.Run(CoreVideoPro.MediaCore.Services.CoreVideoAppData.Root", StringComparison.Ordinal);
        var surface = code.IndexOf("new StudioControlSurface(", StringComparison.Ordinal);

        Assert.True(retire >= 0, "MainWindow must run OhgFileRetirement.Run(CoreVideoAppData.Root, ...) at startup.");
        Assert.True(surface >= 0, "MainWindow must build the control surface.");
        Assert.True(retire < surface, "The OHG files are retired before the control surface is built.");
        foreach (var gone in new[] { "ShowEngine", "StartShowEngine", "ApplyStandaloneQuestionConfig", "node.exe" })
        {
            Assert.DoesNotContain(gone, code, StringComparison.Ordinal);
        }
    }

    [Fact]
    public void ControlSurface_KeepsFeedActionsAndHasNoBridge()
    {
        var code = Read("Services", "StudioControlSurface.cs");
        Assert.Contains("GraphicsPlayoutService.FeedAction(actionId)", code, StringComparison.Ordinal);
        Assert.Contains("RunFeedActionAsync", code, StringComparison.Ordinal);
        foreach (var gone in new[] { "ShowEngineBridge", "IsBridgeAction", "showEngine.restart", "SequentialAsyncQueue" })
        {
            Assert.DoesNotContain(gone, code, StringComparison.Ordinal);
        }
    }

    [Fact]
    public void UsesQuestionFeed_IsMukanaOnly()
    {
        var code = Read("ViewModels", "StudioViewModel.GraphicsPlayout.cs");
        Assert.Contains("ProbeUsesQuestionFeed ?? _mukanaQuestions?.Endpoint is not null", code, StringComparison.Ordinal);
        Assert.DoesNotContain("OhgShow", code, StringComparison.Ordinal);
    }

    private static string Read(params string[] parts)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(new[] { directory.FullName, "native-shell", "CoreVideoPro.WinUI" }.Concat(parts).ToArray());
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }

        throw new FileNotFoundException($"Could not locate {string.Join("/", parts)} from the test output directory.");
    }
}
