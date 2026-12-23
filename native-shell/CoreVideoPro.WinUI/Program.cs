using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.Windows.ApplicationModel.DynamicDependency;

namespace CoreVideoPro.WinUI;

public static class Program
{
    [STAThread]
    public static void Main(string[] args)
    {
        // Fix round 3: a blank or relative COREVIDEO_APP_DATA_DIR / COREVIDEO_ZOOM_TOKEN_PATH is refused before anything is read or written:
        // it would write beside the install folder or, ignored, fall back to the owner's folder. No log folder is usable yet, so the
        // refusal goes to stderr and to %TEMP%\CoreVideoPro-startup-refusal.txt, and the process exits 2.
        // A verification run whose report folder is the owner's is refused here too, before its log folder points anywhere.
        if ((CoreVideoPro.MediaCore.Services.CoreVideoAppData.StartupRefusal() ?? Services.VerificationIsolation.Refusal(args)) is { } refusal)
        {
            try { Console.Error.WriteLine(refusal); } catch { }
            try { File.WriteAllText(Path.Combine(Path.GetTempPath(), "CoreVideoPro-startup-refusal.txt"), $"[{DateTimeOffset.Now:O}] {refusal}{Environment.NewLine}"); } catch { }
            Environment.Exit(2);
        }
        // Platform phase 2 (Task 9): the licence build policy probe (--verify-licence-policy <report.json>), beside the other probes but
        // first of all: before any fault logging, log folder, preference redirect, launch.log line, WinUI bootstrap, window or account.
        // It reads only this assembly and writes only its report.
        if (args.Length == 2 && args[0] == Services.LicencePolicyProbe.Switch)
        {
            Environment.Exit(Services.LicencePolicyProbe.Run(args[1]));
        }
        // Process-wide last-chance logging (hardening related to #1381): installed before any probe or the Studio runs.
        Services.ProcessFaultLogging.Install();
        // Fix round 4: the browser-launched copy for the drill's Zoom sign-in (started with the callback while the drill's marker is up)
        // does not inherit the drill's variables; its log goes to %TEMP%, never the owner's launch.log.
        if (Services.AppActivationCoordinator.CallbackCopyShouldLogAside(args))
            CoreVideoPro.MediaCore.Services.DiagnosticLog.ConfigureVerificationDirectory(Path.Combine(Path.GetTempPath(), "CoreVideoPro-drill-signin-callback"));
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
            var accountProbe = args.Length == 2 && args[0] == "--verify-account-page";
            var settingsProbe = studioProbe || graphicsProbe || destinationProbe || commsProbe || accountProbe || (args.Length == 2 && args[0] == "--verify-operator-settings");
            var gradeProbe = args.Length == 3 && args[0] == "--verify-source-grade";
            var meterProbe = args.Length == 3 && args[0] == "--verify-audio-meters";
            var designerPreviewProbe = args.Length == 3 && args[0] == "--verify-designer-preview";
            var graphicsAcceptanceProbe = args.Length == 3 && args[0] == "--verify-graphics-acceptance";
            if (graphicsAcceptanceProbe || designerPreviewProbe || engineHostStudioProbe || engineHostProbe || runtimeProbe || settingsProbe || gradeProbe || meterProbe || inspectProbe || inspectNativeProbe)
                CoreVideoPro.MediaCore.Services.DiagnosticLog.ConfigureVerificationDirectory(
                    Path.Combine(Path.GetDirectoryName(Path.GetFullPath(args[^1]))!, "logs"));
            // A probe never modifies the owner's real settings: every preference file that defaults into %LOCALAPPDATA%\CoreVideoPro
            // is redirected to the probe's report directory for the whole run (the probe is its own process).
            if (Services.VerificationIsolation.IsVerificationRun(args))
                Services.VerificationIsolation.Apply(Path.GetDirectoryName(Path.GetFullPath(args[^1]))!);
            LaunchLog.Write($"base={AppContext.BaseDirectory}");
            var probeSeconds = meterProbe ? int.Parse(args[1]) : 0;
            if (meterProbe && probeSeconds is < 5 or > 86400)
                throw new ArgumentOutOfRangeException(nameof(args), "Meter probe duration must be 5–86400 seconds.");
#if !COREVIDEO_SELF_CONTAINED
            var options = graphicsAcceptanceProbe || designerPreviewProbe || engineHostStudioProbe || engineHostProbe || runtimeProbe || meterProbe || settingsProbe || gradeProbe || inspectProbe || inspectNativeProbe ? Bootstrap.InitializeOptions.None : Bootstrap.InitializeOptions.OnNoMatch_ShowUI;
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
                // W6: the graphics acceptance probe needs the UI dispatcher the Studio view model runs on, so it is hosted here, not before Start.
                else if (graphicsAcceptanceProbe) new App(null, graphicsAcceptance: (args[1], args[2]));
                else if (inspectNativeProbe) new App(null, inspectProbe: new Services.SourceInspectVideoProbe(args[2], args[1], thumbnailIdentityProbe));
                else if (inspectProbe) new App(null,inspectProbe: new Services.SourceInspectVideoProbe(args[1]));
                else if (settingsProbe) new App(null, new Services.OperatorSettingsProbe(args[1], destinationProbe, graphicsProbe, studioProbe, commsProbe, accountProbe));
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
