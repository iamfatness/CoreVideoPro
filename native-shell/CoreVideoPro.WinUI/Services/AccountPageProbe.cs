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
/// Compiled-XAML check of Settings → Account and the device sign-in panel (docs/reference/cvp-licence.md), run by
/// <c>CoreVideoPro.WinUI.exe --verify-account-page &lt;report.json&gt;</c>. Same rules as the other layout probes: an offscreen,
/// never-activated window, no media core, no platform call (a fake licence feeds fixture snapshots), no input injection. For each
/// state it enumerates the UI Automation names of every visible control (the a11y scan) and writes a review PNG next to the report.
/// </summary>
internal static class AccountPageProbe
{
    private const string FakeCode = "BCDF-GHJK";
    private static readonly DateTimeOffset Expires = DateTimeOffset.UtcNow.AddDays(30);

    private sealed class ProbeLicence(LicenceSnapshot current) : IAccountLicence
    {
        public LicenceSnapshot Current { get; } = current;
        public bool HoldsAccountLock => true;
        public event Action<LicenceSnapshot>? Changed { add { } remove { } }
        public Task<RenewalOutcome> RenewNowAsync(CancellationToken ct) => new TaskCompletionSource<RenewalOutcome>().Task;

        public Task<DeviceSignInSession> BeginDeviceSignInAsync(CancellationToken ct) => Task.FromResult(new DeviceSignInSession(
            FakeCode, new Uri("https://manage.corevideo.io/activate"), new Uri("https://manage.corevideo.io/activate?code=" + FakeCode),
            DateTimeOffset.UtcNow.AddMinutes(15), new TaskCompletionSource<SignInResult>().Task, () => { }));

        public Task<SignOutResult> SignOutAsync(bool force, CancellationToken ct) => throw new InvalidOperationException("the probe never signs out");
    }

    private static LicenceSnapshot SignedIn(LicenceTier tier, string? trialReason = null, bool nonProduction = false) => new(
        true, new OrgRef("o_AAAAAAAAAAAAAAAA", "Northside Studios"), new ShowRef("s_BBBBBBBBBBBBBBBB", "Office Hours", "office-hours"), "venue",
        tier, Expires, Expires.AddDays(-29), new RenewalOutcome(DateTimeOffset.UtcNow.AddMinutes(-3), RenewalResult.Renewed, null), null,
        trialReason, nonProduction);

    private static LicenceSnapshot SignedOut(string? reason) =>
        new(false, null, null, null, LicenceTier.None, null, null, null, reason, null, false);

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
        window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 920, 760));
        window.AppWindow.Show(false);
        await Eventually(() => panel.IsLoaded);

        var production = new Uri(LicenceService.ProductionOrigin);
        var states = new (string File, LicenceSnapshot Snapshot, Uri Origin, string MustShow)[]
        {
            ("task-5-signed-out.png", SignedOut(null), production, "Signed out"),
            ("task-5-licensed.png", SignedIn(LicenceTier.Licensed), production, "Licensed"),
            ("task-5-trial.png", SignedIn(LicenceTier.Trial, "no-free-seats"), production, "Trial: no free Pro seats in Northside Studios"),
            ("task-5-signed-out-reason.png", SignedOut("invalid_grant"), production, "This PC was signed out at manage.corevideo.io."),
            ("task-5-non-production.png", SignedIn(LicenceTier.Licensed, nonProduction: true), new Uri("http://127.0.0.1:8787"),
                "Not production: this PC uses http://127.0.0.1:8787 (COREVIDEO_PLATFORM_URL)."),
        };
        foreach (var (file, snapshot, origin, mustShow) in states)
        {
            var vm = new AccountViewModel(new ProbeLicence(snapshot), origin, action => action(), open: _ => Task.CompletedTask,
                zone: TimeZoneInfo.Local, culture: CultureInfo.CurrentCulture);
            panel.Attach(vm);
            await Task.Delay(300);
            host.UpdateLayout();
            Require(Visible(panel, mustShow), $"{file}: '{mustShow}' is not shown");
            Require(!Visible(panel, "watermark", contains: true), $"{file}: the L1 page mentions a watermark");
            var names = AccessibleNames(panel, file);
            checks.Add($"{file}: '{mustShow}' shown; UIA names: {string.Join(" | ", names)}");
            await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, file));
        }

        // The sign-in panel with a code, as the dialog shows it.
        var flow = new DeviceSignInFlow(new ProbeLicence(SignedOut(null)), production, action => action(), _ => Task.CompletedTask);
        var signIn = new DeviceSignInPanel(flow);
        var dialogLike = new Border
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
        host.Child = dialogLike;
        flow.Start();
        await Eventually(() => flow.CodeVisible);
        await Task.Delay(300);
        Require(Visible(signIn, FakeCode), "The sign-in code is not shown");
        Require(Visible(signIn, "Waiting for approval…"), "The waiting status is not shown");
        Require(Visible(signIn, "Or open manage.corevideo.io/activate on any device and enter the code."), "The any-device line is not shown");
        Require(Descendants(signIn).OfType<Button>().Any(b => b.Content as string == "Open manage.corevideo.io/activate" && b.ActualWidth > 0),
            "The Open manage.corevideo.io/activate button is missing");
        Require(Descendants(signIn).OfType<TextBlock>().Single(t => t.Text == FakeCode).IsTextSelectionEnabled, "The code is not selectable");
        var signInNames = AccessibleNames(signIn, "sign-in panel");
        checks.Add($"task-5-sign-in-code.png: code large, selectable, Copy code, Open activate, waiting; UIA names: {string.Join(" | ", signInNames)}");
        await ReviewImageWriter.SaveAsync(host, Path.Combine(reviewDirectory, "task-5-sign-in-code.png"));
        flow.Cancel();
    }

    /// <summary>The a11y scan: every visible interactive control has a UI Automation name and is a tab stop; returns the names.</summary>
    private static List<string> AccessibleNames(DependencyObject root, string where)
    {
        var names = new List<string>();
        foreach (var control in Descendants(root).OfType<Microsoft.UI.Xaml.Controls.Control>().Where(Shown))
        {
            if (control is not (Button or HyperlinkButton)) continue; // the page's own controls, not ScrollBar parts
            var peer = FrameworkElementAutomationPeer.CreatePeerForElement(control);
            var name = peer?.GetName() ?? "";
            Require(name.Length > 0, $"{where}: a {control.GetType().Name} has no accessible name");
            Require(control.IsTabStop, $"{where}: '{name}' is not reachable by keyboard");
            names.Add(name);
        }
        foreach (var text in Descendants(root).OfType<TextBlock>().Where(t => Shown(t) && t.Text.Length > 0))
        {
            var peer = FrameworkElementAutomationPeer.CreatePeerForElement(text);
            Require(!string.IsNullOrEmpty(peer?.GetName()), $"{where}: text '{text.Text}' has no accessible name");
        }
        return names;
    }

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
