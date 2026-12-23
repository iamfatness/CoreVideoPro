using System.Globalization;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>Task 10 fix round 1 (attack review Minors 1-5 and the layout findings).</summary>
[Collection("PreferenceEnvironment")]
public sealed class SignInFixRoundTests
{
    private static readonly Uri Production = new(LicenceService.ProductionOrigin);

    // ---- Minor 1: a window closed while an unattended enrolment ran is Quit ------------------------------------------------------

    [Fact]
    public async Task Closing_the_checking_window_during_enrolment_quits()
    {
        using var restore = EnvironmentScope.Capture([AppLaunchHost.EnrolmentTokenVariable]);
        Environment.SetEnvironmentVariable(AppLaunchHost.EnrolmentTokenVariable, "cve_fix-round-token");
        var events = new List<string>();
        var screen = new FakeSignInScreen(events);
        var account = new FakeLaunchAccount(events)
        {
            CheckFirst = true, // the window opened on Checking your licence…
            Launch = () => new LaunchDecision.SignIn("lease-expired"),
            Enrol = _ =>
            {
                screen.CloseByPerson(); // the person closes it while the enrolment runs
                return new SignInResult(SignInStatus.SignedIn, null);
            },
        };
        account.AfterSignIn.Enqueue(new LaunchDecision.Start(new LaunchLicence(LaunchTier.Licensed, null)));
        var host = new AppLaunchHost(true, account, null, () => screen, line => events.Add("log: " + line), action => action());

        Assert.Null(await host.ResolveAsync(CancellationToken.None));
        Assert.Equal("log: licence: quit at sign-in", events[^1]);
    }

    // ---- Minor 2: a QR that cannot be drawn never takes the panel down ----------------------------------------------------------

    [Fact]
    public void A_failing_qr_encode_draws_nothing_and_logs_the_type_only()
    {
        var lines = new List<string>();
        foreach (var failure in new Exception[] { new InvalidOperationException("secret payload https://x/?code=WXYZ-2345"), new IndexOutOfRangeException("WXYZ"), new ArgumentException("WXYZ") })
        {
            Assert.Null(QrCodeView.TryEncode("https://manage.corevideo.io/activate?code=WXYZ-2345", _ => throw failure, lines.Add));
        }
        Assert.Equal(
            ["licence: QR code not drawn (InvalidOperationException)", "licence: QR code not drawn (IndexOutOfRangeException)", "licence: QR code not drawn (ArgumentException)"],
            lines);
        Assert.DoesNotContain(lines, l => l.Contains("WXYZ", StringComparison.Ordinal));

        var drawn = QrCodeView.TryEncode("https://manage.corevideo.io/activate?code=WXYZ-2345", QrCode.Encode, lines.Add);
        Assert.Equal(4, drawn!.Version);
        Assert.Null(QrCodeView.TryEncode("", QrCode.Encode, lines.Add));
    }

    // ---- Minor 3: the trial line follows the lease's trial reason ----------------------------------------------------------------

    [Theory]
    [InlineData("no-free-seats", "No free Pro seats in Studio One.")]
    [InlineData("seats-over-limit", "Seats over limit in Studio One.")]
    [InlineData(null, "No free Pro seats in Studio One.")]
    public async Task Trial_result_line_follows_the_trial_reason(string? reason, string line)
    {
        var (vm, ui) = SignedInTo(new LaunchDecision.Start(new LaunchLicence(LaunchTier.Trial, null)), reason);
        await Settle(ui);
        Assert.Equal(SignInWindowStage.Trial, vm.Stage);
        Assert.Equal(line, vm.TrialStatus);
        Assert.Equal("Outputs will be watermarked.", SignInViewModel.TrialConsequence);
    }

    // ---- Minor 5: Quit hides the window at once, like the X ----------------------------------------------------------------------

    [Fact]
    public async Task Quit_asks_the_window_to_hide_once_and_a_licence_does_not()
    {
        var (vm, ui) = SignedInTo(new LaunchDecision.Start(new LaunchLicence(LaunchTier.Trial, null)), "no-free-seats");
        await Settle(ui);
        var hides = 0;
        vm.Quitting += () => hides++;

        vm.QuitCommand.Execute(null);
        vm.QuitCommand.Execute(null);
        vm.WindowClosed();
        Assert.Equal(1, hides);
        Assert.Null(await vm.Result);

        var (trial, ui2) = SignedInTo(new LaunchDecision.Start(new LaunchLicence(LaunchTier.Trial, null)), "no-free-seats");
        await Settle(ui2);
        var trialHides = 0;
        trial.Quitting += () => trialHides++;
        trial.StartTrialCommand.Execute(null);
        Assert.NotNull(await trial.Result);
        Assert.Equal(0, trialHides); // the window stays until the Studio's window is up
    }

