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

    /// <summary>#1426 accessibility check (no settings-window UIA probe exists and the app is not launched here): every
    /// interactive or announced control in the Tally panel, the Tally menu button and the Studio warning carries a
    /// non-empty AutomationProperties.Name, so UIA exposes each by name.</summary>
    [Fact]
    public void TallyPanel_EveryControlHasAUiaName()
    {
        var xaml = Read("Views", "ProductionSettingsWindow.xaml");
        var start = xaml.IndexOf("<ScrollViewer x:Name=\"TallyPanel\"", StringComparison.Ordinal);
        var end = xaml.IndexOf("<Grid x:Name=\"HealthPanel\"", StringComparison.Ordinal);
        Assert.True(start >= 0 && end > start, "Tally panel not found before the Health panel");
        var panel = xaml[start..end];

        var controls = System.Text.RegularExpressions.Regex.Matches(panel,
            @"<(?:ToggleSwitch|TextBox|PasswordBox|Button|ItemsControl)\s[^>]*>|<TextBlock\s+x:Name=[^>]*>", System.Text.RegularExpressions.RegexOptions.Singleline);
        Assert.True(controls.Count >= 8, $"expected the toggle, two boxes, Copy, the table and the named readouts; found {controls.Count}");
        foreach (System.Text.RegularExpressions.Match control in controls)
            Assert.Matches("AutomationProperties.Name=\"[^\"]+\"", control.Value);
        Assert.Contains("AutomationProperties.Name=\"{x:Bind AccessibleName}\"", panel, StringComparison.Ordinal); // each table row

        var menu = System.Text.RegularExpressions.Regex.Match(xaml, "<Button x:Name=\"TallyMenuButton\"[^>]*>", System.Text.RegularExpressions.RegexOptions.Singleline);
        Assert.Contains("AutomationProperties.Name=\"Tally\"", menu.Value, StringComparison.Ordinal);
        Assert.Contains("\"tally\" => TallyPanel", Read("Views", "ProductionSettingsWindow.xaml.cs"), StringComparison.Ordinal);

        var studio = Read("Views", "StudioWorkspace.xaml");
        var bar = System.Text.RegularExpressions.Regex.Match(studio, "<controls:InfoBar x:Name=\"PanelistTallyWarningBar\"[^>]*>", System.Text.RegularExpressions.RegexOptions.Singleline);
        Assert.Contains("AutomationProperties.Name=\"Panelist tally warning\"", bar.Value, StringComparison.Ordinal);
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
