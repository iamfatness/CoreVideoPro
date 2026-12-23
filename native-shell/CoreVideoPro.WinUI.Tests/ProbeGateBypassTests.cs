using System.Text.Json;
using System.Text.RegularExpressions;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Platform phase 2, Task 9: the launch gate runs only on the normal launch path. Every <c>--verify-*</c> switch in Program.cs returns
/// before it, builds its Studio with <see cref="LaunchLicence.NotEnforced"/> and never opens the account (no service, store, key or
/// gate). The licence policy probe runs before anything else is configured.
/// </summary>
[Collection("PreferenceEnvironment")]
public sealed class ProbeGateBypassTests
{
    /// <summary>Every switch Program.cs dispatches, and the probe class that serves it. A new switch fails here until it is mapped.</summary>
    private static readonly Dictionary<string, string> ProbeBySwitch = new(StringComparer.Ordinal)
    {
        ["--verify-inspect-video"] = "SourceInspectVideoProbe",
        ["--verify-inspect-native"] = "SourceInspectVideoProbe",
        ["--verify-source-identities"] = "SourceInspectVideoProbe",
        ["--verify-runtime"] = "AlphaRuntimeProbe",
        ["--verify-engine-host-studio"] = "EngineHostCrashProbe",
        ["--verify-engine-host"] = "EngineHostCrashProbe",
        ["--verify-stream-destinations"] = "OperatorSettingsProbe",
        ["--verify-graphics-workspace"] = "OperatorSettingsProbe",
        ["--verify-studio-layout"] = "OperatorSettingsProbe",
        ["--verify-comms-page"] = "OperatorSettingsProbe",
        ["--verify-account-page"] = "OperatorSettingsProbe",
        ["--verify-operator-settings"] = "OperatorSettingsProbe",
        ["--verify-source-grade"] = "SourceGradeWorkspaceProbe",
        ["--verify-audio-meters"] = "AudioMeterStressProbe",
        ["--verify-designer-preview"] = "DesignerPreviewProbe",
        ["--verify-graphics-acceptance"] = "GraphicsAcceptanceProbe",
        [LicencePolicyProbe.Switch] = "LicencePolicyProbe",
    };

    /// <summary>What opening the account (or deciding the licence) looks like in source.</summary>
    private static readonly string[] AccountAccess =
    [
        "LicenceComposition", "new AccountStore", "CngMachineKeyStore", "LaunchLicenceStartup", "DecideLaunchAsync", "LaunchGate",
        "AccountDirectory(", "LicenceService(",
    ];