    // ---- Minor 4: activations while signing in, and the second instance's foreground right --------------------------------------

    [Fact]
    public void Activation_goes_to_the_studio_else_the_sign_in_window_else_nowhere()
    {
        Assert.Equal(ActivationTarget.Studio, AppActivationRouting.Route(hasStudio: true, studioShuttingDown: false, signInWindowUp: true));
        Assert.Equal(ActivationTarget.SignInWindow, AppActivationRouting.Route(hasStudio: false, studioShuttingDown: false, signInWindowUp: true));
        Assert.Equal(ActivationTarget.None, AppActivationRouting.Route(hasStudio: true, studioShuttingDown: true, signInWindowUp: false));
        Assert.Equal(ActivationTarget.None, AppActivationRouting.Route(hasStudio: false, studioShuttingDown: false, signInWindowUp: false));

        // App.xaml.cs brings the sign-in window forward (re-Activate) and logs it.
        var app = Source("App.xaml.cs");
        Assert.Contains("case ActivationTarget.SignInWindow:", app, StringComparison.Ordinal);
        Assert.Contains("activation: sign-in window brought to the front", app, StringComparison.Ordinal);
        Assert.Contains("signIn.BringToFront()", app, StringComparison.Ordinal);
        Assert.Contains("internal void BringToFront()", Source(Path.Combine("Views", "SignInWindow.xaml.cs")), StringComparison.Ordinal);
    }

    [Fact]
    public void Second_instance_lets_the_primary_take_the_foreground_before_redirecting()
    {
        var granted = new List<uint>();
        var lines = new List<string>();
        Assert.True(AppActivationCoordinator.AllowPrimaryForeground(4242, pid => { granted.Add(pid); return true; }, lines.Add));
        Assert.False(AppActivationCoordinator.AllowPrimaryForeground(4242, _ => false, lines.Add));
        Assert.False(AppActivationCoordinator.AllowPrimaryForeground(0, pid => { granted.Add(pid); return true; }, lines.Add));
        Assert.False(AppActivationCoordinator.AllowPrimaryForeground(4242, _ => throw new InvalidOperationException(), lines.Add));
        Assert.Equal([4242u], granted);
        Assert.Equal(["activation: the primary may take the foreground", "activation: could not let the primary take the foreground",
            "activation: could not let the primary take the foreground"], lines);

        var coordinator = Source(Path.Combine("Services", "AppActivationCoordinator.cs"));
        var allow = coordinator.IndexOf("AllowPrimaryForeground(_primary.ProcessId", StringComparison.Ordinal);
        Assert.True(allow > 0 && allow < coordinator.IndexOf("RedirectActivationToAsync", StringComparison.Ordinal),
            "AllowSetForegroundWindow must run before the activation is redirected");
    }

    // ---- Layout: sized to its content, at any DPI ---------------------------------------------------------------------------------

    [Theory]
    [InlineData(96u, 386.0, 640, 442)]
    [InlineData(144u, 386.0, 960, 663)]
    [InlineData(120u, 180.4, 800, 296)]
    public void Window_client_is_the_card_plus_its_margin_at_this_dpi(uint dpi, double cardHeight, int width, int height)
    {
        var size = SignInWindow.ClientSizeFor(cardHeight, dpi);
        Assert.Equal(width, size.Width);
        Assert.Equal(height, size.Height);
        Assert.Equal(28, SignInWindow.CardMargin);
        Assert.Equal(SignInWindow.WidthDip, SignInWindow.ClientSizeFor(cardHeight, 0).Width); // an unknown DPI is 100 %
    }

    // ---- Fix round 2: capped to the work area, kept on screen, never re-shown after Quit -----------------------------------------

