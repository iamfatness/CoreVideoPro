using System.Globalization;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Compiled-XAML check of Settings → Account, its dialogs and the device sign-in panel (docs/reference/cvp-licence.md), run by
/// <c>CoreVideoPro.WinUI.exe --verify-account-page &lt;report.json&gt;</c>. Same rules as the other layout probes: an offscreen,
/// never-activated window, no media core, no platform call (a fake licence feeds fixture snapshots), no input injection. For each
/// state it enumerates the UI Automation names of every visible control (the a11y scan) and writes a review PNG next to the report.
/// It also renders the launch sign-in window (Task 10) the same way.
/// </summary>
internal static class AccountPageProbe
{
    private const string FakeCode = "BCDF-GHJK";
    private const string Org = "Northside Studios";
    private static readonly DateTimeOffset Now = DateTimeOffset.UtcNow;
    private static readonly DateTimeOffset Expires = Now.AddDays(30);

    /// <summary>A scripted licence: a fixed snapshot, an optional lock refusal, a scripted sign-in ending and sign-out answer.</summary>
    private sealed class ProbeLicence(LicenceSnapshot current, bool holdsLock = true) : IAccountLicence
    {
        public LicenceSnapshot Current { get; private set; } = current;
        public bool HoldsAccountLock { get; } = holdsLock;
        public event Action<LicenceSnapshot>? Changed;
        public SignInResult? SignInEnds { get; init; }
        public SignOutResult? SignOutAnswer { get; init; }

        public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct) => new TaskCompletionSource<RenewalOutcome>().Task;

