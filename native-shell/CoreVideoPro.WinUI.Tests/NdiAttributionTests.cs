using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>NDI licence attribution (docs/reference/ndi-licensing.md): the trademark line in the
/// About box, and a link to ndi.video next to every place the operator turns on or picks NDI.</summary>
public sealed class NdiAttributionTests
{
    [Fact]
    public void Strings_AreTheLicenceWording()
    {
        Assert.Equal("https://ndi.video", NdiAttribution.WebsiteUrl);
        Assert.Equal(new Uri("https://ndi.video"), NdiAttribution.WebsiteUri);
        Assert.Equal("NDI® is a registered trademark of Vizrt NDI AB.", NdiAttribution.TrademarkNotice);
        Assert.Equal("NDI® — ndi.video", NdiAttribution.LinkText);
        Assert.Equal(NdiAttribution.TrademarkNotice, AppAbout.NdiTrademarkNotice);
        Assert.StartsWith("CoreVideo Pro ", AppAbout.VersionLabel, StringComparison.Ordinal);
    }

    [Fact]
    public void SettingsNdiCard_EndsWithTheLink()
    {
        var xaml = Read("native-shell", "CoreVideoPro.WinUI", "Views", "ProductionSettingsWindow.xaml");
        var card = Between(xaml, "<TextBlock Text=\"NDI\" Style=\"{StaticResource SettingsLabel}\" />",
            "<TextBlock Text=\"SRT\" Style=\"{StaticResource SettingsLabel}\" />");
        Assert.Contains("<cvcontrols:NdiAttributionLink />", card, StringComparison.Ordinal);
    }

    [Fact]
    public void FooterNdiFlyout_EndsWithTheLink()
    {
        var xaml = Read("native-shell", "CoreVideoPro.WinUI", "Views", "StudioWorkspace.xaml");
        var flyout = Between(xaml, "AutomationProperties.Name=\"NDI options\"", "</Button.Flyout>");
        Assert.Contains("<cvcontrols:NdiAttributionLink />", flyout, StringComparison.Ordinal);
    }

    [Fact]
    public void AboutCard_CarriesVersionTrademarkAndLink()
    {
        var xaml = Read("native-shell", "CoreVideoPro.WinUI", "Views", "ProductionSettingsWindow.xaml");
        var health = Between(xaml, "x:Name=\"HealthPanel\"", "<views:DiagnosticsView");
        foreach (var needle in new[]
                 {
                     "AutomationProperties.Name=\"About CoreVideo Pro\"",
                     "x:Name=\"AboutVersionText\"",
                     "x:Name=\"AboutNdiTrademarkText\"",
                     "<cvcontrols:NdiAttributionLink />",
                 })
        {
            Assert.Contains(needle, health, StringComparison.Ordinal);
        }

        var code = Read("native-shell", "CoreVideoPro.WinUI", "Views", "ProductionSettingsWindow.xaml.cs");
        Assert.Contains("AboutVersionText.Text = AppAbout.VersionLabel;", code, StringComparison.Ordinal);
        Assert.Contains("AboutNdiTrademarkText.Text = AppAbout.NdiTrademarkNotice;", code, StringComparison.Ordinal);
    }

    [Fact]
    public void SourcePicker_NdiGroupEndsWithTheLink()
    {
        Assert.Contains(SourceAssignmentPicker.NdiGroup, ShowInputRosterService.UnifiedSourceGroups);
        var code = Read("native-shell", "CoreVideoPro.WinUI", "Controls", "SourceAssignmentPicker.cs");
        Assert.Contains("if (group == NdiGroup) AddNdiAttribution(category);", code, StringComparison.Ordinal);
        Assert.Contains("Text = NdiAttribution.LinkText", code, StringComparison.Ordinal);
    }

    [Fact]
    public void MacShell_CarriesTheSameWords()
    {
        // Windows is the reference; the Mac shell keeps the same literals (NdiAttribution.swift).
        var swift = Read("mac-shell", "Sources", "CoreVideoProShell", "NdiAttribution.swift");
        Assert.Contains("static let websiteUrl = \"https://ndi.video\"", swift, StringComparison.Ordinal);
        Assert.Contains("static let linkText = \"NDI\\u{00AE} \\u{2014} ndi.video\"", swift, StringComparison.Ordinal);
        Assert.Contains("static let trademarkNotice = \"NDI\\u{00AE} is a registered trademark of Vizrt NDI AB.\"", swift, StringComparison.Ordinal);
        Assert.Contains("NdiAttributionLink()", Read("mac-shell", "Sources", "CoreVideoProShell", "NdiOutputViews.swift"), StringComparison.Ordinal);
        Assert.Contains("CommandGroup(replacing: .appInfo)", Read("mac-shell", "Sources", "CoreVideoProShell", "ShellApp.swift"), StringComparison.Ordinal);
    }

    private static string Between(string text, string start, string end)
    {
        var from = text.IndexOf(start, StringComparison.Ordinal);
        Assert.True(from >= 0, $"missing {start}");
        var to = text.IndexOf(end, from + start.Length, StringComparison.Ordinal);
        Assert.True(to > from, $"missing {end} after {start}");
        return text[from..to];
    }

    private static string Read(params string[] parts)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine([directory.FullName, .. parts]);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }

        throw new FileNotFoundException($"Could not locate {Path.Combine(parts)} from the test output directory.");
    }
}
