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

    [Fact]
    public void TopBar_HasAlwaysVisibleSettingsButton()
    {
        var xaml = Read("Views", "StudioWorkspace.xaml");
        foreach (var needle in new[]
                 {
                     "x:Name=\"SettingsButton\"", "AutomationProperties.Name=\"Settings\"",
                     "ToolTipService.ToolTip=\"Settings (Ctrl+,)\"", "Command=\"{x:Bind ViewModel.OpenProductionSettingsCommand}\"",
                     "x:Name=\"SettingsButtonLabel\"",
                 })
        {
            Assert.Contains(needle, xaml, StringComparison.Ordinal);
        }

        var rightGroup = xaml.IndexOf("Grid.Column=\"2\" Orientation=\"Horizontal\"", StringComparison.Ordinal);
        var button = xaml.IndexOf("x:Name=\"SettingsButton\"", StringComparison.Ordinal);
        Assert.True(rightGroup >= 0 && button > rightGroup, "Settings must sit in the non-scrolling right-hand group, not the tab ScrollViewer");
    }

    [Fact]
    public void SettingsShortcut_IsCtrlComma()
    {
        var code = Read("Views", "StudioWorkspace.SettingsButton.cs");
        Assert.Contains("(VirtualKey)188", code, StringComparison.Ordinal);
        Assert.Contains("VirtualKeyModifiers.Control", code, StringComparison.Ordinal);
        // Button has no KeyboardAcceleratorTextOverride (WMC0011 / CS1061), so the visible hint is the tooltip.
        Assert.Contains("ToolTipService.ToolTip=\"Settings (Ctrl+,)\"", Read("Views", "StudioWorkspace.xaml"), StringComparison.Ordinal);
        Assert.Contains("command.CanExecute(null)", code, StringComparison.Ordinal);
        Assert.Contains("AttachSettingsShortcut();", Read("Views", "StudioWorkspace.xaml.cs"), StringComparison.Ordinal);
        Assert.Contains("AttachSettingsLabelFit();", Read("Views", "StudioWorkspace.xaml.cs"), StringComparison.Ordinal);
    }

    [Theory]
    [InlineData(1599, false)]
    [InlineData(1600, true)]
    [InlineData(1904, true)]
    public void SettingsLabel_HidesBelowThreshold(double width, bool shown) =>
        Assert.Equal(shown, Views.StudioWorkspace.ShowsSettingsLabel(width));

    [Fact]
    public void NoOhgSurfacesRemain()
    {
        foreach (var (folder, file) in new[]
                 {
                     ("Views", "ProductionSettingsWindow.xaml"), ("Views", "ProductionSettingsWindow.xaml.cs"),
                     ("Views", "SettingsPage.xaml"), ("Views", "StudioWorkspace.xaml"),
                 })
        {
            var text = Read(folder, file);
            Assert.DoesNotContain("Ohg", text, StringComparison.Ordinal);
            Assert.DoesNotContain("OHG", text, StringComparison.Ordinal);
        }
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