    [Fact]
    public void Fitted_window_is_capped_to_the_work_area_and_kept_inside_it()
    {
        var work = new Windows.Graphics.RectInt32(0, 0, 1920, 1040);
        // Room to spare: the wanted size, the position kept.
        var (client, at) = SignInWindow.FitInWorkArea(new Windows.Graphics.SizeInt32(640, 492), 16, 39, new Windows.Graphics.PointInt32(632, 300), work, 16);
        Assert.Equal((640, 492), (client.Width, client.Height));
        Assert.Equal((632, 300), (at.X, at.Y));

        // Grown downward from a centred start past the bottom: moved up so the whole window is inside.
        (client, at) = SignInWindow.FitInWorkArea(new Windows.Graphics.SizeInt32(640, 492), 16, 39, new Windows.Graphics.PointInt32(632, 800), work, 16);
        Assert.Equal(1040 - 16 - (492 + 39), at.Y);

        // A small display (1024x600, 40 px taskbar): the client is capped to the work area minus the margin and the frame, so the
        // card scrolls; the window starts at the margin.
        var small = new Windows.Graphics.RectInt32(550, -600, 1024, 560);
        (client, at) = SignInWindow.FitInWorkArea(new Windows.Graphics.SizeInt32(640, 738), 16, 39, new Windows.Graphics.PointInt32(700, -500), small, 16);
        Assert.Equal(560 - 2 * 16 - 39, client.Height);
        Assert.Equal(640, client.Width);
        Assert.Equal(-600 + 16, at.Y);
        Assert.InRange(at.X, 550, 550 + 1024 - (640 + 16));

        // Off the left edge of a display: pulled back inside.
        (_, at) = SignInWindow.FitInWorkArea(new Windows.Graphics.SizeInt32(640, 300), 16, 39, new Windows.Graphics.PointInt32(-5000, 10), work, 16);
        Assert.Equal(16, at.X);
    }

    [Fact]
    public void A_window_hidden_by_quit_is_never_shown_again()
    {
        Assert.True(SignInWindow.MayBringToFront(quitting: false, closedForStudio: false));
        Assert.False(SignInWindow.MayBringToFront(quitting: true, closedForStudio: false));
        Assert.False(SignInWindow.MayBringToFront(quitting: false, closedForStudio: true));
        var window = Source(Path.Combine("Views", "SignInWindow.xaml.cs"));
        Assert.Contains("if (!MayBringToFront(_quitting, _allowClose)) return;", window, StringComparison.Ordinal);
        Assert.Equal(2, System.Text.RegularExpressions.Regex.Matches(window, @"_quitting = true;").Count); // Quit and the title bar's close
    }

    // ---- helpers ------------------------------------------------------------------------------------------------------------------

    private static (SignInViewModel Vm, QueueDispatcher Ui) SignedInTo(LaunchDecision after, string? trialReason)
    {
        var licence = new FakeAccountLicence
        {
            Current = new LicenceSnapshot(true, new OrgRef("o_AAAAAAAAAAAAAAAA", "Studio One"), null, "venue", LicenceTier.Trial, null, null, null, null,
                trialReason, false),
        };
        licence.SignIns.Enqueue(() => new DeviceSignInSession("WXYZ-2345", new Uri("https://manage.corevideo.io/activate"),
            new Uri("https://manage.corevideo.io/activate?code=WXYZ-2345"), DateTimeOffset.UtcNow.AddMinutes(15),
            Task.FromResult(new SignInResult(SignInStatus.SignedIn, null)), () => { }));
        var ui = new QueueDispatcher();
        var vm = new SignInViewModel(licence, Production, _ => Task.FromResult(after), ui.Post, _ => Task.CompletedTask, TimeZoneInfo.Utc,
            CultureInfo.InvariantCulture);
        vm.BeginSignIn("no-account");
        return (vm, ui);
    }

    private static async Task Settle(QueueDispatcher ui)
    {
        for (var i = 0; i < 50; i++)
        {
            await Task.Delay(10);
            ui.Pump();
        }
    }

    private static string Source(string relative)
    {
        for (var directory = new DirectoryInfo(AppContext.BaseDirectory); directory is not null; directory = directory.Parent)
        {
            var candidate = Path.Combine(directory.FullName, "native-shell", "CoreVideoPro.WinUI", relative);
            if (File.Exists(candidate)) return File.ReadAllText(candidate);
        }
        throw new FileNotFoundException(relative);
    }
}
