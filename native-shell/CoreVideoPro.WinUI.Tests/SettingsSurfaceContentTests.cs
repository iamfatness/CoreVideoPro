using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class SettingsSurfaceContentTests
{
    [Fact]
    public void Window_HasHealthAndSupportSection()
    {
        var xaml = Read("Views", "ProductionSettingsWindow.xaml");
        var code = Read("Views", "ProductionSettingsWindow.xaml.cs");

        foreach (var needle in new[]
                 {
                     "x:Name=\"HealthMenuButton\"", "Content=\"Health and support\"", "x:Name=\"HealthPanel\"",
                     "<views:DiagnosticsView", "Header=\"Share anonymous health data\"",
                     "ViewModel.Settings.TelemetryEnabled", "ViewModel.Settings.PreviewTelemetryCommand",
                 })
        {
            Assert.Contains(needle, xaml, StringComparison.Ordinal);
        }

        Assert.Contains("\"health\" => HealthPanel", code, StringComparison.Ordinal);
        Assert.Contains("HealthPanel.Visibility", code, StringComparison.Ordinal);
    }

    [Fact]
    public void ZoomPage_NoLongerHostsHealthOrTelemetry()
    {
        var xaml = Read("Views", "SettingsPage.xaml");
        Assert.DoesNotContain("HealthSection", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("DiagnosticsView", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Share anonymous health data", xaml, StringComparison.Ordinal);
    }

    [Fact]
    public void HealthButtons_OpenTheSettingsWindowOnHealth()
    {
        var code = Read("Views", "StudioWorkspace.SceneNaming.cs");
        Assert.Contains("OpenProductionSettingsSectionCommand.Execute(\"health\")", code, StringComparison.Ordinal);
        Assert.DoesNotContain("SelectTabCommand.Execute(\"settings\")", code, StringComparison.Ordinal);
    }

    private static string Read(string folder, string fileName)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", folder, fileName);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }

        throw new FileNotFoundException($"Could not locate {fileName} from the test output directory.");
    }
}
