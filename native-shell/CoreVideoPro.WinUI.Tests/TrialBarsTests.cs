using System.ComponentModel;
using System.Globalization;
using System.Xml.Linq;
using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// Platform phase 2, Task 11: the Studio's trial bar and licence warning bar (and the Account page's running line). The view model
/// changes them only through the UI dispatcher and only when a line changed (0xc000027b rules); the copy is the owner's, exactly.
/// </summary>
public sealed class TrialBarsTests
{
    private static readonly string[] BarProperties =
    [
        nameof(AccountViewModel.TrialBarVisible), nameof(AccountViewModel.LicenceWarningVisible), nameof(AccountViewModel.LicenceWarningText),
        nameof(AccountViewModel.RunningTierValue), nameof(AccountViewModel.WatermarkValue), nameof(AccountViewModel.WatermarkMismatch),
        nameof(AccountViewModel.WatermarkFact),
    ];

    [Fact]
    public void Bars_update_only_on_ui_thread_and_only_on_change()
    {
        var licence = new FakeAccountLicence { Current = RunningLicenceTests.Lease(LicenceTier.Trial, "no-free-seats") };
        var clear = new RunningLicenceTests.FakeClear();
        // The running licence evaluates on the thread pool in the app; here it runs inline on whichever worker raises.
        var running = RunningLicenceTests.New(LaunchTier.Trial, licence, clear);
        var ui = new QueueDispatcher();
        var uiThread = Environment.CurrentManagedThreadId;
        var vm = RunningLicenceTests.Vm(licence, running, ui.Post);
        Assert.True(vm.TrialBarVisible); // the constructor composes on the UI thread

        var changedOn = new List<(string Name, int Thread)>();
        vm.PropertyChanged += (_, e) =>
        {
            if (BarProperties.Contains(e.PropertyName)) changedOn.Add((e.PropertyName!, Environment.CurrentManagedThreadId));
        };

        // The core's fact arrives on the bridge's thread; a renewal on the service's. Nothing binds until the UI pumps.
        Task.Run(() => running.ObserveOutputWatermark("on")).Wait();
        Task.Run(() => licence.Raise(RunningLicenceTests.Lease(LicenceTier.Licensed))).Wait();
        Assert.Empty(changedOn);
        Assert.True(vm.TrialBarVisible);
        Assert.True(ui.Pending > 0);

        ui.Pump();
        Assert.False(vm.TrialBarVisible);
        Assert.NotEmpty(changedOn);
        Assert.All(changedOn, c => Assert.Equal(uiThread, c.Thread));
        Assert.Contains(changedOn, c => c.Name == nameof(AccountViewModel.TrialBarVisible));
        Assert.Equal(1, changedOn.Count(c => c.Name == nameof(AccountViewModel.TrialBarVisible)));

        // The same facts again change nothing that is shown: no property is raised.
        changedOn.Clear();
        Task.Run(() => licence.Raise(RunningLicenceTests.Lease(LicenceTier.Licensed))).Wait();
        Task.Run(() => running.ObserveOutputWatermark("on")).Wait();
        ui.Pump();
        Assert.DoesNotContain(changedOn, c => c.Name is nameof(AccountViewModel.TrialBarVisible) or nameof(AccountViewModel.LicenceWarningVisible)
            or nameof(AccountViewModel.LicenceWarningText) or nameof(AccountViewModel.RunningTierValue));

        // A warning: raised once, on the UI thread.
        changedOn.Clear();
        Task.Run(() => licence.Raise(RunningLicenceTests.SignedOut("org-suspended"))).Wait();
        Assert.Empty(changedOn);
        ui.Pump();
        Assert.True(vm.LicenceWarningVisible);
        Assert.Equal("Sign in again before your next launch. Your organisation is suspended.", vm.LicenceWarningText);
        Assert.Equal(1, changedOn.Count(c => c.Name == nameof(AccountViewModel.LicenceWarningVisible)));
        Assert.Equal(1, changedOn.Count(c => c.Name == nameof(AccountViewModel.LicenceWarningText)));
        Assert.All(changedOn, c => Assert.Equal(uiThread, c.Thread));

        changedOn.Clear();
        Task.Run(() => licence.Raise(RunningLicenceTests.SignedOut("org-suspended"))).Wait();
        ui.Pump();
        Assert.Empty(changedOn);

        // After Dispose nothing is applied.
        vm.Dispose();
        Task.Run(() => licence.Raise(RunningLicenceTests.Lease(LicenceTier.Licensed))).Wait();
        ui.Pump();
        Assert.True(vm.LicenceWarningVisible);
    }

