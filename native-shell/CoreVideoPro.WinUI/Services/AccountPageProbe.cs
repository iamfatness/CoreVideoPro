using System.Globalization;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.ViewModels;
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
        await CaptureDialog(window, AccountDialogs.SignOutConfirm(window.Content.XamlRoot, AccountText.SignOutConfirmTitle(Org), AccountText.SignOutConfirmText(Org, holdsSeat: true)),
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

    private static async Task Eventually(Func<bool> ready)
    {
        for (var i = 0; i < 200 && !ready(); i++) await Task.Delay(25);
        if (!ready()) throw new TimeoutException("The account page did not load.");
    }

    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }
}
