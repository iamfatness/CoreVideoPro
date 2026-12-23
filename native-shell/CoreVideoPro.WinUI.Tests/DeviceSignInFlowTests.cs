using CoreVideoPro.Licensing;
using CoreVideoPro.WinUI.Services;
using CoreVideoPro.WinUI.ViewModels;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

public sealed class DeviceSignInFlowTests
{
    private const string Code = "WXYZ-2345";
    private static readonly Uri Activate = new("https://manage.corevideo.io/activate");
    private static readonly Uri ActivateComplete = new("https://manage.corevideo.io/activate?code=WXYZ-2345");

    private static (DeviceSignInSession Session, TaskCompletionSource<SignInResult> Done, List<string> Cancels) Session()
    {
        var done = new TaskCompletionSource<SignInResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        var cancels = new List<string>();
        var session = new DeviceSignInSession(Code, Activate, ActivateComplete, DateTimeOffset.UtcNow.AddMinutes(15), done.Task,
            () => { cancels.Add("cancel"); done.TrySetResult(new SignInResult(SignInStatus.Cancelled, null)); });
        return (session, done, cancels);
    }

    private static DeviceSignInFlow NewFlow(FakeAccountLicence licence, QueueDispatcher ui, List<string>? opened = null) =>
        new(licence, AccountViewModelTests.Production, ui.Post, url => { opened?.Add(url); return Task.CompletedTask; });

    private static async Task Settle(DeviceSignInFlow flow, QueueDispatcher ui)
    {
        for (var i = 0; i < 50; i++)
        {
            await Task.Delay(10);
            ui.Pump();
        }
    }

    [Fact]
    public async Task Code_shows_large_with_the_activate_copy_then_signed_in_raises_once()
    {
        var licence = new FakeAccountLicence();
        var (session, done, _) = Session();
        licence.SignIns.Enqueue(() => session);
        var ui = new QueueDispatcher();
        var opened = new List<string>();
        var flow = NewFlow(licence, ui, opened);
        var signedIn = 0;
        flow.SignedIn += () => signedIn++;

        flow.Start();
        await Settle(flow, ui);

        Assert.Equal(DeviceSignInStage.Waiting, flow.Stage);
        Assert.Equal(Code, flow.UserCode);
        Assert.True(flow.CodeVisible);
        Assert.Equal("Waiting for approval…", flow.StatusLine);
        Assert.Equal("Open manage.corevideo.io/activate", flow.OpenActivateLabel);
        Assert.DoesNotContain(Code, flow.ToString(), StringComparison.Ordinal);

        await flow.OpenActivateCommand.ExecuteAsync(null);
        Assert.Equal([ActivateComplete.AbsoluteUri], opened);

        done.SetResult(new SignInResult(SignInStatus.SignedIn, null));
        await Settle(flow, ui);
        Assert.Equal(DeviceSignInStage.SignedIn, flow.Stage);
        Assert.Equal(1, signedIn);
        Assert.Equal("", flow.UserCode); // off the screen once used
    }

    [Theory]
    [InlineData(SignInStatus.Expired, null, DeviceSignInStage.Expired, "This code expired.")]
    [InlineData(SignInStatus.Denied, "access_denied", DeviceSignInStage.Denied, "Sign-in was declined.")]
    [InlineData(SignInStatus.Failed, "timeout", DeviceSignInStage.Unreachable, "Couldn't reach manage.corevideo.io.")]
    [InlineData(SignInStatus.Failed, "http-503", DeviceSignInStage.Unreachable, "Couldn't reach manage.corevideo.io.")]
    [InlineData(SignInStatus.Failed, "invalid_grant", DeviceSignInStage.Failed, "Sign-in didn't finish.")]
    public async Task Ended_states_offer_get_a_new_code(SignInStatus status, string? reason, DeviceSignInStage stage, string line)
    {
        var licence = new FakeAccountLicence();
        var (first, done, _) = Session();
        var (second, _, _) = Session();
        licence.SignIns.Enqueue(() => first);
        licence.SignIns.Enqueue(() => second);
        var ui = new QueueDispatcher();
        var flow = NewFlow(licence, ui);

        flow.Start();
        await Settle(flow, ui);
        done.SetResult(new SignInResult(status, reason));
        await Settle(flow, ui);

        Assert.Equal(stage, flow.Stage);
        Assert.Equal(line, flow.StatusLine);
        Assert.True(flow.CanGetNewCode);
        Assert.False(flow.CodeVisible);

        flow.GetNewCodeCommand.Execute(null);
        await Settle(flow, ui);
        Assert.Equal(DeviceSignInStage.Waiting, flow.Stage);
        Assert.Equal(Code, flow.UserCode);
    }