    [Fact]
    public void Bar_copy_is_exact_and_the_studio_bars_are_not_closable()
    {
        Assert.Equal("Trial: outputs are watermarked. Add a seat to remove it.", AccountText.TrialBarMessage);
        Assert.Equal("Add a seat", AccountText.AddSeatLabel);
        Assert.Equal("Licence", AccountText.LicenceWarningTitle);
        Assert.Equal("Sign in again before your next launch.", AccountText.LicenceWarningPrefix);

        XNamespace x = "http://schemas.microsoft.com/winfx/2006/xaml";
        var xaml = XDocument.Load(Path.Combine(WinUiRoot(), "Views", "StudioWorkspace.xaml"));
        var bars = xaml.Descendants().Where(e => e.Name.LocalName == "InfoBar" && e.Attribute(x + "Name") is not null)
            .ToDictionary(e => (string)e.Attribute(x + "Name")!, e => e);

        var tally = bars["PanelistTallyWarningBar"];
        var trial = bars["TrialWatermarkBar"];
        var warning = bars["LicenceWarningBar"];
        // Beside the panelist tally bar, in the same Grid.Row 4 stack.
        Assert.Same(tally.Parent, trial.Parent);
        Assert.Same(tally.Parent, warning.Parent);

        Assert.Equal("Informational", (string?)trial.Attribute("Severity"));
        Assert.Equal("False", (string?)trial.Attribute("IsClosable"));
        Assert.Null(trial.Attribute("Title"));
        Assert.Equal(AccountText.TrialBarMessage, (string?)trial.Attribute("Message"));
        Assert.Equal("{x:Bind ViewModel.Account.TrialBarVisible, Mode=OneWay}", (string?)trial.Attribute("IsOpen"));
        var link = trial.Descendants().Single(e => e.Name.LocalName == "HyperlinkButton");
        Assert.Equal(AccountText.AddSeatLabel, (string?)link.Attribute("Content"));
        // OneWay: MainWindow replaces ViewModel.Account after InitializeComponent; a OneTime command would stay on the placeholder.
        Assert.Equal("{x:Bind ViewModel.Account.ManageCommand, Mode=OneWay}", (string?)link.Attribute("Command"));

        Assert.Equal("Warning", (string?)warning.Attribute("Severity"));
        Assert.Equal("False", (string?)warning.Attribute("IsClosable"));
        Assert.Equal(AccountText.LicenceWarningTitle, (string?)warning.Attribute("Title"));
        Assert.Equal("{x:Bind ViewModel.Account.LicenceWarningText, Mode=OneWay}", (string?)warning.Attribute("Message"));
        Assert.Equal("{x:Bind ViewModel.Account.LicenceWarningVisible, Mode=OneWay}", (string?)warning.Attribute("IsOpen"));
    }

    [Fact]
    public void Add_a_seat_opens_the_organisation_page()
    {
        var licence = new FakeAccountLicence { Current = RunningLicenceTests.Lease(LicenceTier.Trial) };
        var opened = new List<string>();
        var running = RunningLicenceTests.New(LaunchTier.Trial, licence, new RunningLicenceTests.FakeClear());
        var vm = new AccountViewModel(licence, AccountViewModelTests.Production, a => a(), open: uri => { opened.Add(uri); return Task.CompletedTask; },
            zone: TimeZoneInfo.Utc, culture: CultureInfo.InvariantCulture, running: running);
        vm.ManageCommand.Execute(null);
        Assert.Equal(["https://manage.corevideo.io/org"], opened);
    }

    [Fact]
    public void Every_account_view_model_main_window_builds_carries_the_running_licence_and_the_studio_detaches_it_at_shutdown()
    {
        var window = File.ReadAllText(Path.Combine(WinUiRoot(), "MainWindow.xaml.cs"));
        var unavailable = System.Text.RegularExpressions.Regex.Matches(window, @"AccountViewModel\.Unavailable\((?<args>[^;]*);");
        Assert.NotEmpty(unavailable);
        Assert.All(unavailable, m =>
        {
            Assert.Contains("_running", m.Groups["args"].Value, StringComparison.Ordinal);
            Assert.Contains("UiDispatch.Run", m.Groups["args"].Value, StringComparison.Ordinal);
        });
        Assert.Contains("ViewModel.DetachRunningLicence", window, StringComparison.Ordinal);
        var partial = File.ReadAllText(Path.Combine(WinUiRoot(), "ViewModels", "StudioViewModel.RunningLicence.cs"));
        Assert.Contains("_bridge.SnapshotChanged -=", partial, StringComparison.Ordinal);
        Assert.Contains("_bridge.StatusChanged -=", partial, StringComparison.Ordinal);
        Assert.Contains(".Dispose()", partial, StringComparison.Ordinal);
    }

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