    [Fact]
    public void Every_verify_probe_bypasses_the_gate_and_never_opens_the_account()
    {
        var program = Read("Program.cs");
        var app = Read("App.xaml.cs");

        // 1. Every --verify-* switch in Program.cs is a known probe.
        var switches = Regex.Matches(program, "\"(--verify-[a-z0-9-]+)\"").Select(m => m.Groups[1].Value).ToHashSet(StringComparer.Ordinal);
        Assert.Contains("LicencePolicyProbe.Switch", program, StringComparison.Ordinal);
        switches.Add(LicencePolicyProbe.Switch);
        Assert.Equal(ProbeBySwitch.Keys.OrderBy(k => k, StringComparer.Ordinal), switches.OrderBy(k => k, StringComparer.Ordinal));

        // 2. Each probe class exists, and no probe source (nor Program.cs) opens the account or decides the licence.
        var probeFiles = Directory.GetFiles(Path.Combine(WinUiRoot(), "Services"), "*Probe*.cs");
        foreach (var probe in ProbeBySwitch.Values.Distinct())
        {
            Assert.Contains(probeFiles, f => Path.GetFileName(f).StartsWith(probe, StringComparison.Ordinal));
        }
        foreach (var file in probeFiles.Append(Path.Combine(WinUiRoot(), "Program.cs")))
        {
            var source = File.ReadAllText(file);
            foreach (var access in AccountAccess)
            {
                Assert.False(source.Contains(access, StringComparison.Ordinal), $"{Path.GetFileName(file)} references {access}");
            }
        }

        // 3. Every Studio a probe builds is NotEnforced: each StudioStartupBootstrap.Create passes LaunchLicence.NotEnforced, except the
        //    app's own StudioViewModel(LaunchLicence) constructor, which only MainWindow calls, with the launch decision.
        foreach (var file in Directory.GetFiles(WinUiRoot(), "*.cs", SearchOption.AllDirectories).Where(f => !IsBuildOutput(f)))
        {
            var source = File.ReadAllText(file);
            var name = Path.GetFileName(file);
            foreach (Match create in Regex.Matches(source, @"StudioStartupBootstrap\.Create\(([^;]*)"))
            {
                if (name == "StudioStartupBootstrap.cs") continue; // the definition
                var args = create.Groups[1].Value;
                if (name == "StudioViewModel.cs")
                {
                    Assert.Equal("CreateProductionOutputPreferencesStore(), licence))", args.Trim().Split('\n')[0].Trim());
                    continue;
                }
                Assert.True(args.Contains("LaunchLicence.NotEnforced", StringComparison.Ordinal), $"{name}: StudioStartupBootstrap.Create({args.Trim()}");
            }
            var studios = Regex.Matches(source, @"new StudioViewModel\((?!StudioStartupBootstrap\.Create|startup\)|fullStartup\))([^)]*)\)");
            foreach (Match studio in studios)
            {
                Assert.Equal("MainWindow.xaml.cs", name);
                Assert.Equal("launch.Licence", studio.Groups[1].Value);
            }
        }

        // 4. The app decides once, on the normal launch path only: after every probe branch in OnLaunched has returned.
        var decide = app.IndexOf("LaunchLicenceStartup.DecideAsync(", StringComparison.Ordinal);
        Assert.True(decide > 0);
        Assert.Equal(decide, app.LastIndexOf("LaunchLicenceStartup.DecideAsync(", StringComparison.Ordinal));
        Assert.True(decide < app.IndexOf("new MainWindow(launch)", StringComparison.Ordinal));
        foreach (var probeField in new[] { "_engineHostStudioConfig", "_graphicsAcceptance", "_inspectProbe", "_settingsProbe", "_gradeProbe", "_meterProbe" })
        {
            Assert.True(app.LastIndexOf(probeField, StringComparison.Ordinal) < decide, $"{probeField} is used after the launch decision");
        }

        // 5. The licence policy probe is dispatched before any log folder, preference redirect, launch.log line, bootstrap or window.
        var policy = program.IndexOf("LicencePolicyProbe.Run(", StringComparison.Ordinal);
        Assert.True(policy > 0);
        foreach (var later in new[] { "ConfigureVerificationDirectory", "VerificationIsolation.Apply", "LaunchLog.Write", "Bootstrap.TryInitialize", "Application.Start" })
        {
            Assert.True(policy < program.IndexOf(later, StringComparison.Ordinal), $"the licence policy probe runs after {later}");
        }
        var probeSource = Read(Path.Combine("Services", "LicencePolicyProbe.cs"));
        foreach (var forbidden in new[] { "LaunchLog", "DiagnosticLog", "CoreVideoAppData", "Window", "Licensing" })
        {
            Assert.DoesNotContain(forbidden, probeSource, StringComparison.Ordinal);
        }
    }

    [Fact]
    public void Licence_policy_probe_reports_this_builds_enforcement_version_and_commit()
    {
        var folder = Path.Combine(Path.GetTempPath(), $"corevideo-licence-policy-{Guid.NewGuid():N}");
        var report = Path.Combine(folder, "nested", "report.json");
        try
        {
            Assert.Equal(0, LicencePolicyProbe.Run(report));
            using var doc = JsonDocument.Parse(File.ReadAllText(report));
            var root = doc.RootElement;
            Assert.Equal(["enforcement", "version", "commit"], root.EnumerateObject().Select(p => p.Name));
            // The tests build without the dev property, so this assembly is an enforced build, and its stamp agrees.
            Assert.True(BuildLicencePolicy.Enforced);
            Assert.Equal("enforced", BuildLicencePolicy.AssemblyStamp);
            Assert.Equal("enforced", root.GetProperty("enforcement").GetString());
            var informational = typeof(BuildLicencePolicy).Assembly
                .GetCustomAttributes(typeof(System.Reflection.AssemblyInformationalVersionAttribute), false)
                .Cast<System.Reflection.AssemblyInformationalVersionAttribute>().Single().InformationalVersion;
            Assert.Equal(informational.Split('+')[0], root.GetProperty("version").GetString());
            Assert.Equal(informational.Contains('+') ? informational.Split('+')[1] : "unknown", root.GetProperty("commit").GetString());
        }
        finally
        {
            try { Directory.Delete(folder, recursive: true); } catch (IOException) { }
        }
    }

