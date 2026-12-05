using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.MediaCore.Services;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.Views;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.MediaCore.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

// Real compiled-XAML check. Owns an offscreen window, never starts a media core
// or attempts a real meeting. Only synthetic URL/ID values are used.
internal sealed class OperatorSettingsProbe(string reportPath, bool streamDestinationsOnly = false, bool graphicsOnly = false, bool studioOnly = false, bool commsOnly = false)
{
    internal async Task RunAsync()
    {
        var checks = new List<string>(); string? error = null;
        var window = new Window();
        await using var bridge = new MediaCoreBridgeService();
        try
        {
            if (commsOnly)
            {
                await CommsPageProbe.CheckAsync(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
                return;
            }
            if (studioOnly)
            {
                await StudioWorkspaceLayoutProbe.CheckAsync(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
                return;
            }
            if (graphicsOnly)
            {
                await GraphicsWorkspaceLayoutProbe.CheckAsync(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
                return;
            }
            if (streamDestinationsOnly)
            {
                await StreamDestinationIntegrationProbe.CheckAsync(checks);
                return;
            }
            var editor = new SettingsViewModel(bridge, () => false);
            var page = new SettingsPage { ViewModel = editor };
            window.Content = page;
            window.AppWindow.MoveAndResize(new RectInt32(-20000, -20000, 1100, 760));
            window.AppWindow.Show(false);
            await Eventually(() => page.IsLoaded);
            var field = Descendants(page).OfType<TextBox>().Single(t => t.Name == "JoinMeetingField");
            field.Focus(FocusState.Programmatic);
            foreach (var value in new[] { "987654321", "https://zoom.us/j/987654321?pwd=synthetic", "invalid-synthetic-link" })
            {
                field.Text = value;
                Require(editor.JoinMeetingUrl == value, "Visible meeting value was not committed synchronously");
                Require(field.FocusState != FocusState.Unfocused, "Meeting field lost focus before command");
            }
            checks.Add("ID, URL and invalid edit update model before focus loss");
            await editor.JoinZoomCommand.ExecuteAsync(null);
            Require(editor.JoinStatus.Contains("valid Zoom", StringComparison.OrdinalIgnoreCase), "Join did not validate the current visible invalid value");
            checks.Add("first Join validates current visible field, without attempting a meeting");
            var health = Descendants(page).OfType<Expander>().Single(e => e.Name == "HealthSection");
            health.IsExpanded = true;
            await Eventually(() => Descendants(health).OfType<DiagnosticsView>().Any(v => v.IsLoaded));
            Require(Descendants(health).OfType<Button>().Any(b => b.Content?.ToString() == "Export support bundle"), "Support export is missing from Settings health");
            checks.Add("Settings health expands with the shared diagnostics and support export surface");
            window.AppWindow.Resize(new SizeInt32(900, 640));
            health.IsExpanded = false;
            checks.Add("Settings health collapse and narrow window resize");
            Require(Descendants(page).OfType<ToggleSwitch>().Any(t => t.Name == "OhgShowOption" && !t.IsOn), "Optional OHG workspace control is missing or not off by default");
            checks.Add("Settings exposes the default-off optional OHG workspace control");
            await CheckSourceOptions(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
            await CheckSourcesLayout(window, checks,Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
            await CheckLowerThirdText(window, checks);
            await CheckAdjustmentControls(window,checks,Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
            await SceneNamingIntegrationProbe.CheckAsync(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath)));
            await SceneWorkspaceIntegrationProbe.CheckAsync(window,checks,Path.GetDirectoryName(Path.GetFullPath(reportPath)));
            await EditNavigationProbe.CheckAsync(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
        }
        catch (Exception ex) { error = ex.ToString(); }
        finally
        {
            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(reportPath))!);
            await File.WriteAllTextAsync(reportPath, JsonSerializer.Serialize(new { passed = error is null, checks, error }, new JsonSerializerOptions { WriteIndented = true }));
            if (error is not null) Environment.ExitCode = 1;
            window.Close();
        }
    }
    private static async Task CheckAdjustmentControls(Window window,List<string> checks,string reviewDirectory)
    {
        var control=new SliderValueControl { Header="Precision",Minimum=0,Maximum=1,Value=.123456789,StepFrequency=.01 };
        var away=new Button { Content="Focus target" };var panel=new StackPanel();panel.Children.Add(control);panel.Children.Add(away);window.Content=panel;
        await Eventually(()=>control.IsLoaded);
        var field=Descendants(control).OfType<TextBox>().Single();
        field.Focus(FocusState.Programmatic);await Eventually(()=>field.FocusState!=FocusState.Unfocused);await Task.Delay(30);
        away.Focus(FocusState.Programmatic);await Eventually(()=>away.FocusState!=FocusState.Unfocused);await Task.Delay(30);Require(control.Value==.123456789,"Focusing exact entry quantized the saved value");
        field.Focus(FocusState.Programmatic);await Eventually(()=>field.FocusState!=FocusState.Unfocused);await Task.Delay(30);field.Text="NaN";await Task.Delay(30);
        away.Focus(FocusState.Programmatic);await Eventually(()=>away.FocusState!=FocusState.Unfocused);await Task.Delay(30);Require(control.Value==.123456789,"Invalid entry changed a parameter");
        field.Focus(FocusState.Programmatic);await Eventually(()=>field.FocusState!=FocusState.Unfocused);await Task.Delay(30);field.Text="0.314159";await Task.Delay(30);
        away.Focus(FocusState.Programmatic);await Eventually(()=>away.FocusState!=FocusState.Unfocused);await Eventually(()=>control.Value==.314159);Require(control.Value==.314159,$"Exact entry did not commit unchanged: {control.Value:G}");
        checks.Add("shared slider preserves untouched precision, rejects invalid entry and commits exact entry without step rounding");
        var compact = new SliderValueControl { Header="Opacity", Unit="%", DisplayScale=100, Minimum=0, Maximum=1, DefaultValue=1, Value=.4, Compact=true };
        window.Content=compact; await Eventually(()=>compact.IsLoaded);
        var reset=Descendants(compact).OfType<Button>().Single(b=>b.Content?.ToString()=="↺");
        Require(Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(reset)=="Reset Opacity to 100 %", "Compact reset does not identify its setting and default");
        var starts=0;var ends=0;compact.EditStarted+=(_,_)=>starts++;compact.EditCompleted+=(_,_)=>ends++;
        var resetPeer=new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(reset);
        ((Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider)resetPeer.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke)).Invoke();
        await Eventually(()=>compact.Value==1);
        Require(starts==1 && ends==1,"Reset was not one complete adjustment gesture");
        Require(Descendants(compact).OfType<TextBox>().Single().Text=="100","Reset did not synchronize exact entry");
        checks.Add("compact controls retain an accessible named reset, displayed units and one complete synchronized undo gesture");
        var adjustment=new GradeAdjustmentControl {Adjustment=new GradeOperation {Kind="curves"}};
        window.Content=adjustment;await Eventually(()=>adjustment.IsLoaded);
        var curve=Descendants(adjustment).OfType<GradeCurveControl>().Single();
        var curveEdits=0;adjustment.AdjustmentEdited+=(_,_)=>curveEdits++;
        curve.SetPoints([new(0,0),new(.5,.5),new(1,1)]);
        Require(curveEdits==0,"Loading curve points published a grade edit");
        curve.HandleEditingKey(Windows.System.VirtualKey.Home);
        curve.HandleEditingKey(Windows.System.VirtualKey.Right,control:true);
        curve.HandleEditingKey(Windows.System.VirtualKey.Up);
        Require(Math.Abs(curve.Points[1].Y-.501)<1e-10,"Curve fine keyboard increment is wrong");
        curve.HandleEditingKey(Windows.System.VirtualKey.Right,shift:true);
        Require(Math.Abs(curve.Points[1].X-.51)<1e-10,"Curve coarse keyboard increment is wrong");
        curve.HandleEditingKey(Windows.System.VirtualKey.End);
        var input=Descendants(adjustment).OfType<SliderValueControl>().Single(v=>v.Header=="Point input");
        Require(!input.IsEnabled,"Endpoint input is advertised as editable");
        curve.HandleEditingKey(Windows.System.VirtualKey.Left);
        Require(curve.Points[^1].X==1,"Keyboard moved a curve endpoint horizontally");
        await ReviewImageWriter.SaveAsync(adjustment,Path.Combine(reviewDirectory,"grade-curve-controls.png"));
        checks.Add("compiled grade curve supports keyboard selection, fine/coarse edits and locked endpoint input without hydration edits");
        var designer=new LowerThirdDesignerControl();window.Content=new ScrollViewer { Content=designer };
        foreach(var id in new[] {"compact-solid","minimal-accent","broadcast"}) {
            designer.LoadReviewDraft(LowerThirdAppearance.FromPreset(id));await Eventually(()=>designer.IsLoaded);
            foreach(var section in Descendants(designer).OfType<Expander>().Where(e=>e.Header?.ToString() is "Typography" or "Colors and plate" or "Size and placement" or "Source logo" or "Saved looks").ToArray()) section.IsExpanded=true;
            await Task.Delay(50);
            Require(Descendants(designer).OfType<SliderValueControl>().Count()==9,"Designer adjustment controls missing");
        }
        window.AppWindow.Resize(new SizeInt32(500,760));designer.UpdateLayout();
        Require(Descendants(designer).OfType<Button>().Any(b=>b.Content?.ToString()=="Apply look"),"Designer Apply missing");
        foreach(var section in Descendants(designer).OfType<Expander>().ToArray()) section.IsExpanded=false;
        await Task.Delay(50);designer.UpdateLayout();
        var applyLook=Descendants(designer).OfType<Button>().Single(b=>b.Content?.ToString()=="Apply look");
        Require(applyLook.TransformToVisual(designer).TransformPoint(new(0,0)).Y<500,"Apply is buried below appearance settings");
        await ReviewImageWriter.SaveAsync((FrameworkElement)window.Content,Path.Combine(reviewDirectory,"lower-third-designer.png"));
        window.AppWindow.Resize(new SizeInt32(900,1100));
        foreach(var name in new[]{"Typography","Colors and plate","Size and placement","Source logo","Saved looks"}) {
            var section=Descendants(designer).OfType<Expander>().Single(e=>e.Header?.ToString()==name);
            section.IsExpanded=true;await Task.Delay(300);designer.UpdateLayout();
            await ReviewImageWriter.SaveAsync(section,Path.Combine(reviewDirectory,"designer-"+name.ToLowerInvariant().Replace(' ','-')+".png"));
            section.IsExpanded=false;
        }
        checks.Add("lower-third designer presets, sliders, color selectors and Apply load in real UI at narrow width without live state");
    }
    private static async Task CheckLowerThirdText(Window window, List<string> checks)
    {
        var slot = new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "synthetic-a" };
        var writes = new List<string>();
        var editor = new ShowInputSlotViewModel(slot, () => { }, applyText: (id, name, secondary) => writes.Add($"{id}:{name}:{secondary}"));
        editor.RefreshSourceOptions([new Participant { Id = "synthetic-a", Name = "Alice", Title = "Presenter" }], []);
        var owner = new Button { Content = "Lower-third text", Tag = editor };
        window.Content = owner; await Eventually(() => owner.IsLoaded);
        var flyout = SourceLowerThirdFlyout.Create(owner, editor);
        flyout.ShowAt(owner);
        var panel = (StackPanel)flyout.Content; await Eventually(() => panel.IsLoaded);
        var fields = panel.Children.OfType<TextBox>().ToArray();
        var mode = panel.Children.OfType<ComboBox>().Single();
        fields[0].Text = "Alice Smith"; mode.SelectedIndex = (int)SecondaryLineMode.Custom; fields[1].Text = "Producer";
        await Eventually(() => fields[1].Visibility == Visibility.Visible);
        mode.SelectedIndex = (int)SecondaryLineMode.Hidden;
        Require(writes.Count == 0, "Draft lower-third edits changed live state before Apply");
        var preview = ((StackPanel)panel.Children.OfType<Border>().Single().Child).Children.OfType<TextBlock>().ToArray();
        await Eventually(() => preview[0].Text == "Alice Smith" && preview[1].Visibility == Visibility.Collapsed);
        mode.SelectedIndex = (int)SecondaryLineMode.Custom;
        await Eventually(() => preview[1].Text == "Producer" && preview[1].Visibility == Visibility.Visible);
        mode.SelectedIndex = (int)SecondaryLineMode.SourceDefault;
        await Eventually(() => preview[1].Text == editor.DefaultSecondaryLine);
        mode.SelectedIndex = (int)SecondaryLineMode.Hidden;
        await Eventually(() => preview[1].Visibility == Visibility.Collapsed);
        Require(preview[0].Text == "Alice Smith" && preview[1].Visibility == Visibility.Collapsed, "Lower-third blank preview retained metadata fallback");
        var apply = panel.Children.OfType<Button>().Single(b => b.Content?.ToString() == "Apply guest text");
        var peer = new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(apply);
        ((Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider)peer.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke)).Invoke();
        await Eventually(() => writes.Count > 0);
        Require(writes.SequenceEqual(new[] { "zoom:synthetic-a:Alice Smith:" }), "Apply did not commit both lines once to the intended source");
        checks.Add("real lower-third editor distinguishes default/custom/hidden, retains typed custom text across modes and commits both lines only on Apply");
        var stale = SourceLowerThirdFlyout.Create(owner, editor); stale.ShowAt(owner);
        var stalePanel = (StackPanel)stale.Content; await Eventually(() => stalePanel.IsLoaded);
        slot.ParticipantId = "synthetic-b";
        var staleApply = stalePanel.Children.OfType<Button>().Single(b => b.Content?.ToString() == "Apply guest text");
        var stalePeer = new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(staleApply);
        ((Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider)stalePeer.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke)).Invoke();
        await Eventually(() => !staleApply.IsEnabled);
        Require(writes.Count == 1 && !staleApply.IsEnabled, "Stale lower-third editor changed a replacement guest");
        stale.Hide(); checks.Add("open lower-third editor rejects Apply after guest replacement");
    }
    private static Task CheckSourcesLayout(Window window, List<string> checks,string reviewDirectory) =>
        SourcesWorkspaceIntegrationProbe.CheckAsync(window, checks, reviewDirectory);
    private static async Task CheckSourceOptions(Window window, List<string> checks, string directory)
    {
        var slot = new ShowInputSlot { SlotNumber = 1, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "synthetic-a" };
        var editor = new ShowInputSlotViewModel(slot, () => { });
        var owner = new Button { Content = "Options", Tag = editor };
        window.Content = owner;
        await Eventually(() => owner.IsLoaded);
        var writes = new List<string>();
        RouteSelectOption[] policies = [new() { Value = "hold", Label = "Hold last frame" }, new() { Value = "black", Label = "Black" }];
        var flyout = SourcePolicyFlyout.Create(owner, editor, ProductionRoleService.AssignmentOptions,
            policies, "host", "black", true,
            (id, value) => writes.Add($"role:{id}:{value}"), (id, value) => writes.Add($"policy:{id}:{value}"));
        flyout.ShowAt(owner);
        var panel = (StackPanel)flyout.Content;
        await Eventually(() => panel.IsLoaded);
        var combos = panel.Children.OfType<ComboBox>().ToArray();
        Require(combos[0].SelectedValue as string == "host" && combos[1].SelectedValue as string == "black", "Options lost current role or saved policy");
        Require(writes.Count == 0, "Opening options wrote back initial selections");
        combos[0].SelectedValue = "reader";
        combos[1].SelectedValue = "hold";
        Require(writes.SequenceEqual(new[] { "role:synthetic-a:reader", "policy:zoom:synthetic-a:hold" }), "Options did not target their original guest");
        checks.Add("real source options preserve selections and write only explicit edits to the selected guest");
        slot.ParticipantId = "synthetic-b";
        combos[1].SelectedValue = "black";
        Require(writes.Count == 2 && !combos[1].IsEnabled, "Reassignment redirected an open source policy edit");
        flyout.Hide();
        checks.Add("reassigned slot rejects edits from its old open flyout");

        // An ItemsRepeater can replace Tag without changing the old slot object.
        var recycled = SourcePolicyFlyout.Create(owner, editor, ProductionRoleService.AssignmentOptions,
            policies, "", "black", false, (_, _) => writes.Add("unexpected-role"), (_, _) => writes.Add("unexpected-policy"));
        recycled.ShowAt(owner);
        var recycledPanel = (StackPanel)recycled.Content;
        await Eventually(() => recycledPanel.IsLoaded);
        var recycledCombos = recycledPanel.Children.OfType<ComboBox>().ToArray();
        Require(!recycledCombos[0].IsEnabled && recycledCombos[1].SelectedValue as string == "black", "Unavailable guest lost saved policy or has an editable role");
        owner.Tag = new ShowInputSlotViewModel(new ShowInputSlot { SlotNumber = 2, Kind = ShowInputKind.ZoomParticipant, ParticipantId = "synthetic-b" }, () => { });
        recycledCombos[1].SelectedValue = "hold";
        Require(writes.Count == 2 && !recycledCombos[1].IsEnabled, "Recycled row redirected an old flyout edit");
        recycled.Hide();
        checks.Add("unavailable guest retains saved policy; recycled container rejects stale edits even for the same participant");
        slot.Kind = ShowInputKind.UvcWebcam;
        slot.CaptureDeviceId = "synthetic-camera";
        editor.RefreshSourceOptions([], [new CaptureDevice
        {
            Id = "synthetic-camera", NativeDeviceId = "synthetic-camera", Vendor = "uvc",
            Name = "Review camera", Inputs = [], SelectedInputId = ""
        }]);
        owner.Tag = editor;
        editor.ApplyCaptureDropout(new NativeMediaCoreSourceHealth
        {
            SourceId = "capture:synthetic-camera", Kind = "capture",
            Liveness = "live", OnAir = "producing", DropoutPolicyApplies = true
        });
        var capture = SourcePolicyFlyout.Create(owner, editor, ProductionRoleService.AssignmentOptions,
            policies, "", "black", false, (_, _) => writes.Add("unexpected-role"),
            (id, value) => writes.Add($"policy:{id}:{value}"));
        capture.ShowAt(owner);
        var capturePanel = (StackPanel)capture.Content;
        await Eventually(() => capturePanel.IsLoaded);
        var captureCombos = capturePanel.Children.OfType<ComboBox>().ToArray();
        Require(captureCombos[0].Visibility == Visibility.Collapsed && captureCombos[1].IsEnabled,
            "Reported capture has incorrect role or policy controls");
        Require(captureCombos[1].SelectedValue as string == "black", "Capture lost its saved policy");
        captureCombos[1].SelectedValue = "hold";
        Require(writes.Last() == "policy:capture:synthetic-camera:hold", "Capture edit lost its canonical identity");
        capture.Hide();
        await SaveSourceOptionsImage(window, owner, capture, directory, "capture-policy-reported.png");

        editor.ApplyCaptureDropout(null);
        var unknown = SourcePolicyFlyout.Create(owner, editor, ProductionRoleService.AssignmentOptions,
            policies, "", "hold", false, (_, _) => writes.Add("unexpected-role"),
            (_, _) => writes.Add("unexpected-policy"));
        unknown.ShowAt(owner);
        var unknownPanel = (StackPanel)unknown.Content;
        await Eventually(() => unknownPanel.IsLoaded);
        var unknownCombos = unknownPanel.Children.OfType<ComboBox>().ToArray();
        Require(!unknownCombos[1].IsEnabled &&
            unknownPanel.Children.OfType<TextBlock>().Any(text => text.Text == CaptureDropoutPresentation.UnavailableNotice),
            "Unreported capture offers a working policy or hides the reason");
        unknown.Hide();
        await SaveSourceOptionsImage(window, owner, unknown, directory, "capture-policy-unreported.png");
        checks.Add("reported capture edits use canonical identity; unreported capture disables policy with a reason");

    }
    private static async Task SaveSourceOptionsImage(Window window, Button owner, Flyout flyout, string directory, string name)
    {
        // RenderTargetBitmap does not reliably capture popup composition. Rehost
        // the same compiled controls in the offscreen window for the review image.
        var content = (StackPanel)flyout.Content;
        flyout.Content = null;
        var root = new Border
        {
            RequestedTheme = ElementTheme.Dark,
            Background = new SolidColorBrush(Microsoft.UI.Colors.Black),
            Padding = new Thickness(20), Width = 340,
            HorizontalAlignment = HorizontalAlignment.Left,
            VerticalAlignment = VerticalAlignment.Top,
            Child = content
        };
        window.Content = root;
        await Eventually(() => content.IsLoaded);
        var policy = content.Children.OfType<ComboBox>().Last();
        await Eventually(() => Descendants(policy).OfType<TextBlock>().Any(text =>
            text.Text == ((RouteSelectOption)policy.SelectedItem).Label));
        await ReviewImageWriter.SaveAsync(root, Path.Combine(directory, name));
        root.Child = null;
        flyout.Content = content;
        window.Content = owner;
        await Eventually(() => owner.IsLoaded);
    }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for (var i = 0; i < VisualTreeHelper.GetChildrenCount(root); ++i)
        {
            var child = VisualTreeHelper.GetChild(root, i); yield return child;
            foreach (var descendant in Descendants(child)) yield return descendant;
        }
    }
    private static async Task Eventually(Func<bool> ready)
    {
        var clock = Stopwatch.StartNew();
        while (!ready()) { if (clock.Elapsed > TimeSpan.FromSeconds(15)) throw new InvalidOperationException("Settings XAML did not load"); await Task.Delay(20); }
    }
    private static void Require(bool condition, string message) { if (!condition) throw new InvalidOperationException(message); }
}
