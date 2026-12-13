using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class OhgDisconnectedSourceTests
{
    [Fact]
    public void MainWindow_RetiresOhgFilesBeforeTheControlSurface()
    {
        var code = ReadMainWindow();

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

        foreach (var banned in new[] { "StartShowEngine", "ApplyStandaloneQuestionConfig", "node.exe" })
        {
            Assert.DoesNotContain(banned, code, StringComparison.Ordinal);
        }
    }

    private static string ReadMainWindow()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", "MainWindow.xaml.cs");
            if (File.Exists(candidate)) return File.ReadAllText(candidate).Replace("\r\n", "\n");
        }

        throw new FileNotFoundException("Could not locate MainWindow.xaml.cs from the test output directory.");
    }
}