    [Fact]
    public void Launch_decision_lines_and_licences()
    {
        var licensed = new LaunchLicence(LaunchTier.Licensed, null);
        var trial = new LaunchLicence(LaunchTier.Trial, null);

        Assert.Equal((licensed, "licence: enforced, licensed"), LaunchLicenceStartup.Resolve(new LaunchDecision.Start(licensed)));
        Assert.Equal((trial, "licence: enforced, trial, outputs watermarked"), LaunchLicenceStartup.Resolve(new LaunchDecision.Start(trial)));

        // Never a clean start without a lease: sign-in (or a decision that is not a start) marks every output.
        foreach (var (decision, reason) in new (LaunchDecision, string)[]
                 {
                     (new LaunchDecision.SignIn("non-production-origin"), "non-production-origin"),
                     (new LaunchDecision.SignIn("lease-expired"), "lease-expired"),
                     (new LaunchDecision.RenewThenDecide("lease-unknown-key"), "lease-unknown-key"),
                 })
        {
            var (licence, line) = LaunchLicenceStartup.Resolve(decision);
            Assert.True(licence.OutputWatermark);
            Assert.Equal($"licence: enforced, sign in needed ({reason}), outputs watermarked", line);
        }
        Assert.True(LaunchLicenceStartup.Resolve(new LaunchDecision.Start(LaunchLicence.NotEnforced)).Licence.OutputWatermark);
    }

    [Fact]
    public async Task Dev_build_launch_logs_not_enforced_and_reads_nothing()
    {
        var folder = Path.Combine(Path.GetTempPath(), $"corevideo-launch-dev-{Guid.NewGuid():N}");
        using var restore = EnvironmentScope.Capture(["COREVIDEO_ACCOUNT_DIR", LicenceComposition.PlatformUrlVariable]);
        Environment.SetEnvironmentVariable("COREVIDEO_ACCOUNT_DIR", folder);
        Environment.SetEnvironmentVariable(LicenceComposition.PlatformUrlVariable, null);
        var lines = new List<string>();

        var launch = await LaunchLicenceStartup.DecideAsync(enforced: false, lines.Add);
        try
        {
            Assert.Same(LaunchLicence.NotEnforced, launch.Licence);
            Assert.Contains(LaunchLicenceStartup.DevBuildLine, lines);
            Assert.NotNull(launch.Composition);
            Assert.False(launch.Composition!.Service.HoldsAccountLock);
            Assert.False(Directory.Exists(folder)); // the account folder was not even created
        }
        finally
        {
            if (launch.Composition is { } composition) await composition.DisposeAsync();
        }
    }

    private static bool IsBuildOutput(string path) =>
        path.Contains($"{Path.DirectorySeparatorChar}obj{Path.DirectorySeparatorChar}", StringComparison.OrdinalIgnoreCase) ||
        path.Contains($"{Path.DirectorySeparatorChar}bin{Path.DirectorySeparatorChar}", StringComparison.OrdinalIgnoreCase);

    private static string Read(string relative) => File.ReadAllText(Path.Combine(WinUiRoot(), relative));

    private static string WinUiRoot()
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI");
            if (File.Exists(Path.Combine(candidate, "Program.cs"))) return candidate;
        }
        throw new DirectoryNotFoundException("Could not locate native-shell/CoreVideoPro.WinUI from the test output directory.");
    }
}
