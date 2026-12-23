using System.Text.RegularExpressions;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Landing L3 design review (platform phase 2): Settings → Account's running tiles, the sign-in window's focus, Esc and Quit row, the
/// panel's alignment and names, and the Studio's bar order. The compiled-XAML side is probed by <c>--verify-account-page</c> and
/// <c>--verify-studio-layout</c>; these pin the model and the markup.
/// </summary>
public sealed class LicenceLandingL3DesignTests
{
    // ---- Must 4: RUNNING, WATERMARK and SAVED LICENCE are labelled values; the running tier and the lease never read as a contradiction

    [Theory]
    [InlineData(LaunchTier.Licensed, "off", "Licensed", "Off", false)]
    [InlineData(LaunchTier.Licensed, "on", "Licensed", "On", true)]
    [InlineData(LaunchTier.Trial, "on", "Trial · watermarked", "On", false)]
    [InlineData(LaunchTier.Trial, "off", "Trial · watermarked", "Off", true)]
    [InlineData(LaunchTier.Trial, "unsupported", "Trial · watermarked", "Unsupported", true)]
    [InlineData(LaunchTier.Trial, "unavailable", "Trial · watermarked", "Unavailable", true)]
    [InlineData(LaunchTier.NotEnforced, "off", "Not enforced", "Off", false)]
    [InlineData(LaunchTier.Trial, null, "Trial · watermarked", "Not reported", false)]
    public void Running_tiles_are_the_tier_and_the_cores_fact(LaunchTier tier, string? fact, string running, string watermark, bool mismatch)
    {
        var licence = new FakeAccountLicence { Current = RunningLicenceTests.Lease(tier == LaunchTier.Trial ? LicenceTier.Trial : LicenceTier.Licensed) };
        using var r = RunningLicenceTests.New(tier, licence, new RunningLicenceTests.FakeClear(), enforcement: tier == LaunchTier.NotEnforced ? "dev" : "enforced");
        if (fact is not null) r.ObserveOutputWatermark(fact);

        var lines = AccountText.Running(r.Current);

        Assert.Equal(running, lines.RunningTierValue);
        Assert.Equal(watermark, lines.WatermarkValue);
        Assert.Equal(mismatch, lines.WatermarkMismatch);
        Assert.True(lines.ShowRunning);
        // Values only: no sentence, no engineering prose.
        foreach (var value in new[] { lines.RunningTierValue, lines.WatermarkValue })
        {
            Assert.DoesNotContain(".", value, StringComparison.Ordinal);
            Assert.DoesNotContain("core", value, StringComparison.OrdinalIgnoreCase);
            Assert.DoesNotContain("mismatch", value, StringComparison.OrdinalIgnoreCase);
        }
    }

    [Fact]
    public void No_running_licence_shows_no_running_tiles()
    {
        var lines = AccountText.Running(null);
        Assert.False(lines.ShowRunning);
        Assert.Equal("", lines.RunningTierValue);
        Assert.Equal("", lines.WatermarkValue);
    }

