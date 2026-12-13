using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class ProductionPreferencesOhgCompatibilityTests
{
    private const string OldJson =
        "{\"Version\":14,\"OhgShowEnabled\":true,\"StreamRtmpEnabled\":false,\"ProgramBufferFrames\":2,\"FfmpegBinDirectory\":\"C:\\\\ffmpeg\\\\bin\"}";

    [Fact]
    public void OldProfileWithOhgShowEnabled_LoadsEverythingElse()
    {
        var prefs = ProductionOutputPreferencesSerializer.Deserialize(OldJson);
        Assert.NotNull(prefs);
        Assert.False(prefs!.StreamRtmpEnabled);
        Assert.Equal(2, prefs.ProgramBufferFrames);
        Assert.Equal(@"C:\ffmpeg\bin", prefs.FfmpegBinDirectory);
    }

    [Fact]
    public void Resave_DropsTheOhgKey()
    {
        var prefs = ProductionOutputPreferencesSerializer.Deserialize(OldJson)!;
        var json = ProductionOutputPreferencesSerializer.Serialize(prefs);
        Assert.DoesNotContain("OhgShowEnabled", json, StringComparison.Ordinal);
    }

    [Fact]
    public void ParseTab_OhgshowFallsBackToStudio()
    {
        Assert.Equal(StudioTab.Studio, StudioTabPlumbing.ParseTab("ohgshow"));
        Assert.DoesNotContain("OhgShow", Enum.GetNames<StudioTab>());
    }

    [Fact]
    public void OhgSectionKey_NormalizesToOutput() =>
        Assert.Equal("output", ProductionSettingsSections.Normalize("ohg"));
}
