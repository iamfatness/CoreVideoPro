using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class OperatorUiTelemetryPlacementTests
{
    [Fact]
    public void ZoomPage_UsesOperatorStatusAndKeepsTechnicalEvidenceInHealth()
    {
        var xaml = ReadView("SettingsPage.xaml");

        Assert.Contains("Zoom status", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.ZoomStatusGuidance", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Zoom readiness", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.SdkBlockers", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Public Client OAuth", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Detailed engine information", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ZoomEngineEvidence", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("DiagnosticsReadout", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Zoom engine evidence", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Diagnostics &amp; support", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("SdkChipWarning", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.SdkIsWarning", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.ZoomOperatorIsReady", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.ZoomOperatorIsBlocked", xaml, StringComparison.Ordinal);
    }

    [Fact]
    public void Studio_KeepsDeveloperCountersOutOfPersistentChrome()
    {
        var xaml = ReadView("StudioWorkspace.xaml");

        Assert.DoesNotContain("Transport.CpuLoadLine", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Transport.MemoryLoadLine", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Transport.DiskLoadLine", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.NativeLowerThirdStatus", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Show readiness", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.ShowReadinessSummary", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.SceneRailDisplaySummary", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.SceneBuilderHint", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Tap a scene to queue", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.AudioMonitorEngineStatus", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.OutputStatus,", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("crosspoint matrix", xaml, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("ViewModel.OutputOperatorStatus", xaml, StringComparison.Ordinal);
    }

    [Fact]
    public void AudioAndOutputSettings_UseOperatorStatusInsteadOfEngineCounters()
    {
        var audioXaml = ReadView("AudioPage.xaml");
        var outputXaml = ReadView("ProductionSettingsWindow.xaml");

        Assert.DoesNotContain("Header=\"Diagnostics\"", audioXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.AudioMonitorEngineStatus", audioXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.LocalAudioSourceStatus", audioXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.LocalAudioSourceRecommendation", audioXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.AudioMonitorEngineStatus", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.LocalAudioSourceStatus", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.LocalAudioSourceRecommendation", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("COREVIDEO_FFMPEG_BIN_DIR", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("FFMPEG_BIN_DIR", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.FfmpegRuntimeStatus", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("staged beside the packaged app", outputXaml, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("local alpha toggles", outputXaml, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("licensing backend", outputXaml, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("Plan upgrades", outputXaml, StringComparison.Ordinal);
        Assert.DoesNotContain("crosspoint matrix", audioXaml, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("ViewModel.FfmpegOperatorStatus", outputXaml, StringComparison.Ordinal);
    }

    [Fact]
    public void RoutingPage_UsesOperatorLanguage()
    {
        var xaml = ReadView("RoutingPage.xaml");

        Assert.Contains("Click a cell to send a source", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Video crosspoints", xaml, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void MasterBusProcessing_UsesAnOrderedAlwaysVisibleSignalChain()
    {
        var xaml = ReadView("AudioPage.xaml");

        Assert.Contains("Master processor", xaml, StringComparison.Ordinal);
        // B2 rack: seven stages in DSP chain order, engage-dim opacity, and
        // post-mastering meters with target/ceiling guides.
        Assert.Contains("01  INPUT", xaml, StringComparison.Ordinal);
        Assert.Contains("04  RIDE", xaml, StringComparison.Ordinal);
        Assert.Contains("05  GLUE", xaml, StringComparison.Ordinal);
        Assert.Contains("06  WIDTH", xaml, StringComparison.Ordinal);
        Assert.Contains("07  CEILING", xaml, StringComparison.Ordinal);
        Assert.Contains("INPUT  ›  FILTER  ›  TONE  ›  RIDE  ›  GLUE  ›  WIDTH  ›  CEILING", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.MasteringStageGlueOpacity", xaml, StringComparison.Ordinal);
        Assert.Contains("controls:MasteringGuideMeter", xaml, StringComparison.Ordinal);
        Assert.Contains("INTEGRATED · POST-MASTER", xaml, StringComparison.Ordinal);
        Assert.Contains("TRUE PEAK · POST-MASTER", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.MasteringMeterIntegratedLufs", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.MasteringMeterTruePeakDbfs", xaml, StringComparison.Ordinal);
        Assert.Contains("Program L/R · processing order", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Native DSP", xaml, StringComparison.Ordinal);
        Assert.Contains("controls:MasteringToneCurve", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.SelectMasteringCompareSlotCommand", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.ApplyMasteringPresetCommand", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.ResetMasteringStageCommand", xaml, StringComparison.Ordinal);
        // B2 persistence: slots survive restarts; user presets sit beside the
        // built-in starting points, adjacent to the meters they affect.
        Assert.Contains("A/B slots and the whole rack persist across restarts", xaml, StringComparison.Ordinal);
        Assert.Contains("MY PRESETS", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.SaveMasteringUserPresetCommand", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.RenameMasteringUserPresetCommand", xaml, StringComparison.Ordinal);
        Assert.Contains("ViewModel.DeleteMasteringUserPresetCommand", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.AudioValidationFirstIssue", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Header=\"Mastering rack\"", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("land next", xaml, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("Advanced · VST3 plug-in browser", xaml, StringComparison.Ordinal);
        Assert.Contains("IsExpanded=\"False\"", xaml, StringComparison.Ordinal);
        Assert.Contains("SIGNAL FLOW · TOP TO BOTTOM", xaml, StringComparison.Ordinal);
        Assert.Contains("OnProcessingSlotClicked", xaml, StringComparison.Ordinal);
        Assert.Contains("OnRemoveProcessingSlotClicked", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("ViewModel.ProcessingBridgeStatusLabel", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("isolated host", xaml, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("fail-open", xaml, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void AudioPage_OffersValidatedVstPluginsWithoutPlaceholderLanguage()
    {
        var xaml = ReadView("AudioPage.xaml");
        var codeBehind = ReadView("AudioPage.xaml.cs");

        Assert.Contains("Add VST3 plug-in", xaml, StringComparison.Ordinal);
        Assert.Contains("viewModel.FilteredVstPlugins", codeBehind, StringComparison.Ordinal);
        Assert.DoesNotContain("isolated host", codeBehind, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("fail-open", codeBehind, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("Add VST3 slot", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("pass-through until live hosting ships", codeBehind, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void LegacyLowerThirdKeyerAndDrawerAreRetired()
    {
        // P1 Task 10 (#1166): the Graphics page keeps no legacy keyer, Rebuild, timing, Brand kit or drawer;
        // Studio plays named rows in the graphics rail.
        var overlays = ReadView("OverlaysPage.xaml");
        foreach (var retired in new[] { "ExistingOverlayDrawer", "LegacyDesignerExpander", "LowerThirdDesignerControl", "RebuildProgramLowerThirdCommand",
                     "LowerThirdTimingPresetOptions", "Brand kit", "Live keyer", "AddGraphicCommand", "ToggleProgramLowerThirdCommand" })
            Assert.DoesNotContain(retired, overlays, StringComparison.Ordinal);
        // P1 Task 11: Browser overlays and Captions are rows. The interim expander is gone; Add overlay from URL lives in the
        // Web page flyout of the playlist control and the caption cue list in the Caption row's inspector.
        Assert.DoesNotContain("InterimOverlaysExpander", overlays, StringComparison.Ordinal);
        var playlist = ReadView(Path.Combine("..", "Controls", "GraphicsPlayoutControl.NonInstance.cs"));
        Assert.Contains("AddBrowserOverlayFromUrlCommand", playlist, StringComparison.Ordinal);
        Assert.Contains("Overlays.CaptionTranscript", playlist, StringComparison.Ordinal);

        var studio = ReadView("StudioWorkspace.xaml");
        Assert.Contains("GraphicsRailControl", studio, StringComparison.Ordinal);
        Assert.DoesNotContain("ToggleProgramLowerThirdCommand", studio, StringComparison.Ordinal);
        foreach (var retired in new[] { "RebuildProgramLowerThirdCommand", "LowerThirdTimingPresetOptions", "Lower third options", "LowerThirdPositionOptions" })
            Assert.DoesNotContain(retired, studio, StringComparison.Ordinal);
    }

    [Fact]
    public void BrowserOverlayStagingIsReachableOnlyThroughTheWebPageRow()
    {
        // P1 Task 11 fix: adding a page from a URL stages nothing, and the preview set is only written by the row's adapter path.
        var vm = ReadView(Path.Combine("..", "ViewModels", "StudioViewModel.cs"));
        var add = vm[vm.IndexOf("private async Task AddBrowserOverlayFromUrlAsync()", StringComparison.Ordinal)..vm.IndexOf("public static string NormalizeBrowserOverlayUrl", StringComparison.Ordinal)];
        Assert.DoesNotContain("_previewBrowserOverlayIds", add, StringComparison.Ordinal);
        Assert.DoesNotContain("use DSK in", vm, StringComparison.Ordinal);
        Assert.Equal(1, vm.Split("_previewBrowserOverlayIds.Add(", StringSplitOptions.None).Length - 1);
    }

    private static string ReadView(string fileName)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory);
             directory is not null;
             directory = directory.Parent)
        {
            var candidate = Path.Combine(
                directory.FullName,
                "native-shell",
                "CoreVideoPro.WinUI",
                "Views",
                fileName);
            if (File.Exists(candidate))
            {
                return File.ReadAllText(candidate);
            }
        }

        throw new FileNotFoundException($"Could not locate {fileName} from the test output directory.");
    }
}