    [Fact]
    public async Task A_browser_that_will_not_open_is_one_status_sentence()
    {
        // Design review Must 3: the fact only; the address is already on the button and the QR beside the code.
        var licence = new FakeAccountLicence();
        var (session, _, _) = Session();
        licence.SignIns.Enqueue(() => session);
        var ui = new QueueDispatcher();
        var flow = new DeviceSignInFlow(licence, AccountViewModelTests.Production, ui.Post, _ => throw new InvalidOperationException("no shell"));

        flow.Start();
        await Settle(flow, ui);
        await flow.OpenActivateCommand.ExecuteAsync(null);
        await Settle(flow, ui);

        Assert.Equal("Couldn't open a browser.", flow.StatusLine);
    }

    [Fact]
    public async Task Platform_down_before_a_code_is_unreachable_and_locked_names_the_other_app()
    {
        var licence = new FakeAccountLicence { BeginThrows = new PlatformException(0, "timeout", transport: true) };
        var ui = new QueueDispatcher();
        var flow = NewFlow(licence, ui);
        flow.Start();
        await Settle(flow, ui);
        Assert.Equal(DeviceSignInStage.Unreachable, flow.Stage);
        Assert.True(flow.CanGetNewCode);

        licence.BeginThrows = new AccountLockedException();
        flow.Start();
        await Settle(flow, ui);
        Assert.Equal(DeviceSignInStage.Locked, flow.Stage);
    }

    [Fact]
    public async Task Cancel_stops_the_session_and_a_late_answer_changes_nothing()
    {
        var licence = new FakeAccountLicence();
        var (session, _, cancels) = Session();
        licence.SignIns.Enqueue(() => session);
        var ui = new QueueDispatcher();
        var flow = NewFlow(licence, ui);
        flow.Start();
        await Settle(flow, ui);

        flow.Cancel();
        await Settle(flow, ui);
        Assert.Equal(["cancel"], cancels);
        Assert.Equal(DeviceSignInStage.Waiting, flow.Stage); // the late Cancelled answer belongs to a finished attempt
        Assert.Equal("", flow.UserCode);
        Assert.False(flow.CodeVisible);
    }

    // ---- Design fix round (S7, S10, S11) ----

    [Fact]
    public async Task Code_shows_its_expiry_spelled_name_and_warns_in_the_last_minute()
    {
        var licence = new FakeAccountLicence();
        var expires = new DateTimeOffset(2026, 12, 20, 22, 15, 0, TimeSpan.Zero);
        var done = new TaskCompletionSource<SignInResult>();
        licence.SignIns.Enqueue(() => new DeviceSignInSession(Code, Activate, ActivateComplete, expires, done.Task, () => { }));
        var ui = new QueueDispatcher();
        var flow = new DeviceSignInFlow(licence, AccountViewModelTests.Production, ui.Post, _ => Task.CompletedTask,
            TimeZoneInfo.Utc, System.Globalization.CultureInfo.InvariantCulture);
        flow.Start();
        await Settle(flow, ui);

        Assert.Equal("Sign-in code W X Y Z, 2 3 4 5", flow.UserCodeSpoken);
        flow.UpdateExpiry(expires.AddMinutes(-5));
        Assert.Equal("Code expires at 22:15", flow.ExpiryLine);
        Assert.False(flow.ExpirySoon);
        flow.UpdateExpiry(expires.AddSeconds(-45));
        Assert.True(flow.ExpirySoon);
        Assert.True(flow.ShowActivate);
        Assert.False(flow.IsProblem);

        done.SetResult(new SignInResult(SignInStatus.Expired, "expired_token"));
        await Settle(flow, ui);
        Assert.True(flow.IsProblem);
        Assert.False(flow.ShowActivate); // the Open button and the any-device line go with the code
        Assert.Equal("", flow.ExpiryLine);
        Assert.Equal("", flow.UserCodeSpoken);
    }
}