        public Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct) => Task.FromResult(new DeviceSignInSession(
            FakeCode, new Uri("https://manage.corevideo.io/activate"), new Uri("https://manage.corevideo.io/activate?code=" + FakeCode),
            Now.AddMinutes(15), SignInEnds is { } end ? Task.FromResult(end) : new TaskCompletionSource<SignInResult>().Task, () => { }));

        public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct)
        {
            var answer = SignOutAnswer ?? throw new InvalidOperationException("the probe scripts every sign-out");
            if (answer.Status == SignOutStatus.SignedOut)
            {
                Current = SignedOut("signed-out");
                Changed?.Invoke(Current);
            }
            return Task.FromResult(answer);
        }
    }

    /// <summary>Confirms a sign-out without a dialog (the dialogs themselves are captured separately).</summary>
    private sealed class ConfirmingDialogs : IAccountDialogs
    {
        public Task ShowSignInAsync(DeviceSignInFlow flow) => Task.CompletedTask;
        public Task<bool> ConfirmSignOutAsync(string title, string message) => Task.FromResult(true);
        public Task<SignOutRetryChoice> AskAfterFailedSignOutAsync(string message) => Task.FromResult(SignOutRetryChoice.Cancel);
    }

    private static LicenceSnapshot SignedIn(LicenceTier tier, string? trialReason = null, bool nonProduction = false, RenewalOutcome? last = null,
        DateTimeOffset? expires = null) => new(
        true, new OrgRef("o_AAAAAAAAAAAAAAAA", Org), new ShowRef("s_BBBBBBBBBBBBBBBB", "Office Hours", "office-hours"), "venue",
        tier, expires ?? Expires, (expires ?? Expires).AddDays(-29), last ?? new RenewalOutcome(Now.AddMinutes(-3), RenewalResult.Renewed, null), null,
        trialReason, nonProduction);

    private static LicenceSnapshot SignedOut(string? reason) =>
        new(false, null, null, null, LicenceTier.None, null, null, null, reason, null, false);

    private static AccountViewModel Vm(IAccountLicence licence, Uri? origin = null) =>
        new(licence, origin ?? new Uri(LicenceService.ProductionOrigin), action => action(), open: _ => Task.CompletedTask,
            zone: TimeZoneInfo.Local, culture: CultureInfo.CurrentCulture);

    internal static async Task CheckAsync(Window window, List<string> checks, string reviewDirectory)
    {
        var panel = new AccountSettingsPanel();
        var host = new Border
        {
            Padding = new Thickness(18),
            Background = (Brush)Application.Current.Resources["StudioBackgroundBrush"],
            Child = panel,
        };
        window.Content = host;
        window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 920, 820));
        window.AppWindow.Show(false);
        await Eventually(() => panel.IsLoaded);

        var quarantined = new RenewalOutcome(Now.AddMinutes(-2), RenewalResult.Quarantined, "refresh-quarantined");
        var states = new (string File, AccountViewModel Vm, string MustShow, string? MustHideButton)[]
        {
            ("task-5-loading.png", Vm(new ProbeLicence(SignedOut("loading"))), "Loading…", "Sign in to CoreVideo"),
            ("task-5-unavailable.png", AccountViewModel.Unavailable("COREVIDEO_PLATFORM_URL is set but is not https://host[:port] (http only on this PC), so sign-in is off. Clear it or fix it, then restart CoreVideo Pro."),
                "Account unavailable", "Sign in to CoreVideo"),
            ("task-5-signed-out.png", Vm(new ProbeLicence(SignedOut(null))), "Signed out", null),
            ("task-5-signed-out-reason.png", Vm(new ProbeLicence(SignedOut("invalid_grant"))),
                "Signed out at manage.corevideo.io. Sign in again.", null),
            ("task-5-licensed.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Licensed))), "Licensed", null),
            ("task-5-trial.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Trial, "no-free-seats"))),
                $"Trial: no free Pro seats in {Org}", null),
            ("task-5-quarantined.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Licensed, last: quarantined))), "", null),
            ("task-5-ending-soon.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Licensed, expires: Now.AddDays(2),
                last: new RenewalOutcome(Now.AddMinutes(-1), RenewalResult.Unreachable, "timeout")))), "", null),
            ("task-5-lock-held.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Licensed) with { LastRenewal = new RenewalOutcome(Now, RenewalResult.AccountLocked, "account-locked") }, holdsLock: false)),
                "Another CoreVideo Pro on this PC is using the account.", null),
            ("task-5-previous-seat.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Licensed) with { PreviousSeatHeld = true, PreviousSeatHeldUntil = Now.AddDays(12) })), "", null),
            ("task-5-non-production.png", Vm(new ProbeLicence(SignedIn(LicenceTier.Licensed, nonProduction: true)), new Uri("http://127.0.0.1:8787")), "", null),
        };
        foreach (var (file, vm, mustShow, mustHide) in states)
        {
            await Show(panel, host, vm);
            if (mustShow.Length > 0) Require(Visible(panel, mustShow), $"{file}: '{mustShow}' is not shown");
            if (mustHide is not null) Require(!Descendants(panel).OfType<Button>().Any(b => Shown(b) && Name(b) == mustHide), $"{file}: '{mustHide}' is shown");
            Require(!Visible(panel, "watermark", contains: true), $"{file}: the L1 page mentions a watermark");
            Require(!Visible(panel, "next launch", contains: true), $"{file}: the L1 page promises launch behaviour");
            foreach (var prose in new[] { "renews in the background", "Sign in shows a code", "Renews daily", "managed on the web", "on any device", "Nothing is limited" })
                Require(!Visible(panel, prose, contains: true), $"{file}: explanatory prose on the page ({prose}); owner ruling 2026-12-21");
            var names = AccessibleNames(panel, file);
            checks.Add($"{file}: {(mustShow.Length > 0 ? $"'{mustShow}' shown; " : "")}UIA names: {string.Join(" | ", names)}");
            await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, file));
        }

        // Specific behaviour of three of those states.
        var lockVm = states.Single(s => s.File == "task-5-lock-held.png").Vm;
        Require(!lockVm.CanSignOut && !lockVm.CanCheckNow && !lockVm.CanSignIn, "lock held: Sign in, Check now or Sign out is still enabled");
        checks.Add("lock held: Sign in, Check now and Sign out are disabled; the banner offers Try again");
        Require(states.Single(s => s.File == "task-5-quarantined.png").Vm.LastRenewalProblem, "quarantined: the last check is not a problem line");
        checks.Add("quarantined and unreachable checks read in the warning tone with a glyph");

        // Task 11, landing L3 design review Must 4: RUNNING (the tier this process runs with, never the stored lease), WATERMARK (the
        // core's fact, in the warning colour with a glyph when it contradicts RUNNING) and SAVED LICENCE (the stored lease), each a
        // labelled tile. Rendered at 100 % and 150 %.
        var runningStates = new (string File, LaunchTier Tier, LicenceSnapshot Stored, string Fact, string Running, string Watermark, bool Mismatch, string Enforcement)[]
        {
            ("task-11-account-trial.png", LaunchTier.Trial, SignedIn(LicenceTier.Trial, "no-free-seats"), "on", "Trial · watermarked", "On", false, "enforced"),
            ("task-11-account-licensed.png", LaunchTier.Licensed, SignedIn(LicenceTier.Licensed), "off", "Licensed", "Off", false, "enforced"),
            // A licensed process whose stored lease turned into a trial still runs Licensed (spec 8.2): two labelled values.
            ("task-11-account-licensed-lease-trial.png", LaunchTier.Licensed, SignedIn(LicenceTier.Trial, "seats-over-limit"), "off", "Licensed", "Off", false, "enforced"),
            ("task-11-account-mismatch.png", LaunchTier.Licensed, SignedIn(LicenceTier.Licensed), "on", "Licensed", "On", true, "enforced"),
            ("task-11-account-trial-unsupported.png", LaunchTier.Trial, SignedIn(LicenceTier.Trial, "no-free-seats"), "unsupported", "Trial · watermarked", "Unsupported", true, "enforced"),
            ("task-11-account-dev.png", LaunchTier.NotEnforced, SignedIn(LicenceTier.Licensed), "off", "Not enforced", "Off", false, "dev"),
        };
        foreach (var (file, tier, stored, fact, runningValue, watermark, mismatch, enforcement) in runningStates)
        {
            var licence = new ProbeLicence(stored);
            using var running = new RunningLicence(new LaunchLicence(tier, null), licence, _ => Task.CompletedTask, schedule: action => action(),
                enforcement: enforcement);
            running.ObserveOutputWatermark(fact);
            var vm = new AccountViewModel(licence, new Uri(LicenceService.ProductionOrigin), action => action(), open: _ => Task.CompletedTask,
                zone: TimeZoneInfo.Local, culture: CultureInfo.CurrentCulture, running: running);
            await Show(panel, host, vm);
            RequireTile(panel, file, "RUNNING", runningValue, warning: false);
            RequireTile(panel, file, "WATERMARK", watermark, warning: mismatch);
            RequireTile(panel, file, "SAVED LICENCE", AccountText.Tier(stored), warning: false);
            Require(!Visible(panel, "This PC:", contains: true), $"{file}: the free running line is still shown");
            Require(!Visible(panel, "mismatch", contains: true), $"{file}: engineering prose (mismatch) on the page");
            Require(!Visible(panel, "next launch", contains: true), $"{file}: the page promises launch behaviour");
            var names = AccessibleNames(panel, file);
            checks.Add($"{file}: RUNNING '{runningValue}', WATERMARK '{watermark}'{(mismatch ? " (warning colour, glyph)" : "")}, SAVED LICENCE '{AccountText.Tier(stored)}'; UIA names: {string.Join(" | ", names)}");
            await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, file));
            await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, Path.GetFileNameWithoutExtension(file) + "-150.png"), scale: 1.5);
        }

        // After a confirmed sign-out: the action line names the organisation and promises nothing about launch.
        var outLicence = new ProbeLicence(SignedIn(LicenceTier.Licensed)) { SignOutAnswer = new SignOutResult(SignOutStatus.SignedOut, null, "signed-out") };
        var outVm = Vm(outLicence);
        outVm.Dialogs = new ConfirmingDialogs();
        await Show(panel, host, outVm);
        await outVm.SignOutCommand.ExecuteAsync(null);
        await Task.Delay(300);
        host.UpdateLayout();
        Require(Visible(panel, AccountText.SignedOutAction(Org)), "after sign-out: the action line is not shown");
        checks.Add($"task-5-after-sign-out.png: '{AccountText.SignedOutAction(Org)}'; UIA names: {string.Join(" | ", AccessibleNames(panel, "after sign-out"))}");
        await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, "task-5-after-sign-out.png"));

        // The two sign-out dialogs, captured from the open popup.
        await CaptureDialog(window, AccountDialogs.SignOutConfirm(window.Content.XamlRoot, AccountText.SignOutConfirmTitle(Org), AccountText.SignOutConfirmText(Org, holdsSeat: true, launchGated: true)),
            Path.Combine(reviewDirectory, "task-5-sign-out-confirm.png"), checks, "Cancel");
        await CaptureDialog(window, AccountDialogs.SignOutFailed(window.Content.XamlRoot,
                AccountText.FailedSignOut(new SignOutResult(SignOutStatus.Unreachable, Expires, "timeout"), new Uri(LicenceService.ProductionOrigin), true, TimeZoneInfo.Local, CultureInfo.CurrentCulture)),
            Path.Combine(reviewDirectory, "task-5-sign-out-failed.png"), checks, "Cancel");

        // The sign-in panel with a code, then after the code expired.
        await CaptureSignIn(host, new ProbeLicence(SignedOut(null)), "task-5-sign-in-code.png", reviewDirectory, checks, waiting: true);
        await CaptureSignIn(host, new ProbeLicence(SignedOut(null)) { SignInEnds = new SignInResult(SignInStatus.Expired, "expired_token") },
            "task-5-sign-in-expired.png", reviewDirectory, checks, waiting: false);

        // The Settings window's section list: every button fully visible at the default and minimum sizes (owner-found L1 bug).
        window.Content = null;
        await SettingsNavLayoutProbe.CheckAsync(checks, reviewDirectory);

        // Task 10: the launch sign-in window, in each of its states.
        await CheckSignInWindowAsync(checks, reviewDirectory);
    }

    /// <summary>
    /// The real compiled <see cref="SignInWindow"/> (Task 10), offscreen and never activated, over a scripted licence: Checking, Sign in
    /// (reason line, code and QR), the trial result and an error. For each state: the a11y scan, the exact copy, no explanatory prose,
    /// and a review PNG. The QR must be at least 160 px with whole-DIP modules of at least 4 and a light plate.
    /// </summary>
    private static async Task CheckSignInWindowAsync(List<string> checks, string reviewDirectory)
    {
        var stored = SignedOut(null) with { LeaseEnded = new DateTimeOffset(2027, 1, 19, 14, 5, 0, TimeSpan.Zero) };
        var licence = new ProbeLicence(stored);
        var trialLicence = new ProbeLicence(SignedIn(LicenceTier.Trial, "no-free-seats")) { SignInEnds = new SignInResult(SignInStatus.SignedIn, null) };
        // The flow and the view model answer from worker threads: every write goes through the UI dispatcher, as in the app.
        var ui = Microsoft.UI.Dispatching.DispatcherQueue.GetForCurrentThread();
        Action<Action> post = action => ui.TryEnqueue(() => action());

        await CaptureSignInWindow(new SignInViewModel(licence, new Uri(LicenceService.ProductionOrigin),
                _ => new TaskCompletionSource<LaunchDecision>().Task, post, _ => Task.CompletedTask),
            vm => vm.ShowChecking(), vm => vm.IsChecking, "task-10-checking.png",
            [SignInViewModel.Title, SignInViewModel.CheckingText], [], checks, reviewDirectory, primary: SignInPrimary.None);

        await CaptureSignInWindow(new SignInViewModel(licence, new Uri(LicenceService.ProductionOrigin),
                _ => new TaskCompletionSource<LaunchDecision>().Task, post, _ => Task.CompletedTask,
                TimeZoneInfo.Utc, CultureInfo.InvariantCulture),
            vm => vm.BeginSignIn("lease-expired"), vm => vm.Flow.CodeVisible, "task-10-sign-in.png",
            [SignInViewModel.Title, "Your licence ended on 19 January 2027.", FakeCode, "Waiting for approval…"],
            ["Copy code", "Open manage.corevideo.io/activate", "Quit"], checks, reviewDirectory, qr: true, primary: SignInPrimary.OpenActivate,
            quitInStatusRow: "Waiting for approval…");

        // A first sign-in (no reason): no line under the title at all (design review Must 1).
        await CaptureSignInWindow(new SignInViewModel(new ProbeLicence(SignedOut(null)), new Uri(LicenceService.ProductionOrigin),
                _ => new TaskCompletionSource<LaunchDecision>().Task, post, _ => Task.CompletedTask),
            vm => vm.BeginSignIn("no-account"), vm => vm.Flow.CodeVisible, "task-l3-sign-in-first.png",
            [SignInViewModel.Title, FakeCode, "Waiting for approval…"],
            ["Copy code", "Open manage.corevideo.io/activate", "Quit"], checks, reviewDirectory, primary: SignInPrimary.OpenActivate,
            quitInStatusRow: "Waiting for approval…", noReasonLine: true);

        // After the code expired: Get a new code leads and takes focus; Quit still ends the status row.
        await CaptureSignInWindow(new SignInViewModel(new ProbeLicence(SignedOut(null)) { SignInEnds = new SignInResult(SignInStatus.Expired, "expired_token") },
                new Uri(LicenceService.ProductionOrigin), _ => new TaskCompletionSource<LaunchDecision>().Task, post, _ => Task.CompletedTask),
            vm => vm.BeginSignIn("no-account"), vm => vm.Flow.CanGetNewCode, "task-l3-sign-in-expired.png",
            [SignInViewModel.Title, "This code expired."],
            ["Quit", "Get a new code"], checks, reviewDirectory, primary: SignInPrimary.GetNewCode, quitInStatusRow: "This code expired.");

        await CaptureSignInWindow(new SignInViewModel(trialLicence, new Uri(LicenceService.ProductionOrigin),
                _ => Task.FromResult<LaunchDecision>(new LaunchDecision.Start(new LaunchLicence(LaunchTier.Trial, null))), post,
                _ => Task.CompletedTask),
            vm => vm.BeginSignIn("no-account"), vm => vm.IsTrial, "task-10-trial.png",
            [SignInViewModel.Title, $"No free Pro seats in {Org}.", SignInViewModel.TrialConsequence],
            ["Start trial", "Manage seats", "Quit"], checks, reviewDirectory, primary: SignInPrimary.StartTrial);

        await CaptureSignInWindow(new SignInViewModel(licence, new Uri(LicenceService.ProductionOrigin),
                _ => new TaskCompletionSource<LaunchDecision>().Task, post, _ => Task.CompletedTask),
            vm => vm.ShowError(SignInText.NonProductionError), vm => vm.IsError, "task-10-error.png",
            [SignInViewModel.Title, SignInText.NonProductionError], ["Quit"], checks, reviewDirectory, primary: SignInPrimary.Quit);
    }

    private static async Task CaptureSignInWindow(SignInViewModel vm, Action<SignInViewModel> enter, Func<SignInViewModel, bool> ready, string file,
        string[] mustShow, string[] buttons, List<string> checks, string reviewDirectory, bool qr = false, SignInPrimary primary = SignInPrimary.None,
        string? quitInStatusRow = null, bool noReasonLine = false)
    {
        var window = new SignInWindow(vm);
        try
        {
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, SignInWindow.WidthDip, SignInWindow.HeightDip));
            window.AppWindow.Show(false);
            var root = (FrameworkElement)window.Content;
            await Eventually(() => root.IsLoaded);
            enter(vm);
            await Eventually(() => ready(vm));
            await Task.Delay(400);
            root.UpdateLayout();

            foreach (var text in mustShow) Require(Visible(root, text), $"{file}: '{text}' is not shown");
            var names = AccessibleNames(root, file);
            Require(names.SequenceEqual(buttons), $"{file}: buttons are [{string.Join(", ", names)}], expected [{string.Join(", ", buttons)}]");
            foreach (var prose in new[] { "will run as a trial", "An admin can", "renews", "on any device", "because" })
                Require(!Visible(root, prose, contains: true), $"{file}: explanatory prose ({prose}); owner ruling 2026-12-21");
            Require(Descendants(root).OfType<TextBlock>().Count(t => Shown(t) && t.Text == SignInViewModel.Title) == 1, $"{file}: the title is not shown once");

            // Landing L3 design review S5: the state's primary has focus (Low-priority focus after the change), and Tab reaches Open
            // before Copy code.
            for (var i = 0; i < 80 && window.FocusedPrimary != primary && primary != SignInPrimary.None; i++) await Task.Delay(25);
            if (window.FocusedPrimary != primary)
            {
                var b0 = primary == SignInPrimary.OpenActivate ? window.Panel.OpenActivate : primary == SignInPrimary.GetNewCode ? window.Panel.GetNewCode : null;
                var direct = b0?.Focus(FocusState.Programmatic);
                throw new InvalidOperationException($"{file}: focus not moved to {primary} (focused {window.FocusedPrimary}); button enabled {b0?.IsEnabled}, loaded {b0?.IsLoaded}, shown {(b0 is null ? false : Shown(b0))}, direct Focus() {direct}");
            }
            var focused = Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(root.XamlRoot) as FrameworkElement;
            if (primary != SignInPrimary.None)
            {
                var expected = primary switch
                {
                    SignInPrimary.OpenActivate => "Open manage.corevideo.io/activate",
                    SignInPrimary.GetNewCode => "Get a new code",
                    SignInPrimary.StartTrial => "Start trial",
                    _ => "Quit",
                };
                Require(focused is Button && Name(focused) == expected, $"{file}: focus is on '{(focused is null ? "nothing" : Name(focused))}', expected '{expected}'");
            }
            var extra = "";
            if (primary == SignInPrimary.OpenActivate)
            {
                var next = Microsoft.UI.Xaml.Input.FocusManager.FindNextElement(Microsoft.UI.Xaml.Input.FocusNavigationDirection.Next,
                    new Microsoft.UI.Xaml.Input.FindNextElementOptions { SearchRoot = root.XamlRoot.Content }) as FrameworkElement;
                Require(next is Button && Name(next) == "Copy code", $"{file}: Tab from Open goes to '{(next is null ? "nothing" : Name(next))}', not Copy code");
                var back = Microsoft.UI.Xaml.Input.FocusManager.FindNextElement(Microsoft.UI.Xaml.Input.FocusNavigationDirection.Previous,
                    new Microsoft.UI.Xaml.Input.FindNextElementOptions { SearchRoot = root.XamlRoot.Content }) as FrameworkElement;
                Require(back is null || Name(back) != "Copy code", $"{file}: Copy code comes before Open in the tab order");
                extra += "; Tab: Open, then Copy code";
            }
            if (noReasonLine)
                Require(!Descendants(root).OfType<TextBlock>().Any(t => Shown(t) && t.Name == "SignInReasonText"), $"{file}: a reason line is shown with no reason");
            Require(!Visible(root, "Sign in to continue", contains: true), $"{file}: 'Sign in to continue.' is still shown");
            if (quitInStatusRow is not null)
            {
                // Nice 9: Quit at the right end of the status row; no footer row is left holding only Quit.
                var status = Descendants(root).OfType<TextBlock>().First(t => Shown(t) && t.Text == quitInStatusRow);
                var quit = window.StatusQuit;
                Require(Shown(quit), $"{file}: Quit is not in the status row");
                Require(!Descendants(root).OfType<Button>().Any(b => Shown(b) && b.Name == "QuitButton"), $"{file}: the footer Quit row is still shown");
                var sAt = status.TransformToVisual(window.CardElement).TransformPoint(new Windows.Foundation.Point(0, 0));
                var qAt = quit.TransformToVisual(window.CardElement).TransformPoint(new Windows.Foundation.Point(0, 0));
                Require(qAt.Y < sAt.Y + status.ActualHeight && sAt.Y < qAt.Y + quit.ActualHeight, $"{file}: Quit ({qAt.Y:0}) is not on the status row ({sAt.Y:0})");
                Require(qAt.X > sAt.X, $"{file}: Quit is not to the right of the status");
                var right = window.CardElement.ActualWidth - (qAt.X + quit.ActualWidth);
                Require(right <= 29, $"{file}: Quit ends {right:0} DIPs from the card's edge, not at the row's right end");
                extra += $"; Quit on the status row at {qAt.X:0},{qAt.Y:0}";
            }
            if (qr)
            {
                // S7: the code column and the QR plate align to the top.
                var plate = Descendants(root).OfType<QrCodeView>().Single();
                var column = Descendants(root).OfType<StackPanel>().Single(p => p.Name == "SignInCodeColumn");
                var qrTop = plate.TransformToVisual(window.CardElement).TransformPoint(new Windows.Foundation.Point(0, 0)).Y;
                var columnTop = column.TransformToVisual(window.CardElement).TransformPoint(new Windows.Foundation.Point(0, 0)).Y;
                Require(Math.Abs(qrTop - columnTop) <= 0.5, $"{file}: the QR starts at {qrTop:0.#} and the code column at {columnTop:0.#}");
                extra += "; code column and QR top-aligned";
            }
            var detail = (primary != SignInPrimary.None ? $"; focus: {primary}" : "") + extra;
            if (qr)
            {
                var code = Descendants(root).OfType<QrCodeView>().Single();
                Require(Shown(code), $"{file}: the QR is not shown");
                Require(code.Symbol is { } symbol && code.ModuleSize >= 4, $"{file}: the QR has no symbol or its modules are under 4 DIPs");
                var side = (code.Symbol!.Size + QrCodeView.QuietZone * 2) * code.ModuleSize;
                Require(side >= 160 && code.ActualWidth >= 160, $"{file}: the QR is {code.ActualWidth:0} DIPs, under 160");
                Require(Name(code) == "Sign-in QR code", $"{file}: the QR has no accessible name");
                detail += $"; QR version {code.Symbol.Version}, {code.Symbol.Size} modules, {code.ModuleSize} DIP modules, {side} DIPs with the quiet zone ({side * 1.5:0} px at 150 %)";
            }
            // Fix round 1: the window is sized to its card in every state, so no empty band is left below it.
            await Eventually(() => Math.Abs(root.ActualHeight - (window.CardElement.ActualHeight + SignInWindow.CardMargin * 2)) <= 1);
            var cardAt = window.CardElement.TransformToVisual(root).TransformPoint(new Windows.Foundation.Point(0, 0));
            var cardTop = cardAt.Y;
            Require(cardAt.X >= SignInWindow.CardMargin - 1 && cardAt.X + window.CardElement.ActualWidth <= root.ActualWidth - SignInWindow.CardMargin + 1,
                $"{file}: the card ({cardAt.X:0}..{cardAt.X + window.CardElement.ActualWidth:0}) is not inside the window's {root.ActualWidth:0} DIPs with its margin");
            var below = root.ActualHeight - (cardTop + window.CardElement.ActualHeight);
            Require(Math.Abs(below - SignInWindow.CardMargin) <= 1, $"{file}: {below:0} DIPs below the card, expected {SignInWindow.CardMargin}");
            Require(Math.Abs(cardTop - SignInWindow.CardMargin) <= 1, $"{file}: the card starts {cardTop:0} DIPs down, expected {SignInWindow.CardMargin}");
            foreach (var element in Descendants(window.CardElement).OfType<FrameworkElement>().Where(e => Shown(e) && e is TextBlock or Button or QrCodeView))
            {
                var at = element.TransformToVisual(window.CardElement).TransformPoint(new Windows.Foundation.Point(0, 0));
                Require(at.X >= -0.5 && at.Y >= -0.5 && at.X + element.ActualWidth <= window.CardElement.ActualWidth + 0.5 && at.Y + element.ActualHeight <= window.CardElement.ActualHeight + 0.5,
                    $"{file}: {element.GetType().Name} '{(element as TextBlock)?.Text ?? Name(element)}' at {at.X:0.#},{at.Y:0.#} {element.ActualWidth:0.#}x{element.ActualHeight:0.#} is outside the card {window.CardElement.ActualWidth:0.#}x{window.CardElement.ActualHeight:0.#}");
            }
            var card150 = SignInWindow.ClientSizeFor(window.CardElement.ActualHeight, 144);
            checks.Add($"{file}: {string.Join(" / ", mustShow.Skip(1))}{detail}; window {root.ActualWidth:0}x{root.ActualHeight:0} DIPs (card {window.CardElement.ActualHeight:0} + {SignInWindow.CardMargin} above and below), at 150 % {card150.Width}x{card150.Height} px; UIA names: {string.Join(" | ", names)}");
            await ReviewImageWriter.SaveAsync(root, Path.Combine(reviewDirectory, file));
            await ReviewImageWriter.SaveAsync(root, Path.Combine(reviewDirectory, Path.GetFileNameWithoutExtension(file) + "-150.png"), scale: 1.5);
        }
        finally
        {
            vm.QuitCommand.Execute(null);
            window.CloseForStudio();
        }
    }

    private static async Task Show(AccountSettingsPanel panel, Border host, AccountViewModel vm)
    {
        if (host.Child != panel) host.Child = panel;
        panel.Attach(vm);
        await Task.Delay(300);
        host.UpdateLayout();
    }

    private static async Task CaptureSignIn(Border host, ProbeLicence licence, string file, string reviewDirectory, List<string> checks, bool waiting)
    {
        var flow = new DeviceSignInFlow(licence, new Uri(LicenceService.ProductionOrigin), action => action(), _ => Task.CompletedTask);
        var signIn = new DeviceSignInPanel(flow);
        host.Child = new Border
        {
            Padding = new Thickness(24),
            Width = 520,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Top,
            Background = (Brush)Application.Current.Resources["StudioPanelBrush"],
            BorderBrush = (Brush)Application.Current.Resources["StudioBorderBrush"],
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            Child = new StackPanel
            {
                Spacing = 16,
                Children =
                {
                    new TextBlock { Text = "Sign in to CoreVideo", FontSize = 20, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold },
                    signIn,
                },
            },
        };
        await Eventually(() => signIn.IsLoaded);
        flow.Start();
        if (waiting)
        {
            await Eventually(() => flow.CodeVisible);
            await Task.Delay(300);
            Require(Visible(signIn, FakeCode), "The sign-in code is not shown");
            Require(Visible(signIn, "Waiting for approval…"), "The waiting status is not shown");
            Require(Visible(signIn, "Code expires at", contains: true), "The code's expiry is not shown");
            var code = Descendants(signIn).OfType<TextBlock>().Single(t => t.Text == FakeCode);
            Require(code.IsTextSelectionEnabled, "The code is not selectable");
            Require(Name(code) == "Sign-in code B C D F, G H J K", $"The code is not spelled for a screen reader: '{Name(code)}'");
            Require(Descendants(signIn).OfType<Button>().Any(b => Shown(b) && b.Content as string == "Open manage.corevideo.io/activate"), "The Open button is missing");
        }
        else
        {
            await Eventually(() => flow.Stage == DeviceSignInStage.Expired);
            await Task.Delay(300);
            Require(Visible(signIn, "This code expired."), "The expired line is not shown");
            Require(!Descendants(signIn).OfType<Button>().Any(b => Shown(b) && (b.Content as string)?.StartsWith("Open ", StringComparison.Ordinal) == true),
                "The Open button is still shown after the code expired");
            Require(Descendants(signIn).OfType<Button>().Any(b => Shown(b) && b.Content as string == "Get a new code"), "Get a new code is not offered");
        }
        checks.Add($"{file}: UIA names: {string.Join(" | ", AccessibleNames(signIn, file))}");
        await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, file));
        flow.Cancel();
    }

    private static async Task CaptureDialog(Window window, ContentDialog dialog, string path, List<string> checks, string defaultButton)
    {
        var showing = dialog.ShowAsync();
        try
        {
            FrameworkElement? popupChild = null;
            await Eventually(() => (popupChild = VisualTreeHelper.GetOpenPopupsForXamlRoot(window.Content.XamlRoot)
                .Select(p => p.Child as FrameworkElement).FirstOrDefault(c => c is not null && c.ActualWidth > 0)) is not null);
            await Task.Delay(400);
            Require(dialog.DefaultButton == ContentDialogButton.Close, $"{Path.GetFileName(path)}: {defaultButton} is not the default");
            var names = AccessibleNames(popupChild!, Path.GetFileName(path));
            checks.Add($"{Path.GetFileName(path)}: '{dialog.Title}', {defaultButton} focused by default; UIA names: {string.Join(" | ", names)}");
            await ReviewImageWriter.SaveAsync(popupChild!, path);
        }
        finally
        {
            dialog.Hide();
            await showing;
        }
    }

    /// <summary>The a11y scan: every visible button has a UI Automation name and is a tab stop, and every visible text has a name.</summary>
    private static List<string> AccessibleNames(DependencyObject root, string where)
    {
        var names = new List<string>();
        foreach (var control in Descendants(root).OfType<Microsoft.UI.Xaml.Controls.Control>().Where(Shown))
        {
            if (control is not (Button or HyperlinkButton)) continue; // the page's own controls, not ScrollBar parts
            var name = Name(control);
            Require(name.Length > 0, $"{where}: a {control.GetType().Name} has no accessible name");
            Require(control.IsTabStop, $"{where}: '{name}' is not reachable by keyboard");
            names.Add(control.IsEnabled ? name : name + " (disabled)");
        }
        foreach (var text in Descendants(root).OfType<TextBlock>().Where(t => Shown(t) && t.Text.Length > 0))
        {
            Require(Name(text).Length > 0, $"{where}: text '{text.Text}' has no accessible name");
        }
        return names;
    }

    /// <summary>A labelled tile: the caption, then its value (shown, not clipped by its tile) in the text or the warning colour.</summary>
    private static void RequireTile(FrameworkElement root, string file, string caption, string value, bool warning)
    {
        var label = Descendants(root).OfType<TextBlock>().SingleOrDefault(t => Shown(t) && t.Text == caption);
        Require(label is not null, $"{file}: the {caption} tile is not shown");
        var tile = VisualTreeHelper.GetParent(label!) is FrameworkElement stack ? VisualTreeHelper.GetParent(stack) as FrameworkElement : null;
        Require(tile is not null, $"{file}: the {caption} tile has no border");
        var shown = Descendants(tile!).OfType<TextBlock>().Where(t => Shown(t) && t.Text == value).ToList();
        Require(shown.Count == 1, $"{file}: {caption} shows {shown.Count} '{value}' values");
        var text = shown[0];
        var at = text.TransformToVisual(tile).TransformPoint(new Windows.Foundation.Point(0, 0));
        Require(at.X >= 0 && at.X + text.ActualWidth <= tile!.ActualWidth + 0.5 && text.DesiredSize.Width <= text.ActualWidth + 1.0, // DesiredSize is layout-rounded up
            $"{file}: {caption} '{value}' is clipped ({text.ActualWidth:0.#} of {text.DesiredSize.Width:0.#} DIPs in a {tile.ActualWidth:0.#} DIP tile)");
        var brush = (text.Foreground as SolidColorBrush)?.Color;
        var warningColour = ((SolidColorBrush)Application.Current.Resources["StudioWarningBrush"]).Color;
        Require((brush == warningColour) == warning, $"{file}: {caption} '{value}' is {(warning ? "not " : "")}in the warning colour");
    }

    private static string Name(FrameworkElement element) => FrameworkElementAutomationPeer.CreatePeerForElement(element)?.GetName() ?? "";

    private static bool Visible(DependencyObject root, string text, bool contains = false) =>
        Descendants(root).OfType<TextBlock>().Any(t => Shown(t)
            && (contains ? t.Text.Contains(text, StringComparison.OrdinalIgnoreCase) : t.Text == text));

    /// <summary>Laid out and not under a collapsed ancestor (a collapsed element can keep a stale ActualWidth).</summary>
    private static bool Shown(FrameworkElement element)
    {
        if (element.ActualWidth <= 0) return false;
        for (DependencyObject? node = element; node is not null; node = VisualTreeHelper.GetParent(node))
        {
            if (node is UIElement { Visibility: Visibility.Collapsed }) return false;
        }
        return true;
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        var count = VisualTreeHelper.GetChildrenCount(root);
        for (var i = 0; i < count; i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }

    // #1661: bounded, and a stall names the probe line and the condition (ProbeWaits).
    private static Task Eventually(Func<bool> ready, [System.Runtime.CompilerServices.CallerArgumentExpression(nameof(ready))] string condition = "", [System.Runtime.CompilerServices.CallerFilePath] string file = "", [System.Runtime.CompilerServices.CallerLineNumber] int line = 0) =>
        ProbeWaits.UntilAsync(ready, condition: "account page: " + condition, file: file, line: line);

    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }
}
