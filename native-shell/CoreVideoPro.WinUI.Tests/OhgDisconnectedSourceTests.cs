using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class OhgDisconnectedSourceTests
{
    [Fact]
    public void MainWindow_RetiresOhgFilesBeforeTheControlSurface()
    {
        var code = Read("MainWindow.xaml.cs");

        var retire = code.IndexOf("OhgFileRetirement.Run(CoreVideoAppData.Root", StringComparison.Ordinal);
        var surface = code.IndexOf("new StudioControlSurface(", StringComparison.Ordinal);
        var method = code.IndexOf("private void StartControlServer(", StringComparison.Ordinal);
        var call = code.IndexOf("        StartControlServer();", StringComparison.Ordinal);

        Assert.True(retire >= 0, "MainWindow must call OhgFileRetirement.Run.");
        Assert.True(surface > retire, "Retirement must run before the control surface is built.");
        // Called from the constructor: before the StartControlServer definition and before its call site,
        // so gating or moving the control server cannot silently skip retirement.
        Assert.True(method > retire, "Retirement must not live inside StartControlServer.");
        Assert.True(call > retire, "Retirement must run before StartControlServer() is called.");

        foreach (var banned in new[] { "ShowEngine", "StartShowEngine", "ApplyStandaloneQuestionConfig", "node.exe" })
        {
            Assert.DoesNotContain(banned, code, StringComparison.Ordinal);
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