    [Fact]
    public void A_licensed_process_with_a_trial_lease_reads_as_two_labelled_values()
    {
        // Spec 8.2: Licensed never goes back to Trial while running, so the stored lease and the running tier can differ. Each is its own
        // labelled tile (RUNNING, SAVED LICENCE): never one free line that looks like it contradicts the other.
        var licence = new FakeAccountLicence { Current = RunningLicenceTests.Lease(LicenceTier.Licensed) };
        using var running = RunningLicenceTests.New(LaunchTier.Licensed, licence, new RunningLicenceTests.FakeClear());
        using var vm = RunningLicenceTests.Vm(licence, running);
        licence.Raise(RunningLicenceTests.Lease(LicenceTier.Trial, "seats-over-limit"));
        running.ObserveOutputWatermark("off");

        Assert.Equal("Licensed", vm.RunningTierValue);
        Assert.StartsWith("Trial", vm.TierLine, StringComparison.Ordinal);
        Assert.False(vm.WatermarkMismatch);

        var xaml = Source("Controls", "AccountSettingsPanel.xaml");
        foreach (var label in new[] { "RUNNING", "WATERMARK", "SAVED LICENCE" })
            Assert.Contains($"Text=\"{label}\" Style=\"{{StaticResource SettingsLabel}}\"", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("Text=\"LICENCE\"", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("RunningLine", xaml, StringComparison.Ordinal);
        Assert.DoesNotContain("WatermarkMismatchLine", xaml, StringComparison.Ordinal);
        Assert.Contains("Account.WatermarkMismatch", xaml, StringComparison.Ordinal); // the warning colour follows the fact
    }

    // ---- Should 5 and Nice 9: the primary takes focus on every state change; Esc is Quit; Quit ends the status row while signing in

    [Theory]
    [InlineData(SignInWindowStage.Checking, false, false, SignInPrimary.None)]
    [InlineData(SignInWindowStage.SignIn, false, false, SignInPrimary.None)] // getting a code: nothing to press yet
    [InlineData(SignInWindowStage.SignIn, false, true, SignInPrimary.OpenActivate)]
    [InlineData(SignInWindowStage.SignIn, true, false, SignInPrimary.GetNewCode)]
    [InlineData(SignInWindowStage.Trial, false, false, SignInPrimary.StartTrial)]
    [InlineData(SignInWindowStage.Error, false, false, SignInPrimary.Quit)]
    public void Each_state_focuses_its_primary(SignInWindowStage stage, bool canGetNewCode, bool canOpen, SignInPrimary primary) =>
        Assert.Equal(primary, SignInWindow.PrimaryFor(stage, canGetNewCode, canOpen));

    [Fact]
    public void Quit_is_in_the_status_row_while_signing_in_and_in_the_footer_otherwise()
    {
        var (vm, _, ui, _) = AppLaunchGateTests.SignIn(new LaunchDecision.SignIn("lease-expired"));
        vm.ShowChecking();
        Assert.False(vm.ShowQuit);
        Assert.False(vm.QuitInStatusRow);
        vm.BeginSignIn("lease-expired");
        Assert.False(vm.ShowQuit); // the footer row is gone: no dead row under the panel
        Assert.True(vm.QuitInStatusRow);
        vm.ShowError("COREVIDEO_PLATFORM_URL is set.");
        Assert.True(vm.ShowQuit);
        Assert.False(vm.QuitInStatusRow);
        _ = ui;
    }

    [Fact]
    public void Focus_and_escape_are_wired_on_the_ui_thread_after_load()
    {
        var code = Source("Views", "SignInWindow.xaml.cs");
        Assert.Contains("VirtualKey.Escape", code, StringComparison.Ordinal);
        // The focus is coalesced outside the property-change callback, on the window's own dispatcher, once loaded (0xc000027b).
        Assert.Matches(new Regex(@"DispatcherQueue\.TryEnqueue\(\s*Microsoft\.UI\.Dispatching\.DispatcherQueuePriority\.Low,\s*FocusPrimary\)"), code);
        Assert.Contains("if (!RootLayout.IsLoaded", code, StringComparison.Ordinal);

        // Tab reaches the primary (Open or Get a new code) before Copy code.
        var panel = Source("Controls", "DeviceSignInPanel.xaml");
        var open = TabIndex(panel, "OpenActivateHost");
        var newCode = TabIndex(panel, "GetNewCodeButton");
        var codeColumn = TabIndex(panel, "SignInCodeGrid");
        Assert.True(open < codeColumn && newCode < codeColumn, $"Open {open}, Get a new code {newCode}, code column {codeColumn}");
    }

    // ---- Should 6 and 7: Copy code's accessible name is its label; the code column and the QR plate are top-aligned ----------------

    [Fact]
    public void Copy_code_is_named_as_shown_and_the_code_and_qr_align_to_the_top()
    {
        var panel = Source("Controls", "DeviceSignInPanel.xaml");
        Assert.Contains("AutomationProperties.Name=\"Copy code\"", panel, StringComparison.Ordinal);
        Assert.DoesNotContain("Copy the sign-in code", panel, StringComparison.Ordinal);
        Assert.Matches(new Regex(@"x:Name=""SignInCodeColumn""[^>]*VerticalAlignment=""Top""", RegexOptions.Singleline), panel);
        Assert.Matches(new Regex(@"x:Name=""SignInQrCode""[^>]*VerticalAlignment=""Top""", RegexOptions.Singleline), panel);
        Assert.DoesNotContain("VerticalAlignment=\"Center\"\r\n                                   Payload", panel, StringComparison.Ordinal);
    }

    // ---- Nice 11: the Licence warning bar sits above the trial bar ---------------------------------------------------------------

    [Fact]
    public void Licence_warning_bar_is_above_the_trial_bar()
    {
        var studio = Source("Views", "StudioWorkspace.xaml");
        var warning = studio.IndexOf("x:Name=\"LicenceWarningBar\"", StringComparison.Ordinal);
        var trial = studio.IndexOf("x:Name=\"TrialWatermarkBar\"", StringComparison.Ordinal);
        Assert.True(warning > 0 && trial > 0 && warning < trial, $"LicenceWarningBar at {warning}, TrialWatermarkBar at {trial}");
    }

    private static int TabIndex(string xaml, string name)
    {
        var match = Regex.Match(xaml, $@"x:Name=""{name}""[^>]*?TabIndex=""(\d+)""", RegexOptions.Singleline);
        Assert.True(match.Success, $"{name} has no TabIndex");
        return int.Parse(match.Groups[1].Value, System.Globalization.CultureInfo.InvariantCulture);
    }

    private static string Source(params string[] relative)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine([directory.FullName, "native-shell", "CoreVideoPro.WinUI", .. relative]);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException(Path.Combine(relative));
    }
}
