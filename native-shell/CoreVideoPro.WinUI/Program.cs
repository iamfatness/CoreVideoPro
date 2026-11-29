using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.Windows.ApplicationModel.DynamicDependency;

namespace CoreVideoPro.WinUI;

public static class Program
{
    [STAThread]
    public static void Main(string[] args)
    {
        try
        {
            var inspectProbe = args.Length == 2 && args[0] == "--verify-inspect-video";
            var inspectNativeProbe = args.Length == 3 && args[0] == "--verify-inspect-native";
            var thumbnailIdentityProbe = args.Length == 3 && args[0] == "--verify-source-identities";
            inspectNativeProbe |= thumbnailIdentityProbe;
            var runtimeProbe = args.Length == 2 && args[0] == "--verify-runtime";
            var engineHostStudioProbe = args.Length == 2 && args[0] == "--verify-engine-host-studio";
            var engineHostProbe = args.Length == 2 && args[0] == "--verify-engine-host";
            var destinationProbe = args.Length == 2 && args[0] == "--verify-stream-destinations";
            var graphicsProbe = args.Length == 2 && args[0] == "--verify-graphics-workspace";
            var studioProbe = args.Length == 2 && args[0] == "--verify-studio-layout";
            var commsProbe = args.Length == 2 && args[0] == "--verify-comms-page";
            var settingsProbe = studioProbe || graphicsProbe || destinationProbe || commsProbe || (args.Length == 2 && args[0] == "--verify-operator-settings");
            var gradeProbe = args.Length == 3 && args[0] == "--verify-source-grade";
            var meterProbe = args.Length == 3 && args[0] == "--verify-audio-meters";
            var designerPreviewProbe = args.Length == 3 && args[0] == "--verify-designer-preview";
            if (designerPreviewProbe || engineHostStudioProbe || engineHostProbe || runtimeProbe || settingsProbe || gradeProbe || meterProbe || inspectProbe || inspectNativeProbe)
                CoreVideoPro.MediaCore.Services.DiagnosticLog.ConfigureVerificationDirectory(
                    Path.Combine(Path.GetDirectoryName(Path.GetFullPath(args[^1]))!, "logs"));
            // A probe never modifies the owner's real settings: every preference file that defaults into %LOCALAPPDATA%\CoreVideoPro
            // is redirected to the probe's report directory for the whole run (the probe is its own process).
            if (args.Length >= 2 && args[0].StartsWith("--verify-", StringComparison.Ordinal))
            {
                var isolated = Path.GetDirectoryName(Path.GetFullPath(args[^1]))!;
                Directory.CreateDirectory(isolated);
                Environment.SetEnvironmentVariable(Services.SourcesWorkspacePreferenceStore.PathEnvironmentVariable, Path.Combine(isolated, "isolated-sources-workspace.json"));
                Environment.SetEnvironmentVariable(Services.StudioLayoutPreferenceService.PathEnvironmentVariable, Path.Combine(isolated, "isolated-studio-layout.json"));
            }
            LaunchLog.Write($"base={AppContext.BaseDirectory}");
            var probeSeconds = meterProbe ? int.Parse(args[1]) : 0;
            if (meterProbe && probeSeconds is < 5 or > 86400)
                throw new ArgumentOutOfRangeException(nameof(args), "Meter probe duration must be 5–86400 seconds.");
#if !COREVIDEO_SELF_CONTAINED
            var options = designerPreviewProbe || engineHostStudioProbe || engineHostProbe || runtimeProbe || meterProbe || settingsProbe || gradeProbe || inspectProbe || inspectNativeProbe ? Bootstrap.InitializeOptions.None : Bootstrap.InitializeOptions.OnNoMatch_ShowUI;
            if (!Bootstrap.TryInitialize(0x00020004, null, new PackageVersion(), options, out var bootstrapHr))
            {
                LaunchLog.Write($"Bootstrap.TryInitialize failed hr=0x{bootstrapHr:X8}");
                Environment.Exit(bootstrapHr);
            }
#endif

            WinRT.ComWrappersSupport.InitializeComWrappers();

            if (engineHostProbe)
            {
                Services.EngineHostCrashProbe.RunAsync(args[1]).GetAwaiter().GetResult();
                return;
            }

            if (designerPreviewProbe)
            {
                Services.DesignerPreviewProbe.RunAsync(args[1], args[2]).GetAwaiter().GetResult();
                return;
            }

            if (runtimeProbe)
            {
                Services.AlphaRuntimeProbe.Run(args[1]);
                return;
            }

            Application.Start(_ =>
            {
                var context = new DispatcherQueueSynchronizationContext(DispatcherQueue.GetForCurrentThread());
                SynchronizationContext.SetSynchronizationContext(context);
                if (engineHostStudioProbe) new App(null, engineHostStudioConfig: args[1]);
                else if (inspectNativeProbe) new App(null, inspectProbe: new Services.SourceInspectVideoProbe(args[2], args[1], thumbnailIdentityProbe));
                else if (inspectProbe) new App(null,inspectProbe: new Services.SourceInspectVideoProbe(args[1]));
                else if (settingsProbe) new App(null, new Services.OperatorSettingsProbe(args[1], destinationProbe, graphicsProbe, studioProbe, commsProbe));
                else if (gradeProbe) new App(null,gradeProbe: new Services.SourceGradeWorkspaceProbe(args[1],args[2]));
                else if (meterProbe) new App(new Services.AudioMeterStressProbe(probeSeconds, args[2]));
                else new App();
            });
        }
        catch (Exception ex)
        {
            LaunchLog.Write($"fatal: {ex}");
            throw;
        }
    }
}
